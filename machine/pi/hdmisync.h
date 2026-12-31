/* SPDX-License-Identifier: GPL-2.0-or-later
 * Locks the HDMI picture rate to the C64's. The firmware sets 1080p50 to
 * 50.00 Hz, a PAL C64 makes 50.12 pictures a second (NTSC: 60.00 and 59.83): core 1 draws straight
 * into the picture being shown, so a break moved through it every 8 seconds.
 * The pixel clock's PLL (PLLH) is moved by about 0.25%, once. The emulation is
 * paced by the same crystal, so the two then stay together. When the
 * emulation lost time (a serial transfer, the menu) it is moved back by up to
 * 20 us per picture. Moving the HDMI clock for that made a TV cut the sound
 * out after every load (Codeboys & Endians), so it stays as it is.
 * Core 0 only, never during serial transfers.
 * Registers: Linux drivers clk-bcm2835.c and vc4_regs.h. */
#pragma once

static volatile u64 hs_frame_tick;       /* core 2: when the last C64 picture ended */
static volatile s64 hs_shift;            /* ticks the emulation still has to move, > 0: later */

/* Core 2, after each picture outside serial transfers: how far to move now. */
static inline s64 hs_take_shift()
{
    s64 d = hs_shift;
    if (!d) return 0;
    const s64 most = s64(pmu_hz) / 50000;
    if (d > most) d = most;
    if (d < -most) d = -most;
    hs_shift = hs_shift - d;
    return d;
}

class HdmiSync {
public:
    bool want = false;                   /* switched on */
    s32 aim_us = 3000;                   /* HDMI picture starts this long after the C64's line 0 */
    const char *why = "off";
    u32 h_total = 0, v_total = 0, chan = 9, changes = 0, samples = 0, moves = 0, orig_div = 0, base_div = 0, div = 0, goal = 0;
    s32 err_us = 0, err_min = 0, err_max = 0;    /* against aim_us; min and max while locked */
    u32 locked = 0;                      /* samples in a row that needed no correction */

    void step()
    {
        const u64 now = pmu();
        if (now < next) return;
        next = now + pmu_hz / 100;
        if (!orig_div && !find()) { next = now + pmu_hz * 2; return; }   /* also when off: see fifty */
        if (now >= next_sample) { next_sample = now + pmu_hz / 2; sample(); }
        if (div == goal) return;
        /* 50 ppm at most every 10 ms, so that the display can follow */
        const u32 most = orig_div / 20000;
        div = goal > div ? (goal - div > most ? div + most : goal) : (div - goal > most ? div - most : goal);
        set_div();
    }
    static u32 rd(uintptr a) { asm volatile("dmb sy"); const u32 v = read32(a); asm volatile("dmb sy"); return v; }
    static void wr(uintptr a, u32 v) { asm volatile("dmb sy"); write32(a, v); asm volatile("dmb sy"); }
    static constexpr uintptr CM = ARM_CM_BASE, HVS = ARM_IO_BASE + 0x400000, PV = ARM_IO_BASE + 0x807000;
    static u32 dispstat(unsigned i) { return rd(HVS + 0x48 + i * 16); }
    static u32 pv(unsigned r) { return rd(PV + r); }
    static u32 ctrl() { return rd(CM + 0x1160); }
    static u32 frac() { return rd(CM + 0x1260) & 0xfffff; }
    static u32 pixdiv() { return rd(CM + 0x1560) & 0xff; }
    static bool prediv() { return rd(CM + 0x1074) >> 11 & 1; }
    static u32 cts() { return rd(ARM_HDMI_BASE + 0xac); }
    /* pixel clock for a divider, Hz */
    static u64 rate(u32 d)
    {
        const u32 p = ctrl() >> 12 & 7, x = pixdiv();
        return (u64(19200000) << prediv()) * d / (p ? p : 1) / (x ? x : 1) / 10 >> 20;
    }

    /* The C64's picture rate has changed: look again. */
    void again(s32 aim) { aim_us = aim; hs_shift = 0; locked = 0; orig_div = 0; }
    u32 want_cts() const { return u32((rate(div) + 500) / 1000); }

private:
    u64 next = 0, next_sample = 0;
    u32 wild = 0;

