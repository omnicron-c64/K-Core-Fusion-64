/*
 * rk-cia.h - CIA timers, interrupts, TOD and shift register in the
 * emulator (VICE's ciacore), ports on the real chips.
 *
 * Copyright (C) 2026 RAD Kawari contributors. GPL-2.0-or-later (links VICE).
 *
 * The real CIAs are still written for every port/DDR store and read for
 * port A/B, so keyboard, joystick, serial bus and user port behave as
 * before. Their own interrupt outputs are kept masked; the emulated copy
 * decides when /IRQ (CIA1) and /NMI (CIA2) go low, on the exact cycle.
 */
#ifndef RK_CIA_H
#define RK_CIA_H

#include <stdbool.h>
#include <stdint.h>
#include "../compat/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Read a real port register (0 = PRA, 1 = PRB) of CIA n (0 = $DC00,
   1 = $DD00). Supplied by c64.c (goes through the machine's I/O). */
uint8_t rk_cia_port_read(int n, int reg);
bool rk_cia2_flag(void);        /* the chip's FLAG input fell since the last call (CIA 2 only) */

/* The datasette: something happens at that clock (CLOCK_MAX: nothing). Then
   rk_cia_tape_due (c64.c) says whether READ fell, and when to ask again. */
void rk_cia_tape(CLOCK at);
bool rk_cia_tape_due(CLOCK at, CLOCK *next);

void rk_cia_init(void);
void rk_cia_clock(void);      /* c64_hz has changed */
void rk_cia_reset(void);
void rk_cia_set_model(int n, int model);   /* 0 = 6526 (old), 1 = 6526A (new) */
int rk_cia_get_model(int n);

void rk_cia_store(int n, uint16_t addr, uint8_t v);
uint8_t rk_cia_read(int n, uint16_t addr);
uint8_t rk_cia_peek(int n, uint16_t addr);  /* for the monitor: changes nothing, and the ports' inputs are not asked (1) */

/* Run due alarms; call once per cycle after the clock advances. */
extern CLOCK rk_cia_next_alarm;
void rk_cia_dispatch(CLOCK clk);

/* The time of day (tenths of a second) for CIA 1's clock, once per picture. */
void rk_cia_tod(unsigned tenths);

/* Emulated interrupt outputs: asserted since the given clock. */
extern bool rk_cia_int[2], rk_cia_rise[2];   /* line level; it rose since the CPU last looked */
extern CLOCK rk_cia_int_clk[2], rk_cia_rise_clk[2];

#ifdef __cplusplus
}
#endif
#endif
