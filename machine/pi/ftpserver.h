/* SPDX-License-Identifier: GPL-2.0-or-later
 * FTP server: the RAD's drives for FTP programs on other computers, as the
 * folders /SD, /Temp, /Flash and /USB0 to /USB3.
 *
 * step() never waits. The network and the files come in from outside, so
 * host/ftpd_test.cpp runs the same server on a PC. */
#ifndef RK_FTPSERVER_H
#define RK_FTPSERVER_H
#include <stdint.h>

enum { FTPD_SESSIONS = 6, FTPD_PATH = 250, FTPD_CHUNK = 16384, FTPD_PORTS = 50000 };   /* data ports: 1000 from here */

/* Listeners: 0 for commands, 1 + session for its data. Sockets: session * 2
   for commands, + 1 for data. */
struct FtpdNet {
    bool (*listen)(unsigned l, uint16_t port);
    void (*unlisten)(unsigned l);
    bool (*accept)(unsigned l, unsigned h);         /* somebody is there: he is socket h now */
    void (*open)(unsigned h, const char *ip, uint16_t port);
    int (*state)(unsigned h);                       /* 0 opening, 1 open, negative: failed */
    int (*recv)(unsigned h, uint8_t *b, unsigned n); /* n is at least 1600. 0 nothing now, -1 the other side has finished, -2 broken */
    int (*send)(unsigned h, const uint8_t *b, unsigned n);
    unsigned (*unsent)(unsigned h);
    void (*close)(unsigned h);
    bool (*peer)(unsigned h, char ip[16]);
    void (*own)(uint8_t ip[4]);
    uint32_t (*millis)();
};
struct FtpdEntry {
    char name[768]; bool folder; uint64_t size;     /* UTF-8 */
    struct Time { uint16_t year; uint8_t month, day, hour, minute, second; } local, utc;
};
/* Paths are "SD:/games/x.prg" in UTF-8. s: the session; each has one file or
   folder open at a time. Texts are why it failed; nullptr: it worked. */
struct FtpdFiles {
    virtual const char *drive(unsigned i) = 0;      /* "SD"..., nullptr after the last */
    virtual int stat(const char *path, FtpdEntry *e) = 0;     /* 1 there, 0 not */
    virtual bool may_read(const char *path) = 0;    /* a file */
    virtual bool may_change(const char *path, bool folder) = 0;
    virtual const char *dir_open(unsigned s, const char *path) = 0;
    virtual int dir_next(unsigned s, FtpdEntry *e) = 0;       /* 1 one, 0 no more, -1 failed */
    virtual void dir_close(unsigned s) = 0;
    virtual const char *read_open(unsigned s, const char *path, uint64_t at) = 0;
    virtual int read(unsigned s, uint8_t *b, unsigned n) = 0;
    virtual void read_close(unsigned s) = 0;
    /* fresh: a new file, under another name until it is complete. Otherwise
       it goes on in the one that is there. */
    virtual const char *write_open(unsigned s, const char *path, bool fresh, uint64_t at) = 0;
    virtual const char *write(unsigned s, const uint8_t *b, unsigned n) = 0;
    virtual const char *write_close(unsigned s, bool keep) = 0;
    virtual const char *make(const char *path) = 0;
    virtual const char *remove(const char *path) = 0;         /* a file or an empty folder */
    virtual const char *rename(const char *from, const char *to) = 0;
};

class FtpServer {
public:
    FtpServer(const FtpdNet &n, FtpdFiles &f) : net(n), files(f) {}
    /* password "": everyone may come in. true: a transfer is running, call
       again soon. */
    bool step(bool on, const char *password, uint16_t port = 21);
    unsigned sessions() const { unsigned n = 0; for (const S &s : ses) n += s.used; return n; }

private:
    enum Job : uint8_t { NONE, LIST, NLST, MLSD, RETR, STOR };
    struct S {
        bool used, in, quit, hold;                  /* hold: line[] waits for the transfer's end */
        uint8_t wrong;                              /* passwords */
        bool listening, active, linked, over;       /* data connection; over: only the end of it is missing */
        Job job;
        uint16_t port; char ip[16], peer[16];       /* PORT: where to */
        uint32_t last, moved, slow;                 /* last command, last data, no answers before */
        uint64_t rest;
        char cwd[FTPD_PATH + 2], from[FTPD_PATH + 2], path[FTPD_PATH + 2], filter[256];
        unsigned drive;                             /* listing "/" */
        char line[600]; unsigned len; bool longer;
        unsigned rx_n, rx_at; uint8_t rx[1600];
        unsigned have, at; uint8_t buf[FTPD_CHUNK + 1700];
    } ses[FTPD_SESSIONS] = {};
    const FtpdNet &net; FtpdFiles &files;
    const char *password = "";
    bool running = false; uint16_t next_port = 0; uint32_t retry = 0;

    unsigned id(const S &s) const { return unsigned(&s - ses); }
    unsigned ctl(const S &s) const { return id(s) * 2; }
    unsigned dat(const S &s) const { return id(s) * 2 + 1; }
    void say(S &s, const char *a, const char *b = "", const char *c = "");
    bool line(S &s);
    void command(S &s);
    bool resolve(const S &s, const char *arg, char *out);
    bool local(const char *path, char *out);
    bool busy(const S &s, const char *path);
    void begin(S &s, Job j, const char *arg, bool append = false);
    void no_data(S &s);
    void finish(S &s, const char *why, int code = 451);
    void transfer(S &s);
    bool fill(S &s);
    bool entry(S &s, const FtpdEntry &e);
    void leave(S &s);
};
#endif
