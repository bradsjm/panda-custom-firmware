/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for the PWR settings codec: defaults, ranges, null, enums, type limits, sparse roundtrip, diff bits,
 * family rejection, atomic failure, the OTA output-setting gate, the Touch preference (stored, no radio), and a
 * removed protect key that an old stored record or POST may still carry.
 *
 * Contract: pwr.countdown_s is the stock full-u32 duration (P8): 0 and UINT32_MAX are valid, a value outside the
 * field and a negative number are refused, and a rejected patch keeps the previous record byte-identical.
 * Defect these tests catch: the removed 1..86400 clamp that would refuse the stock value 0 or a Touch u32 write, or a
 * partial update after a rejected field. Why no stronger test covers it: JSON storage and the settings store need
 * ESP-IDF flash; this codec is the shared validation layer that every writer uses. */
#include <string.h>

#include "pwr_settings.h"
#include "pwr_test.h"

/* Parses text or fails the test run. */
static cJSON *J(const char *text)
{
    cJSON *j = cJSON_Parse(text);
    if (j == NULL) {
        printf("FAIL bad test JSON: %s\n", text);
        exit(1);
    }
    return j;
}

/* Applies a patch text to s. Returns the codec result and the message in err. */
static bool patch_text(pwr_settings_t *s, const char *text, char *err, size_t n)
{
    cJSON *root = J(text);
    bool ok;
    err[0] = '\0';
    ok = pwr_settings_patch(s, root, false, err, n);
    cJSON_Delete(root);
    return ok;
}

/* Returns true when the pwr patch text is rejected and s stays byte-identical. */
static bool rejects(const char *text)
{
    pwr_settings_t s, before;
    char err[96];
    pwr_settings_defaults(&s);
    before = s;
    if (patch_text(&s, text, err, sizeof(err))) {
        printf("  accepted: %s\n", text);
        return false;
    }
    if (err[0] == '\0') {
        printf("  empty error: %s\n", text);
        return false;
    }
    return memcmp(&s, &before, sizeof(s)) == 0;
}

static bool accepts(const char *text)
{
    pwr_settings_t s;
    char err[96];
    pwr_settings_defaults(&s);
    if (!patch_text(&s, text, err, sizeof(err))) {
        printf("  rejected: %s (%s)\n", text, err);
        return false;
    }
    return true;
}

static void test_defaults(void)
{
    pwr_settings_t s;
    pwr_settings_defaults(&s);
    CHECK(s.relay_boot == PWR_BOOT_LAST);
    CHECK(!s.usb1_follow && !s.auto_off);
    CHECK(s.countdown_s == 60);
    CHECK(s.link_priority == PWR_LINK_WIFI);
    CHECK(s.protect.limit_w == 0 && s.protect.sustained_w == 0);
    CHECK(s.protect.limit_s == 30 && s.protect.sustained_min == 20);
    CHECK(s.protect.meter_fail_off);
}

static void test_defaults_json_shape(void)
{
    pwr_settings_t s;
    cJSON *root = cJSON_CreateObject(), *pwr, *prot;
    char *text;
    pwr_settings_defaults(&s);
    CHECK(pwr_settings_json(root, &s));
    pwr = cJSON_GetObjectItemCaseSensitive(root, "pwr");
    CHECK(cJSON_IsObject(pwr));
    CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(pwr, "relay_boot")->valuestring, "last") == 0);
    prot = cJSON_GetObjectItemCaseSensitive(pwr, "protect");
    CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(prot, "limit_w")));
    CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(prot, "sustained_w")));
    CHECK(cJSON_GetObjectItemCaseSensitive(prot, "limit_s")->valueint == 30);
    CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(pwr, "touch"), "link_priority")->valuestring, "wifi") == 0);
    text = cJSON_PrintUnformatted(root);
    CHECK(strcmp(text,
                 "{\"pwr\":{\"relay_boot\":\"last\",\"usb1_follow\":false,\"auto_off\":false,\"countdown_s\":60,"
                 "\"touch\":{\"link_priority\":\"wifi\"},"
                 "\"protect\":{\"limit_w\":null,\"limit_s\":30,\"sustained_w\":null,\"sustained_min\":20,"
                 "\"meter_fail_off\":true}}}") == 0);
    free(text);
    cJSON_Delete(root);
}

