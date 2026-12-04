/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure Panda Touch link logic: the stock 12-byte envelope and AA frame codecs, the receive matrix of stock PWR
 * 1.0.0.1, the advertisement, hello, link-reply, keepalive, probe, list, and unbind messages, the bind sweep, the
 * ten-MAC advertisement list, the shared record rate gates, and the frame-length rules of the two command tables.
 * No ESP-IDF, no allocation, no NVS, no queue, no log output, and no callback. Output is fixed data in
 * pwr_touch_effects_t, which the adapter applies in this order: transmissions, peer actions, record erase, network
 * request, owner action, publish. The unit holds no key bytes; the adapter owns them.
 * Threading: owner task only. Nothing here locks.
 * Time: every time is monotonic microseconds. A late wake produces one action per due operation.
 * Owner: PWR logic.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pwr_types.h"

/* ------------------------------------------------------------------------------------------
 * Wire constants
 * ---------------------------------------------------------------------------------------- */

/** Envelope length in bytes. */
#define PWR_TOUCH_ENV_LEN 12
/** Largest encoded PWR transmission: the envelope plus the 77-byte advertisement body. Every message the
 * adapter enqueues or encodes fits it: the advertisement is the longest body, and a status frame encodes to
 * PWR_TOUCH_ENV_LEN + PWR_TOUCH_STATUS_FRAME bytes. */
#define PWR_TOUCH_TX_MAX (PWR_TOUCH_ENV_LEN + PWR_TOUCH_ADVERT_BODY)
/** Largest ESP-NOW application message that this firmware accepts. */
#define PWR_TOUCH_MAX_MSG 250
/** Largest message body after the envelope. */
#define PWR_TOUCH_MAX_BODY (PWR_TOUCH_MAX_MSG - PWR_TOUCH_ENV_LEN)
/** Recipient magic that the PWR sends (the Touch's own magic). */
#define PWR_TOUCH_MAGIC_TO_TOUCH 0xE1
/** Recipient magic that the Touch sends (the PWR's own magic). Only this byte identifies an inbound message. */
#define PWR_TOUCH_MAGIC_TO_PWR 0xE0
/** Sender class of the PWR. Fixed in every outbound message. */
#define PWR_TOUCH_CLASS_PWR 0xCE
/** Sender class of the Touch. It is not an inbound admission rule. */
#define PWR_TOUCH_CLASS_TOUCH 0xD8
/** Flags byte of 01/01 and 03/05. */
#define PWR_TOUCH_FLAGS_PWR 0x0F
/** Flags byte of the Touch. It is not an inbound admission rule. */
#define PWR_TOUCH_FLAGS_TOUCH 0x01
/** Body length of the advertisement: count, up to ten MACs, and zero remainder. */
#define PWR_TOUCH_ADVERT_BODY 77
/** Largest peer list that an advertisement or a list request carries. */
#define PWR_TOUCH_ADVERT_MAX 10
/** Length of the raw credential record body: SSID[33], password[65], opaque u32, channel. */
#define PWR_TOUCH_CRED_LEN 103
/** Bytes of the SSID field including the terminator. */
#define PWR_TOUCH_SSID_FIELD 33
/** Bytes of the password field including the terminator. */
#define PWR_TOUCH_PASS_FIELD 65
/** Payload length of the cmd-1 status frame. */
#define PWR_TOUCH_STATUS_LEN 60
/** Total length of an AA frame carrying n payload bytes is n plus this. */
#define PWR_TOUCH_FRAME_OVERHEAD 7
/** Length of the cmd-1 status frame in bytes. */
#define PWR_TOUCH_STATUS_FRAME (PWR_TOUCH_STATUS_LEN + PWR_TOUCH_FRAME_OVERHEAD)
/** Longest AA frame body that the stock link accepts: declared body length 1 to 229. */
#define PWR_TOUCH_MAX_AA_BODY 229
/** Longest legal channel list. */
#define PWR_TOUCH_MAX_CHANNELS 14
/** Length of the stock peer record body: MAC[6], SSID[33], password[65], opaque u32, channel. */
#define PWR_TOUCH_RECORD_BODY 109
/** Length of the version 2 stored blob: version byte, then the 109-byte record. */
#define PWR_TOUCH_RECORD_LEN 110
/** Length of the legacy version 1 stored blob: version, channel, MAC. */
#define PWR_TOUCH_RECORD_V1_LEN 8
/** Longest data copy of a diagnostic. */
#define PWR_TOUCH_DIAG_DATA 16

