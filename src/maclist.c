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
#include <stdint.h>

#include "maclist.h"
#include "random.h"

static card_mac_list_item_t *list_others   = NULL; /* IEEE OUI */
static card_mac_list_item_t *list_wireless = NULL; /* Wireless cards */

static size_t list_others_len   = 0;
static size_t list_wireless_len = 0;


static char *
mc_maclist_get_cardname_from_list (const mac_t *mac, const card_mac_list_item_t *list, size_t list_len)
{
	size_t i;

	for (i = 0; i < list_len; i++) {
		if ((mac->byte[0] == list[i].byte[0]) &&
		    (mac->byte[1] == list[i].byte[1]) &&
		    (mac->byte[2] == list[i].byte[2]))
		{
			return list[i].name;
		}
	}

	return NULL;
}


static char *
mc_maclist_get_cardname (const mac_t *mac)
{
	char *name;

	name = mc_maclist_get_cardname_from_list (mac, list_wireless, list_wireless_len);
	if (name) {
		return name;
	}

	name = mc_maclist_get_cardname_from_list (mac, list_others, list_others_len);
	return name;
}


const char *
mc_maclist_get_cardname_with_default (const mac_t *mac, const char *def)
{
	char *name;
	name = mc_maclist_get_cardname (mac);
	return name ? name : def;
}

/* Keep historical group-address rows visible in --list, but never choose
 * them as an interface's unicast address. Sample uniformly over eligible rows.
 */
static size_t
unicast_count (const card_mac_list_item_t *list, size_t length)
{
	size_t i, count = 0;
	for (i = 0; i < length; i++)
		if (!(list[i].byte[0] & 1)) count++;
	return count;
}

int
mc_maclist_set_random_vendor (mac_t *mac, mac_type_t type)
{
	const card_mac_list_item_t *list;
	size_t num, length, eligible, others = 0, wireless = 0, i;

	switch (type) {
	case mac_is_anykind:
		others = unicast_count (list_others, list_others_len);
		wireless = unicast_count (list_wireless, list_wireless_len);
		if (others > SIZE_MAX - wireless) { errno = EOVERFLOW; return -1; }
		eligible = others + wireless;
		break;
	case mac_is_wireless:
		eligible = unicast_count (list_wireless, list_wireless_len);
		break;
	case mac_is_others:
		eligible = unicast_count (list_others, list_others_len);
		break;
	default:
		errno = EINVAL;
		return -1;
	}
	if (!eligible) { errno = ENOENT; return -1; }
	if (mc_random_bounded (eligible, &num) < 0) return -1;
	if (type == mac_is_wireless || (type == mac_is_anykind && num >= others)) {
		if (type == mac_is_anykind) num -= others;
		list = list_wireless;
		length = list_wireless_len;
	} else {
		list = list_others;
		length = list_others_len;
	}
	for (i = 0; i < length; i++) {
		if (list[i].byte[0] & 1) continue;
		if (num-- == 0) {
			memcpy (mac->byte, list[i].byte, sizeof(list[i].byte));
			return 0;
		}
	}
	errno = EINVAL;
	return -1;
}

int
mc_maclist_is_wireless (const mac_t *mac)
{
	return (mc_maclist_get_cardname_from_list (mac, list_wireless, list_wireless_len) != NULL);
}


static void
mc_maclist_print_from_list (const card_mac_list_item_t *list, size_t list_len, const char *keyword)
{
	size_t i;

	for (i = 0; i < list_len; i++) {
		if (!keyword || strstr(list[i].name, keyword)) {
			printf ("%04zu - %02x:%02x:%02x - %s\n", i,
				list[i].byte[0], list[i].byte[1],list[i].byte[2],
				list[i].name);
		}
	}
}


void
mc_maclist_print (const char *keyword)
{
	printf ("Misc MACs:\n"
		"Num    MAC        Vendor\n"
		"---    ---        ------\n");
	mc_maclist_print_from_list (list_others, list_others_len, keyword);

	printf ("\n"
		"Wireless MACs:\n"
		"Num    MAC        Vendor\n"
		"---    ---        ------\n");
	mc_maclist_print_from_list (list_wireless, list_wireless_len, keyword);
}


static void
free_list (card_mac_list_item_t *list, size_t list_len)
{
	size_t i;

	for (i = 0; i < list_len; i++) {
		free (list[i].name);
	}
	free (list);
}


static int
hex_value (unsigned char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}


/* Reject terminal controls and malformed UTF-8 without losing valid names.
 * Historical wireless data uses tabs, which are normalized to spaces later.
 */
static int
valid_name (const unsigned char *name, size_t length)
{
	size_t i, j, extra;
	unsigned long codepoint, minimum;
	unsigned char c;

	for (i = 0; i < length; i++) {
		c = name[i];
		if (c < 0x80) {
			if ((c < 0x20 && c != '\t') || c == 0x7f) return 0;
			continue;
		}
		if (c >= 0xc2 && c <= 0xdf) {
			extra = 1;
			minimum = 0x80;
			codepoint = c & 0x1f;
		} else if (c >= 0xe0 && c <= 0xef) {
			extra = 2;
			minimum = 0x800;
			codepoint = c & 0x0f;
		} else if (c >= 0xf0 && c <= 0xf4) {
			extra = 3;
			minimum = 0x10000;
			codepoint = c & 0x07;
		} else {
			return 0;
		}
		if (extra > length - i - 1) return 0;
		for (j = 0; j < extra; j++) {
			c = name[++i];
			if (c < 0x80 || c > 0xbf) return 0;
			codepoint = (codepoint << 6) | (c & 0x3f);
		}
		if (codepoint < minimum || codepoint > 0x10ffff ||
		    (codepoint >= 0xd800 && codepoint <= 0xdfff) ||
		    (codepoint >= 0x80 && codepoint <= 0x9f) ||
		    codepoint == 0x061c || codepoint == 0x200e || codepoint == 0x200f ||
		    (codepoint >= 0x202a && codepoint <= 0x202e) ||
		    (codepoint >= 0x2066 && codepoint <= 0x2069)) return 0;
	}
	return 1;
}


