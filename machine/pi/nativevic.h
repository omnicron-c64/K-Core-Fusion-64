/* The picture on the C64's own VIC-II as well (test switch, POST /nvic).
   Core 2 queues every change to picture memory, colour memory and VIC-II
   registers with the time it is due (rk_nv_push). Core 3, free while no
   internal drive is on, writes them over the bus at that time. In between it
   compares the VIC-II's 16 KB, the colours and the registers with what it
   has written, which catches turbo, REU and direct loads.
   It also finds out where the real raster beam is; core 2 moves its clock so
   that both pictures are in step (nv_delay cycles apart).
   Serial-bus mode: display off and no writes, the bus belongs to the drives.
   Not done: RAM under $D000-$DFFF (a write there reaches the I/O chips).
   Included by kernel.cpp. */
struct NvEntry { u64 due; u16 a; u8 v, ba; };       /* ba: written while BA was low, see rad_nv_write */
static constexpr unsigned NV_RING = 8192;
static NvEntry nv_ring[NV_RING] __attribute__((aligned(64)));
static u32 nv_head __attribute__((aligned(64)));
static u32 nv_tail __attribute__((aligned(64)));
static u8 nv_ram[65536], nv_col[1024], nv_reg[0x2f];
static volatile int nv_quit, nv_running, nv_regs_lost, nv_all_lost;
/* While a fast loader talks to an internal drive, the emulation can run up to
   half a millisecond late: then more time in between. With the real port in use
   not, as its bank bits are written at once. */
static volatile unsigned nv_delay = 16;
static unsigned nv_delay_plain = 16, nv_delay_drive = 1500;
static volatile s64 nv_err;                    /* ticks core 2 shall move its clock */
static volatile int nv_err_new;
static unsigned nv_far, nv_lost; static int nv_phase;   /* percent of a cycle */
static s64 nv_drift;                           /* 1/1000 ticks per picture */
static volatile u64 nv_zero_tick;              /* when the emulated picture began (raster line 0) */
/* The real beam is in the lines nobody sees, with at least a millisecond left
   of them: core 0 works then, as its use of the peripheral bus delays core 3's
   writes now and then. /nvic?gate=0: 500 times a second at any time instead. */
static volatile int nv_gate = 1;
static inline bool nv_unseen(u64 now)
{
    const u64 zero = nv_zero_tick;
    if (!nv_gate || !zero || !nv_running) return true;
    const u64 frame = u64(c64_frame_cycles) * pmu_hz / c64_hz;
    const u64 pos = (now + 9 * frame - zero - u64(nv_delay) * pmu_hz / c64_hz) % frame * c64_hz / pmu_hz;   /* cycles since its raster line 0 */
    return c64_ntsc ? pos < 15 * 65 : pos >= 300 * 63 || pos < 4 * 63;
}
struct NvStats { u64 pushed, written, dropped, scrubbed, late, late_max, repeats; u32 aligns, align_bad, blanked; s64 err_last; };
static NvStats nv_st;

