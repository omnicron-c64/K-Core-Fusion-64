/* SPDX-License-Identifier: GPL-2.0-or-later
 * Time from an NTP server (RFC 5905, as a simple client), and time zones. */
#include "nettime.h"
#include <string.h>

/* ---- time zones ---- */
enum { R_NONE, R_EU, R_US, R_AU, R_NZ, R_CL };
const nt_zone nt_zones[] = {
    { "UTC", "UTC", 0, R_NONE },
    { "Pacific/Pago_Pago", "-11   Pago Pago", -660, R_NONE },
    { "Pacific/Honolulu", "-10   Honolulu", -600, R_NONE },
    { "America/Anchorage", "-9    Anchorage", -540, R_US },
    { "America/Los_Angeles", "-8    Los Angeles", -480, R_US },
    { "America/Phoenix", "-7    Phoenix (Arizona)", -420, R_NONE },
    { "America/Denver", "-7    Denver", -420, R_US },
    { "America/Chicago", "-6    Chicago", -360, R_US },
    { "America/Mexico_City", "-6    Mexico City", -360, R_NONE },
    { "America/New_York", "-5    New York, Toronto", -300, R_US },
    { "America/Bogota", "-5    Bogota, Lima", -300, R_NONE },
    { "America/Halifax", "-4    Halifax", -240, R_US },
    { "America/Caracas", "-4    Caracas, La Paz", -240, R_NONE },
    { "America/Santiago", "-4    Santiago", -240, R_CL },
    { "America/St_Johns", "-3:30 Newfoundland", -210, R_US },
    { "America/Sao_Paulo", "-3    Sao Paulo, Buenos Aires", -180, R_NONE },
    { "Atlantic/South_Georgia", "-2    South Georgia", -120, R_NONE },
    { "Atlantic/Azores", "-1    Azores", -60, R_EU },
    { "Europe/London", "+0    London, Dublin, Lisbon", 0, R_EU },
    { "Europe/Berlin", "+1    Berlin, Paris, Rome", 60, R_EU },
    { "Africa/Lagos", "+1    Lagos, Algiers", 60, R_NONE },
    { "Europe/Helsinki", "+2    Helsinki, Athens, Kyiv", 120, R_EU },
    { "Africa/Johannesburg", "+2    Johannesburg", 120, R_NONE },
    { "Europe/Moscow", "+3    Moscow, Istanbul", 180, R_NONE },
    { "Asia/Tehran", "+3:30 Tehran", 210, R_NONE },
    { "Asia/Dubai", "+4    Dubai", 240, R_NONE },
    { "Asia/Kabul", "+4:30 Kabul", 270, R_NONE },
    { "Asia/Karachi", "+5    Karachi, Tashkent", 300, R_NONE },
    { "Asia/Kolkata", "+5:30 India, Sri Lanka", 330, R_NONE },
    { "Asia/Kathmandu", "+5:45 Kathmandu", 345, R_NONE },
    { "Asia/Dhaka", "+6    Dhaka", 360, R_NONE },
    { "Asia/Yangon", "+6:30 Yangon", 390, R_NONE },
    { "Asia/Bangkok", "+7    Bangkok, Jakarta", 420, R_NONE },
    { "Asia/Singapore", "+8    Singapore, Beijing", 480, R_NONE },
    { "Asia/Tokyo", "+9    Tokyo, Seoul", 540, R_NONE },
    { "Australia/Darwin", "+9:30 Darwin", 570, R_NONE },
    { "Australia/Adelaide", "+9:30 Adelaide", 570, R_AU },
    { "Australia/Brisbane", "+10   Brisbane", 600, R_NONE },
    { "Australia/Sydney", "+10   Sydney, Melbourne", 600, R_AU },
    { "Pacific/Noumea", "+11   Noumea", 660, R_NONE },
    { "Pacific/Auckland", "+12   Auckland", 720, R_NZ },
    { "Pacific/Fiji", "+12   Fiji", 720, R_NONE },
    { "Pacific/Tongatapu", "+13   Tonga", 780, R_NONE },
    { "Pacific/Kiritimati", "+14   Kiritimati", 840, R_NONE },
};
const int nt_zone_count = (int)(sizeof nt_zones / sizeof nt_zones[0]);

