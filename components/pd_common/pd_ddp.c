/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * DDP receiver task. It owns the UDP socket on PD_DDP_PORT while the receiver is on, applies the
 * packets with the pure parser in pd_ddp_parse.c, and publishes the latest committed frame for
 * the light engine through a mutex-protected copy getter.
 */
#include <errno.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#include "pd.h"
#include "pd_ddp_parse.h"

/** Log tag of this module. */
static const char *TAG = "ps_ddp";
/** Size of the receive buffer, in bytes. One UDP datagram is at most this size. */
#define DDP_RX_MAX 1500
/** Retry delay after a socket failure, in microseconds. */
#define SOCKET_RETRY_US 5000000LL
/** Receive timeout of the socket, in microseconds. It bounds the stop delay. */
#define RECV_TIMEOUT_US 100000
/** Task stack size in bytes. */
#define TASK_STACK 4096
/** Task priority. */
#define TASK_PRIO 4

/** Protects every variable below. Never held while calling another module. */
static SemaphoreHandle_t s_lock;
/** True while the receiver is on. */
static bool s_on;
/** Increments on each on or off transition. The task resets the stream when it changes. */
static uint32_t s_gen;
/** Latest committed frame, black when no frame was committed. */
static pd_rgb_t s_frame[PD_LED_MAX];
/** Time of the last commit in microseconds, 0 when there is no frame. */
static int64_t s_commit_us;
/** Receiver task handle. */
static TaskHandle_t s_task;
/** Receive buffer. Static so that it stays off the task stack. */
static uint8_t s_rx_buf[DDP_RX_MAX];

/** Opens the UDP socket on PD_DDP_PORT. Returns the descriptor or -1. */
static int open_socket(void)
{
    /* Socket descriptor, option value, receive timeout, and the local address. */
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    int one = 1;
    struct timeval tv = {.tv_sec = 0, .tv_usec = RECV_TIMEOUT_US};
    struct sockaddr_in a = {
        .sin_family = AF_INET,
        .sin_port = htons(PD_DDP_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (s < 0) {
        ESP_LOGW(TAG, "socket failed: errno %d", errno);
        return -1;
    }
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        ESP_LOGW(TAG, "bind failed: errno %d", errno);
        close(s);
        return -1;
    }
    return s;
}

/** Reads the commit time of the published frame, 0 when there is none. */
static int64_t published_commit_us(void)
{
    /* Commit time under the lock. */
    int64_t commit_us;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    commit_us = s_commit_us;
    xSemaphoreGive(s_lock);
    return commit_us;
}

/** Clears the published frame and its commit time. */
static void clear_published(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memset(s_frame, 0, sizeof(s_frame));
    s_commit_us = 0;
    xSemaphoreGive(s_lock);
}

/** Copies one committed frame and refreshes its commit time. Drops the frame when the receiver stopped. */
static void publish_frame(const pd_ddp_rx_t *rx, uint32_t gen, int64_t now_us)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_on && s_gen == gen) {
        memcpy(s_frame, rx->back, sizeof(s_frame));
        s_commit_us = now_us;
    }
    xSemaphoreGive(s_lock);
}