static u16 nv_reg_sent[0x2f];                  /* core 2: the value queued last + 1; 0: not known */
static volatile int nv_off;                    /* test (/nvic?off=): writes this many cycles later */
extern "C" void nv_push_fn(uint16_t a, uint8_t v)     /* core 2 */
{
    /* INC, ASL and the like write the old value first, a cycle before the new
       one: nothing to do for the first, and it made the second one late. */
    if ((a & 0xffc0) == 0xd000 && (a & 0x3f) < 0x2f) {
        /* Without the bits that do not exist: they read as 1, so the first write
           of INC $D016 after STA has them set. */
        const unsigned r = a & 0x3f, w = r >= 0x20 ? v & 0x0f : r == 0x16 ? v & 0x1f : r == 0x18 ? v & 0xfe : v;
        u16 &sent = nv_reg_sent[r];
        if (sent == w + 1) return;
        sent = u16(w + 1);
    }
    const u32 h = nv_head;
    if (h - __atomic_load_n(&nv_tail, __ATOMIC_ACQUIRE) >= NV_RING) { nv_st.dropped++; return; }
    /* + 1: found with VICE's d011h1.prg, where each cycle moves the first text
       row by one character: only so the real VIC-II shows the same. */
    nv_ring[h & (NV_RING - 1)] = { t0_ticks + clk_to_ticks(c64_clock() + nv_delay + 1 + nv_off), a, v, u8(c64_ba_low()) };
    __atomic_store_n(&nv_head, h + 1, __ATOMIC_RELEASE);
    nv_st.pushed++;
}
static volatile bool nv_kawari;                /* only a Kawari can make this picture */
/* Core 2 at the end of a picture. */
static void nv_frame_end(void)
{
    if (!rk_nv_on) return;
    nv_kawari = c64_kawari_picture();
    const unsigned want = drive_enabled && !c64_bus_shared() ? nv_delay_drive : nv_delay_plain;
    if (want != nv_delay) {        /* the real picture stays where it is, the emulation moves */
        t0_ticks += (s64(nv_delay) - s64(want)) * s64(pmu_hz) / s64(c64_hz);
        nv_delay = want;
    }
    if (nv_err_new) {
        const s64 e = nv_err;
        __atomic_store_n(&nv_err_new, 0, __ATOMIC_RELEASE);
        if (!iec_active) t0_ticks += e;
    }
    nv_zero_tick = t0_ticks + clk_to_ticks(c64_clock()) - u64(c64_raster_pos()) * pmu_hz / c64_hz;
}

static inline bool nv_skip_reg(unsigned r) { return r == 0x12 || r == 0x13 || r == 0x14 || r == 0x19 || r == 0x1a || r == 0x1e || r == 0x1f || r >= 0x2f; }
/* A picture that only a Kawari can make: black. Set by core 2 at the end of a
   picture, taken over by core 3 in the invisible lines (nv_track). */
static bool nv_black;
static inline u8 nv_reg_value(unsigned r, u8 v)
{
    if (nv_black) { if (r == 0x11) return v & 0x6f; if (r == 0x15 || r == 0x20) return 0; }
    return r == 0x11 ? v & 0x7f : v;
}
extern "C" void (*volatile drive_slot_fn)(void);
extern "C" uint64_t drive_slot_at;
static volatile int nv_gone;                   /* core 3 has left it */
static u64 nv_busy;                            /* time core 3 spent on writes and beam readings */
static u64 nv_aim; static bool nv_watch; static unsigned nv_lead = 64;   /* ticks a queued write is started before its time (/nvic?lead=) */
static u32 nv_when[8];                         /* its bus cycle began 0-1/4, 1/4-1/2 ... cycles after its time; [7] later */
/* Started this long before its time: with BA low four cycles more. */
static inline unsigned nv_lead_of(const NvEntry &e) { return nv_lead + (e.ba ? 80 : 0); }
static bool nv_queued;                         /* this write is from the queue: its time matters */
static u32 nv_moved, nv_moved_lines[16];       /* those that came a cycle late, and the last ones' raster lines */
/* Test (/nvic?late=1): queued writes and those a cycle or more late, for each
   register (0-3F), the colour RAM (40) and the RAM (41); the last late ones:
   address, cycle in the picture, quarter cycles late, repeats. */
