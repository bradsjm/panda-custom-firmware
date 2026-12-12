/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Printer-data sharing task. It owns the UDP socket on PD_RELAY_PORT, applies the snapshots of
 * another Panda device for the bound printer, and sends CLAIM and SNAPSHOT while this device holds
 * the printer connection. The role and wire logic is in pd_relay_logic.c; this file is the glue.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#include "pd.h"
#include "pd_bambu_parse.h"
#include "pd_relay.h"

/** Log tag of this module. */
static const char *TAG = "ps_relay";

/** Time between two OFFLINE link reports while the station is down, in microseconds. */
#define OFFLINE_REPORT_US 2000000LL
/** Retry delay after a socket failure, in microseconds. */
#define SOCKET_RETRY_US 5000000LL
/** Datagrams handled in one loop before the task sleeps again. */
#define RECV_BATCH 8
/** Time between two station RSSI samples, in microseconds. */
#define RSSI_SAMPLE_US 1000000LL
/** Fixed-point scale of the RSSI average: 8 fraction bits. */
#define RSSI_Q 256
/** The RSSI average moves by 1/RSSI_ALPHA_DIV of the difference per sample. */
#define RSSI_ALPHA_DIV 8
/** Bytes at the end of a SNAPSHOT that do not count as a data change: the RSSI and AGE_S fields. */
#define SNAP_VOLATILE_TAIL 7

/** Hand-over state between the printer owner and the relay task. */
typedef struct {
    bool bound;                  /**< The settings bind a printer that the Bambu client can reach. */
    char serial[PD_LEN_SERIAL];  /**< Bound printer serial. */
    bool clear_lock;             /**< A retry was requested; the auth lock has to be cleared. */
    bool want_request;           /**< A REQUEST_FULL has to be broadcast. */
    pd_relay_status_t status;    /**< Copy for pd_relay_status(). */
} shared_t;

/** Protects s_shared. Never held while calling another module. */
static SemaphoreHandle_t s_lock;
/** Shared hand-over state. */
static shared_t s_shared;
/** Relay task handle. */
static TaskHandle_t s_task;

/** Smoothed station RSSI of this device: exponential average in fixed point. */
typedef struct {
    bool seeded;      /**< The first sample was taken. */
    int32_t avg_q;    /**< Average in dBm times RSSI_Q. */
} rssi_filter_t;

/** Forgets the average, so the next sample seeds it. */
static void rssi_reset(rssi_filter_t *f)
{
    f->seeded = false;
    f->avg_q = 0;
}

/** Adds one sample in dBm: the first one seeds the average, the next ones move it by 1/8. */
static void rssi_add(rssi_filter_t *f, int8_t dbm)
{
    /* Sample in fixed point. */
    int32_t x = (int32_t)dbm * RSSI_Q;
    if (!f->seeded) {
        f->avg_q = x;
        f->seeded = true;
    } else {
        f->avg_q += (x - f->avg_q) / RSSI_ALPHA_DIV;
    }
}

/** Returns the average rounded to dBm, or -128 while no sample was taken. */
static int8_t rssi_value(const rssi_filter_t *f)
{
    if (!f->seeded) {
        return (int8_t)PD_RELAY_RSSI_UNKNOWN;
    }
    /* Round half up on the fixed-point value; the shift floors for negative numbers too. */
    return (int8_t)((f->avg_q + RSSI_Q / 2) >> 8);
}

/** Writes a dotted IPv4 address of a network-order value into buf and returns buf. */
static const char *ip_text(uint32_t ip, char *buf, size_t len)
{
    /* Address in lwIP form. */
    struct in_addr a = {.s_addr = ip};
    return inet_ntop(AF_INET, &a, buf, len) ? buf : "";
}

/** Opens the UDP socket on PD_RELAY_PORT. Returns the descriptor or -1. */
static int open_socket(void)
{
    /* Socket descriptor, option value, receive timeout, and the local address. */
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    int one = 1;
    struct timeval tv = {.tv_sec = 0, .tv_usec = 100000};
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(PD_RELAY_PORT), .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (s < 0) {
        ESP_LOGW(TAG, "socket failed: errno %d", errno);
        return -1;
    }
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        ESP_LOGW(TAG, "bind failed: errno %d", errno);
        close(s);
        return -1;
    }
    return s;
}

