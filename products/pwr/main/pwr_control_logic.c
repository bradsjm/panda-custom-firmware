/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure control logic. See pwr_control_logic.h.
 * Owner: PWR logic.
 */
#include <math.h>
#include <string.h>

#include "pwr_control_logic.h"

/** Longest countdown in seconds. */
#define PWR_COUNTDOWN_MAX_S 86400

/** Returns a result with status and reason. */
pwr_result_t pwr_result_make(uint16_t status, pwr_reason_t reason)
{
    pwr_result_t r; /* Result. */

    r.status = status;
    r.reason = reason;
    return r;
}

/** Returns true when the owner must flush before it reports the result. */
bool pwr_command_commit_first(pwr_result_t result, const pwr_effects_t *fx)
{
    return result.status == 200 && fx->persist_relay;
}

/** Returns the result after the effects and the due writes. */
pwr_result_t pwr_command_final_result(pwr_result_t result, const pwr_effects_t *fx, bool relay_off_ok,
                                      bool energy_ok, bool settings_ok)
{
    if (result.status != 200) {
        return result;
    }
    if (fx->persist_relay && !fx->relay_on && !relay_off_ok) {
        return pwr_result_make(503, PWR_REASON_PERSIST_FAILED);
    }
    if (fx->energy_reset && !energy_ok) {
        return pwr_result_make(503, PWR_REASON_PERSIST_FAILED);
    }
    if (fx->settings_apply && !settings_ok) {
        return pwr_result_make(503, PWR_REASON_PERSIST_FAILED);
    }
    return result;
}

/* ------------------------------------------------------------------------------------------
 * Boot
 * ---------------------------------------------------------------------------------------- */

/** Initializes the logic and applies the boot policy into boot_effects. */
void pwr_logic_init(pwr_logic_t *l, const pwr_settings_t *settings, const pwr_boot_records_t *r, int64_t now_us)
{
    bool want_on = false; /* Relay level the boot policy asks for. */

    (void)now_us;
    memset(l, 0, sizeof(*l));
    l->settings = *settings;
    l->ready = !(r->safe_mode || r->init_failed);
    l->cd = PWR_CD_IDLE;
    if (r->trip_state == PWR_REC_OK) {
        l->lockout = true;
        l->trip = r->trip;
        l->trip_known = true;
        l->trip_generation = r->trip.generation;
        l->admission_epoch = r->trip.generation;
    } else if (r->trip_state == PWR_REC_ERROR) {
        /* An unreadable record is a lockout of unknown cause: fail closed. */
        l->lockout = true;
        l->trip.generation = 1;
        l->trip.check = PWR_CHECK_P4;
        l->trip.unit = PWR_UNIT_NONE;
        l->trip_known = false;
        l->trip_generation = 1;
        l->admission_epoch = 1;
    }
    if (!l->ready) {
        return; /* Safe mode and a failed start leave the early output state alone and take no command. */
    }
    switch (settings->relay_boot) {
    case PWR_BOOT_ON:
        want_on = true;
        break;
    case PWR_BOOT_LAST:
        want_on = r->relay_last_state == PWR_REC_OK && r->relay_last_on;
        break;
    case PWR_BOOT_OFF:
    default:
        want_on = false;
        break;
    }
    if (l->lockout) {
        want_on = false; /* The lockout overrides every relay_boot value. */
    }
    l->relay = want_on;
    l->boot_effects.relay_apply = true;
    l->boot_effects.relay_on = want_on;
    if (settings->usb1_follow) {
        l->usb1 = want_on;
        l->boot_effects.usb1_apply = true;
        l->boot_effects.usb1_on = want_on;
    }
    l->boot_effects.publish = true;
    /* No persist flag: restoring the old state must not manufacture a newer user state. */
}

/* ------------------------------------------------------------------------------------------
 * Countdown and pause
 * ---------------------------------------------------------------------------------------- */

