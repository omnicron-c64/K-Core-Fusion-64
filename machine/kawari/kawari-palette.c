/* SPDX-License-Identifier: GPL-2.0-or-later
 * RAD Kawari replacement for VICE's vicii-color.c. Kawari's palette is
 * programmed through its colour registers (6 bits per RGB channel, or
 * luma/phase/amplitude in composite mode); we keep a 16 entry RGB table
 * that the frame buffer output uses directly. */
#include <math.h>
#include "vicii-color.h"
#include "../c64.h"

uint32_t c64_palette_rgb[16];
volatile uint32_t c64_palette_serial;

static int composite;
static uint8_t rgb6[16][3];
static uint32_t rgb8[16];
static uint16_t rgb8_on;                 /* colours set with c64_palette_override */
static uint8_t luma[16], phase[16], amplitude[16];

static uint8_t clamp8(float v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)(v + 0.5f); }

int vicii_color_update_palette(struct video_canvas_s *canvas)
{
    (void)canvas;
    for (int i = 0; i < 16; i++) {
        uint8_t r, g, b;
        if (!composite) {
            r = (uint8_t)(rgb6[i][0] * 255 / 63);
            g = (uint8_t)(rgb6[i][1] * 255 / 63);
            b = (uint8_t)(rgb6[i][2] * 255 / 63);
        } else {
            /* Approximation of the composite encoder: luma 0-63, phase in
               1/256 turns, amplitude as in the Kawari VICE model. */
            float y = luma[i] < 7 ? 0 : (luma[i] - 7) * (luma[i] - 7) / 15.564f;
            float a = phase[i] ? phase[i] / 255.0f * 6.2831853f : 0;
            float s = phase[i] ? amplitude[i] / 50.0f * 255.0f / 1.75f : 0;   /* VICE: INT_SAT_ADJ */
            /* The default black is luma $1E and white $3F, as a TV sees them:
               spread that range over 0 to 255. */
            y = (y - 34.0f) * 1.523f; s *= 1.523f;
            float u = s * cosf(a), v = s * sinf(a);
            r = clamp8(y + 1.140f * v);
            g = clamp8(y - 0.396f * u - 0.581f * v);
            b = clamp8(y + 2.029f * u);
        }
        if (rgb8_on >> i & 1) c64_palette_rgb[i] = rgb8[i];
        else c64_palette_rgb[i] = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
    }
    c64_palette_serial++;
    return 0;
}

void c64_palette_override(int i, uint32_t rgb) { rgb8[i & 15] = rgb & 0xffffff; rgb8_on |= (uint16_t)(1u << (i & 15)); }

void kawari_set_rgb(int index, int channel, int value)
{
    if (index >= 0 && index < 16 && channel >= 0 && channel < 3) {
        rgb6[index][channel] = (uint8_t)(value & 63);
        rgb8_on &= (uint16_t)~(1u << index);
    }
}
void kawari_set_luma(int index, int value) { luma[index & 15] = (uint8_t)value; }
void kawari_set_angle(int index, int value) { phase[index & 15] = (uint8_t)value; }
void kawari_set_amplitude(int index, int value) { amplitude[index & 15] = (uint8_t)value; }
void kawari_set_composite(int c) { composite = c; rgb8_on = 0; }
int kawari_is_composite(void) { return composite; }
