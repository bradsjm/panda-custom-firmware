/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Persistent settings: one JSON record in NVS namespace "psfw", key "cfg".
 * Owner: core. Contract: pd.h "Settings". Wire shape: docs/API.md "Settings document".
 * The stored record keeps only "version" and the fields that differ from pd_settings_defaults(),
 * and it omits empty objects; the load path starts from the defaults and applies it as a patch.
 *
 * Locking: s_wr serializes writers and is held across validation and the flash write. s_lock
 * guards only the in-memory record and is held for a struct copy. pd_settings_changed() is
 * always called with both locks released.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

#include "pd.h"
#include "pd_ext.h"
#include "pd_settings_codec.h"

/** Log tag of this module. */
static const char *TAG = "ps_settings";

/** NVS namespace of this firmware. The stock namespace "app_nvs" is never opened. */
#define PD_NVS_NS "psfw"
/** NVS key of the settings record. */
#define PD_NVS_KEY "cfg"
/** Largest stored record in bytes, including the terminating zero. The heater record has a larger bound. */
#ifdef PD_FAMILY_HEATER
#define PD_RECORD_MAX 3072
#else
#define PD_RECORD_MAX 2048
#endif
/** Largest settings document accepted by pd_settings_apply_json(). */
#define PD_DOC_MAX 8192
/** Current settings schema version. */
#define PD_SETTINGS_VERSION 1

/** Lock for the in-memory record. NULL before pd_settings_init(). */
static SemaphoreHandle_t s_lock;
/** Lock that serializes writers across validation and the flash write. */
static SemaphoreHandle_t s_wr;
/** The current settings. Guarded by s_lock. */
static pd_settings_t s_cur;
/** Counter of applied changes. Guarded by s_lock. */
static uint32_t s_version;
/** True when s_cur differs from the flash record. Guarded by s_wr. */
static bool s_dirty;
/**
 * Scratch record of the running writer: a copy of the current record, with its patch or typed change.
 * Guarded by s_wr, so only one writer uses it at a time. It is static because a record is too large
 * for a task stack.
 */
static pd_settings_t s_cand;
/**
 * Settings before the patch of patch_settings(), which the extension source rules compare against.
 * Guarded by s_wr. Every patch_settings() caller holds s_wr, or is pd_settings_init().
 */
static pd_settings_t s_before;
/**
 * Factory defaults that record_tree() prunes against, the base of the load path. Guarded by s_wr.
 * Every record_tree() caller (serialize_record() from commit_candidate(), pd_settings_flush(), and
 * pd_settings_init()) holds s_wr.
 */
static pd_settings_t s_defs;

/** Wire names of the hotspot modes, indexed by pd_ap_mode_t. */
static const char *const s_ap_modes[] = {"auto", "always", "off"};
/** Wire names of the languages. */
static const char *const s_langs[] = {"en", "zh"};

/** Number of elements of a static array. */
#define COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))

/* ------------------------------------------------------------------------------------------
 * Defaults
 * ---------------------------------------------------------------------------------------- */

void pd_settings_defaults(pd_settings_t *s)
{
    uint8_t mac[6] = {0}; /* Station MAC address, source of the hotspot name. */

    memset(s, 0, sizeof(*s));
    s->version = PD_SETTINGS_VERSION;
    snprintf(s->hostname, sizeof(s->hostname), "%s", pd_product()->hostname_default);
    strcpy(s->lang, "en");
    s->ap_mode = PD_AP_AUTO;
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(s->ap_ssid, sizeof(s->ap_ssid), "%s%02X%02X", pd_product()->ap_ssid_prefix, mac[4], mac[5]);
    strcpy(s->ap_pass, PD_AP_PASS_DEFAULT);
    strcpy(s->ap_ip, PD_AP_IP_DEFAULT);
    s->ha_port = 1883;
    s->ha_discovery = true;
    pd_ext_settings_defaults(s);
}

/* ------------------------------------------------------------------------------------------
 * Validation helpers
 * ---------------------------------------------------------------------------------------- */

/** Returns true when s is a valid host name label list: letters, digits, hyphens, 1..31 chars. */
static bool valid_hostname(const char *s)
{
    size_t n = strlen(s); /* Length of the name. */
    size_t i;             /* Character index. */

    if (n == 0 || n >= PD_LEN_HOST || s[0] == '-' || s[n - 1] == '-') {
        return false;
    }
    for (i = 0; i < n; i++) {
        char c = s[i]; /* Current character. */
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-')) {
            return false;
        }
    }
    return true;
}

