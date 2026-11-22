/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Breath types: ADC inputs, NTC samples, requests, results, owner effects, the native heater contract, and
 * the persisted heater settings. This is a pure header: it includes only the standard C headers that the host
 * suites also use and the pure breath_board.h. No ESP-IDF and no cJSON type appears here.
 * Owner: Breath product. Contract: system-contract.md sections 2, 3, 5, 7, and 10.2; UI contract 2.0, 3.3, 7.2.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "breath_board.h"

/** Product name in /api/info. */
#define BREATH_PRODUCT_NAME "Panda Breath"
/** Family name in /api/info. */
#define BREATH_FAMILY_NAME "heater"
/** ESP-IDF project name of this firmware. */
#define BREATH_PROJECT_NAME "panda_breath_open"

/** ADC channel roles. Each value is also the channel index (observed 2026-11-21): channel 0 is the element, channel 1 the chamber. */
typedef enum {
    BREATH_ADC_ROLE_ELEMENT = 0, /**< PTC element thermistor, ADC1 channel 0. */
    BREATH_ADC_ROLE_CHAMBER = 1  /**< Chamber (warehouse) thermistor, ADC1 channel 1. */
} breath_adc_role_t;

/** Fault of one thermistor sample. */
typedef enum {
    BREATH_NTC_FAULT_NONE = 0,          /**< No fault. */
    BREATH_NTC_FAULT_OPEN,              /**< Raw reading above BREATH_NTC_RAW_OPEN_ABOVE. */
    BREATH_NTC_FAULT_SHORT,             /**< Raw reading at or below BREATH_NTC_RAW_SHORT_AT_OR_BELOW. */
    BREATH_NTC_FAULT_READ_ERROR,        /**< ADC read or calibration conversion failed. */
    BREATH_NTC_FAULT_CALIBRATION_ERROR, /**< No curve-fitting calibration is available. */
    BREATH_NTC_FAULT_CONVERSION_ERROR   /**< Divider or table conversion produced an invalid value. */
} breath_ntc_fault_t;

/** Position of a valid temperature inside the resistance table. */
typedef enum {
    BREATH_TABLE_UNKNOWN = 0, /**< No temperature is available. */
    BREATH_TABLE_WITHIN,      /**< Interpolated inside the table. */
    BREATH_TABLE_COLD_BOUND,  /**< At or above the 12 C table end. */
    BREATH_TABLE_HOT_BOUND    /**< At or below the 125 C table end. */
} breath_table_range_t;

/** Reference-resistor strap classification. */
typedef enum {
    BREATH_STRAP_LOW = 0,   /**< Stable 0 under pull-up and pull-down: 82 kOhm board. */
    BREATH_STRAP_HIGH,      /**< Stable 1 under both pulls: 33 kOhm board. */
    BREATH_STRAP_FLOATING,  /**< Pull-up 1 and pull-down 0: floating strap. */
    BREATH_STRAP_UNSTABLE   /**< Any other sample set. */
} breath_strap_class_t;

/** HTTP status class of one command. */
typedef enum {
    BREATH_STATUS_OK = 200,           /**< Completed action. */
    BREATH_STATUS_BAD_REQUEST = 400,  /**< Malformed arguments. */
    BREATH_STATUS_UNKNOWN = 404,      /**< Unknown command. */
    BREATH_STATUS_CONFLICT = 409,     /**< Active test, consumed pulse, inhibit, locked, or OTA. */
    BREATH_STATUS_UNAVAILABLE = 503   /**< Owner, queue, deadline, watchdog, or driver unavailable. */
} breath_status_t;

/** Detailed result reason behind a status. */
typedef enum {
    BREATH_REASON_NONE = 0,             /**< No reason. */
    BREATH_REASON_COMPLETED,            /**< The action completed. */
    BREATH_REASON_ALREADY_OFF,          /**< The requested output was already off. */
    BREATH_REASON_LOCKED,               /**< A fault locked heating for this boot. */
    BREATH_REASON_SENSOR,               /**< A thermistor fault or the element cutoff inhibits heating. */
    BREATH_REASON_OTA,                  /**< OTA admission is closed. */
    BREATH_REASON_BAD_ARGUMENT,         /**< The request arguments are outside their limits. */
    BREATH_REASON_QUEUE_FULL,           /**< The request queue or the completion pool is full. */
    BREATH_REASON_EXPIRED,              /**< The request expired before the owner executed it. */
    BREATH_REASON_OWNER_UNAVAILABLE,    /**< The output owner does not run. */
    BREATH_REASON_DEADLINE_UNAVAILABLE, /**< The hardware deadline timer is not ready. */
    BREATH_REASON_WATCHDOG_UNAVAILABLE, /**< The owner task is not subscribed to the task watchdog. */
    BREATH_REASON_DRIVER_FAULT,         /**< An output driver reported a fault. */
    BREATH_REASON_SETTINGS_BUSY         /**< A settings save holds the store; the change applied nothing. */
} breath_reason_t;

