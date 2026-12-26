/* SPDX-License-Identifier: GPL-2.0-or-later
 * RAD Kawari machine: an emulated printer on the serial bus. The bus side
 * (printer-bus.c, part of c64.c) runs on the CPU's core and puts the bytes
 * into a ring; prn_step() on core 0 prints them on a page in memory and
 * stores it as a file. */
#ifndef RK_PRINTER_H
#define RK_PRINTER_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { PRN_MPS801, PRN_EPSON, PRN_OKIMATE, PRN_TYPES };
enum { PRN_PNG, PRN_TEXT, PRN_RAW, PRN_OUTPUTS };

/* The ring: secondary address << 8 | byte. */
#ifndef PRN_RING
#define PRN_RING 65536u
#endif
extern uint16_t prn_ring[PRN_RING];
extern volatile uint32_t prn_in, prn_out;

typedef struct {
    bool (*exists)(const char *name);
    bool (*store)(const char *name, const uint8_t *d, unsigned n);
    void (*yield)(void);                 /* now and then during long work */
} prn_host;
typedef struct {
    uint32_t bytes, pages, failed;
    bool on_paper;                       /* something is on the page */
    char file[24];                       /* the last file stored */
} prn_status;
extern prn_status prn_stat;

void prn_init(const prn_host *h);
void prn_setup(int type, int output, bool add_lf);   /* ends the page if something changes */
/* Print up to max bytes. A page is stored when it is full, and as it is
   after 5 seconds without data (and again when more comes). */
void prn_step(unsigned max, uint32_t ms);
void prn_eject(void);                    /* print what waits, store, new page */
#ifdef __cplusplus
}
#endif
#endif
