/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host tests for pd_settings.c, pd_settings_codec.c, and pd_printer_settings.c built as a heater product
// (PD_FAMILY_HEATER).
//
// Contract: pd.h "Settings", system contract 7.1 and 10.3, and "Native settings member" in products/breath/API.md.
// The heater settings document holds the members version, device, wifi, ha, source, printer, and heater, in that order.
// The source accepts Bambu or none only; a Home Assistant or DDP source is refused. A printer binding applies and
// reports PD_CHG_PRINTER, a source change reports PD_CHG_SOURCE, a heater patch reports PD_CHG_HEATER, and a plain
// device, wifi, or ha patch reports only its own core group. A refused member on either side of the heater boundary
// keeps the whole record. A stored record with a removed session_h still loads. The complete change-group table names
// the six groups in one order. A contended writer-lock take runs no mutator. The worst-case record fits the 3072-byte
// heater bound.
// Defect: the heater hook refused source and printer as foreign members and ran the heater codec on every root, so a
// plain device, wifi, or ha patch failed. The heater document emitted no source or printer member, so a binding
// patch had no effect and its change bits were missing. The shared printer patch ignored a "source" nested inside
// the printer section, so the heater disconnect payload of amendment U10 changed nothing (U-5). A refused member of one
// section could still commit a valid member of the other, the family change table could lose or reorder a group, and a
// stored record with a removed session_h could be refused as a whole. Nothing proved the 3072-byte stored-record bound.
// Why no stronger test exists: test/host/settings builds only the light and power families, and the pure codec suite
// cannot see the core dispatch, the stored record, or the family change table. This suite links the real product hooks
// of products/breath/main/breath_ext.c, so it covers the core dispatch, atomic validation across the heater boundary,
// the document shape, the shared printer settings, the writer lock, and the record bound together. No device or real
// flash is available here, so the record bound is proven through the fake NVS, not by an NVS write on hardware. Every
// case starts from a blank fake flash and the factory defaults, so no case depends on the order of the others.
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

// Simulates a restart: forgets the in-memory record, releases the mutexes of the previous init, and loads from the
// fake flash again. The flash keeps its content, so a case that checks persistence reboots in the middle.
static void reboot(void)
{
    s_lock = NULL;
    s_dirty = false;
    stub_mutex_reset();
    CHECK(pd_settings_init() == ESP_OK);
}

// Starts a case from a blank flash and the factory defaults, whatever the previous case left. Every case that checks a
// default or an absolute value starts here, so no case depends on the order of the others.
static void fresh_flash(void)
{
    fake_nvs_reset();
    reboot();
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

// Fills a text buffer with the longest value it can hold, repeating ch.
static void fill_from(char *dst, size_t cap, char ch)
{
    size_t i; // Character index.

    for (i = 0; i + 1 < cap; i++) {
        dst[i] = ch;
    }
    dst[cap - 1] = '\0';
}

// Writes n copies of one character into buf and terminates it.
static void repeat_char(char *buf, size_t n, char ch)
{
    size_t i; // Character index.

    for (i = 0; i < n; i++) {
        buf[i] = ch;
    }
    buf[n] = '\0';
}

// Builds a heater settings document with every text member at its maximum stored length. hostname repeats "h"
// because a host name accepts letters, digits, and hyphens only; every other text member repeats piece, so a caller
// passes "x" for plain text and a JSON-escaped quote for a quote that the stored record writes as two bytes.
static void max_heater_doc(char *doc, size_t cap, const char *piece)
{
    static const int lens[11] = {32, 64, 32, 63, 47, 23, 15, 23, 63, 63, 64}; // Longest accepted text per member.
    char f[12][200]; // Text values of the document: hostname first, then one per entry of lens.
    int i, k;        // Member index and character index.

    memset(f, 0, sizeof(f));
    for (k = 0; k < 31; k++) {
        strcat(f[0], "h");
    }
    for (i = 1; i < 12; i++) {
        for (k = 0; k < lens[i - 1]; k++) {
            strcat(f[i], piece);
        }
    }
    snprintf(doc, cap,
             "{\"device\":{\"hostname\":\"%s\"},"
             "\"wifi\":{\"ssid\":\"%s\",\"password\":\"%s\",\"ap_mode\":\"always\","
             "\"ap_ssid\":\"%s\",\"ap_password\":\"%s\",\"ap_ip\":\"223.255.255.254\"},"
             "\"printer\":{\"name\":\"%s\",\"serial\":\"%s\",\"ip\":\"255.255.255.255\","
             "\"access_code\":\"%s\",\"model\":\"%s\"},"
             "\"ha\":{\"enabled\":true,\"host\":\"%s\",\"port\":65535,\"user\":\"%s\","
             "\"password\":\"%s\"},"
             "\"heater\":{\"target_c\":60,\"filter_trig_c\":120,\"heat_trig_c\":120,"
             "\"dry\":{\"preset\":\"custom\",\"custom_c\":60,\"custom_h\":99},"
             "\"classes\":{\"pla\":{\"heat\":true,\"target_c\":60},\"petg\":{\"heat\":true,\"target_c\":60},"
             "\"tpu\":{\"heat\":true,\"target_c\":60},\"abs\":{\"heat\":true,\"target_c\":60},"
             "\"asa\":{\"heat\":true,\"target_c\":60},\"pc\":{\"heat\":true,\"target_c\":60},"
             "\"pa\":{\"heat\":true,\"target_c\":60},\"other\":{\"heat\":true,\"target_c\":60}},"
             "\"purge_s\":1800,\"filter_life_h\":5000,\"off_chamber_c\":5,\"off_element_c\":-5}}",
             f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11]);
}

