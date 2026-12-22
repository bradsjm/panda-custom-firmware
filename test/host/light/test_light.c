/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host tests for the light output pipeline in pd_light.c: the pixel mapping, the gamma and
// brightness pass, and the shared current budget of the ring and the logo.
//
// Contract: source_pixel() maps the bar and the ring as its comment states, and main_output()
// applies that map with the configured reverse flag before the strip write. main_output() scales one
// frame with gamma, brightness, gain, and reverse, and a dim music glow stays lit through that pass.
// One current budget covers the ring and the logo, and a logo strip that failed at boot draws none:
// the ring keeps the whole budget.
//
// Defect that makes it fail: a changed ring or bar mapping, a mapping the output pass drops or
// applies twice, a gamma or brightness pass that misses the master or profile scale, or a current
// limit that counts the rendered logo frame even with no logo strip, so the ring dims for a logo
// that is off.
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

// Calls and last flag of the DDP receiver switch, so a test can see what reload_settings() asked for.
static int g_ddp_calls;
static bool g_ddp_on;
void pd_ddp_apply(bool on) { g_ddp_calls++; g_ddp_on = on; }
void pd_audio_level(pd_audio_level_t *out) { memset(out, 0, sizeof(*out)); }
void pd_audio_want(bool on) { (void)on; }
int pd_fan_percent(void) { return -1; }

// ---------------------------------------------------------------------------------------------
// Product descriptors and fixtures.
// ---------------------------------------------------------------------------------------------

// Microphone codec pins where a descriptor has audio.
static const pd_audio_hw_t k_audio = {.i2c_sda = 2, .i2c_scl = 3, .i2s_mclk = 0, .i2s_bclk = 1, .i2s_ws = 4, .i2s_din = 10};
/** Effects of the Panda Status V1 bar: static through cylon. Test-local copy of the product mask. */
#define PD_FX_MASK_STATUS ((PD_FX_BIT(PD_FX_CYLON) << 1) - 1u)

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
// Pixel mapping of source_pixel(), and its use in the output pass.
// ---------------------------------------------------------------------------------------------

// One mapping row: the product, its pixel count, the reverse flag, and the physical-to-logical map.
typedef struct {
    const pd_product_t *product;
    size_t count;
    bool reverse;
    const size_t *want;
} map_row_t;

// A bar maps i to i, or to n-1-i when reversed.
static const size_t k_bar_fwd[25] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24 };
static const size_t k_bar_rev[25] = { 24, 23, 22, 21, 20, 19, 18, 17, 16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0 };

// A ring keeps physical 0 at the top and runs logical pixels clockwise: physical i shows logical
// (n-i) % n. A reversed ring shows logical i on physical i.
static const size_t k_ring_fwd[12] = { 0, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1 };
static const size_t k_ring_rev[12] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };

// Every product and direction of the map. Contract: source_pixel() returns the logical pixel of a
// physical position, for both geometry kinds and both directions of the reverse setting. Defect: a
// ring run anti-clockwise, a reversed bar or ring that keeps the default order, or a count that shifts
// the wrap of the ring. The output case below proves that the map reaches the strip; this case pins
// all four rows, which that one cannot.
static const map_row_t k_maps[] = {
    { &k_bar, 25, false, k_bar_fwd },
    { &k_bar, 25, true, k_bar_rev },
    { &k_ring, 12, false, k_ring_fwd },
    { &k_ring, 12, true, k_ring_rev },
};

static void test_source_pixel_map(void) {
    for (size_t r = 0; r < sizeof(k_maps) / sizeof(k_maps[0]); r++) {
        pd_product_set(k_maps[r].product);
        for (size_t i = 0; i < k_maps[r].count; i++) {
            CHECK(source_pixel(i, k_maps[r].count, k_maps[r].reverse) == k_maps[r].want[i]);
        }
    }
}

