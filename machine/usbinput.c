/* SPDX-License-Identifier: GPL-2.0-or-later
 * See usbinput.h. Keys follow the labels of a US keyboard, like VICE's
 * symbolic layout. */
#include "usbinput.h"
#include <string.h>

#define LOAD(x) __atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define STORE(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELEASE)

struct usbin_stats usbin_stats;
uint8_t usbin_active;

/* ---- shared between the cores ---- */
static uint64_t sh_matrix;
static uint8_t sh_joy[2], sh_buttons, sh_present;
static uint64_t api_keys;                  /* from the REST API */
static uint8_t api_joy[2];
static uint8_t set_mouse = 1, set_speed = 1, set_keypad;
static unsigned sh_events, sh_restore;
static int sh_wheel;
static int32_t sh_x, sh_y;                 /* where the mouse is, 1/16 units; y up */

static void update_active(void)
{
    /* Stays on once something was used: a release must reach the C64 too. */
    if (LOAD(sh_matrix) || LOAD(sh_joy[0]) || LOAD(sh_joy[1]) || LOAD(sh_present) || LOAD(sh_restore) || LOAD(sh_events)) STORE(usbin_active, 1);
}

/* ---- keyboard ---- */

/* C64 key: column * 8 + row bit, as in the matrix. */
enum {
    K_DEL = 0, K_RET, K_RIGHT, K_F7, K_F1, K_F3, K_F5, K_DOWN,
    K_3, K_W, K_A, K_4, K_Z, K_S, K_E, K_LSHIFT,
    K_5, K_R, K_D, K_6, K_C, K_F, K_T, K_X,
    K_7, K_Y, K_G, K_8, K_B, K_H, K_U, K_V,
    K_9, K_I, K_J, K_0, K_M, K_K, K_O, K_N,
    K_PLUS, K_P, K_L, K_MINUS, K_DOT, K_COLON, K_AT, K_COMMA,
    K_POUND, K_STAR, K_SEMI, K_HOME, K_RSHIFT, K_EQUAL, K_UP, K_SLASH,
    K_1, K_LEFT, K_CTRL, K_2, K_SPACE, K_CBM, K_Q, K_STOP,
};
#define F_ON 0x40                          /* with SHIFT, whatever the PC's SHIFT does */
#define F_OFF 0x80                         /* without SHIFT */
#define F_CBM 0xc0                         /* with C= and without SHIFT */
#define NONE 0xff                          /* C= and STOP together: not needed */
/* Not in the matrix. */
enum { X_NONE, X_RESTORE, X_MENU, X_FREEZE, X_CAPS };

/* usage 0x04-0x38: without and with the PC's SHIFT */
static const uint8_t keys_main[][2] = {
#define L(k) { k, k }
    L(K_A), L(K_B), L(K_C), L(K_D), L(K_E), L(K_F), L(K_G), L(K_H), L(K_I), L(K_J), L(K_K), L(K_L), L(K_M),
    L(K_N), L(K_O), L(K_P), L(K_Q), L(K_R), L(K_S), L(K_T), L(K_U), L(K_V), L(K_W), L(K_X), L(K_Y), L(K_Z),
    L(K_1), { K_2, K_AT | F_OFF }, L(K_3), L(K_4), L(K_5), { K_6, K_UP | F_OFF }, { K_7, K_6 }, { K_8, K_STAR | F_OFF },
    { K_9, K_8 }, { K_0, K_9 },
    L(K_RET), L(K_STOP), L(K_DEL), L(K_CTRL), L(K_SPACE),
    { K_MINUS, K_AT | F_CBM },             /* - _ */
    { K_EQUAL, K_PLUS | F_OFF },           /* = + */
    { K_COLON | F_ON, K_COLON | F_ON },    /* [ { */
    { K_SEMI | F_ON, K_SEMI | F_ON },      /* ] } */
    { K_POUND, K_MINUS | F_ON },           /* \ | */
    { K_POUND, K_POUND },                  /* extra key of other layouts */
    { K_SEMI, K_COLON | F_OFF },           /* ; : */
    { K_7 | F_ON, K_2 | F_ON },            /* ' " */
    { K_LEFT, K_UP | F_ON },               /* ` ~ (pi) */
    L(K_COMMA), L(K_DOT), L(K_SLASH),
#undef L
};
/* number pad, usage 0x54-0x63 */
static const uint8_t keys_pad[] = {
    K_SLASH | F_OFF, K_STAR | F_OFF, K_MINUS | F_OFF, K_PLUS | F_OFF, K_RET | F_OFF, K_1 | F_OFF, K_2 | F_OFF, K_3 | F_OFF,
    K_4 | F_OFF, K_5 | F_OFF, K_6 | F_OFF, K_7 | F_OFF, K_8 | F_OFF, K_9 | F_OFF, K_0 | F_OFF, K_DOT | F_OFF,
};
/* the same as a joystick: 8 4 6 2 and the corners; 5, 0 and ENTER fire */
static const uint8_t pad_joy[16] = { 0, 0, 0, 0, 0x10, 0x06, 0x02, 0x0a, 0x04, 0x10, 0x08, 0x05, 0x01, 0x09, 0x10, 0 };

