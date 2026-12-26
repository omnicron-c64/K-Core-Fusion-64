/* SPDX-License-Identifier: GPL-2.0-or-later
 * OctaMED songs, MMD0 to MMD3, 1 to 64 tracks, for modplay.c. After Teijo
 * Kinnunen's description of the files and the manuals of MED and OctaMED;
 * docs/MOD-PLAYER.md says what could not be compared with a real Amiga. */
#include "modplay_int.h"
#include <string.h>

#define INSTRUMENTS 63
#define PAGES 8                            /* commands per note */
#define STEPS 128                          /* a synth table's length */

enum { K_NONE, K_SAMPLE, K_SYNTH, K_HYBRID };
typedef struct {
    uint8_t kind, octaves;                 /* octaves: 2-7 samples in one, else 0 */
    bool wide, fold, low;                  /* 16 bits; loop there and back; two octaves lower */
    uint32_t right;                        /* stereo: the right half's distance */
    const int8_t *data; uint32_t len, loop, loop_len;
    int8_t transpose, fine; uint8_t volume, hold, decay;
    const uint8_t *synth; uint32_t synth_size; uint16_t volumes, waves, forms;
} instrument;
typedef struct {
    const uint8_t *d; unsigned n, version;
    unsigned tracks, positions, blocks, used;
    bool bpm, mix, eight, hex, slides_first;       /* slides_first: slides act on a line's first tick too */
    unsigned lines_per_beat, tempo, speed, master;
    int transpose;
    uint32_t block_table;
    uint8_t track_volume[MOD_CHANNELS]; int track_pan[MOD_CHANNELS];
    uint16_t order[MOD_POSITIONS], from[MOD_POSITIONS], to[MOD_POSITIONS];   /* from, to: its section */
    instrument in[INSTRUMENTS + 1];
} med_song;

typedef struct {                           /* a synth sound's two tables */
    uint8_t vpos, vwait, vspeed, vcount, wpos, wwait, wspeed, wcount;
    int volume, vchange, pitch, pchange;
    int8_t envelope; bool env_loops; uint8_t env_pos;
    uint8_t vib_depth, vib_speed; int8_t vib_wave; unsigned vib_pos;
    int16_t arp, arp_pos;
} synth;
typedef struct {
    unsigned ins; int note, volume, fine;
    int period, want, slide;               /* 1/16 */
    uint8_t vib, trem; unsigned vib_pos, trem_pos;
    int hold, decay, fade; bool off;
    uint8_t cmd[PAGES], par[PAGES]; unsigned cmds;
    int next_note; uint8_t delay, again; bool legato; uint32_t offset;
    int pan;
    synth y;
} track;
typedef struct {
    track t[MOD_CHANNELS];
    uint8_t volume[INSTRUMENTS + 1];
    unsigned loop_row, loops; int go_row;
    bool replay, stopped;
} state;

static med_song ms, checked;
static state st[2];                        /* playing, measuring */

/* ---- the file ---- */
static unsigned r16(const uint8_t *p) { return p[0] * 256u + p[1]; }
static uint32_t r32(const uint8_t *p) { return (uint32_t)r16(p) << 16 | r16(p + 2); }
/* size bytes at at are in the file; 0 is no address */
static bool in(const med_song *m, uint32_t at, uint64_t size) { return at >= 52 && at < m->n && size <= m->n - at; }

typedef struct { unsigned tracks, lines, size; uint32_t notes, pages; unsigned page_count; } block;
static bool block_of(const med_song *m, unsigned k, block *b)
{
    memset(b, 0, sizeof *b);
    if (k >= m->blocks) return false;
    const uint32_t at = r32(m->d + m->block_table + k * 4);
    if (m->version == 0) {
        if (!in(m, at, 2)) return false;
        b->tracks = m->d[at]; b->lines = m->d[at + 1] + 1u; b->size = 3; b->notes = at + 2;
    } else {
        if (!in(m, at, 8)) return false;
        b->tracks = r16(m->d + at); b->lines = r16(m->d + at + 2) + 1u; b->size = 4; b->notes = at + 8;
        const uint32_t info = r32(m->d + at + 4);
        if (in(m, info, 16)) {
            const uint32_t t = r32(m->d + info + 12);
            if (in(m, t, 4)) {
                b->page_count = r16(m->d + t); b->pages = t + 4;
                if (b->page_count > PAGES - 1) b->page_count = PAGES - 1;
                if (!in(m, b->pages, b->page_count * 4u)) b->page_count = 0;
            }
        }
    }
    return b->tracks && b->lines <= 4096 && in(m, b->notes, (uint64_t)b->tracks * b->lines * b->size);
}

