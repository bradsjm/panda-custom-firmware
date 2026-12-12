/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Network: Wi-Fi station plus setup hotspot, mDNS, captive DNS, and Wi-Fi scan.
 * Owner: core. Contract: pd.h "Network". Behavior: hotspot rules below.
 *
 * Hotspot rules (ap_mode auto): on at once while the first-use setup is not done, or when no station
 * SSID is stored, or when the station has no IP after 15 s. Off again 30 s after the station gets an
 * IP, once no hotspot client is connected. ap_mode always keeps it on. ap_mode off keeps it off
 * unless the button forced it.
 *
 * Join rules: a saved Wi-Fi change or the retry command starts a join at once. A background join
 * waits only while a hotspot client is connected or the hotspot was busy within the last 30 s, so a
 * saved network rejoins after a restart before the setup is done.
 *
 * Recovery rules: when a saved network has had no address for 10 minutes and the last join failed in the key
 * handshake, the manager restarts the Wi-Fi driver (stop and start), at most once per 10 minutes, and never while a
 * hotspot client, a scan, or a Touch bind lease uses the radio. A restart clears a station that the router keeps
 * rejecting until the chip restarts. The loss of a working connection is saved in NVS (reason, signal, router, time
 * since start, firmware version) and logged at the next start, so the reason survives a restart.
 *
 * One task ("pd_net") evaluates the rules once per second and runs all Wi-Fi mode changes.
 * Event handlers only record facts and wake the task. Public functions never block on Wi-Fi.
 *
 * Touch policy (power family only): the Panda Touch link asks through pd_net_touch_request() for exclusive binding on
 * one channel. The manager task alone then quiesces the station and moves the radio to that channel. A bound Touch
 * never changes the station: the firmware does not scan, pin, or disconnect a connected station. Every family builds
 * the pure pd_net_policy.c and calls its background-join rule; only the power family calls the Touch manager part.
 *
 * Captive DNS: the "ps_dns" task exists only while the hotspot runs. Only the startup code and then the
 * manager task start or stop it. The hotspot-on path starts it, the hotspot-off path stops it before the
 * mode change, and each manager pass starts it again when it is missing while the hotspot runs.
 */
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mdns.h"
#include "nvs.h"

#include "pd.h"
/* The private DNS server interface and the pure background-join rule: every family calls pd_netpol_background_join_ok(). */
#include "pd_net_internal.h"
#include "pd_net_policy.h"

/** Log tag of this module. */
static const char *TAG = "ps_net";

/** Largest number of scan results kept. */
#define PD_SCAN_MAX 24
/** Largest number of access points read from one scan before filtering. */
#define PD_SCAN_RAW_MAX 40
/** Station must lack an IP this long before the hotspot opens in auto mode, in microseconds. */
#define AP_ON_DELAY_US (15LL * 1000000LL)
/** Hotspot stays on this long after the station got an IP, and background joins wait this long after the last hotspot client, in microseconds. */
#define AP_OFF_DELAY_US (30LL * 1000000LL)
/** A join attempt without an IP address is abandoned after this time, in microseconds. A normal join takes under 5 s. */
#define JOIN_TIMEOUT_US (15LL * 1000000LL)
/** First station reconnect delay in milliseconds. */
#define BACKOFF_MIN_MS 2000
/** Longest station reconnect delay in milliseconds. */
#define BACKOFF_MAX_MS 30000
/** Scan start attempts before the scan is given up. One attempt per second. */
#define SCAN_TRIES 10
/** DHCP server option value that offers the DNS server address (OFFER_DNS in dhcpserver.h). */
#define DHCPS_OFFER_DNS 0x02
/** Longest wait of a radio hold for a running manager pass, in milliseconds. One pass can sleep 500 ms before a
 * settings apply. */
#define RADIO_HOLD_WAIT_MS 2000
/** Time with no address and failing key handshakes before the manager restarts the Wi-Fi driver, in microseconds. */
#define DRIVER_RESTART_AFTER_US (10LL * 60LL * 1000000LL)
/** NVS namespace shared with the settings module; it holds the saved Wi-Fi loss record. */
#define NET_LOSS_NS "psfw"
/** NVS key of the saved Wi-Fi loss record. */
#define NET_LOSS_KEY "netloss"
/** Layout version of the saved Wi-Fi loss record. */
#define NET_LOSS_VERSION 1

/** Last loss of a working station connection, saved raw in NVS so it survives a restart. */
typedef struct {
    uint8_t version;   /**< Layout version, NET_LOSS_VERSION. */
    uint8_t reason;    /**< Driver disconnect reason code. */
    int8_t rssi;       /**< Router signal at the loss in dBm. */
    uint8_t bssid[6];  /**< Address of the router access point. */
    uint8_t pad[3];    /**< Zero padding up to the next 4-byte field. */
    uint32_t uptime_s; /**< Seconds since the start of the firmware that lost the connection. */
    char fw[16];       /**< Version of that firmware, NUL terminated. */
} net_loss_t;

/** The record is stored raw, so it must not gain padding. */
_Static_assert(sizeof(net_loss_t) == 32, "net_loss_t must not have padding");

/** Lock for every shared variable below. Held only for short copies. */
static SemaphoreHandle_t s_lock;
/** Serializes one manager pass with pd_net_radio_hold(): a hold starts only between passes. */
static SemaphoreHandle_t s_pass_lock;
/** True while a firmware upload holds the radio (written under s_pass_lock, read by the manager task). */
static bool s_radio_hold;
/** Set before a hold waits for s_pass_lock, so a running pass stops before any disruptive call. */
static atomic_bool s_hold_req;
/** Default station network interface. */
static esp_netif_t *s_sta_netif;
/** Default hotspot network interface. */
static esp_netif_t *s_ap_netif;
/** Handle of the manager task, used to wake it. */
static TaskHandle_t s_task;
/** True once pd_net_start() finished. */
static bool s_started;
/** True while the Wi-Fi driver runs. The captive DNS needs it. Written by pd_net_start() and the manager task only. */
static bool s_driver_started;
/** True when a driver restart stopped the driver and its start has not succeeded yet (manager task only). */
static bool s_driver_start_due;

/** Settings fields that the network module reads. Every other member never reaches this module. */
typedef struct {
    char hostname[PD_LEN_HOST]; /**< mDNS and DHCP hostname. */
    bool setup_done;            /**< True after the first-use setup finished. */
    char sta_ssid[PD_LEN_SSID]; /**< Home Wi-Fi SSID. Empty means not configured. */
    char sta_pass[PD_LEN_PASS]; /**< Home Wi-Fi password. */
    pd_ap_mode_t ap_mode;       /**< Hotspot behavior. */
    char ap_ssid[PD_LEN_SSID];  /**< Hotspot SSID. */
    char ap_pass[PD_LEN_PASS];  /**< Hotspot password. */
    char ap_ip[PD_LEN_IP];      /**< Hotspot IPv4 address, empty means the default. */
} net_cfg_t;

/** Cached copy of the network settings. Only the net_cfg_t fields are read. */
static net_cfg_t s_cfg;
/** Scratch settings record of handle_apply and pd_net_start, off the manager task stack. */
static pd_settings_t s_read;
/** Station MAC as 12 lowercase hex digits plus the terminating zero. */
static char s_mac_id[13];

/** True while the station has an IP address. Read without the lock by pd_net_sta_up(). */
static volatile bool s_sta_up;
/** Station IPv4 address text, empty when not connected. */
static char s_sta_ip[PD_LEN_IP];
/** Signal strength of the associated station in dBm, 0 when not associated. Under s_lock. */
static int8_t s_sta_rssi;
/** Last join failure in plain words, empty when none. */
static char s_sta_error[48];
/** True while a join attempt is running and has no IP yet. */
static bool s_connecting;
/** esp_timer time when the current join attempt started. */
static int64_t s_conn_start_us;
/** esp_timer time before which no new join attempt starts. */
static int64_t s_retry_at_us;
/** Current reconnect delay in milliseconds. */
static uint32_t s_backoff_ms = BACKOFF_MIN_MS;
/** True when the next disconnect event comes from our own esp_wifi_disconnect() call. */
static bool s_self_disc;
/** True when the station driver configuration must be written before the next join. */
static bool s_sta_reconfig;
/** esp_timer time since which the station has no IP, 0 while it has one. */
static int64_t s_down_since_us;
/** esp_timer time when the station last got an IP address. */
static int64_t s_ip_since_us;
/** True when the last join failed in the key handshake after the router accepted the association. Under s_lock. */
static bool s_handshake_fail;
/** esp_timer time of the last Wi-Fi driver restart, 0 when none ran. Under s_lock. */
static int64_t s_driver_restart_us;
#ifdef PD_FAMILY_POWER
/** Wi-Fi driver restarts since start, published to the Touch link so it installs its ESP-NOW peers again. Under s_lock. */
static uint32_t s_driver_gen;
#endif
/** Loss record that waits for the manager task to save it. Under s_lock. */
static net_loss_t s_loss;
/** True while s_loss waits to be saved. Under s_lock. */
static bool s_loss_save;

