/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Touch ESP-NOW adapter. See pwr_touch.h.
 * Owner: PWR integration.
 */
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_now.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs.h"

#include "pd.h"
#include "pwr_control.h"
#include "pwr_touch.h"

/** Log tag of the adapter. */
static const char *TAG = "pwr_touch";

/** NVS namespace of this firmware. */
#define NVS_NS "psfw"
/** NVS key of the Touch peer record (versioned blob of PWR_TOUCH_RECORD_LEN bytes). */
#define KEY_PEER "touch_peer"
/** Largest number of completion events one dispatch handles. */
#define FOLLOWUP_MAX 8
/** Minimum time between two serial or event-log lines of one diagnostic class, in microseconds. */
#define DIAG_THROTTLE_US 5000000LL
/** Number of diagnostic reason classes, including the terminal duplicate reason. */
#define DIAG_CLASSES (PWR_TOUCH_REASON_DUPLICATE + 1)
/** Number of transmissions of the owner that may wait for the single send slot. */
#define TXQ_DEPTH 6

/** ESP-NOW primary master key of the Touch vendor link. Fixed by the stock firmware. */
static const uint8_t k_pmk[ESP_NOW_KEY_LEN] = {0x70, 0x6d, 0x6b, 0x5f, 0x70, 0x61, 0x6e, 0x64, 0x61, 0x5f, 0x70, 0x6f, 0x77, 0x65, 0x72, 0x00};
/** ESP-NOW local master key of the Touch vendor link. Fixed by the stock firmware. */
static const uint8_t k_lmk[ESP_NOW_KEY_LEN] = {0x6c, 0x6d, 0x6b, 0x5f, 0x70, 0x61, 0x6e, 0x64, 0x61, 0x5f, 0x70, 0x6f, 0x77, 0x65, 0x72, 0x00};
/** Broadcast address of the discovery advertisement. */
static const uint8_t k_broadcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

/** One completion event that an applied effect produced. */
typedef struct {
    pwr_touch_done_kind_t done; /**< Effect kind. */
    bool ok;                    /**< True when the effect succeeded. */
    uint32_t generation;        /**< Generation the effect carried. */
} followup_t;

/** One owner transmission waiting for the single send slot. The item fits the largest encoded outgoing frame. */
typedef struct {
    uint8_t bytes[PWR_TOUCH_TX_MAX]; /**< Complete envelope. */
    uint16_t len;                     /**< Envelope length. */
} tx_item_t;

/** The queue item fits the advertisement and a status frame through the message encoder. */
_Static_assert(PWR_TOUCH_TX_MAX >= PWR_TOUCH_ENV_LEN + PWR_TOUCH_ADVERT_BODY, "tx item fits the advertisement");
_Static_assert(PWR_TOUCH_TX_MAX >= PWR_TOUCH_ENV_LEN + PWR_TOUCH_STATUS_FRAME, "tx item fits a status frame");

/** Shared encode buffer of the owner transmission and the status reply (owner task only). The two encodes run
 * one after the other, never nested, so one buffer serves both. */
static uint8_t s_enc[PWR_TOUCH_TX_MAX];
/** Link logic state (owner task only). */
static pwr_touch_logic_t s_logic;
/** Input event scratch (owner task only). Kept static to spare the owner stack. */
static pwr_touch_input_t s_in;
/** Effects scratch (owner task only). Kept static to spare the owner stack. */
static pwr_touch_effects_t s_fx;
/** True after a successful pwr_touch_start() (owner task only). */
static bool s_started;
/** True after the link logic holds a state, also when the ESP-NOW start failed: the HTTP path uses it. */
static bool s_logic_ready;
/** True after the command tables initialized, independent of the radio result. */
static bool s_commands_ready;
/** True while an OTA upload holds every transmission (owner task only). */
static bool s_tx_hold;
/** True when pwr_touch_start() failed, so the snapshot reports a transport error (owner task only). */
static bool s_start_failed;
/** True after esp_now_init() succeeded (owner task only). */
static bool s_now_ready;
/** True while the broadcast peer is installed in ESP-NOW (owner task only). */
static bool s_bcast_installed;
/** True while the encrypted Touch peer in s_peer_installed_addr is installed in ESP-NOW (owner task only). */
static bool s_peer_installed;
/** Address of the installed encrypted Touch peer (owner task only). */
static uint8_t s_peer_installed_addr[6];
/** Wi-Fi driver restart count that the installed peers belong to (owner task only). */
static uint32_t s_driver_gen_seen;
/** True after an ESP-NOW restart failed and was logged, so a retry on every owner step logs once (owner task only). */
static bool s_now_restart_failing;
/** Last network status fed to the logic (owner task only). */
static pwr_touch_net_t s_net;
/** True when s_net holds a status (owner task only). */
static bool s_have_net;
/** Generation of the latest link session, read by the receive callback. */
static atomic_uint s_cb_gen;
/** Count of failed transmissions (owner task only). */
static uint32_t s_tx_fail;
/** Count of owner transmissions dropped because the queue was full (owner task only). */
static uint32_t s_tx_dropped;
/** Count of failed status-reply attempts (owner task only). */
static uint32_t s_tx_retries;
/** Time of the last line per diagnostic class: serial (owner task only). */
static int64_t s_diag_serial_us[DIAG_CLASSES];
/** Time of the last event-log notice per diagnostic class (owner task only). */
static int64_t s_diag_event_us[DIAG_CLASSES];
/** Count of messages that reached the receive callback, valid or not (read by the owner for the bind log). */
static atomic_uint s_cb_total;
/** Callback count at the start of the current bind window (owner task only). */
static unsigned s_bind_cb_base;
/** True while a bind window is being counted (owner task only). */
static bool s_bind_counting;
/** Time of the last bind-window frame count line (owner task only). */
static int64_t s_bind_count_log_us;

