/**
 * PWR settings codec. See pwr_settings.h.
 * Owner: PWR logic.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "pd_settings_codec.h"
#include "pwr_settings.h"

/** Wire names of pwr_relay_boot_t. */
static const char *const s_boot_names[] = {"off", "on", "last"};
/** Wire names of pwr_link_priority_t. */
static const char *const s_link_names[] = {"wifi", "touch"};
/** Number of elements of a static array. */
#define COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))

/** Limits of the protection power settings in watts. */
#define PWR_LIMIT_W_MIN 10.0
/** Highest accepted protection power setting in watts. */
#define PWR_LIMIT_W_MAX 3000.0

/** Sets s to the factory defaults of the "pwr" section. */
void pwr_settings_defaults(pwr_settings_t *s)
{
    memset(s, 0, sizeof(*s));
    s->relay_boot = PWR_BOOT_LAST;
    s->usb1_follow = false;
    s->auto_off = false;
    s->countdown_s = 60;
    s->auto_off_bed_c = 0;
    s->auto_off_nozzle_c = 0;
    s->link_priority = PWR_LINK_WIFI;
    s->protect.limit_w = 0;
    s->protect.limit_s = 30;
    s->protect.sustained_w = 0;
    s->protect.sustained_min = 20;
    /* Default on, so a meter that never gives a sample still trips P8 and drops the relay. */
    s->protect.meter_fail_off = true;
    s->protect.meter_fail_min = 10;
}

/** Resets the "pwr" section of s to defaults. */
void pwr_settings_reset(pwr_settings_t *s)
{
    pwr_settings_defaults(s);
}

/** Rejects the root members of the light family before any other validation. */
bool pwr_settings_reject_foreign(const cJSON *root, char *err, size_t err_len)
{
    static const char *const keys[] = {"light", "source", "printer"}; /* Members of the light family. */
    verr_t ve = {err, err_len};                                      /* Error message destination. */
    size_t i;                                                        /* Key index. */

    for (i = 0; i < COUNT_OF(keys); i++) {
        if (cJSON_GetObjectItemCaseSensitive(root, keys[i]) != NULL) {
            return pd_codec_bad(&ve, "%s is not a setting of this product", keys[i]);
        }
    }
    return true;
}

/** Reads an optional integer member in lo..hi as a uint32_t. Rejects wrong types, fractions, NaN, and Inf. */
static bool rd_uint(const cJSON *o, const char *pre, const char *key, uint32_t lo, uint32_t hi, uint32_t *dst,
                    verr_t *e)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(o, key); /* Member or NULL. */
    double v;                                                     /* Numeric value. */

    if (item == NULL) {
        return true;
    }
    v = cJSON_IsNumber(item) ? item->valuedouble : -1.0;
    if (!cJSON_IsNumber(item) || !isfinite(v) || v < (double)lo || v > (double)hi || floor(v) != v) {
        return pd_codec_bad(e, "%s%s must be a whole number from %u to %u", pre, key, (unsigned)lo, (unsigned)hi);
    }
    *dst = (uint32_t)v;
    return true;
}

/** Reads an optional limit member: null (off, stored as 0) or a finite number in 10..3000. */
static bool rd_limit(const cJSON *o, const char *pre, const char *key, double *dst, verr_t *e)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(o, key); /* Member or NULL. */
    double v;                                                     /* Numeric value. */

    if (item == NULL) {
        return true;
    }
    if (cJSON_IsNull(item)) {
        *dst = 0;
        return true;
    }
    v = cJSON_IsNumber(item) ? item->valuedouble : 0.0;
    if (!cJSON_IsNumber(item) || !isfinite(v) || v < PWR_LIMIT_W_MIN || v > PWR_LIMIT_W_MAX) {
        return pd_codec_bad(e, "%s%s must be null or a number from 10 to 3000", pre, key);
    }
    *dst = v;
    return true;
}

