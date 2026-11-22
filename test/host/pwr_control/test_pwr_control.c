/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for pwr_control_logic.c: relay/USB1/follow, no spontaneous auto-off, countdown start/restart/cancel/
 * zero, pause-reason combinations, safe mode and init failure, every relay_boot mode against every record state,
 * the command queue (depth 8), deadlines (exactly 400 ms), waiter limit (500 ms), completion-slot lifetime and
 * reuse, source labels, the OTA gate, and the snapshot. No physical button or Touch is exercised: BUTTON and
 * TOUCH are logical source labels only.
 *
 * Contract: the relay and USB1 state, the countdown and its pause reasons, the boot policy, and the command queue
 * follow products/pwr/API.md and the phase3 contract, including the 400 ms command deadline and the 500 ms waiter
 * limit.
 * Defect that makes these tests fail: a relay that switches without a command, a countdown that drifts, restarts, or
 * resumes while a pause reason holds, a boot mode that ignores the stored record or a lockout, a queue that loses,
 * duplicates, or misorders a command, a result delivered to the wrong waiter slot, or an OTA gate that lets an
 * output command through.
 * Why no stronger test covers it: the owner task, the GPIO writes, the TLS/HTTP callers, and the physical button need
 * ESP-IDF or a device. This pure unit is the whole decision layer that the host can run, so it is the deepest
 * reachable oracle. */
#include <string.h>

#include "pwr_sim.h"

/* Boots a ready simulator with relay_boot=off and a missing record set. */
static void fresh(sim_t *s)
{
    sim_new(s);
    s->cfg.relay_boot = PWR_BOOT_OFF;
    sim_boot(s, false, false);
}

/* ---------------------------------------------------------------- relay, USB1, follow */

static void test_relay_usb_follow(void)
{
    sim_t s;
    pwr_result_t r;
    fresh(&s);
    CHECK(!s.gpio_relay && !s.gpio_usb);
    r = sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    CHECK(r.status == 200 && s.gpio_relay && !s.gpio_usb);                  /* USB1 is independent without follow. */
    r = sim_cmd(&s, PWR_CMD_USB1_SET, PWR_SRC_WEB, true, 0);
    CHECK(r.status == 200 && s.gpio_usb && s.gpio_relay);
    r = sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0);
    CHECK(r.status == 200 && !s.gpio_relay && s.gpio_usb);                  /* Relay off leaves USB1 alone. */
    r = sim_cmd(&s, PWR_CMD_USB1_SET, PWR_SRC_WEB, false, 0);
    CHECK(r.status == 200 && !s.gpio_usb);
    /* Repeated identical commands are completed and change nothing. */
    r = sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0);
    CHECK(r.status == 200 && !s.last_fx.relay_apply && s.relay_off_events == 1);
}

static void test_follow_mode(void)
{
    sim_t s;
    pwr_result_t r;
    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    sim_cmd(&s, PWR_CMD_USB1_SET, PWR_SRC_WEB, false, 0);
    r = sim_cmd(&s, PWR_CMD_FOLLOW_SET, PWR_SRC_WEB, true, 0);
    CHECK(r.status == 200 && s.last_fx.settings_apply && s.last_fx.settings.usb1_follow);
    CHECK(s.gpio_usb && s.l.usb1);                                          /* Follow syncs USB1 to the relay now. */
    r = sim_cmd(&s, PWR_CMD_USB1_SET, PWR_SRC_WEB, false, 0);
    CHECK(r.status == 409 && r.reason == PWR_REASON_FOLLOW && s.gpio_usb);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0);
    CHECK(!s.gpio_usb);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_HA, true, 0);
    CHECK(s.gpio_usb);
    r = sim_cmd(&s, PWR_CMD_FOLLOW_SET, PWR_SRC_WEB, false, 0);
    CHECK(r.status == 200 && !s.l.settings.usb1_follow);
    r = sim_cmd(&s, PWR_CMD_USB1_SET, PWR_SRC_WEB, false, 0);
    CHECK(r.status == 200 && !s.gpio_usb && s.gpio_relay);
    /* A settings record changed from outside (POST /api/settings) re-syncs USB1 through apply_settings. */
    {
        pwr_settings_t c = s.l.settings;
        pwr_effects_t fx;
        c.usb1_follow = true;
        pwr_logic_apply_settings(&s.l, &c, s.now, &fx);
        CHECK(fx.usb1_apply && fx.usb1_on && s.l.usb1);
    }
}

static void test_auto_off_is_stored_only_no_spontaneous_countdown(void)
{
    sim_t s;
    pwr_result_t r;
    pwr_effects_t fx;
    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    r = sim_cmd(&s, PWR_CMD_AUTO_OFF_SET, PWR_SRC_HA, true, 0);
    CHECK(r.status == 200 && s.l.settings.auto_off && s.last_fx.settings_apply);
    for (int i = 0; i < 5000; i++) {
        s.now += US(1);
        pwr_logic_tick(&s.l, s.now, &fx);
        CHECK(!fx.relay_apply && !fx.usb1_apply && !fx.persist_relay);
    }
    CHECK(s.l.relay && s.l.cd == PWR_CD_IDLE);
    /* Auto-off off again. */
    r = sim_cmd(&s, PWR_CMD_AUTO_OFF_SET, PWR_SRC_HA, false, 0);
    CHECK(r.status == 200 && !s.l.settings.auto_off);
}

/* ---------------------------------------------------------------- countdown */

static void test_countdown_start_restart_cancel(void)
{
    sim_t s;
    pwr_result_t r;
    pwr_snapshot_t snap;
    fresh(&s);
    r = sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 60);
    CHECK(r.status == 409 && r.reason == PWR_REASON_RELAY_OFF && s.l.cd == PWR_CD_IDLE);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    r = sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 100);
    CHECK(r.status == 200 && s.l.cd == PWR_CD_RUNNING);
    s.now += US(30);
    CHECK(pwr_logic_countdown_left_us(&s.l, s.now) == US(70));
    r = sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_HA, false, 100);      /* Restart. */
    CHECK(r.status == 200 && pwr_logic_countdown_left_us(&s.l, s.now) == US(100) && s.l.cd_source == PWR_SRC_HA);
    s.now += US(0.4);
    pwr_snapshot_build(&s.l, &s.p, &s.ps, &s.e, &s.mv, s.now, &snap);
    CHECK(snap.countdown == PWR_CD_RUNNING && snap.countdown_left_valid && snap.countdown_left_s == 100); /* Rounded up. */
    r = sim_cmd(&s, PWR_CMD_COUNTDOWN_CANCEL, PWR_SRC_WEB, false, 0);
    CHECK(r.status == 200 && s.l.cd == PWR_CD_IDLE && s.gpio_relay);       /* Cancel keeps the relay. */
    r = sim_cmd(&s, PWR_CMD_COUNTDOWN_CANCEL, PWR_SRC_WEB, false, 0);
    CHECK(r.status == 200);                                                /* Cancel while idle is a no-op. */
    pwr_snapshot_build(&s.l, &s.p, &s.ps, &s.e, &s.mv, s.now, &snap);
    CHECK(snap.countdown == PWR_CD_IDLE && !snap.countdown_left_valid && snap.countdown_left_s == 0);
    /* Bounds. */
    CHECK(sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 0).status == 400);
    CHECK(sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 86401).status == 400);
    CHECK(sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 1).status == 200);
    CHECK(sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 86400).status == 200);
    CHECK(pwr_logic_countdown_left_us(&s.l, s.now) == US(86400));
    /* Relay off cancels it. */
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0);
    CHECK(s.l.cd == PWR_CD_IDLE);
}

static void test_countdown_zero_and_time_base(void)
{
    sim_t s;
    pwr_effects_t fx;
    int64_t t0;
    fresh(&s);
    s.cfg.usb1_follow = true;
    sim_boot(&s, false, false);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    CHECK(s.gpio_usb);
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_HA, false, 10);
    t0 = s.now;
    /* Many ticks at one timestamp do not advance the countdown: time, not loop count. */
    for (int i = 0; i < 1000; i++) {
        pwr_logic_tick(&s.l, t0 + US(4), &fx);
    }
    CHECK(pwr_logic_countdown_left_us(&s.l, t0 + US(4)) == US(6) && s.l.relay);
    pwr_logic_tick(&s.l, t0 + US(10) - 1, &fx);
    CHECK(!fx.relay_apply && s.l.relay && s.l.cd == PWR_CD_RUNNING);
    pwr_logic_tick(&s.l, t0 + US(10), &fx);                                 /* Exactly at zero. */
    CHECK(fx.relay_apply && !fx.relay_on && fx.usb1_apply && !fx.usb1_on && fx.persist_relay);
    CHECK(fx.log == PWR_LOG_COUNTDOWN && fx.log_source == PWR_SRC_AUTO);
    CHECK(!s.l.relay && s.l.cd == PWR_CD_IDLE);
    pwr_logic_tick(&s.l, t0 + US(11), &fx);
    CHECK(!fx.relay_apply);
    /* A huge scheduler stall expires once and does not switch the relay on or repeat. */
    sim_boot(&s, false, false);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 5);
    t0 = s.now;
    pwr_logic_tick(&s.l, t0 + US(86400), &fx);
    CHECK(fx.relay_apply && !fx.relay_on && !s.l.relay);
    pwr_logic_tick(&s.l, t0 + US(86401), &fx);
    CHECK(!fx.relay_apply);
}