/** Owner transmissions waiting for the send slot (owner task only). */
static tx_item_t s_txq[TXQ_DEPTH];
/** Read position of s_txq (owner task only). */
static uint8_t s_txq_head;
/** Number of items in s_txq (owner task only). */
static uint8_t s_txq_count;
/** The one in-flight envelope (owner task only; the callback only reads the flags). */
static uint8_t s_inflight[PWR_TOUCH_MAX_MSG];
/** Length of s_inflight (owner task only). */
static uint16_t s_inflight_len;
/** True when a failed s_inflight send is retried with the 5 s backoff (owner task only). */
static bool s_inflight_retryable;
/** True while the in-flight send is itself a retry (owner task only). */
static bool s_inflight_is_retry;
/** True while an ESP-NOW send waits for its completion callback. */
static atomic_bool s_tx_busy;
/** Completion result of the in-flight send: -1 none, 0 success, 1 failure. */
static atomic_int s_send_status;
/** Status-reply retry state (owner task only). Attempts, arming, and backoff live in the pure logic. */
static pwr_touch_retry_t s_retry;
/** Retry envelope (owner task only). */
static uint8_t s_retry_frame[PWR_TOUCH_MAX_MSG];
/** Length of s_retry_frame (owner task only). */
static uint16_t s_retry_len;
/** Immutable status frames waiting for their 200 ms service tick (owner task only). */
static uint8_t s_statusq[PWR_TOUCH_STATUS_QUEUE][PWR_TOUCH_STATUS_FRAME];
/** Read position of s_statusq (owner task only). */
static uint8_t s_status_head;
/** Number of frames in s_statusq (owner task only). */
static uint8_t s_status_count;
/** Time of the next status-reply service tick (owner task only). */
static int64_t s_drain_next_us;
/** Record staging of the owner write, the durable comparison, and the captured record (owner task only). */
static pwr_touch_record_stage_t s_stage;
/** True when the owner must request a write of the staged blob (owner task only). */
static bool s_persist_record;
/** True when the owner must request an erase of the stored record (owner task only). */
static bool s_persist_erase;
/** True when the owner must cancel the pending record operation (owner task only). */
static bool s_persist_cancel;

/* ------------------------------------------------------------------------------------------
 * ESP-NOW callbacks (Wi-Fi task)
 * ---------------------------------------------------------------------------------------- */

/** Copies one received message into the owner queue. Never blocks, never logs, never allocates. */
static void on_recv(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    atomic_fetch_add(&s_cb_total, 1u);
    if (info == NULL || info->src_addr == NULL || info->des_addr == NULL || data == NULL || len < 0 ||
        len > PWR_TOUCH_MAX_MSG) {
        pwr_control_touch_rx_drop();
        return;
    }
    (void)pwr_control_touch_rx(info->src_addr, info->des_addr,
                               info->rx_ctrl != NULL ? (uint8_t)info->rx_ctrl->channel : 0u,
                               info->rx_ctrl != NULL ? (int8_t)info->rx_ctrl->rssi : 0, data, (uint16_t)len,
                               atomic_load(&s_cb_gen));
}

/** Records the completion of the one in-flight send. The owner consumes it on its next step. */
static void on_send(const esp_now_send_info_t *tx_info, esp_now_send_status_t status)
{
    (void)tx_info;
    atomic_store(&s_send_status, status == ESP_NOW_SEND_SUCCESS ? 0 : 1);
    atomic_store(&s_tx_busy, false);
}

/* ------------------------------------------------------------------------------------------
 * Record (NVS adapter)
 * ---------------------------------------------------------------------------------------- */

/** Outcome of reading the peer record. */
typedef enum {
    REC_MISSING = 0, /**< No record. */
    REC_VALID,       /**< A valid record. */
    REC_BAD          /**< Present but unreadable or malformed. */
} rec_load_t;

/** Fills the missing credential fields of a legacy record from the saved settings. */
static void record_fill_legacy(pwr_touch_record_t *rec)
{
    pd_settings_t st; /* Saved settings. */
    size_t n;         /* String length. */

    memset(&st, 0, sizeof(st));
    pd_settings_get(&st);
    n = strnlen(st.sta_ssid, sizeof(rec->ssid) - 1);
    memcpy(rec->ssid, st.sta_ssid, n);
    rec->ssid[n] = '\0';
    n = strnlen(st.sta_pass, sizeof(rec->password) - 1);
    memcpy(rec->password, st.sta_pass, n);
    rec->password[n] = '\0';
    memset(rec->opaque, 0, sizeof(rec->opaque)); /* The legacy record has no u32: it reads as zero. */
}

/** Reads the peer record. A missing namespace or key is MISSING. Never erases. */
static rec_load_t record_load(pwr_touch_record_t *rec)
{
    nvs_handle_t h;                                    /* Handle of the namespace. */
    uint8_t blob[PWR_TOUCH_RECORD_LEN + 4];            /* Record buffer with room to detect a longer blob. */
    size_t len = 0;                                    /* Blob length. */
    bool legacy = false;                               /* The blob is the legacy version 1 form. */
    esp_err_t err = nvs_open(NVS_NS, NVS_READONLY, &h); /* Result of the NVS calls. */

    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return REC_MISSING;
    }
    if (err != ESP_OK) {
        return REC_BAD;
    }
    err = nvs_get_blob(h, KEY_PEER, NULL, &len);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(h);
        return REC_MISSING;
    }
    if (err != ESP_OK || len > sizeof(blob)) {
        nvs_close(h);
        return REC_BAD;
    }
    err = nvs_get_blob(h, KEY_PEER, blob, &len);
    nvs_close(h);
    if (err != ESP_OK || !pwr_touch_record_decode(blob, len, rec, &legacy)) {
        return REC_BAD;
    }
    if (legacy) {
        record_fill_legacy(rec); /* Read the old record without erasure; the next accepted record replaces it. */
    } else if (len == PWR_TOUCH_RECORD_LEN) {
        memcpy(s_stage.saved, blob, sizeof(s_stage.saved)); /* A version 2 blob: an identical record is not written again. */
        s_stage.saved_known = true;
    }
    return REC_VALID;
}

