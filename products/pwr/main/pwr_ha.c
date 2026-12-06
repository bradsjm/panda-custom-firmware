/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Power extension Home Assistant parts: the discovery components, the state members, the inbound command topics, and
 * the command handlers. The core publisher calls them through the pd_ext.h hooks. Object ids, topics, and platforms are
 * the contract of products/pwr/API.md.
 *
 * Memory: the discovery components are built as one raw JSON text each (cJSON_AddRawToObject), not as a tree of nodes,
 * because a node tree of 29 components would cost several times the text size on the ESP32-C2.
 * Owner: PWR integration. Contract: phase3-contract.md section 7 and products/pwr/API.md (Home Assistant).
 */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_log.h"

#include "pd.h"
#include "pd_ext.h"
#include "pd_ha_internal.h"
#include "pwr_control.h"

/** Log tag of the Home Assistant parts. It is the tag of the core module. */
static const char *TAG = "ps_ha";

/** Size of the buffer that holds one component text in bytes. */
#define COMPONENT_BUF 1024

/**
 * One discovery component of the power family. Its JSON keys use the Home Assistant MQTT discovery abbreviations
 * (homeassistant/components/mqtt/abbreviations.py), which HA expands in every component of a device-based document.
 */
typedef struct {
    const char *id;       /**< Object id: map key, unique id suffix, and topic prefix. */
    const char *platform; /**< Home Assistant platform. */
    const char *name;     /**< Entity name, without the device name. */
    const char *value;    /**< Jinja value template for the state topic, or NULL for none. */
    const char *command;  /**< Command topic suffix, or NULL for none. */
    const char *extra;    /**< Further members as JSON text without braces, or NULL. */
    const char *avail;    /**< Jinja condition that must hold for the entity to be available, or NULL for the device only. */
} ha_component_t;

/** Members of every switch: the payloads and states, as abbreviated keys. */
#define SWITCH_EXTRA "\"pl_on\":\"ON\",\"pl_off\":\"OFF\",\"stat_on\":\"ON\",\"stat_off\":\"OFF\""
/** Members of every config entity. */
#define CONFIG_EXTRA "\"ent_cat\":\"config\""
/** Template of a power limit number: an unset limit shows as the reset payload. */
#define LIMIT_TEMPLATE(key) \
    "{{ value_json.config." key " if value_json.config." key " is not none else 'None' }}"
/** Template of a binary sensor member. */
#define ON_OFF(expr) "{{ 'ON' if " expr " else 'OFF' }}"

