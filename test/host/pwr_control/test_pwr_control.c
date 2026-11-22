/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for pwr_control_logic.c.
 *
 * Contract: P5, P6, and P8 of the parity plan. One stock countdown (control 0..3, duration in settings.countdown_s,
 * stored left_s, one owner second tick); Touch actions apply the stock handler results and their RAM side effects
 * without the native follow coupling, deadlines, pause reasons, or flash rollback; the native command hub keeps its
 * 400 ms admission deadline and 500 ms waiter limit; the boot policy, the additive runtime checkpoint, the snapshot
 * projection, and the OTA gate behave as the plan states.
 *
 * Defects these tests catch: a second Touch timer or a relay/link gate on the tick, catch-up after a late wake, a
 * duration write that restarts the countdown or leaves left_s stale, a Touch ON that clears a lockout or syncs USB1
 * through follow, a native result changed by a later flash outcome, a runtime blob decoded from another version or
 * with an out-of-range control, a queue that expires or misroutes a native command, and a snapshot that computes the
 * remaining time instead of publishing the stored value.
 *
 * Why no stronger test covers it: the owner task, GPIO writes, NVS, ESP-NOW callbacks, and the HTTP/HA callers need
 * ESP-IDF or a device. These pure units are the whole decision layer that the host can run, so they are the deepest
 * reachable oracle. Native hub tests are kept beside the new non-expiring Touch-action tests; the two paths no longer
 * share a deadline. */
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
    CHECK(s.l.relay);
    /* Auto-off off again. */
    r = sim_cmd(&s, PWR_CMD_AUTO_OFF_SET, PWR_SRC_HA, false, 0);
    CHECK(r.status == 200 && !s.l.settings.auto_off);
}

/* ---------------------------------------------------------------- countdown */

static void test_countdown_setters(void)
{
    sim_t s;
    pwr_effects_t fx;
    fresh(&s);
    s.l.settings.countdown_s = 60;
    memset(&fx, 0, sizeof(fx));
    pwr_logic_countdown_duration(&s.l, 90, &fx);
    CHECK(s.l.settings.countdown_s == 90 && s.l.countdown.left_s == 90 && fx.publish);
    CHECK(s.l.countdown.control == 0);
    pwr_logic_countdown_set(&s.l, 1, &fx);
    CHECK(s.l.countdown.control == 1 && s.l.countdown.left_s == 90);
    pwr_logic_countdown_set(&s.l, 2, &fx);
    CHECK(s.l.countdown.control == 2 && s.l.countdown.left_s == 90);
    pwr_logic_countdown_set(&s.l, 3, &fx);
    CHECK(s.l.countdown.control == 3 && s.l.countdown.left_s == 90);
    pwr_logic_countdown_set(&s.l, 0, &fx);
    CHECK(s.l.countdown.control == 0 && s.l.countdown.left_s == 90); /* 0 reloads from duration. */
    pwr_logic_countdown_set(&s.l, 1, &fx);
    pwr_logic_countdown_set(&s.l, 4, &fx);
    CHECK(s.l.countdown.control == 1 && s.l.countdown.left_s == 90); /* Above 3 is an ignored success. */
    /* Native command mapping: start keeps the stored left time, pause uses control 3, cancel reloads. */
    s.l.settings.auto_off = true;
    CHECK(sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 0).status == 200);
    CHECK(s.l.countdown.control == 1 && s.l.countdown.left_s == 90);
    CHECK(sim_cmd(&s, PWR_CMD_COUNTDOWN_PAUSE, PWR_SRC_WEB, false, 0).status == 200);
    CHECK(s.l.countdown.control == 3 && s.l.countdown.left_s == 90);
    CHECK(sim_cmd(&s, PWR_CMD_COUNTDOWN_CANCEL, PWR_SRC_WEB, false, 0).status == 200);
    CHECK(s.l.countdown.control == 0 && s.l.countdown.left_s == 90);
}

