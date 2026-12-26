/* SPDX-License-Identifier: GPL-2.0-or-later
 * See ftpclient.h. Written for this project from RFC 959, 2428 and 3659. */
#include "ftpclient.h"
#ifdef UCE_HOST
#include <string.h>
#else
#include <circle/util.h>
#include <circle/new.h>
#endif

enum { DEEP = 16, MAX_LIST = 20000, KEEP_UNSENT = 65536, SHOWN = 240 };
static char low(char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; }
static int icmp(const char *a, const char *b)
{
    for (;; a++, b++) { const char x = low(*a), y = low(*b); if (x != y || !x) return x - y; }
}
static bool cpy(char *d, const char *s, unsigned max)
{
    unsigned i = 0;
    for (; s[i] && i + 1 < max; i++) d[i] = s[i];
    d[i] = 0;
    return !s[i];
}
static bool cat(char *d, const char *s, unsigned max) { const unsigned l = unsigned(strlen(d)); return cpy(d + l, s, max - l); }
/* "a/b/c" -> "a/b" and "c" */
static const char *split(const char *path, char *dir, unsigned max)
{
    const char *n = path;
    for (const char *p = path; *p; p++) if (*p == '/') n = p + 1;
    cpy(dir, path, max);
    dir[n == path ? 0 : n - path - 1] = 0;
    return n;
}
/* path + "/" + name; false: too long. */
static bool join(char *path, const char *name, unsigned max) { return (!*path || cat(path, "/", max)) && cat(path, name, max); }

/* ---------------- lists ---------------- */
bool FtpList::add(const ftp_ent &x)
{
    if (n == cap) {
        if (cap >= MAX_LIST) return false;
        const unsigned c = cap ? cap * 2 : 64;
        ftp_ent *b = new ftp_ent[c];
        if (!b) return false;
        if (n) memcpy(b, e, n * sizeof *b);
        delete [] e; e = b; cap = c;
    }
    e[n++] = x;
    return true;
}
void FtpList::remove(unsigned i) { for (n--; i < n; i++) e[i] = e[i + 1]; }
void FtpList::sort()
{
    const auto before = [](const ftp_ent &a, const ftp_ent &b) {
        if (a.folder != b.folder) return a.folder;
        const int c = icmp(a.name, b.name);
        return c ? c < 0 : strcmp(a.name, b.name) < 0;
    };
    unsigned gap = 1;
    while (gap < n / 3) gap = gap * 3 + 1;
    static ftp_ent t;
    for (; gap; gap /= 3)
        for (unsigned i = gap; i < n; i++) {
            t = e[i]; unsigned j = i;
            for (; j >= gap && before(t, e[j - gap]); j -= gap) e[j] = e[j - gap];
            e[j] = t;
        }
}
void FtpClient::local_name(const char *s, char *o, unsigned max)
{
    unsigned n = 0;
    for (const char *p = s; *p; p++) {
        const uint8_t c = uint8_t(*p);
        char x;
        if (c >= 0x80) { int k; x = ftp_plain(p, &k); p += k - 1; }
        else x = c < 32 || strchr("\\/:*?\"<>|", c) ? '_' : char(c);
        if (!n && x == ' ') continue;
        if (n + 1 < max) o[n++] = x;
        else {                                               /* too long: keep the ending */
            const char *d = nullptr;
            for (const char *q = s; *q; q++) if (*q == '.') d = q;
            const unsigned l = d ? unsigned(strlen(d)) : 0;
            if (l && l <= 5) for (unsigned i = 0; i < l; i++) o[max - 1 - l + i] = uint8_t(d[i]) < 0x80 && !strchr("\\:*?\"<>|", d[i]) ? d[i] : '_';
            break;
        }
    }
    while (n && (o[n - 1] == ' ' || o[n - 1] == '.')) n--;
    if (!n) o[n++] = '_';
    o[n] = 0;
}

