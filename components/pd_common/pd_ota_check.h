/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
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
/** Chip id value of pd_ota_chip_t that turns the chip and revision checks off. */
#define PD_OTA_CHIP_ANY 0xFFFFu

/** Chip that an uploaded image must target: the chip id of the image header and the running chip revision. */
typedef struct {
    uint16_t chip_id;  /**< Required image chip id (ESP_CHIP_ID_*), or PD_OTA_CHIP_ANY for no chip and revision check. */
    uint16_t revision; /**< Revision of the running chip in major * 100 + minor, for example 102 for v1.2. */
} pd_ota_chip_t;

/**
 * Returns true when project equals the stock project or the optional second stock project. A NULL name never
 * matches. The comparison reads at most 32 characters, the size of the image project name field.
 */
bool pd_ota_is_stock(const char *project, const char *stock_project, const char *stock_project_alt);
/**
 * Checks that the first bytes of an uploaded app image belong to the given ESP-IDF project, to the stock project,
 * or to the optional second stock project (NULL for none), and that the image header names the required chip.
 * The chip id must equal chip->chip_id, the revision must be at least min_chip_rev_full, and it must not exceed
 * max_chip_rev_full when that field is set. A NULL chip or PD_OTA_CHIP_ANY skips these header checks.
 * Returns true on a match. On false, err holds a plain-language reason.
 */
bool pd_ota_check_head_ex(const uint8_t *head, size_t len, const char *project, const char *stock_project,
                          const char *stock_project_alt, const pd_ota_chip_t *chip, char *err, size_t err_len);
/**
 * Checks that the first bytes of an uploaded app image belong to the given ESP-IDF project or to the stock project.
 * It does not check the chip. Returns true on a match. On false, err holds a plain-language reason.
 */
bool pd_ota_check_head(const uint8_t *head, size_t len, const char *project, const char *stock_project,
                       char *err, size_t err_len);
