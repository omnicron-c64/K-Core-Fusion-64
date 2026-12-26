/* SPDX-License-Identifier: GPL-2.0-or-later
 * UCI target 6, HTTP (part of uci.c). A program builds a request from a
 * header slot and, if it sends data, a body slot; the exchange returns the
 * answer either raw or as two new slots, with JSON split into its elements.
 * Written from the target's documented behaviour; no Ultimate code.
 *
 * As there, JSON text is passed on as it stands: escapes in strings are
 * neither added nor removed, numbers are whole, null reads as 0. There is no
 * encryption, so https:// addresses are refused.
 * Nothing here waits: an exchange is continued by http_go_on(). */
#include <stdlib.h>

#define HS_OK        "000 OK"
#define HS_BADCMD    "400 BAD COMMAND"
#define HS_BADREQ    "400 BAD REQUEST"
#define HS_NOHEAD    "507 NO HEADER SLOT"
#define HS_NODATA    "507 NO DATA SLOT"
#define HS_FORMAT    "500 BAD FORMAT"
#define HS_BOUNDS    "400 INDEX OUT OF BOUNDS"
#define HS_NOKEY     "404 KEY NOT PRESENT"
#define HS_NOMORE    "500 NO MORE DATA"
#define HS_NOSERVICE "503 SERVICE UNAVAILABLE"
#define HS_NOJSON    "400 NO VALID JSON"
#define HE_FORMAT    "400 BAD FORMAT: "

enum { HB_BINARY = 1, HB_OBJECT, HB_ARRAY, HB_FORM };              /* body formats */
enum { HD_INT = 1, HD_BOOL, HD_STRING, HD_OBJECT, HD_ARRAY };      /* element types */
enum {
    HTTP_SLOTS = 16,
    HTTP_DEPTH = 32,                      /* levels of objects and arrays */
    HTTP_MEM_MAX = 12 << 20,              /* all elements together */
    HTTP_TEXT_MAX = 0x40000,              /* one request or binary body */
    HTTP_BODY_MAX = 65535,                /* an answer's body, as on the Ultimate */
    HTTP_HEAD_MAX = 16383,
    HTTP_IDLE_MS = 15000,                 /* the server says nothing */
    HTTP_FRAMES = 8,                      /* received per call */
};

/* ---- text that grows ---- */
typedef struct { char *p; unsigned len, cap; bool full; } text;
static void tx_free(text *t) { free(t->p); memset(t, 0, sizeof *t); }
static void tx_add(text *t, const void *s, unsigned n)
{
    if (t->full) return;
    if (n > HTTP_TEXT_MAX - t->len) { t->full = true; return; }
    if (t->len + n > t->cap) {
        unsigned cap = t->cap ? t->cap : 1024;
        while (cap < t->len + n) cap *= 4;
        char *p = malloc(cap);
        if (!p) { t->full = true; return; }
        if (t->len) memcpy(p, t->p, t->len);
        free(t->p);
        t->p = p; t->cap = cap;
    }
    if (n) memcpy(t->p + t->len, s, n);
    t->len += n;
}
static void tx_s(text *t, const char *s) { tx_add(t, s, (unsigned)strlen(s)); }
static void tx_c(text *t, uint8_t c) { tx_add(t, &c, 1); }
static const char *ht_dec(int v)
{
    static char d[12];
    unsigned n = sizeof d, u = v < 0 ? 0u - (unsigned)v : (unsigned)v;
    d[--n] = 0;
    do { d[--n] = (char)('0' + u % 10); u /= 10; } while (u);
    if (v < 0) d[--n] = '-';
    return d + n;
}

/* ---- elements: JSON values, and the lines of a header ---- */
typedef struct elem {
    struct elem *parent, *next, *first, *last;
    int32_t num;                          /* HD_INT, HD_BOOL */
    uint16_t klen;
    uint8_t type;
    char data[];                          /* key, 0, text, 0 */
} elem;
static unsigned ht_mem;
static const char *el_text(const elem *e) { return e->data + e->klen + 1; }
/* What the allocator on the Pi really takes for a small block. */
static unsigned el_size(const elem *e)
{
    const unsigned n = (unsigned)(sizeof *e + e->klen + strlen(el_text(e)) + 2);
    return n <= 64 ? 64 : n <= 1024 ? 1024 : n;
}
/* Place of c in the first n bytes, or n. (Circle has no memchr.) */
static unsigned find_c(const char *s, char c, unsigned n) { unsigned i = 0; while (i < n && s[i] != c) i++; return i; }
static unsigned cut0(const char *s, unsigned n) { return find_c(s, 0, n); }