static void instrument_of(const med_song *m, instrument *i, uint32_t at, const uint8_t *h, const uint8_t *ext, unsigned ext_size)
{
    memset(i, 0, sizeof *i);
    i->volume = h[6] > 64 ? 64 : h[6]; i->transpose = (int8_t)h[7];
    uint32_t loop = r16(h) * 2u, loop_len = r16(h + 2) * 2u;
    bool loops = loop_len > 2;
    if (ext_size >= 2) { i->hold = ext[0]; i->decay = ext[1]; }
    if (ext_size >= 4) { i->fine = (int8_t)ext[3]; if (i->fine < -8 || i->fine > 7) i->fine = 0; }
    if (ext_size >= 6) { loops = ext[5] & 1; i->fold = ext[5] & 8; if (ext[5] & 4) return; }
    if (ext_size >= 18) { loop = r32(ext + 10); loop_len = r32(ext + 14); }
    if (h[4] || !in(m, at, 6)) return;     /* for a MIDI instrument, or empty */
    const int type = (int16_t)r16(m->d + at + 4);
    uint32_t data = at + 6, len = r32(m->d + at);
    if (type < 0) {
        if (type < -2 || !in(m, at, 278)) return;
        const uint8_t *s = m->d + at;
        i->synth = s; i->synth_size = m->n - at;
        i->volumes = (uint16_t)(r16(s + 14) > STEPS ? STEPS : r16(s + 14));
        i->waves = (uint16_t)(r16(s + 16) > STEPS ? STEPS : r16(s + 16));
        i->forms = (uint16_t)(r16(s + 20) > 64 ? 64 : r16(s + 20));
        if (278u + i->forms * 4u > i->synth_size) i->forms = 0;
        if (type == -1) { i->kind = K_SYNTH; return; }
        if (!i->forms) return;
        const uint64_t sm = (uint64_t)at + r32(s + 278);
        if (sm >= m->n || !in(m, (uint32_t)sm, 6)) return;
        data = (uint32_t)sm + 6; len = r32(m->d + (uint32_t)sm);
        loop = r16(s + 10) * 2u; loop_len = r16(s + 12) * 2u; loops = loop_len > 2;
        i->kind = K_HYBRID;
    } else {
        const unsigned form = type & 15;
        i->wide = (type & 0x10) != 0;
        if ((type & 0x20) && len <= m->n) i->right = len;
        if (form >= 1 && form <= 6) { static const uint8_t count[7] = { 0, 5, 3, 2, 4, 6, 7 }; i->octaves = count[form]; }
        i->low = form == 7;
        i->kind = K_SAMPLE;
    }
    if (data >= m->n) { i->kind = K_NONE; return; }
    const uint32_t room = m->n - data;
    if (i->right && (uint64_t)i->right * 2 > room) i->right = 0;
    if (len > room) len = room;
    if (i->wide) { len /= 2; loop /= 2; loop_len /= 2; }
    if (!loops || loop >= len) loop = loop_len = 0;
    if (loop_len > len - loop) loop_len = len - loop;
    if (loop_len <= 2) loop = loop_len = 0;
    i->data = (const int8_t *)m->d + data; i->len = len; i->loop = loop; i->loop_len = loop_len;
    if (!len) i->kind = K_NONE;
}

static bool add(med_song *m, unsigned k, unsigned from)
{
    block b;
    if (m->positions >= MOD_POSITIONS) return false;
    if (!block_of(m, k, &b)) return true;  /* reserved numbers and damaged blocks: skipped */
    if (b.tracks > m->tracks) m->tracks = b.tracks;
    m->order[m->positions] = (uint16_t)k; m->from[m->positions++] = (uint16_t)from;
    return true;
}

