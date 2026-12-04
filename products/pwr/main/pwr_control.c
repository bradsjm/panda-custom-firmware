/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * PWR owner task. See pwr_control.h.
 *
 * Threading: the owner task is the only writer of GPIO7 and GPIO18 after app_main and the only user of the pure logic,
 * protection, persistence, and meter state (s_l, s_p, s_ps, s_m). Other tasks use three small locks, none of which is
 * held while waiting for another task or for another module: s_snap_lock (the published snapshot), s_gate_lock (the
 * OTA settings admission and its permission tokens), and s_ingress_lock (the one ordered event ring and its
 * applied-result tickets). s_wait_bits is a plain wake signal: the owner sets a ring-space bit when it frees a slot, a
 * ticket bit when it completes an applied result, and a token bit when the last settings token returns, so a producer
 * waits on an event instead of polling. Every producer reaches the owner through that one ring; the owner applies
 * events in arrival order and an emergency off before the next event.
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
#include "freertos/event_groups.h"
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
/** Bounded transport wait of an HTTP or HA caller in milliseconds. The queued event is not dropped. */
#define PWR_TRANSPORT_WAIT_MS 5000
/** Longest wait for settings permission tokens to drain at the OTA start in milliseconds. */
#define OTA_TOKEN_WAIT_MS 2000
/** Owner wake period while a meter transaction runs, in milliseconds. */
#define WAIT_POLL_MS 10
/** Period of the heap and stack log in microseconds. */
#define HEAP_LOG_PERIOD_US 5000000
/** Owner idle wake period in milliseconds. */
#define IDLE_WAKE_MS 100
/** Longest owner sleep while a button press is in progress, in milliseconds. */
#define BUTTON_WAIT_MS 20
/** Largest number of persistence plans one flush runs. */
#define FLUSH_GUARD 6
/** NVS key of the stock-config runtime checkpoint (blob of PWR_RUNTIME_BLOB_LEN bytes). */
#define KEY_RUNTIME "pwr_runtime"
/** NVS key of the Touch peer record (version 2, PWR_TOUCH_RECORD_LEN bytes). */
#define KEY_PEER "touch_peer"
/** Shortest wait before a Touch timer wake in milliseconds, so a timer that stays due cannot spin the owner. */
#define TOUCH_MIN_WAIT_MS 2

/** Wait bits 0..15 carry one applied-result ticket each: the owner applied event number n. */
#define WAIT_BIT_EMERGENCY (1u << 16) /**< An emergency off was applied. */
#define WAIT_BIT_SPACE (1u << 17)     /**< A ring slot or an applied-result ticket became free. */
#define WAIT_BIT_TOKENS (1u << 18)    /**< The last settings permission token returned. */

_Static_assert(PWR_TICKET_COUNT <= 16, "one wait bit carries each applied-result ticket");

/** Lock of the published snapshot. */
static SemaphoreHandle_t s_snap_lock;
/** Lock of the OTA settings admission and the permission token count. */
static SemaphoreHandle_t s_gate_lock;
/** Binary semaphore the owner gives after the startup. */
static SemaphoreHandle_t s_ack;
/** Owner task handle. NULL before the start and in safe mode. */
static TaskHandle_t s_task;
/** True while the owner accepts commands. */
static volatile bool s_ready;
/** Newest published snapshot. Guarded by s_snap_lock. */
static pwr_snapshot_t s_snap;
/** Projection scratch of the Touch status builder (owner task only). */
static pwr_snapshot_t s_proj;
/** Scratch of the link-preference action that a settings refresh may produce (owner task only). It is separate from
 * s_tfx, because a refresh can run inside the application of a Touch action that still uses s_tfx. */
static pwr_touch_owner_fx_t s_pref_fx;
/** Published power history ring, oldest entry first. Guarded by s_snap_lock. */
static pwr_history_t s_hist;
/** Owner scratch of the history ring, so the record call runs outside s_snap_lock (owner task only). */
static pwr_history_t s_hist_next;
/** Copy of the history ring for one pwr_control_history() call (HTTP server task only). */
static pwr_history_t s_hist_copy;
/** True when a duration reload arrived during an OTA upload; the owner applies it when the upload ends (owner task only). */
static bool s_duration_deferred;
/** OTA settings admission: set at the request and kept equal to l->ota by the owner. Guarded by s_gate_lock. */
static bool s_ota_hold;
/** Number of settings permission tokens in use. Guarded by s_gate_lock. */
static int s_tokens;
/** Command kind and reason of the last logged ignored Touch command, so that a repeated refusal logs once. */
static int s_touch_ignored_last = -1;


/** Pending stock-record network application and its one wait (owner task only). */
typedef struct {
    pwr_retry_t retry; /**< PWR_RETRY_DUE while the driver result is outstanding. */
    uint32_t generation; /**< Generation of the request. */
} pwr_record_apply_t;

/** Lock of the one ordered event ring and its applied-result tickets. */
static SemaphoreHandle_t s_ingress_lock;
/** Wake signal of producers: one ticket bit, the ring-space bit, the emergency bit, and the token bit. */
static EventGroupHandle_t s_wait_bits;
/** The one ordered event ring. Guarded by s_ingress_lock. */
static pwr_event_ring_t s_events;
/** Applied-result tickets. Guarded by s_ingress_lock. */
static pwr_ticket_pool_t s_tickets;
/** Scratch event of the receive callback (the ESP-NOW callbacks run in one task). Spares that task's stack. */
static pwr_event_t s_cb_item;
/** Scratch event of the HTTP server task: POST /cmd and GET /get_power. */
static pwr_event_t s_http_item;
/** Event popped by the owner (owner task only). */
static pwr_event_t s_item;
/** Receive view of the owner, rebuilt from one ingress item (owner task only). */
static pwr_touch_rx_t s_rx_view;
/** Newest complete stock-config checkpoint for the persistence scheduler (owner task only). */
static pwr_runtime_t s_rt_snapshot;
/** Pending record application (owner task only). */
static pwr_record_apply_t s_rec;
/** Failed stock setting write that the owner retries (owner task only). */
static pwr_retry_t s_sr;
/** Armed energy reset and its one completion wait (owner task only). The scheduler owns the write. */
static pwr_retry_t s_er;
/** True when the armed zero write belongs to a stock Touch reset, which already cleared RAM (owner task only). */
static bool s_er_ram_cleared;
/** Generation counter of record requests (owner task only). */
static uint32_t s_rec_gen;
/** Count of Touch messages dropped because the queue was full or absent. */
static atomic_uint s_rx_dropped;
/** Generation of the next emergency request. */
static atomic_uint s_emerg_next = 1;
/** Generation of the latest applied emergency. */
static atomic_uint s_emerg_applied;
/** Result of the latest applied emergency: false when the owner applied it while the logic was not ready. */
static atomic_bool s_emerg_ok;
/** Generation of the emergency event at the ring head, or 0 when none. Guarded by s_ingress_lock. */
static uint32_t s_emerg_pending;
/** Admission epoch published for the receive callback. */
static atomic_uint s_epoch_pub;
/** True after the network started (set at NETWORK_READY). */
static atomic_bool s_net_ready;
/** True after the owner tried to start the Touch adapter (owner task only). */
static bool s_touch_tried;
/** Owner effects scratch of the adapter calls (owner task only). */
static pwr_touch_owner_fx_t s_tfx;
/** Network status scratch for the status reply (owner task only). */
static pd_net_status_t s_tnet;
/** Touch network status scratch of the record completion (owner task only). */
static pd_net_touch_status_t s_record_net;
/** Station-IP projection state of the ESP-NOW status builder, NUL padded to 16 bytes (owner task only). */
static uint8_t s_ip_enow[16];
/** Station-IP projection state of the HTTP status builder, separate as in the stock's two builders (owner task only). */
static uint8_t s_ip_http[16];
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
    case PWR_REASON_BUSY:
        return "busy, nothing changed";
    case PWR_REASON_TIMEOUT:
        return "the command is queued but the reply wait ended; it still applies";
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
    case PWR_WRITE_SLOT:
        if (plan->slot == PWR_SLOT_RUNTIME) {
            pwr_runtime_encode(&s_rt_snapshot, blob); /* The runtime blob fits the lockout buffer. */
            err = nvs_set_blob(h, KEY_RUNTIME, blob, PWR_RUNTIME_BLOB_LEN);
        } else {
            const uint8_t *peer = pwr_touch_record_blob(); /* Pending record, or NULL when none waits. */

            err = peer != NULL ? nvs_set_blob(h, KEY_PEER, peer, PWR_TOUCH_RECORD_LEN) : ESP_ERR_INVALID_STATE;
        }
        break;
    case PWR_WRITE_SLOT_ERASE:
        err = nvs_erase_key(h, KEY_PEER);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
        }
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
    uint8_t runtime[PWR_RUNTIME_BLOB_LEN]; /* Runtime checkpoint buffer. */
    size_t len = 0;      /* Lockout record length. */
    size_t runtime_len = 0; /* Runtime checkpoint length. */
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
        r->runtime_state = PWR_REC_ERROR;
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

    err = nvs_get_blob(h, KEY_RUNTIME, NULL, &runtime_len);
    if (err == ESP_OK) {
        if (runtime_len != PWR_RUNTIME_BLOB_LEN ||
            nvs_get_blob(h, KEY_RUNTIME, runtime, &runtime_len) != ESP_OK) {
            r->runtime_state = PWR_REC_ERROR;
        } else {
            r->runtime_state = pwr_runtime_decode(runtime, runtime_len, &r->runtime);
        }
        if (r->runtime_state != PWR_REC_OK) {
            /* Malformed data stays in flash for diagnostics; the logic starts from the loaded duration. */
            ESP_LOGW(TAG, "runtime checkpoint unusable (state %d, %u bytes), using defaults", (int)r->runtime_state,
                     (unsigned)runtime_len);
        }
    } else if (err != ESP_ERR_NVS_NOT_FOUND) {
        r->runtime_state = PWR_REC_ERROR;
    }
    nvs_close(h);
}

