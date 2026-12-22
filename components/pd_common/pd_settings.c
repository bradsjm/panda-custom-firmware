/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Persistent settings: one JSON record in NVS namespace "psfw", key "cfg".
 * Owner: core. Contract: pd.h "Settings". Wire shape: docs/API.md "Settings document".
 * The stored record keeps only "version" and the fields that differ from the record base, and it omits
 * empty objects; the load path starts from the same base and applies it as a patch. The base is
 * pd_settings_defaults(), on the light family with pd_ext_settings_record_base() applied.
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
 * field is invalid. s may be partly changed on failure, so callers pass a copy. before is the
 * record before the patch, which the extension source rules compare against. With load set, the
 * patch is a stored record: the source change rule and the mode check are skipped, because
 * pd_settings_init() migrates the pair afterwards.
 */
static bool patch_settings(pd_settings_t *s, const cJSON *root, const pd_settings_t *before, char *err,
                           size_t err_len, bool load)
{
    verr_t ve = {err, err_len}; /* Error message destination. */
    const cJSON *sec = NULL;    /* Current section. */
    int ver = 0;                /* Schema version of the document. */
    bool found = false;         /* True when the version member exists. */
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
    if (!pd_ext_settings_patch(s, before, root, load, err, err_len)) {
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
 * the record base: pd_settings_defaults(), with the light family overrides of
 * pd_ext_settings_record_base(). The load path starts from the same base, so the
 * MAC-based hotspot SSID and every other fixed default are absent from the record.
 */
static cJSON *record_tree(const pd_settings_t *s)
{
    cJSON *root; /* Sparse record. */
    cJSON *base; /* Default settings document. */

    pd_settings_defaults(&s_defs);
#ifdef PD_FAMILY_LIGHT
    pd_ext_settings_record_base(&s_defs); /* A record omits only values that equal its base. */
#endif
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
 * untouched on any failure. s_cur is stable without s_lock because every writer holds s_wr.
 */
static esp_err_t commit_candidate(const pd_settings_t *cand, bool persist, uint32_t *mask, char *err,
                                  size_t err_len)
{
    char *text;             /* Candidate record as JSON. */
    esp_err_t res = ESP_OK; /* Result of the save. */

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
 * Single writer pass
 * ---------------------------------------------------------------------------------------- */

/**
 * Runs one writer pass: copy, mutate, power admit, commit, notify. Copies the current record to the scratch
 * candidate, lets fn edit it, and commits it. The whole pass holds s_wr, so s_cur is stable without s_lock.
 * A refused or failed write leaves s_cur, s_version, and NVS unchanged. Gives s_wr before it notifies, so
 * pd_settings_changed() runs with both locks released. err is never NULL and err_len is never zero.
 *
 * Barrier invariant: every non-owner settings write runs through this pass and holds s_wr from admission through
 * commit. The power OTA start closes admission and then takes s_wr in pd_settings_flush, so a write that passed
 * admission before the hold commits before the flush returns, and every later writer sees the hold.
 */
static esp_err_t write_pass(pd_settings_mutate_fn fn, void *ctx, bool persist, TickType_t wait,
                            uint32_t *mask_out, char *err, size_t err_len)
{
    uint32_t mask = 0; /* Changed groups. */
    esp_err_t res;     /* Result of the gate or the commit. */

    if (mask_out != NULL) {
        *mask_out = 0;
    }
    if (xSemaphoreTake(s_wr, wait) != pdTRUE) {
        snprintf(err, err_len, "Settings are busy");
        return ESP_ERR_TIMEOUT;
    }
    s_cand = s_cur; /* Safe without s_lock: every writer holds s_wr. */
    if (!fn(&s_cand, ctx, err, err_len)) {
        xSemaphoreGive(s_wr); /* The candidate is scratch, so a refusal changes nothing. */
        return ESP_ERR_INVALID_ARG;
    }
#ifdef PD_FAMILY_POWER
    res = pd_ext_settings_admit(&s_cur, &s_cand, err, err_len); /* s_cur is stable: every writer holds s_wr. */
    if (res != ESP_OK) {
        xSemaphoreGive(s_wr);
        return res;
    }
#endif
    res = commit_candidate(&s_cand, persist, &mask, err, err_len);
    xSemaphoreGive(s_wr);
    if (res == ESP_OK) {
        if (mask_out != NULL) {
            *mask_out = mask;
        }
        if (mask != 0) {
            pd_settings_changed(mask);
        }
    }
    return res;
}

/** Applies the parsed JSON patch of ctx to the candidate. before is the stable current record. */
static bool json_mutate(pd_settings_t *cand, void *ctx, char *err, size_t err_len)
{
    const cJSON **root = ctx; /* Parsed patch document. */

    return patch_settings(cand, *root, &s_cur, err, err_len, false);
}

#ifdef PD_FAMILY_POWER
/** Patch context of the unset-network writer pass: the parsed patch and whether it was skipped. */
typedef struct {
    const cJSON *root; /**< Parsed patch document. */
    bool skipped;      /**< True when a network exists, so the patch never applied. */
} wifi_unset_ctx_t;

/**
 * Applies the network patch of ctx to the candidate, unless a station SSID is already stored.
 * A stored network skips the patch without a change, so the pass refuses without a commit.
 */
static bool wifi_unset_mutate(pd_settings_t *cand, void *ctx, char *err, size_t err_len)
{
    wifi_unset_ctx_t *c = ctx; /* Patch context. */

    if (cand->sta_ssid[0] != '\0') {
        c->skipped = true;
        return false; /* A network exists: nothing changes and nothing commits. */
    }
    return patch_settings(cand, c->root, &s_cur, err, err_len, false);
}
#endif

#ifdef PD_FAMILY_LIGHT
/** Resets the extension lighting settings of the candidate. */
static bool lighting_reset_mutate(pd_settings_t *cand, void *ctx, char *err, size_t err_len)
{
    (void)ctx;
    (void)err;
    (void)err_len;
    pd_ext_settings_reset(cand);
    return true;
}
#endif

#if defined(PD_HAS_PRINTER)
/** Update context of the printer-IP writer pass: the match, the result, and whether the candidate changed. */
typedef struct {
    const char *serial; /**< Printer serial to match. */
    const char *ip;     /**< New address. */
    bool changed;       /**< True when the extension changed the candidate. */
    esp_err_t res;      /**< Result of the extension hook. */
} printer_ip_ctx_t;

/**
 * Applies the printer-IP update of ctx to the candidate. A refusal or an unchanged candidate stops the pass
 * without a commit, so the caller reports the hook result and writes nothing.
 */
static bool printer_ip_mutate(pd_settings_t *cand, void *ctx, char *err, size_t err_len)
{
    printer_ip_ctx_t *c = ctx; /* Update context. */

    (void)err;
    (void)err_len;
    c->res = pd_ext_settings_printer_ip(cand, c->serial, c->ip, &c->changed);
    return c->res == ESP_OK && c->changed;
}
#endif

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
    /* Every public writer treats s_lock as the ready flag. Keep it NULL if either allocation fails. */
    if (s_wr == NULL) {
        s_wr = xSemaphoreCreateMutex();
    }
    if (s_wr != NULL) {
        s_lock = xSemaphoreCreateMutex();
    }
    if (s_lock == NULL) {
        ESP_LOGE(TAG, "cannot create the settings locks");
        return ESP_ERR_NO_MEM;
    }
    /* Init is the first writer: hold s_wr so its scratch record is the only writer of the store. */
    xSemaphoreTake(s_wr, portMAX_DELAY);
    pd_settings_defaults(&s_cur);
    s_cand = s_cur;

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
#ifdef PD_FAMILY_LIGHT
        pd_ext_settings_record_base(&s_cand); /* The members that the record omits have the base values. */
#endif
        if (!patch_settings(&s_cand, root, &s_cur, msg, sizeof(msg), true)) {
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

        ESP_LOGI(TAG, "stored settings migrated");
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

bool pd_settings_ready(void)
{
    return s_lock != NULL;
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
 * Validates and applies a partial settings document. The whole patch is validated before any change. A lock wait
 * that ends first changes nothing and returns ESP_ERR_TIMEOUT with err set. On success the record is committed,
 * the change mask is returned, and pd_settings_changed() is called with both locks released.
 */
static esp_err_t apply_json(const char *json, size_t len, bool persist, uint32_t *changed_mask,
                            char *err, size_t err_len)
{
    cJSON *root;     /* Parsed patch. */
    esp_err_t res;   /* Result of the write pass. */
#ifdef PD_FAMILY_POWER
    uint32_t intent; /* Extension settings intent of this document. Power family only. */
#endif
    char dummy[8];   /* Message sink when the caller passes no buffer. */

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
#ifdef PD_FAMILY_POWER
    intent = pd_ext_settings_intent(root); /* Before the parse tree is freed. Power family only. */
#endif

    res = write_pass(json_mutate, &root, persist, portMAX_DELAY, changed_mask, err, err_len);
    cJSON_Delete(root);

#ifdef PD_FAMILY_POWER
    if (res == ESP_OK) {
        /* After the release: the power hook can wait for an owner queue slot, and s_cand then belongs to
         * the next writer, so the hook receives the intent only. It reports an unchanged explicit write itself. */
        pd_ext_settings_applied(intent);
    }
#endif
    return res;
}

esp_err_t pd_settings_apply_json(const char *json, size_t len, bool persist, uint32_t *changed_mask,
                                 char *err, size_t err_len)
{
    return apply_json(json, len, persist, changed_mask, err, err_len);
}

esp_err_t pd_settings_update(pd_settings_mutate_fn mutate, void *ctx, bool persist, uint32_t *changed_mask,
                             char *err, size_t err_len)
{
    char internal[96]; /* Message sink when the caller passes no buffer. */

    if (s_lock == NULL || mutate == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (err == NULL || err_len == 0) {
        err = internal;
        err_len = sizeof(internal);
    }
    err[0] = '\0';
    /* A power-family caller is the extension itself, so no extension applied hook runs here. */
    return write_pass(mutate, ctx, persist, portMAX_DELAY, changed_mask, err, err_len);
}

esp_err_t pd_settings_try_update(pd_settings_mutate_fn mutate, void *ctx, uint32_t *changed_mask)
{
    char err[96]; /* Validation message, only logged by the admission hook. */

    if (s_lock == NULL || mutate == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    /* A settings writer holds the lock for a flash write: report busy instead of blocking the caller. The pass
     * never writes flash, so a writer that holds the lock makes this return ESP_ERR_TIMEOUT with nothing changed;
     * the caller asks the client to send the change again. */
    err[0] = '\0';
    return write_pass(mutate, ctx, false, 0, changed_mask, err, sizeof(err));
}

#ifdef PD_FAMILY_POWER
esp_err_t pd_settings_apply_wifi_if_unset(const char *ssid, const char *password, bool *applied)
{
    cJSON *root;             /* Patch document. */
    cJSON *wifi;             /* The "wifi" section of the patch. */
    uint32_t mask = 0;       /* Changed groups. */
    esp_err_t res;           /* Result of the write pass. */
    char err[96];            /* Validation message, only logged. */
    wifi_unset_ctx_t mutate_ctx; /* Patch context for the writer pass. */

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
    mutate_ctx.root = root;
    mutate_ctx.skipped = false;
    res = write_pass(wifi_unset_mutate, &mutate_ctx, true, portMAX_DELAY, &mask, err, sizeof(err));
    cJSON_Delete(root);
    if (mutate_ctx.skipped) {
        return ESP_OK; /* A network exists: nothing changes. */
    }
    if (res == ESP_ERR_INVALID_ARG) {
        ESP_LOGW(TAG, "offered network not saved: %s", err);
        return res;
    }
    if (res == ESP_OK && mask != 0) {
        if (applied != NULL) {
            *applied = true;
        }
    }
    return res;
}
#endif

char *pd_settings_to_json(bool credentials)
{
    char *text; /* Serialized settings. */

    if (s_lock == NULL || s_wr == NULL) {
        pd_settings_t snap; /* Factory defaults before init. */

        pd_settings_defaults(&snap);
        return serialize_settings(&snap, credentials);
    }
    /* Serializes the current record under the writer lock: every writer holds s_wr, so the record cannot
     * change during the serialization, and no copy on the caller stack is needed. */
    xSemaphoreTake(s_wr, portMAX_DELAY);
    text = serialize_settings(&s_cur, credentials);
    xSemaphoreGive(s_wr);
    return text;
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
    esp_err_t res;       /* Result of the write pass. */
    char msg[96];        /* Error message, only logged. */

    if (s_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    msg[0] = '\0';
    res = write_pass(lighting_reset_mutate, NULL, true, portMAX_DELAY, &mask, msg, sizeof(msg));
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "lighting reset failed: %s", msg);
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
    /* The defaults can change an output setting, so the owner gate decides first. s_wr stays held to the end of the
     * reset, so an OTA start flush waits for it. */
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
    xSemaphoreGive(s_wr);
    if (err == ESP_OK) {
        pd_settings_changed(PD_CHG_DEVICE | PD_CHG_WIFI | PD_CHG_HA | PD_EXT_SETTINGS_CHANGE_MASK);
    }
    return err;
}

#if defined(PD_HAS_PRINTER)
esp_err_t pd_settings_set_printer_ip(const char *serial, const char *ip)
{
    printer_ip_ctx_t mutate_ctx; /* Update context for the writer pass. */
    esp_err_t res;       /* Result of the write pass. */
    char msg[96];        /* Error message, only logged. */

    if (s_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    msg[0] = '\0';
    mutate_ctx.serial = serial;
    mutate_ctx.ip = ip;
    mutate_ctx.changed = false;
    mutate_ctx.res = ESP_OK;
    /* The record may have changed since SSDP matched the printer, so the extension checks it under the writer lock. */
    res = write_pass(printer_ip_mutate, &mutate_ctx, true, portMAX_DELAY, NULL, msg, sizeof(msg));
    if (mutate_ctx.res != ESP_OK || !mutate_ctx.changed) {
        return mutate_ctx.res; /* Refused or unchanged: nothing was committed. */
    }
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "printer IP not saved: %s", msg);
    }
    return res;
}
#endif