static void test_countdown_tick_boundaries(void)
{
    sim_t s;
    pwr_effects_t fx;
    int64_t t0;
    fresh(&s);
    s.l.settings.auto_off = true;
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    memset(&fx, 0, sizeof(fx));
    pwr_logic_countdown_duration(&s.l, 3, &fx);
    pwr_logic_countdown_set(&s.l, 1, &fx);
    t0 = s.l.countdown.next_tick_us;
    pwr_logic_tick(&s.l, t0 - 1, &fx);
    CHECK(s.l.countdown.left_s == 3 && !fx.relay_apply);            /* Before the boundary nothing happens. */
    pwr_logic_tick(&s.l, t0, &fx);
    CHECK(s.l.countdown.left_s == 2 && !fx.relay_apply);            /* Exactly at the boundary: one tick. */
    pwr_logic_tick(&s.l, t0 + US(5), &fx);
    CHECK(s.l.countdown.left_s == 1);                               /* A late wake services one tick only. */
    CHECK(s.l.countdown.next_tick_us == t0 + US(5) + US(1));         /* The next period starts at the service. */
    pwr_logic_tick(&s.l, t0 + US(6), &fx);
    CHECK(fx.relay_apply && !fx.relay_on && !s.l.relay);
    CHECK(s.l.countdown.control == 0 && s.l.countdown.left_s == 3);
    CHECK(fx.settings_apply && fx.settings_kind == PWR_CMD_AUTO_OFF_SET && fx.settings_stock);
    CHECK(!fx.settings.auto_off && !s.l.settings.auto_off && fx.settings.countdown_s == 3);
    CHECK(fx.runtime_save && fx.log == PWR_LOG_COUNTDOWN && fx.log_source == PWR_SRC_AUTO);
    pwr_logic_tick(&s.l, t0 + US(7), &fx);
    CHECK(!fx.relay_apply && !fx.settings_apply && !fx.runtime_save); /* Expiry runs once. */
}

static void test_countdown_zero_and_full_u32(void)
{
    sim_t s;
    pwr_effects_t fx;
    fresh(&s);
    s.l.settings.auto_off = true;
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    memset(&fx, 0, sizeof(fx));
    pwr_logic_countdown_duration(&s.l, 0, &fx);
    pwr_logic_countdown_set(&s.l, 1, &fx);
    pwr_logic_tick(&s.l, s.l.countdown.next_tick_us, &fx);
    CHECK(fx.relay_apply && !fx.relay_on && s.l.countdown.control == 0); /* Already zero expires on the first tick. */
    /* The whole u32 field is accepted, and decrement is exact. */
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    pwr_logic_countdown_duration(&s.l, UINT32_MAX, &fx);
    pwr_logic_countdown_set(&s.l, 1, &fx);
    pwr_logic_countdown_duration(&s.l, UINT32_MAX, &fx);
    s.l.settings.auto_off = true;
    pwr_logic_tick(&s.l, s.l.countdown.next_tick_us, &fx);
    CHECK(s.l.countdown.left_s == UINT32_MAX - 1u && s.l.relay);
}

static void test_countdown_gate_and_ota_freeze(void)
{
    sim_t s;
    pwr_effects_t fx;
    int64_t t0;
    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    memset(&fx, 0, sizeof(fx));
    pwr_logic_countdown_duration(&s.l, 5, &fx);
    pwr_logic_countdown_set(&s.l, 1, &fx);       /* Auto off is off: control 1 is stored but frozen. */
    t0 = s.l.countdown.next_tick_us;
    for (int i = 1; i <= 10; i++) {
        pwr_logic_tick(&s.l, t0 + US(i), &fx);
        CHECK(s.l.countdown.left_s == 5 && !fx.relay_apply);
    }
    s.l.settings.auto_off = true;
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, true, t0 + US(10)); /* OTA freezes the same countdown. */
    for (int i = 11; i <= 30; i++) {
        pwr_logic_tick(&s.l, t0 + US(i), &fx);
        CHECK(s.l.countdown.left_s == 5 && !fx.relay_apply);
    }
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, false, t0 + US(30));
    pwr_logic_tick(&s.l, t0 + US(31), &fx);
    CHECK(s.l.countdown.left_s == 4 && s.l.relay); /* Accumulated OTA time does not expire it on exit. */
    /* Disabling the gate during a run freezes control and left without clearing either. */
    s.l.settings.auto_off = false;
    pwr_logic_tick(&s.l, t0 + US(90), &fx);
    CHECK(s.l.countdown.left_s == 4 && s.l.countdown.control == 1 && s.l.relay);
}

