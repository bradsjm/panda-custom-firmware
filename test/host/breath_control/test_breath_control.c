/*
 * Host tests for products/breath/main/breath_control_logic.c.
 *
 * Contract under test: contract.md sections 6.3, 6.4, 7.2, 8, and 10 slice 2. The suite covers every state
 * transition, the LED and blower limits, the 120000 ms heater pulse (probe 0.2), the target stop, the one-pulse-per-
 * boot rule, the 80 C boundary on either channel, an open and a short on either sensor, a stale sample, no deadline
 * extension by a second request, the 30 s blower test bound, the heater post-run of 30 s minimum that ends at 40 C and
 * lasts 300 s at most, operator stop, OTA cancellation, expired commands, and completion-slot generations.
 *
 * Defect it detects: a state that lets a second test start, a pulse that can be run twice, a cutoff that uses the
 * colder estimate or only one sensor, an abort that leaves the heater level high, a deadline that a later request
 * can extend, a blower test that outlives 30 s, a post-run that stops while the element is hot or outlives 300 s, a
 * target that does not stop the heater, OTA that restores a test or replenishes the pulse, an expired request
 * that still changes an output, or a reused completion slot that returns another request's result.
 *
 * Why no stronger test covers it: the SSR, the TRIAC, the NTCs, and the 1 ms timer cannot be exercised from the
 * host. This suite proves the decisions and deadlines the owner executes. Relay polarity, airflow, interrupt
 * latency, and the physical cutoff remain hardware checks.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "breath_control_logic.h"
#include "breath_probe_logic.h"

static int g_checks, g_fail;

#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RUN(fn) do { int _before = g_fail; fn(); printf("%s %s\n", g_fail == _before ? "ok  " : "FAIL", #fn); } while (0)
#define REPORT() do { printf("%d checks, %d failed\n", g_checks, g_fail); return g_fail ? 1 : 0; } while (0)

/** Simulator of the owner loop and its outputs. */
typedef struct {
    breath_logic_t logic;   /**< Pure state machine. */
    breath_hub_t hub;       /**< Request queue and completion slots. */
    breath_inputs_t inputs; /**< Latest inputs. */
    uint64_t now;           /**< Simulated time. */
    bool heater;            /**< Simulated heater level. */
    bool blower;            /**< Simulated blower level. */
    int led_gpio;           /**< Simulated selected LED, -1 for none. */
    breath_effects_t effects; /**< Effects of the latest call. */
} sim_t;

/** Applies one effect set to the simulated outputs. */
static void sim_apply(sim_t *s, const breath_effects_t *fx)
{
    if (fx->heater_set) {
        s->heater = fx->heater_on;
    }
    if (fx->blower_set) {
        s->blower = fx->blower_on;
    }
    if (fx->led_set) {
        s->led_gpio = fx->led_on ? fx->led_gpio : -1;
    }
    s->effects = *fx;
}

/** Fills valid fresh inputs at the current time. */
static void sim_inputs(sim_t *s)
{
    unsigned i;

    memset(&s->inputs, 0, sizeof(s->inputs));
    s->inputs.have_sample = true;
    s->inputs.sample_us = s->now;
    s->inputs.deadline_ready = true;
    s->inputs.watchdog_ready = true;
    s->inputs.driver_ok = true;
    for (i = 0; i < BREATH_ADC_CHANNEL_COUNT; i++) {
        breath_ntc_sample_t *ntc = &s->inputs.ntc[i];

        ntc->channel = (uint8_t)i;
        ntc->gpio = (uint8_t)i;
        ntc->role = i == BREATH_ADC_ROLE_ELEMENT ? BREATH_ADC_ROLE_ELEMENT : BREATH_ADC_ROLE_CHAMBER;
        ntc->read_ok = true;
        ntc->calibration_ok = true;
        ntc->raw_valid = true;
        ntc->raw = 0x800u;
        ntc->mv_valid = true;
        ntc->mv = 1650u;
        ntc->fault = BREATH_NTC_FAULT_NONE;
        ntc->resistance_33000_ok = true;
        ntc->temperature_33000_ok = true;
        ntc->temperature_33000_c = 25.0;
        ntc->resistance_82000_ok = true;
        ntc->temperature_82000_ok = true;
        ntc->temperature_82000_c = 25.0;
        ntc->conservative_ok = true;
        ntc->conservative_temperature_c = 25.0;
        ntc->table_range = BREATH_TABLE_WITHIN;
        ntc->sample_us = s->now;
    }
}

/** Initializes the simulator at time zero. */
static void sim_init(sim_t *s)
{
    breath_effects_t fx;

    memset(s, 0, sizeof(*s));
    s->now = 0;
    s->led_gpio = -1;
    breath_logic_init(&s->logic, s->now);
    breath_hub_init(&s->hub);
    sim_inputs(s);
    /* The owner steps once before it serves requests, which latches the readiness fields. */
    breath_logic_step(&s->logic, &s->inputs, s->now, &fx);
    sim_apply(s, &fx);
}