// Checks the factory defaults and the exact root member set of a heater settings document.
// Test justification. Contract: products/breath/API.md "Native settings member" and breath_settings.h. Defect that
// fails the test: a default that differs from the contract (target 55 C, purge 300 s, filter life 300 h, schema
// version 1) or a root member set that differs. No stronger test: this is the only case that checks the
// factory defaults before any patch. The expected numbers are literals, so a changed production default fails here.
static void test_defaults(void)
{
    static const char *const keys[] = {"version", "device", "wifi", "ha", "source", "printer", "heater"};
    pd_settings_t s; // Loaded record.
    char *json;      // Serialized document.

    fresh_flash();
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
    uint32_t version;  // Version before the loop.
    unsigned callbacks; // Change callbacks before the loop.
    int writes;        // Flash writes before the loop.
    size_t i, j;

    fresh_flash();
    version = pd_settings_version();
    callbacks = g_cb_count;
    writes = fake_nvs_writes;
    for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        for (j = 0; j < sizeof(values) / sizeof(values[0]); j++) {
            char patch[96];    // Patch with a refused member and a valid change.
            char *before;      // Record before the patch.
            char *after;       // Record after the refused patch.
            char err[96] = ""; // Refusal text: the API promises a text, so only its presence is checked.
            uint32_t mask = 7; // Changed groups, cleared by the call.
            esp_err_t res;     // Result of the patch.

            snprintf(patch, sizeof(patch), "{\"%s\":%s,\"device\":{\"lang\":\"zh\"}}", keys[i], values[j]);
            before = pd_settings_to_json(true);
            CHECK(before != NULL);
            res = apply(patch, &mask, err, sizeof(err));
            CHECK(res == ESP_ERR_INVALID_ARG);
            CHECK(mask == 0);
            CHECK(err[0] != '\0');
            CHECK(pd_settings_version() == version && g_cb_count == callbacks && fake_nvs_writes == writes);
            after = pd_settings_to_json(true);
            CHECK(before != NULL && after != NULL && strcmp(before, after) == 0);
            free(before);
            free(after);
        }
    }
}

// Applies a patch that must be refused. The reason buffer is fresh, so an earlier reason cannot satisfy the check, and
// the exact result, the cleared mask, the version, the callbacks, the flash writes, and the whole record are checked.
// The API promises an error text, so its presence (not its wording) is asserted.
static void refused(const char *patch)
{
    char err[96] = "";       // Reason of this refusal.
    char *before;             // Record before the refused patch.
    char *after;              // Record after the refused patch.
    uint32_t mask = 7;        // Changed groups, cleared by the call.
    uint32_t version = pd_settings_version(); // Version before the call.
    unsigned callbacks = g_cb_count;          // Change callbacks before the call.
    int writes = fake_nvs_writes;             // Flash writes before the call.

    before = pd_settings_to_json(true);
    CHECK(before != NULL);
    CHECK(apply(patch, &mask, err, sizeof(err)) == ESP_ERR_INVALID_ARG);
    CHECK(mask == 0 && err[0] != '\0');
    CHECK(pd_settings_version() == version && g_cb_count == callbacks && fake_nvs_writes == writes);
    after = pd_settings_to_json(true);
    CHECK(before != NULL && after != NULL && strcmp(before, after) == 0);
    free(before);
    free(after);
}

