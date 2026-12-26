/* SPDX-License-Identifier: GPL-2.0-or-later
 * See ftpdhost.h. */
#include "ftpdhost.h"
#include "ftpserver.h"
#include "filetree.h"
#include "ucinet.h"
#include "../uci.h"
#include <circle/sched/scheduler.h>
#include <circle/sched/task.h>
#include <circle/util.h>

static FtpdHost host;

/* FatFs has names in the DOS character set, FTP in UTF-8. */
static bool to_dos(const char *s, char *o, unsigned max)
{
    unsigned n = 0;
    while (*s) {
        u32 c = u8(*s++);
        if (c >= 0x80) {
            unsigned more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
            if (!more) return false;
            for (c &= 0x3f >> more; more--; s++) { if ((u8(*s) & 0xc0) != 0x80) return false; c = c << 6 | (u8(*s) & 0x3f); }
            c = c < 0x10000 ? ff_uni2oem(c, 850) : 0;
            if (!c || c > 0xff) return false;
        }
        if (n + 1 >= max) return false;
        o[n++] = char(c);
    }
    o[n] = 0;
    return true;
}
static void to_utf8(const char *s, char *o, unsigned max)
{
    unsigned n = 0;
    for (; *s && n + 4 < max; s++) {
        const unsigned u = u8(*s) < 0x80 ? u8(*s) : ff_oem2uni(u8(*s), 850);
        if (u < 0x80) o[n++] = char(u ? u : '?');
        else if (u < 0x800) { o[n++] = char(0xc0 | u >> 6); o[n++] = char(0x80 | (u & 63)); }
        else { o[n++] = char(0xe0 | u >> 12); o[n++] = char(0x80 | (u >> 6 & 63)); o[n++] = char(0x80 | (u & 63)); }
    }
    o[n] = 0;
}
static int days(int y, int m, int d)                       /* from 1970 */
{
    if (m <= 2) { y--; m += 12; }
    return 365 * y + y / 4 - y / 100 + y / 400 + (153 * (m - 3) + 2) / 5 + d - 1 - 719468;
}
static void entry(const FILINFO &i, FtpdEntry *e)
{
    to_utf8(i.fname, e->name, sizeof e->name);
    e->folder = (i.fattrib & AM_DIR) != 0; e->size = i.fsize;
    const unsigned d = i.fdate, t = i.ftime;
    FtpdEntry::Time &l = e->local, &u = e->utc;
    l.year = u16(1980 + (d >> 9)); l.month = u8(d >> 5 & 15); l.day = u8(d & 31);
    if (l.month < 1 || l.month > 12 || !l.day) { l.month = l.day = 1; }
    l.hour = u8(t >> 11); l.minute = u8(t >> 5 & 63); l.second = u8((t & 31) * 2);
    s64 s = s64(days(l.year, l.month, l.day)) * 86400 + l.hour * 3600 + l.minute * 60 + l.second;
    s -= host.offset(host.k, u64(s)) * 60;
    const unsigned in = unsigned(s % 86400);
    int z = int(s / 86400) + 719468;                       /* back to a date */
    const int era = z / 146097, doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153, mo = mp < 10 ? mp + 3 : mp - 9;
    u.year = u16(yoe + era * 400 + (mo <= 2)); u.month = u8(mo); u.day = u8(doy - (153 * mp + 2) / 5 + 1);
    u.hour = u8(in / 3600); u.minute = u8(in / 60 % 60); u.second = u8(in % 60);
}

