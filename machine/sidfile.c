/* SPDX-License-Identifier: GPL-2.0-or-later
 * .sid files: see sidfile.h. The format is described in HVSC's
 * SID_file_format.txt. */
#include "c64.h"
#include "sidfile.h"
#include "sidplay.h"
#include <string.h>

bool sid_playing;
sid_tune sid_now;
static unsigned first_song;            /* from 0 */
static uint16_t player, screen;        /* where they are; 0 = no screen */
static bool started, clock_on;         /* clock: nothing else uses the screen's memory */
static unsigned frames;
static uint32_t lengths[256];       /* in frames, 0 = not known */
static uint8_t low[0x400];             /* $0000-$03FF as the player's start leaves it */
static bool have_low;

static unsigned be16(const uint8_t *p) { return (unsigned)p[0] << 8 | p[1]; }
static int no(char *err, unsigned en, const char *why) { strncpy(err, why, en - 1); err[en - 1] = 0; return -1; }

bool sid_is(const uint8_t *d, unsigned n)
{
    return n >= 0x76 && (d[0] == 'P' || d[0] == 'R') && d[1] == 'S' && d[2] == 'I' && d[3] == 'D';
}

static uint16_t sid_address(uint8_t b)
{
    /* $42-$7F and $E0-$FE, even: $D420-$D7E0, $DE00-$DFE0 */
    return (b & 1) || !((b >= 0x42 && b < 0x80) || b >= 0xe0) ? 0 : (uint16_t)(0xd000 | b << 4);
}

int sid_parse(const uint8_t *d, unsigned n, sid_tune *t, char *err, unsigned en)
{
    memset(t, 0, sizeof *t);
    if (!sid_is(d, n)) return no(err, en, "This is not a SID file.");
    t->rsid = d[0] == 'R';
    t->version = be16(d + 4);
    const unsigned off = be16(d + 6);
    if (t->version < 1 || t->version > 4 || (t->rsid && t->version < 2)) return no(err, en, "This SID file version is not known.");
    if (off < (t->version == 1 ? 0x76u : 0x7cu) || off + 3 > n) return no(err, en, "This SID file is damaged.");
    t->load = (uint16_t)be16(d + 8); t->init = (uint16_t)be16(d + 10); t->play = (uint16_t)be16(d + 12);
    t->songs = be16(d + 14); t->start = be16(d + 16);
    if (t->songs < 1) t->songs = 1;
    if (t->songs > 255) t->songs = 255;
    if (t->start < 1 || t->start > t->songs) t->start = 1;
    t->speed = (uint32_t)be16(d + 18) << 16 | be16(d + 20);
    memcpy(t->name, d + 0x16, 32); memcpy(t->author, d + 0x36, 32); memcpy(t->released, d + 0x56, 32);
    t->data = d + off;
    unsigned len = n - off;
    if (!t->load) { t->load = (uint16_t)(t->data[0] | t->data[1] << 8); t->data += 2; len -= 2; }
    if (!len || t->load + len > 0x10000) return no(err, en, "The tune does not fit into memory.");
    t->end = (uint16_t)(t->load + len - 1);
    t->model[0] = t->model[1] = t->model[2] = -1;
    if (t->version >= 2) {
        const unsigned f = be16(d + 0x76);
        if (f & 1) return no(err, en, "This tune needs Compute's Sidplayer.");
        t->basic = t->rsid && (f & 2);
        t->ntsc = ((f >> 2) & 3) == 2;
        for (unsigned i = 0; i < 3 && i + 1 < t->version; i++) {
            const unsigned m = (f >> (4 + 2 * i)) & 3;
            t->model[i] = m == 1 ? 0 : m == 2 ? 1 : -1;       /* 3: sounds right on both */
        }
        t->free_page = d[0x78]; t->free_pages = d[0x79];
        if (t->version >= 3) t->sid2 = sid_address(d[0x7a]);
        if (t->version >= 4) t->sid3 = sid_address(d[0x7b]);
        if (!t->sid2) { t->sid2 = t->sid3; t->sid3 = 0; if (t->sid2) t->model[1] = t->model[2]; }
        if (t->sid3 == t->sid2) t->sid3 = 0;
    }
    if (t->rsid) t->play = 0;
    if (t->rsid && t->load < 0x07e8) return no(err, en, "This SID file is damaged.");
    if (t->basic) { if (t->load != 0x0801) return no(err, en, "This SID file is damaged."); }
    else if (!t->init) t->init = t->load;
    return 0;
}