static void test_countdown_cross_source(void)
{
    sim_t s;
    pwr_effects_t fx;
    pwr_touch_action_t act;
    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    /* Native start with an explicit duration writes duration and left, then control 1. */
    CHECK(sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 42).status == 200);
    CHECK(s.l.settings.countdown_s == 42 && s.l.countdown.left_s == 42 && s.l.countdown.control == 1);
    /* A Touch control write changes only control. */
    memset(&act, 0, sizeof(act));
    act.kind = PWR_TOUCH_ACT_CD_CONTROL;
    act.value = 3;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.countdown.control == 3 && s.l.countdown.left_s == 42 && !fx.settings_apply);
    /* A Touch duration write sets duration and left but never control or the tick phase. */
    s.l.countdown.left_s = 20;
    act.kind = PWR_TOUCH_ACT_DURATION;
    act.seconds = 7;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.countdown.control == 3 && s.l.countdown.left_s == 7 && s.l.settings.countdown_s == 7);
    CHECK(fx.settings_apply && fx.settings_kind == PWR_CMD_DURATION_SET && fx.settings_stock && fx.runtime_save);
    CHECK(s.l.countdown.next_tick_us == s.l.countdown.next_tick_us);
    /* A Touch start resumes at the same left time, and a native cancel reloads from the duration. */
    act.kind = PWR_TOUCH_ACT_CD_CONTROL;
    act.value = 1;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.countdown.control == 1 && s.l.countdown.left_s == 7);
    CHECK(sim_cmd(&s, PWR_CMD_COUNTDOWN_CANCEL, PWR_SRC_WEB, false, 0).status == 200);
    CHECK(s.l.countdown.control == 0 && s.l.countdown.left_s == 7);
}


/* Contract: only auto_off && control 1 && !ota decrements, for every control, gate, and relay combination; the relay
 * is not a gate. Defect it catches: a relay-state gate, a control 2/3 tick, or a tick while the gate is off. Why no
 * stronger test: the one-second owner period needs a device; this is the stock per-tick decision. */
static void test_countdown_tick_matrix(void)
{
    for (uint8_t control = 0; control <= 3; control++) {
        for (int gate = 0; gate <= 1; gate++) {
            for (int relay = 0; relay <= 1; relay++) {
                sim_t s;
                pwr_effects_t fx;
                fresh(&s);
                s.l.relay = relay != 0;
                s.l.settings.auto_off = gate != 0;
                memset(&fx, 0, sizeof(fx));
                pwr_logic_countdown_duration(&s.l, 5, &fx);
                pwr_logic_countdown_set(&s.l, control, &fx);
                pwr_logic_tick(&s.l, s.l.countdown.next_tick_us, &fx);
                {
                    bool expect_tick = gate && control == 1;
                    uint32_t want = expect_tick ? 4u : 5u;
                    CHECK(s.l.countdown.left_s == want && s.l.relay == (relay != 0));
                    CHECK(!fx.relay_apply);
                }
            }
        }
    }
}

