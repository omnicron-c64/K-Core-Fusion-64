/* SPDX-License-Identifier: GPL-2.0-or-later
 * RAD Kawari machine: cartridge images. Included by c64.c (one unit with
 * the memory map, so the per-access reads inline); it uses c64.c's
 * open_bus(). Banking follows VICE (src/c64/cart/: generic.c, ocean.c,
 * funplay.c, supergames.c, gs.c, dinamic.c, magicdesk.c, simonsbasic.c,
 * easyflash.c, zaxxon.c, and the freezers actionreplay.c, retroreplay.c,
 * supersnapshot.c). GMod2 is in cart-gmod2.c.
 *
 * Freezers: the freeze button asserts /NMI. When the CPU answers it, the
 * cartridge switches to Ultimax, so the NMI vector comes from its ROM. (VICE
 * switches 3 cycles after the button. The CPU may still be reading the rest
 * of an instruction from the KERNAL then, a jump address for example, and
 * goes on at a wrong place after the freeze.) /NMI stays asserted until the
 * freezer's code writes its "release" bit.
 *
 * Memory configuration (VICE c64meminit.c): cfg = port bits 0-2 (LORAM,
 * HIRAM, CHAREN) | /EXROM asserted << 3 | /GAME asserted << 4.
 *   16-23 Ultimax: $0000-$0FFF RAM, $8000 ROML, $D000 I/O, $E000 ROMH,
 *         the rest unmapped (reads open bus, writes go nowhere).
 *   8K  (exrom): ROML at $8000 when LORAM and HIRAM; the rest as without
 *         a cartridge.
 *   16K (both):  ROML as 8K; ROMH at $A000 when HIRAM; character ROM only
 *         with HIRAM; I/O with (LORAM or HIRAM) and CHAREN. */
#include "cart.h"
#include "compat/c64cartmem.h"

enum { CRT_NORMAL = 0, CRT_ACTION_REPLAY = 1, CRT_SIMONS = 4, CRT_OCEAN = 5, CRT_FUNPLAY = 7,
       CRT_SUPERGAMES = 8, CRT_GS = 15, CRT_DINAMIC = 17, CRT_ZAXXON = 18, CRT_MAGICDESK = 19,
       CRT_SS5 = 20, CRT_EASYFLASH = 32, CRT_RETRO_REPLAY = 36, CRT_GMOD2 = 60 };
enum { CMODE_8K = 0, CMODE_16K = 1, CMODE_OFF = 2, CMODE_ULTIMAX = 3 };

#define CART_LO_BANKS 128u                  /* Magic Desk: up to 1 MB of 8K banks */
#define CART_HI_BANKS 64u
static uint8_t cart_lo[CART_LO_BANKS * 0x2000];
static uint8_t cart_hi[CART_HI_BANKS * 0x2000];

/* Seen by the VIC-II fetches (compat/c64cartmem.h). */
rk_export_t export;
uint8_t *rk_cart_romh_ptr = cart_hi;

static int cart_kind = -1;                  /* CRT hardware type, -1 = none */
static char cart_title[33];
static uint8_t cart_game, cart_exrom;       /* 1 = line asserted (low) */
static uint8_t cart_mapped;                 /* game || exrom: memory map changes */
static uint8_t *cart_roml_ptr = cart_lo;
static unsigned cart_lo_mask, cart_hi_mask; /* bank masks */
static unsigned cart_lo_bank, cart_hi_bank;
static int cart_boot_mode;                  /* CMODE_* at reset (generic carts) */
static uint8_t cart_romh_from_lo;           /* Ocean: $A000 reads the ROML bank */
static uint8_t cart_reg, cart_reg2, cart_latched;
static uint8_t cart_ef_ram[256];

/* Freezer state. cart_ram is the cartridge's own RAM (8K AR/SS5, 32K RR). */
static uint8_t cart_ram[0x8000];
static uint8_t cart_ram_on;                 /* VICE export_ram: RAM instead of ROM at ROML */
static uint8_t cart_special;                /* ROML reads go through cart_roml_special() */
static uint8_t cart_flash_wr;               /* GMod2: $E000-$FFFF writes go to the flash */
static uint32_t cart_crc;                   /* of the ROM as loaded: tells games apart */
static uint8_t cart_active;                 /* AR/RR registers still writable */
static uint8_t cart_frozen;                 /* RR: frozen until bit 6 is written */
static uint8_t cart_rom_off;                /* SS5: ROM and register disabled */
/* SS5 with the 32K RAM upgrade (VICE SSRamExpansion; SnappyROM uses it):
   the RAM bank follows ROM bank bits 0-1. A stock 8K ROM still works. */
