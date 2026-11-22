/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * PWR owner task. See pwr_control.h.
 *
 * Threading: the owner task is the only writer of GPIO7 and GPIO18 after app_main and the only user of the pure logic,
 * protection, persistence, and meter state (s_l, s_p, s_ps, s_m). Other tasks use three small locks, none of which is
 * held while waiting for another task: s_hub_lock (command queue and completion slots), s_snap_lock (the published
 * snapshot), and s_gate_lock (OTA gate flag and settings permission tokens).
 * Owner: PWR integration.
 */
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include "pd.h"
#include "pd_ext.h"
#include "pwr_board.h"
#include "pwr_button.h"
#include "pwr_control.h"
#include "pwr_history.h"
#include "pwr_indicator.h"
#include "pwr_meter.h"
#include "pwr_persist.h"
#include "pwr_protect.h"
#include "pwr_settings.h"
#include "pwr_touch.h"

/** Log tag of the owner. */
static const char *TAG = "pwr_ctl";

/** Stack size of the owner task in bytes. It runs settings writes (cJSON, NVS) and event log lines (full printf). At 4096,
 * a burst of Touch countdown commands left 392 bytes free on the PWR. */
#define OWNER_STACK 5120
/** Priority of the owner task. */
#define OWNER_PRIORITY 4
/** NVS namespace of this firmware. The settings record and the three power records share it. */
#define NVS_NS "psfw"
/** NVS key of the relay_last record (u8, 0 or 1). */
#define KEY_RELAY "relay_last"
/** NVS key of the energy record (u64, mWh). */
#define KEY_ENERGY "energy"
/** NVS key of the protection lockout record (blob of PWR_TRIP_BLOB_LEN bytes). */
#define KEY_TRIP "protect_trip"
/** Longest wait of the startup acknowledgement in milliseconds. */
#define BOOT_WAIT_MS 3000
/** Longest wait for the owner acknowledgement of an OTA gate change in milliseconds. */
#define OTA_ACK_WAIT_MS 5000
/** Longest wait for settings permission tokens to drain at the OTA start in milliseconds. */
#define OTA_TOKEN_WAIT_MS 2000
/** Poll interval of waiters in milliseconds. */
#define WAIT_POLL_MS 10
/** Period of the heap and stack log in microseconds. */
#define HEAP_LOG_PERIOD_US 5000000
/** Owner idle wake period in milliseconds. */
#define IDLE_WAKE_MS 100
/** Longest owner sleep while a button press is in progress, in milliseconds. */
#define BUTTON_WAIT_MS 20
/** Largest number of persistence plans one flush runs. */
#define FLUSH_GUARD 6
/** Depth of the HTTP command queue. */
#define TOUCH_HTTPQ_DEPTH 4
/** Depth of the Touch receive queue. */
#define TOUCH_RXQ_DEPTH 8
/** Largest number of received Touch messages the owner handles per iteration. */
#define TOUCH_RX_BUDGET 2
/** Shortest wait before a Touch timer wake in milliseconds, so a timer that stays due cannot spin the owner. */
#define TOUCH_MIN_WAIT_MS 2

/** Lock of the command queue and completion slots. */
static SemaphoreHandle_t s_hub_lock;
/** Lock of the published snapshot. */
static SemaphoreHandle_t s_snap_lock;
/** Lock of the OTA gate flag and the permission token count. */
static SemaphoreHandle_t s_gate_lock;
/** Binary semaphore the owner gives after the startup and after each OTA gate change. */
static SemaphoreHandle_t s_ack;
/** Owner task handle. NULL before the start and in safe mode. */
static TaskHandle_t s_task;
/** True while the owner accepts commands. */
static volatile bool s_ready;
/** Command queue and completion slots. Guarded by s_hub_lock. */
static pwr_hub_t s_hub;
/** Newest published snapshot. Guarded by s_snap_lock. */
static pwr_snapshot_t s_snap;
/** Published power history ring, oldest entry first. Guarded by s_snap_lock. */
static pwr_history_t s_hist;
/** Owner scratch of the history ring, so the record call runs outside s_snap_lock (owner task only). */
static pwr_history_t s_hist_next;
/** Copy of the history ring for one pwr_control_history() call (HTTP server task only). */
static pwr_history_t s_hist_copy;
/** OTA gate: set by the OTA starter, read lock-free by producers, written under s_gate_lock. */
static volatile bool s_ota_gate;
/** Number of settings permission tokens in use. Guarded by s_gate_lock. */
static int s_tokens;
/** Wanted OTA state, set by the OTA caller and reconciled by the owner. */
static volatile bool s_ota_want;
/** True from the moment the OTA caller asks the owner for a gate change until the owner handled it. */
static volatile bool s_ota_req;
/** True when power or Touch settings changed since the owner last looked. */
static atomic_bool s_settings_dirty;
/** Emergency request: any task stores true, the owner consumes it with an exchange. */
static atomic_bool s_emergency;
/** Count of emergency requests the owner imported and fully applied. A requester waits for it to move. */
static atomic_uint s_emerg_done;
/** True while the owner holds an imported emergency that its next logic call services (owner task only). */
static bool s_emerg_taken;
/** Admission epoch last published to the hub (owner task only). */
static uint32_t s_hub_epoch;
/** Command kind and reason of the last logged ignored Touch command, so that a repeated refusal logs once. */
static int s_touch_ignored_last = -1;
/** Command that the owner executes now, so a settings save writes only that command's field (owner task only). */
static pwr_cmd_kind_t s_cmd_kind;

/** One queued Touch message with the admission epoch that held when its callback ran. */
typedef struct {
    pwr_touch_rx_t rx; /**< Copied message and metadata. */
    uint32_t epoch;    /**< Admission epoch at the callback, so a trip after the arrival still discards an ON. */
} touch_item_t;

/** One queued HTTP command frame (POST /cmd) with its arrival time and the admission epoch of the request. */
typedef struct {
    uint8_t data[PWR_TOUCH_HTTP_MAX_FRAME]; /**< Copied AA frame. */
    uint8_t len;                            /**< Frame length in bytes. */
    int64_t arrival_us;                     /**< Time the HTTP handler queued the frame, the base of the 400 ms deadline. */
    uint32_t epoch;                         /**< Admission epoch when the handler queued the frame. */
} http_item_t;

/** Touch receive queue. Created once by the adapter before ESP-NOW starts; NULL until then. */
static QueueHandle_t s_rxq;
/** Queue of HTTP command frames. Created by pwr_control_start(); NULL when the creation failed. */
static QueueHandle_t s_httpq;
/** Scratch item of the owner for one HTTP command frame (owner task only). */
static http_item_t s_hitem;
/** Pending GET /get_power contact: any task stores true, the owner consumes it with an exchange. Uses no queue slot. */
static atomic_bool s_http_seen;
/** Scratch of the receive callback (the ESP-NOW callbacks run in one task). Spares that task's stack. */
static touch_item_t s_cb_item;
/** Scratch item of the owner (owner task only). */
static touch_item_t s_item;
/** Count of Touch messages dropped because the queue was full or absent. */
static atomic_uint s_rx_dropped;
/** Admission epoch published for the receive callback. */
static atomic_uint s_epoch_pub;
/** True after the network started (set at NETWORK_READY). */
static atomic_bool s_net_ready;
/** True after the owner tried to start the Touch adapter (owner task only). */
static bool s_touch_tried;
/** Owner effects scratch of the adapter calls (owner task only). */
static pwr_touch_owner_fx_t s_tfx;
/** Snapshot scratch for the status reply (owner task only). */
static pwr_snapshot_t s_tsnap;
/** Network status scratch for the status reply (owner task only). */
static pd_net_status_t s_tnet;
/** Rx drop count as last logged (owner task only). */
static unsigned s_rx_dropped_logged;
/** Time of the last drop notice (owner task only). */
static int64_t s_rx_drop_log_us;