static elem *el_new(int type, const char *key, unsigned klen, const char *s, unsigned n, int32_t num)
{
    klen = cut0(key, klen); n = cut0(s, n);
    if (klen > 0xffff || ht_mem > HTTP_MEM_MAX) return NULL;
    elem *e = malloc(sizeof *e + klen + n + 2);
    if (!e) return NULL;
    memset(e, 0, sizeof *e);
    e->type = (uint8_t)type; e->num = num; e->klen = (uint16_t)klen;
    if (klen) memcpy(e->data, key, klen);
    e->data[klen] = 0;
    if (n) memcpy(e->data + klen + 1, s, n);
    e->data[klen + 1 + n] = 0;
    ht_mem += el_size(e);
    return e;
}
static void el_free(elem *e)
{
    if (!e) return;
    for (elem *c = e->first, *n; c; c = n) { n = c->next; el_free(c); }
    ht_mem -= el_size(e);
    free(e);
}
static void el_append(elem *to, elem *e)
{
    e->parent = to; e->next = NULL;
    if (to->last) to->last->next = e; else to->first = e;
    to->last = e;
}
/* Take e out of its parent, or put `by` in its place. */
static void el_take(elem *e, elem *by)
{
    elem *p = e->parent, **at = &p->first, *before = NULL;
    while (*at != e) { before = *at; at = &before->next; }
    if (by) { by->parent = p; by->next = e->next; }
    *at = by ? by : e->next;
    if (p->last == e) p->last = by ? by : before;
    e->parent = e->next = NULL;
}
static bool same_nc(const char *a, const char *b)
{
    while (*a && lc(*a) == lc(*b)) { a++; b++; }
    return !*a && !*b;
}
static elem *el_find(const elem *o, const char *key)
{
    elem *e = o->first;
    while (e && !same_nc(e->data, key)) e = e->next;
    return e;
}
static elem *el_index(const elem *o, unsigned i)
{
    elem *e = o->first;
    while (e && i--) e = e->next;
    return e;
}
static unsigned el_count(const elem *o) { unsigned n = 0; for (elem *e = o->first; e; e = e->next) n++; return n; }
static unsigned el_depth(const elem *e) { unsigned n = 0; for (; e; e = e->parent) n++; return n; }
/* Set in an object: a key that exists keeps its place and spelling. */
static void el_set(elem *o, elem *e)
{
    elem *old = o->type == HD_OBJECT ? el_find(o, e->data) : NULL;
    if (old) { memcpy(e->data, old->data, old->klen); el_take(old, e); el_free(old); } else el_append(o, e);
}

static void el_json(text *t, const elem *e)
{
    switch (e->type) {
    case HD_INT: tx_s(t, ht_dec(e->num)); break;
    case HD_BOOL: tx_s(t, e->num ? "true" : "false"); break;
    case HD_STRING: tx_c(t, '"'); tx_s(t, el_text(e)); tx_c(t, '"'); break;
    case HD_OBJECT:
        tx_s(t, "{ \n");
        for (const elem *c = e->first; c; c = c->next) {
            tx_s(t, "  \""); tx_s(t, c->data); tx_s(t, "\" : ");
            el_json(t, c);
            tx_s(t, c->next ? ",\n" : "\n");
        }
        tx_c(t, '}');
        break;
    case HD_ARRAY:
        tx_s(t, "[ ");
        for (const elem *c = e->first; c; c = c->next) { el_json(t, c); if (c->next) tx_s(t, ", "); }
        tx_s(t, " ]");
        break;
    }
}
/* Value in a form (key=value&...), before its characters are encoded. */
static void el_plain(text *t, const elem *e)
{
    if (e->type == HD_STRING) { tx_s(t, el_text(e)); return; }
    if (e->type < HD_OBJECT) { el_json(t, e); return; }
    tx_c(t, e->type == HD_OBJECT ? '{' : '[');
    for (const elem *c = e->first; c; c = c->next) {
        if (e->type == HD_OBJECT) { tx_s(t, c->data); tx_c(t, ':'); }
        el_plain(t, c);
        if (c->next) tx_c(t, ',');
    }
    tx_c(t, e->type == HD_OBJECT ? '}' : ']');
}
static void el_form(text *t, const elem *o)
{
    static const char hex[] = "0123456789ABCDEF";
    for (const elem *c = o->first; c; c = c->next) {
        text v = { 0 };
        tx_s(t, c->data); tx_c(t, '=');
        el_plain(&v, c);
        for (unsigned i = 0; i < v.len; i++) {
            const uint8_t b = (uint8_t)v.p[i], l = b | 0x20;
            if ((b >= '0' && b <= '9') || (l >= 'a' && l <= 'z') || b == '_' || b == '-' || b == '.' || b == '*') tx_c(t, b);
            else { tx_c(t, '%'); tx_c(t, hex[b >> 4]); tx_c(t, hex[b & 15]); }
        }
        if (v.full) t->full = true;
        tx_free(&v);
        if (c->next) tx_c(t, '&');
    }
}
/* The form a program reads: type, then value; texts and lists start with
   their length in one byte, so what is longer than 255 is cut. */
static void el_bytes(text *t, const elem *e)
{
    tx_c(t, e->type);
    if (e->type == HD_INT) { for (int i = 0; i < 32; i += 8) tx_c(t, (uint8_t)((uint32_t)e->num >> i)); return; }
    if (e->type == HD_BOOL) { tx_c(t, e->num != 0); return; }
    if (e->type == HD_STRING) {
        const unsigned n = (unsigned)strlen(el_text(e));
        tx_c(t, (uint8_t)(n > 255 ? 255 : n)); tx_add(t, el_text(e), n > 255 ? 255 : n);
        return;
    }
    unsigned n = el_count(e);
    if (n > 255) n = 255;
    tx_c(t, (uint8_t)n);
    for (const elem *c = e->first; n--; c = c->next) {
        if (e->type == HD_OBJECT) {
            const unsigned k = c->klen > 255 ? 255 : c->klen;
            tx_c(t, (uint8_t)k); tx_add(t, c->data, k);
        }
        el_bytes(t, c);
    }
}

