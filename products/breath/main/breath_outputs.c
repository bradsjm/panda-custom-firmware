/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Breath output driver. It owns every output-register write of the product. The boot-safe call runs before
 * any logging, NVS access, allocation, or task creation. The deadline ISR runs every millisecond in IRAM and can
 * only force outputs off. The control task requests levels through breath_effects_t.
 * Owner: Breath product. Contract: contract.md sections 6.1, 6.2, 6.5, and 6.6, amendment A4.
 */
#include "breath_outputs.h"

#include <stdbool.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "soc/gpio_reg.h"
#include "soc/io_mux_reg.h"

#include "breath_board.h"

/** Log tag of the output driver. */
static const char *TAG = "breath_out";

/** Period of the hardware deadline alarm in microseconds. */
#define DEADLINE_ALARM_US 1000u
/** GPTimer resolution: one tick is one microsecond. */
#define DEADLINE_RESOLUTION_HZ 1000000u
/** Bit mask of the four LEDs. */
#define LED_MASK ((1ULL << BREATH_PIN_LED_DRY) | (1ULL << BREATH_PIN_LED_ON) | (1ULL << BREATH_PIN_LED_AUTO) | \
                  (1ULL << BREATH_PIN_LED_POWER))

/**
 * Deadline and kill record. Every field is touched by the owner task and by the 1 ms ISR under s_lock, so the
 * record stays in DRAM and holds no pointer.
 */
typedef struct {
    volatile uint64_t heater_deadline_us;      /**< Absolute heater deadline. */
    volatile uint64_t sample_valid_until_us;   /**< Last valid sample plus the staleness bound. */
    volatile uint64_t blower_deadline_us;      /**< Absolute blower deadline or post-run end. */
    volatile uint64_t led_deadline_us;         /**< Absolute LED deadline. */
    volatile uint32_t kill_generation;         /**< Incremented by an OTA start. */
    volatile uint32_t armed_generation;        /**< Kill generation accepted by the current heater arm. */
    volatile bool heater_on;                   /**< The heater level is high. */
    volatile uint64_t heater_forced_off_us;    /**< Time the ISR drove an armed heater low, 0 when it did not. */
    volatile uint32_t heater_forced_off_seq;   /**< Sequence of the ISR-off record, 0 when none is unconsumed. */
    volatile bool blower_on;                   /**< The blower level is high. */
    volatile bool led_on;                      /**< An LED level is high. */
    volatile uint8_t led_gpio;                 /**< Selected LED GPIO. */
} deadline_record_t;

/** Lock of the deadline record and of the heater arm. */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
/** Deadline and kill record. */
static deadline_record_t s_deadline;
/** GPIO18 state captured at application entry. */
static breath_gpio18_entry_t s_entry;
/** GPTimer handle of the 1 ms deadline. */
static gptimer_handle_t s_timer;
/** True when the deadline timer started. */
static bool s_deadline_ready;

/** Sets one pin and remembers the first driver error and the output group that caused it. */
static esp_err_t IRAM_ATTR set_pin(int pin, int level, esp_err_t first, breath_output_fault_t *failed,
                                   breath_output_fault_t source)
{
    esp_err_t err = gpio_set_level((gpio_num_t)pin, level); /* Result of this write. */

    if (err != ESP_OK) {
        /* A later blower failure overrides an earlier heater or LED failure, because it alone needs the full kill. */
        if (failed != NULL && (first == ESP_OK || source == BREATH_OUTPUT_FAULT_BLOWER)) {
            *failed = source;
        }
    }
    if (err != ESP_OK && first == ESP_OK) {
        return err;
    }
    return first;
}

