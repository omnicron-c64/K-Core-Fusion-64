/* SPDX-License-Identifier: GPL-2.0-or-later
 * The C64's picture and sound over the network (UDP), in the format of the
 * Ultimate 64's data streams, so that its viewers can show them:
 * https://1541u-documentation.readthedocs.io/en/latest/data_streams.html
 * Video: 384x272 (NTSC 384x240), 4 lines in each packet of 780 bytes.
 * Sound: 192 stereo samples in each packet of 770 bytes, here 48000 Hz.
 * Palette, our own: the colours of the picture that follows, from line to line
 * (docs/STREAMS.md). */
#pragma once
#include <circle/types.h>

struct StreamStats {
    u32 frames, skipped, repeated;      /* pictures sent, left out (too slow), sent again (menu) */
    u32 packets, failed, sound, sound_lost, palettes;
    u32 queue_max, frame_us_max, pack_us_max;
    u64 frame_us;                       /* all pictures together */
};
extern StreamStats stream_stats;
void stream_init(const volatile u32 *frame_seq);
enum { STREAM_VIDEO, STREAM_SOUND, STREAM_PALETTE, STREAMS };
/* to: "address" or "address:port"; nullptr stops the stream. */
bool stream_set(unsigned which, const char *to);
bool stream_running(unsigned which);
/* What is being played, from the sound interrupt: frames of left and right. */
void stream_sound(const s16 *pcm, unsigned frames);
