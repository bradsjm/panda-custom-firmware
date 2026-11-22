/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Internal header of the printer-data sharing module (pd_printer.c, pd_relay.c).
 *
 * Part 1 is pure C: it needs only pd.h types, so host tests can compile it.
 * Part 2 lists the glue functions that the printer files use to talk to each other.
 * Other modules must not include this file. Use pd.h.
 *
 * One Panda device per printer (the relay) holds the Bambu MQTT session and broadcasts the
 * snapshot over UDP. Devices with the same bound serial apply the snapshot and do not connect.
 * Every packet names the printer serial, so several printers work side by side.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "pd.h"

/* ------------------------------------------------------------------------------------------
 * Part 1: wire format and role logic (pd_relay_logic.c)
 * ---------------------------------------------------------------------------------------- */

/** UDP port for send and receive. */
#define PD_RELAY_PORT 47474
/** Wire format version. A packet with a different major is dropped. */
#define PD_RELAY_PROTO_MAJOR 1
/**
 * Rank of this build. Both printer families emit the heater metadata field 20 when they hold the direct connection,
 * so both report PD_RELAY_MATERIAL_MIN_REV (contract 5.3, amendment R1). A revision-3 receiver skips the unknown
 * field; a heater that follows a revision-3 sender stays filter-only because it has no material data.
 */
#define PD_RELAY_PROTO_REV PD_RELAY_MATERIAL_MIN_REV
/** First protocol revision that may carry the heater metadata field. */
#define PD_RELAY_MATERIAL_MIN_REV 4
/** Length of the resolved material string in the heater metadata field, including the terminating zero. */
#define PD_RELAY_MATERIAL_LEN 24
/** Header length in bytes. The body follows it: the SNAPSHOT fields, the RSSI and ELECT fields for a CLAIM, or only RSSI for REQUEST_FULL. */
#define PD_RELAY_HDR_LEN 37
/** Id of the RSSI field: the sender's current smoothed station RSSI as an int8 in dBm. It is in every packet type. */
#define PD_RELAY_TLV_RSSI 18
/**
 * Id of the ELECT field of a CLAIM, 2 bytes: a flags byte (bit 0 = incumbent, the sender holds or is
 * opening the printer connection; the other bits are 0 when sent and ignored when received), then the
 * frozen election RSSI as an int8 in dBm (PD_RELAY_RSSI_UNKNOWN when unknown).
 */
#define PD_RELAY_TLV_ELECT 19
/**
 * Id of the optional heater metadata field of a SNAPSHOT, 14 bytes before its string payload: a flags byte
 * (bit 0 chamber temperature present, bit 1 active tray present, bit 2 material present, bit 3 external spool),
 * the tray kind byte, the AMS unit and slot as int8 each (-1 for none), the chamber temperature as int16
 * deci-degrees (BREATH_DECI_INVALID when absent), the phase, bed, tray, and material ages as uint16 seconds, then
 * the resolved material string. A revision-4 sender emits it when it holds the direct printer connection; an older
 * receiver skips it. Absent metadata decodes as unknown and never as a heat-capable class.
 */
