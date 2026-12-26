/* SPDX-License-Identifier: GPL-2.0-or-later
 * RAD Kawari: VIC-II pixel drawing on a second core.
 *
 * Core 0 runs the CPU and the VIC-II timing model. Where the single-core
 * build calls vicii_draw_cycle(), core 0 instead pushes a 32-byte record of
 * everything the drawing code reads in that cycle (plus sprite position and
 * sprite data events). Core 1 replays the records through the unchanged
 * drawing code, which is compiled a second time against a shadow vicii_t
 * (rk_vd), and writes finished lines to c64_framebuffer.
 *
 * Collisions are produced by core 1 and merged on core 0. Core 0 waits for
 * core 1 to catch up before $D01E/$D01F are read and runs in lockstep while
 * collision IRQs are enabled, so both stay exact.
 */
#ifndef RK_DRAW_MC_H
#define RK_DRAW_MC_H

#ifdef __cplusplus
extern "C" {
#endif

/* Core 0 */
void rk_mc_init(void);              /* after the VIC-II is initialised */
void rk_mc_cycle(void);             /* replaces vicii_draw_cycle() */
void rk_mc_line_end(unsigned line); /* replaces the frame-buffer line copy */
void rk_mc_sync_collisions(void);   /* before $D01E/$D01F reads */
void rk_mc_wait_idle(void);         /* wait until core 1 has drawn everything pushed */
void rk_mc_set_inline(int on);      /* fallback when core 1 cannot start */

/* Core 1: draw until *stop becomes non-zero (call rk_mc_wait_idle first). */
void rk_mc_core1_run(volatile int *stop);

/* Core 0 sets this around real bus accesses; core 1 pauses between records. */
struct rk_bus_quiet_line { volatile int v; char pad[60]; };   /* own cache line */
extern struct rk_bus_quiet_line rk_bus_quiet_s;
#define rk_bus_quiet (rk_bus_quiet_s.v)
extern struct rk_bus_quiet_line rk_bus_ack_s;   /* set by core 1 while paused */
int rk_mc_core1_drawing(void);

/* Statistics */
extern volatile unsigned long long rk_mc_waits;
extern volatile unsigned long long rk_mc_wait_cycles, rk_mc_wait_max;
extern void (*rk_mc_wait_note)(unsigned long long arm_cycles);   /* core 0 waited for space */

#ifdef __cplusplus
}
#endif
#endif
