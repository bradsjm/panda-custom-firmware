/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Breath types: ADC inputs, NTC samples, requests, results, owner effects, output snapshots, inventory
 * records, the full GET /api/probe snapshot, and the frozen native heater contract. This is a pure header: it
 * includes only the standard C headers that the host suites also use and the pure breath_board.h. No ESP-IDF and
 * no cJSON type appears here.
 * Owner: Breath product. Contract: system-contract.md sections 2, 3, 5, 7, and 10.2; UI contract 2.0, 3.3, 7.2.
 * Probe schema: contract.md section 7.1.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "breath_board.h"

/** Schema version of the GET /api/probe document. */
#define BREATH_PROBE_SCHEMA_VERSION 1
/** Product name in /api/info and the probe report. */
#define BREATH_PRODUCT_NAME "Panda Breath"
/** Family name in /api/info and the probe report. */
#define BREATH_FAMILY_NAME "heater"
/** ESP-IDF project name of this firmware. */
#define BREATH_PROJECT_NAME "panda_breath_open"
/** Probe route served by the core in the heater build. */
#define BREATH_PROBE_ROUTE "/api/probe"
/** Conversion model label of the estimated temperatures. */
#define BREATH_CONVERSION_MODEL "dragonbreath_table_estimate"
/** Evidence label of the NTC roles. */
#define BREATH_ADC_ROLE_EVIDENCE "observed"
/** Evidence label of the zero-cross edge. */
#define BREATH_ZC_EDGE_NAME "rising"
/** Bootloader rollback state that this firmware can establish. */
#define BREATH_BOOTLOADER_ROLLBACK "unknown"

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

/** One request kind of POST /api/command. */
typedef enum {
    BREATH_REQUEST_NONE = 0, /**< No request. */
    BREATH_REQUEST_LED,      /**< Timed single-LED test. */
    BREATH_REQUEST_BLOWER,   /**< Timed blower on, or an ordinary blower off. */
    BREATH_REQUEST_HEATER,   /**< One heater pulse with a forced blower pre-run and post-run. */
    BREATH_REQUEST_STOP      /**< Stop the heater and the LEDs, preserving a required post-run. */
} breath_request_kind_t;

/** HTTP status class of one probe command. */
typedef enum {
    BREATH_STATUS_OK = 200,           /**< Completed action. */
    BREATH_STATUS_STARTED = 202,      /**< Timed test started. */
    BREATH_STATUS_BAD_REQUEST = 400,  /**< Malformed arguments. */
    BREATH_STATUS_UNKNOWN = 404,      /**< Unknown command. */
    BREATH_STATUS_CONFLICT = 409,     /**< Active test, consumed pulse, inhibit, locked, or OTA. */
    BREATH_STATUS_UNAVAILABLE = 503   /**< Owner, queue, deadline, watchdog, or driver unavailable. */
} breath_status_t;

/** Detailed result reason behind a status. */
typedef enum {
    BREATH_REASON_NONE = 0,             /**< No reason. */
    BREATH_REASON_STARTED,              /**< A timed test started. */
    BREATH_REASON_COMPLETED,            /**< The action completed. */
    BREATH_REASON_ALREADY_OFF,          /**< The requested output was already off. */
    BREATH_REASON_ACTIVE_TEST,          /**< Another output test or a forced post-run is active. */
    BREATH_REASON_PULSE_CONSUMED,       /**< The single pulse allowance of this boot is used. */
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
    BREATH_REASON_STOP_REQUESTED        /**< An operator stop ended the test. */
} breath_reason_t;

/** Result of one admission or request. */
typedef struct {
    breath_status_t status; /**< HTTP status class. */
    breath_reason_t reason; /**< Detailed reason. */
} breath_result_t;

