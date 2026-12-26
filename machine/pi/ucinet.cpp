/* SPDX-License-Identifier: GPL-2.0-or-later
 * Network sockets for UCI programs (see ucinet.h).
 *
 * Opening a connection waits (name lookup, handshake), so each one runs in a
 * task of its own. Two things in Circle need care, and this file is built
 * with -fno-access-control for them:
 * - A connection that ends is deleted and its number is given to the next
 *   one, while our CSocket still holds that number. alive() checks that the
 *   number still means our connection before every use.
 * - The receive window never closes: a sender faster than the C64 would fill
 *   the memory. ucinet_step() sets the window from what is still unread. */
#include "ucinet.h"
#include "../uci.h"
#include <circle/net/dnsclient.h>
#include <circle/net/in.h>
#include <circle/net/ipaddress.h>
#include <circle/net/netdevlayer.h>
#include <circle/net/socket.h>
#include <circle/net/tcpconnection.h>
#include <circle/net/transportlayer.h>
#include <circle/net/udpconnection.h>
#include <circle/sched/scheduler.h>
#include <circle/sched/task.h>
#include <circle/timer.h>
#include <string.h>

static_assert(int(UCINET_MENU) >= int(UCI_SOCKETS), "socket numbers");
UciNetStats ucinet_stat;
static CNetSubSystem *s_net;

enum { WINDOW = 14600, UDP_KEEP = 64, MAX_TASKS_ = 6, OPEN_LIMIT = 20 * HZ, E_RESET = 104, E_UNREACH = 118, E_TIMEOUT = 113, E_NOTCONN = 128 };

struct Sock {
    CSocket *s;
    int state;                 /* 0 opening, 1 open, negative: error */
    bool tcp, cancel;          /* cancel: the task deletes this when it is done */
    uint16_t own_port, port;
    unsigned t0;               /* when opening began */
    char name[256];
};
static Sock *s_sock[UCINET_ALL];
enum { FLAG_ACK = 1 << 12, FLAG_RESET = 1 << 10 };      /* as in Circle's tcpconnection.cpp */

static CNetConnection *conn_of(CSocket *s)
{
    CPtrArray &a = s->m_pTransportLayer->m_pConnection;
    const int h = s->m_hConnection;
    return h >= 0 && h < int(a.GetCount()) ? static_cast<CNetConnection *>(a[unsigned(h)]) : nullptr;
}
static CNetConnection *alive(const Sock *k)
{
    CNetConnection *c = k->s ? conn_of(k->s) : nullptr;
    return c && c->GetOwnPort() == k->own_port && c->m_nForeignPort == k->port &&
           c->GetProtocol() == (k->tcp ? IPPROTO_TCP : IPPROTO_UDP) ? c : nullptr;
}
/* Data nobody will read: tell the sender to stop. */
static void cut_off(CTCPConnection *c)
{
    c->SendSegment(FLAG_RESET | FLAG_ACK, c->m_nSND_NXT, c->m_nRCV_NXT);
    c->m_RxQueue.Flush(); c->m_TxQueue.Flush(); c->m_RetransmissionQueue.Flush();
    c->m_nErrno = -1; c->m_State = TCPStateClosed;
}
static void destroy(Sock *k)
{
    if (k->s) {
        CNetConnection *a = alive(k);
        if (!a) k->s->m_hConnection = -1;              /* not ours any more */
        else if (k->tcp) {
            CTCPConnection *c = static_cast<CTCPConnection *>(a);
            if (c->m_RxQueue.m_pFirst && c->m_State != TCPStateClosed) cut_off(c);
            else c->m_nRCV_WND = 512;                /* for the other side's last words */
        }
        delete k->s;
    }
    delete k;
}