/* ------------------------------------------------------------------------------------------
 * Effects
 * ---------------------------------------------------------------------------------------- */

/**
 * Drives the relay output (active low) and reads the pin back once. Returns false when the pin does not read back the
 * commanded level, so the caller can raise the output alert. A mismatch never forces the output off.
 */
static bool gpio_relay(bool on)
{
    int expected = on ? PWR_RELAY_LEVEL_ON : PWR_RELAY_LEVEL_OFF; /* Commanded active-low level. */
    esp_err_t err = gpio_set_level(PWR_PIN_RELAY, expected);       /* Driver result. */

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "relay output write failed: %s", esp_err_to_name(err));
        return false;
    }
    return gpio_get_level(PWR_PIN_RELAY) == expected;
}

/**
 * Drives the USB1 output (active high) and reads the pin back once. Returns false when the pin does not read back the
 * commanded level, so the caller can raise the output alert. A mismatch never forces the output off.
 */
static bool gpio_usb(bool on)
{
    int expected = on ? PWR_USB1_LEVEL_ON : PWR_USB1_LEVEL_OFF; /* Commanded active-high level. */
    esp_err_t err = gpio_set_level(PWR_PIN_USB1, expected);     /* Driver result. */

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "USB1 output write failed: %s", esp_err_to_name(err));
        return false;
    }
    return gpio_get_level(PWR_PIN_USB1) == expected;
}

/** One typed owner setting change: the field group and the value to copy. */
typedef struct {
    pwr_cmd_kind_t kind;        /**< Command whose field is saved. */
    const pwr_settings_t *want; /**< Settings read cache with the accepted value. */
} pwr_owner_setting_t;

/** Applies one owner setting to a settings candidate. Runs under the settings writer lock and accepts. */
static bool settings_mutate(pd_settings_t *cand, void *ctx, char *err, size_t err_len)
{
    const pwr_owner_setting_t *u = ctx; /* Requested change. */

    (void)err;
    (void)err_len;

    switch (u->kind) {
    case PWR_CMD_FOLLOW_SET:
        cand->pwr.usb1_follow = u->want->usb1_follow;
        break;
    case PWR_CMD_DURATION_SET:
        cand->pwr.countdown_s = u->want->countdown_s; /* The command admitted the full u32 range: no range check. */
        break;
    case PWR_CMD_AUTO_OFF_SET:
    default:
        cand->pwr.auto_off = u->want->auto_off;
        break;
    }
    return true;
}

/**
 * Saves the one setting that the running command changed: usb1_follow, auto_off, or the countdown duration. A typed
 * update of that field only keeps a concurrent API change of any other setting. With persist false the store takes the
 * change in RAM and marks the record dirty for a later flush. Returns true when the store accepted it, and with
 * persist true only when it also wrote it.
 */
