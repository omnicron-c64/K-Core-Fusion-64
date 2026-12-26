/* SPDX-License-Identifier: GPL-2.0-or-later
 * .mod player, after the behaviour of ProTracker 2 on a PAL Amiga: see
 * modplay.h. A voice works as one of the Amiga's sound channels: it plays
 * a piece of memory and then goes on with the piece set by then, the loop. */
#include "modplay_int.h"
#include <string.h>

#define ROWS 64

static song sg;
static player pl;
static voice vc[MOD_CHANNELS];
static unsigned rate = 48000;
static uint32_t length_ms, start_ms[MOD_POSITIONS];  /* when each position is reached first */
static uint8_t seen[65536];               /* a bit for each row of each position */
volatile bool mod_playing;
static volatile bool mixing, paused;
static volatile int go_to = -1;            /* key: play from this position */

static unsigned state, still, top;         /* state 0: not started, 1: started, 2: the screen is there */

/* Three octaves from C-1 as in ProTracker, one below and one above. */
const uint16_t mod_periods[60] = {
    1712, 1616, 1524, 1440, 1356, 1280, 1208, 1140, 1076, 1016, 960, 906,
    856, 808, 762, 720, 678, 640, 604, 570, 538, 508, 480, 453,
    428, 404, 381, 360, 339, 320, 302, 285, 269, 254, 240, 226,
    214, 202, 190, 180, 170, 160, 151, 143, 135, 127, 120, 113,
    107, 101, 95, 90, 85, 80, 75, 71, 67, 63, 60, 56,
};
/* 2^(-n/96) * 65536 for the finetune, n = -8 ... 7 eighths of a semitone */
static const uint32_t tune[16] = { 69433, 68933, 68438, 67945, 67456, 66971, 66489, 66011, 65536, 65065, 64596, 64132, 63670, 63212, 62757, 62306 };
static int period_of(int note, int fine)
{
    if (note < 0) note = 0;
    if (note > 59) note = 59;
    return fine ? (int)((mod_periods[note] * (uint64_t)tune[fine + 8] + 32768) >> 16) : mod_periods[note];
}
static int note_of(int period)
{
    int n = 0;
    while (n < 59 && mod_periods[n + 1] * 2 >= period * 2 - (mod_periods[n] - mod_periods[n + 1])) n++;
    return n;
}
static int limit(int p)
{
    const int lo = sg.wide ? 28 : 113, hi = sg.wide ? 3424 : 856;
    return p < lo ? lo : p > hi ? hi : p;
}

/* ---- the file ---- */
static unsigned be16(const uint8_t *p) { return p[0] * 256u + p[1]; }
int mod_no(char *err, unsigned en, const char *why)
{
    if (en) { strncpy(err, why, en - 1); err[en - 1] = 0; }
    return -1;
}
void mod_name(char *to, const uint8_t *p, unsigned n)
{
    for (unsigned i = 0; i < n; i++) to[i] = p[i] >= 0x20 && p[i] < 0x7f ? (char)p[i] : ' ';
    while (n && to[n - 1] == ' ') n--;
    to[n] = 0;
}
static bool digit(uint8_t c) { return c >= '0' && c <= '9'; }

