/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for products/breath/main/breath_ha.c.
 *
 * Contract under test: contract.md section 9. The discovery components are exactly the 35 rows of the entity table,
 * and the device discovery document of the core adds the restart button and the device block. Every command template
 * parses back through breath_change_stock_ha into the member it names. The retired per-entity topics migrate once. The
 * state document carries the stock flat keys plus the nested heater object and the printer object, and every
 * configuration value comes from the settings record while every runtime value comes from the applied snapshot. The
 * command adapter rejects a false filter reset before any write and defers a flush only for an accepted setting.
 *
 * Defect it detects: a missing, duplicated, or re-keyed discovery component, a component that keeps a per-entity
 * availability topic or device block, a migration that repeats, is never recorded, or reports a failed publish as
 * complete, a false reset that still enables the heater, a command template that does not parse, a flat printer
 * field that ignores the settings, a heater object that reads the live owner snapshot instead of the captured one,
 * a state number with more than 0.1 precision, a flush for a refused command, or a printer-bind flag that disagrees
 * with breath_printer_bound or reports a binding that the Bambu client cannot connect (a serial without an IP).
 *
 * Why no stronger test covers it: the entity table and the command templates are static data in breath_ha.c. This
 * suite reads the shipped raw publish payloads and walks the shipped table; a device run cannot show the discovery
 * document set or the exact command payload.
 */
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_err.h"

#include "pd.h"
#include "pd_ext.h"

#include "breath_change.h"
#include "breath_control.h"
#include "breath_native_json.h"
#include "breath_store.h"

#include "test_hooks.h"

#include "test.h"

/** Mac prefix that the stub MAC produces. */
#define MAC "A1B2C3D4E5F6"
/** Unique-id prefix that the stub MAC produces. */
#define PREFIX "panda_breath_" MAC

/** One expected discovery entity. The display name is product copy, so it is not a contract here. */
typedef struct {
    const char *key;       /**< Discovery key. */
    const char *component; /**< HA component. */
    bool state;            /**< Has a state topic. */
    bool command;          /**< Has a command topic. */
} expected_entity_t;

/** The 35 discovery components of the heater family, in table order. */
static const expected_entity_t k_expected[] = {
    {"chamber_temp", "sensor", true, false},
    {"work_on", "switch", true, true},
    {"mode", "select", true, true},
    {"filament_drying_mode", "select", true, true},
    {"target_temp", "number", true, true},
    {"filter_temp", "number", true, true},
    {"heater_temp", "number", true, true},
    {"custom_temp", "number", true, true},
    {"custom_timer", "number", true, true},
    {"drying_remaining_min", "sensor", true, false},
    {"drying_running", "switch", true, true},
    {"printer_sn", "sensor", true, false},
    {"printer_bind", "sensor", true, false},
    {"printer_ip", "sensor", true, false},
    {"printer_name", "sensor", true, false},
    {"element_temp", "sensor", true, false},
    {"effective_target", "sensor", true, false},
    {"operating_state", "sensor", true, false},
    {"inhibit_reason", "sensor", true, false},
    {"active_material", "sensor", true, false},
    {"material_class", "sensor", true, false},
    {"filter_used", "sensor", true, false},
    {"filter_left", "sensor", true, false},
    {"purge_left", "sensor", true, false},
    {"latest_fault", "sensor", true, false},
    {"heater_active", "binary_sensor", true, false},
    {"blower_active", "binary_sensor", true, false},
    {"filter_due", "binary_sensor", true, false},
    {"heater_fault", "binary_sensor", true, false},
    {"printer_link_problem", "binary_sensor", true, false},
    {"sensor_problem", "binary_sensor", true, false},
    {"persist_problem", "binary_sensor", true, false},
    {"filter_life", "number", true, true},
    {"purge_duration", "number", true, true},
    {"filter_reset", "button", false, true},
};

/** Number of expected entities. */
#define EXPECTED_COUNT (sizeof(k_expected) / sizeof(k_expected[0]))

/** Returns the parsed payload of one discovery entity, or NULL. */
static cJSON *config_at(size_t index)
{
    const char *payload = test_publish_payload(index); /* Raw payload. */

    return cJSON_Parse(payload);
}

/** Returns the config object of one expected key, or NULL. */
static cJSON *config_of(const char *key)
{
    for (size_t i = 0; i < EXPECTED_COUNT; i++) {
        if (strcmp(k_expected[i].key, key) == 0) {
            return config_at(i);
        }
    }
    return NULL;
}

