/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for products/breath/main/breath_legacy.c.
 *
 * Contract under test: system contract 6.2 and 6.4, and the stock wire evidence in docs/hardware-breath.md. The
 * suite loads minimal V1.0.4 fixtures and checks the generated stock settings and status documents, the unsupported
 * reply envelope, and the frozen member types against the canonical settings model.
 *
 * Defect it detects: a generated snapshot with the wrong key, type, or polarity, a member value that does not match
 * the canonical settings record, or an unsupported reply that claims success.
 *
 * Why no stronger test covers it: the renderer is pure; the WebSocket framing, legacy socket table, and live push
 * rate are adapter behavior of the shared web server. Fixtures are minimal extracts, never the stock image. The
 * inbound parser is covered by the breath_change suite.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "breath_legacy.h"
#include "breath_settings.h"

static int g_checks, g_fail;
static const char *g_fixtures;

#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RUN(fn) do { int _before = g_fail; fn(); printf("%s %s\n", g_fail == _before ? "ok  " : "FAIL", #fn); } while (0)
#define REPORT() do { printf("%d checks, %d failed\n", g_checks, g_fail); return g_fail ? 1 : 0; } while (0)

/** Loads one fixture relative to the fixture directory. */
static cJSON *load(const char *name)
{
    char path[512]; /* Fixture path. */
    FILE *file;     /* Open file. */
    long length;    /* File length. */
    char *text;     /* File contents. */
    cJSON *root;    /* Parsed value. */

    snprintf(path, sizeof(path), "%s/%s", g_fixtures, name);
    file = fopen(path, "rb");
    CHECK(file != NULL);
    if (file == NULL) {
        return NULL;
    }
    fseek(file, 0, SEEK_END);
    length = ftell(file);
    fseek(file, 0, SEEK_SET);
    text = calloc(1, (size_t)length + 1);
    CHECK(text != NULL);
    if (text != NULL) {
        CHECK(fread(text, 1, (size_t)length, file) == (size_t)length);
    }
    fclose(file);
    root = text != NULL ? cJSON_Parse(text) : NULL;
    free(text);
    CHECK(root != NULL);
    return root;
}

/** Parses one inline legacy frame. */
static cJSON *parse(const char *text)
{
    cJSON *root = cJSON_Parse(text); /* Parsed frame. */

    CHECK(root != NULL);
    return root;
}

/** Returns the nested object member, or NULL. */
static const cJSON *member(const cJSON *obj, const char *name)
{
    return cJSON_GetObjectItemCaseSensitive(obj, name);
}

/** Returns true when name is a number with the given value. */
static bool number_is(const cJSON *obj, const char *name, double value)
{
    const cJSON *item = member(obj, name);

    return cJSON_IsNumber(item) && item->valuedouble == value;
}

/** Returns true when name is a whole number with the given value. */
static bool int_is(const cJSON *obj, const char *name, int value)
{
    const cJSON *item = member(obj, name);

    return cJSON_IsNumber(item) && (int)item->valuedouble == value &&
           item->valuedouble == (double)(int)item->valuedouble;
}

/** Fills a valid native snapshot for snapshot generation. */
static void base_snapshot(breath_snapshot_t *s)
{
    memset(s, 0, sizeof(*s));
    s->mode = BREATH_MODE_AUTO;
    s->selected = BREATH_MODE_AUTO;
    s->enabled = true;
    s->op = BREATH_OP_AUTO_WAIT;
    s->dry.target_c = 55;
    s->chamber.valid = true;
    s->chamber.raw_valid = true;
    s->chamber.calibrated_valid = true;
    s->chamber.c = 38.4;
    s->chamber.fault = BREATH_NTC_FAULT_NONE;
    s->element.valid = true;
    s->element.fault = BREATH_NTC_FAULT_NONE;
    s->filter.persist_ok = true;
}

