/* SPDX-License-Identifier: GPL-2.0-or-later
 * PC test for the UCE-style menu (pi/ucemenu.cpp).
 *   menu_test <chargen> <sd folder> <out prefix> KEYS...
 * KEYS: up down left right ret stop f1..f8 home del ins space cbm+x (C= x)
 *       a single character (quick search), "shot" (write out<prefix>N.ppm).
 *       text (print the screen), type:TEXT (each character a key).
 * C64ROMS=folder (basic.rom, kernal.rom, dos1541.rom): a real emulated C64
 * behind the menu, for the monitor; DRIVE=1 with its internal drive.
 * A shot is also written at the end. Actions only print what they would do. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <filesystem>
#include "../pi/ucemenu.h"
#include "../pi/ftpclient.h"
#include "../drive/drive.h"
extern "C" {
#include "../cart.h"
}
#include "../xsid.h"
extern "C" {      /* uci_net_host.c */
uint32_t hn_millis(void); void hn_open(unsigned, bool, const char *, uint16_t); int hn_state(unsigned);
int hn_recv(unsigned, uint8_t *, unsigned); int hn_send(unsigned, const uint8_t *, unsigned); void hn_close(unsigned); bool hn_peer(unsigned, char *);
}

static const unsigned pepto[16] = {
    0x000000, 0xffffff, 0x68372b, 0x70a4b2, 0x6f3d86, 0x588d43, 0x352879, 0xb8c76f,
    0x6f4f25, 0x433900, 0x9a6759, 0x444444, 0x6c6c6c, 0x9ad284, 0x6c5eb5, 0x959595,
};
static uint8_t frame_buf[544 * 768];
static UceMenu *ui;
static char **keys; static int nkeys, kpos, shots;
static const char *prefix, *sdroot, *typing;
static int aopt[6] = { 1, 1, 1, 1, 2, 0 }; static unsigned turbo_n = 1; static unsigned reu = 0; static bool jif = false, comp = false, drv = false, cart = false;

static void shot()
{
    char fn[512]; snprintf(fn, sizeof fn, "%s%d.ppm", prefix, shots++);
    FILE *f = fopen(fn, "wb");
    fprintf(f, "P6\n768 544\n255\n");
    for (int i = 0; i < 768 * 544; i++) { unsigned c = pepto[frame_buf[i] & 15]; fputc(c >> 16, f); fputc((c >> 8) & 255, f); fputc(c & 255, f); }
    fclose(f);
    printf("wrote %s\n", fn);
}

static void local(const char *p, char *out, size_t n)
{
    /* "SD:/a/b" -> sdroot/a/b, "USB0:/a" -> sdroot/a */
    const char *c = strstr(p, ":/");
    snprintf(out, n, "%s/%s", sdroot, c ? c + 2 : p);
}

/* The FTP client is the real one; the RAD's drives are the test folder. */
struct PcFiles : FtpFiles {
    FILE *f = nullptr; char part[700];
    const char *read_open(const char *p) override { char l[600]; local(p, l, sizeof l); f = fopen(l, "rb"); return f ? nullptr : "cannot open"; }
    int read(uint8_t *b, unsigned n) override { return int(fread(b, 1, n, f)); }
    void read_close() override { fclose(f); }
    const char *write_open(const char *p) override { char l[600]; local(p, l, sizeof l); snprintf(part, sizeof part, "%s.part", l); f = fopen(part, "wb"); return f ? nullptr : "cannot write"; }
    const char *write(const uint8_t *b, unsigned n) override { static uint64_t total; total += n; if (getenv("DISKFULL") && total > strtoull(getenv("DISKFULL"), nullptr, 0)) return "The drive is full."; fwrite(b, 1, n, f); return nullptr; }
    const char *write_close(const char *p, bool keep) override { char l[600]; local(p, l, sizeof l); fclose(f); if (!keep) { remove(part); return nullptr; } remove(l); return rename(part, l) ? "cannot rename" : nullptr; }
    int kind(const char *p) override { char l[600]; local(p, l, sizeof l); std::error_code e; const auto s = std::filesystem::status(l, e); return !std::filesystem::exists(s) ? -1 : std::filesystem::is_directory(s); }
    const char *make(const char *p) override { char l[600]; local(p, l, sizeof l); std::error_code e; std::filesystem::create_directory(l, e); return kind(p) == 1 ? nullptr : "cannot make"; }
    const char *list(const char *p, FtpList &o) override {
        char l[600]; local(p, l, sizeof l);
        for (auto &x : std::filesystem::directory_iterator(l)) { static ftp_ent e; snprintf(e.name, sizeof e.name, "%s", x.path().filename().string().c_str()); e.folder = x.is_directory(); e.kind = e.folder; e.size = e.folder ? 0 : x.file_size(); o.add(e); }
        o.sort(); return nullptr;
    }
    void remote_name(const char *s, char *o, unsigned n) override { snprintf(o, n, "%s", s); }
};
static unsigned hn_none(unsigned) { return 0; }
static void hn_poll() { }
static const FtpNet pcnet = { [](unsigned h, const char *n, uint16_t p) { hn_open(h, true, n, p); }, [](unsigned h) { const int s = hn_state(h); return s >= 0 ? s : s == -1001 ? -1 : -2; },
    [](unsigned h, uint8_t *b, unsigned n) { const int r = hn_recv(h, b, n); return r >= 0 ? r : r == -1000 ? -1 : -2; }, hn_send, hn_none, hn_close, hn_peer, hn_poll, hn_millis, 19, 20 };