/** Writes all four LED latches low. */
static esp_err_t IRAM_ATTR leds_low(esp_err_t first, breath_output_fault_t *failed)
{
    esp_err_t err = first; /* First driver error of the chain. */

    err = set_pin(BREATH_PIN_LED_DRY, BREATH_LED_LEVEL_OFF, err, failed, BREATH_OUTPUT_FAULT_LED);
    err = set_pin(BREATH_PIN_LED_ON, BREATH_LED_LEVEL_OFF, err, failed, BREATH_OUTPUT_FAULT_LED);
    err = set_pin(BREATH_PIN_LED_AUTO, BREATH_LED_LEVEL_OFF, err, failed, BREATH_OUTPUT_FAULT_LED);
    err = set_pin(BREATH_PIN_LED_POWER, BREATH_LED_LEVEL_OFF, err, failed, BREATH_OUTPUT_FAULT_LED);
    return err;
}

bool breath_outputs_boot_safe(void)
{
    uint32_t input_before;  /* Input register before any change. */
    uint32_t iomux_before;  /* IO_MUX register before any change. */
    bool input_enabled;     /* The IO_MUX input enable was already set. */
    uint8_t raw_bit;        /* GPIO18 input bit before any change. */
    int level;              /* GPIO18 level sampled before output setup. */
    gpio_config_t output_cfg = {0}; /* Output configuration without pull or interrupt. */
    esp_err_t err;          /* Result of the pin configuration. */

    input_before = REG_READ(GPIO_IN_REG);
    iomux_before = REG_READ(IO_MUX_GPIO18_REG);
    /* On the ESP32-C3, GPIO_ENABLE is the output enable. The input sense path is FUN_IE in the IO_MUX. */
    input_enabled = (iomux_before & FUN_IE) != 0u;
    raw_bit = (uint8_t)((input_before >> BREATH_PIN_HEATER) & 1u);
    if (!input_enabled) {
        /* Enable input sensing only. Do not touch the output enable before the latch is low. */
        REG_SET_BIT(IO_MUX_GPIO18_REG, FUN_IE);
        esp_rom_delay_us(20);
    }
    level = gpio_get_level(BREATH_PIN_HEATER);
    /* The latch goes low before any direction change, so the pin cannot drive high from reset state. */
    REG_WRITE(GPIO_OUT_W1TC_REG, 1u << BREATH_PIN_HEATER);
    output_cfg.pin_bit_mask = 1ULL << BREATH_PIN_HEATER;
    output_cfg.mode = GPIO_MODE_OUTPUT;
    output_cfg.pull_up_en = GPIO_PULLUP_DISABLE;
    output_cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    output_cfg.intr_type = GPIO_INTR_DISABLE;
    err = gpio_config(&output_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "heater pin setup failed: %s", esp_err_to_name(err));
        return false;
    }
    s_entry.input_enabled_at_entry = input_enabled;
    s_entry.raw_input_bit_at_entry = raw_bit;
    s_entry.have_input_level = true;
    s_entry.input_level_before_output_setup = (uint8_t)(level != 0 ? 1 : 0);
    s_entry.configured_off_level = BREATH_HEATER_LEVEL_OFF;
    s_entry.active_level = BREATH_HEATER_LEVEL_ON;

    /* Blower latch first, then its output direction. */
    REG_WRITE(GPIO_OUT_W1TC_REG, 1u << BREATH_PIN_BLOWER);
    output_cfg.pin_bit_mask = 1ULL << BREATH_PIN_BLOWER;
    err = gpio_config(&output_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "blower pin setup failed: %s", esp_err_to_name(err));
        return false;
    }
    /* All LED latches first, then their output direction. GPIO20 stays undriven. */
    REG_WRITE(GPIO_OUT_W1TC_REG, (uint32_t)LED_MASK);
    output_cfg.pin_bit_mask = LED_MASK;
    err = gpio_config(&output_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LED pin setup failed: %s", esp_err_to_name(err));
        return false;
    }
    ESP_LOGI(TAG, "outputs off: gpio18 entry input=%d raw=%u level=%d", input_enabled ? 1 : 0, raw_bit, level);
    return true;
}

/**
 * GPTimer alarm callback: forces outputs off at their deadlines or on a stale sample or kill. The alarm auto-reloads
 * its counter every period, so the counter is not elapsed time. The time base is esp_timer_get_time(), the same clock
 * that arms every deadline; CONFIG_ESP_TIMER_IN_IRAM keeps it callable while the flash cache is off.
 */
