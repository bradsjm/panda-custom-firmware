/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure output-test state machine, admission rules, and the request queue with completion slots. Standard C only;
 * no FreeRTOS, no GPIO, no timer, no logging. The owner task executes the effects in breath_effects_t.
 * Owner: Breath product. Contract: contract.md sections 6.3, 6.4, 7.2, 8, and 10 slice 2.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "breath_types.h"
#include "breath_policy.h"
#include "breath_panel_logic.h"
#include "breath_safety.h"
#include "breath_thermostat.h"

/** Slot value of a producer that does not wait for a result. */
#define BREATH_SLOT_NONE 0xFFFFu

/** One output-test state machine. */
typedef struct {
    breath_output_state_t state; /**< Current state. */
    bool heater_on;              /**< The requested heater level is high. */
    bool blower_on;              /**< The requested blower level is high. */
    bool led_on;                 /**< The requested LED level is high. */
    int8_t led_gpio;             /**< Selected LED GPIO, -1 for none. */
    bool pulse_consumed;         /**< The single pulse of this boot is used. */
    bool locked;                 /**< A fault locked the owner for this boot. */
    bool lock_after_postrun;     /**< The post-run must end in the locked state. */
    bool driver_fault;           /**< An output driver fault is latched. */
    bool ota_active;             /**< OTA closed admission. */
    bool deadline_ready;         /**< Last observed deadline readiness. */
    bool watchdog_ready;         /**< Last observed watchdog readiness. */
    bool driver_ok;              /**< Last observed driver readiness. */
    bool sensor_inhibit;         /**< Last observed thermistor inhibit. */
    uint32_t test_sequence;      /**< Number of started tests. */
    uint64_t led_deadline_us;    /**< Absolute LED deadline. */
    uint64_t blower_deadline_us; /**< Absolute blower deadline or post-run end. */
    uint64_t heater_deadline_us; /**< Absolute heater pulse deadline. */
    uint64_t prerun_end_us;      /**< Absolute end of the blower pre-run. */
    uint32_t pulse_duration_ms;  /**< Requested pulse duration. */
    uint32_t pulse_target_c;     /**< Requested target in degrees C, 0 for none. */
    uint64_t postrun_start_us;   /**< Time the heater turned off and the post-run began. */
    breath_stop_reason_t last_stop; /**< Reason of the latest stop. */
    breath_test_report_t test;   /**< Running or latest test. */
} breath_logic_t;

/** Phase of one completion slot. */
typedef enum {
    BREATH_SLOT_FREE = 0,  /**< Unused. */
    BREATH_SLOT_RESERVED,  /**< Held by a producer, not queued yet. */
    BREATH_SLOT_QUEUED,    /**< Queued with a request. */
    BREATH_SLOT_EXECUTING, /**< The owner executes the request. */
    BREATH_SLOT_DONE       /**< Completed, result waiting for the waiter. */
} breath_slot_phase_t;

/** One completion slot. */
typedef struct {
    breath_slot_phase_t phase; /**< Phase. */
    uint32_t generation;       /**< Incremented at every release, so a stale ticket cannot read a reused slot. */
    bool waiter;               /**< True while a waiter still references the slot. */
    breath_result_t result;    /**< Result when phase is BREATH_SLOT_DONE. */
} breath_slot_t;

/** One queued request with its admission time, deadline, slot, and kill generation. */
typedef struct {
    breath_request_t request;   /**< Request copied by value. */
    uint64_t queued_us;         /**< Admission time. */
    uint64_t deadline_us;       /**< Execution deadline, BREATH_CMD_DEADLINE_US after admission. */
    uint16_t slot;              /**< Completion slot or BREATH_SLOT_NONE. */
    uint32_t slot_generation;   /**< Generation of the completion slot at admission. */
    uint32_t admission_sequence;/**< Admission sequence. */
    uint32_t kill_generation;   /**< Kill generation at admission. */
} breath_queue_item_t;

