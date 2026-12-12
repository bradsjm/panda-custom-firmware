/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Home Assistant MQTT bridge for the Panda Status light bar.
 *
 * The module owns one esp-mqtt client, one small publisher task, and the inbound command queue.
 * The event handler copies incoming payloads and signals state changes only. All JSON building,
 * publishing, settings writes, and client restarts run in the publisher task.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "mqtt_client.h"
#include "esp_timer.h"
#include "esp_tls_errors.h"

#include "pd.h"
#include "pd_ext.h"
#include "pd_ha_internal.h"
#include "pd_ha_owed.h"

/** Log tag for every message from this module. */
static const char *TAG = "ps_ha";

/** Number of queued inbound messages before new ones are dropped. */
#define HA_QUEUE_DEPTH 8
/** Largest inbound payload accepted, in bytes. */
#define HA_RX_MAX 512
/** Shortest interval between two state publishes, in microseconds. */
#define HA_STATE_MIN_US 500000
/** Interval of the forced state refresh, in microseconds. */
#define HA_STATE_REFRESH_US 30000000
/** Delay between the last HA setting change and the flash write, in microseconds. */
#define HA_FLUSH_DELAY_US 2000000
/** Delay before another client start attempt after a failure, in microseconds. */
#define HA_START_RETRY_US 5000000
/** Publisher task stack size, in bytes. The power family builds smaller documents. On the PWR, 4096 overflowed on the
 * first publish, and 6144 left 572 bytes free after discovery and state, so it keeps 7168. */
#ifdef PD_FAMILY_LIGHT
#define HA_TASK_STACK 8192
#else
#define HA_TASK_STACK 7168
#endif
/** Publisher task priority. */
#define HA_TASK_PRIORITY 4
/**
 * Settings change bits that make pd_ha_apply act. The power bits are not listed: a power or Touch change reaches
 * Home Assistant through the state version that pd_settings_changed() advances, and it needs neither a broker
 * restart nor a new discovery document.
 */
#ifdef PD_FAMILY_LIGHT
#define HA_APPLY_MASK (PD_CHG_HA | PD_CHG_DEVICE | PD_CHG_SOURCE)
/** Settings change bits that publish the device discovery again. */
#define HA_DISCOVERY_MASK (PD_CHG_DEVICE | PD_CHG_SOURCE)
#else
#define HA_APPLY_MASK (PD_CHG_HA | PD_CHG_DEVICE)
/** Settings change bits that publish the device discovery again. */
#define HA_DISCOVERY_MASK PD_CHG_DEVICE
#endif
/** Base of the device-based discovery topic. */
#define HA_DISCOVERY_PREFIX "homeassistant/device"

/** One inbound message copied out of the esp-mqtt event handler. */
typedef struct {
    char topic[64]; /**< Full topic name. */
    char *payload;  /**< Heap copy of the payload, zero terminated. */
    int len;        /**< Payload length in bytes. */
    bool retain;    /**< True when the broker marked the message as retained. */
} ha_msg_t;

/** Guards the status block and the deferred-work flags. */
static SemaphoreHandle_t s_lock;
/** Queue of inbound messages for the publisher task. */
static QueueHandle_t s_queue;
/** Handle of the publisher task. */
static TaskHandle_t s_task;
/** Live esp-mqtt client, owned by the publisher task. */
static esp_mqtt_client_handle_t s_client;
/** Status returned by pd_ha_status. */
static pd_ha_status_t s_status;
/** Station MAC identity used in topics and unique ids. */
static char s_mac[16];
/** Base topic, for example "panda_status/188b0eafdaf0". */
static char s_base[48];
/** True after pd_ha_start created the module resources. */
static bool s_started;
/** Settings version of the cached broker configuration. UINT32_MAX forces the first read. */
static uint32_t s_cfg_version = UINT32_MAX;
/** Cached ha_enabled of the last settings read. */
static bool s_cfg_enabled;
/** Cached non-empty ha_host of the last settings read. */
static bool s_cfg_has_host;
/** Cached ha_discovery of the last settings read. */
static bool s_cfg_discovery;
/** Requests a client stop and start with the current settings. */
static bool s_restart;
/** Broker work still owed in the current connection: availability, discovery or its removal, and subscriptions. */
static pd_ha_owed_t s_owed;
/** Requests one state publish, ignoring the version check. */
static bool s_force_state;
/** True while a debounced settings flush is scheduled. */
static bool s_flush_pending;
/** esp_timer time when the pending flush is due, in microseconds. */
static int64_t s_flush_at_us;
/** esp_timer time before which no new client start is attempted, in microseconds. */
static int64_t s_start_retry_us;
/** esp_timer time of the last state publish attempt, in microseconds. */
static int64_t s_last_state_try_us;
/** State version included in the last successful state publish. */
static uint32_t s_last_state_version;
/** Settings version included in the last successful state publish. */
static uint32_t s_last_settings_version;
/** Topic of the message being reassembled by the event handler. */
static char s_rx_topic[64];
/** Buffer of the message being reassembled by the event handler. */
static char s_rx_buf[HA_RX_MAX + 1]; /* One byte more than the largest payload, for the terminator. */
/** Total length of the message being reassembled, or -1 to drop it. */
static int s_rx_total;
/** Retain flag of the message being reassembled. */
static bool s_rx_retain;

/** Copies a plain-language error into the status block. */
static void ha_set_error(const char *message)
{
    if (s_lock == NULL) {
        return;
    }
    if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        snprintf(s_status.error, sizeof(s_status.error), "%s", message != NULL ? message : "");
        xSemaphoreGive(s_lock);
    }
}

/** Copies the station MAC and rebuilds the base and status topics. */
static void ha_update_base(void)
{
    const char *mac = pd_net_mac_id(); /* Station MAC reported by the network module. */
    if (mac == NULL || mac[0] == '\0') {
        return;
    }
    snprintf(s_mac, sizeof(s_mac), "%s", mac);
#ifdef PD_FAMILY_HEATER
    for (size_t i = 0; s_mac[i] != '\0'; i++) {
        if (s_mac[i] >= 'a' && s_mac[i] <= 'f') {
            s_mac[i] = (char)(s_mac[i] - 'a' + 'A');
        }
    }
#endif
    snprintf(s_base, sizeof(s_base), "%s/%s", pd_product()->ha_id, s_mac);
    if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        snprintf(s_status.base, sizeof(s_status.base), "%s", s_base);
        xSemaphoreGive(s_lock);
    }
}

