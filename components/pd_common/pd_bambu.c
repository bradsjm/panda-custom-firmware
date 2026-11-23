/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Bambu LAN MQTT client. One task owns the session: it waits for the station IP, connects with
 * esp-mqtt, reassembles report fragments, asks for a pushall (5 min rule), and reconnects with
 * backoff. Reports go to pd_printer.c. No lock of this file is held during an esp-mqtt call.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_tls_errors.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mqtt_client.h"

#include "pd.h"
#include "pd_bambu_parse.h"

/** Log tag of this module. */
static const char *TAG = "ps_bambu";

/** Event bit: the wanted target changed, or a reconnect was requested. */
#define EV_RESTART (1 << 0)
/** Event bit: a pushall was requested through pd_bambu_request_full. */
#define EV_PUSH (1 << 1)
/** Event bit: the session is down (disconnect, refused, or transport error). */
#define EV_DOWN (1 << 2)

/** First reconnect delay in milliseconds. */
#define BACKOFF_MIN_MS 2000
/** Longest reconnect delay in milliseconds. */
#define BACKOFF_MAX_MS 60000
/** Time the client may take to connect before the session counts as down. */
#define CONNECT_TIMEOUT_US (30LL * 1000000)
/** Time from the accepted CONNACK in which the printer has to accept the report subscription. */
#define SUBSCRIBE_TIMEOUT_US (30LL * 1000000)
/** Time after the subscription, or after the pushall that follows it, in which a valid report with a phase has to arrive. */
#define REPORT_TIMEOUT_US (60LL * 1000000)
/** Minimum time between two pushall requests to the same IP. */
#define PUSH_INTERVAL_US (300LL * 1000000)
/** MQTT receive buffer size. Larger reports arrive in fragments. */
#define MQTT_BUF_SIZE 8192

/** The Bambu connection that the settings ask for. */
typedef struct {
    bool enabled;               /**< A serial, IP, and access code are set and the source is Bambu. */
    char ip[PD_LEN_IP];         /**< Printer IPv4 address. */
    char serial[PD_LEN_SERIAL]; /**< Printer serial. */
    char code[PD_LEN_CODE];     /**< LAN access code. */
} target_t;

/** How one session ended. */
typedef enum {
    END_RESTART, /**< The target changed or a reconnect was requested. */
    END_DOWN,    /**< The connection failed or dropped. */
    END_AUTH,    /**< The printer refused the user name or the access code. */
} end_t;

/**
 * State of the running session. The MQTT task writes most fields and the client task reads them;
 * s_lock guards connected_us, report_from_us, push_due_us, and fail. The volatile flags need no lock.
 */
typedef struct {
    uint32_t epoch;             /**< Printer epoch for this session. */
    char ip[PD_LEN_IP];         /**< Printer IP of this session. */
    char report_topic[48];      /**< device/<serial>/report. */
    char request_topic[48];     /**< device/<serial>/request. */
    volatile bool connected;    /**< CONNACK accepted. Set after connected_us. */
    int64_t connected_us;       /**< Time of the accepted CONNACK, for the subscription deadline. Under s_lock. */
    volatile bool refused;      /**< CONNACK refused for user name or authorization. */
    const char *fail;           /**< Plain-language reason why the connection failed, NULL when none. Under s_lock. */
    volatile bool got_report;   /**< A valid report with a phase arrived in this session. */
    volatile bool subscribed;   /**< The report subscription was accepted. Set after report_from_us and push_due_us. */
    int64_t report_from_us;     /**< Start of the report deadline: the later of the subscription and the pushall. Under s_lock. */
    int64_t push_due_us;        /**< Time when the deferred pushall may go out, 0 when none is waiting. Under s_lock. */
    char *buf;                  /**< Reassembly buffer, NULL when no fragmented report is open. */
    int total;                  /**< Total length of the report being reassembled. */
    int got;                    /**< Bytes received so far. */
    bool drop;                  /**< Skip the rest of the current message. */
} session_t;

/**
 * Protects s_want, s_auth_latch, s_up, the push bookkeeping, and the locked fields of s_ses.
 * Never held across esp-mqtt calls.
 */
