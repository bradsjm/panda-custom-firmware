/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Power extension web parts: the "power" member of the state document, the family flags of /api/info, the power
 * commands of POST /api/command, and the two Panda Touch HTTP routes. The core web module calls them through the
 * pd_ext.h hooks. POST /cmd reads the whole body into the stock 4096-byte static buffer, dispatches it through the
 * owner, and replies only after the owner applied the action. GET /get_power returns the owner's ordered 67-byte
 * status frame. Neither route adds a header that the stock reply does not have.
 * Owner: PWR integration. Contract: parity-plan.md P9, products/pwr/API.md.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "lwip/sockets.h"

#include "pd.h"
#include "pd_ext.h"
#include "pd_web_internal.h"
#include "pwr_control.h"
#include "pwr_history.h"
#include "pwr_indicator_logic.h"
#include "pwr_touch_logic.h"

/** Largest JSON body of GET /api/power/history: 60 entries of "6553.4," plus the fixed members. */
#define PWR_HISTORY_JSON_MAX (PWR_HISTORY_LEN * 8u + 64u)
/** Body limit of POST /cmd: the stock firmware's fixed 4096-byte web buffer. A larger body is drained and refused. */
#define PWR_WEB_CMD_BUF 4096u
/** Size of the receive area that the owner parses: the largest declared AA payload and CRC position, zero padded. */
#define PWR_WEB_CMD_AREA PWR_EVENT_BYTES
/** Exact body of the stock 408 reply: "Server closed this connection", 29 bytes. */
#define PWR_WEB_TIMEOUT_BODY "Server closed this connection"
/** Length of PWR_WEB_TIMEOUT_BODY. */
#define PWR_WEB_TIMEOUT_LEN 29u
/** Exact body of the stock 405 reply: "Specified method is invalid for this resource", 45 bytes. */
#define PWR_WEB_METHOD_BODY "Specified method is invalid for this resource"
/** Length of PWR_WEB_METHOD_BODY. */
#define PWR_WEB_METHOD_LEN 45u

/** Touch route handlers, defined below. Static: the core reaches them only through pd_ext_web_routes(). */
static esp_err_t touch_cmd(httpd_req_t *req);
static esp_err_t touch_get_power(httpd_req_t *req);
static esp_err_t update_ele_data(httpd_req_t *req);
static esp_err_t power_history(httpd_req_t *req);

/** Power extension routes: the Panda Touch fallback and the power monitoring routes. */
static const httpd_uri_t s_power_routes[] = {
    /* The Panda Touch routes accept every method so that their handlers answer the stock 405 bytes for a wrong
     * method. The wildcard tail routes would otherwise shadow the server's default 405 response. */
    {.uri = "/cmd", .method = HTTP_ANY, .handler = touch_cmd},
    {.uri = "/get_power", .method = HTTP_ANY, .handler = touch_get_power},
    {.uri = "/update_ele_data", .method = HTTP_GET, .handler = update_ele_data},
    {.uri = "/api/power/history", .method = HTTP_GET, .handler = power_history},
};

const httpd_uri_t *pd_ext_web_routes(size_t *count)
{
    if (count != NULL) {
        *count = sizeof(s_power_routes) / sizeof(s_power_routes[0]);
    }
    return s_power_routes;
}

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

