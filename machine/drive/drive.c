/* SPDX-License-Identifier: GPL-2.0-or-later
 * RAD Kawari machine: emulated 1541. See drive.h.
 *
 * Wiring follows the 1541 schematic and VICE (src/drive/iec/via1d1541.c,
 * via2d.c, memiec.c, src/iecbus/iecbus.c):
 *   VIA1 $1800  PB0 DATA in, PB1 DATA out, PB2 CLK in, PB3 CLK out,
 *               PB4 ATN acknowledge, PB5-6 device number (0 = 8), PB7 ATN in;
 *               CA1 = ATN in (rising edge when the C64 pulls ATN low).
 *               DATA is also pulled low while ATN in XOR ATNA (auto-ack).
 *   VIA2 $1C00  PA = GCR byte; PB0-1 stepper, PB2 motor, PB3 LED,
 *               PB4 write protect in (1 = writable), PB5-6 bit rate,
 *               PB7 SYNC in (0 = sync); CA1 = byte ready, CA2 = byte ready
 *               to the CPU's SO pin (sets V), CB2 = 0 write / 1 read.
 *   Memory: $0000-$07FF RAM (mirrors at $2000, $4000, $6000), VIA1
 *   $1800-$1BFF, VIA2 $1C00-$1FFF and $7C00-$7FFF, ROM $8000-$FFFF (16 KB,
 *   mirrored). */
#ifndef DRIVE_UNIT
#define DRIVE_UNIT 0            /* 1: the second drive, see drive-b.c */
#endif
#include "../c64.h"
#include <string.h>
#ifdef DRIVE_DEBUG
#include <stdio.h>
#include <stdlib.h>
#endif

/* The drive's 6502: the C64 CPU core compiled again under other names. */
#define rk_cpu_read drv_cpu_read
#define rk_cpu_write drv_cpu_write
#define rk_cpu_step drv_cpu_step
#define rk_cpu_init drv_cpu_init
#define rk_cpu_status drv_cpu_status
#define rk_cpu_set_status drv_cpu_set_status
#define rk_cpu_request_reset drv_cpu_request_reset
#define rk_machine_init drv_machine_init
#define rk_machine_load_rom drv_machine_load_rom
#include "../../src/cpu.c"

#include "drive.h"
#include "../audio_q.h"

bool drive_enabled;

static rk_cpu dcpu;
static rk_machine dmachine;          /* unused by the core here */
static uint8_t dram[2048];
static uint8_t drom[16384];
static uint64_t dclk;                 /* drive cycles: 1 MHz, as a 1581 2 MHz */
static bool model81;                  /* the drive is a 1581 (d1581.c), else a 1541 */
static uint32_t drive_hz = 1000000;

/* ---------------- 6522 VIA ---------------- */

typedef struct {
    uint8_t orb, ora, ddrb, ddra, acr, pcr, ifr, ier, sr;
    uint8_t pa_in;                    /* port A input (latched GCR byte for VIA2) */
    uint16_t t1c, t1l, t2c;
    uint8_t t2l;
    bool t1_load, t1_armed, t2_load, t2_armed;
    bool ca1;                         /* CA1 input level */
} via_t;
static via_t via1, via2;

static void via_reset(via_t *v)
{
    memset(v, 0, sizeof *v);
    v->t1c = v->t1l = v->t2c = 0xffff;
}

static inline bool via_irq(const via_t *v) { return (v->ifr & v->ier & 0x7f) != 0; }

/* One clock: timers. */
static inline void via_tick(via_t *v)
{
    if (v->t1_load) { v->t1c = v->t1l; v->t1_load = false; }
    else if (v->t1c == 0) {
        v->t1c = 0xffff;
        if (v->t1_armed) { v->ifr |= 0x40; if (!(v->acr & 0x40)) v->t1_armed = false; }
        if (v->acr & 0x40) v->t1_load = true;          /* free run: reload next clock */
    } else v->t1c--;
    if (v->t2_load) { v->t2c = (uint16_t)(v->t2c & 0xff00) | v->t2l; v->t2_load = false; }
    else if (!(v->acr & 0x20)) {                       /* not counting PB6 pulses */
        if (v->t2c == 0) { if (v->t2_armed) { v->ifr |= 0x20; v->t2_armed = false; } }
        v->t2c--;
    }
}

/* CA1 input; active edge per PCR bit 0 (1 = rising). */
static inline void via_set_ca1(via_t *v, bool level)
{
    if (level != v->ca1 && level == ((v->pcr & 1) != 0)) v->ifr |= 0x02;
    v->ca1 = level;
}

static uint8_t via_read(via_t *v, unsigned reg, uint8_t pb_in)
{
    switch (reg & 15) {
    case 0: v->ifr &= (uint8_t)~0x18; return (uint8_t)((v->orb & v->ddrb) | (pb_in & ~v->ddrb));
    case 1: v->ifr &= (uint8_t)~0x03; /* fall through */
    case 15: return (uint8_t)((v->ora & v->ddra) | (v->pa_in & ~v->ddra));
    case 2: return v->ddrb;
    case 3: return v->ddra;
    case 4: v->ifr &= (uint8_t)~0x40; return (uint8_t)v->t1c;
    case 5: return (uint8_t)(v->t1c >> 8);
    case 6: return (uint8_t)v->t1l;
    case 7: return (uint8_t)(v->t1l >> 8);
    case 8: v->ifr &= (uint8_t)~0x20; return (uint8_t)v->t2c;
    case 9: return (uint8_t)(v->t2c >> 8);
    case 10: v->ifr &= (uint8_t)~0x04; return v->sr;
    case 11: return v->acr;
    case 12: return v->pcr;
    case 13: return (uint8_t)(v->ifr | (via_irq(v) ? 0x80 : 0));
    default: return (uint8_t)(v->ier | 0x80);
    }
}

static void via_write(via_t *v, unsigned reg, uint8_t x)
{
    switch (reg & 15) {
    case 0: v->orb = x; v->ifr &= (uint8_t)~0x18; break;
    case 1: v->ifr &= (uint8_t)~0x03; /* fall through */
    case 15: v->ora = x; break;
    case 2: v->ddrb = x; break;
    case 3: v->ddra = x; break;
    case 4: case 6: v->t1l = (uint16_t)((v->t1l & 0xff00) | x); break;
    case 5: v->t1l = (uint16_t)((v->t1l & 0xff) | x << 8); v->ifr &= (uint8_t)~0x40; v->t1_load = true; v->t1_armed = true; break;
    case 7: v->t1l = (uint16_t)((v->t1l & 0xff) | x << 8); v->ifr &= (uint8_t)~0x40; break;
    case 8: v->t2l = x; break;
    case 9: v->t2c = (uint16_t)(x << 8 | v->t2l); v->ifr &= (uint8_t)~0x20; v->t2_load = true; v->t2_armed = true; break;
    case 10: v->sr = x; v->ifr &= (uint8_t)~0x04; break;
    case 11: v->acr = x; break;
    case 12: v->pcr = x; break;
    case 13: v->ifr &= (uint8_t)~(x & 0x7f); break;
    default: if (x & 0x80) v->ier |= x & 0x7f; else v->ier &= (uint8_t)~(x & 0x7f); break;
    }
}

/* ---------------- serial bus ---------------- */
/* The other drive on the bus (drive-b.c is this file once more): the lines it
   pulls at a moment (bit 1 CLK, bit 2 DATA; 0 when it is off), and its time,
   or DRIVE_IDLE when nobody needs to wait for it. Times in 2 MHz cycles. */
#define DRIVE_IDLE UINT64_MAX
#if DRIVE_UNIT == 0
#define drive_other_pulls drive_b_pulls
#define drive_other_time drive_b_now
#define drive_other_reached drive_b_reached
#else
#define drive_other_pulls drive_a_pulls
#define drive_other_time drive_a_now
#define drive_other_reached drive_a_reached
#endif
uint8_t drive_other_pulls(uint64_t t);
uint64_t drive_other_time(void);
bool drive_other_reached(uint64_t t, bool is81);
#ifdef DRIVE_DEBUG
static struct { uint64_t t, c; char k; uint8_t v, l; } blog[1u << 16]; static uint64_t blog_c64;
static unsigned blog_n; static bool blog_stop;
static uint8_t bus_low(void);
#define BLOG(kind, val) do { if (blog_stop) break; blog[blog_n & 0xffff].t = dclk; blog[blog_n & 0xffff].c = blog_c64; blog[blog_n & 0xffff].k = (kind); blog[blog_n & 0xffff].v = (val); blog[blog_n & 0xffff].l = bus_low(); blog_n++; } while (0)
void drive_debug_buslog(uint64_t from, uint64_t to)
{
    for (unsigned i = blog_n > 0xffff ? blog_n - 0xffff : 0; i < blog_n; i++) {
        const unsigned k = i & 0xffff;
        if (blog[k].t >= from && blog[k].t <= to)
            printf("  bus %9llu c64 %9llu %c %02X  lines low:%s%s%s\n", (unsigned long long)blog[k].t, (unsigned long long)blog[k].c, blog[k].k, blog[k].v,
                   (blog[k].l & 1) ? " ATN" : "", (blog[k].l & 2) ? " CLK" : "", (blog[k].l & 4) ? " DATA" : "");
    }
}
#else
#define BLOG(kind, val) do { } while (0)
#endif

static uint8_t c64_out;               /* bit0 ATN, bit1 CLK, bit2 DATA pulled by the C64 */

static uint8_t pb81;
static inline uint8_t via1_pb_pins(void) { return model81 ? pb81 : (uint8_t)(via1.orb | ~via1.ddrb); }

/* Line levels for drive port B pins pb: bit0 ATN low, bit1 CLK low, bit2 DATA low. */
static uint8_t bus_low_pb(uint8_t pb)
{
    const bool atn = c64_out & 1;
    const bool clk = (c64_out & 2) || (pb & 0x08);
    const bool ack = model81 ? atn && (pb & 0x10) : atn != ((pb & 0x10) != 0);
    const bool data = (c64_out & 4) || (pb & 0x02) || ack;
    return (uint8_t)(atn | clk << 1 | data << 2);
}
static uint8_t bus_low_own(void) { return bus_low_pb(via1_pb_pins()); }
static uint8_t other_low(void);
static uint8_t bus_low(void) { return (uint8_t)(bus_low_own() | other_low()); }
/* Only what this drive pulls itself: the other one sees the C64's lines at its own time. */
static uint8_t pulls_pb(uint8_t pb)
{
    const bool atn = c64_out & 1, ack = model81 ? atn && (pb & 0x10) : atn != ((pb & 0x10) != 0);
    return (uint8_t)((pb & 0x08 ? 2 : 0) | ((pb & 0x02) || ack ? 4 : 0));
}
static uint8_t pulls_now(void) { return pulls_pb(via1_pb_pins()); }