/** Returns the string member, or NULL. */
static const char *str_member(const cJSON *obj, const char *name)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, name); /* Member. */

    return cJSON_IsString(item) ? item->valuestring : NULL;
}

/** Renders one command template with a value. */
static const char *render(const char *tpl, const char *value)
{
    static char out[256];                /* Rendered command. */
    const char *int_marker = "{{ value |int }}"; /* Integer placeholder. */
    const char *str_marker = "{{ value }}";      /* String placeholder. */
    const char *found;                   /* Placeholder position. */
    const char *close;                   /* Placeholder end. */
    size_t before;                       /* Text before the placeholder. */
    size_t after;                        /* Text after the placeholder. */

    found = strstr(tpl, int_marker);
    if (found == NULL) {
        found = strstr(tpl, str_marker);
    }
    if (found == NULL) {
        snprintf(out, sizeof(out), "%s", tpl);
        return out;
    }
    before = (size_t)(found - tpl);
    close = strstr(found, "}}");
    after = close != NULL ? (size_t)(close - tpl) + 2 : strlen(tpl);
    snprintf(out, sizeof(out), "%.*s%s%s", (int)before, tpl, value, tpl + after);
    return out;
}

/** Parses one rendered command as a Home Assistant command. */
static bool parse_command(const char *text, breath_change_t *out)
{
    cJSON *root = cJSON_Parse(text); /* Command. */
    char err[96] = "";              /* Reason. */
    bool ok;                        /* Result. */

    if (root == NULL) {
        return false;
    }
    ok = breath_change_stock_ha(root, out, err, sizeof(err));
    cJSON_Delete(root);
    return ok;
}

/*
 * Contract: the heater family contributes exactly the 35 table rows as components, each under its key with its
 * platform and the core unique id, and carrying no per-entity availability topic and no device block. The display
 * name is product copy, so this test does not pin it. Defect: a missing, duplicated, re-keyed, or wrongly addressed
 * component, or a component that keeps the per-entity discovery members that the device document now supplies. Why no
 * stronger test: the table is static data in the production file, and this test reads the shipped component object.
 */
static void test_discovery_set(void)
{
    cJSON *components = cJSON_CreateObject(); /* Component map. */

    CHECK(components != NULL);
    CHECK(pd_ext_ha_components(components, NULL, false));
    CHECK(cJSON_GetArraySize(components) == (int)EXPECTED_COUNT);
    for (size_t i = 0; i < EXPECTED_COUNT; i++) {
        char uid[80];                                        /* Expected unique id. */
        const cJSON *node = cJSON_GetObjectItemCaseSensitive(components, k_expected[i].key); /* Component. */

        snprintf(uid, sizeof(uid), "%s_%s", PREFIX, k_expected[i].key);
        CHECK(cJSON_IsObject(node));
        if (!cJSON_IsObject(node)) {
            continue;
        }
        CHECK(strcmp(str_member(node, "platform"), k_expected[i].component) == 0);
        CHECK(strcmp(str_member(node, "unique_id"), uid) == 0);
        CHECK(cJSON_GetObjectItemCaseSensitive(node, "device") == NULL);
        CHECK(cJSON_GetObjectItemCaseSensitive(node, "availability_topic") == NULL);
        CHECK((str_member(node, "state_topic") != NULL) == k_expected[i].state);
        CHECK((str_member(node, "command_topic") != NULL) == k_expected[i].command);
        if (k_expected[i].state) {
            const char *state = str_member(node, "state_topic"); /* State topic. */

            CHECK(state != NULL && strcmp(state, "panda_breath/a1b2c3d4e5f6/state") == 0);
        }
        if (k_expected[i].command) {
            const char *command = str_member(node, "command_topic"); /* Command topic. */

            /* Every table row writes the heater state: none of them may point at the core restart topic. */
            CHECK(command != NULL && strcmp(command, "panda_breath/a1b2c3d4e5f6/command") == 0);
        }
    }
    /* The single call adds every entity; the core adds the restart button itself. */
    CHECK(cJSON_GetArraySize(components) == (int)EXPECTED_COUNT);
    CHECK(cJSON_GetObjectItemCaseSensitive(components, "restart") == NULL);
    cJSON_Delete(components);
}