/* Timing, in microseconds. All values are decoded from stock PWR 1.0.0.1 (stock-espnow.md sections 1.4 and 1.10). */
/** One bind channel hop and one advertisement. The country list is visited in ascending cyclic order. */
#define PWR_TOUCH_BIND_HOP_US 200000
/** Length of the bind advertisement window from the event 0 admission. */
#define PWR_TOUCH_BIND_WINDOW_US 20000000LL
/** Period of the hello while state 4 waits for the credential record. */
#define PWR_TOUCH_HELLO_US 200000
/** Length of the hello round from the connect request. */
#define PWR_TOUCH_HELLO_WINDOW_US 20000000LL
/** Period of the keepalive while the link is alive. */
#define PWR_TOUCH_KEEPALIVE_US 5000000
/** HTTP presence window: an HTTP contact keeps the Touch reachable this long (three times the 1 minute HTTP cadence). */
#define PWR_TOUCH_HTTP_PRESENT_US 180000000LL
/** Receive age at which the link clears alive. The state and the peer stay. */
#define PWR_TOUCH_LOST_AFTER_US 10000000
/** Period of the loss probe while alive is false. */
#define PWR_TOUCH_PROBE_US 200000
/** Number of probe sends after which the link reports lost. The state stays 5. */
#define PWR_TOUCH_PROBE_STRIKES 3
/** Shared rate gate of a 03/05 record refresh. */
#define PWR_TOUCH_RECORD_FAST_US 500000
/** Shared rate gate of a 04/04 record during the hello round. */
#define PWR_TOUCH_RECORD_BIND_US 2000000
/** Receive RSSI that a 04/04 record needs, in dBm. */
#define PWR_TOUCH_RECORD_RSSI_MIN (-50)
/** Period of one deferred status reply and one transport retry attempt. */
#define PWR_TOUCH_TICK_US 200000
/** Backoff of a failed status reply before the next attempt. */
#define PWR_TOUCH_TX_RETRY_US 5000000
/** Number of retries of a failed status reply. The first attempt plus three retries, then alive is cleared. */
#define PWR_TOUCH_TX_RETRIES 3
/** Number of immutably captured status replies that wait for their service tick. */
#define PWR_TOUCH_STATUS_QUEUE 10
/** Window in which the same command on the other transport is a duplicate, in microseconds. */
#define PWR_TOUCH_DEDUP_US 500000LL
/** Number of recent commands kept for cross-transport duplicate suppression. */
#define PWR_TOUCH_DEDUP_SLOTS 4

/** The one stored link state (S7). Values equal the stock wire states; LOST is not stored: linked and not
 * alive is a projection computed in pwr_touch_logic_snapshot. */
typedef enum {
    PWR_LINK_IDLE = 0,    /**< No peer and no window. */
    PWR_LINK_ADVERTISE = 1, /**< Bind advertisement window. */
    PWR_LINK_HELLO = 4,   /**< Hello round until the credential record. */
    PWR_LINK_LINKED = 5,  /**< Linked peer. */
    PWR_LINK_GAVE_UP = 6  /**< The bind or hello window expired. */
} pwr_link_state_t;

/* ------------------------------------------------------------------------------------------
 * Codec types
 * ---------------------------------------------------------------------------------------- */

/** Decoded envelope. body is a view into the caller's buffer and lives only during the call. */
typedef struct {
    uint8_t type;           /**< Message type, offset 0. */
    uint8_t state;          /**< Sender state, offset 1. */
    uint8_t magic;          /**< Recipient magic, offset 2. */
    uint8_t sender_class;   /**< Sender class, offset 3. Not an admission rule. */
    uint8_t flags;          /**< Flags, offset 4. Not an admission rule. */
    uint8_t dest[6];        /**< Destination address, offsets 5 to 10. */
    uint8_t body_len;       /**< Declared body length, offset 11. */
    const uint8_t *body;    /**< First body byte, or NULL when body_len is 0 or the bytes are not present. */
} pwr_touch_envelope_t;

/** Command kinds of a decoded AA frame. */
typedef enum {
    PWR_TOUCH_CMD_UNKNOWN = 0,   /**< A well-formed frame with a command number this firmware does not know. */
    PWR_TOUCH_CMD_POLL,          /**< Cmd 1, the status poll. */
    PWR_TOUCH_CMD_SET,           /**< Cmd 2, a switch or setting selector. */
    PWR_TOUCH_CMD_LIMIT,         /**< Cmd 3, a raw temperature limit byte. */
    PWR_TOUCH_CMD_DURATION,      /**< Cmd 4, the countdown duration, a full u32. */
    PWR_TOUCH_CMD_ENERGY_RESET,  /**< Cmd 5, reset the energy total. */
    PWR_TOUCH_CMD_CREDENTIALS    /**< Cmd 8, a framed credential record. */
} pwr_touch_cmd_kind_t;

/** Selectors of cmd 2. Values above 4 are admitted and have no effect. */
typedef enum {
    PWR_TOUCH_SEL_RELAY = 0,     /**< Relay. */
    PWR_TOUCH_SEL_AUTO_OFF = 1,  /**< Auto power-off gate. */
    PWR_TOUCH_SEL_COUNTDOWN = 2, /**< Raw stock countdown control byte: 0 stop, 1 run, 2 pause, 3 pause by web. */
    PWR_TOUCH_SEL_USB1 = 3,      /**< USB1. */
    PWR_TOUCH_SEL_FOLLOW = 4     /**< Stored follow flag. */
} pwr_touch_selector_t;

/** Validated Wi-Fi credentials. Never logged. */
typedef struct {
    char ssid[PWR_TOUCH_SSID_FIELD];     /**< NUL-terminated SSID, 0 to 32 characters. */
    char password[PWR_TOUCH_PASS_FIELD]; /**< NUL-terminated password, 0 to 64 characters. */
} pwr_touch_credentials_t;

/** Complete stock status source, projected from the one snapshot at a poll/barrier. */
typedef struct {
    uint16_t meter_word;          /**< Swapped low-16-bit stock 0x42 word. */
    uint8_t station_ip[16];       /**< Station IPv4 text, NUL padded, from the builder's stale-IP field. */
    float meter[5];               /**< V, A, W, live kWh, Hz. */
    uint8_t relay;                /**< Commanded relay level from the snapshot. */
    uint8_t auto_off;             /**< Auto power-off gate. */
    uint8_t countdown_ctl;        /**< Raw 0..3 control. */
    uint8_t usb1;                 /**< Commanded USB1 level from the snapshot. */
    uint8_t follow;               /**< Stored flag, not an output request. */
    uint8_t bed_raw;              /**< Raw Touch limit. */
    uint8_t nozzle_raw;           /**< Raw Touch limit. */
    uint32_t duration_s;          /**< Duration in seconds. */
    uint32_t left_s;              /**< Stored seconds left. */
} pwr_touch_status_t;