/**
 * Copies the device identifier "<ha_id>_<MAC>" into out. The heater MAC is upper case, matching the discovery
 * topic and the unique ids. s_mac already carries that case.
 */
void pd_ha_device_id(char *out, size_t len)
{
    if (out == NULL || len == 0) {
        return;
    }
    snprintf(out, len, "%s_%s", pd_product()->ha_id, s_mac);
}

/** Builds a base topic with the given suffix. */
void pd_ha_topic(char *out, size_t len, const char *suffix)
{
    snprintf(out, len, "%s%s", s_base, suffix);
}

/** Builds the retained device discovery topic of this product. */
static void ha_discovery_topic(char *out, size_t len)
{
    char device_id[32]; /* Device identifier. */

    pd_ha_device_id(device_id, sizeof(device_id));
    snprintf(out, len, "%s/%s/config", HA_DISCOVERY_PREFIX, device_id);
}

/** Builds one component unique id. */
void pd_ha_unique_id(char *out, size_t len, const char *capability)
{
    char device_id[32]; /* Device identifier. */

    pd_ha_device_id(device_id, sizeof(device_id));
    snprintf(out, len, "%s_%s", device_id, capability);
}

/** Returns true when a topic is the base topic plus one known suffix. */
static bool ha_topic_is(const char *topic, const char *suffix)
{
    size_t base_len = strlen(s_base); /* Length of the base topic without a suffix. */
    if (s_base[0] == '\0' || strncmp(topic, s_base, base_len) != 0) {
        return false;
    }
    return strcmp(topic + base_len, suffix) == 0;
}

/** Returns the part of a topic after the base topic, or NULL when the topic is not under the base topic. */
static const char *ha_topic_suffix(const char *topic)
{
    size_t base_len = strlen(s_base); /* Length of the base topic without a suffix. */
    if (s_base[0] == '\0' || strncmp(topic, s_base, base_len) != 0) {
        return NULL;
    }
    return topic + base_len;
}

/** Compares a payload with a word after trimming spaces and ignoring case. */
bool pd_ha_text_equals(const char *text, const char *word)
{
    size_t len = 0; /* Length of the trimmed text. */
    size_t word_len = 0; /* Length of the expected word. */
    if (text == NULL || word == NULL) {
        return false;
    }
    while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n') {
        text++;
    }
    len = strlen(text);
    while (len > 0 && (text[len - 1] == ' ' || text[len - 1] == '\t' || text[len - 1] == '\r' ||
                       text[len - 1] == '\n')) {
        len--;
    }
    word_len = strlen(word);
    return len == word_len && strncasecmp(text, word, len) == 0;
}

/** Adds a string member to a JSON object and reports success. */
bool pd_ha_add_str(cJSON *object, const char *key, const char *value)
{
    return cJSON_AddStringToObject(object, key, value) != NULL;
}

/** Adds a number member to a JSON object and reports success. */
bool pd_ha_add_num(cJSON *object, const char *key, double value)
{
    return cJSON_AddNumberToObject(object, key, value) != NULL;
}

/** Adds a boolean member to a JSON object and reports success. */
bool pd_ha_add_bool(cJSON *object, const char *key, bool value)
{
    return cJSON_AddBoolToObject(object, key, value) != NULL;
}

/** Adds a null member to a JSON object and reports success. */
bool pd_ha_add_null(cJSON *object, const char *key)
{
    return cJSON_AddNullToObject(object, key) != NULL;
}

/** Adds an array of strings to a JSON object and reports success. */
bool pd_ha_add_array(cJSON *object, const char *key, const char *const *values, size_t count)
{
    cJSON *array = cJSON_CreateArray(); /* New string array. */
    size_t index = 0;                   /* Loop index over the values. */
    if (array == NULL) {
        return false;
    }
    for (index = 0; index < count; index++) {
        cJSON *item = cJSON_CreateString(values[index]); /* One array entry. */
        if (item == NULL || !cJSON_AddItemToArray(array, item)) {
            cJSON_Delete(item);
            cJSON_Delete(array);
            return false;
        }
    }
    if (!cJSON_AddItemToObject(object, key, array)) {
        cJSON_Delete(array);
        return false;
    }
    return true;
}

/** Adds one {"topic":"..."} availability entry to a list and reports success. */
bool pd_ha_add_availability_entry(cJSON *list, const char *topic)
{
    cJSON *entry = cJSON_CreateObject(); /* New availability entry. */
    if (entry == NULL) {
        return false;
    }
    if (!pd_ha_add_str(entry, "topic", topic) || !cJSON_AddItemToArray(list, entry)) {
        cJSON_Delete(entry);
        return false;
    }
    return true;
}

/**
 * Schedules the debounced settings flush two seconds from now. Every caller is a Home Assistant command handler
 * that runs in the publisher task, so the queue and the task exist whenever this runs: before the lazy publisher
 * task exists there is no command source and nothing calls it, which keeps a pre-task call from scheduling a
 * flush that a later task would write late.
 */
void pd_ha_defer_flush(void)
{
    if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        if (!s_flush_pending) {
            s_flush_at_us = esp_timer_get_time() + HA_FLUSH_DELAY_US;
        }
        s_flush_pending = true;
        xSemaphoreGive(s_lock);
    }
}

/** Saves debounced HA settings, then restarts the bar after one Home Assistant request. */
static bool ha_cmd_restart(const ha_msg_t *message)
{
    esp_err_t err = ESP_OK; /* Result of the settings save before the restart. */
    if (!pd_ha_text_equals(message->payload, "PRESS")) {
        ESP_LOGD(TAG, "Restart command ignored: invalid value");
        return false;
    }
    if (!pd_restart_reserve()) {
        ESP_LOGW(TAG, "Restart ignored: an update or restart is pending");
        return false;
    }
    /* Leave the deferred save in place. It retries a failed write and skips a clean record. */
    err = pd_settings_flush();
    if (err != ESP_OK) {
        pd_restart_cancel();
        ESP_LOGE(TAG, "Settings save failed: %s. Restart cancelled", esp_err_to_name(err));
        pd_log_event(PD_LOG_ERROR, "Settings not saved. Request the restart again");
        return false;
    }
    pd_log_event(PD_LOG_INFO, "Restart requested from Home Assistant");
    pd_restart_later(1000);
    return true;
}

