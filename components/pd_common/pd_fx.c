/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Implementation of the pure effect engine. See pd_fx.h for the behavior.
 */
#include "pd_fx.h"

#include <math.h>
#include <string.h>

/** Animation period in milliseconds for speeds 1..100: 8000 ms at 1 down to 500 ms at 100. */
static const uint16_t k_period_ms[100] = {
    8000, 7779, 7564, 7355, 7152, 6955, 6763, 6576, 6394, 6218, 6046, 5879,
    5717, 5559, 5405, 5256, 5111, 4970, 4832, 4699, 4569, 4443, 4320, 4201,
    4085, 3972, 3862, 3756, 3652, 3551, 3453, 3358, 3265, 3175, 3087, 3002,
    2919, 2838, 2760, 2684, 2610, 2538, 2467, 2399, 2333, 2269, 2206, 2145,
    2086, 2028, 1972, 1918, 1865, 1813, 1763, 1714, 1667, 1621, 1576, 1533,
    1490, 1449, 1409, 1370, 1333, 1296, 1260, 1225, 1191, 1158, 1126, 1095,
    1065, 1036, 1007, 979, 952, 926, 900, 875, 851, 828, 805, 783,
    761, 740, 720, 700, 680, 662, 643, 626, 608, 591, 575, 559,
    544, 529, 514, 500,
};

/** Full-cycle sine table: index is a 256-step phase, value is 127.5 + 127.5 * sin(2*pi*i/256). */
static const uint8_t k_sine[256] = {
    128, 131, 134, 137, 140, 143, 146, 149, 152, 155, 158, 162,
    165, 167, 170, 173, 176, 179, 182, 185, 188, 190, 193, 196,
    198, 201, 203, 206, 208, 211, 213, 215, 218, 220, 222, 224,
    226, 228, 230, 232, 234, 235, 237, 238, 240, 241, 243, 244,
    245, 246, 248, 249, 250, 250, 251, 252, 253, 253, 254, 254,
    254, 255, 255, 255, 255, 255, 255, 255, 254, 254, 254, 253,
    253, 252, 251, 250, 250, 249, 248, 246, 245, 244, 243, 241,
    240, 238, 237, 235, 234, 232, 230, 228, 226, 224, 222, 220,
    218, 215, 213, 211, 208, 206, 203, 201, 198, 196, 193, 190,
    188, 185, 182, 179, 176, 173, 170, 167, 165, 162, 158, 155,
    152, 149, 146, 143, 140, 137, 134, 131, 128, 124, 121, 118,
    115, 112, 109, 106, 103, 100, 97, 93, 90, 88, 85, 82,
    79, 76, 73, 70, 67, 65, 62, 59, 57, 54, 52, 49,
    47, 44, 42, 40, 37, 35, 33, 31, 29, 27, 25, 23,
    21, 20, 18, 17, 15, 14, 12, 11, 10, 9, 7, 6,
    5, 5, 4, 3, 2, 2, 1, 1, 1, 0, 0, 0,
    0, 0, 0, 0, 1, 1, 1, 2, 2, 3, 4, 5,
    5, 6, 7, 9, 10, 11, 12, 14, 15, 17, 18, 20,
    21, 23, 25, 27, 29, 31, 33, 35, 37, 40, 42, 44,
    47, 49, 52, 54, 57, 59, 62, 65, 67, 70, 73, 76,
    79, 82, 85, 88, 90, 93, 97, 100, 103, 106, 109, 112,
    115, 118, 121, 124,
};

/** Gamma 2.2 table: index is the linear value, value is round(255 * (i/255)^2.2). */
static const uint8_t k_gamma[256] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 2, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3,
    3, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 6,
    6, 7, 7, 7, 8, 8, 8, 9, 9, 9, 10, 10,
    11, 11, 11, 12, 12, 13, 13, 13, 14, 14, 15, 15,
    16, 16, 17, 17, 18, 18, 19, 19, 20, 20, 21, 22,
    22, 23, 23, 24, 25, 25, 26, 26, 27, 28, 28, 29,
    30, 30, 31, 32, 33, 33, 34, 35, 35, 36, 37, 38,
    39, 39, 40, 41, 42, 43, 43, 44, 45, 46, 47, 48,
    49, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59,
    60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71,
    73, 74, 75, 76, 77, 78, 79, 81, 82, 83, 84, 85,
    87, 88, 89, 90, 91, 93, 94, 95, 97, 98, 99, 100,
    102, 103, 105, 106, 107, 109, 110, 111, 113, 114, 116, 117,
    119, 120, 121, 123, 124, 126, 127, 129, 130, 132, 133, 135,
    137, 138, 140, 141, 143, 145, 146, 148, 149, 151, 153, 154,
    156, 158, 159, 161, 163, 165, 166, 168, 170, 172, 173, 175,
    177, 179, 181, 182, 184, 186, 188, 190, 192, 194, 196, 197,
    199, 201, 203, 205, 207, 209, 211, 213, 215, 217, 219, 221,
    223, 225, 227, 229, 231, 234, 236, 238, 240, 242, 244, 246,
    248, 251, 253, 255,
};

/** Filament cooling tail: round(255 * exp(-3k/64)), k = tail distance in 1/64 tail lengths. 134 entries; 0 beyond. */
static const uint8_t k_cylon_tail[134] = {
    255, 243, 232, 222, 211, 202, 192, 184, 175, 167, 160, 152, 145, 139, 132, 126, 120, 115, 110, 105,
    100, 95, 91, 87, 83, 79, 75, 72, 69, 65, 62, 60, 57, 54, 52, 49, 47, 45, 43, 41, 39, 37, 36, 34, 32,
    31, 30, 28, 27, 26, 24, 23, 22, 21, 20, 19, 18, 18, 17, 16, 15, 15, 14, 13, 13, 12, 12, 11, 11, 10,
    10, 9, 9, 8, 8, 8, 7, 7, 7, 6, 6, 6, 5, 5, 5, 5, 5, 4, 4, 4, 4, 4, 3, 3, 3, 3, 3, 3, 3, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
};

/** Clamps a pixel count to the supported range. */
static size_t clamp_count(size_t count)
{
    /* The strip driver is allocated for PD_LED_MAX pixels, so larger requests are cut. */
    if (count > PD_LED_MAX) {
        return PD_LED_MAX;
    }
    return count;
}

/** Scales one channel by a 0..255 factor with rounding. */
static uint8_t scale_u8(uint8_t value, uint8_t factor)
{
    /* The product fits in 24 bits because both operands are 8 bit. */
    uint32_t product = (uint32_t)value * factor + 127u;

    return (uint8_t)(product / 255u);
}

/**
 * Returns the command value whose gamma table entry reaches lin: the inverse of k_gamma.
 * The last table entry is 255, so the search always ends. A binary search finds the first index
 * whose entry reaches lin.
 */
static uint8_t inv_gamma(uint8_t lin)
{
    /* Lower bound of the command value whose gamma stage reaches the wanted light. */
    uint8_t lo = 0;
    /* Upper bound: 255 always reaches it, because the last table entry is 255. */
    uint8_t hi = 255;

    while (lo < hi) {
        /* Middle of the remaining range, rounded down so the range always shrinks. */
        uint8_t mid = (uint8_t)(lo + (hi - lo) / 2u);

        if (k_gamma[mid] < lin) {
            lo = (uint8_t)(mid + 1u);
        } else {
            hi = mid;
        }
    }
    return lo;
}

/** Fills every valid pixel of a frame with one color. */
static void fill_color(pd_fx_frame_t *out, pd_rgb_t color)
{
    /* The index walks the valid pixels of the frame. */
    for (size_t i = 0; i < out->count; i++) {
        out->px[i] = color;
    }
}

/** Returns the hue-wheel color for a hue 0..255 at full saturation and value. */
static pd_rgb_t hue_rgb(uint8_t hue)
{
    /* The wheel has six sectors of 43 hue steps each. */
    uint8_t sector = (uint8_t)(hue / 43u);
    /* The rising ramp inside the sector, 0..255. */
    uint8_t ramp = (uint8_t)(((uint32_t)(hue - sector * 43u) * 255u) / 43u);
    /* The falling ramp inside the sector, 255..0. */
    uint8_t down = (uint8_t)(255u - ramp);
    /* The color of this hue. */
    pd_rgb_t color = {0, 0, 0};

    switch (sector) {
    case 0:
        color.r = 255;
        color.g = ramp;
        break;
    case 1:
        color.r = down;
        color.g = 255;
        break;
    case 2:
        color.g = 255;
        color.b = ramp;
        break;
    case 3:
        color.g = down;
        color.b = 255;
        break;
    case 4:
        color.r = ramp;
        color.b = 255;
        break;
    default:
        color.r = 255;
        color.b = down;
        break;
    }
    return color;
}

/** Top of the nozzle bar when the target is unknown or not above the cold point, in deg C. */
static const float k_nozzle_top_c = 300.0f;

/** Top of the bed bar when the target is unknown or not above the cold point, in deg C. */
static const float k_bed_top_c = 120.0f;

/** Hue of pure blue on the 256-step wheel. */
static const uint8_t k_hue_blue = 172u;

/** Blends two colors: frac 255 gives a, frac 0 gives b. */
static pd_rgb_t blend_q8(pd_rgb_t a, pd_rgb_t b, uint8_t frac)
{
    /* The blended color of this fraction. */
    pd_rgb_t out;

    out.r = (uint8_t)(((uint32_t)a.r * frac + (uint32_t)b.r * (256u - frac)) >> 8);
    out.g = (uint8_t)(((uint32_t)a.g * frac + (uint32_t)b.g * (256u - frac)) >> 8);
    out.b = (uint8_t)(((uint32_t)a.b * frac + (uint32_t)b.b * (256u - frac)) >> 8);
    return out;
}

/**
 * Renders a temperature bar. The bar fills from pixel 0 toward the target, one blended boundary pixel, then the rest
 * color. Each lit pixel shows its place on the bar as a blue-to-red gradient, scaled by a wave that moves toward the
 * last pixel. An unknown actual temperature shows the profile color with the same wave on the whole bar.
 */