/** The 30 power components in discovery order: 22 power components, the four Touch link components, then the four Touch limit components. The ids are final. */
static const ha_component_t s_components[] = {
    {"relay", "switch", "Relay", ON_OFF("value_json.power.relay"), "/relay/set", SWITCH_EXTRA, NULL},
    {"usb1", "switch", "USB1", ON_OFF("value_json.power.usb1"), "/usb1/set", SWITCH_EXTRA,
     "not value_json.power.usb1_follow"},
    {"usb1_follow", "switch", "USB1 follows relay", ON_OFF("value_json.power.usb1_follow"), "/usb1_follow/set",
     SWITCH_EXTRA "," CONFIG_EXTRA, NULL},
    {"auto_off", "switch", "Auto power-off", ON_OFF("value_json.power.auto_off"), "/auto_off/set",
     SWITCH_EXTRA "," CONFIG_EXTRA, NULL},
    {"voltage", "sensor", "Voltage", "{{ value_json.power.meter.voltage_v }}", NULL,
     "\"dev_cla\":\"voltage\",\"unit_of_meas\":\"V\",\"stat_cla\":\"measurement\"",
     "value_json.power.meter.voltage_v is not none"},
    {"current", "sensor", "Current", "{{ value_json.power.meter.current_a }}", NULL,
     "\"dev_cla\":\"current\",\"unit_of_meas\":\"A\",\"stat_cla\":\"measurement\"",
     "value_json.power.meter.current_a is not none"},
    {"power", "sensor", "Power", "{{ value_json.power.meter.power_w }}", NULL,
     "\"dev_cla\":\"power\",\"unit_of_meas\":\"W\",\"stat_cla\":\"measurement\"",
     "value_json.power.meter.power_w is not none"},
    {"frequency", "sensor", "Frequency", "{{ value_json.power.meter.frequency_hz }}", NULL,
     "\"dev_cla\":\"frequency\",\"unit_of_meas\":\"Hz\",\"stat_cla\":\"measurement\"",
     "value_json.power.meter.frequency_hz is not none"},
    {"energy", "sensor", "Energy", "{{ value_json.power.meter.energy_kwh }}", NULL,
     "\"dev_cla\":\"energy\",\"unit_of_meas\":\"kWh\",\"stat_cla\":\"total_increasing\",\"sug_dsp_prc\":3",
     "value_json.power.meter.energy_kwh is not none"},
    {"countdown_s", "number", "Countdown duration", "{{ value_json.config.countdown_s }}", "/countdown_s/set",
     "\"min\":0,\"max\":4294967295,\"step\":1,\"mode\":\"box\",\"dev_cla\":\"duration\","
     "\"unit_of_meas\":\"s\"," CONFIG_EXTRA,
     NULL},
    {"countdown_left", "sensor", "Countdown remaining", "{{ value_json.power.countdown_left_s }}", NULL,
     "\"dev_cla\":\"duration\",\"unit_of_meas\":\"s\",\"stat_cla\":\"measurement\"", NULL},
    {"start_countdown", "button", "Start countdown", NULL, "/start_countdown/press", "\"pl_prs\":\"PRESS\"", NULL},
    {"pause_countdown", "button", "Pause countdown", NULL, "/pause_countdown/press", "\"pl_prs\":\"PRESS\"", NULL},
    {"cancel_countdown", "button", "Cancel countdown", NULL, "/cancel_countdown/press", "\"pl_prs\":\"PRESS\"",
     NULL},
    {"energy_reset", "button", "Reset energy", NULL, "/energy_reset/press",
     "\"pl_prs\":\"PRESS\"," CONFIG_EXTRA, NULL},
    {"limit_w", "number", "Overpower limit", LIMIT_TEMPLATE("limit_w"), "/limit_w/set",
     "\"min\":10,\"max\":3000,\"step\":1,\"mode\":\"box\",\"dev_cla\":\"power\",\"unit_of_meas\":\"W\","
     CONFIG_EXTRA,
     NULL},
    {"sustained_w", "number", "Sustained-load limit", LIMIT_TEMPLATE("sustained_w"), "/sustained_w/set",
     "\"min\":10,\"max\":3000,\"step\":1,\"mode\":\"box\",\"dev_cla\":\"power\",\"unit_of_meas\":\"W\","
     CONFIG_EXTRA,
     NULL},
    {"limit_s", "number", "Overpower time", "{{ value_json.config.limit_s }}", "/limit_s/set",
     "\"min\":5,\"max\":600,\"step\":1,\"mode\":\"box\",\"dev_cla\":\"duration\",\"unit_of_meas\":\"s\","
     CONFIG_EXTRA,
     NULL},
    {"sustained_min", "number", "Sustained-load time", "{{ value_json.config.sustained_min }}", "/sustained_min/set",
     "\"min\":1,\"max\":240,\"step\":1,\"mode\":\"box\",\"dev_cla\":\"duration\",\"unit_of_meas\":\"min\","
     CONFIG_EXTRA,
     NULL},
    {"protect_tripped", "binary_sensor", "Protection tripped", ON_OFF("value_json.power.protect.lockout"), NULL,
     "\"pl_on\":\"ON\",\"pl_off\":\"OFF\",\"dev_cla\":\"problem\","
     "\"json_attr_tpl\":\"{% set t = value_json.power.protect.trip %}"
     "{{ {'check': t.check if t else none, 'value': t.value if t else none, 'unit': t.unit if t else none, "
     "'uptime_s': t.uptime_s if t else none, 'persist_ok': value_json.power.protect.persist_ok} | tojson }}\"",
     NULL},
    {"protect_alert", "sensor", "Protection alert",
     "{{ value_json.power.protect.alerts[0] if value_json.power.protect.alerts | length > 0 else 'none' }}", NULL,
     "\"dev_cla\":\"enum\",\"ops\":[\"none\",\"welded_relay\",\"meter_fail\",\"output_mismatch\"],"
     "\"ent_cat\":\"diagnostic\"",
     NULL},
    {"protect_trip", "button", "Emergency off", NULL, "/protect_trip/press", "\"pl_prs\":\"PRESS\"", NULL},
    {"touch_state", "sensor", "Touch link", "{{ value_json.power.touch.state }}", NULL,
     "\"dev_cla\":\"enum\",\"ops\":[\"disabled\",\"binding\",\"hello\",\"linked\",\"lost\"],"
     "\"ent_cat\":\"diagnostic\","
     "\"json_attr_tpl\":\"{% set t = value_json.power.touch %}"
     "{{ {'channel': t.channel, 'wifi_channel': t.wifi_channel, 'channel_conflict': t.channel_conflict, "
     "'last_rx_s': t.last_rx_s, 'persist_ok': t.persist_ok, 'error': t.error, 'reachable': t.reachable, "
     "'http_last_s': t.http_last_s} | tojson }}\"",
     NULL},
    {"touch_problem", "binary_sensor", "Touch link problem",
     ON_OFF("((value_json.power.touch.state == 'lost' or value_json.power.touch.channel_conflict) and "
            "not value_json.power.touch.reachable) or value_json.power.touch.error != '' or "
            "not value_json.power.touch.persist_ok"),
     NULL, "\"pl_on\":\"ON\",\"pl_off\":\"OFF\",\"dev_cla\":\"problem\",\"ent_cat\":\"diagnostic\"",
     NULL},
    {"touch_bind_start", "button", "Touch bind", NULL, "/touch_bind_start/press",
     "\"pl_prs\":\"PRESS\"," CONFIG_EXTRA, NULL},
    {"touch_unbind", "button", "Touch unbind", NULL, "/touch_unbind/press", "\"pl_prs\":\"PRESS\"," CONFIG_EXTRA,
     NULL},
    {"touch_bed_limit", "sensor", "Auto power-off bed limit", "{{ value_json.power.touch_limits.bed.c }}", NULL,
     "\"dev_cla\":\"temperature\",\"unit_of_meas\":\"\\u00b0C\"", "value_json.power.touch_limits.bed is not none"},
    {"touch_bed_on", "binary_sensor", "Auto power-off bed check", ON_OFF("value_json.power.touch_limits.bed.on"), NULL,
     "\"pl_on\":\"ON\",\"pl_off\":\"OFF\"", "value_json.power.touch_limits.bed is not none"},
    {"touch_nozzle_limit", "sensor", "Auto power-off nozzle limit", "{{ value_json.power.touch_limits.nozzle.c }}",
     NULL, "\"dev_cla\":\"temperature\",\"unit_of_meas\":\"\\u00b0C\"",
     "value_json.power.touch_limits.nozzle is not none"},
    {"touch_nozzle_on", "binary_sensor", "Auto power-off nozzle check",
     ON_OFF("value_json.power.touch_limits.nozzle.on"), NULL, "\"pl_on\":\"ON\",\"pl_off\":\"OFF\"",
     "value_json.power.touch_limits.nozzle is not none"},
};
/** Number of power components. */
#define COMPONENT_COUNT (sizeof(s_components) / sizeof(s_components[0]))