/** Adds the meter object. Energy is the live total, and null unless counting is verified and the record is readable. */
static bool add_meter(cJSON *power, const pwr_snapshot_t *s)
{
    cJSON *meter = cJSON_AddObjectToObject(power, "meter"); /* Meter object. */

    return meter != NULL && cJSON_AddBoolToObject(meter, "valid", s->meter_valid) != NULL &&
           add_num_or_null(meter, "age_s", s->meter_age_valid, (double)s->meter_age_ms / 1000.0, 10.0) &&
           add_num_or_null(meter, "voltage_v", s->voltage_ok, s->voltage_v, 10.0) &&
           add_num_or_null(meter, "current_a", s->current_ok, s->current_a, 1000.0) &&
           add_num_or_null(meter, "power_w", s->power_ok, s->power_w, 10.0) &&
           add_num_or_null(meter, "energy_kwh", s->energy_counting && s->energy_kwh_valid, s->energy_kwh, 1000000.0) &&
           add_num_or_null(meter, "frequency_hz", s->frequency_ok, s->frequency_hz, 10.0);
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
    if (ok && (s->alerts & PWR_ALERT_OUTPUT_MISMATCH) != 0) {
        cJSON *item = cJSON_CreateString("output_mismatch"); /* Alert name. */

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

/** Adds one Touch limit as {"c","on"} from its raw cmd 3 value (degrees C in bits 1 to 7, switch in bit 0), or null when unseen. */
static bool add_limit_object(cJSON *limits, const char *key, bool seen, uint8_t raw)
{
    cJSON *item; /* Limit object. */

    if (!seen) {
        return cJSON_AddNullToObject(limits, key) != NULL;
    }
    item = cJSON_AddObjectToObject(limits, key);
    return item != NULL && cJSON_AddNumberToObject(item, "c", (double)(raw >> 1)) != NULL &&
           cJSON_AddBoolToObject(item, "on", (raw & 1u) != 0) != NULL;
}

/** Adds power.touch_limits: the bed and nozzle limits the Touch sent by cmd 3 since boot, read-only. */
static bool add_touch_limits(cJSON *power, const pwr_snapshot_t *s)
{
    cJSON *limits = cJSON_AddObjectToObject(power, "touch_limits"); /* Limits object. */

    return limits != NULL && add_limit_object(limits, "bed", s->bed_seen, s->bed_raw) &&
           add_limit_object(limits, "nozzle", s->nozzle_seen, s->nozzle_raw);
}

/**
 * Adds the touch object of the snapshot. The existing members keep their order; reachable and http_last_s follow them.
 * Returns false on allocation failure.
 */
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
           cJSON_AddStringToObject(touch, "error", pwr_touch_error_text(t->error)) != NULL &&
           cJSON_AddBoolToObject(touch, "reachable", t->reachable) != NULL &&
           add_num_or_null(touch, "http_last_s", t->have_http, (double)t->http_age_ds / 10.0, 10.0);
}

bool pwr_state_add_json(cJSON *root, const pwr_snapshot_t *s)
{
    /* The presentation word is a projection of the raw stock control, not a second countdown state. */
    const char *countdown = s->countdown_ctl == 1u ? "running"
                            : (s->countdown_ctl == 2u || s->countdown_ctl == 3u) ? "paused"
                                                                                : "idle";
    cJSON *power = cJSON_AddObjectToObject(root, "power"); /* Power object. */
    bool ok = power != NULL;                               /* True while no allocation failed. */

    ok = ok && cJSON_AddBoolToObject(power, "relay", s->relay) != NULL &&
         cJSON_AddBoolToObject(power, "usb1", s->usb1) != NULL &&
         cJSON_AddBoolToObject(power, "usb1_follow", s->usb1_follow) != NULL &&
         cJSON_AddBoolToObject(power, "auto_off", s->auto_off) != NULL &&
         cJSON_AddStringToObject(power, "countdown", countdown) != NULL &&
         cJSON_AddNumberToObject(power, "countdown_ctl", (double)s->countdown_ctl) != NULL &&
         cJSON_AddBoolToObject(power, "countdown_ticking", s->countdown_ticking) != NULL &&
         add_num_or_null(power, "countdown_left_s", s->countdown_left_valid, (double)s->countdown_left_s, 1.0) &&
         add_meter(power, s);
    ok = ok && add_touch(power, s) && add_touch_limits(power, s);
    ok = ok && add_protect(power, s) && cJSON_AddBoolToObject(power, "relay_persist_ok", s->relay_persist_ok) != NULL;
    return ok;
}

/** Copies the owner snapshot for the state document. The power family has no printer, relay, or frame. */
void pd_ext_state_capture(pd_ext_state_capture_t *out)
{
    pwr_control_snapshot(&out->power);
}

/**
 * Appends the power members to the state document. The power family has no printer object. The web document also gets
 * power.indicator as the last member of power: the status LED state of the snapshot, from the same priority function and
 * the same hotspot rule as the LED driver (pwr_indicator.c). net is the network status that the core uses for the wifi member
 * of the same document, so the indicator and wifi agree. The Home Assistant state topic uses pwr_state_add_json() alone, so it
 * does not carry the indicator.
 */
bool pd_ext_state_json(cJSON *root, const pd_settings_t *settings, const pd_net_status_t *net,
                       pd_ext_state_capture_t *capture, int64_t now_us)
{
    cJSON *power; /* The power object that pwr_state_add_json() added. */

    (void)settings;
    (void)now_us;
    if (!pwr_state_add_json(root, &capture->power)) {
        return false;
    }
    power = cJSON_GetObjectItemCaseSensitive(root, "power");
    return power != NULL &&
           cJSON_AddStringToObject(power, "indicator",
                                   pwr_indicator_name(pwr_indicator_state(&capture->power,
                                                                          net->ap_on && !net->sta_connected))) != NULL;
}

/** Appends the power members of the features object to the /api/info document. */
void pd_ext_info_json(cJSON *root, cJSON *features)
{
    (void)root; /* The power family adds no document-root members. */
    if (features != NULL) {
        /* Implemented functions only: the Touch link is a capability of this build, independent of a linked peer. */
        cJSON_AddBoolToObject(features, "light", false);
        cJSON_AddBoolToObject(features, "power", true);
        cJSON_AddBoolToObject(features, "touch", true);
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

/**
 * Reads the optional integer member "seconds" as a full u32 (0..4294967295). *present is false when the member is
 * absent, which is a start without a duration write. An invalid present member fails the result with 400.
 */
static bool read_seconds(const cJSON *root, bool *present, uint32_t *seconds, pd_ext_command_result_t *result)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, "seconds"); /* Payload member. */

    *present = item != NULL;
    if (!*present) {
        return true;
    }
    if (!cJSON_IsNumber(item) || !isfinite(item->valuedouble) || item->valuedouble != floor(item->valuedouble) ||
        item->valuedouble < 0.0 || item->valuedouble > 4294967295.0) {
        fail(result, 400u, "seconds must be a whole number from 0 to 4294967295");
        return false;
    }
    *seconds = (uint32_t)item->valuedouble;
    return true;
}

bool pd_ext_command(const char *name, const cJSON *root, pd_ext_command_result_t *result)
{
    pwr_cmd_kind_t kind;   /* Command kind. */
    bool on = false;       /* Payload of the set commands. */
    bool have_seconds;     /* True when countdown_start carries an explicit duration. */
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
    } else if (strcmp(name, "countdown_pause") == 0) {
        kind = PWR_CMD_COUNTDOWN_PAUSE;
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
    if (kind == PWR_CMD_COUNTDOWN_START) {
        if (!read_seconds(root, &have_seconds, &seconds, result)) {
            return true;
        }
        /* One command event carries the start and its optional explicit duration, so no other producer can interleave
         * a duration write between them. Without the member the stored time left is kept. */
        set_result(result, pwr_control_command(kind, PWR_SRC_WEB, false, seconds, have_seconds));
        return true;
    }
    set_result(result, pwr_control_command(kind, PWR_SRC_WEB, on, seconds, false));
    return true;
}

/**
 * Static receive area of POST /cmd. It is the stock firmware's fixed 4096-byte web buffer, outside the HTTP task stack,
 * and it is zeroed before every request so that the parser's declared CRC bytes have defined backing storage.
 */
static uint8_t s_cmd_body[PWR_WEB_CMD_AREA];

/**
 * Sends one exact response head and body: status line, Content-Type, Content-Length, empty line, body. The caller adds
 * no header, because the stock replies of these routes carry none beyond those three.
 */
static esp_err_t send_reply(httpd_req_t *req, const char *status, const char *type, const char *body, size_t len)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, type);
    return httpd_resp_send(req, body, (ssize_t)len);
}

