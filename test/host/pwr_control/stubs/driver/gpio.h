/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* GPIO stubs for the owner host build: the level array is the bus, and every write is recorded so a test can assert
 * the order of an output write and a record write. */
#pragma once

#include "esp_err.h"

/** Records one output write into the stub event log. */
esp_err_t gpio_set_level(int pin, int level);
/** Reads the simulated pin level. */
int gpio_get_level(int pin);