static u32 nv_reg_n[0x42], nv_reg_late[0x42];
static struct { u16 a; u32 cyc; u8 q, rep, ba; } nv_late_log[32]; static u32 nv_lates;
static void nv_out(u16 a, u8 v)                /* core 3, holding the bus */
{
    const u64 busy0 = pmu();
    const unsigned rep = rad_nv_write(a, v, nv_queued ? nv_aim : 0, nv_queued && nv_watch);
    nv_busy += pmu() - busy0;
    nv_st.repeats += rep;
    unsigned q = 0;
    if (nv_queued) {
        const s64 d = s64(rad_nv_tick - nv_aim);
        q = d < 0 ? 0 : unsigned(u64(d) * 4 * c64_hz / pmu_hz);
        nv_when[q > 7 ? 7 : q]++;
        const unsigned w = (a & 0xffc0) == 0xd000 ? a & 0x3f : (a & 0xfc00) == 0xd800 ? 0x40 : 0x41;
        nv_reg_n[w]++;
        if (rep || q >= 4) nv_reg_late[w]++;
    }
    if (nv_queued && (rep || q >= 4)) {
        /* nv_zero_tick may still be ahead: a sixth of a second more keeps it positive. */
        const u64 cyc = (pmu() + pmu_hz / 6 - nv_zero_tick) * c64_hz / pmu_hz + 9 * c64_frame_cycles - u64(c64_hz) / 6 - nv_delay;
        nv_late_log[nv_lates++ & 31] = { a, u32(cyc % c64_frame_cycles), u8(q > 255 ? 255 : q), u8(rep), nv_watch };
        nv_moved_lines[nv_moved++ & 15] = u32(cyc % c64_frame_cycles / (c64_ntsc ? 65 : 63));
    }
    nv_st.written++;
}
static void nv_apply(u16 a, u8 v)              /* core 3, holding the bus */
{
    if ((a & 0xffc0) == 0xd000) {
        const unsigned r = a & 0x3f;
        if (nv_skip_reg(r)) return;
        v = nv_reg_value(r, v);
        if (nv_reg[r] != v) { nv_reg[r] = v; nv_out(a, v); }
    } else if ((a & 0xfc00) == 0xd800) {
        if (nv_col[a & 0x3ff] != v) { nv_col[a & 0x3ff] = v; nv_out(a, v); }
    } else if ((a & 0xff00) == 0xdd00) nv_out(a, v);     /* the bank, with internal drives only */
    else if ((a & 0xf000) != 0xd000 && nv_ram[a] != v) { nv_ram[a] = v; nv_out(a, v); }
}
/* A queued write is due within 8 us. */
static inline bool nv_soon(void)
{
    const u32 t = nv_tail;
    return t != __atomic_load_n(&nv_head, __ATOMIC_ACQUIRE) && nv_ring[t & (NV_RING - 1)].due < pmu() + pmu_hz / 125000;
}
/* Something is queued: known some 16 us before it is due. */
static inline bool nv_waiting(void) { return nv_tail != __atomic_load_n(&nv_head, __ATOMIC_ACQUIRE); }
/* Test: no repairs while the real RAM is compared (nv_ram_check). */
static volatile bool nv_no_repair;
/* Rewrite one byte or register that should be right already (see nv_step). */
static void nv_rewrite(bool regs)
{
    static unsigned at, reg;
    if (nv_soon() || nv_no_repair) return;
    const unsigned r = reg++ % 0x2f;
    bus_crit_enter();
    if (regs && !nv_skip_reg(r)) nv_out(u16(0xd000 + r), nv_reg[r]);
    bus_crit_leave();
    for (unsigned i = 0; i < 16 && !nv_soon(); i++) {
        const unsigned a = at++ % 0x4400, n = (c64_vic_bank() & 0xc000) + a;
        bus_crit_enter();
        if (a >= 0x4000) nv_out(u16(0xd800 + (a & 0x3ff)), nv_col[a & 0x3ff]);
        else if ((n & 0xf000) != 0xd000) nv_out(u16(n), nv_ram[n]);
        bus_crit_leave();
    }
}
/* One step of the comparison: 64 bytes. force: write them whatever nv_* says. */
static bool nv_scrub(unsigned pos, bool force)
{
    const u8 *now; u8 *have; unsigned base;
    if (pos < 256) {                                        /* the VIC-II's bank */
        base = (c64_vic_bank() & 0xc000) + pos * 64;
        if ((base & 0xf000) == 0xd000) return false;
        now = c64_ram() + base; have = nv_ram + base;
    } else if (pos < 272) { base = 0xd800 + (pos - 256) * 64; now = mem_color_ram_vicii + (pos - 256) * 64; have = nv_col + (pos - 256) * 64; }
    else {
        for (unsigned r = 0; r < 0x2f; r++) {
            if (nv_skip_reg(r)) continue;
            const u8 v = nv_reg_value(r, c64_vic_reg(r));
            if (!force && nv_reg[r] == v) continue;
            nv_reg[r] = v; nv_st.scrubbed++;
            bus_crit_enter(); nv_out(u16(0xd000 + r), v); bus_crit_leave();
        }
        return true;
    }
    if (!force && !memcmp(now, have, 64)) return false;
    for (unsigned i = 0; i < 64; i++) {
        const u8 v = now[i];
        if (!force && have[i] == v) continue;
        if (!force && nv_soon()) return true;          /* the rest next time */
        have[i] = v; nv_st.scrubbed++;
        bus_crit_enter(); nv_out(u16(base + i), v); bus_crit_leave();
    }
    return true;
}
/* Dark during serial transfers: a picture takes the bus for 40 cycles in every
   badline, which holds up about 1000 serial accesses per load, and even a
   directory then hangs. Moving the emulation 13 to 16 cycles so that both
   beams agree did not help: the time base follows every serial write. */