/**
 * Sends the stock 408 bytes and requests session closure. The stock firmware sends this reply on a receive timeout and
 * then closes; it never retries inside a second window.
 */
static esp_err_t send_timeout(httpd_req_t *req)
{
    (void)send_reply(req, "408 Request Timeout", "text/plain", PWR_WEB_TIMEOUT_BODY, PWR_WEB_TIMEOUT_LEN);
    return ESP_FAIL;
}

/**
 * Sends the stock 405 bytes and requests session closure. The server's default 405 error path is shadowed by the
 * wildcard GET route, so these two routes own the method check and reproduce the same bytes.
 */
static esp_err_t send_method_invalid(httpd_req_t *req)
{
    (void)send_reply(req, "405 Method Not Allowed", "text/plain", PWR_WEB_METHOD_BODY, PWR_WEB_METHOD_LEN);
    return ESP_FAIL;
}

static uint32_t client_ip(httpd_req_t *req);

/** Serves POST /cmd: one raw AA frame from the Panda Touch HTTP fallback. Static: the core reaches it only
 * through pd_ext_web_routes(). Replies text "pwr_ok" or "pwr_failed" with status 200. */
static esp_err_t touch_cmd(httpd_req_t *req)
{
    size_t total = 0;  /* Body bytes received or drained. */
    bool oversize;     /* True when the body does not fit the stock 4096-byte buffer. */
    int got;           /* Bytes of one receive call. */
    uint32_t ip;       /* Client IPv4 address, 0 when unknown. */
    uint8_t scratch[128]; /* Tail of a body beyond the event area: drained, never parsed. */

    if (req->method != HTTP_POST) {
        return send_method_invalid(req);
    }
    memset(s_cmd_body, 0, sizeof(s_cmd_body)); /* The stock staging area is zeroed before every request. */
    oversize = req->content_len > PWR_WEB_CMD_BUF;
    while (total < req->content_len) {
        size_t want = req->content_len - total; /* Bytes this call may take. */
        uint8_t *dst;                           /* Destination of this call. */
        size_t room;                            /* Bytes that the destination may take. */

        if (!oversize && total < sizeof(s_cmd_body)) {
            dst = s_cmd_body + total;
            room = sizeof(s_cmd_body) - total;
        } else {
            dst = scratch; /* Above the event area, or above the stock buffer: drain without parsing. */
            room = sizeof(scratch);
        }
        if (want > room) {
            want = room;
        }
        got = httpd_req_recv(req, (char *)dst, want);
        if (got == HTTPD_SOCK_ERR_TIMEOUT) {
            return send_timeout(req);
        }
        if (got <= 0) {
            return ESP_FAIL; /* Another receive failure closes the session without a second response. */
        }
        total += (size_t)got;
    }
    if (oversize) {
        /* Stock overflows the static buffer above 4096 bytes. That undefined behavior is not reproduced (U2): the body
         * is drained, no command runs, the reply is pwr_failed, and the session closes. */
        (void)send_reply(req, "200 OK", "text/html", "pwr_failed", 10);
        return ESP_FAIL;
    }
    ip = client_ip(req);
    /* The logical handler length is content_len & 0xff; the backing area is the zero-padded event area. */
    if (pwr_control_touch_http_frame(s_cmd_body, req->content_len, ip) == 0) {
        return send_reply(req, "200 OK", "text/html", "pwr_ok", 6);
    }
    return send_reply(req, "200 OK", "text/html", "pwr_failed", 10);
}