/** Result of one admission or request. */
typedef struct {
    breath_status_t status; /**< HTTP status class. */
    breath_reason_t reason; /**< Detailed reason. */
} breath_result_t;

/** Reason that an abort check found, or NONE when heating is allowed. */
typedef enum {
    BREATH_STOP_NONE = 0,     /**< Heating is allowed. */
    BREATH_STOP_OTA,          /**< An OTA upload started. */
    BREATH_STOP_SENSOR_FAULT, /**< Open, short, read, calibration, or conversion fault. */
    BREATH_STOP_STALE_SAMPLE, /**< The sample set reached the staleness bound. */
    BREATH_STOP_DRIVER_FAULT, /**< An output driver reported a fault. */
    BREATH_STOP_WATCHDOG      /**< The owner task watchdog is not available. */
} breath_stop_reason_t;

/** Reason that heater admission is not ready. */
typedef enum {
    BREATH_INHIBIT_NONE = 0,          /**< Admission is ready. */
    BREATH_INHIBIT_OWNER_UNAVAILABLE, /**< The owner task does not run. */
    BREATH_INHIBIT_DEADLINE,          /**< The hardware deadline timer is not ready. */
    BREATH_INHIBIT_WATCHDOG,          /**< The owner is not subscribed to the task watchdog. */
    BREATH_INHIBIT_DRIVER,            /**< An output driver fault is latched. */
    BREATH_INHIBIT_OTA,               /**< An OTA upload closed admission. */
    BREATH_INHIBIT_LOCKED,            /**< A fault locked heating for this boot. */
    BREATH_INHIBIT_SENSOR             /**< A thermistor fault or the cutoff inhibits heating. */
} breath_inhibit_t;

/** One ADC read of a thermistor, before conversion. */
typedef struct {
    uint8_t channel;     /**< ADC1 channel 0 or 1. */
    uint8_t gpio;        /**< GPIO 0 or 1. */
    bool read_ok;        /**< True when the ADC read and the calibration conversion succeeded. */
    bool calibration_ok; /**< True when the channel has a curve-fitting calibration handle. */
    bool raw_valid;      /**< True when raw holds a sample. */
    uint16_t raw;        /**< 12-bit raw sample. */
    bool mv_valid;       /**< True when mv holds a calibrated value. */
    uint32_t mv;         /**< Calibrated millivolts. */
    uint64_t sample_us;  /**< Monotonic time of the sample. */
    uint32_t reference_ohm; /**< Strap reference resistor, 33000 or 82000, or 0 when the strap is unknown. */
} breath_adc_input_t;

/** One converted thermistor sample. */
typedef struct {
    uint8_t channel;              /**< ADC1 channel 0 or 1. */
    uint8_t gpio;                 /**< GPIO 0 or 1. */
    breath_adc_role_t role;       /**< Chamber or element. */
    bool read_ok;                 /**< True when the ADC read and the calibration conversion succeeded. */
    bool calibration_ok;          /**< True when a curve-fitting calibration handle exists. */
    bool raw_valid;               /**< True when raw holds a sample. */
    uint16_t raw;                 /**< Raw sample. */
    bool mv_valid;                /**< True when mv holds a calibrated value. */
    uint32_t mv;                  /**< Calibrated millivolts. */
    breath_ntc_fault_t fault;     /**< Conversion fault. */
    bool stale;                   /**< True when this sample reached BREATH_SAMPLE_STALE_US. */
    bool resistance_33000_ok;     /**< True when the 33 kOhm divider result is valid. */
    double resistance_33000_ohm;  /**< Divider resistance with a 33 kOhm reference, in Ohms. */
    bool resistance_82000_ok;     /**< True when the 82 kOhm divider result is valid. */
    double resistance_82000_ohm;  /**< Divider resistance with an 82 kOhm reference, in Ohms. */
    bool temperature_33000_ok;    /**< True when the 33 kOhm temperature is valid. */
    double temperature_33000_c;   /**< Estimate with a 33 kOhm reference, in degrees C. */
    bool temperature_82000_ok;    /**< True when the 82 kOhm temperature is valid. */
    double temperature_82000_c;   /**< Estimate with an 82 kOhm reference, in degrees C. */
    bool conservative_ok;         /**< True when the hotter estimate is valid. */
    double conservative_temperature_c; /**< Hotter of the two estimates, in degrees C. */
    breath_table_range_t table_range;   /**< Position inside the resistance table. */
    uint64_t sample_us;           /**< Monotonic time of the sample. */
} breath_ntc_sample_t;

