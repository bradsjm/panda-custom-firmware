/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host stub of lwip/etharp.h: the types and the lookup that pwr_web.c names. The lookup finds nothing. */
#pragma once

#include <stdint.h>
#include <sys/types.h>

/** lwIP error code. */
typedef int8_t err_t;
/** Success. */
#define ERR_OK 0
/** IPv4 address in network order. */
typedef struct {
    uint32_t addr; /**< Address. */
} ip4_addr_t;
/** Ethernet address. */
struct eth_addr {
    uint8_t addr[6]; /**< Bytes. */
};
/** Network interface (opaque here). */
struct netif;

/** ARP table lookup: never finds an entry on the host. */
static inline ssize_t etharp_find_addr(struct netif *netif, const ip4_addr_t *ip, struct eth_addr **eth,
                                       const ip4_addr_t **ip_ret)
{
    (void)netif;
    (void)ip;
    (void)eth;
    (void)ip_ret;
    return -1;
}