int med_parse(const uint8_t *d, unsigned n, song *s, bool keep, char *err, unsigned en)
{
    med_song *m = keep ? &ms : &checked;
    memset(m, 0, sizeof *m); memset(s, 0, sizeof *s);
    if (n >= 4 && !memcmp(d, "MED", 3)) return mod_no(err, en, "This is a song of the first MED. OctaMED can save it as MMD0.");
    if (n < 52 || memcmp(d, "MMD", 3) || d[3] < '0' || d[3] > '3') return mod_no(err, en, "This is not an OctaMED file.");
    m->d = d; m->n = n; m->version = d[3] - '0';
    const uint32_t at = r32(d + 8);
    if (!in(m, at, 788)) return mod_no(err, en, "This OctaMED file is not complete.");
    const uint8_t *g = d + at;
    m->blocks = r16(g + 504); m->block_table = r32(d + 16);
    if (!m->blocks || !in(m, m->block_table, m->blocks * 4u)) return mod_no(err, en, "This OctaMED file is not complete.");
    const uint8_t flags = g[767], flags2 = g[768];
    m->eight = flags & 0x40; m->hex = flags & 0x10; m->slides_first = !(flags & 0x20);
    m->bpm = flags2 & 0x20; m->mix = m->version >= 2 && (flags2 & 0x80); m->lines_per_beat = (flags2 & 31) + 1u;
    m->tempo = r16(g + 764); if (!m->tempo) m->tempo = 33;
    m->speed = g[769] ? g[769] : 6; m->master = g[786] && g[786] <= 64 ? g[786] : 64;
    m->transpose = (int8_t)g[766];
    if (m->version < 2) {
        const unsigned len = r16(g + 506);
        for (unsigned i = 0; i < len && i < 256; i++) add(m, g[508 + i], 0);
    } else {
        const unsigned sections = r16(g + 506), lists = r16(g + 522);
        const uint32_t table = r32(g + 508), order = r32(g + 512);
        if (!in(m, table, lists * 4u) || !in(m, order, sections * 2u)) return mod_no(err, en, "This OctaMED file is not complete.");
        for (unsigned i = 0; i < sections; i++) {
            const unsigned k = r16(d + order + i * 2);
            if (k >= lists) continue;
            const uint32_t l = r32(d + table + k * 4);
            if (!in(m, l, 42)) continue;
            const unsigned len = r16(d + l + 40), from = m->positions;
            if (!in(m, l + 42, len * 2u)) continue;
            bool room = true;
            for (unsigned e = 0; e < len && room; e++) room = add(m, r16(d + l + 42 + e * 2), from);
            if (!room) break;
        }
    }
    if (!m->positions) return mod_no(err, en, "This OctaMED file has no song.");
    if (m->tracks > MOD_CHANNELS) return mod_no(err, en, "This OctaMED file has more than 64 tracks.");
    for (unsigned i = m->positions, end = i; i--; ) { if (i + 1 < m->positions && m->from[i + 1] != m->from[i]) end = i + 1; m->to[i] = (uint16_t)end; }

    for (unsigned i = 0; i < MOD_CHANNELS; i++) {
        m->track_volume[i] = 64;
        m->track_pan[i] = (i + 1) & 2 ? 192 : 64;          /* the Amiga's four, twice for 5 to 8 */
        if (m->mix) m->track_pan[i] = 128;
        if (m->version < 2) { if (i < 16) m->track_volume[i] = g[770 + i]; }
        else {
            const unsigned count = r16(g + 520); const uint32_t vols = r32(g + 516), pans = r32(g + 524);
            if (i < count && in(m, vols, count)) m->track_volume[i] = d[vols + i];
            if (m->mix && i < count && in(m, pans, count)) { const int v = (int8_t)d[pans + i]; m->track_pan[i] = 128 + (v < -16 ? -16 : v > 16 ? 16 : v) * 8; }
        }
        if (m->track_volume[i] > 64) m->track_volume[i] = 64;
    }

    const uint32_t x = r32(d + 32), table = r32(d + 24);
    const bool more = in(m, x, 52);
    const uint32_t ext = more ? r32(d + x + 4) : 0, names = more ? r32(d + x + 20) : 0;
    const unsigned exts = more ? r16(d + x + 8) : 0, ext_size = more ? r16(d + x + 10) : 0;
    const unsigned name_count = more ? r16(d + x + 24) : 0, name_size = more ? r16(d + x + 26) : 0;
    unsigned count = g[787];
    if (count > INSTRUMENTS) count = INSTRUMENTS;
    if (!in(m, table, count * 4u)) count = 0;
    for (unsigned i = 0; i < count; i++) {
        const uint32_t e = ext + i * ext_size, nm = names + i * name_size;
        const bool has = ext && i < exts && in(m, e, ext_size);
        instrument *t = &m->in[i + 1];
        instrument_of(m, t, r32(d + table + i * 4), g + i * 8, has ? d + e : 0, has ? ext_size : 0);
        sample *p = &s->s[i + 1];
        p->len = t->kind == K_SYNTH ? 0 : t->len;
        if (names && name_size && i < name_count && in(m, nm, name_size)) {
            unsigned l = 0; while (l < name_size && l < 40 && d[nm + l]) l++;
            mod_name(p->name, d + nm, l);
        }
    }
    m->used = count;
    s->med = true; s->channels = m->tracks; s->positions = m->positions; s->samples = count;
    if (more) {
        const uint32_t t = r32(d + x + 44); uint32_t l = r32(d + x + 48);
        if (l > 40) l = 40;
        if (in(m, t, l)) { unsigned k = 0; while (k < l && d[t + k]) k++; mod_name(s->title, d + t, k); }
    }
    return 0;
}

