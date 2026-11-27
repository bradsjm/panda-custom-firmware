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
 * Defect it detects: a generated snapshot with a missing required stock member, the wrong key, type, or polarity, a
 * member value that does not match the canonical settings record, or an unsupported reply that claims success.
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

/*
 * Contract: the live stock settings document, from the extended renderer that the stock route uses, carries every
 * member of the pinned writable fixture with its type and value, the canonical settings values, the stock sensor
 * status of both channels, the rounded chamber temperature, and the latched-fault member only while a fault is
 * latched. Only the latched-fault member may be absent while no fault is latched. Defect: a required stock member that
 * the document drops, a member that renders another settings field, a member of the wrong type or value, a sensor
 * status with the wrong polarity, a chamber temperature that is truncated instead of rounded, or a latched-fault
 * member that appears while healthy or is dropped while latched. Why no stronger test: the renderer is pure and the
 * fixture is the pinned stock UI evidence; the route that returns the document is the shared web server.
 */
static void test_settings_snapshot(void)
{
    breath_settings_t settings;  /* Canonical settings. */
    breath_snapshot_t snapshot;  /* Runtime state. */
    cJSON *root = cJSON_CreateObject(); /* Document with the canonical settings. */
    cJSON *fixture;              /* Pinned stock member list. */
    cJSON *out;                  /* Document compared with the fixture. */
    const cJSON *obj;            /* Settings section. */
    const cJSON *in_obj;         /* Fixture settings. */
    const cJSON *out_obj;        /* Generated settings. */
    const cJSON *item = NULL;    /* Iterated fixture member. */

    breath_settings_defaults(&settings);
    settings.target_c = 45;
    settings.filter_trig_c = 35;
    settings.heat_trig_c = 75;
    settings.dry.preset = BREATH_DRY_CUSTOM;
    settings.dry.custom_c = 50;
    settings.dry.custom_h = 8;
    base_snapshot(&snapshot);
    snapshot.chamber.c = 38.6; /* Rounds to 39; a truncation renders 38. */
    snapshot.mode = BREATH_MODE_ON;
    snapshot.dry.running = true;
    snapshot.dry.have_left = true;
    snapshot.dry.left_s = 28800;
    snapshot.element.fault = BREATH_NTC_FAULT_SHORT;
    snapshot.chamber.fault = BREATH_NTC_FAULT_OPEN;
    CHECK(root != NULL);
    CHECK(breath_legacy_settings_json_ex(root, &settings, &snapshot, "en", "1.0.0"));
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
    CHECK(int_is(obj, "warehouse_temper", 39)); /* 38.6 C rounds; a truncation renders 38. */
    CHECK(member(obj, "ptc_heater_status") == NULL); /* No fault latched: stock raises an alarm on this member. */
    snapshot.fault.latched = true;
    snapshot.fault.code = BREATH_FAULT_SENSOR_OPEN;
    {
        cJSON *latched = cJSON_CreateObject(); /* Fresh document for the latched snapshot. */
        CHECK(latched != NULL);
        CHECK(breath_legacy_settings_json_ex(latched, &settings, &snapshot, "en", "1.0.0"));
        CHECK(int_is(member(latched, "settings"), "ptc_heater_status", 1));
        cJSON_Delete(latched);
    }
    CHECK(breath_legacy_settings_json_ex(NULL, &settings, &snapshot, "en", "1.0.0") == false);
    CHECK(breath_legacy_settings_json_ex(root, NULL, &snapshot, "en", "1.0.0") == false);
    CHECK(breath_legacy_settings_json_ex(root, &settings, NULL, "en", "1.0.0") == false);
    cJSON_Delete(root);

    /* Every member of the pinned stock fixture must come back with its type and value. */
    fixture = load("stock_settings_writable.json");
    out = cJSON_CreateObject();
    CHECK(fixture != NULL);
    CHECK(out != NULL);
    base_snapshot(&snapshot);
    snapshot.mode = BREATH_MODE_ON;
    snapshot.dry.running = true;
    snapshot.dry.have_left = true;
    snapshot.dry.left_s = 28800;
    snapshot.chamber.c = 38.0; /* Matches the fixture warehouse_temper of 38. */
    CHECK(breath_legacy_settings_json_ex(out, &settings, &snapshot, "zh", "V1.0.4"));
    in_obj = member(fixture, "settings");
    out_obj = member(out, "settings");
    CHECK(cJSON_IsObject(in_obj));
    CHECK(cJSON_IsObject(out_obj));
    cJSON_ArrayForEach(item, in_obj) {
        const cJSON *mine = member(out_obj, item->string); /* Generated member. */
        bool optional_gap;                                 /* True only for the member this document may omit. */

        /* The fixture carries ptc_heater_status 0, but the renderer omits that member while no fault is latched and
         * nothing else may be missing. */
        optional_gap = strcmp(item->string, "ptc_heater_status") == 0;
        if (mine == NULL && !optional_gap) {
            printf("missing required member: %s\n", item->string);
        }
        CHECK(mine != NULL || optional_gap);
        if (mine == NULL) {
            continue;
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

/*
 * Contract: the reply for an unsupported root is {"response":{"type":"<root>","ok":false}} and its type echoes the
 * root that was refused, so the stock client never reads a success for a write this firmware does not serve. Defect: a
 * reply that reports ok true, or one that names a different root than the frame it refuses. Why no stronger test: the
 * renderer is pure and takes the root name as an argument, so no call to it can observe a dispatch side effect; the
 * route that refuses the whole frame is breath_web.c, which needs the ESP web server and is not host-linkable, and the
 * stock UI is not available here.
 */
static void test_unsupported_envelope(void)
{
    static const char *const refused[2] = {"settings", "wifi"}; /* Roots this firmware does not serve. */
    unsigned i;                                                 /* Refused-root index. */

    for (i = 0; i < 2u; i++) {
        cJSON *reply = cJSON_CreateObject(); /* Reply root. */
        const cJSON *response;               /* Envelope. */

        CHECK(reply != NULL);
        CHECK(breath_legacy_unsupported_json(reply, refused[i]));
        response = member(reply, "response");
        CHECK(cJSON_IsObject(response));
        CHECK(cJSON_IsString(member(response, "type")));
        CHECK(strcmp(member(response, "type")->valuestring, refused[i]) == 0);
        CHECK(cJSON_IsFalse(member(response, "ok")));
        cJSON_Delete(reply);
    }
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
    RUN(test_unsupported_envelope);
    RUN(test_language_and_version);
    REPORT();
}
