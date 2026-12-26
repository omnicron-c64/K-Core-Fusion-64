/* SPDX-License-Identifier: GPL-2.0-or-later
 * The emulated printer as a listener on the serial bus; included by c64.c.
 *
 * It only pulls DATA when it is the listener, or as the only device on the
 * bus: a loader that uses ATN for data does not meet it. */
#include "printer.h"

enum { PB_IDLE, PB_ACK, PB_BUSY, PB_READY, PB_EOI, PB_LAST, PB_BITS };
static struct {
    bool on, atn, clk, listen, leave, name, first;   /* leave: just told to stop; first: ATN is new, no byte yet */
    uint8_t number, state, sa, bits, nbits;
    CLOCK t, atn_t;
} pb = { .number = 4 };

static inline bool prn_listens(void) { return pb.on && pb.listen && !pb.atn; }
static bool pb_room(void) { return prn_in - __atomic_load_n(&prn_out, __ATOMIC_ACQUIRE) < PRN_RING - 4; }

static void pb_byte(uint8_t b)
{
    if (pb.atn) {
        if (b == 0x3f) { pb.leave = pb.listen; pb.listen = false; }
        else if ((b & 0xe0) == 0x20) { if ((b & 0x1f) == pb.number) { pb.listen = true; pb.name = false; pb.sa = 0; } }
        else if (pb.listen && b >= 0x60 && !(b & 0x80)) { pb.sa = b & 0x1f; pb.name = false; }
        else if (pb.listen && b >= 0xe0) pb.name = true;       /* OPEN, CLOSE: a file name may follow */
        return;
    }
    if (pb.name) return;
    prn_ring[prn_in % PRN_RING] = (uint16_t)(pb.sa << 8 | b);
    __atomic_store_n(&prn_in, prn_in + 1, __ATOMIC_RELEASE);
}

/* The C64's outputs changed: bit 3 ATN, 4 CLK, 5 DATA, 1 = pulled low. */
static void prn_bus_write(uint8_t pins)
{
    const bool atn = pins & 0x08, clk = pins & 0x10;
    if (atn != pb.atn) {
        pb.atn = atn; pb.first = atn; pb.leave = false; pb.atn_t = maincpu_clk;
        pb.state = atn || pb.listen ? PB_ACK : PB_IDLE;
        pb.nbits = 0;
    }
    if (clk == pb.clk) return;
    pb.clk = clk;
    if (!clk) {
        pb.first = false;
        if (pb.state == PB_ACK) { pb.state = !pb.atn && !pb_room() ? PB_BUSY : PB_READY; pb.t = maincpu_clk; pb.nbits = 0; }
        else if (pb.state == PB_BITS) { pb.bits = (uint8_t)(pb.bits >> 1 | (pins & 0x20 ? 0 : 0x80)); pb.nbits++; }
    } else if (pb.state == PB_READY || pb.state == PB_EOI || pb.state == PB_LAST) pb.state = PB_BITS;
    else if (pb.state == PB_BITS && pb.nbits == 8) { pb_byte(pb.bits); pb.state = PB_ACK; pb.nbits = 0; }
}

/* Does the printer pull DATA now? */
static bool prn_bus_pulls(void)
{
    if (!pb.listen && !pb.leave) return pb.first && pb.clk && !drive_enabled && maincpu_clk - pb.atn_t >= 600;
    switch (pb.state) {
    case PB_ACK: return true;
    case PB_BUSY: if (!pb_room()) return true; pb.state = PB_READY; pb.t = maincpu_clk; return false;
    case PB_READY:                       /* no bit for 0.25 ms: the last byte, to be confirmed */
        if (pb.atn || maincpu_clk - pb.t < 250) return false;
        pb.state = PB_EOI; pb.t = maincpu_clk; return true;
    case PB_EOI: if (maincpu_clk - pb.t < 80) return true; pb.state = PB_LAST; return false;
    }
    return false;
}
static void prn_bus_reset(void) { pb.listen = pb.leave = pb.atn = pb.clk = pb.first = false; pb.state = PB_IDLE; }
/* Emulation paused. */
void c64_set_printer(bool on, int number) { if (on != pb.on || number != pb.number) prn_bus_reset(); pb.on = on; pb.number = (uint8_t)number; }
bool c64_printer(void) { return pb.on; }
