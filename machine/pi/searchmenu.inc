/* SPDX-License-Identifier: GPL-2.0-or-later
 * Online search (F6), part of ucemenu.cpp: the form, the results, a
 * release's files, and the list of servers. A file is downloaded to
 * Temp:/search/<release>/ and then handled like any other file. */

#define SEARCH_FILE "SD:/flash/config/server.json"
enum { MAX_FOUND = 500, MAX_FILES = 200, MAX_PRESETS = 12, MAX_VALUES = 512, PAGE_FULL = 100 };
struct Found { char name[64], group[28], id[24]; int category, year; };
struct NetFile { char name[64], id[24]; int size; };
struct Value { char key[24], name[30]; };
struct Preset { char type[20], label[16]; int first, count, chosen; };

static ws_server servers[WS_SERVERS];
static int n_servers, server;
static bool servers_ok, servers_locked;      /* read; the file must not be rewritten */
static Found found[MAX_FOUND];
static unsigned n_found;
static NetFile files[MAX_FILES];
static unsigned n_files;
static Preset presets[MAX_PRESETS];
static Value values[MAX_VALUES];
static int n_presets, n_values;
static bool have_presets;
static char field[4][40];
static const char *const field_key[4] = { "name", "group", "handle", "event" };
static const char *const field_label[4] = { "Name", "Group", "Handle", "Event" };
static char query[600];
static unsigned page_size;                   /* of the results, 0: the address has no page */

static char *json_text(uint8_t *b) { return reinterpret_cast<char *>(b); }

