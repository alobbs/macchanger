/* MAC Changer -- OS entropy helpers.
 * This file is part of GNU MAC Changer, licensed under GPL version 2 or later.
 */

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include "random.h"

int
mc_random_bytes (void *buffer, size_t length)
{
	unsigned char *next = buffer;
	int fd, saved_errno;
	int flags = O_RDONLY;
	ssize_t count;

	if (length == 0) {
		return 0;
	}
#ifdef O_CLOEXEC
	flags |= O_CLOEXEC;
#endif
	do {
		fd = open ("/dev/urandom", flags);
	} while (fd < 0 && errno == EINTR);
	if (fd < 0) {
		return -1;
	}

	while (length > 0) {
		/* Keep requests small, including on systems with small ssize_t. */
		count = read (fd, next, length > 256 ? 256 : length);
		if (count < 0 && errno == EINTR) {
			continue;
		}
		if (count <= 0) {
			saved_errno = count == 0 ? EIO : errno;
			close (fd);
			errno = saved_errno;
			return -1;
		}
		next += count;
		length -= (size_t)count;
	}

	/* Do not retry close on EINTR: the descriptor may already be closed. */
	return close (fd) < 0 ? -1 : 0;
}


int
mc_random_bounded (size_t upper_bound, size_t *value)
{
	size_t sample, threshold;

	if (upper_bound == 0) {
		errno = EINVAL;
		return -1;
	}

	/* Reject the incomplete range so every remainder is equally likely. */
	threshold = (size_t)(0 - upper_bound) % upper_bound;
	do {
		if (mc_random_bytes (&sample, sizeof(sample)) < 0) {
			return -1;
		}
	} while (sample < threshold);

	*value = sample % upper_bound;
	return 0;
}
