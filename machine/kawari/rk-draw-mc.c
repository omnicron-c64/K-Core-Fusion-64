/* SPDX-License-Identifier: GPL-2.0-or-later
 * RAD Kawari: VIC-II pixel drawing on a second core. See rk-draw-mc.h. */
#ifdef RK_MC
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include "vice.h"
#include "types.h"
#include "vicii-chip-model.h"
#include "viciitypes.h"
#include "c64.h"
#include "rk-draw-mc.h"

/* Shadow VIC-II state used by the second copy of vicii-draw-cycle.c
   (compiled with -Dvicii=rk_vd -DRK_DRAW_SHADOW). */
vicii_t rk_vd;
uint8_t rk_draw_vbuf, rk_draw_cbuf;
uint16_t rk_cev_d[RK_CEV_MAX];
unsigned rk_cev_dn;
extern void rk_shadow_draw_cycle(void);
extern void rk_shadow_draw_cycle_init(void);

#define DBUF_FIRST (17 * 16 - 64)

/* K_CYCLE: all fields. K_CYC_S: only the per-cycle fields (raster position,
   flags, gbuf, vbuf/cbuf, cycle_flags, sprite display bits, colour register
   write); the register and hires fields are as in the last K_CYCLE. */
enum { K_CYCLE = 1, K_SPRX, K_SPRDATA, K_LINE, K_CYC_S, K_PAL, K_CEV };

typedef struct {
    uint8_t kind, raster_cycle, flags, gbuf;
    uint16_t raster_line;
    uint8_t vbuf, cbuf;
    uint32_t cycle_flags;
    uint8_t sdb, r11, r16, r1b, r1c, r1d, lcr, lcv;
    uint8_t hpd[2], hcd[2], hcur[2], hmode, hcbase;
    uint8_t hrc, hblink, pad[2];
} rk_cyc;

/* K_CYC_S has room for up to 6 colour changes (turbo) where K_CYCLE has the
   hires fields; their number is in the upper half of flags. */
#define CEV_INLINE 6u
#define CYC_CEV(c) ((uint8_t *)(c) + 20)

typedef struct { uint8_t kind, pad[3]; uint16_t x[8]; } rk_sprx;
typedef struct { uint8_t kind, s, pad[2]; uint32_t data, p0, p1, p2; } rk_sprdata;
typedef struct { uint8_t kind, pad; uint16_t line; } rk_line;
#define PAL_CH 7u
typedef struct { uint8_t kind, n; uint16_t x; uint32_t c[PAL_CH]; } rk_pal;     /* from picture column x on: colour << 24 | RGB */

typedef struct { uint8_t kind, n; uint16_t e[RK_CEV_MAX]; } rk_cevs;    /* turbo: colour changes of the next cycle */

typedef union {
    uint8_t kind;
    rk_cyc c;
    rk_sprx sx;
    rk_sprdata sd;
    rk_line ln;
    rk_pal pl;
    rk_cevs cv;
    uint8_t raw[32];
} __attribute__((aligned(32))) rk_slot;

_Static_assert(sizeof(rk_cyc) == 32, "record size");
_Static_assert(sizeof(rk_slot) == 32, "slot size");

#ifndef RK_SLOTS
#define RK_SLOTS 4096u   /* ring size; must be a power of two */
#endif
#define RK_MASK (RK_SLOTS - 1)

static rk_slot ring[RK_SLOTS] __attribute__((aligned(64)));
static struct { _Atomic uint32_t v; char pad[60]; } head_a __attribute__((aligned(64)));
static struct { _Atomic uint32_t v; char pad[60]; } tail_a __attribute__((aligned(64)));
static struct { _Atomic uint32_t v; char pad[60]; } coll_a __attribute__((aligned(64)));

/* Raised by core 0 around each real C64 bus access: core 1 stops between
   records so its memory traffic can't delay core 0's GPIO sampling (both
   share the ARM's one path to memory and peripherals). */
struct rk_bus_quiet_line rk_bus_quiet_s __attribute__((aligned(64)));
struct rk_bus_quiet_line rk_bus_ack_s __attribute__((aligned(64)));   /* core 1: paused */

int rk_mc_core1_drawing(void);

/* core 0 private */
static uint32_t head, tail_seen;
static unsigned prev_flags;
static int dmli0;
static int last_x[8];
static int x_valid;


volatile unsigned long long rk_mc_waits;
volatile int rk_mc_loose;                 /* kernel: serial transfer running, no lockstep */
unsigned long long rk_mc_loose_lines;     /* lines that skipped the collision lockstep */
volatile unsigned long long rk_mc_wait_cycles, rk_mc_wait_max;
void (*rk_mc_wait_note)(unsigned long long arm_cycles);   /* debug: called after each wait */   /* debug: ARM cycles core 0 spent waiting for ring space */
#ifdef __aarch64__
static inline unsigned long long rk_pcc(void) { unsigned long long v; __asm__ volatile("mrs %0, pmccntr_el0" : "=r"(v)); return v; }
#else
static inline unsigned long long rk_pcc(void) { return 0; }
#endif

static inline void publish_head(void)
{
    atomic_store_explicit(&head_a.v, head, memory_order_release);
#ifdef __aarch64__
    __asm__ volatile("dsb ish; sev" ::: "memory");   /* wake core 1 */
#endif
}

