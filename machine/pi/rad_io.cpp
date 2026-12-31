/* SPDX-License-Identifier: GPL-3.0-or-later
 * Physical C64 access through the RAD. GPIO setup, transfer macros and
 * timing values are the stock RADv014 ones (machine/pi/rad/, rad.cfg of the
 * RADv014 release), which work on this Pi 3B/RAD/C64. */
#include <circle/bcm2835.h>
#include <circle/memio.h>
#include "rad_io.h"
#include "rad/gpio_defs.h"
#include "rad/lowlevel_arm64.h"

/* The stock transfer routines read their timings from the REU state. */
static struct {
    u32 WAIT_FOR_SIGNALS, TIMING_OFFSET_CBTD, TIMING_DATA_HOLD, TIMING_TRIGGER_DMA,
        TIMING_ENABLE_ADDRLATCH, TIMING_READ_BA_WRITING,
        TIMING_ENABLE_RWOUT_ADDR_LATCH_WRITING, TIMING_ENABLE_DATA_WRITING,
        TIMING_BA_SIGNAL_AVAIL, TIMING_RW_BEFORE_ADDR,
        TIMING_ENABLE_RWOUT_ADDR_LATCH_WRITING_MINUS_RW_BEFORE_ADDR;
} reu;
static u64 armCycleCounter;
static u32 g2;
#include "rad/lowlevel_dma.h"

static rad_status status;

#define BUS_RESYNC { WAIT_FOR_CPU_HALFCYCLE WAIT_FOR_VIC_HALFCYCLE RESTART_CYCLE_COUNTER }
/* As BUS_RESYNC, also noting when the access's bus cycle began (generic
   timer ticks): serial-bus code times later accesses from it. */
u64 rad_sync_tick;
#define BUS_RESYNC_STAMP { WAIT_FOR_CPU_HALFCYCLE WAIT_FOR_VIC_HALFCYCLE \
    asm volatile("mrs %0, cntvct_el0" : "=r"(rad_sync_tick)); RESTART_CYCLE_COUNTER }

/* RADv014 release rad.cfg values: ARM cycles at 1400 MHz, counted from the
   PHI2 edge found by BUS_RESYNC. Scaled to the real ARM clock so every step
   keeps its time in nanoseconds when the firmware caps the clock. */
static u32 arm_mhz_now;
static inline u32 at_mhz(u32 cycles_at_1400) { return (cycles_at_1400 * arm_mhz_now + 700) / 1400; }

void rad_set_arm_mhz(u32 mhz)
{
    if (mhz < 300 || mhz > 2000) return;
    arm_mhz_now = mhz;
    WAIT_FOR_SIGNALS = at_mhz(80);
    WAIT_CYCLE_MULTIPLEXER = at_mhz(235);
    WAIT_CYCLE_READ = at_mhz(470);
    WAIT_CYCLE_WRITEDATA = at_mhz(470);
    reu.WAIT_FOR_SIGNALS = at_mhz(80);
    reu.TIMING_OFFSET_CBTD = at_mhz(40);
    reu.TIMING_DATA_HOLD = at_mhz(20);
    reu.TIMING_TRIGGER_DMA = 0;
    reu.TIMING_ENABLE_ADDRLATCH = at_mhz(535);
    reu.TIMING_READ_BA_WRITING = at_mhz(311);
    reu.TIMING_ENABLE_RWOUT_ADDR_LATCH_WRITING = at_mhz(467);
    reu.TIMING_ENABLE_DATA_WRITING = at_mhz(675);
    reu.TIMING_BA_SIGNAL_AVAIL = at_mhz(311);
    reu.TIMING_RW_BEFORE_ADDR = at_mhz(40);
    reu.TIMING_ENABLE_RWOUT_ADDR_LATCH_WRITING_MINUS_RW_BEFORE_ADDR = at_mhz(467) - at_mhz(40);
}

u32 rad_get_arm_mhz(void) { return arm_mhz_now; }

void rad_init(bool *owned)
{
    /* GPIO19 (DMA) driven low by our previous kernel? */
    const u32 fsel1 = read32(ARM_GPIO_GPFSEL0 + 4);
    const bool keep = ((fsel1 >> ((DMA_OUT - 10) * 3)) & 7) == 1 && !(read32(ARM_GPIO_GPLEV0) & bDMA_OUT);

    rad_set_arm_mhz(1400);

    /* gpioInit times its pull-resistor changes with the PMU cycle counter,
       so the counter must run first (Circle does not enable it). */
    initCycleCounter();
    gpioInit(keep);
    CLR_GPIO(bMPLEX_SEL);
    status.owned = keep;
    if (owned) *owned = keep;
}