/** Heap workspace of the component builder: the component text and the topics, so they take no publisher stack. */
typedef struct {
    char text[COMPONENT_BUF]; /**< JSON text of the component under construction. */
    char base[48];            /**< Base topic that the "~" member of a component stands for. */
    char state[64];           /**< Full state topic. */
    char avail[64];           /**< Full device availability topic. */
    char command[80];         /**< Command topic of the component, full or with the "~" prefix. */
    char uid[48];             /**< Unique id of the component. */
} ha_ws_t;

/**
 * Appends a formatted piece to the text of w at offset *n. Returns false when it does not fit. The inserted strings are
 * fixed literals, topics, or ids, so none needs escaping.
 */
static bool append(ha_ws_t *w, int *n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static bool append(ha_ws_t *w, int *n, const char *fmt, ...)
{
    va_list args; /* Arguments of the piece. */
    int written;  /* Characters of the piece. */

    va_start(args, fmt);
    written = vsnprintf(w->text + *n, sizeof(w->text) - (size_t)*n, fmt, args);
    va_end(args);
    if (written < 0 || (size_t)(*n + written) >= sizeof(w->text)) {
        return false;
    }
    *n += written;
    return true;
}

/**
 * Builds the JSON text of one component into w->text. Returns false when the text does not fit. A component with two
 * or more topics sets "~" to the base topic and writes each topic as "~" plus its suffix: HA expands that in each topic
 * of the component, including its availability entries. A component with fewer topics would grow, so it keeps full
 * topics.
 */
static bool build_component(ha_ws_t *w, const ha_component_t *c)
{
    int n = 0;                                                      /* Characters written so far. */
    bool attrs = c->extra != NULL && strstr(c->extra, "\"json_attr_tpl\"") != NULL; /* True when a template reads state. */
    int topics = (c->value != NULL ? 1 : 0) + (c->command != NULL ? 1 : 0) + (c->avail != NULL ? 2 : 0) +
                 (attrs ? 1 : 0);                                   /* Topics that the component writes. */
    bool based = topics >= 2;                                       /* True when topics use the "~" base. */
    const char *state = based ? "~/state" : w->state;               /* State topic as written. */
    const char *avail = based ? "~/availability" : w->avail;        /* Availability topic as written. */

    pd_ha_unique_id(w->uid, sizeof(w->uid), c->id);
    if (!append(w, &n, "{\"p\":\"%s\",\"name\":\"%s\",\"uniq_id\":\"%s\"", c->platform, c->name, w->uid)) {
        return false;
    }
    if (based && !append(w, &n, ",\"~\":\"%s\"", w->base)) {
        return false;
    }
    if (c->value != NULL && !append(w, &n, ",\"stat_t\":\"%s\",\"val_tpl\":\"%s\"", state, c->value)) {
        return false;
    }
    if (c->command != NULL) {
        if (based) {
            snprintf(w->command, sizeof(w->command), "~%s", c->command);
        } else {
            pd_ha_topic(w->command, sizeof(w->command), c->command);
        }
        if (!append(w, &n, ",\"cmd_t\":\"%s\"", w->command)) {
            return false;
        }
    }
    if (c->extra != NULL && !append(w, &n, ",%s", c->extra)) {
        return false;
    }
    /* An attributes template needs the topic it reads: the state topic. */
    if (attrs && !append(w, &n, ",\"json_attr_t\":\"%s\"", state)) {
        return false;
    }
    if (c->avail != NULL &&
        !append(w, &n,
                ",\"avty\":[{\"topic\":\"%s\"},{\"topic\":\"%s\",\"val_tpl\":"
                "\"{{ 'online' if %s else 'offline' }}\",\"pl_avail\":\"online\","
                "\"pl_not_avail\":\"offline\"}],\"avty_mode\":\"all\"",
                avail, state, c->avail)) {
        return false;
    }
    return append(w, &n, "}");
}

bool pd_ext_ha_components(cJSON *components, const pd_settings_t *settings, bool removal_stubs)
{
    ha_ws_t *w;     /* Workspace. */
    size_t i;       /* Component index. */
    bool ok = true; /* True while every component was added. */

    (void)settings;
    (void)removal_stubs; /* The core never asks the power family for removal stubs. */
    w = malloc(sizeof(*w));
    if (w == NULL) {
        return false;
    }
    pd_ha_topic(w->base, sizeof(w->base), "");
    pd_ha_topic(w->state, sizeof(w->state), "/state");
    pd_ha_topic(w->avail, sizeof(w->avail), "/availability");
    for (i = 0; ok && i < COMPONENT_COUNT; i++) {
        ok = build_component(w, &s_components[i]) && cJSON_AddRawToObject(components, s_components[i].id, w->text) != NULL;
        if (!ok) {
            ESP_LOGE(TAG, "discovery component %s did not fit or memory ran out", s_components[i].id);
        }
    }
    free(w);
    return ok;
}

/** Copies the owner snapshot for the Home Assistant state document. The power family has no printer. */
void pd_ext_ha_capture(pd_ext_ha_capture_t *out, const pd_settings_t *settings)
{
    (void)settings;
    pwr_control_snapshot(&out->power);
}

/** Adds a number, or null when the value is zero (a power limit that is off). Returns false on allocation failure. */
static bool add_limit(cJSON *object, const char *key, double watts)
{
    return watts > 0.0 ? pd_ha_add_num(object, key, watts) : pd_ha_add_null(object, key);
}

/** Appends the power members and then the config object to the Home Assistant state document. The power family has no printer object. */
bool pd_ext_ha_state_json(cJSON *root, const pd_settings_t *settings, const pd_ext_ha_capture_t *capture,
                          const char *last_event)
{
    cJSON *config; /* Settings the number entities show. */

    (void)last_event;
    if (!pwr_state_add_json(root, &capture->power)) {
        return false;
    }
    config = cJSON_AddObjectToObject(root, "config");
    return config != NULL && pd_ha_add_num(config, "countdown_s", (double)settings->pwr.countdown_s) &&
           add_limit(config, "limit_w", settings->pwr.protect.limit_w) &&
           pd_ha_add_num(config, "limit_s", (double)settings->pwr.protect.limit_s) &&
           add_limit(config, "sustained_w", settings->pwr.protect.sustained_w) &&
           pd_ha_add_num(config, "sustained_min", (double)settings->pwr.protect.sustained_min);
}

/** Kinds of inbound topic. */
typedef enum {
    HA_SWITCH,  /**< ON or OFF. */
    HA_PRESS,   /**< PRESS. */
    HA_NUMBER   /**< A setting number. */
} ha_kind_t;

/** One inbound topic of the power family. */
typedef struct {
    const char *suffix;   /**< Topic suffix after the base topic. */
    ha_kind_t kind;       /**< Payload kind. */
    pwr_cmd_kind_t cmd;   /**< Owner command of a switch or press topic. */
    const char *group;    /**< Settings group of a number: NULL for the pwr section, "protect" for the protect section. */
    const char *key;      /**< Settings key of a number. */
    double min;           /**< Smallest accepted number. */
    double max;           /**< Largest accepted number. */
    bool integer;         /**< True when the number must be a whole number. */
} ha_topic_t;

/** Every inbound topic. This is the stable, finite list of pd_ext_ha_topic(). */
static const ha_topic_t s_topics[] = {
    {"/relay/set", HA_SWITCH, PWR_CMD_RELAY_SET, NULL, NULL, 0, 0, false},
    {"/usb1/set", HA_SWITCH, PWR_CMD_USB1_SET, NULL, NULL, 0, 0, false},
    {"/usb1_follow/set", HA_SWITCH, PWR_CMD_FOLLOW_SET, NULL, NULL, 0, 0, false},
    {"/auto_off/set", HA_SWITCH, PWR_CMD_AUTO_OFF_SET, NULL, NULL, 0, 0, false},
    {"/countdown_s/set", HA_NUMBER, PWR_CMD_RELAY_SET, NULL, "countdown_s", 0, 4294967295.0, true},
    {"/limit_w/set", HA_NUMBER, PWR_CMD_RELAY_SET, "protect", "limit_w", 10, 3000, false},
    {"/sustained_w/set", HA_NUMBER, PWR_CMD_RELAY_SET, "protect", "sustained_w", 10, 3000, false},
    {"/limit_s/set", HA_NUMBER, PWR_CMD_RELAY_SET, "protect", "limit_s", 5, 600, true},
    {"/sustained_min/set", HA_NUMBER, PWR_CMD_RELAY_SET, "protect", "sustained_min", 1, 240, true},
    {"/start_countdown/press", HA_PRESS, PWR_CMD_COUNTDOWN_START, NULL, NULL, 0, 0, false},
    {"/pause_countdown/press", HA_PRESS, PWR_CMD_COUNTDOWN_PAUSE, NULL, NULL, 0, 0, false},
    {"/cancel_countdown/press", HA_PRESS, PWR_CMD_COUNTDOWN_CANCEL, NULL, NULL, 0, 0, false},
    {"/energy_reset/press", HA_PRESS, PWR_CMD_ENERGY_RESET, NULL, NULL, 0, 0, false},
    {"/protect_trip/press", HA_PRESS, PWR_CMD_RELAY_SET, NULL, NULL, 0, 0, false},
    {"/touch_bind_start/press", HA_PRESS, PWR_CMD_TOUCH_BIND_START, NULL, NULL, 0, 0, false},
    {"/touch_unbind/press", HA_PRESS, PWR_CMD_TOUCH_UNBIND, NULL, NULL, 0, 0, false},
};
/** Number of inbound topics. */
#define TOPIC_COUNT (sizeof(s_topics) / sizeof(s_topics[0]))

/**
 * Parses a full decimal number from a payload: optional surrounding spaces, no trailing text, finite. Returns false for
 * anything else. An empty payload is not a number.
 */
static bool parse_number(const char *text, double *out)
{
    char *end = NULL;   /* End of the parsed number. */
    double value;       /* Parsed number. */

    while (*text == ' ' || *text == '\t') {
        text++;
    }
    if (*text == '\0') {
        return false;
    }
    for (end = (char *)text; *end != '\0' && *end != ' ' && *end != '\t' && *end != '\r' && *end != '\n'; end++) {
        if (strchr("0123456789+-.", *end) == NULL) {
            return false; /* No exponent, no hexadecimal, no words such as inf or nan. */
        }
    }
    value = strtod(text, &end);
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') {
        end++;
    }
    if (end == text || *end != '\0' || !isfinite(value)) {
        return false;
    }
    *out = value;
    return true;
}

