/* SPDX-License-Identifier: GPL-2.0-or-later
 * Ultimate Command Interface (UCI) at $DF1B-$DF1F: a program on the C64
 * sends commands (files, disks, REU loads) and reads back the answers.
 * Written from the interface's documented behaviour; no Ultimate code.
 *
 * The registers (uci-regs.c, part of c64.c) run with the emulation on core
 * 2. The commands (uci.c) run in uci_service() on core 0. Ownership of the
 * buffers follows `state`: core 0 has them while it is UCI_BUSY, core 2
 * otherwise. */
#ifndef RK_UCI_H
#define RK_UCI_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define UCI_CMD_MAX 896
#define UCI_RESP_MAX 896
#define UCI_STAT_MAX 256

enum { UCI_IDLE = 0, UCI_BUSY = 1, UCI_DATA_LAST = 2, UCI_DATA_MORE = 3 };
enum { UCI_REQ_NONE = 0, UCI_REQ_COMMAND = 1, UCI_REQ_NEXT = 2 };

typedef struct {
    volatile uint32_t state;      /* UCI_IDLE ... */
    volatile uint32_t abort;      /* abort asked for while busy (core 0 clears it) */
    volatile uint32_t abort_tgt;  /* tell the target: 1 abort, 2 C64 reset */
    uint32_t req;                 /* UCI_REQ_*, set before state = UCI_BUSY */
    /* colours for core 2 to set: bits 0-15 one each, bit 16 the original
       ones first */
    uint32_t pal_todo, pal_rgb[16];
    uint32_t cmd_len, resp_len, stat_len;
    uint8_t cmd[UCI_CMD_MAX + 1];
    uint8_t resp[UCI_RESP_MAX];
    uint8_t stat[UCI_STAT_MAX];
} uci_shared;
extern uci_shared uci;

/* ---- files and disks, supplied by the kernel (FatFs) or the PC host.
   Paths look like "SD:/dir/name". Results are FatFs FRESULT numbers. */
typedef struct {
    uint32_t size;
    uint16_t date, time;          /* FAT format */
    uint8_t attrib;               /* FAT attributes: $10 directory, $02 hidden */
    char name[256];
} uci_finfo;

/* Things the control target can change. */
enum { UCI_OPT_DRIVE,             /* emulated drive A: 0 off (real bus), 1 on */
       UCI_OPT_DRIVE2,            /* drive B; on also switches A on */
       UCI_OPT_REU_ON, UCI_OPT_REU_SIZE,        /* 0 = 128 KB, 1 = 256 KB, ... */
       UCI_OPT_REU_IMAGE,         /* text */
       UCI_OPT_REU_OFFSET,        /* 0, then as REU_SIZE + 1 */
       UCI_OPT_SAMPLER, UCI_OPT_CPU_MHZ,        /* place in the speed list */
       UCI_OPT_TURBO, UCI_OPT_BADLINE,
       UCI_OPT_APPLY };           /* end of a settings file */
enum { UCI_PAL_GET, UCI_PAL_SET, UCI_PAL_SET_ONE, UCI_PAL_RESET };

enum { UCI_FILES = 4, UCI_DIRS = 1 };

/* Network sockets. Errors are negative: these, or a negated error number. */
enum { UCI_SOCKETS = 16, UCI_NET_FRAME = 1600 };
enum { UCI_NET_CLOSED = -1000, UCI_NET_NOHOST = -1001, UCI_NET_NOSOCKET = -1002 };

typedef struct {
    int (*open)(unsigned h, const char *path, uint8_t mode);     /* FA_* flags */
    int (*close)(unsigned h);
    int (*read)(unsigned h, void *buf, uint32_t n, uint32_t *got);
    int (*write)(unsigned h, const void *buf, uint32_t n, uint32_t *put);
    int (*seek)(unsigned h, uint32_t pos);
    int (*stat)(const char *path, uci_finfo *fi);
    int (*remove)(const char *path);
    int (*rename)(const char *from, const char *to);
    int (*mkdir)(const char *path);
    int (*opendir)(const char *path);
    int (*readdir)(uci_finfo *fi);                               /* name "" = end */
    void (*closedir)(void);
    bool (*drive_on)(int unit);                                  /* emulated drive A (0) or B (1) */
    int (*mount)(const char *path, int unit);                    /* 0 = mounted */
    void (*unmount)(int unit);
    const char *(*home)(void);                                   /* "SD:/..." or "" */
    /* year, month, day, weekday (0 = Sunday), hour, minute, second */
    bool (*get_time)(int t[7]);
    bool (*set_time)(const int t[7]);
    void (*yield)(void);                                         /* during long transfers */
    /* Drives present: bit 0 SD:, 1 TEMP:, 2-5 USB0: to USB3: */
    unsigned (*volumes)(void);
    void (*option)(int opt, int value, const char *text);        /* UCI_OPT_* */
    void (*palette)(int op, int index, uint8_t *rgb);            /* UCI_PAL_*, R G B bytes */
    void (*reu_image)(const char **path, uint32_t *offset);      /* file for load/save REU */
    void (*menu)(void);                                          /* called after the answer */
    void (*reboot)(void);
    /* network; none of these waits */
    uint32_t (*millis)(void);
    bool (*net_info)(uint8_t mac[6], uint8_t ip_mask_gateway[12]);
    void (*net_open)(unsigned h, bool tcp, const char *name, uint16_t port);     /* starts */
    int (*net_state)(unsigned h);                                /* 0 opening, 1 open, error */
    int (*net_recv)(unsigned h, uint8_t *buf, unsigned size);    /* bytes, 0 = nothing yet, error */
    int (*net_send)(unsigned h, const uint8_t *buf, unsigned n); /* bytes or error */
    void (*net_close)(unsigned h);                               /* also while opening */
} uci_host;

void uci_init(const uci_host *h);
/* Core 0: a colour command. Core 2 carries it out before the program sees
   the answer; pausing instead would cost the program up to a whole picture. */
void uci_colours(int op, int index, const uint8_t *rgb);
/* Core 0: run a waiting command. */
void uci_service(void);
/* A command is waiting or running. */
static inline bool uci_pending(void) { return uci.state == UCI_BUSY || uci.abort_tgt; }

typedef struct { uint32_t commands, last_us, max_us; uint8_t last[4]; } uci_stats;
extern uci_stats uci_stat;

#ifdef __cplusplus
}
#endif
#endif