static void render_temp_bar(pd_fx_frame_t *out, const pd_profile_t *profile, float actual, float target, float cold,
                            float fallback_top, uint8_t phase)
{
    /* The pixel count of the frame. */
    size_t n = out->count;
    /* Top of the scale: the target when it is above the cold point, otherwise the fallback top. */
    float top = (!isnan(target) && target > cold) ? target : fallback_top;
    /* Filled fraction of the bar, 0 at the cold point and 1 at the top. */
    float frac = 0.0f;
    /* Lit length in 1/256 pixel units, so the boundary fraction stays exact. */
    uint32_t lit_q8 = (uint32_t)n * 256u;
    /* Number of fully lit pixels. */
    size_t full;
    /* Lit fraction of the boundary pixel, 0..255. */
    uint8_t bfrac;

    if (!isnan(actual)) {
        frac = (actual - cold) / (top - cold);
        /* A value below the cold point, and NaN from an infinite input, give an empty bar. */
        if (!(frac > 0.0f)) {
            frac = 0.0f;
        }
        if (frac > 1.0f) {
            frac = 1.0f;
        }
        lit_q8 = (uint32_t)(frac * (float)n * 256.0f);
        /* A known temperature always lights the first pixel. */
        if (lit_q8 < 256u) {
            lit_q8 = 256u;
        }
    }
    full = lit_q8 >> 8;
    bfrac = (uint8_t)(lit_q8 & 0xFFu);
    /* The index walks the valid pixels. */
    for (size_t i = 0; i < out->count; i++) {
        /* The phase offset of this pixel, the same spread and direction as the wave effect. */
        uint8_t offset = (uint8_t)(((uint32_t)i * 256u) / n - phase);
        /* The wave level of this pixel, 64..255, so the bar never goes dark. */
        uint8_t level = (uint8_t)(64u + (uint32_t)k_sine[offset] * 191u / 255u);
        /* The base color: the profile color when the temperature is unknown, else the gradient at this position. */
        pd_rgb_t base = profile->color;
        /* The waved color of this pixel. */
        pd_rgb_t lit;

        if (!isnan(actual)) {
            /* Hue of the bar position k = (i + 0.5) / n: blue * (1 - k) rounded, blue at the first pixel, red at the last. */
            uint32_t hue = ((uint32_t)k_hue_blue * (2u * (uint32_t)n - 2u * (uint32_t)i - 1u) + (uint32_t)n) /
                           (2u * (uint32_t)n);

            base = hue_rgb((uint8_t)hue);
        }
        lit.r = scale_u8(base.r, level);
        lit.g = scale_u8(base.g, level);
        lit.b = scale_u8(base.b, level);
        if (i < full) {
            out->px[i] = lit;
        } else if (i == full) {
            /* The boundary pixel blends its waved color with the rest color. */
            out->px[i] = blend_q8(lit, profile->rest, bfrac);
        } else {
            /* Everything above the boundary uses the rest color. */
            out->px[i] = profile->rest;
        }
    }
}

/** Returns the animation period of a speed value, clamped to 1..100. */
uint32_t pd_fx_period_ms(uint8_t speed)
{
    /* A speed below 1 uses the slowest period, so the lookup stays in range. */
    if (speed < 1u) {
        speed = 1u;
    }
    /* A speed above 100 uses the fastest period. */
    if (speed > 100u) {
        speed = 100u;
    }
    return k_period_ms[speed - 1u];
}

/** Length in milliseconds of the lit part of each strobe flash. */
static const uint32_t k_strobe_lit_ms = 60u;

/** Returns the strobe flash period for an animation period: a sixth of it, at least 334 ms. */
static uint32_t strobe_flash_ms(uint32_t period)
{
    /* One flash period, at least 334 ms so the bar never flashes faster than 3 Hz. */
    uint32_t flash_ms = period / 6u;

    if (flash_ms < 334u) {
        flash_ms = 334u;
    }
    return flash_ms;
}

/** Returns the length in milliseconds of one cycle of an effect, or 0 when the effect has no cycle. */
static uint32_t cycle_ms(pd_fx_t fx, uint8_t speed)
{
    /* The animation period of the speed. */
    uint32_t period = pd_fx_period_ms(speed);

    switch (fx) {
    case PD_FX_BREATHING:
    case PD_FX_WAVE:
    case PD_FX_MARQUEE:
    case PD_FX_COLOR_CYCLE:
    case PD_FX_RAINBOW:
    case PD_FX_TEMPERATURE:
    case PD_FX_THERMOMETER:
    case PD_FX_CYLON:
    case PD_FX_CHASE:
    case PD_FX_TWIN_CHASE:
    case PD_FX_RAINBOW_CHASE:
    case PD_FX_LAGOON:
    case PD_FX_SUNSET:
    case PD_FX_ARCADE:
    case PD_FX_PRISM:
    case PD_FX_DUAL_HEAT:
    case PD_FX_MATCH_THEME:
    case PD_FX_SWEEP:
    case PD_FX_REVEAL:
        return period;
    case PD_FX_STROBE:
        return strobe_flash_ms(period);
    default:
        return 0;
    }
}

/** Returns the speed to render for a profile speed, the fan option, and the fan percent. */
uint8_t pd_fx_effective_speed(uint8_t speed, bool speed_fan, int fan)
{
    /* The profile speed clamped to 1..100. */
    uint32_t base = speed < 1u ? 1u : (speed > 100u ? 100u : speed);

    if (!speed_fan || fan < 0) {
        return (uint8_t)base;
    }
    if (fan > 100) {
        fan = 100;
    }
    return (uint8_t)(base + ((100u - base) * (uint32_t)fan + 50u) / 100u);
}

/** Drops the continuity of an animation clock. */
void pd_fx_clock_break(pd_fx_clock_t *clock)
{
    if (clock != NULL) {
        clock->primed = false;
    }
}

/** Returns the animation time and keeps the cycle position when the speed changes. */
uint32_t pd_fx_clock_tick(pd_fx_clock_t *clock, uint32_t time_ms, pd_fx_t fx, uint8_t speed)
{
    /* The animation time with the current offset. */
    uint32_t anim;

    if (clock == NULL) {
        return time_ms;
    }
    anim = time_ms + clock->offset_ms;
    if (clock->primed && clock->fx == fx && clock->speed != speed) {
        /* The cycle lengths of the old and the new speed. */
        uint32_t old_len = cycle_ms(fx, clock->speed);
        uint32_t new_len = cycle_ms(fx, speed);

        if (old_len != 0 && new_len != 0 && old_len != new_len) {
            /* The position inside the old cycle. */
            uint32_t pos = anim % old_len;
            /* The position inside the new cycle, scaled from the old one and rounded. */
            uint32_t scaled = (uint32_t)(((uint64_t)pos * new_len + old_len / 2u) / old_len);

            if (fx == PD_FX_STROBE) {
                /* A lit position keeps its place, so the running flash keeps its remaining length. */
                if (pos < k_strobe_lit_ms) {
                    scaled = pos;
                } else if (scaled < k_strobe_lit_ms) {
                    /* A dark position stays dark, so the speed change adds no flash. */
                    scaled = k_strobe_lit_ms;
                }
                /* The strobe never wraps into the lit window at the end of the cycle. */
                if (scaled >= new_len) {
                    scaled = new_len - 1u;
                }
            } else if (scaled >= new_len) {
                scaled -= new_len;
            }
            /* The new animation time is the scaled position, so the offset follows from it. */
            clock->offset_ms = scaled - time_ms;
            anim = scaled;
        }
    }
    clock->primed = true;
    clock->fx = fx;
    clock->speed = speed;
    return anim;
}

/**
 * Masks a rendered frame to a progress bar: pixels below the boundary keep their color, the boundary pixel blends
 * toward the rest color by its unlit fraction, and every pixel above it uses the rest color. progress is 0..100.
 */
static void fill_mask(pd_fx_frame_t *out, pd_rgb_t rest, int progress)
{
    /* The pixel count of the rendered frame. */
    size_t n = out->count;
    /* The progress, clamped to 100. */
    int p = progress;

    if (p > 100) {
        p = 100;
    }

    /* Lit length in 1/256 pixel units, so the boundary fraction stays exact. */
    uint32_t lit_q8 = ((uint32_t)n * (uint32_t)p * 256u) / 100u;
    /* Number of fully lit pixels. */
    size_t full = lit_q8 >> 8;
    /* Lit fraction of the boundary pixel, 0..255. */
    uint8_t frac = (uint8_t)(lit_q8 & 0xFFu);

    if (full < n) {
        /* The boundary pixel blends its rendered color with the rest color by the fraction. */
        out->px[full] = blend_q8(out->px[full], rest, frac);
        /* Everything above the boundary uses the rest color. */
        for (size_t i = full + 1; i < n; i++) {
            out->px[i] = rest;
        }
    }
}

/** Renders a progress bar with full pixels, one boundary pixel, and the rest color. */
void pd_fx_fill(pd_fx_frame_t *out, size_t count, pd_rgb_t color, pd_rgb_t rest, int progress)
{
    if (out == NULL) {
        return;
    }
    out->count = clamp_count(count);
    /* The main color lights the bar; unknown progress keeps it plain, the same as the static effect. */
    fill_color(out, color);
    if (out->count > 0 && progress >= 0) {
        fill_mask(out, rest, progress);
    }
}

/** Returns the tail length in pixels of the chase effects: a third of the strip, at least two pixels. */
static uint32_t chase_tail_pixels(size_t n)
{
    /* A short strip still shows a two-pixel tail, so a one- or two-pixel strip stays lit. */
    return n / 3u > 2u ? (uint32_t)(n / 3u) : 2u;
}

/** Returns the Q8 distance behind a chase head of one pixel, wrapped into the ring of n pixels. */
static uint32_t chase_distance_q8(uint32_t head_q8, size_t index, size_t n)
{
    /* The ring length in Q8 pixel units, so the wrapped distance keeps its fraction. */
    int32_t span_q8 = (int32_t)((uint32_t)n * 256u);
    /* The signed distance from the pixel to the head, before the wrap into one ring. */
    int32_t diff_q8 = (int32_t)head_q8 - (int32_t)((uint32_t)index * 256u);

    diff_q8 %= span_q8;
    if (diff_q8 < 0) {
        diff_q8 += span_q8;
    }
    return (uint32_t)diff_q8;
}

/** Returns the linear light of a pixel at a Q8 distance behind a chase head, 0..255. */
static uint8_t chase_level(uint32_t dist_q8, uint32_t tail)
{
    /* Linear light of this pixel in Q8 steps, 0..256. */
    uint32_t level_q8;

    /* A distance at or past the tail length is dark, so the trail has exactly tail lit pixels. */
    if (dist_q8 >= tail * 256u) {
        return 0u;
    }
    /* 1 - d / L in Q8 steps: full at the head and close to zero at the end of the tail. */
    level_q8 = 256u - dist_q8 / tail;
    return (uint8_t)((level_q8 * 255u + 128u) / 256u);
}

/** Palette stop table of the four theme effects: Lagoon, Sunset, Arcade, then Prism. */
static const pd_rgb_t k_theme_colors[4][5] = {
    {{18, 108, 239}, {0, 230, 221}, {135, 255, 206}, {0, 0, 0}, {0, 0, 0}},
    {{190, 52, 137}, {255, 113, 80}, {255, 218, 141}, {0, 0, 0}, {0, 0, 0}},
    {{170, 80, 255}, {80, 100, 255}, {0, 238, 255}, {0, 0, 0}, {0, 0, 0}},
    {{252, 84, 137}, {255, 204, 57}, {64, 255, 199}, {33, 136, 255}, {193, 103, 255}},
};

/** Number of palette stops of each theme effect. */
static const uint8_t k_theme_stops[4] = {3, 3, 3, 5};

/** Returns the palette theme index of a theme effect; any other value falls back to Lagoon. */
static int theme_index(pd_fx_t fx)
{
    switch (fx) {
    case PD_FX_SUNSET:
        return 1;
    case PD_FX_ARCADE:
        return 2;
    case PD_FX_PRISM:
        return 3;
    case PD_FX_LAGOON:
    default:
        return 0;
    }
}

