/**
 * Panda Breath output owner. The task owns the pure state machine, the request queue, the completion slots, the
 * 20 ms sample loop, the snapshot view, and the task-watchdog subscription. It applies effects GPIO first and
 * publishes only after the GPIO calls. The OTA hook bumps the kill generation and drives the heater and LEDs low
 * before it waits for the owner.
 * Owner: Breath product. Contract: contract.md sections 6.1, 6.4, 6.5, 6.6, 7.2, and 10 slice 3.
 */
#include "breath_control.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "pd.h"

#include "breath_board.h"
#include "breath_control_logic.h"
#include "breath_inputs.h"
#include "breath_inventory.h"
#include "breath_outputs.h"

/** Log tag of the owner. */
static const char *TAG = "breath_ctl";
/** Owner task stack in bytes: the state machine, one snapshot build, and one log line. */
#define OWNER_STACK 4096
/** Owner task priority. */
#define OWNER_PRIORITY 5
/** Longest wait for the first owner pass in milliseconds. */
#define START_WAIT_MS 1000
/** Poll interval of the API waiter in milliseconds. */
#define WAIT_POLL_MS 2
/** Largest number of queued requests that the owner executes in one pass. */
#define REQUESTS_PER_PASS 4
/** Extra wait beyond the admission window before the API waiter gives up, in microseconds. */
#define WAIT_GUARD_US 50000

/** Snapshot of the owner data that the HTTP task copies. */
typedef struct {
    breath_output_snapshot_t outputs;               /**< Output-owner snapshot. */
    breath_ntc_sample_t ntc[BREATH_ADC_CHANNEL_COUNT]; /**< Latest converted samples. */
    breath_zc_snapshot_t zero_cross;                /**< Latest zero-cross statistics. */
    breath_button_report_t buttons[BREATH_BUTTON_COUNT]; /**< Latest button records. */
    uint32_t sequence;                              /**< Publication sequence. */
    bool ota_active;                                /**< OTA admission state. */
} owner_view_t;

/** Lock of the request queue and the completion slots. */
static SemaphoreHandle_t s_hub_lock;
/** Lock of the published view. */
static SemaphoreHandle_t s_view_lock;
/** Binary semaphore that wakes the owner for a request or an OTA change. */
static SemaphoreHandle_t s_wake;
/** Binary semaphore that the owner gives after the first pass and after each OTA change. */
static SemaphoreHandle_t s_ack;
/** Owner task handle, NULL before the start and after a failed creation. */
static TaskHandle_t s_task;

/** Request queue and completion slots. Guarded by s_hub_lock. */
static breath_hub_t s_hub;
/** Pure state machine. Owner task only. */
static breath_logic_t s_logic;
/** Latest inputs. Owner task only. */
static breath_inputs_t s_inputs;
/** Latest view. Guarded by s_view_lock. */
static owner_view_t s_view;
/** Boot inventory, immutable after breath_control_start(). */
static breath_inventory_t s_inventory;
/** Strap result, immutable after breath_control_start(). */
static breath_strap_report_t s_strap;

/** True while the owner runs. */
static atomic_bool s_ready;
/** OTA admission state, read by producers. */
static atomic_bool s_ota_active;
/** OTA state requested by the caller and applied by the owner. */
static atomic_bool s_ota_want;
/** OTA state that the owner applied. Owner task only. */
static bool s_ota_applied;
/** True while the owner is subscribed to the task watchdog. Owner task only. */
static bool s_watchdog_ok;
/** True while no output driver fault is latched. Owner task only. */
static bool s_driver_ok;
/** Time of the latest sample set. Owner task only. */
static uint64_t s_last_sample_us;

/** Copies the latest owner data into the view. Owner task only. */
static void publish_view(uint64_t now_us)
{
    breath_output_snapshot_t outputs; /* Output snapshot under construction. */
    breath_zc_snapshot_t zero_cross;  /* Zero-cross snapshot under construction. */
    breath_button_report_t buttons[BREATH_BUTTON_COUNT]; /* Button records under construction. */

    breath_logic_snapshot(&s_logic, now_us, &outputs);
    breath_inputs_zero_cross(now_us, &zero_cross);
    breath_inputs_buttons(buttons);
    (void)xSemaphoreTake(s_view_lock, portMAX_DELAY);
    s_view.outputs = outputs;
    memcpy(s_view.ntc, s_inputs.ntc, sizeof(s_view.ntc));
    s_view.zero_cross = zero_cross;
    memcpy(s_view.buttons, buttons, sizeof(s_view.buttons));
    s_view.ota_active = atomic_load(&s_ota_active);
    s_view.sequence++;
    (void)xSemaphoreGive(s_view_lock);
}

