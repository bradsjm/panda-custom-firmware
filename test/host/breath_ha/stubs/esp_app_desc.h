/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host stub of esp_app_desc.h with the fields that the discovery document reads. */
#pragma once

/** Application descriptor. */
typedef struct {
    char version[32]; /**< Application version. */
    char project_name[32]; /**< Project name. */
} esp_app_desc_t;

/** Returns the fixed application descriptor. */
const esp_app_desc_t *esp_app_get_description(void);
