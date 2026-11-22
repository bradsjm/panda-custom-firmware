/**
 * Panda Breath board constants: pins, active levels, output limits, ADC and NTC constants, and fixed capacities.
 * This is a pure header. It includes no ESP-IDF header and no C library header, so the host suites include it
 * directly. Every value names its evidence label. Evidence: docs/hardware-breath.md, contract.md sections 1, 6, 7,
 * and 8, and amendments A1 and A5.
 * Owner: Breath product. Contract: contract.md sections 1, 4, 6, 7, and 8.
 */
#pragma once

/* ------------------------------------------------------------------------------------------------
 * Output pins and levels
 * ---------------------------------------------------------------------------------------------- */

/** GPIO of the heater SSR. DragonBreath drives it through an NPN transistor (inferred pad). */
#define BREATH_PIN_HEATER 18
/** Level of BREATH_PIN_HEATER that is commanded off. Contract section 6.2: the boot-safe value. */
#define BREATH_HEATER_LEVEL_OFF 0
/** Level of BREATH_PIN_HEATER that requests heat. Inferred: the SSR active level is not established. */
#define BREATH_HEATER_LEVEL_ON 1
/** Evidence label of BREATH_HEATER_LEVEL_ON. docs/hardware-breath.md "Not established". */
#define BREATH_HEATER_ACTIVE_LEVEL_EVIDENCE "inferred"

/** GPIO of the blower TRIAC gate. DragonBreath holds it high for on (confirmed). */
#define BREATH_PIN_BLOWER 3
/** Level of BREATH_PIN_BLOWER that switches the blower off. */
#define BREATH_BLOWER_LEVEL_OFF 0
/** Level of BREATH_PIN_BLOWER that switches the blower on. Confirmed by DragonBreath code. */
#define BREATH_BLOWER_LEVEL_ON 1

/** GPIO of the "Dry" mode LED. DragonBreath map: plain active-high outputs. */
#define BREATH_PIN_LED_DRY 4
/** GPIO of the "On" mode LED. */
#define BREATH_PIN_LED_ON 5
/** GPIO of the "Auto" mode LED. */
#define BREATH_PIN_LED_AUTO 6
/** GPIO of the power LED. It shares the pad with UART0 TX and is reclaimed as a plain output. */
#define BREATH_PIN_LED_POWER 21
/** Level of every mode and power LED that is off. */
#define BREATH_LED_LEVEL_OFF 0
/** Level of every mode and power LED that is on. */
#define BREATH_LED_LEVEL_ON 1
/** Number of LEDs that the probe can test. */
#define BREATH_LED_COUNT 4

/** GPIO of the mains zero-cross input: pull-up and rising edges (confirmed). */
#define BREATH_PIN_ZERO_CROSS 7
/** Edge of the zero-cross input that the interrupt counts. */
#define BREATH_ZC_EDGE_RISING 1
/** Shortest accepted interval between zero-cross edges in microseconds. DragonBreath design value, not decoded stock. */
#define BREATH_ZC_REJECT_BELOW_US 4000

/** GPIO of the reference-resistor strap: low selects 82 kOhm, high selects 33 kOhm. */
#define BREATH_PIN_STRAP 19
/** Number of samples per pull direction of the strap test. */
#define BREATH_STRAP_SAMPLES 3
/** Settling time after a pull change of the strap test, in milliseconds. */
#define BREATH_STRAP_SETTLE_MS 2
/** Spacing of the strap samples, in milliseconds. */
#define BREATH_STRAP_SAMPLE_GAP_MS 1

/** GPIO of the "Dry" button. Active low with an internal pull-up. Measurement input only. */
#define BREATH_PIN_BUTTON_DRY 2
/** GPIO of the "Auto" button. */
#define BREATH_PIN_BUTTON_AUTO 8
/** GPIO of the "Power" button. GPIO9 selects ROM download mode when low at reset. */
#define BREATH_PIN_BUTTON_POWER 9
/** GPIO of the "On" button. */
#define BREATH_PIN_BUTTON_ON 10
/** Number of button records in every report. */
#define BREATH_BUTTON_COUNT 4
/** Level of a button while it is pressed (active low, decoded). */
#define BREATH_BUTTON_LEVEL_PRESSED 0