#define SS5_RAM_32K 1
static unsigned ss5_ram_bank;
static uint8_t rr_cmode, rr_allow_bank, rr_no_freeze, rr_reu_map, rr_write_once, rr_a000;
static CLOCK rr_button_until;               /* RR $DE00 bit 2: freeze button held */
static volatile uint8_t cart_freeze_req;    /* set by another core (menu, network) */

/* cmode for the CPU (phi2); vic_cmode decides whether the VIC-II (phi1)
   sees Ultimax. */
static void cart_set_mode2(int cmode, int vic_cmode)
{
    cart_exrom = cmode == CMODE_8K || cmode == CMODE_16K;
    cart_game = cmode == CMODE_16K || cmode == CMODE_ULTIMAX;
    cart_mapped = cart_game | cart_exrom;
    export.ultimax_phi2 = cart_game && !cart_exrom;
    export.ultimax_phi1 = vic_cmode == CMODE_ULTIMAX;
}
static void cart_set_mode(int cmode) { cart_set_mode2(cmode, cmode); }

static void cart_set_banks(unsigned lo, unsigned hi)
{
    cart_lo_bank = lo & cart_lo_mask;
    cart_hi_bank = hi & cart_hi_mask;
    cart_roml_ptr = cart_lo + (cart_lo_bank << 13);
    unsigned hb = cart_romh_from_lo ? cart_lo_bank : cart_hi_bank;
    /* RR: with RAM selected and AllowBank off, bank bits 0-1 do not reach ROMH */
    if (cart_kind == CRT_RETRO_REPLAY && cart_ram_on && !rr_allow_bank) hb &= ~3u;
    rk_cart_romh_ptr = (cart_romh_from_lo ? cart_lo : cart_hi) + (hb << 13);
}

static uint8_t cart_roml_special(uint16_t a);
static inline uint8_t cart_roml_read(uint16_t a)
{
    if (__builtin_expect(cart_special, 0)) return cart_roml_special(a);
    return cart_roml_ptr[a & 0x1fff];
}
static uint8_t cart_romh_special(uint16_t a);
static inline uint8_t cart_romh_read(uint16_t a)
{
    if (__builtin_expect(cart_special, 0) && cart_kind == CRT_EASYFLASH) return cart_romh_special(a);
    return rk_cart_romh_ptr[a & 0x1fff];
}

/* ---- per-type registers ($DE00 = IO1, $DF00 = IO2) ---- */

static void ef_io1_store(uint16_t a, uint8_t v)
{
    /* bit3 = boot jumper (off: VICE default), bit2 = mode, bit1 = !exrom, bit0 = game */
    static const uint8_t memconfig[16] = { 3, 3, 1, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1 };
    if (a & 2) {
        cart_reg2 = v & 0x87;
        cart_set_mode(memconfig[cart_reg2 & 7]);
    } else {
        cart_reg = v & 0x3f;
    }
    cart_set_banks(cart_reg, cart_reg);
}

static void magicdesk_store(uint8_t v)
{
    cart_reg = v;
    cart_set_banks(v & 0x7f, 0);
    cart_set_mode((v & 0x80) ? CMODE_OFF : CMODE_8K);
}

static void funplay_store(uint8_t v)
{
    cart_reg = v;
    cart_set_banks(((v >> 3) & 7) | ((v & 1) << 3), 0);
    if ((v & 0xc6) == 0x00) cart_set_mode(CMODE_8K);
    else if ((v & 0xc6) == 0x86) cart_set_mode(CMODE_OFF);
}

static void supergames_store(uint8_t v)
{
    if (cart_latched) return;
    cart_reg = v;
    cart_set_banks(v & 3, v & 3);
    cart_set_mode((v & 4) ? CMODE_OFF : CMODE_16K);
    cart_latched = (v >> 3) & 1;
}

#include "cart-gmod2.c"

/* ---- Zaxxon and the freezers ---- */

/* Programs count on 1 MHz while they wait for a flash chip. */
static inline void ef_slow(void) { if (turbo_hold_until < maincpu_clk + 2000) turbo_hold_until = maincpu_clk + 2000; }

