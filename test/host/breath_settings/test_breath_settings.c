/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for products/breath/main/breath_settings.c.
 *
 * Contract under test: system contract 7.1 and API.md "Native settings member". The suite covers every documented
 * member and range boundary, refusal of foreign members and wrong scalar types, the refusal of a native session_h
 * member, the skip of a stored session_h on the load path, all-or-nothing patching, migration clamps, JSON
 * round-trip to one canonical model, per-field change bits that ignore struct padding, and the 3072-byte record
 * bound.
 *
 * Defect it detects: a member that accepts an out-of-range or fractional value, a foreign member that is silently
 * ignored, a native session_h member that is accepted, a stored record with a session_h that is refused as a whole
 * and loses every other setting, a patch that changes part of the candidate before it fails, a field missing from
 * the document, a migration that leaves a refused value, a change report that depends on struct padding, or a
 * worst-case document larger than the NVS record limit.
 *
 * Why no stronger test covers it: the codec is pure, so this suite is the strongest check of its behavior. The
 * core settings record writer and the HTTP body limit are adapter behavior owned by the core suites; the record
 * bound is covered by the core heater settings suite; the load path is the only consumer of the tolerant variant,
 * so this unit test is its direct check.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "breath_settings.h"

static int g_checks, g_fail;

#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RUN(fn) do { int _before = g_fail; fn(); printf("%s %s\n", g_fail == _before ? "ok  " : "FAIL", #fn); } while (0)
#define REPORT() do { printf("%d checks, %d failed\n", g_checks, g_fail); return g_fail ? 1 : 0; } while (0)

/** Parses text into a cJSON value. */
static cJSON *parse(const char *text)
{
    return cJSON_Parse(text);
}

/** Returns the nested object member, or NULL. */
static const cJSON *member(const cJSON *obj, const char *name)
{
    return cJSON_GetObjectItemCaseSensitive(obj, name);
}

/** Returns the integer value of a member, or -99999. */
static int int_of(const cJSON *obj, const char *name)
{
    const cJSON *item = member(obj, name);

    return cJSON_IsNumber(item) ? (int)item->valuedouble : -99999;
}

/** Applies one patch object and returns the success result. */
static bool patch_json(breath_settings_t *candidate, const char *text)
{
    cJSON *root = parse(text); /* Patch document. */
    char err[128] = {0};       /* Refusal reason. */
    bool ok;                   /* Patch result. */

    CHECK(root != NULL);
    ok = root != NULL && breath_settings_patch(candidate, root, err, sizeof(err));
    if (!ok && root != NULL) {
        CHECK(err[0] != '\0');
    }
    cJSON_Delete(root);
    return ok;
}

/** Fills all members with their largest accepted value. */
static void max_settings(breath_settings_t *s)
{
    int i;

    breath_settings_defaults(s);
    s->target_c = 60;
    s->filter_trig_c = 120;
    s->heat_trig_c = 120;
    s->dry.preset = BREATH_DRY_CUSTOM;
    s->dry.custom_c = 60;
    s->dry.custom_h = 99;
    for (i = 0; i < BREATH_MATERIAL_CLASS_COUNT; i++) {
        s->classes[i].heat = true;
        s->classes[i].target_c = 60;
    }
    s->purge_s = 1800;
    s->filter_life_h = 5000;
    s->off_chamber_c = 5.0f;
    s->off_element_c = 5.0f;
}

static void test_defaults(void)
{
    breath_settings_t s; /* Under test. */

    memset(&s, 0xA5, sizeof(s));
    breath_settings_defaults(&s);
    CHECK(s.version == 1);
    CHECK(s.target_c == 55);
    CHECK(s.filter_trig_c == 30);
    CHECK(s.heat_trig_c == 70);
    CHECK(s.dry.preset == BREATH_DRY_PLA);
    CHECK(s.dry.custom_c == 55);
    CHECK(s.dry.custom_h == 12);
    CHECK(s.classes[BREATH_CLASS_PLA].heat == false);
    CHECK(s.classes[BREATH_CLASS_PLA].target_c == 35);
    CHECK(s.classes[BREATH_CLASS_PETG].heat == false);
    CHECK(s.classes[BREATH_CLASS_PETG].target_c == 40);
    CHECK(s.classes[BREATH_CLASS_TPU].heat == false);
    CHECK(s.classes[BREATH_CLASS_TPU].target_c == 35);
    CHECK(s.classes[BREATH_CLASS_ABS].heat == true);
    CHECK(s.classes[BREATH_CLASS_ABS].target_c == 45);
    CHECK(s.classes[BREATH_CLASS_ASA].heat == true);
    CHECK(s.classes[BREATH_CLASS_ASA].target_c == 45);
    CHECK(s.classes[BREATH_CLASS_PC].heat == true);
    CHECK(s.classes[BREATH_CLASS_PC].target_c == 55);
    CHECK(s.classes[BREATH_CLASS_PA].heat == true);
    CHECK(s.classes[BREATH_CLASS_PA].target_c == 50);
    CHECK(s.classes[BREATH_CLASS_OTHER].heat == false);
    CHECK(s.classes[BREATH_CLASS_OTHER].target_c == 40);
    CHECK(s.purge_s == 300);
    CHECK(s.filter_life_h == 300);
    CHECK(s.off_chamber_c == 0.0f);
    CHECK(s.off_element_c == 0.0f);
    breath_settings_defaults(NULL);
}

