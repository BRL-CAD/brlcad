/*                 S E C U R E _ R A N D O M . C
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

#include "common.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "bio.h"

#ifdef _WIN32
#  include <bcrypt.h>
#elif defined(BU_SECURE_RANDOM_USE_GETRANDOM)
#  include <sys/random.h>
#endif

#include "bu/secure_random.h"

#define SECURE_RANDOM_CHUNK_SIZE 32
#ifdef BU_SECURE_RANDOM_USE_GETENTROPY
#  define GETENTROPY_MAX_LENGTH 256
#endif


#if !defined(_WIN32) && !defined(BU_SECURE_RANDOM_USE_ARC4RANDOM_BUF)
static int
secure_random_file(unsigned char *bytes, size_t length)
{
    int random_fd;
#  ifdef O_CLOEXEC
    int open_flags = O_RDONLY | O_CLOEXEC;
#  else
    int open_flags = O_RDONLY;
#  endif

    do {
	random_fd = open("/dev/urandom", open_flags);
    } while (random_fd < 0 && errno == EINTR);
    if (random_fd < 0)
	return BRLCAD_ERROR;

    while (length > 0) {
	size_t request = length > INT_MAX ? INT_MAX : length;
	ssize_t received = read(random_fd, bytes, request);
	if (received < 0 && errno == EINTR)
	    continue;
	if (received <= 0) {
	    (void)close(random_fd);
	    return BRLCAD_ERROR;
	}
	bytes += received;
	length -= (size_t)received;
    }
    (void)close(random_fd);
    return BRLCAD_OK;
}
#endif


int
bu_secure_random(void *buffer, size_t length)
{
    unsigned char *bytes = (unsigned char *)buffer;

    if (length == 0)
	return BRLCAD_OK;
    if (!bytes)
	return BRLCAD_ERROR;

#ifdef _WIN32
    while (length > 0) {
	ULONG request = length > ULONG_MAX ? ULONG_MAX : (ULONG)length;
	if (BCryptGenRandom(NULL, bytes, request,
		BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
	    return BRLCAD_ERROR;
	bytes += request;
	length -= request;
    }
#else
#  ifdef BU_SECURE_RANDOM_USE_GETENTROPY
    {
	unsigned char *start = bytes;
	size_t remaining = length;
	while (remaining > 0) {
	    size_t request = remaining > GETENTROPY_MAX_LENGTH ?
		GETENTROPY_MAX_LENGTH : remaining;
	    if (getentropy(bytes, request) != 0) {
		if (errno == ENOSYS) {
		    bytes = start;
		    break;
		}
		return BRLCAD_ERROR;
	    }
	    bytes += request;
	    remaining -= request;
	}
	if (remaining == 0)
	    return BRLCAD_OK;
    }
#  endif
#  ifdef BU_SECURE_RANDOM_USE_GETRANDOM
    {
	unsigned char *start = bytes;
	size_t remaining = length;
	while (remaining > 0) {
	    size_t request = remaining > INT_MAX ? INT_MAX : remaining;
	    ssize_t received = getrandom(bytes, request, 0);
	    if (received < 0 && errno == EINTR)
		continue;
	    if (received < 0 && errno == ENOSYS) {
		bytes = start;
		break;
	    }
	    if (received <= 0)
		return BRLCAD_ERROR;
	    bytes += received;
	    remaining -= (size_t)received;
	}
	if (remaining == 0)
	    return BRLCAD_OK;
    }
#  endif
#  ifdef BU_SECURE_RANDOM_USE_ARC4RANDOM_BUF
    arc4random_buf(bytes, length);
    return BRLCAD_OK;
#  else
    return secure_random_file(bytes, length);
#  endif
#endif

    return BRLCAD_OK;
}


int
bu_secure_random_hex(char *output, size_t output_size)
{
    static const char hex_digits[] = "0123456789abcdef";
    unsigned char random_bytes[SECURE_RANDOM_CHUNK_SIZE];
    size_t bytes_remaining;
    size_t output_index = 0;

    if (!output || output_size == 0)
	return BRLCAD_ERROR;
    output[0] = '\0';
    if (output_size % 2 == 0)
	return BRLCAD_ERROR;
    bytes_remaining = (output_size - 1) / 2;

    while (bytes_remaining > 0) {
	size_t byte_count = bytes_remaining > sizeof(random_bytes) ?
	    sizeof(random_bytes) : bytes_remaining;
	size_t byte_index;

	if (bu_secure_random(random_bytes, byte_count) != BRLCAD_OK) {
	    memset(random_bytes, 0, sizeof(random_bytes));
	    output[0] = '\0';
	    return BRLCAD_ERROR;
	}
	for (byte_index = 0; byte_index < byte_count; byte_index++) {
	    output[output_index++] = hex_digits[random_bytes[byte_index] >> 4];
	    output[output_index++] = hex_digits[random_bytes[byte_index] & 0x0f];
	}
	bytes_remaining -= byte_count;
    }

    memset(random_bytes, 0, sizeof(random_bytes));
    output[output_index] = '\0';
    return BRLCAD_OK;
}

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
