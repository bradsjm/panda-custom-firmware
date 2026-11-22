/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure Panda Touch link logic: the 12-byte envelope and AA frame codecs, admission rules, command decoding, the
 * status payload, the link state machine (binding, hello, linked, lost, unbind), channel-dwell scheduling, channel
 * follow, HTTP presence, and the record codec. No ESP-IDF, no allocation, no NVS, no queue, no log output, and no
 * callback. Output is fixed data in pwr_touch_effects_t, which the owner and the adapter apply in this order:
 * transmissions, peer actions, record action, network request, owner action, pause update, publish.
 * The unit holds no key bytes. The adapter owns them.
 * Threading: owner task only. Nothing here locks.
 * Time: every time is monotonic microseconds. A late wake produces one action per due operation.
 * Owner: PWR logic. Contract: /tmp/pwr-spikes/phase4-contract.md sections 2 and 3.1.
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
/** Largest ESP-NOW application message. */
#define PWR_TOUCH_MAX_MSG 250
/** Largest message body after the envelope. */
#define PWR_TOUCH_MAX_BODY (PWR_TOUCH_MAX_MSG - PWR_TOUCH_ENV_LEN)
/** Recipient magic that the PWR sends (the Touch's own magic). */
#define PWR_TOUCH_MAGIC_TO_TOUCH 0xE1
/** Recipient magic that the Touch sends (the PWR's own magic). */
#define PWR_TOUCH_MAGIC_TO_PWR 0xE0
/** Sender class of the PWR. */
#define PWR_TOUCH_CLASS_PWR 0xCE
/** Sender class of the Touch. */
#define PWR_TOUCH_CLASS_TOUCH 0xD8
/** Flags byte the PWR sends. */
#define PWR_TOUCH_FLAGS_PWR 0x0F
/** Flags byte the Touch sends. */
#define PWR_TOUCH_FLAGS_TOUCH 0x01
/** Body length of the advertisement. */
#define PWR_TOUCH_ADVERT_BODY 77
/** Length of the raw credential record: SSID[33], password[65], u32, flag. */
#define PWR_TOUCH_CRED_LEN 103
/** Bytes of the SSID field including the terminator. */
#define PWR_TOUCH_SSID_FIELD 33
/** Bytes of the password field including the terminator. */
#define PWR_TOUCH_PASS_FIELD 65
/** Payload length of the cmd-1 status frame. */
#define PWR_TOUCH_STATUS_LEN 60
/** Total length of an AA frame carrying n payload bytes is n plus this. */
#define PWR_TOUCH_FRAME_OVERHEAD 7
/** Largest AA frame of a known command (cmd 8, the credential record) in bytes. POST /cmd refuses a longer body. */
#define PWR_TOUCH_HTTP_MAX_FRAME (PWR_TOUCH_CRED_LEN + PWR_TOUCH_FRAME_OVERHEAD)
/** Length of the cmd-1 status frame in bytes. */
#define PWR_TOUCH_STATUS_FRAME (PWR_TOUCH_STATUS_LEN + PWR_TOUCH_FRAME_OVERHEAD)
/** Longest legal channel list. */
#define PWR_TOUCH_MAX_CHANNELS 14
/** Length of the stored peer record in bytes. */
#define PWR_TOUCH_RECORD_LEN 8
/** Longest data copy of a diagnostic. */
#define PWR_TOUCH_DIAG_DATA 16

/* Timing, in microseconds. */
/** Bind window while the station is up and kept on its channel, from admission of the bind start. */
#define PWR_TOUCH_BIND_KEEP_WINDOW_US 120000000LL
/** Acknowledged dwell per channel while stepping. The window is the number of legal channels times this value. */
#define PWR_TOUCH_DWELL_US 15000000LL
/** Period of the advertisement while binding, on the kept channel or inside one dwell. */
#define PWR_TOUCH_ADVERT_PERIOD_US 2000000LL
/** Wait before the next channel after a failed channel set. */
#define PWR_TOUCH_DWELL_RETRY_US 1000000LL
/** Wait for credentials before link-up is sent anyway. */
#define PWR_TOUCH_LINKUP_FALLBACK_US 1000000LL
/** Period of the hello sequence until the first poll. */
#define PWR_TOUCH_HELLO_RETRY_US 5000000LL
/** Period of the keepalive. */
#define PWR_TOUCH_KEEPALIVE_US 5000000LL
/** Receive age at which a linked peer becomes lost. */
#define PWR_TOUCH_LOST_AFTER_US 10000000LL
/** Retry period of a failed record write or erase. */
#define PWR_TOUCH_RECORD_RETRY_US 5000000LL
/** HTTP presence window: an HTTP contact keeps the Touch reachable this long (three times the 1 minute HTTP cadence). */
#define PWR_TOUCH_HTTP_PRESENT_US 180000000LL