/** Reads a uint32_t member into a smaller destination. */
static bool rd_u16(const cJSON *o, const char *pre, const char *key, uint32_t lo, uint32_t hi, uint16_t *dst,
                   verr_t *e)
{
    uint32_t v = *dst; /* Current value, replaced when the member is present. */

    if (!rd_uint(o, pre, key, lo, hi, &v, e)) {
        return false;
    }
    *dst = (uint16_t)v;
    return true;
}

/** Reads a uint32_t member into a byte. */
static bool rd_u8(const cJSON *o, const char *pre, const char *key, uint32_t lo, uint32_t hi, uint8_t *dst,
                  verr_t *e)
{
    uint32_t v = *dst; /* Current value, replaced when the member is present. */

    if (!rd_uint(o, pre, key, lo, hi, &v, e)) {
        return false;
    }
    *dst = (uint8_t)v;
    return true;
}

/** Applies the "protect" object of the pwr section to p. */
static bool patch_protect(pwr_protect_settings_t *p, const cJSON *sec, verr_t *e)
{
    if (sec == NULL) {
        return true;
    }
    return rd_limit(sec, "pwr.protect.", "limit_w", &p->limit_w, e) &&
           rd_u16(sec, "pwr.protect.", "limit_s", 5, 600, &p->limit_s, e) &&
           rd_limit(sec, "pwr.protect.", "sustained_w", &p->sustained_w, e) &&
           rd_u16(sec, "pwr.protect.", "sustained_min", 1, 240, &p->sustained_min, e) &&
           pd_codec_rd_bool(sec, "pwr.protect.", "meter_fail_off", &p->meter_fail_off, e) &&
           rd_u16(sec, "pwr.protect.", "meter_fail_min", 1, 120, &p->meter_fail_min, e);
}

/** Applies the "pwr" member of a settings patch to s, atomically. */
bool pwr_settings_patch(pwr_settings_t *s, const cJSON *root, bool load, char *err, size_t err_len)
{
    verr_t ve = {err, err_len};  /* Error message destination. */
    const cJSON *sec = NULL;     /* The pwr section or NULL. */
    const cJSON *touch = NULL;   /* The touch object or NULL. */
    const cJSON *prot = NULL;    /* The protect object or NULL. */
    pwr_settings_t tmp;          /* Candidate; s changes only after every member passed. */
    int boot;                    /* relay_boot index. */
    int link;                    /* link_priority index. */

    (void)load; /* Load and API paths validate alike; a stored record is a sparse patch too. */
    if (!pd_codec_rd_section(root, "pwr", &sec, &ve)) {
        return false;
    }
    if (sec == NULL) {
        return true;
    }
    tmp = *s;
    boot = (int)tmp.relay_boot;
    if (!pd_codec_rd_enum(sec, "pwr.", "relay_boot", s_boot_names, COUNT_OF(s_boot_names), &boot, &ve) ||
        !pd_codec_rd_bool(sec, "pwr.", "usb1_follow", &tmp.usb1_follow, &ve) ||
        !pd_codec_rd_bool(sec, "pwr.", "auto_off", &tmp.auto_off, &ve) ||
        !rd_uint(sec, "pwr.", "countdown_s", 1, 86400, &tmp.countdown_s, &ve) ||
        !rd_u8(sec, "pwr.", "auto_off_bed_c", 0, 127, &tmp.auto_off_bed_c, &ve) ||
        !rd_u8(sec, "pwr.", "auto_off_nozzle_c", 0, 127, &tmp.auto_off_nozzle_c, &ve)) {
        return false;
    }
    tmp.relay_boot = (pwr_relay_boot_t)boot;
    if (!pd_codec_rd_section(sec, "touch", &touch, &ve)) {
        return false;
    }
    if (touch != NULL) {
        link = (int)tmp.link_priority;
        if (!pd_codec_rd_enum(touch, "pwr.touch.", "link_priority", s_link_names, COUNT_OF(s_link_names), &link, &ve)) {
            return false;
        }
        tmp.link_priority = (pwr_link_priority_t)link;
    }
    if (!pd_codec_rd_section(sec, "protect", &prot, &ve) || !patch_protect(&tmp.protect, prot, &ve)) {
        return false;
    }
    *s = tmp;
    return true;
}