/**
 * Builds the stock status source from the one snapshot, so the Touch reads the same relay, USB1, limits, energy,
 * and countdown values as every other client. ip_cache is the persistent stale-IP field of one stock builder:
 * a snapshot with a station IP replaces it, and a snapshot without one reuses it.
 */
void pwr_touch_status_build(const pwr_snapshot_t *s, uint16_t meter_word, uint8_t ip_cache[16],
                            pwr_touch_status_t *out);

/** Decoded AA command. The payload view lives only during the call. */
typedef struct {
    uint8_t cmd;                  /**< Command number. */
    uint8_t n;                    /**< Declared payload length, offset 2. */
    uint8_t frame_len;            /**< Actual logical frame length, for handler admission. */
    pwr_touch_cmd_kind_t kind;    /**< Command kind. */
    uint8_t selector;             /**< Selector of SET, index of LIMIT, when the payload holds it. */
    uint8_t value;                /**< Value of SET, encoded limit byte of LIMIT, when the payload holds it. */
    uint8_t degrees_c;            /**< Limit in degrees C of LIMIT: the encoded value shifted right by one. */
    uint32_t seconds;             /**< Full-u32 duration of DURATION when the payload holds it. */
    const uint8_t *payload;       /**< First payload byte, NULL when n is 0. */
} pwr_touch_command_t;

/** Reasons of a diagnostic. */
typedef enum {
    PWR_TOUCH_REASON_NONE = 0,    /**< No diagnostic. */
    PWR_TOUCH_REASON_ADMITTED,    /**< An admitted command other than the poll. */
    PWR_TOUCH_REASON_UNKNOWN_CMD, /**< Rejected: a command number above 8. */
    PWR_TOUCH_REASON_SHORT,       /**< Rejected: missing metadata or fewer than 12 bytes. */
    PWR_TOUCH_REASON_OVERSIZE,    /**< Rejected: more than 250 bytes. */
    PWR_TOUCH_REASON_LENGTH,      /**< Rejected: the declared body length exceeds the received bytes. */
    PWR_TOUCH_REASON_IDENTITY,    /**< Rejected: the destination magic is not E0. */
    PWR_TOUCH_REASON_DESTINATION, /**< Rejected: a destination is not this station. */
    PWR_TOUCH_REASON_SOURCE,      /**< Rejected: a type 2 list came from an address other than the stored peer. */
    PWR_TOUCH_REASON_GENERATION,  /**< Retained for diagnostics; the stock link has no generation filter. */
    PWR_TOUCH_REASON_STATE,       /**< Rejected: the link state has no handler for this message. */
    PWR_TOUCH_REASON_CHANNEL,     /**< Retained for diagnostics; the stock link has no receive-channel filter. */
    PWR_TOUCH_REASON_SHAPE,       /**< Rejected: type, state, and body combination not permitted. */
    PWR_TOUCH_REASON_FRAME,       /**< Rejected: AA head, tail, or size. */
    PWR_TOUCH_REASON_CRC,         /**< Rejected: CRC, or CRC bytes not present in the backing storage. */
    PWR_TOUCH_REASON_PAYLOAD,     /**< Rejected: payload length of a known command. */
    PWR_TOUCH_REASON_CREDENTIALS, /**< Rejected: unterminated credential strings. */
    PWR_TOUCH_REASON_BIND_REPLY,  /**< Admitted: a connect request or an advertisement-list append. */
    PWR_TOUCH_REASON_DUPLICATE    /**< Ignored: the other transport applied the same command within 500 ms. */
} pwr_touch_reason_t;

/* ------------------------------------------------------------------------------------------
 * Link types
 * ---------------------------------------------------------------------------------------- */

/** One Touch peer: station address and the channel of its bind reply. */
typedef struct {
    uint8_t addr[6];   /**< Touch station address. */
    uint8_t channel;   /**< Channel of the bind reply, 1..14, zero when unknown. */
} pwr_touch_peer_t;

/** The stock 109-byte peer and credential record. */
typedef struct {
    uint8_t addr[6];      /**< Touch station address. */
    char ssid[PWR_TOUCH_SSID_FIELD];     /**< Station SSID from the Touch. */
    char password[PWR_TOUCH_PASS_FIELD]; /**< Station password from the Touch. */
    uint8_t opaque[4];    /**< Trailing u32 of the record. Decoded as having no reader; copied unchanged. */
    uint8_t channel;      /**< Station channel from byte 108 of the record. */
} pwr_touch_record_t;

/** One received message, copied by the adapter callback. */
typedef struct {
    uint8_t source[6];       /**< Transport source address. */
    uint8_t destination[6];  /**< Transport destination address. */
    uint8_t channel;         /**< Channel recorded by the radio at reception. */
    int8_t rssi;             /**< Signal strength. */
    uint16_t length;         /**< Message length. */
    int64_t arrival_us;      /**< Callback time, not dequeue time. */
    uint32_t generation;     /**< Retained for diagnostics; the stock link has no generation filter. */
    uint8_t data[PWR_TOUCH_MAX_MSG]; /**< Message bytes. */
} pwr_touch_rx_t;

