/* SPDX-License-Identifier: GPL-3.0-or-later
 * Turbo's fast 6510 (included by c64.c).
 *
 * The exact engine (src/cpu.c) makes one call per bus access. That is right
 * for 1 MHz, but too slow for turbo. This one runs whole instructions on
 * plain memory, as many as fit into one machine cycle (turbo_n accesses),
 * and then lets the VIC-II, timers and interrupts do their cycle.
 *
 * It only knows the simple cases. Whatever it cannot do - I/O, the CPU port,
 * decimal arithmetic, undocumented opcodes, a change of the interrupt mask
 * while an interrupt waits, unusual cartridges - it leaves untouched, and
 * the exact engine does that one instruction. */

/* Where each page is read and written; NULL = the exact engine's job.
   Pointers are moved so that the full address indexes them. One set for each
   value of the CPU port, as programs may switch it all the time. */
typedef struct {
    const uint8_t *r[256];
    uint8_t *w[256];
    uint32_t end[256];                          /* last address where an instruction still fits into the same memory */
    bool io;                                    /* I/O is at $D000 */
    bool ready;
} fm_set;
static fm_set fm_sets[8], *fm_cur = fm_sets;
#define fm_r (fm->r)
#define fm_w (fm->w)
#define fm_end (fm->end)
#define fm_io (fm->io)
static unsigned fm_key = ~0u;
static const uint8_t *fm_lo;
static const uint8_t *fm_hi;

#define FM_AT(p, base) ((__typeof__(&(p)[0]))((uintptr_t)(p) - (base)))
static void fm_range(fm_set *const fm, unsigned first, unsigned last, const uint8_t *p)
{
    for (unsigned i = first; i <= last; i++) fm_r[i] = p ? FM_AT(p, first << 8) : NULL;
}
static inline unsigned fm_now(void)
{
    return (port_lines() & 7u) | (unsigned)cart_game << 3 | (unsigned)cart_exrom << 4 | (unsigned)(cart_ram_on != 0) << 5
        | (unsigned)(cart_flash_wr != 0) << 6 | (unsigned)(cart_special != 0) << 7 | (unsigned)(reu_kb != 0) << 8;
}
/* The same decisions as mem_read(), mem_read_cart() and mem_write(). */
static void fm_pages(fm_set *const fm)
{
    const unsigned port = port_lines() & 7;
    const uint8_t *const roml = cart_special ? NULL : cart_roml_ptr;
    const uint8_t *const romh = cart_special && cart_kind == CRT_EASYFLASH ? NULL : rk_cart_romh_ptr;
    for (unsigned i = 0; i < 256; i++) { fm_r[i] = mem_ram; fm_w[i] = mem_ram; }
    fm_r[0] = NULL; fm_w[0] = NULL;             /* $00/$01; zero page modes check them themselves */
    if (cart_game && !cart_exrom) {             /* Ultimax */
        for (unsigned i = 0x10; i < 256; i++) { fm_r[i] = NULL; fm_w[i] = NULL; }
        fm_range(fm, 0x80, 0x9f, roml);
        fm_range(fm, 0xe0, 0xff, romh);
        fm_io = true;
        return;
    }
    const bool io = (port & 3) && (port & 4);
    fm_io = io;
    if (cart_exrom && (port & 3) == 3) fm_range(fm, 0x80, 0x9f, roml);
    if (cart_game) { if (port & 2) fm_range(fm, 0xa0, 0xbf, romh); }
    else if ((port & 3) == 3) fm_range(fm, 0xa0, 0xbf, rom_basic);
    if (io) for (unsigned i = 0xd0; i < 0xe0; i++) { fm_r[i] = NULL; fm_w[i] = NULL; }
    else if (cart_game ? (port & 2) : (port & 3)) fm_range(fm, 0xd0, 0xdf, rom_chargen);
    if (port & 2) fm_range(fm, 0xe0, 0xff, rom_kernal);
    if (cart_ram_on && cart_exrom) for (unsigned i = 0x80; i < 0xa0; i++) fm_w[i] = NULL;
    if (cart_flash_wr) for (unsigned i = 0x80; i < 256; i++) fm_w[i] = NULL;
    if (reu_kb) fm_w[0xff] = NULL;              /* $FF00 starts a transfer */
}

static __attribute__((noinline, cold)) void fm_select(void)     /* rare: keep it out of fast_run()'s way */
{
    const unsigned key = fm_now();
    if ((key ^ fm_key) >> 3 || fm_lo != cart_roml_ptr || fm_hi != rk_cart_romh_ptr)
        for (unsigned i = 0; i < 8; i++) fm_sets[i].ready = false;
    fm_key = key; fm_lo = cart_roml_ptr; fm_hi = rk_cart_romh_ptr;
    fm_set *const fm = fm_cur = &fm_sets[key & 7];
    if (fm->ready) return;
    fm_pages(fm);
    for (int i = 255; i >= 0; i--) fm_end[i] = i < 255 && fm_r[i + 1] == fm_r[i] ? fm_end[i + 1] : ((uint32_t)i << 8) + 0xfd;
    fm->ready = true;
}

/* How it is built: a host pointer runs through the program (ip), each opcode
   ends with its own jump to the next one, and everything lives in registers.
   For that no variable may be needed across a call: whoever calls something
   saves the state in `fs` and loads it again (F_SAVE, F_LOAD). */
static struct {
    uint32_t pc;
    int left;                   /* accesses left in this machine cycle */
    unsigned a, x, y, sp, nz, c, vf, lastw;
    unsigned p;                 /* only I and D (and B); always kept here */
    unsigned pixel, stop;       /* fast_pixels(): the last one; true: something else has to look */
} fs;
/* Z = the low 8 bits are 0, N = bit 7 or 8 is set. */
#define F_NZ(v) (nz = (uint8_t)(v))
#define F_NZ2(n_, zero) (nz = ((n_) & 0x80) << 1 | !(zero))
#define F_N (nz & 0x180)
#define F_Z (!(nz & 0xff))
#define F_SAVE (fs.left = left, fs.a = a, fs.x = x, fs.y = y, fs.sp = sp, fs.nz = nz, fs.c = c, fs.vf = vf, fs.lastw = lastw, fs.pc = (uint32_t)(ip - base), fs_base = base, fs_lim = lim)
#define F_LOAD (left = fs.left, a = fs.a, x = fs.x, y = fs.y, sp = fs.sp, nz = fs.nz, c = fs.c, vf = fs.vf, lastw = fs.lastw, \
    base = fs_base, lim = fs_lim, ip = base + fs.pc)
