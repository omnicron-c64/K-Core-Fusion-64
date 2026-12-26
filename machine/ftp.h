/* SPDX-License-Identifier: GPL-2.0-or-later
 * FTP: the parts that need neither a screen nor a network: the list of
 * servers and what a server's lines mean. Everything a server sends is
 * untrusted: names with control characters or slashes are refused here. */
#ifndef RK_FTP_H
#define RK_FTP_H
#include <stdint.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { FTP_SITES = 16, FTP_NAME = 200 };
/* path: where to start; "" where the server puts us. user "": anonymous. */
typedef struct { char name[32], host[64], user[48], password[48], path[80]; int port; } ftp_site;
/* { "ftp": [ { "name", "host", "port", "user", "password", "path" } ] }
   How many were read, or -1: not such a file. *all: how many it has. */
int ftp_sites_read(const char *text, unsigned len, ftp_site *s, int max, int *all);
/* The length, or 0: does not fit. */
unsigned ftp_sites_write(const ftp_site *s, int n, char *out, unsigned max);

enum { FTP_FILE, FTP_FOLDER, FTP_LINK };
typedef struct { char name[FTP_NAME]; uint8_t kind; bool folder; uint64_t size; } ftp_ent;    /* folder: also a link that leads to one */
/* One line of a listing, without its line end. 1 an entry, 0 none (a total,
   "."), -1 an entry that cannot be used (name too long or with characters it
   must not have). */
int ftp_line_mlsd(const char *line, ftp_ent *e);
int ftp_line_list(const char *line, ftp_ent *e);     /* as Unix's ls -l or DOS's dir */

/* "250 text" or "250-text": the number, or -1. */
int ftp_code(const char *line);
int ftp_port_pasv(const char *line);                  /* 227: the port, or -1 */
int ftp_port_epsv(const char *line);                  /* 229 */
/* 257 "/home/a""b": the folder. false: none. */
bool ftp_pwd(const char *line, char *out, unsigned max);
/* The letter without its accent for a UTF-8 or DOS character at s, or '_';
   *n: how many bytes it has. */
char ftp_plain(const char *s, int *n);

#ifdef __cplusplus
}
#endif
#endif