/** Status of the network manager as the owner polls it. */
typedef struct {
    uint32_t generation;     /**< Generation of the latest request that the manager finished. */
    bool ready;              /**< The manager finished the latest request. */
    bool channel_ok;         /**< The latest channel set succeeded. */
    uint8_t channel;         /**< Radio channel at present. */
    uint8_t station_channel; /**< Associated station channel, 0 when unassociated. */
    bool station_up;         /**< Station associated. */
    uint8_t legal[PWR_TOUCH_MAX_CHANNELS]; /**< Legal channels of the country, in ascending order. */
    uint8_t legal_count;     /**< Number of legal channels. */
    uint32_t record_generation; /**< Record request whose driver apply completed. */
    bool record_done;           /**< The record request reached a terminal driver result. */
    bool record_ok;             /**< Driver credential/channel application succeeded. */
} pwr_touch_net_t;

/** Input event kinds. */
typedef enum {
    PWR_TOUCH_EV_RX = 0,      /**< A received ESP-NOW message. */
    PWR_TOUCH_EV_NET,         /**< A new network manager status. */
    PWR_TOUCH_EV_BIND_START,  /**< Start the bind event 0 window. */
    PWR_TOUCH_EV_UNBIND,      /**< Local unbind. */
    PWR_TOUCH_EV_DONE,        /**< Completion of an effect. */
    PWR_TOUCH_EV_PREFERENCE,  /**< The link priority setting changed. It no longer drives stock link policy. */
    PWR_TOUCH_EV_HTTP_CONTACT /**< One /get_power request: contact_us holds its arrival and contact_ip the client address; it counts only from the learned Touch address. It is not link presence. */
} pwr_touch_event_kind_t;

/** Effects whose completion the adapter reports. */
typedef enum {
    PWR_TOUCH_DONE_PEER_ADD = 0,  /**< Install of the encrypted peer; an existing entry counts as success. */
    PWR_TOUCH_DONE_BROADCAST_ADD, /**< Install of the broadcast peer. */
    PWR_TOUCH_DONE_RECORD         /**< Commit of the record write or erase. */
} pwr_touch_done_kind_t;

/** One input event. The payload member used follows the kind. */
typedef struct {
    pwr_touch_event_kind_t kind;   /**< Event kind. */
    pwr_touch_rx_t rx;             /**< PWR_TOUCH_EV_RX. */
    pwr_touch_net_t net;           /**< PWR_TOUCH_EV_NET. */
    pwr_touch_done_kind_t done;    /**< PWR_TOUCH_EV_DONE: effect kind. */
    bool ok;                       /**< PWR_TOUCH_EV_DONE: success. PWR_TOUCH_EV_PREFERENCE: prefer the Touch channel. */
    uint32_t generation;           /**< PWR_TOUCH_EV_DONE: generation the effect carried. */
    int64_t contact_us;            /**< PWR_TOUCH_EV_HTTP_CONTACT: arrival time of the request. */
    uint32_t contact_ip;           /**< PWR_TOUCH_EV_HTTP_CONTACT: client IPv4 in network order, 0 unknown. */
} pwr_touch_input_t;

/** Transport that delivered one command frame. */
typedef enum {
    PWR_TOUCH_VIA_ENOW = 0, /**< ESP-NOW AA frame. */
    PWR_TOUCH_VIA_HTTP      /**< POST /cmd body. */
} pwr_touch_via_t;

/** One recently applied command key for cross-transport duplicate suppression. */
typedef struct {
    bool used;       /**< The slot holds a key. */
    bool matched;    /**< A copy arrived on the other transport and was suppressed. */
    uint8_t via;     /**< Transport of the stored frame, a pwr_touch_via_t value. */
    uint8_t cmd;     /**< AA command number. */
    uint8_t n;       /**< Declared payload length. */
    uint8_t crc[2];  /**< Low byte first CRC bytes of the frame. */
    int64_t at_us;   /**< Arrival time of the stored frame. */
} pwr_touch_recent_t;

/** Message kinds the logic asks the adapter to send. */
typedef enum {
    PWR_TOUCH_TX_NONE = 0,   /**< Unused slot. */
    PWR_TOUCH_TX_ADVERT,     /**< 01/01 advertisement, broadcast, plaintext. */
    PWR_TOUCH_TX_HELLO,      /**< 04/04, empty body. */
    PWR_TOUCH_TX_LINKUP,     /**< 05/05, empty body. */
    PWR_TOUCH_TX_LIST,       /**< 02/05 list reply, empty body. */
    PWR_TOUCH_TX_KEEPALIVE,  /**< 08/05, empty body. */
    PWR_TOUCH_TX_PROBE,      /**< 03/05 probe, empty body. */
    PWR_TOUCH_TX_STATUS,     /**< 05/05 carrying the cmd-1 status frame, which the owner builds. */
    PWR_TOUCH_TX_UNBIND      /**< 04/05 with the body 5A A5. */
} pwr_touch_tx_kind_t;

/** One transmission. */
typedef struct {
    pwr_touch_tx_kind_t kind;   /**< Message kind. */
    uint8_t dest[6];            /**< Transport and envelope destination. */
} pwr_touch_tx_t;