/** Handles one queued inbound message. */
static void ha_handle_message(const ha_msg_t *message)
{
    const char *suffix = NULL; /* Part of the topic after the base topic, or NULL. */

    suffix = ha_topic_suffix(message->topic);
    if (suffix != NULL && pd_ext_ha_input(suffix, message->payload, (size_t)message->len, message->retain)) {
        return;
    }
    if (message->retain) {
        ESP_LOGD(TAG, "Ignored retained command on %s", message->topic);
        return;
    }
    if (ha_topic_is(message->topic, "/restart")) {
        (void)ha_cmd_restart(message);
    } else if (suffix != NULL && pd_ext_ha_command(suffix, message->payload, (size_t)message->len)) {
        /* Handled by the extension commands. */
    } else {
        ESP_LOGD(TAG, "Ignored message on %s", message->topic);
    }
}

/**
 * Records a Home Assistant status message on the esp-mqtt task. An "online" birth message owes availability,
 * discovery, and a state publish again. It is a signal, not a command, so a full command queue cannot drop it.
 * payload is terminated by the reassembly in ha_event_data.
 */
static void ha_status_message(const char *payload)
{
    if (!pd_ha_text_equals(payload, "online")) {
        return;
    }
    if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        pd_ha_owed_request(&s_owed, PD_HA_OWED_AVAILABILITY | PD_HA_OWED_DISCOVERY);
        s_force_state = true;
        xSemaphoreGive(s_lock);
    }
    ha_set_error("");
    ESP_LOGI(TAG, "Home Assistant is online");
}

/** Copies one complete inbound message into the publisher queue. A status message is recorded at once instead. */
static void ha_queue_message(const char *topic, const char *payload, int len, bool retain)
{
    ha_msg_t message = {0}; /* Copy handed to the publisher task. */
    if (len < 0) {
        return;
    }
    if (strcmp(topic, "homeassistant/status") == 0) {
        ha_status_message(payload);
        return;
    }
    message.payload = malloc((size_t)len + 1);
    if (message.payload == NULL) {
        ESP_LOGW(TAG, "Dropped message on %s: out of memory", topic);
        return;
    }
    memcpy(message.payload, payload, (size_t)len);
    message.payload[len] = '\0';
    message.len = len;
    message.retain = retain;
    snprintf(message.topic, sizeof(message.topic), "%s", topic);
    if (xQueueSend(s_queue, &message, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Dropped message on %s: queue full", topic);
        free(message.payload);
    }
}

/** Reassembles MQTT_EVENT_DATA fragments and queues complete messages. */
static void ha_event_data(esp_mqtt_event_handle_t event)
{
    int end = 0; /* Offset just after the current fragment. */
    if (event->current_data_offset == 0) {
        s_rx_total = event->total_data_len;
        s_rx_retain = event->retain;
        s_rx_topic[0] = '\0';
        if (s_rx_total <= 0) {
            return;
        }
        if (s_rx_total > HA_RX_MAX) {
            ESP_LOGW(TAG, "Dropped oversized message (%d bytes)", s_rx_total);
            s_rx_total = -1;
            return;
        }
        if (event->topic == NULL || event->topic_len <= 0 ||
            event->topic_len >= (int)sizeof(s_rx_topic)) {
            ESP_LOGW(TAG, "Dropped message with an invalid topic");
            s_rx_total = -1;
            return;
        }
        memcpy(s_rx_topic, event->topic, (size_t)event->topic_len);
        s_rx_topic[event->topic_len] = '\0';
    }
    if (s_rx_total < 0 || event->data_len < 0 || event->current_data_offset < 0) {
        return;
    }
    if (event->data_len > 0 && event->data == NULL) {
        s_rx_total = -1;
        return;
    }
    end = event->current_data_offset + event->data_len;
    if (end > s_rx_total || end > HA_RX_MAX) {
        s_rx_total = -1;
        return;
    }
    if (event->data_len > 0 && event->data != NULL) {
        memcpy(s_rx_buf + event->current_data_offset, event->data, (size_t)event->data_len);
    }
    if (end < s_rx_total) {
        return;
    }
    s_rx_buf[s_rx_total] = '\0'; /* A status message is compared in place, so the payload is terminated. */
    ha_queue_message(s_rx_topic, s_rx_buf, s_rx_total, s_rx_retain);
    s_rx_total = 0;
}

/** Turns an esp-mqtt error event into a plain-language status message. */
static void ha_event_error(esp_mqtt_event_handle_t event)
{
    const esp_mqtt_error_codes_t *error = event->error_handle; /* MQTT error details. */
    const char *message = "Broker connection failed";          /* Plain-language reason. */
    if (error == NULL) {
        ha_set_error(message);
        return;
    }
    if (error->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
        switch (error->connect_return_code) {
        case MQTT_CONNECTION_REFUSE_BAD_USERNAME:
        case MQTT_CONNECTION_REFUSE_NOT_AUTHORIZED:
            message = "Broker refused login";
            break;
        case MQTT_CONNECTION_REFUSE_ID_REJECTED:
            message = "Broker refused the client id";
            break;
        case MQTT_CONNECTION_REFUSE_SERVER_UNAVAILABLE:
            message = "Broker is unavailable";
            break;
        default:
            message = "Broker refused the connection";
            break;
        }
    } else if (error->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT) {
        if (error->esp_tls_last_esp_err == ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME) {
            message = "Broker host not found";
        } else if (error->esp_tls_last_esp_err == ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT ||
                   error->esp_transport_sock_errno == ETIMEDOUT) {
            message = "Broker did not answer";
        } else if (error->esp_transport_sock_errno == ECONNREFUSED) {
            message = "Broker refused the connection";
        } else if (error->esp_transport_sock_errno == EHOSTUNREACH ||
                   error->esp_transport_sock_errno == ENETUNREACH) {
            message = "Broker is unreachable";
        } else if (error->esp_transport_sock_errno == ECONNRESET) {
            message = "Broker closed the connection";
        }
    } else if (error->error_type == MQTT_ERROR_TYPE_SUBSCRIBE_FAILED) {
        message = "Broker rejected a subscription";
    }
    ESP_LOGW(TAG, "MQTT error: %s", message);
    ha_set_error(message);
}

/** Receives esp-mqtt events and defers all work to the publisher task. */
static void ha_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_mqtt_event_handle_t event = (esp_mqtt_event_handle_t)data; /* MQTT event payload. */
    (void)arg;
    (void)base;
    (void)id;
    if (event == NULL) {
        return;
    }
    switch (event->event_id) {
    case MQTT_EVENT_CONNECTED:
        if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
            s_status.connected = true;
            s_status.error[0] = '\0';
            pd_ha_owed_connect(&s_owed);
            s_force_state = true;
            xSemaphoreGive(s_lock);
        }
        /* The publisher task requests the printer input subscription next, so the link can wait. */
        pd_ext_ha_up(true);
        ESP_LOGI(TAG, "Broker connected");
        break;
    case MQTT_EVENT_DISCONNECTED:
        if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
            s_status.connected = false;
            pd_ha_owed_disconnect(&s_owed);
            xSemaphoreGive(s_lock);
        }
        pd_ext_ha_up(false);
        ESP_LOGW(TAG, "Broker disconnected");
        break;
    case MQTT_EVENT_ERROR:
        ha_event_error(event);
        break;
    case MQTT_EVENT_DATA:
        ha_event_data(event);
        break;
    default:
        break;
    }
}

