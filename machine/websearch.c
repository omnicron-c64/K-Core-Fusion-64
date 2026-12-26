/* SPDX-License-Identifier: GPL-2.0-or-later
 * Online search, see websearch.h. */
#include "websearch.h"
#include <string.h>

static void cpy(char *d, const char *s, unsigned max) { unsigned i = 0; for (; s[i] && i + 1 < max; i++) d[i] = s[i]; d[i] = 0; }
static bool add(char *d, unsigned max, const char *s)
{
    unsigned l = 0, i = 0;
    while (d[l]) l++;
    for (; s[i]; i++) { if (l + i + 1 >= max) { d[l] = 0; return false; } d[l + i] = s[i]; }
    d[l + i] = 0;
    return true;
}
static bool add_num(char *d, unsigned max, unsigned v)
{
    char t[12]; unsigned n = sizeof t; t[--n] = 0;
    do { t[--n] = (char)('0' + v % 10); v /= 10; } while (v);
    return add(d, max, t + n);
}
static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

/* ---------------- JSON ---------------- */
static const char *space(const char *p, const char *e) { while (p < e && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++; return p; }
/* Past a string that starts at p, or NULL. */
static const char *str_end(const char *p, const char *e)
{
    if (p >= e || *p != '"') return NULL;
    for (p++; p < e; p++) {
        if (*p == '"') return p + 1;
        if (*p == '\\' && ++p >= e) return NULL;
    }
    return NULL;
}
/* Past the value that starts at p, or NULL if it is broken. */
static const char *val_end(const char *p, const char *e, int depth)
{
    if (p >= e) return NULL;
    if (*p == '"') return str_end(p, e);
    if (*p == '{' || *p == '[') {
        const bool obj = *p == '{';
        const char close = obj ? '}' : ']';
        if (depth >= 16) return NULL;
        p = space(p + 1, e);
        if (p < e && *p == close) return p + 1;
        for (;;) {
            if (obj) {
                if (!(p = str_end(p, e))) return NULL;
                p = space(p, e);
                if (p >= e || *p != ':') return NULL;
                p = space(p + 1, e);
            }
            if (!(p = val_end(p, e, depth + 1))) return NULL;
            p = space(p, e);
            if (p >= e) return NULL;
            if (*p == close) return p + 1;
            if (*p != ',') return NULL;
            p = space(p + 1, e);
        }
    }
    const char *q = p;
    while (q < e && ((*q >= '0' && *q <= '9') || (*q >= 'a' && *q <= 'z') || *q == '-' || *q == '+' || *q == '.' || *q == 'E')) q++;
    return q > p ? q : NULL;
}
ws_js ws_json(const char *t, unsigned len)
{
    ws_js v = { NULL, NULL };
    const char *e = t + len;
    if (len >= 3 && !memcmp(t, "\xef\xbb\xbf", 3)) t += 3;
    const char *p = space(t, e), *q = val_end(p, e, 0);
    if (q && space(q, e) == e) { v.p = p; v.e = q; }
    return v;
}
bool ws_is(ws_js v, char kind)
{
    if (!v.p) return false;
    return kind == '0' ? *v.p == '-' || (*v.p >= '0' && *v.p <= '9') : *v.p == kind;
}
/* v was checked by ws_json(), so its parts are whole. */
ws_js ws_get(ws_js o, const char *key)
{
    ws_js v = { NULL, NULL };
    const unsigned kl = (unsigned)strlen(key);
    if (!ws_is(o, '{')) return v;
    const char *p = space(o.p + 1, o.e);
    while (p < o.e && *p == '"') {
        const char *k = p + 1, *ke = str_end(p, o.e);
        if (!ke) break;
        p = space(ke, o.e);
        p = space(p + 1, o.e);
        const char *q = val_end(p, o.e, 0);
        if (!q) break;
        if ((unsigned)(ke - 1 - k) == kl && !memcmp(k, key, kl)) { v.p = p; v.e = q; return v; }
        p = space(q, o.e);
        if (p < o.e && *p == ',') p = space(p + 1, o.e);
    }
    return v;
}
bool ws_next(ws_js a, ws_js *it)
{
    if (!ws_is(a, '[')) return false;
    const char *p = space(it->p ? it->e : a.p + 1, a.e);
    if (it->p && p < a.e && *p == ',') p = space(p + 1, a.e);
    if (p >= a.e || *p == ']') return false;
    const char *q = val_end(p, a.e, 0);
    if (!q) return false;
    it->p = p; it->e = q;
    return true;
}
static int hexv(char c) { c = low(c); return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }
/* Letters with marks lose them; the menu's font has ASCII only. */
static const char *plain(unsigned c)
{
    static const char tab[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
    static char one[2];
    if (c >= 0xc0 && c <= 0xff) { one[0] = tab[c - 0xc0]; return one; }
    if (c == 0x2018 || c == 0x2019) return "'";
    if (c == 0x201c || c == 0x201d) return "\"";
    if (c >= 0x2010 && c <= 0x2015) return "-";
    if (c == 0x2026) return "...";
    if (c == 0xa0) return " ";
    return "?";
}
void ws_text(ws_js v, char *out, unsigned max)
{
    unsigned n = 0;
    if (!max) return;
    out[0] = 0;
    if (ws_is(v, '0')) { for (const char *p = v.p; p < v.e && n + 1 < max; p++) out[n++] = *p; out[n] = 0; return; }
    if (!ws_is(v, '"')) return;
    const char *p = v.p + 1, *e = v.e - 1;
    while (p < e) {
        unsigned c = (uint8_t)*p++;
        if (c == '\\' && p < e) {
            c = (uint8_t)*p++;
            if (c == 'u' && e - p >= 4) {
                int h = 0, bad = 0;
                for (int i = 0; i < 4; i++) { const int d = hexv(p[i]); if (d < 0) bad = 1; else h = h * 16 + d; }
                p += 4;
                if (bad || (h >= 0xdc00 && h <= 0xdfff)) continue;
                c = (unsigned)h;
            } else if (c == 'n' || c == 't' || c == 'r' || c == 'b' || c == 'f') c = ' ';
        } else if (c >= 0xc0) {
            const int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : 1;
            c &= 0x3fu >> more;
            for (int i = 0; i < more && p < e && ((uint8_t)*p & 0xc0) == 0x80; i++) c = c << 6 | ((uint8_t)*p++ & 0x3f);
        }
        char one[2] = { (char)c, 0 };
        const char *s = c < 128 ? one : plain(c);
        if (c < 32 || c == 127) one[0] = ' ';
        for (; *s; s++) if (n + 1 < max) out[n++] = *s;
    }
    out[n] = 0;
}
int ws_int(ws_js v, int otherwise)
{
    char t[12]; ws_text(v, t, sizeof t);
    int n = 0; const char *p = t;
    if (*p < '0' || *p > '9') return otherwise;
    for (; *p >= '0' && *p <= '9'; p++) { if (n > 200000000) return otherwise; n = n * 10 + (*p - '0'); }
    return n;
}

/* ---------------- the server file ---------------- */
void ws_server_default(ws_server *s)
{
    memset(s, 0, sizeof *s);
    s->port = 80;
    cpy(s->search, "/leet/search/aql/0/100?query=", sizeof s->search);
    cpy(s->presets, "/leet/search/aql/presets", sizeof s->presets);
    cpy(s->entries, "/leet/search/entries", sizeof s->entries);
    cpy(s->download, "/leet/search/bin", sizeof s->download);
}
int ws_servers_read(const char *text, unsigned len, ws_server *s, int max, int *all)
{
    const ws_js list = ws_get(ws_json(text, len), "assembly64");
    ws_js it = { NULL, NULL };
    int n = 0;
    *all = 0;
    if (!ws_is(list, '[')) return -1;
    while (ws_next(list, &it)) {
        ++*all;
        if (n >= max || !ws_is(it, '{')) continue;
        ws_server *v = &s[n];
        ws_server_default(v);
        const struct { const char *key; char *to; unsigned size; } f[] = {
            { "name", v->name, sizeof v->name }, { "host", v->host, sizeof v->host }, { "client-id", v->client, sizeof v->client },
            { "url-search", v->search, sizeof v->search }, { "url-patterns", v->presets, sizeof v->presets },
            { "url-entries", v->entries, sizeof v->entries }, { "url-download", v->download, sizeof v->download },
        };
        for (unsigned i = 0; i < sizeof f / sizeof f[0]; i++) { const ws_js x = ws_get(it, f[i].key); if (x.p) ws_text(x, f[i].to, f[i].size); }
        v->port = ws_int(ws_get(it, "port"), 80);
        if (!v->host[0] || v->port < 1 || v->port > 65535) continue;
        if (!v->name[0]) cpy(v->name, v->host, sizeof v->name);
        n++;
    }
    return n;
}
static bool quoted(char *o, unsigned max, const char *key, const char *v, bool last)
{
    char t[4] = "\\x";
    bool ok = add(o, max, "      \"") && add(o, max, key) && add(o, max, "\": \"");
    for (; ok && *v; v++) {
        t[0] = *v; t[1] = 0;
        if (*v == '"' || *v == '\\') { t[0] = '\\'; t[1] = *v; t[2] = 0; }
        ok = add(o, max, t);
    }
    return ok && add(o, max, last ? "\"\n" : "\",\n");
}
unsigned ws_servers_write(const ws_server *s, int n, char *o, unsigned max)
{
    o[0] = 0;
    bool ok = add(o, max, "{\n  \"assembly64\": [\n");
    for (int i = 0; i < n && ok; i++) {
        ok = add(o, max, "    {\n") && quoted(o, max, "name", s[i].name, false) && quoted(o, max, "host", s[i].host, false)
          && add(o, max, "      \"port\": ") && add_num(o, max, (unsigned)s[i].port) && add(o, max, ",\n")
          && quoted(o, max, "client-id", s[i].client, false) && quoted(o, max, "url-search", s[i].search, false)
          && quoted(o, max, "url-patterns", s[i].presets, false) && quoted(o, max, "url-entries", s[i].entries, false)
          && quoted(o, max, "url-download", s[i].download, true) && add(o, max, i + 1 < n ? "    },\n" : "    }\n");
    }
    ok = ok && add(o, max, "  ]\n}\n");
    return ok ? (unsigned)strlen(o) : 0;
}

/* ---------------- HTTP ---------------- */
bool ws_encode(char *o, unsigned max, const char *t)
{
    static const char hex[] = "0123456789ABCDEF";
    for (; *t; t++) {
        const uint8_t c = (uint8_t)*t;
        char s[4] = { (char)c, 0, 0, 0 };
        const char l = low((char)c);
        if (!((l >= 'a' && l <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~')) { s[0] = '%'; s[1] = hex[c >> 4]; s[2] = hex[c & 15]; }
        if (!add(o, max, s)) return false;
    }
    return true;
}
unsigned ws_request(char *o, unsigned max, const ws_server *s, const char *path)
{
    /* Nothing from a file or a server may add header lines. */
    for (const char *p = path; *p; p++) if (*p <= ' ' || *p > 126) return 0;
    for (const char *p = s->host; *p; p++) if (*p <= ' ' || *p > 126) return 0;
    for (const char *p = s->client; *p; p++) if (*p < ' ' || *p > 126) return 0;
    if (path[0] != '/') return 0;
    o[0] = 0;
    bool ok = add(o, max, "GET ") && add(o, max, path) && add(o, max, " HTTP/1.1\r\nHost: ") && add(o, max, s->host);
    if (s->port != 80) ok = ok && add(o, max, ":") && add_num(o, max, (unsigned)s->port);
    ok = ok && add(o, max, "\r\nUser-Agent: C64-Search/1.0\r\nAccept-Encoding: identity\r\n");
    if (s->client[0]) ok = ok && add(o, max, "Client-Id: ") && add(o, max, s->client) && add(o, max, "\r\n");
    ok = ok && add(o, max, "Connection: close\r\n\r\n");
    return ok ? (unsigned)strlen(o) : 0;
}

enum { S_HEAD, S_BODY, S_SIZE, S_CHUNK, S_CHUNK_END, S_TRAILER, S_DONE, S_BAD };
void ws_http_start(ws_http *h, uint8_t *buf, unsigned max) { memset(h, 0, sizeof *h); h->buf = buf; h->max = max; }

/* The value of a header line, "" if there is none. */
static const char *header(const ws_http *h, const char *name, char *out, unsigned max)
{
    const char *p = h->head;
    out[0] = 0;
    while ((p = strstr(p, "\r\n")) != NULL) {
        p += 2;
        unsigned i = 0;
        while (name[i] && low(p[i]) == name[i]) i++;
        if (name[i] || p[i] != ':') continue;
        p += i + 1;
        while (*p == ' ' || *p == '\t') p++;
        unsigned n = 0;
        while (*p && *p != '\r' && n + 1 < max) out[n++] = *p++;
        while (n && out[n - 1] == ' ') n--;
        out[n] = 0;
        break;
    }
    return out;
}
static bool has(const char *s, const char *word)
{
    for (; *s; s++) { unsigned i = 0; while (word[i] && low(s[i]) == word[i]) i++; if (!word[i]) return true; }
    return false;
}
static int head_done(ws_http *h)
{
    char v[200];
    const char *p = h->head;
    if (strncmp(p, "HTTP/1.", 7)) return S_BAD;
    while (*p && *p != ' ' && *p != '\r') p++;
    while (*p == ' ') p++;
    for (int i = 0; i < 3; i++, p++) { if (*p < '0' || *p > '9') return S_BAD; h->status = h->status * 10 + (*p - '0'); }
    if (h->status < 200) { h->status = 0; h->head_len = 0; return S_HEAD; }       /* 100 Continue: another follows */
    if (h->status == 204 || h->status == 304) return S_DONE;
    header(h, "content-type", v, sizeof v);
    if (has(v, "multipart/")) {
        const char *b = v;
        while (*b && !(low(b[0]) == 'b' && has(b, "boundary=") && !strncmp(b + 1, "oundary=", 8))) b++;
        if (*b) {
            b += 9;
            const bool q = *b == '"';
            unsigned n = 0;
            if (q) b++;
            while (*b && (q ? *b != '"' : *b != ';' && *b != ' ') && n + 1 < sizeof h->boundary) h->boundary[n++] = *b++;
            h->boundary[n] = 0;
        }
    }
    if (has(header(h, "transfer-encoding", v, sizeof v), "chunked")) { h->chunked = true; return S_SIZE; }
    header(h, "content-length", v, sizeof v);
    if (v[0]) {
        unsigned n = 0;
        for (p = v; *p; p++) { if (*p < '0' || *p > '9' || n > 400000000u) return S_BAD; n = n * 10 + (unsigned)(*p - '0'); }
        h->has_length = true; h->length = n;
        if (!n) return S_DONE;
    }
    return S_BODY;
}
int ws_http_feed(ws_http *h, const uint8_t *d, unsigned n)
{
    while (n) {
        switch (h->state) {
        case S_HEAD:
            if (h->head_len + 1 >= sizeof h->head || !*d) { h->state = S_BAD; break; }
            h->head[h->head_len++] = (char)*d++; n--;
            h->head[h->head_len] = 0;
            if (h->head_len >= 4 && !memcmp(h->head + h->head_len - 4, "\r\n\r\n", 4)) h->state = head_done(h);
            if (h->state == S_BODY && h->has_length && h->length > h->max) return -2;
            break;
        case S_BODY: case S_CHUNK: {
            unsigned k = n;
            if (h->state == S_CHUNK) { if (k > h->left) k = h->left; }
            else if (h->has_length && k > h->length - h->len) k = h->length - h->len;
            if (k > h->max - h->len) return -2;
            memcpy(h->buf + h->len, d, k);
            h->len += k; d += k; n -= k;
            if (h->state == S_CHUNK) { h->left -= k; if (!h->left) h->state = S_CHUNK_END; }
            else if (h->has_length && h->len == h->length) h->state = S_DONE;
            break;
        }
        case S_CHUNK_END: case S_SIZE: case S_TRAILER: {
            const char c = (char)*d++; n--;
            if (c != '\n') {
                if (c != '\r' && h->line_len + 1 < sizeof h->line) h->line[h->line_len++] = c;
                break;
            }
            h->line[h->line_len] = 0;
            const unsigned l = h->line_len;
            h->line_len = 0;
            if (h->state == S_CHUNK_END) h->state = l ? S_BAD : S_SIZE;
            else if (h->state == S_TRAILER) { if (!l) h->state = S_DONE; }
            else {
                unsigned v = 0, i = 0;
                for (; hexv(h->line[i]) >= 0; i++) { if (v > 0x0fffffff) { h->state = S_BAD; break; } v = v * 16 + (unsigned)hexv(h->line[i]); }
                if (!i || h->state == S_BAD) h->state = S_BAD;
                else if (!v) h->state = S_TRAILER;
                else { h->left = v; h->state = S_CHUNK; }
            }
            break;
        }
        case S_DONE: return 1;
        default: return -1;
        }
    }
    return h->state == S_DONE ? 1 : h->state == S_BAD ? -1 : 0;
}
int ws_http_closed(ws_http *h) { return h->state == S_DONE || h->state == S_TRAILER || (h->state == S_BODY && !h->has_length) ? 1 : -1; }

static const uint8_t *find(const uint8_t *d, unsigned n, const char *s, unsigned sl)
{
    for (unsigned i = 0; i + sl <= n; i++) if (d[i] == (uint8_t)s[0] && !memcmp(d + i, s, sl)) return d + i;
    return NULL;
}
bool ws_http_body(ws_http *h, char *err, unsigned n)
{
    if (h->status == 200) {
        if (!h->boundary[0]) return true;
        /* One file: "--boundary", its header, an empty line, the data, "\r\n--boundary". */
        char mark[90] = "\r\n--"; add(mark, sizeof mark, h->boundary);
        const unsigned ml = (unsigned)strlen(mark);
        const uint8_t *end = h->buf + h->len;
        const uint8_t *p = h->len >= ml - 2 && !memcmp(h->buf, mark + 2, ml - 2) ? h->buf : find(h->buf, h->len, mark, ml);
        if (p) p = find(p, (unsigned)(end - p), "\r\n\r\n", 4);
        const uint8_t *q = p ? find(p + 2, (unsigned)(end - p - 2), mark, ml) : NULL;
        if (!q || q < p + 2) { cpy(err, "The server's answer cannot be read.", n); return false; }
        p += 4;
        h->len = q > p ? (unsigned)(q - p) : 0;
        memmove(h->buf, p, h->len);
        return true;
    }
    if (h->status == 401 || h->status == 403 || h->status == 464) { cpy(err, "The server does not accept this client ID. It has to know it: ask the people who run the server for one.", n); return false; }
    if (h->status >= 301 && h->status <= 308) { cpy(err, "The server wants an encrypted connection or another address. That is not supported.", n); return false; }
    char why[60] = "";
    const ws_js o = ws_json((const char *)h->buf, h->len);
    ws_text(ws_get(o, "error"), why, sizeof why);
    if (!why[0]) ws_text(ws_get(o, "detail"), why, sizeof why);
    if (!why[0]) cpy(why, "Error", sizeof why);
    cpy(err, "The server says: ", n);
    add(err, n, why); add(err, n, " ("); add_num(err, n, (unsigned)h->status); add(err, n, ")");
    return false;
}