static SemaphoreHandle_t s_lock;
/** Event group that wakes the client task. */
static EventGroupHandle_t s_ev;
/** The wanted target. */
static target_t s_want;
/** True after the printer refused the access code. Cleared when the target changes. */
static bool s_auth_latch;
/** True while the session is subscribed and a pushall can be sent. */
static bool s_up;
/** IP of the last pushall request. */
static char s_push_ip[PD_LEN_IP];
/** Time of the last pushall request. */
static int64_t s_push_us;
/** True when a pushall was requested at least once. */
static bool s_push_have;
/** The running session. Only one exists at a time. */
static session_t s_ses;
/** Reason of the last logged connection failure, NULL after a good session. Client task only. */
static const char *s_last_fail;

/** Seconds until the next pushall may go to s_want.ip, 0 when allowed now. Lock held. */
static uint32_t push_wait_locked(void)
{
    if (!s_push_have || strcmp(s_push_ip, s_want.ip) != 0) {
        return 0;
    }
    /* Time since the last request. */
    int64_t elapsed = esp_timer_get_time() - s_push_us;
    if (elapsed >= PUSH_INTERVAL_US) {
        return 0;
    }
    return (uint32_t)((PUSH_INTERVAL_US - elapsed + 999999) / 1000000);
}

/** Records a pushall for the 5 min rule. Lock held. */
static void push_record_locked(const char *ip)
{
    snprintf(s_push_ip, sizeof(s_push_ip), "%s", ip);
    s_push_us = esp_timer_get_time();
    s_push_have = true;
}

/** Publishes the pushall request. Called from the client task or the MQTT event handler. */
static void publish_pushall(esp_mqtt_client_handle_t client)
{
    /** Request that asks the printer for a full status report. */
    static const char payload[] = "{\"pushing\":{\"sequence_id\":\"0\",\"command\":\"pushall\",\"version\":1,\"push_target\":1}}";
    /* Publish result. */
    int id = esp_mqtt_client_publish(client, s_ses.request_topic, payload, (int)sizeof(payload) - 1, 0, 0);
    if (id < 0) {
        ESP_LOGW(TAG, "pushall publish failed (%d)", id);
    } else {
        ESP_LOGI(TAG, "pushall requested");
    }
}

/** Frees the open reassembly buffer. */
static void reasm_free(void)
{
    free(s_ses.buf);
    s_ses.buf = NULL;
    s_ses.total = 0;
    s_ses.got = 0;
}

/** Hands one complete report to the printer module. Counts it only when it gave the session a phase. */
static void deliver(const char *json, int len)
{
    if (pd_printer_bambu_feed(s_ses.epoch, json, (size_t)len)) {
        s_ses.got_report = true;
    }
}

/** Handles one MQTT_EVENT_DATA fragment. Reassembles up to PD_BP_MAX_DOC bytes. */
static void on_data(esp_mqtt_event_handle_t ev)
{
    if (ev->current_data_offset == 0) {
        reasm_free();
        s_ses.drop = false;
        /* Topic arrives only with the first fragment. */
        size_t tl = strlen(s_ses.report_topic);
        if ((size_t)ev->topic_len != tl || memcmp(ev->topic, s_ses.report_topic, tl) != 0) {
            s_ses.drop = true;
        } else if (ev->total_data_len <= 0 || ev->total_data_len > PD_BP_MAX_DOC) {
            ESP_LOGW(TAG, "Report of %d bytes dropped", ev->total_data_len);
            s_ses.drop = true;
        } else if (ev->data_len < ev->total_data_len) {
            s_ses.buf = malloc((size_t)ev->total_data_len);
            if (!s_ses.buf) {
                ESP_LOGW(TAG, "No memory for a %d byte report", ev->total_data_len);
                s_ses.drop = true;
            }
            s_ses.total = ev->total_data_len;
            s_ses.got = 0;
        }
    }
    if (s_ses.drop) {
        return;
    }
    if (!s_ses.buf) {
        if (ev->current_data_offset == 0) {
            deliver(ev->data, ev->data_len);
        }
        return;
    }
    if (ev->current_data_offset != s_ses.got || ev->current_data_offset + ev->data_len > s_ses.total) {
        ESP_LOGW(TAG, "Report fragment out of order");
        s_ses.drop = true;
        reasm_free();
        return;
    }
    memcpy(s_ses.buf + ev->current_data_offset, ev->data, (size_t)ev->data_len);
    s_ses.got += ev->data_len;
    if (s_ses.got == s_ses.total) {
        deliver(s_ses.buf, s_ses.total);
        reasm_free();
    }
}

