/* MAC Changer -- OS entropy helpers.
 * This file is part of GNU MAC Changer, licensed under GPL version 2 or later.
 */

#ifndef MC_RANDOM_H
#define MC_RANDOM_H

#include <stddef.h>

/* Return 0 on success, -1 with errno on failure. No fallback PRNG is used. */
int mc_random_bytes (void *buffer, size_t length);
int mc_random_bounded (size_t upper_bound, size_t *value);

#endif