/** GPIO of ADC1 channel 0: PTC element NTC. Observed 2026-11-21: it rises about 4 C on a 5 s heater pulse (docs/hardware-breath.md). DragonBreath maps it the other way. */
#define BREATH_PIN_ADC_ELEMENT 0
/** GPIO of ADC1 channel 1: chamber NTC. Observed 2026-11-21: it rises under 0.5 C on the same pulse. */
#define BREATH_PIN_ADC_CHAMBER 1
/** ADC unit of both NTCs. */
#define BREATH_ADC_UNIT 1
/** ADC1 channel of the element NTC. */
#define BREATH_ADC_CHANNEL_ELEMENT 0
/** ADC1 channel of the chamber NTC. */
#define BREATH_ADC_CHANNEL_CHAMBER 1
/** ADC resolution in bits, as the stock firmware configures it. */
#define BREATH_ADC_BIT_WIDTH 12
/** ADC attenuation in dB. 12 dB is required because the NTC pin sits near 1.6 V at ambient. */
#define BREATH_ADC_ATTEN_DB 12
/** Assumed 3.3 V divider supply in millivolts. */
#define BREATH_ADC_SUPPLY_MV 3300
/** Configured sample period of both ADC channels in milliseconds. */
#define BREATH_ADC_SAMPLE_PERIOD_MS 20
/** ADC1 channel count that the report always carries. */
#define BREATH_ADC_CHANNEL_COUNT 2

/** Divider reference of a board whose strap reads low. */
#define BREATH_NTC_REF_LOW_OHM 82000
/** Divider reference of a board whose strap reads high. */
#define BREATH_NTC_REF_HIGH_OHM 33000
/** Raw reading above this value means an open thermistor. DragonBreath design value. */
#define BREATH_NTC_RAW_OPEN_ABOVE 0x0FFD
/** Raw reading at or below this value means a shorted thermistor. DragonBreath design value. */
#define BREATH_NTC_RAW_SHORT_AT_OR_BELOW 0x14
/** Temperature of the first resistance-table entry. */
#define BREATH_NTC_TABLE_MIN_C 12
/** Temperature of the last resistance-table entry. */
#define BREATH_NTC_TABLE_MAX_C 125
/** Number of entries of the DragonBreath resistance table. */
#define BREATH_NTC_TABLE_COUNT 114

/* ------------------------------------------------------------------------------------------------
 * Output limits and safety values
 * ---------------------------------------------------------------------------------------------- */

/** Shortest accepted LED test in milliseconds. */
#define BREATH_LED_MIN_MS 1
/** Longest accepted LED test in milliseconds. */
#define BREATH_LED_MAX_MS 5000
/** Default LED test in milliseconds. */
#define BREATH_LED_DEFAULT_MS 1000
/** Shortest accepted blower test in milliseconds. */
#define BREATH_BLOWER_MIN_MS 1
/** Longest accepted blower test in milliseconds. It is also the blower post-run bound. */
#define BREATH_BLOWER_MAX_MS 30000
/** Default blower test in milliseconds. */
#define BREATH_BLOWER_DEFAULT_MS 5000
/** Shortest accepted heater pulse in milliseconds. */
#define BREATH_HEATER_MIN_MS 1
/** Longest accepted heater pulse in milliseconds. Probe 0.2 raises it from 10 s for the heat-up measurement. */
#define BREATH_HEATER_MAX_MS 120000
/** Lowest accepted target temperature of a heater pulse, in degrees C. */
#define BREATH_HEATER_TARGET_MIN_C 30
/** Highest accepted target temperature, in degrees C. It stays 5 C under BREATH_HEATER_CUTOFF_C. */
#define BREATH_HEATER_TARGET_MAX_C 75
/** Blower pre-run before a heater pulse, in microseconds. */
#define BREATH_HEATER_PRERUN_US 500000
/** A sample set older than this many microseconds aborts heating. */
#define BREATH_SAMPLE_STALE_US 100000
/** Estimated element temperature at or above this value aborts heating. */
#define BREATH_HEATER_CUTOFF_C 80.0
/** Shortest blower post-run after the heater turns off, in microseconds. */
#define BREATH_POSTRUN_MIN_US 30000000
/** Longest blower post-run after the heater turns off, in microseconds. The hardware deadline enforces it. */
#define BREATH_POSTRUN_MAX_US 300000000
/** The post-run ends early once both conservative estimates are at or below this value, in degrees C (DragonBreath cooldown default). */
#define BREATH_COOLDOWN_END_C 40.0

/* ------------------------------------------------------------------------------------------------
 * Owner timing and capacities
 * ---------------------------------------------------------------------------------------------- */