/** Applies the "device" section of a patch. */
static bool patch_device(pd_settings_t *s, const cJSON *sec, verr_t *e)
{
    int lang = 0;  /* Language index. */
    int i;         /* Table index. */

    if (sec == NULL) {
        return true;
    }
    if (!pd_codec_rd_str(sec, "device.", "hostname", s->hostname, sizeof(s->hostname), 1, false, e)) {
        return false;
    }
    if (!valid_hostname(s->hostname)) {
        return pd_codec_bad(e, "device.hostname may use letters, digits, and hyphens only");
    }
    for (i = 0; i < (int)COUNT_OF(s_langs); i++) {
        if (strcmp(s->lang, s_langs[i]) == 0) {
            lang = i;
        }
    }
    if (!pd_codec_rd_enum(sec, "device.", "lang", s_langs, COUNT_OF(s_langs), &lang, e)) {
        return false;
    }
    snprintf(s->lang, sizeof(s->lang), "%s", s_langs[lang]);
    return pd_codec_rd_bool(sec, "device.", "setup_done", &s->setup_done, e);
}

/** Applies the "wifi" section of a patch. */
static bool patch_wifi(pd_settings_t *s, const cJSON *sec, verr_t *e)
{
    int mode = (int)s->ap_mode; /* Hotspot mode index. */
    char old_ssid[PD_LEN_SSID]; /* Station SSID before this patch. */

    if (sec == NULL) {
        return true;
    }
    snprintf(old_ssid, sizeof(old_ssid), "%s", s->sta_ssid);
    if (!pd_codec_rd_str(sec, "wifi.", "ssid", s->sta_ssid, sizeof(s->sta_ssid), 0, true, e)) {
        return false;
    }
    /* A new network without a new password is an open network, so the old password must go. */
    if (strcmp(old_ssid, s->sta_ssid) != 0) {
        const cJSON *pw = cJSON_GetObjectItemCaseSensitive(sec, "password"); /* New password field. */
        if (!cJSON_IsString(pw) || pw->valuestring == NULL || pw->valuestring[0] == '\0') {
            s->sta_pass[0] = '\0';
        }
    }
    if (!pd_codec_rd_secret(sec, "wifi.", "password", s->sta_pass, sizeof(s->sta_pass), 8, e) ||
        !pd_codec_rd_enum(sec, "wifi.", "ap_mode", s_ap_modes, COUNT_OF(s_ap_modes), &mode, e) ||
        !pd_codec_rd_str(sec, "wifi.", "ap_ssid", s->ap_ssid, sizeof(s->ap_ssid), 1, false, e) ||
        !pd_codec_rd_secret(sec, "wifi.", "ap_password", s->ap_pass, sizeof(s->ap_pass) - 1, 8, e) ||
        !pd_codec_rd_ip(sec, "wifi.", "ap_ip", s->ap_ip, sizeof(s->ap_ip), true, e)) {
        return false;
    }
    s->ap_mode = (pd_ap_mode_t)mode;
    if (s->ap_ip[0] == '\0') {
        strcpy(s->ap_ip, PD_AP_IP_DEFAULT);
    }
    return true;
}

/** Applies the "ha" section of a patch. */
static bool patch_ha(pd_settings_t *s, const cJSON *sec, verr_t *e)
{
    if (sec == NULL) {
        return true;
    }
    return pd_codec_rd_bool(sec, "ha.", "enabled", &s->ha_enabled, e) &&
           pd_codec_rd_str(sec, "ha.", "host", s->ha_host, sizeof(s->ha_host), 0, true, e) &&
           pd_codec_rd_u16(sec, "ha.", "port", 1, 65535, &s->ha_port, e) &&
           pd_codec_rd_str(sec, "ha.", "user", s->ha_user, sizeof(s->ha_user), 0, true, e) &&
           pd_codec_rd_secret(sec, "ha.", "password", s->ha_pass, sizeof(s->ha_pass), 1, e) &&
           pd_codec_rd_bool(sec, "ha.", "discovery", &s->ha_discovery, e);
}

/**
 * Applies a settings patch to s. Returns false with a plain-language message in e when any
 * field is invalid. s may be partly changed on failure, so callers pass a copy.
 * With load set, the patch is a stored record: the source change rule and the mode check are
 * skipped, because pd_settings_init() migrates the pair afterwards.
 */
