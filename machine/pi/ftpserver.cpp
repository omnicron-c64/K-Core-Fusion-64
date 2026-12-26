/* SPDX-License-Identifier: GPL-2.0-or-later
 * See ftpserver.h. Written for this project from RFC 959, 2428 and 3659. */
#include "ftpserver.h"
#ifdef UCE_HOST
#include <string.h>
#else
#include <circle/util.h>
#endif

enum { IDLE_MS = 600000, LOGIN_MS = 60000, STUCK_MS = 120000, CONNECT_MS = 20000, KEEP_UNSENT = 65536 };
static char low(char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; }
static bool same(const char *a, const char *b) { for (; low(*a) == low(*b); a++, b++) if (!*a) return true; return false; }
static bool put(char *d, unsigned max, const char *s)       /* appends; false: does not fit */
{
    unsigned n = unsigned(strlen(d));
    for (; *s && n + 1 < max; s++) d[n++] = *s;
    d[n] = 0;
    return !*s;
}
static void num(char *d, unsigned max, uint64_t v, unsigned digits = 1)
{
    char t[24]; unsigned n = sizeof t;
    t[--n] = 0;
    do { t[--n] = char('0' + v % 10); v /= 10; } while (v || sizeof t - 1 - n < digits);
    put(d, max, t + n);
}
static bool get_num(const char *&p, uint64_t *v)
{
    if (*p < '0' || *p > '9') return false;
    for (*v = 0; *p >= '0' && *p <= '9'; p++) { if (*v > 1000000000000000ull) return false; *v = *v * 10 + unsigned(*p - '0'); }
    return true;
}
static bool wild(const char *p, const char *s)               /* * and ? */
{
    const char *star = nullptr, *back = nullptr;
    while (*s) {
        if (*p == '*') { star = ++p; back = s; }
        else if (*p == '?' || low(*p) == low(*s)) { p++; s++; }
        else if (star) { p = star; s = ++back; }
        else return false;
    }
    while (*p == '*') p++;
    return !*p;
}
/* In the same time for every wrong password. */
static bool right(const char *want, const char *got)
{
    unsigned bad = unsigned(strlen(want) ^ strlen(got));
    for (unsigned i = 0, g = 0; want[i]; i++) { bad |= uint8_t(want[i] ^ got[g]); if (got[g]) g++; }
    return !bad;
}