void rad_release(void)
{
    if (!status.owned) return;
    rad_poke(0xd020, 0x0e);
    rad_poke(0xd011, 0x1b);
    BUS_RESYNC
    SET_GPIO(bDMA_OUT);
    status.owned = false;
}

static inline u64 pmu(void)
{
    u64 c;
    asm volatile("mrs %0, PMCCNTR_EL0" : "=r"(c));
    return c;
}

/* Count PHI2 falling edges for ~2 ms of ARM time. Bounded. */
bool rad_measure_clock(u32 *khz)
{
    const u64 window = 2000ull * arm_mhz_now; /* 2 ms in ARM cycles at the measured clock */
    u64 start = pmu(), now = start;
    u32 edges = 0, prev = read32(ARM_GPIO_GPLEV0) & bPHI;
    while ((now = pmu()) - start < window) {
        u32 cur = read32(ARM_GPIO_GPLEV0) & bPHI;
        if (prev && !cur) edges++;
        prev = cur;
    }
    status.phi2_khz = edges / 2;
    status.clock_ok = status.phi2_khz > 900 && status.phi2_khz < 1100;
    if (khz) *khz = status.phi2_khz;
    return status.clock_ok;
}

bool rad_takeover(bool reset_c64)
{
    SET_GPIO(bGAME_OUT);
    OUT_GPIO(DMA_OUT);
    SET_GPIO(bDMA_OUT);
    CLR_GPIO(bMPLEX_SEL);

    WAIT_FOR_CPU_HALFCYCLE
    BEGIN_CYCLE_COUNTER
    WAIT_FOR_VIC_HALFCYCLE

    /* Wait for a badline: the VIC-II pulls BA low and the 6510 stops at
       its next read. Same sampling as RAD Doom's waitAndHijackMenu. */
    u32 cycles = 0;
    do {
        WAIT_FOR_CPU_HALFCYCLE
        WAIT_FOR_VIC_HALFCYCLE
        RESTART_CYCLE_COUNTER
        WAIT_UP_TO_CYCLE(reu.TIMING_BA_SIGNAL_AVAIL);
        g2 = read32(ARM_GPIO_GPLEV0);
        cycles++;
    } while ((g2 & bBA) && cycles < 250000);
    status.takeover_cycles = cycles;
    if (g2 & bBA) return false; /* no badline: native screen is blanked */

    /* BA goes low three cycles before the VIC takes the bus; the 6510 can
       still finish up to three writes in that time. Assert DMA only after
       those, while BA is still low (it stays low for ~40 cycles). */
    for (int i = 0; i < 4; i++) {
        WAIT_FOR_CPU_HALFCYCLE
        WAIT_FOR_VIC_HALFCYCLE
    }
    RESTART_CYCLE_COUNTER
    WAIT_UP_TO_CYCLE(reu.TIMING_TRIGGER_DMA);
    CLR_GPIO(bDMA_OUT);
    WAIT_FOR_CPU_HALFCYCLE
    WAIT_FOR_VIC_HALFCYCLE
    RESTART_CYCLE_COUNTER
    status.owned = true;
    status.badline_takeover = true;

    if (reset_c64) rad_reset_pulse();

    /* The native VIC-II is no longer used: no IRQs, no sprites, display
       off (so no more badlines or sprite DMA stealing the bus). */
    rad_poke(0xd01a, 0x00);
    rad_poke(0xd019, 0xff);
    rad_poke(0xd015, 0x00);
    rad_poke(0xd020, 0x00);
    rad_poke(0xd011, 0x0b);
    return true;
}

void rad_reset_pulse(unsigned cycles)
{
    /* Same sequence as the stock takeover reset; DMA stays asserted. */
    OUT_GPIO(RESET_OUT);
    CLR_GPIO(bRESET_OUT);
    for (unsigned i = 0; i < cycles; i++) { WAIT_FOR_CPU_HALFCYCLE WAIT_FOR_VIC_HALFCYCLE }
    SET_GPIO(bRESET_OUT);
    INP_GPIO(RESET_OUT);
    for (int i = 0; i < 2000; i++) { WAIT_FOR_CPU_HALFCYCLE WAIT_FOR_VIC_HALFCYCLE }
}

int rk_read_at_phi2_end = 0, rk_read_late;
unsigned rk_real_ba_waits;

