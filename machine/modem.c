/* SPDX-License-Identifier: GPL-2.0-or-later
 * Hayes modem on the network (see modem.h).
 *
 *   ATDT host[:port]       telnet port 23 unless another is given
 *   ATDT raw:host:port     every byte unchanged
 *   A/ (repeat), +++ (command mode), ATO, ATH, ATI, ATZ, AT&F
 *   E0/1 Q0/1 V0/1 X0-4 &C0/1 &D0-3 Sn=v Sn?   others are accepted
 *
 * Telnet is recognised by a command among the first bytes of a call; later
 * ones would be found in any file. Without it every byte stays unchanged. Programs may type in ASCII or
 * PETSCII, in upper or lower case. */
#include "modem.h"
#include "uci.h"
#include <string.h>

modem_shared modem_sh;
modem_info modem_stat;

enum { COMMAND, DIALLING, ONLINE, HELD };
enum { R_OK_, R_CONNECT, R_NO_CARRIER, R_ERROR, R_NO_DIALTONE, R_BUSY, R_NO_ANSWER };
enum { IAC = 255, DONT = 254, DO = 253, WONT = 252, WILL = 251, SB = 250, SE = 240, OPT_BINARY = 0, OPT_ECHO = 1, OPT_SGA = 3 };
#define st modem_stat.state

static const modem_net *N;
static bool on;
static char line[128], last[128];
static unsigned line_n;
static bool echo, quiet, words, dcd_follows, raw;
static uint8_t ext, dtr_mode, sreg[40];
static uint32_t dtr_low_at, dtr_was, last_tx, last_rx, ended_at;
static unsigned plus;
static bool ended;                                    /* the other side hung up; unread bytes are left */
static uint8_t in[MODEM_FRAME], out[1024];
static unsigned in_n, in_p, out_n;
static uint8_t tn_state, tn_verb;
static unsigned tn_left;                              /* bytes in which telnet may still show itself */
enum { TELNET_WITHIN = 512 };
static uint32_t replied[4][8];                        /* each option is answered once */

static void put(uint8_t v) { if (ring_free(&modem_sh.to_c64)) ring_put(&modem_sh.to_c64, v); }
static void puts_(const char *s) { while (*s) put((uint8_t)*s++); }
static void crlf(void) { put(sreg[3]); put(sreg[4]); }
static void put_num(uint32_t v)
{
    char b[12]; unsigned n = 0;
    do b[n++] = (char)('0' + v % 10); while (v /= 10);
    while (n) put((uint8_t)b[--n]);
}
static void text(const char *s) { crlf(); puts_(s); crlf(); }

static void result(int r)
{
    static const char *const names[] = { "OK", "CONNECT", "NO CARRIER", "ERROR", "NO DIALTONE", "BUSY", "NO ANSWER" };
    static const uint8_t codes[] = { 0, 1, 3, 4, 6, 7, 8 };
    if (quiet) return;
    if (ext < 2 && r == R_NO_DIALTONE) r = R_NO_CARRIER;
    if (ext < 3 && (r == R_BUSY || r == R_NO_ANSWER)) r = R_NO_CARRIER;
    if (!words) { put_num(codes[r]); put(sreg[3]); return; }
    crlf(); puts_(names[r]);
    if (r == R_CONNECT && ext) { put(' '); put_num(__atomic_load_n(&modem_sh.bps, __ATOMIC_RELAXED)); }
    crlf();
}
static void set_dcd(bool carrier) { __atomic_store_n(&modem_sh.dcd, carrier || !dcd_follows, __ATOMIC_RELEASE); }

static void factory(void)
{
    echo = words = dcd_follows = true; quiet = false; ext = 4; dtr_mode = 2;
    memset(sreg, 0, sizeof sreg);
    sreg[2] = '+'; sreg[3] = 13; sreg[4] = 10; sreg[5] = 8; sreg[7] = 50; sreg[12] = 50; sreg[25] = 5;
}
static void hang_up(void)
{
    if (st != COMMAND) N->close(N->socket);
    st = COMMAND; in_n = in_p = out_n = 0; ended = false; plus = 0; line_n = 0;
    set_dcd(false);
}

/* What was typed: PETSCII capitals ($C1-$DA) and ASCII small letters too. */
static char fold(uint8_t c)
{
    c &= 0x7f;
    return (char)(c >= 'a' && c <= 'z' ? c - 32 : c);
}