    /* PLL divider for hz / per pictures a second */
    u64 divider(u32 hz, u32 per, u32 p) const
    {
        const u64 x = u64(h_total) * v_total * 10 * p << 20, ref = u64(19200000) << prediv();
        return (x / ref * hz + x % ref * hz / ref) / per;
    }
    bool find()
    {
        if (tv.composite) { why = "composite output"; return false; }
        const u32 ha = pv(0x0c), hb = pv(0x10), va = pv(0x14), vb = pv(0x18);
        h_total = (ha >> 16) + (ha & 0xffff) + (hb >> 16) + (hb & 0xffff);
        v_total = (va >> 16) + (va & 0xffff) + (vb >> 16) + (vb & 0xffff);
        chan = 9;
        for (unsigned i = 0; i < 3; i++) if (dispstat(i) >> 30 >= 2) { chan = i; break; }
        const u32 c = ctrl(), d = (c & 0x3ff) << 20 | frac(), p = c >> 12 & 7, x = pixdiv();
        if (!h_total || !v_total || chan > 2 || !d || !p || p > 2 || x != 1) { why = "unknown HDMI setup"; return false; }
        const u64 b = divider(c64_hz, c64_frame_cycles, p);
        const u64 off = b > d ? b - d : d - b;
        if (off > d / 200) { why = c64_ntsc ? "not a 60 Hz mode" : "not a 50 Hz mode"; return false; }
        if (b >> 20 != d >> 20) { why = "divider out of reach"; return false; }
        /* The firmware's own rate: 50, 60 or 59.94 Hz. After a network start
           the clock may still have the lock's. */
        u32 fifty = u32(divider(c64_ntsc ? 60 : 50, 1, p));
        if (c64_ntsc) { const u32 tv = u32(divider(60000, 1001, p)); if ((d > tv ? d - tv : tv - d) < d / 10000) fifty = tv; }
        orig_div = d > fifty ? (d - fifty < d / 10000 ? d : fifty) : (fifty - d < d / 10000 ? d : fifty);
        div = goal = d; base_div = u32(b);
        next_sample = 0;
        why = "on";
        return true;
    }

    void set_div()
    {
        wr(CM + 0x1260, ARM_CM_PASSWD | (div & 0xfffff));
        /* The display makes its sound clock from the pixel clock and this
           value (N = 6144: pixel clock in kHz). */
        const u32 v = want_cts();
        wr(ARM_HDMI_BASE + 0xac, v); wr(ARM_HDMI_BASE + 0xb0, v);
        changes++;
    }

    void sample()
    {
        /* The picture on the native VIC-II ties the emulation to the real beam. */
        if (!want || rk_nv_on) { hs_shift = 0; goal = orig_div; locked = 0; why = div == orig_div ? "off" : "going back"; return; }
        u64 daif; asm volatile("mrs %0, daif; msr daifset, #3" : "=r"(daif));
        const u32 st = dispstat(chan);
        const u64 t = pmu();
        asm volatile("msr daif, %0" :: "r"(daif));
        const u32 line = st & 0xfff;
        if (st >> 30 != 2 || line < 2 || line > v_total) { next_sample = t + pmu_hz / 300; return; }   /* between pictures */
        const u64 c64 = hs_frame_tick, frame = pmu_hz * c64_frame_cycles / c64_hz;
        if (!c64 || (t > c64 ? t - c64 : c64 - t) > pmu_hz / 5) { hs_shift = 0; goal = base_div; locked = 0; why = "C64 paused"; return; }
        samples++;
        const u64 start = t - line * frame / v_total;
        s64 e = s64(start) - s64(c64) - s64(aim_us) * s64(pmu_hz) / 1000000;
        e %= s64(frame);
        if (e > s64(frame) / 2) e -= s64(frame);
        if (e < -s64(frame) / 2) e += s64(frame);
        err_us = s32(e * 1000000 / s64(pmu_hz));
        const s32 size = err_us < 0 ? -err_us : err_us;
        /* Once it fits, leave it alone until three readings in a row are
           more than 0.8 ms off (one alone can be a late picture). */
        if (locked && size > 800 && ++wild < 3) return;
        if (size <= 800) wild = 0;
        const bool fits = size <= (locked ? 800 : 50);
        if (!fits) { locked = 0; err_min = err_max = err_us; moves++; }
        else { if (!locked++) err_min = err_max = err_us; if (err_us < err_min) err_min = err_us; if (err_us > err_max) err_max = err_us; }
        /* HDMI later than wanted (> 0): the C64 has to be later too */
        hs_shift = fits ? 0 : e;
        why = fits ? "locked" : "moving";
        goal = base_div;
        /* starting the sound sets the original value again */
        if (cts() != want_cts()) set_div();
    }
};
static HdmiSync hdmi_sync;
