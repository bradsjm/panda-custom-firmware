/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host stub of esp_now.h: the driver boundary of the Panda Touch adapter. fake_espnow_send_err makes the next sends
// fail; fake_espnow_sent counts the attempts so a test can prove the failing path ran.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#define ESP_NOW_KEY_LEN 16
#define ESP_NOW_MAX_ENCRYPT_PEER_NUM 6

typedef enum {
    ESP_NOW_SEND_SUCCESS = 0,
    ESP_NOW_SEND_FAIL,
} esp_now_send_status_t;

/** Receive metadata that the adapter copies. */
typedef struct {
    int8_t rssi;
    uint8_t channel;
} esp_now_rx_ctrl_t;

/** Receive info that the adapter copies. */
typedef struct {
    const uint8_t *src_addr;
    const uint8_t *des_addr;
    const esp_now_rx_ctrl_t *rx_ctrl;
} esp_now_recv_info_t;

/** Send info: the adapter ignores it. */
typedef struct {
    int unused;
} esp_now_send_info_t;

/** Peer description that the adapter fills. */
typedef struct {
    uint8_t peer_addr[6];
    uint8_t lmk[ESP_NOW_KEY_LEN];
    uint8_t channel;
    int ifidx;
    bool encrypt;
} esp_now_peer_info_t;

#define ESP_ERR_ESPNOW_EXIST 0x3001
#define ESP_ERR_ESPNOW_NOT_FOUND 0x3002

typedef void (*esp_now_recv_cb_t)(const esp_now_recv_info_t *info, const uint8_t *data, int len);
typedef void (*esp_now_send_cb_t)(const esp_now_send_info_t *info, esp_now_send_status_t status);

esp_err_t esp_now_init(void);
esp_err_t esp_now_deinit(void);
esp_err_t esp_now_register_recv_cb(esp_now_recv_cb_t cb);
esp_err_t esp_now_register_send_cb(esp_now_send_cb_t cb);
esp_err_t esp_now_set_pmk(const uint8_t *pmk);
esp_err_t esp_now_add_peer(const esp_now_peer_info_t *peer);
esp_err_t esp_now_del_peer(const uint8_t *peer_addr);
esp_err_t esp_now_fetch_peer(bool from_head, esp_now_peer_info_t *peer);
esp_err_t esp_now_send(const uint8_t *peer_addr, const uint8_t *data, size_t len);

/** Error that esp_now_send returns: ESP_OK to succeed, any other value to fail. */
extern int fake_espnow_send_err;
/** Number of esp_now_send calls. */
extern int fake_espnow_sent;
/** Number of successful esp_now_del_peer calls. */
extern int fake_espnow_deleted;