/* ---------------- commands ---------------- */
void FtpServer::say(S &s, const char *a, const char *b, const char *c)
{
    char t[FTPD_PATH + 200] = "";
    put(t, sizeof t - 2, a); put(t, sizeof t - 2, b); put(t, sizeof t - 2, c);
    put(t, sizeof t, "\r\n");
    net.send(ctl(s), reinterpret_cast<const uint8_t *>(t), unsigned(strlen(t)));
}
/* The next command into s.line. */
bool FtpServer::line(S &s)
{
    for (;;) {
        while (s.rx_at < s.rx_n) {
            const uint8_t c = s.rx[s.rx_at++];
            if (c == '\n') {
                while (s.len && s.line[s.len - 1] == '\r') s.len--;
                s.line[s.len] = 0; s.len = 0;
                if (s.longer) { s.longer = false; say(s, "500 This line is too long."); continue; }
                s.last = net.millis();
                return true;
            }
            /* What Telnet has for "interrupt" can come before ABOR. */
            if (c == 0xff || (c >= 0xf0 && !s.len)) continue;
            if (s.len + 1 < sizeof s.line) s.line[s.len++] = c ? char(c) : ' '; else s.longer = true;
        }
        const int n = net.recv(ctl(s), s.rx, sizeof s.rx);
        if (n < 0) { s.quit = true; s.hold = false; if (s.job) no_data(s); return false; }
        s.rx_at = 0; s.rx_n = unsigned(n);
        if (!n) return false;
    }
}
/* arg, from the current folder, as "/SD/games". false: no such name can be. */
bool FtpServer::resolve(const S &s, const char *arg, char *out)
{
    out[0] = 0;
    if (*arg != '/' && s.cwd[1]) put(out, FTPD_PATH + 2, s.cwd);
    for (const char *p = arg; *p; ) {
        while (*p == '/') p++;
        const char *e = p;
        while (*e && *e != '/') { if (*e == '\\' || *e == ':' || uint8_t(*e) < 32) return false; e++; }
        const unsigned l = unsigned(e - p);
        if (l == 2 && p[0] == '.' && p[1] == '.') { unsigned n = unsigned(strlen(out)); while (n && out[--n] != '/') { } out[n] = 0; }
        else if (l && !(l == 1 && *p == '.')) {
            if (e[-1] == '.' || e[-1] == ' ') return false;       /* FatFs would take them for another name */
            const unsigned n = unsigned(strlen(out));
            if (n + 1 + l > FTPD_PATH) return false;
            out[n] = '/'; memcpy(out + n + 1, p, l); out[n + 1 + l] = 0;
        }
        p = e;
    }
    if (!out[0]) { out[0] = '/'; out[1] = 0; }
    return true;
}
/* "/sd/games" as "SD:/games". false: no such drive. */
bool FtpServer::local(const char *path, char *out)
{
    char d[16]; unsigned n = 0;
    const char *p = path + 1;
    while (p[n] && p[n] != '/') { if (n + 1 >= sizeof d) return false; d[n] = p[n]; n++; }
    d[n] = 0;
    for (unsigned i = 0; const char *name = files.drive(i); i++) {
        if (!same(name, d)) continue;
        const bool flash = same(name, "Flash");
        out[0] = 0;
        put(out, FTPD_PATH + 2, flash ? "SD:/flash" : name);
        if (!flash) { put(out, FTPD_PATH + 2, ":"); if (!p[n]) return put(out, FTPD_PATH + 2, "/"); }
        return put(out, FTPD_PATH + 2, p + n);
    }
    return false;
}
/* Somebody else is reading or writing it, or something in it. */
bool FtpServer::busy(const S &s, const char *path)
{
    const unsigned n = unsigned(strlen(path));
    for (const S &o : ses) {
        if (&o == &s || !o.used || (o.job != RETR && o.job != STOR)) continue;
        unsigned i = 0; while (i < n && low(o.path[i]) == low(path[i])) i++;
        if (i == n && (!o.path[n] || o.path[n] == '/')) return true;
    }
    return false;
}
static const char *const no_name = "550 There is no such file or folder.", *const not_here = "550 The RAD's own files are here. Use a folder.",
                 *const in_use = "450 This file is in use.";