/** One retired per-entity discovery topic of the earlier firmware. */
typedef struct {
    const char *component; /**< HA component. */
    const char *key;       /**< Entity key. */
} retired_topic_t;

/** The 36 retired topics: the 35 table rows plus the core restart button, as the earlier firmware published them. */
static const retired_topic_t k_retired[] = {
    {"sensor", "chamber_temp"},          {"switch", "work_on"},           {"select", "mode"},
    {"select", "filament_drying_mode"},  {"number", "target_temp"},       {"number", "filter_temp"},
    {"number", "heater_temp"},           {"number", "custom_temp"},       {"number", "custom_timer"},
    {"sensor", "drying_remaining_min"},  {"switch", "drying_running"},    {"sensor", "printer_sn"},
    {"sensor", "printer_bind"},          {"sensor", "printer_ip"},        {"sensor", "printer_name"},
    {"sensor", "element_temp"},          {"sensor", "effective_target"},  {"sensor", "operating_state"},
    {"sensor", "inhibit_reason"},        {"sensor", "active_material"},   {"sensor", "material_class"},
    {"sensor", "filter_used"},           {"sensor", "filter_left"},       {"sensor", "purge_left"},
    {"sensor", "latest_fault"},          {"binary_sensor", "heater_active"}, {"binary_sensor", "blower_active"},
    {"binary_sensor", "filter_due"},     {"binary_sensor", "heater_fault"}, {"binary_sensor", "printer_link_problem"},
    {"binary_sensor", "sensor_problem"}, {"binary_sensor", "persist_problem"}, {"number", "filter_life"},
    {"number", "purge_duration"},        {"button", "filter_reset"},      {"button", "restart"},
};

/** Number of retired topics. */
#define RETIRED_COUNT (sizeof(k_retired) / sizeof(k_retired[0]))

/** Writes one retired discovery topic. */
static void retired_topic(char *out, size_t len, const retired_topic_t *entry)
{
    snprintf(out, len, "homeassistant/%s/%s/%s/config", entry->component, PREFIX, entry->key);
}

/**
 * Returns the index of the only captured publish of topic in [from, to), or -1 when there is none or more than one.
 */
static int single_topic(const char *topic, size_t from, size_t to)
{
    int found = -1; /* Index of the only match. */

    for (size_t i = from; i < to; i++) {
        if (strcmp(test_publish_topic(i), topic) == 0) {
            if (found >= 0) {
                return -1; /* A duplicated topic leaves an old entity ambiguous. */
            }
            found = (int)i;
        }
    }
    return found;
}

/*
 * Contract: the migration runs once. The first phase publishes a non-retained marker to each of the 36 retired
 * topics, the second phase publishes an empty retained payload to all of them and records the flag. A recorded flag
 * publishes nothing, and a failed publish leaves the flag clear so the next connection repeats the migration.
 * Defect: a migration that runs on every connection, one that skips, duplicates, or mis-addresses a retired topic so
 * Home Assistant keeps an old entity after the device document, or one that records success after a failed publish.
 * Why no stronger test: the real broker and Home Assistant are not available on the host.
 */