/* ------------------------------------------------------------------------------------------
 * Transport
 * ---------------------------------------------------------------------------------------- */

/** Initializes ESP-NOW once: the receive queue, the driver, the callbacks, and the primary master key. */
static esp_err_t now_ensure(void)
{
    esp_err_t err; /* Result of the driver calls. */

    if (s_now_ready) {
        return ESP_OK;
    }
    err = pwr_control_touch_rx_open();
    if (err != ESP_OK) {
        return err;
    }
    err = esp_now_init();
    if (err == ESP_OK) {
        err = esp_now_register_recv_cb(on_recv);
    }
    if (err == ESP_OK) {
        err = esp_now_register_send_cb(on_send);
    }
    if (err == ESP_OK) {
        err = esp_now_set_pmk(k_pmk);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ESP-NOW start failed: %s", esp_err_to_name(err));
        (void)esp_now_deinit();
        return err;
    }
    atomic_store(&s_send_status, -1);
    atomic_store(&s_tx_busy, false);
    s_now_ready = true;
    return ESP_OK;
}

/** Adds one peer on the station interface. An existing entry counts as success. */
static esp_err_t peer_add(const uint8_t addr[6], bool encrypt)
{
    esp_now_peer_info_t info;     /* Peer description. */
    esp_err_t err = now_ensure(); /* Result of the driver calls. */

    if (err != ESP_OK) {
        return err;
    }
    memset(&info, 0, sizeof(info));
    memcpy(info.peer_addr, addr, 6);
    info.channel = 0; /* The current channel of the radio. */
    info.ifidx = WIFI_IF_STA;
    info.encrypt = encrypt;
    if (encrypt) {
        memcpy(info.lmk, k_lmk, sizeof(info.lmk));
    }
    err = esp_now_add_peer(&info);
    ESP_LOGI(TAG, "peer add ..:%02x:%02x encrypted=%s: %s", (unsigned)addr[4], (unsigned)addr[5],
             encrypt ? "yes" : "no", err == ESP_ERR_ESPNOW_EXIST ? "exists" : esp_err_to_name(err));
    err = err == ESP_ERR_ESPNOW_EXIST ? ESP_OK : err;
    if (err == ESP_OK && encrypt) {
        s_peer_installed = true;
        memcpy(s_peer_installed_addr, addr, sizeof(s_peer_installed_addr));
    } else if (err == ESP_OK) {
        s_bcast_installed = true;
    }
    return err;
}

/** Removes one peer. A missing entry is not an error. */
static void peer_remove(const uint8_t addr[6])
{
    esp_err_t err; /* Result of the driver call. */

    if (s_now_ready) {
        err = esp_now_del_peer(addr);
        ESP_LOGI(TAG, "peer remove ..:%02x:%02x: %s", (unsigned)addr[4], (unsigned)addr[5],
                 err == ESP_ERR_ESPNOW_NOT_FOUND ? "not present" : esp_err_to_name(err));
    }
    if (memcmp(addr, k_broadcast, sizeof(k_broadcast)) == 0) {
        s_bcast_installed = false;
    } else if (s_peer_installed && memcmp(addr, s_peer_installed_addr, sizeof(s_peer_installed_addr)) == 0) {
        s_peer_installed = false;
    }
}

/**
 * Starts ESP-NOW again after a Wi-Fi driver restart and installs the same peers. The driver stop clears the encryption
 * keys of the peers, so the Touch frames stop arriving until the peers are installed again (observed 2026-12 on a
 * PWR). Returns true when ESP-NOW runs with every wanted peer. On a failure the peer flags keep the wanted set, so the
 * caller tries again on the next owner step.
 */
static bool now_restart(void)
{
    bool bcast = s_bcast_installed; /* The broadcast peer is wanted. */
    bool peer = s_peer_installed;   /* The encrypted Touch peer is wanted. */
    uint8_t addr[6];                /* Address of that peer. */
    esp_err_t err;                  /* Result of the driver calls. */

    memcpy(addr, s_peer_installed_addr, sizeof(addr));
    if (s_now_ready) {
        (void)esp_now_deinit();
        s_now_ready = false;
    }
    err = now_ensure();
    if (err == ESP_OK && bcast) {
        err = peer_add(k_broadcast, false);
    }
    if (err == ESP_OK && peer) {
        err = peer_add(addr, true);
    }
    if (err != ESP_OK) {
        if (!s_now_restart_failing) {
            ESP_LOGE(TAG, "ESP-NOW restart after the Wi-Fi restart failed: %s; retrying", esp_err_to_name(err));
        }
        s_now_restart_failing = true;
        return false;
    }
    s_now_restart_failing = false;
    ESP_LOGI(TAG, "ESP-NOW restarted after the Wi-Fi restart");
    return true;
}

/** Returns true when a new send may start now: idle slot, no completion to consume, no retry wait, no OTA hold. */
static bool transport_ready(void)
{
    return s_now_ready && !s_tx_hold && !atomic_load(&s_tx_busy) && atomic_load(&s_send_status) < 0 &&
           !s_retry.pending;
}