unsigned med_rows(unsigned pos) { block b; return block_of(&ms, ms.order[pos], &b) ? b.lines : 1; }
unsigned med_block(unsigned pos) { return pos < ms.positions ? ms.order[pos] : 0; }

/* ---- pitch ---- */
/* 1/16 of a period; n: half notes from C-1, which has period 856. */
static int period_of(int n, int fine)
{
    static const uint32_t half[12] = { 65536, 61858, 58386, 55109, 52016, 49097, 46341, 43740, 41285, 38968, 36781, 34716 };
    static const uint32_t tune[16] = { 69433, 68933, 68438, 67945, 67456, 66971, 66489, 66011, 65536, 65065, 64596, 64132, 63670, 63212, 62757, 62306 };
    if (n < -48) n = -48;
    if (n > 119) n = 119;
    uint64_t p;
    if (ms.mix) p = ((uint64_t)(856 * 16) << 4) * half[(n + 48) % 12] >> ((n + 48) / 12);
    else {                                 /* the Amiga's whole periods */
        int k = n + 12; unsigned up = 0, down = 0;
        while (k < 0) k += 12, up++;
        while (k > 59) k -= 12, down++;
        p = ((uint64_t)mod_periods[k] * 16 << up >> down) * 65536;
    }
    p = (p >> 8) * tune[fine + 8] >> 24;
    if (!ms.mix) p = (p + 8) & ~15ull;
    return p < 16 ? 16 : (int)p;
}
/* What to play for a note: the piece of the instrument and the period. */
static int pitch(const track *t, int note)
{
    const instrument *i = &ms.in[t->ins];
    int n = note + i->transpose + ms.transpose;
    if (ms.version == 3 && i->kind != K_SYNTH) n -= 24;
    if (i->kind == K_SYNTH || i->low) n -= 24;
    else if (i->octaves) {
        static const int8_t shift[6][8] = {
            { 0, 0, -12, -12, -24, -36, -48, -60 }, { 0, 0, -12, -12, -24, -36, -48, -60 }, { 0, 0, -12, -12, -24, -36, -48, -60 },
            { 12, 0, -12, -24, -24, -36, -48, -60 }, { 12, 0, -12, -24, -36, -48, -60, -72 }, { 12, 0, -12, -24, -36, -48, -60, -72 } };
        const int o = n < 0 ? 0 : n / 12 > 7 ? 7 : n / 12;
        n += shift[i->octaves - 2][o];
    }
    else if (!ms.mix && i->kind == K_SAMPLE) while (n > 35) n -= 12;    /* three octaves, the highest again and again */
    return period_of(n, t->fine);
}

/* ---- notes ---- */
static void start_voice(const instrument *i, track *t, voice *v)
{
    uint32_t len = i->len, loop = i->loop, loop_len = i->loop_len, at = 0;
    if (i->octaves) {                      /* the highest octave first, each next one twice as long */
        static const uint8_t which[6][8] = { { 1, 1, 0, 0, 0, 0, 0, 0 }, { 2, 2, 1, 1, 0, 0, 0, 0 }, { 3, 3, 2, 2, 1, 0, 0, 0 }, { 4, 3, 2, 1, 1, 0, 0, 0 }, { 5, 4, 3, 2, 1, 0, 0, 0 }, { 6, 5, 4, 3, 2, 1, 0, 0 } };
        const int n = t->note + i->transpose + ms.transpose, o = n < 0 ? 0 : n / 12 > 7 ? 7 : n / 12;
        const unsigned k = which[i->octaves - 2][o], one = len / ((1u << i->octaves) - 1);
        at = one * ((1u << k) - 1); len = one << k; loop <<= k; loop_len <<= k;
        if (loop >= len) loop = loop_len = 0;
        if (loop_len > len - loop) loop_len = len - loop;
    }
    const unsigned bytes = i->wide ? 2 : 1;
    const int8_t *data = i->data + at * bytes;
    const uint32_t end = loop_len ? loop + loop_len : len, off = t->offset < end ? t->offset : loop_len ? loop : end;
    v->wide = i->wide; v->right = i->right; v->back = v->fold = false;
    v->p = off < end ? data + off * bytes : 0; v->len = end - off; v->pos = 0;
    v->next = data + loop * bytes; v->next_len = i->fold ? loop_len * 2 : loop_len; v->next_fold = i->fold && loop_len;
}
static void silence(track *t, voice *v) { t->off = true; if (v) v->p = 0; }
static void note_on(track *t, voice *v, int note)
{
    const instrument *i = &ms.in[t->ins];
    t->note = note; t->off = false; t->fade = 0; t->want = 0;
    t->vib_pos = t->trem_pos = 0;
    t->period = pitch(t, note);
    memset(&t->y, 0, sizeof t->y);
    t->y.envelope = t->y.vib_wave = -1; t->y.arp = -1; t->y.volume = 64;
    if (v) { v->p = 0; v->next_len = 0; }
    if (i->kind == K_NONE) { t->off = true; return; }
    if (i->synth) { t->y.vspeed = i->synth[18]; t->y.wspeed = i->synth[19]; }
    if (v && i->kind != K_SYNTH) start_voice(i, t, v);
}

