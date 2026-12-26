/*
 * rk-cia.c - glue between the machine and VICE's ciacore (see rk-cia.h).
 *
 * Copyright (C) 2026 RAD Kawari contributors. GPL-2.0-or-later.
 * Callback layout follows VICE's c64cia1.c / c64cia2.c.
 */
#include "../c64.h"
#include <string.h>

#include "rk-cia.h"
#include "alarm.h"
#include "cia.h"
#include "interrupt.h"

extern CLOCK maincpu_clk;


static alarm_context_t alarms;
static cia_context_t cia[2];
static int rmw_zero;                   /* x64sc-style core: dummy writes are real */

CLOCK rk_cia_next_alarm = CLOCK_MAX;
bool rk_cia_int[2], rk_cia_rise[2];
CLOCK rk_cia_int_clk[2], rk_cia_rise_clk[2];

static bool tod_theirs;                /* a program has set CIA 1's clock since the reset */

static int index_of(cia_context_t *c) { return c == &cia[1]; }

static void set_int_clk(cia_context_t *c, int value, CLOCK clk)
{
    const int n = index_of(c);
    if ((value != 0) != rk_cia_int[n]) rk_cia_int_clk[n] = clk;   /* clock of each change */
    if (value && !rk_cia_int[n]) { rk_cia_rise[n] = true; rk_cia_rise_clk[n] = clk; }
    rk_cia_int[n] = value != 0;
}
static void restore_int(cia_context_t *c, int value) { rk_cia_int[index_of(c)] = value != 0; }

/* Port writes are passed to the real chip by c64.c as plain stores. */
static void store_port(cia_context_t *c, CLOCK clk, uint8_t b) { (void)c; (void)clk; (void)b; }
static uint8_t read_pa(cia_context_t *c) { return rk_cia_port_read(index_of(c), 0); }
static uint8_t read_pb(cia_context_t *c) { return rk_cia_port_read(index_of(c), 1); }
static void nothing(cia_context_t *c) { (void)c; }
/* CIA 2's interrupt register is read: has the parallel cable's FLAG2 fallen? */
static void read_icr2(cia_context_t *c) { if (index_of(c) && rk_cia2_flag()) ciacore_set_flag(c); }
static void store_sdr(cia_context_t *c, uint8_t b) { (void)c; (void)b; }
static void pulse_pc(cia_context_t *c, CLOCK clk) { (void)c; (void)clk; }

/* The clock input of the time of day: 50 Hz mains with PAL, 60 Hz with NTSC. */
static void set_clock(cia_context_t *c)
{
    c->power_freq = c64_hz > 1000000 ? 60 : 50;
    c->ticks_per_sec = (int)c64_hz;
    c->todticks = c->ticks_per_sec / c->power_freq;
}

/* The datasette on CIA 1's FLAG input. */
static alarm_t *tape_alarm;
void rk_cia_tape(CLOCK at)
{
    if (at == CLOCK_MAX) alarm_unset(tape_alarm); else alarm_set(tape_alarm, at);
    rk_cia_next_alarm = alarm_context_next_pending_clk(&alarms);
}
static void tape_due(CLOCK offset, void *unused)
{
    (void)unused;
    const CLOCK at = maincpu_clk - offset;
    CLOCK next;
    const bool fell = rk_cia_tape_due(at, &next);
    if (next == CLOCK_MAX) alarm_unset(tape_alarm); else alarm_set(tape_alarm, next);
    if (fell) ciacore_set_flag(&cia[0]);
}

static void setup(cia_context_t *c, const char *name, int irq_line)
{
    memset(c, 0, sizeof *c);
    c->rmw_flag = &rmw_zero;
    c->clk_ptr = &maincpu_clk;
    set_clock(c);
    ciacore_setup_context(c);
    c->write_offset = 0;               /* stores happen before the clock advances */
    c->model = CIA_MODEL_6526;
    c->irq_line = irq_line;
    c->myname = (char *)name;
    c->undump_ciapa = store_port;
    c->undump_ciapb = store_port;
    c->store_ciapa = store_port;
    c->store_ciapb = store_port;
    c->store_sdr = store_sdr;
    c->read_ciapa = read_pa;
    c->read_ciapb = read_pb;
    c->read_ciaicr = read_icr2;
    c->read_sdr = nothing;
    c->cia_set_int_clk = set_int_clk;
    c->cia_restore_int = restore_int;
    c->do_reset_cia = nothing;
    c->pulse_ciapc = pulse_pc;
}

void rk_cia_clock(void) { set_clock(&cia[0]); set_clock(&cia[1]); }

