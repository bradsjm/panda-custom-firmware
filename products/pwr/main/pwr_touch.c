/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Touch ESP-NOW adapter. See pwr_touch.h.
 * Owner: PWR integration. Contract: /tmp/pwr-spikes/phase4-contract.md section 3.2.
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
/** Number of diagnostic reason classes. */
#define DIAG_CLASSES (PWR_TOUCH_REASON_BIND_REPLY + 1)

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

/** Link logic state (owner task only). */
static pwr_touch_logic_t s_logic;
/** Input event scratch (owner task only). Kept static to spare the owner stack. */
static pwr_touch_input_t s_in;
/** Effects scratch (owner task only). Kept static to spare the owner stack. */
static pwr_touch_effects_t s_fx;
/** Message buffer of one transmission (owner task only). */
static uint8_t s_msg[PWR_TOUCH_MAX_MSG];
/** Status frame buffer (owner task only). */
static uint8_t s_frame[PWR_TOUCH_STATUS_FRAME];
/** True after a successful pwr_touch_start() (owner task only). */
static bool s_started;
/** True after the link logic holds a state, also when the ESP-NOW start failed: the HTTP path uses it (owner task only). */
static bool s_logic_ready;
/** True when pwr_touch_start() failed, so the snapshot reports a transport error (owner task only). */
static bool s_start_failed;
/** True after esp_now_init() succeeded (owner task only). */
static bool s_now_ready;
/** Last network status fed to the logic (owner task only). */
static pwr_touch_net_t s_net;
/** True when s_net holds a status (owner task only). */
static bool s_have_net;
/** Status source: owner snapshot (owner task only). */
static const pwr_snapshot_t *s_src_power;
/** Status source: owner settings (owner task only). */
static const pwr_settings_t *s_src_settings;
/** Status source: station IP text (owner task only). */
static const char *s_src_ip;
/** Generation of the latest link session, read by the receive callback. */
static atomic_uint s_cb_gen;
/** Count of failed transmissions (owner task only). */
static uint32_t s_tx_fail;
/** Count of failed transmissions reported by the send callback. */
static atomic_uint s_tx_cb_fail;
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
/** Last cmd 3 limits as bed degrees C in the low byte and nozzle degrees C in the next byte (written by the owner, read by any task). */
static atomic_uint s_limits;
/** Scratch of the receive callback. The ESP-NOW callbacks run in one task, so the scratch needs no lock. */
static pwr_touch_rx_t s_cb_rx;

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
    memcpy(s_cb_rx.source, info->src_addr, 6);
    memcpy(s_cb_rx.destination, info->des_addr, 6);
    s_cb_rx.channel = info->rx_ctrl != NULL ? (uint8_t)info->rx_ctrl->channel : 0u;
    s_cb_rx.rssi = info->rx_ctrl != NULL ? (int8_t)info->rx_ctrl->rssi : 0;
    s_cb_rx.length = (uint16_t)len;
    s_cb_rx.arrival_us = esp_timer_get_time();
    s_cb_rx.generation = atomic_load(&s_cb_gen);
    memcpy(s_cb_rx.data, data, (size_t)len);
    (void)pwr_control_touch_rx(&s_cb_rx);
}

/** Records one failed transmission. The link state never derives from a send result. */
static void on_send(const esp_now_send_info_t *tx_info, esp_now_send_status_t status)
{
    (void)tx_info;
    if (status != ESP_NOW_SEND_SUCCESS) {
        atomic_fetch_add(&s_tx_cb_fail, 1u);
    }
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

/** Reads the peer record. A missing namespace or key is MISSING. Never erases. */
static rec_load_t record_load(pwr_touch_peer_t *peer)
{
    nvs_handle_t h;                           /* Handle of the namespace. */
    uint8_t blob[PWR_TOUCH_RECORD_LEN + 4];   /* Record buffer with room to detect a longer blob. */
    size_t len = 0;                           /* Blob length. */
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
    if (err != ESP_OK || !pwr_touch_record_decode(blob, len, peer)) {
        return REC_BAD;
    }
    return REC_VALID;
}

/** Writes or erases the peer record. Returns true only after the commit succeeded. */
static bool record_apply(const pwr_touch_record_action_t *rec)
{
    nvs_handle_t h;                     /* Handle of the namespace. */
    uint8_t blob[PWR_TOUCH_RECORD_LEN]; /* Encoded record. */
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h); /* Result of the NVS calls. */

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "peer record: nvs_open failed: %s", esp_err_to_name(err));
        return false;
    }
    if (rec->kind == PWR_TOUCH_REC_WRITE) {
        pwr_touch_record_encode(&rec->peer, blob);
        err = nvs_set_blob(h, KEY_PEER, blob, sizeof(blob));
    } else {
        err = nvs_erase_key(h, KEY_PEER);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK; /* An empty key counts as success. */
        }
    }
    if (err == ESP_OK) {
        err = nvs_commit(h); /* A set or erase without a commit is no persistence. */
    }
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "peer record %s failed: %s", rec->kind == PWR_TOUCH_REC_WRITE ? "write" : "erase",
                 esp_err_to_name(err));
    }
    return err == ESP_OK;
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
    s_now_ready = true;
    return ESP_OK;
}

