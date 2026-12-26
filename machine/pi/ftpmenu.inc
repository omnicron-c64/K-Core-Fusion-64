/* SPDX-License-Identifier: GPL-2.0-or-later
 * FTP servers in the file browser, part of ucemenu.cpp: "FTP" is a drive
 * whose folders are the servers in the list. The work is ftpclient.cpp's. */

#define FTP_FILE_NAME "SD:/flash/config/ftp.json"
static const char *const ftp_add = "< Add a Server >";
static ftp_site ftp_list[FTP_SITES];
static int n_ftp;
static bool ftp_ok, ftp_locked;              /* read; the file must not be rewritten */

static bool is_ftp(const char *p) { return iprefix(p, "FTP:"); }
static bool at_servers(const char *p) { return !icmp(p, "FTP:/"); }

void UceMenu::read_ftp_sites()
{
    if (ftp_ok) return;
    ftp_ok = true; ftp_locked = false; n_ftp = 0;
    static uint8_t text[16384];
    const int n = host.read_start(FTP_FILE_NAME, text, sizeof text);
    int had = 0;
    if (n > 0) {
        n_ftp = unsigned(n) < sizeof text ? ftp_sites_read(reinterpret_cast<const char *>(text), unsigned(n), ftp_list, FTP_SITES, &had) : -1;
        if (n_ftp < 0 || had > n_ftp) ftp_locked = true;
        if (n_ftp < 0) { n_ftp = 0; notice("Flash/config/ftp.json has a mistake and cannot be read. Please correct it on a computer."); }
        /* Two with one name could not be told apart. */
        for (int i = 1; i < n_ftp; i++) for (int k = 0; k < i; k++) if (!icmp(ftp_list[i].name, ftp_list[k].name) && slen(ftp_list[i].name) + 2 < sizeof ftp_list[i].name) { scat(ftp_list[i].name, "+", sizeof ftp_list[i].name); k = -1; }
    }
    host.ftp_sites(ftp_list, n_ftp);
}
void UceMenu::write_ftp_sites()
{
    static char text[FTP_SITES * 640];
    char err[100] = "";
    host.ftp_sites(ftp_list, n_ftp);
    const unsigned n = ftp_sites_write(ftp_list, n_ftp, text, sizeof text);
    if (!n || host.write_file(FTP_FILE_NAME, reinterpret_cast<const uint8_t *>(text), n, err, sizeof err)) notice(err[0] ? err : "The server list could not be saved.");
}
/* false: left without saving. which: its place in the list, or -1. */
bool UceMenu::edit_ftp_site(ftp_site &s, int which)
{
    int sel = 0;
    for (;;) {
        char l[6][38], port[8], t[80], msg[40];
        static const char *const label[6] = { "Name", "Address", "Port", "User", "Password", "Folder" };
        const char *const val[6] = { s.name, s.host, port, s.user, s.password[0] ? "********" : "", s.path };
        static const char *const none[6] = { "(none)", "(none)", "", "(anonymous)", "(none)", "(the usual one)" };
        const char *items[7];
        utoa(unsigned(s.port), port);
        for (int i = 0; i < 6; i++) {
            scpy(l[i], label[i], sizeof l[i]);
            while (slen(l[i]) < 10) scat(l[i], " ", sizeof l[i]);
            scat(l[i], *val[i] ? val[i] : none[i], 34);
            items[i] = l[i];
        }
        items[6] = "Save";
        sel = pick("FTP Server", items, 7, sel);
        if (sel < 0) return false;
        if (sel == 6) {
            if (!s.host[0]) { notice("It needs an address: a name or an IP number."); sel = 1; continue; }
            if (!s.name[0]) scpy(s.name, s.host, sizeof s.name);
            for (char *c = s.name; *c; c++) if (*c == '/' || *c == ':') *c = '-';
            bool twice = false;
            for (int i = 0; i < n_ftp; i++) if (i != which && !icmp(ftp_list[i].name, s.name)) twice = true;
            if (twice) { notice("There is already a server with this name."); sel = 0; continue; }
            return true;
        }
        const char *const now[6] = { s.name, s.host, port, s.user, s.password, s.path };
        const unsigned size[6] = { sizeof s.name, sizeof s.host, 6, sizeof s.user, sizeof s.password, sizeof s.path };
        scpy(t, now[sel], sizeof t);
        scpy(msg, label[sel], sizeof msg); scat(msg, sel >= 3 ? " (may be empty):" : ":", sizeof msg);
        if (!ask_text(msg, t, size[sel], sel >= 3)) continue;
        switch (sel) {
        case 0: scpy(s.name, t, sizeof s.name); break;
        case 1: {
            /* also "ftp://host:port/folder" */
            char *h = t;
            if (iprefix(h, "ftps://") || iprefix(h, "sftp://")) { notice("Only plain FTP works, not FTPS or SFTP."); continue; }
            if (iprefix(h, "ftp://")) h += 6;
            unsigned i = 0;
            while (h[i] && h[i] != '/' && h[i] != ':' && h[i] != ' ') i++;
            char *rest = h + i;
            if (*rest == ':') { const int p = to_int(rest + 1); if (p >= 1 && p <= 65535) s.port = p; while (*rest && *rest != '/') rest++; }
            if (*rest == '/' && rest[1]) scpy(s.path, rest, sizeof s.path);
            h[i] = 0;
            scpy(s.host, h, sizeof s.host);
            break;
        }
        case 2: { const int p = to_int(t); if (p < 1 || p > 65535) notice("The port is a number from 1 to 65535. Usual: 21."); else s.port = p; break; }
        case 3: scpy(s.user, t, sizeof s.user); break;
        case 4: scpy(s.password, t, sizeof s.password); break;
        case 5: scpy(s.path, t, sizeof s.path); break;
        }
        sel++;
    }
}
/* RETURN on a server, or on the line that adds one. */
void UceMenu::ftp_context(const UceEntry &e, int y)
{
    int a = 1, at_ = -1;
    if (e.dir) {
        static const char *const list[] = { "Open", "Edit", "Remove", "Add a Server" };
        a = pick(nullptr, list, 4, 0, 20, y);
        if (a < 0) return;
        if (!a) { enter_dir(e.name); return; }
        for (int i = 0; i < n_ftp; i++) if (!icmp(ftp_list[i].name, e.name)) at_ = i;
        if (at_ < 0) return;
    }
    if (ftp_locked) { notice("Flash/config/ftp.json has parts this menu does not know. Please edit it on a computer."); return; }
    ftp_site s;
    if (!e.dir || a == 3) {
        if (n_ftp >= FTP_SITES) { notice("The list is full."); return; }
        memset(&s, 0, sizeof s); s.port = 21; at_ = -1;
        if (!edit_ftp_site(s, -1)) return;
        ftp_list[n_ftp++] = s;
    } else if (a == 1) {
        s = ftp_list[at_];
        if (!edit_ftp_site(s, at_)) return;
        ftp_list[at_] = s;
    } else {
        char q[80]; scpy(q, "Remove ", sizeof q); scat(q, e.name, sizeof q); scat(q, " from the list?", sizeof q);
        if (!confirm(q)) return;
        for (int i = at_; i + 1 < n_ftp; i++) ftp_list[i] = ftp_list[i + 1];
        n_ftp--; s.name[0] = 0;
    }
    write_ftp_sites();
    reload();
    for (unsigned i = 0; i < n_ents; i++) if (!strcmp(ents[i].name, s.name)) cur = i;
}