/* The other drive reads the lines as they were at its own cycle: copiers such
   as the 1581 Toolkit send from drive to drive, with nothing but the two
   clocks to keep them in step. So changes are kept with their time. */
#define PLH 64u
static struct { volatile uint64_t t; volatile uint8_t old; } plh[PLH];
static volatile uint32_t plh_n;
static volatile uint8_t pl_last;
static inline uint64_t time2(void) { return model81 ? dclk : dclk * 2; }
static inline void pulls_changed(void)
{
    const uint8_t v = pulls_now();
    if (v == pl_last) return;
    plh[plh_n % PLH].t = time2(); plh[plh_n % PLH].old = pl_last;
    __atomic_store_n(&plh_n, plh_n + 1, __ATOMIC_RELEASE);
    __atomic_store_n(&pl_last, v, __ATOMIC_RELEASE);
}
uint8_t drive_pulls(uint64_t t)
{
    if (!drive_enabled) return 0;
    for (;;) {
        const uint32_t n = __atomic_load_n(&plh_n, __ATOMIC_ACQUIRE);
        uint8_t v = __atomic_load_n(&pl_last, __ATOMIC_ACQUIRE);
        for (uint32_t i = 1; i < PLH && i <= n; i++) {
            if (plh[(n - i) % PLH].t < t) break;
            v = plh[(n - i) % PLH].old;
        }
        if (__atomic_load_n(&plh_n, __ATOMIC_ACQUIRE) == n) return v;    /* PC threads: it did not change meanwhile */
    }
}

/* The drive runs whole instructions, so when the C64 reads the bus the
   drive may already be a few cycles past that moment. Its recent port B
   changes are kept with their cycle, so a C64 read sees the lines as they
   were at its own cycle (fast loaders such as V-Max sample within a cycle
   or two of the drive's writes). */
#define PBH 16u
static struct { uint64_t t; uint8_t old; } pbh[PBH];
static unsigned pbh_n;
int pb_vis_off = -16;           /* 1/16 cycles after the write cycle starts */
static inline void pb_changed(uint8_t old)
{
    pbh[pbh_n % PBH].t = dclk;
    pbh[pbh_n % PBH].old = old;
    pbh_n++;
    pulls_changed();
}
/* Port B pins as seen at drive time t16 (in 1/16 cycles): a write in drive
   cycle k counts from k + 1/2. */
static uint8_t via1_pb_pins_at(uint64_t t16)
{
    uint8_t pb = via1_pb_pins();
    for (unsigned i = 0; i < PBH && i < pbh_n; i++) {
        const unsigned k = (pbh_n - 1 - i) % PBH;
        if ((int64_t)pbh[k].t * 16 + pb_vis_off <= (int64_t)t16) break;
        pb = pbh[k].old;
    }
    return pb;
}

static uint8_t dev_no = DRIVE_UNIT;   /* device number - 8, 0-3 */
static inline uint8_t via1_pb_in(void)
{
    const uint8_t l = bus_low();
    return (uint8_t)(((l >> 2) & 1) | ((l << 1) & 0x04) | ((l & 1) << 7) | (dev_no << 5));   /* PB5-6: device number */
}

static void d81_atn_low(void);
void drive_set_c64_port(uint8_t pa_pins)
{
    const uint8_t was = c64_out;
    c64_out = (uint8_t)((pa_pins >> 3) & 7);
    BLOG('W', pa_pins);
    pulls_changed();
    if (model81) { if (c64_out & ~was & 1) d81_atn_low(); return; }
    via_set_ca1(&via1, c64_out & 1);
}

/* What the C64 reads: bits 6 and 7 are CLK and DATA. Bits 4 and 5: the same,
   but low only when this drive pulls the line itself. */
static uint8_t bus_in_pb(uint8_t pb)
{
    const uint8_t l = bus_low_pb(pb), own = pulls_pb(pb);
    return (uint8_t)(((l & 2) ? 0 : 0x40) | ((l & 4) ? 0 : 0x80) | ((own & 2) ? 0 : 0x10) | ((own & 4) ? 0 : 0x20));
}
uint8_t drive_bus_in(void) { return bus_in_pb(via1_pb_pins()); }
static uint8_t drive_bus_in_at(uint64_t t16)
{
    return bus_in_pb(via1_pb_pins_at(t16));
}

/* ---------------- disk ---------------- */

#define HALFTRACKS 86                 /* index 2 = track 1 ... 85 = track 42.5 (G64: 84 entries) */
#define TRACK_MAX 8192           /* long-track G64s reach ~8070 */
static uint8_t gcr[HALFTRACKS][TRACK_MAX];
static uint16_t gcr_len[HALFTRACKS];
static bool disk_in, disk_dirty;
static volatile bool disk_protect;    /* the notch is covered */
static unsigned disk_bytes;           /* size of the .d64 it came from; 0 = .g64 */
static uint8_t disk_speed[HALFTRACKS];   /* .g64 speed zones */

static unsigned halftrack = 36;       /* track 18 */
static uint32_t bitpos;               /* position on the current track, in bits */
static uint16_t shreg;                /* read shift register */
static unsigned bitcnt;
static bool sync_on;
static uint8_t wbyte;

static inline bool motor_on(void) { return (via2.orb | ~via2.ddrb) & 0x04; }
static inline bool write_mode(void) { return (via2.pcr & 0xe0) == 0xc0; }   /* CB2 output low */
static inline bool soe(void) { return (via2.pcr & 0x0e) == 0x0e; }          /* CA2 output high */

static inline uint8_t via2_pb_in(void)
{
    uint8_t pb = disk_protect ? 0 : 0x10;              /* the light barrier at the notch */
    if (!(sync_on && !write_mode())) pb |= 0x80;       /* SYNC is active low */
    return pb;
}

/* Bytes that passed the head on each track, read [0] and written [1]: for
   the web page's track map. Only the drive's core writes them. */
uint32_t drive_track_bytes[2][DRIVE_TRACKS];

static void byte_ready(void)
{
    drive_track_bytes[write_mode()][halftrack >> 1]++;
    via2.ifr |= 0x02;                                  /* CA1 */
    if (soe()) dcpu.p |= P_OVERFLOW;                   /* SO pin */
}

/* The read circuit, after VICE's rotation_1541_gcr() (src/drive/rotation.c),
   but from event to event instead of tick by tick. Times are ticks of the
   drive's 16 MHz clock.

   The disk turns five times a second, whatever the program sets as density:
   that gives the time of a stored bit (cell_len). A 1 is a flux change; it
   restarts the counters UE7 and UF4. UE7 counts 13 to 16 ticks (density), UF4
   counts UE7's overflows: a bit goes into the shift register at its 2nd, 6th,
   10th... and is a 1 for the 2nd, 18th... only. Without a flux change for some
   18 us the amplifier sees noise. Copy protections use all of this: wrong
   densities, half tracks, places without any signal. */
static int32_t cell_len, cell_in;    /* length of a stored bit, time to the next one; 1/4096 ticks */
static int shift_in = 32, shift_p = 16;         /* time to the next shift; UE7's period it was calculated with */
static unsigned shift_n;              /* shifts since the last flux change */
static int noise_in;                  /* time to the next false flux change */
static uint32_t noise_seed = 0x1234abcd;

static void cell_set(void)
{
    const unsigned len = gcr_len[halftrack] ? gcr_len[halftrack] : 6250;
    cell_len = (int32_t)((400000u << 12) / len);
    if (cell_in > cell_len) cell_in = cell_len;
}
static inline unsigned noise(unsigned range)
{
    noise_seed ^= noise_seed << 13; noise_seed ^= noise_seed >> 17; noise_seed ^= noise_seed << 5;
    return (noise_seed >> 16) % range;
}
static inline void flux(void) { shift_in = 2 * shift_p; shift_n = 0; }

/* A bit goes into (or, writing, comes out of) the shift register. */
static inline void shift(void)
{
    shift_in += 4 * shift_p;
    shreg = (uint16_t)(shreg << 1 | !(shift_n++ & 3));
    if (write_mode()) {
        if (gcr_len[halftrack] && !disk_protect) {
            uint8_t *t = gcr[halftrack];
            const uint8_t m = (uint8_t)(0x80 >> (bitpos & 7));
            if (wbyte & 0x80) t[bitpos >> 3] |= m; else t[bitpos >> 3] &= (uint8_t)~m;
            disk_dirty = true;
        }
        if (++bitpos >= (gcr_len[halftrack] ? gcr_len[halftrack] : 6250) * 8u) bitpos = 0;
        cell_in = cell_len - (2 << 12);
        wbyte = (uint8_t)(wbyte << 1);
        sync_on = false;
        if (++bitcnt == 8) {
            bitcnt = 0;
            wbyte = (uint8_t)(via2.ora | ~via2.ddra);  /* next byte from the CPU */
            byte_ready();
        }
    } else {
        sync_on = (shreg & 0x3ff) == 0x3ff;
        if (sync_on) bitcnt = 0;
        else if (++bitcnt == 8) {
            bitcnt = 0;
            via2.pa_in = (uint8_t)shreg;
            byte_ready();
        }
    }
}

/* The next stored bit reaches the head. */
static inline void next_cell(void)
{
    const unsigned len = gcr_len[halftrack];
    cell_in += cell_len;
    if (write_mode()) return;                          /* shift() moves on */
    if (bitpos >= (len ? len : 6250) * 8u) bitpos = 0;
    if (len && gcr[halftrack][bitpos >> 3] & (0x80 >> (bitpos & 7))) { flux(); noise_in = 289 + (int)noise(31); }
    bitpos++;
}

