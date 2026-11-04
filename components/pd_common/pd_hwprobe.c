/**
 * Hardware probe of a maintenance product: fan signal and button readings, and a command-only LED walk test.
 * Owner: core. Contract: pd.h "Hardware probe". It drives no pin except the LED data pins during the LED test.
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "cJSON.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led_strip.h"

#include "pd.h"

/** Log tag of this module. */
static const char *TAG = "pd_hwprobe";

/** Number of busy sampling runs of one fan measurement. */
#define HW_RUNS 5
/** Length of one busy sampling run in microseconds. The task yields between runs. */
#define HW_RUN_US 100000
/** Number of pin reads between two clock reads inside a sampling run. */
#define HW_BATCH 256
/** Channel value of the lit pixel: 64 of 255, about 25 percent of one channel. */
#define HW_LEVEL 64
/** Pixels driven beyond the recorded count, so a longer chain shows itself during the walk. */
#define HW_EXTRA 4
/** Time each pixel stays lit during the walk, in milliseconds. */
#define HW_WALK_MS 1000
/** Time pixel 0 shows each of red, green, and blue, in milliseconds. */
#define HW_COLOR_MS 1000
/** Pause after each string, in milliseconds. */
#define HW_GAP_MS 1000

/** Probe pins of the product, NULL until pd_hwprobe_start() succeeds. */
static const pd_hwprobe_t *s_cfg;
/** True while the LED test task runs. Set by the HTTP task, cleared by the test task. */
static atomic_bool s_led_running;

/** Configures one pin as an input with the internal pull-up and no interrupt. */
static esp_err_t input_pullup(int gpio)
{
    /* Pin configuration. */
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << gpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    return gpio_config(&cfg);
}

