/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure power types shared by the PWR extension, the core settings seam, and the host tests.
 * Holds the settings record, the coherent state snapshot, and the data types of the pure units
 * (control logic, protection, meter logic, persistence). Pure C: only stdint, stdbool, and stddef.
 * It must never include pd.h, FreeRTOS, cJSON, NVS, UART, or GPIO headers.
 * Owner: PWR logic. Contract: /tmp/pwr-spikes/phase3-contract.md sections 5 to 7.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------------------------------
 * Settings (products/pwr/API.md settings document)
 * ---------------------------------------------------------------------------------------- */

/** Boot policy for the relay. The wire names are "off", "on", and "last". */
typedef enum {
    PWR_BOOT_OFF = 0, /**< The relay stays off after boot. */
    PWR_BOOT_ON,      /**< The relay switches on after boot, unless a lockout exists. */
    PWR_BOOT_LAST     /**< The relay restores the last stored state, unless a lockout exists. */
} pwr_relay_boot_t;

/** Channel preference when Wi-Fi and the Touch link disagree. The wire names are "wifi" and "touch". */
typedef enum {
    PWR_LINK_WIFI = 0, /**< Keep Wi-Fi. */
    PWR_LINK_TOUCH     /**< Keep the Touch link. */
} pwr_link_priority_t;

/** Protection settings. A zero limit_w or sustained_w means the check is off (JSON null). */
typedef struct {
    double limit_w;          /**< P1 power limit in watts, 0 = off, else 10..3000. */
    uint16_t limit_s;        /**< P1 delay in seconds, 5..600. */
    double sustained_w;      /**< P1b sustained power in watts, 0 = off, else 10..3000. */
    uint16_t sustained_min;  /**< P1b delay in minutes, 1..240. */
    bool meter_fail_off;     /**< P8 trips the relay after 30 s without a valid meter sample. The delay is fixed. */
} pwr_protect_settings_t;

/** The "pwr" settings section. Stored as a sparse patch over defaults by the core. */
typedef struct {
    pwr_relay_boot_t relay_boot;       /**< Boot policy, default PWR_BOOT_LAST. */
    bool usb1_follow;                  /**< USB1 follows the relay. */
    bool auto_off;                     /**< Panda Touch auto power-off switch; a Touch countdown start requires it. */
    uint32_t countdown_s;              /**< Countdown duration, 1..86400, default 60. */
    pwr_link_priority_t link_priority; /**< Retained for load compatibility only; validated, ignored, and never saved. */
    pwr_protect_settings_t protect;    /**< Protection settings. */
} pwr_settings_t;

/** Settings change bits of the codec. They equal PD_CHG_POWER and PD_CHG_TOUCH of pd.h. */
#define PWR_CHG_POWER (1u << 6)
/** Settings change bit of the Touch preference; equals PD_CHG_TOUCH. */
#define PWR_CHG_TOUCH (1u << 7)

/* ------------------------------------------------------------------------------------------
 * Checks, trips, alerts
 * ---------------------------------------------------------------------------------------- */

/** Protection check identifiers. The wire names are "P1", "P1b", "P2", "P4", "P7", "P8". */
typedef enum {
    PWR_CHECK_NONE = 0,   /**< No check. */
    PWR_CHECK_P1 = 1,     /**< Overpower. */
    PWR_CHECK_P1B = 2,    /**< Sustained elevated load. */
    PWR_CHECK_P2 = 3,     /**< Current ceiling. */
    PWR_CHECK_P4 = 4,     /**< Lockout record that could not be read. The cause is unknown. */
    PWR_CHECK_P7 = 5,     /**< Emergency off command. */
    PWR_CHECK_P8 = 6      /**< Meter failure fail-off. */
} pwr_check_t;

/** Unit of a trip value. The wire names are "none", "W", "A", and "s". */
typedef enum {
    PWR_UNIT_NONE = 0, /**< No value. */
    PWR_UNIT_W,        /**< Watts. */
    PWR_UNIT_A,        /**< Amperes. */
    PWR_UNIT_S         /**< Seconds. */
} pwr_unit_t;

