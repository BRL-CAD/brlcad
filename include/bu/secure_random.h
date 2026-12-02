/*                 S E C U R E _ R A N D O M . H
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */

#ifndef BU_SECURE_RANDOM_H
#define BU_SECURE_RANDOM_H

#include "common.h"

#include <stddef.h>

#include "bu/defines.h"

__BEGIN_DECLS

/**
 * Fill @p buffer with bytes from the operating system's cryptographically
 * secure random number generator.
 *
 * A zero-length request succeeds even when @p buffer is NULL.  Any other
 * invalid request or entropy-source failure returns an error without falling
 * back to a predictable pseudo-random generator.
 *
 * @return BRLCAD_OK on success, BRLCAD_ERROR on failure.
 */
BU_EXPORT extern int bu_secure_random(void *buffer, size_t length);

/**
 * Fill @p output with lowercase hexadecimal cryptographically secure random
 * data.  @p output_size includes the terminating NUL and must be odd; for
 * example, a 65-byte output buffer receives a 256-bit token.
 *
 * On failure, a non-empty output buffer is set to an empty string.
 *
 * @return BRLCAD_OK on success, BRLCAD_ERROR on failure.
 */
BU_EXPORT extern int bu_secure_random_hex(char *output, size_t output_size);

__END_DECLS

#endif /* BU_SECURE_RANDOM_H */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
