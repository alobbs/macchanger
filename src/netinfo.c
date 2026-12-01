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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <net/if_arp.h>
#include <sys/ioctl.h>

#include <linux/ethtool.h>
#include <linux/sockios.h>

#include "netinfo.h"


/* Report a failed interface operation with the errno the kernel returned and
 * what the user can do about it. Every message names the failing operation and
 * the interface, so a hardware or driver dependent report can be reproduced
 * without guessing which call failed. Diagnostics never change the caller's
 * errno and never perform any interface operation.
 */
static void
mc_net_info_error (const char *action, const char *device)
{
	int error = errno;
	const char *detail = NULL;
	const char *advice = NULL;

	switch (error) {
	case EPERM:
	case EACCES:
		detail = "permission denied";
		advice = "MAC address operations need privileges (run as root)";
		break;
	case ENODEV:
	case ENXIO:
	case ENOENT:
		detail = "no such network interface";
		advice = "use an exact interface name, for example one listed by 'ip link'";
		break;
	case EOPNOTSUPP:
	case ENOTTY:
	case ENOSYS:
		detail = "operation not supported by the interface or driver";
		advice = "the driver does not support this MAC address operation";
		break;
	case EBUSY:
		detail = "interface or driver is busy";
		advice = "deactivate the interface, including its clients, and retry";
		break;
	case EINTR:
		detail = "interrupted by a signal";
		advice = "retry the operation";
		break;
#ifdef ERFKILL
	case ERFKILL:
		detail = "the wireless radio is blocked (rfkill)";
		advice = "unblock the radio and retry";
		break;
#endif
	case EMFILE:
	case ENFILE:
		detail = "too many open file descriptors";
		advice = "reduce the number of parallel interfaces with --jobs";
		break;
	case EAFNOSUPPORT:
		detail = "address family not supported by the interface";
		break;
	}

	if (detail != NULL && advice != NULL) {
		fprintf (stderr, "[ERROR] %s for %s: %s (%s); %s\n",
		         action, device, detail, strerror(error), advice);
	} else if (detail != NULL) {
		fprintf (stderr, "[ERROR] %s for %s: %s (%s)\n",
		         action, device, detail, strerror(error));
	} else if (advice != NULL) {
		fprintf (stderr, "[ERROR] %s for %s: %s; %s\n",
		         action, device, strerror(error), advice);
	} else {
		fprintf (stderr, "[ERROR] %s for %s: %s\n",
		         action, device, strerror(error));
	}
	/* Diagnostics must not hide the failing syscall's errno. */
	errno = error;
}


static void
mc_net_info_request (const net_info_t *net, struct ifreq *req)
{
	memset (req, 0, sizeof(*req));
	memcpy (req->ifr_name, net->dev.ifr_name, sizeof(req->ifr_name));
}


static int
mc_net_info_ethernet (const struct ifreq *req)
{
	if (req->ifr_hwaddr.sa_family != ARPHRD_ETHER) {
		fprintf (stderr, "[ERROR] Unsupported link type %u for %s: "
		         "an Ethernet interface is required (only ARPHRD_ETHER "
		         "interfaces, including USB tethering and Bluetooth PAN, "
		         "carry a changeable hardware address)\n",
		         (unsigned int) req->ifr_hwaddr.sa_family, req->ifr_name);
		errno = EAFNOSUPPORT;
		return -1;
	}
	return 0;
}