/** Starts one send. Only the owner task calls this. */
static bool do_send(const uint8_t *frame, size_t len, bool retryable, bool is_retry)
{
    esp_err_t err; /* Result of the driver call. */

    if (!s_now_ready || len == 0 || len > sizeof(s_inflight)) {
        return false;
    }
    memcpy(s_inflight, frame, len);
    s_inflight_len = (uint16_t)len;
    s_inflight_retryable = retryable;
    s_inflight_is_retry = is_retry;
    atomic_store(&s_send_status, -1);
    atomic_store(&s_tx_busy, true);
    err = esp_now_send(frame + 5, frame, len);
    if (err != ESP_OK) {
        atomic_store(&s_tx_busy, false);
        atomic_store(&s_send_status, 1);
    }
    return true;
}

/** Appends one owner transmission when a slot is free. */
static bool txq_push(const uint8_t *frame, size_t len)
{
    tx_item_t *it; /* Target item. */

    if (s_txq_count >= TXQ_DEPTH || len > sizeof(s_txq[0].bytes)) {
        return false;
    }
    it = &s_txq[(s_txq_head + s_txq_count) % TXQ_DEPTH];
    memcpy(it->bytes, frame, len);
    it->len = (uint16_t)len;
    s_txq_count++;
    return true;
}

/** Starts the next queued owner transmission when the slot is free. */
static void txq_pump(void)
{
    tx_item_t *it; /* Head item. */

    if (s_txq_count == 0 || !transport_ready()) {
        return;
    }
    it = &s_txq[s_txq_head];
    if (!do_send(it->bytes, it->len, false, false)) {
        s_tx_fail++;
    }
    s_txq_head = (uint8_t)((s_txq_head + 1u) % TXQ_DEPTH);
    s_txq_count--;
}

/** Records one exhausted status-reply retry set and clears the link-alive flag. */
static void status_retries_exhausted(int64_t now_us, pwr_touch_owner_fx_t *out)
{
    s_tx_fail++;
    pwr_touch_logic_alive_lost(&s_logic, now_us, &s_fx);
    if (s_fx.publish) {
        out->publish = true;
    }
    if (s_persist_record) {
        out->persist_record = true;
        s_persist_record = false;
    }
    if (s_persist_erase) {
        out->persist_erase = true;
        s_persist_erase = false;
    }
    if (s_persist_cancel) {
        out->persist_cancel = true;
        s_persist_cancel = false;
    }
}

/** Consumes one send completion, starts a due retry, and pumps the owner queue. */
static void transport_poll(int64_t now_us, pwr_touch_owner_fx_t *out)
{
    int status; /* Completion result. */

    status = atomic_load(&s_send_status);
    if (status >= 0 && !atomic_load(&s_tx_busy)) {
        bool ok = status == 0;             /* The send succeeded. */
        bool was_retry = s_inflight_is_retry; /* The completed send was itself a retry. */
        bool was_retryable = s_inflight_retryable; /* The completed send may be retried. */

        atomic_store(&s_send_status, -1);
        s_inflight_is_retry = false;
        s_inflight_retryable = false;
        switch (pwr_touch_retry_done(&s_retry, ok, was_retry, was_retryable, now_us)) {
        case PWR_TOUCH_RETRY_ARMED:
            memcpy(s_retry_frame, s_inflight, s_inflight_len);
            s_retry_len = s_inflight_len;
            s_tx_retries++;
            break;
        case PWR_TOUCH_RETRY_EXHAUSTED:
            status_retries_exhausted(now_us, out);
            break;
        case PWR_TOUCH_RETRY_NONE:
        default:
            if (!ok && !was_retryable && !was_retry) {
                s_tx_fail++;
            }
            break;
        }
    }
    if (pwr_touch_retry_due(&s_retry, now_us) && !s_tx_hold && !atomic_load(&s_tx_busy) &&
        atomic_load(&s_send_status) < 0) {
        if (!do_send(s_retry_frame, s_retry_len, true, true)) {
            pwr_touch_retry_drop(&s_retry);
        }
    }
    txq_pump();
}

/** Encodes and transmits one logic effect. */
static void emit_tx(const pwr_touch_tx_t *tx)
{
    const uint8_t *body = NULL; /* Body of the message. */
    size_t body_n = 0;          /* Body length. */
    size_t n;                   /* Encoded length. */

    if (tx->kind == PWR_TOUCH_TX_ADVERT) {
        body = s_logic.advert;
        body_n = PWR_TOUCH_ADVERT_BODY;
    }
    n = pwr_touch_encode_message(tx->kind, s_logic.channel != 0 ? s_logic.channel : s_logic.peer.channel,
                                 tx->dest, body, body_n, s_enc, sizeof(s_enc));
    if (n == 0) {
        s_tx_fail++;
        return;
    }
    if (transport_ready()) {
        if (!do_send(s_enc, n, false, false)) {
            s_tx_fail++;
        }
    } else if (!txq_push(s_enc, n)) {
        s_tx_dropped++;
    }
}

/** Schedules the record erase and marks the snapshot as pending. */
static void schedule_erase(void)
{
    s_persist_erase = true;
    s_stage.have_blob = false;
    s_logic.persist_pending = true;
}

