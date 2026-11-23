/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure meter logic: HLW8110 frame codec, register conversion, per-field freshness, and the energy
 * accumulator with explicit counter modes. No UART, no timing source: callers pass monotonic microseconds.
 * Owner: PWR logic. Contract: phase3-contract.md section 6; stock formulas in docs/hardware-pwr.md#power-metering.
 *
 * Frame facts. Confirmed by the stock decode (docs/hardware-pwr.md#power-metering, 1.0.0.1) and by the vendor datasheet
 * (hiliwi HLW8110/HLW8112, EN REV 1.00 section 12.2 and CN REV 2.0 section 11.2; research in the phase 5 meter
 * report): UART 9600 8E1; a write frame is 0xA5, the register address with bit 7 set, the data bytes most
 * significant byte first, and a checksum that is the inverted byte sum with 0xA5 included; a read request is 0xA5
 * and the register address; the reply is the data bytes (most significant first) and the checksum, with no echo
 * of 0xA5 or the address, and the checksum covers 0xA5, the address, and the data; the special commands are
 * 0xA5 0xEA <byte> <checksum> with 0xE5 (write enable), 0xDC (write protect), 0x5A (channel A), 0x96 (reset).
 * The datasheet examples (write 0x1234 to 0x02 = A5 82 12 34 92; read 0x02 = 0x1000 replies 10 00 48) are
 * golden vectors in the host test. No bench run has confirmed them on the real part.
 *
 * Coefficient checksum (register 0x6F, gap G14) is not used. The vendor text disagrees with itself: the CN formula masks
 * 8 bits and lists RmsUC twice and no PowerPBC, the EN formula takes the low two bytes. The four coefficients are checked
 * for zero only, and the stock writes (including the SYSCON reset default and the IE value that reaches no pin) are kept
 * for parity with the stock firmware.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pwr_types.h"

/** Frame header byte of every request. */
#define PWR_HLW_HEADER 0xA5
/** Special command bytes of the stock driver (confirmed). */
#define PWR_HLW_CMD_WRITE_ENABLE 0xE5
/** Special command byte that disables register writes (confirmed). */
#define PWR_HLW_CMD_WRITE_PROTECT 0xDC
/** Special command byte that selects current channel A (confirmed). */
#define PWR_HLW_CMD_CHANNEL_A 0x5A
/** Special command byte that resets the chip (confirmed). */
#define PWR_HLW_CMD_RESET 0x96
/** Longest write frame: header, register, 4 data bytes, checksum. */
#define PWR_HLW_WRITE_MAX 7
/** Longest reply: 4 data bytes and the checksum. */
#define PWR_HLW_REPLY_MAX 5
/** Age at which a measurement field expires, in microseconds. */
#define PWR_METER_FRESH_US 3000000

/** Encodes a read request for reg into out[2]. Returns 2. */
size_t pwr_hlw_encode_read(uint8_t reg, uint8_t out[2]);
/** Encodes a write of 1..4 data bytes into out, which holds at least len + 3 bytes. Returns the frame length, or 0 for a bad length. */
size_t pwr_hlw_encode_write(uint8_t reg, const uint8_t *data, size_t len, uint8_t *out);
/**
 * Decodes the reply to a read of reg. The frame holds data_len data bytes and one checksum byte. Returns false
 * for a wrong length or a checksum mismatch, and leaves *value unchanged. data_len is 1..4.
 */
bool pwr_hlw_decode_reply(uint8_t reg, const uint8_t *frame, size_t frame_len, size_t data_len, uint32_t *value);

/** One register write of the stock init sequence. */
typedef struct {
    uint8_t reg;     /**< Register address. */
    uint16_t value;  /**< Two-byte value written, then read back. */
} pwr_hlw_init_reg_t;

/** Returns the stock init register table (SYSCON, EMUCON, EMUCON2, 0x1D, IE) and stores its length in *count. */
const pwr_hlw_init_reg_t *pwr_hlw_init_table(size_t *count);
/** Returns true when a readback value equals the written one. */
bool pwr_hlw_readback_ok(uint16_t written, uint32_t readback);
/** Returns true when all four factory coefficients are nonzero. */
bool pwr_coef_valid(const pwr_coefficients_t *c);

/** Retry state of the meter init. A failed init keeps the meter invalid and retries with a bounded backoff. */
typedef struct {
    bool ok;            /**< True after a complete, verified init. */
    uint32_t failures;  /**< Consecutive failed attempts. */
    int64_t retry_at_us; /**< Earliest time of the next attempt. */
} pwr_meter_init_t;

/** Longest delay between init attempts in microseconds. */
#define PWR_METER_RETRY_MAX_US 5000000

/** Clears the retry state: not initialized, attempt due at once. */
void pwr_meter_init_reset(pwr_meter_init_t *m);
/** Records a failed attempt (timeout, bad frame, readback mismatch, or zero coefficient) and schedules the retry: 1, 2, 4, then 5 s. */
void pwr_meter_init_failed(pwr_meter_init_t *m, int64_t now_us);
/** Records a verified init. */
void pwr_meter_init_succeeded(pwr_meter_init_t *m);
/** Returns true when the owner should attempt the init now. */
bool pwr_meter_init_due(const pwr_meter_init_t *m, int64_t now_us);

/** Converts a 24-bit RMS register to volts. In AC mode (DC_MODE 0, the stock EMUCON) a set bit 23 is a measured zero (CN REV 2.0 section 8.3.4). Returns false for a zero coefficient. */
bool pwr_conv_voltage(uint32_t raw24, uint16_t rms_uc, double *out);
/** Converts a 24-bit RMS register to amperes. In AC mode (DC_MODE 0, the stock EMUCON) a set bit 23 is a measured zero (CN REV 2.0 section 8.3.4). Returns false for a zero coefficient. */
bool pwr_conv_current(uint32_t raw24, uint16_t rms_iac, double *out);
/** Converts the signed power register to watts using the absolute value. Returns false for a zero coefficient. */
bool pwr_conv_power(int32_t raw, uint16_t power_pac, double *out);
/** Converts the frequency register to hertz. Returns false for a zero divisor. */
bool pwr_conv_frequency(uint32_t raw, double *out);
/** Decodes one full raw sample. Returns false and leaves *out unchanged when any coefficient or the divisor is zero. */
bool pwr_meter_decode(const pwr_raw_sample_t *raw, const pwr_coefficients_t *coef, pwr_sample_t *out);
/** Converts decoded 0x42 low-word bytes to the stock in-memory word. Uses only the low 16 bits before the swap. */
uint16_t pwr_meter_stock_word(uint32_t raw);

/** Fields of the freshness view. */
typedef enum {
    PWR_FIELD_FREQUENCY = 0, /**< Register 0x23. */
    PWR_FIELD_CURRENT,       /**< Register 0x24. */
    PWR_FIELD_VOLTAGE,       /**< Register 0x26. */
    PWR_FIELD_POWER,         /**< Register 0x2C. */
    PWR_FIELD_COUNT          /**< Number of fields. */
} pwr_field_t;

/** One measurement field with its own timestamp. */
typedef struct {
    bool have;        /**< True after a successful read. */
    double value;     /**< Latest good value. */
    int64_t ts_us;    /**< Completion time of the latest good value. */
    bool in_cycle;    /**< True when this poll cycle read the field successfully. */
} pwr_field_val_t;

/** Freshness view of the meter. */
typedef struct {
    pwr_field_val_t f[PWR_FIELD_COUNT]; /**< Per-field values. */
} pwr_meter_view_t;

/** Clears the view. */
void pwr_meter_view_init(pwr_meter_view_t *v);
/** Starts a poll cycle: no field counts as read in this cycle. */
void pwr_meter_view_begin_cycle(pwr_meter_view_t *v);
/** Stores one good field value with its completion time. */
void pwr_meter_view_store(pwr_meter_view_t *v, pwr_field_t field, double value, int64_t now_us);
/** Returns true and the value when the field is younger than PWR_METER_FRESH_US at now_us. A failed read stores nothing. */
bool pwr_meter_view_fresh(const pwr_meter_view_t *v, pwr_field_t field, int64_t now_us, double *value);
/** Returns true when current, voltage, power, and frequency are all fresh. */
bool pwr_meter_view_valid(const pwr_meter_view_t *v, int64_t now_us);
/** Returns true and the age of the oldest field when all four fields were ever read. */
bool pwr_meter_view_age_us(const pwr_meter_view_t *v, int64_t now_us, int64_t *age_us);
/**
 * Returns true once per completed poll cycle in which current and power were both read successfully and
 * are fresh. Fills out with those values and the later completion time, then consumes the cycle. Voltage and
 * frequency are filled when fresh and are not required.
 */
bool pwr_meter_view_take_sample(pwr_meter_view_t *v, int64_t now_us, pwr_sample_t *out);
/**
 * Builds the stock-facing telemetry sample that status bytes 20 to 39 carry: voltage, current, active power,
 * live energy, and mains frequency. This is the one stock gate; the snapshot projection applies it to the one
 * view. It zeros voltage, current, power, and energy unless the frequency is 45 to 65 Hz and the voltage is at
 * least 10 V; a current below 0.01 A zeros current and power.
 * The frequency result survives a failed gate. A field that is not fresh at now_us, or was never read, is zero.
 */
void pwr_meter_touch_values(const pwr_meter_view_t *v, double energy_kwh, int64_t now_us, float out[5]);

/** Resets the accumulator and sets the counter mode. */
void pwr_energy_init(pwr_energy_t *e, pwr_energy_mode_t mode);
/** Returns the number of pulses between two 24-bit counts: (current - previous) modulo 2^24. */
uint32_t pwr_energy_delta24(uint32_t previous, uint32_t current);
/** Register that holds HFConst, the pulse constant that the energy formula assumes to be PWR_HLW_HFCONST_ASSUMED. */
#define PWR_HLW_REG_HFCONST 0x02
/** The HFConst value (the chip reset default, never written by the stock or by this driver) behind PWR_ENERGY_DEN. */
#define PWR_HLW_HFCONST_ASSUMED 0x1000
/**
 * Returns the energy mode for an HFConst read: PWR_ENERGY_RUNNING24 for the assumed value, else PWR_ENERGY_UNKNOWN.
 * The energy formula has no HFConst term, so another value would give a wrong total. The meter and protection stay in
 * service; only energy counting stops, and the reported total stays at its committed value.
 */
pwr_energy_mode_t pwr_hfconst_energy_mode(uint32_t hfconst);
/** Discards the running-mode baseline, so the next read sets a new one and adds nothing. Call after every meter init: a chip reset zeroes the counter. */
void pwr_energy_rebase(pwr_energy_t *e);
/** Adds pulses at energy_ac to the RAM total in mWh with an exact sub-mWh remainder. Returns false for a zero coefficient. */
bool pwr_energy_add(pwr_energy_t *e, uint32_t pulses, uint16_t energy_ac);
/**
 * Handles one poll of the energy counter. ok is false for a failed or malformed read. In PWR_ENERGY_UNKNOWN
 * nothing is added. In running mode the first read sets the baseline and adds nothing, a failed read changes
 * nothing, and later reads add the modulo delta. A delta of 2^23 or more is a backward step (the counter is unsigned
 * and the stock Pmode 00 subtracts reverse or noise pulses): it adds nothing and moves the baseline to the new count.
 * In read-clear mode each successful read is the delta, and a
 * failed read sets the degraded flag and counts a lost read. Returns the pulses added.
 */
uint32_t pwr_energy_poll(pwr_energy_t *e, bool ok, uint32_t raw24, uint16_t energy_ac);
/** True when pulses are being counted: a verified mode and no degradation. */
bool pwr_energy_counting(const pwr_energy_t *e);
/** Clears the RAM total, remainder, baseline, and degraded state, keeping the mode. Called after a committed reset. */
void pwr_energy_reset(pwr_energy_t *e);
/** Returns the live RAM total in kWh, including the sub-mWh remainder. Not the committed API total. */
double pwr_energy_kwh(const pwr_energy_t *e);
