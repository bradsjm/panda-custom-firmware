/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure output-test state machine, request hub, and heater owner state machine of the Panda Breath. It owns
 * admission, the one-pulse rule, the pre-run and post-run, the request queue deadlines, and the completion slots.
 * It performs no I/O: the owner task applies breath_effects_t GPIO first and then publishes. Hardware covers the
 * thermal protection (bonded cutoff, self-limiting PTC, fuse), so the owner keeps normal control and a fixed
 * blower postrun, not a software thermal safety layer.
 * Owner: Breath product. Contract: contract.md sections 6.3, 6.4, 7.2, 8, and 10 slice 2; system contract 2 and 3.
 */
#include "breath_control_logic.h"

#include <math.h>
#include <string.h>

#include "breath_policy.h"
#include "breath_safety.h"
#include "breath_thermostat.h"

/** Clears one effect set. */
static void fx_clear(breath_effects_t *fx)
{
    memset(fx, 0, sizeof(*fx));
    fx->led_gpio = -1;
    fx->stop_reason = BREATH_STOP_NONE;
}

/** Returns true for the four LED GPIOs that the board exposes. */
static bool led_gpio_valid(int gpio)
{
    return gpio == BREATH_PIN_LED_DRY || gpio == BREATH_PIN_LED_ON || gpio == BREATH_PIN_LED_AUTO ||
           gpio == BREATH_PIN_LED_POWER;
}

/** Returns the remaining time in milliseconds, rounded up, or zero when the deadline is not in the future. */
static uint32_t remaining_ms(uint64_t now_us, uint64_t deadline_us)
{
    uint64_t left; /* Microseconds left. */

    if (deadline_us == 0u || deadline_us <= now_us) {
        return 0u;
    }
    left = deadline_us - now_us;
    return (uint32_t)((left + 999u) / 1000u);
}

/** Returns true for the reasons that lock heating after the post-run. */
static bool stop_reason_is_fault(breath_stop_reason_t reason)
{
    switch (reason) {
    case BREATH_STOP_ELEMENT_HOT:
    case BREATH_STOP_SENSOR_FAULT:
    case BREATH_STOP_STALE_SAMPLE:
    case BREATH_STOP_DRIVER_FAULT:
    case BREATH_STOP_WATCHDOG:
        return true;
    case BREATH_STOP_NONE:
    case BREATH_STOP_COMPLETE:
    case BREATH_STOP_OPERATOR:
    case BREATH_STOP_OTA:
    case BREATH_STOP_DEADLINE:
    case BREATH_STOP_SHUTDOWN:
    default:
        return false;
    }
}

/** Starts a test record. */
static void test_begin(breath_logic_t *state, breath_test_kind_t kind, uint32_t requested_ms, uint64_t now_us)
{
    memset(&state->test, 0, sizeof(state->test));
    state->test.kind = kind;
    state->test.requested_ms = requested_ms;
    state->test.started_us = now_us;
    state->test.outcome = BREATH_OUTCOME_RUNNING;
    state->test.stop_reason = BREATH_STOP_NONE;
    state->test_sequence++;
}

/** Ends a test immediately, without a post-run. */
static void test_end(breath_logic_t *state, breath_outcome_t outcome, breath_stop_reason_t reason, uint64_t now_us)
{
    state->test.outcome = outcome;
    state->test.stop_reason = reason;
    state->test.have_ended = true;
    state->test.ended_us = now_us;
    state->last_stop = reason;
}

/** Returns the hotter conservative estimate of the two NTCs, so a wrong role map can never hide a heating element. Both samples must be valid. */
static double hottest_estimate(const breath_inputs_t *inputs)
{
    double a = inputs->ntc[0].conservative_temperature_c; /* Channel 0 estimate. */
    double b = inputs->ntc[1].conservative_temperature_c; /* Channel 1 estimate. */

    return a > b ? a : b;
}

/** Tracks the hottest element estimate while heating. */
static void update_element_peak(breath_logic_t *state, const breath_inputs_t *inputs)
{
    double peak; /* Hotter estimate of this sample. */

    if (inputs == NULL || !inputs->ntc[0].conservative_ok || !inputs->ntc[1].conservative_ok) {
        return;
    }
    peak = hottest_estimate(inputs);
    if (!state->test.have_element_peak || peak > state->test.element_peak_estimate_c) {
        state->test.have_element_peak = true;
        state->test.element_peak_estimate_c = peak;
    }
}

/** Finishes the heater post-run and enters idle or the locked state. */
static void finish_postrun(breath_logic_t *state, uint64_t now_us, breath_effects_t *fx)
{
    state->blower_on = false;
    fx->blower_set = true;
    fx->blower_on = false;
    fx->blower_deadline_us = 0u;
    if (state->test.outcome == BREATH_OUTCOME_RUNNING) {
        state->test.outcome = BREATH_OUTCOME_COMPLETE;
        if (state->test.stop_reason != BREATH_STOP_TARGET) {
            state->test.stop_reason = BREATH_STOP_COMPLETE;
        }
        state->last_stop = state->test.stop_reason;
    }
    state->test.have_ended = true;
    state->test.ended_us = now_us;
    /* A fault-ended pulse locks the outputs for the rest of the boot; the flag and the state must agree. */
    state->locked = state->lock_after_postrun;
    state->state = state->locked ? BREATH_OUTPUT_LOCKED : BREATH_OUTPUT_IDLE;
    fx->publish = true;
    fx->test_ended = true;
    fx->test_kind = BREATH_TEST_HEATER;
    fx->stop_reason = state->test.stop_reason;
}

/**
 * Starts the blower post-run at the heater-off time: it lasts at least BREATH_POSTRUN_MIN_US and at most
 * BREATH_POSTRUN_MAX_US, and the hardware blower deadline moves to the maximum.
 */
static void begin_postrun(breath_logic_t *state, uint64_t now_us, breath_effects_t *fx)
{
    state->state = BREATH_OUTPUT_HEATER_POSTRUN;
    state->postrun_start_us = now_us;
    state->blower_deadline_us = now_us + BREATH_POSTRUN_MAX_US;
    fx->blower_set = true;
    fx->blower_on = true;
    fx->blower_deadline_us = state->blower_deadline_us;
}

/** Probe pulse cooldown end in degrees C. The retained probe test machine only; the heater owner does not use it. */
#define PROBE_COOLDOWN_END_C 40.0

/**
 * Returns true when both samples are fresh and valid and both conservative estimates are at or below
 * PROBE_COOLDOWN_END_C. It reads the sensors only: sampling continues during an OTA upload, so OTA does not hold it.
 */
static bool cooled(const breath_inputs_t *inputs, uint64_t now_us)
{
    unsigned i; /* Channel index. */

    if (inputs == NULL || !inputs->have_sample || now_us - inputs->sample_us >= BREATH_SAMPLE_STALE_US) {
        return false;
    }
    for (i = 0; i < BREATH_ADC_CHANNEL_COUNT; i++) {
        if (inputs->ntc[i].stale || inputs->ntc[i].fault != BREATH_NTC_FAULT_NONE || !inputs->ntc[i].conservative_ok) {
            return false;
        }
    }
    return hottest_estimate(inputs) <= PROBE_COOLDOWN_END_C;
}