unsigned rad_read_late;     /* the last rad_peek: 1 = sampled after phi2, 2 = address late; the value may be wrong */
static u32 late_limit = 690;                    /* phi2 rises after 507 ns (PAL) or 489 ns (NTSC) */
void rad_set_fast_clock(bool ntsc) { late_limit = ntsc ? 664 : 690; }
RK_BUS_CODE u8 rad_peek(u16 addr)
{
    u8 x;
    BUS_RESYNC_STAMP
    emuReadByteREU_p1(g2, addr);
    /* The address must be there before phi2 rises. */
    u64 t;
    READ_CYCLE_COUNTER(t)
    const bool late = t - armCycleCounter > at_mhz(late_limit);
    emuReadByteREU_p2(g2);
    emuReadByteREU_p3(g2, x, false);
    rad_read_late = (late ? 2 : 0) | (rk_read_late ? 1 : 0);
    status.reads++;
    return x;
}

/* A write only counts if R/W is low for long enough before PHI2 falls. When
   other cores load the peripheral bus, our GPIO accesses can stall past that
   point and the chip misses the write (serial bus: the drive then waits for
   ever). window: how long the write lasted; a short one is repeated in the
   next bus cycle, for registers where writing twice does no harm. */
unsigned rad_write_min_ns = 280;       /* /cia?wmin=N; 0 = never repeat */
u32 rad_write_window;                  /* ARM cycles, last write */
u32 rad_write_hist[8], rad_write_repeats;
u32 rad_sid_hist[8], rad_sid_repeats;  /* the same for the SID */
static void RK_BUS_CODE __attribute__((noinline)) poke_port(u16 addr, u8 value, u32 *hist, u32 *repeats)
{
    for (unsigned tries = 0; ; tries++) {
        if (!tries) BUS_RESYNC_STAMP
        else { asm volatile("mrs %0, cntvct_el0" : "=r"(rad_sync_tick)); RESTART_CYCLE_COUNTER }   /* PHI2 has just fallen */
        emuWriteByteREU_p1(g2, addr, value);
        /* This read completes after R/W went low. */
        g2 = read32(ARM_GPIO_GPLEV0);
        u64 t1, t2;
        READ_CYCLE_COUNTER(t1)
        const bool missed = VIC_HALF_CYCLE;
        while (CPU_HALF_CYCLE) g2 = read32(ARM_GPIO_GPLEV0);
        RESTART_CYCLE_COUNTER
        t2 = armCycleCounter;
        WAIT_UP_TO_CYCLE(reu.TIMING_DATA_HOLD);
        DISABLE_ADDRESS_LATCH_AND_BUSTRANSCEIVER(false)
        const u32 w = missed ? 0 : u32(t2 - t1);
        rad_write_window = w;
        status.writes++;
        const u32 ns = w * 1000 / arm_mhz_now;
        hist[ns / 64 > 7 ? 7 : ns / 64]++;
        if (ns >= rad_write_min_ns || tries >= 3) break;
        ++*repeats;
    }
}
RK_BUS_CODE void rad_poke(u16 addr, u8 value)
{
    if ((addr & 0xff0d) == 0xdd00) { poke_port(addr, value, rad_write_hist, &rad_write_repeats); return; }    /* $DD00, $DD02 */
    if ((addr & 0xfc00) == 0xd400) { poke_port(addr, value, rad_sid_hist, &rad_sid_repeats); return; }        /* SID */
    BUS_RESYNC_STAMP
    emuWriteByteREU_p1(g2, addr, value);
    emuWriteByteREU_p2(g2, false);
    status.writes++;
}

/* n bytes to consecutive addresses, one every bus cycle (more while the
   VIC-II has the bus). step 0: all to one address. hist: how long each write
   lasted, in 64 ns steps. */
