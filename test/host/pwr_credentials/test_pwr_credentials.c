/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for pd_settings_apply_wifi_if_unset(): the empty-network check and the save happen in one settings store
 * transaction, a stored network is never overwritten, a rejected or failed save changes nothing, setup_done is never
 * set, and no credential reaches the event log.
 *
 * Contract: products/pwr/API.md and the shared settings store define the Touch credential routes. apply_wifi_if_unset
 * saves only when no station network exists; the owner calls it for both the raw link record and cmd 8. A successful
 * explicit pwr.countdown_s write notifies the owner, also when the value did not change; the notification carries no
 * value, and the owner reads the committed duration from the store.
 * Defect that makes these tests fail: a check-then-save race that overwrites a network saved between the two steps,
 * a failed or refused save that still sets the new network in RAM, setup_done set by this route, a password written
 * to the event log, or a second credential route that replaces a saved network.
 * Why no stronger test covers it: the HTTP and ESP-NOW callers, the settings lock, and NVS need ESP-IDF, so the host
 * runs the real settings-store function with the NVS boundary stubbed. No other suite calls this function, and a
 * device test could not inject the concurrent API save or the NVS write failure. */
#include <string.h>

#include "pd.h"
#include "nvs.h"
#include "pd_ext.h"
#include "pwr_settings.h"
#include "pwr_test.h"

#ifndef ESP_ERR_NOT_ALLOWED
#define ESP_ERR_NOT_ALLOWED 0x10a /* Value of ESP-IDF. The settings stub does not define it. */
#endif

/* Test controls and shims of the extension hooks, delegating to the real PWR settings codec like pwr_ext.c does. */
static int g_changed;
static uint32_t g_mask;
void pd_settings_changed(uint32_t mask) { g_changed++; g_mask = mask; }
void pd_ext_settings_defaults(pd_settings_t *s) { pwr_settings_defaults(&s->pwr); }
bool pd_ext_settings_root(const char *name) { return pwr_settings_root(name); }
bool pd_ext_settings_patch(pd_settings_t *s, const pd_settings_t *before, const cJSON *root, bool load, char *err,
                           size_t err_len)
{
    (void)before;
    return pwr_settings_patch(&s->pwr, root, load, err, err_len);
}
bool pd_ext_settings_json(cJSON *root, const pd_settings_t *s, bool credentials)
{
    (void)credentials;
    return pwr_settings_json(root, &s->pwr);
}
uint32_t pd_ext_settings_diff(const pd_settings_t *a, const pd_settings_t *b) { return pwr_settings_diff(&a->pwr, &b->pwr); }
bool pd_ext_settings_migrate(pd_settings_t *s) { return pwr_settings_migrate(&s->pwr); }
static int g_admit_refuse;
static int g_tokens;
esp_err_t pd_ext_settings_admit(const pd_settings_t *cur, const pd_settings_t *cand, char *err, size_t err_len)
{
    (void)cur; (void)cand; (void)err; (void)err_len;
    if (g_admit_refuse) return ESP_ERR_NOT_ALLOWED;
    g_tokens++;
    return ESP_OK;
}
void pd_ext_settings_release(void) { g_tokens--; }
static int g_dur_count; /* Number of duration-write notifications. */
uint32_t pd_ext_settings_intent(const cJSON *root)
{
    const cJSON *pwr = cJSON_GetObjectItemCaseSensitive(root, "pwr");                            /* Power section. */
    const cJSON *cd = pwr != NULL ? cJSON_GetObjectItemCaseSensitive(pwr, "countdown_s") : NULL; /* Duration member. */

    return cJSON_IsNumber(cd) ? 1u : 0u; /* Bit 0: an explicit duration write, as the power extension reports. */
}
void pd_ext_settings_applied(uint32_t intent)
{
    if ((intent & 1u) != 0) {
        g_dur_count++;
    }
}

static void boot(void);
static esp_err_t api(const char *json);
/* Stored settings text of a namespace, from the settings-suite NVS stub. */
extern const char *fake_nvs_text(const char *ns);

/* Sets auto_off on a candidate and accepts: the typed owner update of the power family. */
static bool auto_off_true(pd_settings_t *cand, void *ctx, char *err, size_t err_len)
{
    (void)ctx;
    (void)err;
    (void)err_len;
    cand->pwr.auto_off = true;
    return true;
}

/* Contract: one typed owner update changes only its named field, persists, reports the power change bit, and keeps an
 * earlier API value in the stored record. Defect it catches: a typed write that replaces the whole power section, or
 * one that skips flash. Why no stronger test covers it: the owner task and NVS need ESP-IDF; this is the real store
 * function with the NVS boundary stubbed. */