/* ---- name lookup ---- */
static bool parse_ip(const char *p, u8 ip[4])
{
    for (int i = 0; i < 4; i++) {
        unsigned v = 0, n = 0;
        for (; *p >= '0' && *p <= '9' && n < 4; p++, n++) v = v * 10 + unsigned(*p - '0');
        if (!n || n > 3 || v > 255 || *p != (i < 3 ? '.' : 0)) return false;
        p++; ip[i] = u8(v);
    }
    return true;
}
/* Skips a name in a DNS message. 0: broken message. */
static unsigned skip_name(const u8 *m, unsigned p, unsigned len)
{
    while (p < len) {
        const u8 n = m[p];
        if (!n) return p + 1;
        if ((n & 0xc0) == 0xc0) return p + 2;
        if (n & 0xc0) return 0;
        p += n + 1u;
    }
    return 0;
}
static bool resolve(const char *name, u8 ip[4], const volatile bool *cancel)
{
    if (parse_ip(name, ip)) return true;
    const CIPAddress *dns = s_net->GetConfig()->GetDNSServer();
    if (dns->IsNull() || !*name) return false;

    static u16 s_id;
    u8 q[300]; unsigned n = 12;
    memset(q, 0, 12);
    s_id = u16(s_id * 31421u + CTimer::GetClockTicks());
    q[0] = u8(s_id >> 8); q[1] = u8(s_id);
    const u8 id0 = q[0], id1 = q[1];
    q[2] = 1; q[5] = 1;                                /* recursion wanted, one question */
    for (const char *p = name; *p; ) {
        const char *e = p;
        while (*e && *e != '.') e++;
        const unsigned l = unsigned(e - p);
        if (!l || l > 63 || n + l + 6 > sizeof q) return false;
        q[n++] = u8(l); memcpy(q + n, p, l); n += l;
        p = *e ? e + 1 : e;
    }
    q[n++] = 0; q[n++] = 0; q[n++] = 1; q[n++] = 0; q[n++] = 1;      /* address, internet */

    CSocket s(s_net, IPPROTO_UDP);
    CIPAddress server(*dns);
    if (s.Connect(server, 53) != 0) return false;
    u8 m[FRAME_BUFFER_SIZE];
    for (int tries = 0; tries < 4; tries++) {
        if (s.Send(q, n, MSG_DONTWAIT) < 0) return false;
        for (int t = 0; t < 100 && !*cancel; t++) {
            CScheduler::Get()->MsSleep(10);
            const int r = s.Receive(m, sizeof m, MSG_DONTWAIT);
            if (r < 0) return false;
            const unsigned len = unsigned(r);
            if (len < 12 || m[0] != id0 || m[1] != id1 || !(m[2] & 0x80)) continue;
            if (m[3] & 0x0f) return false;             /* no such name */
            unsigned p = 12;
            for (unsigned i = m[4] << 8 | m[5]; i--; ) {
                p = skip_name(m, p, len);
                if (!p || p + 4 > len) return false;
                p += 4;
            }
            for (unsigned i = m[6] << 8 | m[7]; i--; ) {
                p = skip_name(m, p, len);
                if (!p || p + 10 > len) return false;
                const unsigned l = m[p + 8] << 8 | m[p + 9];
                if (p + 10 + l > len) return false;
                if (m[p] == 0 && m[p + 1] == 1 && m[p + 2] == 0 && m[p + 3] == 1 && l == 4) { memcpy(ip, m + p + 10, 4); return true; }
                p += 10 + l;
            }
            return false;
        }
        if (*cancel) return false;
    }
    return false;
}

/* ---- opening ---- */
class OpenTask : public CTask {
    Sock *k;
public:
    explicit OpenTask(Sock *sock) : k(sock) { SetName("ucinet"); }
    void Run() override
    {
        int r;
        u8 ip[4];
        if (!resolve(k->name, ip, &k->cancel)) r = UCI_NET_NOHOST;
        else {
            CIPAddress a(ip);
            const unsigned t0 = CTimer::Get()->GetTicks();
            CSocket *s = new CSocket(s_net, k->tcp ? IPPROTO_TCP : IPPROTO_UDP);
            CNetConnection *c;
            if (s->Connect(a, k->port) == 0 && (c = conn_of(s)) != nullptr) {
                k->own_port = c->GetOwnPort(); k->s = s;
                if (!k->tcp) s->SetOptionBroadcast(TRUE);
                r = 1;
            } else {
                /* Circle does not say why: a refusal comes quickly. lwIP reports a timeout as "aborted" (113). */
                r = CTimer::Get()->GetTicks() - t0 < HZ * 7 / 10 ? -E_RESET : -E_TIMEOUT;
                s->m_hConnection = -1;
                delete s;
            }
        }
        ucinet_stat.opening--;
        if (r == 1) ucinet_stat.opened++; else ucinet_stat.failed++;
        k->state = r;
        if (k->cancel) destroy(k);
        else if (r == 1) ucinet_stat.open++;
    }
};

