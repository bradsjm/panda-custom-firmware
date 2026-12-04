/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for pd_settings_apply_wifi_if_unset(): the empty-network check and the save happen in one settings store
 * transaction, a stored network is never overwritten, a rejected or failed save changes nothing, setup_done is never
 * set, and no credential reaches the event log.
 *
 * Contract: products/pwr/API.md and the shared settings store define the Touch credential routes. apply_wifi_if_unset
 * saves only when no station SSID exists, and an empty SSID is accepted as a no-op; the owner calls it for both the raw
 * link record and cmd 8. A successful explicit pwr.countdown_s write notifies the owner, also when the value did not
 * change; the notification carries no value, and the owner reads the committed duration from the store.
 * Defect that makes these tests fail: a check-then-save race that overwrites a network saved between the two steps,
 * a failed or refused save that still sets the new network in RAM, setup_done set by this route, a password written
 * to the event log, a second credential route that replaces a saved network, a duration notification that runs
 * before the commit, only on a changed mask, or with a value of its own, or an OTA drain that loses a write admitted
 * before the hold, admits a writer after the hold, or checks admission outside the writer lock.
 * Why no stronger test covers it: the HTTP and ESP-NOW callers, the settings lock, and NVS need ESP-IDF, so the host
 * runs the real settings-store function with the NVS boundary stubbed. No other suite calls this function, and a
 * device test could not inject the concurrent API save or the NVS write failure. The extension intent hook forwards to
 * the shipped pwr_settings_intent() (linked from pwr_settings.c), as pwr_ext.c does: the suite proves that the store
 * classifies the parsed document and notifies only after the commit. */
#include <pthread.h>
#include <string.h>

#include "pd.h"
#include "nvs.h"
#include "pd_ext.h"
#include "pwr_settings.h"
#include "freertos/semphr.h"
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
/* Handle of the settings writer lock, recorded from the first write pass of the process. */
static SemaphoreHandle_t g_writer_lock;
/* Result of a non-blocking probe of the writer lock inside the last admission call: 0 means the admitting
 * thread did not hold it. The writer pass must hold s_wr from admission through commit. */
static int g_admit_try;
esp_err_t pd_ext_settings_admit(const pd_settings_t *cur, const pd_settings_t *cand, char *err, size_t err_len)
{
    (void)cur; (void)cand; (void)err; (void)err_len;
    if (g_writer_lock != NULL) {
        g_admit_try = pthread_mutex_trylock(g_writer_lock);
        if (g_admit_try == 0) {
            pthread_mutex_unlock(g_writer_lock); /* Admission ran without the writer lock: the barrier is broken. */
        }
    }
    if (g_admit_refuse) {
        snprintf(err, err_len, "OTA upload is running");
        return ESP_ERR_NOT_ALLOWED;
    }
    return ESP_OK;
}
static int g_dur_count;             /* Number of duration-write notifications. */
static bool g_intent_saw_duration;  /* Whether the document that the store classified held pwr.countdown_s. */
static uint32_t g_seen_intent;      /* Intent that the notification carried. */
static uint32_t g_seen_duration;    /* Stored duration that is readable when the notification runs. */
/* The power extension hook forwards to the shipped classifier, as pwr_ext.c does; pwr_ext.c itself needs ESP-IDF. */
uint32_t pd_ext_settings_intent(const cJSON *root)
{
    uint32_t intent = pwr_settings_intent(root); /* Classification of the shipped rule. */

    /* The store must hand the classifier the parsed document itself, before it frees the tree. */
    g_intent_saw_duration = intent != 0;
    return intent;
}
void pd_ext_settings_applied(uint32_t intent)
{
    pd_settings_t s; /* Store snapshot at notification time. */

    g_seen_intent = intent;
    pd_settings_get(&s);
    g_seen_duration = s.pwr.countdown_s;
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
    CHECK((mask & PD_CHG_POWER) != 0 && g_changed == 1);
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
    .ha_origin_name = "test", .ha_origin_url = "test", .button_gpio = -1,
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
    g_intent_saw_duration = false;
    g_seen_intent = 0;
    g_seen_duration = 0;
    semphr_test_before_hook = NULL;
    semphr_test_before_handle = NULL;
}

