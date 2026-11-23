/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host tests for pd_settings.c, pd_settings_codec.c, and pd_printer_settings.c built as a heater product
// (PD_FAMILY_HEATER).
//
// Contract: pd.h "Settings", system contract 7.1, and system contract 10.3. The heater settings document holds the
// members version, device, wifi, ha, source, printer, and heater, in that order. The source accepts Bambu or none
// only; a Home Assistant or DDP source is refused. A printer binding applies and reports PD_CHG_PRINTER, a source
// change reports PD_CHG_SOURCE, a heater patch reports PD_CHG_HEATER, and a plain device, wifi, or ha patch reports
// only its own core group. The factory defaults take the product descriptor and the shared printer defaults. The
// stored record of a worst-case record fits the heater bound of 3072 bytes.
// Defect: the heater hook refused source and printer as foreign members and ran the heater codec on every root, so a
// plain device, wifi, or ha patch failed. The heater document emitted no source or printer member, so a binding
// patch had no effect and its change bits were missing. The shared printer patch ignored a "source" nested inside
// the printer section, so the heater disconnect payload of amendment U10 changed nothing (U-5). Nothing proved the
// 3072-byte stored-record bound.
// Why no stronger test exists: test/host/settings builds only the light and power families. This suite links the real
// product hooks of products/breath/main/breath_ext.c, so it covers the core dispatch, the atomic validation, the
// heater document shape, the shared printer settings, and the refusal list together. No device or real flash is
// available here, so the record bound is proven by serializing a worst-case record, not by an NVS write on hardware.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "breath_native_json.h"
#include "breath_settings.h"
#include "pd_ext.h"

#include "pd_settings.c"

// Heater probe descriptor of products/breath/main/app_main.c: no light or power fields, no button task, no diagnostics.
static const pd_product_t k_product = {
    .family = PD_FAMILY_ID_HEATER, .name = "Panda Breath", .model = "Panda Breath",
    .stock_project = "panda_breath", .stock_project_alt = NULL,
    .hostname_default = "pandabreath", .ap_ssid_prefix = "PandaBreath-", .ha_id = "panda_breath",
    .ha_origin_name = "Panda Breath firmware", .ha_origin_url = "https://github.com/bradsjm/panda-custom-firmware",
    .button_gpio = -1, .diagnostics = false,
};

// Stub of the printer snapshot copy: this suite checks settings, not the state document.
void pd_printer_get(pd_printer_snapshot_t *out) { memset(out, 0, sizeof(*out)); }
// Stub of the sharing status copy: this suite checks settings, not the state document.
void pd_relay_status(pd_relay_status_t *out) { memset(out, 0, sizeof(*out)); }
// Stub of the state serializers: test/host/breath_native covers them.
bool breath_native_printer_json(cJSON *root, const pd_settings_t *settings, const breath_snapshot_t *snap,
                                const pd_printer_snapshot_t *printer, const pd_relay_status_t *relay, int64_t now_us)
{
    (void)root; (void)settings; (void)snap; (void)printer; (void)relay; (void)now_us; return true;
}
// Stub of the heater state serializer.
bool breath_native_heater_json(cJSON *root, const breath_settings_t *settings, const breath_snapshot_t *snap) { (void)root; (void)settings; (void)snap; return true; }

// Settings change hook that pd_app.c implements in the firmware.
static uint32_t g_cb_mask, g_cb_count;

// Number of checks and failures so far.
static int g_checks, g_failed;

#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

const pd_product_t *pd_product(void) { return &k_product; }

void pd_settings_changed(uint32_t mask) { g_cb_mask = mask; g_cb_count++; }

// The settings hooks come from products/breath/main/breath_ext.c with the real breath_settings.c and breath_policy.c,
// linked by run.sh. The owner, OTA, printer-start, printer-apply, and snapshot calls are stubbed below, because the
// settings path never reaches them.
esp_err_t breath_control_start(void) { return ESP_OK; }
void breath_control_ota(bool active) { (void)active; }
esp_err_t pd_printer_start(void) { return ESP_OK; }
void pd_printer_apply(uint32_t mask) { (void)mask; }
void breath_control_snapshot(breath_snapshot_t *out) { memset(out, 0, sizeof(*out)); }
void breath_control_capture(breath_snapshot_t *snapshot, pd_printer_snapshot_t *printer, pd_relay_status_t *relay)
{
    memset(snapshot, 0, sizeof(*snapshot));
    memset(printer, 0, sizeof(*printer));
    memset(relay, 0, sizeof(*relay));
}

