/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host stub of esp_app_desc.h: the running image description that the compiled pd_ha.c reads.
#pragma once

/** Description of the running application image. */
typedef struct {
    char version[32];      /**< Version. */
    char project_name[32]; /**< Project name. */
    char time[16];         /**< Build time. */
    char date[16];         /**< Build date. */
    char idf_ver[32];      /**< IDF version. */
} esp_app_desc_t;

const esp_app_desc_t *esp_app_get_description(void);