/** True while the hotspot runs. Read without the lock by the DNS task. */
static volatile bool s_ap_on;
/** Number of stations connected to the hotspot. */
static int s_ap_clients;
/** True when a saved Wi-Fi change or the retry command asks for one join attempt. */
static bool s_join_now;
/** Cause of the pending explicit join attempt, for the serial log. */
static const char *s_join_cause = "save";
/** esp_timer time when a hotspot client was last seen or the hotspot started. */
static int64_t s_ap_quiet_us;
/** True after the button forced the hotspot on. Stays until restart. */
static bool s_force_ap;
/** Setting groups waiting for the manager task. */
static uint32_t s_pending_mask;

/** True while a scan is requested or running. */
static bool s_scan_busy;
/** True while the scan still has to be started by the manager task. */
static bool s_scan_want;
/** Failed scan start attempts so far. */
static int s_scan_tries;
/** Finished scan results, strongest first. */
static pd_wifi_ap_t s_scan[PD_SCAN_MAX];
/** Number of valid entries in s_scan. */
static size_t s_scan_n;

/** True after the held-back background join was logged, so the line appears once per hold (manager task only). */
static bool s_gate_logged;

#ifdef PD_FAMILY_POWER
_Static_assert((int)PD_NET_TOUCH_RELEASE == (int)PD_NETPOL_MODE_RELEASE &&
                  (int)PD_NET_TOUCH_BIND == (int)PD_NETPOL_MODE_BIND,
                  "pd_net_touch_mode_t must match pd_netpol_mode_t");

/** Latest request of the Touch link. Under s_lock. */
static pd_net_touch_request_t s_treq;
/** Touch channel manager state. Under s_lock. */
static pd_netpol_mgr_t s_tmgr;
/** Channel of the associated station, 0 when not associated. Under s_lock. */
static uint8_t s_sta_channel;
/** Primary channel of the radio, 0 when unknown. Under s_lock. */
static uint8_t s_radio_channel;
/** Legal channels of the country setting, written once at boot. The manager reads the cache under s_lock. */
static uint8_t s_tlegal[PD_NETPOL_CH_MAX];
/** Number of entries in s_tlegal. Under s_lock. */
static uint8_t s_tlegal_n;
/** Change callback of the power extension, set once by the owner. */
static void (*s_touch_notify)(void);

/** One accepted stock record waiting for the network owner. Under s_lock. */
typedef struct {
    bool pending;        /**< A request waits for an idle station. */
    uint32_t generation; /**< Generation that the completion publishes. */
    uint8_t channel;     /**< Station channel from record byte 108. */
} touch_record_req_t;

/** Latest accepted record request. Under s_lock. */
static touch_record_req_t s_trec_apply;
/** Generation of the latest completed record request. Under s_lock. */
static uint32_t s_trec_done_gen;
/** True after a record request reached a terminal driver result. Under s_lock. */
static bool s_trec_done;
/** True when the latest record driver application succeeded. Under s_lock. */
static bool s_trec_ok;

/** Applies one waiting stock record through the driver. Defined with the Touch policy code. */
static void touch_record_apply_tick(int64_t now_us);

/** Reports whether exclusive binding owns the radio. Defined with the Touch policy code. */
static bool touch_bind_active(void);
/** Publishes a network change to the registered extension callback. Defined with the Touch policy code. */
static void touch_notify(void);
#endif

/* ------------------------------------------------------------------------------------------
 * Small helpers
 * ---------------------------------------------------------------------------------------- */

/** Copies the network fields of src into the narrow manager configuration of dst. */
static void cfg_from_settings(net_cfg_t *dst, const pd_settings_t *src)
{
    snprintf(dst->hostname, sizeof(dst->hostname), "%s", src->hostname);
    dst->setup_done = src->setup_done;
    snprintf(dst->sta_ssid, sizeof(dst->sta_ssid), "%s", src->sta_ssid);
    snprintf(dst->sta_pass, sizeof(dst->sta_pass), "%s", src->sta_pass);
    dst->ap_mode = src->ap_mode;
    snprintf(dst->ap_ssid, sizeof(dst->ap_ssid), "%s", src->ap_ssid);
    snprintf(dst->ap_pass, sizeof(dst->ap_pass), "%s", src->ap_pass);
    snprintf(dst->ap_ip, sizeof(dst->ap_ip), "%s", src->ap_ip);
}

/** Wakes the manager task so it runs its checks now. */
static void wake_task(void)
{
    if (s_task != NULL) {
        xTaskNotifyGive(s_task);
    }
}

/** Returns the hotspot IP text from the network settings, falling back to the default when empty. */
static const char *ap_ip_text(const net_cfg_t *c)
{
    return c->ap_ip[0] != '\0' ? c->ap_ip : PD_AP_IP_DEFAULT;
}

/** Fills out with plain words for a Wi-Fi disconnect reason. Empty means keep the old text. */
static void reason_text(uint8_t reason, char *out, size_t len)
{
    switch (reason) {
    case WIFI_REASON_NO_AP_FOUND:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
        snprintf(out, len, "Network not found");
        break;
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
    case WIFI_REASON_GROUP_KEY_UPDATE_TIMEOUT:
    case WIFI_REASON_802_1X_AUTH_FAILED:
        snprintf(out, len, "Wrong password");
        break;
    case WIFI_REASON_AUTH_EXPIRE:
        snprintf(out, len, "The router did not answer the sign-in");
        break;
    case WIFI_REASON_ASSOC_FAIL:
    case WIFI_REASON_ASSOC_TOOMANY:
    case WIFI_REASON_CONNECTION_FAIL:
        snprintf(out, len, "The router refused the connection");
        break;
    case WIFI_REASON_BEACON_TIMEOUT:
        snprintf(out, len, "Lost the router signal");
        break;
    case WIFI_REASON_ASSOC_LEAVE:
        out[0] = '\0'; /* Our own disconnect call. Keep the earlier reason. */
        break;
    default:
        snprintf(out, len, "Could not join (code %u)", (unsigned)reason);
        break;
    }
}

/** Returns the station MAC as text, filling the cache on first use. */
const char *pd_net_mac_id(void)
{
    uint8_t mac[6] = {0}; /* Station MAC address. */

    if (s_mac_id[0] == '\0') {
        esp_read_mac(mac, ESP_MAC_WIFI_STA);
        snprintf(s_mac_id, sizeof(s_mac_id), "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3],
                 mac[4], mac[5]);
    }
    return s_mac_id;
}

bool pd_net_sta_up(void)
{
    return s_sta_up;
}

/** Returns true while the hotspot runs. Read by the captive DNS task without the lock. */
bool pd_net_ap_on(void)
{
    return s_ap_on;
}

/* ------------------------------------------------------------------------------------------
 * Station and hotspot configuration
 * ---------------------------------------------------------------------------------------- */

/**
 * Writes the station settings into the Wi-Fi driver and sets the DHCP host name.
 * Returns false when the driver rejects the station configuration.
 */
static bool sta_configure(const net_cfg_t *c)
{
    wifi_config_t wc;  /* Station configuration. */
    esp_err_t err;     /* Result of the driver calls. */
    bool ok = true;    /* True when the driver accepted the station configuration. */

    memset(&wc, 0, sizeof(wc));
    memcpy(wc.sta.ssid, c->sta_ssid, strnlen(c->sta_ssid, sizeof(wc.sta.ssid)));
    memcpy(wc.sta.password, c->sta_pass, strnlen(c->sta_pass, sizeof(wc.sta.password)));
    wc.sta.threshold.authmode = c->sta_pass[0] != '\0' ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;
    wc.sta.pmf_cfg.required = false;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    if (c->sta_ssid[0] != '\0') { /* The driver rejects an empty SSID. */
        err = esp_wifi_set_config(WIFI_IF_STA, &wc);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "station config failed: %s", esp_err_to_name(err));
            ok = false;
        }
    }
    err = esp_netif_set_hostname(s_sta_netif, c->hostname);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "set hostname failed: %s", esp_err_to_name(err));
    }
    return ok;
}