static void __attribute__((noinline)) rotate_events(void)
{
    int left = 16;
    for (;;) {
        int t = (cell_in + 4095) >> 12;
        if (shift_in < t) t = shift_in;
        if (noise_in < t) t = noise_in;
        if (t > left) break;
        left -= t; shift_in -= t; noise_in -= t;
        cell_in -= t << 12;                            /* 0 or up to a tick less when it is due */
        if (shift_in <= 0) shift();
        if (noise_in <= 0) {
            /* The next bit comes anywhere within a bit's time. The number of bits
               in such a place has to differ from turn to turn: V-MAX (Rambo III,
               Fortress) waits for the turn where its unsynchronised boot track
               falls on a byte boundary, Cyan's loader (Lazer Tag, track 32)
               wants to see different bytes. The 6 ticks less give a few bits
               more in all: RapidLok (Pirates) wants 256 to 287 bytes between the
               sync marks of track 36 and spoils its own loader otherwise, which
               happened every third time without them (VICE counts one or two
               bytes more than that, too). But Fortress waits for a turn with at
               most one bit too many: with 8 ticks that takes half a minute. */
            if (!write_mode()) { flux(); shift_in = 1 + (int)noise(4u * (unsigned)shift_p - 6); }
            noise_in = 33 + (int)noise(120);
        }
        if (cell_in <= 0) next_cell();
    }
    shift_in -= left; noise_in -= left; cell_in -= left << 12;
}

static inline void rotate(void)
{
    if (!motor_on() || !disk_in) return;
    const int p = 16 - (((via2.orb | ~via2.ddrb) >> 5) & 3);
    if (__builtin_expect(p != shift_p, 0)) {           /* the overflow under way still has the old length */
        shift_in += (shift_in - 1) / shift_p * (p - shift_p);
        shift_p = p;
    }
    if (shift_in > 16 && cell_in > 16 << 12 && noise_in > 16) { shift_in -= 16; cell_in -= 16 << 12; noise_in -= 16; }
    else rotate_events();
}

/* Motor and head events for the drive sounds (audio.cpp). When nobody
   reads them the queue fills up and further events are dropped. */
dq_ev dq_buf[DQ_SIZE];
volatile uint32_t dq_head, dq_tail;
static bool starting;                 /* power_on() runs the drive ahead: silent, not gated */
static void sound_event(uint8_t kind, uint8_t val, int8_t dir)
{
    if (starting) return;
    const uint32_t h = dq_head;
    if (h - __atomic_load_n(&dq_tail, __ATOMIC_ACQUIRE) >= DQ_SIZE) return;
    dq_ev *e = &dq_buf[h & (DQ_SIZE - 1)];
    e->clk = dclk * c64_hz / drive_hz; e->kind = kind; e->val = val; e->dir = dir;
    __atomic_store_n(&dq_head, h + 1, __ATOMIC_RELEASE);
}

/* Head stepper: the coil pulls the head to the next position of its phase. The
   phase of a position is fixed by the mechanics (phase 0 at track 1, where the
   ROM's bump ends): track 18 is phase 2. Epyx' loader relies on it (Winter
   Edition, L.A. Crackdown): it sets phases 1 and 2 and has to be on track 18
   still. The opposite coil does not move the head. */
static void stepper(uint8_t pb)
{
    const unsigned d = ((pb & 3) - (halftrack - 2)) & 3;
    const unsigned old_len = gcr_len[halftrack] ? gcr_len[halftrack] : 6250;
    if (d == 1) { sound_event(DQ_STEP, (uint8_t)halftrack, 1); if (halftrack < HALFTRACKS - 1) halftrack++; }
    else if (d == 3) { sound_event(DQ_STEP, (uint8_t)halftrack, -1); if (halftrack > 2) halftrack--; }
    else return;
    /* keep the angular position */
    bitpos = (uint32_t)((uint64_t)bitpos * (gcr_len[halftrack] ? gcr_len[halftrack] : 6250) / old_len);
    cell_set();
}

#ifdef WDLOG
#include <stdio.h>
#endif
static unsigned le16(const uint8_t *p) { return p[0] | (unsigned)p[1] << 8; }
static unsigned le32(const uint8_t *p) { return p[0] | (unsigned)p[1] << 8 | (unsigned)p[2] << 16 | (unsigned)p[3] << 24; }
#include "pcdisk.c"
#include "wd1772.c"
#include "d1581.c"

/* ---------------- parallel cable and DolphinDOS 2 ----------------
   Only the first drive has them. The board: ROM at $A000-$FFFF and RAM at
   $2000-$9FFF. The cable: the C64's user port PB0-7 on VIA 1's port A, its
   PC2 (a pulse at each access to $DD01) on CB1, and CA2 on its FLAG2. */
#if DRIVE_UNIT == 0
static bool dd_on;
static uint8_t dd_rom[32768], dd_ram[32768];
static uint8_t c64_pb = 0xff;                      /* the C64's port B pins */
static bool ca2_low;
#define PAH 16u
static struct { uint64_t t; uint8_t old; } pah[PAH];   /* as pbh, for port A */
static unsigned pah_n;
static uint64_t fl_t[PAH];                         /* when CA2 fell */
static volatile uint32_t fl_n;
bool drive_cable(void) { return dd_on && !model81; }
static inline uint8_t via1_pa_pins(void) { return (uint8_t)(via1.ora | ~via1.ddra); }
static void ca2_fall(void) { fl_t[fl_n % PAH] = dclk; fl_n++; }
/* After an access to VIA 1's register reg. */
static void par_access(unsigned reg, uint8_t pa_was)
{
    const unsigned mode = via1.pcr >> 1 & 7;
    if (reg == 1 && mode == 5) ca2_fall();                             /* a pulse of one cycle */
    else if (reg == 1 && mode == 4) { if (!ca2_low) ca2_fall(); ca2_low = true; }
    else if (reg == 12) {
        if (mode == 6 && !ca2_low) ca2_fall();
        if (mode != 4) ca2_low = mode == 6;
    }
    if (via1_pa_pins() != pa_was) { pah[pah_n % PAH].t = dclk; pah[pah_n % PAH].old = pa_was; pah_n++; }
}
/* From the C64. what: 1 = new port B pins, 2 = PC2 pulse. */
static void par_from_c64(uint8_t what, uint8_t pins)
{
    if (what & 1) c64_pb = pins;
    if (model81) return;
    via1.pa_in = dd_on ? c64_pb : 0;
    if (what & 2 && dd_on) via1.ifr |= 0x10;
}
static void par_reset(void)
{
    memset(dd_ram, 0, sizeof dd_ram);
    via1.pa_in = dd_on ? c64_pb : 0; ca2_low = false; pah_n = 0;
}
#else
#define dd_on false
static uint8_t dd_rom[1], dd_ram[1];
static inline uint8_t via1_pa_pins(void) { return 0; }
static inline void par_access(unsigned reg, uint8_t pa_was) { (void)reg; (void)pa_was; }
static inline void par_from_c64(uint8_t what, uint8_t pins) { (void)what; (void)pins; }
static inline void par_reset(void) { }
#endif

/* ---------------- drive clock and memory ---------------- */

static inline void drive_cycle(void)
{
    bool irq;
    if (model81) {
        dclk++;
        if (dclk >= alarm81_next) d81_dispatch();
        irq = irq81;
    } else {
        via_tick(&via1);
        via_tick(&via2);
        rotate();
        irq = via_irq(&via1) || via_irq(&via2);
        dclk++;
    }
    if (irq) {
        if (!dcpu.irq) { dcpu.irq = true; dcpu.irq_age = 0; }
        else if (dcpu.irq_age < 255) dcpu.irq_age++;
    } else dcpu.irq = false;
    dcpu.cycles++;
}

static inline uint8_t mem_rd(uint16_t a)
{
    if (model81) return d81_rd(a);
    if (__builtin_expect(dd_on, 0) && a >= 0x2000) return a >= 0xa000 ? dd_rom[a & 0x7fff] : dd_ram[a - 0x2000];
    if (a & 0x8000) return drom[a & 0x3fff];
    switch (a >> 10) {
    case 0x00: case 0x01: case 0x08: case 0x09: case 0x10: case 0x11: case 0x18: case 0x19:
        return dram[a & 0x7ff];
    case 0x06:
        if (__builtin_expect(dd_on, 0) && (a & 15) == 1) {
            const uint8_t v = via_read(&via1, a, 0);
            par_access(1, via1_pa_pins());
            return v;
        }
        return via_read(&via1, a, via1_pb_in());
    case 0x07: case 0x1f:
        return via_read(&via2, a, via2_pb_in());
    }
    return (uint8_t)(a >> 8);                          /* open bus */
}

#ifdef DRIVE_DEBUG
static uint8_t mem_rd_peek(uint16_t a) { if (model81) return a & 0x8000 ? rom81[a & 0x7fff] : a < 0x2000 ? ram81[a] : 0xee; if (a & 0x8000) return drom[a & 0x3fff]; if (a < 0x800) return dram[a]; return 0xee; }
#endif
static inline void mem_wr(uint16_t a, uint8_t v)
{
    if (model81) { d81_wr(a, v); return; }
    if (__builtin_expect(dd_on, 0) && a >= 0x2000) { if (a < 0xa000) dd_ram[a - 0x2000] = v; return; }
    if (a & 0x8000) return;
    switch (a >> 10) {
    case 0x00: case 0x01: case 0x08: case 0x09: case 0x10: case 0x11: case 0x18: case 0x19:
        dram[a & 0x7ff] = v; return;
    case 0x06: {
        const uint8_t old = via1_pb_pins(), pa = via1_pa_pins();
        via_write(&via1, a, v);
        if (__builtin_expect(dd_on, 0)) par_access(a & 15, pa);
        if (via1_pb_pins() != old) pb_changed(old);
        if ((a & 15) == 0 || (a & 15) == 2) BLOG('d', via1_pb_pins());
        return;
    }
    case 0x07: case 0x1f: {
        const uint8_t old = (uint8_t)(via2.orb | ~via2.ddrb);
        const bool wm = write_mode();
        via_write(&via2, a, v);
        const uint8_t pb = (uint8_t)(via2.orb | ~via2.ddrb);
        if ((pb ^ old) & 3) stepper(pb);
        if ((pb ^ old) & 4) sound_event(DQ_MOTOR, (pb & 4) != 0, 0);
        if (wm != write_mode()) {                      /* read/write switch */
            bitcnt = 0;
            if (write_mode()) wbyte = (uint8_t)(via2.ora | ~via2.ddra);
        }
        return;
    }
    }
}