/* ---------------- texts ---------------- */
const char *FtpClient::say(const char *a, const char *b, const char *c)
{
    static char t[sizeof msg];
    cpy(t, a, sizeof t); cat(t, b, sizeof t); cat(t, c, sizeof t);
    cpy(msg, t, sizeof msg);
    return msg;
}
const char *FtpClient::refused(const char *what)
{
    if (lost) return lost;
    return text[0] ? say(what, " The server says: ", text) : what;
}
/* "name: why", for messages about one of many files. */
const char *FtpClient::end(const char *why, const char *path)
{
    last = net.millis();
    if (!why || !strcmp(why, "exists") || !strcmp(why, "stopped")) return why;
    const char *n = path;
    for (const char *p = path; *p; p++) if (*p == '/' && p[1]) n = p + 1;
    if (!*n) return why;
    char nm[44]; if (!cpy(nm, n, 40)) cat(nm, "...", sizeof nm);
    char w[sizeof msg]; cpy(w, why, sizeof w);
    cpy(msg, nm, sizeof msg); cat(msg, ": ", sizeof msg); cat(msg, w, sizeof msg);
    return msg;
}

/* ---------------- control connection ---------------- */
bool FtpClient::tick()
{
    net.poll();
    if (!step || step(arg, done) || cleaning) return true;
    lost = "stopped";
    return false;
}
void FtpClient::drop()
{
    net.close(net.data); net.close(net.control);
    connected = false; rx_n = rx_at = 0; cwd_now[0] = 0;
}
void FtpClient::quit()
{
    if (!connected) return;
    static const uint8_t q[] = "QUIT\r\n";
    net.send(net.control, q, 6);
    drop();
}
/* One line into line[], without its end. 1, 0: nothing within limit ms, -1
   over (lost says why). limit 0: only what is there already. */
int FtpClient::get_line(unsigned limit)
{
    unsigned n = 0;
    for (uint32_t t0 = net.millis();;) {
        while (rx_at < rx_n) {
            const char c = char(rx[rx_at++]);
            if (c == '\n') { while (n && line[n - 1] == '\r') n--; line[n] = 0; return 1; }
            if (n + 1 < sizeof line) line[n++] = uint8_t(c) < 32 && c != '\r' ? ' ' : c;
        }
        const int g = net.recv(net.control, rx, sizeof rx);
        if (g < 0) { lost = "The server closed the connection."; return -1; }
        rx_at = 0; rx_n = unsigned(g);
        if (g) { t0 = net.millis(); continue; }
        if (net.millis() - t0 >= limit) return 0;
        if (!tick()) return -1;
    }
}
/* The server's answer as its number, text[] is what it says. -1: over. */
int FtpClient::reply(unsigned limit, bool features)
{
    int code = -1;
    text[0] = 0;
    for (unsigned lines = 0; lines < 500; lines++) {
        const int g = get_line(limit);
        if (g <= 0) { if (!g) { lost = "The server does not answer."; silent = true; } drop(); return -1; }
        const int c = ftp_code(line);
        if (features && code >= 0 && c < 0) {
            const char *p = line; while (*p == ' ') p++;
            char w[8]; unsigned i = 0; for (; i < 7 && p[i] && p[i] != ' '; i++) w[i] = low(p[i]); w[i] = 0;
            if (!strcmp(w, "mlst") || !strcmp(w, "mlsd")) mlsd = true;
            else if (!strcmp(w, "size")) size_cmd = true;
        }
        if (code < 0) { if (c < 0) continue; code = c; }
        if (c != code) continue;
        if (line[3] == '-') continue;
        unsigned n = 0;
        for (const char *p = line + (line[3] ? 4 : 3); *p && n + 1 < sizeof text; p++) text[n++] = uint8_t(*p) < 127 ? *p : '?';
        text[n] = 0;
        if (code == 421) { lost = "The server closed the connection."; drop(); return -1; }
        return code;
    }
    lost = "The server's answer cannot be read."; drop();
    return -1;
}
bool FtpClient::send(const char *verb, const char *a)
{
    static char c[640];
    if (!cpy(c, verb, sizeof c) || (a && (!cat(c, " ", sizeof c) || !cat(c, a, sizeof c))) || strchr(c, '\r') || strchr(c, '\n') || !cat(c, "\r\n", sizeof c)) {
        lost = "This name cannot be sent to the server."; return false;
    }
    const unsigned n = unsigned(strlen(c));
    if (net.send(net.control, reinterpret_cast<const uint8_t *>(c), n) == int(n)) return true;
    lost = "The server closed the connection."; drop();
    return false;
}
int FtpClient::command(const char *verb, const char *a, unsigned limit) { return send(verb, a) ? reply(limit) : -1; }

