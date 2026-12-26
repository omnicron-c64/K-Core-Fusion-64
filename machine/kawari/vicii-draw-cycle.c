/*
 * vicii-draw-cycle.c - Cycle based rendering for the VIC-II emulation.
 *
 * Written by
 *  Daniel Kahlin <daniel@kahlin.net>
 *
 * This file is part of VICE, the Versatile Commodore Emulator.
 * See README for copyright notice.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA
 *  02111-1307  USA.
 *
 */

#include "vice.h"

#include <string.h>
#include <stdio.h>

#include "types.h"
#include "snapshot.h"
#include "vicii-chip-model.h"
#include "vicii-draw-cycle.h"
#include "vicii-mem.h"
#include "viciitypes.h"
#ifdef RK_DRAW_SHADOW
extern uint8_t rk_draw_vbuf, rk_draw_cbuf;
#endif

/* disable for debugging */
#define DRAW_INLINE inline __attribute__((always_inline))

/* colors */
#define COL_NONE     0x10
#define COL_VBUF_L   0x11
#define COL_VBUF_H   0x12
#define COL_CBUF     0x13
#define COL_CBUF_MC  0x14
#define COL_D02X_EXT 0x15
#define COL_D020     0x20
#define COL_D021     0x21
#define COL_D022     0x22
#define COL_D023     0x23
#define COL_D024     0x24
#define COL_D025     0x25
#define COL_D026     0x26
#define COL_D027     0x27
#define COL_D028     0x28
#define COL_D029     0x29
#define COL_D02A     0x2a
#define COL_D02B     0x2b
#define COL_D02C     0x2c
#define COL_D02D     0x2d
#define COL_D02E     0x2e
/* Kawari enhanced sprite pixel: COL_ENH_SPRITE | sprite << 3 | value (1-7).
   Resolved through the sprite's color register and the extended palettes
   at the same point the color registers are resolved. */
#define COL_ENH_SPRITE 0x40

static uint8_t hires_pixel_data_latched = 0;
static uint16_t hires2_pixel_data_latched = 0;
static uint8_t hires_color_data_latched = 0;
static uint8_t hires_ff = 0;
static uint8_t hires_pixel_value = 0;

static uint8_t hires_pixel_data_pipe0[2] = {0,0};
static uint8_t hires_pixel_data_pipe1[2] = {0,0};
static uint8_t hires_color_data_pipe0[2] = {0,0};
static uint8_t hires_color_data_pipe1[2] = {0,0};
static uint8_t hires_cursor_pipe0[2] = {0,0};
static uint8_t hires_cursor_pipe1[2] = {0,0};

/* Sprite to background collision support for hires modes. The valid
   flags track whether the pixel data came from inside the display
   window (matches hires_shift_valid/hires_pixel_valid in the RTL). */
static uint8_t hires_valid_pipe0 = 0;
static uint8_t hires_valid_pipe1 = 0;
static uint8_t hires_valid_latched = 0;
static uint8_t hires_pixel_valid = 0;
/* foreground/background graphics */

static uint8_t gbuf_pipe0_reg = 0;
static uint8_t cbuf_pipe0_reg = 0;
static uint8_t vbuf_pipe0_reg = 0;
static uint8_t gbuf_pipe1_reg = 0;
static uint8_t cbuf_pipe1_reg = 0;
static uint8_t vbuf_pipe1_reg = 0;

static uint8_t xscroll_pipe = 0;
static uint8_t vmode11_pipe = 0;
static uint8_t vmode16_pipe = 0;
static uint8_t vmode16_pipe2 = 0;

/* gbuf shift register */
static uint8_t gbuf_reg = 0;
static uint8_t gbuf_mc_flop = 0;
static uint8_t gbuf_pixel_reg = 0;

/* cbuf and vbuf registers */
static uint8_t cbuf_reg = 0;
static uint8_t vbuf_reg = 0;

static uint8_t dmli = 0;

/* sprites */
static int sprite_x_pipe[8];
static uint8_t sprite_pri_bits = 0;
static uint8_t sprite_mc_bits = 0;
static uint8_t sprite_expx_bits = 0;

static uint8_t sprite_pending_bits = 0;
static uint8_t sprite_active_bits = 0;
static uint8_t sprite_halt_bits = 0;

/* sbuf shift registers */
static uint32_t sbuf_reg[8];
static uint8_t sbuf_pixel_reg[8];
/* Kawari enhanced sprites. Matches sprites.v: sbuf_reg of a sprite fetched
   as enhanced holds plane 0 | plane 1 | plane 2, so a set bit is an opaque
   pixel and the legacy shifter, priority and collision logic is unchanged.
   The planes themselves are only used to look up the 3 bit value of a
   pixel. The RTL keeps them in a ram indexed by a pixel counter. Here they
   are shifted along with sbuf_reg, which gives the same value.
   sbuf_idx_reg is the value of the pixel in sbuf_pixel_reg. */
static uint32_t sbuf_plane0_reg[8];
static uint32_t sbuf_plane1_reg[8];
static uint32_t sbuf_plane2_reg[8];
static uint8_t sbuf_idx_reg[8];
/* RAD Kawari: bit s set when sprite s was loaded with a nonzero extra
   bitplane. Plain C64 sprites have all three planes zero, and shifting zero
   (or taking bit 23 of it) changes nothing, so their plane work is skipped:
   the output is the same, at a fraction of the per-pixel cost. */
static uint8_t sprite_planes_bits;
static uint8_t sbuf_expx_flops;
static uint8_t sbuf_mc_flops;

/* border */
static int border_state = 0;

/* pixel buffer */
static uint8_t render_buffer[8] __attribute__((aligned(8)));
static uint8_t kawari_render_buffer[16];
static uint8_t pri_buffer[8] __attribute__((aligned(8)));
/* non-zero if the hires pixel is a foreground pixel (for collisions) */
static uint8_t kawari_fg_buffer[16];

static uint8_t pixel_buffer[8] __attribute__((aligned(8)));
static uint8_t kawari_pixel_buffer[16];

/* color resolution registers */
static uint8_t cregs[0x30] __attribute__((aligned(16)));   /* 0x2f used */
static uint8_t last_color_reg;
static uint8_t last_color_value;

static unsigned int cycle_flags_pipe;

#ifndef RK_DRAW_SAFE
/* RAD Kawari: eight pixels at a time (2.44).
   The code below keeps the state of the per-pixel code exactly, but works
   out a whole cycle (or the part of it between two register events) with
   bit masks: one bit per pixel, bit 7 = the leftmost, pixel 0. px_expand()
   turns such a mask into a byte mask for eight pixels in a register (the
   leftmost pixel is the lowest byte). Rare cases still go through the
   per-pixel code. RK_DRAW_SAFE leaves all of this out; tools/draw-replay
   compares the two builds. */
