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
/** Wire names of the light modes, indexed by pd_mode_t. */
static const char *const s_modes[] = {"printer", "manual", "music"};
/** Wire names of the LED channel orders, indexed by pd_color_order_t. */
static const char *const s_orders[] = {"GRB", "RGB", "BRG", "RBG", "GBR", "BGR"};
/** Wire names of the sources, indexed by pd_source_t. */
static const char *const s_sources[] = {"none", "bambu", "ha", "ddp"};
/** Wire names of the languages. */
static const char *const s_langs[] = {"en", "zh"};

/** Number of elements of a static array. */
#define COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))

/* ------------------------------------------------------------------------------------------
 * Defaults
 * ---------------------------------------------------------------------------------------- */

/** Sets one profile to the given values. Used by the defaults tables. */
static void set_profile(pd_profile_t *p, pd_fx_t fx, uint32_t color, uint8_t bright, uint8_t speed,
                        bool fill, uint32_t rest)
{
    memset(p, 0, sizeof(*p));
    p->fx = fx;
    p->color.r = (uint8_t)(color >> 16);
    p->color.g = (uint8_t)(color >> 8);
    p->color.b = (uint8_t)color;
    p->brightness = bright;
    p->speed = speed;
    p->fill = fill;
    p->rest.r = (uint8_t)(rest >> 16);
    p->rest.g = (uint8_t)(rest >> 8);
    p->rest.b = (uint8_t)rest;
}

/** Fills the light group of s with defaults. Other groups stay unchanged. */
static void light_defaults(pd_settings_t *s)
{
    s->power = true;
    s->mode = PD_MODE_PRINTER;
    s->brightness = 50;
    set_profile(&s->manual, PD_FX_STATIC, 0xffffff, 100, 50, false, 0x000000);
    set_profile(&s->state[PD_ST_IDLE], PD_FX_BREATHING, 0xffffff, 25, 30, false, 0x000000);
    set_profile(&s->state[PD_ST_PREPARING], PD_FX_WAVE, 0xffb000, 70, 50, false, 0x000000);
    set_profile(&s->state[PD_ST_HEATING], PD_FX_THERMOMETER, 0xffb000, 70, 50, false, 0x000000);
    set_profile(&s->state[PD_ST_PRINTING], PD_FX_STATIC, 0xffffff, 80, 50, true, 0x101010);
    set_profile(&s->state[PD_ST_PAUSED], PD_FX_BREATHING, 0xffb000, 70, 40, false, 0x000000);
    set_profile(&s->state[PD_ST_FINISHED], PD_FX_STATIC, 0x00c853, 80, 50, false, 0x000000);
    set_profile(&s->state[PD_ST_ERROR], PD_FX_BREATHING, 0xff1a1a, 100, 35, false, 0x000000);
    s->music.fx = PD_MFX_PULSE;
    s->music.color.r = 0x00;
    s->music.color.g = 0xb0;
    s->music.color.b = 0xff;
    s->music.palette = PD_MPAL_FIXED;
    s->music.brightness = 100;
    s->music.speed = 50;
    s->music.sensitivity = 50;
    s->logo.power = true;
    s->logo.fx = PD_FX_STATIC;
    s->logo.color.r = 0xff;
    s->logo.color.g = 0xff;
    s->logo.color.b = 0xff;
    s->logo.brightness = 50;
    s->logo.speed = 50;
    s->idle_music = false;
    s->reverse = false;
    s->standby_min = 120;
    s->finish_hold_min = 15;
    s->led_count = pd_product()->led_count_default;
    s->color_order = PD_ORDER_GRB;
    s->current_ma = 600;
}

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
    light_defaults(s);
}

/* ------------------------------------------------------------------------------------------
 * Validation helpers
 * ---------------------------------------------------------------------------------------- */

/** Destination of one validation error message. */
typedef struct {
    char *buf;   /**< Message buffer, may be NULL. */
    size_t len;  /**< Size of buf in bytes. */
} verr_t;

