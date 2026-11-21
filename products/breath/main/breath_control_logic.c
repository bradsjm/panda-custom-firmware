/**
 * Pure output-test state machine of the Panda Breath. It owns admission, the one-pulse rule, the pre-run and
 * post-run, the element cutoff, the request queue deadlines, and the completion slots. It performs no I/O: the
 * owner task applies breath_effects_t GPIO first and then publishes.
 * Owner: Breath product. Contract: contract.md sections 6.3, 6.4, 7.2, 8, and 10 slice 2.
 */
#include "breath_control_logic.h"

#include <string.h>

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

/**
 * Returns true when both samples are fresh and valid and both conservative estimates are at or below
 * BREATH_COOLDOWN_END_C. It reads the sensors only: sampling continues during an OTA upload, so OTA does not hold it.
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
    return hottest_estimate(inputs) <= BREATH_COOLDOWN_END_C;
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
    /* Both samples passed the fault checks above. The cutoff applies to the hotter one. */
    if (hottest_estimate(inputs) >= BREATH_HEATER_CUTOFF_C) {
        return BREATH_STOP_ELEMENT_HOT;
    }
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