static void test_pause_reason_combinations(void)
{
    sim_t s;
    pwr_effects_t fx;
    int64_t t0;
    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 100);
    t0 = s.now;
    /* Only running time reduces the remaining duration. */
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, true, t0 + US(30));
    CHECK(s.l.cd == PWR_CD_PAUSED && s.l.ota);
    CHECK(pwr_logic_countdown_left_us(&s.l, t0 + US(30)) == US(70));
    CHECK(pwr_logic_countdown_left_us(&s.l, t0 + US(5000)) == US(70));       /* Paused: frozen. */
    pwr_logic_tick(&s.l, t0 + US(5000), &fx);
    CHECK(!fx.relay_apply && s.l.relay);                                     /* A paused countdown never switches the relay. */
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, false, t0 + US(5000));
    CHECK(s.l.cd == PWR_CD_RUNNING && !s.l.ota);
    CHECK(pwr_logic_countdown_left_us(&s.l, t0 + US(5020)) == US(50));
    /* A HA-owned countdown ignores the Touch reasons (touch link loss does not stop it). */
    pwr_logic_pause(&s.l, PWR_PAUSE_TOUCH_LOST, true, t0 + US(5020));
    pwr_logic_pause(&s.l, PWR_PAUSE_TOUCH_CMD, true, t0 + US(5020));
    CHECK(s.l.cd == PWR_CD_RUNNING && pwr_logic_effective_pause(&s.l) == 0);
    pwr_logic_pause(&s.l, PWR_PAUSE_TOUCH_LOST | PWR_PAUSE_TOUCH_CMD, false, t0 + US(5020));
    /* A Touch-owned countdown pauses on every reason, and every reason must clear. */
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_TOUCH, false, 100);
    t0 = s.now;
    pwr_logic_pause(&s.l, PWR_PAUSE_TOUCH_LOST, true, t0 + US(10));
    CHECK(s.l.cd == PWR_CD_PAUSED);
    pwr_logic_pause(&s.l, PWR_PAUSE_TOUCH_CMD, true, t0 + US(20));
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, true, t0 + US(30));
    CHECK(s.l.cd == PWR_CD_PAUSED && pwr_logic_effective_pause(&s.l) == (PWR_PAUSE_TOUCH_LOST | PWR_PAUSE_TOUCH_CMD | PWR_PAUSE_OTA));
    CHECK(pwr_logic_countdown_left_us(&s.l, t0 + US(500)) == US(90));        /* Ran only 10 s. */
    pwr_logic_pause(&s.l, PWR_PAUSE_TOUCH_LOST, false, t0 + US(40));         /* Reconnect clears touch_lost, not ota. */
    CHECK(s.l.cd == PWR_CD_PAUSED && s.l.ota);
    pwr_logic_pause(&s.l, PWR_PAUSE_TOUCH_CMD, false, t0 + US(50));
    CHECK(s.l.cd == PWR_CD_PAUSED);                                          /* Still held by ota. */
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, false, t0 + US(60));
    CHECK(s.l.cd == PWR_CD_RUNNING);
    CHECK(pwr_logic_countdown_left_us(&s.l, t0 + US(70)) == US(80));         /* 10 s before + 10 s after the pauses. */
    /* ota set twice and cleared once opens the gate. */
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, true, t0 + US(70));
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, true, t0 + US(71));
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, false, t0 + US(72));
    CHECK(!s.l.ota && s.l.cd == PWR_CD_RUNNING);
    /* Reasons set before a Touch countdown starts apply to it at once. */
    pwr_logic_pause(&s.l, PWR_PAUSE_TOUCH_CMD, true, t0 + US(80));
    s.now = t0 + US(80);
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_TOUCH, false, 30);
    CHECK(s.l.cd == PWR_CD_PAUSED && pwr_logic_countdown_left_us(&s.l, s.now + US(100)) == US(30));
    pwr_logic_pause(&s.l, PWR_PAUSE_TOUCH_CMD, false, s.now + US(100));
    CHECK(s.l.cd == PWR_CD_RUNNING);
}

static void test_ota_pause_reaches_zero_only_after_resume(void)
{
    sim_t s;
    pwr_effects_t fx;
    int64_t t0;
    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 10);
    t0 = s.now;
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, true, t0 + US(9));
    pwr_logic_tick(&s.l, t0 + US(1000), &fx);
    CHECK(s.l.relay && !fx.relay_apply);
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, false, t0 + US(1000));
    pwr_logic_tick(&s.l, t0 + US(1000.5), &fx);
    CHECK(s.l.relay);
    pwr_logic_tick(&s.l, t0 + US(1001), &fx);
    CHECK(!s.l.relay && fx.relay_apply);
}

/* ---------------------------------------------------------------- OTA gate */

static void test_ota_blocks_output_commands(void)
{
    sim_t s;
    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 50);
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, true, s.now);
    {
        pwr_result_t r;
        r = sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0); CHECK(r.status == 409 && r.reason == PWR_REASON_OTA);
        r = sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_HA, true, 0); CHECK(r.status == 409 && r.reason == PWR_REASON_OTA);
        r = sim_cmd(&s, PWR_CMD_USB1_SET, PWR_SRC_WEB, true, 0); CHECK(r.status == 409 && r.reason == PWR_REASON_OTA);
        r = sim_cmd(&s, PWR_CMD_FOLLOW_SET, PWR_SRC_WEB, true, 0); CHECK(r.status == 409 && r.reason == PWR_REASON_OTA);
        r = sim_cmd(&s, PWR_CMD_AUTO_OFF_SET, PWR_SRC_WEB, true, 0); CHECK(r.status == 409 && r.reason == PWR_REASON_OTA);
        r = sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 5); CHECK(r.status == 409 && r.reason == PWR_REASON_OTA);
        r = sim_cmd(&s, PWR_CMD_COUNTDOWN_CANCEL, PWR_SRC_WEB, false, 0); CHECK(r.status == 409 && r.reason == PWR_REASON_OTA);
        r = sim_cmd(&s, PWR_CMD_ENERGY_RESET, PWR_SRC_WEB, false, 0); CHECK(r.status == 409 && r.reason == PWR_REASON_OTA);
        CHECK(!s.last_fx.energy_reset && s.l.relay && !s.l.settings.usb1_follow && !s.l.settings.auto_off);
        r = sim_cmd(&s, PWR_CMD_PROFILE_RESET, PWR_SRC_WEB, false, 0); CHECK(r.status == 200 && s.last_fx.profile_reset);
    }
    CHECK(s.l.cd == PWR_CD_PAUSED);
    /* After the gate opens the same commands work. */
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, false, s.now);
    CHECK(sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0).status == 200);
}

/* ---------------------------------------------------------------- boot */

static void test_all_relay_boot_modes_against_all_records(void)
{
    static const pwr_rec_state_t last_states[] = {PWR_REC_MISSING, PWR_REC_OK, PWR_REC_OK, PWR_REC_ERROR};
    static const bool last_vals[] = {false, false, true, false};
    static const pwr_rec_state_t trip_states[] = {PWR_REC_MISSING, PWR_REC_OK, PWR_REC_ERROR};
    int cases = 0;
    for (int mode = 0; mode < 3; mode++) {
        for (int li = 0; li < 4; li++) {
            for (int ti = 0; ti < 3; ti++) {
                sim_t s;
                bool lockout = trip_states[ti] != PWR_REC_MISSING;
                bool want;
                sim_new(&s);
                s.cfg.relay_boot = (pwr_relay_boot_t)mode;
                s.nvs.relay_present = last_states[li] == PWR_REC_OK;
                s.nvs.relay_error = last_states[li] == PWR_REC_ERROR;
                s.nvs.relay_val = last_vals[li];
                if (trip_states[ti] == PWR_REC_OK) {
                    pwr_trip_record_t r = {.generation = 4, .check = PWR_CHECK_P1, .unit = PWR_UNIT_W, .value_milli = 900000, .uptime_s = 12};
                    pwr_trip_encode(&r, s.nvs.trip_blob);
                    s.nvs.trip_len = PWR_TRIP_BLOB_LEN;
                    s.nvs.trip_present = true;
                } else if (trip_states[ti] == PWR_REC_ERROR) {
                    s.nvs.trip_present = true;
                    s.nvs.trip_error = true;
                }
                sim_boot(&s, false, false);
                want = !lockout && (mode == PWR_BOOT_ON || (mode == PWR_BOOT_LAST && last_states[li] == PWR_REC_OK && last_vals[li]));
                CHECK(s.gpio_relay == want);
                CHECK(s.l.relay == want);
                CHECK(s.l.lockout == lockout);
                CHECK(!s.l.boot_effects.persist_relay && !s.l.boot_effects.persist_trip_set && !s.l.boot_effects.persist_trip_clear);
                CHECK(s.l.boot_effects.relay_apply && s.l.boot_effects.relay_on == want);
                if (trip_states[ti] == PWR_REC_OK) {
                    CHECK(s.l.trip_known && s.l.trip.check == PWR_CHECK_P1 && s.l.trip_generation == 4 && s.hub.trip_generation == 4);
                }
                if (trip_states[ti] == PWR_REC_ERROR) {
                    CHECK(!s.l.trip_known && s.l.trip.check == PWR_CHECK_P4 && s.l.trip_generation == 1);
                }
                cases++;
            }
        }
    }
    CHECK(cases == 36);
}