static inline rk_slot *slot_alloc(void)
{
    if (head - tail_seen >= RK_SLOTS) {
        rk_bus_quiet = 0;   /* core 1 may be held paused (kernel quiet_hold) */
        publish_head();
        rk_mc_waits++;
        const unsigned long long w0 = rk_pcc();
        do {
            tail_seen = atomic_load_explicit(&tail_a.v, memory_order_acquire);
        } while (head - tail_seen >= RK_SLOTS);
        const unsigned long long w = rk_pcc() - w0;
        rk_mc_wait_cycles += w;
        if (w > rk_mc_wait_max) rk_mc_wait_max = w;
        if (rk_mc_wait_note) rk_mc_wait_note(w);
    }
    return &ring[head & RK_MASK];
}

/* Real-time HDMI output from the drawing core (see K_LINE). Set by the
   kernel: base = first picture byte, pitch, and the palette offset in
   every byte. */
volatile int rk_fb_direct;
unsigned char *rk_fb_base;
unsigned rk_fb_pitch;
int rk_fb_skip = -4;          /* picture row in the first line of the frame buffer */
unsigned rk_fb_single;        /* composite: lines of the frame buffer, each row is one of them; 0 HDMI: rows doubled */
unsigned long long rk_fb_lines;

/* Palette changes inside a line, on the 8-bit screen. Every distinct colour in use gets
   its own GPU palette entry (16-255; 0-15 are Circle's console). Core 2
   sends the changed colours down the ring ahead of the cycle that shows
   them: the pixels change at that point of the line, as on the Kawari. (Up
   to 3.31 a line had one set of colours, the one in effect at its end, as
   in Kawari VICE. A program that sets red, green and blue in the border
   then got a whole line in a half-changed colour whenever the line ended
   between the writes: flickering lines in Lanternfall.) Changes outside the
   picture are sent together at its next visible cycle.
   Core 1 maps the 16 colours to entries. A colour gets an entry when a
   pixel uses it, so half-changed colours in the border need none; it
   reuses an entry that holds the same RGB, or takes one nobody needs.
   Core 0 uploads entries marked dirty. A frame with more than 240 distinct
   colours shows some wrong ones. */
#define PAL_FIRST 16u
#define PAL_CYC0 14u                      /* first and last raster cycle with picture pixels */
#define PAL_CYC1 61u
_Static_assert((PAL_CYC0 - 1) * 16 == DBUF_FIRST && (PAL_CYC1 - PAL_CYC0 + 1) * 16 == C64_FB_WIDTH, "picture columns");
volatile int rk_pal_exact = 1;            /* debug, /cia?palx=0: one map per line, as before */
uint32_t rk_pal_rgb[256];                 /* 0xRRGGBB per entry */
volatile uint32_t rk_pal_dirty[8];        /* entry bits for core 0 */
volatile uint32_t rk_pal_sent[8];         /* ... and back: sent to the GPU */
uint8_t rk_row_map[C64_FB_HEIGHT][16];    /* per line, for core 0's copy */
static uint32_t pal_seen = ~0u, pal_sent[16], pal_known;   /* core 2: what core 1 was told */
/* Core 1 from here. map: entry of each colour, 0 = none yet. */
typedef struct { uint16_t x; uint8_t map[16]; uint32_t rgb[16]; } rk_colours;
static rk_colours pal_seg[PAL_CYC1 - PAL_CYC0 + 2];     /* [0]: at the start of this line; then its changes */
static unsigned pal_segs = 1;
static uint32_t pal_frame, ent_frame[256];              /* the last picture that used an entry */
/* The GPU has a new colour only some time after core 1 took an entry for
   it. Until then (sent, and two pictures later) its pixels use the most
   similar entry that is ready: ent_sub. The entries start as a colour
   cube, so there always is one. Without this new colours flashed up in
   whatever the entry held before, mostly black. */
static uint8_t ent_wait[256], ent_sub[256];             /* wait: 2 to be sent, 1 sent */
static uint32_t ent_ready[256];
static unsigned pal_waiting;                            /* entries with ent_wait */
unsigned long long rk_pal_allocs;

static inline void ent_touch(unsigned e) { ent_frame[e] = pal_frame; }

static inline unsigned pal_distance(uint32_t a, uint32_t b)
{
    const int dr = (int)(a >> 16 & 255) - (int)(b >> 16 & 255), dg = (int)(a >> 8 & 255) - (int)(b >> 8 & 255), db = (int)(a & 255) - (int)(b & 255);
    return (unsigned)(2 * dr * dr + 4 * dg * dg + db * db);
}

/* The entry that holds this colour (while the GPU does not have it: its
   substitute), or 0. */
static uint8_t pal_find(uint32_t rgb)
{
    for (unsigned e = PAL_FIRST; e < 256; e++)
        if (rk_pal_rgb[e] == rgb) {
            ent_touch(e);
            if (!ent_wait[e]) return (uint8_t)e;
            ent_touch(ent_sub[e]);
            return ent_sub[e];
        }
    return 0;
}

static inline void pal_dirty(unsigned e) { __atomic_fetch_or(&rk_pal_dirty[e >> 5], 1u << (e & 31), __ATOMIC_RELEASE); }

static void pal_start(void)
{
    unsigned e = PAL_FIRST;
    for (unsigned r = 0; r < 6; r++) for (unsigned g = 0; g < 6; g++) for (unsigned b = 0; b < 6; b++) rk_pal_rgb[e++] = (r * 51) << 16 | (g * 51) << 8 | b * 51;
    for (unsigned g = 0; e < 256; g++) rk_pal_rgb[e++] = (g * 10 + 8) * 0x10101u;
    for (e = PAL_FIRST; e < 256; e++) { ent_wait[e] = 2; ent_sub[e] = (uint8_t)e; ent_frame[e] = pal_frame - 1000; pal_dirty(e); }
    pal_waiting = 256 - PAL_FIRST;
}