/* What a key does is fixed when it goes down: letting go of SHIFT first
   must not turn a held * into an 8. */
struct held { uint8_t usage, code, extra, joy; };
static struct held held[USBIN_KEYBOARDS][6];
static uint8_t mods_of[USBIN_KEYBOARDS], caps;

static struct held key_down(uint8_t u, int shift)
{
    struct held h = { u, NONE, X_NONE, 0 };
    if (u >= 0x04 && u < 0x04 + sizeof keys_main / 2) h.code = keys_main[u - 4][shift];
    else if (u >= 0x3a && u <= 0x41) {     /* F1-F8 */
        static const uint8_t f[4] = { K_F1, K_F3, K_F5, K_F7 };
        h.code = f[(u - 0x3a) >> 1];
        if ((u - 0x3a) & 1) h.code |= F_ON;
    }
    else if (u >= 0x54 && u <= 0x63) {
        if (LOAD(set_keypad) && pad_joy[u - 0x54]) h.joy = pad_joy[u - 0x54];
        else h.code = keys_pad[u - 0x54];
    }
    else switch (u) {
    case 0x39: h.extra = X_CAPS; break;
    case 0x44: h.extra = X_FREEZE; break;  /* F11 */
    case 0x45: h.extra = X_MENU; break;    /* F12 */
    case 0x49: h.code = K_DEL | F_ON; break;     /* Insert */
    case 0x4a: h.code = K_HOME; break;
    case 0x4b: h.extra = X_RESTORE; break; /* Page Up */
    case 0x4c: h.code = K_DEL; break;
    case 0x4d: h.code = K_HOME | F_ON; break;    /* End: CLR */
    case 0x4f: h.code = K_RIGHT | F_OFF; break;
    case 0x50: h.code = K_RIGHT | F_ON; break;
    case 0x51: h.code = K_DOWN | F_OFF; break;
    case 0x52: h.code = K_DOWN | F_ON; break;
    }
    return h;
}

static void rebuild(void)
{
    uint64_t m = 0;
    unsigned joy = 0, mods = 0;
    int on = 0, off = 0;
#define KEY(k) (m |= 1ull << (k))
    for (unsigned d = 0; d < USBIN_KEYBOARDS; d++) {
        mods |= mods_of[d];
        for (unsigned i = 0; i < 6; i++) {
            const struct held *h = &held[d][i];
            if (!h->usage) continue;
            joy |= h->joy;
            if (h->code == NONE) continue;
            KEY(h->code & 0x3f);
            switch (h->code & 0xc0) {
            case F_ON: on = 1; break;
            case F_OFF: off = 1; break;
            case F_CBM: off = 1; KEY(K_CBM); break;
            }
        }
    }
    if (mods & 0x55) KEY(K_CBM);           /* either Ctrl or Alt */
    if (on) { if (!(mods & 0x22)) KEY(K_LSHIFT); }
    if (on || !off) {
        if ((mods & 0x02) || caps) KEY(K_LSHIFT);
        if (mods & 0x20) KEY(K_RSHIFT);
    }
#undef KEY
    STORE(sh_matrix, m | api_keys);
    const int port = LOAD(set_keypad);
    STORE(sh_joy[0], (uint8_t)((port == 1 ? joy : 0) | api_joy[0]));
    STORE(sh_joy[1], (uint8_t)((port == 2 ? joy : 0) | api_joy[1]));
    update_active();
}