unsigned rad_poke_run(u16 addr, const u8 *data, unsigned n, unsigned step, u32 *hist, u16 *ns_of, unsigned min_ns)
{
    unsigned repeats = 0, tries = 0;
    BUS_RESYNC_STAMP
    for (unsigned i = 0; i < n;) {
        emuWriteByteREU_p1(g2, addr, data[i]);
        g2 = read32(ARM_GPIO_GPLEV0);
        u64 t1;
        READ_CYCLE_COUNTER(t1)
        const bool missed = VIC_HALF_CYCLE;
        while (CPU_HALF_CYCLE) g2 = read32(ARM_GPIO_GPLEV0);
        RESTART_CYCLE_COUNTER
        const u32 ns = missed ? 0 : u32(armCycleCounter - t1) * 1000 / arm_mhz_now;
        WAIT_UP_TO_CYCLE(reu.TIMING_DATA_HOLD);
        DISABLE_ADDRESS_LATCH_AND_BUSTRANSCEIVER(false)
        hist[ns / 64 > 7 ? 7 : ns / 64]++;
        ns_of[i] = u16(ns);
        if (ns < min_ns && tries < 3) { tries++; repeats++; continue; }   /* too short: once more */
        tries = 0; i++; addr = u16(addr + step);
    }
    status.writes += n;
    return repeats;
}

/* For the native VIC-II (core 3): when the last access ended less than 85 ns
   ago (its cycle has just begun), use this very bus cycle. */
extern "C" u32 c64_hz;               /* its bus clock, from c64.h */
u32 rad_nv_limit = 700;               /* at 1400 MHz; PHI2 rises at 710 (PAL) */
u32 rad_nv_where[2];
u32 rad_nv_late, rad_nv_short;         /* given up before writing: address too late; written, but too short */
/* aim: generic timer tick after which the bus cycle shall begin. Call it about
   a microsecond earlier: there is a lot to do before. */
u64 rad_nv_tick;
static inline u64 gtick(void) { u64 t; asm volatile("isb; mrs %0, cntvct_el0" : "=r"(t)); return t; }
u32 rad_nv_early;                       /* beginnings put right by more than 1/16 cycle */
u32 rad_nv_ba;                         /* written while BA was low */
/* watch: the program wrote this while BA was low. A 6510 may still write in
   the first three cycles of that, before the VIC-II takes the bus: so may we,
   if BA was seen high three cycles before at most. Called four cycles early,
   to look at BA in the cycles before. */