/** Reason that ended the last test or stopped the last output. */
typedef enum {
    BREATH_STOP_NONE = 0,  /**< No test has stopped. */
    BREATH_STOP_COMPLETE,  /**< The requested duration elapsed. */
    BREATH_STOP_OPERATOR,  /**< An explicit stop request. */
    BREATH_STOP_OTA,       /**< An OTA upload started. */
    BREATH_STOP_ELEMENT_HOT, /**< The estimated element temperature reached the cutoff. */
    BREATH_STOP_SENSOR_FAULT, /**< Open, short, read, calibration, or conversion fault. */
    BREATH_STOP_STALE_SAMPLE, /**< The sample set reached the staleness bound. */
    BREATH_STOP_DEADLINE,     /**< The hardware deadline ended a test. */
    BREATH_STOP_DRIVER_FAULT, /**< An output driver reported a fault. */
    BREATH_STOP_WATCHDOG,     /**< The owner task watchdog is not available. */
    BREATH_STOP_SHUTDOWN,     /**< The product shut down. */
    BREATH_STOP_TARGET        /**< The hotter estimate reached the requested target. A normal completion. */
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
    BREATH_INHIBIT_PULSE_CONSUMED,    /**< The single pulse allowance is used. */
    BREATH_INHIBIT_TEST_ACTIVE,       /**< Another test or a post-run is active. */
    BREATH_INHIBIT_SENSOR             /**< A thermistor fault or the cutoff inhibits heating. */
} breath_inhibit_t;

/** State of the single output owner. */
typedef enum {
    BREATH_OUTPUT_IDLE = 0,     /**< No test runs. */
    BREATH_OUTPUT_LED,          /**< One LED is on. */
    BREATH_OUTPUT_BLOWER,       /**< The blower runs for its own test. */
    BREATH_OUTPUT_HEATER_PRERUN,/**< The blower pre-run before a pulse. */
    BREATH_OUTPUT_HEATER_PULSE, /**< The heater pulse runs. */
    BREATH_OUTPUT_HEATER_POSTRUN,/**< The forced blower post-run after a pulse. */
    BREATH_OUTPUT_LOCKED        /**< A fault ended a pulse; heating stays refused. */
} breath_output_state_t;

/** Kind of the last or running test. */
typedef enum {
    BREATH_TEST_NONE = 0, /**< No test. */
    BREATH_TEST_LED,      /**< LED test. */
    BREATH_TEST_BLOWER,   /**< Blower test. */
    BREATH_TEST_HEATER    /**< Heater pulse test. */
} breath_test_kind_t;

/** Outcome of the last or running test. */
typedef enum {
    BREATH_OUTCOME_RUNNING = 0, /**< The test runs. */
    BREATH_OUTCOME_COMPLETE,    /**< The test completed. */
    BREATH_OUTCOME_ABORTED      /**< The test was aborted. */
} breath_outcome_t;

/** Complete classification of one NVS value. */
typedef enum {
    BREATH_POLICY_LENGTH_ONLY = 0, /**< Report the type and the length only. */
    BREATH_POLICY_HEX             /**< Report the four allowlisted bytes as hex. */
} breath_value_policy_t;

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

/** Native command kind. A probe test uses BREATH_CMD_NONE and breath_request_kind_t. */
typedef enum {
    BREATH_CMD_NONE = 0,        /**< No native command: a probe test request. */
    BREATH_CMD_MODE,            /**< heater_mode: select and enable one mode. */
    BREATH_CMD_ENABLE,          /**< heater_enable: on true enables, on false stops. */
    BREATH_CMD_DRYING_START,    /**< drying_start: start the Dry timer. */
    BREATH_CMD_DRYING_STOP,     /**< drying_stop: stop the Dry session. */
    BREATH_CMD_FILTER_RESET,    /**< filter_reset: commit a new filter baseline. */
    BREATH_CMD_FAULT_CLEAR,     /**< fault_clear: clear the latched fault when the preconditions hold. */
    BREATH_CMD_PRINTER_SCAN,    /**< Shared printer scan. */
    BREATH_CMD_PRINTER_REFRESH, /**< Request a full printer report. */
    BREATH_CMD_PRINTER_DISCONNECT /**< Remove the printer binding through the shared settings path. */
} breath_cmd_kind_t;

