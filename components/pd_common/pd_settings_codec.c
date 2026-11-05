/**
 * Shared settings validation readers. The checks and the error messages are the ones that pd_settings.c
 * held before the light extension was split out.
 * Owner: core. Contract: pd_settings_codec.h.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "pd_settings_codec.h"

/** Stores a formatted error message and returns false so callers can write `return pd_codec_bad(...)`. */
bool pd_codec_bad(verr_t *e, const char *fmt, ...)
{
    va_list ap; /* Variable arguments of the message. */

    if (e != NULL && e->buf != NULL && e->len > 0) {
        va_start(ap, fmt);
        vsnprintf(e->buf, e->len, fmt, ap);
        va_end(ap);
    }
    return false;
}

/** Reads an object member that must be a JSON object. Absent members give *out = NULL. */
bool pd_codec_rd_section(const cJSON *parent, const char *key, const cJSON **out, verr_t *e)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(parent, key); /* Member or NULL. */

    *out = NULL;
    if (item == NULL) {
        return true;
    }
    if (!cJSON_IsObject(item)) {
        return pd_codec_bad(e, "\"%s\" must be an object", key);
    }
    *out = item;
    return true;
}

/** Reads an optional boolean member into *dst. */
bool pd_codec_rd_bool(const cJSON *o, const char *pre, const char *key, bool *dst, verr_t *e)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(o, key); /* Member or NULL. */

    if (item == NULL) {
        return true;
    }
    if (!cJSON_IsBool(item)) {
        return pd_codec_bad(e, "%s%s must be true or false", pre, key);
    }
    *dst = cJSON_IsTrue(item);
    return true;
}

/** Reads an optional integer member in lo..hi. Sets *out and *found when present. */
bool pd_codec_rd_int(const cJSON *o, const char *pre, const char *key, int lo, int hi, int *out,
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
        return pd_codec_bad(e, "%s%s must be a whole number from %d to %d", pre, key, lo, hi);
    }
    *out = (int)v;
    *found = true;
    return true;
}

/** Reads an optional integer member into a uint8_t. */
bool pd_codec_rd_u8(const cJSON *o, const char *pre, const char *key, int lo, int hi, uint8_t *dst,
                    verr_t *e)
{
    int v = 0;       /* Parsed value. */
    bool found;      /* True when the member exists. */

    if (!pd_codec_rd_int(o, pre, key, lo, hi, &v, &found, e)) {
        return false;
    }
    if (found) {
        *dst = (uint8_t)v;
    }
    return true;
}

/** Reads an optional integer member into a uint16_t. */
bool pd_codec_rd_u16(const cJSON *o, const char *pre, const char *key, int lo, int hi, uint16_t *dst,
                     verr_t *e)
{
    int v = 0;       /* Parsed value. */
    bool found;      /* True when the member exists. */

    if (!pd_codec_rd_int(o, pre, key, lo, hi, &v, &found, e)) {
        return false;
    }
    if (found) {
        *dst = (uint16_t)v;
    }
    return true;
}

/** Reads an optional enum member given as one of names. Sets *dst to the index. */
bool pd_codec_rd_enum(const cJSON *o, const char *pre, const char *key, const char *const *names,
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
    return pd_codec_bad(e, "%s%s must be one of: %s", pre, key, list);
}