/** Applies one setting number through the settings store (no flash write) and schedules the debounced flush. */
static void apply_number(const ha_topic_t *t, const char *payload)
{
    char json[160];       /* Patch document. */
    char value[32];       /* Value text. */
    char err[96] = {0};   /* Validation message. */
    uint32_t changed = 0; /* Changed groups. */
    double number = 0;    /* Parsed number. */
    esp_err_t res;        /* Result of the store. */

    if (!parse_number(payload, &number) || number < t->min || number > t->max ||
        (t->integer && number != floor(number))) {
        ESP_LOGW(TAG, "%s ignored: invalid value", t->suffix);
        return;
    } else if (t->integer) {
        /* Full u32 duration values do not fit a signed long on the 32-bit target, so integer fields use unsigned long. */
        snprintf(value, sizeof(value), "%lu", (unsigned long)number);
    } else {
        snprintf(value, sizeof(value), "%.6g", number);
    }
    if (t->group != NULL) {
        snprintf(json, sizeof(json), "{\"pwr\":{\"%s\":{\"%s\":%s}}}", t->group, t->key, value);
    } else {
        snprintf(json, sizeof(json), "{\"pwr\":{\"%s\":%s}}", t->key, value);
    }
    res = pd_settings_apply_json(json, strlen(json), false, &changed, err, sizeof(err));
    if (res != ESP_OK) {
        ESP_LOGW(TAG, "%s rejected: %s", t->suffix, err[0] != '\0' ? err : esp_err_to_name(res));
        return;
    }
    pd_activity();
    if (changed != 0) {
        pd_ha_defer_flush();
    }
}

