/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Light extension web parts: the printer and light members of the state document, the light members of
 * /api/info, the printer and light commands, the printer list route, and the audio route. The core web
 * module calls them through the pd_ext.h hooks.
 * Owner: light extension. Contract: pd_ext.h. The code was moved from pd_web.c.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_err.h"
#include "esp_http_server.h"

#include "pd.h"
#include "pd_ext.h"
#include "pd_web_internal.h"

/** Largest number of discovered printers returned by the API. */
#define PD_WEB_PRINTER_MAX 8

/** Adds a string member, substituting an empty string for NULL. */
static void add_string(cJSON *object, const char *name, const char *value)
{
    cJSON_AddStringToObject(object, name, value != NULL ? value : "");
}

/** Adds an integer member, or null when the value is negative. */
static void add_int_or_null(cJSON *object, const char *name, int32_t value)
{
    if (value < 0) {
        cJSON_AddNullToObject(object, name);
    } else {
        cJSON_AddNumberToObject(object, name, (double)value);
    }
}

/** Adds an RSSI member in dBm, or null when the value is -128 (unknown). */
static void add_rssi_or_null(cJSON *object, const char *name, int8_t dbm)
{
    if (dbm == INT8_MIN) {
        cJSON_AddNullToObject(object, name);
    } else {
        cJSON_AddNumberToObject(object, name, (double)dbm);
    }
}

/** Adds a float member, or null when the value is not finite. */
static void add_float_or_null(cJSON *object, const char *name, float value)
{
    if (isfinite(value)) {
        cJSON_AddNumberToObject(object, name, (double)value);
    } else {
        cJSON_AddNullToObject(object, name);
    }
}

/** Copies the printer snapshot at the position of the old printer getter. */
void pd_ext_state_printer_capture(pd_ext_state_capture_t *out)
{
    pd_printer_get(&out->printer);
}

/** Copies the sharing status at the position of the old sharing getter. */
void pd_ext_state_relay_capture(pd_ext_state_capture_t *out)
{
    pd_relay_status(&out->relay);
}

/** Appends the printer object to the state document. Returns false on a fatal allocation failure. */
bool pd_ext_state_printer_json(cJSON *root, const pd_settings_t *settings, pd_ext_state_capture_t *capture,
                               int64_t now_us)
{
    /* Printer snapshot copied by pd_ext_state_printer_capture(). */
    const pd_printer_snapshot_t *printer = &capture->printer;
    /* Sharing status copied by pd_ext_state_relay_capture(). */
    const pd_relay_status_t *relay = &capture->relay;
    /* Text of the current printer stage. */
    char stage_text[32];
    /* The printer object of the state document. */
    cJSON *node;

    node = cJSON_AddObjectToObject(root, "printer");
    if (node == NULL) {
        return false;
    }
    add_string(node, "source", pd_source_name(printer->source));
    add_string(node, "link", pd_link_name(printer->link));
    add_string(node, "phase", pd_phase_name(printer->phase));
    add_int_or_null(node, "progress", printer->progress);
    add_int_or_null(node, "fan", printer->fan);
    add_int_or_null(node, "remaining_min", printer->remaining_min);
    add_int_or_null(node, "layer", printer->layer);
    add_int_or_null(node, "total_layers", printer->total_layers);
    add_float_or_null(node, "nozzle", printer->nozzle);
    add_float_or_null(node, "nozzle_target", printer->nozzle_target);
    add_float_or_null(node, "bed", printer->bed);
    add_float_or_null(node, "bed_target", printer->bed_target);
    add_int_or_null(node, "stage", (int32_t)printer->stage);
    add_string(node, "stage_text", pd_stage_text(printer->stage, stage_text, sizeof(stage_text)));
    cJSON_AddBoolToObject(node, "error", printer->error);
    cJSON_AddBoolToObject(node, "warning", printer->warning);
    cJSON_AddNumberToObject(node, "print_error", (double)printer->print_error);
    add_string(node, "job", printer->job);
    if (printer->last_report_us <= 0) {
        cJSON_AddNullToObject(node, "age_s");
    } else {
        /* Age of the last valid report in seconds, never negative. */
        int64_t age_s = (now_us - printer->last_report_us) / 1000000;

        if (age_s < 0) {
            age_s = 0;
        }
        cJSON_AddNumberToObject(node, "age_s", (double)age_s);
    }
    cJSON_AddNumberToObject(node, "full_wait_s", (double)pd_printer_full_wait_s());
    add_string(node, "name", settings->printer.pr_name);
    add_string(node, "model", settings->printer.pr_model);
    add_string(node, "serial", settings->printer.pr_serial);
    add_string(node, "ip", settings->printer.pr_ip);
    add_string(node, "relay", pd_relay_role_name(relay->role));
    add_string(node, "relay_ip", relay->peer_ip);
    add_rssi_or_null(node, "relay_rssi", relay->peer_rssi);
    add_rssi_or_null(node, "rssi_smooth", relay->self_rssi);
    return true;
}

