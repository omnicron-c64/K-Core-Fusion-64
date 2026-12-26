/* SPDX-License-Identifier: GPL-2.0-or-later
 * RAD Kawari machine: IP addresses as text, the check of the network
 * settings, and the answer to a Windows name query (NetBIOS, RFC 1002). */
#ifndef RK_NETADDR_H
#define RK_NETADDR_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
bool net_parse4(const char *s, uint8_t ip[4]);              /* "192.168.1.20" */
/* What is wrong with a fixed address, or NULL. gateway and dns may be "". */
const char *net_problem(const char *ip, const char *mask, const char *gateway, const char *dns);
/* 1-15 letters, digits and hyphens, no hyphen at the ends. */
#define NET_NAME_MAX 15
bool net_name_ok(const char *s);
/* The answer to query q if it asks for this name: its length, else 0. */
#define NBNS_PORT 137
#define NBNS_ANSWER 62
unsigned nbns_answer(const uint8_t *q, unsigned len, const char *name, const uint8_t ip[4], uint8_t out[NBNS_ANSWER]);
#ifdef __cplusplus
}
#endif
#endif
