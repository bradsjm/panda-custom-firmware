/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host stub of lwip/priv/tcpip_priv.h: runs the call at once in the caller. */
#pragma once

#include "lwip/etharp.h"

/** Call header. */
struct tcpip_api_call_data {
    int unused; /**< No fields are used on the host. */
};
/** Function run in the lwIP thread. */
typedef err_t (*tcpip_api_call_fn)(struct tcpip_api_call_data *call);

/** Runs fn directly. */
static inline err_t tcpip_api_call(tcpip_api_call_fn fn, struct tcpip_api_call_data *call)
{
    return fn(call);
}