/** Owner logic state (owner task only). */
static pwr_logic_t s_l;
/** Protection state (owner task only). */
static pwr_protect_t s_p;
/** Persistence state (owner task only). */
static pwr_persist_state_t s_ps;
/** Meter state (owner task only). */
static pwr_meter_t s_m;
/** Level the relay output drives now: true is on (owner task only). */
static bool s_gpio_relay;
/** Level the USB1 output drives now: true is on (owner task only). */
static bool s_gpio_usb;
/** True when the state document should be touched at the end of the iteration (owner task only). */
static bool s_publish;
/** Time of the next periodic heap log (owner task only). */
static int64_t s_next_heap_log_us;
/** Last logged relay off-write failure state, for transition logs (owner task only). */
static bool s_logged_relay_fail;
/** Last logged lockout write failure state, for transition logs (owner task only). */
static bool s_logged_trip_fail;
/** Last logged energy reset result, set by the energy reset effect (owner task only). */
static bool s_energy_reset_ok;
/** True when the last settings save of the owner succeeded (owner task only). */
static bool s_settings_save_ok;

/* ------------------------------------------------------------------------------------------
 * Text helpers
 * ---------------------------------------------------------------------------------------- */

/** Returns the log name of a command source. */
static const char *source_name(pwr_cmd_source_t source)
{
    switch (source) {
    case PWR_SRC_WEB:
        return "web";
    case PWR_SRC_HA:
        return "Home Assistant";
    case PWR_SRC_BUTTON:
        return "button";
    case PWR_SRC_TOUCH:
        return "Touch";
    case PWR_SRC_AUTO:
    default:
        return "countdown";
    }
}

/** Returns the wire name of a check. */
static const char *check_name(pwr_check_t check)
{
    switch (check) {
    case PWR_CHECK_P1:
        return "P1";
    case PWR_CHECK_P1B:
        return "P1b";
    case PWR_CHECK_P2:
        return "P2";
    case PWR_CHECK_P4:
        return "P4";
    case PWR_CHECK_P7:
        return "P7";
    case PWR_CHECK_P8:
        return "P8";
    case PWR_CHECK_NONE:
    default:
        return "none";
    }
}

/** Returns the unit text of a trip value. */
static const char *unit_name(pwr_unit_t unit)
{
    switch (unit) {
    case PWR_UNIT_W:
        return "W";
    case PWR_UNIT_A:
        return "A";
    case PWR_UNIT_S:
        return "s";
    case PWR_UNIT_NONE:
    default:
        return "";
    }
}

const char *pwr_result_text(pwr_result_t result)
{
    switch (result.reason) {
    case PWR_REASON_OK:
        return "";
    case PWR_REASON_PENDING:
        return "pending";
    case PWR_REASON_BAD_INPUT:
        return "bad input";
    case PWR_REASON_UNKNOWN:
        return "unknown command";
    case PWR_REASON_FOLLOW:
        return "USB1 follows the relay (usb1_follow is on)";
    case PWR_REASON_OTA:
        return "a firmware update is running";
    case PWR_REASON_RELAY_OFF:
        return "the relay is off";
    case PWR_REASON_BUSY:
        return "busy, nothing changed";
    case PWR_REASON_EXPIRED:
        return "busy, the command expired before it started, nothing changed";
    case PWR_REASON_PRETRIP:
        return "a protection trip came first, nothing changed";
    case PWR_REASON_NOT_READY:
        return "power control is not running";
    case PWR_REASON_PERSIST_FAILED:
        return "persist_failed: the output changed but the record was not saved, retrying";
    case PWR_REASON_TOUCH_UNAVAILABLE:
        return "the Touch link is not available";
    case PWR_REASON_TOUCH_ERASE_PENDING:
        return "the Touch is unbound at runtime, but removing its stored record is pending; a restart can restore it";
    case PWR_REASON_AUTO_OFF_OFF:
        return "auto power-off is off";
    case PWR_REASON_COUNTDOWN_OTHER:
        return "another countdown is running";
    default:
        return "command failed";
    }
}

/* ------------------------------------------------------------------------------------------
 * Heap and stack log
 * ---------------------------------------------------------------------------------------- */

/**
 * Logs one structured line with the heap and stack figures. The values are captured before the formatting call
 * allocates. Stack figures are free bytes at the low-water mark (the RISC-V port counts stack in bytes). The Home
 * Assistant figure is 0 while that task does not run. Callable from any task.
 */
static void log_heap(const char *phase)
{
    const int64_t uptime_us = esp_timer_get_time();                                         /* Monotonic time. */
    const size_t free8 = heap_caps_get_free_size(MALLOC_CAP_8BIT);                           /* Free 8-bit heap. */
    const size_t min8 = heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT);                    /* Lifetime minimum. */
    const size_t big8 = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);                   /* Largest block. */
    const size_t int_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);  /* Free internal. */
    const size_t int_min = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); /* Internal minimum. */
    const size_t owner_stack = s_task != NULL ? (size_t)uxTaskGetStackHighWaterMark(s_task) : 0u; /* Owner stack. */
    const size_t ha_stack = pd_ha_stack_high_water();                                        /* HA task stack. */

    ESP_LOGI(TAG,
             "heap uptime_us=%lld phase=%s free8=%u min8=%u largest8=%u int_free=%u int_min=%u "
             "owner_stack_free_bytes=%u ha_stack_free_bytes=%u",
             (long long)uptime_us, phase, (unsigned)free8, (unsigned)min8, (unsigned)big8, (unsigned)int_free,
             (unsigned)int_min, (unsigned)owner_stack, (unsigned)ha_stack);
}

/* ------------------------------------------------------------------------------------------
 * Records (NVS adapter)
 * ---------------------------------------------------------------------------------------- */

/** Executes one persistence plan with set plus commit. Returns true only after the commit succeeded. */
static bool nvs_write_plan(const pwr_write_plan_t *plan)
{
    nvs_handle_t h;                       /* Handle of the namespace. */
    uint8_t blob[PWR_TRIP_BLOB_LEN];      /* Encoded lockout record. */
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h); /* Result of the NVS calls. */

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "record write: nvs_open failed: %s", esp_err_to_name(err));
        return false;
    }
    switch (plan->kind) {
    case PWR_WRITE_RELAY_LAST:
        err = nvs_set_u8(h, KEY_RELAY, plan->relay_on ? 1u : 0u);
        break;
    case PWR_WRITE_TRIP_SET:
        pwr_trip_encode(&plan->trip, blob);
        err = nvs_set_blob(h, KEY_TRIP, blob, sizeof(blob));
        break;
    case PWR_WRITE_TRIP_CLEAR:
        err = nvs_erase_key(h, KEY_TRIP);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
        }
        break;
    case PWR_WRITE_ENERGY:
    case PWR_WRITE_ENERGY_RESET:
        err = nvs_set_u64(h, KEY_ENERGY, plan->energy_mwh);
        break;
    case PWR_WRITE_NONE:
    default:
        err = ESP_ERR_INVALID_ARG;
        break;
    }
    if (err == ESP_OK) {
        err = nvs_commit(h); /* A set without a commit is no persistence. */
    }
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "record write (kind %d) failed: %s", (int)plan->kind, esp_err_to_name(err));
    }
    return err == ESP_OK;
}