/** Stores a formatted error message and returns false so callers can write `return bad(...)`. */
static bool bad(verr_t *e, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static bool bad(verr_t *e, const char *fmt, ...)
{
    va_list ap; /* Variable arguments of the message. */

    if (e != NULL && e->buf != NULL && e->len > 0) {
        va_start(ap, fmt);
        vsnprintf(e->buf, e->len, fmt, ap);
        va_end(ap);
    }
    return false;
}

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

/** Reads an object member that must be a JSON object. Absent members give *out = NULL. */
static bool rd_section(const cJSON *parent, const char *key, const cJSON **out, verr_t *e)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(parent, key); /* Member or NULL. */

    *out = NULL;
    if (item == NULL) {
        return true;
    }
    if (!cJSON_IsObject(item)) {
        return bad(e, "\"%s\" must be an object", key);
    }
    *out = item;
    return true;
}

/** Reads an optional boolean member into *dst. */
static bool rd_bool(const cJSON *o, const char *pre, const char *key, bool *dst, verr_t *e)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(o, key); /* Member or NULL. */

    if (item == NULL) {
        return true;
    }
    if (!cJSON_IsBool(item)) {
        return bad(e, "%s%s must be true or false", pre, key);
    }
    *dst = cJSON_IsTrue(item);
    return true;
}

/** Reads an optional integer member in lo..hi. Sets *out and *found when present. */
static bool rd_int(const cJSON *o, const char *pre, const char *key, int lo, int hi, int *out,
                   bool *found, verr_t *e)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(o, key); /* Member or NULL. */
    double v;                                                     /* Numeric value of the member. */

    *found = false;
    if (item == NULL) {
        return true;
    }
    v = cJSON_IsNumber(item) ? item->valuedouble : -1e12;
    if (!cJSON_IsNumber(item) || v < (double)lo || v > (double)hi || (double)(int)v != v) {
        return bad(e, "%s%s must be a whole number from %d to %d", pre, key, lo, hi);
    }
    *out = (int)v;
    *found = true;
    return true;
}

/** Reads an optional integer member into a uint8_t. */
static bool rd_u8(const cJSON *o, const char *pre, const char *key, int lo, int hi, uint8_t *dst,
                  verr_t *e)
{
    int v = 0;       /* Parsed value. */
    bool found;      /* True when the member exists. */

    if (!rd_int(o, pre, key, lo, hi, &v, &found, e)) {
        return false;
    }
    if (found) {
        *dst = (uint8_t)v;
    }
    return true;
}

/** Reads an optional integer member into a uint16_t. */
static bool rd_u16(const cJSON *o, const char *pre, const char *key, int lo, int hi, uint16_t *dst,
                   verr_t *e)
{
    int v = 0;       /* Parsed value. */
    bool found;      /* True when the member exists. */

    if (!rd_int(o, pre, key, lo, hi, &v, &found, e)) {
        return false;
    }
    if (found) {
        *dst = (uint16_t)v;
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
        return bad(e, "%s%s must be text", pre, key);
    }
    s = item->valuestring;
    n = strlen(s);
    if (n >= cap) {
        return bad(e, "%s%s is too long (at most %d characters)", pre, key, (int)(cap - 1));
    }
    if (n == 0 && allow_empty) {
        memset(dst, 0, cap);
        return true;
    }
    if (n < minlen) {
        return bad(e, "%s%s needs at least %d characters", pre, key, (int)minlen);
    }
    for (i = 0; i < n; i++) {
        if ((unsigned char)s[i] < 0x20 || s[i] == 0x7f) {
            return bad(e, "%s%s contains a control character", pre, key);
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
        return bad(e, "%s%s must be an IPv4 address such as 192.168.1.20", pre, key);
    }
    memset(dst, 0, cap);
    memcpy(dst, tmp, strlen(tmp));
    return true;
}

/** Reads an optional enum member given as one of names. Sets *dst to the index. */
static bool rd_enum(const cJSON *o, const char *pre, const char *key, const char *const *names,
                    size_t count, int *dst, verr_t *e)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(o, key); /* Member or NULL. */
    size_t i;                                                     /* Table index. */
    char list[192] = {0};                                         /* Allowed names for the message. */

    if (item == NULL) {
        return true;
    }
    if (cJSON_IsString(item) && item->valuestring != NULL) {
        for (i = 0; i < count; i++) {
            if (strcmp(item->valuestring, names[i]) == 0) {
                *dst = (int)i;
                return true;
            }
        }
    }
    for (i = 0; i < count; i++) {
        size_t used = strlen(list); /* Bytes used in the list. */
        snprintf(list + used, sizeof(list) - used, "%s%s", i ? ", " : "", names[i]);
    }
    return bad(e, "%s%s must be one of: %s", pre, key, list);
}