#define PD_RELAY_TLV_MATERIAL 20
/** Bit of the heater metadata flags byte that marks a present chamber temperature. */
#define PD_RELAY_MAT_CHAMBER 0x01
/** Bit of the heater metadata flags byte that marks a present active tray. */
#define PD_RELAY_MAT_TRAY 0x02
/** Bit of the heater metadata flags byte that marks a present resolved material. */
#define PD_RELAY_MAT_MATERIAL 0x04
/** Bit of the heater metadata flags byte that marks the external spool. */
#define PD_RELAY_MAT_EXTERNAL 0x08
/** Bit of the ELECT flags byte that marks an incumbent. */
#define PD_RELAY_ELECT_INCUMBENT 0x01
/** RSSI value that means unknown. It ranks below every real value. */
#define PD_RELAY_RSSI_UNKNOWN (-128)
/** A challenger needs at least this many dB more than the working relay to take the connection over. */
#define PD_RELAY_RSSI_MARGIN_DB 6
/** A follower claims only after it kept the RSSI margin for this long without a break. */
#define PD_RELAY_RSSI_HOLD_US 60000000LL
/** A relay can be taken over by signal only after it was direct for this long. */
#define PD_RELAY_MIN_LEAD_US 600000000LL
/** A signal takeover needs the relay RSSI strictly below this value, in dBm. */
#define PD_RELAY_WEAK_DBM (-75)
/** First deadline for a DIRECT device whose link stays unhealthy without a break. It doubles with each failure. */
#define PD_RELAY_UNHEALTHY_US 120000000LL
/** Upper limit of the doubled unhealthy deadline. */
#define PD_RELAY_UNHEALTHY_MAX_US 3600000000LL
/** After a health withdrawal, the device does not claim for this long. */
#define PD_RELAY_HOLDOFF_US 20000000LL
/** Largest packet this module sends or receives, in bytes. */
#define PD_RELAY_MAX_PKT 256
/** Listen time after becoming active, before the device decides its role. */
#define PD_RELAY_LISTEN_US 3000000LL
/** Random extra listen time, from 0 to this value. */
#define PD_RELAY_JITTER_MAX_US 2000000
/** A peer counts as present for this long after its last CLAIM or SNAPSHOT. */
#define PD_RELAY_PEER_US 10000000LL
/** A claimant connects only after this long without any SNAPSHOT. */
#define PD_RELAY_QUIET_US 5000000LL
/** A claimant claims at least this long before it connects. */
#define PD_RELAY_CLAIM_HOLD_US 2000000LL
/** Period of a repeated CLAIM. */
#define PD_RELAY_CLAIM_PERIOD_US 1000000LL
/** Shortest gap between two SNAPSHOTs sent because the data changed. */
#define PD_RELAY_SNAP_MIN_US 500000LL
/** Period of the SNAPSHOT heartbeat. */
#define PD_RELAY_SNAP_PERIOD_US 2000000LL

/** Packet type. */
typedef enum {
    PD_RELAY_T_CLAIM = 1,       /**< A device announces that it wants the printer connection. */
    PD_RELAY_T_SNAPSHOT = 2,    /**< The relay sends the printer snapshot. */
    PD_RELAY_T_REQUEST_FULL = 3 /**< A follower asks the relay for a fresh full report. */
} pd_relay_type_t;

/** Rank of a device: protocol revision, then signal, then MAC. */
typedef struct {
    uint8_t rev;    /**< PD_RELAY_PROTO_REV of the sender. A higher revision wins. */
    int8_t rssi;    /**< Smoothed station RSSI in dBm, PD_RELAY_RSSI_UNKNOWN when unknown. In a header it is the current RSSI; the candidate order reads it as the frozen election RSSI. A higher value wins at an equal revision. */
    uint8_t mac[6]; /**< Station MAC. The lower MAC wins at an equal revision and RSSI. */
} pd_relay_rank_t;

/** Heater metadata of a revision-4 SNAPSHOT (field 20). Every absent member stays zero. */
typedef struct {
    bool chamber_valid;   /**< chamber_c holds the printer-reported value. */
    int16_t chamber_dc;   /**< Chamber temperature in 0.1 C. */
    bool tray_valid;      /**< tray_kind, tray_ams, and tray_slot hold a value. */
    pd_tray_kind_t tray_kind; /**< Active spool kind. */
    int8_t tray_ams;      /**< AMS unit id, -1 for none. */
    int8_t tray_slot;     /**< Tray id inside the unit, -1 for none. */
    bool external_spool;  /**< The external spool is active. */
    bool material_valid;  /**< material holds a resolved string. */
    char material[PD_RELAY_MATERIAL_LEN]; /**< Resolved active material, empty when unknown. */
    uint16_t phase_age_s;    /**< Age of the phase field in seconds. */
    uint16_t bed_age_s;      /**< Age of the bed field in seconds. */
    uint16_t tray_age_s;     /**< Age of the active tray field in seconds. */
    uint16_t material_age_s; /**< Age of the material field in seconds. */
} pd_relay_material_t;