/**
 * Applies one effect set. A driver failure latches a fault, forces every output off, and locks the owner for this
 * boot. Returns false after a driver failure.
 */
static bool apply_effects(const breath_effects_t *effects, uint64_t now_us)
{
    esp_err_t err;                  /* Result of the output driver. */
    breath_effects_t fault_effects; /* Fail-off effects. */

    err = breath_outputs_apply(effects, now_us);
    if (err == ESP_OK) {
        if (effects->publish) {
            pd_state_touch();
        }
        return true;
    }
    if (err == ESP_ERR_INVALID_STATE && effects->heater_on && atomic_load(&s_ota_active)) {
        /* The OTA kill refused the arm. Abort as OTA, not as a driver fault, and keep the blower post-run. */
        breath_logic_ota(&s_logic, true, now_us, &fault_effects);
        (void)breath_outputs_apply(&fault_effects, now_us);
        publish_view(now_us);
        pd_state_touch();
        return false;
    }
    ESP_LOGE(TAG, "output apply failed: %s", esp_err_to_name(err));
    s_driver_ok = false;
    breath_logic_fault(&s_logic, BREATH_STOP_DRIVER_FAULT, now_us, &fault_effects);
    breath_outputs_failoff_iram();
    (void)breath_outputs_apply(&fault_effects, now_us);
    publish_view(now_us);
    pd_state_touch();
    return false;
}

/** Samples both thermistors and runs one state-machine step. Owner task only. */
static void sample_and_step(uint64_t now_us)
{
    breath_effects_t effects; /* Requested changes of this pass. */

    breath_inputs_sample(now_us, &s_inputs);
    s_inputs.deadline_ready = breath_outputs_deadline_ready();
    s_inputs.watchdog_ready = s_watchdog_ok;
    s_inputs.driver_ok = s_driver_ok;
    s_inputs.ota_active = atomic_load(&s_ota_active);
    s_inputs.kill_generation = breath_outputs_kill_generation();
    s_inputs.heater_forced_off_us = breath_outputs_heater_forced_off_us();
    /*
     * The ISR freshness record extends only while every heater check passes. Any abort reason (sensor fault, stale
     * sample, 80 C, OTA, driver or readiness fault) clears it, so the ISR turns the heater off at once even when the
     * owner stalls before it applies the abort effect.
     */
    breath_outputs_set_sample_valid(breath_heater_abort_reason(&s_inputs, now_us) == BREATH_STOP_NONE
                                        ? now_us + BREATH_SAMPLE_STALE_US
                                        : 0u);
    s_last_sample_us = now_us;
    breath_logic_step(&s_logic, &s_inputs, now_us, &effects);
    (void)apply_effects(&effects, now_us);
    publish_view(now_us);
}

/** Executes one queued request and completes its slot. Owner task only. */
static void execute_request(const breath_queue_item_t *item, uint64_t now_us)
{
    breath_effects_t effects;  /* Requested changes. */
    breath_result_t result;    /* Admission result. */

    result = breath_logic_request(&s_logic, &item->request, &s_inputs, now_us, &effects);
    if (!apply_effects(&effects, now_us)) {
        result = atomic_load(&s_ota_active)
                     ? breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_OTA)
                     : breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_DRIVER_FAULT);
    }
    if (result.status >= 400u) {
        ESP_LOGW(TAG, "request refused: %u %s", (unsigned)result.status, breath_result_text(result));
    }
    publish_view(now_us);
    (void)xSemaphoreTake(s_hub_lock, portMAX_DELAY);
    breath_hub_finish(&s_hub, item, result);
    (void)xSemaphoreGive(s_hub_lock);
}