const char *FtpClient::connect()
{
    drop();
    used = *site;
    mlsd = size_cmd = no_epsv = no_pasv = no_rename = false;
    cache_ok = false;
    net.open(net.control, used.host, uint16_t(used.port));
    connected = true;
    for (int st; (st = net.state(net.control)) != 1; ) {
        if (st < 0) { drop(); return st == -1 ? "This server's name is not known. Check the address." : "No connection. The server may be off, or the address or port is wrong."; }
        if (!tick()) { drop(); return lost; }
    }
    int c = reply(30000);
    if (c == 120) c = reply(60000);
    if (c != 220) { const char *w = refused("The server does not want a connection now."); drop(); return w; }
    c = command("USER", used.user[0] ? used.user : "anonymous");
    if (c == 331) c = command("PASS", used.user[0] ? used.password : "guest@");
    if (c != 230 && c != 202) { const char *w = refused("Not logged in."); drop(); return w; }
    if (command("TYPE", "I") / 100 != 2) { const char *w = refused("This server cannot send files as they are."); drop(); return w; }
    if (!send("FEAT") || reply(20000, true) < 0) return lost;
    /* Names as UTF-8; servers that do not know this say so, and go on. */
    if (command("OPTS", "UTF8 ON") < 0) return lost;
    base[0] = 0;
    if (used.path[0] != '/') {
        if (command("PWD") < 0) return lost;
        if (!ftp_pwd(line, base, sizeof base)) cpy(base, "/", sizeof base);
    }
    if (used.path[0]) {
        if (used.path[0] != '/' && base[strlen(base) - 1] != '/') cat(base, "/", sizeof base);
        if (!cat(base, used.path, sizeof base)) { drop(); return "The folder names are too long."; }
    }
    unsigned n = unsigned(strlen(base));
    while (n && base[n - 1] == '/') base[--n] = 0;          /* "" is the top */
    return nullptr;
}
/* Be connected to the server of this path; rest: the path on it. */
const char *FtpClient::session(const char *path, char *rest, unsigned max)
{
    char nm[sizeof site->name]; unsigned i = 0;
    const char *p = path + 5;                                /* "FTP:/" */
    for (; p[i] && p[i] != '/' && i + 1 < sizeof nm; i++) nm[i] = p[i];
    nm[i] = 0;
    site = nullptr;
    for (int k = 0; k < n_all; k++) if (!strcmp(all[k].name, nm)) site = &all[k];
    if (!site) return "This server is not in the list.";
    p += i; if (*p == '/') p++;
    if (!cpy(rest, p, max)) return "The folder names are too long.";
    const unsigned l = unsigned(strlen(rest));
    if (l && rest[l - 1] == '/') rest[l - 1] = 0;
    if (connected && !memcmp(&used, site, sizeof used)) {
        /* Still there? What it said meanwhile is of no use. */
        const uint32_t idle = net.millis() - last;
        int g;
        while ((g = get_line(0)) > 0) { }
        if (!g && idle > 10000) { if (command("NOOP", nullptr, 5000) < 0) g = -1; }
        if (!g) return nullptr;
        if (lost && !strcmp(lost, "stopped")) return lost;
        lost = nullptr;
    }
    return connect();
}
const char *FtpClient::cwd(const char *dir)
{
    char full[600];
    if (!cpy(full, base, sizeof full) || (*dir && (!cat(full, "/", sizeof full) || !cat(full, dir, sizeof full)))) return "The folder names are too long.";
    if (!full[0]) cpy(full, "/", sizeof full);
    if (!strcmp(full, cwd_now)) return nullptr;
    cwd_now[0] = 0;
    if (command("CWD", full) / 100 != 2) return refused("This folder cannot be opened.");
    cpy(cwd_now, full, sizeof cwd_now);
    return nullptr;
}