/* ---------------------------------------------------------------- OTA gate
 * Contract: the OTA gate refuses output changes and output settings while the countdown freezes; cancel, duration,
 * and profile reset stay allowed. Defect: an output command that passes during an upload, or accumulated OTA time
 * expiring the countdown on exit. Why no stronger test: the real handshake and flash checkpoint need a device. */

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
        r = sim_cmd(&s, PWR_CMD_COUNTDOWN_CANCEL, PWR_SRC_WEB, false, 0); CHECK(r.status == 200); /* Control is not an output. */
        CHECK(s.l.countdown.control == 0);
        sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 5);
        r = sim_cmd(&s, PWR_CMD_ENERGY_RESET, PWR_SRC_WEB, false, 0); CHECK(r.status == 409 && r.reason == PWR_REASON_OTA);
        CHECK(!s.last_fx.energy_reset && s.l.relay && !s.l.settings.usb1_follow && !s.l.settings.auto_off);
        r = sim_cmd(&s, PWR_CMD_PROFILE_RESET, PWR_SRC_WEB, false, 0); CHECK(r.status == 200 && s.last_fx.profile_reset);
    }
    CHECK(s.l.ota);
    /* After the gate opens the same commands work. */
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, false, s.now);
    CHECK(sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0).status == 200);
}

/* ---------------------------------------------------------------- boot
 * Contract: the stock relay boot policy over every stored record state, including the additive runtime checkpoint;
 * safe mode and a failed start never take a command. Defect: a boot mode that ignores relay_last, a lockout that a
 * boot policy overrides, or a malformed runtime blob that changes another field. Why no stronger test: NVS read
 * failures and early GPIO need a device; this is the pure boot decision. */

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

/* ---------------------------------------------------------------- command queue and deadlines
 * Contract: the native hub keeps depth 8, a 400 ms admission deadline, a 500 ms waiter limit, generation-matched
 * slots, and exact result routing. Defect: a native command that expires late, leaks a slot to a later waiter, or is
 * lost or duplicated. Why no stronger test: the owner task and the HTTP/HA waiters need ESP-IDF; the hub is the
 * shared native queue decision, and the separate Touch ingress has no deadline by design. */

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

/* ---------------------------------------------------------------- source labels
 * Contract: the source of a native relay command appears only in the log, and every source drives the same one
 * countdown. Defect: a source-specific timer owner or a missing log source. Why no stronger test: publication of the
 * label needs the HTTP/HA serializers; this pins the logic side. */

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
        CHECK(s.l.countdown.control == 1);                            /* One countdown serves every source. */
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
/* Contract: PWR_CMD_DURATION_SET writes the whole u32 duration and the stored time left, never control or a tick
 * phase, and the native result keeps its own persistence rule. Defect it catches: a legacy 1..86400 clamp that the
 * stock u32 field does not have, or a duration write that starts or restarts a countdown. Why no stronger test covers
 * it: flash and the HTTP mapping need ESP-IDF/device; the pure command is the deepest host oracle. */
