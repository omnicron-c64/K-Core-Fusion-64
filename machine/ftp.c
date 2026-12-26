/* SPDX-License-Identifier: GPL-2.0-or-later
 * See ftp.h. */
#include "ftp.h"
#include "websearch.h"
#include <string.h>

static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
static bool digit(char c) { return c >= '0' && c <= '9'; }
static bool starts(const char *s, const char *w) { for (; *w; s++, w++) if (low(*s) != *w) return false; return true; }

/* ---------------- the list of servers ---------------- */
int ftp_sites_read(const char *text, unsigned len, ftp_site *s, int max, int *all)
{
    const ws_js root = ws_json(text, len), list = ws_get(root, "ftp");
    ws_js it = { NULL, NULL };
    int n = 0;
    *all = 0;
    if (!ws_is(list, '[')) return -1;
    while (ws_next(list, &it)) {
        ftp_site t;
        ++*all;
        ws_text(ws_get(it, "name"), t.name, sizeof t.name);
        ws_text(ws_get(it, "host"), t.host, sizeof t.host);
        ws_text(ws_get(it, "user"), t.user, sizeof t.user);
        ws_text(ws_get(it, "password"), t.password, sizeof t.password);
        ws_text(ws_get(it, "path"), t.path, sizeof t.path);
        t.port = ws_int(ws_get(it, "port"), 21);
        if (!t.host[0] || t.port < 1 || t.port > 65535 || n >= max) continue;
        if (!t.name[0]) { unsigned i = 0; for (; t.host[i] && i + 1 < sizeof t.name; i++) t.name[i] = t.host[i]; t.name[i] = 0; }
        for (char *c = t.name; *c; c++) if (*c == '/' || *c == ':') *c = '-';       /* it is part of a path in the menu */
        s[n++] = t;
    }
    return n;
}
typedef struct { char *out; unsigned n, max; } text_out;
static void put(text_out *t, const char *s) { for (; *s; s++) { if (t->n < t->max) t->out[t->n] = *s; t->n++; } }
static void put_text(text_out *t, const char *key, const char *v)
{
    put(t, "\""); put(t, key); put(t, "\": \"");
    for (; *v; v++) { char c[3] = { *v, 0, 0 }; if (*v == '"' || *v == '\\') { c[0] = '\\'; c[1] = *v; } if ((uint8_t)*v >= 32) put(t, c); }
    put(t, "\"");
}
unsigned ftp_sites_write(const ftp_site *s, int n, char *out, unsigned max)
{
    text_out t = { out, 0, max };
    put(&t, "{\n  \"ftp\": [\n");
    for (int i = 0; i < n; i++) {
        char num[8]; int k = 7, p = s[i].port;
        num[k] = 0; do num[--k] = (char)('0' + p % 10); while ((p /= 10) && k);
        put(&t, "    { "); put_text(&t, "name", s[i].name); put(&t, ", "); put_text(&t, "host", s[i].host);
        put(&t, ", \"port\": "); put(&t, num + k);
        put(&t, ",\n      "); put_text(&t, "user", s[i].user); put(&t, ", "); put_text(&t, "password", s[i].password);
        put(&t, ", "); put_text(&t, "path", s[i].path); put(&t, i + 1 < n ? " },\n" : " }\n");
    }
    put(&t, "  ]\n}\n");
    return t.n < max ? t.n : 0;
}

