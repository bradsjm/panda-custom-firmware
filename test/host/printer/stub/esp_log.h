/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host test stub of esp_log.h. Logs go to stderr when PS_TEST_VERBOSE is set. */
#pragma once
#include <stdio.h>
#include <stdlib.h>
#define PD_STUB_LOG(l, t, f, ...) do { if (getenv("PS_TEST_VERBOSE")) fprintf(stderr, l " %s: " f "\n", t, ##__VA_ARGS__); } while (0)
#define ESP_LOGE(t, f, ...) PD_STUB_LOG("E", t, f, ##__VA_ARGS__)
#define ESP_LOGW(t, f, ...) PD_STUB_LOG("W", t, f, ##__VA_ARGS__)
#define ESP_LOGI(t, f, ...) PD_STUB_LOG("I", t, f, ##__VA_ARGS__)
#define ESP_LOGD(t, f, ...) PD_STUB_LOG("D", t, f, ##__VA_ARGS__)