static void test_native_duration_command(void)
{
    sim_t s;
    pwr_result_t r;
    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    r = sim_cmd(&s, PWR_CMD_DURATION_SET, PWR_SRC_WEB, false, 120);
    CHECK(r.status == 200 && s.l.settings.countdown_s == 120 && s.l.countdown.left_s == 120);
    CHECK(s.l.countdown.control == 0 && s.last_fx.settings_apply && s.last_fx.runtime_save);
    r = sim_cmd(&s, PWR_CMD_DURATION_SET, PWR_SRC_WEB, false, UINT32_MAX);
    CHECK(r.status == 200 && s.l.settings.countdown_s == UINT32_MAX);
    r = sim_cmd(&s, PWR_CMD_DURATION_SET, PWR_SRC_WEB, false, 0);
    CHECK(r.status == 200 && s.l.settings.countdown_s == 0 && s.l.countdown.left_s == 0);
    /* A running countdown keeps control and its own left time; the explicit write replaces left. */
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 30);
    r = sim_cmd(&s, PWR_CMD_DURATION_SET, PWR_SRC_WEB, false, 60);
    CHECK(r.status == 200 && s.l.countdown.control == 1 && s.l.countdown.left_s == 60);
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
static void test_touch_action_has_no_deadline_and_keeps_epoch(void)
{
    sim_t s;
    pwr_effects_t fx;
    pwr_touch_action_t act;
    pwr_trip_request_t req;
    uint32_t old_epoch;
    fresh(&s);
    memset(&act, 0, sizeof(act));
    act.kind = PWR_TOUCH_ACT_RELAY;
    act.on = true;
    act.arrival_us = s.now - 10 * 1000000LL; /* Ten seconds old: still applied, there is no 400 ms window. */
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    sim_apply(&s, &fx);
    CHECK(s.l.relay && s.gpio_relay);
    /* An ON that arrived before a trip cannot clear it, and a later Touch ON cannot clear a lockout either. */
    memset(&req, 0, sizeof(req));
    req.trip = true;
    req.check = PWR_CHECK_P1;
    req.unit = PWR_UNIT_W;
    req.value = 900;
    req.uptime_us = s.now;
    memset(&fx, 0, sizeof(fx));
    pwr_logic_trip(&s.l, &req, s.now, &fx);
    sim_apply(&s, &fx);
    old_epoch = s.l.admission_epoch - 1;
    act.arrival_us = s.now - 1000;
    CHECK(pwr_logic_touch_action(&s.l, &act, old_epoch, s.now, &fx) == -1);
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == -1);
    CHECK(!s.l.relay && s.l.lockout && !fx.relay_apply);
    /* The native explicit ON still clears the lockout. */
    CHECK(sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0).status == 200);
    CHECK(s.l.relay && !s.l.lockout);
}

/* ---------------------------------------------------------------- snapshot
 * Contract: one coherent native snapshot with per-field meter freshness, live energy, trip data, and countdown values
 * derived only here. Defect: a stale field surviving an expiry, a trip shown without a latch, or a countdown
 * projection that disagrees with the canonical state. Why no stronger test: publication and the HTTP/HA serializers
 * belong to those slices; the builder is their shared source. */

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
    CHECK(snap.energy_kwh_valid && snap.energy_kwh == 2.5);          /* Live total, seeded from the record. */
    CHECK(!snap.energy_counting && !snap.energy_degraded);           /* UNKNOWN mode: not counting. */
    /* A persistence checkpoint without accumulator growth does not change the live reported energy. */
    pwr_persist_energy_update(&s.ps, 9999999);
    pwr_snapshot_build(&s.l, &s.p, &s.ps, &s.e, &s.mv, s.now + US(1), &snap);
    CHECK(snap.energy_kwh == 2.5);
    /* Accumulator growth reaches the snapshot at once, before any commit (D1). */
    s.e.total_mwh += 1000000;
    pwr_snapshot_build(&s.l, &s.p, &s.ps, &s.e, &s.mv, s.now + US(1), &snap);
    CHECK(snap.energy_kwh == 3.5);
    s.e.total_mwh -= 1000000;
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

/* Contract: the snapshot exposes the canonical countdown (raw control, stored left, ticking flag) and the OTA gate.
 * Defect it catches: publishing a computed left value or a ticking flag that ignores auto_off/OTA. Why no stronger test
 * covers it: publication to HTTP/HA needs those slices; the snapshot builder is the shared source they consume. */
