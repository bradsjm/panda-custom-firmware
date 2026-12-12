/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Test controls of the owner host build: the simulated clock, the output bus, the NVS records, the one settings store,
 * and the pump that stands for the owner task while a producer waits for its applied result. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nvs.h"
#include "pd.h"
#include "pwr_touch.h"

/** Kind of one recorded stub event. */
typedef enum {
    STUB_EV_GPIO = 1,   /**< One gpio_set_level call. */
    STUB_EV_NVS_RELAY,  /**< One relay_last record write. */
    STUB_EV_NVS_ENERGY, /**< One energy record write. */
    STUB_EV_NVS_TRIP,   /**< One protect_trip record write or erase. */
    STUB_EV_NVS_COMMIT, /**< One nvs_commit that made a staged relay_last value durable. */
    STUB_EV_SIGNAL      /**< One xEventGroupSetBits call, such as a ticket completion. */
} stub_ev_kind_t;

/** One recorded stub event, in the order the owner produced it. */
typedef struct {
    stub_ev_kind_t kind; /**< Event kind. */
    int pin;             /**< STUB_EV_GPIO: pin number. */
    int level;           /**< STUB_EV_GPIO: commanded level; STUB_EV_NVS_RELAY: stored value. */
} stub_ev_t;

/** Simulated monotonic clock. */
extern int64_t stub_now_us;
/** Runs the owner work that a real owner task would do while a producer waits. NULL = the owner does not run. */
extern void (*stub_owner_pump)(void);
/** Boot phase of the owner task, run when the start path waits for its acknowledgement. */
extern void (*stub_owner_boot)(void);

/** Simulated pin levels. */
extern int stub_pin_level[64];
/** True when reads of this pin report the opposite level (a read-back mismatch). */
extern bool stub_pin_bad_readback[64];
/** Recorded output and record events, oldest first. */
extern stub_ev_t stub_events[128];
/** Number of recorded events. */
extern int stub_event_count;

/** Injected NVS failures. */
extern bool stub_nvs_fail_relay;
/** Injected energy record failure. */
extern bool stub_nvs_fail_energy;
/** Number of relay_last write attempts, successful or not. */
extern int stub_nvs_relay_attempts;
/** Number of energy record write attempts, successful or not. */
extern int stub_nvs_energy_attempts;
/** Stored relay_last record. */
extern bool stub_nvs_relay_present;
/** Stored relay_last value. */
extern bool stub_nvs_relay_value;
/** Stored energy record. */
extern bool stub_nvs_energy_present;
/** Stored energy value in mWh. */
extern uint64_t stub_nvs_energy_mwh;
/** Stored runtime checkpoint bytes. */
extern uint8_t stub_nvs_runtime[8];
/** True when the runtime checkpoint is stored. */
extern bool stub_nvs_runtime_present;

/** Simulated station link: true when the station holds an address. */
extern bool stub_net_sta_connected;
/** Simulated station IPv4 text, read while stub_net_sta_connected is true. */
extern char stub_net_sta_ip[16];

/** True when NVS refuses to erase touch_peer. */
extern bool stub_fail_peer_erase;
/** Link state used by the simulated transport. */
extern pwr_touch_logic_t stub_link;
/** Delayed completion from the network owner. */
extern pd_net_touch_status_t stub_record_net;
/** Network application results delivered to the Touch adapter. */
extern int stub_record_results;
/** Attempts to save Wi-Fi credentials from the owner. */
extern int stub_wifi_attempts;

/** Action that the stubbed ESP-NOW adapter reports for one receive; PWR_TOUCH_ACT_NONE reports none. */
extern pwr_touch_action_t stub_touch_rx_action;
/** True when the stubbed adapter asks the owner to queue a status reply for one receive. */
extern bool stub_touch_rx_poll_status;
/** Last status source that the owner queued through the adapter. */
extern pwr_touch_status_t stub_touch_status;
/** Number of status sources the owner queued through the adapter. */
extern int stub_touch_status_count;

/** The one settings store. */
extern pd_settings_t stub_store;
/** True when a settings flash write fails (the RAM value is still accepted). */
extern bool stub_store_write_fail;
/** Number of settings saves the store accepted. */
extern int stub_store_saves;
/** Number of pd_settings_flush() calls. */
extern int stub_flush_calls;
/** Called at each pd_settings_flush(); a test sets it to see the owner state at the flush. NULL: no call. */
extern void (*stub_flush_probe)(void);
/** Number of state-document touches. */
extern int stub_state_touches;

/** Clears the clock, the pins, the event log, and the records. */
void stub_reset(void);
/** Marks the caller as the owner task (true) or as a producer task (false). */
void stub_enter_owner(bool in_owner);
/** Fills the store with the factory power defaults. */
void stub_store_defaults(void);
/** Returns the index of the first event of one kind at or after from, or -1. */
int stub_event_find(stub_ev_kind_t kind, int from);