static void test_boot_usb_follows_when_enabled(void)
{
    sim_t s;
    sim_new(&s);
    s.cfg.relay_boot = PWR_BOOT_ON;
    s.cfg.usb1_follow = true;
    sim_boot(&s, false, false);
    CHECK(s.gpio_relay && s.gpio_usb);
    s.cfg.usb1_follow = false;
    sim_boot(&s, false, false);
    CHECK(s.gpio_relay && !s.gpio_usb);
}

static void test_safe_mode_and_init_failure(void)
{
    for (int variant = 0; variant < 2; variant++) {
        sim_t s;
        pwr_effects_t fx;
        pwr_result_t r;
        sim_new(&s);
        s.cfg.relay_boot = PWR_BOOT_ON;
        s.cfg.usb1_follow = true;
        sim_boot(&s, variant == 0, variant == 1);
        CHECK(!s.l.ready && !s.l.boot_effects.relay_apply && !s.l.boot_effects.usb1_apply && !s.gpio_relay);
        r = sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
        CHECK(r.status == 503 && r.reason == PWR_REASON_NOT_READY && !s.last_fx.relay_apply);
        r = sim_cmd(&s, PWR_CMD_USB1_SET, PWR_SRC_HA, true, 0);
        CHECK(r.status == 503 && r.reason == PWR_REASON_NOT_READY);
        pwr_logic_emergency_request(&s.l);
        pwr_logic_tick(&s.l, s.now, &fx);
        CHECK(!fx.relay_apply && !s.l.lockout);              /* No owner runs: nothing is latched or written. */
        {
            pwr_snapshot_t snap;
            pwr_snapshot_build(&s.l, &s.p, &s.ps, &s.e, &s.mv, s.now, &snap);
            CHECK(!snap.ready && !snap.relay);
        }
    }
}

/* ---------------------------------------------------------------- command queue and deadlines */

static void test_queue_depth_8(void)
{
    pwr_hub_t h;
    pwr_result_t rej;
    pwr_command_t c;
    pwr_hub_init(&h);
    for (int i = 0; i < PWR_QUEUE_DEPTH; i++) {
        CHECK(pwr_hub_submit(&h, PWR_CMD_USB1_SET, PWR_SRC_WEB, true, 0, US(10), PWR_SLOT_NONE, 0, &rej));
    }
    CHECK(h.q_count == 8);
    CHECK(!pwr_hub_submit(&h, PWR_CMD_USB1_SET, PWR_SRC_WEB, true, 0, US(10), PWR_SLOT_NONE, 0, &rej));
    CHECK(rej.status == 503 && rej.reason == PWR_REASON_BUSY && h.q_count == 8);
    for (int i = 1; i <= 8; i++) {
        CHECK(pwr_hub_next(&h, US(10.1), &c) && c.admission_sequence == (uint64_t)i); /* FIFO. */
    }
    CHECK(!pwr_hub_next(&h, US(10.1), &c));
    CHECK(pwr_hub_submit(&h, PWR_CMD_USB1_SET, PWR_SRC_WEB, true, 0, US(11), PWR_SLOT_NONE, 0, &rej));
    CHECK(pwr_hub_next(&h, US(11), &c) && c.admission_sequence == 9);
    /* Ring wrap-around keeps the order. */
    for (int round = 0; round < 5; round++) {
        for (int i = 0; i < 6; i++) CHECK(pwr_hub_submit(&h, PWR_CMD_USB1_SET, PWR_SRC_WEB, true, 0, US(20), PWR_SLOT_NONE, 0, &rej));
        uint64_t prev = 0;
        for (int i = 0; i < 6; i++) { CHECK(pwr_hub_next(&h, US(20), &c) && c.admission_sequence > prev); prev = c.admission_sequence; }
    }
}

static void test_slots_full_returns_busy_and_releases(void)
{
    pwr_hub_t h;
    pwr_result_t rej;
    uint16_t slot[PWR_SLOT_COUNT + 1];
    uint32_t gen[PWR_SLOT_COUNT + 1];
    int n = 0;
    pwr_hub_init(&h);
    while (n < PWR_SLOT_COUNT + 1 && pwr_hub_reserve(&h, &slot[n], &gen[n])) n++;
    CHECK(n == PWR_SLOT_COUNT && n == 10);                      /* 8 queued + 1 executing + 1 producer reservation. */
    CHECK(pwr_hub_slots_used(&h) == 10);
    for (int i = 0; i < 8; i++) CHECK(pwr_hub_submit(&h, PWR_CMD_USB1_SET, PWR_SRC_WEB, true, 0, US(1), slot[i], gen[i], &rej));
    CHECK(!pwr_hub_submit(&h, PWR_CMD_USB1_SET, PWR_SRC_WEB, true, 0, US(1), slot[8], gen[8], &rej));
    CHECK(rej.status == 503 && rej.reason == PWR_REASON_BUSY);
    CHECK(pwr_hub_slots_used(&h) == 9);                         /* The failed submit released its reservation. */
    pwr_hub_release(&h, slot[9], gen[9]);
    CHECK(pwr_hub_slots_used(&h) == 8);
    /* A submit with a stale ticket is refused. */
    CHECK(!pwr_hub_submit(&h, PWR_CMD_USB1_SET, PWR_SRC_WEB, true, 0, US(1), slot[9], gen[9], &rej) && rej.status == 503);
}

static void test_deadline_exactly_400ms(void)
{
    pwr_hub_t h;
    pwr_result_t rej, res;
    pwr_command_t c;
    uint16_t sa, sb;
    uint32_t ga, gb;
    pwr_hub_init(&h);
    CHECK(pwr_hub_reserve(&h, &sa, &ga) && pwr_hub_reserve(&h, &sb, &gb));
    CHECK(pwr_hub_submit(&h, PWR_CMD_USB1_SET, PWR_SRC_WEB, true, 0, US(100), sa, ga, &rej));
    CHECK(pwr_hub_submit(&h, PWR_CMD_USB1_SET, PWR_SRC_WEB, true, 0, US(100), sb, gb, &rej));
    CHECK(h.q[h.q_head].deadline_us == US(100) + 400000);
    /* One microsecond before the deadline the command starts. */
    CHECK(pwr_hub_next(&h, US(100) + 399999, &c) && c.completion_slot_id == sa);
    pwr_hub_finish(&h, &c, pwr_result_make(200, PWR_REASON_OK));
    CHECK(pwr_hub_wait(&h, sa, ga, US(100), US(100.4), &res) == PWR_WAIT_DONE && res.status == 200);
    /* At exactly the deadline the second command is discarded with 503 and never handed out. */
    CHECK(!pwr_hub_next(&h, US(100) + 400000, &c));
    CHECK(pwr_hub_wait(&h, sb, gb, US(100), US(100.4), &res) == PWR_WAIT_DONE);
    CHECK(res.status == 503 && res.reason == PWR_REASON_EXPIRED);
    CHECK(pwr_hub_slots_used(&h) == 0);
}

static void test_expired_command_has_no_effects(void)
{
    sim_t s;
    pwr_command_t c;
    pwr_effects_t fx;
    pwr_result_t rej, r;
    fresh(&s);
    CHECK(pwr_hub_submit(&s.hub, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0, s.now, PWR_SLOT_NONE, 0, &rej));
    s.now += 400000;
    CHECK(!pwr_hub_next(&s.hub, s.now, &c));                  /* Discarded by the queue. */
    /* Belt and braces: the logic itself also refuses a command past its deadline. */
    memset(&c, 0, sizeof(c));
    c.kind = PWR_CMD_RELAY_SET; c.source = PWR_SRC_WEB; c.on = true;
    c.queued_at_us = s.now - 400000; c.deadline_us = s.now; c.completion_slot_id = PWR_SLOT_NONE;
    r = pwr_logic_command(&s.l, &c, s.now, &fx);
    CHECK(r.status == 503 && r.reason == PWR_REASON_EXPIRED);
    CHECK(!fx.relay_apply && !fx.usb1_apply && !fx.persist_relay && !fx.settings_apply && !fx.publish && !s.l.relay);
    c.deadline_us = s.now + 1;
    r = pwr_logic_command(&s.l, &c, s.now, &fx);
    CHECK(r.status == 200 && s.l.relay);
}