// The mapping reaches the strip in both directions. Contract: main_output() looks each output pixel up
// through source_pixel() with the reverse flag of the settings, so the physical strip shows the logical
// frame. It does that in the stream branch and in the profile branch, so both are driven here. Defect: a
// mapping this pass drops (the frame keeps its logical order) or applies twice (it rotates back). Two lit
// pixels of different colors pin the direction of the rotation, which one pixel cannot. test_source_pixel_map
// checks the table only, so a map that never reaches the output passes it.
static void test_output_mapping(void) {
    pd_light_plan_t plan = { .kind = PD_PLAN_PROFILE, .brightness = 100, .gain = 255 };
    // A received DDP frame: display values scaled by the master brightness alone, so 100 percent is exact.
    pd_light_plan_t stream = { .kind = PD_PLAN_STREAM, .brightness = 100, .gain = 255 };
    pd_fx_frame_t f;
    static struct led_strip_t strip;

    // A ring at 12 pixels: logical 1 and 2 land on physical 11 and 10.
    pd_product_set(&k_ring);
    base_settings(&s_cfg, 12);
    s_strip = &strip;
    s_tx_count = 0;
    s_clear_tail = false;
    memset(&f, 0, sizeof(f));
    f.count = 12;
    f.px[1].r = 255;
    f.px[2].g = 255;
    main_output(&plan, &f, 255, &s_main_lit);
    strip_write(s_strip, &s_main_lit, s_tx, &s_tx_count, &s_clear_tail);
    for (int i = 0; i < 12; i++) {
        CHECK(strip.px[i][0] == (i == 11 ? 255 : 0));
        CHECK(strip.px[i][1] == (i == 10 ? 255 : 0));
    }

    // Dual heat must keep the bed and nozzle on the same sides, even when motion is reversed.
    pd_profile_t heat = { .fx = PD_FX_DUAL_HEAT };
    plan.profile = &heat;
    s_cfg.light.reverse = true;
    main_output(&plan, &f, 255, &s_main_lit);
    CHECK(s_main_lit.px[11].r == 255 && s_main_lit.px[10].g == 255);
    plan.profile = NULL;

    // A reversed bar at 25 pixels: logical 2 and 22 land on physical 22 and 2.
    pd_product_set(&k_bar);
    base_settings(&s_cfg, 25);
    s_cfg.light.reverse = true;
    s_strip = &strip;
    s_tx_count = 0;
    memset(&f, 0, sizeof(f));
    f.count = 25;
    f.px[2].r = 255;
    f.px[22].b = 255;
    main_output(&plan, &f, 255, &s_main_lit);
    strip_write(s_strip, &s_main_lit, s_tx, &s_tx_count, &s_clear_tail);
    for (int i = 0; i < 25; i++) {
        CHECK(strip.px[i][0] == (i == 22 ? 255 : 0));
        CHECK(strip.px[i][2] == (i == 2 ? 255 : 0));
    }

    plan.profile = &heat;
    main_output(&plan, &f, 255, &s_main_lit);
    CHECK(s_main_lit.px[2].r == 255 && s_main_lit.px[22].b == 255);

    // The same reversed bar on a stream plan: logical 2 and 22 land on physical 22 and 2 there too.
    s_strip = &strip;
    s_tx_count = 0;
    memset(&f, 0, sizeof(f));
    f.count = 25;
    f.px[2].r = 255;
    f.px[22].g = 255;
    main_output(&stream, &f, 255, &s_main_lit);
    strip_write(s_strip, &s_main_lit, s_tx, &s_tx_count, &s_clear_tail);
    for (int i = 0; i < 25; i++) {
        CHECK(strip.px[i][0] == (i == 22 ? 255 : 0));
        CHECK(strip.px[i][1] == (i == 2 ? 255 : 0));
    }
}

// ---------------------------------------------------------------------------------------------
// Gamma, brightness, and gain of main_output().
// ---------------------------------------------------------------------------------------------