#ifdef DRIVE_DEBUG
/* Ring of recent instruction fetches; frozen when RAM code first jumps to ROM. */
static struct { uint16_t pc; uint8_t a, x, y, p, sp; uint32_t clk; } dbg_ring[1u << 20];
static unsigned dbg_pos; static bool dbg_frozen; static uint16_t dbg_last_pc; static uint8_t dbg_snap[2048]; static bool dbg_snap_done;
void drive_debug_dump(void)
{
    const unsigned N = 1u << 20;
    for (unsigned i = 0; i < N; i++) {
        const unsigned k = (dbg_pos + i) & (N - 1);
        if (!dbg_ring[k].clk) continue;
        printf("  %8u %04X: %02X %02X %02X  A=%02X X=%02X Y=%02X P=%02X S=%02X\n", dbg_ring[k].clk, dbg_ring[k].pc,
               mem_rd_peek(dbg_ring[k].pc), mem_rd_peek(dbg_ring[k].pc + 1), mem_rd_peek(dbg_ring[k].pc + 2),
               dbg_ring[k].a, dbg_ring[k].x, dbg_ring[k].y, dbg_ring[k].p, dbg_ring[k].sp);
    }
}
void drive_debug_ram(uint8_t *out) { memcpy(out, dbg_snap_done ? dbg_snap : dram, sizeof dram); }
#endif

static inline void drive_gate(void);

uint8_t drv_cpu_read(rk_cpu *c, uint16_t a, bool dummy, bool sync)
{
    (void)c; (void)dummy; (void)sync;
#ifdef DRIVE_DEBUG
    if (sync && !dbg_frozen) {
        if (a >= 0xec00 && a < 0xed00 && dcpu.cycles > 5600000) dbg_frozen = blog_stop = true;
        else { dbg_ring[dbg_pos].pc = a; dbg_ring[dbg_pos].a = c->a; dbg_ring[dbg_pos].x = c->x; dbg_ring[dbg_pos].y = c->y;
               dbg_ring[dbg_pos].p = c->p; dbg_ring[dbg_pos].sp = c->sp; dbg_ring[dbg_pos].clk = (uint32_t)dclk; dbg_pos = (dbg_pos + 1) & ((1u << 20) - 1); }
        { static int sp = -1; if (sp < 0) sp = getenv("DSNAP") ? (int)strtoul(getenv("DSNAP"), NULL, 16) : 0x10000; if (a == sp && !dbg_frozen) { memcpy(dbg_snap, dram, sizeof dram); dbg_snap_done = true; } }
        { static const char *ev; static unsigned evn; static uint16_t evs[32];
          if (!ev) { ev = getenv("DEVENTS"); if (!ev) ev = ""; for (const char *q = ev; *q && evn < 32; ) { evs[evn++] = (uint16_t)strtoul(q, (char **)&q, 16); while (*q == ',') q++; } }
          for (unsigned k = 0; k < evn; k++) if (a == evs[k]) {
              fprintf(stderr, "%9u %04X ht%2u A=%02X X=%02X Y=%02X  zp D4-DA %02X %02X %02X %02X %02X %02X %02X  0140=%02X\n", (unsigned)dclk, a, halftrack, c->a, c->x, c->y,
                      dram[0xd4], dram[0xd5], dram[0xd6], dram[0xd7], dram[0xd8], dram[0xd9], dram[0xda], dram[0x140]); break; } }
        dbg_last_pc = a;
    }
#endif
    if (d81_watch && sync) d81_watched(a);
    drive_gate();
    const uint8_t v = mem_rd(a);
    drive_cycle();
    return v;
}

void drv_cpu_write(rk_cpu *c, uint16_t a, uint8_t v, bool dummy)
{
    (void)c; (void)dummy;
    drive_gate();
    mem_wr(a, v);
    drive_cycle();
}

/* ---------------- control ---------------- */

void drive_init(const uint8_t *rom16k)
{
    memcpy(drom, rom16k, sizeof drom);
    drive_reset();
}

static void drive_reset_now(void)
{
    if (model81) {
        d81_reset();
        drv_cpu_init(&dcpu, &dmachine);
        return;
    }
    via_reset(&via1);
    via_reset(&via2);
    memset(dram, 0, sizeof dram);
    par_reset();
    drv_cpu_init(&dcpu, &dmachine);
    bitcnt = 0; sync_on = false; shreg = 0;
    shift_p = 16; cell_in = 0; flux(); noise_in = 300; cell_set();
    stepper(3);                             /* the port's pull-ups; the ROM goes on to phase 0: the head follows */
    via_set_ca1(&via1, c64_out & 1);
    sound_event(DQ_MOTOR, motor_on(), 0);   /* on until the ROM sets up the port */
}

static inline uint64_t drive_time(uint64_t c64_clk) { return c64_clk * drive_hz / c64_hz; }

void drive_run_until(uint64_t c64_clk)
{
    const uint64_t target = drive_time(c64_clk);
    while (dclk < target) drv_cpu_step(&dcpu);
}

/* ---------------- two cores ----------------
   With drive_threaded, core 3 runs drive_core_loop and the drive trails
   the C64 cycle by cycle: before each of its bus cycles it waits until the
   C64 has got far enough (drive_gate), so it never runs ahead. Core 2 queues
   each CIA 2 port A change with its cycle, and core 3 applies it at that
   cycle exactly. When the C64 reads port A, core 2 publishes the cycle and
   waits until the drive has caught up to it. Bus timing is then exact both
   ways, which tight fast loaders (V-Max) need.
   Times: a C64 access in cycle c takes effect / samples at the end of it,
   drive time drive_time(c + 1); the drive's access in cycle k at k + 1. */
bool drive_threaded;
#define EVQ 256u
static struct { uint64_t t; uint8_t pins, par; } evq[EVQ];   /* t = drive time; par: for par_from_c64(), 0: port A */
static volatile uint64_t pub_clk __attribute__((aligned(64)));   /* core 2: drive time the C64 has reached */
static volatile uint32_t ev_head __attribute__((aligned(64)));   /* core 2 writes */
static volatile uint32_t ev_tail __attribute__((aligned(64)));   /* core 3 writes */
static volatile uint64_t done_clk __attribute__((aligned(64)));  /* core 3: drive cycles done */
static volatile int hold_req __attribute__((aligned(64)));       /* lock holders */
static volatile int held;                                         /* core 3 is parked for a lock */
static volatile int core_stop;
static volatile int power_req;                                    /* core 3 is to reset the drive (power_on) */
static uint64_t gate_target;                                      /* core 3's copy of pub_clk */
int drv_rd_adj = -1, drv_ev_adj = 0;                              /* tuning (drive cycles) */
int drv_rd_adj81 = -3;                                            /* 1581, 2 MHz: the middle of what GEOS, JiffyDOS, SS5 and Retro Replay take */

static inline void ev_apply(uint32_t i)
{
    if (__builtin_expect(evq[i % EVQ].par, 0)) par_from_c64(evq[i % EVQ].par, evq[i % EVQ].pins);
    else drive_set_c64_port(evq[i % EVQ].pins);
}
static inline void evq_apply_due(void)
{
    uint32_t tail = ev_tail;
    if (tail == __atomic_load_n(&ev_head, __ATOMIC_ACQUIRE)) return;
    const uint32_t head = ev_head;
    while (tail != head && evq[tail % EVQ].t <= dclk + drv_ev_adj) {   /* seen by this cycle's access */
        ev_apply(tail++);
    }
    __atomic_store_n(&ev_tail, tail, __ATOMIC_RELEASE);
}

/* Core 3 runs both drives in turns: whenever one has to wait it gives the
   core to the other (drive_relax; not set on a PC, where each has a thread). */
#if DRIVE_UNIT == 0
void (*drive_relax_fn)(void);
void (*volatile drive_slot_fn)(void);
uint64_t drive_slot_at;
#endif
extern void (*drive_relax_fn)(void);
/* Other timed work of core 3 (the picture on the native VIC-II), looked at
   between two drive cycles and while waiting. It must not call relax(). */
extern void (*volatile drive_slot_fn)(void);
extern uint64_t drive_slot_at;                   /* timer tick from which it wants to be called: this comes up to 2 million times a second */
static inline uint64_t slot_now(void)
{
#ifdef __aarch64__
    uint64_t t; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(t)); return t;
#else
    return 0;
#endif
}
static inline void slot(void)
{
    void (*const f)(void) = drive_slot_fn;
    if (__builtin_expect(f != 0, 0) && slot_now() >= drive_slot_at) f();
}
static inline void relax(void) { slot(); if (drive_relax_fn) drive_relax_fn(); }
/* This drive's time for the other one. A drive that waits itself (for the C64,
   for a lock) or is off must not be waited for. */
uint64_t drive_now(void)
{
    if (!drive_enabled || hold_req || starting || dclk >= __atomic_load_n(&pub_clk, __ATOMIC_ACQUIRE)) return DRIVE_IDLE;
    return model81 ? dclk : dclk * 2;
}
/* Has it done all before time t? A 1541 and a 1581 count the C64's time in
   other steps, so one that has caught up may be short by up to two cycles. */
bool drive_reached(uint64_t t, bool is81)
{
    if (!drive_enabled || hold_req || power_req || starting) return true;
    const uint64_t o = time2();
    return o >= t || (is81 != model81 && o + 2 >= t && dclk >= __atomic_load_n(&pub_clk, __ATOMIC_ACQUIRE));
}
/* What the other drive pulls now, in this drive's bus cycle. */
static uint8_t other_low(void)
{
#ifdef DRIVE_OUTSIDE
    extern bool drive_b_outside;
    if (drive_b_outside) return 0;
#endif
    const uint64_t t = time2();
    /* Not while core 0 or 2 wants this drive to stop: the other one may be waiting for the C64. */
    if (drive_threaded && !starting) while (!drive_other_reached(t, model81) && !hold_req && !core_stop && !power_req) relax();
    return drive_other_pulls(t);
}
/* False: off, and nobody wants to change it. */
bool drive_wants_core(void) { return drive_enabled || hold_req || power_req; }
/* Drive cycles it is behind the C64 now. */
unsigned drive_lag(void) { const uint64_t p = pub_clk, d = dclk; return p > d ? (unsigned)(p - d) : 0; }
/* 2 MHz cycles one drive may be ahead of the other, to spare core 3 most of the
   changes between them. Reading the bus waits for the other one's time. */
#define AHEAD_MAX 32u

uint64_t drive_idle_ticks;                   /* test: time core 3 had nothing to do for this drive (one drive on) */
static uint64_t idle_from;
static inline uint64_t idle_now(void)
{
#ifdef __aarch64__
    uint64_t t; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(t)); return t;