static PcFiles pcfiles;
static FtpClient ftp(pcnet, pcfiles);

class TestHost : public UceHost {
public:
    /* STOPAT=bytes: RUN/STOP is pressed when so much is done. */
    static bool ftp_step(void *, uint64_t done) { static bool once; if (getenv("STOPAT") && done >= strtoull(getenv("STOPAT"), nullptr, 0) && !once) { once = true; return false; } return true; }
    static int why(const char *w, char *err, unsigned n) { if (!w) return 0; snprintf(err, n, "%s", w); printf("WHY %s\n", w); return -1; }
    void ftp_sites(const ftp_site *s, int n) override { ftp.sites(s, n); }
    void ftp_close() override { ftp.quit(); }
    void ftp_local_name(const char *r, char *o, unsigned n) override { FtpClient::local_name(r, o, n); }
    int ftp_folder(const char *p, UceEntry *o, unsigned max, bool *part, UceTick, void *, char *err, unsigned n) override {
        const FtpList *l; printf("FTP list %s\n", p);
        if (why(ftp.list(p, &l, ftp_step, nullptr), err, n)) return -1;
        unsigned c = 0; *part = l->skipped != 0;
        for (unsigned i = 0; i < l->n; i++) { if (c >= max || strlen(l->e[i].name) >= sizeof o->name) { *part = true; continue; } strcpy(o[c].name, l->e[i].name); o[c].dir = l->e[i].folder; o[c].mark = false; o[c++].size = uint32_t(l->e[i].size); }
        return int(c);
    }
    UceKey wait_key() override {
        UceKey k = { UK_NONE, 0, false };
        for (;;) {
            if (kpos >= nkeys) { shot(); exit(0); }
            if (typing) {
                const char c = *typing++; if (!*typing) typing = nullptr;
                k.code = c == ' ' ? UK_SPACE : UK_CHAR; k.ch = c; return k;
            }
            const char *s = keys[kpos++];
            if (!strncmp(s, "type:", 5)) { printf("%s\n", s); typing = s[5] ? s + 5 : nullptr; continue; }
            if (!strcmp(s, "shot")) { shot(); continue; }
            if (!strcmp(s, "text")) {               /* the screen as text (-fno-access-control) */
                for (int y = 0; y < UceMenu::H; y++) {
                    char l[41]; for (int x = 0; x < 40; x++) { const uint8_t c = ui->ch[y][x] & 0x7f; l[x] = c >= 32 && c < 127 ? char(c) : '-'; } l[40] = 0;
                    int n = 40; while (n && l[n - 1] == ' ') l[--n] = 0;
                    if (n) printf("|%s\n", l);
                }
                continue;
            }
            if (!strncmp(s, "cbm+", 4)) { k.cbm = true; s += 4; }
            if (!strcmp(s, "plug")) { sticks++; k.code = UK_DRIVES; } else if (!strcmp(s, "pull")) { sticks--; k.code = UK_DRIVES; }
            else if (!strcmp(s, "up")) k.code = UK_UP; else if (!strcmp(s, "down")) k.code = UK_DOWN;
            else if (!strcmp(s, "left")) k.code = UK_LEFT; else if (!strcmp(s, "right")) k.code = UK_RIGHT;
            else if (!strcmp(s, "ret")) k.code = UK_RETURN; else if (!strcmp(s, "stop")) k.code = UK_STOP;
            else if (!strcmp(s, "home")) k.code = UK_HOME; else if (!strcmp(s, "del")) k.code = UK_DEL;
            else if (!strcmp(s, "ins")) k.code = UK_INS; else if (!strcmp(s, "space")) k.code = UK_SPACE;
            else if (s[0] == 'f' && s[1] >= '1' && s[1] <= '8' && !s[2]) k.code = UK_F1 + (s[1] - '1');
            else if (s[0] && !s[1]) { k.code = UK_CHAR; k.ch = s[0]; }
            printf("key %s\n", keys[kpos - 1]);
            return k;
        }
    }
    /* Online search: real requests; Temp and SD are the test folder. */
    int web_get(const ws_server &s, const char *path, uint8_t **body, unsigned *len, UceTick tick, void *arg, char *err, unsigned n) override {
        static uint8_t buf[17 << 20]; static ws_http h; static char rq[3000];
        printf("GET %s:%d%s\n", s.host, s.port, path);
        const unsigned rl = ws_request(rq, sizeof rq, &s, path);
        if (!rl) { snprintf(err, n, "The address of this server is wrong."); return -1; }
        hn_open(0, true, s.host, (uint16_t)s.port);
        int st; while (!(st = hn_state(0))) { }
        if (st < 0) { hn_close(0); snprintf(err, n, "No connection to %s.", s.host); return -1; }
        hn_send(0, (const uint8_t *)rq, rl);
        ws_http_start(&h, buf, sizeof buf);
        int r = 0; uint8_t d[1500]; const uint32_t t0 = hn_millis();
        while (!r) {
            const int g = hn_recv(0, d, sizeof d);
            if (g > 0) r = ws_http_feed(&h, d, (unsigned)g);
            else if (g < 0) r = ws_http_closed(&h);
            else if (hn_millis() - t0 > 15000) r = -3;
        }
        hn_close(0); tick(arg, h.len);
        if (getenv("TICKSHOT")) shot();
        if (r != 1) { snprintf(err, n, "broken answer %d", r); return -1; }
        if (!ws_http_body(&h, err, n)) return -1;
        *body = h.buf; *len = h.len; return 0;
    }
    int write_file(const char *p, const uint8_t *d, unsigned len, char *err, unsigned n) override {
        char lp[600]; local(p, lp, sizeof lp);
        std::error_code e; std::filesystem::create_directories(std::filesystem::path(lp).parent_path(), e);
        FILE *f = fopen(lp, "wb"); if (!f) { snprintf(err, n, "cannot write"); return -1; }
        fwrite(d, 1, len, f); fclose(f); printf("WROTE %s %u\n", p, len); return 0;
    }
    void show() override { static const bool one = getenv("TVROWS") != nullptr; ui->render(frame_buf, 768, 0, one, 0, one ? 272 : 0); }
    bool sd_ok() override { return true; }
    const char *drive_name(unsigned i) override { static const char *const d[] = { "Temp", "Flash", "SD", "USB0", "USB1" }; return i < 3u + sticks ? d[i] : nullptr; }
    unsigned sticks = 1;
    const char *drive_problem(const char *n) override { return !strcmp(n, "USB1") ? "This stick is NTFS. Please use FAT32 or exFAT." : nullptr; }
    unsigned list_dir(const char *path, UceEntry *out, unsigned max) override {
        char lp[600]; local(path, lp, sizeof lp);
        DIR *d = opendir(lp); if (!d) return 0;
        unsigned n = 0; struct dirent *e;
        while ((e = readdir(d)) && n < max) {
            if (e->d_name[0] == '.') continue;
            char fp[900]; snprintf(fp, sizeof fp, "%s/%s", lp, e->d_name);
            struct stat st; if (stat(fp, &st)) continue;
            if (strlen(e->d_name) >= sizeof out[n].name) continue;
            strcpy(out[n].name, e->d_name); out[n].dir = S_ISDIR(st.st_mode); out[n].size = (uint32_t)st.st_size; n++;
        }
        closedir(d);
        return n;
    }
    int read_start(const char *p, uint8_t *b, unsigned max) override {
        char lp[600]; local(p, lp, sizeof lp);
        FILE *f = fopen(lp, "rb"); if (!f) return -1;
        const int n = int(fread(b, 1, max, f)); fclose(f); return n;
    }
    void pair_code(char *c, char *a, unsigned n) override { strcpy(c, "123456"); snprintf(a, n, "http://192.168.1.162/"); }
    int run_prg(const char *p, bool run, char *, unsigned) override { printf("ACTION %s %s\n", run ? "run" : "load", p); return 0; }
    int insert_tape(const char *p, bool run, char *, unsigned) override {
        printf("ACTION tape %s run %d\n", p, run);
        static uint8_t d[1 << 20]; char full[300]; snprintf(full, sizeof full, "build/tap/sd/%s", strrchr(p, '/') + 1);
        FILE *f = fopen(full, "rb"); if (!f) return 0;
        const unsigned n = (unsigned)fread(d, 1, sizeof d, f); fclose(f);
        char err[64]; return tape_insert(d, n, 985248, err, sizeof err);
    }
    void tape(int op) override { printf("ACTION tape op %d\n", op); if (op == TAPE_FORWARD) tape_seek(60000, 0); if (op == TAPE_PLAY) tape_play(true, 0); }
    int play_mod(const char *p, char *, unsigned) override { printf("ACTION mod %s\n", p); return 0; }
    int play_sid(const char *p, unsigned song, char *, unsigned) override { printf("ACTION sid %s song %u\n", p, song); return 0; }
    int mount_disk(const char *p, bool run, char *, unsigned) override { printf("ACTION mount%s %s on %d\n", run ? "+run" : "", p, unit); drv = true; if (unit) drv2 = true; return 0; }
    int attach_crt(const char *p, char *, unsigned) override { printf("ACTION crt %s\n", p); cart = true; return 0; }
    void reset_c64() override { printf("ACTION reset\n"); }
    void reboot_c64() override { printf("ACTION reboot\n"); }
    void release_bus() override { printf("ACTION release\n"); }
    bool cart_present() override { return cart; }
    bool cart_freezer() override { return cart && !getenv("NOFREEZE"); }
    void cart_name(char *o, unsigned n) override { snprintf(o, n, "Test cart"); }
    void cart_freeze() override { printf("ACTION freeze\n"); }
    int save_memory(int what, const char *p, char *, unsigned) override { printf("ACTION save memory %d %s\n", what, p); return 0; }
    int load_reu(const char *p, uint32_t o, char *, unsigned) override { printf("ACTION load reu %s at %u\n", p, (unsigned)o); return 300000; }
    int io_map(c64_io_user *u, int) override {
        if (getenv("NOIO")) return 0;
        static const c64_io_user t[] = { { "Cartridge", 0xde00, 0xdeff, 0, "" }, { "Cartridge", 0xdf00, 0xdfff, 0, "" }, { "REU", 0xdf00, 0xdf0a, 2, "Cartridge" },
            { "Command Interface", 0xdf18, 0xdf1f, 2, "Cartridge" }, { "Ultimate Audio", 0xdf20, 0xdfff, 2, "Cartridge" }, { "Emulated SID 2", 0xd420, 0xd43f, 0, "" } };
        memcpy(u, t, sizeof t); return 6; }
    bool mon_write(int s, uint32_t a, uint8_t v) override { return c64_mon_write(s, a, v); }
    bool net_now(char *a, char *m, char *g, char *d) override {
        if (getenv("NONET")) return false;
        strcpy(a, "192.168.1.162"); strcpy(m, "255.255.255.0"); strcpy(g, "192.168.1.1"); strcpy(d, "192.168.1.1"); return true; }
    bool cart_flash() override { return !getenv("NOFLASH"); }
    void log_text(char *o, unsigned n) override { snprintf(o, n, "First line\nnet: a longer message that does not fit into one line of the menu\nlast\n"); }
    void cart_remove() override { printf("ACTION remove cart\n"); cart = false; }
    bool drive_available() override { return true; }
    bool dd = false;
    bool set_dolphin(bool on, char *err, unsigned n) override { printf("ACTION dolphin %d\n", on); if (on && getenv("NODD")) { snprintf(err, n, "DolphinDOS 2 needs two files on the SD card."); return false; } dd = on; return true; }
    bool dolphin() override { return dd; }
    void set_bus_share(bool on) override { printf("ACTION share %d\n", on); }
    void set_printer(const UceSettings *s) override { printf("ACTION printer %d no %d type %d output %d lf %d\n", s->printer, s->printer_number, s->printer_type, s->printer_output, s->printer_lf); }
    bool printer_eject(char *t, unsigned n) override { snprintf(t, n, "%s", getenv("NOPAGE") ? "" : "print-001.png"); return !getenv("BADPAGE"); }
    void set_modem(int m, int at) override { printf("ACTION modem %d at %d\n", m, at); }
    bool drive_emulated() override { return unit ? drv2 : drv; } bool drv2 = false;
    void set_drive_emulated(bool on) override { printf("ACTION drive %d of %d\n", on, unit); if (unit) { drv2 = on; if (on) drv = true; } else drv = on; }
    void disk_name(char *o, unsigned n) override { snprintf(o, n, "%s", drv ? "test.d64" : ""); }
    bool disk_changed() override { return getenv("CHANGED") != nullptr; }
    bool disk_busy() override { return false; }
    const char *disk_file() override { return getenv("DISKFILE") ? getenv("DISKFILE") : ""; }
    int disk_dir(const char *p, char *text, unsigned max, char *err, unsigned n) override {
        static uint8_t d[1100000]; const int l = read_start(p, d, sizeof d);
        return l < 0 ? -1 : disk_directory(d, unsigned(l), text, max, err, n);
    }
    int rename_file(const char *a, const char *b, bool dir, char *err, unsigned n) override {
        printf("ACTION rename '%s' '%s' folder %d\n", a, b, dir);
        if (FtpClient::is(a)) return why(ftp.rename(a, b, ftp_step, nullptr), err, n);
        if (getenv("EXISTS")) { snprintf(err, n, "exists"); return -1; }
        char x[600], y[600]; local(a, x, sizeof x); local(b, y, sizeof y);
        return rename(x, y);
    }
    /* Copies and deletes are only printed (filetree_test.cpp does them).
       BAD=text: fails for paths with it; ROOM=n: free bytes; EXISTS. */
    int measure(const char *p, const char *to, UceTotal *t, char *err, unsigned n) override {
        char lp[600]; local(p, lp, sizeof lp);
        if (*to && getenv("LONG")) { snprintf(err, n, "x: The folder names are too long."); return -1; }
        if (FtpClient::is(p)) return why(ftp.count(p, &t->files, &t->folders, &t->bytes, ftp_step, nullptr), err, n);
        const uint64_t b0 = t->bytes;
        if (!std::filesystem::is_directory(lp)) { t->files++; t->bytes += std::filesystem::file_size(lp); }
        else { t->folders++; for (auto &e : std::filesystem::recursive_directory_iterator(lp)) if (e.is_directory()) t->folders++; else { t->files++; t->bytes += e.file_size(); } }
        t->room += t->bytes - b0;
        return 0;
    }
    uint64_t free_room(const char *) override { return getenv("ROOM") ? strtoull(getenv("ROOM"), nullptr, 0) : 1ull << 40; }
    bool may_change(const char *p, bool dir) override { if (FtpClient::is(p)) return ftp.may_change(p); return strcmp(p, "SD:/flash") && (dir || strcmp(p, "SD:/config.txt")); }
    int item(const char *a, UceTick tick, void *arg, char *err, unsigned n) {
        UceTotal t = { 0, 0, 0, 0 }; measure(a, "", &t, err, n);
        tick(arg, t.bytes / 2); if (getenv("TICKSHOT")) shot();
        const char *bad = getenv("BAD");
        if (bad && strstr(a, bad)) { snprintf(err, n, "%s", getenv("WHY") ? getenv("WHY") : "stopped"); return -1; }
        return 0;
    }
    int copy_item(const char *a, const char *b, int over, UceTick tick, void *arg, char *err, unsigned n) override {
        printf("ACTION copy '%s' '%s' over %d\n", a, b, over);
        if (FtpClient::is(a) || FtpClient::is(b)) { const int r = why(ftp.copy(a, b, over, ftp_step, nullptr), err, n); tick(arg, 1); return r; }
        if (!over && getenv("EXISTS")) { snprintf(err, n, "exists"); return -1; }
        return item(a, tick, arg, err, n);
    }
    int delete_item(const char *a, UceTick tick, void *arg, char *err, unsigned n) override {
        printf("ACTION delete '%s'\n", a);
        if (FtpClient::is(a)) return why(ftp.remove(a, ftp_step, nullptr), err, n);
        return item(a, tick, arg, err, n);
    }
    int blank_disk(const char *p, const char *name, bool over, char *err, unsigned n) override {
        printf("ACTION blank '%s' '%s' over %d\n", p, name, over);
        if (!over && getenv("EXISTS")) { snprintf(err, n, "exists"); return -1; }
        return 0;
    }
    int save_disk(const char *to, bool over, char *err, unsigned n) override {
        printf("ACTION save '%s' over %d\n", to, over);
        if (!over && getenv("EXISTS")) { snprintf(err, n, "exists"); return -1; }
        return 0;
    }
    bool prot = false;
    void protect_disk(bool on) override { printf("ACTION protect %d on %d\n", on, unit); prot = on; }
    bool disk_protected() override { return prot; }
    void unmount_disk() override { printf("ACTION unmount %d\n", unit); }
    void drive_reset() override { printf("ACTION drive reset %d\n", unit); }
    bool drive_1581() override { return is81; } bool is81 = false;
    void set_drive_number(int n) override { printf("ACTION drive number %d of %d\n", n, unit); }
    unsigned reu_kb() override { return reu; }
    void set_reu_kb(unsigned kb) override { printf("ACTION reu %u\n", kb); reu = kb; }
    unsigned turbo() override { return turbo_n; }
    bool uci_on = true;
    bool uci_enabled() override { return uci_on; }
    void set_uci(bool on) override { printf("ACTION uci %d\n", on); uci_on = on; }
    int audio_opt(int w) override { return aopt[w]; }
    void set_audio_opt(int w, int v) override { printf("ACTION audio %d = %d\n", w, v); aopt[w] = v; }
    const char *cia_names() override { return "new, new"; }
    void set_cia_type(int v) override { printf("ACTION cia %d\n", v); }
    int set_rom(int slot, const char *src, char *, unsigned) override { printf("ACTION rom %d = %s\n", slot, src); scpy_(ui->settings.rom[slot], src); return 0; }
    static void scpy_(char *d, const char *s) { snprintf(d, 64, "%s", s); }
    int copy_drive_rom(int d, char *, unsigned) override { printf("ACTION copy drive rom %d\n", d); return 0; }
    bool own_rom(int slot) override { return slot != 2; }
    const char *default_rom(int) override { return "Stock"; }
    bool roms_built_in() override { return true; }
    void set_sids(const UceSettings &s) override { printf("ACTION sids %04X split %d\n", s.sid2_addr, s.sid_split); xsid_set(uint16_t(s.sid2_addr), unsigned(s.sid_split), s.sid_mirror != 0); }
    int sid2_test() override { return aopt[5] == 2 ? 1 : aopt[5] == 1 ? 2 : 0; }
    const char *power_warning() override { return getenv("LOWPOWER") ? "Low voltage has been detected since power-on. Use a stronger 5 V supply or fewer USB devices." : nullptr; }
    void set_turbo(unsigned n) override { printf("ACTION turbo %u\n", n); turbo_n = n; }
    int tmode = 1; bool badl = false;
    int turbo_mode() override { return tmode; }
    void set_turbo_mode(int m) override { printf("ACTION turbo mode %d\n", m); tmode = m; }
    bool badline() override { return badl; }
    void set_badline(bool on) override { printf("ACTION badline %d\n", on); badl = on; }
    bool jiffy_available() override { return getenv("JIFFY") != nullptr; }
    bool jiffy() override { return jif; }
    void set_jiffy(bool on) override { printf("ACTION jiffy %d\n", on); jif = on; }
    bool composite() override { return comp; }
    void set_composite(bool on) override { printf("ACTION composite %d\n", on); comp = on; }
    void set_columns80(bool on) override { printf("ACTION columns80 %d\n", on); c80 = on; }
    int c80 = 0;
    void set_time(bool ask) override { printf("ACTION time ask %d\n", ask); }
    void time_text(char *o, unsigned n) override { snprintf(o, n, "%s", ui->settings.net_time ? "2026-12-24 17:05:12" : "Off"); }
    int columns80() override { return getenv("NOC80") ? -1 : c80; }
    bool composite_out() override { return false; }
    bool set_tv_out(int kind, char *, unsigned) override { printf("ACTION tv out %d\n", kind); return true; }
    const char *video_now() override { return c64_ntsc ? "NTSC" : "PAL"; }
    void set_c64_video(bool on) override { printf("ACTION c64 video %d\n", on); }
    void set_hdmi_sync(bool on) override { printf("ACTION hdmi sync %d\n", on); }
    const char *network_key() override { return "0123456789abcdef0123456789abcdef"; }
    bool info_line(unsigned n, char *o, unsigned m) override {
        static const char *l[] = { "K-Core Fusion 64 2.22 (PC test)", "Raspberry Pi 3B+, PAL C64", "SD card: ok", "Network: 192.168.1.162" };
        if (n >= 4) return false; snprintf(o, m, "%s", l[n]); return true;
    }
    const char *version() override { return "2.22"; }
    bool save_settings(const UceSettings *s) override {
        char t[2048]; uce_settings_write(s, t, sizeof t); printf("ACTION save settings:\n%s", t); return true;
    }
};