/** Multiplies two Q8 factors, where 256 is one. */
static uint32_t fx_mul_q8(uint32_t a, uint32_t b)
{
    return (a * b + 128u) >> 8;
}

/** Scales one 8-bit channel by a Q8 factor, where 256 is one. */
static uint8_t fx_scale_q8(uint8_t value, uint32_t factor)
{
    return (uint8_t)(((uint32_t)value * factor + 128u) >> 8);
}

/** Clamps a signed Q8 value into 0..256. */
static uint32_t fx_clip_q8(int32_t value)
{
    if (value < 0) {
        return 0u;
    }
    if (value > 256) {
        return 256u;
    }
    return (uint32_t)value;
}

/** Blends two colors: frac 0 gives a, frac 256 gives b. */
static pd_rgb_t fx_mix_q8(pd_rgb_t a, pd_rgb_t b, uint32_t frac)
{
    pd_rgb_t out; /**< Computed result. */

    out.r = (uint8_t)(((uint32_t)a.r * (256u - frac) + (uint32_t)b.r * frac + 128u) >> 8);
    out.g = (uint8_t)(((uint32_t)a.g * (256u - frac) + (uint32_t)b.g * frac + 128u) >> 8);
    out.b = (uint8_t)(((uint32_t)a.b * (256u - frac) + (uint32_t)b.b * frac + 128u) >> 8);
    return out;
}

/** Scales a color by a Q8 factor, where 256 is one. */
static pd_rgb_t fx_scale_color_q8(pd_rgb_t color, uint32_t factor)
{
    pd_rgb_t out; /**< Computed result. */

    out.r = fx_scale_q8(color.r, factor);
    out.g = fx_scale_q8(color.g, factor);
    out.b = fx_scale_q8(color.b, factor);
    return out;
}

/** Returns wave(x) = 0.5 - 0.5 * cos(2*pi*x) in Q8, 0..256, for a Q8 phase. */
static uint32_t fx_wave_q8(uint32_t phase_q8)
{
    uint32_t v = 255u - (uint32_t)k_sine[(phase_q8 + 64u) & 255u]; /**< Inverted cosine level. */

    return (v * 256u + 127u) / 255u;
}

/** Returns sin(2*pi*phase) in Q8, about -256..256, for a Q8 phase. */
static int32_t fx_sin_q8(uint32_t phase_q8)
{
    return ((int32_t)k_sine[phase_q8 & 255u] - 128) * 2;
}

/** Returns the milliseconds at the default speed of an animation time at the profile period. */
static uint64_t fx_scaled_ms(uint32_t anim_ms, uint32_t period_ms)
{
    return ((uint64_t)anim_ms * pd_fx_period_ms(50)) / period_ms;
}

/** Returns the Q8 cycle position of t_ms / period_ms + offset_q8. */
static uint32_t fx_cycle_q8(uint64_t t_ms, uint32_t period_ms, int32_t offset_q8)
{
    uint32_t rem = (uint32_t)(t_ms % period_ms); /**< Milliseconds into the cycle. */
    uint32_t q = (rem * 256u) / period_ms; /**< Cycle fraction before the offset. */

    return (q + (uint32_t)offset_q8) & 255u;
}

/** Returns the palette color of a theme at position x (Q8 0..1); Prism rotates over time. */
static pd_rgb_t theme_hue(int theme, int32_t x_q8, uint64_t t_ms)
{
    const pd_rgb_t *stops; /**< Palette colors. */
    uint8_t count; /**< Palette size. */

    stops = k_theme_colors[theme];
    count = k_theme_stops[theme];
    if (theme == 3) {
        uint32_t shift = (uint32_t)((t_ms % 14000u) * 256u / 14000u); /**< Prism rotation. */
        uint32_t x = ((uint32_t)x_q8 - shift) & 255u; /**< Position across the palette. */
        uint32_t pos = x * count; /**< Fractional palette index. */
        uint32_t idx = pos >> 8; /**< First stop. */
        uint32_t next = (idx + 1u) % count; /**< Second stop after wrapping. */

        return fx_mix_q8(stops[idx], stops[next], pos & 255u);
    }
    {
        uint32_t x = fx_clip_q8(x_q8); /**< Position across the palette. */
        uint32_t pos = x * (uint32_t)(count - 1u); /**< Fractional palette index. */
        uint32_t seg = pos >> 8; /**< Start of the blend. */

        if (seg >= (uint32_t)(count - 1u)) {
            return stops[count - 1u];
        }
        return fx_mix_q8(stops[seg], stops[seg + 1u], pos & 255u);
    }
}

/** Returns one channel of the logo rainbow at a Q8 cycle offset. */
static uint8_t logo_rainbow_channel(uint32_t u, uint32_t offset)
{
    uint32_t v = (u + offset) % 1536u; /**< Channel phase. */
    int32_t diff = (int32_t)v - 768; /**< Distance from the reference point. */

    if (diff < 0) {
        diff = -diff;
    }
    if (diff <= 256) {
        return 0u;
    }
    if (diff >= 512) {
        return 255u;
    }
    return (uint8_t)((((uint32_t)diff - 256u) * 255u + 128u) >> 8);
}

/** Returns the logo rainbow color for pixel i at an animation time. */
static pd_rgb_t logo_rainbow_color(size_t i, uint64_t t_ms)
{
    uint32_t t_part = (uint32_t)(((t_ms % 13000u) * 1536u) / 13000u); /**< Rainbow rotation. */
    uint32_t u = (t_part + (uint32_t)i * 384u) % 1536u; /**< Hue for this letter. */
    pd_rgb_t out; /**< Computed result. */

    out.r = logo_rainbow_channel(u, 0u);
    out.g = logo_rainbow_channel(u, 512u);
    out.b = logo_rainbow_channel(u, 1024u);
    return out;
}

/** Returns the local sweep factor in Q8 for a logo pixel. */
static uint32_t logo_sweep_q8(uint32_t x_ms, size_t i)
{
    uint32_t x155 = (x_ms * 155u * 256u) / 100000u; /**< Travel at 1.55 letters per second. */
    int32_t term = (int32_t)x155 - 256 - (int32_t)(i * 256u); /**< Distance from the highlight. */
    uint32_t val; /**< Highlight strength. */

    if (term < 0) {
        term = -term;
    }
    val = term >= 256 ? 0u : (uint32_t)(256 - term);
    return 141u + fx_mul_q8(115u, val);
}

/** Returns the local reveal factor in Q8 for a logo pixel. */
static uint32_t logo_reveal_q8(uint32_t x_ms, size_t i)
{
    int32_t t1 = (((int32_t)x_ms * 6) - ((int32_t)i * 1860)) * 256 / 1000; /**< Letter fade after its delay. */
    uint32_t term1 = fx_clip_q8(t1); /**< Fade in. */
    uint32_t term2 = fx_clip_q8(((4000 - (int32_t)x_ms) * 2 * 256) / 1000); /**< Shared fade out. */

    return 61u + fx_mul_q8(195u, fx_mul_q8(term1, term2));
}

/** One heater channel's validity and Q8 fill fraction, 0..256. */
typedef struct {
    bool valid;         /**< True when actual and target are finite and the target is above cold. */
    uint32_t ratio_q8;  /**< Clamped (actual - 25) / (target - 25) in Q8. */
} fx_heat_channel_t;

/** Resolves one heater channel from its actual and target temperatures. */
static fx_heat_channel_t heat_channel(float actual, float target, float cold)
{
    fx_heat_channel_t out = {false, 0u}; /**< Computed result. */
    float frac; /**< Fraction from 25 C to the target. */

    if (!isfinite(actual) || !isfinite(target) || !(target > cold)) {
        return out;
    }
    out.valid = true;
    /* Reserve full scale for an actual reading at or above target. */
    if (actual >= target) {
        out.ratio_q8 = 256u;
    } else if (actual > 25.0f) {
        frac = (actual - 25.0f) / (target - 25.0f);
        out.ratio_q8 = (uint32_t)(frac * 256.0f + 0.5f);
        if (out.ratio_q8 >= 256u) {
            out.ratio_q8 = 255u;
        }
    }
    return out;
}

/** Renders one pixel of a dual-heat side. */
static pd_rgb_t heat_side_pixel(const fx_heat_channel_t *ch, pd_rgb_t hue, uint32_t pos, uint32_t side,
                                uint32_t white_amt)
{
    const pd_rgb_t dark = {18, 25, 33}; /**< Unlit track. */
    int32_t filled; /**< Length remaining at this pixel. */
    uint32_t fill; /**< Lit fraction of this pixel. */
    int32_t diff; /**< Distance from the reference point. */
    uint32_t edge; /**< Proximity to the fill boundary. */
    uint32_t white; /**< Highlight level. */
    pd_rgb_t color; /**< Highlighted heater color. */
    uint32_t floor; /**< Minimum visible start level. */

    if (!ch->valid) {
        return dark;
    }
    filled = (int32_t)(ch->ratio_q8 * side) - (int32_t)(pos * 256u);
    fill = fx_clip_q8(filled);
    diff = filled - 256;
    if (diff < 0) {
        diff = -diff;
    }
    edge = diff >= 256 ? 0u : (uint32_t)(256 - diff);
    white = ch->ratio_q8 == 256u ? 0u : fx_mul_q8(edge, white_amt);
    color = fx_mix_q8(hue, (pd_rgb_t){255, 255, 255}, white);
    floor = pos == 0u ? 64u : 0u;
    if (fill < floor) {
        fill = floor;
    }
    return fx_mix_q8(dark, color, fill);
}

/** Renders the dual-heat bars from the bed and nozzle inputs. */
static void render_dual_heat(pd_fx_frame_t *out, const pd_fx_params_t *params, uint32_t period)
{
    size_t n = out->count; /**< Frame length. */
    uint64_t t_ms = fx_scaled_ms(params->time_ms, period); /**< Speed-adjusted animation time. */
    fx_heat_channel_t bed = heat_channel(params->bed, params->bed_target, PD_FX_BED_COLD_C); /**< Left heater. */
    fx_heat_channel_t nozzle = heat_channel(params->nozzle, params->nozzle_target, PD_FX_NOZZLE_COLD_C); /**< Right heater. */
    bool both_ready = bed.valid && nozzle.valid && bed.ratio_q8 == 256u && nozzle.ratio_q8 == 256u; /**< Both active heaters reached target. */
    pd_rgb_t marker = both_ready ? (pd_rgb_t){244, 255, 254} : (pd_rgb_t){21, 28, 36}; /**< Shared readiness indicator. */
    uint32_t white_amt = 77u + fx_mul_q8(123u, fx_wave_q8(fx_cycle_q8(t_ms, 1900u, 0))); /**< Peak edge glow. */
    size_t side = (n - 1u) / 2u; /**< Pixels per heater. */
    const pd_rgb_t bed_hue = {53, 181, 255}; /**< Bed blue. */
    const pd_rgb_t nozzle_hue = {255, 135, 51}; /**< Nozzle orange. */

    for (size_t i = 0; i < n; i++) {
        if (params->ring) {
            if (i == 0u) {
                out->px[i] = marker;
            } else if (n % 2u == 0u && i == n / 2u) {
                out->px[i] = (pd_rgb_t){69, 83, 105};
            } else if (i <= side) {
                out->px[i] = heat_side_pixel(&nozzle, nozzle_hue, (uint32_t)(side - i), (uint32_t)side, white_amt);
            } else {
                out->px[i] = heat_side_pixel(&bed, bed_hue, (uint32_t)(i - (n - side)), (uint32_t)side,
                                             white_amt);
            }
        } else {
            size_t marker_lo = side; /**< First center pixel. */
            size_t marker_hi = (n % 2u == 0u) ? side + 1u : side; /**< Last center pixel. */
            if (i == marker_lo || i == marker_hi) {
                out->px[i] = marker;
            } else if (i < marker_lo) {
                out->px[i] = heat_side_pixel(&bed, bed_hue, (uint32_t)i, (uint32_t)side, white_amt);
            } else {
                out->px[i] = heat_side_pixel(&nozzle, nozzle_hue, (uint32_t)(n - 1u - i), (uint32_t)side,
                                             white_amt);
            }
        }
    }
}

