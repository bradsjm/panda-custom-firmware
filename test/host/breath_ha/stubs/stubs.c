/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Host fakes of the boundaries that breath_ha.c calls: the product identity, the settings and owner snapshots, the
 * private Home Assistant helpers, the shared printer status, and the application descriptor. Published documents
 * are recorded so the discovery and state tests can parse exactly what the firmware would publish.
 */
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_err.h"
#include "esp_http_server.h"
#include "esp_timer.h"

#include "pd.h"
#include "pd_ext.h"
#include "pd_ha_internal.h"

#include "breath_change.h"

/* ------------------------------------------------------------------------------------------ Product and helpers */

/** Heater product descriptor. */
static const pd_product_t s_product = {
    .family = PD_FAMILY_ID_HEATER,
    .name = "Panda Breath",
    .model = "Panda Breath",
    .stock_project = "panda_breath",
    .hostname_default = "pandabreath",
    .ap_ssid_prefix = "PandaBreath-",
    .ha_id = "panda_breath",
    .ha_origin_name = "Panda Breath firmware",
    .ha_origin_url = "https://github.com/bradsjm/panda-custom-firmware",
    .button_gpio = -1,
};

const pd_product_t *pd_product(void)
{
    return &s_product;
}

const char *pd_net_mac_id(void)
{
    return "a1b2c3d4e5f6";
}

static const esp_app_desc_t s_desc = {.version = "0.4.0", .project_name = "panda_breath_open"};

const esp_app_desc_t *esp_app_get_description(void)
{
    return &s_desc;
}

int64_t esp_timer_get_time(void)
{
    return 0;
}

void host_log(const char *tag, const char *fmt, ...)
{
    (void)tag;
    (void)fmt;
}

esp_err_t httpd_resp_sendstr(httpd_req_t *req, const char *str)
{
    (void)req;
    (void)str;
    return ESP_OK;
}

/* ------------------------------------------------------------------------------------------ Published documents */

/** Largest captured payload. */
#define CAPTURE_PAYLOAD 4096
/** Largest number of captured publishes. */
#define CAPTURE_COUNT 128

/** One captured publish. */
typedef struct {
    char topic[160];                  /**< Topic. */
    char payload[CAPTURE_PAYLOAD];    /**< Payload. */
    int qos;                          /**< QoS. */
    int retain;                       /**< Retain flag. */
} captured_publish_t;

/** Captured publishes. */
static captured_publish_t s_pub[CAPTURE_COUNT];
/** Number of captured publishes. */
static size_t s_pub_count;
/** Number of deferred flushes. */
static unsigned s_defer_flush;
/** True when the Home Assistant discovery migration flag is set. */
static bool s_ha_migrated;
/** Zero-based index of the publish that must fail, or -1 for none. */
static int s_fail_publish_at = -1;

void pd_ha_topic(char *out, size_t len, const char *suffix)
{
    snprintf(out, len, "panda_breath/a1b2c3d4e5f6%s", suffix != NULL ? suffix : "");
}

void pd_ha_unique_id(char *out, size_t len, const char *capability)
{
    /* The core upper-cases the station MAC on the heater family, so the unique ids carry it upper case. */
    snprintf(out, len, "panda_breath_A1B2C3D4E5F6_%s", capability != NULL ? capability : "");
}

void pd_ha_device_id(char *out, size_t len)
{
    /* Matches the core helper: the device identifier carries the upper-case heater MAC. */
    snprintf(out, len, "panda_breath_A1B2C3D4E5F6");
}

uint32_t pd_printer_full_wait_s(void)
{
    return 0; /* No full report is due in this suite; the printer member shape is what matters. */
}

bool pd_ha_text_equals(const char *text, const char *word)
{
    size_t n; /* Word length. */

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
    return cJSON_AddStringToObject(object, key, value) != NULL;
}

bool pd_ha_add_num(cJSON *object, const char *key, double value)
{
    return cJSON_AddNumberToObject(object, key, value) != NULL;
}

bool pd_ha_add_bool(cJSON *object, const char *key, bool value)
{
    return cJSON_AddBoolToObject(object, key, value) != NULL;
}

bool pd_ha_add_null(cJSON *object, const char *key)
{
    return cJSON_AddNullToObject(object, key) != NULL;
}

bool pd_ha_add_array(cJSON *object, const char *key, const char *const *values, size_t count)
{
    cJSON *array = cJSON_AddArrayToObject(object, key); /* Array. */

    if (array == NULL) {
        return false;
    }
    for (size_t i = 0; i < count; i++) {
        cJSON *item = cJSON_CreateString(values[i]); /* One value. */
        if (item == NULL || !cJSON_AddItemToArray(array, item)) {
            cJSON_Delete(item);
            return false;
        }
    }
    return true;
}

bool pd_ha_add_availability_entry(cJSON *list, const char *topic)
{
    cJSON *entry = cJSON_CreateObject(); /* Availability entry. */

    if (entry == NULL) {
        return false;
    }
    if (!cJSON_AddStringToObject(entry, "topic", topic) || !cJSON_AddItemToArray(list, entry)) {
        cJSON_Delete(entry);
        return false;
    }
    return true;
}

