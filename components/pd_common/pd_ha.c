/**
 * Home Assistant MQTT bridge for the Panda Status light bar.
 *
 * The module owns one esp-mqtt client, one small publisher task, and the inbound command queue.
 * The event handler copies incoming payloads and signals state changes only. All JSON building,
 * publishing, settings writes, and client restarts run in the publisher task.
 */
#include <errno.h>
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
/** Publisher task stack size, in bytes. */
#define HA_TASK_STACK 8192
/** Publisher task priority. */
#define HA_TASK_PRIORITY 4
/** Base of the device-based discovery topic. */
#define HA_DISCOVERY_PREFIX "homeassistant/device"

/** One inbound message copied out of the esp-mqtt event handler. */
typedef struct {
    char topic[64]; /**< Full topic name. */
    char *payload;  /**< Heap copy of the payload, zero terminated. */
    int len;        /**< Payload length in bytes. */
    bool retain;    /**< True when the broker marked the message as retained. */
} ha_msg_t;

/** Options of the HA Printer state sensor, in phase order. */
static const char *const s_phase_options[] = {
    "idle", "preparing", "printing", "paused", "finished", "failed",
};

/** Number of entries in the printer state option table. */
static const size_t s_phase_option_count = sizeof(s_phase_options) / sizeof(s_phase_options[0]);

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
/** Requests a client stop and start with the current settings. */
static bool s_restart;
/** True after a broker connection until the connect work runs. */
static bool s_on_connect;
/** Requests one retained discovery publish. */
static bool s_republish_discovery;
/** Requests one state publish, ignoring the version check. */
static bool s_force_state;
/** True when an empty retained discovery payload is still owed. */
static bool s_clear_discovery;
/** Last discovery setting value used for the removal transition. */
static bool s_discovery_on;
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
/** Printer link included in the last printer-availability publish, or -1. */
static int s_last_link = -1;
/** Topic of the message being reassembled by the event handler. */
static char s_rx_topic[64];
/** Buffer of the message being reassembled by the event handler. */
static char s_rx_buf[HA_RX_MAX];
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
    snprintf(s_base, sizeof(s_base), "%s/%s", pd_product()->ha_id, s_mac);
    if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        snprintf(s_status.base, sizeof(s_status.base), "%s", s_base);
        xSemaphoreGive(s_lock);
    }
}

/** Builds a base topic with the given suffix. */
void pd_ha_topic(char *out, size_t len, const char *suffix)
{
    snprintf(out, len, "%s%s", s_base, suffix);
}

/** Builds the retained discovery topic of this bar. */
static void ha_discovery_topic(char *out, size_t len)
{
    snprintf(out, len, "%s/%s_%s/config", HA_DISCOVERY_PREFIX, pd_product()->ha_id, s_mac);
}

/** Builds one component unique id. */
void pd_ha_unique_id(char *out, size_t len, const char *capability)
{
    snprintf(out, len, "%s_%s_%s", pd_product()->ha_id, s_mac, capability);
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
static bool ha_add_availability_entry(cJSON *list, const char *topic)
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

/** Adds the bar and printer availability lists with mode "all" and reports success. */
static bool ha_add_printer_availability(cJSON *object, const char *bar_topic,
                                        const char *printer_topic)
{
    cJSON *list = cJSON_AddArrayToObject(object, "availability"); /* Availability list owned by object. */
    return list != NULL && ha_add_availability_entry(list, bar_topic) &&
           ha_add_availability_entry(list, printer_topic) &&
           pd_ha_add_str(object, "availability_mode", "all");
}

/** Schedules the debounced settings flush two seconds from now. */
void pd_ha_defer_flush(void)
{
    if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        s_flush_pending = true;
        s_flush_at_us = esp_timer_get_time() + HA_FLUSH_DELAY_US;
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
    if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        s_flush_pending = false;
        xSemaphoreGive(s_lock);
    }
    err = pd_settings_flush();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Settings flush before restart failed: %s", esp_err_to_name(err));
        pd_log_event(PD_LOG_ERROR, "Home Assistant change not saved");
    }
    pd_log_event(PD_LOG_INFO, "Restart requested from Home Assistant");
    pd_restart_later(1000);
    return true;
}