/** Adds a limit member: null when off, else the number. Returns false on allocation failure. */
static bool add_limit(cJSON *o, const char *key, double w)
{
    return w == 0 ? cJSON_AddNullToObject(o, key) != NULL : cJSON_AddNumberToObject(o, key, w) != NULL;
}

/** Appends the "pwr" member to the settings document under construction. */
bool pwr_settings_json(cJSON *root, const pwr_settings_t *s)
{
    cJSON *pwr;   /* The pwr object. */
    cJSON *touch; /* The touch object. */
    cJSON *prot;  /* The protect object. */

    pwr = cJSON_AddObjectToObject(root, "pwr");
    if (pwr == NULL || !cJSON_AddStringToObject(pwr, "relay_boot", s_boot_names[s->relay_boot]) ||
        !cJSON_AddBoolToObject(pwr, "usb1_follow", s->usb1_follow) ||
        !cJSON_AddBoolToObject(pwr, "auto_off", s->auto_off) ||
        !cJSON_AddNumberToObject(pwr, "countdown_s", s->countdown_s) ||
        !cJSON_AddNumberToObject(pwr, "auto_off_bed_c", s->auto_off_bed_c) ||
        !cJSON_AddNumberToObject(pwr, "auto_off_nozzle_c", s->auto_off_nozzle_c)) {
        return false;
    }
    touch = cJSON_AddObjectToObject(pwr, "touch");
    if (touch == NULL || !cJSON_AddStringToObject(touch, "link_priority", s_link_names[s->link_priority])) {
        return false;
    }
    prot = cJSON_AddObjectToObject(pwr, "protect");
    return prot != NULL && add_limit(prot, "limit_w", s->protect.limit_w) &&
           cJSON_AddNumberToObject(prot, "limit_s", s->protect.limit_s) &&
           add_limit(prot, "sustained_w", s->protect.sustained_w) &&
           cJSON_AddNumberToObject(prot, "sustained_min", s->protect.sustained_min) &&
           cJSON_AddBoolToObject(prot, "meter_fail_off", s->protect.meter_fail_off) &&
           cJSON_AddNumberToObject(prot, "meter_fail_min", s->protect.meter_fail_min);
}

/** Returns the settings change bits in which a and b differ. */
uint32_t pwr_settings_diff(const pwr_settings_t *a, const pwr_settings_t *b)
{
    uint32_t m = 0; /* Changed groups. */

    if (a->relay_boot != b->relay_boot || a->usb1_follow != b->usb1_follow || a->auto_off != b->auto_off ||
        a->countdown_s != b->countdown_s || a->auto_off_bed_c != b->auto_off_bed_c ||
        a->auto_off_nozzle_c != b->auto_off_nozzle_c || a->protect.limit_w != b->protect.limit_w ||
        a->protect.limit_s != b->protect.limit_s || a->protect.sustained_w != b->protect.sustained_w ||
        a->protect.sustained_min != b->protect.sustained_min ||
        a->protect.meter_fail_off != b->protect.meter_fail_off ||
        a->protect.meter_fail_min != b->protect.meter_fail_min) {
        m |= PWR_CHG_POWER;
    }
    if (a->link_priority != b->link_priority) {
        m |= PWR_CHG_TOUCH;
    }
    return m;
}

/** Fixes stored settings that the rules refuse. There is no migration, so it changes nothing. */
bool pwr_settings_migrate(pwr_settings_t *s)
{
    (void)s; /* No migration is documented. */
    return false;
}

/** Refuses an output-setting change while an OTA upload runs. */
bool pwr_settings_ota_admit(const pwr_settings_t *cur, const pwr_settings_t *cand, bool ota_active, char *err,
                            size_t err_len)
{
    verr_t ve = {err, err_len}; /* Error message destination. */

    if (!ota_active) {
        return true;
    }
    if (cur->usb1_follow != cand->usb1_follow || cur->auto_off != cand->auto_off ||
        cur->relay_boot != cand->relay_boot) {
        return pd_codec_bad(&ve, "ota: output settings cannot change during an update");
    }
    return true;
}
