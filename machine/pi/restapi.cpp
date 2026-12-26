/* SPDX-License-Identifier: GPL-2.0-or-later
 * See restapi.h. Names, answers and error texts are those of the Ultimate's
 * interface, because programs read them. */
#include "restapi.h"
#include "cfgfile.h"
#ifdef UCE_HOST
#include <string.h>
#include <strings.h>
#else
#include <circle/util.h>
#endif

/* ---------------- small helpers ---------------- */
static char low(char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; }
static char up(char c) { return c >= 'a' && c <= 'z' ? char(c - 32) : c; }
static bool same(const char *a, const char *b) { while (*a && low(*a) == low(*b)) a++, b++; return !*a && !*b; }
static int hexdigit(char c) { c = low(c); return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }
static void copy(char *to, const char *from, unsigned max) { unsigned i = 0; while (from[i] && i + 1 < max) { to[i] = from[i]; i++; } to[i] = 0; }
/* Patterns for names: * and ?, large and small letters are the same. */
static bool match(const char *p, const char *t)
{
    const char *star = nullptr, *back = nullptr;
    while (*t) {
        if (*p == '*') { star = ++p; back = t; }
        else if (*p == '?' || (*p && low(*p) == low(*t))) { p++; t++; }
        else if (star) { p = star; t = ++back; }
        else return false;
    }
    while (*p == '*') p++;
    return !*p;
}
static const char *base_of(const char *p) { const char *b = p; for (; *p; p++) if (*p == '/') b = p + 1; return b; }
static const char *ext_of(const char *p) { const char *e = nullptr; for (p = base_of(p); *p; p++) if (*p == '.') e = p + 1; return e ? e : ""; }
/* Numbers. false: something else than digits, or too large. */
static bool number(const char *t, int *v)
{
    const bool neg = *t == '-'; if (neg) t++;
    unsigned x = 0, n = 0;
    for (; *t >= '0' && *t <= '9'; t++) { if (++n > 8) return false; x = x * 10 + unsigned(*t - '0'); }
    if (!n || *t) return false;
    *v = neg ? -int(x) : int(x);
    return true;
}
static bool hex16(const char *t, unsigned *v)
{
    unsigned x = 0, n = 0;
    for (; hexdigit(*t) >= 0; t++) { if (++n > 4) return false; x = x * 16 + unsigned(hexdigit(*t)); }
    *v = x;
    return n && !*t;
}

/* ---------------- the call ---------------- */
struct Arg { const char *name, *value; };
struct Rest {
    RestHost &h; const RestRequest &q; RestAnswer &a;
    /* the request */
    char text[2100];                 /* the decoded path and parameters */
    const char *path[24]; unsigned depth;
    char full[1024];                 /* the path as one */
    Arg arg[16]; unsigned args;
    /* the answer: members first, the errors at its end */
    unsigned level; bool first;
    char errors[2048]; unsigned err_len;
    Rest(RestHost &hh, const RestRequest &qq, RestAnswer &aa) : h(hh), q(qq), a(aa), depth(0), args(0), level(0), first(true), err_len(0) { errors[0] = full[0] = 0; }

    const char *param(const char *name) const { for (unsigned i = 0; i < args; i++) if (same(arg[i].name, name)) return arg[i].value; return nullptr; }

    /* ---- text ---- */
    void raw(char c) { if (a.len < a.max) a.out[a.len++] = uint8_t(c); }
    void raw(const char *t) { while (*t) raw(*t++); }
    void quoted(const char *t)
    {
        raw('"');
        for (; *t; t++) {
            const uint8_t c = uint8_t(*t);
            if (c == '"' || c == '\\') { raw('\\'); raw(char(c)); }
            else if (c < 32 || c > 126) {
                const unsigned u = c < 128 ? c : h.to_unicode(c);
                raw("\\u"); for (int s = 12; s >= 0; s -= 4) raw("0123456789abcdef"[u >> s & 15]);
            }
            else raw(char(c));
        }
        raw('"');
    }
    static char *digits(int v, char *b)          /* b[12] */
    {
        char t[12]; unsigned n = 0, x = v < 0 ? 0u - unsigned(v) : unsigned(v); char *o = b;
        do t[n++] = char('0' + x % 10); while (x /= 10);
        if (v < 0) *o++ = '-';
        while (n) *o++ = t[--n];
        *o = 0;
        return b;
    }
    void open() { raw("{ \n"); first = true; }
    void close() { raw(first ? "}" : "\n}"); first = false; }
    void key(const char *k) { if (!first) raw(",\n"); first = false; raw("  "); quoted(k); raw(" : "); }
    void add(const char *k, const char *v) { key(k); quoted(v); }
    void add(const char *k, int v) { char b[12]; key(k); raw(digits(v, b)); }
    void flag(const char *k, bool v) { key(k); raw(v ? "true" : "false"); }
    void begin(const char *k) { key(k); open(); }
    void list(const char *k) { key(k); raw("[ "); item_first = true; }
    void item() { if (!item_first) raw(", "); item_first = false; }
    void item(const char *t) { item(); quoted(t); }
    void end_list() { raw(" ]"); first = false; }
    bool item_first = true;

    /* An error: %s and %d in the text. */
    void error(const char *f, const char *s = "", const char *s2 = "", int d = 0, int d2 = 0, int d3 = 0)
    {
        const int ds[3] = { d, d2, d3 }; unsigned nd = 0; bool second = false;
        const unsigned at = err_len;
        const auto put = [&](char c) { if (err_len + 2 < sizeof errors) errors[err_len++] = c; };
        for (; *f; f++) {
            if (f[0] == '%' && f[1] == 's') { for (const char *t = second ? s2 : s; *t; t++) put(*t); second = true; f++; }
            else if (f[0] == '%' && f[1] == 'd') { char b[12]; for (const char *t = digits(ds[nd < 3 ? nd : 2], b); *t; t++) put(*t); nd++; f++; }
            else put(*f);
        }
        if (err_len == at) return;
        errors[err_len++] = 0;
    }
    bool answer(int status)
    {
        list("errors");
        for (unsigned i = 0; i < err_len; i += unsigned(strlen(errors + i)) + 1) item(errors + i);
        end_list(); close();
        a.status = status;
        return true;
    }
    bool binary(unsigned n)
    {
        a.len = n; a.status = 200; a.type = "application/octet-stream";
        strcpy(a.header, "Content-Disposition: attachment\r\n");
        return true;
    }
    /* The answer to a command, with the Ultimate's words and ours. */
    bool result(RestResult r, const char *err = "")
    {
        static const struct { int status; const char *text; } t[] = {
            { 200, "" }, { 423, "Could not obtain lock of subsystem" }, { 404, "Cannot open file" }, { 415, "Error detected in file format" },
            { 403, "Disk has been modified, save first" }, { 500, "" }, { 501, "This command is not supported on this architecture" }, { 412, "Drive ROM not found" } };
        error(t[r].text);
        if (r != REST_OK) error(err);
        return answer(t[r].status);
    }

