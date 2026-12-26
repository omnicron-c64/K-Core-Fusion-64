/* SPDX-License-Identifier: GPL-2.0-or-later
 * The Pi's 3.5 mm jack: composite video. The firmware picks HDMI or composite
 * at power-on (config.txt), so this only looks at what it chose. The picture
 * is then sent like a C64 does: one TV line per raster line, not interlaced.
 * PAL colour at 60 Hz, which the firmware does not know, is
 * set in the video encoder. NTSC colour at 50 Hz is not possible: with it the
 * encoder makes 60 Hz sync itself. Register names as in Linux' vc4_vec.c. */
#pragma once

enum { TV_CONFIG, TV_HDMI50, TV_HDMI60, TV_PAL, TV_NTSC, TV_PAL60, TV_KINDS };

struct TvOut {
    bool composite = false, hz60 = false;
    unsigned w = 800, h = 600;      /* frame buffer */
    unsigned x = 16;                /* where the picture starts in it */
    int skip = -4;                  /* picture row shown in the first line of the frame buffer */
    unsigned lines = 0;             /* the TV's lines per picture */
};
static TvOut tv;

static constexpr uintptr TV_PV = ARM_IO_BASE + 0x807000, TV_VEC = ARM_IO_BASE + 0x806000;
enum { VEC_CONFIG0 = 0x104, VEC_SCHPH = 0x108, VEC_FREQ3_2 = 0x180, VEC_FREQ1_0 = 0x184, VEC_CONFIG1 = 0x188, VEC_CONFIG2 = 0x18c };
static u32 tv_rd(uintptr a) { asm volatile("dmb sy"); const u32 v = read32(a); asm volatile("dmb sy"); return v; }
static void tv_wr(uintptr a, u32 v) { asm volatile("dmb sy"); write32(a, v); asm volatile("dmb sy"); }

/* Before the frame buffer is made. */
static const TvOut &tv_probe()
{
    if ((tv_rd(TV_PV) >> 2 & 3) != 2) return tv;            /* this pixel valve feeds HDMI */
    const u32 va = tv_rd(TV_PV + 0x14), vb = tv_rd(TV_PV + 0x18);
    tv.lines = (va >> 16) + (va & 0xffff) + (vb >> 16) + (vb & 0xffff);
    tv.composite = true;
    tv.hz60 = tv.lines % 525 && tv.lines < 290;             /* 262 or 263 lines a field; 312 or 313 at 50 Hz */
    /* 720 TV pixels are 53.3 us: 873 of our half pixels with an NTSC C64, 841 with PAL */
    tv.w = tv.hz60 ? 872 : 840; tv.h = tv.hz60 ? 240 : 288;
    tv.x = (tv.w - 768) / 2; tv.skip = tv.hz60 ? 16 : -8;
    return tv;
}

/* Colour. std: 0 NTSC, 1 PAL. pal_freq: the 4.43 MHz carrier instead of 3.58. */
static void tv_colour(bool pal, bool pal_freq)
{
    if (!tv.composite) return;
    const u32 std = !pal ? 0 : tv.hz60 ? 2 : 1;             /* PAL-M: PAL with 525 lines */
    const bool own = pal ? !pal_freq : pal_freq;            /* not the carrier that belongs to std */
    u32 c0 = tv_rd(TV_VEC + VEC_CONFIG0) & ~0x43u, c1 = tv_rd(TV_VEC + VEC_CONFIG1) & ~1u;
    c0 |= std | (pal ? 0 : 0x40);                           /* NTSC: black is 7.5 above blank */
    if (own || std == 2) {
        const u32 f = pal_freq ? 0x2a098acb : 0x21f07c1f;
        tv_wr(TV_VEC + VEC_FREQ3_2, f >> 16); tv_wr(TV_VEC + VEC_FREQ1_0, f & 0xffff);
        c1 |= 1;
    }
    tv_wr(TV_VEC + VEC_CONFIG0, c0); tv_wr(TV_VEC + VEC_CONFIG1, c1);
}

/* For config.txt, by kind. */
static const char *tv_config(int kind)
{
    switch (kind) {
    case TV_HDMI50: return "hdmi_ignore_hotplug=0\nhdmi_force_hotplug=1\nhdmi_group=1\nhdmi_mode=31\n";
    case TV_HDMI60: return "hdmi_ignore_hotplug=0\nhdmi_force_hotplug=1\nhdmi_group=1\nhdmi_mode=16\n";
    case TV_PAL: return "hdmi_force_hotplug=0\nhdmi_ignore_hotplug=1\nenable_tvout=1\nsdtv_mode=18\nsdtv_aspect=1\ndisable_overscan=1\n";
    case TV_NTSC: case TV_PAL60: return "hdmi_force_hotplug=0\nhdmi_ignore_hotplug=1\nenable_tvout=1\nsdtv_mode=16\nsdtv_aspect=1\ndisable_overscan=1\n";
    default: return "";
    }
}