/** Renders one theme effect for the current state and progress. */
static void render_theme_effect(pd_fx_frame_t *out, const pd_profile_t *profile, const pd_fx_params_t *params,
                                uint32_t period, int theme)
{
    size_t n = out->count; /**< Frame length. */
    uint64_t t_ms = fx_scaled_ms(params->time_ms, period); /**< Speed-adjusted animation time. */
    pd_state_id_t st = params->state; /**< Displayed state. */
    bool manual = (unsigned)st >= (unsigned)PD_ST_COUNT; /**< No printer state supplied. */
    bool fill_on = false; /**< Progress limits the lit length. */
    uint32_t progress = 0u; /**< Clamped print percentage. */
    uint32_t count_q8 = 0u; /**< Lit length in fractional pixels. */
    uint64_t fin_ms = fx_scaled_ms(params->elapsed_ms, period); /**< Speed-adjusted state age. */

    if (manual) {
        st = PD_ST_PRINTING;
    } else if (st == PD_ST_HEATING) {
        st = PD_ST_PREPARING;
    }
    if (!manual && (st == PD_ST_PRINTING || st == PD_ST_PAUSED) && profile->fill && params->progress >= 0) {
        fill_on = true;
        progress = (uint32_t)(params->progress > 100 ? 100 : params->progress);
        count_q8 = ((uint32_t)n * progress * 256u) / 100u;
    }

    for (size_t i = 0; i < n; i++) {
        uint32_t x_q8 = (uint32_t)((i * 256u + n / 2u) / n); /**< Fraction around the lap. */
        uint32_t u_q8 = n > 1u ? (uint32_t)((i * 256u + (n - 1u) / 2u) / (n - 1u)) : 128u; /**< Position between the endpoints. */
        pd_rgb_t c; /**< Output pixel. */

        switch (st) {
        case PD_ST_IDLE: {
            uint32_t phase = fx_cycle_q8(t_ms, 18850u, 0); /**< Color drift phase. */
            int32_t s; /**< Signed color drift. */
            int32_t hx; /**< Palette position. */
            uint32_t lvl; /**< Brightness factor. */

            if (!params->ring) {
                phase = (phase + (x_q8 * 3u * 1000u) / 6283u) & 255u;
            }
            s = fx_sin_q8(phase);
            hx = 128 + (s * 44) / 100;
            lvl = 56u + fx_mul_q8(74u, fx_wave_q8(fx_cycle_q8(t_ms, 5000u, 0)));
            c = fx_scale_color_q8(theme_hue(theme, hx, t_ms), lvl);
            break;
        }
        case PD_ST_PREPARING: {
            uint32_t p = params->ring ? 3000u : 2300u; /**< Wave period in milliseconds. */
            int32_t offset = -(int32_t)(x_q8 * (theme == 2 ? 2u : 1u)); /**< Spatial phase shift. */
            uint32_t w = fx_wave_q8(fx_cycle_q8(t_ms, p, offset)); /**< Wave level. */
            uint32_t w3 = (w * w * w) >> 16; /**< Cubed wave for a narrower crest. */
            uint32_t lvl = 31u + fx_mul_q8(225u, w3); /**< Brightness factor. */

            c = fx_scale_color_q8(theme_hue(theme, (int32_t)u_q8, t_ms), lvl);
            break;
        }
        case PD_ST_PRINTING: {
            uint32_t f_q8 = 256u; /**< Lit fraction of this pixel. */
            uint32_t edge_q8 = 0u; /**< Progress tip strength. */
            pd_rgb_t track = fx_scale_color_q8(k_theme_colors[theme][0], 49u); /**< Unfilled progress color. */
            pd_rgb_t base = theme_hue(theme, (int32_t)u_q8, t_ms); /**< Palette color before modulation. */
            uint32_t strength; /**< Brightness multiplier. */

            if (fill_on) {
                int32_t filled = (int32_t)count_q8 - (int32_t)(i * 256u); /**< Length remaining at this pixel. */
                int32_t diff = filled - 256; /**< Distance from the reference point. */

                f_q8 = fx_clip_q8(filled);
                if (diff < 0) {
                    diff = -diff;
                }
                edge_q8 = diff >= 256 ? 0u : (uint32_t)(256 - diff);
            }
            if (theme == 2) {
                uint32_t w = fx_wave_q8(fx_cycle_q8(t_ms, 2000u, -(int32_t)x_q8)); /**< Wave level. */
                uint32_t cube = (w * w * w) >> 16; /**< Cubed wave level. */

                base = k_theme_colors[2][i % 3u];
                strength = 187u + fx_mul_q8(69u, cube);
            } else if (theme == 1) {
                uint32_t w = fx_wave_q8(fx_cycle_q8(t_ms, 6000u, 0)); /**< Wave level. */

                strength = 225u + fx_mul_q8(31u, w);
            } else if (params->ring) {
                uint32_t w = fx_wave_q8(fx_cycle_q8(t_ms, 4000u, 0)); /**< Wave level. */

                strength = 230u + fx_mul_q8(26u, w);
            } else {
                uint32_t w = fx_wave_q8(fx_cycle_q8(t_ms, 5000u, -(int32_t)x_q8)); /**< Wave level. */

                strength = 179u + fx_mul_q8(77u, w);
            }
            if (theme != 3 && edge_q8 > 0u) {
                pd_rgb_t edge_color = theme == 1 ? (pd_rgb_t){255, 241, 191} : theme_hue(theme, 256, t_ms); /**< Progress tip color. */

                base = fx_mix_q8(base, edge_color, fx_mul_q8(edge_q8, 218u));
            }
            c = fx_mix_q8(track, fx_scale_color_q8(base, strength), f_q8);
            break;
        }
        case PD_ST_PAUSED: {
            uint32_t f_q8 = 256u; /**< Lit fraction of this pixel. */
            uint32_t lvl = 123u + fx_mul_q8(133u, fx_wave_q8(fx_cycle_q8(t_ms, 2800u, 0))); /**< Brightness factor. */
            pd_rgb_t amber = fx_scale_color_q8((pd_rgb_t){255, 167, 33}, lvl); /**< Pause indicator. */

            if (fill_on) {
                f_q8 = fx_clip_q8((int32_t)count_q8 - (int32_t)(i * 256u));
            }
            c = fx_mix_q8((pd_rgb_t){39, 29, 18}, amber, f_q8);
            break;
        }
        case PD_ST_FINISHED:
            if (params->elapsed_ms == 0u) {
                c = (pd_rgb_t){24, 212, 117};
            } else {
                uint32_t d_q8; /**< Distance along the finish sweep. */
                uint64_t t11_q8 = (fin_ms * 2816u) / 10000u; /**< Sweep travel at 1.1 lengths per second. */
                int64_t term; /**< Distance from the highlight. */
                uint32_t z_q8; /**< Finish highlight strength. */

                if (params->ring) {
                    d_q8 = x_q8;
                } else {
                    int32_t du = (int32_t)u_q8 - 128; /**< Distance from the center. */

                    if (du < 0) {
                        du = -du;
                    }
                    d_q8 = (uint32_t)du * 2u;
                }
                term = (int64_t)t11_q8 - (int64_t)d_q8 - 38;
                if (term < 0) {
                    term = -term;
                }
                z_q8 = term >= 64 ? 0u : (uint32_t)(256 - term * 4);
                c = fx_mix_q8((pd_rgb_t){24, 212, 117}, theme_hue(theme, 236, fin_ms), z_q8);
            }
            break;
        case PD_ST_ERROR: {
            uint32_t lvl = 90u + fx_mul_q8(166u, fx_wave_q8(fx_cycle_q8(t_ms, 1600u, 128))); /**< Brightness factor. */

            c = fx_scale_color_q8((pd_rgb_t){255, 35, 35}, lvl);
            break;
        }
        default:
            c = (pd_rgb_t){0, 0, 0};
            break;
        }
        out->px[i] = c;
    }
}

/** Renders one logo effect: match theme, sweep, or reveal. */
static void render_logo_effect(pd_fx_frame_t *out, const pd_profile_t *profile, const pd_fx_params_t *params,
                               uint32_t period, pd_fx_t fx)
{
    size_t n = out->count; /**< Frame length. */
    uint64_t t_ms = fx_scaled_ms(params->time_ms, period); /**< Speed-adjusted animation time. */
    uint64_t fin_ms = fx_scaled_ms(params->elapsed_ms, period); /**< Speed-adjusted state age. */
    uint32_t bright = (params->state == PD_ST_IDLE || params->state == PD_ST_FINISHED) ? 256u : 200u; /**< State brightness multiplier. */
    uint32_t x_ms = (uint32_t)((t_ms + 650u) % 4000u); /**< Position in the letter cycle. */

    if (fx == PD_FX_SWEEP || fx == PD_FX_REVEAL) {
        for (size_t i = 0; i < n; i++) {
            uint32_t local = fx == PD_FX_SWEEP ? logo_sweep_q8(x_ms, i) : logo_reveal_q8(x_ms, i); /**< Per-letter brightness. */
            uint32_t factor = fx_mul_q8(bright, local); /**< Final letter level. */

            out->px[i] = fx_scale_color_q8(profile->color, factor);
        }
        return;
    }
    {
        int theme = theme_index(params->theme); /**< Palette index from the printing profile. */
        bool simple_state = params->state != PD_ST_HEATING && params->state != PD_ST_PAUSED &&
                            params->state != PD_ST_ERROR && params->state != PD_ST_FINISHED; /**< Use the theme instead of a state signal. */

        for (size_t i = 0; i < n; i++) {
            pd_rgb_t c; /**< Output pixel. */

            if (simple_state) {

                uint32_t local = 256u; /**< Per-letter brightness. */
                pd_rgb_t base; /**< Palette color before modulation. */

                if (theme == 3) {
                    base = logo_rainbow_color(i, t_ms);
                } else if (theme == 1) {
                    uint32_t phase = fx_cycle_q8(t_ms, 12566u, 0); /**< Color drift phase. */
                    int32_t hx = 128 + (fx_sin_q8(phase) * 48) / 100; /**< Palette position. */

                    base = theme_hue(theme, hx, t_ms);
                } else {
                    base = theme_hue(theme, 169, t_ms);
                    local = theme == 0 ? logo_sweep_q8(x_ms, i) : logo_reveal_q8(x_ms, i);
                }
                c = fx_scale_color_q8(base, fx_mul_q8(bright, local));
            } else if (params->state == PD_ST_HEATING) {
                uint32_t lvl = 102u + fx_mul_q8(23u, fx_wave_q8(fx_cycle_q8(t_ms, 4000u, 0))); /**< Brightness factor. */

                c = fx_scale_color_q8(theme_hue(theme, 141, t_ms), lvl);
            } else if (params->state == PD_ST_PAUSED) {
                uint32_t lvl = 102u + fx_mul_q8(61u, fx_wave_q8(fx_cycle_q8(t_ms, 3000u, 0))); /**< Brightness factor. */

                c = fx_scale_color_q8((pd_rgb_t){255, 175, 50}, lvl);
            } else if (params->state == PD_ST_ERROR) {
                c = (pd_rgb_t){142, 28, 28};
            } else {
                uint32_t factor = params->elapsed_ms == 0u
                                      ? 256u
                                      : (fin_ms > (uint64_t)(i + 1u) * 180u ? 256u : 31u); /**< Final letter level. */

                c = fx_scale_color_q8((pd_rgb_t){76, 255, 170}, factor);
            }
            out->px[i] = c;
        }
    }
}

