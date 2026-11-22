/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host tests for the light decisions of pd_light.c.
//
// Contract: the frame decision in choose_plan() follows the precedence order, highest first:
// (1) power off or idle standby, (2) boot check, (3) OTA, (4) color test, (5) live printer error in printer
// mode, (6) preview, (7) music mode, (8) finished hold, (9) DDP stream, (10) link problem, (11) unknown state
// dim blue, (12) idle music, (13) state profile or Custom color. The finished hold and the idle standby start
// and end on the documented clock and job rules. source_pixel() maps the bar and the ring as its comment
// states. One current budget covers the ring and the logo, and a logo strip that failed at boot draws none.
//
// Defect that makes it fail: a swapped branch order in choose_plan(), a hold or standby timer that runs on the
// wrong duration or ignores a new job, a changed ring or bar mapping, a current limit that misses the budget,
// or a dead logo strip that still dims the ring.
//
// Why no other suite covers it: no other host suite builds pd_light.c. Its decision functions are static, so
// this file includes pd_light.c directly. pd_fx.c and pd_state.c are the real modules; only the LED driver,
// FreeRTOS, the clock, and the getters of other modules are stubbed.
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
int pd_fan_percent(void) { return -1; }

// ---------------------------------------------------------------------------------------------
// Product descriptors and fixtures.
// ---------------------------------------------------------------------------------------------

// Panda Status V1 like: a 25-pixel bar with a microphone and no logo.
static const pd_product_t k_bar = {
    .name = "Bar", .led_gpio = 5, .button_gpio = 9, .led_count_default = 25,
    .fx_mask = PD_FX_MASK_STATUS, .ring = false, .audio = true, .logo = NULL, .fan_gpio = -1,
};

// Logo string of the ring product: four pixels.
static const pd_logo_hw_t k_logo = { .gpio = 6, .count = 4, .fx_mask = PD_FX_BIT(PD_FX_STATIC) };