static void test_typed_update(void)
{
    pd_settings_t s;
    uint32_t mask = 0;
    const char *text;

    boot();
    CHECK(api("{\"pwr\":{\"protect\":{\"limit_w\":1234}}}") == ESP_OK);
    g_changed = 0;
    CHECK(pd_settings_update(auto_off_true, NULL, true, &mask, NULL, 0) == ESP_OK);
    CHECK((mask & PD_CHG_POWER) != 0 && g_changed == 1 && g_tokens == 0);
    pd_settings_get(&s);
    CHECK(s.pwr.auto_off && s.pwr.protect.limit_w == 1234.0);
    text = fake_nvs_text("psfw");
    CHECK(text != NULL && strstr(text, "\"auto_off\":true") != NULL && strstr(text, "\"limit_w\":1234") != NULL);
}

/* Contract: the heater root member is refused as an unknown setting and commits nothing, through the production
 * power root rule. Defect: the old power block list named only light, source, and printer, so a heater member was
 * accepted and a foreign record could be written. Why no stronger test covers it: the root allow-list runs in the
 * shared store, and this suite links the real pd_settings.c and pwr_settings.c for the power family. */
static void test_foreign_root_rejected(void)
{
    const char *patch = "{\"heater\":{}}"; /* Root member of the heater family. */
    char err[96] = "";                      /* Refusal text. */
    uint32_t mask = 7;                      /* Changed groups, cleared by the call. */
    char *before;                           /* Record before the refused patch. */
    char *after;                            /* Record after the refused patch. */

    boot();
    before = pd_settings_to_json(true);
    CHECK(before != NULL);
    CHECK(pd_settings_apply_json(patch, strlen(patch), true, &mask, err, sizeof(err)) == ESP_ERR_INVALID_ARG);
    CHECK(mask == 0 && err[0] != '\0');
    after = pd_settings_to_json(true);
    CHECK(after != NULL && strcmp(before, after) == 0);
    free(before);
    free(after);
}

/* Applies a settings patch like the API does. */
static esp_err_t api(const char *json)
{
    char err[96];
    uint32_t mask = 0;
    return pd_settings_apply_json(json, strlen(json), true, &mask, err, sizeof(err));
}

/* Panda PWR descriptor values that the settings defaults use. */
static const pd_product_t k_product = {
    .family = PD_FAMILY_ID_POWER, .name = "Panda PWR", .model = "Panda PWR", .stock_project = "panda_pwr",
    .hostname_default = "pandapwr", .ap_ssid_prefix = "PandaPWR-", .ha_id = "panda_pwr",
    .ha_origin_name = "test", .ha_origin_url = "test", .button_gpio = -1, .diagnostics = false,
};

static void boot(void)
{
    static bool started; /* The store initializes once per process. */

    g_admit_refuse = 0;
    fake_nvs_fail_write = 0;
    if (!started) {
        started = true;
        pd_product_set(&k_product);
        CHECK(pd_settings_init() == ESP_OK);
    }
    CHECK(pd_settings_factory_reset() == ESP_OK);                 /* Defaults and a blank record for every test. */
    g_changed = 0;
    g_dur_count = 0;
}

/* Justification. Invariant: offered credentials are saved only when no station SSID exists, in one store transaction,
 * and leave setup_done and every other field alone. Defect it catches: a check-then-patch in the owner that a concurrent
 * API save slips between, or a save that marks setup as done. Why no existing test covers it: the helper is new. */
static void test_saves_only_into_empty_network(void)
{
    bool applied = true;
    pd_settings_t s;
    boot();
    pd_settings_get(&s);
    CHECK(s.sta_ssid[0] == '\0' && !s.setup_done);
    CHECK(pd_settings_apply_wifi_if_unset("HomeNet", "password1", &applied) == ESP_OK && applied);
    pd_settings_get(&s);
    CHECK(strcmp(s.sta_ssid, "HomeNet") == 0 && strcmp(s.sta_pass, "password1") == 0);
    CHECK(!s.setup_done && g_changed == 1 && (g_mask & PD_CHG_WIFI) != 0);
    CHECK(g_tokens == 0);                                              /* The admission token was released. */
    /* A second offer never overwrites the saved network. */
    g_changed = 0;
    CHECK(pd_settings_apply_wifi_if_unset("OtherNet", "password2", &applied) == ESP_OK && !applied);
    pd_settings_get(&s);
    CHECK(strcmp(s.sta_ssid, "HomeNet") == 0 && strcmp(s.sta_pass, "password1") == 0 && g_changed == 0);
}

static void test_does_not_overwrite_api_saved_network(void)
{
    bool applied = true;
    pd_settings_t s;
    boot();
    CHECK(pd_settings_apply_wifi_if_unset("", "", &applied) == ESP_ERR_INVALID_ARG || !applied); /* Empty SSID saves nothing. */
    boot();
    CHECK(api("{\"wifi\":{\"ssid\":\"ApiNet\",\"password\":\"apipassword\"}}") == ESP_OK);
    g_changed = 0;
    CHECK(pd_settings_apply_wifi_if_unset("TouchNet", "touchpass1", &applied) == ESP_OK && !applied);
    pd_settings_get(&s);
    CHECK(strcmp(s.sta_ssid, "ApiNet") == 0 && strcmp(s.sta_pass, "apipassword") == 0 && g_changed == 0);
}

