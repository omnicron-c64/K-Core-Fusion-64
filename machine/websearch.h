/* SPDX-License-Identifier: GPL-2.0-or-later
 * Online search: the parts that need neither a screen nor a network.
 *
 * Servers with the interface that Assembly64 made (its public API
 * description) and that others offer too, for example home servers. They
 * are listed in a JSON file, laid out as the Ultimate Community Edition's:
 *   { "assembly64": [ { "name": "Home", "host": "myserver", "port": 8000,
 *     "client-id": "", "url-search": "/leet/search/aql/0/100?query=",
 *     "url-patterns": "/leet/search/aql/presets",
 *     "url-entries": "/leet/search/entries",
 *     "url-download": "/leet/search/bin" } ] }
 * All but the host may be left out. Everything that comes from a server is
 * untrusted: lengths and depths are limited here. */
#ifndef RK_WEBSEARCH_H
#define RK_WEBSEARCH_H
#include <stdint.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { WS_SERVERS = 16 };
typedef struct {
    char name[32], host[64], client[40];
    int port;
    char search[96], presets[96], entries[96], download[96];
} ws_server;
/* Every field but the name and host as usual. */
void ws_server_default(ws_server *s);
/* How many were read, or -1: not such a file. *all: how many it has. */
int ws_servers_read(const char *text, unsigned len, ws_server *s, int max, int *all);
/* The length, or 0: does not fit. */
unsigned ws_servers_write(const ws_server *s, int n, char *out, unsigned max);

/* ---- JSON ---- */
typedef struct { const char *p, *e; } ws_js;                 /* one value; p = NULL: none */
ws_js ws_json(const char *text, unsigned len);                /* the whole text, checked; none if broken */
ws_js ws_get(ws_js object, const char *key);
/* Elements of an array: start with it = {NULL, NULL}. */
bool ws_next(ws_js array, ws_js *it);
bool ws_is(ws_js v, char kind);                               /* '{' '[' '"' or '0' for a number */
/* A string or number as plain ASCII; "" for anything else. */
void ws_text(ws_js v, char *out, unsigned max);
int ws_int(ws_js v, int otherwise);

/* ---- one HTTP exchange ---- */
/* The request, or 0: does not fit or has characters it must not have. */
unsigned ws_request(char *out, unsigned max, const ws_server *s, const char *path);
/* Append text to a path, encoded. false: does not fit. */
bool ws_encode(char *out, unsigned max, const char *text);
typedef struct {
    uint8_t *buf; unsigned max, len;      /* the body */
    int state, status;
    bool chunked, has_length; unsigned length, left;
    char head[4096]; unsigned head_len;
    char line[24]; unsigned line_len;
    char boundary[80];
} ws_http;
void ws_http_start(ws_http *h, uint8_t *buf, unsigned max);
int ws_http_feed(ws_http *h, const uint8_t *d, unsigned n);   /* 1 complete, 0 more, -1 broken, -2 too large */
int ws_http_closed(ws_http *h);                               /* the server hung up: 1 complete, -1 cut off */
/* Complete: takes a multipart wrapper off. false, and why: an error answer. */
bool ws_http_body(ws_http *h, char *err, unsigned n);

#ifdef __cplusplus
}
#endif
#endif
