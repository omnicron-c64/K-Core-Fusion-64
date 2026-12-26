/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef RK_USBWATCH_H
#define RK_USBWATCH_H
#include <circle/types.h>
struct usbwatch_stats { u32 rounds, changes, errors, max_us, scan_ms; };
extern usbwatch_stats usbwatch;
/* NEXT: nothing asked, call again at once. REMOVED: the device's driver is
   gone. ADDED: something new is there; rescan the bus shortly. */
enum usbwatch_event { USBWATCH_NONE, USBWATCH_NEXT, USBWATCH_REMOVED, USBWATCH_ADDED };
usbwatch_event usb_watch_step(void);
extern volatile unsigned usb_cancel_busy, usb_cancel_forced;
/* Test: takes the device in one port off the bus, as if it was pulled out
   (find_usb() brings it back). hub, port from 0. */
bool usb_watch_kick(unsigned hub, unsigned port, unsigned wait_us);
/* Last answers, for diagnosis: hub n = 0-3. Returns its number of ports. */
unsigned usb_watch_port(unsigned hub, unsigned port, u16 *fixed, u16 *status, u16 *change);
#endif
