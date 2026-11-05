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
/** Rank of this build. Increase it when a TLV field or the relay behavior is added. */
#define PD_RELAY_PROTO_REV 2
/** Header length in bytes. The body follows it: the SNAPSHOT fields, or only RSSI for the other types. */
#define PD_RELAY_HDR_LEN 37
/** Id of the RSSI field: the sender's smoothed station RSSI as an int8 in dBm. */
#define PD_RELAY_TLV_RSSI 18
/** RSSI value that means unknown. It ranks below every real value. */
#define PD_RELAY_RSSI_UNKNOWN (-128)
/** A challenger needs at least this many dB more than the working relay to take the connection over. */
#define PD_RELAY_RSSI_MARGIN_DB 6
/** A follower claims only after it kept the RSSI margin for this long without a break. */
#define PD_RELAY_RSSI_HOLD_US 60000000LL
/** A relay can be taken over by signal only after it was direct for this long. */
#define PD_RELAY_MIN_LEAD_US 600000000LL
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
    int8_t rssi;    /**< Smoothed station RSSI in dBm, PD_RELAY_RSSI_UNKNOWN when unknown. A higher value wins at an equal revision. */
    uint8_t mac[6]; /**< Station MAC. The lower MAC wins at an equal revision and RSSI. */
} pd_relay_rank_t;

/** Decoded packet header. */
typedef struct {
    pd_relay_type_t type;        /**< Packet type. */
    pd_relay_rank_t from;        /**< Rank of the sender, with the RSSI from field 18 of the body. */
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

/** Role-logic state. Owned by the relay task. */
typedef struct {
    pd_relay_rank_t self;         /**< Own rank. */
    char serial[PD_LEN_SERIAL];   /**< Bound serial. */
    bool active;                  /**< Bound and station up. */
    bool auth_lock;               /**< Own access code was rejected; never claim. */
    pd_relay_role_t role;         /**< Current role. */
    int64_t role_since_us;        /**< Time of the last role change. In DIRECT it is the start of the lead time. */
    int64_t listen_until_us;      /**< End of the listen time. */
    bool best_valid;              /**< A peer was heard. */
    pd_relay_rank_t best;         /**< Best-ranked peer heard by CLAIM or SNAPSHOT. */
    uint32_t best_ip;             /**< IPv4 address of that peer, network byte order. */
    int64_t best_us;              /**< Time of the last packet from that peer. */
    bool best_is_claim;           /**< The last packet from that peer was a CLAIM, so it is a challenger and not a relay. */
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
 * snapshot, and always the RSSI field from self->rssi (just before AGE_S in a SNAPSHOT).
 * Returns the length, or 0 when cap is too small.
 */
size_t pd_relay_encode(uint8_t *buf, size_t cap, pd_relay_type_t type, const char *serial,
                       const pd_relay_rank_t *self, const pd_printer_snapshot_t *snap, int64_t now_us);
/**
 * Decodes a packet header and reads the RSSI field from the body of any type. A missing or
 * malformed RSSI field gives PD_RELAY_RSSI_UNKNOWN. Returns false for a short packet, wrong magic,
 * another major version, an unknown type, or a serial field that is empty or has no terminating zero.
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
 * Compares two ranks. Returns a positive value when a is better: higher revision, then higher RSSI
 * (unknown ranks lowest), then lower MAC.
 */
int pd_relay_rank_cmp(const pd_relay_rank_t *a, const pd_relay_rank_t *b);

/** Fills the state: zeroed, own rank with unknown RSSI, role OFF. */
void pd_rl_init(pd_relay_logic_t *rl, const uint8_t mac[6], uint8_t rev);
/**
 * Applies the settings and the station state. Called every loop, so it is idempotent.
 * A new serial or a lost station restarts the role decision; retry clears the auth lock.
 */
void pd_rl_config(pd_relay_logic_t *rl, bool active, const char *serial, bool clear_lock, int64_t now_us,
                  uint32_t jitter_us);
/**
 * Sets the own smoothed RSSI in dBm (PD_RELAY_RSSI_UNKNOWN when unknown) and advances the hold timer
 * of the RSSI margin over the relay. Called once per loop.
 */
void pd_rl_set_rssi(pd_relay_logic_t *rl, int8_t dbm, int64_t now_us);
/**
 * Takes one decoded packet and updates the state. Sets *new_job when an applied snapshot reports a
 * new job from the same sender. Packets for another serial are ignored.
 */
pd_relay_heard_t pd_rl_heard(pd_relay_logic_t *rl, const pd_relay_hdr_t *h, uint32_t ip, uint32_t peer_job_gen,
                             int64_t now_us, bool *new_job);
/**
 * Runs the role rules and decides what to send now. A working relay (DIRECT with link LIVE, STALE,
 * or OFFLINE) is taken over only by a challenger that passes the revision, RSSI margin, and lead rules.
 * own_link is the link of the direct Bambu connection, which only matters in DIRECT.
 * snap_changed says the snapshot changed since the last send.
 */
pd_relay_send_t pd_rl_tick(pd_relay_logic_t *rl, int64_t now_us, pd_link_t own_link, bool snap_changed);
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