/** Applies the transport effects of s_fx in contract order and queues the completions. */
static void apply_transport(followup_t *fu, int *nfu, int64_t now_us)
{
    uint8_t i;       /* Address index. */
    esp_err_t err;   /* Result of one operation. */

    for (i = 0; i < s_fx.tx_count && i < sizeof(s_fx.tx) / sizeof(s_fx.tx[0]); i++) {
        emit_tx(&s_fx.tx[i]);
    }
    if (s_fx.peer.remove_broadcast) {
        peer_remove(k_broadcast);
    }
    for (i = 0; i < s_fx.peer.remove_count && i < 2u; i++) {
        peer_remove(s_fx.peer.remove[i]);
    }
    if (s_fx.peer.add_broadcast) {
        err = peer_add(k_broadcast, false);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "broadcast peer failed: %s", esp_err_to_name(err));
        }
        if (*nfu < FOLLOWUP_MAX) {
            fu[(*nfu)++] = (followup_t){PWR_TOUCH_DONE_BROADCAST_ADD, err == ESP_OK, s_fx.peer.generation};
        }
    }
    if (s_fx.peer.add_peer) {
        err = peer_add(s_fx.peer.peer.addr, true);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "peer install failed: %s", esp_err_to_name(err));
        }
        if (*nfu < FOLLOWUP_MAX) {
            fu[(*nfu)++] = (followup_t){PWR_TOUCH_DONE_PEER_ADD, err == ESP_OK, s_fx.peer.generation};
        }
    }
    if (s_fx.erase_record) {
        schedule_erase();
    }
    if (s_fx.net_valid) {
        pd_net_touch_request_t req; /* Request to the network manager. */

        req.generation = s_fx.net.generation;
        req.mode = (pd_net_touch_mode_t)s_fx.net.mode;
        req.channel = s_fx.net.channel;
        pd_net_touch_request(&req);
    }
    (void)now_us;
    atomic_store(&s_cb_gen, s_logic.generation);
}

/** Merges the owner effects of s_fx into out. */
static void collect_owner(pwr_touch_owner_fx_t *out)
{
    if (s_fx.action.kind != PWR_TOUCH_ACT_NONE) {
        out->has_action = true;
        out->action = s_fx.action;
        if (s_fx.action.kind == PWR_TOUCH_ACT_RECORD) {
            pwr_touch_record_from_body(&s_stage.rec, s_fx.action.source, s_fx.action.record);
            s_stage.rec_valid = true;
        }
    }
    if (s_fx.poll_status) {
        out->poll_status = true;
    }
    if (s_fx.handler_result_valid) {
        out->handler_result = s_fx.handler_result;
        out->handler_result_valid = true;
    }
    if (s_fx.publish) {
        out->publish = true;
    }
    if (s_persist_record) {
        out->persist_record = true;
        s_persist_record = false;
    }
    if (s_persist_erase) {
        out->persist_erase = true;
        s_persist_erase = false;
    }
    if (s_persist_cancel) {
        out->persist_cancel = true;
        s_persist_cancel = false;
    }
    if (s_fx.diag.reason != PWR_TOUCH_REASON_NONE) {
        out->diag = s_fx.diag;
    }
}

/** Applies the effects in s_fx and every completion they cause. Owner task only. */
static void settle(pwr_touch_owner_fx_t *out, int64_t now_us)
{
    followup_t fu[FOLLOWUP_MAX]; /* Completions waiting to be fed back. */
    int nfu = 0;                 /* Number of completions. */
    int rounds = 0;              /* Completions handled. */

    collect_owner(out);
    apply_transport(fu, &nfu, now_us);
    while (nfu > 0 && rounds++ < FOLLOWUP_MAX) {
        followup_t f = fu[0]; /* Completion to feed. */

        nfu--;
        memmove(fu, fu + 1, (size_t)nfu * sizeof(fu[0]));
        memset(&s_in, 0, sizeof(s_in));
        s_in.kind = PWR_TOUCH_EV_DONE;
        s_in.done = f.done;
        s_in.ok = f.ok;
        s_in.generation = f.generation;
        pwr_touch_logic_event(&s_logic, &s_in, now_us, &s_fx);
        collect_owner(out);
        apply_transport(fu, &nfu, now_us);
    }
    txq_pump();
}

/** Feeds one prepared input event to the logic and settles its effects. */
static void feed(int64_t now_us, pwr_touch_owner_fx_t *out)
{
    pwr_touch_logic_event(&s_logic, &s_in, now_us, &s_fx);
    settle(out, now_us);
}

/** Polls the network manager and feeds a changed status to the logic. Owner task only. */
static void net_poll(int64_t now_us, pwr_touch_owner_fx_t *out)
{
    pd_net_touch_status_t st; /* Manager status. */
    pwr_touch_net_t net;      /* Status in the logic form. */

    pd_net_touch_status(&st);
    /* The Wi-Fi driver restarted: its stop removed the ESP-NOW peer keys. A failed reinstall repeats on the next step. */
    if (st.driver_generation != s_driver_gen_seen && now_restart()) {
        s_driver_gen_seen = st.driver_generation;
    }
    memset(&net, 0, sizeof(net));
    net.generation = st.generation;
    net.ready = st.ready;
    net.channel_ok = st.error == PD_NETPOL_ERR_NONE;
    net.channel = st.channel;
    net.station_channel = st.station_channel;
    net.station_up = st.station_up;
    net.legal_count = st.legal_count > PWR_TOUCH_MAX_CHANNELS ? PWR_TOUCH_MAX_CHANNELS : st.legal_count;
    memcpy(net.legal, st.legal, net.legal_count);
    net.record_generation = st.record_generation;
    net.record_done = st.record_done;
    net.record_ok = st.record_ok;
    if (s_have_net && memcmp(&net, &s_net, sizeof(net)) == 0) {
        return;
    }
    s_net = net;
    s_have_net = true;
    memset(&s_in, 0, sizeof(s_in));
    s_in.kind = PWR_TOUCH_EV_NET;
    s_in.net = net;
    feed(now_us, out);
}

