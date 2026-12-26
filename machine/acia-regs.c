/* SPDX-License-Identifier: GPL-2.0-or-later
 * SwiftLink and Turbo232: a 6551 at $DE00 or $DF00 (part of c64.c), after
 * VICE src/aciacore.c. Core 2. The modem behind it is modem.c.
 *
 * +0 data, +1 status (a write resets), +2 command, +3 control; Turbo232
 * has +7 for 57600 to 230400 baud. Both run at twice the 6551's speeds.
 * One difference to the real thing helps programs: a byte the program has
 * not fetched yet is never lost; the next one waits (and asks again for
 * attention, as a new byte would have done). */
#include "c64.h"
#include "modem.h"
#define ACIA_CPS c64_hz

enum { ACIA_OVERRUN = 0x04, ACIA_RDRF = 0x08, ACIA_TDRE = 0x10, ACIA_NO_CARRIER = 0x40, ACIA_INT = 0x80 };
static struct {
    uint8_t on, irq_type;          /* 0 off, 1 SwiftLink, 2 Turbo232; 0 NMI, 1 IRQ */
    uint16_t base;
    uint8_t cmd, ctrl, ectrl, status, rx, tx, mask, tx_full, tx_run;
    uint32_t ticks;
    CLOCK rx_clk, tx_clk;
} acia;
static void acia_int(int v)
{
    uint8_t *const l = acia.irq_type ? &acia_irq : &acia_nmi;
    if (v != *l) { *l = (uint8_t)v; acia_int_clk = maincpu_clk; }
}
static void acia_speed(void)
{
    static const uint32_t x100[16] = { 1000, 5000, 7500, 10992, 13458, 15000, 30000, 60000, 120000, 180000, 240000, 360000, 480000, 720000, 960000, 1920000 };
    static const uint32_t fast[4] = { 23040000, 11520000, 5760000, 2880000 };
    const unsigned bits = 8 - (acia.ctrl >> 5 & 3);
    const uint32_t rate = !(acia.ctrl & 15) && acia.on == 2 ? fast[acia.ectrl & 3] : x100[acia.ctrl & 15] * 2;
    acia.mask = (uint8_t)(0xff >> (8 - bits));
    acia.ticks = (uint32_t)((uint64_t)ACIA_CPS * 100 * (bits + 2 + (acia.cmd >> 5 & 1) + (acia.ctrl >> 7)) / rate);
    __atomic_store_n(&modem_sh.bps, rate / 100, __ATOMIC_RELAXED);
    acia.rx_clk = maincpu_clk + acia.ticks;
}
static inline bool acia_rts(void) { return (acia.cmd & 0x0c) != 0; }
static inline bool acia_txirq(void) { return (acia.cmd & 0x0d) == 0x05; }
static void acia_lines(void) { __atomic_store_n(&modem_sh.dtr, acia.on && (acia.cmd & 1), __ATOMIC_RELEASE); }

/* Every 32 cycles and before each access. */
static void acia_poll(void)
{
    if (acia.tx_run && maincpu_clk >= acia.tx_clk) {
        const uint8_t busy = acia.tx_full;
        if (busy && ring_free(&modem_sh.to_net)) {
            ring_put(&modem_sh.to_net, acia.tx & acia.mask);
            acia.tx_full = 0; acia.status |= ACIA_TDRE;
        }
        if (acia_txirq() && !acia.tx_full) acia_int(1);
        acia.tx_run = busy || acia_txirq();
        acia.tx_clk = maincpu_clk - acia.tx_clk > acia.ticks ? maincpu_clk + acia.ticks : acia.tx_clk + acia.ticks;
    }
    if (maincpu_clk >= acia.rx_clk) {
        acia.rx_clk = maincpu_clk - acia.rx_clk > acia.ticks ? maincpu_clk + acia.ticks : acia.rx_clk + acia.ticks;
        if (!(acia.cmd & 1)) {                       /* not listening: lost, at the modem's speed (else the sender floods the network) */
            if (ring_used(&modem_sh.to_c64)) ring_get(&modem_sh.to_c64);
        } else if (acia_rts() && ring_used(&modem_sh.to_c64)) {
            if (!(acia.status & ACIA_RDRF)) { acia.rx = ring_get(&modem_sh.to_c64) & acia.mask; acia.status |= ACIA_RDRF; }
            if (!(acia.cmd & 2)) acia_int(1);
        }
    }
}
static void acia_tx_start(CLOCK delay) { if (!acia.tx_run) { acia.tx_run = 1; acia.tx_clk = maincpu_clk + delay; } }