/* Is a range outside the tune? */
static bool outside(const sid_tune *t, unsigned a, unsigned size) { return a > t->end || a + size <= t->load; }

/* Find memory: the player must be visible whatever $01 says ($0400-$9FFF,
   $C000-$CFFF); the screen where the VIC-II sees the character ROM. */
static bool place(const sid_tune *t)
{
    const unsigned pages = (sizeof sp_code + 255) / 256, from = t->free_page, to = from + t->free_pages;
    const bool told = from >= 4 && from < 0xff && t->free_pages;
    const unsigned low_page = from < 5 ? 5 : from;              /* the start command is typed in page 4 */
    screen = 0;
    if (outside(t, 0x400, 0x400)) screen = 0x400;
    for (unsigned a = 0x800; !screen && a < 0xa000; a += 0x400)
        if ((a < 0x1000 || (a >= 0x2000 && a < 0x4000) || (a >= 0x8000 && a < 0x9000)) && outside(t, a, 0x400)
            && (!told || (a >> 8 >= from && (a >> 8) + 4 <= to))) screen = (uint16_t)a;
    player = 0;
    if (told)                                                   /* as the file says */
        for (unsigned p = to; p-- > low_page && !player; )
            if ((p + pages <= 0xa0 || (p >= 0xc0 && p + pages <= 0xd0)) && p + pages <= to && outside(t, p << 8, pages * 256)
                && (p << 8 >= screen + 0x400u || (p + pages) << 8 <= screen)) player = (uint16_t)(p << 8);
    if (told && !player)                                        /* only room for one of them: no picture */
        for (unsigned p = to; p-- > low_page && !player; )
            if ((p + pages <= 0xa0 || (p >= 0xc0 && p + pages <= 0xd0)) && p + pages <= to && outside(t, p << 8, pages * 256)) {
                player = (uint16_t)(p << 8);
                screen = 0;
            }
    for (unsigned p = 0xd0 - pages; !player && p >= 5; p--)
        if ((p + pages <= 0xa0 || p >= 0xc0) && outside(t, p << 8, pages * 256)
            && (p << 8 >= screen + 0x400u || (p + pages) << 8 <= screen)) player = (uint16_t)(p << 8);
    if (!player && screen) {                                    /* no picture then */
        player = screen == 0x400 ? 0x600 : screen; screen = 0;
    }
    clock_on = screen && (told ? screen >> 8 >= from && (screen >> 8) + 4u <= to : from == 0 && t->version >= 2);
    return player != 0;
}

int sid_open(const uint8_t *d, unsigned n, unsigned song, char *err, unsigned en)
{
    sid_tune t;
    sid_stop();
    if (sid_parse(d, n, &t, err, en)) return -1;
    if (!t.basic && !place(&t)) return no(err, en, "This tune leaves no memory for the player.");
    sid_now = t;
    first_song = (song >= 1 && song <= t.songs ? song : t.start) - 1;
    started = have_low = false;
    sid_playing = true;
    memset(lengths, 0, sizeof lengths);
    return 0;
}

void sid_lengths(const uint32_t *ms, unsigned n)
{
    for (unsigned i = 0; i < n && i < 256; i++) lengths[i] = (uint32_t)((uint64_t)ms[i] * c64_hz / c64_frame_cycles / 1000);
}

void sid_stop(void) { sid_playing = started = false; }

static uint8_t bank_for(uint16_t a) { return a < 0xa000 ? 0x37 : a < 0xd000 ? 0x36 : a >= 0xe000 ? 0x35 : 0x34; }