    /* "/Usb0/dir/file" -> "USB0:/dir/file"; the first / may be missing. */
    bool volume_path(const char *p, char *out, unsigned max)
    {
        static const struct { const char *name, *to; } v[] = { { "sd", "SD:" }, { "temp", "Temp:" }, { "flash", "SD:/flash" },
            { "usb0", "USB0:" }, { "usb1", "USB1:" }, { "usb2", "USB2:" }, { "usb3", "USB3:" } };
        while (*p == '/') p++;
        unsigned n = 0; while (p[n] && p[n] != '/') n++;
        for (const auto &d : v) {
            unsigned i = 0; while (i < n && d.name[i] && low(p[i]) == d.name[i]) i++;
            if (i != n || d.name[i]) continue;
            for (const char *s = p + n; *s; ) {            /* no "." and "..", no second drive */
                while (*s == '/') s++;
                unsigned l = 0; while (s[l] && s[l] != '/') { if (s[l] == ':' || s[l] == '\\') return false; l++; }
                if ((l == 1 && s[0] == '.') || (l == 2 && s[0] == '.' && s[1] == '.')) return false;
                s += l;
            }
            if (strlen(d.to) + strlen(p + n) + 2 > max) return false;
            strcpy(out, d.to); strcat(out, p + n);
            unsigned l = unsigned(strlen(out));
            while (l > 1 && out[l - 1] == '/') out[--l] = 0;
            if (out[l - 1] == ':') strcat(out, "/");
            return true;
        }
        return false;
    }
    /* and back, as the Ultimate shows paths */
    static void shown_path(const char *p, char *out, unsigned max)
    {
        out[0] = 0;
        if (!*p) return;
        const char *c = strchr(p, ':');
        if (!c || max < 8) { copy(out, p, max); return; }
        unsigned o = 0; out[o++] = '/';
        if (low(p[0]) == 's') { out[o++] = 'S'; out[o++] = 'D'; }
        else for (const char *s = p; s < c; s++) out[o++] = s == p ? up(*s) : low(*s);
        copy(out + o, c + 1, max - o);
    }
    /* A file named by a call. Its memory goes back with release(). */
    uint8_t *file(const char *name, char *p, unsigned max, unsigned *n)
    {
        RestFile f;
        if (!volume_path(name, p, max) || !h.may_read(p) || h.stat(p, &f) || f.folder) return nullptr;
        return h.read(p, n);
    }

    bool parse();
    bool answer_call(const char *route, const char *command);
    bool info(), drives(), drive_call(const char *cmd), mount(int u), runner(const char *cmd), machine(const char *cmd);
    bool read_mem(), write_mem(), input(), files(const char *cmd);
    bool get_configs(), put_config(), post_configs(), store(const char *cmd);
};

/* Splits and decodes the address: %XX and +, UTF-8 to the file system's characters. */
static unsigned decode(RestHost &h, const char *in, unsigned n, char *out)
{
    unsigned o = 0;
    for (unsigned i = 0; i < n; i++) {
        char c = in[i];
        if (c == '+') c = ' ';
        else if (c == '%' && i + 2 < n + 0u && hexdigit(in[i + 1]) >= 0 && hexdigit(in[i + 2]) >= 0) { c = char(hexdigit(in[i + 1]) * 16 + hexdigit(in[i + 2])); i += 2; }
        if (!c) c = ' ';
        out[o++] = c;
    }
    out[o] = 0;
    unsigned w = 0;
    for (unsigned r = 0; r < o; ) {
        const uint8_t c = uint8_t(out[r]);
        const unsigned more = c >= 0xc2 && c < 0xe0 ? 1 : c >= 0xe0 && c < 0xf0 ? 2 : 0;
        unsigned u = more == 1 ? c & 31 : c & 15, k = 0;
        while (k < more && r + k + 1 < o && (uint8_t(out[r + k + 1]) & 0xc0) == 0x80) u = u << 6 | (uint8_t(out[r + ++k]) & 63);
        const uint8_t x = more && k == more ? h.from_unicode(uint16_t(u)) : 0;
        if (x) { out[w++] = char(x); r += more + 1; } else out[w++] = out[r++];
    }
    out[w] = 0;
    return w;
}

bool Rest::parse()
{
    const char *p = q.uri;
    if (strncmp(p, "/v1/", 4) || strlen(p) > 2048) return false;
    p += 4;
    const char *pq = strchr(p, '?'); const unsigned plen = pq ? unsigned(pq - p) : unsigned(strlen(p));
    char *t = text;
    unsigned end = plen;
    /* The command is behind the last ':' of the path (a ':' in a name is sent as %3A). */
    for (unsigned i = plen; i-- > 0; ) if (p[i] == ':') { end = i; break; }
    for (unsigned at = 0; ; ) {
        unsigned n = 0; while (at + n < end && p[at + n] != '/') n++;
        if (depth == 24) return false;
        path[depth++] = t; t += decode(h, p + at, n, t) + 1;
        at += n;
        if (at >= end) break;
        at++;
    }
    const char *command = "none";
    if (end < plen) { command = t; t += decode(h, p + end + 1, plen - end - 1, t) + 1; }
    unsigned o = 0;
    for (unsigned i = 1; i < depth; i++) {
        if (i > 1 && o + 1 < sizeof full) full[o++] = '/';
        for (const char *s = path[i]; *s && o + 1 < sizeof full; ) full[o++] = *s++;
    }
    full[o] = 0;
    for (const char *s = pq ? pq + 1 : ""; *s && args < 16; ) {
        unsigned n = 0, e; while (s[n] && s[n] != '&') n++;
        for (e = 0; e < n && s[e] != '='; ) e++;
        if (n) {
            arg[args].name = t; t += decode(h, s, e, t) + 1;
            arg[args].value = t; t += e < n ? decode(h, s + e + 1, n - e - 1, t) + 1 : 1;
            if (e >= n) *(t - 1) = 0;
            args++;
        }
        s += n; if (*s) s++;
    }
    return answer_call(path[0], command);
}

