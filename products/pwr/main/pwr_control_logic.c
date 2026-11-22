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

/** One stock countdown second in microseconds. */
#define PWR_COUNTDOWN_TICK_US 1000000LL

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
    l->countdown.control = 0;
    l->countdown.left_s = settings->countdown_s;
    l->countdown.next_tick_us = now_us + PWR_COUNTDOWN_TICK_US;
    if (r->runtime_state == PWR_REC_OK) {
        l->countdown.control = r->runtime.control;
        l->countdown.left_s = r->runtime.left_s;
        l->bed_raw = r->runtime.bed_raw;
        l->nozzle_raw = r->runtime.nozzle_raw;
    }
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

/**
 * Stores a stock control value. 0 stops and reloads the stored time left to the duration; 1, 2, and 3 keep it; a value
 * above 3 changes nothing and is still a successful call. No rule here reads the relay, the gate, or the link.
 */
void pwr_logic_countdown_set(pwr_logic_t *l, uint8_t control, pwr_effects_t *fx)
{
    if (control > 3) {
        return;
    }
    l->countdown.control = control;
    if (control == 0) {
        l->countdown.left_s = l->settings.countdown_s;
    }
    fx->publish = true;
}

/** Sets the duration and the stored time left, and leaves control and the second tick phase alone. */
void pwr_logic_countdown_duration(pwr_logic_t *l, uint32_t seconds, pwr_effects_t *fx)
{
    l->settings.countdown_s = seconds;
    l->countdown.left_s = seconds;
    fx->publish = true;
}

/** Runs the stock countdown expiry once. Defined with the command helpers, where relay_to is visible. */
static void countdown_expire(pwr_logic_t *l, pwr_effects_t *fx);

/** Sets or clears the OTA pause reason, which is the OTA gate of the countdown. */
void pwr_logic_pause(pwr_logic_t *l, uint32_t reason, bool set, int64_t now_us)
{
    (void)now_us;
    if ((reason & PWR_PAUSE_OTA) != 0) {
        l->ota = set;
    }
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
    /* Existing fault handling stops and reloads the one countdown. Stock has no protection trip path. */
    l->countdown.control = 0;
    l->countdown.left_s = l->settings.countdown_s;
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
    fx->persist_relay = true;
    fx->publish = true;
    fx->log = PWR_LOG_RELAY;
    fx->log_source = source;
    fx->log_on = on;
}

/** Switches the relay for a stock Touch write: no USB1 follow sync and no countdown side effect. */
static void stock_relay_to(pwr_logic_t *l, bool on, pwr_effects_t *fx)
{
    l->relay = on;
    fx->relay_apply = true;
    fx->relay_on = on;
    fx->persist_relay = true;
    fx->publish = true;
    fx->log = PWR_LOG_RELAY;
    fx->log_source = PWR_SRC_TOUCH;
    fx->log_on = on;
}