/** Handles an MQTT error event. Marks refused logins, keeps the failure reason, and signals that the session is down. */
static void on_error(esp_mqtt_event_handle_t ev)
{
    /* Error details from esp-mqtt. */
    esp_mqtt_error_codes_t *e = ev->error_handle;
    /* New failure reason, NULL when this error gives none. */
    const char *reason = NULL;
    /* True when the printer refused the access code. */
    bool refused = false;
    if (!e) {
        return;
    }
    if (e->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
        ESP_LOGW(TAG, "Printer refused the connection (code %d)", (int)e->connect_return_code);
        if (e->connect_return_code == MQTT_CONNECTION_REFUSE_BAD_USERNAME ||
            e->connect_return_code == MQTT_CONNECTION_REFUSE_NOT_AUTHORIZED) {
            refused = true;
        } else {
            reason = "printer refused the connection";
        }
    } else if (e->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT) {
        ESP_LOGW(TAG, "Transport error: tls 0x%x, stack 0x%x, errno %d", e->esp_tls_last_esp_err, e->esp_tls_stack_err,
                 e->esp_transport_sock_errno);
        /* Socket error number of the failed connection. */
        int no = e->esp_transport_sock_errno;
        if (no == ECONNREFUSED) {
            reason = "port 8883 refused the connection";
        } else if (no == ETIMEDOUT || no == EHOSTUNREACH || no == ENETUNREACH ||
                   e->esp_tls_last_esp_err == ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT) {
            reason = "printer not reachable";
        } else if (no == ECONNRESET) {
            reason = "printer closed the connection";
        } else if (e->esp_tls_last_esp_err != ESP_OK) {
            reason = "secure connection failed";
        } else {
            reason = "network error";
        }
    } else {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (refused) {
        s_ses.refused = true;
    }
    if (reason) {
        s_ses.fail = reason;
    }
    xSemaphoreGive(s_lock);
    xEventGroupSetBits(s_ev, EV_DOWN);
}

/** esp-mqtt event handler. Runs in the MQTT task. */
static void mqtt_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    /* Event data of this callback. */
    esp_mqtt_event_handle_t ev = data;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED: {
        /* Time of the accepted CONNACK. connected follows it under the same lock. */
        int64_t connected_us = esp_timer_get_time();
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_ses.connected_us = connected_us;
        s_ses.connected = true;
        xSemaphoreGive(s_lock);
        ESP_LOGI(TAG, "Connected to the printer");
        if (esp_mqtt_client_subscribe(ev->client, s_ses.report_topic, 0) < 0) {
            ESP_LOGW(TAG, "Subscribe request failed");
            xEventGroupSetBits(s_ev, EV_DOWN);
        }
        break;
    }
    case MQTT_EVENT_SUBSCRIBED: {
        /* esp-mqtt reports a rejected SUBACK here with error_type SUBSCRIBE_FAILED, not as an error event. */
        if (ev->error_handle && ev->error_handle->error_type == MQTT_ERROR_TYPE_SUBSCRIBE_FAILED) {
            pd_log_event(PD_LOG_WARN, "Printer refused the report subscription");
            xEventGroupSetBits(s_ev, EV_DOWN);
            break;
        }
        /* True when the 5 min rule allows a pushall now. */
        bool push = false;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_up = true;
        s_ses.report_from_us = esp_timer_get_time();
        s_ses.push_due_us = 0;
        if (push_wait_locked() == 0) {
            push_record_locked(s_ses.ip);
            push = true;
        } else {
            /* The client task sends the pushall when the 5 min window opens. */
            s_ses.push_due_us = s_push_us + PUSH_INTERVAL_US;
        }
        xSemaphoreGive(s_lock);
        s_ses.subscribed = true;
        /* The report stream is up, so the link waits for the first valid report. */
        pd_printer_bambu_link(s_ses.epoch, PD_LINK_WAITING);
        if (push) {
            publish_pushall(ev->client);
        }
        break;
    }
    case MQTT_EVENT_DATA:
        on_data(ev);
        break;
    case MQTT_EVENT_ERROR:
        on_error(ev);
        break;
    case MQTT_EVENT_DISCONNECTED:
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (!s_ses.fail && !s_ses.refused) {
            s_ses.fail = "printer closed the connection";
        }
        s_ses.connected = false;
        xSemaphoreGive(s_lock);
        xEventGroupSetBits(s_ev, EV_DOWN);
        break;
    default:
        break;
    }
}