/* Runs inside the next take of the writer lock: another writer saves a network first. */
static void inject_api_saved_network(void)
{
    semphr_test_before_hook = NULL; /* One injection only: the nested write must not re-enter this hook. */
    semphr_test_before_handle = NULL;
    CHECK(api("{\"wifi\":{\"ssid\":\"ApiNet\",\"password\":\"apipassword\"}}") == ESP_OK);
}

/** Records the writer lock: the first lock that one settings write takes, because every writer holds it before it
 * reads the store. */
static void learn_writer_lock(void)
{
    semphr_test_take_count = 0;
    CHECK(api("{}") == ESP_OK);
    CHECK(semphr_test_take_count >= 1);
    g_writer_lock = semphr_test_takes[0];
}

/* Justification. Invariant: offered credentials are saved only when no station SSID exists, in one store
 * transaction, and leave setup_done and every other field alone.
 * Defect it catches: a check-then-save that writes over a network another writer stored, either before the call starts
 * or between its first read and its writer lock; or a save that marks setup as done.
 * Why no existing test covers it: the helper is new, and the writer-lock interleaving is the only way to tell an atomic
 * check-then-save from a read outside the lock. */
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
    /* A second offer never overwrites the saved network. */
    g_changed = 0;
    CHECK(pd_settings_apply_wifi_if_unset("OtherNet", "password2", &applied) == ESP_OK && !applied);
    pd_settings_get(&s);
    CHECK(strcmp(s.sta_ssid, "HomeNet") == 0 && strcmp(s.sta_pass, "password1") == 0 && g_changed == 0);
    /* A network that the API saved before the offer starts is kept, with no write and no change event. */
    boot();
    CHECK(api("{\"wifi\":{\"ssid\":\"ApiNet\",\"password\":\"apipassword\"}}") == ESP_OK);
    g_changed = 0;
    CHECK(pd_settings_apply_wifi_if_unset("TouchNet", "touchpass1", &applied) == ESP_OK && !applied);
    pd_settings_get(&s);
    CHECK(strcmp(s.sta_ssid, "ApiNet") == 0 && strcmp(s.sta_pass, "apipassword") == 0 && g_changed == 0);
    /* A network that another writer saves after this call starts but before it takes the writer lock is kept too:
     * the offer reads the store under the lock instead of trusting an earlier read. */
    boot();
    learn_writer_lock();
    semphr_test_before_handle = g_writer_lock;
    semphr_test_before_hook = inject_api_saved_network;
    applied = true;
    CHECK(pd_settings_apply_wifi_if_unset("TouchNet", "touchpass1", &applied) == ESP_OK && !applied);
    semphr_test_before_handle = NULL;
    semphr_test_before_hook = NULL;
    pd_settings_get(&s);
    CHECK(strcmp(s.sta_ssid, "ApiNet") == 0 && strcmp(s.sta_pass, "apipassword") == 0);
}

