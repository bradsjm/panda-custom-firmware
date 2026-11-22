/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host stub of esp_log.h. The log lines are type-checked, then discarded. */
#pragma once

/** Formats and discards one log line. */
void host_log(const char *tag, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

#define ESP_LOGE(tag, fmt, ...) host_log(tag, fmt, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) host_log(tag, fmt, ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) host_log(tag, fmt, ##__VA_ARGS__)
#define ESP_LOGD(tag, fmt, ...) host_log(tag, fmt, ##__VA_ARGS__)