static int parse(const uint8_t *d, unsigned n, song *s, char *err, unsigned en)
{
    if (n >= 4 && (!memcmp(d, "MMD", 3) || (!memcmp(d, "MED", 3) && d[3] < 5))) return med_parse(d, n, s, s == &sg, err, en);
    memset(s, 0, sizeof *s);
    s->samples = 31;
    if (n >= 1084) {
        const uint8_t *m = d + 1080;
        if (!memcmp(m, "M.K.", 4) || !memcmp(m, "M!K!", 4) || !memcmp(m, "M&K!", 4) || !memcmp(m, "N.T.", 4) || !memcmp(m, "FLT4", 4)) s->channels = 4;
        else if (!memcmp(m, "FLT8", 4)) { s->channels = 8; s->pairs = true; }
        else if (!memcmp(m, "CD81", 4) || !memcmp(m, "OKTA", 4) || !memcmp(m, "OCTA", 4)) s->channels = 8;
        else if (!memcmp(m + 1, "CHN", 3) && digit(m[0])) s->channels = m[0] - '0';
        else if (!memcmp(m, "TDZ", 3) && digit(m[3])) s->channels = m[3] - '0';
        else if (digit(m[0]) && digit(m[1]) && m[2] == 'C' && (m[3] == 'H' || m[3] == 'N')) s->channels = (m[0] - '0') * 10u + m[1] - '0';
        if (s->channels > 32) return mod_no(err, en, "This MOD file has more than 32 channels.");
    }
    if (!s->channels) { s->samples = 15; s->channels = 4; }       /* Soundtracker, or no MOD file */
    const unsigned table = 20 + s->samples * 30, start = table + 130 + (s->samples == 31 ? 4 : 0);
    if (n < start + 1024) return mod_no(err, en, "This is not a MOD file.");
    s->positions = d[table]; s->order = d + table + 2;
    if (!s->positions || s->positions > 128) return mod_no(err, en, "This is not a MOD file.");
    uint32_t total = 0;
    for (unsigned i = 0; i < s->samples; i++) {
        const uint8_t *h = d + 20 + i * 30;
        if (s->samples == 15 && (h[24] > 15 || h[25] > 64 || be16(h + 22) > 0x8000)) return mod_no(err, en, "This is not a MOD file.");
        total += be16(h + 22) * 2u;
    }
    if (s->samples == 15 && (!total || total > n)) return mod_no(err, en, "This is not a MOD file.");
    /* The number of patterns is not in the file. Entries behind the song's
       end count too, unless the file is too short for that. */
    unsigned most = 0, used = 0;
    for (unsigned i = 0; i < 128; i++) {
        const unsigned o = s->order[i] + (s->pairs ? 1u : 0u);
        if (o > most) most = o;
        if (i < s->positions && o > used) used = o;
    }
    const unsigned size = s->pairs ? 1024 : s->channels * 256;
    if (start + (uint64_t)(most + 1) * size + (total ? 2 : 0) > n || (start + (uint64_t)(most + 1) * size + total > n && start + (uint64_t)(used + 1) * size + total <= n)) most = used;
    s->count = most + 1;
    if (start + (uint64_t)s->count * size > n) return mod_no(err, en, "This MOD file is not complete.");
    s->patterns = d + start;
    s->pan8 = s->channels != 4;
    s->restart = s->channels != 4 && d[table + 1] < s->positions ? d[table + 1] : 0;
    for (unsigned p = 0; p < s->count * size; p += 4) {
        const unsigned v = (s->patterns[p] & 15) * 256u + s->patterns[p + 1];
        if (v && (v < 113 || v > 856)) { s->wide = true; break; }
    }
    mod_name(s->title, d, 20);
    uint32_t at = start + s->count * size;
    for (unsigned i = 0; i < s->samples; i++) {
        const uint8_t *h = d + 20 + i * 30;
        sample *m = &s->s[i + 1];
        mod_name(m->name, h, 22);
        m->data = (const int8_t *)d + at;
        m->len = be16(h + 22) * 2u;
        if (m->len > n - at) m->len = (n - at) & ~1u;
        at += m->len;
        m->fine = (int8_t)((h[24] & 15) ^ 8) - 8;
        m->volume = h[25] > 64 ? 64 : h[25];
        m->loop = be16(h + 26) * (s->samples == 15 ? 1u : 2u);
        m->loop_len = be16(h + 28) * 2u;
        /* Some old files count the loop's start in bytes. */
        if (m->loop + m->loop_len > m->len && m->loop / 2 + m->loop_len <= m->len) m->loop /= 2;
        if (m->loop >= m->len) m->loop = m->loop_len = 0;
        if (m->loop + m->loop_len > m->len) m->loop_len = m->len - m->loop;
        if (m->loop_len <= 2) m->loop = m->loop_len = 0;
    }
    return 0;
}
int mod_check(const uint8_t *d, unsigned n, char *err, unsigned en) { static song t; return parse(d, n, &t, err, en); }

/* ---- the notes ---- */
static const uint8_t sine[32] = { 0, 24, 49, 74, 97, 120, 141, 161, 180, 197, 212, 224, 235, 244, 250, 253, 255, 253, 250, 244, 235, 224, 212, 197, 180, 161, 141, 120, 97, 74, 49, 24 };
static int wave(unsigned kind, unsigned pos)
{
    const unsigned p = pos & 31;
    const int v = (kind & 3) == 0 ? sine[p] : (kind & 3) == 1 ? (int)(pos & 32 ? 255 - p * 8 : p * 8) : 255;
    return pos & 32 ? -v : v;
}
int mod_sine(unsigned pos) { return wave(0, pos); }