/* ---------------- data connection ---------------- */
const char *FtpClient::open_data()
{
    int port = -1;
    net.close(net.data);
    if (!no_pasv) {
        if (command("PASV") < 0) return lost;
        port = ftp_code(line) == 227 ? ftp_port_pasv(line) : -1;
        if (port < 0) no_pasv = true;
    }
    if (port < 0) {
        if (command("EPSV") < 0) return lost;
        port = ftp_code(line) == 229 ? ftp_port_epsv(line) : -1;
        if (port < 0) return refused("The server offers no connection for files.");
    }
    /* Always to the server itself: behind a router the address it tells is
       often its private one, and nobody else is meant to be asked. */
    char ip[16];
    net.open(net.data, net.peer(net.control, ip) ? ip : used.host, uint16_t(port));
    for (int st; (st = net.state(net.data)) != 1; ) {
        if (st < 0) { net.close(net.data); return "The connection for files does not open. A firewall may block it."; }
        if (!tick()) { drop(); return lost; }
    }
    return nullptr;
}
const char *FtpClient::fetch_list(const char *dir, FtpList &out)
{
    const char *why = cwd(dir);
    if (why) return why;
    int c;
    for (;;) {
        if ((why = open_data())) return why;
        c = command(mlsd ? "MLSD" : "LIST");
        if (c < 0) return lost;
        if (mlsd && c >= 500 && c < 505) { mlsd = false; net.close(net.data); continue; }
        break;
    }
    out.clear();
    if (c / 100 > 2) { net.close(net.data); return refused("This folder cannot be read."); }
    unsigned n = 0; bool full = false, longer = false;
    static ftp_ent e;
    static char l[1024];
    for (uint32_t t0 = net.millis();;) {
        const int g = net.recv(net.data, buf, sizeof buf);
        if (g == -2) { drop(); return "The connection broke off."; }
        for (int i = 0; i < g; i++) {
            const char ch = char(buf[i]);
            if (ch != '\n') { if (n + 1 < sizeof l) l[n++] = ch; else longer = true; continue; }
            while (n && l[n - 1] == '\r') n--;
            l[n] = 0; n = 0;
            const int r = longer ? -1 : mlsd ? ftp_line_mlsd(l, &e) : ftp_line_list(l, &e);
            longer = false;
            if (r < 0) out.skipped++;
            else if (r && !out.add(e)) { full = true; out.skipped++; }
        }
        if (g < 0) break;
        if (g) { t0 = net.millis(); continue; }
        if (net.millis() - t0 > 30000) { drop(); return "The server does not answer."; }
        if (!tick()) { drop(); return lost; }
    }
    (void)full;
    net.close(net.data);
    if (c / 100 == 1 && (c = reply(30000)) < 0) return lost;
    if (c / 100 != 2) return refused("This folder cannot be read.");
    /* Where do links lead? Asked for the first few only. */
    for (unsigned i = 0, asked = 0; i < out.n && asked < 40; i++) {
        if (out.e[i].kind != FTP_LINK) continue;
        char p[600]; cpy(p, dir, sizeof p);
        if (!join(p, out.e[i].name, sizeof p)) continue;
        asked++;
        out.e[i].folder = !cwd(p);
        if (lost) return lost;
    }
    out.sort();
    return nullptr;
}
const char *FtpClient::read_dir(const char *dir)
{
    if (cache_ok && !strcmp(cache_dir, dir)) return nullptr;
    cache_ok = false;
    const char *why = fetch_list(dir, cache);
    if (why) return why;
    cache_ok = cpy(cache_dir, dir, sizeof cache_dir);
    return nullptr;
}
const char *FtpClient::find(const char *path, ftp_ent *e, bool *there)
{
    char dir[600];
    const char *n = split(path, dir, sizeof dir);
    *there = false;
    if (!*n) { e->name[0] = 0; e->kind = FTP_FOLDER; e->folder = true; e->size = 0; *there = true; return nullptr; }
    if (const char *why = read_dir(dir)) return why;
    for (unsigned i = 0; i < cache.n; i++) if (!strcmp(cache.e[i].name, n)) { *e = cache.e[i]; *there = true; }
    return nullptr;
}
void FtpClient::cache_put(const char *path, const ftp_ent *e)
{
    char dir[600];
    const char *n = split(path, dir, sizeof dir);
    if (!cache_ok || strcmp(dir, cache_dir)) return;
    for (unsigned i = 0; i < cache.n; i++) if (!strcmp(cache.e[i].name, n)) { cache.remove(i); break; }
    if (e) { static ftp_ent x; x = *e; if (!cpy(x.name, n, sizeof x.name) || !cache.add(x)) cache_ok = false; }
}
/* A command for one file: DELE, RMD, MKD. */
const char *FtpClient::simple(const char *verb, const char *path)
{
    char dir[600];
    const char *n = split(path, dir, sizeof dir);
    if (const char *why = cwd(dir)) return why;
    if (command(verb, n) / 100 != 2) return refused(verb[0] == 'M' ? "The folder cannot be made." : "It cannot be deleted.");
    return nullptr;
}