/** Returns the pause reasons that apply to the current countdown owner. */
uint32_t pwr_logic_effective_pause(const pwr_logic_t *l)
{
    uint32_t mask = PWR_PAUSE_OTA; /* Reasons that apply to every countdown. */

    if (l->cd_source == PWR_SRC_TOUCH) {
        mask |= PWR_PAUSE_TOUCH_LOST | PWR_PAUSE_TOUCH_CMD; /* A Touch link only pauses a countdown the Touch started. */
    }
    return l->pause_reasons & mask;
}

/** Returns the remaining countdown time in microseconds, or -1 when idle. */
int64_t pwr_logic_countdown_left_us(const pwr_logic_t *l, int64_t now_us)
{
    int64_t left; /* Remaining time. */

    if (l->cd == PWR_CD_IDLE) {
        return -1;
    }
    left = l->cd_remaining_us;
    if (l->cd == PWR_CD_RUNNING) {
        left -= now_us - l->cd_run_start_us;
    }
    return left < 0 ? 0 : left;
}

/** Re-evaluates a countdown against the effective pause reasons. */
static void countdown_sync(pwr_logic_t *l, int64_t now_us)
{
    bool paused = pwr_logic_effective_pause(l) != 0; /* True when a reason holds the countdown. */

    if (l->cd == PWR_CD_RUNNING && paused) {
        l->cd_remaining_us = pwr_logic_countdown_left_us(l, now_us);
        l->cd = PWR_CD_PAUSED;
    } else if (l->cd == PWR_CD_PAUSED && !paused) {
        l->cd = PWR_CD_RUNNING;
        l->cd_run_start_us = now_us;
    }
}

/**
 * Restarts a running or paused Touch countdown with the new duration when countdown_s changed, from any source. A paused
 * countdown keeps its pause reasons and holds the new full duration. The same value again (the Touch repeats cmd 4)
 * changes nothing. An API or Home Assistant countdown has its own length and keeps running. Returns true on a restart.
 */
static bool countdown_restart_on_duration(pwr_logic_t *l, uint32_t old_s, int64_t now_us)
{
    if (l->cd == PWR_CD_IDLE || l->cd_source != PWR_SRC_TOUCH || l->settings.countdown_s == old_s) {
        return false;
    }
    l->cd_remaining_us = (int64_t)l->settings.countdown_s * 1000000;
    l->cd_run_start_us = now_us;
    return true;
}

/** Sets or clears pause reason bits. */
void pwr_logic_pause(pwr_logic_t *l, uint32_t reason, bool set, int64_t now_us)
{
    if (set) {
        l->pause_reasons |= reason;
    } else {
        l->pause_reasons &= ~reason;
    }
    l->ota = (l->pause_reasons & PWR_PAUSE_OTA) != 0;
    countdown_sync(l, now_us);
}

/* ------------------------------------------------------------------------------------------
 * Trip
 * ---------------------------------------------------------------------------------------- */

/** Converts a value to thousandths with saturation. */
static int32_t to_milli(double v)
{
    double m = v * 1000.0; /* Scaled value. */

    if (!(m > -2147483648.0)) {
        return INT32_MIN;
    }
    if (!(m < 2147483647.0)) {
        return INT32_MAX;
    }
    return (int32_t)lround(m);
}

/** Latches a trip and records the effects. */
void pwr_logic_trip(pwr_logic_t *l, const pwr_trip_request_t *req, int64_t now_us, pwr_effects_t *fx)
{
    bool was_on = l->relay;      /* Relay level before the trip. */
    bool new_latch = !l->lockout; /* True when this trip creates the latch. */

    (void)now_us;
    l->relay = false;
    fx->relay_apply = true;
    fx->relay_on = false;
    if (l->settings.usb1_follow) {
        l->usb1 = false;
        fx->usb1_apply = true;
        fx->usb1_on = false;
    }
    if (new_latch) {
        l->lockout = true;
        l->trip_generation++;
        l->admission_epoch++;
        memset(&l->trip, 0, sizeof(l->trip));
        l->trip.generation = l->trip_generation;
        l->trip.check = req->check;
        l->trip.unit = req->unit;
        l->trip.value_milli = to_milli(req->value);
        l->trip.uptime_s = req->uptime_us > 0 ? (uint32_t)(req->uptime_us / 1000000) : 0;
        l->trip_known = true;
        fx->persist_trip_set = true;
        fx->trip_record = l->trip;
        fx->log = PWR_LOG_TRIP;
    }
    l->cd = PWR_CD_IDLE;
    if (was_on || new_latch) {
        fx->persist_relay = true;
    }
    fx->publish = true;
}

