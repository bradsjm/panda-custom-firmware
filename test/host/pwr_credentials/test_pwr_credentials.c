/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for pd_settings_apply_wifi_if_unset(): the empty-network check and the save happen in one settings store
 * transaction, a stored network is never overwritten, a rejected or failed save changes nothing, setup_done is never
 * set, and no credential reaches the event log.
 *
 * Contract: products/pwr/API.md and the shared settings store define the Touch credential routes. apply_wifi_if_unset
 * saves only when no station network exists. replace_wifi always replaces a non-empty pair (stock cmd 8), keeps
 * setup_done and every other field, and marks the record dirty without waiting for flash. A successful explicit
 * pwr.countdown_s write notifies the owner with the admitted value, also when the value did not change.
 * Defect that makes these tests fail: a check-then-save race that overwrites a network saved between the two steps,
 * a failed or refused save that still sets the new network in RAM, setup_done set by this route, or a password
 * written to the event log.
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
esp_err_t nvs_erase_key(nvs_handle_t h, const char *key) { (void)key; return nvs_erase_all(h); }
void pd_ext_settings_defaults(pd_settings_t *s) { pwr_settings_defaults(&s->pwr); }
bool pd_ext_settings_patch(pd_ext_settings_stage_t stage, pd_settings_t *s, const pd_settings_t *before,
                           const cJSON *root, bool load, char *err, size_t err_len)
{
    (void)before;
    if (stage == PD_EXT_SETTINGS_BEFORE_HA) return pwr_settings_reject_foreign(root, err, err_len);
    return pwr_settings_patch(&s->pwr, root, load, err, err_len);
}
bool pd_ext_settings_json(pd_ext_settings_stage_t stage, cJSON *root, const pd_settings_t *s, bool credentials)
{
    (void)credentials;
    if (stage == PD_EXT_SETTINGS_BEFORE_HA) return true;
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
static uint32_t g_dur_writes[8]; /* Values of the duration-write notifications. */
static int g_dur_count;          /* Number of duration-write notifications. */
void pd_power_countdown_duration_written(uint32_t seconds)
{
    if (g_dur_count < (int)(sizeof(g_dur_writes) / sizeof(g_dur_writes[0]))) {
        g_dur_writes[g_dur_count] = seconds;
    }
    g_dur_count++;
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
    n = pd_log_get(ev, 40);
    for (i = 0; i < n; i++) {
        CHECK(strstr(ev[i].msg, "SecretNetName") == NULL && strstr(ev[i].msg, "secretpassword") == NULL);
    }
}

/* Contract: replace_wifi replaces an existing station network (stock cmd 8), in one transaction, and marks the record
 * dirty instead of writing flash. Defect it catches: the old if-unset route that silently ignored a second record, a
 * replacement that clears setup_done, or a caller that waits for a flash write. Why no stronger test covers it: the
 * ESP-NOW caller and NVS need ESP-IDF; this is the real store function with the NVS boundary stubbed. */
static void test_replace_wifi_replaces_existing(void)
{
    bool applied = false;
    pd_settings_t s;

    boot();
    CHECK(api("{\"wifi\":{\"ssid\":\"OldNet\",\"password\":\"oldpass1\"}}") == ESP_OK);
    pd_settings_get(&s);
    g_changed = 0;
    CHECK(pd_settings_replace_wifi("TouchNet", "touchpass1", &applied) == ESP_OK && applied);
    pd_settings_get(&s);
    CHECK(strcmp(s.sta_ssid, "TouchNet") == 0 && strcmp(s.sta_pass, "touchpass1") == 0);
    CHECK(g_changed == 1 && (g_mask & PD_CHG_WIFI) != 0 && g_tokens == 0);
    /* The same pair again is a repeated success and still notifies, as the stock applies and notifies again. */
    g_changed = 0;
    applied = true;
    CHECK(pd_settings_replace_wifi("TouchNet", "touchpass1", &applied) == ESP_OK && !applied);
    CHECK(g_changed == 1);
    /* Empty or over-long fields change nothing. */
    g_changed = 0;
    CHECK(pd_settings_replace_wifi("", "touchpass1", &applied) == ESP_ERR_INVALID_ARG && !applied);
    CHECK(pd_settings_replace_wifi("TouchNet",
                                   "0123456789012345678901234567890123456789012345678901234567890123456789",
                                   &applied) == ESP_ERR_INVALID_ARG && !applied); /* 70 characters: the field holds 64. */
    CHECK(g_changed == 0 && g_tokens == 0);
    pd_settings_get(&s);
    CHECK(strcmp(s.sta_ssid, "TouchNet") == 0);
}

/* Contract: one explicit countdown duration write reports its admitted value to the owner, including a write of the
 * stored value; a patch without the field or a refused patch reports nothing. Defect it catches: a boolean dirty flag
 * that loses repeated writes, or a notification driven by the change mask so an unchanged value never reloads the
 * shown time left. Why no stronger test covers it: the owner ring and flash need ESP-IDF; this is the store seam. */
static void test_duration_write_notification(void)
{
    boot();
    CHECK(api("{\"pwr\":{\"countdown_s\":60}}") == ESP_OK);
    CHECK(g_dur_count == 1 && g_dur_writes[0] == 60);
    CHECK(api("{\"pwr\":{\"countdown_s\":60}}") == ESP_OK);      /* Unchanged value: the intent still arrives. */
    CHECK(g_dur_count == 2 && g_dur_writes[1] == 60);
    CHECK(api("{\"pwr\":{\"countdown_s\":0}}") == ESP_OK);
    CHECK(g_dur_count == 3 && g_dur_writes[2] == 0);
    CHECK(api("{\"pwr\":{\"auto_off\":true}}") == ESP_OK);       /* No duration field: no notification. */
    CHECK(g_dur_count == 3);
    CHECK(api("{\"pwr\":{\"countdown_s\":4294967296}}") != ESP_OK); /* Refused: nothing is admitted or reported. */
    CHECK(g_dur_count == 3);
}

int main(void)
{
    RUN(test_saves_only_into_empty_network);
    RUN(test_does_not_overwrite_api_saved_network);
    RUN(test_failures_change_nothing);
    RUN(test_no_credentials_in_event_log);
    RUN(test_replace_wifi_replaces_existing);
    RUN(test_duration_write_notification);
    REPORT();
}