/** Publishes one payload and reports success. */
bool pd_ha_publish(const char *topic, const char *payload, int qos, int retain)
{
    int message_id = -1; /* esp-mqtt message id, negative on failure. */
    if (s_client == NULL) {
        return false;
    }
    message_id = esp_mqtt_client_publish(s_client, topic, payload, 0, qos, retain);
    if (message_id < 0) {
        ESP_LOGW(TAG, "Publish to %s failed (%d)", topic, message_id);
        return false;
    }
    return true;
}

/** Publishes the device availability as online. Returns true when the client accepted the publish. */
static bool ha_publish_availability(void)
{
    char topic[64]; /* Availability topic. */
    pd_ha_topic(topic, sizeof(topic), "/availability");
    return pd_ha_publish(topic, "online", 1, 1);
}

/** Builds a complete JSON state document for the HA state topic. */
static char *ha_build_state(void)
{
    pd_settings_t settings;         /* Snapshot of the current settings. */
    pd_ext_ha_capture_t capture;    /* Extension state copied for the state document. */
    pd_net_status_t net;            /* Current network status. */
    cJSON *root = NULL;             /* State document root. */
    cJSON *system_object = NULL;    /* System object. */
    pd_event_t event = {0};         /* Newest event log entry. */
    size_t event_count = 0;         /* Number of copied event entries. */
    int64_t uptime_s = 0;           /* Whole seconds since boot. */
    bool ok = true;                 /* True while the document is complete. */
    char *json = NULL;              /* Serialized state document. */

    pd_settings_get(&settings);
    pd_ext_ha_capture(&capture, &settings);
    pd_net_status(&net);
    uptime_s = esp_timer_get_time() / 1000000;

    event_count = pd_log_get(&event, 1, NULL);
    event.msg[sizeof(event.msg) - 1] = '\0';

    root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }
    ok = pd_ext_ha_state_json(root, &settings, &capture, event_count > 0 ? event.msg : "");

    system_object = ok ? cJSON_AddObjectToObject(root, "system") : NULL;
    ok = ok && system_object != NULL;
    if (net.sta_connected) {
        ok = ok && pd_ha_add_num(system_object, "rssi", net.rssi);
    } else {
        ok = ok && pd_ha_add_null(system_object, "rssi");
    }
    ok = ok && pd_ha_add_str(system_object, "ip", net.sta_ip);
    ok = ok && pd_ha_add_num(system_object, "uptime_s", (double)uptime_s);

    if (ok) {
        json = cJSON_PrintUnformatted(root);
    }
    cJSON_Delete(root);
    return json;
}

/** Publishes one retained state document, and the retained logo state document when the product has a logo. */
static bool ha_publish_state(void)
{
    char *json = ha_build_state(); /* Serialized state document. */
    char topic[64];                /* State topic. */
    bool published = false;        /* True when the broker accepted the publish. */
    if (json == NULL) {
        ESP_LOGE(TAG, "State document build failed");
        return false;
    }
    pd_ha_topic(topic, sizeof(topic), "/state");
    published = pd_ha_publish(topic, json, 0, 1);
    cJSON_free(json);
#ifdef PD_FAMILY_LIGHT
    if (published && pd_product()->logo != NULL) {
        json = pd_ext_ha_logo_state();
        if (json == NULL) {
            ESP_LOGE(TAG, "Logo state document build failed");
            return false;
        }
        pd_ha_topic(topic, sizeof(topic), "/logo/state");
        published = pd_ha_publish(topic, json, 0, 1);
        cJSON_free(json);
    }
#endif
    return published;
}

/** Publishes the state when versions changed or the 30 s refresh is due. */
static void ha_publish_state_if_due(bool force)
{
    int64_t now = esp_timer_get_time();        /* Current monotonic time. */
    int64_t last = s_last_state_try_us;        /* Time of the last publish attempt. */
    uint32_t state_version = pd_state_version();       /* Current state version. */
    uint32_t settings_version = pd_settings_version(); /* Current settings version. */
    bool changed = state_version != s_last_state_version ||
                   settings_version != s_last_settings_version; /* Versions moved. */
    bool periodic = now - last >= HA_STATE_REFRESH_US; /* Refresh due. */
    if (last != 0 && now - last < HA_STATE_MIN_US) {
        /* A forced publish that the 500 ms limit stops stays requested for the next tick. */
        if (force && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
            s_force_state = true;
            xSemaphoreGive(s_lock);
        }
        return;
    }
    if (!force && !changed && !periodic) {
        return;
    }
    s_last_state_try_us = now;
    if (ha_publish_state()) {
        s_last_state_version = state_version;
        s_last_settings_version = settings_version;
    } else if (force && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        /* A failed forced publish stays requested, so the next tick after the 500 ms limit tries again. */
        s_force_state = true;
        xSemaphoreGive(s_lock);
    }
}

/* Device-based discovery document builders. */

/**
 * Builds all discovery components of the bar for the current source. Source none has the RGB light with
 * its effects, the Mode select, and the Effect speed number. A printer source has the brightness light
 * and the Music when idle switch. Source ddp has the brightness light only. With removal_stubs set, each component that the source does not have is
 * added with its platform only, so that HA removes it.
 * The Mode select and the Music when idle switch exist only on a product with audio. A product with a
 * logo adds the Logo light and the Logo effect speed number for every source.
 */
