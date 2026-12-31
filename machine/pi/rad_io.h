/* SPDX-License-Identifier: GPL-3.0-or-later
 * Physical C64 access through the RAD, using the stock RADv014 GPIO
 * initialisation, badline takeover and byte transfer routines. */
#ifndef RAD_IO_H
#define RAD_IO_H
#include <circle/types.h>

struct rad_status {
    bool clock_ok, owned, badline_takeover;
    u32 phi2_khz;           /* measured C64 clock, ~985 PAL, ~1023 NTSC */
    u32 takeover_cycles;    /* PHI2 cycles waited for a badline */
    u64 reads, writes;
};

/* Stock gpioInit + PMU counter. If a previous kernel (RAM boot) left DMA
   asserted, ownership is kept and *owned is set. */
void rad_init(bool *owned);
/* Hand the bus back to the native 6510 with its screen on (before a RAM
   boot into a kernel that does not keep ownership, or on request). */
void rad_release(void);
bool rad_measure_clock(u32 *khz);    /* bounded; false if no PHI2 */
/* Take the bus from the native 6510 for good (stock RAD Doom badline
   method) and blank the native VIC-II so it never pulls BA again.
   Must be called with IRQs masked. */
bool rad_takeover(bool reset_c64);
/* One physical bus cycle. Callers mask IRQs around these. */
/* Generic-timer tick at which the last rad_peek/rad_poke bus cycle began. */
extern u64 rad_sync_tick;
/* The routines for accesses to the C64's bus lie together in memory (Makefile:
   rad_io.o right before kernel.o, where the section comes first). Apart, they
   could share lines of the instruction cache; then one had to be fetched again
   in the middle of a bus cycle (3.34: loads from a real drive hung while an
   internal one was on, only because other code had grown). */
#define RK_BUS_CODE __attribute__((section(".text.rkbus")))
u8 rad_peek(u16 addr);
extern u32 rad_nv_where[2], rad_nv_limit, rad_nv_late, rad_nv_short;
extern u64 rad_nv_tick;              /* when the last one's bus cycle began */
extern u32 rad_nv_early, rad_nv_ba;
unsigned rad_nv_write(u16 addr, u8 value, u64 aim = 0, bool watch = false);   /* repeats short writes; follows on without a gap if it can */
extern unsigned rad_read_late;
void rad_set_fast_clock(bool ntsc);   /* shorter bus cycles: 978 instead of 1015 ns */
void rad_set_arm_mhz(u32 mhz);       /* rescale bus timings to the real ARM clock */
u32 rad_get_arm_mhz(void);
void rad_poke(u16 addr, u8 value);
unsigned rad_poke_run(u16 addr, const u8 *data, unsigned n, unsigned step, u32 *hist, u16 *ns_of, unsigned min_ns);
extern unsigned rad_write_min_ns;
extern u32 rad_write_window, rad_write_hist[8], rad_write_repeats, rad_sid_hist[8], rad_sid_repeats;
/* Raw GPIO levels: IRQ (GPIO4) and NMI (GPIO0 with MPLEX_SEL low). */
void rad_lines(bool *irq, bool *nmi);
const rad_status &rad_get_status(void);
/* Pulse the C64's RESET line (~20 ms): resets SID, CIAs and the drives on
   the serial bus. The native 6510 stays halted by DMA. IRQs masked inside. */
void rad_reset_pulse(unsigned cycles = 20000);   /* length in C64 cycles */
/* True while the C64's RESET line is low. */
bool rad_reset_line(void);
/* RAD push button (GPIO3 through the LVC257 with MPLEX_SEL low). */
bool rad_button(void);
#endif