/** One request from the web API or a test. */
typedef struct {
    breath_request_kind_t kind; /**< Request kind. */
    int gpio;                   /**< Selected LED GPIO for BREATH_REQUEST_LED. */
    uint32_t duration_ms;       /**< Requested duration for a timed test. */
    bool on;                    /**< Requested level for BREATH_REQUEST_BLOWER. */
    uint32_t target_c;          /**< Heater target in degrees C: the pulse ends when the hotter estimate reaches it. 0 for none. */
    breath_cmd_kind_t cmd;      /**< Native command kind. BREATH_CMD_NONE for a probe test request. Slice C executes it. */
    breath_mode_t mode;         /**< Requested public mode for BREATH_CMD_MODE. */
    bool enable;                /**< Requested enabled state for BREATH_CMD_ENABLE. */
    bool rearm;                 /**< Re-arm a job-specific Auto block for BREATH_CMD_MODE. */
    bool ack;                   /**< Welded-relay mains acknowledgement for BREATH_CMD_FAULT_CLEAR. */
} breath_request_t;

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
    bool test_started;            /**< True on the transition into a test. */
    bool test_ended;              /**< True on the transition out of a test. */
    breath_test_kind_t test_kind; /**< Kind of the started or ended test. */
    breath_stop_reason_t stop_reason; /**< Reason of an ended test. */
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

/** One test record of the output snapshot. */
typedef struct {
    breath_test_kind_t kind;      /**< Test kind. */
    uint32_t requested_ms;        /**< Requested duration. */
    uint64_t started_us;          /**< Start time in the esp_timer time base. */
    uint64_t heater_on_us;        /**< First heater-on time, 0 when the heater never turned on. */
    bool have_heater_off;         /**< True when heater_off_us is valid. */
    uint64_t heater_off_us;       /**< Last heater-off time. */
    bool have_ended;              /**< True when ended_us is valid. */
    uint64_t ended_us;            /**< End time. */
    breath_outcome_t outcome;     /**< Running, complete, or aborted. */
    breath_stop_reason_t stop_reason; /**< Reason of a stop or an abort. */
    bool have_element_peak;       /**< True when element_peak_estimate_c is valid. */
    double element_peak_estimate_c; /**< Hottest element estimate seen while the heater was on. */
} breath_test_report_t;

/** One coherent output-owner snapshot. */
typedef struct {
    breath_output_state_t state;  /**< Owner state. */
    bool heater_commanded_on;     /**< True while the heater level is high. */
    bool blower_commanded_on;     /**< True while the blower level is high. */
    int8_t led_gpio;              /**< Selected LED GPIO, -1 for none. */
    bool heater_pulse_consumed;   /**< True after the single pulse was used. */
    bool heater_admission_ready;  /**< True when a pulse request would be admitted now. */
    breath_inhibit_t heater_inhibit; /**< First reason that blocks a pulse. */
    uint32_t heater_remaining_ms; /**< Pulse time left in milliseconds, 0 when not pulsing. */
    uint32_t blower_remaining_ms; /**< Blower time left in milliseconds, 0 when off. */
    uint32_t test_sequence;       /**< Number of started tests since boot. */
    breath_stop_reason_t last_stop_reason; /**< Reason of the latest stop. */
    bool have_last_test;          /**< True when last_test is valid. */
    breath_test_report_t last_test; /**< Running or latest test. */
} breath_output_snapshot_t;

/** GPIO18 state captured at application entry, before the output latch or direction setup. */
typedef struct {
    bool input_enabled_at_entry;      /**< Input sensing was enabled when app_main started. */
    uint8_t raw_input_bit_at_entry;   /**< Input-register bit before any change. */
    bool have_input_level;            /**< True when the level was sampled after enabling input sensing. */
    uint8_t input_level_before_output_setup; /**< Sampled level before output setup. */
    uint8_t configured_off_level;     /**< Level written before the pin became an output. */
    uint8_t active_level;             /**< Level that requests heat. */
} breath_gpio18_entry_t;