static cJSON *ha_build_components(const pd_settings_t *settings, bool removal_stubs)
{
    cJSON *components = cJSON_CreateObject(); /* Component map. */
    cJSON *component = NULL;                  /* Component under construction. */
    char state_topic[64];                     /* Shared state topic. */
    char command_topic[64];                   /* Command topic under construction. */
    char uid[48];                             /* Unique id under construction. */
    bool ok = true;                           /* True while every member was added. */

    if (components == NULL) {
        return NULL;
    }
    pd_ha_topic(state_topic, sizeof(state_topic), "/state");

    if (!pd_ext_ha_components(components, settings, removal_stubs)) {
        cJSON_Delete(components);
        return NULL;
    }

    component = cJSON_AddObjectToObject(components, "restart");
    pd_ha_unique_id(uid, sizeof(uid), "restart");
    pd_ha_topic(command_topic, sizeof(command_topic), "/restart");
    ok = component != NULL && pd_ha_add_str(component, "platform", "button") &&
         pd_ha_add_str(component, "name", "Restart") && pd_ha_add_str(component, "unique_id", uid) &&
         pd_ha_add_str(component, "device_class", "restart") &&
         pd_ha_add_str(component, "entity_category", "config") &&
         pd_ha_add_str(component, "command_topic", command_topic) &&
         pd_ha_add_str(component, "payload_press", "PRESS");
    if (!ok) {
        cJSON_Delete(components);
        return NULL;
    }

    component = cJSON_AddObjectToObject(components, "rssi");
    pd_ha_unique_id(uid, sizeof(uid), "rssi");
    ok = component != NULL && pd_ha_add_str(component, "platform", "sensor") &&
         pd_ha_add_str(component, "name", "Wi-Fi signal") &&
         pd_ha_add_str(component, "unique_id", uid) &&
         pd_ha_add_str(component, "state_topic", state_topic) &&
         pd_ha_add_str(component, "device_class", "signal_strength") &&
         pd_ha_add_str(component, "unit_of_measurement", "dBm") &&
         pd_ha_add_str(component, "state_class", "measurement") &&
         pd_ha_add_str(component, "entity_category", "diagnostic") &&
         pd_ha_add_bool(component, "enabled_by_default", false) &&
         pd_ha_add_str(component, "value_template", "{{ value_json.system.rssi }}");
    if (!ok) {
        cJSON_Delete(components);
        return NULL;
    }

    component = cJSON_AddObjectToObject(components, "ip");
    pd_ha_unique_id(uid, sizeof(uid), "ip");
    ok = component != NULL && pd_ha_add_str(component, "platform", "sensor") &&
         pd_ha_add_str(component, "name", "IP address") &&
         pd_ha_add_str(component, "unique_id", uid) &&
         pd_ha_add_str(component, "state_topic", state_topic) &&
         pd_ha_add_str(component, "entity_category", "diagnostic") &&
         pd_ha_add_str(component, "value_template", "{{ value_json.system.ip }}");
    if (!ok) {
        cJSON_Delete(components);
        return NULL;
    }

    component = cJSON_AddObjectToObject(components, "last_restart");
    pd_ha_unique_id(uid, sizeof(uid), "last_restart");
    ok = component != NULL && pd_ha_add_str(component, "platform", "sensor") &&
         pd_ha_add_str(component, "name", "Last restart") &&
         pd_ha_add_str(component, "unique_id", uid) &&
         pd_ha_add_str(component, "state_topic", state_topic) &&
         pd_ha_add_str(component, "device_class", "timestamp") &&
         pd_ha_add_str(component, "entity_category", "diagnostic") &&
         pd_ha_add_str(component, "value_template",
                    "{{ as_datetime(((now().timestamp() - value_json.system.uptime_s) / 60)"
                    " | round(0) * 60).isoformat() }}");
    if (!ok) {
        cJSON_Delete(components);
        return NULL;
    }
    return components;
}

/** Builds the device connection list with the station MAC and returns it, or NULL. */
static cJSON *ha_build_connections(void)
{
    const char *values[2]; /* Connection kind and address. */
    char address[18];      /* Station MAC with colons. */
    cJSON *list = NULL;    /* List that holds the connection pair. */
    cJSON *pair = NULL;    /* ["mac", "<address>"] pair. */

    snprintf(address, sizeof(address), "%.2s:%.2s:%.2s:%.2s:%.2s:%.2s",
             s_mac, s_mac + 2, s_mac + 4, s_mac + 6, s_mac + 8, s_mac + 10);
    values[0] = "mac";
    values[1] = address;
    list = cJSON_CreateArray();
    pair = list != NULL ? cJSON_CreateStringArray(values, 2) : NULL;
    if (pair == NULL) {
        cJSON_Delete(list);
        return NULL;
    }
    if (!cJSON_AddItemToArray(list, pair)) {
        cJSON_Delete(pair);
        cJSON_Delete(list);
        return NULL;
    }
    return list;
}

/**
 * Builds the device-based discovery document for the current source. With removal_stubs set, it also lists
 * the components that the source does not have with their platform only, which makes HA remove them.
 */