/** Advances time and refreshes the sample time, as the 20 ms owner loop does. */
static void sim_advance_to(sim_t *s, uint64_t now_us)
{
    unsigned i;

    if (now_us < s->now) {
        return;
    }
    s->now = now_us;
    s->inputs.sample_us = now_us;
    for (i = 0; i < BREATH_ADC_CHANNEL_COUNT; i++) {
        s->inputs.ntc[i].sample_us = now_us;
    }
}

/** Runs one state-machine step and applies its effects. */
static void sim_step(sim_t *s)
{
    breath_effects_t fx;

    breath_logic_step(&s->logic, &s->inputs, s->now, &fx);
    sim_apply(s, &fx);
}

/** Submits one request to the logic directly and applies its effects. */
static breath_result_t sim_request(sim_t *s, breath_request_kind_t kind, int gpio, uint32_t duration_ms, bool on)
{
    breath_request_t request;
    breath_effects_t fx;
    breath_result_t result;

    memset(&request, 0, sizeof(request));
    request.kind = kind;
    request.gpio = gpio;
    request.duration_ms = duration_ms;
    request.on = on;
    result = breath_logic_request(&s->logic, &request, &s->inputs, s->now, &fx);
    sim_apply(s, &fx);
    return result;
}

/** Starts a heater test and advances to the first pulse millisecond. */
static void start_pulse(sim_t *s, uint32_t duration_ms)
{
    breath_result_t result = sim_request(s, BREATH_REQUEST_HEATER, 0, duration_ms, false);

    CHECK(result.status == BREATH_STATUS_STARTED);
    sim_advance_to(s, 500000u);
    sim_step(s);
    CHECK(s->logic.state == BREATH_OUTPUT_HEATER_PULSE);
    CHECK(s->heater);
}

/* ---------------------------------------------------------------- LED and blower */

static void test_led_limits_and_transitions(void)
{
    sim_t s;

    sim_init(&s);
    CHECK(sim_request(&s, BREATH_REQUEST_LED, 4, 0, false).status == BREATH_STATUS_BAD_REQUEST);
    CHECK(sim_request(&s, BREATH_REQUEST_LED, 4, 5001, false).status == BREATH_STATUS_BAD_REQUEST);
    CHECK(sim_request(&s, BREATH_REQUEST_LED, 7, 1000, false).status == BREATH_STATUS_BAD_REQUEST);
    CHECK(sim_request(&s, BREATH_REQUEST_LED, 4, 5000, false).status == BREATH_STATUS_STARTED);
    CHECK(s.logic.state == BREATH_OUTPUT_LED && s.led_gpio == 4);
    CHECK(s.logic.led_deadline_us == 5000000u);
    CHECK(sim_request(&s, BREATH_REQUEST_LED, 5, 1000, false).status == BREATH_STATUS_CONFLICT);
    CHECK(sim_request(&s, BREATH_REQUEST_BLOWER, 0, 1000, true).status == BREATH_STATUS_CONFLICT);
    sim_advance_to(&s, 4999999u);
    sim_step(&s);
    CHECK(s.led_gpio == 4 && s.logic.state == BREATH_OUTPUT_LED);
    sim_advance_to(&s, 5000000u);
    sim_step(&s);
    CHECK(s.led_gpio == -1 && s.logic.state == BREATH_OUTPUT_IDLE);
    CHECK(s.logic.test.outcome == BREATH_OUTCOME_COMPLETE);
    CHECK(s.logic.last_stop == BREATH_STOP_COMPLETE);
    CHECK(!s.effects.test_started); /* The completion pass does not start another test. */
}

static void test_blower_limits_and_stop(void)
{
    sim_t s;

    sim_init(&s);
    CHECK(sim_request(&s, BREATH_REQUEST_BLOWER, 0, 0, true).status == BREATH_STATUS_BAD_REQUEST);
    CHECK(sim_request(&s, BREATH_REQUEST_BLOWER, 0, 30001, true).status == BREATH_STATUS_BAD_REQUEST);
    CHECK(sim_request(&s, BREATH_REQUEST_BLOWER, 0, 30000, true).status == BREATH_STATUS_STARTED);
    CHECK(s.blower && s.logic.blower_deadline_us == 30000000u);
    sim_advance_to(&s, 1000000u);
    CHECK(sim_request(&s, BREATH_REQUEST_BLOWER, 0, 30000, true).status == BREATH_STATUS_OK);
    CHECK(s.logic.blower_deadline_us == 30000000u); /* A second on request does not extend the deadline. */
    CHECK(!s.effects.blower_set);
    sim_advance_to(&s, 29999999u);
    sim_step(&s);
    CHECK(s.blower);
    sim_advance_to(&s, 30000000u);
    sim_step(&s);
    CHECK(!s.blower && s.logic.state == BREATH_OUTPUT_IDLE);
    CHECK(s.logic.test.outcome == BREATH_OUTCOME_COMPLETE);

    /* An ordinary off request ends a blower test immediately. */
    sim_init(&s);
    CHECK(sim_request(&s, BREATH_REQUEST_BLOWER, 0, 30000, true).status == BREATH_STATUS_STARTED);
    sim_advance_to(&s, 1000000u);
    CHECK(sim_request(&s, BREATH_REQUEST_BLOWER, 0, 0, false).status == BREATH_STATUS_OK);
    CHECK(!s.blower && s.logic.state == BREATH_OUTPUT_IDLE);
    CHECK(s.logic.test.outcome == BREATH_OUTCOME_ABORTED);
    CHECK(s.logic.last_stop == BREATH_STOP_OPERATOR);
    CHECK(sim_request(&s, BREATH_REQUEST_BLOWER, 0, 0, false).status == BREATH_STATUS_OK);
}