/** Bootloader image-header facts read at flash offset zero. */
typedef struct {
    bool have_raw;                 /**< True when the 24 header bytes were read. */
    uint8_t raw[BREATH_BOOTLOADER_HEADER_LEN]; /**< Raw header bytes. */
    int magic;                     /**< Image magic, -1 when unknown. */
    bool have_chip_id;             /**< True when chip_id is valid. */
    uint16_t chip_id;              /**< Image chip id. */
    bool have_min_revision;        /**< True when min_revision is valid. */
    uint16_t min_revision;         /**< Minimum chip revision, full value. */
    bool have_max_revision;        /**< True when max_revision is valid. */
    uint16_t max_revision;         /**< Maximum chip revision, full value. */
    bool plain;                    /**< True when the header magic is the plain-image magic. */
    bool encrypted;                /**< True when the header magic is the encrypted-image magic. */
    char error[48];                /**< Read error, empty when none. */
} breath_bootloader_t;

/** Security state that the report reads from the eFuse and the bootloader flags. */
typedef struct {
    bool secure_boot;             /**< Secure boot is enabled. */
    bool flash_encryption;        /**< Flash encryption is enabled. */
    bool dis_download_mode;       /**< The download-mode disable eFuse is set. */
    bool security_download_enabled; /**< The security-download eFuse is set. */
} breath_security_t;

/** One otadata entry. */
typedef struct {
    bool have_raw;                                     /**< True when the entry bytes were read. */
    uint8_t raw[BREATH_OTADATA_ENTRY_LEN];             /**< Raw entry bytes. */
    bool have_sequence;                                /**< True when sequence is valid. */
    uint32_t sequence;                                 /**< ota_seq value. */
    bool have_state;                                   /**< True when state is valid. */
    uint32_t state;                                    /**< ota_state value. */
    bool have_valid;                                   /**< True when valid is valid. */
    bool valid;                                        /**< Bootloader validity of the entry. */
    char error[48];                                    /**< Read error, empty when none. */
} breath_otadata_entry_t;

/** Both otadata entries. */
typedef struct {
    bool present;                 /**< The otadata partition exists. */
    char error[48];               /**< Partition or read error, empty when none. */
    uint8_t count;                /**< Number of entries in entries. */
    breath_otadata_entry_t entries[2]; /**< Entry records. */
} breath_otadata_t;

/** One partition-table row. */
typedef struct {
    char label[BREATH_PARTITION_LABEL_LEN]; /**< Partition label. */
    uint8_t type;                           /**< Partition type. */
    uint8_t subtype;                        /**< Partition subtype. */
    uint32_t offset;                        /**< Flash offset. */
    uint32_t size;                          /**< Size in bytes. */
    bool encrypted;                         /**< Encrypted flag. */
} breath_partition_entry_t;

/** The partition-table sector. */
typedef struct {
    uint32_t offset;            /**< Sector offset. */
    uint32_t length;            /**< Sector length. */
    bool have_raw;              /**< True when raw holds the sector. */
    uint8_t raw[BREATH_PARTITION_TABLE_LEN]; /**< Raw sector bytes. */
    int matches_expected;       /**< 1 matches the documented table, 0 differs, -1 unknown. */
    char error[48];             /**< Read error, empty when none. */
    uint8_t count;              /**< Number of entries in entries. */
    breath_partition_entry_t entries[BREATH_PARTITION_MAX]; /**< Parsed rows. */
} breath_partition_table_t;

/** One stock app_nvs record, read without a credential value. */
typedef struct {
    char key[BREATH_NVS_KEY_LEN];            /**< NVS key. */
    char type[8];                            /**< NVS type name. */
    bool have_size;                          /**< True when size_bytes is valid. */
    size_t size_bytes;                       /**< Stored size in bytes. */
    bool have_value;                         /**< True when value holds bytes. */
    uint8_t value[BREATH_NVS_VALUE_MAX];     /**< Allowlisted value bytes. */
    uint8_t value_len;                       /**< Number of bytes in value. */
    breath_value_policy_t value_policy;      /**< Hex or length-only policy. */
    char error[48];                          /**< Read error, empty when none. */
} breath_nvs_record_t;

