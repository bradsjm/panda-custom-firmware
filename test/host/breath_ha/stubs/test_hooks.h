/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Test controls that the boundary stubs export to the Breath Home Assistant test. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "pd.h"

/** Clears the discovery migration flag and the publish failure control. */
void test_reset_migration(void);
/** Marks the discovery migration flag as set. */
void test_set_ha_migrated(bool migrated);
/** Makes the publish at the given index fail once. */
void test_fail_publish_at(int index);
/** Clears the captured publishes and the change record. */
void test_reset(void);
/** Sets the applied snapshot. */
void test_set_snapshot(const breath_snapshot_t *snapshot);
/** Sets the shared printer snapshot. */
void test_set_printer(const pd_printer_snapshot_t *printer);
/** Sets the sharing status. */
void test_set_relay(const pd_relay_status_t *relay);
/** Returns the number of captured publishes. */
size_t test_publish_count(void);
/** Returns one captured topic. */
const char *test_publish_topic(size_t index);
/** Returns one captured payload. */
const char *test_publish_payload(size_t index);
/** Returns one captured QoS. */
int test_publish_qos(size_t index);
/** Returns one captured retain flag. */
int test_publish_retain(size_t index);
/** Returns the number of deferred flushes. */
unsigned test_defer_flush_count(void);
/** Returns true when a change was received, and copies it and its persist flag. */
bool test_last_change(breath_change_t *out, bool *persist);
/** Sets the result of the next breath_control_change call. */
void test_set_change_result(breath_result_t result);