esp_err_t pd_hwprobe_start(void)
{
    /* Probe pins from the product descriptor. */
    const pd_hwprobe_t *cfg = pd_product()->hwprobe;
    /* Result of the pin setup. */
    esp_err_t err;

    if (cfg == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    /* The same input mode as the stock firmware uses on these pins. */
    err = input_pullup(cfg->fan_gpio);
    if (err == ESP_OK) {
        err = input_pullup(pd_product()->button_gpio);
    }
    if (err != ESP_OK) {
        return err;
    }
    s_cfg = cfg;
    ESP_LOGI(TAG, "probe ready: fan GPIO%d, button GPIO%d", cfg->fan_gpio, pd_product()->button_gpio);
    return ESP_OK;
}

/** Fan signal statistics of one measurement. */
typedef struct {
    uint32_t samples; /**< Pin reads. */
    uint32_t high;    /**< Pin reads that saw a high level. */
    uint32_t rises;   /**< Low-to-high changes seen inside the runs. */
    int64_t span_us;  /**< Time spent sampling, without the yields between runs. */
} fan_stats_t;

/** Samples the fan pin in short busy runs. Edges in the yields between runs are not counted. */
static void sample_fan(int gpio, fan_stats_t *st)
{
    /* Loop index over the runs. */
    int run;

    *st = (fan_stats_t){0};
    for (run = 0; run < HW_RUNS; run++) {
        /* Start time of this run. */
        int64_t start = esp_timer_get_time();
        /* Current time inside this run. */
        int64_t now;
        /* Level of the previous read, reset at each run so a yield never counts as an edge. */
        int prev = gpio_get_level(gpio);

        do {
            /* Loop index over one batch of reads. */
            int i;

            for (i = 0; i < HW_BATCH; i++) {
                /* Level of this read. */
                int level = gpio_get_level(gpio);

                st->high += (uint32_t)level;
                st->rises += (uint32_t)(level && !prev);
                prev = level;
            }
            st->samples += HW_BATCH;
            now = esp_timer_get_time();
        } while (now - start < HW_RUN_US);
        st->span_us += now - start;
        /* The yield lets the idle task and lower-priority tasks run between runs. */
        vTaskDelay(1);
    }
}

char *pd_hwprobe_json(void)
{
    /* Fan statistics of this request. */
    fan_stats_t st;
    /* Document root. */
    cJSON *root;
    /* Member object under construction. */
    cJSON *node;
    /* String array of the LED test. */
    cJSON *arr;
    /* Serialized document. */
    char *json;
    /* Loop index over the LED strings. */
    int i;

    if (s_cfg == NULL) {
        return NULL;
    }
    sample_fan(s_cfg->fan_gpio, &st);
    root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }
    node = cJSON_AddObjectToObject(root, "fan");
    if (node != NULL) {
        cJSON_AddNumberToObject(node, "gpio", s_cfg->fan_gpio);
        cJSON_AddNumberToObject(node, "level", gpio_get_level(s_cfg->fan_gpio));
        cJSON_AddNumberToObject(node, "rises", st.rises);
        cJSON_AddNumberToObject(node, "frequency_hz", st.span_us > 0 ? st.rises * 1e6 / (double)st.span_us : 0);
        cJSON_AddNumberToObject(node, "duty", st.samples > 0 ? st.high / (double)st.samples : 0);
        cJSON_AddNumberToObject(node, "sample_rate_mhz", st.span_us > 0 ? st.samples / (double)st.span_us : 0);
        cJSON_AddNumberToObject(node, "sampled_ms", (double)(st.span_us / 1000));
    }
    node = cJSON_AddObjectToObject(root, "button");
    if (node != NULL) {
        cJSON_AddNumberToObject(node, "gpio", pd_product()->button_gpio);
        cJSON_AddBoolToObject(node, "pressed", gpio_get_level(pd_product()->button_gpio) == 0);
    }
    node = cJSON_AddObjectToObject(root, "led_test");
    if (node != NULL) {
        cJSON_AddBoolToObject(node, "running", atomic_load(&s_led_running));
        cJSON_AddNumberToObject(node, "level", HW_LEVEL);
        arr = cJSON_AddArrayToObject(node, "strings");
        for (i = 0; arr != NULL && i < PD_HW_STRINGS; i++) {
            /* One string entry. */
            cJSON *item = cJSON_CreateObject();

            if (item == NULL) {
                break;
            }
            cJSON_AddNumberToObject(item, "gpio", s_cfg->strings[i].gpio);
            cJSON_AddNumberToObject(item, "count", s_cfg->strings[i].count);
            cJSON_AddItemToArray(arr, item);
        }
    }
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

/**
 * Shows one pixel in one color on a cleared strip, then waits.
 * Returns false without a change when an OTA upload runs, so the test stops and leaves the flash writer alone.
 */
static bool show(led_strip_handle_t strip, uint32_t index, uint8_t r, uint8_t g, uint8_t b, uint32_t ms)
{
    if (pd_web_ota_active()) {
        return false;
    }
    if (led_strip_clear(strip) == ESP_OK && led_strip_set_pixel(strip, index, r, g, b) == ESP_OK) {
        led_strip_refresh(strip);
    }
    vTaskDelay(pdMS_TO_TICKS(ms));
    return true;
}

/**
 * Runs the walk and the color check on one string, then turns it off and frees the RMT channel.
 * Returns false when an OTA upload stopped the test.
 */
static bool test_string(const pd_hw_string_t *s)
{
    /* Strip configuration: WS2812 timing, GRB on the wire, the recorded count plus spare pixels. */
    led_strip_config_t strip_cfg = {
        .strip_gpio_num = s->gpio,
        .max_leds = (uint32_t)s->count + HW_EXTRA,
        .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
    };
    /* RMT backend configuration: 10 MHz, 64 symbols, no DMA, as in the status light. */
    led_strip_rmt_config_t rmt_cfg = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,
        .mem_block_symbols = 64,
        .flags = {.with_dma = 0},
    };
    /* Strip handle of this string. */
    led_strip_handle_t strip;
    /* Result of the driver setup. */
    esp_err_t err = led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &strip);
    /* Loop index over the walked pixels. */
    uint32_t i;
    /* False once an OTA upload stops the test. */
    bool go = true;

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "strip on GPIO%d failed: %s", s->gpio, esp_err_to_name(err));
        return true;
    }
    ESP_LOGI(TAG, "LED test on GPIO%d: walk %u pixels", s->gpio, (unsigned)strip_cfg.max_leds);
    for (i = 0; go && i < strip_cfg.max_leds; i++) {
        go = show(strip, i, HW_LEVEL, 0, 0, HW_WALK_MS);
    }
    go = go && show(strip, 0, HW_LEVEL, 0, 0, HW_COLOR_MS) && show(strip, 0, 0, HW_LEVEL, 0, HW_COLOR_MS) &&
         show(strip, 0, 0, 0, HW_LEVEL, HW_COLOR_MS);
    /* The string goes dark on both paths; an upload that started after this clear does not matter. */
    if (led_strip_clear(strip) != ESP_OK) {
        ESP_LOGW(TAG, "strip on GPIO%d clear failed", s->gpio);
    }
    if (led_strip_del(strip) != ESP_OK) {
        ESP_LOGW(TAG, "strip on GPIO%d delete failed", s->gpio);
    }
    if (go) {
        vTaskDelay(pdMS_TO_TICKS(HW_GAP_MS));
    }
    return go;
}

/** LED test task: tests each string in order until an upload stops it, then clears the running flag and ends. */
static void led_task(void *arg)
{
    /* Loop index over the strings. */
    int i;
    /* False once an OTA upload stops the test. */
    bool go = true;

    (void)arg;
    for (i = 0; go && i < PD_HW_STRINGS; i++) {
        if (s_cfg->strings[i].count > 0) {
            go = test_string(&s_cfg->strings[i]);
        }
    }
    ESP_LOGI(TAG, "%s", go ? "LED test done" : "LED test stopped by an update");
    atomic_store(&s_led_running, false);
    vTaskDelete(NULL);
}

esp_err_t pd_hwprobe_led_test(uint32_t *duration_ms)
{
    /* Expected run time of the whole test. */
    uint32_t total = 0;
    /* Loop index over the strings. */
    int i;
    /* Expected value of the running flag for the swap. */
    bool idle = false;

    if (s_cfg == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (pd_web_ota_active()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!atomic_compare_exchange_strong(&s_led_running, &idle, true)) {
        return ESP_ERR_INVALID_STATE;
    }
    for (i = 0; i < PD_HW_STRINGS; i++) {
        if (s_cfg->strings[i].count > 0) {
            total += (s_cfg->strings[i].count + HW_EXTRA) * HW_WALK_MS + 3 * HW_COLOR_MS + HW_GAP_MS;
        }
    }
    if (xTaskCreate(led_task, "hw_led", 4096, NULL, 3, NULL) != pdPASS) {
        atomic_store(&s_led_running, false);
        return ESP_ERR_NO_MEM;
    }
    if (duration_ms != NULL) {
        *duration_ms = total;
    }
    return ESP_OK;
}