/** Alert bits, in the reporting order of the state document. */
#define PWR_ALERT_WELDED_RELAY (1u << 0)
/** Alert bit of a meter that stays invalid while the relay is on (P8). */
#define PWR_ALERT_METER_FAIL (1u << 1)
/** Alert bit of a commanded output whose pin did not read back the commanded level. */
#define PWR_ALERT_OUTPUT_MISMATCH (1u << 2)

/** One trip request. It is data only and carries no I/O. */
typedef struct {
    bool trip;           /**< True when the relay must switch off now. */
    pwr_check_t check;   /**< Check that caused the trip. */
    double value;        /**< Measured value that met the condition. */
    pwr_unit_t unit;     /**< Unit of value. */
    int64_t uptime_us;   /**< Monotonic time of the trip. */
} pwr_trip_request_t;

/** One latched trip. Serialized explicitly by pwr_persist, never by struct layout. */
typedef struct {
    uint32_t generation; /**< Trip generation, nonzero. */
    pwr_check_t check;   /**< Check that caused the trip. */
    pwr_unit_t unit;     /**< Unit of value. */
    int32_t value_milli; /**< Value in thousandths of the unit. */
    uint32_t uptime_s;   /**< Uptime of the trip in whole seconds. */
} pwr_trip_record_t;

/* ------------------------------------------------------------------------------------------
 * Meter data
 * ---------------------------------------------------------------------------------------- */

/** Factory coefficients, read once from the chip. All four must be nonzero. */
typedef struct {
    uint16_t rms_iac;  /**< Register 0x70. */
    uint16_t rms_uc;   /**< Register 0x72. */
    uint16_t power_pac; /**< Register 0x73. */
    uint16_t energy_ac; /**< Register 0x76. */
} pwr_coefficients_t;

/** Raw register values of one poll, after the frame codec removed the framing. */
typedef struct {
    uint32_t rms_u;  /**< Register 0x26, 24 bits. */
    uint32_t rms_i;  /**< Register 0x24, 24 bits. */
    int32_t power;   /**< Register 0x2C, signed 32 bits. */
    uint32_t freq;   /**< Register 0x23, divisor of the frequency formula. */
} pwr_raw_sample_t;

/** One decoded measurement set that protection consumes. */
typedef struct {
    bool valid;         /**< True when current_a and power_w are fresh and complete. */
    int64_t ts_us;      /**< Monotonic time at which the sample completed. */
    double voltage_v;   /**< Volts. */
    double current_a;   /**< Amperes. */
    double power_w;     /**< Watts, absolute. */
    double frequency_hz; /**< Hertz. */
} pwr_sample_t;

/** Energy counter modes. Production runs PWR_ENERGY_RUNNING24 (stock EMUCON2 0x046D, datasheet bit 10), and UNKNOWN when HFConst differs from the assumed value. */
typedef enum {
    PWR_ENERGY_UNKNOWN = 0, /**< Counter semantics unverified: no pulse is added. */
    PWR_ENERGY_RUNNING24,   /**< 24-bit free-running counter: delta modulo 2^24, never cleared. */
    PWR_ENERGY_READ_CLEAR24 /**< Counter clears on read: each successful read is the delta. */
} pwr_energy_mode_t;

/** RAM energy accumulator. The reported total lives in pwr_persist_state_t. */
typedef struct {
    pwr_energy_mode_t mode; /**< Counter mode. */
    bool have_baseline;     /**< True after the first running-mode read. */
    uint32_t last_count;    /**< Previous 24-bit count in running mode. */
    uint64_t total_mwh;     /**< RAM total in milliwatt hours. */
    uint64_t remainder;     /**< Sub-mWh remainder in units of 1/PWR_ENERGY_DEN mWh. */
    bool degraded;          /**< A failed read in read-clear mode may have lost pulses. */
    uint32_t lost_reads;    /**< Number of failed read-clear reads. */
} pwr_energy_t;

/** Denominator of the energy remainder: 2^29 * 51. One mWh is this many units. */
#define PWR_ENERGY_DEN (((uint64_t)1 << 29) * 51u)

/* ------------------------------------------------------------------------------------------
 * Commands and results
 * ---------------------------------------------------------------------------------------- */

/** Command producers. */
typedef enum {
    PWR_SRC_WEB = 0, /**< HTTP API. */
    PWR_SRC_HA,      /**< Home Assistant MQTT. */
    PWR_SRC_BUTTON,  /**< Physical button (deferred, logical source only). */
    PWR_SRC_TOUCH,   /**< Panda Touch (deferred, logical source only). */
    PWR_SRC_AUTO     /**< Owner internal: countdown expiry. Never a command producer. */
} pwr_cmd_source_t;

