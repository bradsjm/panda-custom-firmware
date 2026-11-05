/**
 * Network: Wi-Fi station plus setup hotspot, mDNS, captive DNS, and Wi-Fi scan.
 * Owner: core. Contract: pd.h "Network". Behavior: docs/DESIGN.md, hotspot rules below.
 *
 * Hotspot rules (ap_mode auto): on at once while the first-use setup is not done, or when no station
 * SSID is stored, or when the station has no IP after 15 s. Off again 30 s after the station gets an
 * IP, once no hotspot client is connected. ap_mode always keeps it on. ap_mode off keeps it off
 * unless the button forced it.
 *
 * Join rules: while the setup is not done and the hotspot runs, only a saved Wi-Fi change or the
 * retry command starts a join. After the setup, background retries wait while a hotspot client is
 * connected and for 30 s after the last client left or the hotspot started.
 *
 * One task ("pd_net") evaluates the rules once per second and runs all Wi-Fi mode changes.
 * Event handlers only record facts and wake the task. Public functions never block on Wi-Fi.
 *
 * Captive DNS: the "ps_dns" task exists only while the hotspot runs. Only the startup code and then the
 * manager task start or stop it. The hotspot-on path starts it, the hotspot-off path stops it before the
 * mode change, and each manager pass starts it again when it is missing while the hotspot runs.
 */
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

#include "pd.h"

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

/** Lock for every shared variable below. Held only for short copies. */
static SemaphoreHandle_t s_lock;
/** Default station network interface. */
static esp_netif_t *s_sta_netif;
/** Default hotspot network interface. */
static esp_netif_t *s_ap_netif;
/** Handle of the manager task, used to wake it. */
static TaskHandle_t s_task;
/** True once pd_net_start() finished. */
static bool s_started;
/** True once the Wi-Fi driver started. The captive DNS needs it. Written by pd_net_start() only. */
static bool s_driver_started;
/** Handle of the captive DNS task, NULL while none runs. Written by pd_net_start() and the manager task only. */
static TaskHandle_t s_dns_task;
/** Set by the manager to ask the captive DNS task to close its socket and finish. */
static atomic_bool s_dns_stop;
/** Given by the captive DNS task once its socket is closed. Created once by pd_net_start(). */
static SemaphoreHandle_t s_dns_done;

/** Cached copy of the settings that this module uses. */
static pd_settings_t s_cfg;
/** Station MAC as 12 lowercase hex digits plus the terminating zero. */
static char s_mac_id[13];

/** True while the station has an IP address. Read without the lock by pd_net_sta_up(). */
static volatile bool s_sta_up;
/** Station IPv4 address text, empty when not connected. */
static char s_sta_ip[PD_LEN_IP];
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

/* ------------------------------------------------------------------------------------------
 * Small helpers
 * ---------------------------------------------------------------------------------------- */

/** Wakes the manager task so it runs its checks now. */
static void wake_task(void)
{
    if (s_task != NULL) {
        xTaskNotifyGive(s_task);
    }
}

/** Returns the hotspot IP text from settings, falling back to the default when empty. */
static const char *ap_ip_text(const pd_settings_t *c)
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

/* ------------------------------------------------------------------------------------------
 * Station and hotspot configuration
 * ---------------------------------------------------------------------------------------- */

/**
 * Writes the station settings into the Wi-Fi driver and sets the DHCP host name.
 * Returns false when the driver rejects the station configuration.
 */
static bool sta_configure(const pd_settings_t *c)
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
static void ap_configure_ip(const pd_settings_t *c)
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

/** Starts the captive DNS task when the hotspot runs and none exists. Defined with the captive DNS code. */
static bool dns_start(void);
/** Stops the captive DNS task and waits until it is gone. Defined with the captive DNS code. */
static void dns_stop(void);

