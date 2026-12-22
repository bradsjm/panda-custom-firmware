/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for the pure effect engine (main/pd_fx.c).
 *
 * Contract: pd_fx turns one profile and its inputs into an RGB frame as docs/API.md states in the
 * profile `effect` row and the effect paragraphs below it. This file protects:
 * - the speed curve, the gamma table, the progress fill, the current limit, and the crossfade;
 * - the timed effects: static, breathing, strobe (at most 3 Hz), wave, marquee, color_cycle, rainbow,
 *   and the animation clock that keeps the cycle position across a speed change;
 * - temperature and thermometer: each reads its own source (nozzle cold point 40 deg C and fallback top
 *   300; bed cold point 25 and fallback top 120), the top is the target when it is above the cold point
 *   or else the fallback, the lit fraction is clamp((actual - cold) / (top - cold), 0, 1), a known
 *   temperature lights at least one LED, the boundary pixel blends toward `rest`, the lit part shows the
 *   blue-to-red position gradient, it always waves at the profile speed with a 25 percent floor, an
 *   unknown actual temperature shows the profile color, and both effects ignore `fill`;
 * - cylon, chase, twin_chase, and rainbow_chase: the head path, the tail length max(2, n / 3), the level
 *   through inv_gamma, the second head half a ring away, and the shared hue of rainbow_chase;
 * - theme effects (lagoon, sunset, arcade, prism): fixed palettes, explicit ring flag and state, idle
 *   ambient, preparing orbit, printing gradient with stable progress edge and track, paused amber with
 *   progress, finished one-shot green, error pulsing red, manual/no-state printing look with whole
 *   gradient, speed-scaled animation time, and safe nonstandard counts;
 * - dual heat: bed blue on channel 0 and nozzle orange on channel 1 from 25 deg C, finite valid actual
 *   and target with bed target > 25 and nozzle target > 40, missing/off channels dark, center marker
 *   white only when both channels reach their targets, ring marker 0, even ring divider at n / 2, odd
 *   bar marker (n - 1) / 2, and two center bar markers for even counts;
 * - logo match_theme, sweep, and reveal: match_theme uses fixed theme palettes and state visuals,
 *   sweep and reveal scale the logo color directly with state dimming, and finished uses elapsed time;
 * - the music effects: the base glow, the envelope and sensitivity, the peak, the palette, bloom, rings,
 *   flow, and spark, with their documented beats;
 * - the strip capacity of 100 LEDs for an oversized count.
 *
 * Defect that makes it fail: a wrong formula for any of those effects, the temperature effects swapped or
 * reading the other heater, an off-by-one boundary, an unblended boundary, a missing wave or floor, a
 * tail of the wrong length, a per-pixel rainbow spread, a music beat that does not fire or fires twice,
 * a spark generator seeded from the clock, a clock that jumps on a speed change, a theme that ignores
 * the explicit ring flag or uses the wrong state, a wrong palette or progress mask, a dual-heat marker
 * or channel that lights without valid ready temperatures, or a logo effect that ignores the palette
 * or logo color contract.
 *
 * Why no stronger test covers it: test/host/light builds pd_fx.c inside pd_light.c, but it checks only the
 * plan choice, the pixel mapping, the gamma and brightness scaling, and the current budget, never a
 * rendered effect frame. No other host suite links pd_fx.c. The expected frames below are literal
 * vectors derived from the documented rules, so a matching change in the engine and in a copied formula
 * cannot hide.
 *
 * The tests use the C standard library only and print one line per case. The exit status is non-zero when
 * a case fails, so run.sh stops on the first failing run.
 */
#include <stdio.h>
#include <string.h>

#include <math.h>

#include "pd_fx.h"

static int g_failures;

static void check(int condition, const char *what, int line)
{
    if (!condition) {
        printf("FAIL line %d: %s\n", line, what);
        g_failures++;
    }
}

#define CHECK(cond) check((cond) != 0, #cond, __LINE__)

static int px_is(const pd_fx_frame_t *frame, size_t index, uint8_t r, uint8_t g, uint8_t b)
{
    return frame->px[index].r == r && frame->px[index].g == g && frame->px[index].b == b;
}

static pd_profile_t solid_profile(pd_fx_t fx, pd_rgb_t color, uint8_t speed)
{
    pd_profile_t profile;

    memset(&profile, 0, sizeof(profile));
    profile.fx = fx;
    profile.color = color;
    profile.brightness = 100;
    profile.speed = speed;
    profile.fill = false;
    profile.rest.r = 0;
    profile.rest.g = 0;
    profile.rest.b = 0;
    return profile;
}

/* Compares every pixel of a frame with a literal expected frame of count RGB triples. */
static void check_frame(const pd_fx_frame_t *frame, const uint8_t expect[][3], size_t count, int line)
{
    if (frame->count != count) {
        printf("FAIL line %d: count %zu, want %zu\n", line, frame->count, count);
        g_failures++;
        return;
    }
    for (size_t i = 0; i < count; i++) {
        if (frame->px[i].r != expect[i][0] || frame->px[i].g != expect[i][1] ||
            frame->px[i].b != expect[i][2]) {
            printf("FAIL line %d: pixel %zu is (%u,%u,%u), want (%u,%u,%u)\n", line, i, frame->px[i].r,
                   frame->px[i].g, frame->px[i].b, expect[i][0], expect[i][1], expect[i][2]);
            g_failures++;
            return;
        }
    }
}

#define CHECK_FRAME(frame, expect, count) check_frame((frame), (expect), (count), __LINE__)

/* Compares the largest channel of every pixel with a literal level vector. */
static void check_levels(const pd_fx_frame_t *frame, const uint8_t *expect, size_t count, int line)
{
    if (frame->count != count) {
        printf("FAIL line %d: count %zu, want %zu\n", line, frame->count, count);
        g_failures++;
        return;
    }
    for (size_t i = 0; i < count; i++) {
        uint8_t m = frame->px[i].r;

        if (frame->px[i].g > m) {
            m = frame->px[i].g;
        }
        if (frame->px[i].b > m) {
            m = frame->px[i].b;
        }
        if (m != expect[i]) {
            printf("FAIL line %d: pixel %zu level %u, want %u\n", line, i, m, expect[i]);
            g_failures++;
            return;
        }
    }
}

#define CHECK_LEVELS(frame, expect, count) check_levels((frame), (expect), (count), __LINE__)

/* Compares the red channel of every pixel with a literal vector. */
static void check_red(const pd_fx_frame_t *frame, const uint8_t *expect, size_t count, int line)
{
    if (frame->count != count) {
        printf("FAIL line %d: count %zu, want %zu\n", line, frame->count, count);
        g_failures++;
        return;
    }
    for (size_t i = 0; i < count; i++) {
        if (frame->px[i].r != expect[i]) {
            printf("FAIL line %d: pixel %zu red %u, want %u\n", line, i, frame->px[i].r, expect[i]);
            g_failures++;
            return;
        }
    }
}

#define CHECK_RED(frame, expect, count) check_red((frame), (expect), (count), __LINE__)

/* Compares two frames exactly. */
static int frame_equal(const pd_fx_frame_t *a, const pd_fx_frame_t *b)
{
    if (a->count != b->count) {
        return 0;
    }
    for (size_t i = 0; i < a->count; i++) {
        if (!px_is(a, i, b->px[i].r, b->px[i].g, b->px[i].b)) {
            return 0;
        }
    }
    return 1;
}

/* Builds parameters for a new-effect test with every field set explicitly. */
static pd_fx_params_t new_effect_params(size_t count, uint32_t time_ms, int progress, bool ring,
                                        pd_state_id_t state, pd_fx_t theme, uint32_t elapsed_ms)
{
    pd_fx_params_t in;

    memset(&in, 0, sizeof(in));
    in.count = count;
    in.time_ms = time_ms;
    in.progress = progress;
    in.nozzle = NAN;
    in.nozzle_target = NAN;
    in.bed = NAN;
    in.bed_target = NAN;
    in.ring = ring;
    in.state = state;
    in.theme = theme;
    in.elapsed_ms = elapsed_ms;
    return in;
}

/* Renders one four-pixel logo frame for the new logo effects. */
static void render_logo_frame(pd_fx_frame_t *out, pd_fx_t fx, pd_fx_t theme, pd_state_id_t state,
                              uint32_t time_ms, uint32_t elapsed_ms, pd_rgb_t color, uint8_t speed)
{
    pd_profile_t profile = solid_profile(fx, color, speed);
    pd_fx_params_t in = new_effect_params(4, time_ms, -1, false, state, theme, elapsed_ms);

    pd_fx_render(out, &profile, &in);
}

/* Counts rendered pixels above the (51,51,51) base glow of a white music profile. */
static size_t lit_above_glow(const pd_fx_frame_t *frame)
{
    size_t lit = 0;

    for (size_t i = 0; i < frame->count; i++) {
        lit += !px_is(frame, i, 51, 51, 51);
    }
    return lit;
}

/*
 * Literal expected vectors. Each is the documented effect rule evaluated for the stated inputs, not an
 * output of the engine: a defect in pd_fx does not move these numbers, so the test can see it.
 */
/* Literal bars for the temperature tests, color (10,20,30), rest (5,9,13), 25 pixels, speed 50. */
static const uint8_t k_half_100[25][3] = {
    {   0,   9, 131 }, {   0,  36, 154 }, {   0,  70, 177 }, {   0, 112, 200 }, {   0, 158, 219 }, {   0, 210, 237 },
    {   0, 248, 236 }, {   0, 254, 200 }, {   0, 254, 165 }, {   0, 247, 120 }, {   0, 236,  77 }, {   0, 219,  35 },
    {   2, 104,   6 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 },
    {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 },
    {   5,   9,  13 },
};

static const uint8_t k_temp_60_100[25][3] = {
    {   0,   9, 131 }, {   0,  36, 154 }, {   1,  56, 140 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 },
    {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 },
    {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 },
    {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 },
    {   5,   9,  13 },
};

static const uint8_t k_thermo_40_100[25][3] = {
    {   0,   9, 131 }, {   0,  36, 154 }, {   0,  70, 177 }, {   0, 112, 200 }, {   0, 158, 219 }, {   5,   9,  13 },
    {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 },
    {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 },
    {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 },
    {   5,   9,  13 },
};

static const uint8_t k_unknown_0[25][3] = {
    {   6,  12,  19 }, {   7,  14,  21 }, {   8,  16,  24 }, {   9,  17,  26 }, {   9,  19,  28 }, {  10,  20,  29 },
    {  10,  20,  30 }, {  10,  20,  30 }, {  10,  19,  29 }, {   9,  18,  27 }, {   8,  17,  25 }, {   8,  15,  23 },
    {   7,  14,  20 }, {   6,  12,  17 }, {   5,  10,  15 }, {   4,   8,  12 }, {   3,   7,  10 }, {   3,   6,   8 },
    {   3,   5,   8 }, {   3,   5,   8 }, {   3,   5,   8 }, {   3,   6,   9 }, {   4,   7,  11 }, {   4,   9,  13 },
    {   5,  10,  16 },
};

static const uint8_t k_fallback_half_100[25][3] = {
    {   0,   9, 131 }, {   0,  36, 154 }, {   0,  70, 177 }, {   0, 112, 200 }, {   0, 158, 219 }, {   0, 210, 237 },
    {   0, 248, 236 }, {   0, 254, 200 }, {   0, 254, 165 }, {   0, 247, 120 }, {   0, 236,  77 }, {   0, 219,  35 },
    {   2, 104,   6 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 },
    {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 },
    {   5,   9,  13 },
};

static const uint8_t k_full_321[25][3] = {
    {   0,   6,  79 }, {   0,  22,  95 }, {   0,  45, 114 }, {   0,  76, 136 }, {   0, 115, 159 }, {   0, 164, 185 },
    {   0, 206, 196 }, {   0, 225, 177 }, {   0, 240, 156 }, {   0, 251, 122 }, {   0, 255,  83 }, {   0, 253,  41 },
    {   0, 246,   0 }, {  38, 231,   0 }, {  70, 214,   0 }, {  95, 193,   0 }, { 112, 171,   0 }, { 115, 145,   0 },
    { 118, 123,   0 }, { 102,  90,   0 }, {  85,  61,   0 }, {  72,  40,   0 }, {  65,  25,   0 }, {  64,  15,   0 },
    {  68,   5,   0 },
};

static const uint8_t k_half_321[25][3] = {
    {   0,   6,  79 }, {   0,  22,  95 }, {   0,  45, 114 }, {   0,  76, 136 }, {   0, 115, 159 }, {   0, 164, 185 },
    {   0, 206, 196 }, {   0, 225, 177 }, {   0, 240, 156 }, {   0, 251, 122 }, {   0, 255,  83 }, {   0, 253,  41 },
    {   2, 127,   6 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 },
    {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 },
    {   5,   9,  13 },
};

static const uint8_t k_quarter_321[25][3] = {
    {   0,   6,  79 }, {   0,  22,  95 }, {   0,  45, 114 }, {   0,  76, 136 }, {   0, 115, 159 }, {   0, 164, 185 },
    {   3,  58,  58 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 },
    {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 },
    {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 },
    {   5,   9,  13 },
};

static const uint8_t k_cold_321[25][3] = {
    {   0,   6,  79 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 },
    {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 },
    {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 },
    {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 }, {   5,   9,  13 },
    {   5,   9,  13 },
};

static const uint8_t k_reached_700[25][3] = {
    {   0,   6,  79 }, {   0,  16,  69 }, {   0,  25,  64 }, {   0,  36,  64 }, {   0,  51,  71 }, {   0,  74,  84 },
    {   0, 100,  95 }, {   0, 120,  95 }, {   0, 143,  93 }, {   0, 168,  82 }, {   0, 191,  62 }, {   0, 212,  34 },
    {   0, 230,   0 }, {  40, 244,   0 }, {  83, 252,   0 }, { 125, 255,   0 }, { 164, 251,   0 }, { 191, 241,   0 },
    { 217, 227,   0 }, { 208, 184,   0 }, { 187, 134,   0 }, { 162,  90,   0 }, { 138,  54,   0 }, { 116,  27,   0 },
    {  96,   6,   0 },
};

/* Wave level (largest channel) of every pixel, for white: phase 0 and two later phases. */
static const uint8_t k_wave_levels_at_0[25] = {
    159, 182, 204, 223, 239, 250, 255, 253, 246, 233,
    216, 195, 173, 147, 125, 104,  87,  72,  65,  64,
     67,  78,  93, 112, 133,
};

static const uint8_t k_wave_levels_50_333[25] = {
     77,  91, 110, 131, 154, 180, 202, 222, 237, 249,
    254, 254, 247, 234, 218, 198, 175, 150, 127, 106,
     88,  74,  66,  64,  67,
};

static const uint8_t k_wave_levels_50_1111[25] = {
    187, 164, 141, 118,  99,  81,  70,  64,  64,  71,
     82,  99, 118, 143, 166, 189, 210, 230, 243, 252,
    255, 251, 242, 228, 210,
};

static const uint8_t k_wave_levels_20_333[25] = {
    118, 141, 164, 187, 208, 228, 242, 251, 255, 252,
    243, 230, 212, 189, 166, 143, 120,  99,  82,  71,
     64,  64,  70,  81,  96,
};

static const uint8_t k_wave_levels_100_333[25] = {
    241, 227, 208, 187, 164, 138, 116,  96,  81,  69,
     64,  64,  71,  84, 100, 120, 143, 168, 191, 212,
    230, 244, 252, 255, 251,
};

/* Temperature bar at target, speed 50, 0 ms. */
static const uint8_t k_wave_full_50_0[25][3] = {
    {   0,  11, 159 }, {   0,  43, 182 }, {   0,  81, 204 }, {   0, 125, 223 }, {   0, 172, 239 }, {   0, 222, 250 },
    {   0, 255, 243 }, {   0, 253, 199 }, {   0, 246, 160 }, {   0, 233, 113 }, {   0, 216,  70 }, {   0, 195,  31 },
    {   0, 173,   0 }, {  24, 147,   0 }, {  41, 125,   0 }, {  51, 104,   0 }, {  57,  87,   0 }, {  57,  72,   0 },
    {  62,  65,   0 }, {  64,  56,   0 }, {  67,  48,   0 }, {  78,  43,   0 }, {  93,  36,   0 }, { 112,  26,   0 },
    { 133,   9,   0 },
};

static const uint8_t k_wave_full_50_507[25][3] = {
    {   0,   5,  64 }, {   0,  16,  66 }, {   0,  30,  75 }, {   0,  49,  88 }, {   0,  76, 106 }, {   0, 114, 129 },
    {   0, 152, 145 }, {   0, 175, 138 }, {   0, 198, 129 }, {   0, 219, 106 }, {   0, 236,  77 }, {   0, 247,  40 },
    {   0, 254,   0 }, {  42, 254,   0 }, {  82, 248,   0 }, { 116, 237,   0 }, { 145, 222,   0 }, { 158, 200,   0 },
    { 169, 177,   0 }, { 154, 136,   0 }, { 131,  94,   0 }, { 108,  60,   0 }, {  90,  35,   0 }, {  76,  18,   0 },
    {  67,   4,   0 },
};

static const uint8_t k_wave_full_50_300[25][3] = {
    {   0,   6,  84 }, {   0,  24, 100 }, {   0,  48, 120 }, {   0,  80, 143 }, {   0, 120, 166 }, {   0, 169, 191 },
    {   0, 212, 202 }, {   0, 230, 181 }, {   0, 243, 158 }, {   0, 252, 123 }, {   0, 255,  83 }, {   0, 251,  40 },
    {   0, 242,   0 }, {  37, 227,   0 }, {  69, 208,   0 }, {  92, 187,   0 }, { 107, 164,   0 }, { 109, 138,   0 },
    { 111, 116,   0 }, {  96,  85,   0 }, {  81,  58,   0 }, {  69,  38,   0 }, {  64,  25,   0 }, {  64,  15,   0 },
    {  71,   5,   0 },
};

/* Temperature bar at target, speed 100, 0 ms. */
static const uint8_t k_wave_full_100_0[25][3] = {
    {   0,  11, 159 }, {   0,  43, 182 }, {   0,  81, 204 }, {   0, 125, 223 }, {   0, 172, 239 }, {   0, 222, 250 },
    {   0, 255, 243 }, {   0, 253, 199 }, {   0, 246, 160 }, {   0, 233, 113 }, {   0, 216,  70 }, {   0, 195,  31 },
    {   0, 173,   0 }, {  24, 147,   0 }, {  41, 125,   0 }, {  51, 104,   0 }, {  57,  87,   0 }, {  57,  72,   0 },
    {  62,  65,   0 }, {  64,  56,   0 }, {  67,  48,   0 }, {  78,  43,   0 }, {  93,  36,   0 }, { 112,  26,   0 },
    { 133,   9,   0 },
};

static const uint8_t k_wave_full_100_300[25][3] = {
    {   0,  15, 214 }, {   0,  45, 193 }, {   0,  68, 171 }, {   0,  82, 147 }, {   0,  90, 125 }, {   0,  90, 102 },
    {   0,  85,  81 }, {   0,  72,  57 }, {   0,  65,  42 }, {   0,  64,  31 }, {   0,  68,  22 }, {   0,  78,  13 },
    {   0,  93,   0 }, {  19, 114,   0 }, {  45, 136,   0 }, {  78, 159,   0 }, { 119, 182,   0 }, { 163, 206,   0 },
    { 215, 225,   0 }, { 240, 212,   0 }, { 250, 179,   0 }, { 255, 142,   0 }, { 253,  99,   0 }, { 246,  57,   0 },
    { 233,  16,   0 },
};

/* Unknown bar of color (200,100,50) at four phases. */
static const uint8_t k_unknown_color_0[25][3] = {
    { 125,  62,  31 }, { 143,  71,  36 }, { 160,  80,  40 }, { 175,  87,  44 }, { 187,  94,  47 }, { 196,  98,  49 },
    { 200, 100,  50 }, { 198,  99,  50 }, { 193,  96,  48 }, { 183,  91,  46 }, { 169,  85,  42 }, { 153,  76,  38 },
    { 136,  68,  34 }, { 115,  58,  29 }, {  98,  49,  25 }, {  82,  41,  20 }, {  68,  34,  17 }, {  56,  28,  14 },
    {  51,  25,  13 }, {  50,  25,  13 }, {  53,  26,  13 }, {  61,  31,  15 }, {  73,  36,  18 }, {  88,  44,  22 },
    { 104,  52,  26 },
};