/** Election metadata of a CLAIM (field 19). */
typedef struct {
    bool incumbent; /**< The sender holds or is opening the printer connection. */
    int8_t rssi;    /**< Frozen election RSSI in dBm, PD_RELAY_RSSI_UNKNOWN when unknown. */
} pd_relay_elect_t;

/** Decoded packet header. */
typedef struct {
    pd_relay_type_t type;        /**< Packet type. */
    pd_relay_rank_t from;        /**< Rank of the sender, with the current RSSI from field 18 of the body. */
    pd_relay_elect_t elect;      /**< Election metadata: from field 19 of a CLAIM, incumbent for a SNAPSHOT, and the field 18 value as election RSSI for a revision 1 or 2 CLAIM. */
    char serial[PD_LEN_SERIAL];  /**< Bound printer serial of the sender. */
} pd_relay_hdr_t;

/** What the relay task has to send now. */
typedef enum {
    PD_RELAY_SEND_NONE = 0, /**< Nothing to send. */
    PD_RELAY_SEND_CLAIM,    /**< Send a CLAIM. */
    PD_RELAY_SEND_SNAPSHOT  /**< Send a SNAPSHOT. */
} pd_relay_send_t;

/** Result of one heard packet. */
typedef enum {
    PD_RELAY_HEARD_IGNORED = 0, /**< Not for this device, or not useful now. */
    PD_RELAY_HEARD_RECORDED,    /**< Recorded the peer, nothing to apply. */
    PD_RELAY_HEARD_APPLY,       /**< Apply the decoded snapshot. */
    PD_RELAY_HEARD_REQUEST      /**< Answer with a fresh full report. */
} pd_relay_heard_t;

/** One peer record of the election: the best fresh sender of one kind of packet. */
typedef struct {
    bool valid;              /**< A sender was recorded. */
    pd_relay_rank_t rank;    /**< Revision and MAC of the sender. The RSSI is its election RSSI for a candidate and has no meaning for an incumbent. */
    int8_t rssi;             /**< Current smoothed RSSI of the sender from field 18 of its last packet. */
    uint32_t ip;             /**< IPv4 address of the sender, network byte order. */
    int64_t us;              /**< Time of the last packet from the sender. */
    bool working;            /**< Incumbent record only: the last packet was a SNAPSHOT (working), not a CLAIM (connecting). */
} pd_relay_peer_t;