// Panda Jetpack like: a 12-pixel ring with a four-pixel logo and no microphone.
static const pd_product_t k_ring = {
    .name = "Ring", .led_gpio = 4, .button_gpio = 9, .led_count_default = 12,
    .fx_mask = PD_FX_BIT(PD_FX_STATIC), .ring = true, .audio = false, .logo = &k_logo, .fan_gpio = -1,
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

// ---------------------------------------------------------------------------------------------
// Precedence of choose_plan().
// ---------------------------------------------------------------------------------------------

// Command block and inputs of one choose_plan() call.
static light_cmd_t g_cmd;
static bool g_standby;
static const int64_t k_now = 100000000; // 100 s, after the boot check of a frame at 0.

// Resets the decision inputs: bar product, printer mode, live idle printer, boot check over, nothing running.
static void prec_reset(void) {
    pd_product_set(&k_bar);
    base_settings(&s_cfg, 25);
    base_snapshot(&s_snap);
    s_hold = false;
    s_boot_started = true;
    s_boot_skip = false;
    s_boot_start_us = 0;
    s_stream_count = 0;
    memset(&g_cmd, 0, sizeof(g_cmd));
    g_standby = false;
}

// Makes the condition of one precedence rule true, without touching the conditions of the other rules.
static void enable(int rule) {
    switch (rule) {
    case 1: s_cfg.light.power = false; break;
    case 2: s_boot_start_us = k_now - 1000; break;      // 1 ms into the boot check.
    case 3: g_cmd.ota = true; break;
    case 4: g_cmd.color_test = true; break;
    case 5: s_snap.error = true; break;                  // Live link, printer mode.
    case 6: g_cmd.preview = true; g_cmd.preview_state = PD_ST_HEATING; break;
    case 7: s_cfg.light.mode = PD_MODE_MUSIC; break;
    case 8: s_hold = true; s_snap.phase = PD_PHASE_FINISHED; break;
    case 9: s_cfg.printer.source = PD_SRC_DDP; s_stream_count = 3; break;
    case 10: s_snap.link = PD_LINK_OFFLINE; break;
    case 11: s_snap.phase = PD_PHASE_UNKNOWN; break;     // Live link, unknown phase.
    case 12: s_cfg.light.idle_music = true; break;
    default: break;                                      // Rule 13 needs no condition.
    }
}

// Runs choose_plan() and returns the rule number (1..13) that produced the plan, 0 for none.
static int decided_rule(void) {
    plan_t p;

    choose_plan(&g_cmd, g_standby, k_now, &p);
    switch (p.kind) {
    case PLAN_BLACK: return 1;
    case PLAN_BOOT: return 2;
    case PLAN_OTA: return 3;
    case PLAN_COLOR_TEST: return 4;
    case PLAN_ERROR: return 5;
    case PLAN_STREAM: return 9;
    case PLAN_MUSIC: return s_cfg.light.mode == PD_MODE_MUSIC ? 7 : 12;
    case PLAN_PROFILE:
        if (p.profile == &s_cfg.light.state[PD_ST_HEATING] && p.state == PD_ST_HEATING) return 6;
        if (p.profile == &s_cfg.light.state[PD_ST_FINISHED]) return 8;
        if (p.profile == &k_problem_profile) return 10;
        if (p.profile == &k_unknown_profile) return 11;
        return 13;
    default: return 0;
    }
}

// Checks one pair: each condition alone selects its own rule, and with both the higher rule wins.
static void check_pair(int high, int low) {
    prec_reset(); enable(high);
    CHECK(decided_rule() == high);
    prec_reset(); enable(low);
    CHECK(decided_rule() == low);
    prec_reset(); enable(high); enable(low);
    CHECK(decided_rule() == high);
}

static void test_precedence_pairs(void) {
    prec_reset();
    CHECK(decided_rule() == 13);
    check_pair(1, 2);
    check_pair(2, 3);
    check_pair(3, 4);
    check_pair(4, 5);
    check_pair(5, 6);
    check_pair(6, 7);
    // (7, 8): no pair. The hold needs printer mode and music mode excludes it.
    // (8, 9) and (9, 10): no pair. A DDP source forces manual mode, and both rules need printer mode.
    check_pair(10, 11);
    check_pair(11, 12);
    check_pair(12, 13);
}

// Standby is the other half of rule 1. A link problem with idle music shows the problem light, not music.
static void test_precedence_extra(void) {
    prec_reset(); g_standby = true; enable(2);
    CHECK(decided_rule() == 1);
    prec_reset(); enable(10); enable(12);
    CHECK(decided_rule() == 10);
    // The preview wins over the finished hold (6 over 8).
    prec_reset(); enable(6); enable(8);
    CHECK(decided_rule() == 6);
    // A DDP stream wins over the Custom color of manual mode (9 over 13), and the Custom color shows without it.
    prec_reset(); s_cfg.light.mode = PD_MODE_MANUAL; enable(9);
    CHECK(decided_rule() == 9);
    prec_reset(); s_cfg.light.mode = PD_MODE_MANUAL; s_cfg.printer.source = PD_SRC_DDP;
    {
        plan_t p;
        choose_plan(&g_cmd, g_standby, k_now, &p);
        CHECK(p.kind == PLAN_PROFILE && p.profile == &s_cfg.light.manual);
    }
}

// ---------------------------------------------------------------------------------------------
// Finished hold and standby, driven frame by frame through render_once() on the fake clock.
// ---------------------------------------------------------------------------------------------

// Starts the light on the bar product with printer-mode settings at fake time 0, and renders the first frame
// at 0 so the 1.5 s boot check is over before the test frames.
static void start_bar(uint16_t standby_min) {
    pd_product_set(&k_bar);
    fake_now_us = 0;
    pd_state_init();
    base_settings(&g_cfg, 25);
    g_cfg.light.standby_min = standby_min;
    base_snapshot(&g_snap);
    CHECK(pd_light_start() == ESP_OK);
    render_once(0);
}

// Renders one frame at the given fake time and returns the published status.
static pd_light_status_t frame_at(int64_t t_us) {
    pd_light_status_t st;

    fake_now_us = t_us;
    render_once(t_us);
    pd_light_status(&st);
    return st;
}

static void test_finished_hold(void) {
    pd_light_status_t st;

    start_bar(0);
    g_snap.phase = PD_PHASE_PRINTING;
    st = frame_at(10000000);
    CHECK(!st.finish_hold && st.state == PD_ST_PRINTING);

    // The print finishes at 20 s: the hold starts and shows the finished profile.
    g_snap.phase = PD_PHASE_FINISHED;
    st = frame_at(20000000);
    CHECK(st.finish_hold && st.state == PD_ST_FINISHED);

    // finish_hold_min is 2: the hold runs until 20 s + 120 s = 140 s.
    st = frame_at(139999999);
    CHECK(st.finish_hold && st.state == PD_ST_FINISHED);
    st = frame_at(140000000);
    CHECK(!st.finish_hold && st.state == PD_ST_IDLE);
    // It does not start again while the phase stays finished.
    st = frame_at(150000000);
    CHECK(!st.finish_hold);
}

static void test_finished_hold_new_job(void) {
    pd_light_status_t st;

    start_bar(0);
    g_snap.phase = PD_PHASE_PRINTING;
    frame_at(10000000);
    g_snap.phase = PD_PHASE_FINISHED;
    st = frame_at(20000000);
    CHECK(st.finish_hold);

    // A new job generation ends the hold long before its deadline, even with the phase still finished.
    g_snap.job_gen = 2;
    st = frame_at(30000000);
    CHECK(!st.finish_hold && st.state == PD_ST_IDLE);
}

static void test_standby(void) {
    pd_light_status_t st;

    start_bar(1);

    // standby_min is 1: an idle light sleeps 60 s after the last wake at 0.
    st = frame_at(59999999);
    CHECK(!st.standby);
    st = frame_at(60000000);
    CHECK(st.standby);
    // After the 400 ms crossfade, standby writes black on every pixel.
    st = frame_at(60500000);
    CHECK(st.standby);
    for (int i = 0; i < 25; i++) {
        CHECK(s_strip->px[i][0] == 0 && s_strip->px[i][1] == 0 && s_strip->px[i][2] == 0);
    }

    // A new job generation wakes the light, with the printer still idle.
    g_snap.job_gen = 2;
    st = frame_at(70000000);
    CHECK(!st.standby);
    // Standby returns 60 s after that wake.
    st = frame_at(129999999);
    CHECK(!st.standby);
    st = frame_at(130000000);
    CHECK(st.standby);
}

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
    plan_t plan = { .kind = PLAN_PROFILE, .brightness = 100, .gain = 255 };
    pd_fx_frame_t f;

    pd_product_set(&k_ring);
    base_settings(&s_cfg, 12);
    s_strip = &ring;
    memset(&f, 0, sizeof(f));
    f.count = 12;
    f.px[1].r = 255;
    write_strip(&plan, &f, 255);
    for (int i = 0; i < 12; i++) {
        CHECK(ring.px[i][0] == (i == 11 ? 255 : 0));
    }
}

