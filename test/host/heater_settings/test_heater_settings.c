// Host tests for pd_settings.c and pd_settings_codec.c built as a heater product (PD_FAMILY_HEATER).
//
// Contract: pd.h "Settings" and contract sections 3.2 and 7.3. A heater build keeps the core settings only: the root
// document holds version, device, wifi, and ha. It has no light, printer, pwr, power, touch, heater, or probe settings
// member, and a patch that names any of those root members is refused without a change. The factory defaults take the
// product descriptor values, and the core Wi-Fi and broker rules still apply.
// Defect: a product settings member that reaches the heater record or its JSON, a refused patch that still changes the
// record, or defaults that take a light or power value.
// Why no stronger test exists: test/host/settings builds only the light and power families. This suite links the real
// product hooks of products/breath/main/breath_ext.c, so it covers the core dispatch, the atomic validation, the heater
// document shape, and the product refusal list together.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pd_settings.c"

// Heater probe descriptor of products/breath/main/app_main.c: no light or power fields, no button task, no diagnostics.
static const pd_product_t k_product = {
    .family = PD_FAMILY_ID_HEATER, .name = "Panda Breath", .model = "Panda Breath",
    .stock_project = "panda_breath", .stock_project_alt = NULL,
    .hostname_default = "pandabreath", .ap_ssid_prefix = "PandaBreath-", .ha_id = "panda_breath",
    .ha_origin_name = "Panda Breath firmware", .ha_origin_url = "https://github.com/bradsjm/panda-custom-firmware",
    .button_gpio = -1, .diagnostics = false,
};

// Settings change hook that pd_app.c implements in the firmware.
static uint32_t g_cb_mask, g_cb_count;

// Number of checks and failures so far.
static int g_checks, g_failed;

#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

const pd_product_t *pd_product(void) { return &k_product; }

void pd_settings_changed(uint32_t mask) { g_cb_mask = mask; g_cb_count++; }

// The settings hooks come from products/breath/main/breath_ext.c, linked by run.sh. Its owner and OTA calls are
// stubbed below, because the settings path never reaches them.
esp_err_t breath_control_start(void) { return ESP_OK; }
void breath_control_ota(bool active) { (void)active; }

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

// Checks the factory defaults and the exact root member set of a heater settings document.
static void test_defaults(void)
{
    static const char *const keys[] = {"version", "device", "wifi", "ha"};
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
    json = pd_settings_to_json(false);
    CHECK(json != NULL && root_keys_are(json, keys, sizeof(keys) / sizeof(keys[0])));
    free(json);
}

// Checks that every refused root member fails the patch and leaves the whole record unchanged.
static void test_refused_roots(void)
{
    static const char *const keys[] = {"light", "source", "printer", "pwr", "power", "touch", "heater", "probe"};
    static const char *const values[] = {"null", "{}", "\"\"", "0", "{\"x\":1}"};
    size_t i, j;

    reboot();
    for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        for (j = 0; j < sizeof(values) / sizeof(values[0]); j++) {
            char patch[96];   // Patch with a refused member and a valid change.
            char *before;      // Record before the patch.
            char *after;       // Record after the refused patch.
            char err[96] = ""; // Refusal text, only checked for presence.
            esp_err_t res;     // Result of the patch.

            snprintf(patch, sizeof(patch), "{\"%s\":%s,\"device\":{\"lang\":\"zh\"}}", keys[i], values[j]);
            before = pd_settings_to_json(true);
            CHECK(before != NULL);
            res = apply(patch, NULL, err, sizeof(err));
            CHECK(res == ESP_ERR_INVALID_ARG);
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
    after = pd_settings_to_json(true);
    CHECK(before != NULL && after != NULL && strcmp(before, after) == 0);
    free(before);
    free(after);
}

int main(void)
{
    test_defaults();
    test_refused_roots();
    test_core_patches();
    test_bad_core_values();
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
