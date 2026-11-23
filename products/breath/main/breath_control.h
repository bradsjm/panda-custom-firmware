/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Breath output owner: one task, one request queue of depth four, six completion slots with generations, a
 * 20 ms sample period, and the task-watchdog subscription. It is the only normal caller of the pure state machine
 * and of breath_outputs_apply(). No lock is held across a driver call, an ADC read, logging, or pd_state_touch().
 * Owner: Breath product. Contract: contract.md sections 6.1, 6.4, 6.5, 6.6, and 10 slice 3.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#include "pd.h"

#include "breath_change.h"
#include "breath_types.h"
#include "breath_history.h"
#include "breath_persist.h"

/**
 * Starts the input adapter, then creates the owner task and waits up to one second for its first pass. A failed
 * input start is logged and heater admission stays refused.
 */
esp_err_t breath_control_start(void);
/** Copies one coherent report snapshot. It performs no ADC conversion, flash read, output write, or wait for a test. */
/** Copies the applied native snapshot (read-only route and HA adapters). */
void breath_control_snapshot(breath_snapshot_t *out);
/**
 * Copies the applied snapshot, the printer snapshot, and the relay status of the same owner pass in one lock hold, so
 * a document never mixes values of two passes. A missing lock zeroes every output.
 */
void breath_control_capture(breath_snapshot_t *snapshot, pd_printer_snapshot_t *printer, pd_relay_status_t *relay);
/** Copies one graph page newer than after. Returns the number of points copied. */
uint32_t breath_control_history_page(uint32_t after, uint32_t limit, breath_history_page_t *page);
/** Copies the RAM fault list of this boot. Returns false only when the owner view is unavailable. */
bool breath_control_faults(breath_faults_record_t *out);
/**
 * Submits one request and waits at most 150 ms for admission or execution. A 400, 409, or 503 changes no output.
 */
breath_result_t breath_control_request(const breath_request_t *request);
/**
 * Applies one validated change from any protocol as one all-or-nothing request. The combination is validated, then
 * the settings patch is validated on a copy, then the owner applies the settings and every runtime action on a
 * scratch state before it commits either. A refusal changes nothing and fills err. persist true writes the settings
 * record to flash after the owner commits. Returns 200 completed, the owner result, or 409 during OTA.
 */
breath_result_t breath_control_change(const breath_change_t *change, bool persist, char *err, size_t err_len);
/**
 * Applies an OTA admission change. On start it bumps the kill generation, drives the heater and the LEDs low, and
 * waits up to 200 ms for the owner; a missing acknowledgement still leaves the outputs off. A stopped upload
 * reopens non-heater admission and restores no test.
 */
void breath_control_ota(bool active);
/** Returns true while the owner runs. */
bool breath_control_ready(void);
/** Returns the fixed plain-language text of a result. Success results return an empty string. */
const char *breath_result_text(breath_result_t result);
