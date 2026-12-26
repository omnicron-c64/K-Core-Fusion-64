/* SPDX-License-Identifier: GPL-2.0-or-later
 * See filetree.h. One job at a time: the buffers are static. */
#include "filetree.h"
#ifdef UCE_HOST
#include <string.h>
#else
#include <circle/util.h>
#endif

enum { DEEP = 16, SHOWN_PATH = 250 };
static DIR dirs[DEEP];
static bool busy;
static const char *const other = "The RAD is still copying or deleting other files.";
struct one_job { bool ok; one_job() : ok(!busy) { busy = true; } ~one_job() { if (ok) busy = false; } };
FRESULT tree_last_error;
static FILINFO info;
static char src[600], dst[600], part[610], where[64];
static BYTE buf[32768] __attribute__((aligned(64)));

const char *tree_where(void) { return where; }
const char *tree_text(FRESULT r)
{
    static char unknown[] = "The drive cannot be read or written (error 00).";
    if (r != FR_OK) tree_last_error = r;
    switch (r) {
    case FR_OK: return nullptr;
    case FR_INVALID_NAME: return "This name cannot be used.";
    case FR_EXIST: return "exists";
    case FR_NO_FILE: case FR_NO_PATH: return "It is no longer there.";
    case FR_DENIED: return "The drive refused this. It may be full.";
    case FR_WRITE_PROTECTED: return "This drive is write-protected.";
    default:
        unknown[43] = char('0' + r / 10); unknown[44] = char('0' + r % 10);
        return unknown;
    }
}
static void note(const char *path)
{
    const char *n = path;
    for (const char *p = path; *p; p++) if (*p == '/' && p[1]) n = p + 1;
    unsigned i = 0;
    for (; n[i] && i + 1 < sizeof where; i++) where[i] = n[i];
    where[i] = 0;
}
static char up(char c) { return c >= 'a' && c <= 'z' ? char(c - 32) : c; }
/* Is b the folder a, or something in it? */
static bool within(const char *a, const char *b)
{
    for (; *a; a++, b++) if (up(*a) != up(*b)) return false;
    return !*b || *b == '/';
}

/* Every file and folder under src, folders first and again when all of
   theirs is done. src is the current path during a call. */
enum { ENTER, LEAVE, PLAIN };
typedef const char *(*visitor)(void *ctx, int what);
static const char *walk(visitor visit, void *ctx)
{
    unsigned len[DEEP];
    int d = 0;
    const char *why = visit(ctx, ENTER);
    if (why) { note(src); return why; }
    len[0] = unsigned(strlen(src));
    FRESULT r = f_opendir(&dirs[0], src);
    if (r != FR_OK) { note(src); return tree_text(r); }
    while (d >= 0) {
        r = f_readdir(&dirs[d], &info);
        if (r != FR_OK) { why = tree_text(r); break; }
        if (!info.fname[0]) {
            f_closedir(&dirs[d--]);
            why = visit(ctx, LEAVE);
            if (why) break;
            if (d >= 0) src[len[d]] = 0;
            continue;
        }
        if (len[d] + 1 + strlen(info.fname) >= 512) { why = "The folder names are too long."; break; }
        src[len[d]] = '/'; strcpy(src + len[d] + 1, info.fname);
        /* FatFs shows a name it has no letters for as "?". */
        if (strchr(info.fname, '?')) { why = "The RAD cannot use this name."; break; }
        if (info.fattrib & AM_DIR) {
            if (d + 1 == DEEP) { why = "Too many folders inside each other."; break; }
            why = visit(ctx, ENTER);
            if (why) break;
            len[d + 1] = unsigned(strlen(src));
            r = f_opendir(&dirs[d + 1], src);
            if (r != FR_OK) { why = tree_text(r); break; }
            d++;
        } else {
            why = visit(ctx, PLAIN);
            if (why) break;
            src[len[d]] = 0;
        }
    }
    if (why) note(src);
    while (d >= 0) f_closedir(&dirs[d--]);
    return why;
}
/* Is there something, and is it a folder? info is filled in. */
static const char *look(const char *path, bool *folder)
{
    if (strlen(path) >= 512) return "The folder names are too long.";
    const FRESULT r = f_stat(path, &info);
    if (r != FR_OK) { note(path); return tree_text(r); }
    *folder = (info.fattrib & AM_DIR) != 0;
    return nullptr;
}

struct job {
    tree_step step; void *arg;
    uint64_t done;
    tree_total *t;
    unsigned from_len, to_len, unit;
    bool room;
    int over;
    const char *go() { return step && !step(arg, done) ? "stopped" : nullptr; }
};