/** Adds one peer on the station interface. An existing entry counts as success. */
static esp_err_t peer_add(const uint8_t addr[6], bool encrypt)
{
    esp_now_peer_info_t info; /* Peer description. */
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
    ESP_LOGI(TAG, "peer add ..:%02x:%02x encrypted=%s: %s", (unsigned)addr[4], (unsigned)addr[5], encrypt ? "yes" : "no",
             err == ESP_ERR_ESPNOW_EXIST ? "exists" : esp_err_to_name(err));
    return err == ESP_ERR_ESPNOW_EXIST ? ESP_OK : err;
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
}

/**
 * Removes every encrypted peer. While a bind window waits for a plaintext reply no encrypted peer may exist: ESP-NOW
 * drops a plaintext frame from the address of an installed encrypted peer, whatever the logic believes it installed.
 */
static void peers_purge_encrypted(void)
{
    esp_now_peer_info_t info;          /* Peer read from the driver. */
    uint8_t addr[ESP_NOW_MAX_ENCRYPT_PEER_NUM][6]; /* Encrypted peers found. */
    int n = 0;                         /* Number of entries in addr. */
    bool head = true;                  /* Start at the head of the peer list. */
    int i;                             /* Entry index. */

    if (!s_now_ready) {
        return;
    }
    while (n < ESP_NOW_MAX_ENCRYPT_PEER_NUM && esp_now_fetch_peer(head, &info) == ESP_OK) {
        head = false;
        if (info.encrypt) {
            memcpy(addr[n++], info.peer_addr, 6);
        }
    }
    for (i = 0; i < n; i++) {
        ESP_LOGI(TAG, "bind window: removing encrypted peer ..:%02x:%02x", (unsigned)addr[i][4], (unsigned)addr[i][5]);
        (void)esp_now_del_peer(addr[i]);
    }
}

/** Sends one message of the logic. A failure is counted and never rolls back a power command. */
static void tx_send(const pwr_touch_tx_t *tx)
{
    size_t n = 0;             /* Message length. */
    size_t frame_n = 0;       /* Status frame length. */
    esp_err_t err = ESP_OK;   /* Result of the driver call. */

    if (!s_now_ready) {
        s_tx_fail++;
        return;
    }
    if (tx->kind == PWR_TOUCH_TX_STATUS) {
        if (s_src_power == NULL || s_src_settings == NULL || s_src_ip == NULL) {
            return;
        }
        frame_n = pwr_touch_encode_status(s_src_power, s_src_settings, s_logic.bed_limit_raw,
                                          s_logic.nozzle_limit_raw, s_src_ip, s_frame,
                                          sizeof(s_frame));
        n = pwr_touch_encode_message(tx->kind, tx->dest, s_frame, frame_n, s_msg, sizeof(s_msg));
    } else {
        n = pwr_touch_encode_message(tx->kind, tx->dest, NULL, 0, s_msg, sizeof(s_msg));
    }
    if (n == 0) {
        s_tx_fail++;
        return;
    }
    err = esp_now_send(tx->dest, s_msg, n);
    if (err != ESP_OK) {
        s_tx_fail++;
    }
}