/** Publishes the bar availability as online. */
static void ha_publish_availability(void);

/** Handles one queued inbound message. */
static void ha_handle_message(const ha_msg_t *message)
{
    const char *suffix = NULL; /* Part of the topic after the base topic, or NULL. */

    if (strcmp(message->topic, "homeassistant/status") == 0) {
        if (pd_ha_text_equals(message->payload, "online")) {
            if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
                s_republish_discovery = true;
                s_force_state = true;
                xSemaphoreGive(s_lock);
            }
            ha_publish_availability();
            ha_set_error("");
            ESP_LOGI(TAG, "Home Assistant is online");
        }
        return;
    }
    if (ha_topic_is(message->topic, "/printer/input")) {
        if (message->retain) {
            ESP_LOGD(TAG, "Ignored retained printer snapshot");
            return;
        }
        esp_err_t err = pd_printer_ha_input(message->payload, (size_t)message->len); /* Snapshot result. */
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Printer snapshot rejected: %s", esp_err_to_name(err));
        }
        return;
    }
    if (message->retain) {
        ESP_LOGD(TAG, "Ignored retained command on %s", message->topic);
        return;
    }
    suffix = ha_topic_suffix(message->topic);
    if (ha_topic_is(message->topic, "/restart")) {
        (void)ha_cmd_restart(message);
    } else if (suffix != NULL && pd_ext_ha_command(suffix, message->payload, (size_t)message->len)) {
        /* Handled by the extension commands. */
    } else {
        ESP_LOGD(TAG, "Ignored message on %s", message->topic);
    }
}

/** Copies one complete inbound message into the publisher queue. */
static void ha_queue_message(const char *topic, const char *payload, int len, bool retain)
{
    ha_msg_t message = {0}; /* Copy handed to the publisher task. */
    if (len < 0) {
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
            s_on_connect = true;
            xSemaphoreGive(s_lock);
        }
        /* The publisher task requests the printer input subscription next, so the link can wait. */
        pd_printer_ha_up(true);
        ESP_LOGI(TAG, "Broker connected");
        break;
    case MQTT_EVENT_DISCONNECTED:
        if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
            s_status.connected = false;
            s_on_connect = false;
            xSemaphoreGive(s_lock);
        }
        pd_printer_ha_up(false);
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
static bool ha_publish(const char *topic, const char *payload, int qos, int retain)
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

/** Publishes the bar availability as online. */
static void ha_publish_availability(void)
{
    char topic[64]; /* Availability topic. */
    pd_ha_topic(topic, sizeof(topic), "/availability");
    (void)ha_publish(topic, "online", 1, 1);
}

/** Publishes the printer-link availability when it changed, or when forced. */
static void ha_publish_printer_availability(bool force)
{
    pd_printer_snapshot_t snapshot; /* Current printer snapshot. */
    char topic[64];                 /* Printer availability topic. */
    const char *payload = NULL;     /* Availability word for the current link. */
    pd_printer_get(&snapshot);
    if (!force && s_last_link == (int)snapshot.link) {
        return;
    }
    payload = snapshot.link == PD_LINK_LIVE ? "online" : "offline";
    pd_ha_topic(topic, sizeof(topic), "/printer/availability");
    if (ha_publish(topic, payload, 1, 1)) {
        s_last_link = (int)snapshot.link;
    }
}

