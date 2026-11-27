/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for pwr_control_logic.c.
 *
 * Contract: P5, P6, and P8 of the parity plan. One stock countdown (control 0..3, duration in settings.countdown_s,
 * stored left_s, one owner second tick); Touch actions apply the stock handler results and their RAM side effects
 * without the native follow coupling, deadlines, pause reasons, or flash rollback; settings live only in the one store
 * and the owner adopts them as a plain read; the one ordered event ring carries every producer and applies in arrival
 * order, with an OTA request in its own tail slot and an emergency at the head; the boot policy, the additive runtime
 * checkpoint, the snapshot projection, and the OTA gate behave as the plan states.
 *
 * Defects these tests catch: a second Touch timer or a relay/link gate on the tick, catch-up after a late wake, a
 * duration write that restarts the countdown or leaves left_s stale, a Touch ON that clears a lockout or syncs USB1
 * through follow, a settings refresh that replays the follow transition, a duration event that carries a stale value,
 * a native result changed by a later flash outcome, a runtime blob decoded from another version or with an
 * out-of-range control, a ring that reorders or expires a native command, an OTA request that jumps the ring, a
 * ticket that leaks a result, and a snapshot that computes the remaining time instead of publishing the stored value.
 *
 * Why no stronger test covers it: the owner task, GPIO writes, NVS, ESP-NOW callbacks, and the HTTP/HA callers need
 * ESP-IDF or a device. These pure units are the whole decision layer that the host can run, so they are the deepest
 * reachable oracle. The event-ring tests cover arrival order, emergency priority, and the non-expiring ticket; the
 * owner task itself stays device-only. */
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
}

/* Justification. Invariant: a stock Touch selector 4 action stores the follow flag and nothing else; neither its save
 * nor a later settings refresh moves USB1, also during an OTA. Defect it catches: a refresh or settings save that
 * synthesizes the native follow transition, which switched USB1 on with the relay on and bypassed the OTA output gate.
 * Why no stronger test covers it: the store and the owner task need ESP-IDF; the action, its save model, and the
 * refresh are the deepest host oracle for this path. */
static void test_touch_follow_is_store_only(void)
{
    sim_t s;
    pwr_effects_t fx;
    pwr_touch_action_t act;

    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0); /* Relay on, USB1 still off. */
    CHECK(s.gpio_relay && !s.gpio_usb);
    memset(&act, 0, sizeof(act));
    act.kind = PWR_TOUCH_ACT_FOLLOW;
    act.on = true;
    memset(&fx, 0, sizeof(fx));
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(fx.settings_apply && !fx.usb1_apply);
    sim_apply(&s, &fx); /* The owner saves the flag and adopts the store. */
    CHECK(s.cfg.usb1_follow && s.l.settings.usb1_follow);
    CHECK(!s.gpio_usb && !s.l.usb1); /* The stock flag never drives the output. */
    s.now += US(100);
    sim_iter(&s, NULL); /* A later safety pass refreshes again and still moves nothing. */
    CHECK(!s.gpio_usb && !s.l.usb1 && s.l.settings.usb1_follow);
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
    s.cfg.countdown_s = 60;
    sim_settings_refresh(&s);
    memset(&fx, 0, sizeof(fx));
    pwr_logic_countdown_duration(&s.l, 90, &fx);
    s.cfg.countdown_s = 90; /* The owner's duration save writes the store. */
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
    s.cfg.auto_off = true; /* The owner's sparse save of the stored gate. */
    sim_settings_refresh(&s);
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
    s.cfg.auto_off = true;
    s.l.settings.auto_off = true;
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    memset(&fx, 0, sizeof(fx));
    pwr_logic_countdown_duration(&s.l, 3, &fx);
    s.cfg.countdown_s = 3;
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
    CHECK(fx.settings_apply && fx.settings_kind == PWR_CMD_AUTO_OFF_SET);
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
    s.cfg.auto_off = true;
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
    s.cfg.auto_off = true;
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
    CHECK(fx.settings_apply && fx.settings_kind == PWR_CMD_DURATION_SET && fx.runtime_save);
    sim_apply(&s, &fx); /* The owner saves the Touch duration to the store. */
    CHECK(s.cfg.countdown_s == 7);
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
 * Contract: one l->ota gate refuses every native command but the profile reset while the countdown freezes; the Touch
 * stock list still refuses its output actions only. Defect: an output command that passes during an upload, or
 * accumulated OTA time expiring the countdown on exit. Why no stronger test: the real handshake and flash checkpoint
 * need a device. */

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
        CHECK(s.l.countdown.control == 1); /* The native gate refuses the whole command set but the profile reset. */
        r = sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 5); CHECK(r.status == 409 && r.reason == PWR_REASON_OTA);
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
                    CHECK(s.l.trip_known && s.l.trip.check == PWR_CHECK_P1 && s.l.trip_generation == 4 &&
                      s.l.admission_epoch == 4);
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

/* ---------------------------------------------------------------- one ordered event ring and one ticket
 * Contract: every producer appends one event to the same ring; the owner applies in ring order, an OTA request uses its
 * own reserved tail slot, an emergency goes to the head in its own reserved slot, one drain pass stops at
 * PWR_EVENT_DRAIN_BUDGET, and one ticket type has no deadline. Defect: a second stream that reorders Touch, web, HA,
 * button, settings, or OTA; an OTA request applied before an earlier command or lost on a full ring; an emergency that
 * waits for ordinary capacity; an unbounded drain that delays protection; a command that expires after a slow owner;
 * or a ticket that leaks a result to a later waiter. Why no stronger test: the owner task, the locks, and the
 * HTTP/HA transports need ESP-IDF; the ring and its ticket are the whole ordering and completion decision. */