/** One coherent set of inputs for an admission or abort decision. */
typedef struct {
    breath_adc_input_t adc[BREATH_ADC_CHANNEL_COUNT]; /**< Raw ADC reads. */
    breath_ntc_sample_t ntc[BREATH_ADC_CHANNEL_COUNT]; /**< Converted samples. */
    bool have_sample;      /**< True after the owner sampled this boot. */
    uint64_t sample_us;    /**< Time of the latest sample set. */
    bool deadline_ready;   /**< The hardware deadline timer runs. */
    bool watchdog_ready;   /**< The owner task is subscribed to the task watchdog. */
    bool driver_ok;        /**< No output driver fault is latched. */
    bool ota_active;       /**< An OTA upload closed admission. */
    uint32_t kill_generation; /**< Kill generation at the start of the decision. */
    uint64_t heater_forced_off_us; /**< Time the deadline ISR drove the heater low on its own, 0 for none. */
    uint32_t heater_forced_off_seq; /**< Sequence of the unconsumed ISR-off record, 0 for none. */
} breath_inputs_t;

/** Public heater mode. Kept separate from the current operating state. */
typedef enum {
    BREATH_MODE_AUTO = 0, /**< Auto mode: measured-bed triggers and material policy. */
    BREATH_MODE_ON = 1,   /**< Forced On: regulates to the shared target. */
    BREATH_MODE_DRY = 2,  /**< Timed filament drying; the timer starts only with an explicit start. */
    BREATH_MODE_OFF = 3   /**< Operator off. The selected mode stays in RAM. */
} breath_mode_t;

/** Requested levels and absolute deadlines that the owner applies. */
typedef struct {
    bool heater_set;              /**< True when the heater level is part of this effect set. */
    bool heater_on;               /**< Requested heater level. */
    uint32_t heater_arm_generation; /**< Kill generation observed when the heater was requested on. */
    uint64_t heater_deadline_us;  /**< Absolute heater deadline in the esp_timer time base. */
    bool blower_set;              /**< True when the blower level is part of this effect set. */
    bool blower_on;               /**< Requested blower level. */
    uint64_t blower_deadline_us;  /**< Absolute blower deadline or post-run end. */
    bool led_set;                 /**< True when the LED level is part of this effect set. */
    bool led_on;                  /**< Requested LED level. */
    int8_t led_gpio;              /**< Selected LED GPIO, -1 for none. */
    uint64_t led_deadline_us;     /**< Absolute LED deadline. */
    bool publish;                 /**< True when the state version should change. */
    uint8_t led_mask;           /**< Four-bit LED mask: bit 0 auto, bit 1 on, bit 2 dry, bit 3 power. Slice C applies it. */
    uint8_t led_blink_mask;     /**< Blink mask with the same bits. 1 Hz on blink1 bits and 2 Hz on blink2 bits. */
    bool heater_lease;          /**< True when the heater command is a renewable lease, not a fixed pulse. */
    uint64_t heater_lease_us;   /**< Lease duration in microseconds, at most BREATH_HEATER_LEASE_US. */
    uint32_t heater_reconciled_seq; /**< ISR-off sequence that this arm reconciled, for the final arm check. */
    bool led_mask_set;          /**< True when the four-bit mask is part of this effect set. */
    bool cooling;               /**< True while safety airflow is required. */
} breath_effects_t;

/** Output group of one driver write failure. */
typedef enum {
    BREATH_OUTPUT_FAULT_NONE = 0, /**< No driver write failed. */
    BREATH_OUTPUT_FAULT_HEATER,   /**< The heater GPIO write failed. */
    BREATH_OUTPUT_FAULT_BLOWER,   /**< The blower GPIO write failed. */
    BREATH_OUTPUT_FAULT_LED      /**< An LED GPIO write failed. */
} breath_output_fault_t;

/** Reference-resistor strap test result. */
typedef struct {
    uint8_t pull_up_levels[BREATH_STRAP_SAMPLES];   /**< Samples with the pull-up. */
    uint8_t pull_down_levels[BREATH_STRAP_SAMPLES]; /**< Samples with the pull-down. */
    breath_strap_class_t classification;            /**< Class of the sample sets. */
    bool have_reference;                            /**< True when inferred_reference_ohm is valid. */
    uint32_t inferred_reference_ohm;                /**< 33 kOhm, 82 kOhm, or 0 when none. */
    char error[40];                                 /**< Test error, empty when none. */
} breath_strap_report_t;

/** One button record. */
typedef struct {
    int gpio;                    /**< Button GPIO. */
    int level;                   /**< Level at the last snapshot, 0 or 1. */
    bool active_low;             /**< The button is active low. */
} breath_button_report_t;


/* ------------------------------------------------------------------------------------------------
 * Native heater contract (system contract 2, 3, 7, and 10.2; UI contract 2.0, 3.3, 7.2, amendments U1-U9)
 * ---------------------------------------------------------------------------------------------- */

/** Length of one resolved material string, including the terminating zero. */
#define BREATH_MATERIAL_LEN 24
/** Number of material policy classes, in the frozen order. */
#define BREATH_MATERIAL_CLASS_COUNT 8
/** Number of LEDs of the four-bit panel mask. */
#define BREATH_LED_COUNT_MASK 4
/** Size of the one-second graph ring. */
#define BREATH_HISTORY_CAPACITY 600
/** Deci-degree value reserved for an invalid graph temperature. */
#define BREATH_DECI_INVALID (-32768)
/** Number of fault records the store keeps. */
#define BREATH_FAULT_HISTORY_MAX 10