/* ---------------------------------------------------------------- heater pulse */

static void test_heater_pulse_limit_and_bound(void)
{
    sim_t s;

    sim_init(&s);
    CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 0, false).status == BREATH_STATUS_BAD_REQUEST);
    CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 120001, false).status == BREATH_STATUS_BAD_REQUEST);
    CHECK(!s.logic.pulse_consumed);
    CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 120000, false).status == BREATH_STATUS_STARTED);
    CHECK(s.blower && !s.heater && s.logic.state == BREATH_OUTPUT_HEATER_PRERUN);
    CHECK(!s.logic.pulse_consumed);
    sim_advance_to(&s, 499999u);
    sim_step(&s);
    CHECK(s.blower && !s.heater && !s.logic.pulse_consumed);
    sim_advance_to(&s, 500000u);
    sim_step(&s);
    CHECK(s.heater && s.logic.pulse_consumed && s.logic.state == BREATH_OUTPUT_HEATER_PULSE);
    CHECK(s.logic.heater_deadline_us == 120500000u);
    CHECK(s.logic.blower_deadline_us == 420500000u);
    sim_advance_to(&s, 120499999u);
    sim_step(&s);
    CHECK(s.heater);
    sim_advance_to(&s, 120500000u);
    sim_step(&s);
    CHECK(!s.heater && s.logic.state == BREATH_OUTPUT_HEATER_POSTRUN);
    CHECK(s.logic.test.have_heater_off && s.logic.test.heater_off_us == 120500000u);
    CHECK(s.logic.blower_deadline_us == 420500000u);
    /* The simulated element is at 25 C, so the post-run ends at its 30 s minimum. */
    sim_advance_to(&s, 150499999u);
    sim_step(&s);
    CHECK(s.blower && s.logic.state == BREATH_OUTPUT_HEATER_POSTRUN);
    sim_advance_to(&s, 150500000u);
    sim_step(&s);
    CHECK(!s.blower && s.logic.state == BREATH_OUTPUT_IDLE);
    CHECK(s.logic.test.outcome == BREATH_OUTCOME_COMPLETE);
    CHECK(s.logic.last_stop == BREATH_STOP_COMPLETE);
    CHECK(s.logic.test.have_ended);
}

/*
 * Contract: a pulse with target_c ends when the hotter estimate reaches the target, as a normal completion with stop
 * reason target; the post-run keeps the blower on while either estimate is above 40 C and ends after its 30 s minimum
 * once both are at or below 40 C. Defect: the heater ignores the target, the target stop locks the outputs, or the blower
 * stops while the element is still hot. Why no stronger test: these rules are new in probe 0.2.
 */
static void test_target_and_cooldown(void)
{
    sim_t s;
    breath_request_t r;
    breath_effects_t fx;
    breath_result_t res;

    sim_init(&s);
    memset(&r, 0, sizeof(r));
    r.kind = BREATH_REQUEST_HEATER;
    r.duration_ms = 120000u;
    r.target_c = 76u;
    res = breath_logic_request(&s.logic, &r, &s.inputs, s.now, &fx);
    CHECK(res.status == BREATH_STATUS_BAD_REQUEST);
    r.target_c = 60u;
    res = breath_logic_request(&s.logic, &r, &s.inputs, s.now, &fx);
    sim_apply(&s, &fx);
    CHECK(res.status == BREATH_STATUS_STARTED);
    sim_advance_to(&s, 500000u);
    sim_step(&s);
    CHECK(s.heater);
    s.inputs.ntc[0].conservative_temperature_c = 59.9;
    sim_advance_to(&s, 10000000u);
    sim_step(&s);
    CHECK(s.heater);
    s.inputs.ntc[0].conservative_temperature_c = 60.0;
    sim_advance_to(&s, 10020000u);
    sim_step(&s);
    CHECK(!s.heater && s.blower && s.logic.state == BREATH_OUTPUT_HEATER_POSTRUN);
    CHECK(s.logic.test.stop_reason == BREATH_STOP_TARGET);
    CHECK(s.logic.blower_deadline_us == 310020000u);
    /* Still hot after the 30 s minimum: the blower keeps running. */
    s.inputs.ntc[0].conservative_temperature_c = 40.1;
    sim_advance_to(&s, 60020000u);
    sim_step(&s);
    CHECK(s.blower && s.logic.state == BREATH_OUTPUT_HEATER_POSTRUN);
    s.inputs.ntc[0].conservative_temperature_c = 40.0;
    sim_advance_to(&s, 90000000u);
    sim_step(&s);
    CHECK(!s.blower && s.logic.state == BREATH_OUTPUT_IDLE);
    CHECK(s.logic.test.outcome == BREATH_OUTCOME_COMPLETE);
    CHECK(s.logic.last_stop == BREATH_STOP_TARGET);
}