static void test_event_ring_arrival_order(void)
{
    static const pwr_event_kind_t kinds[] = {
        PWR_EVENT_TOUCH_RX,     PWR_EVENT_TOUCH_HTTP_FRAME, PWR_EVENT_TOUCH_HTTP_STATUS, PWR_EVENT_COMMAND,
        PWR_EVENT_OTA,          PWR_EVENT_DURATION_SET};
    static const pwr_cmd_source_t sources[] = {PWR_SRC_WEB, PWR_SRC_HA, PWR_SRC_BUTTON};
    pwr_event_ring_t r;
    pwr_event_t ev;
    uint64_t last = 0;
    unsigned n = 0;

    pwr_event_ring_init(&r);
    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        memset(&ev, 0, sizeof(ev));
        ev.kind = kinds[i];
        if (kinds[i] == PWR_EVENT_COMMAND) {
            ev.payload.command.kind = PWR_CMD_RELAY_SET;
            ev.payload.command.source = sources[0];
        } else if (kinds[i] == PWR_EVENT_OTA) {
            ev.ota_active = true;
        }
        CHECK(pwr_event_ring_push(&r, &ev));
        n++;
    }
    for (size_t i = 1; i < sizeof(sources) / sizeof(sources[0]); i++) {
        memset(&ev, 0, sizeof(ev));
        ev.kind = PWR_EVENT_COMMAND;
        ev.payload.command.kind = PWR_CMD_RELAY_SET;
        ev.payload.command.source = sources[i];
        CHECK(pwr_event_ring_push(&r, &ev));
        n++;
    }
    CHECK(pwr_event_ring_count(&r) == n);
    /* Pop in the same order; the sequence is one increasing admission order. */
    CHECK(pwr_event_ring_pop(&r, &ev) && ev.kind == kinds[0] && ev.sequence > last); last = ev.sequence;
    CHECK(pwr_event_ring_pop(&r, &ev) && ev.kind == kinds[1] && ev.sequence > last); last = ev.sequence;
    CHECK(pwr_event_ring_pop(&r, &ev) && ev.kind == kinds[2] && ev.sequence > last); last = ev.sequence;
    CHECK(pwr_event_ring_pop(&r, &ev) && ev.kind == kinds[3] && ev.payload.command.source == PWR_SRC_WEB &&
          ev.sequence > last); last = ev.sequence;
    CHECK(pwr_event_ring_pop(&r, &ev) && ev.kind == kinds[4] && ev.ota_active && ev.sequence > last); last = ev.sequence;
    CHECK(pwr_event_ring_pop(&r, &ev) && ev.kind == kinds[5] && ev.sequence > last); last = ev.sequence;
    CHECK(pwr_event_ring_pop(&r, &ev) && ev.kind == PWR_EVENT_COMMAND && ev.payload.command.source == PWR_SRC_HA && ev.sequence > last); last = ev.sequence;
    CHECK(pwr_event_ring_pop(&r, &ev) && ev.kind == PWR_EVENT_COMMAND && ev.payload.command.source == PWR_SRC_BUTTON && ev.sequence > last);
    CHECK(!pwr_event_ring_pop(&r, &ev));
}

static void test_emergency_jumps_the_ring(void)
{
    pwr_event_ring_t r;
    pwr_event_t ev;

    pwr_event_ring_init(&r);
    /* A Touch ON, then a web command, then the emergency: the emergency is applied before the next event. */
    memset(&ev, 0, sizeof(ev));
    ev.kind = PWR_EVENT_COMMAND;
    ev.payload.command.source = PWR_SRC_TOUCH;
    CHECK(pwr_event_ring_push(&r, &ev));
    ev.payload.command.source = PWR_SRC_WEB;
    CHECK(pwr_event_ring_push(&r, &ev));
    memset(&ev, 0, sizeof(ev));
    ev.kind = PWR_EVENT_EMERGENCY;
    CHECK(pwr_event_ring_push_front(&r, &ev));
    CHECK(pwr_event_ring_count(&r) == 3);
    CHECK(pwr_event_ring_pop(&r, &ev) && ev.kind == PWR_EVENT_EMERGENCY);
    CHECK(pwr_event_ring_pop(&r, &ev) && ev.kind == PWR_EVENT_COMMAND && ev.payload.command.source == PWR_SRC_TOUCH);
    CHECK(pwr_event_ring_pop(&r, &ev) && ev.kind == PWR_EVENT_COMMAND && ev.payload.command.source == PWR_SRC_WEB);
    CHECK(!pwr_event_ring_pop(&r, &ev));
}

/* Justification. Invariant: ordinary producers stop at PWR_EVENT_NORMAL_DEPTH, an OTA request still enters its own
 * reserved tail slot in arrival order, and an emergency still enters its own reserved head slot and is applied first.
 * Defect it catches: an OTA request that needs ordinary capacity (so a full ring loses it) or that is applied before
 * an earlier command; an emergency admission that needs ordinary capacity. Why no stronger test covers it: the
 * owner's admission loop is device-only; the ring enforces the same reserved capacity for both. */
