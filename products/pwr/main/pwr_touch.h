/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Touch ESP-NOW adapter: ESP-NOW registration, the fixed vendor keys, the peer table, receive and transmit
 * metadata copying, the versioned peer record (NVS namespace psfw, key touch_peer), the immutable status-reply
 * queue, serialized sends with completion-driven retries, and the application of the effects of the pure link
 * logic in pwr_touch_logic.h. It creates no task and no lock. The power owner calls every function below except the
 * two callbacks, which only copy metadata into the owner queue.
 * Threading: the owner task only, plus the ESP-NOW callbacks (Wi-Fi task), which use atomics and the single send
 * slot. No lock is held across a module call.
 * Owner: PWR integration.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#include "pwr_touch_logic.h"
#include "pwr_types.h"

/** Owner-side effects of one adapter call. The owner applies them after the call. */
typedef struct {
    bool has_action;             /**< action holds a decoded Touch command. */
    pwr_touch_action_t action;   /**< Decoded owner action, copied by value. */
    bool poll_status;            /**< RX poll: the owner must build and queue a status reply. */
    int handler_result;          /**< Stock handler result, valid when handler_result_valid. */
    bool handler_result_valid;   /**< handler_result holds the decoded handler result. */
    bool publish;                /**< Mark the state dirty. */
    pwr_touch_diag_t diag;       /**< Diagnostic of the latest message, PWR_TOUCH_REASON_NONE when none. */
} pwr_touch_owner_fx_t;

/** Result of a bind or unbind request. */
typedef enum {
    PWR_TOUCH_CMD_OK = 0,        /**< The request is in effect: binding is open, or the Touch is unbound and durable. */
    PWR_TOUCH_CMD_UNAVAILABLE,   /**< The adapter does not run, or the transport failed, or an install is in flight. */
    PWR_TOUCH_CMD_ERASE_PENDING  /**< Runtime unbound, but the record removal is pending. */
} pwr_touch_cmd_result_t;

/**
 * Starts the adapter: reads the stored peer record, initializes the link logic with the station address, and runs the
 * boot effects. It always initializes ESP-NOW and installs the plaintext broadcast peer, also without a stored peer:
 * the stock connect path needs those receive resources. prefer_touch is retained from the settings but no longer
 * selects the link channel. Returns ESP_OK, or the error that kept the radio from starting.
 */
esp_err_t pwr_touch_start(bool prefer_touch);
/** Returns true after a successful pwr_touch_start(): the radio runs and the owner may drain received messages. */
bool pwr_touch_running(void);
/**
 * Captures and queues one immutable cmd-1 status reply. The 67 frame bytes are built now, so a later owner state
 * change cannot alter a queued reply. status->station_ip is the live 16-byte field: when its first byte is nonzero it
 * replaces the ESP-NOW builder's stale-IP cache; when it is zero the cache keeps its previous contents. The reply is
 * queued only in state 5 when the link is alive or the station is associated. Returns 0 when it was queued, -1 when
 * the gate is closed or the ten-slot queue is full.
 */
int pwr_touch_queue_status(const pwr_touch_status_t *status, int64_t now_us);
/** Completes raw-record application before the link state can emit S3. A refusal keeps state 4 running. */
void pwr_touch_record_applied(bool accepted, int64_t now_us, pwr_touch_owner_fx_t *out);
/** True after command tables initialized, independent of radio success. */
bool pwr_touch_commands_ready(void);
/** Handles one received message: runs the logic, applies its effects, and returns the owner effects. */
void pwr_touch_handle_rx(const pwr_touch_rx_t *rx, int64_t now_us, pwr_touch_owner_fx_t *out);
/**
 * Handles one raw AA frame that POST /cmd delivered: applies the HTTP dispatch table and the shared command mapping,
 * counts a valid frame as an HTTP contact, and returns the owner effects. It never changes the link state, the
 * ESP-NOW presence time, or the peer table, and it sends no ESP-NOW message. It works with or without a bound peer,
 * and also when the ESP-NOW radio did not start, as long as the logic state exists. len is the number of initialized
 * bytes behind frame; the stock parser receives (uint8_t)len as the logical frame length.
 */
void pwr_touch_handle_http_frame(const uint8_t *frame, size_t len, int64_t arrival_us, int64_t now_us,
                                 pwr_touch_owner_fx_t *out);
/**
 * Handles one /cmd or /get_power request as an HTTP contact. It records the presence time only when client_mac is
 * the bound peer address (any other client is not the Touch), and returns the owner effects.
 * It changes no link state and no peer, and it sends nothing. It works when the ESP-NOW radio did not start, as long
 * as the logic state exists. arrival_us is the request arrival time.
 */
void pwr_touch_handle_http_contact(const uint8_t client_mac[6], int64_t arrival_us, int64_t now_us,
                                   pwr_touch_owner_fx_t *out);
/**
 * Polls the network manager and runs the due timers. Adds the owner effects to *out, which the caller cleared. Bounded work.
 * When the ESP-NOW start failed, it runs only the HTTP presence timer.
 */
void pwr_touch_step(int64_t now_us, pwr_touch_owner_fx_t *out);
/** Opens the bind window. Returns OK when binding is open after the call, including an already open window. */
pwr_touch_cmd_result_t pwr_touch_bind_start(int64_t now_us, pwr_touch_owner_fx_t *out);
/** Unbinds. Returns OK when the record is gone, ERASE_PENDING when only the runtime state is unbound. */
pwr_touch_cmd_result_t pwr_touch_unbind(int64_t now_us, pwr_touch_owner_fx_t *out);
/** Reports a changed link priority to the link logic. */
void pwr_touch_preference(bool prefer_touch, int64_t now_us, pwr_touch_owner_fx_t *out);
/** Returns the earliest time the adapter needs a step, or INT64_MAX when none. While binding it is at most 50 ms after now_us, to poll the network manager. */
int64_t pwr_touch_deadline(int64_t now_us);
/**
 * Copies the link state for publication. A stopped adapter reports disabled with a durable record state, and still
 * reports the HTTP presence fields when the link logic was initialized.
 */
void pwr_touch_snapshot(pwr_touch_snapshot_t *out, int64_t now_us);
/** Writes the throttled serial diagnostic and the throttled event-log notice of one message diagnostic. */
void pwr_touch_log_diag(const pwr_touch_diag_t *diag, int64_t now_us);