static void test_migrate(void)
{
    breath_settings_t s; /* Under test. */

    breath_settings_defaults(&s);
    CHECK(breath_settings_migrate(&s) == false);
    s.version = 9;
    s.target_c = 61;
    s.filter_trig_c = -1;
    s.heat_trig_c = 121;
    s.dry.preset = (breath_dry_preset_t)7;
    s.dry.custom_c = 39;
    s.dry.custom_h = 100;
    s.classes[BREATH_CLASS_PC].target_c = 61;
    s.classes[BREATH_CLASS_PA].target_c = 29;
    s.purge_s = 1801;
    s.filter_life_h = 0;
    s.off_chamber_c = 5.1f;
    s.off_element_c = -5.1f;
    CHECK(breath_settings_migrate(&s) == true);
    CHECK(s.version == 1);
    CHECK(s.target_c == 55);
    CHECK(s.filter_trig_c == 30);
    CHECK(s.heat_trig_c == 70);
    CHECK(s.dry.preset == BREATH_DRY_PLA);
    CHECK(s.dry.custom_c == 55);
    CHECK(s.dry.custom_h == 99);
    CHECK(s.classes[BREATH_CLASS_PC].target_c == 55);
    CHECK(s.classes[BREATH_CLASS_PA].target_c == 50);
    CHECK(s.purge_s == 1800);
    CHECK(s.filter_life_h == 300);
    CHECK(s.off_chamber_c == 0.0f);
    CHECK(s.off_element_c == 0.0f);
    CHECK(breath_settings_migrate(NULL) == false);
}

static void test_patch_all_fields(void)
{
    breath_settings_t s; /* Candidate. */
    const cJSON *cls;    /* Class object. */

    breath_settings_defaults(&s);
    CHECK(patch_json(&s,
        "{\"target_c\":0,\"filter_trig_c\":0,\"heat_trig_c\":120,\"purge_s\":0,"
        "\"filter_life_h\":5000,\"off_chamber_c\":-5,\"off_element_c\":5.0,"
        "\"dry\":{\"preset\":\"custom\",\"custom_c\":40,\"custom_h\":0},"
        "\"classes\":{\"pla\":{\"heat\":true,\"target_c\":30},\"pc\":{\"target_c\":60}}}"));
    CHECK(s.target_c == 0);
    CHECK(s.filter_trig_c == 0);
    CHECK(s.heat_trig_c == 120);
    CHECK(s.purge_s == 0);
    CHECK(s.filter_life_h == 5000);
    CHECK(s.off_chamber_c == -5.0f);
    CHECK(s.off_element_c == 5.0f);
    CHECK(s.dry.preset == BREATH_DRY_CUSTOM);
    CHECK(s.dry.custom_c == 40);
    CHECK(s.dry.custom_h == 0);
    CHECK(s.classes[BREATH_CLASS_PLA].heat == true);
    CHECK(s.classes[BREATH_CLASS_PLA].target_c == 30);
    CHECK(s.classes[BREATH_CLASS_PC].heat == true);
    CHECK(s.classes[BREATH_CLASS_PC].target_c == 60);
    CHECK(s.classes[BREATH_CLASS_PETG].target_c == 40); /* Unmentioned class keeps its value. */
    (void)cls;
}