/** Aborts a heater test: heater off first, then the blower post-run. now_us is the time the heater went low. */
static void abort_heater(breath_logic_t *state, breath_stop_reason_t reason, uint64_t now_us, breath_effects_t *fx)
{
    if (state->test.heater_on_us != 0u) {
        state->test.have_heater_off = true;
        state->test.heater_off_us = now_us;
    }
    state->heater_on = false;
    fx->heater_set = true;
    fx->heater_on = false;
    fx->heater_deadline_us = 0u;
    state->test.outcome = BREATH_OUTCOME_ABORTED;
    state->test.stop_reason = reason;
    state->last_stop = reason;
    state->lock_after_postrun = stop_reason_is_fault(reason);
    begin_postrun(state, now_us, fx);
    fx->publish = true;
    fx->stop_reason = reason;
}

/** Stores the latest thermistor inhibit for the snapshot. */
static void update_sensor_inhibit(breath_logic_t *state, const breath_inputs_t *inputs, uint64_t now_us)
{
    breath_stop_reason_t reason; /* First reason that forbids heating. */

    reason = breath_heater_abort_reason(inputs, now_us);
    state->sensor_inhibit = reason == BREATH_STOP_ELEMENT_HOT || reason == BREATH_STOP_SENSOR_FAULT ||
                            reason == BREATH_STOP_STALE_SAMPLE;
}

/** Copies the readiness fields that the decision functions must retain for the snapshot. */
static void update_readiness(breath_logic_t *state, const breath_inputs_t *inputs)
{
    state->deadline_ready = inputs->deadline_ready;
    state->watchdog_ready = inputs->watchdog_ready;
    state->driver_ok = inputs->driver_ok;
}

void breath_logic_init(breath_logic_t *state, uint64_t now_us)
{
    (void)now_us; /* The state machine starts in idle; no deadline is armed. */

    if (state == NULL) {
        return;
    }
    memset(state, 0, sizeof(*state));
    state->state = BREATH_OUTPUT_IDLE;
    state->led_gpio = -1;
    state->last_stop = BREATH_STOP_NONE;
    state->test.kind = BREATH_TEST_NONE;
}

bool breath_deadline_due(uint64_t now_us, uint64_t deadline_us)
{
    return deadline_us != 0u && now_us >= deadline_us;
}

breath_stop_reason_t breath_heater_abort_reason(const breath_inputs_t *inputs, uint64_t now_us)
{
    unsigned i;                         /* Channel index. */

    if (inputs == NULL) {
        return BREATH_STOP_DRIVER_FAULT;
    }
    if (!inputs->driver_ok) {
        return BREATH_STOP_DRIVER_FAULT;
    }
    if (!inputs->watchdog_ready) {
        return BREATH_STOP_WATCHDOG;
    }
    if (!inputs->deadline_ready) {
        return BREATH_STOP_DRIVER_FAULT;
    }
    if (inputs->ota_active) {
        return BREATH_STOP_OTA;
    }
    if (!inputs->have_sample) {
        return BREATH_STOP_SENSOR_FAULT;
    }
    if (now_us >= inputs->sample_us && now_us - inputs->sample_us >= BREATH_SAMPLE_STALE_US) {
        return BREATH_STOP_STALE_SAMPLE;
    }
    for (i = 0; i < BREATH_ADC_CHANNEL_COUNT; i++) {
        if (inputs->ntc[i].stale) {
            return BREATH_STOP_STALE_SAMPLE;
        }
        if (inputs->ntc[i].fault != BREATH_NTC_FAULT_NONE) {
            return BREATH_STOP_SENSOR_FAULT;
        }
        if (!inputs->ntc[i].conservative_ok) {
            return BREATH_STOP_SENSOR_FAULT;
        }
    }
    /* No software temperature cutoff: the bonded thermal cutoff and the self-limiting PTC cover the element. */
    return BREATH_STOP_NONE;
}

