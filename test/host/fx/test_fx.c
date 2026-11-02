/*
 * Host tests for the pure effect engine (main/pd_fx.c).
 *
 * The tests use the C standard library only and print one line per case. The exit status is
 * non-zero when a case fails, so run.sh can stop on the first failing run.
 */
#include <stdio.h>
#include <string.h>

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

    /* The progress effect fills with the job progress. */
    {
        pd_profile_t profile = solid_profile(PD_FX_PROGRESS, (pd_rgb_t){255, 255, 255}, 50);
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

    /* The progress effect without a known progress shows the static color. */
    {
        pd_profile_t profile = solid_profile(PD_FX_PROGRESS, (pd_rgb_t){255, 255, 255}, 50);
        pd_fx_params_t unknown = {.count = 25, .time_ms = 0, .progress = -1};
        pd_fx_render(&frame, &profile, &unknown);
        for (size_t i = 0; i < 25; i++) {
            CHECK(px_is(&frame, i, 255, 255, 255));
        }
    }

    /* A printing fill follows the progress from the snapshot. */
    {
        pd_profile_t profile = solid_profile(PD_FX_STATIC, (pd_rgb_t){255, 255, 255}, 50);
        profile.fill = true;
        profile.rest.r = 0;
        pd_fx_render(&frame, &profile, &in);
        CHECK(px_is(&frame, 0, 255, 255, 255));
        CHECK(px_is(&frame, 11, 191, 191, 191));
        CHECK(px_is(&frame, 24, 0, 0, 0));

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

int main(void)
{
    test_speed_curve();
    test_gamma();
    test_progress_fill();
    test_current_limit();
    test_crossfade();
    test_strobe();
    test_effects();

    if (g_failures != 0) {
        printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("all effect engine tests passed\n");
    return 0;
}
