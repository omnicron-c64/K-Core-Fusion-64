/* SPDX-License-Identifier: GPL-2.0-or-later
 * GMod2's EEPROM and flash (cart-gmod2.c) against VICE's own chip code,
 * with random commands. Run gmod2_test.sh; needs VICE's sources. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include "alarm.h"
#include "flash040.h"
#include "m93c86.h"

CLOCK maincpu_clk;
int maincpu_rmw_flag;

/* ---- what cart-gmod2.c needs from cart.c ---- */
enum { CMODE_8K, CMODE_16K, CMODE_OFF, CRT_GMOD2 = 60 };
static uint8_t cart_lo[0x100000], cart_special, cart_reg, cart_flash_wr;
static int cart_kind = CRT_GMOD2, mode;
static unsigned cart_lo_bank;
static void cart_set_banks(unsigned lo, unsigned hi) { (void)hi; cart_lo_bank = lo; }
static void cart_set_mode(int m) { mode = m; }
static uint8_t open_bus(void) { return 0x5a; }
#include "../cart-gmod2.c"

/* ---- VICE's alarms ---- */
struct alarm_s { alarm_callback_t f; void *d; CLOCK at; } one;
alarm_t *alarm_new(alarm_context_t *c, const char *n, alarm_callback_t f, void *d) { (void)c; (void)n; one.f = f; one.d = d; one.at = CLOCK_MAX; return &one; }
void alarm_destroy(alarm_t *a) { (void)a; }
void alarm_set(alarm_t *a, CLOCK c) { a->at = c; }
void alarm_unset(alarm_t *a) { a->at = CLOCK_MAX; }
static void pass(unsigned n)
{
    const CLOCK end = maincpu_clk + n;
    while (one.at <= end) { maincpu_clk = one.at; one.f(0, one.d); }
    maincpu_clk = end;
}

static unsigned checks, wrong;
static uint32_t rnd_s;
static unsigned rnd(unsigned n) { rnd_s ^= rnd_s << 13; rnd_s ^= rnd_s >> 17; rnd_s ^= rnd_s << 5; return rnd_s % n; }
static void same(unsigned a, unsigned b, const char *what) { checks++; if (a != b && wrong++ < 10) printf("%s: here %02X, VICE %02X\n", what, a, b); }

/* A write to $DE00, as gmod2_io1_store does it. */
static void io(uint8_t v)
{
    gmod2_store(v);
    m93c86_write_select(v >> 6 & 1);
    if (v & 0x40) { m93c86_write_data(v >> 4 & 1); m93c86_write_clock(v >> 5 & 1); }
}
static void look(void) { same(ee_read(), m93c86_read_data(), "EEPROM data out"); }
static void bit(unsigned b)
{
    const uint8_t v = (uint8_t)(0x40 | (b ? 0x10 : 0));
    io(v); if (!rnd(4)) look();
    io(v | 0x20); if (!rnd(4)) look();
    io(v);
}
static void bits(uint32_t v, int n) { while (n--) bit(v >> n & 1); }
static uint8_t vdata[2048];
static void ee_same(void)
{
    /* VICE keeps the contents to itself: read them all in one go. */
    io(0); io(0x40); bits(6, 3); bits(0, 10);
    for (unsigned i = 0; i < 2048; i++) {
        unsigned a = 0, b = 0;
        for (int k = 0; k < 8; k++) { io(0x60); a = a << 1 | ee_read(); b = b << 1 | m93c86_read_data(); io(0x40); }
        same(a, b, "EEPROM contents by reading"); same(ee_data[i], b, "EEPROM contents"); vdata[i] = (uint8_t)b;
    }
    io(0);
}
static void ee_test(unsigned n)
{
    io(0); io(0x40); bits(0x13, 5); bits(0, 8); io(0);      /* VICE starts with zeros: */
    io(0x40); bits(0x11, 5); bits(0, 8); bits(0, 16); io(0); io(0x40); look(); look(); io(0);
    while (n--) {
        if (rnd(3) == 0) io((uint8_t)(rnd(64) & ~0x20u));   /* bank switching in between */
        io(0); io(0x40);
        for (unsigned z = rnd(3); z; z--) bit(0);           /* zeros before the start bit */
        const unsigned a = rnd(8) ? rnd(16) : rnd(1024);
        bool poll = false;
        switch (rnd(16)) {
        case 0: bits(0x13, 5); bits(rnd(256), 8); break;                       /* write enable */
        case 1: if (!rnd(6)) { bits(0x10, 5); bits(rnd(256), 8); } break;      /* disable */
        case 2: if (!rnd(8)) { bits(0x12, 5); bits(rnd(256), 8); poll = true; } break;
        case 3: if (!rnd(8)) { bits(0x11, 5); bits(rnd(256), 8); bits(rnd(65536), 16); poll = true; } break;
        case 4: bits(7, 3); bits(a, 10); io(0);
            io(0x40); ee_read(); ee_read(); io(0); continue;       /* the real chip is busy now too; VICE never shows it */
        case 5: { bits(rnd(3) ? 5 : 6, 3); bits(rnd(1024), (int)rnd(10)); break; }     /* cut off */
        case 6: case 7: case 8: case 9: case 10: bits(5, 3); bits(a, 10); bits(rnd(65536), 16); poll = true; break;
        default: bits(6, 3); bits(a, 10); for (unsigned k = rnd(80); k; k--) { io(0x60); look(); io(0x40); } break;
        }
        io(0);
        if (poll) { io(0x40); look(); look(); if (rnd(2)) look(); io(0); }
        if (!rnd(400)) ee_same();
    }
    ee_same();
}