/* ---------------- servers ---------------- */
/* The project's own files, with the same interface as the others. */
#define COMMUNITY_HOST "kcore64.com"
static void community_server(ws_server *s)
{
    ws_server_default(s);
    scpy(s->name, "K-Core Community", sizeof s->name);
    scpy(s->host, COMMUNITY_HOST, sizeof s->host);
    scpy(s->client, "K-Core", sizeof s->client);
}
static bool has_community()
{
    for (int i = 0; i < n_servers; i++) if (!icmp(servers[i].host, COMMUNITY_HOST)) return true;
    return false;
}
void UceMenu::read_servers()
{
    if (servers_ok) return;
    servers_ok = true; servers_locked = false;
    static uint8_t text[32768];
    const int n = host.read_start(SEARCH_FILE, text, sizeof text);
    int all = 0;
    if (n > 0) {
        n_servers = unsigned(n) < sizeof text ? ws_servers_read(json_text(text), unsigned(n), servers, WS_SERVERS, &all) : -1;
        if (n_servers < 0 || all > n_servers) servers_locked = true;
        if (n_servers < 0) { n_servers = 0; notice("Flash/config/server.json has a mistake and cannot be read. Please correct it on a computer."); }
    }
    if (n_servers < 1 && !servers_locked) {
        n_servers = 2;
        community_server(&servers[0]);
        ws_server_default(&servers[1]);
        scpy(servers[1].name, "Assembly64", sizeof servers[1].name);
        scpy(servers[1].host, "hackerswithstyle.se", sizeof servers[1].host);
    }
    if (server >= n_servers) server = 0;
}
bool UceMenu::write_servers()
{
    static char text[WS_SERVERS * 700];
    char err[100] = "";
    const unsigned n = ws_servers_write(servers, n_servers, text, sizeof text);
    if (n && !host.write_file(SEARCH_FILE, reinterpret_cast<const uint8_t *>(text), n, err, sizeof err)) return true;
    notice(err[0] ? err : "The server list could not be saved.");
    return false;
}
bool UceMenu::edit_server(ws_server &s)
{
    int sel = 0;
    for (;;) {
        char line[5][38], port[8], t[64], msg[40];
        const char *const label[4] = { "Name", "Address", "Port", "Client ID" };
        const char *const val[4] = { s.name, s.host, port, s.client };
        const unsigned size[4] = { sizeof s.name, sizeof s.host, 6, sizeof s.client };
        utoa(unsigned(s.port), port);
        const char *items[5];
        for (int i = 0; i < 4; i++) {
            scpy(line[i], label[i], sizeof line[i]);
            while (slen(line[i]) < 11) scat(line[i], " ", sizeof line[i]);
            scat(line[i], *val[i] ? val[i] : "(none)", 34);
            items[i] = line[i];
        }
        items[4] = "Save";
        sel = pick("Search Server", items, 5, sel);
        if (sel < 0) return false;
        if (sel == 4) {
            if (!s.host[0]) { notice("It needs an address: a name or an IP number."); sel = 1; continue; }
            if (!s.name[0]) scpy(s.name, s.host, sizeof s.name);
            return true;
        }
        scpy(t, val[sel], sizeof t);
        scpy(msg, label[sel], sizeof msg); scat(msg, sel == 3 ? " (may be empty):" : ":", sizeof msg);
        if (!ask_text(msg, t, size[sel], sel == 3)) continue;
        if (sel == 0) scpy(s.name, t, sizeof s.name);
        else if (sel == 3) scpy(s.client, t, sizeof s.client);
        else if (sel == 2) {
            const int p = to_int(t);
            if (p < 1 || p > 65535) notice("The port is a number from 1 to 65535. Usual: 80, home servers often 8000."); else s.port = p;
        } else {
            char *h = t;
            if (iprefix(h, "https://")) { notice("Encrypted connections (https) are not supported."); continue; }
            if (iprefix(h, "http://")) h += 7;
            unsigned i = 0;
            while (h[i] && h[i] != '/' && h[i] != ':' && h[i] != ' ') i++;
            if (h[i] == ':') { const int p = to_int(h + i + 1); if (p >= 1 && p <= 65535) s.port = p; }
            h[i] = 0;
            scpy(s.host, h, sizeof s.host);
        }
        if (sel < 4) sel++;
    }
}
/* true: another server, or a changed one. */
bool UceMenu::choose_server()
{
    const char *items[WS_SERVERS + 4];
    for (;;) {
        int n = 0;
        for (; n < n_servers; n++) items[n] = servers[n].name;
        const int add = n;
        items[n++] = "< Add a server >";
        if (n_servers) { items[n++] = "< Edit this server >"; items[n++] = "< Remove this server >"; }
        const int own = servers_locked || has_community() ? -1 : n;
        if (own >= 0) items[n++] = "< Add K-Core Community >";
        const int a = pick("Search Server", items, n, server);
        if (a < 0) return false;
        if (a < n_servers) { const bool other = a != server; server = a; return other; }
        if (servers_locked) { notice("Flash/config/server.json has parts this menu does not know. Please edit it on a computer."); continue; }
        if (a == add) {
            if (n_servers >= WS_SERVERS) { notice("The list is full."); continue; }
            ws_server s; ws_server_default(&s); s.port = 8000;
            if (!edit_server(s)) continue;
            servers[n_servers++] = s; server = n_servers - 1;
        } else if (a == own) {
            if (n_servers >= WS_SERVERS) { notice("The list is full."); continue; }
            community_server(&servers[n_servers++]); server = n_servers - 1;
        } else if (a == add + 1) {
            ws_server s = servers[server];
            if (!edit_server(s)) continue;
            servers[server] = s;
        } else {
            char q[80]; scpy(q, "Remove ", sizeof q); scat(q, servers[server].name, sizeof q); scat(q, " from the list?", sizeof q);
            if (!confirm(q)) continue;
            for (int i = server; i + 1 < n_servers; i++) servers[i] = servers[i + 1];
            n_servers--;
            if (server >= n_servers) server = n_servers ? n_servers - 1 : 0;
        }
        write_servers();
        return true;
    }
}

/* ---------------- network ---------------- */
void UceMenu::web_tick(void *arg, uint64_t got)
{
    UceMenu &u = *static_cast<UceMenu *>(arg);
    char t[40], sz[12];
    u.box(4, 9, 32, 6);
    u.at(6, 10); u.fg = u.c_fg; u.out(u.work_name);
    if (got) { size_text(got > 0xffffffffu ? 0xffffffffu : uint32_t(got), sz); const char *z = sz; while (*z == ' ') z++; scpy(t, z, sizeof t); scat(t, "B received", sizeof t); u.at(6, 11); u.out(t); }
    u.at(6, 13); u.out("RUN/STOP = Cancel");
    u.host.show();
}
/* The answer to a path as bytes, or NULL (a message was shown, unless the
   user stopped it). */