static uint8_t cart_roml_special(uint16_t a)
{
    const unsigned o = a & 0x1fff;
    switch (cart_kind) {
    case CRT_EASYFLASH: ef_slow(); return fl_read(&fl_lo, o + (cart_lo_bank << 13));
    case CRT_GMOD2: return fl_read(&fl_lo, o + (cart_lo_bank << 13));
    case CRT_ZAXXON:                         /* a ROML read selects the ROMH bank */
        cart_set_banks(0, (a & 0x1000) ? 1 : 0);
        return cart_lo[o];
    case CRT_ACTION_REPLAY:
        return cart_ram_on ? cart_ram[o] : cart_roml_ptr[o];
    case CRT_SS5:
        if (cart_ram_on) return cart_ram[o + (ss5_ram_bank << 13)];
        return cart_rom_off ? open_bus() : cart_roml_ptr[o];
    case CRT_RETRO_REPLAY:
        if (cart_frozen) return open_bus();
        if (cart_ram_on) return cart_ram[o + ((cart_lo_bank & 3) << 13)];
        if (rr_cmode == CMODE_16K) return open_bus();
        return cart_roml_ptr[o];
    }
    return cart_roml_ptr[o];
}

static uint8_t cart_romh_special(uint16_t a) { ef_slow(); return fl_read(&fl_hi, (a & 0x1fffu) + (cart_hi_bank << 13)); }
/* EasyFlash, Ultimax: $8000-$9FFF is one flash chip, $E000-$FFFF the other. */
static void ef_flash_store(uint16_t a, uint8_t v)
{
    ef_slow();
    if ((a >> 13) == 4) fl_write(&fl_lo, (a & 0x1fffu) + (cart_lo_bank << 13), v);
    else if ((a >> 13) == 7) fl_write(&fl_hi, (a & 0x1fffu) + (cart_hi_bank << 13), v);
}

/* A write to $8000-$9FFF. ultimax: the cartridge owns the area (no C64 RAM
   underneath); otherwise the C64 RAM is written as well by the caller. */
static void cart_roml_store(uint16_t a, uint8_t v, int ultimax)
{
    const unsigned o = a & 0x1fff;
    if (!cart_ram_on) return;
    switch (cart_kind) {
    case CRT_ACTION_REPLAY: cart_ram[o] = v; break;
    case CRT_SS5: if (ultimax) cart_ram[o + (ss5_ram_bank << 13)] = v; break;
    case CRT_RETRO_REPLAY: if (ultimax) cart_ram[o + ((cart_lo_bank & 3) << 13)] = v; break;
    }
}

static void cart_release_freeze(void) { cart_nmi = 0; }

static void ar_store(uint8_t v)
{
    if (!cart_active) return;
    cart_reg = v;
    cart_ram_on = (v & 0x20) != 0;
    if (v & 0x40) cart_release_freeze();
    if (v & 4) cart_active = 0;
    cart_set_banks((v >> 3) & 3, (v >> 3) & 3);
    cart_set_mode((v & 0x23) == 0x22 ? CMODE_8K : (v & 3));
}

static void ss5_store(uint8_t v)
{
#ifdef C64_PCTRACE
    if (getenv("CARTLOG")) fprintf(stderr, "ss5 f%llu pc $%04X <- %02X%s\n", (unsigned long long)(maincpu_clk / c64_frame_cycles), cpu.pc, v, cart_rom_off ? " (ignored)" : "");
#endif
    if (cart_rom_off) return;
    cart_reg = v & 0x3f;
    if (v & 1) cart_release_freeze();
    const int cmode = ((v & 1) ^ 1) | ((v & 2) ^ 2);
    unsigned bank = ((v >> 2) & 1) | (((v >> 4) & 1) << 1);
    ss5_ram_bank = SS5_RAM_32K ? bank : 0;
    if (cart_lo_mask >= 7) bank |= ((v >> 5) & 1) << 2;
    cart_rom_off = (v >> 3) & 1;
    cart_ram_on = ((v >> 1) & 1) == 0;
    cart_set_banks(bank, bank);
    cart_set_mode(cmode);
}

static void rr_apply(unsigned bank)
{
    cart_set_banks(bank, bank);
    cart_set_mode2(rr_cmode, CMODE_8K);     /* VICE: phi1 is always 8K game after a write */
}

