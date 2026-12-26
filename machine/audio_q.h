/* SPDX-License-Identifier: GPL-2.0-or-later
 * Sound events from the emulation (core 2) to the audio renderer: SID
 * register writes and Ultimate Audio sampler writes, each with the C64
 * cycle it happened on. One writer, one reader, no locks. */
#ifndef RK_AUDIO_Q_H
#define RK_AUDIO_Q_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { AQ_SID = 0, AQ_SAMPLER = 1, AQ_RESET = 2 };

typedef struct {
    uint64_t clk;
    uint8_t kind;      /* AQ_SID, AQ_SAMPLER, AQ_RESET */
    uint8_t reg;       /* SID: register 0-31; sampler: $DF00-$DFFF low byte */
    uint8_t val;
    uint8_t sid;       /* SID number (0 = SID 1) */
} aq_ev;

#define AQ_SIZE 16384u
extern aq_ev aq_buf[AQ_SIZE];
extern volatile uint32_t aq_head, aq_tail;
extern volatile int aq_enabled;        /* the renderer is running */
extern uint32_t aq_dropped;

static inline void aq_push(uint8_t kind, uint8_t sid, uint8_t reg, uint8_t val, uint64_t clk)
{
    const uint32_t h = aq_head;
    if (h - __atomic_load_n(&aq_tail, __ATOMIC_ACQUIRE) >= AQ_SIZE) { aq_dropped++; return; }
    aq_ev *e = &aq_buf[h & (AQ_SIZE - 1)];
    e->clk = clk; e->kind = kind; e->reg = reg; e->val = val; e->sid = sid;
    __atomic_store_n(&aq_head, h + 1, __ATOMIC_RELEASE);
}

/* Mechanical sounds of the emulated 1541. The drive may run on core 3, so
 * it has its own queue (in drive.c); one writer, the same reader. */
enum { DQ_MOTOR = 0, DQ_STEP = 1 };

typedef struct {
    uint64_t clk;      /* C64 cycle */
    uint8_t kind;      /* DQ_MOTOR, DQ_STEP */
    uint8_t val;       /* motor: on/off; step: half track before the step */
    int8_t dir;        /* step: +1 in, -1 out */
} dq_ev;

#define DQ_SIZE 1024u
extern dq_ev dq_buf[DQ_SIZE];
extern volatile uint32_t dq_head, dq_tail;

#ifdef __cplusplus
}
#endif
#endif