/** Renders one profile into a frame. */
void pd_fx_render(pd_fx_frame_t *out, const pd_profile_t *profile, const pd_fx_params_t *params)
{
    /* The clamped pixel count of this frame. */
    size_t n;
    /* The animation period of the profile speed. */
    uint32_t period;
    /* The position inside one animation period, 0..255. */
    uint8_t phase;

    if (out == NULL) {
        return;
    }
    n = clamp_count(params != NULL ? params->count : 0);
    out->count = n;
    memset(out->px, 0, n * sizeof(out->px[0]));
    if (profile == NULL || params == NULL || n == 0) {
        return;
    }

    period = pd_fx_period_ms(profile->speed);
    phase = (uint8_t)(((uint32_t)(params->time_ms % period) * 256u) / period);

    switch (profile->fx) {
    case PD_FX_STATIC:
        fill_color(out, profile->color);
        break;
    case PD_FX_BREATHING: {
        /* The raised-sine level of this frame, 0..255. */
        uint8_t level = k_sine[phase];
        /* The index walks the valid pixels. */
        for (size_t i = 0; i < n; i++) {
            out->px[i].r = scale_u8(profile->color.r, level);
            out->px[i].g = scale_u8(profile->color.g, level);
            out->px[i].b = scale_u8(profile->color.b, level);
        }
        break;
    }
    case PD_FX_STROBE: {
        /* One flash period, at least 334 ms so the bar never flashes faster than 3 Hz. */
        uint32_t flash_ms = strobe_flash_ms(period);
        /* The lit part of each flash is shorter than any flash period. */
        if (params->time_ms % flash_ms < k_strobe_lit_ms) {
            fill_color(out, profile->color);
        }
        break;
    }
    case PD_FX_WAVE: {
        /* The index walks the valid pixels. */
        for (size_t i = 0; i < n; i++) {
            /* The phase offset of this pixel spreads one wave over the bar and moves it from pixel 0 to the last pixel, as in the UI preview. */
            uint8_t offset = (uint8_t)(((uint32_t)i * 256u) / n - phase);
            /* The wave level at this pixel, 0..255. */
            uint8_t level = k_sine[offset];
            out->px[i].r = scale_u8(profile->color.r, level);
            out->px[i].g = scale_u8(profile->color.g, level);
            out->px[i].b = scale_u8(profile->color.b, level);
        }
        break;
    }
    case PD_FX_MARQUEE: {
        /* Pixels travelled since the start of the period, one bar length per period. */
        uint32_t shift = ((params->time_ms % period) * (uint32_t)n) / period;
        /* The position inside the six-pixel dash pattern. */
        uint32_t offset = shift % 6u;
        /* The index walks the valid pixels. */
        for (size_t i = 0; i < n; i++) {
            /* Three lit pixels follow three dark pixels, and the pattern moves along. */
            if (((uint32_t)i + 6u - offset) % 6u < 3u) {
                out->px[i] = profile->color;
            }
        }
        break;
    }
    case PD_FX_COLOR_CYCLE:
        /* The whole bar shares one hue that turns once per period. */
        fill_color(out, hue_rgb(phase));
        break;
    case PD_FX_RAINBOW: {
        /* The index walks the valid pixels. */
        for (size_t i = 0; i < n; i++) {
            /* The hue offset of this pixel spreads one full wheel over the bar and moves it from pixel 0 to the last pixel. */
            uint8_t hue = (uint8_t)(((uint32_t)i * 256u) / n - phase);
            out->px[i] = hue_rgb(hue);
        }
        break;
    }
    case PD_FX_TEMPERATURE:
        /* The hotend bar: nozzle temperature toward the nozzle target. */
        render_temp_bar(out, profile, params->nozzle, params->nozzle_target, PD_FX_NOZZLE_COLD_C, k_nozzle_top_c,
                        phase);
        break;
    case PD_FX_THERMOMETER:
        /* The bed bar: bed temperature toward the bed target. */
        render_temp_bar(out, profile, params->bed, params->bed_target, PD_FX_BED_COLD_C, k_bed_top_c, phase);
        break;
    case PD_FX_CYLON: {
        /* Last LED index, so the head can reach both ends of the bar. */
        uint32_t last = (uint32_t)n - 1u;
        /* Unfolded head position in Q8 LED units: 0 outbound to 2*last at the far end and back. */
        uint32_t s = ((params->time_ms % period) * last * 512u) / period;
        /* Head position on the triangle wave in Q8 LED units, so the head bounces at both ends. */
        uint32_t head = s <= last * 256u ? s : last * 512u - s;
        /* Tail length in Q8 LED units: 3/32 of the bar, at least 1.5 LEDs so short bars show a tail. */
        uint32_t tail_len = 768u * last / 31u;

        if (tail_len < 384u) {
            tail_len = 384u;
        }
        /* The index walks the valid pixels. */
        for (size_t i = 0; i < n; i++) {
            /* Q8 position where the head passes this pixel on the way out. */
            uint32_t out_pos = (uint32_t)i * 256u;
            /* Q8 position where the head passes this pixel on the way back. */
            uint32_t back_pos = (2u * last - (uint32_t)i) * 256u;
            /* Q8 distance the head has travelled since it last passed this pixel. */
            uint32_t gone = s >= back_pos ? s - back_pos : (s >= out_pos ? s - out_pos : s + out_pos);
            /* Q8 distance from the head to this pixel, either direction. */
            int32_t span = (int32_t)head - (int32_t)out_pos;
            /* Warm-up glow of the head, 0..255: the head lights its own pixel and the one ahead. */
            uint32_t lead;
            /* Slot of this pixel in the cooling table. */
            uint32_t k = gone * 64u / tail_len;
            /* Cooling tail level of this pixel, 0 once the filament is cold. */
            uint32_t trail = k < 134u ? k_cylon_tail[k] : 0u;
            /* Linear light of this pixel before the inverse gamma, 0..255. */
            uint32_t lin;
            /* Command value that the gamma stage turns back into that light. */
            uint8_t level;

            if (span < 0) {
                span = -span;
            }
            lead = span < 256 ? (uint32_t)(256 - span) * 255u / 256u : 0u;
            lin = trail > lead ? trail : lead;
            level = inv_gamma((uint8_t)lin);
            out->px[i].r = scale_u8(profile->color.r, level);
            out->px[i].g = scale_u8(profile->color.g, level);
            out->px[i].b = scale_u8(profile->color.b, level);
        }
        break;
    }
    case PD_FX_CHASE:
    case PD_FX_TWIN_CHASE:
    case PD_FX_RAINBOW_CHASE: {
        /* The ring length in Q8 pixel units, so the fractional head position stays exact. */
        uint32_t span_q8 = (uint32_t)n * 256u;
        /* Q8 head position: one lap per period, from pixel 0 toward the last pixel and back to 0. */
        uint32_t head_q8 = ((params->time_ms % period) * span_q8) / period;
        /* Tail length in pixels of the fading trail. */
        uint32_t tail = chase_tail_pixels(n);
        /* Offset from the first head to the second head of the twin chase: half a ring. */
        uint32_t twin_q8 = (uint32_t)n * 128u;
        /* Every lit pixel shares this color: the profile color, or the hue of the period phase. */
        pd_rgb_t color = profile->fx == PD_FX_RAINBOW_CHASE ? hue_rgb(phase) : profile->color;

        /* The index walks the valid pixels. */
        for (size_t i = 0; i < n; i++) {
            /* Linear level of this pixel before gamma, measured from the first head. */
            uint8_t lin = chase_level(chase_distance_q8(head_q8, i, n), tail);
            /* Command value that the gamma stage turns back into that light. */
            uint8_t level;

            if (profile->fx == PD_FX_TWIN_CHASE) {
                /* The second head sits half a ring ahead; the pixel takes the larger level of the two heads. */
                uint8_t lin2 = chase_level(chase_distance_q8((head_q8 + twin_q8) % span_q8, i, n), tail);

                if (lin2 > lin) {
                    lin = lin2;
                }
            }
            level = inv_gamma(lin);
            out->px[i].r = scale_u8(color.r, level);
            out->px[i].g = scale_u8(color.g, level);
            out->px[i].b = scale_u8(color.b, level);
        }
        break;
    }
    case PD_FX_LAGOON:
    case PD_FX_SUNSET:
    case PD_FX_ARCADE:
    case PD_FX_PRISM:
        render_theme_effect(out, profile, params, period, theme_index(profile->fx));
        return;
    case PD_FX_DUAL_HEAT:
        render_dual_heat(out, params, period);
        return;
    case PD_FX_MATCH_THEME:
    case PD_FX_SWEEP:
    case PD_FX_REVEAL:
        render_logo_effect(out, profile, params, period, profile->fx);
        return;
    default:
        /* An out-of-range effect value falls back to the plain color. */
        fill_color(out, profile->color);
        break;
    }

    /* A fill profile shows the effect only on the done part of the bar, except for the temperature effects, which
     * ignore fill. */
    if (profile->fill && params->progress >= 0 &&
        profile->fx != PD_FX_TEMPERATURE && profile->fx != PD_FX_THERMOMETER) {
        fill_mask(out, profile->rest, params->progress);
    }
}

/** Release time from full to zero at music speed 1, in milliseconds. */
static const uint32_t k_music_release_slow_ms = 1500u;

/** Release time from full to zero at music speed 100, in milliseconds. */
static const uint32_t k_music_release_fast_ms = 80u;

/** Full-scale value of the 8-bit envelope in 1/256 steps. */
static const uint32_t k_music_full_q8 = 255u * 256u;

/** Hold time of the peak pixel of the level and bloom effects, in milliseconds. */
static const uint32_t k_music_peak_hold_ms = 500u;

/** Hue distance that the beat palette adds on each new beat. */
static const uint8_t k_music_palette_beat_step = 40u;

/** Hue distance that the rainbow palette adds on each new beat. */
static const uint8_t k_music_palette_rainbow_step = 16u;