uint8_t *UceMenu::web_get(const char *p, const char *what, unsigned *len)
{
    char err[160] = "";
    uint8_t *body = nullptr;
    SavedScreen sv; memcpy(sv.ch, ch, sizeof ch); memcpy(sv.col, col, sizeof col); memcpy(sv.bg, bgc, sizeof bgc);
    work_name = what;
    web_tick(this, 0);
    const int r = host.web_get(servers[server], p, &body, len, web_tick, this, err, sizeof err);
    memcpy(ch, sv.ch, sizeof ch); memcpy(col, sv.col, sizeof col); memcpy(bgc, sv.bg, sizeof bgc);
    if (!r) return body;
    if (icmp(err, "stopped")) notice(err);
    return nullptr;
}

/* The choices the server offers: category, type, ... */
void UceMenu::read_presets()
{
    n_presets = n_values = 0; have_presets = true;
    unsigned len;
    const uint8_t *b = web_get(servers[server].presets, "Connecting...", &len);
    if (!b) return;
    const ws_js list = ws_json(reinterpret_cast<const char *>(b), len);
    ws_js it = { nullptr, nullptr };
    while (n_presets < MAX_PRESETS && ws_next(list, &it)) {
        Preset &p = presets[n_presets];
        ws_text(ws_get(it, "type"), p.type, sizeof p.type);
        ws_text(ws_get(it, "description"), p.label, sizeof p.label);
        if (!p.type[0]) continue;
        if (!p.label[0]) scpy(p.label, p.type, sizeof p.label);
        p.first = n_values; p.count = 0; p.chosen = -1;
        const ws_js vals = ws_get(it, "values");
        ws_js v = { nullptr, nullptr };
        while (n_values < MAX_VALUES && ws_next(vals, &v)) {
            Value &w = values[n_values];
            ws_text(ws_get(v, "aqlKey"), w.key, sizeof w.key);
            ws_text(ws_get(v, "name"), w.name, sizeof w.name);
            if (!w.key[0]) continue;
            if (!w.name[0]) scpy(w.name, w.key, sizeof w.name);
            n_values++; p.count++;
        }
        if (p.count) n_presets++;
    }
}

/* (name:"...") & (type:d64) ... Empty: nothing was filled in. */
static void build_query()
{
    query[0] = 0;
    for (int i = 0; i < 4 + n_presets; i++) {
        const Preset *p = i < 4 ? nullptr : &presets[i - 4];
        if (p ? p->chosen < 0 : !field[i][0]) continue;
        if (query[0]) scat(query, " & ", sizeof query);
        scat(query, "(", sizeof query); scat(query, p ? p->type : field_key[i], sizeof query); scat(query, p ? ":" : ":\"", sizeof query);
        char v[40]; unsigned n = 0;
        for (const char *s = p ? values[p->first + p->chosen].key : field[i]; *s && n + 1 < sizeof v; s++) if (*s != '"') v[n++] = *s;
        v[n] = 0;
        scat(query, v, sizeof query); scat(query, p ? ")" : "\")", sizeof query);
    }
}

/* Ask for the results from number `from` on. An address with /0/100? in it
   gives them page by page. false: no answer. */
bool UceMenu::fetch_page(unsigned from, bool *more)
{
    const char *u = servers[server].search;
    char p[1500] = "", n[12];
    unsigned len;
    page_size = 0; *more = false;
    const char *z = strstr(u, "/0/");
    if (z) {
        page_size = unsigned(to_int(z + 3));
        unsigned i = 0;
        for (; u + i <= z; i++) p[i] = u[i];
        p[i] = 0;
        utoa(from, n); scat(p, n, sizeof p); scat(p, z + 2, sizeof p);
    } else scpy(p, u, sizeof p);
    if (!ws_encode(p, sizeof p, query)) { notice("The search text is too long."); return false; }
    const uint8_t *b = web_get(p, "Searching...", &len);
    if (!b) return false;
    const ws_js list = ws_json(reinterpret_cast<const char *>(b), len);
    if (!ws_is(list, '[')) { notice("The server's answer cannot be read."); return false; }
    ws_js it = { nullptr, nullptr };
    unsigned got = 0;
    n_found = from;
    while (ws_next(list, &it)) {
        got++;
        if (n_found >= MAX_FOUND) break;
        Found &f = found[n_found];
        ws_text(ws_get(it, "name"), f.name, sizeof f.name);
        ws_text(ws_get(it, "group"), f.group, sizeof f.group);
        if (!f.group[0]) ws_text(ws_get(it, "handle"), f.group, sizeof f.group);
        ws_text(ws_get(it, "id"), f.id, sizeof f.id);
        f.category = ws_int(ws_get(it, "category"), 0);
        f.year = ws_int(ws_get(it, "year"), 0);
        if (f.id[0]) n_found++;
    }
    *more = page_size && got >= page_size && n_found < MAX_FOUND;
    return true;
}