/*
 * Contract: when the deadline ISR drives the heater low before the requested end (the owner missed the 100 ms freshness
 * bound), the next owner step leaves the pulse as a stale-sample fault, and the 300 s blower limit counts from that
 * physical heater-off time. An ISR off at the requested end is a normal completion. Defect: the logic keeps the pulse
 * running after the ISR off, so the blower outlives 300 s after heater off and the report shows the heater on.
 * Why no stronger test: no other test feeds the ISR heater-off time into the logic.
 */
static void test_isr_heater_off_reconciles(void)
{
    sim_t s;

    sim_init(&s);
    start_pulse(&s, 120000);
    s.inputs.heater_forced_off_us = 2000000u;
    sim_advance_to(&s, 5000000u);
    sim_step(&s);
    CHECK(!s.heater && s.blower && s.logic.state == BREATH_OUTPUT_HEATER_POSTRUN);
    CHECK(s.logic.test.stop_reason == BREATH_STOP_STALE_SAMPLE);
    CHECK(s.logic.test.heater_off_us == 2000000u);
    CHECK(s.logic.blower_deadline_us == 302000000u);
    CHECK(s.logic.lock_after_postrun);

    /* An ISR off at the requested end (0.5 s pre-run plus 1 s) is not a fault. */
    sim_init(&s);
    start_pulse(&s, 1000);
    s.inputs.heater_forced_off_us = 1500000u;
    sim_advance_to(&s, 1510000u);
    sim_step(&s);
    CHECK(s.logic.state == BREATH_OUTPUT_HEATER_POSTRUN);
    CHECK(!s.logic.lock_after_postrun);
    CHECK(s.logic.test.outcome == BREATH_OUTCOME_RUNNING);
}

static void test_one_pulse_per_boot(void)
{
    sim_t s;

    sim_init(&s);
    start_pulse(&s, 1000);
    sim_advance_to(&s, 1500000u);
    sim_step(&s); /* Pulse ends, post-run continues. */
    CHECK(!s.heater && s.logic.state == BREATH_OUTPUT_HEATER_POSTRUN);
    sim_advance_to(&s, 31500000u);
    sim_step(&s);
    CHECK(s.logic.state == BREATH_OUTPUT_IDLE);
    CHECK(s.logic.pulse_consumed);
    CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 1000, false).status == BREATH_STATUS_CONFLICT);
    CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 1000, false).reason == BREATH_REASON_PULSE_CONSUMED);
}

static void test_cutoff_boundary_and_hotter_estimate(void)
{
    sim_t s;
    breath_adc_input_t input;
    breath_ntc_sample_t sample;

    /* The conversion makes the 33 kOhm estimate the hotter one for the same calibrated voltage. */
    memset(&input, 0, sizeof(input));
    input.channel = (uint8_t)BREATH_ADC_ROLE_ELEMENT;
    input.gpio = (uint8_t)BREATH_ADC_ROLE_ELEMENT;
    input.read_ok = true;
    input.calibration_ok = true;
    input.raw_valid = true;
    input.raw = 0x800u;
    input.mv_valid = true;
    input.mv = 1650u;
    breath_ntc_convert(&input, &sample);
    CHECK(sample.conservative_ok);
    CHECK(sample.temperature_33000_c > sample.temperature_82000_c);
    CHECK(sample.conservative_temperature_c == sample.temperature_33000_c);

    sim_init(&s);
    start_pulse(&s, 10000);
    s.inputs.ntc[BREATH_ADC_ROLE_ELEMENT].conservative_temperature_c = 79.999;
    sim_advance_to(&s, 600000u);
    sim_step(&s);
    CHECK(s.heater && s.logic.state == BREATH_OUTPUT_HEATER_PULSE);
    s.inputs.ntc[BREATH_ADC_ROLE_ELEMENT].conservative_temperature_c = 80.0;
    sim_advance_to(&s, 620000u);
    sim_step(&s);
    CHECK(!s.heater && s.logic.state == BREATH_OUTPUT_HEATER_POSTRUN);
    CHECK(s.logic.test.outcome == BREATH_OUTCOME_ABORTED);
    CHECK(s.logic.test.stop_reason == BREATH_STOP_ELEMENT_HOT);
    CHECK(s.logic.last_stop == BREATH_STOP_ELEMENT_HOT);
    CHECK(s.logic.test.have_heater_off);
    /* The element stays at 80 C, so the post-run runs to its 300 s maximum. */
    sim_advance_to(&s, 300619999u);
    sim_step(&s);
    CHECK(s.blower && s.logic.state == BREATH_OUTPUT_HEATER_POSTRUN);
    sim_advance_to(&s, 300620000u);
    sim_step(&s);
    CHECK(!s.blower && s.logic.state == BREATH_OUTPUT_LOCKED);
    CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 1000, false).reason == BREATH_REASON_LOCKED);
    CHECK(sim_request(&s, BREATH_REQUEST_LED, 4, 1000, false).reason == BREATH_REASON_LOCKED);
}

