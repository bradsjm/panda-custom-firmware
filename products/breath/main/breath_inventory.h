/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Breath read-only inventory: bootloader header, security flags, OTA slots, otadata, the partition-table
 * sector, and the stock app_nvs keys. It opens app_nvs read-only and never writes, erases, or commits it.
 * Owner: Breath product. Contract: contract.md sections 7.1 and 8.
 */
#pragma once

#include "esp_err.h"

#include "breath_types.h"

/**
 * Reads the inventory once. A failed section is recorded in its error field and in the errors array; the call
 * still returns ESP_OK so the probe report can show what failed. It performs no write and allocates nothing.
 */
esp_err_t breath_inventory_read(breath_inventory_t *out);
