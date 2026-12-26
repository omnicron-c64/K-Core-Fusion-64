/* SPDX-License-Identifier: GPL-2.0-or-later
 * The web interface for programs (/v1/...) with the calls of the Ultimate's
 * REST API, so that tools made for it work here (docs/RESTAPI.md). This file
 * has the calls and their answers; the machine is behind RestHost. */
#ifndef RK_RESTAPI_H
#define RK_RESTAPI_H
#include "ucemenu.h"

enum { REST_GET, REST_PUT, REST_POST };

struct RestPart { const uint8_t *data; unsigned len; char name[128]; };
struct RestRequest {
    int method;
    const char *uri;                 /* as sent: "/v1/drives/a:mount?image=..." */
    const char *password;            /* X-Password, "" for none */
    const char *origin, *host;       /* "" for none */
    const char *content_type;        /* without parameters; "" for none */
    RestPart part[2];                /* the body: one part, or the files of a form */
    unsigned parts;
};
struct RestAnswer {
    int status;
    const char *type;
    char header[200];                /* more header lines, each with \r\n */
    uint8_t *out; unsigned len, max;
};

/* What a call came to; the HTTP status follows from it. */
enum RestResult { REST_OK, REST_BUSY, REST_NO_FILE, REST_BAD_FORMAT, REST_MODIFIED, REST_FAILED, REST_CANNOT, REST_NO_ROM };

struct RestInfo { const char *version; char mac[18]; };
struct RestFile { char name[256]; uint64_t size; bool folder; };
struct RestDrive { bool on, disk; int number, type; char rom[64], file[64], path[256]; };
struct RestInput { uint64_t keys; unsigned joy[2]; bool restore; bool mouse; unsigned buttons; };
enum { REST_RESET, REST_REBOOT, REST_PAUSE, REST_RESUME, REST_MENU };
enum { REST_REMOVE, REST_DRIVE_RESET, REST_ON, REST_OFF, REST_UNLINK };
enum { REST_LOAD_PRG, REST_RUN_PRG, REST_CRT, REST_SID, REST_MOD };
enum { REST_READWRITE, REST_READONLY, REST_UNLINKED };

/* Paths are FatFs paths ("SD:/dir/file", "Temp:/file"). err: more about what went wrong. */
class RestHost {
public:
    virtual void info(RestInfo *i) = 0;
    virtual const UceSettings &settings() = 0;
    /* Take over the settings of n and make them work. */
    virtual RestResult apply(const UceSettings &n) = 0;
    virtual bool save_settings() = 0;
    virtual bool stored_settings(UceSettings *s) = 0;

    virtual int stat(const char *path, RestFile *f) = 0;      /* 0, 1 no such file, 2 no such folder */
    virtual bool may_read(const char *path) = 0;
    virtual bool may_change(const char *path) = 0;
    virtual uint8_t *read(const char *path, unsigned *n) = 0; /* to be given back with release() */
    virtual void release(uint8_t *d) = 0;
    virtual bool write(const char *path, const uint8_t *d, unsigned n) = 0;  /* with its folder */
    virtual unsigned blank(bool d81, const char *name, uint8_t *img) = 0;    /* an empty disk; its size */

    virtual RestResult read_mem(uint16_t a, uint8_t *d, unsigned n) = 0;
    virtual RestResult write_mem(uint16_t a, const uint8_t *d, unsigned n) = 0;
    virtual RestResult machine(int what) = 0;
    virtual RestResult run(int what, const uint8_t *d, unsigned n, const char *path, unsigned song, char *err, unsigned en) = 0;
    virtual void drive(int u, RestDrive *d) = 0;
    virtual RestResult drive_do(int u, int what, char *err, unsigned en) = 0;
    virtual RestResult mount(int u, const uint8_t *d, unsigned n, const char *path, int mode, char *err, unsigned en) = 0;

    virtual bool menu_screen(uint8_t out[2000]) = 0;          /* 1000 characters, 1000 colours; false: closed */
    virtual void hold(uint64_t keys, unsigned joy1, unsigned joy2) = 0;  /* what the API holds down */
    virtual void restore_key() = 0;
    virtual void input(RestInput *i) = 0;                     /* all that is held now */
    virtual void heap(unsigned *free, unsigned *least, unsigned *total) = 0;
    virtual uint8_t debug_reg() = 0;                          /* written last to $D7FF */
    /* which: STREAM_VIDEO...; to: "address[:port]", nullptr stops. */
    virtual RestResult stream(int, const char *) { return REST_CANNOT; }
    virtual void sleep(unsigned ms) = 0;                      /* the rest goes on meanwhile */
    /* The file system's character set. */
    virtual uint16_t to_unicode(uint8_t c) = 0;
    virtual uint8_t from_unicode(uint16_t c) = 0;             /* 0: not in it */
};

/* false: no such call, for the server's own "not found". */
bool rest_handle(RestHost &h, const RestRequest &q, RestAnswer &a);
#endif