/** The stock app_nvs namespace, read only. */
typedef struct {
    char error[48];                          /**< Namespace open error, empty when none. */
    bool truncated;                          /**< True when more than BREATH_NVS_KEYS_MAX keys exist. */
    uint8_t count;                           /**< Number of records in records. */
    breath_nvs_record_t records[BREATH_NVS_KEYS_MAX]; /**< Records. */
} breath_stock_nvs_t;

/** Reference-resistor strap test result. */
typedef struct {
    uint8_t pull_up_levels[BREATH_STRAP_SAMPLES];   /**< Samples with the pull-up. */
    uint8_t pull_down_levels[BREATH_STRAP_SAMPLES]; /**< Samples with the pull-down. */
    breath_strap_class_t classification;            /**< Class of the sample sets. */
    bool have_reference;                            /**< True when inferred_reference_ohm is valid. */
    uint32_t inferred_reference_ohm;                /**< 33 kOhm, 82 kOhm, or 0 when none. */
    char error[40];                                 /**< Test error, empty when none. */
} breath_strap_report_t;

/** One button counter record. */
typedef struct {
    int gpio;                    /**< Button GPIO. */
    int level;                   /**< Level at the last snapshot, 0 or 1. */
    bool active_low;             /**< The button is active low. */
    uint32_t rising_edges;       /**< Rising-edge count, saturated. */
    uint32_t falling_edges;      /**< Falling-edge count, saturated. */
    bool counter_overflow;       /**< A counter reached its limit. */
    bool have_last_edge;         /**< True when last_edge_us is valid. */
    uint64_t last_edge_us;       /**< Time of the last edge. */
} breath_button_report_t;

/** ADC report constants and both converted channels. */
typedef struct {
    uint8_t unit;                /**< ADC unit. */
    uint8_t bit_width;           /**< Resolution in bits. */
    uint8_t attenuation_db;      /**< Attenuation in dB. */
    uint32_t supply_mv_assumed;  /**< Assumed divider supply in millivolts. */
    uint32_t sample_period_ms;   /**< Configured sample period. */
    breath_ntc_sample_t channels[BREATH_ADC_CHANNEL_COUNT]; /**< Converted channels. */
} breath_adc_report_t;

/** Zero-cross accumulator. */
typedef struct {
    uint64_t last_raw_us;        /**< Time of the last raw edge. */
    uint64_t last_accepted_us;   /**< Time of the last accepted edge. */
    uint64_t raw_sum_us;         /**< Sum of raw intervals. */
    uint64_t accepted_sum_us;    /**< Sum of accepted intervals. */
    uint64_t raw_min_us;         /**< Shortest raw interval. */
    uint64_t raw_max_us;         /**< Longest raw interval. */
    uint64_t accepted_min_us;    /**< Shortest accepted interval. */
    uint64_t accepted_max_us;    /**< Longest accepted interval. */
    uint32_t raw_edges;          /**< Raw edge count, saturated. */
    uint32_t raw_periods;        /**< Raw interval count, saturated. */
    uint32_t accepted_edges;     /**< Accepted edge count, saturated. */
    uint32_t accepted_periods;   /**< Accepted interval count, saturated. */
    uint32_t rejected_close_edges; /**< Edges rejected as closer than BREATH_ZC_REJECT_BELOW_US. */
    bool have_raw_edge;          /**< True after the first raw edge. */
    bool have_accepted_edge;     /**< True after the first accepted edge. */
    bool counter_overflow;       /**< A counter reached its limit. */
} breath_zc_accum_t;