static flash040_context_t fx;
static uint8_t vflash[FL_BYTES];
static void fw(unsigned a, uint8_t v) { fl_write(&fl_lo, a, v); flash040core_store(&fx, a, v); pass(4 + rnd(20)); }
static void fr(unsigned a) { same(fl_read(&fl_lo, a), flash040core_read(&fx, a), "flash read"); same(cart_special, fl_lo.st != FL_READ, "special"); pass(4 + rnd(20)); }
static void fl_test(unsigned n, bool b)
{
    for (unsigned i = 0; i < FL_BYTES; i++) cart_lo[i] = vflash[i] = (uint8_t)rnd(256);
    const unsigned M1 = b ? 0x555 : 0x5555, M2 = b ? 0x2aa : 0x2aaa;
    fl_init(&fl_lo, cart_lo, b); fl_special(); flash040core_init(&fx, NULL, b ? FLASH040_TYPE_B : FLASH040_TYPE_NORMAL, vflash);
    while (n--) {
        const unsigned a = rnd(FL_BYTES), hi = rnd(16) << 15;
        const unsigned op = rnd(20);
        if (op < 12) {
            fw(hi | M1, 0xaa); if (!rnd(9)) fr(a); fw(hi | M2, 0x55);
            if (op < 6) { fw(hi | M1, 0xa0); fw(a, (uint8_t)rnd(256)); fr(a); fr(a); if (rnd(2)) fw(a, 0xf0); }
            else if (op < 8) { fw(hi | M1, 0x90); for (unsigned k = 0; k < 5; k++) fr((a & ~0xffu) | rnd(4)); if (rnd(3)) fw(a, 0xf0); }
            else if (op < 9) fw(hi | M1, 0xf0);
            else if (op < 11) {
                fw(hi | M1, 0x80); fw(hi | M1, 0xaa); fw(hi | M2, 0x55);
                if (!rnd(6)) fw(M1, 0x10); else { fw(a, 0x30); if (rnd(2)) fw(rnd(FL_BYTES), 0x30); }
                for (unsigned k = rnd(12); k; k--) { fr(a); pass(rnd(900000)); if (!rnd(12)) fw(a, 0xb0); else if (!rnd(12)) fw(a, 0x30); }
                if (rnd(4)) { fw(a, 0x30); pass(20000000); }
            } else fw(hi | M1, (uint8_t)rnd(256));
        } else if (op < 14) fw(a, (uint8_t)rnd(256));
        else fr(a);
        if (!rnd(300)) { pass(20000000); fr(a); same(0, memcmp(cart_lo, vflash, FL_BYTES) != 0, "flash contents"); }
    }
    for (int k = 0; k < 3; k++) { fw(0, 0x30); pass(20000000); fr(1); fw(0, 0xf0); }
    same(0, memcmp(cart_lo, vflash, FL_BYTES) != 0, "flash contents at the end");
}

int main(int c, char **v)
{
    const unsigned seed = c > 1 ? (unsigned)atoi(v[1]) : 1, n = c > 2 ? (unsigned)atoi(v[2]) : 20000;
    rnd_s = seed * 2654435761u | 1;
    gmod2_init(); gmod2_reset();
    ee_test(n); const unsigned e = checks;
    fl_test(n, false); fl_test(n, true);
    printf("seed %u: %u EEPROM checks, %u flash checks, %u WRONG\n", seed, e, checks - e, wrong);
    return wrong != 0;
}