static void test_discovery_migration(void)
{
    test_reset();
    test_reset_migration();
    pd_ext_ha_discovery_before();
    CHECK(test_publish_count() == RETIRED_COUNT);
    /* Each retired topic appears exactly once, so the published set is exactly the retired contract. */
    for (size_t i = 0; i < RETIRED_COUNT; i++) {
        char topic[128]; /* Retired topic. */
        int index;       /* Only publish of that topic. */

        retired_topic(topic, sizeof(topic), &k_retired[i]);
        index = single_topic(topic, 0u, test_publish_count());
        CHECK(index >= 0);
        if (index >= 0) {
            CHECK(strcmp(test_publish_payload((size_t)index), "{\"migrate_discovery\":true}") == 0);
            CHECK(test_publish_qos((size_t)index) == 1 && test_publish_retain((size_t)index) == 0);
        }
    }

    CHECK(pd_ext_ha_discovery_after(true));
    CHECK(test_publish_count() == 2u * RETIRED_COUNT);
    /* The removal phase clears the same 36 topics exactly once, each as an empty retained payload. */
    for (size_t i = 0; i < RETIRED_COUNT; i++) {
        char topic[128]; /* Retired topic. */
        int index;       /* Only removal of that topic. */

        retired_topic(topic, sizeof(topic), &k_retired[i]);
        index = single_topic(topic, RETIRED_COUNT, test_publish_count());
        CHECK(index >= 0);
        if (index >= 0) {
            CHECK(strcmp(test_publish_payload((size_t)index), "") == 0);
            CHECK(test_publish_qos((size_t)index) == 1 && test_publish_retain((size_t)index) == 1);
        }
    }
    CHECK(breath_store_ha_migrated());

    /* A recorded migration publishes nothing. */
    test_reset();
    pd_ext_ha_discovery_before();
    CHECK(pd_ext_ha_discovery_after(true));
    CHECK(test_publish_count() == 0u);

    /* A failed marker keeps the flag clear and leaves every old topic in place for the next connection. */
    test_reset();
    test_reset_migration();
    test_fail_publish_at(3);
    pd_ext_ha_discovery_before();
    CHECK(test_publish_count() == RETIRED_COUNT);
    CHECK(!pd_ext_ha_discovery_after(true));
    CHECK(test_publish_count() == RETIRED_COUNT);
    CHECK(!breath_store_ha_migrated());

    /* A failed removal reports the migration incomplete, so the core repeats the attempt, and the repeat completes it. */
    test_reset();
    test_reset_migration();
    test_fail_publish_at(40);
    pd_ext_ha_discovery_before();
    CHECK(!pd_ext_ha_discovery_after(true));
    CHECK(test_publish_count() == 2u * RETIRED_COUNT);
    CHECK(!breath_store_ha_migrated());
    test_reset();
    test_fail_publish_at(-1);
    pd_ext_ha_discovery_before();
    CHECK(pd_ext_ha_discovery_after(true));
    CHECK(test_publish_count() == 2u * RETIRED_COUNT);
    CHECK(breath_store_ha_migrated());
}

/* Contract: every command template, rendered with a representative value, parses back into the member that its
 * entity names. Defect: a template with a wrong key, a malformed JSON body, or a value that the parser refuses. Why
 * no stronger test: the templates are static data in the production table, and this test reads them from the shipped
 * discovery payloads. */
static void test_command_templates(void)
{
    static const struct {
        const char *key;
        const char *value;
        int field; /* 1 enable, 2 mode, 3 preset, 4 running, 5 target, 6 filter, 7 heat, 8 custom c, 9 custom h,
                    * 10 life, 11 purge, 12 reset. */
    } cases[] = {
        {"work_on", "ON", 1},
        {"mode", "power on", 2},
        {"filament_drying_mode", "petg", 3},
        {"target_temp", "45", 5},
        {"filter_temp", "31", 6},
        {"heater_temp", "72", 7},
        {"custom_temp", "44", 8},
        {"custom_timer", "7", 9},
        {"drying_running", "ON", 4},
        {"filter_life", "250", 10},
        {"purge_duration", "120", 11},
        {"filter_reset", "", 12},
    };

    cJSON *components = cJSON_CreateObject(); /* Component map. */

    test_reset();
    CHECK(components != NULL);
    CHECK(pd_ext_ha_components(components, NULL, false));
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        cJSON *cfg = cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(components, cases[i].key), 1); /* Copy. */
        const char *tpl;                       /* Template or button payload. */
        breath_change_t c;                     /* Parsed change. */
        bool ok;                               /* Parse result. */

        CHECK(cfg != NULL);
        if (cfg == NULL) {
            continue;
        }
        tpl = str_member(cfg, "command_template");
        if (tpl == NULL) {
            tpl = str_member(cfg, "payload_press");
        }
        CHECK(tpl != NULL);
        if (tpl == NULL) {
            cJSON_Delete(cfg);
            continue;
        }
        ok = parse_command(cases[i].value[0] != '\0' ? render(tpl, cases[i].value) : tpl, &c);
        CHECK(ok);
        if (!ok) {
            cJSON_Delete(cfg);
            continue;
        }
        switch (cases[i].field) {
        case 1:
            CHECK(c.have_enable && c.enable);
            break;
        case 2:
            CHECK(c.have_mode && c.mode == BREATH_MODE_ON);
            break;
        case 3:
            CHECK(c.have_preset && c.preset == BREATH_DRY_PETG);
            break;
        case 4:
            CHECK(c.have_running && c.running);
            break;
        case 5:
            CHECK(c.have_target && c.target_c == 45);
            break;
        case 6:
            CHECK(c.have_filter_trig && c.filter_trig_c == 31);
            break;
        case 7:
            CHECK(c.have_heat_trig && c.heat_trig_c == 72);
            break;
        case 8:
            CHECK(c.have_custom_c && c.custom_c == 44);
            break;
        case 9:
            CHECK(c.have_custom_h && c.custom_h == 7);
            break;
        case 10:
            CHECK(c.have_filter_life && c.filter_life_h == 250);
            break;
        case 11:
            CHECK(c.have_purge && c.purge_s == 120);
            break;
        case 12:
            CHECK(c.filter_reset);
            break;
        default:
            CHECK(false);
            break;
        }
        cJSON_Delete(cfg);
    }
    cJSON_Delete(components);
}