static bool save_settings(const pwr_settings_t *want, pwr_cmd_kind_t kind, bool persist)
{
    pwr_owner_setting_t u = {kind, want}; /* Requested change. */
    uint32_t mask = 0;                    /* Changed groups. */
    esp_err_t err;                        /* Result of the store. */

    err = pd_settings_update(settings_mutate, &u, persist, &mask, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "settings not saved: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

/** Sets the OTA settings admission. The request closes it before the owner applies the event. */
static void ota_hold_set(bool hold)
{
    if (s_gate_lock == NULL) {
        return;
    }
    xSemaphoreTake(s_gate_lock, portMAX_DELAY);
    s_ota_hold = hold;
    xSemaphoreGive(s_gate_lock);
}

/** Copies the one settings store into the logic read cache. Owner task only. */
static void settings_refresh(void);
static void ota_hold_set(bool hold);

/** Captures a complete runtime snapshot and requests its write through the one scheduler. Owner task only. */
static void runtime_request(const pwr_logic_t *l)
{
    s_rt_snapshot.control = l->countdown.control;
    s_rt_snapshot.left_s = l->countdown.left_s;
    pwr_persist_slot_request(&s_ps, PWR_SLOT_RUNTIME, false, esp_timer_get_time());
}

/**
 * Retries a failed stock settings write. The in-memory store already holds the accepted value and marked the record
 * dirty, so the retry writes that value and no failed save can roll it back. Owner task only.
 */
static void settings_retry_flush(void)
{
    esp_err_t err; /* Result of the retry write. */
    bool was_failing; /* Failing latch before this attempt. */

    if (!pwr_retry_next(&s_sr, PWR_RETRY_EV_POLL, true, esp_timer_get_time())) {
        return;
    }
    was_failing = s_sr.failing;
    err = pd_settings_flush();
    if (err == ESP_OK) {
        (void)pwr_retry_next(&s_sr, PWR_RETRY_EV_DONE, true, esp_timer_get_time());
        pd_log_event(PD_LOG_INFO, "Stock settings saved");
        return;
    }
    (void)pwr_retry_next(&s_sr, PWR_RETRY_EV_DONE, false, esp_timer_get_time());
    if (!was_failing) {
        ESP_LOGW(TAG, "stock settings write failed: %s", esp_err_to_name(err));
        pd_log_event(PD_LOG_WARN, "Stock settings not saved, retrying");
    }
}

/** Applies the effects of one logic call: GPIO first, then persistence scheduling, then publish. Owner task only. */
static void apply_fx(const pwr_effects_t *fx, int64_t now)
{
    if (fx->relay_apply) {
        if (fx->relay_on != s_p.relay_on) {
            pwr_protect_relay_edge(&s_p, fx->relay_on, now);
        }
        if (!gpio_relay(fx->relay_on)) {
            ESP_LOGE(TAG, "relay read-back mismatch: commanded %s", fx->relay_on ? "on" : "off");
            pwr_protect_alert_latch(&s_p, PWR_ALERT_OUTPUT_MISMATCH, now); /* D2: alert only, never force off. */
        }
    }
    if (fx->usb1_apply) {
        if (!gpio_usb(fx->usb1_on)) {
            ESP_LOGE(TAG, "USB1 read-back mismatch: commanded %s", fx->usb1_on ? "on" : "off");
            pwr_protect_alert_latch(&s_p, PWR_ALERT_OUTPUT_MISMATCH, now); /* D2: alert only, never force off. */
        }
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
        s_settings_save_ok = save_settings(&fx->settings, fx->settings_kind, true);
        if (s_settings_save_ok) {
            /* A successful save wrote the whole record, so an earlier failure is durable too. */
            (void)pwr_retry_next(&s_sr, PWR_RETRY_EV_CLEAR, true, now);
        } else {
            /* A failed save keeps the accepted value in RAM, because the outputs already follow it: the store takes it
             * and marks the record dirty, so a later sparse save builds on it and the retry writes it. */
            if (save_settings(&fx->settings, fx->settings_kind, false)) {
                /* The save just failed: wait one interval without an immediate retry attempt. */
                (void)pwr_retry_next(&s_sr, PWR_RETRY_EV_REQUEST, true, now);
                (void)pwr_retry_next(&s_sr, PWR_RETRY_EV_DEFER, true, now);
            }
        }
        /* Whatever the store holds now is the truth: it takes a sibling field that the API changed. A failed save
         * already put its accepted value there, because the outputs already follow it. The read changes no output. */
        settings_refresh();
    }
    if (fx->runtime_save) {
        runtime_request(&s_l); /* The checkpoint bytes are captured after RAM and GPIO application. */
    }
    if (fx->profile_reset) {
        pwr_protect_profile_reset(&s_p);
    }
    if (fx->energy_reset_touch) {
        /* Stock cmd 5: the one live RAM total reads zero at once, so every client sees it before the record write. The
         * zero record is armed in the scheduler; a failed write delays durability only. */
        pwr_energy_reset(&s_m.energy);
        pwr_meter_publish_energy(&s_m);
        pwr_persist_energy_reset(&s_ps, now);
        (void)pwr_retry_next(&s_er, PWR_RETRY_EV_REQUEST, true, now);
        s_er_ram_cleared = true;
    }
    if (fx->energy_reset) {
        /* One writer owns the energy key: the armed plan runs in the flush loop before the result returns. */
        pwr_persist_energy_reset(&s_ps, now);
        (void)pwr_retry_next(&s_er, PWR_RETRY_EV_REQUEST, true, now);
        s_er_ram_cleared = false; /* Native reset: RAM clears only when the zero record is durable. */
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
    if (atomic_load(&s_epoch_pub) != s_l.admission_epoch) {
        /* Every latch and every serviced emergency advances the epoch: an event admitted before it cannot pass it. */
        atomic_store(&s_epoch_pub, s_l.admission_epoch);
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
    settings_refresh(); /* Every protection and countdown decision uses the one committed record. */
    memset(&req, 0, sizeof(req));
    if (sample != NULL) {
        pwr_protect_sample(&s_p, sample, s_l.relay, now, &req);
    }
    if (!req.trip) {
        pwr_protect_tick(&s_p, s_l.relay, now, &req);
    }
    if (req.trip) {
        memset(&fx, 0, sizeof(fx));
        pwr_logic_trip(&s_l, &req, now, &fx);
        apply_fx(&fx, now);
    }
    pwr_logic_tick(&s_l, now, &fx); /* Countdown. Never switches the relay on. */
    apply_fx(&fx, now);
}

/** Applies the adapter owner effects, including a record persistence request. Owner task only. */
static void touch_adapter_fx(pwr_touch_owner_fx_t *fx, int64_t now);
/** Applies one decoded adapter action and returns the owner result. Owner task only. */
static int touch_apply_action(pwr_touch_owner_fx_t *fx, uint32_t epoch, int64_t now);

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
        if (plan.kind == PWR_WRITE_SLOT || plan.kind == PWR_WRITE_SLOT_ERASE) {
            bool was_ok = pwr_persist_slot_ok(&s_ps, plan.slot); /* Failure latch before this attempt. */
            bool current = plan.generation == s_ps.slot[plan.slot].gen; /* No newer request arrived. */

            pwr_persist_complete(&s_ps, &plan, ok, esp_timer_get_time());
            if (plan.slot == PWR_SLOT_RUNTIME) {
                if (!ok && was_ok) {
                    ESP_LOGW(TAG, "runtime checkpoint write failed, retrying");
                    pd_log_event(PD_LOG_WARN, "Stock config not saved, retrying");
                } else if (ok && !was_ok) {
                    pd_log_event(PD_LOG_INFO, "Stock config saved");
                }
            } else if (current) {
                memset(&s_tfx, 0, sizeof(s_tfx));
                pwr_touch_record_persisted(ok, esp_timer_get_time(), &s_tfx);
                touch_adapter_fx(&s_tfx, esp_timer_get_time());
                touch_apply_action(&s_tfx, s_l.admission_epoch, esp_timer_get_time());
            }
            safety_pass(NULL);
            continue;
        }
        if (plan.kind == PWR_WRITE_ENERGY_RESET) {
            /* A Touch reset cleared RAM when it applied: energy counted since then is kept, not reset again. */
            pwr_persist_complete_energy_reset(&s_ps, &s_m.energy, s_er_ram_cleared, ok, esp_timer_get_time());
            if (ok) {
                s_er_ram_cleared = false;
            }
            pwr_meter_publish_energy(&s_m);
        } else {
            pwr_persist_complete(&s_ps, &plan, ok, esp_timer_get_time());
        }
        safety_pass(NULL);
        if (!ok) {
            pwr_write_plan_t again = pwr_persist_due(&s_ps, esp_timer_get_time(), s_l.ota); /* Plan after the failure. */

            if (again.kind == plan.kind && again.generation == plan.generation) {
                return; /* The same plan is due again: leave it to the next iteration. */
            }
        }
    }
}

/**
 * Completes an armed energy reset after the flush loop ran: durable when the armed plan retired, waiting
 * otherwise. Logs once per failing streak. Owner task only.
 */
static void energy_reset_complete(void)
{
    bool ok;          /* True when the armed plan retired. */
    bool was_failing; /* Failing latch before this completion. */

    if (s_er.state == PWR_RETRY_IDLE) {
        return;
    }
    ok = !pwr_persist_energy_reset_pending(&s_ps);
    was_failing = s_er.failing;
    (void)pwr_retry_next(&s_er, PWR_RETRY_EV_DONE, ok, esp_timer_get_time());
    if (ok) {
        s_energy_reset_ok = true;
        pd_log_event(PD_LOG_INFO, "Energy total reset");
    } else {
        s_energy_reset_ok = false;
        if (!was_failing) {
            ESP_LOGW(TAG, "energy reset record not saved; retrying");
            pd_log_event(PD_LOG_ERROR, "Energy reset not saved, retrying");
        }
    }
}

/* ------------------------------------------------------------------------------------------
 * Touch link (owner side)
 * ---------------------------------------------------------------------------------------- */

/** Wakes the owner task. Any task. */
static void wake_owner(void);

/** Returns true when the caller is the owner task. */
static bool in_owner_task(void)
{
    return s_task != NULL && xTaskGetCurrentTaskHandle() == s_task;
}

/** Pops the oldest event. Returns false when the ring is empty. Owner task only. */
static bool event_pop(pwr_event_t *out)
{
    bool have; /* True when an event was copied. */

    if (s_ingress_lock == NULL) {
        return false;
    }
    xSemaphoreTake(s_ingress_lock, portMAX_DELAY);
    have = pwr_event_ring_pop(&s_events, out);
    if (have && out->kind == PWR_EVENT_EMERGENCY) {
        s_emerg_pending = 0; /* The head emergency left the ring; its generation applies next. */
    }
    xSemaphoreGive(s_ingress_lock);
    if (have) {
        xEventGroupSetBits(s_wait_bits, WAIT_BIT_SPACE); /* One slot is free: wake a producer that waits for capacity. */
    }
    return have;
}

/** Returns true while an event waits. Any task. */
static bool event_pending(void)
{
    unsigned n; /* Pending events. */

    if (s_ingress_lock == NULL) {
        return false;
    }
    xSemaphoreTake(s_ingress_lock, portMAX_DELAY);
    n = pwr_event_ring_count(&s_events);
    xSemaphoreGive(s_ingress_lock);
    return n > 0;
}

/** Completes one event ticket with the owner result. Owner task only. */
static void event_complete(const pwr_event_t *ev, pwr_result_t result)
{
    if (ev->ticket == PWR_TICKET_NONE) {
        return;
    }
    xSemaphoreTake(s_ingress_lock, portMAX_DELAY);
    pwr_ticket_complete(&s_tickets, ev->ticket, ev->ticket_generation, result);
    /* Set the bit before the ticket can be released and reserved again; a stale completion signals nothing. */
    if (pwr_ticket_peek(&s_tickets, ev->ticket, ev->ticket_generation, NULL, NULL) != PWR_TICKET_FREE) {
        xEventGroupSetBits(s_wait_bits, 1u << ev->ticket);
    }
    xSemaphoreGive(s_ingress_lock);
}

/** Completes one status barrier ticket with its 67 bytes. Owner task only. */
static void event_complete_status(const pwr_event_t *ev, const uint8_t frame[PWR_TOUCH_STATUS_FRAME])
{
    if (ev->ticket == PWR_TICKET_NONE) {
        return;
    }
    xSemaphoreTake(s_ingress_lock, portMAX_DELAY);
    pwr_ticket_complete_status(&s_tickets, ev->ticket, ev->ticket_generation, frame);
    if (pwr_ticket_peek(&s_tickets, ev->ticket, ev->ticket_generation, NULL, NULL) != PWR_TICKET_FREE) {
        xEventGroupSetBits(s_wait_bits, 1u << ev->ticket);
    }
    xSemaphoreGive(s_ingress_lock);
}

/** Copies one event into the ring without waiting and without a ticket. Button and async producers. */
static bool event_push_now(pwr_event_t *ev, bool front)
{
    bool ok; /* True when the ring took the event. */

    if (s_ingress_lock == NULL) {
        return false;
    }
    ev->ticket = PWR_TICKET_NONE;
    ev->ticket_generation = 0;
    xSemaphoreTake(s_ingress_lock, portMAX_DELAY);
    ok = front ? pwr_event_ring_push_front(&s_events, ev) : pwr_event_ring_push(&s_events, ev);
    xSemaphoreGive(s_ingress_lock);
    if (ok) {
        wake_owner();
    }
    return ok;
}

/**
 * Pushes one emergency at the ring front without waiting and without a ticket. Returns the generation to wait for:
 * this event's generation after a push, or the generation of the earlier emergency that already waits. One emergency
 * is queued at a time, so generations apply in one order and the applied generation never moves backwards. The
 * generation is allocated under the ring lock, so the enqueue order is the generation order. Returns 0 when the ring
 * does not exist or does not take the event.
 */
static uint32_t event_push_emergency(pwr_event_t *ev)
{
    uint32_t gen;                /* Generation to acknowledge. */
    bool pushed = false;         /* True when this event entered the ring. */

    if (s_ingress_lock == NULL) {
        return 0;
    }
    ev->ticket = PWR_TICKET_NONE;
    ev->ticket_generation = 0;
    xSemaphoreTake(s_ingress_lock, portMAX_DELAY);
    if (s_emerg_pending != 0) {
        gen = s_emerg_pending; /* An emergency already waits: coalesce, because both need one off. */
    } else {
        ev->emergency_gen = atomic_fetch_add(&s_emerg_next, 1u) + 1u;
        if (pwr_event_ring_push_front(&s_events, ev)) {
            s_emerg_pending = ev->emergency_gen;
            gen = ev->emergency_gen;
            pushed = true;
        } else {
            gen = 0; /* Not reachable while no emergency waits: ordinary and OTA events leave one slot free. */
        }
    }
    xSemaphoreGive(s_ingress_lock);
    if (pushed) {
        wake_owner();
    }
    return gen;
}

/**
 * Admits one event in arrival order. Waits for a free ring slot up to deadline_us (0 = no limit). When want_ticket
 * is true, the ticket is reserved under the same lock as the push, so the owner cannot apply an event without one.
 * Returns false when the deadline ended or the ring does not exist.
 */
static bool event_admit(pwr_event_t *ev, bool front, bool want_ticket, int64_t deadline_us,
                        uint16_t *ticket, uint32_t *generation)
{
    for (;;) {
        bool ok = false;       /* True when the event entered the ring. */
        uint32_t wait_ms = 1000; /* Wait of this attempt, so the loop re-reads s_ready. */
        unsigned capacity;     /* Slot limit for this kind: the reserved slots stay free for their own events. */

        if (s_ingress_lock == NULL) {
            return false;
        }
        capacity = pwr_event_ring_capacity(ev);
        xSemaphoreTake(s_ingress_lock, portMAX_DELAY);
        if (pwr_event_ring_count(&s_events) < capacity &&
            (!want_ticket || pwr_ticket_reserve(&s_tickets, ticket, generation))) {
            ev->ticket = want_ticket ? *ticket : PWR_TICKET_NONE;
            ev->ticket_generation = want_ticket ? *generation : 0;
            if (want_ticket) {
                xEventGroupClearBits(s_wait_bits, 1u << *ticket); /* Clear the stale result of a recycled ticket. */
            }
            ok = front ? pwr_event_ring_push_front(&s_events, ev) : pwr_event_ring_push(&s_events, ev);
        }
        xSemaphoreGive(s_ingress_lock);
        if (ok) {
            wake_owner();
            return true;
        }
        if (!s_ready) {
            return false; /* The owner does not run: a queued event could never be applied. */
        }
        if (deadline_us != 0) {
            int64_t left = deadline_us - esp_timer_get_time(); /* Remaining transport budget. */

            if (left <= 0) {
                return false;
            }
            wait_ms = (uint32_t)((left + 999) / 1000);
            if (wait_ms == 0) {
                wait_ms = 1;
            }
            if (wait_ms > 1000) {
                wait_ms = 1000; /* One waiter consumes the shared space bit; re-check the ring at least each second. */
            }
        }
        /* A full ring or ticket pool clears when the owner pops or completes the next event. */
        (void)xEventGroupWaitBits(s_wait_bits, WAIT_BIT_SPACE, pdTRUE, pdFALSE, pdMS_TO_TICKS(wait_ms));
    }
}

/** Releases a ticket whose waiter stopped waiting. A late completion is then ignored. */
static void ticket_abandon(uint16_t ticket, uint32_t generation)
{
    xSemaphoreTake(s_ingress_lock, portMAX_DELAY);
    pwr_ticket_release(&s_tickets, ticket, generation);
    xSemaphoreGive(s_ingress_lock);
    xEventGroupSetBits(s_wait_bits, WAIT_BIT_SPACE); /* The pool has one free ticket again. */
}

/**
 * Waits for the applied result of one ticket and releases it. deadline_us 0 waits without a limit. Returns 1 when
 * applied, 0 when the transport wait ended (the queued event is not dropped), and -1 when the owner stopped.
 */
static int ticket_wait(uint16_t ticket, uint32_t generation, int64_t deadline_us, pwr_result_t *result,
                       uint8_t *status_out)
{
    for (;;) {
        pwr_ticket_state_t state; /* Ticket state of this poll. */

        xSemaphoreTake(s_ingress_lock, portMAX_DELAY);
        state = pwr_ticket_peek(&s_tickets, ticket, generation, result, status_out);
        if (state == PWR_TICKET_APPLIED) {
            pwr_ticket_release(&s_tickets, ticket, generation);
            xSemaphoreGive(s_ingress_lock);
            xEventGroupSetBits(s_wait_bits, WAIT_BIT_SPACE); /* The pool has one free ticket again. */
            return 1;
        }
        xSemaphoreGive(s_ingress_lock);
        if (state == PWR_TICKET_FREE) {
            return -1; /* A stale ticket: its event was already released or the owner stopped. */
        }
        if (!s_ready) {
            ticket_abandon(ticket, generation);
            return -1;
        }
        {
            int64_t left_us = deadline_us != 0 ? deadline_us - esp_timer_get_time() : 0; /* Remaining budget. */
            uint32_t wait_ms = 1000; /* Cap, so the loop re-reads s_ready. */

            if (deadline_us != 0) {
                if (left_us <= 0) {
                    ticket_abandon(ticket, generation);
                    return 0;
                }
                wait_ms = (uint32_t)((left_us + 999) / 1000);
                if (wait_ms > 1000) {
                    wait_ms = 1000;
                }
                if (wait_ms == 0) {
                    wait_ms = 1;
                }
            }
            (void)xEventGroupWaitBits(s_wait_bits, 1u << ticket, pdFALSE, pdFALSE, pdMS_TO_TICKS(wait_ms));
        }
    }
}

/** Status builder identity: the stock keeps one station-IP cache per builder. */
typedef enum {
    PWR_STATUS_ENOW = 0, /**< The cmd-1 ESP-NOW reply builder. */
    PWR_STATUS_HTTP      /**< The GET /get_power builder. */
} pwr_status_builder_t;

/** Applies the adapter's own owner effects: the publish flag and the diagnostic. Owner task only. */
static void touch_adapter_fx(pwr_touch_owner_fx_t *fx, int64_t now)
{
    if (fx->persist_record || fx->persist_erase) {
        pwr_persist_slot_request(&s_ps, PWR_SLOT_TOUCH_PEER, fx->persist_erase, now);
        fx->persist_record = false;
        fx->persist_erase = false;
    } else if (fx->persist_cancel) {
        pwr_persist_slot_cancel(&s_ps, PWR_SLOT_TOUCH_PEER); /* The accepted record is already durable. */
        fx->persist_cancel = false;
    }
    if (fx->publish) {
        s_publish = true;
    }
    pwr_touch_log_diag(&fx->diag, now);
}

/**
 * Applies the credentials of a cmd 8 frame. The owner saves them only when no network is stored; an empty or
 * unterminated pair changes nothing and is not a new refusal.
 */
static void touch_credentials_cmd8(const pwr_touch_action_t *a)
{
    char ssid[PWR_TOUCH_SSID_FIELD];     /* SSID field of the frame. */
    char password[PWR_TOUCH_PASS_FIELD]; /* Password field of the frame. */
    size_t ns = strnlen((const char *)a->record, PWR_TOUCH_SSID_FIELD);                                 /* SSID length. */
    size_t np = strnlen((const char *)a->record + PWR_TOUCH_SSID_FIELD, PWR_TOUCH_PASS_FIELD);          /* Password length. */
    bool applied = false;                /* True when the store replaced the network. */

    if (ns == 0 || ns >= PWR_TOUCH_SSID_FIELD || np == 0 || np >= PWR_TOUCH_PASS_FIELD) {
        pd_log_event(PD_LOG_INFO, "Touch Wi-Fi credentials ignored: they are empty or unterminated");
        return;
    }
    memset(ssid, 0, sizeof(ssid));
    memset(password, 0, sizeof(password));
    memcpy(ssid, a->record, ns);
    memcpy(password, a->record + PWR_TOUCH_SSID_FIELD, np);
    if (pd_settings_apply_wifi_if_unset(ssid, password, &applied) != ESP_OK) {
        pd_log_event(PD_LOG_WARN, "Touch Wi-Fi credentials were not applied");
    } else if (!applied) {
        pd_log_event(PD_LOG_INFO, "Touch Wi-Fi credentials ignored: a network is saved");
    }
    memset(password, 0, sizeof(password)); /* The password never stays in owner storage after the call. */
}

/**
 * Starts the network application of one raw link record: the credentials are saved when no network is stored, and the
 * record's last byte is the station channel. A stored network stays as it is. The link-up reply waits for the
 * asynchronous driver result; the owner never waits.
 */
static void touch_record_apply(const pwr_touch_action_t *a)
{
    char ssid[PWR_TOUCH_SSID_FIELD];     /* SSID field of the record. */
    char password[PWR_TOUCH_PASS_FIELD]; /* Password field of the record. */
    size_t ns = strnlen((const char *)a->record, PWR_TOUCH_SSID_FIELD);                        /* SSID length. */
    size_t np = strnlen((const char *)a->record + PWR_TOUCH_SSID_FIELD, PWR_TOUCH_PASS_FIELD); /* Password length. */
    uint8_t channel;                     /* Station channel of the record. */
    bool applied = false;                /* True when the store replaced the network. */
    pwr_touch_owner_fx_t fx;              /* Effects of the refusal. */

    if (ns == 0 || ns >= PWR_TOUCH_SSID_FIELD || np >= PWR_TOUCH_PASS_FIELD) {
        memset(&fx, 0, sizeof(fx));
        pwr_touch_record_applied(false, esp_timer_get_time(), &fx);
        touch_adapter_fx(&fx, esp_timer_get_time());
        pd_log_event(PD_LOG_WARN, "Touch link record ignored: its network fields are unusable");
        return;
    }
    channel = a->record[PWR_TOUCH_CRED_LEN - 1]; /* Byte 108 of the 109-byte record: SSID[33] + password[65] + u32 + channel. */
    memset(ssid, 0, sizeof(ssid));
    memset(password, 0, sizeof(password));
    memcpy(ssid, a->record, ns);
    memcpy(password, a->record + PWR_TOUCH_SSID_FIELD, np);
    if (pd_settings_apply_wifi_if_unset(ssid, password, &applied) != ESP_OK) {
        pd_log_event(PD_LOG_WARN, "Touch Wi-Fi credentials were not applied");
    } else if (!applied) {
        pd_log_event(PD_LOG_INFO, "Touch Wi-Fi credentials ignored: a network is saved");
    }
    s_rec_gen++;
    s_rec.generation = s_rec_gen;
    (void)pwr_retry_next(&s_rec.retry, PWR_RETRY_EV_REQUEST, true, esp_timer_get_time());
    pd_net_touch_record_apply(s_rec.generation, channel);
    memset(password, 0, sizeof(password)); /* The password never stays in owner storage after the call. */
    pd_log_event(PD_LOG_INFO, "Touch link record accepted, applying its network");
}

/** Completes a pending record application once the network owner published its driver result. Owner task only. */
static void touch_record_poll(void)
{
    pwr_touch_owner_fx_t fx; /* Effects of the completion. */
    int64_t now;             /* Time of the completion. */

    if (s_rec.retry.state == PWR_RETRY_IDLE) {
        return;
    }
    pd_net_touch_status(&s_record_net);
    if (!s_record_net.record_done || s_record_net.record_generation != s_rec.generation) {
        return;
    }
    now = esp_timer_get_time();
    (void)pwr_retry_next(&s_rec.retry, PWR_RETRY_EV_DONE, true, now); /* The driver result ends the wait. */
    memset(&fx, 0, sizeof(fx));
    pwr_touch_record_applied(s_record_net.record_ok, now, &fx); /* Only a success lets the link send the reply. */
    touch_adapter_fx(&fx, now);
    s_publish = true;
    pd_log_event(s_record_net.record_ok ? PD_LOG_INFO : PD_LOG_WARN,
                 s_record_net.record_ok ? "Touch link record applied" : "Touch link record not applied");
}

/**
 * Builds the complete stock status source from one fresh projection. The Touch reads the same relay, USB1, limits,
 * energy, and countdown values as /api/state and Home Assistant. Owner task only.
 */
static void touch_build_status(pwr_status_builder_t builder, pwr_touch_status_t *out)
{
    uint8_t *cache = builder == PWR_STATUS_ENOW ? s_ip_enow : s_ip_http; /* Builder stale-IP projection state. */

    pwr_snapshot_build(&s_l, &s_p, &s_ps, &s_m.published_energy, &s_m.published, esp_timer_get_time(), &s_proj);
    pwr_touch_status_build(&s_proj, s_m.touch_word, cache, out);
}

/**
 * Copies the current station IP into the one owner record: the IP while the station is connected, all zero while it is
 * not. The stale IP that the stock builders keep after a disconnect is projection state of each builder, not owner
 * state. Owner task only.
 */
static void refresh_station_ip(void)
{
    size_t n; /* IP text length. */

    pd_net_status(&s_tnet);
    if (!s_tnet.sta_connected || s_tnet.sta_ip[0] == '\0') {
        memset(s_l.station_ip, 0, sizeof(s_l.station_ip)); /* Disconnected: no current IP. */
        return;
    }
    n = strlen(s_tnet.sta_ip);
    if (n > sizeof(s_l.station_ip) - 1u) {
        n = sizeof(s_l.station_ip) - 1u;
    }
    memset(s_l.station_ip, 0, sizeof(s_l.station_ip));
    memcpy(s_l.station_ip, s_tnet.sta_ip, n);
}

/** Snapshots the status of one builder and queues the poll reply. Owner task only. */
static void touch_queue_status(pwr_status_builder_t builder)
{
    static pwr_touch_status_t status; /* The source is large; the owner is its only user. */
    int queued;                       /* Adapter send-gate result. */

    touch_build_status(builder, &status);
    queued = pwr_touch_queue_status(&status, esp_timer_get_time());
    if (queued != 0) {
        ESP_LOGW(TAG, "Touch status reply not queued (%d)", queued);
    }
}

/**
 * Applies one decoded adapter action: no deadline, no native follow side effect. Returns the owner result. The adapter
 * commits the duplicate key and the HTTP identity only when that result is 0. Owner task only.
 */
static int touch_apply_action(pwr_touch_owner_fx_t *fx, uint32_t epoch, int64_t now)
{
    pwr_effects_t efx; /* Effects of the action. */
    int res;           /* Owner result of the action. */

    if (!fx->has_action) {
        pwr_touch_action_done(false, fx); /* No action: a pending key must not survive. */
        return 0;
    }
    memset(&efx, 0, sizeof(efx));
    res = pwr_logic_touch_action(&s_l, &fx->action, epoch, now, &efx);
    pwr_touch_action_done(res == 0, fx);
    if (fx->publish) {
        s_publish = true;
    }
    apply_fx(&efx, esp_timer_get_time());
    if (fx->action.kind == PWR_TOUCH_ACT_RECORD) {
        touch_record_apply(&fx->action);
    } else if (fx->action.kind == PWR_TOUCH_ACT_CREDENTIALS) {
        touch_credentials_cmd8(&fx->action);
    }
    fx->has_action = false;
    return res;
}

/** Executes one native command and returns its result. Owner task only. */
static pwr_result_t exec_command(const pwr_command_t *cmd);
/** Applies one OTA hold request or release. Owner task only. */
static pwr_result_t apply_ota(bool active);

/** Publishes one applied emergency generation and its result to the waiters. Owner task only. */
static void emergency_signal(uint32_t generation, bool ok)
{
    atomic_store(&s_emerg_ok, ok);
    atomic_store(&s_emerg_applied, generation);
    xEventGroupSetBits(s_wait_bits, WAIT_BIT_EMERGENCY);
}

/** Applies one ordered event. Owner task only. */
static void apply_event(const pwr_event_t *ev)
{
    pwr_touch_owner_fx_t tfx;          /* Adapter effects. */
    pwr_effects_t fx;                  /* Logic effects. */
    pwr_touch_status_t status;         /* Status source of a barrier. */
    uint8_t frame[PWR_TOUCH_STATUS_FRAME]; /* Barrier output. */
    int result = 0;                    /* Stock handler result of a Touch item. */
    int64_t now;                       /* Time of the application. */

    settings_refresh(); /* The store is the one truth: every event applies with the committed settings. */
    if (ev->kind == PWR_EVENT_TOUCH_RX || ev->kind == PWR_EVENT_TOUCH_HTTP_FRAME ||
        ev->kind == PWR_EVENT_TOUCH_HTTP_STATUS) {
        safety_pass(NULL); /* The safety pass runs before every Touch mutation. */
    }
    now = esp_timer_get_time();
    memset(&tfx, 0, sizeof(tfx));
    switch (ev->kind) {
    case PWR_EVENT_TOUCH_RX:
        memset(&s_rx_view, 0, sizeof(s_rx_view));
        memcpy(s_rx_view.source, ev->source, sizeof(s_rx_view.source));
        memcpy(s_rx_view.destination, ev->destination, sizeof(s_rx_view.destination));
        s_rx_view.channel = ev->channel;
        s_rx_view.rssi = ev->rssi;
        s_rx_view.length = ev->length;
        s_rx_view.arrival_us = ev->arrival_us;
        s_rx_view.generation = ev->generation;
        memcpy(s_rx_view.data, ev->payload.bytes,
               ev->length <= sizeof(s_rx_view.data) ? ev->length : sizeof(s_rx_view.data));
        pwr_touch_handle_rx(&s_rx_view, now, &tfx);
        touch_adapter_fx(&tfx, now);
        if (tfx.poll_status) {
            touch_queue_status(PWR_STATUS_ENOW); /* The status is captured at dispatch, before any later command. */
        }
        touch_apply_action(&tfx, ev->epoch, now);
        break;
    case PWR_EVENT_TOUCH_HTTP_FRAME:
        /* The adapter maps the frame with the one command mapper; the owner result decides what it commits. */
        pwr_touch_handle_http_frame(ev->payload.bytes, sizeof(ev->payload.bytes), ev->frame_len, ev->client_ip,
                                    ev->arrival_us, now, &tfx);
        result = tfx.handler_result_valid ? tfx.handler_result : -1;
        if (result == 0 && tfx.has_action) {
            result = touch_apply_action(&tfx, ev->epoch, now);
        } else {
            pwr_touch_action_done(result == 0, &tfx); /* A frame without an action still learns its address. */
        }
        touch_adapter_fx(&tfx, now);
        s_publish = true;
        break;
    case PWR_EVENT_TOUCH_HTTP_STATUS:
        pwr_touch_handle_http_contact(ev->client_ip, ev->arrival_us, now, &tfx); /* Counts only from the learned address. */
        touch_adapter_fx(&tfx, now);
        touch_build_status(PWR_STATUS_HTTP, &status);
        memset(frame, 0, sizeof(frame));
        if (pwr_touch_encode_status(&status, frame, sizeof(frame)) != PWR_TOUCH_STATUS_FRAME) {
            memset(frame, 0, sizeof(frame)); /* The encoder writes 67 bytes for this capacity; keep the response binary. */
        }
        event_complete_status(ev, frame);
        return;
    case PWR_EVENT_COMMAND:
        event_complete(ev, exec_command(&ev->payload.command));
        return;
    case PWR_EVENT_DURATION_SET:
        /* The event carries no value and no waiter: a write that committed after another duration change still yields
         * one answer. An unchanged-value write admitted during an upload still raises this event: while the OTA gate
         * holds it must neither reset the running countdown nor write the runtime record to flash mid-upload, so the
         * owner defers the reload to the end of the upload. */
        if (s_l.ota) {
            s_duration_deferred = true; /* apply_ota(false) reloads it if the device does not restart. */
        } else {
            memset(&fx, 0, sizeof(fx));
            pwr_logic_countdown_duration(&s_l, s_l.settings.countdown_s, &fx); /* The store value copied above. */
            fx.runtime_save = true;
            apply_fx(&fx, esp_timer_get_time());
        }
        return;
    case PWR_EVENT_OTA:
        event_complete(ev, apply_ota(ev->ota_active));
        return;
    case PWR_EVENT_EMERGENCY:
        if (!s_l.ready) {
            emergency_signal(ev->emergency_gen, false);
            return;
        }
        pwr_logic_emergency_request(&s_l);
        safety_pass(NULL); /* The next logic call latches P7 and drives the relay off. */
        flush_persist(); /* The lockout and relay-off records land before the waiter is signalled, so a power loss after the answer cannot lose them. */
        emergency_signal(ev->emergency_gen, true);
        return;
    default:
        break;
    }
    if (ev->ticket != PWR_TICKET_NONE) {
        event_complete(ev, pwr_result_make(result == 0 ? 200 : 503,
                                           result == 0 ? PWR_REASON_OK : PWR_REASON_BUSY));
    }
}

/**
 * Applies at most PWR_EVENT_DRAIN_BUDGET events in arrival order. Producers can refill each freed slot, so the bound
 * keeps the meter, protection, link timers, and publication on time; the owner wakes at once while events remain.
 */
static void drain_events(void)
{
    unsigned applied; /* Events applied by this pass. */

    for (applied = 0; applied < PWR_EVENT_DRAIN_BUDGET && event_pop(&s_item); applied++) {
        apply_event(&s_item);
    }
}

/** Starts the adapter once after NETWORK_READY and runs the due link timers and the record completion. */
static void touch_service(void)
{
    int64_t now = esp_timer_get_time(); /* Time of the service. */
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
    pwr_touch_step(now, &s_tfx); /* The HTTP presence timer lives in the link logic, fed by the ordered events. */
    touch_adapter_fx(&s_tfx, now);
    touch_apply_action(&s_tfx, s_l.admission_epoch, now);
    touch_record_poll();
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

    touch_adapter_fx(&s_tfx, esp_timer_get_time());
    touch_apply_action(&s_tfx, s_l.admission_epoch, esp_timer_get_time());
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

    touch_adapter_fx(&s_tfx, esp_timer_get_time());
    touch_apply_action(&s_tfx, s_l.admission_epoch, esp_timer_get_time());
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

/** Executes one native command and returns its result. One l->ota admission check serves every native source. */
static pwr_result_t exec_command(const pwr_command_t *cmd)
{
    int64_t now = esp_timer_get_time(); /* Time of the start. */
    pwr_effects_t fx;                   /* Effects of the command. */
    pwr_result_t res;                   /* Result of the command. */

    s_settings_save_ok = true;
    s_energy_reset_ok = true;
    memset(&fx, 0, sizeof(fx));
    res = pwr_logic_command(&s_l, cmd, now, &fx); /* Its one l->ota gate runs in arrival order. */
    apply_fx(&fx, now);
    if (res.status == 200 && cmd->kind == PWR_CMD_TOUCH_BIND_START) {
        res = touch_exec_bind();
    } else if (res.status == 200 && cmd->kind == PWR_CMD_TOUCH_UNBIND) {
        res = touch_exec_unbind();
    }
    if (pwr_command_commit_first(res, &fx) || fx.energy_reset || fx.energy_reset_touch) {
        flush_persist(); /* An off change and an armed reset run in the one scheduler before the result returns. */
    }
    if (fx.energy_reset || fx.energy_reset_touch) {
        energy_reset_complete();
    }
    res = pwr_command_final_result(res, &fx, pwr_persist_relay_ok(&s_ps), s_energy_reset_ok, s_settings_save_ok);
    if (cmd->source == PWR_SRC_TOUCH && res.status != 200 && res.status != 202) {
        /* key: the refused command and its reason. The Touch repeats a countdown start several times per second, so a
         * repeated refusal logs once. */
        int key = (int)cmd->kind * 256 + (int)res.reason;
        if (key != s_touch_ignored_last) {
            s_touch_ignored_last = key;
            pd_log_event(PD_LOG_INFO, "Touch command ignored: %s", pwr_result_text(res)); /* Includes a start without auto-off. */
        }
    } else if (cmd->source == PWR_SRC_TOUCH && fx.publish) {
        s_touch_ignored_last = -1; /* A command that changed the state lets the next refusal log again. */
    }
    safety_pass(NULL);
    return res;
}

/** Applies one OTA hold request or release: pause, checkpoints, and the acknowledgement. Owner task only. */
static pwr_result_t apply_ota(bool active)
{
    int64_t now = esp_timer_get_time(); /* Time of the change. */

    if (!s_l.ready) {
        return pwr_result_make(503, PWR_REASON_NOT_READY);
    }
    if (active && !s_l.ota) {
        /* Every settings write that got a token before the request is already in the store, and the event refresh
         * copied it. The request closed the pre-commit admission already. */
        pwr_logic_pause(&s_l, PWR_PAUSE_OTA, true, now);
        pwr_persist_ota_begin(&s_ps, s_l.relay, now);
        flush_persist(); /* Relay and energy checkpoints. A failure is logged inside and does not stop the upload. */
        log_heap("ota_checkpoint");
    } else if (!active && s_l.ota) {
        pwr_logic_pause(&s_l, PWR_PAUSE_OTA, false, now);
        if (s_duration_deferred) {
            pwr_effects_t fx; /* Deferred duration reload. */

            /* A duration write that committed during the upload reloads the time left now, as it would have then. */
            s_duration_deferred = false;
            memset(&fx, 0, sizeof(fx));
            pwr_logic_countdown_duration(&s_l, s_l.settings.countdown_s, &fx);
            fx.runtime_save = true;
            apply_fx(&fx, now);
        }
    }
    pwr_touch_tx_hold(s_l.ota); /* No ESP-NOW frame leaves during the upload; queued frames wait for the release. */
    ota_hold_set(s_l.ota);
    s_publish = true;
    return pwr_result_make(200, PWR_REASON_OK);
}

/**
 * Copies the one settings store into the logic read cache. The owner calls it before it applies each event and before
 * each safety pass, so every decision uses the committed record. The copy itself changes no output and never touches
 * the countdown; only a changed protection group or Touch preference reconfigures its own subsystem. Owner task only.
 */
static void settings_refresh(void)
{
    pd_settings_t stored;          /* Committed settings record. */
    pwr_link_priority_t priority;  /* Link priority before the copy. */
    bool was_follow;               /* Follow flag before the copy, so a false-to-true write can sync USB1. */
    int64_t now;                   /* Time of the copy. */

    pd_settings_get(&stored);
    priority = s_l.settings.link_priority;
    was_follow = s_l.settings.usb1_follow;
    if (!pwr_logic_settings_refresh(&s_l, &stored.pwr)) {
        return; /* Nothing committed changed: no subsystem call and no publish. */
    }
    now = esp_timer_get_time();
    pwr_protect_reconfigure(&s_p, &s_l.settings.protect, now);
    s_publish = true;
    if (pwr_touch_running() && s_l.settings.link_priority != priority) {
        memset(&s_pref_fx, 0, sizeof(s_pref_fx));
        pwr_touch_preference(s_l.settings.link_priority == PWR_LINK_TOUCH, now, &s_pref_fx);
        touch_adapter_fx(&s_pref_fx, now);
        touch_apply_action(&s_pref_fx, s_l.admission_epoch, now);
    }
    if (!was_follow && s_l.settings.usb1_follow && s_l.usb1 != s_l.relay) {
        /* A settings write turned follow on: sync USB1 to the relay the way follow_set does. The store already holds
         * the flag, so only the output and the publish remain, through the same effect path. */
        pwr_effects_t ffx; /* Sync effect. */

        s_l.usb1 = s_l.relay;
        memset(&ffx, 0, sizeof(ffx));
        ffx.usb1_apply = true;
        ffx.usb1_on = s_l.relay;
        ffx.publish = true;
        apply_fx(&ffx, now);
    }
}

/** Builds and publishes the snapshot, touches the state when something visible changed, and logs failure transitions. */
static void publish_snapshot(bool force)
{
    pwr_snapshot_t next;                /* New snapshot. */
    pwr_snapshot_t prev;                /* Previous snapshot. */
    int64_t now = esp_timer_get_time(); /* Capture time. */
    bool changed;                       /* True when a visible field changed. */

    pwr_snapshot_build(&s_l, &s_p, &s_ps, &s_m.published_energy, &s_m.published, now, &next);
    pwr_touch_snapshot(&next.touch, now);
    xSemaphoreTake(s_snap_lock, portMAX_DELAY);
    prev = s_snap;
    s_snap = next;
    xSemaphoreGive(s_snap_lock);
    changed = force || s_publish || prev.relay != next.relay || prev.usb1 != next.usb1 ||
              prev.meter_valid != next.meter_valid || prev.alerts != next.alerts || prev.lockout != next.lockout ||
              prev.touch.reachable != next.touch.reachable || prev.touch.have_http != next.touch.have_http ||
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
    (void)pwr_history_record(&s_hist_next, now_us, power_ok, power_w); /* The appended count is for tests. */
    xSemaphoreTake(s_snap_lock, portMAX_DELAY);
    s_hist = s_hist_next;
    xSemaphoreGive(s_snap_lock);
}

/**
 * One owner iteration. Order: station IP, safety, Touch timers, button, one bounded event drain, one meter transaction,
 * persistence, publish.
 */
static void iteration(void)
{
    pwr_sample_t sample;                /* Sample of a finished poll cycle. */
    int64_t now;                        /* Time of the iteration. */
    bool have_sample;                   /* True when the meter produced a sample. */

    refresh_station_ip(); /* One station-IP value in the owner record, read once per iteration. */
    safety_pass(NULL);
    touch_service(); /* Link timers and the record completion; every mutation arrives as a ring event. */
    pwr_button_service(esp_timer_get_time()); /* One GPIO read and the action of a finished press. */
    drain_events(); /* One consumer: at most the budget, in arrival order, emergency first. */

    have_sample = pwr_meter_step(&s_m, esp_timer_get_time(), &sample);
    pwr_persist_energy_update(&s_ps, s_m.energy.total_mwh);
    if (have_sample) {
        safety_pass(&sample); /* Protection uses only a newly completed valid sample. */
        s_publish = true;
    } else {
        safety_pass(NULL);
    }
    flush_persist();
    energy_reset_complete(); /* A Touch reset armed by apply_fx retires here; the command path already completed it. */
    settings_retry_flush();

    now = esp_timer_get_time();
    publish_snapshot(false);
    record_history(now, s_snap.power_ok, s_snap.power_w);
    /* The owner already read the net status into s_tnet this pass, so the indicator takes the hotspot from it. */
    pwr_indicator_update(&s_snap, now, s_tnet.ap_on && !s_tnet.sta_connected);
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
    atomic_store(&s_epoch_pub, s_l.admission_epoch); /* The ring and its tickets were cleared before the task started. */
    err = pwr_meter_open(&s_m);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "meter UART start failed: %s; the meter stays invalid", esp_err_to_name(err));
    }
    s_m.energy.total_mwh = s_ps.energy_ram_mwh;
    pwr_meter_publish_energy(&s_m);
    apply_fx(&s_l.boot_effects, now); /* Boot policy: restoring the old state writes no record. */
    if (s_l.lockout) {
        pd_log_event(PD_LOG_WARN, "Protection lockout is active: the relay stays off until it is switched on explicitly");
    }
    s_next_heap_log_us = now + HEAP_LOG_PERIOD_US;
    publish_snapshot(true);
    pwr_button_start();
    pwr_indicator_start(); /* After the first snapshot, so that the first frame shows the boot state (a lockout shows red). */
    pwr_indicator_update(&s_snap, esp_timer_get_time(), false); /* No net yet at boot: no hotspot to show. */
    ESP_LOGI(TAG, "owner started: relay %s, lockout %s", s_l.relay ? "on" : "off", s_l.lockout ? "yes" : "no");
    s_ready = true;
    xSemaphoreGive(s_ack);
}

/**
 * Returns the longest time the owner may sleep: the meter or idle period, shortened by a queued Touch message or a
 * Touch timer. Returns 0 when an admitted event waits.
 */
static uint32_t owner_wait_ms(void)
{
    uint32_t ms = pwr_meter_busy(&s_m) ? WAIT_POLL_MS : IDLE_WAKE_MS; /* Sleep without a Touch timer. */
    int64_t now = esp_timer_get_time();                               /* Current time. */
    int64_t due = pwr_touch_deadline(now);                            /* Earliest Touch timer. */
    int64_t left;                                                     /* Milliseconds until the Touch timer. */

    if (pwr_button_busy() && ms > BUTTON_WAIT_MS) {
        ms = BUTTON_WAIT_MS; /* A press is in progress: sample often enough for the 50 ms debounce. */
    }

    if (event_pending()) {
        return 0; /* An admitted event waits: no wait. */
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
        uint32_t ms;      /**< Wait in milliseconds; 0 when an event waits. */
        TickType_t ticks; /**< Wait in ticks; a nonzero wait is at least one tick. */

        /* One reset per iteration: the wait is at most IDLE_WAKE_MS, and the body must stay below the 5 s limit. */
        (void)esp_task_wdt_reset();
        ms = owner_wait_ms();
        ticks = pdMS_TO_TICKS(ms);
        if (ms > 0u && ticks == 0) {
            ticks = 1; /* The 100 Hz tick truncates a short Touch wait to 0, which busy-spins the owner. */
        }
        (void)ulTaskNotifyTake(pdTRUE, ticks);
        iteration();
    }
}

esp_err_t pwr_control_start(void)
{
    if (s_task != NULL) {
        return ESP_OK;
    }
    s_snap_lock = xSemaphoreCreateMutex();
    s_gate_lock = xSemaphoreCreateMutex();
    s_ingress_lock = xSemaphoreCreateMutex();
    s_wait_bits = xEventGroupCreate();
    s_ack = xSemaphoreCreateBinary();
    if (s_snap_lock == NULL || s_gate_lock == NULL || s_ingress_lock == NULL ||
        s_wait_bits == NULL || s_ack == NULL) {
        ESP_LOGE(TAG, "cannot create the owner locks, outputs stay off");
        return ESP_ERR_NO_MEM;
    }
    memset(&s_snap, 0, sizeof(s_snap));
    pwr_event_ring_init(&s_events);
    pwr_ticket_pool_init(&s_tickets);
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

void pwr_control_wake(void)
{
    wake_owner(); /* The network manager calls this after a status change: the owner re-reads it on its next step. */
}

/** Fills the common admission fields of one produced event. */
static void event_init(pwr_event_t *ev, pwr_event_kind_t kind)
{
    memset(ev, 0, sizeof(*ev));
    ev->kind = kind;
    ev->epoch = atomic_load(&s_epoch_pub);
    ev->arrival_us = esp_timer_get_time();
    ev->ticket = PWR_TICKET_NONE;
}

/**
 * Submits one native command. With wait true, an applied-result ticket is reserved with the ring admission and the
 * caller waits until the owner applied it or its transport wait ends. With wait false, a button producer returns as
 * soon as the event is queued.
 */
static pwr_result_t submit(pwr_cmd_kind_t kind, pwr_cmd_source_t source, bool on, uint32_t seconds,
                           bool have_seconds, bool wait)
{
    pwr_event_t ev;                     /* Produced event. */
    pwr_result_t res;                   /* Applied result. */
    uint16_t ticket = PWR_TICKET_NONE;  /* Applied-result ticket. */
    uint32_t generation = 0;            /* Ticket generation. */
    int64_t deadline;                   /* Bounded transport wait. */

    if (!s_ready) {
        return pwr_result_make(503, PWR_REASON_NOT_READY);
    }
    event_init(&ev, PWR_EVENT_COMMAND);
    ev.payload.command.kind = kind;
    ev.payload.command.source = source;
    ev.payload.command.on = on;
    ev.payload.command.seconds = seconds;
    ev.payload.command.have_seconds = have_seconds;
    ev.payload.command.observed_trip_generation = ev.epoch;
    if (!wait) {
        if (!event_push_now(&ev, false)) {
            return pwr_result_make(503, PWR_REASON_BUSY); /* The owner itself produced it and the ring is full. */
        }
        return pwr_result_make(202, PWR_REASON_PENDING);
    }
    deadline = ev.arrival_us + (int64_t)PWR_TRANSPORT_WAIT_MS * 1000;
    if (!event_admit(&ev, false, true, deadline, &ticket, &generation)) {
        return pwr_result_make(503, PWR_REASON_BUSY); /* Not admitted: the command was discarded and never applies. */
    }
    if (ticket_wait(ticket, generation, deadline, &res, NULL) == 1) {
        return res;
    }
    return pwr_result_make(503, PWR_REASON_TIMEOUT); /* The event stays queued and still applies. */
}

pwr_result_t pwr_control_command(pwr_cmd_kind_t kind, pwr_cmd_source_t source, bool on, uint32_t seconds,
                                 bool have_seconds)
{
    return submit(kind, source, on, seconds, have_seconds, true);
}

pwr_result_t pwr_control_command_async(pwr_cmd_kind_t kind, pwr_cmd_source_t source, bool on, uint32_t seconds,
                                       bool have_seconds)
{
    return submit(kind, source, on, seconds, have_seconds, false);
}

pwr_result_t pwr_control_emergency(pwr_cmd_source_t source)
{
    pwr_event_t ev;      /* Emergency event. */
    uint32_t gen;        /* Generation this call waits for. */
    int64_t deadline;    /* Bounded transport wait. */

    if (!s_ready) {
        return pwr_result_make(503, PWR_REASON_NOT_READY);
    }
    pd_log_event(PD_LOG_WARN, "Emergency off requested from %s", source_name(source));
    event_init(&ev, PWR_EVENT_EMERGENCY);
    deadline = ev.arrival_us + (int64_t)PWR_TRANSPORT_WAIT_MS * 1000;
    /*
     * The head slot of the ring, with no ticket: the reserved slot is always free for an emergency, so the request
     * never waits for ordinary capacity or for a free ticket. The wait names this generation, or the generation of
     * the earlier emergency that still holds the head slot, so an older completion can never answer this request.
     */
    gen = event_push_emergency(&ev);
    if (gen == 0) {
        return pwr_result_make(503, PWR_REASON_NOT_READY);
    }
    while (atomic_load(&s_emerg_applied) < gen) {
        int64_t left_us = deadline - esp_timer_get_time(); /* Remaining transport budget. */
        uint32_t wait_ms;                                  /* Wait of this check. */

        if (left_us <= 0) {
            return pwr_result_make(503, PWR_REASON_TIMEOUT); /* The queued emergency still applies. */
        }
        wait_ms = (uint32_t)((left_us + 999) / 1000);
        if (wait_ms > 1000) {
            wait_ms = 1000; /* One waiter consumes the shared bit; re-check the counter at least each second. */
        }
        (void)xEventGroupWaitBits(s_wait_bits, WAIT_BIT_EMERGENCY, pdTRUE, pdFALSE, pdMS_TO_TICKS(wait_ms));
    }
    return atomic_load(&s_emerg_ok) ? pwr_result_make(200, PWR_REASON_OK)
                                    : pwr_result_make(503, PWR_REASON_NOT_READY);
}

esp_err_t pwr_control_touch_rx_open(void)
{
    /* The one ring, its tickets, and its space signal are created with the owner. */
    return s_ingress_lock != NULL && s_wait_bits != NULL ? ESP_OK : ESP_ERR_NO_MEM;
}

void pwr_control_touch_rx_drop(void)
{
    atomic_fetch_add(&s_rx_dropped, 1u);
}

esp_err_t pwr_control_touch_rx(const uint8_t source[6], const uint8_t destination[6], uint8_t channel, int8_t rssi,
                               const uint8_t *data, uint16_t length, uint32_t generation)
{
    if (s_ingress_lock == NULL || source == NULL || destination == NULL || data == NULL ||
        length > PWR_TOUCH_MAX_MSG || length > sizeof(s_cb_item.payload.bytes)) {
        atomic_fetch_add(&s_rx_dropped, 1u);
        return ESP_ERR_INVALID_STATE;
    }
    event_init(&s_cb_item, PWR_EVENT_TOUCH_RX); /* Spares the receive callback's stack. */
    memcpy(s_cb_item.source, source, sizeof(s_cb_item.source));
    memcpy(s_cb_item.destination, destination, sizeof(s_cb_item.destination));
    s_cb_item.channel = channel;
    s_cb_item.rssi = rssi;
    s_cb_item.generation = generation;
    s_cb_item.length = length;
    memcpy(s_cb_item.payload.bytes, data, length);
    if (!event_push_now(&s_cb_item, false)) {
        atomic_fetch_add(&s_rx_dropped, 1u); /* The ring is full: the new message is dropped, the older ones stay. */
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

int pwr_control_touch_http_frame(const uint8_t *frame, size_t content_len, uint32_t client_ip)
{
    pwr_touch_command_t cmd;           /* Admission decode. */
    pwr_result_t res;                  /* Applied result. */
    uint16_t ticket = PWR_TICKET_NONE; /* Applied-result ticket. */
    uint32_t generation = 0;           /* Ticket generation. */
    size_t available;                  /* Bytes copied from the request. */
    int64_t deadline;                  /* Bounded transport wait. */

    if (frame == NULL || content_len == 0) {
        return -1;
    }
    available = content_len < sizeof(s_http_item.payload.bytes) ? content_len : sizeof(s_http_item.payload.bytes);
    event_init(&s_http_item, PWR_EVENT_TOUCH_HTTP_FRAME); /* The HTTP server task is the only user of this scratch. */
    s_http_item.length = (uint16_t)available;
    s_http_item.frame_len = (uint8_t)content_len; /* The stock handler length is content_len & 0xff. */
    s_http_item.client_ip = client_ip;            /* The HTTP client, for the presence check. */
    memcpy(s_http_item.payload.bytes, frame, available);
    memset(&cmd, 0, sizeof(cmd));
    /* Independent lengths: the logical frame is content_len & 0xff, the backing area is the whole staging buffer. */
    if (pwr_touch_decode_dispatch(s_http_item.payload.bytes, sizeof(s_http_item.payload.bytes),
                                  (uint8_t)content_len, true, &cmd) < 0) {
        return -1; /* Head, tail, CRC, or a command without an HTTP handler: pwr_failed without an owner call. */
    }
    deadline = esp_timer_get_time() + (int64_t)PWR_TRANSPORT_WAIT_MS * 1000;
    if (!event_admit(&s_http_item, false, true, deadline, &ticket, &generation)) {
        return -1;
    }
    if (ticket_wait(ticket, generation, deadline, &res, NULL) == 1 && res.status == 200) {
        return 0;
    }
    return -1; /* The reply wait ended: the frame stays queued and may still apply. */
}

void pwr_control_touch_status(uint8_t out[PWR_TOUCH_STATUS_FRAME], uint32_t client_ip)
{
    pwr_touch_status_t status;         /* Zero source of the fallback frame. */
    pwr_result_t res;                  /* Applied result. */
    uint16_t ticket = PWR_TICKET_NONE; /* Barrier ticket. */
    uint32_t generation = 0;           /* Ticket generation. */
    int64_t deadline;                  /* Bounded transport wait. */

    if (out == NULL) {
        return;
    }
    memset(out, 0, PWR_TOUCH_STATUS_FRAME);
    if (!s_ready || s_ingress_lock == NULL) {
        memset(&status, 0, sizeof(status));
        (void)pwr_touch_encode_status(&status, out, PWR_TOUCH_STATUS_FRAME); /* Binary default, never an error page. */
        return;
    }
    event_init(&s_http_item, PWR_EVENT_TOUCH_HTTP_STATUS);
    s_http_item.client_ip = client_ip; /* The HTTP client address, for the presence check. */
    deadline = s_http_item.arrival_us + (int64_t)PWR_TRANSPORT_WAIT_MS * 1000;
    if (!event_admit(&s_http_item, false, true, deadline, &ticket, &generation)) {
        memset(&status, 0, sizeof(status));
        (void)pwr_touch_encode_status(&status, out, PWR_TOUCH_STATUS_FRAME);
        return;
    }
    if (ticket_wait(ticket, generation, deadline, &res, out) != 1) {
        memset(&status, 0, sizeof(status));
        (void)pwr_touch_encode_status(&status, out, PWR_TOUCH_STATUS_FRAME); /* The barrier did not run in time. */
    }
}

void pwr_control_countdown_duration_written(void)
{
    pwr_event_t ev; /* Payload-free duration event; the owner reads the stored duration when it applies. */

    /* The stored value is the truth, so this call carries none, and it reads nothing outside the owner task. */
    if (s_ingress_lock == NULL || !s_ready || in_owner_task()) {
        return; /* No owner runs, or the owner's own save already applied the duration; the write must echo back. */
    }
    event_init(&ev, PWR_EVENT_DURATION_SET);
    (void)event_admit(&ev, false, false, 0, NULL, NULL); /* A settings write waits for a slot; it is never dropped. */
}

void pwr_control_touch_bind_hold(void)
{
    pwr_touch_snapshot_t snap;          /* Link state at the threshold. */
    int64_t now = esp_timer_get_time(); /* Threshold time. */

    if (!s_ready) {
        return;
    }
    pwr_touch_snapshot(&snap, now);
    switch (snap.state) {
    case PWR_TOUCH_LINKED:
    case PWR_TOUCH_LOST:
        (void)pwr_control_command_async(PWR_CMD_TOUCH_UNBIND, PWR_SRC_BUTTON, false, 0, false);
        break;
    case PWR_TOUCH_HELLO:
        break; /* An active hello round ignores bind event 0. */
    case PWR_TOUCH_DISABLED:
    case PWR_TOUCH_BINDING:
    default:
        (void)pwr_control_command_async(PWR_CMD_TOUCH_BIND_START, PWR_SRC_BUTTON, false, 0, false);
        break;
    }
}

void pwr_control_touch_network_ready(void)
{
    atomic_store(&s_net_ready, true);
    wake_owner();
}

/**
 * Wakes the owner after a committed settings write. Settings live only in the store, so there is no settings event and
 * no payload: the owner copies the record before it applies each event and before each safety pass. The write is never
 * dropped and no output changes here. The owner's own save already refreshed the cache.
 */
void pwr_control_settings_changed(void)
{
    if (s_ingress_lock == NULL || !s_ready || in_owner_task()) {
        return;
    }
    wake_owner();
}

void pwr_control_ota(bool active)
{
    pwr_event_t ev;                    /* OTA request or release event. */
    pwr_result_t res;                  /* Applied result. */
    uint16_t ticket = PWR_TICKET_NONE; /* Acknowledgement ticket. */
    uint32_t generation = 0;           /* Ticket generation. */
    int64_t deadline;                  /* Bounded transport wait for the applied result. */
    int64_t start;                     /* Start of the token wait. */

    if (s_task == NULL || !s_ready) {
        return; /* No owner: every command already answers 503, so there is nothing to close. */
    }
    if (active) {
        ota_hold_set(true); /* Closes the settings pre-commit gate before the request enters the ring. */
        log_heap("ota_gate_enter");
        start = esp_timer_get_time();
        for (;;) {
            int tokens; /* Tokens in use. */

            xSemaphoreTake(s_gate_lock, portMAX_DELAY);
            tokens = s_tokens;
            xSemaphoreGive(s_gate_lock);
            if (tokens == 0) {
                break;
            }
            {
                int64_t left_us = OTA_TOKEN_WAIT_MS * 1000LL - (esp_timer_get_time() - start); /* Remaining budget. */

                if (left_us <= 0) {
                    ESP_LOGW(TAG, "a settings write still holds a token; the update continues");
                    break;
                }
                (void)xEventGroupWaitBits(s_wait_bits, WAIT_BIT_TOKENS, pdTRUE, pdFALSE,
                                          pdMS_TO_TICKS((uint32_t)((left_us + 999) / 1000)));
            }
        }
    }
    /* The request is one event in arrival order in its own reserved tail slot: an earlier command applies first and a
     * full ordinary ring still admits it. The owner applies it and clears the settings hold itself; a producer never
     * opens the gate early. */
    event_init(&ev, PWR_EVENT_OTA);
    ev.ota_active = active;
    if (!event_admit(&ev, false, true, 0, &ticket, &generation)) {
        ESP_LOGW(TAG, "no OTA acknowledgement ticket; no owner remains to apply the gate change");
    } else {
        deadline = esp_timer_get_time() + (int64_t)PWR_TRANSPORT_WAIT_MS * 1000;
        if (ticket_wait(ticket, generation, deadline, &res, NULL) != 1) {
            ESP_LOGW(TAG, "owner did not acknowledge the OTA gate change in time; the event stays queued");
            ticket_abandon(ticket, generation);
        }
    }
    if (!active) {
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
    ok = owner || pwr_settings_ota_admit(&cur->pwr, &cand->pwr, s_ota_hold, err, err_len);
    if (ok && !owner) {
        s_tokens++;
    }
    xSemaphoreGive(s_gate_lock);
    return ok ? ESP_OK : ESP_ERR_NOT_ALLOWED;
}

void pd_ext_settings_release(void)
{
    bool drained; /* True when the released token was the last one. */

    if (s_gate_lock == NULL || xTaskGetCurrentTaskHandle() == s_task) {
        return;
    }
    xSemaphoreTake(s_gate_lock, portMAX_DELAY);
    if (s_tokens > 0) {
        s_tokens--;
    }
    drained = s_tokens == 0;
    xSemaphoreGive(s_gate_lock);
    if (drained) {
        xEventGroupSetBits(s_wait_bits, WAIT_BIT_TOKENS); /* The OTA start may now enter its gate. */
    }
}
