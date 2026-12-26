/* SPDX-License-Identifier: GPL-2.0-or-later
 * USB sticks that answer but are not ready yet (see usbmass.sh). */
#ifndef RK_UMSDWAIT_H
#define RK_UMSDWAIT_H
#include <circle/types.h>
class CUSBBulkOnlyMassStorageDevice;
extern unsigned umsd_tries, umsd_delay;          /* asks this often minus one; ms before each */
extern u8 umsd_inquiry[36], umsd_sense[18];      /* last answers: names at 8 and 16; error at 2, 12, 13 */
boolean umsd_wait(CUSBBulkOnlyMassStorageDevice *d);
void umsd_forget(CUSBBulkOnlyMassStorageDevice *d);
/* Asks one waiting stick again. True: it is ready now. */
bool umsd_again();
struct umsd_stats { u32 waiting, asked, ready, gave_up; };
extern umsd_stats umsd_stat;
#endif
