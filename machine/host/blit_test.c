/* SPDX-License-Identifier: GPL-2.0-or-later
 * The blitter in kawari/rk-blit.h against VICE's own (one tick of a state machine
 * at a time, 16 ticks in half a cycle), after every half cycle: the same bytes
 * written in the same order, the same done flag, interrupt and length.
 *
 *   gcc -O2 -Wall -o blit_test machine/host/blit_test.c && ./blit_test [rounds] [seed]
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint8_t pixels_per_byte = 2;

/* ---- the new one, with what vicii-mem.c gives it ---- */
static uint8_t extraMem[65536], extraRegs[64];
static unsigned irqs;
typedef struct { uint16_t a; uint8_t v, zero; } wr;
static wr new_log[16], ref_log[16];
static unsigned new_n, ref_n;
static uint8_t blit_flags, blit_done = 1, blit_src_x, blit_src_stride, blit_dst_x, blit_dst_stride, blit_init;
static uint16_t blit_width, blit_height, blit_src_ptr, blit_dst_ptr, blit_src_cur, blit_dst_cur;
static uint8_t blit_d, blit_s, blit_o, blit_dst_align, blit_src_align, blit_src_avail, blit_dst_avail, blit_out_avail;
static uint16_t blit_dst_pos, blit_src_pos, blit_line, blit_pixels_written;
static inline uint8_t read_vram(uint16_t a) { return extraMem[a]; }
static inline void write_vram(uint16_t a, uint8_t v) { extraMem[a] = v; if (new_n < 16) new_log[new_n++] = (wr){a, v, 0}; }
static void vicii_irq_dma_set(void) { irqs++; }
#include "../kawari/rk-blit.h"