static bool IRAM_ATTR deadline_alarm(gptimer_handle_t timer, const gptimer_alarm_event_data_t *event, void *user_ctx)
{
    uint64_t now_us; /* Deadline time base. */

    (void)timer;
    (void)event;
    (void)user_ctx;
    now_us = (uint64_t)esp_timer_get_time();
    portENTER_CRITICAL_ISR(&s_lock);
    if (s_deadline.heater_on &&
        (s_deadline.sample_valid_until_us == 0u || now_us >= s_deadline.sample_valid_until_us ||
         now_us >= s_deadline.heater_deadline_us || s_deadline.kill_generation != s_deadline.armed_generation)) {
        (void)gpio_set_level((gpio_num_t)BREATH_PIN_HEATER, BREATH_HEATER_LEVEL_OFF);
        s_deadline.heater_on = false;
        s_deadline.heater_forced_off_us = now_us;
        s_deadline.heater_forced_off_seq++;
    }
    if (s_deadline.blower_on && now_us >= s_deadline.blower_deadline_us) {
        (void)gpio_set_level((gpio_num_t)BREATH_PIN_BLOWER, BREATH_BLOWER_LEVEL_OFF);
        s_deadline.blower_on = false;
    }
    if (s_deadline.led_on && now_us >= s_deadline.led_deadline_us) {
        (void)gpio_set_level((gpio_num_t)s_deadline.led_gpio, BREATH_LED_LEVEL_OFF);
        s_deadline.led_on = false;
    }
    portEXIT_CRITICAL_ISR(&s_lock);
    return false;
}

esp_err_t breath_outputs_init(void)
{
    const gptimer_config_t config = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = DEADLINE_RESOLUTION_HZ,
    }; /* Free-running 1 MHz timer. */
    const gptimer_event_callbacks_t callbacks = {
        .on_alarm = deadline_alarm,
    }; /* Alarm callback. */
    const gptimer_alarm_config_t alarm = {
        .alarm_count = DEADLINE_ALARM_US,
        .reload_count = 0,
        .flags.auto_reload_on_alarm = true,
    }; /* 1 ms auto-reload alarm. */
    esp_err_t err; /* Result of the timer calls. */

    if (s_deadline_ready) {
        return ESP_OK;
    }
    err = gptimer_new_timer(&config, &s_timer);
    if (err == ESP_OK) {
        err = gptimer_register_event_callbacks(s_timer, &callbacks, NULL);
    }
    if (err == ESP_OK) {
        err = gptimer_set_alarm_action(s_timer, &alarm);
    }
    if (err == ESP_OK) {
        err = gptimer_enable(s_timer);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "deadline timer setup failed: %s", esp_err_to_name(err));
        if (s_timer != NULL) {
            (void)gptimer_del_timer(s_timer);
            s_timer = NULL;
        }
        return err;
    }
    err = gptimer_start(s_timer);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "deadline timer start failed: %s", esp_err_to_name(err));
        (void)gptimer_disable(s_timer);
        (void)gptimer_del_timer(s_timer);
        s_timer = NULL;
        return err;
    }
    s_deadline_ready = true;
    return ESP_OK;
}

bool breath_outputs_deadline_ready(void)
{
    return s_deadline_ready;
}

uint32_t breath_outputs_kill_generation(void)
{
    uint32_t generation; /* Generation under the lock. */

    portENTER_CRITICAL(&s_lock);
    generation = s_deadline.kill_generation;
    portEXIT_CRITICAL(&s_lock);
    return generation;
}

void breath_outputs_set_sample_valid(uint64_t valid_until_us)
{
    portENTER_CRITICAL(&s_lock);
    s_deadline.sample_valid_until_us = valid_until_us;
    portEXIT_CRITICAL(&s_lock);
}

uint64_t breath_outputs_heater_forced_off_us(void)
{
    uint64_t at; /* Copy taken under the lock. */

    portENTER_CRITICAL(&s_lock);
    at = s_deadline.heater_forced_off_us;
    portEXIT_CRITICAL(&s_lock);
    return at;
}

