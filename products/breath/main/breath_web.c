/**
 * Panda Breath web extension: GET /api/probe, the heater additions of GET /api/info, and the four probe commands
 * of POST /api/command. It parses every argument strictly and maps the owner result to the contract status.
 * Owner: Breath product. Contract: contract.md sections 7.1, 7.2, and 7.3, amendment A8.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_http_server.h"

#include "pd.h"
#include "pd_ext.h"

#include "breath_board.h"
#include "breath_control.h"
#include "breath_probe_json.h"
#include "breath_types.h"

/** Static report buffer. The HTTP server runs one handler at a time. */
static char s_report[BREATH_REPORT_CAPACITY];
/** Static snapshot that the report is rendered from. The HTTP server runs one handler at a time. */
static breath_probe_snapshot_t s_snapshot;

/** Returns true for the four LED GPIOs that the probe accepts. */
static bool led_gpio_valid(int gpio)
{
    return gpio == BREATH_PIN_LED_DRY || gpio == BREATH_PIN_LED_ON || gpio == BREATH_PIN_LED_AUTO ||
           gpio == BREATH_PIN_LED_POWER;
}

/** Fills a failure result with a fixed text. */
static void fail(pd_ext_command_result_t *result, unsigned status, const char *text)
{
    result->ok = false;
    result->status = status;
    snprintf(result->error, sizeof(result->error), "%s", text);
}

/** Fills the result from one owner result. */
static void set_result(pd_ext_command_result_t *result, breath_result_t owner)
{
    result->ok = owner.status < BREATH_STATUS_BAD_REQUEST;
    result->status = (unsigned)owner.status;
    snprintf(result->error, sizeof(result->error), "%s", breath_result_text(owner));
}

/**
 * Rejects an unknown or duplicate member of a command document. allowed includes "cmd". Returns true when the
 * document has exactly one occurrence of each member and no other member.
 */
static bool keys_exact(const cJSON *root, const char *const allowed[], size_t count, char *error, size_t error_len)
{
    const cJSON *item; /* Member under test. */

    if (!cJSON_IsObject(root)) {
        snprintf(error, error_len, "the command must be a JSON object");
        return false;
    }
    for (item = root->child; item != NULL; item = item->next) {
        size_t matched = 0;   /* Allowed names that match. */
        unsigned occurrences = 0; /* Occurrences of this name. */
        const cJSON *scan;    /* Duplicate scan. */
        size_t i;             /* Allowed-name index. */

        if (item->string == NULL) {
            snprintf(error, error_len, "unknown argument");
            return false;
        }
        for (i = 0; i < count; i++) {
            if (strcmp(item->string, allowed[i]) == 0) {
                matched++;
            }
        }
        if (matched == 0) {
            snprintf(error, error_len, "unknown argument '%s'", item->string);
            return false;
        }
        for (scan = root->child; scan != NULL; scan = scan->next) {
            if (scan->string != NULL && strcmp(scan->string, item->string) == 0) {
                occurrences++;
            }
        }
        if (occurrences > 1u) {
            snprintf(error, error_len, "duplicate argument '%s'", item->string);
            return false;
        }
    }
    return true;
}

/** Reads an optional or required integer argument within a range. */
static bool read_uint(const cJSON *root, const char *name, bool required, uint32_t default_value, uint32_t min,
                      uint32_t max, uint32_t *out, char *error, size_t error_len)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, name); /* Member under test. */
    double value;                                                     /* Numeric value. */

    if (item == NULL) {
        if (required) {
            snprintf(error, error_len, "%s is required", name);
            return false;
        }
        *out = default_value;
        return true;
    }
    if (!cJSON_IsNumber(item)) {
        snprintf(error, error_len, "%s must be an integer", name);
        return false;
    }
    value = item->valuedouble;
    if (!isfinite(value) || value < (double)min || value > (double)max || value != floor(value)) {
        snprintf(error, error_len, "%s must be an integer from %u to %u", name, (unsigned)min, (unsigned)max);
        return false;
    }
    *out = (uint32_t)value;
    return true;
}

/** Reads a required boolean argument. */
static bool read_bool(const cJSON *root, const char *name, bool *out, char *error, size_t error_len)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, name); /* Member under test. */

    if (item == NULL) {
        snprintf(error, error_len, "%s is required", name);
        return false;
    }
    if (!cJSON_IsBool(item)) {
        snprintf(error, error_len, "%s must be a boolean", name);
        return false;
    }
    *out = cJSON_IsTrue(item);
    return true;
}

esp_err_t pd_ext_probe(httpd_req_t *req)
{
    size_t written = 0; /* Document length. */

    breath_control_get(&s_snapshot);
    if (!breath_probe_render(&s_snapshot, s_report, sizeof(s_report), &written)) {
        /* The renderer wrote no document: never send partial JSON. */
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "text/plain");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        return httpd_resp_sendstr(req, "probe report is larger than the report buffer");
    }
    httpd_resp_set_status(req, "200 OK");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, s_report, (ssize_t)written);
}