/** Requests an emergency trip. */
void pwr_logic_emergency_request(pwr_logic_t *l)
{
    l->emergency_pending = true;
}

/** Processes a pending emergency into fx. Returns true when one was processed. */
static bool service_emergency(pwr_logic_t *l, int64_t now_us, pwr_effects_t *fx)
{
    pwr_trip_request_t req; /* P7 request. */

    if (!l->emergency_pending) {
        return false;
    }
    l->emergency_pending = false;
    if (l->lockout) {
        l->admission_epoch++; /* No new latch, so the first reason stays. A command admitted before this emergency must still not run. */
    }
    memset(&req, 0, sizeof(req));
    req.trip = true;
    req.check = PWR_CHECK_P7;
    req.unit = PWR_UNIT_NONE;
    req.uptime_us = now_us;
    pwr_logic_trip(l, &req, now_us, fx);
    return true;
}

/* ------------------------------------------------------------------------------------------
 * Commands
 * ---------------------------------------------------------------------------------------- */

/** Switches the relay and records the effects. */
static void relay_to(pwr_logic_t *l, bool on, pwr_cmd_source_t source, pwr_effects_t *fx)
{
    l->relay = on;
    fx->relay_apply = true;
    fx->relay_on = on;
    if (l->settings.usb1_follow) {
        l->usb1 = on;
        fx->usb1_apply = true;
        fx->usb1_on = on;
    }
    if (!on) {
        l->cd = PWR_CD_IDLE; /* Relay off cancels the countdown. */
    }
    fx->persist_relay = true;
    fx->publish = true;
    fx->log = PWR_LOG_RELAY;
    fx->log_source = source;
    fx->log_on = on;
}

/** Executes a relay_set command. */
static pwr_result_t do_relay_set(pwr_logic_t *l, const pwr_command_t *cmd, pwr_effects_t *fx)
{
    bool clearing = false; /* True when this ON clears a lockout. */

    if (l->ota) {
        return pwr_result_make(409, PWR_REASON_OTA);
    }
    if (cmd->on && cmd->observed_trip_generation != l->admission_epoch) {
        return pwr_result_make(503, PWR_REASON_PRETRIP); /* Admitted before a trip: it cannot clear that trip. */
    }
    if (cmd->on) {
        if (l->lockout) {
            clearing = true;
            l->lockout = false;
            fx->persist_trip_clear = true;
            fx->trip_clear_generation = l->trip_generation;
        }
        if (clearing || !l->relay) {
            relay_to(l, true, cmd->source, fx);
            if (clearing) {
                fx->log = PWR_LOG_TRIP_CLEAR;
            }
        }
    } else if (l->relay) {
        relay_to(l, false, cmd->source, fx);
    }
    return pwr_result_make(200, PWR_REASON_OK);
}

/** Saves a settings change as an effect. */
static void settings_to_fx(const pwr_logic_t *l, pwr_effects_t *fx)
{
    fx->settings_apply = true;
    fx->settings = l->settings;
    fx->publish = true;
}

/** Ends a countdown that the Touch started: idle, and the Touch command pause reason is dropped. */
static void touch_countdown_end(pwr_logic_t *l)
{
    l->cd = PWR_CD_IDLE;
    l->pause_reasons &= ~PWR_PAUSE_TOUCH_CMD;
}

/**
 * Executes a Touch countdown start (cmd 2 selector 2 value 1, decoded from the stock image). It needs auto_off. It resumes a
 * countdown that the Touch paused, and starts a Touch-owned countdown of the configured countdown_s otherwise. A countdown
 * of another producer is left alone, and a running Touch countdown is not restarted.
 */