// Contract: main_output() scales one frame with gamma, master brightness, profile brightness, and gain,
// per channel, and a dim glow keeps a nonzero value after that pass. Defect: a dropped gamma, master, or
// profile scale, a dropped gain, or integer rounding that blacks out the smallest lit channel. No other test
// reads the scaled output: test_output_mapping uses full-scale channels, which every one of those stages
// leaves at 255, so a missing stage still passes it.
static void test_main_scale(void) {
    static pd_fx_frame_t f;
    pd_fx_frame_t lit;

    pd_product_set(&k_bar);
    base_settings(&s_cfg, 25);

    // 50 percent master and 50 percent profile brightness, then a 128/255 gain: mul = 31/255.
    // The gamma table gives 128 -> 56, 64 -> 12, and 255 -> 255, so the literal output is 7, 1, and 31.
    {
        pd_light_plan_t plan = { .kind = PD_PLAN_PROFILE, .brightness = 50, .gain = 128 };

        s_cfg.light.brightness = 50;
        memset(&f, 0, sizeof(f));
        f.count = 2;
        f.px[0].r = 128;
        f.px[0].g = 64;
        f.px[0].b = 255;
        f.px[1].g = 255;
        f.px[1].b = 128;
        main_output(&plan, &f, 255, &lit);
        CHECK(lit.px[0].r == 7 && lit.px[0].g == 1 && lit.px[0].b == 31);
        CHECK(lit.px[1].r == 0 && lit.px[1].g == 31 && lit.px[1].b == 7);
    }

    // The music glow of pd_fx_music() at 50 percent master brightness: gamma(35) = 3 and gamma(51) = 7,
    // so mul = 127/255 rounds them to 1 and 3 instead of black. Defect: a pipeline that blacks out the glow.
    // The master brightness is set here so this case does not depend on the case above.
    {
        pd_light_plan_t plan = { .kind = PD_PLAN_MUSIC, .brightness = 100, .gain = 255 };

        s_cfg.light.brightness = 50;
        memset(&f, 0, sizeof(f));
        f.count = 25;
        for (size_t i = 0; i < 25; i++) {
            f.px[i].r = 0;
            f.px[i].g = 35;
            f.px[i].b = 51;
        }
        main_output(&plan, &f, 255, &lit);
        for (size_t i = 0; i < 25; i++) {
            CHECK(lit.px[i].r == 0 && lit.px[i].g == 1 && lit.px[i].b == 3);
        }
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
// keeps the whole budget. Defect: output_frames() counts the rendered logo frame in the limit even with no logo
// strip, so the ring dims for a logo that is off. The test calls the output step of the render task itself.
// No other test renders the ring and the logo together, and the cases differ only in logo availability.
static void ring_with_logo(bool logo_alive, uint8_t expect_r) {
    static struct led_strip_t ring, logo_dummy;
    pd_light_cmd_t cmd;
    pd_light_plan_t plan = { .kind = PD_PLAN_PROFILE, .brightness = 100, .gain = 255 };
    pd_fx_frame_t f;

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

    output_frames(&plan, &f, 255, &cmd, k_now);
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

// Contract: the light task owns the DDP receiver. A due settings reload (the boot reload and every
// settings change) switches the receiver on for source ddp and off for any other source, and a frame
// without a due reload leaves it alone. Defect it catches: a reload that never starts DDP after the
// owner move out of pd_printer.c, or one that leaves it on after a change away from ddp. Why no
// stronger test covers it: reload_settings() is static in pd_light.c, which only this suite builds.
static void test_reload_switches_ddp(void) {
    pd_product_set(&k_bar);
    s_lock = xSemaphoreCreateMutex();

    base_settings(&g_cfg, 25);
    g_cfg.printer.source = PD_SRC_DDP;
    s_reload = true;
    reload_settings();
    CHECK(g_ddp_calls == 1 && g_ddp_on);

    reload_settings(); // No reload due: the receiver is not touched.
    CHECK(g_ddp_calls == 1);

    g_cfg.printer.source = PD_SRC_BAMBU;
    s_reload = true;
    reload_settings();
    CHECK(g_ddp_calls == 2 && !g_ddp_on);
}

int main(void) {
    int failed = 0;

    failed += run("source pixel map", test_source_pixel_map);
    failed += run("output mapping", test_output_mapping);
    failed += run("main scale", test_main_scale);
    failed += run("logo budget", test_logo_budget);
    failed += run("reload switches ddp", test_reload_switches_ddp);
    if (failed) {
        printf("%d light test(s) failed\n", failed);
        return 1;
    }
    printf("all light tests passed\n");
    return 0;
}