/** Turns the hotspot on or off by switching between APSTA and STA mode. */
static void ap_set(bool on, const pd_settings_t *c)
{
    wifi_config_t wc;  /* Hotspot configuration. */
    esp_err_t err;     /* Result of the driver calls. */

    if (!on) {
        dns_stop(); /* The captive DNS ends before the mode change. */
        err = esp_wifi_set_mode(WIFI_MODE_STA);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "hotspot off failed: %s", esp_err_to_name(err));
            dns_start(); /* The hotspot stays on, so its DNS must run. */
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
    s_ap_quiet_us = esp_timer_get_time();
    xSemaphoreGive(s_lock);
    pd_log_event(PD_LOG_INFO, "Hotspot on: %s at %s", c->ap_ssid, ap_ip_text(c));
    dns_start(); /* Does nothing before the Wi-Fi driver started. pd_net_start() starts the DNS then. */
}

/** Returns true when the hotspot should run now under the rules in the file header. */
static bool ap_wanted(const pd_settings_t *c, int64_t now)
{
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
        s_connecting = false;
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
        break;
    }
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
        s_down_since_us = 0;
        s_ip_since_us = esp_timer_get_time();
        xSemaphoreGive(s_lock);
        pd_log_event(PD_LOG_INFO, "Joined Wi-Fi %s as %s", ssid, ip);
        wake_task();
    } else if (id == IP_EVENT_STA_LOST_IP) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_sta_up = false;
        s_sta_ip[0] = '\0';
        if (s_down_since_us == 0) {
            s_down_since_us = esp_timer_get_time();
        }
        xSemaphoreGive(s_lock);
        pd_log_event(PD_LOG_WARN, "Lost the Wi-Fi address");
        wake_task();
    }
}

/* ------------------------------------------------------------------------------------------
 * Manager task
 * ---------------------------------------------------------------------------------------- */

/** Updates mDNS host name and the DHCP host name from settings. */
static void apply_hostname(const pd_settings_t *c)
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

/** Handles changed settings. Compares the new record with the cached one. */
static void handle_apply(uint32_t mask)
{
    pd_settings_t old;    /* Cached settings before the change. */
    pd_settings_t now_c;  /* Settings after the change. */
    bool ap_changed;      /* Hotspot name, password, or address changed. */

    pd_settings_get(&now_c);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    old = s_cfg;
    s_cfg = now_c;
    xSemaphoreGive(s_lock);

    if ((mask & PD_CHG_DEVICE) && strcmp(old.hostname, now_c.hostname) != 0) {
        apply_hostname(&now_c);
        sta_restart(); /* A new DHCP host name needs a new lease. */
    }
    if ((mask & PD_CHG_WIFI) != 0) {
        if (strcmp(old.sta_ssid, now_c.sta_ssid) != 0 || strcmp(old.sta_pass, now_c.sta_pass) != 0) {
            sta_restart();
        }
        ap_changed = strcmp(old.ap_ssid, now_c.ap_ssid) != 0 || strcmp(old.ap_pass, now_c.ap_pass) != 0 ||
                     strcmp(old.ap_ip, now_c.ap_ip) != 0;
        if (ap_changed && s_ap_on) {
            ap_set(false, &now_c); /* Restart the hotspot so it uses the new name, password, and IP. */
            ap_set(true, &now_c);
        }
    }
    pd_state_touch();
}