/** Applies the transport effects of s_fx in contract order and queues the completions. Owner task only. */
static void apply_transport(followup_t *fu, int *nfu)
{
    uint8_t i;       /* Address index. */
    esp_err_t err;   /* Result of one operation. */
    bool ok;         /* True when the record operation committed. */

    for (i = 0; i < s_fx.tx_count && i < 3u; i++) {
        tx_send(&s_fx.tx[i]);
    }
    if (s_fx.peer.remove_broadcast) {
        peer_remove(k_broadcast);
    }
    for (i = 0; i < s_fx.peer.remove_count && i < 2u; i++) {
        peer_remove(s_fx.peer.remove[i]);
    }
    if (s_fx.peer.add_broadcast) {
        peers_purge_encrypted();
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
    if (s_fx.record.kind != PWR_TOUCH_REC_NONE) {
        ok = record_apply(&s_fx.record);
        if (*nfu < FOLLOWUP_MAX) {
            fu[(*nfu)++] = (followup_t){PWR_TOUCH_DONE_RECORD, ok, s_fx.record.generation};
        }
    }
    if (s_fx.net_valid) {
        pd_net_touch_request_t req; /* Request to the network manager. */

        req.generation = s_fx.net.generation;
        req.mode = (pd_net_touch_mode_t)s_fx.net.mode;
        req.channel = s_fx.net.channel;
        req.prefer_touch = s_fx.net.prefer_touch;
        req.reconcile_ap = s_fx.net.reconcile_ap;
        pd_net_touch_request(&req);
    }
    atomic_store(&s_cb_gen, s_fx.generation);
}

/** Merges the owner effects of s_fx into out. */
static void collect_owner(pwr_touch_owner_fx_t *out)
{
    if (s_fx.action.kind != PWR_TOUCH_ACT_NONE) {
        out->has_action = true;
        out->action = s_fx.action;
    }
    if (s_fx.pause_update) {
        out->pause_update = true;
        out->touch_lost = s_fx.touch_lost;
    }
    if (s_fx.publish) {
        out->publish = true;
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
    apply_transport(fu, &nfu);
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
        apply_transport(fu, &nfu);
    }
}

/** Feeds one prepared input event to the logic and settles its effects. */
static void feed(int64_t now_us, pwr_touch_owner_fx_t *out)
{
    pwr_touch_logic_event(&s_logic, &s_in, now_us, &s_fx);
    settle(out, now_us);
    atomic_store(&s_limits, (unsigned)s_logic.bed_limit_raw | ((unsigned)s_logic.nozzle_limit_raw << 8));
}

/** Polls the network manager and feeds a changed status to the logic. Owner task only. */
static void net_poll(int64_t now_us, pwr_touch_owner_fx_t *out)
{
    pd_net_touch_status_t st; /* Manager status. */
    pwr_touch_net_t net;      /* Status in the logic form. */

    pd_net_touch_status(&st);
    memset(&net, 0, sizeof(net));
    net.generation = st.generation;
    net.ready = st.ready;
    net.channel_ok = st.error == PD_NETPOL_ERR_NONE;
    net.channel = st.channel;
    net.station_channel = st.station_channel;
    net.station_up = st.station_up;
    net.legal_count = st.legal_count > PWR_TOUCH_MAX_CHANNELS ? PWR_TOUCH_MAX_CHANNELS : st.legal_count;
    memcpy(net.legal, st.legal, net.legal_count);
    net.conflict = st.conflict;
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

/* ------------------------------------------------------------------------------------------
 * Public API
 * ---------------------------------------------------------------------------------------- */

esp_err_t pwr_touch_start(bool prefer_touch)
{
    pwr_touch_peer_t peer;          /* Stored peer. */
    uint8_t mac[6];                 /* Station address. */
    rec_load_t rec;                 /* Result of the record read. */
    int64_t now_us = esp_timer_get_time(); /* Start time. */
    pwr_touch_owner_fx_t fx;        /* Owner effects of the start, discarded (no command can exist yet). */
    esp_err_t err;                  /* Result of the address read. */

    if (s_started) {
        return ESP_OK;
    }
    if (!s_logic_ready) {
        /* The HTTP path needs a logic state even when the station address is unavailable, so the state exists first. */
        pwr_touch_logic_init(&s_logic, NULL, now_us);
        s_logic_ready = true;
    }
    err = esp_wifi_get_mac(WIFI_IF_STA, mac);
    if (err != ESP_OK) {
        s_start_failed = true;
        return err;
    }
    rec = record_load(&peer);
    pwr_touch_logic_init(&s_logic, rec == REC_VALID ? &peer : NULL, now_us);
    pwr_touch_logic_set_own(&s_logic, mac);
    s_logic.prefer_touch = prefer_touch;
    if (rec == REC_BAD) {
        s_logic.saved = true; /* Unknown content: a later local unbind erases it. Boot never erases. */
        pd_log_event(PD_LOG_WARN, "Touch peer record is unreadable, the Touch link stays off");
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

void pwr_touch_status_source(const pwr_snapshot_t *power, const pwr_settings_t *settings, const char *station_ip)
{
    s_src_power = power;
    s_src_settings = settings;
    s_src_ip = station_ip;
}

void pwr_touch_handle_rx(const pwr_touch_rx_t *rx, int64_t now_us, pwr_touch_owner_fx_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!s_started) {
        return;
    }
    memset(&s_in, 0, sizeof(s_in));
    s_in.kind = PWR_TOUCH_EV_RX;
    s_in.rx = *rx;
    feed(now_us, out);
}

void pwr_touch_handle_http_frame(const uint8_t *frame, size_t len, int64_t arrival_us, int64_t now_us,
                                 pwr_touch_owner_fx_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!s_logic_ready || frame == NULL || len == 0 || len > sizeof(s_in.rx.data)) {
        return;
    }
    memset(&s_in, 0, sizeof(s_in));
    s_in.kind = PWR_TOUCH_EV_HTTP_FRAME;
    memcpy(s_in.rx.data, frame, len);
    s_in.rx.length = (uint16_t)len;
    s_in.rx.arrival_us = arrival_us;
    feed(now_us, out);
}

void pwr_touch_handle_http_contact(int64_t arrival_us, int64_t now_us, pwr_touch_owner_fx_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!s_logic_ready) {
        return;
    }
    memset(&s_in, 0, sizeof(s_in));
    s_in.kind = PWR_TOUCH_EV_HTTP_CONTACT;
    s_in.contact_us = arrival_us;
    feed(now_us, out);
}

void pwr_touch_limits(uint8_t *bed_raw, uint8_t *nozzle_raw)
{
    unsigned v = atomic_load(&s_limits); /* Packed raw cmd 3 values. */

    *bed_raw = (uint8_t)(v & 0xFFu);
    *nozzle_raw = (uint8_t)((v >> 8) & 0xFFu);
}

void pwr_touch_step(int64_t now_us, pwr_touch_owner_fx_t *out)
{
    if (!s_started) {
        if (s_logic_ready && pwr_touch_logic_deadline(&s_logic) <= now_us) {
            /* Only the HTTP presence timer runs: the ESP-NOW link never started, so no link timer may act. */
            pwr_touch_logic_tick(&s_logic, now_us, &s_fx);
            settle(out, now_us);
        }
        return;
    }
    net_poll(now_us, out);
    if (s_logic.state != PWR_TOUCH_BINDING) {
        s_bind_counting = false;
    } else if (!s_bind_counting) {
        s_bind_counting = true; /* A new window: the count starts at zero. */
        s_bind_cb_base = atomic_load(&s_cb_total);
        s_bind_count_log_us = now_us;
    } else if (now_us - s_bind_count_log_us >= 5000000LL) {
        s_bind_count_log_us = now_us;
        ESP_LOGI(TAG, "bind window: %u message(s) reached the receive callback in this window",
                 atomic_load(&s_cb_total) - s_bind_cb_base);
    }
    if (pwr_touch_logic_deadline(&s_logic) <= now_us) {
        pwr_touch_logic_tick(&s_logic, now_us, &s_fx);
        settle(out, now_us);
    }
}

pwr_touch_cmd_result_t pwr_touch_bind_start(int64_t now_us, pwr_touch_owner_fx_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!s_started) {
        return PWR_TOUCH_CMD_UNAVAILABLE;
    }
    memset(&s_in, 0, sizeof(s_in));
    s_in.kind = PWR_TOUCH_EV_BIND_START;
    feed(now_us, out);
    return s_logic.state == PWR_TOUCH_BINDING ? PWR_TOUCH_CMD_OK : PWR_TOUCH_CMD_UNAVAILABLE;
}