/** Applies one OTA transition and acknowledges it. Owner task only. */
static void apply_ota(bool active, uint64_t now_us)
{
    breath_effects_t effects; /* Requested changes. */

    atomic_store(&s_ota_active, active);
    breath_logic_ota(&s_logic, active, now_us, &effects);
    (void)apply_effects(&effects, now_us);
    (void)xSemaphoreTake(s_hub_lock, portMAX_DELAY);
    breath_hub_set_kill_generation(&s_hub, breath_outputs_kill_generation());
    (void)xSemaphoreGive(s_hub_lock);
    s_ota_applied = active;
    publish_view(now_us);
    (void)xSemaphoreGive(s_ack);
}

/** Owner task: watchdog subscription, first pass, and the sample and request loop. */
static void owner_task(void *argument)
{
    (void)argument;
    uint64_t now; /* Current time. */

    s_driver_ok = true;
    if (esp_task_wdt_add(NULL) == ESP_OK) {
        s_watchdog_ok = true;
    } else {
        s_watchdog_ok = false;
        ESP_LOGE(TAG, "task watchdog subscription failed: heater admission disabled");
    }
    s_inputs.watchdog_ready = s_watchdog_ok;
    now = (uint64_t)esp_timer_get_time();
    sample_and_step(now);
    atomic_store(&s_ready, true);
    (void)xSemaphoreGive(s_ack);
    for (;;) {
        bool want;             /* Requested OTA state. */
        unsigned executed = 0; /* Requests executed in this pass. */

        now = (uint64_t)esp_timer_get_time();
        want = atomic_load(&s_ota_want);
        if (want != s_ota_applied) {
            apply_ota(want, now);
        }
        while (executed < REQUESTS_PER_PASS) {
            breath_queue_item_t item; /* Queued request. */
            bool have;                /* A request was taken. */

            (void)xSemaphoreTake(s_hub_lock, portMAX_DELAY);
            have = breath_hub_next(&s_hub, now, &item);
            (void)xSemaphoreGive(s_hub_lock);
            if (!have) {
                break;
            }
            execute_request(&item, now);
            executed++;
        }
        now = (uint64_t)esp_timer_get_time();
        if (now >= s_last_sample_us + (uint64_t)BREATH_ADC_SAMPLE_PERIOD_MS * 1000u) {
            sample_and_step(now);
        }
        if (s_watchdog_ok && esp_task_wdt_reset() != ESP_OK) {
            s_watchdog_ok = false;
            s_inputs.watchdog_ready = false;
            ESP_LOGE(TAG, "task watchdog reset failed: heater admission disabled");
        }
        now = (uint64_t)esp_timer_get_time();
        {
            uint64_t due = s_last_sample_us + (uint64_t)BREATH_ADC_SAMPLE_PERIOD_MS * 1000u; /* Next sample. */
            uint32_t wait_ms = 1u; /* Owner wait. */

            if (due > now) {
                wait_ms = (uint32_t)((due - now + 999u) / 1000u);
            }
            if (wait_ms > BREATH_ADC_SAMPLE_PERIOD_MS) {
                wait_ms = BREATH_ADC_SAMPLE_PERIOD_MS;
            }
            (void)xSemaphoreTake(s_wake, pdMS_TO_TICKS(wait_ms));
        }
    }
}