/*
 * Contract: a heater pulse stops at 80 C on either thermistor, whichever role it has. Defect: the cutoff reads one fixed
 * channel, so heat on the other channel goes unseen; probe 0.1.0 watched channel 1 while the element proved to be
 * channel 0 on hardware (2026-11-21). Why no stronger test: test_cutoff_boundary_and_hotter_estimate heats only the
 * element channel.
 */
static void test_cutoff_on_either_channel(void)
{
    unsigned channel; /* Channel that heats. */

    for (channel = 0; channel < 2u; channel++) {
        sim_t s;

        sim_init(&s);
        start_pulse(&s, 10000);
        s.inputs.ntc[channel].conservative_temperature_c = 80.0;
        sim_advance_to(&s, 600000u);
        sim_step(&s);
        CHECK(!s.heater);
        CHECK(s.logic.test.stop_reason == BREATH_STOP_ELEMENT_HOT);
    }
}

static void test_open_and_short_on_either_sensor(void)
{
    unsigned channel;

    for (channel = 0; channel < BREATH_ADC_CHANNEL_COUNT; channel++) {
        sim_t s;

        sim_init(&s);
        s.inputs.ntc[channel].fault = BREATH_NTC_FAULT_OPEN;
        CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 1000, false).status == BREATH_STATUS_CONFLICT);
        CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 1000, false).reason == BREATH_REASON_SENSOR);
        sim_init(&s);
        s.inputs.ntc[channel].fault = BREATH_NTC_FAULT_SHORT;
        CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 1000, false).status == BREATH_STATUS_CONFLICT);

        sim_init(&s);
        start_pulse(&s, 10000);
        s.inputs.ntc[channel].fault = BREATH_NTC_FAULT_OPEN;
        sim_advance_to(&s, 600000u);
        sim_step(&s);
        CHECK(!s.heater && s.logic.state == BREATH_OUTPUT_HEATER_POSTRUN);
        CHECK(s.logic.test.stop_reason == BREATH_STOP_SENSOR_FAULT);
        CHECK(s.logic.test.have_heater_off);
    }
}

static void test_stale_sample(void)
{
    sim_t s;

    sim_init(&s);
    s.now = 200000u;
    s.inputs.sample_us = 100000u; /* Exactly 100 ms old. */
    s.inputs.ntc[0].sample_us = 100000u;
    s.inputs.ntc[1].sample_us = 100000u;
    CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 1000, false).status == BREATH_STATUS_CONFLICT);
    CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 1000, false).reason == BREATH_REASON_SENSOR);

    sim_init(&s);
    start_pulse(&s, 1000);
    s.now += 99999u; /* Do not refresh the sample time. */
    sim_step(&s);
    CHECK(s.heater);
    s.now += 1u; /* Age reaches exactly 100 ms. */
    sim_step(&s);
    CHECK(!s.heater && s.logic.state == BREATH_OUTPUT_HEATER_POSTRUN);
    CHECK(s.logic.test.stop_reason == BREATH_STOP_STALE_SAMPLE);
    CHECK(s.logic.test.outcome == BREATH_OUTCOME_ABORTED);
}

static void test_no_deadline_extension(void)
{
    sim_t s;

    sim_init(&s);
    start_pulse(&s, 10000);
    CHECK(s.logic.heater_deadline_us == 10500000u);
    sim_advance_to(&s, 1000000u);
    sim_step(&s);
    CHECK(s.logic.heater_deadline_us == 10500000u);
    CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 10000, false).status == BREATH_STATUS_CONFLICT);
    CHECK(s.logic.heater_deadline_us == 10500000u);
    sim_advance_to(&s, 10500000u);
    sim_step(&s);
    CHECK(!s.heater);
    /* The heater-off transition moves the blower deadline to the 300 s post-run maximum. */
    CHECK(s.logic.blower_deadline_us == 310500000u);
}

static void test_heater_admission_requirements(void)
{
    sim_t s;

    sim_init(&s);
    s.inputs.deadline_ready = false;
    CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 1000, false).reason == BREATH_REASON_DEADLINE_UNAVAILABLE);
    sim_init(&s);
    s.inputs.watchdog_ready = false;
    CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 1000, false).reason == BREATH_REASON_WATCHDOG_UNAVAILABLE);
    sim_init(&s);
    s.inputs.driver_ok = false;
    CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 1000, false).reason == BREATH_REASON_DRIVER_FAULT);
    sim_init(&s);
    s.inputs.ota_active = true;
    CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 1000, false).reason == BREATH_REASON_OTA);
    sim_init(&s);
    CHECK(!s.logic.pulse_consumed);
}

/* ---------------------------------------------------------------- stop, OTA, faults */

