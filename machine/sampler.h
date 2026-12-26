/* SPDX-License-Identifier: GPL-2.0-or-later
 * Ultimate Audio sampler voice, after the behaviour of the 1541 Ultimate /
 * Ultimate 64 sampler (8 voices, signed 8/16-bit samples from REU memory).
 * The same model runs twice: in the emulation (core 2, no sample fetches)
 * for the end-of-sample IRQ and status, and in the audio renderer.
 *
 * C64 registers: voice v (0-6) at $DF20 + 32*v (checked on an Ultimate 64), register r = address & 31:
 *   $00 control: bit0 enable, bit1 repeat, bit2 IRQ at end,
 *                bits5-4 != 0: 16-bit samples, bit6 interleave (stereo pairs)
 *   $01 volume (0-63)    $02 pan (0 = left, 7/8 = centre, 15 = right)
 *   $04-$07 start address (26 bits, big endian; $1000000 = REU offset 0)
 *   $09-$0B length  $0E-$0F rate divider (big endian)
 *   $11-$13 repeat A  $15-$17 repeat B   $1F write: bit0 clears this voice's
 *   IRQ, $FF clears all.
 * Reads: even address = IRQ flags (bit n = voice n), odd = $10.
 * Each voice steps at 6.25 MHz; a sample lasts rate + 2 steps (+1 in
 * 16-bit mode). */
#ifndef RK_SAMPLER_H
#define RK_SAMPLER_H
#include <stdint.h>

#define SMP_VOICES 7
#define SMP_TICK_HZ 6250000u
#define SMP_C64_HZ 985248u

enum { SMP_IDLE = 0, SMP_PLAYING = 1, SMP_FINISHED = 2 };

typedef struct {
    uint8_t ctrl, vol, pan, state;
    uint32_t start, rep_a, rep_b, len, pos;
    uint16_t rate;
    int16_t out, pending;
    uint64_t next_tick;
} smp_voice;

static inline unsigned smp_voice_of(unsigned addr) { return ((addr >> 5) & 7) - 1; }     /* $DF20-$DFFF */

static inline void smp_init(smp_voice *v)
{
    v->ctrl = 0; v->vol = 63; v->pan = 7; v->state = SMP_IDLE;   /* finished, then idle once control is 0 */
    v->start = 16u * 1024 * 1024; v->rep_a = 32768; v->rep_b = 49152; v->len = 65536;
    v->rate = 283; v->pos = 0; v->out = 0; v->pending = 0; v->next_tick = 0;
}

static inline uint64_t smp_tick(uint64_t clk)
{
    return clk / SMP_C64_HZ * SMP_TICK_HZ + (clk % SMP_C64_HZ) * SMP_TICK_HZ / SMP_C64_HZ;
}

static inline unsigned smp_period(const smp_voice *v) { return (unsigned)v->rate + 2 + ((v->ctrl & 0x30) ? 1 : 0); }
static inline unsigned smp_step(const smp_voice *v)
{
    const unsigned s = (v->ctrl & 0x30) ? 2 : 1;
    return (v->ctrl & 0x40) ? s * 2 : s;
}

/* REU memory is 16 MB: sampler address $1000000 is its first byte. */
static inline void smp_fetch(smp_voice *v, const uint8_t *mem)
{
    if (mem) {
        const uint32_t a = (v->start + v->pos) & 0xffffff;
        if (v->ctrl & 0x30) v->pending = (int16_t)((uint16_t)mem[(a + 1) & 0xffffff] << 8 | mem[a]);
        else v->pending = (int16_t)((uint16_t)mem[a] << 8);
    }
    v->pos = (v->pos + smp_step(v)) & 0xffffff;
}

/* Play up to tick. Returns 1 if the voice ended with its IRQ enabled. */
static inline int smp_advance(smp_voice *v, uint64_t tick, const uint8_t *mem)
{
    int irq = 0;
    while (v->state == SMP_PLAYING && v->next_tick <= tick) {
        v->out = v->pending;
        if (v->pos == v->rep_b) {
            if ((v->ctrl & 3) == 3) v->pos = v->rep_a;
        } else if (v->pos == v->len) {
            v->state = SMP_FINISHED;
            if (v->ctrl & 4) irq = 1;
            break;
        }
        smp_fetch(v, mem);
        v->next_tick += smp_period(v);
    }
    return irq;
}

/* A register write at tick (after smp_advance to that tick). */
static inline void smp_write(smp_voice *v, unsigned reg, uint8_t d, uint64_t tick, const uint8_t *mem)
{
    switch (reg & 31) {
    case 0x00: v->ctrl = d & 0x77; break;
    case 0x01: v->vol = d & 63; break;
    case 0x02: v->pan = d & 15; break;
    case 0x04: v->start = (v->start & 0x00ffffff) | (uint32_t)(d & 3) << 24; break;
    case 0x05: v->start = (v->start & 0x0300ffff) | (uint32_t)d << 16; break;
    case 0x06: v->start = (v->start & 0x03ff00ff) | (uint32_t)d << 8; break;
    case 0x07: v->start = (v->start & 0x03ffff00) | d; break;
    case 0x09: v->len = (v->len & 0x00ffff) | (uint32_t)d << 16; break;
    case 0x0a: v->len = (v->len & 0xff00ff) | (uint32_t)d << 8; break;
    case 0x0b: v->len = (v->len & 0xffff00) | d; break;
    case 0x0e: v->rate = (uint16_t)((v->rate & 0x00ff) | d << 8); break;
    case 0x0f: v->rate = (uint16_t)((v->rate & 0xff00) | d); break;
    case 0x11: v->rep_a = (v->rep_a & 0x00ffff) | (uint32_t)d << 16; break;
    case 0x12: v->rep_a = (v->rep_a & 0xff00ff) | (uint32_t)d << 8; break;
    case 0x13: v->rep_a = (v->rep_a & 0xffff00) | d; break;
    case 0x15: v->rep_b = (v->rep_b & 0x00ffff) | (uint32_t)d << 16; break;
    case 0x16: v->rep_b = (v->rep_b & 0xff00ff) | (uint32_t)d << 8; break;
    case 0x17: v->rep_b = (v->rep_b & 0xffff00) | d; break;
    default: return;
    }
    if ((reg & 31) != 0) return;
    /* Control: start, stop. */
    if (v->state == SMP_PLAYING && !(v->ctrl & 3)) v->state = SMP_IDLE;
    else if (v->state == SMP_FINISHED && !(v->ctrl & 1)) v->state = SMP_IDLE;
    if (v->state == SMP_IDLE && (v->ctrl & 1)) {
        v->state = SMP_PLAYING;
        v->pos = 0;
        v->out = 0;
        smp_fetch(v, mem);
        v->next_tick = tick + smp_period(v);
    }
}

#endif
