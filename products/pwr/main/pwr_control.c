/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * PWR owner task. See pwr_control.h.
 *
 * Threading: the owner task is the only writer of GPIO7 and GPIO18 after app_main and the only user of the pure logic,
 * protection, persistence, and meter state (s_l, s_p, s_ps, s_m). Other tasks use four small locks, none of which is
 * held while waiting for another task or for another module: s_hub_lock (native command queue and completion slots),
 * s_snap_lock (the published snapshot), s_gate_lock (OTA gate flag and settings permission tokens), and s_ingress_lock
 * (the one ordered Touch ingress and its applied-result tickets). s_ingress_space is a plain wake signal, given when
 * the owner frees an ingress slot, so the receive callback can wait for capacity without the ingress lock.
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
/** Depth of the one ordered Touch ingress: the stock ten-item receive capacity, shared by every Touch producer. */
#define PWR_INGRESS_DEPTH 10
/** Bytes of one ingress item. Covers the largest declared AA payload and CRC position (259) with zero padding. */
#define PWR_INGRESS_BACKING 260
/** Receive budget of the stock callback, in milliseconds, for one ingress admission. */
#define PWR_INGRESS_WAIT_MS 51
/** Depth of the explicit duration-write ring. A later write replaces the newest pending value. */
#define PWR_DURATIONQ_DEPTH 4
/** Largest number of ingress items the owner handles per iteration, so the meter and protection still run. */
#define TOUCH_RX_BUDGET 2
/** Wait before a failed runtime checkpoint write is retried, in microseconds. */
#define RUNTIME_RETRY_US 5000000LL
/** NVS key of the stock-config runtime checkpoint (blob of PWR_RUNTIME_BLOB_LEN bytes). */
#define KEY_RUNTIME "pwr_runtime"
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
/** Projection scratch of the Touch status builder (owner task only). */
static pwr_snapshot_t s_proj;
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

/** Kinds of one ordered Touch ingress item. */
typedef enum {
    PWR_INGRESS_RX = 0,      /**< One ESP-NOW receive. */
    PWR_INGRESS_HTTP_FRAME,  /**< One fully received POST /cmd body. */
    PWR_INGRESS_HTTP_STATUS  /**< One GET /get_power status barrier. */
} pwr_ingress_kind_t;

/** No completion ticket. */
#define PWR_TICKET_NONE 0xFFFFu

/** One ordered Touch ingress item. Every field is owned storage; no pointer to a producer survives the call. */
typedef struct {
    pwr_ingress_kind_t kind;      /**< Item kind. */
    uint64_t sequence;           /**< Admission order under the ingress lock. */
    uint32_t epoch;              /**< Admission epoch at arrival, so a trip after the arrival refuses a stale ON. */
    int64_t arrival_us;          /**< Callback or request time; never a command deadline. */
    uint16_t ticket;             /**< Completion ticket index, or PWR_TICKET_NONE. */
    uint32_t ticket_generation;  /**< Ticket generation at admission. */
    uint8_t source[6];           /**< ESP-NOW transport source. */
    uint8_t destination[6];      /**< ESP-NOW transport destination. */
    uint8_t channel;             /**< Radio channel recorded at reception. */
    int8_t rssi;                 /**< Receive signal strength. */
    uint32_t generation;         /**< Link generation published when the callback ran. */
    uint16_t length;             /**< ESP-NOW message length, or the HTTP backing length. */
    uint8_t frame_len;           /**< HTTP logical frame length: content_len & 0xff. */
    uint8_t bytes[PWR_INGRESS_BACKING]; /**< Immutable copy of the message or of the zero-padded frame. */
} pwr_ingress_item_t;

/** One applied-result ticket of an HTTP producer. */
typedef struct {
    uint32_t generation; /**< Incremented at every release, so a stale waiter cannot read a reused ticket. */
    bool in_use;         /**< An ingress item or a waiter references the ticket. */
    bool done;           /**< The owner applied the item. */
    int result;          /**< Stock handler result of a command item. */
    uint8_t status[PWR_TOUCH_STATUS_FRAME]; /**< Status barrier output. */
} pwr_ingress_ticket_t;

/** Pending stock-config checkpoint write (owner task only). */
typedef struct {
    bool pending;            /**< A complete snapshot waits for its write. */
    uint64_t generation;     /**< Generation of the pending snapshot. */
    pwr_runtime_t snapshot;  /**< Newest complete snapshot; immutable until its write completes. */
    int64_t retry_us;        /**< Earliest retry time after a failure. */
    bool failing;            /**< A write is failing; the notice is logged once. */
} pwr_runtime_save_t;

/** Pending stock-record network application (owner task only). */
typedef struct {
    bool pending;      /**< A record application waits for its driver completion. */
    uint32_t generation; /**< Generation of the request. */
} pwr_record_apply_t;

/** Pending retry of a failed stock setting write (owner task only). */
typedef struct {
    bool pending;     /**< The in-memory record differs from flash and waits for a retry. */
    bool failing;     /**< A retry is failing; the notice is logged once. */
    int64_t retry_us; /**< Earliest retry time after a failure. */
} pwr_settings_retry_t;

/** Pending zero write of a stock Touch energy reset (owner task only). */
typedef struct {
    bool pending;     /**< The zero record waits for a successful write. */
    bool failing;     /**< A write is failing; the notice is logged once. */
    int64_t retry_us; /**< Earliest retry time after a failure. */
} pwr_energy_reset_t;

