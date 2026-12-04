/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Private network interface of the core: the captive DNS server and the hotspot state it reads.
 * Owner: core. Contract: pd_net.c owns the manager task and the radio; pd_net_dns.c owns the DNS task.
 * Implemented in pd_net.c (pd_net_ap_on) and pd_net_dns.c (the DNS start and stop).
 */
#pragma once

#include <stdbool.h>

#include "esp_netif.h"

/** Starts the captive DNS task that answers for the given hotspot interface. Returns false when it cannot be created. */
bool pd_net_dns_start(esp_netif_t *ap);
/** Stops the captive DNS task and waits until its socket is closed and the task is deleted. Holds no lock while it waits. */
void pd_net_dns_stop(void);
/** Returns true while the hotspot runs. Read by the DNS task without a lock. */
bool pd_net_ap_on(void);