void pd_ext_info_json(pd_ext_info_stage_t stage, cJSON *object)
{
    if (stage == PD_EXT_INFO_FEATURES) {
        cJSON_AddBoolToObject(object, "audio", false);
        cJSON_AddBoolToObject(object, "logo", false);
        cJSON_AddBoolToObject(object, "ring", false);
    } else if (stage == PD_EXT_INFO_FIELDS) {
        cJSON_AddStringToObject(object, "family", BREATH_FAMILY_NAME);
        cJSON_AddNumberToObject(object, "probe_schema_version", BREATH_PROBE_SCHEMA_VERSION);
        cJSON_AddStringToObject(object, "probe_api", BREATH_PROBE_ROUTE);
        cJSON_AddNumberToObject(object, "app_slot_bytes", BREATH_APP_SLOT_BYTES);
    } else if (stage == PD_EXT_INFO_FAMILY) {
        cJSON_AddBoolToObject(object, "light", false);
        cJSON_AddBoolToObject(object, "power", false);
        cJSON_AddBoolToObject(object, "touch", false);
        cJSON_AddBoolToObject(object, "heater", true);
        cJSON_AddBoolToObject(object, "probe", true);
    }
}

bool pd_ext_command(const char *name, const cJSON *root, pd_ext_command_result_t *result)
{
    breath_request_t request; /* Owner request under construction. */
    char error[96] = "";      /* Parse error. */
    uint32_t value;           /* Integer argument. */
    bool on;                  /* Boolean argument. */

    memset(&request, 0, sizeof(request));
    if (strcmp(name, "probe_led") == 0) {
        static const char *const allowed[] = {"cmd", "gpio", "duration_ms"}; /* Exact member set. */

        if (!keys_exact(root, allowed, sizeof(allowed) / sizeof(allowed[0]), error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        if (!read_uint(root, "gpio", true, 0u, 0u, 255u, &value, error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        if (!led_gpio_valid((int)value)) {
            fail(result, 400u, "gpio must be 4, 5, 6, or 21");
            return true;
        }
        request.gpio = (int)value;
        if (!read_uint(root, "duration_ms", false, BREATH_LED_DEFAULT_MS, BREATH_LED_MIN_MS, BREATH_LED_MAX_MS,
                       &request.duration_ms, error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        request.kind = BREATH_REQUEST_LED;
    } else if (strcmp(name, "probe_blower") == 0) {
        if (!read_bool(root, "on", &on, error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        if (on) {
            static const char *const allowed_on[] = {"cmd", "on", "duration_ms"}; /* Members of an on request. */

            if (!keys_exact(root, allowed_on, sizeof(allowed_on) / sizeof(allowed_on[0]), error, sizeof(error))) {
                fail(result, 400u, error);
                return true;
            }
            if (!read_uint(root, "duration_ms", false, BREATH_BLOWER_DEFAULT_MS, BREATH_BLOWER_MIN_MS,
                           BREATH_BLOWER_MAX_MS, &request.duration_ms, error, sizeof(error))) {
                fail(result, 400u, error);
                return true;
            }
        } else {
            static const char *const allowed_off[] = {"cmd", "on"}; /* Members of an off request. */

            if (!keys_exact(root, allowed_off, sizeof(allowed_off) / sizeof(allowed_off[0]), error, sizeof(error))) {
                fail(result, 400u, error);
                return true;
            }
        }
        request.kind = BREATH_REQUEST_BLOWER;
        request.on = on;
    } else if (strcmp(name, "probe_heater_pulse") == 0) {
        static const char *const allowed[] = {"cmd", "duration_ms", "target_c"}; /* Exact member set. */

        if (!keys_exact(root, allowed, sizeof(allowed) / sizeof(allowed[0]), error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        if (!read_uint(root, "duration_ms", true, 0u, BREATH_HEATER_MIN_MS, BREATH_HEATER_MAX_MS,
                       &request.duration_ms, error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        if (cJSON_GetObjectItemCaseSensitive(root, "target_c") != NULL &&
            !read_uint(root, "target_c", true, 0u, BREATH_HEATER_TARGET_MIN_C, BREATH_HEATER_TARGET_MAX_C,
                       &request.target_c, error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        request.kind = BREATH_REQUEST_HEATER;
    } else if (strcmp(name, "probe_stop") == 0) {
        static const char *const allowed[] = {"cmd"}; /* Exact member set. */

        if (!keys_exact(root, allowed, sizeof(allowed) / sizeof(allowed[0]), error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        request.kind = BREATH_REQUEST_STOP;
    } else {
        return false; /* The core answers 404. */
    }
    set_result(result, breath_control_request(&request));
    return true;
}