static pwr_result_t do_touch_cd_start(pwr_logic_t *l, int64_t now_us, pwr_effects_t *fx)
{
    if (l->ota) {
        return pwr_result_make(409, PWR_REASON_OTA);
    }
    if (!l->settings.auto_off) {
        return pwr_result_make(409, PWR_REASON_AUTO_OFF_OFF);
    }
    if (l->cd != PWR_CD_IDLE) {
        if (l->cd_source != PWR_SRC_TOUCH) {
            return pwr_result_make(409, PWR_REASON_COUNTDOWN_OTHER);
        }
        if ((l->pause_reasons & PWR_PAUSE_TOUCH_CMD) != 0) {
            pwr_logic_pause(l, PWR_PAUSE_TOUCH_CMD, false, now_us); /* Resume with the remaining time. */
            fx->publish = true;
        }
        return pwr_result_make(200, PWR_REASON_OK);
    }
    if (!l->relay) {
        return pwr_result_make(409, PWR_REASON_RELAY_OFF);
    }
    l->pause_reasons &= ~PWR_PAUSE_TOUCH_CMD;
    l->cd_source = PWR_SRC_TOUCH;
    l->cd_remaining_us = (int64_t)l->settings.countdown_s * 1000000; /* Seconds; the stock counts 0.1 s ticks (bench item). */
    l->cd_run_start_us = now_us;
    l->cd = PWR_CD_RUNNING;
    countdown_sync(l, now_us);
    fx->publish = true;
    return pwr_result_make(200, PWR_REASON_OK);
}