/** Zero-cross snapshot for one report. */
typedef struct {
    uint32_t raw_edges;          /**< Raw edge count. */
    uint32_t raw_periods;        /**< Raw interval count. */
    bool raw_have_period;        /**< True when the raw interval statistics are valid. */
    uint64_t raw_min_period_us;  /**< Shortest raw interval. */
    uint64_t raw_max_period_us;  /**< Longest raw interval. */
    double raw_mean_period_us;   /**< Mean raw interval. */
    double raw_edge_frequency_hz; /**< 1,000,000 / mean raw interval. */
    uint32_t accepted_edges;     /**< Accepted edge count. */
    uint32_t accepted_periods;   /**< Accepted interval count. */
    uint32_t rejected_close_edges; /**< Rejected close edges. */
    bool accepted_have_period;   /**< True when the accepted interval statistics are valid. */
    uint64_t accepted_min_period_us; /**< Shortest accepted interval. */
    uint64_t accepted_max_period_us; /**< Longest accepted interval. */
    double accepted_mean_period_us;  /**< Mean accepted interval. */
    double accepted_edge_frequency_hz; /**< 1,000,000 / mean accepted interval. */
    bool have_mains_frequency;   /**< True when the mains estimate is valid. */
    double mains_frequency_hz;   /**< Accepted frequency divided by two. */
    bool have_last_edge;         /**< True when last_edge_us is valid. */
    uint64_t last_edge_us;       /**< Time of the last raw edge. */
    bool counter_overflow;       /**< A counter reached its limit. */
} breath_zc_snapshot_t;

/** One report error entry. */
typedef struct {
    char section[16]; /**< Section name. */
    char code[40];    /**< Error code or text. */
} breath_error_entry_t;

/** Read-only boot inventory, captured once before output admission. */
typedef struct {
    char reset_reason[16];       /**< Reset reason name. */
    breath_bootloader_t bootloader; /**< Bootloader header. */
    breath_security_t security;  /**< Security flags. */
    bool have_running_slot;      /**< True when running_slot is valid. */
    char running_slot[16];       /**< Running application slot label. */
    bool have_boot_slot;         /**< True when boot_slot is valid. */
    char boot_slot[16];          /**< Boot application slot label. */
    bool have_next_update_slot;  /**< True when next_update_slot is valid. */
    char next_update_slot[16];   /**< Next update slot label. */
    bool have_running_ota_state; /**< True when running_ota_state is valid. */
    char running_ota_state[16];  /**< Running slot OTA state name. */
    breath_otadata_t otadata;    /**< Both otadata entries. */
    breath_partition_table_t partition_table; /**< Partition-table sector. */
    breath_stock_nvs_t stock_nvs; /**< Stock app_nvs records. */
    uint8_t error_count;         /**< Number of entries in errors. */
    breath_error_entry_t errors[BREATH_ERROR_MAX]; /**< Section errors. */
} breath_inventory_t;

/** Complete report snapshot. The renderer turns it into the document of contract section 7.1. */
typedef struct {
    uint64_t uptime_ms;          /**< Milliseconds since boot at the snapshot. */
    uint64_t now_us;             /**< Snapshot time in the esp_timer time base. */
    uint32_t snapshot_seq;       /**< Publication sequence. */
    bool ready;                  /**< The output owner runs. */
    bool ota_active;             /**< An OTA upload is active. */
    breath_gpio18_entry_t gpio18; /**< Entry state of GPIO18. */
    breath_inventory_t inventory; /**< Boot inventory. */
    breath_strap_report_t strap; /**< Strap test result. */
    uint8_t button_count;        /**< Number of entries in buttons. */
    breath_button_report_t buttons[BREATH_BUTTON_COUNT]; /**< Button records. */
    breath_adc_report_t adc;     /**< ADC constants and channels. */
    breath_zc_snapshot_t zero_cross; /**< Zero-cross statistics. */
    breath_output_snapshot_t outputs; /**< Output-owner snapshot. */
} breath_probe_snapshot_t;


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
/** Largest number of detector measurements in one fault record. */
#define BREATH_FAULT_MEASUREMENT_MAX 8
/** Length of one detector measurement name. */
#define BREATH_MEASUREMENT_NAME_LEN 16

