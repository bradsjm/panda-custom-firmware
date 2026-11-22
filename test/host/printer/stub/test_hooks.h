/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Hooks that the host stubs of pd_printer.c give to the printer test. */
#pragma once
#include <stdint.h>
#include "pd.h"

/** Copies the settings that pd_settings_get returns. */
void test_settings_set(const pd_settings_t *s);
/** Runs n iterations of the printer housekeeping task, then returns. */
void test_printer_ticks(int n);
/** Returns the number of event log lines written so far. */
int test_log_count(void);
/** Returns the enabled flag that the last pd_bambu_apply() call passed. */
bool test_bambu_enabled(void);
/** Returns the flag that the last pd_ddp_apply() call passed. */
bool test_ddp_on(void);