/** Command kinds the owner executes. */
typedef enum {
    PWR_CMD_RELAY_SET = 0,   /**< Set the relay to `on`. */
    PWR_CMD_USB1_SET,        /**< Set USB1 to `on`. */
    PWR_CMD_FOLLOW_SET,      /**< Set usb1_follow to `on`. */
    PWR_CMD_AUTO_OFF_SET,    /**< Set auto_off to `on`. */
    PWR_CMD_COUNTDOWN_START, /**< Start or restart the countdown with `seconds`. */
    PWR_CMD_COUNTDOWN_PAUSE, /**< Pause the countdown at control 3, keeping the stored time left. */
    PWR_CMD_COUNTDOWN_CANCEL,/**< Cancel the countdown. */
    PWR_CMD_ENERGY_RESET,    /**< Reset the energy total. */
    PWR_CMD_PROFILE_RESET,   /**< Reset the RAM profile. */
    PWR_CMD_DURATION_SET,    /**< Set the countdown duration countdown_s and the time left to `seconds`. Never starts a countdown. */
    PWR_CMD_TOUCH_BIND_START,/**< Open the Panda Touch bind window. The owner executes it after the logic accepted it. */
    PWR_CMD_TOUCH_UNBIND,    /**< Unbind the Panda Touch. The owner executes it after the logic accepted it. */
    PWR_CMD_RELAY_TOGGLE     /**< Button short press: the owner switches the relay to the opposite of its state at execution time. */
} pwr_cmd_kind_t;

/** One command record. It holds its payload by value and no pointer to a caller. */
typedef struct {
    pwr_cmd_kind_t kind;           /**< Command kind. */
    pwr_cmd_source_t source;       /**< Producer. */
    bool on;                       /**< Payload of the set commands. */
    uint32_t seconds;              /**< Payload of countdown_start or duration_set: the full u32 range. */
    bool have_seconds;             /**< True when a countdown_start carried an explicit seconds value, including 0. */
    uint32_t observed_trip_generation; /**< Admission epoch seen at admission (pwr_logic_t.admission_epoch). */
} pwr_command_t;

/** Reason codes of a result. */
typedef enum {
    PWR_REASON_OK = 0,        /**< Completed. */
    PWR_REASON_PENDING,       /**< Queued by a producer that does not wait for the result (202). */
    PWR_REASON_BAD_INPUT,     /**< Malformed payload (400). */
    PWR_REASON_UNKNOWN,       /**< Command the product does not have (404). */
    PWR_REASON_FOLLOW,        /**< USB1 command while usb1_follow is on (409). */
    PWR_REASON_OTA,           /**< Output command or output setting during OTA (409). */
    PWR_REASON_BUSY,          /**< Queue or slot pool full (503). */
    PWR_REASON_TIMEOUT,       /**< The reply wait ended; a queued event may still be applied (503). */
    PWR_REASON_PRETRIP,       /**< ON admitted before a trip; discarded, nothing changed (503). */
    PWR_REASON_NOT_READY,     /**< Owner not running: init failure or safe mode (503). */
    PWR_REASON_PERSIST_FAILED,/**< Output already changed, record write failed (503). */
    PWR_REASON_TOUCH_UNAVAILABLE, /**< Touch link not running, or a peer install is in flight (503). */
    PWR_REASON_TOUCH_ERASE_PENDING /**< Runtime unbound, but the peer record removal is pending (503). */
} pwr_reason_t;

/** Phase of one deferred owner write (E6). Four owners share it: the runtime checkpoint, the settings retry,
 * the energy reset, and the Touch record wait. */
typedef enum {
    PWR_RETRY_IDLE = 0, /**< Nothing outstanding. */
    PWR_RETRY_DUE,      /**< Work waits; the owner attempts it at once. */
    PWR_RETRY_WAIT      /**< The latest attempt failed; the owner waits for due_us. */
} pwr_retry_state_t;