/* v: null while only the length is measured. */
static void set_loop(voice *v, const sample *m)
{
    if (!v) return;
    v->next = m->data + m->loop; v->next_len = m->loop_len;
}
static void trigger(channel *c, voice *v, uint32_t offset)
{
    if (!v || !c->smp) return;
    const sample *m = c->smp;
    const uint32_t len = m->loop ? m->loop + m->loop_len : m->len;    /* as ProTracker */
    if (offset >= len) { v->p = m->data + m->loop; v->len = m->loop_len; }
    else { v->p = m->data + offset; v->len = len - offset; }
    v->pos = 0;
    set_loop(v, m);
}
static void volume_slide(channel *c)
{
    if (c->par >> 4) c->volume += c->par >> 4; else c->volume -= c->par & 15;
    if (c->volume > 64) c->volume = 64;
    if (c->volume < 0) c->volume = 0;
}
static void glide(channel *c)
{
    if (!c->want || !c->period) return;
    if (c->period < c->want) { c->period += c->slide; if (c->period >= c->want) { c->period = c->want; c->want = 0; } }
    else { c->period -= c->slide; if (c->period <= c->want) { c->period = c->want; c->want = 0; } }
    c->out_period = c->period;
    if (c->gliss) {
        int n = 0;
        while (n < 59 && period_of(n, c->fine) > c->period) n++;
        c->out_period = period_of(n, c->fine);
    }
}
static void vibrato(channel *c)
{
    c->out_period = c->period + (wave(c->vib_wave, c->vib_pos) * (c->vib & 15)) / 128;
    c->vib_pos = (uint8_t)((c->vib_pos + (c->vib >> 4)) & 63);
}
static void tremolo(channel *c)
{
    int v = c->volume + (wave(c->trem_wave, c->trem_pos) * (c->trem & 15)) / 64;
    c->out_volume = v < 0 ? 0 : v > 64 ? 64 : v;
    c->trem_pos = (uint8_t)((c->trem_pos + (c->trem >> 4)) & 63);
}
static void note_on(channel *c, voice *v)
{
    if (!c->smp) return;
    c->period = period_of(c->note, c->fine);
    c->want = 0;
    if (!(c->vib_wave & 4)) c->vib_pos = 0;
    if (!(c->trem_wave & 4)) c->trem_pos = 0;
    trigger(c, v, c->cmd == 9 ? c->offset * 256u : 0);
}

