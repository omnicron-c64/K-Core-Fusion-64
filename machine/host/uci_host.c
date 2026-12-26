/* SPDX-License-Identifier: GPL-2.0-or-later
 * UCI file access for the PC emulator: "SD:" is a folder on the PC. */
#include "../uci.h"
#include "../drive/drive.h"
#include "../c64.h"
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

extern int vicii_color_update_palette(struct video_canvas_s *canvas);
static char root[512];
static FILE *f[UCI_FILES];
static DIR *dir;
static char dir_path[1024];
static long clock_offset;
static bool clock_unknown;

static const char *map(const char *p, int which)
{
    static char b[2][1024];
    /* "SD:/x" -> root/x, "USB0:/x" -> root_USB0/x */
    const char *c = strchr(p, ':');
    if (!strncmp(p, "SD:", 3)) snprintf(b[which], sizeof b[0], "%s%s", root, p + 3);
    else snprintf(b[which], sizeof b[0], "%s_%.*s%s", root, (int)(c - p), p, c + 1);
    const size_t n = strlen(b[which]);
    if (n && b[which][n - 1] == '/') b[which][n - 1] = 0;
    return b[which];
}
static int err(void)
{
    switch (errno) { case ENOENT: return 4; case EEXIST: return 8; case EACCES: case ENOTEMPTY: return 7; default: return 1; }
}
static int u_open(unsigned h, const char *p, uint8_t m)
{
    struct stat st;
    const char *q = map(p, 0);
    const int there = stat(q, &st) == 0;
    if (there && (m & 0x04)) return 8;
    if (!there && !(m & 0x1c)) return 4;
    if (there && S_ISDIR(st.st_mode)) return 4;
    f[h] = fopen(q, !(m & 0x02) ? "rb" : (m & 0x08) || !there ? "wb+" : "rb+");
    return f[h] ? 0 : err();
}
static int u_close(unsigned h) { const int r = f[h] ? fclose(f[h]) : 0; f[h] = NULL; return r ? 1 : 0; }
static int u_read(unsigned h, void *b, uint32_t n, uint32_t *got) { *got = (uint32_t)fread(b, 1, n, f[h]); return ferror(f[h]) ? 7 : 0; }
static int u_write(unsigned h, const void *b, uint32_t n, uint32_t *put) { *put = (uint32_t)fwrite(b, 1, n, f[h]); return *put != n ? 7 : 0; }
static int u_seek(unsigned h, uint32_t pos) { return fseek(f[h], (long)pos, SEEK_SET) ? 1 : 0; }
static int u_stat(const char *p, uci_finfo *fi)
{
    struct stat st;
    const char *q = map(p, 0), *s = strrchr(p, '/');
    if (stat(q, &st)) return 4;
    const struct tm *t = localtime(&st.st_mtime);
    fi->size = S_ISDIR(st.st_mode) ? 0 : (uint32_t)st.st_size;
    fi->attrib = S_ISDIR(st.st_mode) ? 0x10 : 0x20;
    fi->date = (uint16_t)((t->tm_year - 80) << 9 | (t->tm_mon + 1) << 5 | t->tm_mday);
    fi->time = (uint16_t)(t->tm_hour << 11 | t->tm_min << 5 | t->tm_sec / 2);
    snprintf(fi->name, sizeof fi->name, "%s", s ? s + 1 : p);
    return 0;
}
static int u_remove(const char *p)
{
    struct stat st; const char *q = map(p, 0);
    if (stat(q, &st)) return 4;
    return (S_ISDIR(st.st_mode) ? rmdir(q) : remove(q)) ? err() : 0;
}
static int u_rename(const char *a, const char *b)
{
    struct stat st; const char *x = map(a, 0), *y = map(b, 1);
    if (stat(x, &st)) return 4;
    if (!stat(y, &st)) return 8;
    return rename(x, y) ? err() : 0;
}
static int u_mkdir(const char *p) { return mkdir(map(p, 0)) ? err() : 0; }
static int u_opendir(const char *p) { snprintf(dir_path, sizeof dir_path, "%s", p); dir = opendir(map(p, 0)); return dir ? 0 : 5; }
static int u_readdir(uci_finfo *fi)
{
    struct dirent *e = readdir(dir);
    char q[1400];
    if (!e) { fi->name[0] = 0; return 0; }
    snprintf(q, sizeof q, "%s/%s", dir_path, e->d_name);
    if (u_stat(q, fi)) { fi->attrib = 0x20; snprintf(fi->name, sizeof fi->name, "%s", e->d_name); }
    return 0;
}
static void u_closedir(void) { closedir(dir); }
static bool u_drive_on(int u) { return *drive_unit[u]->enabled; }
static int u_mount(const char *p, int u)
{
    static uint8_t img[DRIVE_IMAGE_MAX]; char e[64];
    FILE *x = fopen(map(p, 0), "rb");
    const size_t n = x ? fread(img, 1, sizeof img, x) : 0;
    if (x) fclose(x);
    return drive_unit[u]->insert(img, (unsigned)n, e, sizeof e);
}
static void u_unmount(int u) { drive_unit[u]->eject(); }
static const char *u_home(void) { return ""; }
static bool u_get_time(int t[7])
{
    if (clock_unknown) return false;
    const time_t now = time(NULL) + clock_offset; const struct tm *m = localtime(&now);
    const int v[7] = { m->tm_year + 1900, m->tm_mon + 1, m->tm_mday, m->tm_wday, m->tm_hour, m->tm_min, m->tm_sec };
    memcpy(t, v, sizeof v); return true;
}
static bool u_set_time(const int t[7])
{
    struct tm m = { .tm_year = t[0] - 1900, .tm_mon = t[1] - 1, .tm_mday = t[2], .tm_hour = t[4], .tm_min = t[5], .tm_sec = t[6], .tm_isdst = -1 };
    clock_offset = (long)(mktime(&m) - time(NULL)); return true;
}
/* --clock "2026-12-31 23:59:50": the time at the start; anything else: not known */
void uci_host_clock(const char *s)
{
    int t[7] = { 0 };
    clock_unknown = sscanf(s, "%d-%d-%d %d:%d:%d", t, t + 1, t + 2, t + 4, t + 5, t + 6) != 6;
    if (!clock_unknown) u_set_time(t);
}
/* Settings and machine actions. The reboot waits for the frame's end. */
int uci_host_reboot, uci_host_menu;
static char reu_file[64] = "/SD/preload.reu";
static uint32_t reu_offs;
static int reu_on = -1, reu_idx = -1;
static void u_option(int opt, int v, const char *text)
{
    switch (opt) {
    case UCI_OPT_DRIVE: c64_set_drive(v != 0); break;
    case UCI_OPT_DRIVE2: if (v && !drive_enabled) c64_set_drive(true); c64_set_drive2(v != 0); break;
    case UCI_OPT_REU_ON: reu_on = v; break;
    case UCI_OPT_REU_SIZE: reu_idx = v; break;
    case UCI_OPT_REU_IMAGE: snprintf(reu_file, sizeof reu_file, "%s", text); break;
    case UCI_OPT_REU_OFFSET: reu_offs = v ? 65536u << v : 0; break;
    case UCI_OPT_SAMPLER: c64_set_sampler(v != 0); break;
    case UCI_OPT_CPU_MHZ: { static const unsigned char mhz[17] = { 1, 2, 3, 4, 5, 6, 8, 10, 12, 14, 16, 20, 24, 32, 40, 48, 64 }; c64_set_turbo(mhz[v <= 16 ? v : 0]); break; }
    case UCI_OPT_TURBO: c64_set_turbo_mode(v); break;
    case UCI_OPT_BADLINE: c64_set_badline(v != 0); break;
    case UCI_OPT_APPLY: {
        const unsigned was = reu_get_size();
        unsigned kb = reu_idx >= 0 ? 128u << reu_idx : was ? was : 2048;
        if (reu_on == 0 || (reu_on < 0 && !was)) kb = 0;
        if (kb != was) reu_set_size(kb);
        reu_on = reu_idx = -1;
        break;
    }
    }
}
static void u_reu_image(const char **p, uint32_t *offs) { *p = reu_file; *offs = reu_offs; }
static void u_palette(int op, int i, uint8_t *p)
{
    if (op == UCI_PAL_GET) for (int k = 0; k < 48; k++) p[k] = (uint8_t)(c64_palette_rgb[k / 3] >> (16 - k % 3 * 8));
    else uci_colours(op, i, p);
}
static unsigned u_volumes(void)
{
    static const char v[][6] = { "SD:", "TEMP:", "USB0:", "USB1:", "USB2:", "USB3:" };
    struct stat st; unsigned m = 0;
    for (int i = 0; i < 6; i++) if (!stat(map(v[i], 0), &st)) m |= 1u << i;
    return m;
}
static void u_menu(void) { uci_host_menu++; }
static void u_reboot(void) { uci_host_reboot = 1; }

uint32_t hn_millis(void); bool hn_info(uint8_t *mac, uint8_t *ip);       /* uci_net_host.c */
void hn_open(unsigned h, bool tcp, const char *name, uint16_t port); int hn_state(unsigned h);
int hn_recv(unsigned h, uint8_t *b, unsigned n); int hn_send(unsigned h, const uint8_t *b, unsigned n); void hn_close(unsigned h);

void uci_host_start(const char *folder)
{
    static const uci_host h = { u_open, u_close, u_read, u_write, u_seek, u_stat, u_remove, u_rename, u_mkdir, u_opendir,
                                u_readdir, u_closedir, u_drive_on, u_mount, u_unmount, u_home, u_get_time, u_set_time, NULL,
                                u_volumes, u_option, u_palette, u_reu_image, u_menu, u_reboot,
                                hn_millis, hn_info, hn_open, hn_state, hn_recv, hn_send, hn_close };
    snprintf(root, sizeof root, "%s", folder);
    mkdir(map("TEMP:", 0));
    uci_init(&h);
}