static const uint8_t k_unknown_color_500[25][3] = {
    {  50,  25,  13 }, {  53,  26,  13 }, {  60,  30,  15 }, {  71,  35,  18 }, {  85,  42,  21 }, { 103,  51,  26 },
    { 121,  60,  30 }, { 139,  69,  35 }, { 157,  78,  39 }, { 174,  87,  44 }, { 186,  93,  46 }, { 195,  97,  49 },
    { 199, 100,  50 }, { 199, 100,  50 }, { 194,  97,  48 }, { 185,  93,  46 }, { 172,  86,  43 }, { 155,  78,  39 },
    { 137,  69,  34 }, { 119,  60,  30 }, { 101,  51,  25 }, {  83,  42,  21 }, {  69,  35,  17 }, {  59,  29,  15 },
    {  52,  26,  13 },
};

static const uint8_t k_unknown_color_1234[25][3] = {
    { 171,  85,  43 }, { 155,  78,  39 }, { 137,  69,  34 }, { 119,  60,  30 }, { 101,  51,  25 }, {  83,  42,  21 },
    {  69,  35,  17 }, {  59,  29,  15 }, {  52,  26,  13 }, {  50,  25,  13 }, {  53,  26,  13 }, {  60,  30,  15 },
    {  71,  35,  18 }, {  86,  43,  22 }, { 103,  51,  26 }, { 121,  60,  30 }, { 139,  69,  35 }, { 158,  79,  40 },
    { 174,  87,  44 }, { 186,  93,  46 }, { 195,  97,  49 }, { 199, 100,  50 }, { 199, 100,  50 }, { 194,  97,  48 },
    { 185,  93,  46 },
};

static const uint8_t k_unknown_color_1999[25][3] = {
    { 132,  66,  33 }, { 150,  75,  37 }, { 166,  83,  42 }, { 180,  90,  45 }, { 191,  95,  48 }, { 198,  99,  49 },
    { 200, 100,  50 }, { 197,  98,  49 }, { 190,  95,  47 }, { 178,  89,  45 }, { 163,  82,  41 }, { 147,  73,  37 },
    { 129,  64,  32 }, { 108,  54,  27 }, {  91,  45,  23 }, {  75,  38,  19 }, {  64,  32,  16 }, {  54,  27,  14 },
    {  50,  25,  13 }, {  50,  25,  13 }, {  56,  28,  14 }, {  66,  33,  16 }, {  78,  39,  20 }, {  94,  47,  24 },
    { 112,  56,  28 },
};

/* Half bar at 700 ms with fill=true and progress=47; both effects ignore fill. */
static const uint8_t k_half_700_fill[25][3] = {
    {   0,   6,  79 }, {   0,  16,  69 }, {   0,  25,  64 }, {   0,  36,  64 }, {   0,  51,  71 }, {   0,  74,  84 },
    {   0, 100,  95 }, {   0, 120,  95 }, {   0, 143,  93 }, {   0, 168,  82 }, {   0, 191,  62 }, {   0, 212,  34 },
    {   4, 119,   4 }, {   9,   9,   9 }, {   9,   9,   9 }, {   9,   9,   9 }, {   9,   9,   9 }, {   9,   9,   9 },
    {   9,   9,   9 }, {   9,   9,   9 }, {   9,   9,   9 }, {   9,   9,   9 }, {   9,   9,   9 }, {   9,   9,   9 },
    {   9,   9,   9 },
};

static const uint8_t k_unknown_700_fill[25][3] = {
    {  62,  31,  15 }, {  54,  27,  14 }, {  50,  25,  13 }, {  50,  25,  13 }, {  56,  28,  14 }, {  66,  33,  16 },
    {  78,  39,  20 }, {  94,  47,  24 }, { 112,  56,  28 }, { 132,  66,  33 }, { 150,  75,  37 }, { 166,  83,  42 },
    { 180,  90,  45 }, { 191,  96,  48 }, { 198,  99,  49 }, { 200, 100,  50 }, { 197,  98,  49 }, { 189,  95,  47 },
    { 178,  89,  45 }, { 163,  82,  41 }, { 147,  73,  37 }, { 127,  64,  32 }, { 108,  54,  27 }, {  91,  45,  23 },
    {  75,  38,  19 },
};

static const uint8_t k_twin[12][12] = {
    { 255,   0,   0, 136, 187, 224, 255,   0,   0, 136, 187, 224 },
    { 224, 255,   0,   0, 136, 187, 224, 255,   0,   0, 136, 187 },
    { 187, 224, 255,   0,   0, 136, 187, 224, 255,   0,   0, 136 },
    { 136, 187, 224, 255,   0,   0, 136, 187, 224, 255,   0,   0 },
    {   0, 136, 187, 224, 255,   0,   0, 136, 187, 224, 255,   0 },
    {   0,   0, 136, 187, 224, 255,   0,   0, 136, 187, 224, 255 },
    { 255,   0,   0, 136, 187, 224, 255,   0,   0, 136, 187, 224 },
    { 224, 255,   0,   0, 136, 187, 224, 255,   0,   0, 136, 187 },
    { 187, 224, 255,   0,   0, 136, 187, 224, 255,   0,   0, 136 },
    { 136, 187, 224, 255,   0,   0, 136, 187, 224, 255,   0,   0 },
    {   0, 136, 187, 224, 255,   0,   0, 136, 187, 224, 255,   0 },
    {   0,   0, 136, 187, 224, 255,   0,   0, 136, 187, 224, 255 },
};
/* Twin chase on 12 white pixels at speed 50: red value of every pixel at each exact head step. */

/* Chase on 12 red pixels at speed 50, 0 ms: the head at pixel 0 and its three tail pixels. */
static const uint8_t k_chase_head_0[12] = {
    255,   0,   0,   0,   0,   0,   0,   0,   0, 136,
    187, 224,
};

/* Rainbow chase on 12 pixels at speed 50, 507 ms: phase 64 colors the whole four-pixel trail (hue 64). */
static const uint8_t k_rainbow_chase_507[12][3] = {
    {  70, 136,   0 }, {  96, 187,   0 }, { 115, 224,   0 }, { 131, 255,   0 }, {   0,   0,   0 }, {   0,   0,   0 },
    {   0,   0,   0 }, {   0,   0,   0 }, {   0,   0,   0 }, {   0,   0,   0 }, {   0,   0,   0 }, {   0,   0,   0 },
};

/* Wave with fill at 253 ms and 47 percent: the done part waves, pixel 11 is the boundary, the rest is (1,2,3). */
static const uint8_t k_wave_fill_253[25][3] = {
    {  40,  40,  40 }, {  65,  65,  65 }, {  93,  93,  93 }, { 124, 124, 124 }, { 155, 155, 155 }, { 188, 188, 188 },
    { 213, 213, 213 }, { 234, 234, 234 }, { 248, 248, 248 }, { 255, 255, 255 }, { 253, 253, 253 }, { 183, 183, 183 },
    {   1,   2,   3 }, {   1,   2,   3 }, {   1,   2,   3 }, {   1,   2,   3 }, {   1,   2,   3 }, {   1,   2,   3 },
    {   1,   2,   3 }, {   1,   2,   3 }, {   1,   2,   3 }, {   1,   2,   3 }, {   1,   2,   3 }, {   1,   2,   3 },
    {   1,   2,   3 },
};

/* Rainbow on 16 pixels at 254 ms (phase 32): the phase 0 pattern moved two pixels toward the last pixel. */
static const uint8_t k_rainbow_16_254[16][3] = {
    { 255,   0, 202 }, { 255,   0, 107 }, { 255,   0,   0 }, { 255,  94,   0 }, { 255, 189,   0 }, { 226, 255,   0 },
    { 131, 255,   0 }, {  36, 255,   0 }, {   0, 255,  59 }, {   0, 255, 154 }, {   0, 255, 249 }, {   0, 167, 255 },
    {   0,  72, 255 }, {  23,   0, 255 }, { 118,   0, 255 }, { 213,   0, 255 },
};

/* Wave at speed 80 and animation time 192 ms: the clock aligns 1000 ms at speed 20 to 1033 ms at speed 80. */
static const uint8_t k_clock_wave_80_1033[25][3] = {
    {   2,   2,   2 }, {  12,  12,  12 }, {  29,  29,  29 }, {  52,  52,  52 }, {  79,  79,  79 }, { 112, 112, 112 },
    { 143, 143, 143 }, { 173, 173, 173 }, { 201, 201, 201 }, { 226, 226, 226 }, { 243, 243, 243 }, { 253, 253, 253 },
    { 255, 255, 255 }, { 249, 249, 249 }, { 235, 235, 235 }, { 215, 215, 215 }, { 190, 190, 190 }, { 158, 158, 158 },
    { 128, 128, 128 }, {  97,  97,  97 }, {  67,  67,  67 }, {  40,  40,  40 }, {  20,  20,  20 }, {   6,   6,   6 },
    {   0,   0,   0 },
};

/* Rings after five beats 100 ms apart at speed 1, rendered at 420 ms: the oldest ring is gone. */
static const uint8_t k_rings_5beats_420[25][3] = {
    {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 }, { 124, 124, 124 },
    { 176, 176, 176 }, { 142, 142, 142 }, { 202, 202, 202 }, { 159, 159, 159 }, { 227, 227, 227 }, { 178, 178, 178 },
    { 253, 253, 253 }, { 178, 178, 178 }, { 227, 227, 227 }, { 159, 159, 159 }, { 202, 202, 202 }, { 142, 142, 142 },
    { 176, 176, 176 }, { 124, 124, 124 }, {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 },
    {  51,  51,  51 },
};

/* Spark at speed 100, sensitivity 50, one state through the level ramp. */
static const uint8_t k_spark_seq_0[25][3] = {
    {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 },
    {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 },
    {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 },
    {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 },
    {  51,  51,  51 },
};

static const uint8_t k_spark_seq_100[25][3] = {
    {  51,  51,  51 }, { 159, 159, 159 }, {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 },
    {  51,  51,  51 }, { 255, 255, 255 }, {  51,  51,  51 }, {  51,  51,  51 }, {  51,  51,  51 }, { 255, 255, 255 },
    { 255, 255, 255 }, { 255, 255, 255 }, { 255, 255, 255 }, { 223, 223, 223 }, { 255, 255, 255 }, {  51,  51,  51 },
    {  51,  51,  51 }, { 127, 127, 127 }, {  51,  51,  51 }, { 255, 255, 255 }, {  51,  51,  51 }, {  95,  95,  95 },
    {  51,  51,  51 },
};

static const uint8_t k_spark_seq_200[25][3] = {
    {  51,  51,  51 }, { 255, 255, 255 }, { 223, 223, 223 }, { 255, 255, 255 }, { 191, 191, 191 }, {  95,  95,  95 },
    {  51,  51,  51 }, { 255, 255, 255 }, { 255, 255, 255 }, {  51,  51,  51 }, { 255, 255, 255 }, {  51,  51,  51 },
    {  51,  51,  51 }, {  51,  51,  51 }, { 159, 159, 159 }, { 159, 159, 159 }, {  51,  51,  51 }, {  63,  63,  63 },
    { 255, 255, 255 }, { 223, 223, 223 }, { 255, 255, 255 }, {  95,  95,  95 }, {  51,  51,  51 }, {  51,  51,  51 },
    { 255, 255, 255 },
};


static void test_speed_curve(void)
{
    /* The endpoints and the smooth direction of the speed curve. */
    CHECK(pd_fx_period_ms(1) == 8000);
    CHECK(pd_fx_period_ms(100) == 500);
    CHECK(pd_fx_period_ms(0) == 8000);
    CHECK(pd_fx_period_ms(101) == 500);
    for (unsigned speed = 1; speed < 100; speed++) {
        CHECK(pd_fx_period_ms((uint8_t)speed) > pd_fx_period_ms((uint8_t)(speed + 1)));
    }
    CHECK(pd_fx_period_ms(50) > 1500 && pd_fx_period_ms(50) < 2600);
    printf("speed curve ok\n");
}

static void test_gamma(void)
{
    /* Gamma 2.2 endpoints and shape. */
    CHECK(pd_fx_gamma(0) == 0);
    CHECK(pd_fx_gamma(255) == 255);
    CHECK(pd_fx_gamma(128) == 56);
    CHECK(pd_fx_gamma(64) == 12);
    for (unsigned v = 0; v < 255; v++) {
        CHECK(pd_fx_gamma((uint8_t)v) <= pd_fx_gamma((uint8_t)(v + 1)));
    }
    printf("gamma ok\n");
}

/*
 * Invariant from the chase level rule: the rendered level of a white chase pixel is inv_gamma of the
 * linear tail level, so it must equal the pre-change linear scan over the public gamma table for the
 * same linear input. The linear scan below is the old algorithm, kept as the independent reference.
 * The sweep covers every linear input 0..255 (checked by the coverage count): a binary search with a
 * wrong bound, a missed +1, or an off-by-one returns another index and changes a rendered pixel.
 * No other test reads inv_gamma: the chase tests above check only ordering, counts, and literals.
 */
static uint8_t ref_inv_gamma(uint8_t lin)
{
    /* The first command value whose gamma stage reaches the wanted light. */
    uint8_t cmd = 0;

    while (pd_fx_gamma(cmd) < lin) {
        cmd++;
    }
    return cmd;
}

static void test_inv_gamma_matches_linear_scan(void)
{
    /* Strip sizes and speeds of the sweep. */
    static const size_t k_counts[] = {3, 12, 100};
    /* Animation speeds of the sweep. */
    static const uint8_t k_speeds[] = {1, 50, 100};
    /* Linear inputs observed during the sweep. */
    bool seen[256] = {false};
    /* Number of distinct linear inputs observed. */
    unsigned covered = 0;

    for (size_t c = 0; c < sizeof(k_counts) / sizeof(k_counts[0]); c++) {
        /* Strip size of this pass. */
        size_t n = k_counts[c];
        /* Tail length of this strip: max(2, n / 3). */
        uint32_t tail = n / 3u > 2u ? (uint32_t)(n / 3u) : 2u;
        /* Ring length in 1/256 pixel units. */
        uint32_t span = (uint32_t)n * 256u;
        for (size_t s = 0; s < sizeof(k_speeds) / sizeof(k_speeds[0]); s++) {
            /* Animation period of this pass. */
            uint32_t period = pd_fx_period_ms(k_speeds[s]);
            /* Frame step: every millisecond on short periods, every seventh on long ones. */
            uint32_t step = period > 1000u ? 7u : 1u;
            pd_profile_t profile = solid_profile(PD_FX_CHASE, (pd_rgb_t){255, 255, 255}, k_speeds[s]);
            for (uint32_t t = 0; t < period; t += step) {
                /* Head position in 1/256 pixel units, one lap per period. */
                uint32_t head = ((t % period) * span) / period;
                pd_fx_frame_t frame;
                pd_fx_params_t in = {.count = n, .time_ms = t, .progress = -1};

                pd_fx_render(&frame, &profile, &in);
                CHECK(frame.count == n);
                for (size_t i = 0; i < n; i++) {
                    /* Distance behind the head in 1/256 pixel units, wrapped into the ring. */
                    uint32_t dist = (head + span - (uint32_t)i * 256u) % span;
                    /* Linear tail level of this pixel, 0 when past the tail, rounded like the engine. */
                    uint8_t lin = 0;
                    if (dist < tail * 256u) {
                        lin = (uint8_t)(((256u - dist / tail) * 255u + 128u) / 256u);
                    }
                    if (!seen[lin]) {
                        seen[lin] = true;
                        covered++;
                    }
                    CHECK(frame.px[i].r == ref_inv_gamma(lin));
                    CHECK(frame.px[i].g == ref_inv_gamma(lin));
                    CHECK(frame.px[i].b == ref_inv_gamma(lin));
                }
            }
        }
    }
    CHECK(covered == 256);
    printf("inv_gamma ok (%u linear inputs)\n", covered);
}

static void test_progress_fill(void)
{
    pd_fx_frame_t frame;
    pd_rgb_t white = {255, 255, 255};
    pd_rgb_t black = {0, 0, 0};
    pd_rgb_t grey = {16, 16, 16};

    /* 0 percent: every pixel uses the rest color. */
    pd_fx_fill(&frame, 25, white, black, 0);
    CHECK(frame.count == 25);
    for (size_t i = 0; i < 25; i++) {
        CHECK(px_is(&frame, i, 0, 0, 0));
    }

    /* 47 percent of 25 pixels: 11 full pixels, then a 75 percent boundary pixel. */
    pd_fx_fill(&frame, 25, white, black, 47);
    CHECK(frame.count == 25);
    for (size_t i = 0; i < 11; i++) {
        CHECK(px_is(&frame, i, 255, 255, 255));
    }
    CHECK(px_is(&frame, 11, 191, 191, 191));
    for (size_t i = 12; i < 25; i++) {
        CHECK(px_is(&frame, i, 0, 0, 0));
    }

    /* The boundary pixel blends both colors. */
    pd_fx_fill(&frame, 25, white, grey, 47);
    CHECK(px_is(&frame, 11, 195, 195, 195));
    CHECK(px_is(&frame, 12, 16, 16, 16));

    /* 55 percent of 10 pixels: 5 full pixels, then a 50 percent boundary pixel. */
    pd_fx_fill(&frame, 10, white, black, 55);
    CHECK(frame.count == 10);
    for (size_t i = 0; i < 5; i++) {
        CHECK(px_is(&frame, i, 255, 255, 255));
    }
    CHECK(px_is(&frame, 5, 127, 127, 127));
    for (size_t i = 6; i < 10; i++) {
        CHECK(px_is(&frame, i, 0, 0, 0));
    }

    /* 100 percent: every pixel is full, with no boundary pixel. */
    pd_fx_fill(&frame, 25, white, black, 100);
    for (size_t i = 0; i < 25; i++) {
        CHECK(px_is(&frame, i, 255, 255, 255));
    }

    /* Unknown progress falls back to a static fill of the main color. */
    pd_fx_fill(&frame, 25, white, black, -1);
    for (size_t i = 0; i < 25; i++) {
        CHECK(px_is(&frame, i, 255, 255, 255));
    }

    /* Pixels above the requested count are left alone. */
    memset(&frame, 0xAA, sizeof(frame));
    pd_fx_fill(&frame, 10, white, black, 50);
    CHECK(frame.count == 10);
    for (size_t i = 10; i < PD_LED_MAX; i++) {
        CHECK(px_is(&frame, i, 0xAA, 0xAA, 0xAA));
    }
    printf("progress fill ok\n");
}

static uint32_t estimate_ma(const pd_fx_frame_t *frame)
{
    uint32_t units = 0;

    for (size_t i = 0; i < frame->count; i++) {
        units += (uint32_t)frame->px[i].r + frame->px[i].g + frame->px[i].b;
    }
    return units * 20u / 255u;
}

static void fill_white(pd_fx_frame_t *frame, size_t count)
{
    frame->count = count;
    for (size_t i = 0; i < count; i++) {
        frame->px[i].r = 255;
        frame->px[i].g = 255;
        frame->px[i].b = 255;
    }
}

static void test_current_limit(void)
{
    pd_fx_frame_t frame;

    /* 25 full-white pixels draw about 1500 mA, so a 600 mA budget scales every channel. */
    fill_white(&frame, 25);
    pd_fx_limit(&frame, 600);
    for (size_t i = 0; i < 25; i++) {
        CHECK(px_is(&frame, i, 102, 102, 102));
    }
    CHECK(estimate_ma(&frame) == 600);

    /* 1200 mA is the top of the allowed budget. */
    fill_white(&frame, 25);
    pd_fx_limit(&frame, 1200);
    CHECK(px_is(&frame, 0, 204, 204, 204));
    CHECK(estimate_ma(&frame) == 1200);

    /* A 100 mA budget is the bottom of the allowed range. */
    fill_white(&frame, 25);
    pd_fx_limit(&frame, 100);
    CHECK(px_is(&frame, 0, 17, 17, 17));
    CHECK(estimate_ma(&frame) == 100);

    /* A frame below the budget is not touched. */
    frame.count = 10;
    for (size_t i = 0; i < 10; i++) {
        frame.px[i].r = 10;
        frame.px[i].g = 20;
        frame.px[i].b = 30;
    }
    pd_fx_limit(&frame, 600);
    for (size_t i = 0; i < 10; i++) {
        CHECK(px_is(&frame, i, 10, 20, 30));
    }
    printf("current limit ok\n");
}