/** Reads the three records at boot. A missing namespace or key is MISSING. Any other failure is ERROR. */
static void read_records(pwr_boot_records_t *r)
{
    nvs_handle_t h;      /* Handle of the namespace. */
    uint8_t u8 = 0;      /* relay_last value. */
    uint8_t blob[32];    /* Lockout record buffer. */
    size_t len = 0;      /* Lockout record length. */
    uint64_t u64 = 0;    /* Energy value. */
    esp_err_t err;       /* Result of the NVS calls. */

    memset(r, 0, sizeof(*r));
    err = nvs_open(NVS_NS, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return; /* The namespace does not exist yet: every record is missing. */
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "records unreadable: nvs_open failed: %s", esp_err_to_name(err));
        r->relay_last_state = PWR_REC_ERROR;
        r->trip_state = PWR_REC_ERROR;
        r->energy_state = PWR_REC_ERROR;
        return;
    }

    err = nvs_get_u8(h, KEY_RELAY, &u8);
    if (err == ESP_OK) {
        r->relay_last_state = pwr_relay_last_decode(&u8, &r->relay_last_on);
    } else if (err != ESP_ERR_NVS_NOT_FOUND) {
        r->relay_last_state = PWR_REC_ERROR;
    }

    err = nvs_get_blob(h, KEY_TRIP, NULL, &len);
    if (err == ESP_OK) {
        if (len > sizeof(blob)) {
            r->trip_state = PWR_REC_ERROR;
        } else {
            err = nvs_get_blob(h, KEY_TRIP, blob, &len);
            r->trip_state = err == ESP_OK ? pwr_trip_decode(blob, len, &r->trip) : PWR_REC_ERROR;
        }
    } else if (err != ESP_ERR_NVS_NOT_FOUND) {
        r->trip_state = PWR_REC_ERROR;
    }

    err = nvs_get_u64(h, KEY_ENERGY, &u64);
    if (err == ESP_OK) {
        r->energy_state = PWR_REC_OK;
        r->energy_mwh = u64;
    } else if (err != ESP_ERR_NVS_NOT_FOUND) {
        r->energy_state = PWR_REC_ERROR;
    }
    nvs_close(h);
}

/* ------------------------------------------------------------------------------------------
 * Effects
 * ---------------------------------------------------------------------------------------- */

/** Drives the relay output. Active low. */
static void gpio_relay(bool on)
{
    esp_err_t err = gpio_set_level(PWR_PIN_RELAY, on ? PWR_RELAY_LEVEL_ON : PWR_RELAY_LEVEL_OFF); /* Driver result. */

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "relay output write failed: %s", esp_err_to_name(err));
    }
}

/** Drives the USB1 output. Active high. */
static void gpio_usb(bool on)
{
    esp_err_t err = gpio_set_level(PWR_PIN_USB1, on ? PWR_USB1_LEVEL_ON : PWR_USB1_LEVEL_OFF); /* Driver result. */

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "USB1 output write failed: %s", esp_err_to_name(err));
    }
}

/**
 * Saves the one setting that the running command changed: usb1_follow, auto_off, or the countdown
 * duration. A sparse patch of that field only keeps a concurrent API change of any other setting. Returns true when the store accepted and
 * wrote it.
 */
static bool save_settings(const pwr_settings_t *want)
{
    char json[64];       /* Patch document. */
    char err_text[96];   /* Validation message. */
    uint32_t mask = 0;   /* Changed groups. */
    esp_err_t err;       /* Result of the store. */

    switch (s_cmd_kind) {
    case PWR_CMD_FOLLOW_SET:
        snprintf(json, sizeof(json), "{\"pwr\":{\"usb1_follow\":%s}}", want->usb1_follow ? "true" : "false");
        break;
    case PWR_CMD_DURATION_SET:
        snprintf(json, sizeof(json), "{\"pwr\":{\"countdown_s\":%u}}", (unsigned)want->countdown_s);
        break;
    case PWR_CMD_AUTO_OFF_SET:
    default:
        snprintf(json, sizeof(json), "{\"pwr\":{\"auto_off\":%s}}", want->auto_off ? "true" : "false");
        break;
    }
    err = pd_settings_apply_json(json, strlen(json), true, &mask, err_text, sizeof(err_text));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "settings not saved: %s", err_text[0] != '\0' ? err_text : esp_err_to_name(err));
        return false;
    }
    return true;
}

/** Moves a pending emergency request into the logic state. The next logic call services it. Owner task only. */
static void emergency_import(void)
{
    if (atomic_exchange(&s_emergency, false)) {
        pwr_logic_emergency_request(&s_l);
        s_emerg_taken = true;
    }
}

/** Reports an imported emergency as applied, after its effects ran. Owner task only. */
static void emergency_ack(void)
{
    if (s_emerg_taken) {
        s_emerg_taken = false;
        atomic_fetch_add(&s_emerg_done, 1u);
    }
}

/** Applies the committed settings to the logic and the protection. force skips the dirty-flag check. Owner task only. */
static void reconcile_settings(bool force);

/** Applies the effects of one logic call: GPIO first, then persistence scheduling, then publish. Owner task only. */
static void apply_fx(const pwr_effects_t *fx, int64_t now)
{
    if (fx->relay_apply) {
        if (fx->relay_on != s_gpio_relay) {
            pwr_protect_relay_edge(&s_p, fx->relay_on, now);
        }
        gpio_relay(fx->relay_on);
        s_gpio_relay = fx->relay_on;
    }
    if (fx->usb1_apply) {
        gpio_usb(fx->usb1_on);
        s_gpio_usb = fx->usb1_on;
    }
    if (fx->persist_trip_set) {
        pwr_persist_trip_set(&s_ps, &fx->trip_record, now);
    }
    if (fx->persist_trip_clear) {
        pwr_persist_trip_clear(&s_ps, fx->trip_clear_generation, now);
    }
    if (fx->persist_relay) {
        pwr_persist_relay_changed(&s_ps, fx->relay_on, now);
    }
    if (fx->settings_apply) {
        if (fx->settings_auto_off_only) {
            s_cmd_kind = PWR_CMD_AUTO_OFF_SET; /* Completion or cancel of a Touch countdown: save the auto_off field only. */
        }
        s_settings_save_ok = save_settings(&fx->settings);
        /* Whatever the store holds now is the truth: it drops a failed change and takes a sibling field that the API changed. */
        reconcile_settings(true);
    }
    if (fx->profile_reset) {
        pwr_protect_profile_reset(&s_p);
    }
    if (fx->energy_reset) {
        pwr_write_plan_t plan = pwr_persist_energy_reset_plan(&s_ps); /* Reset plan (value zero). */
        bool ok = nvs_write_plan(&plan);                              /* True after the commit. */

        pwr_persist_complete_energy_reset(&s_ps, &s_m.energy, ok, now);
        s_energy_reset_ok = ok;
        pd_log_event(ok ? PD_LOG_INFO : PD_LOG_ERROR, ok ? "Energy total reset" : "Energy reset not saved, total unchanged");
    }
    switch (fx->log) {
    case PWR_LOG_RELAY:
        pd_log_event(PD_LOG_INFO, "Relay %s from %s", fx->log_on ? "on" : "off", source_name(fx->log_source));
        break;
    case PWR_LOG_TRIP:
        pd_log_event(PD_LOG_ERROR, "Protection trip %s at %.1f %s, relay off", check_name(fx->trip_record.check),
                     (double)fx->trip_record.value_milli / 1000.0, unit_name(fx->trip_record.unit));
        break;
    case PWR_LOG_TRIP_CLEAR:
        pd_log_event(PD_LOG_WARN, "Lockout cleared, relay on from %s", source_name(fx->log_source));
        break;
    case PWR_LOG_COUNTDOWN:
        pd_log_event(PD_LOG_INFO, "Countdown ended, relay off");
        break;
    case PWR_LOG_NONE:
    default:
        break;
    }
    if (fx->publish) {
        s_publish = true;
    }
    if (s_hub_epoch != s_l.admission_epoch) {
        /* Every latch and every serviced emergency advances the epoch: an ON admitted before it can no longer run. */
        s_hub_epoch = s_l.admission_epoch;
        atomic_store(&s_epoch_pub, s_hub_epoch);
        xSemaphoreTake(s_hub_lock, portMAX_DELAY);
        pwr_hub_set_trip_generation(&s_hub, s_hub_epoch);
        xSemaphoreGive(s_hub_lock);
    }
}