/** Executes one command. */
pwr_result_t pwr_logic_command(pwr_logic_t *l, const pwr_command_t *cmd, int64_t now_us, pwr_effects_t *fx)
{
    pwr_result_t res = pwr_result_make(200, PWR_REASON_OK); /* Result. */

    memset(fx, 0, sizeof(*fx));
    if (!l->ready) {
        return pwr_result_make(503, PWR_REASON_NOT_READY);
    }
    service_emergency(l, now_us, fx); /* A requested trip goes first. */
    if (now_us >= cmd->deadline_us) {
        return pwr_result_make(503, PWR_REASON_EXPIRED);
    }
    switch (cmd->kind) {
    case PWR_CMD_RELAY_SET:
        res = do_relay_set(l, cmd, fx);
        break;
    case PWR_CMD_RELAY_TOGGLE: {
        /* The target comes from the owner state now, not from a snapshot that an earlier command or a trip may have outdated.
         * Every relay_set gate applies: the OTA gate, and the trip epoch for the ON direction (a toggle admitted before a trip
         * cannot clear it). */
        pwr_command_t as_set = *cmd; /* The same command as a relay_set with the computed target. */

        as_set.kind = PWR_CMD_RELAY_SET;
        as_set.on = !l->relay;
        res = do_relay_set(l, &as_set, fx);
        break;
    }
    case PWR_CMD_USB1_SET:
        if (l->ota) {
            res = pwr_result_make(409, PWR_REASON_OTA);
        } else if (l->settings.usb1_follow) {
            res = pwr_result_make(409, PWR_REASON_FOLLOW);
        } else if (l->usb1 != cmd->on) {
            l->usb1 = cmd->on;
            fx->usb1_apply = true;
            fx->usb1_on = cmd->on;
            fx->publish = true;
        }
        break;
    case PWR_CMD_FOLLOW_SET:
        if (l->ota) {
            res = pwr_result_make(409, PWR_REASON_OTA);
            break;
        }
        l->settings.usb1_follow = cmd->on;
        if (cmd->on && l->usb1 != l->relay) {
            l->usb1 = l->relay;
            fx->usb1_apply = true;
            fx->usb1_on = l->relay;
        }
        settings_to_fx(l, fx);
        break;
    case PWR_CMD_AUTO_OFF_SET:
        if (l->ota) {
            res = pwr_result_make(409, PWR_REASON_OTA);
            break;
        }
        l->settings.auto_off = cmd->on;
        if (!cmd->on && l->cd != PWR_CD_IDLE && l->cd_source == PWR_SRC_TOUCH) {
            touch_countdown_end(l); /* Stock parity: auto-off off stops a countdown that the Touch started. */
        }
        settings_to_fx(l, fx);
        break;
    case PWR_CMD_TOUCH_CD_START:
        res = do_touch_cd_start(l, now_us, fx);
        break;
    case PWR_CMD_TOUCH_CD_PAUSE:
        if (l->ota) {
            res = pwr_result_make(409, PWR_REASON_OTA);
        } else if (l->cd != PWR_CD_IDLE && l->cd_source == PWR_SRC_TOUCH) {
            pwr_logic_pause(l, PWR_PAUSE_TOUCH_CMD, true, now_us); /* The remaining time is kept. */
            fx->publish = true;
        }
        break;
    case PWR_CMD_TOUCH_CD_CANCEL:
        if (l->ota) {
            res = pwr_result_make(409, PWR_REASON_OTA);
        } else if (l->cd != PWR_CD_IDLE && l->cd_source == PWR_SRC_TOUCH) {
            touch_countdown_end(l);
            fx->publish = true;
        }
        break;
    case PWR_CMD_COUNTDOWN_START:
        if (l->ota) {
            res = pwr_result_make(409, PWR_REASON_OTA);
        } else if (cmd->seconds < 1 || cmd->seconds > PWR_COUNTDOWN_MAX_S) {
            res = pwr_result_make(400, PWR_REASON_BAD_INPUT);
        } else if (!l->relay) {
            res = pwr_result_make(409, PWR_REASON_RELAY_OFF);
        } else {
            l->cd_source = cmd->source;
            l->cd_remaining_us = (int64_t)cmd->seconds * 1000000;
            l->cd_run_start_us = now_us;
            l->cd = PWR_CD_RUNNING;
            countdown_sync(l, now_us);
            fx->publish = true;
        }
        break;
    case PWR_CMD_COUNTDOWN_CANCEL:
        if (l->ota) {
            res = pwr_result_make(409, PWR_REASON_OTA);
        } else if (l->cd != PWR_CD_IDLE) {
            bool touch_owned = l->cd_source == PWR_SRC_TOUCH; /* True when the Touch started this countdown. */

            touch_countdown_end(l);
            fx->publish = true;
            if (touch_owned && l->settings.auto_off) {
                /* The Touch repeats its start while auto-off is on, so a cancel of its countdown also clears auto-off,
                 * as the Touch's own cancel does. Saved as that one field. */
                l->settings.auto_off = false;
                settings_to_fx(l, fx);
                fx->settings_auto_off_only = true;
            }
        }
        break;
    case PWR_CMD_ENERGY_RESET:
        if (l->ota) {
            res = pwr_result_make(409, PWR_REASON_OTA);
        } else {
            fx->energy_reset = true;
            fx->publish = true;
        }
        break;
    case PWR_CMD_PROFILE_RESET:
        fx->profile_reset = true;
        fx->publish = true;
        break;
    case PWR_CMD_DURATION_SET:
        if (l->ota) {
            res = pwr_result_make(409, PWR_REASON_OTA);
        } else if (cmd->seconds < 1 || cmd->seconds > PWR_COUNTDOWN_MAX_S) {
            res = pwr_result_make(400, PWR_REASON_BAD_INPUT);
        } else {
            uint32_t old_s = l->settings.countdown_s; /* Duration before the change. */
            l->settings.countdown_s = cmd->seconds;
            settings_to_fx(l, fx); /* The duration never starts a countdown, but it restarts a running one. */
            if (countdown_restart_on_duration(l, old_s, now_us)) {
                fx->publish = true;
            }
        }
        break;
    case PWR_CMD_TOUCH_BIND_START:
    case PWR_CMD_TOUCH_UNBIND:
        if (l->ota) {
            res = pwr_result_make(409, PWR_REASON_OTA); /* The owner executes the link change after a 200. */
        }
        break;
    default:
        res = pwr_result_make(404, PWR_REASON_UNKNOWN);
        break;
    }
    return res;
}