/**
 * Returns the IPv4 address of the HTTP client of req in network order, or 0 when it is unknown. The owner counts an
 * HTTP contact as Touch presence only from the address that sent a valid POST /cmd, so any other client that reads
 * /get_power, such as a browser or a script, is not the Touch.
 */
static uint32_t client_ip(httpd_req_t *req)
{
    struct sockaddr_storage addr;    /* Client address. */
    socklen_t len = sizeof(addr);    /* Address length. */

    if (getpeername(httpd_req_to_sockfd(req), (struct sockaddr *)&addr, &len) != 0) {
        return 0;
    }
    if (addr.ss_family == AF_INET) {
        return ((struct sockaddr_in *)&addr)->sin_addr.s_addr;
#if LWIP_IPV6
    } else if (addr.ss_family == AF_INET6) {
        const struct sockaddr_in6 *a6 = (const struct sockaddr_in6 *)&addr; /* IPv4-mapped client address. */
        uint32_t ip = 0;                                                   /* Last four bytes of the address. */

        if (!IN6_IS_ADDR_V4MAPPED(&a6->sin6_addr)) {
            return 0;
        }
        memcpy(&ip, &a6->sin6_addr.s6_addr[12], sizeof(ip));
        return ip;
#endif
    }
    return 0;
}

/** Serves GET /get_power: the 67-byte Panda Touch status frame as application/octet-stream. Static: the core
 * reaches it only through pd_ext_web_routes(). */
static esp_err_t touch_get_power(httpd_req_t *req)
{
    uint8_t frame[PWR_TOUCH_STATUS_FRAME]; /* Ordered status frame from the owner barrier: always 67 bytes. */
    uint32_t ip;                           /* Client IPv4 address, 0 when unknown. */

    if (req->method != HTTP_GET) {
        return send_method_invalid(req);
    }
    ip = client_ip(req);
    pwr_control_touch_status(frame, ip); /* A contact from the learned Touch address is presence. A stopped owner writes the default. */
    httpd_resp_set_status(req, "200 OK");
    httpd_resp_set_type(req, "application/octet-stream");
    return httpd_resp_send(req, (const char *)frame, (ssize_t)sizeof(frame));
}