static __attribute__((noinline)) uint8_t pal_entry(uint32_t rgb)
{
    unsigned e = pal_find(rgb), take = PAL_FIRST, best = ~0u, sub = 0, near = ~0u;
    if (e) return (uint8_t)e;
    /* Of the entries nobody used for two seconds take the most similar one,
       else the one not used for the longest time. */
    for (e = PAL_FIRST; e < 256; e++) if (pal_frame - ent_frame[e] > pal_frame - ent_frame[take]) take = e;
    for (e = PAL_FIRST; e < 256; e++) {
        const unsigned d = pal_distance(rk_pal_rgb[e], rgb);
        if (d < best && pal_frame - ent_frame[e] >= 100) { best = d; take = e; }
    }
    for (e = PAL_FIRST; e < 256; e++) {
        const unsigned d = pal_distance(rk_pal_rgb[e], rgb);
        if (d < near && !ent_wait[e] && e != take) { near = d; sub = e; }
    }
    rk_pal_rgb[take] = rgb;
    if (!ent_wait[take]) pal_waiting++;
    ent_wait[take] = 2;
    ent_sub[take] = (uint8_t)(sub ? sub : take);
    ent_touch(take);
    ent_touch(ent_sub[take]);
    rk_pal_allocs++;
    pal_dirty(take);
    return ent_sub[take];
}

/* Once per picture: entries the GPU has by now. */
static void pal_ready(void)
{
    if (!pal_waiting) return;
    unsigned done = 0;
    for (unsigned w = 0; w < 8; w++) {
        const uint32_t sent = rk_pal_sent[w] ? __atomic_exchange_n(&rk_pal_sent[w], 0u, __ATOMIC_ACQUIRE) : 0;
        for (unsigned b = 0; b < 32; b++) {
            const unsigned e = w * 32 + b;
            /* taken again since: its new colour is still to be sent */
            if ((sent >> b & 1) && ent_wait[e] == 2 && !(rk_pal_dirty[w] >> b & 1)) { ent_wait[e] = 1; ent_ready[e] = pal_frame + 2; }
            else if (ent_wait[e] == 1 && (int32_t)(pal_frame - ent_ready[e]) >= 0) { ent_wait[e] = 0; pal_waiting--; done++; }
        }
    }
    if (done) for (unsigned k = 0; k < 16; k++) pal_seg[0].map[k] = pal_find(pal_seg[0].rgb[k]);
}

static void pal_change(const rk_pal *p)
{
    rk_colours *c = &pal_seg[pal_segs - 1];
    if (p->x > c->x && pal_segs < sizeof pal_seg / sizeof *pal_seg) {
        c[1] = c[0]; c++; pal_segs++;
        c->x = p->x;
    }
    for (unsigned i = 0; i < p->n; i++) {
        const unsigned k = p->c[i] >> 24 & 15;
        c->rgb[k] = p->c[i] & 0xffffff;
        c->map[k] = pal_find(c->rgb[k]);
    }
}

/* Entries for the colours this line's pixels use and that have none. */
static void pal_complete(const uint8_t *px)
{
    for (unsigned s = 0; s < pal_segs; s++) {
        rk_colours *c = &pal_seg[s];
        unsigned none = 0;
        for (unsigned k = 0; k < 16; k++) { none |= (unsigned)!c->map[k] << k; ent_frame[c->map[k]] = pal_frame; }
        if (!none) continue;
        const unsigned end = s + 1 < pal_segs ? pal_seg[s + 1].x : C64_FB_WIDTH;
        unsigned used = 0;
        for (unsigned x = c->x; x < end; x++) used |= 1u << (px[x] & 15);
        none &= used;
        for (unsigned k = 0; k < 16; k++) {
            if (!(none >> k & 1)) continue;
            c->map[k] = pal_entry(c->rgb[k]);
            for (unsigned t = s + 1; t < pal_segs && pal_seg[t].rgb[k] == c->rgb[k]; t++) pal_seg[t].map[k] = c->map[k];
        }
    }
}

/* The next line starts with the colours this one ended with. */
static inline void pal_next_line(void)
{
    if (pal_segs > 1) { pal_seg[0] = pal_seg[pal_segs - 1]; pal_seg[0].x = 0; pal_segs = 1; }
}
/* What the frame buffer holds, per line, as a 64-bit fingerprint of the
   pixels and the palette version: unchanged lines are not written again
   (frame-buffer writes slow core 2's RAD accesses). A fingerprint, not a
   copy of the screen: a 208 KB copy churned the L2 cache core 2 shares,
   and the Bitfire readtest failed (1.93). */
static uint64_t fb_shown_fp[C64_FB_HEIGHT];
unsigned long long rk_fb_skipped;
volatile int rk_fb_invalidate;
unsigned long long rk_pal_changes;
static int inline_mode;          /* no core 1: core 0 replays each record itself */
static inline void replay(const rk_slot *p);
#ifdef RK_PALTEST
static void pt_note(void);
#endif

/* Core 1, inside long work (a line written to HDMI): honour core 2's bus
   pause at once, as between records. Core 2 waits only ~2 us for the
   acknowledgement before a timed bus access. */