/* ---- JSON text to elements ---- */
typedef struct { const char *p, *end; } jtext;
static void js_space(jtext *j) { while (j->p < j->end && (*j->p == ' ' || *j->p == '\t' || *j->p == '\r' || *j->p == '\n')) j->p++; }
static bool js_is(jtext *j, char c)
{
    js_space(j);
    if (j->p == j->end || *j->p != c) return false;
    j->p++;
    return true;
}
/* After the opening quote. */
static bool js_string(jtext *j, const char **s, unsigned *n)
{
    *s = j->p;
    for (; j->p < j->end && *j->p; j->p++) {
        if (*j->p == '"') { *n = (unsigned)(j->p++ - *s); return true; }
        if (*j->p == '\\') {
            if (++j->p == j->end || !*j->p || !strchr("\"\\/bfnrtu", *j->p)) return false;
        }
    }
    return false;
}
static elem *js_value(jtext *j, const char *key, unsigned klen, unsigned depth)
{
    const char *s; unsigned n;
    js_space(j);
    if (j->p == j->end) return NULL;
    const char c = *j->p;
    if (c == '"') { j->p++; return js_string(j, &s, &n) ? el_new(HD_STRING, key, klen, s, n, 0) : NULL; }
    if (c == '{' || c == '[') {
        const char close = c == '{' ? '}' : ']';
        elem *o = depth < HTTP_DEPTH ? el_new(c == '{' ? HD_OBJECT : HD_ARRAY, key, klen, NULL, 0, 0) : NULL;
        if (!o) return NULL;
        j->p++;
        while (!js_is(j, close)) {
            const char *k = NULL; unsigned kn = 0;
            elem *e = NULL;
            if (c == '[' || (js_is(j, '"') && js_string(j, &k, &kn) && js_is(j, ':'))) e = js_value(j, k, kn, depth + 1);
            if (!e) { el_free(o); return NULL; }
            el_append(o, e);
            if (js_is(j, ',')) continue;
            if (js_is(j, close)) break;
            el_free(o);
            return NULL;
        }
        return o;
    }
    if (c != '-' && !(c >= '0' && c <= '9') && c != 't' && c != 'f' && c != 'n') return NULL;
    int64_t v = 0;
    s = j->p;
    if (c == '-') j->p++;
    while (j->p < j->end && *j->p >= '0' && *j->p <= '9') { if (v < 0x100000000ll) v = v * 10 + (*j->p - '0'); j->p++; }
    while (j->p < j->end && !strchr(" \t\r\n,]}", *j->p)) j->p++;     /* 0 ends it too */
    if (c == '-') v = -v;
    if (v > INT32_MAX) v = INT32_MAX;
    if (v < INT32_MIN) v = INT32_MIN;
    return c == 't' || c == 'f' ? el_new(HD_BOOL, key, klen, NULL, 0, c == 't') : el_new(HD_INT, key, klen, NULL, 0, (int32_t)v);
}
static elem *js_parse(const char *s, unsigned n)
{
    jtext j = { s, s + cut0(s, n) };
    if (n >= 3 && !memcmp(s, "\xef\xbb\xbf", 3)) j.p += 3;
    elem *e = js_value(&j, NULL, 0, 0);
    js_space(&j);
    if (e && j.p != j.end) { el_free(e); e = NULL; }
    return e;
}

/* ---- slots ---- */
typedef struct {
    elem *lines;                          /* object; its key is the host, its text the path */
    uint16_t port;
    uint8_t verb;
    bool secure;
} hhead;
typedef struct {
    bool used;
    uint8_t format;
    elem *root, *cur;                     /* not for HB_BINARY */
    text bin;
} hbody;

enum { HT_IDLE, HT_OPEN, HT_SEND, HT_HEAD, HT_BODY };
enum { HL_CLOSE, HL_LENGTH, HL_CHUNKS };                           /* where a body ends */
enum { HC_SIZE, HC_SIZE_END, HC_DATA, HC_DATA_END, HC_TRAILER };
static struct {
    hhead head[HTTP_SLOTS];
    hbody body[HTTP_SLOTS];
    text out;                             /* answer, sent in blocks */
    unsigned out_pos;
    /* the running exchange */
    int op;
    unsigned h, from, sent;               /* socket, header slot */
    bool raw, done;
    uint32_t t0;
    text req;
    char in[HTTP_HEAD_MAX + 1];           /* the answer's header */
    unsigned in_len;
    int limit, chunk;
    uint32_t left;
} ht;

static void hh_free(hhead *s) { el_free(s->lines); memset(s, 0, sizeof *s); }
static void hb_free(hbody *b) { el_free(b->root); tx_free(&b->bin); memset(b, 0, sizeof *b); }
static int hh_unused(void) { for (int i = 0; i < HTTP_SLOTS; i++) if (!ht.head[i].lines) return i; return -1; }
static int hb_unused(void) { for (int i = 0; i < HTTP_SLOTS; i++) if (!ht.body[i].used) return i; return -1; }
static hhead *hh_get(uint8_t n) { return n < HTTP_SLOTS && ht.head[n].lines ? &ht.head[n] : NULL; }
static hbody *hb_get(uint8_t n) { return n < HTTP_SLOTS && ht.body[n].used ? &ht.body[n] : NULL; }
static bool hh_line(hhead *s, const char *key, unsigned klen, const char *v, unsigned n)
{
    elem *e = el_new(HD_STRING, key, klen, v, n, 0);
    if (e) el_set(s->lines, e);
    return e;
}