static bool patch_settings(pd_settings_t *s, const cJSON *root, char *err, size_t err_len, bool load)
{
    verr_t ve = {err, err_len}; /* Error message destination. */
    const cJSON *sec = NULL;    /* Current section. */
    int ver = 0;                /* Schema version of the document. */
    bool found = false;         /* True when the version member exists. */

    s_before = *s; /* Settings before the patch, for the extension source rules. */
    if (!cJSON_IsObject(root)) {
        return pd_codec_bad(&ve, "Settings must be a JSON object");
    }
    /* Only the core members and the members of this product family are accepted at the root. */
    for (const cJSON *child = root->child; child != NULL; child = child->next) {
        if (child->string == NULL ||
            (strcmp(child->string, "version") != 0 && strcmp(child->string, "device") != 0 &&
             strcmp(child->string, "wifi") != 0 && strcmp(child->string, "ha") != 0 &&
             !pd_ext_settings_root(child->string))) {
            return pd_codec_bad(&ve, "%s is not a setting of this product", child->string != NULL ? child->string : "");
        }
    }
    if (!pd_codec_rd_int(root, "", "version", 0, 100000, &ver, &found, &ve)) {
        return false;
    }
    if (found && ver != PD_SETTINGS_VERSION) {
        return pd_codec_bad(&ve, "This settings file version (%d) is not supported", ver);
    }
    if (!pd_codec_rd_section(root, "device", &sec, &ve) || !patch_device(s, sec, &ve) ||
        !pd_codec_rd_section(root, "wifi", &sec, &ve) || !patch_wifi(s, sec, &ve)) {
        return false;
    }
    if (!pd_codec_rd_section(root, "ha", &sec, &ve) || !patch_ha(s, sec, &ve)) {
        return false;
    }
    if (s->ha_enabled && s->ha_host[0] == '\0') {
        return pd_codec_bad(&ve, "ha.host is needed when Home Assistant is enabled");
    }
    if (!pd_ext_settings_patch(s, &s_before, root, load, err, err_len)) {
        return false;
    }
    s->version = PD_SETTINGS_VERSION;
    return true;
}

/* ------------------------------------------------------------------------------------------
 * Serialization
 * ---------------------------------------------------------------------------------------- */