/** Events of one deferred owner write. */
typedef enum {
    PWR_RETRY_EV_REQUEST, /**< New work arrived; due at once, coalescing with work already held. */
    PWR_RETRY_EV_DEFER,   /**< The work is known-bad without an attempt; wait one interval. */
    PWR_RETRY_EV_POLL,    /**< Ask whether to attempt now; WAIT becomes DUE once due_us passes. */
    PWR_RETRY_EV_DONE,    /**< An attempt finished; ok says it succeeded. */
    PWR_RETRY_EV_CLEAR    /**< The work is durable another way; drop it silently. */
} pwr_retry_event_t;

/** Wait after a failed attempt or a deferred arm, in microseconds. One interval serves every owner. */
#define PWR_RETRY_WAIT_US 5000000LL

/** One deferred owner write: its phase, its due time, and its once-only failure log latch. */
typedef struct {
    pwr_retry_state_t state; /**< Phase. */
    int64_t due_us;          /**< Earliest attempt time while DUE or RETRY_WAIT. */
    bool failing;            /**< The latest attempt failed; the owner logged it once. */
} pwr_retry_t;

/** Result of one command. status is 200, 202, 400, 404, 409, or 503. */
typedef struct {
    uint16_t status;      /**< HTTP status. */
    pwr_reason_t reason;  /**< Reason code. */
} pwr_result_t;

/** Log event codes the owner turns into event-log text. */
typedef enum {
    PWR_LOG_NONE = 0,    /**< No event. */
    PWR_LOG_RELAY,       /**< Relay changed; log_on and log_source say how. */
    PWR_LOG_TRIP,        /**< Trip latched. */
    PWR_LOG_TRIP_CLEAR,  /**< Explicit ON cleared a lockout; log_source says who. */
    PWR_LOG_COUNTDOWN    /**< Countdown reached zero. */
} pwr_log_event_t;

/** Output and bookkeeping requests of one logic call. Fixed data only, never callbacks. */
typedef struct {
    bool relay_apply;           /**< Drive GPIO7 to relay_on now, even when unchanged. */
    bool relay_on;              /**< Target relay level. */
    bool usb1_apply;            /**< Drive GPIO18 to usb1_on now. */
    bool usb1_on;               /**< Target USB1 level. */
    bool settings_apply;        /**< Save `settings` through the settings store. */
    bool settings_persist;      /**< Write the saved setting to flash now; false keeps it in RAM for the HA flush. */
    pwr_settings_t settings;    /**< Settings to save. */
    pwr_cmd_kind_t settings_kind; /**< Command whose field group the save patch names. */
    bool runtime_save;          /**< Capture a complete runtime checkpoint after application. */
    bool persist_relay;         /**< Call pwr_persist_relay_changed(relay_on). */
    bool persist_trip_set;      /**< Write trip_record as the lockout record. */
    pwr_trip_record_t trip_record; /**< Record of persist_trip_set. */
    bool persist_trip_clear;    /**< Delete the lockout record of trip_clear_generation. */
    uint32_t trip_clear_generation; /**< Generation of the record to delete. */
    bool energy_reset;          /**< Native energy reset: the result waits for the record write. */
    bool energy_reset_touch;    /**< Stock Touch reset: zero RAM and the published value now, persist afterwards. */
    bool profile_reset;         /**< Reset the RAM profile. */
    bool publish;               /**< Mark the state dirty. */
    pwr_log_event_t log;        /**< Event to log. */
    pwr_cmd_source_t log_source; /**< Source of the logged event. */
    bool log_on;                /**< Relay level of a PWR_LOG_RELAY event. */
} pwr_effects_t;

/* ------------------------------------------------------------------------------------------
 * Records, owner logic state
 * ---------------------------------------------------------------------------------------- */

/** State of one stored record at boot. */
typedef enum {
    PWR_REC_MISSING = 0, /**< Key absent. */
    PWR_REC_OK,          /**< Key present and valid. */
    PWR_REC_ERROR        /**< Key present but unreadable, malformed, or unsupported. */
} pwr_rec_state_t;

/** Version of the stock-config runtime checkpoint blob. */
#define PWR_RUNTIME_VERSION 1
/** Length of the runtime checkpoint blob: version, control, bed, nozzle, and a little-endian u32 time left. */
#define PWR_RUNTIME_BLOB_LEN 8