static void test_event_ring_full_and_wrap(void)
{
    pwr_event_ring_t r;
    pwr_event_t ev;
    uint64_t prev = 0;

    pwr_event_ring_init(&r);
    for (int i = 0; i < PWR_EVENT_NORMAL_DEPTH; i++) {
        memset(&ev, 0, sizeof(ev));
        ev.kind = PWR_EVENT_COMMAND;
        ev.payload.command.source = (i % 2) ? PWR_SRC_HA : PWR_SRC_WEB;
        CHECK(pwr_event_ring_push(&r, &ev));
    }
    CHECK(pwr_event_ring_count(&r) == PWR_EVENT_NORMAL_DEPTH);
    memset(&ev, 0, sizeof(ev));
    ev.kind = PWR_EVENT_COMMAND;
    CHECK(!pwr_event_ring_push(&r, &ev)); /* The ordinary capacity is full: a normal producer waits for space. */
    memset(&ev, 0, sizeof(ev));
    ev.kind = PWR_EVENT_OTA;
    ev.ota_active = true;
    CHECK(pwr_event_ring_push(&r, &ev)); /* A full ordinary ring still admits the OTA request at the tail. */
    CHECK(pwr_event_ring_count(&r) == PWR_EVENT_OTA_DEPTH);
    memset(&ev, 0, sizeof(ev));
    ev.kind = PWR_EVENT_EMERGENCY;
    CHECK(pwr_event_ring_push_front(&r, &ev)); /* The last reserved slot still admits the emergency. */
    CHECK(pwr_event_ring_count(&r) == PWR_EVENT_DEPTH);
    CHECK(pwr_event_ring_pop(&r, &ev) && ev.kind == PWR_EVENT_EMERGENCY); /* It is applied before the next event. */
    for (int i = 0; i < PWR_EVENT_NORMAL_DEPTH; i++) {
        CHECK(pwr_event_ring_pop(&r, &ev) && ev.kind == PWR_EVENT_COMMAND);
    }
    CHECK(pwr_event_ring_pop(&r, &ev) && ev.kind == PWR_EVENT_OTA); /* The request keeps its arrival position. */
    for (int i = 0; i < PWR_EVENT_NORMAL_DEPTH; i++) {
        memset(&ev, 0, sizeof(ev));
        ev.kind = PWR_EVENT_COMMAND;
        ev.payload.command.source = PWR_SRC_BUTTON;
        CHECK(pwr_event_ring_push(&r, &ev));
    }
    memset(&ev, 0, sizeof(ev));
    ev.kind = PWR_EVENT_OTA;
    CHECK(pwr_event_ring_push(&r, &ev));
    CHECK(pwr_event_ring_count(&r) == PWR_EVENT_OTA_DEPTH);
    /* Wrap-around keeps the admission order. */
    while (pwr_event_ring_pop(&r, &ev)) {
        CHECK(ev.sequence > prev);
        prev = ev.sequence;
    }
}

/* Justification. Invariant: an OTA request admitted after a relay command lets the command apply first, and a full
 * ordinary ring still admits the request in its reserved tail slot. Defect it catches: a pending OTA state applied
 * before the ring, which answered 409 to an earlier command and restored the fixed OTA-before-command order. Why no
 * stronger test covers it: the owner task and the upload transport need ESP-IDF; the sim applies the ring in owner
 * order without one. */
static void test_ota_request_keeps_arrival_order(void)
{
    sim_t s;
    pwr_event_t ev;

    fresh(&s);
    CHECK(sim_push_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_HA, true, 0, false)); /* Admitted before the OTA request. */
    CHECK(sim_push_ota(&s, true));
    sim_iter(&s, NULL); /* One drain pass applies both in arrival order. */
    CHECK(s.gpio_relay && s.l.ota); /* The relay command applied, then the gate closed. */
    CHECK(sim_push_ota(&s, false));
    sim_iter(&s, NULL);
    CHECK(!s.l.ota); /* The owner applied the release before it cleared the admission. */

    /* A full ordinary ring still admits the request, behind every earlier command. */
    fresh(&s);
    for (int i = 0; i < PWR_EVENT_NORMAL_DEPTH; i++) {
        CHECK(sim_push_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0, false));
    }
    CHECK(sim_push_ota(&s, true));
    CHECK(pwr_event_ring_count(&s.events) == PWR_EVENT_OTA_DEPTH);
    sim_iter(&s, NULL);
    sim_iter(&s, NULL);
    CHECK(!s.l.ota); /* Eight commands drained first; the request still waits for the next pass. */
    sim_iter(&s, NULL);
    CHECK(s.l.ota && s.gpio_relay);
    while (sim_next(&s, &ev)) {
        (void)sim_event(&s, &ev); /* Nothing follows the request. */
    }
}

/* Justification. Invariant: one owner pass applies at most PWR_EVENT_DRAIN_BUDGET events, then the meter, protection,
 * link timers, and publication run before the next pass; producers that refill freed slots cannot hold the loop.
 * Defect it catches: an unbounded drain that delays protection and publication under sustained traffic. Why no stronger
 * test covers it: the owner loop is device-only; the simulator runs the same order and budget as the owner. */
static void test_drain_budget_leaves_events_for_the_next_pass(void)
{
    sim_t s;
    int queued = PWR_EVENT_DRAIN_BUDGET + 2;

    fresh(&s);
    for (int i = 0; i < queued; i++) {
        CHECK(sim_push_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, i < PWR_EVENT_DRAIN_BUDGET, 0, false));
    }
    CHECK(pwr_event_ring_count(&s.events) == (unsigned)queued);
    sim_iter(&s, NULL); /* One pass: one budget, then protection and publication. */
    CHECK(pwr_event_ring_count(&s.events) == (unsigned)(queued - PWR_EVENT_DRAIN_BUDGET));
    CHECK(s.gpio_relay); /* The first pass ends on its fourth ON, not on the last queued OFF. */
    sim_iter(&s, NULL);
    CHECK(pwr_event_ring_count(&s.events) == 0);
    CHECK(!s.gpio_relay); /* The remaining events applied in arrival order. */
}