static const uint8_t *fs_base, *fs_lim;         /* the program's memory: address 0, last safe start of an instruction */

/* VIC-II registers and colour RAM: no waiting, see turbo_io(). Programs draw
   with them, so the access has its exact place: it is the instruction's last
   one, and the machine cycle may end before it. Then the next instruction
   must look first if something waits: F_LOOK makes `left` negative for that. */
#define F_LOOK (1 << 24)
static unsigned turbo_recip;
/* (room for it must be there: rk_cev_n < RK_CEV_MAX) */
static inline __attribute__((always_inline)) void turbo_colour(unsigned r, unsigned v, unsigned at)
{
    v &= 0x0f;
    if (vicii.regs[r] == v) return;
    vicii.regs[r] = (uint8_t)v;
    const unsigned n = rk_cev_n;
    rk_cev[n] = (uint16_t)((at * 8 * turbo_recip >> 16) << 8 | (r - 0x20) << 4 | v);
    rk_cev_n = n + 1;
}
static inline unsigned fast_raster(uint32_t ea)
{
    return (ea & 1) ? (vicii.regs[0x11] & 0x7fu) | (vicii.raster_line >> 1 & 0x80) : (uint8_t)vicii.raster_line;
}
/* The same two register groups, for accesses where a new machine cycle has begun. */
#define FS_COLOUR(ea) (((ea) & 0x0c00) == 0 && ((ea) & 0x3fu) - 0x20u < 15u)
#define FS_RASTER(ea) (((ea) & 0x0c00) == 0 && (((ea) & 0x3f) == 0x11 || ((ea) & 0x3f) == 0x12))
static __attribute__((noinline)) void fast_clk(void) { vicii.last_bus_phi2 = (uint8_t)fs.lastw; clk_inc(); }
static inline bool fast_stop(void)
{
    return maincpu_clk >= lines_next_clk || c64_cia_real || kawari_glue_frame_done || reu_pending || cpu.nmi_pending
        || ((irq_line || irqpend) && !(fs.p & 4)) || (turbo_badline && ba_low) || turbo_want < turbo_n;
}
static __attribute__((noinline)) uint8_t fast_io_read(uint32_t ea, int cyc)
{
    int look = 0;
    if (fs.left <= cyc - 1) { fs.left += (int)turbo_n; fast_clk(); look = fast_stop() ? F_LOOK : 0; }
    vicii.last_bus_phi2 = (uint8_t)fs.lastw;
    const uint8_t v = FS_RASTER(ea) ? (uint8_t)fast_raster(ea) : io_read((uint16_t)ea);
    fs.left -= TURBO_VIC_WAIT + look;
    return v;
}
/* The CIAs' timers, which programs poll to measure time. Like all I/O that
   keeps the 1 MHz clock (turbo_io), the read ends the machine cycle. */
#define F_TIMER(ea) (((ea) & 0xfe0c) == 0xdc04 && fm_io && !c64_cia_real)
static __attribute__((noinline)) uint8_t fast_timer_read(uint32_t ea, int cyc)
{
    int look = 0;
    if (fs.left <= cyc - 1) { fast_clk(); look = fast_stop() ? F_LOOK : 0; }
    vicii.last_bus_phi2 = (uint8_t)fs.lastw;
    const uint8_t v = io_read((uint16_t)ea);
    fs.left = cyc - look;
    return v;
}
static __attribute__((noinline)) void fast_io_write(uint32_t ea, unsigned v, int cyc)
{
    int look = 0;
    if (fs.left <= cyc - 1) { fs.left += (int)turbo_n; fast_clk(); look = fast_stop() ? F_LOOK : 0; }
    vicii.last_bus_phi2 = (uint8_t)fs.lastw;
    const unsigned at = (unsigned)((int)turbo_n - fs.left + cyc - 1);
    if (FS_COLOUR(ea) && rk_cev_n < RK_CEV_MAX) turbo_colour(ea & 0x3f, v, at);
    else turbo_vic_write((uint16_t)ea, (uint8_t)v, at);
    fs.lastw = (uint8_t)v;
    fs.left -= look;
}
/* The machine cycle is over. True: something else has to look. */
static __attribute__((noinline)) bool fast_tick(void)
{
    if (fs.left < -(F_LOOK / 2)) fs.left += F_LOOK;
    vicii.last_bus_phi2 = (uint8_t)fs.lastw;
    while (fs.left <= 0) { fs.left += (int)turbo_n; clk_inc(); }
    return fast_stop();
}

/* Programs that draw with the CPU load a pixel and store it to a colour
   register, over and over, with an unrolled row of such pairs. This runs a
   row of them, also across machine cycles, exactly as the single
   instructions would. It ends before a pair with anything special. Returns
   the number of instructions done; ix: the index, or 0. */
