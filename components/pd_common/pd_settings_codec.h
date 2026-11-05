/**
 * Shared settings validation readers: the error destination type and the typed member readers
 * that the core and the extension settings code use. Private to components/pd_common.
 * Owner: core. Used by pd_settings.c and pd_light_settings.c.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

/** Destination of one validation error message. */
typedef struct {
    char *buf;   /**< Message buffer, may be NULL. */
    size_t len;  /**< Size of buf in bytes. */
} verr_t;

/** Stores a formatted error message and returns false so callers can write `return pd_codec_bad(...)`. */
bool pd_codec_bad(verr_t *e, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/** Reads an object member that must be a JSON object. Absent members give *out = NULL. */
bool pd_codec_rd_section(const cJSON *parent, const char *key, const cJSON **out, verr_t *e);
/** Reads an optional boolean member into *dst. */
bool pd_codec_rd_bool(const cJSON *o, const char *pre, const char *key, bool *dst, verr_t *e);
/** Reads an optional integer member in lo..hi. Sets *out and *found when present. */
bool pd_codec_rd_int(const cJSON *o, const char *pre, const char *key, int lo, int hi, int *out,
                     bool *found, verr_t *e);
/** Reads an optional integer member into a uint8_t. */
bool pd_codec_rd_u8(const cJSON *o, const char *pre, const char *key, int lo, int hi, uint8_t *dst,
                    verr_t *e);
/** Reads an optional integer member into a uint16_t. */
bool pd_codec_rd_u16(const cJSON *o, const char *pre, const char *key, int lo, int hi, uint16_t *dst,
                     verr_t *e);
/** Reads an optional enum member given as one of names. Sets *dst to the index. */
bool pd_codec_rd_enum(const cJSON *o, const char *pre, const char *key, const char *const *names,
                      size_t count, int *dst, verr_t *e);