/** Peer table operations, applied in the order of the fields. */
typedef struct {
    bool remove_broadcast;        /**< Remove the broadcast peer. */
    uint8_t remove_count;         /**< Number of addresses in remove. */
    uint8_t remove[2][6];         /**< Encrypted peers to remove; a missing entry is not an error. */
    bool add_broadcast;           /**< Add the unencrypted broadcast peer, initializing ESP-NOW when needed. */
    bool add_peer;                /**< Add an encrypted peer on the station interface. */
    pwr_touch_peer_t peer;        /**< Peer of add_peer. */
    uint32_t generation;          /**< Generation to report in the completion. */
} pwr_touch_peer_action_t;

/** Network manager request modes. They equal pd_net_touch_mode_t. */
typedef enum {
    PWR_TOUCH_NET_RELEASE = 0,   /**< Remove every Touch constraint. */
    PWR_TOUCH_NET_BIND           /**< Exclusive binding on the requested channel. */
} pwr_touch_net_mode_t;

/** Network manager request. The fields equal pd_net_touch_request_t. */
typedef struct {
    uint32_t generation;           /**< Request generation, answered in pwr_touch_net_t. */
    pwr_touch_net_mode_t mode;     /**< Mode. */
    uint8_t channel;               /**< Bind hop channel, 0 while the legal list is unknown. */
} pwr_touch_net_request_t;

/** Owner action kinds decoded from a Touch command. */
typedef enum {
    PWR_TOUCH_ACT_NONE = 0,         /**< No action. */
    PWR_TOUCH_ACT_RELAY,            /**< Relay set to the on flag. */
    PWR_TOUCH_ACT_AUTO_OFF,         /**< Auto-off gate set to the on flag. */
    PWR_TOUCH_ACT_USB1,             /**< USB1 set to the on flag. */
    PWR_TOUCH_ACT_FOLLOW,           /**< Stored follow flag set to the on flag. */
    PWR_TOUCH_ACT_DURATION,         /**< Countdown duration in seconds; sets duration and left, never starts. */
    PWR_TOUCH_ACT_ENERGY_RESET,     /**< Reset the energy total. */
    PWR_TOUCH_ACT_CD_CONTROL,       /**< Raw stock countdown control value 0..255; above 3 is ignored by the setter. */
    PWR_TOUCH_ACT_LIMIT,            /**< Raw limit byte with its selector 0 or 1. */
    PWR_TOUCH_ACT_RECORD,           /**< Raw 103-byte link record body, with its transport sender. */
    PWR_TOUCH_ACT_CREDENTIALS       /**< Cmd 8 credentials in record; the owner saves them when no network is stored. */
} pwr_touch_action_kind_t;

/** One by-value action copied out of protocol dispatch. */
typedef struct {
    pwr_touch_action_kind_t kind; /**< Discriminant. */
    bool on;                     /**< Relay, USB, auto-off, or follow value. */
    uint8_t selector;             /**< Limit index. */
    uint8_t value;                /**< Raw control or raw limit byte. */
    uint32_t seconds;             /**< Full-u32 duration. */
    int64_t arrival_us;           /**< Receive time, never a command deadline. */
    uint8_t source[6];            /**< Record sender, not an AA source restriction. */
    uint8_t record[103];          /**< Credentials/raw record, copied by value. */
} pwr_touch_action_t;

/** Diagnostic of one message: safe fields only, never a raw record or credentials. */
typedef struct {
    pwr_touch_reason_t reason;          /**< Reason, PWR_TOUCH_REASON_NONE when no diagnostic. */
    uint8_t type;                       /**< Envelope type, 0 when unknown. */
    uint8_t state;                      /**< Envelope state, 0 when unknown. */
    uint8_t cmd;                        /**< AA command, 0 when none. */
    uint16_t declared_len;              /**< Declared body length or message length. */
    uint8_t data_len;                   /**< Bytes in data. */
    uint8_t data[PWR_TOUCH_DIAG_DATA];  /**< First payload bytes of an admitted noncredential AA frame. */
    bool binding;                       /**< The message arrived while binding: the adapter logs every such message. */
    uint8_t channel;                    /**< Receive channel recorded by the radio. */
    uint8_t src[2];                     /**< Last two bytes of the source address. */
} pwr_touch_diag_t;

/** Bounded effects of one logic call. Fixed data only. */
typedef struct {
    pwr_touch_tx_t tx[4];                 /**< Transmissions, in order. */
    uint8_t tx_count;                     /**< Number of transmissions. */
    pwr_touch_peer_action_t peer;         /**< Peer table operations. */
    bool erase_record;                    /**< Erase the saved peer association. */
    bool net_valid;                       /**< net holds a new request. */
    pwr_touch_net_request_t net;          /**< Network manager request. */
    pwr_touch_action_t action;            /**< Decoded owner action. */
    bool poll_status;                     /**< An RX poll arrived: the owner builds and queues one status reply. */
    int handler_result;                   /**< Dispatch-level stock handler result, valid when handler_result_valid. */
    bool handler_result_valid;            /**< handler_result holds a decoded result. */
    bool publish;                         /**< Mark the state dirty. */
    pwr_touch_diag_t diag;                /**< Diagnostic. */
} pwr_touch_effects_t;