/** Reads an optional "#rrggbb" color member. */
static bool rd_color(const cJSON *o, const char *pre, const char *key, pd_rgb_t *dst, verr_t *e)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(o, key); /* Member or NULL. */
    const char *s;                                                /* Text of the member. */
    unsigned long v;                                              /* Parsed color value. */
    char *end = NULL;                                             /* End of the parsed digits. */
    size_t i;                                                     /* Character index. */

    if (item == NULL) {
        return true;
    }
    s = cJSON_IsString(item) ? item->valuestring : NULL;
    if (s == NULL || strlen(s) != 7 || s[0] != '#') {
        return bad(e, "%s%s must be a color like #ff8800", pre, key);
    }
    for (i = 1; i < 7; i++) {
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f') || (s[i] >= 'A' && s[i] <= 'F'))) {
            return bad(e, "%s%s must be a color like #ff8800", pre, key);
        }
    }
    v = strtoul(s + 1, &end, 16);
    dst->r = (uint8_t)(v >> 16);
    dst->g = (uint8_t)(v >> 8);
    dst->b = (uint8_t)v;
    return true;
}

/**
 * Reads the optional "effect" member of a profile object. Only the effects in mask are accepted, so an
 * effect that the product does not offer fails with the list of the ones it does. An absent member keeps
 * the current value, which must be in mask too.
 */
static bool rd_fx(const cJSON *o, const char *pre, pd_fx_t *dst, uint32_t mask, verr_t *e)
{
    int pick = 0;                    /* Index into the allowed list. */
    int count = 0;                   /* Number of allowed effects. */
    int i;                           /* Effect index. */
    const char *names[PD_FX_COUNT];  /* Wire names of the allowed effects. */
    pd_fx_t fx[PD_FX_COUNT];         /* Allowed effects, same order as names. */

    for (i = 0; i < PD_FX_COUNT; i++) {
        if ((mask & PD_FX_BIT(i)) != 0) {
            names[count] = pd_fx_name((pd_fx_t)i);
            fx[count] = (pd_fx_t)i;
            count++;
        }
    }
    if (cJSON_GetObjectItemCaseSensitive(o, "effect") == NULL) {
        return (mask & PD_FX_BIT(*dst)) != 0 ? true : bad(e, "%seffect is not offered by this product", pre);
    }
    if (!rd_enum(o, pre, "effect", names, (size_t)count, &pick, e)) {
        return false;
    }
    *dst = fx[pick];
    return true;
}

/** Reads an optional profile object. pre is the dotted path of the object, ending with a dot. */
static bool rd_profile(const cJSON *o, const char *pre, pd_profile_t *p, verr_t *e)
{
    if (o == NULL) {
        return true;
    }
    if (!rd_fx(o, pre, &p->fx, pd_product()->fx_mask, e)) {
        return false;
    }
    return rd_color(o, pre, "color", &p->color, e) && rd_u8(o, pre, "brightness", 0, 100, &p->brightness, e) &&
           rd_u8(o, pre, "speed", 1, 100, &p->speed, e) && rd_bool(o, pre, "fill", &p->fill, e) &&
           rd_bool(o, pre, "speed_fan", &p->speed_fan, e) &&
           rd_color(o, pre, "rest", &p->rest, e);
}