/** Sets the hotspot IP, gateway, DHCP server, and DNS offer. The hotspot DNS is the bar itself. */
static void ap_configure_ip(const net_cfg_t *c)
{
    esp_netif_ip_info_t info;     /* Hotspot address, mask, and gateway. */
    esp_netif_dns_info_t dns;     /* DNS server offered to hotspot clients. */
    uint8_t offer = DHCPS_OFFER_DNS; /* DHCP option: offer the DNS server. */
    esp_err_t err;                /* Result of the netif calls. */

    memset(&info, 0, sizeof(info));
    memset(&dns, 0, sizeof(dns));
    if (esp_netif_str_to_ip4(ap_ip_text(c), &info.ip) != ESP_OK) {
        esp_netif_str_to_ip4(PD_AP_IP_DEFAULT, &info.ip);
    }
    info.gw = info.ip;
    info.netmask.addr = ESP_IP4TOADDR(255, 255, 255, 0);
    dns.ip.type = ESP_IPADDR_TYPE_V4;
    dns.ip.u_addr.ip4 = info.ip;

    esp_netif_dhcps_stop(s_ap_netif); /* Fails harmlessly when it is not running. */
    err = esp_netif_set_ip_info(s_ap_netif, &info);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "hotspot IP failed: %s", esp_err_to_name(err));
    }
    esp_netif_dhcps_option(s_ap_netif, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &offer, sizeof(offer));
    esp_netif_set_dns_info(s_ap_netif, ESP_NETIF_DNS_MAIN, &dns);
    err = esp_netif_dhcps_start(s_ap_netif);
    if (err != ESP_OK && err != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED) {
        ESP_LOGE(TAG, "hotspot DHCP server failed: %s", esp_err_to_name(err));
    }
}

/** Turns the hotspot on or off by switching between APSTA and STA mode. */
static void ap_set(bool on, const net_cfg_t *c)
{
    wifi_config_t wc;  /* Hotspot configuration. */
    esp_err_t err;     /* Result of the driver calls. */

    if (!on) {
        pd_net_dns_stop(); /* The captive DNS ends before the mode change. */
        err = esp_wifi_set_mode(WIFI_MODE_STA);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "hotspot off failed: %s", esp_err_to_name(err));
            if (s_ap_on && s_driver_started) {
                pd_net_dns_start(s_ap_netif); /* The hotspot stays on, so its DNS must run. */
            }
            return;
        }
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_ap_on = false;
        s_ap_clients = 0;
        xSemaphoreGive(s_lock);
        pd_log_event(PD_LOG_INFO, "Hotspot off");
        return;
    }

    ap_configure_ip(c);
    memset(&wc, 0, sizeof(wc));
    memcpy(wc.ap.ssid, c->ap_ssid, strnlen(c->ap_ssid, sizeof(wc.ap.ssid)));
    wc.ap.ssid_len = (uint8_t)strnlen(c->ap_ssid, sizeof(wc.ap.ssid));
    memcpy(wc.ap.password, c->ap_pass, strnlen(c->ap_pass, sizeof(wc.ap.password)));
    wc.ap.channel = 1;
#ifdef PD_FAMILY_POWER
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_radio_channel >= 1 && s_radio_channel <= PD_NETPOL_CH_MAX) {
        wc.ap.channel = s_radio_channel; /* Keep the channel that the Touch link uses: the hotspot must not move it. */
    }
    xSemaphoreGive(s_lock);
#endif
    wc.ap.max_connection = 4;
    wc.ap.authmode = strlen(c->ap_pass) >= 8 ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.ap.pmf_cfg.required = false;
    err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "hotspot on failed: %s", esp_err_to_name(err));
        return;
    }
    err = esp_wifi_set_config(WIFI_IF_AP, &wc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "hotspot config failed: %s", esp_err_to_name(err));
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_ap_on = true;
#ifdef PD_FAMILY_POWER
    s_radio_channel = wc.ap.channel; /* The hotspot moves the unassociated radio to its channel. */
#endif
    s_ap_quiet_us = esp_timer_get_time();
    xSemaphoreGive(s_lock);
    pd_log_event(PD_LOG_INFO, "Hotspot on: %s at %s", c->ap_ssid, ap_ip_text(c));
    if (s_ap_on && s_driver_started) {
        pd_net_dns_start(s_ap_netif); /* The manager retries a failed start on its next pass. */
    }
}

/** Returns true when the hotspot should run now under the rules in the file header. */
static bool ap_wanted(const net_cfg_t *c, int64_t now)
{
#ifdef PD_FAMILY_POWER
    if (touch_bind_active()) {
        return false; /* The bind lease owns the radio: the hotspot stays off for the window. */
    }
#endif
    bool configured = c->sta_ssid[0] != '\0'; /* A station SSID is stored. */
    bool force;                               /* The button forced the hotspot. */
    bool up;                                  /* Station has an IP. */
    bool on;                                  /* Hotspot is on now. */
    int clients;                              /* Hotspot clients now. */
    int64_t down_since;                       /* Time since the station has no IP. */
    int64_t ip_since;                         /* Time since the station got its IP. */

    xSemaphoreTake(s_lock, portMAX_DELAY);
    force = s_force_ap;
    up = s_sta_up;
    on = s_ap_on;
    clients = s_ap_clients;
    down_since = s_down_since_us;
    ip_since = s_ip_since_us;
    xSemaphoreGive(s_lock);

    if (force || c->ap_mode == PD_AP_ALWAYS) {
        return true;
    }
    if (c->ap_mode == PD_AP_OFF) {
        return false;
    }
    if (!configured || !c->setup_done) {
        return true;
    }
    if (!up) {
        return on || (now - down_since) >= AP_ON_DELAY_US;
    }
    return on && (clients > 0 || (now - ip_since) < AP_OFF_DELAY_US);
}

/* ------------------------------------------------------------------------------------------
 * Wi-Fi scan
 * ---------------------------------------------------------------------------------------- */

/** Reads the finished scan, removes duplicate and hidden names, sorts by signal, and stores it. */
static void scan_collect(void)
{
    uint16_t n = 0;               /* Number of access points the driver holds. */
    wifi_ap_record_t *raw;        /* Raw records from the driver. */
    pd_wifi_ap_t *list;           /* Deduplicated list under construction. */
    size_t count = 0;             /* Entries in list. */
    size_t i;                     /* Raw record index. */
    size_t j;                     /* List index. */
    pd_wifi_ap_t tmp;             /* Swap space for the sort. */

    esp_wifi_scan_get_ap_num(&n);
    if (n > PD_SCAN_RAW_MAX) {
        n = PD_SCAN_RAW_MAX;
    }
    raw = calloc(PD_SCAN_RAW_MAX, sizeof(*raw));
    list = calloc(PD_SCAN_RAW_MAX, sizeof(*list));
    if (raw == NULL || list == NULL) {
        ESP_LOGE(TAG, "no memory for scan results");
        esp_wifi_clear_ap_list();
        free(raw);
        free(list);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_scan_n = 0;
        s_scan_busy = false;
        xSemaphoreGive(s_lock);
        return;
    }
    if (esp_wifi_scan_get_ap_records(&n, raw) != ESP_OK) {
        n = 0;
        esp_wifi_clear_ap_list();
    }
    for (i = 0; i < n; i++) {
        bool dup = false; /* True when the SSID is already in the list. */

        if (raw[i].ssid[0] == '\0') {
            continue; /* Hidden network. */
        }
        for (j = 0; j < count; j++) {
            if (strncmp(list[j].ssid, (const char *)raw[i].ssid, sizeof(list[j].ssid) - 1) == 0) {
                dup = true;
                if (raw[i].rssi > list[j].rssi) {
                    list[j].rssi = raw[i].rssi;
                    list[j].secure = raw[i].authmode != WIFI_AUTH_OPEN;
                }
                break;
            }
        }
        if (!dup) {
            memset(&list[count], 0, sizeof(list[count]));
            memcpy(list[count].ssid, raw[i].ssid, sizeof(list[count].ssid) - 1);
            list[count].rssi = raw[i].rssi;
            list[count].secure = raw[i].authmode != WIFI_AUTH_OPEN;
            count++;
        }
    }
    for (i = 1; i < count; i++) { /* Insertion sort, strongest first. */
        tmp = list[i];
        for (j = i; j > 0 && list[j - 1].rssi < tmp.rssi; j--) {
            list[j] = list[j - 1];
        }
        list[j] = tmp;
    }
    if (count > PD_SCAN_MAX) {
        count = PD_SCAN_MAX;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(s_scan, list, count * sizeof(list[0]));
    s_scan_n = count;
    s_scan_busy = false;
    xSemaphoreGive(s_lock);
    free(raw);
    free(list);
    pd_state_touch();
}

esp_err_t pd_net_scan_start(void)
{
    if (!s_started) {
        return ESP_ERR_INVALID_STATE;
    }
#ifdef PD_FAMILY_POWER
    if (touch_bind_active()) {
        return ESP_ERR_INVALID_STATE; /* Exclusive binding owns the radio: the scan is busy. */
    }
#endif
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_scan_busy) {
        s_scan_busy = true;
        s_scan_want = true;
        s_scan_tries = 0;
    }
    xSemaphoreGive(s_lock);
    wake_task();
    return ESP_OK;
}