/** Builds a complete JSON state document for the HA state topic. */
static char *ha_build_state(void)
{
    pd_settings_t settings;         /* Snapshot of the current settings. */
    pd_printer_snapshot_t printer;  /* Current printer snapshot. */
    pd_ext_ha_capture_t capture;    /* Extension state copied for the state document. */
    pd_net_status_t net;            /* Current network status. */
    cJSON *root = NULL;             /* State document root. */
    cJSON *printer_object = NULL;   /* Printer object. */
    cJSON *system_object = NULL;    /* System object. */
    pd_event_t event = {0};         /* Newest event log entry. */
    size_t event_count = 0;         /* Number of copied event entries. */
    const char *stage = "";         /* Human-readable stage text. */
    char stage_buf[48] = {0};       /* Buffer for the stage text. */
    int64_t uptime_s = 0;           /* Whole seconds since boot. */
    bool ok = true;                 /* True while the document is complete. */
    char *json = NULL;              /* Serialized state document. */

    pd_settings_get(&settings);
    pd_printer_get(&printer);
    pd_ext_ha_capture(&capture, &settings);
    pd_net_status(&net);
    uptime_s = esp_timer_get_time() / 1000000;

    if (printer.stage > 0 && printer.stage != 255) {
        stage = pd_stage_text(printer.stage, stage_buf, sizeof(stage_buf));
        if (stage == NULL) {
            stage = "";
        }
    }
    event_count = pd_log_get(&event, 1);
    event.msg[sizeof(event.msg) - 1] = '\0';

    root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }
    ok = pd_ext_ha_state_json(root, &settings, &capture);

    printer_object = ok ? cJSON_AddObjectToObject(root, "printer") : NULL;
    ok = ok && printer_object != NULL;
    ok = ok && pd_ha_add_str(printer_object, "phase", pd_phase_name(printer.phase));
    if (printer.progress >= 0) {
        ok = ok && pd_ha_add_num(printer_object, "progress", printer.progress);
    } else {
        ok = ok && pd_ha_add_null(printer_object, "progress");
    }
    if (printer.remaining_min >= 0) {
        ok = ok && pd_ha_add_num(printer_object, "remaining_min", printer.remaining_min);
    } else {
        ok = ok && pd_ha_add_null(printer_object, "remaining_min");
    }
    ok = ok && pd_ha_add_str(printer_object, "stage", stage);
    ok = ok && pd_ha_add_str(printer_object, "link", pd_link_name(printer.link));
    ok = ok && pd_ha_add_str(printer_object, "name", settings.pr_name);
    ok = ok && pd_ha_add_str(printer_object, "ip", settings.pr_ip);
    ok = ok && pd_ha_add_str(printer_object, "last_event",
                          event_count > 0 ? event.msg : "");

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
    published = ha_publish(topic, json, 0, 1);
    cJSON_free(json);
    if (published && pd_product()->logo != NULL) {
        json = pd_ext_ha_logo_state();
        if (json == NULL) {
            ESP_LOGE(TAG, "Logo state document build failed");
            return false;
        }
        pd_ha_topic(topic, sizeof(topic), "/logo/state");
        published = ha_publish(topic, json, 0, 1);
        cJSON_free(json);
    }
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
        return;
    }
    if (!force && !changed && !periodic) {
        return;
    }
    s_last_state_try_us = now;
    if (ha_publish_state()) {
        s_last_state_version = state_version;
        s_last_settings_version = settings_version;
    }
}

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
    char availability_topic[64];              /* Bar availability topic. */
    char printer_availability_topic[64];      /* Printer availability topic. */
    char command_topic[64];                   /* Command topic under construction. */
    char uid[48];                             /* Unique id under construction. */
    bool ok = true;                           /* True while every member was added. */

    if (components == NULL) {
        return NULL;
    }
    pd_ha_topic(state_topic, sizeof(state_topic), "/state");
    pd_ha_topic(availability_topic, sizeof(availability_topic), "/availability");
    pd_ha_topic(printer_availability_topic, sizeof(printer_availability_topic),
             "/printer/availability");

    if (!pd_ext_ha_components(PD_EXT_HA_COMPONENTS_LIGHT, components, settings, removal_stubs)) {
        cJSON_Delete(components);
        return NULL;
    }

    component = cJSON_AddObjectToObject(components, "printer_state");
    pd_ha_unique_id(uid, sizeof(uid), "printer_state");
    ok = component != NULL && pd_ha_add_str(component, "platform", "sensor") &&
         pd_ha_add_str(component, "name", "Printer state") &&
         pd_ha_add_str(component, "unique_id", uid) &&
         pd_ha_add_str(component, "state_topic", state_topic) &&
         pd_ha_add_str(component, "device_class", "enum") &&
         pd_ha_add_array(component, "options", s_phase_options, s_phase_option_count) &&
         pd_ha_add_str(component, "value_template",
                    "{{ None if value_json.printer.phase == 'unknown' "
                    "else value_json.printer.phase }}") &&
         ha_add_printer_availability(component, availability_topic,
                                     printer_availability_topic);
    if (!ok) {
        cJSON_Delete(components);
        return NULL;
    }

    component = cJSON_AddObjectToObject(components, "progress");
    pd_ha_unique_id(uid, sizeof(uid), "progress");
    ok = component != NULL && pd_ha_add_str(component, "platform", "sensor") &&
         pd_ha_add_str(component, "name", "Progress") && pd_ha_add_str(component, "unique_id", uid) &&
         pd_ha_add_str(component, "state_topic", state_topic) &&
         pd_ha_add_str(component, "value_template", "{{ value_json.printer.progress }}") &&
         pd_ha_add_str(component, "unit_of_measurement", "%") &&
         pd_ha_add_str(component, "state_class", "measurement") &&
         ha_add_printer_availability(component, availability_topic,
                                     printer_availability_topic);
    if (!ok) {
        cJSON_Delete(components);
        return NULL;
    }

    component = cJSON_AddObjectToObject(components, "remaining");
    pd_ha_unique_id(uid, sizeof(uid), "remaining");
    ok = component != NULL && pd_ha_add_str(component, "platform", "sensor") &&
         pd_ha_add_str(component, "name", "Remaining time") &&
         pd_ha_add_str(component, "unique_id", uid) &&
         pd_ha_add_str(component, "state_topic", state_topic) &&
         pd_ha_add_str(component, "value_template", "{{ value_json.printer.remaining_min }}") &&
         pd_ha_add_str(component, "device_class", "duration") &&
         pd_ha_add_str(component, "unit_of_measurement", "min") &&
         ha_add_printer_availability(component, availability_topic,
                                     printer_availability_topic);
    if (!ok) {
        cJSON_Delete(components);
        return NULL;
    }

    component = cJSON_AddObjectToObject(components, "stage");
    pd_ha_unique_id(uid, sizeof(uid), "stage");
    ok = component != NULL && pd_ha_add_str(component, "platform", "sensor") &&
         pd_ha_add_str(component, "name", "Stage") && pd_ha_add_str(component, "unique_id", uid) &&
         pd_ha_add_str(component, "state_topic", state_topic) &&
         pd_ha_add_str(component, "value_template", "{{ value_json.printer.stage }}") &&
         ha_add_printer_availability(component, availability_topic,
                                     printer_availability_topic);
    if (!ok) {
        cJSON_Delete(components);
        return NULL;
    }

    component = cJSON_AddObjectToObject(components, "printer_link");
    pd_ha_unique_id(uid, sizeof(uid), "printer_link");
    ok = component != NULL && pd_ha_add_str(component, "platform", "binary_sensor") &&
         pd_ha_add_str(component, "name", "Printer connection") &&
         pd_ha_add_str(component, "unique_id", uid) &&
         pd_ha_add_str(component, "state_topic", state_topic) &&
         pd_ha_add_str(component, "device_class", "connectivity") &&
         pd_ha_add_str(component, "entity_category", "diagnostic") &&
         pd_ha_add_str(component, "value_template",
                    "{{ 'ON' if value_json.printer.link == 'live' else 'OFF' }}") &&
         pd_ha_add_str(component, "json_attributes_topic", state_topic) &&
         pd_ha_add_str(component, "json_attributes_template", "{{ value_json.printer | tojson }}");
    if (!ok) {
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

    if (!pd_ext_ha_components(PD_EXT_HA_COMPONENTS_IDENTIFY, components, settings, removal_stubs)) {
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
    snprintf(device_id, sizeof(device_id), "%s_%s", pd_product()->ha_id, s_mac);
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
        ok = availability != NULL && ha_add_availability_entry(availability, availability_topic);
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
    published = ha_publish(topic, json, 1, 1);
    cJSON_free(json);
    return published;
}

/**
 * Publishes the retained discovery document for the current source. A first document lists the
 * components that the source does not have with their platform only, so HA removes them. The
 * second document omits them, and it is the one that the broker keeps.
 */
static bool ha_publish_discovery(void)
{
    if (!ha_publish_discovery_document(true)) {
        return false;
    }
    return ha_publish_discovery_document(false);
}

/** Removes the discovered device with one empty retained payload. */
static bool ha_clear_discovery(void)
{
    char topic[64]; /* Discovery topic. */
    ha_discovery_topic(topic, sizeof(topic));
    ESP_LOGI(TAG, "Removing Home Assistant discovery");
    return ha_publish(topic, "", 1, 1);
}

/** Subscribes to every inbound topic. */
static void ha_subscribe_all(void)
{
    /**
     * Inbound topic slots in subscription order. A NULL slot takes the next topic suffix of the extension,
     * which lists /light/set, /mode/set, /speed/set, /standby/set, /reverse/set, /idle_music/set,
     * /identify, /logo/set, and /logo/speed/set.
     */
    static const char *const slots[] = {
        NULL, NULL, NULL, NULL, NULL, NULL, "/restart", NULL, "/printer/input", NULL, NULL,
    };
    char topic[64]; /* Topic under construction. */
    size_t index = 0; /* Loop index over the slots. */
    size_t ext_index = 0; /* Index of the next extension topic suffix. */
    for (index = 0; index < sizeof(slots) / sizeof(slots[0]); index++) {
        int message_id = -1; /* Subscribe message id, negative on failure. */
        const char *suffix = slots[index]; /* Topic suffix of this slot. */
        if (suffix == NULL) {
            suffix = pd_ext_ha_topic(ext_index++);
            if (suffix == NULL) {
                continue; /* The product does not have this extension topic. */
            }
        }
        pd_ha_topic(topic, sizeof(topic), suffix);
        message_id = esp_mqtt_client_subscribe(s_client, topic, 1);
        if (message_id < 0) {
            ESP_LOGW(TAG, "Subscribe to %s failed (%d)", topic, message_id);
        }
    }
    int status_id = esp_mqtt_client_subscribe(s_client, "homeassistant/status", 1); /* Status subscription. */
    if (status_id < 0) {
        ESP_LOGW(TAG, "Subscribe to homeassistant/status failed (%d)", status_id);
    }
}

/** Runs the work required after a broker connection. */
static void ha_on_connected(void)
{
    pd_settings_t settings; /* Current settings. */
    bool clear = false;     /* True when the discovery removal is still owed. */
    pd_settings_get(&settings);
    ha_publish_availability();
    if (settings.ha_discovery) {
        (void)ha_publish_discovery();
    } else {
        if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
            clear = s_clear_discovery;
            xSemaphoreGive(s_lock);
        }
        if (clear && ha_clear_discovery()) {
            if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
                s_clear_discovery = false;
                xSemaphoreGive(s_lock);
            }
        }
    }
    ha_subscribe_all();
    ha_publish_state_if_due(true);
    ha_publish_printer_availability(true);
}