static void row_start(player *p, voice *voices)
{
    const unsigned size = sg.pairs ? 4 : sg.channels;
    unsigned pat = sg.order[p->pos];
    if (pat >= sg.count) pat = 0;
    for (unsigned i = 0; i < sg.channels; i++) {
        channel *c = &p->c[i];
        voice *v = voices ? &voices[i] : 0;
        const uint8_t *e = sg.patterns + ((pat + (sg.pairs ? i / 4 : 0)) * ROWS + p->row) * size * 4 + (sg.pairs ? i % 4 : i) * 4;
        const unsigned period = (e[0] & 15) * 256u + e[1], ins = (e[0] & 0xf0) | e[2] >> 4;
        c->cmd = e[2] & 15; c->par = e[3];
        const unsigned x = c->par >> 4, y = c->par & 15;
        if (ins && ins <= sg.samples) {
            c->ins = ins; c->smp = &sg.s[ins];
            c->fine = c->smp->fine; c->volume = c->smp->volume;
            set_loop(v, c->smp);
        }
        if (c->cmd == 9 && c->par) c->offset = c->par;
        if (c->cmd == 0xe && x == 5) c->fine = (int)(y ^ 8) - 8;
        c->waits = false;
        if (period) {
            const int n = note_of((int)period);
            if ((c->cmd == 3 || c->cmd == 5) && c->period) { c->want = period_of(n, c->fine); if (c->want == c->period) c->want = 0; }
            else {
                c->note = n;
                if (c->cmd == 0xe && x == 0xd && y) c->waits = true; else note_on(c, v);
            }
        }
        c->out_period = c->period;
        if (c->cmd != 7 || ins) c->out_volume = c->volume;        /* a tremolo's last volume stays */
        switch (c->cmd) {
        case 0x3: if (c->par) c->slide = c->par; break;
        case 0x4: if (x) c->vib = (uint8_t)((c->vib & 15) | x << 4); if (y) c->vib = (uint8_t)((c->vib & 0xf0) | y); break;
        case 0x7: if (x) c->trem = (uint8_t)((c->trem & 15) | x << 4); if (y) c->trem = (uint8_t)((c->trem & 0xf0) | y); break;
        case 0x8: if (sg.pan8 && v) v->pan = c->par >= 0x80 ? c->par + 1 : c->par; break;
        case 0xb: p->jump = c->par < sg.positions ? c->par : 0; p->brk = 0; break;
        case 0xc: c->volume = c->par > 64 ? 64 : c->par; break;
        case 0xd: p->brk = (int)(x * 10 + y); if (p->brk > 63) p->brk = 0; break;
        case 0xf: if (c->par >= 32) p->tempo = c->par; else if (c->par) p->speed = c->par; break;
        case 0xe:
            switch (x) {
            case 0x1: c->period = limit(c->period - (int)y); break;
            case 0x2: c->period = limit(c->period + (int)y); break;
            case 0x3: c->gliss = y != 0; break;
            case 0x4: c->vib_wave = (uint8_t)y; break;
            case 0x6:
                if (!y) c->loop_row = (uint8_t)p->row;
                else if (c->loops != 0 ? --c->loops != 0 : (c->loops = (uint8_t)y) != 0) { p->brk = c->loop_row; p->looped = true; }
                break;
            case 0x7: c->trem_wave = (uint8_t)y; break;
            case 0x8: if (sg.pan8 && v) v->pan = (int)(y * 256 / 15); break;
            case 0xa: c->volume = c->volume + (int)y > 64 ? 64 : c->volume + (int)y; break;
            case 0xb: c->volume = c->volume < (int)y ? 0 : c->volume - (int)y; break;
            case 0xc: if (!y) c->volume = 0; break;
            case 0xe: if (!p->delay) p->delay = y + 1; break;
            }
        }
        if (c->cmd == 0xc || c->cmd == 0xe) { c->out_period = c->period; c->out_volume = c->volume; }
    }
}
static void row_goes_on(player *p, voice *voices)
{
    for (unsigned i = 0; i < sg.channels; i++) {
        channel *c = &p->c[i];
        voice *v = voices ? &voices[i] : 0;
        const unsigned x = c->par >> 4, y = c->par & 15, t = p->tick;
        c->out_period = c->period; c->out_volume = c->volume;
        switch (c->cmd) {
        case 0x0:
            if (c->par && c->period && t % 3) {
                int n = 0;
                while (n < 59 && period_of(n, c->fine) > c->period) n++;
                c->out_period = period_of(n + (int)(t % 3 == 1 ? x : y), c->fine);
            }
            break;
        case 0x1: c->out_period = c->period = limit(c->period - c->par); break;
        case 0x2: c->out_period = c->period = limit(c->period + c->par); break;
        case 0x3: glide(c); break;
        case 0x4: vibrato(c); break;
        case 0x5: glide(c); volume_slide(c); c->out_volume = c->volume; break;
        case 0x6: vibrato(c); volume_slide(c); c->out_volume = c->volume; break;
        case 0x7: tremolo(c); break;
        case 0xa: volume_slide(c); c->out_volume = c->volume; break;
        case 0xe:
            if (x == 9 && y && t % y == 0) trigger(c, v, 0);
            if (x == 0xc && t == y) c->out_volume = c->volume = 0;
            if (x == 0xd && t == y && c->waits) { c->waits = false; note_on(c, v); c->out_period = c->period; }
            break;
        }
    }
}
static void next_row(player *p)
{
    if (p->jump >= 0 || (p->brk >= 0 && !p->looped)) {
        const unsigned to = p->jump >= 0 ? (unsigned)p->jump : p->pos + 1;
        p->row = p->brk >= 0 ? (unsigned)p->brk : 0; p->pos = to;
    }
    else if (p->looped) p->row = (unsigned)p->brk;
    else if (++p->row >= ROWS) { p->row = 0; p->pos++; }
    if (p->pos >= sg.positions) { p->pos = sg.restart; p->ended = true; }
    p->jump = p->brk = -1; p->looped = false;
}
/* One tick: the sequencer's step; then left output samples are to be made. */
static void tick(player *p, voice *voices)
{
    if (sg.med) { med_tick(p, voices, rate); return; }
    if (!p->tick && !p->delay) row_start(p, voices); else row_goes_on(p, voices);
    if (voices) for (unsigned i = 0; i < sg.channels; i++) {
        const channel *c = &p->c[i];
        voices[i].target = c->out_volume * 256;
        voices[i].step = c->out_period > 0 ? ((uint64_t)PAULA << 32) / rate / (unsigned)c->out_period : 0;
    }
    if (++p->tick >= p->speed) {
        p->tick = 0;
        if (p->delay) p->delay--;
        if (!p->delay) next_row(p);
    }
    /* 2.5 / tempo seconds */
    p->left = rate * 5 / (p->tempo * 2);
    p->left_frac += rate * 5 % (p->tempo * 2);
    if (p->left_frac >= p->tempo * 2) { p->left_frac -= p->tempo * 2; p->left++; }
}
static void rewind_to(player *p, voice *voices, unsigned pos)
{
    memset(p, 0, sizeof *p);
    if (sg.med) { med_rewind(p, voices, pos, true); return; }
    p->speed = 6; p->tempo = 125; p->pos = pos; p->jump = p->brk = -1;
}
/* Play without sound until the song ends or comes to a row again. */
static void measure(void)
{
    static player t;
    memset(seen, 0, sizeof seen);
    for (unsigned i = 0; i < MOD_POSITIONS; i++) start_ms[i] = ~0u;
    rewind_to(&t, 0, 0);
    static uint32_t first[MOD_POSITIONS];  /* the position's first bit */
    uint32_t bits = 0;
    for (unsigned i = 0; i < sg.positions; i++) { first[i] = bits; bits += sg.med ? med_rows(i) : ROWS; }
    const uint64_t most = (uint64_t)rate * 3600;
    uint64_t at = 0;
    while (at < most && !t.ended) {
        if (!t.tick && !t.delay) {
            bool loops = sg.med && med_loops(&t);
            for (unsigned i = 0; i < sg.channels; i++) loops |= t.c[i].loops != 0;
            const uint32_t k = first[t.pos] + t.row;
            if (k < sizeof seen * 8) {
                const uint8_t b = (uint8_t)(1u << k % 8);
                if ((seen[k / 8] & b) && !loops) break;
                seen[k / 8] |= b;
            }
            if (start_ms[t.pos] == ~0u) start_ms[t.pos] = (uint32_t)(at * 1000 / rate);
        }
        tick(&t, 0);
        at += t.left;
    }
    length_ms = (uint32_t)(at * 1000 / rate);
}

