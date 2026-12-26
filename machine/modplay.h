/* SPDX-License-Identifier: GPL-2.0-or-later
 * .mod files (ProTracker and relatives, 1 to 32 channels) and OctaMED's
 * .med files (MMD0 to MMD3, 1 to 64 tracks). The Pi plays and
 * mixes them; the C64 shows the screen and reads the keys. */
#ifndef RK_MODPLAY_H
#define RK_MODPLAY_H
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOD_FILE_MAX (4u * 1024 * 1024)
#define MOD_CHANNELS 64

/* 0, or -1 and why. */
int mod_check(const uint8_t *d, unsigned n, char *err, unsigned en);
/* The file stays in the caller's memory until mod_stop. Only takes note. */
int mod_open(const uint8_t *d, unsigned n, unsigned rate, char *err, unsigned en);
/* BASIC is ready: put the C64's part there. keys: what to type to start it. */
void mod_begin(uint8_t *ram, char keys[12]);
/* Once per frame, between two instructions of the 6510: keys and screen. */
void mod_frame(uint8_t *ram, uint8_t *color);
void mod_stop(void);                       /* another program or a reset */
extern volatile bool mod_playing;          /* from mod_open to mod_stop */
/* In the sound interrupt: adds the music to frames stereo values. */
void mod_mix(int16_t *lr, unsigned frames);

typedef struct { char title[21]; unsigned channels, positions, position, pattern, row, speed, tempo, ms, length_ms; bool paused; } mod_status;
void mod_get_status(mod_status *s);

#ifdef __cplusplus
}
#endif
#endif
