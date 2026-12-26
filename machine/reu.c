/* SPDX-License-Identifier: GPL-2.0-or-later
 * RAD Kawari machine: Commodore 17xx RAM Expansion Unit (REC 8726), after
 * VICE src/c64/cart/reu.c (x64sc timing). Included by c64.c.
 *
 * Registers at $DF00-$DF0A, mirrored every 32 bytes in I/O 2; $DF0B-$DF1F
 * read $FF. A transfer starts with a write to $DF01 with bit 7 (execute)
 * set: at once if bit 4 is set, else at the next write to $FF00. The CPU
 * is halted from its next read cycle until the transfer ends; one byte
 * moves per cycle (swap: two cycles) and the VIC-II still takes its
 * cycles (BA). Sizes: 128K (1700), 256K (1764), 512K (1750) and the
 * "hacked" 1-16 MB REUs, whose bank register bits 3-7 are a plain latch. */

#define REU_MAX (16u << 20)
static uint8_t reu_ram[REU_MAX] __attribute__((aligned(64)));
static unsigned reu_kb;            /* 0 = no REU */
static unsigned reu_size;          /* bytes */

static struct {
    uint8_t status, command, bank, bank_sh, int_mask, addr_ctrl;
    uint16_t c64, c64_sh, reu, reu_sh, len, len_sh;
} rec;
static struct {
    unsigned wrap, dram_wrap, store_mask;
    uint8_t bank_unused, status_preset;
} reo;

static uint8_t reu_bus = 0xff;     /* last REU data, read where no DRAM is */
static uint8_t reu_armed;          /* executed without bit 4: wait for $FF00 */
static uint8_t reu_active;         /* transfer in progress */
static uint8_t reu_skip_store;     /* $FF00 dummy write triggered: skip the real one */
static int reu_ba_delay, reu_ba_last;

static void reu_set_irq(int on)
{
    if (on != reu_irq) { reu_irq = (uint8_t)on; reu_irq_clk = maincpu_clk; }
}

static void reu_reset(void)
{
    memset(&rec, 0, sizeof rec);
    rec.status = reo.status_preset;
    rec.command = 0x10;
    rec.len = rec.len_sh = 0xffff;
    rec.bank = rec.bank_sh = reo.bank_unused;
    rec.int_mask = 0x1f;
    rec.addr_ctrl = 0x3f;
    reu_armed = reu_pending = reu_active = reu_skip_store = 0;
    reu_set_irq(0);
}

static void reu_invert(unsigned a, unsigned n)
{
    for (unsigned e = a + n; a < e && a < reu_size; a++) reu_ram[a] ^= 0xff;
}

/* Power-up contents: VICE's pattern for a 1764 (observed on hardware). */
static void reu_init_ram(void)
{
    for (unsigned i = 0; i < reu_size; i++)
        reu_ram[i] = (uint8_t)(0xff ^ ((((i + 1) / 2) & 1) ? 0xff : 0) ^ (((i / 0x100) & 1) ? 0xff : 0));
    for (unsigned b = 0; b < (reu_size >> 16); b += 4) {
        for (unsigned i = 0; i < 2; i++) {
            reu_invert(0x002a00 + ((i + b) << 16), 0x2a00);
            reu_invert(0x008000 + ((i + b) << 16), 0x2c00);
            reu_invert(0x00d600 + ((i + b) << 16), 0x2a00);
        }
        for (unsigned i = 0; i < 2; i++) {
            reu_invert(0x020000 + ((i + b) << 16), 0x2a00);
            reu_invert(0x025400 + ((i + b) << 16), 0x2c00);
            reu_invert(0x02ac00 + ((i + b) << 16), 0x2a00);
        }
    }
}

int reu_set_size(unsigned kb)
{
    switch (kb) {
    case 0: case 128: case 256: case 512: case 1024: case 2048: case 4096: case 8192: case 16384: break;
    default: return -1;
    }
    reu_kb = kb;
    reu_size = kb << 10;
    reo.wrap = reo.dram_wrap = 0x80000;
    reo.store_mask = 0x7ffff;
    reo.bank_unused = 0xf8;
    reo.status_preset = 0x10;          /* 256K DRAM chips */
    if (kb == 128) {                   /* 1700: 64K chips, wraps at 128K */
        reo.status_preset = 0;
        reo.wrap = reo.dram_wrap = 0x20000;
    } else if (kb >= 1024) {
        reo.bank_unused = 0;
        reo.dram_wrap = reu_size;
        reo.store_mask = reu_size - 1;
    }
    if (kb) reu_init_ram();
    reu_reset();
    return 0;
}

unsigned reu_get_size(void) { return reu_kb; }

static inline uint8_t reu_peek(unsigned a)
{
    a &= reo.dram_wrap - 1;
    return a < reu_size ? reu_ram[a] : reu_bus;
}
static inline void reu_poke(unsigned a, uint8_t v)
{
    a &= reo.dram_wrap - 1;
    if (a < reu_size) reu_ram[a] = v;
}
static inline unsigned reu_next(unsigned a, unsigned step)
{
    unsigned n = (a & 0x7ffff) + step;
    if (n == reo.wrap) n = 0;
    return (a & 0xf80000) | n;
}

