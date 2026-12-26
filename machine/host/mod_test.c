/* SPDX-License-Identifier: GPL-2.0-or-later
 * mod_test FILE.mod OUT.raw SECONDS: plays with modplay.c, 48000 Hz stereo; prints the C64's screen at the end. */
#include "../modplay.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint8_t file[MOD_FILE_MAX], ram[65536], color[1024];
int main(int c, char **v)
{
    char err[80] = "", keys[12]; mod_status s;
    FILE *f = fopen(v[1], "rb"); if (!f || c < 4) return 2;
    const unsigned n = (unsigned)fread(file, 1, sizeof file, f); fclose(f);
    uint8_t *d = malloc(n); memcpy(d, file, n);          /* exact size: finds reads behind the end */
    if (mod_open(d, n, 48000, err, sizeof err)) { printf("%s\n", err); return 1; }
    /* As after another tune: the C64 resets and is not ready for 3 seconds. */
    mod_begin(ram, keys); ram[0xc0ff]++; mod_frame(ram, color);
    if (mod_open(d, n, 48000, err, sizeof err)) return 1;
    for (unsigned i = 0; i < 150; i++) { int16_t b[960 * 2] = { 0 }; mod_frame(ram, color); mod_mix(b, 960); for (unsigned k = 0; k < 1920; k++) if (b[k]) return printf("sound too early\n"), 1; }
    if (!mod_playing) return printf("stopped while the C64 was starting\n"), 1;
    mod_begin(ram, keys);
    f = fopen(v[2], "wb");
    for (unsigned i = 0; i < (unsigned)(atof(v[3]) * 50); i++) {
        int16_t b[960 * 2] = { 0 };
        ram[0xc0ff]++; mod_frame(ram, color);
        mod_mix(b, 960); fwrite(b, 1, sizeof b, f);
    }
    fclose(f);
    mod_get_status(&s);
    printf("'%s' %u channels, %u positions, length %u.%03u s, now %u.%03u\n", s.title, s.channels, s.positions, s.length_ms / 1000, s.length_ms % 1000, s.ms / 1000, s.ms % 1000);
    for (unsigned y = 0; y < 25; y++) { for (unsigned x = 0; x < 40; x++) { const uint8_t k = ram[0x400 + y * 40 + x]; putchar(k == 0x62 ? '#' : k < 27 && k ? k + 0x60 : k == 0 ? '@' : k); } putchar('\n'); }
    free(d); return 0;
}
