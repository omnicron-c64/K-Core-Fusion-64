/* SPDX-License-Identifier: GPL-2.0-or-later
 * See stream.h. A task on core 0. A picture is packed right after its end
 * (the next one reaches the first visible line 1 ms later), then sent in
 * between everything else core 0 does. */
#include "stream.h"
#include "ucinet.h"
#include "../c64.h"
#include <circle/sched/scheduler.h>
#include <circle/sched/task.h>
#include <circle/timer.h>
#include <circle/util.h>

StreamStats stream_stats;
static const volatile u32 *s_seq;
static struct { char host[64]; u16 port; volatile u32 wish; bool on; } s_to[STREAMS];     /* wish counts the starts and stops */
static volatile bool s_sound_on;
enum { VIDEO = UCINET_STREAM, SOUND, PALETTE, QUEUE = 12, RING = 8192, LINES = 4, LINE = C64_FB_WIDTH / 4 };
static s16 s_ring[RING][2];
static volatile u32 s_put, s_got;

void stream_sound(const s16 *pcm, unsigned n)
{
    if (!s_sound_on) return;
    u32 p = s_put;
    if (p - s_got + n > RING) { stream_stats.sound_lost += n; return; }
    for (; n--; p++, pcm += 2) { s_ring[p % RING][0] = pcm[0]; s_ring[p % RING][1] = pcm[1]; }
    s_put = p;
}
static void put16(u8 *p, unsigned v) { p[0] = u8(v); p[1] = u8(v >> 8); }

struct Colours { u16 line; u32 rgb[16]; };
extern "C" { extern u32 rk_pal_rgb[256]; extern u8 rk_row_map[C64_FB_HEIGHT][16]; }

class StreamTask : public CTask {
    u8 pic[C64_FB_HEIGHT * LINE];
    Colours now[C64_FB_HEIGHT], sent[C64_FB_HEIGHT];
    unsigned colours = 0, colours_sent = 0, since = 0;
    u32 seen_wish[STREAMS] = {};
    u16 seq[STREAMS] = {}, frame = 0;