static void test_ranges(void)
{
    CHECK(accepts("{\"pwr\":{\"countdown_s\":0}}"));           /* The stock loads zero and shows zero. */
    CHECK(accepts("{\"pwr\":{\"countdown_s\":1}}"));
    CHECK(accepts("{\"pwr\":{\"countdown_s\":86400}}"));
    CHECK(accepts("{\"pwr\":{\"countdown_s\":4294967295}}"));  /* The whole stock u32 field. */
    CHECK(rejects("{\"pwr\":{\"countdown_s\":4294967296}}"));
    CHECK(rejects("{\"pwr\":{\"countdown_s\":-1}}"));
    /* Contract: a record or POST from before the limits were removed still loads; the keys are dropped, whatever
     * their value. Defect it catches: a pwr section that rejects its two old members. No other test sends them. */
    CHECK(accepts("{\"pwr\":{\"auto_off_bed_c\":0,\"auto_off_nozzle_c\":127}}"));
    CHECK(accepts("{\"pwr\":{\"auto_off_bed_c\":128,\"auto_off_nozzle_c\":-1}}"));
    CHECK(accepts("{\"pwr\":{\"protect\":{\"limit_s\":5}}}"));
    CHECK(accepts("{\"pwr\":{\"protect\":{\"limit_s\":600}}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"limit_s\":4}}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"limit_s\":601}}}"));
    CHECK(accepts("{\"pwr\":{\"protect\":{\"sustained_min\":1}}}"));
    CHECK(accepts("{\"pwr\":{\"protect\":{\"sustained_min\":240}}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"sustained_min\":0}}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"sustained_min\":241}}}"));
}

/* Contract: a stored record or POST from before the fixed P8 delay may still carry meter_fail_min. The key is
 * ignored whatever its value or type, and the output never writes it back. Defect it catches: a decoder that
 * rejects the old key, so a device refuses to load its own record, or a writer that emits the removed key.
 * No other test sends the key on both the patch and the load path. */
static void test_removed_meter_fail_min_ignored(void)
{
    pwr_settings_t s, def;
    char err[96];
    cJSON *root, *parsed, *stored;
    char *text;

    pwr_settings_defaults(&def);
    /* A number and a string are both accepted and change nothing. */
    s = def;
    CHECK(patch_text(&s, "{\"pwr\":{\"protect\":{\"meter_fail_min\":999}}}", err, sizeof(err)));
    CHECK(memcmp(&s, &def, sizeof(s)) == 0);
    CHECK(patch_text(&s, "{\"pwr\":{\"protect\":{\"meter_fail_min\":\"x\"}}}", err, sizeof(err)));
    CHECK(memcmp(&s, &def, sizeof(s)) == 0);
    /* The load path applies the same rule, and the other members of the object still apply. */
    s = def;
    stored = J("{\"pwr\":{\"protect\":{\"meter_fail_min\":\"x\",\"limit_s\":45}}}");
    CHECK(pwr_settings_patch(&s, stored, true, err, sizeof(err)));
    CHECK(s.protect.limit_s == 45);
    cJSON_Delete(stored);
    /* The serialized record has no meter_fail_min key. */
    root = cJSON_CreateObject();
    CHECK(pwr_settings_json(root, &s));
    text = cJSON_PrintUnformatted(root);
    CHECK(strstr(text, "meter_fail_min") == NULL);
    parsed = J(text);
    CHECK(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(parsed, "pwr"), "protect"), "meter_fail_min") == NULL);
    free(text);
    cJSON_Delete(parsed);
    cJSON_Delete(root);
}

