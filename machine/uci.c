/* SPDX-License-Identifier: GPL-2.0-or-later
 * UCI commands (see uci.h), run on core 0. Targets 1 and 2 are two
 * independent file systems ("DOS"), each with a current directory, one open
 * file and one directory listing. The C64 sees "/SD/..." for the SD card,
 * "/USB0" to "/USB3" for USB sticks, "/Temp" for a RAM disk that is empty at
 * power-on, and "/Flash" for the SD card's folder flash. Target 3 is
 * in uci-net.c, target 4 in uci-ctrl.c, target 6 (HTTP) in uci-http.c. */
#include "uci.h"
#include "drive/drive.h"
#include <string.h>

extern uint8_t *c64_reu_ram(void);

uci_shared uci;
uci_stats uci_stat;
static const uci_host *H;

/* ---- answers ---- */
static void stat_s(const char *s)
{
    unsigned n = (unsigned)strlen(s);
    if (n > UCI_STAT_MAX - 1) n = UCI_STAT_MAX - 1;
    memcpy(uci.stat, s, n); uci.stat_len = n;
}
static void resp_s(const char *s) { const unsigned n = (unsigned)strlen(s); memcpy(uci.resp, s, n); uci.resp_len = n; }
#define ST_OK        "00,OK"
#define ST_EMPTY     "01,DIRECTORY EMPTY"
#define ST_TRUNC     "02,REQUEST TRUNCATED"
#define ST_UNKNOWN   "21,UNKNOWN COMMAND"
#define ST_NODATA    "81,NOT IN DATA MODE"
#define ST_NOFILE    "82,FILE NOT FOUND"
#define ST_NODIR     "83,NO SUCH DIRECTORY"
#define ST_NOCLOSE   "84,NO FILE TO CLOSE"
#define ST_NOTOPEN   "85,NO FILE OPEN"
#define ST_CANTDIR   "86,CAN'T READ DIRECTORY"
#define ST_INTERNAL  "87,INTERNAL ERROR"
#define ST_NOINFO    "88,NO INFORMATION AVAILABLE"
#define ST_NOTDISK   "89,NOT A DISK IMAGE"
#define ST_NODRIVE   "90,DRIVE NOT PRESENT"
#define ST_BADIMAGE  "91,INCOMPATIBLE IMAGE"
#define ST_NOTIMPL   "99,FUNCTION NOT IMPLEMENTED"

/* FatFs result numbers. */
enum { R_OK = 0, R_INT = 2, R_NOFILE = 4, R_NOPATH = 5, R_NAME = 6, R_DENIED = 7, R_EXIST = 8, R_FULL = 7 };
static const char *res_name(int r)
{
    static const char *const n[] = {
        "OK!", "DISK ERROR", "INTERNAL ERROR", "DEVICE NOT READY", "FILE DOESN'T EXIST",
        "PATH DOESN'T EXIST", "INVALID NAME", "ACCESS DENIED", "FILE EXISTS", "INVALID OBJECT",
        "WRITE PROTECTED", "INVALID DRIVE", "NOT ENABLED", "NO FILESYSTEM", "MAKE FILESYSTEM ABORTED",
        "I/O TIMEOUT", "LOCKED", "OUT OF MEMORY", "OUT OF MEMORY", "INVALID NAME",
    };
    return r >= 0 && r < (int)(sizeof n / sizeof n[0]) ? n[r] : "UNKNOWN ERROR";
}
static void stat_res(int r) { stat_s(r == R_OK ? ST_OK : res_name(r)); }