/** Reads an optional logo object. pre is the dotted path of the object, ending with a dot. */
static bool rd_logo(const cJSON *o, const char *pre, pd_settings_t *s, verr_t *e)
{
    if (o == NULL) {
        return true;
    }
    if (!rd_bool(o, pre, "power", &s->logo.power, e) || !rd_fx(o, pre, &s->logo.fx, pd_product()->logo->fx_mask, e)) {
        return false;
    }
    return rd_color(o, pre, "color", &s->logo.color, e) &&
           rd_u8(o, pre, "brightness", 0, 100, &s->logo.brightness, e) &&
           rd_u8(o, pre, "speed", 1, 100, &s->logo.speed, e);
}

/** Reads an optional music profile object. pre is the dotted path of the object, ending with a dot. */
static bool rd_music(const cJSON *o, const char *pre, pd_music_t *m, verr_t *e)
{
    int fx = (int)m->fx;             /* Effect index. */
    int pal = (int)m->palette;       /* Palette index. */
    const char *names[PD_MFX_COUNT]; /* Wire names of all music effects. */
    const char *pals[PD_MPAL_COUNT]; /* Wire names of all music palettes. */
    int i;                           /* Table index for the name tables. */

    if (o == NULL) {
        return true;
    }
    for (i = 0; i < PD_MFX_COUNT; i++) {
        names[i] = pd_music_fx_name((pd_music_fx_t)i);
    }
    for (i = 0; i < PD_MPAL_COUNT; i++) {
        pals[i] = pd_music_palette_name((pd_music_palette_t)i);
    }
    if (!rd_enum(o, pre, "effect", names, PD_MFX_COUNT, &fx, e) ||
        !rd_enum(o, pre, "palette", pals, PD_MPAL_COUNT, &pal, e)) {
        return false;
    }
    m->fx = (pd_music_fx_t)fx;
    m->palette = (pd_music_palette_t)pal;
    return rd_color(o, pre, "color", &m->color, e) &&
           rd_u8(o, pre, "brightness", 0, 100, &m->brightness, e) &&
           rd_u8(o, pre, "speed", 1, 100, &m->speed, e) &&
           rd_u8(o, pre, "sensitivity", 1, 100, &m->sensitivity, e);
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
        return bad(e, "device.hostname may use letters, digits, and hyphens only");
    }
    for (i = 0; i < (int)COUNT_OF(s_langs); i++) {
        if (strcmp(s->lang, s_langs[i]) == 0) {
            lang = i;
        }
    }
    if (!rd_enum(sec, "device.", "lang", s_langs, COUNT_OF(s_langs), &lang, e)) {
        return false;
    }
    snprintf(s->lang, sizeof(s->lang), "%s", s_langs[lang]);
    return rd_bool(sec, "device.", "setup_done", &s->setup_done, e);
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
        !rd_enum(sec, "wifi.", "ap_mode", s_ap_modes, COUNT_OF(s_ap_modes), &mode, e) ||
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
           rd_bool(sec, "printer.", "auto_address", &s->auto_address, e);
}

/** Applies the "ha" section of a patch. */
static bool patch_ha(pd_settings_t *s, const cJSON *sec, verr_t *e)
{
    if (sec == NULL) {
        return true;
    }
    return rd_bool(sec, "ha.", "enabled", &s->ha_enabled, e) &&
           rd_str(sec, "ha.", "host", s->ha_host, sizeof(s->ha_host), 0, true, e) &&
           rd_u16(sec, "ha.", "port", 1, 65535, &s->ha_port, e) &&
           rd_str(sec, "ha.", "user", s->ha_user, sizeof(s->ha_user), 0, true, e) &&
           rd_secret(sec, "ha.", "password", s->ha_pass, sizeof(s->ha_pass), 1, e) &&
           rd_bool(sec, "ha.", "discovery", &s->ha_discovery, e);
}

/** Returns true when a source is a printer data source, which is Bambu or Home Assistant. */
static bool source_connected(pd_source_t src)
{
    return src == PD_SRC_BAMBU || src == PD_SRC_HA;
}