/* ---- the sound ---- */
static void start_at(unsigned pos)
{
    const unsigned speed = pl.speed, tempo = pl.tempo;
    memset(vc, 0, sizeof vc);
    for (unsigned i = 0; i < sg.channels; i++) vc[i].pan = (i + 1) & 2 ? 192 : 64;    /* left, right, right, left, but not all the way */
    rewind_to(&pl, vc, pos);
    if (pos) { pl.speed = speed; pl.tempo = tempo; if (start_ms[pos] != ~0u) pl.played = (uint64_t)start_ms[pos] * rate / 1000; }
}
static bool wrap(voice *v)
{
    if (v->next_len <= 2) { v->p = 0; return false; }
    v->pos -= (uint64_t)v->len << 32;
    v->p = v->next; v->len = v->next_len; v->fold = v->next_fold; v->back = false;
    if (v->pos >> 32 >= v->len) v->pos %= (uint64_t)v->len << 32;
    return true;
}
/* 16 bits, stereo, backwards or there and back: OctaMED */
static int value(const voice *v, uint32_t at, uint32_t half)
{
    if (at >= v->len) { if (v->next_len <= 2) return 0; at -= v->len; if (at >= v->next_len) at = 0; return v->wide ? (int16_t)(uint16_t)((uint8_t)v->next[half + at * 2] << 8 | (uint8_t)v->next[half + at * 2 + 1]) : v->next[half + at] * 256; }
    if (v->back) at = v->len - 1 - at;
    if (v->fold && at >= v->len / 2) at = v->len - 1 - at;
    return v->wide ? (int16_t)(uint16_t)((uint8_t)v->p[half + at * 2] << 8 | (uint8_t)v->p[half + at * 2 + 1]) : v->p[half + at] * 256;
}
static void mix_other(voice *v, int *l, int *r, unsigned n, int ramp)
{
    for (unsigned k = 0; k < n; k++) {
        uint32_t at = (uint32_t)(v->pos >> 32);
        if (at >= v->len) { if (!wrap(v)) break; at = (uint32_t)(v->pos >> 32); }
        if (v->vol < v->target) { v->vol += ramp; if (v->vol > v->target) v->vol = v->target; }
        else if (v->vol > v->target) { v->vol -= ramp; if (v->vol < v->target) v->vol = v->target; }
        const int f = (int)(v->pos >> 24 & 255), a = value(v, at, 0), b = value(v, at + 1, 0);
        const int s = (int)((a + ((b - a) * f >> 8)) * (int64_t)(v->vol >> 4) >> 12);
        if (v->right) {
            const int c = value(v, at, v->right), d = value(v, at + 1, v->right);
            l[k] += s >> 1; r[k] += (int)((c + ((d - c) * f >> 8)) * (int64_t)(v->vol >> 4) >> 13);
        } else { l[k] += s * (256 - v->pan) >> 8; r[k] += s * v->pan >> 8; }
        v->pos += v->step;
    }
}
void mod_mix(int16_t *lr, unsigned frames)
{
    __atomic_store_n(&mixing, true, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&mod_playing, __ATOMIC_SEQ_CST) && !paused) {
        if (go_to >= 0) { start_at((unsigned)go_to); go_to = -1; }
        static int l[256], r[256];
        const int gain = 24 * 256 / (int)(sg.channels + 12);
        const int ramp = (int)(64u * 256 * 1000 / rate);
        while (frames) {
            if (!pl.left) { tick(&pl, vc); if (pl.ended) { pl.ended = false; pl.played = start_ms[pl.pos] == ~0u ? 0 : (uint64_t)start_ms[pl.pos] * rate / 1000; } }
            unsigned n = frames < 256 ? frames : 256;
            if (n > pl.left) n = pl.left;
            memset(l, 0, n * sizeof *l); memset(r, 0, n * sizeof *r);
            for (unsigned i = 0; i < sg.channels; i++) {
                voice *v = &vc[i];
                if (!v->p || !v->step) { v->vol = v->target; continue; }
                if (v->wide || v->back || v->fold || v->next_fold || v->right) { mix_other(v, l, r, n, ramp); continue; }
                for (unsigned k = 0; k < n; k++) {
                    uint32_t at = (uint32_t)(v->pos >> 32);
                    if (at >= v->len) { if (!wrap(v)) break; at = (uint32_t)(v->pos >> 32); }
                    if (v->vol < v->target) { v->vol += ramp; if (v->vol > v->target) v->vol = v->target; }
                    else if (v->vol > v->target) { v->vol -= ramp; if (v->vol < v->target) v->vol = v->target; }
                    const int a = v->p[at], b = at + 1 < v->len ? v->p[at + 1] : v->next_len > 2 ? v->next[0] : 0;
                    const int f = (int)(v->pos >> 24 & 255);
                    const int s = (a * 256 + (b - a) * f) * (v->vol >> 4) >> 12;     /* 8 bits * 1024 / 16 */
                    l[k] += s * (256 - v->pan) >> 8; r[k] += s * v->pan >> 8;
                    v->pos += v->step;
                }
            }
            for (unsigned k = 0; k < n; k++, lr += 2) {
                const int a = lr[0] + (l[k] * gain >> 8), b = lr[1] + (r[k] * gain >> 8);
                lr[0] = (int16_t)(a > 32767 ? 32767 : a < -32768 ? -32768 : a);
                lr[1] = (int16_t)(b > 32767 ? 32767 : b < -32768 ? -32768 : b);
            }
            pl.left -= n; pl.played += n; frames -= n;
        }
    }
    __atomic_store_n(&mixing, false, __ATOMIC_SEQ_CST);
}

