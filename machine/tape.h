/* SPDX-License-Identifier: GPL-2.0-or-later
 * A datasette that plays .tap files. It knows the time only as the clock of
 * the C64; c64.c connects it to the CPU port (motor, button) and CIA 1 (FLAG). */
#ifndef RK_TAPE_H
#define RK_TAPE_H
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TAPE_NEVER (~(uint64_t)0)

/* 0, or -1 and why. */
int tape_check(const uint8_t *d, unsigned n, char *err, unsigned en);
/* The file stays in the caller's memory until tape_remove. hz: of the C64. At
   the start, no button pressed. */
int tape_insert(const uint8_t *d, unsigned n, unsigned hz, char *err, unsigned en);
void tape_remove(void);
void tape_play(bool down, uint64_t clk);           /* the PLAY button */
void tape_motor(bool on, uint64_t clk);
void tape_seek(unsigned ms, uint64_t clk);
/* When something happens next, or TAPE_NEVER; then call tape_event with that
   time. True: a falling edge on the READ line. */
extern uint64_t tape_next;
bool tape_event(uint64_t clk);

extern bool tape_in, tape_pressed;
typedef struct { bool in, play, motor; unsigned ms, length_ms; } tape_status;
void tape_get_status(tape_status *s);

#ifdef __cplusplus
}
#endif
#endif