void rk_cia_init(void)
{
    alarm_context_init(&alarms, "maincpu");
    setup(&cia[0], "CIA1", IK_IRQ);
    setup(&cia[1], "CIA2", IK_NMI);
    tape_alarm = alarm_new(&alarms, "Tape", tape_due, NULL);
    ciacore_init(&cia[0], &alarms, NULL);
    ciacore_init(&cia[1], &alarms, NULL);
    rk_cia_reset();
}

void rk_cia_reset(void)
{
    rk_cia_int[0] = rk_cia_int[1] = false;
    rk_cia_rise[0] = rk_cia_rise[1] = false;
    ciacore_reset(&cia[0]);
    ciacore_reset(&cia[1]);
    tod_theirs = false;
    rk_cia_next_alarm = alarm_context_next_pending_clk(&alarms);
}

void rk_cia_set_model(int n, int model) { cia[n & 1].model = model ? CIA_MODEL_6526A : CIA_MODEL_6526; }
int rk_cia_get_model(int n) { return cia[n & 1].model; }

void rk_cia_store(int n, uint16_t addr, uint8_t v)
{
    if (!n && (addr & 0x0c) == 0x08 && !(cia[0].c_cia[CIA_CRB] & CIA_CRB_ALARM_ALARM)) tod_theirs = true;
    ciacore_store(&cia[n & 1], addr, v);
    rk_cia_next_alarm = alarm_context_next_pending_clk(&alarms);
}

uint8_t rk_cia_read(int n, uint16_t addr)
{
    uint8_t v = ciacore_read(&cia[n & 1], addr);
    rk_cia_next_alarm = alarm_context_next_pending_clk(&alarms);
    return v;
}

uint8_t rk_cia_peek(int n, uint16_t addr)
{
    cia_context_t *const c = &cia[n & 1];
    addr &= 0x0f;
    if (addr < 2) return (uint8_t)(c->c_cia[addr] | ~c->c_cia[addr + 2]);
    if (addr < 4) return c->c_cia[addr];
    const uint8_t v = ciacore_peek(c, addr);
    rk_cia_next_alarm = alarm_context_next_pending_clk(&alarms);
    return v;
}

/* CIA 1's clock follows the time of day (tenths of a second since midnight),
   until a program sets it. Called for every picture. Its own ticks go on in
   between; they are too slow while a program leaves it at 60 Hz (the KERNAL
   does), so the time is put right whenever it is behind. */
void rk_cia_tod(unsigned tenths)
{
    cia_context_t *const c = &cia[0];
    if (tod_theirs) return;
    const uint8_t *const r = c->c_cia;
#define BCD(v) (((v) >> 4) * 10u + ((v) & 15u))
    if (!c->todstopped) {
        const unsigned now = ((BCD(r[CIA_TOD_HR] & 0x1f) % 12 + (r[CIA_TOD_HR] & 0x80 ? 12 : 0)) * 3600 + BCD(r[CIA_TOD_MIN]) * 60 + BCD(r[CIA_TOD_SEC])) * 10 + r[CIA_TOD_TEN];
        if (now == tenths || now == (tenths + 1) % 864000) return;      /* right, or one tick early */
    }
    const unsigned s = tenths / 10, h = s / 3600, h12 = h % 12 ? h % 12 : 12, m = s / 60 % 60;
#define TO_BCD(v) ((uint8_t)((v) / 10 << 4 | (v) % 10))
    c->c_cia[CIA_TOD_HR] = (uint8_t)(TO_BCD(h12) | (h >= 12 ? 0x80 : 0));
    c->c_cia[CIA_TOD_MIN] = TO_BCD(m);
    c->c_cia[CIA_TOD_SEC] = TO_BCD(s % 60);
    /* The tenths as a program writes them: this starts the clock and looks
       at the alarm, with all four registers right. */
    const uint8_t t = (uint8_t)(tenths % 10), crb = c->c_cia[CIA_CRB];
    c->c_cia[CIA_TOD_TEN] = t ^ 1;
    c->todstopped = 1;
    c->c_cia[CIA_CRB] = crb & (uint8_t)~CIA_CRB_ALARM_ALARM;
    ciacore_store(c, CIA_TOD_TEN, t);
    c->c_cia[CIA_CRB] = crb;
    rk_cia_next_alarm = alarm_context_next_pending_clk(&alarms);
#undef BCD
#undef TO_BCD
}

void rk_cia_dispatch(CLOCK clk)
{
    while (clk >= alarm_context_next_pending_clk(&alarms))
        alarm_context_dispatch(&alarms, clk);
    rk_cia_next_alarm = alarm_context_next_pending_clk(&alarms);
}
