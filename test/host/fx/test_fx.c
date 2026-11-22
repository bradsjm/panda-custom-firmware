/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for the pure effect engine (main/pd_fx.c).
 *
 * The tests use the C standard library only and print one line per case. The exit status is
 * non-zero when a case fails, so run.sh can stop on the first failing run.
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

/* Collects the times of the lit frames of a strobe that changes speed at change_ms. */
static int strobe_lit_times(uint8_t before, uint8_t after, uint32_t change_ms, uint32_t span_ms,
                            uint32_t *times, int max)
{
    pd_fx_clock_t clock;
    pd_profile_t profile = solid_profile(PD_FX_STROBE, (pd_rgb_t){255, 255, 255}, before);
    pd_fx_params_t in = {.count = 25, .time_ms = 0, .progress = -1};
    pd_fx_frame_t frame;
    int count = 0;

    memset(&clock, 0, sizeof(clock));
    for (uint32_t t = 0; t <= span_ms; t += 33) {
        /* The new speed starts on the frame at change_ms, like a fan value that arrives with a frame. */
        uint8_t speed = t < change_ms ? before : after;
        profile.speed = speed;
        in.time_ms = pd_fx_clock_tick(&clock, t, PD_FX_STROBE, speed);
        pd_fx_render(&frame, &profile, &in);
        if (frame.px[0].r != 0 && count < max) {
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
 *    middle of a flash.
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
    printf("strobe speed change ok\n");
}

/* Returns 1 when two frames have the same count and pixels. */
static int same_frame(const pd_fx_frame_t *a, const pd_fx_frame_t *b)
{
    return a->count == b->count && memcmp(a->px, b->px, a->count * sizeof(a->px[0])) == 0;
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

/* Renders one temperature effect on a 25-pixel bar with both heaters given. */
static void render_temp(pd_fx_frame_t *frame, const pd_profile_t *profile, float nozzle, float nozzle_target,
                        float bed, float bed_target, uint32_t time_ms)
{
    pd_fx_params_t in = {.count = 25, .time_ms = time_ms, .progress = -1, .nozzle = nozzle,
                         .nozzle_target = nozzle_target, .bed = bed, .bed_target = bed_target};

    pd_fx_render(frame, profile, &in);
}

/* Wave level of every pixel as the plain wave effect shows it for white, mapped to the 64..255 range of the bar. */
static void wave_levels(int levels[25], uint32_t time_ms, uint8_t speed)
{
    pd_profile_t wave = solid_profile(PD_FX_WAVE, (pd_rgb_t){255, 255, 255}, speed);
    pd_fx_frame_t frame;
    pd_fx_params_t in = {.count = 25, .time_ms = time_ms, .progress = -1};

    pd_fx_render(&frame, &wave, &in);
    for (size_t i = 0; i < 25; i++) {
        levels[i] = 64 + frame.px[i].r * 191 / 255;
    }
}

/* Scales one channel by a level like the engine does. */
static uint8_t scaled(uint8_t value, int level)
{
    return (uint8_t)(((unsigned)value * (unsigned)level + 127u) / 255u);
}

/* Blends two channels like the engine does at Q8 boundary fraction frac (255 gives a). */
static uint8_t blended(uint8_t a, uint8_t b, unsigned frac)
{
    return (uint8_t)(((unsigned)a * frac + (unsigned)b * (256u - frac)) >> 8);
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

/* Renders a source with only its own heater known, so a bar that appears proves the source. */
static void render_source(pd_fx_frame_t *frame, const temp_source_t *src, const pd_profile_t *profile, float actual,
                          float target, uint32_t time_ms)
{
    if (src->fx == PD_FX_TEMPERATURE) {
        render_temp(frame, profile, actual, target, NAN, NAN, time_ms);
    } else {
        render_temp(frame, profile, NAN, NAN, actual, target, time_ms);
    }
}

/*
 * Temperature effects: the temperature source of each effect.
 *
 * Justification. The contract is docs/API.md and docs/DESIGN.md section 7: `temperature` shows the nozzle
 * (cold point 40 deg C, fallback top 300 deg C) and `thermometer` shows the bed (cold point 25 deg C,
 * fallback top 120 deg C), and both draw the same bar from their own source. The plausible defects are an
 * effect that still reads the nozzle after the rework (the thermometer ignoring a hot bed), the two
 * effects swapped, a shared cold point or fallback top that gives the bed the nozzle scale, and a target at
 * or below the cold point (heater off) taken as the top. No existing test covers these: the old tests only
 * set the nozzle, so they cannot tell the sources apart.
 */
static void test_temperature_sources(void)
{
    pd_fx_frame_t a, b;
    pd_rgb_t color = {10, 20, 30};
    pd_profile_t tp = solid_profile(PD_FX_TEMPERATURE, color, 50);
    pd_profile_t bp = solid_profile(PD_FX_THERMOMETER, color, 50);

    /* The temperature effect ignores the bed, and follows the nozzle. */
    render_temp(&a, &tp, 130.0f, 220.0f, 20.0f, 0.0f, 100);
    render_temp(&b, &tp, 130.0f, 220.0f, 100.0f, 110.0f, 100);
    CHECK(same_frame(&a, &b));
    render_temp(&b, &tp, 60.0f, 220.0f, 20.0f, 0.0f, 100);
    CHECK(!same_frame(&a, &b));

    /* The thermometer ignores the nozzle, and follows the bed. */
    render_temp(&a, &bp, 20.0f, 0.0f, 62.5f, 100.0f, 100);
    render_temp(&b, &bp, 250.0f, 260.0f, 62.5f, 100.0f, 100);
    CHECK(same_frame(&a, &b));
    render_temp(&b, &bp, 20.0f, 0.0f, 40.0f, 100.0f, 100);
    CHECK(!same_frame(&a, &b));

    /* Each effect scales to its own heater: the same fraction of each scale gives the same bar. */
    render_temp(&a, &tp, 130.0f, 220.0f, NAN, NAN, 100);
    render_temp(&b, &bp, NAN, NAN, 62.5f, 100.0f, 100);
    CHECK(same_frame(&a, &b));

    /* An unknown actual temperature of the own source gives the profile color even when the other heater is known. */
    render_temp(&a, &tp, NAN, 220.0f, 60.0f, 60.0f, 0);
    render_temp(&b, &bp, 200.0f, 220.0f, NAN, 60.0f, 0);
    for (size_t i = 0; i < 25; i++) {
        /* A profile color of (10, 20, 30) keeps its channel order at every wave level. */
        CHECK(a.px[i].b >= a.px[i].g && a.px[i].g >= a.px[i].r);
        CHECK(b.px[i].b >= b.px[i].g && b.px[i].g >= b.px[i].r);
    }
    CHECK(same_frame(&a, &b));

    /* A target at or below the cold point, or no target, uses the fallback top: half of it fills 12.5 pixels. */
    for (size_t s = 0; s < 2; s++) {
        const temp_source_t *src = &k_sources[s];
        pd_profile_t p = solid_profile(src->fx, color, 50);
        pd_fx_frame_t ref;

        render_source(&ref, src, &p, src->fb_half, NAN, 100);
        render_source(&a, src, &p, src->fb_half, 0.0f, 100);
        render_source(&b, src, &p, src->fb_half, src->cold, 100);
        CHECK(same_frame(&ref, &a) && same_frame(&ref, &b));
        /* A bar of 12.5 pixels: 12 lit and a boundary pixel, then the rest color. */
        CHECK(px_is(&ref, 13, 0, 0, 0) && px_is(&ref, 24, 0, 0, 0) && !px_is(&ref, 12, 0, 0, 0));
        /* A target just above the cold point is a real target: halfway to it is half of the bar. */
        render_source(&a, src, &p, src->cold + 1.0f, src->cold + 2.0f, 100);
        render_source(&b, src, &p, src->half, src->target, 100);
        CHECK(same_frame(&a, &b));
    }
    printf("temperature sources ok\n");
}

/*
 * Temperature effects: the fill fraction, the boundary pixel, and the rest color.
 *
 * Justification. The contract is docs/DESIGN.md section 7: frac = clamp((actual - cold) / (top - cold), 0,
 * 1), a known temperature lights at least one LED, the lit length uses Q8 boundary math (full pixels, one
 * boundary pixel blended toward `rest` by the unlit fraction), and every pixel above the boundary shows
 * `rest`. The plausible defects are an off-by-one boundary index, a boundary that is not blended or blended
 * the wrong way, a bar that is empty at the cold point or below it, a bar that is not full at the target,
 * a rest color that is not used above the boundary, and a boundary pixel that drops the wave. No existing
 * test covers these for the bed source, and the old thermometer tests asserted the absolute-scale colors,
 * which the contract replaces.
 */
static void test_temperature_fill(void)
{
    pd_rgb_t color = {10, 20, 30};

    for (size_t s = 0; s < 2; s++) {
        const temp_source_t *src = &k_sources[s];
        pd_profile_t p = solid_profile(src->fx, color, 50);
        pd_fx_frame_t full, x;
        pd_rgb_t rest = {5, 9, 13};

        p.rest = rest;
        render_source(&full, src, &p, src->target, src->target, 321);
        /* A reached target fills the bar with colors, never the rest color. */
        for (size_t i = 0; i < 25; i++) {
            CHECK(!px_is(&full, i, rest.r, rest.g, rest.b));
        }

        /* Half of the bar: 12 pixels, a boundary at 50 percent, then the rest color. */
        render_source(&x, src, &p, src->half, src->target, 321);
        for (size_t i = 0; i < 12; i++) {
            CHECK(px_is(&x, i, full.px[i].r, full.px[i].g, full.px[i].b));
        }
        CHECK(px_is(&x, 12, blended(full.px[12].r, rest.r, 128), blended(full.px[12].g, rest.g, 128),
                    blended(full.px[12].b, rest.b, 128)));
        for (size_t i = 13; i < 25; i++) {
            CHECK(px_is(&x, i, rest.r, rest.g, rest.b));
        }

        /* A quarter of the bar: 6 pixels, a boundary at 25 percent. */
        render_source(&x, src, &p, src->quarter, src->target, 321);
        for (size_t i = 0; i < 6; i++) {
            CHECK(px_is(&x, i, full.px[i].r, full.px[i].g, full.px[i].b));
        }
        CHECK(px_is(&x, 6, blended(full.px[6].r, rest.r, 64), blended(full.px[6].g, rest.g, 64),
                    blended(full.px[6].b, rest.b, 64)));
        for (size_t i = 7; i < 25; i++) {
            CHECK(px_is(&x, i, rest.r, rest.g, rest.b));
        }

        /* At the cold point and below it, and just above it, one pixel is lit and the next is the rest color. */
        static const float below[] = {-50.0f, 0.0f, 0.001f};
        for (size_t k = 0; k < sizeof(below) / sizeof(below[0]); k++) {
            render_source(&x, src, &p, src->cold + below[k], src->target, 321);
            CHECK(px_is(&x, 0, full.px[0].r, full.px[0].g, full.px[0].b));
            for (size_t i = 1; i < 25; i++) {
                CHECK(px_is(&x, i, rest.r, rest.g, rest.b));
            }
        }

        /* At the target and above it, every pixel is lit like the full bar. */
        render_source(&x, src, &p, src->target + 100.0f, src->target, 321);
        CHECK(same_frame(&x, &full));
    }
    printf("temperature fill ok\n");
}

/*
 * Temperature effects: the position gradient.
 *
 * Justification. The contract is docs/DESIGN.md section 7: the base color of LED i is the gradient at the
 * bar position k = (i + 0.5) / n, hue 172 * (1 - k) on the 256-step wheel, blue at the first pixel and
 * red at the last, and it depends on the position, not on the absolute temperature. The plausible defects
 * are the old absolute scale (colors that shift with the temperature or the target), a reversed gradient,
 * and a hue taken at the pixel edge instead of its center. test_temperature_fill catches a gradient that is
 * stretched over the lit part only. No other test covers these: the old tests asserted colors for fixed
 * temperatures.
 */
static void test_temperature_gradient(void)
{
    pd_rgb_t color = {10, 20, 30};

    for (size_t s = 0; s < 2; s++) {
        const temp_source_t *src = &k_sources[s];
        pd_profile_t p = solid_profile(src->fx, color, 50);
        pd_fx_frame_t full, other;

        render_source(&full, src, &p, src->target, src->target, 700);
        /* A different target gives the same colors for a reached target. */
        render_source(&other, src, &p, src->reached, src->reached, 700);
        CHECK(same_frame(&full, &other));
        /* Blue at the first pixel (hue 169), green in the middle (hue 86), red at the last pixel (hue 3). */
        CHECK(full.px[0].r == 0 && full.px[0].b > full.px[0].g);
        CHECK(full.px[12].g > full.px[12].r && full.px[12].g > full.px[12].b);
        CHECK(full.px[24].b == 0 && full.px[24].r > full.px[24].g);
        /* Blue falls and red rises over the bar, measured against the wave level of each pixel. */
        CHECK(full.px[0].b * 255 / max_channel(&full, 0) > full.px[8].b * 255 / max_channel(&full, 8));
        CHECK(full.px[24].r * 255 / max_channel(&full, 24) > full.px[16].r * 255 / max_channel(&full, 16));
    }
    printf("temperature gradient ok\n");
}

/*
 * Temperature effects: the wave animation.
 *
 * Justification. The contract is docs/DESIGN.md section 7: the lit part always animates with the wave of
 * PD_FX_WAVE at the profile speed (offset = i*256/n - phase, moving from pixel 0 toward the last pixel),
 * and scales each color by 64 + sine * 191 / 255, so the colors never go dark (about 25 percent at the
 * lowest). The plausible defects are a static bar, a wave that runs toward pixel 0, a wave with another
 * phase or spread than the wave effect, a level floor of zero (colors that go black), a floor that is
 * not applied to the boundary, and a wave that ignores the speed. No existing test covers these: the old
 * temperature effects did not animate at all.
 */
static void test_temperature_wave(void)
{
    pd_rgb_t color = {10, 20, 30};

    for (size_t s = 0; s < 2; s++) {
        const temp_source_t *src = &k_sources[s];
        pd_profile_t p = solid_profile(src->fx, color, 50);
        uint32_t period = pd_fx_period_ms(50);
        pd_fx_frame_t frame, at0, at1;
        int lowest = 255;

        /* The level of each pixel (its largest channel) follows the wave effect at several times and speeds. */
        static const uint32_t times[] = {0u, 1u, 333u, 1111u, 1999u, 123456u};
        static const uint8_t speeds[] = {50u, 20u, 100u};
        for (size_t k = 0; k < 3; k++) {
            p.speed = speeds[k];
            for (size_t t = 0; t < sizeof(times) / sizeof(times[0]); t++) {
                int levels[25];
                wave_levels(levels, times[t], speeds[k]);
                render_source(&frame, src, &p, src->target, src->target, times[t]);
                for (size_t i = 0; i < 25; i++) {
                    CHECK(max_channel(&frame, i) == levels[i]);
                }
            }
        }
        p.speed = 50;

        /* The floor: over a full period, no lit pixel falls below 64 of 255, and the dip reaches it. */
        for (uint32_t t = 0; t < period; t += 7) {
            render_source(&frame, src, &p, src->target, src->target, t);
            for (size_t i = 0; i < 25; i++) {
                int level = max_channel(&frame, i);
                CHECK(level >= 64);
                if (level < lowest) {
                    lowest = level;
                }
            }
        }
        CHECK(lowest >= 64 && lowest <= 66);

        /* The boundary pixel keeps the wave level: its unblended part never goes dark. */
        render_source(&frame, src, &p, src->half, src->target, 0);
        CHECK(!px_is(&frame, 12, 0, 0, 0));

        /* The bar animates, and it repeats after one period. */
        render_source(&at0, src, &p, src->target, src->target, 0);
        render_source(&at1, src, &p, src->target, src->target, period / 4u);
        CHECK(!same_frame(&at0, &at1));
        render_source(&at1, src, &p, src->target, src->target, period);
        CHECK(same_frame(&at0, &at1));

        /* The wave moves toward the last pixel: a short time later the pattern matches the old one shifted up. */
        render_source(&at1, src, &p, src->target, src->target, period / 16u);
        {
            int up = 0, down = 0;
            for (size_t i = 3; i < 22; i++) {
                int d_up = max_channel(&at1, i) - max_channel(&at0, i - 1);
                int d_down = max_channel(&at1, i) - max_channel(&at0, i + 1);
                up += d_up < 0 ? -d_up : d_up;
                down += d_down < 0 ? -d_down : d_down;
            }
            CHECK(up < down);
        }

        /* A faster speed gives a different frame at the same time, and the period follows the speed. */
        {
            pd_profile_t fast = solid_profile(src->fx, color, 100);
            render_source(&at0, src, &p, src->target, src->target, 300);
            render_source(&at1, src, &fast, src->target, src->target, 300);
            CHECK(!same_frame(&at0, &at1));
            render_source(&at0, src, &fast, src->target, src->target, 0);
            render_source(&at1, src, &fast, src->target, src->target, pd_fx_period_ms(100));
            CHECK(same_frame(&at0, &at1));
        }
    }
    printf("temperature wave ok\n");
}

/*
 * Temperature effects: an unknown temperature and the ignored fill option.
 *
 * Justification. The contract is docs/DESIGN.md section 7: with an unknown actual temperature the whole bar
 * shows the profile `color` with the same wave and the same 25 percent floor, and both effects ignore
 * `fill`. The plausible defects are a flat or black bar when the temperature is unknown (the old effect
 * used a static fill), a missing floor on the fallback color, a rest color or a boundary that leaks into
 * the unknown bar, a progress fill that cuts the bar, and a known target that still shapes the unknown
 * bar. No existing test covers the wave and floor of the unknown bar or the fill option on the bed source.
 */
static void test_temperature_unknown_and_fill(void)
{
    pd_rgb_t color = {200, 100, 50};

    for (size_t s = 0; s < 2; s++) {
        const temp_source_t *src = &k_sources[s];
        pd_profile_t p = solid_profile(src->fx, color, 50);
        pd_fx_frame_t frame, other;
        static const uint32_t times[] = {0u, 500u, 1234u, 1999u};

        p.rest = (pd_rgb_t){9, 9, 9};
        for (size_t t = 0; t < sizeof(times) / sizeof(times[0]); t++) {
            int levels[25];
            wave_levels(levels, times[t], 50);
            /* The unknown bar is the profile color on every pixel, waved, with a known target of this source. */
            render_source(&frame, src, &p, NAN, src->target, times[t]);
            for (size_t i = 0; i < 25; i++) {
                CHECK(px_is(&frame, i, scaled(color.r, levels[i]), scaled(color.g, levels[i]),
                            scaled(color.b, levels[i])));
            }
            /* The target and the other heater do not change it. */
            render_source(&other, src, &p, NAN, NAN, times[t]);
            CHECK(same_frame(&frame, &other));
        }

        /* Both effects ignore fill: a fill profile with a known progress draws the same frame. */
        for (int known = 0; known < 2; known++) {
            pd_profile_t filled = p;
            pd_fx_frame_t plain, with_fill;
            float actual = known ? src->half : NAN;
            pd_fx_params_t in = {.count = 25, .time_ms = 700, .progress = 47};

            filled.fill = true;
            if (src->fx == PD_FX_TEMPERATURE) {
                in.nozzle = actual;
                in.nozzle_target = src->target;
            } else {
                in.bed = actual;
                in.bed_target = src->target;
            }
            pd_fx_render(&plain, &p, &in);
            pd_fx_render(&with_fill, &filled, &in);
            CHECK(same_frame(&plain, &with_fill));
        }
    }
    printf("temperature unknown and fill ok\n");
}

/*
 * Cylon scanner: the bouncing head, the side the tail sits on, and the tail length.
 *
 * Justification. The contract is docs/DESIGN.md section 7: one lit head sweeps to the far end and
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
        CHECK(same_frame(&start, &first));
        CHECK(start.px[11].r != 0);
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
 * only checks frame sizes.
 */
static void test_twin_chase(void)
{
    pd_profile_t twin = solid_profile(PD_FX_TWIN_CHASE, (pd_rgb_t){255, 255, 255}, 50);
    pd_profile_t single = solid_profile(PD_FX_CHASE, (pd_rgb_t){255, 255, 255}, 50);

    /* At every exact head step the two heads are six pixels apart and both tails give eight lit pixels. */
    for (uint32_t k = 0; k < 12; k++) {
        pd_fx_frame_t frame;
        pd_fx_params_t in = {.count = 12, .time_ms = k * 169u, .progress = -1};

        pd_fx_render(&frame, &twin, &in);
        CHECK(frame.px[k].r == 255);
        CHECK(frame.px[(k + 6u) % 12u].r == 255);
        CHECK(lit_pixels(&frame) == 8);
    }

    /* Each pixel is the brighter of the two single-head frames half a ring apart. */
    for (uint32_t k = 0; k < 12; k++) {
        pd_fx_frame_t frame;
        pd_fx_frame_t a;
        pd_fx_frame_t b;
        pd_fx_params_t in = {.count = 12, .time_ms = k * 169u, .progress = -1};

        pd_fx_render(&frame, &twin, &in);
        pd_fx_render(&a, &single, &in);
        in.time_ms += 1014u;
        pd_fx_render(&b, &single, &in);
        for (size_t i = 0; i < 12; i++) {
            uint8_t want = a.px[i].r > b.px[i].r ? a.px[i].r : b.px[i].r;

            CHECK(frame.px[i].r == want);
        }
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

    /* Phase 64 is (131, 255, 0): the four lit pixels keep the head red-to-green ratio within rounding. */
    {
        pd_fx_frame_t frame;
        pd_fx_params_t in = {.count = 12, .time_ms = 507, .progress = -1};

        pd_fx_render(&frame, &profile, &in);
        CHECK(px_is(&frame, 3, 131, 255, 0));
        CHECK(lit_pixels(&frame) == 4);
        for (size_t i = 0; i < 12; i++) {
            int diff = (int)frame.px[i].r * 255 - 131 * (int)frame.px[i].g;

            CHECK(frame.px[i].b == 0 && diff <= 128 && diff >= -128);
        }
    }

    /* The hue advances with the phase: three points of one lap show three different head colors. */
    {
        pd_fx_frame_t a;
        pd_fx_frame_t b;
        pd_fx_frame_t c;
        pd_fx_params_t in = {.count = 12, .time_ms = 0, .progress = -1};

        pd_fx_render(&a, &profile, &in);
        in.time_ms = 169;
        pd_fx_render(&b, &profile, &in);
        in.time_ms = 338;
        pd_fx_render(&c, &profile, &in);
        CHECK(!px_is(&a, 0, b.px[1].r, b.px[1].g, b.px[1].b));
        CHECK(!px_is(&b, 1, c.px[2].r, c.px[2].g, c.px[2].b));
        CHECK(a.px[0].g < b.px[1].g && b.px[1].g < c.px[2].g);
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
     * Wave with fill, and wave and rainbow direction. Contract: the UI preview (ui/src/lib/fx.ts) animates the effect
     * on the done part of a fill bar and moves the wave crest and the rainbow from pixel 0 toward the last pixel. It
     * fails if fill falls back to a static bar, if the effect leaks above the boundary, or if the wave or the rainbow
     * runs toward pixel 0 again. The static fill test above cannot see these defects, because a static effect does
     * not change over time, and test_effects checks only frame counts for the animated effects.
     */
    {
        pd_profile_t profile = solid_profile(PD_FX_WAVE, (pd_rgb_t){255, 255, 255}, 50);
        pd_fx_params_t start = {.count = 25, .time_ms = 0, .progress = 47};
        pd_fx_params_t later = start;
        pd_fx_frame_t plain;
        pd_fx_frame_t a;
        size_t peak_a = 0;
        size_t peak_b = 0;
        bool moved = false;
        later.time_ms = pd_fx_period_ms(50) / 8u;
        /* Unfilled frames: the crest moves toward higher pixel indexes. */
        pd_fx_render(&a, &profile, &start);
        pd_fx_render(&plain, &profile, &later);
        for (size_t i = 1; i < 25; i++) {
            if (a.px[i].r > a.px[peak_a].r) peak_a = i;
            if (plain.px[i].r > plain.px[peak_b].r) peak_b = i;
        }
        CHECK(peak_b > peak_a && peak_b - peak_a <= 4);
        /* Filled frame: the done part matches the unfilled wave and animates; the rest stays the rest color. */
        profile.fill = true;
        profile.rest = (pd_rgb_t){1, 2, 3};
        pd_fx_render(&frame, &profile, &later);
        for (size_t i = 0; i < 11; i++) {
            CHECK(px_is(&frame, i, plain.px[i].r, plain.px[i].g, plain.px[i].b));
            moved = moved || frame.px[i].r != a.px[i].r;
        }
        CHECK(moved);
        for (size_t i = 12; i < 25; i++) {
            CHECK(px_is(&frame, i, 1, 2, 3));
        }
    }

    /*
     * Rainbow direction, justified by the contract above: the preview moves the rainbow toward the last pixel, and a
     * rainbow that runs toward pixel 0 again fails here. A phase step of 32 on 16 pixels (16 hue steps each) shifts
     * the pattern exactly 2 pixels up. No other test compares rainbow frames over time.
     */
    {
        pd_profile_t profile = solid_profile(PD_FX_RAINBOW, (pd_rgb_t){255, 255, 255}, 50);
        pd_fx_params_t start = {.count = 16, .time_ms = 0, .progress = -1};
        pd_fx_params_t later = start;
        pd_fx_frame_t a;
        later.time_ms = (pd_fx_period_ms(50) * 32u + 255u) / 256u;
        pd_fx_render(&a, &profile, &start);
        pd_fx_render(&frame, &profile, &later);
        for (size_t i = 0; i + 2 < 16; i++) {
            CHECK(px_is(&frame, i + 2, a.px[i].r, a.px[i].g, a.px[i].b));
        }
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

    /* A count of 0 renders nothing, and a large count is clamped to the strip size. */
    {
        pd_profile_t profile = solid_profile(PD_FX_STATIC, color, 50);
        pd_fx_params_t zero = {.count = 0, .time_ms = 0, .progress = -1};
        pd_fx_params_t big = {.count = 200, .time_ms = 0, .progress = -1};
        pd_fx_render(&frame, &profile, &zero);
        CHECK(frame.count == 0);
        pd_fx_render(&frame, &profile, &big);
        CHECK(frame.count == PD_LED_MAX);
        CHECK(px_is(&frame, PD_LED_MAX - 1, 10, 20, 30));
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

static int frames_equal(const pd_fx_frame_t *a, const pd_fx_frame_t *b)
{
    return a->count == b->count && memcmp(a->px, b->px, a->count * sizeof(a->px[0])) == 0;
}

static void test_clock_unchanged(void)
{
    /* While the speed never changes, the clock gives the same frames as the monotonic time. */
    for (int fx = 0; fx < PD_FX_COUNT; fx++) {
        pd_profile_t profile = solid_profile((pd_fx_t)fx, (pd_rgb_t){200, 100, 50}, 37);
        pd_fx_clock_t clock;
        pd_fx_frame_t plain;
        pd_fx_frame_t clocked;
        pd_fx_params_t a = {.count = 25, .time_ms = 0, .progress = -1};
        pd_fx_params_t b = {.count = 25, .time_ms = 0, .progress = -1};
        int same = 1;

        memset(&clock, 0, sizeof(clock));
        for (uint32_t t = 123456; t < 123456 + 20000; t += 33) {
            a.time_ms = t;
            b.time_ms = pd_fx_clock_tick(&clock, t, (pd_fx_t)fx, 37);
            pd_fx_render(&plain, &profile, &a);
            pd_fx_render(&clocked, &profile, &b);
            same = same && b.time_ms == t && frames_equal(&plain, &clocked);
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

/* Cycle length of an effect at a speed, as the tests expect it. */
static uint32_t test_cycle(pd_fx_t fx, uint8_t speed)
{
    uint32_t period = pd_fx_period_ms(speed);

    if (fx == PD_FX_STROBE) {
        return period / 6u < 334u ? 334u : period / 6u;
    }
    return period;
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
 * Justification (changed list). The contract is docs/DESIGN.md section 7: the two temperature effects animate
 * with the wave period, so a speed change (a fan that follows speed_fan) must keep their position in the
 * cycle like the other animated effects. The plausible defect is a missing cycle length for them in the
 * clock, which makes the wave jump on every speed step. No existing test covers it: the list held only the
 * seven older animated effects, and the old temperature effects had no cycle.
 *
 * The chase effects use the same one-lap cycle, so they are in the list too: a missing cycle length in
 * cycle_ms() would make the head jump on a speed change.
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
                uint32_t cycle = test_cycle(fx, speed);
                uint32_t anim = pd_fx_clock_tick(&clock, t, fx, speed);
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
            /* The change must not step more than the steepest steady frame at the fastest speed, plus rounding. */
            pd_profile_t fast = solid_profile(PD_FX_BREATHING, (pd_rgb_t){255, 255, 255}, 100);
            pd_fx_params_t at = {.count = 25, .time_ms = 0, .progress = -1};
            pd_fx_frame_t ref;
            int steady = 0;
            int prev = -1;

            for (uint32_t ms = 0; ms < 5000; ms += 33) {
                at.time_ms = ms;
                pd_fx_render(&ref, &fast, &at);
                if (prev >= 0) {
                    int d = (int)ref.px[0].r - prev;
                    steady = (d < 0 ? -d : d) > steady ? (d < 0 ? -d : d) : steady;
                }
                prev = ref.px[0].r;
            }
            CHECK(steady > 40 && steady < 70);
            CHECK(max_level_jump <= steady + 3);
        }
    }

    /* Rendered check for every effect: the frame right after a speed change stays near the frame before it. */
    for (size_t k = 0; k < sizeof(fxs) / sizeof(fxs[0]); k++) {
        pd_fx_t fx = fxs[k];
        pd_profile_t profile = solid_profile(fx, (pd_rgb_t){255, 255, 255}, 20);
        pd_fx_clock_t clock;
        pd_fx_params_t in = {.count = 25, .time_ms = 0, .progress = -1};
        pd_fx_frame_t before;
        pd_fx_frame_t after;
        pd_fx_frame_t expect;
        int worst = 0;

        if (fx == PD_FX_STROBE) {
            continue; /* A pulse train has no smooth level to compare. */
        }
        for (uint32_t start = 1000; start < 1000 + 9000; start += 97) {
            memset(&clock, 0, sizeof(clock));
            /* Run at speed 20 until start, change to 80 at start + 33. */
            in.time_ms = pd_fx_clock_tick(&clock, start, fx, 20);
            profile.speed = 20;
            pd_fx_render(&before, &profile, &in);
            in.time_ms = pd_fx_clock_tick(&clock, start + 33, fx, 80);
            profile.speed = 80;
            pd_fx_render(&after, &profile, &in);
            /* The frame the old speed would show one frame later: the changed speed may move at most one step further. */
            in.time_ms = start + 33;
            profile.speed = 20;
            pd_fx_render(&expect, &profile, &in);
            for (size_t i = 0; i < 25; i++) {
                int dr = (int)after.px[i].r - expect.px[i].r;
                int dg = (int)after.px[i].g - expect.px[i].g;
                int db = (int)after.px[i].b - expect.px[i].b;
                int d = (dr < 0 ? -dr : dr) + (dg < 0 ? -dg : dg) + (db < 0 ? -db : db);
                if (d > worst) {
                    worst = d;
                }
            }
        }
        /* Without alignment the effects would differ by hundreds. With it only the rounding step stays. */
        CHECK(worst <= 3 * 40);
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

static size_t spark_count(const pd_fx_music_state_t *st, size_t count)
{
    size_t lit = 0;

    for (size_t i = 0; i < count; i++) {
        if (st->spark_level[i] != 0u) {
            lit++;
        }
    }
    return lit;
}

/*
 * Invariants: silence on a live input and a dead microphone both show the base glow of the palette color
 * at 20 percent before gamma, for every music effect and every palette, and the bar never goes dark.
 * Plausible defects: a renderer branch returns black, a new effect forgets the glow floor, a palette
 * shifts the bar but not the glow, or the glow becomes too low for gamma at 50 percent master brightness.
 * The old test covered only pulse, level, and beat with the fixed palette, so it cannot detect a missing
 * floor in bloom, rings, flow, or spark, or a palette that leaves the glow unchanged.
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

    /* The glow follows the profile colour and stays lit after gamma at 50 percent master brightness. */
    {
        pd_music_t m = make_music(PD_MFX_PULSE, color, 50, 50);
        pd_fx_music_state_t st;
        pd_audio_level_t in = sound(0, 0);

        memset(&st, 0, sizeof(st));
        pd_fx_music(&frame, 25, &m, &in, 0, &st);
        CHECK(frame.px[0].r == 0 && frame.px[0].g > 0 && frame.px[0].b == 51);
        /* pd_light.c write_strip scales gamma output by (v * 127 + 127) / 255 at 50 percent. */
        CHECK((pd_fx_gamma(frame.px[0].g) * 127u + 127u) / 255u >= 1u);
        CHECK((pd_fx_gamma(frame.px[0].b) * 127u + 127u) / 255u >= 1u);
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
 * only. The three documented points and the clamp are all checked, so the mapping cannot shift by
 * a segment without a failure.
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
 * Invariants: the release takes about 1.5 s at speed 1 and about 80 ms at speed 100, measured from
 * full to zero, and the attack is immediate. Plausible defects: a release driven by frames instead of
 * milliseconds, an inverted or flat speed map, or an envelope that does not reach zero. No
 * existing test covers the music envelope; test_speed_curve() checks the animation period table,
 * which is a different quantity. The test measures both endpoints within the required 20 percent
 * and checks that the fast release is shorter than the slow one.
 */
static uint32_t music_release_time(uint8_t speed)
{
    pd_music_t m = make_music(PD_MFX_PULSE, (pd_rgb_t){255, 255, 255}, speed, 50);
    pd_fx_music_state_t st;
    pd_audio_level_t in = sound(255, 0);
    pd_fx_frame_t frame;

    memset(&st, 0, sizeof(st));
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    if (st.env_q8 != 65280) {
        return 0;
    }
    in.level = 0;
    for (uint32_t t = 10; t <= 3000; t += 10) {
        pd_fx_music(&frame, 25, &m, &in, t, &st);
        if (st.env_q8 == 0) {
            return t;
        }
    }
    return 3000;
}

static void test_music_release(void)
{
    uint32_t slow = music_release_time(1);
    uint32_t fast = music_release_time(100);

    /* Speed 1 falls in about 1.5 s and speed 100 in about 80 ms, within 20 percent. */
    CHECK(slow >= 1200 && slow <= 1800);
    CHECK(fast >= 64 && fast <= 96);
    CHECK(fast < slow);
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
 * Invariants: each new beat starts a symmetric ring at the center, travel takes about 600 ms at speed 1 and
 * 250 ms at speed 100, the effect keeps at most four slots with the oldest replaced, and birth brightness
 * is at least 50 percent. Plausible defects: a ring that moves only one way, a travel time that ignores the
 * speed, a fifth ring that overwrites a live younger ring, or a birth level below the minimum. No existing
 * test renders rings; test_music_beat covers only the beat flash.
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

    /* A new ring replaces the oldest slot, so the effect keeps at most four rings. */
    m.speed = 1;
    memset(&st, 0, sizeof(st));
    in = sound(255, 0);
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    for (uint32_t beat = 1; beat <= 5; beat++) {
        in.beat_seq = beat;
        pd_fx_music(&frame, 25, &m, &in, 10u * beat, &st);
    }
    {
        size_t active = 0;

        for (size_t k = 0; k < 4; k++) {
            if (st.rings[k].active) {
                active++;
            }
        }
        CHECK(active == 4);
        CHECK(st.ring_next == 1);
        /* The newest ring took the slot of the oldest ring. */
        CHECK(st.rings[0].birth_ms == 50);
        CHECK(st.rings[1].birth_ms == 20);
    }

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
 * Invariants: the center pixel follows the current loudness, older values move outward at about 10 pixels
 * per second at speed 1 and 30 at speed 100, and the hue moves by loudness * 170 / 255 while the value
 * follows loudness. Plausible defects: a stream that never shifts, a push rate that ignores speed, a hue
 * that is fixed or inverted, or a value that ignores loudness. No existing test renders flow; the level
 * test covers a different one-sided renderer.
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

    /* Over a longer window the history moves ten pixels in one second at speed 1 and thirty per second at speed 100. */
    m = make_music(PD_MFX_FLOW, (pd_rgb_t){255, 0, 0}, 1, 1);
    memset(&st, 0, sizeof(st));
    in = sound(255, 0);
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    in.level = 0;
    pd_fx_music(&frame, 25, &m, &in, 1000, &st);
    CHECK(st.flow_hist[10] == 64);
    printf("music flow speed 1 rate %u px/s\n", (unsigned)(10u * 1000u / 1000u));
    m.speed = 100;
    memset(&st, 0, sizeof(st));
    in = sound(255, 0);
    pd_fx_music(&frame, 25, &m, &in, 0, &st);
    in.level = 0;
    pd_fx_music(&frame, 25, &m, &in, 100, &st);
    CHECK(st.flow_hist[3] == 64);
    printf("music flow speed 100 rate %u px/s\n", (unsigned)(3u * 1000u / 100u));

    /* The even count mirrors around the middle pair. */
    memset(&st, 0, sizeof(st));
    in = sound(128, 0);
    pd_fx_music(&frame, 24, &m, &in, 0, &st);
    CHECK(frame_symmetric(&frame));
    printf("music flow ok\n");
}

/*
 * Invariants: the spark generator is deterministic for the same input, a loud frame spawns level / 64
 * sparks, each new beat adds six sparks, and sparks fade to the glow at the release speed. Plausible
 * defects: a generator seeded from a global or the clock, a missing or repeated beat burst, a spawn count
 * off by one, or sparks that never clear. No existing test renders spark; the glow test covers only the
 * empty frame.
 */
static void test_music_spark(void)
{
    pd_fx_frame_t a;
    pd_fx_frame_t b;
    pd_fx_music_state_t sa;
    pd_fx_music_state_t sb;
    pd_music_t m = make_music(PD_MFX_SPARK, (pd_rgb_t){255, 255, 255}, 100, 50);
    pd_audio_level_t in = sound(0, 0);

    /* Two renderers with the same input make the same random sparks. */
    memset(&sa, 0, sizeof(sa));
    memset(&sb, 0, sizeof(sb));
    for (uint32_t t = 0; t <= 500; t += 10) {
        in.level = (uint8_t)((t / 10u) * 13u);
        in.beat_seq = t / 100u;
        pd_fx_music(&a, 25, &m, &in, t, &sa);
        pd_fx_music(&b, 25, &m, &in, t, &sb);
        CHECK(a.count == b.count);
        CHECK(memcmp(a.px, b.px, a.count * sizeof(a.px[0])) == 0);
    }

    /* A loud frame spawns three sparks, and a new beat adds six more. */
    memset(&sa, 0, sizeof(sa));
    in = sound(255, 0);
    pd_fx_music(&a, 100, &m, &in, 0, &sa);
    CHECK(spark_count(&sa, 100) == 3);
    memset(&sa, 0, sizeof(sa));
    in = sound(0, 0);
    pd_fx_music(&a, 100, &m, &in, 0, &sa);
    CHECK(spark_count(&sa, 100) == 0);
    in.beat_seq = 1;
    pd_fx_music(&a, 100, &m, &in, 10, &sa);
    CHECK(spark_count(&sa, 100) == 6);

    /* Without new sparks the beat burst fades to the glow at the release speed. */
    memset(&sa, 0, sizeof(sa));
    in = sound(0, 0);
    pd_fx_music(&a, 25, &m, &in, 0, &sa);
    in.beat_seq = 1;
    pd_fx_music(&a, 25, &m, &in, 10, &sa);
    CHECK(spark_count(&sa, 25) == 6);
    for (uint32_t t = 20; t <= 210; t += 10) {
        pd_fx_music(&a, 25, &m, &in, t, &sa);
    }
    CHECK(spark_count(&sa, 25) == 0);
    for (size_t i = 0; i < 25; i++) {
        CHECK(px_is(&a, i, 51, 51, 51));
    }
    printf("music spark ok\n");
}


int main(void)
{
    test_effective_speed();
    test_clock_unchanged();
    test_clock_continuity();
    test_speed_curve();
    test_gamma();
    test_progress_fill();
    test_current_limit();
    test_crossfade();
    test_strobe();
    test_strobe_speed_change();
    test_effects();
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