/** Runs the time rules and the protection checks: one sample (optional) and the wall-clock checks. Owner task only. */
static void safety_pass(const pwr_sample_t *sample)
{
    int64_t now = esp_timer_get_time(); /* Time of the pass. */
    pwr_trip_request_t req;             /* Trip request of the checks. */
    pwr_effects_t fx;                   /* Effects of the logic. */

    if (!s_l.ready) {
        return;
    }
    memset(&req, 0, sizeof(req));
    if (sample != NULL) {
        pwr_protect_sample(&s_p, sample, s_gpio_relay, now, &req);
    }
    if (!req.trip) {
        pwr_protect_tick(&s_p, s_gpio_relay, now, &req);
    }
    if (req.trip) {
        memset(&fx, 0, sizeof(fx));
        pwr_logic_trip(&s_l, &req, now, &fx);
        apply_fx(&fx, now);
    }
    emergency_import();
    pwr_logic_tick(&s_l, now, &fx); /* Emergency flag and countdown. Never switches the relay on. */
    apply_fx(&fx, now);
    emergency_ack();
}

/** Runs the persistence plans that are due, with a protection pass after each flash operation. Owner task only. */
static void flush_persist(void)
{
    int guard; /* Plan counter. */

    for (guard = 0; guard < FLUSH_GUARD; guard++) {
        int64_t now = esp_timer_get_time();                            /* Time of the check. */
        pwr_write_plan_t plan = pwr_persist_due(&s_ps, now, s_l.ota); /* Next due write. */
        bool ok;                                                      /* True after the commit. */

        if (plan.kind == PWR_WRITE_NONE) {
            return;
        }
        ok = nvs_write_plan(&plan);
        pwr_persist_complete(&s_ps, &plan, ok, esp_timer_get_time());
        safety_pass(NULL);
        if (!ok) {
            pwr_write_plan_t again = pwr_persist_due(&s_ps, esp_timer_get_time(), s_l.ota); /* Plan after the failure. */

            if (again.kind == plan.kind && again.generation == plan.generation) {
                return; /* The same plan is due again: leave it to the next iteration. */
            }
        }
    }
}

/* ------------------------------------------------------------------------------------------
 * Touch link (owner side)
 * ---------------------------------------------------------------------------------------- */

/** Drains the command queue. Owner task only. */
static void drain_queue(void);

/**
 * Admits one decoded Touch mutation to the command hub with source TOUCH. The deadline is 400 ms after the callback
 * arrival, so a message that waited in the receive queue cannot outlive its window. The observed admission epoch is the
 * one stamped at the callback. Returns true when the hub took the command. Owner task only.
 */
static bool touch_admit(pwr_cmd_kind_t kind, bool on, uint32_t value, int64_t arrival_us, uint32_t epoch)
{
    pwr_result_t rejected;                  /* Refusal of the hub. */
    uint32_t keep;                          /* Epoch the hub observes for other producers. */
    bool ok;                                /* True when the hub took the command. */
    int64_t now = esp_timer_get_time();     /* Admission time. */

    if (s_ota_gate || s_l.ota) {
        ESP_LOGW(TAG, "Touch command ignored: a firmware update is running");
        return false;
    }
    if (arrival_us + PWR_CMD_DEADLINE_US <= now) {
        ESP_LOGW(TAG, "Touch command expired before admission, nothing changed");
        return false;
    }
    xSemaphoreTake(s_hub_lock, portMAX_DELAY);
    keep = s_hub.trip_generation;
    s_hub.trip_generation = epoch;
    ok = pwr_hub_submit(&s_hub, kind, PWR_SRC_TOUCH, on, value, arrival_us, PWR_SLOT_NONE, 0, &rejected);
    s_hub.trip_generation = keep;
    xSemaphoreGive(s_hub_lock);
    if (!ok) {
        ESP_LOGW(TAG, "Touch command dropped: the command queue is full");
    }
    return ok;
}

/** Offers the credentials of a Touch to the settings store. They are used only when no network is saved. Never logged. */
static void touch_credentials(pwr_touch_credentials_t *cred)
{
    bool applied = false; /* True when the store saved the network. */
    esp_err_t err;        /* Result of the store. */

    if (cred->ssid[0] == '\0') {
        pd_log_event(PD_LOG_INFO, "Touch Wi-Fi credentials ignored: they are empty");
    } else {
        err = pd_settings_apply_wifi_if_unset(cred->ssid, cred->password, &applied);
        if (err != ESP_OK) {
            pd_log_event(PD_LOG_WARN, "Touch Wi-Fi credentials not saved");
        } else if (applied) {
            pd_log_event(PD_LOG_INFO, "Touch Wi-Fi credentials saved");
        } else {
            pd_log_event(PD_LOG_INFO, "Touch Wi-Fi credentials ignored: a network is already saved");
        }
    }
    memset(cred, 0, sizeof(*cred));
}

/**
 * Applies the owner effects of one adapter call: the pause bit, the publish flag, the diagnostic, and the decoded
 * action. epoch is the admission epoch of the message. Returns true when a command entered the hub. Owner task only.
 */
static bool touch_apply(pwr_touch_owner_fx_t *fx, int64_t now, uint32_t epoch)
{
    bool admitted = false; /* True when a command entered the hub. */
    pwr_touch_action_t *a = &fx->action; /* Decoded action. */

    if (fx->pause_update) {
        pwr_logic_pause(&s_l, PWR_PAUSE_TOUCH_LOST, fx->touch_lost, now);
        s_publish = true;
    }
    if (fx->publish) {
        s_publish = true;
    }
    pwr_touch_log_diag(&fx->diag, now);
    if (!fx->has_action) {
        return false;
    }
    switch (a->kind) {
    case PWR_TOUCH_ACT_RELAY:
        admitted = touch_admit(PWR_CMD_RELAY_SET, a->on, 0, a->arrival_us, epoch);
        break;
    case PWR_TOUCH_ACT_AUTO_OFF:
        admitted = touch_admit(PWR_CMD_AUTO_OFF_SET, a->on, 0, a->arrival_us, epoch);
        break;
    case PWR_TOUCH_ACT_USB1:
        admitted = touch_admit(PWR_CMD_USB1_SET, a->on, 0, a->arrival_us, epoch);
        break;
    case PWR_TOUCH_ACT_FOLLOW:
        admitted = touch_admit(PWR_CMD_FOLLOW_SET, a->on, 0, a->arrival_us, epoch);
        break;
    case PWR_TOUCH_ACT_CD_START:
        admitted = touch_admit(PWR_CMD_TOUCH_CD_START, false, 0, a->arrival_us, epoch);
        break;
    case PWR_TOUCH_ACT_CD_PAUSE:
        admitted = touch_admit(PWR_CMD_TOUCH_CD_PAUSE, false, 0, a->arrival_us, epoch);
        break;
    case PWR_TOUCH_ACT_CD_CANCEL:
        admitted = touch_admit(PWR_CMD_TOUCH_CD_CANCEL, false, 0, a->arrival_us, epoch);
        break;
    case PWR_TOUCH_ACT_DURATION:
        admitted = touch_admit(PWR_CMD_DURATION_SET, false, a->seconds, a->arrival_us, epoch);
        break;
    case PWR_TOUCH_ACT_ENERGY_RESET:
        admitted = touch_admit(PWR_CMD_ENERGY_RESET, false, 0, a->arrival_us, epoch);
        break;
    case PWR_TOUCH_ACT_CREDENTIALS:
        if (pwr_touch_action_expired(a, esp_timer_get_time())) {
            /* The same 400 ms admission window as every other Touch mutation: a late record saves nothing. */
            pd_log_event(PD_LOG_INFO, "Touch Wi-Fi credentials ignored: the message expired");
            memset(&a->cred, 0, sizeof(a->cred));
        } else {
            touch_credentials(&a->cred);
        }
        break;
    case PWR_TOUCH_ACT_NONE:
    default:
        break;
    }
    fx->has_action = false;
    return admitted;
}

/** Refreshes the snapshot and the station address that the status reply uses. The latest safety pass has run. Owner task only. */
static void touch_status_refresh(int64_t now)
{
    static char ip[PD_LEN_IP]; /* Station IP text of the reply (owner task only). */

    pwr_snapshot_build(&s_l, &s_p, &s_ps, &s_m.energy, &s_m.view, now, &s_tsnap);
    pd_net_status(&s_tnet);
    snprintf(ip, sizeof(ip), "%s", s_tnet.sta_connected && s_tnet.sta_ip[0] != '\0' ? s_tnet.sta_ip : "0.0.0.0");
    pwr_touch_status_source(&s_tsnap, &s_l.settings, ip);
}