/* ---------------- listings ---------------- */
static int take_name(const char *p, ftp_ent *e)
{
    unsigned n = 0;
    if (!*p || (p[0] == '.' && (!p[1] || (p[1] == '.' && !p[2])))) return 0;
    for (; p[n]; n++) {
        if (n + 1 >= FTP_NAME || (uint8_t)p[n] < 32 || p[n] == 127 || p[n] == '/') return -1;
        e->name[n] = p[n];
    }
    e->name[n] = 0;
    return 1;
}
static uint64_t number(const char *p)
{
    uint64_t v = 0;
    for (int i = 0; digit(p[i]) && i < 18; i++) v = v * 10 + (uint64_t)(p[i] - '0');
    return v;
}
int ftp_line_mlsd(const char *p, ftp_ent *e)
{
    e->kind = FTP_FILE; e->folder = false; e->size = 0;
    bool any = false;
    while (*p && *p != ' ') {                       /* fact=value; */
        if (starts(p, "type=")) {
            const char *v = p + 5;
            any = true;
            if (starts(v, "cdir") || starts(v, "pdir")) return 0;
            if (starts(v, "dir")) { e->kind = FTP_FOLDER; e->folder = true; }
            else if (starts(v, "os.unix=slink") || starts(v, "os.unix=symlink")) e->kind = FTP_LINK;
            else if (!starts(v, "file")) return 0;              /* a device, a socket */
        } else if (starts(p, "size=")) e->size = number(p + 5);
        while (*p && *p != ';' && *p != ' ') p++;
        if (*p == ';') p++;
    }
    return *p && any ? take_name(p + 1, e) : 0;
}
/* The next word; NULL at the end. */
static const char *word(const char **p, unsigned *len)
{
    const char *s = *p;
    while (*s == ' ' || *s == '\t') s++;
    const char *t = s;
    while (*t && *t != ' ' && *t != '\t') t++;
    *p = t; *len = (unsigned)(t - s);
    return *len ? s : NULL;
}
static bool month(const char *w, unsigned n)
{
    static const char names[] = "janfebmaraprmayjunjulaugsepoctnovdec";
    if (n != 3) return false;
    for (unsigned i = 0; i < 36; i += 3) if (starts(w, (const char[4]){ names[i], names[i + 1], names[i + 2], 0 })) return true;
    return false;
}
int ftp_line_list(const char *line, ftp_ent *e)
{
    const char *p = line, *w; unsigned n;
    e->kind = FTP_FILE; e->folder = false; e->size = 0;
    if (digit(line[0]) && digit(line[1]) && line[2] == '-') {          /* 02-14-24  03:22PM  <DIR>  name */
        word(&p, &n);
        if (!word(&p, &n) || !(w = word(&p, &n))) return 0;
        if (starts(w, "<dir>")) { e->kind = FTP_FOLDER; e->folder = true; }
        else if (digit(*w)) e->size = number(w);
        else return 0;
        while (*p == ' ') p++;
        return take_name(p, e);
    }
    switch (line[0]) {
    case '-': break;
    case 'd': e->kind = FTP_FOLDER; e->folder = true; break;
    case 'l': e->kind = FTP_LINK; break;
    default: return 0;                                                  /* total 12, devices */
    }
    if (!(w = word(&p, &n)) || n < 10) return 0;
    /* The number of columns before the date differs: look for the date. The
       size is the word before it. */
    const char *before = NULL;
    for (int i = 0; i < 7; i++) {
        if (!(w = word(&p, &n))) return 0;
        const bool iso = n == 10 && digit(w[0]) && w[4] == '-' && w[7] == '-';
        const char *q = p, *d, *t; unsigned dn, tn;
        if (before && digit(*before) && (iso || month(w, n))) {
            bool ok = iso;
            if (!iso) { d = word(&q, &dn); ok = d && digit(*d) && dn <= 2; }
            t = ok ? word(&q, &tn) : NULL;
            if (t && digit(*t) && (iso || tn == 4 || (tn == 5 && t[2] == ':'))) {
                e->size = number(before);
                if (*q != ' ') return 0;
                q++;                                       /* one space; more belong to the name */
                int r = take_name(q, e);
                if (r == -1 && e->kind == FTP_LINK) r = 1;             /* "a -> /b": below */
                if (r == 1 && e->kind == FTP_LINK) {
                    const char *a = strstr(q, " -> ");
                    const unsigned l = a ? (unsigned)(a - q) : 0;
                    if (a) {
                        if (!l || l >= FTP_NAME) return -1;
                        for (unsigned k = 0; k < l; k++) { if ((uint8_t)q[k] < 32 || q[k] == '/') return -1; e->name[k] = q[k]; }
                        e->name[l] = 0;
                        if (!strcmp(e->name, ".") || !strcmp(e->name, "..")) return 0;
                    }
                    else return take_name(q, e);
                }
                return r;
            }
        }
        before = w;
    }
    return 0;
}

/* ---------------- replies ---------------- */
int ftp_code(const char *s)
{
    if (!digit(s[0]) || !digit(s[1]) || !digit(s[2]) || (s[3] && s[3] != ' ' && s[3] != '-')) return -1;
    return (s[0] - '0') * 100 + (s[1] - '0') * 10 + s[2] - '0';
}
int ftp_port_pasv(const char *s)
{
    for (s += 3; *s; s++) {
        if (!digit(*s)) continue;
        unsigned v[6]; int i = 0;
        const char *p = s;
        for (; i < 6; i++) {
            if (!digit(*p)) break;
            v[i] = 0;
            for (int k = 0; digit(*p) && k < 4; k++, p++) v[i] = v[i] * 10 + (unsigned)(*p - '0');
            if (v[i] > 255 || (i < 5 && *p != ',')) break;
            p++;
        }
        if (i == 6) return v[4] || v[5] ? (int)(v[4] * 256 + v[5]) : -1;
        while (digit(s[1])) s++;
    }
    return -1;
}
int ftp_port_epsv(const char *s)                       /* (|||6446|) */
{
    const char *p = strchr(s, '(');
    if (!p || !p[1] || p[2] != p[1] || p[3] != p[1] || !digit(p[4])) return -1;
    const uint64_t v = number(p + 4);
    return v && v < 65536 ? (int)v : -1;
}
bool ftp_pwd(const char *s, char *out, unsigned max)
{
    unsigned n = 0;
    s = strchr(s, '"');
    if (!s) return false;
    for (s++; *s; s++) {
        if (*s == '"') { if (s[1] != '"') { out[n] = 0; return n && out[0] == '/'; } s++; }
        if (n + 1 >= max || (uint8_t)*s < 32) return false;
        out[n++] = *s;
    }
    return false;
}

char ftp_plain(const char *s, int *n)
{
    static const char latin[65] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo_ouuuuyty";
    const unsigned char *u = (const unsigned char *)s;
    int k = 1;
    if (u[0] == 0xc3 && (u[1] & 0xc0) == 0x80) { *n = 2; return latin[u[1] & 63]; }
    if (u[0] >= 0xc0) while (k < 4 && (u[k] & 0xc0) == 0x80) k++;
    *n = k;
    return '_';
}