uint32_t breath_outputs_consume_heater_forced_off(uint64_t *off_us)
{
    uint32_t seq; /* Consumed sequence. */

    portENTER_CRITICAL(&s_lock);
    seq = s_deadline.heater_forced_off_seq;
    if (off_us != NULL) {
        *off_us = s_deadline.heater_forced_off_us;
    }
    s_deadline.heater_forced_off_seq = 0u;
    s_deadline.heater_forced_off_us = 0u;
    portEXIT_CRITICAL(&s_lock);
    return seq;
}

breath_gpio18_entry_t breath_outputs_entry_state(void)
{
    return s_entry;
}

void breath_outputs_bump_kill(void)
{
    portENTER_CRITICAL(&s_lock);
    s_deadline.kill_generation++;
    s_deadline.heater_on = false;
    s_deadline.heater_deadline_us = 0u;
    s_deadline.led_on = false;
    s_deadline.led_deadline_us = 0u;
    (void)gpio_set_level((gpio_num_t)BREATH_PIN_HEATER, BREATH_HEATER_LEVEL_OFF);
    (void)leds_low(ESP_OK, NULL);
    portEXIT_CRITICAL(&s_lock);
}

esp_err_t breath_outputs_apply(const breath_effects_t *effects, uint64_t now_us, breath_output_fault_t *failed)
{
    esp_err_t err = ESP_OK; /* First driver error. */

    if (failed != NULL) {
        *failed = BREATH_OUTPUT_FAULT_NONE;
    }
    if (effects == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (effects->heater_set) {
        portENTER_CRITICAL(&s_lock);
        if (effects->heater_on) {
            /* The final generation check and the write stay in one short critical section. */
            if (!s_deadline_ready || effects->heater_deadline_us == 0u ||
                s_deadline.kill_generation != effects->heater_arm_generation ||
                s_deadline.heater_forced_off_seq != effects->heater_reconciled_seq ||
                s_deadline.sample_valid_until_us == 0u || now_us >= s_deadline.sample_valid_until_us) {
                err = ESP_ERR_INVALID_STATE;
            } else {
                s_deadline.heater_deadline_us = effects->heater_deadline_us;
                s_deadline.armed_generation = effects->heater_arm_generation;
                s_deadline.heater_on = true;
                if (gpio_set_level((gpio_num_t)BREATH_PIN_HEATER, BREATH_HEATER_LEVEL_ON) != ESP_OK) {
                    s_deadline.heater_on = false;
                    err = ESP_FAIL;
                    if (failed != NULL) {
                        *failed = BREATH_OUTPUT_FAULT_HEATER;
                    }
                }
            }
        } else {
            if (gpio_set_level((gpio_num_t)BREATH_PIN_HEATER, BREATH_HEATER_LEVEL_OFF) != ESP_OK) {
                err = ESP_FAIL;
                if (failed != NULL) {
                    *failed = BREATH_OUTPUT_FAULT_HEATER;
                }
            }
            s_deadline.heater_on = false;
            s_deadline.heater_deadline_us = 0u;
        }
        portEXIT_CRITICAL(&s_lock);
    }
    if (effects->blower_set) {
        if (effects->blower_on && effects->blower_deadline_us != 0u) {
            err = set_pin(BREATH_PIN_BLOWER, BREATH_BLOWER_LEVEL_ON, err, failed, BREATH_OUTPUT_FAULT_BLOWER);
            portENTER_CRITICAL(&s_lock);
            s_deadline.blower_deadline_us = effects->blower_deadline_us;
            s_deadline.blower_on = true;
            portEXIT_CRITICAL(&s_lock);
        } else {
            err = set_pin(BREATH_PIN_BLOWER, BREATH_BLOWER_LEVEL_OFF, err, failed, BREATH_OUTPUT_FAULT_BLOWER);
            portENTER_CRITICAL(&s_lock);
            s_deadline.blower_on = false;
            s_deadline.blower_deadline_us = 0u;
            portEXIT_CRITICAL(&s_lock);
        }
    }
    if (effects->led_mask_set) {
        /* The four-bit mask replaces the single selected LED. A blink bit uses an absolute monotonic phase. */
        int8_t pins[BREATH_LED_COUNT_MASK] = {BREATH_PIN_LED_AUTO, BREATH_PIN_LED_ON, BREATH_PIN_LED_DRY,
                                              BREATH_PIN_LED_POWER}; /* Mask bit to pin. */
        unsigned i; /* Mask bit. */

        for (i = 0; i < BREATH_LED_COUNT_MASK; i++) {
            bool on = (effects->led_mask & (1u << i)) != 0u; /* Solid bit. */
            bool blink = (effects->led_blink_mask & (1u << i)) != 0u; /* Blink bit. */

            if (blink) {
                uint64_t half = i == 3 ? 250000u : 500000u; /* 2 Hz on the power bit, 1 Hz otherwise. */
                on = ((now_us / half) & 1u) == 0u;
            }
            err = set_pin(pins[i], on ? BREATH_LED_LEVEL_ON : BREATH_LED_LEVEL_OFF, err, failed,
                          BREATH_OUTPUT_FAULT_LED);
        }
        portENTER_CRITICAL(&s_lock);
        s_deadline.led_on = false;
        s_deadline.led_deadline_us = 0u;
        portEXIT_CRITICAL(&s_lock);
    } else if (effects->led_set) {
        /* Every LED goes low before the selected LED goes high. */
        err = leds_low(err, failed);
        portENTER_CRITICAL(&s_lock);
        s_deadline.led_on = false;
        s_deadline.led_deadline_us = 0u;
        if (effects->led_on && effects->led_gpio >= 0 && effects->led_deadline_us != 0u) {
            err = set_pin(effects->led_gpio, BREATH_LED_LEVEL_ON, err, failed, BREATH_OUTPUT_FAULT_LED);
            s_deadline.led_gpio = (uint8_t)effects->led_gpio;
            s_deadline.led_deadline_us = effects->led_deadline_us;
            s_deadline.led_on = true;
        }
        portEXIT_CRITICAL(&s_lock);
    }
    return err;
}

void IRAM_ATTR breath_outputs_failoff_iram(void)
{
    portENTER_CRITICAL(&s_lock);
    (void)gpio_set_level((gpio_num_t)BREATH_PIN_HEATER, BREATH_HEATER_LEVEL_OFF);
    (void)gpio_set_level((gpio_num_t)BREATH_PIN_BLOWER, BREATH_BLOWER_LEVEL_OFF);
    (void)leds_low(ESP_OK, NULL);
    s_deadline.heater_on = false;
    s_deadline.blower_on = false;
    s_deadline.led_on = false;
    s_deadline.heater_deadline_us = 0u;
    s_deadline.blower_deadline_us = 0u;
    s_deadline.led_deadline_us = 0u;
    portEXIT_CRITICAL(&s_lock);
}

void IRAM_ATTR breath_outputs_heater_off_iram(void)
{
    portENTER_CRITICAL(&s_lock);
    (void)gpio_set_level((gpio_num_t)BREATH_PIN_HEATER, BREATH_HEATER_LEVEL_OFF);
    s_deadline.heater_on = false;
    s_deadline.heater_deadline_us = 0u;
    portEXIT_CRITICAL(&s_lock);
}

void breath_outputs_shutdown(void)
{
    /* Heater low before every other shutdown action. */
    (void)gpio_set_level((gpio_num_t)BREATH_PIN_HEATER, BREATH_HEATER_LEVEL_OFF);
    portENTER_CRITICAL(&s_lock);
    s_deadline.heater_on = false;
    s_deadline.heater_deadline_us = 0u;
    portEXIT_CRITICAL(&s_lock);
    (void)leds_low(ESP_OK, NULL);
    /* A running blower stays high until reset, as contract section 6.6 requires. */
    ESP_LOGW(TAG, "shutdown: heater and LEDs off, blower left as is");
}
