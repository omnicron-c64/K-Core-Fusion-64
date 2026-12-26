/* SPDX-License-Identifier: GPL-2.0-or-later
 * The FatFs drives (diskio.cpp). Names: SD:, TEMP:, USB0: to USB3: */
#ifndef RK_VOLUMES_H
#define RK_VOLUMES_H
enum { VOL_SD, VOL_TEMP, VOL_USB0, VOL_COUNT = 6 };
#include <circle/types.h>
#define VOL_RAM_BYTES (64u << 20)
bool vol_ram_start(void);
bool vol_present(unsigned volume);
bool vol_opened(unsigned volume);      /* FatFs already uses it */
extern unsigned vol_usb_errors;
/* "Store everything now" sent to USB sticks after files are written. */
struct vol_store_stats { u32 done, refused, failed, max_us; };
extern vol_store_stats vol_store;
/* SD card accesses that failed, the last of them, and what repeating did. */
struct vol_retry_stats { u32 errors, helped, gave_up, sector, count, write; };
extern vol_retry_stats vol_retry;
extern char ff_notes[1600];
/* Load test: read the next 32 KB of the drive's first 64 MB (never writes). */
bool vol_test_read(unsigned volume);
/* How a stick is formatted, from its first sectors. */
struct vol_format { u8 signature, type[4], gpt; u32 start[4]; char oem[4][9], fat32[4][9]; };
bool vol_describe(unsigned volume, vol_format *f);
#endif