/** Fills the settings and the applied snapshot of the state tests. */
static void base_state(pd_settings_t *settings, breath_snapshot_t *snapshot)
{
    memset(settings, 0, sizeof(*settings));
    settings->printer.source = PD_SRC_BAMBU;
    snprintf(settings->printer.pr_serial, sizeof(settings->printer.pr_serial), "01P00A3B1234567");
    snprintf(settings->printer.pr_ip, sizeof(settings->printer.pr_ip), "192.168.1.42");
    snprintf(settings->printer.pr_code, sizeof(settings->printer.pr_code), "12345678");
    snprintf(settings->printer.pr_name, sizeof(settings->printer.pr_name), "X1C");
    settings->heater.target_c = 55;
    settings->heater.filter_trig_c = 30;
    settings->heater.heat_trig_c = 70;
    settings->heater.dry.preset = BREATH_DRY_PLA;
    settings->heater.dry.custom_c = 50;
    settings->heater.dry.custom_h = 12;
    settings->heater.purge_s = 300;
    settings->heater.filter_life_h = 300;

    memset(snapshot, 0, sizeof(*snapshot));
    snapshot->mode = BREATH_MODE_AUTO;
    snapshot->selected = BREATH_MODE_AUTO;
    snapshot->enabled = true;
    snapshot->op = BREATH_OP_HEATING;
    snapshot->reason = BREATH_REASON_RISING;
    snapshot->target.valid = true;
    snapshot->target.eff_c = 45;
    snapshot->target.src = BREATH_TARGET_SHARED;
    snapshot->chamber.valid = true;
    snapshot->chamber.c = 38.4;
    snapshot->element.valid = true;
    snapshot->element.c = 71.9;
    snapshot->dry.running = true;
    snapshot->dry.have_left = true;
    snapshot->dry.left_s = 600;
    snapshot->filter.used_valid = true;
    snapshot->filter.used_h = 12.5f;
    snapshot->filter.left_valid = true;
    snapshot->filter.left_h = 287.5f;
    snapshot->filter.due = false;
    snapshot->filter.persist_ok = true;
    snapshot->fault.latched = false;
    snapshot->fault.code = BREATH_FAULT_CODE_NONE;
}

/* Contract: the state document carries the stock flat keys from settings and snapshot, and its heater object
 * (products/breath/API.md) holds the values of the snapshot that the core captured for this document. Defect: a flat
 * value from the wrong source, a printer field that ignores the binding, or a heater object built from the live
 * owner snapshot (breath_control_snapshot) instead of the capture. The live snapshot differs from the capture in
 * every asserted heater field. Why no stronger test: no other suite builds the HA state document. */
