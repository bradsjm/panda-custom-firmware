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

/*
 * Temperature effects: the documented color scale, the thermometer fill, and the unknown-temperature
 * fallback.
 *
 * Justification. The contract is docs/API.md and docs/DESIGN.md section 7: a known nozzle
 * temperature gives blue at 40 deg C, red at 300 deg C, and a thermometer bar that fills by
 * (nozzle - 40) / (top - 40) with the temperature color of each LED; an unknown temperature gives the
 * profile color. The plausible defects are an off-by-one hue point (a cold nozzle shown non-blue), a
 * thermometer top taken from a zero or missing target, a wrong fill boundary, a thermometer that
 * ignores the rest color, and a fill profile that hides a temperature effect. No existing test covers
 * these: test_effects only checks the frame count, the untouched tail, and the old seven effects.
 */
static void test_temperature(void)
{
    pd_fx_frame_t frame;
    pd_rgb_t color = {10, 20, 30};

    /* The plain temperature effect shows one scale color on the whole bar. */
    {
        /* Temperature and the color the whole bar must show. */
        static const struct {
            float temp;
            uint8_t r, g, b;
        } cases[] = {
            {20.0f, 0, 0, 255},   {40.0f, 0, 0, 255},  {170.0f, 0, 255, 0},
            {300.0f, 255, 0, 0},  {350.0f, 255, 0, 0},
        };
        pd_profile_t profile = solid_profile(PD_FX_TEMPERATURE, color, 50);

        for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
            pd_fx_params_t in = {.count = 25, .time_ms = 0, .progress = -1, .nozzle = cases[c].temp};
            pd_fx_render(&frame, &profile, &in);
            for (size_t i = 0; i < 25; i++) {
                CHECK(px_is(&frame, i, cases[c].r, cases[c].g, cases[c].b));
            }
        }
    }

    /* An unknown nozzle temperature keeps the profile color. */
    {
        pd_profile_t profile = solid_profile(PD_FX_TEMPERATURE, color, 50);
        pd_fx_params_t in = {.count = 25, .time_ms = 0, .progress = -1, .nozzle = NAN};
        pd_fx_render(&frame, &profile, &in);
        for (size_t i = 0; i < 25; i++) {
            CHECK(px_is(&frame, i, 10, 20, 30));
        }
    }

    /* The progress fill does not apply to the temperature effects. */
    {
        pd_profile_t profile = solid_profile(PD_FX_TEMPERATURE, color, 50);
        pd_fx_params_t in = {.count = 25, .time_ms = 0, .progress = 47, .nozzle = 300.0f};
        profile.fill = true;
        pd_fx_render(&frame, &profile, &in);
        for (size_t i = 0; i < 25; i++) {
            CHECK(px_is(&frame, i, 255, 0, 0));
        }
    }

    /* The thermometer keeps the profile color while the temperature is unknown. */
    {
        pd_profile_t profile = solid_profile(PD_FX_THERMOMETER, color, 50);
        pd_fx_params_t in = {.count = 25, .time_ms = 0, .progress = -1, .nozzle = NAN, .nozzle_target = 220.0f};
        pd_fx_render(&frame, &profile, &in);
        for (size_t i = 0; i < 25; i++) {
            CHECK(px_is(&frame, i, 10, 20, 30));
        }
    }

    /* Half of a 40..220 scale fills 12.5 of 25 pixels: 12 lit, one blended boundary, then the rest. */
    {
        pd_profile_t profile = solid_profile(PD_FX_THERMOMETER, color, 50);
        pd_fx_params_t in = {.count = 25, .time_ms = 0, .progress = -1, .nozzle = 130.0f, .nozzle_target = 220.0f};
        pd_fx_render(&frame, &profile, &in);
        for (size_t i = 0; i < 12; i++) {
            CHECK(!px_is(&frame, i, 0, 0, 0));
        }
        CHECK(px_is(&frame, 12, 0, 127, 77));
        for (size_t i = 13; i < 25; i++) {
            CHECK(px_is(&frame, i, 0, 0, 0));
        }

        /* The same fill uses the rest color above the boundary. */
        profile.rest = (pd_rgb_t){5, 5, 5};
        pd_fx_render(&frame, &profile, &in);
        CHECK(px_is(&frame, 12, 2, 130, 79));
        for (size_t i = 13; i < 25; i++) {
            CHECK(px_is(&frame, i, 5, 5, 5));
        }
    }

    /* A zero or missing target falls back to the 300 deg C scale. */
    {
        pd_profile_t profile = solid_profile(PD_FX_THERMOMETER, color, 50);
        pd_fx_params_t off = {.count = 25, .time_ms = 0, .progress = -1, .nozzle = 170.0f, .nozzle_target = 0.0f};
        pd_fx_params_t unknown = {.count = 25, .time_ms = 0, .progress = -1, .nozzle = 170.0f, .nozzle_target = NAN};

        pd_fx_render(&frame, &profile, &off);
        CHECK(px_is(&frame, 12, 0, 127, 0));
        CHECK(px_is(&frame, 13, 0, 0, 0));
        pd_fx_render(&frame, &profile, &unknown);
        CHECK(px_is(&frame, 12, 0, 127, 0));
    }

    /* A cold nozzle lights one pixel and never uses the rest color on it. */
    {
        pd_profile_t profile = solid_profile(PD_FX_THERMOMETER, color, 50);
        pd_fx_params_t in = {.count = 25, .time_ms = 0, .progress = -1, .nozzle = 20.0f, .nozzle_target = 220.0f};
        pd_fx_render(&frame, &profile, &in);
        CHECK(frame.px[0].r == 0 && frame.px[0].b == 255);
        for (size_t i = 1; i < 25; i++) {
            CHECK(px_is(&frame, i, 0, 0, 0));
        }
    }

    /* A reached target lights every pixel and ends warm, not blue. */
    {
        pd_profile_t profile = solid_profile(PD_FX_THERMOMETER, color, 50);
        pd_fx_params_t at = {.count = 25, .time_ms = 0, .progress = -1, .nozzle = 220.0f, .nozzle_target = 220.0f};
        pd_fx_params_t over = {.count = 25, .time_ms = 0, .progress = -1, .nozzle = 250.0f, .nozzle_target = 220.0f};

        pd_fx_render(&frame, &profile, &at);
        for (size_t i = 0; i < 25; i++) {
            CHECK(!px_is(&frame, i, 0, 0, 0));
        }
        CHECK(frame.px[24].b == 0);
        CHECK(frame.px[0].b == 255);
        pd_fx_render(&frame, &profile, &over);
        for (size_t i = 0; i < 25; i++) {
            CHECK(!px_is(&frame, i, 0, 0, 0));
        }
        CHECK(frame.px[24].b == 0);
    }
    printf("temperature effects ok\n");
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

