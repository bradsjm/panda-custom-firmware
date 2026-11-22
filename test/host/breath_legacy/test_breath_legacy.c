/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for products/breath/main/breath_legacy.c.
 *
 * Contract under test: system contract 6.2 and 6.4, and the stock wire evidence in docs/hardware-breath.md. The
 * suite loads minimal V1.0.4 fixtures (exact key names and scalar types), checks the supported writable keys and
 * their ranges, read-only writes, unknown writable names, the refused stock writes that must have no side effect,
 * whole-frame rejection, the one mode request of a combined frame, and generated snapshot types.
 *
 * Defect it detects: a legacy key accepted with the wrong scalar type, an unknown writable member that is silently
 * dropped, a read-only write that changes runtime state, a refused stock member that still applies another member
 * of the same frame, a mode request that forces enable or drops the current enabled state, work_on false together
 * with isrunning 1 that is admitted, a generated snapshot with the wrong type or polarity, or a member value that
 * does not match the canonical settings model.
 *
 * Why no stronger test covers it: the translator is pure; the WebSocket framing, legacy socket table, and live
 * push rate are adapter behavior owned by Slice G. Fixtures are minimal extracts, never the stock image. The
 * firmware-side apply path is covered by the build and the device review, and the stock UI is not available here.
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
    s->dry.preset = BREATH_DRY_PLA;
    s->dry.target_c = 55;
    s->dry.hours = 12;
    s->chamber.valid = true;
    s->chamber.raw_valid = true;
    s->chamber.calibrated_valid = true;
    s->chamber.c = 38.4;
    s->chamber.fault = BREATH_NTC_FAULT_NONE;
    s->element.valid = true;
    s->element.fault = BREATH_NTC_FAULT_NONE;
    s->filter.life_h = 300;
    s->filter.persist_ok = true;
}

/** Applies one inline frame and returns the result. */
static bool apply(const char *text, breath_legacy_patch_t *patch, char *err, size_t err_len)
{
    cJSON *root = parse(text); /* Frame. */
    bool ok = breath_legacy_settings_patch(root, patch, err, err_len); /* Result. */

    cJSON_Delete(root);
    return ok;
}

static void test_fixture_writable(void)
{
    cJSON *root = load("stock_settings_supported.json"); /* Stock settings frame with the served writers. */
    breath_legacy_patch_t patch;                        /* Parsed request. */
    char err[128] = {0};                                /* Reason. */

    CHECK(root != NULL);
    CHECK(breath_legacy_settings_patch(root, &patch, err, sizeof(err)));
    CHECK(patch.have_target);
    CHECK(patch.target_c == 45);
    CHECK(patch.have_enable);
    CHECK(patch.enable == true);
    CHECK(patch.have_mode);
    CHECK(patch.mode == BREATH_MODE_ON);
    CHECK(err[0] == '\0');
    cJSON_Delete(root);
}

static void test_fixture_read_only(void)
{
    cJSON *root = load("stock_settings_read_only.json"); /* Every read-only key. */
    breath_legacy_patch_t patch = {.target_c = 7, .enable = true, .mode = BREATH_MODE_DRY};
    char err[128] = {0};                                /* Reason. */

    CHECK(root != NULL);
    CHECK(breath_legacy_settings_patch(root, &patch, err, sizeof(err)));
    CHECK(patch.have_target == false);
    CHECK(patch.have_enable == false);
    CHECK(patch.have_mode == false);
    CHECK(patch.target_c == 0);
    CHECK(patch.enable == false);
    CHECK(patch.mode == BREATH_MODE_AUTO);
    cJSON_Delete(root);
}

static void test_fixture_refusals(void)
{
    cJSON *root;                 /* Fixture. */
    breath_legacy_patch_t patch; /* Destination. */
    char err[128] = {0};         /* Reason. */

    root = load("stock_settings_klipper.json");
    CHECK(root != NULL);
    CHECK(!breath_legacy_settings_patch(root, &patch, err, sizeof(err)));
    CHECK(strstr(err, "not supported") != NULL);
    cJSON_Delete(root);
    root = load("stock_settings_unknown.json");
    err[0] = '\0';
    CHECK(root != NULL);
    CHECK(!breath_legacy_settings_patch(root, &patch, err, sizeof(err)));
    CHECK(strstr(err, "unknown") != NULL);
    cJSON_Delete(root);
    root = load("stock_printer_scan_port.json");
    err[0] = '\0';
    CHECK(root != NULL);
    CHECK(!breath_legacy_settings_patch(root, &patch, err, sizeof(err)));
    cJSON_Delete(root);
}