/** Copies the light status at the position of the old light status getter. */
void pd_ext_state_status_capture(pd_ext_state_capture_t *out)
{
    pd_light_status(&out->status);
}

/** Copies the main LED frame and formats it as hex, at the position of the old frame getter. */
void pd_ext_state_frame_capture(pd_ext_state_capture_t *out)
{
    /* Current LED frame copied from the light module. */
    pd_rgb_t pixels[PD_LED_MAX];
    /* LED count returned by the light module. */
    size_t led_count;
    /* Loop index over the LED frame. */
    size_t i;

    led_count = pd_light_frame(pixels, PD_LED_MAX);
    if (led_count > PD_LED_MAX) {
        led_count = PD_LED_MAX;
    }
    for (i = 0; i < led_count; i++) {
        snprintf(&out->frame_hex[i * 6], 7, "%02x%02x%02x", (unsigned)pixels[i].r,
                 (unsigned)pixels[i].g, (unsigned)pixels[i].b);
    }
    out->frame_hex[led_count * 6] = '\0';
}

/** Appends the light object to the state document, and the logo frame when the product has a logo. */
bool pd_ext_state_json(cJSON *root, pd_ext_state_capture_t *capture)
{
    /* Light status copied by pd_ext_state_status_capture(). */
    const pd_light_status_t *light = &capture->status;
    /* Logo frame copied from the light module. */
    pd_rgb_t pixels[PD_LED_MAX];
    /* Hex form of the logo frame. It reuses the main frame buffer, which the document already copied. */
    char *frame_hex = capture->frame_hex;
    /* LED count returned by the light module. */
    size_t led_count;
    /* Loop index over the LED frame. */
    size_t i;
    /* The light object of the state document. */
    cJSON *node;

    node = cJSON_AddObjectToObject(root, "light");
    if (node == NULL) {
        return false;
    }
    cJSON_AddBoolToObject(node, "power", light->power);
    cJSON_AddBoolToObject(node, "standby", light->standby);
    add_string(node, "state", pd_state_name(light->state));
    cJSON_AddBoolToObject(node, "finish_hold", light->finish_hold);
    if (light->preview) {
        /* Preview description inside the light object. */
        cJSON *preview = cJSON_AddObjectToObject(node, "preview");

        if (preview != NULL) {
            add_string(preview, "state", pd_state_name(light->preview_state));
            cJSON_AddNumberToObject(preview, "left_s", (double)light->preview_left_s);
        }
    } else {
        cJSON_AddNullToObject(node, "preview");
    }
    cJSON_AddBoolToObject(node, "color_test", light->color_test);
    cJSON_AddBoolToObject(node, "stream", light->stream);
    if (pd_product()->audio) {
        /* Microphone status for music mode: "off", "running", or "failed". */
        add_string(node, "mic", pd_audio_state());
    }
    add_string(node, "frame", capture->frame_hex);
    if (pd_product()->logo != NULL) {
        /* Logo frame, converted into the same buffers after the ring frame was copied into the document. */
        led_count = pd_light_logo_frame(pixels, PD_LED_MAX);
        if (led_count > PD_LED_MAX) {
            led_count = PD_LED_MAX;
        }
        for (i = 0; i < led_count; i++) {
            snprintf(&frame_hex[i * 6], 7, "%02x%02x%02x", (unsigned)pixels[i].r,
                     (unsigned)pixels[i].g, (unsigned)pixels[i].b);
        }
        frame_hex[led_count * 6] = '\0';
        add_string(node, "logo_frame", frame_hex);
    }
    return true;
}

