/**
 * Pure output-test state machine, admission rules, and the request queue with completion slots. Standard C only;
 * no FreeRTOS, no GPIO, no timer, no logging. The owner task executes the effects in breath_effects_t.
 * Owner: Breath product. Contract: contract.md sections 6.3, 6.4, 7.2, 8, and 10 slice 2.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "breath_types.h"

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
 * presence, staleness, per-channel fault, and the element cutoff on the hotter estimate. Returns BREATH_STOP_NONE
 * when heating is allowed.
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