/** Sends one packet to the broadcast address. A failure is logged at debug level only. */
static void send_packet(int sock, const uint8_t *buf, size_t len)
{
    /* Broadcast destination. */
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(PD_RELAY_PORT), .sin_addr.s_addr = htonl(INADDR_BROADCAST)};
    if (len == 0) {
        return;
    }
    if (sendto(sock, buf, len, 0, (struct sockaddr *)&to, sizeof(to)) < 0) {
        ESP_LOGD(TAG, "sendto failed: errno %d", errno);
    }
}

/** Copies the role and the followed device into the shared status. */
static void publish_status(const pd_relay_logic_t *rl, int64_t now_us)
{
    /* Status to publish. */
    pd_relay_status_t st;
    memset(&st, 0, sizeof(st));
    st.role = rl->role;
    st.self_rssi = rl->self.rssi;
    st.peer_rssi = (int8_t)PD_RELAY_RSSI_UNKNOWN;
    if ((rl->role == PD_RELAY_LISTEN || rl->role == PD_RELAY_CLAIM || rl->role == PD_RELAY_FOLLOW) &&
        pd_rl_peer_alive(rl, now_us)) {
        ip_text(rl->snap_ip, st.peer_ip, sizeof(st.peer_ip));
        st.peer_rssi = rl->snap_from.rssi;
        /* The followed device reported its revision, so a heater can tell whether it carries material data. */
        st.rev_valid = true;
        st.rev = rl->snap_from.rev;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_shared.status = st;
    xSemaphoreGive(s_lock);
}

/** Keeps the direct Bambu connection in step with the role. Called on every loop iteration. */
static void sync_direct(const pd_relay_logic_t *rl, bool *last_direct)
{
    if ((rl->role == PD_RELAY_DIRECT) != *last_direct) {
        *last_direct = rl->role == PD_RELAY_DIRECT;
        pd_printer_relay_direct(*last_direct);
    }
}

/**
 * Logs one event when the role moved into OFF, DIRECT, or FOLLOW, and updates *prev.
 * LISTEN and CLAIM entries are not logged, and a role that did not change is not logged.
 */
static void log_role_change(const pd_relay_logic_t *rl, pd_relay_role_t *prev, const char *serial, int64_t now_us)
{
    /* New role, and the previous role that the message names. */
    pd_relay_role_t role = rl->role;
    pd_relay_role_t was = *prev;
    *prev = role;
    if (role == was || (role != PD_RELAY_OFF && role != PD_RELAY_DIRECT && role != PD_RELAY_FOLLOW)) {
        return;
    }
    /* Text of the peer address, empty when no peer is known. */
    char peer[PD_LEN_IP] = "";
    /* Signal that the peer reported, unknown when no live sender. */
    int8_t peer_rssi = (int8_t)PD_RELAY_RSSI_UNKNOWN;
    if (pd_rl_peer_alive(rl, now_us)) {
        ip_text(rl->snap_ip, peer, sizeof(peer));
        peer_rssi = rl->snap_from.rssi;
    } else if (rl->inc.valid && now_us - rl->inc.us <= PD_RELAY_PEER_US && rl->inc.ip != 0) {
        ip_text(rl->inc.ip, peer, sizeof(peer));
        peer_rssi = rl->inc.rssi;
    } else if (rl->cand.valid && now_us - rl->cand.us <= PD_RELAY_PEER_US && rl->cand.ip != 0) {
        ip_text(rl->cand.ip, peer, sizeof(peer));
        peer_rssi = rl->cand.rssi;
    }
    /* Peer part of the message: address and both signals, or only the own signal. */
    char detail[PD_LEN_IP + 32] = "";
    if (peer[0] != 0) {
        snprintf(detail, sizeof(detail), " peer %s %d/%d dBm", peer, rl->self.rssi, peer_rssi);
    } else {
        snprintf(detail, sizeof(detail), " %d dBm", rl->self.rssi);
    }
    if (rl->auth_lock && role == PD_RELAY_FOLLOW) {
        pd_log_event(PD_LOG_INFO, "Relay %s->%s%s SN %s access code rejected", pd_relay_role_name(was),
                     pd_relay_role_name(role), detail, serial);
    } else {
        pd_log_event(PD_LOG_INFO, "Relay %s->%s%s SN %s", pd_relay_role_name(was), pd_relay_role_name(role), detail,
                     serial);
    }
}

/** Handles one received datagram. Called without the lock. */
static void handle_packet(pd_relay_logic_t *rl, const uint8_t *buf, size_t len, uint32_t ip, int64_t now_us,
                          uint32_t *logged_ip)
{
    /* Decoded header, snapshot, and the follower job counter. */
    pd_relay_hdr_t h;              /* Decoded packet header. */
    pd_printer_snapshot_t snap;    /* Decoded SNAPSHOT body. */
    uint32_t peer_gen = 0;         /* Job counter of the sender. */
    bool new_job = false;          /* Set when the sender started a new job. */
    if (!pd_relay_decode_hdr(buf, len, &h)) {
        return;
    }
    if (h.type == PD_RELAY_T_SNAPSHOT && !pd_relay_decode_snapshot(buf, len, now_us, &snap, &peer_gen)) {
        return;
    }
    /* What this packet means for the role. */
    pd_relay_heard_t heard = pd_rl_heard(rl, &h, ip, peer_gen, now_us, &new_job);
    if (heard == PD_RELAY_HEARD_APPLY) {
        pd_printer_relay_input(h.serial, &snap, new_job);
        if (ip != *logged_ip) {
            /* Address of the device that supplies the printer data. */
            char addr[PD_LEN_IP];
            pd_log_event(PD_LOG_INFO, "Printer data from Panda device %s (SN %s)", ip_text(ip, addr, sizeof(addr)),
                         h.serial);
            *logged_ip = ip;
        }
    } else if (heard == PD_RELAY_HEARD_REQUEST) {
        /* The 5 min rule of the printer owner applies here. */
        pd_printer_request_full();
    }
}

/** Relay task: one socket, the role decision, and the packets of the bound printer. */
static void relay_task(void *arg)
{
    (void)arg;
    /* Socket descriptor, -1 when closed. Retry time after a socket failure. */
    int sock = -1;
    int64_t open_retry_us = 0;
    /* A socket fault was reported, so the 5 s retries stay quiet until a socket opens again. */
    bool sock_fault_logged = false;
    /* Receive buffer, the source address, and its length. */
    uint8_t buf[PD_RELAY_MAX_PKT];
    struct sockaddr_in from;
    /* Role state of this task, its MAC, and the listen jitter. */
    pd_relay_logic_t rl;
    uint8_t mac[6];
    uint32_t jitter;
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    pd_rl_init(&rl, mac, PD_RELAY_PROTO_REV);
    jitter = esp_random() % (PD_RELAY_JITTER_MAX_US + 1);
    /* Last encoded snapshot, for the change detection. */
    uint8_t last[PD_RELAY_MAX_PKT];
    size_t last_len = 0;
    /* Previous role, the direct flag it asked for, and the logged follower IP. */
    pd_relay_role_t prev = PD_RELAY_OFF;
    bool last_direct = false;
    uint32_t logged_ip = 0;
    /* Time of the last OFFLINE report while the station is down. */
    int64_t offline_us = 0;
    /* Smoothed station RSSI and the time of its last sample. */
    rssi_filter_t rssi;
    int64_t rssi_us = 0;
    rssi_reset(&rssi);

    for (;;) {
        /* Current time and the config copy from the printer owner. */
        int64_t now = esp_timer_get_time();
        bool bound, clear_lock, want_request;
        char serial[PD_LEN_SERIAL];
        xSemaphoreTake(s_lock, portMAX_DELAY);
        bound = s_shared.bound;
        snprintf(serial, sizeof(serial), "%s", s_shared.serial);
        clear_lock = s_shared.clear_lock;
        s_shared.clear_lock = false;
        want_request = s_shared.want_request;
        s_shared.want_request = false;
        xSemaphoreGive(s_lock);

        /* Station state and whether the bound printer allows a sharing socket. */
        bool up = pd_net_sta_up();
        bool allow_socket = bound && up;

        /* Open or close the socket before the role decision, so its result gates the election. */
        if (!allow_socket) {
            if (sock >= 0) {
                close(sock);
                sock = -1;
            }
        } else if (sock < 0 && (open_retry_us == 0 || now >= open_retry_us)) {
            sock = open_socket();
            open_retry_us = sock < 0 ? now + SOCKET_RETRY_US : 0;
            if (sock < 0) {
                if (!sock_fault_logged) {
                    sock_fault_logged = true;
                    pd_log_event(PD_LOG_WARN, "Relay socket failed to open; sharing paused");
                }
            } else {
                sock_fault_logged = false;
            }
        }
        /* The role logic has no authority without the socket that carries the election. */
        bool active = allow_socket && sock >= 0;
        pd_rl_config(&rl, active, serial, clear_lock, now, jitter);
        if (!up) {
            rssi_reset(&rssi);
            rssi_us = 0;
        } else if (rssi_us == 0 || now - rssi_us >= RSSI_SAMPLE_US) {
            /* Station status for the signal strength; 0 means the driver has no value. */
            pd_net_status_t net;
            rssi_us = now;
            pd_net_status(&net);
            if (net.rssi != 0) {
                rssi_add(&rssi, net.rssi);
            }
        }
        pd_rl_set_rssi(&rl, rssi_value(&rssi), now);
        /* A lost station or socket makes the role OFF: the client has to stop before they return. */
        sync_direct(&rl, &last_direct);

        /* The disabled Bambu client no longer reports a station drop, so report it here. */
        if (bound && !up && (offline_us == 0 || now - offline_us >= OFFLINE_REPORT_US)) {
            offline_us = now;
            pd_printer_bambu_link(pd_printer_bambu_epoch(), PD_LINK_OFFLINE);
        } else if (up) {
            offline_us = 0;
        }

        if (!active) {
            pd_rl_tick(&rl, now, PD_LINK_OFF, false);
            sync_direct(&rl, &last_direct);
            /* A lost station or socket reaches the log here as one OFF entry. */
            log_role_change(&rl, &prev, serial, now);
            publish_status(&rl, now);
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
            continue;
        }

        /* Receive: one blocking read, then a few more while data is present. */
        for (int i = 0; i < RECV_BATCH; i++) {
            /* Source address length for this call. */
            socklen_t from_len = sizeof(from);
            /* Length of the received datagram, or -1. */
            int n = recvfrom(sock, buf, sizeof(buf), i == 0 ? 0 : MSG_DONTWAIT, (struct sockaddr *)&from, &from_len);
            if (n < 0) {
                if (i == 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                    ESP_LOGW(TAG, "recvfrom failed: errno %d", errno);
                    if (!sock_fault_logged) {
                        sock_fault_logged = true;
                        pd_log_event(PD_LOG_WARN, "Relay socket receive failed; sharing paused");
                    }
                    close(sock);
                    sock = -1;
                    open_retry_us = now + SOCKET_RETRY_US;
                }
                break;
            }
            if (n == 0) {
                continue;
            }
            handle_packet(&rl, buf, (size_t)n, from.sin_addr.s_addr, esp_timer_get_time(), &logged_ip);
        }
        /* The receive loop may have taken time, so refresh the clock before the send decisions. */
        now = esp_timer_get_time();
        if (sock < 0) {
            publish_status(&rl, now);
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
            continue;
        }

        if (want_request) {
            send_packet(sock, buf, pd_relay_encode(buf, sizeof(buf), PD_RELAY_T_REQUEST_FULL, serial, &rl.self, NULL, NULL, now));
        }

        /* Snapshot of the direct connection, the send decision, and the packet itself. */
        pd_printer_snapshot_t snap;
        uint8_t cur[PD_RELAY_MAX_PKT];
        size_t cur_len = 0;
        bool changed = false;
        pd_relay_send_t send;
        if (rl.role == PD_RELAY_DIRECT) {
            pd_printer_get(&snap);
            now = esp_timer_get_time(); /* A measurement can arrive while the task waits for the snapshot. */
            cur_len = pd_relay_encode(cur, sizeof(cur), PD_RELAY_T_SNAPSHOT, serial, &rl.self, &snap, NULL, now);
            changed = cur_len > SNAP_VOLATILE_TAIL &&
                      (cur_len != last_len || memcmp(cur, last, cur_len - SNAP_VOLATILE_TAIL) != 0);
            send = pd_rl_tick(&rl, now, snap.link, changed);
        } else {
            send = pd_rl_tick(&rl, now, PD_LINK_OFF, false);
        }
        if (send == PD_RELAY_SEND_CLAIM) {
            /* Incumbent flag and frozen election RSSI that the role logic chose for this CLAIM. */
            pd_relay_elect_t elect;
            pd_rl_claim_elect(&rl, &elect);
            send_packet(sock, buf, pd_relay_encode(buf, sizeof(buf), PD_RELAY_T_CLAIM, serial, &rl.self, NULL, &elect, now));
        } else if (send == PD_RELAY_SEND_SNAPSHOT && cur_len > 0) {
            send_packet(sock, cur, cur_len);
            memcpy(last, cur, cur_len);
            last_len = cur_len;
        }

        /* Role effects. */
        sync_direct(&rl, &last_direct);
        log_role_change(&rl, &prev, serial, now);
        if (rl.role == PD_RELAY_DIRECT || rl.role == PD_RELAY_OFF) {
            logged_ip = 0;
        }
        if (rl.role == PD_RELAY_FOLLOW && rl.auth_lock && !pd_rl_peer_alive(&rl, now)) {
            /* No other device can supply data: show the access-code note instead of stale data. */
            pd_printer_get(&snap);
            if (snap.link != PD_LINK_AUTH_FAILED) {
                pd_printer_bambu_link(pd_printer_bambu_epoch(), PD_LINK_AUTH_FAILED);
            }
        }
        publish_status(&rl, now);
    }
}

esp_err_t pd_relay_start(void)
{
    if (s_lock) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        return ESP_ERR_NO_MEM;
    }
    memset(&s_shared, 0, sizeof(s_shared));
    s_shared.status.role = PD_RELAY_OFF;
    s_shared.status.self_rssi = (int8_t)PD_RELAY_RSSI_UNKNOWN;
    s_shared.status.peer_rssi = (int8_t)PD_RELAY_RSSI_UNKNOWN;
    if (xTaskCreate(relay_task, "ps_relay", 5120, NULL, 4, &s_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void pd_relay_apply(bool bound, const char *serial, bool retry)
{
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_shared.bound = bound;
    snprintf(s_shared.serial, sizeof(s_shared.serial), "%s", serial);
    if (retry) {
        s_shared.clear_lock = true;
    }
    xSemaphoreGive(s_lock);
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
}

esp_err_t pd_relay_request_full(void)
{
    if (!s_lock) {
        return ESP_ERR_INVALID_STATE;
    }
    /* Role read under the lock. */
    pd_relay_role_t role;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    role = s_shared.status.role;
    if (role != PD_RELAY_LISTEN && role != PD_RELAY_CLAIM && role != PD_RELAY_FOLLOW) {
        xSemaphoreGive(s_lock);
        return ESP_ERR_INVALID_STATE;
    }
    s_shared.want_request = true;
    xSemaphoreGive(s_lock);
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
    return ESP_OK;
}

void pd_relay_status(pd_relay_status_t *out)
{
    if (!s_lock) {
        memset(out, 0, sizeof(*out));
        out->role = PD_RELAY_OFF;
        out->self_rssi = (int8_t)PD_RELAY_RSSI_UNKNOWN;
        out->peer_rssi = (int8_t)PD_RELAY_RSSI_UNKNOWN;
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_shared.status;
    xSemaphoreGive(s_lock);
}