/** DDP receiver task: one socket, the stream state, and the published frame. */
static void ddp_task(void *arg)
{
    (void)arg;
    /* Socket descriptor, -1 when closed. Retry time after a socket failure. */
    int sock = -1;
    int64_t open_retry_us = 0;
    /* Parser state of the current stream. */
    pd_ddp_rx_t rx;
    /* Generation of the apply state last seen by this task. */
    uint32_t seen_gen = 0;
    /* Pixels the parser may write, from the settings version in led_ver. Version 0 never matches: the
     * store starts at 1, so the first packet always reads the settings. */
    size_t led_limit = PD_LED_MAX;
    /* Settings version led_limit was read from, 0 when never read. */
    uint32_t led_ver = 0;
    pd_ddp_rx_reset(&rx);

    for (;;) {
        /* Current time, the on state, and the generation of the apply state. */
        int64_t now = esp_timer_get_time();
        bool on;
        uint32_t gen;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        on = s_on;
        gen = s_gen;
        xSemaphoreGive(s_lock);

        /* A transition, or the off state, closes the socket and starts a new stream. */
        if (gen != seen_gen || !on) {
            if (sock >= 0) {
                close(sock);
                sock = -1;
            }
            open_retry_us = 0;
            pd_ddp_rx_reset(&rx);
            seen_gen = gen;
        }
        if (!on) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
            continue;
        }
        if (sock < 0 && (open_retry_us == 0 || now >= open_retry_us)) {
            sock = open_socket();
            open_retry_us = sock < 0 ? now + SOCKET_RETRY_US : 0;
        }
        if (sock < 0) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
            continue;
        }

        /* Receives one datagram. The socket timeout bounds the wait; -1 means no data or an error. */
        int n = recv(sock, s_rx_buf, sizeof(s_rx_buf), 0);
        if (n < 0) {
            if (errno != EAGAIN && errno != EWOULDBLOCK) {
                ESP_LOGW(TAG, "recv failed: errno %d", errno);
                close(sock);
                sock = -1;
                open_retry_us = esp_timer_get_time() + SOCKET_RETRY_US;
            }
            continue;
        }
        if (n > 0) {
            /* Commit time before this packet, and its own time. */
            int64_t commit_us = published_commit_us();
            int64_t pkt_us = esp_timer_get_time();
            /* Configured LED count caps this packet: pixels past it are dropped. The copy refreshes only
             * when the settings version changes; the copy is static because this task is its only user, so it
             * stays off the 4096-byte task stack. */
            uint32_t ver = pd_settings_version(); /**< Current settings version. */
            if (ver != led_ver) {
                /* Settings copy, read without s_lock: pd_settings_get takes its own lock. */
                static pd_settings_t cfg;
                pd_settings_get(&cfg);
                led_limit = cfg.light.led_count;
                led_ver = ver;
            }
            if (commit_us != 0 && pkt_us - commit_us > PD_DDP_TIMEOUT_US) {
                pd_ddp_rx_reset(&rx);
                clear_published();
            }
            if (pd_ddp_rx_packet(&rx, s_rx_buf, (size_t)n, led_limit) == PD_DDP_COMMIT) {
                publish_frame(&rx, seen_gen, esp_timer_get_time());
            }
        }
    }
}

void pd_ddp_apply(bool on)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
        if (!s_lock) {
            ESP_LOGE(TAG, "mutex create failed");
            return;
        }
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (on != s_on) {
        s_on = on;
        s_gen++;
        memset(s_frame, 0, sizeof(s_frame));
        s_commit_us = 0;
    }
    if (on && !s_task && xTaskCreate(ddp_task, "ps_ddp", TASK_STACK, NULL, TASK_PRIO, &s_task) != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
        s_task = NULL;
    }
    /* Task to wake after the lock is released. */
    TaskHandle_t task = s_task;
    xSemaphoreGive(s_lock);
    if (task) {
        xTaskNotifyGive(task);
    }
}

size_t pd_ddp_frame(pd_rgb_t *out, size_t max)
{
    /* Pixel count to copy: the request, capped to the frame size. */
    size_t n = max < PD_LED_MAX ? max : PD_LED_MAX;
    if (!out || n == 0 || !s_lock) {
        return 0;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    /* Age of the published frame in microseconds, 0 when there is no frame. */
    int64_t age = s_commit_us == 0 ? 0 : esp_timer_get_time() - s_commit_us;
    if (s_commit_us == 0 || age >= PD_DDP_TIMEOUT_US) {
        xSemaphoreGive(s_lock);
        return 0;
    }
    memcpy(out, s_frame, n * sizeof(pd_rgb_t));
    xSemaphoreGive(s_lock);
    return n;
}
