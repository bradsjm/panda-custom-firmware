/**
 * Power extension web parts: the "power" member of the state document, the family flags of /api/info, and the
 * power commands of POST /api/command. The core web module calls them through the pd_ext.h hooks.
 * Owner: PWR integration. Contract: phase3-contract.md sections 3 and 7, products/pwr/API.md.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"

#include "pd.h"
#include "pd_ext.h"
#include "pwr_control.h"
#include "pwr_touch_logic.h"

/** Largest countdown in seconds. */
#define CMD_COUNTDOWN_MAX 86400

/** Adds a number rounded to a fixed scale (10, 100, 1000, ...), or null when ok is false. Returns false on allocation failure. */
static bool add_num_or_null(cJSON *object, const char *key, bool ok, double value, double scale)
{
    if (!ok || !isfinite(value)) {
        return cJSON_AddNullToObject(object, key) != NULL;
    }
    return cJSON_AddNumberToObject(object, key, round(value * scale) / scale) != NULL;
}

/** Returns the wire name of a check. */
static const char *check_wire(pwr_check_t check)
{
    switch (check) {
    case PWR_CHECK_P1:
        return "P1";
    case PWR_CHECK_P1B:
        return "P1b";
    case PWR_CHECK_P2:
        return "P2";
    case PWR_CHECK_P4:
        return "P4";
    case PWR_CHECK_P7:
        return "P7";
    case PWR_CHECK_P8:
        return "P8";
    case PWR_CHECK_NONE:
    default:
        return "none";
    }
}

/** Returns the wire name of a trip value unit. */
static const char *unit_wire(pwr_unit_t unit)
{
    switch (unit) {
    case PWR_UNIT_W:
        return "W";
    case PWR_UNIT_A:
        return "A";
    case PWR_UNIT_S:
        return "s";
    case PWR_UNIT_NONE:
    default:
        return "none";
    }
}

/** Adds the meter object. Energy is the committed total, and null unless counting is verified and the record is readable. */
static bool add_meter(cJSON *power, const pwr_snapshot_t *s)
{
    cJSON *meter = cJSON_AddObjectToObject(power, "meter"); /* Meter object. */

    return meter != NULL && cJSON_AddBoolToObject(meter, "valid", s->meter_valid) != NULL &&
           add_num_or_null(meter, "age_s", s->meter_age_valid, (double)s->meter_age_ms / 1000.0, 10.0) &&
           add_num_or_null(meter, "voltage_v", s->voltage_ok, s->voltage_v, 10.0) &&
           add_num_or_null(meter, "current_a", s->current_ok, s->current_a, 1000.0) &&
           add_num_or_null(meter, "power_w", s->power_ok, s->power_w, 10.0) &&
           add_num_or_null(meter, "energy_kwh", s->energy_counting && s->energy_kwh_valid, s->energy_kwh, 1000000.0) &&
           add_num_or_null(meter, "frequency_hz", s->frequency_ok, s->frequency_hz, 100.0);
}

/** Adds the protect object: lockout, trip, alerts, persist flag, and the RAM profile. */
static bool add_protect(cJSON *power, const pwr_snapshot_t *s)
{
    cJSON *protect = cJSON_AddObjectToObject(power, "protect"); /* Protect object. */
    cJSON *trip;                                                /* Trip object. */
    cJSON *alerts;                                              /* Alert list. */
    cJSON *profile;                                             /* Profile object. */
    bool ok = protect != NULL;                                  /* True while no allocation failed. */

    ok = ok && cJSON_AddBoolToObject(protect, "lockout", s->lockout) != NULL;
    if (ok && !s->trip_present) {
        ok = cJSON_AddNullToObject(protect, "trip") != NULL;
    } else if (ok) {
        trip = cJSON_AddObjectToObject(protect, "trip");
        ok = trip != NULL && cJSON_AddStringToObject(trip, "check", check_wire(s->trip_check)) != NULL &&
             add_num_or_null(trip, "value", s->trip_known && s->trip_unit != PWR_UNIT_NONE, s->trip_value, 1000.0) &&
             cJSON_AddStringToObject(trip, "unit", unit_wire(s->trip_unit)) != NULL &&
             add_num_or_null(trip, "uptime_s", s->trip_known, (double)s->trip_uptime_s, 1.0);
    }
    alerts = ok ? cJSON_AddArrayToObject(protect, "alerts") : NULL;
    ok = ok && alerts != NULL;
    if (ok && (s->alerts & PWR_ALERT_WELDED_RELAY) != 0) {
        cJSON *item = cJSON_CreateString("welded_relay"); /* Alert name. */

        ok = item != NULL && cJSON_AddItemToArray(alerts, item);
        if (!ok) {
            cJSON_Delete(item);
        }
    }
    if (ok && (s->alerts & PWR_ALERT_METER_FAIL) != 0) {
        cJSON *item = cJSON_CreateString("meter_fail"); /* Alert name. */

        ok = item != NULL && cJSON_AddItemToArray(alerts, item);
        if (!ok) {
            cJSON_Delete(item);
        }
    }
    ok = ok && cJSON_AddBoolToObject(protect, "persist_ok", s->persist_ok) != NULL;
    profile = ok ? cJSON_AddObjectToObject(protect, "profile") : NULL;
    return ok && profile != NULL &&
           add_num_or_null(profile, "peak_w", s->profile.peak_valid, s->profile.peak_w, 10.0) &&
           add_num_or_null(profile, "above_limit_s", true, s->profile.above_limit_s, 10.0) &&
           add_num_or_null(profile, "above_sustained_min", true, s->profile.above_sustained_min, 100.0) &&
           add_num_or_null(profile, "avg_1m_w", s->profile.avg_valid, s->profile.avg_1m_w, 10.0);
}