/** One pass of the manager: settings, join retry, join timeout, scan, and hotspot rules. */
static void net_tick(void)
{
    pd_settings_t c;        /* Cached settings copy. */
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
    esp_err_t err;          /* Result of the driver calls. */

    xSemaphoreTake(s_lock, portMAX_DELAY);
    mask = s_pending_mask;
    s_pending_mask = 0;
    xSemaphoreGive(s_lock);
    if (mask != 0) {
        /* Every applied change (Wi-Fi or host name) drops the station link. Wait briefly so the HTTP
         * reply that saved the change can reach the browser before the link goes down. */
        vTaskDelay(pdMS_TO_TICKS(500));
        handle_apply(mask);
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    c = s_cfg;
    xSemaphoreGive(s_lock);
    now = esp_timer_get_time();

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

    /* Join retry and join timeout. A join attempt can move the hotspot to the router's channel and drop
     * the phone on it. So while the setup is open, only an explicit attempt (saved change or retry
     * command) starts a join. After the setup, background attempts wait for the hotspot to be quiet. */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    background = !(on && (!c.setup_done || clients > 0 || (now - s_ap_quiet_us) < AP_OFF_DELAY_US));
    do_connect = c.sta_ssid[0] != '\0' && !s_sta_up && !s_connecting && now >= s_retry_at_us &&
                 (s_join_now || background);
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
    dns_start(); /* Creates a missing captive DNS task while the hotspot runs. */
}

/** Manager task: runs net_tick() once per second or when woken. */
static void net_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        net_tick();
    }
}

/* ------------------------------------------------------------------------------------------
 * Captive DNS
 * ---------------------------------------------------------------------------------------- */

/**
 * Builds a DNS reply for one query. Every A query gets the given IPv4 address. Other types get
 * an empty answer. Returns the reply length, or 0 when the packet is not a plain query.
 */
static size_t dns_reply(const uint8_t *q, size_t qlen, const uint8_t ip[4], uint8_t *out, size_t out_max)
{
    size_t i = 12;      /* Read position in the question. */
    uint16_t flags;     /* Query flags. */
    uint16_t qtype;     /* Question type. */
    uint16_t qclass;    /* Question class. */
    bool answer;        /* True when an A record is added. */
    size_t n;           /* Reply length. */

    if (qlen < 17 || qlen + 16 > out_max) {
        return 0;
    }
    flags = (uint16_t)((q[2] << 8) | q[3]);
    if ((flags & 0x8000) != 0 || ((flags >> 11) & 0x0F) != 0 || q[4] != 0 || q[5] != 1) {
        return 0; /* A response, a non-query opcode, or not exactly one question. */
    }
    while (i < qlen && q[i] != 0) {
        if ((q[i] & 0xC0) != 0) {
            return 0; /* Compression pointers do not occur in a plain question. */
        }
        i += (size_t)q[i] + 1;
    }
    if (i + 5 > qlen) {
        return 0;
    }
    i++; /* Terminating zero of the name. */
    qtype = (uint16_t)((q[i] << 8) | q[i + 1]);
    qclass = (uint16_t)((q[i + 2] << 8) | q[i + 3]);
    i += 4;

    memcpy(out, q, i);
    out[2] = (uint8_t)(0x80 | (q[2] & 0x01)); /* Response, copy the recursion-desired bit. */
    out[3] = 0x80;                            /* Recursion available, no error. */
    answer = (qtype == 1 && qclass == 1);
    out[6] = 0;
    out[7] = answer ? 1 : 0;
    out[8] = out[9] = out[10] = out[11] = 0;
    n = i;
    if (answer) {
        static const uint8_t rr[] = {0xC0, 0x0C, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x1E, 0x00, 0x04};
        /* Name pointer to the question, type A, class IN, TTL 30 s, length 4. */
        memcpy(out + n, rr, sizeof(rr));
        n += sizeof(rr);
        memcpy(out + n, ip, 4);
        n += 4;
    }
    return n;
}

/** Longest wait of one captive DNS socket receive or send, in milliseconds. It bounds the time that a stop request needs. */
#define DNS_SOCK_TIMEOUT_MS 200
/** Wait between two captive DNS socket attempts, in milliseconds. */
#define DNS_RETRY_MS 5000

/**
 * Captive DNS task: answers every A query from the hotspot subnet with the hotspot IP. It runs only while the
 * hotspot runs. It owns its socket and closes it before it signals the stop request. After that it waits for the
 * manager to delete it.
 */
