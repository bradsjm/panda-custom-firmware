/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host stub of esp_wifi.h: the station address read is the only Wi-Fi call of the adapter.
#pragma once
#include <stdint.h>

#include "esp_err.h"

typedef int wifi_interface_t;
#define WIFI_IF_STA 0

esp_err_t esp_wifi_get_mac(wifi_interface_t ifx, uint8_t mac[6]);