/* ---------------- lists ---------------- */
/* A name for FatFs of up to max - 1 characters that keeps its ending. */
static void local_name(const char *s, char *o, unsigned max)
{
    const char *x = ext_of(s);
    const unsigned l = slen(s), xl = *x && slen(x) <= 4 ? slen(x) + 1 : 0;
    if (l + 1 <= max) scpy(o, s, max);
    else { scpy(o, s, max - xl); if (xl) { scat(o, ".", max); scat(o, x, max); } }
    if (!file_name(o)) scpy(o, "file", max);
}
static void cell(UceMenu &m, const char *s, int from, int width)
{
    char t[UceMenu::W + 1];
    scpy(t, s, unsigned(width) + 1);
    m.at(from, m.row()); m.out(t);
    for (int i = int(slen(t)); i < width; i++) m.putc_raw(' ');
}
void UceMenu::draw_list(const char *title, const char *status, unsigned n, unsigned sel, unsigned first, bool is_files, const char *last)
{
    frame(title);
    footer(status, "RETURN=OPEN");
    if (!n) { at(0, 2); fg = c_fg; out("< Nothing found >"); return; }
    for (unsigned i = first; i < n && i < first + unsigned(H - 3); i++) {
        const bool s = i == sel;
        fg = s ? c_sel : c_fg; bg_sel = s ? uint8_t(c_selbg + 1) : 0;
        at(0, 2 + int(i - first));
        char t[12];
        if (last && i == n - 1) cell(*this, last, 0, W);
        else if (is_files) {
            cell(*this, files[i].name, 0, 34);
            t[0] = 0; if (files[i].size > 0) size_text(uint32_t(files[i].size), t);
            cell(*this, " ", 34, 1); cell(*this, t, 35, 5);
        } else {
            cell(*this, found[i].name, 0, 23); cell(*this, " ", 23, 1);
            fg = s ? c_sel : uint8_t(15);
            cell(*this, found[i].group, 24, 11); cell(*this, " ", 35, 1);
            t[0] = 0; if (found[i].year > 0 && found[i].year < 10000) utoa(unsigned(found[i].year), t, 4);
            cell(*this, t, 36, 4);
        }
        bg_sel = 0;
    }
}
/* Moves in a list. The key, or UK_NONE if it was a move. */
int UceMenu::list_key(unsigned n, unsigned &sel, unsigned &first)
{
    const unsigned rows = unsigned(H - 3);
    host.show();
    const UceKey k = get_key(UK_F6);
    int r = UK_NONE;
    if (k.code == UK_UP) { if (sel) sel--; }
    else if (k.code == UK_DOWN) { if (sel + 1 < n) sel++; }
    else if (k.code == UK_F1 || k.code == UK_PGUP) sel = sel > rows ? sel - rows : 0;
    else if (k.code == UK_F7 || k.code == UK_PGDN) sel = sel + rows < n ? sel + rows : n ? n - 1 : 0;
    else r = k.code;
    if (sel < first) first = sel;
    if (sel >= first + rows) first = sel - rows + 1;
    return r;
}