breath_result_t breath_logic_request(breath_logic_t *state, const breath_request_t *request,
                                     const breath_inputs_t *inputs, uint64_t now_us, breath_effects_t *fx)
{
    breath_inputs_t empty = {0}; /* Readiness source when the caller passes no inputs. */
    breath_stop_reason_t abort_reason; /* First reason that forbids heating. */

    if (state == NULL || request == NULL || fx == NULL) {
        return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
    }
    fx_clear(fx);
    if (inputs == NULL) {
        inputs = &empty;
    }
    update_readiness(state, inputs);
    update_sensor_inhibit(state, inputs, now_us);
    if ((state->ota_active || inputs->ota_active) && request->kind != BREATH_REQUEST_STOP) {
        return breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_OTA);
    }
    switch (request->kind) {
    case BREATH_REQUEST_LED:
        if (request->duration_ms < BREATH_LED_MIN_MS || request->duration_ms > BREATH_LED_MAX_MS ||
            !led_gpio_valid(request->gpio)) {
            return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
        }
        if (state->locked) {
            return breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_LOCKED);
        }
        if (state->state != BREATH_OUTPUT_IDLE) {
            return breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_ACTIVE_TEST);
        }
        state->state = BREATH_OUTPUT_LED;
        state->led_on = true;
        state->led_gpio = (int8_t)request->gpio;
        state->led_deadline_us = now_us + (uint64_t)request->duration_ms * 1000u;
        test_begin(state, BREATH_TEST_LED, request->duration_ms, now_us);
        fx->led_set = true;
        fx->led_on = true;
        fx->led_gpio = (int8_t)request->gpio;
        fx->led_deadline_us = state->led_deadline_us;
        fx->publish = true;
        fx->test_started = true;
        fx->test_kind = BREATH_TEST_LED;
        return breath_result_make(BREATH_STATUS_STARTED, BREATH_REASON_STARTED);
    case BREATH_REQUEST_BLOWER:
        if (!request->on) {
            if (state->state == BREATH_OUTPUT_HEATER_PRERUN || state->state == BREATH_OUTPUT_HEATER_PULSE ||
                state->state == BREATH_OUTPUT_HEATER_POSTRUN) {
                return breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_ACTIVE_TEST);
            }
            if (state->state == BREATH_OUTPUT_BLOWER) {
                state->blower_on = false;
                state->blower_deadline_us = 0u;
                test_end(state, BREATH_OUTCOME_ABORTED, BREATH_STOP_OPERATOR, now_us);
                state->state = BREATH_OUTPUT_IDLE;
                fx->blower_set = true;
                fx->blower_on = false;
                fx->publish = true;
                fx->test_ended = true;
                fx->test_kind = BREATH_TEST_BLOWER;
                fx->stop_reason = BREATH_STOP_OPERATOR;
                return breath_result_make(BREATH_STATUS_OK, BREATH_REASON_STOP_REQUESTED);
            }
            if (state->state == BREATH_OUTPUT_LED) {
                return breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_ACTIVE_TEST);
            }
            return breath_result_make(BREATH_STATUS_OK, BREATH_REASON_ALREADY_OFF);
        }
        if (request->duration_ms < BREATH_BLOWER_MIN_MS || request->duration_ms > BREATH_BLOWER_MAX_MS) {
            return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
        }
        if (state->state == BREATH_OUTPUT_BLOWER) {
            /* A second on request never extends the original deadline. */
            return breath_result_make(BREATH_STATUS_OK, BREATH_REASON_COMPLETED);
        }
        if (state->locked) {
            return breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_LOCKED);
        }
        if (state->state != BREATH_OUTPUT_IDLE) {
            return breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_ACTIVE_TEST);
        }
        state->state = BREATH_OUTPUT_BLOWER;
        state->blower_on = true;
        state->blower_deadline_us = now_us + (uint64_t)request->duration_ms * 1000u;
        test_begin(state, BREATH_TEST_BLOWER, request->duration_ms, now_us);
        fx->blower_set = true;
        fx->blower_on = true;
        fx->blower_deadline_us = state->blower_deadline_us;
        fx->publish = true;
        fx->test_started = true;
        fx->test_kind = BREATH_TEST_BLOWER;
        return breath_result_make(BREATH_STATUS_STARTED, BREATH_REASON_STARTED);
    case BREATH_REQUEST_HEATER:
        if (request->duration_ms < BREATH_HEATER_MIN_MS || request->duration_ms > BREATH_HEATER_MAX_MS) {
            return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
        }
        if (state->locked) {
            return breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_LOCKED);
        }
        if (state->pulse_consumed) {
            return breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_PULSE_CONSUMED);
        }
        if (state->state != BREATH_OUTPUT_IDLE) {
            return breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_ACTIVE_TEST);
        }
        if (!inputs->deadline_ready) {
            return breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_DEADLINE_UNAVAILABLE);
        }
        if (!inputs->watchdog_ready) {
            return breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_WATCHDOG_UNAVAILABLE);
        }
        if (!inputs->driver_ok) {
            return breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_DRIVER_FAULT);
        }
        abort_reason = breath_heater_abort_reason(inputs, now_us);
        if (abort_reason == BREATH_STOP_DRIVER_FAULT) {
            return breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_DRIVER_FAULT);
        }
        if (abort_reason == BREATH_STOP_WATCHDOG) {
            return breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_WATCHDOG_UNAVAILABLE);
        }
        if (abort_reason == BREATH_STOP_OTA) {
            return breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_OTA);
        }
        if (abort_reason != BREATH_STOP_NONE) {
            return breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_SENSOR);
        }
        if (request->target_c != 0u &&
            (request->target_c < BREATH_HEATER_TARGET_MIN_C || request->target_c > BREATH_HEATER_TARGET_MAX_C)) {
            return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
        }
        /* The blower starts first. Its hardware deadline covers the pre-run, the pulse, and the longest post-run; the
         * heater-off transition moves it to the post-run maximum. */
        state->state = BREATH_OUTPUT_HEATER_PRERUN;
        state->blower_on = true;
        state->prerun_end_us = now_us + BREATH_HEATER_PRERUN_US;
        state->blower_deadline_us = state->prerun_end_us + (uint64_t)request->duration_ms * 1000u + BREATH_POSTRUN_MAX_US;
        state->pulse_duration_ms = request->duration_ms;
        state->pulse_target_c = request->target_c;
        test_begin(state, BREATH_TEST_HEATER, request->duration_ms, now_us);
        update_element_peak(state, inputs);
        fx->blower_set = true;
        fx->blower_on = true;
        fx->blower_deadline_us = state->blower_deadline_us;
        fx->publish = true;
        fx->test_started = true;
        fx->test_kind = BREATH_TEST_HEATER;
        return breath_result_make(BREATH_STATUS_STARTED, BREATH_REASON_STARTED);
    case BREATH_REQUEST_STOP:
        if (state->state == BREATH_OUTPUT_LED) {
            state->led_on = false;
            state->led_deadline_us = 0u;
            state->led_gpio = -1;
            test_end(state, BREATH_OUTCOME_ABORTED, BREATH_STOP_OPERATOR, now_us);
            state->state = BREATH_OUTPUT_IDLE;
            fx->led_set = true;
            fx->led_on = false;
            fx->publish = true;
            fx->test_ended = true;
            fx->test_kind = BREATH_TEST_LED;
            fx->stop_reason = BREATH_STOP_OPERATOR;
        } else if (state->state == BREATH_OUTPUT_HEATER_PRERUN || state->state == BREATH_OUTPUT_HEATER_PULSE) {
            abort_heater(state, BREATH_STOP_OPERATOR, now_us, fx);
        }
        return breath_result_make(BREATH_STATUS_OK, BREATH_REASON_STOP_REQUESTED);
    case BREATH_REQUEST_NONE:
    default:
        return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
    }
}

void breath_logic_step(breath_logic_t *state, const breath_inputs_t *inputs, uint64_t now_us, breath_effects_t *fx)
{
    breath_inputs_t empty = {0};      /* Readiness source when the caller passes no inputs. */
    breath_stop_reason_t abort_reason; /* First reason that forbids heating. */

    if (state == NULL || fx == NULL) {
        return;
    }
    fx_clear(fx);
    if (inputs == NULL) {
        inputs = &empty;
    }
    update_readiness(state, inputs);
    update_sensor_inhibit(state, inputs, now_us);
    switch (state->state) {
    case BREATH_OUTPUT_LED:
        if (breath_deadline_due(now_us, state->led_deadline_us)) {
            state->led_on = false;
            state->led_deadline_us = 0u;
            state->led_gpio = -1;
            test_end(state, BREATH_OUTCOME_COMPLETE, BREATH_STOP_COMPLETE, now_us);
            state->state = BREATH_OUTPUT_IDLE;
            fx->led_set = true;
            fx->led_on = false;
            fx->publish = true;
            fx->test_ended = true;
            fx->test_kind = BREATH_TEST_LED;
            fx->stop_reason = BREATH_STOP_COMPLETE;
        }
        break;
    case BREATH_OUTPUT_BLOWER:
        if (breath_deadline_due(now_us, state->blower_deadline_us)) {
            state->blower_on = false;
            state->blower_deadline_us = 0u;
            test_end(state, BREATH_OUTCOME_COMPLETE, BREATH_STOP_COMPLETE, now_us);
            state->state = BREATH_OUTPUT_IDLE;
            fx->blower_set = true;
            fx->blower_on = false;
            fx->publish = true;
            fx->test_ended = true;
            fx->test_kind = BREATH_TEST_BLOWER;
            fx->stop_reason = BREATH_STOP_COMPLETE;
        }
        break;
    case BREATH_OUTPUT_HEATER_PRERUN:
        abort_reason = breath_heater_abort_reason(inputs, now_us);
        if (abort_reason != BREATH_STOP_NONE) {
            abort_heater(state, abort_reason, now_us, fx);
        } else if (breath_deadline_due(now_us, state->prerun_end_us)) {
            /* Consume the allowance immediately before the first heater-on write. */
            state->pulse_consumed = true;
            state->state = BREATH_OUTPUT_HEATER_PULSE;
            state->heater_on = true;
            state->heater_deadline_us = now_us + (uint64_t)state->pulse_duration_ms * 1000u;
            state->test.heater_on_us = now_us;
            state->test.stop_reason = BREATH_STOP_NONE;
            update_element_peak(state, inputs);
            fx->heater_set = true;
            fx->heater_on = true;
            fx->heater_arm_generation = inputs->kill_generation;
            fx->heater_deadline_us = state->heater_deadline_us;
            fx->publish = true;
        }
        break;
    case BREATH_OUTPUT_HEATER_PULSE:
        update_element_peak(state, inputs);
        abort_reason = breath_heater_abort_reason(inputs, now_us);
        if (inputs->heater_forced_off_us != 0u && inputs->heater_forced_off_us < state->heater_deadline_us) {
            /* The ISR drove the heater low before the requested end: the owner missed the freshness bound. Anchor the
             * post-run and its 300 s limit at the physical heater-off time. */
            abort_heater(state, BREATH_STOP_STALE_SAMPLE, inputs->heater_forced_off_us, fx);
        } else if (abort_reason != BREATH_STOP_NONE) {
            abort_heater(state, abort_reason, now_us, fx);
        } else if (breath_deadline_due(now_us, state->heater_deadline_us) ||
                   (state->pulse_target_c != 0u && hottest_estimate(inputs) >= (double)state->pulse_target_c)) {
            /* The requested duration ended or the target was reached: a normal completion, not an abort. */
            if (!breath_deadline_due(now_us, state->heater_deadline_us)) {
                state->test.stop_reason = BREATH_STOP_TARGET;
                state->last_stop = BREATH_STOP_TARGET;
            }
            state->heater_on = false;
            state->heater_deadline_us = 0u;
            state->test.have_heater_off = true;
            state->test.heater_off_us = now_us;
            begin_postrun(state, now_us, fx);
            fx->heater_set = true;
            fx->heater_on = false;
            fx->publish = true;
        }
        break;
    case BREATH_OUTPUT_HEATER_POSTRUN:
        if (breath_deadline_due(now_us, state->blower_deadline_us) ||
            (now_us - state->postrun_start_us >= BREATH_POSTRUN_MIN_US && cooled(inputs, now_us))) {
            finish_postrun(state, now_us, fx);
        }
        break;
    case BREATH_OUTPUT_IDLE:
    case BREATH_OUTPUT_LOCKED:
    default:
        break;
    }
}