// Simulates a restart: forgets the in-memory record and loads from the fake flash again.
static void reboot(void)
{
    s_lock = NULL;
    s_dirty = false;
    CHECK(pd_settings_init() == ESP_OK);
}

// Applies a patch without a flash write, the way the HA debounce path does.
static esp_err_t apply(const char *json, uint32_t *mask, char *err, size_t err_len)
{
    return pd_settings_apply_json(json, strlen(json), false, mask, err, err_len);
}

// Returns true when the JSON root holds exactly the named members, in order, and nothing else.
static bool root_keys_are(const char *json, const char *const *keys, size_t n)
{
    cJSON *root = cJSON_Parse(json); // Parsed document.
    cJSON *member;                   // Current root member.
    size_t i = 0;                    // Index of the next expected name.
    bool ok = root != NULL;

    if (ok) {
        for (member = root->child; member != NULL; member = member->next, i++) {
            if (i >= n || member->string == NULL || strcmp(member->string, keys[i]) != 0) {
                ok = false;
                break;
            }
        }
        ok = ok && i == n;
    }
    cJSON_Delete(root);
    return ok;
}

// Fills a text buffer with the longest value it can hold.
static void fill_text(char *dst, size_t cap)
{
    size_t i; // Character index.

    for (i = 0; i + 1 < cap; i++) {
        dst[i] = (char)('a' + (int)(i % 26));
    }
    dst[cap - 1] = '\0';
}

// Checks the factory defaults and the exact root member set of a heater settings document.
// Test justification. Contract: products/breath/API.md "Native settings member" and breath_settings.h. Defect that
// fails the test: a default that differs from the contract (target 55 C, purge 300 s, stored session 8 h, filter life
// 300 h, schema version 1) or a root member set that differs. No stronger test: this is the only case that checks the
// factory defaults before any patch. The expected numbers are literals, so a changed production default fails here.
static void test_defaults(void)
{
    static const char *const keys[] = {"version", "device", "wifi", "ha", "source", "printer", "heater"};
    pd_settings_t s; // Loaded record.
    char *json;      // Serialized document.

    reboot();
    pd_settings_get(&s);
    CHECK(s.version == 1);
    CHECK(strcmp(s.hostname, "pandabreath") == 0);
    CHECK(strcmp(s.lang, "en") == 0);
    CHECK(s.ap_mode == PD_AP_AUTO);
    CHECK(strcmp(s.ap_ssid, "PandaBreath-DAF0") == 0);
    CHECK(strcmp(s.ap_pass, "987654321") == 0);
    CHECK(strcmp(s.ap_ip, "192.168.254.1") == 0);
    CHECK(s.sta_ssid[0] == '\0');
    CHECK(s.ha_port == 1883);
    CHECK(s.ha_discovery);
    CHECK(!s.ha_enabled);
    CHECK(!s.setup_done);
    // The shared printer section takes the Bambu source and SSDP address following, with no bound printer.
    CHECK(s.printer.source == PD_SRC_BAMBU);
    CHECK(s.printer.auto_address);
    CHECK(s.printer.pr_serial[0] == '\0' && s.printer.pr_ip[0] == '\0');
    // The heater section takes the defaults of products/breath/API.md "Native settings member": target 55 C, purge
    // 300 s, filter life 300 h. The member schema version is 1 (breath_settings.h).
    CHECK(s.heater.version == 1);
    CHECK(s.heater.target_c == 55);
    CHECK(s.heater.purge_s == 300);
    CHECK(s.heater.filter_life_h == 300);
    json = pd_settings_to_json(false);
    CHECK(json != NULL && root_keys_are(json, keys, sizeof(keys) / sizeof(keys[0])));
    free(json);
}