#define X1(b, i) ((((b) >> (7 - (i))) & 1) ? 0xffull << (8 * (i)) : 0)
#define X8(b) (X1(b,0)|X1(b,1)|X1(b,2)|X1(b,3)|X1(b,4)|X1(b,5)|X1(b,6)|X1(b,7))
#define X8_4(b) X8(b), X8((b)+1), X8((b)+2), X8((b)+3)
#define X8_16(b) X8_4(b), X8_4((b)+4), X8_4((b)+8), X8_4((b)+12)
#define X8_64(b) X8_16(b), X8_16((b)+16), X8_16((b)+32), X8_16((b)+48)
static const uint64_t px_expand_tab[256] = { X8_64(0), X8_64(64), X8_64(128), X8_64(192) };
static DRAW_INLINE uint64_t px_expand(unsigned bits) { return px_expand_tab[bits & 0xff]; }
static DRAW_INLINE uint64_t px_fill(unsigned c) { return c * 0x0101010101010101ull; }
static DRAW_INLINE uint64_t ld8(const void *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static DRAW_INLINE void st8(void *p, uint64_t v) { memcpy(p, &v, 8); }
/* each of the four bits twice */
static const uint8_t px_double[16] = { 0x00, 0x03, 0x0c, 0x0f, 0x30, 0x33, 0x3c, 0x3f,
                                       0xc0, 0xc3, 0xcc, 0xcf, 0xf0, 0xf3, 0xfc, 0xff };
/* pri_buffer as a pixel mask */
static uint8_t pri_bits;

/* Two-bit pixels from the 8 bits at the top of a shift register, one shift
   per pixel, fetching when the flop is set: masks of the high and low bit.
   next8 are the 8 bits one place further down, held the current pixel. */
static DRAW_INLINE void mc_masks(unsigned top8, unsigned next8, unsigned held, int flop, unsigned *h, unsigned *l)
{
    if (flop) {
        *h = (top8 & 0xaa) | ((top8 & 0xaa) >> 1);
        *l = (top8 & 0x55) | ((top8 & 0x55) << 1);
    } else {
        *h = ((held & 2) << 6) | (((next8 & 0xaa) | ((next8 & 0xaa) >> 1)) >> 1);
        *l = ((held & 1) << 7) | (((next8 & 0x55) | ((next8 & 0x55) << 1)) >> 1);
    }
}
#endif

void vicii_monitor_colreg_store(int reg, int value)
{
    cregs[reg] = value;
    last_color_reg = reg;
    last_color_value = value;
}

#ifdef RK_DRAW_SHADOW
/* Drawing capture (/capture) and the PC replay tool: the state only this
   file holds and that does not settle by itself within a frame. */
void rk_draw_state_get(uint8_t *cr, uint8_t *lcr, uint8_t *lcv, unsigned *cfp)
{
    memcpy(cr, cregs, 0x2f);
    *lcr = last_color_reg;
    *lcv = last_color_value;
    *cfp = cycle_flags_pipe;
}

void rk_draw_state_set(const uint8_t *cr, uint8_t lcr, uint8_t lcv, unsigned cfp)
{
    memcpy(cregs, cr, 0x2f);
    last_color_reg = lcr;
    last_color_value = lcv;
    cycle_flags_pipe = cfp;
}
#endif

/**************************************************************************
 *
 * SECTION  draw_graphics()
 *
 ******/

static const uint8_t colors[] = {
    COL_D021, COL_D021, COL_CBUF, COL_CBUF,         /* ECM=0 BMM=0 MCM=0 */
    COL_D021, COL_D022, COL_D023, COL_CBUF_MC,      /* ECM=0 BMM=0 MCM=1 */
    COL_VBUF_L, COL_VBUF_L, COL_VBUF_H, COL_VBUF_H, /* ECM=0 BMM=1 MCM=0 */
    COL_D021, COL_VBUF_H, COL_VBUF_L, COL_CBUF,     /* ECM=0 BMM=1 MCM=1 */
    COL_D02X_EXT, COL_D02X_EXT, COL_CBUF, COL_CBUF, /* ECM=1 BMM=0 MCM=0 */
    COL_NONE, COL_NONE, COL_NONE, COL_NONE,         /* ECM=1 BMM=0 MCM=1 */
    COL_NONE, COL_NONE, COL_NONE, COL_NONE,         /* ECM=1 BMM=1 MCM=0 */
    COL_NONE, COL_NONE, COL_NONE, COL_NONE          /* ECM=1 BMM=1 MCM=1 */
};

/* Enhanced legacy multicolor char mode for this cycle (see
   vicii_enhanced_mc_char()), worked out once a cycle from this drawing
   state. Calling that function per pixel read core 2's live VIC-II state
   from core 1: a cache line from the other core for every pixel. */
extern int extra_regs_activated;
static int enh_mc_cycle;

static DRAW_INLINE void draw_graphics(int i)
{
    uint8_t px;
    uint8_t cc;
    uint8_t pixel_pri;
    uint8_t vmode;

    /* Load new gbuf/vbuf/cbuf values at offset == xscroll */
    if (i == xscroll_pipe) {
        /* latch values at time xs */
        vbuf_reg = vbuf_pipe1_reg;
        cbuf_reg = cbuf_pipe1_reg;
        gbuf_reg = gbuf_pipe1_reg;
        gbuf_mc_flop = 1;
    }

    /*
     * read pixels depending on video mode
     * mc pixels if MCM=1 and BMM=1, or MCM=1 and cbuf bit 3 = 1
     */
    if (vmode16_pipe2) {
        if ((vmode11_pipe & 0x08) || (cbuf_reg & 0x08)) {
            /* mc pixels */
            if (gbuf_mc_flop) {
                gbuf_pixel_reg = gbuf_reg >> 6;
            }
        } else {
            /* hires pixels */
            gbuf_pixel_reg = (gbuf_reg & 0x80) ? 3 : 0;
        }
    } else {
        /*
         * some kludge magic to fix $d023 glitch at MCM=0 -> 1 during
         * MC and non-MC chars.
         * This is rather ugly. There must be a simpler solution.
         */
        if ((vmode11_pipe & 0x08) || (cbuf_reg & 0x08)) {
            /* hires pixels */
            gbuf_pixel_reg = (gbuf_reg & 0x80) ? 2 : 0;
        } else {
            /* hires pixels */
            gbuf_pixel_reg = (gbuf_reg & 0x80) ? 3 : 0;
        }
    }
    px = gbuf_pixel_reg;

    /* shift the graphics buffer */
    gbuf_reg <<= 1;
    gbuf_mc_flop ^= 1;

    /* Determine pixel color and priority */
    vmode = vmode11_pipe | vmode16_pipe;
    pixel_pri = (px & 0x2);
    cc = colors[vmode | px];

    /* lookup colors and render pixel */
    switch (cc) {
        case COL_NONE:
            cc = 0;
            break;
        case COL_VBUF_L:
            cc = vbuf_reg & 0x0f;
            break;
        case COL_VBUF_H:
            cc = vbuf_reg >> 4;
            break;
        case COL_CBUF:
            cc = cbuf_reg;
            break;
        case COL_CBUF_MC:
            cc = cbuf_reg & 0x07;
            break;
        case COL_D02X_EXT:
            cc = COL_D021 + (vbuf_reg >> 6);
            break;
        default:
            break;
    }

    /*
     * Kawari enhanced legacy multicolor char mode (ECM=0 BMM=0 MCM=1 with
     * extra regs activated and hires mode bits == 111). The lower 3 bits
     * of the color nibble select one of 8 extended palettes of 4 color
     * indices each. Bit 3 still selects 2x wide (all four indices used)
     * or 1x wide pixels (index 1 for set pixels, index 0 for clear
     * pixels). Foreground/background priority is unchanged. Matches
     * pixel_sequencer.v.
     */
#ifdef RK_DRAW_SAFE
    if (vmode == 0x04 && vicii_enhanced_mc_char()) {
#else
    if (vmode == 0x04 && enh_mc_cycle) {
#endif
        if (cbuf_reg & 0x08) {
            cc = vicii_extended_palette(cbuf_reg & 0x07, px);
        } else {
            cc = vicii_extended_palette(cbuf_reg & 0x07, (px & 0x2) ? 1 : 0);
        }
    }

    render_buffer[i] = cc;
    pri_buffer[i] = pixel_pri;
}

static DRAW_INLINE void draw_kawari_graphics(int i, unsigned int cycle_flags)
{
    //int vis_en;
    //vis_en = cycle_is_visible(cycle_flags);

    if (i % 8 == xscroll_pipe) {
       hires_ff = 0;
       hires_valid_latched = hires_valid_pipe1;
       //if (vis_en && vicii.vborder == 0) {
         switch (vicii.hires_mode) {
           case 0b000:
           case 0b001:
              hires_color_data_latched = hires_color_data_pipe1[i/8];
              hires_pixel_data_latched = hires_pixel_data_pipe1[i/8];
              break;
           case 0b100:
              hires2_pixel_data_latched = hires_pixel_data_pipe1[i/8] << 8;
              break;
           default:
              hires2_pixel_data_latched = (hires_color_data_pipe1[i/8] << 8) | hires_pixel_data_pipe1[i/8];
              break;
         }
       //} else {
       //  switch (vicii.hires_mode) {
       //    case 0b000:
       //    case 0b001:
       //       hires_color_data_latched = 0;
       //       hires_pixel_data_latched = 0;
       //       break;
       //    default:
       //       hires2_pixel_data_latched = 55;
       //       break;
       //  }
       //}
    }

    switch (vicii.hires_mode) {
        case 0b000:
        case 0b001:
           hires_pixel_value = (hires_pixel_data_latched & 0x80) ? 1 : 0;
           hires_pixel_valid = hires_valid_latched;
           hires_pixel_data_latched <<= 1;
           break;
        case 0b010:
           // 320x200x16
           if (hires_ff & 1) {
              hires_pixel_value = hires2_pixel_data_latched >> 12;
              hires_pixel_valid = hires_valid_latched;
              hires2_pixel_data_latched <<= 4;
           }
           break;
        case 0b011:
           // 640x200x4
           hires_pixel_value = hires2_pixel_data_latched >> 12;
           hires_pixel_valid = hires_valid_latched;
           hires2_pixel_data_latched <<= 2;
           break;
        case 0b100:
           // 160x200x16
           if (hires_ff == 0) {
              hires_pixel_value = hires2_pixel_data_latched >> 12;
              hires_pixel_valid = hires_valid_latched;
              hires2_pixel_data_latched <<= 4;
           }
           break;
        default:
           break;
    }

    hires_ff = hires_ff + 1;
    hires_ff = hires_ff & 0b11;

    uint8_t hires_color;
    uint8_t hires_blink;
    uint8_t not_hires_blink;
    uint8_t hires_under;
    uint8_t hires_reverse;
    uint8_t blink_flash;
    uint8_t cond1;
    uint8_t cond2;
    uint8_t cond3;
    uint8_t d021;
    uint8_t fg;

    hires_color = hires_color_data_latched & 0xf;

    /*
     * Sprite to background collision policy for hires modes:
     *   text / color cell modes : foreground if the pixel bit is set
     *       (text: also reverse video and underline; blink and cursor
     *        are intentionally ignored)
     *   packed pixel modes : foreground if color != background ($d021)
     * Pixels outside the display window are never foreground.
     */
    d021 = cregs[0x21] & 0xf;
    fg = 0;

    switch (vicii.hires_mode) {
        case 0b000:
           // 000 : Kawari hires text mode
           // Lower 4 bits = color index
           // Bit 6 = reverse video
           // Bit 5 = underline
           // Bit 4 = blink
           hires_blink = hires_color_data_latched & 16 ? 1 : 0;
           not_hires_blink = ~hires_blink & 0b1;
           hires_under = hires_color_data_latched & 32 ? 1 : 0;
           hires_reverse = hires_color_data_latched & 64 ? 1 : 0;
           blink_flash = vicii.hires_blink_ctr & 32 ? 1 : 0;
           cond1 = (hires_blink & blink_flash) | not_hires_blink;
           cond2 = hires_under && vicii.hires_rc == 7;
           cond3 = hires_pixel_value ^ (hires_reverse | hires_cursor_pipe1[i/8]);
           kawari_render_buffer[i] = cond1 ? (cond2 ? hires_color : (cond3 ? hires_color : COL_D021)) : COL_D021;
           fg = cond2 || ((hires_pixel_value & 1) ^ hires_reverse);
           break;
        case 0b001:
           kawari_render_buffer[i] = hires_pixel_value ? hires_color : COL_D021;
           fg = hires_pixel_value & 1;
           break;
        case 0b010:
        case 0b100:
           kawari_render_buffer[i] = hires_pixel_value & 0b1111;
           fg = (hires_pixel_value & 0b1111) != d021;
           break;
        case 0b011:
           kawari_render_buffer[i] = ((vicii.hires_color_base & 0b11) << 2) | (hires_pixel_value >> 2);
           fg = (((vicii.hires_color_base & 0b11) << 2) | ((hires_pixel_value >> 2) & 0b11)) != d021;
           break;
       default:
           break;
    }

    kawari_fg_buffer[i] = (hires_pixel_valid && fg) ? 1 : 0;
}

#ifndef RK_DRAW_SAFE
/* One character's pixels: masks from its shift register, colours from its
   video and colour bytes. */
static DRAW_INLINE uint64_t cell_pixels(unsigned h, unsigned l, unsigned vmode, unsigned vb, unsigned cb)
{
    uint64_t c[4];
    for (int px = 0; px < 4; px++) {
        unsigned cc = colors[vmode | px];
        switch (cc) {
            case COL_NONE: cc = 0; break;
            case COL_VBUF_L: cc = vb & 0x0f; break;
            case COL_VBUF_H: cc = vb >> 4; break;
            case COL_CBUF: cc = cb; break;
            case COL_CBUF_MC: cc = cb & 0x07; break;
            case COL_D02X_EXT: cc = COL_D021 + (vb >> 6); break;
            default: break;
        }
        c[px] = cc;
    }
    const uint64_t eh = px_expand(h), el = px_expand(l);
    return px_fill(c[0]) ^ (el & px_fill(c[0] ^ c[1])) ^ (eh & px_fill(c[0] ^ c[2]))
         ^ (eh & el & px_fill(c[0] ^ c[1] ^ c[2] ^ c[3]));
}

/* draw_graphics() for all eight pixels; the display mode does not change
   during the cycle. */
static DRAW_INLINE void draw_graphics_cycle(void)
{
    const unsigned xs = xscroll_pipe, vmode = vmode11_pipe | vmode16_pipe;
    const int bmm = vmode11_pipe & 0x08, mcm = vmode16_pipe2;
    unsigned h, l, hits = 0;
    uint64_t out = 0;

    if (xs) {
        /* the end of the character already being drawn */
        if (mcm && (bmm || (cbuf_reg & 0x08))) {
            mc_masks(gbuf_reg, gbuf_reg << 1 & 0xff, gbuf_pixel_reg, gbuf_mc_flop, &h, &l);
        } else {
            h = gbuf_reg;
            l = !mcm && (bmm || (cbuf_reg & 0x08)) ? 0 : h;
        }
        const unsigned keep = 0xff00 >> xs & 0xff;
        out = cell_pixels(h, l, vmode, vbuf_reg, cbuf_reg) & px_expand(keep);
        hits = h & keep;
    }
    vbuf_reg = vbuf_pipe1_reg;
    cbuf_reg = cbuf_pipe1_reg;
    const unsigned g = gbuf_pipe1_reg;
    if (mcm && (bmm || (cbuf_reg & 0x08))) {
        mc_masks(g, 0, 0, 1, &h, &l);
    } else {
        h = g;
        l = !mcm && (bmm || (cbuf_reg & 0x08)) ? 0 : h;
    }
    h >>= xs;
    l >>= xs;
    out |= cell_pixels(h, l, vmode, vbuf_reg, cbuf_reg) & px_expand(0xff >> xs);
    hits |= h;
    gbuf_pixel_reg = (h & 1) << 1 | (l & 1);
    gbuf_reg = g << (8 - xs);
    gbuf_mc_flop = 1 ^ (xs & 1);
    st8(render_buffer, out);
    st8(pri_buffer, px_expand(hits) & 0x0202020202020202ull);
    pri_bits = hits;
}
#endif

static DRAW_INLINE void draw_graphics8(unsigned int cycle_flags)
{
    int vis_en;
    /* RAD Kawari: the hires pipeline output is only used while hires is
       enabled; skipping it otherwise saves most of the per-cycle work. */
    const int kh = vicii.hires_enabled;
    enh_mc_cycle = extra_regs_activated && !kh && vicii.hires_mode == 0b111;

    vis_en = cycle_is_visible(cycle_flags);

#ifndef RK_DRAW_SAFE
    if (__builtin_expect(!kh && !enh_mc_cycle && vmode16_pipe == vmode16_pipe2
        && vmode16_pipe == (vicii.regs[0x16] & 0x10) >> 2
        && vmode11_pipe == (vicii.regs[0x11] & 0x60) >> 2, 1)) {
        draw_graphics_cycle();
        goto pipes;
    }
#endif

    /* render pixels */
    /* pixel 0 */
    draw_graphics(0);
    if (kh) draw_kawari_graphics(0, cycle_flags);
    if (kh) draw_kawari_graphics(1, cycle_flags);
    /* pixel 1 */
    draw_graphics(1);
    if (kh) draw_kawari_graphics(2, cycle_flags);
    if (kh) draw_kawari_graphics(3, cycle_flags);
    /* pixel 2 */
    draw_graphics(2);
    if (kh) draw_kawari_graphics(4, cycle_flags);
    if (kh) draw_kawari_graphics(5, cycle_flags);
    /* pixel 3 */
    draw_graphics(3);
    if (kh) draw_kawari_graphics(6, cycle_flags);
    if (kh) draw_kawari_graphics(7, cycle_flags);
    /* pixel 4 */
    vmode16_pipe = ( vicii.regs[0x16] & 0x10 ) >> 2;
    if (vicii.color_latency) {
        /* handle rising edge of internal signal */
        vmode11_pipe |= ( vicii.regs[0x11] & 0x60 ) >> 2;
    }
    draw_graphics(4);
    if (kh) draw_kawari_graphics(8, cycle_flags);
    if (kh) draw_kawari_graphics(9, cycle_flags);
    /* pixel 5 */
    draw_graphics(5);
    if (kh) draw_kawari_graphics(10, cycle_flags);
    if (kh) draw_kawari_graphics(11, cycle_flags);
    /* pixel 6 */
    if (vicii.color_latency) {
        /* handle falling edge of internal signal */
        vmode11_pipe &= ( vicii.regs[0x11] & 0x60 ) >> 2;
    }
    draw_graphics(6);
    if (kh) draw_kawari_graphics(12, cycle_flags);
    if (kh) draw_kawari_graphics(13, cycle_flags);
    /* pixel 7 */
    if (vmode16_pipe && !vmode16_pipe2) {
        gbuf_mc_flop = 0;
    }
    vmode16_pipe2 = vmode16_pipe;
    draw_graphics(7);
    if (kh) draw_kawari_graphics(14, cycle_flags);
    if (kh) draw_kawari_graphics(15, cycle_flags);

    if (!vicii.color_latency) {
        vmode11_pipe = ( vicii.regs[0x11] & 0x60 ) >> 2;
    }
#ifndef RK_DRAW_SAFE
    /* bit 1 of each pri_buffer byte, pixel 0 to bit 7 */
    pri_bits = (ld8(pri_buffer) >> 1 & 0x0101010101010101ull) * 0x8040201008040201ull >> 56;
pipes:
#endif

    /* shift and put the next data into the pipe. */
    vbuf_pipe1_reg = vbuf_pipe0_reg;
    cbuf_pipe1_reg = cbuf_pipe0_reg;
    gbuf_pipe1_reg = gbuf_pipe0_reg;

    // Not sure if we really need these pipes
    hires_pixel_data_pipe1[0] = hires_pixel_data_pipe0[0];
    hires_pixel_data_pipe1[1] = hires_pixel_data_pipe0[1];
    hires_color_data_pipe1[0] = hires_color_data_pipe0[0];
    hires_color_data_pipe1[1] = hires_color_data_pipe0[1];
    hires_cursor_pipe1[0] = hires_cursor_pipe0[0];
    hires_cursor_pipe1[1] = hires_cursor_pipe0[1];
    hires_valid_pipe1 = hires_valid_pipe0;


    /* this makes sure gbuf is 0 outside the visible area
       It should probably be done somewhere around the fetch instead */
    if (vis_en && vicii.vborder == 0) {
        gbuf_pipe0_reg = vicii.gbuf;
        xscroll_pipe = vicii.regs[0x16] & 0x07;

        hires_pixel_data_pipe0[0] = vicii.hires_pixel_data[0];
        hires_pixel_data_pipe0[1] = vicii.hires_pixel_data[1];
        hires_color_data_pipe0[0] = vicii.hires_color_data[0];
        hires_color_data_pipe0[1] = vicii.hires_color_data[1];
        hires_cursor_pipe0[0] = vicii.hires_cursor[0];
        hires_cursor_pipe0[1] = vicii.hires_cursor[1];
        hires_valid_pipe0 = 1;
    } else {
        gbuf_pipe0_reg = 0;
        hires_valid_pipe0 = 0;

        hires_pixel_data_pipe0[0] = 0;
        hires_pixel_data_pipe0[1] = 0;
        hires_color_data_pipe0[0] = 0;
        hires_color_data_pipe0[1] = 0;
    }

    /* Only update vbuf and cbuf registers in the display state. */
    if (vis_en && vicii.vborder == 0) {
        if (!vicii.idle_state) {
#ifdef RK_DRAW_SHADOW
            /* second-core build: core 0 sends the bytes for this cycle */
            vbuf_pipe0_reg = rk_draw_vbuf;
            cbuf_pipe0_reg = rk_draw_cbuf;
#else
            vbuf_pipe0_reg = vicii.vbuf[dmli];
            cbuf_pipe0_reg = vicii.cbuf[dmli];
#endif
            dmli++;
        } else {
            vbuf_pipe0_reg = 0;
            cbuf_pipe0_reg = 0;
        }
    } else {
        dmli = 0;
    }
}



/**************************************************************************
 *
 * SECTION  draw_sprites()
 *
 ******/
static DRAW_INLINE uint8_t get_trigger_candidates(int xpos)
{
    int s;
    uint8_t candidate_bits = 0;

    /* check for partial xpos match */
    for (s = 0; s < 8; s++) {
        if ((xpos & 0x1f8) == (sprite_x_pipe[s] & 0x1f8)) {
            candidate_bits |= 1 << s;
        }
    }
    return candidate_bits;
}

static DRAW_INLINE void trigger_sprites(int xpos, uint8_t candidate_bits)
{
    int s;

    /* do nothing if no sprites are candidates or pending */
    if (!candidate_bits || !sprite_pending_bits) {
        return;
    }

    /* check for pending */
    for (s = 0; s < 8; s++) {
        uint8_t m = 1 << s;

        /* start rendering on position match */
        if ((candidate_bits & m) && (sprite_pending_bits & m) && !(sprite_active_bits & m) && !(sprite_halt_bits & m)) {
            if (xpos == sprite_x_pipe[s]) {
                sbuf_expx_flops |= m;
                sbuf_mc_flops |= m;
                sprite_active_bits |= m;
            }
        }
    }
}

static DRAW_INLINE void draw_sprites(int i)
{
    int s;
    int active_sprite;
    uint8_t collision_mask;

    /* do nothing if all sprites are inactive */
    if (!sprite_active_bits) {
        return;
    }

    /* check for active sprites: only the active ones, highest number first
       as before (the lowest numbered sprite with a pixel wins) */
    active_sprite = -1;
    collision_mask = 0;
#ifdef RK_DRAW_SAFE
    /* comparison build: the loop as in 2.00 */
    for (s = 7; s >= 0; --s) {
        uint8_t m = 1 << s;

        if (sprite_active_bits & m) {
#else
    for (unsigned todo = sprite_active_bits; todo; ) {
        s = 31 - __builtin_clz(todo);
        uint8_t m = 1 << s;
        todo &= ~m;

        {
#endif
            /* render pixels if shift register or pixel reg still contains data */
            if (sbuf_reg[s] || sbuf_pixel_reg[s]) {
                if (!(sprite_halt_bits & m)) {
                    if (sbuf_expx_flops & m) {
                        if (sprite_mc_bits & m) {
                            if (sbuf_mc_flops & m) {
                                /* fetch 2 bits */
                                sbuf_pixel_reg[s] = (uint8_t)((sbuf_reg[s] >> 22) & 0x03);
                            }
                            sbuf_mc_flops ^= m;
                        } else {
                            /* fetch 1 bit and make it 0 or 2 */
                            sbuf_pixel_reg[s] = (uint8_t)(((sbuf_reg[s] >> 23) & 0x01 ) << 1);
                        }
                        /* 3 bit value of the pixel being shifted out. Only
                           used if the sprite is shown as enhanced. */
                        if (sprite_planes_bits & m) {
                            sbuf_idx_reg[s] = (uint8_t)(
                                (((sbuf_plane2_reg[s] >> 23) & 0x01) << 2) |
                                (((sbuf_plane1_reg[s] >> 23) & 0x01) << 1) |
                                ((sbuf_plane0_reg[s] >> 23) & 0x01));
                        } else {
                            sbuf_idx_reg[s] = 0;
                        }
                    }

                    /* shift the sprite buffer and handle expansion flags */
                    if (sbuf_expx_flops & m) {
                        sbuf_reg[s] <<= 1;
                        if (sprite_planes_bits & m) {
                            sbuf_plane0_reg[s] = (sbuf_plane0_reg[s] << 1) & 0xffffff;
                            sbuf_plane1_reg[s] = (sbuf_plane1_reg[s] << 1) & 0xffffff;
                            sbuf_plane2_reg[s] = (sbuf_plane2_reg[s] << 1) & 0xffffff;
                        }
                    }
                    if (sprite_expx_bits & m) {
                        sbuf_expx_flops ^= m;
                    } else {
                        sbuf_expx_flops |= m;
                    }
                }

                /*
                 * set collision mask bits and determine the highest
                 * priority sprite number that has a pixel.
                 */
                if (sbuf_pixel_reg[s]) {
                    active_sprite = s;
                    collision_mask |= m;
                }
            } else {
                sprite_active_bits &= ~m;
            }
        }
    }

    if (collision_mask) {
        uint8_t pixel_pri = pri_buffer[i];
        int as = active_sprite;
        uint8_t spri = sprite_pri_bits & (1 << as);
        if (!(pixel_pri && spri)) {
            switch (sbuf_pixel_reg[as]) {
                case 1:
                    render_buffer[i] = COL_D025;
                    kawari_render_buffer[i*2] = COL_D025;
                    kawari_render_buffer[i*2+1] = COL_D025;
                    break;
                case 2:
                    /* Shown as enhanced if the sprite's SPRITE_ENH bit
                       is set and its multicolor bit is clear now. An
                       opaque enhanced pixel never has the value 0. */
                    if (sbuf_idx_reg[as] && (vicii_sprite_enh() & (1 << as))
                        && !(sprite_mc_bits & (1 << as))) {
                        uint8_t c = COL_ENH_SPRITE | (as << 3) | sbuf_idx_reg[as];
                        render_buffer[i] = c;
                        kawari_render_buffer[i*2] = c;
                        kawari_render_buffer[i*2+1] = c;
                        break;
                    }
                    render_buffer[i] = COL_D027 + as;
                    kawari_render_buffer[i*2] = COL_D027 + as;
                    kawari_render_buffer[i*2+1] = COL_D027 + as;
                    break;
                case 3:
                    render_buffer[i] = COL_D026;
                    kawari_render_buffer[i*2] = COL_D026;
                    kawari_render_buffer[i*2+1] = COL_D026;
                    break;
                default:
                    break;
            }
        }
        /* if there was a foreground pixel, trigger collision */
        /* In hires modes, each sprite pixel covers two hires pixels and
           a collision triggers if either one is a foreground pixel. */
        if (vicii.hires_enabled ?
                (kawari_fg_buffer[i * 2] | kawari_fg_buffer[i * 2 + 1]) :
                pixel_pri) {
            vicii.sprite_background_collisions |= collision_mask;
        }
    }

    /* if 2 or more bits are set, trigger collisions */
    if (collision_mask & (collision_mask - 1)) {
        vicii.sprite_sprite_collisions |= collision_mask;
    }
}


static DRAW_INLINE void update_sprite_mc_bits_6569(void)
{
    uint8_t next_mc_bits = vicii.regs[0x1c];
    uint8_t toggled = next_mc_bits ^ sprite_mc_bits;

    sbuf_mc_flops &= ~toggled;
    sprite_mc_bits = next_mc_bits;
}

static DRAW_INLINE void update_sprite_mc_bits_8565(void)
{
    uint8_t next_mc_bits = vicii.regs[0x1c];
    uint8_t toggled = next_mc_bits ^ sprite_mc_bits;

    sbuf_mc_flops ^= toggled & (~sbuf_expx_flops);
    sprite_mc_bits = next_mc_bits;
}

static DRAW_INLINE void update_sprite_data(unsigned int cycle_flags)
{
    if (cycle_is_sprite_dma1_dma2(cycle_flags)) {
        int s = cycle_get_sprite_num(cycle_flags);
        sbuf_reg[s] = vicii.sprite[s].data;
        sbuf_plane0_reg[s] = vicii.sprite[s].plane0;
        sbuf_plane1_reg[s] = vicii.sprite[s].plane1;
        sbuf_plane2_reg[s] = vicii.sprite[s].plane2;
#ifdef RK_DRAW_SAFE
        sprite_planes_bits |= 1 << s;   /* comparison build: planes always shifted, as in 2.00 */
#else
        if (sbuf_plane0_reg[s] | sbuf_plane1_reg[s] | sbuf_plane2_reg[s]) sprite_planes_bits |= 1 << s;
        else sprite_planes_bits &= ~(1 << s);
#endif
    }
}

static DRAW_INLINE void update_sprite_xpos(void)
{
    int s;
    for (s = 0; s < 8; s++) {
        sprite_x_pipe[s] = vicii.sprite[s].x;
    }
}



#ifndef RK_DRAW_SAFE
/* Pixels a..b-1, one at a time: the cases draw_sprite_span() leaves. */
static __attribute__((noinline)) void draw_sprite_pixels(int a, int b, int xpos)
{
    const uint8_t candidate_bits = get_trigger_candidates(xpos);
    for (int i = a; i < b; i++) {
        trigger_sprites(xpos + i, candidate_bits);
        draw_sprites(i);
    }
}

/* Pixels a..b-1 of a cycle, with no register or DMA event in between. */
static void draw_sprite_span(int a, int b, int xpos)
{
    uint8_t opaque[8], start[8];
    unsigned fresh = 0, seen = 0, multi = 0, shown = 0, mc1 = 0, mc3 = 0;
    uint64_t own = 0;

    /* sprites whose X position is reached */
    for (unsigned todo = sprite_pending_bits & (uint8_t)~sprite_halt_bits; todo; todo &= todo - 1) {
        const int s = __builtin_ctz(todo);
        const unsigned off = (unsigned)(sprite_x_pipe[s] - xpos);
        if (off - a < (unsigned)(b - a)) {
            if (sprite_active_bits & (1 << s)) {   /* may end and start again */
                draw_sprite_pixels(a, b, xpos);
                return;
            }
            fresh |= 1 << s;
            start[s] = off;
        }
    }
    const unsigned act = sprite_active_bits | fresh;
    if (!act) {
        return;
    }
    if (vicii.hires_enabled || (act & sprite_planes_bits)
        || (sprite_active_bits & (uint8_t)~(sprite_expx_bits | sbuf_expx_flops | sprite_halt_bits))) {
        draw_sprite_pixels(a, b, xpos);
        return;
    }
    sbuf_expx_flops |= fresh;
    sbuf_mc_flops |= fresh;
    sprite_active_bits = act;

    /* lowest number first: the first sprite with a pixel wins */
    for (unsigned todo = act; todo; todo &= todo - 1) {
        const int s = __builtin_ctz(todo);
        const unsigned m = 1u << s;
        const int from = fresh & m ? start[s] : a;
        const int n = b - from;
        const uint32_t reg = sbuf_reg[s];
        const unsigned held = sbuf_pixel_reg[s];
        unsigned h, l;

        if (sprite_halt_bits & m) {
            opaque[s] = 0;
            if (!(reg | held)) {
                sprite_active_bits &= ~m;
                continue;
            }
            h = held & 2 ? 0xff >> (8 - n) : 0;
            l = held & 1 ? 0xff >> (8 - n) : 0;
        } else {
            const int expx = (sprite_expx_bits & m) != 0, mc = (sprite_mc_bits & m) != 0;
            const int flop = !expx || (sbuf_expx_flops & m);
            const int shifts = expx ? (n + flop) >> 1 : n;
            /* did the last pixel shift? */
            const int last = expx ? flop ^ ((n - 1) & 1) : 1;
            if (mc) {
                mc_masks(reg >> 16 & 0xff, reg >> 15 & 0xff, held, (sbuf_mc_flops & m) != 0, &h, &l);
                if (shifts & 1) {
                    sbuf_mc_flops ^= m;
                }
            } else {
                h = reg >> 16 & 0xff;
                l = 0;
            }
            if (expx) {
                h = px_double[h >> 4];
                l = px_double[l >> 4];
                if (!flop) {
                    h = (held & 2) << 6 | h >> 1;
                    l = (held & 1) << 7 | l >> 1;
                }
                if (n & 1) {
                    sbuf_expx_flops ^= m;
                }
            }
            h >>= 8 - n;
            l >>= 8 - n;
            /* a sprite ends at the first pixel that finds both registers empty */
            if (!(reg << (shifts - last)) && !(n > 1 ? (h | l) & 2 : held)) {
                sprite_active_bits &= ~m;
            }
            sbuf_reg[s] = reg << shifts;
            sbuf_pixel_reg[s] = (h & 1) << 1 | (l & 1);
            if (shifts) {
                sbuf_idx_reg[s] = 0;
            }
        }
        h <<= 8 - b;
        l <<= 8 - b;
        const unsigned op = h | l;
        opaque[s] = op;
        unsigned vis = op & ~seen;
        multi |= op & seen;
        seen |= op;
        if (sprite_pri_bits & m) {
            vis &= ~pri_bits;
        }
        shown |= vis;
        own |= px_expand(vis & h & ~l) & px_fill(COL_D027 + s);
        mc1 |= vis & l & ~h;
        mc3 |= vis & l & h;
    }

    if (shown) {
        uint64_t v = (ld8(render_buffer) & ~px_expand(shown)) | own;
        if (mc1 | mc3) {
            v |= (px_expand(mc1) & px_fill(COL_D025)) | (px_expand(mc3) & px_fill(COL_D026));
        }
        st8(render_buffer, v);
    }
    const unsigned back = seen & pri_bits;
    if (multi | back) {
        for (unsigned todo = act; todo; todo &= todo - 1) {
            const int s = __builtin_ctz(todo);
            if (opaque[s] & multi) vicii.sprite_sprite_collisions |= 1 << s;
            if (opaque[s] & back) vicii.sprite_background_collisions |= 1 << s;
        }
    }
}

/* The same events at the same pixels as the per-pixel version below. */
static DRAW_INLINE void draw_sprites8(unsigned int cycle_flags)
{
    const int xpos = cycle_get_xpos(cycle_flags);
    unsigned ptr = 0, dma = 0;
    int at = 0;
#define SPAN_TO(p) do { if (at < (p)) { \
        if (sprite_active_bits | sprite_pending_bits) draw_sprite_span(at, (p), xpos); \
        at = (p); } } while (0)

    if (cycle_is_sprite_ptr_dma0(cycle_flags)) {
        ptr = 1 << cycle_get_sprite_num(cycle_flags);
    }
    if (cycle_is_sprite_dma1_dma2(cycle_flags)) {
        dma = 1 << cycle_get_sprite_num(cycle_flags);
    }
    if (dma) {
        SPAN_TO(2);
        sprite_active_bits &= ~dma;
    }
    if (ptr) {
        SPAN_TO(3);
        sprite_halt_bits |= ptr;
    }
    if (cycle_is_check_spr_disp(cycle_flags) && sprite_pending_bits != vicii.sprite_display_bits) {
        SPAN_TO(4);
        sprite_pending_bits = vicii.sprite_display_bits;
    }
    if (dma) {
        SPAN_TO(4);
        update_sprite_data(cycle_flags);
    }
    if (!vicii.color_latency && sprite_mc_bits != vicii.regs[0x1c]) {
        SPAN_TO(6);
        update_sprite_mc_bits_8565();
    }
    if (sprite_pri_bits != vicii.regs[0x1b] || sprite_expx_bits != vicii.regs[0x1d]) {
        SPAN_TO(6);
        sprite_pri_bits = vicii.regs[0x1b];
        sprite_expx_bits = vicii.regs[0x1d];
    }
    if (vicii.color_latency && sprite_mc_bits != vicii.regs[0x1c]) {
        SPAN_TO(7);
        update_sprite_mc_bits_6569();
    }
    if (dma) {
        SPAN_TO(7);
        sprite_halt_bits &= ~dma;
    }
    SPAN_TO(8);
#undef SPAN_TO

    /* pipe xpos */
    update_sprite_xpos();
}
#else
static DRAW_INLINE void draw_sprites8(unsigned int cycle_flags)
{
    uint8_t candidate_bits;
    uint8_t dma_cycle_0 = 0;
    uint8_t dma_cycle_2 = 0;
    int xpos;
    int spr_en;

    xpos = cycle_get_xpos(cycle_flags);

    spr_en = cycle_is_check_spr_disp(cycle_flags);

    if (cycle_is_sprite_ptr_dma0(cycle_flags)) {
        dma_cycle_0 = 1 << cycle_get_sprite_num(cycle_flags);
    }
    if (cycle_is_sprite_dma1_dma2(cycle_flags)) {
        dma_cycle_2 = 1 << cycle_get_sprite_num(cycle_flags);
    }
    candidate_bits = get_trigger_candidates(xpos);

    /* process and render sprites */
    /* pixel 0 */
    trigger_sprites(xpos + 0, candidate_bits);
    draw_sprites(0);
    /* pixel 1 */
    trigger_sprites(xpos + 1, candidate_bits);
    draw_sprites(1);
    /* pixel 2 */
    sprite_active_bits &= ~dma_cycle_2;
    trigger_sprites(xpos + 2, candidate_bits);
    draw_sprites(2);
    /* pixel 3 */
    sprite_halt_bits |= dma_cycle_0;
    trigger_sprites(xpos + 3, candidate_bits);
    draw_sprites(3);
    /* pixel 4 */
    if (spr_en) {
        sprite_pending_bits = vicii.sprite_display_bits;
    }
    update_sprite_data(cycle_flags);
    trigger_sprites(xpos + 4, candidate_bits);
    draw_sprites(4);
    /* pixel 5 */
    trigger_sprites(xpos + 5, candidate_bits);
    draw_sprites(5);
    /* pixel 6 */
    if (!vicii.color_latency) {
        update_sprite_mc_bits_8565();
    }
    sprite_pri_bits = vicii.regs[0x1b];
    sprite_expx_bits = vicii.regs[0x1d];
    trigger_sprites(xpos + 6, candidate_bits);
    draw_sprites(6);
    /* pixel 7 */
    if (vicii.color_latency) {
        update_sprite_mc_bits_6569();
    }
    sprite_halt_bits &= ~dma_cycle_2;
    trigger_sprites(xpos + 7, candidate_bits);
    draw_sprites(7);

    /* pipe xpos */
    update_sprite_xpos();
}
#endif


/**************************************************************************
 *
 * SECTION  draw_border()
 *
 ******/

static DRAW_INLINE void draw_border8(void)
{
    uint8_t csel = vicii.regs[0x16] & 0x8;

#if 1
    /* early exit for the no border case */
    if (!(border_state || vicii.main_border)) {
        return;
    }
    /* early exit for the continuous border case */
    if (border_state && vicii.main_border) {
        memset(render_buffer, COL_D020, 8);
        memset(kawari_render_buffer, COL_D020, 16);
        return;
    }
#endif

    /*
     * normal border handling in case there was a transition
     * (the code below can handle all border logic)
     */
    if (csel) {
        if (border_state) {
            memset(render_buffer, COL_D020, 8);
            memset(kawari_render_buffer, COL_D020, 16);
        }
        border_state = vicii.main_border;
    } else {
        if (border_state) {
            memset(render_buffer, COL_D020, 7);
            memset(kawari_render_buffer, COL_D020, 15);
        }
        border_state = vicii.main_border;
        if (border_state) {
            render_buffer[7] = COL_D020;
            kawari_render_buffer[15] = COL_D020;
        }
    }
}


/**************************************************************************
 *
 * SECTION  draw_colors()
 *
 ******/

/* Resolve a render buffer value to a color index. For a Kawari enhanced
   sprite pixel, the low 3 bits of the sprite's color register select the
   starting palette p and the pixel value v (1-7) selects one of the 8
   extended palette entries starting there: flat entry {p + v[2], v[1:0]},
   wrapping at 32. Matches pixel_sequencer.v. */
static DRAW_INLINE uint8_t resolve_color(uint8_t c)
{
    if (c & COL_ENH_SPRITE) {
        int v = c & 0x07;
        int p = cregs[COL_D027 + ((c >> 3) & 0x07)] & 0x07;
        return vicii_extended_palette((p + (v >> 2)) & 0x07, v & 0x03);
    }
    return cregs[c];
}

#ifndef RK_DRAW_SAFE
#ifdef __aarch64__
#include <arm_neon.h>
#endif
/* draw_colors_6569/8565() for all eight pixels. False: enhanced sprite
   pixels are waiting, which need the per-pixel code. */
static DRAW_INLINE int draw_colors_cycle(int offs)
{
    const uint64_t in = ld8(pixel_buffer), next = ld8(render_buffer);
    uint64_t out;

    if ((in | next) & px_fill(COL_ENH_SPRITE)) {
        return 0;
    }
#ifdef __aarch64__
    /* cregs has 0x2f entries and one byte of padding */
    const uint8x16x3_t map = vld1q_u8_x3(cregs);
    out = vget_lane_u64(vreinterpret_u64_u8(vqtbl3_u8(map, vcreate_u8(in))), 0);
#else
    out = 0;
    for (int i = 0; i < 8; i++) {
        out |= (uint64_t)cregs[in >> (8 * i) & 0xff] << (8 * i);
    }
#endif
    if (vicii.color_latency) {
        /* the first pixel was resolved a cycle ago */
        out = (out & ~0xffull) | (in & 0xff);
        st8(pixel_buffer, (next & ~0xffull) | cregs[next & 0xff]);
    } else {
        if ((in & 0xff) == last_color_reg) {      /* grey dot */
            out = (out & ~0xffull) | 0x0f;
        }
        st8(pixel_buffer, next);
    }
#ifdef __aarch64__
    const uint8x8_t o = vcreate_u8(out);
    vst1q_u8(&vicii.dbuf[offs], vcombine_u8(vzip1_u8(o, o), vzip2_u8(o, o)));
#else
    for (int i = 0; i < 8; i++) {
        vicii.dbuf[offs + i * 2] = vicii.dbuf[offs + i * 2 + 1] = out >> (8 * i);
    }
#endif
    return 1;
}
#endif

/* used by draw_colors8() */
static DRAW_INLINE void update_cregs(void)
{
    last_color_reg = vicii.last_color_reg;
    last_color_value = vicii.last_color_value;
    vicii.last_color_reg = 0xff;
}

static DRAW_INLINE void draw_colors_6569(int offs, int i)
{
    int lookup_index;

    /* resolve any unresolved colors */
    lookup_index = (i + 1) & 0x07;
    pixel_buffer[lookup_index] = resolve_color(pixel_buffer[lookup_index]);

    /* draw pixel to buffer */
    // Doubled up for kawari
    vicii.dbuf[offs + i*2] = pixel_buffer[i];
    vicii.dbuf[offs + i*2+1] = pixel_buffer[i];

    pixel_buffer[i] = render_buffer[i];
}

static DRAW_INLINE void draw_colors_8565(int offs, int i)
{
    int lookup_index;

    lookup_index = i;
    /* resolve any unresolved colors */

    /* special case for grey dot handling */
    if (i == 0 && pixel_buffer[lookup_index] == last_color_reg) {
        pixel_buffer[lookup_index] = 0x0f;
    } else {
        pixel_buffer[lookup_index] = resolve_color(pixel_buffer[lookup_index]);
    }

    /* draw pixel to buffer */
    // Doubled up for kawari
    vicii.dbuf[offs + i*2] = pixel_buffer[i];
    vicii.dbuf[offs + i*2+1] = pixel_buffer[i];

    pixel_buffer[i] = render_buffer[i];
}

static DRAW_INLINE void draw_colors_6569_kawari(int offs, int i)
{
    int lookup_index;

    /* resolve any unresolved colors */
    lookup_index = (i + 1) & 0x0f;
    kawari_pixel_buffer[lookup_index] = resolve_color(kawari_pixel_buffer[lookup_index]);

    /* draw pixel to buffer */
    vicii.dbuf[offs + i] = kawari_pixel_buffer[i];

    kawari_pixel_buffer[i] = kawari_render_buffer[i];
}

static DRAW_INLINE void draw_colors_8565_kawari(int offs, int i)
{
    int lookup_index;

    lookup_index = i;
    /* resolve any unresolved colors */

    kawari_pixel_buffer[lookup_index] = resolve_color(kawari_pixel_buffer[lookup_index]);

    /* draw pixel to buffer */
    vicii.dbuf[offs + i] = kawari_pixel_buffer[i];

    kawari_pixel_buffer[i] = kawari_render_buffer[i];
}

#ifdef RK_DRAW_SHADOW
extern uint16_t rk_cev_d[];             /* the drawing core's own copy */
extern unsigned rk_cev_dn;
#define rk_cev rk_cev_d
#define rk_cev_n rk_cev_dn
#endif

static DRAW_INLINE void cev_apply(unsigned e)
{
    cregs[0x20 + (e >> 4 & 0x0f)] = (uint8_t)(e & 0x0f);
}

#ifndef RK_DRAW_SAFE
/* As draw_colors_cycle(), with colour changes within the cycle (turbo): each
   one recolours the pixels of its register from its place on. */
static DRAW_INLINE int draw_colors_turbo8(int offs)
{
    const uint64_t in = ld8(pixel_buffer), next = ld8(render_buffer);
    const unsigned n = rk_cev_n, late = vicii.color_latency ? 1 : 0;    /* 6569: resolved one pixel ahead */
    uint64_t out;

    if ((in | next) & px_fill(COL_ENH_SPRITE)) return 0;
#ifdef __aarch64__
    const uint8x8_t vin = vcreate_u8(in);
    uint8x8_t vo = vqtbl3_u8(vld1q_u8_x3(cregs), vin);
    for (unsigned k = 0; k < n; k++) {
        const unsigned e = rk_cev[k], r = 0x20 + (e >> 4 & 15), pos = (e >> 8) + late;
        const uint64_t from = pos < 8 ? ~0ull << (8 * pos) : 0;
        vo = vbsl_u8(vand_u8(vceq_u8(vin, vdup_n_u8((uint8_t)r)), vcreate_u8(from)), vdup_n_u8(e & 15), vo);
        cregs[r] = (uint8_t)(e & 15);
    }
    out = vget_lane_u64(vreinterpret_u64_u8(vo), 0);
#else
    uint8_t px[8];
    for (unsigned i = 0; i < 8; i++) px[i] = cregs[in >> (8 * i) & 0xff];
    for (unsigned k = 0; k < n; k++) {
        const unsigned e = rk_cev[k], r = 0x20 + (e >> 4 & 15);
        for (unsigned i = (e >> 8) + late; i < 8; i++) if ((in >> (8 * i) & 0xff) == r) px[i] = (uint8_t)(e & 15);
        cregs[r] = (uint8_t)(e & 15);
    }
    out = ld8(px);
#endif
    rk_cev_n = 0;
    if (late) {
        out = (out & ~0xffull) | (in & 0xff);
        st8(pixel_buffer, (next & ~0xffull) | cregs[next & 0xff]);
    } else {
        if ((in & 0xff) == last_color_reg) out = (out & ~0xffull) | 0x0f;
        st8(pixel_buffer, next);
    }
#ifdef __aarch64__
    const uint8x8_t o = vcreate_u8(out);
    vst1q_u8(&vicii.dbuf[offs], vcombine_u8(vzip1_u8(o, o), vzip2_u8(o, o)));
#else
    for (int i = 0; i < 8; i++) vicii.dbuf[offs + i * 2] = vicii.dbuf[offs + i * 2 + 1] = out >> (8 * i);
#endif
    return 1;
}
#endif

/* The CPU changed colours within this cycle (turbo). */
static __attribute__((noinline)) void draw_colors_turbo(int offs)
{
    const unsigned n = rk_cev_n;
    unsigned k = 0;
    uint8_t before[0x2f];

    if (vicii.hires_enabled) memcpy(before, cregs, sizeof before);
    for (int i = 0; i < 8; i++) {
        while (k < n && (unsigned)(rk_cev[k] >> 8) <= (unsigned)i) cev_apply(rk_cev[k++]);
        if (vicii.color_latency) draw_colors_6569(offs, i);
        else draw_colors_8565(offs, i);
    }
    if (vicii.hires_enabled) {
        memcpy(cregs, before, sizeof before);
        k = 0;
        for (int i = 0; i < 16; i++) {
            while (k < n && (unsigned)(rk_cev[k] >> 8) * 2 <= (unsigned)i) cev_apply(rk_cev[k++]);
            if (vicii.color_latency) draw_colors_6569_kawari(offs, i);
            else draw_colors_8565_kawari(offs, i);
        }
    }
    while (k < n) cev_apply(rk_cev[k++]);
    rk_cev_n = 0;
}

static DRAW_INLINE void draw_colors8(void)
{
    int offs = vicii.dbuf_offset;

    /* guard (could possibly be removed) */
    if (offs > VICII_DRAW_BUFFER_SIZE - 8) {
        return;
    }

    /* update color register (if written) */
    if (last_color_reg != 0xff) {
        cregs[last_color_reg] = last_color_value;
    }

    if (__builtin_expect(rk_cev_n != 0, 0)) {
#ifndef RK_DRAW_SAFE
        if (vicii.hires_enabled || !draw_colors_turbo8(offs))
#endif
            draw_colors_turbo(offs);
        vicii.dbuf_offset += 16;
        update_cregs();
        return;
    }

#ifndef RK_DRAW_SAFE
    if (!vicii.hires_enabled && draw_colors_cycle(offs)) {
        vicii.dbuf_offset += 16;
        update_cregs();
        return;
    }
#endif

    /* render pixels */
    if (vicii.color_latency) {
        draw_colors_6569(offs, 0);
        draw_colors_6569(offs, 1);
        draw_colors_6569(offs, 2);
        draw_colors_6569(offs, 3);
        draw_colors_6569(offs, 4);
        draw_colors_6569(offs, 5);
        draw_colors_6569(offs, 6);
        draw_colors_6569(offs, 7);

        if (vicii.hires_enabled) {
            draw_colors_6569_kawari(offs, 0);
            draw_colors_6569_kawari(offs, 1);
            draw_colors_6569_kawari(offs, 2);
            draw_colors_6569_kawari(offs, 3);
            draw_colors_6569_kawari(offs, 4);
            draw_colors_6569_kawari(offs, 5);
            draw_colors_6569_kawari(offs, 6);
            draw_colors_6569_kawari(offs, 7);
            draw_colors_6569_kawari(offs, 8);
            draw_colors_6569_kawari(offs, 9);
            draw_colors_6569_kawari(offs, 10);
            draw_colors_6569_kawari(offs, 11);
            draw_colors_6569_kawari(offs, 12);
            draw_colors_6569_kawari(offs, 13);
            draw_colors_6569_kawari(offs, 14);
            draw_colors_6569_kawari(offs, 15);
        }
    } else {
        draw_colors_8565(offs, 0);
        draw_colors_8565(offs, 1);
        draw_colors_8565(offs, 2);
        draw_colors_8565(offs, 3);
        draw_colors_8565(offs, 4);
        draw_colors_8565(offs, 5);
        draw_colors_8565(offs, 6);
        draw_colors_8565(offs, 7);

        if (vicii.hires_enabled) {
            draw_colors_8565_kawari(offs, 0);
            draw_colors_8565_kawari(offs, 1);
            draw_colors_8565_kawari(offs, 2);
            draw_colors_8565_kawari(offs, 3);
            draw_colors_8565_kawari(offs, 4);
            draw_colors_8565_kawari(offs, 5);
            draw_colors_8565_kawari(offs, 6);
            draw_colors_8565_kawari(offs, 7);
            draw_colors_8565_kawari(offs, 8);
            draw_colors_8565_kawari(offs, 9);
            draw_colors_8565_kawari(offs, 10);
            draw_colors_8565_kawari(offs, 11);
            draw_colors_8565_kawari(offs, 12);
            draw_colors_8565_kawari(offs, 13);
            draw_colors_8565_kawari(offs, 14);
            draw_colors_8565_kawari(offs, 15);
        }
    }

    // Kawari can do up to 16 pixels per cycle
    vicii.dbuf_offset += 16;

    update_cregs();
}


/**************************************************************************
 *
 * SECTION  vicii_draw_cycle()
 *
 ******/

/* RAD Kawari: pixels outside the window the machine shows (raster lines
   16..287, dbuf 208..975 = raster cycles 14..61) are never displayed. For
   those cycles only the sprite sequencer runs (its state, and sprite-sprite
   collisions, stay exact); graphics, border and colour output are skipped.
   Full drawing restarts three cycles before the window to refill the
   pipelines. Sprite-background collisions are not detected in hidden areas. */
#ifndef RK_DRAW_ALL
#define RK_DRAW_FIRST_LINE 16
#define RK_DRAW_LAST_LINE  288
#define RK_DRAW_FIRST_CYCLE 11
#define RK_DRAW_LAST_CYCLE  61
#endif

extern int kawari_draw_enabled;

#if defined(RK_DRAW_SHADOW) && defined(__aarch64__)
/* Core 1 stage profile (ARM cycles), on with /cia?c1stage=1: [0] hidden
   cycles, [1] graphics, [2] sprites, [3] border, [4] colours, [5] calls. */
volatile int rk_c1stage_on;
unsigned long long rk_c1stage[6];
static inline unsigned long long st_now(void) { unsigned long long v; __asm__ volatile("mrs %0, pmccntr_el0" : "=r"(v)); return v; }
#define ST_BEGIN unsigned long long st_t = 0; const int st_on = rk_c1stage_on; if (st_on) { st_t = st_now(); rk_c1stage[5]++; }
#define ST(i) do { if (st_on) { const unsigned long long _n = st_now(); rk_c1stage[i] += _n - st_t; st_t = _n; } } while (0)
#else
#define ST_BEGIN
#define ST(i) do { } while (0)
#endif

void vicii_draw_cycle(void)
{
    ST_BEGIN
    /* reset rendering on raster cycle 1 */
    if (vicii.raster_cycle == 1) {
        vicii.dbuf_offset = 0;
    }

#ifndef RK_DRAW_SHADOW
    if (!kawari_draw_enabled) {
        rk_cev_n = 0;
        cycle_flags_pipe = vicii.cycle_flags;
        return;
    }
#endif

#ifndef RK_DRAW_ALL
    if (vicii.raster_line < RK_DRAW_FIRST_LINE || vicii.raster_line >= RK_DRAW_LAST_LINE
        || vicii.raster_cycle < RK_DRAW_FIRST_CYCLE || vicii.raster_cycle > RK_DRAW_LAST_CYCLE) {
        if (sprite_active_bits | sprite_pending_bits) {
            memset(pri_buffer, 0, sizeof pri_buffer);
#ifndef RK_DRAW_SAFE
            pri_bits = 0;
#endif
            memset(kawari_fg_buffer, 0, sizeof kawari_fg_buffer);
        }
        draw_sprites8(cycle_flags_pipe);
        if (last_color_reg != 0xff) {
            cregs[last_color_reg] = last_color_value;
        }
        for (unsigned k = 0; k < rk_cev_n; k++) cev_apply(rk_cev[k]);
        rk_cev_n = 0;
        vicii.dbuf_offset += 16;
        update_cregs();
        cycle_flags_pipe = vicii.cycle_flags;
        ST(0);
        return;
    }
#endif

    draw_graphics8(cycle_flags_pipe);
    ST(1);

    draw_sprites8(cycle_flags_pipe);
    ST(2);

    draw_border8();
    ST(3);

    draw_colors8();
    ST(4);

    cycle_flags_pipe = vicii.cycle_flags;
}


void vicii_draw_cycle_init(void)
{
    int i;

    /* initialize the draw buffer */
    memset(vicii.dbuf, 0, VICII_DRAW_BUFFER_SIZE);
    vicii.dbuf_offset = 0;

    /* initialize the pixel ring buffer. */
    memset(pixel_buffer, 0, sizeof(pixel_buffer));

    /* clear cregs and fill 0x00-0x0f with 1:1 mapping */
    memset(cregs, 0, sizeof(cregs));
    for (i = 0; i < 0x10; i++) {
        cregs[i] = i;
    }
    vicii.last_color_reg = 0xff;
    last_color_reg = 0xff;

    cycle_flags_pipe = 0;
}


/**************************************************************************
 *
 * SECTION  snapshot
 *
 ******/

/* FIXME this is likely way more state than needed */

#if 0 /* RAD Kawari: no snapshots */
int vicii_draw_cycle_snapshot_write(snapshot_module_t *m)
{
    int i;

    if (0
        || SMW_B(m, gbuf_pipe0_reg) < 0
        || SMW_B(m, cbuf_pipe0_reg) < 0
        || SMW_B(m, vbuf_pipe0_reg) < 0
        || SMW_B(m, gbuf_pipe1_reg) < 0
        || SMW_B(m, cbuf_pipe1_reg) < 0
        || SMW_B(m, vbuf_pipe1_reg) < 0
        || SMW_B(m, xscroll_pipe) < 0
        || SMW_B(m, vmode11_pipe) < 0
        || SMW_B(m, vmode16_pipe) < 0
        || SMW_B(m, vmode16_pipe2) < 0
        || SMW_B(m, gbuf_reg) < 0
        || SMW_B(m, gbuf_mc_flop) < 0
        || SMW_B(m, gbuf_pixel_reg) < 0
        || SMW_B(m, cbuf_reg) < 0
        || SMW_B(m, vbuf_reg) < 0
        || SMW_B(m, dmli) < 0) {
        return -1;
    }

    for (i = 0; i < 8; i++) {
        if (SMW_DW(m, (uint32_t)sprite_x_pipe[i]) < 0) {
            return -1;
        }
    }

    if (0
        || SMW_B(m, sprite_pri_bits) < 0
        || SMW_B(m, sprite_mc_bits) < 0
        || SMW_B(m, sprite_expx_bits) < 0
        || SMW_B(m, sprite_pending_bits) < 0
        || SMW_B(m, sprite_active_bits) < 0
        || SMW_B(m, sprite_halt_bits) < 0) {
        return -1;
    }

    for (i = 0; i < 8; i++) {
        if (SMW_DW(m, sbuf_reg[i]) < 0) {
            return -1;
        }
    }

    if (0
        || SMW_BA(m, sbuf_pixel_reg, 8) < 0
        || SMW_B(m, sbuf_expx_flops) < 0
        || SMW_B(m, sbuf_mc_flops) < 0
        || SMW_B(m, (uint8_t)border_state) < 0
        || SMW_BA(m, render_buffer, 8) < 0
        || SMW_BA(m, pri_buffer, 8) < 0
        || SMW_BA(m, pixel_buffer, 8) < 0
        || SMW_BA(m, cregs, 0x2f) < 0
        || SMW_B(m, last_color_reg) < 0
        || SMW_B(m, last_color_value) < 0
        || SMW_DW(m, (uint32_t)cycle_flags_pipe) < 0) {
        return -1;
    }

    return 0;
}

int vicii_draw_cycle_snapshot_read(snapshot_module_t *m)
{
    int i;

    if (0
        || SMR_B(m, &gbuf_pipe0_reg) < 0
        || SMR_B(m, &cbuf_pipe0_reg) < 0
        || SMR_B(m, &vbuf_pipe0_reg) < 0
        || SMR_B(m, &gbuf_pipe1_reg) < 0
        || SMR_B(m, &cbuf_pipe1_reg) < 0
        || SMR_B(m, &vbuf_pipe1_reg) < 0
        || SMR_B(m, &xscroll_pipe) < 0
        || SMR_B(m, &vmode11_pipe) < 0
        || SMR_B(m, &vmode16_pipe) < 0
        || SMR_B(m, &vmode16_pipe2) < 0
        || SMR_B(m, &gbuf_reg) < 0
        || SMR_B(m, &gbuf_mc_flop) < 0
        || SMR_B(m, &gbuf_pixel_reg) < 0
        || SMR_B(m, &cbuf_reg) < 0
        || SMR_B(m, &vbuf_reg) < 0
        || SMR_B(m, &dmli) < 0) {
        return -1;
    }

    for (i = 0; i < 8; i++) {
        if (SMR_DW_INT(m, &sprite_x_pipe[i]) < 0) {
            return -1;
        }
    }

    if (0
        || SMR_B(m, &sprite_pri_bits) < 0
        || SMR_B(m, &sprite_mc_bits) < 0
        || SMR_B(m, &sprite_expx_bits) < 0
        || SMR_B(m, &sprite_pending_bits) < 0
        || SMR_B(m, &sprite_active_bits) < 0
        || SMR_B(m, &sprite_halt_bits) < 0) {
        return -1;
    }

    for (i = 0; i < 8; i++) {
        if (SMR_DW(m, &sbuf_reg[i]) < 0) {
            return -1;
        }
    }

    if (0
        || SMR_BA(m, sbuf_pixel_reg, 8) < 0
        || SMR_B(m, &sbuf_expx_flops) < 0
        || SMR_B(m, &sbuf_mc_flops) < 0
        || SMR_B_INT(m, &border_state) < 0
        || SMR_BA(m, render_buffer, 8) < 0
        || SMR_BA(m, pri_buffer, 8) < 0
        || SMR_BA(m, pixel_buffer, 8) < 0
        || SMR_BA(m, cregs, 0x2f) < 0
        || SMR_B(m, &last_color_reg) < 0
        || SMR_B(m, &last_color_value) < 0
        || SMR_DW_UINT(m, &cycle_flags_pipe) < 0) {
        return -1;
    }

    return 0;
}

#endif