static int
parse_record (const char *line, size_t length, card_mac_list_item_t *item)
{
	size_t i, start = 9;
	int high, low;

	if (length < 10) goto invalid;
	for (i = 0; i < 3; i++) {
		high = hex_value ((unsigned char)line[i*3]);
		low = hex_value ((unsigned char)line[i*3+1]);
		if (high < 0 || low < 0 ||
		    (line[i*3+2] != ' ' && line[i*3+2] != '\t')) goto invalid;
		item->byte[i] = (unsigned char)((high << 4) | low);
	}
	while (start < length && (line[start] == ' ' || line[start] == '\t')) start++;
	while (length > start && (line[length-1] == ' ' || line[length-1] == '\t')) length--;
	if (start == length || !valid_name ((const unsigned char *)line + start, length - start)) {
		goto invalid;
	}
	item->name = malloc (length - start + 1);
	if (item->name == NULL) return -1;
	for (i = start; i < length; i++) {
		item->name[i-start] = line[i] == '\t' ? ' ' : line[i];
	}
	item->name[length-start] = '\0';
	return 0;

invalid:
	errno = EINVAL;
	return -1;
}


/* Return 1 for a record, 0 for EOF, or -1 for an error. Length is explicit
 * so an embedded NUL cannot hide the rest of a record from validation.
 */
static int
read_record (FILE *f, char *line, size_t capacity, size_t *length)
{
	size_t used = 0;
	int c;

	for (;;) {
		errno = 0;
		c = fgetc (f);
		if (c == EOF) {
			if (ferror (f)) {
				if (errno == EINTR) {
					clearerr (f);
					continue;
				}
				if (errno == 0) errno = EIO;
				return -1;
			}
			if (used == 0) return 0;
			break;
		}
		if (c == '\n') break;
		if (used == capacity - 1) {
			errno = EOVERFLOW;
			return -1;
		}
		line[used++] = (char)c;
	}
	if (used > 0 && line[used-1] == '\r') used--;
	line[used] = '\0';
	*length = used;
	return 1;
}


static int
mc_maclist_read_from_file (const char *fullpath, card_mac_list_item_t **result, size_t *list_len)
{
	FILE *f;
	char line[4096];
	size_t length, used = 0, capacity = 0, next_capacity;
	card_mac_list_item_t *list = NULL, *next, item;
	int status, saved_errno;

	f = fopen (fullpath, "r");
	if (f == NULL) goto failed_open;

	/* Grow as records arrive; never count and then reread a changing file. */
	while ((status = read_record (f, line, sizeof(line), &length)) > 0) {
		/* An empty line carries no data. A file of blank lines is an empty
		 * database, exactly as an empty file is; a single stray blank line
		 * must not take the whole vendor database away. Every real record
		 * is still validated below. */
		if (length == 0) continue;
		if (parse_record (line, length, &item) < 0) goto failed;
		if (used == capacity) {
			if (capacity > SIZE_MAX / 2) {
				free (item.name);
				errno = EOVERFLOW;
				goto failed;
			}
			next_capacity = capacity == 0 ? 16 : capacity * 2;
			if (next_capacity > SIZE_MAX / sizeof(*list)) {
				free (item.name);
				errno = EOVERFLOW;
				goto failed;
			}
			next = realloc (list, next_capacity * sizeof(*list));
			if (next == NULL) {
				free (item.name);
				goto failed;
			}
			list = next;
			capacity = next_capacity;
		}
		list[used++] = item;
	}
	if (status < 0) goto failed;
	if (fclose (f) != 0) {
		saved_errno = errno;
		free_list (list, used);
		errno = saved_errno;
		goto failed_open;
	}
	*result = list;
	*list_len = used;
	return 0;

failed:
	saved_errno = errno;
	fclose (f);
	free_list (list, used);
	errno = saved_errno;
failed_open:
	saved_errno = errno;
	fprintf (stderr, "[ERROR] Could not load vendor data: %s (%s)\n", fullpath, strerror (saved_errno));
	errno = saved_errno;
	return -1;
}


int
mc_maclist_init (void)
{
	card_mac_list_item_t *others = NULL, *wireless = NULL;
	size_t others_len = 0, wireless_len = 0;
	int saved_errno;

	if (mc_maclist_read_from_file (LISTDIR "/OUI.list", &others, &others_len) < 0 ||
	    mc_maclist_read_from_file (LISTDIR "/wireless.list", &wireless, &wireless_len) < 0) {
		saved_errno = errno;
		free_list (others, others_len);
		free_list (wireless, wireless_len);
		errno = saved_errno;
		return -1;
	}

	/* Publish both complete lists together and preserve old data on failure. */
	mc_maclist_free ();
	list_others = others;
	list_others_len = others_len;
	list_wireless = wireless;
	list_wireless_len = wireless_len;
	return 0;
}


void
mc_maclist_free (void)
{
	free_list (list_others, list_others_len);
	free_list (list_wireless, list_wireless_len);
	list_others = list_wireless = NULL;
	list_others_len = list_wireless_len = 0;
}