static void dns_task(void *arg)
{
    uint8_t buf[512];                 /* Query packet. */
    uint8_t out[560];                 /* Reply packet. */
    struct sockaddr_in addr;          /* Local bind address. */
    struct sockaddr_in from;          /* Sender of the query. */
    struct timeval timeout;           /* Receive and send timeout of the socket. */
    socklen_t flen;                   /* Size of the sender address. */
    int sock = -1;                    /* UDP socket. */
    int len;                          /* Bytes received. */
    size_t rlen;                      /* Reply length. */
    int waited;                       /* Milliseconds waited in one retry pause. */
    esp_netif_ip_info_t info;         /* Hotspot address and mask. */

    (void)arg;
    timeout.tv_sec = 0;
    timeout.tv_usec = DNS_SOCK_TIMEOUT_MS * 1000;
    for (;;) {
        if (atomic_load(&s_dns_stop)) {
            break;
        }
        sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
        if (sock >= 0) {
            memset(&addr, 0, sizeof(addr));
            addr.sin_family = AF_INET;
            addr.sin_port = htons(53);
            addr.sin_addr.s_addr = htonl(INADDR_ANY);
            if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
                setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0 &&
                setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0) {
                break;
            }
            close(sock);
            sock = -1;
        }
        ESP_LOGW(TAG, "captive DNS socket failed, retrying");
        for (waited = 0; waited < DNS_RETRY_MS && !atomic_load(&s_dns_stop); waited += DNS_SOCK_TIMEOUT_MS) {
            vTaskDelay(pdMS_TO_TICKS(DNS_SOCK_TIMEOUT_MS));
        }
    }
    if (sock >= 0) {
        ESP_LOGI(TAG, "captive DNS on UDP 53");
    }
    while (sock >= 0 && !atomic_load(&s_dns_stop)) {
        flen = sizeof(from);
        len = recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &flen);
        if (atomic_load(&s_dns_stop)) {
            break;
        }
        if (len <= 0 || !s_ap_on) {
            continue;
        }
        if (esp_netif_get_ip_info(s_ap_netif, &info) != ESP_OK || info.ip.addr == 0) {
            continue;
        }
        if ((from.sin_addr.s_addr & info.netmask.addr) != (info.ip.addr & info.netmask.addr)) {
            continue; /* Not from the hotspot subnet. */
        }
        rlen = dns_reply(buf, (size_t)len, (const uint8_t *)&info.ip.addr, out, sizeof(out));
        if (rlen > 0) {
            if (atomic_load(&s_dns_stop)) {
                break;
            }
            sendto(sock, out, rlen, 0, (struct sockaddr *)&from, flen);
        }
    }
    if (sock >= 0) {
        close(sock);
    }
    xSemaphoreGive(s_dns_done);
    for (;;) {
        vTaskSuspend(NULL); /* The manager deletes this task after it takes the semaphore. */
    }
}

/**
 * Starts the captive DNS task when the hotspot runs, the Wi-Fi driver started, and no DNS task exists. Returns false
 * only when the task cannot be created. The caller is pd_net_start() or the manager task.
 */
static bool dns_start(void)
{
    TaskHandle_t task = NULL; /* Handle of the new task. */

    if (s_dns_task != NULL || !s_ap_on || !s_driver_started) {
        return true;
    }
    atomic_store(&s_dns_stop, false);
    while (xSemaphoreTake(s_dns_done, 0) == pdTRUE) {
        /* Drain a completion that no stop request took. */
    }
    if (xTaskCreate(dns_task, "ps_dns", 4096, NULL, 4, &task) != pdPASS) {
        return false;
    }
    s_dns_task = task;
    return true;
}

/**
 * Stops the captive DNS task and waits until its socket is closed and the task is deleted. It holds no lock while it
 * waits. The caller is the manager task.
 */
static void dns_stop(void)
{
    TaskHandle_t task = s_dns_task; /* Task to stop, or NULL. */

    if (task == NULL) {
        return;
    }
    atomic_store(&s_dns_stop, true);
    xSemaphoreTake(s_dns_done, portMAX_DELAY);
    vTaskDelete(task);
    s_dns_task = NULL;
}