/** Operating state of system contract 2.1. The wire names are the frozen UI strings. */
typedef enum {
    BREATH_OP_OFF = 0,       /**< "off". */
    BREATH_OP_AUTO_WAIT,     /**< "auto_wait". */
    BREATH_OP_FILTER,        /**< "filter". */
    BREATH_OP_HEATING,       /**< "heating". */
    BREATH_OP_HOLD,          /**< "hold". */
    BREATH_OP_PURGE,         /**< "purge". */
    BREATH_OP_COOLDOWN,      /**< "cooldown". */
    BREATH_OP_FAULT,         /**< "fault". */
    BREATH_OP_UPDATE,        /**< "update". */
    BREATH_OP_COUNT          /**< Number of operating states. */
} breath_op_state_t;

/** Operating reason codes. The wire names are the frozen UI strings of UI contract 3.3. */
typedef enum {
    BREATH_REASON_NATIVE_NONE = 0, /**< "none": no reason (unknown code). */
    BREATH_REASON_USER,            /**< "user": operator off. */
    BREATH_REASON_NO_PRINTER,      /**< "no_printer": Auto needs a printer. */
    BREATH_REASON_LINK,            /**< "link": printer link is not live. */
    BREATH_REASON_RECONNECT,       /**< "reconnect": healthy-data wait or field re-confirmation. */
    BREATH_REASON_IDLE,            /**< "idle": print is not active, or the bed is below the filter trigger. */
    BREATH_REASON_BED_LOW,         /**< "bed_low": bed is below the heater trigger. */
    BREATH_REASON_REARM,           /**< "rearm": job-specific Auto block needs an explicit re-arm. */
    BREATH_REASON_BELOW_HEAT,      /**< "below_heat": filter demand active, heating not eligible. */
    BREATH_REASON_MATERIAL_OFF,    /**< "material_off": class policy does not heat. */
    BREATH_REASON_MATERIAL_UNKNOWN,/**< "material_unknown": material is unknown, filter only. */
    BREATH_REASON_OLD_RELAY,       /**< "old_relay": revision-3 sender has no material data. */
    BREATH_REASON_UNCONFIRMED,     /**< "unconfirmed": active material not confirmed. */
    BREATH_REASON_JOB_LOCK,        /**< "job_lock": filter-only class was seen in this job. */
    BREATH_REASON_TARGET_ZERO,     /**< "target_zero": shared or effective target is zero. */
    BREATH_REASON_RISING,          /**< "rising": heating to target. */
    BREATH_REASON_PAUSE,           /**< "pause": printer paused. */
    BREATH_REASON_STALE,           /**< "stale": heater-critical data is stale. */
    BREATH_REASON_ERROR,           /**< "error": printer error hold. */
    BREATH_REASON_DRY_READY,       /**< "dry_ready": Dry selected, timer not started. */
    BREATH_REASON_DRY_DONE,        /**< "dry_done": drying timer ended. */
    BREATH_REASON_PURGE,           /**< "purge": purge runs. */
    BREATH_REASON_COOLDOWN,        /**< "cooldown": cooldown runs. */
    BREATH_REASON_UPDATE,          /**< "update": OTA admission closed. */
    BREATH_REASON_COUNT            /**< Number of reason codes. */
} breath_op_reason_t;

/** Inhibit codes. Not latched. The wire names are the frozen UI strings of UI contract 7.2. */
typedef enum {
    BREATH_INHIBIT_CODE_NONE = 0,   /**< "none": no inhibit. */
    BREATH_INHIBIT_CODE_NOT_READY,  /**< "not_ready": the safety slice is not integrated yet. */
    BREATH_INHIBIT_CODE_SENSOR,     /**< "sensor": open, short, ADC, or bound sensor problem. */
    BREATH_INHIBIT_CODE_STRAP,      /**< "strap": invalid reference strap. */
    BREATH_INHIBIT_CODE_TIMER,      /**< "timer": hardware deadline timer missing. */
    BREATH_INHIBIT_CODE_LINK,       /**< "link": printer link problem. */
    BREATH_INHIBIT_CODE_STALE,      /**< "stale": heater-critical field age reached the bound. */
    BREATH_INHIBIT_CODE_RECONNECT,  /**< "reconnect": healthy-data wait. */
    BREATH_INHIBIT_CODE_PAUSE,      /**< "pause": printer pause. */
    BREATH_INHIBIT_CODE_ERROR,      /**< "error": printer error. */
    BREATH_INHIBIT_CODE_REARM,      /**< "rearm": explicit re-arm needed. */
    BREATH_INHIBIT_CODE_DRY_DONE,   /**< "dry_done": drying deadline. */
    BREATH_INHIBIT_CODE_UPDATE,     /**< "update": OTA. */
    BREATH_INHIBIT_CODE_MATERIAL_OFF,     /**< "material_off". */
    BREATH_INHIBIT_CODE_MATERIAL_UNKNOWN, /**< "material_unknown". */
    BREATH_INHIBIT_CODE_OLD_RELAY,        /**< "old_relay". */
    BREATH_INHIBIT_CODE_UNCONFIRMED,      /**< "unconfirmed". */
    BREATH_INHIBIT_CODE_JOB_LOCK,         /**< "job_lock". */
    BREATH_INHIBIT_CODE_TARGET_ZERO,      /**< "target_zero". */
    BREATH_INHIBIT_CODE_NO_PRINTER,       /**< "no_printer". */
    BREATH_INHIBIT_CODE_COUNT             /**< Number of inhibit codes. */
} breath_inhibit_code_t;