unsigned long long rk_fb_yields;
static inline void quiet_point(void)
{
    if (!rk_bus_quiet) return;
#ifdef __aarch64__
    __asm__ volatile("dsb sy" ::: "memory");
#endif
    rk_bus_ack_s.v = 1;
    while (rk_bus_quiet) {
#ifdef __aarch64__
        __asm__ volatile("yield");
#endif
    }
    rk_bus_ack_s.v = 0;
    rk_fb_yields++;
}

int rk_mc_core1_drawing(void) { return !inline_mode; }

void rk_mc_set_inline(int on)
{
    inline_mode = on;
    atomic_store_explicit(&tail_a.v, head, memory_order_release);
    atomic_store_explicit(&head_a.v, head, memory_order_release);
    tail_seen = head;
}

static inline void slot_commit(void)
{
    if (inline_mode) {
        /* serial-bus mode pauses drawing (as in the one-core build) */
        if (kawari_draw_enabled || (ring[head & RK_MASK].kind != K_CYCLE && ring[head & RK_MASK].kind != K_CYC_S))
            replay(&ring[head & RK_MASK]);
        head++;
        tail_seen = head;
        /* keep both ends current so core 1 can take over at any time */
        atomic_store_explicit(&tail_a.v, head, memory_order_relaxed);
        atomic_store_explicit(&head_a.v, head, memory_order_relaxed);
        return;
    }
    head++;
    if ((head & 15) == 0) publish_head();
}

void rk_mc_wait_idle(void)
{
    if (inline_mode) return;
    rk_bus_quiet = 0;   /* core 1 may be held paused (kernel quiet_hold) */
    publish_head();
    while (atomic_load_explicit(&tail_a.v, memory_order_acquire) != head) {
    }
    tail_seen = head;
}

static inline void merge_collisions(void)
{
    if (atomic_load_explicit(&coll_a.v, memory_order_relaxed)) {
        uint32_t c = atomic_exchange_explicit(&coll_a.v, 0, memory_order_acquire);
        vicii.sprite_sprite_collisions |= c & 0xff;
        vicii.sprite_background_collisions |= (c >> 8) & 0xff;
    }
}

void rk_mc_sync_collisions(void)
{
    rk_mc_wait_idle();
    merge_collisions();
}

void rk_mc_init(void)
{
    /* Core 1 is not running yet. */
    memcpy(&rk_vd, &vicii, sizeof rk_vd);
    rk_shadow_draw_cycle_init();
    head = tail_seen = 0;
    atomic_store(&head_a.v, 0);
    atomic_store(&tail_a.v, 0);
    atomic_store(&coll_a.v, 0);
    prev_flags = 0;
    dmli0 = 0;
    rk_rec_dirty = 1;
    x_valid = 0;
}

extern int rk_vprof_on;
unsigned long long rk_mprof[4];   /* debug: sprite-x, sprite data+vb/cb, cycle record, tail */
#define MP(i) do { if (rk_vprof_on) { const unsigned long long _n = rk_pcc(); rk_mprof[i] += _n - mp_t; mp_t = _n; } } while (0)
static __attribute__((noinline)) void pal_send(unsigned x)
{
    pal_seen = c64_palette_serial;
    rk_pal_changes++;
    rk_slot *p = NULL;
    for (unsigned i = 0; i < 16; i++) {
        const uint32_t rgb = c64_palette_rgb[i] & 0xffffff;
        if (pal_known && rgb == pal_sent[i]) continue;
        pal_sent[i] = rgb;
        if (!p) { p = slot_alloc(); p->pl.kind = K_PAL; p->pl.x = (uint16_t)x; p->pl.n = 0; }
        p->pl.c[p->pl.n++] = i << 24 | rgb;
        if (p->pl.n == PAL_CH) { slot_commit(); p = NULL; }
    }
    if (p) slot_commit();
    pal_known = 1;
}