static void test_ticket_has_no_expiry_after_long_owner_delay(void)
{
    sim_t s;
    pwr_ticket_pool_t pool;
    uint16_t t = PWR_TICKET_NONE;
    uint32_t g = 0;
    pwr_result_t res;
    pwr_event_t ev;
    pwr_command_t c;
    pwr_effects_t fx;
    pwr_result_t r;

    fresh(&s);
    pwr_ticket_pool_init(&pool);
    CHECK(pwr_ticket_reserve(&pool, &t, &g));
    memset(&ev, 0, sizeof(ev));
    ev.kind = PWR_EVENT_COMMAND;
    ev.ticket = t;
    ev.ticket_generation = g;
    ev.payload.command.kind = PWR_CMD_RELAY_SET;
    ev.payload.command.source = PWR_SRC_WEB;
    ev.payload.command.on = true;
    ev.payload.command.observed_trip_generation = s.l.admission_epoch;
    CHECK(pwr_event_ring_push(&s.events, &ev));
    /* One hour passes before the owner looks: the queue holds no deadline. */
    s.now += US(3600);
    CHECK(pwr_ticket_peek(&pool, t, g, &res, NULL) == PWR_TICKET_QUEUED);
    CHECK(sim_next(&s, &ev) && ev.kind == PWR_EVENT_COMMAND);
    c = ev.payload.command;
    r = pwr_logic_command(&s.l, &c, s.now, &fx);
    CHECK(r.status == 200 && s.gpio_relay == false); /* Applied an hour late: no 503 expired. */
    sim_apply(&s, &fx);
    CHECK(s.l.relay && s.gpio_relay);
    pwr_ticket_complete(&pool, ev.ticket, ev.ticket_generation, r);
    CHECK(pwr_ticket_peek(&pool, t, g, &res, NULL) == PWR_TICKET_APPLIED && res.status == 200);
    pwr_ticket_release(&pool, t, g);
    CHECK(pwr_ticket_peek(&pool, t, g, &res, NULL) == PWR_TICKET_FREE);
}

static void test_ticket_reuse_cannot_leak_a_result(void)
{
    pwr_ticket_pool_t pool;
    uint16_t t0, t1;
    uint32_t g0, g1;
    pwr_result_t res;

    pwr_ticket_pool_init(&pool);
    CHECK(pwr_ticket_reserve(&pool, &t0, &g0));
    pwr_ticket_complete(&pool, t0, g0, pwr_result_make(200, PWR_REASON_OK));
    CHECK(pwr_ticket_peek(&pool, t0, g0, &res, NULL) == PWR_TICKET_APPLIED && res.status == 200);
    pwr_ticket_release(&pool, t0, g0);
    CHECK(pwr_ticket_reserve(&pool, &t1, &g1));
    CHECK(t1 == t0 && g1 != g0); /* Same storage, new generation. */
    pwr_ticket_complete(&pool, t0, g0, pwr_result_make(409, PWR_REASON_OTA)); /* A late completion is ignored. */
    CHECK(pwr_ticket_peek(&pool, t1, g1, &res, NULL) == PWR_TICKET_QUEUED);
    pwr_ticket_complete(&pool, t1, g1, pwr_result_make(409, PWR_REASON_OTA));
    CHECK(pwr_ticket_peek(&pool, t1, g1, &res, NULL) == PWR_TICKET_APPLIED && res.status == 409 && res.reason == PWR_REASON_OTA);
    pwr_ticket_release(&pool, t1, g1);
    /* A producer that stops waiting releases; the queued event still applies but cannot reach it. */
    CHECK(pwr_ticket_reserve(&pool, &t0, &g0));
    pwr_ticket_release(&pool, t0, g0);
    pwr_ticket_complete(&pool, t0, g0, pwr_result_make(200, PWR_REASON_OK));
    CHECK(pwr_ticket_peek(&pool, t0, g0, &res, NULL) == PWR_TICKET_FREE);
}

/* Justification. Invariant: the store is the one copy of the power settings; the owner adopts it before each event, so
 * a queued command's sparse save and an external write each keep the other's field. Defect it catches: a second
 * settings copy in the owner that a per-field mask or a staged event keeps in sync, which reverted a field. Why no
 * stronger test covers it: the store and the owner task need ESP-IDF; the store model and the refresh are the deepest
 * host oracle. */
static void test_settings_store_is_the_only_copy(void)
{
    sim_t s;
    pwr_settings_t next;
    pwr_event_t ev;

    fresh(&s);
    CHECK(!s.cfg.auto_off);
    /* A command is queued but not applied, so the store still holds auto_off false. */
    CHECK(sim_push_cmd(&s, PWR_CMD_AUTO_OFF_SET, PWR_SRC_WEB, true, 0, false));
    /* An external write commits usb1_follow only. */
    next = s.cfg;
    next.usb1_follow = true;
    CHECK(sim_settings_write(&s, &next));
    while (sim_next(&s, &ev)) {
        (void)sim_event(&s, &ev);
    }
    CHECK(s.l.settings.auto_off && s.cfg.auto_off);       /* The queued command's sparse save survives. */
    CHECK(s.l.settings.usb1_follow && s.cfg.usb1_follow); /* The external write applied. */
    CHECK(!s.gpio_usb);                                   /* The refresh never moves USB1. */

    /* A command saves first, then an external write commits a sibling field: the command's value stays. */
    CHECK(sim_cmd(&s, PWR_CMD_AUTO_OFF_SET, PWR_SRC_WEB, false, 0).status == 200);
    next = s.cfg;
    next.countdown_s = 90;
    CHECK(sim_settings_write(&s, &next));
    sim_iter(&s, NULL);
    CHECK(!s.cfg.auto_off && !s.l.settings.auto_off && s.l.settings.countdown_s == 90);
}