static void test_patch_refuses_ranges(void)
{
    static const char *const bad[] = {
        "{\"target_c\":-1}", "{\"target_c\":61}", "{\"target_c\":45.5}",
        "{\"filter_trig_c\":-1}", "{\"filter_trig_c\":121}",
        "{\"heat_trig_c\":-1}", "{\"heat_trig_c\":121}",
        "{\"dry\":{\"custom_c\":39}}", "{\"dry\":{\"custom_c\":61}}",
        "{\"dry\":{\"custom_h\":-1}}", "{\"dry\":{\"custom_h\":100}}",
        "{\"dry\":{\"preset\":\"abs\"}}", "{\"dry\":{\"preset\":1}}",
        "{\"classes\":{\"pla\":{\"target_c\":29}}}", "{\"classes\":{\"pla\":{\"target_c\":61}}}",
        "{\"classes\":{\"nope\":{\"heat\":true}}}", "{\"classes\":{\"pla\":{\"heat\":1}}}",
        "{\"purge_s\":-1}", "{\"purge_s\":1801}", "{\"session_h\":0}", "{\"session_h\":25}",
        "{\"filter_life_h\":0}", "{\"filter_life_h\":5001}",
        "{\"off_chamber_c\":-5.01}", "{\"off_chamber_c\":5.01}",
        "{\"off_element_c\":-5.01}", "{\"off_element_c\":5.01}",
        "{\"target_c\":\"45\"}", "{\"target_c\":true}", "{\"target_c\":null}",
        "{\"work_on\":true}", "{\"unknown\":1}", "{\"dry\":{\"extra\":1}}",
        "{\"classes\":{\"pla\":{\"extra\":1}}}", "[]", "{\"target_c\":45,\"session_h\":0}",
    };
    size_t i; /* Case index. */

    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        breath_settings_t s; /* Candidate, reset for each case. */
        breath_settings_defaults(&s);
        if (patch_json(&s, bad[i])) {
            printf("accepted bad case: %s\n", bad[i]);
        }
        CHECK(!patch_json(&s, bad[i]));
        CHECK(s.target_c == 55); /* A refused patch changes nothing. */
    }
}

static void test_patch_wrapper_and_read_only(void)
{
    breath_settings_t s; /* Candidate. */

    breath_settings_defaults(&s);
    CHECK(patch_json(&s, "{\"heater\":{\"target_c\":50}}"));
    CHECK(s.target_c == 50);
    CHECK(patch_json(&s, "{\"heater\":{\"version\":1}}"));
    CHECK(s.target_c == 50);
    CHECK(patch_json(&s, "{}"));
    CHECK(!patch_json(&s, "{\"heater\":{\"printer\":{}}}"));
}

/* Contract: session_h is not a settings member. A native patch that carries it is refused as an unknown member and
 * changes nothing. Defect: a removed session limit that a client can still write. Why no stronger test: the codec is
 * pure; the native route returns the same refusal through the core settings apply path. */
static void test_patch_session_h_refused(void)
{
    breath_settings_t s;      /* Candidate. */
    cJSON *root;              /* Patch document. */
    char err[128] = {0};      /* Refusal message. */

    breath_settings_defaults(&s);
    s.target_c = 42;
    root = parse("{\"session_h\":12}");
    CHECK(root != NULL);
    CHECK(!breath_settings_patch(&s, root, err, sizeof(err)));
    CHECK(s.target_c == 42); /* A refused patch changes nothing. */
    cJSON_Delete(root);

    err[0] = '\0';
    root = parse("{\"target_c\":50,\"session_h\":9}");
    CHECK(root != NULL);
    CHECK(!breath_settings_patch(&s, root, err, sizeof(err)));
    CHECK(s.target_c == 42);
    cJSON_Delete(root);

    root = parse("{\"heater\":{\"session_h\":8}}");
    CHECK(root != NULL);
    CHECK(!breath_settings_patch(&s, root, err, sizeof(err)));
    CHECK(s.target_c == 42);
    cJSON_Delete(root);

    root = parse("{\"target_c\":50}");
    CHECK(root != NULL);
    CHECK(breath_settings_patch(&s, root, err, sizeof(err)));
    CHECK(s.target_c == 50);
    cJSON_Delete(root);
}

/* Contract: a stored record that contains a session_h still loads, and every other member applies. Defect: the whole
 * record is refused, so the load falls back to factory defaults and loses Wi-Fi, printer, and heater settings. Why no
 * stronger test: the load path is the only consumer of breath_settings_patch_load, so this unit test is its direct
 * check. */
