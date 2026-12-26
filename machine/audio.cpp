/* SPDX-License-Identifier: GPL-2.0-or-later
 * Audio renderer: an emulated copy of SID 1 (reSID) and the Ultimate
 * Audio sampler voices, mixed to 16-bit stereo for HDMI, with the
 * mechanical sounds of the emulated 1541 (as VICE's drive-sound.c).
 *
 * The emulation (core 2) puts every SID and sampler register write into
 * a queue with its C64 cycle (audio_q.h). audio_render() runs about 30 ms
 * behind the emulation's clock: for each output sample it moves reSID and
 * the voices to that sample's cycle, applying the queued writes on the way,
 * and reads their outputs (reSID "fast" sampling, averaged over up to OVER points).
 * The C64 and the audio output have separate crystals, so the step per
 * sample is trimmed slowly to keep the delay near 30 ms. */
#include "c64.h"
#include "audio.h"
#include "audio_q.h"
#include "sampler.h"
#include "modplay.h"
#include "xsid.h"
#include "resid/sid.h"
#include "drive/drive.h"
#include "drive/drive-samples.h"

extern "C" uint64_t c64_clock(void);
extern "C" uint8_t *c64_reu_ram(void);

namespace {

/* The real C64's clock, and times in its cycles. */
#define C64_HZ uint64_t(c64_hz)
#define LAG int64_t(C64_HZ * 30 / 1000)          /* target delay behind the emulation */
#define LAG_MIN int64_t(C64_HZ * 14 / 1000)      /* shorter: writes may miss their block (8 ms) */
#define RESYNC int64_t(C64_HZ * 150 / 1000)      /* further off than this: jump */

reSID::SID *sid[XSID_COUNT];     /* xsid.h: group * 4 + part */
uint64_t sid_clk[XSID_COUNT];    /* C64 cycle each one has reached */
unsigned sounding;               /* bit n: SID n was written to since the reset; others cost no time */
struct Group { volatile int want, vol, pan; } group[3] = { { 1, 24, 5 }, { 1, 24, 5 }, { 1, 24, 5 } };
int chip[XSID_COUNT] = { -1, -1, -1, -1, -1, -1, -1, -1 };    /* model each one is set to */
/* * 4096: off, -42, -36, -30, -27, -24, then -18 ... +6 dB in steps of 1 */
const int gains[31] = { 0, 33, 65, 130, 183, 258, 516, 579, 649, 728, 817, 917, 1029, 1154, 1295, 1453, 1631, 1830, 2053, 2303, 2584, 2900, 3254, 3651, 4096, 4596, 5157, 5786, 6492, 7284, 8173 };
smp_voice voice[SMP_VOICES];
/* SID values averaged for each output sample: single ones let sounds above
   24 kHz through as noise. 2 takes 3 to 7 dB off it, more costs too much.
   With more than three SIDs there is only time for one. */
#ifndef OVER
#define OVER 2
#endif
unsigned rate = 48000;
bool sid1_on = true, smp_on_mix = true;
volatile int want_reset;

uint64_t a_clk;                 /* C64 cycle of the last output sample */
uint64_t a_frac;                /* fraction of a cycle, in 1/2^32 */
uint64_t step;                  /* cycles per sample << 32 */
uint64_t step_nominal;
uint64_t last_now;
unsigned stalled;               /* samples rendered without the C64 moving */
bool synced;
audio_stats st;

/* Move one SID on. Each has its own clock, so that a write to one does not
   cut the others' time into small pieces. */
inline void sid_to(unsigned n, uint64_t to)
{
    if (!(sounding & xsid_mapped & 1u << n)) { sid_clk[n] = to; return; }
    if (to > sid_clk[n]) { reSID::cycle_count d = reSID::cycle_count(to - sid_clk[n]); sid[n]->clock(d); }
    sid_clk[n] = to;
}
inline void sids_at(uint64_t clk) { for (unsigned n = 0; n < XSID_COUNT; n++) sid_clk[n] = clk; }

void apply(const aq_ev &e)
{
    switch (e.kind) {
    case AQ_SID:
        if (e.sid < XSID_COUNT && sid[e.sid]) {
            sid_to(e.sid, a_clk);
            sid[e.sid]->write(e.reg & 0x1f, e.val);
            sounding |= 1u << e.sid;
        }
        break;
    case AQ_SAMPLER: {
        const unsigned v = smp_voice_of(e.reg), r = e.reg & 0x1f;
        if (r == 0x1f) break;
        const uint64_t t = smp_tick(e.clk);
        smp_advance(&voice[v], t, c64_reu_ram());
        smp_write(&voice[v], r, e.val, t, c64_reu_ram());
        break;
    }
    case AQ_RESET:
        for (unsigned i = 0; i < SMP_VOICES; i++) smp_init(&voice[i]);
        for (unsigned i = 0; i < XSID_COUNT; i++) if (sid[i]) sid[i]->reset();
        sounding = 1;
        break;
    }
}

/* Move reSID to cycle `to`, applying queued writes up to it. */
void run_to(uint64_t to)
{
    for (;;) {
        const uint32_t t = aq_tail;
        uint64_t until = to;
        bool have = t != __atomic_load_n(&aq_head, __ATOMIC_ACQUIRE);
        const aq_ev *e = have ? &aq_buf[t & (AQ_SIZE - 1)] : nullptr;
        if (have && e->clk < to) until = e->clk; else have = false;
        if (until > a_clk) a_clk = until;
        if (!have) { for (unsigned n = 0; n < XSID_COUNT; n++) sid_to(n, a_clk); return; }
        if (e->clk + 64 < a_clk) st.late_writes++;
        apply(*e);
        __atomic_store_n(&aq_tail, t + 1, __ATOMIC_RELEASE);
    }
}

/* Apply every queued write at once (after a jump or a stall). */
void drain(uint64_t upto)
{
    for (;;) {
        const uint32_t t = aq_tail;
        if (t == __atomic_load_n(&aq_head, __ATOMIC_ACQUIRE)) return;
        const aq_ev &e = aq_buf[t & (AQ_SIZE - 1)];
        if (e.clk > upto) return;
        apply(e);
        __atomic_store_n(&aq_tail, t + 1, __ATOMIC_RELEASE);
    }
}

/* ---- 1541 sounds: spin-up, then a hum loop, then spin-down for the
   motor; one of two clicks per head step (by track), or a knock when the
   head is pushed against the track 1 stop. */
struct Clip {
    const signed char *s;
    unsigned len;
    uint64_t pos;                /* 44.1 kHz samples << 32 */
    void play(const signed char *p, unsigned n) { s = p; len = n; pos = 0; }
    void stop() { s = nullptr; }
};
#define PLAY(clip, table) (clip).play(table, sizeof table)
struct DriveSound {
    Clip motor, head;
    bool on;                     /* the motor turns, as heard */
    int step_vol;
    bool busy() const { return motor.s || head.s || on; }
} drv_snd[DRIVES];
volatile int drive_vol;          /* 0-3 */
uint64_t clip_step;              /* 44.1 kHz samples per output sample << 32 */

void drive_apply(DriveSound &d, const dq_ev &e)
{
    if (e.kind == DQ_MOTOR) {
        if ((e.val != 0) == d.on) return;
        d.on = e.val != 0;
        if (d.on) PLAY(d.motor, ds_spinup); else PLAY(d.motor, ds_spindown);
        return;
    }
    d.step_vol = 100 - e.val;
    if (e.val <= 2 && e.dir < 0) {
        d.step_vol = 39;         /* VICE's 98 clips on its own */
        if (!d.head.s) PLAY(d.head, ds_bump);
    }
    else if (e.val < 18) PLAY(d.head, ds_stepping);
    else PLAY(d.head, ds_stepping2);
}

/* Take the drives' events up to cycle `upto`. */
void drive_events(uint64_t upto)
{
    for (int u = 0; u < DRIVES; u++) {
        const drive_ops &d = *drive_unit[u];
        for (;;) {
            const uint32_t t = *d.sound_tail;
            if (t == __atomic_load_n(d.sound_head, __ATOMIC_ACQUIRE)) break;
            const dq_ev &e = static_cast<const dq_ev *>(d.sound_q)[t & (DQ_SIZE - 1)];
            if (e.clk > upto) break;
            drive_apply(drv_snd[u], e);
            __atomic_store_n(d.sound_tail, t + 1, __ATOMIC_RELEASE);
        }
    }
}

/* After a jump or a pause: no old clicks, motor as it is now. */
void drive_resync(uint64_t upto)
{
    drive_events(upto);
    for (int u = 0; u < DRIVES; u++) {
        DriveSound &d = drv_snd[u];
        drive_status ds;
        drive_unit[u]->get_status(&ds);
        d.on = *drive_unit[u]->enabled && ds.motor;
        d.head.stop();
        if (d.on) PLAY(d.motor, ds_hum); else d.motor.stop();
    }
}

/* Next value of a clip, * 256, interpolated from 44.1 kHz. */
int clip_next(Clip &c, bool loop)
{
    if (!c.s) return 0;
    const unsigned i = unsigned(c.pos >> 32);
    const int f = int((c.pos >> 24) & 0xff);
    const int a = c.s[i], b = i + 1 < c.len ? c.s[i + 1] : loop ? c.s[0] : 0;
    c.pos += clip_step;
    if ((c.pos >> 32) >= c.len) {
        if (loop) c.pos -= uint64_t(c.len) << 32; else c.stop();
    }
    return a * (256 - f) + b * f;
}

int drive_sample()
{
    int v = 0;
    for (DriveSound &d : drv_snd) {
        if (!d.busy()) continue;
        const int m = clip_next(d.motor, d.on && d.motor.s == ds_hum);
        if (d.on && !d.motor.s) PLAY(d.motor, ds_hum);      /* spun up */
        const int h = clip_next(d.head, false);
        /* VICE: sample * (10 or 100 - half track) * volume / 256, volume 1000. */
        v += (m * 10 + h * d.step_vol) / 16;
    }
    return v * (250 << drive_vol) / 4096;
}

inline int16_t clamp16(int v) { return int16_t(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }

} // namespace

extern "C" void audio_init(unsigned sample_rate)
{
    rate = sample_rate;
    step_nominal = step = (C64_HZ << 32) / rate;
    clip_step = (uint64_t(44100) << 32) / rate;
    for (unsigned n = 0; n < XSID_COUNT; n++) {
        if (!sid[n]) sid[n] = new reSID::SID;
        sid[n]->enable_filter(true);
        sid[n]->enable_external_filter(true);
    }
    sounding = 1;
    for (unsigned i = 0; i < SMP_VOICES; i++) smp_init(&voice[i]);
    synced = false;
    aq_tail = aq_head;
    __atomic_store_n(&aq_enabled, 1, __ATOMIC_RELEASE);
}

extern "C" void audio_set(int sid1_enabled, int model_8580, int sampler_enabled)
{
    sid1_on = sid1_enabled != 0;
    group[0].want = model_8580 ? 1 : 0;
    smp_on_mix = sampler_enabled != 0;
}

extern "C" void audio_set_group(unsigned g, int model_8580, int volume, int pan)
{
    if (g > 2) return;
    group[g].want = model_8580 ? 1 : 0;
    group[g].vol = volume < 0 ? 0 : volume > 30 ? 30 : volume;
    group[g].pan = pan < 0 ? 0 : pan > 10 ? 10 : pan;
}

extern "C" void audio_set_drive(int volume) { drive_vol = volume < 0 ? 0 : volume > 3 ? 3 : volume; }

extern "C" void audio_get_stats(audio_stats *s) { *s = st; }

extern "C" unsigned audio_render(int16_t *lr, unsigned frames)
{
    int gl[3], gr[3];
    for (unsigned n = 0; n < XSID_COUNT; n++) {
        const int want = group[xsid_group(n)].want;
        if (chip[n] == want || !sid[n]) continue;
        sid[n]->set_chip_model(want ? reSID::MOS8580 : reSID::MOS6581);
        chip[n] = want;
    }
    for (unsigned g = 0; g < 3; g++) {
        Group &gp = group[g];
        const int gain = g == 0 && !sid1_on ? 0 : gains[gp.vol] * 3 / 4, pan = gp.pan;
        gl[g] = gain * (pan > 5 ? 10 - pan : 5) / 5;
        gr[g] = gain * (pan < 5 ? pan : 5) / 5;
    }
    const uint64_t now = c64_clock();
    if (now == last_now) stalled += frames; else stalled = 0;
    last_now = now;

    /* The emulation is paused (menu, loading a file): silence, then start
       again from where it is. */
    if (stalled > rate / 20 || now < uint64_t(LAG)) {
        for (unsigned i = 0; i < frames * 2; i++) lr[i] = 0;
        if (synced) { synced = false; st.stalls++; }
        return frames;
    }
    int64_t err = int64_t(now - LAG) - int64_t(a_clk);
    if (!synced || err > RESYNC || err < -RESYNC) {
        if (synced) st.resyncs++;
        a_clk = now - LAG; a_frac = 0; step = step_nominal;
        sids_at(a_clk);
        drain(a_clk);
        drive_resync(a_clk);
        synced = true;
        err = 0;
    }
    /* The emulation drops time (during serial transfers it must stay in step
       with the real drive), and every drop shortens the delay. Without
       enough of it writes arrive after their time and the sound crackles.
       Letting the SID run on for the missing time leaves no gap or click. */
    if (err < LAG_MIN - LAG) {
        a_clk = now - LAG; a_frac = 0; step = step_nominal;
        sids_at(a_clk);
        st.refills++;
        err = 0;
    }
    /* Trim: at most 0.5% faster or slower, so it can't be heard. */
    {
        const int64_t max = int64_t(step_nominal / 200);
        int64_t adj = err * int64_t(step_nominal / C64_HZ) / 8;    /* 1/8 of the error per second */
        if (adj > max) adj = max;
        if (adj < -max) adj = -max;
        step = uint64_t(int64_t(step_nominal) + adj);
    }
    st.lag_us = unsigned(err > -LAG ? (err + LAG) * 1000000 / int64_t(C64_HZ) : 0);

    for (int u = 0; u < DRIVES; u++) if (!*drive_unit[u]->enabled && drv_snd[u].on) {   /* switched off while turning */
        drv_snd[u].on = false; PLAY(drv_snd[u].motor, ds_spindown);
    }

    const uint8_t *mem = c64_reu_ram();
    const unsigned over = __builtin_popcount(sounding & xsid_mapped) > 3 ? 1 : OVER;
    for (unsigned i = 0; i < frames; i++) {
        a_frac += step;
        const uint64_t to = a_clk + (a_frac >> 32);
        a_frac &= 0xffffffffu;
        int sum[3] = { 0, 0, 0 };
        const uint64_t from = a_clk;
        for (unsigned k = 1; k <= over; k++) {
            run_to(from + (to - from) * k / over);
            const unsigned heard = sounding & xsid_mapped;
            for (unsigned n = 0; n < XSID_COUNT; n++) if (heard & 1u << n) sum[xsid_group(n)] += sid[n]->output();
        }
        drive_events(to);
        int l = 0, r = 0;
        if (drv_snd[0].busy() || drv_snd[1].busy()) { const int d = drive_sample(); if (drive_vol) l = r = d; }
        for (unsigned g = 0; g < 3; g++) { const int v = sum[g] / int(over); l += v * gl[g] / 4096; r += v * gr[g] / 4096; }
        if (smp_on_mix) {
            const uint64_t t = smp_tick(to);
            for (unsigned v = 0; v < SMP_VOICES; v++) {
                smp_voice &vo = voice[v];
                if (vo.state == SMP_PLAYING) smp_advance(&vo, t, mem);
                if (!vo.out) continue;
                /* As the Ultimate's mixer: sample * volume / 32, panned by
                   a factor 0-7 per side, 8 voices into 18 bits. */
                const int s = vo.out * vo.vol;
                const int pl = (vo.pan & 8) ? (~vo.pan & 7) : 7, pr = (vo.pan & 8) ? 7 : (vo.pan & 7);
                l += s * pl / 1024; r += s * pr / 1024;
            }
        }
        lr[2 * i] = clamp16(l);
        lr[2 * i + 1] = clamp16(r);
    }
    mod_mix(lr, frames);
    st.frames += frames;
    return frames;
}