static void test_waiter_500ms_pending_and_slot_lifetime(void)
{
    pwr_hub_t h;
    pwr_result_t rej, res;
    pwr_command_t c;
    uint16_t s0;
    uint32_t g0;
    pwr_hub_init(&h);
    CHECK(pwr_hub_reserve(&h, &s0, &g0));
    CHECK(pwr_hub_submit(&h, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0, US(10), s0, g0, &rej));
    /* Started at 100 ms, still executing at 500 ms: the waiter leaves with 202. */
    CHECK(pwr_hub_next(&h, US(10.1), &c));
    CHECK(pwr_hub_wait(&h, s0, g0, US(10), US(10) + 499999, &res) == PWR_WAIT_PENDING);
    CHECK(pwr_hub_wait(&h, s0, g0, US(10), US(10.5), &res) == PWR_WAIT_TIMEOUT && res.status == 202 && res.reason == PWR_REASON_PENDING);
    CHECK(pwr_hub_slots_used(&h) == 1);                      /* The owner still references the storage. */
    /* Late completion (700 ms) reclaims the slot because no waiter remains. */
    pwr_hub_finish(&h, &c, pwr_result_make(200, PWR_REASON_OK));
    CHECK(pwr_hub_slots_used(&h) == 0);
}

static void test_waiter_timeout_before_start_is_expired(void)
{
    pwr_hub_t h;
    pwr_result_t rej, res;
    pwr_command_t c;
    uint16_t s0;
    uint32_t g0;
    pwr_hub_init(&h);
    CHECK(pwr_hub_reserve(&h, &s0, &g0));
    CHECK(pwr_hub_submit(&h, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0, US(10), s0, g0, &rej));
    CHECK(pwr_hub_wait(&h, s0, g0, US(10), US(10.5), &res) == PWR_WAIT_TIMEOUT && res.status == 503 && res.reason == PWR_REASON_EXPIRED);
    CHECK(pwr_hub_slots_used(&h) == 1);                      /* Still queued: the owner discards it later. */
    CHECK(!pwr_hub_next(&h, US(10.6), &c));
    CHECK(pwr_hub_slots_used(&h) == 0 && h.q_count == 0);
}

static void test_started_command_may_finish_late_waiter_gets_result(void)
{
    pwr_hub_t h;
    pwr_result_t rej, res;
    pwr_command_t c;
    uint16_t s0;
    uint32_t g0;
    pwr_hub_init(&h);
    CHECK(pwr_hub_reserve(&h, &s0, &g0));
    CHECK(pwr_hub_submit(&h, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0, US(10), s0, g0, &rej));
    CHECK(pwr_hub_next(&h, US(10) + 399999, &c));            /* Started 1 us before the deadline. */
    CHECK(pwr_hub_wait(&h, s0, g0, US(10), US(10) + 450000, &res) == PWR_WAIT_PENDING);
    pwr_hub_finish(&h, &c, pwr_result_make(200, PWR_REASON_OK));   /* Completes after the deadline, before 500 ms. */
    CHECK(pwr_hub_wait(&h, s0, g0, US(10), US(10) + 460000, &res) == PWR_WAIT_DONE && res.status == 200);
    CHECK(pwr_hub_slots_used(&h) == 0);
    /* A second poll of the released ticket is stale. */
    CHECK(pwr_hub_wait(&h, s0, g0, US(10), US(10.47), &res) == PWR_WAIT_STALE && res.status == 503);
}

static void test_slot_reuse_cannot_leak_results(void)
{
    pwr_hub_t h;
    pwr_result_t rej, res_old, res_new;
    pwr_command_t c1, c2;
    uint16_t s1, s2;
    uint32_t g1, g2;
    pwr_hub_init(&h);
    CHECK(pwr_hub_reserve(&h, &s1, &g1));
    CHECK(pwr_hub_submit(&h, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0, US(10), s1, g1, &rej));
    CHECK(pwr_hub_next(&h, US(10.1), &c1));
    CHECK(pwr_hub_wait(&h, s1, g1, US(10), US(10.5), &res_old) == PWR_WAIT_TIMEOUT);
    pwr_hub_finish(&h, &c1, pwr_result_make(200, PWR_REASON_OK));   /* Slot reclaimed, generation bumped. */
    CHECK(pwr_hub_reserve(&h, &s2, &g2));
    CHECK(s2 == s1 && g2 != g1);                                     /* Same storage, new generation. */
    CHECK(pwr_hub_submit(&h, PWR_CMD_RELAY_SET, PWR_SRC_HA, false, 0, US(11), s2, g2, &rej));
    CHECK(pwr_hub_next(&h, US(11.1), &c2));
    pwr_hub_finish(&h, &c2, pwr_result_make(409, PWR_REASON_FOLLOW));
    /* The first waiter polls late: it must not read the second waiter's result, nor free its slot. */
    CHECK(pwr_hub_wait(&h, s1, g1, US(10), US(10.6), &res_old) == PWR_WAIT_STALE && res_old.reason == PWR_REASON_EXPIRED);
    pwr_hub_release(&h, s1, g1);                                     /* A stale release is ignored. */
    CHECK(pwr_hub_wait(&h, s2, g2, US(11), US(11.2), &res_new) == PWR_WAIT_DONE && res_new.status == 409 && res_new.reason == PWR_REASON_FOLLOW);
    CHECK(pwr_hub_slots_used(&h) == 0);
}

static void test_waiter_release_then_completion(void)
{
    pwr_hub_t h;
    pwr_result_t rej;
    pwr_command_t c;
    uint16_t s0;
    uint32_t g0;
    pwr_hub_init(&h);
    /* A reservation that is never submitted is reclaimed by release. */
    CHECK(pwr_hub_reserve(&h, &s0, &g0) && pwr_hub_slots_used(&h) == 1);
    pwr_hub_release(&h, s0, g0);
    CHECK(pwr_hub_slots_used(&h) == 0);
    /* A waiter that gives up (release) while queued: the owner completes and reclaims. */
    CHECK(pwr_hub_reserve(&h, &s0, &g0));
    CHECK(pwr_hub_submit(&h, PWR_CMD_USB1_SET, PWR_SRC_WEB, true, 0, US(1), s0, g0, &rej));
    pwr_hub_release(&h, s0, g0);
    CHECK(pwr_hub_slots_used(&h) == 1);
    CHECK(pwr_hub_next(&h, US(1.1), &c));
    pwr_hub_finish(&h, &c, pwr_result_make(200, PWR_REASON_OK));
    CHECK(pwr_hub_slots_used(&h) == 0);
    /* An asynchronous producer needs no slot and no waiter. */
    CHECK(pwr_hub_submit(&h, PWR_CMD_USB1_SET, PWR_SRC_BUTTON, true, 0, US(2), PWR_SLOT_NONE, 0, &rej));
    CHECK(pwr_hub_next(&h, US(2.1), &c) && c.completion_slot_id == PWR_SLOT_NONE);
    pwr_hub_finish(&h, &c, pwr_result_make(200, PWR_REASON_OK));
    CHECK(pwr_hub_slots_used(&h) == 0);
}

static void test_command_record_holds_values_by_value(void)
{
    pwr_hub_t h;
    pwr_result_t rej;
    pwr_command_t c;
    pwr_hub_init(&h);
    pwr_hub_set_trip_generation(&h, 3);
    CHECK(pwr_hub_submit(&h, PWR_CMD_COUNTDOWN_START, PWR_SRC_TOUCH, false, 77, US(5), PWR_SLOT_NONE, 0, &rej));
    CHECK(pwr_hub_next(&h, US(5), &c));
    CHECK(c.kind == PWR_CMD_COUNTDOWN_START && c.source == PWR_SRC_TOUCH && c.seconds == 77 && !c.on);
    CHECK(c.queued_at_us == US(5) && c.deadline_us == US(5) + 400000 && c.observed_trip_generation == 3 && c.admission_sequence == 1);
}

/* ---------------------------------------------------------------- source labels */

static void test_source_labels_in_effects(void)
{
    const pwr_cmd_source_t srcs[] = {PWR_SRC_WEB, PWR_SRC_HA, PWR_SRC_BUTTON, PWR_SRC_TOUCH};
    for (size_t i = 0; i < 4; i++) {
        sim_t s;
        fresh(&s);
        CHECK(sim_cmd(&s, PWR_CMD_RELAY_SET, srcs[i], true, 0).status == 200);
        CHECK(s.last_fx.log == PWR_LOG_RELAY && s.last_fx.log_source == srcs[i] && s.last_fx.log_on);
        CHECK(sim_cmd(&s, PWR_CMD_RELAY_SET, srcs[i], false, 0).status == 200);
        CHECK(s.last_fx.log == PWR_LOG_RELAY && s.last_fx.log_source == srcs[i] && !s.last_fx.log_on);
        sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
        sim_cmd(&s, PWR_CMD_COUNTDOWN_START, srcs[i], false, 5);
        CHECK(s.l.cd_source == srcs[i]);                              /* The countdown remembers its owner. */
    }
}