/* ---------------- count ---------------- */
static const char *count_one(void *c, int what)
{
    job &j = *static_cast<job *>(c);
    if (what == LEAVE) return nullptr;
    if (j.to_len && j.to_len + strlen(src) - j.from_len > SHOWN_PATH) return "The folder names are too long.";
    if (what == ENTER) { j.t->folders++; if (j.room) j.t->room += j.unit; }
    else {
        j.t->files++; j.t->bytes += info.fsize;
        if (j.room) j.t->room += (uint64_t(info.fsize) + j.unit - 1) / j.unit * j.unit;
    }
    return j.go();
}
static FATFS *drive_of(const char *path, DWORD *clusters)
{
    char d[8]; unsigned n = 0;
    while (n < 6 && path[n] && path[n] != ':') { d[n] = path[n]; n++; }
    d[n] = ':'; d[n + 1] = 0;
    FATFS *fs;
    return f_getfree(d, clusters, &fs) == FR_OK ? fs : nullptr;
}
uint64_t tree_room(const char *path)
{
    DWORD c = 0;
    const FATFS *fs = drive_of(path, &c);
    return fs ? uint64_t(c) * fs->csize * 512 : 0;
}
const char *tree_count(const char *path, const char *to, tree_total *t, tree_step step, void *arg)
{
    one_job lock;
    if (!lock.ok) return other;
    job j = { step, arg, 0, t, unsigned(strlen(path)), unsigned(strlen(to)), 512, false, 0 };
    bool folder = false;
    if (*to) {
        DWORD c;
        const FATFS *fs = drive_of(to, &c);
        if (fs) j.unit = fs->csize * 512u;
        j.room = f_stat(to, &info) != FR_OK;     /* replacing needs less: not counted */
    }
    if (const char *why = look(path, &folder)) return why;
    strcpy(src, path);
    if (folder) return walk(count_one, &j);
    const char *why = count_one(&j, PLAIN);
    if (why) note(src);
    return why;
}

/* ---------------- copy ---------------- */
static const char *copy_file(job &j)
{
    static FIL a, b;
    static FILINFO there;
    FRESULT r = f_stat(dst, &there);
    if (r == FR_OK) {
        if (there.fattrib & AM_DIR) return "There is a folder with this name.";
        if (j.over == TREE_ASK) return "exists";
        if (j.over == TREE_KEEP) { j.done += info.fsize + TREE_FILE_WORK; return nullptr; }
    } else if (r != FR_NO_FILE) return tree_text(r);
    strcpy(part, dst); strcat(part, ".part");
    r = f_open(&a, src, FA_READ | FA_OPEN_EXISTING);
    if (r != FR_OK) return tree_text(r);
    r = f_open(&b, part, FA_WRITE | FA_CREATE_ALWAYS);
    if (r != FR_OK) { f_close(&a); return tree_text(r); }
    const char *why = nullptr;
    const uint64_t size = f_size(&a), start = j.done;
    uint64_t o = 0;
    while (!why && o < size) {
        UINT got = 0, put = 0;
        r = f_read(&a, buf, sizeof buf, &got);
        if (r != FR_OK || !got) { why = tree_text(r == FR_OK ? FR_INT_ERR : r); break; }
        r = f_write(&b, buf, got, &put);
        if (r != FR_OK) why = tree_text(r);
        else if (put < got) why = "The drive is full.";
        o += put;
        j.done = start + o;
        if (!why) why = j.go();
    }
    f_close(&a);
    r = f_close(&b);
    if (!why && r != FR_OK) why = tree_text(r);
    if (!why) {
        r = f_unlink(dst);
        if (r == FR_OK || r == FR_NO_FILE) r = f_rename(part, dst);
        why = tree_text(r);
    }
    if (why) f_unlink(part);
    j.done = start + size + TREE_FILE_WORK;
    return why;
}
static const char *copy_one(void *c, int what)
{
    job &j = *static_cast<job *>(c);
    if (what == LEAVE) return nullptr;
    strcpy(dst + j.to_len, src + j.from_len);
    const char *why = nullptr;
    if (what == PLAIN) why = copy_file(j);
    else {
        FRESULT r = f_mkdir(dst);
        if (r == FR_EXIST) {
            r = f_stat(dst, &info);
            if (r == FR_OK && !(info.fattrib & AM_DIR)) return "There is a file with this name.";
        }
        why = tree_text(r);
        j.done += TREE_FILE_WORK;
    }
    return why ? why : j.go();
}
const char *tree_copy(const char *from, const char *to, int over, tree_step step, void *arg)
{
    one_job lock;
    if (!lock.ok) return other;
    job j = { step, arg, 0, nullptr, unsigned(strlen(from)), unsigned(strlen(to)), 0, false, over };
    bool folder = false;
    if (const char *why = look(from, &folder)) return why;
    if (strlen(to) > SHOWN_PATH) return "The folder names are too long.";
    note(from);
    if (within(from, to)) return folder ? "A folder cannot be copied into itself." : "It is the same file.";
    if (within(to, from)) return "This would replace the folder it is in.";
    strcpy(src, from); strcpy(dst, to);
    if (!folder) { const char *why = copy_file(j); return why ? why : (note(from), nullptr); }
    if (f_stat(to, &info) == FR_OK) {
        if (!(info.fattrib & AM_DIR)) return "There is a file with this name.";
        if (over == TREE_ASK) return "exists";
    }
    return walk(copy_one, &j);
}

/* ---------------- delete ---------------- */
static const char *delete_one(void *c, int what)
{
    job &j = *static_cast<job *>(c);
    if (what == ENTER) return nullptr;
    const FRESULT r = f_unlink(src);
    if (r == FR_DENIED) return "It is write-protected or not empty.";
    if (r != FR_OK) return tree_text(r);
    j.done++;
    return j.go();
}
const char *tree_delete(const char *path, tree_step step, void *arg)
{
    one_job lock;
    if (!lock.ok) return other;
    job j = { step, arg, 0, nullptr, 0, 0, 0, false, 0 };
    bool folder = false;
    if (const char *why = look(path, &folder)) return why;
    strcpy(src, path);
    if (folder) return walk(delete_one, &j);
    const char *why = delete_one(&j, PLAIN);
    if (why) note(src);
    return why;
}
