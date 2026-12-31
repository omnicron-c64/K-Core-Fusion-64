/* SPDX-License-Identifier: GPL-3.0-or-later
 * RAD Kawari machine kernel for Raspberry Pi 3 + RAD + PAL C64.
 *
 * The Pi runs the 6510, 64K RAM, ROMs and the Kawari VIC-II (HDMI out).
 * The real C64 supplies SID, CIA1 (keyboard, joysticks, timers) and CIA2
 * (IEC, user port): the native 6510 is held off the bus with DMA for as
 * long as this kernel runs, and every SID/CIA access is one real bus
 * cycle through the RAD, issued when real time reaches the emulated cycle.
 *
 * Cores: core 0 runs Circle (network, USB, SD card, HDMI output); core 2
 * runs the emulation and every real-chip access with interrupts off, so
 * nothing ever stops it mid-transfer; core 1 draws the VIC-II pixels.
 *
 * LAN (optional): GET /status, GET /screen, POST /type, and the RAM boot
 * protocol (POST /boot, /boot-commit, /boot-cancel) used by tools/. */
/* First in this file, so next to rad_io.o: see RK_BUS_CODE in rad_io.h. */
asm(".section .text.rkbus,\"ax\",@progbits\n.previous");
extern int rk_read_at_phi2_end;
extern unsigned rk_real_ba_waits;
extern void initCycleCounter();   /* rad/lowlevel_arm64.cpp: PMU cycle counter, per core */
#define RK_DIAG_VERSION "3.38"
#include <circle/koptions.h>
#include <circle/devicenameservice.h>
#include <circle/screen.h>
#include <circle/exceptionhandler.h>
#include <circle/interrupt.h>
#include <circle/timer.h>
#include <circle/time.h>
#include <circle/logger.h>
#include <circle/usb/usbhcidevice.h>
#include <circle/usb/usbkeyboard.h>
#include <circle/input/mouse.h>
#include "../usbinput.h"
#include <circle/usb/usbmassdevice.h>
#include <circle/sched/scheduler.h>
#include <circle/net/netsubsystem.h>
#include <circle/net/in.h>
#include <circle/net/socket.h>
#include <circle/net/httpdaemon.h>
#include <circle/startup.h>
#include <circle/chainboot.h>
#include <circle/synchronize.h>
#include <circle/string.h>
#include <circle/nulldevice.h>
#include <SDCard/emmc.h>
#include <fatfs/ff.h>
#include <circle/memio.h>
#include <circle/bcm2835.h>
#include <circle/bcmpropertytags.h>
#include <string.h>
#include "rk_net_boot.hpp"
#if !defined RK_SHARE || defined RK_SHARE_TESTKEY
#include "net_key.h"
#else
/* A kernel to share holds no network key: each machine makes its own at the
   first start and keeps it on its SD card (load_net_key). */
#include <circle/bcmrandom.h>
#define RK_OWN_KEY 1
static char net_key[33];
#define RK_DIAG_TOKEN ((const char *)net_key)
#endif
#include "rad_io.h"
#include <circle/memorymap.h>
#include <circle/memory.h>
#include <circle/hdmisoundbasedevice.h>
#include <circle/pwmsoundbasedevice.h>
#include <circle/machineinfo.h>
#include "../audio.h"
#include "../xsid.h"
#include "../sidfile.h"
#include "../songlen.h"
#include "../modplay.h"
#include "../tape.h"
#include "../audio_q.h"
#include "../uci.h"
#include "../modem.h"
#include "../printer.h"
#include "volumes.h"
#include "filetree.h"
#include "ftphost.h"
#include "ftpdhost.h"
#include "stream.h"
#include "usbwatch.h"
#include "usbpoll.h"
#include "ucinet.h"
#include "umsdwait.h"
#include "bootlog.h"
static unsigned (*rk_volumes)(void);        /* drives present, for /uci */
/* /usbtest: background reads of one drive (-1 = off), and a request to look for sticks */
static volatile int usbtest_vol = -1;
/* POST /usbtest regs=1: do interrupts leave this task's vector registers
   alone? v0-v7 and v16-v31 keep a pattern for 0.2 s, checked all the time. */
static struct { unsigned checks, wrong; } regtest;
static void reg_test()
{
    static const u64 pat[2] = { 0x0123456789abcdefull, 0xfedcba9876543210ull };
    regtest = { 0, 0 };
    for (const unsigned t0 = CTimer::GetClockTicks(); CTimer::GetClockTicks() - t0 < 200000; ) {
        u64 bad;
        asm volatile(
            "ldr q0, [%1]\n"
            ".irp r,1,2,3,4,5,6,7,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n mov v\\r\\().16b, v0.16b\n .endr\n"
            "mov x9, #2000\n1: subs x9, x9, #1\n b.ne 1b\n"
            "ldr x10, [%1]\n ldr x11, [%1, #8]\n mov %0, #0\n"
            ".irp r,0,1,2,3,4,5,6,7,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"
            " umov x9, v\\r\\().d[0]\n eor x9, x9, x10\n orr %0, %0, x9\n umov x9, v\\r\\().d[1]\n eor x9, x9, x11\n orr %0, %0, x9\n .endr\n"
            : "=&r"(bad) : "r"(pat) : "x9", "x10", "x11", "cc", "memory",
              "v0","v1","v2","v3","v4","v5","v6","v7","v16","v17","v18","v19","v20","v21","v22","v23","v24","v25","v26","v27","v28","v29","v30","v31");
        regtest.checks++; if (bad) regtest.wrong++;
    }
}
/* POST /usbtest tree=copy|keep|delete&from=...&to=...: filetree.cpp's jobs
   without the menu, only into test folders ("Temp:/t...", "USB0:/t..."). */
static struct { char what, from[256], to[256]; bool running; const char *why; u64 done; unsigned ms; tree_total t; } treetest;
class TreeTask : public CTask {
public:
    TreeTask() { SetName("tree"); }
    static bool step(void *, u64 done) { treetest.done = done; CScheduler::Get()->Yield(); return treetest.running; }
    /* what 'v': every file of from/<folder>/ against to/<folder>/, one level. */
    static void verify()
    {
        static u8 a[32768] __attribute__((aligned(64))), b[32768] __attribute__((aligned(64)));
        static DIR top, sub;
        static FILINFO d, i;
        static FIL f, g;
        CString p, q, w;
        unsigned bad = 0, missing = 0;
        if (f_opendir(&top, treetest.from) != FR_OK) { treetest.why = "no folder"; return; }
        while (treetest.running && f_readdir(&top, &d) == FR_OK && d.fname[0]) {
            if (!(d.fattrib & AM_DIR)) continue;
            p.Format("%s/%s", treetest.from, d.fname);
            if (f_opendir(&sub, p) != FR_OK) continue;
            treetest.t.folders++;
            while (treetest.running && f_readdir(&sub, &i) == FR_OK && i.fname[0]) {
                if (i.fattrib & AM_DIR) continue;
                p.Format("%s/%s/%s", treetest.from, d.fname, i.fname);
                q.Format("%s/%s/%s", treetest.to, d.fname, i.fname);
                if (f_open(&g, q, FA_READ) != FR_OK) { missing++; continue; }
                if (f_open(&f, p, FA_READ) == FR_OK) {
                    UINT n = 0, m = 0;
                    u64 o = 0;
                    if (f_size(&f) != f_size(&g)) bad++;
                    else do {
                        n = m = 0;
                        if (f_read(&f, a, sizeof a, &n) != FR_OK || f_read(&g, b, sizeof b, &m) != FR_OK || n != m || memcmp(a, b, n)) {
                            unsigned x = 0; while (x < n && a[x] == b[x]) x++;
                            if (bad++ < 5) { w.Format("differs: %s at %u\n", static_cast<const char *>(q), unsigned(o + x)); if (strlen(ff_notes) + w.GetLength() < sizeof ff_notes) strcat(ff_notes, w); }
                            break;
                        }
                        o += n; treetest.done += n;
                        CScheduler::Get()->Yield();
                    } while (n == sizeof a);
                    treetest.t.files++; treetest.t.bytes += o;
                    f_close(&f);
                }
                f_close(&g);
            }
        }
        w.Format("compared: %u wrong, %u missing\n", bad, missing); strcat(ff_notes, w);
    }
    void Run() override
    {
        const unsigned t0 = CTimer::Get()->GetClockTicks() / 1000;
        treetest.t = { 0, 0, 0, 0 };
        if (treetest.what == 'v') verify();
        else if (treetest.what == 'd') treetest.why = tree_delete(treetest.to, step, nullptr);
        else {
            treetest.why = tree_count(treetest.from, treetest.to, &treetest.t, step, nullptr);
            if (!treetest.why) treetest.why = tree_copy(treetest.from, treetest.to, treetest.what == 'k' ? TREE_KEEP : TREE_ASK, step, nullptr);
        }
        treetest.ms = CTimer::Get()->GetClockTicks() / 1000 - t0;
        treetest.running = false;
    }
};
/* Log messages go here once the C64 runs: the last ones, for GET /usbtest
   and for panic_show(). Written to from interrupts too. */
struct LogTail : CDevice {
    char ring[8192]; unsigned total = 0;
    CDevice *also = nullptr;                             /* the console, until the C64 runs */
    int Read(void *, size_t) override { return 0; }
    int Write(const void *p, size_t n) override {
        for (size_t i = 0; i < n; i++) { const char c = ((const char *)p)[i]; ring[total % sizeof ring] = c == '\n' || (c >= 32 && c < 127) ? c : ' '; total = total + 1; }
        if (also) also->Write(p, n);
        return int(n);
    }
    unsigned last(char *out, unsigned max) const {      /* the newest text, ends with 0 */
        unsigned n = total < sizeof ring ? total : unsigned(sizeof ring);
        if (n > max - 1) n = max - 1;
        for (unsigned i = 0; i < n; i++) out[i] = ring[(total - n + i) % sizeof ring];
        out[n] = 0;
        return n;
    }
};
static LogTail logtail;

/* The start-up text on composite: a CRT hides the edges of the picture, so it
   gets a margin on all sides, wraps at words and scrolls inside the margin. */
struct TvText : CDevice {
    CScreenDevice *s = nullptr;                          /* null: not in use */
    unsigned left = 0, width = 0, col = 0;
    void begin(CScreenDevice &scr)
    {
        s = &scr; left = scr.GetColumns() / 12 + 1; width = scr.GetColumns() - 2 * left; col = 0;
        CString c; c.Format("\x1b[2;%ur\x1b[2;1H", scr.GetRows() - 1);
        s->Write((const char *)c, c.GetLength());
    }
    void end()                                           /* the whole screen again */
    {
        if (!s) return;
        CString c; c.Format("\x1b[1;%ur", s->GetRows());
        s->Write((const char *)c, c.GetLength());
    }
    int Read(void *, size_t) override { return 0; }
    int Write(const void *p, size_t n) override
    {
        const char *c = (const char *)p;
        for (size_t i = 0; i < n; i++) {
            if (c[i] == '\n') { s->Write("\n", 1); col = 0; continue; }
            if (c[i] < 32 || c[i] > 126) continue;       /* colours of the logger: no */
            if (c[i] != ' ' && (!i || c[i - 1] <= ' ')) {
                size_t e = i; while (e < n && c[e] > ' ') e++;
                if (col && col + (e - i) > width) { s->Write("\n", 1); col = 0; }
            }
            if (col == width) { s->Write("\n", 1); col = 0; }
            if (!col) for (unsigned k = 0; k < left; k++) s->Write(" ", 1);
            s->Write(c + i, 1); col++;
        }
        return int(n);
    }
};
static TvText tvtext;
static volatile bool usb_find_req, panic_req;
static volatile unsigned usb_replug, usb_replug_port, usb_replug_done, usb_replug_missing;   /* test, see /usbtest */
static struct { u32 reads, errors, overlaps, max_us; } usbtest;
static vol_format usb_format[4];
static int usb_mount[4] = { -1, -1, -1, -1 };   /* FatFs result, -1 = no stick */
#include "../cia/rk-cia.h"
#include "../cart.h"
#include "ucemenu.h"
#include "restapi.h"
#include "../drive/drive.h"
#include "../romcheck.h"
#include "../romcopy.h"
#ifdef RK_MC
#include "rk-draw-mc.h"
#endif
extern "C" {
#include "c64.h"
}
#ifdef RK_SHARE
#include "noroms.h"
#else
#include "roms.h"
#endif
extern "C" {
void vicii_kawari_set_color_mode(int yuv);   /* also loads that mode's colours */
int kawari_is_composite(void);
int vicii_color_update_palette(struct video_canvas_s *canvas);
void vicii_kawari_restore_defaults(void);
extern uint8_t mem_color_ram_vicii[1024];
}

#ifdef ARM_ALLOW_MULTI_CORE
#error "RAM boot requires the single-core Circle configuration"
#endif

/* Keep the loader's target marker in the image (checked by RAM boot). */
__attribute__((used)) static const char boot_target[] = RK_BOOT_TARGET;

#include "tvout.h"

/* ---------------- real-time pacing ---------------- */
static u64 pmu_hz = 19200000ull;
static u32 arm_real_mhz;         /* measured: PMU cycles against the generic timer */
static u64 rad_rescales;
static bool arm_set_ok; static u32 arm_set_reply;   /* firmware answer to the fixed ARM clock */
static u64 t0_ticks, t0_clk;

static u64 lag_resyncs, max_lag_us;
/* Pacing clock: the ARM generic timer (19.2 MHz). Unlike the PMU cycle
   counter it keeps counting while the core sleeps in wfe and does not
   change when the firmware lowers the ARM clock. (The name is historical.) */
static inline u64 pmu(void) { u64 c; asm volatile("isb; mrs %0, cntvct_el0" : "=r"(c) :: "memory"); return c; }
/* The time of day for the C64 (core 0 writes, core 2 reads). */
static s64 tod_midnight; static bool tod_known, tod_ti;

/* HDMI sound: 48 kHz stereo from the audio renderer (audio.cpp: SID 1
   copy and Ultimate Audio). GetChunk runs in core 0's DMA interrupt. */
static unsigned set_memtype(uintptr base, size_t size, bool wc);
static u64 snd_chunks, snd_ticks, snd_ticks_max;
static u64 snd_last, snd_gap_max; static u32 snd_late, snd_iec;   /* blocks more than 16 ms apart (HDMI repeated old sound), blocks made during serial transfers */
static u64 iec_parked;                                            /* ticks core 0 spent waiting for serial transfers */
static bool snd_in_iec();
/* The same for HDMI and for the 3.5 mm jack (two pulse-width outputs): */
class SoundOut {
public:
    virtual ~SoundOut() {}
    virtual boolean IsActive() const = 0;
    virtual boolean Start() = 0;
    virtual void Cancel() = 0;
    virtual void serial_poll() = 0;
    virtual void serial_end() = 0;
    virtual u64 period_ns() const = 0;
    virtual void flip() = 0;
    virtual unsigned dma() const = 0;
    bool uncached = false, follow = true;            /* /audio?follow=0|1 */
    u32 flips = 0;                                   /* times the next block was the one being played */
    s64 off_min = 0, off_max = 0;                    /* ticks: first interrupt after a transfer against the expected time */
};
template <class Base, bool PWM> class RadSoundT : public Base, public SoundOut {
    using Base::m_pDMABuffer; using Base::m_pControlBlock; using Base::m_nNextBuffer; using Base::m_nDMAChannel;
public:
    boolean IsActive() const override { return Base::IsActive(); }
    boolean Start() override { return Base::Start(); }
    void Cancel() override { Base::Cancel(); }
    unsigned dma() const override { return m_nDMAChannel; }
    static constexpr unsigned CHUNK = 384 * 2;     /* words: 384 stereo frames, 8 ms */
    /* The two DMA blocks are moved to a page of their own that is not cached
       (as the frame buffer). Flushing them from the cache holds up the other
       cores for a moment, which spoiled $DD00 reads (2.38: 10 per 800000). */
    explicit RadSoundT(CInterruptSystem *irq) : Base(irq, 48000, CHUNK)
    {
        static u8 page[0x10000] __attribute__((aligned(0x10000)));
        CleanAndInvalidateDataCacheRange(uintptr(page), sizeof page);
        uncached = set_memtype(uintptr(page), sizeof page, true) == 1;
        if (!uncached) return;
        for (int i = 0; i < 2; i++) {
            m_pDMABuffer[i] = reinterpret_cast<u32 *>(page + i * 0x8000);
            memset(m_pDMABuffer[i], 0, CHUNK * sizeof(u32));
            m_pControlBlock[i]->nSourceAddress = BUS_ADDRESS(uintptr(m_pDMABuffer[i]));
            CleanAndInvalidateDataCacheRange(uintptr(m_pControlBlock[i]), sizeof(TDMAControlBlock));
        }
    }
protected:
    unsigned GetChunk(u32 *buf, unsigned n) override {
        const u64 t0 = pmu();
        if (snd_last) { const u64 g = t0 - snd_last; if (g > snd_gap_max) snd_gap_max = g; if (g > pmu_hz * 16 / 1000) snd_late++; }
        snd_last = t0;
        if (!soft) { note_interrupt(t0); buf = free_block(buf); }
        else snd_iec++;
        make(buf, n);
        const u64 dt = pmu() - t0;
        snd_chunks++; snd_ticks += dt; if (dt > snd_ticks_max) snd_ticks_max = dt;
        return n;
    }
public:
    /* Serial transfers: no interrupts, no peripheral access and no cache
       flushes: together they spoiled the C64's bus (2.35 to 2.38: garbled
       demo loads). The DMA alternates between its two blocks
       by itself, so they only have to be refilled in time. When a block ends
       is known from the interrupts before: it is the same crystal. */
    void serial_poll() override
    {
        while (pmu() >= next_end() + pmu_hz * 3 / 2000) refill();
    }
    /* Afterwards: forget the interrupt that is still waiting, away from the
       end of a block, so that none is lost or counted twice. */
    void serial_end() override
    {
        for (;;) {
            const u64 now = pmu(), e = next_end();
            if (now >= e + pmu_hz / 10000) { refill(); continue; }
            if (now + pmu_hz / 3000 < e) break;
        }
        write32(ARM_DMA_INT_STATUS, 1u << m_nDMAChannel);
        write32(ARM_DMACHAN_CS(m_nDMAChannel), read32(ARM_DMACHAN_CS(m_nDMAChannel)));
        asm volatile("dsb sy" ::: "memory");
        after_serial = true;
    }
    u64 period_ns() const override { return period * 1000 / 65536 * 1000000 / pmu_hz; }
private:
    bool soft = false, after_serial = false;
public:
    void flip() override { m_nNextBuffer ^= 1; }     /* test: as after a lost interrupt */
private:
    u64 blocks = 0, first = 0;                       /* ends of blocks since the first one, all times << 16 */
    u64 end = 0;                                     /* when the last block ended */
    u64 period = (pmu_hz * CHUNK / 2 / 48000) << 16;
    u64 next_end() const { return (end + period) >> 16; }
    void refill()
    {
        soft = true;
        if (uncached) { GetChunk(m_pDMABuffer[m_nNextBuffer], CHUNK); m_nNextBuffer ^= 1; }
        else Base::GetNextChunk();
        soft = false;
        end += period; blocks++;
    }
    /* The base class fills its two blocks in turn. After a lost interrupt it
       would fill the one being played for good (a click at every block): ask
       the DMA which one that is. */
    u32 *free_block(u32 *buf)
    {
        if (!uncached || !follow) return buf;
        const u32 src = read32(ARM_DMACHAN_SOURCE_AD(m_nDMAChannel));
        for (unsigned i = 0; i < 2; i++) {
            const u32 off = src - u32(BUS_ADDRESS(uintptr(m_pDMABuffer[i])));
            if (off > CHUNK * sizeof(u32)) continue;
            const unsigned playing = off == CHUNK * sizeof(u32) ? i ^ 1 : i;    /* just finished: the other one is next */
            if (m_nNextBuffer == playing) { m_nNextBuffer = playing ^ 1; flips++; }
            return m_pDMABuffer[m_nNextBuffer];
        }
        return buf;
    }
    /* An interrupt comes at the end of a block or a little later: follow the
       earliest ones. */
    void note_interrupt(u64 now)
    {
        now <<= 16;
        const u64 expect = end + period;
        if (after_serial && end) { const s64 d = (s64(now) - s64(expect)) / 65536; if (d < off_min) off_min = d; if (d > off_max) off_max = d; }
        after_serial = false;
        if (!end || now + (period >> 2) < expect || now > expect + period) { first = end = now; blocks = 0; return; }   /* (re)started */
        end = now < expect ? now : expect + (now - expect) / 64;
        if (++blocks >= 1000) period = (end - first) / blocks;
    }
    void make(u32 *buf, unsigned n)
    {
        static s16 pcm[CHUNK];
        const unsigned frames = n / 2;
        audio_render(pcm, frames);
        stream_sound(pcm, frames);
        if constexpr (PWM) {
            const unsigned l = CMachineInfo::Get()->ArePWMChannelsSwapped(), range = Base::GetRangeMax();
            for (unsigned i = 0; i < frames; i++) {
                buf[2 * i + l] = u32(pcm[2 * i] + 32768) * range >> 16;
                buf[2 * i + (l ^ 1)] = u32(pcm[2 * i + 1] + 32768) * range >> 16;
            }
        } else for (unsigned i = 0; i < frames; i++) {
            buf[2 * i] = Base::ConvertIEC958Sample(u32(s32(pcm[2 * i]) << 8), frame);
            buf[2 * i + 1] = Base::ConvertIEC958Sample(u32(s32(pcm[2 * i + 1]) << 8), frame);
            if (++frame == IEC958_FRAMES_PER_BLOCK) frame = 0;
        }
    }
    unsigned frame = 0;
};
class RadSound {
public:
    static SoundOut *make(CInterruptSystem *irq)
    {
        if (tv.composite) return new RadSoundT<CPWMSoundBaseDevice, true>(irq);
        return new RadSoundT<CHDMISoundBaseDevice, false>(irq);
    }
};
static inline u64 arm_cycles(void) { u64 c; asm volatile("isb; mrs %0, PMCCNTR_EL0" : "=r"(c) :: "memory"); return c; }
static inline unsigned core_id(void) { u64 m; asm volatile("mrs %0, mpidr_el1" : "=r"(m)); return unsigned(m & 3); }
/* Real bus accesses must not be interrupted. Core 2 (the emulation) never
   takes interrupts; on core 0 (menu, diagnostics) mask them around the
   access. Circle's EnterCritical keeps one global nesting level, so core 2
   must never call it. */
/* With the picture on the native VIC-II core 3 uses the bus too (nativevic.h):
   then a lock, and core 3 gives way when it is wanted. */
static volatile u32 bl_owner, bl_want;
static u32 bl_depth;
static inline bool bus_wanted(void) { return bl_want != 0; }
static void __attribute__((noinline, cold)) bl_take(void)
{
    const u32 me = core_id() + 1;
    if (bl_owner == me) { bl_depth++; return; }
    if (me != 4) __atomic_add_fetch(&bl_want, 1, __ATOMIC_SEQ_CST);
    for (;;) {
        u32 none = 0;
        if ((me != 4 || !bl_want) && __atomic_compare_exchange_n(&bl_owner, &none, me, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break;
    }
    if (me != 4) __atomic_sub_fetch(&bl_want, 1, __ATOMIC_SEQ_CST);
    bl_depth = 1;
}
static void __attribute__((noinline, cold)) bl_drop(void)
{
    if (bl_owner != core_id() + 1 || --bl_depth) return;
    __atomic_store_n(&bl_owner, 0, __ATOMIC_RELEASE);
}
static inline void bus_crit_enter(void) { if (core_id() == 0) EnterCritical(FIQ_LEVEL); if (__builtin_expect(rk_nv_on, 0)) bl_take(); }
static inline void bus_crit_leave(void) { if (__builtin_expect(rk_nv_on, 0)) bl_drop(); if (core_id() == 0) LeaveCritical(); }

/* Real ARM clock over one stretch of busy work (no wfe inside, which would
   stop the cycle counter). If the firmware capped or restored the clock,
   rescale the RAD bus timings, which are counted in ARM cycles. */
static void track_arm_clock(u64 t0, u64 c0)
{
    const u64 dt = pmu() - t0, dc = arm_cycles() - c0;
    if (dt < pmu_hz / 500) return;            /* need at least 2 ms */
    const u32 mhz = u32(dc * (pmu_hz / 1000) / dt / 1000);
    arm_real_mhz = mhz;
    const u32 cur = rad_get_arm_mhz();
    if (mhz + 15 < cur || mhz > cur + 15) { rad_set_arm_mhz(mhz); rad_rescales++; }
}
static inline u64 clk_to_ticks(u64 clk) { return (clk - t0_clk) * pmu_hz / c64_hz; }
#include "hdmisync.h"
static volatile int video_req;       /* 1 PAL, 2 NTSC: core 2 changes between two pictures */

/* Wait until real time reaches emulated cycle clk. If emulation has fallen
   more than two frames behind, give up on catching up (resync). */
/* Background work (HDMI output in small pieces) runs while waiting for
   real time, so it never delays an access to the real chips. */
static bool (*bg_hook)(void);   /* returns true while output work remains */
static u64 nap_min_ticks;        /* nap (wfe) only if at least this much wait remains */
static bool nap_ok;              /* wfe proved to wake within 20 us at start-up */
static u32 nap_worst_us, nap_cntkctl;
static u64 wait_ticks, bg_ticks;
static u64 bg_min_ticks = 5600;      /* 4 us: one background step must fit */

static bool iec_active;
static bool snd_in_iec() { return *(volatile bool *)&iec_active; }
/* HDMI output (core 0) writes the frame buffer, which is uncached: those
   writes share the memory bus with core 2's GPIO accesses and make them
   late. Core 0 writes only while core 2 waits with time to spare. */
static volatile int emu_wait_window;   /* core 2: waiting, 15+ us to spare */
static volatile int bg_busy;           /* core 0: writing the frame buffer */
static u64 bgwin_spins;                /* core 2 waited for core 0 to finish a write */
/* Serial-bus mode: core 0 draws only in waits of at least this many us
   (0: not at all). /cia?iecdraw=N. 40 passed the Bitfire readtest on a
   1571 with the write-combined frame buffer and a full redraw every frame
   (1.85); 1.81 stalled loads with 64 and the Device mapping. */
static unsigned iec_draw_us = 40;
extern "C" {
extern volatile int rk_fb_direct;   /* rk-draw-mc.c: core 1 writes lines to HDMI */
extern unsigned char *rk_fb_base;
extern unsigned rk_fb_pitch;
extern "C" { extern int rk_fb_skip; extern unsigned rk_fb_single; }
static unsigned long long rk_pal_upload_fails;   /* failed GPU palette uploads (retried) */
extern unsigned long long rk_pal_changes;   /* rk-draw-mc.c: palettes sent to core 1 */
extern u32 rk_pal_rgb[256];                 /* GPU palette entries (0xRRGGBB) */
extern volatile u32 rk_pal_dirty[8];        /* entries core 0 must upload */
extern volatile u32 rk_pal_sent[8];         /* entries it has uploaded */
extern u8 rk_row_map[][16];                 /* per line: colour -> entry */
extern unsigned long long rk_pal_allocs;
extern volatile int rk_pal_exact;           /* colours change inside a line, not per line */
extern unsigned long long rk_fb_yields;     /* core 1 paused mid-line for a bus access */
extern "C" volatile int rk_mc_loose;        /* serial transfer: no collision lockstep */
extern "C" unsigned long long rk_mc_loose_lines;
extern unsigned long long rk_fb_skipped;    /* lines unchanged since the last frame */
extern volatile int rk_fb_invalidate;       /* core 0 drew over the picture: rewrite all */
extern unsigned long long rk_fb_lines;
}
static unsigned fb_stress;             /* /cia?fbstress=1: rewrite the whole picture every frame (test) */
static u64 iec_rows;                   /* picture rows written in serial-bus mode */
/* Frame buffer memory type (/cia?fbwc=0|1). Circle maps GPU memory as
   Device-nGnRE: every 64-bit store is its own bus transaction. Normal
   non-cacheable lets the core merge stores into bursts, without using the
   L2 cache that core 2 shares. MAIR index 3 = 0x44 (Normal, inner/outer
   non-cacheable). Only core 0 touches the frame buffer. */
static uintptr fb_base; static size_t fb_size;
static unsigned fb_wc_pages, fb_wc_on;
static unsigned set_memtype(uintptr base, size_t size, bool wc)
{
    u64 mair; asm volatile("mrs %0, mair_el1" : "=r"(mair));
    mair = (mair & ~(0xffull << 24)) | (0x44ull << 24);
    asm volatile("msr mair_el1, %0; isb" :: "r"(mair));
    u64 ttbr; asm volatile("mrs %0, ttbr0_el1" : "=r"(ttbr));
    u64 *l2 = (u64 *)(uintptr)(ttbr & 0x0000fffffffff000ull);
    u64 daif; asm volatile("mrs %0, daif; msr daifset, #3" : "=r"(daif) :: "memory");
    unsigned n = 0;
    for (uintptr va = base & ~uintptr(0xffff); va < base + size; va += 0x10000) {
        const u64 d2 = l2[va >> 29];
        if ((d2 & 3) != 3) continue;                     /* not a table */
        u64 *l3 = (u64 *)(uintptr)(d2 & 0x0000ffffffff0000ull);
        u64 *e = &l3[(va >> 16) & 8191];
        u64 d = *e;
        if ((d & 3) != 3) continue;
        d = (d & ~(7ull << 2)) | (u64(wc ? 3 : 1) << 2);
        /* break-before-make: the memory type changes */
        asm volatile("dsb sy" ::: "memory");
        *e = 0;
        asm volatile("dsb ishst; tlbi vaae1is, %0; dsb ish" :: "r"(u64(va) >> 12) : "memory");
        *e = d;
        n++;
    }
    asm volatile("dsb ish; isb" ::: "memory");
    asm volatile("msr daif, %0" :: "r"(daif) : "memory");
    return n;
}
static void fb_set_memtype(bool wc) { fb_wc_pages = set_memtype(fb_base, fb_size, wc); fb_wc_on = wc; }
static bool iec_trace_on = false;      /* /cia?trace=0|1: serial-bus trace (diagnostics); costs time: JiffyDOS samples came late 90 instead of 5 times per 39 KB */
static inline void bg_window_close(void)
{
    if (!emu_wait_window) return;
    emu_wait_window = 0;
    asm volatile("dmb sy" ::: "memory");
    if (bg_busy) { bgwin_spins++; while (bg_busy) { } }
}
static bool prof_armed, prof_iec_only;   /* debug profile (/cia?prof=) */
static u64 iec_resyncs;
static bool iec_locked;   /* t0 is on the bus-cycle grid of a serial-bus write */
/* early: return this many cycles before clk's time (the caller waits out
   the rest itself); lateness is still judged against clk's own time. */
static void iec_note(char kind, u64 t_start, u64 t_end);   /* debug trace, below */
static bool frame_slack = true;      /* /cia?slack=0|1 */
static u32 frame_slacks;
RK_BUS_CODE static void pace_to(u64 clk, u64 early = 0, bool access = true)
{
    const u64 target = t0_ticks + clk_to_ticks(clk);
    const u64 wake = target - early * pmu_hz / c64_hz;
    u64 now = pmu();
    if (now < target) {
        const u64 w0 = now;
        /* HDMI window: opens with 40 us to spare (iec_draw_us in
           serial-bus mode), closes at 15 us. */
        const u64 win_open = !iec_active ? pmu_hz / 25000
                           : iec_draw_us ? pmu_hz / 1000000 * iec_draw_us : ~0ull;
        const u64 win_close = pmu_hz / 66000;
        while ((now = pmu()) < wake) {
            if (wake - now > win_open) {
                if (!emu_wait_window) {
                    emu_wait_window = 1;
                    asm volatile("dsb ish; sev" ::: "memory");   /* wake core 0 */
                }
            }
            else if (wake - now < win_close) bg_window_close();
            /* A background step can overrun by ~15 us. In serial-bus mode
               that delays the next $DD00 read and a drive bit (75 us with
               CLK released) can be missed, so only step when far ahead. */
            if (bg_hook && !iec_active && wake - now > bg_min_ticks) {
                const u64 g0 = now;
                const bool more = bg_hook();
                const u64 g1 = pmu();
                if (g1 - g0 >= 2 * (pmu_hz / 1000000)) iec_note('G', g0, g1);   /* only steps that did work */
                if (more) continue;
            }
            /* Nothing to do: sleep until the next timer event (every 6.7 us)
               to keep the SoC cool. Never close to the target. */
            if (nap_ok && !iec_active && wake - now > nap_min_ticks) asm volatile("wfe" ::: "memory");
        }
        bg_window_close();
        wait_ticks += now - w0;
        return;
    }
    const u64 lag = now - target;
    const u64 lag_us = lag / (pmu_hz / 1000000);
    if (lag_us > max_lag_us) max_lag_us = lag_us;
    if (lag > pmu_hz / 25) { t0_ticks = now; t0_clk = clk; lag_resyncs++; iec_locked = false; }
    else if (iec_active && !access && frame_slack && lag < pmu_hz / 25000) {
        /* End of a frame, up to 40 us behind: no access is due, and the
           emulation catches up before the next one. Moving the clock here
           shifted the rest of a byte being received (JiffyDOS). */
        if (lag > pmu_hz / 500000) frame_slacks++;
    }
    else if (iec_active && lag > pmu_hz / 500000) {
        /* Serial-bus mode: the CIA timers are emulated, so catching up at
           full speed would make them run faster than the real drives (the
           KERNAL's EOI timeout would fire early). Drop the lag instead. */
        if (iec_locked) {
            /* Timed from a bus write: keep the cycle grid, skip whole cycles. */
            t0_clk -= lag * c64_hz / pmu_hz + 1;
            iec_note('Z', target, now);
        } else { t0_ticks = now; t0_clk = clk; }
        iec_resyncs++;
    }
}
/* Serial-bus accesses: pace to a little before the target, pause core 1's
   drawing, then wait out the rest with nothing else in the way. */
static inline bool iec_timed(u16 addr) { return iec_active && (addr & 0xff0d) == 0xdd00; }
static u64 iec_missed[4];   /* debug: arrived past the target cycle by 0.5-1.5, 1.5-2.5, 2.5-10.5, more cycles */
static u64 iec_final_n;
static inline void iec_final_wait(u64 clk)
{
    const u64 target = t0_ticks + clk_to_ticks(clk);
    const u64 now = pmu();
    iec_final_n++;
    if (iec_locked && now > target) {
        const u64 cyc_x2 = (now - target) * 2 * c64_hz / pmu_hz;   /* half cycles late */
        if (cyc_x2 >= 1) iec_missed[cyc_x2 < 3 ? 0 : cyc_x2 < 5 ? 1 : cyc_x2 < 21 ? 2 : 3]++;
    }
    while (pmu() < target) { }
}

/* Serial bus activity: the program changed ATN/CLK/DATA out on CIA2. */
static u64 iec_change_clk;
static u64 iec_enter_clk;   /* when serial-bus mode last started */
static u8 iec_last_out = 0xff;

#ifdef RK_MC
#define MC_TAG " 2c"
#else
#define MC_TAG ""
#endif
#ifndef RK_MC
/* One-core build: the drawing-ring statistics of rk-draw-mc.c stay zero. */
static unsigned long long rk_mc_wait_cycles, rk_mc_wait_max, rk_mc_waits;
extern "C" { unsigned long long rk_mprof[4]; unsigned long long rk_c1prof[6]; volatile int rk_c1stage_on; unsigned long long rk_c1stage[6]; }   /* rk-draw-mc.c's drawing profiles */
extern "C" { volatile int rk_fb_direct; unsigned char *rk_fb_base; unsigned rk_fb_pitch; int rk_fb_skip; unsigned rk_fb_single; unsigned long long rk_fb_lines; unsigned long long rk_pal_changes, rk_fb_skipped; volatile int rk_fb_invalidate;
             u32 rk_pal_rgb[256]; volatile u32 rk_pal_dirty[8]; u8 rk_row_map[C64_FB_HEIGHT][16]; unsigned long long rk_pal_allocs, rk_fb_yields; volatile int rk_mc_loose; unsigned long long rk_mc_loose_lines; }
#endif
/* ---- cores 1 and 2, started by hand (see core1.S) ----
   Core 2 runs the emulation in every build; core 1 draws the VIC-II pixels
   (MC=1 builds only, rk-draw-mc.c). */
extern "C" {
/* sp, vbar, mair, tcr, ttbr0, sctlr. One cache line: Circle's
   CleanAndInvalidateDataCacheRange cleans a single line for lengths up to 64
   bytes even if the range crosses a line boundary. */
u64 rk_core1_ctx[24] __attribute__((aligned(64)));   /* [0..7] core 1, [8..15] core 2, [16..23] core 3 */
extern volatile u64 rk_core1_progress; /* written by core1.S, partly with the MMU off */
extern volatile u64 rk_core2_progress; /* the next cache line */
extern volatile u64 rk_core3_progress;
void rk_core3_main(void);
void rk_core1_entry(void);
void rk_core1_main(void);
void rk_core2_main(void);
}
static volatile int core2_state;      /* 0 off, 1 emulating, 2 parked */
static volatile int core1_stop;
static volatile int core1_state;      /* 0 off, 1 drawing, 2 parking */
extern "C" uint64_t drive_idle_ticks;
static volatile int core3_state;      /* 0 off, 1 running the 1541, 2 parked */

#include "nativevic.h"
/* Core 3 (from core1.S): the emulated drives, until core3_park(). The second
   has its own stack; each hands the core over when it has to wait. */
extern "C" void rk_co_switch(u64 *save, u64 *load);
static u64 co_ctx[DRIVES][24];
static u8 co_stack[32768] __attribute__((aligned(16)));
static unsigned co_now;
static void co_relax(void)
{
    const unsigned n = co_now;
    if (!n && !drive_unit[1]->wants_core()) return;
    co_now = n ^ 1;
    rk_co_switch(co_ctx[n], co_ctx[n ^ 1]);
}
static void co_second(void) { for (;;) { drive_unit[1]->core_loop(); co_relax(); } }
void rk_core3_main(void)
{
    core3_state = 1;
    memset(co_ctx, 0, sizeof co_ctx);
    co_ctx[1][11] = (u64)&co_second;                  /* x30 */
    co_ctx[1][12] = (u64)(co_stack + sizeof co_stack);
    co_now = 0;
    drive_relax_fn = co_relax;
    drive_core_loop();
    drive_relax_fn = nullptr;
    asm volatile("dsb sy" ::: "memory");
    __atomic_store_n(&core3_state, 2, __ATOMIC_RELEASE);
}

void rk_core1_main(void)
{
#ifdef RK_MC
    core1_state = 1;
    rk_mc_core1_run(&core1_stop);
#endif
    __atomic_store_n(&core1_state, 2, __ATOMIC_RELEASE);
}

/* Start core n (1: drawing, 2: emulation) from the boot stub's spin loop
   with core 0's MMU setup and its own reserved Circle stack. */
static bool core_start(unsigned n)
{
    u64 v, *ctx = rk_core1_ctx + (n - 1) * 8;
    volatile u64 *progress = n == 1 ? &rk_core1_progress : n == 2 ? &rk_core2_progress : &rk_core3_progress;
    volatile int *state = n == 1 ? &core1_state : n == 2 ? &core2_state : &core3_state;
    ctx[0] = MEM_KERNEL_STACK + n * KERNEL_STACK_SIZE;
    asm volatile("mrs %0, vbar_el1" : "=r"(v)); ctx[1] = v;
    asm volatile("mrs %0, mair_el1" : "=r"(v)); ctx[2] = v;
    asm volatile("mrs %0, tcr_el1" : "=r"(v)); ctx[3] = v;
    asm volatile("mrs %0, ttbr0_el1" : "=r"(v)); ctx[4] = v;
    asm volatile("mrs %0, sctlr_el1" : "=r"(v)); ctx[5] = v;
    if (n == 1) core1_stop = 0;
    *state = 0;
    *progress = 0;
    CleanAndInvalidateDataCacheRange((u64)progress, 64);
    CleanAndInvalidateDataCacheRange((u64)ctx, 64);
    const u64 slot_addr = 0xd8 + 8 * n;              /* boot stub spin slot */
    *(volatile u64 *)slot_addr = (u64)&rk_core1_entry;
    CleanAndInvalidateDataCacheRange(slot_addr & ~63ull, 64);
    asm volatile("dsb sy; sev" ::: "memory");
    for (unsigned i = 0; i < 1000 && *state == 0; i++) CTimer::SimpleusDelay(100);
    return *state != 0;
}
/* Before a RAM boot: core 3 leaves the drive loop and parks in the boot stub. */
static void core3_park(void)
{
    if (core3_state != 1) return;
    nv_set(false);
    drive_core_stop();
    asm volatile("dsb sy; sev" ::: "memory");
    for (unsigned i = 0; i < 1000 && __atomic_load_n(&core3_state, __ATOMIC_ACQUIRE) != 2; i++)
        CTimer::SimpleusDelay(100);
    drive_threaded = *drive_unit[1]->threaded = false;
    CTimer::SimpleMsDelay(2);         /* cache clean and MMU off */
}
#ifdef RK_MC
static bool core1_start(void) { return core_start(1); }

/* Before a RAM boot: core 1 finishes, cleans its cache and goes back to the
   boot stub's spin loop, where the next kernel can start it again. */
static void core1_park(void)
{
    if (core1_state != 1) return;     /* never started: still in the boot stub */
    rk_mc_wait_idle();
    core1_stop = 1;
    asm volatile("dsb sy; sev" ::: "memory");   /* core 1 may be asleep in wfe */
    for (unsigned i = 0; i < 1000 && __atomic_load_n(&core1_state, __ATOMIC_ACQUIRE) != 2; i++)
        CTimer::SimpleusDelay(100);
    CTimer::SimpleMsDelay(2);         /* cache clean and MMU off */
}
#endif

/* ---- core 2 emulates; core 0 can stop it at a frame end ----
   Core 0 holds a pause (emu_pause) for web requests that touch the machine
   or the bus; core 2 parks at its next frame end outside serial-bus mode.
   For the menu, core 2 asks core 0 (emu_menu_req) and parks at once. */
static volatile int emu_pause_req;   /* core 0: pause holders */
static volatile int emu_menu_req;    /* core 2: RAD button, core 0 runs the menu */
static volatile int emu_paused;      /* core 2: parked */
static volatile int emu_stop;        /* core 0: leave the emulation loop */
static volatile u32 emu_frame_seq;   /* core 2: frames run (core 0 updates HDMI) */
static volatile bool prof_events_req;   /* core 0: set up core 2's PMU events */
static inline void full_barrier(void) { asm volatile("dmb sy" ::: "memory"); }

static void (*volatile emu_job)(void);      /* core 0: something for core 2 to do while it is parked */
static void emu_pause_point(void)    /* core 2 */
{
    emu_paused = 1;
    for (;;) {
        full_barrier();
        if (emu_job) { emu_job(); full_barrier(); emu_job = nullptr; full_barrier(); }
        if (!emu_pause_req && !emu_menu_req) {
            emu_paused = 0;
            full_barrier();
            if (!emu_pause_req && !emu_menu_req) break;
            emu_paused = 1;
        }
        asm volatile("wfe" ::: "memory");   /* timer event stream wakes it */
    }
}
static void emu_resume(void)         /* core 0 */
{
    rk_fb_invalidate = 1;              /* core 0 may have drawn the picture */
    __atomic_sub_fetch(&emu_pause_req, 1, __ATOMIC_SEQ_CST);
    asm volatile("dsb sy; sev" ::: "memory");
}
/* Core 0, from a web request: wait (yielding) until core 2 has parked.
   False if it stays in serial-bus mode for ms. */
static bool emu_pause(unsigned ms)
{
    if (core2_state != 1) return true;   /* no emulation running */
    __atomic_add_fetch(&emu_pause_req, 1, __ATOMIC_SEQ_CST);
    full_barrier();
    const u64 until = pmu() + u64(ms) * (pmu_hz / 1000);
    while (!emu_paused) {
        if (pmu() > until) { emu_resume(); return false; }
        CScheduler::Get()->Yield();
        full_barrier();
    }
    return true;
}

static u64 iec_held_ms = 10000;     /* /cia?held=ms: like iec_quiet_ms, while the C64 itself holds a line (the KERNAL holds CLK after a reset) */
/* VICE tests (/cia?held= below 10 s): once a test has written its result to
   $D7FF, stay on the network, whatever it goes on doing with $DD00. */
static inline bool iec_test_over(void) { return iec_held_ms < 10000 && c64_get_stats()->exit_written; }

/* New HDMI colours in serial-bus mode: a program may hold a line for
   seconds without a transfer (a cartridge that never set $DD02, a loader at
   rest, the KERNAL after a reset). While nothing has read $DD00 or changed
   a line for this long, core 0 sends them; a transfer, or a wait for the
   drive, reads $DD00 all the time. Writes that change no line do not count:
   programs switch the VIC-II's bank with them.
   /cia?ipal=ms (0: not in serial-bus mode at all, as before 3.31). */
static u64 iec_pal_ms = 100;
static volatile u64 iec_used_at;                /* pmu() at the last use of the lines, core 2 */
static u32 rk_pal_fail_us;                      /* a failed upload: time since the one before */
static u32 iec_pal_sent, iec_pal_us, iec_pal_wait_ms;   /* /status: uploads, the longest one, the longest wait for one */

/* Serial-bus mode starts at the write that changes the lines: from then on
   nothing may stall the emulated CPU (1541 data bits are not handshaked),
   so IRQs are masked and pixel drawing stops until the bus is quiet. */
static void iec_mark(char kind);
static void iec_enter(void)
{
    if (iec_active || iec_test_over()) return;
    iec_active = true;
    iec_mark('B');
    rk_mc_loose = 1;
    iec_enter_clk = iec_change_clk;
    if (prof_armed && prof_iec_only) c64_prof.on = 1;
    kawari_draw_enabled = 0;          /* only used when core 2 draws (core 1 ignores it) */
    if (core_id() == 0) asm volatile("msr daifset, #2" ::: "memory");
}
static void iec_leave(void)
{
    if (!iec_active) return;
    iec_mark('E');
    rk_mc_loose = 0;
    iec_active = false; iec_locked = false;
    if (prof_armed && prof_iec_only) c64_prof.on = 0;
    kawari_draw_enabled = 1;
    if (core_id() == 0) asm volatile("msr daifclr, #2" ::: "memory");
}

/* Serial-bus trace: every $DD00 write and every change in what $DD00 reads
   back, with the emulated cycle and how late the real access was. */
struct IecEvent { u32 clk; s32 late; u16 repeat; char kind; u8 value; u32 sync; u16 emu, pace, bus; };   /* emu/pace/bus: ticks, see iec_log_timed */   /* sync: bus cycle start, 19.2 MHz ticks (timed accesses) */
static constexpr unsigned IEC_TRACE = 65536;
static IecEvent iec_trace[IEC_TRACE];
static unsigned iec_head, iec_count;
static u64 iec_gap_last, iec_gaps, iec_gap_max_us;
/* Debug: lateness of $DD00 accesses that follow the previous one within
   60 cycles (cycle-timed transfers), in 1/4 us steps: <0.25 .. >=4 us. */
static u32 tight_hist[17];
static u64 gap_clk[8]; static u32 gap_us[8]; static u32 gap_n;
static void iec_log(char kind, u8 value, u64 clk, u64 at_tick);
/* Debug: real time between two $DD00 accesses in serial-bus mode. A gap
   longer than a bit's CLK-high time (about 60 us) can lose a bit. */
static void iec_gap(u64 clk, u64 at_tick)
{
    static u64 last_clk, last_clk_prev;
    const u64 gap = at_tick - iec_gap_last, emu = (clk - last_clk) * pmu_hz / c64_hz;
    iec_gap_last = at_tick; last_clk = clk;
    if (iec_active && clk - last_clk_prev < 60) {
        const u64 late_q = gap > emu ? (gap - emu) * 4 / (pmu_hz / 1000000) : 0;
        tight_hist[late_q > 16 ? 16 : late_q]++;
    }
    last_clk_prev = clk;
    if (!iec_active || gap <= emu) return;
    const u64 us = (gap - emu) / (pmu_hz / 1000000);   /* real time lost */
    if (us > iec_gap_max_us && us < 1000000) iec_gap_max_us = us;
    if (us >= 15 && us < 1000000) { gap_clk[gap_n & 7] = clk; gap_us[gap_n & 7] = u32(us); gap_n++; iec_gaps++; iec_log('G', u8(us > 255 ? 255 : us), clk, at_tick); }
}
/* Debug: timed serial-bus accesses by cycles since the previous one (63 =
   63 or more): [0] count, [1] landed a cycle late (bus cycle started more
   than 1 us after its target, which is half a cycle before the cycle). */
static u32 slip_gap[64][2];
static u64 slip_prev_clk;
/* Debug: where the time between timed accesses went, set by io_read/io_write
   for iec_log_timed: emu = previous access done to this call (emulation),
   pace = call to final wait end (pacing, core-1 pause), bus = final wait
   end to the bus cycle start (the RAD waiting for the C64's bus cycle). */
static u64 tl_prev_out, tl_in, tl_ready;
/* /cia?hold=0|1. Off by default: in the KERNAL's $DD00 polling loops the
   hold kept core 1 paused nearly all the time, its drawing ring filled and
   core 2 then waited 30-60 us for room, longer than a serial bit (Puffy's
   Saga hung loading). */
static bool quiet_hold_on = false;
static u64 iec_quiet_ms = 1000;     /* /cia?quiet=ms: bus quiet time that ends serial-bus mode */
static void iec_log(char kind, u8 value, u64 clk, u64 at_tick);
/* Trace a timed access with its slip: when its bus cycle really started,
   relative to its target, in 19.2 MHz ticks. */
RK_BUS_CODE static void iec_log_timed(char kind, u8 value, u64 clk, s64 slip)
{
    if (!iec_trace_on) return;
    const u64 g = clk - slip_prev_clk; slip_prev_clk = clk;
    u32 *h = slip_gap[g > 63 ? 63 : g];
    h[0]++;
    if (slip > s64(pmu_hz / 1000000)) h[1]++;
    if ((kind == 'R') && iec_count) {
        IecEvent &last = iec_trace[(iec_head + IEC_TRACE - 1) % IEC_TRACE];
        if (last.kind == kind && last.value == value) { if (last.repeat < 65535) last.repeat++; return; }
    }
    IecEvent &e = iec_trace[iec_head];
    e.clk = u32(clk); e.late = s32(slip); e.repeat = 1; e.kind = kind; e.value = value; e.sync = u32(rad_sync_tick);
    auto c16 = [](u64 v) { return u16(v > 65535 ? 65535 : v); };
    e.emu = c16(tl_in - tl_prev_out); e.pace = c16(tl_ready - tl_in); e.bus = c16(rad_sync_tick - tl_ready);
    iec_head = (iec_head + 1) % IEC_TRACE;
    if (iec_count < IEC_TRACE) iec_count++;
}
/* Debug: core 0 waited for room in core 1's drawing ring (serial-bus mode
   only): trace event 'Q', value = wait in us (255 = longer). */
static u32 ringq_hist[6];   /* core 2's ring waits: <5, <10, <20, <30, <60, >=60 us */
static void ring_wait_note(unsigned long long arm_cycles)
{
    const unsigned long long us = arm_cycles / 1200;
    ringq_hist[us < 5 ? 0 : us < 10 ? 1 : us < 20 ? 2 : us < 30 ? 3 : us < 60 ? 4 : 5]++;
    /* Trace only waits that can cost a serial bit: shorter ones flooded the
       trace and pushed a crash's load out of it. */
    if (!iec_active || !iec_trace_on || us < 30) return;
    IecEvent &e = iec_trace[iec_head];
    e.clk = u32(c64_clock()); e.late = 0; e.repeat = 1; e.kind = 'Q'; e.value = u8(us > 255 ? 255 : us); e.sync = u32(pmu()); e.emu = e.pace = e.bus = 0;
    iec_head = (iec_head + 1) % IEC_TRACE;
    if (iec_count < IEC_TRACE) iec_count++;
}
/* Debug trace event in serial-bus mode: value = duration in us (255 =
   longer), sync column = start time. */
static void iec_note(char kind, u64 t_start, u64 t_end)
{
    if (!iec_active || !iec_trace_on) return;
    const u64 us = (t_end - t_start) / (pmu_hz / 1000000);
    IecEvent &e = iec_trace[iec_head];
    e.clk = u32(c64_clock()); e.late = s32(t_end - t_start); e.repeat = 1; e.kind = kind;
    e.value = u8(us > 255 ? 255 : us); e.sync = u32(t_start); e.emu = e.pace = e.bus = 0;
    iec_head = (iec_head + 1) % IEC_TRACE;
    if (iec_count < IEC_TRACE) iec_count++;
}
/* Trace mark: serial-bus mode began (B) or ended (E); value = the C64's
   last $DD00 output bits. */
static void iec_mark(char kind)
{
    if (!iec_trace_on) return;
    IecEvent &e = iec_trace[iec_head];
    e.clk = u32(c64_clock()); e.late = 0; e.repeat = 1; e.kind = kind; e.value = u8(iec_last_out);
    e.sync = u32(pmu()); e.emu = e.pace = e.bus = 0;
    iec_head = (iec_head + 1) % IEC_TRACE;
    if (iec_count < IEC_TRACE) iec_count++;
}
static void iec_log(char kind, u8 value, u64 clk, u64 at_tick)
{
    if (!iec_trace_on) return;
    s64 late = s64(at_tick) - s64(t0_ticks + clk_to_ticks(clk));
    if (kind == 'G') late = s64(value) * s64(pmu_hz / 1000000);
    if ((kind == 'R' || kind == 'I') && iec_count) {
        IecEvent &last = iec_trace[(iec_head + IEC_TRACE - 1) % IEC_TRACE];
        if (last.kind == kind && last.value == value) { if (last.repeat < 65535) last.repeat++; return; }
    }
    IecEvent &e = iec_trace[iec_head];
    e.clk = u32(clk); e.late = s32(late); e.repeat = 1; e.kind = kind; e.value = value; e.sync = u32(at_tick); e.emu = e.pace = e.bus = 0;
    iec_head = (iec_head + 1) % IEC_TRACE;
    if (iec_count < IEC_TRACE) iec_count++;
}

static void cia_trace(char kind, u8 value, u64 clk)
{
    if (iec_active) iec_log(kind, value, clk, pmu());
}

/* ---------------- physical SID/CIA ---------------- */
/* CIA2 port A as last written: the C64 drives its output bits itself, so a
   $DD00 read must return them unchanged. A read that doesn't was sampled
   badly (bus timing) and is repeated on the next cycle; it has no side
   effects. Serial-bus code polls $DD00, and one bad read can desync a
   loader from the drive. */
static u64 bus_quiet_timeouts;
static u64 rk_fb_refreshes;   /* whole-picture rewrites asked of core 1 */
extern "C" unsigned long long rk_vprof[8];
extern "C" unsigned long long rk_mprof[4];
extern "C" unsigned long long rk_c1prof[6];
extern "C" volatile int rk_c1stage_on;
#ifdef RK_MC
/* Drawing capture (rk-draw-mc.c), served by /capture and /capdata. */
extern "C" { extern void *rk_cap_slots; extern u64 *rk_cap_hash; extern u32 rk_cap_max_slots, rk_cap_max_lines, rk_cap_nslots, rk_cap_nlines;
             extern volatile int rk_cap_state; extern u8 rk_cap_hdr[512]; }
static u8 *rk_cap_slots_raw;   /* allocation behind rk_cap_slots (64-byte aligned) */
#endif
extern "C" unsigned long long rk_c1stage[6];   /* core 1 drawing stages, ARM cycles: hidden, graphics, sprites, border, colours, calls */   /* core 1 time: cycles, fingerprint, HDMI write, other, paused, idle */
static u64 prof_waits0;   /* drawing-ring waits when the profile started */
static u32 qwait_hist[10];
/* Debug (/cia?anchor=N|off): after a serial-bus write, time later accesses
   from the start of that write's bus cycle, aiming N tenths of a
   microsecond before each target cycle. */
static bool iec_anchor_on = true;
static int iec_anchor_tenths = 5;   /* debug: core-1 pause waits in serial-bus mode; [9] = no wait needed */
/* Pause core 1's drawing during a real bus access (see rk-draw-mc.c). */
/* After a timed $DD00 read, core 1 stays paused for a few cycles: loaders
   answer a read with a $DD02 handshake write 4 cycles later, and skipping
   the pause handshake for that write gives it more time to land on its
   cycle. Released by the next access after quiet_hold_clk, by io_lines
   (every 32 cycles) or by the drawing ring when it is full. */
static bool quiet_hold;
static u64 quiet_hold_clk;
static unsigned quiet_hold_hits;   /* debug */
static inline void bus_quiet_release(void)
{
#ifdef RK_MC
    asm volatile("" ::: "memory");
    rk_bus_quiet = 0;
#endif
    quiet_hold = false;
}
/* Core 1 pause in serial-bus mode (/cia?qmode=): 0 every I/O access, waiting
   for core 1 to stop; 1 only $DD00 accesses; 2 every access, no wait;
   3 none. Pauses fill the drawing ring, and core 2 then waits on it. */
/* Serial-bus accesses: normal pacing stops this many cycles before the
   access, the rest is waited out with nothing else running (/cia?early=). */
static unsigned iec_early = 3;
/* Real RESET pulse length (/cia?pulse=ms) and a test (/cia?resettest=1):
   write $FF to the real CIA 2 DDRB, pulse, read it back. A real reset
   clears it, so 00 after the pulse means the line really went low. */
static unsigned reset_pulse_cycles = 20000;
static volatile int reset_test_req;   /* 1 with a pulse, 2 without (control) */
static unsigned reset_test_res;   /* bit 16 done, bits 8-15 after, 0-7 before */
static unsigned quiet_mode = 3;   /* 2.12: no pause (late reads -96% in Codeboys) */
static u64 quiet_skips;            /* debug: pauses skipped by quiet_mode */
RK_BUS_CODE static inline void bus_quiet_on(u64 clk, bool dd00 = true)
{
#ifdef RK_MC
    if (iec_active && (quiet_mode == 3 || (quiet_mode == 1 && !dd00))) { quiet_skips++; return; }
    if (quiet_hold) {
        if (rk_bus_quiet && clk <= quiet_hold_clk) { quiet_hold = false; quiet_hold_hits++; return; }   /* still paused */
        bus_quiet_release();
    }
    rk_bus_quiet = 1;
    asm volatile("dsb sy" ::: "memory");
    /* Wait (at most ~2 us) until core 1 has finished its record and drained
       its writes, so nothing is queued ahead of our GPIO reads. */
    if (iec_active && quiet_mode == 2) quiet_skips++;
    else if (rk_mc_core1_drawing()) {
        const u64 t0 = pmu();
        while (!rk_bus_ack_s.v && pmu() - t0 < 40) { }
        if (!rk_bus_ack_s.v) bus_quiet_timeouts++;
        if (iec_active) { const u64 w = (pmu() - t0) / 5; qwait_hist[w > 8 ? 8 : w]++; }   /* ~0.26 us steps */
    } else if (iec_active) qwait_hist[9]++;
#endif
}
static inline void bus_quiet_off(void) { bus_quiet_release(); }

static char usb_play[1200]; static unsigned usb_play_pos;     /* test keys: see /usbin */
static unsigned parse_num(const char *p, unsigned base)
{
    unsigned v = 0;
    for (;; p++) {
        unsigned d;
        if (*p >= '0' && *p <= '9') d = unsigned(*p - '0');
        else if (base == 16 && *p >= 'a' && *p <= 'f') d = unsigned(*p - 'a' + 10);
        else if (base == 16 && *p >= 'A' && *p <= 'F') d = unsigned(*p - 'A' + 10);
        else break;
        v = v * base + d;
    }
    return v;
}

static u8 cia2_pra, cia2_ddra = 0x3f;   /* KERNAL's DDR; PRA unknown until written */
static bool cia2_pra_known;
static u64 dd00_bad, dd00_bad_twice;
static u32 dd00_last;            /* first read, retry, PRA, DDRA of the last persistent mismatch */
static u64 dd00_last_clk;

/* Debug: where the time goes between closely spaced serial-bus accesses
   (emulated gap < 16 cycles). Sums and maxima in generic-timer ticks. */
struct TimeSplit { u64 n, emu, quiet, access, log, emu_max, quiet_max, access_max, log_max, late; };
static TimeSplit tsplit;
static u64 ts_prev_out, ts_prev_clk;
/* Debug (/cia?stats=1): per-access timing statistics (tsplit, tight_q,
   gaps). Off by default: they run after every serial-bus access, in the
   time the next access needs. */
static bool iec_stats;
static inline void ts_note(u64 clk, u64 t_in, u64 t_paced, u64 t_q, u64 target, u64 at, u64 t_out)
{
    if (clk - ts_prev_clk < 16 && ts_prev_out) {
        const u64 e = t_in - ts_prev_out, q = t_q - t_paced, a = at - rad_sync_tick, l = t_out - at;
        tsplit.n++; tsplit.emu += e; tsplit.quiet += q; tsplit.access += a; tsplit.log += l;
        if (e > tsplit.emu_max) tsplit.emu_max = e;
        if (q > tsplit.quiet_max) tsplit.quiet_max = q;
        if (a > tsplit.access_max) tsplit.access_max = a;
        if (l > tsplit.log_max) tsplit.log_max = l;
        if (t_q > target) tsplit.late++;
    }
    ts_prev_out = t_out; ts_prev_clk = clk;
}
/* The RAD holds the C64's bus. c64_init() resets the machine before the
   takeover, while the C64's own 6510 is still running: no access then. */
static bool bus_ours;
/* Turning the real CIAs' interrupts off at the start (see takeover). */
/* Types of the real CIAs, measured at start: 0 = 6526 (old), 1 = 6526A or
   8521 (new), -1 = not known. cia_mode: 0 = emulate what was found, 1 = old,
   2 = new. */
static int cia_found[2] = { -1, -1 }, cia_mode;
static unsigned cia_probe[2][4];     /* ICR reads: nothing, flag without bit 7, both, other */
static void cia_apply_mode(int mode)
{
    cia_mode = mode;
    for (int i = 0; i < 2; i++) rk_cia_set_model(i, mode ? mode - 1 : cia_found[i] == 1);
}
/* The C64's own ROMs, read at start: KERNAL, BASIC, characters. */
static u8 own_rom_data[3][8192];
static bool own_rom_ok[3];
static const char *own_char_how = "not tried";
static unsigned own_rereads, own_unsteady, own_char_tries;
static const unsigned rom_sizes[UCE_ROMS] = { 8192, 8192, 4096, 16384, 32768 };
#if defined RK_HAVE_DOS1541 && !defined RK_NO_ROMS
static bool dos_rom_ok = true;
#else
static bool dos_rom_ok = false;            /* no 1541 ROM (yet) */
#endif
static const char no_dos_rom[] = "There is no 1541 ROM (SD card: roms/1541.rom).";
static u32 crc_of(const u8 *d, unsigned n)
{
    u32 c = ~0u;
    while (n--) { c ^= *d++; for (int i = 0; i < 8; i++) c = c >> 1 ^ (c & 1 ? 0xedb88320u : 0); }
    return ~c;
}
static unsigned cia_off_tries, cia_off_bad, cia_off_seen[2], cia_off_irq;

/* A $DD00 read done before the emulation reached it (c64.h: read_ahead). */
static unsigned ahead_margin = 8;    /* /cia?ahead=N: ticks (19.2 per us) before the target, 0 = off */
/* The same when a JiffyDOS byte follows: surely on time, nothing urgent comes
   after it. /cia?ahead2=N */
static unsigned ahead_margin2 = 22;
/* JiffyDOS byte: its four reads come jiffy_early cycles (/cia?jiffy=N) before
   their nominal ones. The drive polls for our start signal every 7 of its
   cycles and then sends blindly; with PAL's longer cycles the nominal third
   read (37.5 us) can come after the drive has moved on (37 us at worst). */
static unsigned jiffy_early = 1;
static s64 jiffy_shift;              /* ticks t0 is moved now */
static u64 jiffy_end;
static s64 prev_t0_ticks; static u64 prev_t0_clk;   /* time base before the last timed write */
static bool ahead_have, ahead_real;  /* a value is waiting; this io_read is the real one */
static u32 jiffy_bytes;
static inline void jiffy_done(u64 clk) { if (jiffy_shift && clk > jiffy_end) { t0_ticks += jiffy_shift; jiffy_shift = 0; } }
static u64 ahead_at[8];              /* cycles and values read ahead, oldest first */
static u8 ahead_value[8];
static unsigned ahead_n;
static u32 ahead_done, ahead_used, ahead_late;   /* late: came after its cycle all the same */

/* One byte of a JiffyDOS LOAD, done at its real times whatever the emulation
   is doing (c64.h: jiffy_load). All timed from the write that starts it, as
   the drive does; the data reads jiffy_early cycles before their nominal
   place (see above). */
static const struct { u8 at, kind; } job_steps[6] = { { 4, 'r' }, { 12, 'w' }, { 16, 'R' }, { 26, 'R' }, { 37, 'R' }, { 48, 'R' } };
static bool job_on, job_use = true;  /* /cia?job=0|1 */
static unsigned job_step;
static u64 job_clk, job_t0, job_wrote;
static u8 job_a;
static u32 job_late;
static inline u64 job_target(unsigned i)
{
    return job_t0 + (job_steps[i].at - (job_steps[i].kind == 'R' ? jiffy_early : 0)) * pmu_hz / c64_hz;
}
RK_BUS_CODE static void job_do(void)
{
    const unsigned i = job_step++;
    const u64 target = job_target(i), clk = job_clk + job_steps[i].at;
    u8 v = job_a;
    bus_crit_enter();
    bus_quiet_on(clk);
    while (pmu() < target) { }
    if (job_steps[i].kind == 'w') { rad_poke(0xdd00, v); job_wrote = clk; }
    else v = rad_peek(0xdd00);
    bus_quiet_off();
    bus_crit_leave();
    const s64 slip = s64(rad_sync_tick) - s64(target);
    if (slip > 20) job_late++;
    iec_log_timed(job_steps[i].kind, v, clk, slip);
    if (job_steps[i].kind != 'w') { ahead_at[ahead_n] = clk; ahead_value[ahead_n++] = v; ahead_have = true; ahead_done++; }
    if (job_step == 6 || (i == 0 && !(v & 0x40))) job_on = false;    /* all done, or the program leaves its loop */
}
/* The emulation is at clk: whatever the job should have done by then. */
static inline void job_catch_up(u64 clk) { while (job_on && job_clk + job_steps[job_step].at <= clk) job_do(); }

static u32 keys_slow, keys_slow_us, keys_early, keys_early_last;       /* menu keyboard scan, see key_column() */
static u32 keys_late[4], keys_unsure, keys_misread;                       /* $DC00/$DC01 readings that were not confirmed */
extern "C" int c64_in_bit(void);
static u32 edge_shifts;          /* the program was moved later after a late read, see io_read */
static bool edge_shift_on = true;               /* debug: /cia?edge=0|1 */
static u32 lost_window = ~0u, dd00_rewrites;   /* debug, see below */
RK_BUS_CODE static u8 io_read(void *, u16 addr, u64 clk)
{
    if (!bus_ours) return 0xff;
    if (addr == 0xdd00) iec_used_at = pmu();
    if (job_on && addr == 0xdd00) job_catch_up(clk);
    jiffy_done(clk);
    if (ahead_have && addr == 0xdd00 && !ahead_real) {
        unsigned k = 0;
        while (k < ahead_n && ahead_at[k] < clk) k++;                /* skipped: an interrupt or the VIC-II came between */
        const bool hit = k < ahead_n && ahead_at[k] == clk;
        const u8 value = hit ? ahead_value[k++] : 0;
        for (unsigned i = k; i < ahead_n; i++) { ahead_at[i - k] = ahead_at[i]; ahead_value[i - k] = ahead_value[i]; }
        ahead_n -= k;
        ahead_have = ahead_n != 0;
        if (hit) { ahead_used++; return value; }
    }
    const bool timed = iec_timed(addr);
    const u64 t_in = pmu();
    pace_to(clk, timed ? iec_early : 0);
    const u64 t_paced = pmu();
    bus_crit_enter();
    bus_quiet_on(clk, (addr & 0xff0f) == 0xdd00);
    const u64 t_q = pmu(), target = t0_ticks + clk_to_ticks(clk);
    if (timed) iec_final_wait(clk);
    tl_in = t_in; tl_ready = pmu();
    u8 v = rad_peek(addr);
    const u64 at = pmu();
    if ((addr & 0xff0e) == 0xdc00) {
        /* Keyboard and joysticks. While other cores load the peripheral bus
           (network traffic above all), a read can come too late and gives
           $00: all keys pressed. Programs that look once per frame then see
           RUN/STOP. So late readings do not count, and a new value other than
           "nothing pressed" needs a second one that agrees. If all are late,
           nothing has changed. */
        static u8 before[2] = { 0xff, 0xff };
        u8 &old = before[addr & 1];
        const unsigned l = rad_read_late;
        if (l || (v != 0xff && v != old)) {
            const u8 first = v;
            bool sure = !l, done = false;
            for (unsigned tries = 0; tries < 8 && !done; tries++) {
                const u8 again = rad_peek(addr);
                if (rad_read_late) { sure = false; continue; }
                done = again == 0xff || again == old || (sure && again == v);
                v = again; sure = true;
            }
            if (!done) { v = old; keys_unsure++; }
            if (v != first) { keys_misread++; keys_late[l & 3]++; }
        }
        old = v;
    }
    if ((addr & 0xff0f) == 0xdd00 && cia2_pra_known && ((v ^ cia2_pra) & cia2_ddra & 0x3f)) {
        dd00_bad++;
        const u8 first = v;
        v = rad_peek(addr);
        if (iec_active && iec_trace_on) {   /* debug trace: X, value = first read, late = second read, repeat = expected */
            IecEvent &e = iec_trace[iec_head];
            e.clk = u32(clk); e.late = v; e.repeat = u16(cia2_pra | cia2_ddra << 8); e.kind = 'X'; e.value = first;
            e.sync = u32(rad_sync_tick); e.emu = e.pace = e.bus = 0;
            iec_head = (iec_head + 1) % IEC_TRACE;
            if (iec_count < IEC_TRACE) iec_count++;
        }
        if ((v ^ cia2_pra) & cia2_ddra & 0x3f) {
            /* Not noise: the last write did not reach the chip (lost_window:
               how long it lasted). Write it again; if the chip still reads
               this way, stop checking until the program writes $DD00. */
            dd00_bad_twice++;
            lost_window = rad_write_window * 1000 / rad_get_arm_mhz();
            if (iec_active) {
                const u64 stamp = rad_sync_tick;
                rad_poke(0xdd00, cia2_pra);
                v = rad_peek(addr);
                rad_sync_tick = stamp;
                if ((v ^ cia2_pra) & cia2_ddra & 0x3f) cia2_pra_known = false; else dd00_rewrites++;
            } else cia2_pra_known = false;
            dd00_last = u32(first) | u32(v) << 8 | u32(cia2_pra) << 16 | u32(cia2_ddra) << 24;
            dd00_last_clk = clk;
        }
    }
    if (timed && addr == 0xdd00 && quiet_hold_on) { quiet_hold = true; quiet_hold_clk = clk + 8; }
    else bus_quiet_off();
    bus_crit_leave();
    if (iec_active && addr != 0xdd00 && addr != 0xdd02)
        iec_log_timed((addr >> 8) == 0xd4 ? 's' : (addr >> 8) == 0xdc ? 'k' : 'p', u8(addr), clk, s64(rad_sync_tick) - s64(target));
    if (timed && addr == 0xdd00) {
        /* A loader waits for the drive's signal (BIT $DD00) and counts its
           cycles from there. If the read that sees the signal change came
           whole cycles late, catching up afterwards would read the data that
           much too early: stay later instead, as if the program had run
           later (Super Snapshot 5: wrong first bits, 5 loads in 6). */
        static u8 seen;
        const s64 late = (s64(rad_sync_tick) - s64(target)) * s64(c64_hz) / s64(pmu_hz);
        if (edge_shift_on && late >= 1 && late < 40 && ((v ^ seen) & 0xc0) && c64_in_bit()) { t0_clk -= late; edge_shifts++; }
        seen = v;
    }
    if (addr == 0xdd00) {
        if (iec_stats) iec_gap(clk, at);
        if (timed) iec_log_timed('R', v, clk, s64(rad_sync_tick) - s64(target)); else iec_log('R', v, clk, at);
    }
    if (timed && iec_stats) ts_note(clk, t_in, t_paced, t_q, target, at, pmu());
    tl_prev_out = pmu();
    return v;
}
/* SID and CIA1 registers the program wrote (most are write-only on the
   chips): the menu silences the SID and uses CIA1 to scan the keyboard,
   then puts these back. */
static u8 sid_shadow[32], sid2_shadow[32], cia1_shadow[16];   /* sid2: the second real SID */

RK_BUS_CODE static void io_write(void *, u16 addr, u8 value, u64 clk)
{
    if (!bus_ours) return;
    bool written = false;
    if (addr == 0xdd00) {
        job_catch_up(clk);
        written = job_wrote == clk && clk && value == job_a;
        job_wrote = 0;
        if (!written) job_on = false;
    }
    jiffy_done(~0ull);
    if ((addr & 0xff0f) == 0xdd00) { cia2_pra = value; cia2_pra_known = true; }
    else if ((addr & 0xff0f) == 0xdd02) cia2_ddra = value;
    if (c64_sid2() && (addr & 0xffe0) == c64_sid2()) sid2_shadow[addr & 0x1f] = value;
    else if ((addr & 0xff00) == 0xd400) sid_shadow[addr & 0x1f] = value;
    else if ((addr & 0xff00) == 0xdc00) cia1_shadow[addr & 0x0f] = value;
    else if ((addr & 0xff0d) == 0xdd00) {
        /* The lines the C64 pulls. The 7406 inverters pull a line low
           when its port pin is high: an output bit set to 1, or a bit set
           as input (the CIA's pull-up). Loaders may drive the bus through
           the direction register ($DD02) with the data bits at 0, so the
           pin level is PRA | ~DDR, as for the VIC bank bits. */
        const u8 pulled = u8(cia2_pra | ~cia2_ddra) & 0x38;
        if (pulled != iec_last_out) {
            iec_last_out = pulled;
            iec_change_clk = clk;
            iec_used_at = pmu();
            iec_enter();
        }
    }
    if (written) return;             /* the job has done it */
    const bool timed = iec_timed(addr);
    const u64 t_in = pmu();
    pace_to(clk, timed ? iec_early : 0);
    const u64 t_paced = pmu();
    bus_crit_enter();
    bus_quiet_on(clk, (addr & 0xff0f) == 0xdd00);
    const u64 t_q = pmu(), target = t0_ticks + clk_to_ticks(clk);
    if (timed) iec_final_wait(clk);
    tl_in = t_in; tl_ready = pmu();
    rad_poke(addr, value);
    const u64 at = pmu();
    bus_quiet_off();
    bus_crit_leave();
    /* Serial bus: drives time their replies from when they see our line
       change, so later reads must be timed from when this write really
       happened, even if it was a little late. */
    const s64 wslip = s64(rad_sync_tick) - s64(target);
    /* Debug: other real chip accesses in serial-bus mode (S = SID, K =
       CIA1, P = other CIA2 registers; value = register), reads in lower case. */
    if (iec_active && addr != 0xdd00 && addr != 0xdd02)
        iec_log_timed((addr >> 8) == 0xd4 ? 'S' : (addr >> 8) == 0xdc ? 'K' : 'P', u8(addr), clk, wslip);
    if (timed && iec_anchor_on) {
        /* Later accesses are aimed this far before their cycle's start; the
           bus sync then lands them on it (default: half a cycle). */
        prev_t0_ticks = t0_ticks; prev_t0_clk = t0_clk;
        t0_ticks = rad_sync_tick - s64(iec_anchor_tenths) * s64(pmu_hz) / 10000000; t0_clk = clk;
        iec_locked = true;
    }
    if (addr == 0xdd00 && iec_stats) iec_gap(clk, at);
    if (addr == 0xdd00 || addr == 0xdd02) {
        if (timed) iec_log_timed(addr == 0xdd00 ? 'W' : 'D', value, clk, wslip);
        else iec_log(addr == 0xdd00 ? 'W' : 'D', value, clk, at);
    }
    if (timed && iec_stats) ts_note(clk, t_in, t_paced, t_q, target, at, pmu());
    tl_prev_out = pmu();
}
/* The SID's registers cannot be read back, and a program may write one (the
   volume) only once: a write that did not arrive left the real SID silent
   for good. Outside serial transfers, write one register per frame again
   with the value it should have (all of them twice a second). */
static bool sid_refresh = true;          /* /cia?sidref=0|1 */
static u32 sid_refreshes;
static void refresh_sid(void)
{
    static unsigned r;
    if (!sid_refresh || !bus_ours || iec_active) return;
    if (++r > 0x18) r = 0;
    bus_crit_enter();
    bus_quiet_on(~0ull, false);
    rad_poke(u16(0xd400 + r), sid_shadow[r]);
    if (c64_sid2()) rad_poke(u16(c64_sid2() + r), sid2_shadow[r]);
    bus_quiet_off();
    bus_crit_leave();
    sid_refreshes++;
}
/* JiffyDOS receives a byte. In LOAD the drive times it from the write before
   the last one (12 cycles earlier): use that one's timing, also when the last
   write slipped by a cycle. */
RK_BUS_CODE static bool io_jiffy_byte(void *, bool first, u64 end)
{
    if (!jiffy_early || !iec_active || !iec_locked || !bus_ours) return false;
    if (first) {
        if (t0_clk - prev_t0_clk != 12) return false;
        t0_ticks = prev_t0_ticks; t0_clk = prev_t0_clk;
    }
    jiffy_shift = s64(jiffy_early * pmu_hz / c64_hz);
    t0_ticks -= jiffy_shift;
    jiffy_end = end;
    jiffy_bytes++;
    return true;
}
RK_BUS_CODE static bool io_jiffy_load(void *, u8 a, u64 clk)
{
    if (!job_use || !jiffy_early || !iec_active || !iec_locked || !bus_ours || t0_clk != clk) return false;
    job_t0 = t0_ticks; job_clk = clk; job_a = a; job_wrote = 0; job_step = 0;
    ahead_n = 0; ahead_have = false;
    job_on = true;
    jiffy_bytes++;
    return true;
}
/* Do the read when there is no time left to emulate another cycle (about 12
   ticks; the read can start up to 8 ticks after the target). Starting early
   costs time the program's next write may need. */
RK_BUS_CODE static bool io_read_ahead(void *, u64 clk)
{
    if (clk == ~0ull) {              /* a JiffyDOS byte is being done */
        if (job_on && (!iec_active || !bus_ours)) job_on = false;
        while (job_on && pmu() + ahead_margin2 >= job_target(job_step)) job_do();
        return !job_on;
    }
    if (!ahead_margin || !iec_active || !iec_locked || !bus_ours) return true;
    const u64 target = t0_ticks + clk_to_ticks(clk);
    if (pmu() + (jiffy_shift ? ahead_margin2 : ahead_margin) < target) return false;
    if (ahead_n && ahead_at[0] + 64 < clk) ahead_n = 0;              /* left over */
    if (ahead_n >= 4) return true;
    ahead_real = true;
    const u8 value = io_read(nullptr, 0xdd00, clk);
    ahead_real = false;
    if (jiffy_shift && s64(rad_sync_tick) - s64(target) > 20) ahead_late++;
    ahead_at[ahead_n] = clk; ahead_value[ahead_n++] = value;
    ahead_have = true;
    ahead_done++;
    return true;
}
static int io_lag(void *, u64 clk)
{
    return int(s64(pmu() - t0_ticks - clk_to_ticks(clk)) / s64(pmu_hz / 1000000));
}
static volatile int nv_nolines;     /* test: the lines are not read */
static void io_lines(void *, bool *irq, bool *nmi)
{
    if (__builtin_expect(nv_nolines, 0)) { *irq = *nmi = false; return; }
    if (quiet_hold && c64_clock() > quiet_hold_clk) bus_quiet_release();
    rad_lines(irq, nmi);
}

/* ---------------- state shared with the HTTP worker ---------------- */
struct Machine {
    CScreenDevice &screen;
    SoundOut *sound = nullptr;
    const char *message = "starting";
    int (*set_rom)(void *kernel, int slot, const char *src, char *err, unsigned n) = nullptr;
    /* The web page (web/index.html): its data, and a command with the
       emulation paused (0, or -1 and the reason). */
    void (*web_state)(void *kernel, CString &out) = nullptr;
    /* Attach a .crt (null: remove it) with its saves; emulation paused. */
    int (*cart_do)(void *kernel, const u8 *d, unsigned n, char *err, unsigned en) = nullptr;
    const unsigned *cart_saves = nullptr; const u32 *cart_unsaved = nullptr; const bool *cart_failed = nullptr;
    int (*web_do)(void *kernel, const char *what, const u8 *data, unsigned n, const char *name, char *err, unsigned en) = nullptr;
    /* The page's file browser: a folder as JSON into out (its length), and
       a file into new memory (caller deletes; NULL and the reason). */
    unsigned (*web_list)(void *kernel, const char *path, unsigned from, bool all, char *out, unsigned size) = nullptr;
    /* File commands (upload, new folder, rename, delete): false if it is not one. */
    bool (*web_file)(void *kernel, const char *what, const char *params, const u8 *data, unsigned n, char *err, unsigned en) = nullptr;
    u8 *(*web_read)(void *kernel, const char *path, unsigned *n, char *err, unsigned en) = nullptr;
    int (*web_get)(void *kernel, const char *path, unsigned at, u8 *buf, unsigned max) = nullptr;
    /* The REST API (restapi.cpp); rest_on: switched on in the menu. */
    bool (*rest)(void *kernel, const RestRequest &q, RestAnswer &a) = nullptr;
    const int *rest_on = nullptr;
    bool menu_open = false, menu_close = false;
    int (*sid2)(void *kernel, int v) = nullptr; void *sid2_kernel = nullptr;   /* set the second SID's address and listen for it */
    bool ready = false, running = false;
    bool sd_ok_flag = false;
    const u8 *fb_full = nullptr; unsigned fb_w = 0, fb_h = 0, fb_pitch = 0;
    unsigned browse_loops = 0, browse_keys[8] = {0}; unsigned browse_n = 0;
    unsigned menu_dir_calls = 0, menu_dir_seen = 0, menu_dir_n = 0; int menu_dir_open = -1; char menu_dir_path[64] = "";
    char boot_id[17]{};
    u8 *boot_image = nullptr;
    unsigned boot_size = 0;
    u32 boot_crc = 0;
    bool boot_commit = false;
    bool reset_request = false;
    char pending_keys[256]{};
    u32 fps_x10 = 0, speed_pct = 0;
    u32 temp_c = 0, arm_mhz = 0, throttled = 0;
    u32 emu_us = 0;                    /* core 2: emulation time per frame */
    u32 core1_info = 0x305;            /* 0x305 = core 1 drawing with MMU and caches on */
    u64 busy_ticks = 0, frame_ticks = 0;
    explicit Machine(CScreenDevice &s) : screen(s) {}

    /* Copy a PRG into emulated RAM; optionally type RUN (BASIC at $0801)
       or SYS <start>. Returns the end address (exclusive). */
    unsigned load_prg(const u8 *prg, unsigned bytes, bool run, unsigned *start = nullptr)
    {
        if (bytes < 3) return 0;
        const unsigned addr = prg[0] | (prg[1] << 8);
        unsigned end = addr;
        u8 *ram = c64_ram();
        for (unsigned i = 2; i < bytes && end < 0x10000; i++) ram[end++] = prg[i];
        ram[0xae] = u8(end); ram[0xaf] = u8(end >> 8);
        if (addr == 0x0801) { /* BASIC: set the variable/array/end pointers */
            ram[0x2d] = ram[0x2f] = ram[0x31] = u8(end);
            ram[0x2e] = ram[0x30] = ram[0x32] = u8(end >> 8);
        }
        if (run) {                    /* no heap here: core 2 calls this too */
            char c[12]; unsigned k = 0;
            if (addr == 0x0801) { memcpy(c, "RUN", 3); k = 3; }
            else {
                char d[6]; unsigned nd = 0, a = addr;
                c[k++] = 'S'; c[k++] = 'Y'; c[k++] = 'S';
                do { d[nd++] = char('0' + a % 10); a /= 10; } while (a);
                while (nd) c[k++] = d[--nd];
            }
            c[k++] = '\r'; c[k] = 0;
            unsigned used = strlen(pending_keys);
            if (used + k < sizeof pending_keys) strcpy(pending_keys + used, c);
        }
        if (start) *start = addr;
        return end;
    }
    void say(const char *t) { logtail.Write(t, strlen(t)); if (!logtail.also) { if (tvtext.s) tvtext.Write(t, strlen(t)); else screen.Write(t, strlen(t)); } }

    void json(CString &out) const
    {
        const c64_stats *st = c64_get_stats();
        const rad_status &rs = rad_get_status();
        out.Format("{\"version\":\"" RK_DIAG_VERSION "\",\"target\":\"Pi 3B / RAD\","
            "\"message\":\"%s\",\"ready\":%u,\"locked\":0,\"running\":%u,"
            "\"phi2_khz\":%u,\"clock_ok\":%u,\"owned\":%u,\"takeover_cycles\":%u,"
            "\"frames\":%llu,\"instructions\":%llu,\"fps_x10\":%u,\"speed_pct\":%u,"
            "\"lag_resyncs\":%llu,\"max_lag_us\":%llu,\"pc\":%u,\"jammed\":%u,"
            "\"io_reads\":%llu,\"io_writes\":%llu,\"ba_stalls\":%llu,"
            "\"temp_c\":%u,\"arm_mhz\":%u,\"throttled\":\"%05X\",\"core1\":\"%X\",\"c64_clock\":%llu,\"nap_ok\":%u,\"nap_worst_us\":%u,\"cntkctl\":\"%X\",\"arm_real_mhz\":%u,\"rad_mhz\":%u,\"keys_misread\":\"%u: %u %u %u %u, %u\",\"dd00_bad\":%llu,\"dd00_bad_twice\":%llu,\"jam_pc\":\"%04X\",\"bus_quiet_timeouts\":%llu,\"dd00_last\":\"%08X\",\"dd00_last_clk\":%llu,\"exit_written\":%u,\"exit_code\":%u,\"cia_model\":%d,\"iec_resyncs\":%llu,\"iec_gaps\":%llu,\"iec_gap_max_us\":%llu,\"vprof\":\"%llu %llu %llu %llu %llu %llu %llu\",\"mprof\":\"%llu %llu %llu %llu\",\"pmev\":\"%llu %llu %llu %llu %llu\",\"ringwait\":\"%llu %llu\",\"prof\":\"%d %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu\",\"tsplit\":\"%llu %llu %llu %llu %llu %llu %llu %llu %llu %llu\",\"iec_final\":%llu,\"hold\":\"%u %u\",\"real_ba\":%u,\"quiet_ms\":%llu,\"rad_rescales\":%llu,\"arm_set\":\"%u %u\",\"bgwin_spins\":%llu,\"iecdraw\":%u,\"direct\":\"%d %llu\",\"pal_changes\":\"%llu %llu %llu\",\"lines_skipped\":%llu,\"fb_yields\":%llu,\"loose_lines\":%llu,\"fb_refreshes\":%llu,\"ringq\":\"%u %u %u %u %u %u\",\"c1prof\":\"%llu %llu %llu %llu %llu %llu\",\"c1stage\":\"%llu %llu %llu %llu %llu %llu\",\"iec_rows\":%llu,\"fbwc\":\"%u %u\",\"trace\":%u,\"iec_missed\":\"%llu %llu %llu %llu\",\"qwait\":\"%u %u %u %u %u %u %u %u %u %u\",\"tight_q\":\"%u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u\",\"gaps\":\"%llu:%u %llu:%u %llu:%u %llu:%u\",",
            message, unsigned(ready), unsigned(running), rs.phi2_khz, unsigned(rs.clock_ok),
            unsigned(rs.owned), rs.takeover_cycles,
            (unsigned long long)st->frames, (unsigned long long)st->instructions, fps_x10, speed_pct,
            (unsigned long long)lag_resyncs, (unsigned long long)max_lag_us, unsigned(st->pc),
            unsigned(st->jammed), (unsigned long long)st->io_reads, (unsigned long long)st->io_writes,
            (unsigned long long)st->ba_stalls, temp_c, arm_mhz, throttled, core1_info, (unsigned long long)c64_clock(), unsigned(nap_ok), nap_worst_us, nap_cntkctl, arm_real_mhz, rad_get_arm_mhz(),
            keys_misread, keys_late[0], keys_late[1], keys_late[2], keys_late[3], keys_unsure, (unsigned long long)dd00_bad, (unsigned long long)dd00_bad_twice, unsigned(st->jam_pc), (unsigned long long)bus_quiet_timeouts, dd00_last, (unsigned long long)dd00_last_clk,
            unsigned(st->exit_written), unsigned(st->exit_code), rk_cia_get_model(0), (unsigned long long)iec_resyncs, (unsigned long long)iec_gaps, (unsigned long long)iec_gap_max_us,
            rk_vprof[0], rk_vprof[1], rk_vprof[2], rk_vprof[3], rk_vprof[4], rk_vprof[5], rk_vprof[6],
            rk_mprof[0], rk_mprof[1], rk_mprof[2], rk_mprof[3],
            (unsigned long long)c64_prof.ev[0], (unsigned long long)c64_prof.ev[1], (unsigned long long)c64_prof.ev[2],
            (unsigned long long)c64_prof.ev[3], (unsigned long long)c64_prof.ev[4],
            (unsigned long long)rk_mc_wait_cycles, (unsigned long long)rk_mc_wait_max,
            c64_prof.on, (unsigned long long)c64_prof.total, (unsigned long long)c64_prof.vic, (unsigned long long)c64_prof.cia,
            (unsigned long long)c64_prof.lines, (unsigned long long)c64_prof.ext, (unsigned long long)c64_prof.cycles,
            (unsigned long long)(rk_mc_waits - prof_waits0),
            (unsigned long long)c64_prof.vic_hist[0], (unsigned long long)c64_prof.vic_hist[1], (unsigned long long)c64_prof.vic_hist[2],
            (unsigned long long)c64_prof.vic_hist[3], (unsigned long long)c64_prof.vic_hist[4], (unsigned long long)c64_prof.vic_hist[5],
            (unsigned long long)tsplit.n, (unsigned long long)tsplit.emu, (unsigned long long)tsplit.quiet, (unsigned long long)tsplit.access, (unsigned long long)tsplit.log,
            (unsigned long long)tsplit.emu_max, (unsigned long long)tsplit.quiet_max, (unsigned long long)tsplit.access_max, (unsigned long long)tsplit.log_max, (unsigned long long)tsplit.late,
            (unsigned long long)iec_final_n, unsigned(quiet_hold_on), quiet_hold_hits, rk_real_ba_waits, (unsigned long long)iec_quiet_ms, (unsigned long long)rad_rescales, unsigned(arm_set_ok), arm_set_reply, (unsigned long long)bgwin_spins, iec_draw_us, int(rk_fb_direct), rk_fb_lines, rk_pal_changes, rk_pal_allocs, rk_pal_upload_fails, rk_fb_skipped, rk_fb_yields, rk_mc_loose_lines, (unsigned long long)rk_fb_refreshes, ringq_hist[0], ringq_hist[1], ringq_hist[2], ringq_hist[3], ringq_hist[4], ringq_hist[5], rk_c1prof[0], rk_c1prof[1], rk_c1prof[2], rk_c1prof[3], rk_c1prof[4], rk_c1prof[5], rk_c1stage[0], rk_c1stage[1], rk_c1stage[2], rk_c1stage[3], rk_c1stage[4], rk_c1stage[5], (unsigned long long)iec_rows, fb_wc_on, fb_wc_pages, unsigned(iec_trace_on), (unsigned long long)iec_missed[0], (unsigned long long)iec_missed[1], (unsigned long long)iec_missed[2], (unsigned long long)iec_missed[3],
            qwait_hist[0], qwait_hist[1], qwait_hist[2], qwait_hist[3], qwait_hist[4], qwait_hist[5], qwait_hist[6], qwait_hist[7], qwait_hist[8], qwait_hist[9],
            tight_hist[0], tight_hist[1], tight_hist[2], tight_hist[3], tight_hist[4], tight_hist[5], tight_hist[6], tight_hist[7], tight_hist[8],
            tight_hist[9], tight_hist[10], tight_hist[11], tight_hist[12], tight_hist[13], tight_hist[14], tight_hist[15], tight_hist[16],
            (unsigned long long)gap_clk[(gap_n - 4) & 7], gap_us[(gap_n - 4) & 7], (unsigned long long)gap_clk[(gap_n - 3) & 7], gap_us[(gap_n - 3) & 7],
            (unsigned long long)gap_clk[(gap_n - 2) & 7], gap_us[(gap_n - 2) & 7], (unsigned long long)gap_clk[(gap_n - 1) & 7], gap_us[(gap_n - 1) & 7]);
        CString tail;
        tail.Format("\"menu_keys\":[%u,%u,%u,\"%06X\"],", keys_slow, keys_slow_us, keys_early, keys_early_last);
        out.Append((const char *)tail);
        tail.Format("\"pal_fail_us\":%u,", rk_pal_fail_us);
        out.Append((const char *)tail);
        tail.Format("\"iec_pal\":[%u,%u,%u,%u],", unsigned(iec_pal_ms), iec_pal_sent, iec_pal_us, iec_pal_wait_ms);
        out.Append((const char *)tail);
        tail.Format("\"network_boot\":1,\"network_boot_protocol\":2,\"boot_id\":\"%s\","
            "\"image_version\":\"%s\",\"image_target\":\"%s\",\"boot_staged\":%u,\"boot_pending\":%u,"
            "\"staged_crc32\":\"%08X\",\"staged_bytes\":%u}\n", boot_id, RK_BOOT_IMAGE_VERSION,
            RK_BOOT_TARGET, unsigned(boot_image != nullptr), unsigned(boot_commit), boot_crc, boot_size);
        out.Append((const char *)tail);
    }

    /* Text screen at the VIC-II's current screen address. */
    void screen_text(CString &out) const
    {
        const u8 *ram = c64_ram();
        unsigned base = unsigned(c64_screen_page()) << 8;
        out = "";
        if (const u8 *t = c64_text80()) {
            for (unsigned row = 0; row < 25; row++) {
                char line[82];
                for (unsigned col = 0; col < 80; col++) { const u8 c = t[row * 80 + col] & 0x7f; line[col] = c < 32 ? char(c + 64) : char(c); }
                line[80] = '\n'; line[81] = 0;
                out.Append(line);
            }
            return;
        }
        for (unsigned row = 0; row < 25; row++) {
            char line[42];
            for (unsigned col = 0; col < 40; col++) {
                u8 c = ram[(base + row * 40 + col) & 0xffff] & 0x7f;
                line[col] = c < 32 ? char(c + 64) : char(c);
            }
            line[40] = '\n'; line[41] = 0;
            out.Append(line);
        }
    }
};

static char *last_slash(char *p)
{
    char *r = nullptr;
    for (; *p; p++) if (*p == '/') r = p;
    return r;
}

/* Minimal application/x-www-form-urlencoded field lookup. */
static bool form_field(const char *body, const char *name, char *out, unsigned size)
{
    const unsigned n = strlen(name);
    for (const char *p = body; p && *p;) {
        if (!strncmp(p, name, n) && p[n] == '=') {
            p += n + 1;
            unsigned i = 0;
            while (*p && *p != '&' && i + 1 < size) {
                char c = *p++;
                if (c == '+') c = ' ';
                else if (c == '%' && p[0] && p[1]) {
                    auto hex = [](char h) { return h <= '9' ? h - '0' : (h | 32) - 'a' + 10; };
                    c = char(hex(p[0]) * 16 + hex(p[1]));
                    p += 2;
                }
                out[i++] = c;
            }
            out[i] = 0;
            return true;
        }
        p = strchr(p, '&');
        if (p) p++;
    }
    return false;
}

extern "C" const char web_page[], web_page_end[];         /* web.S */

/* The code that connects a web browser (menu: F5, Network): typed into the
   page it is answered with the network key. Used once, for 10 minutes, and
   gone after five wrong tries. */
static char pair_digits[7];
static unsigned pair_until, pair_tries;
static bool pair_ok(const char *code)
{
    if (!pair_digits[0] || CTimer::Get()->GetUptime() > pair_until || !pair_tries) { pair_digits[0] = 0; return false; }
    pair_tries--;
    if (strcmp(code, pair_digits)) return false;
    pair_digits[0] = 0;
    return true;
}

/* The largest file that goes into the machine: an HD disk image (.d8h). */
#define RK_FILE_MAX (DRIVE_IMAGE_MAX > CART_MAX_FILE ? DRIVE_IMAGE_MAX : CART_MAX_FILE)

class MachineHTTP : public CHTTPDaemon {
    Machine &m;
public:
    MachineHTTP(CNetSubSystem *net, Machine &machine, CSocket *socket = 0)
        : CHTTPDaemon(net, socket, 131072, 80, (RK_BOOT_MAX_BYTES > RK_FILE_MAX ? RK_BOOT_MAX_BYTES : RK_FILE_MAX) + 4096), m(machine) {}
    CHTTPDaemon *CreateWorker(CNetSubSystem *net, CSocket *socket) override
    {
        return new MachineHTTP(net, m, socket);
    }
    /* /v1/...: the Ultimate's calls. */
    THTTPStatus rest(u8 *buffer, unsigned *length, const char **type)
    {
        if (!m.rest || !*m.rest_on) return HTTPNotFound;
        RestRequest *q = new RestRequest();
        q->method = m_bRkPut ? REST_PUT : GetRequestMethod() == HTTPRequestMethodPost ? REST_POST : REST_GET;
        q->uri = RkURI(); q->password = m_RkPassword; q->origin = m_RkOrigin; q->host = m_RkHost; q->content_type = m_RkType;
        q->parts = 0;
        const auto name = [](const char *h, char *to, unsigned max) {        /* ...; filename="x" */
            const char *f = strstr(h, "filename="); unsigned i = 0;
            if (!f) return;
            f += 9; const bool quoted = *f == '"'; if (quoted) f++;
            while (*f && *f != (quoted ? '"' : ';') && *f != '\r' && i + 1 < max) to[i++] = *f++;
        };
        RestPart &p = q->part[0];
        if ((p.data = RkRaw(&p.len))) { q->parts = 1; name(m_RkDisposition, p.name, sizeof p.name); }
        else {
            const char *header; RestPart x = {};
            while (q->parts < 2 && GetMultipartFormPart(&header, &x.data, &x.len)) { name(header, x.name, sizeof x.name); q->part[q->parts++] = x; memset(x.name, 0, sizeof x.name); }
        }
        RestAnswer a = {}; a.out = buffer; a.max = *length;
        const bool found = m.rest(m.sid2_kernel, *q, a);
        delete q;
        if (!found) return HTTPNotFound;
        *length = a.len; *type = a.type; m_nRkStatus = unsigned(a.status);
        strncpy(m_RkAnswerHeader, a.header, sizeof m_RkAnswerHeader - 1);
        return HTTPOK;
    }
    THTTPStatus GetContent(const char *path, const char *params, const char *body,
                           u8 *buffer, unsigned *length, const char **type) override
    {
        CString text;
        *type = "application/json";
        if (!strcmp(path, "/v1/")) return rest(buffer, length, type);
        if (m_bRkPut) return HTTPMethodNotImplemented;
        if (!strcmp(path, "/") || !strcmp(path, "/index.html")) {
            const unsigned n = unsigned(web_page_end - web_page);
            if (n > *length) return HTTPInternalServerError;
            memcpy(buffer, web_page, n);
            *length = n;
            *type = "text/html; charset=utf-8";
            return HTTPOK;
        } else if (!strcmp(path, "/files")) {
            /* Folders and loadable files for the web page. ?p=SD:/dir/&from=N;
               without p: the drives. Names as in FatFs (code page 850). */
            char dir[256] = "", from[12] = "0";
            if (!m.web_list) return HTTPNotFound;
            form_field(params, "p", dir, sizeof dir);
            form_field(params, "from", from, sizeof from);
            *length = m.web_list(m.sid2_kernel, dir, parse_num(from, 10), form_field(params, "all", from, sizeof from) && from[0] == '1', reinterpret_cast<char *>(buffer), *length);
            return HTTPOK;
        } else if (!strcmp(path, "/web")) {
            /* For the web page. GET: what it shows. POST multipart control
               (access token) [+ file], ?do=COMMAND&name=FILE NAME, or
               &path=SD:/dir/file for a file on one of the drives: see
               Kernel::web_do. Answers {"ok":1} or {"ok":0,"error":"..."}. */
            if (!m.web_state) return HTTPNotFound;
            if (GetRequestMethod() != HTTPRequestMethodPost) m.web_state(m.sid2_kernel, text);
            else {
                const char *header; const u8 *control, *file = nullptr, *extra;
                unsigned control_bytes, file_bytes = 0, extra_bytes;
                char what[16] = "", name[64] = "", err[80] = "", from[256] = "";
                u8 *own = nullptr;
                if (!GetMultipartFormPart(&header, &control, &control_bytes)
                    || !rk_boot_part_header(header, "Content-Disposition: form-data; name=\"control\"")) return HTTPBadRequest;
                if (GetMultipartFormPart(&header, &file, &file_bytes)) {
                    if (!rk_boot_part_header(header, "Content-Disposition: form-data; name=\"file\"")) return HTTPBadRequest;
                    if (GetMultipartFormPart(&header, &extra, &extra_bytes)) return HTTPBadRequest;
                }
                const unsigned token_len = strlen(RK_DIAG_TOKEN);
                char code[8] = "";
                if (control_bytes == 6) memcpy(code, control, 6);
                if (code[0] && pair_ok(code)) {
                    text.Format("{\"ok\":1,\"key\":\"%s\"}\n", RK_DIAG_TOKEN);
                    strcpy(what, "paired");
                }
                else if (control_bytes != token_len || memcmp(control, RK_DIAG_TOKEN, token_len)) strcpy(err, "key");
                else if (!form_field(params, "do", what, sizeof what)) return HTTPBadRequest;
                else if (!strcmp(what, "check")) { }
                else if (!strcmp(what, "get")) {
                    /* A piece of a file (path, at) as it is; nothing at its end. */
                    char at[12] = "0";
                    form_field(params, "path", from, sizeof from);
                    form_field(params, "at", at, sizeof at);
                    const int n = m.web_get(m.sid2_kernel, from, parse_num(at, 10), buffer, *length);
                    if (n < 0) return HTTPNotFound;
                    *length = unsigned(n);
                    *type = "application/octet-stream";
                    return HTTPOK;
                }
                else if (m.web_file(m.sid2_kernel, what, params, file, file_bytes, err, sizeof err)) { }   /* the C64 runs on */
                else if (m.menu_open && strcmp(what, "menu")) strcpy(err, "The menu is open on the C64. Close it first.");
                else {
                    form_field(params, "name", name, sizeof name);
                    /* Read the file before the C64 is paused: a disk change
                       must not disturb a running program. */
                    if (!file && form_field(params, "path", from, sizeof from) && from[0]) {
                        file = own = m.web_read(m.sid2_kernel, from, &file_bytes, err, sizeof err);
                    }
                    if (err[0]) { }
                    else if (!emu_pause(5000)) strcpy(err, "The C64 is busy with its serial port. Try again.");
                    else {
                        if (!m.web_do(m.sid2_kernel, what, file, file_bytes, own ? from : name, err, sizeof err)) err[0] = 0;
                        else if (!err[0]) strcpy(err, "That did not work.");
                        emu_resume();
                    }
                }
                delete [] own;
                if (err[0]) text.Format("{\"ok\":0,\"error\":\"%s\"}\n", err);
                else if (strcmp(what, "paired")) text = "{\"ok\":1}\n";
            }
        } else if (!strcmp(path, "/status")) {
            m.json(text);
        } else if (!strcmp(path, "/screen")) {
            *type = "text/plain";
            m.screen_text(text);
        } else if (!strcmp(path, "/type")) {
            char token[40], keys[200];
            if (GetRequestMethod() != HTTPRequestMethodPost || !form_field(body, "token", token, sizeof token)
                || strcmp(token, RK_DIAG_TOKEN) || !form_field(body, "text", keys, sizeof keys))
                return HTTPBadRequest;
            if (!emu_pause(5000)) return HTTPRequestTimeout;   /* serial-bus mode */
            unsigned used = strlen(m.pending_keys);
            for (const char *k = keys; *k && used + 1 < sizeof m.pending_keys; k++) {
                char c = *k;
                if (c == '\n' || c == '|') c = '\r';
                else if (c >= 'a' && c <= 'z') c = char(c - 32);
                m.pending_keys[used++] = c;
            }
            m.pending_keys[used] = 0;
            emu_resume();
            text = "{\"accepted\":1}\n";
        } else if (!strcmp(path, "/stream")) {
            /* The data streams: counters (docs/STREAMS.md; started with /v1/streams). */
            const StreamStats &s = stream_stats;
            text.Format("{\"running\":[%u,%u,%u],\"frames\":%u,\"skipped\":%u,\"repeated\":%u,\"packets\":%u,\"failed\":%u,\"sound\":%u,\"sound_lost\":%u,\"palettes\":%u,\"queue_max\":%u,\"frame_us\":%u,\"frame_us_max\":%u,\"pack_us_max\":%u}\n",
                        unsigned(stream_running(0)), unsigned(stream_running(1)), unsigned(stream_running(2)), s.frames, s.skipped, s.repeated, s.packets, s.failed, s.sound, s.sound_lost, s.palettes, s.queue_max,
                        s.frames ? unsigned(s.frame_us / s.frames) : 0u, s.frame_us_max, s.pack_us_max);
        } else if (!strcmp(path, "/tcp")) {
            unsigned n[14]; ucinet_count(n);
            for (unsigned v : n) { CString t; t.Format("%u ", v); text.Append(t); }
            CString t; t.Format("open %u opening %u cut %u\n", ucinet_stat.open, ucinet_stat.opening, ucinet_stat.cut); text.Append(t);
        } else if (!strcmp(path, "/usbin")) {
            /* USB keyboard and mouse. GET: state. POST token and key=MMK1K2..K6
               (hex report) or mouse=BUTTONS,DX,DY,WHEEL: as if a device sent it.
               play=MMKKMMKK...: taps, 40 ms down and 40 ms up, played by core 0. */
            if (GetRequestMethod() == HTTPRequestMethodPost) {
                char token[40], v[40];
                if (!form_field(body, "token", token, sizeof token) || strcmp(token, RK_DIAG_TOKEN)) return HTTPBadRequest;
                if (!usb_play[0] && form_field(body, "play", usb_play, sizeof usb_play)) usb_play_pos = 0;
                else
                if (form_field(body, "key", v, sizeof v) && strlen(v) == 14) {
                    u8 b[7];
                    for (unsigned i = 0; i < 7; i++) { char h[3] = { v[i * 2], v[i * 2 + 1], 0 }; b[i] = u8(parse_num(h, 16)); }
                    usbin_key_report(USBIN_KEYBOARDS - 1, b[0], b + 1);
                } else if (form_field(body, "mouse", v, sizeof v)) {
                    int n[4] = {}; const char *p = v;
                    for (unsigned i = 0; i < 4 && *p; i++) {
                        const bool neg = *p == '-'; if (neg) p++;
                        while (*p >= '0' && *p <= '9') n[i] = n[i] * 10 + *p++ - '0';
                        if (neg) n[i] = -n[i];
                        if (*p == ',') p++;
                    }
                    usbin_mouse_report(unsigned(n[0]), n[1], n[2], n[3]);
                } else if (form_field(body, "off", v, sizeof v)) { usbin_release_all(); usbin_mouse_present(0); }
                else return HTTPBadRequest;
            }
            const u64 mx = usbin_matrix();
            text.Format("{\"keyboard\":%d,\"mouse\":%d,\"key_reports\":%u,\"mouse_reports\":%u,\"matrix\":\"%08x%08x\",\"buttons\":%u,\"active\":%u}\n",
                        CDeviceNameService::Get()->GetDevice("ukbd1", FALSE) != 0, CDeviceNameService::Get()->GetDevice("mouse1", FALSE) != 0,
                        usbin_stats.key_reports, usbin_stats.mouse_reports, unsigned(mx >> 32), unsigned(mx), usbin_mouse_buttons(), usbin_active);
        } else if (!strcmp(path, "/iectrace")) {
            *type = "text/plain";
            if (strstr(params, "slip=1")) {
                /* gap (cycles since the previous timed access), count, slipped */
                text = "";
                for (unsigned g = 0; g < 64; g++) {
                    if (!slip_gap[g][0]) continue;
                    CString l; l.Format("%u %u %u\n", g, slip_gap[g][0], slip_gap[g][1]);
                    text.Append((const char *)l);
                }
            } else if (strstr(params, "clear=1")) { iec_head = iec_count = 0; memset(slip_gap, 0, sizeof slip_gap); text = "cleared\n"; }
            else {
                const unsigned ticks_us = unsigned(pmu_hz / 1000000);
                const unsigned first = (iec_head + IEC_TRACE - iec_count) % IEC_TRACE;
                /* from=N: a page of events from the Nth oldest (default: the
                   last page). Fourth column: slip in ticks for timed accesses
                   (19.2 per us), else lateness in us. */
                unsigned per = 2000;   /* n=: events per page (the reply buffer holds ~2500) */
                if (const char *q = strstr(params, "n=")) per = parse_num(q + 2, 10);
                unsigned n = iec_count, skip = n > per ? n - per : 0;
                if (const char *f = strstr(params, "from=")) skip = parse_num(f + 5, 10);
                const unsigned end = skip + per < n ? skip + per : n;
                text = "";
                for (unsigned i = skip; i < end; i++) {
                    const IecEvent &e = iec_trace[(first + i) % IEC_TRACE];
                    CString l;
                    l.Format("%u %c %02X %d %u %u %u %u %u\n", e.clk, e.kind, e.value, e.late, e.repeat, e.sync, e.emu, e.pace, e.bus);
                    text.Append((const char *)l);
                }
            }
        } else if (!strcmp(path, "/freeze")) {
            /* Press a freezer cartridge's button (POST token=...). */
            char token[40];
            if (GetRequestMethod() != HTTPRequestMethodPost || !form_field(body, "token", token, sizeof token)
                || strcmp(token, RK_DIAG_TOKEN) || !m.running) return HTTPBadRequest;
            text.Format("{\"freeze\":%d}\n", cart_press_freeze() ? 0 : 1);
        } else if (!strcmp(path, "/reu")) {
            /* REU size. GET: {"kb":n}. POST token=...&kb=n (0 = none, 128 ...
               16384): set it (contents start over); &reset=1 also resets. */
            if (GetRequestMethod() == HTTPRequestMethodPost) {
                char token[40], kb[12], rs[4];
                if (!form_field(body, "token", token, sizeof token) || strcmp(token, RK_DIAG_TOKEN)
                    || !m.running || !form_field(body, "kb", kb, sizeof kb)) return HTTPBadRequest;
                if (!emu_pause(5000)) return HTTPRequestTimeout;
                unsigned n = 0;
                for (const char *c = kb; *c >= '0' && *c <= '9'; c++) n = n * 10 + unsigned(*c - '0');
                const int rc = reu_set_size(n);
                emu_resume();
                if (rc) return HTTPBadRequest;
                if (form_field(body, "reset", rs, sizeof rs) && rs[0] == '1') m.reset_request = true;
            }
            text.Format("{\"kb\":%u}\n", reu_get_size());
        } else if (!strcmp(path, "/iomap")) {
            /* Who uses $D420-$DFFF, and what gives way (GET). */
            c64_io_user u[24]; const int n = c64_io_map(u, 24);
            text = "[";
            for (int i = 0; i < n; i++) { CString l; l.Format("%s{\"name\":\"%s\",\"from\":\"%04X\",\"to\":\"%04X\",\"lost\":%u,\"by\":\"%s\"}", i ? "," : "", u[i].name, u[i].from, u[i].to, u[i].lost, u[i].by); text.Append(l); }
            text.Append("]\n");
        } else if (!strcmp(path, "/uci")) {
            /* Command interface: use and timing (GET). */
            text.Format("{\"enabled\":%u,\"state\":%u,\"commands\":%u,\"last\":\"%02X %02X\",\"last_us\":%u,\"max_us\":%u,\"volumes\":%u,\"usb_errors\":%u,\"net\":{\"open\":%u,\"opening\":%u,\"opened\":%u,\"failed\":%u,\"rx\":%u,\"tx\":%u,\"max_queued\":%u,\"window_updates\":%u,\"dropped\":%u,\"cut\":%u,\"cut_state\":\"%08X\"}}\n",
                        unsigned(c64_uci()), unsigned(uci.state), uci_stat.commands, uci_stat.last[0], uci_stat.last[1], uci_stat.last_us, uci_stat.max_us,
                        rk_volumes ? rk_volumes() : 0, vol_usb_errors,
                        ucinet_stat.open, ucinet_stat.opening, ucinet_stat.opened, ucinet_stat.failed, ucinet_stat.rx, ucinet_stat.tx,
                        ucinet_stat.max_queued, ucinet_stat.window_updates, ucinet_stat.dropped, ucinet_stat.cut, ucinet_stat.cut_state);
            if (strstr(params, "clear=1")) uci_stat.max_us = 0;
        } else if (!strcmp(path, "/usbtest")) {
            /* Load test. GET: counters ("overlaps" = reads still running when
               a serial transfer began). POST token=...&vol=n (0 SD, 2-5 USB,
               9 = stop) and/or &find=1 (look for USB sticks). */
            if (GetRequestMethod() == HTTPRequestMethodPost) {
                char token[40], v[4];
                if (!form_field(body, "token", token, sizeof token) || strcmp(token, RK_DIAG_TOKEN)) return HTTPBadRequest;
                if (form_field(body, "find", v, sizeof v) && v[0] == '1') usb_find_req = true;
                if (form_field(body, "regs", v, sizeof v)) reg_test();
                /* replug=times&port=HP: takes hub H's port P (from 0; a keyboard or mouse) off the bus and finds it again */
                if (form_field(body, "panic", v, sizeof v)) panic_req = true;   /* test of panic_show() */
                char rp[8];
                if (form_field(body, "replug", v, sizeof v) && form_field(body, "port", rp, sizeof rp)) {
                    char calm[4]; usb_poll_calm = !(form_field(body, "calm", calm, sizeof calm) && calm[0] == '0');
                    usb_replug_port = parse_num(rp, 16); usb_replug_done = usb_replug_missing = 0; usb_replug = parse_num(v, 10);
                }
                if (form_field(body, "tree", v, sizeof v)) {
                    if (v[0] == 's') treetest.running = false;          /* stop */
                    else if (!treetest.running && form_field(body, "to", treetest.to, sizeof treetest.to)
                             && (v[0] == 'v' || !strncmp(treetest.to, "Temp:/t", 7) || !strncmp(treetest.to, "USB0:/t", 7))
                             && (v[0] == 'd' || form_field(body, "from", treetest.from, sizeof treetest.from))) {
                        ff_notes[0] = 0; treetest.what = v[0]; treetest.running = true; treetest.why = nullptr; treetest.done = 0;
                        new TreeTask;
                    }
                }
                if (form_field(body, "vol", v, sizeof v)) {
                    memset(&usbtest, 0, sizeof usbtest);
                    usbtest_vol = v[0] == '0' || (v[0] >= '2' && v[0] <= '5') ? v[0] - '0' : -1;
                }
            }
            text.Format("{\"vol\":%d,\"volumes\":%u,\"reads_32k\":%u,\"errors\":%u,\"overlaps\":%u,\"max_us\":%u}\n",
                        int(usbtest_vol), rk_volumes ? rk_volumes() : 0, usbtest.reads, usbtest.errors, usbtest.overlaps, usbtest.max_us);
            {
                CString t;
                t.Format("watch: rounds %u changes %u errors %u max_us %u scan_ms %u\n", usbwatch.rounds, usbwatch.changes, usbwatch.errors, usbwatch.max_us, usbwatch.scan_ms);
                text.Append(t);
                t.Format("replug: left %u done %u missing %u busy %u forced %u\n", usb_replug, usb_replug_done, usb_replug_missing, usb_cancel_busy, usb_cancel_forced);
                text.Append(t);
                t.Format("polls: calm %u errors %u stops %u\n", unsigned(usb_poll_calm), usb_poll_errors, usb_poll_stops);
                text.Append(t);
                {
                    static char tail[1500];
                    { logtail.last(tail, sizeof tail); text.Append("log (last):\n"); text.Append(tail); text.Append("\nlog end\n"); }
                }
                t.Format("store: done %u refused %u failed %u max_us %u\n", vol_store.done, vol_store.refused, vol_store.failed, vol_store.max_us);
                text.Append(t);
                t.Format("sd: errors %u helped %u gave_up %u last sector %u count %u write %u\n", vol_retry.errors, vol_retry.helped, vol_retry.gave_up, vol_retry.sector, vol_retry.count, vol_retry.write);
                text.Append(t);
                t.Format("tree: running %u files %u folders %u of %u KB, done %u KB, %u ms, last error %u: %s at %s\n", unsigned(treetest.running), treetest.t.files, treetest.t.folders, unsigned(treetest.t.bytes / 1024), unsigned(treetest.done / 1024), treetest.ms, unsigned(tree_last_error), treetest.why ? treetest.why : "ok", tree_where());
                text.Append(t);
                t.Format("regs: checks %u wrong %u\n", regtest.checks, regtest.wrong);
                text.Append(t);
                text.Append(ff_notes);
                char n[29]; unsigned l = 0;
                for (unsigned i = 8; i < 36; i++) n[l++] = umsd_inquiry[i] >= 32 && umsd_inquiry[i] < 127 && umsd_inquiry[i] != '"' && umsd_inquiry[i] != '<' ? char(umsd_inquiry[i]) : ' ';
                n[l] = 0;
                t.Format("last stick: '%s' type %02X, last error %X/%02X/%02X, waiting %u asked %u ready %u gave up %u\n", n, umsd_inquiry[0],
                         umsd_sense[2] & 15, umsd_sense[12], umsd_sense[13], umsd_stat.waiting, umsd_stat.asked, umsd_stat.ready, umsd_stat.gave_up);
                text.Append(t);
                for (unsigned hb = 0; hb < 4; hb++) {
                    u16 fx = 0, st = 0, ch = 0;
                    const unsigned n = usb_watch_port(hb, 99, &fx, &st, &ch);
                    if (!n) continue;
                    t.Format("hub %u fixed %02X ports", hb + 1, fx); text.Append(t);
                    for (unsigned p = 0; p < n; p++) { usb_watch_port(hb, p, &fx, &st, &ch); t.Format(" %04X/%04X", st, ch); text.Append(t); }
                    text.Append("\n");
                }
            }
            for (int i = 0; i < 4; i++) if (usb_mount[i] >= 0) {
                const vol_format &f = usb_format[i];
                CString t;
                t.Format("USB%d: mount %d, signature %u, gpt %u\n", i, usb_mount[i], f.signature, f.gpt);
                text.Append(t);
                for (int j = 0; j < 4; j++) if (f.type[j] || f.oem[j][0]) {
                    t.Format("  partition %d type %02X start %u oem '%s' fs '%s'\n", j, f.type[j], f.start[j], f.oem[j], f.fat32[j]);
                    text.Append(t);
                }
            }
        } else if (!strcmp(path, "/bootlog")) {
            boot_log(&text);               /* progress marks of the last hand-overs */
        } else if (!strcmp(path, "/audio")) {
            /* HDMI audio: renderer statistics (GET). */
            audio_stats as; audio_get_stats(&as);
            if (m.sound && strstr(params, "follow=")) m.sound->follow = !strstr(params, "follow=0");
            if (m.sound && strstr(params, "flip=1")) m.sound->flip();
            const u64 per_us = pmu_hz / 1000000;
            text.Format("{\"running\":%u,\"frames\":%llu,\"stalls\":%u,\"resyncs\":%u,\"lag_us\":%u,\"dropped\":%u,"
                        "\"chunks\":%llu,\"chunk_us_avg\":%llu,\"chunk_us_max\":%llu,\"chunk_ms\":8,\"sampler\":%u,\"late\":%u,\"gap_max_us\":%llu,\"serial_chunks\":%u,\"serial_ms\":%llu,\"late_writes\":%u,\"refills\":%u,\"period_ns\":%llu,\"off_us\":\"%d %d\",\"uncached\":%u,\"flips\":%u}\n",
                        unsigned(m.sound != nullptr && m.sound->IsActive()), as.frames, as.stalls, as.resyncs, as.lag_us, aq_dropped,
                        snd_chunks, snd_chunks ? snd_ticks / snd_chunks / per_us : 0, snd_ticks_max / per_us, unsigned(c64_sampler()),
                        snd_late, snd_gap_max / per_us, snd_iec, iec_parked / (pmu_hz / 1000), as.late_writes, as.refills, m.sound ? m.sound->period_ns() : 0ull,
                        m.sound ? int(m.sound->off_min * 10 / 192) : 0, m.sound ? int(m.sound->off_max * 10 / 192) : 0, unsigned(m.sound && m.sound->uncached), m.sound ? m.sound->flips : 0u);
            if (strstr(params, "clear=1")) { snd_late = snd_iec = 0; snd_gap_max = iec_parked = 0; snd_ticks = snd_chunks = snd_ticks_max = 0; }
        } else if (!strcmp(path, "/turbo")) {
            /* Turbo CPU. GET: the setting and the speed reached lately (0.1 MHz).
               POST token=... with n=1..64 (1 = normal), mode=0..4 (TURBO_*)
               and/or badline=0|1. Core 2 picks it up at the next instruction. */
            if (GetRequestMethod() == HTTPRequestMethodPost) {
                char token[40], nb[4];
                if (!form_field(body, "token", token, sizeof token) || strcmp(token, RK_DIAG_TOKEN)
                    || !m.running) return HTTPBadRequest;
                if (form_field(body, "n", nb, sizeof nb)) {
                    int v = 0;
                    for (const char *q = nb; *q; q++) v = *q >= '0' && *q <= '9' ? v * 10 + *q - '0' : 99;
                    if (v < 1 || v > 64) return HTTPBadRequest;
                    c64_set_turbo(unsigned(v));
                }
                if (form_field(body, "mode", nb, sizeof nb)) c64_set_turbo_mode(nb[0] - '0');
                if (form_field(body, "badline", nb, sizeof nb)) c64_set_badline(nb[0] == '1');
                full_barrier();
            }
            text.Format("{\"turbo\":%u,\"active\":%u,\"mode\":%d,\"badline\":%u,\"mhz_x10\":%u,\"events\":%u,\"late\":[", c64_get_turbo(), unsigned(c64_turbo_active()), c64_get_turbo_mode(), unsigned(c64_get_badline()), c64_turbo_x10(), c64_turbo_events);
            for (unsigned i = c64_turbo_events > 16 ? c64_turbo_events - 16 : 0, e = c64_turbo_events, f = 1; i != e; i++, f = 0) {
                const c64_turbo_event &v = c64_turbo_log[i & 15];
                CString t; t.Format("%s\"%llu ms: %d us late, $%04X, limit %u\"", f ? "" : ",", (unsigned long long)(v.clk / (c64_hz / 1000)), v.late_us, v.pc, v.cap); text.Append(t);
            }
            text.Append("],\"palette\":\"");      /* the 16 colours now, RRGGBB */
            for (unsigned i = 0; i < 16; i++) { CString t; t.Format("%s%06X", i ? " " : "", unsigned(c64_palette_rgb[i] & 0xffffff)); text.Append(t); }
            text.Append("\"}\n");
        } else if (!strcmp(path, "/roms")) {
            /* ROMs. GET: the C64's own (read at start) and those in use, as
               CRC-32s. POST token=...&slot=0..3 (KERNAL, BASIC, characters,
               1541)&src= empty (ROM Set), C64 or a file on the SD card; slot=8 or
               9: copy the ROM of the real drive with that number. */
            char err[64] = "";
            if (GetRequestMethod() == HTTPRequestMethodPost) {
                char token[40], slot[4], src[128] = "";
                if (!form_field(body, "token", token, sizeof token) || strcmp(token, RK_DIAG_TOKEN)
                    || !m.running || !m.set_rom || !form_field(body, "slot", slot, sizeof slot) || slot[0] < '0' || (slot[0] > '4' && slot[0] < '8')) return HTTPBadRequest;
                form_field(body, "src", src, sizeof src);
                if (!emu_pause(5000)) return HTTPRequestTimeout;
                if (!m.set_rom(m.sid2_kernel, slot[0] - '0', src, err, sizeof err)) err[0] = 0;
                emu_resume();
            }
            text.Format("{\"own_ok\":\"%d %d %d\",\"own_crc\":\"%08X %08X %08X\",\"own_char\":\"%s\",\"char_tries\":%u,\"rereads\":%u,\"unsteady\":%u,\"used_crc\":\"%08X %08X %08X\",\"error\":\"%s\"}\n",
                        own_rom_ok[0], own_rom_ok[1], own_rom_ok[2],
                        crc_of(own_rom_data[0], 8192), crc_of(own_rom_data[1], 8192), crc_of(own_rom_data[2], 4096), own_char_how, own_char_tries, own_rereads, own_unsteady,
                        crc_of(c64_rom(0), 8192), crc_of(c64_rom(1), 8192), crc_of(c64_rom(2), 4096), err);
            if (const char *q = strstr(params, "diff=")) {
                /* ?diff=slot: where the C64's own ROM differs from the one in use */
                const unsigned sl = unsigned(q[5] - '0') % 3;
                unsigned nd = 0;
                for (unsigned i = 0; i < rom_sizes[sl]; i++) if (own_rom_data[sl][i] != c64_rom(int(sl))[i] && nd++ < 48) {
                    CString d; d.Format("%04X:%02X/%02X ", i, own_rom_data[sl][i], c64_rom(int(sl))[i]); text.Append(d);
                }
                CString d; d.Format("\n%u differ\n", nd); text.Append(d);
            }
        } else if (!strcmp(path, "/sid2")) {
            /* Second real SID. GET: its address. POST token=...&n=0..3 (none,
               $D420, $D500, $DE00; until the next start): also tests it,
               "found": 1 = a chip of its own, 2 = only SID 1, 0 = nothing. */
            int found = -1;
            if (GetRequestMethod() == HTTPRequestMethodPost) {
                char token[40], nb[4];
                if (!form_field(body, "token", token, sizeof token) || strcmp(token, RK_DIAG_TOKEN)
                    || !m.running || !m.sid2 || !form_field(body, "n", nb, sizeof nb) || nb[0] < '0' || nb[0] > '3') return HTTPBadRequest;
                if (!emu_pause(5000)) return HTTPRequestTimeout;
                found = m.sid2(m.sid2_kernel, nb[0] - '0');
                emu_resume();
            }
            text.Format("{\"sid2\":\"%04X\",\"found\":%d}\n", c64_sid2(), found);
        } else if (!strcmp(path, "/sids")) {
            /* Emulated SIDs. GET: which SID (number + 1) answers in each
               32-byte block of $D400-$D7FF and $DE00-$DFFF. POST token=...&
               a=SID 2's address (hex, 0 = none)&s=split 0-7: until the next
               start, both 8580, at 0 dB, panned. */
            if (GetRequestMethod() == HTTPRequestMethodPost) {
                char token[40], a[8], sp[4];
                if (!form_field(body, "token", token, sizeof token) || strcmp(token, RK_DIAG_TOKEN)
                    || !form_field(body, "a", a, sizeof a) || !form_field(body, "s", sp, sizeof sp)) return HTTPBadRequest;
                const unsigned addr = parse_num(a, 16);
                xsid_set(u16(addr), parse_num(sp, 10), true);
                xsid_set_model(1, 1);
                audio_set_group(0, 1, 24, addr ? 3 : 5); audio_set_group(1, 1, 24, addr ? 7 : 5);
            }
            text.Append("{\"sids\":\"");
            for (unsigned b = 0; b < 48; b++) { CString d; d.Format("%u", xsid_block[b]); text.Append(d); }
            CString d; d.Format("\",\"mapped\":%u}\n", unsigned(xsid_mapped)); text.Append(d);
        } else if (!strcmp(path, "/reset")) {
            char token[40];
            if (GetRequestMethod() != HTTPRequestMethodPost || !form_field(body, "token", token, sizeof token)
                || strcmp(token, RK_DIAG_TOKEN) || !m.running) return HTTPBadRequest;
            m.reset_request = true;           /* core 2 resets (and clears typed keys) */
            text = "{\"reset\":1}\n";
        } else if (!strcmp(path, "/frame")) {
            /* Current picture: 768x272 palette indices, two pixels per byte
               (high nibble first). For comparing against reference images. */
            const unsigned bytes = C64_FB_WIDTH * C64_FB_HEIGHT / 2;
            if (bytes > *length) return HTTPInternalServerError;
            for (unsigned y = 0, o = 0; y < C64_FB_HEIGHT; y++)
                for (unsigned x = 0; x < C64_FB_WIDTH; x += 2)
                    buffer[o++] = u8((c64_framebuffer[y][x] & 15) << 4 | (c64_framebuffer[y][x + 1] & 15));
            *length = bytes;
            *type = "application/octet-stream";
            return HTTPOK;
#ifdef RK_MC
        } else if (!strcmp(path, "/capture")) {
            /* Drawing capture for tools/draw-replay. POST token, frames=N
               arms one (records at the next vertical blank, about N
               frames); GET reports its state. */
            if (GetRequestMethod() == HTTPRequestMethodPost) {
                char token[40], fr[12];
                if (!form_field(body, "token", token, sizeof token) || strcmp(token, RK_DIAG_TOKEN)
                    || rk_cap_state == 1 || rk_cap_state == 2) return HTTPBadRequest;
                unsigned frames = form_field(body, "frames", fr, sizeof fr) ? unsigned(parse_num(fr, 10)) : 50;
                if (frames < 2) frames = 2;
                if (frames > 150) frames = 150;
                const u32 slots = frames * 21500u, lines = frames * C64_FB_HEIGHT;
                if (slots > rk_cap_max_slots) {
                    delete[] rk_cap_slots_raw; rk_cap_slots_raw = nullptr; rk_cap_slots = nullptr; rk_cap_max_slots = 0;
                    u8 *b = new u8[size_t(slots) * 32 + 64];
                    if (!b) return HTTPInternalServerError;
                    rk_cap_slots = (void *)(((uintptr) b + 63) & ~uintptr(63));
                    rk_cap_slots_raw = b;
                    rk_cap_max_slots = slots;
                }
                if (lines > rk_cap_max_lines) {
                    delete[] rk_cap_hash; rk_cap_max_lines = 0;
                    rk_cap_hash = new u64[lines];
                    if (!rk_cap_hash) return HTTPInternalServerError;
                    rk_cap_max_lines = lines;
                }
                rk_cap_nslots = rk_cap_nlines = 0;
                __sync_synchronize();
                rk_cap_state = 1;
            }
            text.Format("{\"state\":%d,\"slots\":%u,\"lines\":%u,\"bytes\":%u}\n", int(rk_cap_state),
                        rk_cap_nslots, rk_cap_nlines,
                        rk_cap_state == 3 ? 512u + rk_cap_nslots * 32u + rk_cap_nlines * 8u : 0u);
        } else if (!strcmp(path, "/capdata")) {
            /* The finished capture as one blob, in pieces: /capdata?o=OFFSET */
            if (__atomic_load_n(&rk_cap_state, __ATOMIC_ACQUIRE) != 3) return HTTPBadRequest;
            const char *po = strstr(params, "o=");
            const unsigned o = po ? unsigned(parse_num(po + 2, 10)) : 0;
            const unsigned s_end = 512u + rk_cap_nslots * 32u, total = s_end + rk_cap_nlines * 8u;
            if (o > total) return HTTPBadRequest;
            unsigned n = total - o;
            if (n > *length) n = *length;
            for (unsigned i = 0; i < n; ) {
                const unsigned at = o + i;
                const u8 *src; unsigned avail;
                if (at < 512) { src = rk_cap_hdr + at; avail = 512 - at; }
                else if (at < s_end) { src = (const u8 *)rk_cap_slots + (at - 512); avail = s_end - at; }
                else { src = (const u8 *)rk_cap_hash + (at - s_end); avail = total - at; }
                if (avail > n - i) avail = n - i;
                memcpy(buffer + i, src, avail);
                i += avail;
            }
            *length = n;
            *type = "application/octet-stream";
            return HTTPOK;
#endif
        } else if (!strcmp(path, "/wlog")) {
            /* Debug write log, newest last: /wlog?n=COUNT (max 2500).
               Lines: clock pc addr value mapping($01 lines) repeats.
               addr FF48/FE43 with pc = an interrupt entered the KERNAL. */
            const char *pn = strstr(params, "n=");
            unsigned n = pn ? unsigned(parse_num(pn + 2, 10)) : 400;
            if (n > 2500) n = 2500;
            const char *bn = strstr(params, "back=");   /* leave out the newest ones */
            u32 head = c64_wlog_head;
            if (bn) { const u32 b = parse_num(bn + 5, 10); if (b < head) head -= b; }
            if (n > head) n = head;
            uint16_t ph[64];
            c64_pc_history(ph);
            text.Format("clock %llu  entries %u\npc history (oldest first):\n", (unsigned long long)c64_clock(), head);
            for (unsigned i = 0; i < 64; i++) { CString e; e.Format("%04X%s", unsigned(ph[i]), (i % 16) == 15 ? "\n" : " "); text.Append(e); }
            text.Append("clock pc addr val map count\n");
            for (u32 i = head - n; i != head; i++) {
                const c64_wlog_ent &e = c64_wlog[i & (C64_WLOG - 1)];
                CString l; l.Format("%llu %04X %04X %02X %u %u\n", (unsigned long long)e.clk, unsigned(e.pc),
                                    unsigned(e.addr), unsigned(e.val), unsigned(e.port), unsigned(e.count));
                text.Append(l);
            }
        } else if (!strcmp(path, "/cpu")) {
            /* JAM diagnostics: where the CPU halted and what ran before. */
            const c64_stats *st = c64_get_stats();
            text.Format("jammed %u  jam_pc %04X  jam_clk %llu\nhistory (oldest first):\n",
                        unsigned(st->jammed), unsigned(st->jam_pc), (unsigned long long)st->jam_clk);
            {
                CString e; e.Format("(real CIAs off at start: %u tries, %u failed, CRA %02X %02X, irq %u)\n",
                                    cia_off_tries, cia_off_bad, cia_off_seen[0], cia_off_seen[1], cia_off_irq);
                text.Append(e);
            }
            for (unsigned i = 0; i < 64; i++) {
                CString e; e.Format("%04X%s", unsigned(st->jam_history[i]), (i % 16) == 15 ? "\n" : " ");
                text.Append(e);
            }
            *type = "text/plain";
        } else if (!strcmp(path, "/mem")) {
            /* Emulated RAM, read-only: /mem?a=C000&n=256 (hex address, max 4096 bytes). */
            const char *pa = strstr(params, "a="), *pn = strstr(params, "n=");
            unsigned a = pa ? unsigned(parse_num(pa + 2, 16)) & 0xffff : 0;
            unsigned n = pn ? unsigned(parse_num(pn + 2, 10)) : 256;
            if (n > 4096) n = 4096;
            const u8 *ram = c64_ram();
            unsigned mask = 0xffff;
            if (strstr(params, "drive=1")) { ram = drive_ram(&mask); mask--; }   /* the emulated drive's RAM */
            text = "";
            for (unsigned i = 0; i < n; i += 16) {
                CString line; line.Format("%04X:", (a + i) & mask);
                for (unsigned j = i; j < i + 16 && j < n; j++) {
                    CString e; e.Format(" %02X", ram[(a + j) & mask]); line.Append(e);
                }
                line.Append("\n");
                text.Append(line);
            }
            *type = "text/plain";
        } else if (!strcmp(path, "/bustest")) {
            /* Read one real register many times; count reads that differ from
               the usual value. POST token; ?n=reads&a=hex address (default DD02). */
            char token[40];
            if (GetRequestMethod() != HTTPRequestMethodPost || !form_field(body, "token", token, sizeof token)
                || strcmp(token, RK_DIAG_TOKEN) || !m.running) return HTTPBadRequest;
            const char *pa = strstr(params, "a="), *pn = strstr(params, "n=");
            const u16 a = pa ? u16(parse_num(pa + 2, 16)) : 0xdd02;
            unsigned n = pn ? unsigned(parse_num(pn + 2, 10)) : 100000;
            if (n > 2000000) n = 2000000;
            if (!emu_pause(5000)) return HTTPRequestTimeout;
            bool break_out = false;
            if (strstr(params, "w=1")) {
                /* Write-verify: write a changing value, read it back at once.
                   Only for a register that reads back what was written and
                   drives nothing (default use: DD03, user port direction). */
                unsigned bad = 0, shown = 0; CString list;
                const u64 t0 = pmu();
                bus_crit_enter();
                bus_quiet_on(~0ull);
                const u8 orig = rad_peek(a);
                for (unsigned i = 0; i < n; i++) {
                    const u8 v = u8(i * 0x5b + (i >> 8));
                    rad_poke(a, v);
                    const u8 r = rad_peek(a);
                    if (r != v) {
                        bad++;
                        if (shown < 16) { CString e; e.Format("%s\"%02X>%02X\"", shown ? "," : "", v, r); list.Append(e); shown++; }
                    }
                    if ((i & 1023) == 1023) { rad_poke(a, orig); bus_quiet_off(); bus_crit_leave(); bus_crit_enter(); bus_quiet_on(~0ull); }
                }
                rad_poke(a, orig);
                bus_quiet_off();
                bus_crit_leave();
                const u64 us = (pmu() - t0) * 1000000 / pmu_hz;
                text.Format("{\"addr\":\"%04X\",\"writes\":%u,\"us\":%llu,\"bad\":%u,\"examples\":[%s]}\n", unsigned(a), n, (unsigned long long)us, bad, (const char *)list);
                break_out = true;
            }
            unsigned hist[256]; memset(hist, 0, sizeof hist);
            const u64 t0 = pmu();
            for (unsigned done = 0; done < n && !break_out; ) {
                const unsigned chunk = n - done < 2000 ? n - done : 2000;
                bus_crit_enter();
                bus_quiet_on(~0ull);
                for (unsigned i = 0; i < chunk; i++) hist[rad_peek(a)]++;
                bus_quiet_off();
                bus_crit_leave();
                done += chunk;
            }
if (!break_out) {
            const u64 us = (pmu() - t0) * 1000000 / pmu_hz;
            unsigned best = 0;
            for (unsigned v = 1; v < 256; v++) if (hist[v] > hist[best]) best = v;
            text.Format("{\"addr\":\"%04X\",\"reads\":%u,\"us\":%llu,\"value\":\"%02X\",\"bad\":%u,\"core1\":%u,\"bad_values\":{",
                        unsigned(a), n, (unsigned long long)us, best, n - hist[best], unsigned(core1_state == 1));
            bool first = true;
            for (unsigned v = 0; v < 256; v++) if (v != best && hist[v]) {
                CString e; e.Format("%s\"%02X\":%u", first ? "" : ",", v, hist[v]); text.Append(e); first = false;
            }
            text.Append("}}\n");
            }
            emu_resume();
        } else if (!strcmp(path, "/nvic")) {
            /* The picture on the C64's own VIC-II too: ?on=0|1, ?delay=cycles; POST token. */
            char token[40];
            if (GetRequestMethod() != HTTPRequestMethodPost || !form_field(body, "token", token, sizeof token)
                || strcmp(token, RK_DIAG_TOKEN) || !m.running) return HTTPBadRequest;
            bool ok = true;
            if (const char *q = strstr(params, "lead=")) nv_lead = parse_num(q + 5, 10) & 255;
            if (const char *q = strstr(params, "step=")) c64_serial_step = parse_num(q + 5, 10) & 63;
            if (const char *q = strstr(params, "gate=")) nv_gate = q[5] == '1';
            if (const char *q = strstr(params, "off=")) nv_off = q[4] == 'm' ? -int(parse_num(q + 5, 10) & 7) : int(parse_num(q + 4, 10) & 7);   /* off=m1: one earlier */
            if (const char *q = strstr(params, "lim=")) rad_nv_limit = parse_num(q + 4, 10);
            char which[80] = ""; unsigned wrong = 0;
            if (strstr(params, "chk=1") && nv_running) wrong = nv_check(which, sizeof which);
            if (const char *q = strstr(params, "delay=")) (drive_enabled ? nv_delay_drive : nv_delay_plain) = parse_num(q + 6, 10) & 0x3fff;
            if (const char *q = strstr(params, "on=")) {
                if (!emu_pause(5000)) return HTTPRequestTimeout;
                nv_want = q[3] == '1';
                ok = nv_set(nv_want);
                emu_resume();
            }
            if (strstr(params, "ram=1") && nv_running) {      /* is the real RAM right? */
                if (!emu_pause(5000)) return HTTPRequestTimeout;
                CString found; nv_ram_check(found);
                emu_resume();
                *type = "application/json"; text = found;
            } else if (strstr(params, "late=")) {             /* late=0: count from now on */
                text.Format("while BA was low: %u, beginnings put right: %u\n", rad_nv_ba, rad_nv_early); if (strstr(params, "late=0")) rad_nv_ba = rad_nv_early = 0;
                for (unsigned i = 0; i < 0x42; i++) if (nv_reg_n[i]) { CString e; e.Format("%s%02X %u %u\n", i < 0x40 ? "D0" : i == 0x40 ? "colour " : "RAM ", i, nv_reg_n[i], nv_reg_late[i]); text.Append(e); }
                for (unsigned i = 0; i < 32; i++) { const auto &l = nv_late_log[i]; if (!l.a) continue; const unsigned pl = c64_ntsc ? 65 : 63; CString e; e.Format("late %04X line %u cycle %u q %u rep %u ba %u\n", l.a, l.cyc / pl, l.cyc % pl, l.q, l.rep, l.ba); text.Append(e); }
                if (strstr(params, "late=0")) { memset(nv_reg_n, 0, sizeof nv_reg_n); memset(nv_reg_late, 0, sizeof nv_reg_late); memset(nv_late_log, 0, sizeof nv_late_log); nv_lates = 0; }
                *type = "text/plain";
            } else {
            CString odd;
            for (unsigned i = 0; i < 16; i++) { CString e; e.Format("%08x ", nv_odd[i]); odd.Append(e); }
            CString moved;
            if (const char *q = strstr(params, "hold=")) {
                /* Test: what delays core 3? bit 0: core 0 stands still, bit 1: core 2 does not read the lines. */
                const unsigned what = parse_num(q + 5, 10);
                if (what & 2) nv_nolines = 1;
                if (what & 1) EnterCritical(FIQ_LEVEL);
                const u32 m0 = nv_moved; const u64 p0 = nv_st.pushed, t0 = pmu();
                if (what & 1) while (pmu() - t0 < pmu_hz * 3 / 2) { }
                else CTimer::SimpleMsDelay(1500);
                const u32 m1 = nv_moved; const u64 p1 = nv_st.pushed;
                if (what & 1) LeaveCritical();
                nv_nolines = 0;
                wrong = m1 - m0;
                CString e; e.Format("held %u: moved %u of %llu", what, m1 - m0, (unsigned long long)(p1 - p0));
                strncpy(which, e, sizeof which - 1);
            }
            for (unsigned i = 0; i < 16; i++) { CString e; e.Format("%u ", nv_moved_lines[i]); moved.Append(e); }
            text.Format("{\"ok\":%u,\"on\":%d,\"running\":%d,\"delay\":%u,\"pushed\":%llu,\"written\":%llu,\"dropped\":%llu,\"scrubbed\":%llu,\"late\":%llu,\"late_max_us\":%llu,\"repeats\":%llu,\"aligns\":%u,\"align_bad\":%u,\"err_cycles\":%d,\"blanked\":%u,\"tracks\":[%u,%u,%u,%u],\"addr_late\":%u,\"too_short\":%u,\"where\":[%u,%u],\"nv_us\":%u,\"idle_us\":%u,\"now_us\":%u,\"odd\":\"%s\",\"cycles\":[%u,%u,%u,%u,%u,%u,%u,%u],\"moved\":%u,\"when\":[%u,%u,%u,%u,%u,%u,%u,%u],\"lines\":\"%s\",\"phase\":%d,\"drift\":%d,\"wrong\":%u,\"which\":\"%s\"}\n",
                        unsigned(ok), rk_nv_on, nv_running, nv_delay, (unsigned long long)nv_st.pushed, (unsigned long long)nv_st.written, (unsigned long long)nv_st.dropped,
                        (unsigned long long)nv_st.scrubbed, (unsigned long long)nv_st.late, (unsigned long long)(nv_st.late_max * 1000000 / pmu_hz), (unsigned long long)nv_st.repeats,
                        nv_st.aligns, nv_st.align_bad, int(nv_st.err_last * s64(c64_hz) / s64(pmu_hz)), nv_st.blanked, nv_tracks[0], nv_tracks[1], nv_tracks[2], nv_tracks[3], rad_nv_late, rad_nv_short, rad_nv_where[0], rad_nv_where[1], unsigned(nv_busy * 1000000 / pmu_hz), unsigned(drive_idle_ticks * 1000000 / pmu_hz), unsigned(pmu() * 1000000 / pmu_hz), (const char *)odd, nv_cycles[0], nv_cycles[1], nv_cycles[2], nv_cycles[3], nv_cycles[4], nv_cycles[5], nv_cycles[6], nv_cycles[7], nv_moved, nv_when[0], nv_when[1], nv_when[2], nv_when[3], nv_when[4], nv_when[5], nv_when[6], nv_when[7], (const char *)moved, nv_phase, int(nv_drift), wrong, which);
            nv_st.late_max = 0;
            }
        } else if (!strcmp(path, "/victest")) {
            /* The C64's own VIC-II: ?on=0|1|2 display off, on, on with 8
               sprites; ?rounds=N, each of 4 KB written and checked; ?run=1 one byte
               per bus cycle; ?show=1 the emulated picture's memory and
               registers go to it, and it stays on. POST token. */
            char token[40];
            if (GetRequestMethod() != HTTPRequestMethodPost || !form_field(body, "token", token, sizeof token)
                || strcmp(token, RK_DIAG_TOKEN) || !m.running) return HTTPBadRequest;
            auto arg = [&](const char *k, unsigned d) { const char *p = strstr(params, k); return p ? unsigned(parse_num(p + strlen(k), 10)) : d; };
            const unsigned on = arg("on=", 0), run = arg("run=", 0), show = arg("show=", 0);
            unsigned rounds = arg("rounds=", 0); if (rounds > 400) rounds = 400;
            if (!emu_pause(5000)) return HTTPRequestTimeout;
            static u8 buf[4096]; u32 hist[8] = { 0 };
            unsigned bad = 0, misread = 0, stray = 0, shown = 0; CString list;
            /* No CString while interrupts are masked: Circle's heap stops the kernel then. */
            struct Miss { u16 a, ns; u8 want, got; } miss[12];
            static u16 ns_of[4096]; memset(ns_of, 0, sizeof ns_of);
            const unsigned min_ns = arg("min=", 0); u32 repeats = 0;
            u64 wt = 0;
            auto quiet = [&](bool q) { if (q) { bus_crit_enter(); bus_quiet_on(~0ull); } else { bus_quiet_off(); bus_crit_leave(); } };
            auto put = [&](u16 a, const u8 *d, unsigned n, bool fast) {
                for (unsigned i = 0; i < n; i += 256) {
                    const unsigned k = n - i < 256 ? n - i : 256;
                    quiet(true); const u64 t = pmu();
                    if (fast) repeats += rad_poke_run(u16(a + i), d + i, k, 1, hist, ns_of + (i & 4095), min_ns);
                    else for (unsigned j = 0; j < k; j++) rad_poke(u16(a + i + j), d[i + j]);
                    wt += pmu() - t; quiet(false);
                }
            };
            auto check = [&](u16 a, const u8 *d, unsigned n, unsigned &count) {
                for (unsigned i = 0; i < n; i++) {
                    if (!(i & 255)) quiet(true);
                    u8 r = rad_peek(u16(a + i));
                    if (r != d[i]) {
                        const u8 r2 = rad_peek(u16(a + i)), r3 = rad_peek(u16(a + i));
                        if (r2 == d[i] && r3 == d[i]) misread++;
                        else { count++; if (shown < 12) miss[shown++] = { u16(a + i), ns_of[i & 4095], d[i], r2 }; }
                    }
                    if ((i & 255) == 255 || i == n - 1) quiet(false);
                }
            };
            auto bw = [&](u16 a, u8 v) { bus_crit_enter(); rad_poke(a, v); bus_crit_leave(); };
            auto blank = [&]() { for (unsigned t = 0; t < 2; t++) { bw(0xd01a, 0x00); bw(0xd015, 0x00); bw(0xd011, 0x0b); CTimer::SimpleMsDelay(45); } };
            blank();
            static u8 guard[4096];
            for (unsigned i = 0; i < 4096; i++) guard[i] = u8(i * 7 + (i >> 8) * 13 + 1);
            if (rounds) for (unsigned b = 0x8000; b < 0xa000; b += 4096) put(u16(b), guard, 4096, false);
            const u8 *ram = c64_ram();
            const u8 bank = u8(~(cia2_pra | ~cia2_ddra)) & 3;
            if (show) {
                put(u16(bank << 14), ram + (bank << 14), 16384, run);
                for (unsigned i = 0; i < 1000; i++) buf[i] = mem_color_ram_vicii[i];
                put(0xd800, buf, 1000, false);
            }
            if (on || show) {
                if (show) for (unsigned r = 0; r < 0x2f; r++) if (r != 0x11 && r != 0x19 && r != 0x1a && r != 0x12) bw(u16(0xd000 + r), c64_vic_reg(r));
                bw(0xd011, show ? c64_vic_reg(0x11) & 0x7f : 0x1b);
                if (on == 2) { for (unsigned i = 0; i < 16; i += 2) { bw(u16(0xd000 + i), u8(30 + i * 14)); bw(u16(0xd001 + i), u8(50 + i * 12)); } bw(0xd017, 0xff); bw(0xd015, 0xff); }
                CTimer::SimpleMsDelay(45);
            }
            wt = 0; memset(hist, 0, sizeof hist);
            for (unsigned r = 0; r < rounds; r++) {
                for (unsigned i = 0; i < 4096; i++) buf[i] = u8((i + r) * 0x5b + (i >> 8) * 3 + r * 17);
                put(0xc000, buf, 4096, run);
                check(0xc000, buf, 4096, bad);
            }
            if (rounds) for (unsigned b = 0x8000; b < 0xa000; b += 4096) check(u16(b), guard, 4096, stray);
            if (!show) blank();
            for (unsigned i = 0; i < shown; i++) { CString e; e.Format("%s\"%04X %02X>%02X %uns\"", i ? "," : "", unsigned(miss[i].a), miss[i].want, miss[i].got, unsigned(miss[i].ns)); list.Append(e); }
            text.Format("{\"on\":%u,\"run\":%u,\"writes\":%u,\"bad\":%u,\"misread\":%u,\"stray\":%u,\"ns_per_write\":%u,\"bank\":%u,\"repeats\":%u,\"window\":[%u,%u,%u,%u,%u,%u,%u,%u],\"examples\":[%s]}\n",
                        on, run, rounds * 4096, bad, misread, stray, rounds ? unsigned(wt * 1000000000ull / pmu_hz / (rounds * 4096)) : 0, bank, repeats,
                        hist[0], hist[1], hist[2], hist[3], hist[4], hist[5], hist[6], hist[7], (const char *)list);
            emu_resume();
        } else if (!strcmp(path, "/mc")) {
            /* Second core on/off: POST token; ?core1=0 (core 0 draws) or 1. */
            char token[40];
            if (GetRequestMethod() != HTTPRequestMethodPost || !form_field(body, "token", token, sizeof token)
                || strcmp(token, RK_DIAG_TOKEN) || !m.running) return HTTPBadRequest;
#ifndef RK_MC
            return HTTPNotFound;           /* one-core build: no core 1 */
#else
            if (!emu_pause(5000)) return HTTPRequestTimeout;
            if (strstr(params, "core1=0") && core1_state == 1) {
                core1_park();
                rk_mc_set_inline(1);
            } else if (strstr(params, "core1=1") && core1_state != 1) {
                rk_mc_set_inline(1);            /* ring empty, both ends at head */
                if (core1_start()) rk_mc_set_inline(0);
            }
            emu_resume();
            InvalidateDataCacheRange((u64)&rk_core1_progress, 64);
            text.Format("{\"core1\":%u,\"progress\":\"%llX\"}\n", unsigned(core1_state == 1),
                        (unsigned long long)rk_core1_progress);
#endif
        } else if (!strcmp(path, "/cia")) {
            /* Emulated CIA model: POST token; ?model=0 (6526, old), 1 (6526A, new)
               or auto (as the C64's own chips). */
            char token[40];
            if (GetRequestMethod() != HTTPRequestMethodPost || !form_field(body, "token", token, sizeof token)
                || strcmp(token, RK_DIAG_TOKEN)) return HTTPBadRequest;
            if (strstr(params, "real=1")) c64_cia_real = true;
            else if (strstr(params, "real=0")) c64_cia_real = false;
            if (const char *a = strstr(params, "anchor=")) {
                a += 7;
                if (!strncmp(a, "off", 3)) iec_anchor_on = false;
                else { const bool neg = *a == '-'; if (neg) a++; iec_anchor_on = true; iec_anchor_tenths = int(parse_num(a, 10)) * (neg ? -1 : 1); }
            }
            /* prof=1: everything; prof=2: only in serial-bus mode */
            /* prof=3: only the loop's total time and cycle count */
            if (const char *q = strstr(params, "quiet=")) iec_quiet_ms = parse_num(q + 6, 10);
            if (const char *q = strstr(params, "held=")) iec_held_ms = parse_num(q + 5, 10);
            if (const char *q = strstr(params, "iecdraw=")) iec_draw_us = parse_num(q + 8, 10);
            if (const char *q = strstr(params, "palx=")) rk_pal_exact = q[5] != '0';
            if (const char *q = strstr(params, "ipal=")) { iec_pal_ms = parse_num(q + 5, 10); iec_pal_sent = iec_pal_us = iec_pal_wait_ms = 0; }
            if (const char *q = strstr(params, "qmode=")) quiet_mode = parse_num(q + 6, 10) & 3;
            if (const char *q = strstr(params, "pulse=")) { const unsigned ms = parse_num(q + 6, 10); if (ms >= 1 && ms <= 2000) reset_pulse_cycles = ms * (c64_hz / 1000); }
            if (const char *q = strstr(params, "resettest=")) { reset_test_res = 0; reset_test_req = q[10] == '2' ? 2 : 1; }
            if (const char *q = strstr(params, "slack=")) frame_slack = q[6] != '0';
            if (const char *q = strstr(params, "job=")) job_use = q[4] != '0';
            if (const char *q = strstr(params, "sidref=")) sid_refresh = q[7] != '0';
            if (const char *q = strstr(params, "wmin=")) rad_write_min_ns = parse_num(q + 5, 10);
            if (strstr(params, "wclear=1")) { memset(rad_write_hist, 0, sizeof rad_write_hist); memset(rad_sid_hist, 0, sizeof rad_sid_hist); rad_write_repeats = rad_sid_repeats = 0; dd00_rewrites = 0; lost_window = ~0u; dd00_bad = dd00_bad_twice = 0; }
            if (const char *q = strstr(params, "jiffy=")) jiffy_early = parse_num(q + 6, 10) & 3;
            if (const char *q = strstr(params, "ahead2=")) ahead_margin2 = parse_num(q + 7, 10);
            if (const char *q = strstr(params, "ahead=")) ahead_margin = parse_num(q + 6, 10);
            if (const char *q = strstr(params, "early=")) { const unsigned e = parse_num(q + 6, 10); if (e >= 1 && e <= 20) iec_early = e; }
            if (const char *q = strstr(params, "fbstress=")) fb_stress = parse_num(q + 9, 10);
#ifdef RK_MC
            if (strstr(params, "direct=1")) { rk_fb_invalidate = 1; rk_fb_direct = 1; }
            else if (strstr(params, "direct=0")) rk_fb_direct = 0;
            if (strstr(params, "c1stage=1")) { memset(rk_c1stage, 0, sizeof rk_c1stage); rk_c1stage_on = 1; }
            else if (strstr(params, "c1stage=0")) rk_c1stage_on = 0;
#endif
            if (strstr(params, "fbwc=")) fb_set_memtype(strstr(params, "fbwc=1") != nullptr);
            if (strstr(params, "trace=0")) iec_trace_on = false;
            else if (strstr(params, "trace=1")) iec_trace_on = true;
            if (strstr(params, "late=1")) rk_read_at_phi2_end = 1;
            else if (strstr(params, "late=0")) rk_read_at_phi2_end = 0;
            if (strstr(params, "edge=1")) edge_shift_on = true;
            else if (strstr(params, "edge=0")) edge_shift_on = false;
            if (strstr(params, "hold=1")) quiet_hold_on = true;
            else if (strstr(params, "hold=0")) quiet_hold_on = false;
            if (strstr(params, "stats=1")) iec_stats = true;
            else if (strstr(params, "stats=0")) iec_stats = false;
            if (strstr(params, "prof=1") || strstr(params, "prof=2") || strstr(params, "prof=3")) {
                c64_profile z{}; z.lite = strstr(params, "prof=3") != nullptr; prof_events_req = true; c64_prof = z; memset(rk_vprof, 0, sizeof rk_vprof); memset(rk_mprof, 0, sizeof rk_mprof); prof_waits0 = rk_mc_waits; rk_mc_wait_cycles = 0; rk_mc_wait_max = 0;
                prof_iec_only = strstr(params, "prof=2") != nullptr;
                c64_prof.on = prof_iec_only ? iec_active : 1; prof_armed = true;
            } else if (strstr(params, "prof=0")) { c64_prof.on = 0; prof_armed = false; }
            if (strstr(params, "model=")) {
                if (!emu_pause(5000)) return HTTPRequestTimeout;
                /* model=auto: back to the real chips' types */
                cia_apply_mode(strstr(params, "model=auto") ? 0 : strstr(params, "model=1") ? 2 : 1);
                emu_resume();
            }
            text.Format("{\"cia_mode\":%d,\"cia_models\":\"%d %d\",\"cia_found\":\"%d %d\",\"cia_probe\":\"%u %u %u %u / %u %u %u %u\",",
                        cia_mode, rk_cia_get_model(0), rk_cia_get_model(1), cia_found[0], cia_found[1],
                        cia_probe[0][0], cia_probe[0][1], cia_probe[0][2], cia_probe[0][3],
                        cia_probe[1][0], cia_probe[1][1], cia_probe[1][2], cia_probe[1][3]);
            { CString w; w.Format("\"writes\":\"min %u ns, repeated %u, rewritten %u, lost at %d ns, bad %u %u, by 64 ns: %u %u %u %u %u %u %u %u\",",
                rad_write_min_ns, rad_write_repeats, dd00_rewrites, int(lost_window), unsigned(dd00_bad), unsigned(dd00_bad_twice), rad_write_hist[0], rad_write_hist[1], rad_write_hist[2], rad_write_hist[3],
                rad_write_hist[4], rad_write_hist[5], rad_write_hist[6], rad_write_hist[7]);
              text.Append((const char *)w);
              w.Format("\"sid_writes\":\"repeated %u, refreshed %u, by 64 ns: %u %u %u %u %u %u %u %u\",", rad_sid_repeats, sid_refreshes, rad_sid_hist[0], rad_sid_hist[1], rad_sid_hist[2],
                rad_sid_hist[3], rad_sid_hist[4], rad_sid_hist[5], rad_sid_hist[6], rad_sid_hist[7]);
              text.Append((const char *)w); }
            { CString more; more.Format("\"ahead\":\"%u %u %u %u %u %u %u\",\"read_late\":%d,\"cia_model\":%d,\"cia_real\":%u,\"anchor\":%d,\"anchor_on\":%u,\"qmode\":%u,\"quiet_skips\":%llu,\"early\":%u,\"pulse_ms\":%u,\"resettest\":\"%05X\"}\n", ahead_margin, ahead_done, ahead_used, ahead_late + job_late, jiffy_bytes, jiffy_early, frame_slacks, rk_read_at_phi2_end, rk_cia_get_model(0), unsigned(c64_cia_real), iec_anchor_tenths, unsigned(iec_anchor_on), quiet_mode, (unsigned long long)quiet_skips, iec_early, reset_pulse_cycles / 985, reset_test_res);
              text.Append(more); }
        } else if (!strcmp(path, "/crt")) {
            /* Cartridge image. GET: what is attached. POST multipart
               control (access token) + crt: attach it and reset the C64;
               POST with ?remove=1 and only the control part: remove it. */
            if (GetRequestMethod() == HTTPRequestMethodPost) {
                if (!m.running) return HTTPBadRequest;
                const char *header; const u8 *control, *crt = nullptr, *extra;
                unsigned control_bytes, crt_bytes = 0, extra_bytes;
                if (!GetMultipartFormPart(&header, &control, &control_bytes)
                    || !rk_boot_part_header(header, "Content-Disposition: form-data; name=\"control\"")) return HTTPBadRequest;
                const unsigned token_len = strlen(RK_DIAG_TOKEN);
                if (control_bytes != token_len || memcmp(control, RK_DIAG_TOKEN, token_len)) return HTTPBadRequest;
                const bool remove = strstr(params, "remove=1") != nullptr;
                if (!remove) {
                    if (!GetMultipartFormPart(&header, &crt, &crt_bytes)
                        || !rk_boot_part_header(header, "Content-Disposition: form-data; name=\"crt\"")) return HTTPBadRequest;
                    if (crt_bytes > CART_MAX_FILE) return HTTPBadRequest;
                }
                if (GetMultipartFormPart(&header, &extra, &extra_bytes)) return HTTPBadRequest;
                char err[64] = "";
                if (!emu_pause(5000)) return HTTPRequestTimeout;
                int rc = 0;
                rc = m.cart_do ? m.cart_do(m.sid2_kernel, remove ? nullptr : crt, crt_bytes, err, sizeof err) : -1;
                emu_resume();
                if (rc) text.Format("{\"attached\":0,\"error\":\"%s\"}\n", err);
                else m.reset_request = true;  /* core 2 resets into the cartridge */
            }
            int game, exrom; unsigned lo, hi;
            cart_state(&game, &exrom, &lo, &hi);
            char name[33]; unsigned nl = 0;
            for (const char *c = cart_name(); *c && nl < sizeof name - 1; c++) name[nl++] = (*c == '"' || *c == '\\' || *c < 32) ? '?' : *c;
            name[nl] = 0;
            if (!text.GetLength()) text.Format("{\"type\":%d,\"kind\":\"%s\",\"name\":\"%s\",\"game\":%d,\"exrom\":%d,\"roml_bank\":%u,\"romh_bank\":%u,\"eeprom\":%u,\"stored\":%u,\"unstored\":%u,\"save_failed\":%u}\n",
                        cart_type(), cart_type_name(), name, game, exrom, lo, hi, cart_save_size(), m.cart_saves ? *m.cart_saves : 0, unsigned(m.cart_unsaved && cart_save_size() && *m.cart_unsaved != cart_save_serial()), unsigned(m.cart_failed && *m.cart_failed));
        } else if (!strcmp(path, "/sync")) {
            /* HDMI rate locked to the C64 (hdmisync.h). GET: its state.
               POST token=... with on=0|1 and/or aim=0..19000 (microseconds). */
            HdmiSync &hs = hdmi_sync;
            if (GetRequestMethod() == HTTPRequestMethodPost) {
                char token[40], v[8];
                if (!form_field(body, "token", token, sizeof token) || strcmp(token, RK_DIAG_TOKEN)) return HTTPBadRequest;
                if (form_field(body, "aim", v, sizeof v)) {
                    s32 us = 0;
                    for (const char *q = v; *q; q++) us = *q >= '0' && *q <= '9' ? us * 10 + *q - '0' : 99999;
                    if (us > 19000) return HTTPBadRequest;
                    hs.aim_us = us;
                }
                if (form_field(body, "on", v, sizeof v)) hs.want = v[0] == '1';
                if (form_field(body, "ntsc", v, sizeof v)) video_req = v[0] == '1' ? 2 : 1;     /* test: change the picture now */
            }
            text.Format("{\"c64_hz\":%u,\"ntsc\":%u,\"on\":%u,\"state\":\"%s\",\"err_us\":%d,\"err_locked\":[%d,%d],\"locked\":%u,\"aim_us\":%d,\"pixel_hz\":%llu,\"orig_hz\":%llu,\"total\":[%u,%u],\"cts\":%u,\"changes\":%u,\"moves\":%u,\"samples\":%u,"
                        "\"ctrl\":\"%08X\",\"frac\":\"%05X\",\"pixdiv\":%u,\"prediv\":%u,\"hvs\":\"%08X %08X %08X\",\"pv\":\"%08X %08X %08X %08X %08X\",\"fb\":[%u,%u],\"now\":%llu,\"c64\":%llu}\n",
                        c64_hz, unsigned(c64_ntsc), unsigned(hs.want), hs.why, hs.err_us, hs.err_min, hs.err_max, hs.locked, hs.aim_us, (unsigned long long)hs.rate((hs.ctrl() & 0x3ff) << 20 | hs.frac()), (unsigned long long)hs.rate(hs.orig_div),
                        hs.h_total, hs.v_total, hs.cts(), hs.changes, hs.moves, hs.samples, hs.ctrl(), hs.frac(), hs.pixdiv(), unsigned(hs.prediv()),
                        hs.dispstat(0), hs.dispstat(1), hs.dispstat(2), hs.pv(0), hs.pv(0x0c), hs.pv(0x10), hs.pv(0x14), hs.pv(0x18), m.fb_w, m.fb_h, (unsigned long long)pmu(), (unsigned long long)hs_frame_tick);
        } else if (!strcmp(path, "/tv")) {
            /* The composite output. POST token=... with pal=0|1 and freq=0|1 (1: 4.43 MHz) sets the colour. */
            if (GetRequestMethod() == HTTPRequestMethodPost) {
                char token[40], a[4], b[4];
                if (!form_field(body, "token", token, sizeof token) || strcmp(token, RK_DIAG_TOKEN)) return HTTPBadRequest;
                if (form_field(body, "pal", a, sizeof a) && form_field(body, "freq", b, sizeof b)) tv_colour(a[0] == '1', b[0] == '1');
                if (tv.composite && form_field(body, "bars", a, sizeof a)) {   /* the encoder's own colour bars */
                    const u32 c1 = tv_rd(TV_VEC + VEC_CONFIG1);
                    tv_wr(TV_VEC + VEC_CONFIG1, a[0] == '1' ? c1 | 1u << 16 : c1 & ~(1u << 16));
                }
            }
            text.Format("{\"composite\":%u,\"hz60\":%u,\"lines\":%u,\"fb\":[%u,%u],\"pv\":\"%08X %08X %08X %08X %08X %08X\"", unsigned(tv.composite), unsigned(tv.hz60), tv.lines, m.fb_w, m.fb_h,
                        tv_rd(TV_PV), tv_rd(TV_PV + 4), tv_rd(TV_PV + 0x0c), tv_rd(TV_PV + 0x10), tv_rd(TV_PV + 0x14), tv_rd(TV_PV + 0x18));
            if (tv.composite) { CString v; v.Format(",\"vec\":\"%08X %08X %08X %08X %08X %08X\"", tv_rd(TV_VEC + VEC_CONFIG0), tv_rd(TV_VEC + VEC_SCHPH), tv_rd(TV_VEC + VEC_FREQ3_2), tv_rd(TV_VEC + VEC_FREQ1_0), tv_rd(TV_VEC + VEC_CONFIG1), tv_rd(TV_VEC + VEC_CONFIG2)); text.Append(v);
                /* status, enable, DAC set-up, DAC power (bit 0 and 8 set, 1, 2, 5, 6 clear: on) */
                v.Format(",\"dac\":\"%08X %08X %08X %08X\"", tv_rd(TV_VEC + 0x200), tv_rd(TV_VEC + 0x208), tv_rd(TV_VEC + 0x210), tv_rd(TV_VEC + 0x214)); text.Append(v); }
            text.Append("}\n");
        } else if (!strcmp(path, "/hdmi")) {
            /* Diagnostic: the whole HDMI frame buffer (8 bpp), every 2nd pixel and line (composite: every line). */
            if (!m.fb_full) return HTTPNotFound;
            static u8 shot[16 + 960 * 600];
            const unsigned s = tv.composite ? 1 : 2, w = m.fb_w / 2, h = m.fb_h / s;
            if (w * h > sizeof shot - 16) return HTTPInternalServerError;
            memcpy(shot, "RKFB", 4); shot[4] = u8(w); shot[5] = u8(w >> 8); shot[6] = u8(h); shot[7] = u8(h >> 8);
            for (unsigned y = 0; y < h; y++) for (unsigned x = 0; x < w; x++) shot[16 + y * w + x] = m.fb_full[s * y * m.fb_pitch + 2 * x];
            if (16 + w * h > *length) return HTTPInternalServerError;
            memcpy(buffer, shot, 16 + w * h); *length = 16 + w * h;
            *type = "application/octet-stream";
            return HTTPOK;
        } else if (!strcmp(path, "/sdls")) {
            /* Diagnostic: list an SD folder (?p=/sub/dir) with FatFs results. */
            char dpath[200] = "SD:/";
            const char *q = strstr(params, "p=");
            if (q) { q += 2; unsigned k = 3; while (*q && *q != '&' && k < sizeof dpath - 1) dpath[k++] = *q++; dpath[k] = 0; }
            DIR dir; FILINFO info;
            const FRESULT ro = f_opendir(&dir, dpath);
            text.Format("{\"sd_ok\":%u,\"path\":\"%s\",\"opendir\":%d,\"entries\":[", unsigned(m.sd_ok_flag), dpath, int(ro));
            unsigned n = 0; FRESULT rr = FR_OK;
            if (ro == FR_OK) {
                while (n < 40 && (rr = f_readdir(&dir, &info)) == FR_OK && info.fname[0]) {
                    CString e; e.Format("%s[\"%s\",%u,%lu]", n ? "," : "", info.fname, unsigned(info.fattrib), (unsigned long)info.fsize);
                    text.Append(e); n++;
                }
                f_closedir(&dir);
            }
            CString t; t.Format("],\"readdir\":%d,\"browse\":{\"loops\":%u,\"n\":%u,\"keys\":[%u,%u,%u,%u,%u,%u,%u,%u]},\"menu\":{\"calls\":%u,\"path\":\"%s\",\"open\":%d,\"seen\":%u,\"kept\":%u}}\n", int(rr),
                                m.browse_loops, m.browse_n, m.browse_keys[0], m.browse_keys[1], m.browse_keys[2], m.browse_keys[3], m.browse_keys[4], m.browse_keys[5], m.browse_keys[6], m.browse_keys[7],
                                m.menu_dir_calls, m.menu_dir_path, m.menu_dir_open, m.menu_dir_seen, m.menu_dir_n); text.Append(t);
        } else if (!strcmp(path, "/disk")) {
            /* Emulated drive. GET: its state. POST multipart control (access
               token) [+ image: a .d64/.g64/.d81 to insert]; ?drive=1 / drive=0
               switches device 8 to the emulated drive / the real bus
               (inserting an image switches it on). */
#ifndef RK_HAVE_DOS1541
            return HTTPNotFound;
#else
            if (GetRequestMethod() == HTTPRequestMethodPost) {
                if (!m.running) return HTTPBadRequest;
                const char *header; const u8 *control, *img = nullptr, *extra;
                unsigned control_bytes, img_bytes = 0, extra_bytes;
                if (!GetMultipartFormPart(&header, &control, &control_bytes)
                    || !rk_boot_part_header(header, "Content-Disposition: form-data; name=\"control\"")) return HTTPBadRequest;
                const unsigned token_len = strlen(RK_DIAG_TOKEN);
                if (control_bytes != token_len || memcmp(control, RK_DIAG_TOKEN, token_len)) return HTTPBadRequest;
                if (GetMultipartFormPart(&header, &img, &img_bytes)) {
                    if (!rk_boot_part_header(header, "Content-Disposition: form-data; name=\"image\"")) return HTTPBadRequest;
                    if (GetMultipartFormPart(&header, &extra, &extra_bytes)) return HTTPBadRequest;
                }
                char err[64] = "";
                int rc = 0;
                if (!emu_pause(5000)) return HTTPRequestTimeout;
                if (!dos_rom_ok && !strstr(params, "drive=0") && !(img ? drive_image_type(img, img_bytes) != 1541 : drive_is_1581())) { rc = -1; strncpy(err, no_dos_rom, sizeof err - 1); }
                else if (img) rc = drive_insert(img, img_bytes, err, sizeof err);
                const bool on = strstr(params, "drive=0") ? false : (img && !rc) || strstr(params, "drive=1") || drive_enabled;
                if (!rc) {
                    const u8 pra = c64_set_drive(on);
                    bus_crit_enter(); cia2_ddra = c64_real_ddra(); rad_poke(0xdd02, cia2_ddra); rad_poke(0xdd00, pra); bus_crit_leave();
                    iec_last_out = 0xff;
                }
                emu_resume();
                if (rc) text.Format("{\"inserted\":0,\"error\":\"%s\"}\n", err);
            }
            if (!text.GetLength()) {
            drive_status ds;
            drive_get_status(&ds);
            text.Format("{\"type\":%u,\"number\":%d,\"enabled\":%u,\"disk\":%u,\"dirty\":%u,\"track\":%u.%u,\"motor\":%u,\"led\":%u,\"writing\":%u,\"pc\":%u,\"cycles\":%llu,\"threaded\":%u,\"lag_max\":[%u,%u]}\n",
                        drive_is_1581() ? 1581 : 1541, drive_get_device(), unsigned(drive_enabled), unsigned(ds.disk), unsigned(drive_disk_dirty()), ds.halftrack / 2u, (ds.halftrack & 1u) * 5u,
                        unsigned(ds.motor), unsigned(ds.led), unsigned(ds.writing), unsigned(ds.pc), (unsigned long long)ds.cycles, unsigned(drive_threaded), drives_lag_max[0], drives_lag_max[1]);
            drives_lag_max[0] = drives_lag_max[1] = 0;
            }
#endif
        } else if (!strcmp(path, "/load")) {
            /* PRG into emulated RAM. Parts: control (access token), prg.
               Query run=1 types RUN (BASIC at $0801) or SYS <address>. */
            if (GetRequestMethod() != HTTPRequestMethodPost || !m.running) return HTTPBadRequest;
            const char *header; const u8 *control, *prg, *extra;
            unsigned control_bytes, prg_bytes, extra_bytes;
            if (!GetMultipartFormPart(&header, &control, &control_bytes)
                || !rk_boot_part_header(header, "Content-Disposition: form-data; name=\"control\"")) return HTTPBadRequest;
            if (!GetMultipartFormPart(&header, &prg, &prg_bytes)
                || !rk_boot_part_header(header, "Content-Disposition: form-data; name=\"prg\"")) return HTTPBadRequest;
            if (GetMultipartFormPart(&header, &extra, &extra_bytes)) return HTTPBadRequest;
            const unsigned token_len = strlen(RK_DIAG_TOKEN);
            if (control_bytes != token_len || memcmp(control, RK_DIAG_TOKEN, token_len)) return HTTPBadRequest;
            if (prg_bytes < 3 || prg_bytes > 65536 + 2) return HTTPBadRequest;
            const bool run = strstr(params, "run=1") != nullptr;
            unsigned addr = 0;
            if (!emu_pause(5000)) return HTTPRequestTimeout;
            const unsigned end = m.load_prg(prg, prg_bytes, run, &addr);
            emu_resume();
            text.Format("{\"loaded\":1,\"start\":%u,\"end\":%u,\"run\":%u}\n", addr, end, unsigned(run));
        } else if (!strcmp(path, "/boot")) {
            if (GetRequestMethod() != HTTPRequestMethodPost || *params || *body || !m.ready || m.boot_image)
                return HTTPBadRequest;
            const char *header; const u8 *control, *image, *extra;
            unsigned control_bytes, image_bytes, extra_bytes;
            if (!GetMultipartFormPart(&header, &control, &control_bytes)
                || !rk_boot_part_header(header, "Content-Disposition: form-data; name=\"control\"")) return HTTPBadRequest;
            if (!GetMultipartFormPart(&header, &image, &image_bytes)
                || !rk_boot_part_header(header, "Content-Disposition: form-data; name=\"kernel\"")) return HTTPBadRequest;
            if (GetMultipartFormPart(&header, &extra, &extra_bytes)) return HTTPBadRequest;
            if (!rk_boot_validate(control, control_bytes, image, image_bytes, RK_DIAG_TOKEN)) return HTTPBadRequest;
            u8 *copy = new u8[image_bytes + 4];
            if (!copy) return HTTPInternalServerError;
            memcpy(copy, image, image_bytes); memset(copy + image_bytes, 0, 4);
            m.boot_size = image_bytes; m.boot_image = copy; m.ready = false;
            m.boot_crc = rk_boot_le32(control + 36); m.boot_commit = false;
            m.message = "image staged; awaiting commit";
            text.Format("{\"version\":\"" RK_DIAG_VERSION "\",\"network_boot_protocol\":2,"
                "\"boot_id\":\"%s\",\"boot_staged\":1,\"boot_pending\":0,"
                "\"staged_crc32\":\"%08X\",\"staged_bytes\":%u}\n", m.boot_id, m.boot_crc, m.boot_size);
        } else if (!strcmp(path, "/boot-commit") || !strcmp(path, "/boot-cancel")) {
            if (!m.boot_image || m.boot_commit
                || !rk_boot_commit_command(GetRequestMethod() == HTTPRequestMethodPost, params, body,
                                           RK_DIAG_TOKEN, m.boot_id, m.boot_crc)) return HTTPBadRequest;
            if (!strcmp(path, "/boot-cancel")) {
                delete[] m.boot_image; m.boot_image = nullptr; m.boot_size = 0; m.boot_crc = 0;
                m.ready = true; m.message = "staged image cancelled";
                m.json(text);
            } else {
                m.boot_commit = true; m.message = "RAM boot committed";
                text.Format("{\"accepted\":1,\"boot_id\":\"%s\",\"staged_crc32\":\"%08X\"}\n",
                            m.boot_id, m.boot_crc);
            }
        } else return HTTPNotFound;
        if (text.GetLength() > *length) return HTTPInternalServerError;
        *length = unsigned(text.GetLength());
        memcpy(buffer, (const char *)text, *length);
        return HTTPOK;
    }
    void WriteAccessLog(const CIPAddress &, THTTPRequestMethod, const char *, THTTPStatus, unsigned) override {}
};

class Kernel {
    CKernelOptions options;
    CDeviceNameService names;
    BootMark mark_screen{BL_NO_SCREEN};
    CScreenDevice screen;
    CExceptionHandler exceptions;
    CInterruptSystem interrupt;
    BootMark mark_timer{BL_NO_TIMER};
    CTimer timer;
    BootMark mark_logger{BL_NO_LOGGER};
    CLogger logger;
    BootMark mark_usb{BL_NO_USB};
    CUSBHCIDevice usb;
    CScheduler scheduler;
    BootMark mark_net{BL_NO_NET};
    CNetSubSystem net;
    BootMark mark_emmc{BL_NO_EMMC};
    CEMMCDevice emmc;
    FATFS fs, fs_temp, fs_usb[4];
    bool usb_ok = false;
    bool sd_ok = false;
    /* Core 0 stopped for good (a failed check in Circle, or an exception):
       says so on the HDMI picture. The C64 may run on, but its picture stands
       still from here: core 1 drew over the text 50 times a second. */
    static void panic_show()
    {
        static char text[700];
        unsigned n = logtail.last(text, sizeof text);
        u8 *const fb = (u8 *)fb_base;
        const unsigned pitch = rk_fb_pitch, cols = tv.composite ? 88 : 96, x0 = tv.composite ? 72 : 16, y0 = tv.composite ? 20 : 8;
        /* The reason comes last: only as much from the end as fits below the title. */
        while (n && text[n - 1] == '\n') n--;
        unsigned from = n;
        for (unsigned rows = 1, len = 0; from; from--) {
            if (text[from - 1] == '\n') { len = 0; rows++; } else if (++len > cols) { len = 1; rows++; }
            if (rows > 13) break;
        }
        n -= from; memmove(text, text + from, n);
        DisableIRQs();
        rk_fb_direct = 0;
        asm volatile("dsb sy" ::: "memory");
        CTimer::SimpleMsDelay(60);
        for (;;) {
            static const char head[] = "K-CORE FUSION 64 " RK_DIAG_VERSION " HAS STOPPED. PLEASE TAKE A PHOTO OF THIS TEXT:";
            unsigned row = 0, col = 0;
            for (unsigned i = 0; i < sizeof head - 1 + 1 + n && row < 14; i++) {
                const char c = i < sizeof head - 1 ? head[i] : i == sizeof head - 1 ? '\n' : text[i - sizeof head];
                if (c != '\n') {
                    const u8 code = c == '_' ? 0x64 : c >= 'a' && c <= 'z' ? u8(c - 96) : c == '@' || (c >= '[' && c <= '`') ? u8(c & 31) : u8(c);
                    for (unsigned y = 0; y < 10; y++) {
                        const u8 bits = y < 8 ? menu_font[2048 + code * 8 + y] : 0;
                        volatile u8 *d = fb + (y0 + row * 10 + y) * pitch + x0 + col * 8;
                        for (unsigned x = 0; x < 8; x++) d[x] = bits & (0x80 >> x) ? 15 : 0;
                    }
                    col++;
                }
                if (c == '\n' || col == cols) { col = 0; row++; }
            }
            CTimer::SimpleMsDelay(20);
        }
    }
    Machine m;
    bool net_ok = false, http_started = false;
    u16 lut565[16];
    u32 lut_serial = ~0u, shown_serial = ~0u;
    u64 rows_written = 0;
    static u8 shown[C64_FB_HEIGHT][C64_FB_WIDTH];

public:
    Kernel() : screen(tv_probe().w, tv.h), timer(&interrupt), logger(LogWarning, &timer),
               usb(&interrupt, &timer), net(0, 0, 0, 0, "k-core-fusion-64"),
               emmc(&interrupt, &timer), m(screen) {}

    /* Bottom text row, below the picture. Never reaches the last column
       and never writes a newline, so the console can't scroll the screen. */
    void status_line(const char *text)
    {
        const unsigned cols = screen.GetColumns() - 2;
        char line[160];
        unsigned n = 0;
        for (; text[n] && n < cols && n < sizeof line - 1; n++) line[n] = text[n];
        while (n < cols && n < sizeof line - 1) line[n++] = ' ';
        line[n] = 0;
        CString s;
        s.Format("\x1b[%u;1H%s", screen.GetRows(), line);
        screen.Write((const char *)s, s.GetLength());
    }

    void service_network()
    {
        if (!net_ok) return;
        scheduler.Yield();
        if (!http_started && net.IsRunning()) {
            new MachineHTTP(&net, m);
            http_started = true;
        }
        if (http_started) name_step();
        time_step();
    }

    /* SoC temperature, ARM clock and firmware throttle flags (mailbox). */
    void read_soc()
    {
        CBcmPropertyTags tags;
        TPropertyTagTemperature t; t.nTemperatureId = TEMPERATURE_ID;
        if (tags.GetTag(PROPTAG_GET_TEMPERATURE, &t, sizeof t, 4)) m.temp_c = t.nValue / 1000;
        TPropertyTagClockRate c; c.nClockId = CLOCK_ID_ARM;
        if (tags.GetTag(PROPTAG_GET_CLOCK_RATE, &c, sizeof c, 4)) m.arm_mhz = c.nRate / 1000000;
        TPropertyTagSimple th; th.nValue = 0;
        if (tags.GetTag(PROPTAG_GET_THROTTLED, &th, sizeof th, 4)) m.throttled = th.nValue;
    }

    void calibrate_pmu()
    {
        u64 f; asm volatile("mrs %0, cntfrq_el0" : "=r"(f));
        pmu_hz = f ? f : 19200000;
    }

    /* --- incremental HDMI output --- */
    static Kernel *s_this;
    unsigned bg_row = 0, bg_chunk = 0, bg_force_rows = 0;
    bool bg_dirty_pass = false, bg_idle = false;
    u8 bg_line[C64_FB_WIDTH];
    static constexpr unsigned BG_CHUNK_PX = 192;

    static bool bg_step_static() { s_this->bg_step(); return !s_this->bg_idle; }

    /* Copy picture pieces while core 2 waits with time to spare (always
       while it is paused). Returns whether there is more to draw now. */
    bool draw_in_windows(u32 &seen_frame)
    {
        const u32 seq = __atomic_load_n(&emu_frame_seq, __ATOMIC_ACQUIRE);
        if (!iec_active || emu_paused) update_lut();
#ifdef RK_MC
        {   /* core 0's copy: a palette change can change rows' colour maps */
            static unsigned long long pal_seen0;
            if (rk_pal_changes != pal_seen0) { pal_seen0 = rk_pal_changes; bg_force_rows = C64_FB_HEIGHT; }
        }
#endif
        /* Core 1 writes the picture itself, except while core 2 is parked
           (menu, paused web request): then core 0 refreshes it. */
        if (rk_fb_direct && !emu_paused) {
            /* Once a second (not during transfers) core 1 rewrites the whole
               picture: it skips unchanged lines, so anything else that drew
               on the screen would otherwise stay. After a cold boot from SD
               the C64 screen stayed blank (blue, no text) until a reset. */
            static u32 refresh_seq;
            if (!iec_active && seq - refresh_seq >= 50) { refresh_seq = seq; rk_fb_invalidate = 1; rk_fb_refreshes++; }
            seen_frame = seq; return false;
        }
        if (seq != seen_frame) {
            seen_frame = seq; bg_idle = false;
            if (fb_stress && !bg_force_rows) bg_force_rows = C64_FB_HEIGHT;
        }
        const u64 rows0 = rows_written;
        for (unsigned i = 0; i < 32 && !bg_idle; i++) {
            if (emu_paused) { bg_step(); continue; }
            bus_crit_enter();          /* no interrupt between check and write */
            bg_busy = 1;
            full_barrier();
            const bool open = emu_wait_window;
            if (open) { bg_step(); asm volatile("dsb st" ::: "memory"); }
            bg_busy = 0;
            full_barrier();
            bus_crit_leave();
            if (!open) break;
        }
        if (iec_active) iec_rows += rows_written - rows0;
        return !bg_idle && (emu_paused || emu_wait_window);
    }

    /* C64 colours for core 0's copy of the picture (RGB565); a change
       redraws it. In real-time output core 1 converts each line with the
       palette in effect for that line instead (rk-draw-mc.c). */
#if DEPTH != 8
#error "the machine kernel needs Circle built with DEPTH=8 (tools/build_machine.sh)"
#endif
    /* 8-bit screen: GPU palette entries 16-255 hold the colours in use.
       Two-core build: rk-draw-mc.c assigns them per line; core 0 uploads
       the ones marked dirty. One-core build: entries 16-31. Never called
       inside a drawing window: the mailbox call takes a while. */
    /* Returns whether nothing is left to send. */
    bool update_lut()
    {
#ifdef RK_MC
        /* At most one upload in 10 ms, with all new colours together: with
           one per colour in quick succession the firmware refused some, and
           the screen kept wrong colours even after a restart over the
           network (3.32 test 1). */
        static u64 last;
        {
            bool any = false;
            for (unsigned w = 0; w < 8; w++) any |= rk_pal_dirty[w] != 0;
            if (any && last && pmu() - last < pmu_hz / 100) return false;
        }
#endif
        CBcmFrameBuffer *fb = screen.GetFrameBuffer();
        auto put = [fb](unsigned e, u32 c) {   /* c = 0xRRGGBB */
            fb->SetPalette32(u8(e), ((c >> 16) & 0xff) | (c & 0xff00) | ((c & 0xff) << 16) | 0xff000000u);
        };
#ifdef RK_MC
        bool any = false;
        static u32 taken[8];
        for (unsigned w = 0; w < 8; w++) {
            if (!rk_pal_dirty[w]) continue;
            const u32 bits = __atomic_exchange_n(&rk_pal_dirty[w], 0u, __ATOMIC_ACQUIRE);
            for (unsigned b = 0; b < 32; b++)
                if (bits & (1u << b)) put(w * 32 + b, rk_pal_rgb[w * 32 + b]);
            taken[w] |= bits;
            any = true;
        }
        /* Circle sends all 256 entries each time, so a failed mailbox call
           is repaired by the next one; retry until one succeeds instead of
           waiting for the next new colour (pure green stayed black). */
        static bool retry;
        if (any || (retry && pmu() - last >= pmu_hz / 100)) {
            const u64 since = (pmu() - last) / (pmu_hz / 1000000);
            retry = !fb->UpdatePalette();
            last = pmu();
            if (retry) { rk_pal_upload_fails++; if (since < 0xffffffffu) rk_pal_fail_us = u32(since); }
            else for (unsigned w = 0; w < 8; w++) if (taken[w]) { __atomic_fetch_or(&rk_pal_sent[w], taken[w], __ATOMIC_RELEASE); taken[w] = 0; }
        }
        return !retry;
#else
        if (lut_serial == c64_palette_serial) return true;
        lut_serial = c64_palette_serial;
        for (unsigned i = 0; i < 16; i++) put(16 + i, c64_palette_rgb[i]);
        fb->UpdatePalette();
        return true;
#endif
    }

    /* Core 0 in serial-bus mode: new colours, once the lines are at rest
       (iec_pal_ms). `since`: when the first of them was seen, or 0. */
    void iec_palette(u64 &since)
    {
#ifdef RK_MC
        if (!since) {
            bool any = false;
            for (unsigned w = 0; w < 8; w++) any |= rk_pal_dirty[w] != 0;
            if (!any) return;
            since = pmu();
        }
        const u64 used = iec_used_at, now = pmu();
        if (!iec_pal_ms || now < used || now - used < iec_pal_ms * (pmu_hz / 1000)) return;
        if (!update_lut()) return;
        const u32 us = u32((pmu() - now) / (pmu_hz / 1000000)), wait = u32((now - since) / (pmu_hz / 1000));
        since = 0;
        iec_pal_sent++;
        if (us > iec_pal_us) iec_pal_us = us;
        if (wait > iec_pal_wait_ms) iec_pal_wait_ms = wait;
#endif
    }

    /* One picture row piece, doubled vertically: n pixels from src. */
    void put_px(u8 *base, u32 pitch, unsigned y, unsigned x0, const u8 *src, unsigned n)
    {
#ifdef RK_MC
        const u8 *map = rk_row_map[y];
#else
        static const u8 map[16] = { 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31 };
#endif
        const int at = int(y) - tv.skip;
        if (tv.composite && (at < 0 || at >= int(tv.h))) return;
        u64 *row = (u64 *)(base + (tv.composite ? at : at * 2) * pitch + tv.x + x0);
        u64 *row2 = tv.composite ? row : (u64 *)((u8 *)row + pitch);
        for (unsigned x = 0; x < n; x += 8) {
            u64 v = 0;
            for (unsigned k = 0; k < 8; k++) v |= u64(map[src[x + k] & 15]) << (8 * k);
            row[x / 8] = v;
            row2[x / 8] = v;
        }
    }

    void bg_advance_row()
    {
        if (bg_force_rows) bg_force_rows--;
        if (++bg_row == C64_FB_HEIGHT) {
            bg_row = 0;
            if (!bg_dirty_pass && !bg_force_rows) bg_idle = true;
            bg_dirty_pass = false;
        }
    }

    /* At most one 192-pixel chunk (or a few unchanged-row checks): ~2 us. */
    void bg_step()
    {
        if (bg_idle) return;
        const u64 t = pmu();
        for (unsigned k = 0; k < 6; k++) {
            if (bg_chunk == 0) {
                const u8 *src = c64_framebuffer[bg_row];
                if (!bg_force_rows && !memcmp(shown[bg_row], src, C64_FB_WIDTH)) {
                    bg_advance_row();
                    if (bg_idle) break;
                    continue;
                }
                memcpy(bg_line, src, C64_FB_WIDTH);
            }
            CBcmFrameBuffer *fb = screen.GetFrameBuffer();
            u8 *base = (u8 *)(uintptr)fb->GetBuffer();
            const u32 pitch = fb->GetPitch();
            const unsigned x0 = bg_chunk * BG_CHUNK_PX;
            put_px(base, pitch, bg_row, x0, bg_line + x0, BG_CHUNK_PX);
            if (++bg_chunk == C64_FB_WIDTH / BG_CHUNK_PX) {
                bg_chunk = 0;
                memcpy(shown[bg_row], bg_line, C64_FB_WIDTH);
                rows_written++;
                bg_dirty_pass = true;
                bg_advance_row();
            }
            break;
        }
        bg_ticks += pmu() - t;
    }

    void present()
    {
        update_lut();
        CBcmFrameBuffer *fb = screen.GetFrameBuffer();
        u8 *base = (u8 *)(uintptr)fb->GetBuffer();
        const u32 pitch = fb->GetPitch();
        /* The frame buffer is device memory (uncached): only rows that
           changed since the last frame are written, with 64-bit stores. */
        const bool all = lut_serial != shown_serial;
        shown_serial = lut_serial;
        for (unsigned y = 0; y < C64_FB_HEIGHT; y++) {
            const u8 *src = c64_framebuffer[y];
            if (!all && !memcmp(shown[y], src, C64_FB_WIDTH)) continue;
            memcpy(shown[y], src, C64_FB_WIDTH);
            put_px(base, pitch, y, 0, src, C64_FB_WIDTH);
            rows_written++;
        }
    }

    bool initialize()
    {
        boot_mark(BL_KERNEL);
        logtail.also = &screen;
        if (!screen.Initialize() || !logger.Initialize(&logtail)) return false;
        if (tv.composite) { tvtext.begin(screen); logtail.also = &tvtext; }
        boot_mark(BL_SCREEN);
        fb_base = (uintptr)screen.GetFrameBuffer()->GetBuffer();
        fb_size = screen.GetFrameBuffer()->GetSize();
        fb_set_memtype(true);
        {
            /* Two-core build: core 1 writes the picture in real time
               (/cia?direct=0 hands it back to core 0's windowed copy). */
#ifdef RK_MC
            rk_fb_direct = 1;
#endif
            CBcmFrameBuffer *fb = screen.GetFrameBuffer();
            rk_fb_pitch = fb->GetPitch();
            rk_fb_base = (unsigned char *)fb_base + tv.x; rk_fb_skip = tv.skip; rk_fb_single = tv.composite ? tv.h : 0;
            m.fb_full = (const u8 *)fb_base; m.fb_w = fb->GetWidth(); m.fb_h = fb->GetHeight(); m.fb_pitch = rk_fb_pitch;
        }
        m.say("K-Core Fusion 64 " RK_DIAG_VERSION " - Pi 3B + RAD\n");
        m.say("6510, RAM, ROMs and Kawari VIC-II on the Pi; SID and CIAs on the C64.\n\n");
        u32 hi, lo;
        do { hi = read32(ARM_SYSTIMER_CHI); lo = read32(ARM_SYSTIMER_CLO); } while (hi != read32(ARM_SYSTIMER_CHI));
        CString id; id.Format("%08X%08X", hi, lo);
        memcpy(m.boot_id, (const char *)id, 17);

        bool owned = false;
        m.say("RAD GPIO setup... ");
        rad_init(&owned);
        boot_mark(BL_RAD);
        m.say("done. Timing ARM counter... ");
        calibrate_pmu();
        /* Fixed ARM clock: at about 70 C the firmware's soft limit flips
           the clock between 1400 and 1200 MHz, and every flip leaves the
           RAD bus timings wrong until the next measurement. The soft limit
           never goes below 1200, so asking for 1200 keeps it steady. */
        {
            CBcmPropertyTags tags;
            TPropertyTagSetClockRate r;
            r.nClockId = CLOCK_ID_ARM; r.nRate = 1200000000; r.nSkipSettingTurbo = 0;
            arm_set_ok = tags.GetTag(PROPTAG_SET_CLOCK_RATE, &r, sizeof r, 12);
            arm_set_reply = r.nRate;
            CTimer::SimpleMsDelay(20);
        }
        {   /* Real ARM clock before the first bus access: RAD's timings are
               ARM cycles, so a config with arm_freq other than 1400 works too. */
            const u64 t0 = pmu(), c0 = arm_cycles();
            while (pmu() - t0 < pmu_hz / 200) { }          /* 5 ms busy */
            const u64 dc = arm_cycles() - c0, dt = pmu() - t0;
            arm_real_mhz = u32(dc * (pmu_hz / 1000) / dt / 1000);
            rad_set_arm_mhz(arm_real_mhz);
        }
        CString t; t.Format("Generic timer %u MHz, ARM clock %u MHz (bus timing scaled)%s\n",
                            unsigned(pmu_hz / 1000000), arm_real_mhz,
                            owned ? "; bus already owned (RAM boot)" : "");
        m.say(t);

        boot_mark(BL_CLOCK);
        if (!interrupt.Initialize() || !timer.Initialize()) return false;
        boot_mark(BL_IRQ);
        sd_ok = emmc.Initialize() && f_mount(&fs, "SD:", 1) == FR_OK;
        m.sd_ok_flag = sd_ok;
        load_settings();
#ifdef RK_OWN_KEY
        load_net_key();                          /* before the network starts */
#endif
#ifdef RK_NO_ROMS
        plain_chargen(menu_font);
#endif
        m.say(sd_ok ? "SD card mounted (programs can be loaded from the menu).\n"
                    : "No SD card file system; the menu cannot load programs.\n");
        m.say("Starting USB/Ethernet (optional; DHCP in background)...\n");
        boot_mark(BL_SD);
        usb_ok = usb.Initialize();                /* also finds USB sticks */
        boot_mark(BL_USB);
        net_settings();
        net_ok = usb_ok && net.Initialize(FALSE);
        boot_mark(BL_NET);
        start_volumes();
        boot_mark(BL_VOLUMES);
        if (!net_ok) m.say("No network; continuing without LAN control.\n");

        c64_io io = { io_read, io_write, io_lines, nullptr, io_read_ahead, io_jiffy_byte, io_jiffy_load, io_lag };
        c64_init(rom_basic, rom_kernal, rom_chargen, &io);
        c64_trace_hook = cia_trace;
#ifdef RK_HAVE_DOS1541
        for (const drive_ops *d : drive_unit) d->init(rom_dos1541);
        if (core_start(3)) { drive_threaded = *drive_unit[1]->threaded = true; m.say("Core 3 runs the emulated drives.\n"); }
        else m.say("Core 3 did not start: no emulated 1541.\n");
#endif
        boot_mark(BL_CORE3);
#ifdef RK_MC
        if (core1_start()) {
            InvalidateDataCacheRange((u64)&rk_core1_progress, 64);
            m.core1_info = (u32)rk_core1_progress;
            m.say("Core 1 drawing the VIC-II picture.\n");
        } else {
            InvalidateDataCacheRange((u64)&rk_core1_progress, 64);
            const u64 slot = *(volatile u64 *)0xe0;
            CString t;
            t.Format("Core 1 did not start (progress %llX, slot %llX); core 0 draws.\n",
                     (unsigned long long)rk_core1_progress, (unsigned long long)slot);
            m.say(t);
            m.core1_info = (u32)rk_core1_progress;
            rk_mc_set_inline(1);
        }
#endif
        return true;
    }

    /* Wait for the C64, then take the bus. False: a RAM boot was committed
       while waiting (so a kernel that cannot see PHI2 can still be replaced). */
    bool takeover()
    {
        const bool kept = rad_get_status().owned;
        if (!take_bus()) return false;
        video_set();
        if (!read_own_roms(kept)) return false;
        /* The C64's KERNAL left CIA 1's timer interrupt on. The emulated
           program only acknowledges the emulated CIA, so the real one would
           hold /IRQ low for good and BASIC would never start. Stop the
           timers and interrupts of both CIAs, and check: the first bus
           accesses run before their code is in the cache, and can be lost. */
        for (cia_off_tries = 1; cia_off_tries <= 50; cia_off_tries++) {
            static const u16 base[2] = { 0xdc00, 0xdd00 };
            bool ok = true;
            for (unsigned i = 0; i < 2; i++) {
                bus_w(base[i] + 0x0d, 0x7f);
                bus_w(base[i] + 0x0e, 0x00); bus_w(base[i] + 0x0f, 0x00);
                (void)bus_r(base[i] + 0x0d);              /* acknowledge */
                cia_off_seen[i] = bus_r(base[i] + 0x0e);
                if ((cia_off_seen[i] | bus_r(base[i] + 0x0f)) & 0x01) ok = false;
                if (bus_r(base[i] + 0x0d)) ok = false;
            }
            bool irq, nmi;
            rad_lines(&irq, &nmi);
            cia_off_irq = irq;
            if (ok && !irq && cia_off_tries >= 3) break;   /* the mask can't be read back: write it 3 times */
            if (!ok || irq) cia_off_bad++;
            CTimer::SimpleMsDelay(1);
        }
        probe_cias();
        bus_ours = true;
        return true;
    }

    /* Which CIA type is it? When a timer runs out, the old 6526 shows the
       timer's flag in its interrupt register one cycle before bit 7 (and the
       interrupt); the new types show both at once. Run a short timer many
       times, read the register a little later each time, and look for that
       one cycle. The interrupt lines pulse; nothing listens yet. */
    void probe_cias()
    {
        const u64 cycle = pmu_hz / c64_hz;                 /* counter ticks per C64 cycle */
        for (unsigned i = 0; i < 2; i++) {
            const u16 b = i ? 0xdd00 : 0xdc00;
            unsigned *const n = cia_probe[i];
            memset(cia_probe[i], 0, sizeof cia_probe[i]);
            bus_w(b + 0x04, 40); bus_w(b + 0x05, 0);
            bus_w(b + 0x0d, 0x81);
            for (unsigned r = 0; r < 4; r++) for (unsigned d = 0; d < 180; d++) {   /* 0-60 cycles in thirds */
                (void)bus_r(b + 0x0d);
                bus_w(b + 0x0e, 0x19);                     /* load, one-shot, start */
                const u64 until = pmu() + d * cycle / 3;
                while (pmu() < until) {}
                const u8 v = bus_r(b + 0x0d);
                n[v == 0 ? 0 : v == 0x01 ? 1 : v == 0x81 ? 2 : 3]++;
                bus_w(b + 0x0e, 0x00);
            }
            bus_w(b + 0x0d, 0x7f);
            (void)bus_r(b + 0x0d);
            cia_found[i] = !n[0] || !n[2] || n[3] > 8 ? -1 : n[1] >= 4 ? 0 : n[1] == 0 ? 1 : -1;
        }
    }

    /* Majority of nine reads. The real RAM chips latch the address early, and
       about 1 in 60 of our reads gives them an address that is not settled
       yet (a neighbour's byte comes back); ROMs and I/O chips don't mind. */
    static bool vote(const u8 *v, unsigned step, u8 *out)
    {
        for (unsigned i = 0; i < 5; i++) {
            unsigned same = 0;
            for (unsigned k = 0; k < 9; k++) if (v[k * step] == v[i * step]) same++;
            if (same < 9 && i == 0) own_rereads++;
            if (same >= 6) { *out = v[i * step]; return true; }
        }
        own_unsteady++;
        *out = v[0];
        return false;
    }
    static bool read_voted(u16 addr, u8 *to, unsigned n)
    {
        static u8 v[9][8192];
        bool ok = true;
        for (unsigned k = 0; k < 9; k++) for (unsigned i = 0; i < n; i++) v[k][i] = bus_r(u16(addr + i));
        for (unsigned i = 0; i < n; i++) if (!vote(&v[0][i], 8192, to + i)) {
            /* A noisy one: more than half of 63 reads. */
            u8 w[63];
            bool clear = false;
            for (unsigned k = 0; k < sizeof w; k++) w[k] = bus_r(u16(addr + i));
            for (unsigned c = 0; c < sizeof w && !clear; c++) {
                unsigned same = 0;
                for (unsigned k = 0; k < sizeof w; k++) if (w[k] == w[c]) same++;
                if (same > sizeof w / 2) { to[i] = w[c]; clear = true; }
            }
            if (!clear) ok = false;
        }
        return ok;
    }

    /* The C64's character ROM on the SD card: compare and save, or load. */
    bool own_char_file(u8 *d, bool save)
    {
        static const char name[] = "SD:/flash/c64-characters.bin";
        static u8 old[4096];
        if (!sd_ok) return false;
        FIL f; UINT n = 0;
        if (f_open(&f, name, FA_READ | FA_OPEN_EXISTING) == FR_OK) {
            if (f_size(&f) != sizeof old || f_read(&f, old, sizeof old, &n) != FR_OK) n = 0;
            f_close(&f);
        }
        const bool have = n == sizeof old;
        if (!save) { if (have) memcpy(d, old, sizeof old); return have; }
        if (have && !memcmp(d, old, sizeof old)) return true;
        f_mkdir("SD:/flash");
        if (f_open(&f, name, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
        const FRESULT r = f_write(&f, d, sizeof old, &n);
        return f_close(&f) == FR_OK && r == FR_OK && n == sizeof old;
    }

    /* The native VIC-II is told to go blank when the bus is taken, but it
       steals the bus on badlines until that frame ends, and its accesses
       spoil ours. Say it again and wait two frames. */
    static void native_vic_quiet()
    {
        for (unsigned t = 0; t < 2; t++) {
            bus_w(0xd01a, 0x00); bus_w(0xd015, 0x00); bus_w(0xd011, 0x0b);
            CTimer::SimpleMsDelay(45);
        }
    }

    /* Real RAM, checked: single accesses this early sometimes go wrong. */
    static u8 ram_get(u16 a) { u8 v; read_voted(a, &v, 1); return v; }
    static bool ram_put(u16 a, u8 v)
    {
        for (unsigned t = 0; t < 8; t++) { bus_w(a, v); if (ram_get(a) == v) return true; }
        return false;
    }

    /* A write can go astray in the same way and hit another byte of the page:
       repeat until the whole block reads back right. */
    static bool ram_put_block(u16 a, const u8 *d, unsigned n)
    {
        for (unsigned round = 0; round < 10; round++) {
            bool ok = true;
            for (unsigned i = 0; i < n; i++) if (ram_get(u16(a + i)) != d[i]) { ok = false; ram_put(u16(a + i), d[i]); }
            if (ok) return true;
        }
        return false;
    }

    /* The C64's own ROMs. KERNAL and BASIC can be read over the bus while
       the 6510 is stopped (its port selects them after a reset). The
       character ROM needs CHAREN low, which only the 6510 can do: put a
       small routine in the KERNAL's IRQ vector, let the 6510 run for a
       moment, take the bus again. A copy goes to SD:/flash for later RAM
       boots. restart: reset the 6510 first. 1 read, 0 not, -1 a RAM boot
       came in. */
    int copy_own_chars(u8 *chars, bool restart, bool whole_page = true)
    {
        static const u8 copier[] = {
            0xa5, 0x01, 0x48, 0x29, 0xfb, 0x85, 0x01,            /* CHAREN low */
            0xa2, 0x00, 0xbd, 0x00, 0xd0, 0x9d, 0x00, 0x40, 0xe8, 0xd0, 0xf7,
            0xee, 0x0b, 0xc0, 0xee, 0x0e, 0xc0, 0xad, 0x0b, 0xc0, 0xc9, 0xe0, 0xd0, 0xea,   /* $D000-$DFFF to $4000 */
            0x68, 0x85, 0x01,
            0xa9, 0x31, 0x8d, 0x14, 0x03, 0xa9, 0xea, 0x8d, 0x15, 0x03,   /* old IRQ vector */
            0xa9, 0xa5, 0x8d, 0xff, 0xc0, 0x4c, 0x31, 0xea,
        };
        own_char_tries++;
        if (restart) {
            bus_crit_enter();
            rad_release();
            rad_reset_pulse(reset_pulse_cycles);
            bus_crit_leave();
            for (int i = 0; i < 100; i++) { service_network(); CTimer::SimpleMsDelay(10); }
            if (!take_bus()) return -1;        /* waits 3 s more */
            native_vic_quiet();
        }
        /* Both bytes of the vector and all others next to it: a write that
           went astray there would send the 6510 anywhere. */
        u8 page[0x34];
        if (!read_voted(0x0300, page, sizeof page)) { own_char_how = "unsteady reads"; return 0; }
        const u8 v0 = page[0x14], v1 = page[0x15];
        if (v0 != 0x31 || v1 != 0xea) { own_char_how = "IRQ vector in use"; return 0; }
        const u8 zero = 0;
        const bool code = ram_put(0xc0ff, zero) && ram_put_block(0xc000, copier, sizeof copier) && ram_put_block(0xc0ff, &zero, 1);
        if (!code) { own_char_how = "RAM write failed"; return 0; }
        page[0x14] = 0x00; page[0x15] = 0xc0;
        if (whole_page ? !ram_put_block(0x0300, page, sizeof page) : !ram_put(0x0315, 0xc0) || !ram_put(0x0314, 0x00)) {
            ram_put(0x0315, v1); ram_put(0x0314, v0); own_char_how = "vector write failed"; return 0;
        }
        bus_crit_enter(); rad_release(); bus_crit_leave();
        CTimer::SimpleMsDelay(200);
        bool again = false;
        for (unsigned t = 0; t < 10 && !again; t++) {
            bus_crit_enter(); again = rad_takeover(false); bus_crit_leave();
            if (!again) CTimer::SimpleMsDelay(50);
        }
        if (!again && !take_bus()) return -1;
        native_vic_quiet();
        if (ram_get(0xc0ff) != 0xa5) { ram_put(0x0314, v0); ram_put(0x0315, v1); own_char_how = "copy routine did not run"; return 0; }
        if (!read_voted(0x4000, chars, 4096)) { own_char_how = "unsteady reads"; return 0; }
        own_char_how = "read";
        return 1;
    }

    /* Two copies that agree: one alone was wrong now and then, and it would
       stay on the SD card. The saved copy counts as one. After a failure the
       C64 starts afresh, which takes about 4 seconds. */
    int read_own_chars(u8 *chars, bool restart)
    {
        static u8 first[4096];
        bool have = own_char_file(first, false);
        const unsigned tries = have ? 4 : 12;
        for (unsigned t = 0; t < tries; t++) {
            if (t && restart) m.say("Reading the C64's character ROM again...\n");
            const int got = copy_own_chars(chars, restart);
            if (got < 0) return -1;
            if (got && have && !memcmp(first, chars, sizeof first)) return 1;
            if (got) { memcpy(first, chars, sizeof first); have = true; own_char_how = "copies differ"; }
            restart = !got;
        }
        return 0;
    }

    /* False: a RAM boot came in. */
    bool read_own_roms(bool kept)
    {
        u8 *const kernal = own_rom_data[0], *const basic = own_rom_data[1], *const chars = own_rom_data[2];
        native_vic_quiet();
        own_rom_ok[0] = read_voted(0xe000, kernal, 8192) && kernal[0x1ffd] >= 0xe0 && kernal[0x1fff] >= 0xe0;
        own_rom_ok[1] = read_voted(0xa000, basic, 8192) && !memcmp(basic + 4, "CBMBASIC", 8);

        /* RAM boot: the copy an earlier start left on the SD card will do. */
        if (kept && own_char_file(chars, false)) {
            own_rom_ok[2] = true;
            own_char_how = "copy on the SD card";
            return true;
        }
        if (!own_rom_ok[0]) { own_char_how = "KERNAL not readable"; return true; }
        /* RAM boot: the 6510 was stopped somewhere. Start it afresh and let
           the KERNAL come up first. The same if it did not work. */
        if (kept) m.say("Reading the C64's character ROM (once): restarting the native C64...\n");
        const int got = read_own_chars(chars, kept);
        if (got < 0) return false;
        if (!got) return true;
        own_char_how = "read";
        own_rom_ok[2] = true;
        own_char_file(chars, true);
        return true;
    }

    /* The C64's own clock tells PAL (985 kHz) from NTSC (1023 kHz). The
       picture is the same kind unless the menu says otherwise. */
    void video_set()
    {
        u32 khz = rad_get_status().phi2_khz;
        if (!khz) { bus_crit_enter(); if (!rad_measure_clock(&khz)) khz = 0; bus_crit_leave(); }
        const bool c64_is_ntsc = khz > 1004;
        const int want = ui.settings.video_std;
        c64_set_video(c64_is_ntsc ? C64_NTSC_HZ : C64_PAL_HZ, want ? want == 2 : c64_is_ntsc);
        rad_set_fast_clock(c64_is_ntsc);
        hdmi_sync.again(c64_ntsc ? 3600 : 3000);
        rk_fb_invalidate = 1;
        CString t; t.Format("C64 clock %u kHz: %s C64, %s picture.\n", khz, c64_is_ntsc ? "NTSC" : "PAL", c64_ntsc ? "NTSC" : "PAL");
        m.say(t);
    }

    bool take_bus()
    {
        if (rad_get_status().owned) { m.say("Keeping bus ownership.\n"); return true; }
        for (unsigned attempt = 0;; attempt++) {
            if (m.boot_commit) return false;
            u32 khz = 0;
            bus_crit_enter();
            bool clock = rad_measure_clock(&khz);
            bus_crit_leave();
            if (!clock) {
                m.message = "waiting for C64 clock (power on the C64)";
                if (attempt % 10 == 0) m.say("Waiting for the C64 clock (PHI2)...\n");
                for (int i = 0; i < 50; i++) { service_network(); CTimer::SimpleMsDelay(10); }
                continue;
            }
            CString t; t.Format("C64 clock %u kHz. Taking over in 3 s (C64 should be at READY)...\n", khz);
            m.say(t);
            for (int i = 0; i < 300; i++) { service_network(); CTimer::SimpleMsDelay(10); }
            bus_crit_enter();
            bool ok = rad_takeover(false);
            bus_crit_leave();
            if (ok) {
                t.Format("Bus taken after %u cycles; native VIC-II blanked.\n", rad_get_status().takeover_cycles);
                m.say(t);
                return true;
            }
            m.message = "no badline seen; is the C64 screen on (READY)?";
            m.say("No badline seen (C64 screen off?). Retrying...\n");
            for (int i = 0; i < 100; i++) { service_network(); CTimer::SimpleMsDelay(10); }
        }
    }


    /* ===================== menu (RAD button) ===================== */
    enum Key { KEY_NONE, KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_SELECT, KEY_BACK };
    static constexpr unsigned MENU_COL = 22, MENU_ROW = 4, MENU_W = 56, MENU_ROWS = 26;
    static constexpr unsigned MAX_ENTRIES = 512;
    struct Entry { char name[64]; bool dir; };
    static Entry entries[MAX_ENTRIES];
    static u8 prg_buffer[65536 + 2];
    static u8 sid_buffer[SID_FILE_MAX + 1];     /* the tune that plays (sidfile.c reads it again for each song) */
    static u8 crt_buffer[RK_FILE_MAX + 1];
    static u8 mod_buffer[MOD_FILE_MAX + 1];     /* the .mod file that plays, or the tape in the datasette: used where they are */
    static char disk_name[DRIVES][48], disk_path[DRIVES][256];   /* path: the file it came from, "" if it was sent over the network */
    static unsigned disk_serial[DRIVES];                  /* counts disks put in and taken out */
    /* A file or folder has a new name: the disk in drive 8 may be in it. */
    static void disk_moved(const char *from, const char *to, char (&name)[48], char (&file)[256])
    {
        const size_t f = strlen(from), t = strlen(to), l = strlen(file);
        if (l < f || strncmp(file, from, f) || (file[f] && file[f] != '/')) return;
        if (l - f + t >= sizeof file) { file[0] = 0; return; }
        memmove(file + t, file + f, l - f + 1);
        memcpy(file, to, t);
        const char *nm = file; for (const char *q = file; *q; q++) if (*q == '/') nm = q + 1;
        strncpy(name, nm, sizeof name - 1); name[sizeof name - 1] = 0;
    }
    static void disk_moved(const char *from, const char *to) { for (int u = 0; u < DRIVES; u++) disk_moved(from, to, disk_name[u], disk_path[u]); }
    static void forget_disk(int u = 0) { drive_unit[u]->eject(); disk_name[u][0] = disk_path[u][0] = 0; disk_serial[u]++; }
    static void note_disk(const char *path, bool file, int u = 0)
    {
        disk_serial[u]++;
        const char *nm = path; for (const char *q = path; *q; q++) if (*q == '/') nm = q + 1;
        strncpy(disk_name[u], nm, sizeof disk_name[u] - 1); disk_name[u][sizeof disk_name[u] - 1] = 0;
        disk_path[u][0] = 0;
        if (file && strlen(path) < sizeof disk_path[u]) strcpy(disk_path[u], path);
        FILINFO i;
        if (file && f_stat(path, &i) == FR_OK && (i.fattrib & AM_RDO)) drive_unit[u]->set_protect(true);
    }

    /* Stock or JiffyDOS KERNAL (and emulated 1541 DOS); resets the C64. */
    bool jiffy = false;
    void set_jiffy(bool on)
    {
#ifdef RK_HAVE_JIFFY
        jiffy = on;
#else
        (void)on;
#endif
        /* A ROM Set replaces ROMs chosen one by one (KERNAL and drive; all
           of them for the defaults, whose names are empty by now). */
        ui.settings.rom[UCE_ROM_KERNAL][0] = ui.settings.rom[UCE_ROM_1541][0] = 0;
        apply_roms();
        reset_c64();
    }

    /* Where a slot's ROM comes from: the ROM Set, the C64 or a file in
       rom_file. Null: not available. */
    static u8 rom_file[32769];
    /* DolphinDOS 2: its KERNAL takes the place of the chosen one, its drive ROM
       that of the first internal drive (with more RAM and a parallel cable). */
    bool dolphin_on = false;
    static inline u8 dolphin_kernal[8192];
    void put_kernal(const u8 *d) { c64_set_kernal(dolphin_on ? dolphin_kernal : d); }
    bool read_dolphin(char *err, unsigned n)
    {
        char path[64], e[64]; unsigned got; bool have = false;
        for (unsigned d = 0; d < 2 && sd_ok && !have; d++) {
            strcpy(path, d ? "SD:/flash/" : "SD:/roms/"); strcat(path, "dd2_kernal.rom");
            if (!read_file(path, rom_file, sizeof rom_file, &got, e, sizeof e) || got != sizeof dolphin_kernal) continue;
            memcpy(dolphin_kernal, rom_file, got);
            strcpy(path, d ? "SD:/flash/" : "SD:/roms/"); strcat(path, "dd2_1541.rom");
            have = read_file(path, rom_file, sizeof rom_file, &got, e, sizeof e) && got == 32768 && rom_file[0x7ffd] >= 0xa0
                && memcmp(rom_file, rom_file + 0x4000, 0x4000);      /* not a 16 KB ROM twice */
        }
        if (!have) { strncpy(err, "DolphinDOS 2 needs two files on the SD card: roms/dd2_kernal.rom (8K) and roms/dd2_1541.rom (32K).", n - 1); err[n - 1] = 0; }
        return have;
    }
    /* Without the reset of the C64 that has to follow. */
    bool apply_dolphin(bool on, char *err, unsigned n)
    {
#ifdef RK_HAVE_DOS1541
        if (on && !read_dolphin(err, n)) return false;
        dolphin_on = on;
        drive_set_dolphin(on ? rom_file : nullptr);
        apply_roms();
        return true;
#else
        (void)on; strncpy(err, "This kernel has no emulated drive.", n);
        return false;
#endif
    }
    bool set_dolphin(bool on, char *err, unsigned n)
    {
        if (!apply_dolphin(on, err, n)) return false;
        reset_c64();
        return true;
    }
    /* The 1581's ROM is never built in: a file in the card's roms or flash folder. */
    static inline u8 found_1581[32768];
    bool found_1581_ok = false, rom_1581_ok = false;
    bool find_1581()
    {
        static const char *const names[] = { "1581.rom", "1581.bin", "dos1581.rom", "dos1581-318045-02.bin", "JiffyDOS_1581.bin" };
        if (found_1581_ok || !sd_ok) return found_1581_ok;
        for (unsigned d = 0; d < 2; d++) for (const char *name : names) {
            char path[64], e[64]; unsigned got;
            strcpy(path, d ? "SD:/flash/" : "SD:/roms/"); strcat(path, name);
            if (!read_file(path, rom_file, sizeof rom_file, &got, e, sizeof e) || got != sizeof found_1581) continue;
            memcpy(found_1581, rom_file, got);
            return found_1581_ok = true;
        }
        return false;
    }
    /* A 1581 ROM that reads PC disks (from the 1581-RAMBOard project): the
       chosen 1581 ROM if it can, else a file. JiffyDOS first, it is faster
       and works with any KERNAL. */
    bool pc_rom_ok = false;
    bool find_pc_rom()
    {
        static const char *const names[] = { "1581-fat12.rom", "JiffyDOS_1581-FAT12.bin", "1581-318045-02-16K-CBM-FAT12.bin", "1581-318045-02-8K-CBM-FAT12.bin" };
        char path[80], e[64]; unsigned got;
        if (pc_rom_ok) return true;
        if (!sd_ok) return false;
        for (unsigned i = 0; i < 9; i++) {
            if (!i) { if (!ui.settings.rom[UCE_ROM_1581][0]) continue; strncpy(path, ui.settings.rom[UCE_ROM_1581], sizeof path - 1); path[sizeof path - 1] = 0; }
            else { strcpy(path, i & 1 ? "SD:/roms/" : "SD:/flash/"); strcat(path, names[(i - 1) / 2]); }
            if (!read_file(path, rom_file, sizeof rom_file, &got, e, sizeof e) || got != sizeof found_1581 || !drive_rom_reads_pc(rom_file)) continue;
            for (const drive_ops *d : drive_unit) d->set_rom_pc(rom_file);
            return pc_rom_ok = true;
        }
        return false;
    }
    /* A 1581 ROM for HD disks (github.com/omnicron-c64/1581-hd-rom): the same way. */
    bool hd_rom_ok = false;
    bool find_hd_rom()
    {
        static const char *const names[] = { "1581-hd.rom", "1581-HD-REV02-27C256-32K.bin" };
        char path[80], e[64]; unsigned got;
        if (hd_rom_ok) return true;
        if (!sd_ok) return false;
        for (unsigned i = 0; i < 5; i++) {
            if (!i) { if (!ui.settings.rom[UCE_ROM_1581][0]) continue; strncpy(path, ui.settings.rom[UCE_ROM_1581], sizeof path - 1); path[sizeof path - 1] = 0; }
            else { strcpy(path, i & 1 ? "SD:/roms/" : "SD:/flash/"); strcat(path, names[(i - 1) / 2]); }
            if (!read_file(path, rom_file, sizeof rom_file, &got, e, sizeof e) || got != sizeof found_1581 || !drive_rom_reads_hd(rom_file)) continue;
            for (const drive_ops *d : drive_unit) d->set_rom_hd(rom_file);
            return hd_rom_ok = true;
        }
        return false;
    }
    /* Why this disk image cannot go into the drive, or null. A 1581 ROM that
       came onto the card since the start is taken here. */
    static const char *disk_problem(const u8 *img, unsigned bytes)
    {
        const int type = drive_image_type(img, bytes);
        if (type == 1541) return dos_rom_ok ? nullptr : no_dos_rom;
        if (type == 720) return s_this->find_pc_rom() ? nullptr : "A PC disk needs roms/1581-fat12.rom on the SD card.";
        if (type == 1600) return s_this->find_hd_rom() ? nullptr : "An HD disk needs roms/1581-hd.rom on the SD card.";
        if (!s_this->rom_1581_ok && s_this->find_1581()) s_this->put_rom(UCE_ROM_1581, found_1581);
        return s_this->rom_1581_ok ? nullptr : "A D81 needs a 1581 ROM (SD card: roms/1581.rom).";
    }
#ifdef RK_NO_ROMS
    /* Without built-in ROMs the default is the C64's own chip, else a file
       with one of these names in the card's roms or flash folder. */
    static inline u8 found_rom[4][16384];
    bool found_ok[4] = { false, false, false, false };
    bool find_rom(int slot)
    {
        static const char *const names[4][5] = {
            { "kernal.rom", "kernal.bin", "kernal.901227-03.bin", "901227-03.bin", "kernal" },
            { "basic.rom", "basic.bin", "basic.901226-01.bin", "901226-01.bin", "basic" },
            { "chargen.rom", "chargen.bin", "characters.901225-01.bin", "901225-01.bin", "chargen" },
            { "1541.rom", "1541.bin", "dos1541.rom", "dos1541-325302-01+901229-05.bin", "1541-II.251968-03.bin" },
        };
        if (!sd_ok) return false;
        for (unsigned d = 0; d < 2; d++) for (unsigned i = 0; i < 5; i++) {
            char path[64], e[64]; unsigned got;
            strcpy(path, d ? "SD:/flash/" : "SD:/roms/"); strcat(path, names[slot][i]);
            if (!read_file(path, rom_file, sizeof rom_file, &got, e, sizeof e) || got != rom_sizes[slot]) continue;
            memcpy(found_rom[slot], rom_file, got);
            return found_ok[slot] = true;
        }
        /* The copy of the C64's characters an earlier start has made. */
        return slot == UCE_ROM_CHAR && own_char_file(found_rom[slot], false) && (found_ok[slot] = true);
    }

    /* The C64 needs a KERNAL and BASIC. If one is missing, a program of our
       own runs in the KERNAL's place and says what to do. */
    bool rom_have[4] = { false, false, false, false };
    u8 real_kernal[8192];
    void check_roms()
    {
        if (rom_have[UCE_ROM_KERNAL] && rom_have[UCE_ROM_BASIC]) { put_kernal(real_kernal); return; }
        static u8 msg[8192];
        const char *lines[] = {
            "", "           K-Core Fusion 64", "", "",
            rom_have[UCE_ROM_KERNAL] ? "" : "  The KERNAL ROM is missing.",
            rom_have[UCE_ROM_BASIC] ? "" : "  The BASIC ROM is missing.",
            "",
            "  This version has no ROMs built in. It",
            "  reads them from your C64 at start, but",
            "  that did not work this time.", "",
            "  Switch the C64 and the Pi off and on",
            "  again. The C64 must show READY when",
            "  the Pi takes over.", "",
            "  Or put files in the folder roms on the",
            "  SD card:", "",
            "    kernal.rom   8192 bytes",
            "    basic.rom    8192 bytes",
            "    chargen.rom  4096 bytes",
            "    1541.rom    16384 bytes", "",
            "  The RAD button opens the menu.",
        };
        message_kernal(msg, lines, sizeof lines / sizeof lines[0]);
        c64_set_kernal(msg);
    }
#endif

    const u8 *rom_source(int slot, const char *src, char *err, unsigned n)
    {
        if (slot == UCE_ROM_1581 && !src[0]) {
            if (find_1581()) return found_1581;
            strncpy(err, "No 1581 ROM (SD card: roms/1581.rom).", n - 1); err[n - 1] = 0;
            return nullptr;
        }
#ifdef RK_NO_ROMS
        if (!src[0]) {
            if (slot < 3 && own_rom_ok[slot]) return own_rom_data[slot];
            if (found_ok[slot] || find_rom(slot)) return found_rom[slot];
            strncpy(err, "This ROM was not found. Put it in the folder roms on the SD card.", n - 1); err[n - 1] = 0;
            return nullptr;
        }
#endif
        if (!src[0]) {
#ifdef RK_HAVE_JIFFY
            if (slot == UCE_ROM_KERNAL && jiffy) return rom_kernal_jiffy;
#endif
#ifdef RK_HAVE_DOS1541
#ifdef RK_HAVE_JIFFY_1541
            if (slot == UCE_ROM_1541 && jiffy) return rom_dos1541_jiffy;
#endif
            if (slot == UCE_ROM_1541) return rom_dos1541;
#endif
            return slot == UCE_ROM_KERNAL ? rom_kernal : slot == UCE_ROM_BASIC ? rom_basic : slot == UCE_ROM_CHAR ? rom_chargen : nullptr;
        }
        if (!strcmp(src, "C64")) {
            if (slot < 3 && own_rom_ok[slot]) return own_rom_data[slot];
            strncpy(err, "This ROM was not read from the C64.", n);
            return nullptr;
        }
        unsigned got;
        if (!read_file(src, rom_file, sizeof rom_file, &got, err, n)) return nullptr;
        if (got != rom_sizes[slot]) { strncpy(err, "The file has the wrong size for this ROM.", n); return nullptr; }
        return rom_file;
    }
    void put_rom(int slot, const u8 *d)
    {
#ifdef RK_HAVE_DOS1541
        if (slot == UCE_ROM_1581) { rom_1581_ok = true; pc_rom_ok = false; for (const drive_ops *u : drive_unit) u->set_rom_1581(d); return; }
#endif
#ifdef RK_NO_ROMS
        rom_have[slot] = true;
        if (slot == UCE_ROM_1541) dos_rom_ok = true;
        if (slot == UCE_ROM_KERNAL) memcpy(real_kernal, d, sizeof real_kernal);
        if (slot == UCE_ROM_CHAR) memcpy(menu_font, d, sizeof menu_font);
#endif
        if (slot == UCE_ROM_KERNAL) put_kernal(d);
        else if (slot == UCE_ROM_BASIC) c64_set_basic(d);
        else if (slot == UCE_ROM_CHAR) c64_set_chargen(d);
#ifdef RK_HAVE_DOS1541
        else for (const drive_ops *u : drive_unit) u->set_rom(d);
#endif
    }
    /* All slots as the settings say; one that is missing falls back to the
       ROM Set (its setting stays, e.g. for a card that comes back). */
    void apply_roms()
    {
        char err[64];
        for (int i = 0; i < UCE_ROMS; i++) {
            const u8 *d = rom_source(i, ui.settings.rom[i], err, sizeof err);
            if (!d) d = rom_source(i, "", err, sizeof err);
            if (d) put_rom(i, d);
        }
#ifdef RK_NO_ROMS
        if (!rom_have[UCE_ROM_CHAR]) c64_set_chargen(menu_font);
        check_roms();
#endif
    }
    /* A PC disk has no first program to start: its directory instead. */
    static void type_load(char *to) { CString t; t.Format(drive_is_pc() ? "LOAD\"$\",%d\rLIST\r" : "LOAD\"*\",%d,1\rRUN\r", drive_get_device()); strcpy(to, t); }
    /* The emulated drive needs a ROM: as a 1541, or as a 1581 with a .d81 in it. */
    bool have_drive_rom()
    {
        return dos_rom_ok || drive_is_1581();
    }
    /* Change one slot. A file is copied to SD:/flash first, so it stays when
       a USB stick is removed. Emulation paused. */
    int set_rom(int slot, const char *src, char *err, unsigned n)
    {
#ifndef RK_HAVE_DOS1541
        if (slot >= UCE_ROM_1541) { strncpy(err, "This kernel has no emulated drive.", n); return -1; }
#endif
#ifdef RK_SHARE_TESTKEY
        if (!strcmp(src, "MISSING")) {           /* test: as if this ROM was found nowhere */
            rom_have[slot] = false;
            if (slot == UCE_ROM_1541) { set_drive(false); dos_rom_ok = false; }
            if (slot == UCE_ROM_CHAR) { plain_chargen(menu_font); c64_set_chargen(menu_font); }
            check_roms(); reset_c64();
            return 0;
        }
#endif
        const u8 *d = rom_source(slot, src, err, n);
        if (!d) return -1;
        char kept[64] = "";
        if (d == rom_file) {
            const char *base = src;
            for (const char *p = src; *p; p++) if (*p == '/') base = p + 1;
            if (strlen(base) + 11 > sizeof kept) { strncpy(err, "The file name is too long (52 letters at most).", n); return -1; }
            strcpy(kept, "SD:/flash/"); strcat(kept, base);
            FIL f; UINT w = 0;
            FRESULT r = f_open(&f, kept, FA_READ | FA_OPEN_EXISTING);
            if (r == FR_OK) {
                bool same = f_size(&f) == rom_sizes[slot];
                static u8 part[512];
                for (unsigned at = 0; same && at < rom_sizes[slot]; at += w)
                    if (f_read(&f, part, sizeof part, &w) != FR_OK || !w || memcmp(part, d + at, w)) same = false;
                f_close(&f);
                if (!same) { strncpy(err, "Flash has another file with this name.", n); return -1; }
            } else {
                r = f_open(&f, kept, FA_WRITE | FA_CREATE_NEW);
                if (r == FR_OK) { r = f_write(&f, d, rom_sizes[slot], &w); if (f_close(&f) != FR_OK) r = FR_DISK_ERR; }
                if (r != FR_OK || w != rom_sizes[slot]) { strncpy(err, "Could not copy the file to Flash.", n); return -1; }
            }
        } else strncpy(kept, src, sizeof kept - 1);
        strcpy(ui.settings.rom[slot], kept);
        put_rom(slot, d);
#ifdef RK_NO_ROMS
        check_roms();
#endif
        if (slot < UCE_ROM_1541) reset_c64();
        return 0;
    }

    /* Copy ROM from Real Drive: romcopy.asm reads it on the C64, the rest is
       here. The internal drives are off meanwhile. */
    struct { bool on, drive, drive2; unsigned gone; romcheck r; char path[64]; } rcopy = {};
    bool rom_copy_start(int device, char *err, unsigned n)
    {
        const char *why = !sd_ok ? "There is no SD card." : cart_type() >= 0 ? "Remove the cartridge first." : device < 8 || device > 11 ? "Wrong drive number." : nullptr;
        if (why) { strncpy(err, why, n - 1); err[n - 1] = 0; return false; }
        rom_copy_end();
        const bool d1 = *drive_unit[0]->enabled, d2 = *drive_unit[1]->enabled;
        if (d2) c64_set_drive2(false);
        if (d1) set_drive(false);
        reset_c64();
        memcpy(prg_buffer, rc_prg, sizeof rc_prg);
        prg_buffer[2 + RC_DEV - 0x801] = u8(device);
        pending_prg_bytes = sizeof rc_prg; pending_prg_run = true; pending_prg_frames = 150;
        rcopy = {}; rcopy.on = true; rcopy.drive = d1; rcopy.drive2 = d2;
        return true;
    }
    /* Also from reset_c64(): whatever ended the program. */
    void rom_copy_end()
    {
        if (!rcopy.on) return;
        rcopy.on = false;
        if (rcopy.drive) set_drive(true);
        if (rcopy.drive2) c64_set_drive2(true);
    }
    void rom_copy_say(int how, const char *t)
    {
        u8 *ram = c64_ram();
        strncpy((char *)ram + RC_TEXT, t, RC_TEXT_MAX - 1); ram[RC_TEXT + RC_TEXT_MAX - 1] = 0;
        ram[RC_ANSWER] = u8(how);
    }
    /* Core 0, which alone may use the SD card. */
    void rom_copy_tick()
    {
        if (!rcopy.on || *(volatile unsigned *)&pending_prg_frames) { rcopy.gone = 0; return; }
        const volatile u8 *ram = c64_ram();
        const bool ours = ram[RC_MAGIC] == 'K' && ram[RC_MAGIC + 1] == 'R' && ram[RC_MAGIC + 2] == 'C' && ram[RC_MAGIC + 3] == '1';
        const unsigned now = CTimer::Get()->GetTicks() | 1;
        if (ours) { rcopy.gone = 0; if (!ram[RC_REQUEST] || ram[RC_ANSWER]) return; }
        else if (!rcopy.gone) { rcopy.gone = now; return; }
        else if (now - rcopy.gone < 5 * HZ) return;     /* another program is there */
        if (!emu_pause(1000)) return;
        if (ours) rom_copy_step(); else rom_copy_end();
        emu_resume();
    }
    /* Emulation paused. */
    void rom_copy_step()
    {
        const u8 *ram = c64_ram();
        const u8 req = ram[RC_REQUEST];
        static const char any[] = "\r\rPRESS A KEY.";
        CString t;
        if (req == 3) { rom_copy_end(); reset_c64(); return; }
        if (req == 2) {
            char err[64] = "";
            const int slot = rcopy.r.drive == 1581 ? UCE_ROM_1581 : UCE_ROM_1541;
            if (ram[RC_KEY] != 'Y') t = "\r\rNOT CHANGED. ROM SETTINGS CAN\rCHANGE IT LATER.";
            else if (set_rom(slot, rcopy.path, err, sizeof err)) {
                for (char *p = err; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
                t.Format("\r\r%s", err);
            } else t = host.save_settings(&ui.settings) ? "\r\rTHE INTERNAL DRIVE USES IT NOW." : "\r\rUSED UNTIL YOU SWITCH OFF: THE\rSETTINGS CANNOT BE SAVED.";
            t.Append(any);
            rom_copy_say(2, t);
            return;
        }
        const char *why = req == 0x11 ? "NO DRIVE ANSWERS AT THIS NUMBER." : req == 0x12 ? "THE DRIVE STOPPED ANSWERING." : req == 0x13 ? "STOPPED." : nullptr;
        romcheck &r = rcopy.r;
        if (why || romcheck_look(ram + RC_DATA, ram[RC_FIRST], ram[RC_DIFFER], ram[RC_DIFFER + 1], &r, &why)) {
            t.Format("\r\r%s%s", why, any);
            rom_copy_say(2, t);
            return;
        }
        /* 1541.rom and 1581.rom are used without asking: not beside a ROM the
           card has for this drive already. */
        const u8 *have = nullptr;
#ifdef RK_NO_ROMS
        if (r.drive == 1541 && (found_ok[UCE_ROM_1541] || find_rom(UCE_ROM_1541))) have = found_rom[UCE_ROM_1541];
#endif
        if (r.drive == 1581 && find_1581()) have = found_1581;
        if (have && !memcmp(have, r.rom, r.bytes)) {
            t.Format("\r\rFOUND: %s\rCHECK: %s\r\rTHE SD CARD HAS THIS ROM ALREADY.%s", r.what, r.proven ? "OK" : "BOTH READS EQUAL", any);
            rom_copy_say(2, t);
            return;
        }
        if (have && !strstr(r.file, "jiffy")) romcheck_other_name(&r);
        /* Never over another file. */
        f_mkdir("SD:/roms");
        bool old = false, ok = true;
        for (int i = 0; i < 2; i++) {
            char e[64]; unsigned got = 0;
            if (i) romcheck_other_name(&r);
            strcpy(rcopy.path, "SD:/roms/"); strcat(rcopy.path, r.file);
            FILINFO fi;
            const FRESULT f = f_stat(rcopy.path, &fi);
            if (f == FR_NO_FILE || f == FR_NO_PATH) { ok = store_file(rcopy.path, r.rom, r.bytes); break; }
            old = f == FR_OK && fi.fsize == r.bytes && read_file(rcopy.path, rom_file, sizeof rom_file, &got, e, sizeof e) && got == r.bytes && !memcmp(rom_file, r.rom, got);
            if (old) break;
            ok = !i;                /* the second name is taken as well: cannot be */
        }
        char name[24]; strcpy(name, r.file);
        for (char *p = name; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
        if (!ok) t.Format("\r\rTHE SD CARD CANNOT BE WRITTEN.%s", any);
        else {
            t.Format("\r\rFOUND: %s\rCHECK: %s\r\r%s ROMS/%s\r", r.what, r.proven ? "OK" : "BOTH READS EQUAL, VERSION UNKNOWN", old ? "ALREADY ON THE CARD:" : "SAVED AS", name);
            if (strstr(r.what, "JIFFY")) t.Append("\rJIFFYDOS IS FAST ONLY WITH ITS KERNAL.\r");
            const bool fits = r.drive == 1541 || r.drive == 1581;
            t.Append(fits ? "\rUSE IT FOR THE INTERNAL DRIVE? (Y/N) " : "\rTHE INTERNAL DRIVE CANNOT USE IT.");
            if (!fits) t.Append(any);
            rom_copy_say(fits ? 1 : 2, t);
            return;
        }
        rom_copy_say(2, t);
    }

    /* Emulated 1541 on or off; the real CIA 2 port gets the matching value. */
    void set_drive(bool on)
    {
        if (on && !have_drive_rom()) return;
        const u8 pra = c64_set_drive(on);
        set_real_pra(pra);
        if (on && ui.settings.drive2) c64_set_drive2(true);
    }
    void set_real_pra(u8 pra)
    {
        cia2_ddra = c64_real_ddra();
        bus_w(0xdd02, cia2_ddra);
        bus_w(0xdd00, pra);
        cia2_pra = pra;
        iec_last_out = 0xff;
    }
    /* Real devices on the serial port beside the internal drives. */
    void set_bus_share(bool on)
    {
        ui.settings.bus_share = on;
        set_real_pra(c64_share_bus(on));
    }
    /* The emulated printer: its bus side on core 2, the pages here. */
    static const char *prn_path(const char *name)
    {
        static CString t; t.Format("%s:/printer/%s", s_this->sd_ok ? "SD" : "Temp", name);
        return t;
    }
    void set_printer(const UceSettings &s)
    {
        static const prn_host h = {
            [](const char *n) { FILINFO i; const FRESULT r = f_stat(prn_path(n), &i); return r != FR_NO_FILE && r != FR_NO_PATH; },
            [](const char *n, const uint8_t *d, unsigned len) {
                f_mkdir(s_this->sd_ok ? "SD:/printer" : "Temp:/printer");
                char path[64]; strcpy(path, prn_path(n));
                return store_file(path, d, len);
            },
            [] { CScheduler::Get()->Yield(); } };
        static bool ready;
        if (!ready) { if (!s.printer) return; prn_init(&h); ready = true; }
        prn_setup(s.printer_type, s.printer_output, s.printer_lf != 0);
        c64_set_printer(s.printer != 0, s.printer_number);
    }
    /* SwiftLink modem: the 6551 on core 2 and the modem behind it (modem.c). */
    void set_modem(int mode, int at)
    {
        ui.settings.modem = mode; ui.settings.modem_at = at;
        c64_set_modem(mode, at & 2 ? 0xdf00 : 0xde00, at & 1);
        modem_enable(mode != 0);
    }
    static const char *modem_text()
    {
        static CString t;
        if (!c64_modem()) return "off";
        if (modem_stat.state == 0) return "ready";
        t.Format("%s %s:%u", modem_stat.state == 1 ? "dialling" : "connected to", modem_stat.host, unsigned(modem_stat.port));
        return t;
    }
    /* The second drive only runs beside the first: on, it switches that on too. */
    static constexpr const char *no_second = "The second drive needs the internal drive, and that has no ROM.";
    bool set_drive2(bool on)
    {
        ui.settings.drive2 = on;
        if (on && !drive_enabled) set_drive(true);
        c64_set_drive2(on);
        return !on || drive2_on();
    }
    unsigned pending_prg_bytes = 0, pending_prg_frames = 0;
    bool pending_prg_run = true;
    unsigned pending_type_frames = 0;
    char pending_type[64] = "";
    volatile bool released = false;

    static void bus_w(u16 a, u8 v) { bus_crit_enter(); rad_poke(a, v); bus_crit_leave(); }
    static u8 bus_r(u16 a) { bus_crit_enter(); u8 v = rad_peek(a); bus_crit_leave(); return v; }

    /* C64 keyboard (real CIA1), both joysticks and the RAD button. */
    Key read_key()
    {
        if (rad_button()) return KEY_BACK;
        key_column(0xff);
        const u8 joy = u8(~bus_r(0xdc00) | ~bus_r(0xdc01)) & 0x1f;
        key_column(0xfe); const u8 c0 = ~bus_r(0xdc01);
        key_column(0xfd); const u8 c1 = ~bus_r(0xdc01);
        key_column(0xbf); const u8 c6 = ~bus_r(0xdc01);
        key_column(0x7f); const u8 c7 = ~bus_r(0xdc01);
        key_column(0xff);
        const bool shift = (c1 & 0x80) || (c6 & 0x10);
        if ((joy & 0x01) || ((c0 & 0x80) && shift)) return KEY_UP;
        if ((joy & 0x02) || (c0 & 0x80)) return KEY_DOWN;
        if ((joy & 0x04) || ((c0 & 0x04) && shift)) return KEY_LEFT;
        if ((joy & 0x08) || (c0 & 0x04)) return KEY_RIGHT;
        if ((joy & 0x10) || (c0 & 0x02) || (c7 & 0x10)) return KEY_SELECT;
        if (c7 & 0x80) return KEY_BACK; /* RUN/STOP */
        return KEY_NONE;
    }

    /* One key event per press, with auto-repeat for held cursor keys. */
    Key wait_key()
    {
        static Key last = KEY_NONE;
        static unsigned held = 0;
        for (;;) {
            service_network();
            if (m.boot_commit) return KEY_BACK;
            CTimer::SimpleMsDelay(20);
            const Key k = read_key();
            if (k == KEY_NONE) { last = KEY_NONE; held = 0; continue; }
            if (k != last) { last = k; held = 0; return k; }
            held++;
            if ((k == KEY_UP || k == KEY_DOWN) && held > 20 && held % 4 == 0) return k;
        }
    }

    void text_at(unsigned row, unsigned col, const char *t, bool selected = false, unsigned width = MENU_W)
    {
        char line[128];
        unsigned n = 0;
        line[n++] = ' ';
        for (unsigned i = 0; t[i] && n < width - 1 && n < sizeof line - 1; i++) line[n++] = t[i];
        while (n < width && n < sizeof line - 1) line[n++] = ' ';
        line[n] = 0;
        CString s;
        s.Format("\x1b[%u;%uH%s%s\x1b[0m", row + 1, col + 1, selected ? "\x1b[7m\x1b[1m" : "\x1b[0m", line);
        screen.Write((const char *)s, s.GetLength());
    }

    void draw_frame(const char *title, const char *help)
    {
        text_at(MENU_ROW, MENU_COL, "", false);
        CString t; t.Format("K-Core Fusion 64 - %s", title);
        text_at(MENU_ROW + 1, MENU_COL, t, true);
        text_at(MENU_ROW + 2, MENU_COL, "", false);
        for (unsigned r = 3; r < MENU_ROWS - 2; r++) text_at(MENU_ROW + r, MENU_COL, "", false);
        text_at(MENU_ROW + MENU_ROWS - 2, MENU_COL, help, false);
        text_at(MENU_ROW + MENU_ROWS - 1, MENU_COL, "", false);
    }

    void show_message(const char *title, const char *msg)
    {
        draw_frame(title, "Press any key");
        text_at(MENU_ROW + 4, MENU_COL, msg);
        wait_key();
    }

    static bool has_ext(const char *n, const char *ext)
    {
        unsigned l = strlen(n);
        if (l < 4) return false;
        const char *e = n + l - 4;
        return e[0] == '.' && (e[1] | 32) == ext[0] && (e[2] | 32) == ext[1] && (e[3] | 32) == ext[2];
    }
    static bool has_prg_ext(const char *n) { return has_ext(n, "prg") || has_ext(n, "sid") || has_ext(n, "mod") || has_ext(n, "med") || has_ext(n, "tap") || has_ext(n, "crt") || has_ext(n, "d8h") || has_ext(n, "d81") || has_ext(n, "d64") || has_ext(n, "g64") || has_ext(n, "ima") || has_ext(n, "imd"); }
    static bool has_disk_ext(const char *n) { return has_ext(n, "d8h") || has_ext(n, "d81") || has_ext(n, "d64") || has_ext(n, "g64") || has_ext(n, "ima") || has_ext(n, "imd") || has_ext(n, "img"); }

    static int entry_cmp(const Entry &a, const Entry &b)
    {
        if (a.dir != b.dir) return a.dir ? -1 : 1;
        for (unsigned i = 0;; i++) {
            char x = a.name[i], y = b.name[i];
            if (x >= 'a' && x <= 'z') x -= 32;
            if (y >= 'a' && y <= 'z') y -= 32;
            if (x != y || !x) return x - y;
        }
    }

    unsigned read_dir(const char *path)
    {
        unsigned n = 0;
        DIR dir; FILINFO info;
        if (strcmp(path, "SD:/")) { strcpy(entries[n].name, ".."); entries[n].dir = true; n++; }
        /* FatFs refuses a trailing slash except on the root ("SD:/"). */
        char dpath[256];
        strncpy(dpath, path, sizeof dpath - 1); dpath[sizeof dpath - 1] = 0;
        size_t dl = strlen(dpath);
        if (dl > 4 && dpath[dl - 1] == '/') dpath[dl - 1] = 0;
        const FRESULT ro = f_opendir(&dir, dpath);
        m.menu_dir_calls++; m.menu_dir_open = int(ro); m.menu_dir_seen = 0; m.menu_dir_n = 0;
        strncpy(m.menu_dir_path, path, sizeof m.menu_dir_path - 1);
        if (ro != FR_OK) return n;
        while (n < MAX_ENTRIES && f_readdir(&dir, &info) == FR_OK && info.fname[0]) {
            m.menu_dir_seen++;
            if (info.fattrib & (AM_HID | AM_SYS)) continue;
            const bool d = info.fattrib & AM_DIR;
            if (!d && !has_prg_ext(info.fname)) continue;
            if (strlen(info.fname) >= sizeof entries[n].name) continue;
            strcpy(entries[n].name, info.fname); entries[n].dir = d; n++;
        }
        f_closedir(&dir);
        m.menu_dir_n = n;
        /* insertion sort: directories first, then names */
        const unsigned first = strcmp(path, "SD:/") ? 1 : 0;
        for (unsigned i = first + 1; i < n; i++) {
            Entry e = entries[i]; unsigned j = i;
            while (j > first && entry_cmp(e, entries[j - 1]) < 0) { entries[j] = entries[j - 1]; j--; }
            entries[j] = e;
        }
        return n;
    }

    /* Returns true if a program was chosen and queued. */
    bool browse()
    {
        static char path[256] = "SD:/";
        unsigned sel = 0, top = 0;
        unsigned n = read_dir(path);
        const unsigned visible = MENU_ROWS - 6;
        for (;;) {
            draw_frame(path, "CRSR/joy move  RETURN/fire open  STOP back");
            if (!n) text_at(MENU_ROW + 3, MENU_COL, "(no .PRG/.CRT/.D64 files or folders here)");
            for (unsigned i = 0; i < visible && top + i < n; i++) {
                CString t; t.Format("%s%s", entries[top + i].name, entries[top + i].dir ? "/" : "");
                text_at(MENU_ROW + 3 + i, MENU_COL, t, top + i == sel);
            }
            const Key k = wait_key();
            m.browse_loops++; m.browse_n = n; m.browse_keys[m.browse_loops & 7] = unsigned(k);
            if (k == KEY_BACK) return false;
            if (!n) continue;
            if (k == KEY_UP && sel > 0) sel--;
            if (k == KEY_DOWN && sel + 1 < n) sel++;
            if (k == KEY_LEFT) sel = sel > visible ? sel - visible : 0;
            if (k == KEY_RIGHT) sel = sel + visible < n ? sel + visible : n - 1;
            if (sel < top) top = sel;
            if (sel >= top + visible) top = sel - visible + 1;
            if (k != KEY_SELECT) continue;
            const Entry &e = entries[sel];
            if (e.dir) {
                if (!strcmp(e.name, "..")) {
                    char *slash = last_slash(path);
                    if (slash && slash > path + 3) { *slash = 0; slash = last_slash(path); if (slash) slash[1] = 0; }
                } else if (strlen(path) + strlen(e.name) + 2 < sizeof path) {
                    strcat(path, e.name); strcat(path, "/");
                }
                n = read_dir(path); sel = top = 0;
                continue;
            }
            char file[320];
            CString f; f.Format("%s%s", path, e.name);
            strncpy(file, (const char *)f, sizeof file - 1); file[sizeof file - 1] = 0;
            FIL fil; UINT got = 0;
            if (f_open(&fil, file, FA_READ | FA_OPEN_EXISTING) != FR_OK) { show_message("Error", "Cannot open the file."); continue; }
            if (has_disk_ext(e.name)) {
#ifdef RK_HAVE_DOS1541
                /* Disk image: into the emulated 1541, which takes over device 8. */
                const FRESULT r = f_read(&fil, crt_buffer, sizeof crt_buffer, &got);
                f_close(&fil);
                if (r != FR_OK || got == sizeof crt_buffer) { show_message("Error", "Cannot read the file (or it is too large)."); continue; }
                char err[64];
                if (const char *why = disk_problem(crt_buffer, got)) { show_message("Disk not inserted", why); continue; }
                if (drive_insert(crt_buffer, got, err, sizeof err)) { show_message("Disk not inserted", err); continue; }
                note_disk(e.name, false);
                set_drive(true);
                return true;
#else
                f_close(&fil);
                show_message("No 1541", "This kernel was built without a 1541 ROM.");
                continue;
#endif
            }
            if (has_ext(e.name, "crt")) {
                /* Cartridge: attach it and cold-start the C64 into it. */
                const FRESULT r = f_read(&fil, crt_buffer, sizeof crt_buffer, &got);
                f_close(&fil);
                if (r != FR_OK || got == sizeof crt_buffer) { show_message("Error", "Cannot read the file (or it is too large)."); continue; }
                char err[64];
                if (attach_cart(crt_buffer, got, err, sizeof err)) { show_message("Cartridge not loaded", err); continue; }
                reset_c64();
                return true;
            }
            const FRESULT r = f_read(&fil, prg_buffer, sizeof prg_buffer, &got);
            f_close(&fil);
            if (r != FR_OK || got < 3) { show_message("Error", "Cannot read the file."); continue; }
            /* Cold-start the C64, then load and run once BASIC is ready. */
            reset_c64();
            pending_prg_bytes = got;
            pending_prg_frames = 150;
            return true;
        }
    }

    void reset_c64(bool pulse = true)
    {
        /* Real reset line: SID, CIAs and serial-bus drives start fresh.
           pulse = false: the line was already pulled (a reset button). */
        if (pulse) {
            bus_crit_enter();
            rad_reset_pulse(reset_pulse_cycles);
            bus_crit_leave();
        }
        nv_regs_lost = 1;
        for (u16 r = 0xd400; r <= 0xd418; r++) { bus_w(r, 0); sid_shadow[r & 0x1f] = 0; }
        if (const u16 b = c64_sid2()) for (u16 r = 0; r <= 0x18; r++) { bus_w(b + r, 0); sid2_shadow[r] = 0; }
        memset(cia1_shadow, 0, sizeof cia1_shadow);
        iec_last_out = 0xff;
        cia2_pra = 0; cia2_ddra = 0; cia2_pra_known = true;   /* CIA reset state */
        m.pending_keys[0] = 0;
        pending_prg_frames = pending_sid_frames = pending_mod_frames = 0;
        mod_stop();
        if (sid_playing) { sid_stop(); sids_apply(ui.settings); audio_set(ui.settings.sid1_hdmi, ui.settings.sid_model, ui.settings.sampler); }
        vicii_kawari_restore_defaults();  /* palette as at power-up (a real reset keeps it) */
        pending_type_frames = 0;
        if (ui.settings.composite) { vicii_kawari_set_color_mode(1); vicii_color_update_palette(nullptr); }
        c64_reset();
        rom_copy_end();
    }

    /* ===================== UCE-style menu (ucemenu.cpp) ===================== */
    /* Full C64 keyboard scan (real CIA1), both joysticks, the RAD button. */
    /* Late readings show all keys pressed (see io_read): not used. */
    static u8 key_r(u16 a)
    {
        for (unsigned tries = 0; tries < 8; tries++) {
            const u8 v = bus_r(a);
            if (!rad_read_late) return v;
            keys_misread++; keys_late[rad_read_late & 3]++;
        }
        keys_unsure++;
        return 0xff;
    }
    /* Select keyboard columns (0 bits). CIA1's outputs only pull high
       weakly, and they are joystick port 2 as well: with a controller there
       the column before can stay low for a while, and its keys show in this
       one too (cursor down as left SHIFT: up). So wait until $DC00 reads
       back what was written, and 20 us at least; 60 us at most, as a held
       joystick direction keeps its line low. */
    static void key_column(u8 v)
    {
        const u64 us = pmu_hz / 1000000, t = pmu();
        bus_w(0xdc00, v);
        if (key_r(0xdc00) != v) {
            keys_slow++;
            while (key_r(0xdc00) != v && pmu() - t < 60 * us) { }
            const u32 took = u32((pmu() - t) / us);
            if (took > keys_slow_us) keys_slow_us = took;
        }
        while (pmu() - t < 20 * us) { }
    }
    UceKey scan_key()
    {
        UceKey k = { UK_NONE, 0, false };
        if (rad_button()) { k.code = UK_MENU; return k; }
        if (m.menu_close) { m.menu_close = false; k.code = UK_MENU; return k; }
        if (usbin_take_events(USBIN_MENU)) { k.code = UK_MENU; return k; }
        if (const unsigned b = usbin_mouse_buttons()) { k.code = b & 1 ? UK_RETURN : UK_STOP; return k; }
        key_column(0xff);
        const u8 joy = u8((u8(~key_r(0xdc00) | ~key_r(0xdc01)) | usbin_joy(1) | usbin_joy(2)) & 0x1f);
        if (joy & 0x01) { k.code = UK_UP; return k; }
        if (joy & 0x02) { k.code = UK_DOWN; return k; }
        if (joy & 0x04) { k.code = UK_LEFT; return k; }
        if (joy & 0x08) { k.code = UK_RIGHT; return k; }
        if (joy & 0x10) { k.code = UK_RETURN; return k; }
        u8 c[8];
        for (unsigned i = 0; i < 8; i++) {
            const u8 v = u8(~(1u << i));
            bus_w(0xdc00, v);
            const u8 early = u8(~key_r(0xdc01));         /* only counted: what a reading without the wait gives */
            key_column(v);
            c[i] = u8(~key_r(0xdc01));
            if (early != c[i]) { keys_early++; keys_early_last = i << 16 | u32(early) << 8 | c[i]; }
        }
        bus_w(0xdc00, 0xff);
        for (unsigned i = 0; i < 8; i++) c[i] |= u8(usbin_matrix() >> (i * 8));
        const bool shift = (c[1] & 0x80) || (c[6] & 0x10);
        k.cbm = (c[7] & 0x20) != 0;
        static const int row0[8] = { UK_DEL, UK_RETURN, UK_RIGHT, UK_F7, UK_F1, UK_F3, UK_F5, UK_DOWN };
        static const int row0s[8] = { UK_INS, UK_RETURN, UK_LEFT, UK_F8, UK_F2, UK_F4, UK_F6, UK_UP };
        for (unsigned b = 0; b < 8; b++) if (c[0] & (1u << b)) { k.code = shift ? row0s[b] : row0[b]; return k; }
        if (c[6] & 0x08) { k.code = UK_HOME; return k; }
        if (c[7] & 0x80) { k.code = UK_STOP; return k; }
        if (c[7] & 0x02) { k.code = UK_STOP; return k; }   /* left arrow */
        if (c[7] & 0x10) { k.code = UK_SPACE; return k; }
        static const char keymap[8][9] = {
            "", "3wa4zse\0", "5rd6cftx", "7yg8bhuv", "9ij0mkon", "+pl-.:@,", "\0*;\0\0=\0/", "1\0\0" "2\0\0q\0",
        };
        for (unsigned r = 1; r < 8; r++)
            for (unsigned b = 0; b < 8; b++)
                if ((c[r] & (1u << b)) && keymap[r][b]) {
                    char ch = keymap[r][b];
                    if (shift && ch >= 'a' && ch <= 'z') ch = char(ch - 32);
                    else if (shift) for (const char *q = "1!2\"3#4$5%6&7'8(9):[;],<.>/?"; *q; q += 2) if (*q == ch) { ch = q[1]; break; }
                    k.code = UK_CHAR; k.ch = ch; return k;
                }
        k.cbm = false;
        return k;
    }

    /* One event per press; held cursor keys repeat. */
    UceKey menu_key(bool watch_drives)
    {
        static UceKey last = { UK_NONE, 0, false };
        static unsigned held = 0;
        for (;;) {
            service_network();
            if (m.boot_commit) { UceKey k = { UK_MENU, 0, false }; return k; }
            /* 20 ms between key scans, with the network kept going */
            for (const u64 t = pmu(); pmu() - t < pmu_hz / 50; ) { service_network(); CTimer::SimpleusDelay(200); }
            static u64 soc_at;
            if (pmu() - soc_at > pmu_hz) { soc_at = pmu(); read_soc(); }
            play_step();
            watch_usb();
            if (drives_changed && watch_drives) { drives_changed = false; UceKey d = { UK_DRIVES, 0, false }; return d; }
            if (const int w = usbin_take_wheel()) { UceKey u = { w > 0 ? UK_UP : UK_DOWN, 0, false }; return u; }
            UceKey k = scan_key();
            if (k.code == UK_NONE) { last = k; held = 0; continue; }
            if (k.code != UK_MENU && (k.code != last.code || k.ch != last.ch || k.cbm != last.cbm)) {
                /* A new key counts when a second look sees it too. */
                CTimer::SimpleusDelay(1000);
                const UceKey again = scan_key();
                if (again.code == UK_MENU) k = again;
                else if (again.code != k.code || again.ch != k.ch || again.cbm != k.cbm) { keys_misread++; continue; }
            }
            if (k.code != last.code || k.ch != last.ch || k.cbm != last.cbm) { last = k; held = 0; return k; }
            held++;
            const bool rep = k.code == UK_UP || k.code == UK_DOWN || k.code == UK_LEFT || k.code == UK_RIGHT || k.code == UK_F1 || k.code == UK_F7 || k.code == UK_DEL;
            if (rep && held > 20 && held % 4 == 0) return k;
        }
    }

    /* Menu colours: GPU palette entries 240-255 hold the C64 colours while
       the menu covers the picture; afterwards the picture's own entries are
       uploaded again. */
    static constexpr u8 MENU_PAL = 240;
    void menu_palette(bool on)
    {
        CBcmFrameBuffer *fb = screen.GetFrameBuffer();
        if (on) {
            static const u32 pepto[16] = {
                0x000000, 0xffffff, 0x68372b, 0x70a4b2, 0x6f3d86, 0x588d43, 0x352879, 0xb8c76f,
                0x6f4f25, 0x433900, 0x9a6759, 0x444444, 0x6c6c6c, 0x9ad284, 0x6c5eb5, 0x959595,
            };
            for (unsigned i = 0; i < 16; i++) {
                const u32 c = pepto[i];
                fb->SetPalette32(u8(MENU_PAL + i), ((c >> 16) & 0xff) | (c & 0xff00) | ((c & 0xff) << 16) | 0xff000000u);
            }
            fb->UpdatePalette();
        } else {
#ifdef RK_MC
            for (unsigned w = 0; w < 8; w++) __atomic_store_n(&rk_pal_dirty[w], 0xffffffffu, __ATOMIC_RELEASE);
#endif
            update_lut();
        }
    }

    bool read_file(const char *path, u8 *buf, unsigned max, unsigned *got, char *err, unsigned n)
    {
        FIL fil; UINT g = 0;
        if (f_open(&fil, path, FA_READ | FA_OPEN_EXISTING) != FR_OK) { strncpy(err, "cannot open the file", n); return false; }
        const FRESULT r = f_read(&fil, buf, max, &g);
        f_close(&fil);
        if (r != FR_OK) { strncpy(err, "cannot read the file", n); return false; }
        if (g == max) { strncpy(err, "file too large", n); return false; }
        *got = g;
        return true;
    }

    static void fatfs_path(const char *p, char *out, unsigned n)
    {
        /* FatFs refuses a trailing slash except on the root ("SD:/"). */
        strncpy(out, p, n - 1); out[n - 1] = 0;
        const size_t l = strlen(out);
        if (l > 4 && out[l - 1] == '/') out[l - 1] = 0;
    }

    /* TEMP: is a RAM disk, formatted at every start. USB sticks are mounted
       when they are found: at the start, or by watch_usb(). */
    void start_volumes()
    {
        static u8 work[4096];
        const MKFS_PARM opt = { FM_FAT32 | FM_SFD, 0, 0, 0, 512 };
        const bool ok = vol_ram_start() && f_mkfs("TEMP:", &opt, work, sizeof work) == FR_OK && f_mount(&fs_temp, "TEMP:", 1) == FR_OK;
        m.say(ok ? "RAM disk ready (/Temp).\n" : "No RAM disk.\n");
        static const char v[4][6] = { "USB0:", "USB1:", "USB2:", "USB3:" };
        for (int i = 0; i < 4; i++) f_mount(&fs_usb[i], v[i], 0);
        check_usb();
        if (sd_ok) f_mkdir("SD:/flash");
    }
    void find_usb()
    {
        if (!usb_ok) return;
        const u64 t0 = pmu();
        usb.ReScanDevices();
        check_usb();
        usbwatch.scan_ms = u32((pmu() - t0) * 1000 / pmu_hz);
    }
    /* Called often: asks one USB port every 100 ms whether something was
       plugged in or pulled out. Takes about a second when a stick comes. */
    u64 watch_next = 0, rescan_at = 0;
    bool drives_changed = false;
    u64 ask_at = 0;
    void watch_usb()
    {
        const u64 now = pmu();
        if (!usb_ok || now < watch_next) return;
        watch_next = now + pmu_hz / 10;
        input_leds();
        usb_poll_again();
        if (rescan_at && now >= rescan_at) { rescan_at = 0; find_usb(); drives_changed = true; return; }
        if (umsd_stat.waiting && now >= ask_at) {
            ask_at = now + pmu_hz;
            if (umsd_again()) { check_usb(); drives_changed = true; }
            return;
        }
        usbwatch_event e;
        unsigned tries = 0;
        do e = usb_watch_step(); while (e == USBWATCH_NEXT && ++tries < 16);
        if (e == USBWATCH_ADDED) rescan_at = now + pmu_hz * 3 / 10;     /* contacts settle */
        if (e == USBWATCH_ADDED || e == USBWATCH_REMOVED) { check_usb(); drives_changed = true; }
        const u32 us = u32((pmu() - now) * 1000000 / pmu_hz);
        if (us > usbwatch.max_us) usbwatch.max_us = us;
    }
    /* USB keyboards and mice: take their reports. Called after every change on the bus. */
    template<unsigned N> static void key_status(unsigned char mods, const unsigned char keys[6]) { usbin_key_report(N, mods, keys); }
    static void mouse_status(unsigned buttons, int dx, int dy, int wheel) { usbin_mouse_report(buttons, dx, dy, wheel); }
    CUSBKeyboardDevice *kbd[USBIN_KEYBOARDS] = {};
    CMouseDevice *mice[2] = {};
    int kbd_led = -1;
    bool has_kbd() const { for (auto *d : kbd) if (d) return true; return false; }
    bool has_mouse() const { for (auto *d : mice) if (d) return true; return false; }
    void check_input()
    {
        static TKeyStatusHandlerRaw *const handler[USBIN_KEYBOARDS] = { key_status<0>, key_status<1>, key_status<2>, key_status<3> };
        bool gone = false;
        for (unsigned i = 0; i < USBIN_KEYBOARDS; i++) {
            auto *d = static_cast<CUSBKeyboardDevice *>(CDeviceNameService::Get()->GetDevice("ukbd", i + 1, FALSE));
            if (d == kbd[i]) continue;
            if (kbd[i]) gone = true;
            if (d) { d->RegisterKeyStatusHandlerRaw(handler[i]); kbd_led = -1; }
            kbd[i] = d;
        }
        for (unsigned i = 0; i < 2; i++) {
            auto *d = static_cast<CMouseDevice *>(CDeviceNameService::Get()->GetDevice("mouse", i + 1, FALSE));
            if (d == mice[i]) continue;
            if (mice[i]) gone = true;
            if (d) d->RegisterStatusHandler(mouse_status);
            mice[i] = d;
        }
        if (gone) usbin_release_all();
        usbin_mouse_present(has_mouse());
    }
    void play_step()                       /* test: see /usbin */
    {
        static u64 next; static bool down;
        if (!usb_play[0] || pmu() < next) return;
        next = pmu() + pmu_hz / 25;
        u8 none[6] = {}, key[6] = {};
        if (down) { down = false; usbin_key_report(USBIN_KEYBOARDS - 1, 0, none); return; }
        const char *p = usb_play + usb_play_pos;
        if (strlen(p) < 4) { usb_play[0] = 0; return; }
        const auto hex = [](const char *h) { char t[3] = { h[0], h[1], 0 }; return u8(parse_num(t, 16)); };
        key[0] = hex(p + 2); usbin_key_report(USBIN_KEYBOARDS - 1, hex(p), key);
        usb_play_pos += 4; down = true;
    }
    void input_leds()                      /* Caps Lock light = SHIFT LOCK */
    {
        const int on = usbin_caps();
        if (on == kbd_led || !has_kbd()) return;
        kbd_led = on;
        for (auto *d : kbd) if (d) d->SetLEDs(on ? LED_CAPS_LOCK : 0);
    }
    void check_usb()
    {
        check_input();
        for (unsigned i = 0; i < 4; i++) {
            char v[] = "USB0:"; v[3] = char('0' + i);
            if (!vol_present(VOL_USB0 + i)) { usb_mount[i] = -1; continue; }
            if (usb_mount[i] >= 0 && vol_opened(VOL_USB0 + i)) continue;     /* known stick: leave its open files alone */
            usb_mount[i] = int(f_mount(&fs_usb[i], v, 1));
            vol_describe(VOL_USB0 + i, &usb_format[i]);
        }
    }
    static unsigned volumes()
    {
        unsigned mask = s_this->sd_ok ? 1 : 0;
        for (unsigned i = VOL_TEMP; i < VOL_COUNT; i++) if (vol_present(i)) mask |= 1u << i;
        return mask;
    }

    /* ---- UCI commands' files (uci.c, core 0) ---- */
    static FIL uci_fil[UCI_FILES];
    static DIR uci_dir;
    static void uci_info(const FILINFO &i, uci_finfo *fi)
    {
        fi->size = i.fsize > 0xffffffffu ? 0xffffffffu : u32(i.fsize); fi->date = i.fdate; fi->time = i.ftime; fi->attrib = i.fattrib;
        strncpy(fi->name, i.fname, sizeof fi->name - 1); fi->name[sizeof fi->name - 1] = 0;
    }
    static int uf_open(unsigned h, const char *p, u8 mode) { return f_open(&uci_fil[h], p, mode); }
    static int uf_close(unsigned h) { return f_close(&uci_fil[h]); }
    static int uf_read(unsigned h, void *b, u32 n, u32 *got) { UINT g = 0; const int r = f_read(&uci_fil[h], b, n, &g); *got = g; return r; }
    static int uf_write(unsigned h, const void *b, u32 n, u32 *put) { UINT g = 0; const int r = f_write(&uci_fil[h], b, n, &g); *put = g; return r; }
    static int uf_seek(unsigned h, u32 pos) { return f_lseek(&uci_fil[h], pos); }
    static int uf_stat(const char *p, uci_finfo *fi) { FILINFO i; const int r = f_stat(p, &i); if (r == FR_OK) uci_info(i, fi); return r; }
    static int uf_remove(const char *p) { return f_unlink(p); }
    static int uf_rename(const char *a, const char *b) { return f_rename(a, b); }
    static int uf_mkdir(const char *p) { return f_mkdir(p); }
    static int uf_opendir(const char *p) { return f_opendir(&uci_dir, p); }
    static int uf_readdir(uci_finfo *fi) { FILINFO i; const int r = f_readdir(&uci_dir, &i); if (r == FR_OK) uci_info(i, fi); return r; }
    static void uf_closedir() { f_closedir(&uci_dir); }
    static void uf_yield() { s_this->service_network(); }
    static const char *uf_home() { return s_this->ui.settings.home; }
#ifdef RK_HAVE_DOS1541
    static bool uf_drive_on(int u) { return *drive_unit[u]->enabled; }
    static int uf_mount(const char *p, int u)
    {
        char err[64]; unsigned got;
        if (!emu_pause(5000)) return -1;            /* also guards crt_buffer */
        int r = s_this->read_file(p, crt_buffer, sizeof crt_buffer, &got, err, sizeof err) && !disk_problem(crt_buffer, got) ? drive_unit[u]->insert(crt_buffer, got, err, sizeof err) : -1;
        if (!r) {
            note_disk(p, true, u);
            if (!drive_enabled) s_this->set_drive(true);
        }
        emu_resume();
        return r;
    }
    static void uf_unmount(int u)
    {
        if (!emu_pause(5000)) return;
        forget_disk(u);
        emu_resume();
    }
#else
    static bool uf_drive_on(int) { return false; }
    static int uf_mount(const char *, int) { return -1; }
    static void uf_unmount(int) { }
#endif
    static bool uf_get_time(int t[7])
    {
        CTime c; c.Set(CTimer::Get()->GetTime());
        if (c.GetYear() < 2020) return false;       /* the Pi has no clock chip: not set yet */
        const int v[7] = { int(c.GetYear()), int(c.GetMonth()), int(c.GetMonthDay()), int(c.GetWeekDay()),
                           int(c.GetHours()), int(c.GetMinutes()), int(c.GetSeconds()) };
        memcpy(t, v, sizeof v);
        return true;
    }
    static bool uf_set_time(const int t[7])
    {
        CTime c;
        return c.SetDate(unsigned(t[2]), unsigned(t[1]), unsigned(t[0])) && c.SetTime(unsigned(t[4]), unsigned(t[5]), unsigned(t[6]))
            && CTimer::Get()->SetTime(unsigned(c.Get()));
    }
    /* Control target: settings for this session (the card is not written). */
    static void uf_option(int opt, int v, const char *text)
    {
        static int reu_on = -1, reu_idx = -1;
        UceSettings &s = s_this->ui.settings;
        switch (opt) {
        case UCI_OPT_REU_ON: reu_on = v; return;
        case UCI_OPT_REU_SIZE: reu_idx = v; return;
        case UCI_OPT_REU_IMAGE: strncpy(s.reu_image, text, sizeof s.reu_image - 1); s.reu_image[sizeof s.reu_image - 1] = 0; return;
        case UCI_OPT_REU_OFFSET: s.reu_offset = v ? 64 << v : 0; return;
        case UCI_OPT_CPU_MHZ: {
            static const u8 mhz[17] = { 1, 2, 3, 4, 5, 6, 8, 10, 12, 14, 16, 20, 24, 32, 40, 48, 64 };
            c64_set_turbo(mhz[v <= 16 ? v : 0]); return;
        }
        case UCI_OPT_TURBO: c64_set_turbo_mode(v); return;
        case UCI_OPT_BADLINE: c64_set_badline(v != 0); return;
        }
        if (!emu_pause(5000)) return;
        if (opt == UCI_OPT_SAMPLER) c64_set_sampler(v != 0);
#ifdef RK_HAVE_DOS1541
        if (opt == UCI_OPT_DRIVE && (v != 0) != drive_enabled) s_this->set_drive(v != 0);
        if (opt == UCI_OPT_DRIVE2 && (v != 0) != drive2_on()) s_this->set_drive2(v != 0);
#endif
        if (opt == UCI_OPT_APPLY) {
            const unsigned was = reu_get_size();
            unsigned kb = reu_idx >= 0 ? 128u << reu_idx : was ? was : 2048;
            if (reu_on == 0 || (reu_on < 0 && !was)) kb = 0;
            if (kb != was) reu_set_size(kb);
            reu_on = reu_idx = -1;
        }
        emu_resume();
    }
    static void uf_palette(int op, int i, u8 *p)
    {
        if (op == UCI_PAL_GET) {
            for (int k = 0; k < 48; k++) p[k] = u8(c64_palette_rgb[k / 3] >> (16 - k % 3 * 8));
            return;
        }
        uci_colours(op, i, p);
    }
    static void uf_reu_image(const char **p, u32 *offs)
    {
        *p = s_this->ui.settings.reu_image; *offs = u32(s_this->ui.settings.reu_offset) * 1024;
    }
    static void uf_menu() { emu_menu_req = 1; }
    static void uf_reboot()
    {
        if (!emu_pause(5000)) return;
        c64_clear_ram(); s_this->reset_c64();
        emu_resume();
    }
    void uci_start()
    {
        static const uci_host h = { uf_open, uf_close, uf_read, uf_write, uf_seek, uf_stat, uf_remove, uf_rename, uf_mkdir,
                                    uf_opendir, uf_readdir, uf_closedir, uf_drive_on, uf_mount, uf_unmount, uf_home,
                                    uf_get_time, uf_set_time, uf_yield,
                                    volumes, uf_option, uf_palette, uf_reu_image, uf_menu, uf_reboot,
                                    ucinet_millis, ucinet_info, ucinet_open, ucinet_state, ucinet_recv, ucinet_send, ucinet_close };
        if (net_ok) ucinet_start(&net);
        uci_init(&h);
        static const modem_net mn = { ucinet_millis, ucinet_open, ucinet_state, ucinet_recv, ucinet_send, ucinet_close, ucinet_info, UCINET_MODEM };
        modem_init(&mn);
        static const nt_net tn = { ucinet_open, ucinet_state, ucinet_recv, ucinet_send, ucinet_close, UCINET_TIME };
        nt_start(&tn);
        rk_volumes = volumes;
        if (net_ok) stream_init(&emu_frame_seq);
        if (net_ok) ftpd_start({ this, [](void *k, unsigned i) { return static_cast<Kernel *>(k)->host.drive_name(i); },
            [](void *k, const char *p) { return static_cast<Kernel *>(k)->file_may_read(p); },
            [](void *k, const char *p, bool dir) { return static_cast<Kernel *>(k)->web_may_change(p, dir); },
            [](void *, const char *a, const char *b) { disk_moved(a, b); },
            [](void *k, uint64_t s) { const UceSettings &c = static_cast<Kernel *>(k)->ui.settings; return nt_offset(c.time_zone, c.time_summer, s); },
            &ui.settings.ftpd, ui.settings.rest_password });
    }
    void uci_run()
    {
        if (!uci_pending() && !uci.abort) return;
        const u64 t0 = pmu(); const bool cmd = uci.state == UCI_BUSY;
        uci_service();
        if (cmd) {
            uci_stat.last_us = u32((pmu() - t0) / (pmu_hz / 1000000));
            if (uci_stat.last_us > uci_stat.max_us) uci_stat.max_us = uci_stat.last_us;
        }
    }

    struct RadHost : public UceHost {
        Kernel &k;
        explicit RadHost(Kernel &kk) : k(kk) {}
        UceKey wait_key() override { return k.menu_key(watch_drives); }
        const char *drive_problem(const char *name) override {
            const unsigned i = (name[0] == 'U' || name[0] == 'u') ? unsigned(name[3] - '0') : 4;
            if (i > 3 || usb_mount[i] == 0) return nullptr;
            if (usb_mount[i] < 0) return "This stick is gone.";
            if (usb_mount[i] != FR_NO_FILESYSTEM) return "This stick cannot be read.";
            for (int j = 0; j < 4; j++) {
                if (!strncmp(usb_format[i].oem[j], "NTFS", 4)) return "This stick is NTFS. Please use FAT32 or exFAT.";
            }
            return "Unknown format. Please use FAT32 or exFAT.";
        }
        void show() override {
            CBcmFrameBuffer *fb = k.screen.GetFrameBuffer();
            u8 *base = (u8 *)(uintptr)fb->GetBuffer();
            const u32 pitch = fb->GetPitch();
            k.ui.render(base + tv.x, pitch, MENU_PAL, false, tv.skip, tv.composite ? tv.h : 0);
        }
        bool sd_ok() override { return k.sd_ok; }
        const char *drive_name(unsigned i) override {
            static const char *const all[] = { "Temp", "Flash", "SD", "USB0", "USB1", "USB2", "USB3" };
            static const u8 bit[] = { 1, 0, 0, 2, 3, 4, 5 };
            const unsigned have = volumes();
            for (unsigned j = 0; j < 7; j++) if ((have >> bit[j] & 1) && i-- == 0) return all[j];
            return nullptr;
        }
        unsigned list_dir(const char *path, UceEntry *out, unsigned max) override {
            char dp[256]; fatfs_path(path, dp, sizeof dp);
            DIR dir; FILINFO info;
            if (f_opendir(&dir, dp) != FR_OK) return 0;
            unsigned n = 0;
            while (n < max && f_readdir(&dir, &info) == FR_OK && info.fname[0]) {
                if (info.fattrib & (AM_HID | AM_SYS)) continue;
                if (strlen(info.fname) >= sizeof out[n].name) continue;
                strcpy(out[n].name, info.fname);
                out[n].dir = (info.fattrib & AM_DIR) != 0;
                out[n].size = u32(info.fsize);
                n++;
            }
            f_closedir(&dir);
            return n;
        }
        int read_start(const char *path, u8 *buf, unsigned max) override {
            FIL f; UINT got = 0;
            if (f_open(&f, path, FA_READ | FA_OPEN_EXISTING) != FR_OK) return -1;
            const FRESULT r = f_read(&f, buf, max, &got);
            f_close(&f);
            return r == FR_OK ? int(got) : -1;
        }
        void pair_code(char *code, char *address, unsigned n) override {
            address[0] = 0;
            CBcmRandomNumberGenerator rng;
            u32 r = rng.GetNumber() % 1000000;
            for (int i = 5; i >= 0; i--, r /= 10) code[i] = char('0' + r % 10);
            code[6] = 0;
            strcpy(pair_digits, code);
            pair_until = CTimer::Get()->GetUptime() + 600; pair_tries = 5;
            if (k.net_ok && k.net.IsRunning()) {
                CString ip, t; k.net.GetConfig()->GetIPAddress()->Format(&ip);
                t.Format("http://%s/", (const char *)ip);
                strncpy(address, t, n - 1); address[n - 1] = 0;
            }
        }
        int run_prg(const char *path, bool run, char *err, unsigned n) override {
            unsigned got;
            if (!k.read_file(path, prg_buffer, sizeof prg_buffer, &got, err, n)) return -1;
            if (got < 3) { strncpy(err, "file too short", n); return -1; }
            k.reset_c64();                  /* cold start, then load once BASIC is ready */
            k.pending_prg_bytes = got; k.pending_prg_run = run; k.pending_prg_frames = 150;
            return 0;
        }
        int play_sid(const char *path, unsigned song, char *err, unsigned n) override {
            unsigned got; sid_tune t;
            if (cart_type() >= 0) { strncpy(err, "remove the cartridge first", n - 1); err[n - 1] = 0; return -1; }
            if (!k.read_file(path, crt_buffer, sizeof crt_buffer, &got, err, n)) return -1;
            if (got > SID_FILE_MAX) { strncpy(err, "file too large", n - 1); err[n - 1] = 0; return -1; }
            if (sid_parse(crt_buffer, got, &t, err, n)) return -1;
            k.reset_c64();
            memcpy(sid_buffer, crt_buffer, got); k.sid_bytes = got;
            k.find_lengths(path);
            return k.sid_start(song, err, n);
        }
        int play_mod(const char *path, char *err, unsigned n) override {
            unsigned got;
            if (cart_type() >= 0) return no(err, n, "remove the cartridge first");
            if (!k.ui.settings.hdmi_audio) return no(err, n, no_mod_sound);
            mod_stop(); k.tape_out();       /* they use the buffer */
            if (!k.read_file(path, mod_buffer, sizeof mod_buffer, &got, err, n)) return -1;
            if (mod_check(mod_buffer, got, err, n)) return -1;
            k.reset_c64();
            return k.mod_start(got, err, n);
        }
        int insert_tape(const char *path, bool run, char *err, unsigned n) override {
            unsigned got;
            if (run) if (const char *why = no_tape_run()) return no(err, n, why);
            if (mod_playing) k.reset_c64();
            k.tape_out();
            if (!k.read_file(path, mod_buffer, sizeof mod_buffer, &got, err, n)) return -1;
            if (k.tape_put(got, path, err, n)) return -1;
            if (run) { k.reset_c64(); c64_tape_auto(); strcpy(k.pending_type, tape_keys); k.pending_type_frames = 150; }
            return 0;
        }
        void tape(int op) override { k.tape_do(op); }
        int mount_disk(const char *path, bool run, char *err, unsigned n) override {
#ifdef RK_HAVE_DOS1541
            unsigned got;
            if (!k.read_file(path, crt_buffer, sizeof crt_buffer, &got, err, n)) return -1;
            if (const char *why = disk_problem(crt_buffer, got)) { strncpy(err, why, n - 1); err[n - 1] = 0; return -1; }
            if (drive_unit[unit]->insert(crt_buffer, got, err, n)) return -1;
            note_disk(path, true, unit);
            if (unit) { if (!k.set_drive2(true)) return no(err, n, no_second); return 0; }
            k.set_drive(true);
            if (run) {
                c64_clear_ram();            /* Pirates shows garbage when it finds its own remains */
                k.reset_c64();
                k.type_load(k.pending_type);
                k.pending_type_frames = 150;
            }
            return 0;
#else
            (void)path; (void)run; strncpy(err, "no 1541 ROM in this kernel", n); return -1;
#endif
        }
        int attach_crt(const char *path, char *err, unsigned n) override {
            unsigned got;
            if (!k.read_file(path, crt_buffer, sizeof crt_buffer, &got, err, n)) return -1;
            if (k.attach_cart(crt_buffer, got, err, n)) return -1;
            k.reset_c64();
            return 0;
        }
        void reset_c64() override { k.reset_c64(); }
        void reboot_c64() override { c64_clear_ram(); k.reset_c64(); }
        void release_bus() override { k.released = true; }
        const char *warning() override {
            return k.save_failed ? "The saved games of this cartridge cannot be read or written. Check the SD card before you play on." : nullptr; }
        bool cart_present() override { return cart_type() >= 0; }
        bool cart_freezer() override { return cart_is_freezer(); }
        void cart_name(char *o, unsigned n) override { strncpy(o, ::cart_name(), n - 1); o[n - 1] = 0; }
        void cart_freeze() override { cart_press_freeze(); }
        int save_memory(int what, const char *path, char *err, unsigned n) override
        {
            const u8 *d = what == 1 ? c64_ram() : c64_reu_ram(); unsigned len = what == 1 ? 65536 : reu_get_size() * 1024;
            u8 *crt = nullptr;
            if (what == 2) {
                d = crt = new u8[CART_MAX_FILE];
                if (!crt) return no(err, n, "There is not enough memory.");
                len = cart_export_crt(crt);
            }
            const bool ok = len && store_file(path, d, len);
            delete [] crt;
            return ok ? 0 : no(err, n, "The file cannot be written. The drive may be full, removed or write-protected.");
        }
        int load_reu(const char *path, u32 offset, char *err, unsigned n) override
        {
            const u32 size = reu_get_size() * 1024;
            FIL f; UINT got = 0; u32 o = offset;
            if (offset >= size) return no(err, n, "The REU is too small for the REU offset that is set.");
            if (f_open(&f, path, FA_READ | FA_OPEN_EXISTING) != FR_OK) return no(err, n, "Cannot open the file.");
            FRESULT r;
            do {
                r = f_read(&f, c64_reu_ram() + o, size - o < 65536 ? size - o : 65536, &got);
                o += got;
                CScheduler::Get()->Yield();           /* HDMI sound and the network go on */
            } while (r == FR_OK && got && o < size);
            f_close(&f);
            return r == FR_OK ? int(o - offset) : no(err, n, "The file cannot be read to its end.");
        }
        int io_map(c64_io_user *u, int max) override { return c64_io_map(u, max); }
        bool net_now(char *ip, char *mask, char *gateway, char *dns) override
        {
            if (!k.net_ok || !k.net.IsRunning()) return false;
            const CNetConfig *c = k.net.GetConfig();
            const auto put = [](const u8 *b, char *to) {
                CString t; t.Format("%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
                strcpy(to, b[0] | b[1] | b[2] | b[3] ? (const char *)t : "");
            };
            put(c->GetIPAddress()->Get(), ip); put(c->GetNetMask(), mask); put(c->GetDefaultGateway()->Get(), gateway); put(c->GetDNSServer()->Get(), dns);
            return true;
        }
        /* The write runs on core 2 like the program's own. The menu then
           takes back what it needs: CIA 1's ports for the keys, and silence. */
        bool mon_write(int space, u32 a, u8 v) override
        {
            if (core2_state != 1 || !emu_paused) return false;
            static int s; static u32 ad; static u8 val; static bool ok;
            s = space; ad = a; val = v;
            emu_job = [] {
                t0_ticks = pmu(); t0_clk = c64_clock();
                ok = c64_mon_write(s, ad, val);
                iec_leave();
            };
            full_barrier();
            asm volatile("dsb sy; sev" ::: "memory");
            while (emu_job) full_barrier();
            const bool io = space == MON_IO || (space == MON_CPU && a >= 0xd000 && a < 0xe000);
            if (io && a >> 8 == 0xdc) { bus_w(0xdc02, 0xff); bus_w(0xdc03, 0x00); }
            else if (io && a >= 0xd400 && a < 0xe000) { bus_w(0xd418, 0); if (c64_sid2()) bus_w(c64_sid2() + 0x18, 0); }
            return ok;
        }
        bool cart_flash() override { return cart_has_flash(); }
        void log_text(char *out, unsigned max) override { logtail.last(out, max); }
        void cart_remove() override { k.detach_cart(); k.reset_c64(); }
        bool drive_available() override { return k.have_drive_rom() || k.rom_1581_ok; }
        const char *default_rom(int slot) override {
#ifdef RK_NO_ROMS
            if (slot == UCE_ROM_1581) return k.found_1581_ok ? "File on the SD Card" : "Missing";
            return slot < 3 && own_rom_ok[slot] ? "From the C64" : k.found_ok[slot] ? "File on the SD Card" : "Missing";
#else
            if (slot == UCE_ROM_1581) return k.found_1581_ok ? "File on the SD Card" : "Missing";
            return k.jiffy && (slot == UCE_ROM_KERNAL || slot == UCE_ROM_1541) ? "JiffyDOS" : "Stock";
#endif
        }
        bool roms_built_in() override {
#ifdef RK_NO_ROMS
            return false;
#else
            return true;
#endif
        }
        bool drive_emulated() override { return *drive_unit[unit]->enabled; }
        void set_bus_share(bool on) override { k.set_bus_share(on); }
        bool set_dolphin(bool on, char *err, unsigned n) override { return k.set_dolphin(on, err, n); }
        bool dolphin() override { return k.dolphin_on; }
        void set_printer(const UceSettings *s) override { k.set_printer(*s); }
        bool printer_eject(char *name, unsigned n) override
        {
            const u32 failed = prn_stat.failed;
            name[0] = 0;
            if (!prn_stat.on_paper && prn_in == prn_out) return true;
            prn_eject();
            strncpy(name, prn_stat.file, n - 1); name[n - 1] = 0;
            return prn_stat.failed == failed;
        }
        void set_modem(int mode, int at) override { k.set_modem(mode, at); }
        void set_drive_emulated(bool on) override { if (unit) k.set_drive2(on); else k.set_drive(on); }
        void disk_name(char *o, unsigned n) override {
            strncpy(o, drive_unit[unit]->has_disk() ? Kernel::disk_name[unit] : "", n - 1); o[n - 1] = 0;
        }
        void unmount_disk() override { Kernel::forget_disk(unit); }
        void protect_disk(bool on) override { drive_unit[unit]->set_protect(on); }
        bool disk_protected() override { return drive_unit[unit]->is_protected(); }
        bool disk_changed() override { return drive_unit[unit]->has_disk() && drive_unit[unit]->disk_dirty(); }
        bool disk_busy() override { drive_status ds; drive_unit[unit]->get_status(&ds); return ds.motor; }
        const char *disk_file() override { return Kernel::disk_path[unit]; }
        static int no(char *err, unsigned n, const char *why) { strncpy(err, why, n - 1); err[n - 1] = 0; return -1; }
        static constexpr const char *own_files = "The RAD's own files on the SD card cannot be changed here. Use a folder.";
        int disk_dir(const char *path, char *text, unsigned max, char *err, unsigned n) override
        {
            unsigned got;
            if (!k.read_file(path, crt_buffer, sizeof crt_buffer, &got, err, n)) return -1;
            return disk_directory(crt_buffer, got, text, max, err, n);
        }
        /* FTP servers, "FTP:/...": ftpclient.cpp does the same jobs there. */
        static int ftp_result(const char *why, char *err, unsigned n) { return why ? no(err, n, why) : 0; }
        bool ftp_ready(char *err, unsigned n)
        {
            if (k.net_ok && k.net.IsRunning()) return true;
            no(err, n, "There is no network. Check the Pi's network cable.");
            return false;
        }
        void ftp_sites(const ftp_site *s, int n) override { ftp_client().sites(s, n); }
        void ftp_close() override { ftp_client().quit(); }
        void ftp_local_name(const char *r, char *o, unsigned max) override { FtpClient::local_name(r, o, max); }
        int ftp_folder(const char *path, UceEntry *out, unsigned max, bool *part, UceTick tick, void *arg, char *err, unsigned n) override
        {
            if (!ftp_ready(err, n)) return -1;
            const FtpList *l;
            work w = { this, tick, arg, CTimer::GetClockTicks() + 200000 };      /* a quick answer draws nothing */
            if (const char *why = ftp_client().list(path, &l, step, &w)) return no(err, n, why);
            unsigned c = 0;
            *part = l->skipped != 0;
            for (unsigned i = 0; i < l->n; i++) {
                const ftp_ent &e = l->e[i];
                if (c >= max || strlen(e.name) >= sizeof out->name) { *part = true; continue; }
                strcpy(out[c].name, e.name); out[c].dir = e.folder; out[c].mark = false;
                out[c++].size = e.size > 0xffffffffu ? 0xffffffffu : u32(e.size);
            }
            return int(c);
        }
        int rename_file(const char *from, const char *to, bool folder, char *err, unsigned n) override
        {
            if (FtpClient::is(from)) {
                work w = { this, nullptr, nullptr, CTimer::GetClockTicks() };
                return ftp_ready(err, n) ? ftp_result(ftp_client().rename(from, to, step, &w), err, n) : -1;
            }
            if (!k.web_may_change(from, folder) || !k.web_may_change(to, folder)) return no(err, n, own_files);
            const FRESULT r = f_rename(from, to);
            if (r != FR_OK) return no(err, n, tree_text(r));
            disk_moved(from, to);
            return 0;
        }
        /* filetree.cpp's jobs: the network and sound go on, RUN/STOP stops,
           and the menu draws ten times a second at most. */
        struct work { RadHost *h; UceTick tick; void *arg; unsigned drawn; };
        static bool step(void *p, uint64_t done)
        {
            work &w = *static_cast<work *>(p);
            Kernel &k = w.h->k;
            k.service_network();
            const unsigned now = CTimer::GetClockTicks();
            if (now - w.drawn < 100000) return true;
            w.drawn = now;
            if (w.tick) w.tick(w.arg, done);
            if (k.scan_key().code != UK_STOP) return true;
            while (CTimer::GetClockTicks() - now < 2000000 && k.scan_key().code == UK_STOP)      /* until it is released */
                for (const unsigned t = CTimer::GetClockTicks(); CTimer::GetClockTicks() - t < 20000; ) k.service_network();
            return false;
        }
        static int result(const char *why, char *err, unsigned n)
        {
            if (!why) return 0;
            err[0] = 0;
            if (strcmp(why, "exists") && strcmp(why, "stopped")) { strncpy(err, tree_where(), 40); err[40] = 0; strcat(err, ": "); }
            const unsigned l = unsigned(strlen(err));
            strncpy(err + l, why, n - 1 - l); err[n - 1] = 0;
            return -1;
        }
        /* what: decides if it is about a file or a folder */
        bool allowed(const char *what, const char *path)
        {
            FILINFO i;
            return f_stat(what, &i) == FR_OK && k.web_may_change(path, (i.fattrib & AM_DIR) != 0);
        }
        int measure(const char *path, const char *to, UceTotal *t, char *err, unsigned n) override
        {
            tree_total c = { 0, 0, 0, 0 };
            work w = { this, nullptr, nullptr, CTimer::GetClockTicks() };
            if (FtpClient::is(path)) {
                if (!ftp_ready(err, n)) return -1;
                uint32_t files = 0, folders = 0; uint64_t bytes = 0;
                if (const char *why = ftp_client().count(path, &files, &folders, &bytes, step, &w)) return no(err, n, why);
                t->files += files; t->folders += folders; t->bytes += bytes;
                if (*to) t->room += bytes + uint64_t(files + folders) * 4096;
                return 0;
            }
            if (FtpClient::is(to)) to = "";
            const char *why = tree_count(path, to, &c, step, &w);
            t->files += c.files; t->folders += c.folders; t->bytes += c.bytes; t->room += c.room;
            return result(why, err, n);
        }
        uint64_t free_room(const char *path) override { return FtpClient::is(path) ? ~0ull : tree_room(path); }
        bool may_change(const char *path, bool folder) override { return FtpClient::is(path) ? ftp_client().may_change(path) : k.web_may_change(path, folder); }
        int copy_item(const char *from, const char *to, int over, UceTick tick, void *arg, char *err, unsigned n) override
        {
            work w = { this, tick, arg, CTimer::GetClockTicks() };
            if (FtpClient::is(from) || FtpClient::is(to)) {
                if (!FtpClient::is(to) && !k.web_may_change(to, true)) return no(err, n, own_files);
                return ftp_ready(err, n) ? ftp_result(ftp_client().copy(from, to, over, step, &w), err, n) : -1;
            }
            if (!allowed(from, to)) return no(err, n, own_files);
            return result(tree_copy(from, to, over, step, &w), err, n);
        }
        int delete_item(const char *path, UceTick tick, void *arg, char *err, unsigned n) override
        {
            work w = { this, tick, arg, CTimer::GetClockTicks() };
            if (FtpClient::is(path)) return ftp_ready(err, n) ? ftp_result(ftp_client().remove(path, step, &w), err, n) : -1;
            if (!allowed(path, path)) return no(err, n, own_files);
            return result(tree_delete(path, step, &w), err, n);
        }
        int blank_disk(const char *path, const char *name, bool over, char *err, unsigned n) override
        {
            FILINFO i;
            const char *why = nullptr;
            if (!over && f_stat(path, &i) == FR_OK) why = "exists";
            else {
                static u8 img[1638400];
                const bool big = has_ext(path, "d81"), pc = has_ext(path, "img"), hd = has_ext(path, "d8h");
                if (hd) drive_blank_hd(img, name, "81"); else if (pc) drive_blank_pc(img, name); else if (big) drive_blank_d81(img, name, "81"); else drive_blank_d64(img, name, "64");
                if (!store_file(path, img, hd ? 1638400 : pc ? 737280 : big ? 819200 : 174848)) why = "The file cannot be written here. The drive may be full, removed or write-protected.";
            }
            if (why) { strncpy(err, why, n - 1); err[n - 1] = 0; return -1; }
            return 0;
        }
        int save_disk(const char *to, bool over, char *err, unsigned n) override { return k.save_disk(to, over, err, n, unit); }
        /* One request of the online search. The network and sound go on. */
        int web_get(const ws_server &s, const char *path, u8 **body, unsigned *len, UceTick tick, void *arg, char *err, unsigned n) override
        {
            enum : unsigned { ROOM = 17u << 20 };
            static u8 *buf;
            static ws_http h;
            static char rq[3000];
            if (!k.net_ok || !k.net.IsRunning()) return no(err, n, "There is no network. Check the Pi's network cable.");
            if (!buf) buf = new u8[ROOM];
            if (!buf) return no(err, n, "Not enough memory.");
            const unsigned rl = ws_request(rq, sizeof rq, &s, path);
            if (!rl) return no(err, n, "The address of this server is not valid.");
            work w = { this, tick, arg, CTimer::GetClockTicks() };
            ws_http_start(&h, buf, ROOM);
            ucinet_open(UCINET_MENU, true, s.host, u16(s.port));
            const char *why = nullptr;
            unsigned sent = 0;
            int r = 0;
            for (u32 t0 = ucinet_millis(); !r && !why; ) {
                static u8 d[FRAME_BUFFER_SIZE];
                ucinet_step();
                if (!step(&w, h.len)) { why = "stopped"; break; }
                const int st = ucinet_state(UCINET_MENU);
                if (!st) continue;
                if (st < 0) { why = st == UCI_NET_NOHOST ? "This server's name is not known. Check the address." : "No connection. The server may be off, or the address or port is wrong."; break; }
                if (sent < rl) {
                    const int g = ucinet_send(UCINET_MENU, reinterpret_cast<const u8 *>(rq) + sent, rl - sent < 1400 ? rl - sent : 1400);
                    if (g < 0) why = "The server closed the connection."; else { sent += unsigned(g); t0 = ucinet_millis(); }
                    continue;
                }
                const int g = ucinet_recv(UCINET_MENU, d, sizeof d);
                if (g > 0) { r = ws_http_feed(&h, d, unsigned(g)); t0 = ucinet_millis(); }
                else if (g < 0) r = ws_http_closed(&h);
                else if (ucinet_millis() - t0 > 15000) why = "The server does not answer.";
            }
            ucinet_close(UCINET_MENU);
            if (!why && r != 1) why = r == -2 ? "This is too large (more than 17 MB)." : "The answer was cut off or cannot be read.";
            if (why) return no(err, n, why);
            if (!ws_http_body(&h, err, n)) return -1;
            *body = h.buf; *len = h.len;
            return 0;
        }
        int write_file(const char *path, const u8 *d, unsigned len, char *err, unsigned n) override
        {
            char dir[256];
            strncpy(dir, path, sizeof dir - 1); dir[sizeof dir - 1] = 0;
            for (char *c = strchr(dir, '/'); c && (c = strchr(c + 1, '/')); *c = '/') { *c = 0; f_mkdir(dir); }
            if (store_file(path, d, len)) return 0;
            return no(err, n, "The file cannot be written. The drive may be full: delete old files in Temp.");
        }
        void drive_reset() override { drive_unit[unit]->reset(); }
        bool drive_1581() override { return drive_unit[unit]->is_1581(); }
        void set_drive_number(int n) override { drive_unit[unit]->set_device(n); }
        void set_usb_input(const UceSettings &s) override { k.input_settings(s); }
        bool usb_input_present(int what) override { return what ? k.has_mouse() : k.has_kbd(); }
        unsigned reu_kb() override { return reu_get_size(); }
        void set_reu_kb(unsigned kb) override { reu_set_size(kb); }
        unsigned turbo() override { return c64_get_turbo(); }
        void set_turbo(unsigned n) override { c64_set_turbo(n); }
        int turbo_mode() override { return c64_get_turbo_mode(); }
        void set_turbo_mode(int n) override { c64_set_turbo_mode(n); }
        bool badline() override { return c64_get_badline(); }
        void set_badline(bool on) override { c64_set_badline(on); }
        bool uci_enabled() override { return c64_uci(); }
        void set_uci(bool on) override { c64_set_uci(on); }
        int audio_opt(int which) override {
            const UceSettings &s = k.ui.settings;
            switch (which) {
            case UCE_AUDIO_HDMI: return k.m.sound && k.m.sound->IsActive();
            case UCE_AUDIO_SID1: return s.sid1_hdmi;
            case UCE_AUDIO_MODEL: return s.sid_model;
            case UCE_AUDIO_SAMPLER: return c64_sampler();
            case UCE_AUDIO_DRIVE: return s.drive_sound;
            case UCE_AUDIO_SID2: return s.sid2;
            }
            return 0;
        }
        void set_audio_opt(int which, int v) override {
            UceSettings &s = k.ui.settings;
            switch (which) {
            case UCE_AUDIO_HDMI: s.hdmi_audio = v; k.sound_on(v != 0); break;
            case UCE_AUDIO_SID1: s.sid1_hdmi = v; break;
            case UCE_AUDIO_MODEL: s.sid_model = v; break;
            case UCE_AUDIO_SAMPLER: s.sampler = v; c64_set_sampler(v != 0); break;
            case UCE_AUDIO_DRIVE: s.drive_sound = v; audio_set_drive(v); break;
            case UCE_AUDIO_SID2: s.sid2 = v; k.sid2_set(v); break;
            }
            audio_set(s.sid1_hdmi, s.sid_model, s.sampler);
            sids_apply(s);
        }
#ifdef RK_HAVE_JIFFY
        bool jiffy_available() override { return true; }
#else
        bool jiffy_available() override { return false; }
#endif
        int sid2_test() override { return k.sid2_test(); }
        void set_sids(const UceSettings &s) override { sids_apply(s); }
        const char *cia_names() override {
            static const char *const nm[2][2] = { { "old, old", "old, new" }, { "new, old", "new, new" } };
            return cia_found[0] < 0 || cia_found[1] < 0 ? "not known" : nm[cia_found[0]][cia_found[1]];
        }
        void set_cia_type(int v) override { cia_apply_mode(v); }
        /* Once per start: the firmware's low-voltage flag. */
        const char *power_warning() override {
            static bool told;
            if (told) return nullptr;
            k.read_soc();
            if (!(k.m.throttled & 0x10001)) return nullptr;
            told = true;
            return "The Pi has seen low voltage since power-on. Use a stronger 5 V supply or fewer USB devices.";
        }
        bool jiffy() override { return k.jiffy; }
        void set_jiffy(bool on) override { k.set_jiffy(on); }
        int set_rom(int slot, const char *src, char *err, unsigned n) override { return k.set_rom(slot, src, err, n); }
        int copy_drive_rom(int device, char *err, unsigned n) override { return k.rom_copy_start(device, err, n) ? 0 : -1; }
        bool own_rom(int slot) override { return slot < 3 && own_rom_ok[slot]; }
        bool composite() override { return kawari_is_composite() != 0; }
        void set_composite(bool on) override { vicii_kawari_set_color_mode(on); vicii_color_update_palette(nullptr); }
        void set_columns80(bool on) override { c64_set_80(on); }
        int columns80() override { return c64_get_80(); }
        void set_time(bool ask) override { k.time_set(ask); if (ask) for (int i = 0; i < 300 && (i < 3 || nt_info()->state == NT_ASKING); i++) { k.service_network(); CTimer::SimpleMsDelay(10); } }
        void time_text(char *o, unsigned n) override { k.time_text(o, n); }
        void set_hdmi_sync(bool on) override { hdmi_sync.want = on; }
        void set_c64_video(bool on) override { nv_want = on; }
        bool composite_out() override { return tv.composite; }
        /* config.txt gets one line more, once; the rest is a file of ours. */
        bool set_tv_out(int kind, char *err, unsigned n) override
        {
            static const char name[] = "SD:/kcore-tv.txt", incl[] = "\n[all]\ninclude kcore-tv.txt\n";
            static char t[8192];
            FIL f; UINT got = 0;
            if (!k.sd_ok || f_open(&f, "SD:/config.txt", FA_READ | FA_OPEN_EXISTING) != FR_OK) { no(err, n, "There is no config.txt on the SD card."); return false; }
            FRESULT r = f_read(&f, t, sizeof t - 1, &got);
            f_close(&f);
            if (r != FR_OK || got == sizeof t - 1) { no(err, n, "config.txt cannot be read."); return false; }
            t[got] = 0;
            CString own; own.Format("# K-Core Fusion 64: TV Output, set in the menu. Without a picture: empty this file.\n%s", tv_config(kind));
            if (!k.store_file(name, (const u8 *)(const char *)own, own.GetLength())) { no(err, n, "The SD card cannot be written."); return false; }
            if (strstr(t, "include kcore-tv.txt")) return true;
            if (f_open(&f, "SD:/config.txt", FA_WRITE | FA_OPEN_EXISTING) != FR_OK) { no(err, n, "config.txt cannot be written."); return false; }
            r = f_lseek(&f, f_size(&f));
            if (r == FR_OK) r = f_write(&f, incl, sizeof incl - 1, &got);
            if (f_close(&f) != FR_OK || r != FR_OK || got != sizeof incl - 1) { no(err, n, "config.txt cannot be written."); return false; }
            return true;
        }
        const char *video_now() override { return c64_ntsc ? "NTSC" : "PAL"; }
        const char *video_c64() override { return c64_hz > 1000000 ? "NTSC" : "PAL"; }
#ifdef RK_OWN_KEY
        const char *network_key() override { return RK_DIAG_TOKEN; }
#else
        const char *network_key() override { return ""; }
#endif
        bool info_line(unsigned i, char *o, unsigned n) override {
            CString t;
            switch (i) {
            case 0: t.Format("K-Core Fusion 64 %s", RK_DIAG_VERSION); break;
            case 1: t = c64_hz > 1000000 ? "Raspberry Pi 3B+ in a RAD, NTSC C64" : "Raspberry Pi 3B+ in a RAD, PAL C64"; break;
#ifdef RK_OWN_KEY
            case 2: t = "Network key: F5, Network"; break;
#else
            case 2: t = ""; break;
#endif
            case 3: t.Format("SD card:   %s", k.sd_ok ? "mounted" : "missing"); break;
            case 4: {
                CString ip("not connected");
                if (k.net_ok && k.net.IsRunning()) k.net.GetConfig()->GetIPAddress()->Format(&ip);
                t.Format("Network:   %s", (const char *)ip);
                break;
            }
            case 5:
                if (drive_enabled) t.Format("Drive %d:   emulated %u %.18s", drive_get_device(), drive_is_1581() ? 1581 : 1541, drive_has_disk() ? Kernel::disk_name[0] : "(no disk)");
                else t = "Drives:    real serial bus";
                break;
            case 25: {
                const drive_ops &d = *drive_unit[1];
                if (*d.enabled) t.Format("Drive %d:   emulated %u %.18s", d.get_device(), d.is_1581() ? 1581 : 1541, d.has_disk() ? Kernel::disk_name[1] : "(no disk)");
                break;
            }
            case 6:
                if (cart_type() >= 0) t.Format("Cartridge: %.12s %.14s", cart_type_name(), ::cart_name());
                else t = "Cartridge: none";
                break;
            case 7:
                if (reu_get_size()) t.Format("REU:       %u KB", reu_get_size()); else t = "REU:       none";
                break;
            case 18: t = "2nd SID:   "; t.Append(c64_sid2() == 0xd420 ? "$D420" : c64_sid2() == 0xd500 ? "$D500" : c64_sid2() == 0xde00 ? "$DE00" : "none"); break;
            case 19:
                k.read_soc();
                t.Format("Power:     %s", k.m.throttled & 1 ? "LOW VOLTAGE NOW" : k.m.throttled & 0x10000 ? "low voltage since start" : "OK since start");
                break;
            case 20:
                t.Format("CPU limit: %s", k.m.throttled & 0xe ? "slowed down now" : k.m.throttled & 0xe0000 ? "slowed down since start" : "none");
                break;
            case 21: case 22: case 23: case 24:
                /* What a stick asks for at most; the Pi cannot measure it. */
                if (auto *d = static_cast<CUSBBulkOnlyMassStorageDevice *>(CDeviceNameService::Get()->GetDevice("umsd", i - 20, TRUE)))
                    t.Format("USB %u:     may take %u mA", i - 20, 2u * d->GetDevice()->GetConfigurationDescriptor()->bMaxPower);
                else if (i == 21) t = "USB:       no stick";
                else t = "";
                break;
            case 26: t.Format("Modem:     %s", modem_text()); break;
            case 27: t.Format("SID copy:  %s", !k.ui.settings.sid1_hdmi ? "off" : k.ui.settings.sid_model ? "on, 8580" : "on, 6581"); break;
            case 17: t.Format("UCI:       %s", c64_uci() ? "on ($DF1C)" : "off"); break;
            case 16:
                t.Format("Audio:     %s %s, Ultimate Audio %s", tv.composite ? "Jack" : "HDMI",
                         k.m.sound && k.m.sound->IsActive() ? "on" : "off", c64_sampler() ? "on" : "off");
                break;
            case 15:
                if (c64_get_turbo() > 1 || c64_get_turbo_mode() > RK_TURBO_MANUAL) t.Format("CPU:       up to %u MHz, now %u.%u MHz", c64_get_turbo_mode() == RK_TURBO_C64U ? 64 : c64_get_turbo_mode() > RK_TURBO_MANUAL ? 48 : c64_get_turbo(), c64_turbo_x10() / 10, c64_turbo_x10() % 10);
                else t = "CPU:       1 MHz";
                break;
            case 8: {
                int own = 0; for (int r = 0; r < 4; r++) if (k.ui.settings.rom[r][0]) own++;
                t.Format("ROMs:      %s%s", k.jiffy ? "JiffyDOS" : !roms_built_in() ? "from the C64" : "stock", own ? ", some changed" : "");
                break;
            }
            case 9: t.Format("Palette:   %s", kawari_is_composite() ? "YUV (TV look)" : "RGB"); break;
            case 10: t = ""; break;
            case 11: t.Format("Speed:     %u.%u fps (%u%%)", k.m.fps_x10 / 10, k.m.fps_x10 % 10, k.m.speed_pct); break;
            case 12: t.Format("ARM:       %u MHz, %u C", k.m.arm_mhz, k.m.temp_c); break;
            case 13: t = "VIC-II:    Kawari (emulated)"; break;
            case 14:
                t.Format("Real CIAs: %s, %s; used as %s, %s",
                         cia_found[0] < 0 ? "?" : cia_found[0] ? "new" : "old", cia_found[1] < 0 ? "?" : cia_found[1] ? "new" : "old",
                         rk_cia_get_model(0) ? "new" : "old", rk_cia_get_model(1) ? "new" : "old");
                break;
            default: return false;
            }
            strncpy(o, (const char *)t, n - 1); o[n - 1] = 0;
            return true;
        }
        const char *version() override { return RK_DIAG_VERSION; }
        bool save_settings(const UceSettings *s) override {
            if (!k.sd_ok) return false;
            static char t[4096];
            const unsigned len = uce_settings_write(s, t, sizeof t);
            FIL f; UINT w = 0;
            if (f_open(&f, "SD:/rad-kawari.cfg", FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
            const FRESULT r = f_write(&f, t, len, &w);
            f_close(&f);
            return r == FR_OK && w == len;
        }
    };
    RadHost host{*this};

    /* ---- the REST API's machine (restapi.cpp); web server tasks, core 0 ---- */
    static inline bool api_paused;                       /* machine:pause */
    /* What becomes of changes to a disk that the API inserted: written to its
       file, or dropped. Disks from elsewhere are the user's to save. */
    enum { DISK_USER, DISK_KEEP, DISK_DROP };
    static inline int api_disk[DRIVES]; static inline unsigned api_serial[DRIVES]; static inline u64 api_next;
    static int disk_link(int u) { return api_serial[u] == disk_serial[u] ? api_disk[u] : int(DISK_USER); }
    static bool disk_dirty(int u) { return drive_unit[u]->has_disk() && drive_unit[u]->disk_dirty(); }
    bool store_disk(int u)
    {
        char err[80] = "";
        if (save_disk("", true, err, sizeof err, u)) return false;
        api_serial[u] = disk_serial[u];
        return true;
    }
    /* May another disk take its place? */
    bool disk_may_go(int u)
    {
        if (!disk_dirty(u) || disk_link(u) == DISK_DROP) return true;
        return disk_link(u) == DISK_KEEP && store_disk(u);
    }
    /* Writes to a disk go to its file once the motor is off, as on the Ultimate. */
    void api_tick()
    {
        if (pmu() < api_next) return;
        api_next = pmu() + pmu_hz;
        if (m.boot_commit && api_paused) { api_paused = false; emu_resume(); }
        for (int u = 0; u < DRIVES; u++) {
            drive_status ds;
            if (disk_link(u) != DISK_KEEP || !disk_dirty(u)) continue;
            drive_unit[u]->get_status(&ds);
            if (!ds.motor && !store_disk(u)) api_next = pmu() + 30 * pmu_hz;
        }
    }
    struct RadRest : public RestHost {
        Kernel &k;
        explicit RadRest(Kernel &kk) : k(kk) {}
        void sleep(unsigned ms) override { CScheduler::Get()->MsSleep(ms); }
        static void go_on() { if (api_paused) { api_paused = false; emu_resume(); } }
        bool close_menu()
        {
            for (unsigned i = 0; i < 300; i++) {
                if (!k.m.menu_open && !emu_menu_req) return true;
                if (k.m.menu_open) k.m.menu_close = true;
                sleep(10);
            }
            k.m.menu_close = false;
            return false;
        }
        void info(RestInfo *i) override
        {
            i->version = RK_DIAG_VERSION; i->mac[0] = 0;
            const CNetDevice *d = CNetDevice::GetNetDevice(NetDeviceTypeEthernet);
            if (!d || !d->GetMACAddress()) return;
            const u8 *a = d->GetMACAddress()->Get();
            for (unsigned n = 0; n < 6; n++) { i->mac[3 * n] = "0123456789ABCDEF"[a[n] >> 4]; i->mac[3 * n + 1] = "0123456789ABCDEF"[a[n] & 15]; i->mac[3 * n + 2] = n < 5 ? ':' : 0; }
        }
        const UceSettings &settings() override { return k.ui.settings; }
        RestResult apply(const UceSettings &n) override
        {
            if (!emu_pause(5000)) return REST_BUSY;
            k.ui.apply(n);
            emu_resume();
            return REST_OK;
        }
        bool save_settings() override { return k.host.save_settings(&k.ui.settings); }
        bool stored_settings(UceSettings *s) override
        {
            static char t[4096]; FIL f; UINT got = 0;
            uce_settings_default(s);
            if (!k.sd_ok || f_open(&f, "SD:/rad-kawari.cfg", FA_READ | FA_OPEN_EXISTING) != FR_OK) return false;
            const FRESULT r = f_read(&f, t, sizeof t, &got);
            f_close(&f);
            uce_settings_parse(s, t, got);
            return r == FR_OK;
        }
        int stat(const char *path, RestFile *f) override
        {
            FILINFO i;
            f->name[0] = 0; f->size = 0; f->folder = false;
            if (!k.web_path_ok(path)) return 2;
            const char *c = strchr(path, ':');
            if (!c[2]) { DIR d; f->folder = true; if (f_opendir(&d, path) != FR_OK) return 2; f_closedir(&d); return 0; }
            const FRESULT r = f_stat(path, &i);
            if (r != FR_OK) return r == FR_NO_FILE ? 1 : 2;
            strncpy(f->name, i.fname, sizeof f->name - 1); f->name[sizeof f->name - 1] = 0;
            f->size = i.fsize; f->folder = (i.fattrib & AM_DIR) != 0;
            return 0;
        }
        bool may_read(const char *path) override { return k.file_may_read(path); }
        bool may_change(const char *path) override { return k.web_may_change(path, false); }
        u8 *read(const char *path, unsigned *n) override
        {
            FIL f; UINT got = 0;
            if (f_open(&f, path, FA_READ | FA_OPEN_EXISTING) != FR_OK) return nullptr;
            const u64 size = f_size(&f);
            u8 *d = size && size <= RK_FILE_MAX ? new u8[unsigned(size)] : nullptr;
            const FRESULT r = d ? f_read(&f, d, UINT(size), &got) : FR_NOT_ENOUGH_CORE;
            f_close(&f);
            if (r != FR_OK || got != size) { delete [] d; return nullptr; }
            *n = got;
            return d;
        }
        void release(u8 *d) override { delete [] d; }
        bool write(const char *path, const u8 *d, unsigned n) override { char err[80]; return !k.host.write_file(path, d, n, err, sizeof err); }
        unsigned blank(bool d81, const char *name, u8 *img) override
        {
            if (d81) drive_blank_d81(img, name, "81"); else drive_blank_d64(img, name, "64");
            return d81 ? 819200 : 174848;
        }
        RestResult read_mem(u16 a, u8 *d, unsigned n) override
        {
            if (!emu_pause(5000)) return REST_BUSY;
            for (unsigned i = 0; i < n; i++) { const int v = c64_mon_read(MON_CPU, a + i); d[i] = v < 0 ? 0xff : u8(v); }
            emu_resume();
            return REST_OK;
        }
        RestResult write_mem(u16 a, const u8 *d, unsigned n) override
        {
            if (core2_state != 1) return REST_FAILED;
            if (!emu_pause(5000)) return REST_BUSY;
            while (emu_job) sleep(1);
            static u16 at; static const u8 *from; static unsigned count;
            at = a; from = d; count = n;
            emu_job = [] {                          /* chips take writes on their own core */
                t0_ticks = pmu(); t0_clk = c64_clock();
                for (unsigned i = 0; i < count; i++) c64_mon_write(MON_CPU, at + i, from[i]);
                iec_leave();
            };
            full_barrier();
            asm volatile("dsb sy; sev" ::: "memory");
            while (emu_job) full_barrier();
            if (k.m.menu_open) {                    /* it reads the keys, and the SID is silent */
                bus_w(0xdc02, 0xff); bus_w(0xdc03, 0x00); bus_w(0xd418, 0);
                if (c64_sid2()) bus_w(c64_sid2() + 0x18, 0);
            }
            emu_resume();
            return REST_OK;
        }
        RestResult machine(int what) override
        {
            if (what == REST_RESUME) { go_on(); return REST_OK; }
            if (what == REST_PAUSE) {
                if (api_paused) return REST_OK;
                if (!emu_pause(5000)) return REST_BUSY;
                api_paused = true;
                return REST_OK;
            }
            if (what == REST_MENU) {
                if (k.m.menu_open) k.m.menu_close = true; else { emu_menu_req = 1; full_barrier(); }
                return REST_OK;
            }
            go_on();
            if (!close_menu() || !emu_pause(5000)) return REST_BUSY;
            if (what == REST_REBOOT) c64_clear_ram();
            k.web_restart();
            emu_resume();
            for (unsigned i = 0; i < 300 && k.m.reset_request; i++) sleep(10);
            return REST_OK;
        }
        RestResult run(int what, const u8 *d, unsigned n, const char *path, unsigned song, char *err, unsigned en) override
        {
            go_on();
            if (!close_menu() || !emu_pause(5000)) return REST_BUSY;
            if (what != REST_CRT && cart_type() >= 0) k.detach_cart();
            const int r = k.web_do(what == REST_CRT ? "crt" : what == REST_SID ? "sid" : what == REST_MOD ? "mod" : "prg", d, n, path, err, en);
            if (!r && what == REST_LOAD_PRG) k.pending_prg_run = false;
            if (!r && what == REST_SID) {
                sid_tune t; char e[80];
                if (song && !sid_parse(sid_buffer, k.sid_bytes, &t, e, sizeof e) && song <= t.songs) k.web_sid_song = song + 1;
                if (strchr(path, ':')) k.find_lengths(path);
            }
            emu_resume();
            if (r) return REST_BAD_FORMAT;
            /* The answer comes when the program is there and started. */
            volatile unsigned *const wait[] = { &k.web_prg_frames, &k.web_sid_song, &k.web_mod_bytes, &k.pending_prg_frames, &k.pending_sid_frames, &k.pending_mod_frames };
            for (unsigned i = 0; i < 800; i++) {
                bool busy = *(volatile bool *)&k.m.reset_request || *(volatile char *)k.m.pending_keys;
                for (auto *w : wait) if (*w) busy = true;
                if (!busy) break;
                sleep(10);
            }
            return REST_OK;
        }
        void drive(int u, RestDrive *d) override
        {
            const drive_ops &o = *drive_unit[u];
            const UceSettings &s = k.ui.settings;
            const int slot = o.is_1581() ? UCE_ROM_1581 : UCE_ROM_1541;
            const char *r = s.rom[slot][0] ? s.rom[slot] : k.host.default_rom(slot), *base = r;
            if (s.rom[slot][0]) for (const char *p = r; *p; p++) if (*p == '/') base = p + 1;
            d->on = *o.enabled; d->number = o.get_device(); d->type = o.is_1581() ? 1581 : 1541; d->disk = o.has_disk();
            strncpy(d->rom, base, sizeof d->rom - 1); d->rom[sizeof d->rom - 1] = 0;
            strncpy(d->file, d->disk ? disk_name[u] : "", sizeof d->file - 1); d->file[sizeof d->file - 1] = 0;
            strncpy(d->path, d->disk ? disk_path[u] : "", sizeof d->path - 1); d->path[sizeof d->path - 1] = 0;
        }
        bool turn_on(int u)
        {
            if (u) return k.set_drive2(true);
            if (!k.have_drive_rom()) return false;
            k.set_drive(true); k.ui.settings.drive_emulated = 1;
            return true;
        }
        RestResult drive_do(int u, int what, char *, unsigned) override
        {
            if (what == REST_UNLINK) { disk_path[u][0] = 0; api_disk[u] = DISK_DROP; api_serial[u] = disk_serial[u]; return REST_OK; }
            if (what == REST_REMOVE && !k.disk_may_go(u)) return REST_MODIFIED;
            if (!emu_pause(5000)) return REST_BUSY;
            RestResult r = REST_OK;
            if (what == REST_REMOVE) forget_disk(u);
            else if (what == REST_DRIVE_RESET || (what == REST_ON && *drive_unit[u]->enabled)) drive_unit[u]->reset();
            else if (what == REST_ON) { if (!turn_on(u)) r = REST_NO_ROM; }
            else if (u) k.set_drive2(false);
            else { k.set_drive(false); k.ui.settings.drive_emulated = 0; }
            emu_resume();
            return r;
        }
        RestResult mount(int u, const u8 *d, unsigned n, const char *path, int mode, char *err, unsigned en) override
        {
            const bool upload = (mode & 0x100) != 0; mode &= 0xff;
            if (const char *why = disk_problem(d, n)) { strncpy(err, why, en - 1); err[en - 1] = 0; return REST_BAD_FORMAT; }
            if (!k.disk_may_go(u)) return REST_MODIFIED;
            const bool file = !upload || write(path, d, n);
            if (!emu_pause(5000)) return REST_BUSY;
            RestResult r = drive_unit[u]->insert(d, n, err, en) ? REST_BAD_FORMAT : REST_OK;
            if (r == REST_OK) {
                note_disk(path, file && mode != REST_UNLINKED, u);
                if (mode == REST_READONLY) drive_unit[u]->set_protect(true);
                api_disk[u] = file && mode == REST_READWRITE ? DISK_KEEP : DISK_DROP; api_serial[u] = disk_serial[u];
                if (!*drive_unit[u]->enabled && !turn_on(u)) r = REST_NO_ROM;
            }
            emu_resume();
            return r;
        }
        bool menu_screen(u8 *out) override { if (!k.m.menu_open) return false; k.ui.screen_copy(out); return true; }
        void hold(u64 keys, unsigned joy1, unsigned joy2) override { EnterCritical(); usbin_api_hold(keys, joy1, joy2); LeaveCritical(); }
        void restore_key() override { usbin_api_restore(); }
        void input(RestInput *i) override
        {
            i->keys = usbin_matrix(); i->joy[0] = usbin_joy(1); i->joy[1] = usbin_joy(2); i->restore = false;
            i->mouse = k.has_mouse(); i->buttons = usbin_mouse_buttons();
        }
        RestResult stream(int which, const char *to) override { return !k.net_ok ? REST_CANNOT : stream_set(unsigned(which), to) ? REST_OK : REST_BAD_FORMAT; }
        void heap(unsigned *free, unsigned *least, unsigned *total) override
        {
            static unsigned low = ~0u;
            *free = unsigned(CMemorySystem::Get()->GetHeapFreeSpace(HEAP_ANY));
            if (*free < low) low = *free;
            *least = low; *total = unsigned(CMemorySystem::Get()->GetMemSize());
        }
        u8 debug_reg() override { return c64_get_stats()->exit_code; }
        u16 to_unicode(u8 c) override { return ff_oem2uni(c, FF_CODE_PAGE); }
        u8 from_unicode(u16 c) override { const WCHAR w = ff_uni2oem(c, FF_CODE_PAGE); return w < 256 ? u8(w) : 0; }
    };
    RadRest rest{*this};
#ifdef RK_NO_ROMS
    static inline u8 menu_font[4096];
    UceMenu ui{host, menu_font};
#else
    UceMenu ui{host, rom_chargen};
#endif

#ifdef RK_OWN_KEY
    /* 32 hexadecimal digits in SD:/network-key.txt. Without a card the key
       lasts until power-off (F5, Network shows it). */
    void load_net_key()
    {
        static const char name[] = "SD:/network-key.txt";
        FIL f; UINT n = 0;
        if (sd_ok && f_open(&f, name, FA_READ | FA_OPEN_EXISTING) == FR_OK) {
            if (f_read(&f, net_key, 32, &n) != FR_OK) n = 0;
            f_close(&f);
        }
        bool ok = n == 32;
        for (unsigned i = 0; ok && i < 32; i++) {
            const char c = net_key[i];
            ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        }
        if (!ok) {
            CBcmRandomNumberGenerator rng;
            for (unsigned w = 0; w < 4; w++) {
                u32 r = rng.GetNumber();
                for (unsigned i = 0; i < 8; i++, r >>= 4) net_key[w * 8 + i] = "0123456789abcdef"[r & 15];
            }
            if (sd_ok && f_open(&f, name, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK) { f_write(&f, net_key, 32, &n); f_close(&f); }
        }
        net_key[32] = 0;
    }
#endif

    /* Before the network starts. */
    void net_settings()
    {
        const UceSettings &s = ui.settings;
        net.m_Hostname = s.net_name;
        if (!s.net_fixed) return;
        if (const char *why = net_problem(s.net_ip, s.net_mask, s.net_gateway, s.net_dns)) {
            CString t; t.Format("Fixed network address not used: %s\n", why); m.say(t);
            return;
        }
        u8 a[4]; CNetConfig *c = net.GetConfig();
        net_parse4(s.net_ip, a); c->SetIPAddress(a);
        net_parse4(s.net_mask, a); c->SetNetMask(a);
        if (net_parse4(s.net_gateway, a)) c->SetDefaultGateway(a);
        if (net_parse4(s.net_dns, a)) c->SetDNSServer(a);
    }
    /* The clock: Circle's own (dates of files, UCI programs) and the C64's. */
    u64 time_next = 0;
    void time_set(bool ask)
    {
        nt_config(ui.settings.net_time != 0, ui.settings.time_server);
        if (ask) nt_ask();
        time_next = 0;
    }
    void time_step()
    {
        const u64 now = pmu(), ms = now / (pmu_hz / 1000);
        const bool fresh = nt_step(ms, net.IsRunning());
        if (!fresh && now < time_next) return;
        time_next = now + pmu_hz / 2;
        u64 utc;
        if (!nt_utc(ms, &utc)) { __atomic_store_n(&tod_known, false, __ATOMIC_RELEASE); return; }
        const u64 local = utc + s64(nt_offset(ui.settings.time_zone, ui.settings.time_summer, utc / 1000)) * 60000;
        const unsigned s = unsigned(local / 1000), was = CTimer::Get()->GetTime();
        if (s > was + 1 || was > s + 1) CTimer::Get()->SetTime(s);
        /* For core 2: when it was midnight, by the counter all cores share. */
        __atomic_store_n(&tod_midnight, s64(now) - s64(local % 86400000) * s64(pmu_hz / 1000), __ATOMIC_RELAXED);
        __atomic_store_n(&tod_ti, ui.settings.time_ti != 0, __ATOMIC_RELAXED);
        __atomic_store_n(&tod_known, true, __ATOMIC_RELEASE);
    }
    void time_text(char *out, unsigned n)
    {
        const nt_status *const i = nt_info();
        CString t;
        if (i->state == NT_SET) { CTime c; c.Set(CTimer::Get()->GetTime()); t.Format("%04u-%02u-%02u %02u:%02u:%02u", c.GetYear(), c.GetMonth(), c.GetMonthDay(), c.GetHours(), c.GetMinutes(), c.GetSeconds()); }
        else t = i->state == NT_OFF ? "Off" : i->state == NT_WAIT ? "Waiting for the network" : i->state == NT_ASKING ? "Asking the server" : i->why ? i->why : "Not known";
        unsigned l = t.GetLength(); if (l >= n) l = n - 1;
        memcpy(out, (const char *)t, l); out[l] = 0;
    }
    /* Windows asks everybody in the network for a name it does not know. */
    void name_step()
    {
        static CSocket *sock; static u64 next; static u8 b[FRAME_BUFFER_SIZE];
        if (pmu() < next) return;
        next = pmu() + pmu_hz / 20;
        if (!sock) {
            sock = new CSocket(&net, IPPROTO_UDP);
            if (!sock || sock->Bind(NBNS_PORT) < 0 || sock->SetOptionBroadcast(TRUE) < 0) { next = ~0ull; return; }
        }
        for (int i = 0; i < 4; i++) {
            CIPAddress from; u16 port; u8 out[NBNS_ANSWER];
            const int n = sock->ReceiveFrom(b, sizeof b, MSG_DONTWAIT, &from, &port);
            if (n <= 0) return;
            if (const unsigned l = nbns_answer(b, unsigned(n), ui.settings.net_name, net.GetConfig()->GetIPAddress()->Get(), out))
                sock->SendTo(out, l, MSG_DONTWAIT, from, port);
        }
    }

    void load_settings()
    {
        if (!sd_ok) return;
        FIL f; UINT got = 0; static char t[4096];
        if (f_open(&f, "SD:/rad-kawari.cfg", FA_READ | FA_OPEN_EXISTING) != FR_OK) return;
        f_read(&f, t, sizeof t - 1, &got);
        f_close(&f);
        uce_settings_parse(&ui.settings, t, got);
    }

    /* HDMI sound on or off (core 0). */
    void sound_on(bool on)
    {
        if (on) {
            if (m.sound && m.sound->IsActive()) return;
            if (!m.sound) { audio_init(48000); m.sound = RadSound::make(&interrupt); }
            if (!m.sound->Start()) m.say("The sound did not start.\n");
        } else if (m.sound && m.sound->IsActive()) {
            m.sound->Cancel();
        }
    }

    /* Text for the web page's JSON. */
    static void plain(char *out, const char *in, unsigned n)
    {
        unsigned i = 0;
        for (; in && in[i] && i + 1 < n; i++) out[i] = in[i] < 32 || in[i] > 126 || in[i] == '"' || in[i] == '\\' ? '?' : in[i];
        out[i] = 0;
    }
    void web_state(CString &out)
    {
        char disk[48], cart[40], rom[UCE_ROMS][40], modem_line[180], clock_now[40];
        time_text(clock_now, sizeof clock_now);
        plain(modem_line, modem_text(), sizeof modem_line);
        plain(cart, cart_type() >= 0 ? (::cart_name()[0] ? ::cart_name() : cart_type_name()) : "", sizeof cart);
        for (int i = 0; i < UCE_ROMS; i++) {
            const char *f = ui.settings.rom[i], *base = f;
            for (const char *q = f; *q; q++) if (*q == '/') base = q + 1;
            plain(rom[i], !f[0] ? host.default_rom(i) : !strcmp(f, "C64") ? "From the C64" : base, sizeof rom[i]);
        }
        read_soc();
        out.Format("{\"version\":\"%s\",\"dhcp\":%u,\"up\":%u,\"fps\":%u,\"temp\":%u,\"lowvolt\":%u,\"menu\":%u,\"jammed\":%u,\"vol\":%u,\"cart\":\"%s\",\"reu\":%u,\"mhz\":%u,\"share\":%u,\"c64video\":%u,\"dolphin\":%u,\"columns\":%u,\"printer\":[%u,%u,%u,%u,%u,\"%s\"],\"modem\":%d,\"line\":\"%s\",\"mrx\":%u,\"mtx\":%u,\"time\":\"%s\",\"ntp\":[%u,%u,%u],"
                   "\"rom\":[\"%s\",\"%s\",\"%s\",\"%s\",\"%s\"],"
                   ,
                   RK_DIAG_VERSION, unsigned(net.GetConfig()->IsDHCPUsed()), CTimer::Get()->GetUptime(), m.fps_x10, m.temp_c, unsigned(m.throttled & 1), unsigned(m.menu_open),
                   unsigned(c64_get_stats()->jammed), volumes(), cart, reu_get_size(), c64_get_turbo(), unsigned(c64_bus_shared()), unsigned(nv_want), unsigned(dolphin_on), c64_get_80() == 2 ? 80u : 40u, unsigned(c64_printer()), unsigned(ui.settings.printer_type), prn_stat.bytes, prn_stat.pages, prn_stat.failed, prn_stat.file, c64_modem(), modem_line, modem_stat.rx, modem_stat.tx, clock_now, nt_info()->asked, nt_info()->answered, nt_info()->delay_ms, rom[0], rom[1], rom[2], rom[3], rom[4]);
        for (int u = 0; u < DRIVES; u++) {
            const drive_ops &d = *drive_unit[u];
            drive_status ds;
            d.get_status(&ds);
            plain(disk, ds.disk ? disk_name[u] : "", sizeof disk);
            CString t;
            t.Format("%s{\"type\":%u,\"no\":%d,\"on\":%u,\"rom\":%u,\"disk\":%u,\"name\":\"%s\",\"changed\":%u,\"hd\":%u,\"own\":%u,\"half\":%u,\"tracks\":%u,\"motor\":%u,\"led\":%u,\"write\":%u,\"protect\":%u",
                     u ? ",\"drive2\":" : "\"drive\":",
                     d.is_1581() ? 1581 : 1541, d.get_device(), unsigned(*d.enabled), unsigned(have_drive_rom() || rom_1581_ok), unsigned(ds.disk), disk, unsigned(ds.disk && d.disk_dirty()), unsigned(d.is_hd()), unsigned(disk_path[u][0] != 0),
                     ds.halftrack, unsigned(ds.tracks), unsigned(ds.motor), unsigned(ds.led), unsigned(ds.writing), unsigned(d.is_protected()));
            out.Append(t);
            if (!u || *d.enabled)
                for (unsigned w = 0; w < 2; w++) {
                    out.Append(w ? "],\"wrote\":[" : ",\"read\":[");
                    for (unsigned k = 1; k <= (d.is_1581() ? 80u : 42u); k++) { CString c; c.Format(k > 1 ? ",%u" : "%u", d.track_bytes[w][k]); out.Append(c); }
                    if (w) out.Append("]");
                }
            out.Append("}");
        }
        {
            tape_status s; tape_get_status(&s);
            plain(disk, tape_name, sizeof disk);
            CString t; t.Format(",\"tape\":{\"in\":%u,\"play\":%u,\"motor\":%u,\"at\":%u,\"of\":%u,\"name\":\"%s\"}", unsigned(s.in), unsigned(s.play), unsigned(s.motor), s.ms / 1000, s.length_ms / 1000, disk);
            out.Append(t);
        }
        out.Append("}\n");
    }

    /* A name as JSON text: bytes from 0x7f on as \u00XX (the page knows the
       code page and sends the same bytes back). Returns the length. */
    static unsigned json_name(char *out, const char *in)
    {
        static const char hex[] = "0123456789abcdef";
        char *o = out;
        *o++ = '"';
        for (; *in; in++) {
            const u8 c = u8(*in);
            if (c == '"' || c == '\\') { *o++ = '\\'; *o++ = char(c); }
            else if (c < 32 || c > 126) { memcpy(o, "\\u00", 4); o[4] = hex[c >> 4]; o[5] = hex[c & 15]; o += 6; }
            else *o++ = char(c);
        }
        *o++ = '"';
        return unsigned(o - out);
    }
    /* The part of a page's path that names the drive must be one the menu shows. */
    bool web_path_ok(const char *path)
    {
        for (unsigned i = 0; const char *d = host.drive_name(i); i++) {
            const unsigned n = strlen(d);
            if (!strcmp(d, "Flash")) continue;          /* a folder on the SD card */
            if (!strncmp(path, d, n) && path[n] == ':' && path[n + 1] == '/') return true;
        }
        return false;
    }
    /* For programs in the network (REST API, FTP): not the RAD's own files
       with the network key and the passwords. */
    bool file_may_read(const char *path)
    {
        if (!web_path_ok(path)) return false;
        if (strncmp(path, "SD:", 3)) return true;
        const char *n = strchr(path + 4, '/');
        if (!n) return has_prg_ext(path) || has_ext(path, "img");
        /* flash/config/ftp.json has other servers' passwords; it also has a short name. */
        static const char dir[] = "sd:/flash/config/";
        unsigned i = 0; while (dir[i] && dir[i] == (path[i] >= 'A' && path[i] <= 'Z' ? path[i] + 32 : path[i])) i++;
        if (dir[i]) return true;
        static FILINFO f;
        if (f_stat(path, &f) != FR_OK) return true;
        static const char own[] = "ftp.json";
        for (i = 0; own[i]; i++) if (own[i] != (f.fname[i] >= 'A' && f.fname[i] <= 'Z' ? f.fname[i] + 32 : f.fname[i])) return true;
        return false;
    }
    unsigned web_list(const char *path, unsigned from, bool all, char *out, unsigned size)
    {
        unsigned o = 0, seen = 0, n = 0;
        const auto put = [&](const char *t) { const unsigned l = strlen(t); memcpy(out + o, t, l); o += l; };
        if (!path[0]) {
            put("{\"ok\":1,\"drives\":[");
            for (unsigned i = 0; const char *d = host.drive_name(i); i++) {
                const char *why = host.drive_problem(d);
                CString e; e.Format("%s[\"%s\",\"%s\",\"%s\"]", i ? "," : "", d, why ? why : "", strcmp(d, "Flash") ? "" : "SD:/flash/");
                put(e);
            }
            put("]}\n");
            return o;
        }
        char dp[256]; fatfs_path(path, dp, sizeof dp);
        DIR dir; FILINFO info;
        if (!web_path_ok(path) || f_opendir(&dir, dp) != FR_OK) { put("{\"ok\":0,\"error\":\"This folder cannot be opened.\"}\n"); return o; }
        put("{\"ok\":1,\"files\":[");
        bool more = false;
        FRESULT rr;
        while ((rr = f_readdir(&dir, &info)) == FR_OK && info.fname[0]) {
            const bool sub = (info.fattrib & AM_DIR) != 0;
            if ((info.fattrib & (AM_HID | AM_SYS)) || !(sub || all || has_prg_ext(info.fname) || (has_ext(info.fname, "img") && info.fsize == 737280))) continue;
            if (seen++ < from) continue;
            /* A name can take six characters for each of its 255. */
            if (o + 6 * 255 + 64 > size) { more = true; break; }
            if (n++) out[o++] = ',';
            out[o++] = '[';
            o += json_name(out + o, info.fname);
            /* name, folder, KB, FAT date and time (a larger number is newer) */
            CString e; e.Format(",%u,%u,%u]", unsigned(sub), sub ? 0 : unsigned(info.fsize / 1024 + (info.fsize % 1024 != 0)), unsigned(info.fdate) << 16 | info.ftime);
            put(e);
        }
        f_closedir(&dir);
        CString e; e.Format("],\"more\":%u,\"broken\":%u}\n", more ? from + n : 0, unsigned(rr != FR_OK));
        put(e);
        return o;
    }
    /* A path the web page may change: plain (FatFs also takes "\\", "//" and
       names with trailing dots, which would get round the next rule), and in
       the SD card's top folder, where the RAD's own files are, only folders
       of the user's and loadable files. */
    bool web_may_change(const char *path, bool folder)
    {
        if (!web_path_ok(path) || strlen(path) > 250) return false;
        const char *p = strchr(path, ':') + 2;
        unsigned parts = 0;
        for (const char *q = p; ; parts++) {
            const char *e = q;
            while (*e && *e != '/') { if (*e == '\\' || *e == ':' || u8(*e) < 32) return false; e++; }
            if (e == q || e[-1] == '.' || e[-1] == ' ' || *q == ' ') return false;
            if (!*e) { parts++; break; }
            q = e + 1;
        }
        if (strncmp(path, "SD:", 3) || parts > 1) return true;
        if (!folder) return has_prg_ext(p);
        static const char *const own[] = { "roms", "flash", "temp", "saves", "system volume information", "system~1" };
        for (const char *o : own) {
            unsigned i = 0;
            while (o[i] && o[i] == (p[i] >= 'A' && p[i] <= 'Z' ? p[i] + 32 : p[i])) i++;
            if (!o[i] && !p[i]) return false;
        }
        return true;
    }
    /* A whole file, under its name only once all of it is there. */
    static bool store_file(const char *path, const u8 *d, unsigned n)
    {
        char part[264];
        strcpy(part, path); strcat(part, ".part");
        FIL f; UINT got = 0;
        if (f_open(&f, part, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
        FRESULT r = FR_OK;
        unsigned o = 0;
        while (r == FR_OK && o < n) {
            const unsigned want = n - o < 16384 ? n - o : 16384;
            r = f_write(&f, d + o, want, &got);
            o += got;
            if (got < want) break;
            CScheduler::Get()->Yield();           /* HDMI sound and the network go on */
        }
        const FRESULT rc = f_close(&f);
        if (r == FR_OK) r = rc;
        if (r == FR_OK && o == n) {
            r = f_unlink(path);
            if (r == FR_OK || r == FR_NO_FILE) r = f_rename(part, path);
            if (r == FR_OK) return true;
        }
        f_unlink(part);
        return false;
    }
    /* GMod2 cartridges keep their saves in an EEPROM, stored on the SD card as
       SD:/saves/<title> <CRC of the ROM>.bin (2048 bytes, as VICE has them):
       found again wherever the .crt lies. Written a second after the last
       change, and before the cartridge goes or another kernel starts. */
    char save_path[80] = "";
    u32 save_serial = 0, save_seen = 0;       /* stored; last looked at */
    u64 save_at = 0;
    unsigned save_count = 0;
    bool save_failed = false, save_busy = false;
    /* EasyFlash: the whole cartridge as it was left, a .crt of its own. d: the
       original, for when that file is no good. */
    void flash_load(const u8 *d, unsigned dn)
    {
        FILINFO i; char err[80]; unsigned got = 0;
        const FRESULT r = f_stat(save_path, &i);
        if (r == FR_NO_FILE || r == FR_NO_PATH) return;                /* never saved */
        u8 *b = new u8[CART_MAX_FILE + 1];
        const bool ok = b && r == FR_OK && read_file(save_path, b, CART_MAX_FILE + 1, &got, err, sizeof err)
                        && !cart_attach_crt(b, got, err, sizeof err) && cart_keeps_flash();
        delete [] b;
        if (!ok) { cart_attach_crt(d, dn, err, sizeof err); save_path[0] = 0; save_failed = true; }
        save_serial = save_seen = cart_save_serial();
    }
    void save_load(const u8 *d = nullptr, unsigned dn = 0)
    {
        save_path[0] = 0; save_failed = false; save_count = 0;
        save_serial = save_seen = cart_save_serial();
        if (!cart_save_size() || !sd_ok) return;
        char t[33]; unsigned n = 0;
        for (const char *p = ::cart_name(); *p && n < 32; p++) {
            const char c = *p;
            if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-') t[n++] = c;
            else if (n && t[n - 1] != ' ') t[n++] = ' ';
        }
        while (n && t[n - 1] == ' ') n--;
        t[n] = 0;
        CString s; s.Format("SD:/saves/%s%s%08X.%s", t, n ? " " : "", cart_rom_crc(), cart_keeps_flash() ? "crt" : "bin");
        strcpy(save_path, s);
        if (cart_keeps_flash()) { flash_load(d, dn); return; }
        static u8 e[2048];
        FIL f; UINT got = 0;
        const FRESULT r = f_open(&f, save_path, FA_READ | FA_OPEN_EXISTING);
        if (r == FR_NO_FILE || r == FR_NO_PATH) return;                /* never saved */
        if (r == FR_OK) {
            const bool ok = f_size(&f) == sizeof e && f_read(&f, e, sizeof e, &got) == FR_OK && got == sizeof e;
            f_close(&f);
            if (ok) { cart_eeprom_load(e); return; }
        }
        save_path[0] = 0; save_failed = true;       /* unreadable: do not write over it */
    }
    void save_flush()
    {
        while (save_busy) CScheduler::Get()->Yield();
        const u32 now = cart_save_serial();
        if (!cart_save_size() || now == save_serial || !save_path[0]) return;
        save_busy = true;
        f_mkdir("SD:/saves");
        if (cart_keeps_flash()) {
            u8 *b = new u8[CART_MAX_FILE];
            const unsigned n = b ? cart_export_crt(b) : 0;
            save_failed = !n || !store_file(save_path, b, n);
            delete [] b;
        } else {
            static u8 d[2048];
            cart_eeprom_get(d);
            save_failed = !store_file(save_path, d, sizeof d);
        }
        if (!save_failed) { save_serial = now; save_count++; }
        save_busy = false;
    }
    void save_tick()
    {
        const u32 now = cart_save_serial();
        if (now == save_serial || save_busy) return;
        if (now != save_seen) { save_seen = now; save_at = pmu() + pmu_hz; return; }
        if (pmu() < save_at) return;
        save_flush();
        save_at = pmu() + 10 * pmu_hz;               /* the next try, if it failed */
    }
    int attach_cart(const u8 *d, unsigned n, char *err, unsigned en)
    {
        save_flush();
        const int rc = cart_attach_crt(d, n, err, en);
        if (!rc) save_load(d, n);
        return rc;
    }
    void detach_cart() { save_flush(); cart_detach(); save_load(); }

    /* Store the disk in drive 8: to its own file (to = ""), or a new one. A
       disk that no longer fits into a .d64 becomes a .g64 next to it. The
       disk then belongs to that file. 0, or -1 and why ("exists": it would
       replace another file and over is not set). */
    int save_disk(const char *to, bool over, char *err, unsigned en, int u = 0)
    {
        const auto no = [&](const char *why) { strncpy(err, why, en - 1); err[en - 1] = 0; return -1; };
        const drive_ops &d = *drive_unit[u];
        char path[256] = "";
        strncpy(path, to[0] ? to : disk_path[u], 250);
        const unsigned l = strlen(path);
        if (l < 6 || path[l - 4] != '.') return no("This name cannot be used.");
        if (!d.has_disk()) return no("There is no disk in the drive.");
        static bool saving;
        if (saving) return no("The disk is already being saved.");
        const unsigned serial = disk_serial[u];
        const auto own = [&]() { return !strcmp(path, disk_path[u]); };
        const auto there = [&]() { FILINFO i; return f_stat(path, &i) == FR_OK; };
        const auto type = [&](const char *t) { if (!has_ext(path, t)) { path[l - 3] = t[0]; path[l - 2] = t[1]; path[l - 1] = t[2]; } };
        bool g64 = d.is_g64();
        const bool d81 = d.is_1581();
        /* A PC disk is saved as a raw image, also when it came as an .imd. */
        if (!d.is_pc()) type(d.is_hd() ? "d8h" : d81 ? "d81" : g64 ? "g64" : "d64"); else if (!has_ext(path, "ima")) type("img");
        if (!own() && !over && there()) return no("exists");
        u8 *img = new u8[DRIVE_IMAGE_MAX], *work = new u8[DRIVE_IMAGE_MAX];
        int rc = -1;
        saving = true;
        if (!img || !work) no("There is not enough memory.");
        else {
            unsigned n = d.save(g64, img, DRIVE_IMAGE_MAX, work, err, en);
            if (!n && !g64 && !d81) {
                type("g64");
                if (!over && there()) n = 0, no("This disk needs a .g64 file, and one with this name exists.");
                else n = d.save(true, img, DRIVE_IMAGE_MAX, work, err, en);
            }
            if (n) {
                if (store_file(path, img, n)) {
                    if (serial == disk_serial[u]) note_disk(path, true, u);   /* not when another disk went in meanwhile */
                    err[0] = 0; rc = 0;
                }
                else { if (serial == disk_serial[u]) d.set_dirty(); no("The file cannot be written. The drive may be full, removed or write-protected."); }
            }
        }
        saving = false;
        delete [] img; delete [] work;
        return rc;
    }
    /* put: data for path at byte "at" (0 starts anew; "over=1" may replace a
       file), written to PATH.part. done: all "size" bytes are there, give it
       its name. drop: forget the upload. mkdir, rename (to=), delete. A piece
       or "done" may be sent again when its answer was lost. */
    bool web_file(const char *what, const char *params, const u8 *d, unsigned n, char *err, unsigned en)
    {
        static const char *const all[] = { "put", "done", "drop", "mkdir", "rename", "delete", "save" };
        unsigned c = 0;
        while (c < 7 && strcmp(what, all[c])) c++;
        if (c == 7) return false;
        const auto no = [&](const char *why) { strncpy(err, why, en - 1); err[en - 1] = 0; return true; };
        const auto why = [&](FRESULT r) {
            switch (r) {
            case FR_OK: return true;
            case FR_INVALID_NAME: return no("This name cannot be used.");
            case FR_EXIST: return no("exists");
            case FR_NO_FILE: case FR_NO_PATH: return no("It is no longer there.");
            case FR_DENIED: return no("The drive refused this. It may be full.");
            case FR_WRITE_PROTECTED: return no("This drive is write-protected.");
            default: return no("The drive cannot be written.");
            }
        };
        char path[256] = "", num[24] = "", part[264];
        form_field(params, "path", path, sizeof path);
        FILINFO info;
        if (c == 6) {                                   /* the disk in a drive, to its own file or to path */
            drive_status ds;
            const int u = form_field(params, "unit", num, sizeof num) && num[0] == '2';
            drive_unit[u]->get_status(&ds);
            if (ds.motor && !(form_field(params, "force", num, sizeof num) && num[0] == '1')) return no("busy");
            const char *to = path[0] ? path : disk_path[u];
            if (!to[0]) return no("Open the folder where the disk should go first.");
            if (!web_may_change(to, false)) return no("This name cannot be used.");
            save_disk(path, form_field(params, "over", num, sizeof num) && num[0] == '1', err, en, u);
            return true;
        }
        bool dir = c == 3;
        if (c >= 4) {
            const FRESULT r = web_path_ok(path) ? f_stat(path, &info) : FR_NO_PATH;
            if (r != FR_OK) return why(r);
            dir = (info.fattrib & AM_DIR) != 0;
        }
        if (!web_may_change(path, dir)) return no(strncmp(path, "SD:", 3) ? "This name cannot be used." : "The RAD's own files on the SD card cannot be changed here. Use a folder.");
        strcpy(part, path); strcat(part, ".part");
        FIL f;
        switch (c) {
        case 0: {
            const unsigned at = form_field(params, "at", num, sizeof num) ? parse_num(num, 10) : 0;
            if (!d) return no("No data came with this command.");
            if (!at && f_stat(path, &info) == FR_OK) {
                if (info.fattrib & AM_DIR) return no("There is a folder with this name.");
                if (!form_field(params, "over", num, sizeof num) || num[0] != '1') return no("exists");
            }
            FRESULT r = f_open(&f, part, at ? FA_WRITE | FA_OPEN_EXISTING : FA_WRITE | FA_CREATE_ALWAYS);
            if (r != FR_OK) return why(r);
            if (f_size(&f) < at) { f_close(&f); return no("A piece of this file is missing. Send it again."); }
            r = f_lseek(&f, at);
            for (unsigned o = 0; r == FR_OK && o < n; ) {
                UINT got = 0; const unsigned want = n - o < 16384 ? n - o : 16384;
                r = f_write(&f, d + o, want, &got);
                if (r == FR_OK && got < want) { f_close(&f); f_unlink(part); return no("The drive is full."); }
                o += got;
                CScheduler::Get()->Yield();       /* the menu and the network go on */
            }
            const FRESULT rc = f_close(&f);
            return why(r != FR_OK ? r : rc);
        }
        case 1: {
            const unsigned size = form_field(params, "size", num, sizeof num) ? parse_num(num, 10) : 0;
            FRESULT r = f_stat(part, &info);
            if (r == FR_NO_FILE && f_stat(path, &info) == FR_OK && info.fsize == size) return true;   /* done before */
            if (r != FR_OK) return why(r);
            if (info.fsize != size) return no("The file arrived incomplete. Send it again.");
            r = f_unlink(path);
            if (r != FR_OK && r != FR_NO_FILE) return why(r);
            return why(f_rename(part, path));
        }
        case 2: f_unlink(part); return true;
        case 3: return why(f_mkdir(path));
        case 4: {
            char to[256] = "";
            form_field(params, "to", to, sizeof to);
            if (!web_may_change(to, dir)) return no("This name cannot be used here.");
            const char *a = strchr(path, ':'), *b = strchr(to, ':');
            if (a - path != b - to || strncmp(path, to, unsigned(a - path))) return no("A file cannot be moved to another drive.");
            const FRESULT r = f_rename(path, to);
            if (r == FR_OK) disk_moved(path, to);
            return why(r);
        }
        default: {
            const FRESULT r = f_unlink(path);
            return dir && r == FR_DENIED ? no("This folder is not empty. Delete the files in it first.") : why(r);
        }
        }
    }
    u8 *web_read(const char *path, unsigned *got, char *err, unsigned en)
    {
        const auto no = [&](const char *why) { strncpy(err, why, en - 1); err[en - 1] = 0; return static_cast<u8 *>(nullptr); };
        FIL f; UINT g = 0;
        if (!web_path_ok(path) || !(has_prg_ext(path) || has_ext(path, "img")) || f_open(&f, path, FA_READ | FA_OPEN_EXISTING) != FR_OK) return no("This file cannot be opened.");
        const u64 n = f_size(&f);
        if (!n || n > RK_FILE_MAX) { f_close(&f); return no(n ? "This file is too large." : "This file is empty."); }
        u8 *d = new u8[unsigned(n)];
        const FRESULT r = d ? f_read(&f, d, UINT(n), &g) : FR_NOT_ENOUGH_CORE;
        f_close(&f);
        if (r != FR_OK || g != n) { delete [] d; return no("This file cannot be read."); }
        *got = g;
        return d;
    }

    /* A command from the web page; core 2 is paused (menu open: only "menu"). */
    int web_do(const char *what, const u8 *d, unsigned n, const char *name, char *err, unsigned en)
    {
        const auto no = [&](const char *why) { strncpy(err, why, en - 1); err[en - 1] = 0; return -1; };
        if (!strcmp(what, "menu")) {
            if (m.menu_open) m.menu_close = true; else { emu_menu_req = 1; full_barrier(); }
            return 0;
        }
        if (!strcmp(what, "reset")) { web_restart(); return 0; }
        if (!strcmp(what, "reboot")) { c64_clear_ram(); web_restart(); return 0; }
        if (!strcmp(what, "uncart")) { detach_cart(); web_restart(); return 0; }
        if (!strcmp(what, "eject")) { forget_disk(); return 0; }
        if (!strcmp(what, "eject2")) { forget_disk(1); return 0; }
        if (!strcmp(what, "drive2off")) { set_drive2(false); return 0; }
        if (!strcmp(what, "drive2on")) return set_drive2(true) ? 0 : no(no_second);
        if (!strcmp(what, "page")) { prn_eject(); return 0; }
        if (!strncmp(what, "printer", 7)) {          /* printer0: off; printer1, 2, 3: MPS, Epson, Okimate; printerpng, txt, prn */
            UceSettings &s = ui.settings; const char *v = what + 7;
            if (*v >= '0' && *v <= '3' && !v[1]) { s.printer = *v != '0'; if (s.printer) s.printer_type = *v - '1'; }
            else if (!strcmp(v, "png")) s.printer_output = PRN_PNG;
            else if (!strcmp(v, "txt")) s.printer_output = PRN_TEXT;
            else if (!strcmp(v, "prn")) s.printer_output = PRN_RAW;
            else return no("Unknown printer command.");
            set_printer(s);
            return 0;
        }
        if (!strcmp(what, "modemoff")) { set_modem(0, ui.settings.modem_at); return 0; }
        if (!strcmp(what, "modemon")) { set_modem(1, ui.settings.modem_at); return 0; }
        if (!strcmp(what, "modemfast")) { set_modem(2, ui.settings.modem_at); return 0; }
        if (!strcmp(what, "dolphinon") || !strcmp(what, "dolphinoff")) return set_dolphin(!what[9], err, en) ? 0 : -1;
        if (!strcmp(what, "col80on") || !strcmp(what, "col80off")) {
            if (what[6] == 'n' && c64_get_80() < 0) return no("This KERNAL has no 80 columns.");
            c64_set_80(what[6] == 'n'); return 0;
        }
        if (!strcmp(what, "c64videoon") || !strcmp(what, "c64videooff")) { nv_want = ui.settings.c64_video = !what[10]; return 0; }
        if (!strcmp(what, "shareoff")) { set_bus_share(false); return 0; }
        if (!strcmp(what, "shareon")) { set_bus_share(true); return 0; }
        if (!strcmp(what, "driveoff")) { set_drive(false); return 0; }
        if (!strcmp(what, "driveon")) {
            if (!dos_rom_ok) return no(no_dos_rom);
            set_drive(true);
            return 0;
        }
        if (!strncmp(what, "tape", 4)) {
            static const char *const ops[] = { "play", "stop", "rewind", "forward", "out" };
            for (int i = 0; i < 5; i++) if (!strcmp(what + 4, ops[i])) { if (!tape_in) return no("There is no tape."); tape_do(i); return 0; }
        }
        if (!d || !n) return no("No file came with this command.");
        if (!strcmp(what, "prg")) {
            if (n < 3 || n > sizeof prg_buffer) return no("This is not a program (3 bytes to 64 KB).");
            if (cart_type() >= 0) return no("Remove the cartridge first; programs start from BASIC.");
            if (sid_is(d, n)) return no("This is a SID file. Name it .sid to play it.");
            memcpy(prg_buffer, d, n);
            web_restart();
            pending_prg_bytes = n; pending_prg_run = true; web_prg_frames = 150;
            return 0;
        }
        if (!strcmp(what, "sid")) {
            sid_tune t;
            if (n > SID_FILE_MAX) return no("This SID file is too large.");
            if (sid_parse(d, n, &t, err, en)) return -1;
            if (cart_type() >= 0) return no("Remove the cartridge first; tunes start from BASIC.");
            sid_stop();                /* it reads sid_buffer; the reset below puts the SIDs back */
            memcpy(sid_buffer, d, n); sid_bytes = n;
            find_lengths("");
            sids_apply(ui.settings); audio_set(ui.settings.sid1_hdmi, ui.settings.sid_model, ui.settings.sampler);
            web_restart();
            web_sid_song = 1;          /* 0 + 1: the tune's own choice */
            return 0;
        }
        if (!strcmp(what, "mod")) {
            if (n > MOD_FILE_MAX) return no("This MOD file is too large.");
            if (mod_check(d, n, err, en)) return -1;
            if (cart_type() >= 0) return no("Remove the cartridge first; tunes start from BASIC.");
            if (!ui.settings.hdmi_audio) return no(no_mod_sound);
            mod_stop(); tape_out();        /* they use the buffer */
            memcpy(mod_buffer, d, n);
            web_restart();
            web_mod_bytes = n;
            return 0;
        }
        if (!strcmp(what, "tap") || !strcmp(what, "tapin")) {
            const bool run = !what[3];
            if (n > MOD_FILE_MAX) return no("This TAP file is too large.");
            if (tape_check(d, n, err, en)) return -1;
            if (run) if (const char *why = no_tape_run()) return no(why);
            const bool tune = mod_playing;
            mod_stop(); tape_out();
            memcpy(mod_buffer, d, n);
            if (tape_put(n, name, err, en)) return -1;
            if (run) { web_restart(); c64_tape_auto(); strcpy(pending_type, tape_keys); web_type_frames = 150; }
            else if (tune) web_restart();
            return 0;
        }
        if (!strcmp(what, "crt")) {
            if (n > CART_MAX_FILE) return no("This cartridge file is too large.");
            if (attach_cart(d, n, err, en)) return -1;
            web_restart();
            return 0;
        }
        if (!strcmp(what, "disk2")) {
            if (const char *why = disk_problem(d, n)) return no(why);
            if (drive_unit[1]->insert(d, n, err, en)) return -1;
            note_disk(name, strchr(name, ':') != nullptr, 1);
            return set_drive2(true) ? 0 : no(no_second);
        }
        if (!strcmp(what, "disk") || !strcmp(what, "diskrun")) {
            if (const char *why = disk_problem(d, n)) return no(why);
            if (!strcmp(what, "diskrun") && cart_type() >= 0) return no("Remove the cartridge first, or insert the disk without starting it.");
            if (drive_insert(d, n, err, en)) return -1;
            note_disk(name, strchr(name, ':') != nullptr);
            if (!drive_enabled) set_drive(true);
            if (!strcmp(what, "diskrun")) {
                c64_clear_ram(); web_restart();
                type_load(pending_type);
                web_type_frames = 150;
            }
            return 0;
        }
        return no("Unknown command.");
    }
    /* Core 2 resets the C64 when it runs on, and then loads or types what
       the web page asked for once BASIC is ready. */
    unsigned web_prg_frames = 0, web_type_frames = 0, web_sid_song = 0, web_mod_bytes = 0;      /* song + 1 */
    void web_restart() { web_prg_frames = web_type_frames = web_sid_song = web_mod_bytes = 0; m.reset_request = true; }

    /* A .sid tune (in sid_buffer, sid_bytes long): start it when BASIC is
       ready. Right after a reset. 0, or -1 and why. */
    unsigned pending_sid_frames = 0, sid_bytes = 0;
    songlen lengths = {};
    /* The song lengths of the tune in sid_buffer, from HVSC's list: in the
       collection the tune is from, else on the SD card or a USB stick. */
    void find_lengths(const char *tune)
    {
        songlen_begin(&lengths, sid_buffer, sid_bytes);
        if (sid_buffer[15] < 2 && !sid_buffer[14]) return;      /* one song: it plays on anyway */
        char dir[256];
        strncpy(dir, tune, sizeof dir - 1); dir[sizeof dir - 1] = 0;
        for (unsigned l = strlen(dir); l; ) {
            while (l && dir[l - 1] != '/') l--;
            dir[l] = 0;
            if (l && lengths_in(dir)) return;
            if (l) l--;
        }
        static const char *const drives[] = { "SD:/", "SD:/C64Music/", "USB0:/", "USB0:/C64Music/", "USB1:/", "USB1:/C64Music/" };
        for (const char *d : drives) if (lengths_in(d)) return;
    }
    bool lengths_in(const char *dir)
    {
        static const char *const names[] = { "DOCUMENTS/Songlengths.md5", "Songlengths.md5" };
        static char piece[65536];
        for (const char *name : names) {
            char path[300]; FIL f; UINT got = 0;
            strcpy(path, dir); strcat(path, name);
            if (f_open(&f, path, FA_READ | FA_OPEN_EXISTING) != FR_OK) continue;
            lengths.state = 0; lengths.pos = 0;
            while (f_read(&f, piece, sizeof piece, &got) == FR_OK && got && !songlen_feed(&lengths, piece, got)) { }
            f_close(&f);
            if (songlen_end(&lengths)) return true;
        }
        return false;
    }
    int sid_start(unsigned song, char *err, unsigned en)
    {
        if (sid_open(sid_buffer, sid_bytes, song, err, en)) return -1;
        sid_lengths(lengths.len, lengths.songs);
        pending_sid_frames = 150;
        return 0;
    }
    /* The datasette, its .tap file in mod_buffer. Emulation paused. */
    char tape_name[64] = "";
    static constexpr const char *tape_keys = "LOAD\rRUN\r";
    static const char *no_tape_run()
    {
        if (cart_type() >= 0) return "Remove the cartridge first; tapes start from BASIC.";
        return c64_tape_kernal() ? nullptr : "This KERNAL cannot load from tape. Choose the original one: F2, ROMs.";
    }
    void tape_out() { c64_tape_remove(); tape_name[0] = 0; }
    int tape_put(unsigned n, const char *path, char *err, unsigned en)
    {
        if (c64_tape_insert(mod_buffer, n, err, en)) return -1;
        const char *b = path;
        for (const char *p = path; *p; p++) if (*p == '/' || *p == ':') b = p + 1;
        strncpy(tape_name, b, sizeof tape_name - 1); tape_name[sizeof tape_name - 1] = 0;
        return 0;
    }
    void tape_do(int op)
    {
        tape_status t; tape_get_status(&t);
        switch (op) {
        case UceHost::TAPE_PLAY: c64_tape_play(true); break;
        case UceHost::TAPE_STOP: c64_tape_play(false); break;
        case UceHost::TAPE_REWIND: c64_tape_seek(0); break;
        case UceHost::TAPE_FORWARD: c64_tape_seek(t.ms + 60000); break;
        case UceHost::TAPE_OUT: tape_out(); break;
        }
    }
    /* A .mod file (in mod_buffer), as with a tune: right after a reset. */
    unsigned pending_mod_frames = 0;
    static constexpr const char *no_mod_sound = "Switch on HDMI Sound first: the RAD plays MOD files itself.";
    int mod_start(unsigned n, char *err, unsigned en)
    {
        if (mod_open(mod_buffer, n, 48000, err, en)) return -1;
        pending_mod_frames = 150;
        return 0;
    }
    void mod_go()                      /* BASIC is ready */
    {
        char keys[12];
        mod_begin(c64_ram(), keys);
        if (strlen(m.pending_keys) + strlen(keys) < sizeof m.pending_keys) strcat(m.pending_keys, keys);
    }
    /* The SIDs as the tune wants them. Models the file does not name, and
       volumes, are the user's. */
    static void tune_sids(const UceSettings &s)
    {
        const sid_tune &t = sid_now;
        xsid_set_tune(t.sid2, t.sid3);
        for (unsigned g = 0; g < 3; g++) {
            const int model = t.model[g] >= 0 ? t.model[g] : t.model[0] >= 0 ? t.model[0] : s.sid_model;
            if (!g) audio_set(s.sid1_hdmi || t.sid2, model, s.sampler);
            xsid_set_model(g, model);
            audio_set_group(g, model, s.sid_vol[g != 0], !t.sid2 || g == 2 ? 5 : g ? 7 : 3);
        }
    }
    void sid_go()                      /* BASIC is ready */
    {
        tune_sids(ui.settings);
        char keys[12];
        sid_begin(c64_ram(), keys);
        if (strlen(m.pending_keys) + strlen(keys) < sizeof m.pending_keys) strcat(m.pending_keys, keys);
    }

    /* The emulated SIDs on HDMI. */
    static void sids_apply(const UceSettings &s)
    {
        if (sid_playing) { tune_sids(s); return; }      /* the menu's setup comes back with the next reset */
        xsid_set(u16(s.sid2_addr), unsigned(s.sid_split), s.sid_mirror != 0);
        xsid_set_model(0, s.sid_model); xsid_set_model(1, s.sid2_model);
        audio_set_group(0, s.sid_model, s.sid_vol[0], s.sid_pan[0]);
        audio_set_group(1, s.sid2_model, s.sid_vol[1], s.sid_pan[1]);
    }

    /* The second real SID, by menu choice (0-3). */
    void sid2_set(int v)
    {
        static const u16 bases[] = C64_SID2_BASES;
        if (const u16 b = c64_sid2()) bus_w(b + 0x18, 0);
        c64_set_sid2(v >= 1 && v <= 3 ? bases[v - 1] : 0);
        memset(sid2_shadow, 0, sizeof sid2_shadow);
    }

    /* Is there a SID of its own at that address? Voice 3's waveform can be
       read back: start SID 1's stopped and the other one running, then look
       which one moves. Menu open: emulation paused, both silent. */
    int sid2_test()
    {
        const u16 b = c64_sid2();
        if (!b) return 0;
        const u16 base[2] = { b, 0xd400 };
        const u8 *const shadow[2] = { sid2_shadow, sid_shadow };
        bus_w(0xd412, 0x08);                               /* SID 1: test bit, stands still */
        bus_w(b + 0x0e, 0x55); bus_w(b + 0x0f, 0x7a);
        bus_w(b + 0x12, 0x28); bus_w(b + 0x12, 0x20);      /* the other: sawtooth, running */
        unsigned moves[2] = { 0, 0 };
        u8 last[2] = { bus_r(b + 0x1b), bus_r(0xd41b) };
        for (unsigned i = 0; i < 64; i++) {
            CTimer::SimpleusDelay(150);
            for (unsigned n = 0; n < 2; n++) {
                const u8 v = bus_r(base[n] + 0x1b);
                if (v != last[n]) moves[n]++;
                last[n] = v;
            }
        }
        for (unsigned n = 0; n < 2; n++) {
            bus_w(base[n] + 0x0e, shadow[n][0x0e]); bus_w(base[n] + 0x0f, shadow[n][0x0f]);
            bus_w(base[n] + 0x12, shadow[n][0x12]);
        }
        return moves[1] > 32 ? 2 : moves[0] > 32 ? 1 : 0;
    }

    /* Saved settings, before the emulation starts (the bus is ours). */
    static void input_settings(const UceSettings &s)
    {
        usbin_set_mouse(s.usb_mouse); usbin_set_mouse_speed(s.mouse_speed); usbin_set_keypad(s.keypad_joy);
    }
    void apply_boot_settings()
    {
        const UceSettings &s = ui.settings;
        input_settings(s);
        if (s.reu_kb) reu_set_size(unsigned(s.reu_kb));
        if (s.turbo > 1) c64_set_turbo(unsigned(s.turbo));
        c64_set_badline(s.badline != 0);
        c64_set_turbo_mode(s.turbo_mode);
        cia_apply_mode(s.cia_type);
        sid2_set(s.sid2);
        m.sid2_kernel = this;
        m.sid2 = [](void *k, int v) { static_cast<Kernel *>(k)->sid2_set(v); return static_cast<Kernel *>(k)->sid2_test(); };
        c64_set_sampler(s.sampler != 0);
        uci_start();
        set_modem(ui.settings.modem, ui.settings.modem_at);
        set_printer(s);
        c64_set_uci(s.uci != 0);
        audio_set(s.sid1_hdmi, s.sid_model, s.sampler);
        sids_apply(s);
        audio_set_drive(s.drive_sound);
#ifdef RK_HAVE_DOS1541
        drive_set_device(s.drive_number);
        drive_unit[1]->set_device(s.drive2_number);
#endif
        if (s.hdmi_audio) sound_on(true);
        if (s.composite) { vicii_kawari_set_color_mode(1); vicii_color_update_palette(nullptr); }
        hdmi_sync.want = s.hdmi_sync != 0;
        nv_want = s.c64_video != 0;
        if (s.tv_out == TV_PAL60) tv_colour(true, true);
        c64_set_80(s.columns80 != 0);
        time_set(false);
        m.web_state = [](void *k, CString &out) { static_cast<Kernel *>(k)->web_state(out); };
        m.web_list = [](void *k, const char *p, unsigned from, bool all, char *out, unsigned n) { return static_cast<Kernel *>(k)->web_list(p, from, all, out, n); };
        m.web_get = [](void *k, const char *path, unsigned at, u8 *buf, unsigned max) {
            FIL f; UINT got = 0;
            if (!static_cast<Kernel *>(k)->web_path_ok(path) || f_open(&f, path, FA_READ | FA_OPEN_EXISTING) != FR_OK) return -1;
            FRESULT r = at > f_size(&f) ? FR_INVALID_PARAMETER : f_lseek(&f, at);
            if (r == FR_OK) r = f_read(&f, buf, max, &got);
            f_close(&f);
            return r == FR_OK ? int(got) : -1;
        };
        m.web_file = [](void *k, const char *what, const char *params, const u8 *d, unsigned n, char *err, unsigned en) {
            return static_cast<Kernel *>(k)->web_file(what, params, d, n, err, en); };
        m.web_read = [](void *k, const char *p, unsigned *n, char *err, unsigned en) { return static_cast<Kernel *>(k)->web_read(p, n, err, en); };
        m.cart_do = [](void *k, const u8 *d, unsigned n, char *err, unsigned en) {
            if (d) return static_cast<Kernel *>(k)->attach_cart(d, n, err, en);
            static_cast<Kernel *>(k)->detach_cart(); return 0; };
        m.cart_saves = &save_count; m.cart_unsaved = &save_serial; m.cart_failed = &save_failed;
        m.rest = [](void *k, const RestRequest &q, RestAnswer &a) { return rest_handle(static_cast<Kernel *>(k)->rest, q, a); };
        m.rest_on = &ui.settings.rest;
        m.web_do = [](void *k, const char *what, const u8 *d, unsigned n, const char *name, char *err, unsigned en) {
            return static_cast<Kernel *>(k)->web_do(what, d, n, name, err, en); };
        m.set_rom = [](void *k, int slot, const char *src, char *err, unsigned n) {
            Kernel *const t = static_cast<Kernel *>(k);
            return slot < 8 ? t->set_rom(slot, src, err, n) : t->rom_copy_start(slot, err, n) ? 0 : -1; };
#ifdef RK_HAVE_JIFFY
        jiffy = s.jiffy != 0;
#endif
        { char e[128]; if (!s.dolphin || !apply_dolphin(true, e, sizeof e)) apply_roms(); }
        c64_reset();
#ifdef RK_HAVE_DOS1541
        c64_share_bus(s.bus_share != 0);
        if (s.drive_emulated) set_drive(true);
#endif
    }

    /* Runs with the emulation paused. */
    void menu()
    {
        bus_w(0xd418, 0);                 /* silence the SID */
        if (c64_sid2()) bus_w(c64_sid2() + 0x18, 0);
        bus_w(0xdc02, 0xff); bus_w(0xdc03, 0x00);
        while (rad_button()) { service_network(); CTimer::SimpleMsDelay(10); }
        menu_palette(true);
        save_flush();
        m.menu_close = false; m.menu_open = true;
        ui.run();
        m.menu_open = false;
        if (ui.released) released = true;

        /* Put back what the program had in CIA1 and the SID volume. */
        bus_w(0xdc02, cia1_shadow[2]); bus_w(0xdc03, cia1_shadow[3]); bus_w(0xdc00, cia1_shadow[0]);
        if (!released && c64_sid2()) bus_w(c64_sid2() + 0x18, sid2_shadow[0x18]);
        if (!released) bus_w(0xd418, sid_shadow[0x18]);
        menu_palette(false);
        screen.Write("\x1b[0m", 4);
        shown_serial = ~0u;               /* redraw the whole picture */
        present();                        /* core 2 restarts its timing after the menu */
    }

    /* Hand the bus back to the native 6510; stay on the LAN so a RAM boot
       can start a kernel (which takes over again). */
    void idle_released()
    {
        m.running = false;
        m.message = "bus released; native C64 running";
        bus_crit_enter();
        rad_release();
        bus_crit_leave();
        screen.Write("\x1b[H\x1b[J", 6);
        if (tv.composite) tvtext.begin(screen);
        m.say("The bus is back with the real C64 (native screen is on).\n");
        m.say("Power-cycle the Pi, or RAM-boot a kernel over the LAN, to take over again.\n");
        while (!m.boot_commit) { service_network(); CTimer::SimpleMsDelay(10); }
    }

    /* Timer event stream on this core: wakes wfe every 2^7 ticks of 19.2
       MHz (cntkctl is per core). Naps only if it really wakes wfe;
       otherwise a nap would last until the next interrupt. */
    static void setup_naps()
    {
        u64 k; asm volatile("mrs %0, cntkctl_el1" : "=r"(k));
        k = (k & ~0xfcull) | (6ull << 4) | (1ull << 2);
        asm volatile("msr cntkctl_el1, %0; isb" :: "r"(k));
        asm volatile("mrs %0, cntkctl_el1" : "=r"(k));
        nap_cntkctl = u32(k);
        u64 worst = 0;
        asm volatile("sevl; wfe" ::: "memory");      /* clear a pending event */
        for (unsigned i = 0; i < 32; i++) {
            const u64 a = pmu();
            asm volatile("wfe" ::: "memory");
            const u64 d = pmu() - a;
            if (d > worst) worst = d;
            if (worst > pmu_hz / 1000) break;
        }
        nap_worst_us = u32(worst / (pmu_hz / 1000000));
        nap_ok = worst < pmu_hz / 50000;
    }

    /* Core 2: the frame loop. The emulation and every real-chip access run
       here with interrupts off and nothing else in the way; core 0 (Circle)
       stops it only at a frame end outside serial-bus mode, or for the menu.
       No heap and no Circle calls here: Circle runs single-core. */
    void emu_loop()
    {
        initCycleCounter();               /* RAD bus timings count this core's cycles */
        setup_naps();
        nap_min_ticks = pmu_hz / 50000;   /* 20 us */
        t0_ticks = pmu(); t0_clk = c64_clock(); iec_locked = false;
        u64 last_report = pmu(), report_frames = 0, report_busy = 0, report_wait = wait_ticks;
        bool button_was_down = rad_button(), freeze_wait = false;
        u64 button_at = 0;
        while (!m.boot_commit && !emu_stop && !released) {
            /* Leave serial-bus mode after iec_quiet_ms (a second), but
               not while the C64 still holds ATN, CLK or DATA low (a transfer
               is only paused while the drive reads a block). Ten seconds is
               the limit either way. Outside the mode, core 0 may pause the
               emulation at a frame end for a web request. */
            if (iec_active) {
                const u64 quiet = c64_clock() - iec_change_clk;
                if ((quiet > iec_quiet_ms * (c64_hz / 1000) && (iec_last_out & 0x38) == 0) || quiet > iec_held_ms * (c64_hz / 1000) || iec_test_over())
                    iec_leave();
            }
            if (video_req) {
                c64_set_video(c64_hz, video_req == 2);
                video_req = 0;
                hdmi_sync.again(c64_ntsc ? 3600 : 3000);
                t0_ticks = pmu(); t0_clk = c64_clock(); rk_fb_invalidate = 1;
            }
            if (prof_events_req) { prof_events_req = false; c64_prof_events_init(); }
            const u64 f0 = pmu();
            /* Every 25th frame: measure the real ARM clock over the frame,
               with naps off (wfe stops the cycle counter). */
            const bool measure = (report_frames % 25) == 0;
            const bool nap_save = nap_ok;
            if (measure) nap_ok = false;
            const u64 c0 = arm_cycles();
            if (__atomic_load_n(&tod_known, __ATOMIC_ACQUIRE))
                c64_time(unsigned((s64(f0) - __atomic_load_n(&tod_midnight, __ATOMIC_RELAXED)) / s64(pmu_hz / 10) % 864000), __atomic_load_n(&tod_ti, __ATOMIC_RELAXED));
            c64_run_frame(c64_frame_cycles * 2);
            if (measure) { track_arm_clock(f0, c0); nap_ok = nap_save; }
            refresh_sid();
            const u64 fe0 = pmu();
            report_busy += fe0 - f0;
            report_frames++;
            if (iec_active) hs_shift = 0; else t0_ticks += hs_take_shift();
            nv_frame_end();
            hs_frame_tick = t0_ticks + clk_to_ticks(c64_clock());
            __atomic_store_n(&emu_frame_seq, emu_frame_seq + 1, __ATOMIC_RELEASE);
            asm volatile("sev" ::: "memory");   /* wake core 0: new picture */

            if (reset_test_req) {
                const bool pulse = reset_test_req == 1;
                reset_test_req = 0;
                iec_leave();
                bus_crit_enter();
                rad_poke(0xdd03, 0xff);
                const u8 before = rad_peek(0xdd03);
                bus_crit_leave();
                reset_c64(pulse);             /* pulses the real RESET line (unless control) */
                bus_crit_enter();
                const u8 after = rad_peek(0xdd03);
                bus_crit_leave();
                reset_test_res = 1u << 16 | unsigned(after) << 8 | before;
                t0_ticks = pmu(); t0_clk = c64_clock(); iec_locked = false;
            }
            if (m.reset_request) {
                m.reset_request = false;
                iec_leave();
                reset_c64();              /* forgets what waited to be loaded or typed */
                t0_ticks = pmu(); t0_clk = c64_clock(); iec_locked = false;
                pending_prg_frames = web_prg_frames; pending_type_frames = web_type_frames;
                web_prg_frames = web_type_frames = 0;
                if (web_sid_song) { char why[64]; sid_start(web_sid_song - 1, why, sizeof why); web_sid_song = 0; }
                if (web_mod_bytes) { char why[64]; mod_start(web_mod_bytes, why, sizeof why); web_mod_bytes = 0; }
            }
            if (pending_sid_frames && --pending_sid_frames == 0) sid_go();
            if (pending_mod_frames && --pending_mod_frames == 0) mod_go();
            if (mod_playing) mod_frame(c64_ram(), mem_color_ram_vicii);
            if (sid_playing) { const int to = sid_frame(c64_ram(), c64_get_stats()->pc); if (to >= 0) c64_jump(u16(to)); }
            if (pending_prg_frames && --pending_prg_frames == 0)
                m.load_prg(prg_buffer, pending_prg_bytes, pending_prg_run);
            if (pending_type_frames && --pending_type_frames == 0) {
                const unsigned used = strlen(m.pending_keys);
                if (used + strlen(pending_type) < sizeof m.pending_keys) strcpy(m.pending_keys + used, pending_type);
            }

            /* A reset button on the C64's RESET line resets the real chips
               and drives; reset the emulation too, once it is released. */
            static bool reset_seen_high;
            if (!rad_reset_line()) reset_seen_high = true;
            else if (reset_seen_high) {
                const u64 r0 = pmu();
                while (rad_reset_line() && pmu() - r0 < 5 * pmu_hz) { }
                iec_leave();              /* as the menu does: no serial-bus mode after a reset */
                reset_c64(false);
                t0_ticks = pmu(); t0_clk = c64_clock(); iec_locked = false;
            }

            const bool button = rad_button();
            bool open_menu = false;
            if (button && !button_was_down) {
                /* With a freezer cartridge a long press freezes; the menu
                   then opens when a short press ends. */
                button_at = pmu();
                if (cart_is_freezer()) freeze_wait = true; else open_menu = true;
            } else if (freeze_wait && !button) {
                freeze_wait = false; open_menu = true;
            } else if (freeze_wait && pmu() - button_at > pmu_hz / 2) {
                freeze_wait = false; cart_press_freeze();
            }
            if (usbin_active) {
                if (usbin_take_events(USBIN_MENU)) open_menu = true;
                if (usbin_take_events(USBIN_FREEZE) && cart_is_freezer()) cart_press_freeze();
            }
            if (open_menu) {
                iec_leave();
                emu_menu_req = 1;
                full_barrier();
                emu_pause_point();        /* core 0 runs the menu */
                if (released) break;
                t0_ticks = pmu(); t0_clk = c64_clock(); iec_locked = false;
            }
            button_was_down = open_menu ? rad_button() : button;   /* the button also closes the menu */

            if (!c64_keys_waiting() && m.pending_keys[0] && c64_ram()[0xc6] == 0) {
                char chunk[11]; unsigned n = 0;
                while (m.pending_keys[n] && n < 10) { chunk[n] = m.pending_keys[n]; n++; }
                chunk[n] = 0;
                memmove(m.pending_keys, m.pending_keys + n, strlen(m.pending_keys + n) + 1);
                c64_type_keys(chunk);
            }

            if (!iec_active && (emu_pause_req || emu_menu_req)) {
                const bool menu = emu_menu_req;      /* asked for by a UCI "freeze" */
                emu_pause_point();
                if (menu) {
                    if (released) break;
                    button_was_down = rad_button(); freeze_wait = false;
                    t0_ticks = pmu(); t0_clk = c64_clock(); iec_locked = false;
                }
            }
            iec_note('F', fe0, pmu());
            pace_to(c64_clock(), 0, false);

            const u64 now = pmu();
            if (now - last_report > pmu_hz) {
                const u64 dt = now - last_report, waited = wait_ticks - report_wait;
                m.fps_x10 = u32(report_frames * 10 * pmu_hz / dt);
                const u64 work = report_busy > waited ? report_busy - waited : 0;
                m.speed_pct = u32(work * 100 / dt);
                m.emu_us = u32(report_frames ? work * 1000 / (pmu_hz / 1000) / report_frames : 0);
                report_wait = wait_ticks; last_report = now; report_frames = 0; report_busy = 0;
            }
        }
        iec_leave();
    }

    bool run()
    {
        m.ready = true;
        boot_mark(BL_READY);
        boot_watchdog(false);            /* waiting for the C64 may take as long as it likes */
        if (!takeover()) {
            boot_watchdog(true);
            boot_mark(BL_LEAVE);               /* RAM boot committed before takeover */
            for (int i = 0; i < 50; i++) { service_network(); CTimer::SimpleMsDelay(10); }
            core3_park();
#ifdef RK_MC
            core1_park();
#endif
            boot_mark(BL_CORES_PARKED);
            EnableChainBoot(m.boot_image, m.boot_size);
            boot_mark(BL_ARMED);
            return true;
        }
        boot_mark(BL_TAKEN);
        m.say("Starting the Pi-hosted C64.\n");
        CTimer::SimpleMsDelay(300);
        /* From here on log messages go nowhere: console output that reaches
           the bottom would scroll the whole frame buffer, picture included. */
        logtail.also = nullptr;
        tvtext.end();
        screen.Write("\x1b[H\x1b[J\x1b[?25l", 12); /* clear console, hide cursor */

        m.running = true;
        m.message = "running";
        s_this = this;
        logger.RegisterPanicHandler(panic_show);
#ifdef RK_MC
        rk_mc_wait_note = ring_wait_note;
#endif
        apply_boot_settings();
        const bool emu_ok = core_start(2);
        boot_mark(BL_RUNNING);
        if (!emu_ok) {
            m.message = "core 2 did not start; emulation stopped";
            status_line("Core 2 did not start: emulation stopped. RAM-boot another kernel over the LAN.");
        }

        /* Core 0: network, HDMI picture (changed rows), status line, menu.
           It naps (wfe) whenever nothing can be drawn: woken by interrupts,
           by core 2 at each frame end (sev) and by a timer event every
           107 us (event stream on this core: 2^11 ticks of 19.2 MHz). */
        {
            u64 k; asm volatile("mrs %0, cntkctl_el1" : "=r"(k));
            k = (k & ~0xfcull) | (10ull << 4) | (1ull << 2);
            asm volatile("msr cntkctl_el1, %0; isb" :: "r"(k));
        }
        u64 last_report = pmu(), report_rows = rows_written, report_bg = bg_ticks;
        u32 seen_frame = emu_frame_seq, report_seq = seen_frame;
        const c64_stats *st = c64_get_stats();
        while (!m.boot_commit && !released) {
            /* Serial-bus transfer: core 0 masks its interrupts and sleeps
               until it ends, apart from refilling the HDMI sound blocks in
               memory. USB and Ethernet then stop their DMA, whose memory
               traffic otherwise makes core 2's $DD00 reads bad (1.83: about
               200 per load against none). Core 2 is never paused. */
            if (*(volatile bool *)&iec_active) {
                const u64 parked = pmu();
                usbin_release_all();         /* no reports until it is over */
                asm volatile("msr daifset, #2" ::: "memory");
                const bool sounding = m.sound && m.sound->IsActive();
                u64 pal_since = 0;
                while (*(volatile bool *)&iec_active && !m.boot_commit && !emu_menu_req)
                {
                    if (sounding) m.sound->serial_poll();
                    iec_palette(pal_since);
                    if (!(iec_draw_us && draw_in_windows(seen_frame)))
                        asm volatile("wfe" ::: "memory");   /* timer event every 107 us */
                }
                if (pal_since) {                /* not sent: the normal way does it now */
                    const u32 wait = u32((pmu() - pal_since) / (pmu_hz / 1000));
                    if (wait > iec_pal_wait_ms) iec_pal_wait_ms = wait;
                }
                if (sounding) m.sound->serial_end();
                asm volatile("msr daifclr, #2" ::: "memory");
                iec_parked += pmu() - parked;
            }
            /* The picture on the native VIC-II: every round here uses the
               peripheral bus, which delays core 3's writes now and then (a
               line's colour then changes a cycle late). So only between two
               pictures; what the C64's program waits for at once. */
            static u64 net_busy;
            if (rk_nv_on && ucinet_sending()) net_busy = pmu() + pmu_hz / 50;
            /* Packets are waiting to be sent: no pauses until 20 ms after the
               last one. Each packet takes some rounds, and nothing is received
               while there are more: with 500 rounds a second the data streams
               shut out the whole network. */
            if (rk_nv_on && !emu_menu_req && pmu() >= net_busy) {
                static u64 next_round;
                const u64 t = pmu();
                const bool wanted = uci_pending() || uci.abort || ucinet_stat.open;
                if (wanted || !nv_gate ? t < next_round : !nv_unseen(t)) {
                    /* Interrupts too only when no write is queued, but after two
                       milliseconds in any case. */
                    if (nv_gate) asm volatile("msr daifset, #2" ::: "memory");
                    asm volatile("wfe" ::: "memory");
                    while (nv_gate && nv_running && nv_waiting() && !uci_pending() && pmu() - t < pmu_hz / 500)
                        for (const u64 w = pmu(); pmu() - w < pmu_hz / 250000; ) { }      /* a look every 4 us: looking all the time held core 3 up too */
                    asm volatile("msr daifclr, #2; isb" ::: "memory");
                    continue;
                }
                next_round = t + pmu_hz / 500;
            }
            service_network();
            play_step();
            ucinet_step();
            uci_run();
            modem_step();
            if (!*(volatile bool *)&iec_active) { save_tick(); api_tick(); rom_copy_tick(); nv_tick(); hdmi_sync.step(); prn_step(2048, CTimer::Get()->GetClockTicks() / 1000); }
            if (panic_req) CLogger::Get()->Write("test", LogPanic, "asked for over the network");
            if (usb_replug && !iec_active) {
                const bool had = has_kbd() || has_mouse();
                usb_watch_kick(usb_replug_port >> 4, usb_replug_port & 15, 5000 + unsigned(pmu() % 60000));
                check_usb();
                CTimer::SimpleusDelay(unsigned(pmu() % 3000));
                find_usb();
                if (had && !has_kbd() && !has_mouse()) usb_replug_missing++;
                usb_replug_done++; usb_replug--;
            }
            if (usb_find_req && !iec_active) { usb_find_req = false; find_usb(); }
            if (!*(volatile bool *)&iec_active) watch_usb();
            if (usbtest_vol >= 0 && !*(volatile bool *)&iec_active) {
                const u64 t0 = pmu();
                if (vol_test_read(unsigned(usbtest_vol))) usbtest.reads++;
                else { usbtest.errors++; usbtest_vol = -1; }
                if (*(volatile bool *)&iec_active) usbtest.overlaps++;
                const u32 us = u32((pmu() - t0) * 1000000 / pmu_hz);
                if (us > usbtest.max_us) usbtest.max_us = us;
            }
            if (emu_menu_req && emu_paused) {
                menu();
                rk_fb_invalidate = 1;
                emu_menu_req = 0;
                asm volatile("dsb sy; sev" ::: "memory");
            }
            const u32 seq = __atomic_load_n(&emu_frame_seq, __ATOMIC_ACQUIRE);
            if (!draw_in_windows(seen_frame) && !emu_menu_req) asm volatile("wfe" ::: "memory");

            const u64 now = pmu();
            if (now - last_report > pmu_hz) {
                read_soc();
                const u32 frames = seq - report_seq;
                const u64 per_ms = pmu_hz / 1000, bg = bg_ticks - report_bg;
                const u64 out_us = frames ? bg * 1000 / per_ms / frames : 0;
                CString ip("no LAN");
                if (net_ok && net.IsRunning()) net.GetConfig()->GetIPAddress()->Format(&ip);
                CString s;
                s.Format("%s %uC %uMHz%s %u.%u fps cpu %u%% emu %u.%02u out %llu.%02llu ms rows %llu rs %llu lag %llu%s IO %llu/%llu PC %04X%s", (const char *)ip,
                    m.temp_c, m.arm_mhz, (m.throttled & 0xf) ? " THR" : "",
                    m.fps_x10 / 10, m.fps_x10 % 10, m.speed_pct,
                    m.emu_us / 1000, m.emu_us % 1000 / 10,
                    (unsigned long long)(out_us / 1000), (unsigned long long)(out_us % 1000 / 10),
                    (unsigned long long)(frames ? (rows_written - report_rows) / frames : 0),
                    (unsigned long long)lag_resyncs, (unsigned long long)(max_lag_us / 1000),
                    iec_active ? (MC_TAG " IEC") : MC_TAG, (unsigned long long)st->io_reads,
                    (unsigned long long)st->io_writes, unsigned(st->pc), st->jammed ? " JAM" : "");
                /* On a TV there is no room below the picture. Switched off: wipe it once. */
                static bool shown_line = true;
                const bool want = ui.settings.status_text && !tv.composite;
                if (emu_ok && !iec_active && (want || shown_line)) { status_line(want ? (const char *)s : ""); shown_line = want; }   /* text drawing takes ms */
                report_rows = rows_written; report_bg = bg_ticks; report_seq = seq;
                last_report = now;
            }
        }
        /* Stop core 2: it leaves its loop at the next frame end and parks in
           the boot stub, where the next kernel can start it again. */
        emu_stop = 1;
        asm volatile("dsb sy; sev" ::: "memory");
        for (unsigned i = 0; emu_ok && i < 2000 && core2_state != 2; i++) CTimer::SimpleusDelay(500);

        if (released) idle_released();
        boot_watchdog(true);             /* restart from the SD card if the hand-over hangs */
        boot_mark(BL_LEAVE);
        interrupt.DisableIRQ(ARM_IRQ_DMA0 + (m.sound ? m.sound->dma() : 0));
        boot_stop_sound_dma();
        /* RAM boot: keep DMA asserted (if still owned); the next kernel
           detects ownership. */
        m.running = false;
        save_flush();
        for (int i = 0; i < 50; i++) { service_network(); CTimer::SimpleMsDelay(10); }
        core3_park();
#ifdef RK_MC
        core1_park();
#endif
        boot_mark(BL_CORES_PARKED);
        EnableChainBoot(m.boot_image, m.boot_size);
        boot_mark(BL_ARMED);
        return true;
    }
};

u8 Kernel::shown[C64_FB_HEIGHT][C64_FB_WIDTH];
Kernel *Kernel::s_this;
FIL Kernel::uci_fil[UCI_FILES];
DIR Kernel::uci_dir;

/* Core 2 (from core1.S): run the emulation, then park. */
void rk_core2_main(void)
{
    core2_state = 1;
    Kernel::s_this->emu_loop();
    asm volatile("dsb sy" ::: "memory");
    __atomic_store_n(&core2_state, 2, __ATOMIC_RELEASE);
}
Kernel::Entry Kernel::entries[Kernel::MAX_ENTRIES];
u8 Kernel::prg_buffer[65536 + 2];
u8 Kernel::sid_buffer[SID_FILE_MAX + 1];
u8 Kernel::rom_file[32769];
u8 Kernel::crt_buffer[RK_FILE_MAX + 1];
u8 Kernel::mod_buffer[MOD_FILE_MAX + 1];
char Kernel::disk_name[DRIVES][48], Kernel::disk_path[DRIVES][256];
unsigned Kernel::disk_serial[DRIVES];

int main()
{
    boot_watchdog(true);                 /* until the C64 is about to start */
    boot_mark(BL_MAIN);
    boot_stop_sound_dma();
    bool reboot = false;
    {
        Kernel kernel;
        reboot = kernel.initialize() && kernel.run();
    }
    boot_mark(BL_MAIN_END);
    if (!reboot) boot_watchdog(false);
    return reboot ? EXIT_REBOOT : EXIT_HALT;
}