struct Drives : FtpdFiles {
    FIL f[FTPD_SESSIONS]; DIR d[FTPD_SESSIONS];
    char folder[FTPD_SESSIONS][FTPD_PATH + 8], part[FTPD_SESSIONS][FTPD_PATH + 8];     /* part "": it goes into the file itself */
    char p[FTPD_PATH + 8], q[FTPD_PATH + 8];
    FILINFO info;
    const char *name = "This name cannot be used here.";
    static const char *why(FRESULT r)
    {
        const char *t = tree_text(r);
        return t && !strcmp(t, "exists") ? "There is already something with this name." : t;
    }
    const char *drive(unsigned i) override { return host.drive(host.k, i); }
    int stat(const char *path, FtpdEntry *e) override
    {
        const char *c = strchr(path, ':');
        if (!to_dos(path, p, sizeof p) || !c) return 0;
        if (!c[2]) { memset(e, 0, sizeof *e); e->folder = true; e->local.year = e->utc.year = 1980; e->local.month = e->local.day = e->utc.month = e->utc.day = 1; return 1; }
        if (f_stat(p, &info) != FR_OK) return 0;
        entry(info, e);
        return 1;
    }
    bool may_read(const char *path) override { return to_dos(path, p, sizeof p) && host.may_read(host.k, p); }
    bool may_change(const char *path, bool dir) override { return to_dos(path, p, sizeof p) && host.may_change(host.k, p, dir); }
    const char *dir_open(unsigned s, const char *path) override
    {
        if (!to_dos(path, folder[s], sizeof folder[s])) return name;
        return why(f_opendir(&d[s], folder[s]));
    }
    int dir_next(unsigned s, FtpdEntry *e) override
    {
        for (;;) {
            if (f_readdir(&d[s], &info) != FR_OK) return -1;
            if (!info.fname[0]) return 0;
            if (info.fattrib & (AM_HID | AM_SYS)) continue;
            if (!(info.fattrib & AM_DIR)) {                /* not what nobody may read */
                const unsigned n = strlen(folder[s]);
                if (n + strlen(info.fname) + 2 > sizeof p) continue;
                strcpy(p, folder[s]);
                if (p[n - 1] != '/') strcat(p, "/");
                strcat(p, info.fname);
                static FILINFO keep; keep = info;
                if (!host.may_read(host.k, p)) continue;
                info = keep;
            }
            entry(info, e);
            return 1;
        }
    }
    void dir_close(unsigned s) override { f_closedir(&d[s]); }
    const char *read_open(unsigned s, const char *path, uint64_t at) override
    {
        if (!to_dos(path, p, sizeof p)) return name;
        FRESULT r = f_open(&f[s], p, FA_READ | FA_OPEN_EXISTING);
        if (r == FR_OK && at && (r = f_lseek(&f[s], at)) != FR_OK) f_close(&f[s]);
        return why(r);
    }
    int read(unsigned s, uint8_t *b, unsigned n) override { UINT got = 0; return f_read(&f[s], b, n, &got) == FR_OK ? int(got) : -1; }
    void read_close(unsigned s) override { f_close(&f[s]); }
    const char *write_open(unsigned s, const char *path, bool fresh, uint64_t at) override
    {
        if (!to_dos(path, folder[s], sizeof folder[s])) return name;
        strcpy(part[s], fresh ? folder[s] : "");
        if (fresh) { strcat(part[s], ".part"); return why(f_open(&f[s], part[s], FA_WRITE | FA_CREATE_ALWAYS)); }
        FRESULT r = f_open(&f[s], folder[s], FA_WRITE | FA_OPEN_EXISTING);
        if (r == FR_OK && ((r = f_lseek(&f[s], at)) != FR_OK || (r = f_truncate(&f[s])) != FR_OK)) f_close(&f[s]);
        return why(r);
    }
    const char *write(unsigned s, const uint8_t *b, unsigned n) override
    {
        UINT put = 0;
        const FRESULT r = f_write(&f[s], b, n, &put);
        return r != FR_OK ? why(r) : put < n ? "The drive is full." : nullptr;
    }
    const char *write_close(unsigned s, bool keep) override
    {
        FRESULT r = f_close(&f[s]);
        if (!part[s][0]) return why(r);
        if (keep && r == FR_OK) {
            r = f_unlink(folder[s]);
            if (r == FR_OK || r == FR_NO_FILE) r = f_rename(part[s], folder[s]);
            if (r == FR_OK) return nullptr;
        }
        f_unlink(part[s]);
        return keep ? why(r) : nullptr;
    }
    const char *make(const char *path) override { return to_dos(path, p, sizeof p) ? why(f_mkdir(p)) : name; }
    const char *remove(const char *path) override
    {
        if (!to_dos(path, p, sizeof p)) return name;
        const FRESULT r = f_unlink(p);
        return r == FR_DENIED ? "It is not empty, or write-protected." : why(r);
    }
    const char *rename(const char *from, const char *to) override
    {
        if (!to_dos(from, p, sizeof p) || !to_dos(to, q, sizeof q)) return name;
        const FRESULT r = f_rename(p, q);
        if (r == FR_OK) host.moved(host.k, p, q);
        return why(r);
    }
};

static const FtpdNet net = {
    ucinet_listen, ucinet_unlisten,
    [](unsigned l, unsigned h) { return ucinet_accept(l, UCINET_FTPD + h); },
    [](unsigned h, const char *ip, uint16_t port) { ucinet_open(UCINET_FTPD + h, true, ip, port); },
    [](unsigned h) { return ucinet_state(UCINET_FTPD + h); },
    [](unsigned h, uint8_t *b, unsigned n) { const int r = ucinet_recv(UCINET_FTPD + h, b, n); return r >= 0 ? r : r == UCI_NET_CLOSED ? -1 : -2; },
    [](unsigned h, const uint8_t *b, unsigned n) { return ucinet_send(UCINET_FTPD + h, b, n); },
    [](unsigned h) { return ucinet_unsent(UCINET_FTPD + h); },
    [](unsigned h) { ucinet_close(UCINET_FTPD + h); },
    [](unsigned h, char ip[16]) { return ucinet_peer(UCINET_FTPD + h, ip); },
    [](uint8_t ip[4]) { uint8_t mac[6], a[12]; ucinet_info(mac, a); memcpy(ip, a, 4); },
    ucinet_millis };

class FtpdTask : public CTask {
public:
    FtpdTask() { SetName("ftpd"); }
    void Run() override
    {
        Drives *files = new Drives;
        FtpServer *server = new FtpServer(net, *files);
        for (;;) {
            if (server->step(*host.on != 0, host.password)) CScheduler::Get()->Yield();
            else CScheduler::Get()->MsSleep(server->sessions() ? 5 : 50);
        }
    }
};
void ftpd_start(const FtpdHost &h) { host = h; new FtpdTask; }