#else
    return 0;
#endif
}
static uint64_t run_limit;                   /* it may run to here without looking at the C64's or the other drive's time */
/* Core 3, before each drive bus cycle. */
static inline void drive_gate(void)
{
    if (!drive_threaded || starting) return;
    /* Reading the timer is slow: while the drive is busy only every fourth cycle. */
    static unsigned turn;
    if (!(++turn & 3)) slot();
    for (;;) {
        if (__builtin_expect(hold_req != 0, 0)) {
            __atomic_store_n(&done_clk, dclk, __ATOMIC_RELEASE);
            __atomic_store_n(&held, 1, __ATOMIC_RELEASE);
            while (__atomic_load_n(&hold_req, __ATOMIC_ACQUIRE) && !core_stop && !__atomic_load_n(&power_req, __ATOMIC_ACQUIRE)) relax();
            __atomic_store_n(&held, 0, __ATOMIC_RELEASE);
            if (power_req) return;              /* finish this instruction, then power_on_now() */
        }
        evq_apply_due();
        if (core_stop) return;
        if (dclk < run_limit) return;
        if (dclk < gate_target) {
            const uint64_t o = drive_other_time(), l = o == DRIVE_IDLE ? gate_target : model81 ? o + AHEAD_MAX + 1 : (o + AHEAD_MAX) / 2 + 1;
            run_limit = l < gate_target ? l : gate_target;     /* the other one's time only grows */
            if (dclk < run_limit) return;
            relax();                                           /* the other drive is behind */
            continue;
        }
        const uint64_t p = __atomic_load_n(&pub_clk, __ATOMIC_ACQUIRE);
        if (p != gate_target) {
            if (idle_from) { drive_idle_ticks += idle_now() - idle_from; idle_from = 0; }
            gate_target = p;
            continue;
        }
        if (!idle_from) idle_from = idle_now();
        __atomic_store_n(&done_clk, dclk, __ATOMIC_RELEASE);   /* caught up: core 2 may read */
        relax();
    }
}

static void power_on_now(void);
void drive_core_loop(void)
{
    gate_target = __atomic_load_n(&pub_clk, __ATOMIC_ACQUIRE);
    while (!core_stop) {
        drv_cpu_step(&dcpu);
        if (__builtin_expect(power_req != 0, 0)) {
            power_on_now();
            __atomic_store_n(&power_req, 0, __ATOMIC_RELEASE);
        }
    }
    core_stop = 0;
}
void drive_core_stop(void) { core_stop = 1; }

static inline void publish(uint64_t t)
{
    if (t > pub_clk) __atomic_store_n(&pub_clk, t, __ATOMIC_RELEASE);
}

/* Core 0 or 2: stop core 3 to change the drive. It parks before a bus cycle,
   so mostly in the middle of an instruction: only power_on() may reset it. */
static void drive_lock(void)
{
    if (!drive_threaded) return;
    __atomic_add_fetch(&hold_req, 1, __ATOMIC_ACQ_REL);
    while (!__atomic_load_n(&held, __ATOMIC_ACQUIRE)) { }
}
static void drive_unlock(void)
{
    if (!drive_threaded) return;
    __atomic_sub_fetch(&hold_req, 1, __ATOMIC_ACQ_REL);
}


/* Reset the drive (locked, the C64 parked) and give it the start-up of its
   DOS, 1 to 2.5 seconds, at once: the C64 can use the drive right away. */
static void power_on_now(void)
{
    const uint64_t now = dclk, need = model81 ? d81_needs_command() ? 8000000 : 5000000 : 1500000;
    if (now <= need) { starting = false; drive_reset_now(); return; }      /* just switched on: as it is */
    starting = true;
    dclk = now - need;
    drive_reset_now();
    while (dclk < now && !dcpu.jammed) drv_cpu_step(&dcpu);
    if (dclk < now) dclk = now;
    starting = false;
    pbh_n = 0;
    plh_n = 0; pl_last = pulls_now();
    sound_event(DQ_MOTOR, model81 ? fdd81.motor : motor_on(), 0);
}

/* The same from core 0 or 2 with the drive locked. Core 3 is parked in the
   middle of an instruction, whose rest must not run on the reset CPU: it
   finishes that first, resets the drive itself and parks again. */
static void power_on(void)
{
    if (!drive_threaded) { power_on_now(); return; }
    starting = true;
    __atomic_store_n(&power_req, 1, __ATOMIC_RELEASE);
    while (__atomic_load_n(&power_req, __ATOMIC_ACQUIRE)) { }
    while (!__atomic_load_n(&held, __ATOMIC_ACQUIRE)) { }
}

void drive_reset(void) { drive_lock(); power_on(); drive_unlock(); }

/* Make the drive a 1581 or a 1541, with core 3 held and the emulation
   parked: the drive's clock changes its unit. */
static void set_model(bool m81)
{
    if (m81 == model81) return;
    while (ev_tail != ev_head) { ev_apply(ev_tail); ev_tail++; }
    model81 = m81;
    drive_hz = m81 ? 2000000 : 1000000;
#define SCALE(t) (m81 ? (t) * 2 : (t) / 2)
    dclk = SCALE(dclk); gate_target = SCALE(gate_target); run_limit = 0;
    pub_clk = SCALE(pub_clk); done_clk = SCALE(done_clk);
#undef SCALE
    power_on();
}
/* Device number 8-11. The DOS reads it at a reset, so a change resets the drive. */
void drive_set_device(int n)
{
    const uint8_t v = (uint8_t)(n < 8 || n > 11 ? 0 : n - 8);
    if (v == dev_no) return;
    drive_lock(); dev_no = v; power_on(); drive_unlock();
}
int drive_get_device(void) { return dev_no + 8; }
bool drive_is_1581(void) { return model81; }
int drive_image_type(const uint8_t *img, unsigned bytes)
{
    return is_d81(bytes) ? 1581 : bytes == HD_BYTES ? 1600 : bytes == PC_BYTES || is_imd(img, bytes) ? 720 : 1541;
}
bool drive_is_pc(void) { return model81 && pc_disk; }
bool drive_is_hd(void) { return model81 && hd_disk; }
bool drive_rom_reads_pc(const uint8_t *rom32k)
{
    for (unsigned i = 0; i < 32768 - 8; i++) if (rom32k[i] == 'P' && !memcmp(rom32k + i, "PC FAT12", 8)) return rom32k[0x30f7] == 0xa5 && rom32k[0x30f8] == 0x7b;
    return false;
}
/* The 1581 ROM for PC disks. */
void drive_set_rom_pc(const uint8_t *rom32k)
{
    if (!cia81_ready) d81_setup();
    drive_lock();
    const bool other = !have_rompc || memcmp(rompc, rom32k, sizeof rompc);
    memcpy(rompc, rom32k, sizeof rompc);
    have_rompc = true;
    if (other && model81 && pc_disk) power_on();
    drive_unlock();
}
/* Where the idle loop of a ROM with the command U0>H is, or 0: not one. */
static uint16_t hd_idle(const uint8_t *rom)
{
    static const uint8_t loop[] = { 0x58, 0xa5, 0x7b, 0xf0, 0x0a, 0xa9, 0x00, 0x85, 0x7b, 0x20 };
    uint16_t at = 0;
    bool command = false;
    for (unsigned i = 0; i < 32768 - sizeof loop; i++) {
        if (!at && !memcmp(rom + i, loop, sizeof loop)) at = (uint16_t)(0x8000 + i + 1);
        if (rom[i] == 0xc9 && rom[i + 1] == 'H' && rom[i + 2] == 0xf0 && rom[i + 4] == 0xc9 && rom[i + 5] == 'D' && rom[i + 6] == 0xd0) command = true;
    }
    return command ? at : 0;
}
bool drive_rom_reads_hd(const uint8_t *rom32k) { return hd_idle(rom32k) != 0; }
/* The 1581 ROM for HD disks. */
void drive_set_rom_hd(const uint8_t *rom32k)
{
    if (!cia81_ready) d81_setup();
    drive_lock();
    const bool other = !have_romhd || memcmp(romhd, rom32k, sizeof romhd);
    memcpy(romhd, rom32k, sizeof romhd);
    idle_hd = hd_idle(rom32k);
    have_romhd = true;
    if (other && model81 && hd_disk) power_on();
    drive_unlock();
}
/* The 1581's ROM (32 KB), or NULL: no 1581. */
void drive_set_rom_1581(const uint8_t *rom32k)
{
    if (rom32k && !cia81_ready) d81_setup();      /* takes memory: not on core 3, which has no interrupts */
    drive_lock();
    have_rom81 = rom32k != 0;
    if (rom32k) memcpy(rom81, rom32k, sizeof rom81);
    if (model81 && !d81_needs_command()) power_on();
    drive_unlock();
}

/* Swap the DOS ROM (stock / JiffyDOS) and reset the drive. */
void drive_set_rom(const uint8_t *rom16k) { drive_lock(); memcpy(drom, rom16k, sizeof drom); if (!model81) power_on(); drive_unlock(); }

static void ev_send(uint64_t c64_clk, uint8_t pins, uint8_t par)
{
    const uint64_t t = drive_time(c64_clk + 1);
    const uint32_t head = ev_head;
    while (head - __atomic_load_n(&ev_tail, __ATOMIC_ACQUIRE) >= EVQ) { }   /* full: core 3 catches up */
    evq[head % EVQ].t = t;
    evq[head % EVQ].pins = pins; evq[head % EVQ].par = par;
    __atomic_store_n(&ev_head, head + 1, __ATOMIC_RELEASE);
    publish(t);
}
void drive_c64_port_write(uint64_t c64_clk, uint8_t pins)
{
#ifdef DRIVE_DEBUG
    blog_c64 = c64_clk;
#endif
    if (!drive_threaded) { drive_run_until(c64_clk); drive_set_c64_port(pins); return; }
    ev_send(c64_clk, pins, 0);
}