typedef uint32_t __attribute__((aligned(1), may_alias)) fast_u32;
typedef uint64_t __attribute__((aligned(1), may_alias)) fast_u64;
#define PX_SAME 0x0000ffffff0000ffull           /* both opcodes and the register */
static __attribute__((noinline)) unsigned fast_pixels(const fm_set *const fm, const unsigned ix)
{
    const uint8_t *const base = fs_base, *const lim = fs_lim - 6, *ip = base + fs.pc;
    uint64_t w = *(const fast_u64 *)ip;
    const uint64_t same = w & PX_SAME;
    const unsigned r = (unsigned)(w >> 32) & 0xff;
    if (r - 0x20u >= 15u || !fm_io || turbo_n < 8) return 0;
    const int n = (int)turbo_n;
    const unsigned q = 8 * turbo_recip, tag = (r - 0x20) << 4;
    int left = fs.left;
    unsigned count = 0, v = 0, lastw = fs.lastw, ev = rk_cev_n, was = vicii.regs[r];
    bool stop = false;
#define PX_CLK do { rk_cev_n = ev; vicii.regs[r] = (uint8_t)was; vicii.last_bus_phi2 = (uint8_t)lastw; clk_inc(); ev = rk_cev_n; } while (0)
    for (;;) {
        const uint32_t lo = ((uint32_t)(w >> 8) & 0xff) + ix;
        const uint8_t *const m = fm_r[(uint8_t)(w >> 16)];
        if (__builtin_expect(ip > lim || lo > 0xff || !m || (w & PX_SAME) != same, 0)) break;
        v = m[((uint32_t)(w >> 8) & 0xff00) + lo];
        if (__builtin_expect(left < 8, 0)) {
            /* the machine cycle ends after the load, or within the store */
            left -= 4;
            if (left <= 0) {
                do { left += n; PX_CLK; } while (left <= 0);
                if (fast_stop()) { ip += 3; count++; stop = true; break; }
            }
            if (left <= 3) { left += n; PX_CLK; stop = fast_stop(); }
            left += 4;                          /* as if the load were in this cycle, too */
        }
        const unsigned at = (unsigned)(n - left + 7);
        lastw = v;
        if ((v & 15) != was) {
            was = v & 15;
            if (__builtin_expect(ev == RK_CEV_MAX, 0)) { rk_cev_full(r - 0x20); ev = rk_cev_n; }
            rk_cev[ev++] = (uint16_t)(at * q >> 16 << 8 | tag | was);
        }
        ip += 6; left -= 8; count += 2;
        if (__builtin_expect(left <= 0, 0) && !stop) {
            do { left += n; PX_CLK; } while (left <= 0);
            stop = fast_stop();
        }
        if (__builtin_expect(stop, 0)) break;
        w = *(const fast_u64 *)ip;
    }
#undef PX_CLK
    rk_cev_n = ev; vicii.regs[r] = (uint8_t)was;
    fs.pc = (uint32_t)(ip - base); fs.left = left; fs.lastw = lastw; fs.pixel = v; fs.stop = stop;
    return count;
}

/* The same with two pixels in a byte: LDX (two pixels; absolute,Y or zero
   page), STX $D0xx, LDA table,X (the other pixel), STA $D0xx, and so on. The
   last value is the program's flags, so fs gets everything here. */
static __attribute__((noinline)) unsigned fast_pixels2(const fm_set *const fm)
{
    const uint8_t *const base = fs_base, *const lim = fs_lim - 6, *ip = base + fs.pc;
    uint64_t w = *(const fast_u64 *)ip;
    const unsigned r = (unsigned)(w >> ((uint8_t)w == 0xa6 ? 24 : 32)) & 0xff;
    if (r - 0x20u >= 15u || !fm_io || turbo_n < 8) return 0;
    const int n = (int)turbo_n;
    const uint64_t rr = r, by_y = 0xd0008e0000beull | rr << 32, by_z = 0xd0008e00a6ull | rr << 24, by_x = 0xd0008d0000bdull | rr << 32;
    const unsigned q = 8 * turbo_recip, tag = (r - 0x20) << 4, y = fs.y;
    int left = fs.left;
    unsigned count = 0, x = fs.x, a = fs.a, v = 0, lastw = fs.lastw, ev = rk_cev_n, was = vicii.regs[r];
    bool stop = false;
#define PX_CLK do { rk_cev_n = ev; vicii.regs[r] = (uint8_t)was; vicii.last_bus_phi2 = (uint8_t)lastw; clk_inc(); ev = rk_cev_n; } while (0)
/* One pixel: a load of len bytes and cyc accesses got v, then the store. */
#define PX_ONE(len, cyc) { \
        if (__builtin_expect(left < (cyc) + 4, 0)) { \
            left -= (cyc); \
            if (left <= 0) { \
                do { left += n; PX_CLK; } while (left <= 0); \
                if (fast_stop()) { ip += (len); count++; stop = true; break; } \
            } \
            if (left <= 3) { left += n; PX_CLK; stop = fast_stop(); } \
            left += (cyc); \
        } \
        const unsigned at_ = (unsigned)(n - left + (cyc) + 3); \
        lastw = v; \
        if ((v & 15) != was) { \
            was = v & 15; \
            if (__builtin_expect(ev == RK_CEV_MAX, 0)) { rk_cev_full(r - 0x20); ev = rk_cev_n; } \
            rk_cev[ev++] = (uint16_t)(at_ * q >> 16 << 8 | tag | was); \
        } \
        ip += (len) + 3; left -= (cyc) + 4; count += 2; \
        if (__builtin_expect(left <= 0, 0) && !stop) { \
            do { left += n; PX_CLK; } while (left <= 0); \
            stop = fast_stop(); \
        } \
        if (__builtin_expect(stop, 0)) break; \
    }
    for (;;) {
        if (__builtin_expect(ip > lim, 0)) break;
        w = *(const fast_u64 *)ip;
        if ((w & PX_SAME) == by_y) {
            const uint32_t lo = ((uint32_t)(w >> 8) & 0xff) + y;
            const uint8_t *const m = fm_r[(uint8_t)(w >> 16)];
            if (__builtin_expect(lo > 0xff || !m, 0)) break;
            x = v = m[((uint32_t)(w >> 8) & 0xff00) + lo];
            PX_ONE(3, 4)
        } else {
            const unsigned z = (uint8_t)(w >> 8);
            if (__builtin_expect((w & 0xffffff00ffull) != by_z || z < 2, 0)) break;
            x = v = mem_ram[z];
            PX_ONE(2, 3)
        }
        if (__builtin_expect(ip > lim, 0)) break;
        w = *(const fast_u64 *)ip;
        const uint32_t lo = ((uint32_t)(w >> 8) & 0xff) + x;
        const uint8_t *const m = fm_r[(uint8_t)(w >> 16)];
        if (__builtin_expect((w & PX_SAME) != by_x || lo > 0xff || !m, 0)) break;
        a = v = m[((uint32_t)(w >> 8) & 0xff00) + lo];
        PX_ONE(3, 4)
    }
#undef PX_ONE
#undef PX_CLK
    rk_cev_n = ev; vicii.regs[r] = (uint8_t)was;
    fs.pc = (uint32_t)(ip - base); fs.left = left; fs.lastw = lastw; fs.x = x; fs.a = a; fs.pixel = v; fs.stop = stop;
    return count;
}

#define F_SLOW goto slow
#define F_RARE(x) __builtin_expect(!!(x), 0)
#define F_VIC(ea) (((ea) & 0xf400) == 0xd000 && fm_io && !kawari_reg((uint16_t)(ea)))
/* $D020-$D02E, written many times per machine cycle by programs that draw
   with them: straight into the list of changes. turbo_recip: 65536 / turbo_n,
   rounded up (exact here, the positions are far below that). */
