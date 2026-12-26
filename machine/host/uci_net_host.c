/* SPDX-License-Identifier: GPL-2.0-or-later
 * UCI sockets for the PC emulator (Winsock). Opening waits here. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../uci.h"
static struct { SOCKET s; int state; bool tcp; } k[UCI_SOCKETS + 5];      /* and those of menu, modem, network time and FTP */

uint32_t hn_millis(void) { return GetTickCount(); }
bool hn_info(uint8_t mac[6], uint8_t ip[12])
{
    static const uint8_t m[6] = { 2, 0, 0, 0, 0, 1 }, i[12] = { 127, 0, 0, 1, 255, 0, 0, 0, 0, 0, 0, 0 };
    memcpy(mac, m, 6); memcpy(ip, i, 12); return true;
}
static int err(void)
{
    switch (WSAGetLastError()) { case WSAEWOULDBLOCK: return 0; case WSAENOTCONN: return -128; default: return -104; }
}
void hn_open(unsigned h, bool tcp, const char *name, uint16_t port)
{
    static bool up; WSADATA w; struct addrinfo hint = { .ai_family = AF_INET }, *a = NULL; char p[8]; u_long on = 1;
    if (!up) { WSAStartup(0x202, &w); up = true; }
    k[h].tcp = tcp; k[h].s = INVALID_SOCKET;
    hint.ai_socktype = tcp ? SOCK_STREAM : SOCK_DGRAM;
    snprintf(p, sizeof p, "%u", port);
    if (getaddrinfo(name, p, &hint, &a) || !a) { k[h].state = UCI_NET_NOHOST; return; }
    k[h].s = socket(AF_INET, hint.ai_socktype, 0);
    k[h].state = connect(k[h].s, a->ai_addr, (int)a->ai_addrlen) ? -104 : 1;
    ioctlsocket(k[h].s, FIONBIO, &on);
    freeaddrinfo(a);
}
int hn_state(unsigned h) { return k[h].state; }
int hn_recv(unsigned h, uint8_t *b, unsigned n)
{
    const int r = recv(k[h].s, (char *)b, (int)n, 0);
    return r > 0 ? r : r == 0 ? (k[h].tcp ? UCI_NET_CLOSED : 0) : err();
}
int hn_send(unsigned h, const uint8_t *b, unsigned n) { const int r = send(k[h].s, (const char *)b, (int)n, 0); return r < 0 ? err() : r; }
void hn_close(unsigned h) { if (k[h].s && k[h].s != INVALID_SOCKET) closesocket(k[h].s); k[h].s = 0; k[h].state = 0; }
bool hn_peer(unsigned h, char ip[16])
{
    struct sockaddr_in a; int n = sizeof a;
    if (getpeername(k[h].s, (struct sockaddr *)&a, &n)) return false;
    snprintf(ip, 16, "%s", inet_ntoa(a.sin_addr)); return true;
}