/* ---------------------------------------------------------------- emergency before command */

static void test_pending_emergency_runs_before_command(void)
{
    sim_t s;
    pwr_result_t r;
    pwr_command_t c;
    pwr_effects_t fx;
    pwr_result_t rej;
    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    /* An ON is admitted, then an emergency is requested before the owner looks at the queue. */
    CHECK(pwr_hub_submit(&s.hub, PWR_CMD_RELAY_SET, PWR_SRC_HA, true, 0, s.now, PWR_SLOT_NONE, 0, &rej));
    pwr_logic_emergency_request(&s.l);
    CHECK(pwr_hub_next(&s.hub, s.now, &c));
    r = pwr_logic_command(&s.l, &c, s.now, &fx);
    sim_apply(&s, &fx);
    CHECK(fx.relay_apply && !fx.relay_on && fx.persist_trip_set && fx.trip_record.check == PWR_CHECK_P7);
    CHECK(!s.gpio_relay && s.l.lockout && !s.l.emergency_pending);
    CHECK(r.status == 503 && r.reason == PWR_REASON_PRETRIP);         /* The admitted ON did not pass the trip. */
    CHECK(!s.l.relay);
}

/* Justification. Invariant: an explicit ON admitted before an emergency off (P7) must never energize the relay after it,
 * whether or not a lockout was already latched (DESIGN 6.7, contract section 6: pending emergency is processed before ON).
 * Defect it catches: advancing the admission epoch only on a new latch, so with a lockout already latched at generation G
 * the queued ON still matches G, clears the lockout, and replaces the emergency's OFF effect with ON in the same call.
 * Why no existing test covers it: test_pending_emergency_runs_before_command and test_pretrip_queued_on_cannot_clear_trip
 * start from an unlatched relay, where the emergency is a new latch and bumps the generation by itself. */
static void test_emergency_during_lockout_invalidates_queued_on(void)
{
    sim_t s;
    pwr_result_t r;
    pwr_command_t c;
    pwr_effects_t fx;
    pwr_result_t rej;
    pwr_trip_request_t req;
    uint32_t gen;
    uint32_t epoch;
    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    memset(&req, 0, sizeof(req));
    req.trip = true;
    req.check = PWR_CHECK_P1;
    req.unit = PWR_UNIT_W;
    req.value = 900;
    req.uptime_us = s.now;
    memset(&fx, 0, sizeof(fx));
    pwr_logic_trip(&s.l, &req, s.now, &fx);
    sim_apply(&s, &fx);
    gen = s.l.trip_generation;
    epoch = s.l.admission_epoch;
    CHECK(s.l.lockout && !s.gpio_relay && s.hub.trip_generation == epoch);
    /* Lockout latched at generation G. An explicit ON is admitted at G. Then protect_trip is requested. */
    CHECK(pwr_hub_submit(&s.hub, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0, s.now, PWR_SLOT_NONE, 0, &rej));
    pwr_logic_emergency_request(&s.l);
    CHECK(pwr_hub_next(&s.hub, s.now, &c));
    CHECK(c.observed_trip_generation == epoch);
    r = pwr_logic_command(&s.l, &c, s.now, &fx);
    sim_apply(&s, &fx);
    CHECK(r.status == 503 && r.reason == PWR_REASON_PRETRIP);          /* The ON executes after the emergency: rejected. */
    CHECK(!s.gpio_relay && !s.l.relay && s.l.lockout);                 /* The relay stays off and the lockout stays. */
    CHECK(fx.relay_apply && !fx.relay_on);                             /* The emergency drove the relay off at the adapter. */
    CHECK(s.l.trip.check == PWR_CHECK_P1 && s.l.trip_generation == gen && !fx.persist_trip_set); /* First reason kept, no new record. */
    CHECK(s.l.admission_epoch == epoch + 1 && s.hub.trip_generation == epoch + 1);
    /* An ON admitted after the emergency is explicit and clears the lockout. */
    r = sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    CHECK(r.status == 200 && s.gpio_relay && !s.l.lockout);
}

/* ---------------------------------------------------------------- Touch-origin owner commands (phase 4) */

/* Justification. Invariant: the Touch duration command changes only countdown_s, never starts a countdown, never
 * touches an output, and is refused during OTA. Defect it catches: mapping a duration command onto countdown_start
 * (the contract forbids it) or rewriting a sibling setting. Why no existing test covers it: this command kind is new
 * in phase 4. */
static void test_touch_duration_command(void)
{
    sim_t s;
    pwr_result_t r;
    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    r = sim_cmd(&s, PWR_CMD_DURATION_SET, PWR_SRC_TOUCH, false, 120);
    CHECK(r.status == 200 && s.l.settings.countdown_s == 120 && s.l.cd == PWR_CD_IDLE && s.last_fx.settings_apply);
    CHECK(s.l.relay && s.gpio_relay);                                  /* No output effect and no countdown start. */
    r = sim_cmd(&s, PWR_CMD_DURATION_SET, PWR_SRC_TOUCH, false, 86400);
    CHECK(r.status == 200 && s.l.settings.countdown_s == 86400);
    r = sim_cmd(&s, PWR_CMD_DURATION_SET, PWR_SRC_TOUCH, false, 0);
    CHECK(r.status == 400 && s.l.settings.countdown_s == 86400);
    r = sim_cmd(&s, PWR_CMD_DURATION_SET, PWR_SRC_TOUCH, false, 86401);
    CHECK(r.status == 400 && s.l.settings.countdown_s == 86400);
    /* A running HA countdown keeps its remaining time when the duration setting changes. */
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_HA, false, 30);
    r = sim_cmd(&s, PWR_CMD_DURATION_SET, PWR_SRC_TOUCH, false, 60);
    CHECK(r.status == 200 && s.l.cd == PWR_CD_RUNNING && s.l.cd_remaining_us == 30 * 1000000LL);
    /* OTA refuses the duration command and the bind commands. */
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, true, s.now);
    r = sim_cmd(&s, PWR_CMD_DURATION_SET, PWR_SRC_TOUCH, false, 20); CHECK(r.status == 409 && r.reason == PWR_REASON_OTA);
    r = sim_cmd(&s, PWR_CMD_TOUCH_BIND_START, PWR_SRC_WEB, false, 0); CHECK(r.status == 409 && r.reason == PWR_REASON_OTA);
    r = sim_cmd(&s, PWR_CMD_TOUCH_UNBIND, PWR_SRC_HA, false, 0); CHECK(r.status == 409 && r.reason == PWR_REASON_OTA);
}

/* Justification. Invariant: the bind and unbind commands pass the logic without any power effect, so the owner runs the
 * link change only after the OTA gate, deadline, and emergency checks. Defect it catches: a command kind that reaches the
 * logic default (404) or changes the relay. Why no existing test covers it: the kinds are new in phase 4. */
static void test_touch_link_commands_have_no_power_effect(void)
{
    sim_t s;
    pwr_result_t r;
    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    r = sim_cmd(&s, PWR_CMD_TOUCH_BIND_START, PWR_SRC_WEB, false, 0);
    CHECK(r.status == 200 && !s.last_fx.relay_apply && !s.last_fx.settings_apply && !s.last_fx.persist_relay);
    r = sim_cmd(&s, PWR_CMD_TOUCH_UNBIND, PWR_SRC_HA, false, 0);
    CHECK(r.status == 200 && !s.last_fx.relay_apply && !s.last_fx.settings_apply && s.gpio_relay);
}

/* Justification. Invariant: a Touch mutation admitted from the receive queue keeps its callback arrival time for the
 * 400 ms deadline and the admission epoch of the callback, so neither waiting in the queue nor a trip in between lets an
 * old ON run. Defect it catches: measuring the deadline from dequeue time, or observing the epoch at dequeue so that an ON
 * received before a trip clears that trip. Why no existing test covers it: phase 3 had no queue before the hub. */
