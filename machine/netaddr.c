/* SPDX-License-Identifier: GPL-2.0-or-later
 * See netaddr.h. */
#include "netaddr.h"

bool net_parse4(const char *s, uint8_t ip[4])
{
    for (int i = 0; i < 4; i++) {
        unsigned v = 0, n = 0;
        for (; *s >= '0' && *s <= '9' && n < 4; s++, n++) v = v * 10 + (unsigned)(*s - '0');
        if (!n || n > 3 || v > 255 || *s != (i < 3 ? '.' : 0)) return false;
        ip[i] = (uint8_t)v;
        s++;
    }
    return true;
}

static uint32_t word(const uint8_t b[4]) { return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3]; }

const char *net_problem(const char *ip, const char *mask, const char *gateway, const char *dns)
{
    uint8_t b[4];
    if (!net_parse4(ip, b)) return "The IP address is missing or wrong.";
    const uint32_t a = word(b);
    if (!net_parse4(mask, b)) return "The subnet mask is missing or wrong.";
    const uint32_t m = word(b), host = ~m;
    if ((host & (host + 1)) || m < 0xff000000u || host < 3) return "The subnet mask is wrong. Most networks use 255.255.255.0.";
    if (a >> 24 == 0 || a >> 24 == 127 || a >> 24 >= 224) return "This IP address is not for a device.";
    if (!(a & host) || (a & host) == host) return "The first and the last IP address of a network are not for devices.";
    if (*gateway) {
        if (!net_parse4(gateway, b)) return "The gateway is wrong.";
        if ((word(b) ^ a) & m) return "The gateway is not in the same network as the IP address.";
        if (word(b) == a) return "The gateway has the RAD's own IP address.";
    }
    if (*dns && (!net_parse4(dns, b) || !word(b))) return "The DNS server is wrong.";
    return 0;
}

bool net_name_ok(const char *s)
{
    unsigned n = 0;
    for (; s[n]; n++) {
        const char c = s[n];
        const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (n >= NET_NAME_MAX || (!letter && (c != '-' || !n || !s[n + 1]))) return false;
    }
    return n != 0;
}

unsigned nbns_answer(const uint8_t *q, unsigned len, const char *name, const uint8_t ip[4], uint8_t out[NBNS_ANSWER])
{
    /* One question, a plain query (no answer, registration ...), type NB, class IN */
    if (len < 50 || (q[2] & 0xf8) || q[4] || q[5] != 1 || q[12] != 32 || q[45] || q[46] || q[47] != 0x20 || q[48] || q[49] != 1) return 0;
    unsigned end = 0;
    for (unsigned i = 0; i < 16; i++) {
        const uint8_t h = (uint8_t)(q[13 + i * 2] - 'A'), l = (uint8_t)(q[14 + i * 2] - 'A');
        if (h > 15 || l > 15) return 0;
        uint8_t c = (uint8_t)(h << 4 | l), want;
        if (i == 15) { if (c != 0x00 && c != 0x20) return 0; break; }       /* a computer, or its files */
        if (!name[end]) want = ' '; else { want = (uint8_t)name[end++]; if (want >= 'a' && want <= 'z') want = (uint8_t)(want - 32); }
        if (c >= 'a' && c <= 'z') c = (uint8_t)(c - 32);
        if (c != want) return 0;
    }
    if (name[end]) return 0;
    static const uint8_t head[10] = { 0x85, 0x00, 0, 0, 0, 1, 0, 0, 0, 0 }, tail[12] = { 0, 0x20, 0, 1, 0, 0, 1, 0x2c, 0, 6, 0, 0 };  /* 300 seconds */
    out[0] = q[0]; out[1] = q[1];
    for (int i = 0; i < 10; i++) out[2 + i] = head[i];
    for (int i = 0; i < 34; i++) out[12 + i] = q[12 + i];
    for (int i = 0; i < 12; i++) out[46 + i] = tail[i];
    for (int i = 0; i < 4; i++) out[58 + i] = ip[i];
    return NBNS_ANSWER;
}