/** Builds the full settings document. Caller frees the result with cJSON_Delete(). */
static cJSON *settings_tree(const pd_settings_t *s, bool credentials)
{
    cJSON *root = cJSON_CreateObject(); /* Document root. */
    cJSON *dev, *wifi, *ha; /* Section objects. */
    bool ok = root != NULL;             /* True while no allocation failed. */

    if (!ok) {
        return NULL;
    }
    ok = cJSON_AddNumberToObject(root, "version", s->version) != NULL;

    dev = cJSON_AddObjectToObject(root, "device");
    ok = ok && dev != NULL && cJSON_AddStringToObject(dev, "hostname", s->hostname) &&
         cJSON_AddStringToObject(dev, "lang", s->lang) && cJSON_AddBoolToObject(dev, "setup_done", s->setup_done);

    wifi = cJSON_AddObjectToObject(root, "wifi");
    ok = ok && wifi != NULL && cJSON_AddStringToObject(wifi, "ssid", s->sta_ssid) &&
         pd_codec_add_secret(wifi, "password", s->sta_pass, credentials) &&
         cJSON_AddStringToObject(wifi, "ap_mode", s_ap_modes[s->ap_mode]) &&
         cJSON_AddStringToObject(wifi, "ap_ssid", s->ap_ssid) &&
         pd_codec_add_secret(wifi, "ap_password", s->ap_pass, credentials) &&
         cJSON_AddStringToObject(wifi, "ap_ip", s->ap_ip);

    ha = cJSON_AddObjectToObject(root, "ha");
    ok = ok && ha != NULL && cJSON_AddBoolToObject(ha, "enabled", s->ha_enabled) &&
         cJSON_AddStringToObject(ha, "host", s->ha_host) && cJSON_AddNumberToObject(ha, "port", s->ha_port) &&
         cJSON_AddStringToObject(ha, "user", s->ha_user) && pd_codec_add_secret(ha, "password", s->ha_pass, credentials) &&
         cJSON_AddBoolToObject(ha, "discovery", s->ha_discovery);

    ok = ok && pd_ext_settings_json(root, s, credentials);
    if (!ok) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

/** Serializes s to compact JSON. Caller frees the text with free(). */
static char *serialize_settings(const pd_settings_t *s, bool credentials)
{
    cJSON *tree = settings_tree(s, credentials); /* Document tree. */
    char *text;                                  /* Printed JSON. */

    if (tree == NULL) {
        return NULL;
    }
    text = cJSON_PrintUnformatted(tree);
    cJSON_Delete(tree);
    return text;
}

/**
 * Removes the members of node that match the same member of defs, and the objects left empty.
 * The "version" member is always kept, so a record without other members is {"version":1}.
 */
static void prune_defaults(cJSON *node, const cJSON *defs)
{
    cJSON *child = node->child; /* Current member of node. */
    cJSON *next;                /* Member after child. */

    while (child != NULL) {
        next = child->next;
        if (child->string != NULL && strcmp(child->string, "version") != 0) {
            const cJSON *d = cJSON_GetObjectItemCaseSensitive(defs, child->string); /* Same member of defs. */
            if (cJSON_IsObject(child) && cJSON_IsObject(d)) {
                prune_defaults(child, d);
                if (child->child == NULL) {
                    cJSON_DeleteItemFromObjectCaseSensitive(node, child->string);
                }
            } else if (d != NULL && cJSON_Compare(child, d, true)) {
                cJSON_DeleteItemFromObjectCaseSensitive(node, child->string);
            }
        }
        child = next;
    }
}

/**
 * Builds the NVS record tree: the schema version plus every member that differs from
 * pd_settings_defaults(). The defaults are the same base that the load path starts from, so the
 * MAC-based hotspot SSID and every other fixed default are absent from the record.
 */
static cJSON *record_tree(const pd_settings_t *s)
{
    cJSON *root; /* Sparse record. */
    cJSON *base; /* Default settings document. */

    pd_settings_defaults(&s_defs);
    root = settings_tree(s, true);
    base = settings_tree(&s_defs, true);
    if (root == NULL || base == NULL) {
        cJSON_Delete(root);
        cJSON_Delete(base);
        return NULL;
    }
    prune_defaults(root, base);
    cJSON_Delete(base);
    return root;
}

/** Serializes the sparse NVS record of s. Caller frees the text with free(). */
static char *serialize_record(const pd_settings_t *s)
{
    cJSON *tree = record_tree(s); /* Sparse record tree. */
    char *text;                   /* Printed JSON. */

    if (tree == NULL) {
        return NULL;
    }
    text = cJSON_PrintUnformatted(tree);
    cJSON_Delete(tree);
    return text;
}

/* ------------------------------------------------------------------------------------------
 * Change detection and persistence
 * ---------------------------------------------------------------------------------------- */

/** Returns the PD_CHG_* mask of the groups in which a and b differ. */
static uint32_t diff_mask(const pd_settings_t *a, const pd_settings_t *b)
{
    uint32_t m = 0; /* Changed groups. */

    if (strcmp(a->hostname, b->hostname) || strcmp(a->lang, b->lang) || a->setup_done != b->setup_done) {
        m |= PD_CHG_DEVICE;
    }
    if (strcmp(a->sta_ssid, b->sta_ssid) || strcmp(a->sta_pass, b->sta_pass) || a->ap_mode != b->ap_mode ||
        strcmp(a->ap_ssid, b->ap_ssid) || strcmp(a->ap_pass, b->ap_pass) || strcmp(a->ap_ip, b->ap_ip)) {
        m |= PD_CHG_WIFI;
    }
    if (a->ha_enabled != b->ha_enabled || strcmp(a->ha_host, b->ha_host) || a->ha_port != b->ha_port ||
        strcmp(a->ha_user, b->ha_user) || strcmp(a->ha_pass, b->ha_pass) || a->ha_discovery != b->ha_discovery) {
        m |= PD_CHG_HA;
    }
    m |= pd_ext_settings_diff(a, b);
    return m;
}

/** Writes the record text to NVS. The old record stays when any step fails. */
static esp_err_t nvs_save(const char *text)
{
    nvs_handle_t h;  /* NVS handle of the namespace. */
    esp_err_t err;   /* Result of the NVS calls. */

    err = nvs_open(PD_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open failed: %s", esp_err_to_name(err));
        return err;
    }
    err = nvs_set_str(h, PD_NVS_KEY, text);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "settings write failed: %s", esp_err_to_name(err));
    }
    return err;
}