static void test_touch_admission_uses_arrival_time_and_epoch(void)
{
    sim_t s;
    pwr_result_t rej;
    pwr_command_t c;
    pwr_effects_t fx;
    pwr_result_t r;
    uint32_t keep;
    uint32_t old_epoch;
    pwr_trip_request_t req;
    fresh(&s);
    /* Deadline: admitted with the arrival time 399.999 ms ago is still valid, 400 ms ago has expired. */
    CHECK(pwr_hub_submit(&s.hub, PWR_CMD_RELAY_SET, PWR_SRC_TOUCH, true, 0, s.now - 399999, PWR_SLOT_NONE, 0, &rej));
    CHECK(pwr_hub_next(&s.hub, s.now, &c) && c.source == PWR_SRC_TOUCH && c.deadline_us == s.now - 399999 + PWR_CMD_DEADLINE_US);
    CHECK(pwr_hub_submit(&s.hub, PWR_CMD_RELAY_SET, PWR_SRC_TOUCH, true, 0, s.now - 400000, PWR_SLOT_NONE, 0, &rej));
    CHECK(!pwr_hub_next(&s.hub, s.now, &c));                           /* Expired in the queue, nothing runs. */
    /* Epoch: the callback saw epoch E, then a trip advanced it to E+1 before the owner admitted the ON. */
    old_epoch = s.l.admission_epoch;
    memset(&req, 0, sizeof(req));
    req.trip = true; req.check = PWR_CHECK_P1; req.unit = PWR_UNIT_W; req.value = 900; req.uptime_us = s.now;
    memset(&fx, 0, sizeof(fx));
    pwr_logic_trip(&s.l, &req, s.now, &fx);
    sim_apply(&s, &fx);
    CHECK(s.l.admission_epoch == old_epoch + 1 && s.hub.trip_generation == s.l.admission_epoch);
    keep = s.hub.trip_generation;
    s.hub.trip_generation = old_epoch;                                  /* The owner stamps the callback epoch for this admission. */
    CHECK(pwr_hub_submit(&s.hub, PWR_CMD_RELAY_SET, PWR_SRC_TOUCH, true, 0, s.now, PWR_SLOT_NONE, 0, &rej));
    s.hub.trip_generation = keep;
    CHECK(s.hub.trip_generation == old_epoch + 1);                      /* Other producers still observe the current epoch. */
    CHECK(pwr_hub_next(&s.hub, s.now, &c) && c.observed_trip_generation == old_epoch);
    r = pwr_logic_command(&s.l, &c, s.now, &fx);
    sim_apply(&s, &fx);
    CHECK(r.status == 503 && r.reason == PWR_REASON_PRETRIP && s.l.lockout && !s.gpio_relay);
    /* An explicit Touch ON that arrived after the trip clears the lockout like any other explicit source. */
    r = sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_TOUCH, true, 0);
    CHECK(r.status == 200 && s.gpio_relay && !s.l.lockout);
}

/* ---------------------------------------------------------------- snapshot */

static void test_snapshot_fields_and_ages(void)
{
    sim_t s;
    pwr_snapshot_t snap;
    fresh(&s);
    s.nvs.energy_present = true;
    s.nvs.energy_mwh = 2500000;
    sim_boot(&s, false, false);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    pwr_meter_view_begin_cycle(&s.mv);
    pwr_meter_view_store(&s.mv, PWR_FIELD_VOLTAGE, 231.5, s.now);
    pwr_meter_view_store(&s.mv, PWR_FIELD_CURRENT, 1.25, s.now);
    pwr_meter_view_store(&s.mv, PWR_FIELD_POWER, 288.0, s.now);
    pwr_meter_view_store(&s.mv, PWR_FIELD_FREQUENCY, 50.01, s.now);
    pwr_snapshot_build(&s.l, &s.p, &s.ps, &s.e, &s.mv, s.now + US(1.5), &snap);
    CHECK(snap.ready && snap.relay && !snap.usb1 && snap.captured_at_us == s.now + US(1.5));
    CHECK(snap.meter_valid && snap.meter_age_valid && snap.meter_age_ms == 1500);
    CHECK(snap.voltage_ok && snap.voltage_v == 231.5 && snap.current_ok && snap.current_a == 1.25);
    CHECK(snap.power_ok && snap.power_w == 288.0 && snap.frequency_ok && snap.frequency_hz == 50.01);
    CHECK(snap.energy_kwh_valid && snap.energy_kwh == 2.5);          /* Committed total, from the record. */
    CHECK(!snap.energy_counting && !snap.energy_degraded);           /* UNKNOWN mode: not counting. */
    /* RAM growth without a commit does not change the reported energy. */
    pwr_persist_energy_update(&s.ps, 9999999);
    pwr_snapshot_build(&s.l, &s.p, &s.ps, &s.e, &s.mv, s.now + US(1), &snap);
    CHECK(snap.energy_kwh == 2.5);
    /* Per-field expiry at exactly 3 s: aggregate invalid, values absent. */
    pwr_snapshot_build(&s.l, &s.p, &s.ps, &s.e, &s.mv, s.now + US(3), &snap);
    CHECK(!snap.meter_valid && !snap.voltage_ok && !snap.power_ok && snap.voltage_v == 0 && snap.power_w == 0);
    CHECK(snap.meter_age_valid && snap.meter_age_ms == 3000);
    CHECK(snap.energy_kwh_valid);                                    /* The committed total stays reportable. */
    /* One field refreshed later: that field is fresh, the aggregate is still invalid. */
    pwr_meter_view_store(&s.mv, PWR_FIELD_CURRENT, 1.3, s.now + US(2.9));
    pwr_snapshot_build(&s.l, &s.p, &s.ps, &s.e, &s.mv, s.now + US(3), &snap);
    CHECK(snap.current_ok && snap.current_a == 1.3 && !snap.meter_valid);
    /* Never read: no age. */
    {
        pwr_meter_view_t empty;
        pwr_meter_view_init(&empty);
        pwr_snapshot_build(&s.l, &s.p, &s.ps, &s.e, &empty, s.now, &snap);
        CHECK(!snap.meter_valid && !snap.meter_age_valid && !snap.voltage_ok);
    }
    /* Unreadable energy record: unavailable, not zero. */
    sim_new(&s);
    s.nvs.energy_error = true;
    sim_boot(&s, false, false);
    pwr_snapshot_build(&s.l, &s.p, &s.ps, &s.e, &s.mv, s.now, &snap);
    CHECK(!snap.energy_kwh_valid);
}

static void test_snapshot_pause_and_ota(void)
{
    sim_t s;
    pwr_snapshot_t snap;
    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 90);
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, true, s.now + US(30));
    pwr_snapshot_build(&s.l, &s.p, &s.ps, &s.e, &s.mv, s.now + US(50), &snap);
    CHECK(snap.ota && snap.countdown == PWR_CD_PAUSED && snap.countdown_left_s == 60 && snap.pause_reasons == PWR_PAUSE_OTA);
    /* 50 s with the relay on and no valid sample: the fixed 30 s meter_fail alert is the only alert. */
    CHECK(snap.persist_ok && snap.relay_persist_ok && !snap.lockout && !snap.trip_present &&
          snap.alerts == PWR_ALERT_METER_FAIL);
}


/* ---------------------------------------------------------------- button toggle */

/* Invariant: a button toggle switches the relay to the opposite of the owner state at execution time, never of an older
 * snapshot, and it keeps every relay_set gate (OTA, trip epoch for the ON direction, deadline). Defect: a toggle that reads
 * the published snapshot, so a Touch command or a trip earlier in the same owner iteration makes it switch to the wrong level
 * (for example an extra ON after the Touch already switched on). The older tests only cover relay_set with an explicit level. */