#if DRIVE_UNIT == 0
/* DolphinDOS 2 (32 KB ROM, of which $A000-$FFFF is used) and the cable; NULL: off. */
void drive_set_dolphin(const uint8_t *rom32k)
{
    if (!rom32k && !dd_on) return;
    drive_lock();
    dd_on = rom32k != 0;
    if (rom32k) memcpy(dd_rom, rom32k, sizeof dd_rom);
    if (!model81) power_on();
    drive_unlock();
}
void drive_par_write(uint64_t c64_clk, uint8_t what, uint8_t pins)
{
    if (!drive_threaded) { drive_run_until(c64_clk); par_from_c64(what, pins); }
    else ev_send(c64_clk, pins, what);
}
/* These two after drives_port_read() of the same cycle: the drive stands there
   then, or without core 3 a little later (hence the times). */
static inline bool seen_at(uint64_t t, uint64_t c64_clk)
{
    return drive_threaded || (int64_t)t * 16 + pb_vis_off <= (int64_t)(c64_clk * (16u * (uint64_t)drive_hz) / c64_hz);
}
uint8_t drive_par_pins(uint64_t c64_clk)
{
    uint8_t v = via1_pa_pins();
    for (unsigned i = 0; i < PAH && i < pah_n; i++) {
        const unsigned k = (pah_n - 1 - i) % PAH;
        if (seen_at(pah[k].t, c64_clk)) break;
        v = pah[k].old;
    }
    return v;
}
uint32_t drive_par_flags(uint64_t c64_clk)
{
    uint32_t n = fl_n;
    while (n && fl_n - n < PAH && !seen_at(fl_t[(n - 1) % PAH], c64_clk)) n--;
    return n;
}
#endif

/* In two parts, so that both drives run while core 2 waits for the first. */
uint64_t drive_c64_read_start(uint64_t c64_clk)
{
    if (!drive_threaded) return 0;
    const uint64_t t = drive_time(c64_clk + 1) + (model81 ? drv_rd_adj81 : drv_rd_adj);
    publish(t);
    return t;
}
uint8_t drive_c64_read_end(uint64_t t)
{
    while (__atomic_load_n(&done_clk, __ATOMIC_ACQUIRE) < t) { }
    return drive_bus_in();
}
uint8_t drive_c64_port_read(uint64_t c64_clk)
{
#ifdef DRIVE_DEBUG
    blog_c64 = c64_clk;
#endif
    const uint64_t t16 = c64_clk * (16u * (uint64_t)drive_hz) / c64_hz;
    if (!drive_threaded) { drive_run_until(c64_clk); BLOG('R', drive_bus_in_at(t16)); return drive_bus_in_at(t16); }
    const uint64_t t = drive_time(c64_clk + 1) + (model81 ? drv_rd_adj81 : drv_rd_adj);
    publish(t);
    while (__atomic_load_n(&done_clk, __ATOMIC_ACQUIRE) < t) { }
    return drive_bus_in();
}

void drive_c64_time(uint64_t c64_clk)
{
    if (!drive_threaded) drive_run_until(c64_clk);
    else publish(drive_time(c64_clk));
}

void drive_set_time(uint64_t c64_clk)
{
    drive_lock();
    dclk = drive_time(c64_clk);
    if (drive_threaded) {
        ev_tail = ev_head;                 /* drop queued line changes */
        gate_target = dclk; run_limit = 0;
        __atomic_store_n(&pub_clk, dclk, __ATOMIC_RELEASE);
        __atomic_store_n(&done_clk, dclk, __ATOMIC_RELEASE);
    }
    drive_unlock();
}

/* ---------------- disk images ---------------- */

/* The 17th byte is not used; it keeps tools/check_share.py from seeing this
   table and what follows it as a piece of the 1541 ROM. */
static const uint8_t gcr_nyb[17] = { 0x0a, 0x0b, 0x12, 0x13, 0x0e, 0x0f, 0x16, 0x17,
                                     0x09, 0x19, 0x1a, 0x1b, 0x0d, 0x1d, 0x1e, 0x15, 0xff };
/* 4 bytes -> 5 GCR bytes */
static void gcr4(const uint8_t *in, uint8_t *out)
{
    uint64_t bits = 0;
    for (int i = 0; i < 4; i++) bits = bits << 10 | (uint64_t)gcr_nyb[in[i] >> 4] << 5 | gcr_nyb[in[i] & 15];
    for (int i = 4; i >= 0; i--) { out[i] = (uint8_t)bits; bits >>= 8; }
}

static unsigned sectors_of(unsigned track)
{
    return track <= 17 ? 21 : track <= 24 ? 19 : track <= 30 ? 18 : 17;
}
static unsigned track_bytes(unsigned track)
{
    return track <= 17 ? 7692 : track <= 24 ? 7142 : track <= 30 ? 6666 : 6250;
}

/* Tracks of a .d64 of this size (35 to 42, with or without error bytes), or 0. */
static unsigned d64_tracks(unsigned bytes)
{
    for (unsigned t = 35, b = 683; t <= 42; t++, b += 17) if (bytes == b * 256 || bytes == b * 257) return t;
    return 0;
}
static unsigned zone_of(unsigned track) { return track <= 17 ? 3 : track <= 24 ? 2 : track <= 30 ? 1 : 0; }

static void d64_track(const uint8_t *img, unsigned track, unsigned first_block, uint8_t id1, uint8_t id2)
{
    const unsigned n = sectors_of(track), len = track_bytes(track);
    uint8_t *t = gcr[track * 2];
    const unsigned per = 5 + 10 + 9 + 5 + 325;
    const unsigned gap = (len - n * per) / n;
    unsigned p = 0;
    memset(t, 0x55, len);
    for (unsigned s = 0; s < n; s++) {
        uint8_t hdr[8] = { 0x08, (uint8_t)(s ^ track ^ id2 ^ id1), (uint8_t)s, (uint8_t)track, id2, id1, 0x0f, 0x0f };
        memset(t + p, 0xff, 5); p += 5;
        gcr4(hdr, t + p); gcr4(hdr + 4, t + p + 5); p += 10;
        p += 9;                                        /* header gap ($55) */
        memset(t + p, 0xff, 5); p += 5;
        uint8_t blk[260];
        const uint8_t *d = img + (first_block + s) * 256u;
        uint8_t chk = 0;
        blk[0] = 0x07;
        for (unsigned i = 0; i < 256; i++) { blk[1 + i] = d[i]; chk ^= d[i]; }
        blk[257] = chk; blk[258] = 0; blk[259] = 0;
        for (unsigned i = 0; i < 260; i += 4) gcr4(blk + i, t + p + i / 4 * 5);
        p += 325;
        p += gap;
    }
    gcr_len[track * 2] = (uint16_t)len;
}

static void set_err(char *err, unsigned n, const char *s)
{
    if (!err || !n) return;
    unsigned i = 0;
    for (; s[i] && i + 1 < n; i++) err[i] = s[i];
    err[i] = 0;
}

static int drive_insert_now(const uint8_t *img, unsigned bytes, char *err, unsigned err_len);
int drive_insert(const uint8_t *img, unsigned bytes, char *err, unsigned err_len)
{
    drive_lock();
    const int r = drive_insert_now(img, bytes, err, err_len);
    if (!r) disk_protect = fdd81.protect = false;
    drive_unlock();
    return r;
}
static int drive_insert_now(const uint8_t *img, unsigned bytes, char *err, unsigned err_len)
{
    const int type = drive_image_type(img, bytes);
    if (type != 1541) {
        const bool pc = type == 720, hd = type == 1600, was81 = model81, other = pc != pc_disk || hd != hd_disk;
        if (hd ? !have_romhd : pc ? !have_rompc : !have_rom81) { set_err(err, err_len, hd ? "This disk needs the 1581 HD ROM." : pc ? "This disk needs a 1581 ROM with FAT12." : "A .d81 needs the 1581 ROM."); return -1; }
        const char *why = pc && is_imd(img, bytes) ? imd_read(img, bytes, 0) : 0;
        if (why) { set_err(err, err_len, why); return -1; }
        if (pc && is_imd(img, bytes)) {
            static uint8_t raw[PC_BYTES];
            imd_read(img, bytes, raw);
            img = raw; bytes = PC_BYTES;
        }
        if (pc && pc_other_layout(img)) { set_err(err, err_len, "The 1581 ROM cannot read the layout of this PC disk."); return -1; }
        memset(gcr_len, 0, sizeof gcr_len);
        if (other && model81) d81_eject();                   /* what was written, with the old layout */
        pc_disk = pc; hd_disk = hd; d81_watch = pc || hd;
        d81_insert(img, bytes);
        set_model(true);
        if (was81 && other) power_on();                      /* another ROM */
        disk_in = true; disk_dirty = false; disk_bytes = pc ? PC_BYTES : bytes;
        return 0;
    }
    memset(gcr_len, 0, sizeof gcr_len);
    disk_in = d81_watch = false;
    if (fdd81.disk || pc_command) d81_eject();
    if (bytes >= 12 && !memcmp(img, "GCR-1541", 8)) {
        const unsigned n = img[9];
        if (n > HALFTRACKS - 2 || 12 + n * 8u > bytes) { set_err(err, err_len, "bad .g64 header"); return -1; }
        for (unsigned i = 0; i < n; i++) {
            const unsigned off = le32(img + 12 + i * 4);
            if (!off) continue;
            if (off + 2 > bytes) { set_err(err, err_len, "bad .g64 track"); return -1; }
            const unsigned len = le16(img + off);
            if (len > TRACK_MAX || off + 2 + len > bytes) { set_err(err, err_len, "bad .g64 track"); return -1; }
            memcpy(gcr[i + 2], img + off + 2, len);
            gcr_len[i + 2] = (uint16_t)len;
            const unsigned zone = 12 + (n + i) * 4 + 4 <= bytes ? le32(img + 12 + (n + i) * 4) : 4;
            disk_speed[i + 2] = (uint8_t)(zone < 4 ? zone : zone_of((i + 2) / 2));
        }
        disk_bytes = 0;
    } else {
        const unsigned tracks = d64_tracks(bytes);
        if (!tracks) { set_err(err, err_len, "This is not a disk image the drive can use."); return -1; }
        const uint8_t *bam = img + 357 * 256;           /* track 18 sector 0 */
        const uint8_t id1 = bam[0xa2], id2 = bam[0xa3];
        unsigned block = 0;
        for (unsigned t = 1; t <= tracks; t++) {
            d64_track(img, t, block, id1, id2);
            disk_speed[t * 2] = (uint8_t)zone_of(t);
            block += sectors_of(t);
        }
        disk_bytes = bytes;
    }
    set_model(false);
    disk_in = true;
    disk_dirty = false;
    bitpos = 0;
    cell_set();
    return 0;
}