/** One stock-config runtime checkpoint: countdown control and the stored time left. The Touch limits are RAM only. */
typedef struct {
    uint8_t control;   /**< Raw stock countdown control, 0..3. */
    uint32_t left_s;   /**< Stored seconds left. */
} pwr_runtime_t;

/** Everything the owner read from the psfw namespace at boot, plus the boot environment. */
typedef struct {
    pwr_rec_state_t relay_last_state; /**< relay_last record. */
    bool relay_last_on;               /**< Value of relay_last when OK. */
    pwr_rec_state_t trip_state;       /**< protect_trip record. */
    pwr_trip_record_t trip;           /**< Record when OK. */
    pwr_rec_state_t energy_state;     /**< energy record. */
    uint64_t energy_mwh;              /**< Value of energy when OK. */
    pwr_rec_state_t runtime_state;    /**< pwr_runtime checkpoint record. */
    pwr_runtime_t runtime;            /**< Checkpoint when runtime_state is OK. */
    bool safe_mode;                   /**< Safe mode: outputs stay as early init left them. */
    bool init_failed;                 /**< Owner startup failed: outputs off, commands 503. */
} pwr_boot_records_t;

/** Countdown states. The wire names are "idle", "running", and "paused". */
typedef enum {
    PWR_CD_IDLE = 0, /**< No countdown. */
    PWR_CD_RUNNING,  /**< Counting down. */
    PWR_CD_PAUSED    /**< Paused by at least one effective reason. */
} pwr_cd_state_t;

/** One stock countdown, owned by pwr_ctl. */
typedef struct {
    uint8_t control;       /**< Raw stock control, 0..3. */
    uint32_t left_s;       /**< Stored seconds left, including while stopped. */
    int64_t next_tick_us;  /**< Next owner second-period service. */
} pwr_countdown_t;

/** Pause reason: an OTA upload runs. It is the only remaining reason; the stock countdown has no link pause. */
#define PWR_PAUSE_OTA (1u << 2)

/** Owner logic state. Exclusively accessed by the owner task. */
typedef struct {
    pwr_settings_t settings;       /**< Read cache of the one settings store; the owner refreshes it before each event and safety pass. */
    bool ready;                    /**< False in safe mode and after an init failure. */
    bool relay;                    /**< Commanded relay level; equals the pin after a successful write. */
    bool usb1;                     /**< Commanded USB1 level; equals the pin after a successful write. */
    bool ota;                      /**< OTA gate. */
    pwr_countdown_t countdown;     /**< The one stock countdown; its duration stays in settings.countdown_s. */
    bool lockout;                  /**< RAM trip latch. */
    pwr_trip_record_t trip;        /**< Latched trip, valid while lockout. */
    bool trip_known;               /**< True when trip holds a real record (false for an unreadable record). */
    uint32_t trip_generation;      /**< Generation of the latest trip. */
    uint32_t admission_epoch;      /**< Epoch that new command admissions observe: advances at every latch and at every serviced emergency. */
    uint8_t bed_raw;               /**< Raw stock bed limit byte, including bit 0. */
    uint8_t nozzle_raw;            /**< Raw stock nozzle limit byte, including bit 0. */
    bool bed_seen;                 /**< The Touch sent cmd 3 for the bed since boot. */
    bool nozzle_seen;              /**< The Touch sent cmd 3 for the nozzle since boot. */
    uint8_t station_ip[16];        /**< Current station IPv4 text, NUL padded; all zero while the station is not connected. */
    bool emergency_pending;        /**< Emergency request. Owner task only: the adapter moves its atomic request flag here before each logic call. */
    pwr_effects_t boot_effects;    /**< Effects of the boot policy, to be applied once by the owner. */
} pwr_logic_t;

/* ------------------------------------------------------------------------------------------
 * Protection state
 * ---------------------------------------------------------------------------------------- */

/** One elapsed-time timer. */
typedef struct {
    bool have_ts;        /**< True after the first qualifying sample. */
    int64_t last_ts_us;  /**< Timestamp of the previous qualifying sample. */
    int64_t accrued_us;  /**< Accrued qualifying time. */
} pwr_timer_t;

/** Entries of the one-minute average. */
#define PWR_AVG_ENTRIES 60

/** One average entry. */
typedef struct {
    int64_t ts_us;  /**< Sample time. */
    double power_w; /**< Sample power. */
} pwr_avg_entry_t;