static void test_button_toggle_uses_current_state(void)
{
    sim_t s;
    pwr_result_t r;
    pwr_command_t c;
    pwr_result_t rej;
    pwr_effects_t fx;
    pwr_trip_request_t req;
    fresh(&s);
    /* The published snapshot says relay off. A Touch ON and then the button toggle are queued in this order; both run in one iteration. */
    CHECK(pwr_hub_submit(&s.hub, PWR_CMD_RELAY_SET, PWR_SRC_TOUCH, true, 0, s.now, PWR_SLOT_NONE, 0, &rej));
    CHECK(pwr_hub_submit(&s.hub, PWR_CMD_RELAY_TOGGLE, PWR_SRC_BUTTON, false, 0, s.now, PWR_SLOT_NONE, 0, &rej));
    CHECK(pwr_hub_next(&s.hub, s.now, &c));
    r = sim_exec(&s, &c);
    CHECK(r.status == 200 && s.gpio_relay);                                 /* The Touch ON ran. */
    CHECK(pwr_hub_next(&s.hub, s.now, &c));
    r = sim_exec(&s, &c);
    CHECK(r.status == 200 && !s.gpio_relay && !s.l.relay);                  /* The toggle switched the relay OFF, not ON again. */
    r = sim_cmd(&s, PWR_CMD_RELAY_TOGGLE, PWR_SRC_BUTTON, false, 0);
    CHECK(r.status == 200 && s.gpio_relay);                                 /* Off to on. */
    r = sim_cmd(&s, PWR_CMD_RELAY_TOGGLE, PWR_SRC_BUTTON, false, 0);
    CHECK(r.status == 200 && !s.gpio_relay);                                /* On to off, and a running countdown ends with it. */
    /* A toggle during an OTA is refused and changes nothing. */
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, true, s.now);
    r = sim_cmd(&s, PWR_CMD_RELAY_TOGGLE, PWR_SRC_BUTTON, false, 0);
    CHECK(r.status == 409 && r.reason == PWR_REASON_OTA && !s.gpio_relay);
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, false, s.now);
    /* A toggle admitted before a trip cannot clear it: after the trip the target is ON, and the epoch refuses it. */
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    CHECK(pwr_hub_submit(&s.hub, PWR_CMD_RELAY_TOGGLE, PWR_SRC_BUTTON, false, 0, s.now, PWR_SLOT_NONE, 0, &rej));
    memset(&req, 0, sizeof(req));
    req.trip = true;
    req.check = PWR_CHECK_P1;
    req.unit = PWR_UNIT_W;
    req.value = 900;
    req.uptime_us = s.now;
    memset(&fx, 0, sizeof(fx));
    pwr_logic_trip(&s.l, &req, s.now, &fx);
    sim_apply(&s, &fx);
    CHECK(s.l.lockout && !s.gpio_relay);
    CHECK(pwr_hub_next(&s.hub, s.now, &c));
    r = sim_exec(&s, &c);
    CHECK(r.status == 503 && r.reason == PWR_REASON_PRETRIP && !s.gpio_relay && s.l.lockout);
    /* A toggle admitted after the trip is an explicit on and clears the lockout. */
    r = sim_cmd(&s, PWR_CMD_RELAY_TOGGLE, PWR_SRC_BUTTON, false, 0);
    CHECK(r.status == 200 && s.gpio_relay && !s.l.lockout);
    /* An expired toggle does nothing. */
    CHECK(pwr_hub_submit(&s.hub, PWR_CMD_RELAY_TOGGLE, PWR_SRC_BUTTON, false, 0, s.now, PWR_SLOT_NONE, 0, &rej));
    s.now += PWR_CMD_DEADLINE_US + 1;
    CHECK(!pwr_hub_next(&s.hub, s.now, &c) && s.gpio_relay);
}

/* ---------------------------------------------------------------- Touch countdown control (cmd 2 selector 2, G22) */

/* Invariants of the Touch countdown (decoded from the stock image, bench confirmation pending): a start needs auto_off, a
 * pause keeps the remaining time and a resume continues from it, a cancel (or auto_off off) ends only a Touch-owned
 * countdown, an API or Home Assistant countdown is never touched, and a finished Touch countdown clears auto_off and saves that
 * one field, so the Touch shows it off. Defects: a countdown that starts without auto_off, a pause that reloads the time, a Touch
 * cancel that stops an HA countdown, or a completion that leaves auto_off on. The older tests only cover the generic start. */
/* Contract: a changed duration restarts a running Touch countdown at the new full duration, from the Touch and from a
 * web or Home Assistant settings change; the same value again does not; an API or HA countdown keeps its own length.
 * Defect it catches: the Touch showed 30 minutes while the countdown kept counting from 1 minute (2026-11-15).
 * No other case changes countdown_s while a Touch countdown runs. */
static void test_duration_change_restarts_touch_countdown(void)
{
    sim_t s;
    pwr_result_t r;
    pwr_settings_t ns;
    pwr_effects_t fx;
    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    sim_cmd(&s, PWR_CMD_AUTO_OFF_SET, PWR_SRC_TOUCH, true, 0);
    sim_cmd(&s, PWR_CMD_TOUCH_CD_START, PWR_SRC_TOUCH, false, 0);
    s.now += US(20);
    CHECK(pwr_logic_countdown_left_us(&s.l, s.now) == US(40));
    r = sim_cmd(&s, PWR_CMD_DURATION_SET, PWR_SRC_TOUCH, false, 1800);
    CHECK(r.status == 200 && s.l.cd == PWR_CD_RUNNING && pwr_logic_countdown_left_us(&s.l, s.now) == US(1800));
    s.now += US(5);
    r = sim_cmd(&s, PWR_CMD_DURATION_SET, PWR_SRC_TOUCH, false, 1800);          /* The Touch repeats cmd 4. */
    CHECK(r.status == 200 && pwr_logic_countdown_left_us(&s.l, s.now) == US(1795));
    ns = s.l.settings;
    ns.countdown_s = 90;
    pwr_logic_apply_settings(&s.l, &ns, s.now, &fx);                            /* Web or HA duration change. */
    CHECK(fx.publish && pwr_logic_countdown_left_us(&s.l, s.now) == US(90));
    /* An HA countdown with its own length keeps running. */
    sim_cmd(&s, PWR_CMD_COUNTDOWN_CANCEL, PWR_SRC_WEB, false, 0);
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_HA, false, 30);
    r = sim_cmd(&s, PWR_CMD_DURATION_SET, PWR_SRC_TOUCH, false, 600);
    CHECK(r.status == 200 && pwr_logic_countdown_left_us(&s.l, s.now) == US(30));
}

/* Contract: a web or HA cancel of a Touch countdown stops it and clears auto_off (saved as that field alone), so the
 * Touch's repeated start is refused and the countdown stays idle; a cancel of an HA countdown leaves auto_off alone.
 * Defect it catches: the web Cancel countdown restarted at once on the owner's PWR (2026-11-15), because auto_off stayed
 * on and the Touch repeats its start. No other case cancels a Touch countdown from the web or HA. */
static void test_web_cancel_of_touch_countdown_clears_auto_off(void)
{
    sim_t s;
    pwr_result_t r;
    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    sim_cmd(&s, PWR_CMD_AUTO_OFF_SET, PWR_SRC_TOUCH, true, 0);
    sim_cmd(&s, PWR_CMD_TOUCH_CD_START, PWR_SRC_TOUCH, false, 0);
    CHECK(s.l.cd == PWR_CD_RUNNING);
    r = sim_cmd(&s, PWR_CMD_COUNTDOWN_CANCEL, PWR_SRC_WEB, false, 0);
    CHECK(r.status == 200 && s.l.cd == PWR_CD_IDLE && !s.l.settings.auto_off);
    CHECK(s.last_fx.settings_apply && s.last_fx.settings_auto_off_only);
    r = sim_cmd(&s, PWR_CMD_TOUCH_CD_START, PWR_SRC_TOUCH, false, 0);          /* The Touch repeats its start. */
    CHECK(r.status == 409 && r.reason == PWR_REASON_AUTO_OFF_OFF && s.l.cd == PWR_CD_IDLE);
    /* An HA countdown cancel leaves the auto_off setting as it was. */
    sim_cmd(&s, PWR_CMD_AUTO_OFF_SET, PWR_SRC_WEB, true, 0);
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_HA, false, 30);
    r = sim_cmd(&s, PWR_CMD_COUNTDOWN_CANCEL, PWR_SRC_HA, false, 0);
    CHECK(r.status == 200 && s.l.cd == PWR_CD_IDLE && s.l.settings.auto_off);
}