/* The C64 behind the menu, with no keys pressed. */
static uint8_t io_rd(void *, uint16_t a, uint64_t) { return a >= 0xdc00 ? 0xff : 0; }
static void io_wr(void *, uint16_t a, uint8_t v, uint64_t) { if (getenv("IOLOG")) printf("IO %04X=%02X\n", a, v); }
static void io_ln(void *, bool *i, bool *n) { *i = *n = false; }
static bool machine;
static void c64_start(const uint8_t *chargen)
{
    const char *dir = getenv("C64ROMS"); if (!dir) return;
    static uint8_t b[8192], k[8192], d[16384];
    const struct { const char *n; uint8_t *p; unsigned l; } r[] = { { "basic.rom", b, 8192 }, { "kernal.rom", k, 8192 }, { "dos1541.rom", d, 16384 } };
    for (auto &x : r) { char fn[600]; snprintf(fn, sizeof fn, "%s/%s", dir, x.n); FILE *f = fopen(fn, "rb"); if (!f || fread(x.p, 1, x.l, f) != x.l) { printf("%s?\n", fn); exit(1); } fclose(f); }
    static const c64_io io = { io_rd, io_wr, io_ln, nullptr };
    c64_init(b, k, chargen, &io);
    if (getenv("DRIVE")) { drive_init(d); c64_reset(); c64_set_drive(true); drv = true; }
    if (const char *c = getenv("CRTFILE")) {
        static uint8_t buf[1 << 21]; char err[80]; FILE *f = fopen(c, "rb"); const unsigned n = f ? unsigned(fread(buf, 1, sizeof buf, f)) : 0; if (f) fclose(f);
        if (cart_attach_crt(buf, n, err, sizeof err)) { printf("crt: %s\n", err); exit(1); }
        c64_reset();
    }
    if (getenv("REU")) reu_set_size(unsigned(atoi(getenv("REU"))));
    for (int i = 0; i < 200; i++) c64_run_frame(100000);
    machine = true;
}
static void c64_goes_on()
{
    if (!machine) return;
    for (int i = 0; i < 100; i++) c64_run_frame(100000);
    printf("C64 at %04X%s\n", c64_get_stats()->pc, c64_get_stats()->jammed ? " JAMMED" : "");
    for (int y = 0; y < 25; y++) {
        char l[41]; for (int x = 0; x < 40; x++) { uint8_t c = c64_ram()[1024 + y * 40 + x] & 0x7f; l[x] = char(c < 32 ? c + 64 : c); } l[40] = 0;
        int n = 40; while (n && l[n - 1] == ' ') l[--n] = 0;
        if (n) printf("|%s\n", l);
    }
}

int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage: menu_test chargen sdfolder outprefix keys...\n"); return 1; }
    static uint8_t font[4096];
    FILE *f = fopen(argv[1], "rb"); if (!f || fread(font, 1, 4096, f) != 4096) { fprintf(stderr, "chargen?\n"); return 1; }
    fclose(f);
    sdroot = argv[2]; prefix = argv[3]; keys = argv + 4; nkeys = argc - 4;
    c64_start(font);
    TestHost h; cart = getenv("CART") != nullptr;
    UceMenu m(h, font);
    ui = &m;
    const char *sch = getenv("SCHEME"); if (sch) m.settings.scheme = atoi(sch);
    for (;;) { bool r = m.run(); printf("menu closed (restarted=%d)\n", r); c64_goes_on(); }
}