// Checks that every refused root member fails the patch and leaves the whole record unchanged.
static void test_refused_roots(void)
{
    static const char *const keys[] = {"light", "pwr", "power", "touch"};
    static const char *const values[] = {"null", "{}", "\"\"", "0", "{\"x\":1}"};
    size_t i, j;

    reboot();
    for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        for (j = 0; j < sizeof(values) / sizeof(values[0]); j++) {
            char patch[96];    // Patch with a refused member and a valid change.
            char *before;      // Record before the patch.
            char *after;       // Record after the refused patch.
            char err[96] = ""; // Refusal text, only checked for presence.
            uint32_t mask = 7; // Changed groups, cleared by the call.
            esp_err_t res;     // Result of the patch.

            snprintf(patch, sizeof(patch), "{\"%s\":%s,\"device\":{\"lang\":\"zh\"}}", keys[i], values[j]);
            before = pd_settings_to_json(true);
            CHECK(before != NULL);
            res = apply(patch, &mask, err, sizeof(err));
            CHECK(res == ESP_ERR_INVALID_ARG);
            CHECK(mask == 0);
            CHECK(err[0] != '\0');
            after = pd_settings_to_json(true);
            CHECK(before != NULL && after != NULL && strcmp(before, after) == 0);
            free(before);
            free(after);
        }
    }
}

