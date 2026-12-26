/* SPDX-License-Identifier: GPL-2.0-or-later
 * UCI target 3, network (part of uci.c): addresses, TCP and UDP sockets.
 * Nothing here waits: opening and reading return "not finished" and are
 * called again, so the main loop on core 0 keeps running. */
#define ST_NPARAMS   "81,INVALID PARAMS"
#define ST_NRANGE    "82,PARAMETER(S) OUT OF RANGE"
#define ST_NIFACE    "83,INTERFACE NOT AVAILABLE"
#define ST_NHOST     "84,UNRESOLVED HOST"
#define ST_NSOCKET   "85,ERROR OPENING SOCKET"
#define ST_NCLOSED   "01,CONNECTION CLOSED BY HOST"
#define ST_NNOMORE   "03,MORE DATA NOT SUPPORTED"

/* Error numbers a C64 program sees in the status text (lwIP's). */
enum { NE_BADF = 9, NE_AGAIN = 11, NE_INVAL = 22 };

/* Largest read: one Ethernet frame of UDP. */
#define NET_READ_MAX 1472
#define NET_WAIT_MS 40
#define NET_BLOCK (UCI_RESP_MAX - 1)

enum { N_IDLE, N_OPEN, N_READ };
static struct {
    struct { bool used, tcp; uint16_t pos, len; uint8_t buf[UCI_NET_FRAME]; } sock[UCI_SOCKETS];
    int op;                               /* what the running command waits for */
    unsigned h, want, got;
    uint32_t t0;
    uint8_t out[NET_READ_MAX];            /* answer to a read, sent in blocks */
    unsigned out_pos, out_len;
    char out_stat[48];
} net;

/* "text: number" */
static void net_err(char *o, const char *text, int e)
{
    char d[8]; unsigned n = sizeof d;
    unsigned v = (unsigned)(e < 0 ? -e : e);
    d[--n] = 0;
    do { d[--n] = (char)('0' + v % 10); v /= 10; } while (v && n);
    *put_str(put_str(o, text), d + n) = 0;
}
static void net_stat(const char *text, int e) { char s[48]; net_err(s, text, e); stat_s(s); }
static void resp_count(unsigned n) { uci.resp[0] = (uint8_t)n; uci.resp[1] = (uint8_t)(n >> 8); uci.resp_len = 2; }

static int net_sock(uint8_t nr) { return nr >= 1 && nr <= UCI_SOCKETS && net.sock[nr - 1].used ? nr - 1 : -1; }
static void net_drop(unsigned h) { H->net_close(h); net.sock[h].used = false; }

/* The C64 gave up on the running command, or was reset. */
static void net_abort(bool reset)
{
    if (net.op == N_OPEN) net_drop(net.h);
    net.op = N_IDLE;
    net.out_pos = net.out_len = 0;
    if (reset) for (unsigned i = 0; i < UCI_SOCKETS; i++) if (net.sock[i].used) net_drop(i);
}

/* Next block of a read's answer. True: more follows. */
static bool net_block(void)
{
    unsigned n = net.out_len - net.out_pos;
    if (n > NET_BLOCK - uci.resp_len) n = NET_BLOCK - uci.resp_len;
    memcpy(uci.resp + uci.resp_len, net.out + net.out_pos, n);
    uci.resp_len += n; net.out_pos += n;
    if (net.out_pos < net.out_len) return true;
    stat_s(net.out_stat);
    net.out_pos = net.out_len = 0;
    return false;
}
static bool net_next(void)
{
    if (net.out_pos >= net.out_len) { stat_s(ST_NNOMORE); return false; }
    return net_block();
}