/** Operating state of system contract 2.1. The wire names are the frozen UI strings. */
typedef enum {
    BREATH_OP_OFF = 0,       /**< "off". */
    BREATH_OP_AUTO_WAIT,     /**< "auto_wait". */
    BREATH_OP_FILTER,        /**< "filter". */
    BREATH_OP_PRERUN,        /**< "prerun". */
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
    BREATH_REASON_UPDATE_FAILED,   /**< "update_failed": failed update, back to off. */
    BREATH_REASON_NO_PRINTER,      /**< "no_printer": Auto needs a printer. */
    BREATH_REASON_LINK,            /**< "link": printer link is not live. */
    BREATH_REASON_RECONNECT,       /**< "reconnect": healthy-data wait or field re-confirmation. */
    BREATH_REASON_IDLE,            /**< "idle": print is not active, or the bed is below the filter trigger. */
    BREATH_REASON_BED_LOW,         /**< "bed_low": bed is below the heater trigger. */
    BREATH_REASON_REARM,           /**< "rearm": job-specific Auto block needs an explicit re-arm. */
    BREATH_REASON_CAP,             /**< "cap": session limit reached. */
    BREATH_REASON_BELOW_HEAT,      /**< "below_heat": filter demand active, heating not eligible. */
    BREATH_REASON_MATERIAL_OFF,    /**< "material_off": class policy does not heat. */
    BREATH_REASON_MATERIAL_UNKNOWN,/**< "material_unknown": material is unknown, filter only. */
    BREATH_REASON_OLD_RELAY,       /**< "old_relay": revision-3 sender has no material data. */
    BREATH_REASON_UNCONFIRMED,     /**< "unconfirmed": active material not confirmed. */
    BREATH_REASON_JOB_LOCK,        /**< "job_lock": filter-only class was seen in this job. */
    BREATH_REASON_TARGET_ZERO,     /**< "target_zero": shared or effective target is zero. */
    BREATH_REASON_PRERUN,          /**< "prerun": blower prerun before heat. */
    BREATH_REASON_RISING,          /**< "rising": heating to target. */
    BREATH_REASON_AT_TARGET,       /**< "at_target": at target, heater off. */
    BREATH_REASON_FOLDBACK,        /**< "foldback": element limit reached. */
    BREATH_REASON_PAUSE,           /**< "pause": printer paused. */
    BREATH_REASON_STALE,           /**< "stale": heater-critical data is stale. */
    BREATH_REASON_ERROR,           /**< "error": printer error hold. */
    BREATH_REASON_UNBOUND,         /**< "unbound": printer binding was removed. */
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
    BREATH_INHIBIT_CODE_WATCHDOG,   /**< "watchdog": task watchdog unavailable. */
    BREATH_INHIBIT_CODE_FOLDBACK,   /**< "foldback": element above the foldback limit. */
    BREATH_INHIBIT_CODE_PRERUN,     /**< "prerun": blower prerun not complete. */
    BREATH_INHIBIT_CODE_LINK,       /**< "link": printer link problem. */
    BREATH_INHIBIT_CODE_STALE,      /**< "stale": heater-critical field age reached the bound. */
    BREATH_INHIBIT_CODE_RECONNECT,  /**< "reconnect": healthy-data wait. */
    BREATH_INHIBIT_CODE_PAUSE,      /**< "pause": printer pause. */
    BREATH_INHIBIT_CODE_ERROR,      /**< "error": printer error. */
    BREATH_INHIBIT_CODE_REARM,      /**< "rearm": explicit re-arm needed. */
    BREATH_INHIBIT_CODE_CAP,        /**< "cap": session limit. */
    BREATH_INHIBIT_CODE_DRY_DONE,   /**< "dry_done": drying deadline. */
    BREATH_INHIBIT_CODE_UPDATE,     /**< "update": OTA. */
    BREATH_INHIBIT_CODE_REBOOT,     /**< "reboot": forced mode was not restored. */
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
    BREATH_FAULT_CUTOFF,              /**< "cutoff": either-channel 80 C cutoff or hot table bound. */
    BREATH_FAULT_OVERTEMP,            /**< "overtemp": chamber guard at or above 65 C. */
    BREATH_FAULT_SENSOR_OPEN,         /**< "sensor_open". */
    BREATH_FAULT_SENSOR_SHORT,        /**< "sensor_short". */
    BREATH_FAULT_SENSOR_ADC,          /**< "sensor_adc": ADC, calibration, or conversion error. */
    BREATH_FAULT_STALE,               /**< "stale": sample set age. */
    BREATH_FAULT_LEASE,               /**< "lease": heater lease expired. */
    BREATH_FAULT_DRIVER,              /**< "driver": output-driver failure. */
    BREATH_FAULT_FAILED_HEATER,       /**< "failed_heater". */
    BREATH_FAULT_NOT_WARMING,         /**< "not_warming". */
    BREATH_FAULT_WELDED,              /**< "welded": suspected welded SSR, thermal only. */
    BREATH_FAULT_LATCH_UNREADABLE,    /**< "latch_unreadable": malformed latch record (amendment U9). */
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
    uint8_t session_h;           /**< Session limit in hours, 1-24. */
    uint16_t filter_life_h;      /**< Filter life in hours, 1-5000. */
    float off_chamber_c;         /**< Chamber calibration offset in degrees C, -5 to +5. */
    float off_element_c;         /**< Element calibration offset in degrees C, -5 to +5. */
} breath_settings_t;