/** Time in milliseconds that the rainbow palette needs for one full hue turn. */
static const uint32_t k_music_rainbow_ms = 16000u;

/** Hue distance between the bloom color at the center and at the ends. */
static const uint8_t k_music_bloom_spread = 60u;

/** Hue distance that full loudness adds to a flow pixel. */
static const uint8_t k_music_flow_spread = 170u;

/** Flow push rate at speed 1, in pixels per second. */
static const uint8_t k_music_flow_rate_slow = 10u;

/** Flow push rate at speed 100, in pixels per second. */
static const uint8_t k_music_flow_rate_fast = 30u;

/** Ring travel time from the center to an end at speed 1, in milliseconds. */
static const uint32_t k_music_ring_slow_ms = 600u;

/** Ring travel time from the center to an end at speed 100, in milliseconds. */
static const uint32_t k_music_ring_fast_ms = 250u;

/** Ring brightness at the end of its travel, in 1/255 steps. */
static const uint8_t k_music_ring_end_alpha = 102u;

/** Half width of the fully bright core of a ring, in 1/256 pixel steps. */
static const uint8_t k_music_ring_core_q8 = 128u;

/** Distance from a ring center where its soft edge reaches zero, in 1/256 pixel steps. */
static const uint16_t k_music_ring_edge_q8 = 384u;

/** Lowest ring brightness at birth, half of full scale. */
static const uint8_t k_music_ring_min_level = 128u;

/** Number of ring slots that the rings effect keeps. */
static const uint8_t k_music_ring_count = 4u;

/** Number of sparks that a new beat adds. */
static const uint8_t k_music_spark_beat_count = 6u;

/** Loudness step that spawns one spark each frame. */
static const uint8_t k_music_spark_per_level = 64u;

/** Largest hue offset of a spark on either side of the base hue. */
static const uint8_t k_music_spark_hue_range = 48u;

/** Seed of the spark generator, chosen so a zeroed state still advances. */
static const uint32_t k_music_spark_seed = 0x9E3779B9u;

/**
 * Intensity of the base glow before gamma, 20 percent of full scale. After gamma 2.2 this is about
 * 3 percent light, so the glow stays visible at 50 percent master brightness.
 */
static const uint8_t k_music_glow = 51u;

/**
 * Interpolates in a straight line between at_1 at speed 1 and at_100 at speed 100. Speeds outside
 * 1..100 use the nearer end.
 */
static uint32_t speed_lerp(uint32_t at_1, uint32_t at_100, uint8_t speed)
{
    /* The speed clamped to the documented range. */
    uint32_t s = speed < 1u ? 1u : (speed > 100u ? 100u : speed);

    if (at_100 >= at_1) {
        return at_1 + ((at_100 - at_1) * (s - 1u)) / 99u;
    }
    return at_1 - ((at_1 - at_100) * (s - 1u)) / 99u;
}

/** Returns the release time in milliseconds from full to zero for a music speed 1..100. */
static uint32_t music_release_ms(uint8_t speed)
{
    /* The fall time falls in a straight line from 1.5 s at speed 1 to 80 ms at speed 100. */
    return speed_lerp(k_music_release_slow_ms, k_music_release_fast_ms, speed);
}

/** Returns the sensitivity gain in 1/256 steps: 0.25 at 1, 1 at 50, and 4 at 100. */
static uint16_t music_gain_q8(uint8_t sensitivity)
{
    /* The sensitivity clamped to the documented range. */
    uint32_t s = sensitivity < 1u ? 1u : (sensitivity > 100u ? 100u : sensitivity);

    if (s <= 50u) {
        /* The first segment rises from a quarter to one. */
        return (uint16_t)(64u + (192u * (s - 1u)) / 49u);
    }
    /* The second segment rises from one to four. */
    return (uint16_t)(256u + (768u * (s - 50u)) / 50u);
}

/** Returns the sound level after the sensitivity gain, clamped to 255. */
static uint8_t music_level(uint8_t level, uint8_t sensitivity)
{
    /* The scaled level, rounded to the nearest step. */
    uint32_t scaled = ((uint32_t)level * music_gain_q8(sensitivity) + 128u) / 256u;

    return (uint8_t)(scaled > 255u ? 255u : scaled);
}

/** Returns a 0..255 level in 1/256 steps after one release interval of dt_ms. */
static uint16_t music_release_q8(uint16_t value_q8, uint32_t dt_ms, uint32_t fall_ms)
{
    /* The release step of this frame in 1/256 steps. */
    uint32_t step;

    if (dt_ms == 0u || value_q8 == 0u) {
        return value_q8;
    }
    if (dt_ms >= fall_ms) {
        /* A frame longer than the whole fall takes the value to zero. */
        return 0u;
    }
    step = (k_music_full_q8 * dt_ms) / fall_ms;
    if (step >= value_q8) {
        return 0u;
    }
    return (uint16_t)(value_q8 - step);
}

/** Scales one colour by a 0..255 factor. */
static pd_rgb_t music_scale_color(pd_rgb_t color, uint8_t factor)
{
    /* The scaled colour. */
    pd_rgb_t out;

    out.r = scale_u8(color.r, factor);
    out.g = scale_u8(color.g, factor);
    out.b = scale_u8(color.b, factor);
    return out;
}

/** Returns the largest channel of a colour. */
static uint8_t music_max_channel(pd_rgb_t color)
{
    /* The largest of the three channels. */
    uint8_t max = color.r > color.g ? color.r : color.g;

    return color.b > max ? color.b : max;
}

/** Returns the smallest channel of a colour. */
static uint8_t music_min_channel(pd_rgb_t color)
{
    /* The smallest of the three channels. */
    uint8_t min = color.r < color.g ? color.r : color.g;

    return color.b < min ? color.b : min;
}

/** Returns the hue of a colour on the 256-step wheel, 0..255. A grey colour returns 0. */
static uint8_t music_color_hue(pd_rgb_t color)
{
    /* The largest and smallest channel of the colour. */
    uint8_t max = music_max_channel(color);
    uint8_t min = music_min_channel(color);
    /* The distance between the channels; zero means a grey colour. */
    uint8_t delta = (uint8_t)(max - min);
    /* The hue in wheel steps before the wrap into 0..255. */
    int32_t hue;

    if (delta == 0u) {
        return 0u;
    }
    if (max == color.r) {
        hue = ((int32_t)color.g - (int32_t)color.b) * 43 / (int32_t)delta;
    } else if (max == color.g) {
        hue = 86 + ((int32_t)color.b - (int32_t)color.r) * 43 / (int32_t)delta;
    } else {
        hue = 172 + ((int32_t)color.r - (int32_t)color.g) * 43 / (int32_t)delta;
    }
    if (hue < 0) {
        hue += 256;
    }
    return (uint8_t)hue;
}

/** Returns one channel of a wheel colour after the saturation of the base colour is applied. */
static uint8_t music_tint(uint8_t max, uint8_t sat, uint8_t wheel)
{
    /* Weight of the wheel colour after the desaturation, 0..255. */
    uint32_t mix = (255u - sat) + ((uint32_t)sat * wheel + 127u) / 255u;

    return (uint8_t)(((uint32_t)max * mix + 127u) / 255u);
}

/** Returns a colour with its hue moved by offset steps on the 256-step wheel. */
static pd_rgb_t music_hue_shift(pd_rgb_t color, uint8_t offset)
{
    /* The largest and smallest channel of the colour. */
    uint8_t max = music_max_channel(color);
    uint8_t min = music_min_channel(color);
    /* The distance between the channels; zero means a grey colour. */
    uint8_t delta = (uint8_t)(max - min);
    /* Saturation of the colour, 0..255. */
    uint8_t sat;
    /* The wheel colour at the moved hue. */
    pd_rgb_t wheel;
    /* The shifted colour. */
    pd_rgb_t out;

    if (offset == 0u || delta == 0u || max == 0u) {
        return color;
    }
    sat = (uint8_t)(((uint32_t)delta * 255u + max / 2u) / max);
    wheel = hue_rgb((uint8_t)(music_color_hue(color) + offset));
    out.r = music_tint(max, sat, wheel.r);
    out.g = music_tint(max, sat, wheel.g);
    out.b = music_tint(max, sat, wheel.b);
    return out;
}

/** Returns the pixel distance from the strip center: 0 for the center pixel or the two middle pixels. */
static size_t music_center_distance(size_t count, size_t index)
{
    /* Twice the index plus one, mirrored around the count and folded into whole pixels. */
    size_t doubled = index * 2u + 1u;

    return doubled >= count ? (doubled - count) / 2u : (count - doubled) / 2u;
}

/** Returns the pixel index mirrored around the strip center. */
static size_t music_mirror_index(size_t count, size_t index)
{
    return count - 1u - index;
}

/** Returns the right-side pixel index at a distance from the strip center. */
static size_t music_side_index(size_t count, size_t distance)
{
    return count / 2u + distance;
}

/** Returns the hue rotation that the music palette applies at this time. */
static uint8_t music_palette_offset(const pd_music_t *m, const pd_fx_music_state_t *st, uint32_t now_ms)
{
    switch (m->palette) {
    case PD_MPAL_BEAT:
        /* The beat palette steps once on each new beat. */
        return (uint8_t)(st->palette_beats * k_music_palette_beat_step);
    case PD_MPAL_RAINBOW: {
        /* The position inside one full turn of the rainbow, 0..255. */
        uint32_t turn = now_ms % k_music_rainbow_ms;
        /* The time drift plus one step for each new beat. */
        uint32_t hue = (turn * 256u) / k_music_rainbow_ms + st->palette_beats * k_music_palette_rainbow_step;

        return (uint8_t)hue;
    }
    case PD_MPAL_FIXED:
    default:
        return 0u;
    }
}

/** Writes one color on both sides of the strip center at a distance from it. */
static void put_sym(pd_fx_frame_t *out, size_t distance, pd_rgb_t color)
{
    /* Right-side pixel index at the distance. */
    size_t right = music_side_index(out->count, distance);

    out->px[right] = color;
    out->px[music_mirror_index(out->count, right)] = color;
}

/** Draws the level effect: lit pixels from the start, a boundary pixel, a peak pixel, and the glow. */
static void music_render_level(pd_fx_frame_t *out, pd_rgb_t base, const pd_fx_music_state_t *st)
{
    /* The base glow of every unlit pixel. */
    pd_rgb_t glow = music_scale_color(base, k_music_glow);
    /* The lit length in 1/256 pixel units. */
    uint32_t lit_q8 = ((uint32_t)out->count * 256u * (uint32_t)(st->env_q8 >> 8)) / 255u;
    /* Number of fully lit pixels. */
    size_t full = lit_q8 >> 8;
    /* Lit fraction of the boundary pixel, 0..255. */
    uint8_t frac = (uint8_t)(lit_q8 & 0xFFu);

    if (full > out->count) {
        full = out->count;
    }
    for (size_t i = 0; i < out->count; i++) {
        out->px[i] = glow;
    }
    for (size_t i = 0; i < full; i++) {
        out->px[i] = base;
    }
    if (full < out->count && frac > 0u) {
        /* The boundary pixel blends the main colour with the glow. */
        out->px[full] = blend_q8(base, glow, frac);
    }
    /* The peak pixel stays above the bar until its hold ends, then falls. */
    if (st->peak_q8 > st->env_q8) {
        /* Peak position in 1/256 pixel units. */
        uint32_t pos_q8 = ((uint32_t)out->count * (uint32_t)st->peak_q8) / 255u;
        /* Pixel index of the peak, clamped to the last pixel. */
        size_t idx = pos_q8 >> 8;

        if (idx >= out->count) {
            idx = out->count - 1u;
        }
        out->px[idx] = base;
    }
}