/* ---- synth sounds ---- */
static const int8_t *form(const instrument *i, unsigned k, uint32_t *len)
{
    if (k >= i->forms) return 0;
    const uint32_t at = r32(i->synth + 278 + k * 4);
    if (at < 278 || at > i->synth_size - 2) return 0;
    *len = r16(i->synth + at) * 2u;
    return *len && *len <= i->synth_size - at - 2 ? (const int8_t *)i->synth + at + 2 : 0;
}
static void synth_volumes(const instrument *i, synth *y)
{
    if (y->vcount > 1) { y->vcount--; return; }
    y->vcount = y->vspeed;
    y->volume += y->vchange;
    if (y->envelope >= 0) {
        uint32_t len; const int8_t *w = form(i, (unsigned)y->envelope, &len);
        if (w && y->env_pos < len) y->volume = (w[y->env_pos] + 128) >> 2;
        if (++y->env_pos >= 128) { y->env_pos = 0; if (!y->env_loops) y->envelope = -1; }
    }
    if (y->volume < 0) y->volume = 0;
    if (y->volume > 64) y->volume = 64;
    if (y->vwait) { y->vwait--; if (y->vwait) return; }
    const uint8_t *t = i->synth + 22;
    for (unsigned most = STEPS; most && y->vpos < i->volumes; most--) {      /* a table can run in circles */
        const uint8_t c = t[y->vpos], a = y->vpos + 1 < STEPS ? t[y->vpos + 1] : 0;
        if (c < 0x80) { y->volume = c > 64 ? 64 : c; y->vpos++; return; }
        switch (c) {
        case 0xf0: y->vspeed = a; y->vcount = a; y->vpos += 2; break;
        case 0xf1: y->vwait = a; y->vpos += 2; return;
        case 0xf2: y->vchange = -(int)a; y->vpos += 2; break;
        case 0xf3: y->vchange = a; y->vpos += 2; break;
        case 0xf4: case 0xf5: y->envelope = a < 64 ? (int8_t)a : -1; y->env_loops = c == 0xf5; y->env_pos = 0; y->vpos += 2; break;
        case 0xf6: y->envelope = -1; y->vpos++; break;
        case 0xfa: y->wpos = a; y->wwait = 0; y->vpos += 2; break;
        case 0xfe: y->vpos = a; break;
        default: return;                   /* END, HLT: stays here */
        }
    }
}
static void synth_waves(const instrument *i, synth *y, voice *v)
{
    if (y->wcount > 1) { y->wcount--; return; }
    y->wcount = y->wspeed;
    y->pitch += y->pchange;
    if (y->wwait) { y->wwait--; if (y->wwait) return; }
    const uint8_t *t = i->synth + 150;
    for (unsigned most = STEPS; most && y->wpos < i->waves; most--) {
        const uint8_t c = t[y->wpos], a = y->wpos + 1 < STEPS ? t[y->wpos + 1] : 0;
        if (c < 0x80) {
            y->wpos++;
            uint32_t len; const int8_t *w = i->kind == K_SYNTH ? form(i, c, &len) : 0;
            if (w && v) {
                v->next = w; v->next_len = len;            /* follows when the one before ends */
                if (!v->p) { v->p = w; v->len = len; v->pos = 0; v->wide = v->back = v->fold = v->next_fold = false; v->right = 0; }
            }
            return;
        }
        switch (c) {
        case 0xf0: y->wspeed = a; y->wcount = a; y->wpos += 2; break;
        case 0xf1: y->wwait = a; y->wpos += 2; return;
        case 0xf2: y->pchange = a; y->wpos += 2; break;
        case 0xf3: y->pchange = -(int)a; y->wpos += 2; break;
        case 0xf4: y->vib_depth = a; y->wpos += 2; break;
        case 0xf5: y->vib_speed = a; y->wpos += 2; break;
        case 0xf6: y->pitch = 0; y->wpos++; break;
        case 0xf7: y->vib_wave = a < 64 ? (int8_t)a : -1; y->wpos += 2; break;
        case 0xfa: y->vpos = a; y->vwait = 0; y->wpos += 2; break;
        case 0xfc:
            y->arp = y->arp_pos = (int16_t)(y->wpos + 1);
            while (y->wpos < i->waves && t[y->wpos] != 0xfd) y->wpos++;
            y->wpos++;
            break;
        case 0xfd: y->wpos++; break;
        case 0xfe: y->wpos = a; break;
        default: return;
        }
    }
}
/* The tables' part of the pitch. */
static int synth_period(const instrument *i, track *t, int period)
{
    synth *y = &t->y;
    const uint8_t *w = i->synth + 150;
    if (y->arp >= 0 && y->arp < i->waves && w[y->arp] < 0x80) {
        if (y->arp_pos >= i->waves || w[y->arp_pos] >= 0x80) y->arp_pos = y->arp;
        period = pitch(t, t->note + w[y->arp_pos++]);
    }
    period += y->pitch * 16;
    if (y->vib_depth && y->vib_speed) {
        const unsigned k = y->vib_pos >> 4 & 31; int s = mod_sine(k * 2) / 2;
        if (y->vib_wave >= 0) { uint32_t len; const int8_t *f = form(i, (unsigned)y->vib_wave, &len); s = f && k < len ? f[k] : 0; }
        period += s * y->vib_depth / 16;
        y->vib_pos += y->vib_speed;
    }
    return period;
}