/* ---- small helpers ---- */
static char lc(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
static int ncmp(const char *a, const char *b)          /* ignoring case */
{
    while (*a && lc(*a) == lc(*b)) { a++; b++; }
    return (uint8_t)lc(*a) - (uint8_t)lc(*b);
}
static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static char *put_hex6(char *o, uint32_t v)
{
    for (int s = 20; s >= 0; s -= 4) *o++ = "0123456789ABCDEF"[(v >> s) & 15];
    return o;
}
static char *put_dec(char *o, unsigned v, unsigned digits)
{
    for (unsigned i = digits; i-- > 0; v /= 10) o[i] = (char)('0' + v % 10);
    return o + digits;
}
static char *put_str(char *o, const char *s) { while (*s) *o++ = *s++; return o; }
static const char *ext_of(const char *name)
{
    const char *e = "";
    for (; *name; name++) if (*name == '.') e = name + 1; else if (*name == '/') e = "";
    return e;
}

/* ---- paths ---- */
#define PATH_MAX_ 300
/* base (ends in "/") + rel -> out, always starting and ending with "/". */
static bool path_join(const char *base, const char *rel, char *out)
{
    unsigned n = 0;
    out[n++] = '/';
    for (int part = 0; part < 2; part++) {
        const char *p = part ? rel : base;
        if (!part && (rel[0] == '/' || rel[0] == '\\')) continue;
        while (*p) {
            while (*p == '/' || *p == '\\') p++;
            const char *e = p;
            while (*e && *e != '/' && *e != '\\') e++;
            const unsigned l = (unsigned)(e - p);
            if (!l) break;
            if (l == 2 && p[0] == '.' && p[1] == '.') {
                if (n > 1) { n--; while (out[n - 1] != '/') n--; }
            } else if (!(l == 1 && p[0] == '.')) {
                if (n + l + 2 > PATH_MAX_) return false;
                memcpy(out + n, p, l); n += l;
                out[n++] = '/';
            }
            p = e;
        }
    }
    out[n] = 0;
    return true;
}
/* "/SD/dir/" -> "SD:/dir". False for the root, which only lists volumes,
   and for volumes that do not exist. */
static bool host_path(const char *p, char *out)
{
    char vol[8]; unsigned n = 0;
    if (*p == '/') p++;
    while (*p && *p != '/') { if (n >= sizeof vol - 1) return false; vol[n++] = lc(*p++); }
    vol[n] = 0;
    char *o = out;
    if (!strcmp(vol, "flash")) {
        o = put_str(o, "SD:/flash");
        *o = 0;
        uci_finfo fi;
        static bool made;
        if (!made && H->stat(out, &fi) != R_OK) H->mkdir(out);
        made = true;
    } else if (!strcmp(vol, "sd")) {
        o = put_str(o, "SD:");
    } else if (!strcmp(vol, "temp")) {
        o = put_str(o, "TEMP:");
    } else if (n == 4 && !memcmp(vol, "usb", 3) && vol[3] >= '0' && vol[3] <= '3') {
        o = put_str(o, "USB0:"); o[-2] = vol[3];
    } else {
        return false;
    }
    o = put_str(o, p);
    if (o[-1] == '/') o--;
    if (o[-1] == ':') *o++ = '/';
    *o = 0;
    return true;
}

/* ---- the two file systems ---- */
#define DIR_MAX 4096
#define DIR_POOL (256u << 10)
typedef struct {
    char cwd[PATH_MAX_ + 4];
    bool open;
    char file[PATH_MAX_ + 8];           /* host path of the open file */
    enum { D_IDLE, D_FILE, D_DIR } mode;
    uint32_t remaining;
    uint32_t n, index, used;
    char *ent[DIR_MAX];                 /* attribute byte, then the name */
    char pool[DIR_POOL];
} dos_t;
static dos_t dos[2];

static void dos_close(dos_t *d) { if (d->open) { H->close((unsigned)(d - dos)); d->open = false; } }

static bool resolve(dos_t *d, const char *name, char *out)
{
    char t[PATH_MAX_ + 4];
    return path_join(d->cwd, name, t) && host_path(t, out);
}

static void dir_add(dos_t *d, uint8_t attrib, const char *name)
{
    const unsigned l = (unsigned)strlen(name);
    if (d->n >= DIR_MAX || d->used + l + 2 > DIR_POOL) return;
    char *e = d->pool + d->used;
    e[0] = (char)attrib; memcpy(e + 1, name, l + 1);
    d->used += l + 2;
    d->ent[d->n++] = e;
}
static int ent_cmp(const char *a, const char *b)       /* folders first, then by name */
{
    const int da = !(a[0] & 0x10), db = !(b[0] & 0x10);
    return da != db ? da - db : ncmp(a + 1, b + 1);
}
static int dir_read(dos_t *d)
{
    char p[PATH_MAX_ + 8];
    d->n = d->used = d->index = 0;
    if (!strcmp(d->cwd, "/")) {
        static const char v[][5] = { "SD", "Temp", "USB0", "USB1", "USB2", "USB3" };
        static const uint8_t order[] = { 1, 0, 2, 3, 4, 5 };
        const unsigned have = H->volumes();
        for (unsigned i = 0; i < sizeof order; i++) {
            if (have >> order[i] & 1) dir_add(d, 0x10, v[order[i]]);
            if (i == 0 && (have & 1)) dir_add(d, 0x10, "Flash");
        }
        return R_OK;
    }
    if (!host_path(d->cwd, p)) return R_NOPATH;
    int r = H->opendir(p);
    if (r != R_OK) return r;
    static uci_finfo fi;
    while ((r = H->readdir(&fi)) == R_OK && fi.name[0])
        if (fi.name[0] != '.' && !(fi.attrib & 0x02)) dir_add(d, fi.attrib, fi.name);
    H->closedir();
    for (unsigned gap = d->n / 2; gap; gap /= 2)        /* shell sort */
        for (unsigned i = gap; i < d->n; i++) {
            char *t = d->ent[i]; unsigned j = i;
            for (; j >= gap && ent_cmp(d->ent[j - gap], t) > 0; j -= gap) d->ent[j] = d->ent[j - gap];
            d->ent[j] = t;
        }
    return r;
}

static void dos_cd(dos_t *d, const char *to)
{
    char t[PATH_MAX_ + 4], p[PATH_MAX_ + 8];
    uci_finfo fi;
    bool ok = path_join(d->cwd, to, t);
    if (ok && strcmp(t, "/")) {
        ok = host_path(t, p);
        const char *c = strchr(p, ':');
        if (ok && c && !strcmp(c, ":/")) {              /* a drive's top folder */
            const unsigned v = p[0] == 'S' ? 0 : p[0] == 'T' ? 1 : 2u + (unsigned)(p[3] - '0');
            ok = H->volumes() >> v & 1;
        } else if (ok) ok = H->stat(p, &fi) == R_OK && (fi.attrib & 0x10);
    }
    if (ok) strcpy(d->cwd, t);
    stat_s(ok ? ST_OK : ST_NODIR);
}

static void file_info(const char *path)
{
    static uci_finfo fi;
    if (H->stat(path, &fi) != R_OK) { stat_s(ST_NOFILE); return; }
    uint8_t *o = uci.resp;
    for (int i = 0; i < 4; i++) o[i] = (uint8_t)(fi.size >> (8 * i));
    o[4] = (uint8_t)fi.date; o[5] = (uint8_t)(fi.date >> 8);
    o[6] = (uint8_t)fi.time; o[7] = (uint8_t)(fi.time >> 8);
    const char *e = ext_of(fi.name);
    for (int i = 0; i < 3; i++) { char c = *e ? *e++ : 0; if (c >= 'a' && c <= 'z') c -= 32; o[8 + i] = (uint8_t)c; }
    o[11] = fi.attrib;
    unsigned n = (unsigned)strlen(fi.name); if (n > 63) n = 63;
    memcpy(o + 12, fi.name, n);
    uci.resp_len = 12 + n;
    stat_s(ST_OK);
}

/* Load or save REU memory in pieces, so that core 0 keeps up with its
   other work and an abort is noticed. */
static void reu_transfer(dos_t *d, const uint8_t *c, unsigned len, bool save)
{
    if (!d->open) { stat_s(ST_NOTOPEN); return; }
    if (len < 10) { stat_s(ST_UNKNOWN); return; }
    uint32_t addr = le32(c + 2) & 0xffffff, n = le32(c + 6) & 0x1ffffff, done = 0;
    const char *st = ST_OK;
    if (addr + n > 0x1000000) { n = 0x1000000 - addr; st = ST_TRUNC; }
    uint8_t *mem = c64_reu_ram() + addr;
    const unsigned h = (unsigned)(d - dos);
    int r = R_OK;
    while (done < n && !uci.abort) {
        uint32_t part = n - done, got = 0;
        if (part > 32768) part = 32768;
        r = save ? H->write(h, mem + done, part, &got) : H->read(h, mem + done, part, &got);
        done += got;
        if (r != R_OK || got != part) break;
        if (H->yield) H->yield();
    }
    char t[48], *o = t;
    *o++ = '$'; o = put_hex6(o, done);
    o = put_str(o, save ? " BYTES SAVED FROM REU $" : " BYTES LOADED TO REU $");
    o = put_hex6(o, addr); *o = 0;
    resp_s(t);
    if (r != R_OK) stat_res(r); else stat_s(st);
}

static void dos_copy(dos_t *d, const char *name, const char *dest)
{
    char from[PATH_MAX_ + 8], dir[PATH_MAX_ + 4], t[PATH_MAX_ + 4], to[PATH_MAX_ + 8];
    const char *leaf = name;
    for (const char *p = name; *p; p++) if (*p == '/' || *p == '\\') leaf = p + 1;
    if (!resolve(d, name, from) || !path_join(d->cwd, dest, dir) || !path_join(dir, leaf, t) || !host_path(t, to)) {
        stat_res(R_NOPATH); return;
    }
    int r = H->open(2, from, 0x01);
    if (r != R_OK) { stat_res(r); return; }
    r = H->open(3, to, 0x06);                          /* write, must be new */
    if (r != R_OK) { H->close(2); stat_res(r); return; }
    static uint8_t buf[16384];
    uint32_t got = 0, put = 0;
    do {
        r = H->read(2, buf, sizeof buf, &got);
        if (r == R_OK && got) { r = H->write(3, buf, got, &put); if (r == R_OK && put != got) r = R_FULL; }
        if (H->yield) H->yield();
    } while (r == R_OK && got == sizeof buf && !uci.abort);
    H->close(2);
    const int rc = H->close(3);
    if (r == R_OK) r = rc;
    if (r != R_OK || uci.abort) H->remove(to);         /* no half copies */
    stat_res(r);
}

/* The drive with this device number (0: drive A, on or off), or -1. */
static int dos_unit(uint8_t id)
{
    if (!id) return 0;
    for (int u = 0; u < DRIVES; u++) if (H->drive_on(u) && id == drive_unit[u]->get_device()) return u;
    return -1;
}
static void dos_mount(dos_t *d, uint8_t id, const char *name)
{
    const int u = dos_unit(id);
    char p[PATH_MAX_ + 8];
    uci_finfo fi;
    if (u < 0) { stat_s(ST_NODRIVE); return; }
    if (!resolve(d, name, p) || H->stat(p, &fi) != R_OK) { stat_s(ST_NOFILE); return; }
    const char *e = ext_of(fi.name);
    if (!ncmp(e, "d71") || !ncmp(e, "g71")) { stat_s(ST_BADIMAGE); return; }
    if (ncmp(e, "d64") && ncmp(e, "g64") && ncmp(e, "d81") && ncmp(e, "d8h") && ncmp(e, "img") && ncmp(e, "ima") && ncmp(e, "imd")) { stat_s(ST_NOTDISK); return; }
    stat_s(H->mount(p, u) ? ST_BADIMAGE : ST_OK);
}

static void time_reply(bool weekday)
{
    static const char wd[7][4] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
    int t[7];
    if (!H->get_time(t)) { stat_s(ST_NOINFO); return; }
    char s[32], *o = s;
    if (weekday) { o = put_str(o, wd[t[3] % 7]); *o++ = ' '; }
    o = put_dec(o, (unsigned)t[0], 4); *o++ = '/';
    o = put_dec(o, (unsigned)t[1], 2); *o++ = '/';
    o = put_dec(o, (unsigned)t[2], 2); *o++ = ' ';
    o = put_dec(o, (unsigned)t[4], 2); *o++ = ':';
    o = put_dec(o, (unsigned)t[5], 2); *o++ = ':';
    o = put_dec(o, (unsigned)t[6], 2); *o = 0;
    resp_s(s);
    stat_s(ST_OK);
}

/* The next part of a file or directory answer. True: more follows. */
static bool dos_next(dos_t *d)
{
    if (d->mode == D_FILE) {
        const uint32_t n = d->remaining > 512 ? 512 : d->remaining;
        uint32_t got = 0;
        const int r = d->open ? H->read((unsigned)(d - dos), uci.resp, n, &got) : R_INT;
        uci.resp_len = got;
        d->remaining -= got;
        if (r != R_OK) stat_res(r);
        if (r == R_OK && got == n && d->remaining) return true;
        d->mode = D_IDLE;
        return false;
    }
    if (d->mode == D_DIR) {
        if (d->index >= d->n) { stat_s(ST_INTERNAL); d->mode = D_IDLE; return false; }
        const char *e = d->ent[d->index++];
        uci.resp[0] = (uint8_t)e[0];
        const unsigned l = (unsigned)strlen(e + 1);
        memcpy(uci.resp + 1, e + 1, l);
        uci.resp_len = 1 + l;
        if (d->index < d->n) return true;
        stat_s(ST_OK);
        d->mode = D_IDLE;
        return false;
    }
    stat_s(ST_NODATA);
    return false;
}

static bool dos_command(dos_t *d, uint8_t *c, unsigned len)
{
    char p[PATH_MAX_ + 8], q[PATH_MAX_ + 8];
    const unsigned h = (unsigned)(d - dos);
    const char *arg = (const char *)c + 2, *arg2;
    c[len] = 0;
    if (len < 3) { c[2] = c[3] = 0; }                  /* no arguments: empty name, zero length */
    int r;
    switch (len > 1 ? c[1] : 0) {
    case 0x01: resp_s("ULTIMATE-II DOS V1.2"); stat_s(ST_OK); break;
    case 0x02:                                         /* open: mode, name */
        dos_close(d);
        if (len < 4) { stat_res(R_NAME); break; }
        if (!resolve(d, arg + 1, p)) { stat_res(R_NOPATH); break; }
        r = H->open(h, p, c[2] & 0x1f);
        if (r == R_OK) { d->open = true; strcpy(d->file, p); }
        stat_res(r);
        break;
    case 0x03:
        if (d->open) { dos_close(d); stat_s(ST_OK); } else stat_s(ST_NOCLOSE);
        break;
    case 0x04:                                         /* read: length */
        if (!d->open) { stat_s(ST_NOTOPEN); break; }
        d->remaining = len >= 4 ? c[2] | (uint32_t)c[3] << 8 : 0;
        d->mode = D_FILE;
        return dos_next(d);
    case 0x05: {                                       /* write: 2 unused bytes, data */
        if (!d->open) { stat_s(ST_NOTOPEN); break; }
        uint32_t put = 0;
        r = len > 4 ? H->write(h, c + 4, len - 4, &put) : R_OK;
        stat_res(r);
        break;
    }
    case 0x06:
        if (!d->open) { stat_s(ST_NOTOPEN); break; }
        stat_res(H->seek(h, len >= 6 ? le32(c + 2) : 0));
        break;
    case 0x07: if (d->open) file_info(d->file); else stat_s(ST_NOTOPEN); break;
    case 0x08: if (resolve(d, arg, p)) file_info(p); else stat_s(ST_NOFILE); break;
    case 0x09: stat_res(resolve(d, arg, p) ? H->remove(p) : R_NOPATH); break;
    case 0x0a:                                         /* rename: old, 0, new */
        arg2 = arg + strlen(arg) + 1;
        if (arg2 >= (const char *)c + len || !*arg2) { stat_res(R_NAME); break; }
        stat_res(resolve(d, arg, p) && resolve(d, arg2, q) ? H->rename(p, q) : R_NOPATH);
        break;
    case 0x0b:                                         /* copy: name, 0, folder */
        arg2 = arg + strlen(arg) + 1;
        if (arg2 >= (const char *)c + len) { stat_res(R_NAME); break; }
        dos_copy(d, arg, arg2);
        break;
    case 0x11: dos_cd(d, arg); break;
    case 0x17: {                                       /* home folder, then as get path */
        const char *home = H->home();
        strcpy(q, "/SD/");
        const char *colon = strchr(home, ':');
        if (colon && strlen(home) < PATH_MAX_ - 8) {   /* "USB0:/games/" -> "/USB0/games/" */
            q[0] = '/'; strcpy(q + 1, home);
            memmove(q + 1 + (colon - home), colon + 1, strlen(colon));
        }
        dos_cd(d, q);
    }   /* fall through */
    case 0x12: resp_s(d->cwd); stat_s(ST_OK); break;
    case 0x13:
        r = dir_read(d);
        stat_s(r != R_OK ? ST_CANTDIR : d->n ? ST_OK : ST_EMPTY);
        break;
    case 0x14: d->index = 0; d->mode = D_DIR; return dos_next(d);
    case 0x16: stat_res(resolve(d, arg, p) ? H->mkdir(p) : R_NOPATH); break;
    case 0x21: reu_transfer(d, c, len, false); break;
    case 0x22: reu_transfer(d, c, len, true); break;
    case 0x23: dos_mount(d, c[2], arg + 1); break;
    case 0x24:
        r = dos_unit(c[2]);
        if (r < 0) stat_s(ST_NODRIVE);
        else { H->unmount(r); stat_s(ST_OK); }
        break;
    case 0x26:
        if (len > 2 && c[2] > 1) stat_s(ST_UNKNOWN); else time_reply(len > 2 && c[2] == 1);
        break;
    case 0x27: {                                       /* year - 1900, month, day, h, m, s */
        if (len != 8) { char s[4]; *put_dec(s, len % 100, 2) = 0; resp_s(s); stat_s(ST_UNKNOWN); break; }
        int t[7] = { 1900 + c[2], c[3], c[4], 0, c[5], c[6], c[7] };
        if (H->set_time(t)) time_reply(true); else stat_s(ST_NOINFO);
        break;
    }
    case 0x15: case 0x25: case 0x41: case 0x42: stat_s(ST_NOTIMPL); break;
    case 0xf0:                                         /* echo */
        memcpy(uci.resp, c, len); uci.resp_len = len; stat_s(ST_OK);
        break;
    default: stat_s(ST_UNKNOWN); break;
    }
    return false;
}

#include "uci-ctrl.c"
#include "uci-net.c"
#include "uci-http.c"

/* ---- commands ---- */
static uint8_t target;

void uci_init(const uci_host *h)
{
    H = h;
    for (int i = 0; i < 2; i++) strcpy(dos[i].cwd, "/");
}

void uci_colours(int op, int index, const uint8_t *rgb)
{
    if (op == UCI_PAL_RESET) { __atomic_store_n(&uci.pal_todo, 0x10000, __ATOMIC_RELEASE); return; }
    const int first = op == UCI_PAL_SET ? 0 : index & 15, n = op == UCI_PAL_SET ? 16 : 1;
    for (int i = first; i < first + n; i++, rgb += 3)
        __atomic_store_n(&uci.pal_rgb[i], (uint32_t)rgb[0] << 16 | (uint32_t)rgb[1] << 8 | rgb[2], __ATOMIC_RELAXED);
    __atomic_or_fetch(&uci.pal_todo, n == 16 ? 0xffffu : 1u << first, __ATOMIC_RELEASE);
}

void uci_service(void)
{
    if (!H) return;
    const uint32_t why = __atomic_exchange_n(&uci.abort_tgt, 0, __ATOMIC_ACQ_REL);
    if (why) {
        for (int i = 0; i < 2; i++) {
            dos[i].mode = D_IDLE;
            if (why == 2) dos_close(&dos[i]);         /* the folder stays, as on the Ultimate */
        }
        http_abort(why == 2);                         /* first: it uses a socket */
        net_abort(why == 2);
    }
    uint32_t st = __atomic_load_n(&uci.state, __ATOMIC_ACQUIRE);
    if (st != UCI_BUSY) {
        /* The abort came just as the answer was published: drop the answer. */
        if (uci.abort) {
            __atomic_compare_exchange_n(&uci.state, &st, UCI_IDLE, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
            uci.abort = 0;
        }
        return;
    }

    bool more = false;
    static bool reply;
    if (net.op == N_IDLE && ht.op == HT_IDLE) reply = true;
    uci.resp_len = uci.stat_len = 0;
    if (uci.abort) {
        http_abort(false); net_abort(false);          /* ended below */
    } else if (ht.op != HT_IDLE) {
        if (!http_go_on(&more)) return;
    } else if (net.op != N_IDLE) {
        if (!net_go_on(&more)) return;                /* still waiting: stays busy */
    } else if (uci.req == UCI_REQ_NEXT) {
        if (target == 1 || target == 2) more = dos_next(&dos[target - 1]);
        else if (target == 3) more = net_next();
        else if (target == 6) more = http_next();
        else stat_s(target == 4 ? ST_NOTDATA : ST_OK);
    } else if (uci.cmd_len) {
        target = uci.cmd[0] & 0x0f;
        reply = !(uci.cmd[0] & 0x80);
        uci_stat.commands++;
        memcpy(uci_stat.last, uci.cmd, 4);
        if (target == 1 || target == 2) more = dos_command(&dos[target - 1], uci.cmd, uci.cmd_len);
        else if (target == 3) { if (!net_command(uci.cmd, uci.cmd_len, &more)) return; }
        else if (target == 4) ctrl_command(uci.cmd, uci.cmd_len);
        else if (target == 6) { if (!http_command(uci.cmd, uci.cmd_len, &more)) return; }
        else if (uci.cmd_len > 1 && uci.cmd[1] == 0x01) { resp_s("NO TARGET"); stat_s(ST_OK); }
        else stat_s(ST_UNKNOWN);
    }
    const int act = ctrl_action;
    ctrl_action = ACT_NONE;
    if (uci.abort) { uci.abort = 0; reply = false; }
    __atomic_store_n(&uci.state, !reply ? UCI_IDLE : more ? UCI_DATA_MORE : UCI_DATA_LAST, __ATOMIC_RELEASE);
    if (act == ACT_MENU) H->menu();
    if (act == ACT_REBOOT) H->reboot();
}
