/* SPDX-License-Identifier: GPL-2.0-or-later
 * PC test for netaddr.c. */
#include <stdio.h>
#include <string.h>
#include "../netaddr.h"
static int bad;
static void is(const char *what, int got, int want) { if (got != want) { printf("%s: %d, not %d\n", what, got, want); bad++; } }
static unsigned query(uint8_t *q, const char *name, int suffix)
{
    static const uint8_t h[12] = { 0x12, 0x34, 0x01, 0x10, 0, 1 }; memcpy(q, h, 12); q[12] = 32;
    for (int i = 0; i < 16; i++) { const int c = i == 15 ? suffix : i < (int)strlen(name) ? name[i] : ' '; q[13 + 2 * i] = (uint8_t)('A' + (c >> 4)); q[14 + 2 * i] = (uint8_t)('A' + (c & 15)); }
    q[45] = 0; q[46] = 0; q[47] = 0x20; q[48] = 0; q[49] = 1; return 50;
}
int main(void)
{
    uint8_t b[4], q[60], o[NBNS_ANSWER]; const uint8_t ip[4] = { 192, 168, 200, 162 };
    static const struct { const char *s; int ok; } p[] = { { "192.168.1.20", 1 }, { "0.0.0.0", 1 }, { "255.255.255.255", 1 }, { "256.1.1.1", 0 }, { "1.2.3", 0 }, { "1.2.3.4.5", 0 }, { "", 0 }, { "1..2.3", 0 }, { "1.2.3.4 ", 0 }, { "0001.2.3.4", 0 }, { "a.b.c.d", 0 } };
    for (unsigned i = 0; i < sizeof p / sizeof p[0]; i++) is(p[i].s, net_parse4(p[i].s, b), p[i].ok);
    static const struct { const char *a, *m, *g, *d; int ok; } n[] = {
        { "192.168.1.20", "255.255.255.0", "192.168.1.1", "8.8.8.8", 1 }, { "192.168.1.20", "255.255.255.0", "", "", 1 }, { "10.1.2.3", "255.0.0.0", "10.9.9.9", "", 1 },
        { "192.168.1.20", "255.255.255.252", "192.168.1.21", "", 0 }, { "192.168.1.21", "255.255.255.252", "192.168.1.22", "", 1 },
        { "192.168.1.20", "255.255.0.255", "", "", 0 }, { "192.168.1.20", "0.0.0.0", "", "", 0 }, { "192.168.1.20", "255.255.255.255", "", "", 0 },
        { "192.168.1.0", "255.255.255.0", "", "", 0 }, { "192.168.1.255", "255.255.255.0", "", "", 0 }, { "127.0.0.1", "255.0.0.0", "", "", 0 }, { "224.0.0.5", "255.255.255.0", "", "", 0 },
        { "192.168.1.20", "255.255.255.0", "192.168.2.1", "", 0 }, { "192.168.1.20", "255.255.255.0", "192.168.1.20", "", 0 }, { "192.168.1.20", "255.255.255.0", "", "0.0.0.0", 0 }, { "", "", "", "", 0 },
    };
    for (unsigned i = 0; i < sizeof n / sizeof n[0]; i++) is(n[i].a, !net_problem(n[i].a, n[i].m, n[i].g, n[i].d), n[i].ok);
    static const struct { const char *s; int ok; } m[] = { { "kcore64", 1 }, { "A", 1 }, { "my-c64", 1 }, { "-c64", 0 }, { "c64-", 0 }, { "", 0 }, { "abcdefghijklmno", 1 }, { "abcdefghijklmnop", 0 }, { "my c64", 0 }, { "c_64", 0 } };
    for (unsigned i = 0; i < sizeof m / sizeof m[0]; i++) is(m[i].s, net_name_ok(m[i].s), m[i].ok);
    is("name", nbns_answer(q, query(q, "KCORE64", 0), "kcore64", ip, o), 62); is("id", o[0] << 8 | o[1], 0x1234); is("address", memcmp(o + 58, ip, 4), 0); is("answers", o[7], 1);
    is("files", nbns_answer(q, query(q, "KCORE64", 0x20), "KCore64", ip, o), 62); is("other service", nbns_answer(q, query(q, "KCORE64", 0x1b), "kcore64", ip, o), 0);
    is("longer", nbns_answer(q, query(q, "KCORE645", 0), "kcore64", ip, o), 0); is("shorter", nbns_answer(q, query(q, "KCORE6", 0), "kcore64", ip, o), 0);
    is("15", nbns_answer(q, query(q, "ABCDEFGHIJKLMNO", 0), "abcdefghijklmno", ip, o), 62);
    query(q, "KCORE64", 0); is("cut off", nbns_answer(q, 49, "kcore64", ip, o), 0); q[2] = 0x85; is("an answer", nbns_answer(q, 50, "kcore64", ip, o), 0); q[2] = 0x29; is("registration", nbns_answer(q, 50, "kcore64", ip, o), 0);
    printf("netaddr: %d wrong\n", bad); return bad != 0;
}
