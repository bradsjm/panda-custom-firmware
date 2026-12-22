/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Host fakes of every boundary that the compiled light modules call: the product descriptor, the settings store,
 * the state log, the network and Home Assistant status, the light engine, the printer transport, the relay, SSDP,
 * the audio statistics, and the private Home Assistant helpers.
 *
 * The values are fixed. The same file is used for the baseline source tree and the working tree, so a rendered
 * difference can only come from the compiled light modules.
 */
#include <ctype.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "esp_err.h"
#include "esp_http_server.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "pd.h"
#include "pd_ext.h"
#include "pd_ha_internal.h"
#include "pd_light.h"
#include "pd_printer.h"
#include "pd_relay.h"
#include "pd_ssdp.h"
#include "pd_web_internal.h"

/* ------------------------------------------------------------------------------------------ Fixed product descriptor */

/** Status V1 product descriptor, the same identity as products/status/main/app_main.c. */
static const pd_audio_hw_t k_audio = {.i2c_sda = 2, .i2c_scl = 3, .i2s_mclk = 0, .i2s_bclk = 1, .i2s_ws = 4, .i2s_din = 10};
/** Effects of the Panda Status V1 bar: static through cylon plus the four themes and dual heat. Test-local copy
 * of the product mask. */
#define PD_FX_MASK_STATUS (((PD_FX_BIT(PD_FX_CYLON) << 1) - 1u) | PD_FX_BIT(PD_FX_LAGOON) | PD_FX_BIT(PD_FX_SUNSET) | \
                           PD_FX_BIT(PD_FX_ARCADE) | PD_FX_BIT(PD_FX_PRISM) | PD_FX_BIT(PD_FX_DUAL_HEAT))
static const pd_product_t s_product = {
    .family = PD_FAMILY_ID_LIGHT,
    .name = "Panda Status",
    .model = "Panda Status V1",
    .stock_project = "panda_status",
    .hostname_default = "pandastatus",
    .ap_ssid_prefix = "PandaStatus-",
    .ha_id = "panda_status",
    .ha_origin_name = "Panda Status firmware",
    .ha_origin_url = "https://github.com/bradsjm/panda-custom-firmware",
    .led_gpio = 5,
    .button_gpio = 9,
    .led_count_default = 25,
    .fx_mask = PD_FX_MASK_STATUS,
    .ring = false,
    .audio = &k_audio,
    .logo = NULL,
    .fan_gpio = -1,
};

/** Returns the fixed product descriptor. */
const pd_product_t *pd_product(void)
{
    return &s_product;
}

/* ------------------------------------------------------------------------------------------ Settings and state store */

/** Settings that pd_settings_get returns. */
static pd_settings_t s_settings;
/** True when the last pd_settings_update() call ran its mutator. */
static bool s_update_ran;
/** Result of the last pd_settings_update() mutator. */
static bool s_update_accepted;
/** Number of state touches. */
static unsigned s_touches;
/** Number of activity records. */
static unsigned s_activity;

/** Replaces the settings that the boundary returns. */
void test_settings_set(const pd_settings_t *s)
{
    s_settings = *s;
    s_update_ran = false;      /* Each case starts with no recorded mutator decision. */
    s_update_accepted = false;
}

void pd_settings_get(pd_settings_t *out)
{
    *out = s_settings;
}

esp_err_t pd_settings_apply_json(const char *json, size_t len, bool persist, uint32_t *changed_mask, char *err,
                                 size_t err_len)
{
    (void)json;
    (void)len;
    (void)persist;
    (void)err;
    (void)err_len;
    if (changed_mask != NULL) {
        *changed_mask = 0;
    }
    return ESP_OK;
}

esp_err_t pd_settings_update(pd_settings_mutate_fn mutate, void *ctx, bool persist, uint32_t *changed_mask,
                             char *err, size_t err_len)
{
    pd_settings_t cand; /* Candidate record that the mutator edits. */
    char sink[96];      /* Refusal buffer when the caller passes none. */

    (void)persist;
    if (changed_mask != NULL) {
        *changed_mask = 0;
    }
    if (err == NULL || err_len == 0) {
        err = sink;
        err_len = sizeof(sink);
    }
    err[0] = '\0';
    cand = s_settings;
    s_update_ran = true;
    s_update_accepted = mutate(&cand, ctx, err, err_len);
    if (!s_update_accepted) {
        return ESP_ERR_INVALID_ARG;
    }
    s_settings = cand;
    return ESP_OK;
}

/** Returns true when the last pd_settings_update() call ran the mutator, so a caller can assert its decision. */
bool test_update_ran(void)
{
    return s_update_ran;
}

/** Returns true when the mutator of the last pd_settings_update() call accepted its candidate. */
bool test_update_accepted(void)
{
    return s_update_accepted;
}

esp_err_t pd_settings_reset_lighting(void)
{
    return ESP_OK;
}

void pd_state_touch(void)
{
    s_touches++;
}

void pd_activity(void)
{
    s_activity++;
}

