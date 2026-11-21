/**
 * Panda Breath probe data types: ADC inputs, NTC samples, requests, results, owner effects, output snapshots,
 * inventory records, and the full GET /api/probe snapshot. This is a pure header: it includes only the standard
 * C headers that the host suites also use. No ESP-IDF and no cJSON type appears here.
 * Owner: Breath product. Contract: contract.md sections 6.3 to 8, amendment A7. Schema: contract.md section 7.1.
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
} breath_inputs_t;

/** One request from the web API or a test. */
typedef struct {
    breath_request_kind_t kind; /**< Request kind. */
    int gpio;                   /**< Selected LED GPIO for BREATH_REQUEST_LED. */
    uint32_t duration_ms;       /**< Requested duration for a timed test. */
    bool on;                    /**< Requested level for BREATH_REQUEST_BLOWER. */
    uint32_t target_c;          /**< Heater target in degrees C: the pulse ends when the hotter estimate reaches it. 0 for none. */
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
} breath_effects_t;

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

/** Builds a result from a status and a reason. */
static inline breath_result_t breath_result_make(breath_status_t status, breath_reason_t reason)
{
    breath_result_t result = {.status = status, .reason = reason}; /**< Result under construction. */

    return result;
}