bool pd_ha_publish(const char *topic, const char *payload, int qos, int retain)
{
    if (s_fail_publish_at >= 0 && (int)s_pub_count == s_fail_publish_at) {
        s_pub_count++;
        return false;
    }
    if (s_pub_count >= CAPTURE_COUNT) {
        return false;
    }
    snprintf(s_pub[s_pub_count].topic, sizeof(s_pub[s_pub_count].topic), "%s", topic != NULL ? topic : "");
    snprintf(s_pub[s_pub_count].payload, sizeof(s_pub[s_pub_count].payload), "%s", payload != NULL ? payload : "");
    s_pub[s_pub_count].qos = qos;
    s_pub[s_pub_count].retain = retain;
    s_pub_count++;
    return true;
}

void pd_ha_defer_flush(void)
{
    s_defer_flush++;
}

/* ------------------------------------------------------------------------------------------ State and owner fakes */

/** Applied snapshot that the test sets. */
static breath_snapshot_t s_snapshot;
/** Shared printer snapshot that the test sets. */
static pd_printer_snapshot_t s_printer;
/** Sharing status that the test sets. */
static pd_relay_status_t s_relay;
/** Last change that breath_control_change received. */
static breath_change_t s_change;
/** True when a change was received. */
static bool s_have_change;
/** Persist flag of the last change. */
static bool s_change_persist;
/** Result that breath_control_change returns. */
static breath_result_t s_change_result;

void breath_control_snapshot(breath_snapshot_t *out)
{
    *out = s_snapshot;
}

void breath_control_capture(breath_snapshot_t *snapshot, pd_printer_snapshot_t *printer, pd_relay_status_t *relay)
{
    *snapshot = s_snapshot;
    *printer = s_printer;
    *relay = s_relay;
}

breath_result_t breath_control_change(const breath_change_t *change, bool persist, char *err, size_t err_len)
{
    (void)err;
    (void)err_len;
    if (change != NULL) {
        s_change = *change;
        s_have_change = true;
    }
    s_change_persist = persist;
    return s_change_result;
}

const char *breath_result_text(breath_result_t result)
{
    (void)result;
    return "";
}

void pd_printer_get(pd_printer_snapshot_t *out)
{
    *out = s_printer;
}

void pd_relay_status(pd_relay_status_t *out)
{
    *out = s_relay;
}

/* ------------------------------------------------------------------------------------------ Test controls */

/** Clears the discovery migration flag and the publish failure control. */
void test_reset_migration(void)
{
    s_ha_migrated = false;
    s_fail_publish_at = -1;
}

/** Marks the discovery migration flag as set. */
void test_set_ha_migrated(bool migrated)
{
    s_ha_migrated = migrated;
}

/** Makes the publish at index fail once. */
void test_fail_publish_at(int index)
{
    s_fail_publish_at = index;
}

/** Clears the captured publishes and the change record. */
void test_reset(void)
{
    memset(s_pub, 0, sizeof(s_pub));
    s_pub_count = 0;
    s_defer_flush = 0;
    memset(&s_change, 0, sizeof(s_change));
    s_have_change = false;
    s_change_persist = true;
    s_change_result = breath_result_make(BREATH_STATUS_OK, BREATH_REASON_COMPLETED);
    memset(&s_snapshot, 0, sizeof(s_snapshot));
    memset(&s_printer, 0, sizeof(s_printer));
    memset(&s_relay, 0, sizeof(s_relay));
}

/** Sets the applied snapshot. */
void test_set_snapshot(const breath_snapshot_t *snapshot)
{
    s_snapshot = *snapshot;
}

/** Sets the shared printer snapshot. */
void test_set_printer(const pd_printer_snapshot_t *printer)
{
    s_printer = *printer;
}

/** Sets the sharing status. */
void test_set_relay(const pd_relay_status_t *relay)
{
    s_relay = *relay;
}

/** Returns the last captured publish count. */
size_t test_publish_count(void)
{
    return s_pub_count;
}

/** Returns one captured topic. */
const char *test_publish_topic(size_t index)
{
    return index < s_pub_count ? s_pub[index].topic : "";
}

/** Returns one captured payload. */
const char *test_publish_payload(size_t index)
{
    return index < s_pub_count ? s_pub[index].payload : "";
}

/** Returns one captured QoS. */
int test_publish_qos(size_t index)
{
    return index < s_pub_count ? s_pub[index].qos : -1;
}

/** Returns one captured retain flag. */
int test_publish_retain(size_t index)
{
    return index < s_pub_count ? s_pub[index].retain : -1;
}

/** Returns the number of deferred flushes. */
unsigned test_defer_flush_count(void)
{
    return s_defer_flush;
}

/** Returns true when a change was received, and copies it. */
bool test_last_change(breath_change_t *out, bool *persist)
{
    if (out != NULL) {
        *out = s_change;
    }
    if (persist != NULL) {
        *persist = s_change_persist;
    }
    return s_have_change;
}

/** Sets the result of the next breath_control_change call. */
void test_set_change_result(breath_result_t result)
{
    s_change_result = result;
}

/* ------------------------------------------------------------------------------------------ Store migration flag */

bool breath_store_ha_migrated(void)
{
    return s_ha_migrated;
}

esp_err_t breath_store_set_ha_migrated(void)
{
    s_ha_migrated = true;
    return ESP_OK;
}