size_t pd_net_scan_results(pd_wifi_ap_t *out, size_t max, bool *busy)
{
    size_t n; /* Number of results copied. */

    xSemaphoreTake(s_lock, portMAX_DELAY);
    n = (s_scan_n < max) ? s_scan_n : max;
    if (out != NULL && n > 0) {
        memcpy(out, s_scan, n * sizeof(out[0]));
    }
    if (busy != NULL) {
        *busy = s_scan_busy;
    }
    xSemaphoreGive(s_lock);
    return n;
}

/** Tries to start a requested scan. Gives up after SCAN_TRIES failed attempts. */
static void scan_try_start(void)
{
    wifi_scan_config_t sc;  /* Scan parameters. */
    esp_err_t err;          /* Result of the driver call. */
    bool want;              /* True when a scan start is pending. */
    int tries;              /* Failed attempts so far. */

    xSemaphoreTake(s_lock, portMAX_DELAY);
    want = s_scan_want;
    xSemaphoreGive(s_lock);
    if (!want) {
        return;
    }
#ifdef PD_FAMILY_POWER
    if (touch_bind_active()) {
        return; /* The request waits until binding ends. */
    }
#endif
    memset(&sc, 0, sizeof(sc));
    err = esp_wifi_scan_start(&sc, false);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (err == ESP_OK) {
        s_scan_want = false;
    } else {
        tries = ++s_scan_tries;
        if (tries >= SCAN_TRIES) {
            s_scan_want = false;
            s_scan_busy = false;
        }
    }
    xSemaphoreGive(s_lock);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "scan start failed: %s", esp_err_to_name(err));
    }
}

/* ------------------------------------------------------------------------------------------
 * Event handlers
 * ---------------------------------------------------------------------------------------- */

/** Handles Wi-Fi driver events. Records facts, logs events, and wakes the manager task. */
static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    switch (id) {
    case WIFI_EVENT_STA_DISCONNECTED: {
        const wifi_event_sta_disconnected_t *d = data; /* Disconnect details. */
        char text[48];                                 /* Plain-language reason. */
        char ssid[PD_LEN_SSID];                        /* Station SSID for the log. */
        bool was_up;                                   /* Station had an IP before. */
        bool self;                                     /* We caused this disconnect. */
        bool changed = false;                          /* Error text changed. */
        int64_t now = esp_timer_get_time();            /* Current time. */

        reason_text(d->reason, text, sizeof(text));
        xSemaphoreTake(s_lock, portMAX_DELAY);
        was_up = s_sta_up;
        self = s_self_disc;
        s_self_disc = false;
        snprintf(ssid, sizeof(ssid), "%s", s_cfg.sta_ssid);
        s_sta_up = false;
        s_sta_ip[0] = '\0';
        s_sta_rssi = 0;
        s_connecting = false;
#ifdef PD_FAMILY_POWER
        s_sta_channel = 0;
#endif
        if (!self) {
            /* A key handshake that times out after an accepted association marks the state a driver restart clears. */
            s_handshake_fail = d->reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
                               d->reason == WIFI_REASON_HANDSHAKE_TIMEOUT ||
                               d->reason == WIFI_REASON_GROUP_KEY_UPDATE_TIMEOUT;
        }
        if (!self && was_up) {
            /* A working connection ended: the manager task saves why, so the reason survives a restart. */
            memset(&s_loss, 0, sizeof(s_loss));
            s_loss.version = NET_LOSS_VERSION;
            s_loss.reason = (uint8_t)d->reason;
            s_loss.rssi = d->rssi;
            memcpy(s_loss.bssid, d->bssid, sizeof(s_loss.bssid));
            s_loss.uptime_s = (uint32_t)(now / 1000000);
            snprintf(s_loss.fw, sizeof(s_loss.fw), "%.15s", esp_app_get_description()->version);
            s_loss_save = true;
        }
        if (s_down_since_us == 0) {
            s_down_since_us = now;
        }
        if (self) {
            s_retry_at_us = now; /* Reconfiguration: join again at once. */
        } else {
            if (text[0] != '\0' && strcmp(text, s_sta_error) != 0) {
                snprintf(s_sta_error, sizeof(s_sta_error), "%s", text);
                changed = true;
            }
            s_retry_at_us = now + (int64_t)s_backoff_ms * 1000;
            s_backoff_ms = (s_backoff_ms * 2 > BACKOFF_MAX_MS) ? BACKOFF_MAX_MS : s_backoff_ms * 2;
        }
        xSemaphoreGive(s_lock);
        if (!self && was_up) {
            pd_log_event(PD_LOG_WARN, "Lost Wi-Fi %s", ssid);
        } else if (!self && changed) {
            pd_log_event(PD_LOG_WARN, "Wi-Fi %s: %s", ssid, text);
        }
        pd_state_touch();
        wake_task();
#ifdef PD_FAMILY_POWER
        touch_notify();
#endif
        break;
    }
#ifdef PD_FAMILY_POWER
    case WIFI_EVENT_STA_CONNECTED: {
        const wifi_event_sta_connected_t *d = data; /* Connection details. */

        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_sta_channel = d->channel;
        s_radio_channel = d->channel;
        xSemaphoreGive(s_lock);
        touch_notify();
        break;
    }
#endif
    case WIFI_EVENT_SCAN_DONE: {
        bool expected; /* True when a scan of ours is running. */

        xSemaphoreTake(s_lock, portMAX_DELAY);
        expected = s_scan_busy && !s_scan_want;
        xSemaphoreGive(s_lock);
        if (expected) {
            scan_collect();
        }
        break;
    }
    case WIFI_EVENT_AP_STACONNECTED:
        pd_log_event(PD_LOG_INFO, "A device joined the hotspot");
        wake_task();
        break;
    case WIFI_EVENT_AP_STADISCONNECTED:
        pd_log_event(PD_LOG_INFO, "A device left the hotspot");
        wake_task();
        break;
    default:
        break;
    }
}

/** Handles station IP events. */
static void on_ip_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    if (id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ev = data; /* Address details. */
        char ip[PD_LEN_IP];                 /* Address text. */
        char ssid[PD_LEN_SSID];             /* Station SSID for the log. */

        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&ev->ip_info.ip));
        xSemaphoreTake(s_lock, portMAX_DELAY);
        snprintf(s_sta_ip, sizeof(s_sta_ip), "%s", ip);
        snprintf(ssid, sizeof(ssid), "%s", s_cfg.sta_ssid);
        s_sta_up = true;
        s_connecting = false;
        s_backoff_ms = BACKOFF_MIN_MS;
        s_sta_error[0] = '\0';
        s_handshake_fail = false;
        s_down_since_us = 0;
        s_ip_since_us = esp_timer_get_time();
        xSemaphoreGive(s_lock);
        pd_log_event(PD_LOG_INFO, "Joined Wi-Fi %s as %s", ssid, ip);
        wake_task();
#ifdef PD_FAMILY_POWER
        touch_notify();
#endif
    } else if (id == IP_EVENT_STA_LOST_IP) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_sta_up = false;
        s_sta_ip[0] = '\0';
        if (s_down_since_us == 0) {
            s_down_since_us = esp_timer_get_time();
        }
        xSemaphoreGive(s_lock);
#ifdef PD_FAMILY_POWER
        touch_notify();
#endif
        pd_log_event(PD_LOG_WARN, "Lost the Wi-Fi address");
        wake_task();
    }
}

/* ------------------------------------------------------------------------------------------
 * Manager task
 * ---------------------------------------------------------------------------------------- */