/* ---- a line ---- */
static void change_volume(track *t, int by) { t->volume += by; if (t->volume < 0) t->volume = 0; if (t->volume > 64) t->volume = 64; }
static void bend(track *t, int by) { t->period += by; if (t->period < 16) t->period = 16; if (t->period > 0xffff * 16) t->period = 0xffff * 16; }

static void play(track *t, voice *v) { if (t->next_note >= 0) note_on(t, v, t->next_note); }
static void line_start(player *p, state *z, voice *voices)
{
    block b;
    const bool ok = block_of(&ms, ms.order[p->pos], &b);
    if (ok && p->row >= b.lines) p->row = 0;
    for (unsigned i = 0; i < ms.tracks; i++) {
        track *t = &z->t[i];
        voice *v = voices ? &voices[i] : 0;
        t->cmds = 0; t->delay = t->again = 0; t->legato = false; t->next_note = -1; t->offset = 0;
        if (!ok || i >= b.tracks) continue;
        const uint8_t *e = ms.d + b.notes + (p->row * b.tracks + i) * b.size;
        unsigned note, ins;
        if (b.size == 3) { note = e[0] & 63; ins = e[1] >> 4 | (e[0] >> 3 & 16) | (e[0] >> 1 & 32); t->cmd[0] = e[1] & 15; t->par[0] = e[2]; }
        else { note = e[0] & 127; ins = e[1] & 63; t->cmd[0] = e[2]; t->par[0] = e[3]; }
        t->cmds = 1;
        for (unsigned k = 0; k < b.page_count; k++) {
            const uint32_t at = r32(ms.d + b.pages + k * 4), o = (p->row * b.tracks + i) * 2;
            if (!in(&ms, at, (uint64_t)o + 2)) continue;
            t->cmd[t->cmds] = ms.d[at + o]; t->par[t->cmds++] = ms.d[at + o + 1];
        }
        if (z->replay) { note = ins = 0; }

        if (ins) {
            if (note) { t->ins = ins; t->fine = ms.in[ins].fine; }
            const instrument *q = &ms.in[t->ins];
            t->volume = z->volume[t->ins];
            if (note || t->hold) { t->hold = q->hold; t->decay = q->decay; }    /* without a note: held on */
        } else if (note && t->ins) { t->hold = ms.in[t->ins].hold; t->decay = ms.in[t->ins].decay; }
        if (note && !t->ins) note = 0;
        /* What decides how the note starts */
        for (unsigned k = 0; k < t->cmds; k++) {
            const uint8_t c = t->cmd[k], a = t->par[k];
            if (c == 0x08) { t->hold = a & 15; t->decay = a >> 4; }
            if (c == 0x15) { const int f = (int8_t)a; if (f >= -8 && f <= 7) t->fine = f; }
            if (c == 0x19) t->offset = a * 256u;
            if ((c == 0x03 && note) || (c == 0x0f && a == 0xfd)) t->legato = true;
            if (c == 0x1f) { t->delay = a >> 4; t->again = a & 15; }
            if (c == 0x0f) switch (a) {
            case 0xf1: t->again = 3; break;
            case 0xf2: t->delay = 3; break;
            case 0xf3: t->again = 2; break;
            case 0xf4: t->delay = (uint8_t)(p->speed / 3); break;
            case 0xf5: t->delay = (uint8_t)(p->speed * 2 / 3); break;
            }
        }
        if (note) {
            const int n = (int)note - 1;
            if (t->legato && t->period && !t->off) {
                bool now = false;
                for (unsigned k = 0; k < t->cmds; k++) now |= t->cmd[k] == 0x0f;
                t->note = n;
                if (now) t->period = pitch(t, n); else t->want = pitch(t, n);
            } else { t->next_note = n; if (!t->delay) play(t, v); }
        }
    }
    /* Commands that act once */
    for (unsigned i = 0; i < ms.tracks; i++) {
        track *t = &z->t[i];
        voice *v = voices ? &voices[i] : 0;
        for (unsigned k = 0; k < t->cmds; k++) {
            const uint8_t a = t->par[k];
            switch (t->cmd[k]) {
            case 0x03: if (a) t->slide = a * 16; break;
            case 0x04: case 0x14: if (a) t->vib = a; break;
            case 0x07: if (a) t->trem = a; break;
            case 0x09: if (a && a <= 32) p->speed = a; break;
            case 0x0b: p->jump = ms.from[p->pos] + a; if (p->jump >= ms.to[p->pos]) p->jump = ms.from[p->pos]; z->go_row = 0; break;
            case 0x0c:
                if (a >= 0x80) { if (a <= 0xc0 && t->ins) t->volume = z->volume[t->ins] = a - 0x80; }
                else { const int x = ms.hex ? a : (a >> 4) * 10 + (a & 15); t->volume = x > 64 ? 64 : x; }
                break;
            case 0x0e: t->y.wpos = a; t->y.wwait = 0; break;
            case 0x0f:
                if (!a) p->brk = 0;
                else if (a <= 0xf0) p->tempo = a;
                else if (a == 0xfe) z->stopped = true;
                else if (a == 0xff) silence(t, v);
                break;
            case 0x11: bend(t, -(int)a * 16); break;
            case 0x12: bend(t, a * 16); break;
            case 0x16:
                if (!a) z->loop_row = p->row;
                else if (z->loops ? --z->loops : (z->loops = a)) z->go_row = (int)z->loop_row, p->looped = true;
                break;
            case 0x1a: change_volume(t, a); break;
            case 0x1b: change_volume(t, -(int)a); break;
            case 0x1d: p->brk = a; break;
            case 0x1e: if (!z->replay && a) p->delay = a; break;
            case 0x20:
                if (!v || !v->p) break;
                if (!a) { if (!v->fold && v->pos == 0) v->back = true; }
                else if (t->next_note < 0) { const uint64_t to = (v->pos >> 32) + a * 256u; if (to < v->len) v->pos = to << 32; }
                break;
            case 0x2e: { const int x = (int8_t)a; if (x >= -16 && x <= 16 && ms.mix) t->pan = 128 + x * 8; break; }
            }
        }
    }
}
/* Every tick, the first one too. */
static void line_goes_on(player *p, state *z, track *t, voice *v, unsigned number)
{
    const unsigned k0 = p->tick;
    const bool slides = k0 || ms.slides_first;
    if (k0 && !z->replay && t->delay && k0 == t->delay) play(t, v);
    if (t->again && k0 > t->delay && (k0 - t->delay) % t->again == 0 && t->ins) note_on(t, v, t->note);
    if (t->hold > 0 && !t->off && --t->hold == 0) {
        const instrument *i = &ms.in[t->ins];
        if (i->synth) { t->y.vpos = (uint8_t)t->decay; t->y.vwait = 0; }
        else if (t->decay) t->fade = t->decay;
        else silence(t, v);
    }
    if (t->fade) change_volume(t, -t->fade);
    int vib = 0, trem = 0, arp = 0;
    for (unsigned k = 0; k < t->cmds; k++) {
        const uint8_t a = t->par[k]; const int x = a >> 4, y = a & 15;
        switch (t->cmd[k]) {
        case 0x00: if (a) arp = k0 % 3 == 1 ? x : k0 % 3 == 2 ? y : 0; break;
        case 0x01: if (slides) bend(t, -(int)a * 16); break;
        case 0x02: if (slides) bend(t, a * 16); break;
        case 0x21: if (slides) t->period -= t->period * a / 2048; if (t->period < 16) t->period = 16; break;
        case 0x22: if (slides) bend(t, t->period * a / 2048); break;
        case 0x05: if (slides) change_volume(t, x ? x : -y); /* fall through */
        case 0x03:
            if (!t->want || !slides) break;
            if (t->period < t->want) { t->period += t->slide; if (t->period >= t->want) t->period = t->want, t->want = 0; }
            else { t->period -= t->slide; if (t->period <= t->want) t->period = t->want, t->want = 0; }
            break;
        case 0x06: if (slides) change_volume(t, x ? x : -y); /* fall through */
        case 0x04: case 0x14:
            vib = mod_sine(t->vib_pos) * (t->vib & 15) / (t->cmd[k] == 0x14 ? 8 : 4);        /* 1/16 of a period */
            t->vib_pos += t->vib >> 4;
            break;
        case 0x07: trem = mod_sine(t->trem_pos) * (t->trem & 15) / 64; t->trem_pos += t->trem >> 4; break;
        case 0x0a: case 0x0d: if (slides) change_volume(t, x ? x : -y); break;
        case 0x18: if (k0 == a) t->volume = 0; break;
        }
    }
    const instrument *i = &ms.in[t->ins];
    if (i->synth && !t->off) { synth_volumes(i, &t->y); synth_waves(i, &t->y, v); }
    if (!v) return;
    int period = arp ? pitch(t, t->note + arp) : t->period;
    if (i->synth) period = synth_period(i, t, period);
    period += vib;
    if (period < 16) period = 16;
    int vol = t->volume + trem;
    vol = vol < 0 ? 0 : vol > 64 ? 64 : vol;
    if (i->synth) vol = vol * t->y.volume / 64;
    v->target = t->off ? 0 : vol * 256 * ms.track_volume[number] / 64 * (int)ms.master / 64;
    v->pan = t->pan;
    v->step = (uint64_t)period;            /* med_tick makes the speed of it */
}

