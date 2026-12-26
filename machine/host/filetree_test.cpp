/* SPDX-License-Identifier: GPL-2.0-or-later
 * PC test of pi/filetree.cpp with the kernel's FatFs on drives in memory:
 * random trees are copied, merged and deleted, also stopped halfway, on full
 * and on failing drives, and every file is compared afterwards.
 *   filetree_test [seed] [rounds]            built by filetree_test.sh */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>
#include "../pi/filetree.h"
#include <fatfs/diskio.h>
/* The kernel notes internal FatFs errors in diskio.cpp (see fatfs.sh). */
extern "C" int ff_note(int, FATFS *, DWORD, DWORD, QWORD, DWORD, DWORD, DWORD, DWORD) { return 0; }
extern "C" int ff_xnote(int, FATFS *, DWORD, LBA_t, const BYTE *) { return 0; }

static std::vector<uint8_t> disk[3];
static long fail_after = -1;                 /* writes until the drive fails */
static bool failed;
DSTATUS disk_status(BYTE d) { return d < 3 ? 0 : STA_NOINIT; }
DSTATUS disk_initialize(BYTE d) { return disk_status(d); }
DRESULT disk_read(BYTE d, BYTE *b, LBA_t s, UINT n) { if ((s + n) * 512ull > disk[d].size()) return RES_PARERR; memcpy(b, &disk[d][s * 512ull], n * 512); return RES_OK; }
DRESULT disk_write(BYTE d, const BYTE *b, LBA_t s, UINT n)
{
    if (fail_after == 0) { failed = true; return RES_ERROR; }
    if (fail_after > 0) fail_after--;
    if ((s + n) * 512ull > disk[d].size()) return RES_PARERR;
    memcpy(&disk[d][s * 512ull], b, n * 512); return RES_OK;
}
DRESULT disk_ioctl(BYTE d, BYTE c, void *p)
{
    if (c == GET_SECTOR_COUNT) *(LBA_t *)p = LBA_t(disk[d].size() / 512);
    else if (c == GET_SECTOR_SIZE) *(WORD *)p = 512;
    else if (c == GET_BLOCK_SIZE) *(DWORD *)p = 1;
    return RES_OK;
}
extern "C" DWORD get_fattime(void) { return 0x5c97u << 16; }

using std::string;
typedef std::map<string, string> Tree;       /* path -> contents, folders "path/" -> "" */
static std::mt19937 rng;
static unsigned rnd(unsigned n) { return unsigned(rng() % n); }
static FATFS fs[3];
static const char *const drv[3] = { "SD:", "TEMP:", "USB0:" };
static unsigned errors, checks;
#define CHECK(x, ...) do { checks++; if (!(x)) { errors++; printf("WRONG line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); if (errors > 20) exit(1); } } while (0)