/** Sends the deferred pushall of this session once the 5 min window is open. Called from the client task. */
static void send_deferred_pushall(esp_mqtt_client_handle_t client)
{
    /* Current time and the session fields copied under the lock. */
    int64_t now = esp_timer_get_time();
    bool subscribed;
    int64_t push_due_us;
    /* True when the request goes out in this call. */
    bool go = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    subscribed = s_ses.subscribed;
    push_due_us = s_ses.push_due_us;
    xSemaphoreGive(s_lock);
    if (!subscribed || push_due_us == 0 || now < push_due_us) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (push_wait_locked() == 0) {
        push_record_locked(s_ses.ip);
        go = true;
    } else {
        /* Another pushall used the window first, so wait for the next one. */
        s_ses.push_due_us = now + (int64_t)push_wait_locked() * 1000000;
    }
    xSemaphoreGive(s_lock);
    if (go) {
        publish_pushall(client);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_ses.push_due_us = 0;
        s_ses.report_from_us = now;
        xSemaphoreGive(s_lock);
    }
}

/** Runs one MQTT session against the target until it ends. */
static end_t run_session(const target_t *t)
{
    /* Strings that the esp-mqtt config points to. esp-mqtt copies them in init. */
    char uri[40], client_id[24];
    memset(&s_ses, 0, sizeof(s_ses));
    s_ses.epoch = pd_printer_bambu_epoch();
    snprintf(s_ses.ip, sizeof(s_ses.ip), "%s", t->ip);
    snprintf(s_ses.report_topic, sizeof(s_ses.report_topic), "device/%s/report", t->serial);
    snprintf(s_ses.request_topic, sizeof(s_ses.request_topic), "device/%s/request", t->serial);
    snprintf(uri, sizeof(uri), "mqtts://%s:8883", t->ip);
    snprintf(client_id, sizeof(client_id), "ps_%s", pd_net_mac_id());
    xEventGroupClearBits(s_ev, EV_DOWN | EV_PUSH);
    /* The phase of the previous session no longer counts. The link is CONNECTING (or stays STALE). */
    pd_printer_bambu_session_start(s_ses.epoch);

    /* Client configuration: TLS without a CA, 30 s keepalive, own reconnect logic. */
    esp_mqtt_client_config_t cfg = {
        .broker.address.uri = uri,
        .broker.verification.skip_cert_common_name_check = true,
        .credentials.username = "bblp",
        .credentials.client_id = client_id,
        .credentials.authentication.password = t->code,
        .session.keepalive = 30,
        .network.disable_auto_reconnect = true,
        .network.timeout_ms = 10000,
        .buffer.size = MQTT_BUF_SIZE,
        .buffer.out_size = 512,
        .task.stack_size = 6144,
    };
    /* Client handle. */
    esp_mqtt_client_handle_t client = esp_mqtt_client_init(&cfg);
    if (!client) {
        ESP_LOGE(TAG, "esp_mqtt_client_init failed");
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_ses.fail = "MQTT client did not start";
        xSemaphoreGive(s_lock);
        pd_printer_bambu_link(s_ses.epoch, PD_LINK_OFFLINE);
        return END_DOWN;
    }
    /* Calls that can fail. */
    esp_err_t err = esp_mqtt_client_register_event(client, MQTT_EVENT_ANY, mqtt_event, NULL);
    if (err == ESP_OK) {
        err = esp_mqtt_client_start(client);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "MQTT client start failed: %s", esp_err_to_name(err));
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_ses.fail = "MQTT client did not start";
        xSemaphoreGive(s_lock);
        esp_mqtt_client_destroy(client);
        pd_printer_bambu_link(s_ses.epoch, PD_LINK_OFFLINE);
        return END_DOWN;
    }
    ESP_LOGI(TAG, "Connecting to %s", uri);

    /* Result of this session and its start time. */
    end_t end = END_DOWN;
    int64_t t0 = esp_timer_get_time();
    for (;;) {
        /* Session state copied once per iteration under the lock. */
        bool connected, subscribed, got_report, refused;
        int64_t connected_us, report_from_us, push_due_us;
        /* Bits that woke the loop. */
        EventBits_t bits = xEventGroupWaitBits(s_ev, EV_RESTART | EV_DOWN | EV_PUSH, pdFALSE, pdFALSE, pdMS_TO_TICKS(1000));
        xSemaphoreTake(s_lock, portMAX_DELAY);
        connected = s_ses.connected;
        connected_us = s_ses.connected_us;
        subscribed = s_ses.subscribed;
        got_report = s_ses.got_report;
        refused = s_ses.refused;
        report_from_us = s_ses.report_from_us;
        push_due_us = s_ses.push_due_us;
        xSemaphoreGive(s_lock);
        if (bits & EV_PUSH) {
            xEventGroupClearBits(s_ev, EV_PUSH);
            publish_pushall(client);
            /* A requested pushall replaces the deferred one and restarts the report deadline. */
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_ses.push_due_us = 0;
            s_ses.report_from_us = esp_timer_get_time();
            report_from_us = s_ses.report_from_us;
            xSemaphoreGive(s_lock);
            push_due_us = 0;
        }
        send_deferred_pushall(client);
        if (bits & EV_RESTART) {
            end = END_RESTART;
            break;
        }
        if (bits & EV_DOWN) {
            end = refused ? END_AUTH : END_DOWN;
            break;
        }
        if (!connected && esp_timer_get_time() - t0 > CONNECT_TIMEOUT_US) {
            ESP_LOGW(TAG, "Connect timed out");
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_ses.fail = "no answer in 30 s";
            xSemaphoreGive(s_lock);
            break;
        }
        /* A connected session has to get its subscription accepted in time. */
        if (connected && !subscribed && esp_timer_get_time() - connected_us > SUBSCRIBE_TIMEOUT_US) {
            pd_log_event(PD_LOG_WARN, "Printer did not accept the report subscription for %d s, reconnecting",
                         (int)(SUBSCRIBE_TIMEOUT_US / 1000000));
            break;
        }
        /* The deadline runs only after the session had a chance to get a full report. */
        if (subscribed && push_due_us == 0 && !got_report && esp_timer_get_time() - report_from_us > REPORT_TIMEOUT_US) {
            pd_log_event(PD_LOG_WARN, "No report from the printer for %d s, reconnecting", (int)(REPORT_TIMEOUT_US / 1000000));
            break;
        }
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_up = false;
    xSemaphoreGive(s_lock);
    esp_mqtt_client_destroy(client);
    reasm_free();
    return end;
}