/** Link logic state. Holds no power snapshot and no key bytes. A rejected message leaves the state unchanged. */
typedef struct {
    pwr_link_state_t wire_state;   /**< The one stored link state, equal to the stock wire values; plus alive. */
    bool have_own;                 /**< The station address is set. Until then every message is rejected. */
    uint8_t own[6];                /**< Station address. */
    bool alive;                    /**< Stock link-alive flag, cleared by ten seconds without admitted traffic. */
    bool have_peer;                /**< A runtime peer exists. */
    pwr_touch_peer_t peer;         /**< Runtime peer. */
    bool peer_ready;               /**< The encrypted peer is installed. */
    bool have_saved;               /**< A durable peer association is known (loaded or written). */
    uint8_t discovery[6];          /**< Connect sender that the hello addresses, or FF when linked. */
    uint8_t channel;               /**< Current radio channel used in envelope byte 4. */
    bool keepalive_sent;           /**< A keepalive left in this link session. */
    int64_t last_keepalive_us;     /**< Time of the latest keepalive. */
    bool have_rx;                  /**< An admitted message arrived since boot or since the last peer change. */
    int64_t last_rx_us;            /**< Arrival time of the newest admitted message. */
    bool have_http;                /**< An HTTP contact arrived since boot. */
    int64_t http_last_us;          /**< Arrival time of the newest HTTP contact. */
    uint32_t http_ip;              /**< Client IPv4 that the last accepted /cmd frame came from, network order. */
    bool http_ip_known;            /**< http_ip holds an address. */
    bool http_present;             /**< The HTTP contact is inside its presence window. */
    bool http_pending;             /**< A valid POST /cmd frame waits for its owner result. */
    uint32_t http_pending_ip;      /**< Client address to learn when the owner accepts that frame. */
    int64_t http_pending_us;       /**< Arrival time of that frame. */
    bool boot_pending;             /**< Boot effects not yet emitted. */
    int64_t boot_us;               /**< Time of the boot effects. */
    uint32_t generation;           /**< Peer table generation published in completions. */
    bool bcast_ready;              /**< The broadcast peer is installed. */
    bool transport_error;          /**< The latest peer install failed. */
    bool persist_pending;          /**< A record write or erase is not yet durable. */
    bool persist_error;            /**< The latest record write or erase failed. */
    uint8_t advert[PWR_TOUCH_ADVERT_BODY]; /**< Advertisement body: count, MAC list, zero remainder. */
    uint8_t legal_count;           /**< Legal channel count of the latest network status. */
    uint8_t legal[PWR_TOUCH_MAX_CHANNELS]; /**< Legal channels, ascending. */
    uint32_t net_gen;              /**< Generation of the latest network request. */
    uint32_t net_status_gen;       /**< Generation of the latest network status consumed for the bind hop. */
    bool net_ready;                /**< The latest network request is finished. */
    bool net_ok;                   /**< The latest channel set succeeded. */
    uint8_t net_channel;           /**< Radio channel of the latest network status. */
    bool station_up;               /**< Station associated, for the status reply send gate. */
    uint8_t station_channel;       /**< Associated station channel, 0 when unassociated. */
    int64_t bind_start_us;         /**< Admission time of the bind window. */
    int64_t bind_deadline_us;      /**< End of the bind or hello window. */
    uint8_t hop_index;             /**< Position in the ascending cyclic country list. */
    uint8_t hop_channel;           /**< Channel of the current hop. */
    bool hop_wait_ack;             /**< The manager has not answered the current hop. */
    bool hop_ok;                   /**< The current hop is on the radio: an advertisement may go out. */
    int64_t hop_due_us;            /**< Time of the next hop. */
    int64_t advert_due_us;         /**< Time of the next advertisement of the current hop. */
    int64_t hello_due_us;          /**< Time of the next hello. */
    bool rec_pending;              /**< A 04/04 record action waits for pwr_touch_logic_record_applied. */
    uint8_t rec_src[6];            /**< Sender of the pending record. */
    uint8_t rec_channel;           /**< Channel on which the pending record arrived. */
    int64_t last_record_us;        /**< Time of the latest applied record: the shared 500 ms and 2 s gate. */
    bool have_record;              /**< last_record_us is valid. */
    uint8_t probe_strikes;         /**< Probe sends since alive was cleared, capped at three. */
    bool lost_reported;            /**< The three-strike lost flag is set. */
    int64_t probe_due_us;          /**< Time of the next probe. */
    bool prefer_touch;             /**< Retained preference, no longer selects the channel. */
    pwr_touch_recent_t recent[PWR_TOUCH_DEDUP_SLOTS]; /**< Recent command keys, oldest overwritten first. */
    uint8_t recent_next;           /**< Next slot to overwrite. */
    pwr_touch_recent_t pending;    /**< Key of the last mapped command, stored when the owner accepts it. */
} pwr_touch_logic_t;

/* ------------------------------------------------------------------------------------------
 * Codecs
 * ---------------------------------------------------------------------------------------- */

/** Returns the CRC-16/MODBUS (init FFFF, reflected A001, no final XOR) of data. */
uint16_t pwr_touch_crc16(const uint8_t *data, size_t n);
/** Decodes and checks the envelope length rules. out->body is a view of data. */
bool pwr_touch_decode_envelope(const uint8_t *data, size_t n, pwr_touch_envelope_t *out);
/** Decodes an AA frame of exactly n bytes: head, tail, size, low-byte-first CRC, and the command payload rules. */
bool pwr_touch_decode_frame(const uint8_t *data, size_t n, pwr_touch_command_t *out);
/**
 * Decodes with independent logical length and available backing storage. Returns -1 for an AA validation failure
 * or a missing table node, and 0 for a valid handler candidate. frame_len is the actual logical frame length and
 * available is the number of initialized bytes behind frame. The ESP-NOW table has commands 1 to 5 and 8; the
 * HTTP table has commands 2 to 5 and 8.
 */