/** Returns the plain error for a light mode that the source does not allow, or NULL when the pair is valid. */
static const char *mode_error(pd_source_t src, pd_mode_t mode)
{
    if (source_connected(src) && mode != PD_MODE_PRINTER) {
        return "light.mode must be printer while a printer source is set";
    }
    if (src == PD_SRC_DDP && mode != PD_MODE_MANUAL) {
        return "light.mode must be manual while the source is ddp";
    }
    if (src == PD_SRC_NONE && mode == PD_MODE_PRINTER) {
        return "light.mode must be manual or music while the source is none";
    }
    return NULL;
}

/**
 * Fixes a source and mode pair that the rules refuse, as the load path needs. A printer source with
 * music becomes printer with idle music on, a printer source with manual becomes printer, source
 * none with printer becomes manual, and source ddp with printer or music becomes manual. Returns true
 * when s changed.
 */
static bool migrate_light(pd_settings_t *s)
{
    if (source_connected(s->source) && s->mode == PD_MODE_MUSIC) {
        s->mode = PD_MODE_PRINTER;
        s->idle_music = true;
        return true;
    }
    if (source_connected(s->source) && s->mode == PD_MODE_MANUAL) {
        s->mode = PD_MODE_PRINTER;
        return true;
    }
    if (s->source == PD_SRC_NONE && s->mode == PD_MODE_PRINTER) {
        s->mode = PD_MODE_MANUAL;
        return true;
    }
    if (s->source == PD_SRC_DDP && s->mode != PD_MODE_MANUAL) {
        s->mode = PD_MODE_MANUAL;
        return true;
    }
    return false;
}