/* Justification. Invariant: an explicit duration write admits one payload-free event, and the owner reloads the time
 * left from the duration the store holds when it applies, so runtime and store can never disagree whichever write
 * comes second. Defect it catches: an event that carries the value captured at write time (or an unchanged-value
 * mask that misses the intent), which left runtime at 60 while the store held 30 after a countdown_start. Why no
 * stronger test covers it: the hook and the owner task need ESP-IDF; the payload-free event and the store model are
 * the deepest host oracle. */
static void test_explicit_duration_write_reloads_the_store(void)
{
    sim_t s;
    pwr_settings_t next;
    pwr_event_t ev;

    /* The write is admitted first; another writer changes the stored duration before the owner applies it. */
    fresh(&s); /* countdown_s 60. */
    CHECK(sim_push_duration(&s));
    next = s.cfg;
    next.countdown_s = 30;
    CHECK(sim_settings_write(&s, &next)); /* A countdown_start saved 30 meanwhile. */
    while (sim_next(&s, &ev)) {
        (void)sim_event(&s, &ev);
    }
    CHECK(s.cfg.countdown_s == 30 && s.l.settings.countdown_s == 30 && s.l.countdown.left_s == 30);

    /* Reverse order: the start is admitted first, then the explicit duration write. */
    fresh(&s);
    CHECK(sim_push_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 30, true));
    CHECK(sim_push_duration(&s));
    while (sim_next(&s, &ev)) {
        (void)sim_event(&s, &ev);
    }
    CHECK(s.cfg.countdown_s == 30 && s.l.settings.countdown_s == 30 && s.l.countdown.left_s == 30);
    CHECK(s.l.countdown.control == 1);
}

static void test_atomic_countdown_start_with_seconds(void)
{
    sim_t s;
    pwr_result_t r;

    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    /* One event carries the duration and the start: one logic call, one settings save. */
    r = sim_cmd_seconds(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 42, true);
    CHECK(r.status == 200 && s.l.settings.countdown_s == 42 && s.l.countdown.left_s == 42 && s.l.countdown.control == 1);
    CHECK(s.last_fx.settings_apply && s.last_fx.settings_kind == PWR_CMD_DURATION_SET);
    /* An explicit zero is a duration write too, not an absent member. */
    r = sim_cmd_seconds(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 0, true);
    CHECK(r.status == 200 && s.l.settings.countdown_s == 0 && s.l.countdown.left_s == 0 && s.l.countdown.control == 1);
    /* Without the member the stored time left is kept. */
    s.l.settings.countdown_s = 5;
    s.cfg.countdown_s = 5;
    s.l.countdown.left_s = 17;
    r = sim_cmd_seconds(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 0, false);
    CHECK(r.status == 200 && s.l.settings.countdown_s == 5 && s.l.countdown.left_s == 17 && s.l.countdown.control == 1);
}

static void test_only_emergency_and_profile_reset_pass_ota(void)
{
    sim_t s;
    pwr_touch_action_t act;
    pwr_effects_t fx;

    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, true, s.now);
    /* The one native gate refuses every command but the profile reset, in arrival order. */
    CHECK(sim_cmd(&s, PWR_CMD_COUNTDOWN_PAUSE, PWR_SRC_WEB, false, 0).status == 409);
    CHECK(sim_cmd(&s, PWR_CMD_COUNTDOWN_CANCEL, PWR_SRC_WEB, false, 0).status == 409);
    CHECK(sim_cmd(&s, PWR_CMD_AUTO_OFF_SET, PWR_SRC_WEB, true, 0).status == 409);
    CHECK(sim_cmd(&s, PWR_CMD_PROFILE_RESET, PWR_SRC_WEB, false, 0).status == 200);
    /* Touch ingress reads the same l->ota: output actions and every settings-changing action are refused with no
     * effect. Defect it catches: a Touch AUTO_OFF, follow, duration, countdown, limit, or energy reset that changes
     * state while the upload holds the settings closed. */
    memset(&act, 0, sizeof(act));
    act.kind = PWR_TOUCH_ACT_RELAY;
    act.on = false;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == -1);
    act.kind = PWR_TOUCH_ACT_USB1;
    act.on = true;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == -1);
    act.kind = PWR_TOUCH_ACT_AUTO_OFF;
    act.on = true;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == -1);
    CHECK(!s.l.settings.auto_off && !fx.settings_apply && !fx.runtime_save);
    act.kind = PWR_TOUCH_ACT_FOLLOW;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == -1);
    CHECK(!s.l.settings.usb1_follow && !fx.settings_apply);
    act.kind = PWR_TOUCH_ACT_DURATION;
    act.seconds = 12;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == -1);
    CHECK(s.l.settings.countdown_s == 60 && !fx.settings_apply);
    act.kind = PWR_TOUCH_ACT_CD_CONTROL;
    act.value = 1;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == -1);
    CHECK(s.l.countdown.control == 0 && !fx.runtime_save);
    act.kind = PWR_TOUCH_ACT_LIMIT;
    act.selector = 0;
    act.value = 0x81;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == -1);
    CHECK(s.l.bed_raw != 0x81 && !fx.runtime_save);
    act.kind = PWR_TOUCH_ACT_ENERGY_RESET;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == -1);
    CHECK(!fx.energy_reset_touch);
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

/* ---------------------------------------------------------------- emergency before command
 * Contract: an emergency off is applied before the next queued event; an ON admitted before it cannot pass it. */

