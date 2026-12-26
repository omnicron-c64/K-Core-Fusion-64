/* SPDX-License-Identifier: GPL-2.0-or-later
 * PC test for ftp.c. */
#include <stdio.h>
#include <string.h>
#include "../ftp.h"
static int bad;
static void line(int mlsd, const char *l, int r, int kind, unsigned long long size, const char *name)
{
    ftp_ent e; memset(&e, 0x55, sizeof e);
    const int g = mlsd ? ftp_line_mlsd(l, &e) : ftp_line_list(l, &e);
    if (g != r || (r == 1 && (e.kind != kind || e.size != size || strcmp(e.name, name)))) { printf("BAD %d '%s' -> %d kind %d size %llu '%.60s'\n", mlsd, l, g, e.kind, (unsigned long long)e.size, g == 1 ? e.name : ""); bad++; }
}
#define CHECK(x) do { if (!(x)) { printf("BAD %s\n", #x); bad++; } } while (0)
int main(void)
{
    line(1, "type=file;size=174848;modify=20260101000000; My Game.d64", 1, FTP_FILE, 174848, "My Game.d64");
    line(1, "modify=20260101000000;perm=flcdmpe;Type=DIR;unique=1; a;b  c", 1, FTP_FOLDER, 0, "a;b  c");
    line(1, "type=cdir; .", 0, 0, 0, ""); line(1, "type=pdir; ..", 0, 0, 0, ""); line(1, "type=dir; ..", 0, 0, 0, "");
    line(1, "type=OS.unix=slink:/x;size=3; link", 1, FTP_LINK, 3, "link");
    line(1, "type=file; ../../etc", -1, 0, 0, ""); line(1, "type=file; a\001b", -1, 0, 0, ""); line(1, "", 0, 0, 0, ""); line(1, "garbage", 0, 0, 0, "");
    line(0, "total 12", 0, 0, 0, "");
    line(0, "-rw-r--r--    1 0        0           12345 Jan 05 12:30 file name.prg", 1, FTP_FILE, 12345, "file name.prg");
    line(0, "-rw-r--r--   1 owner 4294967296 Dec 31  2023  lead", 1, FTP_FILE, 4294967296ull, " lead");
    line(0, "drwxr-xr-x+  2 user group with 4096 Feb 29 2024 dir", 1, FTP_FOLDER, 4096, "dir");
    line(0, "lrwxrwxrwx 1 u g 7 May 1 10:00 now -> /pub/new", 1, FTP_LINK, 7, "now");
    line(0, "lrwxrwxrwx 1 u g 7 May 1 10:00 ../x -> /pub/new", -1, 0, 0, "");
    line(0, "-rw-r--r-- 1 may 12 77 Mar 3 2020 x", 1, FTP_FILE, 77, "x");
    line(0, "-rw-r--r-- 1 u g 99 2024-01-02 10:11 iso.d81", 1, FTP_FILE, 99, "iso.d81");
    line(0, "02-14-24  03:22PM       <DIR>          Old Games", 1, FTP_FOLDER, 0, "Old Games");
    line(0, "02-14-2024  03:22PM           174848 a b.d64", 1, FTP_FILE, 174848, "a b.d64");
    line(0, "drwxr-xr-x 2 u g 0 Jan 1 2020 ..", 0, 0, 0, ""); line(0, "crw-rw---- 1 r t 4, 64 Jan 1 10:00 tty", 0, 0, 0, "");
    line(0, "-rw-r--r-- 1 u g 5 Jan 1 10:00 ../../x", -1, 0, 0, ""); line(0, "-rw", 0, 0, 0, ""); line(0, "-rw-r--r-- 1 u g 5 Jan 1 10:00", 0, 0, 0, "");
    char l[400]; strcpy(l, "type=file; "); memset(l + 11, 'x', 300); l[311] = 0; line(1, l, -1, 0, 0, "");
    CHECK(ftp_code("250 ok") == 250); CHECK(ftp_code("250-ok") == 250); CHECK(ftp_code("250") == 250); CHECK(ftp_code("25 ok") == -1); CHECK(ftp_code(" 250") == -1); CHECK(ftp_code("") == -1);
    CHECK(ftp_port_pasv("227 Entering Passive Mode (192,168,1,2,195,80).") == 195 * 256 + 80); CHECK(ftp_port_pasv("227 =1,2,3,4,0,21") == 21);
    CHECK(ftp_port_pasv("227 v2 (1,2,3,4,1,1)") == 257); CHECK(ftp_port_pasv("227 (1,2,3,4,256,1)") == -1); CHECK(ftp_port_pasv("227 (1,2,3,4,5") == -1); CHECK(ftp_port_pasv("227") == -1);
    CHECK(ftp_port_epsv("229 ok (|||6446|)") == 6446); CHECK(ftp_port_epsv("229 ok (|||99999|)") == -1); CHECK(ftp_port_epsv("229 (") == -1);
    char p[20]; CHECK(ftp_pwd("257 \"/a \"\"b\" is", p, sizeof p) && !strcmp(p, "/a \"b")); CHECK(!ftp_pwd("257 none", p, sizeof p)); CHECK(!ftp_pwd("257 \"/aaaaaaaaaaaaaaaaaaaaaaaaaaaa\"", p, sizeof p));
    ftp_site s[3] = { { "Home", "10.0.0.5", "me", "a\"b\\c", "/games", 21 }, { "U/64:x", "u64", "", "", "", 2121 } }, r[3]; char t[2000]; int all;
    const unsigned n = ftp_sites_write(s, 2, t, sizeof t);
    CHECK(n && ftp_sites_read(t, n, r, 3, &all) == 2 && all == 2 && !strcmp(r[0].password, "a\"b\\c") && !strcmp(r[1].name, "U-64-x") && r[1].port == 2121 && !strcmp(r[0].path, "/games"));
    CHECK(!ftp_sites_write(s, 2, t, 50)); CHECK(ftp_sites_read("{}", 2, r, 3, &all) == -1); const char *o = "{\"ftp\":[{\"host\":\"h\",\"port\":0},{\"name\":\"x\"}]}"; CHECK(ftp_sites_read(o, (unsigned)strlen(o), r, 3, &all) == 0 && all == 2);
    /* Nonsense must not crash. */
    unsigned x = 1; for (int i = 0; i < 2000000; i++) { char g[48]; const char *al = "-dl 0123456789;=/\\:.<>DIRtypefileJan,()|\"->"; int k = 0; for (; k < 47 && (x = x * 1103515245 + 12345, (x >> 16) % 40); k++) g[k] = al[(x >> 8) % 43]; g[k] = 0; ftp_ent e; ftp_line_mlsd(g, &e); ftp_line_list(g, &e); if (k > 3) { ftp_port_pasv(g); ftp_port_epsv(g); } ftp_pwd(g, p, sizeof p); }
    printf(bad ? "%d BAD\n" : "ftp.c: all right\n", bad);
    return bad != 0;
}
