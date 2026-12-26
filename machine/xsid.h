/* SPDX-License-Identifier: GPL-2.0-or-later
 * More SIDs. Two groups, as the Ultimate's two UltiSIDs: SID 1 at $D400
 * (the copy of the real chip) and SID 2 at an address of its own. "Range
 * split" makes 2 or 4 SIDs of each, told apart by address lines. The SIDs
 * are numbered 0-7: group * 4 + part. They sound on HDMI only (audio.cpp);
 * number 0 is also the real SID, which gets all accesses to $D400-$D7FF that
 * no other SID takes. */
#ifndef RK_XSID_H
#define RK_XSID_H
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XSID_COUNT 8
#define XSID_SPLITS 8
/* Address lines A5-A8 of each split setting, in the Ultimate's order: off,
   1/2 (A5), (A6), (A7), (A8), 1/4 (A5,A6), (A5,A8), (A7,A8). */
extern const uint16_t xsid_split_lines[XSID_SPLITS];

/* Which SID answers in each 32-byte block: 0 none, else number + 1.
   Blocks 0-31: $D400-$D7FF, 32-47: $DE00-$DFFF. */
extern uint8_t xsid_block[48];
extern bool xsid_any;                  /* there are more than SID 1 */
extern uint8_t xsid_mapped;            /* bit n: SID n has an address */

/* address2: SID 2's, 0 = none. */
void xsid_set(uint16_t address2, unsigned split, bool mirror);
/* A .sid tune's SIDs: number 0 at $D400, 4 at address2, 7 at address3 (0 =
   none), nothing mirrored. Number 7 is then a group of its own, group 2. */
void xsid_set_tune(uint16_t address2, uint16_t address3);
extern bool xsid_third;
static inline unsigned xsid_group(unsigned n) { return n < 4 ? 0 : n == 7 && xsid_third ? 2 : 1; }
void xsid_set_model(unsigned group, int model_8580);   /* for reads of $D41B */

static inline unsigned xsid_block_of(uint16_t a)
{
    return a < 0xde00 ? (a >> 5) & 31 : 32 + ((a >> 5) & 15);
}

/* The emulation's side of SIDs 1-7: what programs can read back (voice 3's
   waveform and envelope, used to find SIDs and for random numbers). */
void xsid_write(unsigned n, unsigned reg, uint8_t v, uint64_t clk);
uint8_t xsid_read(unsigned n, unsigned reg, uint64_t clk);
void xsid_reset(void);

#ifdef __cplusplus
}
#endif
#endif