/** Applies the "light" section of a patch. */
static bool patch_light(pd_settings_t *s, const cJSON *sec, verr_t *e)
{
    const cJSON *states = NULL;    /* The "states" section or NULL. */
    const cJSON *manual = NULL;    /* The "manual" section or NULL. */
    const cJSON *music = NULL;     /* The "music" section or NULL. */
    const cJSON *logo = NULL;      /* The "logo" section or NULL. */
    const cJSON *one = NULL;       /* One per-state section or NULL. */
    int mode = (int)s->mode;       /* Light mode index. */
    int order = (int)s->color_order; /* Channel order index. */
    int st;                        /* State index. */
    char pre[40];                  /* Dotted path prefix for messages. */

    if (sec == NULL) {
        return true;
    }
    if (!rd_bool(sec, "light.", "power", &s->power, e) ||
        !rd_enum(sec, "light.", "mode", s_modes, COUNT_OF(s_modes), &mode, e) ||
        !rd_u8(sec, "light.", "brightness", 0, 100, &s->brightness, e) ||
        !rd_bool(sec, "light.", "idle_music", &s->idle_music, e) ||
        !rd_bool(sec, "light.", "reverse", &s->reverse, e) ||
        !rd_u16(sec, "light.", "standby_min", 0, 240, &s->standby_min, e) ||
        !rd_u16(sec, "light.", "finish_hold_min", 0, 240, &s->finish_hold_min, e) ||
        !rd_u8(sec, "light.", "led_count", 1, PD_LED_MAX, &s->led_count, e) ||
        !rd_enum(sec, "light.", "color_order", s_orders, COUNT_OF(s_orders), &order, e) ||
        !rd_u16(sec, "light.", "current_ma", 100, 1200, &s->current_ma, e)) {
        return false;
    }
    if (s->standby_min != 0 && s->standby_min < 5) {
        return bad(e, "light.standby_min must be 0 (off) or 5 to 240");
    }
    if (!pd_product()->audio) {
        if (mode == (int)PD_MODE_MUSIC) {
            return bad(e, "light.mode cannot be music: this product has no microphone");
        }
        if (s->idle_music) {
            return bad(e, "light.idle_music cannot be on: this product has no microphone");
        }
        if (cJSON_GetObjectItemCaseSensitive(sec, "music") != NULL) {
            return bad(e, "light.music is not available: this product has no microphone");
        }
    }
    if (pd_product()->logo == NULL && cJSON_GetObjectItemCaseSensitive(sec, "logo") != NULL) {
        return bad(e, "light.logo is not available: this product has no logo light");
    }
    s->mode = (pd_mode_t)mode;
    s->color_order = (pd_color_order_t)order;

    if (!rd_section(sec, "manual", &manual, e) || !rd_profile(manual, "light.manual.", &s->manual, e) ||
        !rd_section(sec, "music", &music, e) || !rd_music(music, "light.music.", &s->music, e) ||
        !rd_section(sec, "logo", &logo, e) || !rd_logo(logo, "light.logo.", s, e) ||
        !rd_section(sec, "states", &states, e)) {
        return false;
    }
    if (states != NULL) {
        for (st = 0; st < PD_ST_COUNT; st++) {
            if (!rd_section(states, pd_state_name((pd_state_id_t)st), &one, e)) {
                return false;
            }
            snprintf(pre, sizeof(pre), "light.states.%s.", pd_state_name((pd_state_id_t)st));
            if (!rd_profile(one, pre, &s->state[st], e)) {
                return false;
            }
        }
    }
    return true;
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
    pd_source_t old_source = s->source; /* Source before the patch. */
    pd_mode_t old_mode = s->mode;       /* Light mode before the patch. */
    const char *merr;           /* Mode and source pair error or NULL. */

    if (!cJSON_IsObject(root)) {
        return bad(&ve, "Settings must be a JSON object");
    }
    if (!rd_int(root, "", "version", 0, 100000, &ver, &found, &ve)) {
        return false;
    }
    if (found && ver != PD_SETTINGS_VERSION) {
        return bad(&ve, "This settings file version (%d) is not supported", ver);
    }
    if (!rd_section(root, "device", &sec, &ve) || !patch_device(s, sec, &ve) ||
        !rd_section(root, "wifi", &sec, &ve) || !patch_wifi(s, sec, &ve)) {
        return false;
    }
    if (cJSON_GetObjectItemCaseSensitive(root, "source") != NULL) {
        int src = (int)s->source; /* Source index. */
        if (!rd_enum(root, "", "source", s_sources, COUNT_OF(s_sources), &src, &ve)) {
            return false;
        }
        s->source = (pd_source_t)src;
    }
    if (!rd_section(root, "printer", &sec, &ve) || !patch_printer(s, sec, &ve) ||
        !rd_section(root, "ha", &sec, &ve) || !patch_ha(s, sec, &ve)) {
        return false;
    }
    if (s->ha_enabled && s->ha_host[0] == '\0') {
        return bad(&ve, "ha.host is needed when Home Assistant is enabled");
    }
    if (!rd_section(root, "light", &sec, &ve) || !patch_light(s, sec, &ve)) {
        return false;
    }
    if (!load) {
        if (s->source != old_source && cJSON_GetObjectItemCaseSensitive(sec, "mode") == NULL) {
            /* A source change without light.mode picks the mode that the new source allows. */
            if (source_connected(s->source)) {
                s->mode = PD_MODE_PRINTER;
            } else if (s->source == PD_SRC_DDP) {
                s->mode = PD_MODE_MANUAL; /* Source ddp allows only the manual mode. */
            } else {
                s->mode = old_mode == PD_MODE_MUSIC ? PD_MODE_MUSIC : PD_MODE_MANUAL;
            }
        }
        merr = mode_error(s->source, s->mode);
        if (merr != NULL) {
            return bad(&ve, "%s", merr);
        }
    }
    s->version = PD_SETTINGS_VERSION;
    return true;
}

/* ------------------------------------------------------------------------------------------
 * Serialization
 * ---------------------------------------------------------------------------------------- */

/** Formats a color as "#rrggbb" into out, which holds at least 8 bytes. */
static void color_text(const pd_rgb_t *c, char *out)
{
    snprintf(out, 8, "#%02x%02x%02x", c->r, c->g, c->b);
}