static void test_stop_preserves_postrun(void)
{
    sim_t s;

    sim_init(&s);
    start_pulse(&s, 10000);
    CHECK(sim_request(&s, BREATH_REQUEST_STOP, 0, 0, false).status == BREATH_STATUS_OK);
    CHECK(!s.heater && s.blower);
    CHECK(s.logic.state == BREATH_OUTPUT_HEATER_POSTRUN);
    CHECK(s.logic.test.outcome == BREATH_OUTCOME_ABORTED);
    CHECK(s.logic.test.stop_reason == BREATH_STOP_OPERATOR);
    CHECK(s.logic.pulse_consumed); /* The pulse ran, so the allowance stays consumed. */
    CHECK(sim_request(&s, BREATH_REQUEST_STOP, 0, 0, false).status == BREATH_STATUS_OK);
    CHECK(s.blower);
    /* Cool samples: the post-run ends 30 s after the stop. */
    sim_advance_to(&s, 30499999u);
    sim_step(&s);
    CHECK(s.blower);
    sim_advance_to(&s, 30500000u);
    sim_step(&s);
    CHECK(!s.blower && s.logic.state == BREATH_OUTPUT_IDLE);

    /* A pre-run stop never turns the heater on and does not consume the allowance. */
    sim_init(&s);
    CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 1000, false).status == BREATH_STATUS_STARTED);
    sim_advance_to(&s, 100000u);
    CHECK(sim_request(&s, BREATH_REQUEST_STOP, 0, 0, false).status == BREATH_STATUS_OK);
    CHECK(!s.heater && s.blower && !s.logic.pulse_consumed);
    CHECK(s.logic.state == BREATH_OUTPUT_HEATER_POSTRUN);
    sim_advance_to(&s, 30100000u);
    sim_step(&s);
    CHECK(s.logic.state == BREATH_OUTPUT_IDLE);
    CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 1000, false).status == BREATH_STATUS_STARTED);
}

static void test_stop_led(void)
{
    sim_t s;

    sim_init(&s);
    CHECK(sim_request(&s, BREATH_REQUEST_LED, 6, 5000, false).status == BREATH_STATUS_STARTED);
    CHECK(sim_request(&s, BREATH_REQUEST_STOP, 0, 0, false).status == BREATH_STATUS_OK);
    CHECK(s.led_gpio == -1 && s.logic.state == BREATH_OUTPUT_IDLE);
    CHECK(s.logic.test.outcome == BREATH_OUTCOME_ABORTED);
    CHECK(sim_request(&s, BREATH_REQUEST_STOP, 0, 0, false).status == BREATH_STATUS_OK);
}

static void test_ota_cancellation(void)
{
    sim_t s;
    breath_effects_t fx;

    sim_init(&s);
    start_pulse(&s, 10000);
    breath_logic_ota(&s.logic, true, s.now, &fx);
    sim_apply(&s, &fx);
    CHECK(!s.heater && s.blower);
    CHECK(s.logic.ota_active);
    CHECK(s.logic.test.outcome == BREATH_OUTCOME_ABORTED);
    CHECK(s.logic.test.stop_reason == BREATH_STOP_OTA);
    CHECK(s.logic.state == BREATH_OUTPUT_HEATER_POSTRUN);
    CHECK(!s.logic.lock_after_postrun);
    CHECK(fx.heater_set && !fx.heater_on);
    CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 1000, false).reason == BREATH_REASON_OTA);
    /* Sampling continues during OTA, so cool samples end the post-run 30 s after the abort. */
    sim_advance_to(&s, 30499999u);
    sim_step(&s);
    CHECK(s.blower);
    sim_advance_to(&s, 30500000u);
    sim_step(&s);
    CHECK(!s.blower && s.logic.state == BREATH_OUTPUT_IDLE);
    breath_logic_ota(&s.logic, false, s.now, &fx);
    CHECK(!s.logic.ota_active);
    CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 1000, false).reason == BREATH_REASON_PULSE_CONSUMED);

    /* OTA during the pre-run aborts without consuming the allowance; a later pulse is accepted. */
    sim_init(&s);
    CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 1000, false).status == BREATH_STATUS_STARTED);
    sim_advance_to(&s, 100000u);
    breath_logic_ota(&s.logic, true, s.now, &fx);
    sim_apply(&s, &fx);
    CHECK(!s.heater && s.blower && !s.logic.pulse_consumed);
    CHECK(s.logic.test.stop_reason == BREATH_STOP_OTA);
    breath_logic_ota(&s.logic, false, s.now, &fx);
    sim_advance_to(&s, 30100000u);
    sim_step(&s);
    CHECK(s.logic.state == BREATH_OUTPUT_IDLE);
    CHECK(sim_request(&s, BREATH_REQUEST_HEATER, 0, 1000, false).status == BREATH_STATUS_STARTED);
}

static void test_driver_fault_locks(void)
{
    sim_t s;
    breath_effects_t fx;
    breath_output_snapshot_t snap;

    sim_init(&s);
    start_pulse(&s, 10000);
    breath_logic_fault(&s.logic, BREATH_STOP_DRIVER_FAULT, s.now, &fx);
    sim_apply(&s, &fx);
    CHECK(s.logic.state == BREATH_OUTPUT_LOCKED);
    CHECK(!s.heater && !s.blower);
    CHECK(s.logic.driver_fault && s.logic.locked);
    CHECK(s.logic.test.outcome == BREATH_OUTCOME_ABORTED);
    CHECK(s.logic.test.stop_reason == BREATH_STOP_DRIVER_FAULT);
    sim_advance_to(&s, 600000u);
    breath_logic_snapshot(&s.logic, s.now, &snap);
    CHECK(!snap.heater_admission_ready);
    CHECK(snap.heater_inhibit == BREATH_INHIBIT_DRIVER);
}