// Contract: pd_fx_limit_many() applies one common current budget to several frames, so a ring and a logo
// over the budget scale by the same factor and a pair at the budget is untouched. A NULL entry is skipped.
// Defect that makes it fail: a limit that scales each frame by its own factor, counts a NULL entry, or
// leaves one string out of the sum. Why no stronger test covers it: test/host/light used to check the two
// strings through private math in pd_light.c; the pure function now owns that math and this suite links it.
static void test_current_limit_many(void)
{
    pd_fx_frame_t ring;
    pd_fx_frame_t logo;
    pd_fx_frame_t *frames[2] = {&ring, &logo};

    // 100 mA allows 100 * 255 / 20 = 1275 channel units.
    // 10 full red pixels are 2550 units: every channel scales by 1275 / 2550, 255 to 127.
    memset(&ring, 0, sizeof(ring));
    memset(&logo, 0, sizeof(logo));
    ring.count = 12;
    for (size_t i = 0; i < 10; i++) ring.px[i].r = 255;
    pd_fx_limit_many(frames, 2, 100);
    for (size_t i = 0; i < 10; i++) CHECK(px_is(&ring, i, 127, 0, 0));
    CHECK(px_is(&ring, 10, 0, 0, 0));

    // 5 full red pixels are 1275 units, exactly the budget: no change.
    memset(&ring, 0, sizeof(ring));
    ring.count = 12;
    for (size_t i = 0; i < 5; i++) ring.px[i].r = 255;
    pd_fx_limit_many(frames, 2, 100);
    for (size_t i = 0; i < 5; i++) CHECK(px_is(&ring, i, 255, 0, 0));

    // The ring and the logo share the budget: 1275 + 1275 units scale both by one half.
    memset(&ring, 0, sizeof(ring));
    memset(&logo, 0, sizeof(logo));
    ring.count = 12;
    logo.count = 4;
    for (size_t i = 0; i < 5; i++) ring.px[i].r = 255;
    for (size_t i = 0; i < 4; i++) logo.px[i].r = 255;
    logo.px[0].g = 255;
    pd_fx_limit_many(frames, 2, 100);
    for (size_t i = 0; i < 5; i++) CHECK(px_is(&ring, i, 127, 0, 0));
    CHECK(px_is(&logo, 0, 127, 127, 0));
    CHECK(px_is(&logo, 3, 127, 0, 0));

    // A NULL entry is skipped: the ring alone is 2550 units and scales the same way.
    memset(&ring, 0, sizeof(ring));
    frames[1] = NULL;
    ring.count = 12;
    for (size_t i = 0; i < 10; i++) ring.px[i].r = 255;
    pd_fx_limit_many(frames, 2, 100);
    for (size_t i = 0; i < 10; i++) CHECK(px_is(&ring, i, 127, 0, 0));
    printf("current limit many ok\n");
}

static void test_crossfade(void)
{
    pd_fx_frame_t a;
    pd_fx_frame_t b;
    pd_fx_frame_t out;

    fill_white(&a, 5);
    b.count = 5;
    memset(b.px, 0, 5 * sizeof(b.px[0]));

    pd_fx_crossfade(&out, &a, &b, 0);
    CHECK(out.count == 5);
    CHECK(px_is(&out, 0, 255, 255, 255));

    pd_fx_crossfade(&out, &a, &b, 255);
    CHECK(px_is(&out, 0, 0, 0, 0));

    pd_fx_crossfade(&out, &a, &b, 128);
    CHECK(px_is(&out, 0, 127, 127, 127));

    /* Mismatched frames blend over the shorter count. */
    a.count = 5;
    b.count = 3;
    pd_fx_crossfade(&out, &a, &b, 128);
    CHECK(out.count == 3);
    printf("crossfade ok\n");
}

static int count_flashes(uint8_t speed, uint32_t span_ms)
{
    pd_profile_t profile = solid_profile(PD_FX_STROBE, (pd_rgb_t){255, 255, 255}, speed);
    pd_fx_params_t in = {.count = 25, .time_ms = 0, .progress = -1};
    pd_fx_frame_t frame;
    int edges = 0;
    int previous = 0;

    for (uint32_t t = 0; t < span_ms; t++) {
        in.time_ms = t;
        pd_fx_render(&frame, &profile, &in);
        int lit = frame.px[0].r != 0;
        if (lit && !previous) {
            edges++;
        }
        previous = lit;
    }
    return edges;
}

static void test_strobe(void)
{
    /* The fastest speed must not flash more than three times per second. */
    CHECK(count_flashes(100, 1000) <= 3);
    CHECK(count_flashes(100, 10000) <= 31);
    CHECK(count_flashes(100, 10000) >= 28);
    /* The slowest speed is calmer. */
    CHECK(count_flashes(1, 10000) >= 7);
    CHECK(count_flashes(1, 10000) <= 8);
    printf("strobe ok\n");
}

/* Renders the strobe frame at time t and returns true when the bar is lit. The new speed starts on the
 * frame at change_ms, like a fan value that arrives with a frame. */
static bool strobe_lit_frame(pd_fx_clock_t *clock, uint8_t before, uint8_t after, uint32_t change_ms,
                             uint32_t t)
{
    /* Speed of this frame. */
    uint8_t speed = t < change_ms ? before : after;
    pd_profile_t profile = solid_profile(PD_FX_STROBE, (pd_rgb_t){255, 255, 255}, speed);
    pd_fx_params_t in = {.count = 25, .time_ms = 0, .progress = -1};
    pd_fx_frame_t frame;

    in.time_ms = pd_fx_clock_tick(clock, t, PD_FX_STROBE, speed);
    pd_fx_render(&frame, &profile, &in);
    return frame.px[0].r != 0;
}

/* Collects the times of the lit frames of a strobe that changes speed at change_ms. */
static int strobe_lit_times(uint8_t before, uint8_t after, uint32_t change_ms, uint32_t span_ms,
                            uint32_t *times, int max)
{
    pd_fx_clock_t clock;
    int count = 0;

    memset(&clock, 0, sizeof(clock));
    for (uint32_t t = 0; t <= span_ms; t += 33) {
        if (strobe_lit_frame(&clock, before, after, change_ms, t) && count < max) {
            times[count++] = t;
        }
    }
    return count;
}

/*
 * Justification: the checks below guard the strobe speed-change contract.
 * 1. A speed change never adds a flash, because a dark position stays dark. Defect: the proportional
 *    rescale maps the reviewer position 99 at 99 ms into the lit window when speed 1 changes to 100,
 *    which adds a flash. test_strobe checks only one fixed speed, so it cannot catch this.
 * 2. The interval between two flash starts is at least the new flash period (334 ms, so at most
 *    3 Hz). Defect: a rule that pulls the next flash forward fails the lower bound at 334 ms.
 *    test_clock_continuity skips the strobe in its rendered comparison, so it cannot catch this.
 * 3. The reverse step 100 to 1 keeps the dark position dark, so the slower flash is not pulled forward.
 * 4. A lit position keeps the running flash lit for its remaining 60 ms window, and no longer. Defect:
 *    a rule that clamps every position to the start of the lit window ends the flash at the change,
 *    and the proportional rescale stretches it past 60 ms. No existing test changes speed in the
 *    middle of a flash. The 59 ms and 60 ms checks pin the window to the millisecond, because the
 *    33 ms sampling of the coarse cases cannot see a flash stretched by a few milliseconds.
 */
static void test_strobe_speed_change(void)
{
    uint32_t lit[64];
    int count;

    /* The reviewer case: speed 1 runs its first flash, then the fan raises the speed to 100 at 99 ms. */
    count = strobe_lit_times(1, 100, 99, 2000, lit, 64);
    CHECK(count >= 3);
    /* The first flash starts at 0 and ends at 60 ms, so the frames at 0 and 33 ms are lit. */
    CHECK(lit[0] == 0);
    CHECK(lit[1] == 33);
    /* The dark position at 99 ms must not turn into a flash: no lit frame before 334 ms. */
    CHECK(lit[2] >= 334);
    /* The next flash starts when the new 334 ms cycle ends at 373 ms, so a lit frame follows within one frame. */
    CHECK(lit[2] <= 373 + 33);

    /* The reverse step: speed 100 runs two lit frames, then the speed drops to 1 at 99 ms. */
    count = strobe_lit_times(100, 1, 99, 2000, lit, 64);
    CHECK(count >= 3);
    CHECK(lit[0] == 0);
    CHECK(lit[1] == 33);
    /* The dark position stays dark, so the slower flash is not pulled forward. */
    CHECK(lit[2] >= 334);

    /* A lit position keeps the running flash lit: the switch at 33 ms leaves that frame lit. */
    count = strobe_lit_times(1, 100, 33, 2000, lit, 64);
    CHECK(count >= 3);
    CHECK(lit[0] == 0);
    CHECK(lit[1] == 33);
    CHECK(lit[2] >= 334);

    /* The flash keeps exactly its remaining 60 ms window: lit at 59 ms, dark at 60 ms. A rescale that
     * moves the change position by even 1 ms fails one of the two checks. */
    {
        pd_fx_clock_t clock;

        memset(&clock, 0, sizeof(clock));
        CHECK(strobe_lit_frame(&clock, 1, 100, 33, 0));
        CHECK(strobe_lit_frame(&clock, 1, 100, 33, 33));
        CHECK(strobe_lit_frame(&clock, 1, 100, 33, 59));
        CHECK(!strobe_lit_frame(&clock, 1, 100, 33, 60));
    }
    printf("strobe speed change ok\n");
}

/* Returns the largest channel of a pixel. A gradient color has one channel at 255, so this is the wave level. */
static int max_channel(const pd_fx_frame_t *frame, size_t index)
{
    int m = frame->px[index].r;

    if (frame->px[index].g > m) {
        m = frame->px[index].g;
    }
    if (frame->px[index].b > m) {
        m = frame->px[index].b;
    }
    return m;
}

/* Renders one temperature effect on a 25-pixel bar with both heaters and a print progress given (-1 = unknown). */
static void render_temp_progress(pd_fx_frame_t *frame, const pd_profile_t *profile, float nozzle, float nozzle_target,
                                 float bed, float bed_target, uint32_t time_ms, int progress)
{
    pd_fx_params_t in = {.count = 25, .time_ms = time_ms, .progress = progress, .nozzle = nozzle,
                         .nozzle_target = nozzle_target, .bed = bed, .bed_target = bed_target};

    pd_fx_render(frame, profile, &in);
}

/* Renders one temperature effect on a 25-pixel bar with both heaters given and the print progress unknown. */
static void render_temp(pd_fx_frame_t *frame, const pd_profile_t *profile, float nozzle, float nozzle_target,
                        float bed, float bed_target, uint32_t time_ms)
{
    render_temp_progress(frame, profile, nozzle, nozzle_target, bed, bed_target, time_ms, -1);
}

/* One temperature source: its effect, cold point, a target, and temperatures at 1/2 and 1/4 of the bar to that target. */
typedef struct {
    pd_fx_t fx;      /* The effect that draws this source. */
    float cold;      /* Cold point of the source in deg C. */
    float target;    /* A target above the cold point. */
    float half;      /* Temperature that fills half of the bar toward the target. */
    float quarter;   /* Temperature that fills a quarter of the bar toward the target. */
    float reached;   /* A target other than the first one, also above the cold point. */
    float fb_half;   /* Temperature that fills half of the bar when the target is unknown. */
} temp_source_t;

static const temp_source_t k_sources[2] = {
    {PD_FX_TEMPERATURE, 40.0f, 220.0f, 130.0f, 85.0f, 300.0f, 170.0f},
    {PD_FX_THERMOMETER, 25.0f, 100.0f, 62.5f, 43.75f, 120.0f, 72.5f},
};

/* Renders a source with only its own heater known and a given print progress (-1 = unknown). */
static void render_source_progress(pd_fx_frame_t *frame, const temp_source_t *src, const pd_profile_t *profile,
                                   float actual, float target, uint32_t time_ms, int progress)
{
    if (src->fx == PD_FX_TEMPERATURE) {
        render_temp_progress(frame, profile, actual, target, NAN, NAN, time_ms, progress);
    } else {
        render_temp_progress(frame, profile, NAN, NAN, actual, target, time_ms, progress);
    }
}

/* Renders a source with only its own heater known, so a bar that appears proves the source. */
static void render_source(pd_fx_frame_t *frame, const temp_source_t *src, const pd_profile_t *profile, float actual,
                          float target, uint32_t time_ms)
{
    render_source_progress(frame, src, profile, actual, target, time_ms, -1);
}

/*
 * Temperature effects: the temperature source of each effect.
 *
 * Contract: docs/API.md, "temperature and thermometer": `temperature` reads the nozzle (cold point
 * 40 deg C, fallback top 300 deg C) and `thermometer` reads the bed (cold point 25 deg C, fallback top
 * 120 deg C), and both draw the same bar from their own source. Defect caught: an effect that reads the
 * other heater or a shared cold point or fallback top, and a target at or below the cold point taken as
 * the top. test_temperature_fill repeats the half and full bar of the thermometer, but only this test
 * fixes the source-specific fallback top and the ignored other heater. The old source tests compared two
 * engine outputs, so a matching defect in both outputs stayed invisible.
 */
static void test_temperature_sources(void)
{
    pd_rgb_t color = {10, 20, 30};
    pd_profile_t tp = solid_profile(PD_FX_TEMPERATURE, color, 50);
    pd_profile_t bp = solid_profile(PD_FX_THERMOMETER, color, 50);
    pd_fx_frame_t frame;

    tp.rest = (pd_rgb_t){5, 9, 13};
    bp.rest = (pd_rgb_t){5, 9, 13};

    /* The temperature effect follows the nozzle and ignores the bed: 130 toward 220 at 100 ms is the
     * literal half bar, whatever the bed reads. */
    render_temp(&frame, &tp, 130.0f, 220.0f, 20.0f, 0.0f, 100);
    CHECK_FRAME(&frame, k_half_100, 25);
    render_temp(&frame, &tp, 130.0f, 220.0f, 100.0f, 110.0f, 100);
    CHECK_FRAME(&frame, k_half_100, 25);
    /* A colder nozzle gives the literal shorter bar, so the nozzle channel is live. */
    render_temp(&frame, &tp, 60.0f, 220.0f, 20.0f, 0.0f, 100);
    CHECK_FRAME(&frame, k_temp_60_100, 25);

    /* The thermometer follows the bed and ignores the nozzle. */
    render_temp(&frame, &bp, 20.0f, 0.0f, 62.5f, 100.0f, 100);
    CHECK_FRAME(&frame, k_half_100, 25);
    render_temp(&frame, &bp, 250.0f, 260.0f, 62.5f, 100.0f, 100);
    CHECK_FRAME(&frame, k_half_100, 25);
    render_temp(&frame, &bp, 20.0f, 0.0f, 40.0f, 100.0f, 100);
    CHECK_FRAME(&frame, k_thermo_40_100, 25);

    /* Each effect scales to its own heater: the same fraction of each scale gives the same literal bar. */
    render_temp(&frame, &tp, 130.0f, 220.0f, NAN, NAN, 100);
    CHECK_FRAME(&frame, k_half_100, 25);
    render_temp(&frame, &bp, NAN, NAN, 62.5f, 100.0f, 100);
    CHECK_FRAME(&frame, k_half_100, 25);

    /* An unknown actual temperature shows the profile color with the wave, even when the other heater is
     * known. The nozzle test also proves that a known bed does not shape the unknown nozzle bar. */
    render_temp(&frame, &tp, NAN, 220.0f, 60.0f, 60.0f, 0);
    CHECK_FRAME(&frame, k_unknown_0, 25);
    render_temp(&frame, &bp, 200.0f, 220.0f, NAN, 60.0f, 0);
    CHECK_FRAME(&frame, k_unknown_0, 25);

    /* A missing or idle target uses the fallback top: half of the fallback is the literal half bar. A
     * target just above the cold point is a real target, and half of it is the same literal bar. */
    for (size_t s = 0; s < 2; s++) {
        const temp_source_t *src = &k_sources[s];
        pd_profile_t p = solid_profile(src->fx, color, 50);

        p.rest = (pd_rgb_t){5, 9, 13};
        render_source(&frame, src, &p, src->fb_half, NAN, 100);
        CHECK_FRAME(&frame, k_fallback_half_100, 25);
        render_source(&frame, src, &p, src->fb_half, 0.0f, 100);
        CHECK_FRAME(&frame, k_fallback_half_100, 25);
        render_source(&frame, src, &p, src->fb_half, src->cold, 100);
        CHECK_FRAME(&frame, k_fallback_half_100, 25);
        render_source(&frame, src, &p, src->cold + 1.0f, src->cold + 2.0f, 100);
        CHECK_FRAME(&frame, k_fallback_half_100, 25);
    }
    printf("temperature sources ok\n");
}

/*
 * Temperature effects: the fill fraction, the boundary pixel, and the rest color.
 *
 * Contract: docs/API.md: the lit fraction is clamp((actual - cold) / (top - cold), 0, 1), a known
 * temperature lights at least one LED, the lit length uses Q8 boundary math (full pixels, one boundary
 * pixel blended toward `rest` by the unlit fraction), and every pixel above the boundary shows `rest`.
 * Defect caught: an off-by-one boundary index, an unblended or wrongly blended boundary, an empty bar at
 * or below the cold point, a bar that is not full at the target, or a gradient stretched over the lit
 * part only. test_temperature_sources fixes the half bar at another phase; only this test fixes the
 * quarter fraction, the cold-point one-pixel floor, the over-target full bar, and the exact boundary
 * fraction of both sources. The old test derived the boundary from a second render of the same code.
 */
static void test_temperature_fill(void)
{
    pd_rgb_t color = {10, 20, 30};
    pd_rgb_t rest = {5, 9, 13};
    pd_profile_t p = solid_profile(PD_FX_TEMPERATURE, color, 50);
    pd_fx_frame_t frame;

    p.rest = rest;
    /* A reached target fills every pixel: the literal frame has no rest-color pixel. */
    render_source(&frame, &k_sources[0], &p, 220.0f, 220.0f, 321);
    CHECK_FRAME(&frame, k_full_321, 25);

    /* Half of the bar: 12 literal lit pixels, the literal boundary pixel at 128/255, then the rest color. */
    render_source(&frame, &k_sources[0], &p, 130.0f, 220.0f, 321);
    CHECK_FRAME(&frame, k_half_321, 25);

    /* A quarter of the bar: six lit pixels, the literal boundary at 64/255, then the rest color. */
    render_source(&frame, &k_sources[0], &p, 85.0f, 220.0f, 321);
    CHECK_FRAME(&frame, k_quarter_321, 25);

    /* At and below the cold point, and just above it, only the first LED lights. */
    render_source(&frame, &k_sources[0], &p, 40.0f, 220.0f, 321);
    CHECK_FRAME(&frame, k_cold_321, 25);
    render_source(&frame, &k_sources[0], &p, -50.0f, 220.0f, 321);
    CHECK_FRAME(&frame, k_cold_321, 25);
    render_source(&frame, &k_sources[0], &p, 40.001f, 220.0f, 321);
    CHECK_FRAME(&frame, k_cold_321, 25);

    /* Above the target the bar stays full. */
    render_source(&frame, &k_sources[0], &p, 320.0f, 220.0f, 321);
    CHECK_FRAME(&frame, k_full_321, 25);

    /* The thermometer draws the same literal bar for the same fraction of its own scale. */
    {
        pd_profile_t bp = solid_profile(PD_FX_THERMOMETER, color, 50);

        bp.rest = rest;
        render_source(&frame, &k_sources[1], &bp, 62.5f, 100.0f, 321);
        CHECK_FRAME(&frame, k_half_321, 25);
        render_source(&frame, &k_sources[1], &bp, 100.0f, 100.0f, 321);
        CHECK_FRAME(&frame, k_full_321, 25);
    }
    printf("temperature fill ok\n");
}

/*
 * Temperature effects: the position gradient.
 *
 * Contract: docs/API.md: the lit part shows a position gradient from blue at the first pixel to red at
 * the last, not the absolute temperature, so a reached target gives the same gradient for every target.
 * Defect caught: the old absolute-temperature color scale, a reversed gradient, or a hue taken at the
 * pixel edge instead of its center. The other temperature tests fix frames at other phases; only this
 * test fixes a reached target at one phase, checks a second reached target against it, and checks the
 * first, middle, and last channel directly.
 */
