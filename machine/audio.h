/* SPDX-License-Identifier: GPL-2.0-or-later
 * Audio renderer (audio.cpp): SID 1 copy, Ultimate Audio sampler and the
 * emulated 1541's mechanical sounds. */
#ifndef RK_AUDIO_H
#define RK_AUDIO_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    unsigned long long frames;  /* samples rendered */
    unsigned stalls;            /* the emulation stopped (menu, loading) */
    unsigned resyncs;           /* the delay was too far off: jumped */
    unsigned lag_us;            /* current delay behind the emulation */
    unsigned late_writes;       /* register writes that arrived after their time */
    unsigned refills;           /* the delay had become too short: made 30 ms again */
} audio_stats;

void audio_init(unsigned sample_rate);
/* SID 1 copy on/off, its model (0 = 6581, 1 = 8580), sampler voices on/off. */
void audio_set(int sid1_on, int model_8580, int sampler_on);
/* SID groups (xsid.h; 0 = SID 1, 1 = SID 2, 2 = a tune's SID 3): model (0 = 6581, 1 = 8580),
   volume 0-30 (off, -42, -36, -30, -27, -24, then -18 ... +6 dB in steps of 1;
   24 = 0 dB), panning 0-10
   (left ... 5 = centre ... right). SID 1's model is also set by audio_set. */
void audio_set_group(unsigned group, int model_8580, int volume, int pan);
/* Sounds of the emulated 1541: 0 off, 1 low, 2 medium (VICE's level), 3 high. */
void audio_set_drive(int volume);
/* frames stereo samples (left, right) into lr. Returns frames. */
unsigned audio_render(int16_t *lr, unsigned frames);
void audio_get_stats(audio_stats *s);

#ifdef __cplusplus
}
#endif
#endif
