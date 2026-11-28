/* MAC Changer -- OS entropy helpers.
 * This file is part of GNU MAC Changer, licensed under GPL version 2 or later.
 */

#ifdef HAVE_CONFIG_H
# include <config.h>
#endif

#include <errno.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "random.h"

int
mc_random_bytes (void *buffer, size_t length)
{
	if (length == 0) return 0;
#ifdef SYS_getrandom
	unsigned char *next = buffer;
	ssize_t count;

	while (length > 0) {
		/* GRND_NONBLOCK is the stable Linux UAPI bit 0x0001. Keeping its
		 * value here avoids requiring the newer libc wrapper/header. It
		 * fails with EAGAIN before RNG initialization instead of producing
		 * potentially uninitialized /dev/urandom output during early boot.
		 */
		count = (ssize_t) syscall (SYS_getrandom, next,
		                         length > 256 ? (size_t)256 : length, 0x0001U);
		if (count < 0 && errno == EINTR) continue;
		if (count <= 0) {
			if (count == 0) errno = EIO;
			return -1;
		}
		next += count;
		length -= (size_t)count;
	}
	return 0;
#else
	(void) buffer;
	/* Old headers/kernels must fail closed: never substitute a PRNG or
	 * a source that can bypass the kernel's readiness guarantee.
	 */
	errno = ENOSYS;
	return -1;
#endif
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