void rk_mc_cycle(void)
{
    int s;
    unsigned long long mp_t = rk_vprof_on ? rk_pcc() : 0;

#ifdef RK_PALTEST
    pt_note();
#endif
    if (__builtin_expect(c64_palette_serial != pal_seen, 0) && vicii.raster_cycle - PAL_CYC0 <= PAL_CYC1 - PAL_CYC0
        && rk_pal_exact && c64_fb_row(vicii.raster_line, c64_ntsc) >= 0)
        pal_send((vicii.raster_cycle - PAL_CYC0) * 16);

    /* sprite X positions (drawing copies them every cycle) */
    if (rk_sprx_dirty || !x_valid) {
        rk_sprx_dirty = 0;
        rk_slot *p = slot_alloc();
        p->sx.kind = K_SPRX;
        for (s = 0; s < 8; s++) { last_x[s] = vicii.sprite[s].x; p->sx.x[s] = (uint16_t)last_x[s]; }
        x_valid = 1;
        slot_commit();
    }
    MP(0);

    /* sprite shift data, read by drawing on the cycle after the DMA cycle */
    if (cycle_is_sprite_dma1_dma2(prev_flags)) {
        rk_slot *p = slot_alloc();
        s = cycle_get_sprite_num(prev_flags);
        p->sd.kind = K_SPRDATA;
        p->sd.s = (uint8_t)s;
        p->sd.data = vicii.sprite[s].data;
        p->sd.p0 = vicii.sprite[s].plane0;
        p->sd.p1 = vicii.sprite[s].plane1;
        p->sd.p2 = vicii.sprite[s].plane2;
        slot_commit();
    }

    /* video matrix / colour bytes the drawing code takes this cycle
       (mirrors draw_graphics8's dmli handling exactly) */
    uint8_t vb = 0, cb = 0;
    if (cycle_is_visible(prev_flags) && vicii.vborder == 0) {
        if (!vicii.idle_state) {
            vb = vicii.vbuf[dmli0];
            cb = vicii.cbuf[dmli0];
            dmli0++;
        }
    } else {
        dmli0 = 0;
    }
    MP(1);

    static uint8_t last_hrc, last_hblink;
    const uint8_t hrc = (uint8_t)vicii.hires_rc, hblink = (uint8_t)vicii.hires_blink_ctr;
    const int full = rk_rec_dirty | (hrc != last_hrc) | (hblink != last_hblink) | (vicii.raster_cycle == 0);
    if (__builtin_expect(rk_cev_n > (full ? 0 : CEV_INLINE), 0)) {
        rk_slot *q = slot_alloc();
        q->cv.kind = K_CEV;
        q->cv.n = (uint8_t)rk_cev_n;
        memcpy(q->cv.e, rk_cev, sizeof q->cv.e);
        rk_cev_n = 0;
        slot_commit();
    }

    rk_slot *p = slot_alloc();
    rk_cyc *c = &p->c;
    /* Full record after a register write or hires fetch, when the hires
       row/blink counters move, and once per line regardless. */
    c->kind = full ? K_CYCLE : K_CYC_S;
    c->raster_cycle = (uint8_t)vicii.raster_cycle;
    c->raster_line = (uint16_t)vicii.raster_line;
    c->flags = (uint8_t)((vicii.main_border ? 1 : 0) | (vicii.vborder ? 2 : 0)
                         | (vicii.idle_state ? 4 : 0) | (vicii.hires_enabled ? 8 : 0) | rk_cev_n << 4);
    if (rk_cev_n) { memcpy(CYC_CEV(c), rk_cev, 12); rk_cev_n = 0; }
    c->gbuf = vicii.gbuf;
    c->vbuf = vb;
    c->cbuf = cb;
    c->cycle_flags = vicii.cycle_flags;
    c->sdb = (uint8_t)vicii.sprite_display_bits;
    c->lcr = vicii.last_color_reg;
    c->lcv = vicii.last_color_value;
    if (full) {
    rk_rec_dirty = 0; last_hrc = hrc; last_hblink = hblink;
    c->r11 = vicii.regs[0x11];
    c->r16 = vicii.regs[0x16];
    c->r1b = vicii.regs[0x1b];
    c->r1c = vicii.regs[0x1c];
    c->r1d = vicii.regs[0x1d];
    c->hpd[0] = vicii.hires_pixel_data[0];
    c->hpd[1] = vicii.hires_pixel_data[1];
    c->hcd[0] = vicii.hires_color_data[0];
    c->hcd[1] = vicii.hires_color_data[1];
    c->hcur[0] = vicii.hires_cursor[0];
    c->hcur[1] = vicii.hires_cursor[1];
    c->hmode = vicii.hires_mode;
    c->hcbase = vicii.hires_color_base;
    c->hrc = hrc;
    c->hblink = hblink;
    }
    slot_commit();
    MP(2);

    /* the drawing code consumes the colour register write (update_cregs) */
    vicii.last_color_reg = 0xff;
    prev_flags = vicii.cycle_flags;

    /* collision IRQs enabled: stay in lockstep so they fire on time.
       Not while the kernel says a serial transfer is running: waiting for
       core 1 to draw the whole line costs core 2 30-60 us per line, longer
       than a KERNAL serial bit (Puffy's Saga hung loading). Collisions are
       then merged up to a line late. */
    if (vicii.regs[0x1a] & 0x06) {
        if (!rk_mc_loose) rk_mc_wait_idle();
        else rk_mc_loose_lines++;
    }
    merge_collisions();
    MP(3);
}

void rk_mc_line_end(unsigned line)
{
    rk_slot *p;
    if (!rk_pal_exact && c64_palette_serial != pal_seen) pal_send(0);
    p = slot_alloc();
    p->ln.kind = K_LINE;
    p->ln.line = (uint16_t)line;
    slot_commit();
}

/* ---------------- core 1 ---------------- */

/* Core 1 time profile (generic timer ticks, 19.2 MHz): [0] cycle records,
   [1] line fingerprint, [2] line written to HDMI, [3] other records,
   [4] paused for core 2's bus access, [5] idle. */
unsigned long long rk_c1prof[6];
static inline unsigned long long c1_now(void)
{
#ifdef __aarch64__
    unsigned long long v; __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(v)); return v;
#else
    return 0;
#endif
}
static unsigned long long c1_t;   /* core 1: start of the current piece of work */

/* ---- Drawing capture (2.05) ----
   The kernel arms a capture (/capture); at the next line in the vertical
   blank the replaying core saves the drawing state below, then copies
   every record it replays, and stores a hash of every line it finishes.
   The PC replay tool (tools/draw-replay) replays the same records through
   other builds of the drawing code and checks them against the hashes.
   Blob layout (little-endian): RK_CAP_HDR header, slots x 32 bytes,
   lines x 8-byte hash. Header offsets are listed in tools/draw-replay. */
