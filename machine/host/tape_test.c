/* SPDX-License-Identifier: GPL-2.0-or-later
 * tape_test FILE.tap ...: damaged copies of tapes, played with random buttons,
 * motor and seeks. Time must go on, and nothing outside the file be read
 * (each copy ends at the end of its own malloc: build with -fsanitize where there is one). */
#include "../tape.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint32_t s = 1;
static uint32_t rnd(void) { s ^= s << 13; s ^= s >> 17; return s ^= s << 5; }
int main(int argc, char **argv)
{
    unsigned bad = 0, in = 0, refused = 0; uint64_t edges = 0;
    for (int a = 1; a < argc; a++) {
        static uint8_t d[1 << 20]; FILE *f = fopen(argv[a], "rb"); if (!f) { printf("%s?\n", argv[a]); return 1; }
        const unsigned n = (unsigned)fread(d, 1, sizeof d, f); fclose(f);
        for (int t = 0; t < 1500; t++) {
            const unsigned m = rnd() % 3 ? rnd() % (n < 5000 ? n + 1 : 5000) : rnd() % 60;
            uint8_t *c = malloc(m ? m : 1); memcpy(c, d, m);
            for (unsigned k = rnd() % 12; k-- && m; ) c[rnd() % (rnd() & 1 ? m : m < 24 ? m : 24)] = (uint8_t)(rnd() & 1 ? 0 : rnd());
            char err[8];
            if (tape_insert(c, m, rnd() & 1 ? 985248 : 1022727, err, sizeof err)) { refused++; free(c); continue; }
            in++;
            uint64_t clk = 1000;
            tape_motor(true, clk); tape_play(true, clk);
            for (int k = 0; k < 4000; k++) {
                if (tape_next != TAPE_NEVER && rnd() % 40) {
                    if (tape_next < clk) { bad++; break; }
                    clk = tape_next; const uint64_t was = tape_next; edges += tape_event(clk);
                    if (tape_next <= was && tape_next != TAPE_NEVER) { static int same; if (++same > 100000) { bad++; break; } }
                } else {
                    clk += rnd() % 50000; if (tape_next < clk) clk = tape_next;
                    switch (rnd() % 5) { case 0: tape_motor(rnd() & 1, clk); break; case 1: tape_play(rnd() & 1, clk); break;
                    case 2: tape_seek(rnd() % 200000, clk); break; default: tape_motor(true, clk); tape_play(true, clk); }
                }
                tape_status st; tape_get_status(&st); if (st.ms > st.length_ms) { bad++; break; }
            }
            tape_motor(false, clk); tape_remove(); free(c);
        }
    }
    printf("%u damaged tapes played, %u refused, %llu edges, %u wrong\n", in, refused, (unsigned long long)edges, bad);
    return bad != 0;
}
