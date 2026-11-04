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

/** Display names of the HA light effects, in effect order. */
static const char *const s_effect_names[] = {
    "Printer status",
    "Static",
    "Breathing",
    "Strobe",
    "Wave",
    "Marquee",
    "Color cycle",
    "Rainbow",
    "Temperature (Hotend)",
    "Thermometer (Bed)",
    "Cylon",
    "Chase",
    "Twin chase",
    "Rainbow chase",
    "Music pulse",
    "Music level",
    "Music beat",
    "Music bloom",
    "Music rings",
    "Music flow",
    "Music spark",
};

/** Number of entries in the effect name table. */
static const size_t s_effect_count = sizeof(s_effect_names) / sizeof(s_effect_names[0]);

/** Largest number of entries in the effect name table, as a constant for local arrays. */
#define HA_EFFECT_NAMES_MAX (sizeof(s_effect_names) / sizeof(s_effect_names[0]))

/** Index in the effect name table of the first music effect, "Music pulse". */
#define HA_EFFECT_MUSIC_FIRST (1 + (int)PD_FX_COUNT)

/** The name table holds Printer status, every manual effect, and every music effect, in that order. */
_Static_assert(HA_EFFECT_NAMES_MAX == (size_t)(1 + PD_FX_COUNT + PD_MFX_COUNT),
               "HA effect name table does not match the effect enums");

/** Display options of the HA Mode select, which exists only with source none, in wire order of manual and music. */
static const char *const s_mode_options[] = {"My color", "Music"};

/** Number of entries in the mode option table. */
static const size_t s_mode_option_count = sizeof(s_mode_options) / sizeof(s_mode_options[0]);

/** Options of the HA Printer state sensor, in phase order. */
static const char *const s_phase_options[] = {
    "idle", "preparing", "printing", "paused", "finished", "failed",
};

/** Number of entries in the printer state option table. */
static const size_t s_phase_option_count = sizeof(s_phase_options) / sizeof(s_phase_options[0]);

/** Color modes advertised by the HA light entity with source none. */
static const char *const s_color_modes_rgb[] = {"rgb"};

/** Number of entries in the table of color modes with source none. */
static const size_t s_color_mode_rgb_count = sizeof(s_color_modes_rgb) / sizeof(s_color_modes_rgb[0]);

/** Color modes advertised by the HA light entity with a printer source or ddp: on/off and brightness only. */
static const char *const s_color_modes_brightness[] = {"brightness"};

/** Number of entries in the table of color modes with a printer source or ddp. */
static const size_t s_color_mode_brightness_count =
    sizeof(s_color_modes_brightness) / sizeof(s_color_modes_brightness[0]);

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
static void ha_topic(char *out, size_t len, const char *suffix)
{
    snprintf(out, len, "%s%s", s_base, suffix);
}

/** Builds the retained discovery topic of this bar. */
static void ha_discovery_topic(char *out, size_t len)
{
    snprintf(out, len, "%s/%s_%s/config", HA_DISCOVERY_PREFIX, pd_product()->ha_id, s_mac);
}

/** Builds one component unique id. */
static void ha_unique_id(char *out, size_t len, const char *capability)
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

/** Compares a payload with a word after trimming spaces and ignoring case. */
static bool ha_text_equals(const char *text, const char *word)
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

/** Parses a whole decimal payload within a range. */
static bool ha_parse_long(const char *text, long min, long max, long *out)
{
    char *end = NULL; /* First character after the parsed number. */
    long value = 0;   /* Parsed number. */
    if (text == NULL || out == NULL) {
        return false;
    }
    errno = 0;
    value = strtol(text, &end, 10);
    if (end == text || errno != 0) {
        return false;
    }
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') {
        end++;
    }
    if (*end != '\0' || value < min || value > max) {
        return false;
    }
    *out = value;
    return true;
}

/** Adds a string member to a JSON object and reports success. */
static bool ha_add_str(cJSON *object, const char *key, const char *value)
{
    return cJSON_AddStringToObject(object, key, value) != NULL;
}

/** Adds a number member to a JSON object and reports success. */
static bool ha_add_num(cJSON *object, const char *key, double value)
{
    return cJSON_AddNumberToObject(object, key, value) != NULL;
}

/** Adds a boolean member to a JSON object and reports success. */
static bool ha_add_bool(cJSON *object, const char *key, bool value)
{
    return cJSON_AddBoolToObject(object, key, value) != NULL;
}

/** Adds a null member to a JSON object and reports success. */
static bool ha_add_null(cJSON *object, const char *key)
{
    return cJSON_AddNullToObject(object, key) != NULL;
}

/** Adds an array of strings to a JSON object and reports success. */
static bool ha_add_array(cJSON *object, const char *key, const char *const *values, size_t count)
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
    if (!ha_add_str(entry, "topic", topic) || !cJSON_AddItemToArray(list, entry)) {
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
           ha_add_str(object, "availability_mode", "all");
}

/** Maps a light effect name to 0 for Printer status, 1..PD_FX_COUNT for an effect, or -1. */
static int ha_effect_index(const char *name)
{
    size_t index = 0; /* Loop index over the effect names. */
    if (name == NULL) {
        return -1;
    }
    for (index = 0; index < s_effect_count; index++) {
        if (ha_text_equals(name, s_effect_names[index])) {
            return (int)index;
        }
    }
    return -1;
}

/** Returns the display name of a manual effect. */
static const char *ha_effect_display(pd_fx_t fx)
{
    int index = (int)fx + 1; /* Index of the effect in the display table. */
    if (index < 1 || (size_t)index >= s_effect_count) {
        return s_effect_names[1];
    }
    return s_effect_names[index];
}

/** Returns the display name of a music effect. */
static const char *ha_music_effect_display(pd_music_fx_t fx)
{
    int index = HA_EFFECT_MUSIC_FIRST + (int)fx; /* Index of the effect in the display table. */
    if ((int)fx < 0 || index < HA_EFFECT_MUSIC_FIRST || index >= (int)s_effect_count) {
        return s_effect_names[HA_EFFECT_MUSIC_FIRST];
    }
    return s_effect_names[index];
}

/** Returns true when the main light offers the effect at a name table index: Printer status always, a manual effect in the product mask, a music effect with audio. */
static bool ha_main_effect_offered(int index)
{
    if (index == 0) {
        return true;
    }
    if (index < HA_EFFECT_MUSIC_FIRST) {
        return (pd_product()->fx_mask & PD_FX_BIT((pd_fx_t)(index - 1))) != 0;
    }
    return pd_product()->audio;
}

/** Returns true when the logo offers the effect at a name table index, which is a manual effect in the logo mask. */
static bool ha_logo_effect_offered(int index)
{
    const pd_logo_hw_t *logo = pd_product()->logo; /* Logo hardware of the product. */
    if (logo == NULL || index < 1 || index >= HA_EFFECT_MUSIC_FIRST) {
        return false;
    }
    return (logo->fx_mask & PD_FX_BIT((pd_fx_t)(index - 1))) != 0;
}

