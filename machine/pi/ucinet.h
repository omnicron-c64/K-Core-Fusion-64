/* SPDX-License-Identifier: GPL-2.0-or-later
 * Network sockets for UCI programs, on Circle's TCP/IP. Core 0's main task
 * only; nothing waits. */
#ifndef RK_UCINET_H
#define RK_UCINET_H
#include <circle/net/netsubsystem.h>
#include <stdint.h>

enum { UCINET_MENU = 16, UCINET_MODEM, UCINET_TIME, UCINET_FTP, UCINET_FTP_DATA, UCINET_FTPD, UCINET_STREAM = UCINET_FTPD + 12, UCINET_ALL = UCINET_STREAM + 3, UCINET_LISTEN = 7 };     /* the own sockets of menu, modem, network time, FTP and the FTP server, after those of UCI programs */
void ucinet_start(CNetSubSystem *net);
/* Main loop: limits what a fast sender may have on its way to us. */
void ucinet_step();

uint32_t ucinet_millis();
bool ucinet_info(uint8_t mac[6], uint8_t ip[12]);
void ucinet_open(unsigned h, bool tcp, const char *name, uint16_t port);
int ucinet_state(unsigned h);
int ucinet_recv(unsigned h, uint8_t *buf, unsigned size);
int ucinet_send(unsigned h, const uint8_t *buf, unsigned n);
void ucinet_close(unsigned h);
/* What ucinet_send took and is still waiting here: it takes any amount. */
unsigned ucinet_unsent(unsigned h);
/* The other end's address, "10.0.0.5". */
bool ucinet_peer(unsigned h, char ip[16]);
/* Let others connect, listener l (0 to UCINET_LISTEN - 1). false: the port is
   taken, or there is no network. */
bool ucinet_listen(unsigned l, uint16_t port);
void ucinet_unlisten(unsigned l);
/* Is somebody there? Then socket h is the connection. */
bool ucinet_accept(unsigned l, unsigned h);

/* TCP connections by their state (Circle's TTCPState), [11] all it counts,
   [12] waiting for port 80, [13] for 21. */
void ucinet_count(unsigned n[14]);
/* Packets that wait for the network chip. */
unsigned ucinet_sending();
struct UciNetStats { uint32_t opened, failed, open, opening, rx, tx, max_queued, window_updates, dropped, cut, cut_state; };
extern UciNetStats ucinet_stat;
#endif