static void nv_dark(void)
{
    bus_crit_enter();
    nv_out(0xd011, 0x0b); nv_out(0xd015, 0x00); nv_out(0xd020, 0x00); nv_out(0xd01a, 0x00);
    bus_crit_leave();
}
/* Where is the real beam? Reads $D012 until it changes. */
static void nv_align(void)
{
    if (nv_err_new || !nv_zero_tick) return;
    const unsigned per_line = c64_ntsc ? 65 : 63, lines = c64_frame_cycles / per_line;
    u64 t = 0; unsigned line = 0; bool ok = false;
    bus_crit_enter();
    u8 was = rad_peek(0xd012);
    bool fine = !rad_read_late;
    for (unsigned i = 0; i < 80 && fine && !bus_wanted(); i++) {
        const u8 is = rad_peek(0xd012);
        /* The VIC-II held the bus: the reading is later than its time stamp. */
        if (rad_read_late || pmu() - rad_sync_tick > pmu_hz / 650000) break;
        if (is == was) continue;
        if (is != u8(was + 1)) break;                     /* line 0 or 256, or a wrong reading */
        t = rad_sync_tick;
        const u8 hi = rad_peek(0xd011);
        ok = !rad_read_late && rad_peek(0xd012) == is && !rad_read_late;
        line = is | (hi & 0x80) << 1;
        break;
    }
    bus_crit_leave();
    if (!ok || line >= lines) { nv_st.align_bad++; return; }
    const s64 frame = s64(u64(c64_frame_cycles) * pmu_hz / c64_hz);
    const s64 real_zero = s64(t) - s64(u64(line * per_line + 1) * pmu_hz / c64_hz);
    s64 e = (real_zero - s64(nv_zero_tick) - s64(nv_delay * pmu_hz / c64_hz)) % frame;
    if (e < 0) e += frame;
    if (e > frame / 2) e -= frame;
    nv_st.aligns++; nv_st.err_last = e;
    const s64 cyc = s64(pmu_hz / c64_hz);
    if (e > -2 * cyc && e < 2 * cyc) { nv_far = 0; nv_lost = 0; return; }      /* found: from now on nv_track */
    /* A large error counts when three in a row say so. */
    if (e > 4 * cyc || e < -4 * cyc) { if (++nv_far < 3) return; }
    nv_far = 0;
    nv_err = e > 4 * cyc || e < -4 * cyc ? e : e / 2;
    __atomic_store_n(&nv_err_new, 1, __ATOMIC_RELEASE);
}
/* Every picture, in the invisible lines (PAL 305, NTSC 14): one look at $D012
   just before the line should change and one just after. The crystals of the
   C64 and the Pi drift apart by some cycles a second. */