/** Runs one switch or press topic through the owner. HA has no reply channel: the state topic and the log show the result. */
static void run_owner_command(const ha_topic_t *t, const char *payload)
{
    pwr_result_t res;        /* Owner result. */
    bool on = false;         /* Switch payload. */
    uint32_t seconds = 0;    /* Countdown duration; zero means start or resume without a duration write. */

    if (t->kind == HA_SWITCH) {
        if (pd_ha_text_equals(payload, "ON")) {
            on = true;
        } else if (!pd_ha_text_equals(payload, "OFF")) {
            ESP_LOGW(TAG, "%s ignored: invalid value", t->suffix);
            return;
        }
    } else if (!pd_ha_text_equals(payload, "PRESS")) {
        ESP_LOGW(TAG, "%s ignored: invalid value", t->suffix);
        return;
    }
    pd_activity();
    if (strcmp(t->suffix, "/protect_trip/press") == 0) {
        res = pwr_control_emergency(PWR_SRC_HA);
    } else {
        /* Start is control 1 only: the HA button does not resend the configured duration. Pause is the stock control 3. */
        res = pwr_control_command(t->cmd, PWR_SRC_HA, on, seconds, false);
    }
    if (res.status != 200u && res.status != 202u) {
        ESP_LOGW(TAG, "%s refused (%u): %s", t->suffix, (unsigned)res.status, pwr_result_text(res));
    }
    if (t->cmd == PWR_CMD_FOLLOW_SET || t->cmd == PWR_CMD_AUTO_OFF_SET) {
        /* The owner commits the switch to RAM only, also when it applies the event after a timed-out wait, so the
         * debounced flush writes the record. A flush with nothing changed writes nothing. */
        pd_ha_defer_flush();
    }
}

