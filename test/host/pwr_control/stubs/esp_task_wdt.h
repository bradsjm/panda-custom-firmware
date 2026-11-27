/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Task watchdog stubs for the owner host build: the watchdog belongs to the device scheduler. */
#pragma once
#include "esp_err.h"

esp_err_t esp_task_wdt_add(void *task);
esp_err_t esp_task_wdt_reset(void);