/* ---------------------------------------------------------------- snapshot */

static void test_snapshot_fields(void)
{
    sim_t s;
    breath_output_snapshot_t snap;

    sim_init(&s);
    CHECK(sim_request(&s, BREATH_REQUEST_BLOWER, 0, 5000, true).status == BREATH_STATUS_STARTED);
    breath_logic_snapshot(&s.logic, s.now, &snap);
    CHECK(snap.state == BREATH_OUTPUT_BLOWER);
    CHECK(snap.blower_commanded_on && !snap.heater_commanded_on);
    CHECK(snap.blower_remaining_ms == 5000u);
    CHECK(snap.test_sequence == 1u);
    CHECK(snap.have_last_test && snap.last_test.kind == BREATH_TEST_BLOWER);
    CHECK(snap.last_test.outcome == BREATH_OUTCOME_RUNNING);
    CHECK(!snap.heater_admission_ready);
    CHECK(snap.heater_inhibit == BREATH_INHIBIT_TEST_ACTIVE);
    sim_advance_to(&s, 1000000u);
    breath_logic_snapshot(&s.logic, s.now, &snap);
    CHECK(snap.blower_remaining_ms == 4000u);

    sim_init(&s);
    start_pulse(&s, 10000);
    breath_logic_snapshot(&s.logic, s.now, &snap);
    CHECK(snap.state == BREATH_OUTPUT_HEATER_PULSE);
    CHECK(snap.heater_commanded_on && snap.blower_commanded_on);
    CHECK(snap.heater_remaining_ms == 10000u);
    CHECK(snap.heater_pulse_consumed);
    CHECK(snap.heater_inhibit == BREATH_INHIBIT_PULSE_CONSUMED);
    CHECK(snap.have_last_test && snap.last_test.kind == BREATH_TEST_HEATER);
    CHECK(snap.last_test.started_us == 0u);

    sim_init(&s);
    breath_logic_snapshot(&s.logic, s.now, &snap);
    CHECK(snap.state == BREATH_OUTPUT_IDLE);
    CHECK(snap.heater_admission_ready);
    CHECK(snap.heater_inhibit == BREATH_INHIBIT_NONE);
    CHECK(!snap.have_last_test);
}

/* ---------------------------------------------------------------- hub */

static breath_request_t blower_request(void)
{
    breath_request_t request;

    memset(&request, 0, sizeof(request));
    request.kind = BREATH_REQUEST_BLOWER;
    request.duration_ms = 1000;
    request.on = true;
    return request;
}

static void test_expired_command(void)
{
    breath_hub_t hub;
    breath_request_t request = blower_request();
    uint16_t slot;
    uint32_t generation;
    breath_result_t rejected;
    breath_result_t result;
    breath_queue_item_t item;

    breath_hub_init(&hub);
    CHECK(breath_hub_reserve(&hub, &slot, &generation));
    CHECK(breath_hub_submit(&hub, &request, 0u, slot, generation, &rejected));
    CHECK(!breath_hub_next(&hub, BREATH_CMD_DEADLINE_US + 1u, &item));
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, BREATH_CMD_DEADLINE_US + 1u, &result) == BREATH_WAIT_DONE);
    CHECK(result.status == BREATH_STATUS_UNAVAILABLE && result.reason == BREATH_REASON_EXPIRED);
    CHECK(breath_hub_slots_used(&hub) == 0u);

    /* Exactly at the deadline the request still executes. */
    breath_hub_init(&hub);
    CHECK(breath_hub_reserve(&hub, &slot, &generation));
    CHECK(breath_hub_submit(&hub, &request, 0u, slot, generation, &rejected));
    CHECK(breath_hub_next(&hub, BREATH_CMD_DEADLINE_US, &item));
    CHECK(item.slot == slot && item.slot_generation == generation);
    CHECK(item.request.kind == BREATH_REQUEST_BLOWER);
    breath_hub_finish(&hub, &item, breath_result_make(BREATH_STATUS_STARTED, BREATH_REASON_STARTED));
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, BREATH_CMD_DEADLINE_US, &result) == BREATH_WAIT_DONE);
    CHECK(result.status == BREATH_STATUS_STARTED);
}

static void test_queue_depth_and_slots(void)
{
    breath_hub_t hub;
    breath_request_t request = blower_request();
    breath_result_t rejected;
    breath_queue_item_t item;
    uint16_t slots[BREATH_SLOT_COUNT];
    uint32_t generations[BREATH_SLOT_COUNT];
    unsigned i;

    breath_hub_init(&hub);
    for (i = 0; i < BREATH_QUEUE_DEPTH; i++) {
        CHECK(breath_hub_submit(&hub, &request, 0u, BREATH_SLOT_NONE, 0u, &rejected));
    }
    CHECK(!breath_hub_submit(&hub, &request, 0u, BREATH_SLOT_NONE, 0u, &rejected));
    CHECK(rejected.status == BREATH_STATUS_UNAVAILABLE && rejected.reason == BREATH_REASON_QUEUE_FULL);
    for (i = 0; i < BREATH_QUEUE_DEPTH; i++) {
        CHECK(breath_hub_next(&hub, 0u, &item));
    }
    CHECK(!breath_hub_next(&hub, 0u, &item));

    breath_hub_init(&hub);
    for (i = 0; i < BREATH_SLOT_COUNT; i++) {
        CHECK(breath_hub_reserve(&hub, &slots[i], &generations[i]));
    }
    CHECK(!breath_hub_reserve(&hub, &slots[0], &generations[0]));
    CHECK(breath_hub_slots_used(&hub) == BREATH_SLOT_COUNT);
    for (i = 0; i < BREATH_SLOT_COUNT; i++) {
        breath_hub_release(&hub, slots[i], generations[i]);
    }
    CHECK(breath_hub_slots_used(&hub) == 0u);
}