bool pd_ext_ha_command(const char *suffix, const char *payload, size_t len)
{
    size_t i; /* Topic index. */

    (void)len;
    for (i = 0; i < TOPIC_COUNT; i++) {
        if (strcmp(suffix, s_topics[i].suffix) != 0) {
            continue;
        }
        if (s_topics[i].kind == HA_NUMBER) {
            apply_number(&s_topics[i], payload);
        } else {
            run_owner_command(&s_topics[i], payload);
        }
        return true;
    }
    return false;
}

bool pd_ext_ha_input(const char *suffix, const char *payload, size_t len, bool retained)
{
    (void)suffix;
    (void)payload;
    (void)len;
    (void)retained;
    return false; /* No input topics: retained control messages reach the core rejection. */
}

void pd_ext_ha_up(bool up)
{
    (void)up; /* The core broker availability is authoritative. */
}

void pd_ext_ha_availability(bool force)
{
    (void)force; /* No extension availability topic: per-entity availability comes from the state topic. */
}

void pd_ext_ha_reset(void)
{
}

const char *pd_ext_ha_topic(size_t index)
{
    if (index >= TOPIC_COUNT) {
        return NULL; /* The list is finite, and nothing follows the restart topic. */
    }
    return s_topics[index].suffix;
}

void pd_ext_ha_discovery_before(void)
{
    /* The power family publishes one device document and needs no migration. */
}

bool pd_ext_ha_discovery_after(bool published)
{
    (void)published; /* The power family publishes one device document and needs no migration. */
    return true;
}