/** Updates mDNS host name and the DHCP host name from settings. */
static void apply_hostname(const net_cfg_t *c)
{
    esp_err_t err; /* Result of the mDNS calls. */

    esp_netif_set_hostname(s_sta_netif, c->hostname);
    err = mdns_hostname_set(c->hostname);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns hostname failed: %s", esp_err_to_name(err));
    }
    mdns_instance_name_set(pd_product()->name);
}

/** Drops the current link and has the manager task apply the stored credentials. Resets the backoff. */
static void sta_restart(void)
{
    bool active; /* True when a join or a link exists that must be dropped. */

    xSemaphoreTake(s_lock, portMAX_DELAY);
    active = s_sta_up || s_connecting;
    s_sta_reconfig = true; /* The manager task writes the credentials once the station is idle. */
    s_backoff_ms = BACKOFF_MIN_MS;
    s_sta_error[0] = '\0';
    s_retry_at_us = active ? esp_timer_get_time() + 1000000 : 0; /* Let the disconnect event arrive first. */
    s_join_now = s_cfg.sta_ssid[0] != '\0'; /* Nothing to join after the SSID was cleared. */
    s_join_cause = "save";
    s_connecting = false;
    if (!s_sta_up) {
        s_down_since_us = esp_timer_get_time();
    }
    s_self_disc = active;
    xSemaphoreGive(s_lock);
    if (active && esp_wifi_disconnect() != ESP_OK) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_self_disc = false;
        xSemaphoreGive(s_lock);
    }
    pd_state_touch();
}

/**
 * Refreshes the cached station signal for every family, and for the power family its channel. The manager task runs
 * this once per pass, so the status calls make no driver call and no lock is held during one.
 */
static void station_cache_refresh(void)
{
    bool up;             /* Station has an IP. */
    wifi_ap_record_t ap; /* Current access point. */

    xSemaphoreTake(s_lock, portMAX_DELAY);
    up = s_sta_up;
    xSemaphoreGive(s_lock);
    if (!up || esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_sta_rssi = ap.rssi;
#ifdef PD_FAMILY_POWER
    s_sta_channel = ap.primary;
    s_radio_channel = ap.primary;
#endif
    xSemaphoreGive(s_lock);
}

#ifdef PD_FAMILY_POWER
/* ------------------------------------------------------------------------------------------
 * Touch channel and access-point policy (power family)
 * ---------------------------------------------------------------------------------------- */

/** Returns the latest request in the form of the pure policy. Caller holds s_lock. */
static pd_netpol_request_t touch_req_locked(void)
{
    pd_netpol_request_t r; /* Request copy. */

    r.generation = s_treq.generation;
    r.mode = (pd_netpol_mode_t)s_treq.mode;
    r.channel = s_treq.channel;
    return r;
}

/** Keeps joins, scans and the hotspot out until the manager consumes a release. Caller holds s_lock. */
static bool touch_bind_locked(void)
{
    return s_treq.mode == PD_NET_TOUCH_BIND || s_tmgr.phase != PD_NETPOL_PHASE_NONE;
}

static bool touch_bind_active(void)
{
    bool bind; /* Exclusive binding is active. */

    xSemaphoreTake(s_lock, portMAX_DELAY);
    bind = touch_bind_locked();
    xSemaphoreGive(s_lock);
    return bind;
}

/** Fills out with the legal channels of the country setting. Returns the count. */
static size_t touch_legal(uint8_t out[PD_NETPOL_CH_MAX])
{
    wifi_country_t country; /* Country setting of the driver. */

    if (esp_wifi_get_country(&country) != ESP_OK) {
        return pd_netpol_legal_channels(1, 11, out); /* World-safe default range. */
    }
    return pd_netpol_legal_channels(country.schan, country.nchan, out);
}

/** Publishes a network change to the registered extension callback. Called without s_lock. */
static void touch_notify(void)
{
    if (s_touch_notify != NULL) {
        s_touch_notify();
    }
}

void pd_net_touch_set_notify(void (*fn)(void))
{
    s_touch_notify = fn; /* Written once by the power owner before any Touch request; never cleared. */
}


/**
 * Applies one waiting stock record: the channel from record byte 108 only. The credentials reach the station through
 * the settings store and its fan-out, so this path writes no settings record, calls no station configuration, and
 * never disconnects a running station. A connected station completes the request without a change. The request stays
 * pending while another station or radio operation runs.
 */
static void touch_record_apply_tick(int64_t now_us)
{
    touch_record_req_t req; /* Request copy. */
    bool up;                /* Station has an IP. */
    bool busy;              /* A station or radio operation owns the interface. */
    uint8_t out_channel;    /* Record channel that the radio now uses. */
    esp_err_t err;          /* Result of the channel change. */

    xSemaphoreTake(s_lock, portMAX_DELAY);
    req = s_trec_apply;
    up = s_sta_up;
    busy = s_sta_reconfig || s_self_disc || s_connecting || s_scan_busy || s_scan_want || s_pending_mask != 0;
    xSemaphoreGive(s_lock);
    if (!req.pending) {
        return;
    }
    if (busy) {
        return; /* Apply once the station and the radio are idle; the request stays pending. */
    }
    if (up) {
        /* A running station keeps its association: the saved network already reached it through the settings fan-out. */
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_trec_apply.pending = false;
        s_trec_done_gen = req.generation;
        s_trec_done = true;
        s_trec_ok = true;
        xSemaphoreGive(s_lock);
        pd_state_touch();
        touch_notify();
        return;
    }
    err = req.channel >= 1 && req.channel <= 14 ? esp_wifi_set_channel(req.channel, WIFI_SECOND_CHAN_NONE)
                                                : ESP_ERR_INVALID_ARG;
    out_channel = err == ESP_OK ? req.channel : s_radio_channel;
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "record channel %u failed: %s", (unsigned)req.channel, esp_err_to_name(err));
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_trec_apply.pending = false;
    s_trec_done_gen = req.generation;
    s_trec_done = true;
    s_trec_ok = err == ESP_OK;
    if (s_trec_ok) {
        s_radio_channel = out_channel; /* The radio now sits on the record channel. */
    }
    if (s_trec_ok && s_cfg.sta_ssid[0] != '\0') {
        s_join_now = true; /* Join the network that the settings fan-out stored. */
        s_join_cause = "record";
        s_retry_at_us = 0;
    }
    xSemaphoreGive(s_lock);
    pd_state_touch();
    touch_notify();
    (void)now_us;
}

/** Runs one pass of the Touch channel manager: quiesce the station and move the radio to the bind channel. */
static void touch_tick(const net_cfg_t *c, int64_t now)
{
    pd_netpol_request_t req;      /* Latest request. */
    pd_netpol_in_t in;            /* Facts for the pure manager. */
    pd_netpol_out_t out;          /* Actions of the pure manager. */
    pd_netpol_mgr_t before;       /* Manager state before this step. */
    uint8_t legal[PD_NETPOL_CH_MAX]; /* Legal channels. */
    size_t legal_n;               /* Number of legal channels. */
    bool ap_on;                   /* The hotspot runs and shares the radio. */
    bool changed;                 /* A published manager field changed. */
    esp_err_t err;                /* Result of the driver calls. */

    (void)now;
    memset(&in, 0, sizeof(in));
    xSemaphoreTake(s_lock, portMAX_DELAY);
    req = touch_req_locked();
    in.sta_up = s_sta_up;
    in.sta_connecting = s_connecting;
    in.scan_running = s_scan_busy && !s_scan_want;
    in.sta_channel = s_sta_channel;
    in.radio_channel = s_radio_channel;
    ap_on = s_ap_on;
    xSemaphoreGive(s_lock);
    if (req.mode == PD_NETPOL_MODE_BIND && ap_on) {
        ap_set(false, c); /* The hotspot shares the radio: stop it before the channel change. */
        xSemaphoreTake(s_lock, portMAX_DELAY);
        ap_on = s_ap_on; /* A failed mode change keeps the hotspot on: the manager must stay in QUIESCE. */
        xSemaphoreGive(s_lock);
    }
    in.ap_on = ap_on;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(legal, s_tlegal, sizeof(legal)); /* The country setting is written only at boot, so the boot cache stays valid. */
    legal_n = s_tlegal_n;
    xSemaphoreGive(s_lock);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    before = s_tmgr;
    pd_netpol_mgr_step(&s_tmgr, &req, &in, legal, legal_n, &out);
    changed = s_tmgr.ready != before.ready || s_tmgr.error != before.error ||
              s_tmgr.ack_generation != before.ack_generation || s_tmgr.ack_channel != before.ack_channel ||
              s_tmgr.fail_valid != before.fail_valid;
    xSemaphoreGive(s_lock);
    if (changed) {
        touch_notify(); /* The Touch owner re-reads the manager status instead of waking on a timer. */
    }
    if (out.cancel_scan) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_scan_busy = false;
        s_scan_want = false;
        xSemaphoreGive(s_lock);
        esp_wifi_scan_stop();
    }
    if (out.disconnect) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_self_disc = true; /* Our own call: no error text, no backoff. */
        s_sta_reconfig = true; /* The station configuration is written again once the station is idle. */
        xSemaphoreGive(s_lock);
        if (esp_wifi_disconnect() != ESP_OK) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_self_disc = false;
            xSemaphoreGive(s_lock);
        }
    }
    if (out.set_channel) {
        err = esp_wifi_set_channel(out.channel, WIFI_SECOND_CHAN_NONE);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "set channel %u failed: %s", (unsigned)out.channel, esp_err_to_name(err));
        }
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (err == ESP_OK) {
            s_radio_channel = out.channel;
        }
        pd_netpol_mgr_channel_result(&s_tmgr, req.generation, out.channel, err == ESP_OK);
        xSemaphoreGive(s_lock);
        pd_state_touch();
        touch_notify();
    }
}
#endif