static void test_settings_snapshot(void)
{
    breath_settings_t settings;  /* Canonical settings. */
    breath_snapshot_t snapshot;  /* Runtime state. */
    cJSON *root = cJSON_CreateObject(); /* Document. */
    const cJSON *obj;            /* Settings section. */

    breath_settings_defaults(&settings);
    settings.target_c = 45;
    settings.filter_trig_c = 35;
    settings.heat_trig_c = 75;
    settings.dry.preset = BREATH_DRY_CUSTOM;
    settings.dry.custom_c = 50;
    settings.dry.custom_h = 8;
    base_snapshot(&snapshot);
    snapshot.mode = BREATH_MODE_ON;
    snapshot.dry.running = true;
    snapshot.dry.have_left = true;
    snapshot.dry.left_s = 28800;
    snapshot.element.fault = BREATH_NTC_FAULT_SHORT;
    snapshot.chamber.fault = BREATH_NTC_FAULT_OPEN;
    CHECK(root != NULL);
    CHECK(breath_legacy_settings_json(root, &settings, &snapshot));
    obj = member(root, "settings");
    CHECK(cJSON_IsObject(obj));
    CHECK(int_is(obj, "set_temp", 45));
    CHECK(int_is(obj, "filtertemp", 35));
    CHECK(int_is(obj, "hotbedtemp", 75));
    CHECK(int_is(obj, "filament_temp", 50));
    CHECK(int_is(obj, "filament_timer", 8));
    CHECK(int_is(obj, "filament_drying_mode", 3));
    CHECK(int_is(obj, "custom_temp", 50));
    CHECK(int_is(obj, "custom_timer", 8));
    CHECK(int_is(obj, "filament_button", 3));
    CHECK(int_is(obj, "work_mode", 2));
    CHECK(cJSON_IsBool(member(obj, "work_on")));
    CHECK(cJSON_IsTrue(member(obj, "work_on")));
    CHECK(int_is(obj, "isrunning", 1));
    CHECK(int_is(obj, "remaining_seconds", 28800));
    CHECK(int_is(obj, "printer_type", 1));
    CHECK(int_is(obj, "ptc_sensor_status", 1));
    CHECK(int_is(obj, "warehouse_sensor_status", 2));
    CHECK(int_is(obj, "warehouse_temper", 38));
    CHECK(member(obj, "language") == NULL);      /* Core language is not in this frozen struct. */
    CHECK(member(obj, "fw_version") == NULL);    /* App version is not a pure constant. */
    CHECK(member(obj, "ptc_heater_status") == NULL);
    snapshot.fault.latched = true;
    snapshot.fault.code = BREATH_FAULT_SENSOR_OPEN;
    {
        cJSON *latched = cJSON_CreateObject(); /* Fresh document for the latched snapshot. */
        CHECK(latched != NULL);
        CHECK(breath_legacy_settings_json(latched, &settings, &snapshot));
        CHECK(int_is(member(latched, "settings"), "ptc_heater_status", 1));
        cJSON_Delete(latched);
    }
    CHECK(breath_legacy_settings_json(NULL, &settings, &snapshot) == false);
    CHECK(breath_legacy_settings_json(root, NULL, &snapshot) == false);
    CHECK(breath_legacy_settings_json(root, &settings, NULL) == false);
    cJSON_Delete(root);
}

static void test_status_snapshot(void)
{
    breath_snapshot_t snapshot; /* Runtime state. */
    cJSON *root;                /* Document. */
    const cJSON *obj;           /* Settings section. */

    base_snapshot(&snapshot);
    snapshot.mode = BREATH_MODE_DRY;
    snapshot.selected = BREATH_MODE_DRY;
    snapshot.dry.running = true;
    snapshot.dry.have_left = true;
    snapshot.dry.left_s = 60;
    snapshot.element.fault = BREATH_NTC_FAULT_OPEN;
    root = cJSON_CreateObject();
    CHECK(root != NULL);
    CHECK(breath_legacy_status_json(root, &snapshot));
    obj = member(root, "settings");
    CHECK(cJSON_IsObject(obj));
    CHECK(int_is(obj, "work_mode", 3));
    CHECK(cJSON_IsBool(member(obj, "work_on")));
    CHECK(int_is(obj, "isrunning", 1));
    CHECK(int_is(obj, "remaining_seconds", 60));
    CHECK(int_is(obj, "ptc_sensor_status", 2));
    CHECK(int_is(obj, "warehouse_sensor_status", 0));
    CHECK(member(root, "printer") == NULL); /* No fabricated binding state. */
    snapshot.enabled = false;
    snapshot.selected = BREATH_MODE_ON;
    {
        cJSON *off = cJSON_CreateObject(); /* Fresh document for the disabled state. */
        CHECK(off != NULL);
        CHECK(breath_legacy_status_json(off, &snapshot));
        CHECK(int_is(member(off, "settings"), "work_mode", 2));
        CHECK(cJSON_IsFalse(member(member(off, "settings"), "work_on")));
        cJSON_Delete(off);
    }
    CHECK(breath_legacy_status_json(NULL, &snapshot) == false);
    CHECK(breath_legacy_status_json(root, NULL) == false);
    cJSON_Delete(root);
}