/** Returns the bloom color at a distance from the center. */
static pd_rgb_t music_bloom_color(pd_rgb_t base, size_t distance, size_t dmax)
{
    /* The hue offset rises from zero at the center to the full spread at an end. */
    uint8_t offset = dmax == 0u ? 0u : (uint8_t)(((uint32_t)k_music_bloom_spread * distance + dmax / 2u) / dmax);

    return music_hue_shift(base, offset);
}

/** Draws the bloom effect: a symmetric level bar with a center-to-end hue gradient and a peak on each side. */
static void music_render_bloom(pd_fx_frame_t *out, const pd_fx_music_state_t *st, pd_rgb_t base)
{
    /* The distance from the center to an end. */
    size_t dmax = music_center_distance(out->count, 0u);
    /* The base glow of every unlit pixel. */
    pd_rgb_t glow = music_scale_color(base, k_music_glow);
    /* The lit length in 1/256 distance steps. */
    uint32_t lit_q8 = ((uint32_t)(dmax + 1u) * 256u * (uint32_t)(st->env_q8 >> 8)) / 255u;
    /* Number of fully lit distance steps and the fraction of the boundary step. */
    size_t full = lit_q8 >> 8;
    uint8_t frac = (uint8_t)(lit_q8 & 0xFFu);

    for (size_t d = 0; d <= dmax; d++) {
        /* The color of this distance. */
        pd_rgb_t color;

        if (d < full) {
            color = music_bloom_color(base, d, dmax);
        } else if (d == full && frac > 0u) {
            /* The boundary step blends its gradient color with the glow. */
            color = blend_q8(music_bloom_color(base, d, dmax), glow, frac);
        } else {
            color = glow;
        }
        /* Write the same color on both sides of the center. */
        put_sym(out, d, color);
    }
    if (st->peak_q8 > st->env_q8) {
        /* Peak position in 1/256 distance steps, clamped to the last distance. */
        uint32_t pos_q8 = ((uint32_t)(dmax + 1u) * (uint32_t)st->peak_q8) / 255u;
        size_t idx = pos_q8 >> 8;
        /* The peak pixel shows the gradient color of its distance on both sides. */
        if (idx > dmax) {
            idx = dmax;
        }
        put_sym(out, idx, music_bloom_color(base, idx, dmax));
    }
}

/** Returns the soft edge intensity of a ring at a signed distance, 0..255. */
static uint8_t music_ring_soft(int32_t distance_q8)
{
    /* The distance without its sign. */
    uint32_t distance = distance_q8 < 0 ? (uint32_t)(-distance_q8) : (uint32_t)distance_q8;

    if (distance <= k_music_ring_core_q8) {
        return 255u;
    }
    if (distance >= k_music_ring_edge_q8) {
        return 0u;
    }
    return (uint8_t)(255u - ((distance - k_music_ring_core_q8) * 255u) /
                                (k_music_ring_edge_q8 - k_music_ring_core_q8));
}

/** Returns the ring travel time from the center to an end for a music speed 1..100. */
static uint32_t music_ring_travel_ms(uint8_t speed)
{
    return speed_lerp(k_music_ring_slow_ms, k_music_ring_fast_ms, speed);
}

/** Starts a ring at the strip center, replacing the oldest slot when all four are in use. */
static void music_start_ring(pd_fx_music_state_t *st, pd_rgb_t color, uint8_t level, uint32_t now_ms)
{
    /* The slot that this ring overwrites; its index cycles through the four slots. */
    pd_fx_music_ring_t *ring = &st->rings[st->ring_next];

    ring->birth_ms = now_ms;
    ring->color = color;
    ring->level = level < k_music_ring_min_level ? k_music_ring_min_level : level;
    ring->active = true;
    st->ring_next = (uint8_t)((st->ring_next + 1u) % k_music_ring_count);
}

/** Draws the rings effect: symmetric rings that move from the center to both ends. */
static void music_render_rings(pd_fx_frame_t *out, const pd_music_t *m, const pd_fx_music_state_t *st,
                               pd_rgb_t base, uint32_t now_ms)
{
    /* The distance from the center to an end. */
    size_t dmax = music_center_distance(out->count, 0u);
    /* The base glow of every unlit pixel. */
    pd_rgb_t glow = music_scale_color(base, k_music_glow);
    /* Travel time of a ring for the current speed. */
    uint32_t travel_ms = music_ring_travel_ms(m->speed);

    for (size_t d = 0; d <= dmax; d++) {
        /* The brightest ring color at this distance, starting from the glow floor. */
        pd_rgb_t color = glow;

        for (size_t k = 0; k < k_music_ring_count; k++) {
            /* The ring slot of this pass. */
            const pd_fx_music_ring_t *ring = &st->rings[k];
            /* Milliseconds since this ring left the center. */
            uint32_t elapsed;
            /* Ring center in 1/256 distance steps. */
            uint32_t pos_q8;
            /* The soft edge intensity of this ring at this distance. */
            uint8_t soft;
            /* The fade from full brightness at birth to the end brightness. */
            uint32_t fade;
            /* The combined ring factor, 0..255. */
            uint32_t factor;
            /* The ring color after its brightness is applied. */
            pd_rgb_t candidate;

            if (!ring->active) {
                continue;
            }
            elapsed = now_ms - ring->birth_ms;
            /* A ring is invisible after its travel ends. */
            if (elapsed > travel_ms) {
                continue;
            }
            pos_q8 = (elapsed * dmax * 256u) / travel_ms;
            soft = music_ring_soft((int32_t)(d * 256u) - (int32_t)pos_q8);
            if (soft == 0u) {
                continue;
            }
            fade = 255u - (elapsed * (255u - k_music_ring_end_alpha)) / travel_ms;
            factor = ((uint32_t)soft * fade + 127u) / 255u;
            /* The ring brightness at birth folds into the factor. */
            factor = (factor * ring->level + 127u) / 255u;
            candidate = music_scale_color(ring->color, (uint8_t)factor);
            /* Keep the brighter of the overlapping rings. */
            if (music_max_channel(candidate) > music_max_channel(color)) {
                color = candidate;
            }
        }
        /* Write the same color on both sides of the center. */
        put_sym(out, d, color);
    }
}

/** Returns the flow push rate in pixels per second for a music speed 1..100. */
static uint32_t music_flow_rate(uint8_t speed)
{
    return speed_lerp(k_music_flow_rate_slow, k_music_flow_rate_fast, speed);
}

/** Draws the flow effect: loudness history that scrolls outward from the center. */
static void music_render_flow(pd_fx_frame_t *out, const pd_music_t *m, pd_fx_music_state_t *st,
                              pd_rgb_t base, uint32_t dt, uint8_t current)
{
    /* The distance from the center to an end. */
    size_t dmax = music_center_distance(out->count, 0u);
    /* Number of distance entries that the history uses. */
    size_t hist_len = dmax + 1u;
    /* Push rate of the current speed, in pixels per second. */
    uint32_t rate = music_flow_rate(m->speed);
    /* The base glow of an empty pixel. */
    pd_rgb_t glow = music_scale_color(base, k_music_glow);
    /* The hue and saturation of the base color. */
    uint8_t base_hue = music_color_hue(base);
    uint8_t base_max = music_max_channel(base);
    uint8_t base_min = music_min_channel(base);
    uint8_t sat = base_max == 0u
                      ? 0u
                      : (uint8_t)(((uint32_t)(base_max - base_min) * 255u + base_max / 2u) / base_max);
    /* The loudness value that already shows the glow floor. */
    uint8_t floor = (uint8_t)(((uint32_t)base_max * k_music_glow + 127u) / 255u);

    if (dt > 0u) {
        /* The push accumulator plus this frame's share of pushes. */
        uint32_t accum = (uint32_t)st->flow_accum + dt * rate;
        /* The number of whole pushes that this frame earns. */
        uint32_t pushes = accum / 1000u;

        st->flow_accum = (uint16_t)(accum % 1000u);
        if (pushes > hist_len) {
            pushes = hist_len;
        }
        if (pushes > 0u) {
            /* Older entries move outward by one distance step per push. */
            if (pushes < hist_len) {
                memmove(&st->flow_hist[pushes], &st->flow_hist[0],
                        (hist_len - pushes) * sizeof(st->flow_hist[0]));
            }
            memset(&st->flow_hist[0], current, pushes);
        }
    }
    /* The center pixel always shows the current loudness. */
    st->flow_hist[0] = current;

    for (size_t d = 0; d <= dmax; d++) {
        /* The stored loudness at this distance. */
        uint8_t loud = st->flow_hist[d];
        /* The output color of this distance. */
        pd_rgb_t color;

        if (loud == 0u) {
            color = glow;
        } else {
            /* The value follows loudness, with the base glow as the floor. */
            uint8_t value = loud < floor ? floor : loud;
            /* The hue moves by up to the full flow spread as loudness rises. */
            uint8_t hue = (uint8_t)(base_hue + ((uint32_t)loud * k_music_flow_spread) / 255u);
            /* The wheel color at the moved hue. */
            pd_rgb_t wheel = hue_rgb(hue);

            color.r = music_tint(value, sat, wheel.r);
            color.g = music_tint(value, sat, wheel.g);
            color.b = music_tint(value, sat, wheel.b);
        }
        /* Write the same color on both sides of the center. */
        put_sym(out, d, color);
    }
}

/** Advances the xorshift32 generator and returns its new value. */
static uint32_t music_random(pd_fx_music_state_t *st)
{
    /* The generator state after the three shifts and XORs. */
    uint32_t x = st->rng;

    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    st->rng = x;
    return x;
}

/** Spawns one spark at a random position with a random hue offset. */
static void music_spawn_spark(pd_fx_music_state_t *st, size_t count)
{
    /* Random values for the position and the hue offset. */
    uint32_t pos_rand = music_random(st);
    uint32_t hue_rand = music_random(st);
    /* The pixel that this spark lights. */
    size_t pos = (size_t)(pos_rand % count);
    /* The hue offset in the documented range. */
    int8_t hue = (int8_t)((hue_rand % (2u * k_music_spark_hue_range + 1u)) - k_music_spark_hue_range);

    st->spark_level[pos] = 255u;
    st->spark_hue[pos] = hue;
}

/** Fades every spark pixel by one release interval of dt_ms. */
static void music_fade_sparks(pd_fx_music_state_t *st, size_t count, uint32_t dt, uint32_t fall_ms)
{
    /* The 8-bit fade step of this frame, rounded up so a spark always moves. */
    uint32_t step = dt == 0u ? 0u : (255u * dt + fall_ms - 1u) / fall_ms;

    if (step == 0u) {
        return;
    }
    for (size_t i = 0; i < count; i++) {
        st->spark_level[i] = st->spark_level[i] <= step ? 0u : (uint8_t)(st->spark_level[i] - step);
    }
}