static void test_temperature_gradient(void)
{
    pd_rgb_t color = {10, 20, 30};
    pd_profile_t p = solid_profile(PD_FX_TEMPERATURE, color, 50);
    pd_fx_frame_t frame;

    render_source(&frame, &k_sources[0], &p, 220.0f, 220.0f, 700);
    CHECK_FRAME(&frame, k_reached_700, 25);
    /* A different target gives the same literal gradient when it is reached. */
    render_source(&frame, &k_sources[0], &p, 300.0f, 300.0f, 700);
    CHECK_FRAME(&frame, k_reached_700, 25);
    /* Blue at the first pixel, green at the middle, red at the last, from the literal vector. */
    CHECK(px_is(&frame, 0, 0, 6, 79));
    CHECK(px_is(&frame, 12, 0, 230, 0));
    CHECK(px_is(&frame, 24, 96, 6, 0));

    /* The thermometer draws the same literal gradient for its own reached target. */
    {
        pd_profile_t bp = solid_profile(PD_FX_THERMOMETER, color, 50);

        render_source(&frame, &k_sources[1], &bp, 100.0f, 100.0f, 700);
        CHECK_FRAME(&frame, k_reached_700, 25);
    }
    printf("temperature gradient ok\n");
}

/*
 * Temperature effects: the wave animation.
 *
 * Contract: docs/API.md: the lit part always animates with a wave at the profile speed (offset =
 * i*256/n - phase, moving from pixel 0 toward the last pixel), and scales each color by 64 + sine *
 * 191 / 255, so the colors never go dark. Defect caught: a static bar, a wave that runs toward pixel 0,
 * another phase or spread than the wave effect, a zero floor, a floor missing on the boundary, or a wave
 * that ignores the speed. No other test checks several phases and speeds together, the 64-of-255 floor,
 * or a boundary that keeps the wave; test_effects covers the wave effect itself, and the old test used
 * the wave effect as its own oracle.
 */
static void test_temperature_wave(void)
{
    pd_rgb_t color = {10, 20, 30};
    pd_profile_t p = solid_profile(PD_FX_TEMPERATURE, color, 50);
    pd_fx_frame_t frame;
    int lowest = 255;

    p.rest = (pd_rgb_t){5, 9, 13};

    /* The level of every pixel follows the literal wave at three speeds and four phases. */
    static const struct {
        uint8_t speed;          /* Profile speed of the case. */
        uint32_t time_ms;       /* Render time of the case. */
        const uint8_t *level;   /* Literal largest channel of every pixel. */
    } k_cases[] = {
        {50u, 0u, k_wave_levels_at_0},
        {50u, 333u, k_wave_levels_50_333},
        {50u, 1111u, k_wave_levels_50_1111},
        {20u, 0u, k_wave_levels_at_0},
        {20u, 333u, k_wave_levels_20_333},
        {100u, 0u, k_wave_levels_at_0},
        {100u, 333u, k_wave_levels_100_333},
    };

    for (size_t k = 0; k < sizeof(k_cases) / sizeof(k_cases[0]); k++) {
        p.speed = k_cases[k].speed;
        render_source(&frame, &k_sources[0], &p, 220.0f, 220.0f, k_cases[k].time_ms);
        CHECK_LEVELS(&frame, k_cases[k].level, 25);
    }
    p.speed = 50;

    /* The floor: over a full period no lit pixel falls below 64 of 255, and the dip reaches it. */
    for (uint32_t t = 0; t < pd_fx_period_ms(50); t += 7) {
        render_source(&frame, &k_sources[0], &p, 220.0f, 220.0f, t);
        for (size_t i = 0; i < 25; i++) {
            int level = max_channel(&frame, i);

            CHECK(level >= 64);
            if (level < lowest) {
                lowest = level;
            }
        }
    }
    CHECK(lowest >= 64 && lowest <= 66);

    /* The boundary pixel keeps the wave level: its blended part is lit, and the rest follows. */
    render_source(&frame, &k_sources[0], &p, 130.0f, 220.0f, 0);
    CHECK(px_is(&frame, 12, 2, 91, 6));
    for (size_t i = 13; i < 25; i++) {
        CHECK(px_is(&frame, i, 5, 9, 13));
    }

    /* The bar at 0 ms is the literal frame, a quarter period later another literal frame, and one full
     * period later the 0 ms frame again. */
    render_source(&frame, &k_sources[0], &p, 220.0f, 220.0f, 0);
    CHECK_FRAME(&frame, k_wave_full_50_0, 25);
    render_source(&frame, &k_sources[0], &p, 220.0f, 220.0f, 507);
    CHECK_FRAME(&frame, k_wave_full_50_507, 25);
    render_source(&frame, &k_sources[0], &p, 220.0f, 220.0f, 2028);
    CHECK_FRAME(&frame, k_wave_full_50_0, 25);

    /* The crest moves toward the last pixel: the literal peak index is 6 at 0 ms and 8 at 126 ms. */
    render_source(&frame, &k_sources[0], &p, 220.0f, 220.0f, 126);
    {
        size_t peak = 0;

        for (size_t i = 1; i < 25; i++) {
            if (max_channel(&frame, i) > max_channel(&frame, peak)) {
                peak = i;
            }
        }
        CHECK(peak == 8);
    }

    /* A faster speed gives its own literal frames, and they repeat after the 500 ms period. */
    {
        pd_profile_t fast = solid_profile(PD_FX_TEMPERATURE, color, 100);

        fast.rest = (pd_rgb_t){5, 9, 13};
        render_source(&frame, &k_sources[0], &fast, 220.0f, 220.0f, 0);
        CHECK_FRAME(&frame, k_wave_full_100_0, 25);
        render_source(&frame, &k_sources[0], &fast, 220.0f, 220.0f, 300);
        CHECK_FRAME(&frame, k_wave_full_100_300, 25);
        render_source(&frame, &k_sources[0], &fast, 220.0f, 220.0f, 500);
        CHECK_FRAME(&frame, k_wave_full_100_0, 25);
        /* The same time at speed 50 is the other literal frame. */
        render_source(&frame, &k_sources[0], &p, 220.0f, 220.0f, 300);
        CHECK_FRAME(&frame, k_wave_full_50_300, 25);
    }
    printf("temperature wave ok\n");
}

/*
 * Temperature effects: an unknown temperature and the ignored fill option.
 *
 * Contract: docs/API.md: with an unknown actual temperature the whole bar shows the profile `color` with
 * the same wave and the same 25 percent floor, and both effects ignore `fill`. Defect caught: a flat or
 * black bar, a missing floor, a rest color or boundary that leaks into the unknown bar, a progress fill
 * that cuts the bar, or a known target that shapes the unknown bar. test_temperature_sources fixes one
 * unknown frame at phase 0; only this test covers four phases, both targets, and the ignored fill option.
 * The old test used the wave effect and a scaled() copy of engine arithmetic as its oracle.
 */
static void test_temperature_unknown_and_fill(void)
{
    pd_rgb_t color = {200, 100, 50};
    pd_profile_t p = solid_profile(PD_FX_TEMPERATURE, color, 50);
    pd_fx_frame_t frame;

    p.rest = (pd_rgb_t){9, 9, 9};
    /* The unknown bar is the profile color on every pixel, waved, at each literal phase. */
    static const struct {
        uint32_t time_ms;          /* Render time of the case. */
        const uint8_t (*px)[3];    /* Literal expected frame. */
    } k_unknown[] = {
        {0u, k_unknown_color_0},
        {500u, k_unknown_color_500},
        {1234u, k_unknown_color_1234},
        {1999u, k_unknown_color_1999},
    };

    for (size_t k = 0; k < sizeof(k_unknown) / sizeof(k_unknown[0]); k++) {
        uint32_t t = k_unknown[k].time_ms;

        render_source(&frame, &k_sources[0], &p, NAN, 220.0f, t);
        CHECK_FRAME(&frame, k_unknown[k].px, 25);
        /* The target and the other heater do not change it. */
        render_source(&frame, &k_sources[0], &p, NAN, NAN, t);
        CHECK_FRAME(&frame, k_unknown[k].px, 25);
    }

    /* Both effects ignore fill: a fill profile with known progress 47 draws the literal plain frame. Unknown progress
     * disables the fill mask on its own, so these cases MUST pass a known progress to reach the temperature exemption. */
    p.fill = true;
    render_source_progress(&frame, &k_sources[0], &p, 130.0f, 220.0f, 700, 47);
    CHECK_FRAME(&frame, k_half_700_fill, 25);
    render_source_progress(&frame, &k_sources[0], &p, NAN, 220.0f, 700, 47);
    CHECK_FRAME(&frame, k_unknown_700_fill, 25);
    {
        pd_profile_t bp = solid_profile(PD_FX_THERMOMETER, color, 50);

        bp.rest = (pd_rgb_t){9, 9, 9};
        bp.fill = true;
        render_source_progress(&frame, &k_sources[1], &bp, 62.5f, 100.0f, 700, 47);
        CHECK_FRAME(&frame, k_half_700_fill, 25);
        render_source_progress(&frame, &k_sources[1], &bp, NAN, 100.0f, 700, 47);
        CHECK_FRAME(&frame, k_unknown_700_fill, 25);
    }
    printf("temperature unknown and fill ok\n");
}

/*
 * Cylon scanner: the bouncing head, the side the tail sits on, and the tail length.
 *
 * Justification. The contract is docs/API.md (`cylon`): one lit head sweeps to the far end and
 * back once per period, with an exponential cooling tail of 3/32 of the bar behind it, raised to
 * 1/2.2 so the gamma stage of the output does not erase it. The plausible defects are a head that
 * only sweeps one way, a tail drawn ahead of the head instead of behind it, a missing inverse gamma
 * (a tail that vanishes on the strip), and a tail of a fixed pixel count that ignores the bar
 * length. test_effects only checks the frame count and the untouched tail, so it catches none of
 * these.
 */
static void test_cylon(void)
{
    pd_fx_frame_t frame;
    pd_profile_t profile = solid_profile(PD_FX_CYLON, (pd_rgb_t){255, 0, 0}, 50);
    /* Reference frames: the time, the first lit LED, and the red values from there on. */
    static const struct {
        uint32_t time_ms;
        size_t first;
        uint8_t red[5];
    } frames[] = {
        {0u, 0u, {255, 144, 78, 41, 15}},
        {507u, 8u, {15, 41, 78, 144, 255}},
        {1014u, 20u, {15, 41, 78, 144, 255}},
        {1521u, 12u, {255, 144, 78, 41, 15}},
    };

    /* The head sweeps out and back in one period, and the tail trails it on the side it came from. */
    for (size_t f = 0; f < sizeof(frames) / sizeof(frames[0]); f++) {
        pd_fx_params_t in = {.count = 25, .time_ms = frames[f].time_ms, .progress = -1};

        pd_fx_render(&frame, &profile, &in);
        for (size_t i = 0; i < 25; i++) {
            /* The red value this LED must show: part of the reference run, otherwise the dark rest. */
            uint8_t want = (i >= frames[f].first && i - frames[f].first < 5)
                               ? frames[f].red[i - frames[f].first]
                               : 0u;

            CHECK(frame.px[i].r == want);
            CHECK(frame.px[i].g == 0 && frame.px[i].b == 0);
        }
    }

    /* The tail scales with the bar: 5 LEDs on a short bar, about 3/32 of the bar on a long one. */
    {
        pd_fx_params_t short_in = {.count = 25, .time_ms = 507, .progress = -1};
        pd_fx_params_t long_in = {.count = 100, .time_ms = 507, .progress = -1};
        /* Lit LED counts of the two bars at the same phase. */
        size_t short_lit = 0;
        size_t long_lit = 0;

        pd_fx_render(&frame, &profile, &short_in);
        for (size_t i = 0; i < frame.count; i++) {
            short_lit += frame.px[i].r != 0;
        }
        pd_fx_render(&frame, &profile, &long_in);
        for (size_t i = 0; i < frame.count; i++) {
            long_lit += frame.px[i].r != 0;
        }
        CHECK(short_lit == 5);
        CHECK(long_lit >= 15);
    }

    /* The head uses the profile color exactly, and a one- or two-LED bar still shows a lit head. */
    {
        pd_profile_t dim = solid_profile(PD_FX_CYLON, (pd_rgb_t){10, 20, 30}, 50);
        pd_fx_params_t one = {.count = 1, .time_ms = 0, .progress = -1};
        pd_fx_params_t two = {.count = 2, .time_ms = 507, .progress = -1};
        /* Phases of the one-LED bar: the head and both ends of the sweep. */
        static const uint32_t one_times[] = {0u, 500u, 1500u};

        for (size_t k = 0; k < sizeof(one_times) / sizeof(one_times[0]); k++) {
            one.time_ms = one_times[k];
            pd_fx_render(&frame, &dim, &one);
            CHECK(px_is(&frame, 0, 10, 20, 30));
        }
        pd_fx_render(&frame, &profile, &two);
        CHECK(!px_is(&frame, 0, 0, 0, 0) && !px_is(&frame, 1, 0, 0, 0));
        CHECK(frame.px[0].r == frame.px[1].r);
    }
    printf("cylon ok\n");
}

/* Returns the number of pixels with any lit channel. */
static size_t lit_pixels(const pd_fx_frame_t *frame)
{
    size_t lit = 0;

    for (size_t i = 0; i < frame->count; i++) {
        lit += frame->px[i].r != 0 || frame->px[i].g != 0 || frame->px[i].b != 0;
    }
    return lit;
}

/* Returns the index of the brightest pixel; a tie keeps the lowest index. */
static size_t head_index(const pd_fx_frame_t *frame)
{
    size_t head = 0;

    for (size_t i = 1; i < frame->count; i++) {
        if (max_channel(frame, i) > max_channel(frame, head)) {
            head = i;
        }
    }
    return head;
}

/*
 * Invariants from the contract section "Chase effects": at speed 50 the period is 2028 ms, so with n = 12 one
 * pixel takes 169 ms and the head is on pixel (time_ms / 169) % 12, moving toward the last pixel. The defect it
 * catches is a head that runs toward pixel 0, a head that lands a pixel off at exact steps, or a lap that stops at
 * the last pixel instead of wrapping to pixel 0. No other test fixes the chase head position: test_effects only
 * checks frame sizes, and the clock tests check timing rather than position.
 */
static void test_chase_head(void)
{
    pd_profile_t profile = solid_profile(PD_FX_CHASE, (pd_rgb_t){255, 0, 0}, 50);

    /* One full lap at exact pixel boundaries: the head index walks 0..11 with a four-pixel lit tail. */
    for (uint32_t k = 0; k < 12; k++) {
        pd_fx_frame_t frame;
        pd_fx_params_t in = {.count = 12, .time_ms = k * 169u, .progress = -1};

        pd_fx_render(&frame, &profile, &in);
        CHECK(head_index(&frame) == k);
        CHECK(px_is(&frame, k, 255, 0, 0));
        CHECK(lit_pixels(&frame) == 4);
        /* Half a pixel later the head is still the same pixel, dimmer, and the next pixel stays dark. */
        in.time_ms += 84u;
        pd_fx_render(&frame, &profile, &in);
        CHECK(head_index(&frame) == k);
        CHECK(frame.px[k].r < 255 && frame.px[(k + 1u) % 12u].r == 0);
    }

    /* The lap wraps: 1859 ms ends on pixel 11 and 2028 ms is again the start at pixel 0. */
    {
        pd_fx_frame_t last;
        pd_fx_frame_t start;
        pd_fx_frame_t first;
        pd_fx_params_t at = {.count = 12, .time_ms = 1859, .progress = -1};

        pd_fx_render(&last, &profile, &at);
        at.time_ms = 2028;
        pd_fx_render(&start, &profile, &at);
        at.time_ms = 0;
        pd_fx_render(&first, &profile, &at);
        CHECK(head_index(&last) == 11);
        CHECK(last.px[0].r == 0);
        CHECK(head_index(&start) == 0);
        /* One period later the whole frame is the literal 0 ms frame, tail included. */
        CHECK_RED(&start, k_chase_head_0, 12);
        CHECK_RED(&first, k_chase_head_0, 12);
        CHECK(start.px[11].r == k_chase_head_0[11]);
    }
    printf("chase head ok\n");
}

/*
 * Invariants from "Chase effects": the tail is L = max(2, n / 3) pixels long and the linear level 1 - d / L falls
 * with the distance behind the head through inv_gamma. The defect it catches is a tail of the wrong length (the
 * Cylon 3/32 rule, n / 3 rounded up, or a hard-coded five pixels) or a fade that is flat or rises away from the
 * head. No other test reads the tail: the head test above checks the head and the lit count only, and the Cylon
 * test covers a different profile with a different tail rule.
 */
static void test_chase_tail(void)
{
    pd_profile_t profile = solid_profile(PD_FX_CHASE, (pd_rgb_t){255, 255, 255}, 50);

    /* On 12 pixels L is 4: pixels 3..0 are lit behind the head at pixel 3 and pixel 11 is dark. */
    {
        pd_fx_frame_t frame;
        pd_fx_params_t in = {.count = 12, .time_ms = 507, .progress = -1};

        pd_fx_render(&frame, &profile, &in);
        CHECK(lit_pixels(&frame) == 4);
        CHECK(frame.px[3].r == 255);
        CHECK(frame.px[2].r > frame.px[1].r && frame.px[1].r > frame.px[0].r && frame.px[0].r > 0);
        CHECK(frame.px[11].r == 0 && frame.px[4].r == 0);
    }

    /* A three-pixel strip keeps the minimum L of 2: the head and one tail pixel are lit. */
    {
        pd_fx_frame_t frame;
        pd_fx_params_t in = {.count = 3, .time_ms = 0, .progress = -1};

        pd_fx_render(&frame, &profile, &in);
        CHECK(lit_pixels(&frame) == 2);
        CHECK(frame.px[0].r == 255 && frame.px[2].r > 0 && frame.px[1].r == 0);
    }

    /* A 100-pixel strip uses L = floor(100 / 3) = 33, so exactly 33 pixels are lit. */
    {
        pd_fx_frame_t frame;
        pd_fx_params_t in = {.count = 100, .time_ms = 0, .progress = -1};

        pd_fx_render(&frame, &profile, &in);
        CHECK(lit_pixels(&frame) == 33);
    }
    printf("chase tail ok\n");
}

/*
 * Invariant from "Chase effects": twin_chase lights the profile color around two heads at p and p + n / 2 (mod n)
 * and takes the larger level of the two. The defect it catches is a second head at the wrong offset (a full ring,
 * one pixel, or a mirrored position), a second head that adds instead of taking the maximum, or a twin that drops
 * one head. No other test renders a second head: the single-chase tests above cannot see one, and test_effects
 * only checks frame sizes. On 12 pixels the tails never overlap, so the two-pixel fractional case is the one that
 * separates the maximum from a sum.
 */
static void test_twin_chase(void)
{
    pd_profile_t twin = solid_profile(PD_FX_TWIN_CHASE, (pd_rgb_t){255, 255, 255}, 50);

    /* At every exact head step the two heads are six pixels apart and both tails give eight lit pixels. */
    for (uint32_t k = 0; k < 12; k++) {
        pd_fx_frame_t frame;
        pd_fx_params_t in = {.count = 12, .time_ms = k * 169u, .progress = -1};

        pd_fx_render(&frame, &twin, &in);
        CHECK(frame.px[k].r == 255);
        CHECK(frame.px[(k + 6u) % 12u].r == 255);
        CHECK(lit_pixels(&frame) == 8);
    }

    /* Every exact head step gives the literal two-head frame: the second head half a ring away and each
     * pixel at the larger level of the two heads. */
    for (uint32_t k = 0; k < 12; k++) {
        pd_fx_frame_t frame;
        pd_fx_params_t in = {.count = 12, .time_ms = k * 169u, .progress = -1};

        pd_fx_render(&frame, &twin, &in);
        CHECK_RED(&frame, k_twin[k], 12);
    }

    /* On 12 pixels the tails cannot overlap: each head covers four pixels and the heads are six apart. The
     * two-pixel strip at a fractional head puts every pixel inside both tails, where the larger level (191
     * linear, 224 after inv_gamma) must beat the sum, which would command 255. */
    {
        pd_fx_frame_t frame;
        pd_fx_params_t in = {.count = 2, .time_ms = 507, .progress = -1};
        static const uint8_t k_twin_two[2] = {224, 224};

        pd_fx_render(&frame, &twin, &in);
        CHECK_RED(&frame, k_twin_two, 2);
    }
    printf("twin chase ok\n");
}