static void rr_store(unsigned lo, uint8_t v)
{
    if (!cart_active) return;
    if (lo == 0) {
        const unsigned bank = ((v >> 3) & 3) | ((v >> 5) & 4);
        rr_cmode = v & 3;
        rr_a000 = 0;
        if (v & 0x40) { cart_release_freeze(); cart_frozen = 0; }
        cart_ram_on = (v & 0x20) != 0;
        if ((v & 0x67) == 0x22) { rr_a000 = 1; rr_cmode = CMODE_OFF; }
        if (cart_frozen) rr_cmode = CMODE_ULTIMAX;
        rr_apply(bank);
        if (v & 4) cart_active = 0;
    } else if (lo == 1) {
        if (!rr_write_once) {
            rr_allow_bank = v & 2;
            rr_no_freeze = v & 4;
            rr_reu_map = v & 0x40;
            rr_write_once = 1;
        }
        const unsigned bank = ((v >> 3) & 3) | ((v >> 5) & 4);
        cart_set_banks(bank, bank);
    } else if (rr_reu_map && !cart_frozen && (cart_ram_on || rr_a000)) {
        cart_ram[0x1e00 + lo + (rr_allow_bank ? (cart_lo_bank & 3) << 13 : 0)] = v;
    }
}

static uint8_t rr_io_read(uint16_t a)
{
    const unsigned lo = a & 0xff, b = cart_lo_bank;
    if (!cart_active) return open_bus();
    if ((a & 0x0100) == 0) {                /* IO1 */
        if (lo < 2)
            return (uint8_t)(((b & 3) << 3) | ((b & 4) << 5) | ((b & 8) << 2) | rr_allow_bank | rr_reu_map |
                             (maincpu_clk < rr_button_until ? 4 : 0));
        if (!rr_reu_map || cart_frozen) return open_bus();
    } else if (rr_reu_map || cart_frozen) return open_bus();
    const unsigned off = ((a & 0x0100) ? 0x1f00 : 0x1e00) + lo;
    if (cart_ram_on || rr_a000) return cart_ram[off + (rr_allow_bank ? (b & 3) << 13 : 0)];
    if (rr_cmode != CMODE_ULTIMAX && rr_cmode != CMODE_16K) return cart_roml_ptr[off];
    return open_bus();
}

/* The freeze itself. */
static void cart_freeze_now(void)
{
    cart_freezing = false;
    /* VICE passes CMODE_ULTIMAX with no bank bits: the freeze selects bank 0. */
    switch (cart_kind) {
    case CRT_ACTION_REPLAY:
        cart_active = 1; cart_ram_on = 1;
        cart_set_banks(0, 0);
        cart_set_mode(CMODE_ULTIMAX);
        break;
    case CRT_SS5:
        cart_rom_off = 0; cart_ram_on = 1; ss5_ram_bank = 0;
        cart_set_banks(0, 0);
        cart_set_mode(CMODE_ULTIMAX);
        break;
    case CRT_RETRO_REPLAY:
        cart_active = 1; cart_frozen = 1; cart_ram_on = 0;
        rr_cmode = CMODE_ULTIMAX;
        cart_set_banks(0, 0);
        cart_set_mode(CMODE_ULTIMAX);
        break;
    }
}

static void cart_nmi_taken(void) { if (cart_freezing) cart_freeze_now(); }

/* Super Snapshot 5 and SnappyROM (5.34): the freeze code sets its stack to
   $E0 and calls a subroutine before it has saved page 1. That overwrites
   $01DC-$01E0. If the program's stack reached there, its registers or return
   addresses are lost, and "Resume" goes wrong: a BASIC program inside FOR is
   deep enough. In the loaded copy (never in the file) LDX #$E0, TXS becomes
   NOPs: the freezer's stack goes on below the program's, and Resume loads the
   program's own value anyway. Only where these seven bytes are found. */
static void ss5_fix_freeze(uint8_t *hi)
{
    static const uint8_t code[7] = { 0xba, 0x8e, 0x5f, 0x9e, 0xa2, 0xe0, 0x9a };   /* $F07D: TSX, STX $9E5F, LDX #$E0, TXS */
    for (unsigned i = 0; i + sizeof code <= 0x2000; i++)
        if (!memcmp(hi + i, code, sizeof code)) { memset(hi + i + 4, 0xea, 3); return; }
}

/* Freeze button pressed: called on the emulation core. */
static void cart_freeze_start(void)
{
    if (cart_kind == CRT_RETRO_REPLAY) {
        rr_button_until = maincpu_clk + 312u * 63u * 30u;
        if (rr_no_freeze) return;
    }
    if (cart_kind != CRT_ACTION_REPLAY && cart_kind != CRT_SS5 && cart_kind != CRT_RETRO_REPLAY) return;
    cart_nmi = 1;
    cart_nmi_clk = maincpu_clk;
    cart_freezing = true;
}

