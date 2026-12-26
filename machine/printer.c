/* SPDX-License-Identifier: GPL-2.0-or-later
 * See printer.h. The printers' codes: MPS-801 as VICE's MPS-803 driver
 * (Copyright (C) the VICE team, GPL-2.0-or-later) takes them, Epson FX-80 from
 * its manual, Okimate 20 from its Commodore handbook and factory test disk.
 *
 * Positions: x in 1/7200 inch, y in 1/3024 inch (1/63, 1/72, 1/144 and 1/216
 * inch are whole numbers). The page has 240 dots per inch, one byte each: a
 * bit per ink. */
#include "printer.h"
#include "plainfont.h"
#include <stdlib.h>
#include <string.h>

uint16_t prn_ring[PRN_RING];
volatile uint32_t prn_in, prn_out;
prn_status prn_stat;

#define W 2040                           /* 8.5 inches */
#define EDGE 48                          /* white above and below: 0.2 inch */
#define H (2640 + 2 * EDGE)              /* 11 inches of paper */
#define PAGE (11 * 3024)
#define LEFT 1800                        /* the first column: 1/4 inch */
#define RIGHT (LEFT + 8 * 7200)
#define TEXT_MAX (1u << 20)
enum { INK_Y = 1, INK_M = 2, INK_C = 4, INK_K = 8 };

static const prn_host *host;
static uint8_t *page;                    /* W x H */
static uint8_t *text; static unsigned text_n;     /* the file, for text and raw data */
static char line[256]; static unsigned line_n;
static int type, output; static bool add_lf = true;
static bool busy;                        /* a file is being made: other tasks wait */
static bool dirty; static uint32_t last_ms; static unsigned number;   /* of the page's file, 0 = none yet */

static struct {
    int x, y;                            /* the head */
    int state, code, need, have; uint8_t par[4];
    int gfx_left, gfx_step, gfx_pins, gfx_have; uint8_t gfx[3];
    int spacing, form, tab[32], ntab, margin, right;
    bool wide, wide_line, rev, lower, quote, bits, bold, twice, under, italic, elite, fine, high, was_cr, esc, g24, msb;
    int script;                          /* 0, 1 super, 2 sub */
    int repeat, skip, ink, pass;         /* pass: Okimate ribbon, -1 = black */
    int skip_lines;
} p;

/* ---------------- paper ---------------- */
static void fill(int x, int y, int w, int h)
{
    int x0 = x / 30, x1 = (x + w) / 30, y0 = y * 5 / 63 + EDGE, y1 = (y + h) * 5 / 63 + EDGE;
    if (x1 <= x0) x1 = x0 + 1;
    if (y1 <= y0) y1 = y0 + 1;
    if (x0 < 0) x0 = 0;
    if (x1 > W) x1 = W;
    if (y0 < 0) y0 = 0;
    if (y1 > H) y1 = H;
    for (int r = y0; r < y1; r++) for (int c = x0; c < x1; c++) page[r * W + c] |= (uint8_t)p.ink;
}
/* A pin's dot, about 1/60 inch, round. */
static void dot(int x, int y)
{
    static const uint8_t shape[4] = { 6, 15, 15, 6 };
    const int x0 = x / 30, y0 = y * 5 / 63 + EDGE;
    if (y0 < 0 || y0 + 4 > H || x0 < 0 || x0 + 4 > W) return;
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) if (shape[r] >> c & 1) page[(y0 + r) * W + x0 + c] |= (uint8_t)p.ink;
}
static void mark(int x, int y, int w, int h)
{
    if (output == PRN_PNG && page) { if (type == PRN_OKIMATE) fill(x, y, w, h); else dot(x, y); }
}
static void used(void) { dirty = true; prn_stat.on_paper = true; }