/*
 * Invariants from "Chase effects": rainbow_chase keeps one head and paints every lit pixel with hue_rgb(phase) of
 * the period phase, so the whole trail shows one hue and that hue turns with time. The defect it catches is the
 * per-pixel rainbow spread of PD_FX_RAINBOW, a profile-color fallback, or a hue frozen at one wheel position. No
 * other test reads chase colors: the chase and twin tests use white, where every channel scales alike.
 */
static void test_rainbow_chase(void)
{
    pd_profile_t profile = solid_profile(PD_FX_RAINBOW_CHASE, (pd_rgb_t){255, 255, 255}, 50);

    /* Phase 0 is red: the head is pixel 0 and every lit pixel has only the red channel. */
    {
        pd_fx_frame_t frame;
        pd_fx_params_t in = {.count = 12, .time_ms = 0, .progress = -1};

        pd_fx_render(&frame, &profile, &in);
        CHECK(head_index(&frame) == 0);
        CHECK(px_is(&frame, 0, 255, 0, 0));
        CHECK(lit_pixels(&frame) == 4);
        for (size_t i = 0; i < 12; i++) {
            CHECK(frame.px[i].g == 0 && frame.px[i].b == 0);
        }
    }

    /* Phase 86 is pure green: the trail still shares one hue, so no lit pixel has red or blue. */
    {
        pd_fx_frame_t frame;
        pd_fx_params_t in = {.count = 12, .time_ms = 682, .progress = -1};

        pd_fx_render(&frame, &profile, &in);
        CHECK(head_index(&frame) == 4);
        CHECK(lit_pixels(&frame) == 4);
        for (size_t i = 0; i < 12; i++) {
            CHECK(frame.px[i].r == 0 && frame.px[i].b == 0);
        }
        CHECK(frame.px[4].g > 250);
    }

    /* Phase 64 is hue 64: the literal frame shows the whole four-pixel trail in that one hue. */
    {
        pd_fx_frame_t frame;
        pd_fx_params_t in = {.count = 12, .time_ms = 507, .progress = -1};

        pd_fx_render(&frame, &profile, &in);
        CHECK_FRAME(&frame, k_rainbow_chase_507, 12);
    }

    /* The hue advances with the phase: three points of one lap show the literal head colors red, hue 21,
     * and hue 42. */
    {
        pd_fx_frame_t frame;
        pd_fx_params_t in = {.count = 12, .time_ms = 0, .progress = -1};

        pd_fx_render(&frame, &profile, &in);
        CHECK(px_is(&frame, 0, 255, 0, 0));
        in.time_ms = 169;
        pd_fx_render(&frame, &profile, &in);
        CHECK(px_is(&frame, 1, 255, 124, 0));
        in.time_ms = 338;
        pd_fx_render(&frame, &profile, &in);
        CHECK(px_is(&frame, 2, 255, 249, 0));
    }
    printf("rainbow chase ok\n");
}

/*
 * Invariants from "Chase effects": with n = 1 and n = 2 the tail length L = max(2, n / 3) is at least the strip,
 * so every pixel stays inside the tail and the render must not divide by zero or touch px at or beyond count. The
 * defect it catches is a divisor or modulo of n, n - 1, or n / 2 that reaches zero, or a loop bound taken from the
 * tail length instead of the strip. No other test renders a chase on fewer than three pixels; the AddressSanitizer
 * and UndefinedBehaviorSanitizer in run.sh make a read past the frame or a zero divide fatal.
 */
static void test_chase_short_strip(void)
{
    static const pd_fx_t fxs[] = {PD_FX_CHASE, PD_FX_TWIN_CHASE, PD_FX_RAINBOW_CHASE};
    static const uint32_t times[] = {0u, 100u, 1014u, 2027u, 2029u};

    for (size_t f = 0; f < sizeof(fxs) / sizeof(fxs[0]); f++) {
        for (size_t t = 0; t < sizeof(times) / sizeof(times[0]); t++) {
            for (size_t n = 1; n <= 2; n++) {
                pd_profile_t profile = solid_profile(fxs[f], (pd_rgb_t){255, 255, 255}, 50);
                pd_fx_frame_t frame;
                pd_fx_params_t in = {.count = n, .time_ms = times[t], .progress = -1};

                memset(&frame, 0xAA, sizeof(frame));
                pd_fx_render(&frame, &profile, &in);
                CHECK(frame.count == n);
                /* The strip is inside the tail, so every pixel is lit and nothing past count changed. */
                for (size_t i = 0; i < n; i++) {
                    CHECK(max_channel(&frame, i) > 0);
                }
                for (size_t i = n; i < PD_LED_MAX; i++) {
                    CHECK(px_is(&frame, i, 0xAA, 0xAA, 0xAA));
                }
            }
        }
    }
    printf("chase short strip ok\n");
}

static void test_effects(void)
{
    pd_fx_frame_t frame;
    pd_fx_params_t in = {.count = 25, .time_ms = 1234, .progress = 47};
    pd_rgb_t color = {10, 20, 30};

    /* Every effect renders the full count and leaves the tail of the frame alone. */
    for (int fx = 0; fx < PD_FX_COUNT; fx++) {
        pd_profile_t profile = solid_profile((pd_fx_t)fx, color, 50);
        memset(&frame, 0xAA, sizeof(frame));
        pd_fx_render(&frame, &profile, &in);
        CHECK(frame.count == 25);
        for (size_t i = 25; i < PD_LED_MAX; i++) {
            CHECK(px_is(&frame, i, 0xAA, 0xAA, 0xAA));
        }
    }

    /* Static paints the plain color. */
    {
        pd_profile_t profile = solid_profile(PD_FX_STATIC, color, 50);
        pd_fx_render(&frame, &profile, &in);
        for (size_t i = 0; i < 25; i++) {
            CHECK(px_is(&frame, i, 10, 20, 30));
        }
    }

    /* A fill profile draws the job progress bar. */
    {
        pd_profile_t profile = solid_profile(PD_FX_STATIC, (pd_rgb_t){255, 255, 255}, 50);
        profile.fill = true;
        profile.rest.r = 1;
        profile.rest.g = 2;
        profile.rest.b = 3;
        pd_fx_render(&frame, &profile, &in);
        for (size_t i = 0; i < 11; i++) {
            CHECK(px_is(&frame, i, 255, 255, 255));
        }
        /* The boundary pixel is 75 percent white plus 25 percent of the rest color. */
        CHECK(px_is(&frame, 11, 191, 191, 192));
        for (size_t i = 12; i < 25; i++) {
            CHECK(px_is(&frame, i, 1, 2, 3));
        }
    }

    /*
     * Wave with fill and its direction. Contract: docs/API.md says a profile with fill runs the effect on the
     * done part of the bar and `rest` fills the remainder, and the wave moves from pixel 0 toward the last
     * pixel. Defect caught: fill falls back to a static bar, the effect leaks above the boundary, or the wave
     * runs toward pixel 0. The static fill group above cannot see these because a static effect does not
     * change over time; no other test renders a filled animated effect.
     */
    {
        pd_profile_t profile = solid_profile(PD_FX_WAVE, (pd_rgb_t){255, 255, 255}, 50);
        pd_fx_params_t start = {.count = 25, .time_ms = 0, .progress = 47};
        pd_fx_params_t later = start;
        size_t peak_a = 0;
        size_t peak_b = 0;

        later.time_ms = 253;
        /* The literal crest positions are 6 at 0 ms and 9 at 253 ms. */
        pd_fx_render(&frame, &profile, &start);
        for (size_t i = 1; i < 25; i++) {
            if (frame.px[i].r > frame.px[peak_a].r) peak_a = i;
        }
        CHECK(peak_a == 6);
        pd_fx_render(&frame, &profile, &later);
        for (size_t i = 1; i < 25; i++) {
            if (frame.px[i].r > frame.px[peak_b].r) peak_b = i;
        }
        CHECK(peak_b == 9);
        /* The filled frame is the literal vector: the done part waves, pixel 11 is the 47 percent boundary,
         * and the rest is (1,2,3). */
        profile.fill = true;
        profile.rest = (pd_rgb_t){1, 2, 3};
        pd_fx_render(&frame, &profile, &later);
        CHECK_FRAME(&frame, k_wave_fill_253, 25);
    }

    /*
     * Rainbow direction. Contract: the rainbow moves from pixel 0 toward the last pixel, and a phase step of
     * 32 on 16 pixels (16 hue steps each) shifts the pattern exactly two pixels up. Defect caught: a rainbow
     * that runs toward pixel 0, or a per-pixel hue that does not follow the phase. No other test compares
     * rainbow frames over time; the literal frame fixes every pixel of the shifted pattern.
     */
    {
        pd_profile_t profile = solid_profile(PD_FX_RAINBOW, (pd_rgb_t){255, 255, 255}, 50);
        pd_fx_params_t later = {.count = 16, .time_ms = 254, .progress = -1};

        pd_fx_render(&frame, &profile, &later);
        CHECK_FRAME(&frame, k_rainbow_16_254, 16);
    }

    /* A fill profile without a known progress ignores the rest color. */
    {
        pd_profile_t profile = solid_profile(PD_FX_STATIC, (pd_rgb_t){255, 255, 255}, 50);
        profile.fill = true;
        profile.rest.r = 9;
        profile.rest.g = 9;
        profile.rest.b = 9;
        pd_fx_params_t unknown = {.count = 25, .time_ms = 0, .progress = -1};
        pd_fx_render(&frame, &profile, &unknown);
        for (size_t i = 0; i < 25; i++) {
            CHECK(px_is(&frame, i, 255, 255, 255));
        }
    }

    /* A count of 0 renders nothing, and a count of 200 is clamped to the documented 100-LED strip. The
     * literal capacity is the contract value from docs/API.md (`light.led_count` is 1..100); the production
     * constant sizes the frame buffer only. Defect caught: a clamp that follows a changed production
     * constant, writes past the strip, or drops the last valid pixel. No other test renders an oversized
     * count. */
    {
        pd_profile_t profile = solid_profile(PD_FX_STATIC, color, 50);
        pd_fx_params_t zero = {.count = 0, .time_ms = 0, .progress = -1};
        pd_fx_params_t big = {.count = 200, .time_ms = 0, .progress = -1};
        pd_fx_render(&frame, &profile, &zero);
        CHECK(frame.count == 0);
        pd_fx_render(&frame, &profile, &big);
        CHECK(frame.count == 100);
        CHECK(px_is(&frame, 99, 10, 20, 30));
    }

    /* An unknown effect value falls back to the static color. */
    {
        pd_profile_t profile = solid_profile((pd_fx_t)99, color, 50);
        pd_fx_render(&frame, &profile, &in);
        for (size_t i = 0; i < 25; i++) {
            CHECK(px_is(&frame, i, 10, 20, 30));
        }
    }

    /* Breathing reaches its low and high points within one period. */
    {
        pd_profile_t profile = solid_profile(PD_FX_BREATHING, (pd_rgb_t){255, 255, 255}, 100);
        pd_fx_params_t at = {.count = 25, .time_ms = 0, .progress = -1};
        uint8_t low = 255;
        uint8_t high = 0;
        for (uint32_t t = 0; t < 500; t += 5) {
            at.time_ms = t;
            pd_fx_render(&frame, &profile, &at);
            if (frame.px[0].r < low) {
                low = frame.px[0].r;
            }
            if (frame.px[0].r > high) {
                high = frame.px[0].r;
            }
        }
        CHECK(low < 8);
        CHECK(high > 240);
    }

    /* The rainbow shows different hues at the two ends of the bar. */
    {
        pd_profile_t profile = solid_profile(PD_FX_RAINBOW, (pd_rgb_t){255, 255, 255}, 50);
        pd_fx_params_t at = {.count = 25, .time_ms = 0, .progress = -1};
        pd_fx_render(&frame, &profile, &at);
        CHECK(!px_is(&frame, 0, frame.px[12].r, frame.px[12].g, frame.px[12].b));
    }
    printf("effects ok\n");
}

static void test_effective_speed(void)
{
    /* The min speed rises toward 100 with the fan percent: speed + (100 - speed) * fan / 100, rounded. */
    static const uint8_t mins[3] = {1, 50, 100};
    static const int fans[4] = {-1, 0, 50, 100};
    static const uint8_t want[3][4] = {
        {1, 1, 51, 100},
        {50, 50, 75, 100},
        {100, 100, 100, 100},
    };

    for (int m = 0; m < 3; m++) {
        for (int f = 0; f < 4; f++) {
            CHECK(pd_fx_effective_speed(mins[m], true, fans[f]) == want[m][f]);
            /* Without the option the fan never matters. */
            CHECK(pd_fx_effective_speed(mins[m], false, fans[f]) == mins[m]);
        }
    }
    /* Rounding to the nearest integer: 30 + 70 * 47 / 100 = 62.9. */
    CHECK(pd_fx_effective_speed(30, true, 47) == 63);
    /* Out-of-range inputs stay inside 1..100. */
    CHECK(pd_fx_effective_speed(30, true, 250) == 100);
    CHECK(pd_fx_effective_speed(0, true, -1) == 1);
    CHECK(pd_fx_effective_speed(200, false, -1) == 100);
    /* The result never falls with a rising fan. */
    for (unsigned speed = 1; speed <= 100; speed++) {
        uint8_t last = 0;
        for (int fan = 0; fan <= 100; fan++) {
            uint8_t eff = pd_fx_effective_speed((uint8_t)speed, true, fan);
            CHECK(eff >= speed && eff <= 100 && eff >= last);
            last = eff;
        }
    }
    printf("effective speed ok\n");
}

/*
 * Contract: pd_fx_clock_tick returns the monotonic time while the effect and the speed stay the same, so
 * the animation does not drift without a speed change. Defect caught: an offset applied on the first tick
 * or on every tick of an unchanged speed, which makes the bar step on every frame. No other test covers
 * the unchanged clock; the continuity test below changes the speed and cannot see a constant offset.
 */
static void test_clock_unchanged(void)
{
    /* The returned animation time is the literal monotonic input time. */
    for (int fx = 0; fx < PD_FX_COUNT; fx++) {
        pd_fx_clock_t clock;
        int same = 1;

        memset(&clock, 0, sizeof(clock));
        for (uint32_t t = 123456; t < 123456 + 20000; t += 33) {
            same = same && pd_fx_clock_tick(&clock, t, (pd_fx_t)fx, 37) == t;
        }
        CHECK(same);
    }
    /* A break keeps the offset and does not align. */
    {
        pd_fx_clock_t clock;
        memset(&clock, 0, sizeof(clock));
        CHECK(pd_fx_clock_tick(&clock, 1000, PD_FX_RAINBOW, 20) == 1000);
        pd_fx_clock_break(&clock);
        CHECK(pd_fx_clock_tick(&clock, 1033, PD_FX_RAINBOW, 90) == 1033 && clock.offset_ms == 0);
    }
    /* A different effect does not align either. */
    {
        pd_fx_clock_t clock;
        memset(&clock, 0, sizeof(clock));
        CHECK(pd_fx_clock_tick(&clock, 1000, PD_FX_RAINBOW, 20) == 1000);
        CHECK(pd_fx_clock_tick(&clock, 1033, PD_FX_BREATHING, 90) == 1033);
    }
    /* A NULL clock passes the time through. */
    CHECK(pd_fx_clock_tick(NULL, 77, PD_FX_WAVE, 50) == 77);
    printf("clock unchanged ok\n");
}

/*
 * Literal cycle lengths of the effects that the continuity test drives: the documented animation period
 * at each speed, and for the strobe the flash period max(334, period / 6). These are test data, not a
 * call to pd_fx_period_ms, so a broken period table cannot move the expected cycle with it.
 */
static const struct {
    uint8_t speed;      /* Profile speed of the row. */
    uint32_t period;    /* Animation period of the row in milliseconds. */
    uint32_t flash;     /* Strobe flash period of the row in milliseconds. */
} k_cycles[] = {
    {20u, 4699u, 783u},
    {25u, 4085u, 680u},
    {36u, 3002u, 500u},
    {52u, 1918u, 334u},
    {60u, 1533u, 334u},
    {68u, 1225u, 334u},
    {84u, 783u, 334u},
    {90u, 662u, 334u},
    {100u, 500u, 334u},
};

/* Returns the literal cycle length of one effect at one tested speed, or 0 when the row is absent. */
static uint32_t literal_cycle(pd_fx_t fx, uint8_t speed)
{
    for (size_t i = 0; i < sizeof(k_cycles) / sizeof(k_cycles[0]); i++) {
        if (k_cycles[i].speed == speed) {
            return fx == PD_FX_STROBE ? k_cycles[i].flash : k_cycles[i].period;
        }
    }
    return 0;
}

/* Smallest distance between two cycle fractions, 0..0.5. */
static double circ_delta(double a, double b)
{
    double d = a - b;

    while (d > 0.5) {
        d -= 1.0;
    }
    while (d < -0.5) {
        d += 1.0;
    }
    return d;
}

/*
 * Contract: pd_fx_clock_tick keeps the position inside the effect cycle when the speed changes, for every
 * animated effect, so a fan that follows speed_fan does not make the bar jump. The cycle is the animation
 * period, or the strobe flash period. Defect caught: a missing or wrong cycle length for an effect, a
 * proportional position that is not carried across the change, or a strobe change that adds a flash.
 * No other test covers a speed change; test_clock_unchanged holds the speed fixed. The expected cycle
 * lengths below are literal test data.
 */
static void test_clock_continuity(void)
{
    /* Speed steps, like a fan that rises and falls under a profile with a minimum. */
    static const uint8_t speeds[] = {20, 20, 20, 36, 52, 68, 84, 100, 100, 60, 25, 20, 20, 90, 20};
    static const pd_fx_t fxs[] = {PD_FX_BREATHING, PD_FX_STROBE, PD_FX_WAVE, PD_FX_MARQUEE, PD_FX_COLOR_CYCLE,
                                  PD_FX_RAINBOW, PD_FX_TEMPERATURE, PD_FX_THERMOMETER, PD_FX_CYLON, PD_FX_CHASE,
                                  PD_FX_TWIN_CHASE, PD_FX_RAINBOW_CHASE};

    for (size_t k = 0; k < sizeof(fxs) / sizeof(fxs[0]); k++) {
        pd_fx_t fx = fxs[k];
        pd_profile_t profile = solid_profile(fx, (pd_rgb_t){255, 255, 255}, 20);
        pd_fx_clock_t clock;
        pd_fx_params_t in = {.count = 25, .time_ms = 0, .progress = -1};
        pd_fx_frame_t frame;
        uint32_t t = 4000000000u; /* Close to the 32-bit wrap, to cover offset arithmetic. */
        double last_frac = -1.0;
        uint32_t last_cycle = 0;
        int max_step_ok = 1;
        int max_level_jump = 0;
        int last_level = -1;
        int changes = 0;

        memset(&clock, 0, sizeof(clock));
        for (size_t seg = 0; seg < sizeof(speeds); seg++) {
            /* Each speed lasts a random-ish number of frames. */
            for (int i = 0; i < 17 + (int)(seg % 5) * 11; i++, t += 33) {
                uint8_t speed = speeds[seg];
                uint32_t cycle = literal_cycle(fx, speed);
                uint32_t anim;

                if (cycle == 0) {
                    CHECK(!"speed missing from k_cycles");
                    break;
                }
                anim = pd_fx_clock_tick(&clock, t, fx, speed);
                double frac = (double)(anim % cycle) / (double)cycle;

                if (last_frac >= 0.0) {
                    /* One frame advances the position by 33 ms of the previous cycle length, within rounding.
                     * On a frame with a speed change, the old speed carries the position over. */
                    double step = circ_delta(frac, last_frac);
                    double want = 33.0 / (double)last_cycle;
                    if (step < want - 0.004 || step > want + 0.004) {
                        max_step_ok = 0;
                    }
                }
                last_frac = frac;
                last_cycle = cycle;
                if (i == 0 && seg > 0 && speeds[seg] != speeds[seg - 1]) {
                    changes++;
                }
                if (fx == PD_FX_BREATHING) {
                    in.time_ms = anim;
                    profile.speed = speed;
                    pd_fx_render(&frame, &profile, &in);
                    if (last_level >= 0) {
                        int d = (int)frame.px[0].r - last_level;
                        if (d < 0) {
                            d = -d;
                        }
                        if (d > max_level_jump) {
                            max_level_jump = d;
                        }
                    }
                    last_level = frame.px[0].r;
                }
            }
        }
        CHECK(changes >= 8);
        CHECK(max_step_ok);
        if (fx == PD_FX_BREATHING) {
            /* The change must not step more than the literal steepest steady frame at speed 100, which is
             * 53 of 255 per 33 ms, plus rounding. */
            CHECK(max_level_jump <= 53 + 3);
        }
    }

    /* The aligned animation time reaches the renderer: at 1000 ms the wave runs at speed 20, and at
     * 1033 ms the speed rises to 80, where the documented scaling puts the position 192 ms into the new
     * cycle. The literal frame fixes every pixel of that aligned wave; a missing cycle length leaves the
     * time at 1033 ms and fails. */
    {
        pd_fx_clock_t clock;
        pd_fx_params_t in = {.count = 25, .time_ms = 0, .progress = -1};
        pd_profile_t profile = solid_profile(PD_FX_WAVE, (pd_rgb_t){255, 255, 255}, 80);
        pd_fx_frame_t frame;

        memset(&clock, 0, sizeof(clock));
        (void)pd_fx_clock_tick(&clock, 1000, PD_FX_WAVE, 20);
        in.time_ms = pd_fx_clock_tick(&clock, 1033, PD_FX_WAVE, 80);
        CHECK(in.time_ms == 192);
        pd_fx_render(&frame, &profile, &in);
        CHECK_FRAME(&frame, k_clock_wave_80_1033, 25);
    }
    printf("clock continuity ok\n");
}