/** Runs the stock countdown expiry once: relay off, control 0, auto-off cleared, and one full checkpoint. */
static void countdown_expire(pwr_logic_t *l, pwr_effects_t *fx)
{
    if (l->relay) {
        relay_to(l, false, PWR_SRC_AUTO, fx);
    }
    pwr_logic_countdown_set(l, 0, fx); /* Control 0 also reloads the stored time left. */
    l->settings.auto_off = false;
    fx->settings_apply = true;
    fx->settings = l->settings;
    fx->settings_kind = PWR_CMD_AUTO_OFF_SET; /* The expiry clears the gate only. */
    fx->settings_stock = true;
    fx->runtime_save = true;
    fx->log = PWR_LOG_COUNTDOWN;
    fx->log_source = PWR_SRC_AUTO;
    fx->publish = true;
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
        fx->settings_kind = PWR_CMD_FOLLOW_SET;
        break;
    case PWR_CMD_AUTO_OFF_SET:
        if (l->ota) {
            res = pwr_result_make(409, PWR_REASON_OTA);
            break;
        }
        if (l->settings.auto_off != cmd->on) {
            l->settings.auto_off = cmd->on; /* The gate only: disabling it freezes the ticks and keeps control and time left. */
            settings_to_fx(l, fx);
            fx->settings_kind = PWR_CMD_AUTO_OFF_SET;
            fx->runtime_save = true;
        }
        break;
    case PWR_CMD_COUNTDOWN_START:
        if (l->ota) {
            res = pwr_result_make(409, PWR_REASON_OTA); /* Control 1 is an output-changing request; the gate stops it. */
            break;
        }
        if (cmd->seconds != 0) {
            pwr_logic_countdown_duration(l, cmd->seconds, fx); /* An explicit duration write goes first. */
            fx->settings_apply = true;
            fx->settings_kind = PWR_CMD_DURATION_SET;
            fx->settings = l->settings;
        }
        pwr_logic_countdown_set(l, 1, fx); /* Start or resume: the stored time left is kept. */
        fx->runtime_save = true;
        break;
    case PWR_CMD_COUNTDOWN_PAUSE:
        pwr_logic_countdown_set(l, 3, fx); /* The stock web pause, recognized by the Touch. No output change. */
        fx->runtime_save = true;
        break;
    case PWR_CMD_COUNTDOWN_CANCEL:
        pwr_logic_countdown_set(l, 0, fx); /* Control 0 reloads the time left and leaves auto-off alone. */
        fx->runtime_save = true;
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
        pwr_logic_countdown_duration(l, cmd->seconds, fx); /* Duration and time left; control and tick phase stay. */
        settings_to_fx(l, fx);
        fx->settings_kind = PWR_CMD_DURATION_SET;
        fx->runtime_save = true;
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

/** Runs the time rules: the pending emergency and one countdown second tick. */
void pwr_logic_tick(pwr_logic_t *l, int64_t now_us, pwr_effects_t *fx)
{
    memset(fx, 0, sizeof(*fx));
    if (!l->ready) {
        return;
    }
    service_emergency(l, now_us, fx);
    if (l->countdown.next_tick_us == 0) {
        l->countdown.next_tick_us = now_us + PWR_COUNTDOWN_TICK_US; /* First period after the owner started. */
        return;
    }
    if (now_us < l->countdown.next_tick_us) {
        return;
    }
    /* One stock tick for this service, then the next period from now: a late wake never subtracts several seconds. */
    l->countdown.next_tick_us = now_us + PWR_COUNTDOWN_TICK_US;
    if (!l->ota && l->settings.auto_off && l->countdown.control == 1) {
        if (l->countdown.left_s == 0 || --l->countdown.left_s == 0) {
            countdown_expire(l, fx);
        }
    }
}

/**
 * Applies a changed settings record. A countdown duration write is applied by the explicit owner notification, not by
 * this diff, so an unchanged duration still reloads the stored time left.
 */
void pwr_logic_apply_settings(pwr_logic_t *l, const pwr_settings_t *settings, int64_t now_us, pwr_effects_t *fx)
{
    (void)now_us;
    memset(fx, 0, sizeof(*fx));
    l->settings = *settings;
    if (settings->usb1_follow && l->ready && l->usb1 != l->relay) {
        l->usb1 = l->relay;
        fx->usb1_apply = true;
        fx->usb1_on = l->relay;
        fx->publish = true;
    }
}

/* ------------------------------------------------------------------------------------------
 * Stock Touch action dispatch (P5)
 * ---------------------------------------------------------------------------------------- */

/**
 * Applies one decoded Touch action. The stock handler result is 0 unless an authorized fault-state gate refuses the
 * action: the OTA gate for an output change, or the protection lockout for a relay-on. Nothing here uses a deadline,
 * a pause reason, the link state, or the native follow coupling, and no result depends on a later flash outcome.
 */
int pwr_logic_touch_action(pwr_logic_t *l, const pwr_touch_action_t *action, uint32_t observed_trip_epoch,
                           int64_t now_us, pwr_effects_t *fx)
{
    int result = 0; /* Stock handler result. */

    (void)now_us;
    memset(fx, 0, sizeof(*fx));
    if (!l->ready || action == NULL) {
        return -1;
    }
    switch (action->kind) {
    case PWR_TOUCH_ACT_RELAY:
        if (l->ota) {
            result = -1; /* Authorized deviation: an output change cannot pass the OTA gate. */
            break;
        }
        if (action->on && (l->lockout || observed_trip_epoch != l->admission_epoch)) {
            result = -1; /* Authorized deviation: a Touch ON never clears a protection trip, also not one that came first. */
            break;
        }
        if (l->relay != action->on) {
            stock_relay_to(l, action->on, fx); /* No USB1 sync: the stock follow flag never drives an output. */
        }
        fx->runtime_save = true; /* Stock selector 0 saves pwr_config on every accepted value. */
        break;
    case PWR_TOUCH_ACT_AUTO_OFF:
        /* The gate is not an output: the stock handler stores it during an upload too. The frozen tick cannot expire. */
        if (l->settings.auto_off != action->on) {
            l->settings.auto_off = action->on;
            fx->settings_apply = true;
            fx->settings_kind = PWR_CMD_AUTO_OFF_SET;
            fx->settings_stock = true;
            fx->settings = l->settings;
            fx->runtime_save = true;
            fx->publish = true;
        }
        break;
    case PWR_TOUCH_ACT_USB1:
        if (l->ota) {
            result = -1;
            break;
        }
        if (l->usb1 != action->on) {
            l->usb1 = action->on; /* The live output differs: the write happens even while follow is on. */
            fx->usb1_apply = true;
            fx->usb1_on = action->on;
            fx->publish = true;
        }
        break;
    case PWR_TOUCH_ACT_FOLLOW:
        /* A stored flag only: no output and no immediate USB1 sync, so the OTA gate does not apply. */
        if (l->settings.usb1_follow != action->on) {
            l->settings.usb1_follow = action->on; /* Stored and echoed only; no USB1 write now or on a later relay write. */
            fx->settings_apply = true;
            fx->settings_kind = PWR_CMD_FOLLOW_SET;
            fx->settings_stock = true;
            fx->settings = l->settings;
            fx->runtime_save = true;
            fx->publish = true;
        }
        break;
    case PWR_TOUCH_ACT_DURATION:
        pwr_logic_countdown_duration(l, action->seconds, fx); /* Also when the same duration arrives again. */
        fx->settings_apply = true;
        fx->settings_kind = PWR_CMD_DURATION_SET;
        fx->settings_stock = true;
        fx->settings = l->settings;
        fx->runtime_save = true;
        break;
    case PWR_TOUCH_ACT_CD_CONTROL:
        if (action->value <= 3) {
            pwr_logic_countdown_set(l, action->value, fx); /* Not an output: the OTA-frozen tick cannot expire it. */
            fx->runtime_save = true; /* Stock selector 2 saves for every accepted value, also an unchanged one. */
        }
        break;
    case PWR_TOUCH_ACT_LIMIT:
        if (action->selector == 0) {
            l->bed_seen = true;
            if (l->bed_raw != action->value) {
                l->bed_raw = action->value;
                fx->runtime_save = true; /* Bed index 0 saves when the value changed. */
                fx->publish = true;
            }
        } else if (action->selector == 1) {
            l->nozzle_raw = action->value; /* RAM only: the next full checkpoint captures it. */
            l->nozzle_seen = true;
            fx->publish = true;
        } else {
            result = -1;
        }
        break;
    case PWR_TOUCH_ACT_ENERGY_RESET:
        /* Stock cmd 5: the RAM result and the published value are zero before the record write. The zero record queues
         * behind the OTA machinery and no flash result changes the stock handler result. */
        fx->energy_reset_touch = true;
        fx->publish = true;
        break;
    case PWR_TOUCH_ACT_CREDENTIALS:
    case PWR_TOUCH_ACT_RECORD:
        break; /* Adapter work: the owner applies the network change and reports its own result. */
    case PWR_TOUCH_ACT_NONE:
    default:
        result = -1;
        break;
    }
    return result;
}

/* ------------------------------------------------------------------------------------------
 * Runtime checkpoint codec (psfw/pwr_runtime)
 * ---------------------------------------------------------------------------------------- */

/** Encodes one checkpoint as version, control, bed, nozzle, and a little-endian u32 time left. */
void pwr_runtime_encode(const pwr_runtime_t *r, uint8_t out[PWR_RUNTIME_BLOB_LEN])
{
    out[0] = PWR_RUNTIME_VERSION;
    out[1] = r->control;
    out[2] = r->bed_raw;
    out[3] = r->nozzle_raw;
    out[4] = (uint8_t)(r->left_s & 0xFFu);
    out[5] = (uint8_t)((r->left_s >> 8) & 0xFFu);
    out[6] = (uint8_t)((r->left_s >> 16) & 0xFFu);
    out[7] = (uint8_t)((r->left_s >> 24) & 0xFFu);
}

/** Decodes one checkpoint. A blob of another version or with a control above 3 is malformed, not repaired. */
pwr_rec_state_t pwr_runtime_decode(const uint8_t *data, size_t n, pwr_runtime_t *out)
{
    pwr_runtime_t r; /* Decoded values, written to out only when the whole blob is valid. */

    if (data == NULL || n < PWR_RUNTIME_BLOB_LEN) {
        return PWR_REC_MISSING;
    }
    if (data[0] != PWR_RUNTIME_VERSION || data[1] > 3) {
        return PWR_REC_ERROR;
    }
    memset(&r, 0, sizeof(r));
    r.control = data[1];
    r.bed_raw = data[2];
    r.nozzle_raw = data[3];
    r.left_s = (uint32_t)data[4] | ((uint32_t)data[5] << 8) | ((uint32_t)data[6] << 16) | ((uint32_t)data[7] << 24);
    *out = r;
    return PWR_REC_OK;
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
    int64_t age;        /* Meter age. */
    uint64_t mwh = 0;   /* Committed energy: used for readability only, never as the reported value. */

    memset(out, 0, sizeof(*out));
    out->captured_at_us = now_us;
    out->ready = l->ready;
    out->relay = l->relay;
    out->usb1 = l->usb1;
    out->usb1_follow = l->settings.usb1_follow;
    out->auto_off = l->settings.auto_off;
    out->countdown = l->countdown.control == 0 ? PWR_CD_IDLE
                   : l->countdown.control == 1 ? PWR_CD_RUNNING
                                               : PWR_CD_PAUSED; /* Control 2 and 3 are both a pause. */
    out->countdown_ctl = l->countdown.control;
    out->countdown_left_valid = l->ready;
    out->countdown_left_s = l->countdown.left_s;
    out->countdown_s = l->settings.countdown_s;
    out->countdown_ticking = l->ready && l->settings.auto_off && l->countdown.control == 1 && !l->ota;
    out->pause_reasons = l->ota ? PWR_PAUSE_OTA : 0;
    out->ota = l->ota;
    memcpy(out->station_ip, l->station_ip, sizeof(out->station_ip));
    out->bed_raw = l->bed_raw;
    out->nozzle_raw = l->nozzle_raw;
    out->bed_seen = l->bed_seen;
    out->nozzle_seen = l->nozzle_seen;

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
    out->energy_kwh = out->energy_kwh_valid ? pwr_energy_kwh(e) : 0;
    out->energy_counting = pwr_energy_counting(e);
    out->energy_degraded = e->degraded;
    /* One stock gating rule on the one meter view: the Touch frame and every other client read this projection. */
    pwr_meter_touch_values(mv, pwr_energy_kwh(e), out->touch_meter);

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