int mod_open(const uint8_t *d, unsigned n, unsigned sample_rate, char *err, unsigned en)
{
    mod_stop();
    if (parse(d, n, &sg, err, en)) return -1;
    rate = sample_rate;
    measure();
    start_at(0);
    paused = true; go_to = -1;             /* until the C64 is there */
    state = 0;                             /* a tune before this one is over */
    __atomic_store_n(&mod_playing, true, __ATOMIC_SEQ_CST);
    return 0;
}
void mod_stop(void)
{
    __atomic_store_n(&mod_playing, false, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&mixing, __ATOMIC_SEQ_CST)) { }      /* on another core */
}
void mod_get_status(mod_status *s)
{
    memset(s, 0, sizeof *s);
    if (!mod_playing) return;
    memcpy(s->title, sg.title, sizeof s->title - 1);
    s->channels = sg.channels; s->positions = sg.positions; s->position = pl.pos;
    s->pattern = sg.med ? med_block(pl.pos) : sg.order[pl.pos % 128]; s->row = pl.row; s->speed = pl.speed; s->tempo = pl.tempo;
    s->ms = (unsigned)(pl.played * 1000 / rate); s->length_ms = length_ms; s->paused = paused;
}

/* ---- the C64: it only waits; the KERNAL's interrupt reads the keys ---- */
#define PROGRAM 0xc000
#define COUNTER 0xc0ff
static const uint8_t program[] = {
    0xa9, 0x01, 0x85, 0xcc,                /* cursor off */
    0xa9, 0x00, 0x8d, 0x20, 0xd0, 0x8d, 0x21, 0xd0,
    0xa9, 0x0f, 0x8d, 0x86, 0x02,          /* text light grey */
    0x20, 0x44, 0xe5,                      /* clear the screen */
    0xa9, 0x17, 0x8d, 0x18, 0xd0,          /* upper and lower case letters */
    0xee, 0xff, 0xc0,                      /* loop: inc counter */
    0x4c, 0x19, 0xc0,
};
static uint8_t last;