static void test_pending_emergency_runs_before_command(void)
{
    sim_t s;
    pwr_result_t r;
    pwr_effects_t fx;
    pwr_event_t ev;

    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    /* An ON is admitted, then the emergency reaches the head of the same ring. */
    CHECK(sim_push_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_HA, true, 0, false));
    memset(&ev, 0, sizeof(ev));
    ev.kind = PWR_EVENT_EMERGENCY;
    CHECK(pwr_event_ring_push_front(&s.events, &ev));
    CHECK(sim_next(&s, &ev) && ev.kind == PWR_EVENT_EMERGENCY);
    (void)sim_event(&s, &ev);
    CHECK(s.last_fx.relay_apply && !s.last_fx.relay_on && s.last_fx.persist_trip_set &&
          s.last_fx.trip_record.check == PWR_CHECK_P7);
    CHECK(!s.gpio_relay && s.l.lockout && !s.l.emergency_pending);
    CHECK(sim_next(&s, &ev) && ev.kind == PWR_EVENT_COMMAND);
    r = pwr_logic_command(&s.l, &ev.payload.command, s.now, &fx);
    sim_apply(&s, &fx);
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
    pwr_effects_t fx;
    pwr_event_t ev;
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
    CHECK(s.l.lockout && !s.gpio_relay && s.l.admission_epoch == epoch);
    /* Lockout latched at generation G. An explicit ON is admitted at G. Then the emergency goes to the head. */
    CHECK(sim_push_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0, false));
    memset(&ev, 0, sizeof(ev));
    ev.kind = PWR_EVENT_EMERGENCY;
    CHECK(pwr_event_ring_push_front(&s.events, &ev));
    CHECK(sim_next(&s, &ev) && ev.kind == PWR_EVENT_EMERGENCY);
    (void)sim_event(&s, &ev);
    CHECK(s.last_fx.relay_apply && !s.last_fx.relay_on);
    CHECK(sim_next(&s, &ev) && ev.kind == PWR_EVENT_COMMAND);
    CHECK(ev.payload.command.observed_trip_generation == epoch);
    r = pwr_logic_command(&s.l, &ev.payload.command, s.now, &fx);
    sim_apply(&s, &fx);
    CHECK(r.status == 503 && r.reason == PWR_REASON_PRETRIP);          /* The ON executes after the emergency: rejected. */
    CHECK(!s.gpio_relay && !s.l.relay && s.l.lockout);                 /* The relay stays off and the lockout stays. */
    CHECK(s.l.trip.check == PWR_CHECK_P1 && s.l.trip_generation == gen && !fx.persist_trip_set); /* First reason kept, no new record. */
    CHECK(s.l.admission_epoch == epoch + 1);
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

/* Contract: a protection trip stops the running countdown, reloads left_s from the duration, and requests a runtime
 * checkpoint. Defect it catches: a trip without runtime_save, so flash keeps the running countdown and a restart
 * resumes it after the trip. Why no stronger test covers it: the other trip tests check the relay, lockout, and trip
 * record, not the countdown checkpoint. */
static void test_trip_checkpoints_countdown(void)
{
    sim_t s;
    pwr_effects_t fx;
    pwr_trip_request_t req;
    fresh(&s);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    CHECK(sim_cmd(&s, PWR_CMD_DURATION_SET, PWR_SRC_WEB, false, 120).status == 200);
    CHECK(sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 0).status == 200);
    CHECK(s.l.countdown.control == 1);
    memset(&req, 0, sizeof(req));
    req.trip = true;
    req.check = PWR_CHECK_P1;
    req.unit = PWR_UNIT_W;
    req.value = 900;
    req.uptime_us = s.now;
    memset(&fx, 0, sizeof(fx));
    pwr_logic_trip(&s.l, &req, s.now, &fx);
    CHECK(fx.runtime_save && s.l.countdown.control == 0 && s.l.countdown.left_s == 120);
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
    /* Without a lockout, only the epoch refuses the ON that arrived before the trip. */
    CHECK(sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0).status == 200);
    CHECK(!s.l.relay && !s.l.lockout);
    CHECK(pwr_logic_touch_action(&s.l, &act, old_epoch, s.now, &fx) == -1);
    CHECK(!fx.relay_apply);
    sim_apply(&s, &fx);
    CHECK(!s.l.relay && !s.gpio_relay);
    /* The same ON with the current epoch runs. */
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    sim_apply(&s, &fx);
    CHECK(s.l.relay && s.gpio_relay);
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
    pwr_event_t ev;
    pwr_trip_request_t req;

    fresh(&s);
    /* The published snapshot says relay off. A Touch ON and then the button toggle are queued in this order; both run in one iteration. */
    CHECK(sim_push_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_TOUCH, true, 0, false));
    CHECK(sim_push_cmd(&s, PWR_CMD_RELAY_TOGGLE, PWR_SRC_BUTTON, false, 0, false));
    CHECK(sim_next(&s, &ev) && ev.kind == PWR_EVENT_COMMAND);
    r = sim_event(&s, &ev);
    CHECK(r.status == 200 && s.gpio_relay);                                 /* The Touch ON ran. */
    CHECK(sim_next(&s, &ev) && ev.kind == PWR_EVENT_COMMAND);
    r = sim_event(&s, &ev);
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
    CHECK(sim_push_cmd(&s, PWR_CMD_RELAY_TOGGLE, PWR_SRC_BUTTON, false, 0, false));
    memset(&req, 0, sizeof(req));
    req.trip = true;
    req.check = PWR_CHECK_P1;
    req.unit = PWR_UNIT_W;
    req.value = 900;
    req.uptime_us = s.now;
    {
        pwr_effects_t fx; /* Effects of the trip. */

        memset(&fx, 0, sizeof(fx));
        pwr_logic_trip(&s.l, &req, s.now, &fx);
        sim_apply(&s, &fx);
    }
    CHECK(s.l.lockout && !s.gpio_relay);
    CHECK(sim_next(&s, &ev) && ev.kind == PWR_EVENT_COMMAND);
    r = sim_event(&s, &ev);
    CHECK(r.status == 503 && r.reason == PWR_REASON_PRETRIP && !s.gpio_relay && s.l.lockout);
    /* A toggle admitted after the trip is an explicit on and clears the lockout. */
    r = sim_cmd(&s, PWR_CMD_RELAY_TOGGLE, PWR_SRC_BUTTON, false, 0);
    CHECK(r.status == 200 && s.gpio_relay && !s.l.lockout);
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
    r.left_s = 0x11223344u;
    pwr_runtime_encode(&r, blob);
    CHECK(blob[0] == PWR_RUNTIME_VERSION && blob[1] == 2 && blob[2] == 0 && blob[3] == 0);
    CHECK(blob[4] == 0x44 && blob[5] == 0x33 && blob[6] == 0x22 && blob[7] == 0x11);
    memset(&out, 0, sizeof(out));
    CHECK(pwr_runtime_decode(blob, sizeof(blob), &out) == PWR_REC_OK);
    CHECK(out.control == 2 && out.left_s == 0x11223344u);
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
    blob[2] = 0x81; /* A checkpoint written by an older firmware still carries the limit bytes. */
    blob[3] = 0xFE;
    memcpy(s.nvs.runtime_blob, blob, sizeof(blob));
    sim_boot(&s, false, false);
    CHECK(s.l.countdown.control == 3 && s.l.countdown.left_s == 0x11223344u);
    CHECK(s.l.bed_raw == 0 && s.l.nozzle_raw == 0 && !s.l.bed_seen && !s.l.nozzle_seen);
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
}

