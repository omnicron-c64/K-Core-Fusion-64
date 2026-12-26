/* SPDX-License-Identifier: GPL-2.0-or-later
 * SwiftLink / Turbo232 modem: a Hayes modem whose telephone line is the
 * network. The 6551 (acia-regs.c, part of c64.c) runs with the emulation on
 * core 2, the modem (modem.c) in modem_step() on core 0. Each ring has one
 * writer and one reader. */
#ifndef RK_MODEM_H
#define RK_MODEM_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { MODEM_RING = 4096, MODEM_FRAME = 1600 };
typedef struct {
    uint32_t w, r;                /* counts, never wrapped to the size */
    uint8_t d[MODEM_RING];
} modem_ring;
typedef struct {
    modem_ring to_c64, to_net;
    uint32_t dtr, bps;            /* written by core 2 */
    uint32_t dcd;                 /* written by core 0 */
} modem_shared;
extern modem_shared modem_sh;

static inline uint32_t ring_used(const modem_ring *q)
{
    return __atomic_load_n(&q->w, __ATOMIC_ACQUIRE) - __atomic_load_n(&q->r, __ATOMIC_ACQUIRE);
}
static inline uint32_t ring_free(const modem_ring *q) { return MODEM_RING - ring_used(q); }
static inline void ring_put(modem_ring *q, uint8_t v)     /* only if ring_free() */
{
    const uint32_t w = q->w;
    q->d[w % MODEM_RING] = v;
    __atomic_store_n(&q->w, w + 1, __ATOMIC_RELEASE);
}
static inline uint8_t ring_get(modem_ring *q)             /* only if ring_used() */
{
    const uint32_t r = q->r;
    const uint8_t v = q->d[r % MODEM_RING];
    __atomic_store_n(&q->r, r + 1, __ATOMIC_RELEASE);
    return v;
}

/* The network; none of these waits. As in uci_host (uci.h). */
typedef struct {
    uint32_t (*millis)(void);
    void (*open)(unsigned h, bool tcp, const char *name, uint16_t port);
    int (*state)(unsigned h);                                 /* 0 opening, 1 open, error */
    int (*recv)(unsigned h, uint8_t *buf, unsigned size);     /* size >= MODEM_FRAME */
    int (*send)(unsigned h, const uint8_t *buf, unsigned n);
    void (*close)(unsigned h);
    bool (*info)(uint8_t mac[6], uint8_t ip_mask_gateway[12]);
    unsigned socket;                                          /* the number to use */
} modem_net;

void modem_init(const modem_net *net);
void modem_enable(bool on);       /* off: hangs up */
void modem_step(void);

typedef struct { uint32_t calls, failed, rx, tx; int state; char host[128]; uint16_t port; bool telnet; } modem_info;
extern modem_info modem_stat;     /* state: 0 command, 1 dialling, 2 online, 3 online, in command mode */

#ifdef __cplusplus
}
#endif
#endif