static void next_line(player *p, state *z)
{
    const unsigned rows = med_rows(p->pos);
    if (p->jump >= 0) { p->pos = (unsigned)p->jump; p->row = 0; z->loop_row = z->loops = 0; }
    else if (p->brk >= 0) { p->row = (unsigned)p->brk; p->pos++; z->loop_row = z->loops = 0; }
    else if (p->looped) p->row = (unsigned)z->go_row;
    else if (++p->row >= rows) { p->row = 0; p->pos++; z->loop_row = z->loops = 0; }
    if (p->pos >= ms.positions || z->stopped) { p->pos = 0; p->row = 0; p->ended = true; z->stopped = false; }
    if (p->row >= med_rows(p->pos)) p->row = 0;
    p->jump = p->brk = -1; p->looped = false;
}
/* A tick's length is over / under of the output's samples. */
static void tempo(unsigned t, uint64_t *over, uint64_t *under)
{
    static const uint8_t eight[11] = { 179, 179, 164, 152, 141, 131, 123, 116, 110, 104, 99 };
    if (ms.eight && !ms.mix) { *over = 5; *under = eight[t > 10 ? 10 : t] * 2u; }
    else if (ms.bpm) { *over = 10; *under = (uint64_t)t * ms.lines_per_beat; }
    else { *over = t <= 10 ? t * 2417u : 470000u / t; *under = PAULA / 5; }
}