static void test_failures_change_nothing(void)
{
    bool applied = true;
    pd_settings_t s;
    boot();
    /* An empty SSID is not a network: the offer succeeds as a no-op and stores nothing. */
    CHECK(pd_settings_apply_wifi_if_unset("", "", &applied) == ESP_OK && !applied);
    pd_settings_get(&s);
    CHECK(s.sta_ssid[0] == '\0' && s.sta_pass[0] == '\0' && g_changed == 0);
    /* Validation: a password of 1 to 7 characters is not accepted by the codec. */
    CHECK(pd_settings_apply_wifi_if_unset("HomeNet", "short", &applied) == ESP_ERR_INVALID_ARG && !applied);
    pd_settings_get(&s);
    CHECK(s.sta_ssid[0] == '\0' && g_changed == 0);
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
    CHECK(s.sta_ssid[0] == '\0' && g_changed == 0);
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

/* Contract: the store classifies the parsed patch itself and one explicit countdown duration write notifies the owner
 * after the commit, and the committed duration is readable from the store when the notification runs, also for a write
 * of the stored value; a patch whose intent is zero or a refused patch notifies nothing. Defect it catches: a
 * classification of a freed or empty document, a notification before the commit, so the owner reloads the previous
 * duration, a notification driven by the change mask so an unchanged value never reloads the shown time left, and a
 * notification that carries a value of its own instead of leaving the owner to read the record. The classifier is the
 * shipped pwr_settings_intent(); the owner ring lives in pwr_control.c, which this suite does not link, so the
 * notification is recorded at the extension hook. Why no stronger test covers it: the owner ring and
 * flash need ESP-IDF; this is the store seam. */
static void test_duration_write_notification(void)
{
    pd_settings_t s;

    boot();
    CHECK(api("{\"pwr\":{\"countdown_s\":60}}") == ESP_OK);
    pd_settings_get(&s);
    CHECK(g_dur_count == 1 && s.pwr.countdown_s == 60);
    CHECK(g_intent_saw_duration); /* The store classified the patch document, not an empty or freed one. */
    CHECK(g_seen_intent == 1u && g_seen_duration == 60); /* The notification sees the committed value. */
    CHECK(api("{\"pwr\":{\"countdown_s\":60}}") == ESP_OK); /* Unchanged value: the intent still arrives. */
    CHECK(g_dur_count == 2 && g_seen_duration == 60);
    CHECK(api("{\"pwr\":{\"countdown_s\":0}}") == ESP_OK);
    CHECK(g_dur_count == 3 && g_seen_duration == 0); /* The committed value, not the previous 60. */
    /* A patch without a duration field: the shipped classifier reports no duration intent. */
    CHECK(api("{\"pwr\":{\"auto_off\":true}}") == ESP_OK);
    CHECK(g_dur_count == 3 && g_seen_intent == 0u && g_seen_duration == 0);
    CHECK(!g_intent_saw_duration);
    CHECK(api("{\"pwr\":{\"countdown_s\":4294967296}}") != ESP_OK); /* Refused: nothing is committed or reported. */
    pd_settings_get(&s);
    CHECK(g_dur_count == 3 && s.pwr.countdown_s == 0 && g_seen_duration == 0);
}

/* Contract: the store side of the OTA start barrier. A write that passed admission holds s_wr through its commit,
 * so a pd_settings_flush after the hold returns only after that write committed; admission itself runs with s_wr
 * held, and a refused writer changes nothing.
 * Defect it catches: an admission check outside the writer lock (the probe trylock then succeeds), a flush that
 * does not wait for an admitted write, or a refused write that still changes the record or flash. The owner suite
 * (test_owner_applies_ota_after_earlier_command) covers the owner side: the hold closes, then one flush runs.
 * Why no stronger test covers it: only this suite links the real writer pass with a scripted admission gate; the
 * owner ring test cannot inject the store lock and the device cannot stage the interleaving. */
static void test_ota_barrier(void)
{
    pd_settings_t s;    /* Store snapshot. */
    const char *text;   /* Stored record text. */
    char err[96] = {0}; /* Refusal text. */
    uint32_t mask = 0;  /* Changed groups. */
    const char *on = "{\"pwr\":{\"auto_off\":true}}";   /* Pre-hold RAM-only write. */
    const char *off = "{\"pwr\":{\"auto_off\":false}}"; /* Post-hold refused write. */

    boot();
    learn_writer_lock();
    CHECK(pd_settings_apply_json(on, strlen(on), false, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(g_admit_try != 0); /* The admitting thread held the writer lock: a non-recursive trylock fails. */
    CHECK((mask & PD_CHG_POWER) != 0);
    text = fake_nvs_text("psfw");
    CHECK(text == NULL || strstr(text, "\"auto_off\":true") == NULL); /* Not yet saved. */
    /* The OTA hold closes admission; the drain flushes the admitted write before it returns. */
    g_admit_refuse = 1;
    CHECK(pd_settings_flush() == ESP_OK);
    text = fake_nvs_text("psfw");
    CHECK(text != NULL && strstr(text, "\"auto_off\":true") != NULL);
    /* A writer after the hold is refused and changes nothing. */
    CHECK(pd_settings_apply_json(off, strlen(off), true, &mask, err, sizeof(err)) == ESP_ERR_NOT_ALLOWED);
    CHECK(mask == 0);
    pd_settings_get(&s);
    CHECK(s.pwr.auto_off);
    text = fake_nvs_text("psfw");
    CHECK(text != NULL && strstr(text, "\"auto_off\":true") != NULL);
    g_admit_refuse = 0;
}

int main(void)
{
    RUN(test_ota_barrier);
    RUN(test_saves_only_into_empty_network);
    RUN(test_failures_change_nothing);
    RUN(test_no_credentials_in_event_log);
    RUN(test_duration_write_notification);
    RUN(test_typed_update);
    RUN(test_foreign_root_rejected);
    REPORT();
}