/* One file of a release into Temp. */
bool UceMenu::download(const Found &f, const NetFile &e, const char *folder)
{
    char p[260], n[12], to[200], what[30], err[100] = "";
    unsigned len;
    scpy(p, servers[server].download, sizeof p);
    scat(p, "/", sizeof p); ws_encode(p, sizeof p, f.id);
    scat(p, "/", sizeof p); utoa(unsigned(f.category), n); scat(p, n, sizeof p);
    scat(p, "/", sizeof p);
    if (!ws_encode(p, sizeof p, e.id)) return false;
    scpy(what, e.name, sizeof what);
    const uint8_t *b = web_get(p, what, &len);
    if (!b) return false;
    if (!len) { notice("The server sent an empty file."); return false; }
    scpy(to, folder, sizeof to); scat(to, e.name, sizeof to);
    if (host.write_file(to, b, len, err, sizeof err)) { notice(err); return false; }
    return true;
}
/* The files of a release. true: leave the search, the browser shows them. */
bool UceMenu::release_files(const Found &f)
{
    char p[260], n[12], folder[80], name[33];
    unsigned len, sel = 0, first = 0;
    scpy(p, servers[server].entries, sizeof p);
    scat(p, "/", sizeof p); ws_encode(p, sizeof p, f.id);
    scat(p, "/", sizeof p); utoa(unsigned(f.category), n);
    if (slen(p) + slen(n) >= sizeof p) return false;
    scat(p, n, sizeof p);
    const uint8_t *b = web_get(p, "Reading the file list...", &len);
    if (!b) return false;
    const ws_js list = ws_get(ws_json(reinterpret_cast<const char *>(b), len), "contentEntry");
    if (!ws_is(list, '[')) { notice("The server's answer cannot be read."); return false; }
    ws_js it = { nullptr, nullptr };
    n_files = 0;
    while (n_files < MAX_FILES && ws_next(list, &it)) {
        NetFile &e = files[n_files];
        char full[200];
        ws_text(ws_get(it, "path"), full, sizeof full);
        ws_text(ws_get(it, "id"), e.id, sizeof e.id);
        e.size = ws_int(ws_get(it, "size"), 0);
        if (!full[0] || !e.id[0]) continue;
        const char *base = full;
        for (const char *c = full; *c; c++) if (*c == '/' && c[1]) base = c + 1;
        local_name(base, e.name, sizeof e.name - 6);
        for (unsigned i = 0; i < n_files; i++) if (!icmp(files[i].name, e.name)) { local_name(full, e.name, sizeof e.name - 6); break; }   /* the same name in two folders */
        n_files++;
    }
    local_name(f.name, name, sizeof name);
    scpy(folder, "Temp:/search/", sizeof folder); scat(folder, name, sizeof folder); scat(folder, "/", sizeof folder);
    const bool all = n_files > 1;
    const unsigned rows = n_files + (all ? 1 : 0);
    for (;;) {
        draw_list(f.name, servers[server].name, rows, sel, first, true, all ? "< Get all files >" : nullptr);
        const int k = list_key(rows, sel, first);
        if (k == UK_STOP || k == UK_LEFT || k == UK_MENU || k == UK_F8) return false;
        if ((k != UK_RETURN && k != UK_RIGHT) || !rows) continue;
        const bool every = all && sel == n_files;
        bool ok = true;
        for (unsigned i = every ? 0 : sel; ok && i < (every ? n_files : sel + 1); i++) ok = download(f, files[i], folder);
        if (!ok) continue;
        /* From here on it is a file like any other: Run, Mount, Copy to... */
        char back[sizeof path]; const unsigned back_cur = cur, back_top = top;
        scpy(back, path, sizeof back);
        scpy(path, folder, sizeof path); cur = top = 0; seek_len = 0;
        reload();
        for (unsigned i = 0; i < n_ents; i++) if (!icmp(ents[i].name, files[every ? 0 : sel].name)) cur = i;
        if (cur >= unsigned(H - 3)) top = cur - unsigned(H - 3) / 2;
        if (every) return true;
        draw_browser();
        file_context();
        scpy(path, back, sizeof path); cur = back_cur; top = back_top;
        reload();
        if (closing) return true;
    }
}
/* true: leave the search. */
bool UceMenu::results()
{
    unsigned sel = 0, first = 0;
    bool more = false;
    if (!fetch_page(0, &more)) return false;
    for (;;) {
        char st[24], n[12];
        utoa(n_found, n); scpy(st, n, sizeof st); scat(st, more ? "+ found" : " found", sizeof st);
        const unsigned rows = n_found + (more ? 1 : 0);
        draw_list("Search Results", st, rows, sel, first, false, more ? "< More results >" : nullptr);
        const int k = list_key(rows, sel, first);
        if (k == UK_STOP || k == UK_LEFT || k == UK_MENU || k == UK_F8 || k == UK_F6) return false;
        if ((k != UK_RETURN && k != UK_RIGHT) || !rows) continue;
        if (sel >= n_found) {
            const unsigned had = n_found;
            if (!fetch_page(had, &more)) { n_found = had; more = true; }
            else if (sel >= n_found) sel = n_found - 1;
        } else {
            const Found f = found[sel];
            if (release_files(f)) return true;
        }
    }
}