static void test_clock_continuity(void)
{
    /* Speed steps, like a fan that rises and falls under a profile with a minimum. */
    static const uint8_t speeds[] = {20, 20, 20, 36, 52, 68, 84, 100, 100, 60, 25, 20, 20, 90, 20};
    static const pd_fx_t fxs[] = {PD_FX_BREATHING, PD_FX_STROBE, PD_FX_WAVE, PD_FX_MARQUEE, PD_FX_COLOR_CYCLE,
                                  PD_FX_RAINBOW, PD_FX_CYLON};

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

/*
 * Invariants: the shared music contract says that no sound (level 0) or no live capture shows the
 * base glow of the profile colour at 20 percent before gamma, for every music effect, and the bar never
 * goes fully dark in music mode. The glow must survive gamma and 50 percent master brightness on the
 * strip. Plausible defects: a renderer branch that returns black, uses a fixed white glow, ignores the
 * profile colour, or a glow so low that gamma rounds it to zero. No existing test builds a music frame, because
 * pd_fx_music() is new; the closest test, test_effects(), covers the printer profiles only. This
 * test is stronger than the existing tests because it covers all three effects and both silence
 * paths, and it checks that a non-white profile colour reaches the glow.
 */
static void test_music_glow(void)
{
    static const pd_music_fx_t fxs[] = {PD_MFX_PULSE, PD_MFX_LEVEL, PD_MFX_BEAT};
    pd_fx_frame_t frame;

    for (size_t k = 0; k < sizeof(fxs) / sizeof(fxs[0]); k++) {
        pd_music_t m = make_music(fxs[k], (pd_rgb_t){255, 255, 255}, 50, 50);
        pd_fx_music_state_t st;
        pd_audio_level_t in = sound(0, 0);

        /* A dead microphone shows the base glow only. */
        in.live = false;
        memset(&st, 0, sizeof(st));
        pd_fx_music(&frame, 25, &m, &in, 0, &st);
        CHECK(frame.count == 25);
        for (size_t i = 0; i < 25; i++) {
            CHECK(px_is(&frame, i, 51, 51, 51));
        }
        /* Silence on a live input shows the same glow. */
        in.live = true;
        memset(&st, 0, sizeof(st));
        pd_fx_music(&frame, 25, &m, &in, 0, &st);
        for (size_t i = 0; i < 25; i++) {
            CHECK(px_is(&frame, i, 51, 51, 51));
        }
    }

    /* The glow follows the profile colour and stays lit after gamma at 50 percent master brightness. */
    {
        pd_music_t m = make_music(PD_MFX_PULSE, (pd_rgb_t){0, 176, 255}, 50, 50);
        pd_fx_music_state_t st;
        pd_audio_level_t in = sound(0, 0);

        memset(&st, 0, sizeof(st));
        pd_fx_music(&frame, 25, &m, &in, 0, &st);
        CHECK(frame.px[0].r == 0 && frame.px[0].g > 0 && frame.px[0].b == 51);
        /* pd_light.c write_strip scales gamma output by (v * 127 + 127) / 255 at 50 percent. */
        CHECK((pd_fx_gamma(frame.px[0].g) * 127u + 127u) / 255u >= 1u);
        CHECK((pd_fx_gamma(frame.px[0].b) * 127u + 127u) / 255u >= 1u);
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
 * Invariants: a new beat_seq flashes the bar to full and steps the hue by about 40 steps on the
 * 256-step wheel, starting from the profile colour; a repeated beat_seq does not flash again, and
 * the flash fades with the release speed. Plausible defects: a beat_seq comparison that flashes on
 * every frame or never flashes, a hue that does not step, or a first flash that starts away from
 * the profile colour. No existing test calls the music renderer, so no other test protects this
 * contract. The test primes the state before the first beat, which a single-frame test cannot do.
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

    /* The next new beat flashes again and steps the hue by 40 wheel steps. */
    in.beat_seq = 2;
    pd_fx_music(&frame, 25, &m, &in, 30, &st);
    CHECK(!px_is(&frame, 0, 255, 0, 0));
    CHECK(frame.px[0].r == 255 && frame.px[0].g > 100 && frame.px[0].b == 0);
    CHECK(st.hue_offset == 40);

    /* A repeated sequence keeps the stepped hue and keeps fading. */
    pd_fx_music(&frame, 25, &m, &in, 40, &st);
    CHECK(frame.px[0].r < 255);
    CHECK(frame.px[0].g > 100);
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
    test_temperature();
    test_cylon();
    test_music_glow();
    test_music_pulse();
    test_music_sensitivity();
    test_music_level();
    test_music_beat();
    test_music_release();

    if (g_failures != 0) {
        printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("all effect engine tests passed\n");
    return 0;
}