/* ---------------- one file ---------------- */
const char *FtpClient::download(const char *rp, const char *lp)
{
    char dir[600];
    const char *n = split(rp, dir, sizeof dir), *why = cwd(dir);
    if (why || (why = open_data())) return why;
    const int c = command("RETR", n);
    if (c < 0) return lost;
    if (c / 100 != 1) { net.close(net.data); return refused("The server does not send this file."); }
    if ((why = files.write_open(lp))) { drop(); return why; }
    const uint64_t start = done;
    unsigned have = 0;
    for (uint32_t t0 = net.millis(); !why; ) {
        const int g = net.recv(net.data, buf + have, sizeof buf - have);
        if (g == -2) { why = "The connection broke off."; break; }
        if (g > 0) { have += unsigned(g); done += unsigned(g); t0 = net.millis(); }
        if (have && (g < 0 || sizeof buf - have < 2048)) { why = files.write(buf, have); have = 0; }
        if (g < 0 && !why) break;
        if (!why && !g && net.millis() - t0 > 30000) why = "The server does not send any more.";
        if (!why && !tick()) why = lost;
    }
    if (why) drop();
    else {
        net.close(net.data);
        const int r = reply(30000);
        if (r < 0) why = lost;
        else if (r / 100 != 2) why = refused("The file did not arrive completely.");
    }
    if (!why && !tick()) why = lost;
    const char *w2 = files.write_close(lp, !why);
    if (why) done = start;
    return why ? why : w2;
}
/* The local file to the server as `name`, in the folder we are in. */
const char *FtpClient::store(const char *name, const char *lp, uint64_t start)
{
    const char *why = open_data();
    if (why) return why;
    if ((why = files.read_open(lp))) { net.close(net.data); return why; }
    int c = command("STOR", name);
    if (c / 100 != 1) { files.read_close(); if (c < 0) return lost; net.close(net.data); return refused("The server does not take this file."); }
    uint64_t sent = 0, looked = 0;
    unsigned have = 0, at = 0;
    bool cut = false;
    for (uint32_t t0 = net.millis();;) {
        if (at == have) {
            const int g = files.read(buf, sizeof buf);
            if (g < 0) { why = "This file cannot be read."; break; }
            if (!g) { if (!net.unsent(net.data)) break; }
            have = unsigned(g); at = 0;
        }
        const unsigned wait = net.unsent(net.data);
        if (at < have && wait < KEEP_UNSENT) {
            const int g = net.send(net.data, buf + at, have - at < 1400 ? have - at : 1400);
            if (g < 0) { cut = true; break; }
            at += unsigned(g); sent += unsigned(g);
            if (g) {
                t0 = net.millis();
                if (sent - looked < 16384) { net.poll(); continue; }
                looked = sent;
            }
        }
        const uint64_t now = start + sent - (wait < sent ? wait : sent);
        if (now > done) { done = now; t0 = net.millis(); }
        if (net.millis() - t0 > 60000) { why = "The server does not take any more."; break; }
        if (!tick()) { why = lost; break; }
    }
    files.read_close();
    net.close(net.data);
    if (why) {                                    /* half a file: the caller deletes it */
        cleaning = true;
        const char *keep = why;
        reply(5000);
        cleaning = false; lost = nullptr;
        return keep;
    }
    const int r = reply(120000);
    if (r < 0) return lost;
    if (r / 100 != 2) return refused("The server did not store the file.");
    if (cut) return "The connection broke off.";
    if (size_cmd) {
        const int s = command("SIZE", name);
        if (s < 0) return lost;
        if (s == 213) {
            uint64_t v = 0; for (const char *p = text; *p >= '0' && *p <= '9'; p++) v = v * 10 + uint64_t(*p - '0');
            if (v != sent) return "The server has only a part of the file.";
        }
    }
    done = start + sent;
    return nullptr;
}
/* The new file gets its name when all of it is there, so that a broken
   transfer does not cost the old one. */