static void test_limit_w_null_and_bounds(void)
{
    pwr_settings_t s;
    char err[96];
    CHECK(accepts("{\"pwr\":{\"protect\":{\"limit_w\":10}}}"));
    CHECK(accepts("{\"pwr\":{\"protect\":{\"limit_w\":3000}}}"));
    CHECK(accepts("{\"pwr\":{\"protect\":{\"limit_w\":550.5}}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"limit_w\":9.99}}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"limit_w\":3000.01}}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"limit_w\":0}}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"limit_w\":-100}}}"));
    CHECK(accepts("{\"pwr\":{\"protect\":{\"sustained_w\":10}}}"));
    CHECK(accepts("{\"pwr\":{\"protect\":{\"sustained_w\":3000}}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"sustained_w\":9}}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"sustained_w\":3001}}}"));
    /* null turns a check off again. */
    pwr_settings_defaults(&s);
    CHECK(patch_text(&s, "{\"pwr\":{\"protect\":{\"limit_w\":800,\"sustained_w\":400}}}", err, sizeof(err)));
    CHECK(s.protect.limit_w == 800 && s.protect.sustained_w == 400);
    CHECK(patch_text(&s, "{\"pwr\":{\"protect\":{\"limit_w\":null}}}", err, sizeof(err)));
    CHECK(s.protect.limit_w == 0 && s.protect.sustained_w == 400);
    CHECK(patch_text(&s, "{\"pwr\":{\"protect\":{\"sustained_w\":null}}}", err, sizeof(err)));
    CHECK(s.protect.sustained_w == 0);
}

static void test_enums(void)
{
    pwr_settings_t s;
    char err[96];
    pwr_settings_defaults(&s);
    CHECK(patch_text(&s, "{\"pwr\":{\"relay_boot\":\"off\"}}", err, sizeof(err)) && s.relay_boot == PWR_BOOT_OFF);
    CHECK(patch_text(&s, "{\"pwr\":{\"relay_boot\":\"on\"}}", err, sizeof(err)) && s.relay_boot == PWR_BOOT_ON);
    CHECK(patch_text(&s, "{\"pwr\":{\"relay_boot\":\"last\"}}", err, sizeof(err)) && s.relay_boot == PWR_BOOT_LAST);
    CHECK(rejects("{\"pwr\":{\"relay_boot\":\"Last\"}}"));
    CHECK(rejects("{\"pwr\":{\"relay_boot\":\"\"}}"));
    CHECK(rejects("{\"pwr\":{\"relay_boot\":1}}"));
    CHECK(rejects("{\"pwr\":{\"relay_boot\":null}}"));
    CHECK(rejects("{\"pwr\":{\"touch\":{\"link_priority\":\"both\"}}}"));
    CHECK(rejects("{\"pwr\":{\"touch\":{\"link_priority\":true}}}"));
}

static void test_type_limits(void)
{
    cJSON *root;
    pwr_settings_t s, before;
    char err[96];
    CHECK(rejects("{\"pwr\":{\"countdown_s\":\"60\"}}"));
    CHECK(rejects("{\"pwr\":{\"countdown_s\":true}}"));
    CHECK(rejects("{\"pwr\":{\"countdown_s\":null}}"));
    CHECK(rejects("{\"pwr\":{\"countdown_s\":60.5}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"limit_s\":30.2}}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"sustained_min\":2.5}}}"));
    CHECK(rejects("{\"pwr\":{\"usb1_follow\":1}}"));
    CHECK(rejects("{\"pwr\":{\"auto_off\":\"true\"}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"meter_fail_off\":0}}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"limit_w\":\"500\"}}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"limit_w\":true}}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"limit_w\":[500]}}}"));
    /* NaN and Inf: cJSON parses 1e999 to Inf, and a NaN can only come from code. */
    CHECK(rejects("{\"pwr\":{\"protect\":{\"limit_w\":1e999}}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"limit_w\":-1e999}}}"));
    CHECK(rejects("{\"pwr\":{\"countdown_s\":1e999}}"));
    root = J("{\"pwr\":{\"countdown_s\":60,\"protect\":{\"limit_w\":500}}}");
    cJSON_ReplaceItemInObject(cJSON_GetObjectItemCaseSensitive(root, "pwr"), "countdown_s", cJSON_CreateNumber(NAN));
    pwr_settings_defaults(&s);
    before = s;
    CHECK(!pwr_settings_patch(&s, root, false, err, sizeof(err)));
    CHECK(memcmp(&s, &before, sizeof(s)) == 0);
    cJSON_ReplaceItemInObject(cJSON_GetObjectItemCaseSensitive(root, "pwr"), "countdown_s", cJSON_CreateNumber(60));
    cJSON_ReplaceItemInObject(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(root, "pwr"), "protect"), "limit_w", cJSON_CreateNumber(NAN));
    CHECK(!pwr_settings_patch(&s, root, false, err, sizeof(err)));
    CHECK(memcmp(&s, &before, sizeof(s)) == 0);
    cJSON_Delete(root);
}

