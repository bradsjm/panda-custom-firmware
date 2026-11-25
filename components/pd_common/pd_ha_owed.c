/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Owed Home Assistant broker work: the requested items, the failed items with their own retry times, and the
 * connection generation. Owner: the HA publisher (pd_ha.c). Contract: pd_ha_owed.h.
 */
#include "pd_ha_owed.h"

#include <string.h>

_Static_assert(PD_HA_OWED_ALL == (1u << PD_HA_OWED_COUNT) - 1u, "PD_HA_OWED_COUNT must match the item bits");

void pd_ha_owed_connect(pd_ha_owed_t *state)
{
    state->generation++;
    state->owed = PD_HA_OWED_ALL;
    state->waiting = 0;
    memset(state->retry_at_us, 0, sizeof(state->retry_at_us));
}

void pd_ha_owed_disconnect(pd_ha_owed_t *state)
{
    state->generation++;
    state->owed = 0;
    state->waiting = 0;
    memset(state->retry_at_us, 0, sizeof(state->retry_at_us));
}

void pd_ha_owed_request(pd_ha_owed_t *state, uint32_t mask)
{
    state->owed |= mask & PD_HA_OWED_ALL;
}

uint32_t pd_ha_owed_take(pd_ha_owed_t *state, int64_t now_us, uint32_t *generation)
{
    uint32_t taken = state->owed; /* Items that this pass runs. */

    for (unsigned i = 0; i < PD_HA_OWED_COUNT; i++) {
        if ((state->waiting & (1u << i)) != 0 && now_us >= state->retry_at_us[i]) {
            taken |= 1u << i;
        }
    }
    if (taken == 0) {
        return 0;
    }
    state->owed = 0;
    state->waiting &= ~taken; /* A requested item that was waiting runs now and waits no longer. */
    *generation = state->generation;
    return taken;
}

bool pd_ha_owed_done(pd_ha_owed_t *state, uint32_t generation, uint32_t failed, int64_t now_us, int64_t delay_us)
{
    /* A delay past the end of the clock range saturates, so the sum cannot overflow. */
    int64_t retry_at = delay_us > INT64_MAX - now_us ? INT64_MAX : now_us + delay_us;

    if (generation != state->generation) {
        return false;
    }
    for (unsigned i = 0; i < PD_HA_OWED_COUNT; i++) {
        if ((failed & (1u << i)) != 0) {
            state->waiting |= 1u << i;
            state->retry_at_us[i] = retry_at;
        }
    }
    return true;
}