/** Takes one queued status reply when its 200 ms service tick is due. */
static void status_drain(int64_t now_us)
{
    const uint8_t *frame; /* Captured status frame. */
    size_t n;             /* Encoded length. */

    if (now_us < s_drain_next_us) {
        return;
    }
    if (s_status_count == 0) {
        s_drain_next_us = 0; /* No reply cadence while the queue is empty. */
        return;
    }
    s_drain_next_us = now_us + PWR_TOUCH_TICK_US;
    if (!pwr_touch_status_drain_ready(s_status_count, transport_ready(), s_logic.wire_state)) {
        return; /* Keep the immutable frame for a later tick. */
    }
    frame = s_statusq[s_status_head];
    n = pwr_touch_encode_message(PWR_TOUCH_TX_STATUS,
                                 s_logic.channel != 0 ? s_logic.channel : s_logic.peer.channel, s_logic.peer.addr,
                                 frame, PWR_TOUCH_STATUS_FRAME, s_enc, sizeof(s_enc));
    if (n == 0) {
        s_status_head = (uint8_t)((s_status_head + 1u) % PWR_TOUCH_STATUS_QUEUE);
        s_status_count--;
        s_tx_fail++;
        return;
    }
    if (do_send(s_enc, n, true, false)) {
        s_status_head = (uint8_t)((s_status_head + 1u) % PWR_TOUCH_STATUS_QUEUE);
        s_status_count--;
    }
}

/* ------------------------------------------------------------------------------------------
 * Public API
 * ---------------------------------------------------------------------------------------- */

esp_err_t pwr_touch_start(void)
{
    pwr_touch_record_t rec;         /* Stored record. */
    pwr_touch_peer_t peer;          /* Stored peer. */
    uint8_t mac[6];                 /* Station address. */
    rec_load_t loaded;              /* Result of the record read. */
    int64_t now_us = esp_timer_get_time(); /* Start time. */
    pwr_touch_owner_fx_t fx;        /* Owner effects of the start, discarded (no command can exist yet). */
    esp_err_t err;                  /* Result of the driver calls. */

    if (s_started) {
        return ESP_OK;
    }
    if (!s_logic_ready) {
        /* The HTTP path needs a logic state even when the station address or the radio is unavailable. */
        pwr_touch_logic_init(&s_logic, NULL, now_us);
        s_logic_ready = true;
        s_commands_ready = true; /* The command tables are static: radio failure cannot empty them. */
    }
    err = esp_wifi_get_mac(WIFI_IF_STA, mac);
    if (err != ESP_OK) {
        s_start_failed = true;
        return err;
    }
    memset(&rec, 0, sizeof(rec));
    memset(&peer, 0, sizeof(peer));
    loaded = record_load(&rec);
    if (loaded == REC_VALID) {
        memcpy(peer.addr, rec.addr, sizeof(peer.addr));
        peer.channel = rec.channel;
    }
    pwr_touch_logic_init(&s_logic, loaded == REC_VALID ? &peer : NULL, now_us);
    pwr_touch_logic_set_own(&s_logic, mac);
    if (loaded == REC_BAD) {
        s_logic.have_saved = true; /* Unknown content: a later local unbind erases it. Boot never erases. */
        pd_log_event(PD_LOG_WARN, "Touch peer record is unreadable, the Touch link stays off");
    }
    pd_net_touch_set_notify(pwr_control_wake); /* A status change wakes the owner instead of a 50 ms poll. */
    err = now_ensure();
    if (err != ESP_OK) {
        s_start_failed = true; /* Commands stay ready: /cmd answers, the link does not run. */
        return err;
    }
    s_started = true;
    s_start_failed = false;
    memset(&fx, 0, sizeof(fx));
    net_poll(now_us, &fx);
    pwr_touch_step(now_us, &fx);
    return ESP_OK;
}

bool pwr_touch_running(void)
{
    return s_started;
}

bool pwr_touch_commands_ready(void)
{
    return s_commands_ready;
}

int pwr_touch_queue_status(const pwr_touch_status_t *status, int64_t now_us)
{
    uint8_t frame[PWR_TOUCH_STATUS_FRAME]; /* Captured immutable frame. */

    if (!s_started || !s_logic_ready || status == NULL) {
        return -1;
    }
    /* The reply is queued only in state 5 when the link is alive or the station is connected. */
    if (!pwr_touch_status_queue_ready(s_logic.wire_state, s_logic.peer_ready, s_logic.alive, s_net.station_up,
                                      s_status_count)) {
        return -1;
    }
    if (pwr_touch_encode_status(status, frame, sizeof(frame)) != PWR_TOUCH_STATUS_FRAME) {
        return -1;
    }
    memcpy(s_statusq[(s_status_head + s_status_count) % PWR_TOUCH_STATUS_QUEUE], frame, sizeof(frame));
    s_status_count++;
    if (s_status_count == 1 && s_drain_next_us < now_us) {
        s_drain_next_us = now_us; /* The first reply of an idle queue may leave on the next owner step. */
    }
    return 0;
}

/** Completes one captured raw record: save it first, then let the driver result drive link completion. */
void pwr_touch_record_applied(bool accepted, int64_t now_us, pwr_touch_owner_fx_t *out)
{
    pwr_touch_stage_out_t staged; /* Staging outcome. */

    if (!s_logic_ready) {
        return;
    }
    memset(&staged, 0, sizeof(staged));
    pwr_touch_record_stage(&s_logic, &s_stage, accepted, now_us, &s_fx, &staged);
    if (staged.warn) {
        /* A record that the boot decoder would reject must never reach NVS: it could never be read back. */
        pd_log_event(PD_LOG_WARN, "Touch link record not saved: its channel or address is invalid");
    }
    if (staged.write) {
        s_persist_record = true;
    }
    if (staged.cancel) {
        s_persist_cancel = true;
    }
    if (staged.publish) {
        out->publish = true;
    }
    settle(out, now_us);
}