/** Creates and starts one esp-mqtt client from the given settings. */
static esp_err_t ha_client_start(const pd_settings_t *settings)
{
    char uri[96];          /* Broker URI with scheme, host, and port. */
    char client_id[32];    /* MQTT client id. */
    char will_topic[64];   /* Last-will topic. */
    uint16_t port = 0;     /* Broker port. */
    esp_err_t err = ESP_OK; /* Result of one client call. */
    esp_mqtt_client_config_t config = {0}; /* esp-mqtt configuration. */

    port = settings->ha_port != 0 ? settings->ha_port : 1883;
    snprintf(uri, sizeof(uri), "mqtt://%s:%u", settings->ha_host, (unsigned)port);
    snprintf(client_id, sizeof(client_id), "ps_ha_%s", s_mac);
    pd_ha_topic(will_topic, sizeof(will_topic), "/availability");

    config.broker.address.uri = uri;
    config.credentials.client_id = client_id;
    if (settings->ha_user[0] != '\0') {
        config.credentials.username = settings->ha_user;
    }
    if (settings->ha_pass[0] != '\0') {
        config.credentials.authentication.password = settings->ha_pass;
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
    s_last_link = -1;
    if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        s_on_connect = false;
        s_status.connected = false;
        xSemaphoreGive(s_lock);
    }
    err = esp_mqtt_client_stop(client);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "MQTT client stop failed: %s", esp_err_to_name(err));
    }
    err = esp_mqtt_client_destroy(client);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "MQTT client destroy failed: %s", esp_err_to_name(err));
    }
    /* The client task has ended, so no later event can set the flag again. */
    pd_printer_ha_up(false);
}