/* Go on with a waiting command. False: not finished yet. */
static bool net_go_on(bool *more)
{
    const unsigned h = net.h;
    if (net.op == N_OPEN) {
        const int r = H->net_state(h);
        if (!r) return false;
        net.op = N_IDLE;
        if (r > 0) { uci.resp[0] = (uint8_t)(h + 1); uci.resp_len = 1; stat_s(ST_OK); return true; }
        net_drop(h);
        if (r == UCI_NET_NOHOST) stat_s(ST_NHOST);
        else if (r == UCI_NET_NOSOCKET) stat_s(ST_NSOCKET);
        else net_stat("11,ERROR ON CONNECT: ", r);
        return true;
    }
    /* N_READ */
    int r = 0;
    unsigned full = 0;
    if (net.sock[h].tcp) {
        while (net.got < net.want) {
            if (net.sock[h].pos == net.sock[h].len) {
                net.sock[h].pos = net.sock[h].len = 0;
                r = H->net_recv(h, net.sock[h].buf, UCI_NET_FRAME);
                if (r <= 0) break;
                net.sock[h].len = (uint16_t)r;
            }
            unsigned n = net.sock[h].len - net.sock[h].pos;
            if (n > net.want - net.got) n = net.want - net.got;
            memcpy(net.out + net.got, net.sock[h].buf + net.sock[h].pos, n);
            net.sock[h].pos = (uint16_t)(net.sock[h].pos + n); net.got += n;
        }
    } else {
        r = H->net_recv(h, net.sock[h].buf, UCI_NET_FRAME);
        if (r > 0) {
            full = (unsigned)r;
            net.got = full < net.want ? full : net.want;
            memcpy(net.out, net.sock[h].buf, net.got);
        }
    }
    if (!net.got && !r && H->millis() - net.t0 < NET_WAIT_MS) return false;
    net.op = N_IDLE;
    if (net.got || full) {
        if (full > net.got) net_err(net.out_stat, "04,DATAGRAM TRUNCATED: ", (int)full);
        else strcpy(net.out_stat, ST_OK);
        resp_count(net.got);
        net.out_pos = 0; net.out_len = net.got;
        *more = net_block();
    } else if (r == UCI_NET_CLOSED) {
        net_drop(h);
        resp_count(0); stat_s(ST_NCLOSED);
    } else {
        resp_count(0xffff); net_stat("02,NO DATA: ", r < 0 ? r : NE_AGAIN);
    }
    return true;
}

/* False: not finished, call net_go_on(). */
static bool net_command(const uint8_t *c, unsigned len, bool *more)
{
    net.out_pos = net.out_len = 0;
    if (len < 2) { stat_s(ST_UNKNOWN); return true; }
    uint8_t mac[6], ip[12];
    switch (c[1]) {
    case 0x01: resp_s("ULTIMATE-II NETWORK INTERFACE V1.0"); stat_s(ST_OK); break;
    case 0x02: uci.resp[0] = 1; uci.resp_len = 1; stat_s(ST_OK); break;
    case 0x04: case 0x05:                              /* MAC; IP address, mask, gateway */
        if (len != 3) stat_s(ST_NPARAMS);
        else if (c[2]) stat_s(ST_NRANGE);
        else if (!H->net_info(mac, ip)) stat_s(ST_NIFACE);
        else {
            uci.resp_len = c[1] == 4 ? 6 : 12;
            memcpy(uci.resp, c[1] == 4 ? mac : ip, uci.resp_len);
            stat_s(ST_OK);
        }
        break;
    case 0x06:                                         /* set address: the router's DHCP decides here */
        stat_s(len != 15 ? ST_NPARAMS : c[2] ? ST_NRANGE : ST_NOTIMPL);
        break;
    case 0x07: case 0x08: {                            /* open TCP, UDP: port, host name */
        if (len < 5) { stat_s(ST_NPARAMS); break; }
        unsigned h = 0;
        while (h < UCI_SOCKETS && net.sock[h].used) h++;
        if (h == UCI_SOCKETS) { stat_s(ST_NSOCKET); break; }
        net.sock[h].used = true; net.sock[h].tcp = c[1] == 7;
        net.sock[h].pos = net.sock[h].len = 0;
        uci.cmd[len] = 0;
        H->net_open(h, c[1] == 7, (const char *)c + 4, (uint16_t)(c[2] | c[3] << 8));
        net.h = h; net.op = N_OPEN;
        return net_go_on(more);
    }
    case 0x09: {
        if (len != 3) { stat_s(ST_NPARAMS); break; }
        const int h = net_sock(c[2]);
        if (h < 0) { net_stat("12,ERROR ON CLOSE: ", NE_BADF); break; }
        net_drop((unsigned)h); stat_s(ST_OK);
        break;
    }
    case 0x10: {                                       /* read: socket, length */
        if (len != 5) { stat_s(ST_NPARAMS); break; }
        const unsigned want = c[3] | (unsigned)c[4] << 8;
        if (want > NET_READ_MAX) { stat_s(ST_NRANGE); break; }
        const int h = net_sock(c[2]);
        if (h < 0) { resp_count(0xffff); net_stat("02,NO DATA: ", NE_BADF); break; }
        if (!want) { resp_count(0xffff); net_stat("02,NO DATA: ", NE_INVAL); break; }
        net.h = (unsigned)h; net.want = want; net.got = 0; net.t0 = H->millis(); net.op = N_READ;
        return net_go_on(more);
    }
    case 0x11: {                                       /* write: socket, data */
        const int h = len > 2 ? net_sock(c[2]) : -1;
        const int r = h < 0 ? -NE_BADF : len > 3 ? H->net_send((unsigned)h, c + 3, len - 3) : 0;
        resp_count(r < 0 ? 0xffff : (unsigned)r);
        if (r < 0) net_stat("12,SEND ERROR: ", r); else stat_s(ST_OK);
        break;
    }
    default: stat_s(ST_UNKNOWN); break;
    }
    return true;
}