static int
mc_net_info_valid_name (const char *device)
{
	size_t len, i;
	if (device == NULL || device[0] == '\0' ||
	    strcmp(device, ".") == 0 || strcmp(device, "..") == 0) {
		fprintf (stderr, "[ERROR] Invalid network interface name: "
		         "an interface name is required, such as eth0 or usb0\n");
		errno = EINVAL;
		return -1;
	}
	len = strlen(device);
	if (len >= IFNAMSIZ) {
		fprintf (stderr, "[ERROR] Interface name is too long "
		         "(maximum %d bytes); list the available names with "
		         "'ip link'\n", IFNAMSIZ - 1);
		errno = ENAMETOOLONG;
		return -1;
	}
	for (i = 0; i < len; i++) {
		unsigned char c = (unsigned char) device[i];
		/* Accept exactly the set the command line accepts. A control byte,
		 * '/', ':' or whitespace can only come from a hostile or mis-parsed
		 * argument, and letting one through would build an ioctl request
		 * from it and echo it back into a diagnostic line. */
		if (c == '/' || c == ':' || c <= ' ' || c == 0x7f) {
			char shown[IFNAMSIZ * 4 + 1];
			size_t j = 0;
			/* Echo the name without control bytes, which could
			 * otherwise forge an extra line in a log. */
			for (i = 0; i < len && j + 4 < sizeof(shown); i++) {
				unsigned char byte = (unsigned char) device[i];
				if (byte < 0x20 || byte == 0x7f) {
					j += (size_t) snprintf (shown + j, sizeof(shown) - j,
					                        "\\x%02x", byte);
				} else {
					shown[j++] = (char) byte;
				}
			}
			shown[j] = '\0';
			fprintf (stderr, "[ERROR] Invalid network interface name '%s': "
		                 "an interface name contains no '/', ':' or space\n",
			         shown);
			errno = EINVAL;
			return -1;
		}
	}

	return 0;
}


int
mc_net_info_get_index (const char *device)
{
	struct ifreq req;
	int sock, index, error;

	if (mc_net_info_valid_name (device) < 0) return -1;
	memset (&req, 0, sizeof req);
	memcpy (req.ifr_name, device, strlen (device) + 1);
	sock = socket (AF_INET, SOCK_DGRAM, 0);
	if (sock < 0) {
		mc_net_info_error ("Could not open identity lookup socket", device);
		return -1;
	}
	if (ioctl (sock, SIOCGIFINDEX, &req) < 0) {
		error = errno;
		mc_net_info_error ("Could not read interface identity", device);
		close (sock);
		errno = error;
		return -1;
	}
	index = req.ifr_ifindex;
	close (sock);
	if (index <= 0) {
		char action[64];
		errno = ENODEV;
		snprintf (action, sizeof(action),
		          "Invalid interface identity (ifindex %d)", index);
		mc_net_info_error (action, device);
		return -1;
	}
	return index;
}


net_info_t *
mc_net_info_new (const char *device)
{
	net_info_t *new;
	size_t len;
	int error;

	if (mc_net_info_valid_name (device) < 0) return NULL;
	len = strlen (device);

	new = (net_info_t *) malloc (sizeof(net_info_t));
	if (new == NULL) {
		mc_net_info_error ("Could not allocate interface information", device);
		return NULL;
	}
	memset (new, 0, sizeof(*new));
	memcpy (new->dev.ifr_name, device, len + 1);

	new->sock = socket (AF_INET, SOCK_DGRAM, 0);
	if (new->sock < 0) {
		error = errno;
		mc_net_info_error ("Could not open control socket", device);
		free (new);
		errno = error;
		return NULL;
	}

	if (ioctl(new->sock, SIOCGIFHWADDR, &new->dev) < 0) {
		error = errno;
		mc_net_info_error ("Could not read interface information", device);
		close (new->sock);
		free (new);
		errno = error;
		return NULL;
	}
	if (mc_net_info_ethernet (&new->dev) < 0) {
		error = errno;
		close (new->sock);
		free (new);
		errno = error;
		return NULL;
	}

	return new;
}


void
mc_net_info_free (net_info_t *net)
{
	if (net != NULL) {
		close (net->sock);
		free (net);
	}
}