#define F_COLOUR(ea, cyc) (((ea) & 0xfc00) == 0xd000 && ((ea) & 0x3fu) - 0x20u < 15u && fm_io && left > (int)(cyc) - 1 && rk_cev_n < RK_CEV_MAX)
/* $D011 and $D012: programs wait for a raster line with nothing but these. */
#define F_RASTER(ea, cyc) ((((ea) & 0xfc3f) == 0xd011 || ((ea) & 0xfc3f) == 0xd012) && fm_io && left > (int)(cyc) - 1)
#define F_R(ea, to, cyc) do { const uint8_t *const m_ = fm_r[(ea) >> 8]; if (__builtin_expect(m_ != NULL, 1)) (to) = m_[ea]; \
    else if (F_RASTER(ea, cyc)) { (to) = fast_raster(ea); left -= TURBO_VIC_WAIT; } \
    else if (F_VIC(ea)) { F_SAVE; const uint8_t r_ = fast_io_read(ea, (int)(cyc)); F_LOAD; (to) = r_; } \
    else if (F_TIMER(ea)) { F_SAVE; const uint8_t r_ = fast_timer_read(ea, (int)(cyc)); F_LOAD; (to) = r_; } else F_SLOW; } while (0)
#define F_W(ea, v, cyc) do { uint8_t *const m_ = fm_w[(ea) >> 8]; if (__builtin_expect(m_ != NULL, 1)) m_[ea] = (uint8_t)(lastw = (v)); \
    else if (F_COLOUR(ea, cyc)) { lastw = (v); turbo_colour((ea) & 0x3f, lastw, (unsigned)((int)turbo_n - left + (int)(cyc) - 1)); } \
    else if (F_VIC(ea)) { F_SAVE; fast_io_write(ea, v, (int)(cyc)); F_LOAD; } else F_SLOW; } while (0)
/* an indexed store reads its address first, but over a page end another one */
#define F_DUMMY do { if (F_RARE(!fm_w[ea >> 8]) && TURBO_VIC_WAIT && !cross && F_VIC(ea)) left--; } while (0)
/* effective addresses */
#define F_B1 ((uint32_t)ip[1])
#define F_B2 ((uint32_t)ip[1] | (uint32_t)ip[2] << 8)
#define F_ABS const uint32_t ea = F_B2
#define F_ZP const uint32_t ea = F_B1; if (F_RARE(ea < 2)) F_SLOW
#define F_ZPI(r) const uint32_t ea = (uint8_t)(F_B1 + (r)); if (F_RARE(ea < 2)) F_SLOW
/* An index over a page end makes a read at the wrong page first: harmless
   in memory, not in I/O. Reads take a cycle more then, writes always. */
#define F_IDX(b_, r) const uint32_t ba = (b_); const uint32_t ea = (uint16_t)(ba + (r)); \
    const unsigned cross = ((ba ^ ea) >> 8) != 0; if (F_RARE(cross) && !fm_r[ba >> 8]) F_SLOW
#define F_ABI(r) F_IDX(F_B2, r)
#define F_PTR(zp) const unsigned zp_ = (zp); if (F_RARE((uint8_t)(zp_ - 2) > 252)) F_SLOW; \
    const uint32_t pt = mem_ram[zp_] | (uint32_t)mem_ram[zp_ + 1] << 8
#define F_IZX F_PTR((uint8_t)(F_B1 + x)); const uint32_t ea = pt
#define F_IZY F_PTR(F_B1); F_IDX(pt, y)

#ifdef C64_FASTTEST
#define F_COUNT if (limit && count == limit) goto out; count++
#else
#define F_COUNT count++
#endif
/* on to the next instruction */
#define F_GO do { if (F_RARE(left <= 0)) goto tick; if (F_RARE(ip > lim)) goto page; F_COUNT; goto *ops[*ip]; } while (0)
#define F_NEXT(len, cyc) do { ip += (len); left -= (int)(cyc); F_GO; } while (0)
/* a jump: the address may be in other memory */
#define F_JUMP(to, cyc) do { pc = (to); left -= (int)(cyc); goto jump; } while (0)
/* all addressing modes of the group ORA AND EOR ADC LDA CMP SBC; DO uses `v` */
#define F_GROUP(G, PRE, DO) \
    G##_09: { PRE; const unsigned v = F_B1; DO; F_NEXT(2, 2); } \
    G##_05: { PRE; F_ZP; const unsigned v = mem_ram[ea]; DO; F_NEXT(2, 3); } \
    G##_15: { PRE; F_ZPI(x); const unsigned v = mem_ram[ea]; DO; F_NEXT(2, 4); } \
    G##_0d: { PRE; F_ABS; unsigned v; F_R(ea, v, 4); DO; F_NEXT(3, 4); } \
    G##_1d: { PRE; F_ABI(x); unsigned v; F_R(ea, v, 4 + cross); DO; F_NEXT(3, 4 + cross); } \
    G##_19: { PRE; F_ABI(y); unsigned v; F_R(ea, v, 4 + cross); DO; F_NEXT(3, 4 + cross); } \
    G##_01: { PRE; F_IZX; unsigned v; F_R(ea, v, 6); DO; F_NEXT(2, 6); } \
    G##_11: { PRE; F_IZY; unsigned v; F_R(ea, v, 5 + cross); DO; F_NEXT(2, 5 + cross); }
#define F_GROUP_T(o, G) [o + 0x09] = &&G##_09, [o + 0x05] = &&G##_05, [o + 0x15] = &&G##_15, [o + 0x0d] = &&G##_0d, \
    [o + 0x1d] = &&G##_1d, [o + 0x19] = &&G##_19, [o + 0x01] = &&G##_01, [o + 0x11] = &&G##_11
/* read-modify-write: v in, v out. ROM under it is read, the RAM written;
   nothing outside memory. */