/* ------------------------------------------------------------------------------------------
 * Codec types
 * ---------------------------------------------------------------------------------------- */

/** Decoded envelope. body is a view into the caller's buffer and lives only during the call. */
typedef struct {
    uint8_t type;           /**< Message type, offset 0. */
    uint8_t state;          /**< Sender state, offset 1. */
    uint8_t magic;          /**< Recipient magic, offset 2. */
    uint8_t sender_class;   /**< Sender class, offset 3. */
    uint8_t flags;          /**< Flags, offset 4. */
    uint8_t dest[6];        /**< Destination address, offsets 5 to 10. */
    uint8_t body_len;       /**< Declared body length, offset 11. */
    const uint8_t *body;    /**< First body byte, or NULL when body_len is 0. */
} pwr_touch_envelope_t;

/** Command kinds of a decoded AA frame. */
typedef enum {
    PWR_TOUCH_CMD_UNKNOWN = 0,   /**< A well-formed frame with a command number this firmware does not know. */
    PWR_TOUCH_CMD_POLL,          /**< Cmd 1, the status poll. */
    PWR_TOUCH_CMD_SET,           /**< Cmd 2, a switch or setting selector. */
    PWR_TOUCH_CMD_LIMIT,         /**< Cmd 3, a temperature limit: bits 1 to 7 are degrees C, bit 0 is a per-channel flag that is ignored. */
    PWR_TOUCH_CMD_DURATION,      /**< Cmd 4, the countdown duration. */
    PWR_TOUCH_CMD_ENERGY_RESET,  /**< Cmd 5, reset the energy total. */
    PWR_TOUCH_CMD_CREDENTIALS    /**< Cmd 8, a framed credential record. */
} pwr_touch_cmd_kind_t;

/** Selectors of cmd 2. */
typedef enum {
    PWR_TOUCH_SEL_RELAY = 0,    /**< Relay. */
    PWR_TOUCH_SEL_AUTO_OFF = 1, /**< Auto power-off. */
    PWR_TOUCH_SEL_COUNTDOWN = 2, /**< Countdown control (decoded from the stock image): 1 start or resume, 3 pause, 0 and 2 cancel. */
    PWR_TOUCH_SEL_USB1 = 3,     /**< USB1. */
    PWR_TOUCH_SEL_FOLLOW = 4    /**< USB1 follows the relay. */
} pwr_touch_selector_t;

/** Validated Wi-Fi credentials. Never logged. */
typedef struct {
    char ssid[PWR_TOUCH_SSID_FIELD];     /**< NUL-terminated SSID, 0 to 32 characters. */
    char password[PWR_TOUCH_PASS_FIELD]; /**< NUL-terminated password, 0 to 64 characters. */
} pwr_touch_credentials_t;

/** Decoded AA command. The payload view lives only during the call. */
typedef struct {
    uint8_t cmd;                  /**< Command number. */
    uint8_t n;                    /**< Declared payload length. */
    pwr_touch_cmd_kind_t kind;    /**< Command kind. */
    uint8_t selector;             /**< Selector of SET, index of LIMIT. */
    uint8_t value;                /**< Value of SET, encoded limit byte of LIMIT (limit and flag). */
    uint8_t degrees_c;            /**< Limit in degrees C of LIMIT: the encoded value shifted right by one. */
    uint32_t seconds;             /**< Duration of DURATION, 1..86400. */
    const uint8_t *payload;       /**< First payload byte, NULL when n is 0. */
} pwr_touch_command_t;

