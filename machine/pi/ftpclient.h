/* SPDX-License-Identifier: GPL-2.0-or-later
 * FTP client: servers as folders "FTP:/<server's name>/...". Browse, copy
 * files and folders both ways, rename, delete. Plain FTP, passive only.
 *
 * The network and the local files come in as tables, so menu_test can run
 * all of it on a PC. One job at a time, on the menu's thread. */
#ifndef RK_FTPCLIENT_H
#define RK_FTPCLIENT_H
#include "../ftp.h"

struct FtpNet {
    void (*open)(unsigned h, const char *host, uint16_t port);
    int (*state)(unsigned h);                       /* 0 opening, 1 open, -1 unknown name, -2 no connection */
    int (*recv)(unsigned h, uint8_t *b, unsigned n); /* bytes, 0 nothing now, -1 the server has finished, -2 broken */
    int (*send)(unsigned h, const uint8_t *b, unsigned n);  /* bytes taken, or negative */
    unsigned (*unsent)(unsigned h);                 /* taken, but not on its way yet */
    void (*close)(unsigned h);
    bool (*peer)(unsigned h, char ip[16]);          /* the other end as "10.0.0.5" */
    void (*poll)();
    uint32_t (*millis)();
    unsigned control, data;                         /* the two sockets */
};
struct FtpList {
    ftp_ent *e = nullptr; unsigned n = 0, cap = 0, skipped = 0;
    bool add(const ftp_ent &x);                     /* false: too many or no memory */
    void clear() { n = skipped = 0; }
    void remove(unsigned i);
    void sort();                                    /* folders first, by name */
    ~FtpList() { delete [] e; }
    FtpList() {}
    FtpList(const FtpList &) = delete;
    FtpList &operator=(const FtpList &) = delete;
};
/* The RAD's own drives. Texts are why something failed, nullptr: it worked. */
struct FtpFiles {
    virtual const char *read_open(const char *path) = 0;
    virtual int read(uint8_t *b, unsigned n) = 0;   /* 0 at the end, negative: failed */
    virtual void read_close() = 0;
    virtual const char *write_open(const char *path) = 0;     /* under another name until it is complete */
    virtual const char *write(const uint8_t *b, unsigned n) = 0;
    virtual const char *write_close(const char *path, bool keep) = 0;
    virtual int kind(const char *path) = 0;         /* -1 nothing, 0 a file, 1 a folder */
    virtual const char *make(const char *path) = 0; /* a folder; fine if it is there */
    virtual const char *list(const char *path, FtpList &out) = 0;
    /* A local name as the server should get it (UTF-8). */
    virtual void remote_name(const char *local, char *out, unsigned max) = 0;
};

class FtpClient {
public:
    /* Called often, with the work done so far. false: stop. */
    typedef bool (*Step)(void *arg, uint64_t done);
    enum { ASK, REPLACE, KEEP };                    /* as filetree.h */
    enum : unsigned { FILE_WORK = 32768 };

    FtpClient(const FtpNet &n, FtpFiles &f) : net(n), files(f) {}
    void sites(const ftp_site *s, int n);           /* the list, kept by the caller */
    static bool is(const char *path);               /* "FTP:..." */
    /* All return nullptr or why not, "exists" or "stopped". */
    const char *list(const char *path, const FtpList **out, Step step, void *arg);
    const char *count(const char *path, uint32_t *nfiles, uint32_t *folders, uint64_t *bytes, Step step, void *arg);
    const char *copy(const char *from, const char *to, int over, Step step, void *arg);     /* one side is a server */
    const char *remove(const char *path, Step step, void *arg);
    const char *rename(const char *from, const char *to, Step step, void *arg);
    bool may_change(const char *path);              /* not a server itself */
    void quit();                                    /* leave the server */
    /* A name that FatFs takes. */
    static void local_name(const char *remote, char *out, unsigned max);

private:
    const FtpNet &net; FtpFiles &files;
    const ftp_site *all = nullptr; int n_all = 0;
    Step step = nullptr; void *arg = nullptr; uint64_t done = 0;

    /* the session */
    const ftp_site *site = nullptr;
    ftp_site used;                                  /* as it was when we connected */
    bool connected = false, cleaning = false, silent = false, mlsd = false, size_cmd = false, no_epsv = false, no_pasv = false, no_rename = false;
    char base[200], cwd_now[600];
    uint32_t last = 0;
    uint8_t rx[1600]; unsigned rx_n = 0, rx_at = 0;
    char line[512], text[96], msg[230];
    const char *lost = nullptr;                     /* why the session ended */

    FtpList cache; char cache_dir[600]; bool cache_ok = false;
    char rpath[600], lpath[600];                    /* the current place in a tree */
    uint8_t buf[32768];

    void begin(Step s, void *a) { step = s; arg = a; done = 0; lost = nullptr; silent = false; }
    bool tick();
    const char *say(const char *a, const char *b = "", const char *c = "");
    const char *refused(const char *what);
    const char *end(const char *why, const char *name);
    void drop();
    int get_line(unsigned limit);
    int reply(unsigned limit = 20000, bool features = false);
    bool send(const char *verb, const char *a = nullptr);
    int command(const char *verb, const char *a = nullptr, unsigned limit = 20000);
    const char *connect();
    const char *session(const char *path, char *rest, unsigned max);
    const char *cwd(const char *dir);
    const char *open_data();
    const char *fetch_list(const char *dir, FtpList &out);
    const char *read_dir(const char *dir);          /* into cache */
    const char *find(const char *path, ftp_ent *e, bool *there);
    void cache_put(const char *path, const ftp_ent *e);   /* e nullptr: gone */
    const char *download(const char *rp, const char *lp);
    const char *store(const char *name, const char *lp, uint64_t start);
    const char *upload(const char *rp, const char *lp, bool there, uint64_t size);
    const char *down_tree(int over, int depth);
    const char *up_tree(int over, int depth, bool there);
    const char *count_tree(int depth, uint32_t *f, uint32_t *d, uint64_t *b);
    const char *delete_tree(int depth);
    const char *simple(const char *verb, const char *path);
};
#endif