// ---------------------------------------------------------------------------------------------
// Current budget of limit_strings() and the logo strip.
// ---------------------------------------------------------------------------------------------

// Sets the frame count and fills its first lit pixels with full red.
static void red_frame(pd_fx_frame_t *f, size_t count, size_t lit) {
    memset(f, 0, sizeof(*f));
    f->count = count;
    for (size_t i = 0; i < lit; i++) f->px[i].r = 255;
}

static void test_limit_strings(void) {
    pd_fx_frame_t ring, logo;

    pd_product_set(&k_ring);
    base_settings(&s_cfg, 12);
    // 100 mA allows 100 * 255 / 20 = 1275 channel units.
    s_cfg.light.current_ma = 100;

    // 10 full red pixels are 2550 units: every channel scales by 1275 / 2550, 255 to 127.
    red_frame(&ring, 12, 10);
    red_frame(&logo, 0, 0);
    limit_strings(&ring, &logo);
    for (int i = 0; i < 10; i++) CHECK(ring.px[i].r == 127);
    CHECK(ring.px[10].r == 0);

    // 5 full red pixels are 1275 units, exactly the budget: no change.
    red_frame(&ring, 12, 5);
    limit_strings(&ring, &logo);
    for (int i = 0; i < 5; i++) CHECK(ring.px[i].r == 255);

    // The ring and the logo share the budget: 1275 + 1275 units scale both by one half.
    red_frame(&ring, 12, 5);
    red_frame(&logo, 4, 4);
    logo.px[0].g = 255;                 // Logo: 4 * 255 + 255 = 1275 units.
    limit_strings(&ring, &logo);
    for (int i = 0; i < 5; i++) CHECK(ring.px[i].r == 127);
    CHECK(logo.px[0].r == 127 && logo.px[0].g == 127 && logo.px[3].r == 127);
}

