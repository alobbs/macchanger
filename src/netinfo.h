/* -*- Mode: C; tab-width: 8; indent-tabs-mode: t; c-basic-offset: 8 -*- */

/* MAC Changer
 *
 * Authors:
 *      Alvaro Lopez Ortega <alvaro@alobbs.com>
 *
 * Copyright (C) 2002,2013 Alvaro Lopez Ortega
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA 02111-1307
 * USA
 */

#ifndef __MAC_CHANGER_NETINFO_H__
#define __MAC_CHANGER_NETINFO_H__

#include <sys/socket.h>
#include <net/if.h>
#include "mac.h"

typedef struct {
	   int sock;
	   /* Interface identity and initial link type, not a current MAC cache. */
	   struct ifreq dev;
} net_info_t;

/* Return NULL with errno set on invalid names, unsupported link types,
 * syscall failures, or allocation failures. Only ARPHRD_ETHER is supported,
 * including USB Ethernet/tethering and Bluetooth PAN network interfaces.
 */
net_info_t *mc_net_info_new     (const char *device);
/* Resolve a Linux interface name/altname to its positive ifindex, or -1 with
 * errno on failure. This read-only lookup closes its temporary socket.
 */
int         mc_net_info_get_index (const char *device);
/* Also accepts NULL. */
void        mc_net_info_free    (net_info_t *);

/* Query the kernel on every call. Return an owned MAC, or NULL with errno
 * set on failure; never return a cached or requested address as a fallback.
 */
mac_t      *mc_net_info_get_mac (const net_info_t *);
/* Return 0 when the set ioctl succeeds, -1 with errno set on failure.
 * The caller must re-read and compare the actual address to verify a change.
 * Requests use local storage and do not modify the net_info_t.
 */
int         mc_net_info_set_mac (net_info_t *, const mac_t *);

/* Return an owned permanent MAC, or NULL with errno set if unavailable,
 * unsupported, invalid (not six bytes, zero, or multicast), or on any error.
 * A locally administered unicast address is valid. No zero MAC is fabricated.
 */
mac_t      *mc_net_info_get_permanent_mac (const net_info_t *);

#endif /* __MAC_CHANGER_NETINFO_H__ */