void ucinet_start(CNetSubSystem *net) { s_net = net; }
uint32_t ucinet_millis() { return CTimer::Get()->GetTicks() * (1000 / HZ); }

bool ucinet_info(uint8_t mac[6], uint8_t ip[12])
{
    memset(ip, 0, 12);
    if (!s_net) return false;
    const CMACAddress *m = s_net->GetNetDeviceLayer()->GetMACAddress();
    if (!m) return false;
    m->CopyTo(mac);
    if (s_net->IsRunning()) {
        const CNetConfig *c = s_net->GetConfig();
        c->GetIPAddress()->CopyTo(ip);
        memcpy(ip + 4, c->GetNetMask(), 4);
        c->GetDefaultGateway()->CopyTo(ip + 8);
    }
    return true;
}

void ucinet_open(unsigned h, bool tcp, const char *name, uint16_t port)
{
    Sock *k = new Sock;
    memset(k, 0, sizeof *k);
    s_sock[h] = k;
    k->tcp = tcp; k->port = port;
    const size_t n = strlen(name);
    if (!s_net || !s_net->IsRunning() || n >= sizeof k->name) { k->state = UCI_NET_NOHOST; return; }
    if (ucinet_stat.opening >= MAX_TASKS_) { k->state = UCI_NET_NOSOCKET; return; }
    if (!port) { k->state = -E_RESET; return; }
    memcpy(k->name, name, n);
    k->t0 = CTimer::Get()->GetTicks();
    ucinet_stat.opening++;
    new OpenTask(k);
}
int ucinet_state(unsigned h)
{
    const Sock *k = s_sock[h];
    if (!k) return UCI_NET_NOSOCKET;
    /* Circle keeps trying for minutes. The task ends later by itself. */
    if (!k->state && CTimer::Get()->GetTicks() - k->t0 > OPEN_LIMIT) return -E_TIMEOUT;
    return k->state;
}

void ucinet_close(unsigned h)
{
    Sock *k = s_sock[h];
    s_sock[h] = nullptr;
    if (!k) return;
    if (k->state == 0) { k->cancel = true; return; }
    if (k->state == 1) ucinet_stat.open--;
    destroy(k);
}

int ucinet_recv(unsigned h, uint8_t *buf, unsigned size)
{
    Sock *k = s_sock[h];
    if (!k || k->state != 1) return -E_NOTCONN;
    if (!alive(k)) return -E_RESET;
    const int r = k->s->Receive(buf, size, MSG_DONTWAIT);
    if (r > 0) { ucinet_stat.rx += u32(r); return r; }
    if (!r || !k->tcp) return 0;
    const CTCPConnection *c = static_cast<const CTCPConnection *>(alive(k));
    return c && c->m_nErrno >= 0 ? int(UCI_NET_CLOSED) : -int(E_RESET);
}
int ucinet_send(unsigned h, const uint8_t *buf, unsigned n)
{
    Sock *k = s_sock[h];
    if (!k || k->state != 1 || !alive(k)) return -E_NOTCONN;
    const int r = k->s->Send(buf, n, MSG_DONTWAIT);
    if (r < 0) return k->tcp ? -int(E_NOTCONN) : -int(E_UNREACH);
    ucinet_stat.tx += u32(r);
    return r;
}

/* As in Circle's netqueue.cpp. */
struct TNetQueueEntry {
    volatile TNetQueueEntry *pPrev, *pNext;
    unsigned nLength;
    unsigned char Buffer[FRAME_BUFFER_SIZE];
    void *pParam;
};
static unsigned queued(CNetQueue &q, unsigned *count)
{
    unsigned n = 0; *count = 0;
    for (volatile TNetQueueEntry *e = q.m_pFirst; e; e = e->pNext) { n += e->nLength; ++*count; }
    return n;
}
unsigned ucinet_unsent(unsigned h)
{
    const Sock *k = s_sock[h];
    CNetConnection *a = k && k->state == 1 && k->tcp ? alive(k) : nullptr;
    unsigned count;
    return a ? queued(static_cast<CTCPConnection *>(a)->m_TxQueue, &count) : 0;
}
bool ucinet_peer(unsigned h, char ip[16])
{
    const Sock *k = s_sock[h];
    CNetConnection *a = k && k->state == 1 ? alive(k) : nullptr;
    if (!a) return false;
    CString s; a->m_ForeignIP.Format(&s);
    if (s.GetLength() > 15) return false;
    strcpy(ip, s);
    return true;
}
/* ---- listening ---- */
/* Each port has a few connections waiting to be used, so that several can
   come at once. Accept() of CSocket would wait. */
