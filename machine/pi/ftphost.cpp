/* SPDX-License-Identifier: GPL-2.0-or-later
 * See ftphost.h. */
#include "ftphost.h"
#include "filetree.h"
#include "ucinet.h"
#include "../uci.h"
#include <circle/util.h>

static const char *folder(const char *path, char *out, unsigned max)      /* "Temp:/" is the drive itself */
{
    strncpy(out, path, max - 1); out[max - 1] = 0;
    const unsigned n = unsigned(strlen(out));
    if (n > 1 && out[n - 1] == '/' && out[n - 2] != ':') out[n - 1] = 0;
    return out;
}
struct Files : FtpFiles {
    FIL f; char part[264];
    static const char *why(FRESULT r) { const char *t = tree_text(r); return t && !strcmp(t, "exists") ? "There is a file with this name." : t; }
    const char *read_open(const char *p) override { return why(f_open(&f, p, FA_READ | FA_OPEN_EXISTING)); }
    int read(uint8_t *b, unsigned n) override { UINT got = 0; return f_read(&f, b, n, &got) == FR_OK ? int(got) : -1; }
    void read_close() override { f_close(&f); }
    const char *write_open(const char *p) override
    {
        if (strlen(p) + 6 > sizeof part) return "The folder names are too long.";
        strcpy(part, p); strcat(part, ".part");
        return why(f_open(&f, part, FA_WRITE | FA_CREATE_ALWAYS));
    }
    const char *write(const uint8_t *b, unsigned n) override
    {
        UINT put = 0;
        const FRESULT r = f_write(&f, b, n, &put);
        return r != FR_OK ? why(r) : put < n ? "The drive is full." : nullptr;
    }
    const char *write_close(const char *p, bool keep) override
    {
        FRESULT r = f_close(&f);
        if (keep && r == FR_OK) {
            r = f_unlink(p);
            if (r == FR_OK || r == FR_NO_FILE) r = f_rename(part, p);
            if (r == FR_OK) return nullptr;
        }
        f_unlink(part);
        return keep ? why(r) : nullptr;
    }
    int kind(const char *path) override
    {
        char p[264]; FILINFO i;
        folder(path, p, sizeof p);
        const unsigned n = unsigned(strlen(p));
        if (n && (p[n - 1] == ':' || p[n - 1] == '/')) return 1;
        return f_stat(p, &i) != FR_OK ? -1 : i.fattrib & AM_DIR ? 1 : 0;
    }
    const char *make(const char *p) override
    {
        const FRESULT r = f_mkdir(p);
        return r == FR_EXIST ? (kind(p) == 1 ? nullptr : "There is a file with this name.") : why(r);
    }
    const char *list(const char *path, FtpList &out) override
    {
        static FILINFO i; static ftp_ent e; DIR d; char p[264];
        FRESULT r = f_opendir(&d, folder(path, p, sizeof p));
        const char *w = why(r);
        while (!w && (r = f_readdir(&d, &i)) == FR_OK && i.fname[0]) {
            if (i.fattrib & (AM_HID | AM_SYS)) continue;
            if (strchr(i.fname, '?')) w = "The RAD cannot use the name of a file in this folder.";
            else if (strlen(i.fname) >= sizeof e.name) w = "The name of a file in this folder is too long.";
            else {
                strcpy(e.name, i.fname); e.folder = (i.fattrib & AM_DIR) != 0; e.kind = e.folder ? FTP_FOLDER : FTP_FILE; e.size = i.fsize;
                if (!out.add(e)) w = "There are too many files in this folder.";
            }
        }
        f_closedir(&d);
        if (!w && r != FR_OK) w = why(r);
        if (!w) out.sort();
        return w;
    }
    void remote_name(const char *local, char *out, unsigned max) override
    {
        unsigned n = 0;
        for (; *local; local++) {
            const uint8_t c = uint8_t(*local);
            const unsigned u = c < 0x80 ? c : ff_oem2uni(c, 850);
            if (n + 4 > max) break;
            if (u < 0x80) out[n++] = char(u ? u : '_');
            else if (u < 0x800) { out[n++] = char(0xc0 | u >> 6); out[n++] = char(0x80 | (u & 63)); }
            else { out[n++] = char(0xe0 | u >> 12); out[n++] = char(0x80 | (u >> 6 & 63)); out[n++] = char(0x80 | (u & 63)); }
        }
        out[n] = 0;
    }
};
static const FtpNet net = {
    [](unsigned h, const char *host, uint16_t port) { ucinet_open(h, true, host, port); },
    [](unsigned h) { const int s = ucinet_state(h); return s >= 0 ? s : s == UCI_NET_NOHOST ? -1 : -2; },
    [](unsigned h, uint8_t *b, unsigned n) {
        const int r = ucinet_recv(h, b, n);                /* always has room for a packet, as Circle wants */
        return r >= 0 ? r : r == UCI_NET_CLOSED ? -1 : -2;
    },
    ucinet_send, ucinet_unsent, ucinet_close, ucinet_peer, ucinet_step, ucinet_millis, UCINET_FTP, UCINET_FTP_DATA };
FtpClient &ftp_client()
{
    static Files files;
    static FtpClient c(net, files);
    return c;
}