#define RK_CAP_HDR 512
rk_slot *rk_cap_slots;
uint64_t *rk_cap_hash;
uint32_t rk_cap_max_slots, rk_cap_max_lines;
uint32_t rk_cap_nslots, rk_cap_nlines;
volatile int rk_cap_state;          /* 0 idle, 1 armed, 2 recording, 3 done */
uint8_t rk_cap_hdr[RK_CAP_HDR] __attribute__((aligned(8)));
extern void rk_draw_state_get(uint8_t *cr, uint8_t *lcr, uint8_t *lcv, unsigned *cfp);
extern uint8_t vicii_extended_palette(int palette, int entry);
extern int extra_regs_activated;
extern uint8_t vicii_sprite_enh(void);

static inline void put32(uint8_t *d, uint32_t v) { memcpy(d, &v, 4); }

static void cap_start(void)
{
    uint8_t *h = rk_cap_hdr;
    unsigned cfp;
    memset(h, 0, RK_CAP_HDR);
    memcpy(h, "RKCAP001", 8);
    put32(h + 8, RK_CAP_HDR);
    put32(h + 12, sizeof(rk_slot));
    memcpy(h + 32, rk_vd.regs, 64);
    rk_draw_state_get(h + 96, h + 144, h + 145, &cfp);   /* cregs: 0x2f bytes */
    h[146] = (uint8_t)rk_vd.color_latency;
    h[147] = (uint8_t)extra_regs_activated;
    put32(h + 148, cfp);
    for (int p = 0; p < 8; p++)
        for (int e = 0; e < 4; e++) h[152 + p * 4 + e] = vicii_extended_palette(p, e);
    memcpy(h + 184, pal_seg[pal_segs - 1].map, 16);
    for (int s = 0; s < 8; s++) {
        put32(h + 200 + 4 * s, (uint32_t)rk_vd.sprite[s].x);
        put32(h + 232 + 4 * s, rk_vd.sprite[s].data);
        put32(h + 264 + 4 * s, rk_vd.sprite[s].plane0);
        put32(h + 296 + 4 * s, rk_vd.sprite[s].plane1);
        put32(h + 328 + 4 * s, rk_vd.sprite[s].plane2);
    }
    h[360] = vicii_sprite_enh();
    rk_cap_nslots = rk_cap_nlines = 0;
    rk_cap_state = 2;
}

static void cap_finish(void)
{
    put32(rk_cap_hdr + 16, rk_cap_nslots);
    put32(rk_cap_hdr + 20, rk_cap_nlines);
    __atomic_store_n(&rk_cap_state, 3, __ATOMIC_RELEASE);
}

static inline uint64_t line_hash(const uint8_t *src)
{
    uint64_t fp = 0xcbf29ce484222325ull;
    const uint64_t *w = (const uint64_t *)src;
    for (unsigned i = 0; i < C64_FB_WIDTH / 8; i++) fp = (fp ^ w[i]) * 0x100000001b3ull;
    return fp;
}

#ifdef RK_PALTEST
/* PC test: core 2 notes the colours of every cycle; core 1 compares every
   pixel it sent to HDMI with the colour in effect at its cycle. */
#include <stdio.h>
#include <stdlib.h>
static uint32_t pt_rgb[312][64][16];
static unsigned char pt_fb[C64_FB_HEIGHT * 2][C64_FB_WIDTH];
static unsigned long long pt_sub; static unsigned pt_far;
static unsigned long long pt_px, pt_bad, pt_lines, pt_bad_lines, pt_split;
static void pt_note(void)
{
    if (!vicii.raster_cycle && vicii.raster_line == 100)       /* stands in for core 0 */
        for (unsigned w = 0; w < 8; w++) __atomic_fetch_or(&rk_pal_sent[w], __atomic_exchange_n(&rk_pal_dirty[w], 0u, __ATOMIC_ACQ_REL), __ATOMIC_RELEASE);
    if (vicii.raster_line < 312 && vicii.raster_cycle < 64) memcpy(pt_rgb[vicii.raster_line][vicii.raster_cycle], c64_palette_rgb, 64);
}
static void pt_check(unsigned line, unsigned y)
{
    unsigned bad = 0;
    for (unsigned x = 0; x < C64_FB_WIDTH; x++) {
        const uint32_t want = pt_rgb[line][PAL_CYC0 + x / 16][c64_framebuffer[y][x] & 15] & 0xffffff;
        for (unsigned k = 0; k < 2; k++) {
            const uint32_t got = rk_pal_rgb[pt_fb[y * 2 + k][x]];
            if (got == want || pal_frame < 6) continue;
            const uint8_t e = pt_fb[y * 2 + k][x];
            unsigned sub = 0;
            for (unsigned w = PAL_FIRST; w < 256 && !sub; w++) sub = ent_wait[w] && rk_pal_rgb[w] == want && ent_sub[w] == e && !ent_wait[e];
            if (sub) { pt_sub++; if (pal_distance(got, want) > pt_far) pt_far = pal_distance(got, want); } else bad++;
        }
    }
    pt_px += 2 * C64_FB_WIDTH; pt_bad += bad; pt_lines++; pt_bad_lines += bad != 0; pt_split += pal_segs > 1;
}
static void pt_end(void)
{
    printf("paltest: %llu pixels, %llu wrong; %llu lines, %llu with wrong pixels, %llu with a change inside; %llu entries taken\n",
           pt_px, pt_bad, pt_lines, pt_bad_lines, pt_split, rk_pal_allocs);
    printf("paltest: %llu pixels in a similar colour for a moment, largest distance %u (black to white is 455175)\n", pt_sub, pt_far);
}
static __attribute__((constructor)) void pt_start(void)
{
    if (getenv("PALX")) rk_pal_exact = atoi(getenv("PALX"));
    rk_fb_base = pt_fb[0]; rk_fb_pitch = C64_FB_WIDTH; rk_fb_skip = 0; rk_fb_direct = 1;
    atexit(pt_end);
}
#endif