/* $DExx/$DFxx read with a cartridge attached. */
static uint8_t cart_io_read(uint16_t a)
{
    const unsigned lo = a & 0xff;
    switch (cart_kind) {
    case CRT_RETRO_REPLAY: return rr_io_read(a);
    case CRT_GMOD2: return (a & 0x0100) ? open_bus() : gmod2_io_read();
    case CRT_ACTION_REPLAY:
        if (!cart_active) return open_bus();
        if ((a & 0x0100) == 0) {            /* R/W not decoded: a read stores the bus value */
            const uint8_t v = open_bus();
            ar_store(v);
            return v;
        }
        return cart_ram_on ? cart_ram[0x1f00 + lo] : cart_roml_ptr[0x1f00 + lo];
    case CRT_SS5:
        if ((a & 0x0100) == 0 && !cart_rom_off) return cart_roml_ptr[0x1e00 + lo];
        return open_bus();
    }
    if ((a & 0x0100) == 0) {                /* IO1 */
        switch (cart_kind) {
        case CRT_SIMONS: cart_set_mode(CMODE_8K); break;
        case CRT_GS: cart_set_banks(0, 0); cart_set_mode(CMODE_8K); break;
        case CRT_DINAMIC: if (lo < 16) cart_set_banks(lo, lo); break;
        }
        return open_bus();
    }
    if (cart_kind == CRT_EASYFLASH) return cart_ef_ram[lo];
    return open_bus();
}

static void cart_io_write(uint16_t a, uint8_t v)
{
    const unsigned lo = a & 0xff;
    if ((a & 0x0100) == 0) {                /* IO1 */
        switch (cart_kind) {
        case CRT_SIMONS: cart_set_mode(CMODE_16K); break;
        case CRT_OCEAN: cart_reg = v; cart_set_banks(v & 0x3f, v & 0x3f); break;
        case CRT_FUNPLAY: funplay_store(v); break;
        case CRT_GS: cart_set_banks(lo & 0x3f, 0); cart_set_mode(CMODE_8K); break;
        case CRT_MAGICDESK: magicdesk_store(v); break;
        case CRT_GMOD2: gmod2_store(v); break;
        case CRT_EASYFLASH: ef_io1_store((uint16_t)lo, v); break;
        case CRT_ACTION_REPLAY: ar_store(v); break;
        case CRT_SS5: ss5_store(v); break;
        case CRT_RETRO_REPLAY: rr_store(lo, v); break;
        }
        return;
    }
    switch (cart_kind) {                    /* IO2 */
    case CRT_SUPERGAMES: supergames_store(v); break;
    case CRT_EASYFLASH: cart_ef_ram[lo] = v; break;
    case CRT_ACTION_REPLAY: if (cart_active && cart_ram_on) cart_ram[0x1f00 + lo] = v; break;
    case CRT_RETRO_REPLAY:
        if (cart_active && !rr_reu_map && !cart_frozen && (cart_ram_on || rr_a000))
            cart_ram[0x1f00 + lo + (rr_allow_bank ? (cart_lo_bank & 3) << 13 : 0)] = v;
        break;
    }
}

/* Power-on/reset state of the cartridge's registers. */
static void cart_reset(void)
{
    cart_latched = 0;
    cart_reg = cart_reg2 = 0;
    cart_nmi = 0; cart_freezing = false; cart_freeze_req = 0;
    cart_ram_on = 0; cart_active = 1; cart_frozen = 0; cart_rom_off = 0;
    rr_cmode = CMODE_8K; rr_allow_bank = rr_no_freeze = rr_reu_map = rr_write_once = rr_a000 = 0;
    rr_button_until = 0;
    cart_flash_wr = 0;
    switch (cart_kind) {
    case -1: cart_set_mode(CMODE_OFF); return;
    case CRT_ACTION_REPLAY: cart_set_banks(0, 0); cart_set_mode(CMODE_8K); break;
    case CRT_RETRO_REPLAY: rr_apply(0); cart_set_mode(CMODE_8K); break;
    case CRT_SS5: ss5_store(0); break;      /* starts in Ultimax with RAM at $8000 */
    case CRT_ZAXXON: cart_set_banks(0, 0); cart_set_mode(CMODE_16K); break;
    case CRT_OCEAN: cart_set_banks(0, 0); cart_set_mode(cart_boot_mode); break;
    case CRT_FUNPLAY: funplay_store(0); break;
    case CRT_SUPERGAMES: supergames_store(0); break;
    case CRT_MAGICDESK: magicdesk_store(0); break;
    case CRT_GMOD2: gmod2_reset(); break;
    case CRT_EASYFLASH: fl_init(&fl_lo, cart_lo, true); fl_init(&fl_hi, cart_hi, true); fl_special(); ef_io1_store(0, 0); ef_io1_store(2, 0); break;
    default: cart_set_banks(0, 0); cart_set_mode(cart_boot_mode); break;
    }
}