static pd_music_t make_music(pd_music_fx_t fx, pd_rgb_t color, uint8_t speed, uint8_t sensitivity)
{
    pd_music_t m;

    memset(&m, 0, sizeof(m));
    m.fx = fx;
    m.color = color;
    m.brightness = 100;
    m.speed = speed;
    m.sensitivity = sensitivity;
    return m;
}

static pd_audio_level_t sound(uint8_t level, uint32_t beat_seq)
{
    pd_audio_level_t in = {.live = true, .level = level, .beat_seq = beat_seq};

    return in;
}

static int same_color(pd_rgb_t a, pd_rgb_t b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b;
}

static int frame_symmetric(const pd_fx_frame_t *frame)
{
    for (size_t i = 0; i < frame->count; i++) {
        size_t mirror = frame->count - 1u - i;

        if (!same_color(frame->px[i], frame->px[mirror])) {
            return 0;
        }
    }
    return 1;
}

/*
 * Invariants: silence on a live input and a dead microphone both show the base glow of the palette color
 * at 20 percent before gamma, for every music effect and every palette, and the bar never goes dark.
 * Plausible defects: a renderer branch returns black, a new effect forgets the glow floor, a palette
 * shifts the bar but not the glow, or the glow ignores the profile colour.
 * The old test covered only pulse, level, and beat with the fixed palette, so it cannot detect a missing
 * floor in bloom, rings, flow, or spark, or a palette that leaves the glow unchanged. The scaled output of
 * the strip pipeline for this glow is checked in test/host/light/test_light.c, which runs main_output().
 */
static void test_music_glow(void)
{
    static const pd_music_fx_t fxs[] = {PD_MFX_PULSE, PD_MFX_LEVEL, PD_MFX_BEAT, PD_MFX_BLOOM,
                                        PD_MFX_RINGS, PD_MFX_FLOW, PD_MFX_SPARK};
    static const pd_music_palette_t pals[] = {PD_MPAL_FIXED, PD_MPAL_BEAT, PD_MPAL_RAINBOW};
    pd_rgb_t color = {0, 176, 255};
    pd_rgb_t glow = {0, 35, 51};
    pd_fx_frame_t frame;

    for (size_t f = 0; f < sizeof(fxs) / sizeof(fxs[0]); f++) {
        for (size_t p = 0; p < sizeof(pals) / sizeof(pals[0]); p++) {
            pd_music_t m = make_music(fxs[f], color, 50, 50);
            pd_fx_music_state_t st;
            pd_audio_level_t in = sound(0, 0);

            m.palette = pals[p];
            /* Silence on a live input shows the base glow from every effect and palette. */
            memset(&st, 0, sizeof(st));
            pd_fx_music(&frame, 25, &m, &in, 0, &st);
            CHECK(frame.count == 25);
            for (size_t i = 0; i < 25; i++) {
                CHECK(same_color(frame.px[i], glow));
            }
            /* A dead microphone shows the same glow. */
            in.live = false;
            memset(&st, 0, sizeof(st));
            pd_fx_music(&frame, 25, &m, &in, 0, &st);
            for (size_t i = 0; i < 25; i++) {
                CHECK(same_color(frame.px[i], glow));
            }
        }
    }

    /* The glow follows the profile colour: 20 percent of it, before gamma. */
    {
        pd_music_t m = make_music(PD_MFX_PULSE, color, 50, 50);
        pd_fx_music_state_t st;
        pd_audio_level_t in = sound(0, 0);

        memset(&st, 0, sizeof(st));
        pd_fx_music(&frame, 25, &m, &in, 0, &st);
        CHECK(same_color(frame.px[0], glow));
    }

    /* The rainbow palette moves the glow hue with time even without sound. */
    {
        pd_music_t m = make_music(PD_MFX_PULSE, (pd_rgb_t){255, 0, 0}, 50, 50);
        pd_fx_music_state_t st;
        pd_audio_level_t in = sound(0, 0);
        pd_rgb_t want = {26, 51, 0};

        m.palette = PD_MPAL_RAINBOW;
        memset(&st, 0, sizeof(st));
        pd_fx_music(&frame, 25, &m, &in, 4000, &st);
        CHECK(st.hue_offset == 64);
        for (size_t i = 0; i < 25; i++) {
            CHECK(same_color(frame.px[i], want));
        }
    }
    printf("music glow ok\n");
}

/*
 * Invariants: the pulse effect paints the whole bar with the profile colour scaled by the
 * envelope, with the base glow as the minimum, and the result never falls when the level rises.
 * Plausible defects: a wrong scale function, per-pixel drift, a missing glow floor, or an effect that
 * leaves unlit pixels. No existing test calls the music renderer, and test_effects() only checks
 * the printer effects, so no other test protects this contract. The level sweep makes the
 * monotonic rule fail on a nonlinear or inverted mapping, which a single-level check would miss.
 */
static void test_music_pulse(void)
{
    pd_music_t m = make_music(PD_MFX_PULSE, (pd_rgb_t){255, 255, 255}, 50, 50);
    pd_fx_frame_t frame;
    int last = -1;

    for (int level = 0; level <= 255; level += 5) {
        pd_fx_music_state_t st;
        pd_audio_level_t in = sound((uint8_t)level, 0);

        memset(&st, 0, sizeof(st));
        pd_fx_music(&frame, 25, &m, &in, 0, &st);
        /* The whole bar shows one value, and the value never falls with a rising level. */
        CHECK((int)frame.px[0].r >= last);
        last = frame.px[0].r;
        for (size_t i = 1; i < 25; i++) {
            CHECK(px_is(&frame, i, frame.px[0].r, frame.px[0].g, frame.px[0].b));
        }
    }
    CHECK(last == 255);
    printf("music pulse ok\n");
}

/*
 * Invariants: sensitivity scales the level after automatic gain, with 50 as x1, 100 as x4, 1 as
 * x0.25, and the result clamped to 255. The attack is immediate. Plausible defects: a gain curve with
 * wrong endpoints, a missing clamp, or an envelope that ramps up instead of attacking at once. No
 * existing test reads pd_fx_music_state_t, and the period and speed tests cover animation timing
 * only. The documented points, a gain below the clamp, and the clamp are all checked, so the mapping
 * cannot shift by a segment without a failure.
 */
static void test_music_sensitivity(void)
{
    static const uint8_t sens[3] = {1, 50, 100};
    /* 240 at 50 is 240; at 100 the x4 gain clamps to 255; at 1 a quarter of 240 is 60, above the glow. */
    static const uint8_t want[3] = {60, 240, 255};
    pd_fx_frame_t frame;

    for (int k = 0; k < 3; k++) {
        pd_music_t m = make_music(PD_MFX_PULSE, (pd_rgb_t){255, 255, 255}, 50, sens[k]);
        pd_fx_music_state_t st;
        pd_audio_level_t in = sound(240, 0);

        memset(&st, 0, sizeof(st));
        pd_fx_music(&frame, 25, &m, &in, 0, &st);
        CHECK(frame.px[0].r == want[k]);
        /* The attack is immediate: the first frame already holds the scaled level. */
        CHECK((st.env_q8 >> 8) == want[k]);
    }
    /* At sensitivity 100 the gain is x4 below the clamp: 48 becomes 192, where a x2 gain would give 96. */
    {
        pd_music_t m = make_music(PD_MFX_PULSE, (pd_rgb_t){255, 255, 255}, 50, 100);
        pd_fx_music_state_t st;
        pd_audio_level_t in = sound(48, 0);

        memset(&st, 0, sizeof(st));
        pd_fx_music(&frame, 25, &m, &in, 0, &st);
        CHECK(frame.px[0].r == 192);
        CHECK((st.env_q8 >> 8) == 192);
    }
    /* A full level at the lowest sensitivity is a quarter of full scale. */
    {
        pd_music_t m = make_music(PD_MFX_PULSE, (pd_rgb_t){255, 255, 255}, 50, 1);
        pd_fx_music_state_t st;
        pd_audio_level_t in = sound(255, 0);

        memset(&st, 0, sizeof(st));
        pd_fx_music(&frame, 25, &m, &in, 0, &st);
        CHECK(frame.px[0].r == 64);
    }
    printf("music sensitivity ok\n");
}

/*
 * Invariants: the level effect lights pixels from the strip start in proportion to the envelope,
 * with one partial boundary pixel, while unlit pixels show the glow. A peak pixel holds about
 * 0.5 s and then falls. Plausible defects: an off-by-one lit length, no boundary pixel, a peak that
 * never holds or falls in the same frame, or a peak that lights the whole unlit tail. No existing
 * test covers this effect; test_progress_fill() covers pd_fx_fill(), which is a different
 * renderer with no peak. This test is stronger because it checks the bar length, the exact
 * boundary blend, and three points of the hold and fall path.
 */
static void test_music_level(void)
{
    pd_music_t m = make_music(PD_MFX_LEVEL, (pd_rgb_t){255, 255, 255}, 1, 50);
    pd_fx_music_state_t st;
    pd_audio_level_t in = sound(128, 0);
    pd_fx_frame_t frame;

    /* A half level lights about half of the bar, with a partial boundary pixel. */
    memset(&st, 0, sizeof(st));
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    for (size_t i = 0; i < 12; i++) {
        CHECK(px_is(&frame, i, 255, 255, 255));
    }
    /* The boundary pixel blends between the full colour and the glow. */
    CHECK(frame.px[12].r > 51 && frame.px[12].r < 255);
    CHECK(px_is(&frame, 13, 51, 51, 51));
    for (size_t i = 14; i < 25; i++) {
        CHECK(px_is(&frame, i, 51, 51, 51));
    }

    /* A full level lights every pixel and starts a 500 ms peak hold. */
    memset(&st, 0, sizeof(st));
    in.level = 255;
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    CHECK(st.peak_q8 == st.env_q8);
    for (size_t i = 0; i < 25; i++) {
        CHECK(px_is(&frame, i, 255, 255, 255));
    }

    /* The level falls, but the peak pixel holds at the end of the bar. */
    in.level = 0;
    pd_fx_music(&frame, 25, &m, &in, 400, &st);
    CHECK(st.peak_q8 > st.env_q8);
    CHECK(px_is(&frame, 20, 51, 51, 51));
    CHECK(px_is(&frame, 24, 255, 255, 255));

    /* After the hold the peak falls with the release speed. */
    pd_fx_music(&frame, 25, &m, &in, 900, &st);
    CHECK(st.peak_q8 < 65280);
    CHECK(st.peak_q8 > st.env_q8);
    CHECK(px_is(&frame, 18, 255, 255, 255));
    CHECK(px_is(&frame, 24, 51, 51, 51));

    /* The peak keeps falling toward the start of the bar. */
    pd_fx_music(&frame, 25, &m, &in, 1600, &st);
    CHECK(st.peak_q8 < 47872);
    CHECK(px_is(&frame, 6, 255, 255, 255));
    CHECK(px_is(&frame, 24, 51, 51, 51));
    printf("music level ok\n");
}

/*
 * Invariants: a new beat_seq flashes the bar to full in the palette base color, and the fixed palette
 * keeps the profile hue, so the flash starts and stays at the profile color. A repeated sequence does not
 * flash again and the flash fades with the release speed. Plausible defects: the removed built-in hue step
 * is still applied, the flash uses the profile color instead of the palette base, or a repeated sequence
 * retriggers. The old test asserted the built-in 40-step hue rotation that the palette contract removes, so
 * it would fail on correct code; this test keeps the flash and fade coverage for the fixed palette.
 */
static void test_music_beat(void)
{
    pd_music_t m = make_music(PD_MFX_BEAT, (pd_rgb_t){255, 0, 0}, 100, 50);
    pd_fx_music_state_t st;
    pd_audio_level_t in = sound(0, 0);
    pd_fx_frame_t frame;

    /* The first frame adopts the current beat sequence and shows the glow. */
    memset(&st, 0, sizeof(st));
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    CHECK(px_is(&frame, 0, 51, 0, 0));

    /* A new beat sequence flashes the bar to full in the profile colour. */
    in.beat_seq = 1;
    pd_fx_music(&frame, 25, &m, &in, 10, &st);
    CHECK(px_is(&frame, 0, 255, 0, 0));
    for (size_t i = 1; i < 25; i++) {
        CHECK(px_is(&frame, i, 255, 0, 0));
    }

    /* A repeated sequence does not flash again; the flash fades with the release speed. */
    pd_fx_music(&frame, 25, &m, &in, 20, &st);
    CHECK(frame.px[0].r < 255);
    CHECK(st.flash_q8 < 65280);

    /* The next new beat flashes again in the profile colour: the fixed palette keeps the hue. */
    in.beat_seq = 2;
    pd_fx_music(&frame, 25, &m, &in, 30, &st);
    CHECK(px_is(&frame, 0, 255, 0, 0));
    CHECK(st.hue_offset == 0);

    /* A repeated sequence keeps fading. */
    pd_fx_music(&frame, 25, &m, &in, 40, &st);
    CHECK(frame.px[0].r < 255);
    printf("music beat ok\n");
}

/*
 * Invariants: the release follows elapsed milliseconds, not frames. It takes about 1.5 s at speed 1
 * and about 80 ms at speed 100, measured from full to zero, and the attack is immediate. Plausible
 * defects: a release driven by frames instead of milliseconds, an inverted or flat speed map, or an
 * envelope that does not reach zero. No existing test covers the music envelope; test_speed_curve()
 * checks the animation period table, which is a different quantity. The endpoint measurement uses
 * irregular gaps, and the literal checkpoints at speed 100 pin 816 units of fall per millisecond
 * whatever the frame rate.
 */

/* Gaps of the endpoint measurement in milliseconds; irregular, so a fixed fall per frame cannot match. */
static const uint32_t k_release_gaps[] = {7u, 13u, 25u, 4u, 41u};

static uint32_t music_release_time(uint8_t speed)
{
    pd_music_t m = make_music(PD_MFX_PULSE, (pd_rgb_t){255, 255, 255}, speed, 50);
    pd_fx_music_state_t st;
    pd_audio_level_t in = sound(255, 0);
    pd_fx_frame_t frame;
    /* Elapsed time of the release. */
    uint32_t t = 0;

    memset(&st, 0, sizeof(st));
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    if (st.env_q8 != 65280) {
        return 0;
    }
    in.level = 0;
    for (int i = 0; i < 400; i++) {
        t += k_release_gaps[i % (int)(sizeof(k_release_gaps) / sizeof(k_release_gaps[0]))];
        pd_fx_music(&frame, 25, &m, &in, t, &st);
        if (st.env_q8 == 0) {
            return t;
        }
    }
    return t;
}

static void test_music_release(void)
{
    uint32_t slow = music_release_time(1);
    uint32_t fast = music_release_time(100);

    /* Speed 1 falls in about 1.5 s and speed 100 in about 80 ms, within 20 percent. */
    CHECK(slow >= 1200 && slow <= 1800);
    CHECK(fast >= 64 && fast <= 96);
    CHECK(fast < slow);

    /* Uneven frames at speed 100: the 80 ms fall removes 816 units per millisecond of elapsed time, so
     * the envelope is 57120 after 10 ms, 44880 after 25 ms, 44064 after 26 ms, and 40800 after 30 ms.
     * A step per frame that ignores the frame duration gives other values after the second frame. */
    {
        pd_music_t m = make_music(PD_MFX_PULSE, (pd_rgb_t){255, 255, 255}, 100, 50);
        pd_fx_music_state_t st;
        pd_audio_level_t in = sound(255, 0);
        pd_fx_frame_t frame;

        memset(&st, 0, sizeof(st));
        pd_fx_music(&frame, 25, &m, &in, 0, &st);
        CHECK(st.env_q8 == 65280);
        in.level = 0;
        pd_fx_music(&frame, 25, &m, &in, 10, &st);
        CHECK(st.env_q8 == 57120);
        pd_fx_music(&frame, 25, &m, &in, 25, &st);
        CHECK(st.env_q8 == 44880);
        pd_fx_music(&frame, 25, &m, &in, 26, &st);
        CHECK(st.env_q8 == 44064);
        pd_fx_music(&frame, 25, &m, &in, 30, &st);
        CHECK(st.env_q8 == 40800);
    }
    printf("music release ok: speed 1 %u ms, speed 100 %u ms\n", (unsigned)slow, (unsigned)fast);
}

/*
 * Invariants: fixed keeps the profile hue, beat adds exactly 40 wheel steps to the profile hue on every new
 * beat, and rainbow drifts one full turn in about 16 s and adds 16 steps on every new beat. The palette
 * rotates hue while keeping saturation and value. Plausible defects: a palette that skips or double-counts
 * a beat, wraps the rainbow at the wrong time, or changes the profile value instead of only its hue. No
 * existing test covers the palette; test_music_beat covers only the flash and fade path.
 */
static void test_music_palette(void)
{
    pd_fx_frame_t frame;
    pd_audio_level_t in = sound(255, 0);
    pd_fx_music_state_t st;
    pd_music_t m = make_music(PD_MFX_PULSE, (pd_rgb_t){255, 0, 0}, 100, 50);

    /* Fixed keeps the profile hue through beats and time. */
    m.palette = PD_MPAL_FIXED;
    memset(&st, 0, sizeof(st));
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    CHECK(px_is(&frame, 0, 255, 0, 0));
    CHECK(st.hue_offset == 0);
    in.beat_seq = 1;
    pd_fx_music(&frame, 25, &m, &in, 20, &st);
    CHECK(px_is(&frame, 0, 255, 0, 0));
    in.beat_seq = 2;
    pd_fx_music(&frame, 25, &m, &in, 40, &st);
    CHECK(px_is(&frame, 0, 255, 0, 0));
    CHECK(st.hue_offset == 0);

    /* Beat adds 40 wheel steps to the profile hue on every new beat. */
    m.palette = PD_MPAL_BEAT;
    memset(&st, 0, sizeof(st));
    in = sound(255, 0);
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    CHECK(st.hue_offset == 0);
    in.beat_seq = 1;
    pd_fx_music(&frame, 25, &m, &in, 20, &st);
    CHECK(st.hue_offset == 40);
    CHECK(px_is(&frame, 0, 255, 237, 0));
    in.beat_seq = 2;
    pd_fx_music(&frame, 25, &m, &in, 40, &st);
    CHECK(st.hue_offset == 80);
    CHECK(px_is(&frame, 0, 36, 255, 0));
    in.beat_seq = 3;
    pd_fx_music(&frame, 25, &m, &in, 60, &st);
    CHECK(st.hue_offset == 120);
    CHECK(px_is(&frame, 0, 0, 255, 201));

    /* Rainbow drifts with time and adds 16 steps on each new beat. */
    m.palette = PD_MPAL_RAINBOW;
    memset(&st, 0, sizeof(st));
    in = sound(255, 0);
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    CHECK(st.hue_offset == 0);
    pd_fx_music(&frame, 25, &m, &in, 4000, &st);
    CHECK(st.hue_offset == 64);
    CHECK(px_is(&frame, 0, 131, 255, 0));
    in.beat_seq = 1;
    pd_fx_music(&frame, 25, &m, &in, 4000, &st);
    CHECK(st.hue_offset == 80);
    CHECK(px_is(&frame, 0, 36, 255, 0));
    in.beat_seq = 2;
    pd_fx_music(&frame, 25, &m, &in, 4000, &st);
    CHECK(st.hue_offset == 96);
    CHECK(px_is(&frame, 0, 0, 255, 59));

    /* A run without beats turns the full wheel in 16 s. */
    memset(&st, 0, sizeof(st));
    in = sound(255, 0);
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    pd_fx_music(&frame, 25, &m, &in, 8000, &st);
    CHECK(st.hue_offset == 128);
    pd_fx_music(&frame, 25, &m, &in, 15999, &st);
    CHECK(st.hue_offset == 255);
    pd_fx_music(&frame, 25, &m, &in, 16000, &st);
    CHECK(st.hue_offset == 0);
    printf("music palette ok\n");
}