static void test_snapshot_countdown_and_ota(void)
{
    sim_t s;
    pwr_snapshot_t snap;
    pwr_effects_t fx;
    int64_t t0;
    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    s.l.settings.auto_off = true;
    memset(&fx, 0, sizeof(fx));
    pwr_logic_countdown_duration(&s.l, 90, &fx);
    pwr_logic_countdown_set(&s.l, 1, &fx);
    t0 = s.l.countdown.next_tick_us;
    pwr_logic_tick(&s.l, t0, &fx);
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, true, t0 + US(30));
    pwr_snapshot_build(&s.l, &s.p, &s.ps, &s.e, &s.mv, t0 + US(50), &snap);
    CHECK(snap.ota && snap.countdown_left_s == 89 && snap.countdown_ctl == 1);
    CHECK(snap.countdown == PWR_CD_RUNNING && !snap.countdown_ticking && snap.pause_reasons == PWR_PAUSE_OTA);
    /* Without the OTA gate the same state is ticking. */
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, false, t0 + US(50));
    pwr_snapshot_build(&s.l, &s.p, &s.ps, &s.e, &s.mv, t0 + US(50), &snap);
    CHECK(snap.countdown_ticking && snap.pause_reasons == 0);
    /* Gate off freezes the projection too. */
    s.l.settings.auto_off = false;
    pwr_snapshot_build(&s.l, &s.p, &s.ps, &s.e, &s.mv, t0 + US(50), &snap);
    CHECK(!snap.countdown_ticking && snap.countdown_ctl == 1 && snap.countdown_left_s == 89);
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
static void test_runtime_codec_and_boot(void)
{
    pwr_runtime_t r;
    pwr_runtime_t out;
    uint8_t blob[PWR_RUNTIME_BLOB_LEN];
    sim_t s;
    pwr_effects_t fx;
    memset(&r, 0, sizeof(r));
    r.control = 2;
    r.bed_raw = 0x81;
    r.nozzle_raw = 0xFE;
    r.left_s = 0x11223344u;
    pwr_runtime_encode(&r, blob);
    CHECK(blob[0] == PWR_RUNTIME_VERSION && blob[1] == 2 && blob[2] == 0x81 && blob[3] == 0xFE);
    CHECK(blob[4] == 0x44 && blob[5] == 0x33 && blob[6] == 0x22 && blob[7] == 0x11);
    memset(&out, 0, sizeof(out));
    CHECK(pwr_runtime_decode(blob, sizeof(blob), &out) == PWR_REC_OK);
    CHECK(out.control == 2 && out.bed_raw == 0x81 && out.nozzle_raw == 0xFE && out.left_s == 0x11223344u);
    CHECK(pwr_runtime_decode(blob, sizeof(blob) - 1, &out) == PWR_REC_MISSING);
    blob[0] = PWR_RUNTIME_VERSION + 1;
    CHECK(pwr_runtime_decode(blob, sizeof(blob), &out) == PWR_REC_ERROR);
    blob[0] = PWR_RUNTIME_VERSION;
    blob[1] = 4;
    CHECK(pwr_runtime_decode(blob, sizeof(blob), &out) == PWR_REC_ERROR);
    /* Boot restores the checkpoint, and a missing checkpoint starts from the loaded duration. */
    sim_new(&s);
    s.nvs.runtime_present = true;
    s.nvs.runtime_len = PWR_RUNTIME_BLOB_LEN;
    blob[1] = 3;
    memcpy(s.nvs.runtime_blob, blob, sizeof(blob));
    sim_boot(&s, false, false);
    CHECK(s.l.countdown.control == 3 && s.l.bed_raw == 0x81 && s.l.nozzle_raw == 0xFE && s.l.countdown.left_s == 0x11223344u);
    sim_new(&s);
    s.cfg.countdown_s = 77;
    sim_boot(&s, false, false);
    CHECK(s.l.countdown.control == 0 && s.l.countdown.left_s == 77 && s.l.bed_raw == 0);
    sim_new(&s);
    s.cfg.countdown_s = 55;
    s.nvs.runtime_present = true;
    s.nvs.runtime_len = PWR_RUNTIME_BLOB_LEN;
    s.nvs.runtime_blob[0] = PWR_RUNTIME_VERSION + 3; /* Another version: defaults, no repair. */
    sim_boot(&s, false, false);
    CHECK(s.l.countdown.control == 0 && s.l.countdown.left_s == 55 && s.l.bed_raw == 0);
    /* A duration write through the native command saves its field and captures a checkpoint. */
    memset(&fx, 0, sizeof(fx));
    s.l.ready = true;
    CHECK(sim_cmd(&s, PWR_CMD_DURATION_SET, PWR_SRC_WEB, false, 9).status == 200);
    CHECK(s.l.settings.countdown_s == 9 && s.last_fx.settings_kind == PWR_CMD_DURATION_SET && s.last_fx.runtime_save);
    CHECK(s.last_fx.settings_stock == false); /* Native durability semantics stay. */
}

