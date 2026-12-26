/* SPDX-License-Identifier: GPL-2.0-or-later
 * PC test for printer.c: printer_test TYPE OUTPUT SA FILE... prints each file. */
#include <stdio.h>
#include <stdlib.h>
#include "../printer.h"
static bool exists(const char *n) { FILE *f = fopen(n, "rb"); if (f) fclose(f); return f != NULL; }
static bool store(const char *n, const uint8_t *d, unsigned k) { FILE *f = fopen(n, "wb"); fwrite(d, 1, k, f); fclose(f); printf("%s: %u bytes\n", n, k); return true; }
int main(int c, char **v)
{
    static const prn_host h = { exists, store, NULL };
    prn_init(&h); prn_setup(atoi(v[1]), atoi(v[2]), true);
    for (int i = 4; i < c; i++) {
        FILE *f = fopen(v[i], "rb"); int b;
        while ((b = fgetc(f)) != EOF) { prn_ring[prn_in++ % PRN_RING] = (uint16_t)(atoi(v[3]) << 8 | b); prn_step(9, 0); }
        fclose(f); prn_step(9, 6000); prn_eject();
    }
    printf("%u bytes, %u pages, %u failed\n", prn_stat.bytes, prn_stat.pages, prn_stat.failed);
    return 0;
}