static void http_drop(void)
{
    if (ht.op != HT_IDLE) net_drop(ht.h);
    ht.op = HT_IDLE;
    tx_free(&ht.req);
}
static void http_free_all(void)
{
    for (int i = 0; i < HTTP_SLOTS; i++) { hh_free(&ht.head[i]); hb_free(&ht.body[i]); }
}
/* The C64 gave up on the running command, or was reset. */
static void http_abort(bool reset)
{
    http_drop();
    tx_free(&ht.out); ht.out_pos = 0;
    if (reset) http_free_all();
}

/* Next block of an answer. True: more follows. */
static bool http_block(void)
{
    unsigned n = ht.out.len - ht.out_pos;
    if (n > UCI_RESP_MAX - 1) n = UCI_RESP_MAX - 1;
    if (n) memcpy(uci.resp, ht.out.p + ht.out_pos, n);
    uci.resp_len = n; ht.out_pos += n;
    if (ht.out_pos < ht.out.len) return true;
    tx_free(&ht.out); ht.out_pos = 0;
    return false;
}
static bool http_next(void)
{
    if (!ht.out.len) { stat_s(HS_NOMORE); return false; }
    stat_s(HS_OK);
    return http_block();
}

/* ---- header commands ---- */
static void hh_create(const uint8_t *c, unsigned len)
{
    if (len < 7 || c[2] < 1 || c[2] > 9) { stat_s(HS_BADCMD); return; }
    const int n = hh_unused();
    if (n < 0) { stat_s(HS_NOHEAD); return; }
    hhead s = { .port = 80, .verb = c[2] };
    const char *u = (const char *)c + 3, *end = u + cut0(u, len - 3), *path, *port;
    if (end - u >= 8 && !memcmp(u, "https://", 8)) { u += 8; s.port = 443; s.secure = true; }
    else if (end - u >= 7 && !memcmp(u, "http://", 7)) u += 7;
    for (path = u; path < end && *path != '/'; path++);
    for (port = u; port < path && *port != ':'; port++);
    if (port < path) {
        unsigned v = 0;
        for (const char *p = port + 1; p < path && *p >= '0' && *p <= '9'; p++) v = (v * 10 + (unsigned)(*p - '0')) & 0xfffff;
        s.port = (uint16_t)(v > 0xffff ? 0 : v);
    }
    const char *sub = path < end ? path + 1 : end;
    s.lines = el_new(HD_OBJECT, u, (unsigned)(port - u), sub, (unsigned)(end - sub), 0);
    if (!s.lines || !hh_line(&s, "Host", 4, u, (unsigned)(port - u))) { hh_free(&s); stat_s(HS_NOHEAD); return; }
    ht.head[n] = s;
    uci.resp[0] = (uint8_t)n; uci.resp_len = 1;
    stat_s(HS_OK);
}
static void hh_add(const uint8_t *c, unsigned len)
{
    hhead *s = len < 7 ? NULL : hh_get(c[2]);
    if (!s) { stat_s(HS_BADCMD); return; }
    const char *l = (const char *)c + 3;
    const unsigned n = cut0(l, len - 3);
    for (unsigned i = 0; i + 1 < n; i++)
        if (l[i] == ':' && l[i + 1] == ' ') { stat_s(hh_line(s, l, i, l + i + 2, n - i - 2) ? HS_OK : HS_NOHEAD); return; }
    stat_s(HS_FORMAT);
}
static void hh_query(const uint8_t *c, unsigned len)
{
    const hhead *s = len < 4 ? NULL : hh_get(c[2]);
    if (!s) { stat_s(HS_BADCMD); return; }
    const elem *e = el_find(s->lines, (const char *)c + 3);        /* 0 follows the command */
    if (!e) { stat_s(HS_NOKEY); return; }
    unsigned n = (unsigned)strlen(el_text(e));
    if (n > UCI_RESP_MAX - 1) n = UCI_RESP_MAX - 1;
    memcpy(uci.resp, el_text(e), n); uci.resp_len = n;
    stat_s(HS_OK);
}
static void hh_list(const uint8_t *c, unsigned len)
{
    const hhead *s = len != 4 ? NULL : hh_get(c[2]);
    if (!s) { stat_s(HS_BADCMD); return; }
    const elem *e = c[3] ? el_index(s->lines, c[3] - 1u) : s->lines->first;
    if (c[3] && !e) { stat_s(HS_BOUNDS); return; }
    text t = { 0 };
    for (; e; e = c[3] ? NULL : e->next) { tx_s(&t, e->data); tx_s(&t, ": "); tx_s(&t, el_text(e)); tx_c(&t, '\r'); }
    uci.resp_len = t.len < UCI_RESP_MAX ? t.len : UCI_RESP_MAX - 1;
    if (uci.resp_len) memcpy(uci.resp, t.p, uci.resp_len);
    tx_free(&t);
    stat_s(HS_OK);
}

/* ---- body commands ---- */
static char ht_err[UCI_STAT_MAX];
static bool he(const char *a, const char *b, const char *c)        /* returns false */
{
    const char *const part[] = { a, b, c };
    unsigned n = 0;
    for (int i = 0; i < 3; i++) for (const char *s = part[i]; *s && n < sizeof ht_err - 1; ) ht_err[n++] = *s++;
    ht_err[n] = 0;
    return false;
}