/** RAM profile readout. */
typedef struct {
    bool peak_valid;          /**< True after a valid sample. */
    double peak_w;            /**< Highest valid power. */
    double above_limit_s;     /**< Longest qualifying time at or above limit_w. */
    double above_sustained_min; /**< Longest qualifying time at or above sustained_w. */
    bool avg_valid;           /**< True when an average exists. */
    double avg_1m_w;          /**< Time-weighted one-minute average. */
} pwr_profile_t;

/** Protection state. */
typedef struct {
    pwr_protect_settings_t cfg; /**< Active protection settings. */
    bool relay_on;              /**< Relay state seen by protection. */
    int64_t relay_on_us;        /**< Time of the last relay-on edge. */
    bool have_sample_ts;        /**< True after the first valid sample. */
    int64_t last_sample_ts_us;  /**< Timestamp of the newest counted sample. */
    bool have_valid;            /**< True after a valid sample since boot. */
    int64_t last_valid_us;      /**< Timestamp of the newest valid sample. */
    pwr_timer_t p1, p1b, p2, p5; /**< Safety timers. */
    pwr_timer_t prof_limit, prof_sust; /**< Profile timers, independent of the safety timers. */
    int64_t prof_limit_max_us;  /**< Longest accrued profile time at limit_w. */
    int64_t prof_sust_max_us;   /**< Longest accrued profile time at sustained_w. */
    bool have_peak;             /**< True after a valid sample. */
    double peak_w;              /**< Highest valid power. */
    pwr_avg_entry_t ring[PWR_AVG_ENTRIES]; /**< Valid samples, oldest first from ring_start. */
    uint8_t ring_start;         /**< Index of the oldest entry. */
    uint8_t ring_count;         /**< Number of entries. */
    uint32_t alerts;            /**< PWR_ALERT_* bits, as of the latest call. */
    uint32_t latched;           /**< PWR_ALERT_* bits set by a one-shot fault and kept until reboot. */
} pwr_protect_t;

/* ------------------------------------------------------------------------------------------
 * Persistence state
 * ---------------------------------------------------------------------------------------- */

/** Kinds of record write. */
typedef enum {
    PWR_WRITE_NONE = 0,    /**< Nothing due. */
    PWR_WRITE_TRIP_SET,    /**< Write the lockout record. */
    PWR_WRITE_TRIP_CLEAR,  /**< Delete the lockout record. */
    PWR_WRITE_RELAY_LAST,  /**< Write relay_last. */
    PWR_WRITE_ENERGY,      /**< Write a checkpoint of the energy total. */
    PWR_WRITE_ENERGY_RESET,/**< Write zero as the energy total. */
    PWR_WRITE_SLOT,        /**< Write one named key: the runtime checkpoint or the Touch peer record. */
    PWR_WRITE_SLOT_ERASE   /**< Delete one named key. */
} pwr_write_kind_t;

/** Named keys that the one scheduler writes. */
typedef enum {
    PWR_SLOT_RUNTIME = 0, /**< The stock-config runtime checkpoint. */
    PWR_SLOT_TOUCH_PEER,  /**< The Panda Touch peer record. */
    PWR_SLOT_COUNT        /**< Number of slots. */
} pwr_slot_t;

/** One planned record write. The values are immutable and carry the generation that created them. */
typedef struct {
    pwr_write_kind_t kind;       /**< Kind of write, PWR_WRITE_NONE when nothing is due. */
    uint64_t generation;         /**< Generation of the plan. Stale completions are ignored. */
    pwr_slot_t slot;             /**< Slot of PWR_WRITE_SLOT or PWR_WRITE_SLOT_ERASE. */
    bool relay_on;               /**< Value of PWR_WRITE_RELAY_LAST. */
    pwr_trip_record_t trip;      /**< Value of PWR_WRITE_TRIP_SET. */
    uint32_t trip_generation;    /**< Trip generation of a TRIP_SET or TRIP_CLEAR plan. */
    uint64_t energy_mwh;         /**< Value of an energy write. */
    bool ota;                    /**< True when the plan is an OTA checkpoint write. */
} pwr_write_plan_t;

/** State of one named key in the scheduler. */
typedef struct {
    bool pending;   /**< A write or erase waits. */
    bool erase;     /**< The pending operation is an erase. */
    uint64_t gen;   /**< Generation of the latest request. */
    int64_t due_us; /**< Earliest time of the next attempt. */
    bool fail;      /**< The latest attempt failed: a request keeps this retry time. */
} pwr_slot_state_t;

