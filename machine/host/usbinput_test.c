/* The USB mouse against a 1351 driver as programs have it, and the matrix
   seen by a scan. usbinput_test SEED ROUNDS */
#include <stdio.h>
#include <stdlib.h>
#include "../usbinput.h"

static unsigned wrong, checks;
static uint64_t clk = 1000;
#define CHECK(c, ...) do { checks++; if (!(c)) { if (wrong++ < 10) { printf("WRONG: " __VA_ARGS__); printf("\n"); } } } while (0)

/* The driver of the 1351 manual (movck). */
static int movck(uint8_t now, uint8_t *old)
{
    int d = (now - *old) & 0x7f;
    if (d >= 0x40) { d |= 0xc0; if (d == 0xff) return 0; *old = now; return (signed char)d >> 1; }
    d >>= 1; if (d) *old = now;
    return d;
}
/* GEOS's driver (CountDelta) before its acceleration table. */
static int countdelta(uint8_t now, uint8_t *old)
{
    int d = (now - *old) & 0x7f;
    *old = now;
    return d < 0x40 ? d >> 1 : -((0x80 - d) >> 1);
}
static uint8_t scan(unsigned column) { clk += 20; return usbin_cia1(1, 0xff, (uint8_t)~(1u << column), 0xff, clk); }