/* ---- .crt parsing ---- */

static unsigned be16(const uint8_t *p) { return (unsigned)p[0] << 8 | p[1]; }
static unsigned be32(const uint8_t *p) { return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3]; }
static unsigned pow2_mask(unsigned banks)
{
    unsigned m = 1;
    while (m < banks) m <<= 1;
    return m - 1;
}
static void cart_err(char *err, unsigned n, const char *s)
{
    if (!err || !n) return;
    unsigned i = 0;
    for (; s[i] && i + 1 < n; i++) err[i] = s[i];
    err[i] = 0;
}

static uint8_t cart_head[0x40];              /* the .crt header, for cart_export_crt() */
static uint32_t crc_add(uint32_t c, const uint8_t *p, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        c ^= p[i];
        for (int b = 0; b < 8; b++) c = c >> 1 ^ (c & 1 ? 0xedb88320u : 0);
    }
    return c;
}

int cart_attach_crt(const uint8_t *crt, unsigned bytes, char *err, unsigned err_len)
{
    if (bytes < 0x40 || memcmp(crt, "C64 CARTRIDGE   ", 16)) { cart_err(err, err_len, "not a .crt file"); return -1; }
    const unsigned hdr = be32(crt + 0x10), type = be16(crt + 0x16);
    if (hdr < 0x40 || hdr > bytes) { cart_err(err, err_len, "bad .crt header"); return -1; }
    switch (type) {
    case CRT_NORMAL: case CRT_SIMONS: case CRT_OCEAN: case CRT_FUNPLAY: case CRT_SUPERGAMES:
    case CRT_GS: case CRT_DINAMIC: case CRT_MAGICDESK: case CRT_EASYFLASH:
    case CRT_ACTION_REPLAY: case CRT_ZAXXON: case CRT_SS5: case CRT_RETRO_REPLAY:
    case CRT_GMOD2: break;
    default: cart_err(err, err_len, "cartridge type not supported yet"); return -1;
    }
    cart_detach();
    memset(cart_lo, 0xff, sizeof cart_lo);   /* missing banks read as erased flash */
    memset(cart_hi, 0xff, sizeof cart_hi);
    unsigned lo_banks = 0, hi_banks = 0, total = 0;
    const uint8_t *ee_first = 0;             /* GMod2: EEPROM contents in the file */
    unsigned pos = hdr;
    while (pos + 16 <= bytes) {
        const uint8_t *c = crt + pos;
        if (memcmp(c, "CHIP", 4)) break;
        const unsigned len = be32(c + 4), bank = be16(c + 10), start = be16(c + 12), size = be16(c + 14);
        if (len < 16 || pos + len > bytes || size > len - 16 || size == 0) { cart_err(err, err_len, "bad CHIP packet"); return -1; }
        const uint8_t *d = c + 16;
        if (type == CRT_GMOD2 && start == 0xde00 && size == EE_BYTES) { ee_first = d; pos += len; continue; }
        if (type == CRT_GMOD2 && (bank >= 64 || start != 0x8000 || size != 0x2000)) { cart_err(err, err_len, "bad GMod2 bank"); return -1; }
        if (type == CRT_OCEAN) {
            /* all chips are 8K ROML banks, whether at $8000 or $A000 */
            if (bank >= 64 || size != 0x2000) { cart_err(err, err_len, "bad Ocean bank"); return -1; }
            memcpy(cart_lo + (bank << 13), d, 0x2000);
            if (bank + 1 > lo_banks) lo_banks = bank + 1;
        } else if (start == 0x8000 && size > 0x2000) {
            if (bank >= CART_HI_BANKS || size > 0x4000) { cart_err(err, err_len, "bank out of range"); return -1; }
            memcpy(cart_lo + (bank << 13), d, 0x2000);
            memcpy(cart_hi + (bank << 13), d + 0x2000, size - 0x2000);
            if (bank + 1 > lo_banks) lo_banks = bank + 1;
            if (bank + 1 > hi_banks) hi_banks = bank + 1;
        } else if (start == 0x8000) {
            if (bank >= CART_LO_BANKS) { cart_err(err, err_len, "bank out of range"); return -1; }
            memcpy(cart_lo + (bank << 13), d, size);
            if (size == 0x1000) memcpy(cart_lo + (bank << 13) + 0x1000, d, 0x1000);
            if (bank + 1 > lo_banks) lo_banks = bank + 1;
        } else if (start == 0xa000 || start == 0xe000 || start == 0xf000) {
            if (bank >= CART_HI_BANKS || size > 0x2000) { cart_err(err, err_len, "bank out of range"); return -1; }
            uint8_t *h = cart_hi + (bank << 13);
            if (size <= 0x1000) {           /* 4K: seen in both halves (mirrored) */
                memcpy(h, d, size); memcpy(h + 0x1000, d, size);
            } else memcpy(h, d, size);
            if (bank + 1 > hi_banks) hi_banks = bank + 1;
        } else { cart_err(err, err_len, "unexpected chip address"); return -1; }
        total += size;
        pos += len;
    }
    if (!total) { cart_err(err, err_len, "no ROM in the file"); return -1; }
    cart_lo_mask = pow2_mask(lo_banks ? lo_banks : 1);
    cart_hi_mask = pow2_mask(hi_banks ? hi_banks : 1);
    if (type == CRT_RETRO_REPLAY && cart_lo_mask > 7) cart_lo_mask = 7;   /* no flash jumper: 64K */
    if (type == CRT_GMOD2) {
        cart_lo_mask = 63;                  /* the whole flash: missing banks are empty */
        gmod2_init();
        if (ee_first) cart_eeprom_load(ee_first);
        cart_crc = ~crc_add(~0u, cart_lo, FL_BYTES);
    }
    if (type == CRT_EASYFLASH) {
        cart_lo_mask = cart_hi_mask = 63;   /* the empty banks are there too, for saves */
        cart_crc = ~crc_add(crc_add(~0u, cart_lo, FL_BYTES), cart_hi, FL_BYTES);
    }
    if (type == CRT_SS5) ss5_fix_freeze(cart_hi);
    memcpy(cart_head, crt, sizeof cart_head);
    cart_romh_from_lo = type == CRT_OCEAN || type == CRT_ACTION_REPLAY || type == CRT_RETRO_REPLAY;
    cart_special = type == CRT_ZAXXON || type == CRT_ACTION_REPLAY || type == CRT_SS5 || type == CRT_RETRO_REPLAY;
    /* Cartridge RAM power-up pattern (VICE ramparam of the freezers). */
    for (unsigned i = 0; i < sizeof cart_ram; i++)
        cart_ram[i] = (uint8_t)(0xff ^ (((i + 1) / 2) & 1 ? 0xff : 0) ^ ((i / 0x100) & 1 ? 0xff : 0));
    if (type == CRT_NORMAL) {
        const int exrom = crt[0x18] == 0, game = crt[0x19] == 0;   /* 0 = line low */
        cart_boot_mode = game ? (exrom ? CMODE_16K : CMODE_ULTIMAX) : (exrom ? CMODE_8K : CMODE_OFF);
    } else if (type == CRT_OCEAN) {
        cart_boot_mode = total == 0x80000 ? CMODE_8K : CMODE_16K;
    } else if (type == CRT_SIMONS || type == CRT_ZAXXON) {
        cart_boot_mode = CMODE_16K;
    } else {
        cart_boot_mode = CMODE_8K;
    }
    memcpy(cart_title, crt + 0x20, 32);
    cart_title[32] = 0;
    for (int i = 31; i >= 0 && (cart_title[i] == 0 || cart_title[i] == ' '); i--) cart_title[i] = 0;
    cart_kind = (int)type;
    cart_reset();
    return 0;
}