/** Latched fault codes. The wire names are the frozen UI strings of UI contract 7.2 and amendment U9. */
typedef enum {
    BREATH_FAULT_CODE_NONE = 0,       /**< "none": no latched fault. */
    BREATH_FAULT_SENSOR_OPEN,         /**< "sensor_open". */
    BREATH_FAULT_SENSOR_SHORT,        /**< "sensor_short". */
    BREATH_FAULT_SENSOR_ADC,          /**< "sensor_adc": ADC, calibration, or conversion error. */
    BREATH_FAULT_STALE,               /**< "stale": sample set age. */
    BREATH_FAULT_LEASE,               /**< "lease": heater lease expired. */
    BREATH_FAULT_DRIVER,              /**< "driver": output-driver failure. */
    BREATH_FAULT_OWNER,               /**< "owner": boot or output-owner failure. */
    BREATH_FAULT_COUNT                /**< Number of fault codes. */
} breath_fault_code_t;

/** LED indication. The wire names are the frozen UI strings of amendment U2. */
typedef enum {
    BREATH_LED_OFF = 0,  /**< "off". */
    BREATH_LED_ON,       /**< "on". */
    BREATH_LED_BLINK1,   /**< "blink1": 1 Hz, 50 percent duty. */
    BREATH_LED_BLINK2,   /**< "blink2": 2 Hz, 50 percent duty. */
    BREATH_LED_STATE_COUNT /**< Number of LED states. */
} breath_led_state_t;

/** Source of the effective target. */
typedef enum {
    BREATH_TARGET_NONE = 0, /**< "none": no target. */
    BREATH_TARGET_SHARED,   /**< "shared": On uses the shared target. */
    BREATH_TARGET_CLASS,    /**< "class": Auto caps the class target. */
    BREATH_TARGET_DRY       /**< "dry": Dry preset or custom target. */
} breath_target_source_t;

/** Material classes, in the frozen policy order. */
typedef enum {
    BREATH_CLASS_PLA = 0, /**< PLA and PLA blends. */
    BREATH_CLASS_PETG,    /**< PETG and PCTG. */
    BREATH_CLASS_TPU,     /**< TPU and TPE. */
    BREATH_CLASS_ABS,     /**< ABS and filled ABS. */
    BREATH_CLASS_ASA,     /**< ASA and filled ASA. */
    BREATH_CLASS_PC,      /**< PC and filled PC. */
    BREATH_CLASS_PA,      /**< PA, nylon, and filled PA. */
    BREATH_CLASS_OTHER    /**< Other or unknown material. */
} breath_material_class_t;

/** Material metadata condition (amendment U5). */
typedef enum {
    BREATH_META_OK = 0,   /**< "ok": current metadata is confirmed. */
    BREATH_META_MISSING,  /**< "missing": the following relay is a revision-3 sender. */
    BREATH_META_UNKNOWN,  /**< "unknown": metadata is absent or malformed. */
    BREATH_META_NONE,     /**< "none": no printer or no material. */
    BREATH_META_UNCONFIRMED, /**< "unconfirmed": waiting for active-material confirmation. */
    BREATH_META_OLD_RELAY /**< "old_relay": the followed relay is a revision-3 sender. */
} breath_material_meta_t;

/** Drying preset. */
typedef enum {
    BREATH_DRY_PLA = 0, /**< "pla": 55 C, 12 h. */
    BREATH_DRY_PETG,    /**< "petg": 60 C, 12 h. */
    BREATH_DRY_CUSTOM   /**< "custom": 40-60 C, 1-99 h. */
} breath_dry_preset_t;

/**
 * One validated change request from any protocol. A have_ flag marks a present member. It lives here, not in
 * breath_change.h, because one owner request carries the whole change.
 */