static void test_every_writable_key(void)
{
    static const char *const good[] = {
        "{\"settings\":{\"set_temp\":0}}", "{\"settings\":{\"set_temp\":60}}",
        "{\"settings\":{\"isrunning\":0}}", "{\"settings\":{\"isrunning\":1}}",
        "{\"settings\":{\"work_mode\":1}}", "{\"settings\":{\"work_mode\":3}}",
        "{\"settings\":{\"work_on\":true}}", "{\"settings\":{\"work_on\":false}}",
        "{\"set_temp\":45,\"work_mode\":3,\"work_on\":false}",
        "{\"settings\":{\"set_temp\":45,\"isrunning\":1,\"work_mode\":2,\"work_on\":true}}",
        "{\"settings\":{\"custom_temp\":47,\"remaining_seconds\":60,\"warehouse_temper\":41}}",
    };
    static const char *const bad[] = {
        "{\"settings\":{\"set_temp\":-1}}", "{\"settings\":{\"set_temp\":61}}",
        "{\"settings\":{\"set_temp\":45.5}}",
        "{\"settings\":{\"isrunning\":2}}",
        "{\"settings\":{\"isrunning\":true}}", "{\"settings\":{\"work_mode\":0}}",
        "{\"settings\":{\"work_mode\":4}}", "{\"settings\":{\"work_on\":1}}",
        "{\"settings\":{\"work_on\":\"true\"}}",
        "{\"settings\":{\"set_temp\":45,\"filtertemp\":35}}",
        "{\"settings\":{\"scan\":1}}",
        "{\"wifi\":{\"scan\":1}}", "{\"settings\":{\"set_temp\":45},\"wifi\":{}}",
    };
    size_t i; /* Case index. */

    for (i = 0; i < sizeof(good) / sizeof(good[0]); i++) {
        breath_legacy_patch_t patch; /* Destination. */
        char err[128] = {0};         /* Reason. */

        if (!apply(good[i], &patch, err, sizeof(err))) {
            printf("refused good case: %s (%s)\n", good[i], err);
        }
        CHECK(apply(good[i], &patch, err, sizeof(err)));
    }
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        breath_legacy_patch_t patch = {.have_target = true, .target_c = 42, .have_enable = true,
                                       .enable = true, .have_mode = true, .mode = BREATH_MODE_DRY};
        char err[128] = {0};         /* Reason. */

        if (apply(bad[i], &patch, err, sizeof(err))) {
            printf("accepted bad case: %s\n", bad[i]);
        }
        CHECK(!apply(bad[i], &patch, err, sizeof(err)));
        CHECK(patch.have_target == false); /* A refused frame leaves no patch. */
        CHECK(patch.have_mode == false);
    }
}