/*
 * Invariants: bloom is symmetric about the center at odd and even counts, the bar starts at the center and
 * grows to both ends with a partial boundary, the peak holds about 0.5 s and then falls inward, and the hue
 * runs from the base at the center to +60 at the ends. Plausible defects: an off-by-one center for even
 * counts, a bar measured from the strip start, a peak that never moves or holds forever, or a hue gradient
 * that runs in the wrong direction. No existing test renders bloom; test_music_level covers the one-sided
 * level bar, which has a different center and no gradient.
 */
static void test_music_bloom(void)
{
    pd_fx_frame_t frame;
    pd_audio_level_t in = sound(128, 0);
    pd_fx_music_state_t st;
    pd_music_t m = make_music(PD_MFX_BLOOM, (pd_rgb_t){255, 255, 255}, 1, 50);

    /* A half level lights six distance steps on each side, then a boundary and the glow. */
    memset(&st, 0, sizeof(st));
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    CHECK(frame.count == 25);
    CHECK(frame_symmetric(&frame));
    CHECK(px_is(&frame, 12, 255, 255, 255));
    CHECK(px_is(&frame, 7, 255, 255, 255));
    CHECK(px_is(&frame, 6, 157, 157, 157));
    CHECK(px_is(&frame, 5, 51, 51, 51));

    /* An even pixel count keeps both middle pixels at the center. */
    memset(&st, 0, sizeof(st));
    pd_fx_music(&frame, 24, &m, &in, 0, &st);
    CHECK(frame_symmetric(&frame));
    CHECK(px_is(&frame, 11, 255, 255, 255));
    CHECK(px_is(&frame, 12, 255, 255, 255));
    CHECK(px_is(&frame, 10, 255, 255, 255));
    CHECK(px_is(&frame, 5, 55, 55, 55));
    CHECK(px_is(&frame, 4, 51, 51, 51));

    /* A full level lights the whole bar, with the base hue at the center and +60 at the ends. */
    m.color.r = 255;
    m.color.g = 0;
    m.color.b = 0;
    memset(&st, 0, sizeof(st));
    in.level = 255;
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    CHECK(px_is(&frame, 12, 255, 0, 0));
    CHECK(px_is(&frame, 13, 255, 29, 0));
    CHECK(px_is(&frame, 24, 155, 255, 0));

    /* A full level holds the peak at both ends for about 0.5 s, then it falls inward. */
    memset(&st, 0, sizeof(st));
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    CHECK(st.peak_q8 == st.env_q8);
    in.level = 0;
    pd_fx_music(&frame, 25, &m, &in, 400, &st);
    CHECK(st.peak_q8 > st.env_q8);
    CHECK(px_is(&frame, 0, 155, 255, 0));
    CHECK(px_is(&frame, 24, 155, 255, 0));
    pd_fx_music(&frame, 25, &m, &in, 900, &st);
    CHECK(st.peak_q8 < 65280);
    CHECK(st.peak_q8 > st.env_q8);
    CHECK(px_is(&frame, 0, 51, 0, 0));
    CHECK(px_is(&frame, 24, 51, 0, 0));
    CHECK(px_is(&frame, 3, 244, 255, 0));
    pd_fx_music(&frame, 25, &m, &in, 1600, &st);
    CHECK(px_is(&frame, 9, 255, 88, 0));
    CHECK(px_is(&frame, 7, 51, 0, 0));
    printf("music bloom ok\n");
}

/*
 * Contract: docs/API.md: `rings` sends a symmetric ring from the center outward on each beat, travel takes
 * about 600 ms at speed 1 and 250 ms at speed 100, the effect keeps four rings with the oldest replaced,
 * and birth brightness is at least 50 percent. Defect caught: a ring that moves only one way, a travel
 * time that ignores the speed, a fifth ring that overwrites a younger ring, or a birth level below the
 * minimum. No other test renders rings; test_music_beat covers only the beat flash. The replacement case
 * reads the rendered pixels after the fifth beat, not the private ring slots, so a different correct
 * storage representation cannot fail it.
 */
static void test_music_rings(void)
{
    pd_fx_frame_t frame;
    pd_audio_level_t in = sound(255, 0);
    pd_fx_music_state_t st;
    pd_music_t m = make_music(PD_MFX_RINGS, (pd_rgb_t){255, 255, 255}, 1, 50);
    uint32_t seen = 0;
    uint32_t start = 10;

    /* The first beat starts a ring at the center and leaves the ends at the glow. */
    memset(&st, 0, sizeof(st));
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    in.beat_seq = 1;
    pd_fx_music(&frame, 25, &m, &in, start, &st);
    CHECK(frame_symmetric(&frame));
    CHECK(px_is(&frame, 12, 255, 255, 255));
    CHECK(px_is(&frame, 0, 51, 51, 51));
    CHECK(px_is(&frame, 24, 51, 51, 51));

    /* At speed 1 the ring reaches the end in about 600 ms. */
    for (uint32_t t = start + 5; t <= start + 1200; t += 5) {
        pd_fx_music(&frame, 25, &m, &in, t, &st);
        if (frame.px[24].r > 60) {
            seen = t - start;
            break;
        }
    }
    CHECK(seen >= 480 && seen <= 720);
    printf("music rings speed 1 travel %u ms\n", (unsigned)seen);

    /* At speed 100 the ring reaches the end in about 250 ms. */
    m.speed = 100;
    memset(&st, 0, sizeof(st));
    in = sound(255, 0);
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    in.beat_seq = 1;
    pd_fx_music(&frame, 25, &m, &in, start, &st);
    seen = 0;
    for (uint32_t t = start + 5; t <= start + 1200; t += 5) {
        pd_fx_music(&frame, 25, &m, &in, t, &st);
        if (frame.px[24].r > 60) {
            seen = t - start;
            break;
        }
    }
    CHECK(seen >= 200 && seen <= 300);
    printf("music rings speed 100 travel %u ms\n", (unsigned)seen);

    /* The fifth beat replaces the oldest ring: after five beats 100 ms apart at speed 1 the visible
     * pattern at 420 ms is the literal frame. A ring from the first beat would still be bright at distance
     * 8 (pixels 4 and 20); both are the glow in the literal frame, so a replacement that overwrote a
     * younger ring fails here. */
    m.speed = 1;
    memset(&st, 0, sizeof(st));
    in = sound(255, 0);
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    for (uint32_t beat = 1; beat <= 5; beat++) {
        in.beat_seq = beat;
        pd_fx_music(&frame, 25, &m, &in, 10u + 100u * (beat - 1u), &st);
    }
    pd_fx_music(&frame, 25, &m, &in, 420, &st);
    CHECK_FRAME(&frame, k_rings_5beats_420, 25);
    CHECK(px_is(&frame, 4, 51, 51, 51) && px_is(&frame, 20, 51, 51, 51));

    /* A ring keeps at least half brightness even when the level at birth is zero. */
    memset(&st, 0, sizeof(st));
    in = sound(0, 0);
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    in.beat_seq = 1;
    pd_fx_music(&frame, 25, &m, &in, 10, &st);
    CHECK(px_is(&frame, 12, 128, 128, 128));

    /* The even count mirrors around the middle pair. */
    memset(&st, 0, sizeof(st));
    in = sound(255, 0);
    pd_fx_music(&frame, 24, &m, &in, 0, &st);
    in.beat_seq = 1;
    pd_fx_music(&frame, 24, &m, &in, 100, &st);
    pd_fx_music(&frame, 24, &m, &in, 160, &st);
    CHECK(frame_symmetric(&frame));
    printf("music rings ok\n");
}

/*
 * Contract: docs/API.md: `flow` streams loudness colors from the center outward; the center pixel follows
 * the current loudness, older values move outward at about 10 pixels per second at speed 1 and 30 at speed
 * 100, and the hue moves by loudness * 170 / 255 while the value follows loudness. Defect caught: a stream
 * that never shifts, a push rate that ignores the speed, a hue that is fixed or inverted, or a value that
 * ignores loudness. No other test renders flow; the level test covers a different one-sided renderer. The
 * push-rate cases read the displaced rendered pixels, not the private history array.
 */
static void test_music_flow(void)
{
    static const uint8_t levels[] = {64, 128, 191, 255};
    static const uint8_t want[][3] = {{64, 62, 0}, {3, 128, 0}, {0, 191, 182}, {0, 12, 255}};
    pd_fx_frame_t frame;
    pd_audio_level_t in = sound(255, 0);
    pd_fx_music_state_t st;
    pd_music_t m = make_music(PD_MFX_FLOW, (pd_rgb_t){255, 0, 0}, 1, 50);

    /* The center pixel follows the current loudness and its hue. */
    memset(&st, 0, sizeof(st));
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    CHECK(frame_symmetric(&frame));
    CHECK(px_is(&frame, 12, 0, 12, 255));
    CHECK(px_is(&frame, 13, 51, 0, 0));

    /* The loudness-to-hue mapping keeps the base hue when quiet and moves two thirds of the wheel when loud. */
    for (size_t k = 0; k < sizeof(levels) / sizeof(levels[0]); k++) {
        memset(&st, 0, sizeof(st));
        in = sound(levels[k], 0);
        pd_fx_music(&frame, 25, &m, &in, 0, &st);
        CHECK(px_is(&frame, 12, want[k][0], want[k][1], want[k][2]));
    }

    /* At speed 100 one value moves outward about every 33 ms. */
    m = make_music(PD_MFX_FLOW, (pd_rgb_t){255, 0, 0}, 100, 1);
    memset(&st, 0, sizeof(st));
    in = sound(255, 0);
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    CHECK(px_is(&frame, 12, 64, 62, 0));
    in.level = 0;
    pd_fx_music(&frame, 25, &m, &in, 34, &st);
    CHECK(px_is(&frame, 12, 51, 0, 0));
    CHECK(px_is(&frame, 13, 64, 62, 0));
    pd_fx_music(&frame, 25, &m, &in, 67, &st);
    CHECK(px_is(&frame, 14, 64, 62, 0));

    /* At speed 1 one value moves outward every 100 ms. */
    m = make_music(PD_MFX_FLOW, (pd_rgb_t){255, 0, 0}, 1, 1);
    memset(&st, 0, sizeof(st));
    in = sound(255, 0);
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    CHECK(px_is(&frame, 12, 64, 62, 0));
    in.level = 0;
    pd_fx_music(&frame, 25, &m, &in, 100, &st);
    CHECK(px_is(&frame, 12, 51, 37, 0));
    CHECK(px_is(&frame, 13, 64, 62, 0));
    pd_fx_music(&frame, 25, &m, &in, 200, &st);
    CHECK(px_is(&frame, 14, 64, 62, 0));

    /* Over a longer window the loudness value reaches distance 10 in one second at speed 1 and distance 3
     * in 100 ms at speed 100. The displaced value is visible at the right-side pixel 12 + d and at its
     * mirror; the next distance outward is the glow. */
    m = make_music(PD_MFX_FLOW, (pd_rgb_t){255, 0, 0}, 1, 1);
    memset(&st, 0, sizeof(st));
    in = sound(255, 0);
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    in.level = 0;
    pd_fx_music(&frame, 25, &m, &in, 1000, &st);
    CHECK(px_is(&frame, 22, 64, 62, 0));
    CHECK(px_is(&frame, 2, 64, 62, 0));
    CHECK(px_is(&frame, 23, 51, 0, 0));
    printf("music flow speed 1 rate 10 px/s\n");
    m.speed = 100;
    memset(&st, 0, sizeof(st));
    in = sound(255, 0);
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    in.level = 0;
    pd_fx_music(&frame, 25, &m, &in, 100, &st);
    CHECK(px_is(&frame, 15, 64, 62, 0));
    CHECK(px_is(&frame, 9, 64, 62, 0));
    CHECK(px_is(&frame, 16, 51, 0, 0));
    printf("music flow speed 100 rate 30 px/s\n");

    /* The even count mirrors around the middle pair. */
    memset(&st, 0, sizeof(st));
    in = sound(128, 0);
    pd_fx_music(&frame, 24, &m, &in, 0, &st);
    CHECK(frame_symmetric(&frame));
    printf("music flow ok\n");
}

/*
 * Contract: docs/API.md: `spark` shows random sparks, denser when loud, with a burst on each beat. The
 * generator is deterministic for the same input state, a loud frame spawns level / 64 sparks, each new
 * beat adds six sparks, and sparks fade to the glow at the release speed. Defect caught: a generator
 * seeded from a global or the clock, a missing or repeated beat burst, a spawn count off by one, or
 * sparks that never clear. No other test renders spark; the glow test covers only the empty frame. The
 * counts read rendered pixels above the glow and the literal frames fix the exact deterministic pixels,
 * not the private spark arrays.
 */
static void test_music_spark(void)
{
    pd_fx_frame_t a;
    pd_fx_music_state_t st;
    pd_music_t m = make_music(PD_MFX_SPARK, (pd_rgb_t){255, 255, 255}, 100, 50);
    pd_audio_level_t in = sound(0, 0);

    /* One state through the level ramp gives the literal frames at 0, 100, and 200 ms. */
    memset(&st, 0, sizeof(st));
    for (uint32_t t = 0; t <= 200; t += 10) {
        in.level = (uint8_t)((t / 10u) * 13u);
        in.beat_seq = t / 100u;
        pd_fx_music(&a, 25, &m, &in, t, &st);
        if (t == 0) {
            CHECK_FRAME(&a, k_spark_seq_0, 25);
        }
        if (t == 100) {
            CHECK_FRAME(&a, k_spark_seq_100, 25);
        }
        if (t == 200) {
            CHECK_FRAME(&a, k_spark_seq_200, 25);
        }
    }

    /* A loud frame spawns three sparks, and a new beat adds six more. */
    memset(&st, 0, sizeof(st));
    in = sound(255, 0);
    pd_fx_music(&a, 100, &m, &in, 0, &st);
    CHECK(lit_above_glow(&a) == 3);
    memset(&st, 0, sizeof(st));
    in = sound(0, 0);
    pd_fx_music(&a, 100, &m, &in, 0, &st);
    CHECK(lit_above_glow(&a) == 0);
    in.beat_seq = 1;
    pd_fx_music(&a, 100, &m, &in, 10, &st);
    CHECK(lit_above_glow(&a) == 6);

    /* Without new sparks the beat burst fades to the glow at the release speed. */
    memset(&st, 0, sizeof(st));
    in = sound(0, 0);
    pd_fx_music(&a, 25, &m, &in, 0, &st);
    in.beat_seq = 1;
    pd_fx_music(&a, 25, &m, &in, 10, &st);
    CHECK(lit_above_glow(&a) == 6);
    for (uint32_t t = 20; t <= 210; t += 10) {
        pd_fx_music(&a, 25, &m, &in, t, &st);
    }
    CHECK(lit_above_glow(&a) == 0);
    for (size_t i = 0; i < 25; i++) {
        CHECK(px_is(&a, i, 51, 51, 51));
    }
    printf("music spark ok\n");
}


/*
 * Contract: the four theme effects use fixed palettes per theme and read the explicit ring flag, not the
 * LED count. Defect caught: a wrong stop color or order, a color input leaking into a theme, treating
 * count 12 as a ring while the flag says bar, or dropping the ring offset on idle. No existing test
 * renders a theme effect.
 */
static void test_theme_idle_and_ring_flag(void)
{
    static const pd_fx_t themes[4] = {PD_FX_LAGOON, PD_FX_SUNSET, PD_FX_ARCADE, PD_FX_PRISM};
    static const uint8_t expect[4][3] = {{0, 50, 48}, {56, 25, 18}, {18, 22, 56}, {11, 43, 50}};
    pd_fx_frame_t frame;

    for (size_t k = 0; k < 4; k++) {
        pd_profile_t profile = solid_profile(themes[k], (pd_rgb_t){200, 10, 10}, 50);
        pd_fx_params_t in = new_effect_params(12, 0, -1, true, PD_ST_IDLE, PD_FX_LAGOON, 0);

        pd_fx_render(&frame, &profile, &in);
        CHECK(frame.count == 12);
        for (size_t i = 0; i < 12; i++) {
            CHECK(px_is(&frame, i, expect[k][0], expect[k][1], expect[k][2]));
        }
    }
    {
        pd_profile_t profile = solid_profile(PD_FX_LAGOON, (pd_rgb_t){200, 10, 10}, 50);
        pd_fx_params_t in = new_effect_params(12, 0, -1, false, PD_ST_IDLE, PD_FX_LAGOON, 0);

        pd_fx_render(&frame, &profile, &in);
        CHECK(px_is(&frame, 6, 26, 55, 46));
        CHECK(px_is(&frame, 11, 10, 52, 47));
        in = new_effect_params(25, 0, -1, true, PD_ST_IDLE, PD_FX_LAGOON, 0);
        pd_fx_render(&frame, &profile, &in);
        CHECK(frame.count == 25);
        for (size_t i = 0; i < 25; i++) {
            CHECK(px_is(&frame, i, 0, 50, 48));
        }
    }
    printf("theme idle and ring flag ok\n");
}

/*
 * Contract: theme states render fixed looks with the profile fill semantics, the finished one-shot uses
 * elapsed_ms, speed scales the animation time, and manual/no-state uses printing without progress.
 * Defect caught: wrong state look or precedence, a generic fill that paints profile rest, missing track,
 * a progress edge that moves without progress, finished ignoring elapsed, or unlocked speed timing.
 * No existing test covers the theme effects; the literals are from the agreed prototype at speed 50.
 */