/** Starts the adapter once after NETWORK_READY, runs the due link timers, and handles a bounded number of messages. */
static void touch_service(void)
{
    int64_t now = esp_timer_get_time(); /* Time of the service. */
    int budget = TOUCH_RX_BUDGET;       /* Messages left for this iteration. */
    esp_err_t err;                      /* Result of the adapter start. */

    if (!s_touch_tried && atomic_load(&s_net_ready)) {
        s_touch_tried = true;
        memset(&s_tfx, 0, sizeof(s_tfx));
        err = pwr_touch_start(s_l.settings.link_priority == PWR_LINK_TOUCH);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Touch link did not start: %s; relay and protection are unaffected", esp_err_to_name(err));
            pd_log_event(PD_LOG_WARN, "Touch link did not start");
        }
        s_publish = true;
    }
    memset(&s_tfx, 0, sizeof(s_tfx));
    pwr_touch_step(now, &s_tfx); /* Also runs the HTTP presence timer when the ESP-NOW adapter did not start. */
    (void)touch_apply(&s_tfx, now, s_hub_epoch);
    if (pwr_touch_running()) {
        while (budget-- > 0 && s_rxq != NULL && xQueueReceive(s_rxq, &s_item, 0) == pdTRUE) {
            now = esp_timer_get_time();
            touch_status_refresh(now);
            memset(&s_tfx, 0, sizeof(s_tfx));
            pwr_touch_handle_rx(&s_item.rx, now, &s_tfx);
            if (touch_apply(&s_tfx, now, s_item.epoch)) {
                drain_queue(); /* The next poll must report the state this command made. */
            }
        }
    }
    budget = TOUCH_RX_BUDGET;
    while (budget-- > 0 && s_httpq != NULL && xQueueReceive(s_httpq, &s_hitem, 0) == pdTRUE) {
        /* An HTTP frame takes the same action path as an ESP-NOW frame. It is an HTTP contact, not link presence, and
         * it sends nothing. */
        now = esp_timer_get_time();
        memset(&s_tfx, 0, sizeof(s_tfx));
        pwr_touch_handle_http_frame(s_hitem.data, s_hitem.len, s_hitem.arrival_us, now, &s_tfx);
        if (touch_apply(&s_tfx, now, s_hitem.epoch)) {
            drain_queue(); /* The next GET /get_power must report the state this command made. */
        }
    }
    if (atomic_exchange(&s_http_seen, false)) {
        /* One HTTP contact (GET /get_power or a valid POST /cmd frame), taken from a flag rather than the command queue, so a
         * full queue cannot hide it. */
        now = esp_timer_get_time();
        memset(&s_tfx, 0, sizeof(s_tfx));
        pwr_touch_handle_http_contact(now, now, &s_tfx);
        (void)touch_apply(&s_tfx, now, s_hub_epoch);
    }
    if (atomic_load(&s_rx_dropped) != s_rx_dropped_logged && esp_timer_get_time() - s_rx_drop_log_us >= 5000000LL) {
        s_rx_dropped_logged = atomic_load(&s_rx_dropped);
        s_rx_drop_log_us = esp_timer_get_time();
        ESP_LOGW(TAG, "Touch receive messages dropped so far: %u", s_rx_dropped_logged);
        pd_log_event(PD_LOG_WARN, "Touch messages were dropped: the receive queue was full or unavailable");
    }
}

/** Executes a bind start after the logic admitted it. Returns the command result. Owner task only. */
static pwr_result_t touch_exec_bind(void)
{
    pwr_touch_cmd_result_t r = pwr_touch_bind_start(esp_timer_get_time(), &s_tfx); /* Adapter result. */

    (void)touch_apply(&s_tfx, esp_timer_get_time(), s_hub_epoch);
    s_publish = true;
    if (r != PWR_TOUCH_CMD_OK) {
        return pwr_result_make(503, PWR_REASON_TOUCH_UNAVAILABLE);
    }
    pd_log_event(PD_LOG_INFO, "Touch bind window open");
    return pwr_result_make(200, PWR_REASON_OK);
}

/** Executes an unbind after the logic admitted it. Returns the command result. Owner task only. */
static pwr_result_t touch_exec_unbind(void)
{
    pwr_touch_cmd_result_t r = pwr_touch_unbind(esp_timer_get_time(), &s_tfx); /* Adapter result. */

    (void)touch_apply(&s_tfx, esp_timer_get_time(), s_hub_epoch);
    s_publish = true;
    if (r == PWR_TOUCH_CMD_UNAVAILABLE) {
        return pwr_result_make(503, PWR_REASON_TOUCH_UNAVAILABLE);
    }
    if (r == PWR_TOUCH_CMD_ERASE_PENDING) {
        pd_log_event(PD_LOG_WARN, "Touch unbound, removing the stored record is pending");
        return pwr_result_make(503, PWR_REASON_TOUCH_ERASE_PENDING);
    }
    pd_log_event(PD_LOG_INFO, "Touch unbound");
    return pwr_result_make(200, PWR_REASON_OK);
}

/** Executes one command taken from the queue and completes its slot. Owner task only. */
static void exec_command(const pwr_command_t *cmd)
{
    int64_t now = esp_timer_get_time(); /* Time of the start. */
    pwr_effects_t fx;                   /* Effects of the command. */
    pwr_result_t res;                   /* Result of the command. */

    s_settings_save_ok = true;
    s_energy_reset_ok = true;
    s_cmd_kind = cmd->kind;
    emergency_import(); /* A requested emergency goes before this command. */
    res = pwr_logic_command(&s_l, cmd, now, &fx);
    apply_fx(&fx, now);
    emergency_ack();
    if (res.status == 200 && cmd->kind == PWR_CMD_TOUCH_BIND_START) {
        res = touch_exec_bind();
    } else if (res.status == 200 && cmd->kind == PWR_CMD_TOUCH_UNBIND) {
        res = touch_exec_unbind();
    }
    if (res.status == 200 && fx.persist_relay) {
        flush_persist(); /* An off change commits before the result returns. */
        if (!fx.relay_on && !pwr_persist_relay_ok(&s_ps)) {
            res = pwr_result_make(503, PWR_REASON_PERSIST_FAILED);
        }
    }
    if (res.status == 200 && fx.energy_reset && !s_energy_reset_ok) {
        res = pwr_result_make(503, PWR_REASON_PERSIST_FAILED);
    }
    if (res.status == 200 && fx.settings_apply && !s_settings_save_ok) {
        res = pwr_result_make(503, PWR_REASON_PERSIST_FAILED);
    }
    if (cmd->source == PWR_SRC_TOUCH && res.status != 200 && res.status != 202) {
        /* key: the refused command and its reason. The Touch repeats a countdown start several times per second, so a
         * repeated refusal logs once. */
        int key = (int)cmd->kind * 256 + (int)res.reason;
        if (key != s_touch_ignored_last) {
            s_touch_ignored_last = key;
            pd_log_event(PD_LOG_INFO, "Touch command ignored: %s", pwr_result_text(res)); /* Includes a start without auto-off. */
        }
    } else if (cmd->source == PWR_SRC_TOUCH && fx.publish) {
        /* Only a Touch command that changed the state logs, and it lets the next refusal log again. A repeated start of a
         * running countdown changes nothing and logs nothing. */
        s_touch_ignored_last = -1;
        if (cmd->kind == PWR_CMD_TOUCH_CD_START || cmd->kind == PWR_CMD_TOUCH_CD_PAUSE || cmd->kind == PWR_CMD_TOUCH_CD_CANCEL) {
            pd_log_event(PD_LOG_INFO, "Touch countdown %s", cmd->kind == PWR_CMD_TOUCH_CD_START   ? "start or resume"
                                                             : cmd->kind == PWR_CMD_TOUCH_CD_PAUSE ? "pause" : "cancel");
        }
    }
    xSemaphoreTake(s_hub_lock, portMAX_DELAY);
    pwr_hub_finish(&s_hub, cmd, res);
    xSemaphoreGive(s_hub_lock);
    safety_pass(NULL);
}

