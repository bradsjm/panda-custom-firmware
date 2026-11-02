/**
 * SSDP for Bambu printers on UDP port 2021. One task and one socket serve two jobs:
 * a 6 s discovery scan on request, and the address follower that keeps the saved printer IP
 * current while the source is Bambu, a serial is bound, and auto_address is on.
 */
#include <errno.h>
#include <string.h>
#include <strings.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#include "pd.h"
#include "pd_bambu_parse.h"
#include "pd_ssdp.h"

/** Log tag of this module. */
static const char *TAG = "ps_ssdp";

/** Local UDP port. Printers announce to it and answer searches to it. */
#define SSDP_PORT 2021
/** UDP port that Bambu printers listen on for M-SEARCH. */
#define SSDP_SEARCH_PORT 1990
/** Multicast group of the search. */
#define SSDP_GROUP "239.255.255.250"
/** Smallest time between two saved IP changes. Stops flapping between two announced addresses. */
#define MOVE_MIN_US (30LL * 1000000)

/** Protects the scan results and the scan timers. */
static SemaphoreHandle_t s_lock;
/** SSDP task handle. */
static TaskHandle_t s_task;
/** Printers found by the current or last scan. */
static pd_found_printer_t s_found[PD_SSDP_MAX_FOUND];
/** Number of valid entries in s_found. */
static size_t s_nfound;
/** esp_timer time when the current scan ends. A time in the past means no scan. */
static int64_t s_scan_end_us;
/** True when the task still has to send the search probes. */
static bool s_probe_pending;
/** True when the second probe of the scan was sent. */
static bool s_probe2_sent;
/** Time of the last saved IP change, 0 when none. Used only by the SSDP task. */
static int64_t s_last_move_us;

/** Returns true while a scan runs. */
static bool scan_active(void)
{
    /* Result read under the lock. */
    bool active;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    active = esp_timer_get_time() < s_scan_end_us;
    xSemaphoreGive(s_lock);
    return active;
}

/** Opens the UDP socket on port 2021. Returns the descriptor or -1. */
static int open_socket(void)
{
    /* Socket descriptor, option value, receive timeout, and the local address. */
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    int one = 1;
    struct timeval tv = {.tv_sec = 1, .tv_usec = 0};
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(SSDP_PORT), .sin_addr.s_addr = htonl(INADDR_ANY)};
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

/** Sends the M-SEARCH to the multicast group on port 1990 and to the broadcast address on port 2021. */
static void send_probes(int s)
{
    /** Search request that Bambu printers answer. */
    static const char msg[] = "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1990\r\nMAN: \"ssdp:discover\"\r\n"
                              "MX: 3\r\nST: urn:bambulab-com:device:3dprinter:1\r\n\r\n";
    /* The two destinations. */
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(SSDP_SEARCH_PORT)};
    inet_pton(AF_INET, SSDP_GROUP, &to.sin_addr);
    if (sendto(s, msg, sizeof(msg) - 1, 0, (struct sockaddr *)&to, sizeof(to)) < 0) {
        ESP_LOGW(TAG, "multicast probe failed: errno %d", errno);
    }
    to.sin_port = htons(SSDP_PORT);
    to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    if (sendto(s, msg, sizeof(msg) - 1, 0, (struct sockaddr *)&to, sizeof(to)) < 0) {
        ESP_LOGW(TAG, "broadcast probe failed: errno %d", errno);
    }
}

/** Adds a printer to the scan results, or refreshes its entry. Deduplicates by serial. */
static void add_found(const pd_found_printer_t *f)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (size_t i = 0; i < s_nfound; i++) {
        if (strcmp(s_found[i].serial, f->serial) == 0) {
            s_found[i] = *f;
            xSemaphoreGive(s_lock);
            return;
        }
    }
    if (s_nfound < PD_SSDP_MAX_FOUND) {
        s_found[s_nfound++] = *f;
    }
    xSemaphoreGive(s_lock);
}