const uint8_t *pwr_touch_record_blob(void)
{
    return s_stage.have_blob ? s_stage.blob : NULL;
}

void pwr_touch_record_persisted(bool ok, int64_t now_us, pwr_touch_owner_fx_t *out)
{
    pwr_touch_record_staged_done(&s_stage, ok);
    memset(&s_in, 0, sizeof(s_in));
    s_in.kind = PWR_TOUCH_EV_DONE;
    s_in.done = PWR_TOUCH_DONE_RECORD;
    s_in.ok = ok;
    s_in.generation = s_logic.generation;
    pwr_touch_logic_event(&s_logic, &s_in, now_us, &s_fx);
    settle(out, now_us);
}

void pwr_touch_handle_rx(const pwr_touch_rx_t *rx, int64_t now_us, pwr_touch_owner_fx_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!s_started || rx == NULL) {
        return;
    }
    memset(&s_in, 0, sizeof(s_in));
    s_in.kind = PWR_TOUCH_EV_RX;
    s_in.rx = *rx;
    feed(now_us, out);
}

void pwr_touch_handle_http_frame(const uint8_t *frame, size_t available, uint8_t frame_len, uint32_t client_ip,
                                 int64_t arrival_us, int64_t now_us, pwr_touch_owner_fx_t *out)
{
    (void)now_us; /* HTTP contact time never changes the link timers. */
    memset(out, 0, sizeof(*out));
    if (!s_logic_ready || frame == NULL || available == 0) {
        return;
    }
    pwr_touch_logic_http_frame(&s_logic, frame, available, frame_len, client_ip, arrival_us, &s_fx);
    collect_owner(out);
}

void pwr_touch_handle_http_contact(uint32_t client_ip, int64_t arrival_us, int64_t now_us,
                                   pwr_touch_owner_fx_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!s_logic_ready) {
        return;
    }
    memset(&s_in, 0, sizeof(s_in));
    s_in.kind = PWR_TOUCH_EV_HTTP_CONTACT;
    s_in.contact_us = arrival_us;
    s_in.contact_ip = client_ip; /* The logic counts it only from the learned Touch address. */
    feed(now_us, out);
}

void pwr_touch_tx_hold(bool hold)
{
    s_tx_hold = hold; /* Queued frames and status replies stay queued for the release. */
}

void pwr_touch_action_done(bool accepted, pwr_touch_owner_fx_t *out)
{
    pwr_touch_effects_t fx; /* Effects of the commit: only the publish flag is used. */

    if (!s_logic_ready) {
        return;
    }
    memset(&fx, 0, sizeof(fx));
    pwr_touch_logic_action_commit(&s_logic, accepted, &fx);
    if (fx.publish) {
        out->publish = true; /* The first contact, or the start of a new presence window, changes the snapshot. */
    }
}

void pwr_touch_step(int64_t now_us, pwr_touch_owner_fx_t *out)
{
    if (!s_started) {
        if (s_logic_ready && pwr_touch_logic_http_expire(&s_logic, now_us)) {
            out->publish = true; /* The HTTP presence ended: reachable may fall. */
        }
        return;
    }
    net_poll(now_us, out);
    transport_poll(now_us, out);
    if (s_logic.wire_state == PWR_LINK_ADVERTISE) {
        if (!s_bind_counting) {
            s_bind_counting = true; /* A new window: the count starts at zero. */
            s_bind_cb_base = atomic_load(&s_cb_total);
            s_bind_count_log_us = now_us;
        } else if (now_us - s_bind_count_log_us >= 5000000LL) {
            s_bind_count_log_us = now_us;
            ESP_LOGI(TAG, "bind window: %u message(s) reached the receive callback in this window",
                     atomic_load(&s_cb_total) - s_bind_cb_base);
        }
    } else {
        s_bind_counting = false;
    }
    if (pwr_touch_logic_deadline(&s_logic) <= now_us) {
        pwr_touch_logic_tick(&s_logic, now_us, &s_fx);
        settle(out, now_us);
    }
    status_drain(now_us);
    txq_pump();
}

pwr_touch_cmd_result_t pwr_touch_bind_start(int64_t now_us, pwr_touch_owner_fx_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!s_started) {
        return PWR_TOUCH_CMD_UNAVAILABLE;
    }
    s_status_count = 0;
    pwr_touch_retry_init(&s_retry); /* A new bind starts without the retry chain of the old link. */
    s_inflight_retryable = false; /* A completion of the old in-flight frame schedules no retry. */
    s_inflight_is_retry = false;  /* A completion of an old retry frame reports no exhausted retries. */
    memset(&s_in, 0, sizeof(s_in));
    s_in.kind = PWR_TOUCH_EV_BIND_START;
    feed(now_us, out);
    return pwr_touch_bind_accepts(s_logic.wire_state) ? PWR_TOUCH_CMD_OK : PWR_TOUCH_CMD_UNAVAILABLE;
}

pwr_touch_cmd_result_t pwr_touch_unbind(int64_t now_us, pwr_touch_owner_fx_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!s_started) {
        return PWR_TOUCH_CMD_UNAVAILABLE;
    }
    s_status_count = 0;
    pwr_touch_retry_init(&s_retry);
    memset(&s_in, 0, sizeof(s_in));
    s_in.kind = PWR_TOUCH_EV_UNBIND;
    feed(now_us, out);
    return s_logic.persist_pending ? PWR_TOUCH_CMD_ERASE_PENDING : PWR_TOUCH_CMD_OK;
}