/* ---- VICE's, unchanged but for the names ---- */
static struct {
    uint8_t flags, done, src_x, src_stride, dst_x, dst_stride, init, state, d, s, o, dst_align, src_align, src_avail, dst_avail, out_avail, reg3d;
    uint16_t width, height, src_ptr, dst_ptr, src_cur, dst_cur, dst_pos, src_pos, line, pixels_written, tmp_addr;
    unsigned irqs;
} R = { .done = 1 };
static uint8_t ref_mem[65536];
static inline uint8_t ref_rd(uint16_t a) { return ref_mem[a]; }
static inline void ref_wr(uint16_t a, uint8_t v) { ref_mem[a] = v; if (ref_n < 16) ref_log[ref_n++] = (wr){a, v, 0}; }
void ref_tick(void) {
    if (!R.done) {
       switch (R.state) {
           case 0:
               if (R.init) {
                   R.src_cur = R.src_ptr;
                   R.dst_cur = R.dst_ptr;
                   if (pixels_per_byte == 2) {
                       R.dst_align = R.dst_x & 1;
                       R.src_align = R.src_x & 1;
                   } else {
                       R.dst_align = R.dst_x & 3;
                       R.src_align = R.src_x & 3;
                   }
                   R.src_avail = 0;
                   R.dst_avail = 0;
                   R.out_avail = 0;
                   R.pixels_written = 0;
                   R.src_pos = 0;
                   R.dst_pos = 0;
                   R.line = 0;
                   R.init = 0;
               }
               break;
            case 1:
               if (R.dst_avail == 0) {
                   R.tmp_addr = R.dst_cur + R.dst_pos;
               }
               break;
            case 2:
               break;
            case 3:
               if (R.dst_avail == 0) {
                    R.dst_avail = pixels_per_byte;
                    R.d = ref_rd(R.tmp_addr);
               }
               if (R.src_avail == 0) {
                    R.tmp_addr = R.src_cur + R.src_pos;
               }
               break;
            case 4:
               break;
            case 5:
               if (R.src_avail == 0) {
                   R.src_avail = pixels_per_byte;
                   R.s = ref_rd(R.tmp_addr);
                   R.src_pos = R.src_pos + 1;
               }
               // Handle dst misalignment
               if (R.dst_align != 0) {
                  // If we
                  if (pixels_per_byte == 2) {
                      R.o = (R.d >> 4) & 0xf;
                      R.d = (R.d & 0xf) << 4;
                      R.out_avail = 1;
                      R.dst_avail = 1;
                  } else {
                      // This case is a litte more...
                      if (R.dst_align == 1) {
                          R.o = (R.d >> 6) & 0b11;
                          R.d = (R.d & 0b111111) << 2;
                      } else if (R.dst_align == 2) {
                          R.o = (R.d >> 4) & 0b1111;
                          R.d = (R.d & 0b1111) << 4;
                      } else if (R.dst_align == 3) {
                          R.o = (R.d >> 2) & 0b111111;
                          R.d = (R.d & 0b11) << 6;
                      }
                      R.out_avail = R.dst_align;
                      R.dst_avail = 4 - R.dst_align;
                  }
                  R.dst_align = 0;
               }

               if (R.src_align != 0) {
                  // If we
                  if (pixels_per_byte == 2) {
                      R.s = (R.s & 0xf) << 4;
                      R.src_avail = R.src_avail - 1;
                  } else {
                      // NOTE: Had a blitter bug in < 1.16
                      if (R.src_align == 1) {
                         R.s = (R.s & 0b111111) << 2;
                      } else if (R.src_align == 2) { // was dst in < 1.16
                         R.s = (R.s & 0b1111) << 4;
                      } else if (R.src_align == 3) { // was dst in < 1.16
                         R.s = (R.s & 0b11) << 6;
                      }
                      R.src_avail = 4 - R.src_align;
                  }
                  R.src_align = 0;
               }
               break;
           case 6:
               if (R.pixels_written < R.width) {
                  if (pixels_per_byte == 2) {
                     if ((R.flags & 8) && (R.s & 0b11110000) == (R.flags & 0b11110000)) {
                        R.o = ((R.o & 0b1111) << 4) | ((R.d & 0b11110000) >> 4);
                     } else {
                        switch (R.flags & 0b111) {
                           case 0:
                               R.o = ((R.o & 0b1111) << 4) | ((R.s & 0b11110000) >> 4);
                               break;
                           case 1:
                               R.o = ((R.o & 0b1111) << 4) | (((R.s & 0b11110000) >> 4) | ((R.d & 0b11110000) >> 4));
                               break;
                           case 2:
                               R.o = ((R.o & 0b1111) << 4) | (((R.s & 0b11110000) >> 4) & ((R.d & 0b11110000) >> 4));
                               break;
                           case 3:
                               R.o = ((R.o & 0b1111) << 4) | (((R.s & 0b11110000) >> 4) ^ ((R.d & 0b11110000) >> 4));
                               break;
                           default:
                               break;
                        }
                     }
                     R.d = (R.d & 0b1111) << 4;
                     R.s = (R.s & 0b1111) << 4;
                  } else {
                     if ((R.flags & 8) && ( ((R.s & 0b11000000) >>6) == ((R.flags & 0b110000) >> 4))) {
                         R.o = ((R.o & 0b111111) << 2) | ((R.d & 0b11000000) >> 6); // transp
                     } else {
                        switch (R.flags & 0b111) {
                           case 0:
                               R.o = ((R.o & 0b111111) << 2) | ((R.s & 0b11000000) >> 6);
                               break;
                           case 1:
                               R.o = ((R.o & 0b111111) << 2) | (((R.s & 0b11000000) >> 6) | ((R.d & 0b11000000) >> 6));
                               break;
                           case 2:
                               R.o = ((R.o & 0b111111) << 2) | (((R.s & 0b11000000) >> 6) & ((R.d & 0b11000000) >> 6));
                               break;
                           case 3:
                               R.o = ((R.o & 0b111111) << 2) | (((R.s & 0b11000000) >> 6) ^ ((R.d & 0b11000000) >> 6));
                               break;
                           default:
                               break;
                        }
                     }
                     R.d = (R.d & 0b111111) << 2;
                     R.s = (R.s & 0b111111) << 2;
                  }
                  R.src_avail = R.src_avail - 1;
                  R.pixels_written = R.pixels_written + 1;
               } else {
                  if (pixels_per_byte == 2) {
                     R.o = ((R.o & 0b1111) << 4) | ((R.d & 0b11110000) >> 4);
                     // Next line was missing in < 1.16 but did not matter
                     // since there are only two pixels
                     R.d = (R.d & 0b1111) << 4;
                  } else {
                     R.o = ((R.o & 0b111111) << 2) | ((R.d & 0b11000000) >> 6);
                     // Next line was missing in < 1.16 and caused right edge
                     // to be destroyed sometimes
                     R.d = (R.d & 0b111111) << 2;
                  }
               }
               R.dst_avail = R.dst_avail - 1;
               R.out_avail = R.out_avail + 1;
               break;
            case 7:
               if (R.out_avail == pixels_per_byte) {
                   ref_wr(R.dst_cur + R.dst_pos, R.o);
                   R.out_avail = 0;
                   R.dst_pos = R.dst_pos + 1;
                   if (R.pixels_written >= R.width) {
                       R.pixels_written = 0;
                       R.dst_pos = 0;
                       R.dst_cur = R.dst_cur + R.dst_stride;
                       R.line = R.line + 1;
                       if (pixels_per_byte == 2) {
                          R.dst_align = R.dst_x & 0b1;
                       } else {
                          R.dst_align = R.dst_x & 0b11;
                       }
                       R.src_pos = 0;
                       R.src_cur = R.src_cur + R.src_stride;
                       if (pixels_per_byte == 2) {
                          R.src_align = R.src_x & 0b1;
                       } else {
                          R.src_align = R.src_x & 0b11;
                       }
                       R.src_avail = 0;

                       if (R.line == R.height) {
                          R.done = 1;
                          R.reg3d = 0; // signal done
                          R.irqs++;
                       }
                   }
               }
               break;
            default:
               break;
       }
       R.state = R.state + 1;
       R.state = R.state & 0x7;
    }
}

