/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure boot-loop guard state machine and boot-history helper.
 * Owner: core. Contract: pd_bootguard.h. No ESP-IDF includes, so host tests build this file.
 */
#include <stdio.h>
#include <string.h>

#include "pd_bootguard.h"

bool pd_reset_is_crash(pd_reset_t r)
{
    return r == PD_RST_PANIC || r == PD_RST_INT_WDT || r == PD_RST_TASK_WDT || r == PD_RST_OTHER_WDT ||
           r == PD_RST_HANG;
}

const char *pd_reset_name(pd_reset_t r)
{
    switch (r) {
    case PD_RST_POWER_ON:
        return "power on";
    case PD_RST_PANIC:
        return "panic";
    case PD_RST_INT_WDT:
        return "interrupt watchdog";
    case PD_RST_TASK_WDT:
        return "task watchdog";
    case PD_RST_OTHER_WDT:
        return "watchdog";
    case PD_RST_BROWNOUT:
        return "brownout";
    case PD_RST_SWITCHED:
        return "switched";
    case PD_RST_HANG:
        return "hang";
    case PD_RST_NORMAL:
    default:
        return "restart";
    }
}

/** Appends one crash or hang kind to the recent list of g and drops the oldest kind when full. */
static void recent_push(pd_guard_t *g, pd_reset_t r)
{
    if (g->recent_n >= PD_GUARD_MAX_FAILS) {
        memmove(g->recent, g->recent + 1, PD_GUARD_MAX_FAILS - 1);
        g->recent_n = PD_GUARD_MAX_FAILS - 1;
    }
    g->recent[g->recent_n++] = (uint8_t)r;
}

pd_guard_action_t pd_guard_step(pd_guard_t *g, pd_reset_t r, bool *record)
{
    if (record != NULL) {
        *record = r != PD_RST_POWER_ON && r != PD_RST_NORMAL &&
                  !(g->magic == PD_GUARD_MAGIC && g->fell_back != 0);
    }
    if (g->magic != PD_GUARD_MAGIC || r == PD_RST_POWER_ON) {
        memset(g, 0, sizeof(*g));
        g->magic = PD_GUARD_MAGIC;
        return PD_GUARD_RUN;
    }
    if (!pd_reset_is_crash(r)) {
        /* Software restart, brownout, external reset, or deep-sleep wake leaves safe mode. */
        g->fails = 0;
        g->safe = 0;
        g->recent_n = 0;
        return PD_GUARD_RUN;
    }
    g->fails++;
    recent_push(g, r);
    if (g->fails < PD_GUARD_MAX_FAILS) {
        return g->safe != 0 ? PD_GUARD_SAFE : PD_GUARD_RUN;
    }
    g->fails = 0;
    if (g->safe == 0) {
        g->safe = 1;
        return PD_GUARD_SAFE;
    }
    if (g->fell_back == 0) {
        g->fell_back = 1;
        return PD_GUARD_SWITCH;
    }
    return PD_GUARD_SAFE;
}

void pd_guard_healthy(pd_guard_t *g)
{
    g->fails = 0;
    g->fell_back = 0;
}

size_t pd_guard_reason(const pd_guard_t *g, char *buf, size_t cap)
{
    int n; /* Result of the last snprintf call. */
    size_t len = 0; /* Text length written so far. */
    size_t i; /* Loop index over the recent kinds. */

    if (cap == 0) {
        return 0;
    }
    n = snprintf(buf, cap, "repeated crashes");
    len = (n < 0) ? 0 : ((size_t)n < cap ? (size_t)n : cap - 1);
    for (i = 0; i < g->recent_n && i < PD_GUARD_MAX_FAILS; i++) {
        n = snprintf(buf + len, cap - len, "%s%s", i == 0 ? ": " : ", ", pd_reset_name((pd_reset_t)g->recent[i]));
        if (n < 0) {
            break;
        }
        len = ((size_t)n < cap - len) ? len + (size_t)n : cap - 1;
    }
    return len;
}

size_t pd_boot_push(pd_boot_entry_t *list, size_t count, size_t max, const pd_boot_entry_t *e)
{
    if (max == 0) {
        return 0;
    }
    if (count > max) {
        count = max;
    }
    if (count < max) {
        list[count] = *e;
        return count + 1;
    }
    /* Full list: drop the oldest entry and append the new one. */
    memmove(list, list + 1, (max - 1) * sizeof(*list));
    list[max - 1] = *e;
    return max;
}
