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
#include <strings.h>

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
/** Largest stored record in bytes, including the terminating zero. */
#define PD_RECORD_MAX 2048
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

/** Wire names of the hotspot modes, indexed by pd_ap_mode_t. */
static const char *const s_ap_modes[] = {"auto", "always", "off"};
/** Wire names of the sources, indexed by pd_source_t. */
static const char *const s_sources[] = {"none", "bambu", "ha", "ddp"};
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
    s->source = PD_SRC_BAMBU;
    s->auto_address = true;
    s->ha_port = 1883;
    s->ha_discovery = true;
    pd_ext_settings_defaults(s);
}

/* ------------------------------------------------------------------------------------------
 * Validation helpers
 * ---------------------------------------------------------------------------------------- */

/** Returns true when s is a dotted IPv4 address with four decimal parts of 0..255. */
static bool valid_ipv4(const char *s, int parts[4])
{
    int n = 0;       /* Number of parts read. */
    int digits = 0;  /* Digits in the current part. */
    int val = 0;     /* Value of the current part. */
    int vals[4] = {0}; /* Parsed parts. */
    const char *c;   /* Cursor into s. */

    for (c = s;; c++) {
        if (*c >= '0' && *c <= '9') {
            val = val * 10 + (*c - '0');
            if (++digits > 3 || val > 255) {
                return false;
            }
        } else if (*c == '.' || *c == '\0') {
            if (digits == 0 || n > 3) {
                return false;
            }
            vals[n++] = val;
            digits = 0;
            val = 0;
            if (*c == '\0') {
                break;
            }
        } else {
            return false;
        }
    }
    if (n != 4) {
        return false;
    }
    if (parts != NULL) {
        memcpy(parts, vals, sizeof(vals));
    }
    return true;
}

/** Returns true when s is usable as a hotspot gateway: unicast, not loopback, host part 1..254. */
static bool valid_ap_ip(const char *s)
{
    int p[4]; /* Parsed address parts. */

    if (!valid_ipv4(s, p)) {
        return false;
    }
    return p[0] >= 1 && p[0] <= 223 && p[0] != 127 && p[3] >= 1 && p[3] <= 254;
}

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

/**
 * Reads an optional string member into a zero-padded buffer of cap bytes.
 * The text needs minlen..cap-1 bytes and no control characters. An empty value passes when
 * allow_empty is true.
 */
static bool rd_str(const cJSON *o, const char *pre, const char *key, char *dst, size_t cap,
                   size_t minlen, bool allow_empty, verr_t *e)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(o, key); /* Member or NULL. */
    const char *s;                                                /* Text of the member. */
    size_t n;                                                     /* Length of the text. */
    size_t i;                                                     /* Character index. */

    if (item == NULL) {
        return true;
    }
    if (!cJSON_IsString(item) || item->valuestring == NULL) {
        return pd_codec_bad(e, "%s%s must be text", pre, key);
    }
    s = item->valuestring;
    n = strlen(s);
    if (n >= cap) {
        return pd_codec_bad(e, "%s%s is too long (at most %d characters)", pre, key, (int)(cap - 1));
    }
    if (n == 0 && allow_empty) {
        memset(dst, 0, cap);
        return true;
    }
    if (n < minlen) {
        return pd_codec_bad(e, "%s%s needs at least %d characters", pre, key, (int)minlen);
    }
    for (i = 0; i < n; i++) {
        if ((unsigned char)s[i] < 0x20 || s[i] == 0x7f) {
            return pd_codec_bad(e, "%s%s contains a control character", pre, key);
        }
    }
    memset(dst, 0, cap);
    memcpy(dst, s, n);
    return true;
}

/** Reads an optional secret member. An empty or absent value keeps the stored text. */
static bool rd_secret(const cJSON *o, const char *pre, const char *key, char *dst, size_t cap,
                      size_t minlen, verr_t *e)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(o, key); /* Member or NULL. */

    if (item == NULL) {
        return true;
    }
    if (cJSON_IsString(item) && item->valuestring != NULL && item->valuestring[0] == '\0') {
        return true;
    }
    return rd_str(o, pre, key, dst, cap, minlen, false, e);
}

