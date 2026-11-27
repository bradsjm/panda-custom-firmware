/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Test hooks that the boundary stubs export to the document test. */
#pragma once

#include "pd.h"

/** Replaces the settings that pd_settings_get returns. */
void test_settings_set(const pd_settings_t *s);
/** Runs the captured printer task for n housekeeping ticks. */
void test_printer_ticks(int n);
/** Returns the payload of the last pd_ha_publish call. */
const char *test_last_publish(void);
/** Returns the number of pd_ha_publish calls. */
unsigned test_publish_count(void);
/** Returns true when the last pd_settings_update() call ran its mutator. */
bool test_update_ran(void);
/** Returns true when the mutator of the last pd_settings_update() call accepted its candidate. */
bool test_update_accepted(void);