int nt_zone_find(const char *name)
{
    for (int i = 0; i < nt_zone_count; i++) if (!strcmp(nt_zones[i].name, name)) return i;
    return -1;
}

/* Days since 1970 of a date (month 1-12). */
static int64_t days_of(int y, int m, int d)
{
    if (m <= 2) { y--; m += 12; }
    return 365 * (int64_t)y + y / 4 - y / 100 + y / 400 + (153 * (m - 3) + 2) / 5 + d - 1 - 719468;
}
static int year_of(int64_t day)
{
    int y = (int)(1970 + day / 366);
    while (days_of(y + 1, 1, 1) <= day) y++;
    return y;
}
/* The first Sunday from a day on (1970-01-01 was a Thursday). */
static int64_t sunday(int64_t day) { return day + (7 - (day + 4) % 7) % 7; }

int nt_offset(int zone, int summer, uint64_t utc)
{
    if (zone < 0 || zone >= nt_zone_count) zone = 0;
    const nt_zone *const z = &nt_zones[zone];
    const int64_t t = (int64_t)utc, own = z->minutes * 60;
    if (summer == NT_SUMMER_ON) return z->minutes + 60;
    if (summer == NT_SUMMER_OFF || z->rule == R_NONE) return z->minutes;
    const int y = year_of((t + own) / 86400);       /* the year there */
    int64_t from, to;                               /* summer time in this year, UTC; from > to in the south */
    switch (z->rule) {
    case R_EU:                                      /* last Sundays of March and October, 01:00 UTC */
        from = sunday(days_of(y, 3, 25)) * 86400 + 3600;
        to = sunday(days_of(y, 10, 25)) * 86400 + 3600;
        break;
    case R_US:                                      /* second Sunday of March, first of November, 02:00 there */
        from = sunday(days_of(y, 3, 8)) * 86400 + 7200 - own;
        to = sunday(days_of(y, 11, 1)) * 86400 + 3600 - own;
        break;
    case R_AU:                                      /* first Sundays of October and April, 02:00 standard time */
        from = sunday(days_of(y, 10, 1)) * 86400 + 7200 - own;
        to = sunday(days_of(y, 4, 1)) * 86400 + 7200 - own;
        break;
    case R_NZ:                                      /* last Sunday of September, first of April */
        from = sunday(days_of(y, 9, 24)) * 86400 + 7200 - own;
        to = sunday(days_of(y, 4, 1)) * 86400 + 7200 - own;
        break;
    default:                                        /* Chile: first Sundays from the 2nd of September and April */
        from = sunday(days_of(y, 9, 2)) * 86400 + 4 * 3600;
        to = sunday(days_of(y, 4, 2)) * 86400 + 3 * 3600;
        break;
    }
    const bool on = from < to ? t >= from && t < to : t >= from || t < to;
    return z->minutes + (on ? 60 : 0);
}

/* ---- the client ---- */
#define NT_1970 2208988800u                         /* 1900 to 1970 in seconds */
enum { ANSWER_MS = 2500, TRIES = 3, OPEN_MS = 25000, AGAIN_MS = 3600 * 1000, RETRY_MS = 60 * 1000 };
static nt_net nn;
static nt_status st;
static bool on, busy, have, soon;
static char host[64];
static uint64_t next, t_open, t_sent, base_utc, base_ms;
static unsigned tries, fails;
static uint8_t cookie[8];

