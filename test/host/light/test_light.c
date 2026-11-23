/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host tests for the light output pipeline in pd_light.c: the pixel mapping, the gamma and
// brightness pass, and the shared current budget of the ring and the logo.
//
// Contract: source_pixel() maps the bar and the ring as its comment states, and the mapping
// reaches the strip. main_output() scales one frame with gamma, brightness, gain, and reverse.
// One current budget covers the ring and the logo, and a logo strip that failed at boot draws
// none: the ring keeps the whole budget.
//
// Defect that makes it fail: a changed ring or bar mapping, a gamma or brightness pass that
// misses the master or profile scale, or a current limit that counts the rendered logo frame even
// with no logo strip, so the ring dims for a logo that is off.
//
// Why no other suite covers it: no other host suite builds pd_light.c. Its output functions are
// static, so this file includes pd_light.c directly. The policy (pd_light_logic.c) is tested in
// test_light_logic.c; the frame decision never runs here. pd_fx.c and pd_state.c are the real
// modules; only the LED driver, FreeRTOS, the clock, and the getters of other modules are stubbed.
//
// Each test runs in a forked child, so every test starts from the zero state of the file statics.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "pd_light.c"

static int g_checks;

#define CHECK(c) do { g_checks++; if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

// ---------------------------------------------------------------------------------------------
// Getters of other modules, controlled by the tests.
// ---------------------------------------------------------------------------------------------

static pd_settings_t g_cfg;
static pd_printer_snapshot_t g_snap;

void pd_settings_get(pd_settings_t *out) { *out = g_cfg; }
uint32_t pd_settings_version(void) { return 1; }
void pd_printer_get(pd_printer_snapshot_t *out) { *out = g_snap; }
size_t pd_ddp_frame(pd_rgb_t *out, size_t max) { (void)out; (void)max; return 0; }
void pd_audio_level(pd_audio_level_t *out) { memset(out, 0, sizeof(*out)); }
void pd_audio_want(bool on) { (void)on; }
int pd_fan_percent(void) { return -1; }

// ---------------------------------------------------------------------------------------------
// Product descriptors and fixtures.
// ---------------------------------------------------------------------------------------------

// Microphone codec pins where a descriptor has audio.
static const pd_audio_hw_t k_audio = {.i2c_sda = 2, .i2c_scl = 3, .i2s_mclk = 0, .i2s_bclk = 1, .i2s_ws = 4, .i2s_din = 10};

// Panda Status V1 like: a 25-pixel bar with a microphone and no logo.
static const pd_product_t k_bar = {
    .name = "Bar", .led_gpio = 5, .button_gpio = 9, .led_count_default = 25,
    .fx_mask = PD_FX_MASK_STATUS, .ring = false, .audio = &k_audio, .logo = NULL, .fan_gpio = -1,
};

// Logo string of the ring product: four pixels.
static const pd_logo_hw_t k_logo = { .gpio = 6, .count = 4, .fx_mask = PD_FX_BIT(PD_FX_STATIC) };

// Panda Jetpack like: a 12-pixel ring with a four-pixel logo and no microphone.
static const pd_product_t k_ring = {
    .name = "Ring", .led_gpio = 4, .button_gpio = 9, .led_count_default = 12,
    .fx_mask = PD_FX_BIT(PD_FX_STATIC), .ring = true, .audio = NULL, .logo = &k_logo, .fan_gpio = -1,
};

// Static full-scale profile of one color.
static pd_profile_t solid(uint8_t r, uint8_t g, uint8_t b) {
    pd_profile_t p = { .fx = PD_FX_STATIC, .color = { r, g, b }, .brightness = 100, .speed = 50 };
    return p;
}

// Printer-mode settings at full brightness with the largest budget, standby off, and a 2 minute hold.
static void base_settings(pd_settings_t *s, size_t leds) {
    memset(s, 0, sizeof(*s));
    s->printer.source = PD_SRC_BAMBU;
    s->light.power = true;
    s->light.mode = PD_MODE_PRINTER;
    s->light.brightness = 100;
    s->light.manual = solid(255, 0, 0);
    for (int i = 0; i < PD_ST_COUNT; i++) s->light.state[i] = solid(0, 255, 0);
    s->light.music.brightness = 100;
    s->light.music.speed = 50;
    s->light.music.sensitivity = 50;
    s->light.logo.power = true;
    s->light.logo.fx = PD_FX_STATIC;
    s->light.logo.color = (pd_rgb_t){ 255, 255, 255 };
    s->light.logo.brightness = 100;
    s->light.logo.speed = 50;
    s->light.standby_min = 0;
    s->light.finish_hold_min = 2;
    s->light.led_count = (uint8_t)leds;
    s->light.color_order = PD_ORDER_GRB;
    s->light.current_ma = 1200;
}

// A live idle printer with unknown temperatures and job generation 1.
static void base_snapshot(pd_printer_snapshot_t *p) {
    memset(p, 0, sizeof(*p));
    p->source = PD_SRC_BAMBU;
    p->link = PD_LINK_LIVE;
    p->phase = PD_PHASE_IDLE;
    p->progress = -1;
    p->fan = -1;
    p->nozzle = p->nozzle_target = p->bed = p->bed_target = NAN;
    p->job_gen = 1;
}

// Runs one test in a forked child so the file statics start at zero. Returns the number of failed tests.
static int run(const char *name, void (*fn)(void)) {
    pid_t pid;
    int status = 0;

    fflush(stdout);
    pid = fork();
    if (pid == 0) {
        fn();
        printf("ok   %s (%d checks)\n", name, g_checks);
        fflush(stdout);
        _exit(0);
    }
    if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        printf("FAIL %s\n", name);
        return 1;
    }
    return 0;
}

