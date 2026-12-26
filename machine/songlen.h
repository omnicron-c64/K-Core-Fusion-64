/* SPDX-License-Identifier: GPL-2.0-or-later
 * Song lengths from the High Voltage SID Collection's Songlengths.md5:
 * lines "md5 of the .sid file=1:17 0:56.93 ...", one length per song. */
#ifndef RK_SONGLEN_H
#define RK_SONGLEN_H
#include <stdint.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char want[32];                 /* the MD5 in hex */
    uint8_t state;                 /* the list comes in pieces */
    unsigned pos;
    uint32_t part, ms; unsigned digits;
    unsigned songs;                /* found */
    uint32_t len[256];             /* ms */
} songlen;

void songlen_begin(songlen *s, const uint8_t *file, unsigned n);
/* The next piece of the list. true: found and complete. */
bool songlen_feed(songlen *s, const char *d, unsigned n);
/* After the last piece: the number of songs found. */
unsigned songlen_end(songlen *s);

#ifdef __cplusplus
}
#endif
#endif