static void test_malformed_sections(void)
{
    CHECK(rejects("{\"pwr\":null}"));
    CHECK(rejects("{\"pwr\":5}"));
    CHECK(rejects("{\"pwr\":\"x\"}"));
    CHECK(rejects("{\"pwr\":[]}"));
    CHECK(rejects("{\"pwr\":{\"touch\":5}}"));
    CHECK(rejects("{\"pwr\":{\"touch\":[]}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":\"on\"}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":null}}"));
    CHECK(accepts("{\"pwr\":{}}"));
    CHECK(accepts("{\"pwr\":{\"touch\":{},\"protect\":{}}}"));
    /* Unknown members inside pwr and other root members are ignored: no generic strict-key policy. */
    CHECK(accepts("{\"pwr\":{\"future_key\":1}}"));
    CHECK(accepts("{\"unknown_root\":1}"));
}

/* Contract: a patch with one invalid member is refused and changes nothing. Defect it catches: a partial
 * apply that keeps the valid fields before the invalid one fails. Why no stronger test covers it: the range
 * and sparse-patch tests use one field at a time. The checks are the rejection result, the unchanged bytes,
 * and a non-empty error; the error wording is not asserted. */
static void test_no_partial_update(void)
{
    pwr_settings_t s, before;
    char err[96];
    pwr_settings_defaults(&s);
    before = s;
    /* The first fields are valid; the last one is not. Nothing may change. */
    CHECK(!patch_text(&s, "{\"pwr\":{\"relay_boot\":\"on\",\"usb1_follow\":true,\"countdown_s\":99,\"touch\":{\"link_priority\":\"touch\"},"
                          "\"protect\":{\"limit_w\":700,\"limit_s\":40,\"sustained_min\":0}}}", err, sizeof(err)));
    CHECK(memcmp(&s, &before, sizeof(s)) == 0);
    CHECK(err[0] != '\0');
}

static void test_sparse_patch_and_roundtrip(void)
{
    pwr_settings_t s, back, def;
    char err[96];
    cJSON *root, *parsed;
    char *text;
    pwr_settings_defaults(&def);
    pwr_settings_defaults(&s);
    /* A sparse patch changes only what it names. */
    CHECK(patch_text(&s, "{\"pwr\":{\"countdown_s\":120,\"protect\":{\"limit_w\":900}}}", err, sizeof(err)));
    CHECK(s.countdown_s == 120 && s.protect.limit_w == 900);
    CHECK(s.relay_boot == PWR_BOOT_LAST && s.protect.limit_s == 30 && s.protect.sustained_min == 20);
    /* Set every field, serialize, parse, patch onto defaults: identical. */
    s.relay_boot = PWR_BOOT_OFF;
    s.usb1_follow = true;
    s.auto_off = true;
    s.countdown_s = 86400;
    s.link_priority = PWR_LINK_TOUCH;
    s.protect.limit_w = 1234.5;
    s.protect.limit_s = 600;
    s.protect.sustained_w = 10;
    s.protect.sustained_min = 240;
    s.protect.meter_fail_off = false;
    root = cJSON_CreateObject();
    CHECK(pwr_settings_json(root, &s));
    text = cJSON_PrintUnformatted(root);
    parsed = J(text);
    back = def;
    CHECK(pwr_settings_patch(&back, parsed, true, err, sizeof(err)));
    CHECK(memcmp(&back, &s, sizeof(s)) == 0);
    CHECK(pwr_settings_diff(&back, &s) == 0);
    free(text);
    cJSON_Delete(parsed);
    cJSON_Delete(root);
}