/**
 * Validates, saves, and commits a candidate record. The caller holds s_wr. The record is always serialized and
 * checked against PD_RECORD_MAX before any flash write or memory commit: an oversized record is refused with
 * ESP_ERR_INVALID_SIZE and leaves the flash record and the in-memory record as they were. With persist the record
 * is written to flash before it becomes current. Sets *mask to the changed groups. Leaves the current record
 * untouched on any failure. s_cur is stable without s_lock because every writer holds s_wr. The sized argument
 * stays until the later entry-point cleanup and no longer changes the check.
 */
static esp_err_t commit_candidate(const pd_settings_t *cand, bool persist, bool sized, uint32_t *mask, char *err,
                                  size_t err_len)
{
    char *text;             /* Candidate record as JSON. */
    esp_err_t res = ESP_OK; /* Result of the save. */

    (void)sized;
    *mask = diff_mask(&s_cur, cand);
    text = serialize_record(cand);
    if (text == NULL) {
        snprintf(err, err_len, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    if (strlen(text) >= PD_RECORD_MAX) {
        free(text);
        snprintf(err, err_len, "Settings are too large to store. Shorten the names or passwords");
        *mask = 0;
        return ESP_ERR_INVALID_SIZE;
    }
    if (persist && (*mask != 0 || s_dirty)) {
        res = nvs_save(text);
        if (res != ESP_OK) {
            free(text);
            snprintf(err, err_len, "Not saved: the flash write failed");
            *mask = 0;
            return res;
        }
        s_dirty = false;
    } else if (*mask != 0) {
        s_dirty = true;
    }
    free(text);
    if (*mask != 0) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_cur = *cand;
        s_version++;
        xSemaphoreGive(s_lock);
    }
    return ESP_OK;
}

/* ------------------------------------------------------------------------------------------
 * Public API
 * ---------------------------------------------------------------------------------------- */

esp_err_t pd_settings_init(void)
{
    nvs_handle_t h;          /* NVS handle of the namespace. */
    size_t size = 0;         /* Size of the stored text. */
    char *text = NULL;       /* Stored text. */
    cJSON *root = NULL;      /* Parsed stored document. */
    char msg[96] = {0};      /* Validation message. */
    esp_err_t err;           /* Result of the NVS calls. */
    bool migrated = false;   /* True when the stored mode did not fit the source. */

    if (s_lock != NULL) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    s_wr = xSemaphoreCreateMutex();
    if (s_lock == NULL || s_wr == NULL) {
        ESP_LOGE(TAG, "cannot create the settings locks");
        return ESP_ERR_NO_MEM;
    }
    /* Init is the first writer: hold s_wr so its scratch record is the only writer of the store. */
    xSemaphoreTake(s_wr, portMAX_DELAY);
    pd_settings_defaults(&s_cand);

    err = nvs_open(PD_NVS_NS, NVS_READONLY, &h);
    if (err == ESP_OK) {
        err = nvs_get_str(h, PD_NVS_KEY, NULL, &size);
        if (err == ESP_OK && size > 1 && size <= PD_RECORD_MAX) {
            text = malloc(size);
            if (text != NULL && nvs_get_str(h, PD_NVS_KEY, text, &size) == ESP_OK) {
                root = cJSON_Parse(text);
            }
        }
        nvs_close(h);
    }
    if (root != NULL) {
        if (!patch_settings(&s_cand, root, msg, sizeof(msg), true)) {
            ESP_LOGE(TAG, "stored settings are invalid (%s), using defaults", msg);
            pd_settings_defaults(&s_cand);
        } else {
            ESP_LOGI(TAG, "settings loaded");
            migrated = pd_ext_settings_migrate(&s_cand);
        }
        cJSON_Delete(root);
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGI(TAG, "no stored settings, using defaults");
    } else {
        ESP_LOGW(TAG, "stored settings not usable (%s), using defaults", esp_err_to_name(err));
    }
    free(text);
    s_cur = s_cand;
    s_version = 1;
    if (migrated) {
        /* Save the migrated record once, so the next start finds a valid pair. A failed write is retried by the next flush. */
        char *rec = serialize_record(&s_cand); /* Migrated sparse record. */

        ESP_LOGI(TAG, "light mode migrated to fit the source");
        if (rec == NULL || strlen(rec) >= PD_RECORD_MAX || nvs_save(rec) != ESP_OK) {
            s_dirty = true;
        }
        free(rec);
    }
    xSemaphoreGive(s_wr);
    return ESP_OK;
}

void pd_settings_get(pd_settings_t *out)
{
    if (s_lock == NULL) {
        pd_settings_defaults(out);
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_cur;
    xSemaphoreGive(s_lock);
}

uint32_t pd_settings_version(void)
{
    uint32_t v = 0; /* Copy of the counter. */

    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        v = s_version;
        xSemaphoreGive(s_lock);
    }
    return v;
}

/**
 * Validates and applies a partial settings document, waiting at most wait ticks for the writer lock.
 * The whole patch is validated before any change. A lock wait that ends first changes nothing and
 * returns ESP_ERR_TIMEOUT with err set. On success the record is committed, the change mask is
 * returned, and pd_settings_changed() is called with both locks released.
 */
static esp_err_t apply_json(const char *json, size_t len, bool persist, TickType_t wait, uint32_t *changed_mask,
                            char *err, size_t err_len)
{
    cJSON *root;             /* Parsed patch. */
    uint32_t mask = 0;       /* Changed groups. */
    esp_err_t res;           /* Result of the commit. */
    uint32_t intent;         /* Extension settings intent of this document. */
    char dummy[8];           /* Message sink when the caller passes no buffer. */

    if (changed_mask != NULL) {
        *changed_mask = 0;
    }
    if (err == NULL || err_len == 0) {
        err = dummy;
        err_len = sizeof(dummy);
    }
    err[0] = '\0';
    if (s_lock == NULL || json == NULL) {
        snprintf(err, err_len, "Settings are not ready");
        return ESP_ERR_INVALID_STATE;
    }
    if (len > PD_DOC_MAX) {
        snprintf(err, err_len, "Settings document is too large");
        return ESP_ERR_INVALID_SIZE;
    }
    root = cJSON_ParseWithLength(json, len);
    if (root == NULL) {
        snprintf(err, err_len, "Settings are not valid JSON");
        return ESP_ERR_INVALID_ARG;
    }
    intent = pd_ext_settings_intent(root); /* Before the parse tree is freed. */

    if (xSemaphoreTake(s_wr, wait) != pdTRUE) {
        cJSON_Delete(root);
        snprintf(err, err_len, "Settings are busy");
        return ESP_ERR_TIMEOUT;
    }
    pd_settings_get(&s_cand);
    if (!patch_settings(&s_cand, root, err, err_len, false)) {
        xSemaphoreGive(s_wr);
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }
    cJSON_Delete(root);
#ifdef PD_FAMILY_POWER
    /* The owner gate decides before any write. The token excludes an OTA start until the commit ends. */
    res = pd_ext_settings_admit(&s_cur, &s_cand, err, err_len); /* s_cur is stable: every writer holds s_wr. */
    if (res != ESP_OK) {
        xSemaphoreGive(s_wr);
        return res;
    }
#endif
    res = commit_candidate(&s_cand, persist, true, &mask, err, err_len);
#ifdef PD_FAMILY_POWER
    pd_ext_settings_release();
#endif
    xSemaphoreGive(s_wr);

    if (res == ESP_OK) {
        if (mask != 0) {
            if (changed_mask != NULL) {
                *changed_mask = mask;
            }
            pd_settings_changed(mask);
        }
        /* After the release: the power hook can wait for an owner queue slot, and s_cand then belongs to
         * the next writer, so the hook receives the intent only. It reports an unchanged explicit write itself. */
        pd_ext_settings_applied(intent);
    }
    return res;
}

esp_err_t pd_settings_apply_json(const char *json, size_t len, bool persist, uint32_t *changed_mask,
                                 char *err, size_t err_len)
{
    return apply_json(json, len, persist, portMAX_DELAY, changed_mask, err, err_len);
}

esp_err_t pd_settings_update(pd_settings_mutate_fn mutate, void *ctx, bool persist, uint32_t *changed_mask,
                             char *err, size_t err_len)
{
    uint32_t mask = 0;      /* Changed groups. */
    esp_err_t res;          /* Result of the gate or the commit. */
    char internal[96];      /* Message sink when the caller passes no buffer. */

    if (changed_mask != NULL) {
        *changed_mask = 0;
    }
    if (s_lock == NULL || mutate == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (err == NULL || err_len == 0) {
        err = internal;
        err_len = sizeof(internal);
    }
    err[0] = '\0';
    xSemaphoreTake(s_wr, portMAX_DELAY);
    pd_settings_get(&s_cand);
    if (!mutate(&s_cand, ctx, err, err_len)) {
        xSemaphoreGive(s_wr); /* The candidate is scratch, so a refusal changes nothing. */
        return ESP_ERR_INVALID_ARG;
    }
#ifdef PD_FAMILY_POWER
    res = pd_ext_settings_admit(&s_cur, &s_cand, err, err_len); /* The owner gate runs before any write. */
    if (res != ESP_OK) {
        xSemaphoreGive(s_wr);
        return res;
    }
#endif
    res = commit_candidate(&s_cand, persist, true, &mask, err, err_len);
#ifdef PD_FAMILY_POWER
    pd_ext_settings_release();
#endif
    xSemaphoreGive(s_wr);
    if (res == ESP_OK) {
        if (changed_mask != NULL) {
            *changed_mask = mask;
        }
        if (mask != 0) {
            pd_settings_changed(mask);
        }
    }
    return res;
}

esp_err_t pd_settings_try_update(pd_settings_mutate_fn mutate, void *ctx, uint32_t *changed_mask)
{
    uint32_t mask = 0;   /* Changed groups. */
    esp_err_t res;       /* Result of the gate or the commit. */
    char err[96];        /* Validation message, only logged by the admission hook. */

    if (changed_mask != NULL) {
        *changed_mask = 0;
    }
    if (s_lock == NULL || mutate == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    /* A settings writer holds the lock for a flash write: report busy instead of blocking the caller. */
    if (xSemaphoreTake(s_wr, 0) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    err[0] = '\0';
    pd_settings_get(&s_cand);
    if (!mutate(&s_cand, ctx, err, sizeof(err))) {
        xSemaphoreGive(s_wr); /* The candidate is scratch, so a refusal changes nothing. */
        return ESP_ERR_INVALID_ARG;
    }
#ifdef PD_FAMILY_POWER
    res = pd_ext_settings_admit(&s_cur, &s_cand, err, sizeof(err)); /* The owner gate runs before any write. */
    if (res != ESP_OK) {
        xSemaphoreGive(s_wr);
        return res;
    }
#endif
    res = commit_candidate(&s_cand, false, false, &mask, err, sizeof(err));
#ifdef PD_FAMILY_POWER
    pd_ext_settings_release();
#endif
    xSemaphoreGive(s_wr);
    if (res == ESP_OK) {
        if (changed_mask != NULL) {
            *changed_mask = mask;
        }
        if (mask != 0) {
            pd_settings_changed(mask);
        }
    }
    return res;
}

#ifdef PD_FAMILY_POWER
esp_err_t pd_settings_apply_wifi_if_unset(const char *ssid, const char *password, bool *applied)
{
    cJSON *root;             /* Patch document. */
    cJSON *wifi;             /* The "wifi" section of the patch. */
    uint32_t mask = 0;       /* Changed groups. */
    esp_err_t res;           /* Result of the gate or the commit. */
    char err[96];            /* Validation message, only logged. */

    if (applied != NULL) {
        *applied = false;
    }
    if (s_lock == NULL || ssid == NULL || password == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    root = cJSON_CreateObject();
    wifi = root != NULL ? cJSON_AddObjectToObject(root, "wifi") : NULL;
    if (wifi == NULL || cJSON_AddStringToObject(wifi, "ssid", ssid) == NULL ||
        cJSON_AddStringToObject(wifi, "password", password) == NULL) {
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    err[0] = '\0';
    xSemaphoreTake(s_wr, portMAX_DELAY);
    pd_settings_get(&s_cand);
    if (s_cand.sta_ssid[0] != '\0') {
        xSemaphoreGive(s_wr); /* A network exists: nothing changes. */
        cJSON_Delete(root);
        return ESP_OK;
    }
    if (!patch_settings(&s_cand, root, err, sizeof(err), false)) {
        xSemaphoreGive(s_wr);
        cJSON_Delete(root);
        ESP_LOGW(TAG, "offered network not saved: %s", err);
        return ESP_ERR_INVALID_ARG;
    }
    cJSON_Delete(root);
    res = pd_ext_settings_admit(&s_cur, &s_cand, err, sizeof(err)); /* s_cur is stable: every writer holds s_wr. */
    if (res != ESP_OK) {
        xSemaphoreGive(s_wr);
        return res;
    }
    res = commit_candidate(&s_cand, true, true, &mask, err, sizeof(err));
    pd_ext_settings_release();
    xSemaphoreGive(s_wr);
    if (res == ESP_OK && mask != 0) {
        if (applied != NULL) {
            *applied = true;
        }
        pd_settings_changed(mask);
    }
    return res;
}
#endif

char *pd_settings_to_json(bool credentials)
{
    pd_settings_t snap; /* Snapshot of the current settings. */

    pd_settings_get(&snap);
    return serialize_settings(&snap, credentials);
}

esp_err_t pd_settings_flush(void)
{
    char *text;          /* Record text. */
    esp_err_t res = ESP_OK; /* Result of the save. */

    if (s_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_wr, portMAX_DELAY);
    if (s_dirty) {
        pd_settings_get(&s_cand);
        text = serialize_record(&s_cand);
        if (text == NULL) {
            res = ESP_ERR_NO_MEM;
        } else if (strlen(text) >= PD_RECORD_MAX) {
            ESP_LOGE(TAG, "settings too large to store, keeping the previous record");
            free(text);
            res = ESP_ERR_INVALID_SIZE;
        } else {
            res = nvs_save(text);
            free(text);
            if (res == ESP_OK) {
                s_dirty = false;
            }
        }
    }
    xSemaphoreGive(s_wr);
    return res;
}

#ifdef PD_FAMILY_LIGHT
esp_err_t pd_settings_reset_lighting(void)
{
    uint32_t mask = 0;   /* Changed groups. */
    esp_err_t res;       /* Result of the commit. */
    char msg[96];        /* Error message, only logged. */

    if (s_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_wr, portMAX_DELAY);
    pd_settings_get(&s_cand);
    pd_ext_settings_reset(&s_cand);
    msg[0] = '\0';
    res = commit_candidate(&s_cand, true, true, &mask, msg, sizeof(msg));
    xSemaphoreGive(s_wr);
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "lighting reset failed: %s", msg);
    } else if (mask != 0) {
        pd_settings_changed(mask);
    }
    return res;
}
#endif

esp_err_t pd_settings_factory_reset(void)
{
    nvs_handle_t h;        /* NVS handle of the namespace. */
    esp_err_t err;         /* Result of the NVS calls. */
#ifdef PD_FAMILY_POWER
    char msg[96];          /* Refusal text of the owner gate, only logged. */
#endif

    if (s_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_wr, portMAX_DELAY);
    pd_settings_defaults(&s_defs);
#ifdef PD_FAMILY_POWER
    /* The defaults can change an output setting, so the owner gate decides first. The token lasts to the end of the reset. */
    err = pd_ext_settings_admit(&s_cur, &s_defs, msg, sizeof(msg)); /* s_cur is stable: every writer holds s_wr. */
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "factory reset refused: %s", msg);
        xSemaphoreGive(s_wr);
        return err;
    }
#endif
    err = nvs_open(PD_NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        /* The same namespace also holds the boot guard boot history ("boots") and, on power, the relay and energy
         * records. A factory reset must keep the boot history, a protection lockout, and the energy total, so it
         * deletes the settings record only. */
        err = nvs_erase_key(h, PD_NVS_KEY);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
        }
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    if (err == ESP_OK) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_cur = s_defs;
        s_version++;
        xSemaphoreGive(s_lock);
        s_dirty = false;
    } else {
        ESP_LOGE(TAG, "factory reset failed: %s", esp_err_to_name(err));
    }
#ifdef PD_FAMILY_POWER
    pd_ext_settings_release();
#endif
    xSemaphoreGive(s_wr);
    if (err == ESP_OK) {
        pd_settings_changed(PD_CHG_DEVICE | PD_CHG_WIFI | PD_CHG_HA | PD_EXT_SETTINGS_CHANGE_MASK);
    }
    return err;
}

#if defined(PD_FAMILY_LIGHT) || defined(PD_FAMILY_HEATER)
esp_err_t pd_settings_set_printer_ip(const char *serial, const char *ip)
{
    uint32_t mask = 0;   /* Changed groups. */
    bool changed = false; /* True when the extension changed the candidate. */
    esp_err_t res;       /* Result of the hook or the commit. */
    char msg[96];        /* Error message, only logged. */

    if (s_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_wr, portMAX_DELAY);
    pd_settings_get(&s_cand);
    /* The record may have changed since SSDP matched the printer, so the extension checks it under the writer lock. */
    res = pd_ext_settings_printer_ip(&s_cand, serial, ip, &changed);
    if (res != ESP_OK || !changed) {
        xSemaphoreGive(s_wr);
        return res;
    }
    msg[0] = '\0';
    res = commit_candidate(&s_cand, true, true, &mask, msg, sizeof(msg));
    xSemaphoreGive(s_wr);
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "printer IP not saved: %s", msg);
    } else if (mask != 0) {
        pd_settings_changed(mask);
    }
    return res;
}
#endif