/** Fills the effect list of the main light or the logo and returns the entry count. The main list skips Printer status, and it adds the music effects with audio. */
static size_t ha_effect_list(const char **out, bool logo)
{
    size_t count = 0; /* Number of entries written. */
    size_t index = 0; /* Loop index over the name table. */
    for (index = 1; index < s_effect_count; index++) {
        bool offered = logo ? ha_logo_effect_offered((int)index)
                            : ha_main_effect_offered((int)index); /* True when the light offers the entry. */
        if (offered) {
            out[count++] = s_effect_names[index];
        }
    }
    return count;
}

/** Returns true when the source is Bambu or Home Assistant, the only sources with a printer link, phases, and idle music. */
static bool ha_printer_source(const pd_settings_t *settings)
{
    return settings->source == PD_SRC_BAMBU || settings->source == PD_SRC_HA;
}

/** Returns true when the light has on/off and brightness only, which is the case with a printer source or with ddp. */
static bool ha_basic_light(const pd_settings_t *settings)
{
    return settings->source != PD_SRC_NONE;
}

/** Returns the wire name of a light mode used by the HA Mode select. */
static const char *ha_mode_name(pd_mode_t mode)
{
    if (mode == PD_MODE_PRINTER) {
        return "printer";
    }
    if (mode == PD_MODE_MUSIC) {
        return "music";
    }
    return "manual";
}

/** Formats a color as a lowercase "#rrggbb" string. */
static void ha_hex_color(char *out, size_t len, pd_rgb_t color)
{
    snprintf(out, len, "#%02x%02x%02x", color.r, color.g, color.b);
}

/** Applies a light patch and takes ownership of the light object. */
static bool ha_apply_patch(cJSON *light, const char *what)
{
    cJSON *root = cJSON_CreateObject(); /* Settings document wrapper. */
    char *json = NULL;                  /* Serialized settings patch. */
    char error[96] = {0};               /* Plain-language apply failure reason. */
    uint32_t changed = 0;               /* Change mask reported by settings. */
    esp_err_t err = ESP_OK;             /* Result of the settings apply. */
    if (root == NULL || light == NULL) {
        cJSON_Delete(root);
        cJSON_Delete(light);
        ESP_LOGE(TAG, "%s: out of memory", what);
        return false;
    }
    if (!cJSON_AddItemToObject(root, "light", light)) {
        cJSON_Delete(root);
        cJSON_Delete(light);
        ESP_LOGE(TAG, "%s: out of memory", what);
        return false;
    }
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == NULL) {
        ESP_LOGE(TAG, "%s: out of memory", what);
        return false;
    }
    err = pd_settings_apply_json(json, strlen(json), false, &changed, error, sizeof(error));
    cJSON_free(json);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "%s rejected: %s", what, error[0] != '\0' ? error : esp_err_to_name(err));
        return false;
    }
    pd_activity();
    if (changed != 0) {
        if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
            s_flush_pending = true;
            s_flush_at_us = esp_timer_get_time() + HA_FLUSH_DELAY_US;
            xSemaphoreGive(s_lock);
        }
    }
    return true;
}

/** Applies one HA JSON light command. */
static bool ha_cmd_light(const ha_msg_t *message)
{
    cJSON *root = cJSON_Parse(message->payload); /* Parsed HA light command. */
    cJSON *light = NULL;                         /* Settings light patch. */
    cJSON *item = NULL;                          /* Current command field. */
    cJSON *manual = NULL;                        /* Manual profile patch. */
    cJSON *music = NULL;                         /* Music profile patch. */
    pd_settings_t settings;                      /* Current settings, which select the target profile. */
    bool ok = true;                              /* True while the command is valid. */
    bool has_power = false;                      /* True when the command sets power. */
    bool power = false;                          /* Requested master power. */
    bool has_brightness = false;                 /* True when the command sets brightness. */
    int brightness = 0;                          /* Requested brightness in 0..100. */
    bool has_color = false;                      /* True when the command sets an RGB color. */
    pd_rgb_t color = {0, 0, 0};                  /* Requested color. */
    int effect = -1;                             /* 0 is Printer status, 1.. is a manual or music effect. */
    bool music_target = false;                   /* True when the command writes the music profile. */
    pd_music_fx_t music_fx = PD_MFX_PULSE;       /* Requested music effect. */
    const char *mode = NULL;                     /* Mode selected by this command. */
    char hex[8] = {0};                           /* Color formatted as "#rrggbb". */

    pd_settings_get(&settings);
    if (root == NULL || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        ESP_LOGD(TAG, "Light command is not a JSON object");
        return false;
    }
    light = cJSON_CreateObject();
    if (light == NULL) {
        cJSON_Delete(root);
        ESP_LOGE(TAG, "Light command: out of memory");
        return false;
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "state");
    if (item != NULL) {
        if (!cJSON_IsString(item)) {
            ok = false;
        } else if (ha_text_equals(item->valuestring, "ON")) {
            has_power = true;
            power = true;
        } else if (ha_text_equals(item->valuestring, "OFF")) {
            has_power = true;
            power = false;
        } else {
            ok = false;
        }
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "brightness");
    if (ok && item != NULL) {
        if (!cJSON_IsNumber(item) || item->valuedouble < 0 || item->valuedouble > 255) {
            ok = false;
        } else {
            has_brightness = true;
            brightness = (int)((item->valuedouble * 100.0 + 127.5) / 255.0);
            if (brightness < 0) {
                brightness = 0;
            } else if (brightness > 100) {
                brightness = 100;
            }
        }
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "color");
    if (ok && item != NULL) {
        cJSON *red = cJSON_GetObjectItemCaseSensitive(item, "r");   /* Red channel. */
        cJSON *green = cJSON_GetObjectItemCaseSensitive(item, "g"); /* Green channel. */
        cJSON *blue = cJSON_GetObjectItemCaseSensitive(item, "b");  /* Blue channel. */
        if (!cJSON_IsObject(item) || !cJSON_IsNumber(red) || !cJSON_IsNumber(green) ||
            !cJSON_IsNumber(blue) || red->valuedouble < 0 || red->valuedouble > 255 ||
            green->valuedouble < 0 || green->valuedouble > 255 || blue->valuedouble < 0 ||
            blue->valuedouble > 255) {
            ok = false;
        } else {
            has_color = true;
            color.r = (uint8_t)red->valueint;
            color.g = (uint8_t)green->valueint;
            color.b = (uint8_t)blue->valueint;
        }
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "effect");
    if (ok && item != NULL) {
        if (!cJSON_IsString(item)) {
            ok = false;
        } else {
            effect = ha_effect_index(item->valuestring);
            if (effect < 0 || !ha_main_effect_offered(effect)) {
                ok = false;
            }
        }
    }

    if (ok && ha_basic_light(&settings) && (has_color || effect >= 0)) {
        /* A printer source or ddp gives the light on/off and brightness only. */
        cJSON_Delete(root);
        cJSON_Delete(light);
        ESP_LOGI(TAG, "Light command ignored: this source allows only on/off and brightness");
        return false;
    }
    if (ok && !ha_basic_light(&settings) && effect == 0) {
        /* The Printer status effect needs a printer source. */
        cJSON_Delete(root);
        cJSON_Delete(light);
        ESP_LOGI(TAG, "Light command ignored: the Printer status effect needs a printer source");
        return false;
    }

    if (ok) {
        /* A music effect, or a change while music mode runs, targets the music profile. */
        music_target = effect >= HA_EFFECT_MUSIC_FIRST ||
                       (effect < 0 && (has_color || has_brightness) && settings.mode == PD_MODE_MUSIC);
        if (effect > 0 && effect < HA_EFFECT_MUSIC_FIRST) {
            mode = "manual";
        }
        if (effect >= HA_EFFECT_MUSIC_FIRST) {
            mode = "music";
            music_fx = (pd_music_fx_t)(effect - HA_EFFECT_MUSIC_FIRST);
        }
        if (has_color) {
            mode = music_target ? "music" : "manual";
        }
        if (has_power) {
            ok = ha_add_bool(light, "power", power);
        }
        if (ok && has_brightness && !music_target) {
            ok = ha_add_num(light, "brightness", brightness);
        }
        if (ok && mode != NULL) {
            ok = ha_add_str(light, "mode", mode);
        }
        if (ok && music_target) {
            music = cJSON_AddObjectToObject(light, "music");
            ok = music != NULL;
            if (ok && effect >= HA_EFFECT_MUSIC_FIRST) {
                ok = ha_add_str(music, "effect", pd_music_fx_name(music_fx));
            }
            if (ok && has_brightness) {
                ok = ha_add_num(music, "brightness", brightness);
            }
            if (ok && has_color) {
                ha_hex_color(hex, sizeof(hex), color);
                ok = ha_add_str(music, "color", hex);
            }
        }
        if (ok && !music_target && effect > 0 && effect < HA_EFFECT_MUSIC_FIRST) {
            manual = cJSON_AddObjectToObject(light, "manual");
            ok = manual != NULL;
            if (ok) {
                ok = ha_add_str(manual, "effect", pd_fx_name((pd_fx_t)(effect - 1)));
            }
        }
        if (ok && !music_target && has_color) {
            if (manual == NULL) {
                manual = cJSON_AddObjectToObject(light, "manual");
                ok = manual != NULL;
            }
            if (ok) {
                ha_hex_color(hex, sizeof(hex), color);
                ok = ha_add_str(manual, "color", hex);
            }
        }
    }

    cJSON_Delete(root);
    if (!ok) {
        cJSON_Delete(light);
        ESP_LOGD(TAG, "Light command ignored: invalid value");
        return false;
    }
    return ha_apply_patch(light, "Light command");
}