void cart_detach(void)
{
    cart_kind = -1;
    cart_title[0] = 0;
    cart_romh_from_lo = 0;
    cart_special = 0;
    cart_ram_on = 0; cart_flash_wr = 0;
    cart_nmi = 0; cart_freezing = false;
    cart_lo_mask = cart_hi_mask = 0;
    cart_set_banks(0, 0);
    cart_set_mode(CMODE_OFF);
}

int cart_type(void) { return cart_kind; }
uint32_t cart_rom_crc(void) { return cart_crc; }
int cart_has_flash(void) { return cart_kind == CRT_EASYFLASH || cart_kind == CRT_GMOD2; }
int cart_keeps_flash(void) { return cart_kind == CRT_EASYFLASH; }
unsigned cart_io_uses(void)
{
    switch (cart_kind) {
    case CRT_SIMONS: case CRT_OCEAN: case CRT_FUNPLAY: case CRT_GS: case CRT_DINAMIC:
    case CRT_MAGICDESK: case CRT_GMOD2: case CRT_SS5: return 1;
    case CRT_SUPERGAMES: return 2;
    case CRT_EASYFLASH: case CRT_ACTION_REPLAY: case CRT_RETRO_REPLAY: return 3;
    }
    return 0;
}
unsigned cart_save_size(void) { return cart_kind == CRT_EASYFLASH ? CART_MAX_FILE : cart_eeprom_size(); }
uint32_t cart_save_serial(void) { return cart_kind == CRT_EASYFLASH ? cart_flash_serial() : cart_eeprom_serial(); }
uint32_t cart_flash_serial(void) { return __atomic_load_n(&fl_serial, __ATOMIC_ACQUIRE); }