#define F_RMWM(cyc) const uint8_t *const r_ = fm_r[ea >> 8]; uint8_t *const w_ = fm_w[ea >> 8]; if (F_RARE(!r_ || !w_)) F_SLOW; unsigned v = r_[ea]
#define F_RMW(G, DO) \
    G##_06: { F_ZP; unsigned v = mem_ram[ea]; DO; mem_ram[ea] = (uint8_t)(lastw = v); F_NEXT(2, 5); } \
    G##_16: { F_ZPI(x); unsigned v = mem_ram[ea]; DO; mem_ram[ea] = (uint8_t)(lastw = v); F_NEXT(2, 6); } \
    G##_0e: { F_ABS; F_RMWM(6); DO; w_[ea] = (uint8_t)(lastw = v); F_NEXT(3, 6); } \
    G##_1e: { F_ABI(x); F_RMWM(7); DO; w_[ea] = (uint8_t)(lastw = v); F_NEXT(3, 7); }
#define F_RMW_T(o, G) [o + 0x06] = &&G##_06, [o + 0x16] = &&G##_16, [o + 0x0e] = &&G##_0e, [o + 0x1e] = &&G##_1e
#define F_DEC if (F_RARE(fs.p & 8)) F_SLOW
#define F_ADD(val) do { const unsigned q_ = (val), t_ = a + q_ + c; \
    vf = ((~(a ^ q_) & (a ^ t_)) >> 1) & 0x40; c = t_ >> 8; a = (uint8_t)t_; F_NZ(a); } while (0)
#define F_CP(r) do { const unsigned t_ = (r) - v; c = t_ < 0x100; F_NZ(t_); } while (0)
#define F_BR(cond) do { if (cond) { const uint32_t at_ = (uint32_t)(ip - base) + 2, to_ = (uint16_t)(at_ + (uint32_t)(int8_t)ip[1]); \
    if (F_RARE((to_ ^ at_) >> 8)) F_JUMP(to_, 4); ip = base + to_; left -= 3; F_GO; } F_NEXT(2, 2); } while (0)
/* Drawing with the CPU, see fast_pixels(). The test: STA/STX/STY $D0xx next. */
#define F_PIXELS(ST, q, IX, usual) { \
    if (F_RARE((*(const fast_u32 *)(ip + 2) & 0xff00ff00u) == (0xd0000000u | (ST) << 8)) && F_PAIRS_OK) { \
        F_SAVE; \
        const unsigned k_ = fast_pixels(fm, IX); \
        F_LOAD; \
        if (k_) { \
            q = fs.pixel; F_NZ(q); count += k_ - 1; \
            if (fs.stop) goto out; \
            F_GO; \
        } \
    } \
    goto usual; }
#define F_PIXELS2(at, usual) { \
    if (F_RARE((*(const fast_u32 *)(ip + (at) - 1) & 0xff00ff00u) == 0xd0008e00u) && F_PAIRS_OK) { \
        F_SAVE; \
        const unsigned k_ = fast_pixels2(fm); \
        F_LOAD; \
        if (k_) { \
            F_NZ(fs.pixel); count += k_ - 1; \
            if (fs.stop) goto out; \
            F_GO; \
        } \
    } \
    goto usual; }
#ifdef C64_FASTTEST
#define F_PAIRS_OK !limit
#else
#define F_PAIRS_OK 1
#endif
#define F_ST(cyc, r) do { mem_ram[ea] = (uint8_t)(lastw = (r)); F_NEXT(2, cyc); } while (0)
#define F_IMP(DO) { DO; F_NEXT(1, 2); }
/* An interrupt waits and this instruction may let it in or keep it out. Not
   when interrupts stay off all along, as in a program that runs under SEI
   while the KERNAL's timer interrupt waits: PLP was slow there each time. */
#define F_MASK(after) if (F_RARE((irq_line || irqpend) && !(fs.p & (after) & 4))) F_SLOW

/* Before an instruction, with cpu.irq up to date: may fast_run() start? */
static inline bool fast_ok(void)
{
    return !reu_pending && !(turbo_badline && ba_low) && !cpu.nmi_pending && !cpu.reset_pending && !cpu.reset_line && !cpu.jammed && !cpu.fault
        && !(cpu.irq && (!(cpu.p & 4) || OPINFO_DISABLES_IRQ(cpu.last_opcode)));
}

/* Runs until something else has to look: true = go on with the main loop,
   false = the exact engine must do the instruction at cpu.pc. `limit`
   (tests): stop after so many instructions, without running a cycle. */