/** Applies one HA JSON light command of the Logo light as a light.logo patch. */
static bool ha_cmd_logo(const ha_msg_t *message)
{
    cJSON *root = cJSON_Parse(message->payload); /* Parsed HA light command. */
    cJSON *light = NULL;                         /* Settings light patch. */
    cJSON *logo = NULL;                          /* The light.logo patch inside the light patch. */
    cJSON *item = NULL;                          /* Current command field. */
    bool ok = true;                              /* True while the command is valid. */
    char hex[8] = {0};                           /* Color formatted as "#rrggbb". */

    if (pd_product()->logo == NULL) {
        cJSON_Delete(root);
        ESP_LOGI(TAG, "Logo command ignored: this product has no logo");
        return false;
    }
    if (root == NULL || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        ESP_LOGD(TAG, "Logo command is not a JSON object");
        return false;
    }
    light = cJSON_CreateObject();
    logo = light != NULL ? cJSON_AddObjectToObject(light, "logo") : NULL;
    if (logo == NULL) {
        cJSON_Delete(light);
        cJSON_Delete(root);
        ESP_LOGE(TAG, "Logo command: out of memory");
        return false;
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "state");
    if (item != NULL) {
        if (cJSON_IsString(item) && ha_text_equals(item->valuestring, "ON")) {
            ok = ha_add_bool(logo, "power", true);
        } else if (cJSON_IsString(item) && ha_text_equals(item->valuestring, "OFF")) {
            ok = ha_add_bool(logo, "power", false);
        } else {
            ok = false;
        }
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "brightness");
    if (ok && item != NULL) {
        if (!cJSON_IsNumber(item) || item->valuedouble < 0 || item->valuedouble > 255) {
            ok = false;
        } else {
            int percent = (int)((item->valuedouble * 100.0 + 127.5) / 255.0); /* Brightness in 0..100. */
            ok = ha_add_num(logo, "brightness", percent > 100 ? 100 : percent);
        }
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "color");
    if (ok && item != NULL) {
        cJSON *red = cJSON_GetObjectItemCaseSensitive(item, "r");   /* Red channel. */
        cJSON *green = cJSON_GetObjectItemCaseSensitive(item, "g"); /* Green channel. */
        cJSON *blue = cJSON_GetObjectItemCaseSensitive(item, "b");  /* Blue channel. */
        if (!cJSON_IsObject(item) || !cJSON_IsNumber(red) || !cJSON_IsNumber(green) ||
            !cJSON_IsNumber(blue) || red->valuedouble < 0 || red->valuedouble > 255 ||
            green->valuedouble < 0 || green->valuedouble > 255 || blue->valuedouble < 0 ||
            blue->valuedouble > 255) {
            ok = false;
        } else {
            pd_rgb_t color = {(uint8_t)red->valueint, (uint8_t)green->valueint,
                              (uint8_t)blue->valueint}; /* Requested color. */
            ha_hex_color(hex, sizeof(hex), color);
            ok = ha_add_str(logo, "color", hex);
        }
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "effect");
    if (ok && item != NULL) {
        int effect = cJSON_IsString(item) ? ha_effect_index(item->valuestring) : -1; /* Name table index. */
        if (!ha_logo_effect_offered(effect)) {
            ok = false;
        } else {
            ok = ha_add_str(logo, "effect", pd_fx_name((pd_fx_t)(effect - 1)));
        }
    }

    cJSON_Delete(root);
    if (!ok || logo->child == NULL) {
        cJSON_Delete(light);
        ESP_LOGD(TAG, "Logo command ignored: invalid or empty");
        return false;
    }
    return ha_apply_patch(light, "Logo command");
}

/** Applies one HA speed command to the logo profile. */
static bool ha_cmd_logo_speed(const ha_msg_t *message)
{
    long speed = 0;      /* Requested logo speed. */
    cJSON *light = NULL; /* Settings light patch. */
    cJSON *logo = NULL;  /* The light.logo patch inside the light patch. */

    if (pd_product()->logo == NULL) {
        ESP_LOGI(TAG, "Logo speed command ignored: this product has no logo");
        return false;
    }
    if (!ha_parse_long(message->payload, 1, 100, &speed)) {
        ESP_LOGD(TAG, "Logo speed command ignored: invalid value");
        return false;
    }
    light = cJSON_CreateObject();
    logo = light != NULL ? cJSON_AddObjectToObject(light, "logo") : NULL;
    if (logo == NULL || !ha_add_num(logo, "speed", speed)) {
        cJSON_Delete(light);
        ESP_LOGE(TAG, "Logo speed command: out of memory");
        return false;
    }
    return ha_apply_patch(light, "Logo speed command");
}