static void test_whole_frame(void)
{
    breath_legacy_patch_t patch; /* Destination. */
    char err[128] = {0};         /* Reason. */

    CHECK(!apply("[]", &patch, err, sizeof(err)));
    CHECK(!apply("null", &patch, err, sizeof(err)));
    CHECK(!breath_legacy_settings_patch(NULL, &patch, err, sizeof(err)));
    {
        cJSON *empty = parse("{}"); /* Object with no settings root. */
        CHECK(!breath_legacy_settings_patch(empty, NULL, err, sizeof(err)));
        cJSON_Delete(empty);
    }
    CHECK(!apply("{\"settings\":1,\"wifi\":{}}", &patch, err, sizeof(err)));
    CHECK(!apply("{\"settings\":{\"set_temp\":40},\"settings\":{}}", &patch, err, sizeof(err)));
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
    snapshot.dry.preset = BREATH_DRY_CUSTOM;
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
    snapshot.fault.code = BREATH_FAULT_CUTOFF;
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
    snapshot.dry.preset = BREATH_DRY_CUSTOM;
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

static void test_runtime_patch(void)
{
    cJSON *root = parse("{\"settings\":{\"isrunning\":1,\"work_mode\":3}}"); /* Frame. */
    breath_legacy_patch_t patch; /* Parsed patch. */
    char err[128] = {0};         /* Reason. */

    CHECK(breath_legacy_settings_patch(root, &patch, err, sizeof(err)));
    CHECK(patch.have_running);
    CHECK(patch.running);
    cJSON_Delete(root);
}

/* Contract: a combined stock frame becomes one mode request, and a frame that turns work_on off while it starts
 * drying is refused before any side effect. Defect: the old adapter forced enable true on a mode write, so a stock
 * Power-off could turn heat on, and an offline frame could start drying after an Off. Why no stronger test: the
 * request builder is pure and the owner's apply path is covered by the breath_owner suite; no stock UI runs here. */
static void test_stock_false_combined_mode(void)
{
    breath_snapshot_t snapshot; /* Current native state. */
    breath_request_t request;   /* Built request. */
    breath_legacy_patch_t patch;/* Parsed patch. */
    cJSON *root;                /* Frame. */
    char err[128] = {0};        /* Reason. */

    memset(&snapshot, 0, sizeof(snapshot));
    snapshot.selected = BREATH_MODE_AUTO;
    snapshot.enabled = true;
    root = parse("{\"settings\":{\"work_mode\":2,\"work_on\":false}}");
    CHECK(root != NULL);
    CHECK(breath_legacy_settings_patch(root, &patch, err, sizeof(err)));
    memset(&request, 0xA5, sizeof(request));
    CHECK(breath_legacy_mode_request(&patch, &snapshot, &request));
    CHECK(request.cmd == BREATH_CMD_MODE);
    CHECK(request.mode == BREATH_MODE_ON);
    CHECK(request.enable == false);
    cJSON_Delete(root);

    /* A mode-only frame keeps the current enabled state instead of forcing it on. */
    root = parse("{\"settings\":{\"work_mode\":3}}");
    CHECK(root != NULL);
    CHECK(breath_legacy_settings_patch(root, &patch, err, sizeof(err)));
    snapshot.enabled = false;
    CHECK(breath_legacy_mode_request(&patch, &snapshot, &request));
    CHECK(request.mode == BREATH_MODE_DRY);
    CHECK(request.enable == false);
    cJSON_Delete(root);

    /* The conflicting frame is refused and leaves the request untouched. */
    root = parse("{\"settings\":{\"work_mode\":2,\"work_on\":false,\"isrunning\":1}}");
    CHECK(root != NULL);
    CHECK(breath_legacy_settings_patch(root, &patch, err, sizeof(err)));
    request = (breath_request_t){0};
    request.cmd = BREATH_CMD_ENABLE;
    request.enable = true;
    CHECK(!breath_legacy_mode_request(&patch, &snapshot, &request));
    CHECK(request.cmd == BREATH_CMD_ENABLE);
    CHECK(request.mode == BREATH_MODE_AUTO);
    CHECK(request.enable == true);
    cJSON_Delete(root);

    CHECK(!breath_legacy_mode_request(NULL, &snapshot, &request));
    CHECK(!breath_legacy_mode_request(&patch, NULL, &request));
    CHECK(!breath_legacy_mode_request(&patch, &snapshot, NULL));
    memset(&patch, 0, sizeof(patch));
    CHECK(!breath_legacy_mode_request(&patch, &snapshot, &request));
}

/* Contract: the stock writes that this firmware does not serve are refused as a whole frame with no side effect.
 * Defect: an unsupported write was range-checked and partially applied, or an unsupported frame answered the hello
 * document as if it succeeded. Why no stronger test: the reply envelope is pure; the route that returns it is
 * covered by the devserver mock and the build, and the stock UI is not available here. */
static void test_unsupported_legacy_no_side_effects(void)
{
    static const char *const names[] = {
        "filtertemp", "hotbedtemp", "filament_temp", "filament_timer", "filament_drying_mode",
        "language", "printer_type", "reset", "factory_reset",
    };
    size_t i; /* Name index. */

    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        char text[128];             /* Frame text. */
        cJSON *root;                /* Frame. */
        breath_legacy_patch_t patch;/* Destination. */
        char err[128] = {0};        /* Reason. */

        snprintf(text, sizeof(text), "{\"settings\":{\"set_temp\":45,\"%s\":1}}", names[i]);
        patch = (breath_legacy_patch_t){.have_target = true, .target_c = 42, .have_enable = true,
                                        .enable = true, .have_mode = true, .mode = BREATH_MODE_DRY};
        root = parse(text);
        CHECK(root != NULL);
        CHECK(!breath_legacy_settings_patch(root, &patch, err, sizeof(err)));
        CHECK(patch.have_target == false);
        CHECK(patch.have_enable == false);
        CHECK(patch.have_mode == false);
        CHECK(patch.have_running == false);
        CHECK(patch.target_c == 0);
        CHECK(patch.enable == false);
        CHECK(patch.mode == BREATH_MODE_AUTO);
        CHECK(strstr(err, "not supported") != NULL);
        cJSON_Delete(root);
    }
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

static void test_fault_only_heater_status(void)
{
    breath_settings_t settings; /* Settings. */
    breath_snapshot_t snapshot; /* Snapshot. */
    cJSON *out = cJSON_CreateObject(); /* Document. */

    memset(&settings, 0, sizeof(settings));
    base_snapshot(&snapshot);
    snapshot.fault.latched = false;
    CHECK(breath_legacy_settings_json(out, &settings, &snapshot));
    CHECK(member(member(out, "settings"), "ptc_heater_status") == NULL);
    cJSON_Delete(out);
    out = cJSON_CreateObject();
    snapshot.fault.latched = true;
    snapshot.fault.code = BREATH_FAULT_CUTOFF;
    CHECK(breath_legacy_settings_json(out, &settings, &snapshot));
    CHECK(member(member(out, "settings"), "ptc_heater_status") != NULL);
    cJSON_Delete(out);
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
    RUN(test_fixture_writable);
    RUN(test_fixture_read_only);
    RUN(test_fixture_refusals);
    RUN(test_every_writable_key);
    RUN(test_whole_frame);
    RUN(test_settings_snapshot);
    RUN(test_status_snapshot);
    RUN(test_fixture_type_round_trip);
    RUN(test_runtime_patch);
    RUN(test_stock_false_combined_mode);
    RUN(test_unsupported_legacy_no_side_effects);
    RUN(test_unsupported_root);
    RUN(test_fault_only_heater_status);
    RUN(test_language_and_version);
    REPORT();
}