const char *FtpClient::upload(const char *rp, const char *lp, bool there, uint64_t size)
{
    char dir[600], part[FTP_NAME + 8];
    const uint64_t start = done;
    const char *n = split(rp, dir, sizeof dir), *why = cwd(dir);
    if (why) return why;
    cpy(part, n, sizeof part - 5); cat(part, ".part", sizeof part);
    const bool direct = no_rename;
    const char *to = direct ? n : part;
    why = store(to, lp, start);
    if (!why && !direct) {
        if (there && command("DELE", n) / 100 != 2) why = refused("The old file cannot be replaced.");
        if (!why) {
            const int c = command("RNFR", part);
            if (c / 100 == 3 && command("RNTO", n) / 100 != 2) why = refused("The file cannot get its name.");
            else if (c / 100 != 3) {
                if (c < 0) return lost;
                if (command("DELE", part) < 0) return lost;
                if (c == 500 || c == 502) {               /* it cannot rename: store it under its name */
                    no_rename = true; done = start;
                    return store(n, lp, start);
                }
                why = refused("The file cannot get its name.");
            }
        }
        if (lost && !connected) return lost;
    }
    if (why) {
        /* Leave nothing half done, even after RUN/STOP. */
        char keep[sizeof msg]; cpy(keep, why, sizeof keep);
        const bool stop = !strcmp(keep, "stopped");
        cleaning = true; lost = nullptr;
        bool on = connected;
        if (!on && !silent) { on = !connect() && !cwd(dir); }
        if (on) command("DELE", to, 5000);
        cleaning = false; lost = nullptr;
        done = start;
        return stop ? (lost = "stopped") : say(keep);
    }
    ftp_ent e; e.name[0] = 0; e.kind = FTP_FILE; e.folder = false; e.size = size;
    cache_put(rp, &e);
    return nullptr;
}

/* ---------------- folders ---------------- */
static const char *const too_long = "The folder names are too long.", *const too_deep = "Too many folders inside each other.",
                 *const has_folder = "There is a folder with this name.", *const has_file = "There is a file with this name.";