/**
 * Handles changed settings. Compares the new record with the cached one and applies the network changes.
 * A host name or Wi-Fi change drops the station link, so it waits 500 ms first for the HTTP reply that saved
 * the change to reach the browser. A language or setup_done change never waits.
 */
static void handle_apply(uint32_t mask)
{
    static net_cfg_t old; /**< Cached network settings before the change. Static: off the 4096-byte ps_net task stack, the only caller task. */
    bool host_changed;       /* The DHCP host name changed. */
    bool sta_changed;        /* The station SSID or password changed. */
    bool ap_changed;         /* Hotspot name, password, or address changed. */

    pd_settings_get(&s_read);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    old = s_cfg;
    cfg_from_settings(&s_cfg, &s_read);
    xSemaphoreGive(s_lock);

    host_changed = (mask & PD_CHG_DEVICE) != 0 && strcmp(old.hostname, s_cfg.hostname) != 0;
    sta_changed = (mask & PD_CHG_WIFI) != 0 &&
                  (strcmp(old.sta_ssid, s_cfg.sta_ssid) != 0 || strcmp(old.sta_pass, s_cfg.sta_pass) != 0);
    ap_changed = (mask & PD_CHG_WIFI) != 0 &&
                 (strcmp(old.ap_ssid, s_cfg.ap_ssid) != 0 || strcmp(old.ap_pass, s_cfg.ap_pass) != 0 ||
                  strcmp(old.ap_ip, s_cfg.ap_ip) != 0);
    if (host_changed || sta_changed || ap_changed) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    if (host_changed) {
        apply_hostname(&s_cfg);
    }
    if (host_changed || sta_changed) {
        sta_restart(); /* A new DHCP host name needs a new lease; one restart covers a new network too. */
    }
    if (ap_changed && s_ap_on) {
        ap_set(false, &s_cfg); /* Restart the hotspot so it uses the new name, password, and IP. */
        ap_set(true, &s_cfg);
    }
    pd_state_touch();
}

/** Saves the waiting Wi-Fi loss record to NVS. Manager task only. A failure is logged and drops the record. */
static void loss_save(void)
{
    net_loss_t loss; /* Copy of the waiting record. */
    bool due;        /* True when a record waits. */
    nvs_handle_t h;  /* NVS handle of the namespace. */
    esp_err_t err;   /* Result of the NVS calls. */

    xSemaphoreTake(s_lock, portMAX_DELAY);
    due = s_loss_save;
    loss = s_loss;
    s_loss_save = false;
    xSemaphoreGive(s_lock);
    if (!due) {
        return;
    }
    err = nvs_open(NET_LOSS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, NET_LOSS_KEY, &loss, sizeof(loss));
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi loss record not saved: %s", esp_err_to_name(err));
    }
}

/** Logs the saved Wi-Fi loss record at start. A missing record, or one of the wrong size or version, logs nothing. */
static void loss_log(void)
{
    net_loss_t loss;             /* Saved record. */
    size_t size = sizeof(loss);  /* Size of the blob read. */
    nvs_handle_t h;              /* NVS handle of the namespace. */
    esp_err_t err;               /* Result of the NVS calls. */
    char text[48];               /* Plain words for the reason. */
    char span[16];               /* Time from the start to the loss. */
    uint32_t s;                  /* Seconds from the start to the loss. */

    err = nvs_open(NET_LOSS_NS, NVS_READONLY, &h);
    if (err != ESP_OK) {
        return;
    }
    err = nvs_get_blob(h, NET_LOSS_KEY, &loss, &size);
    nvs_close(h);
    if (err != ESP_OK || size != sizeof(loss) || loss.version != NET_LOSS_VERSION) {
        return;
    }
    loss.fw[sizeof(loss.fw) - 1] = '\0';
    reason_text(loss.reason, text, sizeof(text));
    s = loss.uptime_s;
    if (s >= 2u * 86400u) {
        snprintf(span, sizeof(span), "%u d", (unsigned)(s / 86400u));
    } else if (s >= 2u * 3600u) {
        snprintf(span, sizeof(span), "%u h", (unsigned)(s / 3600u));
    } else {
        snprintf(span, sizeof(span), "%u min", (unsigned)(s / 60u));
    }
    pd_log_event(PD_LOG_WARN, "Last Wi-Fi loss: %s (code %u), signal %d dBm", text[0] != '\0' ? text : "Disconnected",
                 (unsigned)loss.reason, (int)loss.rssi);
    pd_log_event(PD_LOG_INFO, "Last Wi-Fi loss was at router %02x:%02x:%02x:%02x:%02x:%02x, %s after the start of %s",
                 loss.bssid[0], loss.bssid[1], loss.bssid[2], loss.bssid[3], loss.bssid[4], loss.bssid[5], span,
                 loss.fw);
}

/**
 * Starts the Wi-Fi driver after a restart stopped it, and requests a join at once. The mode, both configurations, and
 * power save stay in the driver; the radio channel does not, so the power family reads it again. Returns false when
 * the start failed; the manager tries again on its next pass. Manager task only.
 */
static bool driver_start(void)
{
    esp_err_t err = esp_wifi_start(); /* Result of the start. */

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi driver start failed: %s", esp_err_to_name(err));
        return false;
    }
#ifdef PD_FAMILY_POWER
    {
        uint8_t primary = 0;       /* Primary channel of the radio. */
        wifi_second_chan_t second; /* Secondary channel, unused. */

        if (esp_wifi_get_channel(&primary, &second) != ESP_OK) {
            primary = 0;
        }
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_radio_channel = primary;
        s_driver_gen++; /* The stop removed the ESP-NOW peer keys: the Touch link installs its peers again. */
        xSemaphoreGive(s_lock);
    }
#endif
    s_driver_started = true;
    s_driver_start_due = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_retry_at_us = 0;
    s_backoff_ms = BACKOFF_MIN_MS;
    s_join_now = true;
    s_join_cause = "driver restart";
    xSemaphoreGive(s_lock);
#ifdef PD_FAMILY_POWER
    touch_notify();
#endif
    pd_state_touch();
    return true;
}

/**
 * Restarts the Wi-Fi driver of a station whose joins keep failing in the key handshake. The captive DNS stops first,
 * because its socket belongs to the hotspot interface; the manager starts it again once the hotspot runs. Manager task
 * only.
 */
static void driver_restart(int64_t now)
{
    esp_err_t err; /* Result of the stop. */

    pd_net_dns_stop();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_driver_restart_us = now;
    s_handshake_fail = false; /* A new restart needs new handshake failures. */
    s_self_disc = true;       /* A disconnect event from the stop is our own: no error text, no backoff. */
    xSemaphoreGive(s_lock);
    s_driver_started = false;
    s_driver_start_due = true;
    err = esp_wifi_stop();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi driver stop failed: %s", esp_err_to_name(err));
    }
    pd_log_event(PD_LOG_WARN, "Wi-Fi restarted after %d minutes of failed sign-ins",
                 (int)(DRIVER_RESTART_AFTER_US / 60000000LL));
    (void)driver_start();
}