/** Starts or stops the client so that it matches the current settings and network. */
static void ha_sync(void)
{
    pd_settings_t settings; /* Current settings. */
    esp_err_t err = ESP_OK; /* Result of a client start. */
    int64_t now = 0;        /* Current monotonic time. */

    if (s_mac[0] == '\0') {
        ha_update_base();
    }
    pd_settings_get(&settings);
    if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        s_status.enabled = settings.ha_enabled;
        if (s_discovery_on && !settings.ha_discovery) {
            s_clear_discovery = true;
        } else if (!s_discovery_on && settings.ha_discovery) {
            s_clear_discovery = false;
        }
        s_discovery_on = settings.ha_discovery;
        xSemaphoreGive(s_lock);
    }
    if (!settings.ha_enabled) {
        ha_set_error("");
        ha_client_stop();
        return;
    }
    if (settings.ha_host[0] == '\0') {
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
    err = ha_client_start(&settings);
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
    bool on_connect = false; /* The connect work is still owed. */
    bool republish = false; /* A discovery publish was requested. */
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
        if (connected) {
            on_connect = s_on_connect;
            s_on_connect = false;
            republish = s_republish_discovery;
            s_republish_discovery = false;
            force_state = s_force_state;
            s_force_state = false;
        }
        xSemaphoreGive(s_lock);
    }
    if (s_client == NULL || !connected) {
        return;
    }
    if (on_connect) {
        ha_on_connected();
        republish = false;
        force_state = false;
    }
    if (republish) {
        pd_settings_t settings; /* Current settings. */
        pd_settings_get(&settings);
        if (settings.ha_discovery) {
            (void)ha_publish_discovery();
        }
    }
    ha_publish_printer_availability(false);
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

