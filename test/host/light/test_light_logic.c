/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host tests for the pure light policy in pd_light_logic.c.
//
// Contract: pd_light_step() follows the precedence order, highest first: (1) power off or idle
// standby, (2) boot check, (3) OTA, (4) color test, (5) live printer error in printer mode,
// (6) preview, (7) music mode, (8) finished hold, (9) DDP stream, (10) link problem, (11) unknown
// state dim blue, (12) idle music, (13) state profile or Custom color. The finished hold and the idle
// standby start and end on the documented clock and job rules. Only a plan, profile, music,
// brightness, or reverse change starts or cuts a crossfade. Progress is eased while the link is
// live and -1 otherwise. Audio demand follows the music plan, and the status follows the same
// command snapshot as the plan.
//
// Defect that makes it fail: a swapped branch order in the plan choice, a boot check that ends
// early or late, a hold or standby timer
// that runs on the wrong duration or ignores a new job, a crossfade started by a logo, hostname,
// or inactive-profile edit, a stale progress shown on a dead link, audio demand that misses idle
// music or stays on during a print, or a status that disagrees with the plan (for example standby
// reported while a preview shows).
//
// Why no other suite covers it: no other host suite builds pd_light_logic.c. The policy state lives
// in the caller-owned model, so each test drives pd_light_model_init() + pd_light_cmd_expire() +
// pd_light_step() with no fork and no include of pd_light.c. pd_fx.c and pd_state.c are linked but
// the policy calls neither; only the C library and the stubbed esp_err.h are needed.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pd_light_logic.h"

static int g_checks;
static int g_failures;

#define CHECK(c) do { g_checks++; if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_failures++; } } while (0)

// ---------------------------------------------------------------------------------------------
// Fixture: one policy model with printer-mode settings and a live idle printer.
// ---------------------------------------------------------------------------------------------

static pd_light_model_t g_model;
static pd_settings_t g_cfg;
static pd_printer_snapshot_t g_snap;
static pd_light_cmd_t g_cmd;
static int64_t g_activity_us;
static size_t g_stream_count;
static pd_light_out_t g_out;

static const int64_t k_now = 100000000; // 100 s, after the boot check of a first frame at 0.