void breath_logic_ota(breath_logic_t *state, bool active, uint64_t now_us, breath_effects_t *fx)
{
    if (state == NULL || fx == NULL) {
        return;
    }
    fx_clear(fx);
    state->ota_active = active;
    if (active) {
        if (state->state == BREATH_OUTPUT_LED) {
            state->led_on = false;
            state->led_deadline_us = 0u;
            state->led_gpio = -1;
            test_end(state, BREATH_OUTCOME_ABORTED, BREATH_STOP_OTA, now_us);
            state->state = BREATH_OUTPUT_IDLE;
            fx->led_set = true;
            fx->led_on = false;
            fx->test_ended = true;
            fx->test_kind = BREATH_TEST_LED;
            fx->stop_reason = BREATH_STOP_OTA;
        } else if (state->state == BREATH_OUTPUT_HEATER_PRERUN || state->state == BREATH_OUTPUT_HEATER_PULSE) {
            abort_heater(state, BREATH_STOP_OTA, now_us, fx);
        }
    }
    fx->publish = true;
}

void breath_logic_fault(breath_logic_t *state, breath_stop_reason_t reason, uint64_t now_us, breath_effects_t *fx)
{
    bool was_running; /* True when a test was still running. */

    if (state == NULL || fx == NULL) {
        return;
    }
    fx_clear(fx);
    was_running = state->test.kind != BREATH_TEST_NONE && state->test.outcome == BREATH_OUTCOME_RUNNING;
    if (state->heater_on && state->test.heater_on_us != 0u) {
        state->test.have_heater_off = true;
        state->test.heater_off_us = now_us;
    }
    state->heater_on = false;
    state->blower_on = false;
    state->led_on = false;
    state->led_gpio = -1;
    state->heater_deadline_us = 0u;
    state->blower_deadline_us = 0u;
    state->led_deadline_us = 0u;
    state->lock_after_postrun = false;
    state->locked = true;
    if (reason == BREATH_STOP_DRIVER_FAULT) {
        state->driver_fault = true;
    }
    if (was_running) {
        state->test.outcome = BREATH_OUTCOME_ABORTED;
        state->test.stop_reason = reason;
        state->test.have_ended = true;
        state->test.ended_us = now_us;
    }
    state->last_stop = reason;
    state->state = BREATH_OUTPUT_LOCKED;
    fx->heater_set = true;
    fx->heater_on = false;
    fx->blower_set = true;
    fx->blower_on = false;
    fx->led_set = true;
    fx->led_on = false;
    fx->publish = true;
    fx->test_ended = was_running;
    fx->test_kind = state->test.kind;
    fx->stop_reason = reason;
}