static void test_slot_generations_and_late_completion(void)
{
    breath_hub_t hub;
    breath_request_t request = blower_request();
    uint16_t slot;
    uint32_t generation;
    uint32_t first_generation;
    breath_result_t rejected;
    breath_result_t result;
    breath_queue_item_t item;

    breath_hub_init(&hub);
    CHECK(breath_hub_reserve(&hub, &slot, &generation));
    first_generation = generation;
    CHECK(breath_hub_submit(&hub, &request, 0u, slot, generation, &rejected));
    CHECK(breath_hub_next(&hub, 10u, &item));
    breath_hub_finish(&hub, &item, breath_result_make(BREATH_STATUS_STARTED, BREATH_REASON_STARTED));
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, 10u, &result) == BREATH_WAIT_DONE);
    CHECK(result.status == BREATH_STATUS_STARTED);
    CHECK(breath_hub_slots_used(&hub) == 0u);
    CHECK(breath_hub_wait(&hub, slot, first_generation, 0u, 10u, &result) == BREATH_WAIT_STALE);
    CHECK(result.reason == BREATH_REASON_EXPIRED);

    /* A reused slot has a new generation, so an old ticket cannot read its result. */
    CHECK(breath_hub_reserve(&hub, &slot, &generation));
    CHECK(generation != first_generation);
    CHECK(breath_hub_submit(&hub, &request, 0u, slot, generation, &rejected));
    CHECK(breath_hub_next(&hub, 10u, &item));
    breath_hub_finish(&hub, &item, breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_ACTIVE_TEST));
    CHECK(breath_hub_wait(&hub, slot, first_generation, 0u, 10u, &result) == BREATH_WAIT_STALE);
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, 10u, &result) == BREATH_WAIT_DONE);
    CHECK(result.status == BREATH_STATUS_CONFLICT);

    /* A waiter that timed out leaves the slot to the owner's late completion, which then frees it. */
    breath_hub_init(&hub);
    CHECK(breath_hub_reserve(&hub, &slot, &generation));
    CHECK(breath_hub_submit(&hub, &request, 0u, slot, generation, &rejected));
    CHECK(breath_hub_next(&hub, 10u, &item));
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, BREATH_CMD_WAIT_US - 1u, &result) == BREATH_WAIT_PENDING);
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, BREATH_CMD_WAIT_US, &result) == BREATH_WAIT_TIMEOUT);
    CHECK(result.reason == BREATH_REASON_EXPIRED);
    breath_hub_finish(&hub, &item, breath_result_make(BREATH_STATUS_STARTED, BREATH_REASON_STARTED));
    CHECK(breath_hub_slots_used(&hub) == 0u);
}

static void test_kill_generation_invalidates_queued(void)
{
    breath_hub_t hub;
    breath_request_t request = blower_request();
    uint16_t slot;
    uint32_t generation;
    breath_result_t rejected;
    breath_result_t result;
    breath_queue_item_t item;

    breath_hub_init(&hub);
    CHECK(breath_hub_reserve(&hub, &slot, &generation));
    CHECK(breath_hub_submit(&hub, &request, 0u, slot, generation, &rejected));
    breath_hub_set_kill_generation(&hub, 1u); /* OTA start: queued requests are invalidated. */
    CHECK(!breath_hub_next(&hub, 10u, &item));
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, 10u, &result) == BREATH_WAIT_DONE);
    CHECK(result.status == BREATH_STATUS_CONFLICT && result.reason == BREATH_REASON_OTA);
}

int main(void)
{
    RUN(test_led_limits_and_transitions);
    RUN(test_blower_limits_and_stop);
    RUN(test_heater_pulse_limit_and_bound);
    RUN(test_target_and_cooldown);
    RUN(test_isr_heater_off_reconciles);
    RUN(test_one_pulse_per_boot);
    RUN(test_cutoff_boundary_and_hotter_estimate);
    RUN(test_cutoff_on_either_channel);
    RUN(test_open_and_short_on_either_sensor);
    RUN(test_stale_sample);
    RUN(test_no_deadline_extension);
    RUN(test_heater_admission_requirements);
    RUN(test_stop_preserves_postrun);
    RUN(test_stop_led);
    RUN(test_ota_cancellation);
    RUN(test_driver_fault_locks);
    RUN(test_snapshot_fields);
    RUN(test_expired_command);
    RUN(test_queue_depth_and_slots);
    RUN(test_slot_generations_and_late_completion);
    RUN(test_kill_generation_invalidates_queued);
    REPORT();
}
