/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host stub of esp_log.h: log calls are discarded, so a test run has no serial noise.
#pragma once

#define ESP_LOGE(tag, fmt, ...) ((void)(tag), (void)(fmt))
#define ESP_LOGW(tag, fmt, ...) ((void)(tag), (void)(fmt))
#define ESP_LOGI(tag, fmt, ...) ((void)(tag), (void)(fmt))
#define ESP_LOGD(tag, fmt, ...) ((void)(tag), (void)(fmt))