/** Reasons of a diagnostic. */
typedef enum {
    PWR_TOUCH_REASON_NONE = 0,    /**< No diagnostic. */
    PWR_TOUCH_REASON_ADMITTED,    /**< An admitted command other than the poll. */
    PWR_TOUCH_REASON_UNKNOWN_CMD, /**< Rejected: a command number above 8. */
    PWR_TOUCH_REASON_SHORT,       /**< Rejected: missing metadata or fewer than 12 bytes. */
    PWR_TOUCH_REASON_OVERSIZE,    /**< Rejected: more than 250 bytes. */
    PWR_TOUCH_REASON_LENGTH,      /**< Rejected: the declared body length does not match. */
    PWR_TOUCH_REASON_IDENTITY,    /**< Rejected: magic, class, or flags. */
    PWR_TOUCH_REASON_DESTINATION, /**< Rejected: a destination is not this station. */
    PWR_TOUCH_REASON_SOURCE,      /**< Rejected: wrong peer or an unusable bind source. */
    PWR_TOUCH_REASON_GENERATION,  /**< Rejected: stale bind or link generation. */
    PWR_TOUCH_REASON_STATE,       /**< Rejected: no active link and no bind window. */
    PWR_TOUCH_REASON_CHANNEL,     /**< Rejected: the receive channel is not a legal channel. */
    PWR_TOUCH_REASON_SHAPE,       /**< Rejected: type, state, and body combination not permitted. */
    PWR_TOUCH_REASON_FRAME,       /**< Rejected: AA head, tail, or size. */
    PWR_TOUCH_REASON_CRC,         /**< Rejected: CRC. */
    PWR_TOUCH_REASON_PAYLOAD,     /**< Rejected: payload length or value of a known command. */
    PWR_TOUCH_REASON_CREDENTIALS, /**< Rejected: unterminated credential strings. */
    PWR_TOUCH_REASON_BIND_REPLY   /**< Admitted: a bind reply while binding. */
} pwr_touch_reason_t;

/* ------------------------------------------------------------------------------------------
 * Link types
 * ---------------------------------------------------------------------------------------- */

/** One Touch peer: station address and the channel of its bind reply. */
typedef struct {
    uint8_t addr[6];   /**< Touch station address. */
    uint8_t channel;   /**< Channel of the bind reply, 1..14. */
} pwr_touch_peer_t;

/** One received message, copied by the adapter callback. */
typedef struct {
    uint8_t source[6];       /**< Transport source address. */
    uint8_t destination[6];  /**< Transport destination address. */
    uint8_t channel;         /**< Channel recorded by the radio at reception. */
    int8_t rssi;             /**< Signal strength. */
    uint16_t length;         /**< Message length. */
    int64_t arrival_us;      /**< Callback time, not dequeue time. */
    uint32_t generation;     /**< Bind and link generation published by the owner when the callback ran. */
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
    bool conflict;           /**< Wi-Fi and the Touch channel differ and cannot coexist. */
} pwr_touch_net_t;

/** Input event kinds. */
typedef enum {
    PWR_TOUCH_EV_RX = 0,      /**< A received ESP-NOW message. */
    PWR_TOUCH_EV_NET,         /**< A new network manager status. */
    PWR_TOUCH_EV_BIND_START,  /**< Start a bind window. */
    PWR_TOUCH_EV_UNBIND,      /**< Local unbind. */
    PWR_TOUCH_EV_DONE,        /**< Completion of an effect. */
    PWR_TOUCH_EV_PREFERENCE,  /**< The link priority setting changed. */
    PWR_TOUCH_EV_HTTP_FRAME,  /**< One raw AA frame from POST /cmd: rx.data and rx.length hold the frame, rx.arrival_us its arrival. It is an HTTP contact, not link presence. */
    PWR_TOUCH_EV_HTTP_CONTACT /**< One GET /get_power request: contact_us holds its arrival. It is not link presence. */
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
} pwr_touch_input_t;