/** Drains the queue. Expired commands complete with 503 inside pwr_hub_next. Owner task only. */
static void drain_queue(void)
{
    pwr_command_t cmd; /* Command taken from the queue. */
    bool have;         /* True when the queue held a command. */

    for (;;) {
        xSemaphoreTake(s_hub_lock, portMAX_DELAY);
        have = pwr_hub_next(&s_hub, esp_timer_get_time(), &cmd);
        xSemaphoreGive(s_hub_lock);
        if (!have) {
            return;
        }
        exec_command(&cmd);
    }
}

/** Follows an OTA gate request: pauses or resumes the countdown, checkpoints the records, and acknowledges. Owner task only. */
static void reconcile_ota(void)
{
    bool want;                          /* Wanted state. */
    int64_t now = esp_timer_get_time(); /* Time of the change. */

    if (!s_ota_req) {
        return;
    }
    s_ota_req = false;
    want = s_ota_want;
    if (want && !s_l.ota) {
        /* The caller waited until every settings token drained, so every admitted change is committed. Apply them now,
         * independent of the dirty notification, so no output change lands after the upload starts. */
        reconcile_settings(true);
        pwr_logic_pause(&s_l, PWR_PAUSE_OTA, true, now);
        pwr_persist_ota_begin(&s_ps, s_l.relay, now);
        flush_persist(); /* Relay and energy checkpoints. A failure is logged inside and does not stop the upload. */
        log_heap("ota_checkpoint");
    } else if (!want && s_l.ota) {
        pwr_logic_pause(&s_l, PWR_PAUSE_OTA, false, now);
    }
    s_publish = true;
    xSemaphoreGive(s_ack);
}

static __attribute__((noinline)) void reconcile_settings(bool force)
{
    pd_settings_t stored;   /* Current settings. */
    pwr_effects_t fx;       /* Effects of the new settings. */
    int64_t now;            /* Time of the change. */
    pwr_link_priority_t priority; /* Link priority before the change. */
    bool dirty = atomic_exchange(&s_settings_dirty, false); /* A settings change was announced. */

    if (!dirty && !force) {
        return;
    }
    pd_settings_get(&stored);
    if (pwr_settings_diff(&s_l.settings, &stored.pwr) == 0) {
        return;
    }
    now = esp_timer_get_time();
    priority = s_l.settings.link_priority;
    pwr_logic_apply_settings(&s_l, &stored.pwr, now, &fx);
    apply_fx(&fx, now);
    pwr_protect_reconfigure(&s_p, &stored.pwr.protect, now);
    s_publish = true;
    if (pwr_touch_running() && stored.pwr.link_priority != priority) {
        memset(&s_tfx, 0, sizeof(s_tfx));
        pwr_touch_preference(stored.pwr.link_priority == PWR_LINK_TOUCH, now, &s_tfx);
        (void)touch_apply(&s_tfx, now, s_hub_epoch);
    }
}

/** Builds and publishes the snapshot, touches the state when something visible changed, and logs failure transitions. */
static void publish_snapshot(bool force)
{
    pwr_snapshot_t next;                /* New snapshot. */
    pwr_snapshot_t prev;                /* Previous snapshot. */
    int64_t now = esp_timer_get_time(); /* Capture time. */
    bool changed;                       /* True when a visible field changed. */

    pwr_snapshot_build(&s_l, &s_p, &s_ps, &s_m.energy, &s_m.view, now, &next);
    pwr_touch_snapshot(&next.touch, now);
    xSemaphoreTake(s_snap_lock, portMAX_DELAY);
    prev = s_snap;
    s_snap = next;
    xSemaphoreGive(s_snap_lock);
    changed = force || s_publish || prev.relay != next.relay || prev.usb1 != next.usb1 ||
              prev.meter_valid != next.meter_valid || prev.alerts != next.alerts || prev.lockout != next.lockout ||
              prev.persist_ok != next.persist_ok || prev.relay_persist_ok != next.relay_persist_ok ||
              prev.countdown != next.countdown || prev.countdown_left_s != next.countdown_left_s ||
              prev.ota != next.ota || prev.energy_kwh_valid != next.energy_kwh_valid ||
              prev.voltage_ok != next.voltage_ok || prev.current_ok != next.current_ok ||
              prev.power_ok != next.power_ok || prev.frequency_ok != next.frequency_ok ||
              prev.touch.state != next.touch.state || prev.touch.have_peer != next.touch.have_peer ||
              memcmp(prev.touch.peer, next.touch.peer, sizeof(prev.touch.peer)) != 0 ||
              prev.touch.have_rx != next.touch.have_rx || prev.touch.channel != next.touch.channel ||
              prev.touch.wifi_channel != next.touch.wifi_channel ||
              prev.touch.channel_conflict != next.touch.channel_conflict ||
              prev.touch.persist_ok != next.touch.persist_ok || prev.touch.error != next.touch.error;
    if (changed) {
        s_publish = false;
        pd_state_touch();
    }
    if (!next.relay_persist_ok && !s_logged_relay_fail) {
        pd_log_event(PD_LOG_WARN, "Relay off not saved, a restart would restore on until a retry succeeds");
    }
    if (next.relay_persist_ok && s_logged_relay_fail) {
        pd_log_event(PD_LOG_INFO, "Relay record saved");
    }
    s_logged_relay_fail = !next.relay_persist_ok;
    if (!next.persist_ok && !s_logged_trip_fail) {
        pd_log_event(PD_LOG_ERROR, "Protection lockout record not saved, retrying");
    }
    s_logged_trip_fail = !next.persist_ok;
}

/**
 * Appends this iteration's history entry. It copies the published ring into owner scratch, records outside the lock,
 * then publishes the result, so the HTTP task never reads a half-written ring. Owner task only.
 */
static void record_history(int64_t now_us, bool power_ok, double power_w)
{
    xSemaphoreTake(s_snap_lock, portMAX_DELAY);
    s_hist_next = s_hist;
    xSemaphoreGive(s_snap_lock);
    pwr_history_record(&s_hist_next, now_us, power_ok, power_w);
    xSemaphoreTake(s_snap_lock, portMAX_DELAY);
    s_hist = s_hist_next;
    xSemaphoreGive(s_snap_lock);
}

/** One owner iteration. Order: OTA, settings, safety, Touch link, commands, one meter transaction, persistence, publish. */
static void iteration(void)
{
    pwr_sample_t sample;                /* Sample of a finished poll cycle. */
    int64_t now;                        /* Time of the iteration. */
    bool have_sample;                   /* True when the meter produced a sample. */

    reconcile_ota();
    reconcile_settings(false);
    safety_pass(NULL);
    touch_service(); /* Bounded: link timers and at most TOUCH_RX_BUDGET messages. */
    pwr_button_service(esp_timer_get_time()); /* One GPIO read and the action of a finished press. */
    drain_queue();

    have_sample = pwr_meter_step(&s_m, esp_timer_get_time(), &sample);
    pwr_persist_energy_update(&s_ps, s_m.energy.total_mwh);
    if (have_sample) {
        safety_pass(&sample); /* Protection uses only a newly completed valid sample. */
        s_publish = true;
    } else {
        safety_pass(NULL);
    }
    flush_persist();

    now = esp_timer_get_time();
    publish_snapshot(false);
    record_history(now, s_snap.power_ok, s_snap.power_w);
    pwr_indicator_update(&s_snap, now); /* The owner is the only writer of s_snap, so it reads it without the lock. */
    if (now >= s_next_heap_log_us) {
        s_next_heap_log_us = now + HEAP_LOG_PERIOD_US;
        log_heap(s_l.ota ? "ota" : "run");
    }
}

/* ------------------------------------------------------------------------------------------
 * Task
 * ---------------------------------------------------------------------------------------- */