/** The request queue and the completion slots. Guarded by one short caller-held lock. */
typedef struct {
    breath_slot_t slots[BREATH_SLOT_COUNT]; /**< Completion slots. */
    breath_queue_item_t q[BREATH_QUEUE_DEPTH]; /**< Ring of queued requests. */
    uint8_t q_head;          /**< Index of the oldest request. */
    uint8_t q_count;         /**< Number of queued requests. */
    uint32_t next_sequence;  /**< Next admission sequence. */
    uint32_t kill_generation;/**< OTA kill generation that new admissions observe. */
} breath_hub_t;

/** Outcome of one waiter poll. */
typedef enum {
    BREATH_WAIT_PENDING = 0, /**< Not complete and the wait time is not over. */
    BREATH_WAIT_DONE,        /**< Complete: *out holds the result and the slot was released. */
    BREATH_WAIT_TIMEOUT,     /**< Wait over: *out holds 503 and the waiter released its reference. */
    BREATH_WAIT_STALE        /**< The ticket does not match the slot: *out holds 503. */
} breath_wait_t;

/** Initializes the state machine in idle, with no test and no consumed pulse. */
void breath_logic_init(breath_logic_t *state, uint64_t now_us);
/**
 * Admits and starts one request. Returns 400 for bad arguments, 409 for an active test, a locked owner, a used
 * pulse, a thermistor inhibit, or OTA, and 503 for missing deadline, watchdog, or driver readiness. Timed tests
 * return 202 after their start. fx is cleared first and holds only the requested changes.
 */
breath_result_t breath_logic_request(breath_logic_t *state, const breath_request_t *request,
                                     const breath_inputs_t *inputs, uint64_t now_us, breath_effects_t *fx);
/** Runs the time rules: pre-run, pulse completion, post-run completion, LED end, blower end, and aborts. */
void breath_logic_step(breath_logic_t *state, const breath_inputs_t *inputs, uint64_t now_us,
                       breath_effects_t *fx);
/** Applies an OTA admission change. A running pulse aborts, the LEDs turn off, and a blower post-run is preserved. */
void breath_logic_ota(breath_logic_t *state, bool active, uint64_t now_us, breath_effects_t *fx);
/** Returns true when deadline_us is armed and now_us reached it. */
bool breath_deadline_due(uint64_t now_us, uint64_t deadline_us);
/**
 * Returns the first reason that forbids heating at now_us. The order is driver, watchdog, deadline, OTA, sample
 * presence, staleness, and per-channel fault. There is no software temperature cutoff: the bonded thermal cutoff
 * and the self-limiting PTC cover the element. Returns BREATH_STOP_NONE when heating is allowed.
 */
breath_stop_reason_t breath_heater_abort_reason(const breath_inputs_t *inputs, uint64_t now_us);
/** Builds one output snapshot. Remaining times and admission readiness use now_us. */
void breath_logic_snapshot(const breath_logic_t *state, uint64_t now_us, breath_output_snapshot_t *out);
/** Latches an owner or driver fault: all outputs off, the test aborted, and heating locked. */
void breath_logic_fault(breath_logic_t *state, breath_stop_reason_t reason, uint64_t now_us,
                        breath_effects_t *fx);

/** Clears the hub. */
void breath_hub_init(breath_hub_t *hub);
/** Sets the kill generation that new admissions observe. */
void breath_hub_set_kill_generation(breath_hub_t *hub, uint32_t generation);
/** Reserves a slot for a waiting producer. Returns false when no slot is free. */
bool breath_hub_reserve(breath_hub_t *hub, uint16_t *slot, uint32_t *generation);
/** Releases a reservation, or the waiter reference of a slot. A completed or free slot is reclaimed here. */
void breath_hub_release(breath_hub_t *hub, uint16_t slot, uint32_t generation);
/**
 * Admits a request. slot is BREATH_SLOT_NONE for a producer that does not wait. Returns false with a 503
 * rejection when the queue is full, and then frees the reservation.
 */
bool breath_hub_submit(breath_hub_t *hub, const breath_request_t *request, uint64_t now_us, uint16_t slot,
                       uint32_t generation, breath_result_t *rejected);
/**
 * Pops the oldest request that is neither expired nor invalidated by a later kill generation. Such requests
 * complete with 503 or 409 and change no output. Returns false when no request is ready.
 */
