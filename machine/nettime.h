/* SPDX-License-Identifier: GPL-2.0-or-later
 * Time from an NTP server, and time zones. No Circle calls: the sockets come
 * from the caller, so that all of it runs on the PC too. */
#ifndef RK_NETTIME_H
#define RK_NETTIME_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* ---- time zones ---- */
typedef struct { const char *name, *label; int16_t minutes; uint8_t rule; } nt_zone;   /* name: as in the tz database */
extern const nt_zone nt_zones[];
extern const int nt_zone_count;
int nt_zone_find(const char *name);                 /* -1: not known */
enum { NT_SUMMER_AUTO = 0, NT_SUMMER_OFF, NT_SUMMER_ON };
/* Minutes to add to UTC (seconds since 1970). */
int nt_offset(int zone, int summer, uint64_t utc);

/* ---- the client ---- */
typedef struct {
    void (*open)(unsigned h, bool tcp, const char *name, uint16_t port);
    int (*state)(unsigned h);                       /* 0 opening, 1 open, negative: failed */
    int (*recv)(unsigned h, uint8_t *b, unsigned n);
    int (*send)(unsigned h, const uint8_t *b, unsigned n);
    void (*close)(unsigned h);
    unsigned handle;
} nt_net;
enum { NT_OFF = 0, NT_WAIT, NT_ASKING, NT_SET, NT_FAILED };
typedef struct {
    int state;                                      /* NT_SET stays while later requests fail */
    const char *why;                                /* the last failure, NULL: none */
    uint32_t asked, answered, delay_ms;
} nt_status;
void nt_start(const nt_net *net);
void nt_config(bool on, const char *server);        /* a change asks at once */
void nt_ask(void);                                  /* ask now */
/* Main loop. ms: a clock that only runs. net_up: there is a network.
   true: a new time has come. */
bool nt_step(uint64_t ms, bool net_up);
/* Milliseconds since 1970, UTC. false: not known yet. */
bool nt_utc(uint64_t ms, uint64_t *utc_ms);
const nt_status *nt_info(void);
/* An answer (48 bytes or more) to a request whose transmit time was sent8.
   NULL and the server's times, ms since 1970, or why it is no good. */
const char *nt_parse(const uint8_t *b, unsigned n, const uint8_t sent8[8], uint64_t *received, uint64_t *sent);
#ifdef __cplusplus
}
#endif
#endif