void mod_begin(uint8_t *ram, char keys[12])
{
    memcpy(ram + PROGRAM, program, sizeof program);
    ram[COUNTER] = last = 0; state = 1; still = top = 0;
    strcpy(keys, "SYS49152\r");
}

static unsigned text(uint8_t *s, unsigned x, unsigned y, const char *t, unsigned width)
{
    for (; width && x < 40; width--, x++) {
        const char c = *t ? *t++ : ' ';
        s[y * 40 + x] = (uint8_t)(c >= 'a' && c <= 'z' ? c - 0x60 : c == '@' ? 0 : c == '[' || c == ']' ? c - 0x40 : c == '_' ? 0x64 : c >= 0x20 && c < 0x5b ? c : 0x20);
    }
    return x;
}
static unsigned number(uint8_t *s, unsigned x, unsigned y, unsigned v, unsigned digits, unsigned width)
{
    char t[12]; unsigned n = sizeof t - 1;
    t[n] = 0;
    do { t[--n] = (char)('0' + v % 10); v /= 10; } while (v || sizeof t - 1 - n < digits);
    const unsigned len = sizeof t - 1 - n;
    return text(s, x, y, t + n, width > len ? width : len);
}
static void colour(uint8_t *c, unsigned x, unsigned y, unsigned n, uint8_t v) { memset(c + y * 40 + x, v, n); }

#define VOICES 6                           /* the first line with a channel */
static unsigned lines(void) { return sg.channels < 8 ? sg.channels : 8; }
static unsigned names_at(void) { return VOICES + lines() + 1; }
static unsigned names_shown(void) { return 22 - names_at(); }