mac_t *
mc_net_info_get_mac (const net_info_t *net)
{
	struct ifreq req;
	mac_t *new;

	if (net == NULL) {
		errno = EINVAL;
		mc_net_info_error ("Could not read current MAC", "(null)");
		return NULL;
	}

	/* A successful set request does not prove the driver applied it. */
	mc_net_info_request (net, &req);
	if (ioctl(net->sock, SIOCGIFHWADDR, &req) < 0) {
		mc_net_info_error ("Could not read current MAC", net->dev.ifr_name);
		return NULL;
	}
	if (mc_net_info_ethernet (&req) < 0) {
		return NULL;
	}
	new = (mac_t *) malloc (sizeof(mac_t));
	if (new == NULL) {
		mc_net_info_error ("Could not allocate current MAC", net->dev.ifr_name);
		return NULL;
	}
	memcpy (new->byte, req.ifr_hwaddr.sa_data, sizeof(new->byte));
	return new;
}


int
mc_net_info_set_mac (net_info_t *net, const mac_t *mac)
{
	struct ifreq req;

	if (net == NULL || mac == NULL) {
		errno = EINVAL;
		mc_net_info_error ("Could not change MAC",
		                   net != NULL ? net->dev.ifr_name : "(null)");
		return -1;
	}
	if (mc_net_info_ethernet (&net->dev) < 0) {
		return -1;
	}

	mc_net_info_request (net, &req);
	req.ifr_hwaddr.sa_family = ARPHRD_ETHER;
	memcpy (req.ifr_hwaddr.sa_data, mac->byte, sizeof(mac->byte));
	if (ioctl(net->sock, SIOCSIFHWADDR, &req) < 0) {
		mc_net_info_error ("Could not change MAC", net->dev.ifr_name);
		return -1;
	}

	return 0;
}

mac_t *
mc_net_info_get_permanent_mac (const net_info_t *net)
{
	size_t                    i;
	struct ifreq              req;
	struct ethtool_perm_addr *epa;
	mac_t                    *newmac;
	int                       nonzero = 0;
	int                       error;

	if (net == NULL) {
		errno = EINVAL;
		mc_net_info_error ("Could not read permanent MAC", "(null)");
		return NULL;
	}
	if (mc_net_info_ethernet (&net->dev) < 0) {
		return NULL;
	}

	epa = (struct ethtool_perm_addr*) malloc(sizeof(struct ethtool_perm_addr) + IFHWADDRLEN);
	if (epa == NULL) {
		mc_net_info_error ("Could not allocate permanent MAC request", net->dev.ifr_name);
		return NULL;
	}
	memset (epa, 0, sizeof(struct ethtool_perm_addr) + IFHWADDRLEN);
	epa->cmd = ETHTOOL_GPERMADDR;
	epa->size = IFHWADDRLEN;

	mc_net_info_request (net, &req);
	req.ifr_data = (void *) epa;

	if (ioctl(net->sock, SIOCETHTOOL, &req) < 0) {
		error = errno;
		mc_net_info_error ("Could not read permanent MAC", net->dev.ifr_name);
		free (epa);
		errno = error;
		return NULL;
	}

	if (epa->size == IFHWADDRLEN) {
		for (i = 0; i < IFHWADDRLEN; i++) {
			nonzero |= epa->data[i];
		}
	}
	if (epa->size != IFHWADDRLEN || !nonzero || (epa->data[0] & 1)) {
		fprintf (stderr, "[ERROR] Invalid permanent MAC reported for %s "
		         "(expected a nonzero unicast Ethernet address)\n",
		         net->dev.ifr_name);
		free (epa);
		errno = EADDRNOTAVAIL;
		return NULL;
	}

	newmac = (mac_t *) malloc (sizeof(mac_t));
	if (newmac == NULL) {
		error = errno;
		mc_net_info_error ("Could not allocate permanent MAC", net->dev.ifr_name);
		free (epa);
		errno = error;
		return NULL;
	}
	memcpy (newmac->byte, epa->data, sizeof(newmac->byte));
	free (epa);
	return newmac;
}