/** Lock of the one ordered Touch ingress, its tickets, and the duration-write ring. */
static SemaphoreHandle_t s_ingress_lock;
/** Given when the owner frees one ingress slot, so the receive callback waits for capacity without the lock. */
static SemaphoreHandle_t s_ingress_space;
/** Ordered ingress ring. Guarded by s_ingress_lock. */
static pwr_ingress_item_t s_ingress[PWR_INGRESS_DEPTH];
/** Index of the oldest ingress item. Guarded by s_ingress_lock. */
static uint8_t s_ingress_head;
/** Number of pending ingress items. Guarded by s_ingress_lock. */
static uint8_t s_ingress_count;
/** Next admission sequence. Guarded by s_ingress_lock. */
static uint64_t s_ingress_next_seq;
/** Applied-result tickets. Guarded by s_ingress_lock. */
static pwr_ingress_ticket_t s_tickets[PWR_INGRESS_DEPTH];
/** Explicit countdown duration writes, oldest first. Guarded by s_ingress_lock. */
static uint32_t s_dur_values[PWR_DURATIONQ_DEPTH];
/** Index of the oldest pending duration write. Guarded by s_ingress_lock. */
static uint8_t s_dur_head;
/** Number of pending duration writes. Guarded by s_ingress_lock. */
static uint8_t s_dur_count;
/** Pending GET /get_power contact: any task stores true, the owner consumes it with an exchange. Uses no queue slot. */
static atomic_bool s_http_seen;
/** Scratch of the receive callback (the ESP-NOW callbacks run in one task). Spares that task's stack. */
static pwr_ingress_item_t s_cb_item;
/** Scratch item of the owner (owner task only). */
static pwr_ingress_item_t s_item;
/** Receive view of the owner, rebuilt from one ingress item (owner task only). */
static pwr_touch_rx_t s_rx_view;
/** Runtime checkpoint save state (owner task only). */
static pwr_runtime_save_t s_rt;
/** Pending record application (owner task only). */
static pwr_record_apply_t s_rec;
/** Failed stock setting write that the owner retries (owner task only). */
static pwr_settings_retry_t s_sr;
/** Stock Touch energy reset whose zero record the owner retries (owner task only). */
static pwr_energy_reset_t s_er;
/** Generation counter of record requests (owner task only). */
static uint32_t s_rec_gen;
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

/**
 * Saves the one setting that the running command changed: usb1_follow, auto_off, or the countdown duration. A sparse
 * patch of that field only keeps a concurrent API change of any other setting. With persist false the store takes the
 * patch in RAM and marks the record dirty for a later flush. Returns true when the store accepted the patch, and with
 * persist true only when it also wrote it.
 */