/* Values that depend on the song. */
static void set_song(uint8_t *p)
{
    const unsigned s = p[SP_SONG];
    const bool cia = (sid_now.speed >> (s < 32 ? s : 31)) & 1;
    /* A tune for the other kind of C64 is timed by the CIA, at the rate it was
       made for: 60 Hz (the KERNAL's timer value, one for each clock) or 50.12. */
    const bool here = c64_ntsc && c64_hz > 1000000, other = sid_now.ntsc != here;
    p[SP_FLAGS] = (uint8_t)(sid_now.play ? 1 | (cia || other ? 2 : 0) : 0);
    const unsigned timer = !cia && !sid_now.ntsc && other ? c64_hz * 819u / 41052 - 1 : c64_hz > 1000000 ? 0x4295 : 0x4025;
    p[SP_TIMER] = (uint8_t)timer; p[SP_TIMER + 1] = (uint8_t)(timer >> 8);
}

void sid_begin(uint8_t *ram, char keys[12])
{
    const sid_tune *t = &sid_now;
    if (t->basic) {
        const unsigned end = t->end + 1u;
        memcpy(ram + t->load, t->data, end - t->load);
        ram[0x2d] = ram[0x2f] = ram[0x31] = ram[0xae] = (uint8_t)end;
        ram[0x2e] = ram[0x30] = ram[0x32] = ram[0xaf] = (uint8_t)(end >> 8);
        ram[0x30c] = (uint8_t)first_song;
        strcpy(keys, "RUN\r");
        return;
    }
    uint8_t *p = ram + player;
    memcpy(p, sp_code, sizeof sp_code);
    for (unsigned i = 0; i < sizeof sp_reloc / sizeof sp_reloc[0]; i++) p[sp_reloc[i]] = (uint8_t)(p[sp_reloc[i]] + (player >> 8));
    p[SP_SONG] = (uint8_t)first_song; p[SP_SONGS] = (uint8_t)t->songs;
    p[SP_BINIT] = t->rsid ? 0x37 : bank_for(t->init); p[SP_BPLAY] = bank_for(t->play);
    p[SP_INIT + 1] = (uint8_t)t->init; p[SP_INIT + 2] = (uint8_t)(t->init >> 8);
    p[SP_PLAY + 1] = (uint8_t)t->play; p[SP_PLAY + 2] = (uint8_t)(t->play >> 8);
    if (screen) {
        p[SP_VD018] = (uint8_t)((screen >> 6 & 0xf0) | 7);      /* upper and lower case letters */
        p[SP_VDD00] = (uint8_t)(3 - (screen >> 14));
    } else p[SP_VD011] = 0x0b;
    if (t->sid2) { p[SP_SID2] = (uint8_t)t->sid2; p[SP_SID2 + 1] = (uint8_t)(t->sid2 >> 8); }
    if (t->sid3) { p[SP_SID3] = (uint8_t)t->sid3; p[SP_SID3 + 1] = (uint8_t)(t->sid3 >> 8); }
    if (player < 0x800) {
        /* In the screen's memory: no screen clear, and what BASIC prints
           stays in the top lines. */
        p[SP_CINT + 1] = 0xa0; p[SP_CINT + 2] = 0xe5;
        memset(ram + 0x400, 0x20, 0x100);
        ram[0xd3] = ram[0xd6] = 0;                              /* cursor column, line */
        ram[0xd1] = 0; ram[0xd2] = 0x04; ram[0xf3] = 0; ram[0xf4] = 0xd8;
    }
    unsigned a = player, n = 0;
    char d[6];
    strcpy(keys, "SYS");
    do d[n++] = (char)('0' + a % 10); while (a /= 10);
    char *k = keys + 3;
    while (n) *k++ = d[--n];
    *k++ = '\r'; *k = 0;
    started = true;
}