int64_t esp_timer_get_time(void)
{
    return 0;
}

void pd_log_event(pd_log_level_t level, const char *fmt, ...)
{
    (void)level;
    (void)fmt;
}

size_t pd_log_get(pd_event_t *out, size_t max, uint32_t *seq)
{
    if (seq != NULL) {
        *seq = 12;
    }
    if (max == 0) {
        return 0;
    }
    memset(out, 0, sizeof(*out));
    out->uptime_s = 350;
    out->level = PD_LOG_INFO;
    snprintf(out->msg, sizeof(out->msg), "Printer paused");
    return 1;
}

uint32_t pd_log_seq(void)
{
    return 12;
}

void pd_net_status(pd_net_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->sta_configured = true;
    out->sta_connected = true;
    snprintf(out->sta_ip, sizeof(out->sta_ip), "192.168.1.50");
    snprintf(out->ssid, sizeof(out->ssid), "workshop");
    out->rssi = -46;
    out->sta_since_s = 120;
    snprintf(out->ap_ip, sizeof(out->ap_ip), PD_AP_IP_DEFAULT);
    snprintf(out->ap_ssid, sizeof(out->ap_ssid), "PandaStatus-1234");
}

void pd_ha_status(pd_ha_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->enabled = true;
    out->connected = true;
    snprintf(out->base, sizeof(out->base), "panda_status/a1b2c3d4e5f6");
}

const char *pd_net_mac_id(void)
{
    return "a1b2c3d4e5f6";
}

/* ------------------------------------------------------------------------------------------ Light engine */

void pd_light_status(pd_light_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->power = true;
    out->standby = false;
    out->state = PD_ST_PRINTING;
    out->finish_hold = false;
    out->preview = false;
    out->preview_state = PD_ST_IDLE;
    out->preview_left_s = 0;
    out->color_test = false;
    out->stream = false;
}

size_t pd_light_frame(pd_rgb_t *out, size_t max)
{
    size_t count = max < 25 ? max : 25;
    for (size_t i = 0; i < count; i++) {
        out[i].r = (uint8_t)(i * 7);
        out[i].g = (uint8_t)(i * 5);
        out[i].b = (uint8_t)(i * 3);
    }
    return count;
}

size_t pd_light_logo_frame(pd_rgb_t *out, size_t max)
{
    (void)out;
    (void)max;
    return 0;
}

esp_err_t pd_light_preview(pd_state_id_t st, uint16_t seconds)
{
    (void)st;
    (void)seconds;
    return ESP_OK;
}

void pd_light_preview_stop(void)
{
}

esp_err_t pd_light_color_test(void)
{
    return ESP_OK;
}

const char *pd_audio_state(void)
{
    return "running";
}

char *pd_audio_diag_json(void)
{
    return strdup("{}");
}

esp_err_t pd_audio_reset(int gain_db)
{
    (void)gain_db;
    return ESP_OK;
}

/* ------------------------------------------------------------------------------------------ Printer transport and relay */

void pd_bambu_apply(bool enabled, const char *ip, const char *serial, const char *code, bool retry)
{
    (void)enabled;
    (void)ip;
    (void)serial;
    (void)code;
    (void)retry;
}

esp_err_t pd_bambu_start(void)
{
    return ESP_OK;
}

esp_err_t pd_bambu_request_full(void)
{
    return ESP_OK;
}

uint32_t pd_bambu_full_wait_s(void)
{
    return 0;
}

void pd_bambu_reconnect(void)
{
}

void pd_ddp_apply(bool on)
{
    (void)on;
}

void pd_relay_apply(bool bound, const char *serial, bool retry)
{
    (void)bound;
    (void)serial;
    (void)retry;
}

esp_err_t pd_relay_start(void)
{
    return ESP_OK;
}

esp_err_t pd_relay_request_full(void)
{
    return ESP_OK;
}

void pd_relay_status(pd_relay_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->role = PD_RELAY_DIRECT;
    out->self_rssi = -46;
    out->peer_rssi = -128;
}

esp_err_t pd_ssdp_start(void)
{
    return ESP_OK;
}

esp_err_t pd_ssdp_scan_start(void)
{
    return ESP_OK;
}

size_t pd_ssdp_scan_results(pd_found_printer_t *out, size_t max, bool *busy)
{
    (void)out;
    (void)max;
    if (busy != NULL) {
        *busy = false;
    }
    return 0;
}

/* ------------------------------------------------------------------------------------------ HTTP helpers */

esp_err_t httpd_req_get_url_query_str(httpd_req_t *req, char *buf, size_t buf_len)
{
    (void)req;
    (void)buf;
    (void)buf_len;
    return ESP_ERR_NOT_FOUND;
}

esp_err_t httpd_query_key_value(const char *query, const char *key, char *val, size_t val_size)
{
    (void)query;
    (void)key;
    (void)val;
    (void)val_size;
    return ESP_ERR_NOT_FOUND;
}