/* ---- back to an image ---- */

static inline unsigned bit_at(const uint8_t *t, unsigned nbits, unsigned pos)
{
    while (pos >= nbits) pos -= nbits;
    return t[pos >> 3] >> (7 - (pos & 7)) & 1;
}
/* n decoded bytes from bit position pos; false on a code that is not GCR. */
static bool gcr_read(const uint8_t *t, unsigned nbits, unsigned pos, uint8_t *out, unsigned n)
{
    uint8_t dec[32];                       /* the inverse of gcr_nyb */
    memset(dec, 255, sizeof dec);
    for (unsigned i = 0; i < 16; i++) dec[gcr_nyb[i]] = (uint8_t)i;
    for (unsigned i = 0; i < n; i++) {
        unsigned v = 0;
        for (unsigned k = 0; k < 10; k++) v = v << 1 | bit_at(t, nbits, pos++);
        if (dec[v >> 5] == 255 || dec[v & 31] == 255) return false;
        out[i] = (uint8_t)(dec[v >> 5] << 4 | dec[v & 31]);
    }
    return true;
}
/* Where the data after the next sync mark starts, looking from bit "from"
   over at most "span" bits; -1 if there is none. */
static int after_sync(const uint8_t *t, unsigned nbits, unsigned from, unsigned span)
{
    unsigned run = 0;
    for (unsigned i = 0; i < span; i++) {
        if (bit_at(t, nbits, from + i)) run++;
        else { if (run >= 10) return (int)(from + i); run = 0; }
    }
    return -1;
}
/* All sectors of a track as the DOS would read them. The drive writes at any
   bit position, so nothing is byte aligned. Returns the number read; id gets
   the disk ID of the first header, and the others must have the same. */
static unsigned track_sectors(const uint8_t *t, unsigned len, unsigned track, uint8_t *out, int *id)
{
    const unsigned nbits = len * 8, want = sectors_of(track);
    uint32_t have = 0;
    unsigned got = 0;
    for (int p = len ? after_sync(t, nbits, 0, nbits * 2) : -1; p >= 0 && p < (int)(nbits * 2) && got < want; ) {
        uint8_t h[8], b[258];
        const unsigned at = (unsigned)p;
        p = after_sync(t, nbits, at, nbits);
        if (p < 0) break;
        if (!gcr_read(t, nbits, at, h, 6) || h[0] != 0x08 || (h[1] ^ h[2] ^ h[3] ^ h[4] ^ h[5]) || h[3] != track || h[2] >= want) continue;
        if ((have >> h[2] & 1) || !gcr_read(t, nbits, (unsigned)p, b, 258) || b[0] != 0x07) continue;
        uint8_t chk = 0;
        for (unsigned i = 1; i <= 257; i++) chk ^= b[i];
        if (chk) continue;
        const int d = h[5] | h[4] << 8;
        if (*id < 0) *id = d;
        if (*id != d) continue;
        memcpy(out + h[2] * 256u, b + 1, 256);
        have |= 1u << h[2];
        got++;
    }
    return got;
}