/* The calls: method, first part of the path, command, parameters ("!" = has to be there). */
struct Call { int method; const char *route, *command, *params; bool body; };
static const Call calls[] = {
    { REST_GET, "version", "none", "", false }, { REST_GET, "info", "none", "", false }, { REST_GET, "help", "none", "!command", false },
    { REST_GET, "drives", "none", "", false },
    { REST_PUT, "drives", "mount", "!image type mode", false }, { REST_POST, "drives", "mount", "type mode", true },
    { REST_PUT, "drives", "reset", "", false }, { REST_PUT, "drives", "remove", "", false }, { REST_PUT, "drives", "on", "", false },
    { REST_PUT, "drives", "off", "", false }, { REST_PUT, "drives", "unlink", "", false },
    { REST_PUT, "drives", "set_mode", "!mode", false }, { REST_PUT, "drives", "load_rom", "!file", false }, { REST_POST, "drives", "load_rom", "", true },
    { REST_PUT, "runners", "load_prg", "!file", false }, { REST_POST, "runners", "load_prg", "", true },
    { REST_PUT, "runners", "run_prg", "!file", false }, { REST_POST, "runners", "run_prg", "", true },
    { REST_PUT, "runners", "run_crt", "!file", false }, { REST_POST, "runners", "run_crt", "", true },
    { REST_PUT, "runners", "sidplay", "!file songnr", false }, { REST_POST, "runners", "sidplay", "songnr", true },
    { REST_PUT, "runners", "modplay", "!file", false }, { REST_POST, "runners", "modplay", "", true },
    { REST_PUT, "machine", "reset", "", false }, { REST_PUT, "machine", "reboot", "", false }, { REST_PUT, "machine", "pause", "", false },
    { REST_PUT, "machine", "resume", "", false }, { REST_PUT, "machine", "poweroff", "", false }, { REST_PUT, "machine", "menu_button", "", false },
    { REST_PUT, "machine", "writemem", "!address !data", false }, { REST_POST, "machine", "writemem", "!address", true },
    { REST_GET, "machine", "readmem", "!address length", false }, { REST_GET, "machine", "menu_screen", "", false },
    { REST_GET, "machine", "debugreg", "", false }, { REST_PUT, "machine", "debugreg", "!value", false }, { REST_GET, "machine", "measure", "", false },
    { REST_GET, "machine", "heap", "", false }, { REST_GET, "machine", "input", "", false }, { REST_POST, "machine", "input", "", true },
    { REST_GET, "configs", "none", "", false }, { REST_PUT, "configs", "none", "value", false }, { REST_POST, "configs", "none", "", true },
    { REST_PUT, "configs", "load_from_flash", "", false }, { REST_PUT, "configs", "save_to_flash", "", false }, { REST_PUT, "configs", "reset_to_default", "", false },
    { REST_GET, "files", "info", "", false }, { REST_PUT, "files", "create_d64", "tracks diskname", false }, { REST_PUT, "files", "create_d71", "diskname", false },
    { REST_PUT, "files", "create_d81", "diskname", false }, { REST_PUT, "files", "create_dnp", "!tracks diskname", false },
    { REST_PUT, "streams", "start", "!ip", false }, { REST_PUT, "streams", "stop", "", false },
};
static bool has_word(const char *list, const char *w)
{
    while (*list) {
        if (*list == '!') list++;
        unsigned n = 0; while (list[n] && list[n] != ' ') n++;
        unsigned i = 0; while (i < n && w[i] && low(w[i]) == list[i]) i++;
        if (i == n && !w[i]) return true;
        list += n; if (*list) list++;
    }
    return false;
}

/* Web pages of other sites must not be able to use the API through the
   user's browser: those name themselves in Origin, or reach us by a name of
   their own (DNS rebinding). */
static bool from_elsewhere(const RestRequest &q)
{
    const char *hn = q.host;
    if (q.origin[0] && (strncmp(q.origin, "http://", 7) || !same(q.origin + 7, hn))) return true;
    if (hn[0] == '[' || !hn[0]) return false;
    char n[80]; unsigned l = 0; bool digits = true, dot = false;
    while (hn[l] && hn[l] != ':' && l + 1 < sizeof n) { n[l] = hn[l]; if (n[l] == '.') dot = true; else if (n[l] < '0' || n[l] > '9') digits = false; l++; }
    n[l] = 0;
    if (digits || !dot) return false;
    static const char *const own[] = { ".local", ".lan", ".home", ".internal", ".home.arpa", ".box", ".localdomain" };
    for (const char *e : own) {
        const unsigned el = unsigned(strlen(e));
        if (l > el && same(n + l - el, e)) return false;
    }
    return true;
}
/* In the same time for every wrong password. */
static bool password_ok(const char *want, const char *got)
{
    unsigned bad = unsigned(strlen(want) ^ strlen(got));
    for (unsigned i = 0, g = 0; want[i]; i++) { bad |= uint8_t(want[i] ^ got[g]); if (got[g]) g++; }
    return !bad;
}

bool Rest::answer_call(const char *route, const char *command)
{
    const Call *c = nullptr;
    for (const Call &k : calls) if (k.method == q.method && !strcmp(k.route, route) && !strcmp(k.command, command)) c = &k;
    if (!c) return false;
    a.type = "application/json"; a.len = 0; a.header[0] = 0;
    open();
    if (from_elsewhere(q)) { error("Forbidden."); error("Web pages of other sites cannot use this."); return answer(403); }
    const char *want = h.settings().rest_password;
    if (want[0] && !password_ok(want, q.password)) { error("Forbidden."); return answer(403); }
    bool ok = true;
    for (unsigned i = 0; i < args; i++) if (!has_word(c->params, arg[i].name)) { error("Function %s does not have parameter %s", command, arg[i].name); ok = false; }
    for (const char *p = c->params; *p; ) {
        const bool must = *p == '!'; if (must) p++;
        char w[16]; unsigned n = 0; while (p[n] && p[n] != ' ') { w[n] = p[n]; n++; }
        w[n] = 0; p += n; if (*p) p++;
        if (must && !param(w)) { error("Function %s requires parameter %s", command, w); ok = false; }
    }
    if (!ok) return answer(400);
    if (c->body && (!q.parts || !q.part[0].len)) { error("Expected Body, but got none."); return answer(412); }

    if (!strcmp(route, "version")) { add("version", "0.1"); return answer(200); }
    if (!strcmp(route, "info")) return info();
    if (!strcmp(route, "help")) {
        a.len = 0; a.status = 200; a.type = "text/html";
        raw("<!DOCTYPE html>\n<html><head><title>K-Core Fusion 64</title></head><body><h1>K-Core Fusion 64</h1><p>These calls work here:</p><ul>\n");
        static const char *const m[] = { "GET", "PUT", "POST" };
        for (const Call &k : calls) { raw("<li>"); raw(m[k.method]); raw(" /v1/"); raw(k.route); if (strcmp(k.command, "none")) { raw(":"); raw(k.command); } raw("</li>\n"); }
        raw("</ul></body></html>\n");
        return true;
    }
    if (!strcmp(route, "drives")) return q.method == REST_GET ? drives() : drive_call(command);
    if (!strcmp(route, "runners")) return runner(command);
    if (!strcmp(route, "machine")) return machine(command);
    if (!strcmp(route, "files")) return files(command);
    if (!strcmp(route, "streams")) {
        static const char *const name[] = { "video", "audio", "palette" };      /* STREAM_VIDEO... */
        for (int i = 0; i < 3; i++) if (depth == 2 && !strcmp(path[1], name[i])) {
            const RestResult r = h.stream(i, strcmp(command, "stop") ? param("ip") : nullptr);
            if (r == REST_BAD_FORMAT) { error("The address is not valid."); return answer(400); }
            return result(r);
        }
        return result(REST_CANNOT);
    }
    if (strcmp(command, "none")) return store(command);
    return q.method == REST_GET ? get_configs() : q.method == REST_PUT ? put_config() : post_configs();
}

bool Rest::info()
{
    RestInfo i; h.info(&i);
    add("product", "K-Core Fusion 64"); add("firmware_version", i.version);
    add("fpga_version", "0"); add("core_version", "0");        /* there is none */
    add("hostname", h.settings().net_name);
    char id[7]; unsigned n = 0;
    for (const char *p = strlen(i.mac) == 17 ? i.mac + 9 : ""; *p; p++) if (*p != ':') id[n++] = *p;
    id[n] = 0;
    if (n) { add("unique_id", id); add("ethernet_mac", i.mac); }
    return answer(200);
}

/* ---------------- drives ---------------- */
bool Rest::drives()
{
    char b[8];
    list("drives");
    for (int u = 0; u < 2; u++) {
        static RestDrive d; h.drive(u, &d);
        item(); open(); begin(u ? "b" : "a");
        flag("enabled", d.on); add("bus_id", d.number); add("type", digits(d.type, b)); add("rom", d.rom);
        char p[264]; shown_path(d.path, p, sizeof p);
        char *const base = const_cast<char *>(base_of(p));
        add("image_file", d.disk ? base[0] ? base : d.file : "");
        if (base > p) base[0] = 0;
        add("image_path", d.disk ? p : "");
        close(); close();
    }
    item(); open(); begin("Printer Emulation");
    add("bus_id", h.settings().printer_number); flag("enabled", h.settings().printer != 0);
    close(); close();
    end_list();
    return answer(200);
}