static void test_diff_bits(void)
{
    pwr_settings_t a, b;
    pwr_settings_defaults(&a);
    b = a;
    CHECK(pwr_settings_diff(&a, &b) == 0);
    b.relay_boot = PWR_BOOT_ON;
    CHECK(pwr_settings_diff(&a, &b) == PWR_CHG_POWER);
    b = a; b.usb1_follow = true;
    CHECK(pwr_settings_diff(&a, &b) == PWR_CHG_POWER);
    b = a; b.auto_off = true;
    CHECK(pwr_settings_diff(&a, &b) == PWR_CHG_POWER);
    b = a; b.countdown_s = 61;
    CHECK(pwr_settings_diff(&a, &b) == PWR_CHG_POWER);
    b = a; b.protect.limit_w = 100;
    CHECK(pwr_settings_diff(&a, &b) == PWR_CHG_POWER);
    b = a; b.protect.limit_s = 31;
    CHECK(pwr_settings_diff(&a, &b) == PWR_CHG_POWER);
    b = a; b.protect.sustained_w = 100;
    CHECK(pwr_settings_diff(&a, &b) == PWR_CHG_POWER);
    b = a; b.protect.sustained_min = 21;
    CHECK(pwr_settings_diff(&a, &b) == PWR_CHG_POWER);
    b = a; b.protect.meter_fail_off = false; /* Differs from the default. */
    CHECK(pwr_settings_diff(&a, &b) == PWR_CHG_POWER);
    /* Touch preference only. */
    b = a; b.link_priority = PWR_LINK_TOUCH;
    CHECK(pwr_settings_diff(&a, &b) == PWR_CHG_TOUCH);
    b.countdown_s = 70;
    CHECK(pwr_settings_diff(&a, &b) == (PWR_CHG_POWER | PWR_CHG_TOUCH));
    CHECK(PWR_CHG_POWER == (1u << 6) && PWR_CHG_TOUCH == (1u << 7));
}

/* Contract: a document that names another product family is refused, while a document without foreign
 * keys passes. Defect it catches: a settings apply that accepts a foreign family's keys. Why no stronger
 * test covers it: this is the only caller of pwr_settings_reject_foreign. The checks are the boolean
 * results and the NULL-buffer safety; the error wording is not asserted. */
static void test_family_rejection(void)
{
    const char *docs[] = {
        "{\"light\":{}}", "{\"light\":null}", "{\"light\":{\"power\":true}}", "{\"source\":\"none\"}",
        "{\"source\":null}", "{\"printer\":{}}", "{\"printer\":null}", "{\"printer\":{\"ip\":\"1.2.3.4\"}}",
        "{\"pwr\":{},\"light\":{}}", "{\"wifi\":{},\"pwr\":{\"countdown_s\":5},\"printer\":{}}",
    };
    char err[96];
    size_t i;
    for (i = 0; i < sizeof(docs) / sizeof(docs[0]); i++) {
        cJSON *root = J(docs[i]);
        err[0] = '\0';
        CHECK(!pwr_settings_reject_foreign(root, err, sizeof(err)));
        cJSON_Delete(root);
    }
    /* Documents without the foreign keys pass, including unknown ones. */
    {
        cJSON *root = J("{\"v\":1,\"device\":{},\"wifi\":{},\"ha\":{},\"pwr\":{},\"unknown\":3}");
        CHECK(pwr_settings_reject_foreign(root, err, sizeof(err)));
        cJSON_Delete(root);
    }
    {
        cJSON *root = J("{\"light\":{}}");
        CHECK(!pwr_settings_reject_foreign(root, NULL, 0)); /* A NULL error buffer is safe. */
        cJSON_Delete(root);
    }
}

/* Contract: an output setting change is refused while OTA runs and passes without OTA; a non-output change
 * passes during OTA. Defect it catches: admitting an output change during an upload. Why no stronger test
 * covers it: pwr_settings_patch is the only other validation path and it has no OTA state. */