static bool dial(const char *p)
{
    char *h = modem_stat.host;
    unsigned n = 0, port = 0;
    if (*p == 'T' || *p == 'P') p++;
    while (*p == ' ' || *p == '"') p++;
    raw = !strncmp(p, "RAW:", 4);
    if (raw) p += 4;
    while (*p == ' ') p++;
    for (; *p && *p != ':' && *p != ' ' && *p != ',' && *p != '"'; p++) {
        if (n + 1 >= sizeof modem_stat.host) return false;
        h[n++] = (char)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p);
    }
    h[n] = 0;
    if (!n) return false;
    while (*p == ':' || *p == ' ' || *p == ',' || *p == '"') p++;
    if (*p) {
        for (; *p >= '0' && *p <= '9'; p++) if ((port = port * 10 + (unsigned)(*p - '0')) > 65535) return false;
        while (*p == ' ' || *p == '"') p++;
        if (*p || !port) return false;
    } else port = 23;
    modem_stat.port = (uint16_t)port;
    modem_stat.telnet = false; tn_state = 0; tn_left = raw ? 0 : TELNET_WITHIN; memset(replied, 0, sizeof replied);
    in_n = in_p = out_n = 0; ended = false; plus = 0;
    st = DIALLING;
    N->open(N->socket, true, h, (uint16_t)port);
    return true;
}
static void go_online(void) { st = ONLINE; plus = 0; last_tx = N->millis(); }

static void info(void)
{
    uint8_t mac[6], ip[12];
    text("K-CORE FUSION 64 MODEM");
    puts_("IP ");
    if (N->info(mac, ip)) for (int i = 0; i < 4; i++) { if (i) put('.'); put_num(ip[i]); }
    else puts_("NONE");
    crlf();
}

static unsigned number(const char **p, unsigned otherwise)
{
    unsigned v = 0;
    if (**p < '0' || **p > '9') return otherwise;
    while (**p >= '0' && **p <= '9') { if (v < 1000) v = v * 10 + (unsigned)(**p - '0'); (*p)++; }
    return v;
}

static void command(const char *p)
{
    while (*p) {
        const char c = *p++;
        unsigned v;
        switch (c) {
        case ' ': break;
        case 'D':
            if (st != COMMAND || !dial(p)) result(R_ERROR);
            return;                                   /* the result comes later */
        case 'O':
            if (st != HELD) { result(R_NO_CARRIER); return; }
            go_online(); result(R_CONNECT); return;
        case 'A': result(R_NO_CARRIER); return;       /* nobody can call yet */
        case 'H': number(&p, 0); hang_up(); break;
        case 'Z': number(&p, 0); hang_up(); factory(); set_dcd(false); break;
        case 'I': number(&p, 0); info(); break;
        case 'E': echo = number(&p, 0) != 0; break;
        case 'Q': quiet = number(&p, 0) != 0; break;
        case 'V': words = number(&p, 0) != 0; break;
        case 'X': v = number(&p, 0); if (v > 4) { result(R_ERROR); return; } ext = (uint8_t)v; break;
        case 'S': {
            const unsigned r = number(&p, 0);
            if (r >= sizeof sreg) { result(R_ERROR); return; }
            if (*p == '?') { p++; crlf(); put((uint8_t)('0' + sreg[r] / 100)); put((uint8_t)('0' + sreg[r] / 10 % 10)); put((uint8_t)('0' + sreg[r] % 10)); crlf(); }
            else if (*p == '=') {
                p++; v = number(&p, 0);
                if (v > 255) { result(R_ERROR); return; }
                sreg[r] = (uint8_t)v;
            } else { result(R_ERROR); return; }
            break;
        }
        case '&': case '\\': case '%': case '*': {
            const char d = *p;
            if (!d) { result(R_ERROR); return; }
            p++; v = number(&p, 0);
            if (c != '&') break;
            if (d == 'F') factory();
            else if (d == 'C') dcd_follows = v != 0;
            else if (d == 'D') dtr_mode = (uint8_t)(v & 3);
            set_dcd(st == HELD);
            break;
        }
        case 'B': case 'L': case 'M': case 'N': case 'W': case 'Y': case 'T': case 'P': number(&p, 0); break;
        default: result(R_ERROR); return;
        }
    }
    result(R_OK_);
}

/* One byte typed in command mode. */
static void typed(uint8_t raw_c)
{
    const char c = fold(raw_c);
    if (echo) put(raw_c);
    if (c == '/' && line_n == 1 && line[0] == 'A') {
        strcpy(line, last); line_n = 0;
        if (last[0]) command(last); else result(R_ERROR);
        return;
    }
    if (c == (char)sreg[3]) {
        const char *p = line;
        line[line_n] = 0; line_n = 0;
        while (*p && strncmp(p, "AT", 2)) p++;
        if (!*p) return;                              /* not for us */
        strcpy(last, p + 2);
        command(last);
        return;
    }
    if (c == 8 || c == 20 || c == 127 || c == (char)sreg[5]) { if (line_n) line_n--; return; }
    if (c < ' ') return;
    if (line_n + 1 < sizeof line) line[line_n++] = c;
}

