/* SPDX-License-Identifier: GPL-2.0-or-later
 * PC test for websearch.c: known answers in pieces of every size, the server
 * file, and damaged input (build with -fsanitize=address,undefined). */
#include "../websearch.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int bad;
#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); bad++; } } while (0)
static int run(const char *a, unsigned n, unsigned piece, unsigned max, char *body, char *err)
{
    uint8_t *b = malloc(max ? max : 1); static ws_http h; int r = 0;
    ws_http_start(&h, b, max);
    for (unsigned i = 0; i < n && !r; i += piece) {
        const unsigned k = n - i < piece ? n - i : piece;
        uint8_t *x = malloc(k); memcpy(x, a + i, k); r = ws_http_feed(&h, x, k); free(x);
    }
    if (!r) r = ws_http_closed(&h);
    if (r == 1) { if (ws_http_body(&h, err, 160)) { memcpy(body, h.buf, h.len); body[h.len] = 0; } else r = -10; }
    free(b);
    return r;
}
static unsigned rs = 1; static unsigned rnd(unsigned n) { rs = rs * 1103515245u + 12345u; return (rs >> 8) % n; }
static void walk(ws_js v, int d)
{
    char t[20]; ws_text(v, t, sizeof t); ws_int(v, 0);
    ws_js it = { 0, 0 }; if (d < 20) while (ws_next(v, &it)) walk(it, d + 1);
    ws_js g = ws_get(v, "name"); if (g.p && d < 20) walk(g, d + 1);
    g = ws_get(v, "assembly64"); if (g.p && d < 20) walk(g, d + 1);
}
int main(int argc, char **argv)
{
    static char body[4096], err[200];
    static const char *const ok[] = {
        "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello",
        "HTTP/1.0 200 OK\r\n\r\nhello",
        "HTTP/1.1 200 OK\r\ntransfer-encoding: Chunked\r\n\r\n2\r\nhe\r\n3;x=1\r\nllo\r\n0\r\n\r\n",
        "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello",
        "HTTP/1.0 200 OK\r\nContent-Type: multipart/mixed; boundary=ABC\r\n\r\n--ABC\r\nContent-Type: a\r\n\r\nhello\r\n--ABC--\r\n",
        "HTTP/1.0 200 OK\r\nContent-Type: multipart/mixed; boundary=\"ABC\"\r\n\r\nx\r\n--ABC\r\nA: b\r\n\r\nhello\r\n--ABC--\r\n",
    };
    for (unsigned i = 0; i < sizeof ok / sizeof ok[0]; i++) for (unsigned p = 1; p < 200; p++) {
        body[0] = 0; CHECK(run(ok[i], (unsigned)strlen(ok[i]), p, 200, body, err) == 1); CHECK(!strcmp(body, "hello"));
    }
    CHECK(run(ok[0], strlen(ok[0]) - 1, 7, 200, body, err) == -1);
    CHECK(run(ok[2], strlen(ok[2]) - 9, 7, 200, body, err) == -1);
    CHECK(run(ok[0], strlen(ok[0]), 7, 4, body, err) == -2);
    CHECK(run(ok[2], strlen(ok[2]), 7, 4, body, err) == -2);
    const char *e = "HTTP/1.1 464 \r\nContent-Length: 17\r\n\r\n{\"errorCode\":464}"; CHECK(run(e, strlen(e), 9, 200, body, err) == -10 && strstr(err, "client ID"));
    e = "HTTP/1.1 404 x\r\n\r\n{\"error\": \"No Access\"}"; CHECK(run(e, strlen(e), 9, 200, body, err) == -10 && !strcmp(err, "The server says: No Access (404)"));

    const char *j = " [ {\"a\\\"b\":1,\"name\" : \"J\\u00fcrgen \xc3\xa9 \\\"q\\\" \xe2\x80\x93\", \"id\":\"12\",\"y\":1987, \"n\":null}, {}, [ ] ] ";
    ws_js r = ws_json(j, strlen(j)), it = { 0, 0 }; char t[64];
    CHECK(ws_next(r, &it)); ws_text(ws_get(it, "name"), t, sizeof t); CHECK(!strcmp(t, "Jurgen e \"q\" -"));
    CHECK(ws_int(ws_get(it, "y"), 0) == 1987); CHECK(ws_int(ws_get(it, "id"), 0) == 12); ws_text(ws_get(it, "n"), t, sizeof t); CHECK(!t[0]);
    CHECK(ws_next(r, &it) && ws_next(r, &it) && !ws_next(r, &it));
    CHECK(!ws_json("[1,2", 4).p); CHECK(!ws_json("[1] x", 5).p); CHECK(!ws_json("", 0).p);

    static ws_server s[WS_SERVERS], s2[WS_SERVERS]; int all; static char f[9000], f2[9000];
    j = "{\"assembly64\":[{\"name\":\"Home \\\"1\\\"\",\"host\":\"10.0.0.2\",\"port\":8000},{\"port\":5},{\"host\":\"x\",\"client-id\":\"me\",\"url-search\":\"/s?q=\"}]}";
    CHECK(ws_servers_read(j, strlen(j), s, WS_SERVERS, &all) == 2 && all == 3);
    CHECK(s[0].port == 8000 && !strcmp(s[0].presets, "/leet/search/aql/presets") && s[1].port == 80 && !strcmp(s[1].name, "x") && !strcmp(s[1].search, "/s?q="));
    unsigned n = ws_servers_write(s, 2, f, sizeof f); CHECK(n);
    CHECK(ws_servers_read(f, n, s2, WS_SERVERS, &all) == 2 && !memcmp(s, s2, 2 * sizeof s[0]));
    CHECK(!ws_servers_write(s, 2, f2, 300)); CHECK(ws_servers_read("{}", 2, s, 4, &all) == -1);
    char q[200] = "/x?q="; CHECK(ws_encode(q, sizeof q, "(name:\"a b\") & \x01")); CHECK(!strcmp(q, "/x?q=%28name%3A%22a%20b%22%29%20%26%20%01"));
    CHECK(ws_request(f2, sizeof f2, &s2[1], q)); CHECK(strstr(f2, "\r\nClient-Id: me\r\n"));
    strcpy(s2[1].host, "a\r\nX: y"); CHECK(!ws_request(f2, sizeof f2, &s2[1], q)); CHECK(!ws_request(f2, sizeof f2, &s2[0], "/a b"));

    const unsigned rounds = argc > 1 ? (unsigned)atoi(argv[1]) : 20000;
    for (unsigned i = 0; i < rounds; i++) {
        const char *src = i & 1 ? ok[rnd(6)] : i & 2 ? f : j; unsigned l = (unsigned)strlen(src);
        char *x = malloc(l); memcpy(x, src, l);
        for (unsigned k = rnd(6); k--; ) x[rnd(l)] = "\"\\{}[],:\r\n0a\xc3 u-"[rnd(17)];
        l -= rnd(3) ? 0 : rnd(l);
        x = realloc(x, l ? l : 1);
        if (i & 1) run(x, l, 1 + rnd(60), rnd(80), body, err); else { walk(ws_json(x, l), 0); ws_servers_read(x, l, s2, 3, &all); }
        free(x);
    }
    printf(bad ? "%d failed\n" : "all passed, %d damaged inputs\n", bad ? bad : (int)rounds);
    return bad != 0;
}