bool Rest::drive_call(const char *cmd)
{
    const char *name = depth > 1 ? path[1] : "";
    const int u = same(name, "a") ? 0 : same(name, "b") ? 1 : -1;
    if (u < 0) { error("Invalid Drive '%s'", name); return answer(400); }
    char err[120] = "";
    if (!strcmp(cmd, "mount")) return mount(u);
    if (!strcmp(cmd, "load_rom")) return result(REST_CANNOT, "The menu's ROM settings change the drive's ROM.");
    if (!strcmp(cmd, "set_mode")) {
        int m = 0; const char *v = param("mode");
        if (!number(v, &m) || (m != 1541 && m != 1571 && m != 1581)) { error("Invalid Drive Type '%s'", v); return answer(400); }
        add("mode", m);
        static RestDrive d; h.drive(u, &d);
        if (d.type == m || (!d.disk && m != 1571)) return answer(200);
        return result(REST_CANNOT, "The drive becomes a 1541 or a 1581 by itself, as the disk needs it.");
    }
    const int what = !strcmp(cmd, "remove") ? REST_REMOVE : !strcmp(cmd, "reset") ? REST_DRIVE_RESET : !strcmp(cmd, "on") ? REST_ON : !strcmp(cmd, "off") ? REST_OFF : REST_UNLINK;
    const RestResult r = h.drive_do(u, what, err, sizeof err);
    return result(r, err);
}

bool Rest::mount(int u)
{
    const char *const image = param("image"), *const mode = param("mode"), *type = param("type");
    const char *name = image ? image : q.part[0].name;
    if (!type) type = ext_of(name);
    static const struct { const char *ext; int drive; } types[] = { { "d64", 1541 }, { "g64", 1541 }, { "d81", 1581 }, { "d71", 1571 }, { "g71", 1571 }, { "d8h", 1581 }, { "img", 1581 }, { "ima", 1581 }, { "imd", 1581 } };
    int drive = 0;
    for (const auto &t : types) if (same(type, t.ext)) drive = t.drive;
    if (!drive) { error("Invalid Type '%s'", type); return answer(400); }
    const int m = mode && same(mode, "readonly") ? REST_READONLY : mode && same(mode, "unlinked") ? REST_UNLINKED : REST_READWRITE;

    static char p[256]; char err[120] = "";
    RestResult r = REST_NO_FILE;
    const uint8_t *d = nullptr; uint8_t *own = nullptr; unsigned n = 0;
    if (image) d = own = file(image, p, sizeof p, &n);
    else {
        /* The disk gets a file in Temp, for what is written to it. */
        char clean[64]; unsigned k = 0;
        for (const char *s = base_of(name); *s && k < 58; s++) clean[k++] = strchr("\\:*?\"<>|", *s) || uint8_t(*s) < 32 ? '_' : *s;
        while (k && (clean[k - 1] == '.' || clean[k - 1] == ' ')) k--;
        clean[k] = 0;
        if (!k) copy(clean, "disk", sizeof clean);
        if (!same(ext_of(clean), type)) { strcat(clean, "."); unsigned l = unsigned(strlen(clean)); copy(clean + l, type, 4); }
        strcpy(p, "Temp:/upload/"); strcat(p, clean);
        d = q.part[0].data; n = q.part[0].len;
    }
    if (drive == 1571) r = REST_CANNOT;
    else if (d) r = h.mount(u, d, n, p, m | (image ? 0 : 0x100), err, sizeof err);
    h.release(own);
    char s[264]; if (image && r == REST_NO_FILE) copy(s, image, sizeof s); else shown_path(p, s, sizeof s);
    add("Subsys", 2 + u); add("Ftype", drive); add("command", 5408); add("file", image ? image : s);
    return result(r, err);
}

/* ---------------- programs, cartridges, tunes ---------------- */
bool Rest::runner(const char *cmd)
{
    const int what = !strcmp(cmd, "load_prg") ? REST_LOAD_PRG : !strcmp(cmd, "run_prg") ? REST_RUN_PRG : !strcmp(cmd, "run_crt") ? REST_CRT : !strcmp(cmd, "modplay") ? REST_MOD : REST_SID;
    int song = 0;
    if (const char *s = param("songnr")) if (!number(s, &song) || song < 0) song = 0;
    static char p[256]; char err[120] = "";
    const char *f = param("file");
    uint8_t *own = nullptr; const uint8_t *d; unsigned n = 0;
    if (f) { d = own = file(f, p, sizeof p, &n); if (!d) return result(REST_NO_FILE); }
    else { d = q.part[0].data; n = q.part[0].len; copy(p, q.part[0].name, sizeof p); }
    const RestResult r = h.run(what, d, n, p, unsigned(song), err, sizeof err);
    h.release(own);
    return result(r, err);
}

/* ---------------- the machine ---------------- */
bool Rest::machine(const char *cmd)
{
    static const struct { const char *name; int what; } simple[] = { { "reset", REST_RESET }, { "reboot", REST_REBOOT }, { "pause", REST_PAUSE }, { "resume", REST_RESUME }, { "menu_button", REST_MENU } };
    for (const auto &s : simple) if (!strcmp(cmd, s.name)) return result(h.machine(s.what));
    if (!strcmp(cmd, "readmem")) return read_mem();
    if (!strcmp(cmd, "writemem")) return write_mem();
    if (!strcmp(cmd, "input")) return input();
    if (!strcmp(cmd, "menu_screen")) {
        if (!h.menu_screen(a.out)) { error("Menu screen unavailable."); return answer(404); }
        return binary(2000);
    }
    if (!strcmp(cmd, "heap")) {
        unsigned f, l, t; h.heap(&f, &l, &t);
        add("free", int(f)); add("min_ever_free", int(l)); add("total", int(t));
        return answer(200);
    }
    if (!strcmp(cmd, "debugreg") && q.method == REST_GET) {
        const uint8_t v = h.debug_reg();
        const char t[3] = { "0123456789ABCDEF"[v >> 4], "0123456789ABCDEF"[v & 15], 0 };
        add("value", t);
        return answer(200);
    }
    if (!strcmp(cmd, "measure")) { error("The current FPGA build does not support timing measurement of the cartridge bus."); return answer(501); }
    return result(REST_CANNOT);
}

bool Rest::read_mem()
{
    unsigned at; int n = 256;
    if (!hex16(param("address"), &at)) { error("Invalid address"); return answer(400); }
    if (const char *l = param("length")) if (!number(l, &n) || n < 1 || n > 65536) { error("Invalid length"); return answer(400); }
    if (at + unsigned(n) > 65536) { error("Memory read exceeds location $FFFF"); return answer(400); }
    if (const RestResult r = h.read_mem(uint16_t(at), a.out, unsigned(n))) { a.len = 0; open(); return result(r); }
    return binary(unsigned(n));
}