static void test_state_document(void)
{
    pd_settings_t settings;       /* Settings. */
    breath_snapshot_t snapshot;   /* Applied state. */
    pd_ext_ha_capture_t capture;  /* Capture. */
    breath_snapshot_t live;       /* Live owner state, newer than the capture. */
    cJSON *root;                  /* State document. */
    cJSON *heater;                /* State heater object. */
    cJSON *node;                  /* Nested heater member. */

    base_state(&settings, &snapshot);
    live = snapshot;
    live.mode = BREATH_MODE_OFF;
    live.op = BREATH_OP_OFF;
    live.target.eff_c = 30;
    live.dry.left_s = 100;
    live.heater_on = true;
    test_set_snapshot(&live);
    memset(&capture, 0, sizeof(capture));
    capture.snapshot = snapshot;
    root = cJSON_CreateObject();
    CHECK(root != NULL);
    CHECK(pd_ext_ha_state_json(root, &settings, &capture, ""));
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "work_on")));
    CHECK(strcmp(str_member(root, "printer_sn"), "01P00A3B1234567") == 0);
    CHECK(cJSON_GetObjectItemCaseSensitive(root, "printer_bind")->valuedouble == 1);
    CHECK(strcmp(str_member(root, "printer_ip"), "192.168.1.42") == 0);
    CHECK(strcmp(str_member(root, "printer_name"), "X1C") == 0);
    CHECK(cJSON_GetObjectItemCaseSensitive(root, "target_temp")->valuedouble == 55);
    CHECK(cJSON_GetObjectItemCaseSensitive(root, "filter_temp")->valuedouble == 30);
    CHECK(cJSON_GetObjectItemCaseSensitive(root, "heater_temp")->valuedouble == 70);
    CHECK(cJSON_GetObjectItemCaseSensitive(root, "filter_life_h")->valuedouble == 300);
    CHECK(cJSON_GetObjectItemCaseSensitive(root, "purge_s")->valuedouble == 300);
    CHECK(cJSON_GetObjectItemCaseSensitive(root, "chamber_temp")->valuedouble == 38.4);

    heater = cJSON_GetObjectItemCaseSensitive(root, "heater");
    CHECK(cJSON_IsObject(heater));
    if (cJSON_IsObject(heater)) {
        CHECK(strcmp(str_member(heater, "mode"), "auto") == 0);
        CHECK(strcmp(str_member(heater, "op"), "heating") == 0);
        CHECK(strcmp(str_member(heater, "reason"), "rising") == 0);
        CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(heater, "heater_on")));
        node = cJSON_GetObjectItemCaseSensitive(heater, "target");
        CHECK(cJSON_GetObjectItemCaseSensitive(node, "eff_c")->valuedouble == 45);
        CHECK(cJSON_GetObjectItemCaseSensitive(node, "shared_c")->valuedouble == 55);
        node = cJSON_GetObjectItemCaseSensitive(heater, "dry");
        CHECK(cJSON_GetObjectItemCaseSensitive(node, "left_s")->valuedouble == 600);
    }
    cJSON_Delete(root);

    /* A serial without an IP does not connect the Bambu client, so it is not a binding. */
    settings.printer.pr_ip[0] = '\0';
    root = cJSON_CreateObject();
    CHECK(root != NULL);
    CHECK(pd_ext_ha_state_json(root, &settings, &capture, ""));
    CHECK(cJSON_GetObjectItemCaseSensitive(root, "printer_bind")->valuedouble == 0);
    cJSON_Delete(root);

    settings.printer.source = PD_SRC_NONE;
    settings.printer.pr_serial[0] = '\0';
    root = cJSON_CreateObject();
    CHECK(root != NULL);
    CHECK(pd_ext_ha_state_json(root, &settings, &capture, ""));
    CHECK(cJSON_GetObjectItemCaseSensitive(root, "printer_bind")->valuedouble == 0);
    CHECK(strcmp(str_member(root, "printer_sn"), "") == 0);
    cJSON_Delete(root);
}

/* Contract: the HA state document sends the heater temperatures, the filter hours, and the printer temperatures
 * rounded to 0.1. Defect: a raw ADC estimate or a float widened to double reaches Home Assistant, for example
 * 0.3338888883590698 h. Why no stronger test: the other state tests use values that are exact in binary (12.5, 38.4
 * as a double), so they cannot see a missing rounding. */