/* A path like "user/cars[2]" or "user/cars%2/name"; empty is the root. */
static elem *hb_walk(const hbody *b, const char *path)
{
    static const char null[] = "500 INTERNAL ERROR: CURRENT OBJECT IS NULL";
    static char name[UCI_CMD_MAX + 1];
    elem *e = b->root;
    if (!e) { he(null, "", ""); return NULL; }
    if (!*path) return e;
    for (const char *p = path;;) {
        unsigned n = 0;
        while (p[n] && p[n] != '/' && p[n] != '%' && p[n] != '[') n++;
        memcpy(name, p, n); name[n] = 0;
        p += n;
        const bool index = *p == '%' || *p == '[';
        if (n) {
            if (e->type != HD_OBJECT) { he(HE_FORMAT "ELEMENT IS NOT AN OBJECT (", name, ")"); return NULL; }
            if (!(e = el_find(e, name))) { he(index ? HE_FORMAT "ENTRY " : HE_FORMAT "ELEMENT ", name, " NOT FOUND"); return NULL; }
        } else if (!index) { he(HE_FORMAT "EMPTY SEARCH STRING", "", ""); return NULL; }
        if (index) {
            const bool bracket = *p++ == '[';
            unsigned i = 0;
            while (*p >= '0' && *p <= '9') { if (i < 1000000) i = i * 10 + (unsigned)(*p - '0'); p++; }
            if (e->type != HD_ARRAY) { he(HE_FORMAT "ELEMENT IS NOT INDEXABLE (", ht_dec((int)i), ")"); return NULL; }
            if (!(e = el_index(e, i))) { he(HE_FORMAT "INDEX ", ht_dec((int)i), " OUT OF BOUNDS"); return NULL; }
            if (bracket ? *p != ']' : *p && *p != '/') {
                he(bracket ? HE_FORMAT "EXPECTED ']' AFTER INDEX AT " : HE_FORMAT "EXPECTED '/' AFTER INDEX AT ", ht_dec((int)(p - path)), "");
                return NULL;
            }
            if (bracket) p++;
        }
        if (!*p) return e;
        p++;                                           /* the separator */
    }
}

/* Encoded values (command 2D): [key] type value ... */
typedef struct { const uint8_t *p, *end; } enc;
static bool en_key(enc *v, const char **key, unsigned *n)
{
    if (v->p == v->end) return he(HE_FORMAT "KEY LENGTH EXPECTED", "", "");
    *n = *v->p++;
    if (*n > (unsigned)(v->end - v->p)) return he(HE_FORMAT "KEY OUT OF BOUNDS", "", "");
    *key = (const char *)v->p; v->p += *n;
    return true;
}
static elem *en_fail(const char *s) { he(HE_FORMAT, s, ""); return NULL; }
/* In encoded values a repeated key goes to the end. */
static void en_put(elem *o, elem *e)
{
    elem *old = o->type == HD_OBJECT ? el_find(o, e->data) : NULL;
    if (old) { el_take(old, NULL); el_free(old); }
    el_append(o, e);
}
static elem *en_value(enc *v, const char *key, unsigned klen, unsigned depth)
{
    if (v->p == v->end) return en_fail("VALUE EXPECTED");
    const uint8_t type = *v->p++;
    const unsigned left = (unsigned)(v->end - v->p);
    elem *e = NULL;
    switch (type) {
    case HD_INT:
        if (left < 4) return en_fail("INTEGER OUT OF BOUNDS");
        e = el_new(type, key, klen, NULL, 0, (int32_t)(v->p[0] | v->p[1] << 8 | v->p[2] << 16 | (uint32_t)v->p[3] << 24));
        v->p += 4;
        break;
    case HD_BOOL:
        if (!left) return en_fail("BOOL OUT OF BOUNDS");
        e = el_new(type, key, klen, NULL, 0, *v->p++ != 0);
        break;
    case HD_STRING: {
        if (!left) return en_fail("STRING LENGTH EXPECTED");
        const unsigned n = *v->p++;
        if (n > left - 1) return en_fail("STRING OUT OF BOUNDS");
        e = el_new(type, key, klen, (const char *)v->p, n, 0);
        v->p += n;
        break;
    }
    case HD_OBJECT: case HD_ARRAY: {
        if (!left) return en_fail(type == HD_OBJECT ? "OBJECT COUNT EXPECTED" : "ARRAY COUNT EXPECTED");
        if (depth >= HTTP_DEPTH) return en_fail("TOO MANY LEVELS");
        e = el_new(type, key, klen, NULL, 0, 0);
        for (unsigned n = *v->p++; e && n; n--) {
            const char *k = NULL; unsigned kn = 0;
            elem *c = type == HD_ARRAY || en_key(v, &k, &kn) ? en_value(v, k, kn, depth + 1) : NULL;
            if (!c) { el_free(e); return NULL; }
            en_put(e, c);
        }
        break;
    }
    default: return en_fail("UNKNOWN DATA TYPE");
    }
    if (!e) he(HS_NODATA, "", "");
    return e;
}
static bool hb_encoded(hbody *b, const uint8_t *p, unsigned n)
{
    if (b->format == HB_BINARY) return he(HS_FORMAT, "", "");
    if (b->cur->type < HD_OBJECT) return he(HE_FORMAT "CURRENT ELEMENT CANNOT CONTAIN VALUES", "", "");
    enc v = { p, p + n };
    elem *all = el_new(b->cur->type, NULL, 0, NULL, 0, 0);        /* everything or nothing */
    if (!all) return he(HS_NODATA, "", "");
    const unsigned depth = el_depth(b->cur);
    while (v.p != v.end) {
        const char *k = NULL; unsigned kn = 0;
        elem *e = all->type == HD_ARRAY || en_key(&v, &k, &kn) ? en_value(&v, k, kn, depth) : NULL;
        if (!e) { el_free(all); return false; }
        en_put(all, e);
    }
    for (elem *e; (e = all->first); ) { el_take(e, NULL); en_put(b->cur, e); }
    el_free(all);
    return true;
}