bool Rest::write_mem()
{
    unsigned at; static uint8_t data[128];
    const uint8_t *d = q.part[0].data; unsigned n = q.part[0].len;
    if (!hex16(param("address"), &at)) { error("Invalid address"); return answer(400); }
    if (q.method == REST_PUT) {
        const char *t = param("data"); const unsigned l = unsigned(strlen(t));
        if (l > 256) { error("Maximum length of 128 bytes exceeded. Consider using POST method with attachment."); return answer(400); }
        for (unsigned i = 0; i < l; i++) if (hexdigit(t[i]) < 0) { const char c[2] = { t[i], 0 }; error("Invalid char '%s' at position %d.", c, "", int(i)); return answer(400); }
        n = l / 2;
        for (unsigned i = 0; i < n; i++) data[i] = uint8_t(hexdigit(t[2 * i]) * 16 + hexdigit(t[2 * i + 1]));
        d = data;
    }
    if (!n) { error("Use this API call to write at least one byte!"); return answer(400); }
    if (n > 65536 || at + n > 65536) { error("Memory write exceeds location $FFFF"); return answer(400); }
    const RestResult r = h.write_mem(uint16_t(at), d, n);
    if (r == REST_OK) {
        char t[10]; const unsigned e = at + n - 1;
        for (int i = 0; i < 4; i++) { t[i] = "0123456789abcdef"[at >> (12 - 4 * i) & 15]; t[5 + i] = "0123456789abcdef"[e >> (12 - 4 * i) & 15]; }
        t[4] = '-'; t[9] = 0;
        add("address", t);
    }
    return result(r);
}

/* ---------------- files ---------------- */
bool Rest::files(const char *cmd)
{
    static char p[300]; static RestFile f;
    const bool known = volume_path(full, p, sizeof p);
    if (!strcmp(cmd, "info")) {
        const int r = known ? h.stat(p, &f) : 2;
        if (r) { error(r == 1 ? "FILE DOESN'T EXIST" : "PATH DOESN'T EXIST"); return answer(404); }
        char e[8]; copy(e, ext_of(f.name), sizeof e); for (char &c : e) c = up(c);
        begin("files");
        add("path", full); add("filename", f.name); add("size", f.size > 0x7fffffff ? 0x7fffffff : int(f.size)); add("extension", f.folder ? "" : e);
        close();
        return answer(200);
    }
    const bool d64 = !strcmp(cmd, "create_d64"), d81 = !strcmp(cmd, "create_d81");
    if (!d64 && !d81) return result(REST_CANNOT);
    int tracks = 35;
    if (const char *t = param("tracks")) if (!number(t, &tracks)) tracks = 0;
    char name[64]; const char *n = param("diskname");
    copy(name, n ? n : base_of(full), sizeof name);
    if (!n) { char *e = const_cast<char *>(ext_of(name)); if (*e) e[-1] = 0; }
    add("path", full);
    if (d64) add("tracks", tracks);
    add("diskname", name);
    if (d64 && (tracks < 35 || tracks > 41)) { error("Track count should be between 35 and 41."); return answer(400); }
    if (!known || !h.may_change(p)) { error("ACCESS DENIED"); return answer(500); }
    if (!h.stat(p, &f)) { error("FILE EXISTS"); return answer(500); }
    static uint8_t img[819200];
    memset(img, 0, sizeof img);
    unsigned size = h.blank(d81, name, img);
    if (d64) size = (17u * unsigned(tracks - 35) + 683) * 256;
    if (!h.write(p, img, size)) { error("The file cannot be written."); return answer(500); }
    add("bytes_written", int(size));
    return answer(200);
}

/* ---------------- JSON that comes in ---------------- */
enum JType : uint8_t { J_OBJECT, J_LIST, J_STRING, J_NUMBER, J_BOOL, J_NULL };
struct JNode { JType type; uint16_t next, child; const char *text; };   /* 0: none. Members: name, then its value as the name's child */
struct Json {
    enum { NODES = 1024 };
    JNode n[NODES]; unsigned used; char *p, *end; int bad;
    char words[16384]; unsigned at;              /* numbers and true, false, null */
    void space() { while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++; }
    uint16_t fail(int e) { if (!bad) bad = e; return 0; }
    uint16_t node(JType t, const char *text) { if (used >= NODES) return fail(-1); n[used] = { t, 0, 0, text }; return uint16_t(used++); }
    uint16_t string()
    {
        char *o = ++p; const char *const s = o;
        while (p < end && *p != '"') {
            if (*p != '\\') { *o++ = *p++; continue; }
            if (++p >= end) break;
            const char c = *p++;
            if (c == 'u') {
                unsigned u = 0;
                for (int i = 0; i < 4; i++, p++) { if (p >= end) return fail(-3); if (hexdigit(*p) < 0) return fail(-2); u = u * 16 + unsigned(hexdigit(*p)); }
                *o++ = u && u < 128 ? char(u) : '?';
            }
            else if (c == 'n') *o++ = '\n'; else if (c == 't') *o++ = '\t'; else if (c == 'r') *o++ = '\r';
            else if (c == '"' || c == '\\' || c == '/') *o++ = c;
            else return fail(-2);
        }
        if (p >= end) return fail(-3);
        p++; *o = 0;
        return node(J_STRING, s);
    }
    uint16_t value(unsigned level = 0)
    {
        space();
        if (p >= end) return fail(-3);
        if (level > 8) return fail(-1);
        if (*p == '"') return string();
        if (*p == '{' || *p == '[') {
            const bool obj = *p++ == '{'; const char e = obj ? '}' : ']';
            const uint16_t me = node(obj ? J_OBJECT : J_LIST, "");
            uint16_t last = 0;
            space();
            if (p < end && *p == e) { p++; return me; }
            for (;;) {
                space();
                if (p >= end) return fail(-3);
                uint16_t x;
                if (obj) {
                    if (*p != '"') return fail(-2);
                    x = string(); if (bad) return 0;
                    space(); if (p >= end) return fail(-3);
                    if (*p++ != ':') return fail(-2);
                    n[x].child = value(level + 1);
                } else x = value(level + 1);
                if (bad) return 0;
                if (last) n[last].next = x; else n[me].child = x;
                last = x;
                space();
                if (p >= end) return fail(-3);
                const char c = *p++;
                if (c == e) return me;
                if (c != ',') return fail(-2);
            }
        }
        /* a number or a word: ends where a separator is, which is remembered */
        const char *const s = p;
        while (p < end && !strchr(",]} \t\r\n", *p)) p++;
        const unsigned l = unsigned(p - s);
        if (l > 32) return fail(-2);
        if (at + l + 1 > sizeof words) return fail(-1);
        char *w = words + at; at += l + 1;
        memcpy(w, s, l); w[l] = 0;
        int v;
        if (!strcmp(w, "true") || !strcmp(w, "false")) return node(J_BOOL, w);
        if (!strcmp(w, "null")) return node(J_NULL, w);
        if (!number(w, &v)) return fail(-2);
        return node(J_NUMBER, w);
    }
    /* The first value's number; look at bad first. Changes the text. */
    uint16_t parse(char *t, unsigned len)
    {
        used = 1; bad = 0; at = 0; p = t; end = t + len;
        const uint16_t r = value();
        space();
        if (!bad && p < end && *p) fail(-2);
        return r;
    }
    uint16_t get(uint16_t obj, const char *name) const { for (uint16_t i = n[obj].child; i; i = n[i].next) if (!strcmp(n[i].text, name)) return n[i].child; return 0; }
};
static Json js;
static char js_text[32769];

