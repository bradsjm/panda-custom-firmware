/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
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
/** Returns true when s is a dotted IPv4 address with four decimal parts of 0..255. Fills parts when it is not NULL. */
bool pd_codec_valid_ipv4(const char *s, int parts[4]);
/**
 * Reads an optional string member into a zero-padded buffer of cap bytes.
 * The text needs minlen..cap-1 bytes and no control characters. An empty value passes when
 * allow_empty is true.
 */
bool pd_codec_rd_str(const cJSON *o, const char *pre, const char *key, char *dst, size_t cap,
                     size_t minlen, bool allow_empty, verr_t *e);
/** Reads an optional secret member. An empty or absent value keeps the stored text. */
bool pd_codec_rd_secret(const cJSON *o, const char *pre, const char *key, char *dst, size_t cap,
                        size_t minlen, verr_t *e);
/** Reads an optional IPv4 string member. Empty is allowed. ap selects the stricter hotspot rule. */
bool pd_codec_rd_ip(const cJSON *o, const char *pre, const char *key, char *dst, size_t cap, bool ap,
                    verr_t *e);
/**
 * Adds one secret to an object. With credentials the text is written under key. Without them
 * the text is left out and a boolean "<key>_set" is written.
 */
bool pd_codec_add_secret(cJSON *o, const char *key, const char *value, bool credentials);
