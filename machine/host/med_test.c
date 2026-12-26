/* SPDX-License-Identifier: GPL-2.0-or-later
 * med_test FILE.med TICKS [OUT.raw]: one line per tick and track for med_test.py. */
#include "../modplay.c"
#include <stdio.h>
#include <stdlib.h>
static uint8_t file[MOD_FILE_MAX];
int main(int c, char **a)
{
    char err[80] = ""; FILE *f = fopen(a[1], "rb"); if (!f || c < 3) return 2;
    const unsigned n = (unsigned)fread(file, 1, sizeof file, f); fclose(f);
    uint8_t *d = malloc(n ? n : 1); memcpy(d, file, n);  /* exact size: finds reads behind the end */
    if (mod_open(d, n, 48000, err, sizeof err)) { printf("error %s\n", err); return 1; }
    printf("song %u %u %u %s\n", sg.channels, sg.positions, length_ms, sg.title);
    for (unsigned i = 1; i <= sg.samples; i++) printf("sample %u %u %s\n", i, (unsigned)sg.s[i].len, sg.s[i].name);
    paused = false; f = c > 3 ? fopen(a[3], "wb") : 0;
    for (int t = atoi(a[2]); t > 0; t--) {
        tick(&pl, vc);
        /* the position after the tick; then track: Hz, volume, playing, first value */
        printf("tick %u %u %u %u", pl.pos, pl.row, pl.tick, pl.left);
        for (unsigned i = 0; i < sg.channels; i++) printf(" %.1f:%d:%d:%d", vc[i].p ? vc[i].step * 48000.0 / 4294967296.0 : 0.0, vc[i].target / 256, vc[i].p != 0, vc[i].p ? vc[i].p[0] : 0);
        putchar('\n');
        while (pl.left) { int16_t b[512] = { 0 }; const unsigned k = pl.left < 256 ? pl.left : 256; mod_mix(b, k); if (f) fwrite(b, 4, k, f); }
    }
    if (f) fclose(f);
    free(d); return 0;
}