/** One pass of the manager: settings, join retry, join timeout, driver restart, scan, and hotspot rules. */
static void net_tick(void)
{
    static net_cfg_t c; /**< Cached network settings copy. Static: off the 4096-byte ps_net task stack, the only caller task. */
    uint32_t mask;          /* Setting groups to apply. */
    int64_t now;            /* Current time. */
    bool reconfig;          /* True when a pending station configuration is written now. */
    bool do_connect;        /* True when a join attempt starts now. */
    bool timed_out;         /* True when the current join attempt took too long. */
    bool background;        /* True when a background join attempt is allowed now. */
    const char *cause = ""; /* Cause of the join attempt, for the log. */
    bool want;              /* Hotspot wanted. */
    bool on;                /* Hotspot is on. */
    wifi_sta_list_t list;   /* Hotspot clients. */
    int clients;            /* Number of hotspot clients. */
    bool gate_log = false;  /* True when the hotspot gate log is written after the release. */
    int gate_clients = 0;   /* Client count for the gate log. */
    int gate_quiet_s = 0;   /* Seconds since the hotspot went quiet, for the gate log. */
    bool busy;              /* True when a scan, a hotspot client, or a Touch bind lease uses the radio. */
    bool restart;           /* True when the Wi-Fi driver restarts now. */
    esp_err_t err;          /* Result of the driver calls. */

    if (s_driver_start_due && !driver_start()) {
        return; /* No Wi-Fi call works until the driver runs again. */
    }
    loss_save();

    xSemaphoreTake(s_lock, portMAX_DELAY);
    mask = s_pending_mask;
    s_pending_mask = 0;
    xSemaphoreGive(s_lock);
    if (mask != 0) {
        handle_apply(mask);
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    c = s_cfg;
    xSemaphoreGive(s_lock);
    now = esp_timer_get_time();
    station_cache_refresh();
#ifdef PD_FAMILY_POWER
    touch_record_apply_tick(now);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    c = s_cfg; /* The record application may have replaced the station credentials. */
    xSemaphoreGive(s_lock);
    touch_tick(&c, now);
#endif

    /* The driver rejects a new configuration while a join runs, so wait until the station is idle. */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    reconfig = s_sta_reconfig && !s_sta_up && !s_connecting;
    xSemaphoreGive(s_lock);
    if (reconfig) {
        if (sta_configure(&c)) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_sta_reconfig = false;
            xSemaphoreGive(s_lock);
        } else {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_retry_at_us = now + 1000000; /* Try the configuration again on the next pass. */
            xSemaphoreGive(s_lock);
        }
    }

    /* Hotspot client count first, so the join decision sees the phone that just arrived. A failed
     * query keeps the old count. */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    on = s_ap_on;
    clients = on ? s_ap_clients : 0;
    xSemaphoreGive(s_lock);
    if (on) {
        memset(&list, 0, sizeof(list));
        if (esp_wifi_ap_get_sta_list(&list) == ESP_OK) {
            clients = list.num;
        }
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_ap_clients = clients;
    if (clients > 0) {
        s_ap_quiet_us = now;
    }
    xSemaphoreGive(s_lock);

    /* Driver restart of a station whose joins keep failing in the key handshake. */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    busy = clients > 0 || s_scan_busy || s_scan_want;
#ifdef PD_FAMILY_POWER
    busy = busy || touch_bind_locked();
#endif
    {
        pd_netpol_restart_in_t rin = {
            .has_ssid = c.sta_ssid[0] != '\0',
            .sta_up = s_sta_up,
            .connecting = s_connecting,
            .handshake_failing = s_handshake_fail,
            .busy = busy,
            .now_us = now,
            .down_since_us = s_down_since_us,
            .last_restart_us = s_driver_restart_us,
        }; /* Inputs of the driver restart decision of this pass. */

        restart = pd_netpol_driver_restart_due(&rin, DRIVER_RESTART_AFTER_US);
    }
    xSemaphoreGive(s_lock);
    if (restart) {
        driver_restart(now);
        return; /* The next pass joins with the fresh driver. */
    }

    /* Join retry and join timeout. A join attempt can move the hotspot to the router's channel and drop
     * the phone on it. A saved network rejoins after a restart before the setup is done, and the gate
     * waits only while the hotspot has a client or was busy recently. */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    background = pd_netpol_background_join_ok(on, clients, now, s_ap_quiet_us, AP_OFF_DELAY_US);
    if (!background && c.sta_ssid[0] != '\0' && !s_sta_up && !s_connecting && !s_join_now && !s_gate_logged) {
        s_gate_logged = true;
        gate_log = true; /* ESP_LOGI can block: copy the values and log after the release. */
        gate_clients = clients;
        gate_quiet_s = (int)((now - s_ap_quiet_us) / 1000000);
    } else if (background) {
        s_gate_logged = false;
    }
    {
        pd_netpol_join_in_t join = {
            .has_ssid = c.sta_ssid[0] != '\0',
            .sta_up = s_sta_up,
            .connecting = s_connecting,
            .retry_due = now >= s_retry_at_us,
            .join_now = s_join_now,
            .background = background,
#ifdef PD_FAMILY_POWER
            .bind_lease = touch_bind_locked(),
#endif
        }; /* Inputs of the join decision of this pass. */

        do_connect = pd_netpol_join_due(&join);
    }
    timed_out = s_connecting && !s_sta_up && (now - s_conn_start_us) > JOIN_TIMEOUT_US;
    if (do_connect) {
        cause = s_join_now ? s_join_cause : "background";
        s_connecting = true;
        s_join_now = false;
        s_conn_start_us = now;
        s_self_disc = false; /* A stale own-disconnect mark must not hide a real failure. */
    }
    /* Publish the failure at once, but stay "connecting" until the disconnect event cleans up and
     * applies the backoff, so no new attempt starts on a driver that is still busy. The restarted
     * clock repeats the disconnect request if that event never comes. */
    if (timed_out) {
        snprintf(s_sta_error, sizeof(s_sta_error), "No address from the router");
        s_conn_start_us = now;
    }
    xSemaphoreGive(s_lock);
    if (gate_log) {
        ESP_LOGI(TAG, "background join waits for the hotspot: %d client(s), quiet for %d s", gate_clients,
                 gate_quiet_s);
    }
    if (timed_out) {
        ESP_LOGW(TAG, "join attempt timed out after %d s", (int)(JOIN_TIMEOUT_US / 1000000));
        esp_wifi_disconnect();
        pd_state_touch();
    } else if (do_connect) {
        ESP_LOGI(TAG, "join attempt starts (%s)", cause);
        err = esp_wifi_connect();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "connect call failed: %s", esp_err_to_name(err));
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_connecting = false;
            s_retry_at_us = now + (int64_t)s_backoff_ms * 1000;
            s_backoff_ms = (s_backoff_ms * 2 > BACKOFF_MAX_MS) ? BACKOFF_MAX_MS : s_backoff_ms * 2;
            xSemaphoreGive(s_lock);
        }
    }

    scan_try_start();

    want = ap_wanted(&c, now);
    if (want != on) {
        ap_set(want, &c);
        pd_state_touch();
    }
    if (s_ap_on && s_driver_started) {
        pd_net_dns_start(s_ap_netif); /* Creates a missing captive DNS task while the hotspot runs. */
    }
}

/**
 * Manager task: runs net_tick() once per second or when woken. While a firmware upload holds the radio, no pass runs:
 * every queued change (settings apply, join, Touch record, Touch channel policy and bind hop, scan, hotspot) stays
 * pending and runs on the first pass after the release.
 */
static void net_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        xSemaphoreTake(s_pass_lock, portMAX_DELAY);
        if (!s_radio_hold && !atomic_load(&s_hold_req)) {
            net_tick();
        }
        xSemaphoreGive(s_pass_lock);
    }
}