/* Commands 23-27: slot, key length, key, value. */
static void hb_add(const uint8_t *c, unsigned len, hbody *b)
{
    static const uint8_t types[] = { HD_INT, HD_BOOL, HD_STRING, HD_OBJECT, HD_ARRAY };
    const uint8_t type = types[c[1] - 0x23];
    if (b->format == HB_BINARY) { stat_s(HS_FORMAT); return; }
    stat_s(HS_OK);
    if (b->cur->type < HD_OBJECT) return;                         /* it cannot hold anything */
    unsigned klen = len > 4 ? c[3] : 0;
    if (klen > len - 4 && klen) klen = len - 4;
    const uint8_t *v = c + 4 + klen;
    const unsigned n = len > 4 + klen ? len - 4 - klen : 0;
    const char *s = NULL;
    unsigned slen = 0;
    int32_t num = 0;
    if (type == HD_INT && n) {                                    /* 1 to 4 bytes, signed */
        const unsigned k = n > 4 ? 4 : n;
        num = (int8_t)v[k - 1];
        for (unsigned i = k - 1; i--; ) num = (int32_t)((uint32_t)num << 8 | v[i]);
    }
    if (type == HD_BOOL) num = n && v[0];
    if (type == HD_STRING && n) { s = (const char *)v + 1; slen = v[0] < n - 1 ? v[0] : n - 1; }
    if (type >= HD_OBJECT && el_depth(b->cur) >= HTTP_DEPTH) { stat_s(HE_FORMAT "TOO MANY LEVELS"); return; }
    elem *e = el_new(type, (const char *)c + 4, klen, s, slen, num);
    if (!e) { stat_s(HS_NODATA); return; }
    if (type >= HD_OBJECT) { el_append(b->cur, e); b->cur = e; }  /* goes into it */
    else el_set(b->cur, e);
}

static bool hb_command(const uint8_t *c, unsigned len)
{
    static const uint8_t root[] = { 0, 0, HD_OBJECT, HD_ARRAY, HD_OBJECT };
    if (c[1] == 0x21) {                                           /* create */
        if (len != 3) { stat_s(HS_BADCMD); return false; }
        if (c[2] < 1 || c[2] > 4) { stat_s(HS_FORMAT); return false; }
        const int n = hb_unused();
        elem *e = NULL;
        if (n < 0 || (c[2] != HB_BINARY && !(e = el_new(root[c[2]], NULL, 0, NULL, 0, 0)))) { stat_s(HS_NODATA); return false; }
        ht.body[n] = (hbody){ .used = true, .format = c[2], .root = e, .cur = e };
        uci.resp[0] = (uint8_t)n; uci.resp_len = 1;
        stat_s(HS_OK);
        return false;
    }
    hbody *b = len < 3 || (c[1] == 0x2d && len < 4) ? NULL : hb_get(c[2]);
    if (c[1] == 0x22) { if (b) hb_free(b); stat_s(HS_OK); return false; }
    if (!b) { stat_s((c[1] >= 0x29 && c[1] <= 0x2b) || c[1] == 0x2e ? HS_BADREQ : HS_BADCMD); return false; }
    const char *path = (const char *)c + 3;                       /* 0 follows the command */
    elem *e;
    switch (c[1]) {
    case 0x28:
        if (b->cur && b->cur->parent) b->cur = b->cur->parent;
        break;
    case 0x29: case 0x2a: case 0x2b:                              /* remove, query, move */
        if (!(e = hb_walk(b, path))) { stat_s(ht_err); return false; }
        if (c[1] == 0x2b) b->cur = e;
        else if (c[1] == 0x2a) {
            tx_free(&ht.out); ht.out_pos = 0;
            el_bytes(&ht.out, e);
            stat_s(HS_OK);
            return http_block();
        } else if (e->parent) {
            for (const elem *p = b->cur; p; p = p->parent) if (p == e) { b->cur = e->parent; break; }
            el_take(e, NULL); el_free(e);
        }
        break;
    case 0x2c:
        if (b->format != HB_BINARY) { stat_s(HS_BADREQ); return false; }
        tx_add(&b->bin, c + 3, len - 3);
        if (b->bin.full) { b->bin.full = false; stat_s(HS_NODATA); return false; }
        break;
    case 0x2d:
        if (!hb_encoded(b, c + 3, len - 3)) { stat_s(ht_err); return false; }
        break;
    case 0x2e:
        if (b->format == HB_BINARY) { tx_free(&b->bin); break; }
        e = el_new(root[b->format], NULL, 0, NULL, 0, 0);
        if (!e) { stat_s(HS_NODATA); return false; }
        el_free(b->root);
        b->root = b->cur = e;
        break;
    default: hb_add(c, len, b); return false;
    }
    stat_s(HS_OK);
    return false;
}