void breath_logic_snapshot(const breath_logic_t *state, uint64_t now_us, breath_output_snapshot_t *out)
{
    if (state == NULL || out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->state = state->state;
    out->heater_commanded_on = state->heater_on;
    out->blower_commanded_on = state->blower_on;
    out->led_gpio = state->led_on ? state->led_gpio : -1;
    out->heater_pulse_consumed = state->pulse_consumed;
    out->test_sequence = state->test_sequence;
    out->last_stop_reason = state->last_stop;
    out->have_last_test = state->test.kind != BREATH_TEST_NONE;
    if (out->have_last_test) {
        out->last_test = state->test;
    }
    if (!state->deadline_ready) {
        out->heater_inhibit = BREATH_INHIBIT_DEADLINE;
    } else if (!state->watchdog_ready) {
        out->heater_inhibit = BREATH_INHIBIT_WATCHDOG;
    } else if (state->driver_fault) {
        out->heater_inhibit = BREATH_INHIBIT_DRIVER;
    } else if (state->ota_active) {
        out->heater_inhibit = BREATH_INHIBIT_OTA;
    } else if (state->locked) {
        out->heater_inhibit = BREATH_INHIBIT_LOCKED;
    } else if (state->pulse_consumed) {
        out->heater_inhibit = BREATH_INHIBIT_PULSE_CONSUMED;
    } else if (state->state != BREATH_OUTPUT_IDLE) {
        out->heater_inhibit = BREATH_INHIBIT_TEST_ACTIVE;
    } else if (state->sensor_inhibit) {
        out->heater_inhibit = BREATH_INHIBIT_SENSOR;
    } else {
        out->heater_inhibit = BREATH_INHIBIT_NONE;
    }
    out->heater_admission_ready = out->heater_inhibit == BREATH_INHIBIT_NONE;
    if (state->state == BREATH_OUTPUT_HEATER_PULSE) {
        out->heater_remaining_ms = remaining_ms(now_us, state->heater_deadline_us);
    }
    if (state->blower_on) {
        out->blower_remaining_ms = remaining_ms(now_us, state->blower_deadline_us);
    }
}

void breath_hub_init(breath_hub_t *hub)
{
    if (hub != NULL) {
        memset(hub, 0, sizeof(*hub));
    }
}

void breath_hub_set_kill_generation(breath_hub_t *hub, uint32_t generation)
{
    if (hub != NULL) {
        hub->kill_generation = generation;
    }
}

/** Frees a completion slot and advances its generation. */
static void slot_free(breath_slot_t *slot)
{
    slot->phase = BREATH_SLOT_FREE;
    slot->waiter = false;
    slot->generation++;
}

/** Completes the slot of a queued request. A waiter that left only lets the slot be reused. */
static void slot_complete(breath_hub_t *hub, const breath_queue_item_t *item, breath_result_t result)
{
    breath_slot_t *slot; /* Completion slot of the request. */

    if (item->slot == BREATH_SLOT_NONE || item->slot >= BREATH_SLOT_COUNT) {
        return;
    }
    slot = &hub->slots[item->slot];
    if (slot->generation != item->slot_generation) {
        return;
    }
    slot->result = result;
    slot->phase = BREATH_SLOT_DONE;
    if (!slot->waiter) {
        slot_free(slot);
    }
}

bool breath_hub_reserve(breath_hub_t *hub, uint16_t *slot, uint32_t *generation)
{
    unsigned i; /* Slot index. */

    if (hub == NULL || slot == NULL || generation == NULL) {
        return false;
    }
    for (i = 0; i < BREATH_SLOT_COUNT; i++) {
        if (hub->slots[i].phase == BREATH_SLOT_FREE) {
            hub->slots[i].phase = BREATH_SLOT_RESERVED;
            hub->slots[i].waiter = true;
            *slot = (uint16_t)i;
            *generation = hub->slots[i].generation;
            return true;
        }
    }
    return false;
}

void breath_hub_release(breath_hub_t *hub, uint16_t slot, uint32_t generation)
{
    breath_slot_t *entry; /* Slot under release. */

    if (hub == NULL || slot >= BREATH_SLOT_COUNT) {
        return;
    }
    entry = &hub->slots[slot];
    if (entry->generation != generation) {
        return;
    }
    switch (entry->phase) {
    case BREATH_SLOT_RESERVED:
    case BREATH_SLOT_DONE:
        slot_free(entry);
        break;
    case BREATH_SLOT_QUEUED:
    case BREATH_SLOT_EXECUTING:
        entry->waiter = false;
        break;
    case BREATH_SLOT_FREE:
    default:
        break;
    }
}

bool breath_hub_submit(breath_hub_t *hub, const breath_request_t *request, uint64_t now_us, uint16_t slot,
                       uint32_t generation, breath_result_t *rejected)
{
    breath_queue_item_t *item; /* New queue entry. */
    bool use_slot;             /* True when a waiter holds a reserved slot. */

    if (hub == NULL || request == NULL || rejected == NULL) {
        if (rejected != NULL) {
            *rejected = breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
        }
        return false;
    }
    use_slot = slot != BREATH_SLOT_NONE;
    if (use_slot) {
        if (slot >= BREATH_SLOT_COUNT || hub->slots[slot].generation != generation ||
            hub->slots[slot].phase != BREATH_SLOT_RESERVED) {
            *rejected = breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_QUEUE_FULL);
            return false;
        }
    }
    if (hub->q_count >= BREATH_QUEUE_DEPTH) {
        *rejected = breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_QUEUE_FULL);
        if (use_slot) {
            slot_free(&hub->slots[slot]);
        }
        return false;
    }
    item = &hub->q[(hub->q_head + hub->q_count) % BREATH_QUEUE_DEPTH];
    memset(item, 0, sizeof(*item));
    item->request = *request;
    item->queued_us = now_us;
    item->deadline_us = now_us + BREATH_CMD_DEADLINE_US;
    item->slot = slot;
    item->slot_generation = generation;
    item->admission_sequence = ++hub->next_sequence;
    item->kill_generation = hub->kill_generation;
    hub->q_count++;
    if (use_slot) {
        hub->slots[slot].phase = BREATH_SLOT_QUEUED;
    }
    return true;
}

bool breath_hub_next(breath_hub_t *hub, uint64_t now_us, breath_queue_item_t *out)
{
    breath_queue_item_t item; /* Entry taken from the ring. */
    breath_result_t rejected; /* Result for an expired or invalidated request. */

    if (hub == NULL || out == NULL) {
        return false;
    }
    while (hub->q_count > 0u) {
        item = hub->q[hub->q_head];
        hub->q_head = (uint8_t)((hub->q_head + 1u) % BREATH_QUEUE_DEPTH);
        hub->q_count--;
        if (item.kill_generation != hub->kill_generation) {
            rejected = breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_OTA);
            slot_complete(hub, &item, rejected);
            continue;
        }
        if (now_us > item.deadline_us) {
            rejected = breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_EXPIRED);
            slot_complete(hub, &item, rejected);
            continue;
        }
        if (item.slot != BREATH_SLOT_NONE && item.slot < BREATH_SLOT_COUNT &&
            hub->slots[item.slot].generation == item.slot_generation) {
            hub->slots[item.slot].phase = BREATH_SLOT_EXECUTING;
        }
        *out = item;
        return true;
    }
    return false;
}

void breath_hub_finish(breath_hub_t *hub, const breath_queue_item_t *item, breath_result_t result)
{
    if (hub == NULL || item == NULL) {
        return;
    }
    slot_complete(hub, item, result);
}

breath_wait_t breath_hub_wait(breath_hub_t *hub, uint16_t slot, uint32_t generation, uint64_t queued_us,
                              uint64_t now_us, breath_result_t *out)
{
    breath_slot_t *entry; /* Slot under the ticket. */

    if (hub == NULL || out == NULL || slot >= BREATH_SLOT_COUNT) {
        if (out != NULL) {
            *out = breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_EXPIRED);
        }
        return BREATH_WAIT_STALE;
    }
    entry = &hub->slots[slot];
    if (entry->generation != generation) {
        *out = breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_EXPIRED);
        return BREATH_WAIT_STALE;
    }
    if (entry->phase == BREATH_SLOT_DONE) {
        *out = entry->result;
        slot_free(entry);
        return BREATH_WAIT_DONE;
    }
    if (entry->phase == BREATH_SLOT_FREE) {
        *out = breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_EXPIRED);
        return BREATH_WAIT_STALE;
    }
    if (now_us >= queued_us + BREATH_CMD_WAIT_US) {
        entry->waiter = false;
        *out = breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_EXPIRED);
        return BREATH_WAIT_TIMEOUT;
    }
    return BREATH_WAIT_PENDING;
}

unsigned breath_hub_slots_used(const breath_hub_t *hub)
{
    unsigned used = 0; /* Number of non-free slots. */
    unsigned i;        /* Slot index. */

    if (hub == NULL) {
        return 0;
    }
    for (i = 0; i < BREATH_SLOT_COUNT; i++) {
        if (hub->slots[i].phase != BREATH_SLOT_FREE) {
            used++;
        }
    }
    return used;
}


/* ------------------------------------------------------------------------------------------------
 * Heater lease
 * ---------------------------------------------------------------------------------------------- */

void breath_lease_init(breath_heater_lease_t *lease)
{
    if (lease != NULL) {
        memset(lease, 0, sizeof(*lease));
    }
}