static void test_theme_states_and_fill(void)
{
    pd_fx_frame_t frame;
    pd_fx_frame_t other;
    pd_profile_t profile = solid_profile(PD_FX_LAGOON, (pd_rgb_t){200, 10, 10}, 50);
    pd_fx_params_t in;

    profile.rest = (pd_rgb_t){99, 88, 77};
    /* Preparing first pixel at time 0 and the Heating state using the preparing look. */
    in = new_effect_params(25, 0, -1, false, PD_ST_PREPARING, PD_FX_LAGOON, 0);
    pd_fx_render(&frame, &profile, &in);
    CHECK(px_is(&frame, 0, 2, 13, 29));
    in = new_effect_params(25, 1234, -1, false, PD_ST_PREPARING, PD_FX_LAGOON, 0);
    pd_fx_render(&frame, &profile, &in);
    in.state = PD_ST_HEATING;
    pd_fx_render(&other, &profile, &in);
    CHECK(frame_equal(&frame, &other));

    /* Printing fill: lit gradient, bright partial edge, and primary track instead of profile rest. */
    profile.fill = true;
    in = new_effect_params(25, 0, 40, false, PD_ST_PRINTING, PD_FX_LAGOON, 0);
    pd_fx_render(&frame, &profile, &in);
    CHECK(px_is(&frame, 0, 13, 76, 167));
    CHECK(px_is(&frame, 8, 5, 173, 207));
    CHECK(px_is(&frame, 9, 110, 233, 198));
    for (size_t i = 10; i < 25; i++) {
        CHECK(px_is(&frame, i, 3, 21, 46));
    }
    /* Fill off or unknown progress shows the whole gradient with no track and no bright edge. */
    profile.fill = false;
    pd_fx_render(&other, &profile, &in);
    CHECK(!px_is(&other, 10, 3, 21, 46));
    in.progress = -1;
    pd_fx_render(&frame, &profile, &in);
    CHECK(frame_equal(&frame, &other));
    profile.fill = true;
    in.progress = 40;

    /* Paused amber retains progress; whole amber when fill is off or progress unknown. */
    in.state = PD_ST_PAUSED;
    pd_fx_render(&frame, &profile, &in);
    for (size_t i = 0; i < 10; i++) {
        CHECK(px_is(&frame, i, 123, 80, 16));
    }
    for (size_t i = 10; i < 25; i++) {
        CHECK(px_is(&frame, i, 39, 29, 18));
    }
    profile.fill = false;
    pd_fx_render(&other, &profile, &in);
    for (size_t i = 0; i < 25; i++) {
        CHECK(px_is(&other, i, 123, 80, 16));
    }

    /* Finished: solid green at zero or late elapsed; the band moves symmetrically out from center. */
    profile.fill = true;
    in = new_effect_params(25, 0, -1, false, PD_ST_FINISHED, PD_FX_LAGOON, 0);
    pd_fx_render(&frame, &profile, &in);
    for (size_t i = 0; i < 25; i++) {
        CHECK(px_is(&frame, i, 24, 212, 117));
    }
    in.elapsed_ms = 135;
    pd_fx_render(&frame, &profile, &in);
    CHECK(px_is(&frame, 0, 24, 212, 117));
    CHECK(px_is(&frame, 10, 55, 225, 148));
    CHECK(px_is(&frame, 12, 114, 251, 208));
    CHECK(px_is(&frame, 24, 24, 212, 117));
    CHECK(frame.px[10].r == frame.px[14].r && frame.px[10].g == frame.px[14].g &&
          frame.px[10].b == frame.px[14].b);
    in.elapsed_ms = 10000;
    pd_fx_render(&frame, &profile, &in);
    for (size_t i = 0; i < 25; i++) {
        CHECK(px_is(&frame, i, 24, 212, 117));
    }

    /* Error pulses the whole bar red; at time 0 it is full red. */
    in = new_effect_params(25, 0, -1, false, PD_ST_ERROR, PD_FX_LAGOON, 0);
    pd_fx_render(&frame, &profile, &in);
    for (size_t i = 0; i < 25; i++) {
        CHECK(px_is(&frame, i, 255, 35, 35));
    }

    /* A missing/manual state is the printing look with unknown progress. */
    profile.fill = true;
    in = new_effect_params(25, 0, 40, false, (pd_state_id_t)PD_ST_COUNT, PD_FX_LAGOON, 0);
    pd_fx_render(&frame, &profile, &in);
    CHECK(!px_is(&frame, 10, 3, 21, 46));
    profile.fill = false;
    in = new_effect_params(25, 0, -1, false, PD_ST_PRINTING, PD_FX_LAGOON, 0);
    pd_fx_render(&other, &profile, &in);
    CHECK(frame_equal(&frame, &other));

    /* Speed scales the animation time: one period is the same frame at speed 50 and 100. */
    profile = solid_profile(PD_FX_LAGOON, (pd_rgb_t){200, 10, 10}, 50);
    in = new_effect_params(12, 2028, -1, true, PD_ST_IDLE, PD_FX_LAGOON, 0);
    pd_fx_render(&frame, &profile, &in);
    profile.speed = 100;
    in = new_effect_params(12, 500, -1, true, PD_ST_IDLE, PD_FX_LAGOON, 0);
    pd_fx_render(&other, &profile, &in);
    CHECK(frame_equal(&frame, &other));
    printf("theme states and fill ok\n");
}

/*
 * Contract: every new main and logo effect handles count 0, 1, 2, 3, or more than 100 without a bad
 * divisor, a bad index or a write past PD_LED_MAX, and clamps the frame count to 100.
 * Defect caught: division by n - 1 or n, indexing a side with zero length, or a loop bound from the
 * unclamped input. The sanitizers make an out-of-range read or zero divide fatal; no existing test
 * exercises the added effects at these counts.
 */
static void test_new_effects_safe_counts(void)
{
    static const pd_fx_t themes[4] = {PD_FX_LAGOON, PD_FX_SUNSET, PD_FX_ARCADE, PD_FX_PRISM};
    static const pd_fx_t logos[3] = {PD_FX_MATCH_THEME, PD_FX_SWEEP, PD_FX_REVEAL};
    static const pd_state_id_t states[] = {PD_ST_IDLE,   PD_ST_PREPARING, PD_ST_HEATING, PD_ST_PRINTING,
                                           PD_ST_PAUSED, PD_ST_FINISHED,  PD_ST_ERROR};
    static const size_t counts[] = {0, 1, 2, 3, 200};
    pd_fx_frame_t frame;

    for (size_t k = 0; k < 4; k++) {
        for (size_t s = 0; s < sizeof(states) / sizeof(states[0]); s++) {
            for (size_t c = 0; c < sizeof(counts) / sizeof(counts[0]); c++) {
                pd_profile_t profile = solid_profile(themes[k], (pd_rgb_t){200, 10, 10}, 50);
                pd_fx_params_t in = new_effect_params(counts[c], 777, 40, false, states[s], PD_FX_LAGOON, 333);
                size_t want = counts[c] > PD_LED_MAX ? PD_LED_MAX : counts[c];

                profile.fill = true;
                memset(&frame, 0xAA, sizeof(frame));
                pd_fx_render(&frame, &profile, &in);
                CHECK(frame.count == want);
                for (size_t i = want; i < PD_LED_MAX; i++) {
                    CHECK(px_is(&frame, i, 0xAA, 0xAA, 0xAA));
                }
            }
        }
    }
    for (size_t k = 0; k < 3; k++) {
        for (size_t c = 0; c < sizeof(counts) / sizeof(counts[0]); c++) {
            pd_profile_t profile = solid_profile(logos[k], (pd_rgb_t){10, 20, 30}, 50);
            pd_fx_params_t in = new_effect_params(counts[c], 777, -1, false, PD_ST_IDLE, PD_FX_PRISM, 0);
            size_t want = counts[c] > PD_LED_MAX ? PD_LED_MAX : counts[c];

            memset(&frame, 0xAA, sizeof(frame));
            pd_fx_render(&frame, &profile, &in);
            CHECK(frame.count == want);
            for (size_t i = want; i < PD_LED_MAX; i++) {
                CHECK(px_is(&frame, i, 0xAA, 0xAA, 0xAA));
            }
        }
    }
    printf("new effects safe counts ok\n");
}

/*
 * Contract: dual heat lights bed channel 0 on the left bar half and ring side n-side..n-1, nozzle
 * channel 1 on the right half and ring side 1..side, both from 25 deg C, requires finite actual and
 * target with bed target > 25 and nozzle target > 40, renders invalid/off sides dark, and lights the
 * center marker (bar center pixel(s), ring pixel 0) bright only when both channels are valid and at or
 * above target. Even rings put the divider at n/2 [69,83,105].
 * Defect caught: a wrong side or color channel, nozzle using a 40 deg C start or 25 deg C threshold,
 * a marker lit by one channel or by missing data, wrong nonstandard marker placement, or a missing
 * channel that is not dark. No existing test covers dual heat; literals follow the approved prototype.
 */
static void test_dual_heat(void)
{
    pd_profile_t profile = solid_profile(PD_FX_DUAL_HEAT, (pd_rgb_t){255, 255, 255}, 50);
    pd_fx_params_t in;
    pd_fx_frame_t frame;

    /* Missing both: sides dark, center marker dark, ring divider fixed. */
    in = new_effect_params(25, 0, -1, false, PD_ST_HEATING, PD_FX_LAGOON, 0);
    pd_fx_render(&frame, &profile, &in);
    for (size_t i = 0; i < 25; i++) {
        if (i == 12) {
            CHECK(px_is(&frame, i, 21, 28, 36));
        } else {
            CHECK(px_is(&frame, i, 18, 25, 33));
        }
    }
    in = new_effect_params(12, 0, -1, true, PD_ST_HEATING, PD_FX_LAGOON, 0);
    pd_fx_render(&frame, &profile, &in);
    for (size_t i = 0; i < 12; i++) {
        if (i == 0) {
            CHECK(px_is(&frame, i, 21, 28, 36));
        } else if (i == 6) {
            CHECK(px_is(&frame, i, 69, 83, 105));
        } else {
            CHECK(px_is(&frame, i, 18, 25, 33));
        }
    }

    /* Bed ready only: left half blue, right half dark, marker dark. */
    in = new_effect_params(25, 0, -1, false, PD_ST_HEATING, PD_FX_LAGOON, 0);
    in.bed = 60.0f;
    in.bed_target = 60.0f;
    pd_fx_render(&frame, &profile, &in);
    for (size_t i = 0; i < 11; i++) {
        CHECK(px_is(&frame, i, 53, 181, 255));
    }
    CHECK(px_is(&frame, 12, 21, 28, 36));
    for (size_t i = 13; i < 25; i++) {
        CHECK(px_is(&frame, i, 18, 25, 33));
    }

    /* Nearly full Q8 bars must not signal readiness before the measured temperature reaches target. */
    in.nozzle_target = 220.0f;
    in.nozzle = 219.99f;
    pd_fx_render(&frame, &profile, &in);
    CHECK(px_is(&frame, 12, 21, 28, 36));
    in.nozzle = 220.0f;
    in.bed = 59.99f;
    pd_fx_render(&frame, &profile, &in);
    CHECK(px_is(&frame, 12, 21, 28, 36));

    /* Both ready bar and ring: channels stay on fixed sides and the marker is bright white. */
    in.bed = 60.0f;
    pd_fx_render(&frame, &profile, &in);
    for (size_t i = 0; i < 11; i++) {
        CHECK(px_is(&frame, i, 53, 181, 255));
    }
    CHECK(px_is(&frame, 12, 244, 255, 254));
    for (size_t i = 13; i < 25; i++) {
        CHECK(px_is(&frame, i, 255, 135, 51));
    }
    in = new_effect_params(12, 0, -1, true, PD_ST_HEATING, PD_FX_LAGOON, 0);
    in.bed = 60.0f;
    in.bed_target = 60.0f;
    in.nozzle = 220.0f;
    in.nozzle_target = 220.0f;
    pd_fx_render(&frame, &profile, &in);
    CHECK(px_is(&frame, 0, 244, 255, 254));
    for (size_t i = 1; i <= 5; i++) {
        CHECK(px_is(&frame, i, 255, 135, 51));
    }
    CHECK(px_is(&frame, 6, 69, 83, 105));
    for (size_t i = 7; i < 12; i++) {
        CHECK(px_is(&frame, i, 53, 181, 255));
    }

    /* Targets at the cold thresholds are off; one degree above both is ready. */
    in = new_effect_params(25, 0, -1, false, PD_ST_HEATING, PD_FX_LAGOON, 0);
    in.bed = 25.0f;
    in.bed_target = 25.0f;
    in.nozzle = 40.0f;
    in.nozzle_target = 40.0f;
    pd_fx_render(&frame, &profile, &in);
    CHECK(px_is(&frame, 0, 18, 25, 33));
    CHECK(px_is(&frame, 12, 21, 28, 36));
    in.bed = 26.0f;
    in.bed_target = 26.0f;
    in.nozzle = 41.0f;
    in.nozzle_target = 41.0f;
    pd_fx_render(&frame, &profile, &in);
    CHECK(px_is(&frame, 0, 53, 181, 255));
    CHECK(px_is(&frame, 12, 244, 255, 254));
    CHECK(px_is(&frame, 24, 255, 135, 51));

    /* Nozzle starts at 25 too: 40/50 fills more than one side pixel of the orange channel. */
    in = new_effect_params(25, 0, -1, false, PD_ST_HEATING, PD_FX_LAGOON, 0);
    in.nozzle = 40.0f;
    in.nozzle_target = 50.0f;
    pd_fx_render(&frame, &profile, &in);
    CHECK(px_is(&frame, 20, 255, 135, 51));
    CHECK(px_is(&frame, 24, 255, 135, 51));
    CHECK(px_is(&frame, 13, 18, 25, 33));
    CHECK(px_is(&frame, 12, 21, 28, 36));

    /* A valid channel at 25 deg C keeps the 25 percent floor on its outer pixel only. */
    in = new_effect_params(25, 0, -1, false, PD_ST_HEATING, PD_FX_LAGOON, 0);
    in.bed = 25.0f;
    in.bed_target = 60.0f;
    pd_fx_render(&frame, &profile, &in);
    CHECK(px_is(&frame, 0, 27, 64, 89));
    CHECK(px_is(&frame, 1, 18, 25, 33));
    CHECK(px_is(&frame, 12, 21, 28, 36));

    /* Non-finite inputs are never ready. */
    in = new_effect_params(25, 0, -1, false, PD_ST_HEATING, PD_FX_LAGOON, 0);
    in.bed = NAN;
    in.bed_target = 60.0f;
    in.nozzle = INFINITY;
    in.nozzle_target = 200.0f;
    pd_fx_render(&frame, &profile, &in);
    CHECK(px_is(&frame, 0, 18, 25, 33));
    CHECK(px_is(&frame, 12, 21, 28, 36));

    /* Nonstandard counts: odd/even marker placement and side length. */
    profile = solid_profile(PD_FX_DUAL_HEAT, (pd_rgb_t){255, 255, 255}, 50);
    {
        static const struct {
            size_t count;
            bool ring;
            uint8_t expect[6][3];
        } cases[] = {
            {1, false, {{244, 255, 254}}},
            {2, false, {{244, 255, 254}, {244, 255, 254}}},
            {3, false, {{53, 181, 255}, {244, 255, 254}, {255, 135, 51}}},
            {4, false,
             {{53, 181, 255}, {244, 255, 254}, {244, 255, 254}, {255, 135, 51}}},
            {1, true, {{244, 255, 254}}},
            {2, true, {{244, 255, 254}, {69, 83, 105}}},
            {3, true, {{244, 255, 254}, {255, 135, 51}, {53, 181, 255}}},
            {4, true,
             {{244, 255, 254}, {255, 135, 51}, {69, 83, 105}, {53, 181, 255}}},
            {5, true,
             {{244, 255, 254}, {255, 135, 51}, {255, 135, 51}, {53, 181, 255}, {53, 181, 255}}},
        };

        for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
            in = new_effect_params(cases[c].count, 0, -1, cases[c].ring, PD_ST_HEATING, PD_FX_LAGOON, 0);
            in.bed = 60.0f;
            in.bed_target = 60.0f;
            in.nozzle = 220.0f;
            in.nozzle_target = 220.0f;
            pd_fx_render(&frame, &profile, &in);
            CHECK(frame.count == cases[c].count);
            for (size_t i = 0; i < cases[c].count; i++) {
                CHECK(px_is(&frame, i, cases[c].expect[i][0], cases[c].expect[i][1], cases[c].expect[i][2]));
            }
        }
    }
    printf("dual heat ok\n");
}

/*
 * Contract: logo match_theme uses fixed theme palettes and state visuals, while sweep and reveal use
 * the logo color directly with state dimming; match_theme finished uses elapsed time. Defect caught:
 * match_theme reading the logo color instead of a palette, wrong theme-to-logo mapping, wrong special
 * state look, sweep/reveal using palette colors or wrong factors, or logo timing not scaled by speed.
 * No existing test covers the new logo effects.
 */
static void test_logo_new_effects(void)
{
    static const pd_rgb_t input = {10, 20, 30};
    static const uint8_t lagoon_idle[4][3] = {{43, 238, 216}, {24, 131, 119}, {24, 131, 119}, {24, 131, 119}};
    static const uint8_t arcade_idle[4][3] = {{54, 144, 255}, {54, 144, 255}, {20, 54, 96}, {13, 34, 61}};
    static const uint8_t prism_idle[4][3] = {{255, 0, 0}, {128, 0, 255}, {0, 255, 255}, {128, 255, 0}};
    static const uint8_t sweep_idle[4][3] = {{10, 20, 30}, {6, 11, 17}, {6, 11, 17}, {6, 11, 17}};
    static const uint8_t reveal_idle[4][3] = {{10, 20, 30}, {10, 20, 30}, {4, 8, 11}, {2, 5, 7}};
    pd_fx_frame_t frame;
    pd_fx_frame_t other;

    render_logo_frame(&frame, PD_FX_MATCH_THEME, PD_FX_LAGOON, PD_ST_IDLE, 0, 0, input, 50);
    CHECK_FRAME(&frame, lagoon_idle, 4);
    render_logo_frame(&frame, PD_FX_MATCH_THEME, PD_FX_SUNSET, PD_ST_IDLE, 0, 0, input, 50);
    for (size_t i = 0; i < 4; i++) {
        CHECK(px_is(&frame, i, 255, 113, 80));
    }
    render_logo_frame(&frame, PD_FX_MATCH_THEME, PD_FX_ARCADE, PD_ST_IDLE, 0, 0, input, 50);
    CHECK_FRAME(&frame, arcade_idle, 4);
    render_logo_frame(&frame, PD_FX_MATCH_THEME, PD_FX_PRISM, PD_ST_IDLE, 0, 0, input, 50);
    CHECK_FRAME(&frame, prism_idle, 4);

    /* Special match_theme state looks. */
    render_logo_frame(&frame, PD_FX_MATCH_THEME, PD_FX_LAGOON, PD_ST_ERROR, 0, 0, input, 50);
    for (size_t i = 0; i < 4; i++) {
        CHECK(px_is(&frame, i, 142, 28, 28));
    }
    render_logo_frame(&frame, PD_FX_MATCH_THEME, PD_FX_LAGOON, PD_ST_PAUSED, 0, 0, input, 50);
    for (size_t i = 0; i < 4; i++) {
        CHECK(px_is(&frame, i, 102, 70, 20));
    }
    render_logo_frame(&frame, PD_FX_MATCH_THEME, PD_FX_LAGOON, PD_ST_HEATING, 0, 0, input, 50);
    for (size_t i = 0; i < 4; i++) {
        CHECK(px_is(&frame, i, 6, 93, 87));
    }
    render_logo_frame(&frame, PD_FX_MATCH_THEME, PD_FX_LAGOON, PD_ST_FINISHED, 0, 0, input, 50);
    for (size_t i = 0; i < 4; i++) {
        CHECK(px_is(&frame, i, 76, 255, 170));
    }
    render_logo_frame(&frame, PD_FX_MATCH_THEME, PD_FX_LAGOON, PD_ST_FINISHED, 0, 100, input, 50);
    for (size_t i = 0; i < 4; i++) {
        CHECK(px_is(&frame, i, 9, 31, 21));
    }
    render_logo_frame(&frame, PD_FX_MATCH_THEME, PD_FX_LAGOON, PD_ST_FINISHED, 0, 400, input, 50);
    CHECK(px_is(&frame, 0, 76, 255, 170));
    CHECK(px_is(&frame, 1, 76, 255, 170));
    CHECK(px_is(&frame, 2, 9, 31, 21));
    CHECK(px_is(&frame, 3, 9, 31, 21));

    /* Sweep and reveal use the logo color directly; a non-idle state dims to 0.78. */
    render_logo_frame(&frame, PD_FX_SWEEP, PD_FX_LAGOON, PD_ST_IDLE, 0, 0, input, 50);
    CHECK_FRAME(&frame, sweep_idle, 4);
    render_logo_frame(&frame, PD_FX_REVEAL, PD_FX_LAGOON, PD_ST_IDLE, 0, 0, input, 50);
    CHECK_FRAME(&frame, reveal_idle, 4);
    render_logo_frame(&frame, PD_FX_SWEEP, PD_FX_LAGOON, PD_ST_PAUSED, 0, 0, input, 50);
    CHECK(px_is(&frame, 0, 8, 16, 23));

    /* Logo timing scales with speed the same way as the main effects. */
    render_logo_frame(&frame, PD_FX_MATCH_THEME, PD_FX_PRISM, PD_ST_IDLE, 2028, 0, input, 50);
    render_logo_frame(&other, PD_FX_MATCH_THEME, PD_FX_PRISM, PD_ST_IDLE, 500, 0, input, 100);
    CHECK(frame_equal(&frame, &other));
    printf("logo new effects ok\n");
}

int main(void)
{
    test_effective_speed();
    test_clock_unchanged();
    test_clock_continuity();
    test_speed_curve();
    test_gamma();
    test_inv_gamma_matches_linear_scan();
    test_progress_fill();
    test_current_limit();
    test_current_limit_many();
    test_crossfade();
    test_strobe();
    test_strobe_speed_change();
    test_effects();
    test_theme_idle_and_ring_flag();
    test_theme_states_and_fill();
    test_new_effects_safe_counts();
    test_dual_heat();
    test_logo_new_effects();
    test_temperature_sources();
    test_temperature_fill();
    test_temperature_gradient();
    test_temperature_wave();
    test_temperature_unknown_and_fill();
    test_cylon();
    test_chase_head();
    test_chase_tail();
    test_twin_chase();
    test_rainbow_chase();
    test_chase_short_strip();
    test_music_glow();
    test_music_pulse();
    test_music_sensitivity();
    test_music_level();
    test_music_beat();
    test_music_palette();
    test_music_bloom();
    test_music_rings();
    test_music_flow();
    test_music_spark();
    test_music_release();

    if (g_failures != 0) {
        printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("all effect engine tests passed\n");
    return 0;
}
