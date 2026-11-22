/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * PWR owner: the one task that owns GPIO7 and GPIO18 after app_main set them off. It runs the command queue with
 * deadlines, the countdown, the protection checks, the meter poll, the record persistence, and the OTA gate. Other tasks
 * reach it only through the functions below, which use the pure units in pwr_control_logic.h. The owner never waits
 * for MQTT or the network before it writes flash.
 * Owner: PWR integration. Contract: phase3-contract.md sections 3, 5, 6, and 10.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "esp_err.h"

#include "pwr_control_logic.h"
#include "pwr_history.h"
#include "pwr_touch_logic.h"
#include "pwr_types.h"

/**
 * Starts the owner at the early startup stage: creates its resources and task, reads the three records, initializes
 * the meter driver, applies the boot policy, and waits for the owner to acknowledge. Returns ESP_OK when the owner
 * runs. On a failure it returns an error, both outputs stay off, and every command gets 503.
 */
esp_err_t pwr_control_start(void);
/** Returns true while the owner runs and accepts commands. False in safe mode and after a failed start. */
bool pwr_control_ready(void);
/** Copies the newest coherent power snapshot. Returns an all-zero snapshot (ready false) while the owner does not run. */
void pwr_control_snapshot(pwr_snapshot_t *out);
/**
 * Copies the power history ring, oldest first, and returns the number of entries written. Each entry is deciwatts or
 * PWR_HISTORY_NULL. The HTTP handler calls it. Returns 0 in safe mode and before the owner started.
 */
size_t pwr_control_history(uint16_t *out, size_t max);
/**
 * Submits one command and waits at most 500 ms for its result (HTTP and Home Assistant callers). Returns 200 done,
 * 202 pending (started, not complete), or 400, 409, 503 for a refusal. Nothing changed after a 503 busy or expired result.
 */
pwr_result_t pwr_control_command(pwr_cmd_kind_t kind, pwr_cmd_source_t source, bool on, uint32_t seconds);
/** Submits one command without a waiter (button and Touch producers). Returns 202 when admitted, else the refusal. */
pwr_result_t pwr_control_command_async(pwr_cmd_kind_t kind, pwr_cmd_source_t source, bool on, uint32_t seconds);
/**
 * Requests the emergency off (P7). It sets an atomic flag, so it never waits for a queue slot, and then waits at most
 * 500 ms until the owner latched the trip. Returns 200 when latched, 202 when the owner did not finish in time.
 */
pwr_result_t pwr_control_emergency(pwr_cmd_source_t source);
/** Tells the owner that power or Touch settings changed. Sets a flag and wakes the owner, so it never blocks and never loses a change. */
void pwr_control_settings_changed(void);
/** Wakes the owner from an interrupt handler (the button edge). It never blocks. */
void pwr_control_wake_from_isr(void);
/** Runs the OTA gate handshake. See pd_ext_ota() in pd_ext.h. */
void pwr_control_ota(bool active);
/**
 * Copies one received Touch message into the owner queue. Called by the ESP-NOW receive callback: it never blocks,
 * never allocates, and never touches settings or outputs. Returns ESP_OK, ESP_ERR_NO_MEM when the queue is full (the
 * new message is dropped and counted), or ESP_ERR_INVALID_STATE when the queue does not exist.
 */
esp_err_t pwr_control_touch_rx(const pwr_touch_rx_t *rx);
/** Counts one message that the receive callback dropped before the copy (null metadata or a bad length). */
void pwr_control_touch_rx_drop(void);
/** Creates the Touch receive queue once. Returns ESP_OK when it exists. Called by the adapter before ESP-NOW starts. */
esp_err_t pwr_control_touch_rx_open(void);
/**
 * Queues one raw AA frame from POST /cmd for the owner, which runs it through the Touch command path. Checks the length
 * and the frame (head, tail, CRC, payload, and a command number up to 8). It does not require the ESP-NOW adapter, so
 * the HTTP path works when the adapter did not start. Never blocks. Returns true when the frame was accepted into the
 * queue (a poll is queued too, because it is an HTTP contact, and has no action), false for a malformed frame, a full
 * queue, or an owner that does not run. Later refusals, such as auto power-off off, show only in the event log.
 */
bool pwr_control_touch_http_frame(const uint8_t *frame, size_t len);
/**
 * Reports one GET /get_power request as an HTTP contact. Sets an atomic flag that the owner reads in its Touch service,
 * so it uses no queue slot and never blocks. It counts as presence for the pause and for power.touch.reachable, and it
 * works also when the ESP-NOW adapter did not start.
 */
void pwr_control_touch_http_seen(void);
/** Tells the owner that the network started. Sets a flag and wakes the owner, which starts the Touch adapter. */
void pwr_control_touch_network_ready(void);
/** Returns the plain-language error text of a refused or failed result. The text is empty for 200 and 202. */
const char *pwr_result_text(pwr_result_t result);

/** Appends the "power" object of one snapshot to root. Used for /api/state, the WebSocket, and the Home Assistant state. Returns false on allocation failure. */
bool pwr_state_add_json(cJSON *root, const pwr_snapshot_t *snapshot);