#ifdef __aarch64__
__attribute__((target("general-regs-only")))    /* or the compiler parks A, X, Y in vector registers */
#endif
static __attribute__((noinline)) bool fast_run(unsigned limit)
{
    static const void *const ops[256] = {
        [0 ... 255] = &&slow,
        F_GROUP_T(0x00, ora), F_GROUP_T(0x20, and), F_GROUP_T(0x40, eor), F_GROUP_T(0x60, adc),
        F_GROUP_T(0xa0, lda), F_GROUP_T(0xc0, cmp), F_GROUP_T(0xe0, sbc),
        F_RMW_T(0x00, asl), F_RMW_T(0x20, rol), F_RMW_T(0x40, lsr), F_RMW_T(0x60, ror), F_RMW_T(0xc0, dec), F_RMW_T(0xe0, inc),
        [0x0a] = &&o_0a, [0x2a] = &&o_2a, [0x4a] = &&o_4a, [0x6a] = &&o_6a,
        [0x85] = &&o_85, [0x86] = &&o_86, [0x84] = &&o_84, [0x95] = &&o_95, [0x94] = &&o_94, [0x96] = &&o_96,
        [0x8d] = &&o_8d, [0x8e] = &&o_8e, [0x8c] = &&o_8c, [0x9d] = &&o_9d, [0x99] = &&o_99, [0x81] = &&o_81, [0x91] = &&o_91,
        [0xa2] = &&o_a2, [0xb6] = &&o_b6, 
        [0xa0] = &&o_a0, [0xa4] = &&o_a4, [0xb4] = &&o_b4, [0xbc] = &&o_bc,
        [0xe0] = &&o_e0, [0xe4] = &&o_e4, [0xec] = &&o_ec, [0xc0] = &&o_c0, [0xc4] = &&o_c4, [0xcc] = &&o_cc,
        [0x24] = &&o_24, [0x2c] = &&o_2c, [0xe8] = &&o_e8, [0xc8] = &&o_c8, [0xca] = &&o_ca, [0x88] = &&o_88,
        [0xaa] = &&o_aa, [0xa8] = &&o_a8, [0x8a] = &&o_8a, [0x98] = &&o_98, [0xba] = &&o_ba, [0x9a] = &&o_9a, [0xea] = &&o_ea,
        [0x18] = &&o_18, [0x38] = &&o_38, [0xb8] = &&o_b8, [0xd8] = &&o_d8, [0xf8] = &&o_f8, [0x58] = &&o_58, [0x78] = &&o_78,
        [0x28] = &&o_28, [0x40] = &&o_40, [0x48] = &&o_48, [0x08] = &&o_08, [0x68] = &&o_68, [0x20] = &&o_20, [0x60] = &&o_60,
        [0x4c] = &&o_4c, [0x6c] = &&o_6c, [0x10] = &&o_10, [0x30] = &&o_30, [0x50] = &&o_50, [0x70] = &&o_70,
        [0xad] = &&p_ad, [0xbe] = &&p_be, [0xa6] = &&p_a6, [0xbd] = &&p_bd, [0xb9] = &&p_b9, [0xae] = &&p_ae, [0xac] = &&p_ac,
        [0x90] = &&o_90, [0xb0] = &&o_b0, [0xd0] = &&o_d0, [0xf0] = &&o_f0,
    };
    if (fm_key != fm_now() || fm_lo != cart_roml_ptr || fm_hi != rk_cart_romh_ptr) fm_select();
    const fm_set *const fm = fm_cur;
    turbo_recip = (65535u + turbo_n) / turbo_n;
    uint32_t pc = cpu.pc;
    unsigned a = cpu.a, x = cpu.x, y = cpu.y, sp = cpu.sp, nz, c = cpu.p & 1, vf = cpu.p & 0x40, lastw = vicii.last_bus_phi2, count = 0;
    int left = (int)turbo_n - (int)turbo_frac;
    const uint8_t *ip = mem_ram, *base = mem_ram, *lim = mem_ram;
    bool ret = true;
    F_NZ2(cpu.n, cpu.z == 0);
    fs.p = cpu.p & ~0x41u;      /* the others have their own */

jump:   /* go on at pc */
#ifdef C64_FASTTEST
    if (limit && count == limit) goto done;
#endif
    base = fm_r[pc >> 8];
    lim = base + fm_end[pc >> 8];
    if (F_RARE(!base)) {
        base = ip = mem_ram; lim = mem_ram + 0xfd;
        if (pc < 2 || pc > 0xfd) { if (left <= 0) { ip = base + pc; lim = NULL; goto tick; } goto slow_pc; }      /* BASIC's CHRGET is in page 0 */
    }
    ip = base + pc;
    if (F_RARE(left <= 0)) goto tick;
    if (F_RARE(ip > lim)) goto slow_pc;         /* the instruction may reach into other memory */
    F_COUNT;
    goto *ops[*ip];
page:   /* over the end of this memory */
    pc = (uint16_t)(ip - base);
    goto jump;
tick:
    F_SAVE;
    {
        const bool stop = fast_tick();
        F_LOAD;
        if (stop) goto out;
    }
    if (F_RARE(ip > lim)) goto page;
    F_COUNT;
    goto *ops[*ip];

    p_ad: F_PIXELS(0x8du, a, 0, lda_0d)
    p_bd: F_PIXELS(0x8du, a, x, lda_1d)
    p_b9: F_PIXELS(0x8du, a, y, lda_19)
    p_ae: F_PIXELS(0x8eu, x, 0, o_ae)
    p_be: F_PIXELS2(3, o_be)
    p_a6: F_PIXELS2(2, o_a6)
    p_ac: F_PIXELS(0x8cu, y, 0, o_ac)
    F_GROUP(ora, , { a |= v; F_NZ(a); })
    F_GROUP(and, , { a &= v; F_NZ(a); })
    F_GROUP(eor, , { a ^= v; F_NZ(a); })
    F_GROUP(adc, F_DEC, F_ADD(v))
    F_GROUP(lda, , { a = v; F_NZ(a); })
    F_GROUP(cmp, , F_CP(a))
    F_GROUP(sbc, F_DEC, F_ADD((uint8_t)~v))
    F_RMW(asl, { c = v >> 7; v = (uint8_t)(v << 1); F_NZ(v); })
    F_RMW(rol, { const unsigned o_ = c; c = v >> 7; v = (uint8_t)(v << 1 | o_); F_NZ(v); })
    F_RMW(lsr, { c = v & 1; v >>= 1; F_NZ(v); })
    F_RMW(ror, { const unsigned o_ = c; c = v & 1; v = (uint8_t)(v >> 1 | o_ << 7); F_NZ(v); })
    F_RMW(dec, { v = (uint8_t)(v - 1); F_NZ(v); })
    F_RMW(inc, { v = (uint8_t)(v + 1); F_NZ(v); })
    o_0a: F_IMP({ c = a >> 7; a = (uint8_t)(a << 1); F_NZ(a); })
    o_2a: F_IMP({ const unsigned o_ = c; c = a >> 7; a = (uint8_t)(a << 1 | o_); F_NZ(a); })
    o_4a: F_IMP({ c = a & 1; a >>= 1; F_NZ(a); })
    o_6a: F_IMP({ const unsigned o_ = c; c = a & 1; a = a >> 1 | o_ << 7; F_NZ(a); })
    /* stores */
    o_85: { F_ZP; F_ST(3, a); }
    o_86: { F_ZP; F_ST(3, x); }
    o_84: { F_ZP; F_ST(3, y); }
    o_95: { F_ZPI(x); F_ST(4, a); }
    o_94: { F_ZPI(x); F_ST(4, y); }
    o_96: { F_ZPI(y); F_ST(4, x); }
    o_8d: { F_ABS; F_W(ea, a, 4); F_NEXT(3, 4); }
    o_8e: { F_ABS; F_W(ea, x, 4); F_NEXT(3, 4); }
    o_8c: { F_ABS; F_W(ea, y, 4); F_NEXT(3, 4); }
    o_9d: { F_ABI(x); F_DUMMY; F_W(ea, a, 5); F_NEXT(3, 5); }
    o_99: { F_ABI(y); F_DUMMY; F_W(ea, a, 5); F_NEXT(3, 5); }
    o_81: { F_IZX; F_W(ea, a, 6); F_NEXT(2, 6); }
    o_91: { F_IZY; F_DUMMY; F_W(ea, a, 6); F_NEXT(2, 6); }
    /* X and Y */
    o_a2: x = F_B1; F_NZ(x); F_NEXT(2, 2);
    o_a6: { F_ZP; x = mem_ram[ea]; F_NZ(x); F_NEXT(2, 3); }
    o_b6: { F_ZPI(y); x = mem_ram[ea]; F_NZ(x); F_NEXT(2, 4); }
    o_ae: { F_ABS; unsigned v; F_R(ea, v, 4); x = v; F_NZ(x); F_NEXT(3, 4); }
    o_be: { F_ABI(y); unsigned v; F_R(ea, v, 4 + cross); x = v; F_NZ(x); F_NEXT(3, 4 + cross); }
    o_a0: y = F_B1; F_NZ(y); F_NEXT(2, 2);
    o_a4: { F_ZP; y = mem_ram[ea]; F_NZ(y); F_NEXT(2, 3); }
    o_b4: { F_ZPI(x); y = mem_ram[ea]; F_NZ(y); F_NEXT(2, 4); }
    o_ac: { F_ABS; unsigned v; F_R(ea, v, 4); y = v; F_NZ(y); F_NEXT(3, 4); }
    o_bc: { F_ABI(x); unsigned v; F_R(ea, v, 4 + cross); y = v; F_NZ(y); F_NEXT(3, 4 + cross); }
    o_e0: { const unsigned v = F_B1; F_CP(x); F_NEXT(2, 2); }
    o_e4: { F_ZP; const unsigned v = mem_ram[ea]; F_CP(x); F_NEXT(2, 3); }
    o_ec: { F_ABS; unsigned v; F_R(ea, v, 4); F_CP(x); F_NEXT(3, 4); }
    o_c0: { const unsigned v = F_B1; F_CP(y); F_NEXT(2, 2); }
    o_c4: { F_ZP; const unsigned v = mem_ram[ea]; F_CP(y); F_NEXT(2, 3); }
    o_cc: { F_ABS; unsigned v; F_R(ea, v, 4); F_CP(y); F_NEXT(3, 4); }
    o_24: { F_ZP; const unsigned v = mem_ram[ea]; F_NZ2(v, !(a & v)); vf = v & 0x40; F_NEXT(2, 3); }
    o_2c: { F_ABS; unsigned v; F_R(ea, v, 4); F_NZ2(v, !(a & v)); vf = v & 0x40; F_NEXT(3, 4); }
    o_e8: F_IMP({ x = (uint8_t)(x + 1); F_NZ(x); })
    o_c8: F_IMP({ y = (uint8_t)(y + 1); F_NZ(y); })
    o_ca: F_IMP({ x = (uint8_t)(x - 1); F_NZ(x); })
    o_88: F_IMP({ y = (uint8_t)(y - 1); F_NZ(y); })
    o_aa: F_IMP({ x = a; F_NZ(x); })
    o_a8: F_IMP({ y = a; F_NZ(y); })
    o_8a: F_IMP({ a = x; F_NZ(a); })
    o_98: F_IMP({ a = y; F_NZ(a); })
    o_ba: F_IMP({ x = sp; F_NZ(x); })
    o_9a: F_IMP({ sp = x; })
    o_ea: F_IMP({ })
    o_18: F_IMP({ c = 0; })
    o_38: F_IMP({ c = 1; })
    o_b8: F_IMP({ vf = 0; })
    o_d8: F_IMP({ fs.p &= ~8u; })
    o_f8: F_IMP({ fs.p |= 8; })
    /* the interrupt mask: only while nothing waits for it, see F_MASK */
    o_58: F_MASK(0); F_IMP({ fs.p &= ~4u; })
    o_78: F_MASK(4); F_IMP({ fs.p |= 4; })
    o_28: {
        const unsigned v = mem_ram[0x100 | (uint8_t)(sp + 1)];
        F_MASK(v);
        sp = (uint8_t)(sp + 1);
        fs.p = v & ~(0x41u | 0x92u); c = v & 1; vf = v & 0x40; F_NZ2(v, v & 2);
        F_NEXT(1, 4);
    }
    o_40: {
        const unsigned v = mem_ram[0x100 | (uint8_t)(sp + 1)];
        F_MASK(v);
        const uint32_t to = mem_ram[0x100 | (uint8_t)(sp + 2)] | (uint32_t)mem_ram[0x100 | (uint8_t)(sp + 3)] << 8;
        sp = (uint8_t)(sp + 3);
        fs.p = v & ~(0x41u | 0x92u); c = v & 1; vf = v & 0x40; F_NZ2(v, v & 2);
        F_JUMP(to, 6);
    }
    /* stack and jumps */
    o_48: mem_ram[0x100 | sp] = (uint8_t)(lastw = a); sp = (uint8_t)(sp - 1); F_NEXT(1, 3);
    o_08:
        lastw = (fs.p & 0x0c) | 0x30 | c | vf | (F_N ? 0x80 : 0) | (F_Z ? 2 : 0);
        mem_ram[0x100 | sp] = (uint8_t)lastw;
        sp = (uint8_t)(sp - 1); F_NEXT(1, 3);
    o_68: sp = (uint8_t)(sp + 1); a = mem_ram[0x100 | sp]; F_NZ(a); F_NEXT(1, 4);
    o_20: {
        const uint32_t back = (uint16_t)((uint32_t)(ip - base) + 2), lo = F_B1;
        /* the high byte is fetched after the pushes, which may hit it */
        mem_ram[0x100 | sp] = (uint8_t)(back >> 8);
        mem_ram[0x100 | (uint8_t)(sp - 1)] = (uint8_t)(lastw = (uint8_t)back);
        sp = (uint8_t)(sp - 2);
        F_JUMP(lo | (uint32_t)ip[2] << 8, 6);
    }
    o_60: {
        const uint32_t to = mem_ram[0x100 | (uint8_t)(sp + 1)] | (uint32_t)mem_ram[0x100 | (uint8_t)(sp + 2)] << 8;
        if (F_RARE(!fm_r[to >> 8])) F_SLOW;     /* it reads there once before it goes on */
        sp = (uint8_t)(sp + 2); F_JUMP((uint16_t)(to + 1), 6);
    }
    o_4c: F_JUMP(F_B2, 3);
    o_6c: {
        F_ABS;
        const uint8_t *const m = fm_r[ea >> 8];
        if (F_RARE(!m)) F_SLOW;
        F_JUMP(m[ea] | (uint32_t)m[(ea & 0xff00) | (uint8_t)(ea + 1)] << 8, 5);
    }
    o_10: F_BR(!F_N);
    o_30: F_BR(F_N);
    o_50: F_BR(!vf);
    o_70: F_BR(vf);
    o_90: F_BR(!c);
    o_b0: F_BR(c);
    o_d0: F_BR(!F_Z);
    o_f0: F_BR(F_Z);

slow:
    count--;
    ret = false;
out:
    pc = (uint32_t)(ip - base);
    goto done;
slow_pc:
    ret = false;
done:
    /* `count` instructions are done. Without one, last_opcode keeps its
       interrupt information from the exact engine. */
    if (count) cpu.last_opcode = 0xea;
    cpu.pc = (uint16_t)pc; cpu.a = (uint8_t)a; cpu.x = (uint8_t)x; cpu.y = (uint8_t)y; cpu.sp = (uint8_t)sp;
    cpu.n = F_N ? 0x80 : 0; cpu.z = !F_Z; cpu.p = (uint8_t)(fs.p | c | vf);
    vicii.last_bus_phi2 = (uint8_t)lastw;
    turbo_frac = (unsigned)((int)turbo_n - left);
    stats.instructions += count;
    return ret;
}