/** Reads an optional IPv4 string member. Empty is allowed. ap selects the stricter hotspot rule. */
static bool rd_ip(const cJSON *o, const char *pre, const char *key, char *dst, size_t cap, bool ap,
                  verr_t *e)
{
    char tmp[PD_LEN_IP] = {0}; /* Candidate text, checked before it replaces dst. */
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(o, key); /* Member or NULL. */

    if (item == NULL) {
        return true;
    }
    if (!rd_str(o, pre, key, tmp, sizeof(tmp), 0, true, e)) {
        return false;
    }
    if (tmp[0] != '\0' && !(ap ? valid_ap_ip(tmp) : valid_ipv4(tmp, NULL))) {
        return pd_codec_bad(e, "%s%s must be an IPv4 address such as 192.168.1.20", pre, key);
    }
    memset(dst, 0, cap);
    memcpy(dst, tmp, strlen(tmp));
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
    if (!rd_str(sec, "device.", "hostname", s->hostname, sizeof(s->hostname), 1, false, e)) {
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
    if (!rd_str(sec, "wifi.", "ssid", s->sta_ssid, sizeof(s->sta_ssid), 0, true, e)) {
        return false;
    }
    /* A new network without a new password is an open network, so the old password must go. */
    if (strcmp(old_ssid, s->sta_ssid) != 0) {
        const cJSON *pw = cJSON_GetObjectItemCaseSensitive(sec, "password"); /* New password field. */
        if (!cJSON_IsString(pw) || pw->valuestring == NULL || pw->valuestring[0] == '\0') {
            s->sta_pass[0] = '\0';
        }
    }
    if (!rd_secret(sec, "wifi.", "password", s->sta_pass, sizeof(s->sta_pass), 8, e) ||
        !pd_codec_rd_enum(sec, "wifi.", "ap_mode", s_ap_modes, COUNT_OF(s_ap_modes), &mode, e) ||
        !rd_str(sec, "wifi.", "ap_ssid", s->ap_ssid, sizeof(s->ap_ssid), 1, false, e) ||
        !rd_secret(sec, "wifi.", "ap_password", s->ap_pass, sizeof(s->ap_pass) - 1, 8, e) ||
        !rd_ip(sec, "wifi.", "ap_ip", s->ap_ip, sizeof(s->ap_ip), true, e)) {
        return false;
    }
    s->ap_mode = (pd_ap_mode_t)mode;
    if (s->ap_ip[0] == '\0') {
        strcpy(s->ap_ip, PD_AP_IP_DEFAULT);
    }
    return true;
}

/** Applies the "printer" section of a patch. */
static bool patch_printer(pd_settings_t *s, const cJSON *sec, verr_t *e)
{
    if (sec == NULL) {
        return true;
    }
    return rd_str(sec, "printer.", "name", s->pr_name, sizeof(s->pr_name), 0, true, e) &&
           rd_str(sec, "printer.", "serial", s->pr_serial, sizeof(s->pr_serial), 0, true, e) &&
           rd_ip(sec, "printer.", "ip", s->pr_ip, sizeof(s->pr_ip), false, e) &&
           rd_secret(sec, "printer.", "access_code", s->pr_code, sizeof(s->pr_code), 1, e) &&
           rd_str(sec, "printer.", "model", s->pr_model, sizeof(s->pr_model), 0, true, e) &&
           pd_codec_rd_bool(sec, "printer.", "auto_address", &s->auto_address, e);
}

/** Applies the "ha" section of a patch. */
static bool patch_ha(pd_settings_t *s, const cJSON *sec, verr_t *e)
{
    if (sec == NULL) {
        return true;
    }
    return pd_codec_rd_bool(sec, "ha.", "enabled", &s->ha_enabled, e) &&
           rd_str(sec, "ha.", "host", s->ha_host, sizeof(s->ha_host), 0, true, e) &&
           pd_codec_rd_u16(sec, "ha.", "port", 1, 65535, &s->ha_port, e) &&
           rd_str(sec, "ha.", "user", s->ha_user, sizeof(s->ha_user), 0, true, e) &&
           rd_secret(sec, "ha.", "password", s->ha_pass, sizeof(s->ha_pass), 1, e) &&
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
    pd_settings_t before = *s;  /* Settings before the patch, for the extension source rules. */

    if (!cJSON_IsObject(root)) {
        return pd_codec_bad(&ve, "Settings must be a JSON object");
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
    if (cJSON_GetObjectItemCaseSensitive(root, "source") != NULL) {
        int src = (int)s->source; /* Source index. */
        if (!pd_codec_rd_enum(root, "", "source", s_sources, COUNT_OF(s_sources), &src, &ve)) {
            return false;
        }
        s->source = (pd_source_t)src;
    }
    if (!pd_codec_rd_section(root, "printer", &sec, &ve) || !patch_printer(s, sec, &ve) ||
        !pd_codec_rd_section(root, "ha", &sec, &ve) || !patch_ha(s, sec, &ve)) {
        return false;
    }
    if (s->ha_enabled && s->ha_host[0] == '\0') {
        return pd_codec_bad(&ve, "ha.host is needed when Home Assistant is enabled");
    }
    if (!pd_ext_settings_patch(s, &before, root, load, err, err_len)) {
        return false;
    }
    s->version = PD_SETTINGS_VERSION;
    return true;
}

/* ------------------------------------------------------------------------------------------
 * Serialization
 * ---------------------------------------------------------------------------------------- */

/**
 * Adds one secret to an object. With credentials the text is written under key. Without them
 * the text is left out and a boolean "<key>_set" is written.
 */
static bool add_secret(cJSON *o, const char *key, const char *value, bool credentials)
{
    char flag[32]; /* Name of the "_set" member. */

    if (credentials) {
        return cJSON_AddStringToObject(o, key, value) != NULL;
    }
    snprintf(flag, sizeof(flag), "%s_set", key);
    return cJSON_AddBoolToObject(o, flag, value[0] != '\0') != NULL;
}

/** Builds the full settings document. Caller frees the result with cJSON_Delete(). */
static cJSON *settings_tree(const pd_settings_t *s, bool credentials)
{
    cJSON *root = cJSON_CreateObject(); /* Document root. */
    cJSON *dev, *wifi, *pr, *ha; /* Section objects. */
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
         add_secret(wifi, "password", s->sta_pass, credentials) &&
         cJSON_AddStringToObject(wifi, "ap_mode", s_ap_modes[s->ap_mode]) &&
         cJSON_AddStringToObject(wifi, "ap_ssid", s->ap_ssid) &&
         add_secret(wifi, "ap_password", s->ap_pass, credentials) &&
         cJSON_AddStringToObject(wifi, "ap_ip", s->ap_ip);

    ok = ok && cJSON_AddStringToObject(root, "source", s_sources[s->source]);

    pr = cJSON_AddObjectToObject(root, "printer");
    ok = ok && pr != NULL && cJSON_AddStringToObject(pr, "name", s->pr_name) &&
         cJSON_AddStringToObject(pr, "serial", s->pr_serial) && cJSON_AddStringToObject(pr, "ip", s->pr_ip) &&
         add_secret(pr, "access_code", s->pr_code, credentials) &&
         cJSON_AddStringToObject(pr, "model", s->pr_model) && cJSON_AddBoolToObject(pr, "auto_address", s->auto_address);

    ha = cJSON_AddObjectToObject(root, "ha");
    ok = ok && ha != NULL && cJSON_AddBoolToObject(ha, "enabled", s->ha_enabled) &&
         cJSON_AddStringToObject(ha, "host", s->ha_host) && cJSON_AddNumberToObject(ha, "port", s->ha_port) &&
         cJSON_AddStringToObject(ha, "user", s->ha_user) && add_secret(ha, "password", s->ha_pass, credentials) &&
         cJSON_AddBoolToObject(ha, "discovery", s->ha_discovery);

    ok = ok && pd_ext_settings_json(root, s);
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
    pd_settings_t defs; /* Factory defaults, the base of the load path. */
    cJSON *root;        /* Sparse record. */
    cJSON *base;        /* Default settings document. */

    pd_settings_defaults(&defs);
    root = settings_tree(s, true);
    base = settings_tree(&defs, true);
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
    if (a->source != b->source) {
        m |= PD_CHG_SOURCE;
    }
    if (strcmp(a->pr_name, b->pr_name) || strcmp(a->pr_serial, b->pr_serial) || strcmp(a->pr_ip, b->pr_ip) ||
        strcmp(a->pr_code, b->pr_code) || strcmp(a->pr_model, b->pr_model) || a->auto_address != b->auto_address) {
        m |= PD_CHG_PRINTER;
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
 * Validates, saves, and commits a candidate record. The caller holds s_wr. With persist the
 * record is written to flash before it becomes current. Sets *mask to the changed groups.
 * Leaves the current record untouched on any failure.
 */
static esp_err_t commit_candidate(const pd_settings_t *cand, bool persist, uint32_t *mask, char *err,
                                  size_t err_len)
{
    pd_settings_t old;  /* Copy of the current record. */
    char *text;         /* Candidate record as JSON. */
    esp_err_t res = ESP_OK; /* Result of the save. */

    xSemaphoreTake(s_lock, portMAX_DELAY);
    old = s_cur;
    xSemaphoreGive(s_lock);

    *mask = diff_mask(&old, cand);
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
    pd_settings_t loaded;    /* Record read from flash, or defaults. */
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
    pd_settings_defaults(&loaded);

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
        if (!patch_settings(&loaded, root, msg, sizeof(msg), true)) {
            ESP_LOGE(TAG, "stored settings are invalid (%s), using defaults", msg);
            pd_settings_defaults(&loaded);
        } else {
            ESP_LOGI(TAG, "settings loaded");
            migrated = pd_ext_settings_migrate(&loaded);
        }
        cJSON_Delete(root);
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGI(TAG, "no stored settings, using defaults");
    } else {
        ESP_LOGW(TAG, "stored settings not usable (%s), using defaults", esp_err_to_name(err));
    }
    free(text);
    s_cur = loaded;
    s_version = 1;
    if (migrated) {
        /* Save the migrated record once, so the next start finds a valid pair. A failed write is retried by the next flush. */
        char *rec = serialize_record(&loaded); /* Migrated sparse record. */

        ESP_LOGI(TAG, "light mode migrated to fit the source");
        if (rec == NULL || strlen(rec) >= PD_RECORD_MAX || nvs_save(rec) != ESP_OK) {
            s_dirty = true;
        }
        free(rec);
    }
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

esp_err_t pd_settings_apply_json(const char *json, size_t len, bool persist, uint32_t *changed_mask,
                                 char *err, size_t err_len)
{
    pd_settings_t cand;      /* Candidate record: copy of the current one plus the patch. */
    cJSON *root;             /* Parsed patch. */
    uint32_t mask = 0;       /* Changed groups. */
    esp_err_t res;           /* Result of the commit. */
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

    xSemaphoreTake(s_wr, portMAX_DELAY);
    pd_settings_get(&cand);
    if (!patch_settings(&cand, root, err, err_len, false)) {
        xSemaphoreGive(s_wr);
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }
    cJSON_Delete(root);
    res = commit_candidate(&cand, persist, &mask, err, err_len);
    xSemaphoreGive(s_wr);

    if (res == ESP_OK && mask != 0) {
        if (changed_mask != NULL) {
            *changed_mask = mask;
        }
        pd_settings_changed(mask);
    }
    return res;
}

char *pd_settings_to_json(bool credentials)
{
    pd_settings_t snap; /* Snapshot of the current settings. */

    pd_settings_get(&snap);
    return serialize_settings(&snap, credentials);
}

esp_err_t pd_settings_flush(void)
{
    pd_settings_t snap;  /* Snapshot of the current settings. */
    char *text;          /* Record text. */
    esp_err_t res = ESP_OK; /* Result of the save. */

    if (s_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_wr, portMAX_DELAY);
    if (s_dirty) {
        pd_settings_get(&snap);
        text = serialize_record(&snap);
        if (text == NULL) {
            res = ESP_ERR_NO_MEM;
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

esp_err_t pd_settings_reset_lighting(void)
{
    pd_settings_t cand;  /* Candidate record with default light settings. */
    uint32_t mask = 0;   /* Changed groups. */
    esp_err_t res;       /* Result of the commit. */
    char msg[96];        /* Error message, only logged. */

    if (s_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_wr, portMAX_DELAY);
    pd_settings_get(&cand);
    pd_ext_settings_reset(&cand);
    msg[0] = '\0';
    res = commit_candidate(&cand, true, &mask, msg, sizeof(msg));
    xSemaphoreGive(s_wr);
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "lighting reset failed: %s", msg);
    } else if (mask != 0) {
        pd_settings_changed(mask);
    }
    return res;
}

esp_err_t pd_settings_factory_reset(void)
{
    nvs_handle_t h;        /* NVS handle of the namespace. */
    esp_err_t err;         /* Result of the NVS calls. */
    pd_settings_t defs;    /* Default record. */

    if (s_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_wr, portMAX_DELAY);
    err = nvs_open(PD_NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        /* Only the namespace "psfw" is erased. The stock namespace is never opened. */
        err = nvs_erase_all(h);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    if (err == ESP_OK) {
        pd_settings_defaults(&defs);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_cur = defs;
        s_version++;
        xSemaphoreGive(s_lock);
        s_dirty = false;
    } else {
        ESP_LOGE(TAG, "factory reset failed: %s", esp_err_to_name(err));
    }
    xSemaphoreGive(s_wr);
    if (err == ESP_OK) {
        pd_settings_changed(PD_CHG_DEVICE | PD_CHG_WIFI | PD_CHG_SOURCE | PD_CHG_PRINTER | PD_CHG_HA |
                            PD_EXT_SETTINGS_CHANGE_MASK);
    }
    return err;
}

esp_err_t pd_settings_set_printer_ip(const char *serial, const char *ip)
{
    pd_settings_t cand;  /* Candidate record with the new printer IP. */
    uint32_t mask = 0;   /* Changed groups. */
    esp_err_t res;       /* Result of the commit. */
    char msg[96];        /* Error message, only logged. */

    if (s_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (serial == NULL || ip == NULL || strlen(ip) >= PD_LEN_IP || !valid_ipv4(ip, NULL)) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_wr, portMAX_DELAY);
    pd_settings_get(&cand);
    /* The record may have changed since SSDP matched the printer, so check it under the writer lock. */
    if (cand.source != PD_SRC_BAMBU || !cand.auto_address || cand.pr_serial[0] == '\0' ||
        strcasecmp(cand.pr_serial, serial) != 0) {
        xSemaphoreGive(s_wr);
        return ESP_ERR_INVALID_STATE;
    }
    if (strcmp(cand.pr_ip, ip) == 0) {
        xSemaphoreGive(s_wr);
        return ESP_OK;
    }
    memset(cand.pr_ip, 0, sizeof(cand.pr_ip));
    memcpy(cand.pr_ip, ip, strlen(ip));
    msg[0] = '\0';
    res = commit_candidate(&cand, true, &mask, msg, sizeof(msg));
    xSemaphoreGive(s_wr);
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "printer IP not saved: %s", msg);
    } else if (mask != 0) {
        pd_settings_changed(mask);
    }
    return res;
}