static char *ha_build_discovery(bool removal_stubs)
{
    cJSON *root = cJSON_CreateObject();      /* Discovery document root. */
    cJSON *device = NULL;                    /* Device information. */
    cJSON *connections = NULL;               /* Device connection list. */
    cJSON *availability = NULL;              /* Root availability list. */
    cJSON *origin = NULL;                    /* Origin information. */
    cJSON *components = NULL;                /* Component map. */
    pd_net_status_t net;                     /* Current network status. */
    pd_settings_t settings;                  /* Current settings, which hold the source. */
    char device_id[32];                      /* Device identifier. */
    char availability_topic[64];             /* Bar availability topic. */
    char config_url[32];                     /* Local configuration URL. */
    char *json = NULL;                       /* Serialized discovery document. */
    bool ok = true;                          /* True while every member was added. */

    if (root == NULL) {
        return NULL;
    }
    pd_net_status(&net);
    pd_settings_get(&settings);
    pd_ha_device_id(device_id, sizeof(device_id));
    pd_ha_topic(availability_topic, sizeof(availability_topic), "/availability");

    device = cJSON_AddObjectToObject(root, "device");
    ok = device != NULL && pd_ha_add_str(device, "identifiers", device_id) &&
         pd_ha_add_str(device, "name", pd_product()->name) &&
         pd_ha_add_str(device, "manufacturer", "BIGTREETECH") &&
         pd_ha_add_str(device, "model", pd_product()->model) &&
         pd_ha_add_str(device, "sw_version", esp_app_get_description()->version) &&
         pd_ha_add_str(device, "serial_number", s_mac);
    if (ok) {
        connections = ha_build_connections();
        ok = connections != NULL && cJSON_AddItemToObject(device, "connections", connections);
        if (!ok) {
            cJSON_Delete(connections);
        }
    }
    if (ok && net.sta_ip[0] != '\0') {
        snprintf(config_url, sizeof(config_url), "http://%s/", net.sta_ip);
        ok = pd_ha_add_str(device, "configuration_url", config_url);
    }
    if (ok) {
        availability = cJSON_AddArrayToObject(root, "availability");
        ok = availability != NULL && pd_ha_add_availability_entry(availability, availability_topic);
    }
    origin = ok ? cJSON_AddObjectToObject(root, "origin") : NULL;
    ok = ok && origin != NULL && pd_ha_add_str(origin, "name", pd_product()->ha_origin_name) &&
         pd_ha_add_str(origin, "sw", esp_app_get_description()->version) &&
         pd_ha_add_str(origin, "url", pd_product()->ha_origin_url);
    components = ok ? ha_build_components(&settings, removal_stubs) : NULL;
    if (components == NULL) {
        ok = false;
    } else if (!cJSON_AddItemToObject(root, "components", components)) {
        cJSON_Delete(components);
        ok = false;
    }
    if (ok) {
        json = cJSON_PrintUnformatted(root);
    }
    cJSON_Delete(root);
    return json;
}

/** Publishes one retained discovery document, with or without the removal stubs. */
static bool ha_publish_discovery_document(bool removal_stubs)
{
    char topic[64];                              /* Discovery topic. */
    char *json = ha_build_discovery(removal_stubs); /* Serialized discovery document. */
    bool published = false;                      /* True when the broker accepted the publish. */
    if (json == NULL) {
        ESP_LOGE(TAG, "Discovery document build failed");
        return false;
    }
    ha_discovery_topic(topic, sizeof(topic));
    published = pd_ha_publish(topic, json, 1, 1);
    cJSON_free(json);
    return published;
}

/**
 * Publishes the retained discovery document for the current source. On the light family, a first document lists the
 * components that the source does not have with their platform only, so HA removes them. The
 * second document omits them, and it is the one that the broker keeps. The power family has no absent component; its
 * stub document would hold only the core components, so HA would drop every power entity until the second document. The
 * power family publishes the one full document only.
 */
static bool ha_publish_discovery(void)
{
    bool published; /* Result of the final document. */

    /* The extension runs its migration before the device document and finishes it after the publish attempt. */
    pd_ext_ha_discovery_before();
    published = false;
#ifdef PD_FAMILY_LIGHT
    if (!ha_publish_discovery_document(true)) {
        (void)pd_ext_ha_discovery_after(false);
        return false;
    }
#endif
    published = ha_publish_discovery_document(false);
    /* The hook always runs; incomplete family work keeps the discovery owed like a failed document. */
    return pd_ext_ha_discovery_after(published) && published;
}

/** Removes the discovered device with one empty retained payload. */
static bool ha_clear_discovery(void)
{
    char topic[64]; /* Discovery topic. */

    ha_discovery_topic(topic, sizeof(topic));
    ESP_LOGI(TAG, "Removing Home Assistant discovery");
    return pd_ha_publish(topic, "", 1, 1);
}

/**
 * Subscribes to every inbound topic: the extension topics, /restart, and the Home Assistant status. An empty suffix is
 * an unavailable slot and is skipped. Every topic is tried; returns true when the client accepted all of them.
 */
static bool ha_subscribe_all(void)
{
    char topic[64]; /* Topic under construction. */
    int message_id = -1; /* Subscribe message id, negative on failure. */
    size_t index = 0; /* Loop index over the extension topic suffixes. */
    const char *suffix = NULL; /* Topic suffix of this slot. */
    bool ok = true; /* False after the first refused subscription. */
    for (index = 0; (suffix = pd_ext_ha_topic(index)) != NULL; index++) {
        if (suffix[0] == '\0') {
            continue; /* The product does not have this extension topic. */
        }
        pd_ha_topic(topic, sizeof(topic), suffix);
        message_id = esp_mqtt_client_subscribe(s_client, topic, 1);
        if (message_id < 0) {
            ESP_LOGW(TAG, "Subscribe to %s failed (%d)", topic, message_id);
            ok = false;
        }
    }
    pd_ha_topic(topic, sizeof(topic), "/restart");
    message_id = esp_mqtt_client_subscribe(s_client, topic, 1);
    if (message_id < 0) {
        ESP_LOGW(TAG, "Subscribe to %s failed (%d)", topic, message_id);
        ok = false;
    }
    int status_id = esp_mqtt_client_subscribe(s_client, "homeassistant/status", 1); /* Status subscription. */
    if (status_id < 0) {
        ESP_LOGW(TAG, "Subscribe to homeassistant/status failed (%d)", status_id);
        ok = false;
    }
    return ok;
}

/** Returns the cached discovery setting. The publisher task refreshes the cache in ha_sync. */
static bool ha_discovery_enabled(void)
{
    return s_cfg_discovery;
}

/**
 * Runs the owed broker items in a fixed order: availability, discovery or its removal, subscriptions. Every item runs
 * even when an earlier one failed. Returns the items that failed. The discovery item follows the current setting, so
 * discovery off publishes the empty retained removal; the topic belongs to this device only.
 */
static uint32_t ha_run_owed(uint32_t items)
{
    uint32_t failed = 0; /* Items that the client refused or that could not be built. */

    if ((items & PD_HA_OWED_AVAILABILITY) != 0) {
        pd_ext_ha_reset(); /* The extension availability then publishes again on this tick and retries until it works. */
        if (!ha_publish_availability()) {
            failed |= PD_HA_OWED_AVAILABILITY;
        }
    }
    if ((items & PD_HA_OWED_DISCOVERY) != 0) {
        bool ok = ha_discovery_enabled() ? ha_publish_discovery() : ha_clear_discovery(); /* Result of the item. */
        if (!ok) {
            failed |= PD_HA_OWED_DISCOVERY;
        }
    }
    if ((items & PD_HA_OWED_SUBSCRIPTIONS) != 0 && !ha_subscribe_all()) {
        failed |= PD_HA_OWED_SUBSCRIPTIONS;
    }
    if (failed != 0) {
        ESP_LOGW(TAG, "Broker work failed (items 0x%x), retrying in %u s", (unsigned)failed,
                 (unsigned)(HA_START_RETRY_US / 1000000));
    }
    return failed;
}

