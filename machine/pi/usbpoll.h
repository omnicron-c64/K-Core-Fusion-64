/* SPDX-License-Identifier: GPL-3.0-or-later
 * Keyboard and mouse polls that fail. Circle starts the next one at once,
 * so a device that was pulled out is asked about 1000 times a second until
 * its driver is deleted. Here: after a few failures in a row the polls stop,
 * and core 0's main loop tries again every 100 ms (usb_poll_again()).
 * tools/build_machine.sh puts the calls into Circle's lib/usb/usbhiddevice.cpp. */
#ifndef RK_USBPOLL_H
#define RK_USBPOLL_H
class CUSBHIDDevice;
bool usb_poll_go(CUSBHIDDevice *d, bool good);   /* interrupt: start the next poll? */
void usb_poll_forget(CUSBHIDDevice *d);          /* the driver is going */
void usb_poll_again();                           /* main loop */
extern volatile bool usb_poll_calm;              /* test: false = as Circle does it */
extern volatile unsigned usb_poll_errors, usb_poll_stops;
#endif