static state *state_of(voice *v) { return &st[v ? 0 : 1]; }
void med_rewind(player *p, voice *v, unsigned pos, bool first)
{
    state *z = state_of(v);
    if (first) { p->speed = ms.speed; p->tempo = ms.tempo; }
    p->pos = pos; p->jump = p->brk = -1;
    memset(z, 0, sizeof *z);
    for (unsigned i = 0; i <= INSTRUMENTS; i++) z->volume[i] = ms.in[i].volume;
    for (unsigned i = 0; i < MOD_CHANNELS; i++) { z->t[i].pan = ms.track_pan[i]; if (v) v[i].pan = ms.track_pan[i]; }
}
bool med_loops(const player *p) { (void)p; return st[1].loops != 0; }

void med_tick(player *p, voice *voices, unsigned rate)
{
    state *z = state_of(voices);
    if (!p->tick) line_start(p, z, voices);
    for (unsigned i = 0; i < ms.tracks; i++) {
        track *t = &z->t[i];
        voice *v = voices ? &voices[i] : 0;
        line_goes_on(p, z, t, v, i);
        if (!v) continue;
        v->step = (((uint64_t)PAULA * 16) << 32) / rate / v->step;
        channel *c = &p->c[i];             /* for the screen */
        c->ins = t->ins; c->note = t->note + 12; c->period = t->ins ? 1 : 0;
    }
    uint64_t over, under;
    tempo(p->tempo ? p->tempo : 1, &over, &under);
    const uint64_t all = rate * over + p->left_frac;
    p->left = (uint32_t)(all / under); p->left_frac = (uint32_t)(all % under);
    if (!p->left) p->left = 1;
    if (++p->tick >= p->speed) {
        p->tick = 0;
        if (p->delay) { p->delay--; z->replay = true; } else { z->replay = false; next_line(p, z); }
    }
}