/** Saves a new IP for the bound printer, logs it, and restarts the Bambu connection. */
static void follow_move(const pd_found_printer_t *f)
{
    /* Current time. */
    int64_t now = esp_timer_get_time();
    if (s_last_move_us && now - s_last_move_us < MOVE_MIN_US) {
        return;
    }
    /* Result of the settings write. */
    esp_err_t err = pd_settings_set_printer_ip(f->serial, f->ip);
    if (err == ESP_ERR_INVALID_STATE) {
        /* The binding changed since the match, so the new address does not belong to it. */
        ESP_LOGI(TAG, "Printer address change refused: the binding changed");
        return;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Saving the printer IP failed: %s", esp_err_to_name(err));
        return;
    }
    s_last_move_us = now;
    pd_log_event(PD_LOG_INFO, "Printer moved to %s", f->ip);
    pd_printer_apply(PD_CHG_PRINTER);
}

/** SSDP task: opens the socket only while a scan or the follower needs it. */
static void ssdp_task(void *arg)
{
    (void)arg;
    /* Socket, receive buffer, and the settings copy. */
    int sock = -1;
    char buf[1024];
    pd_settings_t cfg;
    for (;;) {
        pd_settings_get(&cfg);
        /* What the task has to do now. */
        bool follow = cfg.source == PD_SRC_BAMBU && cfg.pr_serial[0] && cfg.auto_address;
        bool scanning = scan_active();

        if (!(follow || scanning) || !pd_net_sta_up()) {
            if (sock >= 0) {
                close(sock);
                sock = -1;
            }
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2000));
            continue;
        }
        if (sock < 0) {
            sock = open_socket();
            if (sock < 0) {
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5000));
                continue;
            }
        }

        /* Probes: one at the start of a scan and one halfway, because UDP can lose packets. */
        bool probe = false;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (s_probe_pending) {
            s_probe_pending = false;
            probe = true;
        } else if (scanning && !s_probe2_sent && esp_timer_get_time() > s_scan_end_us - (PD_SSDP_SCAN_S * 1000000LL) / 2) {
            s_probe2_sent = true;
            probe = true;
        }
        xSemaphoreGive(s_lock);
        if (probe) {
            send_probes(sock);
        }

        /* Wait up to 1 s for one datagram. */
        int n = recvfrom(sock, buf, sizeof(buf), 0, NULL, NULL);
        if (n <= 0) {
            if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                ESP_LOGW(TAG, "recvfrom failed: errno %d", errno);
                close(sock);
                sock = -1;
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2000));
            }
            continue;
        }
        /* Parsed announcement. */
        pd_found_printer_t f;
        if (!pd_bp_ssdp_parse(buf, (size_t)n, &f)) {
            continue;
        }
        if (scan_active()) {
            add_found(&f);
        }
        if (follow && strcasecmp(f.serial, cfg.pr_serial) == 0 && strcmp(f.ip, cfg.pr_ip) != 0) {
            follow_move(&f);
        }
    }
}

esp_err_t pd_ssdp_start(void)
{
    if (s_lock) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(ssdp_task, "ps_ssdp", 4608, NULL, 4, &s_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t pd_ssdp_scan_start(void)
{
    if (!s_lock || !pd_net_sta_up()) {
        return ESP_ERR_INVALID_STATE;
    }
    /* Current time. */
    int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (now < s_scan_end_us) {
        xSemaphoreGive(s_lock);
        return ESP_OK;
    }
    s_nfound = 0;
    s_scan_end_us = now + PD_SSDP_SCAN_S * 1000000LL;
    s_probe_pending = true;
    s_probe2_sent = false;
    xSemaphoreGive(s_lock);
    xTaskNotifyGive(s_task);
    return ESP_OK;
}

size_t pd_ssdp_scan_results(pd_found_printer_t *out, size_t max, bool *busy)
{
    if (!s_lock) {
        if (busy) {
            *busy = false;
        }
        return 0;
    }
    /* Number of entries copied. */
    size_t n;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    n = s_nfound < max ? s_nfound : max;
    memcpy(out, s_found, n * sizeof(out[0]));
    if (busy) {
        *busy = esp_timer_get_time() < s_scan_end_us;
    }
    xSemaphoreGive(s_lock);
    return n;
}