pwr_touch_cmd_result_t pwr_touch_unbind(int64_t now_us, pwr_touch_owner_fx_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!s_started) {
        return PWR_TOUCH_CMD_UNAVAILABLE;
    }
    memset(&s_in, 0, sizeof(s_in));
    s_in.kind = PWR_TOUCH_EV_UNBIND;
    feed(now_us, out);
    return s_logic.rec_kind == PWR_TOUCH_REC_ERASE ? PWR_TOUCH_CMD_ERASE_PENDING : PWR_TOUCH_CMD_OK;
}

void pwr_touch_preference(bool prefer_touch, int64_t now_us, pwr_touch_owner_fx_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!s_started) {
        return;
    }
    memset(&s_in, 0, sizeof(s_in));
    s_in.kind = PWR_TOUCH_EV_PREFERENCE;
    s_in.ok = prefer_touch;
    feed(now_us, out);
}

int64_t pwr_touch_deadline(int64_t now_us)
{
    int64_t t; /* Earliest due time. */

    if (!s_started) {
        return s_logic_ready ? pwr_touch_logic_deadline(&s_logic) : INT64_MAX; /* HTTP presence expiry only. */
    }
    t = pwr_touch_logic_deadline(&s_logic);
    if (s_logic.state == PWR_TOUCH_BINDING && now_us + 50000 < t) {
        t = now_us + 50000; /* The network manager acknowledges a dwell by status, so poll it often while binding. */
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
        return "admitted: bind reply";
    case PWR_TOUCH_REASON_NONE:
    default:
        return "";
    }
}

void pwr_touch_log_diag(const pwr_touch_diag_t *diag, int64_t now_us)
{
    char hex[PWR_TOUCH_DIAG_DATA * 3 + 1]; /* Data bytes as hex text. */
    size_t i;                              /* Byte index. */
    unsigned reason = (unsigned)diag->reason; /* Class index. */
    bool bench;                            /* True for the safe short commands that serial capture keeps each. */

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