const char *FtpClient::count_tree(int depth, uint32_t *f, uint32_t *d, uint64_t *b)
{
    if (depth >= DEEP) return too_deep;
    FtpList l;
    if (const char *why = fetch_list(rpath, l)) return why;
    const unsigned len = unsigned(strlen(rpath));
    for (unsigned i = 0; i < l.n; i++) {
        const ftp_ent &e = l.e[i];
        if (e.kind == FTP_LINK && e.folder) continue;            /* links to folders can go in circles */
        if (e.kind != FTP_FOLDER) { ++*f; *b += e.size; continue; }
        ++*d;
        if (!join(rpath, e.name, sizeof rpath)) return too_long;
        if (const char *why = count_tree(depth + 1, f, d, b)) return why;
        rpath[len] = 0;
    }
    return nullptr;
}
const char *FtpClient::down_tree(int over, int depth)
{
    if (depth >= DEEP) return too_deep;
    const char *why = files.make(lpath);
    if (why) return why;
    done += FILE_WORK;
    FtpList l;
    if ((why = fetch_list(rpath, l))) return why;
    const unsigned rl = unsigned(strlen(rpath)), ll = unsigned(strlen(lpath));
    for (unsigned i = 0; i < l.n; i++) {
        const ftp_ent &e = l.e[i];
        if (e.kind == FTP_LINK && e.folder) continue;
        char nm[128], other[128];
        local_name(e.name, nm, sizeof nm - 4);
        /* Names that differ here may be the same on the RAD's drives. */
        unsigned same = 1;
        for (unsigned k = 0; k < i; k++) {
            if (low(l.e[k].name[0]) != low(e.name[0]) && nm[0] != '_') continue;
            local_name(l.e[k].name, other, sizeof other - 4);
            if (!icmp(other, nm)) same++;
        }
        if (same > 1) {
            char *x = nullptr; for (char *q = nm; *q; q++) if (*q == '.') x = q;
            char tail[128]; cpy(tail, x ? x : "", sizeof tail);
            if (x) *x = 0;
            const char no[4] = { '_', char(same < 10 ? '0' + same : 'a' + (same - 10) % 26), 0, 0 };
            cat(nm, no, sizeof nm); cat(nm, tail, sizeof nm);
        }
        if (!join(rpath, e.name, sizeof rpath) || !join(lpath, nm, SHOWN)) { lpath[ll] = 0; return too_long; }
        if (e.kind == FTP_FOLDER) { if ((why = down_tree(over, depth + 1))) return why; }
        else {
            const uint64_t start = done;
            const int k = files.kind(lpath);
            if (k == 1) return has_folder;
            if ((k < 0 || over != KEEP) && (why = download(rpath, lpath))) return why;
            done = start + e.size + FILE_WORK;
        }
        rpath[rl] = 0; lpath[ll] = 0;
        if (!tick()) return lost;
    }
    return nullptr;
}
const char *FtpClient::up_tree(int over, int depth, bool there)
{
    if (depth >= DEEP) return too_deep;
    const char *why;
    FtpList l, r;                                      /* here, and there already */
    if (!there) {
        if ((why = simple("MKD", rpath))) return why;
        ftp_ent e; e.name[0] = 0; e.kind = FTP_FOLDER; e.folder = true; e.size = 0;
        cache_put(rpath, &e);
    } else if ((why = fetch_list(rpath, r))) return why;
    done += FILE_WORK;
    if ((why = files.list(lpath, l))) return why;
    const unsigned rl = unsigned(strlen(rpath)), ll = unsigned(strlen(lpath));
    for (unsigned i = 0; i < l.n; i++) {
        const ftp_ent &e = l.e[i];
        const ftp_ent *old = nullptr;
        char there_name[FTP_NAME]; files.remote_name(e.name, there_name, sizeof there_name);
        for (unsigned k = 0; k < r.n; k++) if (!strcmp(r.e[k].name, there_name)) old = &r.e[k];
        if (!join(rpath, there_name, sizeof rpath) || !join(lpath, e.name, sizeof lpath)) return too_long;
        if (e.folder) {
            if (old && !old->folder) return has_file;
            if ((why = up_tree(over, depth + 1, old != nullptr))) return why;
        } else {
            const uint64_t start = done;
            if (old && old->folder) return has_folder;
            if ((!old || over != KEEP) && (why = upload(rpath, lpath, old != nullptr, e.size))) return why;
            done = start + e.size + FILE_WORK;
        }
        rpath[rl] = 0; lpath[ll] = 0;
        if (!tick()) return lost;
    }
    return nullptr;
}
const char *FtpClient::delete_tree(int depth)
{
    if (depth >= DEEP) return too_deep;
    FtpList l;
    const char *why = fetch_list(rpath, l);
    if (why) return why;
    const unsigned len = unsigned(strlen(rpath));
    for (unsigned i = 0; i < l.n; i++) {
        if (!join(rpath, l.e[i].name, sizeof rpath)) return too_long;
        if ((why = l.e[i].kind == FTP_FOLDER ? delete_tree(depth + 1) : simple("DELE", rpath))) return why;
        rpath[len] = 0;
        if (l.e[i].kind != FTP_FOLDER) done++;
        if (!tick()) return lost;
    }
    cwd_now[0] = 0;                                    /* we may be in it */
    if ((why = simple("RMD", rpath))) return why;
    done++;
    return nullptr;
}