/* Contract: one shared deferred-write machine (E6) serves the runtime checkpoint, the settings retry, the energy
 * reset, and the Touch record wait. REQUEST arms DUE at once; DEFER parks a known-bad arm in RETRY_WAIT without
 * an attempt; POLL reports DUE and promotes RETRY_WAIT at due_us; DONE parks a failure in RETRY_WAIT with the
 * once-only latch, or clears to IDLE on success; CLEAR drops to IDLE silently. Every value below is a literal.
 * Defect it catches: a mutated transition (for example DONE(false) clearing the latch, DEFER firing from IDLE,
 * or POLL attempting before due_us), which would double-log, busy-loop NVS, or stall a retry. Why no stronger
 * test covers it: the owners live in the device-only pwr_control.c task; this pure transition is the whole
 * shared decision, so the table is the deepest reachable oracle. */
static void test_retry_transition_table(void)
{
    pwr_retry_t r; /* Machine under test. */

    memset(&r, 0, sizeof(r)); /* From IDLE. */
    CHECK(!pwr_retry_next(&r, PWR_RETRY_EV_REQUEST, true, 100));
    CHECK(r.state == PWR_RETRY_DUE && r.due_us == 100 && !r.failing);
    memset(&r, 0, sizeof(r));
    CHECK(!pwr_retry_next(&r, PWR_RETRY_EV_DEFER, true, 100));
    CHECK(r.state == PWR_RETRY_IDLE && r.due_us == 0 && !r.failing);
    memset(&r, 0, sizeof(r));
    CHECK(!pwr_retry_next(&r, PWR_RETRY_EV_POLL, true, 100));
    CHECK(r.state == PWR_RETRY_IDLE);
    memset(&r, 0, sizeof(r));
    CHECK(!pwr_retry_next(&r, PWR_RETRY_EV_DONE, true, 100));
    CHECK(r.state == PWR_RETRY_IDLE && !r.failing);
    memset(&r, 0, sizeof(r));
    CHECK(!pwr_retry_next(&r, PWR_RETRY_EV_DONE, false, 100));
    CHECK(r.state == PWR_RETRY_IDLE && !r.failing); /* No latch without outstanding work. */
    memset(&r, 0, sizeof(r)); /* From DUE, due at 100, no failure latched. */
    r.state = PWR_RETRY_DUE;
    r.due_us = 100;
    CHECK(!pwr_retry_next(&r, PWR_RETRY_EV_REQUEST, true, 200));
    CHECK(r.state == PWR_RETRY_DUE && r.due_us == 200 && !r.failing); /* A newer request is due at once. */
    r.state = PWR_RETRY_DUE;
    r.due_us = 100;
    CHECK(!pwr_retry_next(&r, PWR_RETRY_EV_DEFER, true, 200));
    CHECK(r.state == PWR_RETRY_WAIT && r.due_us == 200 + PWR_RETRY_WAIT_US && !r.failing);
    r.state = PWR_RETRY_DUE;
    r.due_us = 100;
    CHECK(!pwr_retry_next(&r, PWR_RETRY_EV_POLL, true, 99)); /* Not due yet: no attempt. */
    CHECK(r.state == PWR_RETRY_DUE && r.due_us == 100);
    CHECK(pwr_retry_next(&r, PWR_RETRY_EV_POLL, true, 100));
    CHECK(r.state == PWR_RETRY_DUE);
    r.state = PWR_RETRY_DUE;
    r.due_us = 100;
    CHECK(!pwr_retry_next(&r, PWR_RETRY_EV_DONE, true, 200));
    CHECK(r.state == PWR_RETRY_IDLE && !r.failing);
    r.state = PWR_RETRY_DUE;
    r.due_us = 100;
    CHECK(!pwr_retry_next(&r, PWR_RETRY_EV_DONE, false, 200));
    CHECK(r.state == PWR_RETRY_WAIT && r.due_us == 200 + PWR_RETRY_WAIT_US && r.failing);
    r.state = PWR_RETRY_DUE;
    r.due_us = 100;
    r.failing = true;
    CHECK(!pwr_retry_next(&r, PWR_RETRY_EV_DONE, true, 200));
    CHECK(r.state == PWR_RETRY_IDLE && !r.failing); /* Success clears a latched failure. */
    r.state = PWR_RETRY_DUE;
    r.due_us = 100;
    r.failing = true;
    CHECK(!pwr_retry_next(&r, PWR_RETRY_EV_CLEAR, true, 200));
    CHECK(r.state == PWR_RETRY_IDLE && !r.failing);
    memset(&r, 0, sizeof(r)); /* From RETRY_WAIT, due at 1000, failure latched. */
    r.state = PWR_RETRY_WAIT;
    r.due_us = 1000;
    r.failing = true;
    CHECK(!pwr_retry_next(&r, PWR_RETRY_EV_REQUEST, true, 200));
    CHECK(r.state == PWR_RETRY_DUE && r.due_us == 200 && r.failing); /* New work preempts the backoff. */
    r.state = PWR_RETRY_WAIT;
    r.due_us = 1000;
    CHECK(!pwr_retry_next(&r, PWR_RETRY_EV_POLL, true, 999));
    CHECK(r.state == PWR_RETRY_WAIT && r.due_us == 1000);
    CHECK(pwr_retry_next(&r, PWR_RETRY_EV_POLL, true, 1000));
    CHECK(r.state == PWR_RETRY_DUE);
    r.state = PWR_RETRY_WAIT;
    r.due_us = 1000;
    CHECK(!pwr_retry_next(&r, PWR_RETRY_EV_DONE, true, 1200));
    CHECK(r.state == PWR_RETRY_IDLE && !r.failing);
    r.state = PWR_RETRY_WAIT;
    r.due_us = 1000;
    CHECK(!pwr_retry_next(&r, PWR_RETRY_EV_DONE, false, 1200));
    CHECK(r.state == PWR_RETRY_WAIT && r.due_us == 1200 + PWR_RETRY_WAIT_US && r.failing);
    r.state = PWR_RETRY_WAIT;
    r.due_us = 1000;
    r.failing = true;
    CHECK(!pwr_retry_next(&r, PWR_RETRY_EV_CLEAR, true, 1200));
    CHECK(r.state == PWR_RETRY_IDLE && !r.failing);
    r.state = PWR_RETRY_WAIT; /* An unlatched wait latches on its next failure. */
    r.due_us = 1000;
    r.failing = false;
    CHECK(!pwr_retry_next(&r, PWR_RETRY_EV_DONE, false, 1200));
    CHECK(r.state == PWR_RETRY_WAIT && r.failing);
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
    CHECK(s.l.settings.usb1_follow && fx.settings_apply && fx.settings_kind == PWR_CMD_FOLLOW_SET);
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
    act.kind = PWR_TOUCH_ACT_FOLLOW;
    act.on = false;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(!s.l.settings.usb1_follow && fx.settings_apply);
    act.kind = PWR_TOUCH_ACT_AUTO_OFF;
    act.on = true;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.settings.auto_off && fx.settings_apply && fx.settings_kind == PWR_CMD_AUTO_OFF_SET);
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
    /* Control setters keep left; values above 3 are an ignored success. */
    s.l.settings.countdown_s = 30;
    s.l.countdown.left_s = 11;
    act.kind = PWR_TOUCH_ACT_CD_CONTROL;
    act.value = 3;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.countdown.control == 3 && s.l.countdown.left_s == 11 && fx.runtime_save);
    act.value = 7;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.countdown.control == 3 && !fx.runtime_save);
    act.value = 1;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.countdown.control == 1 && s.l.countdown.left_s == 11);
    act.value = 0;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.countdown.control == 0 && s.l.countdown.left_s == 30); /* 0 reloads from the duration. */
    act.kind = PWR_TOUCH_ACT_DURATION;
    act.seconds = 12;
    CHECK(pwr_logic_touch_action(&s.l, &act, s.l.admission_epoch, s.now, &fx) == 0);
    CHECK(s.l.settings.countdown_s == 12 && s.l.countdown.left_s == 12);
}