/** Persistence scheduling state. The adapter performs the NVS set and commit. */
typedef struct {
    /* relay_last */
    bool relay_dirty;       /**< A relay_last write is pending. */
    bool relay_value;       /**< Value to write. */
    int64_t relay_due_us;   /**< Earliest time of the write. */
    uint64_t relay_gen;     /**< Generation of the pending value. */
    bool relay_fail;        /**< The latest write of the pending value failed. */
    /* lockout record */
    pwr_write_kind_t trip_kind; /**< PWR_WRITE_NONE, TRIP_SET, or TRIP_CLEAR, pending. */
    pwr_trip_record_t trip_rec; /**< Record of a pending TRIP_SET. */
    uint32_t trip_gen;      /**< Trip generation of the pending write. */
    int64_t trip_due_us;    /**< Earliest time of the next attempt. */
    bool trip_persist_ok;   /**< False while the lockout write or delete is failing. */
    /* energy */
    bool energy_valid;      /**< False when the stored record is unreadable, until an explicit reset. */
    uint64_t energy_reported_mwh; /**< Last committed total. */
    uint64_t energy_ram_mwh; /**< Latest RAM total. */
    bool energy_reset_pending; /**< An explicit zero write waits in the scheduler (E5); the only energy writer. */
    int64_t energy_reset_due_us; /**< Earliest time of the pending zero write. */
    int64_t energy_last_ok_us; /**< Time of the last successful write or boot. */
    int64_t energy_last_attempt_us; /**< Time of the last attempt, successful or not. */
    bool energy_attempted;  /**< True after the first attempt. */
    uint64_t energy_gen;    /**< Counter of energy plans. */
    bool ota_relay_done;    /**< The OTA relay checkpoint was attempted. */
    bool ota_energy_done;   /**< The OTA energy checkpoint was attempted. */
    /* named keys: runtime checkpoint and Touch peer record */
    pwr_slot_state_t slot[PWR_SLOT_COUNT]; /**< One deferred write or erase per named key. */
} pwr_persist_state_t;

/* ------------------------------------------------------------------------------------------
 * Panda Touch link (pure types shared by pwr_touch_logic, the owner, and the state serializer)
 * ---------------------------------------------------------------------------------------- */

/** Panda Touch link states. The wire names are "disabled", "binding", "hello", "linked", and "lost". */
typedef enum {
    PWR_TOUCH_DISABLED = 0, /**< No peer and no radio resources. */
    PWR_TOUCH_BINDING,      /**< Bind window: the radio steps through the legal channels and advertises. */
    PWR_TOUCH_HELLO,        /**< Encrypted peer installed, handshake until the first poll. */
    PWR_TOUCH_LINKED,       /**< Linked and alive: the peer polls and the link is supervised. */
    PWR_TOUCH_LOST          /**< Linked and not alive: no admitted peer frame for 10 s; the peer is kept. */
} pwr_touch_state_t;

/** Stable error classes of the Touch link. The text is in pwr_touch_error_text. */
typedef enum {
    PWR_TOUCH_ERR_NONE = 0,   /**< No error. */
    PWR_TOUCH_ERR_TRANSPORT,  /**< ESP-NOW or peer installation failed. */
    PWR_TOUCH_ERR_ERASE,      /**< Runtime unbound, but the peer record removal is pending. */
    PWR_TOUCH_ERR_PERSIST,    /**< The peer record write is pending. */
    PWR_TOUCH_ERR_CONFLICT,   /**< Wi-Fi and the Touch channel differ. */
    PWR_TOUCH_ERR_LOST        /**< The Touch link is lost. */
} pwr_touch_error_t;