static void test_ota_gate(void)
{
    pwr_settings_t cur, cand;
    char err[96];
    pwr_settings_defaults(&cur);
    cand = cur;
    CHECK(pwr_settings_ota_admit(&cur, &cand, true, err, sizeof(err)));
    cand.usb1_follow = true;
    CHECK(!pwr_settings_ota_admit(&cur, &cand, true, err, sizeof(err)));
    CHECK(pwr_settings_ota_admit(&cur, &cand, false, err, sizeof(err)));
    cand = cur; cand.auto_off = true;
    CHECK(!pwr_settings_ota_admit(&cur, &cand, true, err, sizeof(err)));
    cand = cur; cand.relay_boot = PWR_BOOT_OFF;
    CHECK(!pwr_settings_ota_admit(&cur, &cand, true, err, sizeof(err)));
    /* Protection limits, diagnostics fields, the countdown duration, and the Touch preference pass. */
    cand = cur; cand.protect.limit_w = 700; cand.protect.limit_s = 50; cand.protect.sustained_w = 300;
    cand.protect.sustained_min = 10; cand.protect.meter_fail_off = false;
    CHECK(pwr_settings_ota_admit(&cur, &cand, true, err, sizeof(err)));
    cand = cur; cand.countdown_s = 600; cand.link_priority = PWR_LINK_TOUCH;
    CHECK(pwr_settings_ota_admit(&cur, &cand, true, err, sizeof(err)));
    /* An unchanged output setting at its non-default value passes. */
    cur.usb1_follow = true;
    cand = cur;
    CHECK(pwr_settings_ota_admit(&cur, &cand, true, err, sizeof(err)));
}

static void test_touch_preference_no_radio(void)
{
    pwr_settings_t s, def;
    char err[96];
    cJSON *root, *parsed;
    char *text;
    pwr_settings_defaults(&def);
    s = def;
    CHECK(patch_text(&s, "{\"pwr\":{\"touch\":{\"link_priority\":\"touch\"}}}", err, sizeof(err)));
    CHECK(s.link_priority == PWR_LINK_TOUCH);
    CHECK(pwr_settings_diff(&def, &s) == PWR_CHG_TOUCH);
    root = cJSON_CreateObject();
    CHECK(pwr_settings_json(root, &s));
    text = cJSON_PrintUnformatted(root);
    CHECK(strstr(text, "\"link_priority\":\"touch\"") != NULL);
    parsed = J(text);
    def.link_priority = PWR_LINK_WIFI;
    CHECK(pwr_settings_patch(&def, parsed, true, err, sizeof(err)) && def.link_priority == PWR_LINK_TOUCH);
    free(text);
    cJSON_Delete(parsed);
    cJSON_Delete(root);
}

static void test_migrate_reset(void)
{
    pwr_settings_t s, def, before;
    pwr_settings_defaults(&def);
    s = def;
    s.countdown_s = 5;
    s.protect.limit_w = 200;
    before = s;
    CHECK(!pwr_settings_migrate(&s));
    CHECK(memcmp(&s, &before, sizeof(s)) == 0);
    pwr_settings_reset(&s);
    CHECK(memcmp(&s, &def, sizeof(s)) == 0);
}

static void test_load_path_same_rules(void)
{
    pwr_settings_t s;
    char err[96];
    cJSON *bad = J("{\"pwr\":{\"countdown_s\":4294967296}}");
    cJSON *good = J("{\"pwr\":{\"countdown_s\":7}}");
    pwr_settings_defaults(&s);
    CHECK(!pwr_settings_patch(&s, bad, true, err, sizeof(err)) && s.countdown_s == 60);
    CHECK(pwr_settings_patch(&s, good, true, err, sizeof(err)) && s.countdown_s == 7);
    cJSON_Delete(bad);
    cJSON_Delete(good);
}

int main(void)
{
    RUN(test_defaults);
    RUN(test_defaults_json_shape);
    RUN(test_ranges);
    RUN(test_removed_meter_fail_min_ignored);
    RUN(test_limit_w_null_and_bounds);
    RUN(test_enums);
    RUN(test_type_limits);
    RUN(test_malformed_sections);
    RUN(test_no_partial_update);
    RUN(test_sparse_patch_and_roundtrip);
    RUN(test_diff_bits);
    RUN(test_family_rejection);
    RUN(test_ota_gate);
    RUN(test_touch_preference_no_radio);
    RUN(test_migrate_reset);
    RUN(test_load_path_same_rules);
    REPORT();
}