// Checks that the core device, Wi-Fi, and broker patches still apply and report their change groups.
static void test_core_patches(void)
{
    uint32_t mask = 0;   // Changed groups of the last patch.
    char err[96] = "";   // Validation message.
    pd_settings_t s;     // Record after the patches.

    reboot();
    CHECK(apply("{\"device\":{\"lang\":\"zh\",\"setup_done\":true}}", &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_DEVICE);
    CHECK(apply("{\"wifi\":{\"ssid\":\"Workshop-2G\",\"password\":\"secret123\"}}", &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_WIFI);
    CHECK(apply("{\"ha\":{\"port\":1884}}", &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_HA);
    pd_settings_get(&s);
    CHECK(strcmp(s.lang, "zh") == 0);
    CHECK(s.setup_done);
    CHECK(strcmp(s.sta_ssid, "Workshop-2G") == 0);
    CHECK(strcmp(s.sta_pass, "secret123") == 0);
    CHECK(s.ha_port == 1884);
}

// Checks the source rule: Bambu and none apply, Home Assistant and DDP are refused.
// Test justification. Contract: products/breath/API.md shared printer section: Bambu or none only. Defect that fails
// the test: a refused source (ddp, ha, cloud) is accepted, a refused patch changes the record, or an accepted source
// is not stored. No stronger test: test_nested_printer_source covers the nested member only. The refusal text is not a
// stable value, so only the error result, the clear change mask, and the unchanged record are asserted.
static void test_source_rules(void)
{
    uint32_t mask = 0;   // Changed groups of the last patch.
    char err[96] = "";   // Validation message.
    char *before;        // Record before a refused patch.
    char *after;         // Record after a refused patch.
    pd_settings_t s;     // Record after the patches.

    reboot();
    before = pd_settings_to_json(true);
    CHECK(before != NULL);
    // A patch that names only a refused source must fail and keep the whole record.
    CHECK(apply("{\"source\":\"ddp\",\"device\":{\"lang\":\"zh\"}}", &mask, err, sizeof(err)) == ESP_ERR_INVALID_ARG);
    CHECK(mask == 0 && err[0] != '\0');
    CHECK(apply("{\"source\":\"ha\"}", &mask, err, sizeof(err)) == ESP_ERR_INVALID_ARG);
    CHECK(mask == 0 && err[0] != '\0');
    CHECK(apply("{\"source\":\"cloud\"}", &mask, err, sizeof(err)) == ESP_ERR_INVALID_ARG);
    CHECK(mask == 0 && err[0] != '\0');
    after = pd_settings_to_json(true);
    CHECK(before != NULL && after != NULL && strcmp(before, after) == 0);
    free(before);
    free(after);

    // Bambu and none both apply and report the source group only.
    CHECK(apply("{\"source\":\"none\"}", &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_SOURCE);
    pd_settings_get(&s);
    CHECK(s.printer.source == PD_SRC_NONE);
    CHECK(apply("{\"source\":\"bambu\"}", &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_SOURCE);
    pd_settings_get(&s);
    CHECK(s.printer.source == PD_SRC_BAMBU);
}

// Checks that a printer binding applies, reports PD_CHG_PRINTER, hides the access code, and survives a restart.
static void test_printer_binding(void)
{
    uint32_t mask = 0;   // Changed groups of the last patch.
    char err[96] = "";   // Validation message.
    char *json;          // Serialized document.
    pd_settings_t s;     // Record after the patches.
    uint32_t calls;      // Settings change callbacks before the address update.

    reboot();
    CHECK(apply("{\"printer\":{\"name\":\"X1\",\"serial\":\"01p00a\",\"ip\":\"192.168.1.9\","
                "\"access_code\":\"12345678\",\"model\":\"X1C\"}}", &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_PRINTER);
    pd_settings_get(&s);
    CHECK(strcmp(s.printer.pr_name, "X1") == 0);
    CHECK(strcmp(s.printer.pr_serial, "01P00A") == 0); // The stored serial is upper case.
    CHECK(strcmp(s.printer.pr_ip, "192.168.1.9") == 0);
    CHECK(strcmp(s.printer.pr_code, "12345678") == 0);
    CHECK(strcmp(s.printer.pr_model, "X1C") == 0);
    json = pd_settings_to_json(false);
    CHECK(json != NULL && strstr(json, "\"access_code_set\":true") != NULL);
    CHECK(json != NULL && strstr(json, "12345678") == NULL);
    free(json);
    json = pd_settings_to_json(true);
    CHECK(json != NULL && strstr(json, "\"access_code\":\"12345678\"") != NULL);
    free(json);

    // The SSDP follower applies a new address to the bound printer only.
    calls = g_cb_count;
    CHECK(pd_settings_set_printer_ip("01P00B", "192.168.1.63") == ESP_ERR_INVALID_STATE);
    CHECK(g_cb_count == calls);
    pd_settings_get(&s);
    CHECK(strcmp(s.printer.pr_ip, "192.168.1.9") == 0);
    CHECK(pd_settings_set_printer_ip("01P00A", "192.168.1.63") == ESP_OK);
    CHECK(g_cb_count == calls + 1 && g_cb_mask == PD_CHG_PRINTER);
    pd_settings_get(&s);
    CHECK(strcmp(s.printer.pr_ip, "192.168.1.63") == 0);

    reboot();
    pd_settings_get(&s);
    CHECK(strcmp(s.printer.pr_serial, "01P00A") == 0);
    CHECK(strcmp(s.printer.pr_ip, "192.168.1.63") == 0);
}

// U-5: the nested printer source of amendment U10 applies, and a refused nested value changes nothing.
// Test justification. Contract: products/breath/API.md, the nested printer source. Defect that fails the test: a
// nested source is ignored, a refused nested value still changes the stored source, or a nested source and a binding
// change do not apply together. No stronger test: the root source cases do not send the nested member. The refusal is
// checked by the error result, the clear change mask, and the stored source, not by its text.
static void test_nested_printer_source(void)
{
    uint32_t mask = 0;   // Changed groups of the last patch.
    char err[96] = "";   // Validation message.
    pd_settings_t s;     // Record after the patches.

    reboot();
    CHECK(apply("{\"printer\":{\"name\":\"X1\",\"serial\":\"01P00A\",\"ip\":\"192.168.1.9\"}}", &mask, err,
                sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_PRINTER);
    // The disconnect payload sets the source and keeps the stored binding, like the root source member.
    CHECK(apply("{\"printer\":{\"source\":\"none\"}}", &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_SOURCE);
    pd_settings_get(&s);
    CHECK(s.printer.source == PD_SRC_NONE);
    CHECK(strcmp(s.printer.pr_serial, "01P00A") == 0);
    // The heater accepts Bambu or none only in the nested form too.
    CHECK(apply("{\"printer\":{\"source\":\"ha\"}}", &mask, err, sizeof(err)) == ESP_ERR_INVALID_ARG);
    CHECK(mask == 0 && err[0] != '\0');
    pd_settings_get(&s);
    CHECK(s.printer.source == PD_SRC_NONE);
    // One patch may carry the nested source and a binding change.
    CHECK(apply("{\"printer\":{\"source\":\"bambu\",\"name\":\"X2\"}}", &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == (PD_CHG_SOURCE | PD_CHG_PRINTER));
    pd_settings_get(&s);
    CHECK(s.printer.source == PD_SRC_BAMBU);
    CHECK(strcmp(s.printer.pr_name, "X2") == 0);
}

// Checks that a heater patch applies and reports PD_CHG_HEATER, and that a malformed one changes nothing.
static void test_heater_patch(void)
{
    uint32_t mask = 0;   // Changed groups of the last patch.
    char err[96] = "";   // Validation message.
    char *before;        // Record before a refused patch.
    char *after;         // Record after a refused patch.
    pd_settings_t s;     // Record after the patches.

    reboot();
    CHECK(apply("{\"heater\":{\"target_c\":50,\"filter_trig_c\":45,\"heat_trig_c\":80,\"purge_s\":120,"
                "\"filter_life_h\":400,\"off_chamber_c\":-2.5,\"off_element_c\":1.5,"
                "\"dry\":{\"preset\":\"petg\",\"custom_c\":58,\"custom_h\":20},"
                "\"classes\":{\"abs\":{\"heat\":false,\"target_c\":50}}}}", &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_HEATER);
    pd_settings_get(&s);
    CHECK(s.heater.target_c == 50);
    CHECK(s.heater.filter_trig_c == 45);
    CHECK(s.heater.heat_trig_c == 80);
    CHECK(s.heater.purge_s == 120);
    CHECK(s.heater.filter_life_h == 400);
    CHECK(s.heater.off_chamber_c == -2.5f);
    CHECK(s.heater.off_element_c == 1.5f);
    CHECK(s.heater.dry.preset == BREATH_DRY_PETG);
    CHECK(s.heater.dry.custom_c == 58 && s.heater.dry.custom_h == 20);
    CHECK(!s.heater.classes[BREATH_CLASS_ABS].heat);
    CHECK(s.heater.classes[BREATH_CLASS_ABS].target_c == 50);

    // A malformed heater member or value is refused and leaves the whole record.
    before = pd_settings_to_json(true);
    CHECK(before != NULL);
    CHECK(apply("{\"heater\":{\"target_c\":61}}", &mask, err, sizeof(err)) == ESP_ERR_INVALID_ARG);
    CHECK(mask == 0 && err[0] != '\0');
    CHECK(apply("{\"heater\":{\"unknown\":1}}", &mask, err, sizeof(err)) == ESP_ERR_INVALID_ARG);
    CHECK(mask == 0 && err[0] != '\0');
    CHECK(apply("{\"heater\":\"x\"}", &mask, err, sizeof(err)) == ESP_ERR_INVALID_ARG);
    CHECK(mask == 0 && err[0] != '\0');
    after = pd_settings_to_json(true);
    CHECK(before != NULL && after != NULL && strcmp(before, after) == 0);
    free(before);
    free(after);
}

// Checks a bad version and bad core values: each is refused and nothing changes.
static void test_bad_core_values(void)
{
    uint32_t mask = 0; // Changed groups, cleared by the call.
    char err[96] = ""; // Validation message.
    char *before;      // Record before the rejected patch.
    char *after;       // Record after the rejected patch.

    reboot();
    CHECK(apply("{\"version\":2}", &mask, err, sizeof(err)) == ESP_ERR_INVALID_ARG);
    CHECK(apply("{\"version\":1,\"device\":{\"lang\":\"en\"}}", &mask, err, sizeof(err)) == ESP_OK);
    before = pd_settings_to_json(true);
    CHECK(before != NULL);
    CHECK(apply("{\"device\":{\"hostname\":\"bad name\"}}", &mask, err, sizeof(err)) == ESP_ERR_INVALID_ARG);
    CHECK(apply("{\"ha\":{\"enabled\":true}}", &mask, err, sizeof(err)) == ESP_ERR_INVALID_ARG);
    // The shared printer section keeps its light-family strictness.
    CHECK(apply("{\"printer\":{\"ip\":\"nope\"}}", &mask, err, sizeof(err)) == ESP_ERR_INVALID_ARG);
    after = pd_settings_to_json(true);
    CHECK(before != NULL && after != NULL && strcmp(before, after) == 0);
    free(before);
    free(after);
}

// Checks that the whole stored record of a worst-case heater settings object fits the 3072-byte heater bound.
static void test_record_bound(void)
{
    pd_settings_t s; // Worst-case record.
    char *text;      // Serialized stored record.
    int i;           // Class index.

    CHECK(PD_RECORD_MAX == 3072);
    pd_settings_defaults(&s);
    fill_text(s.hostname, sizeof(s.hostname));
    strcpy(s.lang, "zh");
    s.setup_done = true;
    fill_text(s.sta_ssid, sizeof(s.sta_ssid));
    fill_text(s.sta_pass, sizeof(s.sta_pass));
    s.ap_mode = PD_AP_ALWAYS;
    fill_text(s.ap_ssid, sizeof(s.ap_ssid));
    fill_text(s.ap_pass, sizeof(s.ap_pass));
    strcpy(s.ap_ip, "255.255.255.255");
    s.printer.source = PD_SRC_NONE;
    fill_text(s.printer.pr_name, sizeof(s.printer.pr_name));
    fill_text(s.printer.pr_serial, sizeof(s.printer.pr_serial));
    strcpy(s.printer.pr_ip, "255.255.255.255");
    fill_text(s.printer.pr_code, sizeof(s.printer.pr_code));
    fill_text(s.printer.pr_model, sizeof(s.printer.pr_model));
    s.printer.auto_address = false;
    s.ha_enabled = true;
    fill_text(s.ha_host, sizeof(s.ha_host));
    s.ha_port = 65535;
    fill_text(s.ha_user, sizeof(s.ha_user));
    fill_text(s.ha_pass, sizeof(s.ha_pass));
    s.ha_discovery = false;
    s.heater.target_c = BREATH_TARGET_MAX_C;
    s.heater.filter_trig_c = BREATH_TRIGGER_MAX_C;
    s.heater.heat_trig_c = BREATH_TRIGGER_MAX_C;
    s.heater.dry.preset = BREATH_DRY_CUSTOM;
    s.heater.dry.custom_c = BREATH_DRY_CUSTOM_MAX_C;
    s.heater.dry.custom_h = BREATH_DRY_CUSTOM_MAX_H;
    for (i = 0; i < BREATH_MATERIAL_CLASS_COUNT; i++) {
        s.heater.classes[i].heat = true;
        s.heater.classes[i].target_c = BREATH_CLASS_TARGET_MAX_C;
    }
    s.heater.purge_s = BREATH_PURGE_MAX_S;
    s.heater.filter_life_h = BREATH_FILTER_LIFE_MAX_H;
    s.heater.off_chamber_c = (float)BREATH_SENSOR_OFFSET_MAX_C;
    s.heater.off_element_c = (float)BREATH_SENSOR_OFFSET_MIN_C;
    text = serialize_record(&s);
    CHECK(text != NULL);
    CHECK(text != NULL && strlen(text) < 3072u);
    if (text != NULL) {
        printf("worst-case stored record: %zu bytes (limit %d)\n", strlen(text), PD_RECORD_MAX);
    }
    free(text);
}

// A stored record with a removed session_h member still loads, and the other stored settings apply. A whole-record
// refusal here would drop the stored settings and fall back to defaults.
static void test_stored_session_h_load(void)
{
    nvs_handle_t h;  // Fake flash handle.
    pd_settings_t s; // Loaded record.

    reboot();
    CHECK(nvs_open("psfw", NVS_READWRITE, &h) == ESP_OK);
    CHECK(nvs_set_str(h, "cfg", "{\"version\":1,\"heater\":{\"session_h\":10,\"target_c\":41}}") == ESP_OK);
    nvs_close(h);
    reboot();
    pd_settings_get(&s);
    CHECK(s.heater.target_c == 41);
}

// Test justification. Contract: pd.h "Settings", pd_settings_try_update(). Defect that fails the test: a no-wait
// update that blocks on the writer lock, applies while another writer holds it, reports success without a change, or
// commits a typed change without reporting its group. No stronger test: the real contention is between the HTTP task
// and a flash write on hardware; here the test holds the writer lock directly and the counting mutex stub fails the
// zero-wait take.
static bool mutate_target(pd_settings_t *cand, void *ctx, char *err, size_t err_len)
{
    (void)ctx;
    (void)err;
    (void)err_len;
    cand->heater.target_c = 41;
    return true;
}

static void test_try_update_while_writer_lock_held(void)
{
    uint32_t mask = 0;  // Changed groups.
    char *before;       // Record before the contended update.
    char *after;        // Record after the contended update.
    pd_settings_t s;    // Loaded record.

    reboot();
    CHECK(apply("{\"heater\":{\"target_c\":45}}", &mask, NULL, 0) == ESP_OK);
    before = pd_settings_to_json(true);
    CHECK(before != NULL);
    CHECK(xSemaphoreTake(s_wr, 0) == pdTRUE);
    mask = 7;
    CHECK(pd_settings_try_update(mutate_target, NULL, &mask) == ESP_ERR_TIMEOUT);
    CHECK(mask == 0);
    after = pd_settings_to_json(true);
    CHECK(after != NULL && strcmp(before, after) == 0);
    free(after);
    CHECK(xSemaphoreGive(s_wr) == pdTRUE);
    mask = 0;
    CHECK(pd_settings_try_update(mutate_target, NULL, &mask) == ESP_OK);
    CHECK(mask == (1u << 8));
    pd_settings_get(&s);
    CHECK(s.heater.target_c == 41);
    free(before);
}

// Test justification. Contract: pd_ext.h "pd_ext_change_groups()". Defect that fails the test: a family table that
// omits a bit the settings codec reports, names a group the API does not, or reports a changed group for an unchanged
// section. No stronger test: the table is the single mapping from a change bit to a response name, and no other suite
// reads it.
static size_t names_of(uint32_t mask, const char **out, size_t max)
{
    const pd_ext_change_group_t *groups; // Family change-group table.
    size_t count = 0;                    // Table rows.
    size_t n = 0;                        // Names written.

    groups = pd_ext_change_groups(&count);
    if (groups == NULL) {
        return 0;
    }
    for (size_t i = 0; i < count && n < max; i++) {
        if ((mask & groups[i].mask) != 0) {
            out[n++] = groups[i].name;
        }
    }
    return n;
}

static void test_change_group_table(void)
{
    const char *names[8]; // Changed group names.
    size_t n;             // Number of names.
    uint32_t mask = 0;    // Changed groups.

    reboot();
    /* A loaded record may already hold 41, so the test first moves the target away from it. */
    CHECK(apply("{\"heater\":{\"target_c\":42}}", &mask, NULL, 0) == ESP_OK);
    CHECK(mask == PD_CHG_HEATER);
    mask = 0;
    CHECK(apply("{\"heater\":{\"target_c\":41}}", &mask, NULL, 0) == ESP_OK);
    n = names_of(mask, names, 8);
    CHECK(n == 1u);
    CHECK(n == 1u && strcmp(names[0], "heater") == 0);

    mask = 0;
    CHECK(apply("{\"printer\":{\"name\":\"P2S\",\"serial\":\"01P00A0000000ZZ\",\"ip\":\"192.168.1.77\","
                "\"access_code\":\"12345678\",\"model\":\"P1S\"}}", &mask, NULL, 0) == ESP_OK);
    n = names_of(mask, names, 8);
    CHECK(n == 1u);
    CHECK(n == 1u && strcmp(names[0], "printer") == 0);
}

int main(void)
{
    test_defaults();
    test_refused_roots();
    test_core_patches();
    test_source_rules();
    test_printer_binding();
    test_nested_printer_source();
    test_heater_patch();
    test_bad_core_values();
    test_record_bound();
    test_stored_session_h_load();
    test_try_update_while_writer_lock_held();
    test_change_group_table();
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
