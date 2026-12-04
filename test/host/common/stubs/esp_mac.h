/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host stub of esp_mac.h. The fake MAC is 18:8b:0e:af:da:f0.
#pragma once
#include <stdint.h>
typedef enum { ESP_MAC_WIFI_STA = 0, ESP_MAC_WIFI_SOFTAP = 1 } esp_mac_type_t;
int esp_read_mac(uint8_t *mac, esp_mac_type_t type);