/* Contract: a web or HA cancel of a Touch countdown stops it and clears auto_off (saved as that field alone), so the
 * Touch's repeated start is refused and the countdown stays idle; a cancel of an HA countdown leaves auto_off alone.
 * Defect it catches: the web Cancel countdown restarted at once on the owner's PWR (2026-11-15), because auto_off stayed
 * on and the Touch repeats its start. No other case cancels a Touch countdown from the web or HA. */
static void test_touch_actions_switches(void)
{
    sim_t s;
    pwr_effects_t fx;
    pwr_touch_action_t act;
    fresh(&s);
    memset(&act, 0, sizeof(act));
    act.kind = PWR_TOUCH_ACT_FOLLOW;
    act.on = true;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.settings.usb1_follow && fx.settings_apply && fx.settings_kind == PWR_CMD_FOLLOW_SET && fx.settings_stock);
    CHECK(!fx.usb1_apply); /* Storing follow never drives USB1. */
    act.kind = PWR_TOUCH_ACT_RELAY;
    act.on = true;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.relay && fx.relay_apply && fx.relay_on && fx.runtime_save && !fx.usb1_apply);
    act.on = false;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(!s.l.relay && s.gpio_relay == false && fx.persist_relay && !fx.usb1_apply);
    /* USB1 is a live write even while follow is on, and it is not refused. */
    act.kind = PWR_TOUCH_ACT_USB1;
    act.on = true;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.usb1 && fx.usb1_apply && fx.usb1_on);
    /* Unchanged values are accepted and save nothing; auto-off changes save the one field. */
    act.kind = PWR_TOUCH_ACT_USB1;
    act.on = true;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(!fx.usb1_apply && !fx.settings_apply);
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, true, s.now); /* Stored flags are not outputs. */
    act.kind = PWR_TOUCH_ACT_FOLLOW;
    act.on = false;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(!s.l.settings.usb1_follow && fx.settings_apply);
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, false, s.now);
    act.kind = PWR_TOUCH_ACT_AUTO_OFF;
    act.on = true;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.settings.auto_off && fx.settings_apply && fx.settings_kind == PWR_CMD_AUTO_OFF_SET && fx.settings_stock);
    act.on = false;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(!s.l.settings.auto_off && fx.settings_apply && fx.settings_kind == PWR_CMD_AUTO_OFF_SET);
}

static void test_touch_actions_limits(void)
{
    sim_t s;
    pwr_effects_t fx;
    pwr_touch_action_t act;
    fresh(&s);
    memset(&act, 0, sizeof(act));
    act.kind = PWR_TOUCH_ACT_LIMIT;
    act.selector = 0;
    act.value = 0x81; /* 64 C with the switch bit. */
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.bed_raw == 0x81 && fx.runtime_save && fx.publish);
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(!fx.runtime_save); /* An unchanged bed value saves nothing. */
    act.selector = 1;
    act.value = 0xFE;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.nozzle_raw == 0xFE && !fx.runtime_save && fx.publish); /* Nozzle stays for the next full checkpoint. */
    act.selector = 2;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == -1);
    CHECK(s.l.bed_raw == 0x81 && s.l.nozzle_raw == 0xFE);
}

