/* RAD Kawari: the blitter, half a C64 cycle (two pixels) in one call.
   Included by vicii-mem.c, whose blit_ variables it uses.

   VICE's do_blit() was one tick of an 8-tick state machine per pixel, called 16
   times in each half cycle: too slow for the Pi 3 (2026-12-31: 36 instead of 50
   pictures a second with large copies). A CPU write can start a blit only between
   half cycles, so whole pixels always fit and the ticks inside one are not seen
   from outside. Results, order of the reads and writes and length are the same:
   machine/host/blit_test.c compares it with the old code. */

/* A line is complete (enough pixels, and the last byte is written). */
static void blit_next_line(void)
{
    const uint8_t m = pixels_per_byte == 2 ? 1 : 3;

    blit_pixels_written = 0;
    blit_dst_pos = 0;
    blit_dst_cur += blit_dst_stride;
    blit_line++;
    blit_dst_align = blit_dst_x & m;
    blit_src_pos = 0;
    blit_src_cur += blit_src_stride;
    blit_src_align = blit_src_x & m;
    blit_src_avail = 0;
    if (blit_line == blit_height) {
        blit_done = 1;
        extraRegs[0x3d] = 0; /* signal done */
        vicii_irq_dma_set();
    }
}

static void blit_start(void)
{
    const uint8_t m = pixels_per_byte == 2 ? 1 : 3;

    blit_src_cur = blit_src_ptr;
    blit_dst_cur = blit_dst_ptr;
    blit_dst_align = blit_dst_x & m;
    blit_src_align = blit_src_x & m;
    blit_src_avail = 0;
    blit_dst_avail = 0;
    blit_out_avail = 0;
    blit_pixels_written = 0;
    blit_src_pos = 0;
    blit_dst_pos = 0;
    blit_line = 0;
    blit_init = 0;
}

void do_blit(void)
{
    const uint8_t ppb = pixels_per_byte, fl = blit_flags;
    const unsigned bits = ppb == 2 ? 4 : 2, top = 8 - bits;
    uint8_t s, d, o, sa, da, oa;
    int n;

    if (blit_done) {
        return;
    }
    if (blit_init) {
        blit_start();
    }

    /* A plain copy of two pixels that are one whole byte on both sides. */
    if (ppb == 2 && !(fl & 0x0f) && !(blit_src_avail | blit_dst_avail | blit_out_avail | blit_src_align | blit_dst_align)
        && blit_pixels_written + 2 <= blit_width) {
        blit_o = read_vram(blit_src_cur + blit_src_pos);
        blit_s = blit_d = 0;
        blit_src_pos++;
        write_vram(blit_dst_cur + blit_dst_pos, blit_o);
        blit_dst_pos++;
        blit_pixels_written += 2;
        if (blit_pixels_written >= blit_width) {
            blit_next_line();
        }
        return;
    }

    s = blit_s; d = blit_d; o = blit_o;
    sa = blit_src_avail; da = blit_dst_avail; oa = blit_out_avail;
    for (n = 0; n < 2; n++) {
        if (da == 0) {
            da = ppb;
            d = read_vram(blit_dst_cur + blit_dst_pos);
        }
        if (sa == 0) {
            sa = ppb;
            s = read_vram(blit_src_cur + blit_src_pos);
            blit_src_pos++;
        }
        if (blit_dst_align) {       /* pixels left of the area stay */
            const unsigned k = ppb == 2 ? 1 : blit_dst_align;
            o = d >> (8 - k * bits);
            d <<= k * bits;
            oa = k;
            da = ppb - k;
            blit_dst_align = 0;
        }
        if (blit_src_align) {
            const unsigned k = ppb == 2 ? 1 : blit_src_align;
            s <<= k * bits;
            sa = ppb - k;
            blit_src_align = 0;
        }
        if (blit_pixels_written < blit_width) {
            const uint8_t sp = s >> top, dp = d >> top;
            if ((fl & 8) && sp == ((fl >> 4) & (ppb == 2 ? 15 : 3))) {
                o = (o << bits) | dp;       /* transparent */
            } else {
                switch (fl & 7) {
                    case 0: o = (o << bits) | sp; break;
                    case 1: o = (o << bits) | (sp | dp); break;
                    case 2: o = (o << bits) | (sp & dp); break;
                    case 3: o = (o << bits) | (sp ^ dp); break;
                    default: break;         /* o stays, as in VICE */
                }
            }
            s <<= bits;
            sa--;
            blit_pixels_written++;
        } else {                    /* pixels right of the area stay */
            o = (o << bits) | (d >> top);
        }
        d <<= bits;
        da--;
        oa++;
        if (oa == ppb) {
            write_vram(blit_dst_cur + blit_dst_pos, o);
            oa = 0;
            blit_dst_pos++;
            if (blit_pixels_written >= blit_width) {
                blit_next_line();
                sa = 0;
                if (blit_done) {
                    break;
                }
            }
        }
    }
    blit_s = s; blit_d = d; blit_o = o;
    blit_src_avail = sa; blit_dst_avail = da; blit_out_avail = oa;
}