bool breath_lease_renew(breath_heater_lease_t *lease, uint64_t now_us, uint64_t cap_us)
{
    uint64_t expires; /* Requested expiry. */

    if (lease == NULL) {
        return false;
    }
    expires = now_us + BREATH_HEATER_LEASE_US;
    if (cap_us != 0u && cap_us < expires) {
        expires = cap_us;
    }
    if (expires <= now_us) {
        breath_lease_cancel(lease);
        return false;
    }
    lease->valid = true;
    lease->granted_us = now_us;
    lease->expires_us = expires;
    lease->renewals++;
    return true;
}

bool breath_lease_expired(const breath_heater_lease_t *lease, uint64_t now_us)
{
    return lease != NULL && lease->valid && now_us >= lease->expires_us;
}

void breath_lease_cancel(breath_heater_lease_t *lease)
{
    if (lease != NULL) {
        lease->valid = false;
        lease->expires_us = 0u;
    }
}

/* ------------------------------------------------------------------------------------------------
 * Operating state machine
 * ---------------------------------------------------------------------------------------------- */

/** Returns the relative LED mask of the selected mode. */
static uint8_t owner_mode_mask(breath_mode_t mode)
{
    switch (mode) {
    case BREATH_MODE_AUTO:
        return 1u << 0;
    case BREATH_MODE_ON:
        return 1u << 1;
    case BREATH_MODE_DRY:
        return 1u << 2;
    case BREATH_MODE_OFF:
    default:
        return 0u;
    }
}

/** Latches the first fault of this operation. A latch that is already set keeps its first cause. */
static void owner_latch(breath_owner_state_t *state, breath_fault_code_t fault)
{
    if (!state->safety.latched) {
        state->safety.latched = true;
        state->safety.fault = fault;
        state->fault_seq++;
    }
}

/** Anchors the fixed blower postrun at the actual heater-off time. */
static void owner_postrun_anchor(breath_owner_state_t *state, uint64_t off_us)
{
    state->postrun_active = true;
    state->postrun_start_us = off_us;
}

/** Starts the fixed blower postrun at now_us when none runs. A running postrun keeps its deadline. */
static void owner_postrun_start(breath_owner_state_t *state, uint64_t now_us)
{
    if (!state->postrun_active) {
        owner_postrun_anchor(state, now_us);
    }
}

/**
 * Returns true when an ISR heater-off is the normal end of the Dry deadline: the armed lease was capped at that
 * deadline, the sample stayed valid past it, and the physical stop is at or after it.
 */
static bool dry_deadline_stop(const breath_owner_state_t *state, uint64_t off_us, uint64_t sample_valid_until_us)
{
    return state->policy.dry_running && state->policy.dry_end_us != 0u &&
           state->lease.expires_us == state->policy.dry_end_us &&
           sample_valid_until_us > state->policy.dry_end_us &&
           off_us >= state->policy.dry_end_us;
}

/** Returns true when the owner reached the Dry deadline with a lease capped at that deadline. */
static bool dry_deadline_due(const breath_owner_state_t *state, uint64_t now_us)
{
    return state->policy.dry_running && state->policy.dry_end_us != 0u &&
           state->lease.expires_us == state->policy.dry_end_us && now_us >= state->policy.dry_end_us;
}

/**
 * Takes the unit off, in contract order: heater off, lease cancelled, disabled, drying cancelled, RAM latch
 * cleared, prerun reset. The selected mode and a running postrun deadline are kept. Nothing is written to NVS.
 */
static void owner_off(breath_owner_state_t *state, uint64_t now_us)
{
    if (state->heater_cmd) {
        /* The operator stop is also a heater-off transition: anchor the postrun at its actual time. */
        owner_postrun_anchor(state, now_us);
    }
    state->heater_cmd = false;
    breath_lease_cancel(&state->lease);
    breath_thermostat_stop(&state->thermostat, now_us);
    state->enabled = false;
    breath_owner_drying_stop(state);
    breath_safety_clear(&state->safety);
    state->safety_out = (breath_safety_out_t){0};
    state->safety_out.inhibit_code = BREATH_INHIBIT_CODE_NONE;
    state->safety_out.fault = BREATH_FAULT_CODE_NONE;
    state->blower_start_us = 0u;
    state->op = BREATH_OP_OFF;
    state->reason = BREATH_REASON_USER;
}

/**
 * Latches the first owner-observed fault, drops the heater command, and starts the postrun for a new fault or an
 * actual heater-off transition. A repeated report of an existing fault does not restart a finished postrun.
 */
static void owner_fail(breath_owner_state_t *state, breath_fault_code_t fault, uint64_t now_us)
{
    bool was_on = state->heater_cmd; /* The fault stops a running heater. */
    bool new_fault = !state->safety.latched; /* The first cause. */

    owner_latch(state, fault);
    state->heater_cmd = false;
    breath_lease_cancel(&state->lease);
    breath_thermostat_stop(&state->thermostat, now_us);
    if (new_fault || was_on) {
        owner_postrun_start(state, now_us);
    }
}

bool breath_probe_output_supported(breath_request_kind_t kind)
{
    return kind != BREATH_REQUEST_LED && kind != BREATH_REQUEST_BLOWER && kind != BREATH_REQUEST_HEATER;
}

void breath_owner_init(breath_owner_state_t *state, uint64_t now_us)
{
    (void)now_us;
    if (state == NULL) {
        return;
    }
    memset(state, 0, sizeof(*state));
    state->selected = BREATH_MODE_AUTO;
    state->enabled = true;
    state->op = BREATH_OP_AUTO_WAIT;
    state->reason = BREATH_REASON_NO_PRINTER;
    breath_policy_init(&state->policy, &state->policy_out);
    breath_panel_init(&state->panel, NULL);
    breath_safety_init(&state->safety, &state->safety_out);
    breath_thermostat_init(&state->thermostat, &state->thermo_out);
    breath_lease_init(&state->lease);
    memset(&state->inputs, 0, sizeof(state->inputs));
    state->inputs.printer.tray_ams = -1;
    state->inputs.printer.tray_slot = -1;
    state->inputs.printer.bed_c = NAN;
    state->inputs.printer.bed_target_c = NAN;
    state->inputs.printer.nozzle_c = NAN;
    state->inputs.printer.nozzle_target_c = NAN;
    state->inputs.printer.chamber_c = NAN;
}

void breath_owner_set_mode(breath_owner_state_t *state, breath_mode_t mode, bool enabled, bool rearm,
                           uint64_t now_us)
{
    if (state == NULL) {
        return;
    }
    if (mode == BREATH_MODE_OFF) {
        /* A native Off is the Off path: the selected operating mode stays for the next enable. */
        owner_off(state, now_us);
        return;
    }
    if (mode == BREATH_MODE_AUTO && enabled && state->auto_rearm_required && !rearm) {
        /* OTA cancelled the previous session: Auto needs an explicit re-arm for this boot (finding F11). */
        state->selected = mode;
        state->enabled = false;
        state->op = BREATH_OP_HOLD;
        state->reason = BREATH_REASON_REARM;
        return;
    }
    state->selected = mode;
    state->enabled = enabled;
    if (enabled && mode != BREATH_MODE_OFF) {
        state->binding_block = false; /* An explicit mode command is a fresh start (contract 2.3). */
        state->auto_rearm_required = false;
        if (mode == BREATH_MODE_ON || mode == BREATH_MODE_DRY) {
            /* An explicit On or Dry start also clears a printer job block; Auto still needs rearm (finding S7). */
            state->policy.job_error_block = false;
        }
    }
    if (rearm) {
        breath_policy_rearm(&state->policy);
    }
    if (!enabled) {
        owner_off(state, now_us);
    }
}