/** Applies one HA mode command. */
static bool ha_cmd_mode(const ha_msg_t *message)
{
    const char *mode = NULL;     /* Wire mode name from the payload. */
    cJSON *light = NULL;         /* Settings light patch. */
    pd_settings_t settings;      /* Current settings, which decide the modes that are allowed. */
    pd_settings_get(&settings);
    if (!pd_product()->audio) {
        /* Without audio there is no music mode and no Mode select. */
        ESP_LOGI(TAG, "Mode command ignored: this product has no music mode");
        return false;
    }
    if (ha_text_equals(message->payload, "printer")) {
        mode = "printer";
    } else if (ha_text_equals(message->payload, "manual")) {
        mode = "manual";
    } else if (ha_text_equals(message->payload, "music")) {
        mode = "music";
    } else {
        ESP_LOGD(TAG, "Mode command ignored: invalid value");
        return false;
    }
    if (settings.source == PD_SRC_DDP || ha_printer_source(&settings) != (strcmp(mode, "printer") == 0)) {
        /* Printer mode belongs to a printer source. My color and Music belong to source none. Source ddp has no mode select. */
        ESP_LOGI(TAG, "Mode command ignored: mode %s does not fit the current source", mode);
        return false;
    }
    light = cJSON_CreateObject();
    if (light == NULL || !ha_add_str(light, "mode", mode)) {
        cJSON_Delete(light);
        ESP_LOGE(TAG, "Mode command: out of memory");
        return false;
    }
    return ha_apply_patch(light, "Mode command");
}

/** Applies one HA speed command to the manual or music profile. */
static bool ha_cmd_speed(const ha_msg_t *message)
{
    long speed = 0;              /* Requested profile speed. */
    pd_settings_t settings;      /* Current settings, which select the profile. */
    cJSON *light = NULL;         /* Settings light patch. */
    cJSON *profile = NULL;       /* Manual or music profile patch. */
    const char *section = NULL;  /* Name of the profile section. */

    pd_settings_get(&settings);
    if (ha_basic_light(&settings)) {
        ESP_LOGI(TAG, "Speed command ignored: this source has no effect speed");
        return false;
    }
    section = settings.mode == PD_MODE_MUSIC ? "music" : "manual";
    if (!ha_parse_long(message->payload, 1, 100, &speed)) {
        ESP_LOGD(TAG, "Speed command ignored: invalid value");
        return false;
    }
    light = cJSON_CreateObject();
    profile = light != NULL ? cJSON_AddObjectToObject(light, section) : NULL;
    if (profile == NULL || !ha_add_num(profile, "speed", speed)) {
        cJSON_Delete(light);
        ESP_LOGE(TAG, "Speed command: out of memory");
        return false;
    }
    return ha_apply_patch(light, "Speed command");
}

/** Applies one HA standby-minutes command. */
static bool ha_cmd_standby(const ha_msg_t *message)
{
    long minutes = 0;    /* Requested standby timeout. */
    cJSON *light = NULL; /* Settings light patch. */
    if (!ha_parse_long(message->payload, 0, 240, &minutes) || (minutes > 0 && minutes < 5)) {
        ESP_LOGD(TAG, "Standby command ignored: invalid value");
        return false;
    }
    light = cJSON_CreateObject();
    if (light == NULL || !ha_add_num(light, "standby_min", minutes)) {
        cJSON_Delete(light);
        ESP_LOGE(TAG, "Standby command: out of memory");
        return false;
    }
    return ha_apply_patch(light, "Standby command");
}

/** Applies one HA reverse-direction command. */
static bool ha_cmd_reverse(const ha_msg_t *message)
{
    bool reverse = false; /* Requested strip direction. */
    bool valid = false;   /* True when the payload is ON or OFF. */
    cJSON *light = NULL;  /* Settings light patch. */
    if (ha_text_equals(message->payload, "ON")) {
        reverse = true;
        valid = true;
    } else if (ha_text_equals(message->payload, "OFF")) {
        reverse = false;
        valid = true;
    }
    if (!valid) {
        ESP_LOGD(TAG, "Reverse command ignored: invalid value");
        return false;
    }
    light = cJSON_CreateObject();
    if (light == NULL || !ha_add_bool(light, "reverse", reverse)) {
        cJSON_Delete(light);
        ESP_LOGE(TAG, "Reverse command: out of memory");
        return false;
    }
    return ha_apply_patch(light, "Reverse command");
}

/** Applies one HA idle-music command. */
static bool ha_cmd_idle_music(const ha_msg_t *message)
{
    bool idle_music = false; /* Requested idle music setting. */
    bool valid = false;      /* True when the payload is ON or OFF. */
    cJSON *light = NULL;     /* Settings light patch. */
    pd_settings_t settings;  /* Current settings, which decide whether idle music exists. */
    pd_settings_get(&settings);
    if (!pd_product()->audio) {
        ESP_LOGI(TAG, "Idle music command ignored: this product has no audio");
        return false;
    }
    if (!ha_printer_source(&settings)) {
        ESP_LOGI(TAG, "Idle music command ignored: only a printer source has idle music");
        return false;
    }
    if (ha_text_equals(message->payload, "ON")) {
        idle_music = true;
        valid = true;
    } else if (ha_text_equals(message->payload, "OFF")) {
        idle_music = false;
        valid = true;
    }
    if (!valid) {
        ESP_LOGD(TAG, "Idle music command ignored: invalid value");
        return false;
    }
    light = cJSON_CreateObject();
    if (light == NULL || !ha_add_bool(light, "idle_music", idle_music)) {
        cJSON_Delete(light);
        ESP_LOGE(TAG, "Idle music command: out of memory");
        return false;
    }
    return ha_apply_patch(light, "Idle music command");
}

