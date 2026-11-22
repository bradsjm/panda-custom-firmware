/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host implementations of the ESP-IDF and owner calls that pwr_touch.c makes. Only the driver boundary is faked: the
// ESP-NOW send result, the NVS blob store, the clock, and the station address. The adapter itself is the real product
// file, so the unbind path under a failed send is executed as shipped.
#include <stdarg.h>
#include <string.h>

#include "esp_log.h"
#include "esp_now.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "pd.h"
#include "pwr_control.h"

int fake_espnow_send_err = ESP_OK;
int fake_espnow_sent;
int fake_espnow_deleted;
int64_t fake_now_us;
int fake_nvs_erased;
int fake_nvs_written;
int fake_net_requests;

/** The one stored peer-record blob of the fake NVS. */
static uint8_t s_blob[32];
/** Length of s_blob; 0 means no record. */
static size_t s_blob_len;

void host_log(const char *tag, const char *fmt, ...)
{
    (void)tag;
    (void)fmt;
}

int64_t esp_timer_get_time(void)
{
    return fake_now_us;
}

esp_err_t esp_wifi_get_mac(wifi_interface_t ifx, uint8_t mac[6])
{
    static const uint8_t own[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};

    (void)ifx;
    memcpy(mac, own, sizeof(own));
    return ESP_OK;
}

/* ---------------------------------------------------------------------------------------- ESP-NOW boundary */

static esp_now_recv_cb_t s_recv_cb;
static esp_now_send_cb_t s_send_cb;

esp_err_t esp_now_init(void)
{
    return ESP_OK;
}

esp_err_t esp_now_deinit(void)
{
    return ESP_OK;
}

esp_err_t esp_now_register_recv_cb(esp_now_recv_cb_t cb)
{
    s_recv_cb = cb;
    return ESP_OK;
}

esp_err_t esp_now_register_send_cb(esp_now_send_cb_t cb)
{
    s_send_cb = cb;
    return ESP_OK;
}

esp_err_t esp_now_set_pmk(const uint8_t *pmk)
{
    (void)pmk;
    return ESP_OK;
}

esp_err_t esp_now_add_peer(const esp_now_peer_info_t *peer)
{
    (void)peer;
    return ESP_OK;
}

esp_err_t esp_now_del_peer(const uint8_t *peer_addr)
{
    (void)peer_addr;
    fake_espnow_deleted++;
    return ESP_OK;
}

esp_err_t esp_now_fetch_peer(bool from_head, esp_now_peer_info_t *peer)
{
    (void)from_head;
    (void)peer;
    return ESP_ERR_ESPNOW_NOT_FOUND;
}

esp_err_t esp_now_send(const uint8_t *peer_addr, const uint8_t *data, size_t len)
{
    (void)peer_addr;
    (void)data;
    (void)len;
    fake_espnow_sent++;
    return fake_espnow_send_err;
}

/* ---------------------------------------------------------------------------------------- NVS boundary */

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h)
{
    (void)ns;
    (void)mode;
    *h = 1;
    return ESP_OK;
}

esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *len)
{
    (void)h;
    (void)key;
    if (s_blob_len == 0) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (out == NULL) {
        *len = s_blob_len;
        return ESP_OK;
    }
    if (*len < s_blob_len) {
        return ESP_ERR_INVALID_ARG;
    }
    memcpy(out, s_blob, s_blob_len);
    *len = s_blob_len;
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *val, size_t len)
{
    (void)h;
    (void)key;
    if (len > sizeof(s_blob)) {
        return ESP_ERR_INVALID_ARG;
    }
    memcpy(s_blob, val, len);
    s_blob_len = len;
    fake_nvs_written++;
    return ESP_OK;
}

esp_err_t nvs_erase_key(nvs_handle_t h, const char *key)
{
    (void)h;
    (void)key;
    if (s_blob_len == 0) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    s_blob_len = 0;
    fake_nvs_erased++;
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t h)
{
    (void)h;
    return ESP_OK;
}

void nvs_close(nvs_handle_t h)
{
    (void)h;
}

void fake_nvs_seed(const void *blob, size_t len)
{
    memcpy(s_blob, blob, len);
    s_blob_len = len;
    fake_nvs_written = 0;
}

/* ---------------------------------------------------------------------------------------- owner and core seams */

esp_err_t pwr_control_touch_rx_open(void)
{
    return ESP_OK;
}

esp_err_t pwr_control_touch_rx(const pwr_touch_rx_t *rx)
{
    (void)rx;
    return ESP_OK;
}

void pwr_control_touch_rx_drop(void)
{
}

void pd_log_event(pd_log_level_t level, const char *fmt, ...)
{
    (void)level;
    (void)fmt;
}

void pd_net_touch_request(const pd_net_touch_request_t *request)
{
    (void)request;
    fake_net_requests++;
}

void pd_net_touch_status(pd_net_touch_status_t *out)
{
    memset(out, 0, sizeof(*out));
}

/* Keep the callback pointers referenced so the compiler does not warn about the stored values. */
void stubs_callbacks_registered(void)
{
    (void)s_recv_cb;
    (void)s_send_cb;
}