/** Builds the JSON object of one profile. Returns NULL on allocation failure. */
static cJSON *profile_json(const pd_profile_t *p)
{
    cJSON *o = cJSON_CreateObject(); /* Profile object. */
    char col[8];                     /* Color text. */
    bool ok;                         /* True while every member was added. */

    if (o == NULL) {
        return NULL;
    }
    ok = cJSON_AddStringToObject(o, "effect", pd_fx_name(p->fx)) != NULL;
    color_text(&p->color, col);
    ok = ok && cJSON_AddStringToObject(o, "color", col) != NULL;
    ok = ok && cJSON_AddNumberToObject(o, "brightness", p->brightness) != NULL;
    ok = ok && cJSON_AddNumberToObject(o, "speed", p->speed) != NULL;
    ok = ok && cJSON_AddBoolToObject(o, "fill", p->fill) != NULL;
    ok = ok && cJSON_AddBoolToObject(o, "speed_fan", p->speed_fan) != NULL;
    color_text(&p->rest, col);
    ok = ok && cJSON_AddStringToObject(o, "rest", col) != NULL;
    if (!ok) {
        cJSON_Delete(o);
        return NULL;
    }
    return o;
}

/** Builds the JSON object of the music profile. Returns NULL on allocation failure. */
static cJSON *music_json(const pd_music_t *m)
{
    cJSON *o = cJSON_CreateObject(); /* Music profile object. */
    char col[8];                     /* Color text. */
    bool ok;                         /* True while every member was added. */

    if (o == NULL) {
        return NULL;
    }
    ok = cJSON_AddStringToObject(o, "effect", pd_music_fx_name(m->fx)) != NULL;
    color_text(&m->color, col);
    ok = ok && cJSON_AddStringToObject(o, "color", col) != NULL;
    ok = ok && cJSON_AddStringToObject(o, "palette", pd_music_palette_name(m->palette)) != NULL;
    ok = ok && cJSON_AddNumberToObject(o, "brightness", m->brightness) != NULL;
    ok = ok && cJSON_AddNumberToObject(o, "speed", m->speed) != NULL;
    ok = ok && cJSON_AddNumberToObject(o, "sensitivity", m->sensitivity) != NULL;
    if (!ok) {
        cJSON_Delete(o);
        return NULL;
    }
    return o;
}

/** Builds the JSON object of the logo light. Returns NULL on allocation failure. */
static cJSON *logo_json(const pd_settings_t *s)
{
    cJSON *o = cJSON_CreateObject(); /* Logo object. */
    char col[8];                     /* Color text. */
    bool ok;                         /* True while every member was added. */

    if (o == NULL) {
        return NULL;
    }
    ok = cJSON_AddBoolToObject(o, "power", s->logo.power) != NULL;
    ok = ok && cJSON_AddStringToObject(o, "effect", pd_fx_name(s->logo.fx)) != NULL;
    color_text(&s->logo.color, col);
    ok = ok && cJSON_AddStringToObject(o, "color", col) != NULL;
    ok = ok && cJSON_AddNumberToObject(o, "brightness", s->logo.brightness) != NULL;
    ok = ok && cJSON_AddNumberToObject(o, "speed", s->logo.speed) != NULL;
    if (!ok) {
        cJSON_Delete(o);
        return NULL;
    }
    return o;
}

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
    cJSON *dev, *wifi, *pr, *ha, *light, *states; /* Section objects. */
    cJSON *prof;                        /* One profile object. */
    bool ok = root != NULL;             /* True while no allocation failed. */
    int st;                             /* State index. */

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

    light = cJSON_AddObjectToObject(root, "light");
    ok = ok && light != NULL && cJSON_AddBoolToObject(light, "power", s->power) &&
         cJSON_AddStringToObject(light, "mode", s_modes[s->mode]) &&
         cJSON_AddNumberToObject(light, "brightness", s->brightness) &&
         cJSON_AddBoolToObject(light, "reverse", s->reverse) &&
         cJSON_AddNumberToObject(light, "standby_min", s->standby_min) &&
         cJSON_AddNumberToObject(light, "finish_hold_min", s->finish_hold_min) &&
         cJSON_AddNumberToObject(light, "led_count", s->led_count) &&
         cJSON_AddStringToObject(light, "color_order", s_orders[s->color_order]) &&
         cJSON_AddNumberToObject(light, "current_ma", s->current_ma);
    if (ok) {
        prof = profile_json(&s->manual);
        ok = prof != NULL;
        if (ok) {
            cJSON_AddItemToObject(light, "manual", prof);
        }
    }
    if (ok && pd_product()->audio) {
        prof = music_json(&s->music);
        ok = prof != NULL;
        if (ok) {
            cJSON_AddItemToObject(light, "music", prof);
            ok = cJSON_AddBoolToObject(light, "idle_music", s->idle_music) != NULL;
        }
    }
    if (ok && pd_product()->logo != NULL) {
        prof = logo_json(s);
        ok = prof != NULL;
        if (ok) {
            cJSON_AddItemToObject(light, "logo", prof);
        }
    }
    states = ok ? cJSON_AddObjectToObject(light, "states") : NULL;
    ok = ok && states != NULL;
    for (st = 0; ok && st < PD_ST_COUNT; st++) {
        prof = profile_json(&s->state[st]);
        ok = prof != NULL;
        if (ok) {
            cJSON_AddItemToObject(states, pd_state_name((pd_state_id_t)st), prof);
        }
    }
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