/** Creates and starts one esp-mqtt client from the current settings. Reads them itself when a client starts. */
static esp_err_t ha_client_start(void)
{
    pd_settings_t settings;  /* Current settings. */
    char uri[96];          /* Broker URI with scheme, host, and port. */
    char client_id[32];    /* MQTT client id. */
    char will_topic[64];   /* Last-will topic. */
    uint16_t port = 0;     /* Broker port. */
    esp_err_t err = ESP_OK; /* Result of one client call. */
    esp_mqtt_client_config_t config = {0}; /* esp-mqtt configuration. */

    pd_settings_get(&settings);
    port = settings.ha_port != 0 ? settings.ha_port : 1883;
    snprintf(uri, sizeof(uri), "mqtt://%s:%u", settings.ha_host, (unsigned)port);
    snprintf(client_id, sizeof(client_id), "ps_ha_%s", s_mac);
    pd_ha_topic(will_topic, sizeof(will_topic), "/availability");

    config.broker.address.uri = uri;
    config.credentials.client_id = client_id;
    if (settings.ha_user[0] != '\0') {
        config.credentials.username = settings.ha_user;
    }
    if (settings.ha_pass[0] != '\0') {
        config.credentials.authentication.password = settings.ha_pass;
    }
    config.session.keepalive = 30;
    config.session.protocol_ver = MQTT_PROTOCOL_V_3_1_1;
    config.session.last_will.topic = will_topic;
    config.session.last_will.msg = "offline";
    config.session.last_will.msg_len = 7;
    config.session.last_will.qos = 1;
    config.session.last_will.retain = 1;
    config.network.reconnect_timeout_ms = 5000;

    s_client = esp_mqtt_client_init(&config);
    if (s_client == NULL) {
        return ESP_ERR_NO_MEM;
    }
    err = esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, ha_event, NULL);
    if (err != ESP_OK) {
        if (esp_mqtt_client_destroy(s_client) != ESP_OK) {
            ESP_LOGW(TAG, "MQTT client destroy failed");
        }
        s_client = NULL;
        return err;
    }
    ha_set_error("");
    err = esp_mqtt_client_start(s_client);
    if (err != ESP_OK) {
        if (esp_mqtt_client_destroy(s_client) != ESP_OK) {
            ESP_LOGW(TAG, "MQTT client destroy failed");
        }
        s_client = NULL;
        return err;
    }
    return ESP_OK;
}

/** Stops and destroys the current esp-mqtt client. */
static void ha_client_stop(void)
{
    esp_mqtt_client_handle_t client = s_client; /* Client removed from service. */
    esp_err_t err = ESP_OK;                     /* Result of one client call. */
    bool was_connected = false;                 /* True when the broker session was up. */
    if (client == NULL) {
        return;
    }
    if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        was_connected = s_status.connected;
        xSemaphoreGive(s_lock);
    }
    if (was_connected) {
        char topic[64]; /* Availability topic. */
        pd_ha_topic(topic, sizeof(topic), "/availability");
        if (esp_mqtt_client_publish(client, topic, "offline", 0, 1, 1) < 0) {
            ESP_LOGW(TAG, "Offline availability publish failed");
        }
    }
    s_client = NULL;
    s_last_state_try_us = 0;
    pd_ext_ha_reset();
    err = esp_mqtt_client_stop(client);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "MQTT client stop failed: %s", esp_err_to_name(err));
    }
    /* The client task has stopped, so no later connect event can owe work again. */
    if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        pd_ha_owed_disconnect(&s_owed);
        s_status.connected = false;
        xSemaphoreGive(s_lock);
    }
    err = esp_mqtt_client_destroy(client);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "MQTT client destroy failed: %s", esp_err_to_name(err));
    }
    /* The client task has ended, so no later event can set the flag again. */
    pd_ext_ha_up(false);
}

/**
 * Starts or stops the client so that it matches the current settings and network. Reads the settings only when
 * their version moved since the last read; the cached broker configuration then drives the client and the
 * discovery check. Runs in the publisher task only.
 */
static void ha_sync(void)
{
    pd_settings_t settings; /* Current settings, read only when the version moved. */
    uint32_t version;       /* Current settings version. */
    esp_err_t err = ESP_OK; /* Result of a client start. */
    int64_t now = 0;        /* Current monotonic time. */

    if (s_mac[0] == '\0') {
        ha_update_base();
    }
    version = pd_settings_version();
    if (version != s_cfg_version) {
        pd_settings_get(&settings);
        s_cfg_version = version;
        s_cfg_enabled = settings.ha_enabled;
        s_cfg_has_host = settings.ha_host[0] != '\0';
        s_cfg_discovery = settings.ha_discovery;
    }
    if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        s_status.enabled = s_cfg_enabled;
        xSemaphoreGive(s_lock);
    }
    if (!s_cfg_enabled) {
        ha_set_error("");
        ha_client_stop();
        return;
    }
    if (!s_cfg_has_host) {
        ha_set_error("No broker host set");
        ha_client_stop();
        return;
    }
    if (s_mac[0] == '\0') {
        ha_set_error("Device id not ready");
        ha_client_stop();
        return;
    }
    if (!pd_net_sta_up()) {
        ha_set_error("Wi-Fi not connected");
        ha_client_stop();
        return;
    }
    if (s_client != NULL) {
        return;
    }
    now = esp_timer_get_time();
    if (now < s_start_retry_us) {
        return;
    }
    err = ha_client_start();
    if (err != ESP_OK) {
        s_start_retry_us = now + HA_START_RETRY_US;
        ha_set_error("Broker client could not start");
        ESP_LOGE(TAG, "MQTT client start failed: %s", esp_err_to_name(err));
    }
}

