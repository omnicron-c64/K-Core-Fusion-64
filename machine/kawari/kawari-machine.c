/* SPDX-License-Identifier: GPL-2.0-or-later
 * RAD Kawari replacement for VICE's viciisc/vicii.c: VIC-II setup, memory
 * pointers and line output, without VICE's raster/canvas/resources layers.
 * Derived from the Kawari VICE vicii.c (VICE team, Kawari changes). */
#include <string.h>
#include "vicii.h"
#include "viciitypes.h"
#include "vicii-chip-model.h"
#include "vicii-color.h"
#include "vicii-coproc.h"
#include "vicii-draw-cycle.h"
#include "vicii-irq.h"
#include "vicii-mem.h"
#include "vicii-resources.h"
#include "mem.h"
#include "../c64.h"

#include "kawari-flash.inc"

vicii_t vicii;
vicii_resources_t vicii_resources;

uint8_t c64_framebuffer[C64_FB_HEIGHT][C64_FB_WIDTH];
int kawari_glue_frame_done;
#ifdef RK_MC
#include "rk-draw-mc.h"
#endif

void vicii_set_phi1_addr_options(uint16_t mask, uint16_t offset)
{ vicii.vaddr_mask_phi1 = mask; vicii.vaddr_offset_phi1 = offset; }
void vicii_set_phi2_addr_options(uint16_t mask, uint16_t offset)
{ vicii.vaddr_mask_phi2 = mask; vicii.vaddr_offset_phi2 = offset; }
void vicii_set_phi1_chargen_addr_options(uint16_t mask, uint16_t value)
{ vicii.vaddr_chargen_mask_phi1 = mask; vicii.vaddr_chargen_value_phi1 = value; }
void vicii_set_phi2_chargen_addr_options(uint16_t mask, uint16_t value)
{ vicii.vaddr_chargen_mask_phi2 = mask; vicii.vaddr_chargen_value_phi2 = value; }
void vicii_set_chargen_addr_options(uint16_t mask, uint16_t value)
{
    vicii_set_phi1_chargen_addr_options(mask, value);
    vicii_set_phi2_chargen_addr_options(mask, value);
}

void vicii_handle_pending_alarms_external(CLOCK num_write_cycles) { (void)num_write_cycles; }
void vicii_handle_pending_alarms_external_write(void) { }

static void vicii_new_sprites_init(void)
{
    for (int i = 0; i < VICII_NUM_SPRITES; i++) {
        vicii.sprite[i].data = 0;
        vicii.sprite[i].mc = 0;
        vicii.sprite[i].mcbase = 0;
        vicii.sprite[i].pointer = 0;
        vicii.sprite[i].exp_flop = 1;
        vicii.sprite[i].x = 0;
        rk_sprx_dirty = 1;
    }
    vicii.sprite_display_bits = 0;
    vicii.sprite_dma = 0;
}

void vicii_reset(void)
{
    vicii_coproc_reset();
    vicii_sprite_enh_reset();
    vicii_autoinc_reset();

    vicii.raster_line = 0;
    vicii.raster_cycle = 6;
    vicii.cycle_flags = 0;
    vicii.start_of_frame = 0;
    vicii.raster_irq_triggered = 0;

    vicii.light_pen.state = 0;
    vicii.light_pen.triggered = 0;
    vicii.light_pen.x = vicii.light_pen.y = vicii.light_pen.x_extra_bits = 0;
    vicii.light_pen.trigger_cycle = CLOCK_MAX;

    vicii.regs[0x1a] = 0;
    vicii.vborder = 1;
    vicii.set_vborder = 1;
    vicii.main_border = 1;
}

void vicii_reset_registers(void)
{
    if (!vicii.initialized) return;
    for (uint16_t i = 0; i <= 0x3f; i++) vicii_store(i, 0);
    /* All colours at once: the drawing takes one per cycle from
       last_color_reg, so they go into the list of changes. */
    for (rk_cev_n = 0; rk_cev_n < RK_CEV_MAX; rk_cev_n++) rk_cev[rk_cev_n] = (uint16_t)(rk_cev_n << 4);
    vicii.last_color_reg = 0xff;
}

static void kawari_install_colors(void)
{
    for (int i = 0x40; i < 0x80; i++) handle_color_change((uint8_t)i, overlayMem[i]);
    for (int i = 0xa0; i < 0xd0; i++) handle_color_change((uint8_t)i, overlayMem[i]);
}

void vicii_kawari_restore_colors(void) { kawari_install_colors(); }

void vicii_kawari_set_capabilities(void)
{
    uint8_t lo = (1 << CAP_PERSIST_BIT) | (1 << CAP_HIRES_BIT);
    if (kawari_is_composite())
        lo |= (1 << CAP_COMP_BIT) | (1 << CAP_CONFIG_LUMA_BIT);
    else
        lo |= (1 << CAP_RGB_BIT) | (1 << CAP_DVI_BIT) | (1 << CAP_CONFIG_RGB_BIT);
    overlayMem[EXT_REG_CAP_LO] = lo;
    overlayMem[EXT_REG_CAP_HI] = (1 << CAP_COPROC_BIT) | (1 << CAP_ENH_SPRITES_BIT);
}