/* ---- the exchange ---- */
static void ht_request(const hhead *s, const hbody *b)
{
    static const char *const verb[] = { "GET", "PUT", "POST", "PATCH", "DELETE", "HEAD", "OPTIONS", "CONNECT", "TRACE" };
    static const char *const type[] = { "", "application/octet-stream", "application/json", "application/json", "application/x-www-form-urlencoded" };
    text *t = &ht.req, body = { 0 };
    if (b) {
        if (b->format == HB_BINARY) tx_add(&body, b->bin.p, b->bin.len);
        else { if (b->format == HB_FORM) el_form(&body, b->root); else el_json(&body, b->root); tx_c(&body, '\n'); }
    }
    tx_s(t, verb[s->verb - 1]); tx_s(t, " /"); tx_s(t, el_text(s->lines)); tx_s(t, " HTTP/1.1\r\n");
    for (const elem *e = s->lines->first; e; e = e->next) { tx_s(t, e->data); tx_s(t, ": "); tx_s(t, el_text(e)); tx_s(t, "\r\n"); }
    if (b && !el_find(s->lines, "Content-Type")) { tx_s(t, "Content-Type: "); tx_s(t, type[b->format]); tx_s(t, "\r\n"); }
    if (b && !el_find(s->lines, "Content-Length")) { tx_s(t, "Content-Length: "); tx_s(t, ht_dec((int)body.len)); tx_s(t, "\r\n"); }
    tx_s(t, "\r\n");
    tx_add(t, body.p, body.len);
    if (body.full) t->full = true;
    tx_free(&body);
}

/* The next line of the answer's header; false at its end. */
static bool ht_line(const char **p, const char **key, unsigned *klen, const char **v, unsigned *n)
{
    for (;;) {
        const char *s = *p, *e = strstr(s, "\r\n");
        if (!e || e == s) return false;
        *p = e + 2;
        const char *c = s + find_c(s, ':', (unsigned)(e - s));
        if (c == e) continue;
        *key = s; *klen = (unsigned)(c - s);
        do c++; while (c < e && *c == ' ');
        *v = c; *n = (unsigned)(e - c);
        return true;
    }
}
static bool name_is(const char *k, unsigned n, const char *name)
{
    for (; n && *name && lc(*k) == *name; n--) { k++; name++; }
    return !n && !*name;
}
/* The header is complete: how long is the body? */
static void ht_header(void)
{
    const char *p = ht.in, *k, *v; unsigned kn, n;
    const char *sp = strchr(ht.in, ' ');
    const unsigned code = sp && strlen(sp) > 3 ? (unsigned)((sp[1] - '0') * 100 + (sp[2] - '0') * 10 + sp[3] - '0') : 0;
    if (code >= 100 && code < 200 && code != 101) { ht.in_len = 0; return; }       /* the real one follows */
    ht.op = HT_BODY; ht.limit = HL_CLOSE; ht.chunk = HC_SIZE; ht.left = 0;
    while (ht_line(&p, &k, &kn, &v, &n)) {
        if (name_is(k, kn, "content-length") && ht.limit == HL_CLOSE) {
            ht.limit = HL_LENGTH; ht.left = 0;
            for (; n && *v >= '0' && *v <= '9'; n--, v++) if (ht.left < 0x10000000) ht.left = ht.left * 10 + (uint32_t)(*v - '0');
        } else if (name_is(k, kn, "transfer-encoding")) {
            for (; n >= 7; n--, v++) if (name_is(v, 7, "chunked")) { ht.limit = HL_CHUNKS; ht.left = 0; }
        }
    }
    if (ht.head[ht.from].verb == 6 || code == 204 || code == 304) { ht.limit = HL_LENGTH; ht.left = 0; }
    if (ht.limit == HL_LENGTH && !ht.left) ht.done = true;
}
static void ht_body(const uint8_t *p, unsigned n)
{
    const unsigned room = HTTP_BODY_MAX - ht.out.len;
    tx_add(&ht.out, p, n < room ? n : room);
    if (n >= room || ht.out.full) ht.done = true;                 /* no more fits */
}
static void ht_receive(const uint8_t *p, unsigned n)
{
    while (n && !ht.done) {
        if (ht.op == HT_HEAD) {
            if (ht.in_len == HTTP_HEAD_MAX) { ht.done = true; return; }
            ht.in[ht.in_len++] = (char)*p++; n--;
            if (ht.in_len >= 4 && !memcmp(ht.in + ht.in_len - 4, "\r\n\r\n", 4)) { ht.in[ht.in_len] = 0; ht_header(); }
        } else if (ht.limit == HL_CLOSE) {
            ht_body(p, n);
            return;
        } else if (ht.limit == HL_LENGTH || ht.chunk == HC_DATA) {
            const unsigned k = n < ht.left ? n : ht.left;
            ht_body(p, k);
            p += k; n -= k; ht.left -= k;
            if (!ht.left) { if (ht.limit == HL_LENGTH) ht.done = true; else ht.chunk = HC_DATA_END; }
        } else {                                                  /* between chunks */
            const uint8_t c = *p++, l = c | 0x20; n--;
            const int d = c >= '0' && c <= '9' ? c - '0' : l >= 'a' && l <= 'f' ? l - 'a' + 10 : -1;
            switch (ht.chunk) {
            case HC_SIZE:
                if (d >= 0) { if (ht.left < 0x1000000) ht.left = ht.left << 4 | (unsigned)d; break; }
                ht.chunk = HC_SIZE_END;                           /* fall through */
            case HC_SIZE_END:                                     /* ignore what follows the size */
                if (c == '\n') ht.chunk = ht.left ? HC_DATA : HC_TRAILER;
                break;
            case HC_DATA_END: if (c == '\n') ht.chunk = HC_SIZE; break;
            case HC_TRAILER:                                      /* lines until an empty one */
                if (c == '\n') { if (!ht.left) ht.done = true; ht.left = 0; }
                else if (c != '\r') ht.left = 1;
                break;
            }
        }
    }
}