/* A line is complete: into the picture, and out to HDMI. */
#ifdef RK_PALTEST
#define PT_CHECK pt_check(line, y)
#else
#define PT_CHECK (void)0
#endif
static inline void line_done(unsigned line)
{
    if (__builtin_expect(rk_cap_state == 1, 0) && line >= C64_NTSC_LAST + 1 && line < C64_FB_FIRST_LINE) cap_start();
    const int row = c64_fb_row(line, c64_ntsc);
    if (!line) {
        if (!pal_frame) pal_start();
        pal_frame++;
        pal_ready();
    }
    if (row >= 0) {
        const unsigned y = (unsigned)row;
        memcpy(c64_framebuffer[y], &rk_vd.dbuf[DBUF_FIRST], C64_FB_WIDTH);
        /* one map per line for core 0 and the streams: that of the middle */
        pal_complete(c64_framebuffer[y]);
        unsigned mid = 0;
        while (mid + 1 < pal_segs && pal_seg[mid + 1].x <= C64_FB_WIDTH / 2) mid++;
        memcpy(rk_row_map[y], pal_seg[mid].map, 16);
        if (__builtin_expect(rk_cap_state == 2, 0)) {
            if (rk_cap_nlines < rk_cap_max_lines) rk_cap_hash[rk_cap_nlines++] = line_hash(c64_framebuffer[y]);
            else cap_finish();
        }
        if (rk_fb_direct) {
            /* Real-time output: the finished line goes straight to the
               (8-bit, write-combined) HDMI frame buffer, doubled,
               unless it is unchanged since the last frame. */
            const uint8_t *src = c64_framebuffer[y];
            if (rk_fb_invalidate) {
                rk_fb_invalidate = 0;
                memset(fb_shown_fp, 0, sizeof fb_shown_fp);
            }
            {
                const uint64_t *w = (const uint64_t *)src;
                /* pixels and this line's colour map (not a change
                   counter: a split that repeats every frame then
                   leaves its lines unchanged) */
                uint64_t m0, m1;
                memcpy(&m0, pal_seg[0].map, 8); memcpy(&m1, pal_seg[0].map + 8, 8);
                uint64_t fp = ((0x9e3779b97f4a7c15ull ^ m0) * 0x100000001b3ull ^ m1) * 0x100000001b3ull;
                for (unsigned i = 0; i < C64_FB_WIDTH / 8; i++)
                    fp = (fp ^ w[i]) * 0x100000001b3ull;
                for (unsigned i = 1; i < pal_segs; i++) {
                    memcpy(&m0, pal_seg[i].map, 8); memcpy(&m1, pal_seg[i].map + 8, 8);
                    fp = (((fp ^ pal_seg[i].x) * 0x100000001b3ull ^ m0) * 0x100000001b3ull ^ m1) * 0x100000001b3ull;
                }
                fp |= 1;                       /* never 0 (0 = invalid) */
                const unsigned long long tf = c1_now(); rk_c1prof[1] += tf - c1_t; c1_t = tf;
                if (fb_shown_fp[y] == fp) { rk_fb_skipped++; PT_CHECK; return; }
                fb_shown_fp[y] = fp;
            }
            const int at = row - rk_fb_skip;
            if (rk_fb_single && (at < 0 || at >= (int)rk_fb_single)) return;
            uint64_t *r1 = (uint64_t *)(rk_fb_base + (rk_fb_single ? at : 2 * at) * rk_fb_pitch);
            uint64_t *r2 = rk_fb_single ? r1 : (uint64_t *)((unsigned char *)r1 + rk_fb_pitch);
            const uint8_t *map = pal_seg[0].map;
            unsigned seg = 1, next = pal_segs > 1 ? pal_seg[1].x : C64_FB_WIDTH;
            for (unsigned x = 0; x < C64_FB_WIDTH; x += 8) {
                if (x == next) { map = pal_seg[seg++].map; next = seg < pal_segs ? pal_seg[seg].x : C64_FB_WIDTH; }
                if ((x & 63) == 0) quiet_point();
                uint64_t v = 0;
                for (unsigned k = 0; k < 8; k++) v |= (uint64_t)map[src[x + k] & 15] << (8 * k);
                r1[x / 8] = v; if (r2 != r1) r2[x / 8] = v;
            }
            rk_fb_lines++;
            PT_CHECK;
            { const unsigned long long tw = c1_now(); rk_c1prof[2] += tw - c1_t; c1_t = tw; }
        }
    }
}