void usbin_key_report(unsigned dev, uint8_t mods, const uint8_t keys[6])
{
    if (dev >= USBIN_KEYBOARDS) return;
    usbin_stats.key_reports++;
    if (keys[0] == 1) return;              /* more keys than it can tell apart */
    struct held now[6];
    memset(now, 0, sizeof now);
    for (unsigned i = 0; i < 6; i++) {
        const uint8_t u = keys[i];
        if (u < 4) continue;
        int known = 0;
        for (unsigned j = 0; j < 6; j++) if (held[dev][j].usage == u) { now[i] = held[dev][j]; known = 1; }
        if (known) continue;
        now[i] = key_down(u, (mods & 0x22) != 0);
        switch (now[i].extra) {
        case X_CAPS: caps ^= 1; break;
        case X_RESTORE: __atomic_fetch_add(&sh_restore, 1, __ATOMIC_ACQ_REL); break;
        case X_MENU: __atomic_fetch_or(&sh_events, USBIN_MENU, __ATOMIC_ACQ_REL); break;
        case X_FREEZE: __atomic_fetch_or(&sh_events, USBIN_FREEZE, __ATOMIC_ACQ_REL); break;
        }
    }
    memcpy(held[dev], now, sizeof now);
    mods_of[dev] = mods;
    rebuild();
}

void usbin_api_hold(uint64_t keys, unsigned joy1, unsigned joy2)
{
    api_keys = keys; api_joy[0] = (uint8_t)(joy1 & 0x7f); api_joy[1] = (uint8_t)(joy2 & 0x7f);
    rebuild();
}
void usbin_api_restore(void) { __atomic_fetch_add(&sh_restore, 1, __ATOMIC_ACQ_REL); update_active(); }

void usbin_release_all(void)
{
    memset(held, 0, sizeof held);
    memset(mods_of, 0, sizeof mods_of);
    STORE(sh_buttons, 0);
    rebuild();
}

/* ---- mouse ---- */

void usbin_mouse_present(int on)
{
    STORE(sh_present, (uint8_t)(on != 0));
    if (!on) STORE(sh_buttons, 0);
    update_active();
}
void usbin_mouse_report(unsigned buttons, int dx, int dy, int wheel)
{
    static const uint8_t speed[4] = { 4, 8, 16, 32 };      /* 1/16 units per count */
    const int s = speed[LOAD(set_speed) & 3];
    usbin_stats.mouse_reports++;
    __atomic_fetch_add(&sh_x, dx * s, __ATOMIC_ACQ_REL);
    __atomic_fetch_sub(&sh_y, dy * s, __ATOMIC_ACQ_REL);
    if (wheel) __atomic_fetch_add(&sh_wheel, wheel, __ATOMIC_ACQ_REL);
    STORE(sh_buttons, (uint8_t)(buttons & 7));
    if (!LOAD(sh_present)) usbin_mouse_present(1);
}

void usbin_set_mouse(int port) { STORE(set_mouse, (uint8_t)port); }
void usbin_set_mouse_speed(int s) { STORE(set_speed, (uint8_t)s); }
void usbin_set_keypad(int port)
{
    if (port == LOAD(set_keypad)) return;
    STORE(set_keypad, (uint8_t)port);
    usbin_release_all();
}

/* ---- menu ---- */

uint64_t usbin_matrix(void) { return LOAD(sh_matrix); }
unsigned usbin_joy(int port) { return LOAD(sh_joy[port == 2]); }
unsigned usbin_mouse_buttons(void) { return LOAD(sh_buttons); }
int usbin_caps(void) { return caps; }
int usbin_take_wheel(void)
{
    const int w = LOAD(sh_wheel), s = w > 0 ? 1 : w < 0 ? -1 : 0;
    if (s) __atomic_fetch_sub(&sh_wheel, s, __ATOMIC_ACQ_REL);
    return s;
}
unsigned usbin_take_events(unsigned which) { return __atomic_fetch_and(&sh_events, ~which, __ATOMIC_ACQ_REL) & which; }

/* ---- emulation ---- */

static uint64_t cur_matrix, last_access, latched_at;
static unsigned seen_restore;
static uint64_t restore_until;

/* Programs read the matrix column by column. New keys only show between two
   such scans: half of "SHIFT up, @ down" would type something else. */
static void latch(uint64_t clk)
{
    if (clk - last_access > 300 || clk - latched_at > 20000) { cur_matrix = LOAD(sh_matrix); latched_at = clk; }
    last_access = clk;
}