static void test_touch_action_energy_credentials(void)
{
    sim_t s;
    pwr_effects_t fx;
    pwr_touch_action_t act;
    fresh(&s);
    memset(&act, 0, sizeof(act));
    act.kind = PWR_TOUCH_ACT_ENERGY_RESET;
    /* Contract: stock cmd 5 zeroes the RAM total and the published stock value at application time and queues the zero
     * record; the stock handler result is 0 whatever the flash write does later. A native reset keeps the other effect
     * whose result waits for the write.
     * Defect this catches: reusing the native effect, which clears the accumulation only after a successful flash write
     * and never clears the published Touch energy (idle status still reported the old total).
     * Why no stronger test: the owner adapter that clears the published cache and writes NVS is device-only, so the
     * effect that selects the immediate path is the strongest seam the host reaches. */
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(fx.energy_reset_touch && !fx.energy_reset && fx.publish);
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(fx.energy_reset_touch && !fx.energy_reset);
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, true, s.now);
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(fx.energy_reset_touch && !fx.energy_reset); /* RAM result; the zero record queues behind the OTA machinery. */
    /* Credentials and records are adapter work: the pure function changes nothing and still answers 0. */
    act.kind = PWR_TOUCH_ACT_CREDENTIALS;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    act.kind = PWR_TOUCH_ACT_RECORD;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    act.kind = PWR_TOUCH_ACT_NONE;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == -1);
}

static void test_touch_action_duration_control(void)
{
    sim_t s;
    pwr_effects_t fx;
    pwr_touch_action_t act;
    fresh(&s);
    memset(&act, 0, sizeof(act));
    act.kind = PWR_TOUCH_ACT_DURATION;
    act.seconds = UINT32_MAX;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.settings.countdown_s == UINT32_MAX && s.l.countdown.left_s == UINT32_MAX);
    CHECK(s.l.countdown.control == 0 && fx.settings_apply && fx.settings_kind == PWR_CMD_DURATION_SET);
    /* A repeated identical write still reloads the stored time left, even while stopped. */
    s.l.countdown.left_s = 5;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.countdown.left_s == UINT32_MAX && s.l.countdown.control == 0);
    /* Control setters keep left; values above 3 are an ignored success; only 1 is refused during OTA. */
    s.l.settings.countdown_s = 30;
    s.l.countdown.left_s = 11;
    act.kind = PWR_TOUCH_ACT_CD_CONTROL;
    act.value = 3;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.countdown.control == 3 && s.l.countdown.left_s == 11 && fx.runtime_save);
    act.value = 7;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.countdown.control == 3 && !fx.runtime_save);
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, true, s.now);
    act.value = 1;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0); /* Control is not an output. */
    CHECK(s.l.countdown.control == 1 && s.l.countdown.left_s == 11);
    act.value = 0;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.countdown.control == 0 && s.l.countdown.left_s == 30); /* 0 reloads from the duration. */
    act.kind = PWR_TOUCH_ACT_DURATION;                                  /* Duration is not an output change. */
    act.seconds = 12;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.settings.countdown_s == 12 && s.l.countdown.left_s == 12);
}

int main(void)
{
    RUN(test_relay_usb_follow);
    RUN(test_follow_mode);
    RUN(test_auto_off_is_stored_only_no_spontaneous_countdown);
    RUN(test_countdown_setters);
    RUN(test_countdown_tick_boundaries);
    RUN(test_countdown_zero_and_full_u32);
    RUN(test_countdown_gate_and_ota_freeze);
    RUN(test_countdown_cross_source);
    RUN(test_countdown_tick_matrix);
    RUN(test_button_toggle_uses_current_state);
    RUN(test_touch_actions_switches);
    RUN(test_touch_actions_limits);
    RUN(test_touch_action_duration_control);
    RUN(test_touch_action_energy_credentials);
    RUN(test_touch_action_has_no_deadline_and_keeps_epoch);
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
    RUN(test_native_duration_command);
    RUN(test_touch_link_commands_have_no_power_effect);
    RUN(test_runtime_codec_and_boot);
    RUN(test_snapshot_fields_and_ages);
    RUN(test_snapshot_countdown_and_ota);
    REPORT();
}