/** Message kinds the logic asks the adapter to send. */
typedef enum {
    PWR_TOUCH_TX_NONE = 0,   /**< Unused slot. */
    PWR_TOUCH_TX_ADVERT,     /**< 01/01 advertisement, broadcast, plaintext. */
    PWR_TOUCH_TX_HELLO,      /**< 04/04, empty body. */
    PWR_TOUCH_TX_LINKUP,     /**< 05/05, empty body. */
    PWR_TOUCH_TX_KEEPALIVE,  /**< 08/05, empty body. */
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

/** Record operation kinds. */
typedef enum {
    PWR_TOUCH_REC_NONE = 0,   /**< Nothing to do. */
    PWR_TOUCH_REC_WRITE,      /**< Write the record of the peer, then commit. */
    PWR_TOUCH_REC_ERASE       /**< Erase the record key, then commit. */
} pwr_touch_rec_kind_t;

/** One record operation. */
typedef struct {
    pwr_touch_rec_kind_t kind;   /**< Operation. */
    pwr_touch_peer_t peer;       /**< Peer of a write. */
    uint32_t generation;         /**< Record generation to report in the completion. */
} pwr_touch_record_action_t;

/** Network manager request modes. They equal pd_net_touch_mode_t. */
typedef enum {
    PWR_TOUCH_NET_RELEASE = 0,   /**< Remove every Touch constraint. */
    PWR_TOUCH_NET_BIND,          /**< Exclusive binding on the requested channel. */
    PWR_TOUCH_NET_BOUND          /**< Hold the stored Touch channel according to the preference. */
} pwr_touch_net_mode_t;

/** Network manager request. The fields equal pd_net_touch_request_t. */
typedef struct {
    uint32_t generation;           /**< Request generation, answered in pwr_touch_net_t. */
    pwr_touch_net_mode_t mode;     /**< Mode. */
    uint8_t channel;               /**< Dwell channel or bound channel, 0 when binding without a channel yet. */
    bool prefer_touch;             /**< Link priority is touch. */
    bool reconcile_ap;             /**< Reconsider the access point selection now. */
} pwr_touch_net_request_t;

/** Owner action kinds decoded from a Touch command. */
typedef enum {
    PWR_TOUCH_ACT_NONE = 0,         /**< No action. */
    PWR_TOUCH_ACT_RELAY,            /**< Relay set to on. */
    PWR_TOUCH_ACT_AUTO_OFF,         /**< Auto-off set to on. */
    PWR_TOUCH_ACT_USB1,             /**< USB1 set to on. */
    PWR_TOUCH_ACT_FOLLOW,           /**< USB1 follow set to on. */
    PWR_TOUCH_ACT_DURATION,         /**< Countdown duration in seconds; never starts a countdown. */
    PWR_TOUCH_ACT_ENERGY_RESET,     /**< Reset the energy total. */
    PWR_TOUCH_ACT_CD_START,         /**< Start or resume the Touch-owned countdown. */
    PWR_TOUCH_ACT_CD_PAUSE,         /**< Pause the Touch-owned countdown, keeping the remaining time. */
    PWR_TOUCH_ACT_CD_CANCEL,        /**< Cancel the Touch-owned countdown. */
    PWR_TOUCH_ACT_CREDENTIALS       /**< Offer Wi-Fi credentials; the owner applies them only without a saved network. */
} pwr_touch_action_kind_t;

/** One decoded owner action. */
typedef struct {
    pwr_touch_action_kind_t kind;      /**< Action kind. */
    bool on;                           /**< Value of the switch actions. */
    uint32_t seconds;                  /**< Value of the duration action. */
    int64_t arrival_us;                /**< Callback time of the message, for the owner deadline (+400 ms). */
    pwr_touch_credentials_t cred;      /**< Credentials of PWR_TOUCH_ACT_CREDENTIALS. */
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
    pwr_touch_tx_t tx[3];                 /**< Transmissions, in order. */
    uint8_t tx_count;                     /**< Number of transmissions. */
    pwr_touch_peer_action_t peer;         /**< Peer table operations. */
    pwr_touch_record_action_t record;     /**< Record operation. */
    bool net_valid;                       /**< net holds a new request. */
    pwr_touch_net_request_t net;          /**< Network manager request. */
    pwr_touch_action_t action;            /**< Decoded owner action. */
    bool pause_update;                    /**< Apply touch_lost to the countdown pause reasons. */
    bool touch_lost;                      /**< New value of PWR_PAUSE_TOUCH_LOST. */
    bool publish;                         /**< Mark the state dirty. */
    uint32_t generation;                  /**< Generation to publish to the receive callback. */
    pwr_touch_diag_t diag;                /**< Diagnostic. */
} pwr_touch_effects_t;

/** Link logic state. Holds no power snapshot and no key bytes. A rejected message leaves it byte-identical. */
typedef struct {
    pwr_touch_state_t state;       /**< Link state. */
    bool have_own;                 /**< The station address is set. Until then every message is rejected. */
    uint8_t own[6];                /**< Station address. */
    uint32_t generation;           /**< Bind and link generation. */
    bool prefer_touch;             /**< Link priority is touch. */
    bool boot_pending;             /**< Boot effects not yet emitted. */
    int64_t boot_us;               /**< Time of the boot effects. */
    bool have_peer;                /**< A runtime selected peer exists. */
    pwr_touch_peer_t peer;         /**< Selected peer. While binding, the prior peer. */
    bool peer_ready;               /**< The encrypted peer is installed. */
    bool cand_pending;             /**< A candidate install is in flight. */
    bool have_prev;                /**< prev holds the peer that the candidate replaces. */
    pwr_touch_peer_t prev;         /**< Peer before the candidate. */
    bool has_rx;                   /**< An admitted frame arrived since the peer was selected. */
    int64_t last_rx_us;            /**< Arrival time of the newest admitted frame. */
    bool have_http;                /**< An HTTP contact arrived since boot. */
    int64_t http_last_us;          /**< Arrival time of the newest HTTP contact. */
    int64_t hello_us;              /**< Time of the latest hello. */
    bool linkup_sent;              /**< Link-up sent in this hello round. */
    bool have_ka;                  /**< ka_us is valid. */
    int64_t ka_us;                 /**< Time of the latest keepalive. */
    bool reported_lost;            /**< touch_lost as last reported. */
    int64_t bind_deadline_us;      /**< End of the bind window. */
    uint8_t bind_phase;            /**< 0 waits for the legal list, 1 waits for the ack, 2 dwells, 3 waits to retry, 4 keeps the station channel. */
    bool bind_keep;                /**< The window runs on the kept station channel: no stepping and no channel request. */
    int64_t bind_start_us;         /**< Admission time of the bind window. */
    uint8_t dwell_idx;             /**< Position in the dwell order: channels 1, 6, 11, then the other legal channels ascending. */
    uint8_t dwell_ch;              /**< Channel of the dwell. */
    int64_t dwell_due_us;          /**< Time of the next step. */
    bool bcast_ready;              /**< The broadcast peer is installed. */
    bool adv_on;                   /**< Advertising is armed: the kept channel, or an acknowledged dwell. */
    int64_t adv_due_us;            /**< Time of the next advertisement while adv_on. */
    uint32_t net_gen;              /**< Generation of the latest network request. */
    pwr_touch_net_t net;           /**< Latest network status. */
    pwr_touch_rec_kind_t rec_kind; /**< Pending record operation. */
    uint32_t rec_gen;              /**< Generation of the pending record operation. */
    pwr_touch_peer_t rec_peer;     /**< Peer of a pending write. */
    bool rec_inflight;             /**< The adapter executes the operation. */
    int64_t rec_retry_us;          /**< Time of the next attempt after a failure. */
    bool transport_error;          /**< The latest install failed. */
    bool saved;                    /**< A peer record is known to be durable (loaded or committed). */
    uint8_t bed_limit_raw;         /**< Last cmd-3 bed value: degrees C x 2 plus the switch in bit 0. RAM only; echoed in byte 48; 0 after boot. */
    uint8_t nozzle_limit_raw;      /**< Last cmd-3 nozzle value: degrees C x 2 plus the switch in bit 0. RAM only; echoed in byte 49; 0 after boot. */
    bool bed_limit_seen;           /**< Cmd 3 for the bed arrived since boot. RAM only; shown as power.touch_limits.bed. */
    bool nozzle_limit_seen;        /**< Cmd 3 for the nozzle arrived since boot. RAM only; shown as power.touch_limits.nozzle. */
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
/** Writes an AA frame and returns its length, or 0 when capacity or n does not fit. */
size_t pwr_touch_encode_frame(uint8_t cmd, const uint8_t *body, size_t n, uint8_t *out, size_t capacity);
/** Validates a 103-byte credential record (both strings terminated) and copies the strings. */
bool pwr_touch_decode_credentials(const uint8_t *rec, size_t n, pwr_touch_credentials_t *out);
/**
 * Writes the complete cmd-1 AA status frame (67 bytes) and returns its length, or 0 when capacity is short.
 * bed_raw and nozzle_raw are the RAM-only cmd-3 values (degrees C x 2 plus the switch in bit 0); bytes 48 and 49 echo them unchanged.
 * Byte 42 is the countdown state (1 running, 3 paused, 0 idle), bytes 52..55 the duration, and bytes 56..59 the time left
 * (the duration while idle).
 */
size_t pwr_touch_encode_status(const pwr_snapshot_t *power, const pwr_settings_t *settings, uint8_t bed_raw,
                               uint8_t nozzle_raw, const char *station_ip, uint8_t *out, size_t capacity);
/** Writes one PWR message (envelope plus body) of the kind and returns its length, or 0 when it does not fit. */
size_t pwr_touch_encode_message(pwr_touch_tx_kind_t kind, const uint8_t dest[6], const uint8_t *body,
                                size_t body_n, uint8_t *out, size_t capacity);
/** Serializes the peer record (version 1, channel, address) into 8 bytes. */
void pwr_touch_record_encode(const pwr_touch_peer_t *peer, uint8_t out[PWR_TOUCH_RECORD_LEN]);
/** Validates and decodes the peer record: length, version, address (unicast, nonzero), and channel (1..14). */
bool pwr_touch_record_decode(const uint8_t *data, size_t n, pwr_touch_peer_t *out);
/** Returns the stable explanatory text of an error class; the empty string for none. */
const char *pwr_touch_error_text(pwr_touch_error_t error);
/** Returns the wire name of a link state. */
const char *pwr_touch_state_name(pwr_touch_state_t state);

/* ------------------------------------------------------------------------------------------
 * Link state machine
 * ---------------------------------------------------------------------------------------- */

/**
 * Initializes the logic. With a stored peer, the state is HELLO and the boot effects (install the peer, request
 * the stored channel policy) leave with the first tick or event; deadline() returns now_us until then. Without
 * one the state is DISABLED. Set the station address before the first message.
 */
void pwr_touch_logic_init(pwr_touch_logic_t *s, const pwr_touch_peer_t *stored_or_null, int64_t now_us);
/** Sets the station address that the envelope destination must equal. */
void pwr_touch_logic_set_own(pwr_touch_logic_t *s, const uint8_t addr[6]);
/**
 * Handles one event. out is cleared first. A rejected message changes nothing and fills only out->diag.
 * An HTTP frame or contact records the presence time and re-evaluates the pause, then returns: no boot effect and
 * no link timer runs, and nothing is sent.
 */
void pwr_touch_logic_event(pwr_touch_logic_t *s, const pwr_touch_input_t *event, int64_t now_us,
                           pwr_touch_effects_t *out);
/** Runs every due timer once, including the HTTP presence expiry. out is cleared first. */
void pwr_touch_logic_tick(pwr_touch_logic_t *s, int64_t now_us, pwr_touch_effects_t *out);
/** Returns the earliest due time, or INT64_MAX when no timer runs. Includes the HTTP presence expiry. */
int64_t pwr_touch_logic_deadline(const pwr_touch_logic_t *s);
/** Copies the state for publication, including reachability and the HTTP contact age. */
void pwr_touch_logic_snapshot(const pwr_touch_logic_t *s, int64_t now_us, pwr_touch_snapshot_t *out);

/**
 * Returns true when a decoded action waited 400 ms or longer since the callback arrival. Every Touch mutation, the
 * credential save included, applies this rule at admission and is dropped when it holds.
 */
bool pwr_touch_action_expired(const pwr_touch_action_t *action, int64_t now_us);
