/* SPDX-License-Identifier: GPL-2.0-or-later
 * More SIDs: the address map, and voice 3 as programs read it. */
#include "xsid.h"
#include <string.h>

const uint16_t xsid_split_lines[XSID_SPLITS] = { 0, 0x20, 0x40, 0x80, 0x100, 0x60, 0x120, 0x180 };
uint8_t xsid_block[48];
bool xsid_any;
uint8_t xsid_mapped = 1;
bool xsid_third;
static uint8_t is_8580[3] = { 1, 1, 1 };

/* Part 0-3 of an address: the split's lines, the lowest one first. */
static unsigned part_of(uint16_t a, uint16_t lines)
{
    unsigned part = 0, bit = 1;
    for (uint16_t l = 0x20; l <= 0x100; l <<= 1)
        if (lines & l) { if (a & l) part |= bit; bit <<= 1; }
    return part;
}

static void use_map(const uint8_t map[48])
{
    uint8_t mapped = 1;
    for (unsigned b = 0; b < 48; b++) if (map[b]) mapped |= (uint8_t)(1u << (map[b] - 1));
    memcpy(xsid_block, map, 48);
    xsid_mapped = mapped;
    xsid_any = mapped != 1;
}

void xsid_set_tune(uint16_t address2, uint16_t address3)
{
    uint8_t map[48] = { 1 };
    if (address2) map[xsid_block_of(address2)] = 5;
    if (address3) map[xsid_block_of(address3)] = 8;
    xsid_third = address3 != 0;
    use_map(map);
}

void xsid_set(uint16_t address2, unsigned split, bool mirror)
{
    uint8_t map[48];
    const uint16_t lines = xsid_split_lines[split < XSID_SPLITS ? split : 0];
    const bool have2 = (address2 >= 0xd420 && address2 < 0xd800) || address2 >= 0xde00;
    memset(map, 0, sizeof map);
    for (unsigned g = 0; g < 2; g++) {
        const uint16_t base = (uint16_t)((g ? address2 : 0xd400) & ~0x1f & ~lines);
        if (g && !have2) break;
        for (unsigned b = 0; b < 48; b++) {
            const uint16_t a = (uint16_t)(b < 32 ? 0xd400 + b * 32 : 0xde00 + (b - 32) * 32);
            if ((a & ~lines) == base && !map[b]) map[b] = (uint8_t)(g * 4 + part_of(a, lines) + 1);
        }
    }
    /* Mirroring: an address line that does not tell SIDs apart is ignored,
       as on a real board without full decoding. */
    if (mirror)
        for (unsigned l = 16; l; l >>= 1) {
            bool clash = false;
            for (unsigned b = 0; b < 32; b++) if (map[b] && map[b ^ l] && map[b] != map[b ^ l]) clash = true;
            if (clash) continue;
            for (unsigned b = 0; b < 32; b++) if (!map[b]) map[b] = map[b ^ l];
        }
    xsid_third = false;
    use_map(map);
}

void xsid_set_model(unsigned group, int model_8580) { if (group < 3) is_8580[group] = model_8580 != 0; }

/* ---- voice 3, moved on only when something looks at it ---- */
static struct voice3 {
    uint64_t clk;
    uint32_t acc, shift;       /* 24-bit oscillator, 23-bit noise register */
    uint16_t freq, pw;
    uint8_t control, ad, sr, last;
    uint8_t env, state;        /* 0 attack, 1 decay and sustain, 2 release */
    uint32_t env_rest;         /* cycles since the last envelope step */
} v3[XSID_COUNT];

static const uint16_t rates[16] = { 9, 32, 63, 95, 149, 220, 267, 313, 392, 977, 1954, 3126, 3907, 11720, 19532, 31251 };

static uint32_t decay_steps(uint8_t env)
{
    return env > 93 ? 1 : env > 54 ? 2 : env > 26 ? 4 : env > 14 ? 8 : env > 6 ? 16 : 30;
}