static uint8_t reu_io_read(uint16_t a)
{
    if (reu_active) return 0;
    a &= 0x1f;
    switch (a) {
    case 0x0: {
        const uint8_t v = rec.status;
        rec.status &= (uint8_t)~0xe0;
        reu_set_irq(0);
        return v;
    }
    case 0x1: return rec.command;
    case 0x2: return (uint8_t)rec.c64;
    case 0x3: return (uint8_t)(rec.c64 >> 8);
    case 0x4: return (uint8_t)rec.reu;
    case 0x5: return (uint8_t)(rec.reu >> 8);
    case 0x6: return (uint8_t)(rec.bank | 0xf8);   /* latch bits never read back */
    case 0x7: return (uint8_t)rec.len;
    case 0x8: return (uint8_t)(rec.len >> 8);
    case 0x9: return rec.int_mask;
    case 0xa: return rec.addr_ctrl;
    default:  return 0xff;
    }
}

static void reu_io_write(uint16_t a, uint8_t v)
{
    if (reu_active) return;
    switch (a & 0x1f) {
    case 0x1:
        rec.command = v;
        if (v & 0x80) {
            if (v & 0x10) { reu_armed = 0; reu_pending = 1; }
            else reu_armed = 1;
        }
        break;
    case 0x2: rec.c64 = rec.c64_sh = (uint16_t)((rec.c64_sh & 0xff00) | v); break;
    case 0x3: rec.c64 = rec.c64_sh = (uint16_t)((rec.c64_sh & 0x00ff) | v << 8); break;
    case 0x4: rec.reu = rec.reu_sh = (uint16_t)((rec.reu_sh & 0xff00) | v); break;
    case 0x5: rec.reu = rec.reu_sh = (uint16_t)((rec.reu_sh & 0x00ff) | v << 8); break;
    case 0x6: rec.bank = rec.bank_sh = (uint8_t)(v & ~reo.bank_unused); break;
    case 0x7: rec.len = rec.len_sh = (uint16_t)((rec.len_sh & 0xff00) | v); break;
    case 0x8: rec.len = rec.len_sh = (uint16_t)((rec.len_sh & 0x00ff) | v << 8); break;
    case 0x9:
        rec.int_mask = v | 0x1f;
        if ((rec.int_mask & 0xc0) == 0xc0 && (rec.status & 0x40)) { rec.status |= 0x80; reu_set_irq(1); }
        if ((rec.int_mask & 0xa0) == 0xa0 && (rec.status & 0x20)) { rec.status |= 0x80; reu_set_irq(1); }
        break;
    case 0xa: rec.addr_ctrl = v | 0x3f; break;
    default: break;
    }
}

/* A write to $FF00 starts an armed transfer. Returns 1 if it did. */
static int reu_ff00(void)
{
    if (!reu_armed) return 0;
    reu_armed = 0;
    reu_pending = 1;
    return 1;
}

/* ---- transfer timing (x64sc) ---- */
static inline void reu_alarms(void)
{
    if (maincpu_clk >= rk_cia_next_alarm) rk_cia_dispatch(maincpu_clk);
    if (drive_enabled && !(maincpu_clk & 31)) drive_c64_time(maincpu_clk);
}
static inline void reu_steal(void)          /* vicii_steal_cycles() */
{
    do {
        maincpu_clk++;
        cpu.cycles++;
        ba_low = vic_cycle_prof();
    } while (ba_low);
}
static inline int reu_vic_cycle(void)       /* vicii_cycle_reu() */
{
    const int quirk = vicii.raster_cycle == VICII_PAL_CYCLE(54) && (vicii.regs[0x15] & 1) &&
                      vicii.regs[1] == (vicii.raster_line & 0xff) && !(vicii.sprite_dma & 1);
    maincpu_clk++;
    cpu.cycles++;
    ba_low = vic_cycle_prof();
    return ba_low && !quirk;
}
/* In turbo a byte takes less than a cycle. Measured on an Ultimate 64 at 8,
   12, 24, 32, 40 and 48 MHz (2026-12-23), n accesses per cycle:
   REU to C64 0.255 + 0.971 / n cycles, C64 to REU 0.181 + 0.564 / n. */
