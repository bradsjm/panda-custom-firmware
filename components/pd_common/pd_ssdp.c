/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * SSDP for Bambu printers on UDP ports 2021, 1990, and 1910. One task listens while the station is up.
 * A printer announces about every 30 s and does not always answer a search, so the task keeps every
 * printer heard in the last PD_SSDP_KEEP_S seconds. A scan returns that list and probes for more. The
 * address follower keeps the saved printer IP current while the source is Bambu, a serial is bound,
 * and auto_address is on.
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

/** UDP port that printers announce to and answer searches to. */
#define SSDP_PORT 2021
/** UDP port that Bambu printers listen on for M-SEARCH. */
#define SSDP_SEARCH_PORT 1990
/** Multicast group of the search. */
#define SSDP_GROUP "239.255.255.250"
/** Number of listen ports. */
#define SSDP_NPORTS 3
/** Time in seconds that a heard printer stays in the scan results. */
#define PD_SSDP_KEEP_S 180
/** Smallest time between two saved IP changes. Stops flapping between two announced addresses. */
#define MOVE_MIN_US (30LL * 1000000)

/**
 * Listen ports. Bambu documents 1990 and 2021 for discovery, and a P1S announces to 1910 or 2021. Index 0 is
 * the port that sends the probes.
 */
static const uint16_t k_ports[SSDP_NPORTS] = {SSDP_PORT, SSDP_SEARCH_PORT, 1910};

/** Protects the scan results and the scan timers. */
static SemaphoreHandle_t s_lock;
/** SSDP task handle. */
static TaskHandle_t s_task;
/** Printers heard in the last PD_SSDP_KEEP_S seconds. */
static pd_found_printer_t s_found[PD_SSDP_MAX_FOUND];
/** esp_timer time when each entry of s_found was last heard. */
static int64_t s_seen_us[PD_SSDP_MAX_FOUND];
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

/**
 * Opens one UDP socket on a listen port and joins the SSDP multicast group. Returns the descriptor or -1.
 * A P1S sends its NOTIFY announcements to 239.255.255.250:2021. lwIP drops multicast for a group the
 * device has not joined, so without the join only broadcast announcements arrive.
 */
static int open_socket(uint16_t port)
{
    /* Socket descriptor, option value, receive timeout, and the local address. */
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    int one = 1;
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_ANY)};
    /* Membership request for the SSDP group on the default interface. */
    struct ip_mreq mreq = {.imr_interface.s_addr = htonl(INADDR_ANY)};
    if (s < 0) {
        ESP_LOGW(TAG, "socket failed: errno %d", errno);
        return -1;
    }
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        ESP_LOGW(TAG, "bind to port %u failed: errno %d", (unsigned)port, errno);
        close(s);
        return -1;
    }
    inet_pton(AF_INET, SSDP_GROUP, &mreq.imr_multiaddr);
    if (setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) != 0) {
        /* Broadcast announcements still arrive, so the socket stays open. */
        ESP_LOGW(TAG, "multicast join failed: errno %d", errno);
    }
    return s;
}