/* ---- the screen ---- */
static uint8_t code_of(uint8_t c)
{
    static const char plain[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
    if (c >= 0xc0) c = (uint8_t)plain[c - 0xc0];
    if (c >= 'a' && c <= 'z') return (uint8_t)(c - 0x60);
    if (c == '@') return 0;
    if (c == '[' || c == ']') return (uint8_t)(c - 0x40);
    if (c == '_') return 0x64;
    return c >= 0x20 && c < 0x5b ? c : c == 0xa9 ? 'c' - 0x60 : 0x20;
}
static unsigned text(uint8_t *s, unsigned x, unsigned y, const char *t)
{
    while (*t && x < 40) s[y * 40 + x++] = code_of((uint8_t)*t++);
    return x;
}
static unsigned number(uint8_t *s, unsigned x, unsigned y, unsigned v, unsigned digits)
{
    char t[8]; unsigned n = sizeof t - 1;
    t[n] = 0;
    do { t[--n] = (char)('0' + v % 10); v /= 10; } while (v || sizeof t - 1 - n < digits);
    return text(s, x, y, t + n);
}

static void draw(uint8_t *s, unsigned song)
{
    const sid_tune *t = &sid_now;
    static const char *const models[] = { "8580 or 6581", "6581", "8580" };
    memset(s, 0x20, 1000);
    text(s, 1, 1, "K-Core Fusion 64 SID Player");
    text(s, 1, 4, "Title"); text(s, 10, 4, t->name);
    text(s, 1, 6, "Author"); text(s, 10, 6, t->author);
    text(s, 1, 8, "Released"); text(s, 10, 8, t->released);
    text(s, 1, 10, "Song");
    unsigned x = number(s, 10, 10, song + 1, 1);
    x = text(s, x, 10, " of "); number(s, x, 10, t->songs, 1);
    if (clock_on) text(s, 1, 12, "Time");
    if (clock_on && lengths[song]) {
        const unsigned l = lengths[song] / c64_fps();
        x = text(s, 17, 12, "of "); x = number(s, x, 12, l / 60, 1); x = text(s, x, 12, ":"); number(s, x, 12, l % 60, 2);
    }
    const uint16_t at[3] = { 0xd400, t->sid2, t->sid3 };
    for (unsigned i = 0; i < 3; i++) {
        if (!at[i]) continue;
        text(s, 1, 14 + i, "SID"); number(s, 5, 14 + i, i + 1, 1);
        char h[6] = "$";
        for (unsigned k = 0; k < 4; k++) h[1 + k] = "0123456789ABCDEF"[(at[i] >> (12 - 4 * k)) & 15];
        h[5] = 0;
        text(s, 10, 14 + i, h); text(s, 17, 14 + i, models[t->model[i] + 1]);
    }
    if (t->ntsc && c64_hz < 1000000) text(s, 1, 18, "Made for NTSC: the pitch is a bit lower");
    if (!t->ntsc && c64_hz > 1000000) text(s, 1, 18, "Made for PAL: the pitch is a bit higher");
    if (t->songs > 1) text(s, 1, 21, "+ -      Next, previous song");
    text(s, 1, 22, "SPACE    Play again from the start");
}

unsigned sid_song(const uint8_t *ram)
{
    return !sid_playing ? 0 : started ? ram[player + SP_SONG] + 1u : first_song + 1;
}

int sid_frame(uint8_t *ram, uint16_t pc)
{
    if (!started) return -1;
    uint8_t *p = ram + player;
    if (p[SP_REQUEST] != 1) {
        if (!have_low) return -1;                               /* SYS is still being typed */
        if (pc >= 0xe5cd && pc <= 0xe5d4 && !sid_now.basic) { started = false; return -1; }   /* RUN/STOP RESTORE: BASIC waits for a key */
        const uint32_t len = lengths[p[SP_SONG]];
        if (++frames % c64_fps() == 0 && clock_on) {
            const unsigned s = frames / c64_fps();
            const unsigned x = number(ram + screen, 10, 12, s / 60, 1);
            text(ram + screen, x, 12, ":"); number(ram + screen, x + 1, 12, s % 60, 2);
        }
        if (!len || frames < len || sid_now.songs < 2) return -1;
        p[SP_SONG] = (uint8_t)(p[SP_SONG] + 1u < sid_now.songs ? p[SP_SONG] + 1 : 0);
        frames = 0;
        return player;                                          /* it starts the song there */
    }
    /* Every song starts with the same memory; the stack is in use. */
    if (!have_low) { memcpy(low, ram, sizeof low); have_low = true; }
    else { memcpy(ram + 2, low + 2, 0xfe); memcpy(ram + 0x200, low + 0x200, 0x200); }
    for (unsigned a = 0x400; a < 0x10000; a += 0x100)
        if (a < player || a >= player + sizeof sp_code) memset(ram + a, 0, 0x100);
    if (screen) draw(ram + screen, p[SP_SONG]);
    memcpy(ram + sid_now.load, sid_now.data, sid_now.end + 1u - sid_now.load);
    set_song(p);
    frames = 0;
    p[SP_REQUEST] = 0;
    return -1;
}
