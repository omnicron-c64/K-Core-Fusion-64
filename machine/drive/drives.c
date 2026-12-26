/* SPDX-License-Identifier: GPL-2.0-or-later
 * RAD Kawari machine: the two emulated drives as one bus for the C64. */
#include "drive.h"

extern const drive_ops drive_ops_table, drive_b_ops_table;
extern bool drive_b_enabled;
const drive_ops *const drive_unit[DRIVES] = { &drive_ops_table, &drive_b_ops_table };

bool drive2_on(void) { return drive_b_enabled; }

unsigned drives_lag_max[DRIVES];

/* Without core 3: both drives in step, to the C64's cycle. */
static uint64_t run_clk;
static void run_both(uint64_t clk)
{
    if (clk < run_clk || clk - run_clk > 4000) run_clk = clk;
    for (; run_clk < clk; run_clk++) { drive_run_until(run_clk + 1); drive_unit[1]->run_until(run_clk + 1); }
}

/* PC test (DRIVE_OUTSIDE): the second drive plays a real one on the real port. */
#ifdef DRIVE_OUTSIDE
bool drive_b_outside;
#define B_INSIDE (drive_b_enabled && !drive_b_outside)
#else
#define B_INSIDE drive_b_enabled
#endif
bool drives_have(int number)
{
    return (*drive_unit[0]->enabled && drive_unit[0]->get_device() == number) || (B_INSIDE && drive_unit[1]->get_device() == number);
}
void drives_port_write(uint64_t clk, uint8_t pins)
{
    if (__builtin_expect(B_INSIDE, 0)) {
        if (!drive_threaded) run_both(clk);
        drive_unit[1]->port_write(clk, pins);
    }
    drive_c64_port_write(clk, pins);
}
uint8_t drives_port_read(uint64_t clk)
{
    if (__builtin_expect(!B_INSIDE, 1)) return drive_c64_port_read(clk);
    if (!drive_threaded) { run_both(clk); return drive_c64_port_read(clk) & drive_unit[1]->port_read(clk); }
    /* Both get the new time before either is waited for: they wait for each other too. */
    const uint64_t t0 = drive_c64_read_start(clk), t1 = drive_unit[1]->read_start(clk);
    const uint8_t v = drive_c64_read_end(t0);
    return v & drive_unit[1]->read_end(t1);
}
uint8_t drives_par_read(uint64_t clk) { (void)drives_port_read(clk); return drive_par_pins(clk); }
uint32_t drives_par_flags(uint64_t clk) { (void)drives_port_read(clk); return drive_par_flags(clk); }
void drives_time(uint64_t clk)
{
    if (__builtin_expect(drive_b_enabled, 0)) {
        if (!drive_threaded) run_both(clk);
        const unsigned l = drive_unit[1]->lag();
        if (l > drives_lag_max[1]) drives_lag_max[1] = l;
        drive_unit[1]->time(clk);
    }
    const unsigned l = drive_unit[0]->lag();
    if (l > drives_lag_max[0]) drives_lag_max[0] = l;
    drive_c64_time(clk);
}
void drives_reset(uint64_t clk, uint8_t pins)
{
    for (int i = 0; i < DRIVES; i++) if (*drive_unit[i]->enabled) { drive_unit[i]->reset(); drive_unit[i]->port_write(clk, pins); }
}
/* One drive on or off, the emulation parked. */
void drives_enable(int unit, bool on, uint64_t clk, uint8_t pins)
{
    const drive_ops *d = drive_unit[unit];
    if (on && !*d->enabled) {
        d->set_time(clk);
        *d->enabled = true;
        d->reset();
        d->port_write(clk, pins);
    } else if (!on) *d->enabled = false;
}