static void test_failures_change_nothing(void)
{
    bool applied = true;
    pd_settings_t s;
    boot();
    /* Validation: a password of 1 to 7 characters is not accepted by the codec. */
    CHECK(pd_settings_apply_wifi_if_unset("HomeNet", "short", &applied) == ESP_ERR_INVALID_ARG && !applied);
    pd_settings_get(&s);
    CHECK(s.sta_ssid[0] == '\0' && g_changed == 0 && g_tokens == 0);
    /* The owner gate refuses. */
    g_admit_refuse = 1;
    CHECK(pd_settings_apply_wifi_if_unset("HomeNet", "password1", &applied) == ESP_ERR_NOT_ALLOWED && !applied);
    pd_settings_get(&s);
    CHECK(s.sta_ssid[0] == '\0' && g_changed == 0);
    g_admit_refuse = 0;
    /* The flash write fails: the current record stays empty and a later offer can still succeed. */
    fake_nvs_fail_write = 1;
    CHECK(pd_settings_apply_wifi_if_unset("HomeNet", "password1", &applied) != ESP_OK && !applied);
    fake_nvs_fail_write = 0;
    pd_settings_get(&s);
    CHECK(s.sta_ssid[0] == '\0' && g_changed == 0 && g_tokens == 0);
    CHECK(pd_settings_apply_wifi_if_unset("HomeNet", "password1", &applied) == ESP_OK && applied);
    /* An open network: an empty password is valid. */
    boot();
    CHECK(api("{\"wifi\":{\"ssid\":\"\"}}") == ESP_OK);
    CHECK(pd_settings_apply_wifi_if_unset("OpenNet", "", &applied) == ESP_OK && applied);
    pd_settings_get(&s);
    CHECK(strcmp(s.sta_ssid, "OpenNet") == 0 && s.sta_pass[0] == '\0');
}

/* The store writes no event-log text of its own for this call, so credentials cannot reach the event log from it. */
static void test_no_credentials_in_event_log(void)
{
    bool applied = false;
    pd_event_t ev[40];
    size_t i, n;
    boot();
    pd_log_clear();
    CHECK(pd_settings_apply_wifi_if_unset("SecretNetName", "secretpassword", &applied) == ESP_OK && applied);
    n = pd_log_get(ev, 40, NULL);
    for (i = 0; i < n; i++) {
        CHECK(strstr(ev[i].msg, "SecretNetName") == NULL && strstr(ev[i].msg, "secretpassword") == NULL);
    }
}

/* Contract: one explicit countdown duration write notifies the owner, and the committed duration is readable from the
 * store after the apply, including a write of the stored value; a patch without the field or a refused patch reports
 * nothing. Defect it catches: a boolean dirty flag that loses repeated writes, a notification driven by the change mask
 * so an unchanged value never reloads the shown time left, or a notification that carries a value of its own instead of
 * the committed one. Why no stronger test covers it: the owner ring and flash need ESP-IDF; this is the store seam. */
static void test_duration_write_notification(void)
{
    pd_settings_t s;

    boot();
    CHECK(api("{\"pwr\":{\"countdown_s\":60}}") == ESP_OK);
    pd_settings_get(&s);
    CHECK(g_dur_count == 1 && s.pwr.countdown_s == 60);
    CHECK(api("{\"pwr\":{\"countdown_s\":60}}") == ESP_OK);      /* Unchanged value: the intent still arrives. */
    pd_settings_get(&s);
    CHECK(g_dur_count == 2 && s.pwr.countdown_s == 60);
    CHECK(api("{\"pwr\":{\"countdown_s\":0}}") == ESP_OK);
    pd_settings_get(&s);
    CHECK(g_dur_count == 3 && s.pwr.countdown_s == 0);
    CHECK(api("{\"pwr\":{\"auto_off\":true}}") == ESP_OK);       /* No duration field: no notification. */
    CHECK(g_dur_count == 3);
    CHECK(api("{\"pwr\":{\"countdown_s\":4294967296}}") != ESP_OK); /* Refused: nothing is admitted or reported. */
    pd_settings_get(&s);
    CHECK(g_dur_count == 3 && s.pwr.countdown_s == 0);
}

int main(void)
{
    RUN(test_saves_only_into_empty_network);
    RUN(test_does_not_overwrite_api_saved_network);
    RUN(test_failures_change_nothing);
    RUN(test_no_credentials_in_event_log);
    RUN(test_duration_write_notification);
    RUN(test_typed_update);
    RUN(test_foreign_root_rejected);
    REPORT();
}