/** Returns true when two profiles hold the same values. */
static bool profile_eq(const pd_profile_t *a, const pd_profile_t *b)
{
    return a->fx == b->fx && a->color.r == b->color.r && a->color.g == b->color.g && a->color.b == b->color.b &&
           a->brightness == b->brightness && a->speed == b->speed && a->fill == b->fill &&
           a->speed_fan == b->speed_fan &&
           a->rest.r == b->rest.r && a->rest.g == b->rest.g && a->rest.b == b->rest.b;
}

/** Returns true when two music profiles hold the same values. */
static bool music_eq(const pd_music_t *a, const pd_music_t *b)
{
    return a->fx == b->fx && a->color.r == b->color.r && a->color.g == b->color.g &&
           a->color.b == b->color.b && a->palette == b->palette && a->brightness == b->brightness &&
           a->speed == b->speed && a->sensitivity == b->sensitivity;
}

/** Returns true when two logo lights hold the same values. */
static bool logo_eq(const pd_settings_t *a, const pd_settings_t *b)
{
    return a->logo.power == b->logo.power && a->logo.fx == b->logo.fx && a->logo.color.r == b->logo.color.r &&
           a->logo.color.g == b->logo.color.g && a->logo.color.b == b->logo.color.b &&
           a->logo.brightness == b->logo.brightness && a->logo.speed == b->logo.speed;
}

/** Returns the PD_CHG_* mask of the groups in which a and b differ. */
static uint32_t diff_mask(const pd_settings_t *a, const pd_settings_t *b)
{
    uint32_t m = 0; /* Changed groups. */
    int st;         /* State index. */
    bool light_same; /* True while all light fields match. */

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
    light_same = a->power == b->power && a->mode == b->mode && a->brightness == b->brightness &&
                 a->idle_music == b->idle_music && a->reverse == b->reverse &&
                 a->standby_min == b->standby_min &&
                 a->finish_hold_min == b->finish_hold_min && a->led_count == b->led_count &&
                 a->color_order == b->color_order && a->current_ma == b->current_ma &&
                 profile_eq(&a->manual, &b->manual) && music_eq(&a->music, &b->music) && logo_eq(a, b);
    for (st = 0; light_same && st < PD_ST_COUNT; st++) {
        light_same = profile_eq(&a->state[st], &b->state[st]);
    }
    if (!light_same) {
        m |= PD_CHG_LIGHT;
    }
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
            migrated = migrate_light(&loaded);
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
    light_defaults(&cand);
    if (!source_connected(cand.source)) {
        cand.mode = PD_MODE_MANUAL; /* The default mode is printer, which source none and ddp do not allow. */
    }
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
        pd_settings_changed(PD_CHG_DEVICE | PD_CHG_WIFI | PD_CHG_SOURCE | PD_CHG_PRINTER | PD_CHG_HA | PD_CHG_LIGHT);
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
