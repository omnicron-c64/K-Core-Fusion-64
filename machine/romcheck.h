/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef RK_ROMCHECK_H
#define RK_ROMCHECK_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* A drive ROM as romcopy.asm read it. */
typedef struct {
    const uint8_t *rom; unsigned bytes;     /* 16384 or 32768 */
    int drive;                              /* 1541, 1571, 1581; 0: not known */
    const char *what;                       /* for the screen */
    int proven;                             /* the checksum or a known version says it is right */
    char file[24];                          /* a name for it */
    uint32_t crc;
} romcheck;
/* d: 32 KB from $8000 (first $80) or 16 KB from $C000 (first $C0); lo, hi:
   how often the second read differed below and from $C000 on. 0: usable. */
int romcheck_look(const uint8_t *d, unsigned first, unsigned lo, unsigned hi, romcheck *r, const char **why);
void romcheck_other_name(romcheck *r);     /* drive-XXXXXXXX.rom, from the CRC */
#ifdef __cplusplus
}
#endif
#endif
