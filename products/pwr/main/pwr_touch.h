/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Touch ESP-NOW adapter: ESP-NOW registration, the fixed vendor keys, the peer table, receive and transmit
 * metadata copying, the versioned peer record (NVS namespace psfw, key touch_peer), and the application of the
 * effects of the pure link logic in pwr_touch_logic.h. It creates no task and no lock. The power owner calls every
 * function below except the two callbacks, which only copy metadata into the owner queue.
 * Threading: the owner task only, plus the ESP-NOW callbacks (Wi-Fi task), which use no state except two atomics.
 * pwr_touch_limits() is the one getter that any task may call.
 * Owner: PWR integration. Contract: /tmp/pwr-spikes/phase4-contract.md section 3.2.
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
    pwr_touch_action_t action;   /**< Decoded owner action. The owner clears the credentials after use. */
    bool pause_update;           /**< Apply touch_lost to the countdown pause reasons. */
    bool touch_lost;             /**< New value of PWR_PAUSE_TOUCH_LOST. */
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
 * boot effects. Allocates no ESP-NOW resource without a stored peer. Call once from the owner after NETWORK_READY.
 * prefer_touch is the link priority. Returns ESP_OK, or the error that kept the adapter from starting.
 */
esp_err_t pwr_touch_start(bool prefer_touch);
/** Returns true after a successful pwr_touch_start(). */
bool pwr_touch_running(void);
/**
 * Sets the data of the status reply: the current owner snapshot and settings, and the station address text. The
 * pointers must stay valid until the next call. The owner calls it before every receive handler.
 */
void pwr_touch_status_source(const pwr_snapshot_t *power, const pwr_settings_t *settings, const char *station_ip);
/** Handles one received message: runs the logic, sends replies, and returns the owner effects. */
void pwr_touch_handle_rx(const pwr_touch_rx_t *rx, int64_t now_us, pwr_touch_owner_fx_t *out);
/**
 * Handles one raw AA frame that POST /cmd delivered: runs the shared command mapping, counts a valid frame as an HTTP
 * contact, and returns the owner effects. It never changes the link state, the ESP-NOW presence time, or the peer
 * table, and it sends no ESP-NOW message. It works with or without a bound peer, and also when the ESP-NOW adapter
 * did not start, as long as the logic state exists. arrival_us is the HTTP arrival time (the action deadline base).
 */
void pwr_touch_handle_http_frame(const uint8_t *frame, size_t len, int64_t arrival_us, int64_t now_us,
                                 pwr_touch_owner_fx_t *out);
/**
 * Handles one GET /get_power request as an HTTP contact: records the presence time, re-evaluates the pause, and
 * returns the owner effects. It changes no link state and no peer, and it sends nothing. It works when the ESP-NOW
 * adapter did not start, as long as the logic state exists. arrival_us is the request arrival time.
 */
void pwr_touch_handle_http_contact(int64_t arrival_us, int64_t now_us, pwr_touch_owner_fx_t *out);
/** Copies the RAM-only cmd 3 values (degrees C x 2 plus the switch bit) that the status frame echoes. Safe from any task; both are 0 after boot. */
void pwr_touch_limits(uint8_t *bed_raw, uint8_t *nozzle_raw);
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