/** Appends the light members of the /api/info document. */
void pd_ext_info_json(pd_ext_info_stage_t stage, cJSON *object)
{
    /* Effect array under construction. */
    cJSON *list;
    /* Loop index over the effects. */
    int fx;

    if (stage == PD_EXT_INFO_FEATURES) {
        cJSON_AddBoolToObject(object, "audio", pd_product()->audio);
        cJSON_AddBoolToObject(object, "logo", pd_product()->logo != NULL);
        cJSON_AddBoolToObject(object, "ring", pd_product()->ring);
        return;
    }
    if (stage == PD_EXT_INFO_FAMILY) {
        cJSON_AddBoolToObject(object, "light", true);
        cJSON_AddBoolToObject(object, "power", false);
        cJSON_AddBoolToObject(object, "touch", false);
        return;
    }
    list = cJSON_AddArrayToObject(object, "effects");
    for (fx = 0; list != NULL && fx < PD_FX_COUNT; fx++) {
        if ((pd_product()->fx_mask & PD_FX_BIT(fx)) != 0) {
            cJSON_AddItemToArray(list, cJSON_CreateString(pd_fx_name((pd_fx_t)fx)));
        }
    }
    list = cJSON_AddArrayToObject(object, "logo_effects");
    for (fx = 0; list != NULL && pd_product()->logo != NULL && fx < PD_FX_COUNT; fx++) {
        if ((pd_product()->logo->fx_mask & PD_FX_BIT(fx)) != 0) {
            cJSON_AddItemToArray(list, cJSON_CreateString(pd_fx_name((pd_fx_t)fx)));
        }
    }
    cJSON_AddNumberToObject(object, "logo_count", pd_product()->logo != NULL ? pd_product()->logo->count : 0);
}

/** Runs the light commands (power, preview, preview_stop, color_test, lighting_reset) and the printer commands (printer_scan, refresh). Returns true when the name is recognized. */
static bool run_command(const char *name, const cJSON *root, bool *ok, char *message, size_t message_size)
{
    /* Result of the called function. */
    esp_err_t err;

    if (strcmp(name, "power") == 0) {
        /* The on member of a power command. */
        cJSON *on = cJSON_GetObjectItemCaseSensitive(root, "on");

        if (!cJSON_IsBool(on)) {
            *ok = false;
            snprintf(message, message_size, "power needs a boolean on field");
        } else {
            /* Partial settings document for the light group. */
            char patch[48];
            /* Change mask returned by the settings module. */
            uint32_t changed = 0;

            snprintf(patch, sizeof(patch), "{\"light\":{\"power\":%s}}",
                     cJSON_IsTrue(on) ? "true" : "false");
            err = pd_settings_apply_json(patch, strlen(patch), true, &changed, message,
                                         message_size);
            if (err != ESP_OK) {
                *ok = false;
            }
        }
    } else if (strcmp(name, "preview") == 0) {
        /* The state member of a preview command. */
        cJSON *state = cJSON_GetObjectItemCaseSensitive(root, "state");
        /* The seconds member of a preview command. */
        cJSON *seconds = cJSON_GetObjectItemCaseSensitive(root, "seconds");
        /* Parsed light state. */
        pd_state_id_t state_id = PD_ST_IDLE;
        /* Preview duration in seconds. */
        int value = 15;

        if (!cJSON_IsString(state) || !pd_state_parse(state->valuestring, &state_id)) {
            *ok = false;
            snprintf(message, message_size, "unknown light state");
        } else {
            if (cJSON_IsNumber(seconds)) {
                value = seconds->valueint;
            }
            if (value < 1 || value > 60) {
                *ok = false;
                snprintf(message, message_size, "preview seconds must be 1 to 60");
            } else {
                err = pd_light_preview(state_id, (uint16_t)value);
                if (err != ESP_OK) {
                    *ok = false;
                    snprintf(message, message_size, "cannot start the preview: %s",
                             esp_err_to_name(err));
                }
            }
        }
    } else if (strcmp(name, "preview_stop") == 0) {
        pd_light_preview_stop();
    } else if (strcmp(name, "color_test") == 0) {
        err = pd_light_color_test();
        if (err != ESP_OK) {
            *ok = false;
            snprintf(message, message_size, "cannot start the color test: %s",
                     esp_err_to_name(err));
        }
    } else if (strcmp(name, "printer_scan") == 0) {
        err = pd_printer_scan_start();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            *ok = false;
            snprintf(message, message_size, "cannot start the printer scan: %s",
                     esp_err_to_name(err));
        }
    } else if (strcmp(name, "refresh") == 0) {
        err = pd_printer_request_full();
        if (err != ESP_OK) {
            /* Seconds until a full report is allowed again. */
            uint32_t wait_s = pd_printer_full_wait_s();

            *ok = false;
            if (wait_s > 0) {
                snprintf(message, message_size, "full report not due for %u s",
                         (unsigned)wait_s);
            } else {
                snprintf(message, message_size, "cannot request a full report: %s",
                         esp_err_to_name(err));
            }
        }
    } else if (strcmp(name, "lighting_reset") == 0) {
        err = pd_settings_reset_lighting();
        if (err != ESP_OK) {
            *ok = false;
            snprintf(message, message_size, "cannot reset the lighting: %s",
                     esp_err_to_name(err));
        }
    } else {
        return false;
    }
    return true;
}