esp_err_t breath_control_start(void)
{
    esp_err_t input_error; /* Result of the input adapter. */

    if (atomic_load(&s_ready)) {
        return ESP_OK;
    }
    if (s_task != NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_hub_lock == NULL) {
        s_hub_lock = xSemaphoreCreateMutex();
    }
    if (s_view_lock == NULL) {
        s_view_lock = xSemaphoreCreateMutex();
    }
    if (s_wake == NULL) {
        s_wake = xSemaphoreCreateBinary();
    }
    if (s_ack == NULL) {
        s_ack = xSemaphoreCreateBinary();
    }
    if (s_hub_lock == NULL || s_view_lock == NULL || s_wake == NULL || s_ack == NULL) {
        ESP_LOGE(TAG, "cannot create the owner synchronization objects");
        return ESP_ERR_NO_MEM;
    }
    input_error = breath_inputs_init();
    if (input_error != ESP_OK) {
        ESP_LOGE(TAG, "input setup failed: %s", esp_err_to_name(input_error));
    }
    (void)breath_inventory_read(&s_inventory);
    breath_inputs_strap(&s_strap);
    breath_logic_init(&s_logic, (uint64_t)esp_timer_get_time());
    breath_hub_init(&s_hub);
    breath_hub_set_kill_generation(&s_hub, breath_outputs_kill_generation());
    if (xTaskCreate(owner_task, "breath_ctl", OWNER_STACK, NULL, OWNER_PRIORITY, &s_task) != pdPASS) {
        ESP_LOGE(TAG, "cannot create the output owner task");
        s_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    if (xSemaphoreTake(s_ack, pdMS_TO_TICKS(START_WAIT_MS)) != pdTRUE) {
        ESP_LOGE(TAG, "output owner did not start in time");
        return ESP_ERR_TIMEOUT;
    }
    return atomic_load(&s_ready) ? ESP_OK : ESP_FAIL;
}

void breath_control_get(breath_probe_snapshot_t *out)
{
    static const int k_button_gpio[BREATH_BUTTON_COUNT] = {BREATH_PIN_BUTTON_DRY, BREATH_PIN_BUTTON_AUTO,
                                                           BREATH_PIN_BUTTON_POWER, BREATH_PIN_BUTTON_ON};
    unsigned i; /* Channel index. */

    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->now_us = (uint64_t)esp_timer_get_time();
    out->uptime_ms = out->now_us / 1000u;
    out->ready = atomic_load(&s_ready);
    out->ota_active = atomic_load(&s_ota_active);
    out->gpio18 = breath_outputs_entry_state();
    out->inventory = s_inventory;
    out->strap = s_strap;
    out->adc.unit = BREATH_ADC_UNIT;
    out->adc.bit_width = BREATH_ADC_BIT_WIDTH;
    out->adc.attenuation_db = BREATH_ADC_ATTEN_DB;
    out->adc.supply_mv_assumed = BREATH_ADC_SUPPLY_MV;
    out->adc.sample_period_ms = BREATH_ADC_SAMPLE_PERIOD_MS;
    out->button_count = BREATH_BUTTON_COUNT;
    /* A failed owner start can leave the view lock absent. The report then keeps the zeroed view and the owner-unavailable inhibit below. */
    if (s_view_lock != NULL) {
        (void)xSemaphoreTake(s_view_lock, portMAX_DELAY);
        out->snapshot_seq = s_view.sequence;
        out->outputs = s_view.outputs;
        out->zero_cross = s_view.zero_cross;
        memcpy(out->buttons, s_view.buttons, sizeof(out->buttons));
        memcpy(out->adc.channels, s_view.ntc, sizeof(out->adc.channels));
        (void)xSemaphoreGive(s_view_lock);
    }
    for (i = 0; i < BREATH_ADC_CHANNEL_COUNT; i++) {
        out->adc.channels[i].channel = (uint8_t)i;
        out->adc.channels[i].gpio = (uint8_t)i;
        out->adc.channels[i].role = i == BREATH_ADC_ROLE_ELEMENT ? BREATH_ADC_ROLE_ELEMENT : BREATH_ADC_ROLE_CHAMBER;
    }
    for (i = 0; i < BREATH_BUTTON_COUNT; i++) {
        /* The report always names the four board buttons, also before the owner's first pass. */
        out->buttons[i].gpio = k_button_gpio[i];
        out->buttons[i].active_low = true;
    }
    if (!out->ready) {
        out->outputs.state = BREATH_OUTPUT_IDLE;
        out->outputs.heater_admission_ready = false;
        out->outputs.heater_inhibit = BREATH_INHIBIT_OWNER_UNAVAILABLE;
    }
}

breath_result_t breath_control_request(const breath_request_t *request)
{
    uint16_t slot;             /* Reserved completion slot. */
    uint32_t generation;       /* Slot generation at reservation. */
    breath_result_t rejected;  /* Rejection of a full queue. */
    uint64_t queued_us;        /* Admission time. */

    if (request == NULL) {
        return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
    }
    if (!atomic_load(&s_ready)) {
        return breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_OWNER_UNAVAILABLE);
    }
    if (atomic_load(&s_ota_active)) {
        return breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_OTA);
    }
    (void)xSemaphoreTake(s_hub_lock, portMAX_DELAY);
    if (atomic_load(&s_ota_active)) {
        (void)xSemaphoreGive(s_hub_lock);
        return breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_OTA);
    }
    if (!breath_hub_reserve(&s_hub, &slot, &generation)) {
        (void)xSemaphoreGive(s_hub_lock);
        return breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_QUEUE_FULL);
    }
    queued_us = (uint64_t)esp_timer_get_time();
    if (!breath_hub_submit(&s_hub, request, queued_us, slot, generation, &rejected)) {
        breath_hub_release(&s_hub, slot, generation);
        (void)xSemaphoreGive(s_hub_lock);
        return rejected;
    }
    (void)xSemaphoreGive(s_hub_lock);
    (void)xSemaphoreGive(s_wake);
    for (;;) {
        breath_result_t result; /* Completed result. */
        breath_wait_t wait;     /* Waiter poll outcome. */
        uint64_t now = (uint64_t)esp_timer_get_time(); /* Poll time. */

        (void)xSemaphoreTake(s_hub_lock, portMAX_DELAY);
        wait = breath_hub_wait(&s_hub, slot, generation, queued_us, now, &result);
        (void)xSemaphoreGive(s_hub_lock);
        if (wait != BREATH_WAIT_PENDING) {
            return result;
        }
        if (now > queued_us + BREATH_CMD_WAIT_US + WAIT_GUARD_US) {
            (void)xSemaphoreTake(s_hub_lock, portMAX_DELAY);
            breath_hub_release(&s_hub, slot, generation);
            (void)xSemaphoreGive(s_hub_lock);
            return breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_EXPIRED);
        }
        vTaskDelay(pdMS_TO_TICKS(WAIT_POLL_MS));
    }
}