    bool open(unsigned i) { return s_to[i].on && ucinet_state(VIDEO + i) == 1; }
    void send(unsigned i, const u8 *d, unsigned n)
    {
        for (unsigned q; (q = ucinet_sending()) >= QUEUE; ) { if (q > stream_stats.queue_max) stream_stats.queue_max = q; CScheduler::Get()->Yield(); }
        if (!open(i)) return;
        if (ucinet_send(VIDEO + i, d, n) == int(n)) stream_stats.packets++; else stream_stats.failed++;
    }
    void sound()
    {
        while (s_sound_on && s_put - s_got >= 192) {
            u8 d[770];
            put16(d, seq[STREAM_SOUND]++);
            for (unsigned i = 0; i < 192; i++) memcpy(d + 2 + i * 4, s_ring[(s_got + i) % RING], 4);
            s_got = s_got + 192;
            send(STREAM_SOUND, d, sizeof d);
            stream_stats.sound++;
        }
    }
    /* The colours of each line, as far as they differ from the line above. */
    void get_colours(unsigned first, unsigned lines)
    {
        colours = 0;
        for (unsigned y = 0; y < lines; y++) {
            const u8 *map = rk_row_map[first + y];
            if (y && !memcmp(map, map - 16, 16)) continue;
            Colours &c = now[colours];
            c.line = u16(y);
            /* no entry: no pixel of the line has this colour */
            for (unsigned i = 0; i < 16; i++) c.rgb[i] = (map[i] ? rk_pal_rgb[map[i]] : c64_palette_rgb[i]) & 0xffffff;
            if (!y || memcmp(c.rgb, now[colours - 1].rgb, sizeof c.rgb)) colours++;
        }
    }
    static bool same(const Colours *a, const Colours *b, unsigned n)
    {
        for (; n--; a++, b++) if (a->line != b->line || memcmp(a->rgb, b->rgb, sizeof a->rgb)) return false;
        return true;
    }
    /* When they change, and once a second for those who join late. */
    void send_colours()
    {
        enum { EACH = 28 };                                     /* 12 + 28 * 50 bytes */
        if (!open(STREAM_PALETTE) || (++since < 50 && colours == colours_sent && same(now, sent, colours))) return;
        since = 0; colours_sent = colours; memcpy(sent, now, colours * sizeof *now);
        const unsigned parts = (colours + EACH - 1) / EACH;
        for (unsigned part = 0; part < parts; part++) {
            u8 d[12 + EACH * 50], *o = d + 12;
            const unsigned from = part * EACH, n = colours - from < EACH ? colours - from : unsigned(EACH);
            d[0] = 'K'; d[1] = 'P'; d[2] = 1; d[3] = u8(part); d[4] = u8(parts); d[5] = u8(n);
            put16(d + 6, frame); put16(d + 8, seq[STREAM_PALETTE]++); put16(d + 10, colours);
            for (unsigned i = from; i < from + n; i++) {
                put16(o, now[i].line); o += 2;
                for (u32 c : now[i].rgb) { *o++ = u8(c >> 16); *o++ = u8(c >> 8); *o++ = u8(c); }
            }
            send(STREAM_PALETTE, d, unsigned(o - d));
        }
        stream_stats.palettes++;
    }
    void picture()
    {
        const unsigned t0 = CTimer::GetClockTicks();
        /* NTSC: 240 lines with as much border above the text as below it */
        const unsigned lines = c64_ntsc ? 240 : 272, first = c64_ntsc ? 15 : 0;
        for (unsigned y = 0; y < lines; y++) {
            const u8 *s = c64_framebuffer[first + y];
            u8 *o = pic + y * LINE;
            for (unsigned x = 0; x < LINE; x++, s += 4) o[x] = u8((s[0] & 15) | s[2] << 4);
        }
        get_colours(first, lines);
        const unsigned t1 = CTimer::GetClockTicks();
        if (t1 - t0 > stream_stats.pack_us_max) stream_stats.pack_us_max = t1 - t0;
        send_colours();
        for (unsigned y = 0; y < lines && open(STREAM_VIDEO) && !changed(); y += LINES) {
            u8 d[12 + LINES * LINE];
            put16(d, seq[STREAM_VIDEO]++); put16(d + 2, frame); put16(d + 4, y | (y + LINES == lines ? 0x8000 : 0));
            put16(d + 6, 384); d[8] = LINES; d[9] = 4; put16(d + 10, 0);
            memcpy(d + 12, pic + y * LINE, LINES * LINE);
            send(STREAM_VIDEO, d, sizeof d);
            sound();
        }
        frame++;
        const unsigned us = CTimer::GetClockTicks() - t0;
        stream_stats.frames++; stream_stats.frame_us += us;
        if (us > stream_stats.frame_us_max) stream_stats.frame_us_max = us;
    }
    bool changed()
    {
        for (unsigned i = 0; i < STREAMS; i++) if (seen_wish[i] != s_to[i].wish) return true;
        return false;
    }
    void follow_wishes()
    {
        for (unsigned i = 0; i < STREAMS; i++) {
            if (seen_wish[i] == s_to[i].wish) continue;
            seen_wish[i] = s_to[i].wish;
            if (i == STREAM_SOUND) s_sound_on = false;
            ucinet_close(VIDEO + i);
            seq[i] = 0;
            if (i == STREAM_VIDEO) memset(&stream_stats, 0, sizeof stream_stats);
            if (!s_to[i].on) continue;
            ucinet_open(VIDEO + i, false, s_to[i].host, s_to[i].port);
            if (i == STREAM_SOUND) { s_got = s_put; s_sound_on = true; }
            if (i == STREAM_PALETTE) since = 50;
        }
    }
public:
    StreamTask() { SetName("stream"); }
    void Run() override
    {
        u32 seen = *s_seq;
        unsigned last = CTimer::GetClockTicks();
        for (;;) {
            follow_wishes();
            if (!s_to[0].on && !s_to[1].on && !s_to[2].on) { seen = *s_seq; CScheduler::Get()->MsSleep(50); continue; }
            sound();
            const u32 n = *s_seq;
            /* While the menu is open there are no new pictures. */
            const bool again = n == seen && CTimer::GetClockTicks() - last > 40000;
            if ((open(STREAM_VIDEO) || open(STREAM_PALETTE)) && (n != seen || again)) {
                if (again) stream_stats.repeated++; else stream_stats.skipped += n - seen - 1;
                seen = n; last = CTimer::GetClockTicks();
                picture();
            } else { if (!open(STREAM_VIDEO)) seen = n; CScheduler::Get()->Yield(); }
        }
    }
};
void stream_init(const volatile u32 *seq) { s_seq = seq; new StreamTask; }
bool stream_set(unsigned i, const char *to)
{
    static const u16 usual[STREAMS] = { 11000, 11001, 11003 };      /* 11002: the Ultimate's debug stream */
    if (to) {
        const char *c = strchr(to, ':');
        const unsigned n = c ? unsigned(c - to) : unsigned(strlen(to));
        unsigned port = 0;
        if (c) for (const char *p = c + 1; *p; p++) { if (*p < '0' || *p > '9' || port > 65535) return false; port = port * 10 + unsigned(*p - '0'); }
        else port = usual[i];
        if (!n || n >= sizeof s_to[i].host || !port || port > 65535) return false;
        memcpy(s_to[i].host, to, n); s_to[i].host[n] = 0; s_to[i].port = u16(port);
    }
    s_to[i].on = to != nullptr;
    s_to[i].wish = s_to[i].wish + 1;
    return true;
}
bool stream_running(unsigned i) { return s_to[i].on; }