/** Role-logic state. Owned by the relay task. */
typedef struct {
    pd_relay_rank_t self;         /**< Own rank. */
    char serial[PD_LEN_SERIAL];   /**< Bound serial. */
    bool active;                  /**< Bound, station up, and the relay socket open. */
    bool auth_lock;               /**< Own access code was rejected; never claim. */
    pd_relay_role_t role;         /**< Current role. */
    int64_t role_since_us;        /**< Time of the last role change. In DIRECT it is the start of the lead time. */
    int64_t listen_until_us;      /**< End of the listen time. */
    bool elect_valid;             /**< The election RSSI is frozen. Cleared on OFF and on a serial change. */
    int8_t elect_rssi;            /**< Frozen election RSSI in dBm. Set when LISTEN ends; refreshed only on a signal takeover start, a signal yield, and a health withdrawal. */
    pd_relay_peer_t cand;         /**< Best fresh sender of a non-incumbent CLAIM, by the candidate order. */
    pd_relay_peer_t inc;          /**< Best fresh sender of a SNAPSHOT or incumbent CLAIM, by the incumbent order. */
    bool yield_pending;           /**< In DIRECT, an incumbent packet that beats this device by the incumbent order was heard. */
    int64_t unhealthy_since_us;   /**< Start of the unbroken unhealthy DIRECT time, 0 when the link is healthy or the role is not DIRECT. */
    uint8_t fail_count;           /**< Health withdrawals since the last LIVE link. Saturates. Kept across OFF. */
    int64_t holdoff_until_us;     /**< No claim before this time, after a health withdrawal. */
    int64_t heard_snap_us;        /**< Last SNAPSHOT from any other device, 0 when none. Used for the quiet rule. */
    bool snap_valid;              /**< A sender's snapshot is being applied. */
    pd_relay_rank_t snap_from;    /**< Rank of the sender whose snapshot this device applies. */
    uint32_t snap_ip;             /**< IPv4 address of that sender, network byte order. */
    int64_t snap_us;              /**< Time of its last SNAPSHOT. */
    uint32_t snap_job_gen;        /**< Its job counter in that SNAPSHOT. */
    bool lead_valid;              /**< A relay was tracked for its lead time. */
    uint8_t lead_mac[6];          /**< MAC of the tracked relay. */
    int64_t lead_since_us;        /**< Time of the first SNAPSHOT of the tracked relay. */
    int64_t lead_last_us;         /**< Time of the latest applied SNAPSHOT of the tracked relay. */
    int64_t hold_since_us;        /**< Start of the unbroken RSSI margin over the relay, 0 when the margin does not hold. */
    int64_t claim_sent_us;        /**< Time of the last CLAIM, 0 means send now. */
    int64_t snap_sent_us;         /**< Time of the last SNAPSHOT, 0 means send now. */
} pd_relay_logic_t;

/**
 * Encodes one packet. Writes the header and the body: the SNAPSHOT fields for a SNAPSHOT with a
 * snapshot, and always the RSSI field from self->rssi (just before AGE_S in a SNAPSHOT). A CLAIM
 * requires a non-NULL elect (from pd_rl_claim_elect) and has the ELECT field after the RSSI field.
 * SNAPSHOT and REQUEST_FULL ignore elect, so the caller passes NULL for them. Returns the length,
 * or 0 when cap is too small or a CLAIM has a NULL elect.
 */
size_t pd_relay_encode(uint8_t *buf, size_t cap, pd_relay_type_t type, const char *serial,
                       const pd_relay_rank_t *self, const pd_printer_snapshot_t *snap,
                       const pd_relay_elect_t *elect, int64_t now_us);
/**
 * Decodes a packet header and reads the RSSI field from the body of any type. A missing or
 * malformed RSSI field gives PD_RELAY_RSSI_UNKNOWN. A SNAPSHOT decodes as incumbent. A CLAIM of
 * revision 3 or later needs exactly one ELECT field of 2 bytes; without it the packet is rejected.
 * A CLAIM of revision 1 or 2 decodes as non-incumbent with its RSSI field as election RSSI.
 * Returns false for a short packet, wrong magic, another major version, an unknown type, a serial
 * field that is empty or has no terminating zero, or a revision 3 CLAIM with a bad ELECT field.
 */
bool pd_relay_decode_hdr(const uint8_t *buf, size_t len, pd_relay_hdr_t *out);
/**
 * Decodes the SNAPSHOT body into a snapshot that starts as "nothing known" and takes *peer_job_gen
 * from the JOB_GEN field. Returns false when a TLV, a length, or a LINK or PHASE value is invalid.
 * An RSSI field that is not one byte long is invalid here, but it never rejects a CLAIM.
 */
bool pd_relay_decode_snapshot(const uint8_t *buf, size_t len, int64_t now_us, pd_printer_snapshot_t *out,
                              uint32_t *peer_job_gen);
/**
 * Candidate order C. Compares two ranks whose rssi is the frozen election RSSI. Returns a positive
 * value when a is better: higher revision, then higher RSSI (unknown ranks lowest), then lower MAC.
 */