/* While a folder is read; nothing is shown when it is quick. */
void UceMenu::ftp_tick(void *arg, uint64_t)
{
    UceMenu &u = *static_cast<UceMenu *>(arg);
    u.box(6, 9, 28, 5);
    u.at(8, 10); u.fg = u.c_fg; u.out("Waiting for the server...");
    u.at(8, 12); u.out("RUN/STOP = Cancel");
    u.host.show();
}
/* ents[] for a place under "FTP:/". false: not read, and we are back at the
   servers. */
bool UceMenu::ftp_reload()
{
    read_ftp_sites();
    if (!at_servers(path)) {
        char err[230] = "";
        bool part = false;
        const int n = host.ftp_folder(path, ents, MAX_ENTS, &part, ftp_tick, this, err, sizeof err);
        if (n >= 0) {
            n_ents = unsigned(n);
            if (part && strcmp(path, ftp_told)) { scpy(ftp_told, path, sizeof ftp_told); ftp_part = true; }       /* once */
            return true;
        }
        const unsigned l0 = slen(path);
        if (iprefix(err, "This folder") && l0 > 7) {       /* back to the one above it */
            unsigned l1 = l0 - 1; while (l1 && path[l1 - 1] != '/') l1--;
            if (l1 > 5) { path[l1] = 0; scpy(ftp_error, err, sizeof ftp_error); cur = top = 0; return ftp_reload(); }
        }
        char was[sizeof path]; scpy(was, path, sizeof was);
        scpy(path, "FTP:/", sizeof path);
        if (icmp(err, "stopped") && !ftp_error[0]) scpy(ftp_error, err, sizeof ftp_error);
        cur = top = 0;
        const char *p = was + 5; unsigned l = 0; while (p[l] && p[l] != '/') l++;
        for (int i = 0; i < n_ftp; i++) if (slen(ftp_list[i].name) == l && !strncmp(ftp_list[i].name, p, l)) cur = unsigned(i);
    }
    n_ents = 0;
    for (; n_ents < unsigned(n_ftp); n_ents++) { UceEntry &e = ents[n_ents]; scpy(e.name, ftp_list[n_ents].name, sizeof e.name); e.dir = true; e.size = 0; e.mark = false; }
    UceEntry &e = ents[n_ents++]; scpy(e.name, ftp_add, sizeof e.name); e.dir = false; e.size = 0; e.mark = false;
    return false;
}
/* What reload() found out, once the list is on the screen. */
void UceMenu::ftp_messages()
{
    if (ftp_error[0]) { char m[230]; scpy(m, ftp_error, sizeof m); ftp_error[0] = 0; notice(m); }
    if (ftp_part) { ftp_part = false; notice("This folder has more than this list can show: too many files, or names that are too long."); }
}
/* A file on a server into Temp, to do something with it. full becomes its
   new path. */
bool UceMenu::ftp_fetch(char *full, unsigned max, const UceEntry &e)
{
    char to[120], err[230] = "";
    scpy(to, "Temp:/ftp/", sizeof to); 
    host.ftp_local_name(e.name, to + 10, 70);
    if (e.size > host.free_room("Temp:/")) { notice("This file is too large for Temp. Use Copy to... with another drive."); return false; }
    n_items = 1; work_name = e.name; work_item = 0; work_base = 0; work_all = uint64_t(e.size) + UceHost::FILE_WORK; work_verb = "Getting the file";
    work_tick(this, 0);
    const int r = host.copy_item(full, to, UceHost::COPY_REPLACE, work_tick, this, err, sizeof err);
    work_verb = nullptr;
    draw_browser();
    if (r) { if (icmp(err, "stopped")) notice(err); return false; }
    scpy(full, to, max);
    return true;
}
/* Files are written here only on the RAD's own drives. */
bool UceMenu::own_drive()
{
    if (!is_ftp(path)) return true;
    notice("New files go into the folder you are in. Open one on the SD card, a USB stick or Temp first.");
    return false;
}
