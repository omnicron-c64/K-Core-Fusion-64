/* SPDX-License-Identifier: GPL-2.0-or-later
 * The modem's commands against a pretended network. gcc -I.. modem_test.c ../modem.c */
#include "../modem.h"
#include <stdio.h>
#include <string.h>
static uint32_t now = 1000; static int state, open_n, close_n, bad; static char host[256]; static unsigned port;
static uint8_t rq[9000], sq[9000]; static unsigned rqn, sqn; static bool gone;
static uint32_t ms(void) { return now; }
static void op(unsigned h, bool t, const char *n, uint16_t p) { (void)h; (void)t; strcpy(host, n); port = p; open_n++; sqn = rqn = 0; gone = false; }
static int sta(unsigned h) { (void)h; return state; }
static int rc(unsigned h, uint8_t *b, unsigned n) { (void)h; unsigned k = rqn < n ? rqn : n; if (!k) return gone ? -1000 : 0; memcpy(b, rq, k); memmove(rq, rq + k, rqn -= k); return (int)k; }
static int sn(unsigned h, const uint8_t *b, unsigned n) { (void)h; memcpy(sq + sqn, b, n); sqn += n; return (int)n; }
static void cl(unsigned h) { (void)h; close_n++; }
static bool inf(uint8_t *m, uint8_t *ip) { (void)m; memcpy(ip, "\x0a\x01\x02\x03", 4); return true; }
static void run(unsigned t) { while (t--) { now++; modem_step(); } }
static void type(const char *s) { while (*s) ring_put(&modem_sh.to_net, (uint8_t)*s++); run(5); }
static unsigned got(uint8_t *b) { unsigned n = 0; while (ring_used(&modem_sh.to_c64)) b[n++] = ring_get(&modem_sh.to_c64); b[n] = 0; return n; }
static void want_n(const char *what, const char *w, unsigned wn)
{
    uint8_t b[5000]; const unsigned n = got(b); const bool ok = n == wn && !memcmp(b, w, n);
    if (!ok) { bad++; printf("WRONG %s: ", what); for (unsigned i = 0; i < n; i++) printf(b[i] >= 32 && b[i] < 127 ? "%c" : "<%02x>", b[i]); puts(""); } else printf("ok    %s\n", what);
}
#define want(what, w) want_n(what, w, (unsigned)strlen(w))
static void check(const char *what, bool ok) { if (!ok) bad++; printf("%s %s\n", ok ? "ok   " : "WRONG", what); }
int main(void)
{
    static const modem_net net = { ms, op, sta, rc, sn, cl, inf, 17 };
    modem_init(&net); modem_enable(true); modem_sh.bps = 38400; modem_sh.dtr = 1; run(3);
    type("at\r"); want("echo and OK", "at\r\r\nOK\r\n");
    type("\xc1\xd4\xc5\x30\r"); want("PETSCII capitals", "\xc1\xd4\xc5\x30\r\r\nOK\r\n");
    type("AT\r"); want("no echo", "\r\nOK\r\n");
    type("ATI\r"); want("ATI", "\r\nK-CORE FUSION 64 MODEM\r\nIP 10.1.2.3\r\n\r\nOK\r\n");
    type("ATS0?S12?\r"); want("S registers", "\r\n000\r\n\r\n050\r\n\r\nOK\r\n");
    type("ATS7=400\r"); want("S too large", "\r\nERROR\r\n");
    type("ATJ\r"); want("unknown", "\r\nERROR\r\n");
    type("ATV0\r"); want("numbers", "0\r"); type("ATV1\r"); want("words", "\r\nOK\r\n");
    type("ATXQ\r"); want("X0 Q0", "\r\nOK\r\n"); type("ATX4\r"); got((uint8_t[5000]){0});
    type("AX\x08T&K3M0L1\r"); want("delete key", "\r\nOK\r\n");
    type("ATDT\r"); want("no host", "\r\nERROR\r\n");
    type("ATDT a.b:99999\r"); want("bad port", "\r\nERROR\r\n");
    type("hello there\r"); want("not a command", "");
    state = 0; type("ATDTBBS.Example.com:6400\r\n"); check("host and port", !strcmp(host, "bbs.example.com") && port == 6400);
    want("line feed does not stop the call", ""); check("no carrier yet", !modem_sh.dcd);
    state = 1; run(3); want("connect", "\r\nCONNECT 38400\r\n"); check("carrier", modem_sh.dcd);
    memcpy(rq, "a\xff\x62\xff\xff", 5); rqn = 5; run(3); want_n("plain board, byte 255", "a\xff\x62\xff", 4); run(150); want_n("last 255", "\xff", 1);
    type("x\xffy"); check("plain board gets 255 once", sqn == 3 && !memcmp(sq, "x\xffy", 3)); sqn = 0;
    memcpy(rq, "\xff\xfb\x01\xff\xfd\x18\xff\xfb\x00\xff\xfd\x00\xff\xfb\x01hi\xff\xff\xff\xfa\x18\x01\xff\xf0!", 26); rqn = 26; run(3);
    want_n("telnet data", "hi\xff!", 4);
    check("telnet answers", sqn == 12 && !memcmp(sq, "\xff\xfd\x01\xff\xfc\x18\xff\xfd\x00\xff\xfb\x00", 12)); sqn = 0;
    type("\xff"); check("telnet gets 255 twice", sqn == 2);
    run(1100); type("+++"); want("too early", ""); run(1100); want("escape", "\r\nOK\r\n"); check("carrier stays", modem_sh.dcd);
    type("ATO\r"); want("back online", "\r\nCONNECT 38400\r\n");
    type("a+++"); run(1100); want("no escape inside text", "");
    memcpy(rq, "bye", 3); rqn = 3; gone = true; run(5); check("carrier until all is read", modem_sh.dcd); want("rest", "bye"); run(3);
    want("the other side hangs up", "\r\nNO CARRIER\r\n"); check("carrier gone", !modem_sh.dcd);
    state = -104; type("A/"); got((uint8_t[5000]){0});
    type("ATDT x.y\r"); want("refused", "\r\nBUSY\r\n"); check("port 23", port == 23);
    state = -113; type("A/"); want("A/ and timeout", "\r\nNO ANSWER\r\n");
    state = -1001; type("A/"); want("no such host", "\r\nNO CARRIER\r\n");
    state = 0; type("ATDT raw:x.y 80\r"); type("q"); want("key stops the call", "\r\nNO CARRIER\r\n");
    state = 1; type("ATDTraw:x.y 80\r"); run(3); got((uint8_t[5000]){0}); memcpy(rq, "\xff\xfb\x01", 3); rqn = 3; run(3); want_n("raw", "\xff\xfb\x01", 3);
    modem_sh.dtr = 0; run(40); check("short DTR pulse keeps the call", modem_sh.dcd); modem_sh.dtr = 1; run(200); modem_sh.dtr = 0; run(120); check("DTR hangs up", !modem_sh.dcd && close_n == open_n);
    modem_sh.dtr = 1; run(2); type("ATDT x.y\r"); run(3); got((uint8_t[5000]){0});
    for (unsigned i = 0; i < 9000; i++) rq[i] = (uint8_t)(i % 251);
    rqn = 9000; { unsigned n = 0, e = 0; for (int i = 0; i < 40000 && n < 9000; i++) { run(1); for (int k = 0; k < 3 && ring_used(&modem_sh.to_c64); k++) e += ring_get(&modem_sh.to_c64) != n++ % 251; } check("9000 bytes to a slow reader", n == 9000 && !e); }
    modem_enable(false); check("off closes", close_n == open_n && !modem_sh.dcd);
    printf("%d wrong\n", bad); return bad != 0;
}