/** Runs the time rules. */
void pwr_logic_tick(pwr_logic_t *l, int64_t now_us, pwr_effects_t *fx)
{
    memset(fx, 0, sizeof(*fx));
    if (!l->ready) {
        return;
    }
    service_emergency(l, now_us, fx);
    if (l->cd == PWR_CD_RUNNING && pwr_logic_countdown_left_us(l, now_us) == 0) {
        bool touch_owned = l->cd_source == PWR_SRC_TOUCH; /* True when the Touch started this countdown. */

        l->cd = PWR_CD_IDLE;
        l->pause_reasons &= ~PWR_PAUSE_TOUCH_CMD;
        if (l->relay) {
            relay_to(l, false, PWR_SRC_AUTO, fx);
            fx->log = PWR_LOG_COUNTDOWN;
        } else {
            fx->publish = true;
        }
        if (touch_owned && l->settings.auto_off) {
            /* Stock parity: a finished Touch countdown clears auto-off, so the Touch shows it off. Saved as that one field. */
            l->settings.auto_off = false;
            settings_to_fx(l, fx);
            fx->settings_auto_off_only = true;
        }
    }
}

/** Applies a changed settings record. */
void pwr_logic_apply_settings(pwr_logic_t *l, const pwr_settings_t *settings, int64_t now_us, pwr_effects_t *fx)
{
    uint32_t old_s = l->settings.countdown_s; /* Duration before the change. */

    memset(fx, 0, sizeof(*fx));
    l->settings = *settings;
    if (countdown_restart_on_duration(l, old_s, now_us)) {
        fx->publish = true; /* A web or Home Assistant duration change restarts a Touch countdown too. */
    }
    if (settings->usb1_follow && l->ready && l->usb1 != l->relay) {
        l->usb1 = l->relay;
        fx->usb1_apply = true;
        fx->usb1_on = l->relay;
        fx->publish = true;
    }
}

/* ------------------------------------------------------------------------------------------
 * Queue and completion slots
 * ---------------------------------------------------------------------------------------- */

/** Clears the hub. */
void pwr_hub_init(pwr_hub_t *h)
{
    memset(h, 0, sizeof(*h));
}

/** Sets the trip generation that new admissions observe. */
void pwr_hub_set_trip_generation(pwr_hub_t *h, uint32_t generation)
{
    h->trip_generation = generation;
}

/** Frees a slot and invalidates tickets. */
static void slot_free(pwr_slot_t *s)
{
    s->phase = PWR_SLOT_FREE;
    s->waiter = false;
    s->generation++;
}

/** Reserves a slot for a waiting producer. */
bool pwr_hub_reserve(pwr_hub_t *h, uint16_t *slot, uint32_t *generation)
{
    unsigned i; /* Slot index. */

    for (i = 0; i < PWR_SLOT_COUNT; i++) {
        if (h->slots[i].phase == PWR_SLOT_FREE) {
            h->slots[i].phase = PWR_SLOT_RESERVED;
            h->slots[i].waiter = true;
            *slot = (uint16_t)i;
            *generation = h->slots[i].generation;
            return true;
        }
    }
    return false;
}

/** Releases a reservation or the waiter reference of a slot. */
void pwr_hub_release(pwr_hub_t *h, uint16_t slot, uint32_t generation)
{
    pwr_slot_t *s; /* Slot. */

    if (slot >= PWR_SLOT_COUNT || h->slots[slot].generation != generation) {
        return;
    }
    s = &h->slots[slot];
    if (s->phase == PWR_SLOT_RESERVED || s->phase == PWR_SLOT_DONE) {
        slot_free(s);
    } else if (s->phase != PWR_SLOT_FREE) {
        s->waiter = false; /* Queued or executing: the owner still references the slot. */
    }
}