static void test_state_precision(void)
{
    pd_settings_t settings;       /* Settings. */
    breath_snapshot_t snapshot;   /* Applied state. */
    pd_ext_ha_capture_t capture;  /* Capture. */
    cJSON *root;                  /* State document. */
    cJSON *node;                  /* Nested member. */

    base_state(&settings, &snapshot);
    snapshot.chamber.calibrated_valid = true;
    snapshot.chamber.c = 38.46;
    snapshot.chamber.raw_valid = true;
    snapshot.chamber.raw_c = 39.0349;
    snapshot.element.calibrated_valid = true;
    snapshot.element.c = 71.94;
    snapshot.filter.used_h = 0.33388889f;
    snapshot.filter.left_h = 299.66611f;
    test_set_snapshot(&snapshot);
    memset(&capture, 0, sizeof(capture));
    capture.snapshot = snapshot;
    capture.printer.nozzle = 220.4f;
    capture.printer.nozzle_target = 220.0f;
    capture.printer.bed = 59.96f;
    capture.printer.bed_target = NAN;
    capture.printer.chamber_valid = true;
    capture.printer.chamber_c = 35.04f;
    root = cJSON_CreateObject();
    CHECK(root != NULL);
    CHECK(pd_ext_ha_state_json(root, &settings, &capture, ""));
    CHECK(cJSON_GetObjectItemCaseSensitive(root, "chamber_temp")->valuedouble == 38.5);
    node = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(root, "heater"), "chamber");
    CHECK(cJSON_GetObjectItemCaseSensitive(node, "c")->valuedouble == 38.5);
    CHECK(cJSON_GetObjectItemCaseSensitive(node, "raw_c")->valuedouble == 39.0);
    node = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(root, "heater"), "element");
    CHECK(cJSON_GetObjectItemCaseSensitive(node, "c")->valuedouble == 71.9);
    node = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(root, "heater"), "filter");
    CHECK(cJSON_GetObjectItemCaseSensitive(node, "used_h")->valuedouble == 0.3);
    CHECK(cJSON_GetObjectItemCaseSensitive(node, "left_h")->valuedouble == 299.7);
    node = cJSON_GetObjectItemCaseSensitive(root, "printer");
    CHECK(cJSON_GetObjectItemCaseSensitive(node, "nozzle")->valuedouble == 220.4);
    CHECK(cJSON_GetObjectItemCaseSensitive(node, "nozzle_target")->valuedouble == 220.0);
    CHECK(cJSON_GetObjectItemCaseSensitive(node, "bed")->valuedouble == 60.0);
    CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(node, "bed_target")));
    CHECK(cJSON_GetObjectItemCaseSensitive(node, "chamber")->valuedouble == 35.0);
    cJSON_Delete(root);
}

/* Contract: the printer object of the HA state document is the printer snapshot of the captured owner pass, and not
 * a second live read. Defect: an empty placeholder instead of the shared printer snapshot, or a live printer read
 * that describes a different moment than the snapshot beside it. The live printer differs from the capture in every
 * asserted field. Why no stronger test: no other suite builds the HA state document. */
static void test_printer_object(void)
{
    pd_settings_t settings;       /* Settings. */
    breath_snapshot_t snapshot;   /* Applied state. */
    pd_ext_ha_capture_t capture;  /* Capture. */
    pd_printer_snapshot_t printer; /* Printer snapshot of the captured pass. */
    pd_printer_snapshot_t live;   /* Printer snapshot of a later pass. */
    pd_relay_status_t relay;      /* Sharing status. */
    cJSON *root;                  /* State document. */
    cJSON *node;                  /* Printer object. */

    base_state(&settings, &snapshot);
    memset(&printer, 0, sizeof(printer));
    printer.link = PD_LINK_STALE;
    printer.phase = PD_PHASE_IDLE;
    printer.progress = 5;
    printer.remaining_min = 1;
    memset(&live, 0, sizeof(live));
    live.link = PD_LINK_LIVE;
    live.phase = PD_PHASE_PRINTING;
    live.progress = 42;
    live.remaining_min = 63;
    memset(&relay, 0, sizeof(relay));
    test_set_snapshot(&snapshot);
    test_set_printer(&live);
    test_set_relay(&relay);
    memset(&capture, 0, sizeof(capture));
    capture.snapshot = snapshot;
    capture.printer = printer;
    capture.relay = relay;
    root = cJSON_CreateObject();
    CHECK(root != NULL);
    CHECK(pd_ext_ha_state_json(root, &settings, &capture, ""));
    node = cJSON_GetObjectItemCaseSensitive(root, "printer");
    CHECK(cJSON_IsObject(node));
    CHECK(strcmp(str_member(node, "link"), "stale") == 0);
    CHECK(strcmp(str_member(node, "phase"), "idle") == 0);
    CHECK(cJSON_GetObjectItemCaseSensitive(node, "progress")->valuedouble == 5);
    CHECK(cJSON_GetObjectItemCaseSensitive(node, "remaining_min")->valuedouble == 1);
    cJSON_Delete(root);
}

/* Contract: /command parses through one write path with persist false, defers a flash flush only for an accepted
 * settings member, and changes nothing for a frame that production refuses. Defect: a command applied with a flash
 * write on every MQTT frame, a flush scheduled for a combination that the production request builder rejects, or an
 * invalid mode applied as Auto. Why no stronger test: the adapter is the only HA command entry, and this test grounds
 * the refused combination in the production request builder; the owner fake returns the controller result that each
 * case sets. */
