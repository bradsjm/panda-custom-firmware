/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure check of the first bytes of an uploaded app image against the project name of this device and the stock project.
 * Owner: web. Contract: pd_ota_check.h. Offsets follow the ESP-IDF app image layout.
 */
#include <stdio.h>
#include <string.h>

#include "pd_ota_check.h"

/** Magic byte at offset 0 of every ESP-IDF image. */
#define IMAGE_MAGIC 0xE9
/** Offset of the app description magic word: 24 byte image header plus 8 byte segment header. */
#define DESC_MAGIC_OFFSET 32
/** App description magic word, ESP_APP_DESC_MAGIC_WORD. */
#define DESC_MAGIC 0xABCD5432u
/** Offset of project_name[32] in the app description. */
#define PROJECT_OFFSET 80
/** Size of project_name in the app description. */
#define PROJECT_LEN 32

/** Offset of the chip id (16 bit) in the image header. */
#define CHIP_ID_OFFSET 12
/** Offset of min_chip_rev_full (16 bit) in the image header. */
#define MIN_REV_OFFSET 15
/** Offset of max_chip_rev_full (16 bit) in the image header. */
#define MAX_REV_OFFSET 17

/** Returns true when name (a field of PROJECT_LEN bytes at most) equals the NUL-terminated candidate. */
static bool name_equals(const char *name, const char *candidate)
{
    return candidate != NULL && strncmp(name, candidate, PROJECT_LEN) == 0;
}

/** Reads a little-endian 16 bit value from the image header. */
static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | (uint16_t)p[1] << 8);
}

bool pd_ota_is_stock(const char *project, const char *stock_project, const char *stock_project_alt)
{
    return project != NULL && (name_equals(project, stock_project) || name_equals(project, stock_project_alt));
}

/**
 * Checks the chip id and the revision range of the image header against the required chip. Returns true when they
 * match. On false, err holds the reason.
 */
static bool check_chip(const uint8_t *head, const pd_ota_chip_t *chip, char *err, size_t err_len)
{
    /* Image header fields. */
    uint16_t image_chip = le16(head + CHIP_ID_OFFSET);
    uint16_t min_rev = le16(head + MIN_REV_OFFSET);
    uint16_t max_rev = le16(head + MAX_REV_OFFSET);

    if (image_chip != chip->chip_id) {
        snprintf(err, err_len, "image is for chip 0x%04x, this device is chip 0x%04x", (unsigned)image_chip,
                 (unsigned)chip->chip_id);
        return false;
    }
    if (chip->revision < min_rev) {
        snprintf(err, err_len, "image needs chip revision v%u.%u or newer, this chip is v%u.%u",
                 (unsigned)(min_rev / 100), (unsigned)(min_rev % 100), (unsigned)(chip->revision / 100),
                 (unsigned)(chip->revision % 100));
        return false;
    }
    /* The maximum revision is set unless it is 0 or 0xFFFF, as the ESP-IDF bootloader reads it. */
    if (max_rev != 0 && max_rev != 0xFFFFu && chip->revision > max_rev) {
        snprintf(err, err_len, "image supports chip revision up to v%u.%u, this chip is v%u.%u",
                 (unsigned)(max_rev / 100), (unsigned)(max_rev % 100), (unsigned)(chip->revision / 100),
                 (unsigned)(chip->revision % 100));
        return false;
    }
    return true;
}

bool pd_ota_check_head_ex(const uint8_t *head, size_t len, const char *project, const char *stock_project,
                          const char *stock_project_alt, const pd_ota_chip_t *chip, char *err, size_t err_len)
{
    /* Little-endian app description magic word read from the image. */
    uint32_t magic;
    /* Project name of the image, NUL-terminated. */
    char name[PROJECT_LEN + 1];

    if (len < PD_OTA_HEAD_LEN || head[0] != IMAGE_MAGIC) {
        snprintf(err, err_len, "not an application image");
        return false;
    }
    magic = (uint32_t)head[DESC_MAGIC_OFFSET] | (uint32_t)head[DESC_MAGIC_OFFSET + 1] << 8 |
            (uint32_t)head[DESC_MAGIC_OFFSET + 2] << 16 | (uint32_t)head[DESC_MAGIC_OFFSET + 3] << 24;
    if (magic != DESC_MAGIC) {
        snprintf(err, err_len, "not an application image");
        return false;
    }
    if (chip != NULL && chip->chip_id != PD_OTA_CHIP_ANY && !check_chip(head, chip, err, err_len)) {
        return false;
    }
    memcpy(name, head + PROJECT_OFFSET, PROJECT_LEN);
    name[PROJECT_LEN] = '\0';
    if (strncmp(name, project, PROJECT_LEN) != 0 && !pd_ota_is_stock(name, stock_project, stock_project_alt)) {
        if (stock_project_alt != NULL) {
            snprintf(err, err_len, "image is for \"%.32s\", this device takes \"%s\", \"%s\" or \"%s\"", name,
                     project, stock_project, stock_project_alt);
        } else {
            snprintf(err, err_len, "image is for \"%.32s\", this device takes \"%s\" or \"%s\"", name, project,
                     stock_project);
        }
        return false;
    }
    return true;
}

bool pd_ota_check_head(const uint8_t *head, size_t len, const char *project, const char *stock_project,
                       char *err, size_t err_len)
{
    return pd_ota_check_head_ex(head, len, project, stock_project, NULL, NULL, err, err_len);
}