static bool save_settings(const pwr_settings_t *want, pwr_cmd_kind_t kind, bool persist)
{
    char json[64];       /* Patch document. */
    char err_text[96];   /* Validation message. */
    uint32_t mask = 0;   /* Changed groups. */
    esp_err_t err;       /* Result of the store. */

    switch (kind) {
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
    err = pd_settings_apply_json(json, strlen(json), persist, &mask, err_text, sizeof(err_text));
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

/** Captures a complete runtime snapshot for the next checkpoint write. Owner task only. */
static void runtime_request(const pwr_logic_t *l)
{
    s_rt.snapshot.control = l->countdown.control;
    s_rt.snapshot.bed_raw = l->bed_raw;
    s_rt.snapshot.nozzle_raw = l->nozzle_raw;
    s_rt.snapshot.left_s = l->countdown.left_s;
    s_rt.generation++;
    s_rt.pending = true;
}

/**
 * Writes the newest pending runtime checkpoint. A newer request that arrived meanwhile stays pending, and the bytes of
 * the pending snapshot do not change under a write. A failure does not touch RAM and is retried 5 s later.
 */
static void runtime_flush(void)
{
    uint8_t blob[PWR_RUNTIME_BLOB_LEN]; /* Encoded snapshot. */
    uint64_t generation;                /* Generation of the bytes being written. */
    bool ok;                            /* True after the commit. */
    nvs_handle_t h;                     /* Namespace handle. */
    esp_err_t err;                      /* Result of the NVS calls. */

    if (!s_rt.pending || esp_timer_get_time() < s_rt.retry_us) {
        return;
    }
    generation = s_rt.generation;
    pwr_runtime_encode(&s_rt.snapshot, blob);
    err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, KEY_RUNTIME, blob, sizeof(blob));
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    ok = err == ESP_OK;
    if (ok) {
        if (s_rt.generation == generation) {
            s_rt.pending = false; /* Coalesced: a newer complete request stays pending. */
        }
        if (s_rt.failing) {
            s_rt.failing = false;
            pd_log_event(PD_LOG_INFO, "Stock config saved");
        }
    } else {
        s_rt.retry_us = esp_timer_get_time() + RUNTIME_RETRY_US;
        if (!s_rt.failing) {
            s_rt.failing = true;
            ESP_LOGW(TAG, "runtime checkpoint write failed: %s", esp_err_to_name(err));
            pd_log_event(PD_LOG_WARN, "Stock config not saved, retrying");
        }
    }
}

/**
 * Retries a failed stock settings write. The in-memory store already holds the accepted value and marked the record
 * dirty, so the retry writes that value and no failed save can roll it back. Owner task only.
 */
static void settings_retry_flush(void)
{
    esp_err_t err; /* Result of the retry write. */

    if (!s_sr.pending || esp_timer_get_time() < s_sr.retry_us) {
        return;
    }
    err = pd_settings_flush();
    if (err == ESP_OK) {
        s_sr.pending = false;
        s_sr.failing = false;
        pd_log_event(PD_LOG_INFO, "Stock settings saved");
        return;
    }
    s_sr.retry_us = esp_timer_get_time() + RUNTIME_RETRY_US;
    if (!s_sr.failing) {
        s_sr.failing = true;
        ESP_LOGW(TAG, "stock settings write failed: %s", esp_err_to_name(err));
        pd_log_event(PD_LOG_WARN, "Stock settings not saved, retrying");
    }
}

/**
 * Writes the zero record of a stock Touch energy reset. The RAM total and the published value already read zero, so a
 * failed write only delays durability and is retried; the accumulator keeps counting from its new baseline. Owner task
 * only.
 */
static void energy_reset_flush(void)
{
    pwr_write_plan_t plan; /* Reset plan (value zero). */
    bool ok;               /* True after the commit. */

    if (!s_er.pending || esp_timer_get_time() < s_er.retry_us) {
        return;
    }
    plan = pwr_persist_energy_reset_plan(&s_ps);
    ok = nvs_write_plan(&plan);
    pwr_persist_complete(&s_ps, &plan, ok, esp_timer_get_time()); /* No second accumulator reset: it keeps counting. */
    if (ok) {
        s_er.pending = false;
        s_er.failing = false;
        pd_log_event(PD_LOG_INFO, "Energy total reset");
        return;
    }
    s_er.retry_us = esp_timer_get_time() + RUNTIME_RETRY_US;
    if (!s_er.failing) {
        s_er.failing = true;
        ESP_LOGW(TAG, "energy reset record not saved; retrying");
        pd_log_event(PD_LOG_ERROR, "Energy reset not saved, retrying");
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
            s_sr.pending = false; /* A successful save wrote the whole record, so an earlier failure is durable too. */
            s_sr.failing = false;
        } else if (fx->settings_stock) {
            /* A failed stock write must not roll the accepted value back: the store takes it in RAM and marks the record
             * dirty, so a later sparse save builds on it and the retry writes it. */
            if (save_settings(&fx->settings, fx->settings_kind, false)) {
                s_sr.pending = true;
                s_sr.retry_us = esp_timer_get_time() + RUNTIME_RETRY_US;
            }
        }
        /* Whatever the store holds now is the truth: it drops a failed native change and takes a sibling field that the
         * API changed. A failed stock save already put its accepted value there. */
        reconcile_settings(true);
    }
    if (fx->runtime_save) {
        runtime_request(&s_l); /* The checkpoint bytes are captured after RAM and GPIO application. */
    }
    if (fx->profile_reset) {
        pwr_protect_profile_reset(&s_p);
    }
    if (fx->energy_reset_touch) {
        /* Stock cmd 5: the one live RAM total reads zero at once, so every client sees it before the record write. The
         * zero record is queued; a failed write delays durability only, and the accumulator keeps counting. */
        pwr_energy_reset(&s_m.energy);
        pwr_meter_publish_energy(&s_m);
        s_er.pending = true;
        s_er.failing = false;
        s_er.retry_us = now;
    }
    if (fx->energy_reset) {
        pwr_write_plan_t plan = pwr_persist_energy_reset_plan(&s_ps); /* Reset plan (value zero). */
        bool ok = nvs_write_plan(&plan);                              /* True after the commit. */

        pwr_persist_complete_energy_reset(&s_ps, &s_m.energy, ok, now);
        pwr_meter_publish_energy(&s_m);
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
/** Wakes the owner task. Any task. */
static void wake_owner(void);

/** Status builder identity: the stock keeps one station-IP cache per builder. */
typedef enum {
    PWR_STATUS_ENOW = 0, /**< The cmd-1 ESP-NOW reply builder. */
    PWR_STATUS_HTTP      /**< The GET /get_power builder. */
} pwr_status_builder_t;

/** Reserves a free applied-result ticket. The caller holds s_ingress_lock. */
static bool ticket_reserve_locked(uint16_t *ticket, uint32_t *generation)
{
    unsigned i; /* Ticket index. */

    for (i = 0; i < PWR_INGRESS_DEPTH; i++) {
        if (!s_tickets[i].in_use) {
            s_tickets[i].in_use = true;
            s_tickets[i].done = false;
            s_tickets[i].result = -1;
            *ticket = (uint16_t)i;
            *generation = s_tickets[i].generation;
            return true;
        }
    }
    return false;
}

/** Releases a ticket after its waiter read the result, or after a stale item. */
static void ticket_release(uint16_t ticket, uint32_t generation)
{
    if (ticket >= PWR_INGRESS_DEPTH) {
        return;
    }
    xSemaphoreTake(s_ingress_lock, portMAX_DELAY);
    if (s_tickets[ticket].generation == generation) {
        s_tickets[ticket].in_use = false;
        s_tickets[ticket].done = false;
        s_tickets[ticket].generation++;
    }
    xSemaphoreGive(s_ingress_lock);
}

/** Completes one command ticket with the stock handler result. Owner task only. */
static void ticket_complete(uint16_t ticket, uint32_t generation, int result)
{
    if (ticket >= PWR_INGRESS_DEPTH) {
        return;
    }
    xSemaphoreTake(s_ingress_lock, portMAX_DELAY);
    if (s_tickets[ticket].generation == generation && s_tickets[ticket].in_use) {
        s_tickets[ticket].result = result;
        s_tickets[ticket].done = true;
    }
    xSemaphoreGive(s_ingress_lock);
}

/** Completes one status barrier ticket with its 67 bytes. Owner task only. */
static void ticket_complete_status(uint16_t ticket, uint32_t generation,
                                   const uint8_t frame[PWR_TOUCH_STATUS_FRAME])
{
    if (ticket >= PWR_INGRESS_DEPTH) {
        return;
    }
    xSemaphoreTake(s_ingress_lock, portMAX_DELAY);
    if (s_tickets[ticket].generation == generation && s_tickets[ticket].in_use) {
        memcpy(s_tickets[ticket].status, frame, PWR_TOUCH_STATUS_FRAME);
        s_tickets[ticket].result = 0;
        s_tickets[ticket].done = true;
    }
    xSemaphoreGive(s_ingress_lock);
}

/** Pops the oldest ingress item. Returns false when the ingress is empty. Owner task only. */
static bool ingress_pop(pwr_ingress_item_t *out)
{
    bool have = false; /* True when an item was copied. */

    xSemaphoreTake(s_ingress_lock, portMAX_DELAY);
    if (s_ingress_count > 0) {
        *out = s_ingress[s_ingress_head];
        s_ingress_head = (uint8_t)((s_ingress_head + 1u) % PWR_INGRESS_DEPTH);
        s_ingress_count--;
        xSemaphoreGive(s_ingress_space); /* One slot is free: wake a receive callback that waits for capacity. */
        have = true;
    }
    xSemaphoreGive(s_ingress_lock);
    return have;
}

/** Returns true while an ingress item or a duration write waits. Any task. */
static bool ingress_pending(void)
{
    bool any; /* True when something waits. */

    if (s_ingress_lock == NULL) {
        return false;
    }
    xSemaphoreTake(s_ingress_lock, portMAX_DELAY);
    any = s_ingress_count > 0 || s_dur_count > 0;
    xSemaphoreGive(s_ingress_lock);
    return any;
}

/** Publishes one HTTP item with a ticket. Returns false when the ingress or the ticket pool is full. */
static bool ingress_push_http(const uint8_t *frame, size_t available, uint8_t frame_len, int64_t arrival_us,
                              uint16_t *ticket, uint32_t *generation)
{
    pwr_ingress_item_t *it; /* Target slot. */
    bool ok = false;        /* True when the item was published. */

    xSemaphoreTake(s_ingress_lock, portMAX_DELAY);
    if (s_ingress_count < PWR_INGRESS_DEPTH && ticket_reserve_locked(ticket, generation)) {
        it = &s_ingress[(s_ingress_head + s_ingress_count) % PWR_INGRESS_DEPTH];
        memset(it, 0, sizeof(*it));
        it->kind = PWR_INGRESS_HTTP_FRAME;
        it->sequence = ++s_ingress_next_seq;
        it->epoch = atomic_load(&s_epoch_pub);
        it->arrival_us = arrival_us;
        it->ticket = *ticket;
        it->ticket_generation = *generation;
        it->length = (uint16_t)available;
        it->frame_len = frame_len;
        memcpy(it->bytes, frame, available);
        s_ingress_count++;
        ok = true;
    }
    xSemaphoreGive(s_ingress_lock);
    if (ok) {
        wake_owner();
    }
    return ok;
}

/** Publishes one status barrier with a ticket. Returns false when the ingress or the ticket pool is full. */
static bool ingress_push_status(int64_t arrival_us, uint16_t *ticket, uint32_t *generation)
{
    pwr_ingress_item_t *it; /* Target slot. */
    bool ok = false;        /* True when the barrier was published. */

    xSemaphoreTake(s_ingress_lock, portMAX_DELAY);
    if (s_ingress_count < PWR_INGRESS_DEPTH && ticket_reserve_locked(ticket, generation)) {
        it = &s_ingress[(s_ingress_head + s_ingress_count) % PWR_INGRESS_DEPTH];
        memset(it, 0, sizeof(*it));
        it->kind = PWR_INGRESS_HTTP_STATUS;
        it->sequence = ++s_ingress_next_seq;
        it->epoch = atomic_load(&s_epoch_pub);
        it->arrival_us = arrival_us;
        it->ticket = *ticket;
        it->ticket_generation = *generation;
        s_ingress_count++;
        ok = true;
    }
    xSemaphoreGive(s_ingress_lock);
    if (ok) {
        wake_owner();
    }
    return ok;
}

/**
 * Waits for the applied result of one ticket and releases it. No command deadline and no fixed waiter limit apply: an
 * admitted Touch item is never dropped for being late. Returns -1 when the owner stopped before it applied the item.
 */
static int ticket_wait(uint16_t ticket, uint32_t generation, uint8_t *status_out)
{
    for (;;) {
        bool done = false; /* True when the owner completed the ticket. */
        int result = -1;   /* Stock handler result. */

        xSemaphoreTake(s_ingress_lock, portMAX_DELAY);
        if (s_tickets[ticket].generation == generation && s_tickets[ticket].done) {
            done = true;
            result = s_tickets[ticket].result;
            if (status_out != NULL) {
                memcpy(status_out, s_tickets[ticket].status, PWR_TOUCH_STATUS_FRAME);
            }
        }
        xSemaphoreGive(s_ingress_lock);
        if (done) {
            ticket_release(ticket, generation);
            return result;
        }
        if (!s_ready) {
            ticket_release(ticket, generation);
            return -1;
        }
        vTaskDelay(pdMS_TO_TICKS(WAIT_POLL_MS));
    }
}

/** Applies the adapter's own owner effects: the publish flag and the diagnostic. Owner task only. */
static void touch_adapter_fx(pwr_touch_owner_fx_t *fx, int64_t now)
{
    if (fx->publish) {
        s_publish = true;
    }
    pwr_touch_log_diag(&fx->diag, now);
}

/** Applies the credentials of a cmd 8 frame. Empty or unterminated strings change nothing and are not a new refusal. */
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
    if (pd_settings_replace_wifi(ssid, password, &applied) != ESP_OK) {
        pd_log_event(PD_LOG_WARN, "Touch Wi-Fi credentials were not applied");
    }
    memset(password, 0, sizeof(password)); /* The password never stays in owner storage after the call. */
}

/**
 * Starts the network application of one raw link record: the credentials replace the saved network, and the record's
 * last byte is the station channel. The link-up reply waits for the asynchronous driver result; the owner never waits.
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
    (void)pd_settings_replace_wifi(ssid, password, &applied); /* Changed credentials replace a saved network. */
    s_rec_gen++;
    s_rec.generation = s_rec_gen;
    s_rec.pending = true;
    pd_net_touch_record_apply(s_rec.generation, ssid, password, channel); /* The network owner needs the password. */
    memset(password, 0, sizeof(password)); /* The password never stays in owner storage after the call. */
    pd_log_event(PD_LOG_INFO, "Touch link record accepted, applying its network");
}