static void test_command_adapter(void)
{
    breath_change_t change; /* Recorded change. */
    bool persist = true;    /* Persist flag. */
    const char *frame;      /* Frame. */

    /* A settings member is applied with persist false and schedules exactly one flash write. */
    test_reset();
    frame = "{\"target_temp\":45}";
    CHECK(pd_ext_ha_command("/command", frame, strlen(frame)));
    CHECK(test_last_change(&change, &persist));
    CHECK(change.have_target && change.target_c == 45);
    CHECK(!change.filter_reset);
    CHECK(!persist);
    CHECK(test_defer_flush_count() == 1u);

    /* A runtime member changes no setting, so it schedules no flash write. */
    test_reset();
    frame = "{\"work_on\":\"OFF\"}";
    CHECK(pd_ext_ha_command("/command", frame, strlen(frame)));
    CHECK(test_last_change(&change, &persist));
    CHECK(change.have_enable && !change.enable);
    CHECK(test_defer_flush_count() == 0u);

    /* A controller refusal of a settings change changed nothing, so it must not schedule a flash write. The frame
     * combines a filter reset with a settings member, which the production request builder refuses before the owner
     * sees it. */
    test_reset();
    frame = "{\"target_temp\":45,\"filter_reset\":true}";
    {
        breath_change_t rejected;         /* Production parse of the refused frame. */
        breath_snapshot_t snapshot = {0}; /* No applied state. */
        breath_request_t requests[3];     /* Request list of the refused frame. */
        size_t count = 99;                /* Requests built. */
        char reason[96] = "";             /* Refusal text. */

        CHECK(parse_command(frame, &rejected));
        CHECK(rejected.have_target && rejected.filter_reset);
        CHECK(!breath_change_requests(&rejected, &snapshot, requests, &count, reason, sizeof(reason)));
        CHECK(count == 0);
    }
    test_set_change_result(breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT));
    CHECK(pd_ext_ha_command("/command", frame, strlen(frame)));
    CHECK(test_last_change(&change, &persist));
    CHECK(change.have_target && change.filter_reset);
    CHECK(!persist);
    CHECK(test_defer_flush_count() == 0u);

    /* Invalid members reject the whole frame, even after a valid setting or before a runtime action. */
    static const char *const invalid[] = {
        "{\"mode\":\"turbo\"}",
        "{\"filter_reset\":false}",
        "{\"filter_reset\":false,\"work_on\":true}",
        "{\"target_temp\":45,\"filter_reset\":false}",
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        test_reset();
        frame = invalid[i];
        CHECK(pd_ext_ha_command("/command", frame, strlen(frame)));
        CHECK(!test_last_change(&change, &persist));
        CHECK(test_defer_flush_count() == 0u);
    }

    /* An owner refusal of an accepted settings change changed nothing, so it must not schedule a flash write. */
    test_reset();
    frame = "{\"target_temp\":45}";
    test_set_change_result(breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_SETTINGS_BUSY));
    CHECK(pd_ext_ha_command("/command", frame, strlen(frame)));
    CHECK(test_last_change(&change, &persist));
    CHECK(change.have_target);
    CHECK(test_defer_flush_count() == 0u);

    /* An accepted settings command schedules exactly one flush. */
    test_reset();
    frame = "{\"filter_temp\":31}";
    CHECK(pd_ext_ha_command("/command", frame, strlen(frame)));
    CHECK(test_last_change(&change, &persist));
    CHECK(change.have_filter_trig && change.filter_trig_c == 31);
    CHECK(test_defer_flush_count() == 1u);

    CHECK(!pd_ext_ha_command("/state", frame, strlen(frame)));
}

/* Contract: the extension subscribes to the command topic only. Defect: a missing command topic or a fabricated
 * one. Why no stronger test: the core topic table is the only reader. */
static void test_topics(void)
{
    CHECK(pd_ext_ha_topic(0) != NULL);
    CHECK(strcmp(pd_ext_ha_topic(0), "/command") == 0);
    CHECK(pd_ext_ha_topic(1) == NULL);
}

int main(void)
{
    RUN(test_discovery_set);
    RUN(test_discovery_migration);
    RUN(test_command_templates);
    RUN(test_state_document);
    RUN(test_state_precision);
    RUN(test_printer_object);
    RUN(test_command_adapter);
    RUN(test_topics);
    REPORT();
}
