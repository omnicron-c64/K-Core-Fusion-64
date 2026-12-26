/* SPDX-License-Identifier: GPL-2.0-or-later
 * PC test for nettime.c. "zones": a line "name utc minutes" for each hour of
 * many years, to compare with the tz database (tools/tzcheck.py). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../nettime.h"
static int bad;
#define IS(what, got, want) do { const long long g_ = (long long)(got), w_ = (long long)(want); if (g_ != w_) { printf("%s: %lld, not %lld\n", what, g_, w_); bad++; } } while (0)
/* A server in memory. */
static int opened, state = 1, mode, sends; static uint8_t q[48]; static bool waiting; static uint64_t now, server_ms = 1798000000500ull;
static void put(uint8_t *p, uint64_t ms) { const uint32_t s = (uint32_t)(ms / 1000 + 2208988800ull), f = (uint32_t)(((ms % 1000) << 32) / 1000 + 1); for (int i = 0; i < 4; i++) { p[i] = (uint8_t)(s >> (24 - 8 * i)); p[4 + i] = (uint8_t)(f >> (24 - 8 * i)); } }
static void o_(unsigned h, bool tcp, const char *n, uint16_t p) { (void)h; (void)n; opened++; IS("udp", tcp, 0); IS("port", p, 123); waiting = false; }
static int s_(unsigned h) { (void)h; return state; }
static int w_(unsigned h, const uint8_t *b, unsigned n) { (void)h; IS("length", n, 48); memcpy(q, b, 48); waiting = true; sends++; return (int)n; }
static int r_(unsigned h, uint8_t *b, unsigned n)
{
    (void)h; (void)n;
    if (!waiting || mode == 1) return 0;
    waiting = false; memset(b, 0, 48); b[0] = 0x24; b[1] = 2; memcpy(b + 24, q + 40, 8);
    put(b + 32, server_ms); put(b + 40, server_ms + 4);
    if (mode == 2) b[1] = 0;
    if (mode == 3) b[24] ^= 1;
    if (mode == 4) b[0] |= 0xc0;
    if (mode == 5) memset(b + 40, 0, 8);
    if (mode == 6) return 20;
    return 48;
}
static void c_(unsigned h) { (void)h; }
static bool run(unsigned ms) { bool got = false; for (unsigned i = 0; i < ms; i += 10) { now += 10; got |= nt_step(now, true); } return got; }
int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "zones")) {
        for (int z = 0; z < nt_zone_count; z++) for (uint64_t t = 1767225600ull - 86400; t < 2082758400ull; t += 1800) {
            static int last; const int o = nt_offset(z, NT_SUMMER_AUTO, t);
            if (t == 1767225600ull - 86400 || o != last) printf("%s %llu %d\n", nt_zones[z].name, (unsigned long long)t, o);
            last = o;
        }
        return 0;
    }
    const nt_net n = { o_, s_, r_, w_, c_, 0 }; uint64_t u;
    nt_start(&n);
    IS("off", run(1000), 0); IS("off: nothing asked", opened, 0);
    nt_config(true, "a.example"); IS("no network", nt_step(now, false), 0); IS("not opened", opened, 0);
    IS("time", run(100), 1); IS("known", nt_utc(now, &u), 1);
    IS("right", llabs((long long)(u - (server_ms + 4))) < 120, 1); IS("state", nt_info()->state, NT_SET);
    IS("an hour quiet", run(3500 * 1000), 0); IS("once", opened, 1); IS("again", run(200 * 1000), 1); IS("twice", opened, 2);
    for (mode = 1; mode <= 6; mode++) { nt_config(false, "a"); IS("off", nt_utc(now, &u), 0); nt_config(true, "a"); char t[20]; sprintf(t, "mode %d", mode); const int o = opened; IS(t, run(20000), 0); IS(t, nt_info()->state, NT_FAILED); IS("one try", opened, o + 1); }
    const int o = opened; run(24 * 3600 * 1000); IS("retries in a day", opened - o < 32 && opened - o > 20, 1);
    state = -1; nt_config(false, "a"); nt_config(true, "b"); run(1000); IS("not found", nt_info()->state, NT_FAILED);
    state = 1; mode = 0; nt_ask(); IS("asked by hand", run(100), 1);
    nt_config(true, "c"); IS("other server", run(100), 1);
    /* after 2036 */
    server_ms = 2400000000000ull; nt_ask(); run(100); nt_utc(now, &u); IS("2046", u / 100000, server_ms / 100000);
    IS("Berlin winter", nt_offset(nt_zone_find("Europe/Berlin"), 0, 1798000000), 60); IS("off", nt_offset(nt_zone_find("Europe/Berlin"), 1, 1783000000), 60); IS("on", nt_offset(nt_zone_find("America/Phoenix"), 2, 1798000000), -360);
    IS("unknown", nt_zone_find("Mars"), -1);
    printf(bad ? "%d wrong\n" : "all right\n", bad); return bad != 0;
}
