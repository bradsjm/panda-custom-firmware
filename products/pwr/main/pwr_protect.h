/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure protection logic: checks P1, P1b, P2, P5, P7, P8, elapsed-time timers, alerts, and the RAM
 * profile. Trip requests are data; this unit performs no I/O and holds no latch (the control logic does).
 * Owner: PWR logic. Contract: phase3-contract.md section 6 and products/pwr/API.md (protection).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "pwr_types.h"

/**
 * Largest elapsed time that one gap between two consecutive valid samples adds, in microseconds. A longer gap adds
 * the tolerance. The value equals the P2 delay, so up to four failed one-second meter polls in sequence add their
 * full time. The energy average still drops a longer gap.
 */
#define PWR_SAMPLE_TOLERANCE_US 5000000
/** P2 current ceiling in amperes. Not configurable. */
#define PWR_P2_CURRENT_A 8.1
/** P2 delay in microseconds. */
#define PWR_P2_DELAY_US 5000000
/** P5 current threshold in amperes with the relay off. */
#define PWR_P5_CURRENT_A 0.05
/** P5 delay in microseconds. */
#define PWR_P5_DELAY_US 3000000
/** Fixed P8 delay in microseconds. It is the age of the meter data, with the relay on, at which the meter_fail
 * alert appears and the P8 trip fires when meter_fail_off is set. Not configurable. */
#define PWR_P8_DELAY_US 30000000
/** Length of the profile average window in microseconds. */
#define PWR_AVG_WINDOW_US 60000000

/** Initializes protection with settings at now_us. The relay counts as off. */
void pwr_protect_init(pwr_protect_t *p, const pwr_protect_settings_t *settings, int64_t now_us);
/**
 * Feeds one completed meter sample. Only a valid sample with a timestamp strictly newer than the previous
 * counted one adds time or resets a timer. Fills *req with the trip of the winning check (P2, then P1, then
 * P1b) or req->trip = false. relay_on is the relay state at the sample.
 */
void pwr_protect_sample(pwr_protect_t *p, const pwr_sample_t *sample, bool relay_on, int64_t now_us,
                        pwr_trip_request_t *req);
/** Runs the wall-clock checks (P8 and the alerts) at now_us. Fills *req like pwr_protect_sample. */
void pwr_protect_tick(pwr_protect_t *p, bool relay_on, int64_t now_us, pwr_trip_request_t *req);
/** Applies new settings. A changed check resets its timer and its duration profile. */
void pwr_protect_reconfigure(pwr_protect_t *p, const pwr_protect_settings_t *settings, int64_t now_us);
/** Records a relay edge: resets the timers, clears the welded alert and, when off, the P8 alert. */
void pwr_protect_relay_edge(pwr_protect_t *p, bool relay_on, int64_t now_us);
/** Clears the RAM profile only. Safety timers stay. */
void pwr_protect_profile_reset(pwr_protect_t *p);
/** Fills *req with the P7 emergency trip. */
void pwr_protect_emergency(const pwr_protect_t *p, int64_t now_us, pwr_trip_request_t *req);
/** Returns the active PWR_ALERT_* bits as of now_us. */
uint32_t pwr_protect_alerts(const pwr_protect_t *p, int64_t now_us);
/** Latches one PWR_ALERT_* bit until reboot, so a one-shot fault stays visible. */
void pwr_protect_alert_latch(pwr_protect_t *p, uint32_t bit, int64_t now_us);
/** Reads the profile as of now_us. Entries older than one minute no longer count. */
void pwr_protect_profile(const pwr_protect_t *p, int64_t now_us, pwr_profile_t *out);