/* ---- */
static uint32_t rs = 1;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static void start(unsigned w, unsigned h, unsigned src, unsigned sx, unsigned ss, unsigned dst, unsigned dx, unsigned ds, unsigned fl)
{
    blit_width = R.width = w; blit_height = R.height = h; blit_flags = R.flags = fl;
    blit_src_ptr = R.src_ptr = src; blit_src_x = R.src_x = sx; blit_src_stride = R.src_stride = ss;
    blit_dst_ptr = R.dst_ptr = dst; blit_dst_x = R.dst_x = dx; blit_dst_stride = R.dst_stride = ds;
    blit_done = R.done = 0; blit_init = R.init = 1; R.state = 0;
    extraRegs[0x3d] = R.reg3d = ds;
}
static unsigned long halves;
static void step(const char *what, unsigned long round)
{
    int i;
    new_n = ref_n = 0; halves++;
    do_blit();
    for (i = 0; i < 16; i++) ref_tick();
    if (new_n != ref_n || memcmp(new_log, ref_log, new_n * sizeof *new_log) || blit_done != R.done || irqs != R.irqs || extraRegs[0x3d] != R.reg3d) {
        printf("DIFFERENT: %s, round %lu: w %u h %u flags %02X src x %u dst x %u ppb %u line %u/%u pixel %u/%u writes %u/%u done %u/%u\n", what, round, blit_width, blit_height,
               blit_flags, blit_src_x, blit_dst_x, pixels_per_byte, blit_line, R.line, blit_pixels_written, R.pixels_written, new_n, ref_n, blit_done, R.done);
        exit(1);
    }
}
static void check_mem(unsigned long round) { if (memcmp(extraMem, ref_mem, 65536)) { printf("MEMORY DIFFERENT, round %lu\n", round); exit(1); } }
static unsigned long run(const char *what, unsigned long round, unsigned long limit) { unsigned long n = 0; while (!R.done && n < limit) { step(what, round); n++; } return n; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e9 + t.tv_nsec; }