bool breath_hub_next(breath_hub_t *hub, uint64_t now_us, breath_queue_item_t *out);
/** Completes the request that the owner executed. A late completion after the waiter left only frees the slot. */
void breath_hub_finish(breath_hub_t *hub, const breath_queue_item_t *item, breath_result_t result);
/** Polls the waiter of a submitted request. queued_us is the admission time of the request. */
breath_wait_t breath_hub_wait(breath_hub_t *hub, uint16_t slot, uint32_t generation, uint64_t queued_us,
                              uint64_t now_us, breath_result_t *out);
/** Returns the number of slots in use. */
unsigned breath_hub_slots_used(const breath_hub_t *hub);

/* ------------------------------------------------------------------------------------------------
 * Operating state machine and 100 ms heater lease (system contract 2.1, 3.4, 10.1; amendments G-C4, G-C5)
 * ---------------------------------------------------------------------------------------------- */

/** A renewable heater lease. It extends only across a complete valid owner pass. */
typedef struct {
    bool valid;          /**< The lease is granted. */
    uint64_t granted_us; /**< Time of the latest renewal. */
    uint64_t expires_us; /**< Absolute expiry. */
    uint32_t renewals;   /**< Number of renewals since boot. */
} breath_heater_lease_t;

/** One owner pass of copied values. It holds no module pointer. */
typedef struct {
    breath_settings_t settings;      /**< Copied settings. */
    breath_printer_view_t printer;   /**< Copied printer view. */
    breath_sensor_view_t chamber;    /**< Copied chamber view. */
    breath_sensor_view_t element;    /**< Copied element view. */
    bool deadline_ready;             /**< The hardware deadline timer runs. */
    bool watchdog_ready;             /**< The owner holds a task-watchdog subscription. */
    bool driver_ok;                  /**< No output-driver fault is latched. */
    bool strap_ok;                   /**< The reference strap is valid. */
    bool ota_active;                 /**< OTA closed admission. */
    bool ap_blink;                   /**< The hotspot runs the Dry AP blink. */
    uint8_t panel_pressed_mask;      /**< Debounced panel keys: bit per breath_key_t, 1 while pressed. */
    uint32_t kill_generation;        /**< Kill generation at the start of the pass. */
    uint32_t isr_off_seq;            /**< Newest ISR-off record sequence, 0 for none. */
    uint64_t isr_off_us;             /**< Time of the newest ISR-off record, 0 for none. */
    uint64_t sample_valid_until_us;  /**< ISR sample bound written by the previous owner pass, 0 when none. */
} breath_owner_inputs_t;

/** Operating state of the single output owner. */
typedef struct {
    breath_mode_t selected;             /**< Selected public mode. */
    bool enabled;                       /**< Operator enabled state. */
    breath_owner_inputs_t inputs;       /**< Latest copied inputs. */
    breath_policy_state_t policy;       /**< Policy state. */
    breath_panel_state_t panel;         /**< Debounce and hold state of the four panel keys. */
    breath_safety_state_t safety;       /**< Safety state. */
    breath_thermostat_state_t thermostat; /**< Thermostat state. */
    breath_heater_lease_t lease;        /**< Heater lease. */
    breath_policy_out_t policy_out;     /**< Latest policy decision. */
    breath_safety_out_t safety_out;     /**< Latest safety decision. */
    breath_thermostat_out_t thermo_out; /**< Latest thermostat decision. */
    breath_op_state_t op;               /**< Operating state. */
    breath_op_reason_t reason;          /**< Operating reason. */
    bool heater_cmd;                    /**< Applied heater command. */
    bool blower_cmd;                    /**< Applied blower command. */
    bool postrun_active;                /**< The fixed blower postrun runs. */
    uint64_t postrun_start_us;          /**< Actual heater-off time that anchors the postrun. */
    uint64_t blower_start_us;           /**< First blower-on of the current demand. */
    uint32_t isr_seq_seen;              /**< ISR-off sequence that the owner reconciled. */
    uint8_t led_mask;                   /**< Applied four-bit LED mask. */
    uint8_t led_blink_mask;             /**< Applied four-bit blink mask. */
    bool healthy_running;               /**< Continuous healthy printer data runs. */
    uint64_t healthy_since_us;          /**< Start of the healthy period. */
    uint32_t boot_id;                   /**< Boot identifier copied into snapshots. */
    bool binding_bound;                 /**< Printer binding state of the previous pass. */
    bool binding_block;                 /**< A removed binding requires an explicit new start (contract 2.3). */
    bool auto_rearm_required;           /**< OTA cancelled the session; Auto needs an explicit re-arm (F11). */
    uint32_t fault_seq;                 /**< Sequence of the latest fault transition of this boot. */
} breath_owner_state_t;