static uint8_t *chip_put(uint8_t *o, unsigned bank, unsigned start, const uint8_t *d, unsigned n)
{
    const unsigned len = n + 16;
    const uint8_t h[16] = { 'C', 'H', 'I', 'P', 0, 0, (uint8_t)(len >> 8), (uint8_t)len, 0, 2, 0, (uint8_t)bank,
                            (uint8_t)(start >> 8), (uint8_t)start, (uint8_t)(n >> 8), (uint8_t)n };
    memcpy(o, h, 16); memcpy(o + 16, d, n);
    return o + len;
}
static bool bank_empty(const uint8_t *d) { for (unsigned i = 0; i < 0x2000; i++) if (d[i] != 0xff) return false; return true; }
unsigned cart_export_crt(uint8_t *out)
{
    if (!cart_has_flash()) return 0;
    memcpy(out, cart_head, sizeof cart_head);
    out[0x10] = out[0x11] = out[0x12] = 0; out[0x13] = 0x40;
    uint8_t *o = out + 0x40;
    for (unsigned b = 0; b < 64; b++) {
        if (!b || !bank_empty(cart_lo + (b << 13))) o = chip_put(o, b, 0x8000, cart_lo + (b << 13), 0x2000);
        if (cart_kind == CRT_EASYFLASH && !bank_empty(cart_hi + (b << 13))) o = chip_put(o, b, 0xa000, cart_hi + (b << 13), 0x2000);
    }
    if (cart_kind == CRT_GMOD2) o = chip_put(o, 0, 0xde00, ee_data, EE_BYTES);
    return (unsigned)(o - out);
}
const char *cart_name(void) { return cart_title; }
const char *cart_type_name(void)
{
    switch (cart_kind) {
    case -1: return "none";
    case CRT_NORMAL: return cart_boot_mode == CMODE_ULTIMAX ? "Ultimax" : cart_boot_mode == CMODE_16K ? "16K" : "8K";
    case CRT_SIMONS: return "Simons' BASIC";
    case CRT_OCEAN: return "Ocean";
    case CRT_FUNPLAY: return "Fun Play";
    case CRT_SUPERGAMES: return "Super Games";
    case CRT_GS: return "C64 Game System";
    case CRT_DINAMIC: return "Dinamic";
    case CRT_MAGICDESK: return "Magic Desk";
    case CRT_EASYFLASH: return "EasyFlash";
    case CRT_GMOD2: return "GMod2";
    case CRT_ACTION_REPLAY: return "Action Replay";
    case CRT_ZAXXON: return "Zaxxon";
    case CRT_SS5: return "Super Snapshot 5";
    case CRT_RETRO_REPLAY: return "Retro Replay";
    }
    return "?";
}
void cart_state(int *game, int *exrom, unsigned *roml_bank, unsigned *romh_bank)
{
    *game = cart_game; *exrom = cart_exrom; *roml_bank = cart_lo_bank; *romh_bank = cart_hi_bank;
}
int cart_is_freezer(void)
{
    return cart_kind == CRT_ACTION_REPLAY || cart_kind == CRT_SS5 || cart_kind == CRT_RETRO_REPLAY;
}
int cart_press_freeze(void)
{
    if (!cart_is_freezer()) return -1;
    cart_freeze_req = 1;
    return 0;
}