/* ---------------- PNG ---------------- */
static uint8_t *z; static unsigned zn, zmax; static uint32_t zbits; static int znb;
static uint32_t crc_tab[256];
static void zbyte(uint8_t b) { if (zn < zmax) z[zn] = b; zn++; }
static void put(uint32_t v, int n) { zbits |= v << znb; znb += n; while (znb >= 8) { zbyte((uint8_t)zbits); zbits >>= 8; znb -= 8; } }
static uint32_t turn(uint32_t v, int n) { uint32_t r = 0; while (n--) { r = r << 1 | (v & 1); v >>= 1; } return r; }
static void lit(int s)                   /* the fixed Huffman codes */
{
    if (s < 144) put(turn(0x30u + (unsigned)s, 8), 8);
    else if (s < 256) put(turn(0x190u + (unsigned)s - 144, 9), 9);
    else if (s < 280) put(turn((unsigned)s - 256, 7), 7);
    else put(turn(0xc0u + (unsigned)s - 280, 8), 8);
}
static void copy(int len, int dist)
{
    static const uint16_t lb[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
    static const uint8_t le[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
    int i = 28; while (lb[i] > len) i--;
    lit(257 + i); put((uint32_t)(len - lb[i]), le[i]);
    int d = 0, base = 1, e = 0;
    while (d < 29) { e = d < 4 ? 0 : d / 2 - 1; if (dist < base + (1 << e)) break; base += 1 << e; d++; }
    if (d == 29) e = 13;
    put(turn((uint32_t)d, 5), 5); put((uint32_t)(dist - base), e);
}
static void be32(uint32_t v) { for (int i = 24; i >= 0; i -= 8) zbyte((uint8_t)(v >> i)); }
static unsigned chunk(const char *name, uint32_t len) { be32(len); const unsigned at = zn; for (int i = 0; i < 4; i++) zbyte((uint8_t)name[i]); return at; }
static void chunk_end(unsigned at)
{
    uint32_t c = ~0u;
    for (unsigned i = at; i < zn && i < zmax; i++) c = crc_tab[(c ^ z[i]) & 255] ^ c >> 8;
    be32(~c);
}
static bool png(void)
{
    enum { ROW = W / 2 + 1, RAW = ROW * H };
    static uint32_t hash[8192];
    if (!crc_tab[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320u ^ c >> 1 : c >> 1; crc_tab[i] = c; }
    uint8_t *raw = malloc(RAW);
    zmax = RAW + RAW / 7 + 1024; z = malloc(zmax);
    if (!raw || !z) { free(raw); free(z); z = NULL; return false; }
    uint32_t a = 1, b = 0;
    for (int y = 0; y < H; y++) {
        uint8_t *r = raw + y * ROW; const uint8_t *s = page + y * W;
        *r++ = 0;
        for (int x = 0; x < W; x += 2) *r++ = (uint8_t)(s[x] << 4 | s[x + 1]);
        r -= ROW;
        for (int i = 0; i < ROW; i++) { a += r[i]; b += a; }
        a %= 65521; b %= 65521;
        if (!(y & 63) && host->yield) host->yield();
    }
    zn = 0; zbits = 0; znb = 0;
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
    for (int i = 0; i < 8; i++) zbyte(sig[i]);
    unsigned at = chunk("IHDR", 13); be32(W); be32(H); zbyte(4); zbyte(3); zbyte(0); zbyte(0); zbyte(0); chunk_end(at);
    at = chunk("PLTE", 48);
    for (int i = 0; i < 16; i++) {
        static const uint8_t ink[4][3] = { { 255, 221, 20 }, { 226, 40, 120 }, { 0, 150, 214 }, { 34, 34, 40 } };
        unsigned c[3] = { 255, 255, 255 };
        for (int k = 0; k < 4; k++) if (i >> k & 1) for (int j = 0; j < 3; j++) c[j] = c[j] * ink[k][j] / 255;
        for (int j = 0; j < 3; j++) zbyte((uint8_t)c[j]);
    }
    chunk_end(at);
    at = chunk("pHYs", 9); be32(9449); be32(9449); zbyte(1); chunk_end(at);       /* 240 dots per inch */
    const unsigned len_at = zn; at = chunk("IDAT", 0);
    zbyte(0x78); zbyte(0x01); put(1, 1); put(1, 2);
    memset(hash, 0xff, sizeof hash);
    for (unsigned i = 0, next = 65536; i < RAW; ) {
        unsigned best = 0, from = 0;
        if (i + 4 <= RAW) {
            const uint32_t v = (uint32_t)raw[i] | (uint32_t)raw[i + 1] << 8 | (uint32_t)raw[i + 2] << 16 | (uint32_t)raw[i + 3] << 24;
            uint32_t *h = &hash[v * 2654435761u >> 19];
            const unsigned max = RAW - i < 258 ? RAW - i : 258, c[2] = { *h, i - ROW };
            for (int k = 0; k < 2; k++) if (c[k] < i && i - c[k] <= 32768) {
                unsigned n = 0; while (n < max && raw[c[k] + n] == raw[i + n]) n++;
                if (n > best) { best = n; from = c[k]; }
            }
            *h = i;
        }
        if (best >= 4) { copy((int)best, (int)(i - from)); i += best; } else lit(raw[i++]);
        if (i > next) { next += 65536; if (host->yield) host->yield(); }
    }
    lit(256); if (znb) put(0, 8 - znb);
    be32(b << 16 | a);
    free(raw);
    if (zn + 32 > zmax) { free(z); z = NULL; return false; }
    const uint32_t n = zn - at - 4;
    for (int i = 0; i < 4; i++) z[len_at + (unsigned)i] = (uint8_t)(n >> (24 - 8 * i));
    chunk_end(at);
    at = chunk("IEND", 0); chunk_end(at);
    return true;
}

/* ---------------- files ---------------- */
static void name_of(char *t, unsigned n)
{
    static const char *const ext[] = { ".png", ".txt", ".prn" };
    memcpy(t, "print-000", 9);
    for (int i = 8; i >= 6; i--, n /= 10) t[i] = (char)('0' + n % 10);
    strcpy(t + 9, ext[output]);
}
static void line_out(void)
{
    while (line_n && line[line_n - 1] == ' ') line_n--;
    if (text && text_n + line_n + 2 < TEXT_MAX) { memcpy(text + text_n, line, line_n); text_n += line_n; text[text_n++] = '\r'; text[text_n++] = '\n'; }
    line_n = 0;
}
static void store(void)
{
    if (!dirty || !host) return;
    char t[24];
    static unsigned last;
    if (!number) {
        for (number = last + 1; number < 999; number++) { name_of(t, number); if (!host->exists(t)) break; }
        last = number;
    }
    name_of(t, number);
    bool ok = false;
    if (output == PRN_PNG) { ok = page && png() && host->store(t, z, zn); free(z); z = NULL; }
    else if (text) ok = host->store(t, text, text_n);
    if (ok) strcpy(prn_stat.file, t); else prn_stat.failed++;
    dirty = false;
}
static void new_page(void)
{
    if (prn_stat.on_paper) { store(); prn_stat.pages++; }
    if (page) memset(page, 0, W * H);
    text_n = 0; number = 0; prn_stat.on_paper = dirty = false;
}
static void feed(int d)
{
    if (output == PRN_TEXT && d > 0) { line_out(); if (prn_stat.on_paper) dirty = true; }
    p.y += d;
    if (p.y < 0) p.y = 0;
    if (p.y >= PAGE) {
        /* text and data stay one file */
        if (output == PRN_PNG) new_page();
        p.y -= PAGE;
    }
}
static void form_feed(void)
{
    const int form = p.form > 0 ? p.form : PAGE;
    if (output == PRN_TEXT) { line_out(); if (text && text_n < TEXT_MAX) text[text_n++] = 12; }
    if (form == PAGE) { if (output == PRN_PNG) new_page(); p.y = 0; } else feed(form - p.y % form);
    p.x = LEFT + p.margin;
}

/* ---------------- characters ---------------- */
/* PETSCII graphics, screen codes $40-$7f: 7 rows of 6 dots, the left one is bit 5. */
#define ROWS7(a) { a, a, a, a, a, a, a }
static const uint8_t petscii[64][7] = {
    { 0, 0, 0, 0x3f, 0, 0, 0 }, { 0x0c, 0x1e, 0x3f, 0x3f, 0x0c, 0x1e, 0 }, ROWS7(8), { 0, 0, 0, 0x3f, 0, 0, 0 }, { 0, 0, 0x3f, 0, 0, 0, 0 }, { 0, 0x3f, 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0x3f, 0, 0 }, ROWS7(0x10),
    ROWS7(4), { 0, 0, 0, 0x30, 8, 8, 8 }, { 8, 8, 8, 7, 0, 0, 0 }, { 8, 8, 8, 0x30, 0, 0, 0 }, { 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x3f }, { 0x20, 0x10, 0x10, 8, 4, 2, 1 }, { 1, 2, 2, 4, 8, 0x10, 0x20 }, { 0x3f, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20 },
    { 0x3f, 1, 1, 1, 1, 1, 1 }, { 0x1e, 0x3f, 0x3f, 0x3f, 0x3f, 0x1e, 0 }, { 0, 0, 0, 0, 0, 0x3f, 0 }, { 0x12, 0x3f, 0x3f, 0x3f, 0x1e, 0x0c, 0 }, ROWS7(0x20), { 0, 0, 0, 7, 8, 8, 8 }, { 0x21, 0x12, 0x12, 0x0c, 0x12, 0x12, 0x21 }, { 0x1e, 0x21, 0x21, 0x21, 0x21, 0x1e, 0 },
    { 0x0c, 0x0c, 0x3f, 0x3f, 0x0c, 0x1e, 0 }, ROWS7(2), { 8, 0x1c, 0x3e, 0x3e, 0x1c, 8, 0 }, { 8, 8, 8, 0x3f, 8, 8, 8 }, { 0x28, 0x10, 0x28, 0x10, 0x28, 0x10, 0x28 }, ROWS7(8), { 0, 1, 0x3e, 0x14, 0x14, 0x14, 0 }, { 0x3f, 0x1f, 0x0f, 7, 3, 1, 1 },
    ROWS7(0), ROWS7(0x38), { 0, 0, 0, 0x3f, 0x3f, 0x3f, 0x3f }, { 0x3f, 0, 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0, 0, 0x3f }, ROWS7(0x20), { 0x2a, 0x15, 0x2a, 0x15, 0x2a, 0x15, 0x2a }, ROWS7(1),
    { 0, 0, 0, 0x15, 0x2a, 0x15, 0x2a }, { 0x3f, 0x3e, 0x3c, 0x38, 0x30, 0x20, 0x20 }, ROWS7(3), { 8, 8, 8, 0x0f, 8, 8, 8 }, { 0, 0, 0, 7, 7, 7, 7 }, { 8, 8, 8, 0x0f, 0, 0, 0 }, { 0, 0, 0, 0x38, 8, 8, 8 }, { 0, 0, 0, 0, 0, 0x3f, 0x3f },
    { 0, 0, 0, 0x0f, 8, 8, 8 }, { 8, 8, 8, 0x3f, 0, 0, 0 }, { 0, 0, 0, 0x3f, 8, 8, 8 }, { 8, 8, 8, 0x38, 8, 8, 8 }, ROWS7(0x30), ROWS7(0x38), ROWS7(7), { 0x3f, 0x3f, 0, 0, 0, 0, 0 },
    { 0x3f, 0x3f, 0x3f, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0x3f, 0x3f, 0x3f }, { 1, 1, 1, 1, 1, 1, 0x3f }, { 0, 0, 0, 0x38, 0x38, 0x38, 0x38 }, { 7, 7, 7, 0, 0, 0, 0 }, { 8, 8, 8, 0x38, 0, 0, 0 }, { 0x38, 0x38, 0x38, 0, 0, 0, 0 }, { 0x38, 0x38, 0x38, 7, 7, 7, 7 },
};
static const uint8_t pound[7] = { 0x0e, 0x10, 0x10, 0x3c, 0x10, 0x10, 0x3e }, up[7] = { 8, 0x1c, 0x2a, 8, 8, 8, 8 }, left[7] = { 0, 8, 0x10, 0x3f, 0x10, 8, 0 },
    tick[7] = { 1, 1, 2, 2, 0x14, 8, 0 }, shade[7] = { 0x33, 0x33, 0x0c, 0x0c, 0x33, 0x33, 0x0c }, stripes[7] = { 0x24, 0x12, 9, 0x24, 0x12, 9, 0x24 }, stripes2[7] = { 9, 0x12, 0x24, 9, 0x12, 0x24, 9 };

/* A character as 6 columns, bit 0 on top; returns what a text file gets. */
static char ascii(uint8_t c, uint8_t g[6])
{
    if (c < 32 || c > 126) c = 32;
    for (int i = 0; i < 5; i++) g[i] = plain_font[c - 32][i];
    g[5] = 0;
    return (char)c;
}
static char cbm(uint8_t c, uint8_t g[6])
{
    if (c >= 0x60 && c < 0x80) c = (uint8_t)(c + 0x60);
    else if (c == 0xff) c = 0xde;
    else if (c >= 0xe0) c = (uint8_t)(c - 0x40);
    const uint8_t *r; char t = '#';
    if (c < 0x80) {
        if (c == 0x5c) { r = pound; t = '#'; } else if (c == 0x5e) { r = up; t = '^'; } else if (c == 0x5f) { r = left; t = '_'; }
        else return ascii(p.lower && c >= 'A' && c <= 'Z' ? (uint8_t)(c + 32) : c, g);
    } else {
        if (c < 0xa0) return ascii(32, g);
        const int s = c >= 0xc0 ? c - 0xc0 : c - 0x80;
        if (p.lower && s >= 1 && s <= 26) return ascii((uint8_t)(s + 64), g);
        r = p.lower && s == 0x1e ? shade : p.lower && s == 0x1f ? stripes : p.lower && s == 0x29 ? stripes2 : p.lower && s == 0x3a ? tick : petscii[s];
        static const char like[65] = "-#||---||+++L\\/r7#-#|+X##|#+#|n# ##-_|#|##|+#++_+++||||---J##+##";
        t = like[s];
    }
    for (int x = 0; x < 6; x++) { g[x] = 0; for (int y = 0; y < 7; y++) if (r[y] >> (5 - x) & 1) g[x] |= (uint8_t)(1 << y); }
    return t;
}
static int cell(void)                    /* a character's width */
{
    int w = p.fine ? 420 : p.elite ? 600 : 720;
    return p.wide || p.wide_line ? w * 2 : w;
}
static void newline(void)
{
    static const int gfx7[PRN_TYPES] = { 336, 504, 294 };        /* 1/9, 1/6, 14/144 inch */
    p.x = LEFT + p.margin;
    feed(type != PRN_EPSON && p.bits ? gfx7[type] : p.spacing);
    if (p.skip_lines && p.y > PAGE - p.skip_lines * 504) form_feed();
}
static void print(char t, const uint8_t g[6])
{
    const int w = cell(), dx = w / 6;
    if (p.x + w > (p.right ? LEFT + p.right : RIGHT) + 10) { newline(); p.wide_line = false; }
    if (output == PRN_TEXT) {
        unsigned col = (unsigned)((p.x - LEFT) / w);
        if (col > sizeof line - 2) col = sizeof line - 2;
        while (line_n <= col) line[line_n++] = ' ';
        if (t != ' ') line[col] = t;
    }
    const int pin = type == PRN_MPS801 ? 48 : 42;                /* 1/63 or 1/72 inch */
    const int rows = type == PRN_MPS801 ? 7 : 9;
    int dy = pin, y0 = p.y;
    if (p.script) { dy = pin / 2; if (p.script == 2) y0 += 4 * pin; }
    /* MPS-801: seven pins, so long letters move up one. */
    bool lift = false;
    if (rows == 7) for (int c = 0; c < 6; c++) lift |= g[c] > 127;
    uint16_t m[8] = { 0 };
    for (int c = 0; c < 6; c++) { m[c + 1] = (uint16_t)(lift ? g[c] >> 1 : g[c]); if (p.rev) m[c + 1] ^= 0x7f; if (p.under) m[c + 1] |= 0x100; }
    for (int c = 0; c < 6; c++) for (int r = 0; r < 9; r++) {
        const int slant = p.italic ? (7 - r) * dx / 4 - dx / 2 : 0;
        const int x = p.x + c * dx + (r == 8 ? 0 : slant), y = r == 8 ? p.y + 8 * pin : y0 + r * dy;
        const bool on = m[c + 1] >> r & 1;
        if (type != PRN_OKIMATE) {
            if (!on) continue;
            mark(x, y, dx, dy);
            if (p.wide || p.wide_line) mark(x + dx / 2, y, dx, dy);
            if (r == 8 && type == PRN_EPSON) mark(x + dx / 2, y, dx, dy);
            if (p.bold) mark(x + 60, y, dx, dy);
            if (p.twice) mark(x, y + 14, dx, dy);
            continue;
        }
        /* The Okimate has 12 x 18 fine dots here: the corners are rounded. */
        #define AT(cc, rr) ((rr) >= 0 && (rr) < 8 && (m[(cc) + 1] >> (rr) & 1))
        if (r == 8 || p.rev) { if (on) mark(x, y, dx, dy); continue; }
        const bool u = AT(c, r - 1), d = AT(c, r + 1), l = AT(c - 1, r), q = AT(c + 1, r);
        for (int k = 0; k < 4; k++) {
            const bool a = k & 2 ? d : u, b = k & 1 ? q : l, na = k & 2 ? u : d, nb = k & 1 ? l : q;
            const bool corner = AT(c + (k & 1 ? 1 : -1), r + (k & 2 ? 1 : -1));
            const bool full = on ? !(!a && !b && !corner && na && nb) : a && b && !na && !nb && !corner;
            if (full) mark(x + (k & 1) * dx / 2, y + (k >> 1) * dy / 2, dx - dx / 2, dy - dy / 2);
        }
    }
    p.x += w;
    if (t != ' ' || p.rev || p.under) used();
}

/* ---------------- printers ---------------- */
static void reset(void)
{
    const int x = p.x, y = p.y;
    memset(&p, 0, sizeof p);
    p.x = x ? x : LEFT; p.y = y; p.spacing = 504; p.ink = INK_K; p.pass = -1;
}
static void column7(uint8_t c, int n)    /* Commodore graphics: bit 0 on top */
{
    const int step = p.elite && type == PRN_OKIMATE ? 100 : 120, pin = type == PRN_OKIMATE ? 42 : 48;
    for (; n > 0; n--) {
        if (p.x + step > RIGHT + 10) newline();
        for (int r = 0; r < 7; r++) if (c >> r & 1) mark(p.x, p.y + r * pin, step, pin);
        p.x += step;
    }
    if (c & 0x7f) used();
}
static void column24(uint8_t c)          /* Okimate: 3 bytes */
{
    p.gfx[p.gfx_have++] = c;
    if (p.gfx_have < 3) return;
    p.gfx_have = 0;
    const int step = p.gfx_step;
    if (p.x + step <= RIGHT + 10) for (int b = 0; b < 3; b++) for (int r = 0; r < 8; r++)
        if (p.gfx[b] >> (p.msb ? 7 - r : r) & 1) { mark(p.x, p.y + (b * 8 + r) * 21, step, 21); used(); }
    p.x += step;
}
static void ribbon(void)                 /* the next colour, after the third one black */
{
    static const uint8_t strip[3] = { INK_Y, INK_M, INK_C };
    if (++p.pass > 2) p.pass = -1;
    p.ink = p.pass < 0 ? INK_K : strip[p.pass];
}
enum { S_TEXT, S_PAR, S_GFX, S_G24, S_G24_3, S_LIST, S_SKIP };

static void okimate_esc(uint8_t c)
{
    if (c >= 'a' && c <= 'r') c = (uint8_t)(c - 32);
    switch (c) {
    case 10: case 16: case '%': p.state = S_PAR; p.code = c; p.need = c == 16 ? 2 : 1; p.have = 0; break;
    case 25: p.pass = -1; ribbon(); break;
    case 'C': p.under = true; break;
    case 'D': p.under = false; break;
    case 'J': p.script = 1; break;
    case 'L': p.script = 2; break;
    case 'K': case 'M': p.script = 0; break;
    case 'P': case 'Q': p.high = false; break;
    case 'R': p.high = true; break;
    case 'A': p.skip_lines = 6; break;
    case 'B': p.skip_lines = 0; break;
    }
}
static void move(int x) { if (x >= RIGHT) x = RIGHT; if (type != PRN_OKIMATE || x > p.x) p.x = x; }

/* MPS-801 and Okimate 20 */
static void commodore(uint8_t sa, uint8_t c)
{
    const bool oki = type == PRN_OKIMATE;
    if (p.state == S_G24) {              /* 3 is doubled as data; 3, 2 ends */
        if (c == 3) p.state = S_G24_3; else column24(c);
        return;
    }
    if (p.state == S_G24_3) {
        p.state = S_G24;
        if (c == 3) column24(3);
        else if (c == 14) { p.x = LEFT; feed(504); p.gfx_have = 0; }
        else p.state = S_TEXT;
        return;
    }
    if (p.state == S_GFX) { column24(c); if (!--p.gfx_left) p.state = S_TEXT; return; }
    if (p.state == S_PAR) {
        p.par[p.have++] = c;
        if (p.have < p.need) return;
        p.state = S_TEXT;
        const int a = p.par[0], b = p.par[1];
        switch (p.code) {
        case 26: p.repeat = a ? a : 256; break;
        case 1: move(LEFT + ((a & 15) * 10 + (b & 15)) * cell()); break;
        case 16: move(LEFT + (a << 8 | b) * (oki && p.elite ? 100 : 120)); break;
        case 10: p.x = LEFT; feed(a * 21); p.pass = -1; p.ink = INK_K; break;
        case '%':
            if (a == 'G' || a == 'g') p.italic = true;
            else if (a == 'H' || a == 'h') p.italic = false;
            else if (a == 'O') { p.state = S_PAR; p.code = 'O'; p.need = 2; p.have = 0; }
            break;
        case 'O':                        /* the IBM version's: a count of columns, the top dot is bit 7 */
            p.gfx_left = (a | b << 8) * 3; p.gfx_have = 0; p.gfx_step = 60; p.msb = true;
            if (p.gfx_left) p.state = S_GFX;
            break;
        }
        return;
    }
    if (p.esc) {
        p.esc = false;
        if (oki) { okimate_esc(c); return; }
        if (c == 16) { p.state = S_PAR; p.code = 16; p.need = 2; p.have = 0; return; }
    }
    if (p.bits && c & 0x80 && !(oki && c == 141)) { column7(c, p.repeat ? p.repeat : 1); p.repeat = 0; return; }
    if (c == 13 || (oki && c == 141)) {
        p.lower = sa == 7; p.quote = p.rev = false;
        if (c == 141) p.x = LEFT;
        else if (p.pass >= 0) { p.x = LEFT; ribbon(); }
        else newline();
        return;
    }
    if (!p.quote || p.bits) switch (c) {
    case 3: if (oki) { p.state = S_G24; p.gfx_have = 0; p.msb = false; p.gfx_step = (p.elite ? 50 : 60) * (p.high ? 1 : 2); } return;
    case 8: p.bits = true; return;
    case 10:
        if (p.pass >= 0) { p.pass = -1; p.ink = INK_K; }
        newline(); return;
    case 12: form_feed(); p.pass = -1; p.ink = INK_K; return;
    case 14: p.wide = true; p.bits = false; return;
    case 15: p.wide = p.bits = p.elite = p.fine = false; return;
    case 16: p.state = S_PAR; p.code = 1; p.need = 2; p.have = 0; return;
    case 17: p.lower = true; return;
    case 145: p.lower = false; return;
    case 18: p.rev = true; return;
    case 146: p.rev = false; return;
    case 26: p.state = S_PAR; p.code = 26; p.need = 1; p.have = 0; return;
    case 27: p.esc = true; return;
    case 28: if (oki) { p.elite = true; p.fine = false; } return;
    case 29: if (oki) { p.fine = true; p.elite = false; } return;
    case 129: if (oki) p.wide = false; return;
    }
    if (p.bits) return;
    uint8_t g[6];
    if (c == 34) p.quote = !p.quote;
    if (c < 32 || (c >= 0x80 && c < 0xa0)) {
        if (!p.quote) return;
        const bool r = p.rev; p.rev = true;
        const char t = cbm((uint8_t)(c < 32 ? c + 0x40 : c + 0x40), g);
        print(t, g); p.rev = r; return;
    }
    const char t = cbm(c, g);
    print(t, g);
}

static void epson_line(void) { newline(); p.wide_line = false; p.was_cr = false; }
/* add_lf: a carriage return feeds a line, but only once something is printed
   after it. Before that a line feed, form feed or ESC J takes its place. */
static void settle(void) { if (p.was_cr) epson_line(); }
static void epson_gfx(int m)
{
    static const uint8_t steps[8] = { 120, 60, 60, 30, 90, 100, 80, 50 };     /* 60 120 120 240 80 72 90 144 per inch */
    settle();
    p.gfx_step = steps[m & 7]; p.gfx_have = 0;
    p.gfx_left = (p.par[p.have - 2] | (p.par[p.have - 1] & 31) << 8) * p.gfx_pins;
    p.state = p.gfx_left ? S_GFX : S_TEXT;
}
static void epson(uint8_t sa, uint8_t c)
{
    if (p.state == S_GFX) {
        if (p.gfx_have++ % p.gfx_pins == 0) {
            if (p.x + p.gfx_step <= RIGHT + 10) for (int r = 0; r < 8; r++) if (c << r & 0x80) { mark(p.x, p.y + r * 42, 0, 0); used(); }
        } else if (c & 0x80) { mark(p.x, p.y + 8 * 42, 0, 0); used(); }        /* the ninth pin */
        if (p.gfx_have % p.gfx_pins == 0) p.x += p.gfx_step;
        if (!--p.gfx_left) p.state = S_TEXT;
        return;
    }
    if (p.state == S_SKIP) { if (!--p.skip) p.state = S_TEXT; return; }
    if (p.state == S_LIST) {             /* numbers up to a 0 */
        if (!c) p.state = S_TEXT;
        else if (p.code == 'D' && p.ntab < 32) p.tab[p.ntab++] = c * cell();
        return;
    }
    if (p.esc) {
        p.esc = false; p.code = c; p.have = 0; p.need = 0; p.gfx_pins = 1;
        switch (c) {
        case '0': p.spacing = 378; break;
        case '1': p.spacing = 294; break;
        case '2': p.spacing = 504; break;
        case '4': p.italic = true; break;
        case '5': p.italic = false; break;
        case '@': reset(); break;
        case 'E': p.bold = true; break;
        case 'F': p.bold = false; break;
        case 'G': p.twice = true; break;
        case 'H': p.twice = false; break;
        case 'M': p.elite = true; break;
        case 'P': p.elite = false; break;
        case 'O': p.skip_lines = 0; break;
        case 'T': p.script = 0; break;
        case 14: p.wide_line = true; break;
        case 15: p.fine = true; break;
        case 'D': p.ntab = 0; p.state = S_LIST; break;
        case 'B': p.state = S_LIST; break;
        case '!': case '-': case '/': case '3': case 'A': case 'C': case 'I': case 'J': case 'N': case 'Q': case 'R': case 'S': case 'U': case 'W': case 'a':
        case 'b': case 'i': case 'j': case 'k': case 'l': case 'p': case 'r': case 's': case 't': case 'x': case 'w': case ' ': p.need = 1; break;
        case '%': case '?': case 'K': case 'L': case 'Y': case 'Z': p.need = 2; break;
        case '*': case '^': case '&': case ':': p.need = 3; break;
        }
        if (p.need) p.state = S_PAR;
        return;
    }
    if (p.state == S_PAR) {
        p.par[p.have++] = c;
        if (p.have < p.need) return;
        p.state = S_TEXT;
        const int a = p.par[0]; const bool on = a & 1;
        switch (p.code) {
        case '!': p.elite = a & 1; p.fine = a & 4; p.bold = a & 8; p.twice = a & 16; p.wide = a & 32; p.italic = a & 64; p.under = a & 128; break;
        case '-': p.under = on; break;
        case 'W': p.wide = on; break;
        case '3': p.spacing = a * 14; break;
        case 'A': p.spacing = a * 42; break;
        case 'J': p.was_cr = false; feed(a * 14); break;
        case 'j': p.was_cr = false; feed(-a * 14); break;
        case 'C': if (!a && p.need == 1) { p.need = 2; p.state = S_PAR; } else p.form = p.need == 2 ? p.par[1] * 3024 : a * p.spacing; break;
        case 'N': p.skip_lines = a; break;
        case 'S': p.script = on ? 2 : 1; break;
        case 'l': p.margin = a * cell(); p.x = LEFT + p.margin; break;
        case 'Q': p.right = a * cell(); break;
        case 'b': p.state = S_LIST; break;
        case 'r': { static const uint8_t ink[8] = { INK_K, INK_M, INK_C, INK_M | INK_C, INK_Y, INK_M | INK_Y, INK_C | INK_Y, INK_K }; p.ink = ink[a & 7]; break; }
        case 'K': epson_gfx(0); break;
        case 'L': epson_gfx(1); break;
        case 'Y': epson_gfx(2); break;
        case 'Z': epson_gfx(3); break;
        case '*': epson_gfx(a); break;
        case '^': p.gfx_pins = 2; epson_gfx(a); break;
        case '&': p.skip = (p.par[2] - p.par[1] + 1) * 12; if (p.skip > 0) p.state = S_SKIP; break;
        }
        return;
    }
    switch (c) {
    case 8: if (p.x - cell() >= LEFT) p.x -= cell(); return;
    case 9: {
        const int at = p.x - LEFT; int to = 0;
        if (p.ntab) { for (int i = 0; i < p.ntab && !to; i++) if (p.tab[i] > at) to = p.tab[i]; } else to = (at / (8 * cell()) + 1) * 8 * cell();
        if (to && LEFT + to < RIGHT) p.x = LEFT + to;
        return;
    }
    case 10: case 11: epson_line(); return;
    case 12: p.was_cr = false; form_feed(); p.wide_line = false; return;
    case 13: settle(); p.x = LEFT + p.margin; p.wide_line = false; p.was_cr = add_lf; return;
    case 14: p.wide_line = true; return;
    case 15: p.fine = true; return;
    case 18: p.fine = false; return;
    case 20: p.wide_line = false; return;
    case 27: p.esc = true; return;
    }
    if (sa == 7) {                       /* small and capital letters as on the C64 */
        if (c >= 'A' && c <= 'Z') c = (uint8_t)(c + 32);
        else if ((c >= 0x61 && c <= 0x7a)) c = (uint8_t)(c - 32);
        else if (c >= 0xc1 && c <= 0xda) c = (uint8_t)(c - 128);
    }
    const bool it = p.italic;
    if (c >= 160) { c = (uint8_t)(c - 128); p.italic = true; }
    if (c < 32 || c > 126) { p.italic = it; return; }
    settle();
    uint8_t g[6]; const char t = ascii(c, g);
    print(t, g); p.italic = it;
}

/* ---------------- outside ---------------- */
void prn_init(const prn_host *h) { host = h; reset(); }
static bool paper(void)
{
    if (output == PRN_PNG ? page != NULL : text != NULL) return true;
    if (output == PRN_PNG) { page = malloc(W * H); if (page) memset(page, 0, W * H); return page != NULL; }
    text = malloc(TEXT_MAX); return text != NULL;
}
static void take(uint16_t e)
{
    static int sa = -1;
    const uint8_t c = (uint8_t)e, s = (uint8_t)(e >> 8);
    prn_stat.bytes++;
    if (!paper()) { prn_stat.failed++; return; }
    if (output == PRN_RAW) { if (text_n < TEXT_MAX) text[text_n++] = c; used(); return; }
    if (type == PRN_OKIMATE && s == 10) { p.x = LEFT; reset(); return; }
    if (s != sa) { sa = s; if (type != PRN_EPSON) p.lower = s == 7; }
    if (type == PRN_EPSON) epson(s, c); else commodore(s, c);
}
static void step(unsigned max, uint32_t ms)
{
    if (prn_in == prn_out) { if (dirty && ms - last_ms > 5000) { if (output == PRN_TEXT && line_n) { char k[256]; const unsigned n = line_n, tn = text_n; memcpy(k, line, n); line_out(); store(); memcpy(line, k, n); line_n = n; text_n = tn; } else store(); } return; }
    const uint32_t in = __atomic_load_n(&prn_in, __ATOMIC_ACQUIRE);
    uint32_t o = prn_out;
    for (; o != in && max; max--, o++) take(prn_ring[o % PRN_RING]);
    __atomic_store_n(&prn_out, o, __ATOMIC_RELEASE);
    last_ms = ms;
}
static void enter(void) { while (busy) if (host && host->yield) host->yield(); busy = true; }
void prn_step(unsigned max, uint32_t ms) { if (busy) return; busy = true; step(max, ms); busy = false; }
static void eject(void)
{
    while (prn_in != prn_out) { step(4096, last_ms); if (host && host->yield) host->yield(); }
    if (output == PRN_TEXT && line_n) line_out();
    new_page();
    p.x = LEFT; p.y = 0; p.state = S_TEXT; p.esc = p.bits = p.quote = false; reset();
}
void prn_eject(void) { enter(); eject(); busy = false; }
void prn_setup(int t, int o, bool lf)
{
    add_lf = lf;
    if (t == type && o == output) return;
    enter(); eject();
    type = t; output = o;
    p.x = p.y = 0; reset();
    busy = false;
}