/* The answer is complete, or as complete as it gets. */
static bool ht_finish(void)
{
    const bool head = ht.op == HT_BODY;
    http_drop();
    if (!head) { tx_free(&ht.out); stat_s(HS_NOSERVICE); return false; }
    if (ht.raw) {
        uci.stat_len = ht.in_len < UCI_STAT_MAX ? ht.in_len : UCI_STAT_MAX - 1;
        memcpy(uci.stat, ht.in, uci.stat_len);
        return http_block();
    }
    elem *e = js_parse(ht.out.p, ht.out.len);
    tx_free(&ht.out);
    if (!e) { stat_s(HS_NOJSON); return false; }
    const int b = hb_unused(), h = hh_unused();
    if (b < 0 || h < 0) { el_free(e); stat_s(b < 0 ? HS_NODATA : HS_NOHEAD); return false; }
    hhead s = ht.head[ht.from];                                   /* the same address, the answer's lines */
    s.lines = el_new(HD_OBJECT, s.lines->data, s.lines->klen, el_text(s.lines), (unsigned)strlen(el_text(s.lines)), 0);
    if (!s.lines) { el_free(e); stat_s(HS_NOHEAD); return false; }
    const char *p = ht.in, *k, *v; unsigned kn, n;
    while (ht_line(&p, &k, &kn, &v, &n)) hh_line(&s, k, kn, v, n);
    ht.head[h] = s;
    ht.body[b] = (hbody){ .used = true, .format = e->type == HD_ARRAY ? HB_ARRAY : HB_OBJECT, .root = e, .cur = e };
    uci.resp[0] = (uint8_t)h; uci.resp[1] = (uint8_t)b; uci.resp_len = 2;
    /* "HTTP/1.1 200 OK": from the number on */
    char *end = strstr(ht.in, "\r\n"), *sp;
    *end = 0;
    sp = strchr(ht.in, ' ');
    stat_s(sp ? sp + 1 : HS_OK);
    return false;
}

/* Go on with a running exchange. False: not finished yet. */
static bool http_go_on(bool *more)
{
    if (ht.op == HT_OPEN) {
        const int r = H->net_state(ht.h);
        if (!r) return false;
        if (r < 0) { *more = ht_finish(); return true; }
        ht.op = HT_SEND; ht.t0 = H->millis();
    }
    if (ht.op == HT_SEND) {
        for (int i = 0; i < HTTP_FRAMES && ht.sent < ht.req.len; i++) {
            const unsigned n = ht.req.len - ht.sent < 1024 ? ht.req.len - ht.sent : 1024;
            const int r = H->net_send(ht.h, (const uint8_t *)ht.req.p + ht.sent, n);
            if (r < 0) { *more = ht_finish(); return true; }
            if (!r) break;
            ht.sent += (unsigned)r; ht.t0 = H->millis();
        }
        if (ht.sent < ht.req.len) {
            if (H->millis() - ht.t0 < HTTP_IDLE_MS) return false;
            *more = ht_finish();
            return true;
        }
        ht.op = HT_HEAD;
    }
    for (int i = 0; i < HTTP_FRAMES && !ht.done; i++) {
        const int r = H->net_recv(ht.h, net.sock[ht.h].buf, UCI_NET_FRAME);
        if (r > 0) { ht_receive(net.sock[ht.h].buf, (unsigned)r); ht.t0 = H->millis(); }
        else if (r < 0 || H->millis() - ht.t0 >= HTTP_IDLE_MS) ht.done = true;
        else return false;
    }
    if (!ht.done) return false;
    *more = ht_finish();
    return true;
}
static bool http_exchange(const uint8_t *c, unsigned len, bool *more)
{
    const hhead *s = len < 3 ? NULL : hh_get(c[2]);
    if (!s) { stat_s(HS_BADCMD); return true; }
    unsigned h = 0;
    while (h < UCI_SOCKETS && net.sock[h].used) h++;
    if (s->secure || h == UCI_SOCKETS) { stat_s(HS_NOSERVICE); return true; }
    ht_request(s, len > 3 ? hb_get(c[3]) : NULL);
    if (ht.req.full) { tx_free(&ht.req); stat_s(HS_NODATA); return true; }
    net.sock[h].used = net.sock[h].tcp = true;
    net.sock[h].pos = net.sock[h].len = 0;
    ht.h = h; ht.from = c[2]; ht.raw = c[1] == 0x32; ht.done = false;
    ht.sent = ht.in_len = 0; ht.op = HT_OPEN;
    H->net_open(h, true, s->lines->data, s->port);
    return http_go_on(more);
}

/* False: not finished, call http_go_on(). */
static bool http_command(uint8_t *c, unsigned len, bool *more)
{
    c[len] = 0;
    tx_free(&ht.out); ht.out_pos = 0;
    hhead *s;
    switch (len < 2 ? 0 : c[1]) {
    case 0x01: resp_s("ULTIMATE HTTP TARGET V1.0"); stat_s(HS_OK); break;
    case 0x10: http_free_all(); stat_s(HS_OK); break;
    case 0x11: hh_create(c, len); break;
    case 0x12: if (len > 2 && (s = hh_get(c[2]))) hh_free(s); stat_s(HS_OK); break;
    case 0x13: hh_add(c, len); break;
    case 0x14: hh_query(c, len); break;
    case 0x15: hh_list(c, len); break;
    case 0x21 ... 0x2e: *more = hb_command(c, len); break;
    case 0x31: case 0x32: return http_exchange(c, len, more);
    default: stat_s(HS_BADCMD); break;
    }
    return true;
}
