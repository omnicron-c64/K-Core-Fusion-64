/* SPDX-License-Identifier: GPL-2.0-or-later
 * .tap files, see tape.h. Each entry is the time between two falling edges:
 * a byte in units of 8 cycles, or 0 and, from version 1 on, 3 bytes with the
 * number of cycles. Version 2 has an entry for each half of a wave. */
#include "tape.h"
#include <string.h>

#define SPIN 32000u                        /* cycles until the motor has started or stopped */
#define GAP 20000u                         /* a pause of unknown length (version 0) */

static const uint8_t *data; static unsigned size, pos;
static unsigned version, own_hz, c64_rate;
static uint64_t played, length;            /* in the file's cycles */
static uint64_t edge, frac;                /* cycles from the last edge to the next, 0: read one first */
static uint64_t from;                      /* the clock at which that many cycles were left */
static uint64_t stop_at = TAPE_NEVER;      /* the motor runs down */
static bool motor, turning;                /* switched on; the tape moves */
bool tape_in, tape_pressed;
uint64_t tape_next = TAPE_NEVER;

static int no(char *err, unsigned en, const char *why)
{
    if (en) { strncpy(err, why, en - 1); err[en - 1] = 0; }
    return -1;
}
static unsigned rate_of(uint8_t video) { return video == 1 ? 1022727 : 985248; }

/* One entry at *p; false at the end. */
static bool entry(const uint8_t *d, unsigned n, unsigned v, unsigned *p, uint32_t *cycles)
{
    if (*p >= n) return false;
    const uint8_t b = d[(*p)++];
    if (b) { *cycles = b * 8u; return true; }
    if (!v) { *cycles = GAP; return true; }
    if (n - *p < 3) { *p = n; return false; }
    *cycles = d[*p] | d[*p + 1] << 8 | (uint32_t)d[*p + 2] << 16;
    *p += 3;
    if (!*cycles) *cycles = 1;
    return true;
}
/* From one falling edge to the next. */
static bool wave(const uint8_t *d, unsigned n, unsigned v, unsigned *p, uint32_t *cycles)
{
    uint32_t half = 0;
    if (!entry(d, n, v, p, cycles)) return false;
    if (v == 2 && entry(d, n, v, p, &half)) *cycles += half;
    return true;
}

int tape_check(const uint8_t *d, unsigned n, char *err, unsigned en)
{
    if (n >= 12 && !memcmp(d, "C16-TAPE-RAW", 12)) return no(err, en, "This tape is for the C16 or Plus/4.");
    if (n < 21 || memcmp(d, "C64-TAPE-RAW", 12)) return no(err, en, "This is not a TAP file.");
    if (d[12] > 2) return no(err, en, "This kind of TAP file is not known.");
    if (d[13]) return no(err, en, d[13] == 1 ? "This tape is for the VIC-20." : "This tape is for another computer.");
    return 0;
}

int tape_insert(const uint8_t *d, unsigned n, unsigned hz, char *err, unsigned en)
{
    if (tape_check(d, n, err, en)) return -1;
    tape_remove();
    const uint32_t said = d[16] | d[17] << 8 | (uint32_t)d[18] << 16 | (uint32_t)d[19] << 24;
    data = d + 20; size = n - 20;
    if (said && said < size) size = said;
    version = d[12]; own_hz = rate_of(d[14]); c64_rate = hz;
    length = 0;
    uint32_t c;
    for (unsigned p = 0; wave(data, size, version, &p, &c); ) length += c;
    pos = 0; played = 0; edge = frac = 0;
    tape_in = true;
    return 0;
}
void tape_remove(void)
{
    tape_in = tape_pressed = turning = false; tape_next = stop_at = TAPE_NEVER; edge = 0;
}

static void plan(void)
{
    if (!turning) { tape_next = motor && tape_pressed ? from : TAPE_NEVER; return; }
    tape_next = from + edge;
    if (stop_at < tape_next) tape_next = stop_at;
}
static bool next_wave(void)
{
    uint32_t c;
    if (!wave(data, size, version, &pos, &c)) return false;
    played += c;
    const uint64_t scaled = (uint64_t)c * c64_rate + frac;       /* a PAL tape in an NTSC C64: the same time */
    if (own_hz == c64_rate) edge = c; else { edge = scaled / own_hz; frac = scaled % own_hz; }
    if (!edge) edge = 1;
    return true;
}
/* The tape stands still from clk on. */
static void halt(uint64_t clk)
{
    if (turning) { const uint64_t gone = clk > from ? clk - from : 0; edge = gone < edge ? edge - gone : 1; }
    turning = false; stop_at = TAPE_NEVER;
}

void tape_motor(bool on, uint64_t clk)
{
    if (on == motor) return;
    motor = on;
    if (!tape_in) return;
    if (on) { if (turning) stop_at = TAPE_NEVER; else from = clk + SPIN; }
    else if (turning) stop_at = clk + SPIN;
    plan();
}
void tape_play(bool down, uint64_t clk)
{
    if (!tape_in || down == tape_pressed) return;
    if (down && pos >= size && !edge) { pos = 0; played = 0; }       /* at the end: from the start */
    tape_pressed = down;
    if (down) from = clk + SPIN; else halt(clk);
    plan();
}
void tape_seek(unsigned ms, uint64_t clk)
{
    if (!tape_in) return;
    const uint64_t to = (uint64_t)ms * own_hz / 1000;
    uint32_t c; unsigned p = 0;
    pos = 0; played = 0; edge = frac = 0;
    while (played < to) { const unsigned at = p; if (!wave(data, size, version, &p, &c)) { pos = at; break; } played += c; pos = p; }
    turning = false; stop_at = TAPE_NEVER; from = clk + SPIN;
    plan();
}

bool tape_event(uint64_t clk)
{
    if (!turning) {
        turning = true; stop_at = TAPE_NEVER; from = clk;
        if (!edge && !next_wave()) { turning = false; tape_pressed = false; }
        plan();
        return false;
    }
    if (stop_at <= clk && stop_at < from + edge) { halt(stop_at); plan(); return false; }
    from += edge;
    edge = 0;
    if (!next_wave()) { turning = false; tape_pressed = false; stop_at = TAPE_NEVER; }      /* the button comes up */
    plan();
    return true;
}

void tape_get_status(tape_status *s)
{
    memset(s, 0, sizeof *s);
    s->in = tape_in; s->play = tape_pressed; s->motor = turning;
    if (!tape_in) return;
    s->ms = (unsigned)(played * 1000 / own_hz); s->length_ms = (unsigned)(length * 1000 / own_hz);
}