int pwr_touch_decode_dispatch(const uint8_t *frame, size_t available, uint8_t frame_len, bool http,
                              pwr_touch_command_t *out);
/** Writes an AA frame and returns its length, or 0 when capacity or n does not fit. */
size_t pwr_touch_encode_frame(uint8_t cmd, const uint8_t *body, size_t n, uint8_t *out, size_t capacity);
/** Validates a 103-byte credential record (both strings terminated) and copies the strings. */
bool pwr_touch_decode_credentials(const uint8_t *rec, size_t n, pwr_touch_credentials_t *out);
/**
 * Returns true when the link may queue an immutable status reply: the wire state is LINKED with an installed peer,
 * and the link is alive or the station is associated. queued is the replies already waiting, at most
 * PWR_TOUCH_STATUS_QUEUE. The transport booking and the start state stay with the caller.
 */
bool pwr_touch_status_queue_ready(pwr_link_state_t wire, bool peer_ready, bool alive, bool station_up,
                                  unsigned queued);
/**
 * Returns true when the status drain may send the head reply: one waits, the radio is free, and the link holds
 * state LINKED. The service cadence and the head bookkeeping stay with the caller.
 */
bool pwr_touch_status_drain_ready(unsigned queued, bool transport_ready, pwr_link_state_t wire);
/** Returns true when a bind start opens the advertisement window: the event moved the wire state to ADVERTISE. */
bool pwr_touch_bind_accepts(pwr_link_state_t wire);
/** Status-reply retry state: attempts since the last success, armed while one retry waits for its backoff. */
typedef struct {
    bool pending;     /**< A retry waits for due_us. */
    uint8_t attempts; /**< Retries scheduled for the in-flight frame, at most PWR_TOUCH_TX_RETRIES. */
    int64_t due_us;   /**< Earliest time of the next retry attempt. */
} pwr_touch_retry_t;
/** Outcome of one send completion. */
typedef enum {
    PWR_TOUCH_RETRY_NONE = 0, /**< Nothing to do: a success, or a failed non-retryable first attempt. */
    PWR_TOUCH_RETRY_ARMED,    /**< The failure is retryable and attempts remain: the caller stages the frame for due_us. */
    PWR_TOUCH_RETRY_EXHAUSTED /**< Retries ran out or a retry failed: the caller clears alive. */
} pwr_touch_retry_done_t;
/** Clears the retry: no attempt waits and no attempt was scheduled. */
void pwr_touch_retry_init(pwr_touch_retry_t *r);
/**
 * Advances the retry on one send completion. A success clears an armed retry; a retryable failure with attempts left
 * arms the next attempt at now_us + PWR_TOUCH_TX_RETRY_US; any other failure of a retry exhausts it. A failed
 * non-retryable first attempt is NONE: the caller counts it and moves on.
 */
pwr_touch_retry_done_t pwr_touch_retry_done(pwr_touch_retry_t *r, bool ok, bool is_retry, bool retryable,
                                            int64_t now_us);
/**
 * Returns true when an armed retry is due. The radio hold, the send slot, and completion idleness stay with the
 * caller, as does the drop when the slot reports an immediate failure.
 */
bool pwr_touch_retry_due(const pwr_touch_retry_t *r, int64_t now_us);
/** Drops an armed retry without an attempt. */
void pwr_touch_retry_drop(pwr_touch_retry_t *r);
/** NVS-side record staging of the Touch adapter: the outstanding write, the durable comparison, and the captured record. */
typedef struct {
    bool have_blob;                      /**< A blob waits for the NVS write. */
    uint8_t blob[PWR_TOUCH_RECORD_LEN];  /**< Outstanding blob. */
    bool saved_known;                    /**< saved holds the durable record. */
    uint8_t saved[PWR_TOUCH_RECORD_LEN]; /**< Durable record. */
    bool rec_valid;                      /**< A RECORD action was captured. */
    pwr_touch_record_t rec;              /**< Captured record. */
} pwr_touch_record_stage_t;
/** Staging outcome of one record completion: at most one of write, cancel, and warn is set. */
typedef struct {
    bool write;   /**< The caller must request an NVS write of the staged blob. */
    bool cancel;  /**< The caller must cancel the outstanding NVS operation. */
    bool warn;    /**< The caller must log the invalid-record warning. */
    bool publish; /**< The durable match changed the snapshot. */
} pwr_touch_stage_out_t;
/**
 * Stages one captured raw record: the stock copies the changed record and marks it dirty before the driver apply, so
 * a later driver failure cannot discard it; an unchanged record is not saved again, as the stock compares the 109
 * bytes before it marks the record dirty; a record the boot decoder would reject never reaches NVS. Then completes
 * the raw 04/04 record application through the link logic. A durable match also clears the pending and error latches
 * and sets have_saved. The NVS set, the warning line, and the transport settle stay with the caller.
 */
void pwr_touch_record_stage(pwr_touch_logic_t *s, pwr_touch_record_stage_t *st, bool accepted, int64_t now_us,
                            pwr_touch_effects_t *fx, pwr_touch_stage_out_t *out);
/**
 * Records one NVS write or erase outcome in the staging: a durable write becomes the comparison baseline, and a
 * durable erase clears it. The link completion event stays with the caller.
 */