int main(int argc, char **argv)
{
    srand(argc > 1 ? (unsigned)atoi(argv[1]) : 1);
    const int rounds = argc > 2 ? atoi(argv[2]) : 200;
    static const int speeds[4] = { 4, 8, 16, 32 };
    for (int r = 0; r < rounds; r++) {
        const int port = 1 + (r & 1), sp = rand() & 3, fast = rand() % 4;
        const uint8_t pa = port == 1 ? 0x7f : 0xbf, other = port == 1 ? 0xbf : 0x7f;
        usbin_set_mouse(port); usbin_set_mouse_speed(sp); usbin_mouse_present(1);
        for (int i = 0; i < 40; i++) { clk += 19656; usbin_pot(0, 0, pa, clk); }
        uint8_t ox = usbin_pot(0, 0, pa, clk), oy = usbin_pot(1, 0, pa, clk);
        long sx = 0, sy = 0, gx = 0, gy = 0;
        /* 100 frames of movement; 125 reports a second. Up to `fast`: at most
           30 units a frame must arrive exactly; faster ones may lag. */
        for (int f = 0; f < 100; f++) {
            const int limit = (fast == 3 ? 127 : (30 * 16 / speeds[sp]) >> (2 - fast)) / 3;
            for (int k = 0; k < 2 + (f & 1); k++) {
                const int dx = rand() % (2 * limit + 1) - limit, dy = rand() % (2 * limit + 1) - limit;
                usbin_mouse_report(0, dx, dy, 0); sx += dx; sy += dy;
            }
            clk += 17095 + (rand() & 255);
            const int a = movck(usbin_pot(0, 0, pa, clk), &ox), b = movck(usbin_pot(1, 0, pa, clk), &oy);
            gx += a; gy += b;
            CHECK(abs(a) <= 31 && abs(b) <= 31, "jump %d %d", a, b);
        }
        for (int f = 0; f < 12; f++) { clk += 19656; gx += movck(usbin_pot(0, 0, pa, clk), &ox); gy += movck(usbin_pot(1, 0, pa, clk), &oy); }
        /* rest: at most a unit from the part below 1 */
        if (fast < 3) CHECK(labs(gx * 16 - sx * speeds[sp]) <= 16 && labs(gy * 16 + sy * speeds[sp]) <= 16,
                            "speed %d: moved %ld %ld, arrived %ld %ld", sp, sx, sy, gx, gy);
        CHECK(usbin_pot(0, 0xa5, other, clk) == 0xa5, "the other port reads the mouse");
        usbin_mouse_report(3, 0, 0, 0);
        CHECK((usbin_cia1(port == 1, 0xff, 0xff, 0xff, clk) & 0x1f) == 0x0e, "buttons");
        CHECK((usbin_cia1(port != 1, 0xff, 0xff, 0xff, clk) & 0x1f) == 0x1f, "buttons in the other port");
        usbin_mouse_report(0, 0, 0, 0);
        usbin_mouse_present(0);
        CHECK(usbin_pot(0, 0x33, pa, clk) == 0x33, "no mouse: the real SID");
    }
    /* A fast hand in one direction and a program that looks late, or misses
       frames (GEOS while it draws): never backwards, and nothing gets lost
       between two looks. X and Y are read some cycles apart. */
    for (int r = 0; r < rounds; r++) {
        const int port = 1 + (r & 1), way = r & 2 ? 1 : -1, sp = rand() & 3;
        const uint8_t pa = port == 1 ? 0x7f : 0xbf;
        usbin_set_mouse(port); usbin_set_mouse_speed(sp); usbin_mouse_present(1);
        for (int i = 0; i < 40; i++) { clk += 19656; usbin_pot(0, 0, pa, clk); usbin_pot(1, 0, pa, clk); }
        uint8_t ox = usbin_pot(0, 0, pa, clk), oy = usbin_pot(1, 0, pa, clk);
        int least = 99;
        for (int f = 0; f < 100; f++) {
            for (int k = 0; k < 3; k++) usbin_mouse_report(0, way * 127, -way * 127, 0);
            clk += 19656u * (rand() % 8 ? 1u : 1u + (unsigned)(rand() % 6)) + (unsigned)(rand() % 6000) - 3000u;
            const int a = countdelta(usbin_pot(0, 0, pa, clk), &ox); clk += 60 + (unsigned)(rand() % 2000);
            const int b = countdelta(usbin_pot(1, 0, pa, clk), &oy);
            CHECK(a * way >= 0 && b * way >= 0, "fast %s, look %d: %d %d", way > 0 ? "right" : "left", f, a, b);
            if (a * way < least) least = a * way;
        }
        CHECK(least >= 20, "fast mouse too slow: %d", least);
        usbin_mouse_present(0);
    }
    /* A key change in the middle of a scan shows in the next one only. */
    for (int r = 0; r < rounds; r++) {
        const uint8_t none[6] = { 0 }, two[6] = { 0x1f };
        usbin_key_report(0, 0x02, none);               /* SHIFT */
        clk += 5000; const int at = rand() % 8;
        uint8_t c[8];
        for (int i = 0; i < 8; i++) { if (i == at) usbin_key_report(0, 0x02, two); c[i] = scan((unsigned)i); }
        CHECK(at ? c[1] == 0x7f && c[5] == 0xff : c[1] == 0xff && c[5] == 0xbf, "half a change (%d): %02x %02x", at, c[1], c[5]);
        clk += 15000;
        for (int i = 0; i < 8; i++) c[i] = scan((unsigned)i);
        CHECK(c[1] == 0xff && c[5] == 0xbf, "@: %02x %02x", c[1], c[5]);
        usbin_key_report(0, 0, two);                   /* SHIFT up first: still @ */
        clk += 15000;
        for (int i = 0; i < 8; i++) c[i] = scan((unsigned)i);
        CHECK(c[1] == 0xff && c[5] == 0xbf && c[7] == 0xff, "@ without SHIFT: %02x %02x %02x", c[1], c[5], c[7]);
        /* the other direction: rows driven, columns read */
        CHECK(usbin_cia1(0, 0xff, 0xff, 0xbf, clk) == 0xdf, "columns");
        usbin_key_report(0, 0, none); clk += 15000;
        for (int i = 0; i < 8; i++) CHECK(scan((unsigned)i) == 0xff, "stuck");
    }
    /* number pad as a joystick */
    usbin_set_keypad(2);
    { const uint8_t k[6] = { 0x60, 0x62 }; usbin_key_report(0, 0, k); clk += 5000;
      CHECK(usbin_cia1(0, 0xff, 0xff, 0xff, clk) == 0xee && usbin_cia1(1, 0xff, 0xff, 0xff, clk) == 0xff, "pad"); }
    printf("%u checks, %u WRONG\n", checks, wrong);
    return wrong != 0;
}