bool pd_net_radio_hold(bool hold)
{
    bool busy; /* A join or a scan runs in the driver: it may still move the radio. */

    if (s_pass_lock == NULL) {
        return true;
    }
    if (!hold) {
        xSemaphoreTake(s_pass_lock, portMAX_DELAY);
        s_radio_hold = false;
        atomic_store(&s_hold_req, false);
        xSemaphoreGive(s_pass_lock);
        wake_task(); /* Held work runs now. */
        return true;
    }
    atomic_store(&s_hold_req, true); /* A pass that starts now skips its radio work. */
    if (xSemaphoreTake(s_pass_lock, pdMS_TO_TICKS(RADIO_HOLD_WAIT_MS)) != pdTRUE) {
        atomic_store(&s_hold_req, false);
        return false; /* A pass is still running after the bound: the upload must wait for it. */
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    busy = s_connecting || s_scan_busy || s_scan_want;
    xSemaphoreGive(s_lock);
    s_radio_hold = !busy;
    if (busy) {
        atomic_store(&s_hold_req, false);
    }
    xSemaphoreGive(s_pass_lock);
    return !busy;
}

/* ------------------------------------------------------------------------------------------
 * Public API
 * ---------------------------------------------------------------------------------------- */

esp_err_t pd_net_start(void)
{
    wifi_init_config_t icfg = WIFI_INIT_CONFIG_DEFAULT(); /* Wi-Fi driver defaults. */
    esp_err_t err;                                        /* Result of the setup calls. */
    bool ap_first;                                        /* Open the hotspot right at start. */
    int64_t now;                                          /* Current time. */
    bool dns_ok = true;                                   /* False when the first captive DNS task could not be created. */

    if (s_started) {
        return ESP_OK;
    }
    pd_net_mac_id();
    s_lock = xSemaphoreCreateMutex();
    s_pass_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL || s_pass_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }
    pd_settings_get(&s_read);
    cfg_from_settings(&s_cfg, &s_read);
#ifdef PD_FAMILY_POWER
    pd_netpol_mgr_init(&s_tmgr);
#endif

    s_sta_netif = esp_netif_create_default_wifi_sta();
    s_ap_netif = esp_netif_create_default_wifi_ap();
    if (s_sta_netif == NULL || s_ap_netif == NULL) {
        ESP_LOGE(TAG, "cannot create network interfaces");
        return ESP_FAIL;
    }
    icfg.nvs_enable = 0; /* This firmware stores its own Wi-Fi settings, so the driver must not use NVS. */
    err = esp_wifi_init(&icfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_init failed: %s", esp_err_to_name(err));
        return err;
    }
    esp_wifi_set_storage(WIFI_STORAGE_RAM); /* Keep Wi-Fi credentials out of the stock NVS records. */
    err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL);
    if (err == ESP_OK) {
        err = esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, on_ip_event, NULL);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "event handler registration failed: %s", esp_err_to_name(err));
        return err;
    }

    now = esp_timer_get_time();
    s_down_since_us = now;
    s_ip_since_us = now;
    ap_first = s_cfg.ap_mode == PD_AP_ALWAYS ||
               (s_cfg.ap_mode == PD_AP_AUTO && (s_cfg.sta_ssid[0] == '\0' || !s_cfg.setup_done));
    if (ap_first) {
        ap_set(true, &s_cfg);
    } else {
        esp_wifi_set_mode(WIFI_MODE_STA);
    }
    /* The driver accepts a station configuration only after a mode with the station interface is set.
     * Without driver NVS there is no restored mode, so the mode must come first. A rejected write is
     * retried by the manager task instead of leaving the station without an SSID. */
    if (!sta_configure(&s_cfg)) {
        s_sta_reconfig = true;
    }
    err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_start failed: %s", esp_err_to_name(err));
        return err;
    }
    s_driver_started = true;
#ifdef PD_FAMILY_POWER
    {
        uint8_t primary = 0;             /* Primary channel of the radio. */
        wifi_second_chan_t second;       /* Secondary channel, unused. */
        uint8_t legal[PD_NETPOL_CH_MAX]; /* Legal channels of the country setting. */

        if (esp_wifi_get_channel(&primary, &second) != ESP_OK) {
            primary = 0;
        }
        uint8_t legal_n = (uint8_t)touch_legal(legal); /* Driver call outside the lock. */

        xSemaphoreTake(s_lock, portMAX_DELAY);
        memcpy(s_tlegal, legal, sizeof(s_tlegal));
        s_tlegal_n = legal_n;
        s_radio_channel = primary;
        xSemaphoreGive(s_lock);
    }
#endif
    /* Modem sleep drops broadcast frames, and the relay depends on them. The device is always powered, so it stays awake. */
    err = esp_wifi_set_ps(WIFI_PS_NONE);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi power save stays on: %s", esp_err_to_name(err));
    }

    err = mdns_init();
    if (err == ESP_OK) {
        apply_hostname(&s_cfg);
        err = mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mDNS setup failed: %s", esp_err_to_name(err));
    }

    /* The manager task owns every rule, so s_started stays false while the task does not exist: the public
     * calls then report the network as absent instead of queueing work that never runs. */
    if (xTaskCreate(net_task, "ps_net", 4096, NULL, 5, &s_task) != pdPASS) {
        ESP_LOGE(TAG, "cannot create the network task");
        return ESP_ERR_NO_MEM;
    }
    s_started = true;
    if (s_ap_on && s_driver_started) {
        dns_ok = pd_net_dns_start(s_ap_netif); /* Starts the captive DNS when the hotspot opened at start. The manager retries a failure. */
    }
    if (!dns_ok) {
        ESP_LOGE(TAG, "cannot create the network tasks");
        return ESP_ERR_NO_MEM;
    }
    loss_log();
    ESP_LOGI(TAG, "network started, host name %s", s_cfg.hostname);
    return ESP_OK;
}

void pd_net_apply(uint32_t mask)
{
    if (!s_started) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_pending_mask |= mask;
    xSemaphoreGive(s_lock);
    wake_task();
}

esp_err_t pd_net_retry(void)
{
    esp_err_t err = ESP_OK; /* ESP_ERR_INVALID_STATE when no SSID is saved. */

    if (!s_started) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_cfg.sta_ssid[0] == '\0') {
        err = ESP_ERR_INVALID_STATE;
    } else if (!s_sta_up && !s_connecting) { /* An attempt that runs or a link that exists needs no retry. */
        s_join_now = true;
        s_join_cause = "retry";
        s_retry_at_us = 0;
        s_backoff_ms = BACKOFF_MIN_MS;
        s_sta_error[0] = '\0';
    }
    xSemaphoreGive(s_lock);
    wake_task();
    pd_state_touch();
    return err;
}

void pd_net_status(pd_net_status_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!s_started) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    out->sta_configured = s_cfg.sta_ssid[0] != '\0';
    out->sta_connected = s_sta_up;
    snprintf(out->sta_ip, sizeof(out->sta_ip), "%s", s_sta_ip);
    snprintf(out->ssid, sizeof(out->ssid), "%s", s_cfg.sta_ssid);
    out->rssi = s_sta_up ? s_sta_rssi : 0;
    out->sta_since_s = s_sta_up ? (uint32_t)(s_ip_since_us / 1000000) : 0;
    snprintf(out->sta_error, sizeof(out->sta_error), "%s", s_sta_up ? "" : s_sta_error);
    out->ap_on = s_ap_on;
    snprintf(out->ap_ip, sizeof(out->ap_ip), "%s", ap_ip_text(&s_cfg));
    snprintf(out->ap_ssid, sizeof(out->ap_ssid), "%s", s_cfg.ap_ssid);
    xSemaphoreGive(s_lock);
}

#ifdef PD_FAMILY_POWER
void pd_net_touch_record_apply(uint32_t generation, uint8_t channel)
{
    if (!s_started) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memset(&s_trec_apply, 0, sizeof(s_trec_apply));
    s_trec_apply.pending = true;
    s_trec_apply.generation = generation;
    s_trec_apply.channel = channel;
    s_trec_done = false;
    s_trec_ok = false;
    xSemaphoreGive(s_lock);
    wake_task();
}

void pd_net_touch_request(const pd_net_touch_request_t *request)
{
    pd_net_touch_request_t prev; /* Request before this call. */

    if (request == NULL || !s_started) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    prev = s_treq;
    s_treq = *request;
    if (prev.mode == PD_NET_TOUCH_BIND && request->mode != PD_NET_TOUCH_BIND) {
        s_retry_at_us = 0; /* Binding ended: the join policy resumes at once. */
    }
    xSemaphoreGive(s_lock);
    wake_task();
}

void pd_net_touch_status(pd_net_touch_status_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!s_started) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    out->legal_count = s_tlegal_n;
    memcpy(out->legal, s_tlegal, sizeof(out->legal));
    out->channel = s_radio_channel;
    out->generation = pd_netpol_mgr_status_generation(&s_tmgr); /* A failed change publishes its generation. */
    out->ready = s_tmgr.ready;
    out->error = s_tmgr.error;
    out->phase = s_tmgr.phase;
    out->binding = touch_bind_locked();
    out->station_up = s_sta_up;
    out->station_channel = s_sta_channel;
    out->record_generation = s_trec_done_gen;
    out->record_done = s_trec_done;
    out->record_ok = s_trec_ok;
    out->driver_generation = s_driver_gen;
    xSemaphoreGive(s_lock);
}
#endif

void pd_net_force_ap(void)
{
    if (!s_started) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_force_ap = true;
    xSemaphoreGive(s_lock);
    wake_task();
}
