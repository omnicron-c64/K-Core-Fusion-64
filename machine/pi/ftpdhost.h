/* SPDX-License-Identifier: GPL-2.0-or-later
 * The FTP server on the RAD's drives and network, as a task of its own. */
#ifndef RK_FTPDHOST_H
#define RK_FTPDHOST_H
#include <stdint.h>
/* What the kernel knows. Paths as FatFs takes them. */
struct FtpdHost {
    void *k;
    const char *(*drive)(void *k, unsigned i);
    bool (*may_read)(void *k, const char *path);
    bool (*may_change)(void *k, const char *path, bool folder);
    void (*moved)(void *k, const char *from, const char *to);
    int (*offset)(void *k, uint64_t seconds);      /* minutes from UTC to the clock here */
    const int *on; const char *password;
};
void ftpd_start(const FtpdHost &h);
#endif