/** Closes every open listen socket. */
static void close_sockets(int *socks)
{
    /* Loop index over the ports. */
    int i;

    for (i = 0; i < SSDP_NPORTS; i++) {
        if (socks[i] >= 0) {
            close(socks[i]);
            socks[i] = -1;
        }
    }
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

/**
 * Adds a heard printer, or refreshes its entry and time. Deduplicates by serial. A full list drops the entry
 * heard longest ago.
 */
static void add_found(const pd_found_printer_t *f)
{
    /* Current time. */
    int64_t now = esp_timer_get_time();
    /* Entry to write: the matching serial, a free slot, or the oldest entry. */
    size_t slot = 0;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    while (slot < s_nfound && strcmp(s_found[slot].serial, f->serial) != 0) {
        slot++;
    }
    if (slot == s_nfound && s_nfound < PD_SSDP_MAX_FOUND) {
        s_nfound++;
    } else if (slot == s_nfound) {
        /* Loop index over the full list. */
        size_t i;

        slot = 0;
        for (i = 1; i < s_nfound; i++) {
            if (s_seen_us[i] < s_seen_us[slot]) {
                slot = i;
            }
        }
    }
    s_found[slot] = *f;
    s_seen_us[slot] = now;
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

/** SSDP task: keeps the listen sockets open while the station is up. */
static void ssdp_task(void *arg)
{
    (void)arg;
    /* Listen sockets by port index, -1 when closed. */
    int socks[SSDP_NPORTS] = {-1, -1, -1};
    /* Receive buffer and the settings copy. */
    char buf[1024];
    static pd_settings_t cfg; /**< Settings copy. Static: off the 4608-byte ps_ssdp task stack, the only task that runs this function. */
    /* Time of the last open attempt for a missing listener, 0 when none. */
    int64_t open_try_us = 0;
    for (;;) {
        pd_settings_get(&cfg);
        /* What the task has to do now. */
        bool follow = cfg.printer.source == PD_SRC_BAMBU && cfg.printer.pr_serial[0] && cfg.printer.auto_address;
        bool scanning = scan_active();

        if (!pd_net_sta_up()) {
            close_sockets(socks);
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2000));
            continue;
        }
        /* Each missing listener is retried on its own every 5 s, so one failed port does not stop the others. */
        if ((socks[0] < 0 || socks[1] < 0 || socks[2] < 0) &&
            (open_try_us == 0 || esp_timer_get_time() - open_try_us >= 5000000LL)) {
            /* Loop index over the ports. */
            int k;

            open_try_us = esp_timer_get_time();
            for (k = 0; k < SSDP_NPORTS; k++) {
                if (socks[k] < 0) {
                    socks[k] = open_socket(k_ports[k]);
                }
            }
        }
        if (socks[0] < 0 && socks[1] < 0 && socks[2] < 0) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5000));
            continue;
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
        if (probe && socks[0] >= 0) {
            send_probes(socks[0]);
        }

        /* Wait up to 1 s for a datagram on any listen socket. */
        fd_set rd;
        /* Highest open descriptor for select. */
        int maxfd = -1;
        /* Loop index over the ports. */
        int i;
        /* Select timeout. */
        struct timeval tv = {.tv_sec = 1, .tv_usec = 0};

        FD_ZERO(&rd);
        for (i = 0; i < SSDP_NPORTS; i++) {
            if (socks[i] >= 0) {
                FD_SET(socks[i], &rd);
                maxfd = socks[i] > maxfd ? socks[i] : maxfd;
            }
        }
        if (select(maxfd + 1, &rd, NULL, NULL, &tv) < 0) {
            ESP_LOGW(TAG, "select failed: errno %d", errno);
            close_sockets(socks);
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2000));
            continue;
        }
        for (i = 0; i < SSDP_NPORTS; i++) {
            if (socks[i] < 0 || !FD_ISSET(socks[i], &rd)) {
                continue;
            }
            /* Bytes received, or a negative error. */
            int n = recvfrom(socks[i], buf, sizeof(buf), 0, NULL, NULL);
            if (n <= 0) {
                continue;
            }
            /* Parsed announcement. */
            pd_found_printer_t f;
            if (!pd_bp_ssdp_parse(buf, (size_t)n, &f)) {
                continue;
            }
            add_found(&f);
            if (follow && strcasecmp(f.serial, cfg.printer.pr_serial) == 0 && strcmp(f.ip, cfg.printer.pr_ip) != 0) {
                follow_move(&f);
            }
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
    size_t n = 0;
    /* Oldest last-heard time that still counts. */
    int64_t since = esp_timer_get_time() - PD_SSDP_KEEP_S * 1000000LL;
    /* Loop index over the heard list. */
    size_t i;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (i = 0; i < s_nfound && n < max; i++) {
        if (s_seen_us[i] >= since) {
            out[n++] = s_found[i];
        }
    }
    if (busy) {
        *busy = esp_timer_get_time() < s_scan_end_us;
    }
    xSemaphoreGive(s_lock);
    return n;
}
