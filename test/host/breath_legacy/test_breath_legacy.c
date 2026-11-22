/*
 * Host tests for products/breath/main/breath_legacy.c.
 *
 * Contract under test: system contract 6.2 and 6.4, and the stock wire evidence in docs/hardware-breath.md. The
 * suite loads minimal V1.0.4 fixtures (exact key names and scalar types), checks every documented writable key and
 * range, read-only writes, unknown writable names, Klipper refusal, whole-frame rejection, and generated snapshot
 * types.
 *
 * Defect it detects: a legacy key accepted with the wrong scalar type, an unknown writable member that is silently
 * dropped, a read-only write that changes runtime state, a Klipper path that claims success, a generated snapshot
 * with the wrong type or polarity, or a member value that does not match the canonical settings model.
 *
 * Why no stronger test covers it: the translator is pure; the WebSocket framing, legacy socket table, and live
 * push rate are adapter behavior owned by Slice G. Fixtures are minimal extracts, never the stock image.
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
    cJSON *root = load("stock_settings_writable.json"); /* Whole stock settings frame. */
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
    CHECK(strstr(err, "unsupported") != NULL);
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
        "{\"settings\":{\"filtertemp\":0}}", "{\"settings\":{\"filtertemp\":120}}",
        "{\"settings\":{\"hotbedtemp\":0}}", "{\"settings\":{\"hotbedtemp\":120}}",
        "{\"settings\":{\"filament_temp\":40}}", "{\"settings\":{\"filament_temp\":60}}",
        "{\"settings\":{\"filament_timer\":0}}", "{\"settings\":{\"filament_timer\":99}}",
        "{\"settings\":{\"filament_drying_mode\":1}}", "{\"settings\":{\"filament_drying_mode\":3}}",
        "{\"settings\":{\"isrunning\":0}}", "{\"settings\":{\"isrunning\":1}}",
        "{\"settings\":{\"work_mode\":1}}", "{\"settings\":{\"work_mode\":3}}",
        "{\"settings\":{\"work_on\":true}}", "{\"settings\":{\"work_on\":false}}",
        "{\"settings\":{\"language\":\"en\"}}", "{\"settings\":{\"language\":\"zh\"}}",
        "{\"settings\":{\"printer_type\":1}}",
        "{\"settings\":{\"reset\":1}}", "{\"settings\":{\"factory_reset\":1}}",
        "{\"set_temp\":45,\"work_mode\":3,\"work_on\":false}",
    };
    static const char *const bad[] = {
        "{\"settings\":{\"set_temp\":-1}}", "{\"settings\":{\"set_temp\":61}}",
        "{\"settings\":{\"set_temp\":45.5}}", "{\"settings\":{\"filtertemp\":-1}}",
        "{\"settings\":{\"filtertemp\":121}}", "{\"settings\":{\"hotbedtemp\":-1}}",
        "{\"settings\":{\"hotbedtemp\":121}}", "{\"settings\":{\"filament_temp\":39}}",
        "{\"settings\":{\"filament_temp\":61}}", "{\"settings\":{\"filament_timer\":-1}}",
        "{\"settings\":{\"filament_timer\":100}}", "{\"settings\":{\"filament_drying_mode\":0}}",
        "{\"settings\":{\"filament_drying_mode\":4}}", "{\"settings\":{\"isrunning\":2}}",
        "{\"settings\":{\"isrunning\":true}}", "{\"settings\":{\"work_mode\":0}}",
        "{\"settings\":{\"work_mode\":4}}", "{\"settings\":{\"work_on\":1}}",
        "{\"settings\":{\"work_on\":\"true\"}}", "{\"settings\":{\"language\":\"de\"}}",
        "{\"settings\":{\"language\":1}}", "{\"settings\":{\"printer_type\":0}}",
        "{\"settings\":{\"printer_type\":3}}", "{\"settings\":{\"printer_type\":2}}",
        "{\"settings\":{\"reset\":0}}", "{\"settings\":{\"factory_reset\":true}}",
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
    REPORT();
}