typedef struct {
    bool have_target;         /**< target_c holds a requested shared target. */
    int target_c;             /**< Shared target in degrees C. */
    bool have_filter_trig;    /**< filter_trig_c holds a requested filter trigger. */
    int filter_trig_c;        /**< Filter trigger in degrees C. */
    bool have_heat_trig;      /**< heat_trig_c holds a requested heater trigger. */
    int heat_trig_c;          /**< Heater trigger in degrees C. */
    bool have_preset;         /**< preset holds a requested drying preset. */
    breath_dry_preset_t preset; /**< Drying preset. */
    bool have_custom_c;       /**< custom_c holds a requested custom drying target. */
    int custom_c;             /**< Custom drying target in degrees C. */
    bool have_custom_h;       /**< custom_h holds a requested custom drying time. */
    int custom_h;             /**< Custom drying time in hours. */
    bool have_purge;          /**< purge_s holds a requested purge time. */
    int purge_s;              /**< Purge time in seconds. */
    bool have_filter_life;    /**< filter_life_h holds a requested filter life. */
    int filter_life_h;        /**< Filter life in hours. */
    bool have_mode;           /**< mode holds a requested mode. */
    breath_mode_t mode;       /**< Requested mode. */
    bool have_enable;         /**< enable holds a requested enabled state. */
    bool enable;              /**< Requested enabled state. */
    bool rearm;               /**< Clear a job-specific Auto block. */
    bool have_running;        /**< running holds a requested drying state. */
    bool running;             /**< Requested drying state. */
    bool filter_reset;        /**< Commit a new filter baseline. */
} breath_change_t;

/** Owner request kind. */
typedef enum {
    BREATH_CMD_NONE = 0,        /**< No command. */
    BREATH_CMD_MODE,            /**< Select and enable one mode. Builds only inside a change. */
    BREATH_CMD_ENABLE,          /**< On true enables, on false stops. Builds only inside a change. */
    BREATH_CMD_DRYING_START,    /**< Start the Dry timer. Builds only inside a change. */
    BREATH_CMD_DRYING_STOP,     /**< Stop the Dry session. Builds only inside a change. */
    BREATH_CMD_FILTER_RESET,    /**< Commit a new filter baseline. Builds only inside a change. */
    BREATH_CMD_CHANGE           /**< Apply one whole breath_change_t, or refuse it and apply nothing. */
} breath_cmd_kind_t;

/** One request from the web API. */
typedef struct {
    breath_cmd_kind_t cmd;      /**< Request kind. */
    breath_mode_t mode;         /**< Requested public mode for BREATH_CMD_MODE. */
    bool enable;                /**< Requested enabled state for BREATH_CMD_ENABLE. */
    bool rearm;                 /**< Re-arm a job-specific Auto block for BREATH_CMD_MODE. */
    breath_change_t change;     /**< Whole validated change for BREATH_CMD_CHANGE. */
} breath_request_t;

/** Kind of the active spool. */
typedef enum {
    BREATH_TRAY_NONE = 0, /**< No active tray. */
    BREATH_TRAY_AMS,      /**< An AMS unit and slot. */
    BREATH_TRAY_EXT       /**< The external spool. */
} breath_tray_kind_t;

/** Presence state of one heater-critical printer field. */
typedef enum {
    BREATH_FIELD_FRESH = 0, /**< "fresh": present and within its age bound. */
    BREATH_FIELD_STALE,     /**< "stale": present but older than its bound. */
    BREATH_FIELD_MISSING,   /**< "missing": absent from the report. */
    BREATH_FIELD_UNCONFIRMED /**< "unconfirmed": present, but not confirmed for this session. */
} breath_field_state_t;

/** Returns the frozen wire name of an operating state. */
const char *breath_op_name(breath_op_state_t op);
/** Returns the frozen wire name of an operating reason. */
const char *breath_reason_name(breath_op_reason_t reason);
/** Returns the frozen wire name of an inhibit code, or NULL for NONE. */
const char *breath_inhibit_name(breath_inhibit_code_t inhibit);
/** Returns the frozen wire name of a fault code, or NULL for NONE. */
const char *breath_fault_name(breath_fault_code_t fault);
/** Returns the frozen wire name of an LED state. */
const char *breath_led_name(breath_led_state_t led);
/** Returns the frozen wire name of a target source. */
const char *breath_target_source_name(breath_target_source_t source);
/** Returns the frozen wire name of a material class. */
const char *breath_class_name(breath_material_class_t cls);
/** Returns the frozen wire name of a drying preset. */
const char *breath_dry_preset_name(breath_dry_preset_t preset);
/** Returns the frozen wire name of a material metadata condition. */
const char *breath_meta_name(breath_material_meta_t meta);
/** Returns the frozen wire name of a printer field state. */
const char *breath_field_state_name(breath_field_state_t state);

/** One sensor channel as the pure logic sees it. */
typedef struct {
    bool valid;                 /**< The calibrated value is usable for regulation. */
    bool raw_valid;             /**< raw_c holds a value. */
    bool calibrated_valid;      /**< c holds a calibrated value. */
    double raw_c;               /**< Unadjusted estimate in degrees C. */
    double c;                   /**< Calibrated temperature in degrees C. */
    double guard_c;             /**< max(raw_c, c): a negative offset never weakens a cutoff. */
    uint32_t age_ms;            /**< Age of the sample set in milliseconds. */
    breath_ntc_fault_t fault;   /**< Conversion fault of the channel. */
    breath_table_range_t table_range; /**< Position inside the resistance table. */
} breath_sensor_view_t;

