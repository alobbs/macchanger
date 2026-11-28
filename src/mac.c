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
#include <errno.h>

#include "mac.h"
#include "random.h"


mac_t *
mc_mac_dup (const mac_t *mac)
{
	mac_t *new;

	new = (mac_t *)malloc(sizeof(mac_t));
	if (new == NULL) {
		return NULL;
	}
	memcpy (new, mac, sizeof(mac_t));
	return new;
}


void
mc_mac_free (mac_t *mac)
{
	free (mac);
}


void
mc_mac_into_string (const mac_t *mac, char *s)
{
	int i;

	for (i=0; i<6; i++) {
		sprintf (&s[i*3], "%02x%s", mac->byte[i], i<5?":":"");
	}
}


int
mc_mac_random (mac_t *mac, unsigned char last_n_bytes, char set_bia)
{
	mac_t candidate;

	if (last_n_bytes != 3 && last_n_bytes != 6) {
		errno = EINVAL;
		return -1;
	}

	candidate = *mac;
	if (mc_random_bytes (candidate.byte + 6 - last_n_bytes, last_n_bytes) < 0) {
		return -1;
	}

	if (last_n_bytes == 6) {
		/* Only a fully random address changes the unicast and local bits.
		 * --ending must preserve every bit of the existing vendor prefix.
		 */
		candidate.byte[0] &= 0xfc;
		if (!set_bia) {
			candidate.byte[0] |= 2;
		}
	}

	*mac = candidate;
	return 0;
}


int
mc_mac_equal (const mac_t *mac1, const mac_t *mac2)
{
	int i;

	for (i=0; i<6; i++) {
		if (mac1->byte[i] != mac2->byte[i]) {
			return 0;
		}
	}
	return 1;
}


static int
hex_value (unsigned char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}


int
mc_mac_read_string (mac_t *mac, const char *string)
{
	mac_t candidate;
	int nbyte, high, low;

	if (string == NULL || strlen (string) != 17) {
		goto invalid;
	}

	for (nbyte=0; nbyte<6; nbyte++) {
		high = hex_value ((unsigned char)string[nbyte*3]);
		low = hex_value ((unsigned char)string[nbyte*3+1]);
		if (high < 0 || low < 0 || (nbyte < 5 && string[nbyte*3+2] != ':')) {
			goto invalid;
		}
		candidate.byte[nbyte] = (unsigned char)((high << 4) | low);
	}

	*mac = candidate;
	return 0;

invalid:
	fprintf (stderr, "[ERROR] Incorrect format: expected six hexadecimal octets separated by colons.\n");
	errno = EINVAL;
	return -1;
}
