/* SPDX-License-Identifier: GPL-2.0-or-later
 * What the players share: modplay.c (.mod, the mixer, the screen) and
 * medplay.c (OctaMED). */
#ifndef RK_MODPLAY_INT_H
#define RK_MODPLAY_INT_H
#include "modplay.h"

#define PAULA 3546895u                     /* sample values per second at period 1 */
#define MOD_POSITIONS 2048

typedef struct { const int8_t *data; uint32_t len, loop, loop_len; uint8_t volume; int8_t fine; char name[41]; } sample;
typedef struct {
    const uint8_t *patterns, *order;
    unsigned channels, positions, count, samples, restart;
    bool pairs, wide, pan8;                /* pairs: FLT8, two patterns of 4; wide: more than 3 octaves */
    bool med;                              /* OctaMED: medplay.c has the notes */
    char title[41];
    sample s[64];
} song;

typedef struct {                           /* one sound channel */
    const int8_t *p, *next; uint32_t len, next_len;        /* in values */
    uint64_t pos, step;                    /* values << 32 */
    int vol, target;                       /* << 8; follows the target within a millisecond: no clicks */
    int pan;                               /* 0 left ... 256 right */
    /* OctaMED only: */
    uint32_t right;                        /* stereo samples: bytes from the left half to the right one */
    bool wide;                             /* 16 bits, high byte first */
    bool back;                             /* the first piece plays backwards */
    bool fold, next_fold;                  /* loop there and back: len is both ways */
} voice;

typedef struct {
    const sample *smp; unsigned ins;
    int volume, period, want, fine, note;
    uint8_t cmd, par, slide, vib, vib_pos, vib_wave, trem, trem_pos, trem_wave, offset, loop_row, loops;
    bool gliss, waits;
    int out_period, out_volume;
} channel;

typedef struct {
    channel c[MOD_CHANNELS];
    unsigned pos, row, tick, speed, tempo, delay;
    int jump, brk;                         /* where to go after this row, -1: nothing */
    bool looped, ended;
    uint32_t left; uint32_t left_frac;     /* output samples until the next tick */
    uint64_t played;                       /* output samples */
} player;

extern const uint16_t mod_periods[60];
int mod_no(char *err, unsigned en, const char *why);
void mod_name(char *to, const uint8_t *p, unsigned n);
int mod_sine(unsigned pos);                /* 64 steps, -255 ... 255 */

/* The file as a song; s gets what the screen shows. keep: for med_tick. */
int med_parse(const uint8_t *d, unsigned n, song *s, bool keep, char *err, unsigned en);
void med_rewind(player *p, voice *v, unsigned pos, bool first);   /* v: null while the length is measured */
void med_tick(player *p, voice *v, unsigned rate);
unsigned med_rows(unsigned pos);
unsigned med_block(unsigned pos);
bool med_loops(const player *p);           /* a line comes again on purpose */
#endif