static struct { uint16_t port; int h[3]; } s_listen[UCINET_LISTEN];
static CTCPConnection *waiting(unsigned l, int h)
{
    CPtrArray &a = s_net->GetTransportLayer()->m_pConnection;
    CNetConnection *c = h >= 0 && h < int(a.GetCount()) ? static_cast<CNetConnection *>(a[unsigned(h)]) : nullptr;
    return c && c->GetOwnPort() == s_listen[l].port && c->GetProtocol() == IPPROTO_TCP ? static_cast<CTCPConnection *>(c) : nullptr;
}
bool ucinet_listen(unsigned l, uint16_t port)
{
    if (!s_net || !s_net->IsRunning()) return false;
    CTransportLayer *t = s_net->GetTransportLayer();
    for (unsigned i = 0; i < t->m_pConnection.GetCount(); i++) {
        CNetConnection *c = static_cast<CNetConnection *>(t->m_pConnection[i]);
        /* What is left of older connections to port 21 does not matter. */
        if (l && c && c->GetProtocol() == IPPROTO_TCP && c->GetOwnPort() == port) return false;
    }
    s_listen[l].port = port;
    for (unsigned i = 0; i < 3; i++) s_listen[l].h[i] = l && i ? -1 : t->Listen(port, IPPROTO_TCP);
    return true;
}
void ucinet_unlisten(unsigned l)
{
    if (!s_listen[l].port || !s_net) return;
    for (int &h : s_listen[l].h) {
        CTCPConnection *c = waiting(l, h);
        if (c && c->m_State != TCPStateClosed && !c->m_bFINQueued) c->Close();
        h = -1;
    }
    s_listen[l].port = 0;
}
static void end_waiting();
bool ucinet_accept(unsigned l, unsigned h)
{
    if (!s_listen[l].port || !s_net) return false;
    end_waiting();                                   /* ucinet_step() rests while the menu is open */
    if (CTCPConnection::s_nConnections > 800) return false;          /* leave the web page some */
    for (unsigned i = 0; i < (l ? 1u : 3u); i++) {
        int &w = s_listen[l].h[i];
        CTCPConnection *c = waiting(l, w);
        if (!c || c->m_State == TCPStateClosed) { w = s_net->GetTransportLayer()->Listen(s_listen[l].port, IPPROTO_TCP); continue; }
        if (c->m_State < TCPStateEstablished) continue;
        Sock *k = new Sock;
        memset(k, 0, sizeof *k);
        k->s = new CSocket(s_net, IPPROTO_TCP);
        k->s->m_hConnection = w;
        k->tcp = true; k->state = 1; k->own_port = s_listen[l].port; k->port = c->m_nForeignPort;
        s_sock[h] = k;
        ucinet_stat.open++; ucinet_stat.opened++;
        w = s_net->GetTransportLayer()->Listen(s_listen[l].port, IPPROTO_TCP);
        return true;
    }
    return false;
}
/* A connection we closed waits up to 60 s for the other side to finish. What
   still comes in meanwhile is kept, and nobody reads it: a sender that goes
   on (a board after we hang up, a cancelled download) filled the memory until
   the network stopped. Applies to every connection, also the web server's.
   Whatever the reason, none may keep more than 32 MB unread. */