/** Clears a lease. */
void breath_lease_init(breath_heater_lease_t *lease);
/** Grants a lease for BREATH_HEATER_LEASE_US at now_us, capped by cap_us when it is earlier. */
bool breath_lease_renew(breath_heater_lease_t *lease, uint64_t now_us, uint64_t cap_us);
/** Returns true when a granted lease has run out. */
bool breath_lease_expired(const breath_heater_lease_t *lease, uint64_t now_us);
/** Clears a lease without changing its renewal count. */
void breath_lease_cancel(breath_heater_lease_t *lease);
/**
 * Returns false for the probe output tests (LED, blower, heater pulse). The full firmware keeps /api/probe
 * read-only and refuses those command names; the thermostat is the only output path.
 */
bool breath_probe_output_supported(breath_request_kind_t kind);
/** Initializes the owner in Auto, enabled, with no latch and no heat. */
void breath_owner_init(breath_owner_state_t *state, uint64_t now_us);
/**
 * Selects a mode and enabled state. The enable value of the request is honored: a request with enabled false
 * selects the mode and takes the Off path. rearm clears a job-specific Auto block. An explicit On or Dry start also
 * clears the printer job_error_block, because the operator chose that mode after the printer recovered (finding
 * S7). Enabling never clears a latch. A mode request with mode off or enabled false takes the Off path, which
 * stops the heater, cancels the lease, disables, cancels drying, clears the RAM latch, and resets the prerun.
 */
void breath_owner_set_mode(breath_owner_state_t *state, breath_mode_t mode, bool enabled, bool rearm, uint64_t now_us);
/**
 * Sets the enabled state and keeps the selected mode. Disabling takes the Off path: the heater stops, the lease is
 * cancelled, drying is cancelled, and the RAM latch is cleared. Enabling keeps any latch and never clears one.
 * Enabling Auto after an OTA cancel is refused until rearm is true. Returns false when refused.
 */
bool breath_owner_set_enabled(breath_owner_state_t *state, bool enabled, bool rearm, uint64_t now_us);
/** Starts the drying timer once. A repeated start while running keeps the deadlines (F12). */
bool breath_owner_drying_start(breath_owner_state_t *state, uint8_t hours, uint64_t now_us);
/** Stops the drying timer without touching the selected mode. */
void breath_owner_drying_stop(breath_owner_state_t *state);
/** Cancels the active session at OTA entry; the next start must be explicit, Auto with rearm (F11). */
void breath_owner_ota_cancel(breath_owner_state_t *state, uint64_t now_us);
/** Reconciles a refused heater arm: heater low, the postrun runs, and a non-OTA refusal latches stale (F5). */
void breath_owner_arm_refused(breath_owner_state_t *state, bool ota, uint64_t now_us);
/** Reconciles an output-driver failure: heat off, driver fault latched, the postrun runs (F5). */
void breath_owner_driver_failed(breath_owner_state_t *state, uint64_t now_us);
/**
 * Returns true when a failed output write needs the all-output fail-off. Only a blower write failure takes the
 * blower path; heater and LED failures use the heater-only kill and keep cooling (finding S4).
 */
bool breath_owner_driver_failoff_required(breath_output_fault_t failed);
/**
 * Runs one complete owner pass: ISR reconciliation, safety, policy, thermostat, then the heater, blower, and
 * four-bit LED effects. The caller applies the effects and publishes only after the GPIO writes. The blower runs
 * while heat is wanted, while the policy demands filtration, and for BREATH_BLOWER_POSTRUN_US after the actual
 * heater-off time. The heater arms only after the blower ran for BREATH_HEATER_PRERUN_US and the 100 ms lease is
 * valid.
 */
void breath_owner_step(breath_owner_state_t *state, const breath_owner_inputs_t *inputs, uint64_t now_us,
                       breath_effects_t *fx);