/** Adds the touch object of the snapshot. The first three members keep their order. Returns false on allocation failure. */
static bool add_touch(cJSON *power, const pwr_snapshot_t *s)
{
    cJSON *touch = cJSON_AddObjectToObject(power, "touch"); /* Touch object. */
    const pwr_touch_snapshot_t *t = &s->touch;               /* Copied link state. */
    char peer[18];                                           /* Peer address text. */
    bool ok = touch != NULL;                                 /* True while no allocation failed. */

    ok = ok && cJSON_AddStringToObject(touch, "state", pwr_touch_state_name(t->state)) != NULL;
    if (ok && t->have_peer) {
        snprintf(peer, sizeof(peer), "%02x:%02x:%02x:%02x:%02x:%02x", t->peer[0], t->peer[1], t->peer[2], t->peer[3],
                 t->peer[4], t->peer[5]);
        ok = cJSON_AddStringToObject(touch, "peer", peer) != NULL;
    } else if (ok) {
        ok = cJSON_AddNullToObject(touch, "peer") != NULL;
    }
    return ok && add_num_or_null(touch, "last_rx_s", t->have_rx, (double)t->last_rx_age_ds / 10.0, 10.0) &&
           add_num_or_null(touch, "channel", t->have_peer, (double)t->channel, 1.0) &&
           add_num_or_null(touch, "wifi_channel", t->wifi_channel != 0u, (double)t->wifi_channel, 1.0) &&
           cJSON_AddBoolToObject(touch, "channel_conflict", t->channel_conflict) != NULL &&
           cJSON_AddBoolToObject(touch, "persist_ok", t->persist_ok) != NULL &&
           cJSON_AddStringToObject(touch, "error", pwr_touch_error_text(t->error)) != NULL;
}

bool pwr_state_add_json(cJSON *root, const pwr_snapshot_t *s)
{
    static const char *const cd_names[] = {"idle", "running", "paused"}; /* Wire names of pwr_cd_state_t. */
    cJSON *power = cJSON_AddObjectToObject(root, "power"); /* Power object. */
    bool ok = power != NULL;                               /* True while no allocation failed. */

    ok = ok && cJSON_AddBoolToObject(power, "relay", s->relay) != NULL &&
         cJSON_AddBoolToObject(power, "usb1", s->usb1) != NULL &&
         cJSON_AddBoolToObject(power, "usb1_follow", s->usb1_follow) != NULL &&
         cJSON_AddBoolToObject(power, "auto_off", s->auto_off) != NULL &&
         cJSON_AddStringToObject(power, "countdown", cd_names[(unsigned)s->countdown <= 2u ? (unsigned)s->countdown : 0u]) != NULL &&
         add_num_or_null(power, "countdown_left_s", s->countdown_left_valid, (double)s->countdown_left_s, 1.0) &&
         add_meter(power, s);
    ok = ok && add_touch(power, s);
    ok = ok && add_protect(power, s) && cJSON_AddBoolToObject(power, "relay_persist_ok", s->relay_persist_ok) != NULL;
    return ok;
}

void pd_ext_state_printer_capture(pd_ext_state_capture_t *out)
{
    (void)out; /* No printer. */
}

void pd_ext_state_status_capture(pd_ext_state_capture_t *out)
{
    pwr_control_snapshot(&out->power);
}

void pd_ext_state_relay_capture(pd_ext_state_capture_t *out)
{
    (void)out; /* No sharing relay. */
}

void pd_ext_state_frame_capture(pd_ext_state_capture_t *out)
{
    (void)out; /* No LED frame. */
}

