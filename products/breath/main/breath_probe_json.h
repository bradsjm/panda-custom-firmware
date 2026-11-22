/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure bounded JSON renderer of the GET /api/probe document. It writes the schema of contract section 7.1 into a
 * fixed caller buffer and reports overflow as a failure, so the HTTP layer never sends partial JSON. Credential
 * records are length-only by construction: the renderer prints hex only for the four allowlisted 4-byte keys.
 * Standard C only.
 * Owner: Breath product. Contract: contract.md sections 7.1 and 8.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "breath_types.h"

/**
 * Renders one report into buffer. Returns true and sets *written to the document length, excluding the
 * terminating zero. Returns false with *written zero when the document does not fit; the buffer then holds no
 * usable document. The caller sends the document only after a successful call.
 */
bool breath_probe_render(const breath_probe_snapshot_t *snapshot, char *buffer, size_t capacity, size_t *written);
