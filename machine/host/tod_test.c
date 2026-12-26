/* SPDX-License-Identifier: GPL-2.0-or-later
 * PC test: CIA 1's clock following the time of day (rk_cia_tod). */
#include <stdio.h>
#include "../cia/rk-cia.h"
CLOCK maincpu_clk;
uint8_t rk_cia_port_read(int n, int port) { (void)n; (void)port; return 0xff; }
bool rk_cia2_flag(void) { return 0; }
static int bad;
#define IS(w, g, v) do { const long a_ = (long)(g), b_ = (long)(v); if (a_ != b_) { printf("%s: %ld, not %ld\n", w, a_, b_); bad++; } } while (0)
static unsigned bcd(uint8_t v) { return (v >> 4) * 10u + (v & 15); }
/* As a program reads it: hours first, tenths last. */
static unsigned rd(void)
{
    const uint8_t h = rk_cia_read(0, 11), m = rk_cia_read(0, 10), s = rk_cia_read(0, 9), t = rk_cia_read(0, 8);
    if (!(h & 0x1f) || bcd(h & 0x1f) > 12 || bcd(m) > 59 || bcd(s) > 59 || t > 9) { printf("no time: %02x %02x %02x %x\n", h, m, s, t); bad++; }
    return ((bcd(h & 0x1f) % 12 + (h & 0x80 ? 12 : 0)) * 3600 + bcd(m) * 60 + bcd(s)) * 10 + t;
}
static unsigned last, irqs;
static void run(unsigned start, unsigned seconds, const char *what)
{
    const CLOCK c0 = maincpu_clk; CLOCK frame = c0; unsigned worst = 0;
    last = 864001;
    while (maincpu_clk - c0 < (CLOCK)seconds * 985248) {
        if (maincpu_clk >= frame) { rk_cia_tod((unsigned)((start + (maincpu_clk - c0) * 10 / 985248) % 864000)); frame += 19656; }
        const unsigned want = (unsigned)((start + (maincpu_clk - c0) * 10 / 985248) % 864000), got = rd();
        const unsigned off = (got + 864000 - want) % 864000 > 432000 ? (want + 864000 - got) % 864000 : (got + 864000 - want) % 864000;
        if (off > worst) worst = off;
        if (last != 864001 && (got + 864000 - last) % 864000 > 1) { printf("%s: from %u to %u\n", what, last, got); bad++; }
        last = got;
        for (int i = 0; i < 997; i++) { maincpu_clk++; if (maincpu_clk >= rk_cia_next_alarm) rk_cia_dispatch(maincpu_clk); }
        if (rk_cia_int[0]) { rk_cia_read(0, 13); irqs++; }
    }
    if (worst > 1) { printf("%s: %u tenths off\n", what, worst); bad++; }
}
int main(void)
{
    rk_cia_init();
    static const unsigned at[] = { 0, 12 * 36000 - 300, 24 * 36000 - 300, 13 * 36000 - 300, 1 * 36000 - 300, 10 * 36000 - 300, 612345 };
    for (int hz = 0; hz < 2; hz++) for (unsigned i = 0; i < sizeof at / sizeof at[0]; i++) {
        char t[40]; sprintf(t, "%s Hz from %u", hz ? "50" : "60", at[i]);
        rk_cia_reset(); rk_cia_store(0, 14, hz ? 0x91 : 0x11); run(at[i], 60, t);
    }
    /* An alarm rings once a day, also where all four registers change. */
    for (int k = 0; k < 2; k++) {
        rk_cia_reset(); irqs = 0;
        rk_cia_store(0, 15, 0x80); rk_cia_store(0, 11, k ? 0x92 : 0x11); rk_cia_store(0, 10, 0x59 * !k); rk_cia_store(0, 9, 0x59 * !k); rk_cia_store(0, 8, 9 * !k); rk_cia_store(0, 15, 0);
        rk_cia_store(0, 13, 0x84);
        run(12 * 36000 - 200, 30, "alarm"); IS("alarm", irqs, k ? 1 : 1);
        irqs = 0; run(13 * 36000 - 200, 30, "no alarm"); IS("no alarm", irqs, 0);
    }
    /* A program's own time stays its own, until the next reset. */
    rk_cia_reset(); rk_cia_tod(400000);
    rk_cia_store(0, 14, 0x91); rk_cia_store(0, 11, 0x03); rk_cia_store(0, 10, 0x04); rk_cia_store(0, 9, 0x05); rk_cia_store(0, 8, 0);
    for (int i = 0; i < 50 * 10; i++) { rk_cia_tod(500000 + i / 5); for (int j = 0; j < 19656; j++) { maincpu_clk++; if (maincpu_clk >= rk_cia_next_alarm) rk_cia_dispatch(maincpu_clk); } }
    const unsigned g = rd(); IS("own time", g >= (3 * 3600 + 4 * 60 + 5) * 10 + 98 && g <= (3 * 3600 + 4 * 60 + 5) * 10 + 101, 1);
    rk_cia_reset(); rk_cia_tod(400000); IS("after a reset", rd(), 400000);
    printf(bad ? "%d wrong\n" : "all right\n", bad); return bad != 0;
}