/** Draws the spark effect: fading random sparks over the base glow. */
static void music_render_spark(pd_fx_frame_t *out, const pd_fx_music_state_t *st, pd_rgb_t base)
{
    /* The base glow of an empty pixel. */
    pd_rgb_t glow = music_scale_color(base, k_music_glow);

    for (size_t i = 0; i < out->count; i++) {
        if (st->spark_level[i] == 0u) {
            out->px[i] = glow;
        } else {
            /* The spark color at its stored hue offset and brightness. */
            pd_rgb_t color = music_scale_color(
                music_hue_shift(base, (uint8_t)st->spark_hue[i]), st->spark_level[i]);

            /* The glow floor wins when the fading spark is dimmer. */
            out->px[i] = music_max_channel(color) < music_max_channel(glow) ? glow : color;
        }
    }
}

/** Renders one music frame from the sound level and the beat sequence. */
void pd_fx_music(pd_fx_frame_t *out, size_t count, const pd_music_t *m, const pd_audio_level_t *in,
                 uint32_t now_ms, pd_fx_music_state_t *st)
{
    /* The clamped pixel count of the frame. */
    size_t n = clamp_count(count);
    /* Milliseconds since the previous frame, zero on the first frame. */
    uint32_t dt;
    /* Release time from full to zero for the profile speed. */
    uint32_t fall_ms;
    /* The sound level after the sensitivity gain, 0..255. */
    uint8_t target;
    /* The envelope as an 8-bit level. */
    uint8_t level;
    /* The base color after the palette. */
    pd_rgb_t base;
    /* True when the beat sequence moved since the previous frame. */
    bool new_beat;

    if (out == NULL) {
        return;
    }
    out->count = n;
    if (n == 0) {
        return;
    }
    if (m == NULL || st == NULL) {
        memset(out->px, 0, n * sizeof(out->px[0]));
        return;
    }

    dt = st->primed ? (uint32_t)(now_ms - st->last_ms) : 0u;
    fall_ms = music_release_ms(m->speed);
    /* The first frame adopts the current beat sequence, so no stale beat fires. */
    if (!st->primed) {
        st->beat_seq = in != NULL ? in->beat_seq : 0u;
        /* A zero generator would never advance, so the spark effect starts from a fixed seed. */
        if (st->rng == 0u) {
            st->rng = k_music_spark_seed;
        }
    }

    /* Without capture there is no envelope: the bar shows only the base glow. */
    if (in == NULL || !in->live) {
        st->env_q8 = 0u;
        st->flash_q8 = 0u;
        st->peak_q8 = 0u;
        st->peak_hold_ms = 0u;
        st->flow_accum = 0u;
        st->primed = true;
        st->last_ms = now_ms;
        if (in != NULL) {
            st->beat_seq = in->beat_seq;
        }
        /* The spark and flow buffers restart clean so old pixels cannot return with the sound. */
        memset(st->spark_level, 0, sizeof(st->spark_level));
        memset(st->flow_hist, 0, sizeof(st->flow_hist));
        /* The rainbow palette keeps its slow drift, but no beat can step it without capture. */
        st->hue_offset = music_palette_offset(m, st, now_ms);
        base = music_hue_shift(m->color, st->hue_offset);
        fill_color(out, music_scale_color(base, k_music_glow));
        return;
    }

    target = music_level(in->level, m->sensitivity);
    /* Attack is immediate; a lower target releases at the speed of the profile. */
    if (!st->primed || (uint32_t)target * 256u >= st->env_q8) {
        st->env_q8 = (uint16_t)((uint32_t)target * 256u);
    } else if (dt > 0u) {
        st->env_q8 = music_release_q8(st->env_q8, dt, fall_ms);
        if (st->env_q8 < (uint16_t)((uint32_t)target * 256u)) {
            st->env_q8 = (uint16_t)((uint32_t)target * 256u);
        }
    }
    level = (uint8_t)(st->env_q8 >> 8);

    /* A new beat steps the palette and can start an effect event. */
    new_beat = in->beat_seq != st->beat_seq;
    if (new_beat) {
        st->palette_beats = (uint16_t)(st->palette_beats + 1u);
    }
    st->hue_offset = music_palette_offset(m, st, now_ms);
    base = music_hue_shift(m->color, st->hue_offset);

    /* The peak mark tracks the highest level, holds about half a second, then falls. */
    if (m->fx == PD_MFX_LEVEL || m->fx == PD_MFX_BLOOM) {
        if (st->env_q8 >= st->peak_q8) {
            st->peak_q8 = st->env_q8;
            st->peak_hold_ms = (uint16_t)k_music_peak_hold_ms;
        } else if ((uint32_t)st->peak_hold_ms > dt) {
            st->peak_hold_ms = (uint16_t)(st->peak_hold_ms - dt);
        } else {
            /* Time past the end of the hold that the peak falls this frame. */
            uint32_t rest = dt - st->peak_hold_ms;

            st->peak_hold_ms = 0u;
            st->peak_q8 = music_release_q8(st->peak_q8, rest, fall_ms);
            if (st->peak_q8 < st->env_q8) {
                st->peak_q8 = st->env_q8;
            }
        }
    } else {
        st->peak_q8 = 0u;
        st->peak_hold_ms = 0u;
    }

    /* A new beat starts a full flash; otherwise the flash fades with the release speed. */
    if (m->fx == PD_MFX_BEAT) {
        if (new_beat) {
            st->flash_q8 = (uint16_t)k_music_full_q8;
        } else if (dt > 0u) {
            st->flash_q8 = music_release_q8(st->flash_q8, dt, fall_ms);
        }
    } else {
        st->flash_q8 = 0u;
    }

    st->beat_seq = in->beat_seq;
    st->primed = true;
    st->last_ms = now_ms;

    switch (m->fx) {
    case PD_MFX_LEVEL:
        music_render_level(out, base, st);
        break;
    case PD_MFX_BEAT: {
        /* The flash and the sustained level both drive the bar; the higher one wins. */
        uint8_t flash = (uint8_t)(st->flash_q8 >> 8);
        uint8_t lit = flash > level ? flash : level;

        if (lit < k_music_glow) {
            fill_color(out, music_scale_color(base, k_music_glow));
        } else {
            fill_color(out, music_scale_color(base, lit));
        }
        break;
    }
    case PD_MFX_BLOOM:
        music_render_bloom(out, st, base);
        break;
    case PD_MFX_RINGS:
        /* Each new beat sends a ring from the center. */
        if (new_beat) {
            music_start_ring(st, base, level, now_ms);
        }
        music_render_rings(out, m, st, base, now_ms);
        break;
    case PD_MFX_FLOW:
        music_render_flow(out, m, st, base, dt, level);
        break;
    case PD_MFX_SPARK: {
        /* The number of sparks that this frame's loudness adds, 0..3. */
        uint8_t spawn = (uint8_t)(level / k_music_spark_per_level);

        if (st->rng == 0u) {
            st->rng = k_music_spark_seed;
        }
        music_fade_sparks(st, n, dt, fall_ms);
        for (uint8_t k = 0; k < spawn; k++) {
            music_spawn_spark(st, n);
        }
        /* A new beat adds a fixed burst on top of the loudness sparks. */
        if (new_beat) {
            for (uint8_t k = 0; k < k_music_spark_beat_count; k++) {
                music_spawn_spark(st, n);
            }
        }
        music_render_spark(out, st, base);
        break;
    }
    case PD_MFX_PULSE:
    default: {
        /* The pulse scales the whole bar by the envelope, with the base glow as the minimum. */
        uint8_t lit = level < k_music_glow ? k_music_glow : level;

        fill_color(out, music_scale_color(base, lit));
        break;
    }
    }
}

/** Blends two frames with a weight of 0..255. */
void pd_fx_crossfade(pd_fx_frame_t *out, const pd_fx_frame_t *a, const pd_fx_frame_t *b, uint8_t t)
{
    /* The pixel count both frames share. */
    size_t n;
    /* The weight of the old frame, 0..255. */
    uint32_t inv;

    if (out == NULL || a == NULL || b == NULL) {
        if (out != NULL) {
            out->count = 0;
        }
        return;
    }
    n = clamp_count(a->count < b->count ? a->count : b->count);
    out->count = n;
    inv = 255u - t;
    /* The index walks the valid pixels. */
    for (size_t i = 0; i < n; i++) {
        out->px[i].r = (uint8_t)(((uint32_t)a->px[i].r * inv + (uint32_t)b->px[i].r * t + 127u) / 255u);
        out->px[i].g = (uint8_t)(((uint32_t)a->px[i].g * inv + (uint32_t)b->px[i].g * t + 127u) / 255u);
        out->px[i].b = (uint8_t)(((uint32_t)a->px[i].b * inv + (uint32_t)b->px[i].b * t + 127u) / 255u);
    }
}

/** Returns the gamma 2.2 table value of one channel. */
uint8_t pd_fx_gamma(uint8_t value)
{
    return k_gamma[value];
}

/** Scales every frame down by one common factor to an estimated current budget. */
void pd_fx_limit_many(pd_fx_frame_t *const frames[], size_t count, uint16_t budget_ma)
{
    /* Sum of every channel value of every frame, the basis of the current estimate. */
    uint32_t units = 0;
    /* Highest channel sum that fits the budget: 20 mA per 255 units in each channel. */
    uint32_t limit_units = ((uint32_t)budget_ma * 255u) / 20u;

    if (frames == NULL || count == 0) {
        return;
    }
    /* The outer index walks the frames, the inner index the valid pixels of one frame. */
    for (size_t f = 0; f < count; f++) {
        const pd_fx_frame_t *frame = frames[f]; /* Frame of this iteration, NULL when skipped. */
        if (frame == NULL) {
            continue;
        }
        for (size_t i = 0; i < frame->count && i < PD_LED_MAX; i++) {
            units += (uint32_t)frame->px[i].r + frame->px[i].g + frame->px[i].b;
        }
    }
    if (units == 0 || units <= limit_units) {
        return;
    }
    /* Scale every channel of every frame by the same factor so the colors stay the same. */
    for (size_t f = 0; f < count; f++) {
        pd_fx_frame_t *frame = frames[f]; /* Frame of this iteration, NULL when skipped. */
        if (frame == NULL) {
            continue;
        }
        for (size_t i = 0; i < frame->count && i < PD_LED_MAX; i++) {
            frame->px[i].r = (uint8_t)(((uint32_t)frame->px[i].r * limit_units) / units);
            frame->px[i].g = (uint8_t)(((uint32_t)frame->px[i].g * limit_units) / units);
            frame->px[i].b = (uint8_t)(((uint32_t)frame->px[i].b * limit_units) / units);
        }
    }
}

/** Scales a frame down to an estimated current budget. */
void pd_fx_limit(pd_fx_frame_t *out, uint16_t budget_ma)
{
    /* The one frame of this call, NULL when out is NULL. */
    pd_fx_frame_t *frames[1] = {out};

    pd_fx_limit_many(frames, 1, budget_ma);
}
