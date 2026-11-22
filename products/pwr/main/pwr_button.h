/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * User button of the PWR: GPIO10, input with the internal pull-up, active low (decoded from the stock image, gap G12; the
 * pressed level is not yet measured on a device). The owner task polls it, so the button creates no task. GPIO6 is not used:
 * it is probably the mains zero-cross or feedback input of the stock firmware. Owner: PWR integration.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/** Configures GPIO10 and reads the level once, so that a press held at boot is ignored until its release. Owner task only. */
void pwr_button_start(void);
/** Samples the button and runs the action of a finished press. Owner task only. */
void pwr_button_service(int64_t now_us);
/** True while a press is in progress, so the owner should wake quickly to sample. */
bool pwr_button_busy(void);