/* ------------------------------------------------------------------------------------------
 * Public API
 * ---------------------------------------------------------------------------------------- */

esp_err_t pd_net_start(void)
{
    wifi_init_config_t icfg = WIFI_INIT_CONFIG_DEFAULT(); /* Wi-Fi driver defaults. */
    pd_settings_t c;                                      /* Settings at boot. */
    esp_err_t err;                                        /* Result of the setup calls. */
    bool ap_first;                                        /* Open the hotspot right at start. */
    int64_t now;                                          /* Current time. */
    bool dns_ok = true;                                   /* False when the first captive DNS task could not be created. */

    if (s_started) {
        return ESP_OK;
    }
    pd_net_mac_id();
    s_lock = xSemaphoreCreateMutex();
    s_dns_done = xSemaphoreCreateBinary();
    if (s_lock == NULL || s_dns_done == NULL) {
        return ESP_ERR_NO_MEM;
    }
    pd_settings_get(&c);
    s_cfg = c;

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
    ap_first = c.ap_mode == PD_AP_ALWAYS ||
               (c.ap_mode == PD_AP_AUTO && (c.sta_ssid[0] == '\0' || !c.setup_done));
    if (ap_first) {
        ap_set(true, &c);
    } else {
        esp_wifi_set_mode(WIFI_MODE_STA);
    }
    /* The driver accepts a station configuration only after a mode with the station interface is set.
     * Without driver NVS there is no restored mode, so the mode must come first. A rejected write is
     * retried by the manager task instead of leaving the station without an SSID. */
    if (!sta_configure(&c)) {
        s_sta_reconfig = true;
    }
    err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_start failed: %s", esp_err_to_name(err));
        return err;
    }
    s_driver_started = true;
    /* Modem sleep drops broadcast frames, and the relay depends on them. The device is always powered, so it stays awake. */
    err = esp_wifi_set_ps(WIFI_PS_NONE);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi power save stays on: %s", esp_err_to_name(err));
    }

    err = mdns_init();
    if (err == ESP_OK) {
        apply_hostname(&c);
        err = mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mDNS setup failed: %s", esp_err_to_name(err));
    }

    s_started = true;
    dns_ok = dns_start(); /* Starts the captive DNS when the hotspot opened at start. The manager retries a failure. */
    if (xTaskCreate(net_task, "ps_net", 4096, NULL, 5, &s_task) != pdPASS || !dns_ok) {
        ESP_LOGE(TAG, "cannot create the network tasks");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "network started, host name %s", c.hostname);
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
    wifi_ap_record_t ap;   /* Current access point, for the signal strength. */
    int8_t rssi = 0;       /* Signal strength in dBm. */
    bool up;               /* Station has an IP. */

    memset(out, 0, sizeof(*out));
    if (!s_started) {
        return;
    }
    up = s_sta_up;
    if (up && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        rssi = ap.rssi;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    out->sta_configured = s_cfg.sta_ssid[0] != '\0';
    out->sta_connected = s_sta_up;
    snprintf(out->sta_ip, sizeof(out->sta_ip), "%s", s_sta_ip);
    snprintf(out->ssid, sizeof(out->ssid), "%s", s_cfg.sta_ssid);
    out->rssi = s_sta_up ? rssi : 0;
    out->sta_since_s = s_sta_up ? (uint32_t)(s_ip_since_us / 1000000) : 0;
    snprintf(out->sta_error, sizeof(out->sta_error), "%s", s_sta_up ? "" : s_sta_error);
    out->ap_on = s_ap_on;
    snprintf(out->ap_ip, sizeof(out->ap_ip), "%s", ap_ip_text(&s_cfg));
    snprintf(out->ap_ssid, sizeof(out->ap_ssid), "%s", s_cfg.ap_ssid);
    xSemaphoreGive(s_lock);
}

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