/** Reads the records, starts the logic, and applies the boot policy. Owner task only. */
static void owner_boot(void)
{
    pwr_boot_records_t records;   /* Records read at boot. */
    pd_settings_t stored;         /* Settings at boot. */
    int64_t now = esp_timer_get_time(); /* Boot time. */
    esp_err_t err;                /* Result of the meter driver start. */

    read_records(&records);
    pd_settings_get(&stored);
    pwr_logic_init(&s_l, &stored.pwr, &records, now);
    pwr_persist_init(&s_ps, &records, now);
    pwr_protect_init(&s_p, &stored.pwr.protect, now);
    pwr_history_init(&s_hist_next, now);
    xSemaphoreTake(s_snap_lock, portMAX_DELAY);
    s_hist = s_hist_next;
    xSemaphoreGive(s_snap_lock);
    xSemaphoreTake(s_hub_lock, portMAX_DELAY);
    pwr_hub_init(&s_hub);
    s_hub_epoch = s_l.admission_epoch;
    atomic_store(&s_epoch_pub, s_hub_epoch);
    pwr_hub_set_trip_generation(&s_hub, s_hub_epoch);
    xSemaphoreGive(s_hub_lock);
    err = pwr_meter_open(&s_m);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "meter UART start failed: %s; the meter stays invalid", esp_err_to_name(err));
    }
    s_m.energy.total_mwh = s_ps.energy_ram_mwh;
    apply_fx(&s_l.boot_effects, now); /* Boot policy: restoring the old state writes no record. */
    if (s_l.lockout) {
        pd_log_event(PD_LOG_WARN, "Protection lockout is active: the relay stays off until it is switched on explicitly");
    }
    s_next_heap_log_us = now + HEAP_LOG_PERIOD_US;
    publish_snapshot(true);
    pwr_button_start();
    pwr_indicator_start(); /* After the first snapshot, so that the first frame shows the boot state (a lockout shows red). */
    pwr_indicator_update(&s_snap, esp_timer_get_time());
    ESP_LOGI(TAG, "owner started: relay %s, lockout %s", s_gpio_relay ? "on" : "off", s_l.lockout ? "yes" : "no");
    s_ready = true;
    xSemaphoreGive(s_ack);
}

/** Returns the longest time the owner may sleep: the meter or idle period, shortened by a queued Touch message or a Touch timer. */
static uint32_t owner_wait_ms(void)
{
    uint32_t ms = pwr_meter_busy(&s_m) ? WAIT_POLL_MS : IDLE_WAKE_MS; /* Sleep without a Touch timer. */
    int64_t now = esp_timer_get_time();                               /* Current time. */
    int64_t due = pwr_touch_deadline(now);                            /* Earliest Touch timer. */
    int64_t left;                                                     /* Milliseconds until the Touch timer. */

    if (pwr_button_busy() && ms > BUTTON_WAIT_MS) {
        ms = BUTTON_WAIT_MS; /* A press is in progress: sample often enough for the 50 ms debounce. */
    }

    if (s_httpq != NULL && uxQueueMessagesWaiting(s_httpq) > 0) {
        return 1; /* An HTTP frame waits beyond this iteration's budget. */
    }
    if (atomic_load(&s_http_seen)) {
        return 1; /* A GET /get_power contact waits for the owner. */
    }
    if (s_rxq != NULL && uxQueueMessagesWaiting(s_rxq) > 0) {
        return 1; /* A message waits beyond this iteration's budget. */
    }
    if (due != INT64_MAX) {
        left = (due - now + 999) / 1000;
        if (left < TOUCH_MIN_WAIT_MS) {
            left = TOUCH_MIN_WAIT_MS;
        }
        if (left < (int64_t)ms) {
            ms = (uint32_t)left;
        }
    }
    return ms;
}

/** Owner task body. The task watchdog watches this task, so a stalled owner restarts the chip. */
static void owner_task(void *arg)
{
    esp_err_t wdt_err = esp_task_wdt_add(NULL); /* Result of the watchdog subscription of this task. */

    (void)arg;
    if (wdt_err != ESP_OK) {
        ESP_LOGE(TAG, "owner watchdog subscription failed: %s; a stalled owner is not detected", esp_err_to_name(wdt_err));
    }
    owner_boot();
    for (;;) {
        /* One reset per iteration: the wait is at most IDLE_WAKE_MS, and the body must stay below the 5 s limit. */
        (void)esp_task_wdt_reset();
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(owner_wait_ms()));
        iteration();
    }
}

