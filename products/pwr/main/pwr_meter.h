/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * HLW8110 meter driver for the owner task. One transaction per step call, so the owner can check its queue and the
 * protection between two UART transactions. The step machine runs the init sequence (reset, write enable, channel A,
 * the stock register writes, write protect, readback of each write, the four factory coefficients) and then one poll
 * cycle per second (registers 0x23, 0x24, 0x26, 0x28, 0x2C, and the stock status word 0x42). A failed init keeps the
 * meter invalid and retries with a bounded backoff. Frame layouts that are not confirmed are listed in
 * pwr_meter_logic.h.
 * Owner: PWR integration. Contract: phase3-contract.md section 6. Called only from the owner task.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#include "pwr_meter_logic.h"
#include "pwr_types.h"

/** Phase of the meter step machine. */
typedef enum {
    PWR_METER_PHASE_IDLE = 0, /**< Not initialized: waits for the retry time. */
    PWR_METER_PHASE_INIT,     /**< Running the init sequence. */
    PWR_METER_PHASE_POLL      /**< Polling. */
} pwr_meter_phase_t;

/** All meter state. One instance lives in the owner. */
typedef struct {
    pwr_meter_init_t init;      /**< Retry state of the init. */
    pwr_coefficients_t coef;    /**< Factory coefficients, valid after a verified init. */
    pwr_meter_view_t view;      /**< Per-field values and timestamps. */
    pwr_energy_t energy;        /**< Energy accumulator. Running (free-running 24-bit) unless HFConst differs from the assumed value. */
    pwr_meter_phase_t phase;    /**< Step machine phase. */
    uint8_t step;               /**< Step inside the init sequence or the poll cycle. */
    int64_t next_us;            /**< Earliest time of the next transaction. */
    int64_t cycle_start_us;     /**< Start time of the current poll cycle. */
    uint8_t cycle_reads;        /**< Successful field reads in the current poll cycle. */
    uint8_t dead_cycles;        /**< Consecutive poll cycles without any successful read. */
    uint32_t fail_log;          /**< Counter that throttles the failure log. */
    bool open;                  /**< True after the UART driver was installed. */
    uint16_t touch_word;        /**< Last successful stock 0x42 word, already byte-swapped; zero until one arrives. */
    bool touch_word_have;       /**< A 0x42 read succeeded at least once. */
    float touch_values[5];      /**< Last completed stock-facing telemetry: V, A, W, live kWh, Hz. */
    bool touch_values_have;     /**< One poll cycle completed since boot. */
} pwr_meter_t;

/** Installs the UART driver and clears the meter state. The chip is not touched. */
esp_err_t pwr_meter_open(pwr_meter_t *m);
/** Returns true while the step machine has more transactions to run without waiting for a timer. */
bool pwr_meter_busy(const pwr_meter_t *m);
/**
 * Runs at most one UART transaction when its time has come. Returns true and fills *sample when a poll cycle ended with
 * fresh current and power, which protection must consume. Stores the energy counter and per-field values itself.
 */
bool pwr_meter_step(pwr_meter_t *m, int64_t now_us, pwr_sample_t *sample);
/** Copies the last completed one-second Touch meter snapshot and status word. Owner-only; it performs no UART work. */
void pwr_meter_touch_snapshot(const pwr_meter_t *m, uint16_t *word, float values[5]);
/**
 * Clears the published stock-facing energy value at once, so the next status request reads zero. The next completed
 * poll cycle publishes the live total again. Owner-only; it performs no UART work.
 */
void pwr_meter_touch_energy_clear(pwr_meter_t *m);