/* ---- the connection ---- */
static void tn_answer(uint8_t verb, uint8_t opt)
{
    const bool will = verb == WILL || verb == WONT;
    const bool ok = will ? verb == WILL && (opt == OPT_ECHO || opt == OPT_SGA || opt == OPT_BINARY)
                         : verb == DO && (opt == OPT_SGA || opt == OPT_BINARY);
    const uint8_t a = will ? (ok ? DO : DONT) : ok ? WILL : WONT;
    uint32_t *const w = &replied[a - WILL][opt >> 5];
    if (*w >> (opt & 31) & 1) return;
    *w |= 1u << (opt & 31);
    out[out_n++] = IAC; out[out_n++] = a; out[out_n++] = opt;
}
static void from_net(uint8_t b)
{
    switch (tn_state) {
    case 0:
        if (b == IAC && (modem_stat.telnet || tn_left)) tn_state = 1; else put(b);
        if (tn_left) tn_left--;
        return;
    case 1:
        tn_state = 0;
        if (b >= WILL && b <= DONT) { modem_stat.telnet = true; tn_verb = b; tn_state = 2; }
        else if (b == SB) { modem_stat.telnet = true; tn_state = 3; }
        else if (b == IAC && modem_stat.telnet) put(IAC);
        else if (!modem_stat.telnet) { put(IAC); if (b == IAC) tn_state = 1; else put(b); }     /* only a byte 255 */
        return;
    case 2: tn_answer(tn_verb, b); tn_state = 0; return;
    case 3: if (b == IAC) tn_state = 4; return;
    default: tn_state = b == SE ? 0 : 3; return;
    }
}
static void lost(int r) { hang_up(); result(r); }

static void online(uint32_t now)
{
    /* The C64's bytes. Three "+" between two pauses: back to command mode. */
    const uint32_t guard = sreg[12] * 20u;
    while (out_n + 8 < sizeof out && ring_used(&modem_sh.to_net)) {
        const uint8_t b = ring_get(&modem_sh.to_net);
        if (sreg[2] < 128 && b == sreg[2] && plus < 3 && (plus || now - last_tx >= guard)) plus++; else plus = 0;
        last_tx = now;
        out[out_n++] = b;
        if (b == IAC && modem_stat.telnet) out[out_n++] = IAC;
        modem_stat.tx++;
    }
    if (out_n) {
        const int r = N->send(N->socket, out, out_n);
        if (r < 0) ended = true;
        else { memmove(out, out + r, out_n - (unsigned)r); out_n -= (unsigned)r; }
    }
    if (plus == 3 && now - last_tx >= guard) { st = HELD; plus = 0; line_n = 0; result(R_OK_); return; }

    if (in_p == in_n && !ended) {
        const int r = N->recv(N->socket, in, sizeof in);
        in_p = in_n = 0;
        if (r > 0) { in_n = (unsigned)r; modem_stat.rx += (uint32_t)r; last_rx = now; }
        else if (tn_state == 1 && !modem_stat.telnet && now - last_rx > 100) { tn_state = 0; put(IAC); }   /* no telnet: only a byte 255 */
        else if (r < 0) { ended = true; ended_at = now; }
    }
    while (in_p < in_n && ring_free(&modem_sh.to_c64) > 32 && out_n + 8 < sizeof out) from_net(in[in_p++]);
    /* The carrier stays until the program has read everything. */
    if (ended && in_p == in_n && (!ring_used(&modem_sh.to_c64) || now - ended_at > 10000)) lost(R_NO_CARRIER);
}

void modem_step(void)
{
    if (!on || !N) return;
    const uint32_t now = N->millis(), dtr = __atomic_load_n(&modem_sh.dtr, __ATOMIC_ACQUIRE);
    if (dtr != dtr_was) { dtr_was = dtr; dtr_low_at = now; }
    if (!dtr && dtr_mode && st != COMMAND && now - dtr_low_at >= sreg[25] * 10u + 20) {
        if (dtr_mode == 1 && st != DIALLING) st = HELD;
        else hang_up();
    }
    switch (st) {
    case DIALLING: {
        const int r = N->state(N->socket);
        bool key = false;                             /* any key stops the call (not the line end's LF) */
        while (ring_used(&modem_sh.to_net)) if ((ring_get(&modem_sh.to_net) & 0x7f) != 10) key = true;
        if (key) lost(R_NO_CARRIER);
        else if (r == 1) { modem_stat.calls++; set_dcd(true); go_online(); result(R_CONNECT); }
        else if (r < 0) {
            uint8_t mac[6], ip[12];
            const bool net = N->info(mac, ip) && (ip[0] | ip[1] | ip[2] | ip[3]);
            modem_stat.failed++;
            lost(!net ? R_NO_DIALTONE : r == -104 ? R_BUSY : r == -113 ? R_NO_ANSWER : R_NO_CARRIER);
        }
        break;
    }
    case ONLINE: online(now); break;
    default:
        for (int i = 0; i < 256 && st != DIALLING && st != ONLINE && ring_free(&modem_sh.to_c64) > 512 && ring_used(&modem_sh.to_net); i++)
            typed(ring_get(&modem_sh.to_net));
    }
}
void modem_init(const modem_net *net) { N = net; factory(); st = COMMAND; set_dcd(false); }
void modem_enable(bool want)
{
    if (!N || want == on) return;
    if (!want) hang_up();
    else { factory(); line_n = 0; last[0] = 0; dtr_was = 0; set_dcd(false); }
    on = want;
}
