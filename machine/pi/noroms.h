/* SPDX-License-Identifier: GPL-2.0-or-later
 * The kernel without ROMs (SHARE=1), in place of the generated roms.h. It
 * holds no Commodore, JiffyDOS or other ROM data: KERNAL, BASIC and
 * characters are read from the C64 at start, the 1541 ROM comes from a file
 * on the SD card. Until then, and if a ROM is missing, a plain font and a
 * small program of our own that says what is missing are used. */
#pragma once
#define RK_NO_ROMS 1
#define RK_HAVE_DOS1541 1       /* the emulated 1541 is there; its ROM is a file */
static unsigned char rom_basic[8192], rom_kernal[8192], rom_chargen[4096], rom_dos1541[16384];

#include "plainfont.h"

static unsigned char plain_screen_code(char c)          /* lower case character set */
{
    if (c >= 'a' && c <= 'z') return (unsigned char)(c - 96);
    if (c == '@') return 0;
    if (c >= '[' && c <= '_') return (unsigned char)(c - 64);
    return (unsigned char)c;
}

/* A 4K character ROM image from that font: capitals and small letters as on
   the C64, lines and corners for the menu, reversed characters. */
static void plain_chargen(unsigned char *rom)
{
    for (unsigned i = 0; i < 4096; i++) rom[i] = 0;
    for (unsigned set = 0; set < 2; set++) {
        unsigned char *const g = rom + set * 0x800;
        for (unsigned c = 32; c < 127; c++) {
            if (c == 96 || c > 122) continue;
            unsigned sc = plain_screen_code(char(c));
            if (!set) { if (c >= 'a') continue; if (c >= 'A' && c <= 'Z') sc = c - 64; }
            for (unsigned x = 0; x < 5; x++) for (unsigned y = 0; y < 8; y++)
                if (plain_font[c - 32][x] >> y & 1) g[sc * 8 + y] |= (unsigned char)(0x40 >> x);
        }
        /* screen code, arms: 1 left, 2 right, 4 up, 8 down */
        static const unsigned char box[][2] = { { 64, 3 }, { 93, 12 }, { 112, 10 }, { 110, 9 }, { 109, 6 }, { 125, 5 }, { 91, 15 },
                                                { 107, 14 }, { 115, 13 }, { 114, 11 }, { 113, 7 } };
        for (unsigned i = 0; i < sizeof box / sizeof box[0]; i++) {
            unsigned char *const p = g + box[i][0] * 8;
            const unsigned a = box[i][1];
            for (unsigned y = 0; y < 8; y++) p[y] = (unsigned char)(((a & 4) && y <= 4) || ((a & 8) && y >= 3) ? 0x18 : 0);
            for (unsigned y = 3; y <= 4; y++) p[y] |= (unsigned char)((a & 1 ? 0xf8 : 0) | (a & 2 ? 0x1f : 0));
        }
        for (unsigned i = 0; i < 1024; i++) g[1024 + i] = (unsigned char)~g[i];
    }
}

/* An 8K program in the KERNAL's place that shows 25 lines of text. */
static void message_kernal(unsigned char *rom, const char *const *lines, unsigned n)
{
    static const unsigned char start[] = {
        0x78, 0xd8, 0xa2, 0xff, 0x9a,                               /* sei, cld, stack */
        0xa9, 0x2f, 0x85, 0x00, 0xa9, 0x37, 0x85, 0x01,             /* CPU port */
        0xa2, 0x00,
        0xbd, 0x80, 0xe0, 0x30, 0x0c, 0xa8,                         /* loop: register, minus = end */
        0xbd, 0x81, 0xe0, 0x99, 0x00, 0xd0, 0xe8, 0xe8, 0x4c, 0x0f, 0xe0,
        0xa9, 0x07, 0x8d, 0x00, 0xdd, 0xa9, 0x3f, 0x8d, 0x02, 0xdd, /* as the KERNAL: VIC bank 0, serial lines released */
        0xa2, 0x00,
        0xbd, 0x00, 0xe1, 0x9d, 0x00, 0x04, 0xbd, 0x00, 0xe2, 0x9d, 0x00, 0x05,
        0xbd, 0x00, 0xe3, 0x9d, 0x00, 0x06, 0xbd, 0x00, 0xe4, 0x9d, 0x00, 0x07,
        0xa9, 0x01, 0x9d, 0x00, 0xd8, 0x9d, 0x00, 0xd9, 0x9d, 0x00, 0xda, 0x9d, 0x00, 0xdb,
        0xe8, 0xd0, 0xd7,
        0x4c, 0x55, 0xe0,                                           /* stay here */
    };
    static const unsigned char regs[] = { 0x15, 0, 0x1a, 0, 0x16, 0x08, 0x18, 0x17, 0x20, 6, 0x21, 6, 0x11, 0x1b, 0xff };
    for (unsigned i = 0; i < 8192; i++) rom[i] = 0;
    for (unsigned i = 0; i < sizeof start; i++) rom[i] = start[i];
    for (unsigned i = 0; i < sizeof regs; i++) rom[0x80 + i] = regs[i];
    for (unsigned i = 0; i < 1024; i++) rom[0x100 + i] = 32;
    for (unsigned y = 0; y < n && y < 25; y++)
        for (unsigned x = 0; x < 40 && lines[y][x]; x++) rom[0x100 + y * 40 + x] = plain_screen_code(lines[y][x]);
    rom[0xf0] = 0x40;                                               /* rti */
    rom[0x1ffa] = 0xf0; rom[0x1ffb] = 0xe0;
    rom[0x1ffc] = 0x00; rom[0x1ffd] = 0xe0;
    rom[0x1ffe] = 0xf0; rom[0x1fff] = 0xe0;
}
