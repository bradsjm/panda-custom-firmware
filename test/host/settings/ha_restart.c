/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Core settings test adapter. A failed HA restart save must leave the delayed save pending.
 * Clearing it before the write loses the retry. The power HA suite replaces the settings store,
 * so only this suite can run the real restart and debounce handlers against a failing NVS.
 */
#include "pd_ha.c"

/* Single-threaded FreeRTOS and logging boundaries for the HA translation unit. */
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return (SemaphoreHandle_t)1; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t handle, TickType_t wait) { (void)handle; (void)wait; return pdTRUE; }
BaseType_t xSemaphoreGive(SemaphoreHandle_t handle) { (void)handle; return pdTRUE; }
void host_log(const char *tag, const char *fmt, ...) { (void)tag; (void)fmt; }

/** Delivers a restart press after a settings change, without starting the broker task. */
bool host_restart_press(void)
{
    ha_msg_t press = {.payload = "PRESS"};

    s_lock = xSemaphoreCreateMutex();
    pd_ha_defer_flush();
    return ha_cmd_restart(&press);
}

/** Runs the publisher's delayed save after its deadline. */
void host_flush_due(void)
{
    ha_flush_if_due();
}