bool breath_owner_set_enabled(breath_owner_state_t *state, bool enabled, bool rearm, uint64_t now_us)
{
    if (state == NULL) {
        return false;
    }
    if (enabled) {
        if (state->selected == BREATH_MODE_AUTO && state->auto_rearm_required && !rearm) {
            return false;
        }
        state->enabled = true;
        state->binding_block = false;
        state->auto_rearm_required = false;
        if (state->selected == BREATH_MODE_ON || state->selected == BREATH_MODE_DRY) {
            state->policy.job_error_block = false; /* An explicit On or Dry start clears the printer block (S7). */
        }
        if (rearm) {
            breath_policy_rearm(&state->policy);
        }
        return true;
    }
    owner_off(state, now_us);
    return true;
}

bool breath_owner_drying_start(breath_owner_state_t *state, uint8_t hours, uint64_t now_us)
{
    if (state == NULL || state->selected != BREATH_MODE_DRY || hours == 0u) {
        return false;
    }
    if (state->policy.dry_running) {
        return true; /* Repeated start while running: never restart or extend (finding F12). */
    }
    state->policy.dry_running = true;
    state->policy.dry_start_us = now_us;
    state->policy.dry_end_us = now_us + (uint64_t)hours * 3600000000ull;
    state->binding_block = false; /* An explicit start is a fresh start. */
    state->policy.job_error_block = false; /* An explicit Dry start clears a printer error block (finding S7). */
    return true;
}

void breath_owner_drying_stop(breath_owner_state_t *state)
{
    if (state != NULL) {
        state->policy.dry_running = false;
        state->policy.dry_end_us = 0u;
    }
}

void breath_owner_ota_cancel(breath_owner_state_t *state, uint64_t now_us)
{
    if (state == NULL) {
        return;
    }
    if (state->heater_cmd) {
        /* The OTA stop is a heater-off transition: anchor the postrun at the actual time. */
        owner_postrun_anchor(state, now_us);
    }
    state->enabled = false;
    state->heater_cmd = false;
    breath_lease_cancel(&state->lease);
    breath_thermostat_stop(&state->thermostat, now_us);
    breath_owner_drying_stop(state);
    state->auto_rearm_required = true;
    state->op = BREATH_OP_UPDATE;
    state->reason = BREATH_REASON_UPDATE;
}

void breath_owner_arm_refused(breath_owner_state_t *state, bool ota, uint64_t now_us)
{
    if (state == NULL) {
        return;
    }
    state->heater_cmd = false;
    breath_lease_cancel(&state->lease);
    breath_thermostat_stop(&state->thermostat, now_us);
    if (!ota) {
        owner_fail(state, BREATH_FAULT_STALE, now_us);
    } else {
        owner_postrun_start(state, now_us);
    }
}

void breath_owner_driver_failed(breath_owner_state_t *state, uint64_t now_us)
{
    if (state == NULL) {
        return;
    }
    owner_fail(state, BREATH_FAULT_DRIVER, now_us);
}

bool breath_owner_driver_failoff_required(breath_output_fault_t failed)
{
    /* A failed blower write may leave the blower high; an unknown failure also refuses to leave any output high. */
    return failed != BREATH_OUTPUT_FAULT_HEATER && failed != BREATH_OUTPUT_FAULT_LED;
}