void breath_control_ota(bool active)
{
    if (!atomic_load(&s_ready)) {
        if (active) {
            breath_outputs_bump_kill();
            breath_outputs_failoff_iram();
        }
        return;
    }
    /* Drop a stale acknowledgement before the request can produce a new one. */
    while (xSemaphoreTake(s_ack, 0) == pdTRUE) {
        /* Drop a stale acknowledgement. */
    }
    atomic_store(&s_ota_active, active);
    atomic_store(&s_ota_want, active);
    if (active) {
        /* Close the heater and the LEDs before the bounded acknowledgement wait. */
        breath_outputs_bump_kill();
        (void)xSemaphoreTake(s_hub_lock, portMAX_DELAY);
        breath_hub_set_kill_generation(&s_hub, breath_outputs_kill_generation());
        (void)xSemaphoreGive(s_hub_lock);
    }
    (void)xSemaphoreGive(s_wake);
    if (xSemaphoreTake(s_ack, pdMS_TO_TICKS(BREATH_OTA_ACK_WAIT_US / 1000u)) != pdTRUE) {
        if (active) {
            ESP_LOGE(TAG, "owner did not acknowledge the OTA stop: forcing outputs off");
            breath_outputs_failoff_iram();
        } else {
            ESP_LOGE(TAG, "owner did not acknowledge the OTA end");
        }
    }
}

bool breath_control_ready(void)
{
    return atomic_load(&s_ready);
}

const char *breath_result_text(breath_result_t result)
{
    switch (result.reason) {
    case BREATH_REASON_STARTED:
    case BREATH_REASON_COMPLETED:
    case BREATH_REASON_ALREADY_OFF:
    case BREATH_REASON_STOP_REQUESTED:
    case BREATH_REASON_NONE:
        return "";
    case BREATH_REASON_ACTIVE_TEST:
        return "another output test is running";
    case BREATH_REASON_PULSE_CONSUMED:
        return "the heater pulse is already used in this boot";
    case BREATH_REASON_LOCKED:
        return "heating is locked after a fault";
    case BREATH_REASON_SENSOR:
        return "a thermistor fault or the element cutoff inhibits heating";
    case BREATH_REASON_OTA:
        return "output tests are closed during an update";
    case BREATH_REASON_BAD_ARGUMENT:
        return "the command arguments are not valid";
    case BREATH_REASON_QUEUE_FULL:
        return "the output owner is busy";
    case BREATH_REASON_EXPIRED:
        return "the request expired before the output owner ran it";
    case BREATH_REASON_OWNER_UNAVAILABLE:
        return "the output owner is not available";
    case BREATH_REASON_DEADLINE_UNAVAILABLE:
        return "the output deadline timer is not available";
    case BREATH_REASON_WATCHDOG_UNAVAILABLE:
        return "the output owner watchdog is not available";
    case BREATH_REASON_DRIVER_FAULT:
        return "an output driver reported a fault";
    default:
        return "the request failed";
    }
}