static void test_fixture_type_round_trip(void)
{
    cJSON *fixture = load("stock_settings_writable.json"); /* Extracted stock types. */
    cJSON *out = cJSON_CreateObject();                    /* Generated snapshot. */
    breath_settings_t settings;                           /* Canonical model. */
    breath_snapshot_t snapshot;                           /* Runtime state. */
    const cJSON *in_obj;                                  /* Fixture settings. */
    const cJSON *out_obj;                                 /* Generated settings. */
    const cJSON *item = NULL;                             /* Iterated fixture member. */

    CHECK(fixture != NULL);
    CHECK(out != NULL);
    breath_settings_defaults(&settings);
    settings.target_c = 45;
    settings.filter_trig_c = 35;
    settings.heat_trig_c = 75;
    settings.dry.preset = BREATH_DRY_CUSTOM;
    settings.dry.custom_c = 50;
    settings.dry.custom_h = 8;
    base_snapshot(&snapshot);
    snapshot.mode = BREATH_MODE_ON;
    snapshot.dry.running = true;
    snapshot.dry.have_left = true;
    snapshot.dry.left_s = 28800;
    snapshot.chamber.c = 38.0;
    CHECK(breath_legacy_settings_json(out, &settings, &snapshot));
    in_obj = member(fixture, "settings");
    out_obj = member(out, "settings");
    CHECK(cJSON_IsObject(in_obj));
    CHECK(cJSON_IsObject(out_obj));
    cJSON_ArrayForEach(item, in_obj) {
        const cJSON *mine = member(out_obj, item->string); /* Generated member. */

        if (mine == NULL) {
            continue; /* Documented gaps: language, fw_version, and an absent status key. */
        }
        CHECK((int)mine->type == (int)item->type);
        if (cJSON_IsNumber(item) && cJSON_IsNumber(mine)) {
            CHECK(mine->valuedouble == item->valuedouble);
        }
        if (cJSON_IsBool(item)) {
            CHECK(cJSON_IsTrue(mine) == cJSON_IsTrue(item));
        }
    }
    cJSON_Delete(out);
    cJSON_Delete(fixture);
}

/* Contract: the stock writes that this firmware does not serve are refused as a whole frame with no side effect.
 * Defect: an unsupported write was range-checked and partially applied, or an unsupported frame answered the hello
 * document as if it succeeded. Why no stronger test: the reply envelope is pure; the route that returns it is
 * covered by the devserver mock and the build, and the stock UI is not available here. */
static void test_unsupported_envelope(void)
{
    cJSON *reply = cJSON_CreateObject(); /* Reply root. */
    const cJSON *response;               /* Envelope. */

    CHECK(reply != NULL);
    CHECK(breath_legacy_unsupported_json(reply, "settings"));
    response = member(reply, "response");
    CHECK(cJSON_IsObject(response));
    CHECK(cJSON_IsString(member(response, "type")));
    CHECK(strcmp(member(response, "type")->valuestring, "settings") == 0);
    CHECK(cJSON_IsFalse(member(response, "ok")));
    cJSON_Delete(reply);
}

static void test_unsupported_root(void)
{
    cJSON *root = cJSON_CreateObject(); /* Reply root. */
    const cJSON *response;              /* Envelope. */

    CHECK(root != NULL);
    CHECK(breath_legacy_unsupported_json(root, "wifi"));
    response = member(root, "response");
    CHECK(cJSON_IsObject(response));
    CHECK(cJSON_IsString(member(response, "type")));
    CHECK(strcmp(member(response, "type")->valuestring, "wifi") == 0);
    CHECK(cJSON_IsFalse(member(response, "ok")));
    cJSON_Delete(root);
}

static void test_language_and_version(void)
{
    breath_settings_t settings; /* Settings. */
    breath_snapshot_t snapshot; /* Snapshot. */
    cJSON *out = cJSON_CreateObject(); /* Document. */

    memset(&settings, 0, sizeof(settings));
    base_snapshot(&snapshot);
    CHECK(breath_legacy_settings_json_ex(out, &settings, &snapshot, "zh", "9.9.9"));
    CHECK(cJSON_IsString(member(member(out, "settings"), "language")));
    CHECK(strcmp(member(member(out, "settings"), "language")->valuestring, "zh") == 0);
    CHECK(strcmp(member(member(out, "settings"), "fw_version")->valuestring, "9.9.9") == 0);
    cJSON_Delete(out);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        printf("usage: %s <fixture-dir>\n", argv[0]);
        return 2;
    }
    g_fixtures = argv[1];
    RUN(test_settings_snapshot);
    RUN(test_status_snapshot);
    RUN(test_fixture_type_round_trip);
    RUN(test_unsupported_envelope);
    RUN(test_unsupported_root);
    RUN(test_language_and_version);
    REPORT();
}