static void draw_names(uint8_t *s)
{
    for (unsigned i = 0; i < names_shown(); i++) {
        const unsigned k = top + i + 1, y = names_at() + i;
        if (k > sg.samples) { text(s, 1, y, "", 38); continue; }
        number(s, 1, y, k, 2, 3); text(s, 4, y, sg.s[k].name, 23);
        if (sg.s[k].len) number(s, 33, y, sg.s[k].len, 1, 7); else text(s, 33, y, "", 7);
    }
}
static void draw(uint8_t *s, uint8_t *c)
{
    memset(s, 0x20, 1000); memset(c, 15, 1000);
    text(s, 1, 0, sg.med ? "K-Core Fusion 64 OctaMED Player" : "K-Core Fusion 64 MOD Player", 38); colour(c, 0, 0, 40, 14);
    text(s, 1, 2, sg.title[0] ? sg.title : "(no title)", 38); colour(c, 0, 2, 40, 1);
    text(s, 1, 3, "Position     of", 15); number(s, 17, 3, sg.positions, 1, 4);
    text(s, 23, 3, "Row", 3); text(s, 31, 3, "Speed", 5);
    text(s, 1, 4, "Time", 4); text(s, 15, 4, "of", 2);
    { unsigned x = number(s, 18, 4, length_ms / 60000, 1, 1); x = text(s, x, 4, ":", 1); number(s, x, 4, length_ms / 1000 % 60, 2, 2); }
    number(s, 23, 4, sg.channels, 1, 1); text(s, sg.channels > 9 ? 26 : 25, 4, "chan", 4);
    for (unsigned i = 0; i < lines(); i++) { colour(c, 1, VOICES + i, 2, 12); colour(c, 11, VOICES + i, 11, 13); colour(c, 22, VOICES + i, 4, 7); colour(c, 26, VOICES + i, 1, 10); }
    for (unsigned y = names_at(); y < 22; y++) { colour(c, 0, y, 40, 14); colour(c, 0, y, 3, 12); }
    draw_names(s);
    text(s, 1, 23, "SPACE from the start   RUN/STOP pause", 38);
    text(s, 1, 24, "+ - position           CRSR names", 38);
    colour(c, 0, 23, 40, 12); colour(c, 0, 24, 40, 12);
}
static void draw_now(uint8_t *s)
{
    static const char *const notes[12] = { "C-", "C#", "D-", "D#", "E-", "F-", "F#", "G-", "G#", "A-", "A#", "B-" };
    number(s, 10, 3, pl.pos + 1, 1, 3); number(s, 27, 3, pl.row, 2, 2);
    number(s, 37, 3, pl.speed, 1, 2);
    const unsigned sec = (unsigned)(pl.played / rate);
    unsigned x = number(s, 10, 4, sec / 60, 1, 1); x = text(s, x, 4, ":", 1); number(s, x, 4, sec % 60, 2, 2);
    if (paused) text(s, 31, 4, "Paused", 9); else { text(s, 31, 4, "Tempo", 6); number(s, 37, 4, pl.tempo, 1, 3); }
    for (unsigned i = 0; i < lines(); i++) {
        const channel *c = &pl.c[i];
        const unsigned y = VOICES + i;
        number(s, 1, y, i + 1, 1, 2);
        if (c->period > 0) {
            const int n = sg.med ? c->note : note_of(c->period);
            text(s, 4, y, notes[n % 12], 2); number(s, 6, y, (unsigned)n / 12, 1, 1);
        } else text(s, 4, y, "---", 3);
        if (c->ins) number(s, 8, y, c->ins, 2, 2); else text(s, 8, y, "--", 2);
        const unsigned bar = vc[i].p && vc[i].step ? (unsigned)(vc[i].vol >> 8) / 4 : 0;       /* 0-16 */
        for (unsigned k = 0; k < 16; k++) s[y * 40 + 11 + k] = k < bar ? 0x62 : 0x20;
        const char *t = sg.med ? sg.s[c->ins].name : c->smp ? c->smp->name : "";
        while (*t == ' ') t++;
        text(s, 28, y, t, 12);
    }
}

void mod_frame(uint8_t *ram, uint8_t *color)
{
    if (!mod_playing || !state) return;
    if (ram[COUNTER] == last) {
        /* RUN/STOP RESTORE: BASIC runs instead, and the music ends */
        if (state == 2 && ++still > 25) { state = 0; mod_stop(); }
        return;
    }
    last = ram[COUNTER]; still = 0;
    uint8_t *s = ram + 0x400;
    if (state == 1) { draw(s, color); state = 2; paused = false; ram[0xc6] = 0; }
    for (unsigned i = 0; i < ram[0xc6] && i < 10; i++) {
        const uint8_t k = ram[0x277 + i];
        const unsigned at = pl.pos;
        if (k == ' ') { go_to = 0; paused = false; }
        else if (k == 3) paused = !paused;
        else if (k == '+') { go_to = (int)(at + 1 < sg.positions ? at + 1 : 0); paused = false; }
        else if (k == '-') { go_to = (int)(at ? at - 1 : sg.positions - 1); paused = false; }
        else if (k == 0x11 && top + names_shown() < sg.samples) { top++; draw_names(s); }
        else if (k == 0x91 && top) { top--; draw_names(s); }
    }
    ram[0xc6] = 0;
    draw_now(s);
}