// L-06 regression: a logo strip that failed at boot (s_logo_strip NULL) draws no part of the shared budget.
// Contract: the ring of a product with a logo gets the whole budget when the logo driver did not start.
// Defect: write_strip() counted the rendered logo frame in limit_strings() even with no logo strip, so the
// ring dimmed for a logo that is off. No other test renders the ring and the logo together.
static void ring_with_logo(bool logo_alive, uint8_t expect_r) {
    static struct led_strip_t ring, logo_dummy;
    light_cmd_t cmd;
    plan_t plan = { .kind = PLAN_PROFILE, .brightness = 100, .gain = 255 };
    pd_fx_frame_t f;

    pd_product_set(&k_ring);
    base_settings(&s_cfg, 12);
    // 100 mA allows 1275 channel units. The ring is 12 full red pixels, 3060 units; the logo is 4 full white
    // pixels, 3060 units.
    s_cfg.light.current_ma = 100;
    s_lock = xSemaphoreCreateMutex();
    s_strip = &ring;
    s_logo_strip = logo_alive ? &logo_dummy : NULL;
    memset(&cmd, 0, sizeof(cmd));
    red_frame(&f, 12, 12);

    render_logo(&cmd, k_now);
    write_strip(&plan, &f, 255);
    for (int i = 0; i < 12; i++) {
        CHECK(ring.px[i][0] == expect_r && ring.px[i][1] == 0 && ring.px[i][2] == 0);
    }
}

// Logo strip alive: 255 * 1275 / (3060 + 3060) = 53.
static void test_logo_alive_shares_budget(void) { ring_with_logo(true, 53); }

// Logo strip failed: the ring alone, 255 * 1275 / 3060 = 106.
static void test_logo_failed_draws_no_budget(void) { ring_with_logo(false, 106); }

int main(void) {
    int failed = 0;

    failed += run("precedence pairs", test_precedence_pairs);
    failed += run("precedence extra", test_precedence_extra);
    failed += run("finished hold", test_finished_hold);
    failed += run("finished hold new job", test_finished_hold_new_job);
    failed += run("standby", test_standby);
    failed += run("source_pixel bar", test_source_pixel_bar);
    failed += run("source_pixel ring", test_source_pixel_ring);
    failed += run("ring write order", test_ring_write_order);
    failed += run("limit_strings", test_limit_strings);
    failed += run("logo alive shares budget", test_logo_alive_shares_budget);
    failed += run("logo failed draws no budget", test_logo_failed_draws_no_budget);
    if (failed) {
        printf("%d light test(s) failed\n", failed);
        return 1;
    }
    printf("all light tests passed\n");
    return 0;
}