/** Depth of the single request queue. */
#define BREATH_QUEUE_DEPTH 4
/** Number of completion slots. */
#define BREATH_SLOT_COUNT 6
/** Longest time from admission to execution, in microseconds. A later request changes no output. */
#define BREATH_CMD_DEADLINE_US 100000
/** Longest API wait for an admission or execution result, in microseconds. */
#define BREATH_CMD_WAIT_US 150000
/** Longest wait for the owner to acknowledge an OTA admission change, in microseconds. */
#define BREATH_OTA_ACK_WAIT_US 200000
/** Number of stock NVS keys the inventory reads. */
#define BREATH_NVS_KEYS_MAX 32
/** Size of the static report buffer in bytes. */
#define BREATH_REPORT_CAPACITY 24576
/** Number of partition records the inventory keeps. */
#define BREATH_PARTITION_MAX 16
/** Number of report error entries. */
#define BREATH_ERROR_MAX 8
/** Largest value that the inventory keeps for one allowlisted NVS record. */
#define BREATH_NVS_VALUE_MAX 8
/** Length of a NVS key including the terminating zero. */
#define BREATH_NVS_KEY_LEN 16
/** Length of a partition label including the terminating zero. */
#define BREATH_PARTITION_LABEL_LEN 17
/** Size of the bootloader image header that the report reads at flash offset zero. */
#define BREATH_BOOTLOADER_HEADER_LEN 24
/** Size of one otadata entry. */
#define BREATH_OTADATA_ENTRY_LEN 32
/** Size of the partition-table sector that the report reads. */
#define BREATH_PARTITION_TABLE_LEN 4096
/** Default offset of the partition table. */
#define BREATH_PARTITION_TABLE_OFFSET 0x8000
/** Number of expected partition-table rows. */
#define BREATH_PARTITION_EXPECTED_COUNT 6
/** Application slot size in bytes, from the documented candidate table. */
#define BREATH_APP_SLOT_BYTES 1966080

/* ------------------------------------------------------------------------------------------------
 * Thermostat and policy values (system contract 2, 3, and 7.1)
 * ---------------------------------------------------------------------------------------------- */

/** Default shared target in degrees C. In On it is the chamber target; in Auto it caps the class target. Assumption. */
#define BREATH_TARGET_DEFAULT_C 55
/** Lowest shared target in degrees C. Zero disables heating but permits filtration. Design value. */
#define BREATH_TARGET_MIN_C 0
/** Highest shared target in degrees C. Design value. */
#define BREATH_TARGET_MAX_C 60
/** Default measured-bed filter trigger in degrees C. Design assumption, vendor default is not decoded. */
#define BREATH_FILTER_TRIGGER_C 30
/** Default measured-bed heater trigger in degrees C. Design assumption, vendor default is not decoded. */
#define BREATH_HEATER_TRIGGER_C 70
/** Trigger release hysteresis in degrees C. Design assumption. */
#define BREATH_TRIGGER_HYSTERESIS_C 2
/** Lowest accepted bed trigger in degrees C. */
#define BREATH_TRIGGER_MIN_C 0
/** Highest accepted bed trigger in degrees C. */
#define BREATH_TRIGGER_MAX_C 120
/** Default purge time in seconds. Design assumption. */
#define BREATH_PURGE_DEFAULT_S 300
/** Lowest accepted purge time in seconds. Zero disables the optional purge. */
#define BREATH_PURGE_MIN_S 0
/** Highest accepted purge time in seconds. */
#define BREATH_PURGE_MAX_S 1800
/** Default session limit in hours. Design assumption. */
#define BREATH_SESSION_DEFAULT_H 8
/** Lowest accepted session limit in hours. */
#define BREATH_SESSION_MIN_H 1
/** Highest accepted session limit in hours. */
#define BREATH_SESSION_MAX_H 24
/** Default filter life in hours. Design assumption. */
#define BREATH_FILTER_LIFE_DEFAULT_H 300
/** Lowest accepted filter life in hours. */
#define BREATH_FILTER_LIFE_MIN_H 1
/** Highest accepted filter life in hours. */
#define BREATH_FILTER_LIFE_MAX_H 5000
/** Lowest accepted sensor offset in degrees C. An offset never weakens a cutoff (guard temperature). */
#define BREATH_SENSOR_OFFSET_MIN_C (-5.0)
/** Highest accepted sensor offset in degrees C. */
#define BREATH_SENSOR_OFFSET_MAX_C 5.0
/** Lowest accepted class target in degrees C. */
#define BREATH_CLASS_TARGET_MIN_C 30
/** Highest accepted class target in degrees C. */
#define BREATH_CLASS_TARGET_MAX_C 60
/** Lowest accepted custom drying target in degrees C. Vendor range. */
#define BREATH_DRY_CUSTOM_MIN_C 40
/** Highest accepted custom drying target in degrees C. Vendor range. */
#define BREATH_DRY_CUSTOM_MAX_C 60
/** Lowest accepted custom drying time in hours that can be stored. */
#define BREATH_DRY_CUSTOM_MIN_H 0
/** Highest accepted custom drying time in hours. */
#define BREATH_DRY_CUSTOM_MAX_H 99
/** PLA drying preset target in degrees C. Vendor value. */
#define BREATH_DRY_PLA_C 55
/** PLA drying preset time in hours. Vendor value. */
#define BREATH_DRY_PLA_H 12
/** PETG drying preset target in degrees C. Vendor value. */
#define BREATH_DRY_PETG_C 60
/** PETG drying preset time in hours. Vendor value. */
#define BREATH_DRY_PETG_H 12