/** Flushes settings when the two-second HA debounce expired. */
static void ha_flush_if_due(void)
{
    bool pending = false; /* True while a flush is scheduled. */
    int64_t due = 0;      /* Time when the flush is due. */
    if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        pending = s_flush_pending;
        due = s_flush_at_us;
        xSemaphoreGive(s_lock);
    }
    if (!pending || esp_timer_get_time() < due) {
        return;
    }
    if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        s_flush_pending = false;
        xSemaphoreGive(s_lock);
    }
    esp_err_t err = pd_settings_flush(); /* Result of the NVS write. */
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Settings flush failed: %s", esp_err_to_name(err));
        pd_log_event(PD_LOG_ERROR, "Home Assistant change not saved");
    }
}

/** Runs one publisher-task iteration. */
static void ha_tick(void)
{
    bool restart = false; /* A client restart was requested. */
    bool connected = false; /* The broker session is up. */
    uint32_t items = 0; /* Owed broker items that this pass runs. */
    uint32_t generation = 0; /* Connection generation of this pass. */
    uint32_t failed = 0; /* Items of this pass that failed. */
    bool force_state = false; /* A state publish was requested. */

    if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        restart = s_restart;
        s_restart = false;
        xSemaphoreGive(s_lock);
    }
    if (restart) {
        s_start_retry_us = 0;
        ha_client_stop();
    }
    ha_sync();
    ha_flush_if_due();
    if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        connected = s_status.connected;
        if (connected && s_client != NULL) {
            /* Taken items are no longer owed, so a request during the pass owes its item again. */
            items = pd_ha_owed_take(&s_owed, esp_timer_get_time(), &generation);
            force_state = s_force_state;
            s_force_state = false;
        }
        xSemaphoreGive(s_lock);
    }
    if (s_client == NULL || !connected) {
        return;
    }
    if (items != 0) {
        bool current = false; /* True when the connection of this pass is still the current one. */

        failed = ha_run_owed(items);
        if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
            /* A pass of an older connection changes nothing; a failed item waits for the retry delay. */
            current = pd_ha_owed_done(&s_owed, generation, failed, esp_timer_get_time(), HA_START_RETRY_US);
            xSemaphoreGive(s_lock);
        }
        if (!current) {
            return; /* The broker reconnected during the pass: the new connection runs its own work first. */
        }
    }
    pd_ext_ha_availability(false);
    ha_publish_state_if_due(force_state);
}

/** Publisher task: handles inbound messages and all MQTT writes. */
static void pd_ha_task(void *arg)
{
    (void)arg;
    for (;;) {
        ha_msg_t message = {0}; /* One dequeued inbound message. */
        if (xQueueReceive(s_queue, &message, pdMS_TO_TICKS(100)) == pdTRUE) {
            ha_handle_message(&message);
            free(message.payload);
        }
        ha_tick();
    }
}

/**
 * Creates the inbound queue and the publisher task once. Runs from pd_ha_start or from pd_ha_apply when HA was
 * just enabled. The task is never deleted. A failed creation only logs: the next enable applies again.
 */
static void ha_task_ensure(void)
{
    BaseType_t created; /* Result of the task creation. */

    if (s_lock == NULL) {
        return;
    }
    if (xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) {
        return;
    }
    if (s_queue == NULL) {
        s_queue = xQueueCreate(HA_QUEUE_DEPTH, sizeof(ha_msg_t));
        if (s_queue != NULL) {
            created = xTaskCreate(pd_ha_task, "ps_ha", HA_TASK_STACK, NULL, HA_TASK_PRIORITY, &s_task);
            if (created != pdPASS) {
                vQueueDelete(s_queue);
                s_queue = NULL;
                s_task = NULL;
            }
        }
        if (s_queue == NULL) {
            ESP_LOGE(TAG, "cannot create the Home Assistant task");
        } else {
            ESP_LOGI(TAG, "Home Assistant task started");
        }
    }
    xSemaphoreGive(s_lock);
}

/**
 * Starts the Home Assistant module: the status lock and the status block. The publisher queue and task start lazily
 * at the first time the stored setting has ha_enabled=true, so a device without HA runs no task and owns no queue.
 */
esp_err_t pd_ha_start(void)
{
    pd_settings_t settings; /* Current settings. */

    if (s_started) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }
    ha_update_base();
    pd_settings_get(&settings);
    if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        s_status.enabled = settings.ha_enabled;
        xSemaphoreGive(s_lock);
    }
    if (settings.ha_enabled) {
        ha_task_ensure();
    }
    s_started = true;
    ESP_LOGI(TAG, "Home Assistant module started");
    return ESP_OK;
}

#ifdef PD_FAMILY_POWER
size_t pd_ha_stack_high_water(void)
{
    return s_task != NULL ? (size_t)uxTaskGetStackHighWaterMark(s_task) : 0u; /* Bytes: the RISC-V port counts stack in bytes. */
}
#endif

/**
 * Returns the stored HA enable flag. The settings copy is a short heap block, so it never sits on the small measured
 * stack of the writer task that runs pd_ha_apply (button, owner, and httpd tasks), and no lock is held while the
 * settings module is called. It runs only on an HA settings change. Without memory it reports true, so the task
 * still starts and checks the flag itself.
 */
static bool ha_stored_enabled(void)
{
    /* Settings copy for one read. */
    pd_settings_t *cfg = malloc(sizeof(*cfg));
    /* Stored enable flag. */
    bool enabled = true;

    if (cfg != NULL) {
        pd_settings_get(cfg);
        enabled = cfg->ha_enabled;
        free(cfg);
    }
    return enabled;
}

/**
 * Applies HA and device setting changes without blocking the caller. The publisher task starts lazily when HA was
 * just enabled. With HA never enabled there is no publisher task and no queue.
 */
void pd_ha_apply(uint32_t mask)
{
    if ((mask & HA_APPLY_MASK) == 0) {
        return;
    }
    if ((mask & PD_CHG_HA) != 0) {
        if (ha_stored_enabled()) {
            ha_task_ensure();
        }
        if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
            s_restart = true;
            xSemaphoreGive(s_lock);
        }
    }
    /* A device or source change alters the components, so the device discovery is owed again. */
    if ((mask & HA_DISCOVERY_MASK) != 0 && s_lock != NULL &&
        xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        pd_ha_owed_request(&s_owed, PD_HA_OWED_DISCOVERY);
        xSemaphoreGive(s_lock);
    }
}

/** Copies the current Home Assistant status. */
void pd_ha_status(pd_ha_status_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (s_lock == NULL) {
        return;
    }
    if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        *out = s_status;
        xSemaphoreGive(s_lock);
    }
}
