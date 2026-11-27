/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host stub of esp-mqtt's client header: the types, event ids, and calls that the compiled pd_ha.c names. The host test
// never starts a client, so every call fails or returns an invalid handle.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/** MQTT client handle. */
typedef void *esp_mqtt_client_handle_t;
/** MQTT event base type of esp_event. */
typedef const char *esp_event_base_t;

/** Error categories of an esp-mqtt event. */
enum {
    MQTT_ERROR_TYPE_CONNECTION_REFUSED = 1,
    MQTT_ERROR_TYPE_TCP_TRANSPORT = 2,
    MQTT_ERROR_TYPE_SUBSCRIBE_FAILED = 3,
};

/** Broker return codes that a refused connection reports. */
enum {
    MQTT_CONNECTION_REFUSE_ID_REJECTED = 2,
    MQTT_CONNECTION_REFUSE_SERVER_UNAVAILABLE = 3,
    MQTT_CONNECTION_REFUSE_BAD_USERNAME = 4,
    MQTT_CONNECTION_REFUSE_NOT_AUTHORIZED = 5,
};

/** MQTT protocol version field of the client configuration. */
#define MQTT_PROTOCOL_V_3_1_1 4

/** Event id of an esp-mqtt event. */
typedef enum {
    MQTT_EVENT_ANY = -1,      /**< Every event. */
    MQTT_EVENT_ERROR = 0,     /**< Error. */
    MQTT_EVENT_CONNECTED,     /**< Connected. */
    MQTT_EVENT_DISCONNECTED,  /**< Disconnected. */
    MQTT_EVENT_SUBSCRIBED,    /**< Subscribed. */
    MQTT_EVENT_PUBLISHED,     /**< Published. */
    MQTT_EVENT_DATA,          /**< Inbound data. */
    MQTT_EVENT_BEFORE_CONNECT,/**< Before the connect attempt. */
} esp_mqtt_event_id_t;

/** Error details of an esp-mqtt event. */
typedef struct {
    int error_type;             /**< One of the MQTT_ERROR_TYPE_ values. */
    int connect_return_code;    /**< Broker return code of a refused connection. */
    int esp_tls_last_esp_err;   /**< Last esp-tls error. */
    int esp_tls_stack_err;      /**< Last esp-tls stack error. */
    int esp_transport_sock_errno; /**< Last socket error. */
} esp_mqtt_error_codes_t;

/** One esp-mqtt event. */
typedef struct {
    esp_mqtt_event_id_t event_id; /**< Event kind. */
    const char *topic;            /**< Topic of a data event. */
    int topic_len;                /**< Topic length of a data event. */
    const char *data;             /**< Payload of a data event. */
    int data_len;                 /**< Payload length of this event. */
    int total_data_len;           /**< Whole payload length of a fragmented event. */
    int current_data_offset;      /**< Offset of this fragment. */
    int msg_id;                   /**< Message id. */
    bool retain;                  /**< True when the broker marked the message as retained. */
    esp_mqtt_error_codes_t *error_handle; /**< Error details of an error event. */
} esp_mqtt_event_t;

/** Handle of one esp-mqtt event. */
typedef esp_mqtt_event_t *esp_mqtt_event_handle_t;

/** Client configuration; only the members that pd_ha.c sets. */
typedef struct {
    struct {
        struct {
            const char *uri;  /**< Broker URI. */
            const char *host; /**< Broker host. */
            int port;         /**< Broker port. */
        } address; /**< Broker address. */
    } broker; /**< Broker section. */
    struct {
        const char *username; /**< Broker user name. */
        const char *client_id; /**< Client id. */
        struct {
            const char *password; /**< Broker password. */
        } authentication; /**< Authentication section. */
    } credentials; /**< Credentials section. */
    struct {
        int keepalive;    /**< Keepalive in seconds. */
        int protocol_ver; /**< Protocol version. */
        struct {
            const char *topic; /**< Last-will topic. */
            const char *msg;   /**< Last-will payload. */
            int msg_len;       /**< Last-will payload length. */
            int qos;           /**< Last-will QoS. */
            int retain;        /**< Last-will retain flag. */
        } last_will; /**< Last-will section. */
    } session; /**< Session section. */
    struct {
        int reconnect_timeout_ms; /**< Reconnect timeout. */
    } network; /**< Network section. */
} esp_mqtt_client_config_t;

/** Event group id of every event. */
#define ESP_EVENT_ANY_ID -1

esp_mqtt_client_handle_t esp_mqtt_client_init(const esp_mqtt_client_config_t *config);
esp_err_t esp_mqtt_client_register_event(esp_mqtt_client_handle_t client, esp_mqtt_event_id_t event,
                                         void (*handler)(void *, esp_event_base_t, int32_t, void *), void *arg);
esp_err_t esp_mqtt_client_start(esp_mqtt_client_handle_t client);
esp_err_t esp_mqtt_client_stop(esp_mqtt_client_handle_t client);
esp_err_t esp_mqtt_client_destroy(esp_mqtt_client_handle_t client);
int esp_mqtt_client_publish(esp_mqtt_client_handle_t client, const char *topic, const char *payload, int len, int qos,
                            int retain);
int esp_mqtt_client_subscribe(esp_mqtt_client_handle_t client, const char *topic, int qos);