/* A cartridge that uses this area answers instead of the modem. */
static bool acia_at(uint16_t a)
{
    if (!acia.on || (a & 0xfff8) != acia.base) return false;
    if (cart_kind < 0 || !(cart_io_uses() & (acia.base < 0xdf00 ? 1 : 2))) return true;
    return (cart_kind == CRT_ACTION_REPLAY || cart_kind == CRT_RETRO_REPLAY) && !cart_active;
}
/* STA (zp),Y reads the address a cycle before it writes. With Novaterm 9.6
 * that read took a waiting byte: such a read leaves it alone. */
static inline bool acia_spare(uint16_t a) { return acia_at(a) && !(a & (acia.on == 2 ? 7 : 3)); }
static uint8_t acia_read(uint16_t a)
{
    acia_poll();
    switch (a & (acia.on == 2 ? 7 : 3)) {
    case 0: acia.status &= 0xf0; return acia.rx;
    case 1: {
        const uint8_t v = acia.status | (acia_nmi | acia_irq ? ACIA_INT : 0)
                        | (__atomic_load_n(&modem_sh.dcd, __ATOMIC_ACQUIRE) ? 0 : ACIA_NO_CARRIER);
        if (acia_int_clk != maincpu_clk) acia_int(0);     /* one raised in this very cycle still reaches the CPU */
        return v;
    }
    case 2: return acia.cmd;
    case 3: return acia.ctrl;
    case 7: return acia.ectrl | (acia.ctrl & 15 ? 0 : 4);
    default: return 0xff;
    }
}
static void acia_store(uint16_t a, uint8_t v)
{
    acia_poll();
    switch (a & (acia.on == 2 ? 7 : 3)) {
    case 0:
        acia.tx = v;
        if (!(acia.cmd & 1)) return;
        acia.tx_full = 1; acia.status &= (uint8_t)~ACIA_TDRE;
        acia_tx_start(1);
        return;
    case 1:
        acia.status &= (uint8_t)~ACIA_OVERRUN;
        acia.status |= ACIA_TDRE;
        acia.cmd &= 0xe0;
        acia.tx_full = acia.tx_run = 0;
        acia_int(0); acia_lines();
        return;
    case 2: {
        const uint8_t was = acia.cmd;
        acia.cmd = v;
        if ((was ^ v) & 0x2d) { if ((was ^ v) & 0x21) acia_speed(); else if (acia_rts() && !(was & 0x0c)) acia.rx_clk = maincpu_clk + acia.ticks; }
        if (acia_txirq()) acia_tx_start(acia.ticks);
        acia_lines();
        return;
    }
    case 3: acia.ctrl = v; acia_speed(); return;
    case 7: if (!(acia.ctrl & 15)) { acia.ectrl = v & 3; acia_speed(); } return;
    }
}
static void acia_reset(void)
{
    acia_nmi = acia_irq = 0;
    acia.cmd = acia.ctrl = acia.ectrl = acia.tx_full = acia.tx_run = 0;
    acia.status = ACIA_TDRE;
    acia_speed(); acia_lines();
}
void c64_set_modem(int mode, uint16_t base, bool irq)
{
    acia_reset();
    acia.on = (uint8_t)mode; acia.base = base; acia.irq_type = acia_irq_type = irq;
    acia_speed(); acia_lines();
}
int c64_modem(void) { return acia.on; }
