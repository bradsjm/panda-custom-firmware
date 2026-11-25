/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure record of the Home Assistant broker work that is still owed in one connection, buildable without ESP-IDF.
 * Owner: the HA publisher (pd_ha.c), which keeps one record under its lock.
 * Contract: an item stays owed until a pass that ran it reports success in the same connection. A requested item runs
 * at the next pass. A failed item waits for its own retry time; requests and failures of other items do not move it.
 * A connect or a disconnect starts a new generation, and a pass of an older generation changes nothing.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/** Owed item: the retained "online" availability of the device. */
#define PD_HA_OWED_AVAILABILITY (1u << 0)
/** Owed item: the retained discovery document, or its empty removal when discovery is off. */
#define PD_HA_OWED_DISCOVERY (1u << 1)
/** Owed item: the subscriptions to the command topics and to homeassistant/status. */
#define PD_HA_OWED_SUBSCRIPTIONS (1u << 2)
/** Every owed item. A broker connection owes all of them. */
#define PD_HA_OWED_ALL (PD_HA_OWED_AVAILABILITY | PD_HA_OWED_DISCOVERY | PD_HA_OWED_SUBSCRIPTIONS)
/** Number of owed items, one bit each in PD_HA_OWED_ALL. */
#define PD_HA_OWED_COUNT 3

/** Owed work of the current broker connection. */
typedef struct {
    uint32_t owed;       /**< PD_HA_OWED_* items requested in this connection that run at the next pass. */
    uint32_t waiting;    /**< PD_HA_OWED_* items that failed and run when their retry time comes. */
    uint32_t generation; /**< Connection generation; a connect and a disconnect each advance it. */
    int64_t retry_at_us[PD_HA_OWED_COUNT]; /**< Time from which each waiting item runs, in microseconds, by bit index. */
} pd_ha_owed_t;

/** Starts a new connection: every item is owed and runs at once. */
void pd_ha_owed_connect(pd_ha_owed_t *state);

/** Ends the connection: nothing is owed, and a pass that still runs is discarded. */
void pd_ha_owed_disconnect(pd_ha_owed_t *state);

/** Requests the items in mask again. They run at the next pass, also when they were waiting for a retry. */
void pd_ha_owed_request(pd_ha_owed_t *state, uint32_t mask);

/**
 * Takes the items to run now and stores the generation of the pass in *generation. The caller calls it only while the
 * broker is connected. Returns the requested items, plus each waiting item whose retry time has come, or 0 when
 * there are none. The taken items are no longer owed, so a request that arrives during the pass owes its item again.
 */
uint32_t pd_ha_owed_take(pd_ha_owed_t *state, int64_t now_us, uint32_t *generation);

/**
 * Reports the end of a pass. Each failed item waits until now_us + delay_us. Returns false and changes nothing when the
 * generation is no longer current.
 */
bool pd_ha_owed_done(pd_ha_owed_t *state, uint32_t generation, uint32_t failed, int64_t now_us, int64_t delay_us);