void nt_start(const nt_net *n) { nn = *n; }
static void drop(void) { if (busy) nn.close(nn.handle); busy = false; }
void nt_config(bool v, const char *server)
{
    if (v == on && !strcmp(host, server)) return;
    drop();
    on = v;
    strncpy(host, server, sizeof host - 1);
    if (!on) { have = false; memset(&st, 0, sizeof st); }
    else { soon = true; fails = 0; if (!have) st.state = NT_WAIT; }
}
void nt_ask(void) { if (on && !busy) soon = true; }
const nt_status *nt_info(void) { return &st; }
bool nt_utc(uint64_t ms, uint64_t *utc) { if (have) *utc = base_utc + (ms - base_ms); return have; }

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
/* An NTP time in ms since 1970. The 32 bits of seconds start again in 2036. */
static uint64_t ntp_ms(const uint8_t *p)
{
    const uint32_t s = be32(p);
    const uint64_t secs = (s < 0x80000000u ? (1ull << 32) + s : s) - NT_1970;
    return secs * 1000 + (((uint64_t)be32(p + 4) * 1000) >> 32);
}
const char *nt_parse(const uint8_t *b, unsigned n, const uint8_t sent8[8], uint64_t *received, uint64_t *sent)
{
    if (n < 48 || (b[0] & 7) != 4) return "no NTP answer";
    if (memcmp(b + 24, sent8, 8)) return "answer to something else";
    if (!b[1]) return "server refused";             /* "kiss of death" */
    if (b[1] > 15 || (b[0] >> 6) == 3) return "server has no time";
    if (!be32(b + 32) || !be32(b + 40)) return "server has no time";
    *received = ntp_ms(b + 32); *sent = ntp_ms(b + 40);
    if (*sent < 1700000000000ull || *sent < *received) return "wrong time";
    return NULL;
}

static bool failed(uint64_t ms, const char *why)
{
    drop();
    st.why = why;
    if (!have) st.state = NT_FAILED;
    /* 1, 2, 4 ... 60 minutes */
    const uint64_t w = (uint64_t)RETRY_MS << (fails > 5 ? 6 : fails);
    next = ms + (w > AGAIN_MS ? AGAIN_MS : w);
    fails++;
    return false;
}
static bool request(uint64_t ms)
{
    uint8_t b[48] = { 0x23 };                       /* version 4, client; nothing about us */
    /* The transmit time comes back in the answer: any number will do, and it
       does not tell our clock. */
    static uint64_t mix;
    mix = (mix ^ ms ^ (uint64_t)(uintptr_t)b << 20) * 6364136223846793005ull + 1442695040888963407ull;
    for (int i = 0; i < 8; i++) cookie[i] = (uint8_t)(mix >> (56 - 8 * i));
    memcpy(b + 40, cookie, 8);
    tries++; t_sent = ms;
    return nn.send(nn.handle, b, sizeof b) == (int)sizeof b;
}

bool nt_step(uint64_t ms, bool net_up)
{
    if (!on || !nn.open) return false;
    if (!net_up) { drop(); if (!have) st.state = NT_WAIT; soon = true; return false; }
    if (!busy) {
        if (!soon && ms < next) return false;
        soon = false; busy = true; tries = 0; t_open = ms;
        if (!have) st.state = NT_ASKING;
        st.asked++;
        nn.open(nn.handle, false, host, 123);
        return false;
    }
    const int s = nn.state(nn.handle);
    if (s < 0) return failed(ms, "server not found");
    if (!s) return ms - t_open > OPEN_MS ? failed(ms, "server not found") : false;
    if (!tries) return request(ms) ? false : failed(ms, "could not send");
    uint8_t b[256];
    const int n = nn.recv(nn.handle, b, sizeof b);
    if (n > 0) {
        uint64_t rx, tx;
        const char *const why = nt_parse(b, (unsigned)n, cookie, &rx, &tx);
        if (!why) {
            const uint64_t there = tx - rx, all = ms - t_sent, way = all > there ? all - there : 0;
            base_utc = tx + way / 2; base_ms = ms; have = true;
            st.state = NT_SET; st.why = NULL; st.answered++; st.delay_ms = (uint32_t)way;
            fails = 0; next = ms + AGAIN_MS;
            drop();
            return true;
        }
        if (strcmp(why, "answer to something else")) return failed(ms, why);
    }
    if (n < 0) return failed(ms, "server does not answer");
    if (ms - t_sent < ANSWER_MS) return false;
    if (tries >= TRIES) return failed(ms, "server does not answer");
    return request(ms) ? false : failed(ms, "could not send");
}
