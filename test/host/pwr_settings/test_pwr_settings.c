/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for the PWR settings codec: defaults, ranges, null, enums, type limits, sparse roundtrip, diff bits,
 * family rejection, atomic failure, the OTA output-setting gate, the ignored Touch preference, a
 * removed protect key that an old stored record or POST may still carry, and the duration-write intent classifier.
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

/** Applies a patch text to s and reports whether the codec accepted it. */
static bool apply(pwr_settings_t *s, const char *text)
{
    char err[96]; /* Refusal text. */

    return patch_text(s, text, err, sizeof(err));
}

static void test_defaults_json_shape(void)
{
    pwr_settings_t s;
    cJSON *root = cJSON_CreateObject(), *pwr, *prot, *node;
    pwr_settings_defaults(&s);
    CHECK(pwr_settings_json(root, &s));
    pwr = cJSON_GetObjectItemCaseSensitive(root, "pwr");
    CHECK(cJSON_IsObject(pwr));
    CHECK(cJSON_GetArraySize(pwr) == 5);
    node = cJSON_GetObjectItemCaseSensitive(pwr, "relay_boot");
    CHECK(cJSON_IsString(node) && strcmp(node->valuestring, "last") == 0);
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(pwr, "usb1_follow")));
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(pwr, "auto_off")));
    node = cJSON_GetObjectItemCaseSensitive(pwr, "countdown_s");
    CHECK(cJSON_IsNumber(node) && node->valuedouble == 60.0);
    /* The retained Touch preference is pruned from the wire: GET /api/settings has no pwr.touch. */
    CHECK(cJSON_GetObjectItemCaseSensitive(pwr, "touch") == NULL);
    prot = cJSON_GetObjectItemCaseSensitive(pwr, "protect");
    CHECK(cJSON_IsObject(prot) && cJSON_GetArraySize(prot) == 5);
    CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(prot, "limit_w")));
    CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(prot, "sustained_w")));
    node = cJSON_GetObjectItemCaseSensitive(prot, "limit_s");
    CHECK(cJSON_IsNumber(node) && node->valuedouble == 30.0);
    node = cJSON_GetObjectItemCaseSensitive(prot, "sustained_min");
    CHECK(cJSON_IsNumber(node) && node->valuedouble == 20.0);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(prot, "meter_fail_off")));
    cJSON_Delete(root);
}

static void test_ranges(void)
{
    pwr_settings_t s;      /* Record under test. */
    pwr_settings_t before; /* Record before a patch that must change nothing. */

    pwr_settings_defaults(&s);
    CHECK(apply(&s, "{\"pwr\":{\"countdown_s\":0}}") && s.countdown_s == 0u); /* The stock loads zero. */
    CHECK(apply(&s, "{\"pwr\":{\"countdown_s\":1}}") && s.countdown_s == 1u);
    CHECK(apply(&s, "{\"pwr\":{\"countdown_s\":86400}}") && s.countdown_s == 86400u);
    CHECK(apply(&s, "{\"pwr\":{\"countdown_s\":4294967295}}") && s.countdown_s == 4294967295u); /* Whole u32 field. */
    CHECK(rejects("{\"pwr\":{\"countdown_s\":4294967296}}"));
    CHECK(rejects("{\"pwr\":{\"countdown_s\":-1}}"));
    /* Contract: a record or POST from before the limits were removed still loads; the keys are dropped, whatever
     * their value. Defect it catches: a pwr section that rejects its two old members. No other test sends them. */
    before = s;
    CHECK(apply(&s, "{\"pwr\":{\"auto_off_bed_c\":0,\"auto_off_nozzle_c\":127}}"));
    CHECK(apply(&s, "{\"pwr\":{\"auto_off_bed_c\":128,\"auto_off_nozzle_c\":-1}}"));
    CHECK(memcmp(&s, &before, sizeof(s)) == 0);
    CHECK(apply(&s, "{\"pwr\":{\"protect\":{\"limit_s\":5}}}") && s.protect.limit_s == 5);
    CHECK(apply(&s, "{\"pwr\":{\"protect\":{\"limit_s\":600}}}") && s.protect.limit_s == 600);
    CHECK(rejects("{\"pwr\":{\"protect\":{\"limit_s\":4}}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"limit_s\":601}}}"));
    CHECK(apply(&s, "{\"pwr\":{\"protect\":{\"sustained_min\":1}}}") && s.protect.sustained_min == 1);
    CHECK(apply(&s, "{\"pwr\":{\"protect\":{\"sustained_min\":240}}}") && s.protect.sustained_min == 240);
    CHECK(rejects("{\"pwr\":{\"protect\":{\"sustained_min\":0}}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"sustained_min\":241}}}"));
}

