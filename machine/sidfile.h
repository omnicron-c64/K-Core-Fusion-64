/* SPDX-License-Identifier: GPL-2.0-or-later
 * .sid files (PSID and RSID): reads the header, puts the tune and a small
 * player (sidplay.asm) into the C64's RAM. */
#ifndef RK_SIDFILE_H
#define RK_SIDFILE_H
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SID_FILE_MAX (65536 + 128)

typedef struct {
    bool rsid, basic;              /* basic: a BASIC program, started with RUN */
    unsigned version;
    uint16_t load, end, init, play;/* end: last address */
    unsigned songs, start;         /* start: 1 ... songs */
    uint32_t speed;                /* bit n: song n + 1 is timed by CIA 1 */
    bool ntsc;                     /* made for 60 Hz only */
    uint8_t free_page, free_pages; /* 0: only the tune's own addresses are used, $ff: nothing is free */
    uint16_t sid2, sid3;           /* 0 = none */
    int8_t model[3];               /* 0 = 6581, 1 = 8580, -1 = not said */
    const uint8_t *data;           /* into the file */
    char name[33], author[33], released[33];     /* Latin-1 */
} sid_tune;

bool sid_is(const uint8_t *d, unsigned n);
/* 0, or -1 and why. */
int sid_parse(const uint8_t *d, unsigned n, sid_tune *t, char *err, unsigned en);

/* The file stays in the caller's memory while the tune plays. song: 1 ...,
   0 = the tune's own choice. Only takes note; 0, or -1 and why. */
int sid_open(const uint8_t *d, unsigned n, unsigned song, char *err, unsigned en);
/* BASIC is ready: put the player there. keys: what to type to start it. */
void sid_begin(uint8_t *ram, char keys[12]);
/* How long the songs are (ms), after sid_open: at its end a song makes way for
   the next one, the last one for the first. A tune with one song plays on. */
void sid_lengths(const uint32_t *ms, unsigned n);
/* Once per frame, between two instructions of the 6510, which is at pc.
   Not -1: it has to go on at that address. */
int sid_frame(uint8_t *ram, uint16_t pc);
void sid_stop(void);               /* another program or a reset */
extern bool sid_playing;           /* from sid_open to sid_stop */
extern sid_tune sid_now;
unsigned sid_song(const uint8_t *ram);     /* the one playing, 1 ... */

#ifdef __cplusplus
}
#endif
#endif
