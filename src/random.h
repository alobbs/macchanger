/* MAC Changer -- OS entropy helpers.
 * This file is part of GNU MAC Changer, licensed under GPL version 2 or later.
 */

#ifndef MC_RANDOM_H
#define MC_RANDOM_H

#include <stddef.h>

/* Return 0 on success, -1 with errno on failure. Linux getrandom is used
 * nonblocking: EAGAIN means RNG initialization is incomplete; ENOSYS means
 * unsupported headers/kernel. No device-file or PRNG fallback is used.
 * A partially written buffer is possible on failure; callers must not publish
 * it. MAC/vendor helpers commit their candidate only after complete success.
 */
int mc_random_bytes (void *buffer, size_t length);
int mc_random_bounded (size_t upper_bound, size_t *value);

#endif
