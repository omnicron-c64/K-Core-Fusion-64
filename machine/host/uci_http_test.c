/* SPDX-License-Identifier: GPL-2.0-or-later
 * Runs UCI commands without a C64: reads lines of hex (one command each),
 * prints reply and status as hex. "reset" is a C64 reset; "abort HEX" sends
 * a command and gives it up at once. Used by uci_http_test.py. */
#include "../uci.c"
#include <stdio.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#define Sleep(ms) usleep((ms) * 1000)
#endif
uint32_t hn_millis(void); bool hn_info(uint8_t *, uint8_t *);
void hn_open(unsigned, bool, const char *, uint16_t); int hn_state(unsigned);
int hn_recv(unsigned, uint8_t *, unsigned); int hn_send(unsigned, const uint8_t *, unsigned); void hn_close(unsigned);
uint8_t *c64_reu_ram(void) { return NULL; }
uint32_t reu_get_size(void) { return 0; }
uint8_t *c64_ram(void) { static uint8_t r[65536]; return r; }
static const char *home(void) { return ""; }

int main(void)
{
    static const uci_host h = { .home = home, .millis = hn_millis, .net_info = hn_info, .net_open = hn_open, .net_state = hn_state,
                                .net_recv = hn_recv, .net_send = hn_send, .net_close = hn_close };
    static char l[4000];
    H = &h;
    while (fgets(l, sizeof l, stdin)) {
        char *p = l;
        unsigned v, n = 0;
        if (!strncmp(l, "reset", 5)) { uci.abort_tgt = 2; uci.state = UCI_IDLE; uci_service(); printf("mem %u\n", ht_mem); fflush(stdout); continue; }
        const bool ab = !strncmp(l, "abort ", 6);
        if (ab) p += 6;
        memset(uci.cmd, 0xee, sizeof uci.cmd);                    /* leftovers of other commands */
        for (; n < UCI_CMD_MAX && sscanf(p, "%2x", &v) == 1; p += 2) uci.cmd[n++] = (uint8_t)v;
        uci.cmd_len = n; uci.req = UCI_REQ_COMMAND; uci.state = UCI_BUSY;
        uci_service();
        if (ab) { uci.abort_tgt = 1; if (uci.state == UCI_BUSY) uci.abort = 1; uci_service(); printf("abort: state %u abort %u op %d\n", uci.state, uci.abort, ht.op); fflush(stdout); uci.state = UCI_IDLE; continue; }
        printf("R ");
        static char st[600]; unsigned sn = 0;
        for (bool first = true;; first = false) {
            while (uci.state == UCI_BUSY) { Sleep(1); uci_service(); }
            if (first) for (unsigned i = 0; i < uci.stat_len; i++) sn += (unsigned)sprintf(st + sn, "%02x", uci.stat[i]);
            st[sn] = 0;
            for (unsigned i = 0; i < uci.resp_len; i++) printf("%02x", uci.resp[i]);
            if (uci.state != UCI_DATA_MORE) break;
            uci.req = UCI_REQ_NEXT; uci.state = UCI_BUSY;
            uci_service();
        }
        printf(" S %s\n", st); fflush(stdout);
        uci.state = UCI_IDLE;
    }
    return 0;
}