unsigned drive_export(bool g64, uint8_t *out, unsigned max, uint8_t *work, char *err, unsigned err_len)
{
    static uint16_t len[HALFTRACKS];
    /* A copy first: the drive stands still only for that moment. */
    drive_lock();
    const bool in = disk_in;
    if (in && model81) {
        const unsigned n = disk_bytes;
        if (g64 || n > max) { drive_unlock(); set_err(err, err_len, "This disk cannot be saved as a .g64."); return 0; }
        fdd_flush(&fdd81);
        const unsigned data = d81_data_bytes();
        memcpy(out, d81, data);
        disk_dirty = false;
        drive_unlock();
        if (n > data) memset(out + data, 1, n - data);   /* error bytes: all good */
        return n;
    }
    memcpy(len, gcr_len, sizeof len);
    if (in) { memcpy(work, gcr, sizeof gcr); disk_dirty = false; }
    drive_unlock();
    if (!in) { set_err(err, err_len, "There is no disk in the drive."); return 0; }
    const uint8_t (*t)[TRACK_MAX] = (const uint8_t (*)[TRACK_MAX])work;
    if (!g64) {
        const unsigned tracks = d64_tracks(disk_bytes), blocks = 683 + (tracks - 35) * 17;
        int id = -1;
        unsigned block = 0;
        const char *why = !tracks || disk_bytes > max ? "This disk is a .g64." : 0;
        for (unsigned k = 1; k <= tracks && !why; k++) {
            if (track_sectors(t[k * 2], len[k * 2], k, out + block * 256, &id) != sectors_of(k)) why = "This disk does not fit into a .d64.";
            block += sectors_of(k);
        }
        /* The headers' ID is not stored in a .d64: it is made from the BAM's. */
        if (!why && id != (out[357 * 256 + 0xa2] | out[357 * 256 + 0xa3] << 8)) why = "This disk does not fit into a .d64.";
        if (why) { drive_set_dirty(); set_err(err, err_len, why); return 0; }
        if (disk_bytes > blocks * 256) memset(out + blocks * 256, 1, disk_bytes - blocks * 256);   /* error bytes: all good */
        return disk_bytes;
    }
    unsigned most = 7928, o = 12 + 84 * 8;
    for (unsigned i = 2; i < HALFTRACKS; i++) if (len[i] > most) most = len[i];
    memset(out, 0, o);
    memcpy(out, "GCR-1541", 8);
    out[9] = 84; out[10] = (uint8_t)most; out[11] = (uint8_t)(most >> 8);
    for (unsigned i = 2; i < HALFTRACKS; i++) {
        if (!len[i]) continue;
        if (o + 2 + most > max) { drive_set_dirty(); set_err(err, err_len, "The image is too large."); return 0; }
        uint8_t *e = out + 12 + (i - 2) * 4;
        for (unsigned k = 0; k < 4; k++) e[k] = (uint8_t)(o >> (8 * k));
        e[84 * 4] = disk_speed[i];
        out[o] = (uint8_t)len[i]; out[o + 1] = (uint8_t)(len[i] >> 8);
        memcpy(out + o + 2, t[i], len[i]);
        memset(out + o + 2 + len[i], 0, most - len[i]);
        o += 2 + most;
    }
    return o;
}
/* One sector of an image; false if it is not there or cannot be read. */
static bool image_sector(const uint8_t *img, unsigned bytes, bool g64, unsigned track, unsigned sector, uint8_t *out)
{
    const bool hd = bytes == HD_BYTES;
    if (hd || is_d81(bytes)) {
        const unsigned per = hd ? 80 : 40;
        if (!track || track > (hd ? 80u : (unsigned)d81_tracks_of(bytes)) || sector >= per) return false;
        memcpy(out, img + ((track - 1) * per + sector) * 256, 256);
        return true;
    }
    if (!track || track > 42 || sector >= sectors_of(track)) return false;
    if (!g64) {
        unsigned b = sector;
        for (unsigned t = 1; t < track; t++) b += sectors_of(t);
        if ((b + 1) * 256 > bytes || track > d64_tracks(bytes)) return false;
        memcpy(out, img + b * 256, 256);
        return true;
    }
    const unsigned i = track * 2 - 2;
    if (i >= img[9] || 12 + (i + 1) * 4 > bytes) return false;
    const unsigned off = le32(img + 12 + i * 4);
    if (!off || off > bytes - 2) return false;
    const unsigned len = le16(img + off);
    if (!len || len > TRACK_MAX || len > bytes - 2 - off) return false;
    const uint8_t *t = img + off + 2;
    const unsigned nbits = len * 8;
    unsigned p = 0;
    for (;;) {                                        /* as track_sectors, for one sector */
        const int s = after_sync(t, nbits, p, nbits * 2 - p);
        if (s < 0 || (unsigned)s >= nbits * 2) return false;
        p = (unsigned)s;
        uint8_t h[8], b[258], chk = 0;
        if (!gcr_read(t, nbits, p, h, 6) || h[0] != 0x08 || (h[1] ^ h[2] ^ h[3] ^ h[4] ^ h[5]) || h[3] != track || h[2] != sector) continue;
        const int d = after_sync(t, nbits, p, nbits);
        if (d < 0) return false;
        if (!gcr_read(t, nbits, (unsigned)d, b, 258) || b[0] != 0x07) continue;
        for (unsigned k = 1; k <= 257; k++) chk ^= b[k];
        if (chk) continue;
        memcpy(out, b + 1, 256);
        return true;
    }
}
static char petscii_text(uint8_t c)
{
    if (c == 0xa0) return ' ';
    if (c >= 0x20 && c <= 0x5f) return (char)c;
    if (c >= 0xc1 && c <= 0xda) return (char)(c - 0x60);   /* shifted: small letters */
    if (c >= 0x61 && c <= 0x7a) return (char)c;
    return '.';
}
int disk_directory(const uint8_t *img, unsigned bytes, char *text, unsigned max, char *err, unsigned err_len)
{
    static const char *const types[8] = { "DEL", "SEQ", "PRG", "USR", "REL", "CBM", "DIR", "???" };
    const bool g64 = bytes >= 12 && !memcmp(img, "GCR-1541", 8);
    uint8_t s[256];
    const bool hd = bytes == HD_BYTES, d81dir = hd || is_d81(bytes);
    if (drive_image_type(img, bytes) == 720) {
        static uint8_t raw[PC_BYTES];
        if (is_imd(img, bytes)) {
            const char *why = imd_read(img, bytes, raw);
            if (why) { set_err(err, err_len, why); return -1; }
            img = raw;
        }
        return pc_directory(img, text, max);
    }
    if (!g64 && !d81dir && !d64_tracks(bytes)) {
        set_err(err, err_len, "This is not a disk image the drive can use."); return -1; }
    if (!image_sector(img, bytes, g64, d81dir ? 40 : 18, 0, s)) { set_err(err, err_len, "This disk has no directory that can be read."); return -1; }
    unsigned o = 0, free_blocks = 0;
#define PUT(c) do { if (o + 1 < max) text[o++] = (c); } while (0)
#define PUTS(q) do { for (const char *z = (q); *z; z++) PUT(*z); } while (0)
    if (hd) {                                          /* four BAM sectors, 11 bytes a track */
        for (unsigned t = 0; t < 80; t++) if (t != 39) free_blocks += img[(39 * 80 + 1 + t / 20) * 256 + 16 + t % 20 * 11];
    } else if (d81dir) {                               /* two BAM sectors, 6 bytes a track */
        for (unsigned t = 1; t <= 80; t++) if (t != 40) free_blocks += img[(39 * 40 + 1 + (t > 40)) * 256 + 16 + (t - 1) % 40 * 6];
    } else for (unsigned t = 1; t <= 35; t++) if (t != 18) free_blocks += s[t * 4];
    PUTS("0    \"");
    for (unsigned i = 0; i < 16; i++) PUT(petscii_text(s[(d81dir ? 4 : 0x90) + i]));
    PUTS("\" ");
    for (unsigned i = 0; i < 5; i++) PUT(petscii_text(s[(d81dir ? 0x16 : 0xa2) + i]));
    PUT('\n');
    unsigned t = d81dir ? 40 : 18, n = hd ? 5 : d81dir ? 3 : 1; /* as the DOS: always from there */
    uint64_t seen[84][2] = { { 0 } };
    bool broken = false;
    while (t) {
        if (t <= 83 && n < 128) {
            if (seen[t][n / 64] >> (n % 64) & 1) break;   /* the chain loops */
            seen[t][n / 64] |= 1ull << (n % 64);
        }
        if (!image_sector(img, bytes, g64, t, n, s)) { broken = true; break; }
        for (unsigned e = 0; e < 256; e += 32) {
            const uint8_t *d = s + e + 2;
            if (!d[0]) continue;
            char num[6];
            unsigned v = d[28] | (unsigned)d[29] << 8, k = 0;
            do { num[k++] = (char)('0' + v % 10); v /= 10; } while (v);
            for (unsigned i = 0; i < 5; i++) PUT(i < k ? num[k - 1 - i] : ' ');
            PUT('"');
            unsigned i = 0;
            while (i < 16 && d[3 + i] != 0xa0) PUT(petscii_text(d[3 + i++]));
            PUT('"');
            for (; i < 16; i++) PUT(petscii_text(d[3 + i]));   /* what follows the name */
            PUT(d[0] & 0x80 ? ' ' : '*');
            PUTS(types[d[0] & 7]);
            if (d[0] & 0x40) PUT('<');
            PUT('\n');
        }
        t = s[0]; n = s[1];
    }
    if (broken) PUTS("(The rest cannot be read.)\n");
    char num[8]; unsigned k = 0, v = free_blocks;
    do { num[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (k) PUT(num[--k]);
    PUTS(" BLOCKS FREE.\n");
#undef PUTS
#undef PUT
    text[o] = 0;
    return 0;
}

/* An empty .d81 (819,200 bytes) or .d8h (1,638,400), as its DOS formats it. */
static void blank_81(uint8_t *out, const char *name, const char *id, bool hd)
{
    memset(out, 0, hd ? HD_BYTES : 80 * D81_TRACK);
    uint8_t *b = out + 39 * (hd ? 80 : 40) * 256;     /* track 40: header, BAM sectors, directory */
    const uint8_t type = hd ? 'H' : 'D';
    b[0] = 40; b[1] = hd ? 5 : 3; b[2] = type;
    memset(b + 4, 0xa0, 25);
    for (unsigned i = 0; i < 16 && name[i]; i++) {
        uint8_t c = (uint8_t)name[i];
        if (c >= 'a' && c <= 'z') c -= 32;
        b[4 + i] = c >= 32 && c <= 95 ? c : '?';
    }
    for (unsigned i = 0; i < 2 && id[i]; i++) b[0x16 + i] = (uint8_t)id[i];
    b[0x19] = '3'; b[0x1a] = type;
    if (hd) {                                         /* four BAM sectors of 20 tracks, 11 bytes each */
        for (unsigned h = 0; h < 4; h++) {
            uint8_t *m = b + 256 * (1 + h);
            m[0] = h == 3 ? 0 : 40; m[1] = h == 3 ? 0xff : (uint8_t)(h + 2); m[2] = type; m[3] = (uint8_t)~type; m[4] = b[0x16]; m[5] = b[0x17]; m[6] = 0xc0;
            for (unsigned t = 0; t < 20; t++) { m[16 + t * 11] = 80; memset(m + 17 + t * 11, 0xff, 10); }
        }
        b[2 * 256 + 16 + 19 * 11] = 74; b[2 * 256 + 17 + 19 * 11] = 0xc0;   /* sectors 0-5 are taken */
        b[5 * 256 + 1] = 0xff;
        return;
    }
    for (unsigned h = 0; h < 2; h++) {
        uint8_t *m = b + 256 * (1 + h);
        m[0] = h ? 0 : 40; m[1] = h ? 0xff : 2; m[2] = 0x44; m[3] = 0xbb; m[4] = b[0x16]; m[5] = b[0x17]; m[6] = 0xc0;
        for (unsigned t = 0; t < 40; t++) { m[16 + t * 6] = 40; memset(m + 17 + t * 6, 0xff, 5); }
    }
    b[256 + 16 + 39 * 6] = 36; b[256 + 17 + 39 * 6] = 0xf0;   /* sectors 0-3 are taken */
    b[3 * 256 + 1] = 0xff;
}
void drive_blank_d81(uint8_t *out, const char *name, const char *id) { blank_81(out, name, id, false); }
void drive_blank_hd(uint8_t *out, const char *name, const char *id) { blank_81(out, name, id, true); }
void drive_blank_d64(uint8_t *out, const char *name, const char *id)
{
    memset(out, 0, 174848);
    uint8_t *b = out + 357 * 256;                     /* track 18 sector 0 */
    b[0] = 18; b[1] = 1; b[2] = 0x41;
    for (unsigned t = 1; t <= 35; t++) {
        unsigned n = sectors_of(t), m = (1u << n) - 1;
        if (t == 18) { n -= 2; m &= ~3u; }            /* BAM and first directory sector */
        b[t * 4] = (uint8_t)n; b[t * 4 + 1] = (uint8_t)m; b[t * 4 + 2] = (uint8_t)(m >> 8); b[t * 4 + 3] = (uint8_t)(m >> 16);
    }
    memset(b + 0x90, 0xa0, 27);
    for (unsigned i = 0; i < 16 && name[i]; i++) {
        uint8_t c = (uint8_t)name[i];
        if (c >= 'a' && c <= 'z') c -= 32;
        b[0x90 + i] = c >= 32 && c <= 95 ? c : '?';
    }
    for (unsigned i = 0; i < 2 && id[i]; i++) b[0xa2 + i] = (uint8_t)id[i];
    b[0xa5] = '2'; b[0xa6] = 'A';
    b[256 + 1] = 0xff;                                /* empty directory sector */
}
void drive_set_dirty(void) { disk_dirty = true; }
void drive_set_protect(bool on) { drive_lock(); disk_protect = fdd81.protect = on; drive_unlock(); }
bool drive_is_protected(void) { return disk_in && disk_protect; }
bool drive_is_g64(void) { return !model81 && !disk_bytes; }

void drive_eject(void) { drive_lock(); disk_in = false; if (model81) d81_eject(); memset(gcr_len, 0, sizeof gcr_len); drive_unlock(); }
bool drive_has_disk(void) { return disk_in; }
bool drive_disk_dirty(void) { return disk_dirty; }

const uint8_t *drive_ram(unsigned *bytes) { *bytes = model81 ? 16384 : 2048; return model81 ? ram81 : dram; }

void drive_get_status(drive_status *s)
{
    if (model81) {
        s->cycles = dclk; s->pc = dcpu.pc;
        s->halftrack = (uint8_t)((fdd81.track + 1) * 2);
        s->motor = fdd81.motor; s->led = pa81 & 0x40;
        s->writing = (wd81.status & WD_BSY) && (wd81.command == WD_WRITE_SECTOR || wd81.command == WD_WRITE_TRACK);
        s->disk = disk_in;
        s->tracks = disk_in ? 80 : 0;
        return;
    }
    const uint8_t pb = (uint8_t)(via2.orb | ~via2.ddrb);
    s->cycles = dclk;
    s->pc = dcpu.pc;
    s->halftrack = (uint8_t)halftrack;
    s->motor = pb & 0x04;
    s->led = pb & 0x08;
    s->writing = write_mode();
    s->disk = disk_in;
    unsigned last = disk_in ? HALFTRACKS - 1 : 0;
    while (last && !gcr_len[last]) last--;
    s->tracks = (uint8_t)(last / 2);
}

static int mon_peek(uint16_t a)
{
    if (dd_on && !model81 && a >= 0x2000) return a >= 0xa000 ? dd_rom[a & 0x7fff] : dd_ram[a - 0x2000];
    if (a & 0x8000) return model81 ? (hd_disk ? romhd : pc_disk ? rompc : rom81)[a & 0x7fff] : drom[a & 0x3fff];
    if (model81) return a < 0x4000 ? ram81[a] : -1;
    return (a & 0x1800) ? -1 : dram[a & 0x7ff];
}
static bool mon_poke(uint16_t a, uint8_t v)
{
    if (dd_on && !model81 && a >= 0x2000) { if (a < 0xa000) dd_ram[a - 0x2000] = v; return a < 0xa000; }
    if ((a & 0x8000) || mon_peek(a) < 0) return false;
    if (model81) ram81[a] = v; else dram[a & 0x7ff] = v;
    return true;
}

const drive_ops drive_ops_table = {
    &drive_enabled, &drive_threaded,
    drive_init, drive_set_rom, drive_set_rom_1581, drive_set_rom_pc, drive_set_rom_hd,
    drive_is_1581, drive_is_pc, drive_is_hd, drive_is_g64, drive_has_disk, drive_disk_dirty,
    drive_set_device, drive_get_device, drive_reset, drive_insert, drive_eject, drive_set_dirty, drive_export,
    drive_get_status, drive_ram, drive_track_bytes, dq_buf, &dq_head, &dq_tail, drive_core_loop,
    drive_run_until, drive_c64_port_write, drive_c64_time, drive_set_time,
    drive_c64_port_read, drive_c64_read_end, drive_c64_read_start,
    drive_wants_core, drive_lag,
    mon_peek, mon_poke, &dcpu,
    drive_set_protect, drive_is_protected,
};
#if DRIVE_UNIT == 0
uint8_t drive_a_pulls(uint64_t t) { return drive_pulls(t); }      /* for the second drive */
uint64_t drive_a_now(void) { return drive_now(); }
bool drive_a_reached(uint64_t t, bool is81) { return drive_reached(t, is81); }
#endif