static u32 nv_odd[16], nv_odds;                /* test: readings that did not fit */
static u32 nv_cycles[8];                       /* cycle of the first reading, -4 to 3 */
static u32 nv_tracks[4];                       /* in step, late, early, lost */
static u64 nv_track_due(u64 now)
{
    const u64 zero = nv_zero_tick;
    if (!zero) return ~0ull;
    const u64 frame = u64(c64_frame_cycles) * pmu_hz / c64_hz;
    u64 t = zero + u64((c64_ntsc ? 14 * 65 : 305 * 63) + 1 + nv_delay) * pmu_hz / c64_hz;
    while (t < now + pmu_hz / 60000) t += frame;
    while (t > now + frame + pmu_hz / 60000) t -= frame;
    return t;
}
static void nv_track(u64 t)
{
    const s64 cyc = s64(pmu_hz / c64_hz);
    const u8 want = u8(c64_ntsc ? 14 : 305);
    bus_crit_enter();
    const u64 busy0 = pmu();
    while (pmu() + 2 * cyc < t) { }
    const u8 a = rad_peek(0xd012); bool ok = !rad_read_late; const s64 ta = s64(rad_sync_tick - t);
    const u8 b = rad_peek(0xd012); ok = ok && !rad_read_late; const s64 tb = s64(rad_sync_tick - t);
    nv_busy += pmu() - busy0;
    bus_crit_leave();
    if (!ok || ta < -3 * cyc || tb > 3 * cyc || nv_err_new) return;
    /* Phase: queued times shall lie in the middle between two bus cycles, so
       that each write always gets the same one. In 1/1000 ticks. */
    const s64 p = s64(pmu_hz * 1000 / c64_hz);
    const s64 phase = (ta * 1000 % p + p) % p - p / 2;
    nv_phase = int(phase * 100 / p);
    /* A slow loop: nv_drift = how far the crystals part per picture. The
       correction takes a picture or two to arrive, so small steps only. */
    static s64 rest;
    nv_drift += phase / 64;
    const s64 most = 40000;
    if (nv_drift > most) nv_drift = most;
    if (nv_drift < -most) nv_drift = -most;
    rest += nv_drift + phase / 8;
    s64 e = rest / 1000;
    rest -= e * 1000;
    const bool steady = nv_phase > -30 && nv_phase < 30;     /* else which cycle it is is not clear */
    /* Which cycles the two readings really fell in: with real I/O going on
       they can come one or two later than planned. The new line begins in 0. */
    const int ka = int((ta + 8 * cyc) / cyc) - 8, kb = int((tb + 8 * cyc) / cyc) - 8;
    nv_cycles[(ka + 4) & 7]++;
    const bool na = a == want, nb = b == want;
    if ((!na && a != u8(want - 1)) || (!nb && b != u8(want - 1)) || (na && !nb)) { nv_odd[nv_odds++ & 15] = u32(a) << 24 | u32(b) << 16 | u32(ka + 8) << 12 | u32(kb + 8) << 8 | u8(nv_phase); nv_tracks[3]++; nv_lost++; return; }
    if (na != (ka >= 0) || nb != (kb >= 0)) nv_odd[nv_odds++ & 15] = u32(a) << 24 | u32(b) << 16 | u32(ka + 8) << 12 | u32(kb + 8) << 8 | u8(nv_phase);
    if (na == (ka >= 0) && nb == (kb >= 0)) nv_tracks[0]++;
    else if (!nb && kb >= 0) { if (steady) e += cyc; nv_tracks[1]++; }
    else { if (steady) e -= cyc; nv_tracks[2]++; }
    nv_lost = 0;
    if (nv_black != nv_kawari) { nv_black = nv_kawari; nv_scrub(272, false); }
    nv_rewrite(true);    /* registers only here: an 8565 shows a grey dot when a colour is written; also in programs that never leave a gap */
    if (e) { nv_err = e; __atomic_store_n(&nv_err_new, 1, __ATOMIC_RELEASE); }
}
static unsigned nv_pos; static bool nv_force, nv_is_dark;
static u64 nv_next_pass, nv_next_align, nv_next_track;
/* Nothing to do right now. Without a drive core 3 may sleep a little. */
static inline void nv_idle(void)
{
    if (!drive_enabled && !*drive_unit[1]->enabled) asm volatile("wfe" ::: "memory");
}
/* Not needed before this time, but for the beam reading. */
static inline void nv_later(u64 t)
{
    const u64 b = nv_next_track > pmu_hz / 80000 && nv_lost < 10 ? nv_next_track - pmu_hz / 80000 : ~0ull;
    drive_slot_at = t < b ? t : b;
}
static bool nv_begin(void)
{
    asm volatile("msr cntkctl_el1, %0; isb" :: "r"(u64(nap_cntkctl)));
    /* The bus code times with the cycle counter, which every core has for itself. */
    asm volatile("msr pmccfiltr_el0, xzr; msr pmcntenset_el0, %0; msr pmcr_el0, %1; isb" :: "r"(1ull << 31), "r"(0x41ull));
    { const u64 c = arm_cycles(); CTimer::SimpleusDelay(5); if (arm_cycles() == c) return false; }
    nv_pos = 0; nv_force = true; nv_is_dark = false;
    nv_next_pass = nv_next_align = nv_next_track = 0;
    nv_lost = 99;                              /* first the long search */
    nv_all_lost = nv_regs_lost = 0;
    /* First everything outside the VIC-II's bank too: programs switch banks. */
    nv_dark();
    for (unsigned a = 0x200; a < 0x10000 && !nv_quit; a++) {
        if ((a & 0xf000) == 0xd000) continue;
        const u8 v = c64_ram()[a];
        nv_ram[a] = v;
        bus_crit_enter(); nv_out(u16(a), v); bus_crit_leave();
    }
    return true;
}
/* Core 3, between two cycles of the emulated drives (drive_slot_fn) and while
   they wait: one thing that is due, or nothing. The drives run in the C64's
   time, so holding them up for some microseconds changes nothing for them. */