static void read_all(const string &p, Tree &t)
{
    DIR d; FILINFO i;
    if (f_opendir(&d, p.c_str()) != FR_OK) { errors++; printf("cannot open %s\n", p.c_str()); return; }
    while (f_readdir(&d, &i) == FR_OK && i.fname[0]) {
        const string q = p + "/" + i.fname;
        if (i.fattrib & AM_DIR) { t[q + "/"] = ""; read_all(q, t); }
        else {
            FIL f; UINT got; string s(size_t(i.fsize), 0);
            if (f_open(&f, q.c_str(), FA_READ) != FR_OK || f_read(&f, &s[0], UINT(s.size()), &got) != FR_OK || got != s.size()) { errors++; printf("cannot read %s\n", q.c_str()); }
            f_close(&f); t[q] = s;
        }
    }
    f_closedir(&d);
}
static Tree disk_tree(int d) { f_mount(&fs[d], drv[d], 1); Tree t; read_all(drv[d], t); return t; }
static uint64_t room(int d) { fs[d].free_clst = 0xffffffff; return tree_room(drv[d]); }
static void put(Tree &t, const string &p, const string &s)
{
    FIL f; UINT n;
    if (f_open(&f, p.c_str(), FA_WRITE | FA_CREATE_ALWAYS) != FR_OK || f_write(&f, s.data(), UINT(s.size()), &n) != FR_OK || n != s.size() || f_close(&f) != FR_OK) { printf("setup failed %s\n", p.c_str()); exit(1); }
    t[p] = s;
}
static string data(unsigned max) { string s(rnd(8) ? rnd(max) : rnd(2) * 32768, 0); for (char &c : s) c = char(rng()); return s; }
static string name(unsigned k)
{
    static const char *const n[] = { "a", "Games", "a long name with spaces.prg", "b.d64", "x.crt", "\x84\x94\x81.prg", "readme.txt", "c", "Demo Disk (side 1).g64", "z", "dir.ext", "UPPER.PRG",
        "a very long name that the menu cannot show because it has far more than sixty-three letters.d64", ".hidden", "2", "$%&", "e" };
    return k < 17 ? n[k] : "file" + std::to_string(k);
}
static void grow(Tree &t, const string &p, int deep, unsigned max)
{
    std::set<unsigned> used;
    const unsigned n = rnd(9);
    for (unsigned i = 0; i < n; i++) {
        const unsigned k = rnd(30);
        if (!used.insert(k).second) continue;
        const string q = p + "/" + name(k);
        if (deep && rnd(3) == 0) { f_mkdir(q.c_str()); t[q + "/"] = ""; grow(t, q, deep - 1, max); }
        else put(t, q, data(max));
    }
}
static Tree part_of(const Tree &t, const string &p, const string &to)
{
    Tree r;
    for (auto &e : t) if (e.first == p || !e.first.compare(0, p.size() + 1, p + "/")) r[to + e.first.substr(p.size())] = e.second;
    return r;
}
static void same(const Tree &want, const Tree &have, const char *what)
{
    CHECK(want == have, "%s: %u entries, expected %u", what, unsigned(have.size()), unsigned(want.size()));
    if (want != have) {
        for (auto &e : want) if (!have.count(e.first)) printf("  missing %s\n", e.first.c_str()); else if (have.at(e.first) != e.second) printf("  differs %s\n", e.first.c_str());
        for (auto &e : have) if (!want.count(e.first)) printf("  extra %s\n", e.first.c_str());
    }
}
static uint64_t last_done; static long stop_at = -1;
static bool step(void *, uint64_t d) { CHECK(d >= last_done, "progress went back"); last_done = d; return stop_at < 0 || stop_at-- > 0; }
static const char *run_copy(const string &a, const string &b, int over) { last_done = 0; return tree_copy(a.c_str(), b.c_str(), over, step, nullptr); }
static const char *run_delete(const string &a) { last_done = 0; return tree_delete(a.c_str(), step, nullptr); }
static bool is(const char *w, const char *x) { return w && !strcmp(w, x); }
static bool usable(const Tree &want, Tree have, const char *what)   /* after an interrupted copy: nothing else touched, no half files */
{
    bool ok = true;
    for (auto &e : have) {
        if (e.first.size() > 5 && e.first.substr(e.first.size() - 5) == ".part") { CHECK(false, "%s left %s", what, e.first.c_str()); ok = false; }
        if (!want.count(e.first)) { CHECK(false, "%s: unexpected %s", what, e.first.c_str()); ok = false; }
        else if (want.at(e.first) != e.second) { CHECK(false, "%s: half of %s", what, e.first.c_str()); ok = false; }
    }
    return ok;
}