/** Starts the Home Assistant module and its publisher task. */
esp_err_t pd_ha_start(void)
{
    pd_settings_t settings; /* Current settings. */
    BaseType_t created = pdFAIL; /* Result of the task creation. */
    if (s_started) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }
    s_queue = xQueueCreate(HA_QUEUE_DEPTH, sizeof(ha_msg_t));
    if (s_queue == NULL) {
        vSemaphoreDelete(s_lock);
        s_lock = NULL;
        return ESP_ERR_NO_MEM;
    }
    ha_update_base();
    pd_settings_get(&settings);
    if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        s_status.enabled = settings.ha_enabled;
        s_discovery_on = settings.ha_discovery;
        xSemaphoreGive(s_lock);
    }
    created = xTaskCreate(pd_ha_task, "ps_ha", HA_TASK_STACK, NULL, HA_TASK_PRIORITY, &s_task);
    if (created != pdPASS) {
        vQueueDelete(s_queue);
        s_queue = NULL;
        vSemaphoreDelete(s_lock);
        s_lock = NULL;
        return ESP_ERR_NO_MEM;
    }
    s_started = true;
    ESP_LOGI(TAG, "Home Assistant module started");
    return ESP_OK;
}

/** Applies HA and device setting changes without blocking the caller. */
void pd_ha_apply(uint32_t mask)
{
    if ((mask & (PD_CHG_HA | PD_CHG_DEVICE | PD_CHG_SOURCE)) == 0) {
        return;
    }
    if ((mask & PD_CHG_HA) != 0 && s_lock != NULL &&
        xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        s_restart = true;
        xSemaphoreGive(s_lock);
    }
    /* A source change swaps components, so the device discovery is published again. */
    if ((mask & (PD_CHG_DEVICE | PD_CHG_SOURCE)) != 0 && s_lock != NULL &&
        xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        s_republish_discovery = true;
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