/** Admits a command. */
bool pwr_hub_submit(pwr_hub_t *h, pwr_cmd_kind_t kind, pwr_cmd_source_t source, bool on, uint32_t seconds,
                    int64_t now_us, uint16_t slot, uint32_t generation, pwr_result_t *rejected)
{
    pwr_command_t *c; /* New queue entry. */
    bool use_slot = slot != PWR_SLOT_NONE; /* True when a waiter holds a reserved slot. */

    if (use_slot && (slot >= PWR_SLOT_COUNT || h->slots[slot].generation != generation ||
                     h->slots[slot].phase != PWR_SLOT_RESERVED)) {
        *rejected = pwr_result_make(503, PWR_REASON_BUSY);
        return false;
    }
    if (h->q_count >= PWR_QUEUE_DEPTH) {
        *rejected = pwr_result_make(503, PWR_REASON_BUSY);
        if (use_slot) {
            slot_free(&h->slots[slot]);
        }
        return false;
    }
    c = &h->q[(h->q_head + h->q_count) % PWR_QUEUE_DEPTH];
    memset(c, 0, sizeof(*c));
    c->kind = kind;
    c->source = source;
    c->on = on;
    c->seconds = seconds;
    c->queued_at_us = now_us;
    c->deadline_us = now_us + PWR_CMD_DEADLINE_US;
    c->admission_sequence = ++h->next_sequence;
    c->observed_trip_generation = h->trip_generation;
    c->completion_slot_id = slot;
    c->completion_generation = generation;
    h->q_count++;
    if (use_slot) {
        h->slots[slot].phase = PWR_SLOT_QUEUED;
    }
    return true;
}

/** Completes the slot of a command with result. */
static void slot_complete(pwr_hub_t *h, const pwr_command_t *c, pwr_result_t result)
{
    pwr_slot_t *s; /* Slot of the command. */

    if (c->completion_slot_id == PWR_SLOT_NONE || c->completion_slot_id >= PWR_SLOT_COUNT) {
        return;
    }
    s = &h->slots[c->completion_slot_id];
    if (s->generation != c->completion_generation || (s->phase != PWR_SLOT_QUEUED && s->phase != PWR_SLOT_EXECUTING)) {
        return;
    }
    if (s->waiter) {
        s->result = result;
        s->phase = PWR_SLOT_DONE;
    } else {
        slot_free(s); /* The waiter left: reclaim after completion. */
    }
}

/** Pops the next command that has not expired. */
bool pwr_hub_next(pwr_hub_t *h, int64_t now_us, pwr_command_t *out)
{
    pwr_command_t c; /* Popped command. */

    while (h->q_count > 0) {
        c = h->q[h->q_head];
        h->q_head = (uint8_t)((h->q_head + 1u) % PWR_QUEUE_DEPTH);
        h->q_count--;
        if (now_us >= c.deadline_us) {
            slot_complete(h, &c, pwr_result_make(503, PWR_REASON_EXPIRED));
            continue;
        }
        if (c.completion_slot_id != PWR_SLOT_NONE && c.completion_slot_id < PWR_SLOT_COUNT &&
            h->slots[c.completion_slot_id].generation == c.completion_generation) {
            h->slots[c.completion_slot_id].phase = PWR_SLOT_EXECUTING;
        }
        *out = c;
        return true;
    }
    return false;
}

/** Completes the command the owner executed. */
void pwr_hub_finish(pwr_hub_t *h, const pwr_command_t *cmd, pwr_result_t result)
{
    slot_complete(h, cmd, result);
}

/** Polls the waiter of a submitted command. */
pwr_wait_t pwr_hub_wait(pwr_hub_t *h, uint16_t slot, uint32_t generation, int64_t queued_at_us, int64_t now_us,
                        pwr_result_t *out)
{
    pwr_slot_t *s; /* Slot. */

    if (slot >= PWR_SLOT_COUNT || h->slots[slot].generation != generation || h->slots[slot].phase == PWR_SLOT_FREE) {
        *out = pwr_result_make(503, PWR_REASON_EXPIRED);
        return PWR_WAIT_STALE;
    }
    s = &h->slots[slot];
    if (s->phase == PWR_SLOT_DONE) {
        *out = s->result;
        slot_free(s);
        return PWR_WAIT_DONE;
    }
    if (now_us - queued_at_us >= PWR_CMD_WAIT_US) {
        s->waiter = false; /* The waiter leaves; the owner still owns the storage. */
        *out = s->phase == PWR_SLOT_EXECUTING ? pwr_result_make(202, PWR_REASON_PENDING)
                                              : pwr_result_make(503, PWR_REASON_EXPIRED);
        return PWR_WAIT_TIMEOUT;
    }
    return PWR_WAIT_PENDING;
}

