/* SPDX-License-Identifier: GPL-2.0-or-later
 * See songlen.h. MD5 after RFC 1321. */
#include <string.h>
#include "songlen.h"

static void md5_block(uint32_t h[4], const uint8_t *p)
{
    static const uint8_t rot[4][4] = { { 7, 12, 17, 22 }, { 5, 9, 14, 20 }, { 4, 11, 16, 23 }, { 6, 10, 15, 21 } };
    static const uint32_t K[64] = {   /* 2^32 * |sin(i + 1)| */
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
    };
    uint32_t w[16], a = h[0], b = h[1], c = h[2], d = h[3];
    for (unsigned i = 0; i < 16; i++) w[i] = p[i * 4] | (uint32_t)p[i * 4 + 1] << 8 | (uint32_t)p[i * 4 + 2] << 16 | (uint32_t)p[i * 4 + 3] << 24;
    for (unsigned i = 0; i < 64; i++) {
        uint32_t f; unsigned g;
        switch (i / 16) {
        case 0: f = (b & c) | (~b & d); g = i; break;
        case 1: f = (d & b) | (~d & c); g = (5 * i + 1) & 15; break;
        case 2: f = b ^ c ^ d; g = (3 * i + 5) & 15; break;
        default: f = c ^ (b | ~d); g = (7 * i) & 15;
        }
        const uint32_t t = a + f + K[i] + w[g];
        const unsigned r = rot[i / 16][i & 3];
        a = d; d = c; c = b; b += t << r | t >> (32 - r);
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
}

void songlen_begin(songlen *s, const uint8_t *file, unsigned n)
{
    uint32_t h[4] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 };
    uint8_t last[128] = { 0 };
    unsigned i = 0;
    for (; i + 64 <= n; i += 64) md5_block(h, file + i);
    const unsigned rest = n - i, end = rest < 56 ? 64 : 128;
    memcpy(last, file + i, rest);
    last[rest] = 0x80;
    for (unsigned k = 0; k < 5; k++) last[end - 8 + k] = (uint8_t)((uint64_t)n * 8 >> (8 * k));
    for (i = 0; i < end; i += 64) md5_block(h, last + i);
    memset(s, 0, sizeof *s);
    for (i = 0; i < 32; i++) s->want[i] = "0123456789abcdef"[h[i / 8] >> ((i % 8 / 2) * 8 + (i & 1 ? 0 : 4)) & 15];
}

/* state 0: comparing at a line's start, 1: to the line's end, 2: minutes,
   3: seconds, 4: their decimals, 5: to the next length, 6: done */
static void take(songlen *s)
{
    if (s->state == 3) s->ms += s->part * 1000;
    if (s->state == 4) { while (s->digits++ < 3) s->part *= 10; s->ms += s->part; }
    if ((s->state == 3 || s->state == 4) && s->songs < 256) s->len[s->songs++] = s->ms;
    s->ms = s->part = s->digits = 0;
}
bool songlen_feed(songlen *s, const char *d, unsigned n)
{
    for (const char *e = d + n; d < e && s->state != 6; d++) {
        const char c = *d;
        if (s->state == 1) {
            while (d < e && *d != '\n') d++;
            if (d == e) break;
            s->state = 0; s->pos = 0;
        }
        else if (!s->state) {
            if (c == '\n') s->pos = 0;
            else if (s->pos == 32) s->state = c == '=' ? 2 : 1;
            else if ((c >= 'A' && c <= 'F' ? c + 32 : c) == s->want[s->pos]) s->pos++;
            else s->state = 1;
        }
        else if (c == '\n' || c == '\r') { take(s); s->state = 6; }
        else if (c == ' ') { take(s); s->state = 2; }
        else if (s->state == 5) { }
        else if (c >= '0' && c <= '9') {
            if (s->state != 4) { if (s->part < 6000) s->part = s->part * 10 + (uint32_t)(c - '0'); }
            else if (s->digits < 3) { s->part = s->part * 10 + (uint32_t)(c - '0'); s->digits++; }
        }
        else if (c == ':' && s->state == 2) { s->ms = s->part * 60000; s->part = 0; s->state = 3; }
        else if (c == '.' && s->state == 3) { s->ms += s->part * 1000; s->part = 0; s->state = 4; }
        else { take(s); s->state = 5; }         /* "1:17(G)" in old lists */
    }
    return s->state == 6;
}
unsigned songlen_end(songlen *s) { if (s->state >= 2 && s->state < 6) { take(s); s->state = 6; } return s->songs; }