/** Completes a pending record application once the network owner published its driver result. Owner task only. */
static void touch_record_poll(void)
{
    pwr_touch_owner_fx_t fx; /* Effects of the completion. */
    int64_t now;             /* Time of the completion. */

    if (!s_rec.pending) {
        return;
    }
    pd_net_touch_status(&s_record_net);
    if (!s_record_net.record_done || s_record_net.record_generation != s_rec.generation) {
        return;
    }
    s_rec.pending = false;
    now = esp_timer_get_time();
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
 * Maps one decoded HTTP command to a stock owner action. Returns the stock handler result: 0 for an accepted value or
 * an ignored no-op, -1 for a bad length, index, or value. The AA frame itself passed pwr_touch_decode_dispatch.
 */
static int touch_http_action(const uint8_t *frame, const pwr_touch_command_t *cmd, int64_t arrival_us,
                             pwr_touch_action_t *out)
{
    uint8_t sel; /* Selector or index. */
    uint8_t val; /* Raw value. */

    memset(out, 0, sizeof(*out));
    out->kind = PWR_TOUCH_ACT_NONE;
    out->arrival_us = arrival_us;
    switch (cmd->cmd) {
    case 2:
        if (cmd->n != 2) {
            return -1;
        }
        sel = frame[3];
        val = frame[4];
        if (sel == 2) {
            out->kind = PWR_TOUCH_ACT_CD_CONTROL; /* Any byte value; a value above 3 is an ignored success. */
            out->value = val;
            return 0;
        }
        if (val > 1) {
            return -1; /* Every selector other than 2 refuses a value above 1 before any side effect. */
        }
        switch (sel) {
        case 0:
            out->kind = PWR_TOUCH_ACT_RELAY;
            break;
        case 1:
            out->kind = PWR_TOUCH_ACT_AUTO_OFF;
            break;
        case 3:
            out->kind = PWR_TOUCH_ACT_USB1;
            break;
        case 4:
            out->kind = PWR_TOUCH_ACT_FOLLOW;
            break;
        default:
            return 0; /* Selectors above 4 do nothing and answer 0. */
        }
        out->on = val != 0;
        return 0;
    case 3:
        if (cmd->n != 2 || frame[3] > 1) {
            return -1;
        }
        out->kind = PWR_TOUCH_ACT_LIMIT;
        out->selector = frame[3];
        out->value = frame[4]; /* Raw byte, no range check. */
        return 0;
    case 4:
        if (cmd->n != 4) {
            return -1;
        }
        out->kind = PWR_TOUCH_ACT_DURATION;
        out->seconds = (uint32_t)frame[3] | ((uint32_t)frame[4] << 8) | ((uint32_t)frame[5] << 16) |
                       ((uint32_t)frame[6] << 24);
        return 0;
    case 5:
        if (cmd->frame_len != PWR_TOUCH_FRAME_OVERHEAD) {
            return -1; /* The stock checks the real frame length, not the declared payload length. */
        }
        out->kind = PWR_TOUCH_ACT_ENERGY_RESET;
        return 0;
    case 8:
        if (cmd->n != PWR_TOUCH_CRED_LEN) {
            return -1;
        }
        out->kind = PWR_TOUCH_ACT_CREDENTIALS;
        memcpy(out->record, frame + 3, PWR_TOUCH_CRED_LEN);
        return 0;
    default:
        return -1;
    }
}

/** Applies one decoded adapter action (ESP-NOW path): no deadline, no native follow side effect. Owner task only. */
static void touch_apply_action(pwr_touch_owner_fx_t *fx, uint32_t epoch, int64_t now)
{
    pwr_effects_t efx; /* Effects of the action. */

    if (!fx->has_action) {
        return;
    }
    memset(&efx, 0, sizeof(efx));
    (void)pwr_logic_touch_action(&s_l, &fx->action, epoch, now, &efx);
    apply_fx(&efx, esp_timer_get_time());
    if (fx->action.kind == PWR_TOUCH_ACT_RECORD) {
        touch_record_apply(&fx->action);
    } else if (fx->action.kind == PWR_TOUCH_ACT_CREDENTIALS) {
        touch_credentials_cmd8(&fx->action);
    }
    fx->has_action = false;
}

/** Applies one ingress item in arrival order. Owner task only. */
static void ingress_run_item(const pwr_ingress_item_t *it)
{
    pwr_touch_owner_fx_t tfx;          /* Adapter effects. */
    pwr_effects_t fx;                  /* Logic effects. */
    pwr_touch_action_t action;         /* Mapped HTTP action. */
    pwr_touch_command_t cmd;           /* Decoded HTTP command. */
    pwr_touch_status_t status;         /* Status source of a barrier. */
    uint8_t frame[PWR_TOUCH_STATUS_FRAME]; /* Barrier output. */
    int result = 0;                    /* Stock handler result of the item. */
    int64_t now;                       /* Time of the application. */

    safety_pass(NULL); /* The safety pass runs before every Touch mutation. */
    now = esp_timer_get_time();
    memset(&tfx, 0, sizeof(tfx));
    switch (it->kind) {
    case PWR_INGRESS_RX:
        memset(&s_rx_view, 0, sizeof(s_rx_view));
        memcpy(s_rx_view.source, it->source, sizeof(s_rx_view.source));
        memcpy(s_rx_view.destination, it->destination, sizeof(s_rx_view.destination));
        s_rx_view.channel = it->channel;
        s_rx_view.rssi = it->rssi;
        s_rx_view.length = it->length;
        s_rx_view.arrival_us = it->arrival_us;
        s_rx_view.generation = it->generation;
        memcpy(s_rx_view.data, it->bytes,
               it->length <= sizeof(s_rx_view.data) ? it->length : sizeof(s_rx_view.data));
        pwr_touch_handle_rx(&s_rx_view, now, &tfx);
        touch_adapter_fx(&tfx, now);
        if (tfx.poll_status) {
            touch_queue_status(PWR_STATUS_ENOW); /* The status is captured at dispatch, before any later command. */
        }
        touch_apply_action(&tfx, it->epoch, now);
        break;
    case PWR_INGRESS_HTTP_FRAME:
        pwr_touch_handle_http_contact(it->arrival_us, now, &tfx); /* An HTTP contact, not link presence. */
        touch_adapter_fx(&tfx, now);
        memset(&cmd, 0, sizeof(cmd));
        if (pwr_touch_decode_dispatch(it->bytes, sizeof(it->bytes), it->frame_len, true, &cmd) < 0) {
            result = -1; /* The same shape that admission refused: pwr_failed with no mutation. */
            break;
        }
        memset(&action, 0, sizeof(action));
        result = touch_http_action(it->bytes, &cmd, it->arrival_us, &action);
        if (result == 0 && action.kind != PWR_TOUCH_ACT_NONE) {
            memset(&fx, 0, sizeof(fx));
            result = pwr_logic_touch_action(&s_l, &action, it->epoch, now, &fx);
            apply_fx(&fx, esp_timer_get_time());
            if (action.kind == PWR_TOUCH_ACT_CREDENTIALS) {
                touch_credentials_cmd8(&action); /* An ignored application is still a stock 0. */
            }
        }
        s_publish = true;
        break;
    case PWR_INGRESS_HTTP_STATUS:
        pwr_touch_handle_http_contact(it->arrival_us, now, &tfx);
        touch_adapter_fx(&tfx, now);
        touch_build_status(PWR_STATUS_HTTP, &status);
        memset(frame, 0, sizeof(frame));
        if (pwr_touch_encode_status(&status, frame, sizeof(frame)) != PWR_TOUCH_STATUS_FRAME) {
            memset(frame, 0, sizeof(frame)); /* The encoder writes 67 bytes for this capacity; keep the response binary. */
        }
        ticket_complete_status(it->ticket, it->ticket_generation, frame);
        return;
    default:
        break;
    }
    if (it->ticket != PWR_TICKET_NONE) {
        ticket_complete(it->ticket, it->ticket_generation, result);
    }
}

/** Applies pending explicit countdown duration writes in arrival order. Owner task only. */
static void drain_duration_writes(void)
{
    uint32_t values[PWR_DURATIONQ_DEPTH]; /* Copy of the pending writes. */
    uint8_t n;                            /* Number of pending writes. */
    uint8_t i;                            /* Write index. */

    if (s_ingress_lock == NULL) {
        return;
    }
    xSemaphoreTake(s_ingress_lock, portMAX_DELAY);
    n = s_dur_count;
    for (i = 0; i < n; i++) {
        values[i] = s_dur_values[(s_dur_head + i) % PWR_DURATIONQ_DEPTH];
    }
    s_dur_head = 0;
    s_dur_count = 0;
    xSemaphoreGive(s_ingress_lock);
    for (i = 0; i < n; i++) {
        pwr_effects_t fx; /* Effects of the write. */

        memset(&fx, 0, sizeof(fx));
        pwr_logic_countdown_duration(&s_l, values[i], &fx); /* Duration and time left, also for the same value. */
        fx.runtime_save = true;
        apply_fx(&fx, esp_timer_get_time());
    }
}

/** Starts the adapter once after NETWORK_READY, runs the due link timers, and applies a bounded number of items. */
static void touch_service(void)
{
    int64_t now = esp_timer_get_time(); /* Time of the service. */
    int budget = TOUCH_RX_BUDGET;       /* Items left for this iteration. */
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
    touch_adapter_fx(&s_tfx, now);
    touch_apply_action(&s_tfx, s_hub_epoch, now);
    touch_record_poll();
    if (atomic_exchange(&s_http_seen, false)) {
        now = esp_timer_get_time();
        memset(&s_tfx, 0, sizeof(s_tfx));
        pwr_touch_handle_http_contact(now, now, &s_tfx); /* A GET /get_power contact, taken from a flag. */
        touch_adapter_fx(&s_tfx, now);
        s_publish = true;
    }
    while (budget-- > 0 && ingress_pop(&s_item)) {
        ingress_run_item(&s_item);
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

    touch_adapter_fx(&s_tfx, esp_timer_get_time());
    touch_apply_action(&s_tfx, s_hub_epoch, esp_timer_get_time());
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
    touch_apply_action(&s_tfx, s_hub_epoch, esp_timer_get_time());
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
    emergency_import(); /* A requested emergency goes before this command. */
    res = pwr_logic_command(&s_l, cmd, now, &fx);
    apply_fx(&fx, now);
    emergency_ack();
    if (res.status == 200 && cmd->kind == PWR_CMD_TOUCH_BIND_START) {
        res = touch_exec_bind();
    } else if (res.status == 200 && cmd->kind == PWR_CMD_TOUCH_UNBIND) {
        res = touch_exec_unbind();
    }
    if (pwr_command_commit_first(res, &fx)) {
        flush_persist(); /* An off change commits before the result returns. */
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
        touch_adapter_fx(&s_tfx, now);
        touch_apply_action(&s_tfx, s_hub_epoch, now);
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
    refresh_station_ip(); /* One station-IP value in the owner record, read once per iteration. */
    reconcile_settings(false);
    drain_duration_writes(); /* Explicit duration writes apply before this iteration's Touch items. */
    safety_pass(NULL);
    touch_service(); /* Bounded: link timers, record completion, and at most TOUCH_RX_BUDGET items. */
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
    energy_reset_flush(); /* The queued zero record writes after the meter update that follows its RAM reset. */
    flush_persist();
    runtime_flush();
    settings_retry_flush();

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
    pwr_meter_publish_energy(&s_m);
    apply_fx(&s_l.boot_effects, now); /* Boot policy: restoring the old state writes no record. */
    if (s_l.lockout) {
        pd_log_event(PD_LOG_WARN, "Protection lockout is active: the relay stays off until it is switched on explicitly");
    }
    s_next_heap_log_us = now + HEAP_LOG_PERIOD_US;
    publish_snapshot(true);
    pwr_button_start();
    pwr_indicator_start(); /* After the first snapshot, so that the first frame shows the boot state (a lockout shows red). */
    pwr_indicator_update(&s_snap, esp_timer_get_time());
    ESP_LOGI(TAG, "owner started: relay %s, lockout %s", s_l.relay ? "on" : "off", s_l.lockout ? "yes" : "no");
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

    if (ingress_pending()) {
        return 1; /* An admitted Touch item or duration write waits beyond this iteration's budget. */
    }
    if (atomic_load(&s_http_seen)) {
        return 1; /* A GET /get_power contact waits for the owner. */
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
    s_ingress_lock = xSemaphoreCreateMutex();
    s_ingress_space = xSemaphoreCreateBinary();
    s_ack = xSemaphoreCreateBinary();
    if (s_hub_lock == NULL || s_snap_lock == NULL || s_gate_lock == NULL || s_ingress_lock == NULL ||
        s_ingress_space == NULL || s_ack == NULL) {
        ESP_LOGE(TAG, "cannot create the owner locks, outputs stay off");
        return ESP_ERR_NO_MEM;
    }
    memset(&s_snap, 0, sizeof(s_snap));
    memset(s_ingress, 0, sizeof(s_ingress));
    memset(s_tickets, 0, sizeof(s_tickets));
    s_ingress_head = 0;
    s_ingress_count = 0;
    s_ingress_next_seq = 0;
    s_dur_head = 0;
    s_dur_count = 0;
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
    /* The one ingress and its space signal are created with the owner. */
    return s_ingress_lock != NULL && s_ingress_space != NULL ? ESP_OK : ESP_ERR_NO_MEM;
}

void pwr_control_touch_rx_drop(void)
{
    atomic_fetch_add(&s_rx_dropped, 1u);
}

esp_err_t pwr_control_touch_rx(const pwr_touch_rx_t *rx)
{
    pwr_ingress_item_t *it; /* Target slot. */
    bool ok = false;        /* True when the message was published. */
    int64_t deadline;       /* End of the stock receive budget. */

    if (s_ingress_lock == NULL || s_ingress_space == NULL || rx == NULL || rx->length > PWR_TOUCH_MAX_MSG ||
        rx->length > PWR_INGRESS_BACKING) {
        atomic_fetch_add(&s_rx_dropped, 1u);
        return ESP_ERR_INVALID_STATE;
    }
    memset(&s_cb_item, 0, sizeof(s_cb_item)); /* The callback copies only owned storage, and spares its own stack. */
    s_cb_item.kind = PWR_INGRESS_RX;
    s_cb_item.epoch = atomic_load(&s_epoch_pub);
    s_cb_item.arrival_us = rx->arrival_us;
    memcpy(s_cb_item.source, rx->source, sizeof(s_cb_item.source));
    memcpy(s_cb_item.destination, rx->destination, sizeof(s_cb_item.destination));
    s_cb_item.channel = rx->channel;
    s_cb_item.rssi = rx->rssi;
    s_cb_item.generation = rx->generation;
    s_cb_item.length = rx->length;
    memcpy(s_cb_item.bytes, rx->data, rx->length);
    /* The stock waits up to 51 ms for a receive-queue slot and then drops the new message. The callback runs in the
     * Wi-Fi task, so the wait is bounded, and no lock is held while it waits for a slot. */
    deadline = esp_timer_get_time() + (int64_t)PWR_INGRESS_WAIT_MS * 1000;
    while (!ok) {
        int64_t left = deadline - esp_timer_get_time(); /* Remaining receive budget, in microseconds. */
        uint32_t ticks;                                 /* Remaining budget in ticks, at least one. */

        if (left <= 0) {
            break;
        }
        ticks = pdMS_TO_TICKS((uint32_t)((left + 999) / 1000));
        if (ticks == 0) {
            ticks = 1;
        }
        if (xSemaphoreTake(s_ingress_lock, ticks) != pdTRUE) {
            break;
        }
        if (s_ingress_count < PWR_INGRESS_DEPTH) {
            it = &s_ingress[(s_ingress_head + s_ingress_count) % PWR_INGRESS_DEPTH];
            s_cb_item.sequence = ++s_ingress_next_seq;
            s_cb_item.ticket = PWR_TICKET_NONE;
            s_cb_item.ticket_generation = 0;
            s_cb_item.frame_len = 0;
            *it = s_cb_item;
            s_ingress_count++;
            ok = true;
            xSemaphoreGive(s_ingress_lock);
            break;
        }
        xSemaphoreGive(s_ingress_lock);
        left = deadline - esp_timer_get_time();
        if (left <= 0) {
            break;
        }
        ticks = pdMS_TO_TICKS((uint32_t)((left + 999) / 1000));
        if (ticks == 0) {
            ticks = 1;
        }
        (void)xSemaphoreTake(s_ingress_space, ticks); /* Full: wait for the owner to free a slot, without the lock. */
    }
    if (!ok) {
        atomic_fetch_add(&s_rx_dropped, 1u); /* The budget ended: the new message is dropped, the older ones stay. */
        return ESP_ERR_NO_MEM;
    }
    wake_owner();
    return ESP_OK;
}

int pwr_control_touch_http_frame(const uint8_t *frame, size_t content_len)
{
    static uint8_t backing[PWR_INGRESS_BACKING]; /* Zero-padded staging area of the one HTTP server task. */
    pwr_touch_command_t cmd;                     /* Admission decode. */
    uint16_t ticket = PWR_TICKET_NONE;           /* Completion ticket. */
    uint32_t generation = 0;                     /* Ticket generation. */
    size_t available;                            /* Bytes copied from the request. */

    if (frame == NULL || content_len == 0) {
        return -1;
    }
    available = content_len < sizeof(backing) ? content_len : sizeof(backing);
    memset(backing, 0, sizeof(backing)); /* The stock reads the whole body into a zeroed buffer. */
    memcpy(backing, frame, available);
    memset(&cmd, 0, sizeof(cmd));
    /* Independent lengths: the logical frame is content_len & 0xff, the backing area is the whole staging buffer. */
    if (pwr_touch_decode_dispatch(backing, sizeof(backing), (uint8_t)content_len, true, &cmd) < 0) {
        return -1; /* Head, tail, CRC, or a command without an HTTP handler: pwr_failed without an owner call. */
    }
    for (;;) {
        if (!s_ready) {
            return -1; /* The owner does not run: the stock command table never initialized. */
        }
        if (ingress_push_http(backing, available, (uint8_t)content_len, esp_timer_get_time(), &ticket,
                              &generation)) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(WAIT_POLL_MS)); /* Wait for a slot instead of failing a valid command. */
    }
    return ticket_wait(ticket, generation, NULL);
}

void pwr_control_touch_status(uint8_t out[PWR_TOUCH_STATUS_FRAME])
{
    pwr_touch_status_t status;          /* Zero source of the fallback frame. */
    uint16_t ticket = PWR_TICKET_NONE;  /* Barrier ticket. */
    uint32_t generation = 0;            /* Ticket generation. */

    if (out == NULL) {
        return;
    }
    memset(out, 0, PWR_TOUCH_STATUS_FRAME);
    if (!s_ready || s_ingress_lock == NULL) {
        memset(&status, 0, sizeof(status));
        (void)pwr_touch_encode_status(&status, out, PWR_TOUCH_STATUS_FRAME); /* Binary default, never an error page. */
        return;
    }
    for (;;) {
        if (!s_ready) {
            memset(&status, 0, sizeof(status));
            (void)pwr_touch_encode_status(&status, out, PWR_TOUCH_STATUS_FRAME);
            return;
        }
        if (ingress_push_status(esp_timer_get_time(), &ticket, &generation)) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(WAIT_POLL_MS));
    }
    if (ticket_wait(ticket, generation, out) != 0) {
        memset(&status, 0, sizeof(status));
        (void)pwr_touch_encode_status(&status, out, PWR_TOUCH_STATUS_FRAME); /* The owner stopped before the barrier. */
    }
}

void pwr_control_countdown_duration_written(uint32_t seconds)
{
    bool pushed = false; /* True when the write was recorded. */

    if (s_ingress_lock == NULL || (s_task != NULL && xTaskGetCurrentTaskHandle() == s_task)) {
        return; /* The owner's own save already applied the same duration; another task's write must echo back. */
    }
    xSemaphoreTake(s_ingress_lock, portMAX_DELAY);
    if (s_dur_count < PWR_DURATIONQ_DEPTH) {
        s_dur_values[(s_dur_head + s_dur_count) % PWR_DURATIONQ_DEPTH] = seconds;
        s_dur_count++;
        pushed = true;
    } else {
        /* Full: replace the newest pending value, so the last write still wins in arrival order. */
        s_dur_values[(s_dur_head + s_dur_count - 1u) % PWR_DURATIONQ_DEPTH] = seconds;
        pushed = true;
    }
    xSemaphoreGive(s_ingress_lock);
    if (pushed) {
        wake_owner();
    }
}

void pwr_control_touch_http_seen(void)
{
    atomic_store(&s_http_seen, true); /* Consumed by the Touch service; a GET never waits for a queue slot. */
    wake_owner();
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
        (void)pwr_control_command_async(PWR_CMD_TOUCH_UNBIND, PWR_SRC_BUTTON, false, 0);
        break;
    case PWR_TOUCH_HELLO:
        break; /* An active hello round ignores bind event 0. */
    case PWR_TOUCH_DISABLED:
    case PWR_TOUCH_BINDING:
    default:
        (void)pwr_control_command_async(PWR_CMD_TOUCH_BIND_START, PWR_SRC_BUTTON, false, 0);
        break;
    }
}

void pd_power_countdown_duration_written(uint32_t seconds)
{
    pwr_control_countdown_duration_written(seconds); /* One producer seam: the settings store calls the shared hook. */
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