static void envelope(struct voice3 *v, uint64_t dt)
{
    uint64_t t = v->env_rest + dt;
    if (v->state == 0) {
        const uint32_t r = rates[v->ad >> 4];
        const uint64_t n = t / r;
        if (n < 0xffu - v->env) { v->env = (uint8_t)(v->env + n); v->env_rest = (uint32_t)(t % r); return; }
        t -= (uint64_t)(0xffu - v->env) * r;
        v->env = 0xff; v->state = 1;
    }
    const uint8_t floor = v->state == 1 ? (uint8_t)((v->sr >> 4) * 0x11) : 0;
    const uint32_t r = rates[v->state == 1 ? v->ad & 15 : v->sr & 15];
    while (v->env > floor) {
        const uint32_t step = r * decay_steps(v->env);
        if (t < step) { v->env_rest = (uint32_t)t; return; }
        t -= step; v->env--;
    }
    v->env_rest = 0;
}

static void advance(struct voice3 *v, uint64_t clk)
{
    if (clk <= v->clk) return;
    const uint64_t dt = clk - v->clk;
    v->clk = clk;
    if (!(v->control & 0x08)) {
        const uint64_t to = v->acc + dt * v->freq;
        /* The noise register moves whenever bit 19 becomes 1. */
        uint64_t n = ((to + 0x80000) >> 20) - (((uint64_t)v->acc + 0x80000) >> 20);
        if (n > 4096) n = 4096;            /* random enough */
        while (n--) v->shift = ((v->shift << 1) | (((v->shift >> 22) ^ (v->shift >> 17)) & 1)) & 0x7fffff;
        v->acc = (uint32_t)to & 0xffffff;
    }
    envelope(v, dt);
}

void xsid_write(unsigned n, unsigned reg, uint8_t d, uint64_t clk)
{
    struct voice3 *v = &v3[n & 7];
    v->last = d;
    if (reg < 0x0e || reg > 0x14) return;
    advance(v, clk);
    switch (reg) {
    case 0x0e: v->freq = (uint16_t)((v->freq & 0xff00) | d); break;
    case 0x0f: v->freq = (uint16_t)((v->freq & 0x00ff) | (d << 8)); break;
    case 0x10: v->pw = (uint16_t)((v->pw & 0xf00) | d); break;
    case 0x11: v->pw = (uint16_t)((v->pw & 0x0ff) | ((d & 15) << 8)); break;
    case 0x12:
        if ((d ^ v->control) & 1) v->state = d & 1 ? 0 : 2;
        if (d & 0x08) { v->acc = 0; v->shift = 0x7ffffe; }
        else if (v->control & 0x08) v->shift = ((v->shift << 1) | (~(v->shift >> 17) & 1)) & 0x7fffff;
        v->control = d;
        break;
    case 0x13: v->ad = d; break;
    case 0x14: v->sr = d; break;
    }
}

uint8_t xsid_read(unsigned n, unsigned reg, uint64_t clk)
{
    struct voice3 *v = &v3[n & 7];
    if (reg == 0x1c) { advance(v, clk); return v->env; }
    if (reg != 0x1b) return v->last;                   /* what the bus still holds */
    advance(v, clk);
    if (!(v->control & 0xf0)) return 0;
    /* The 8580 shows the oscillator one cycle later than the 6581, which is
       how programs tell them apart. */
    const uint32_t acc = is_8580[xsid_group(n)] && !(v->control & 0x08) ? (v->acc - v->freq) & 0xffffff : v->acc;
    uint8_t out = 0xff;
    if (v->control & 0x10) out &= (uint8_t)((acc & 0x800000 ? ~acc : acc) >> 15);
    if (v->control & 0x20) out &= (uint8_t)(acc >> 16);
    if (v->control & 0x40) out &= (v->control & 0x08) || (v->acc >> 12) >= v->pw ? 0xff : 0;
    if (v->control & 0x80) {
        const uint32_t s = v->shift;
        out &= (uint8_t)(((s >> 13) & 0x80) | ((s >> 12) & 0x40) | ((s >> 9) & 0x20) | ((s >> 7) & 0x10)
                         | ((s >> 6) & 0x08) | ((s >> 3) & 0x04) | ((s >> 1) & 0x02) | (s & 0x01));
    }
    return out;
}

void xsid_reset(void)
{
    const uint64_t clk = v3[0].clk;
    memset(v3, 0, sizeof v3);
    for (unsigned i = 0; i < XSID_COUNT; i++) { v3[i].clk = clk; v3[i].shift = 0x7ffffe; v3[i].state = 2; }
}