static void end_talkers()
{
    if (!s_net || !s_net->IsRunning()) return;
    CTransportLayer *t = s_net->GetTransportLayer();
    if (!t) return;
    for (unsigned i = 0; i < t->m_pConnection.GetCount(); i++) {
        CNetConnection *n = static_cast<CNetConnection *>(t->m_pConnection[i]);
        if (!n || n->GetProtocol() != IPPROTO_TCP) continue;
        CTCPConnection *c = static_cast<CTCPConnection *>(n);
        if (c->m_State == TCPStateClosed || !c->m_RxQueue.m_pFirst) continue;
        const bool closing = c->m_bFINQueued || c->m_State == TCPStateFinWait1 || c->m_State == TCPStateFinWait2;
        unsigned count;
        const unsigned n_ = queued(c->m_RxQueue, &count);
        if (n_ <= (closing ? 4096u : 32u << 20)) continue;
        ucinet_stat.cut++;
        ucinet_stat.cut_state = c->m_State | u32(closing) << 8 | u32(c->m_nRCV_WND) << 16;
        cut_off(c);
    }
}
unsigned ucinet_sending()
{
    unsigned n = 0;
    if (s_net) queued(s_net->GetNetDeviceLayer()->m_TxQueue, &n);
    return n;
}
void ucinet_count(unsigned n[14])
{
    memset(n, 0, 14 * sizeof *n);
    n[11] = CTCPConnection::s_nConnections;
    if (!s_net || !s_net->IsRunning()) return;
    CPtrArray &a = s_net->GetTransportLayer()->m_pConnection;
    for (unsigned i = 0; i < a.GetCount(); i++) {
        CNetConnection *c = static_cast<CNetConnection *>(a[i]);
        if (!c || c->GetProtocol() != IPPROTO_TCP) continue;
        const unsigned s = static_cast<CTCPConnection *>(c)->m_State;
        n[s < 11 ? s : 0]++;
        if (s == TCPStateListen && c->GetOwnPort() == 80) n[12]++;
        if (s == TCPStateListen && c->GetOwnPort() == 21) n[13]++;
    }
}
/* A finished connection waits 60 s for late packets or the other side, and Circle takes no new
   one beyond 1000: a folder with many small files would stop FTP and the web
   page. With many of them the oldest go early. */
static void end_waiting()
{
    if (CTCPConnection::s_nConnections < 200 || !s_net || !s_net->IsRunning()) return;
    CPtrArray &a = s_net->GetTransportLayer()->m_pConnection;
    static unsigned at;
    unsigned many = CTCPConnection::s_nConnections - 150;
    for (unsigned i = 0, n = a.GetCount(); i < n && many; i++, at++) {
        if (at >= n) at = 0;
        CNetConnection *c = static_cast<CNetConnection *>(a[at]);
        if (!c || c->GetProtocol() != IPPROTO_TCP) continue;
        CTCPConnection *t = static_cast<CTCPConnection *>(c);
        if (t->m_State == TCPStateTimeWait || t->m_State == TCPStateFinWait2) { t->m_State = TCPStateClosed; many--; }
    }
}
void ucinet_step()
{
    end_talkers();
    end_waiting();
    if (!ucinet_stat.open) return;
    for (Sock *k : s_sock) {
        if (!k || k->state != 1) continue;
        CNetConnection *a = alive(k);
        if (!a) continue;
        unsigned count;
        if (k->tcp) {
            CTCPConnection *c = static_cast<CTCPConnection *>(a);
            const unsigned n = queued(c->m_RxQueue, &count), was = c->m_nRCV_WND, now = n < WINDOW ? WINDOW - n : 0;
            if (n > ucinet_stat.max_queued) ucinet_stat.max_queued = n;
            /* Open the window in larger steps, and tell the sender. */
            if (now < was) c->m_nRCV_WND = now;
            else if (now > was && now >= WINDOW / 2) {
                c->m_nRCV_WND = now;
                if (was < WINDOW / 2 && c->m_State == TCPStateEstablished) {
                    c->SendSegment(FLAG_ACK, c->m_nSND_NXT, c->m_nRCV_NXT);
                    ucinet_stat.window_updates++;
                }
            }
        } else {
            CUDPConnection *c = static_cast<CUDPConnection *>(a);
            queued(c->m_RxQueue, &count);
            static u8 junk[FRAME_BUFFER_SIZE];
            for (; count > UDP_KEEP; count--) { k->s->Receive(junk, sizeof junk, MSG_DONTWAIT); ucinet_stat.dropped++; }
        }
    }
}