static void test_touch_countdown_control(void)
{
    sim_t s;
    pwr_result_t r;
    pwr_effects_t fx;
    int64_t t0;
    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    r = sim_cmd(&s, PWR_CMD_TOUCH_CD_START, PWR_SRC_TOUCH, false, 0);
    CHECK(r.status == 409 && r.reason == PWR_REASON_AUTO_OFF_OFF && s.l.cd == PWR_CD_IDLE);   /* Needs auto_off. */
    sim_cmd(&s, PWR_CMD_AUTO_OFF_SET, PWR_SRC_TOUCH, true, 0);
    r = sim_cmd(&s, PWR_CMD_TOUCH_CD_START, PWR_SRC_TOUCH, false, 0);
    t0 = s.now;
    CHECK(r.status == 200 && s.l.cd == PWR_CD_RUNNING && s.l.cd_source == PWR_SRC_TOUCH);
    CHECK(pwr_logic_countdown_left_us(&s.l, t0) == US(60));                                   /* The configured countdown_s. */
    /* A second start does not restart a running Touch countdown. */
    CHECK(pwr_logic_countdown_left_us(&s.l, t0 + US(10)) == US(50));
    s.now = t0 + US(10);
    r = sim_cmd(&s, PWR_CMD_TOUCH_CD_START, PWR_SRC_TOUCH, false, 0);
    CHECK(r.status == 200 && pwr_logic_countdown_left_us(&s.l, s.now) == US(50));
    /* Pause keeps the remaining time. */
    r = sim_cmd(&s, PWR_CMD_TOUCH_CD_PAUSE, PWR_SRC_TOUCH, false, 0);
    CHECK(r.status == 200 && s.l.cd == PWR_CD_PAUSED && (s.l.pause_reasons & PWR_PAUSE_TOUCH_CMD));
    CHECK(pwr_logic_countdown_left_us(&s.l, s.now + US(500)) == US(50));
    s.now += US(500);
    pwr_logic_tick(&s.l, s.now, &fx);
    CHECK(!fx.relay_apply && s.l.relay);                                                      /* A paused countdown never expires. */
    /* Resume continues from the remaining time. */
    r = sim_cmd(&s, PWR_CMD_TOUCH_CD_START, PWR_SRC_TOUCH, false, 0);
    CHECK(r.status == 200 && s.l.cd == PWR_CD_RUNNING && !(s.l.pause_reasons & PWR_PAUSE_TOUCH_CMD));
    CHECK(pwr_logic_countdown_left_us(&s.l, s.now) == US(50) && pwr_logic_countdown_left_us(&s.l, s.now + US(20)) == US(30));
    /* Cancel by value 0 or 2 (the same command): idle, auto_off unchanged. */
    r = sim_cmd(&s, PWR_CMD_TOUCH_CD_CANCEL, PWR_SRC_TOUCH, false, 0);
    CHECK(r.status == 200 && s.l.cd == PWR_CD_IDLE);
    CHECK(s.l.settings.auto_off);
    /* Auto-off off ends a Touch countdown, from any source. */
    sim_cmd(&s, PWR_CMD_TOUCH_CD_START, PWR_SRC_TOUCH, false, 0);
    CHECK(s.l.cd == PWR_CD_RUNNING);
    sim_cmd(&s, PWR_CMD_AUTO_OFF_SET, PWR_SRC_WEB, false, 0);
    CHECK(s.l.cd == PWR_CD_IDLE && !s.l.settings.auto_off);
    /* The relay must be on to start. */
    sim_cmd(&s, PWR_CMD_AUTO_OFF_SET, PWR_SRC_TOUCH, true, 0);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0);
    r = sim_cmd(&s, PWR_CMD_TOUCH_CD_START, PWR_SRC_TOUCH, false, 0);
    CHECK(r.status == 409 && r.reason == PWR_REASON_RELAY_OFF);
    /* Pause and cancel with nothing to act on change nothing and answer 200. */
    r = sim_cmd(&s, PWR_CMD_TOUCH_CD_PAUSE, PWR_SRC_TOUCH, false, 0);
    CHECK(r.status == 200 && s.l.cd == PWR_CD_IDLE && !(s.l.pause_reasons & PWR_PAUSE_TOUCH_CMD));
    r = sim_cmd(&s, PWR_CMD_TOUCH_CD_CANCEL, PWR_SRC_TOUCH, false, 0);
    CHECK(r.status == 200 && s.l.cd == PWR_CD_IDLE);
}

static void test_touch_countdown_leaves_api_countdown_alone(void)
{
    sim_t s;
    pwr_result_t r;
    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    sim_cmd(&s, PWR_CMD_AUTO_OFF_SET, PWR_SRC_TOUCH, true, 0);
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_HA, false, 100);
    r = sim_cmd(&s, PWR_CMD_TOUCH_CD_START, PWR_SRC_TOUCH, false, 0);
    CHECK(r.status == 409 && r.reason == PWR_REASON_COUNTDOWN_OTHER && s.l.cd_source == PWR_SRC_HA);
    r = sim_cmd(&s, PWR_CMD_TOUCH_CD_PAUSE, PWR_SRC_TOUCH, false, 0);
    CHECK(r.status == 200 && s.l.cd == PWR_CD_RUNNING);
    r = sim_cmd(&s, PWR_CMD_TOUCH_CD_CANCEL, PWR_SRC_TOUCH, false, 0);
    CHECK(r.status == 200 && s.l.cd == PWR_CD_RUNNING && pwr_logic_countdown_left_us(&s.l, s.now) == US(100));
    sim_cmd(&s, PWR_CMD_AUTO_OFF_SET, PWR_SRC_TOUCH, false, 0);                              /* Auto-off off does not stop an HA countdown. */
    CHECK(s.l.cd == PWR_CD_RUNNING);
    /* A Touch countdown during an OTA is refused. */
    sim_cmd(&s, PWR_CMD_COUNTDOWN_CANCEL, PWR_SRC_HA, false, 0);
    sim_cmd(&s, PWR_CMD_AUTO_OFF_SET, PWR_SRC_TOUCH, true, 0);
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, true, s.now);
    r = sim_cmd(&s, PWR_CMD_TOUCH_CD_START, PWR_SRC_TOUCH, false, 0);
    CHECK(r.status == 409 && r.reason == PWR_REASON_OTA);
    r = sim_cmd(&s, PWR_CMD_TOUCH_CD_PAUSE, PWR_SRC_TOUCH, false, 0);
    CHECK(r.status == 409 && r.reason == PWR_REASON_OTA);
}

static void test_touch_countdown_completion_clears_auto_off(void)
{
    sim_t s;
    pwr_effects_t fx;
    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    sim_cmd(&s, PWR_CMD_AUTO_OFF_SET, PWR_SRC_TOUCH, true, 0);
    sim_cmd(&s, PWR_CMD_DURATION_SET, PWR_SRC_TOUCH, false, 5);
    sim_cmd(&s, PWR_CMD_TOUCH_CD_START, PWR_SRC_TOUCH, false, 0);
    s.now += US(4);
    pwr_logic_tick(&s.l, s.now, &fx);
    CHECK(!fx.relay_apply && s.l.cd == PWR_CD_RUNNING);
    s.now += US(2);
    pwr_logic_tick(&s.l, s.now, &fx);
    CHECK(fx.relay_apply && !fx.relay_on && s.l.cd == PWR_CD_IDLE && !s.l.relay);              /* Relay off, as before. */
    CHECK(fx.settings_apply && fx.settings_auto_off_only && !fx.settings.auto_off && !s.l.settings.auto_off);
    CHECK(fx.settings.countdown_s == 5);                                                       /* The duration stays. */
    sim_apply(&s, &fx);
    CHECK(!s.cfg.auto_off && s.cfg.countdown_s == 5);
    /* An HA countdown that finishes leaves auto_off as it is. */
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    sim_cmd(&s, PWR_CMD_AUTO_OFF_SET, PWR_SRC_TOUCH, true, 0);
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_HA, false, 3);
    s.now += US(4);
    pwr_logic_tick(&s.l, s.now, &fx);
    CHECK(fx.relay_apply && !fx.settings_apply && s.l.settings.auto_off);
    /* A pause reason of a finished countdown does not carry to the next Touch countdown. */
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    sim_cmd(&s, PWR_CMD_TOUCH_CD_START, PWR_SRC_TOUCH, false, 0);
    sim_cmd(&s, PWR_CMD_TOUCH_CD_PAUSE, PWR_SRC_TOUCH, false, 0);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0);                                    /* Relay off ends the countdown. */
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    sim_cmd(&s, PWR_CMD_TOUCH_CD_START, PWR_SRC_TOUCH, false, 0);
    CHECK(s.l.cd == PWR_CD_RUNNING && !(s.l.pause_reasons & PWR_PAUSE_TOUCH_CMD));
}

int main(void)
{
    RUN(test_relay_usb_follow);
    RUN(test_follow_mode);
    RUN(test_auto_off_is_stored_only_no_spontaneous_countdown);
    RUN(test_countdown_start_restart_cancel);
    RUN(test_countdown_zero_and_time_base);
    RUN(test_pause_reason_combinations);
    RUN(test_ota_pause_reaches_zero_only_after_resume);
    RUN(test_button_toggle_uses_current_state);
    RUN(test_touch_countdown_control);
    RUN(test_touch_countdown_leaves_api_countdown_alone);
    RUN(test_touch_countdown_completion_clears_auto_off);
    RUN(test_ota_blocks_output_commands);
    RUN(test_all_relay_boot_modes_against_all_records);
    RUN(test_boot_usb_follows_when_enabled);
    RUN(test_safe_mode_and_init_failure);
    RUN(test_queue_depth_8);
    RUN(test_slots_full_returns_busy_and_releases);
    RUN(test_deadline_exactly_400ms);
    RUN(test_expired_command_has_no_effects);
    RUN(test_waiter_500ms_pending_and_slot_lifetime);
    RUN(test_waiter_timeout_before_start_is_expired);
    RUN(test_started_command_may_finish_late_waiter_gets_result);
    RUN(test_slot_reuse_cannot_leak_results);
    RUN(test_waiter_release_then_completion);
    RUN(test_command_record_holds_values_by_value);
    RUN(test_source_labels_in_effects);
    RUN(test_pending_emergency_runs_before_command);
    RUN(test_emergency_during_lockout_invalidates_queued_on);
    RUN(test_touch_duration_command);
    RUN(test_duration_change_restarts_touch_countdown);
    RUN(test_web_cancel_of_touch_countdown_clears_auto_off);
    RUN(test_touch_link_commands_have_no_power_effect);
    RUN(test_touch_admission_uses_arrival_time_and_epoch);
    RUN(test_snapshot_fields_and_ages);
    RUN(test_snapshot_pause_and_ota);
    REPORT();
}