/* Contract: a stored record or POST from before the fixed P8 delay may still carry meter_fail_min. The key is
 * ignored whatever its value or type, on the patch path and on the load path, and the protect members next to it
 * (limit_s, sustained_min) still apply and survive a reserialization and a reload.
 * Defect it catches: a decoder that rejects the old key, so a device refuses to load its own record, or a load that
 * stops at that member. No other test sends the key. The written member set and the full-record round trip are covered
 * by test_defaults_json_shape and test_sparse_patch_and_roundtrip, so this test only adds the legacy-key path. */
static void test_removed_meter_fail_min_ignored(void)
{
    pwr_settings_t s, def, back; /* Record under test, defaults, reloaded record. */
    char err[96];                /* Refusal text. */
    cJSON *root;                 /* Legacy document or encoded record. */
    cJSON *parsed;               /* Reparsed document. */
    char *text;                  /* Encoded text. */

    pwr_settings_defaults(&def);
    /* A number and a string are both accepted and change nothing. */
    s = def;
    CHECK(patch_text(&s, "{\"pwr\":{\"protect\":{\"meter_fail_min\":999}}}", err, sizeof(err)));
    CHECK(memcmp(&s, &def, sizeof(s)) == 0);
    CHECK(patch_text(&s, "{\"pwr\":{\"protect\":{\"meter_fail_min\":\"x\"}}}", err, sizeof(err)));
    CHECK(memcmp(&s, &def, sizeof(s)) == 0);
    /* The load path applies the same rule, and the other members of the object still apply. */
    s = def;
    root = J("{\"pwr\":{\"protect\":{\"meter_fail_min\":\"x\",\"limit_s\":45,\"sustained_min\":90}}}");
    CHECK(pwr_settings_patch(&s, root, true, err, sizeof(err)));
    CHECK(s.protect.limit_s == 45 && s.protect.sustained_min == 90);
    cJSON_Delete(root);
    /* The supported values beside the ignored key survive a reserialization and a reload. */
    root = cJSON_CreateObject();
    CHECK(pwr_settings_json(root, &s));
    text = cJSON_PrintUnformatted(root);
    parsed = J(text);
    back = def;
    CHECK(pwr_settings_patch(&back, parsed, true, err, sizeof(err)));
    CHECK(back.protect.limit_s == 45 && back.protect.sustained_min == 90);
    free(text);
    cJSON_Delete(parsed);
    cJSON_Delete(root);
}

/* Contract: a protection power limit accepts 10 to 3000 W as a whole number or a fraction, and null turns it off
 * again. Defect it catches: a clamp or a round of an accepted value, a bound that is off by one, or a null that keeps
 * the old limit. Why no stronger test covers it: the power limits are the only fractional settings and the only ones
 * where null is a value. */
static void test_limit_w_null_and_bounds(void)
{
    pwr_settings_t s;
    char err[96];
    pwr_settings_defaults(&s);
    CHECK(patch_text(&s, "{\"pwr\":{\"protect\":{\"limit_w\":10}}}", err, sizeof(err)) && s.protect.limit_w == 10.0);
    CHECK(patch_text(&s, "{\"pwr\":{\"protect\":{\"limit_w\":3000}}}", err, sizeof(err)) && s.protect.limit_w == 3000.0);
    CHECK(patch_text(&s, "{\"pwr\":{\"protect\":{\"limit_w\":550.5}}}", err, sizeof(err)) && s.protect.limit_w == 550.5);
    CHECK(rejects("{\"pwr\":{\"protect\":{\"limit_w\":9.99}}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"limit_w\":3000.01}}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"limit_w\":0}}}"));
    CHECK(rejects("{\"pwr\":{\"protect\":{\"limit_w\":-100}}}"));
    pwr_settings_defaults(&s);
    CHECK(patch_text(&s, "{\"pwr\":{\"protect\":{\"sustained_w\":10}}}", err, sizeof(err)) && s.protect.sustained_w == 10.0);
    CHECK(patch_text(&s, "{\"pwr\":{\"protect\":{\"sustained_w\":3000}}}", err, sizeof(err)) && s.protect.sustained_w == 3000.0);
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

/* Contract: a sparse patch changes only its named members, a stored Touch preference is validated but ignored and
 * pruned on the next save, and a record with every stored field set survives a serialize, parse, and re-patch
 * identical. Defect it catches: a patch that resets an unnamed field, a nested object member that changes behavior,
 * a codec that loses a value on the way out and back, or a preference that survives the save.
 * Why no stronger test covers it: this is the only test of the whole-record round trip; test_diff_bits owns the
 * change mask per field. */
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
    /* The retained Touch preference validates but changes nothing and reports no change group. */
    CHECK(patch_text(&s, "{\"pwr\":{\"touch\":{\"link_priority\":\"touch\"}}}", err, sizeof(err)));
    CHECK(s.link_priority == PWR_LINK_WIFI && s.countdown_s == 120 && s.protect.limit_w == 900);
    CHECK(pwr_settings_diff(&def, &s) == PWR_CHG_POWER);
    CHECK(patch_text(&s, "{\"pwr\":{\"touch\":{\"link_priority\":\"wifi\"}}}", err, sizeof(err)));
    CHECK(pwr_settings_diff(&def, &s) == PWR_CHG_POWER);
    /* Set every stored field, serialize, parse, patch onto defaults: identical, with the preference pruned. */
    s.relay_boot = PWR_BOOT_OFF;
    s.usb1_follow = true;
    s.auto_off = true;
    s.countdown_s = 86400;
    s.protect.limit_w = 1234.5;
    s.protect.limit_s = 600;
    s.protect.sustained_w = 10;
    s.protect.sustained_min = 240;
    s.protect.meter_fail_off = false;
    root = cJSON_CreateObject();
    CHECK(pwr_settings_json(root, &s));
    CHECK(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(root, "pwr"), "touch") == NULL);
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
    /* The retained Touch preference reports no change group. */
    b = a; b.link_priority = PWR_LINK_TOUCH;
    CHECK(pwr_settings_diff(&a, &b) == 0);
    b.countdown_s = 70;
    CHECK(pwr_settings_diff(&a, &b) == PWR_CHG_POWER);
    CHECK(PWR_CHG_POWER == (1u << 6) && PWR_CHG_TOUCH == (1u << 7));
}

