/**
 * Pure check of the first bytes of an uploaded app image, so host tests can build it without ESP-IDF.
 * Owner: web. Used by POST /ota in pd_web.c.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** Bytes of an app image needed to read its project name (image header, first segment header, app description up to project_name end). */
#define PD_OTA_HEAD_LEN 112
/**
 * Checks that the first bytes of an uploaded app image belong to the given ESP-IDF project or to the stock project.
 * Returns true on a match. On false, err holds a plain-language reason.
 */
bool pd_ota_check_head(const uint8_t *head, size_t len, const char *project, const char *stock_project,
                       char *err, size_t err_len);