int main(int argc, char **argv)
{
    unsigned long rounds = argc > 1 ? strtoul(argv[1], 0, 0) : 200000, r, n; unsigned p, fl, sx, dx, w, i;
    static const struct { const char *n; unsigned sx, dx, fl; } K[] = { {"plain", 0, 0, 0}, {"1 pixel aside", 1, 0, 0}, {"transparent", 0, 0, 8}, {"XOR, 1 pixel aside", 0, 1, 3} };
    if (argc > 2) rs = strtoul(argv[2], 0, 0) | 1;
    for (i = 0; i < 65536; i++) extraMem[i] = ref_mem[i] = rnd() >> 11;

    /* 1. every alignment, flag byte and small width, both kinds of pixels */
    for (p = 2; p <= 4; p += 2) for (fl = 0; fl < 256; fl++) for (sx = 0; sx < 4; sx++) for (dx = 0; dx < 4; dx++) for (w = 0; w < 14; w++) {
        const unsigned h = 1 + rnd() % 3, src = rnd() & 0xffff, ss = rnd() & 255, dst = rnd() & 0xffff, ds = rnd() & 255;
        pixels_per_byte = p; start(w, h, src, sx, ss, dst, dx, ds, fl); run("every kind", w, ~0ul);
    }
    check_mem(0); printf("every kind: same, %lu half cycles\n", halves);

    /* 2. random areas, overlapping ones too; the CPU writes to the video memory, changes the
          mode or starts another blit in between */
    for (r = 0; r < rounds; r++) {
        const unsigned src = rnd() & 0xffff, near = rnd() & 1, wild = rnd() % 4;
        const unsigned wid = rnd() & 7 ? rnd() % 40 : rnd() % 1024, h = rnd() % 12 ? 1 + rnd() % 8 : 0;
        const unsigned dst = (near ? src + rnd() % 9 - 4 : rnd()) & 0xffff, f = rnd() & 1 ? rnd() & 255 : rnd() & 0xf0;
        const unsigned a = rnd(), b = rnd();
        pixels_per_byte = rnd() & 1 ? 2 : 4;
        start(wid, h, src, a & 3, b & 255, dst, a >> 2 & 3, b >> 8 & 255, f);
        for (n = 0; !R.done && n < 3000; n++) {
            step("random", r);
            if (wild == 0 && rnd() % 8 == 0) { const uint16_t c = (rnd() & 1 ? R.src_cur + R.src_pos : R.dst_cur + R.dst_pos) + rnd() % 5 - 2; extraMem[c] = ref_mem[c] = rnd() >> 9; }
            if (wild == 1 && rnd() % 64 == 0) pixels_per_byte = 6 - pixels_per_byte;
            if (wild == 2 && rnd() % 128 == 0) break;
        }
    }
    check_mem(r); printf("%lu random areas: same, %lu half cycles\n", rounds, halves);

    /* 3. the length of a large copy, and the time both take for it here */
    pixels_per_byte = 2;
    for (i = 0; i < 4; i++) {
        double t, a, b;
        start(312, 184, 0x0002, K[i].sx, 160, 0x0000, K[i].dx, 160, K[i].fl); n = run("312x184", i, ~0ul); check_mem(i);
        start(312, 184, 0x0002, K[i].sx, 160, 0x0000, K[i].dx, 160, K[i].fl);
        t = now(); while (!blit_done) { new_n = 0; do_blit(); } a = now() - t;
        t = now(); while (!R.done) { ref_n = 0; for (r = 0; r < 16; r++) ref_tick(); } b = now() - t;
        check_mem(i);
        printf("312x184 %s: %lu cycles, %.1f ns a cycle, before %.1f\n", K[i].n, n / 2, a / (n / 2), b / (n / 2));
    }
    printf("ALL THE SAME\n");
    return 0;
}