bool pd_ext_command(const char *name, const cJSON *root, pd_ext_command_result_t *result)
{
    /* False when the command failed. */
    bool ok = true;
    /* True when the name is recognized. */
    bool known = run_command(name, root, &ok, result->error, sizeof(result->error));

    result->ok = ok;
    result->status = ok ? 200u : 400u;
    return known;
}

/** Serves GET /api/audio, or a 404 on a product without audio. ?reset=1 clears the statistics first; ?gain_db=N also queues a gain change. */
esp_err_t pd_ext_audio(httpd_req_t *req)
{
    /* Query string copy. Both keys fit; a longer query is rejected. */
    char query[64] = "";
    /* Value of the gain_db key. */
    char gain[8] = "";
    /* Value of the reset key. */
    char reset[4] = "";
    /* Requested gain in dB, -1 when absent. */
    long gain_db = -1;
    /* Text after the parsed gain number. */
    char *end = NULL;
    /* Result of the query and reset calls. */
    esp_err_t err;

    if (!pd_product()->audio) {
        return pd_web_send_error(req, "404 Not Found", "this product has no audio");
    }
    err = httpd_req_get_url_query_str(req, query, sizeof(query));
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        return pd_web_send_error(req, "400 Bad Request", "query is too long");
    }
    err = httpd_query_key_value(query, "gain_db", gain, sizeof(gain));
    if (err == ESP_OK) {
        gain_db = strtol(gain, &end, 10);
    }
    if ((err != ESP_OK && err != ESP_ERR_NOT_FOUND) || (err == ESP_OK && (end == gain || *end != '\0' || gain_db < 0))) {
        return pd_web_send_error(req, "400 Bad Request", "gain_db must be 0, 6, 12, 18, 24, 30, 36, or 42");
    }
    httpd_query_key_value(query, "reset", reset, sizeof(reset));
    if (gain_db >= 0 || strcmp(reset, "1") == 0) {
        err = pd_audio_reset((int)(gain_db > 42 ? 43 : gain_db));
        if (err == ESP_ERR_INVALID_ARG) {
            return pd_web_send_error(req, "400 Bad Request", "gain_db must be 0, 6, 12, 18, 24, 30, 36, or 42");
        }
        if (err != ESP_OK) {
            return pd_web_send_error(req, "409 Conflict", "audio capture is not running");
        }
    }
    return pd_web_send_json_owned(req, "200 OK", pd_audio_diag_json());
}

/** Serves GET /api/printers. */
esp_err_t pd_ext_printers(httpd_req_t *req)
{
    /* Discovery results copied from the printer module. */
    pd_found_printer_t *printers;
    /* Number of results copied. */
    size_t count;
    /* True while a scan is running. */
    bool busy = false;
    /* Root of the response document. */
    cJSON *root;
    /* Printers array of the response document. */
    cJSON *array;
    /* Serialized response document. */
    char *json;
    /* Loop index over the results. */
    size_t i;

    printers = malloc(sizeof(*printers) * PD_WEB_PRINTER_MAX);
    if (printers == NULL) {
        return pd_web_send_error(req, "500 Internal Server Error", "out of memory");
    }
    count = pd_printer_scan_results(printers, PD_WEB_PRINTER_MAX, &busy);
    root = cJSON_CreateObject();
    if (root == NULL) {
        free(printers);
        return pd_web_send_error(req, "500 Internal Server Error", "out of memory");
    }
    cJSON_AddBoolToObject(root, "busy", busy);
    array = cJSON_AddArrayToObject(root, "printers");
    if (array != NULL) {
        for (i = 0; i < count; i++) {
            /* One printer record. */
            cJSON *item = cJSON_CreateObject();

            if (item == NULL) {
                break;
            }
            add_string(item, "serial", printers[i].serial);
            add_string(item, "ip", printers[i].ip);
            add_string(item, "model", printers[i].model);
            add_string(item, "name", printers[i].name);
            cJSON_AddItemToArray(array, item);
        }
    }
    free(printers);
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return pd_web_send_json_owned(req, "200 OK", json);
}