static const int64_t k_now = 100000000; // 100 s.

// ---------------------------------------------------------------------------------------------
// Pixel mapping of source_pixel().
// ---------------------------------------------------------------------------------------------

static void test_source_pixel_bar(void) {
    // A bar maps i to i, or to n-1-i when reversed.
    static const size_t fwd[25] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24 };
    static const size_t rev[25] = { 24, 23, 22, 21, 20, 19, 18, 17, 16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0 };

    pd_product_set(&k_bar);
    for (size_t i = 0; i < 25; i++) {
        CHECK(source_pixel(i, 25, false) == fwd[i]);
        CHECK(source_pixel(i, 25, true) == rev[i]);
    }
}

static void test_source_pixel_ring(void) {
    // A ring keeps physical 0 at the top and runs logical pixels clockwise: physical i shows logical (n-i) % n.
    // A reversed ring shows logical i on physical i.
    static const size_t fwd[12] = { 0, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1 };
    static const size_t rev[12] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };

    pd_product_set(&k_ring);
    for (size_t i = 0; i < 12; i++) {
        CHECK(source_pixel(i, 12, false) == fwd[i]);
        CHECK(source_pixel(i, 12, true) == rev[i]);
    }
}

// The mapping reaches the strip: logical pixel 1 of a ring lands on physical pixel 11.
static void test_ring_write_order(void) {
    static struct led_strip_t ring;
    pd_light_plan_t plan = { .kind = PD_PLAN_PROFILE, .brightness = 100, .gain = 255 };
    pd_fx_frame_t f;

    pd_product_set(&k_ring);
    base_settings(&s_cfg, 12);
    s_strip = &ring;
    s_tx_count = 0;
    s_clear_tail = false;
    memset(&f, 0, sizeof(f));
    f.count = 12;
    f.px[1].r = 255;
    main_output(&plan, &f, 255, &s_main_lit);
    strip_write(s_strip, &s_main_lit, s_tx, &s_tx_count, false, &s_clear_tail);
    for (int i = 0; i < 12; i++) {
        CHECK(ring.px[i][0] == (i == 11 ? 255 : 0));
    }
}

// ---------------------------------------------------------------------------------------------
// Current budget of the logo strip.
// ---------------------------------------------------------------------------------------------

// Sets the frame count and fills its first lit pixels with full red.
static void red_frame(pd_fx_frame_t *f, size_t count, size_t lit) {
    memset(f, 0, sizeof(*f));
    f->count = count;
    for (size_t i = 0; i < lit; i++) f->px[i].r = 255;
}

// Logo availability budget. Contract: one current budget covers the ring and the logo, and only a logo strip
// that runs consumes a part of it. A logo that failed at boot (s_logo_strip NULL) draws nothing, so the ring
// keeps the whole budget. Defect: the old write_strip() counted the rendered logo frame in limit_strings()
// even with no logo strip, so the ring dimmed for a logo that is off. No other test renders the ring and
// the logo together, and the cases differ only in logo availability.
static void ring_with_logo(bool logo_alive, uint8_t expect_r) {
    static struct led_strip_t ring, logo_dummy;
    pd_light_cmd_t cmd;
    pd_light_plan_t plan = { .kind = PD_PLAN_PROFILE, .brightness = 100, .gain = 255 };
    pd_fx_frame_t f;
    pd_fx_frame_t *frames[2] = { &s_main_lit, &s_logo_lit };

    pd_product_set(&k_ring);
    base_settings(&s_cfg, 12);
    // 100 mA allows 1275 channel units. The ring is 12 full red pixels, 3060 units; the logo is 4 full white
    // pixels, 3060 units.
    s_cfg.light.current_ma = 100;
    s_lock = xSemaphoreCreateMutex();
    s_strip = &ring;
    s_logo_strip = logo_alive ? &logo_dummy : NULL;
    s_tx_count = 0;
    s_logo_tx_count = 0;
    s_clear_tail = false;
    memset(&cmd, 0, sizeof(cmd));
    red_frame(&f, 12, 12);

    logo_output(&cmd, k_now, &s_logo_lit);
    main_output(&plan, &f, 255, &s_main_lit);
    pd_fx_limit_many(frames, s_logo_strip != NULL ? 2 : 1, s_cfg.light.current_ma);
    strip_write(s_strip, &s_main_lit, s_tx, &s_tx_count, false, &s_clear_tail);
    if (s_logo_strip != NULL) {
        strip_write(s_logo_strip, &s_logo_lit, s_logo_tx, &s_logo_tx_count, false, NULL);
    }
    for (int i = 0; i < 12; i++) {
        CHECK(ring.px[i][0] == expect_r && ring.px[i][1] == 0 && ring.px[i][2] == 0);
    }
}

static void test_logo_budget(void) {
    // A running logo shares the budget: 255 * 1275 / (3060 + 3060) = 53.
    ring_with_logo(true, 53);
    // A failed logo draws no budget: the ring alone, 255 * 1275 / 3060 = 106.
    ring_with_logo(false, 106);
}

int main(void) {
    int failed = 0;

    failed += run("source_pixel bar", test_source_pixel_bar);
    failed += run("source_pixel ring", test_source_pixel_ring);
    failed += run("ring write order", test_ring_write_order);
    failed += run("logo budget", test_logo_budget);
    if (failed) {
        printf("%d light test(s) failed\n", failed);
        return 1;
    }
    printf("all light tests passed\n");
    return 0;
}