/* ---------------- keyboard and joysticks ---------------- */
static const char *const key_names[64] = {      /* the matrix: column * 8 + row */
    "inst_del", "return", "cursor_left_right", "f7", "f1", "f3", "f5", "cursor_up_down",
    "3", "w", "a", "4", "z", "s", "e", "left_shift", "5", "r", "d", "6", "c", "f", "t", "x",
    "7", "y", "g", "8", "b", "h", "u", "v", "9", "i", "j", "0", "m", "k", "o", "n",
    "plus", "p", "l", "minus", "period", "colon", "at", "comma", "pound", "star", "semicolon", "clr_home", "right_shift", "equals", "arrow_up", "slash",
    "1", "arrow_left", "ctrl", "2", "space", "commodore", "q", "run_stop" };
static const char *const joy_names[7] = { "up", "down", "left", "right", "fire", "fire2", "fire3" };
static uint64_t held_keys;           /* by calls, until they are released */
static unsigned held_joy[2];

struct Event { int kind, port, how; uint64_t keys; unsigned joy; bool restore; };
enum { EV_KEYS, EV_JOY, EV_RELEASE };
enum { HOW_PRESS, HOW_RELEASE, HOW_TAP };

/* One event of the list; false and the reason. */
static bool event_of(uint16_t o, Event *e, Rest &r)
{
    const auto no = [&](const char *t, const char *s = "") { r.error(t, s); return false; };
    const auto preview = [](const char *t) { static char b[33]; copy(b, t, sizeof b); return b; };
    *e = Event();
    if (js.n[o].type != J_OBJECT) return no("Each event must be an object.");
    const uint16_t kind = js.get(o, "kind"), how = js.get(o, "transition"), port = js.get(o, "port"), in = js.get(o, "inputs");
    if (!kind) return no("`%s` is required.", "kind");
    if (js.n[kind].type != J_STRING) return no("`%s` must be a string.", "kind");
    const char *k = js.n[kind].text;
    e->kind = !strcmp(k, "keyboard") ? EV_KEYS : !strcmp(k, "joystick") ? EV_JOY : !strcmp(k, "release_all") ? EV_RELEASE : -1;
    if (e->kind < 0) return no("`kind` must be one of `keyboard`, `joystick`, or `release_all`.");
    if (e->kind == EV_RELEASE) return js.n[js.n[o].child].next ? no("`release_all` events may only contain `kind`.") : true;
    for (uint16_t i = js.n[o].child; i; i = js.n[i].next) {
        const char *t = js.n[i].text;
        if (strcmp(t, "kind") && strcmp(t, "inputs") && strcmp(t, "transition") && strcmp(t, "port")) return no("Unknown field `%s`.", preview(t));
    }
    if (e->kind == EV_KEYS && port) return no("`port` is not allowed for keyboard events.");
    if (!how) return no("`%s` is required.", "transition");
    if (js.n[how].type != J_STRING) return no("`%s` must be a string.", "transition");
    const char *t = js.n[how].text;
    e->how = !strcmp(t, "press") ? HOW_PRESS : !strcmp(t, "release") ? HOW_RELEASE : !strcmp(t, "tap") ? HOW_TAP : -1;
    if (e->how < 0) return no("`transition` must be one of `press`, `release`, or `tap`.");
    if (e->kind == EV_JOY) {
        if (!port) return no("`port` is required.");
        if (js.n[port].type != J_NUMBER) return no("`port` must be an integer.");
        if (!number(js.n[port].text, &e->port) || (e->port != 1 && e->port != 2)) return no("`port` must be 1 or 2.");
    }
    if (!in) return no("`inputs` is required.");
    if (js.n[in].type != J_LIST) return no("`inputs` must be an array.");
    unsigned count = 0;
    for (uint16_t i = js.n[in].child; i; i = js.n[i].next) count++;
    if (!count || count > (e->kind == EV_KEYS ? 8u : 7u)) return no(e->kind == EV_KEYS ? "`inputs` must contain 1..8 entries." : "`inputs` must contain 1..7 entries.");
    for (uint16_t i = js.n[in].child; i; i = js.n[i].next) {
        if (js.n[i].type != J_STRING) return no(e->kind == EV_KEYS ? "Keyboard inputs must be strings." : "Joystick inputs must be strings.");
        const char *w = js.n[i].text; bool twice = false; int f = -1;
        if (e->kind == EV_KEYS) {
            for (int x = 0; x < 64; x++) if (!strcmp(w, key_names[x])) f = x;
            if (!strcmp(w, "restore")) { f = 64; twice = e->restore; e->restore = true; }
            else if (f >= 0) { twice = e->keys >> f & 1; e->keys |= 1ull << f; }
        } else {
            for (int x = 0; x < 7; x++) if (!strcmp(w, joy_names[x])) f = x;
            if (f >= 0) { twice = e->joy >> f & 1; e->joy |= 1u << f; }
        }
        if (f < 0) return no(e->kind == EV_KEYS ? "`%s` is not a valid keyboard input." : "`%s` is not a valid joystick input.", preview(w));
        if (twice) return no("`%s` appears more than once in `inputs`.", preview(w));
    }
    if (e->restore && e->how != HOW_TAP) return no("`restore` is only valid with transition `tap`.");
    return true;
}

bool Rest::input()
{
    uint64_t tapped = 0; bool restore = false;
    if (q.method == REST_POST) {
        if (!same(q.content_type, "application/json")) { error("Content type should be 'application/json'."); return answer(400); }
        const unsigned len = q.part[0].len;
        if (len > 4096) { error("JSON body is too large."); return answer(400); }
        memcpy(js_text, q.part[0].data, len);
        const uint16_t root = js.parse(js_text, len);
        if (js.bad) { error("JSON could not be parsed. Error: %d", "", "", js.bad); return answer(400); }
        static Event ev[64]; unsigned n = 0;
        if (js.n[root].type != J_OBJECT) { error("Root must be an object."); return answer(400); }
        for (uint16_t i = js.n[root].child; i; i = js.n[i].next) if (strcmp(js.n[i].text, "events")) { char b[33]; copy(b, js.n[i].text, sizeof b); error("Unknown field `%s`.", b); return answer(400); }
        const uint16_t l = js.get(root, "events");
        if (!l) { error("`events` is required."); return answer(400); }
        if (js.n[l].type != J_LIST) { error("`events` must be an array."); return answer(400); }
        unsigned count = 0;
        for (uint16_t i = js.n[l].child; i; i = js.n[i].next) count++;
        if (!count || count > 64) { error("`events` must contain 1..64 entries."); return answer(400); }
        for (uint16_t i = js.n[l].child; i; i = js.n[i].next) if (!event_of(i, &ev[n++], *this)) return answer(400);

        /* All of them are right: now one after the other. */
        for (unsigned i = 0; i < n; i++) {
            const Event &e = ev[i]; const int j = e.port - 1;
            if (e.kind == EV_RELEASE) { held_keys = tapped = 0; held_joy[0] = held_joy[1] = 0; restore = false; }
            else if (e.kind == EV_KEYS) held_keys = e.how == HOW_RELEASE ? held_keys & ~e.keys : held_keys | e.keys;
            else held_joy[j] = e.how == HOW_RELEASE ? held_joy[j] & ~e.joy : held_joy[j] | e.joy;
            h.hold(held_keys, held_joy[0], held_joy[1]);
            if (e.kind == EV_RELEASE || e.how != HOW_TAP) continue;
            if (e.restore) { h.restore_key(); restore = true; }
            tapped |= e.keys;
            h.sleep(60);
            held_keys &= ~e.keys;
            if (e.kind == EV_JOY) held_joy[j] &= ~e.joy;
            h.hold(held_keys, held_joy[0], held_joy[1]);
            h.sleep(40);
        }
    }
    RestInput now; h.input(&now);
    now.keys |= tapped;
    begin("keyboard"); list("inputs");
    for (int i = 0; i < 64; i++) if (now.keys >> i & 1) item(key_names[i]);
    if (restore) item("restore");
    end_list(); close();
    list("joysticks");
    for (int j = 0; j < 2; j++) {
        item(); open(); add("port", j + 1);
        list("inputs");
        for (int i = 0; i < 7; i++) if (now.joy[j] >> i & 1) item(joy_names[i]);
        end_list(); close();
        item_first = false;
    }
    end_list();
    begin("mouse"); flag("attached", now.mouse); list("inputs");
    static const char *const b[] = { "left", "right", "middle" };
    for (int i = 0; i < 3; i++) if (now.buttons >> i & 1) item(b[i]);
    end_list(); add("pending", 0); close();
    return answer(200);
}

