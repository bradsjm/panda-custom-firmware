/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Shared settings validation readers. The checks and the error messages are the ones that pd_settings.c
 * held before the light extension was split out.
 * Owner: core. Contract: pd_settings_codec.h.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "pd.h"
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

/** Returns true when s is a dotted IPv4 address with four decimal parts of 0..255. */
bool pd_codec_valid_ipv4(const char *s, int parts[4])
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

    if (!pd_codec_valid_ipv4(s, p)) {
        return false;
    }
    return p[0] >= 1 && p[0] <= 223 && p[0] != 127 && p[3] >= 1 && p[3] <= 254;
}

/**
 * Reads an optional string member into a zero-padded buffer of cap bytes.
 * The text needs minlen..cap-1 bytes and no control characters. An empty value passes when
 * allow_empty is true.
 */
bool pd_codec_rd_str(const cJSON *o, const char *pre, const char *key, char *dst, size_t cap,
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
bool pd_codec_rd_secret(const cJSON *o, const char *pre, const char *key, char *dst, size_t cap,
                        size_t minlen, verr_t *e)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(o, key); /* Member or NULL. */

    if (item == NULL) {
        return true;
    }
    if (cJSON_IsString(item) && item->valuestring != NULL && item->valuestring[0] == '\0') {
        return true;
    }
    return pd_codec_rd_str(o, pre, key, dst, cap, minlen, false, e);
}

/** Reads an optional IPv4 string member. Empty is allowed. ap selects the stricter hotspot rule. */
bool pd_codec_rd_ip(const cJSON *o, const char *pre, const char *key, char *dst, size_t cap, bool ap,
                    verr_t *e)
{
    char tmp[PD_LEN_IP] = {0}; /* Candidate text, checked before it replaces dst. */
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(o, key); /* Member or NULL. */

    if (item == NULL) {
        return true;
    }
    if (!pd_codec_rd_str(o, pre, key, tmp, sizeof(tmp), 0, true, e)) {
        return false;
    }
    if (tmp[0] != '\0' && !(ap ? valid_ap_ip(tmp) : pd_codec_valid_ipv4(tmp, NULL))) {
        return pd_codec_bad(e, "%s%s must be an IPv4 address such as 192.168.1.20", pre, key);
    }
    memset(dst, 0, cap);
    memcpy(dst, tmp, strlen(tmp));
    return true;
}

/**
 * Adds one secret to an object. With credentials the text is written under key. Without them
 * the text is left out and a boolean "<key>_set" is written.
 */
bool pd_codec_add_secret(cJSON *o, const char *key, const char *value, bool credentials)
{
    char flag[32]; /* Name of the "_set" member. */

    if (credentials) {
        return cJSON_AddStringToObject(o, key, value) != NULL;
    }
    snprintf(flag, sizeof(flag), "%s_set", key);
    return cJSON_AddBoolToObject(o, flag, value[0] != '\0') != NULL;
}