esp_err_t pd_web_send_error(httpd_req_t *req, const char *status, const char *message)
{
    (void)req;
    (void)status;
    (void)message;
    return ESP_OK;
}

esp_err_t pd_web_send_json_owned(httpd_req_t *req, const char *status, char *json)
{
    (void)req;
    (void)status;
    free(json);
    return ESP_OK;
}

/* ------------------------------------------------------------------------------------------ FreeRTOS and log */

void host_log(const char *tag, const char *fmt, ...)
{
    (void)tag;
    (void)fmt;
}

/** Captured printer task function. */
static void (*s_task_fn)(void *);
/** Tick waits left before the captured task returns to the test. */
static int s_ticks_left;
/** Jump target that ends one housekeeping tick. */
static jmp_buf s_tick_jmp;

int xTaskCreate(void (*fn)(void *), const char *name, uint32_t stack, void *arg, unsigned prio, TaskHandle_t *out)
{
    (void)name;
    (void)stack;
    (void)arg;
    (void)prio;
    s_task_fn = fn;
    if (out != NULL) {
        *out = (TaskHandle_t)1;
    }
    return pdPASS;
}

uint32_t ulTaskNotifyTake(int clear, uint32_t ticks)
{
    (void)clear;
    (void)ticks;
    if (s_ticks_left <= 0) {
        longjmp(s_tick_jmp, 1);
    }
    s_ticks_left--;
    return 0;
}

void xTaskNotifyGive(TaskHandle_t task)
{
    (void)task;
}

/** Runs the captured printer task for n housekeeping ticks. */
void test_printer_ticks(int n)
{
    if (s_task_fn == NULL) {
        return;
    }
    s_ticks_left = n;
    if (setjmp(s_tick_jmp) == 0) {
        s_task_fn(NULL);
    }
}

/* ------------------------------------------------------------------------------------------ Private HA helpers */

/** Buffer of the last published payload. */
static char s_last_publish[256];
/** Number of publish calls. */
static unsigned s_publishes;

const char *test_last_publish(void)
{
    return s_last_publish;
}

unsigned test_publish_count(void)
{
    return s_publishes;
}

void pd_ha_topic(char *out, size_t len, const char *suffix)
{
    snprintf(out, len, "panda_status/a1b2c3d4e5f6%s", suffix != NULL ? suffix : "");
}

void pd_ha_unique_id(char *out, size_t len, const char *capability)
{
    snprintf(out, len, "panda_status_a1b2c3d4e5f6_%s", capability != NULL ? capability : "");
}

bool pd_ha_text_equals(const char *text, const char *word)
{
    size_t n;

    if (text == NULL || word == NULL) {
        return false;
    }
    while (*text == ' ' || *text == '\t') {
        text++;
    }
    n = strlen(word);
    for (size_t i = 0; i < n; i++) {
        if (tolower((unsigned char)text[i]) != tolower((unsigned char)word[i])) {
            return false;
        }
    }
    text += n;
    while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n') {
        text++;
    }
    return *text == '\0';
}

bool pd_ha_add_str(cJSON *object, const char *key, const char *value)
{
    return object != NULL && value != NULL && cJSON_AddStringToObject(object, key, value) != NULL;
}

bool pd_ha_add_num(cJSON *object, const char *key, double value)
{
    return object != NULL && cJSON_AddNumberToObject(object, key, value) != NULL;
}

bool pd_ha_add_bool(cJSON *object, const char *key, bool value)
{
    return object != NULL && cJSON_AddBoolToObject(object, key, value) != NULL;
}

bool pd_ha_add_null(cJSON *object, const char *key)
{
    return object != NULL && cJSON_AddNullToObject(object, key) != NULL;
}

bool pd_ha_add_array(cJSON *object, const char *key, const char *const *values, size_t count)
{
    cJSON *array;

    if (object == NULL) {
        return false;
    }
    array = cJSON_AddArrayToObject(object, key);
    if (array == NULL) {
        return false;
    }
    for (size_t i = 0; i < count; i++) {
        cJSON *item = cJSON_CreateString(values[i]);
        if (item == NULL || !cJSON_AddItemToArray(array, item)) {
            cJSON_Delete(item);
            return false;
        }
    }
    return true;
}

bool pd_ha_add_availability_entry(cJSON *list, const char *topic)
{
    cJSON *entry;

    if (list == NULL) {
        return false;
    }
    entry = cJSON_CreateObject();
    if (entry == NULL) {
        return false;
    }
    if (!cJSON_AddStringToObject(entry, "topic", topic) || !cJSON_AddItemToArray(list, entry)) {
        cJSON_Delete(entry);
        return false;
    }
    return true;
}

void pd_ha_defer_flush(void)
{
}

bool pd_ha_publish(const char *topic, const char *payload, int qos, int retain)
{
    (void)topic;
    (void)qos;
    (void)retain;
    s_publishes++;
    snprintf(s_last_publish, sizeof(s_last_publish), "%s", payload != NULL ? payload : "");
    return true;
}