/* ---------------- the form ---------------- */
void UceMenu::search()
{
    static int sel = 1;
    read_servers();
    if (!n_presets) have_presets = false;         /* the server did not answer the last time */
    for (;;) {
        const int rows = 1 + 4 + n_presets + 2, go = rows - 2;
        if (sel >= rows) sel = go;
        frame("Search");
        footer(n_servers ? servers[server].host : "", "F3=HELP");
        for (int i = 0; i < rows; i++) {
            const bool s = i == sel;
            const char *label, *val = "";
            char t[W + 1];
            if (i == 0) { label = "Server"; val = n_servers ? servers[server].name : "(none)"; }
            else if (i < 5) { label = field_label[i - 1]; val = field[i - 1]; }
            else if (i < go) { const Preset &p = presets[i - 5]; label = p.label; val = p.chosen < 0 ? "-" : values[p.first + p.chosen].name; }
            else label = i == go ? "Start the search" : "Clear the form";
            at(0, 2 + i + (i > 0) + (i >= go));
            fg = s ? c_sel : c_fg; bg_sel = s ? uint8_t(c_selbg + 1) : 0; rev = s && c_selbg == c_bg;
            scpy(t, " ", sizeof t); scat(t, label, sizeof t);
            while (i < go && slen(t) < 14) scat(t, " ", sizeof t);
            scat(t, val, sizeof t);
            while (slen(t) < unsigned(W)) scat(t, " ", sizeof t);
            out(t);
            bg_sel = 0; rev = false;
        }
        if (!have_presets && n_servers) { read_presets(); if (n_presets) continue; have_presets = true; continue; }
        host.show();
        const UceKey k = get_key(UK_F6, UK_F3);
        bool open = k.code == UK_RETURN || k.code == UK_RIGHT;
        if (k.code == UK_STOP) return;
        if (k.code == UK_LEFT) return;
        if (k.code == UK_UP) sel = sel ? sel - 1 : rows - 1;
        else if (k.code == UK_DOWN) sel = sel + 1 < rows ? sel + 1 : 0;
        else if (k.code == UK_F6) { sel = go; open = true; }
        else if (k.code == UK_F3) viewer("Search Help",
            "\n"
            " Fill in what you know, choose from the\n"
            " lists below it, then start the search.\n\n"
            " RETURN         Change this line\n"
            " Letters        Type into this line\n"
            " DEL            Clear this line\n"
            " F6             Start the search\n"
            " RUN/STOP       Back\n\n"
            " A file goes to Temp first. Then run or\n"
            " mount it, or keep it with Copy to...\n"
            " Temp is empty after a restart.\n\n"
            " Servers are in the file\n"
            "   Flash/config/server.json\n"
            " (as on an Ultimate with UCE). RETURN\n"
            " on Server changes, adds or edits one:\n"
            " K-Core Community has the files of\n"
            " kcore64.com. Others: Assembly64, or a\n"
            " home server with the same interface.\n\n"
            " Assembly64 only answers client IDs it\n"
            " knows. Ask its makers for one.\n");
        else if (k.code == UK_DEL) {
            if (sel >= 1 && sel < 5) field[sel - 1][0] = 0;
            else if (sel >= 5 && sel < go) presets[sel - 5].chosen = -1;
        } else if (k.code == UK_CHAR && !k.cbm && sel >= 1 && sel < 5) {
            char t[40] = { k.ch, 0 };
            if (ask_text(field_label[sel - 1], t, sizeof t, true)) scpy(field[sel - 1], t, sizeof field[0]);
        }
        if (!open) continue;
        if (sel == 0) { if (choose_server()) { have_presets = false; n_presets = n_values = 0; sel = 1; } }
        else if (sel < 5) { char t[40]; scpy(t, field[sel - 1], sizeof t); if (ask_text(field_label[sel - 1], t, sizeof t, true)) scpy(field[sel - 1], t, sizeof field[0]); }
        else if (sel < go) {
            Preset &p = presets[sel - 5];
            const char *items[MAX_VALUES + 1];
            items[0] = "-";
            for (int i = 0; i < p.count; i++) items[i + 1] = values[p.first + i].name;
            const int a = pick(p.label, items, p.count + 1, p.chosen + 1);
            if (a >= 0) p.chosen = a - 1;
        } else if (sel == go) {
            build_query();
            if (!n_servers) notice("There is no server yet. Press RETURN on Server to add one.");
            else if (!query[0]) notice("Please fill in at least one line.");
            else {
                if (!n_presets) have_presets = true;
                if (results()) return;
            }
        } else {
            for (int i = 0; i < 4; i++) field[i][0] = 0;
            for (int i = 0; i < n_presets; i++) presets[i].chosen = -1;
            sel = 1;
        }
    }
}