// Checks that the core device, Wi-Fi, and broker patches still apply and report their change groups.
static void test_core_patches(void)
{
    uint32_t mask = 0;   // Changed groups of the last patch.
    char err[96] = "";   // Validation message.
    pd_settings_t s;     // Record after the patches.

    fresh_flash();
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
    pd_settings_t s;     // Record after the patches.

    fresh_flash();
    // A patch that names a refused source together with a valid change must fail and keep the whole record.
    refused("{\"source\":\"ddp\",\"device\":{\"lang\":\"zh\"}}");
    refused("{\"source\":\"ha\",\"wifi\":{\"ssid\":\"Kept\"}}");
    refused("{\"source\":\"cloud\",\"heater\":{\"target_c\":41}}");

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

// Checks that a printer binding applies, reports PD_CHG_PRINTER, hides the access code, stores the serial in upper
// case, and survives a restart.
// Test justification. Contract: products/breath/API.md shared printer section and pd.h "Settings". Defect that fails
// the test: a binding that is not stored or not reported, a public export that leaks the access code, an SSDP address
// update that changes another printer, or a serial that is stored as sent (the MQTT topic is case sensitive). No
// stronger test: test/host/settings sends only an upper-case serial, so this is the only case that posts a lower-case
// serial through the shared printer parser and reads the upper-case value back after a reboot.
static void test_printer_binding(void)
{
    uint32_t mask = 0;   // Changed groups of the last patch.
    char err[96] = "";   // Validation message.
    char *json;          // Serialized document.
    pd_settings_t s;     // Record after the patches.
    uint32_t calls;      // Settings change callbacks before the address update.

    fresh_flash();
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

    fresh_flash();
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

// Checks that a heater patch applies and reports PD_CHG_HEATER, and that a refused member on either side of the
// heater boundary keeps the whole record.
// Test justification. Contract: products/breath/API.md "Native settings member" and the shared settings document.
// Defect that fails the test: the hook commits a valid member of one section before it validates a member of the other,
// a heater range or section type is accepted, or a refusal changes the mask, version, callbacks, or flash. No stronger
// test: the pure codec suite checks heater values alone, and test/host/settings builds only the light and power
// families, so only this suite sends a mixed core and heater patch through the real heater hook. The expected
// masks and values are literals.
static void test_heater_patch(void)
{
    uint32_t mask = 0;   // Changed groups of the last patch.
    char err[96] = "";   // Validation message.
    pd_settings_t s;     // Record after the patches.

    fresh_flash();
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

    // A refused member of either section keeps the whole record: the heater range and section type, the core version
    // and device value, the shared printer value, and the HA host rule, each beside a valid member of the other
    // section. An unknown heater member is refused by the pure codec suite and is not repeated here.
    refused("{\"heater\":{\"target_c\":61},\"device\":{\"lang\":\"zh\"}}");
    refused("{\"heater\":\"x\",\"source\":\"none\"}");
    refused("{\"version\":2,\"heater\":{\"target_c\":45}}");
    refused("{\"device\":{\"hostname\":\"bad name\"},\"heater\":{\"target_c\":45}}");
    refused("{\"printer\":{\"ip\":\"nope\"},\"heater\":{\"target_c\":45}}");
    refused("{\"ha\":{\"enabled\":true},\"heater\":{\"target_c\":45}}");
}

// Checks the record that production code writes and loads for a worst-case heater settings object.
// Test justification. Contract: products/breath/API.md "Native settings member": the heater record limit is 3072
// bytes. Defect that fails the test: a record that grows past the documented bound, a text member that is lost or
// truncated through the store, or an escape that the writer does not account for. No stronger test: no device flash is
// available here, so the production save and load through the fake NVS is the strongest check. The bound is the literal
// 3072 of the API document. Every text member repeats one character, so a member that is dropped or swapped fails the
// exact comparison.
static void test_record_bound(void)
{
    char doc[9000];   // Worst-case settings document.
    char want[65];    // One expected text value.
    pd_settings_t s;  // Loaded record.
    const char *rec;  // Stored record text.
    size_t plain_len; // Stored record length of the plain document.

    fresh_flash();
    // Plain text first: every text member at its maximum length, saved and loaded by production code.
    max_heater_doc(doc, sizeof(doc), "x");
    CHECK(pd_settings_apply_json(doc, strlen(doc), true, NULL, NULL, 0) == ESP_OK);
    rec = fake_nvs_text("psfw");
    CHECK(rec != NULL);
    plain_len = rec != NULL ? strlen(rec) : 0;
    printf("worst-case stored record: %zu bytes (limit 3072)\n", plain_len);
    CHECK(plain_len < 3072u);
    reboot();
    pd_settings_get(&s);
    CHECK(strcmp(s.hostname, "hhhhhhhhhhhhhhhhhhhhhhhhhhhhhhh") == 0);
    repeat_char(want, 32, 'x'); CHECK(strcmp(s.sta_ssid, want) == 0);
    repeat_char(want, 64, 'x'); CHECK(strcmp(s.sta_pass, want) == 0);
    repeat_char(want, 32, 'x'); CHECK(strcmp(s.ap_ssid, want) == 0);
    repeat_char(want, 63, 'x'); CHECK(strcmp(s.ap_pass, want) == 0);
    CHECK(strcmp(s.ap_ip, "223.255.255.254") == 0 && s.ap_mode == PD_AP_ALWAYS);
    repeat_char(want, 47, 'x'); CHECK(strcmp(s.printer.pr_name, want) == 0);
    repeat_char(want, 23, 'X'); CHECK(strcmp(s.printer.pr_serial, want) == 0); /* The stored serial is upper case. */
    CHECK(strcmp(s.printer.pr_ip, "255.255.255.255") == 0);
    repeat_char(want, 15, 'x'); CHECK(strcmp(s.printer.pr_code, want) == 0);
    repeat_char(want, 23, 'x'); CHECK(strcmp(s.printer.pr_model, want) == 0);
    CHECK(s.ha_enabled && s.ha_port == 65535);
    repeat_char(want, 63, 'x'); CHECK(strcmp(s.ha_host, want) == 0);
    repeat_char(want, 63, 'x'); CHECK(strcmp(s.ha_user, want) == 0);
    repeat_char(want, 64, 'x'); CHECK(strcmp(s.ha_pass, want) == 0);
    CHECK(s.heater.target_c == 60 && s.heater.purge_s == 1800 && s.heater.filter_life_h == 5000);

    // The worst case escapes every text character as two stored bytes. The record must stay under the same bound and
    // must be longer than the plain record, so the escapes really reach the stored text.
    max_heater_doc(doc, sizeof(doc), "\\\"");
    CHECK(pd_settings_apply_json(doc, strlen(doc), true, NULL, NULL, 0) == ESP_OK);
    rec = fake_nvs_text("psfw");
    CHECK(rec != NULL);
    printf("escaped stored record: %zu bytes\n", rec != NULL ? strlen(rec) : 0);
    CHECK(rec != NULL && strlen(rec) < 3072u);
    CHECK(rec != NULL && strlen(rec) > plain_len);
    reboot();
    pd_settings_get(&s);
    CHECK(strcmp(s.hostname, "hhhhhhhhhhhhhhhhhhhhhhhhhhhhhhh") == 0);
    repeat_char(want, 32, '"'); CHECK(strcmp(s.sta_ssid, want) == 0);
    repeat_char(want, 64, '"'); CHECK(strcmp(s.sta_pass, want) == 0);
    repeat_char(want, 32, '"'); CHECK(strcmp(s.ap_ssid, want) == 0);
    repeat_char(want, 63, '"'); CHECK(strcmp(s.ap_pass, want) == 0);
    repeat_char(want, 47, '"'); CHECK(strcmp(s.printer.pr_name, want) == 0);
    repeat_char(want, 23, '"'); CHECK(strcmp(s.printer.pr_serial, want) == 0);
    repeat_char(want, 15, '"'); CHECK(strcmp(s.printer.pr_code, want) == 0);
    repeat_char(want, 23, '"'); CHECK(strcmp(s.printer.pr_model, want) == 0);
    repeat_char(want, 63, '"'); CHECK(strcmp(s.ha_host, want) == 0);
    repeat_char(want, 63, '"'); CHECK(strcmp(s.ha_user, want) == 0);
    repeat_char(want, 64, '"'); CHECK(strcmp(s.ha_pass, want) == 0);
    CHECK(s.heater.target_c == 60 && s.heater.off_chamber_c == 5.0f && s.heater.off_element_c == -5.0f);
}

// A stored record with a removed session_h member still loads, and the other stored settings apply. A whole-record
// refusal here would drop the stored settings and fall back to defaults.
// Test justification. Contract: products/breath/API.md "Native settings member": the removed session limit is skipped
// on load. Defect that fails the test: the boot load path refuses the whole record, so Wi-Fi, printer, and heater
// settings fall back to defaults. No stronger test: the pure codec rows vary the value but do not run the real
// extension hook and boot load path, which only this suite links.
static void test_stored_session_h_load(void)
{
    nvs_handle_t h;  // Fake flash handle.
    pd_settings_t s; // Loaded record.

    fresh_flash();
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
// Number of mutate_target calls, so a refused update can prove that the mutator never ran.
static unsigned g_mutate_calls;

static bool mutate_target(pd_settings_t *cand, void *ctx, char *err, size_t err_len)
{
    (void)ctx;
    (void)err;
    (void)err_len;
    g_mutate_calls++;
    cand->heater.target_c = 41;
    return true;
}

static void test_try_update_while_writer_lock_held(void)
{
    uint32_t mask = 0;  // Changed groups.
    char *before;       // Record before the contended update.
    char *after;        // Record after the contended update.
    pd_settings_t s;    // Loaded record.

    fresh_flash();
    CHECK(apply("{\"heater\":{\"target_c\":45}}", &mask, NULL, 0) == ESP_OK);
    before = pd_settings_to_json(true);
    CHECK(before != NULL);
    CHECK(xSemaphoreTake(s_wr, 0) == pdTRUE);
    mask = 7;
    g_mutate_calls = 0;
    CHECK(pd_settings_try_update(mutate_target, NULL, &mask) == ESP_ERR_TIMEOUT);
    CHECK(mask == 0);
    CHECK(g_mutate_calls == 0); // A contended update must not run the mutator at all.
    after = pd_settings_to_json(true);
    CHECK(after != NULL && strcmp(before, after) == 0);
    free(after);
    CHECK(xSemaphoreGive(s_wr) == pdTRUE);
    mask = 0;
    CHECK(pd_settings_try_update(mutate_target, NULL, &mask) == ESP_OK);
    CHECK(g_mutate_calls == 1);
    CHECK(mask == (1u << 8));
    pd_settings_get(&s);
    CHECK(s.heater.target_c == 41);
    free(before);
}

// Checks the complete change-group table of the heater family.
// Test justification. Contract: pd_ext.h "pd_ext_change_groups()": the heater family names the six changed settings
// groups. Defect that fails the test: a table that omits a bit the settings codec reports, names a group the API does
// not, or lists the groups in another order. No stronger test: the table is the single mapping from a change bit to a
// response name, and no other suite reads it. The expected masks and names are literals; the HTTP response assembly
// that loops over this table lives in pd_web.c and is not covered here.
static void test_change_group_table(void)
{
    static const uint32_t masks[] = {1u, 2u, 4u, 8u, 16u, 256u}; // PD_CHG_DEVICE .. PD_CHG_HEATER.
    static const char *const names[] = {"device", "wifi", "source", "printer", "ha", "heater"};
    const pd_ext_change_group_t *groups; // Family change-group table.
    size_t count = 0;                    // Number of table rows.
    size_t i;                            // Row index.

    reboot();
    groups = pd_ext_change_groups(&count);
    CHECK(groups != NULL);
    CHECK(count == sizeof(masks) / sizeof(masks[0]));
    for (i = 0; groups != NULL && i < count && i < sizeof(masks) / sizeof(masks[0]); i++) {
        CHECK(groups[i].mask == masks[i]);
        CHECK(strcmp(groups[i].name, names[i]) == 0);
    }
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
    test_record_bound();
    test_stored_session_h_load();
    test_try_update_while_writer_lock_held();
    test_change_group_table();
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
