/**
 * Pure boot-loop guard state machine and boot-history helper.
 * Owner: core. Contract: pd_bootguard.h. No ESP-IDF includes, so host tests build this file.
 */
#include <string.h>

#include "pd_bootguard.h"

bool pd_reset_is_crash(pd_reset_t r)
{
    return r == PD_RST_PANIC || r == PD_RST_INT_WDT || r == PD_RST_TASK_WDT || r == PD_RST_OTHER_WDT;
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
    case PD_RST_NORMAL:
    default:
        return "restart";
    }
}

pd_guard_action_t pd_guard_step(pd_guard_t *g, pd_reset_t r)
{
    if (g->magic != PD_GUARD_MAGIC || r == PD_RST_POWER_ON) {
        g->fails = 0;
        g->fell_back = 0;
        g->magic = PD_GUARD_MAGIC;
        return PD_GUARD_RUN;
    }
    if (pd_reset_is_crash(r)) {
        g->fails++;
        if (g->fails >= PD_GUARD_MAX_FAILS && g->fell_back == 0) {
            g->fails = 0;
            g->fell_back = 1;
            return PD_GUARD_SWITCH;
        }
        return PD_GUARD_RUN;
    }
    /* Software restart, brownout, external reset, or deep-sleep wake. */
    g->fails = 0;
    return PD_GUARD_RUN;
}

void pd_guard_healthy(pd_guard_t *g)
{
    g->fails = 0;
    g->fell_back = 0;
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