/* ---------------- settings ----------------
   The ones that a .cfg file has go through cfgfile.cpp both ways, so they
   mean the same in a file, here and on the Ultimate. */
static const char *const cats[] = { "Audio Mixer", "UltiSID Configuration", "SID Addressing", "U64 Specific Settings", "C64 and Cartridge Settings", "Drive A Settings", "Drive B Settings" };
enum { CATS = 7, DRIVE_A = 5 };
static const char *const en_dis[] = { "Disabled", "Enabled" };
static const char *const turbo_names[] = { "Off", "Manual", "U64 Turbo Registers", "TurboEnable Bit", "C64U Turbo Registers" };
static const char *const mhz_names[] = { " 1", " 2", " 3", " 4", " 5", " 6", " 8", "10", "12", "14", "16", "20", "24", "32", "40", "48", "64" };
static const char *const reu_sizes[] = { "128 KB", "256 KB", "512 KB", "1 MB", "2 MB", "4 MB", "8 MB", "16 MB" };
static const char *const drive_vol[] = { "OFF", "-18 dB", "-12 dB", "-6 dB" };
static const char *const curves[] = { "8580 Lo", "6581" };
static const char *const at_d400[] = { "$D400" };
struct Item { int cat; const char *name; const char *const *values; int count; };     /* no values: a number 8-11 */
static const Item items[] = {
    { 0, "Vol UltiSid 1", sid_vol_names, SID_VOLS }, { 0, "Vol UltiSid 2", sid_vol_names, SID_VOLS }, { 0, "Vol Drive 1", drive_vol, 4 },
    { 0, "Pan UltiSID 1", sid_pan_names, 11 }, { 0, "Pan UltiSID 2", sid_pan_names, 11 },
    { 1, "UltiSID 1 Filter Curve", curves, 2 }, { 1, "UltiSID 2 Filter Curve", curves, 2 },
    { 2, "UltiSID 1 Address", at_d400, 1 }, { 2, "UltiSID 2 Address", nullptr, 48 }, { 2, "UltiSID Range Split", sid_split_names, 8 }, { 2, "Auto Address Mirroring", en_dis, 2 },
    { 3, "Turbo Control", turbo_names, 5 }, { 3, "CPU Speed", mhz_names, 17 }, { 3, "Badline Timing", en_dis, 2 },
    { 4, "RAM Expansion Unit", en_dis, 2 }, { 4, "REU Size", reu_sizes, 8 }, { 4, "Map Ultimate Audio $DF20-DFFF", en_dis, 2 }, { 4, "Command Interface", en_dis, 2 },
    { 5, "Drive", en_dis, 2 }, { 5, "Drive Bus ID", nullptr, 0 }, { 6, "Drive", en_dis, 2 }, { 6, "Drive Bus ID", nullptr, 0 },
};
static int reu_want = 2048;                      /* the size for when the REU is switched on */

static const char *choice(const Item &it, int i)
{
    static char t[6];
    if (it.values) return i || it.values != sid_vol_names ? it.values[i] : "OFF";
    if (!i) return "Unmapped";                   /* $D420-$D7E0, $DE00-$DFE0 */
    const unsigned v = i < 32 ? 0xd400u + unsigned(i) * 32 : 0xde00u + unsigned(i - 32) * 32;
    t[0] = '$'; for (int k = 0; k < 4; k++) t[1 + k] = "0123456789ABCDEF"[v >> (12 - 4 * k) & 15];
    t[5] = 0;
    return t;
}
/* What it is in s, as text. */
static void value_of(const Item &it, const UceSettings &s, char out[40])
{
    out[0] = 0;
    if (it.cat >= DRIVE_A) {
        const bool b = it.cat > DRIVE_A;
        if (!it.values) Rest::digits(b ? s.drive2_number : s.drive_number, out);
        else copy(out, en_dis[b ? s.drive2 && s.drive_emulated : s.drive_emulated != 0], 40);
        return;
    }
    if (it.values == turbo_names) { copy(out, turbo_names[s.turbo_mode >= 0 && s.turbo_mode < 5 ? s.turbo_mode : 0], 40); return; }
    static char t[2048];
    cfg_save(&s, t, sizeof t);
    const unsigned n = unsigned(strlen(it.name));
    for (const char *p = t; *p; ) {
        if (!strncmp(p, it.name, n) && p[n] == '=') { unsigned i = 0; for (p += n + 1; *p && *p != '\n' && i < 39; ) out[i++] = *p++; out[i] = 0; break; }
        while (*p && *p != '\n') p++;
        if (*p) p++;
    }
    if (!out[0] && it.values == reu_sizes) for (int i = 0; i < 8; i++) if (reu_want == 128 << i) copy(out, reu_sizes[i], 40);
}
/* Text to a setting. */
static bool set_value(const Item &it, UceSettings *s, const char *v)
{
    if (it.cat >= DRIVE_A) {
        const bool b = it.cat > DRIVE_A; int x;
        if (!it.values) {
            if (!number(v, &x) || x < 8 || x > 11) return false;
            int &mine = b ? s->drive2_number : s->drive_number, &other = b ? s->drive_number : s->drive2_number;
            if (other == x) other = mine;        /* as in the menu: they change places */
            mine = x;
            return true;
        }
        for (x = 0; x < 2 && !same(v, en_dis[x]); ) x++;
        if (x == 2) return false;
        if (b) { s->drive2 = x; if (x) s->drive_emulated = 1; } else s->drive_emulated = x;
        return true;
    }
    char now[40];
    value_of(it, *s, now);
    if (same(v, now)) return true;
    if (it.values == at_d400) return false;      /* SID 1 is the copy of the real one */
    static char t[300]; static CfgReport rep;
    const char *const all[] = { "[", cats[it.cat], "]\n", it.name, "=", v, "\n" };
    if (strlen(v) > 60) return false;
    t[0] = 0; for (const char *p : all) strcat(t, p);
    if (it.values == en_dis && it.cat == 4 && same(it.name, "RAM Expansion Unit") && !s->reu_kb)
        for (int i = 0; i < 8; i++) if (reu_want == 128 << i) { strcat(t, "REU Size="); strcat(t, reu_sizes[i]); strcat(t, "\n"); }
    if (it.values == reu_sizes) {
        int i = 0;
        const char *w = v; while (*w == ' ') w++;
        while (i < 8 && !same(w, reu_sizes[i])) i++;
        if (i == 8) return false;
        reu_want = 128 << i;
    }
    if (!cfg_load(t, unsigned(strlen(t)), s, &rep) || !rep.used || rep.bad) return false;
    if (s->reu_kb) reu_want = s->reu_kb;
    return true;
}