/* Contract: an output setting or countdown duration change is refused while OTA runs and passes without OTA; another
 * change passes during OTA. Defect it catches: admitting an output or duration change during an upload. Why no stronger test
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
    cand = cur; cand.countdown_s = 600;
    CHECK(!pwr_settings_ota_admit(&cur, &cand, true, err, sizeof(err)));
    /* Protection limits, diagnostics fields, and the Touch preference pass. */
    cand = cur; cand.protect.limit_w = 700; cand.protect.limit_s = 50; cand.protect.sustained_w = 300;
    cand.protect.sustained_min = 10; cand.protect.meter_fail_off = false;
    CHECK(pwr_settings_ota_admit(&cur, &cand, true, err, sizeof(err)));
    cand = cur; cand.link_priority = PWR_LINK_TOUCH;
    CHECK(pwr_settings_ota_admit(&cur, &cand, true, err, sizeof(err)));
    /* An unchanged output setting at its non-default value passes. */
    cur.usb1_follow = true;
    cand = cur;
    CHECK(pwr_settings_ota_admit(&cur, &cand, true, err, sizeof(err)));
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

/* Contract: a patch that carries a numeric pwr.countdown_s is an explicit duration write, also for an unchanged value,
 * and returns intent bit 1 so the owner reloads the shown time left; any other patch returns 0. Defect it catches: a
 * classifier that reads the member at the wrong path, accepts a non-numeric value, or returns 0 for a write of the
 * stored value, so the Touch and the web keep showing a stale time left. Why no stronger test covers it: the owner reload
 * runs in pwr_control.c; pwr_credentials proves the store hands this classifier the parsed patch. */
static void test_intent(void)
{
    static const struct {
        const char *doc;   /**< Patch document. */
        uint32_t intent;   /**< Expected intent. */
    } rows[] = {
        {"{\"pwr\":{\"countdown_s\":60}}", 1u},
        {"{\"pwr\":{\"countdown_s\":0}}", 1u},
        {"{\"pwr\":{\"countdown_s\":60,\"auto_off\":true}}", 1u},
        {"{\"pwr\":{\"auto_off\":true}}", 0u},
        {"{\"pwr\":{\"countdown_s\":\"60\"}}", 0u},
        {"{\"pwr\":{\"countdown_s\":null}}", 0u},
        {"{\"countdown_s\":60}", 0u},
        {"{\"pwr\":null}", 0u},
        {"{}", 0u},
    };
    size_t i; /* Row index. */

    for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        cJSON *root = J(rows[i].doc); /* Parsed patch. */

        CHECK(pwr_settings_intent(root) == rows[i].intent);
        cJSON_Delete(root);
    }
    CHECK(pwr_settings_intent(NULL) == 0u);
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
    RUN(test_ota_gate);
    RUN(test_migrate_reset);
    RUN(test_load_path_same_rules);
    RUN(test_intent);
    REPORT();
}