esp_err_t pwr_control_start(void)
{
    if (s_task != NULL) {
        return ESP_OK;
    }
    s_hub_lock = xSemaphoreCreateMutex();
    s_snap_lock = xSemaphoreCreateMutex();
    s_gate_lock = xSemaphoreCreateMutex();
    s_ack = xSemaphoreCreateBinary();
    if (s_hub_lock == NULL || s_snap_lock == NULL || s_gate_lock == NULL || s_ack == NULL) {
        ESP_LOGE(TAG, "cannot create the owner locks, outputs stay off");
        return ESP_ERR_NO_MEM;
    }
    memset(&s_snap, 0, sizeof(s_snap));
    s_httpq = xQueueCreate(TOUCH_HTTPQ_DEPTH, sizeof(http_item_t));
    if (s_httpq == NULL) {
        ESP_LOGW(TAG, "cannot create the HTTP command queue, POST /cmd answers pwr_failed");
    }
    if (xTaskCreate(owner_task, "pwr_ctl", OWNER_STACK, NULL, OWNER_PRIORITY, &s_task) != pdPASS) {
        s_task = NULL;
        ESP_LOGE(TAG, "cannot create the owner task, outputs stay off");
        return ESP_ERR_NO_MEM;
    }
    if (xSemaphoreTake(s_ack, pdMS_TO_TICKS(BOOT_WAIT_MS)) != pdTRUE || !s_ready) {
        ESP_LOGE(TAG, "owner did not acknowledge its start, commands answer 503");
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

bool pwr_control_ready(void)
{
    return s_ready;
}

void pwr_control_snapshot(pwr_snapshot_t *out)
{
    if (s_snap_lock == NULL) {
        memset(out, 0, sizeof(*out));
        return;
    }
    xSemaphoreTake(s_snap_lock, portMAX_DELAY);
    *out = s_snap;
    xSemaphoreGive(s_snap_lock);
}

size_t pwr_control_history(uint16_t *out, size_t max)
{
    if (out == NULL || max == 0 || s_snap_lock == NULL) {
        return 0;
    }
    xSemaphoreTake(s_snap_lock, portMAX_DELAY);
    s_hist_copy = s_hist;
    xSemaphoreGive(s_snap_lock);
    return pwr_history_copy(&s_hist_copy, out, max);
}

/* ------------------------------------------------------------------------------------------
 * Producer side
 * ---------------------------------------------------------------------------------------- */

void pwr_control_wake_from_isr(void)
{
    BaseType_t woken = pdFALSE; /* True when a higher priority task became ready. */

    if (s_task != NULL) {
        vTaskNotifyGiveFromISR(s_task, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

/** Wakes the owner. */
static void wake_owner(void)
{
    if (s_task != NULL) {
        xTaskNotifyGive(s_task);
    }
}

/** Admits one command. With wait set, reserves a slot and waits at most 500 ms for the result. */
static pwr_result_t submit(pwr_cmd_kind_t kind, pwr_cmd_source_t source, bool on, uint32_t seconds, bool wait)
{
    pwr_result_t res = pwr_result_make(200, PWR_REASON_OK); /* Result. */
    pwr_result_t rejected;                                  /* Refusal of the hub. */
    uint16_t slot = PWR_SLOT_NONE;                          /* Completion slot. */
    uint32_t generation = 0;                                /* Slot generation. */
    int64_t queued_at = esp_timer_get_time();               /* Admission time. */
    bool ok;                                                /* True when the hub admitted the command. */
    pwr_wait_t w;                                           /* Wait outcome. */

    if (!s_ready) {
        return pwr_result_make(503, PWR_REASON_NOT_READY);
    }
    if (s_ota_gate && kind != PWR_CMD_PROFILE_RESET) {
        return pwr_result_make(409, PWR_REASON_OTA); /* The OTA start closed admission atomically. */
    }
    xSemaphoreTake(s_hub_lock, portMAX_DELAY);
    if (wait && !pwr_hub_reserve(&s_hub, &slot, &generation)) {
        xSemaphoreGive(s_hub_lock);
        return pwr_result_make(503, PWR_REASON_BUSY);
    }
    ok = pwr_hub_submit(&s_hub, kind, source, on, seconds, queued_at, slot, generation, &rejected);
    xSemaphoreGive(s_hub_lock);
    if (!ok) {
        return rejected;
    }
    wake_owner();
    if (!wait) {
        return pwr_result_make(202, PWR_REASON_PENDING);
    }
    for (;;) {
        xSemaphoreTake(s_hub_lock, portMAX_DELAY);
        w = pwr_hub_wait(&s_hub, slot, generation, queued_at, esp_timer_get_time(), &res);
        xSemaphoreGive(s_hub_lock);
        if (w != PWR_WAIT_PENDING) {
            return res;
        }
        vTaskDelay(pdMS_TO_TICKS(WAIT_POLL_MS));
    }
}

pwr_result_t pwr_control_command(pwr_cmd_kind_t kind, pwr_cmd_source_t source, bool on, uint32_t seconds)
{
    return submit(kind, source, on, seconds, true);
}

pwr_result_t pwr_control_command_async(pwr_cmd_kind_t kind, pwr_cmd_source_t source, bool on, uint32_t seconds)
{
    return submit(kind, source, on, seconds, false);
}

pwr_result_t pwr_control_emergency(pwr_cmd_source_t source)
{
    int64_t start = esp_timer_get_time();        /* Start of the wait. */
    unsigned before = atomic_load(&s_emerg_done); /* Applied emergencies before this request. */

    if (!s_ready) {
        return pwr_result_make(503, PWR_REASON_NOT_READY);
    }
    pd_log_event(PD_LOG_WARN, "Emergency off requested from %s", source_name(source));
    atomic_store(&s_emergency, true); /* An atomic flag: independent of the queue, the deadline, follow, and OTA. */
    wake_owner();
    for (;;) {
        if (atomic_load(&s_emerg_done) != before) {
            return pwr_result_make(200, PWR_REASON_OK); /* The owner applied an emergency after this request began. */
        }
        if (esp_timer_get_time() - start >= PWR_CMD_WAIT_US) {
            return pwr_result_make(202, PWR_REASON_PENDING);
        }
        vTaskDelay(pdMS_TO_TICKS(WAIT_POLL_MS));
    }
}

esp_err_t pwr_control_touch_rx_open(void)
{
    if (s_rxq == NULL) {
        s_rxq = xQueueCreate(TOUCH_RXQ_DEPTH, sizeof(touch_item_t));
    }
    return s_rxq != NULL ? ESP_OK : ESP_ERR_NO_MEM;
}

void pwr_control_touch_rx_drop(void)
{
    atomic_fetch_add(&s_rx_dropped, 1u);
}

esp_err_t pwr_control_touch_rx(const pwr_touch_rx_t *rx)
{
    if (s_rxq == NULL || rx == NULL) {
        atomic_fetch_add(&s_rx_dropped, 1u);
        return ESP_ERR_INVALID_STATE;
    }
    s_cb_item.rx = *rx;
    s_cb_item.epoch = atomic_load(&s_epoch_pub);
    if (xQueueSend(s_rxq, &s_cb_item, 0) != pdTRUE) {
        atomic_fetch_add(&s_rx_dropped, 1u); /* The new message is dropped: the queue keeps the older ones. */
        return ESP_ERR_NO_MEM;
    }
    wake_owner();
    return ESP_OK;
}

bool pwr_control_touch_http_frame(const uint8_t *frame, size_t len)
{
    http_item_t item; /* Queue item. */

    if (frame == NULL || len == 0 || len > PWR_TOUCH_HTTP_MAX_FRAME || s_httpq == NULL ||
        !pwr_touch_decode_frame(frame, len, NULL)) {
        return false;
    }
    pwr_control_touch_http_seen(); /* A valid frame is a contact even when the queue is full and the command is not delivered. */
    memcpy(item.data, frame, len);
    item.len = (uint8_t)len;
    item.arrival_us = esp_timer_get_time();
    item.epoch = atomic_load(&s_epoch_pub);
    if (xQueueSend(s_httpq, &item, 0) != pdTRUE) {
        return false; /* Full: the frame is not delivered and the sender may retry. */
    }
    wake_owner();
    return true;
}

void pwr_control_touch_http_seen(void)
{
    atomic_store(&s_http_seen, true); /* A flag, not a queue item: GET /get_power never competes with POST /cmd. */
    wake_owner();
}

void pwr_control_touch_network_ready(void)
{
    atomic_store(&s_net_ready, true);
    wake_owner();
}

void pwr_control_settings_changed(void)
{
    atomic_store(&s_settings_dirty, true);
    wake_owner();
}

void pwr_control_ota(bool active)
{
    int64_t start; /* Start of the token wait. */

    if (s_task == NULL || !s_ready) {
        /* Safe mode or a failed start: no owner exists. Only the flag changes, and nothing is paused. */
        s_ota_gate = active;
        return;
    }
    if (active) {
        xSemaphoreTake(s_gate_lock, portMAX_DELAY);
        s_ota_gate = true; /* Closes admission of output commands and settings atomically. */
        xSemaphoreGive(s_gate_lock);
        log_heap("ota_gate_enter");
        start = esp_timer_get_time();
        for (;;) {
            int tokens; /* Tokens in use. */

            xSemaphoreTake(s_gate_lock, portMAX_DELAY);
            tokens = s_tokens;
            xSemaphoreGive(s_gate_lock);
            if (tokens == 0 || esp_timer_get_time() - start >= OTA_TOKEN_WAIT_MS * 1000LL) {
                if (tokens != 0) {
                    ESP_LOGW(TAG, "a settings write still holds a token; the update continues");
                }
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(WAIT_POLL_MS));
        }
    }
    (void)xSemaphoreTake(s_ack, 0);
    s_ota_want = active;
    s_ota_req = true;
    wake_owner();
    if (xSemaphoreTake(s_ack, pdMS_TO_TICKS(OTA_ACK_WAIT_MS)) != pdTRUE) {
        ESP_LOGW(TAG, "owner did not acknowledge the OTA gate change in time; the update continues");
    }
    if (!active) {
        xSemaphoreTake(s_gate_lock, portMAX_DELAY);
        s_ota_gate = false;
        xSemaphoreGive(s_gate_lock);
        log_heap("ota_gate_exit");
    }
}

/* ------------------------------------------------------------------------------------------
 * Settings admission (called by the settings store)
 * ---------------------------------------------------------------------------------------- */

esp_err_t pd_ext_settings_admit(const pd_settings_t *cur, const pd_settings_t *cand, char *err, size_t err_len)
{
    bool owner;              /* True when the owner task itself writes. */
    bool ok;                 /* True when the candidate is admitted. */

    if (s_gate_lock == NULL) {
        return ESP_OK; /* Safe mode: no owner and no output logic runs. */
    }
    owner = xTaskGetCurrentTaskHandle() == s_task; /* The owner is exempt: its OTA handshake orders its own writes. */
    xSemaphoreTake(s_gate_lock, portMAX_DELAY);
    ok = owner || pwr_settings_ota_admit(&cur->pwr, &cand->pwr, s_ota_gate, err, err_len);
    if (ok && !owner) {
        s_tokens++;
    }
    xSemaphoreGive(s_gate_lock);
    return ok ? ESP_OK : ESP_ERR_NOT_ALLOWED;
}

void pd_ext_settings_release(void)
{
    if (s_gate_lock == NULL || xTaskGetCurrentTaskHandle() == s_task) {
        return;
    }
    xSemaphoreTake(s_gate_lock, portMAX_DELAY);
    if (s_tokens > 0) {
        s_tokens--;
    }
    xSemaphoreGive(s_gate_lock);
}