static void test_patch_session_h_load(void)
{
    breath_settings_t s; /* Candidate record. */
    cJSON *root;         /* Stored record member. */
    char err[128] = {0}; /* Refusal message. */

    breath_settings_defaults(&s);
    root = parse("{\"session_h\":12,\"target_c\":50}");
    CHECK(root != NULL);
    CHECK(breath_settings_patch_load(&s, root, err, sizeof(err)));
    CHECK(s.target_c == 50);
    cJSON_Delete(root);

    /* The strict native path refuses the same document and changes nothing. */
    breath_settings_defaults(&s);
    root = parse("{\"session_h\":12,\"target_c\":50}");
    CHECK(root != NULL);
    CHECK(!breath_settings_patch(&s, root, err, sizeof(err)));
    CHECK(s.target_c == 55);
    cJSON_Delete(root);

    /* A stored session_h of any value is skipped, because the member no longer exists. */
    breath_settings_defaults(&s);
    root = parse("{\"session_h\":25,\"target_c\":45}");
    CHECK(root != NULL);
    CHECK(breath_settings_patch_load(&s, root, err, sizeof(err)));
    CHECK(s.target_c == 45);
    cJSON_Delete(root);

    /* A stored record without session_h loads like a native patch. */
    breath_settings_defaults(&s);
    root = parse("{\"target_c\":45}");
    CHECK(root != NULL);
    CHECK(breath_settings_patch_load(&s, root, err, sizeof(err)));
    CHECK(s.target_c == 45);
    cJSON_Delete(root);
}

static void test_json_round_trip(void)
{
    breath_settings_t s;    /* Source. */
    breath_settings_t back; /* Destination. */
    cJSON *root;            /* Document. */
    char *text;             /* Serialized text. */
    int length;             /* Text length. */

    max_settings(&s);
    root = cJSON_CreateObject();
    CHECK(root != NULL);
    CHECK(breath_settings_json(root, &s));
    CHECK(breath_settings_json(NULL, &s) == false);
    CHECK(breath_settings_json(root, NULL) == false);
    CHECK(cJSON_IsNumber(member(member(root, "heater"), "target_c")));
    {
        const cJSON *heater = member(root, "heater");     /* Serialized heater object. */
        const cJSON *classes = member(heater, "classes"); /* Serialized class table. */
        const cJSON *pla = member(classes, "pla");        /* One serialized class. */
        CHECK(cJSON_IsBool(member(pla, "heat")));
        CHECK(cJSON_IsNumber(member(pla, "target_c")));
    }
    text = cJSON_PrintUnformatted(root);
    CHECK(text != NULL);
    length = text != NULL ? (int)strlen(text) : 0;
    CHECK(length < 3072);
    breath_settings_defaults(&back);
    CHECK(breath_settings_patch(&back, member(root, "heater"), NULL, 0));
    CHECK(memcmp(&s, &back, sizeof(s)) == 0);
    cJSON_free(text);
    cJSON_Delete(root);
}

/** Returns the field set that the padding test writes into both records. */
static void padding_settings(breath_settings_t *s)
{
    int i;

    s->version = BREATH_SETTINGS_VERSION;
    s->target_c = 45;
    s->filter_trig_c = 40;
    s->heat_trig_c = 35;
    s->dry.preset = BREATH_DRY_CUSTOM;
    s->dry.custom_c = 55;
    s->dry.custom_h = 8;
    for (i = 0; i < BREATH_MATERIAL_CLASS_COUNT; i++) {
        s->classes[i].heat = (i % 2) == 0;
        s->classes[i].target_c = (int8_t)(30 + i);
    }
    s->purge_s = 120;
    s->filter_life_h = 300;
    s->off_chamber_c = 1.5f;
    s->off_element_c = -2.5f;
}

static void test_diff_ignores_padding(void)
{
    breath_settings_t a, b; /* Records with different padding and equal fields. */

    memset(&a, 0xFF, sizeof(a));
    memset(&b, 0x00, sizeof(b));
    padding_settings(&a);
    padding_settings(&b);
    CHECK(breath_settings_diff(&a, &b) == 0);
    CHECK(breath_settings_migrate(&a) == false);
    b.off_element_c = -2.0f;
    CHECK(breath_settings_diff(&a, &b) == 0x100);
}

static void test_diff(void)
{
    breath_settings_t a, b; /* Pair. */

    breath_settings_defaults(&a);
    b = a;
    CHECK(breath_settings_diff(&a, &b) == 0);
    b.target_c = 56;
    CHECK(breath_settings_diff(&a, &b) == 0x100);
    b = a;
    b.classes[BREATH_CLASS_PA].heat = false;
    CHECK(breath_settings_diff(&a, &b) == 0x100);
    b = a;
    b.off_element_c = 0.5f;
    CHECK(breath_settings_diff(&a, &b) == 0x100);
    CHECK(breath_settings_diff(NULL, &b) == 0x100);
}

int main(void)
{
    RUN(test_defaults);
    RUN(test_migrate);
    RUN(test_patch_all_fields);
    RUN(test_patch_refuses_ranges);
    RUN(test_patch_wrapper_and_read_only);
    RUN(test_patch_session_h_refused);
    RUN(test_patch_session_h_load);
    RUN(test_json_round_trip);
    RUN(test_diff);
    RUN(test_diff_ignores_padding);
    REPORT();
}