void vicii_kawari_set_color_mode(int yuv)
{
    kawari_set_composite(yuv);
    vicii_kawari_set_capabilities();
    kawari_install_colors();
}

void vicii_powerup(void)
{
    memset(vicii.regs, 0, sizeof(vicii.regs));
    vicii.irq_status = 0;
    vicii.raster_irq_line = 0;
    vicii.ram_base_phi1 = mem_ram;
    vicii.ram_base_phi2 = mem_ram;
    vicii.vaddr_mask_phi1 = 0xffff;
    vicii.vaddr_mask_phi2 = 0xffff;
    vicii.vaddr_offset_phi1 = 0;
    vicii.vaddr_offset_phi2 = 0;
    vicii.allow_bad_lines = 0;
    vicii.sprite_sprite_collisions = vicii.sprite_background_collisions = 0;
    vicii.clear_collisions = 0x00;
    vicii.idle_state = 0;
    vicii.vcbase = 0;
    vicii.vc = 0;
    vicii.bad_line = 0;
    vicii.light_pen.state = 0;
    vicii.light_pen.x = vicii.light_pen.y = vicii.light_pen.x_extra_bits = vicii.light_pen.triggered = 0;
    vicii.light_pen.trigger_cycle = CLOCK_MAX;
    vicii.vbank_phi1 = 0;
    vicii.vbank_phi2 = 0;

    vicii_reset();
    vicii.ysmooth = 0;
    vicii.hires_allow_badlines = 1;
    vicii_kawari_restore_defaults();
}

/* The Kawari's configuration and palette as at power-up. The VIC-II has no
   reset line, so a real C64 keeps a program's palette through a reset;
   the machine's own reset (menu, /reset, PRG loading) stands in for a
   power cycle and calls this too. */
void vicii_kawari_restore_defaults(void)
{
    /* Kawari configuration flash: no persistent storage yet, so start from
       the Kawari VICE defaults every power-up. */
    set_flash_file_name(NULL);
    set_fpga_flash_file_name(NULL);
    memcpy(overlayMem, defaultFlash, 256);
    overlayMem[0x83] = 1;   /* major */
    overlayMem[0x84] = 20;  /* minor: 1.20, 6502 co-processor */
    overlayMem[0x90] = 'R';
    overlayMem[0x91] = 'A';
    overlayMem[0x92] = 'D';
    overlayMem[0x93] = '\0';
    vicii_kawari_set_capabilities();
    kawari_install_colors();
}

void vicii_set_vbank(int num_vbank) { vicii.vbank_phi1 = vicii.vbank_phi2 = num_vbank << 14; }
void vicii_set_phi1_vbank(int num_vbank) { vicii.vbank_phi1 = num_vbank << 14; }
void vicii_set_phi2_vbank(int num_vbank) { vicii.vbank_phi2 = num_vbank << 14; }
void vicii_set_ram_base(uint8_t *base) { vicii.ram_base_phi1 = vicii.ram_base_phi2 = base; }
void vicii_set_phi1_ram_base(uint8_t *base) { vicii.ram_base_phi1 = base; }
void vicii_set_phi2_ram_base(uint8_t *base) { vicii.ram_base_phi2 = base; }
void vicii_update_memory_ptrs_external(void) { }

/* dbuf holds one complete line, two frame buffer pixels per low-res pixel.
   17 cycles * 16 pixels is the left edge of the 40 column window. */
#define DBUF_FIRST (17 * 16 - 64)

/* 0 while the machine has to save time (serial bus transfers): no pixels
   are drawn and the last picture stays in the frame buffer. VIC-II timing
   (badlines, sprite DMA, IRQs) is unaffected. */
int kawari_draw_enabled = 1;

void vicii_raster_draw_handler(void)
{
    unsigned line = vicii.raster_line;
#ifdef RK_MC
    rk_mc_line_end(line);   /* core 1 copies the line once it has drawn it */
#else
    const int row = c64_fb_row(line, c64_ntsc);
    if (kawari_draw_enabled && row >= 0)
        memcpy(c64_framebuffer[row], &vicii.dbuf[DBUF_FIRST], C64_FB_WIDTH);
#endif
    if (line == vicii.screen_height - 1) kawari_glue_frame_done = 1;
}

void kawari_vicii_video(void)
{
    vicii_resources.model = c64_ntsc ? VICII_MODEL_6567 : VICII_MODEL_6569;
    vicii_chip_model_init();
    vicii.raster_line = 0;
    vicii.raster_cycle = 6;
    vicii.cycle_flags = 0;
    vicii.start_of_frame = 0;
}

void kawari_vicii_init(void)
{
    memset(&vicii, 0, sizeof vicii);
    vicii_resources.model = c64_ntsc ? VICII_MODEL_6567 : VICII_MODEL_6569;
    vicii_resources.sprite_sprite_collisions_enabled = 1;
    vicii_resources.sprite_background_collisions_enabled = 1;
    vicii_resources.vsp_bug_enabled = 0;
    vicii_resources.kawari_yuv = 0;
    kawari_set_composite(0);

    vicii_chip_model_init();
    vicii_irq_init();
    vicii_powerup();
#ifdef RK_MC
    rk_mc_init();
#else
    vicii_draw_cycle_init();
#endif
    vicii_new_sprites_init();
    vicii.vmli = 0;
    vicii.initialized = 1;
}