int64_t pwr_touch_deadline(int64_t now_us)
{
    int64_t t; /* Earliest due time. */

    (void)now_us; /* Kept for the caller's clock; no wait depends on it after the network notify callback. */
    if (!s_started) {
        return s_logic_ready ? pwr_touch_logic_http_deadline(&s_logic) : INT64_MAX;
    }
    t = pwr_touch_logic_deadline(&s_logic);
    if (s_status_count > 0 && s_drain_next_us < t) {
        t = s_drain_next_us;
    }
    if (s_retry.pending && !s_tx_hold && s_retry.due_us < t) {
        t = s_retry.due_us; /* A held radio sends no retry, so the retry adds no deadline. */
    }
    return t;
}

void pwr_touch_snapshot(pwr_touch_snapshot_t *out, int64_t now_us)
{
    pwr_touch_snapshot_t live; /* Logic state, read for the HTTP presence fields when the adapter did not start. */

    if (!s_started) {
        memset(out, 0, sizeof(*out));
        out->state = PWR_TOUCH_DISABLED;
        out->persist_ok = true;
        out->error = s_start_failed ? PWR_TOUCH_ERR_TRANSPORT : PWR_TOUCH_ERR_NONE;
        if (s_logic_ready) {
            pwr_touch_logic_snapshot(&s_logic, now_us, &live);
            out->reachable = live.reachable;
            out->have_http = live.have_http;
            out->http_age_ds = live.http_age_ds;
        }
        return;
    }
    pwr_touch_logic_snapshot(&s_logic, now_us, out);
}

/** Returns the log text of a diagnostic reason. */
static const char *reason_text(pwr_touch_reason_t reason)
{
    switch (reason) {
    case PWR_TOUCH_REASON_ADMITTED:
        return "command";
    case PWR_TOUCH_REASON_UNKNOWN_CMD:
        return "rejected: unknown command";
    case PWR_TOUCH_REASON_SHORT:
        return "rejected: too short";
    case PWR_TOUCH_REASON_OVERSIZE:
        return "rejected: too long";
    case PWR_TOUCH_REASON_LENGTH:
        return "rejected: length";
    case PWR_TOUCH_REASON_IDENTITY:
        return "rejected: identity";
    case PWR_TOUCH_REASON_DESTINATION:
        return "rejected: destination";
    case PWR_TOUCH_REASON_SOURCE:
        return "rejected: source";
    case PWR_TOUCH_REASON_GENERATION:
        return "rejected: stale";
    case PWR_TOUCH_REASON_STATE:
        return "rejected: no active link";
    case PWR_TOUCH_REASON_CHANNEL:
        return "rejected: channel";
    case PWR_TOUCH_REASON_SHAPE:
        return "rejected: shape";
    case PWR_TOUCH_REASON_FRAME:
        return "rejected: frame";
    case PWR_TOUCH_REASON_CRC:
        return "rejected: checksum";
    case PWR_TOUCH_REASON_PAYLOAD:
        return "rejected: payload";
    case PWR_TOUCH_REASON_CREDENTIALS:
        return "rejected: credentials";
    case PWR_TOUCH_REASON_BIND_REPLY:
        return "admitted: bind message";
    case PWR_TOUCH_REASON_DUPLICATE:
        return "ignored: duplicate of the other transport";
    case PWR_TOUCH_REASON_NONE:
    default:
        return "";
    }
}

void pwr_touch_log_diag(const pwr_touch_diag_t *diag, int64_t now_us)
{
    char hex[PWR_TOUCH_DIAG_DATA * 3 + 1];    /* Data bytes as hex text. */
    size_t i;                                 /* Byte index. */
    unsigned reason = (unsigned)diag->reason; /* Class index. */
    bool bench;                               /* True for the safe short commands that serial capture keeps each. */

    if (diag->reason == PWR_TOUCH_REASON_NONE || reason >= DIAG_CLASSES) {
        return;
    }
    if (diag->binding) {
        /* Every message that arrives while binding is logged, admitted or rejected, with the last two source bytes. */
        ESP_LOGI(TAG, "rx bind t_us=%lld ch=%u src=..:%02x:%02x type=%u state=%u len=%u %s", (long long)now_us,
                 (unsigned)diag->channel, (unsigned)diag->src[0], (unsigned)diag->src[1], (unsigned)diag->type,
                 (unsigned)diag->state, (unsigned)diag->declared_len, reason_text(diag->reason));
        return;
    }
    bench = diag->reason == PWR_TOUCH_REASON_ADMITTED;
    if (!bench && s_diag_serial_us[reason] != 0 && now_us - s_diag_serial_us[reason] < DIAG_THROTTLE_US) {
        return;
    }
    s_diag_serial_us[reason] = now_us;
    hex[0] = '\0';
    for (i = 0; i < diag->data_len && i < PWR_TOUCH_DIAG_DATA; i++) {
        snprintf(hex + i * 3, sizeof(hex) - i * 3, "%02x ", diag->data[i]);
    }
    ESP_LOGI(TAG, "rx t_us=%lld type=%u state=%u cmd=%u len=%u %s data=%s", (long long)now_us, (unsigned)diag->type,
             (unsigned)diag->state, (unsigned)diag->cmd, (unsigned)diag->declared_len, reason_text(diag->reason), hex);
    if (diag->reason != PWR_TOUCH_REASON_ADMITTED &&
        (s_diag_event_us[reason] == 0 || now_us - s_diag_event_us[reason] >= DIAG_THROTTLE_US)) {
        s_diag_event_us[reason] = now_us;
        pd_log_event(PD_LOG_INFO, "Touch message: %s", reason_text(diag->reason));
    }
}