/** Waits up to ms for a restart request. Returns early when one arrives. */
static void wait_restart(uint32_t ms)
{
    xEventGroupWaitBits(s_ev, EV_RESTART, pdFALSE, pdFALSE, pdMS_TO_TICKS(ms));
}

/** Client task: waits for a target and a station IP, runs sessions, and backs off between them. */
static void bambu_task(void *arg)
{
    (void)arg;
    /* Delay before the next connection attempt. */
    uint32_t backoff = BACKOFF_MIN_MS;
    for (;;) {
        /* Wanted target and latch, copied under the lock. */
        target_t t;
        bool latched;
        if (xEventGroupClearBits(s_ev, EV_RESTART) & EV_RESTART) {
            /* A target change or reconnect request lets the next failure log again. */
            s_last_fail = NULL;
        }
        xSemaphoreTake(s_lock, portMAX_DELAY);
        t = s_want;
        latched = s_auth_latch;
        xSemaphoreGive(s_lock);

        if (!t.enabled || latched) {
            wait_restart(5000);
            backoff = BACKOFF_MIN_MS;
            continue;
        }
        if (!pd_net_sta_up()) {
            pd_printer_bambu_link(pd_printer_bambu_epoch(), PD_LINK_OFFLINE);
            wait_restart(2000);
            continue;
        }

        /* How the session ended. */
        end_t end = run_session(&t);
        /* Session outcome copied under the lock. The destroyed client no longer writes these fields. */
        bool got_report;
        const char *fail;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        got_report = s_ses.got_report;
        fail = s_ses.fail;
        xSemaphoreGive(s_lock);
        /* A good session or an authentication failure clears the failure note. A failure logs once per reason. */
        if (end == END_AUTH || got_report) {
            s_last_fail = NULL;
        } else if (end == END_DOWN && fail && (!s_last_fail || strcmp(fail, s_last_fail) != 0)) {
            pd_log_event(PD_LOG_WARN, "Connect failed: %s (%s, SN %s)", fail, t.ip, t.serial);
            s_last_fail = fail;
        }
        if (end == END_AUTH) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            /* A target that changed during teardown gets a new attempt instead of the latch. */
            if (memcmp(&t, &s_want, sizeof(t)) == 0) {
                s_auth_latch = true;
            }
            xSemaphoreGive(s_lock);
            pd_printer_bambu_link(s_ses.epoch, PD_LINK_AUTH_FAILED);
            continue;
        }
        if (end == END_RESTART) {
            backoff = BACKOFF_MIN_MS;
            continue;
        }
        pd_printer_bambu_link(s_ses.epoch, PD_LINK_OFFLINE);
        if (got_report) {
            backoff = BACKOFF_MIN_MS;
        }
        ESP_LOGI(TAG, "Reconnect in %u ms", (unsigned)backoff);
        wait_restart(backoff);
        backoff = backoff * 2 > BACKOFF_MAX_MS ? BACKOFF_MAX_MS : backoff * 2;
    }
}