bool pd_ext_state_printer_json(cJSON *root, const pd_settings_t *settings, pd_ext_state_capture_t *capture,
                               int64_t now_us)
{
    (void)root;
    (void)settings;
    (void)capture;
    (void)now_us;
    return true; /* No printer object. */
}

bool pd_ext_state_json(cJSON *root, pd_ext_state_capture_t *capture)
{
    return pwr_state_add_json(root, &capture->power);
}

void pd_ext_info_json(pd_ext_info_stage_t stage, cJSON *object)
{
    if (stage == PD_EXT_INFO_FAMILY) {
        /* Implemented functions only: the Touch link is a capability of this build, independent of a linked peer. */
        cJSON_AddBoolToObject(object, "light", false);
        cJSON_AddBoolToObject(object, "power", true);
        cJSON_AddBoolToObject(object, "touch", true);
    }
}

/** Sets a failed result from a status and a text. */
static void fail(pd_ext_command_result_t *result, unsigned status, const char *text)
{
    result->ok = false;
    result->status = status;
    snprintf(result->error, sizeof(result->error), "%s", text);
}

/** Converts the owner result into the command result. 200 and 202 are successes (202 is the pending state). */
static void set_result(pd_ext_command_result_t *result, pwr_result_t res)
{
    if (res.status == 200u || res.status == 202u) {
        result->ok = true;
        result->status = res.status;
        result->error[0] = '\0';
        return;
    }
    fail(result, res.status, pwr_result_text(res));
}

/** Reads the required boolean member "on". Returns false and fails the result when it is missing or not a boolean. */
static bool read_on(const cJSON *root, bool *on, pd_ext_command_result_t *result)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, "on"); /* Payload member. */

    if (!cJSON_IsBool(item)) {
        fail(result, 400u, "on must be true or false");
        return false;
    }
    *on = cJSON_IsTrue(item);
    return true;
}

/** Reads the required integer member "seconds" (1..86400). A missing or invalid value fails the result with 400. */
static bool read_seconds(const cJSON *root, uint32_t *seconds, pd_ext_command_result_t *result)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, "seconds"); /* Payload member. */

    if (!cJSON_IsNumber(item) || !isfinite(item->valuedouble) || item->valuedouble != floor(item->valuedouble) ||
        item->valuedouble < 1.0 || item->valuedouble > (double)CMD_COUNTDOWN_MAX) {
        fail(result, 400u, "seconds must be a whole number from 1 to 86400");
        return false;
    }
    *seconds = (uint32_t)item->valuedouble;
    return true;
}

bool pd_ext_command(const char *name, const cJSON *root, pd_ext_command_result_t *result)
{
    pwr_cmd_kind_t kind;   /* Command kind. */
    bool on = false;       /* Payload of the set commands. */
    uint32_t seconds = 0;  /* Payload of countdown_start. */

    if (strcmp(name, "protect_trip") == 0) {
        set_result(result, pwr_control_emergency(PWR_SRC_WEB));
        return true;
    }
    if (strcmp(name, "relay_set") == 0) {
        kind = PWR_CMD_RELAY_SET;
    } else if (strcmp(name, "usb1_set") == 0) {
        kind = PWR_CMD_USB1_SET;
    } else if (strcmp(name, "follow_set") == 0) {
        kind = PWR_CMD_FOLLOW_SET;
    } else if (strcmp(name, "auto_off_set") == 0) {
        kind = PWR_CMD_AUTO_OFF_SET;
    } else if (strcmp(name, "countdown_start") == 0) {
        kind = PWR_CMD_COUNTDOWN_START;
    } else if (strcmp(name, "countdown_cancel") == 0) {
        kind = PWR_CMD_COUNTDOWN_CANCEL;
    } else if (strcmp(name, "energy_reset") == 0) {
        kind = PWR_CMD_ENERGY_RESET;
    } else if (strcmp(name, "protect_profile_reset") == 0) {
        kind = PWR_CMD_PROFILE_RESET;
    } else if (strcmp(name, "touch_bind_start") == 0) {
        kind = PWR_CMD_TOUCH_BIND_START;
    } else if (strcmp(name, "touch_unbind") == 0) {
        kind = PWR_CMD_TOUCH_UNBIND;
    } else {
        return false; /* The core answers 404. */
    }
    /* Parse before enqueue: a malformed payload never reaches the owner. */
    if ((kind == PWR_CMD_RELAY_SET || kind == PWR_CMD_USB1_SET || kind == PWR_CMD_FOLLOW_SET ||
         kind == PWR_CMD_AUTO_OFF_SET) && !read_on(root, &on, result)) {
        return true;
    }
    if (kind == PWR_CMD_COUNTDOWN_START && !read_seconds(root, &seconds, result)) {
        return true;
    }
    set_result(result, pwr_control_command(kind, PWR_SRC_WEB, on, seconds));
    return true;
}