/** Presence and age of one printer field. */
typedef struct {
    breath_field_state_t state; /**< Presence state. */
    uint32_t age_s;             /**< Age in seconds, 0 when not present. */
} breath_printer_field_t;

/**
 * Folds the printer error flag, the warning flag, and the Failed phase into the single heater-interlock error of
 * system contract 2.6 (finding F7). A missing phase presence is not an error; the hold stage covers it.
 */
static inline bool breath_printer_interlock_error(bool error, bool warning, bool phase_failed)
{
    return error || warning || phase_failed;
}

/** One printer snapshot reduced to the values that pure Breath logic may use (system contract 5). */
typedef struct {
    bool bound;                  /**< A printer binding exists. */
    bool live;                   /**< Link is live and the report is younger than BREATH_PRINTER_STALE_S. */
    bool paused;                 /**< Phase is paused. */
    bool job_active;             /**< Phase is Preparing or Printing. */
    bool error;                  /**< Printer error, print_error, or non-informational HMS fault. */
    uint32_t job_gen;            /**< Job generation of the printer snapshot. */
    char job[64];                /**< Job or file name, empty when unknown. */
    char stage_text[24];         /**< Stage text for display. */
    float bed_c;                 /**< Measured bed temperature, NAN when unknown. */
    float bed_target_c;          /**< Bed target, NAN when unknown. */
    float nozzle_c;              /**< Nozzle temperature, NAN when unknown. */
    float nozzle_target_c;       /**< Nozzle target, NAN when unknown. */
    breath_tray_kind_t tray_kind;/**< Active spool kind. */
    int16_t tray_ams;            /**< AMS unit, -1 when not an AMS tray. */
    int16_t tray_slot;           /**< Tray slot, -1 when not an AMS tray. */
    char material[BREATH_MATERIAL_LEN]; /**< Resolved active material string, empty when unknown. */
    bool chamber_valid;          /**< chamber_c holds the printer-reported value. */
    float chamber_c;             /**< Printer chamber temperature for comparison only. */
    bool relay_follow;           /**< This device follows another Panda device. */
    bool relay_rev_valid;        /**< relay_rev holds a peer protocol revision. */
    uint8_t relay_rev;           /**< Peer relay protocol revision. */
    char relay_ip[16];           /**< Source device IPv4 address, empty when direct or unknown. */
    breath_material_meta_t meta; /**< Material metadata condition. */
    breath_printer_field_t phase;   /**< Phase presence and age. */
    breath_printer_field_t bed;     /**< Bed temperature presence and age. */
    breath_printer_field_t tray;    /**< Active tray presence and age. */
    breath_printer_field_t material_field; /**< Material presence and age. */
} breath_printer_view_t;

/** Policy of one material class. */
typedef struct {
    bool heat;        /**< The class permits heating. */
    int8_t target_c;  /**< Class target in degrees C, 30-60. */
} breath_class_policy_t;

/** Drying settings. */
typedef struct {
    breath_dry_preset_t preset; /**< Selected preset. */
    int8_t custom_c;            /**< Custom target in degrees C, 40-60. */
    uint8_t custom_h;           /**< Custom time in hours, 0-99; start is refused at 0. */
} breath_dry_settings_t;

/** Heater settings, persisted in the core settings record (system contract 7.1). */
typedef struct {
    uint16_t version;            /**< Heater settings schema version, 1. */
    int8_t target_c;             /**< Shared target in degrees C, 0-60. */
    int8_t filter_trig_c;        /**< Measured-bed filter trigger, 0-120. */
    int8_t heat_trig_c;          /**< Measured-bed heater trigger, 0-120. */
    breath_dry_settings_t dry;   /**< Drying preset and custom values. */
    breath_class_policy_t classes[BREATH_MATERIAL_CLASS_COUNT]; /**< Class policy table. */
    uint16_t purge_s;            /**< Purge time in seconds, 0-1800. */
    uint16_t filter_life_h;      /**< Filter life in hours, 1-5000. */
    float off_chamber_c;         /**< Chamber calibration offset in degrees C, -5 to +5. */
    float off_element_c;         /**< Element calibration offset in degrees C, -5 to +5. */
} breath_settings_t;

/** Effective target and its source. */
typedef struct {
    bool valid;                  /**< eff_c holds a target. */
    int16_t eff_c;               /**< Effective target in degrees C. */
    breath_target_source_t src;  /**< Source of the effective target. */
    bool class_valid;            /**< class_c holds a class target. */
    int16_t class_c;             /**< Selected class target in degrees C. */
} breath_target_view_t;

/** Drying state. */
typedef struct {
    int16_t target_c;           /**< Drying target in degrees C. */
    bool running;               /**< The timer runs. */
    bool have_left;             /**< left_s holds a value. */
    uint32_t left_s;            /**< Seconds left. */
    bool have_total;            /**< total_s holds a value. */
    uint32_t total_s;           /**< Total duration in seconds. */
} breath_dry_view_t;