/* ---------------- what the menu calls ---------------- */
void FtpClient::sites(const ftp_site *s, int n) { all = s; n_all = n; site = nullptr; }
bool FtpClient::is(const char *p) { return low(p[0]) == 'f' && low(p[1]) == 't' && low(p[2]) == 'p' && p[3] == ':'; }
bool FtpClient::may_change(const char *path)
{
    const char *p = strchr(path + 5, '/');
    return p && p[1];
}
const char *FtpClient::list(const char *path, const FtpList **out, Step s, void *a)
{
    begin(s, a);
    cache_ok = false;                                  /* what is there now */
    const char *why = session(path, rpath, sizeof rpath);
    if (!why) { cache_ok = false; why = read_dir(rpath); }
    *out = &cache;
    return end(why, "");
}
const char *FtpClient::count(const char *path, uint32_t *f, uint32_t *d, uint64_t *b, Step s, void *a)
{
    begin(s, a);
    ftp_ent e; bool there;
    const char *why = session(path, rpath, sizeof rpath);
    if (!why) why = find(rpath, &e, &there);
    if (!why && !there) why = "It is no longer there.";
    if (!why) {
        if (e.kind == FTP_FOLDER) { ++*d; why = count_tree(0, f, d, b); }
        else { ++*f; *b += e.size; }
    }
    return end(why, rpath);
}
const char *FtpClient::copy(const char *from, const char *to, int over, Step s, void *a)
{
    begin(s, a);
    ftp_ent e; bool there = false;
    const char *why;
    if (is(from) && is(to)) return "The RAD cannot copy from server to server. Copy to Temp first, then to the server.";
    if (is(from)) {
        if ((why = session(from, rpath, sizeof rpath)) || (why = find(rpath, &e, &there))) return end(why, rpath);
        if (!there) return end("It is no longer there.", rpath);
        if (!cpy(lpath, to, SHOWN)) return too_long;
        const int k = files.kind(lpath);
        if (e.kind == FTP_FOLDER) {
            if (k == 0) return end(has_file, rpath);
            if (k == 1 && over == ASK) return "exists";
            return end(down_tree(over, 0), rpath);
        }
        if (e.folder) return end("This is a link to a folder. Open it and copy what is in it.", rpath);
        if (k == 1) return end(has_folder, rpath);
        if (k == 0 && over == ASK) return "exists";
        if (k == 0 && over == KEEP) return nullptr;
        /* The folder for it (Temp:/ftp). */
        char dir[600]; split(lpath, dir, sizeof dir);
        if (dir[0] && dir[strlen(dir) - 1] != ':' && files.kind(dir) < 0 && (why = files.make(dir))) return end(why, dir);
        return end(download(rpath, lpath), rpath);
    }
    if (!cpy(lpath, from, sizeof lpath)) return too_long;
    const int k = files.kind(lpath);
    if (k < 0) return end("It is no longer there.", lpath);
    if ((why = session(to, rpath, sizeof rpath))) return end(why, lpath);
    {
        char dir[600], nm[FTP_NAME]; const char *n = split(rpath, dir, sizeof dir);
        files.remote_name(n, nm, sizeof nm);
        cpy(rpath, dir, sizeof rpath);
        if (!join(rpath, nm, sizeof rpath)) return too_long;
    }
    if ((why = find(rpath, &e, &there))) return end(why, lpath);
    if (there && over == ASK && e.folder == (k == 1)) return "exists";
    if (k == 1) return there && !e.folder ? end(has_file, lpath) : end(up_tree(over, 0, there), lpath);
    if (there && e.folder) return end(has_folder, lpath);
    if (there && over == KEEP) return nullptr;
    return end(upload(rpath, lpath, there, 0), lpath);
}
const char *FtpClient::remove(const char *path, Step s, void *a)
{
    begin(s, a);
    ftp_ent e; bool there = false;
    const char *why = session(path, rpath, sizeof rpath);
    if (!why) why = find(rpath, &e, &there);
    if (!why && !there) why = "It is no longer there.";
    if (!why) {
        char top[600]; cpy(top, rpath, sizeof top);
        if (e.kind == FTP_FOLDER) { why = delete_tree(0); if (why) cache_ok = false; }
        else why = simple("DELE", rpath);
        if (!why) cache_put(top, nullptr);
    }
    return end(why, rpath);
}
const char *FtpClient::rename(const char *from, const char *to, Step s, void *a)
{
    begin(s, a);
    char dir[600]; ftp_ent e; bool there = false;
    const char *why = session(to, lpath, sizeof lpath);
    if (!why && !(why = find(lpath, &e, &there)) && there) return "exists";
    if (!why) why = session(from, rpath, sizeof rpath);
    if (why) return end(why, "");
    const char *n = split(rpath, dir, sizeof dir), *n2 = lpath;
    for (const char *p = lpath; *p; p++) if (*p == '/') n2 = p + 1;
    if ((why = cwd(dir))) return end(why, "");
    if (command("RNFR", n) / 100 != 3 || command("RNTO", n2) / 100 != 2) why = refused("It cannot be renamed.");
    cache_ok = false;
    return end(why, "");
}
