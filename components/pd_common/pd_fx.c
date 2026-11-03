/**
 * Implementation of the pure effect engine. See pd_fx.h and docs/DESIGN.md section 7.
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
 * The last table entry is 255, so the search always ends.
 */
static uint8_t inv_gamma(uint8_t lin)
{
    /* The command value walks up from black until the gamma stage reaches the wanted light. */
    uint8_t cmd = 0;

    while (k_gamma[cmd] < lin) {
        cmd++;
    }
    return cmd;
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

/** Cold point of the temperature scale: 40 deg C shows pure blue. */
static const float k_temp_cold = 40.0f;

/** Hot point of the temperature scale: 300 deg C and above shows pure red. */
static const float k_temp_hot = 300.0f;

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

/** Returns the color of a temperature: blue at 40 deg C, red at 300 deg C, through the wheel. */
static pd_rgb_t temp_color(float temp)
{
    /* Position on the scale, 0 at the cold point and 1 at the hot point. */
    float k = (temp - k_temp_cold) / (k_temp_hot - k_temp_cold);

    /* NaN and values below the cold point both give 0. */
    if (!(k > 0.0f)) {
        k = 0.0f;
    }
    if (k > 1.0f) {
        k = 1.0f;
    }
    return hue_rgb((uint8_t)((float)k_hue_blue * (1.0f - k) + 0.5f));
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
    case PD_FX_CYLON:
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

/** Renders a progress bar with full pixels, one boundary pixel, and the rest color. */
void pd_fx_fill(pd_fx_frame_t *out, size_t count, pd_rgb_t color, pd_rgb_t rest, int progress)
{
    /* The clamped pixel count. */
    size_t n = clamp_count(count);
    /* The clamped progress, with -1 kept for an unknown value. */
    int p = progress;

    if (out == NULL) {
        return;
    }
    out->count = n;
    if (n == 0) {
        return;
    }
    if (p < 0) {
        /* Unknown progress shows the plain color, the same as the static effect. */
        fill_color(out, color);
        return;
    }
    if (p > 100) {
        p = 100;
    }

    /* Lit length in 1/256 pixel units, so the boundary fraction stays exact. */
    uint32_t lit_q8 = ((uint32_t)n * (uint32_t)p * 256u) / 100u;
    /* Number of fully lit pixels. */
    size_t full = lit_q8 >> 8;
    /* Lit fraction of the boundary pixel, 0..255. */
    uint8_t frac = (uint8_t)(lit_q8 & 0xFFu);

    /* Paint the fully lit part with the main color. */
    for (size_t i = 0; i < full; i++) {
        out->px[i] = color;
    }
    if (full < n) {
        /* The boundary pixel blends the main color with the rest color by the fraction. */
        out->px[full] = blend_q8(color, rest, frac);
        /* Everything above the boundary uses the rest color. */
        for (size_t i = full + 1; i < n; i++) {
            out->px[i] = rest;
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

    /* A fill profile draws a progress bar, except for the temperature effects, which ignore fill. */
    if (profile->fill && params->progress >= 0 && profile->fx != PD_FX_TEMPERATURE &&
        profile->fx != PD_FX_THERMOMETER) {
        pd_fx_fill(out, n, profile->color, profile->rest, params->progress);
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
            /* The phase offset of this pixel spreads one wave over the bar. */
            uint8_t offset = (uint8_t)(phase + ((uint32_t)i * 256u) / n);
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
            /* The hue offset of this pixel spreads one full wheel over the bar. */
            uint8_t hue = (uint8_t)(phase + ((uint32_t)i * 256u) / n);
            out->px[i] = hue_rgb(hue);
        }
        break;
    }
    case PD_FX_TEMPERATURE:
        fill_color(out, isnan(params->nozzle) ? profile->color : temp_color(params->nozzle));
        break;
    case PD_FX_THERMOMETER: {
        /* Top of the scale: the nozzle target when it is useful, otherwise the hot point. */
        float top;
        /* Filled fraction of the bar, 0 at the cold point and 1 at the top. */
        float frac;
        /* Lit length in 1/256 pixel units, so the boundary fraction stays exact. */
        uint32_t lit_q8;
        /* Number of fully lit pixels. */
        size_t full;
        /* Lit fraction of the boundary pixel, 0..255. */
        uint8_t bfrac;

        if (isnan(params->nozzle)) {
            fill_color(out, profile->color);
            break;
        }
        top = (!isnan(params->nozzle_target) && params->nozzle_target > k_temp_cold) ? params->nozzle_target
                                                                                    : k_temp_hot;
        frac = (params->nozzle - k_temp_cold) / (top - k_temp_cold);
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
        full = lit_q8 >> 8;
        bfrac = (uint8_t)(lit_q8 & 0xFFu);
        /* Each lit pixel below the boundary shows the temperature it stands for. */
        for (size_t i = 0; i < full; i++) {
            out->px[i] = temp_color(k_temp_cold + ((float)i + 0.5f) / (float)n * (top - k_temp_cold));
        }
        if (full < n) {
            /* The boundary pixel blends its own temperature color with the rest color. */
            out->px[full] = blend_q8(
                temp_color(k_temp_cold + ((float)full + 0.5f) / (float)n * (top - k_temp_cold)), profile->rest,
                bfrac);
            /* Everything above the boundary uses the rest color. */
            for (size_t i = full + 1; i < n; i++) {
                out->px[i] = profile->rest;
            }
        }
        break;
    }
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
    default:
        /* An out-of-range effect value falls back to the plain color. */
        fill_color(out, profile->color);
        break;
    }
}

/** Release time from full to zero at music speed 1, in milliseconds. */
static const uint32_t k_music_release_slow_ms = 1500u;

/** Release time from full to zero at music speed 100, in milliseconds. */
static const uint32_t k_music_release_fast_ms = 80u;

/** Full-scale value of the 8-bit envelope in 1/256 steps. */
static const uint32_t k_music_full_q8 = 255u * 256u;

/** Hold time of the peak pixel of the level effect, in milliseconds. */
static const uint32_t k_music_peak_hold_ms = 500u;

/** Hue distance between two beat flashes on the 256-step wheel. */
static const uint8_t k_music_hue_step = 40u;

/**
 * Intensity of the base glow before gamma, 20 percent of full scale. After gamma 2.2 this is about
 * 3 percent light, so the glow stays visible at 50 percent master brightness.
 */
static const uint8_t k_music_glow = 51u;

/** Returns the release time in milliseconds from full to zero for a music speed 1..100. */
static uint32_t music_release_ms(uint8_t speed)
{
    /* The speed clamped to the documented range. */
    uint32_t s = speed < 1u ? 1u : (speed > 100u ? 100u : speed);

    /* The fall time falls in a straight line from 1.5 s at speed 1 to 80 ms at speed 100. */
    return k_music_release_slow_ms -
           ((k_music_release_slow_ms - k_music_release_fast_ms) * (s - 1u)) / 99u;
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

/** Draws the level effect: lit pixels from the start, a boundary pixel, a peak pixel, and the glow. */
static void music_render_level(pd_fx_frame_t *out, const pd_music_t *m, const pd_fx_music_state_t *st)
{
    /* The base glow of every unlit pixel. */
    pd_rgb_t glow = music_scale_color(m->color, k_music_glow);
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
        out->px[i] = m->color;
    }
    if (full < out->count && frac > 0u) {
        /* The boundary pixel blends the main colour with the glow. */
        out->px[full] = blend_q8(m->color, glow, frac);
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
        out->px[idx] = m->color;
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
    /* The first frame adopts the current beat sequence, so no stale beat flashes. */
    if (!st->primed) {
        st->beat_seq = in != NULL ? in->beat_seq : 0u;
    }

    /* Without capture there is no envelope: the bar shows only the base glow. */
    if (in == NULL || !in->live) {
        st->env_q8 = 0u;
        st->flash_q8 = 0u;
        st->peak_q8 = 0u;
        st->peak_hold_ms = 0u;
        st->primed = true;
        st->last_ms = now_ms;
        if (in != NULL) {
            st->beat_seq = in->beat_seq;
        }
        fill_color(out, music_scale_color(m->color, k_music_glow));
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

    /* The peak mark tracks the highest level, holds about half a second, then falls. */
    if (m->fx == PD_MFX_LEVEL) {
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

    /* A new beat starts a full flash and moves the hue by one step from the profile colour. */
    if (m->fx == PD_MFX_BEAT) {
        if (in->beat_seq != st->beat_seq) {
            if (st->beat_seen) {
                st->hue_offset = (uint8_t)(st->hue_offset + k_music_hue_step);
            } else {
                st->hue_offset = 0u;
                st->beat_seen = true;
            }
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
        music_render_level(out, m, st);
        break;
    case PD_MFX_BEAT: {
        /* The flash and the sustained level both drive the bar; the higher one wins. */
        uint8_t flash = (uint8_t)(st->flash_q8 >> 8);
        uint8_t env = (uint8_t)(st->env_q8 >> 8);
        uint8_t lit = flash > env ? flash : env;
        /* The flash uses the stepped hue; without a flash the bar shows the profile colour. */
        pd_rgb_t color = flash > 0u ? music_hue_shift(m->color, st->hue_offset) : m->color;

        if (lit < k_music_glow) {
            fill_color(out, music_scale_color(m->color, k_music_glow));
        } else {
            fill_color(out, music_scale_color(color, lit));
        }
        break;
    }
    case PD_MFX_PULSE:
    default: {
        /* The pulse scales the whole bar by the envelope, with the base glow as the minimum. */
        uint8_t env = (uint8_t)(st->env_q8 >> 8);
        uint8_t lit = env < k_music_glow ? k_music_glow : env;

        fill_color(out, music_scale_color(m->color, lit));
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

/** Scales a frame down to an estimated current budget. */
void pd_fx_limit(pd_fx_frame_t *out, uint16_t budget_ma)
{
    /* Sum of every channel value of the frame, the basis of the current estimate. */
    uint32_t units = 0;
    /* Highest channel sum that fits the budget: 20 mA per 255 units in each channel. */
    uint32_t limit_units;

    if (out == NULL) {
        return;
    }
    /* The index walks the valid pixels. */
    for (size_t i = 0; i < out->count && i < PD_LED_MAX; i++) {
        units += (uint32_t)out->px[i].r + out->px[i].g + out->px[i].b;
    }
    limit_units = ((uint32_t)budget_ma * 255u) / 20u;
    if (units == 0 || units <= limit_units) {
        return;
    }
    /* Scale every channel by the same factor so the color stays the same. */
    for (size_t i = 0; i < out->count && i < PD_LED_MAX; i++) {
        out->px[i].r = (uint8_t)(((uint32_t)out->px[i].r * limit_units) / units);
        out->px[i].g = (uint8_t)(((uint32_t)out->px[i].g * limit_units) / units);
        out->px[i].b = (uint8_t)(((uint32_t)out->px[i].b * limit_units) / units);
    }
}