/**
 * Serves GET /update_ele_data with the stock JSON shape of BIGTREETECH pwr_api.md, for monitoring tools that poll the stock
 * firmware. Field types follow the stock document: auto_poweroff and countdown are strings. An unavailable reading is 0.
 * countdown_state is the raw stock countdown control 0..3; countdown is the stored seconds left; ele is kWh. This legacy
 * route does not reproduce the stock number formatting (H difference 18); it has no timer of its own. Static: the
 * core reaches it only through pd_ext_web_routes().
 */
static esp_err_t update_ele_data(httpd_req_t *req)
{
    static pwr_snapshot_t snapshot; /* Snapshot copy (HTTP server task only). The snapshot carries the duration
                                     * and the auto-off flag, so no settings copy is needed. */
    char body[256];                 /* JSON response. */
    uint32_t left;                  /* Stored countdown seconds left, or the duration before the owner is ready. */
    int n;                          /* Body length. */

    pwr_control_snapshot(&snapshot);
    left = snapshot.countdown_left_valid ? snapshot.countdown_left_s : snapshot.countdown_s;
    n = snprintf(body, sizeof(body),
                 "{\"countdown_state\":%d,\"auto_poweroff\":\"%d\",\"countdown\":\"%lu\",\"voltage\":%.1f,"
                 "\"current\":%.3f,\"power\":%.1f,\"power_state\":%d,\"usb_state\":%d,\"ele\":%.3f}",
                 (int)snapshot.countdown_ctl, snapshot.auto_off ? 1 : 0, (unsigned long)left,
                 snapshot.voltage_ok && isfinite(snapshot.voltage_v) ? snapshot.voltage_v : 0.0,
                 snapshot.current_ok && isfinite(snapshot.current_a) ? snapshot.current_a : 0.0,
                 snapshot.power_ok && isfinite(snapshot.power_w) ? snapshot.power_w : 0.0,
                 snapshot.relay ? 1 : 0, snapshot.usb1 ? 1 : 0,
                 snapshot.energy_kwh_valid && snapshot.energy_counting && isfinite(snapshot.energy_kwh)
                     ? snapshot.energy_kwh
                     : 0.0);
    if (n <= 0 || n >= (int)sizeof(body)) {
        return pd_web_send_error(req, "500 Internal Server Error", "cannot build the power data");
    }
    httpd_resp_set_status(req, "200 OK");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, n);
}

/**
 * Serves GET /api/power/history: the last 60 one-second active power readings, oldest first, in watts with 0.1 W
 * resolution. An entry is null when that second had no fresh valid reading. The array is empty right after boot and
 * grows by one entry per second up to 60. Static: the core reaches it only through pd_ext_web_routes().
 */
static esp_err_t power_history(httpd_req_t *req)
{
    static uint16_t power_dw[PWR_HISTORY_LEN]; /* Ring copy in deciwatts (HTTP server task only). */
    static char body[PWR_HISTORY_JSON_MAX];    /* JSON response (HTTP server task only). */
    size_t count;                             /* Entries in the ring. */
    size_t pos;                               /* Write position in body. */
    size_t i;                                 /* Entry index, oldest first. */
    int n;                                    /* Length of one snprintf call. */

    count = pwr_control_history(power_dw, PWR_HISTORY_LEN);
    n = snprintf(body, sizeof(body), "{\"interval_s\":1,\"power_w\":[");
    if (n <= 0 || (size_t)n >= sizeof(body)) {
        return pd_web_send_error(req, "500 Internal Server Error", "cannot build the power history");
    }
    pos = (size_t)n;
    for (i = 0; i < count; i++) {
        if (power_dw[i] == PWR_HISTORY_NULL) {
            n = snprintf(body + pos, sizeof(body) - pos, "%snull", i == 0 ? "" : ",");
        } else {
            n = snprintf(body + pos, sizeof(body) - pos, "%s%u.%u", i == 0 ? "" : ",",
                         (unsigned)(power_dw[i] / 10u), (unsigned)(power_dw[i] % 10u));
        }
        if (n <= 0 || (size_t)n >= sizeof(body) - pos) {
            return pd_web_send_error(req, "500 Internal Server Error", "cannot build the power history");
        }
        pos += (size_t)n;
    }
    n = snprintf(body + pos, sizeof(body) - pos, "]}");
    if (n <= 0 || (size_t)n >= sizeof(body) - pos) {
        return pd_web_send_error(req, "500 Internal Server Error", "cannot build the power history");
    }
    pos += (size_t)n;
    httpd_resp_set_status(req, "200 OK");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, (ssize_t)pos);
}