bool Rest::get_configs()
{
    if (depth < 2) {
        list("categories"); for (const char *c : cats) item(c); end_list();
        return answer(200);
    }
    static UceSettings def; uce_settings_default(&def);
    const UceSettings &s = h.settings();
    bool found = false; char v[40];
    for (int c = 0; c < CATS; c++) {
        if (!match(path[1], cats[c])) continue;
        found = true;
        begin(cats[c]);
        for (const Item &it : items) {
            if (it.cat != c || (depth > 2 && !match(path[2], it.name))) continue;
            const bool num = !it.values && !it.count; int x = 0;
            value_of(it, s, v);
            if (num) number(v, &x);
            if (depth < 3) { if (num) add(it.name, x); else add(it.name, v); continue; }
            begin(it.name);
            if (num) { add("current", x); add("min", 8); add("max", 11); add("format", "%d"); }
            else {
                add("current", v);
                list("values"); for (int i = 0; i < it.count; i++) item(choice(it, i)); end_list();
            }
            value_of(it, def, v);
            if (num) { number(v, &x); add("default", x); } else add("default", v);
            close();
        }
        close();
    }
    if (!found) { a.len = 0; open(); error("No configuration category matches '%s'.", path[1]); return answer(404); }
    return answer(200);
}

bool Rest::put_config()
{
    const char *v = param("value"), *const given = depth > 1 ? full : "";
    if (v && depth != 3) { error("When using the 'value' argument, the path should have two elements; the config category and the config item name. Given: '%s'", given); return answer(400); }
    if (!v && depth != 4) { error("When not using the 'value' argument, the path should have three elements; the config category and the config item name, followed by the setting. Given: '%s'", given); return answer(400); }
    if (!v) v = path[3];
    static UceSettings n; n = h.settings();
    bool cat = false, done = false;
    for (int c = 0; c < CATS; c++) {
        if (!match(path[1], cats[c])) continue;
        cat = true;
        for (const Item &it : items) {
            if (it.cat != c || !match(path[2], it.name)) continue;
            done = true;
            if (set_value(it, &n, v)) continue;
            int x;
            if (it.values || it.count) error("Value '%s' is not a valid choice for item %s", v, it.name);
            else if (number(v, &x)) error("Value %d is outside of the allowable range (%d-%d)", "", "", x, 8, 11);
            else error("Value '%s' is not a valid choice for item %s", v, it.name);
        }
        if (!done) { error("Item '%s' not found in this configuration category [%s].", path[2], cats[c]); return answer(404); }
    }
    if (!cat) { error("There is no config category that matches '%s'", path[1]); return answer(404); }
    if (err_len) return answer(400);
    return result(h.apply(n));
}

bool Rest::post_configs()
{
    if (!same(q.content_type, "application/json")) { error("Content type should be 'application/json'."); return answer(400); }
    const unsigned len = q.part[0].len;
    if (len > 32768) { error("Could not buffer attachment."); return answer(500); }
    memcpy(js_text, q.part[0].data, len);
    const uint16_t root = js.parse(js_text, len);
    if (js.bad) { error("JSON content could not be parsed. Error: %d", "", "", js.bad); return answer(400); }
    if (js.n[root].type != J_OBJECT) { error("Root is not an object."); return answer(400); }
    static UceSettings n; n = h.settings();
    for (uint16_t c = js.n[root].child; c; c = js.n[c].next) {
        const uint16_t o = js.n[c].child; int k = 0;
        while (k < CATS && strcmp(cats[k], js.n[c].text)) k++;
        if (k == CATS) { error("'%s' is not a valid configuration category name.", js.n[c].text); continue; }
        if (js.n[o].type != J_OBJECT) { error("Element '%s' should be an object.", js.n[c].text); continue; }
        for (uint16_t i = js.n[o].child; i; i = js.n[i].next) {
            const Item *it = nullptr; const char *name = js.n[i].text; const JNode &v = js.n[js.n[i].child];
            for (const Item &x : items) if (x.cat == k && !strcmp(x.name, name)) it = &x;
            if (!it) error("'%s' is not a valid item name in category '%s'.", name, cats[k]);
            else if (v.type == J_BOOL) error("Value given for '%s' cannot be of type boolean.", name);
            else if (v.type != J_STRING && v.type != J_NUMBER) error("Value given for '%s' should be a literal.", name);
            else if (!set_value(*it, &n, v.text)) {
                int x;
                if (!it->values && !it->count && number(v.text, &x)) error("Value %d is outside of the allowable range (%d-%d)", "", "", x, 8, 11);
                else error("Value '%s' is not a valid choice for item %s", v.text, name);
            }
        }
    }
    const bool bad = err_len != 0;
    const RestResult r = h.apply(n);                 /* the right ones work, as on the Ultimate */
    return r ? result(r) : answer(bad ? 400 : 200);
}

/* load_from_flash, save_to_flash, reset_to_default */
bool Rest::store(const char *cmd)
{
    if (depth > 2) { error("Path depth exceeds 1."); return answer(400); }
    const bool save = cmd[0] == 's', load = cmd[0] == 'l';
    static UceSettings from, n;
    if (save) {
        /* All settings are in one file. */
        if (!h.save_settings()) { error("The settings cannot be written to the SD card."); return answer(500); }
    } else {
        if (!load) uce_settings_default(&from);
        else if (!h.stored_settings(&from)) { error("There are no settings on the SD card."); return answer(500); }
        n = h.settings();
        char v[40];
        for (const Item &it : items) if (depth < 2 || match(path[1], cats[it.cat])) { value_of(it, from, v); set_value(it, &n, v); }
        if (const RestResult r = h.apply(n)) return result(r);
    }
    if (depth == 2 || save) {
        list(save ? "written" : load ? "loaded" : "reset");
        for (const char *c : cats) if (depth < 2 || match(path[1], c)) item(c);
        end_list();
    }
    return answer(200);
}

bool rest_handle(RestHost &h, const RestRequest &q, RestAnswer &a)
{
    /* One call at a time: they share the memory above, and a list of key
       presses takes a while. */
    static bool busy;
    a.type = "application/json"; a.len = 0; a.header[0] = 0;
    for (unsigned i = 0; busy; i++) {
        if (i > 3000) { static const char t[] = "{ \n  \"errors\" : [ \"Could not obtain lock of subsystem\" ]\n}"; a.len = sizeof t - 1; memcpy(a.out, t, a.len); a.status = 423; return true; }
        h.sleep(5);
    }
    busy = true;
    Rest *r = new Rest(h, q, a);
    const bool found = r->parse();
    delete r;
    busy = false;
    return found;
}
