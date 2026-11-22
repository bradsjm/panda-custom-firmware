/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host stub of lwip/sockets.h: the host socket API. The fake request socket is not open, so getpeername() fails and
 * the client MAC address stays all zero. */
#pragma once

#include <netinet/in.h>
#include <sys/socket.h>

/** IPv6 is off in this stub; the handler checks only IPv4 peers. */
#define LWIP_IPV6 0