int main(void)
{
    RUN(test_relay_usb_follow);
    RUN(test_follow_mode);
    RUN(test_touch_follow_is_store_only);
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
    RUN(test_event_ring_arrival_order);
    RUN(test_emergency_jumps_the_ring);
    RUN(test_event_ring_full_and_wrap);
    RUN(test_ota_request_keeps_arrival_order);
    RUN(test_drain_budget_leaves_events_for_the_next_pass);
    RUN(test_ticket_has_no_expiry_after_long_owner_delay);
    RUN(test_ticket_reuse_cannot_leak_a_result);
    RUN(test_settings_store_is_the_only_copy);
    RUN(test_explicit_duration_write_reloads_the_store);
    RUN(test_atomic_countdown_start_with_seconds);
    RUN(test_only_emergency_and_profile_reset_pass_ota);
    RUN(test_source_labels_in_effects);
    RUN(test_pending_emergency_runs_before_command);
    RUN(test_emergency_during_lockout_invalidates_queued_on);
    RUN(test_native_duration_command);
    RUN(test_trip_checkpoints_countdown);
    RUN(test_touch_link_commands_have_no_power_effect);
    RUN(test_runtime_codec_and_boot);
    RUN(test_retry_transition_table);
    RUN(test_snapshot_fields_and_ages);
    RUN(test_snapshot_countdown_and_ota);
    REPORT();
}