int pd_relay_rank_cmp(const pd_relay_rank_t *a, const pd_relay_rank_t *b);
/**
 * Incumbent order I. Returns a positive value when a is better: higher revision, then lower MAC.
 * The RSSI never takes part.
 */
int pd_relay_incumbent_cmp(const pd_relay_rank_t *a, const pd_relay_rank_t *b);

/** Fills the state: zeroed, own rank with unknown RSSI, role OFF. */
void pd_rl_init(pd_relay_logic_t *rl, const uint8_t mac[6], uint8_t rev);
/**
 * Applies the settings, the station state, and the socket state. Called every loop, so it is
 * idempotent. A new serial or a lost station or socket restarts the role decision and clears the
 * frozen election RSSI; a lost station or socket keeps the failure count and the hold-off. Retry
 * clears the auth lock, the failure count, and the hold-off; a new serial clears them too.
 */
void pd_rl_config(pd_relay_logic_t *rl, bool active, const char *serial, bool clear_lock, int64_t now_us,
                  uint32_t jitter_us);
/**
 * Sets the own smoothed RSSI in dBm (PD_RELAY_RSSI_UNKNOWN when unknown) and advances the hold timer
 * of the signal takeover over the relay. Called once per loop.
 */
void pd_rl_set_rssi(pd_relay_logic_t *rl, int8_t dbm, int64_t now_us);
/**
 * Takes one decoded packet and updates the state. A CLAIM without the incumbent flag goes to the
 * candidate record; a SNAPSHOT or an incumbent CLAIM goes to the incumbent record. In DIRECT, an
 * incumbent packet that beats this device by the incumbent order sets a pending yield first.
 * Sets *new_job when an applied snapshot reports a new job from the same sender. Packets for
 * another serial are ignored.
 */
pd_relay_heard_t pd_rl_heard(pd_relay_logic_t *rl, const pd_relay_hdr_t *h, uint32_t ip, uint32_t peer_job_gen,
                             int64_t now_us, bool *new_job);
/**
 * Runs the role rules and decides what to send now. A device claims against a fresh incumbent only
 * by a signal takeover: the working relay is below PD_RELAY_WEAK_DBM, this device is
 * PD_RELAY_RSSI_MARGIN_DB better for PD_RELAY_RSSI_HOLD_US, and the relay led for PD_RELAY_MIN_LEAD_US.
 * A DIRECT device yields to a better incumbent by order I, to a qualified signal challenger, or
 * after a link that stays unhealthy (CONNECTING, STALE, OFFLINE, OFF) for the doubling deadline.
 * own_link is the link of the direct Bambu connection, which only matters in DIRECT.
 * snap_changed says the snapshot changed since the last send.
 */
pd_relay_send_t pd_rl_tick(pd_relay_logic_t *rl, int64_t now_us, pd_link_t own_link, bool snap_changed);
/** Fills the ELECT field for the CLAIM that pd_rl_tick asked for: incumbent in DIRECT, and the frozen election RSSI. */
void pd_rl_claim_elect(const pd_relay_logic_t *rl, pd_relay_elect_t *out);
/** Returns true when a snapshot from another device arrived within PD_RELAY_PEER_US. */
bool pd_rl_peer_alive(const pd_relay_logic_t *rl, int64_t now_us);

/* ------------------------------------------------------------------------------------------
 * Part 2: relay task (pd_relay.c, target only)
 * ---------------------------------------------------------------------------------------- */

/** Creates the relay task. Call once at boot. */
esp_err_t pd_relay_start(void);
/** Hands the current binding to the relay task. Non-blocking. retry clears the auth lock. */
void pd_relay_apply(bool bound, const char *serial, bool retry);
/** Broadcasts a REQUEST_FULL. Returns ESP_ERR_INVALID_STATE unless the role is LISTEN, CLAIM, or FOLLOW. */
esp_err_t pd_relay_request_full(void);