/** Copy of the Touch link state for /api/state, WebSocket, and Home Assistant. */
typedef struct {
    pwr_touch_state_t state;   /**< Link state. */
    bool have_peer;            /**< A runtime selected peer exists. */
    uint8_t peer[6];           /**< Selected peer address, valid when have_peer. */
    bool have_rx;              /**< At least one peer frame was admitted. */
    uint32_t last_rx_age_ds;   /**< Age of the last admitted peer frame in tenths of a second, rounded. */
    bool reachable;            /**< Linked, or an HTTP contact inside the presence window. */
    bool have_http;            /**< At least one HTTP contact arrived since boot. */
    uint32_t http_age_ds;      /**< Age of the last HTTP contact in tenths of a second, rounded. */
    uint8_t channel;           /**< Stored or runtime Touch channel. */
    uint8_t wifi_channel;      /**< Associated station channel, 0 when unassociated. */
    bool channel_conflict;     /**< Wi-Fi and the Touch cannot share a channel. */
    bool persist_ok;           /**< False while a bind or unbind record operation is not durable. */
    pwr_touch_error_t error;   /**< Highest-priority error, PWR_TOUCH_ERR_NONE when none. */
} pwr_touch_snapshot_t;

/* ------------------------------------------------------------------------------------------
 * State snapshot
 * ---------------------------------------------------------------------------------------- */

/** One coherent copy of the power state for /api/state, WebSocket, and Home Assistant. */
typedef struct {
    int64_t captured_at_us;        /**< Monotonic time of the capture. Ages use this value. */
    bool ready;                    /**< Owner running. False means commands answer 503. */
    bool relay;                    /**< Relay level. */
    bool usb1;                     /**< USB1 level. */
    bool usb1_follow;              /**< Follow setting. */
    bool auto_off;                 /**< Panda Touch auto power-off switch. */
    pwr_cd_state_t countdown;      /**< Countdown state. */
    bool countdown_left_valid;     /**< False when the owner state is unavailable. */
    uint32_t countdown_left_s;     /**< Stored seconds left, including while stopped. */
    uint8_t countdown_ctl;         /**< Raw stock countdown control, 0..3. */
    uint32_t countdown_s;          /**< Stored countdown duration in seconds. */
    bool countdown_ticking;        /**< Ready, auto off, control 1, and no OTA gate. */
    uint32_t pause_reasons;        /**< Effective pause reason bits of the running countdown. */
    bool ota;                      /**< OTA gate active. */
    bool meter_valid;              /**< Current, voltage, power, and frequency all fresh. */
    bool meter_age_valid;          /**< False when no field has ever been read. */
    uint32_t meter_age_ms;         /**< Age of the oldest of the four fields. */
    bool voltage_ok, current_ok, power_ok, frequency_ok; /**< Per-field freshness. */
    double voltage_v, current_a, power_w, frequency_hz;  /**< Fresh values. */
    bool energy_kwh_valid;         /**< The energy record is readable. */
    double energy_kwh;             /**< Live RAM total in kWh, for every client. */
    bool energy_counting;          /**< Counter mode verified and not degraded. */
    bool energy_degraded;          /**< A read-clear read failed. */
    uint8_t station_ip[16];        /**< Current station IPv4 text, NUL padded; all zero while the station is not connected. */
    float touch_meter[5];          /**< Stock-facing V, A, W, live kWh, Hz after the stock mains gate. */
    uint8_t bed_raw;               /**< Raw stock bed limit byte, including bit 0. */
    uint8_t nozzle_raw;            /**< Raw stock nozzle limit byte, including bit 0. */
    bool bed_seen;                 /**< The Touch sent cmd 3 for the bed since boot. */
    bool nozzle_seen;              /**< The Touch sent cmd 3 for the nozzle since boot. */
    bool lockout;                  /**< RAM trip latch. */
    bool trip_present;             /**< A trip record is displayed. */
    bool trip_known;               /**< False for a lockout whose record was unreadable. */
    pwr_check_t trip_check;        /**< Check of the displayed trip. */
    double trip_value;             /**< Value of the displayed trip. */
    pwr_unit_t trip_unit;          /**< Unit of the displayed trip. */
    uint32_t trip_uptime_s;        /**< Uptime of the displayed trip. */
    uint32_t trip_generation;      /**< Generation of the latest trip. */
    uint32_t alerts;               /**< PWR_ALERT_* bits. */
    bool persist_ok;               /**< protect.persist_ok: false while a lockout write is failing. */
    bool relay_persist_ok;         /**< False while an off write of relay_last is failing (G18). */
    pwr_profile_t profile;         /**< RAM profile. */
    pwr_touch_snapshot_t touch;    /**< Panda Touch link state, copied by the owner. */
} pwr_snapshot_t;