esp_err_t pd_bambu_start(void)
{
    if (s_lock) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    s_ev = xEventGroupCreate();
    if (!s_lock || !s_ev) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(bambu_task, "ps_bambu", 3072, NULL, 5, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void pd_bambu_apply(bool enabled, const char *ip, const char *serial, const char *code, bool retry)
{
    if (!s_lock) {
        return;
    }
    /* New target and whether the session must restart. */
    target_t t = {.enabled = enabled};
    bool restart;
    snprintf(t.ip, sizeof(t.ip), "%s", ip);
    snprintf(t.serial, sizeof(t.serial), "%s", serial);
    snprintf(t.code, sizeof(t.code), "%s", code);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    restart = memcmp(&t, &s_want, sizeof(t)) != 0 || (retry && s_auth_latch);
    if (restart) {
        s_want = t;
        s_auth_latch = false;
    }
    xSemaphoreGive(s_lock);
    if (restart) {
        xEventGroupSetBits(s_ev, EV_RESTART);
    }
}

void pd_bambu_reconnect(void)
{
    if (s_ev) {
        xEventGroupSetBits(s_ev, EV_RESTART);
    }
}

esp_err_t pd_bambu_request_full(void)
{
    if (!s_lock) {
        return ESP_ERR_INVALID_STATE;
    }
    /* Session state and the wait, read under the lock. */
    bool up;
    uint32_t wait;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    up = s_up;
    wait = push_wait_locked();
    if (up && wait == 0) {
        push_record_locked(s_ses.ip);
    }
    xSemaphoreGive(s_lock);
    if (!up || wait > 0) {
        return ESP_ERR_INVALID_STATE;
    }
    xEventGroupSetBits(s_ev, EV_PUSH);
    return ESP_OK;
}

uint32_t pd_bambu_full_wait_s(void)
{
    if (!s_lock) {
        return 0;
    }
    /* Wait read under the lock. */
    uint32_t wait;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    wait = push_wait_locked();
    xSemaphoreGive(s_lock);
    return wait;
}