/** Returns the number of slots in use. */
unsigned pwr_hub_slots_used(const pwr_hub_t *h)
{
    unsigned n = 0; /* Count. */
    unsigned i;     /* Slot index. */

    for (i = 0; i < PWR_SLOT_COUNT; i++) {
        if (h->slots[i].phase != PWR_SLOT_FREE) {
            n++;
        }
    }
    return n;
}

/* ------------------------------------------------------------------------------------------
 * Snapshot
 * ---------------------------------------------------------------------------------------- */

/** Builds one coherent snapshot. */
void pwr_snapshot_build(const pwr_logic_t *l, const pwr_protect_t *p, const pwr_persist_state_t *ps,
                        const pwr_energy_t *e, const pwr_meter_view_t *mv, int64_t now_us, pwr_snapshot_t *out)
{
    int64_t left;       /* Remaining countdown time. */
    int64_t age;        /* Meter age. */
    uint64_t mwh = 0;   /* Committed energy. */

    memset(out, 0, sizeof(*out));
    out->captured_at_us = now_us;
    out->ready = l->ready;
    out->relay = l->relay;
    out->usb1 = l->usb1;
    out->usb1_follow = l->settings.usb1_follow;
    out->auto_off = l->settings.auto_off;
    out->countdown = l->cd;
    left = pwr_logic_countdown_left_us(l, now_us);
    out->countdown_left_valid = left >= 0;
    out->countdown_left_s = left >= 0 ? (uint32_t)((left + 999999) / 1000000) : 0;
    out->pause_reasons = l->cd == PWR_CD_IDLE ? 0 : pwr_logic_effective_pause(l);
    out->ota = l->ota;

    out->voltage_ok = pwr_meter_view_fresh(mv, PWR_FIELD_VOLTAGE, now_us, &out->voltage_v);
    out->current_ok = pwr_meter_view_fresh(mv, PWR_FIELD_CURRENT, now_us, &out->current_a);
    out->power_ok = pwr_meter_view_fresh(mv, PWR_FIELD_POWER, now_us, &out->power_w);
    out->frequency_ok = pwr_meter_view_fresh(mv, PWR_FIELD_FREQUENCY, now_us, &out->frequency_hz);
    if (!out->voltage_ok) {
        out->voltage_v = 0;
    }
    if (!out->current_ok) {
        out->current_a = 0;
    }
    if (!out->power_ok) {
        out->power_w = 0;
    }
    if (!out->frequency_ok) {
        out->frequency_hz = 0;
    }
    out->meter_valid = out->voltage_ok && out->current_ok && out->power_ok && out->frequency_ok;
    if (pwr_meter_view_age_us(mv, now_us, &age)) {
        out->meter_age_valid = true;
        out->meter_age_ms = age < 0 ? 0 : (uint32_t)(age / 1000);
    }
    out->energy_kwh_valid = pwr_persist_energy_reported(ps, &mwh);
    out->energy_kwh = out->energy_kwh_valid ? (double)mwh / 1e6 : 0;
    out->energy_counting = pwr_energy_counting(e);
    out->energy_degraded = e->degraded;

    out->lockout = l->lockout;
    out->trip_present = l->lockout;
    out->trip_known = l->lockout && l->trip_known;
    if (l->lockout) {
        out->trip_check = l->trip.check;
        out->trip_value = (double)l->trip.value_milli / 1000.0;
        out->trip_unit = l->trip.unit;
        out->trip_uptime_s = l->trip.uptime_s;
    }
    out->trip_generation = l->trip_generation;
    out->alerts = pwr_protect_alerts(p, now_us);
    out->persist_ok = pwr_persist_trip_ok(ps);
    out->relay_persist_ok = pwr_persist_relay_ok(ps);
    pwr_protect_profile(p, now_us, &out->profile);
}
