/* SPDX-License-Identifier: GPL-2.0-or-later
 * Progress marks of the hand-over between two kernels (LAN RAM boot), kept
 * in memory that neither kernel uses and that a watchdog reset leaves
 * alone, and a watchdog that restarts the Pi from its SD card when a
 * hand-over hangs (unproven: it did not recover the one hang seen, in 2.45).
 * GET /bootlog shows the marks. */
#ifndef RK_BOOTLOG_H
#define RK_BOOTLOG_H
#include <circle/types.h>
#include <circle/string.h>
enum {
    BL_LEAVE = 1, BL_CORES_PARKED, BL_ARMED,              /* old kernel */
    BL_NO_EMMC, BL_NO_NET, BL_NO_USB, BL_NO_LOGGER, BL_NO_TIMER, BL_NO_SCREEN, BL_MAIN_END,
    BL_MAIN = 20, BL_KERNEL, BL_SCREEN, BL_RAD, BL_CLOCK, BL_IRQ, BL_SD, BL_USB, BL_NET, BL_VOLUMES,   /* new kernel */
    BL_CORE3, BL_READY = 32, BL_TAKEN, BL_RUNNING
};
void boot_mark(unsigned step);
void boot_watchdog(bool on);      /* on: about 15 s from now; every boot_mark() starts it again */
void boot_log(CString *out);
/* The HDMI sound's DMA channel runs by itself in a circle, through two
   control blocks in memory. Left running, it goes on while the next kernel
   puts other things there, and then writes anywhere: black screens after
   some RAM boots (up to 2.46). The old kernel stops it before it leaves,
   the new one stops one that an older version left running. */
void boot_stop_sound_dma();
/* A member of the Kernel class: marks when the members after it are gone. */
struct BootMark { unsigned step; ~BootMark() { boot_mark(step); } };
#endif