void FtpServer::command(S &s)
{
    char v[8]; unsigned n = 0;
    const char *p = s.line;
    while (*p && *p != ' ' && n < 7) v[n++] = low(*p++);
    v[n] = 0;
    while (*p == ' ') p++;
    const char *const arg = p;
    const auto is = [&](const char *w) { return !strcmp(v, w); };
    const uint64_t rest = s.rest;
    s.rest = 0;
    char path[FTPD_PATH + 2], l[FTPD_PATH + 2];
    static FtpdEntry e;

    if (is("quit")) { say(s, "221 Goodbye."); s.quit = true; return; }
    if (is("user")) { s.in = false; say(s, "331 Password, please."); return; }
    if (is("pass")) {
        if (*password && !right(password, arg)) {
            s.slow = net.millis() + 1500;
            if (++s.wrong >= 5) s.quit = true;
            say(s, "530 Wrong password. It is in the RAD's menu: F2, Network."); return;
        }
        s.in = true; say(s, "230 Welcome."); return;
    }
    if (is("feat")) { say(s, "211-Features:\r\n EPRT\r\n EPSV\r\n MDTM\r\n MLST type*;size*;modify*;\r\n PASV\r\n REST STREAM\r\n SIZE\r\n TVFS\r\n UTF8\r\n211 End"); return; }
    if (is("noop") || is("allo")) { say(s, "200 OK"); return; }
    if (is("syst")) { say(s, "215 UNIX Type: L8"); return; }
    if (is("opts")) { say(s, same(arg, "utf8 on") || same(arg, "utf8") ? "200 Names are UTF-8." : low(*arg) == 'm' ? "200 type;size;modify;" : "501 Not known."); return; }
    if (is("auth") || is("adat") || is("pbsz") || is("prot")) { say(s, "502 No encryption here."); return; }
    if (!s.in) { say(s, "530 Log in first."); return; }

    if (is("type")) { say(s, low(*arg) == 'i' || low(*arg) == 'a' || low(*arg) == 'l' ? "200 OK, files are sent as they are." : "504 Not known."); return; }
    if (is("mode")) { say(s, low(*arg) == 's' ? "200 OK" : "504 Only S."); return; }
    if (is("stru")) { say(s, low(*arg) == 'f' ? "200 OK" : "504 Only F."); return; }
    if (is("help") || is("site")) { say(s, is("help") ? "214 K-Core Fusion 64: /SD, /Temp, /Flash, /USB0" : "502 Not known."); return; }
    if (is("stat")) { say(s, "211 All is well."); return; }
    if (is("abor")) { no_data(s); say(s, "226 Nothing to stop."); return; }
    if (is("pwd") || is("xpwd")) {
        char q[2 * FTPD_PATH + 8] = ""; unsigned o = 0;
        for (const char *c = s.cwd; *c; c++) { if (*c == '"') q[o++] = '"'; q[o++] = *c; }
        q[o] = 0;
        say(s, "257 \"", q, "\" is the folder."); return;
    }
    if (is("cwd") || is("xcwd") || is("cdup") || is("xcup")) {
        if (!resolve(s, v[2] == 'u' || v[1] == 'd' ? ".." : arg, path)) { say(s, no_name); return; }
        if (path[1] && (!local(path, l) || !files.stat(l, &e) || !e.folder)) { say(s, "550 This folder cannot be opened."); return; }
        strcpy(s.cwd, path); say(s, "250 OK"); return;
    }
    if (is("rest")) {
        const char *q = arg;
        if (!get_num(q, &s.rest)) { s.rest = 0; say(s, "501 A number, please."); return; }
        say(s, "350 The next transfer starts there."); return;
    }
    if (is("pasv") || is("epsv")) {
        if (is("epsv") && same(arg, "all")) { say(s, "200 OK"); return; }
        if (is("epsv") && *arg && *arg != '1') { say(s, "522 Only IPv4 (1)."); return; }
        no_data(s);
        uint16_t port = 0;
        for (int i = 0; i < 20 && !s.listening; i++) {
            port = uint16_t(FTPD_PORTS + next_port); next_port = uint16_t((next_port + 1) % 1000);
            s.listening = net.listen(1 + id(s), port);
        }
        if (!s.listening) { say(s, "421 No port is free."); return; }
        char t[64] = "";
        if (is("pasv")) {
            uint8_t ip[4]; net.own(ip);
            for (uint8_t b : ip) { num(t, sizeof t, b); put(t, sizeof t, ","); }
            num(t, sizeof t, port >> 8); put(t, sizeof t, ","); num(t, sizeof t, port & 255);
            say(s, "227 Entering Passive Mode (", t, ").");
        } else { num(t, sizeof t, port); say(s, "229 Entering Extended Passive Mode (|||", t, "|)"); }
        return;
    }
    if (is("port") || is("eprt")) {
        const char *q = arg; char ip[16] = ""; uint64_t w = 0, x = 0; bool ok = true;
        no_data(s);
        if (is("port")) {
            for (int i = 0; i < 4 && ok; i++) { ok = get_num(q, &w) && w < 256 && *q++ == ','; if (ok) { if (i) put(ip, sizeof ip, "."); num(ip, sizeof ip, w); } }
            ok = ok && get_num(q, &w) && w < 256 && *q++ == ',' && get_num(q, &x) && x < 256;
            w = w * 256 + x;
        } else {
            const char d = *q ? *q++ : 0;
            ok = d && *q == '1' && q[1] == d;
            for (q += ok ? 2 : 0, n = 0; ok && *q && *q != d && n < 15; ) { ip[n++] = *q++; ip[n] = 0; }
            ok = ok && *q++ == d && get_num(q, &w) && *q == d;
        }
        /* Only back to the one who asks: we are nobody's relay. */
        if (!ok || w < 1024 || w > 65535 || strcmp(ip, s.peer)) { say(s, "501 This address cannot be used. Try passive mode."); return; }
        strcpy(s.ip, ip); s.port = uint16_t(w); s.active = true;
        say(s, "200 OK"); return;
    }
    if (is("list")) { begin(s, LIST, arg); return; }
    if (is("nlst")) { begin(s, NLST, arg); return; }
    if (is("mlsd")) { begin(s, MLSD, arg); return; }
    if (is("retr")) { s.rest = rest; begin(s, RETR, arg); return; }
    if (is("stor")) { s.rest = rest; begin(s, STOR, arg); return; }
    if (is("appe")) { begin(s, STOR, arg, true); return; }

    /* The others are about one name. */
    const bool make = is("mkd") || is("xmkd"), to = is("rnto");
    if (!make && !to && !is("dele") && !is("rmd") && !is("xrmd") && !is("rnfr") && !is("size") && !is("mdtm") && !is("mlst")) { say(s, "502 Not known here."); return; }
    if (!resolve(s, arg, path) || !path[1]) { say(s, is("mlst") ? "250-Here\r\n type=dir; /\r\n250 End" : no_name); return; }
    if (!local(path, l)) { say(s, no_name); return; }
    const bool there = files.stat(l, &e);
    if (make) {
        if (there) { say(s, "550 There is already something with this name."); return; }
        if (!files.may_change(l, true)) { say(s, not_here); return; }
        if (const char *why = files.make(l)) { say(s, "550 ", why); return; }
        say(s, "257 \"", path, "\" is there now."); return;
    }
    if (to) {
        if (!s.from[0]) { say(s, "503 RNFR first."); return; }
        char from[FTPD_PATH + 2]; strcpy(from, s.from); s.from[0] = 0;
        static FtpdEntry f;
        if (!files.stat(from, &f)) { say(s, no_name); return; }
        if (there && !same(from, l)) { say(s, "553 There is already something with this name."); return; }
        if (!files.may_change(l, f.folder)) { say(s, not_here); return; }
        if (busy(s, from)) { say(s, in_use); return; }
        const char *a = strchr(from, ':'), *b = strchr(l, ':');
        if (a - from != b - l || strncmp(from, l, unsigned(a - from))) { say(s, "553 It cannot be moved to another drive."); return; }
        if (const char *why = files.rename(from, l)) { say(s, "553 ", why); return; }
        say(s, "250 OK"); return;
    }
    if (!there) { say(s, no_name); return; }
    if (is("dele") || is("rmd") || is("xrmd") || is("rnfr")) {
        const char *in = strchr(l, ':');
        if (in && !in[2]) { say(s, "550 This is a drive."); return; }
        if (is("dele") && e.folder) { say(s, "550 This is a folder."); return; }
        if ((is("rmd") || is("xrmd")) && !e.folder) { say(s, "550 This is not a folder."); return; }
        if (!files.may_change(l, e.folder)) { say(s, not_here); return; }
        if (busy(s, l)) { say(s, in_use); return; }
        if (is("rnfr")) { strcpy(s.from, l); say(s, "350 And to?"); return; }
        if (const char *why = files.remove(l)) { say(s, "550 ", why); return; }
        say(s, "250 OK"); return;
    }
    if (!e.folder && !files.may_read(l)) { say(s, not_here); return; }
    char t[80] = "";
    const auto stamp = [&] { num(t, sizeof t, e.utc.year, 4); num(t, sizeof t, e.utc.month, 2); num(t, sizeof t, e.utc.day, 2); num(t, sizeof t, e.utc.hour, 2); num(t, sizeof t, e.utc.minute, 2); num(t, sizeof t, e.utc.second, 2); };
    if (is("mlst")) {
        put(t, sizeof t, e.folder ? "type=dir;" : "type=file;size=");
        if (!e.folder) { num(t, sizeof t, e.size); put(t, sizeof t, ";"); }
        put(t, sizeof t, "modify="); stamp(); put(t, sizeof t, "; ");
        say(s, "250-Here\r\n ", t, path); say(s, "250 End"); return;
    }
    if (e.folder) { say(s, "550 This is a folder."); return; }
    if (is("size")) num(t, sizeof t, e.size); else stamp();
    say(s, "213 ", t);
}