/* ------------------------------------------------------------------------------------------------
 * Safety values of system contract 3
 * ---------------------------------------------------------------------------------------------- */

/** Chamber guard temperature that latches an overtemperature fault, in degrees C. Assumption. */
#define BREATH_CHAMBER_LIMIT_C 65.0
/** Element temperature that suspends heating, in degrees C. Assumption based on measured overshoot. */
#define BREATH_ELEMENT_FOLDBACK_OFF_C 74.0
/** Element temperature below which heating is permitted again, in degrees C. Assumption. */
#define BREATH_ELEMENT_FOLDBACK_ON_C 68.0
/** Heater lease duration in microseconds. A lease is renewed only after a complete valid owner pass. */
#define BREATH_HEATER_LEASE_US 100000
/** Minimum off interval before the thermostat re-energizes the heater, in microseconds. */
#define BREATH_THERMOSTAT_MIN_OFF_US 2000000
/** Chamber temperature below the target that permits re-energizing, in degrees C. */
#define BREATH_THERMOSTAT_ON_BELOW_C 2.0
/** Prediction horizon used for the chamber slope, in seconds. Measured post-off rise. */
#define BREATH_THERMOSTAT_HORIZON_S 8
/** Largest positive-slope allowance added to the predicted chamber temperature, in degrees C. */
#define BREATH_THERMOSTAT_ALLOWANCE_C 4.0
/** Number of one-second chamber means that the slope uses. */
#define BREATH_THERMOSTAT_SLOPE_POINTS 10
/** Period of one regulation evaluation in microseconds. */
#define BREATH_THERMOSTAT_PERIOD_US 100000
/** Printer report and heater-critical field age that stops heat, in seconds. */
#define BREATH_PRINTER_STALE_S 60
/** Continuous healthy printer time before demand resumes, in microseconds. */
#define BREATH_PRINTER_RECONNECT_US 5000000
/** Welded-relay observation grace after a heater-off transition, in microseconds. */
#define BREATH_WELDED_GRACE_US 12000000
/** Welded-relay comparison window, in microseconds. */
#define BREATH_WELDED_WINDOW_US 10000000
/** Element rise in the welded window that starts a suspicion, in degrees C. */
#define BREATH_WELDED_RISE_C 3.0
/** Increase of element minus chamber in the welded window, in degrees C. */
#define BREATH_WELDED_DELTA_C 2.0
/** Accumulated heater-on time of the failed-heater test, in microseconds. */
#define BREATH_FAILED_HEATER_ON_US 10000000
/** Element rise that passes the failed-heater test, in degrees C. */
#define BREATH_FAILED_HEATER_RISE_C 2.0
/** Cool-start element temperature below which the failed-heater test runs, in degrees C. */
#define BREATH_FAILED_HEATER_COOL_C 60.0
/** Initial settling period of the not-warming test, in microseconds. */
#define BREATH_NOT_WARMING_SETTLE_US 60000000
/** Comparison window of the not-warming test, in microseconds. */
#define BREATH_NOT_WARMING_WINDOW_US 300000000
/** Least heater-on time inside a not-warming window, in microseconds. */
#define BREATH_NOT_WARMING_ON_US 60000000
/** Chamber rise below which a not-warming window trips, in degrees C. */
#define BREATH_NOT_WARMING_RISE_C 1.0
/** Persistent-deficit bound of the not-warming test, in microseconds. */
#define BREATH_NOT_WARMING_DEFICIT_US 600000000
/** Chamber deficit that arms the not-warming test, in degrees C. */
#define BREATH_NOT_WARMING_DEFICIT_C 5.0
/** Chamber distance to the target that resets the not-warming window, in degrees C. */
#define BREATH_NOT_WARMING_RESET_C 3.0
/** Fault-clear cool window, in microseconds. Both guard temperatures must stay below the end value. */
#define BREATH_FAULT_CLEAR_COOL_US 30000000
/** Normal cooldown minimum in microseconds. */
#define BREATH_COOLDOWN_MIN_US 30000000

/* Evidence labels of the values above. docs/hardware.md defines the labels. */
/** Evidence label of the vendor drying presets. */
#define BREATH_DRY_PRESET_EVIDENCE "decoded"
/** Evidence label of the thermal thresholds without enclosure logs. */
#define BREATH_THERMAL_ASSUMPTION_EVIDENCE "assumption"
/** Evidence label of the existing probe cutoffs and sample rules. */
#define BREATH_SAFETY_RETAINED_EVIDENCE "retained"
/** Evidence label of values measured on the owner's unit. */
#define BREATH_MEASURED_EVIDENCE "observed"