static inline void replay(const rk_slot *p)
{
    if (__builtin_expect(rk_cap_state == 2, 0)) {
        if (rk_cap_nslots < rk_cap_max_slots) rk_cap_slots[rk_cap_nslots++] = *p;
        else cap_finish();
    }
    switch (p->kind) {
    case K_CYCLE:
    case K_CYC_S: {
        const rk_cyc *c = &p->c;
        if (c->kind == K_CYCLE) {
            rk_vd.regs[0x11] = c->r11;
            rk_vd.regs[0x16] = c->r16;
            rk_vd.regs[0x1b] = c->r1b;
            rk_vd.regs[0x1c] = c->r1c;
            rk_vd.regs[0x1d] = c->r1d;
            rk_vd.hires_pixel_data[0] = c->hpd[0];
            rk_vd.hires_pixel_data[1] = c->hpd[1];
            rk_vd.hires_color_data[0] = c->hcd[0];
            rk_vd.hires_color_data[1] = c->hcd[1];
            rk_vd.hires_cursor[0] = c->hcur[0];
            rk_vd.hires_cursor[1] = c->hcur[1];
            rk_vd.hires_mode = c->hmode;
            rk_vd.hires_color_base = c->hcbase;
            rk_vd.hires_rc = c->hrc;
            rk_vd.hires_blink_ctr = c->hblink;
        }
        if (c->flags >> 4) { rk_cev_dn = c->flags >> 4; memcpy(rk_cev_d, CYC_CEV(c), 12); }
        rk_vd.raster_cycle = c->raster_cycle;
        rk_vd.raster_line = c->raster_line;
        rk_vd.cycle_flags = c->cycle_flags;
        rk_vd.main_border = c->flags & 1;
        rk_vd.vborder = (c->flags >> 1) & 1;
        rk_vd.idle_state = (c->flags >> 2) & 1;
        rk_vd.hires_enabled = (c->flags >> 3) & 1;
        rk_vd.gbuf = c->gbuf;
        rk_draw_vbuf = c->vbuf;
        rk_draw_cbuf = c->cbuf;
        rk_vd.sprite_display_bits = c->sdb;
        rk_vd.last_color_reg = c->lcr;
        rk_vd.last_color_value = c->lcv;
        rk_shadow_draw_cycle();
        if (rk_vd.sprite_sprite_collisions | rk_vd.sprite_background_collisions) {
            atomic_fetch_or_explicit(&coll_a.v,
                (rk_vd.sprite_sprite_collisions & 0xff) | ((rk_vd.sprite_background_collisions & 0xff) << 8),
                memory_order_release);
            rk_vd.sprite_sprite_collisions = 0;
            rk_vd.sprite_background_collisions = 0;
        }
        break;
    }
    case K_PAL:
        pal_change(&p->pl);
        break;
    case K_CEV:
        rk_cev_dn = p->cv.n;
        memcpy(rk_cev_d, p->cv.e, sizeof rk_cev_d);
        break;
    case K_SPRX:
        for (int s = 0; s < 8; s++) rk_vd.sprite[s].x = p->sx.x[s];
        break;
    case K_SPRDATA: {
        const int s = p->sd.s & 7;
        rk_vd.sprite[s].data = p->sd.data;
        rk_vd.sprite[s].plane0 = p->sd.p0;
        rk_vd.sprite[s].plane1 = p->sd.p1;
        rk_vd.sprite[s].plane2 = p->sd.p2;
        break;
    }
    case K_LINE:
        line_done(p->ln.line);
        pal_next_line();
        break;
    default:
        break;
    }
}

void rk_mc_core1_run(volatile int *stop)
{
    uint32_t t = atomic_load_explicit(&tail_a.v, memory_order_acquire);
    uint32_t h = t;
    c1_t = c1_now();
#ifdef __aarch64__
    {   /* this core's cycle counter, for the stage profile */
        unsigned long long r; __asm__ volatile("mrs %0, pmcr_el0" : "=r"(r));
        __asm__ volatile("msr pmcr_el0, %0" :: "r"(r | 1));
        __asm__ volatile("msr pmcntenset_el0, %0" :: "r"(1ull << 31));
    }
#endif
    while (!*stop) {
        if (t == h) {
            atomic_store_explicit(&tail_a.v, t, memory_order_release);
            h = atomic_load_explicit(&head_a.v, memory_order_acquire);
            if (t == h) {
                rk_bus_ack_s.v = 1;        /* idle: no memory traffic */
#ifdef __aarch64__
                /* nothing to draw: sleep until core 0 publishes (sev).
                   A sev sent since the load above makes wfe return at once. */
                __asm__ volatile("wfe" ::: "memory");
#endif
                { const unsigned long long ti = c1_now(); rk_c1prof[5] += ti - c1_t; c1_t = ti; }
                continue;
            }
        }
        if (rk_bus_quiet) {
            /* drain our writes, tell core 0, wait without touching memory */
#ifdef __aarch64__
            __asm__ volatile("dsb sy" ::: "memory");
#endif
            rk_bus_ack_s.v = 1;
            while (rk_bus_quiet) {
#ifdef __aarch64__
                __asm__ volatile("yield");
#endif
            }
            rk_bus_ack_s.v = 0;
            { const unsigned long long tq = c1_now(); rk_c1prof[4] += tq - c1_t; c1_t = tq; }
        } else if (rk_bus_ack_s.v) {
            rk_bus_ack_s.v = 0;            /* leaving idle */
        }
        {
            const rk_slot *s = &ring[t & RK_MASK];
            const int cyc = s->kind == K_CYCLE || s->kind == K_CYC_S;
            replay(s);
            const unsigned long long tr = c1_now(); rk_c1prof[cyc ? 0 : 3] += tr - c1_t; c1_t = tr;
        }
        t++;
        /* Free slots every 8 records: when the ring is full, core 2 waits
           for this, and every 64 (about a raster line) made each wait
           15-25 us, too long in serial-bus mode. */
        if ((t & 7) == 0) atomic_store_explicit(&tail_a.v, t, memory_order_release);
    }
    atomic_store_explicit(&tail_a.v, t, memory_order_release);
}

#endif /* RK_MC */