/* ---------------- data ---------------- */
/* Give up the data connection and what goes over it, half a file too. */
void FtpServer::no_data(S &s)
{
    if (s.job == RETR) files.read_close(id(s));
    else if (s.job == STOR) files.write_close(id(s), false);
    else if (s.job && s.path[0]) files.dir_close(id(s));
    if (s.listening) net.unlisten(1 + id(s));
    if (s.linked) net.close(dat(s));
    s.job = NONE; s.listening = s.active = s.linked = s.over = false; s.have = s.at = 0;
}
void FtpServer::finish(S &s, const char *why, int code)
{
    no_data(s);
    if (!why) { say(s, "226 Done."); return; }
    char t[8] = ""; num(t, sizeof t, unsigned(code)); put(t, sizeof t, " ");
    say(s, t, why);
}
void FtpServer::begin(S &s, Job j, const char *arg, bool append)
{
    char path[FTPD_PATH + 2]; static FtpdEntry e;
    const uint64_t at = s.rest;
    s.rest = 0; s.filter[0] = 0; s.path[0] = 0; s.drive = 0;
    const auto no = [&](const char *why, const char *more = "") { no_data(s); say(s, why, more); };
    if (!s.listening && !s.active) { say(s, "425 PASV or PORT first."); return; }
    if (j == LIST || j == NLST) while (*arg == '-') { while (*arg && *arg != ' ') arg++; while (*arg == ' ') arg++; }     /* "-la" */
    static char a[600]; a[0] = 0; put(a, sizeof a, arg);
    if ((j == LIST || j == NLST) && (strchr(a, '*') || strchr(a, '?'))) {
        char *f = a; for (char *q = a; *q; q++) if (*q == '/') f = q + 1;
        put(s.filter, sizeof s.filter, f); *f = 0;
    }
    if (!resolve(s, a, path)) { no(no_name); return; }
    const unsigned me = id(s);
    if (path[1]) {
        if (!local(path, s.path)) { s.path[0] = 0; no(no_name); return; }
        const bool there = files.stat(s.path, &e);
        const char *why = nullptr;
        if (j == STOR) {
            if (there && e.folder) { no("550 This is a folder."); return; }
            if (!files.may_change(s.path, false)) { no(not_here); return; }
            if (busy(s, s.path)) { no(in_use); return; }
            const bool fresh = !there || (!append && !at);
            if (!fresh && !append && at > e.size) { no("554 The file here is shorter."); return; }
            why = files.write_open(me, s.path, fresh, append ? e.size : at);
        } else if (!there) { no(no_name); return; }
        else if (j == RETR) {
            if (e.folder) { no("550 This is a folder."); return; }
            if (!files.may_read(s.path)) { no(not_here); return; }
            for (const S &o : ses) if (&o != &s && o.used && o.job == STOR && same(o.path, s.path)) { no(in_use); return; }
            if (at > e.size) { no("554 The file is shorter."); return; }
            why = files.read_open(me, s.path, at);
        } else if (e.folder) why = files.dir_open(me, s.path);
        else if (j == MLSD) { no("501 This is not a folder."); return; }
        else {
            /* One file: its line. */
            s.job = NONE; s.path[0] = 0; s.drive = ~0u; s.have = s.at = 0;
            s.job = j; entry(s, e);
        }
        if (why) { s.job = NONE; no("550 ", why); return; }
    } else if (j == RETR || j == STOR) { no("550 This is a folder."); return; }
    if (s.drive != ~0u) s.have = s.at = 0;
    s.job = j; s.over = false; s.moved = net.millis();
    if (s.active) { net.open(dat(s), s.ip, s.port); s.linked = true; }
    say(s, "150 Here it comes.");
}
bool FtpServer::entry(S &s, const FtpdEntry &e)
{
    char t[900] = "";
    const FtpdEntry::Time &m = s.job == MLSD ? e.utc : e.local;
    if (s.filter[0] && !wild(s.filter, e.name)) return true;
    if (s.job == MLSD) {
        put(t, sizeof t, e.folder ? "type=dir;" : "type=file;size=");
        if (!e.folder) { num(t, sizeof t, e.size); put(t, sizeof t, ";"); }
        if (m.year) {
            put(t, sizeof t, "modify=");
            num(t, sizeof t, m.year, 4); num(t, sizeof t, m.month, 2); num(t, sizeof t, m.day, 2);
            num(t, sizeof t, m.hour, 2); num(t, sizeof t, m.minute, 2); num(t, sizeof t, m.second, 2); put(t, sizeof t, ";");
        }
        put(t, sizeof t, " ");
    } else if (s.job == LIST) {
        static const char *const month[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
        char z[24] = ""; num(z, sizeof z, e.folder ? 0 : e.size);
        put(t, sizeof t, e.folder ? "drwxrwxrwx   1 c64      c64      " : "-rw-rw-rw-   1 c64      c64      ");
        for (unsigned i = unsigned(strlen(z)); i < 12; i++) put(t, sizeof t, " ");
        put(t, sizeof t, z); put(t, sizeof t, " ");
        put(t, sizeof t, month[m.month >= 1 && m.month <= 12 ? m.month - 1 : 0]); put(t, sizeof t, m.day < 10 ? "  " : " "); num(t, sizeof t, m.day ? m.day : 1);
        put(t, sizeof t, "  "); num(t, sizeof t, m.year ? m.year : 1980, 4); put(t, sizeof t, " ");
    }
    put(t, sizeof t, e.name); put(t, sizeof t, "\r\n");
    const unsigned n = unsigned(strlen(t));
    memcpy(s.buf + s.have, t, n); s.have += n;
    return true;
}
/* More for buf[], which is empty. false: that was all, or it failed (s.path
   is then gone). */
bool FtpServer::fill(S &s)
{
    s.have = s.at = 0;
    if (s.job == RETR) {
        const int n = files.read(id(s), s.buf, FTPD_CHUNK);
        if (n < 0) { finish(s, "This file cannot be read."); return false; }
        s.have = unsigned(n);
        return n > 0;
    }
    static FtpdEntry e;
    if (s.drive == ~0u) return false;
    for (int i = 0; i < 40 && s.have < FTPD_CHUNK; i++) {
        if (!s.path[0]) {
            const char *d = files.drive(s.drive);
            if (!d) { s.drive = ~0u; break; }
            s.drive++;
            memset(&e, 0, sizeof e); put(e.name, sizeof e.name, d); e.folder = true;
        } else {
            const int r = files.dir_next(id(s), &e);
            if (r < 0) { finish(s, "This folder cannot be read."); return false; }
            if (!r) { s.drive = ~0u; break; }
        }
        entry(s, e);
    }
    return true;
}
void FtpServer::transfer(S &s)
{
    const uint32_t now = net.millis();
    const unsigned h = dat(s);
    if (s.listening) {
        if (!net.accept(1 + id(s), h)) { if (now - s.moved > CONNECT_MS) finish(s, "Nobody came for the data.", 425); return; }
        char ip[16];
        if (!net.peer(h, ip) || strcmp(ip, s.peer)) { net.close(h); return; }        /* somebody else */
        net.unlisten(1 + id(s)); s.listening = false; s.linked = true; s.moved = now;
    }
    if (s.active) {
        const int st = net.state(h);
        if (st < 0) { finish(s, "Your computer does not take the connection. Try passive mode.", 425); return; }
        if (!st) { if (now - s.moved > CONNECT_MS) finish(s, "Your computer does not answer. Try passive mode.", 425); return; }
        s.active = false; s.moved = now;
    }
    if (s.job == STOR) {
        int n = 0;
        while (s.have < FTPD_CHUNK && (n = net.recv(h, s.buf + s.have, sizeof s.buf - s.have)) > 0) s.have += unsigned(n);
        if (n == -2) { finish(s, "The connection broke off.", 426); return; }
        if (s.have >= FTPD_CHUNK || (n < 0 && s.have)) {
            const char *why = files.write(id(s), s.buf, s.have);
            s.have = 0; s.moved = now;
            if (why) { finish(s, why, 452); return; }
        }
        if (n < 0) {
            s.job = NONE;                             /* the file is no longer open, whatever comes */
            const char *why = files.write_close(id(s), true);
            finish(s, why, 452);
            return;
        }
    } else {
        for (int i = 0; i < 4 && !s.over; i++) {
            if (s.at == s.have) {
                if (net.unsent(h) >= KEEP_UNSENT) break;
                if (!fill(s)) { if (!s.job) return; s.over = true; break; }
            }
            if (s.at < s.have) {
                const int n = net.send(h, s.buf + s.at, s.have - s.at);
                if (n < 0) { finish(s, "The connection broke off.", 426); return; }
                if (!n) break;
                s.at += unsigned(n); s.moved = now;
            }
        }
        const unsigned left = net.unsent(h);
        if (s.over && !left) { finish(s, nullptr); return; }
        if (left < s.port) s.moved = now;             /* port: what was left last time */
        s.port = uint16_t(left > 65535 ? 65535 : left);
        /* The one who no longer wants it closes the connection. */
        static uint8_t none[1600];
        if (net.recv(h, none, sizeof none) == -2) { finish(s, "The connection broke off.", 426); return; }
    }
    if (now - s.moved > STUCK_MS) finish(s, "Nothing happens any more.", 426);
}
void FtpServer::leave(S &s)
{
    no_data(s);
    net.close(ctl(s));
    s.used = false;
}

/* ---------------- the server ---------------- */
bool FtpServer::step(bool on, const char *pw, uint16_t port)
{
    password = pw;
    const uint32_t now = net.millis();
    if (!on) {
        if (!running) return false;
        for (S &s : ses) if (s.used) { say(s, "421 The server has been switched off."); leave(s); }
        net.unlisten(0); running = false;
        return false;
    }
    if (!running) {
        if (now - retry < 1000) return false;
        retry = now;
        if (!(running = net.listen(0, port))) return false;
    }
    S *room = nullptr;
    for (S &s : ses) if (!s.used) { room = &s; break; }
    if (!room) {
        /* Someone who has not logged in must not keep others out. */
        for (S &s : ses) if (!s.in && now - s.last > 5000 && (!room || now - s.last > now - room->last)) room = &s;
        if (room) leave(*room);
    }
    if (room && net.accept(0, ctl(*room))) {
        S &s = *room;
        memset(static_cast<void *>(&s), 0, sizeof s);
        s.used = true; s.last = now; s.slow = now; s.cwd[0] = '/';
        if (!net.peer(ctl(s), s.peer)) s.quit = true;
        else say(s, "220 K-Core Fusion 64");
    }
    bool active = false;
    for (S &s : ses) {
        if (!s.used) continue;
        if (s.job) {
            transfer(s);
            /* Meanwhile only ABOR counts; anything else waits. */
            if (s.job && !s.hold && line(s)) {
                if (!strncmp(s.line, "ABOR", 4) || !strncmp(s.line, "abor", 4)) { finish(s, "Stopped.", 426); say(s, "226 OK"); }
                else s.hold = true;
            }
            active = true;
        } else if (s.quit) {
            if (!net.unsent(ctl(s)) || now - s.last > 5000) leave(s);
        } else if (int32_t(now - s.slow) >= 0) {
            if (s.hold || line(s)) { s.hold = false; command(s); active = true; }
            else if (!s.quit && now - s.last > (s.in ? IDLE_MS : LOGIN_MS)) { say(s, "421 Nothing happened for too long."); s.quit = true; s.last = now; }
        }
    }
    return active;
}