static void nv_step(void)
{
    drive_slot_at = 0;                         /* again at once, unless it says otherwise below */
    if (__builtin_expect(nv_quit || !nv_running, 0)) {
        if (!nv_quit && nv_begin()) { nv_running = 1; return; }
        if (nv_running) nv_dark();
        drive_slot_fn = nullptr;
        nv_running = 0; nv_gone = 1;
        return;
    }
    if (iec_active) {
        if (!nv_is_dark) { nv_is_dark = true; nv_dark(); nv_st.blanked++; }
        __atomic_store_n(&nv_tail, __atomic_load_n(&nv_head, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
        nv_err_new = 0;
        nv_idle();
        return;
    }
    if (nv_is_dark || nv_regs_lost) { nv_is_dark = false; nv_regs_lost = 0; nv_pos = 0; nv_scrub(272, true); nv_next_align = 0; nv_lost = 99; }
    const u32 tail = nv_tail;
    const u64 now = pmu();
    if (nv_lost < 10) {
        if (now + pmu_hz / 80000 >= nv_next_track) {   /* 12 us before */
            if (nv_next_track && now < nv_next_track) {
                /* The picture's start as core 2 has it now. */
                u64 t = nv_zero_tick + u64((c64_ntsc ? 14 * 65 : 305 * 63) + 1 + nv_delay) * pmu_hz / c64_hz;
                const u64 frame = u64(c64_frame_cycles) * pmu_hz / c64_hz;
                while (t + frame / 2 < nv_next_track) t += frame;
                while (t > nv_next_track + frame / 2) t -= frame;
                if (t > now) nv_track(t);
            }
            nv_next_track = nv_track_due(pmu());
            return;
        }
        nv_next_align = ~0ull;
    } else if (nv_next_align == ~0ull) nv_next_align = 0;
    if (tail != __atomic_load_n(&nv_head, __ATOMIC_ACQUIRE)) {
        const NvEntry e = nv_ring[tail & (NV_RING - 1)];
        if (now + nv_lead_of(e) < e.due) {
            const u64 left = e.due - now;
            if ((left > pmu_hz / 1000 || nv_st.aligns == 0) && now > nv_next_align) { nv_next_align = now + pmu_hz / 10; nv_align(); }
            else if (left > pmu_hz / 60000) nv_idle();
            nv_later(e.due - nv_lead_of(e));
            return;
        }
        const u64 l = now > e.due ? now - e.due : 0;
        if (l > pmu_hz / 200000) nv_st.late++;         /* more than 5 us */
        if (l > nv_st.late_max) nv_st.late_max = l;
        /* All that is due, without giving the bus back in between. */
        bus_crit_enter();
        u32 t = tail, n = 0;
        do {
            const NvEntry x = nv_ring[t & (NV_RING - 1)];
            if (x.due > pmu() + nv_lead_of(x)) break;
            nv_watch = x.ba;
            nv_aim = x.due;
            nv_queued = true;
            nv_apply(x.a, x.v);
            nv_queued = false;
            t++;
        } while (++n < 32 && !bus_wanted() && t != __atomic_load_n(&nv_head, __ATOMIC_ACQUIRE));
        bus_crit_leave();
        __atomic_store_n(&nv_tail, t, __ATOMIC_RELEASE);
        return;
    }
    if (now > nv_next_align) { nv_next_align = now + pmu_hz / 10; nv_align(); return; }
    if (nv_pos < 273 && now > nv_next_pass && !nv_no_repair) {
        nv_scrub(nv_pos++, nv_force);
        if (nv_pos == 273) {
            nv_pos = 0; nv_force = false; nv_next_pass = now + pmu_hz / 50;
            /* A write that went astray is not noticed: write all of it
               again, a little every time. */
            nv_rewrite(false);
        }
    }
    if (!nv_force) nv_idle();
    /* New entries come at least some microseconds before they are due. */
    nv_later(pmu() + pmu_hz / 400000);
}
/* The real C64's RAM in the VIC-II's bank and its colour RAM against the
   emulated ones. Core 0, emulation paused, for tests. "lost": K-Core wrote it,
   the RAM has something else; "behind": the write was never passed on. */
static void nv_ram_check(CString &out)
{
    nv_no_repair = true;
    const u32 waiting = nv_head - nv_tail;
    CTimer::SimpleMsDelay(3);                  /* the rest of the queue */
    const unsigned bank = c64_vic_bank() & 0xc000;
    unsigned bad[2] = { 0, 0 }, odd = 0, col = 0, hidden = 0, shown = 0;
    u8 block[256]; memset(block, 0, sizeof block);
    const u8 *ram = c64_ram();
    CString bytes;                             /* address:should be/is */
    for (unsigned i = 0; i < 0x4400; i++) {
        const bool c = i >= 0x4000;
        const unsigned a = c ? 0xd800 + (i & 0x3ff) : bank + i;
        if (!c && ((a & 0xf000) == 0xd000 || a < 0x200)) { hidden++; continue; }
        const u8 want = c ? mem_color_ram_vicii[i & 0x3ff] : ram[a], mask = c ? 0x0f : 0xff;
        u8 v = 0; bool ok = false;
        for (unsigned n = 0; n < 6 && !ok; n++) {
            bus_crit_enter();
            v = rad_peek(u16(a));
            const bool late = rad_read_late;
            bus_crit_leave();
            if (late || ((v ^ want) & mask && n < 3)) continue;
            ok = true;
        }
        if (!ok) { odd++; continue; }
        if (!((v ^ want) & mask)) continue;
        if (c) col++;
        else { if (bad[0] + bad[1] < 12) { CString e; e.Format("%04X:%02X/%02X ", a, want, v); bytes.Append(e); } bad[nv_ram[a] != want]++; if (block[i >> 6] < 255) block[i >> 6]++; }
    }
    out.Format("{\"serial\":%u,\"bank\":\"%04X\",\"d018\":\"%02X\",\"d011\":\"%02X\",\"waiting\":%u,\"lost\":%u,\"behind\":%u,\"colour\":%u,\"unread\":%u,\"not_checked\":%u,\"blocks\":\"",
               unsigned(iec_active), bank, c64_vic_reg(0x18), c64_vic_reg(0x11), waiting, bad[0], bad[1], col, odd, hidden);
    for (unsigned b = 0; b < 256 && shown < 40; b++) if (block[b]) { CString e; e.Format("%04X:%u ", bank + b * 64, block[b]); out.Append(e); shown++; }
    out.Append("\",\"bytes\":\""); out.Append(bytes); out.Append("\"}\n");
    nv_no_repair = false;
}
/* The registers of the real chip against what was written; wrong ones are put
   right. Core 0, for tests. */
static unsigned nv_check(char *which, unsigned size)
{
    unsigned bad = 0; which[0] = 0;
    for (unsigned r = 0; r < 0x2f; r++) {
        if (nv_skip_reg(r) || r == 0x11 || r == 0x20) continue;
        const u8 mask = r >= 0x20 ? 0x0f : r == 0x16 ? 0x1f : r == 0x18 ? 0xfe : 0xff;
        bus_crit_enter();
        u8 v = rad_peek(u16(0xd000 + r));
        for (unsigned i = 0; i < 4 && (rad_read_late || (v ^ nv_reg[r]) & mask); i++) v = rad_peek(u16(0xd000 + r));
        const bool wrong = !rad_read_late && (v ^ nv_reg[r]) & mask;
        if (wrong) rad_poke(u16(0xd000 + r), nv_reg[r]);
        bus_crit_leave();
        if (wrong) { bad++; const unsigned n = strlen(which); if (n + 4 < size) { which[n] = "0123456789ABCDEF"[r >> 4]; which[n + 1] = "0123456789ABCDEF"[r & 15]; which[n + 2] = ' '; which[n + 3] = 0; } }
    }
    return bad;
}
/* Core 0, the emulation parked. False: not possible now. */
static bool nv_set(bool on)
{
    if (on == (rk_nv_on != 0)) return true;
    if (on) {
        if (core3_state != 1 || iec_active) return false;
        nv_head = nv_tail = 0; nv_quit = 0; nv_gone = 0; nv_err_new = 0; nv_zero_tick = 0; nv_st = NvStats();
        memset(nv_reg_sent, 0, sizeof nv_reg_sent);
        rk_nv_push = nv_push_fn;
        rk_nv_on = 1;
        asm volatile("dsb sy" ::: "memory");
        drive_slot_at = 0;
        drive_slot_fn = nv_step;
        asm volatile("dsb sy; sev" ::: "memory");
        for (unsigned i = 0; i < 5000 && !nv_running && !nv_gone; i++) CTimer::SimpleusDelay(100);
        if (nv_running) return true;
    }
    nv_quit = 1;
    asm volatile("dsb sy; sev" ::: "memory");
    for (unsigned i = 0; i < 5000 && !nv_gone; i++) CTimer::SimpleusDelay(100);
    CTimer::SimpleMsDelay(1);
    rk_nv_on = 0;
    if (drive_enabled) {                       /* may have been in the queue */
        const u8 pra = c64_real_pra(), ddra = c64_real_ddra();
        bus_crit_enter(); rad_poke(0xdd02, ddra); rad_poke(0xdd00, pra); bus_crit_leave();
    }
    return !on;
}
/* Core 0, now and then: the switch in the menu (F2, Video). Waits for the end
   of a serial transfer. An NTSC picture made on a PAL C64, or the other way
   round, cannot be shown by its VIC-II. */
static bool nv_want;
static bool emu_pause(unsigned ms); static void emu_resume(void);
static void nv_tick(void)
{
    const bool want = nv_want && c64_ntsc == (c64_hz > 1000000);
    if (want == (rk_nv_on != 0) || iec_active) return;
    static u64 next;
    if (pmu() < next) return;
    next = pmu() + pmu_hz;                     /* a try a second */
    if (!emu_pause(200)) return;
    nv_set(want);
    emu_resume();
}