/** Saves debounced HA settings, then restarts the bar after one Home Assistant request. */
static bool ha_cmd_restart(const ha_msg_t *message)
{
    esp_err_t err = ESP_OK; /* Result of the settings save before the restart. */
    if (!ha_text_equals(message->payload, "PRESS")) {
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

/** Runs the LED channel-order test after one Home Assistant request. */
static bool ha_cmd_identify(const ha_msg_t *message)
{
    esp_err_t err = ESP_OK; /* Result of the color test. */
    if (!ha_text_equals(message->payload, "PRESS")) {
        ESP_LOGD(TAG, "Identify command ignored: invalid value");
        return false;
    }
    err = pd_light_color_test();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Identify failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

/** Publishes the bar availability as online. */
static void ha_publish_availability(void);

/** Handles one queued inbound message. */
static void ha_handle_message(const ha_msg_t *message)
{
    if (strcmp(message->topic, "homeassistant/status") == 0) {
        if (ha_text_equals(message->payload, "online")) {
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
    if (ha_topic_is(message->topic, "/light/set")) {
        (void)ha_cmd_light(message);
    } else if (ha_topic_is(message->topic, "/mode/set")) {
        (void)ha_cmd_mode(message);
    } else if (ha_topic_is(message->topic, "/speed/set")) {
        (void)ha_cmd_speed(message);
    } else if (ha_topic_is(message->topic, "/standby/set")) {
        (void)ha_cmd_standby(message);
    } else if (ha_topic_is(message->topic, "/reverse/set")) {
        (void)ha_cmd_reverse(message);
    } else if (ha_topic_is(message->topic, "/idle_music/set")) {
        (void)ha_cmd_idle_music(message);
    } else if (ha_topic_is(message->topic, "/restart")) {
        (void)ha_cmd_restart(message);
    } else if (ha_topic_is(message->topic, "/identify")) {
        (void)ha_cmd_identify(message);
    } else if (ha_topic_is(message->topic, "/logo/set")) {
        (void)ha_cmd_logo(message);
    } else if (ha_topic_is(message->topic, "/logo/speed/set")) {
        (void)ha_cmd_logo_speed(message);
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
    ha_topic(topic, sizeof(topic), "/availability");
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
    ha_topic(topic, sizeof(topic), "/printer/availability");
    if (ha_publish(topic, payload, 1, 1)) {
        s_last_link = (int)snapshot.link;
    }
}

/** Builds a complete JSON state document for the HA state topic. */
static char *ha_build_state(void)
{
    pd_settings_t settings;         /* Snapshot of the current settings. */
    pd_printer_snapshot_t printer;  /* Current printer snapshot. */
    pd_light_status_t light;        /* Current light status. */
    pd_net_status_t net;            /* Current network status. */
    cJSON *root = NULL;             /* State document root. */
    cJSON *color_object = NULL;     /* Color object. */
    cJSON *printer_object = NULL;   /* Printer object. */
    cJSON *system_object = NULL;    /* System object. */
    pd_rgb_t color = {0, 0, 0};     /* Base color of the selected profile. */
    pd_event_t event = {0};         /* Newest event log entry. */
    size_t event_count = 0;         /* Number of copied event entries. */
    const char *stage = "";         /* Human-readable stage text. */
    char stage_buf[48] = {0};       /* Buffer for the stage text. */
    int brightness = 0;             /* Reported brightness scaled to 0..255. */
    int64_t uptime_s = 0;           /* Whole seconds since boot. */
    bool ok = true;                 /* True while the document is complete. */
    bool on = false;                /* Reported light power state. */
    bool music_mode = false;        /* True while the music profile is the shown profile. */
    char *json = NULL;              /* Serialized state document. */

    pd_settings_get(&settings);
    pd_printer_get(&printer);
    pd_light_status(&light);
    pd_net_status(&net);
    uptime_s = esp_timer_get_time() / 1000000;

    music_mode = pd_product()->audio && settings.mode == PD_MODE_MUSIC;
    brightness = (int)(music_mode ? settings.music.brightness : settings.brightness);
    if (brightness < 0) {
        brightness = 0;
    } else if (brightness > 100) {
        brightness = 100;
    }
    brightness = (brightness * 255 + 50) / 100;
    on = settings.power && !light.standby;

    /* The color is reported with source none only: the manual or the music base color. */
    color = music_mode ? settings.music.color : settings.manual.color;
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
    ok = ha_add_str(root, "state", on ? "ON" : "OFF");
    ok = ok && ha_add_num(root, "brightness", brightness);
    if (ha_basic_light(&settings)) {
        /* A printer source or ddp gives the light on/off and brightness only. */
        ok = ok && ha_add_str(root, "color_mode", "brightness");
    } else {
        color_object = ok ? cJSON_AddObjectToObject(root, "color") : NULL;
        ok = ok && color_object != NULL;
        ok = ok && ha_add_num(color_object, "r", color.r);
        ok = ok && ha_add_num(color_object, "g", color.g);
        ok = ok && ha_add_num(color_object, "b", color.b);
        ok = ok && ha_add_str(root, "color_mode", "rgb");
        if (music_mode) {
            ok = ok && ha_add_str(root, "effect", ha_music_effect_display(settings.music.fx));
        } else {
            ok = ok && ha_add_str(root, "effect", ha_effect_display(settings.manual.fx));
        }
        if (pd_product()->audio) {
            /* Only a product with audio has the Mode select that reads this field. */
            ok = ok && ha_add_str(root, "mode", ha_mode_name(settings.mode));
        }
        ok = ok && ha_add_num(root, "speed", music_mode ? settings.music.speed : settings.manual.speed);
    }
    ok = ok && ha_add_num(root, "standby_min", settings.standby_min);
    ok = ok && ha_add_str(root, "reverse", settings.reverse ? "ON" : "OFF");
    if (ha_printer_source(&settings) && pd_product()->audio) {
        ok = ok && ha_add_str(root, "idle_music", settings.idle_music ? "ON" : "OFF");
    }
    ok = ok && ha_add_bool(root, "standby", light.standby);

    printer_object = ok ? cJSON_AddObjectToObject(root, "printer") : NULL;
    ok = ok && printer_object != NULL;
    ok = ok && ha_add_str(printer_object, "phase", pd_phase_name(printer.phase));
    if (printer.progress >= 0) {
        ok = ok && ha_add_num(printer_object, "progress", printer.progress);
    } else {
        ok = ok && ha_add_null(printer_object, "progress");
    }
    if (printer.remaining_min >= 0) {
        ok = ok && ha_add_num(printer_object, "remaining_min", printer.remaining_min);
    } else {
        ok = ok && ha_add_null(printer_object, "remaining_min");
    }
    ok = ok && ha_add_str(printer_object, "stage", stage);
    ok = ok && ha_add_str(printer_object, "link", pd_link_name(printer.link));
    ok = ok && ha_add_str(printer_object, "name", settings.pr_name);
    ok = ok && ha_add_str(printer_object, "ip", settings.pr_ip);
    ok = ok && ha_add_str(printer_object, "last_event",
                          event_count > 0 ? event.msg : "");

    system_object = ok ? cJSON_AddObjectToObject(root, "system") : NULL;
    ok = ok && system_object != NULL;
    if (net.sta_connected) {
        ok = ok && ha_add_num(system_object, "rssi", net.rssi);
    } else {
        ok = ok && ha_add_null(system_object, "rssi");
    }
    ok = ok && ha_add_str(system_object, "ip", net.sta_ip);
    ok = ok && ha_add_num(system_object, "uptime_s", (double)uptime_s);

    if (ok) {
        json = cJSON_PrintUnformatted(root);
    }
    cJSON_Delete(root);
    return json;
}

/** Builds the JSON state document of the Logo light for the logo state topic. Returns NULL on failure. */
static char *ha_build_logo_state(void)
{
    pd_settings_t settings;     /* Snapshot of the current settings. */
    cJSON *root = NULL;         /* State document root. */
    cJSON *color_object = NULL; /* Color object. */
    int brightness = 0;         /* Reported brightness scaled to 0..255. */
    bool ok = true;             /* True while the document is complete. */
    char *json = NULL;          /* Serialized state document. */

    pd_settings_get(&settings);
    brightness = (int)settings.logo.brightness;
    if (brightness > 100) {
        brightness = 100;
    }
    brightness = (brightness * 255 + 50) / 100;

    root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }
    /* The logo power is independent of the master power, standby, and the printer state. */
    ok = ha_add_str(root, "state", settings.logo.power ? "ON" : "OFF");
    ok = ok && ha_add_num(root, "brightness", brightness);
    color_object = ok ? cJSON_AddObjectToObject(root, "color") : NULL;
    ok = ok && color_object != NULL;
    ok = ok && ha_add_num(color_object, "r", settings.logo.color.r);
    ok = ok && ha_add_num(color_object, "g", settings.logo.color.g);
    ok = ok && ha_add_num(color_object, "b", settings.logo.color.b);
    ok = ok && ha_add_str(root, "color_mode", "rgb");
    ok = ok && ha_add_str(root, "effect", ha_effect_display(settings.logo.fx));
    ok = ok && ha_add_num(root, "speed", settings.logo.speed);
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
    ha_topic(topic, sizeof(topic), "/state");
    published = ha_publish(topic, json, 0, 1);
    cJSON_free(json);
    if (published && pd_product()->logo != NULL) {
        json = ha_build_logo_state();
        if (json == NULL) {
            ESP_LOGE(TAG, "Logo state document build failed");
            return false;
        }
        ha_topic(topic, sizeof(topic), "/logo/state");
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

/** Adds a removal stub for a component: only its platform, which tells HA to remove the entity. Returns false on failure. */
static bool ha_add_removal_stub(cJSON *components, const char *key, const char *platform)
{
    cJSON *component = cJSON_AddObjectToObject(components, key); /* Stub object. */
    return component != NULL && ha_add_str(component, "platform", platform);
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
    bool basic_light = ha_basic_light(settings);       /* True with a printer source or ddp: brightness light only. */
    bool printer_source = ha_printer_source(settings); /* True with a printer source: the idle music switch exists. */
    bool audio = pd_product()->audio;                  /* True with audio: the Mode select and the idle music switch can exist. */
    const pd_logo_hw_t *logo = pd_product()->logo;     /* Logo hardware, or NULL without a logo. */
    const char *effects[HA_EFFECT_NAMES_MAX];          /* Effect names offered by one light. */
    size_t effect_count = 0;                           /* Number of entries in the effect list. */

    if (components == NULL) {
        return NULL;
    }
    effect_count = ha_effect_list(effects, false);
    ha_topic(state_topic, sizeof(state_topic), "/state");
    ha_topic(availability_topic, sizeof(availability_topic), "/availability");
    ha_topic(printer_availability_topic, sizeof(printer_availability_topic),
             "/printer/availability");

    component = cJSON_AddObjectToObject(components, "light");
    ha_unique_id(uid, sizeof(uid), "light");
    ha_topic(command_topic, sizeof(command_topic), "/light/set");
    ok = component != NULL && ha_add_str(component, "platform", "light") &&
         ha_add_null(component, "name") && ha_add_str(component, "unique_id", uid) &&
         ha_add_str(component, "schema", "json") && ha_add_bool(component, "brightness", true) &&
         ha_add_num(component, "brightness_scale", 255) &&
         (basic_light ? ha_add_array(component, "supported_color_modes", s_color_modes_brightness,
                                   s_color_mode_brightness_count)
                    : ha_add_array(component, "supported_color_modes", s_color_modes_rgb,
                                   s_color_mode_rgb_count)) &&
         /* The effect list skips "Printer status", which only a printer source has. */
         (basic_light || (ha_add_bool(component, "effect", true) &&
                        ha_add_array(component, "effect_list", effects, effect_count))) &&
         ha_add_str(component, "command_topic", command_topic) &&
         ha_add_str(component, "state_topic", state_topic);
    if (!ok) {
        cJSON_Delete(components);
        return NULL;
    }

    if (!basic_light && audio) {
        component = cJSON_AddObjectToObject(components, "mode");
        ha_unique_id(uid, sizeof(uid), "mode");
        ha_topic(command_topic, sizeof(command_topic), "/mode/set");
        ok = component != NULL && ha_add_str(component, "platform", "select") &&
             ha_add_str(component, "name", "Mode") && ha_add_str(component, "unique_id", uid) &&
             ha_add_str(component, "command_topic", command_topic) &&
             ha_add_str(component, "state_topic", state_topic) &&
             ha_add_array(component, "options", s_mode_options, s_mode_option_count) &&
             ha_add_str(component, "value_template",
                        "{{ 'Music' if value_json.mode == 'music' else 'My color' }}") &&
             ha_add_str(component, "command_template",
                        "{{ 'music' if value == 'Music' else 'manual' }}");
        if (!ok) {
            cJSON_Delete(components);
            return NULL;
        }
    } else if (removal_stubs && audio) {
        if (!ha_add_removal_stub(components, "mode", "select")) {
            cJSON_Delete(components);
            return NULL;
        }
    }

    if (!basic_light) {
        component = cJSON_AddObjectToObject(components, "speed");
        ha_unique_id(uid, sizeof(uid), "speed");
        ha_topic(command_topic, sizeof(command_topic), "/speed/set");
        ok = component != NULL && ha_add_str(component, "platform", "number") &&
             ha_add_str(component, "name", "Effect speed") &&
             ha_add_str(component, "unique_id", uid) &&
             ha_add_str(component, "command_topic", command_topic) &&
             ha_add_str(component, "state_topic", state_topic) &&
             ha_add_str(component, "value_template", "{{ value_json.speed }}") &&
             ha_add_num(component, "min", 1) && ha_add_num(component, "max", 100) &&
             ha_add_num(component, "step", 1) && ha_add_str(component, "mode", "slider") &&
             ha_add_str(component, "entity_category", "config");
        if (!ok) {
            cJSON_Delete(components);
            return NULL;
        }
    } else if (removal_stubs) {
        if (!ha_add_removal_stub(components, "speed", "number")) {
            cJSON_Delete(components);
            return NULL;
        }
    }

    component = cJSON_AddObjectToObject(components, "standby");
    ha_unique_id(uid, sizeof(uid), "standby");
    ha_topic(command_topic, sizeof(command_topic), "/standby/set");
    ok = component != NULL && ha_add_str(component, "platform", "number") &&
         ha_add_str(component, "name", "Standby timeout") &&
         ha_add_str(component, "unique_id", uid) &&
         ha_add_str(component, "command_topic", command_topic) &&
         ha_add_str(component, "state_topic", state_topic) &&
         ha_add_str(component, "value_template", "{{ value_json.standby_min }}") &&
         ha_add_str(component, "device_class", "duration") &&
         ha_add_str(component, "unit_of_measurement", "min") &&
         ha_add_num(component, "min", 0) && ha_add_num(component, "max", 240) &&
         ha_add_num(component, "step", 5) && ha_add_str(component, "mode", "box") &&
         ha_add_str(component, "entity_category", "config");
    if (!ok) {
        cJSON_Delete(components);
        return NULL;
    }

    component = cJSON_AddObjectToObject(components, "reverse");
    ha_unique_id(uid, sizeof(uid), "reverse");
    ha_topic(command_topic, sizeof(command_topic), "/reverse/set");
    ok = component != NULL && ha_add_str(component, "platform", "switch") &&
         ha_add_str(component, "name", "Reverse") && ha_add_str(component, "unique_id", uid) &&
         ha_add_str(component, "command_topic", command_topic) &&
         ha_add_str(component, "state_topic", state_topic) &&
         ha_add_str(component, "value_template", "{{ value_json.reverse }}") &&
         ha_add_str(component, "payload_on", "ON") &&
         ha_add_str(component, "payload_off", "OFF") &&
         ha_add_str(component, "state_on", "ON") &&
         ha_add_str(component, "state_off", "OFF") &&
         ha_add_str(component, "entity_category", "config");
    if (!ok) {
        cJSON_Delete(components);
        return NULL;
    }

    if (printer_source && audio) {
        component = cJSON_AddObjectToObject(components, "idle_music");
        ha_unique_id(uid, sizeof(uid), "idle_music");
        ha_topic(command_topic, sizeof(command_topic), "/idle_music/set");
        ok = component != NULL && ha_add_str(component, "platform", "switch") &&
             ha_add_str(component, "name", "Music when idle") &&
             ha_add_str(component, "unique_id", uid) &&
             ha_add_str(component, "command_topic", command_topic) &&
             ha_add_str(component, "state_topic", state_topic) &&
             ha_add_str(component, "value_template", "{{ value_json.idle_music }}") &&
             ha_add_str(component, "payload_on", "ON") &&
             ha_add_str(component, "payload_off", "OFF") &&
             ha_add_str(component, "state_on", "ON") &&
             ha_add_str(component, "state_off", "OFF") &&
             ha_add_str(component, "entity_category", "config");
        if (!ok) {
            cJSON_Delete(components);
            return NULL;
        }
    } else if (removal_stubs && audio) {
        if (!ha_add_removal_stub(components, "idle_music", "switch")) {
            cJSON_Delete(components);
            return NULL;
        }
    }

    if (logo != NULL) {
        /* The Logo light and its speed number depend on no source, and they read the logo state topic. */
        char logo_state_topic[64]; /* Logo state topic. */
        ha_topic(logo_state_topic, sizeof(logo_state_topic), "/logo/state");
        effect_count = ha_effect_list(effects, true);
        component = cJSON_AddObjectToObject(components, "logo_light");
        ha_unique_id(uid, sizeof(uid), "logo_light");
        ha_topic(command_topic, sizeof(command_topic), "/logo/set");
        ok = component != NULL && ha_add_str(component, "platform", "light") &&
             ha_add_str(component, "name", "Logo") && ha_add_str(component, "unique_id", uid) &&
             ha_add_str(component, "schema", "json") && ha_add_bool(component, "brightness", true) &&
             ha_add_num(component, "brightness_scale", 255) &&
             ha_add_array(component, "supported_color_modes", s_color_modes_rgb, s_color_mode_rgb_count) &&
             ha_add_bool(component, "effect", true) &&
             ha_add_array(component, "effect_list", effects, effect_count) &&
             ha_add_str(component, "command_topic", command_topic) &&
             ha_add_str(component, "state_topic", logo_state_topic);
        if (!ok) {
            cJSON_Delete(components);
            return NULL;
        }

        component = cJSON_AddObjectToObject(components, "logo_speed");
        ha_unique_id(uid, sizeof(uid), "logo_speed");
        ha_topic(command_topic, sizeof(command_topic), "/logo/speed/set");
        ok = component != NULL && ha_add_str(component, "platform", "number") &&
             ha_add_str(component, "name", "Logo effect speed") &&
             ha_add_str(component, "unique_id", uid) &&
             ha_add_str(component, "command_topic", command_topic) &&
             ha_add_str(component, "state_topic", logo_state_topic) &&
             ha_add_str(component, "value_template", "{{ value_json.speed }}") &&
             ha_add_num(component, "min", 1) && ha_add_num(component, "max", 100) &&
             ha_add_num(component, "step", 1) && ha_add_str(component, "mode", "slider") &&
             ha_add_str(component, "entity_category", "config");
        if (!ok) {
            cJSON_Delete(components);
            return NULL;
        }
    }

    component = cJSON_AddObjectToObject(components, "printer_state");
    ha_unique_id(uid, sizeof(uid), "printer_state");
    ok = component != NULL && ha_add_str(component, "platform", "sensor") &&
         ha_add_str(component, "name", "Printer state") &&
         ha_add_str(component, "unique_id", uid) &&
         ha_add_str(component, "state_topic", state_topic) &&
         ha_add_str(component, "device_class", "enum") &&
         ha_add_array(component, "options", s_phase_options, s_phase_option_count) &&
         ha_add_str(component, "value_template",
                    "{{ None if value_json.printer.phase == 'unknown' "
                    "else value_json.printer.phase }}") &&
         ha_add_printer_availability(component, availability_topic,
                                     printer_availability_topic);
    if (!ok) {
        cJSON_Delete(components);
        return NULL;
    }

    component = cJSON_AddObjectToObject(components, "progress");
    ha_unique_id(uid, sizeof(uid), "progress");
    ok = component != NULL && ha_add_str(component, "platform", "sensor") &&
         ha_add_str(component, "name", "Progress") && ha_add_str(component, "unique_id", uid) &&
         ha_add_str(component, "state_topic", state_topic) &&
         ha_add_str(component, "value_template", "{{ value_json.printer.progress }}") &&
         ha_add_str(component, "unit_of_measurement", "%") &&
         ha_add_str(component, "state_class", "measurement") &&
         ha_add_printer_availability(component, availability_topic,
                                     printer_availability_topic);
    if (!ok) {
        cJSON_Delete(components);
        return NULL;
    }

    component = cJSON_AddObjectToObject(components, "remaining");
    ha_unique_id(uid, sizeof(uid), "remaining");
    ok = component != NULL && ha_add_str(component, "platform", "sensor") &&
         ha_add_str(component, "name", "Remaining time") &&
         ha_add_str(component, "unique_id", uid) &&
         ha_add_str(component, "state_topic", state_topic) &&
         ha_add_str(component, "value_template", "{{ value_json.printer.remaining_min }}") &&
         ha_add_str(component, "device_class", "duration") &&
         ha_add_str(component, "unit_of_measurement", "min") &&
         ha_add_printer_availability(component, availability_topic,
                                     printer_availability_topic);
    if (!ok) {
        cJSON_Delete(components);
        return NULL;
    }

    component = cJSON_AddObjectToObject(components, "stage");
    ha_unique_id(uid, sizeof(uid), "stage");
    ok = component != NULL && ha_add_str(component, "platform", "sensor") &&
         ha_add_str(component, "name", "Stage") && ha_add_str(component, "unique_id", uid) &&
         ha_add_str(component, "state_topic", state_topic) &&
         ha_add_str(component, "value_template", "{{ value_json.printer.stage }}") &&
         ha_add_printer_availability(component, availability_topic,
                                     printer_availability_topic);
    if (!ok) {
        cJSON_Delete(components);
        return NULL;
    }

    component = cJSON_AddObjectToObject(components, "printer_link");
    ha_unique_id(uid, sizeof(uid), "printer_link");
    ok = component != NULL && ha_add_str(component, "platform", "binary_sensor") &&
         ha_add_str(component, "name", "Printer connection") &&
         ha_add_str(component, "unique_id", uid) &&
         ha_add_str(component, "state_topic", state_topic) &&
         ha_add_str(component, "device_class", "connectivity") &&
         ha_add_str(component, "entity_category", "diagnostic") &&
         ha_add_str(component, "value_template",
                    "{{ 'ON' if value_json.printer.link == 'live' else 'OFF' }}") &&
         ha_add_str(component, "json_attributes_topic", state_topic) &&
         ha_add_str(component, "json_attributes_template", "{{ value_json.printer | tojson }}");
    if (!ok) {
        cJSON_Delete(components);
        return NULL;
    }

    component = cJSON_AddObjectToObject(components, "restart");
    ha_unique_id(uid, sizeof(uid), "restart");
    ha_topic(command_topic, sizeof(command_topic), "/restart");
    ok = component != NULL && ha_add_str(component, "platform", "button") &&
         ha_add_str(component, "name", "Restart") && ha_add_str(component, "unique_id", uid) &&
         ha_add_str(component, "device_class", "restart") &&
         ha_add_str(component, "entity_category", "config") &&
         ha_add_str(component, "command_topic", command_topic) &&
         ha_add_str(component, "payload_press", "PRESS");
    if (!ok) {
        cJSON_Delete(components);
        return NULL;
    }

    component = cJSON_AddObjectToObject(components, "identify");
    ha_unique_id(uid, sizeof(uid), "identify");
    ha_topic(command_topic, sizeof(command_topic), "/identify");
    ok = component != NULL && ha_add_str(component, "platform", "button") &&
         ha_add_str(component, "name", "Identify") && ha_add_str(component, "unique_id", uid) &&
         ha_add_str(component, "device_class", "identify") &&
         ha_add_str(component, "entity_category", "config") &&
         ha_add_str(component, "command_topic", command_topic) &&
         ha_add_str(component, "payload_press", "PRESS");
    if (!ok) {
        cJSON_Delete(components);
        return NULL;
    }

    component = cJSON_AddObjectToObject(components, "rssi");
    ha_unique_id(uid, sizeof(uid), "rssi");
    ok = component != NULL && ha_add_str(component, "platform", "sensor") &&
         ha_add_str(component, "name", "Wi-Fi signal") &&
         ha_add_str(component, "unique_id", uid) &&
         ha_add_str(component, "state_topic", state_topic) &&
         ha_add_str(component, "device_class", "signal_strength") &&
         ha_add_str(component, "unit_of_measurement", "dBm") &&
         ha_add_str(component, "state_class", "measurement") &&
         ha_add_str(component, "entity_category", "diagnostic") &&
         ha_add_bool(component, "enabled_by_default", false) &&
         ha_add_str(component, "value_template", "{{ value_json.system.rssi }}");
    if (!ok) {
        cJSON_Delete(components);
        return NULL;
    }

    component = cJSON_AddObjectToObject(components, "ip");
    ha_unique_id(uid, sizeof(uid), "ip");
    ok = component != NULL && ha_add_str(component, "platform", "sensor") &&
         ha_add_str(component, "name", "IP address") &&
         ha_add_str(component, "unique_id", uid) &&
         ha_add_str(component, "state_topic", state_topic) &&
         ha_add_str(component, "entity_category", "diagnostic") &&
         ha_add_str(component, "value_template", "{{ value_json.system.ip }}");
    if (!ok) {
        cJSON_Delete(components);
        return NULL;
    }

    component = cJSON_AddObjectToObject(components, "last_restart");
    ha_unique_id(uid, sizeof(uid), "last_restart");
    ok = component != NULL && ha_add_str(component, "platform", "sensor") &&
         ha_add_str(component, "name", "Last restart") &&
         ha_add_str(component, "unique_id", uid) &&
         ha_add_str(component, "state_topic", state_topic) &&
         ha_add_str(component, "device_class", "timestamp") &&
         ha_add_str(component, "entity_category", "diagnostic") &&
         ha_add_str(component, "value_template",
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
    ha_topic(availability_topic, sizeof(availability_topic), "/availability");

    device = cJSON_AddObjectToObject(root, "device");
    ok = device != NULL && ha_add_str(device, "identifiers", device_id) &&
         ha_add_str(device, "name", pd_product()->name) &&
         ha_add_str(device, "manufacturer", "BIGTREETECH") &&
         ha_add_str(device, "model", pd_product()->model) &&
         ha_add_str(device, "sw_version", esp_app_get_description()->version) &&
         ha_add_str(device, "serial_number", s_mac);
    if (ok) {
        connections = ha_build_connections();
        ok = connections != NULL && cJSON_AddItemToObject(device, "connections", connections);
        if (!ok) {
            cJSON_Delete(connections);
        }
    }
    if (ok && net.sta_ip[0] != '\0') {
        snprintf(config_url, sizeof(config_url), "http://%s/", net.sta_ip);
        ok = ha_add_str(device, "configuration_url", config_url);
    }
    if (ok) {
        availability = cJSON_AddArrayToObject(root, "availability");
        ok = availability != NULL && ha_add_availability_entry(availability, availability_topic);
    }
    origin = ok ? cJSON_AddObjectToObject(root, "origin") : NULL;
    ok = ok && origin != NULL && ha_add_str(origin, "name", pd_product()->ha_origin_name) &&
         ha_add_str(origin, "sw", esp_app_get_description()->version) &&
         ha_add_str(origin, "url", pd_product()->ha_origin_url);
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
    /** Inbound topic suffixes relative to the base topic. */
    static const char *const suffixes[] = {
        "/light/set", "/mode/set", "/speed/set", "/standby/set", "/reverse/set",
        "/idle_music/set", "/restart", "/identify", "/printer/input",
        "/logo/set", "/logo/speed/set",
    };
    char topic[64]; /* Topic under construction. */
    size_t index = 0; /* Loop index over the suffixes. */
    for (index = 0; index < sizeof(suffixes) / sizeof(suffixes[0]); index++) {
        int message_id = -1; /* Subscribe message id, negative on failure. */
        if (!pd_product()->audio &&
            (strcmp(suffixes[index], "/mode/set") == 0 || strcmp(suffixes[index], "/idle_music/set") == 0)) {
            continue; /* A product without audio has no Mode select and no idle music switch. */
        }
        if (pd_product()->logo == NULL && strncmp(suffixes[index], "/logo/", 6) == 0) {
            continue; /* A product without a logo has no logo light. */
        }
        ha_topic(topic, sizeof(topic), suffixes[index]);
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
    ha_topic(will_topic, sizeof(will_topic), "/availability");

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
        ha_topic(topic, sizeof(topic), "/availability");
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