static unsigned reu_rate, reu_part;        /* 1/65536 cycle per byte (0 = 1 MHz), cycle used so far */
static void reu_set_rate(int to_reu)
{
    /* the C64 Ultimate (measured on one, too) is faster than the Ultimate 64 */
    const bool c64u = turbo_mode == RK_TURBO_C64U || turbo_n > 47;
    const unsigned r = c64u ? (to_reu ? 8310 : turbo_n > 47 ? 15095 : 15280) : to_reu ? 11862 + 36962 / turbo_n : 16705 + 63635 / turbo_n;
    reu_rate = turbo_n > 1 && r < 65536 ? r : 0;
    reu_part = 0;
}
static inline bool reu_quick(void)
{
    if (!reu_rate) return false;
    reu_part += reu_rate;
    if (reu_part >= 65536) {
        reu_part -= 65536;
        if (reu_vic_cycle() && turbo_badline) reu_steal();
    }
    return true;
}
/* Into C64 memory, which may be a colour register: at its place in the cycle. */
static inline void reu_put(uint16_t a, uint8_t v)
{
    if (reu_rate) rk_cev_pos = reu_part >> 13;
    mem_write(a, v);
    rk_cev_pos = 0xff;
}
static inline void reu_post_read(void)
{
    if (reu_quick()) return;
    if (reu_vic_cycle()) reu_steal();
}
static inline void reu_post_write(void)
{
    if (reu_quick()) return;
    if (reu_vic_cycle()) reu_ba_delay++; else reu_ba_delay = 0;
    reu_ba_last = reu_ba_delay > 1;
    if (reu_ba_last) { reu_steal(); reu_ba_delay = 0; }
}

static void reu_end(uint16_t c64, unsigned ra, int len, uint8_t st)
{
    ra &= reo.store_mask;
    rec.status |= st;
    if (!(rec.command & 0x20)) {
        if (!(rec.addr_ctrl & 0x80)) rec.c64 = c64;
        if (!(rec.addr_ctrl & 0x40)) { rec.reu = (uint16_t)ra; rec.bank = (uint8_t)(ra >> 16); }
        rec.len = (uint16_t)len;
    } else {                           /* autoload */
        rec.c64 = rec.c64_sh; rec.reu = rec.reu_sh; rec.bank = rec.bank_sh; rec.len = rec.len_sh;
    }
    if ((st & 0x40) && (rec.int_mask & 0xc0) == 0xc0) { rec.status |= 0x80; reu_set_irq(1); }
    if ((st & 0x20) && (rec.int_mask & 0xa0) == 0xa0) { rec.status |= 0x80; reu_set_irq(1); }
}

static void reu_dma_run(void)
{
    reu_pending = 0;
    if (!reu_kb) return;
    uint16_t ha = rec.c64;
    unsigned ra = rec.reu | (unsigned)rec.bank << 16;
    int len = rec.len ? rec.len : 0x10000;
    const unsigned hs = (rec.addr_ctrl & 0x80) ? 0 : 1, rs = (rec.addr_ctrl & 0x40) ? 0 : 1;
    uint8_t v, w;
    reu_active = 1;
    reu_ba_delay = 0; reu_ba_last = 0;
    reu_set_rate((rec.command & 3) != 1);
    switch (rec.command & 3) {
    case 0:                            /* C64 -> REU */
        v = 0;
        while (len) {
            reu_alarms();
            v = mem_read(ha);
            reu_post_read();
            reu_poke(ra, v);
            ha = (uint16_t)(ha + hs); ra = reu_next(ra, rs); len--;
        }
        reu_end(ha, ra, 1, 0x40);
        reu_bus = v;
        break;
    case 1:                            /* REU -> C64 */
        while (len) {
            reu_bus = v = reu_peek(ra);
            reu_put(ha, v);
            vicii.last_bus_phi2 = v;
            reu_post_write();
            reu_alarms();
            ha = (uint16_t)(ha + hs); ra = reu_next(ra, rs); len--;
        }
        if (reu_ba_last) { reu_alarms(); reu_post_read(); }
        reu_end(ha, ra, 1, 0x40);
        reu_bus = reu_peek(ra);
        break;
    case 2:                            /* swap */
        while (len) {
            w = reu_peek(ra);
            reu_alarms();
            v = mem_read(ha);
            reu_post_read();
            reu_poke(ra, v);
            reu_put(ha, w);
            vicii.last_bus_phi2 = w;
            reu_post_write();
            reu_alarms();
            ha = (uint16_t)(ha + hs); ra = reu_next(ra, rs); len--;
        }
        if (reu_ba_last) { reu_alarms(); reu_post_read(); }
        reu_end(ha, ra, 1, 0x40);
        break;
    default: {                         /* verify */
        uint8_t st = 0;
        while (len) {
            reu_alarms();
            w = reu_peek(ra);
            v = mem_read(ha);
            reu_post_read();
            ra = reu_next(ra, rs); ha = (uint16_t)(ha + hs); len--;
            if (w != v) {
                st |= 0x20;
                if (len >= 1) { reu_alarms(); reu_post_read(); }
                break;
            }
        }
        if (len == 0) { len = 1; st |= 0x40; }
        else if (len == 1 && reu_peek(ra) == mem_read(ha)) st |= 0x40;
        reu_end(ha, ra, len, st);
        break;
    }
    }
    reu_active = 0;
    rec.command = (uint8_t)((rec.command & ~0x80) | 0x10);
}