#ifdef C64_FASTTEST
/* Random instructions on random memory: this engine against the exact one.
   Registers, all memory and the number of accesses must be the same. */
#include <stdio.h>
static uint32_t ft_seed;
static uint32_t ft_rand(void) { ft_seed ^= ft_seed << 13; ft_seed ^= ft_seed >> 17; ft_seed ^= ft_seed << 5; return ft_seed; }
int c64_fasttest(unsigned seed, unsigned rounds)
{
    static uint8_t before[65536], after[65536];
    static unsigned done[256], left_out[256], waited[256];
    unsigned wrong = 0;
    ft_seed = seed * 2654435761u | 1;
    for (unsigned i = 0; i < 65536; i++) mem_ram[i] = (uint8_t)(ft_rand() >> 11);
    for (unsigned r = 0; r < rounds; r++) {
        turbo_n = 1000; turbo_frac = 0;
        port_ddr = 7; port_data = (uint8_t)(ft_rand() >> 9 & 7);
        cpu.pc = (uint16_t)(ft_rand() >> 7);
        cpu.a = (uint8_t)(ft_rand() >> 5); cpu.x = (uint8_t)(ft_rand() >> 5); cpu.y = (uint8_t)(ft_rand() >> 5); cpu.sp = (uint8_t)(ft_rand() >> 5);
        rk_cpu_set_status(&cpu, (uint8_t)((ft_rand() >> 5) & ((r & 7) ? 0xf7 : 0xff)));
        cpu.reset_pending = cpu.jammed = cpu.nmi_pending = cpu.irq = false; cpu.last_opcode = 0x123;
        irq_line = irqpend = false; reu_pending = 0;
        const bool waits = (r & 0x300) == 0x300 && (cpu.p & 4);     /* an interrupt waits, but they are off */
        irq_line = waits;
        /* a fresh instruction, some pointers near the page ends */
        mem_ram[cpu.pc] = (uint8_t)r; mem_ram[(uint16_t)(cpu.pc + 1)] = (uint8_t)(ft_rand() >> 9); mem_ram[(uint16_t)(cpu.pc + 2)] = (uint8_t)(ft_rand() >> 9);
        memcpy(before, mem_ram, 65536);
        const rk_cpu start = cpu;
        fm_key = ~0u;
        const unsigned op = mem_read(cpu.pc >= 2 && (cpu.pc >> 12) != 0xd ? cpu.pc : 2);
        const CLOCK clk0 = maincpu_clk;
        if (!fast_run(1)) {
            left_out[op]++;
            if (memcmp(before, mem_ram, 65536) || cpu.last_opcode != start.last_opcode || cpu.pc != start.pc || cpu.a != start.a || cpu.x != start.x || cpu.y != start.y || cpu.sp != start.sp
                || rk_cpu_status(&cpu) != rk_cpu_status(&start) || turbo_frac) { if (wrong++ < 10) printf("WRONG: %02x left, but changed something\n", op); }
            memcpy(mem_ram, before, 65536);
            continue;
        }
        done[op]++; if (waits) waited[op]++;
        const rk_cpu fast = cpu;
        const unsigned took = turbo_frac;
        memcpy(after, mem_ram, 65536);
        memcpy(mem_ram, before, 65536);
        cpu = start; turbo_frac = 0;
        const CLOCK clk = maincpu_clk;              /* a timer read ends the machine cycle */
        rk_cpu_step(&cpu);
        if (cpu.pc != fast.pc || cpu.a != fast.a || cpu.x != fast.x || cpu.y != fast.y || cpu.sp != fast.sp
            || (waits && (OPINFO_DISABLES_IRQ(cpu.last_opcode) || OPINFO_ENABLES_IRQ(cpu.last_opcode)))
            || rk_cpu_status(&cpu) != rk_cpu_status(&fast) || took != turbo_frac || clk - clk0 != maincpu_clk - clk || memcmp(after, mem_ram, 65536)) {
            if (wrong++ < 10)
                printf("WRONG: %02x at %04x port %u: exact pc %04x a %02x x %02x y %02x sp %02x p %02x cyc %u, fast %04x %02x %02x %02x %02x %02x %u, memory %s\n", op, start.pc, port_data,
                       cpu.pc, cpu.a, cpu.x, cpu.y, cpu.sp, rk_cpu_status(&cpu), turbo_frac,
                       fast.pc, fast.a, fast.x, fast.y, fast.sp, rk_cpu_status(&fast), took, memcmp(after, mem_ram, 65536) ? "differs" : "same");
        }
    }
    unsigned known = 0, total = 0;
    for (unsigned i = 0; i < 256; i++) { known += done[i] != 0; total += done[i]; }
    printf("seed %u: %u opcodes done fast, %u of %u instructions compared, %u WRONG\n", seed, known, total, rounds, wrong);
    printf("with an interrupt waiting: PLP %u, RTI %u, SEI %u, CLI %u done fast\n", waited[0x28], waited[0x40], waited[0x78], waited[0x58]);
    return wrong != 0;
}
#endif