void breath_owner_step(breath_owner_state_t *state, const breath_owner_inputs_t *inputs, uint64_t now_us,
                       breath_effects_t *fx)
{
    breath_safety_inputs_t safety_in = {0}; /* Safety inputs of this pass. */
    bool pass_valid;                        /* Every heat-authorizing check passed. */
    bool heat_wanted;                       /* The policy, thermostat, and admission request heat. */
    bool blower_needed;                     /* Airflow of this pass. */
    bool heater_on;                         /* Applied heater command of this pass. */
    bool blower_on;                         /* Applied blower command of this pass. */
    bool prerun_ok;                         /* The blower pre-run completed. */
    uint8_t mask = 0u;                      /* Solid LED bits. */
    uint8_t blink = 0u;                     /* Blinking LED bits. */

    if (state == NULL || fx == NULL) {
        return;
    }
    fx_clear(fx);
    if (inputs == NULL) {
        static const breath_owner_inputs_t none = {0}; /* No inputs: every admission check fails. */
        inputs = &none;
    }
    state->inputs = *inputs;

    /* The panel is the operator path: a debounced key request goes through the same owner commands. */
    {
        breath_panel_input_t panel_in = {
            .pressed_mask = inputs->panel_pressed_mask,
            .ota_active = inputs->ota_active,
            .printer_problem = inputs->printer.bound && !inputs->printer.live,
            .hotspot_on = inputs->ap_blink,
            .heater_on = state->heater_cmd,
            .blower_on = state->blower_cmd,
            .owner_ok = inputs->deadline_ready && inputs->watchdog_ready,
        };
        breath_panel_out_t panel_out; /* Debounced request and indication. */

        breath_panel_step(&state->panel, &panel_in, state->selected, state->enabled, now_us, &panel_out);
        if (panel_out.have_request) {
            if (panel_out.request.cmd == BREATH_CMD_MODE) {
                breath_owner_set_mode(state, panel_out.request.mode, panel_out.request.enable,
                                      panel_out.request.rearm, now_us);
            } else if (panel_out.request.cmd == BREATH_CMD_ENABLE) {
                (void)breath_owner_set_enabled(state, panel_out.request.enable, false, now_us);
            }
        }
    }

    /* An OTA start cancels the active session and requires a fresh operator start (finding F11). */
    if (inputs->ota_active && state->enabled) {
        breath_owner_ota_cancel(state, now_us);
    }
    /* Removing a printer binding stops the session; a new explicit start is required (contract 2.3, finding F6). */
    if (state->binding_bound && !inputs->printer.bound) {
        if (state->heater_cmd) {
            owner_postrun_anchor(state, now_us);
        }
        state->heater_cmd = false;
        breath_lease_cancel(&state->lease);
        breath_thermostat_stop(&state->thermostat, now_us);
        breath_owner_drying_stop(state);
        state->binding_block = true;
    }
    state->binding_bound = inputs->printer.bound;

    /* 1. Reconcile an ISR heater-off record before any new arm. A consumed record is never reused. */
    if (inputs->isr_off_seq != 0u && inputs->isr_off_seq != state->isr_seq_seen) {
        uint64_t off_us = inputs->isr_off_us != 0u ? inputs->isr_off_us : now_us; /* Actual off time. */

        state->isr_seq_seen = inputs->isr_off_seq;
        if (state->heater_cmd) {
            if (dry_deadline_stop(state, off_us, inputs->sample_valid_until_us)) {
                /* The Dry deadline is a normal stop, not a stale-sample fault. */
                state->heater_cmd = false;
                breath_lease_cancel(&state->lease);
                breath_thermostat_stop(&state->thermostat, off_us);
                owner_postrun_anchor(state, off_us);
            } else {
                owner_fail(state, BREATH_FAULT_STALE, off_us);
            }
        }
    }
    /* 2. An expired lease is a fault, except at the normal Dry deadline. */
    if (state->heater_cmd && breath_lease_expired(&state->lease, now_us)) {
        if (dry_deadline_due(state, now_us)) {
            state->heater_cmd = false;
            breath_lease_cancel(&state->lease);
            breath_thermostat_stop(&state->thermostat, now_us);
            owner_postrun_anchor(state, now_us);
        } else {
            owner_fail(state, BREATH_FAULT_LEASE, now_us);
        }
    }

    safety_in.chamber = &inputs->chamber;
    safety_in.element = &inputs->element;
    safety_in.printer = &inputs->printer;
    safety_in.heater_commanded = state->heater_cmd;
    safety_in.blower_commanded = state->blower_cmd;
    safety_in.enabled = state->enabled;
    safety_in.strap_ok = inputs->strap_ok;
    safety_in.driver_ok = inputs->driver_ok;
    safety_in.owner_ok = inputs->deadline_ready && inputs->watchdog_ready;
    safety_in.ota_active = inputs->ota_active;
    breath_safety_step_ex(&state->safety, &safety_in, now_us, &state->safety_out);
    if (state->safety_out.latch_new) {
        /* Every fault does the same thing: heater off, cancel the lease, then the fixed postrun. */
        state->fault_seq++;
        state->heater_cmd = false;
        breath_lease_cancel(&state->lease);
        breath_thermostat_stop(&state->thermostat, now_us);
        owner_postrun_start(state, now_us);
    }

    /* Continuous healthy printer data: eligible demand resumes only after BREATH_PRINTER_RECONNECT_US. */
    if (inputs->printer.bound) {
        if (!inputs->printer.live) {
            state->healthy_running = false;
        } else if (!state->healthy_running) {
            state->healthy_running = true;
            state->healthy_since_us = now_us;
        }
    } else {
        state->healthy_running = false;
    }

    /* 3. Policy, then thermostat. */
    state->op = breath_policy_step(&inputs->settings, &inputs->printer, &inputs->chamber, state->selected,
                                   state->enabled, now_us, &state->policy, &state->policy_out);
    state->reason = state->policy_out.reason;
    breath_thermostat_step(&state->thermostat, state->policy_out.target_c,
                           state->policy_out.demand == BREATH_DEMAND_HEAT, &inputs->chamber, now_us,
                           &state->thermo_out);

    pass_valid = inputs->deadline_ready && inputs->watchdog_ready && inputs->driver_ok && inputs->strap_ok &&
                 !inputs->ota_active && !state->safety.latched && inputs->chamber.valid && inputs->element.valid;
    if (pass_valid) {
        uint64_t lease_cap = state->policy.dry_running ? state->policy.dry_end_us : 0u; /* Dry deadline or none. */

        (void)breath_lease_renew(&state->lease, now_us, lease_cap);
    } else {
        breath_lease_cancel(&state->lease);
    }

    /* 4. Heat decision. A fault, a hold, or a missing admission check refuses heat; the thermostat owns the band. */
    heat_wanted = pass_valid && state->policy_out.demand == BREATH_DEMAND_HEAT && state->safety_out.heat_allowed &&
                  !state->binding_block && state->thermo_out.heat_request &&
                  (!inputs->printer.bound ||
                   (state->healthy_running && now_us - state->healthy_since_us >= BREATH_PRINTER_RECONNECT_US));
    if (state->heater_cmd && !heat_wanted) {
        /* The actual heater-off time anchors the fixed postrun. */
        breath_thermostat_stop(&state->thermostat, now_us);
        owner_postrun_anchor(state, now_us);
    }
    if (state->postrun_active && now_us - state->postrun_start_us >= BREATH_BLOWER_POSTRUN_US) {
        state->postrun_active = false;
    }

    /* The blower runs for heat, for policy filtration, and for the postrun. HEAT demand alone never holds it. */
    blower_needed = heat_wanted || state->policy_out.demand == BREATH_DEMAND_FILTER || state->postrun_active;
    if (blower_needed && state->blower_start_us == 0u) {
        state->blower_start_us = now_us;
    }
    if (!blower_needed) {
        state->blower_start_us = 0u;
    }
    blower_on = blower_needed;
    prerun_ok = state->blower_cmd && state->blower_start_us != 0u &&
                now_us - state->blower_start_us >= BREATH_HEATER_PRERUN_US;
    heater_on = heat_wanted && prerun_ok && state->lease.valid && !state->safety.latched;
    if (heater_on) {
        state->postrun_active = false; /* Heat wants the blower anyway; the next off transition re-anchors. */
    }
    state->heater_cmd = heater_on;
    /* The heater level is part of every pass, so an abort or a lease fault turns it off in the same pass. */
    fx->heater_set = true;
    fx->heater_on = heater_on;
    fx->heater_deadline_us = heater_on ? state->lease.expires_us : 0u;
    fx->heater_arm_generation = inputs->kill_generation;
    fx->heater_reconciled_seq = 0u; /* The driver record is consumed; a later ISR bump refuses this arm. */
    fx->heater_lease = heater_on;
    fx->heater_lease_us = heater_on ? BREATH_HEATER_LEASE_US : 0u;
    state->blower_cmd = blower_on;
    fx->blower_set = true;
    fx->blower_on = blower_on;
    fx->blower_deadline_us = blower_on ? now_us + BREATH_HEATER_LEASE_US + BREATH_POSTRUN_MAX_US : 0u;

    /* 5. Four-bit LED mask with the contract 4 priorities. */
    if (state->enabled && state->selected != BREATH_MODE_OFF) {
        mask |= owner_mode_mask(state->selected);
        if (state->selected == BREATH_MODE_AUTO && inputs->printer.bound && !inputs->printer.live) {
            blink |= 1u << 0; /* Lost-printer blink overrides the Auto solid indication. */
        }
        if (state->selected == BREATH_MODE_DRY && inputs->ap_blink) {
            blink |= 1u << 2; /* AP blink overrides the Dry solid indication. */
        }
    }
    if (heater_on) {
        blink |= 1u << 3; /* Heater-active blink overrides the Power solid indication. */
    } else if (blower_on) {
        mask |= 1u << 3; /* Power solid while an operating action is active. */
    }
    if (inputs->ota_active) {
        mask = 0u;
        blink = 0u;
        state->op = BREATH_OP_UPDATE;
        state->reason = BREATH_REASON_UPDATE;
    }
    fx->led_mask_set = true;
    fx->led_mask = mask;
    fx->led_blink_mask = blink;
    state->led_mask = mask;
    state->led_blink_mask = blink;
    fx->cooling = state->postrun_active;
    fx->publish = true;
    if (state->safety.latched) {
        state->op = BREATH_OP_FAULT;
        state->reason = BREATH_REASON_NATIVE_NONE;
    } else if (state->postrun_active) {
        state->op = BREATH_OP_COOLDOWN;
        state->reason = BREATH_REASON_COOLDOWN;
    } else if (heater_on) {
        state->op = BREATH_OP_HEATING;
        state->reason = BREATH_REASON_RISING;
    }
    (void)mask;
    (void)blink;
}