/** Effective target and its source. */
typedef struct {
    bool valid;                  /**< eff_c holds a target. */
    int16_t eff_c;               /**< Effective target in degrees C. */
    breath_target_source_t src;  /**< Source of the effective target. */
    int16_t shared_c;            /**< Shared target in degrees C. */
    bool class_valid;            /**< class_c holds a class target. */
    int16_t class_c;             /**< Selected class target in degrees C. */
} breath_target_view_t;

/** Drying state. */
typedef struct {
    breath_dry_preset_t preset; /**< Selected preset. */
    int16_t target_c;           /**< Drying target in degrees C. */
    uint8_t hours;              /**< Configured duration in hours. */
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
    uint16_t life_h;      /**< Configured filter life in hours. */
    bool due;             /**< Replacement is due: used at or above the life. */
    bool persist_ok;      /**< The latest record commit succeeded. */
} breath_filter_view_t;

/** Fault-clear admission (amendment U3). */
typedef struct {
    bool ready;                /**< fault_clear would be admitted now. */
    bool have_block;           /**< block holds the first blocking precondition. */
    char block[24];            /**< First blocking precondition code, empty when ready. */
    bool have_wait;            /**< wait_s holds a value. */
    uint32_t wait_s;           /**< Seconds left in the 30 s cool window. */
    bool ack;                  /**< The welded-relay acknowledgement is required. */
} breath_fault_clear_view_t;

/** Fault latch state. */
typedef struct {
    bool latched;                 /**< A fault is latched. */
    breath_fault_code_t code;     /**< Latched fault code. */
    bool have_seq;                /**< seq holds a value. */
    uint32_t seq;                 /**< Fault sequence. */
    bool persist_ok;              /**< The latest record commit succeeded. */
    breath_fault_clear_view_t clear; /**< Fault-clear admission. */
} breath_fault_view_t;

/** One one-second graph point. Temperatures are deci-degrees; BREATH_DECI_INVALID is a gap. */
typedef struct {
    uint32_t s;      /**< Sequence number. */
    int16_t c;       /**< Chamber temperature in 0.1 C. */
    int16_t e;       /**< Element temperature in 0.1 C. */
    int16_t t;       /**< Effective target in 0.1 C. */
    uint8_t f;       /**< Bit 0 heater applied, bit 1 blower applied. */
} breath_point_t;

/** One detector measurement of a fault record. The name is diagnostic data, not translated. */
typedef struct {
    char name[BREATH_MEASUREMENT_NAME_LEN]; /**< Member name, for example "ch_rise". */
    double value;                           /**< Measured value. */
    bool valid;                             /**< The value is valid. */
} breath_fault_measurement_t;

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
    uint8_t measurement_count;  /**< Number of entries in measurements. */
    breath_fault_measurement_t measurements[BREATH_FAULT_MEASUREMENT_MAX]; /**< Detector measurements. */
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
    bool foldback;               /**< Element foldback suspends heating. */
    breath_dry_view_t dry;       /**< Drying state. */
    bool have_session_left;      /**< session_left_s holds a value. */
    uint32_t session_left_s;     /**< Session seconds left. */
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