unsigned rad_nv_write(u16 addr, u8 value, u64 aim, bool watch)
{
    u64 high_at = 0;                       /* the last cycle in which BA was high */
    static u64 last __attribute__((aligned(64)));   /* this core's counter: only core 3 writes here */
    /* All on the stack, hiding the file's own of the same name: those are
       shared with core 2, and fetching them in mid-cycle took too long. */
    u32 g2;
    u64 armCycleCounter = 0;
    /* No later limit for registers and colour RAM either: they take an address
       that comes after PHI2 has risen, but some bytes of the RAM were then
       damaged (tried on a 250469 board with 850). */
    const u32 t_latch = reu.TIMING_ENABLE_RWOUT_ADDR_LATCH_WRITING, t_hold = reu.TIMING_DATA_HOLD, t_ba = reu.TIMING_BA_SIGNAL_AVAIL,
              t_limit = at_mhz(rad_nv_limit), mhz = arm_mhz_now;
    /* Where a bus cycle begins is seen by reading the pins; when another core
       holds a reading up, it seems to begin later, never earlier. So of the
       cycles seen, the earliest counts, one cycle's length added for each
       (in 1/16 ARM cycles). */
    const u64 length = u64(mhz) * 16000000 / c64_hz;
    u64 begin = 0, seen = 0;               /* seen: the last beginning by that count */
#define CYCLE_BEGINS { \
        begin = armCycleCounter * 16; \
        if (seen) { \
            while (seen + length / 2 < begin) seen += length; \
            if (seen < begin) { if (begin - seen > length / 16) rad_nv_early++; begin = seen; armCycleCounter = begin / 16; } \
        } \
        seen = begin; }
    u64 c;
    READ_CYCLE_COUNTER(c)
    /* Time enough for a write in the very next cycle: the address goes out at 467. */
    bool wait = c - last > at_mhz(220) || aim > gtick();
    unsigned repeats = 0;
    for (;; repeats++) {
        /* As emuWriteByteREU_p1, but the write itself (R/W low, data on) only
           follows if the address was there well before PHI2 rose. Other cores'
           GPIO and memory traffic can delay ours; then $D020 hit $D021. */
        /* The address goes into its latches ahead of the cycle, when there is
           time for it; their outputs are still off. */
        u32 A = addr, DD;
        asm volatile("rbit %w0, %w1" : "=r"(A) : "r"(A));
        DD = (A & 0x00ff0000) << (D0 - 16);
        SET_GPIO(bLATCH_A0 | bLATCH_A8 | DD);
        CLR_GPIO(bDMA_OUT | (D_FLAG & (~DD)));
        DD = (A & 0xff000000) >> (24 - D0);
        CLR_GPIO(bLATCH_A8);
        SET_GPIO(DD | bRW_OUT);
        CLR_GPIO((D_FLAG & (~DD)));
        CLR_GPIO(bLATCH_A0 | bDIR_Dx);
        /* R/W drives high from here on, as nobody else does. It reads a register
           back, which can take long: not in the cycle itself. */
        OUT_GPIO(RW_OUT);
        if (wait) {
            g2 = read32(ARM_GPIO_GPLEV0);      /* all of it has arrived */
            while (gtick() + 22 < aim) {
                WAIT_FOR_CPU_HALFCYCLE
                WAIT_FOR_VIC_HALFCYCLE
                RESTART_CYCLE_COUNTER
                CYCLE_BEGINS
                if (!watch) continue;
                const u64 t = gtick();
                WAIT_UP_TO_CYCLE(t_latch);
                g2 = read32(ARM_GPIO_GPLEV0);
                if (g2 & bBA) high_at = t;
            }
            while (gtick() < aim) { }
            BUS_RESYNC
            CYCLE_BEGINS
            rad_nv_tick = gtick();
            wait = false;
        } else { armCycleCounter = last; seen = last * 16; rad_nv_tick = gtick(); }
        WAIT_UP_TO_CYCLE(t_latch);
        if (g2 & bBA) high_at = rad_nv_tick - 20;    /* g2 is from the start of this cycle, before BA changes: that is the cycle before */
        else if (high_at && gtick() - high_at < 3 * 20 + 14) rad_nv_ba++;   /* 19 ticks a cycle, this is 0.4 after its start */
        else {
            do {
                WAIT_FOR_CPU_HALFCYCLE
                WAIT_FOR_VIC_HALFCYCLE
                RESTART_CYCLE_COUNTER
                CYCLE_BEGINS
                WAIT_UP_TO_CYCLE(t_ba);        /* early enough for the address to go out in this cycle */
                g2 = read32(ARM_GPIO_GPLEV0);
            } while (!(g2 & bBA));
            WAIT_UP_TO_CYCLE(t_latch);
        }
        u64 t0;
        READ_CYCLE_COUNTER(t0)
        CLR_GPIO(bLATCH_A_OE);
        g2 = read32(ARM_GPIO_GPLEV0);          /* completes after the address went out */
        u64 t1;
        READ_CYCLE_COUNTER(t1)
        bool good = VIC_HALF_CYCLE && t1 - armCycleCounter < t_limit;
        if (good) {
            DD = value << D0;
            SET_GPIO(DD);
            CLR_GPIO((D_FLAG & (~DD)));
            WAIT_FOR_CPU_HALFCYCLE
            CLR_GPIO(bLATCH_A_OE | bOE_Dx | bRW_OUT);
            g2 = read32(ARM_GPIO_GPLEV0);
            READ_CYCLE_COUNTER(t1)
            const bool missed = VIC_HALF_CYCLE;
            while (CPU_HALF_CYCLE) g2 = read32(ARM_GPIO_GPLEV0);
            RESTART_CYCLE_COUNTER
            CYCLE_BEGINS
            good = !missed && u32(armCycleCounter - t1) * 1000 / mhz >= 280;
            if (!good) rad_nv_short++;
        } else {
            rad_nv_late++;
            rad_nv_where[t0 - armCycleCounter > t_latch + 60 ? 0 : 1]++;     /* before the address went out, or then */
            WAIT_FOR_CPU_HALFCYCLE
            WAIT_FOR_VIC_HALFCYCLE
            RESTART_CYCLE_COUNTER
            CYCLE_BEGINS
        }
        WAIT_UP_TO_CYCLE(t_hold);
        DISABLE_ADDRESS_LATCH_AND_BUSTRANSCEIVER(false)
        last = armCycleCounter;
        if (good || repeats >= 6) return repeats;
    }
}

#undef CYCLE_BEGINS
void rad_lines(bool *irq, bool *nmi)
{
    u32 g = read32(ARM_GPIO_GPLEV0);
    *irq = !(g & bIRQ_OUT);
    *nmi = !(g & bNMI);
}

const rad_status &rad_get_status(void) { return status; }

bool rad_button(void) { return !(read32(ARM_GPIO_GPLEV0) & bBUTTON); }

/* The C64's RESET line is held low (a reset button, not our own pulse). */
bool rad_reset_line(void) { return !(read32(ARM_GPIO_GPLEV0) & bRESET_OUT); }