/* Control port lines, 1 = pulled low. */
static unsigned port_low(int port)
{
    unsigned j = LOAD(sh_joy[port - 1]) & 0x1f;
    if (LOAD(sh_present) && LOAD(set_mouse) == port) {
        const unsigned b = LOAD(sh_buttons);
        if (b & 1) j |= 0x10;              /* left: fire */
        if (b & 2) j |= 0x01;              /* right: up */
    }
    return j;
}

uint8_t usbin_cia1(int reg, uint8_t v, uint8_t pa, uint8_t pb, uint64_t clk)
{
    latch(clk);
    const unsigned j1 = port_low(1), j2 = port_low(2);
    unsigned low = reg ? j1 : j2;
    const uint64_t m = cur_matrix;
    if (m) {
        const unsigned other = (uint8_t)~(reg ? pa : pb) | (reg ? j2 : j1);
        for (unsigned c = 0; c < 8; c++) {
            const unsigned rows = (unsigned)(m >> (c * 8)) & 0xff;
            if (reg) { if (other >> c & 1) low |= rows; }
            else if (rows & other) low |= 1u << c;
        }
    }
    return (uint8_t)(v & ~low);
}

/* A 1351 gives its position modulo 64 in bits 1-6. Programs look once per
   frame and take the shorter way round: more than 31 units between two looks
   and the pointer jumps back. So a fast hand is followed at 30 units per PAL
   frame, and never further than LOOK_MAX from what the program saw last: it
   may look late or miss frames (GEOS while it draws). */
#define LOOK_MAX 29
#define STEP_CYCLES 655u
#define LAG_MAX 128                        /* units it may be behind; more is dropped */
static struct { uint32_t pos, dropped, seen; uint64_t at; } axis[2];
static void follow(int n, uint64_t clk)
{
    const int32_t want = LOAD(*(n ? &sh_y : &sh_x)) >> 4;
    /* 28 bits: they wrap together with sh_x */
    int32_t d = (int32_t)(((uint32_t)want - axis[n].pos - axis[n].dropped) << 4) >> 4;
    if (d > LAG_MAX) { axis[n].dropped += (uint32_t)(d - LAG_MAX); d = LAG_MAX; }
    else if (d < -LAG_MAX) { axis[n].dropped += (uint32_t)(d + LAG_MAX); d = -LAG_MAX; }
    uint64_t steps = (clk - axis[n].at) / STEP_CYCLES;
    if (!d) { axis[n].at = clk; return; }
    if (!steps) return;
    const uint32_t a = (uint32_t)(d > 0 ? d : -d);
    if (steps >= a) { axis[n].pos += (uint32_t)d; axis[n].at = clk; }
    else { axis[n].pos += d > 0 ? (uint32_t)steps : 0u - (uint32_t)steps; axis[n].at += steps * STEP_CYCLES; }
    const int32_t gone = (int32_t)(axis[n].pos - axis[n].seen);
    if (gone > LOOK_MAX) axis[n].pos = axis[n].seen + LOOK_MAX;
    else if (gone < -LOOK_MAX) axis[n].pos = axis[n].seen - LOOK_MAX;
}
uint8_t usbin_pot(int which, uint8_t v, uint8_t pa, uint64_t clk)
{
    /* Second and third button: they pull the paddle inputs to +5 V. */
    for (int p = 0; p < 2; p++)
        if ((pa & (p ? 0x80 : 0x40)) && LOAD(sh_joy[p]) & (which & 1 ? 0x40 : 0x20)) return 0;
    const int port = LOAD(set_mouse);
    if (!port || !LOAD(sh_present)) return v;
    /* PA6 connects control port 1 to the SID, PA7 port 2. */
    if (!(pa & (port == 1 ? 0x40 : 0x80))) return v;
    /* Both axes move on together, also if a program reads only one now. */
    follow(0, clk); follow(1, clk);
    axis[which & 1].seen = axis[which & 1].pos;
    return (uint8_t)(0x40 + ((axis[which & 1].pos & 63) << 1));
}

int usbin_restore(uint64_t clk)
{
    const unsigned n = LOAD(sh_restore);
    if (n != seen_restore) { seen_restore = n; restore_until = clk + 200; }
    return clk < restore_until;
}

/* The C64's clock starts again at 0. */
void usbin_reset(void)
{
    last_access = latched_at = restore_until = 0;
    seen_restore = LOAD(sh_restore);
    axis[0].at = axis[1].at = 0;
    cur_matrix = LOAD(sh_matrix);
}