int main(int argc, char **argv)
{
    const unsigned seed = argc > 1 ? unsigned(atoi(argv[1])) : 1, rounds = argc > 2 ? unsigned(atoi(argv[2])) : 60;
    rng.seed(seed);
    static BYTE work[65536];
    const BYTE kind[3] = { FM_FAT, FM_FAT32, FM_EXFAT };
    const unsigned mb[3] = { 24, 40, 24 }, clu[3] = { 2048, 512, 4096 };
    unsigned copies = 0, merges = 0, dels = 0, stops = 0, fulls = 0, fails = 0, goneon = 0;
    for (unsigned round = 0; round < rounds; round++) {
        Tree t[3]; uint64_t empty[3];
        for (int d = 0; d < 3; d++) {
            disk[d].assign(size_t(mb[d]) << 20, 0);
            const MKFS_PARM o = { BYTE(kind[d] | FM_SFD), 0, 0, 0, clu[d] };
            if (f_mkfs(drv[d], &o, work, sizeof work) != FR_OK || f_mount(&fs[d], drv[d], 1) != FR_OK) { puts("mkfs failed"); return 1; }
            CHECK(fs[d].fs_type == (d == 0 ? FS_FAT16 : d == 1 ? FS_FAT32 : FS_EXFAT), "drive type %d", fs[d].fs_type);
            f_mkdir((string(drv[d]) + "/one").c_str()); f_mkdir((string(drv[d]) + "/two").c_str());
            t[d][string(drv[d]) + "/one/"] = t[d][string(drv[d]) + "/two/"] = "";
            empty[d] = room(d);
            grow(t[d], string(drv[d]) + "/one", 4, 60000);
            if (round % 3 == 0) {           /* nearly full */
                const uint64_t r = room(d), left = 50000 + rnd(400000);
                if (r > left) put(t[d], string(drv[d]) + "/two/filler.bin", string(size_t(r - left), 'x'));
            }
        }
        for (unsigned op = 0; op < 24; op++) {
            const int a = int(rnd(3)), b = int(rnd(3));
            /* something to work on */
            std::vector<string> all;
            for (auto &e : t[a]) if (e.first != string(drv[a]) + "/two/") all.push_back(e.first);
            string from = all[rnd(unsigned(all.size()))]; const bool folder = from.back() == '/';
            if (folder) from.pop_back();
            const Tree part = part_of(t[a], from, from);
            const unsigned kindof = rnd(10);
            if (kindof < 6) {
                std::vector<string> into;
                for (auto &e : t[b]) if (e.first.back() == '/') into.push_back(e.first);
                const string dir = into[rnd(unsigned(into.size()))], to = dir + from.substr(from.rfind('/') + 1);
                if (to.size() > 250) continue;
                tree_total n = {};
                last_done = 0;
                const char *why = tree_count(from.c_str(), to.c_str(), &n, nullptr, nullptr);
                Tree fresh = part_of(t[a], from, to);
                bool longname = false; for (auto &e : fresh) if (e.first.size() - (e.first.back() == '/') > 250) longname = true;
                CHECK(longname == is(why, "The folder names are too long."), "length %s: %s", to.c_str(), why ? why : "ok");
                if (longname) continue;
                uint64_t bytes = 0; unsigned files = 0, dirs = 0;
                for (auto &e : part) { bytes += e.second.size(); if (e.first.back() == '/') dirs++; else files++; }
                CHECK(!why && n.bytes == bytes && n.files == files && n.folders == dirs, "count %s: %s", from.c_str(), why ? why : "numbers");
                /* what must happen? */
                const bool inside = to == from || !to.compare(0, from.size() + 1, from + "/"), above = !from.compare(0, to.size() + 1, to + "/");
                const bool there_f = t[b].count(to), there_d = t[b].count(to + "/");
                if (inside || above) { why = run_copy(from, to, true); CHECK(why, "%s -> %s was allowed", from.c_str(), to.c_str()); same(t[b], disk_tree(b), "refused copy"); continue; }
                if (there_f && folder) { CHECK(is(run_copy(from, to, true), "There is a file with this name."), "folder over file"); continue; }
                if (there_d && !folder) { CHECK(is(run_copy(from, to, true), "There is a folder with this name."), "file over folder"); continue; }
                if (there_f || there_d) { CHECK(is(run_copy(from, to, false), "exists"), "not asked"); same(t[b], disk_tree(b), "exists"); }
                bool clash = false;                 /* a file where the other has a folder, deeper down */
                for (auto &e : fresh) if (e.first.back() == '/' ? t[b].count(e.first.substr(0, e.first.size() - 1)) : t[b].count(e.first + "/")) clash = true;
                Tree both = t[b]; for (auto &e : fresh) both[e.first] = e.second;
                const uint64_t before = room(b);
                const unsigned trouble = rnd(8);
                if (trouble == 0) stop_at = long(rnd(files * 2 + dirs + 1));
                why = run_copy(from, to, there_f || there_d);
                const bool stopped = is(why, "stopped");
                stop_at = -1;
                if (clash) { CHECK(why, "clash not seen"); t[b] = disk_tree(b); continue; }
                Tree have = disk_tree(b);
                if (stopped) {
                    stops++;
                    Tree allowed = both; for (auto &e : t[b]) if (have.count(e.first) && have[e.first] == e.second) allowed[e.first] = e.second;
                    usable(allowed, have, "stopped copy");
                    for (auto &e : t[b]) CHECK(have.count(e.first), "stopped copy lost %s", e.first.c_str());
                    /* and go on */
                    Tree now = have; for (auto &e : fresh) now.insert(e);
                    why = run_copy(from, to, TREE_KEEP);
                    if (!why) { same(now, disk_tree(b), "going on"); goneon++; }
                    else CHECK(is(why, "The drive is full.") || is(why, "The drive refused this. It may be full."), "going on: %s", why);
                    t[b] = disk_tree(b);
                } else if (is(why, "The drive is full.") || is(why, "The drive refused this. It may be full.")) {
                    fulls++; CHECK(n.room > before || there_d || there_f, "full although %llu fits into %llu", (unsigned long long)n.room, (unsigned long long)before); t[b] = have;
                } else {
                    CHECK(!why, "copy %s -> %s: %s (%s)", from.c_str(), to.c_str(), why ? why : "", tree_where());
                    same(both, have, "copy");
                    CHECK(last_done == bytes + uint64_t(TREE_FILE_WORK) * (files + dirs) || !folder, "progress ends at %llu", (unsigned long long)last_done);
                    if (!there_f && !there_d) {
                        const uint64_t used = before - room(b);
                        CHECK(used >= n.room && used <= n.room + 65536u * (dirs + 1), "room %llu, used %llu", (unsigned long long)n.room, (unsigned long long)used);
                    }
                    t[b] = both; (there_d ? merges : copies)++;
                    if (folder && !inside && rnd(2)) {        /* again, with something new and something changed */
                        if (room(a) > 200000 && room(b) > 400000) {
                            put(t[a], from + "/new here.prg", data(50000));
                            for (auto &e : t[a]) if (e.first.back() != '/' && !e.first.compare(0, from.size() + 1, from + "/") && rnd(3) == 0) put(t[a], e.first, data(50000));
                            Tree now = disk_tree(b); t[b] = now; for (auto &e : part_of(t[a], from, to)) now[e.first] = e.second;
                            why = run_copy(from, to, true);
                            if (!why) { same(now, disk_tree(b), "merge"); merges++; } else CHECK(is(why, "The drive is full.") || is(why, "The drive refused this. It may be full."), "merge: %s", why);
                            t[b] = disk_tree(b);
                        }
                    }
                }
            } else if (kindof < 9) {
                if (rnd(6) == 0) stop_at = long(rnd(unsigned(part.size()) + 1));
                const char *why = run_delete(from);
                stop_at = -1;
                Tree want = t[a], have = disk_tree(a);
                if (is(why, "stopped")) {
                    stops++;
                    for (auto &e : t[a]) if (!part.count(e.first)) CHECK(have.count(e.first) && have[e.first] == e.second, "stopped delete touched %s", e.first.c_str());
                    for (auto &e : have) CHECK(t[a].count(e.first) && t[a][e.first] == e.second, "stopped delete made %s", e.first.c_str());
                    t[a] = have;
                } else {
                    CHECK(!why, "delete %s: %s", from.c_str(), why ? why : "");
                    for (auto &e : part) want.erase(e.first);
                    same(want, have, "delete"); t[a] = want; dels++;
                }
                if (!t[a].count(string(drv[a]) + "/one/")) { f_mkdir((string(drv[a]) + "/one").c_str()); t[a][string(drv[a]) + "/one/"] = ""; }
            } else {
                /* The drive stops working: what was there elsewhere stays. */
                const std::vector<uint8_t> keep = disk[b];
                fail_after = long(rnd(40)); failed = false;
                const string to = string(drv[b]) + "/two/broken";
                if (!t[b].count(to + "/") && !t[b].count(to)) {
                    const char *why = run_copy(from, to, false);
                    const bool hit = failed; fail_after = -1;
                    if (hit) { fails++; Tree have = disk_tree(b); for (auto &e : t[b]) CHECK(have.count(e.first) && have[e.first] == e.second, "failing drive: %s changed", e.first.c_str()); if (!why) puts("note: failure not reported"), errors++; }
                }
                fail_after = -1; disk[b] = keep; f_mount(&fs[b], drv[b], 1);
            }
        }
        for (int d = 0; d < 3; d++) {
            for (const char *x : { "/one", "/two" }) { const char *why = run_delete(string(drv[d]) + x); CHECK(!why, "final delete: %s", why ? why : ""); }
            CHECK(disk_tree(d).empty(), "not empty"); 
            const uint64_t r = room(d), two = 2 * clu[d];
            CHECK(r >= empty[d] + two && r <= empty[d] + two, "drive %d: %llu free, was %llu: space lost", d, (unsigned long long)r, (unsigned long long)empty[d]);
        }
    }
    printf("seed %u: %u copies, %u merges, %u deletes, %u stopped (%u completed later), %u full, %u failing, %u checks, %u WRONG\n", seed, copies, merges, dels, stops, goneon, fulls, fails, checks, errors);
    return errors != 0;
}