void pwr_touch_record_staged_done(pwr_touch_record_stage_t *st, bool ok);
/** Encodes all 60 bytes and the AA envelope. Returns 67, or 0 for short output. */
size_t pwr_touch_encode_status(const pwr_touch_status_t *status, uint8_t *out, size_t capacity);
/** Encodes one PWR message. The advertisement needs its 77-byte body; the other kinds take no body. */
size_t pwr_touch_encode_message(pwr_touch_tx_kind_t kind, uint8_t channel, const uint8_t dest[6],
                                const uint8_t *body, size_t body_n, uint8_t *out, size_t capacity);
/** Serializes the version 2 peer record: version 2, then the 109-byte record. Writes 110 bytes. */
void pwr_touch_record_encode(const pwr_touch_record_t *rec, uint8_t out[PWR_TOUCH_RECORD_LEN]);
/**
 * Validates and decodes a stored peer record. Accepts the version 2 blob (110 bytes) and the legacy version 1 blob
 * (8 bytes: version, channel, MAC). A legacy record leaves ssid, password, and opaque zero and sets *legacy.
 */
bool pwr_touch_record_decode(const uint8_t *data, size_t n, pwr_touch_record_t *out, bool *legacy);
/** Builds a record from a transport sender and a 103-byte record body. */
void pwr_touch_record_from_body(pwr_touch_record_t *out, const uint8_t src[6], const uint8_t body[PWR_TOUCH_CRED_LEN]);
/** Returns the stable explanatory text of an error class; the empty string for none. */
const char *pwr_touch_error_text(pwr_touch_error_t error);
/** Returns the wire name of a link state. */
const char *pwr_touch_state_name(pwr_touch_state_t state);

/* ------------------------------------------------------------------------------------------
 * Link state machine
 * ---------------------------------------------------------------------------------------- */

/**
 * Initializes the logic. With a stored peer the stock state is 5, alive, with a fresh receive baseline and no hello;
 * the boot effects install its encrypted entry on the first tick. Without one the state is 0 and only the receive and
 * broadcast resources are installed. Set the station address before the first message.
 */
void pwr_touch_logic_init(pwr_touch_logic_t *s, const pwr_touch_peer_t *stored_or_null, int64_t now_us);
/** Sets the station address that both the transport and the envelope destination must equal. */
void pwr_touch_logic_set_own(pwr_touch_logic_t *s, const uint8_t addr[6]);
/**
 * Handles one event. out is cleared first. A rejected message changes no link state and fills only out->diag.
 * An HTTP contact records the presence time only: it never changes the ESP-NOW link.
 */
void pwr_touch_logic_event(pwr_touch_logic_t *s, const pwr_touch_input_t *event, int64_t now_us,
                           pwr_touch_effects_t *out);
/**
 * Handles one raw HTTP AA frame without copying it. available is the number of initialized bytes and frame_len is
 * the stock logical length (content_len & 0xFF). A valid frame whose handler result is 0 from a known client address
 * becomes the learned Touch HTTP address and an HTTP contact. It changes no link state and sends nothing.
 */
void pwr_touch_logic_http_frame(pwr_touch_logic_t *s, const uint8_t *frame, size_t available, uint8_t frame_len,
                                uint32_t client_ip, int64_t arrival_us, pwr_touch_effects_t *out);
/**
 * Commits or discards the duplicate key and the HTTP identity of the last mapped action. Only an action that the owner
 * applied with result 0 stores its key, becomes the learned Touch HTTP address, and counts as an HTTP contact. A
 * refused action stores and learns nothing, so the copy on the other transport can still apply. Owner task only.
 * Returns effects through out, which the caller cleared.
 */
void pwr_touch_logic_action_commit(pwr_touch_logic_t *s, bool accepted, pwr_touch_effects_t *out);
/** Runs every due timer once, including the advertisement hop, hello, loss, probes, keepalive, and HTTP presence. */
void pwr_touch_logic_tick(pwr_touch_logic_t *s, int64_t now_us, pwr_touch_effects_t *out);
/** Returns the earliest due time, or INT64_MAX when no timer runs. Includes the HTTP presence deadline. */
int64_t pwr_touch_logic_deadline(const pwr_touch_logic_t *s);
/** Returns the time at which the HTTP presence ends, or INT64_MAX when the presence is not set. */
int64_t pwr_touch_logic_http_deadline(const pwr_touch_logic_t *s);
/** Clears the HTTP presence once its window ended. Returns true on the transition, so the caller publishes once. */
bool pwr_touch_logic_http_expire(pwr_touch_logic_t *s, int64_t now_us);
/** Copies the state for publication. A linked but not alive link reports LINKED with reachable false. */
void pwr_touch_logic_snapshot(const pwr_touch_logic_t *s, int64_t now_us, pwr_touch_snapshot_t *out);
/**
 * Completes the raw 04/04 record application. Only accepted=true sends the 05/05 link reply, stores the sender as
 * the peer, sets the discovery destination to FF, and enters state 5. A refusal leaves state 4 and its timeout.
 */
void pwr_touch_logic_record_applied(pwr_touch_logic_t *s, bool accepted, int64_t now_us, pwr_touch_effects_t *out);
/** Clears alive after the transport exhausted the status-reply retries. The state, peer, and channel stay. */
void pwr_touch_logic_alive_lost(pwr_touch_logic_t *s, int64_t now_us, pwr_touch_effects_t *out);
/** Returns true when the advertisement list holds addr. */
bool pwr_touch_logic_list_has(const pwr_touch_logic_t *s, const uint8_t addr[6]);