/** Material and policy state. */
typedef struct {
    char name[BREATH_MATERIAL_LEN]; /**< Resolved material name, empty when unknown. */
    breath_material_class_t cls;    /**< Class of the active material. */
    bool heat;                      /**< The policy permits heating. */
    int16_t cls_target_c;           /**< Class target in degrees C. */
    uint8_t job_count;              /**< Number of classes seen in this job. */
    breath_material_class_t job[BREATH_MATERIAL_CLASS_COUNT]; /**< Classes seen in this job. */
    bool job_lock;                  /**< A filter-only class was seen in this job. */
    breath_material_meta_t meta;    /**< Metadata condition. */
} breath_material_view_t;

/** Filter usage state. */
typedef struct {
    bool used_valid;      /**< used_h holds a value. */
    float used_h;         /**< Used hours with 0.1 h resolution. */
    bool left_valid;      /**< left_h holds a value. */
    float left_h;         /**< Remaining hours. */
    bool due;             /**< Replacement is due: used at or above the life. */
    bool persist_ok;      /**< The latest record commit succeeded. */
} breath_filter_view_t;

/** Fault latch state. */
typedef struct {
    bool latched;                 /**< A fault is latched. */
    breath_fault_code_t code;     /**< Latched fault code. */
    bool have_seq;                /**< seq holds a value. */
    uint32_t seq;                 /**< Fault sequence. */
} breath_fault_view_t;

/** One one-second graph point. Temperatures are deci-degrees; BREATH_DECI_INVALID is a gap. */
typedef struct {
    uint32_t s;      /**< Sequence number. */
    int16_t c;       /**< Chamber temperature in 0.1 C. */
    int16_t e;       /**< Element temperature in 0.1 C. */
    int16_t t;       /**< Effective target in 0.1 C. */
    uint8_t f;       /**< Bit 0 heater applied, bit 1 blower applied. */
} breath_point_t;

/** One persisted fault record (system contract 7.2, amendment U8). */
typedef struct {
    uint32_t seq;               /**< Fault sequence. */
    breath_fault_code_t code;   /**< Fault code. */
    uint32_t boot_id;           /**< Boot identifier. */
    uint32_t uptime_s;          /**< Uptime in seconds at the fault. */
    breath_mode_t mode;         /**< Mode at the fault. */
    int16_t target_c;           /**< Target in degrees C at the fault. */
    int16_t chamber_dc;         /**< Chamber temperature in 0.1 C, BREATH_DECI_INVALID when invalid. */
    int16_t element_dc;         /**< Element temperature in 0.1 C, BREATH_DECI_INVALID when invalid. */
    bool chamber_ok;            /**< chamber_dc is valid. */
    bool element_ok;            /**< element_dc is valid. */
    bool heater_on;             /**< Heater command at the fault. */
    bool blower_on;             /**< Blower command at the fault. */
} breath_fault_entry_t;

/** Applied native snapshot. The owner copies it; the web and HA layers render it without module locks. */
typedef struct {
    breath_mode_t mode;          /**< Current public mode, off while disabled. */
    breath_mode_t selected;      /**< Selected mode kept while off. */
    bool enabled;                /**< Operator enabled state. */
    breath_op_state_t op;        /**< Operating state. */
    breath_op_reason_t reason;   /**< Operating reason. */
    bool have_inhibit;           /**< inhibit holds a code. */
    breath_inhibit_code_t inhibit; /**< First inhibit code. */
    breath_target_view_t target; /**< Effective target and source. */
    breath_sensor_view_t chamber;/**< Chamber channel. */
    breath_sensor_view_t element;/**< Element channel. */
    bool heater_on;              /**< Applied heater command. */
    bool blower_on;              /**< Applied blower command. */
    breath_dry_view_t dry;       /**< Drying state. */
    bool have_purge_left;        /**< purge_left_s holds a value. */
    uint32_t purge_left_s;       /**< Purge seconds left. */
    bool have_cool;              /**< cool_s holds a value. */
    uint32_t cool_s;             /**< Cooldown seconds elapsed. */
    breath_material_view_t material; /**< Material and policy. */
    breath_filter_view_t filter; /**< Filter usage. */
    breath_fault_view_t fault;   /**< Fault latch. */
    breath_led_state_t leds[BREATH_LED_COUNT_MASK]; /**< Auto, On, Dry, Power indications. */
    bool relay_rev_valid;        /**< relay_rev holds a peer protocol revision (amendment U5). */
    uint8_t relay_rev;           /**< Peer relay protocol revision. */
    uint32_t boot_id;            /**< Boot identifier. */
    uint32_t seq;                /**< Sequence number of point. */
    breath_point_t point;        /**< Latest graph point. */
} breath_snapshot_t;

/** Builds a result from a status and a reason. */
static inline breath_result_t breath_result_make(breath_status_t status, breath_reason_t reason)
{
    breath_result_t result = {.status = status, .reason = reason}; /**< Result under construction. */

    return result;
}