// Panda Status V1 like: a 25-pixel bar with a microphone and no logo. Only the light fields matter:
// the policy never reads the GPIOs.
static const pd_audio_hw_t k_audio = {.i2c_sda = 2, .i2c_scl = 3, .i2s_mclk = 0, .i2s_bclk = 1, .i2s_ws = 4, .i2s_din = 10};
/** Effects of the Panda Status V1 bar: static through cylon. Test-local copy of the product mask. */
#define PD_FX_MASK_STATUS ((PD_FX_BIT(PD_FX_CYLON) << 1) - 1u)
static const pd_product_t k_bar = {
    .name = "Bar", .led_gpio = 5, .button_gpio = 9, .led_count_default = 25,
    .fx_mask = PD_FX_MASK_STATUS, .ring = false, .audio = &k_audio, .logo = NULL, .fan_gpio = -1,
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

// Runs one policy step at the given time and remembers its outputs.
static void run_step(int64_t now_us) {
    pd_light_inputs_t in;

    memset(&in, 0, sizeof(in));
    pd_light_cmd_expire(&g_model, &g_cfg, &g_snap, &g_cmd, now_us);
    in.cfg = &g_cfg;
    in.snap = &g_snap;
    in.cmd = g_cmd;
    in.activity_us = g_activity_us;
    in.stream_count = g_stream_count;
    pd_light_step(&g_model, &in, now_us, &g_out);
}

// Resets the fixture and runs the first frame at first_us. The steps of a test move the clock forward only.
static void prec_reset_at(int64_t first_us) {
    pd_product_set(&k_bar);
    base_settings(&g_cfg, 25);
    base_snapshot(&g_snap);
    memset(&g_cmd, 0, sizeof(g_cmd));
    memset(&g_out, 0, sizeof(g_out));
    g_activity_us = 0;
    g_stream_count = 0;
    pd_light_model_init(&g_model);
    run_step(first_us); // Starts the 1.5 s boot check, discarded.
}

// Resets the fixture with the first frame at 0. k_now is long after the 1.5 s boot check of that frame.
static void prec_reset(void) {
    prec_reset_at(0);
}

// Starts a finished hold the documented way: an active job at 10 s, finished at 20 s.
static void start_hold(void) {
    g_snap.phase = PD_PHASE_PRINTING;
    run_step(10000000);
    CHECK(g_out.status.finish_hold == false);
    g_snap.phase = PD_PHASE_FINISHED;
    run_step(20000000);
    CHECK(g_out.status.finish_hold == true);
}

// ---------------------------------------------------------------------------------------------
// Precedence of the plan choice.
// ---------------------------------------------------------------------------------------------

// Makes the condition of one precedence rule true, without touching the conditions of the other rules.
// Rule 8 needs two frames, so it runs its own job sequence here.
static int64_t g_test_now = 100000000;

static void enable(int rule) {
    switch (rule) {
    case 1: g_cfg.light.power = false; break;
    case 2: g_test_now = 1000; break;      // 1 ms into the boot check of the frame at 0.
    case 3: g_cmd.ota = true; break;
    case 4: g_cmd.color_test = true; g_cmd.color_test_until_us = g_test_now + 1000000; break;
    case 5: g_snap.error = true; break;                  // Live link, printer mode.
    case 6: g_cmd.preview = true; g_cmd.preview_state = PD_ST_HEATING; g_cmd.preview_until_us = g_test_now + 1000000; break;
    case 7: g_cfg.light.mode = PD_MODE_MUSIC; break;
    case 8: start_hold(); break;
    case 9: g_cfg.printer.source = PD_SRC_DDP; g_stream_count = 3; break;
    case 10: g_snap.link = PD_LINK_OFFLINE; break;
    case 11: g_snap.phase = PD_PHASE_UNKNOWN; break;     // Live link, unknown phase.
    case 12: g_cfg.light.idle_music = true; break;
    default: break;                                      // Rule 13 needs no condition.
    }
}

// True when the plan profile is the dim blue unknown light: #2870ff at brightness 20.
static bool is_unknown(const pd_light_plan_t *p) {
    return p->profile != NULL && p->profile->color.r == 0x28 && p->profile->color.g == 0x70 &&
           p->profile->color.b == 0xff && p->profile->brightness == 20;
}

// True when the plan profile is the dim magenta problem light: #ff00c0 at brightness 35.
static bool is_problem(const pd_light_plan_t *p) {
    return p->profile != NULL && p->profile->color.r == 0xff && p->profile->color.g == 0x00 &&
           p->profile->color.b == 0xc0 && p->profile->brightness == 35;
}

// Runs the plan choice and returns the rule number (1..13) that produced it, 0 for none.
static int decided_rule(void) {
    pd_light_plan_t *p = &g_out.plan;

    run_step(g_test_now);
    switch (p->kind) {
    case PD_PLAN_BLACK: return 1;
    case PD_PLAN_BOOT: return 2;
    case PD_PLAN_OTA: return 3;
    case PD_PLAN_COLOR_TEST: return 4;
    case PD_PLAN_ERROR: return 5;
    case PD_PLAN_STREAM: return 9;
    case PD_PLAN_MUSIC: return g_cfg.light.mode == PD_MODE_MUSIC ? 7 : 12;
    case PD_PLAN_PROFILE:
        if (p->profile == &g_cfg.light.state[PD_ST_HEATING] && p->state == PD_ST_HEATING) return 6;
        if (p->profile == &g_cfg.light.state[PD_ST_FINISHED]) return 8;
        if (is_problem(p)) return 10;
        if (is_unknown(p)) return 11;
        return 13;
    default: return 0;
    }
}

// Checks one pair: each condition alone selects its own rule, and with both the higher rule wins.
static void check_pair(int high, int low) {
    prec_reset(); g_test_now = k_now; enable(high);
    CHECK(decided_rule() == high);
    prec_reset(); g_test_now = k_now; enable(low);
    CHECK(decided_rule() == low);
    prec_reset(); g_test_now = k_now; enable(high); enable(low);
    CHECK(decided_rule() == high);
}

static void test_precedence_pairs(void) {
    prec_reset(); g_test_now = k_now;
    CHECK(decided_rule() == 13);
    check_pair(1, 2);
    check_pair(2, 3);
    check_pair(3, 4);
    check_pair(4, 5);
    // (5, 6): a live error ends a running preview in pd_light_cmd_expire(), so the preview must be
    // established after the error is already seen. A preview set in the same step as the error is
    // cancelled before the plan choice, which would let the preview branch move ahead of the error
    // branch without a failure.
    prec_reset(); g_test_now = k_now; enable(5);
    CHECK(decided_rule() == 5);
    prec_reset(); g_test_now = k_now; enable(6);
    CHECK(decided_rule() == 6);
    prec_reset(); g_test_now = k_now; enable(5);
    CHECK(decided_rule() == 5); // The error is seen now, so it no longer cancels the preview below.
    enable(6);
    CHECK(decided_rule() == 5); // A live preview loses to the live error.
    check_pair(6, 7);
    // (7, 8): no pair. The hold needs printer mode and music mode excludes it.
    // (8, 9) and (9, 10): no pair. A DDP source forces manual mode, and both rules need printer mode.
    check_pair(10, 11);
    check_pair(11, 12);
    check_pair(12, 13);
}

// Contract: the boot check runs for 1.5 s from the first rendered frame, then the steady plan shows. Defect: a
// boot check that starts at zero instead of on the first frame, or one that ends early or late. No stronger test:
// the precedence cases start the first frame at zero, where a check anchored at zero is invisible.
static void test_boot_check_duration(void) {
    // The first frame is at 40 s, so a check anchored at 0 aborts 40 s before its own deadline.
    prec_reset_at(40000000);
    g_test_now = 41499999; // 1.499999 s after the first frame: still the boot check.
    CHECK(decided_rule() == 2);
    g_test_now = 41500000; // 1.5 s after the first frame: the steady plan.
    CHECK(decided_rule() == 13);
}

static void test_precedence_extra(void) {
    // Standby is the other half of rule 1: an idle light with a 1 min standby sleeps at 100 s.
    prec_reset(); g_test_now = k_now; g_cfg.light.standby_min = 1;
    CHECK(decided_rule() == 1);
    // A link problem with idle music shows the problem light, not music.
    prec_reset(); g_test_now = k_now; enable(10); enable(12);
    CHECK(decided_rule() == 10);
    // The preview wins over the finished hold (6 over 8).
    prec_reset(); g_test_now = k_now; enable(6); enable(8);
    CHECK(decided_rule() == 6);
    // A DDP stream wins over the Custom color of manual mode (9 over 13), and the Custom color shows without it.
    prec_reset(); g_test_now = k_now; g_cfg.light.mode = PD_MODE_MANUAL; enable(9);
    CHECK(decided_rule() == 9);
    prec_reset(); g_test_now = k_now; g_cfg.light.mode = PD_MODE_MANUAL; g_cfg.printer.source = PD_SRC_DDP;
    CHECK(decided_rule() == 13 && g_out.plan.profile == &g_cfg.light.manual);
}

// ---------------------------------------------------------------------------------------------
// Finished hold and standby, driven frame by frame.
// ---------------------------------------------------------------------------------------------

static void test_finished_hold(void) {
    prec_reset();
    g_snap.phase = PD_PHASE_PRINTING;
    run_step(10000000);
    CHECK(!g_out.status.finish_hold && g_out.status.state == PD_ST_PRINTING);

    // The print finishes at 20 s: the hold starts and shows the finished profile.
    g_snap.phase = PD_PHASE_FINISHED;
    run_step(20000000);
    CHECK(g_out.status.finish_hold && g_out.status.state == PD_ST_FINISHED);

    // finish_hold_min is 2: the hold runs until 20 s + 120 s = 140 s.
    run_step(139999999);
    CHECK(g_out.status.finish_hold && g_out.status.state == PD_ST_FINISHED);
    run_step(140000000);
    CHECK(!g_out.status.finish_hold && g_out.status.state == PD_ST_IDLE);
    // It does not start again while the phase stays finished.
    run_step(150000000);
    CHECK(!g_out.status.finish_hold);
}

static void test_finished_hold_new_job(void) {
    prec_reset();
    start_hold();

    // A new job generation ends the hold long before its deadline, even with the phase still finished.
    g_snap.job_gen = 2;
    run_step(30000000);
    CHECK(!g_out.status.finish_hold && g_out.status.state == PD_ST_IDLE);
}

// Contract: docs/API.md light.finish_until_next: the finished light holds past the longest timed hold until the next
// job, whatever the minutes say, and a running hold follows a settings change measured from its start. A settings
// change alone never starts a hold. Defect: a hold that still expires, one that keeps the deadline of its start, or one
// that appears after the fact. No stronger test: test_finished_hold keeps the settings fixed.
static void test_hold_until_next(void) {
    prec_reset();
    g_cfg.light.finish_hold_min = 0;
    g_cfg.light.finish_until_next = true;
    start_hold();
    run_step(20000000 + 241LL * 60000000); // One minute past the longest timed hold.
    CHECK(g_out.status.finish_hold && g_out.status.state == PD_ST_FINISHED);
    g_snap.phase = PD_PHASE_PREPARING;
    g_snap.job_gen = 2;
    run_step(20000000 + 242LL * 60000000);
    CHECK(!g_out.status.finish_hold);

    // Timed to unlimited cancels the deadline; back to timed counts from the start of the hold.
    prec_reset();
    start_hold();
    g_cfg.light.finish_until_next = true;
    run_step(140000000);
    CHECK(g_out.status.finish_hold);
    g_cfg.light.finish_until_next = false;
    g_cfg.light.finish_hold_min = 3;
    run_step(199999999);
    CHECK(g_out.status.finish_hold);
    run_step(200000000);
    CHECK(!g_out.status.finish_hold);

    // Zero minutes ends a running hold at once, and turning the option on later starts none.
    prec_reset();
    start_hold();
    g_cfg.light.finish_hold_min = 0;
    run_step(21000000);
    CHECK(!g_out.status.finish_hold);
    g_cfg.light.finish_until_next = true;
    run_step(22000000);
    CHECK(!g_out.status.finish_hold);

    // A live error and leaving printer mode still end an unlimited hold.
    prec_reset();
    g_cfg.light.finish_until_next = true;
    start_hold();
    g_snap.error = true;
    run_step(30000000);
    CHECK(!g_out.status.finish_hold);
    prec_reset();
    g_cfg.light.finish_until_next = true;
    start_hold();
    g_cfg.light.mode = PD_MODE_MANUAL;
    run_step(30000000);
    CHECK(!g_out.status.finish_hold);
}

static void test_standby(void) {
    prec_reset();
    g_cfg.light.standby_min = 1;

    // standby_min is 1: an idle light sleeps 60 s after the last wake at 0.
    run_step(59999999);
    CHECK(!g_out.status.standby);
    run_step(60000000);
    CHECK(g_out.status.standby && g_out.plan.kind == PD_PLAN_BLACK);
    run_step(60500000);
    CHECK(g_out.status.standby && g_out.plan.kind == PD_PLAN_BLACK);

    // A new job generation wakes the light, with the printer still idle.
    g_snap.job_gen = 2;
    run_step(70000000);
    CHECK(!g_out.status.standby);
    // Standby returns 60 s after that wake.
    run_step(129999999);
    CHECK(!g_out.status.standby);
    run_step(130000000);
    CHECK(g_out.status.standby);
}

// ---------------------------------------------------------------------------------------------
// Crossfade source: only a plan, profile, music, brightness, or reverse change fades.
// ---------------------------------------------------------------------------------------------

static void test_crossfade_source(void) {
    // Contract: only a plan, profile, music, brightness, or reverse change starts or cuts a fade.
    // Defect: the old settings-version compare faded the strip on any settings write, including a
    // logo, hostname, or inactive-profile edit. No output test covers it: the shell only applies the
    // fade decision, so the decision itself is tested here against the model.
    // A first step cuts from the empty previous plan.
    {
        pd_light_model_t fresh;
        pd_light_inputs_t in;
        pd_light_out_t o;

        pd_light_model_init(&fresh);
        memset(&in, 0, sizeof(in));
        prec_reset();
        in.cfg = &g_cfg;
        in.snap = &g_snap;
        in.cmd = g_cmd;
        in.activity_us = g_activity_us;
        in.stream_count = g_stream_count;
        pd_light_step(&fresh, &in, k_now, &o);
        CHECK(o.fade == PD_FADE_CUT);
    }
    prec_reset();
    run_step(2000000); // The steady plan after the boot check, the previous frame of the next step.
    // Live idle printer: the profile plan. An identical frame keeps the plan without a fade.
    run_step(k_now);
    CHECK(g_out.fade == PD_FADE_KEEP);

    // A logo color edit does not fade the main strip.
    g_cfg.light.logo.color = (pd_rgb_t){ 0, 0, 0 };
    run_step(k_now + 2000000);
    CHECK(g_out.fade == PD_FADE_KEEP);

    // An HA hostname edit does not fade the main strip.
    strcpy(g_cfg.ha_host, "printer.local");
    run_step(k_now + 3000000);
    CHECK(g_out.fade == PD_FADE_KEEP);

    // An inactive state profile edit does not fade the main strip.
    g_cfg.light.state[PD_ST_PRINTING].color = (pd_rgb_t){ 1, 2, 3 };
    run_step(k_now + 4000000);
    CHECK(g_out.fade == PD_FADE_KEEP);

    // An active profile color edit starts a crossfade.
    g_cfg.light.state[PD_ST_IDLE].color = (pd_rgb_t){ 1, 2, 3 };
    run_step(k_now + 5000000);
    CHECK(g_out.fade == PD_FADE_START);

    // A master brightness edit starts a crossfade too.
    run_step(k_now + 6000000);
    CHECK(g_out.fade == PD_FADE_KEEP);
    g_cfg.light.brightness = 50;
    run_step(k_now + 7000000);
    CHECK(g_out.fade == PD_FADE_START);
}

// ---------------------------------------------------------------------------------------------
// Stale progress: a preview on a dead link reports -1.
// ---------------------------------------------------------------------------------------------

static void test_stale_progress(void) {
    // Contract: the reported progress is the eased value on a live link and -1 otherwise.
    // Defect: a preview on a dead link showed the retained progress of a printer that no longer
    // describes the job. No shell test covers it: the shell only forwards out.progress.
    prec_reset();
    g_snap.link = PD_LINK_OFFLINE;
    g_snap.progress = 50;
    g_cmd.preview = true;
    g_cmd.preview_state = PD_ST_PRINTING;
    g_cmd.preview_until_us = k_now + 60000000;
    run_step(k_now);
    CHECK(g_out.progress == -1);

    // The same preview on a live link reports the eased value.
    prec_reset();
    g_snap.progress = 50;
    g_cmd.preview = true;
    g_cmd.preview_state = PD_ST_PRINTING;
    g_cmd.preview_until_us = k_now + 60000000;
    run_step(k_now);
    CHECK(g_out.progress == 50);
}

// ---------------------------------------------------------------------------------------------
// Audio demand follows the music plan.
// ---------------------------------------------------------------------------------------------

static void test_audio_demand(void) {
    // Contract: the microphone runs exactly while the plan shows music.
    // Defect: the old settings poll kept capture on during a print with idle music, and stopped it
    // only on OTA or power loss. No audio test covers it: the demand is a pure function of the plan.
    // Idle music on, live link, printing: the printer profiles show, so no capture.
    prec_reset();
    g_cfg.light.idle_music = true;
    g_snap.phase = PD_PHASE_PRINTING;
    run_step(k_now);
    CHECK(g_out.plan.kind == PD_PLAN_PROFILE && g_out.want_audio == false);

    // Idle music on, live link, idle: the music render shows, so capture runs.
    prec_reset();
    g_cfg.light.idle_music = true;
    run_step(k_now);
    CHECK(g_out.plan.kind == PD_PLAN_MUSIC && g_out.want_audio == true);

    // Music mode always wants capture.
    prec_reset();
    g_cfg.light.mode = PD_MODE_MUSIC;
    g_cfg.printer.source = PD_SRC_NONE;
    run_step(k_now);
    CHECK(g_out.plan.kind == PD_PLAN_MUSIC && g_out.want_audio == true);

    // Power off never wants capture.
    prec_reset();
    g_cfg.light.power = false;
    run_step(k_now);
    CHECK(g_out.plan.kind == PD_PLAN_BLACK && g_out.want_audio == false);

    // OTA never wants capture: the OTA plan is not music.
    prec_reset();
    g_cmd.ota = true;
    run_step(k_now);
    CHECK(g_out.plan.kind == PD_PLAN_OTA && g_out.want_audio == false);
}

// Changing effects must discard dormant flow pixels and sparks, but tuning the current effect
// must keep its history. Only the policy sees both the previous and current music selection.
static void test_music_history(void) {
    prec_reset();
    g_cfg.light.mode = PD_MODE_MUSIC;
    g_cfg.light.music.fx = PD_MFX_FLOW;
    run_step(k_now);
    CHECK(g_out.music_reset);
    g_cfg.light.music.speed++;
    g_cfg.light.music.color.r++;
    run_step(k_now + 33000);
    CHECK(!g_out.music_reset);
    g_cfg.light.music.fx = PD_MFX_PULSE;
    run_step(k_now + 66000);
    CHECK(g_out.music_reset);
    g_cfg.light.music.fx = PD_MFX_FLOW;
    run_step(k_now + 3000000);
    CHECK(g_out.music_reset);
}

// ---------------------------------------------------------------------------------------------
// Status coherence: the status follows the same command snapshot as the plan.
// ---------------------------------------------------------------------------------------------

static void test_status_coherence(void) {
    // Contract: the status follows the same command snapshot as the plan.
    // Defect: the old preview entry wrote the status directly, so a command change and the status
    // could disagree for a frame (for example standby reported while a preview showed). No shell
    // test covers it: the render task only publishes what the policy outputs.
    // Standby active: 1 min standby, last activity 60 s ago, live idle.
    prec_reset();
    g_cfg.light.standby_min = 1;
    g_activity_us = k_now - 60000000;
    run_step(k_now);
    CHECK(g_out.status.standby && g_out.plan.kind == PD_PLAN_BLACK);

    // A preview on the same model wakes the light and reports the preview state.
    g_cmd.preview = true;
    g_cmd.preview_state = PD_ST_PRINTING;
    g_cmd.preview_until_us = k_now + 60000000;
    run_step(k_now + 1000000);
    CHECK(!g_out.status.standby && g_out.status.preview &&
          g_out.status.state == PD_ST_PRINTING && g_out.status.state == g_cmd.preview_state);
    CHECK(g_out.plan.state == PD_ST_PRINTING);
}

// Only the policy can keep the renderer selected through readiness or restart a finish sweep by mistake.
static void test_theme_states(void) {
    prec_reset();
    g_snap.phase = PD_PHASE_PREPARING;
    g_snap.bed = 59;
    g_snap.bed_target = 60;
    run_step(k_now);
    CHECK(g_out.plan.state == PD_ST_PREPARING);
    g_cfg.light.state[PD_ST_HEATING].fx = PD_FX_DUAL_HEAT;
    run_step(k_now + 1);
    CHECK(g_out.plan.state == PD_ST_HEATING);
    g_snap.bed = 60;
    g_snap.nozzle = g_snap.nozzle_target = 220;
    run_step(k_now + 2);
    CHECK(g_out.plan.state == PD_ST_HEATING);
    g_snap.bed_target = 0;
    g_snap.nozzle = NAN;
    run_step(k_now + 3);
    CHECK(g_out.plan.state == PD_ST_PREPARING);
    prec_reset();
    start_hold();
    CHECK(g_out.plan.elapsed_ms == 0);
    g_cfg.light.brightness--;
    run_step(21500000);
    CHECK(g_out.plan.elapsed_ms == 1500);
}

int main(void) {
    test_theme_states();
    test_precedence_pairs();
    printf("ok   precedence pairs (%d checks)\n", g_checks);
    test_precedence_extra();
    printf("ok   precedence extra (%d checks)\n", g_checks);
    test_boot_check_duration();
    printf("ok   boot check duration (%d checks)\n", g_checks);
    test_finished_hold();
    printf("ok   finished hold (%d checks)\n", g_checks);
    test_finished_hold_new_job();
    printf("ok   finished hold new job (%d checks)\n", g_checks);
    test_hold_until_next();
    printf("ok   hold until next (%d checks)\n", g_checks);
    test_standby();
    printf("ok   standby (%d checks)\n", g_checks);
    test_crossfade_source();
    printf("ok   crossfade source (%d checks)\n", g_checks);
    test_stale_progress();
    printf("ok   stale progress (%d checks)\n", g_checks);
    test_audio_demand();
    test_music_history();
    printf("ok   audio demand (%d checks)\n", g_checks);
    test_status_coherence();
    printf("ok   status coherence (%d checks)\n", g_checks);
    if (g_failures) {
        printf("%d light logic check(s) failed\n", g_failures);
        return 1;
    }
    printf("all light logic tests passed\n");
    return 0;
}
