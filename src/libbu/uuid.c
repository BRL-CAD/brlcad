/*                          U U I D . C
 * BRL-CAD
 *
 * Copyright (c) 2016-2026 United States Government as represented by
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


/* interface header */
#include "bu/uuid.h"

/* system headers */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#if defined(HAVE_UUID_UUID_H)
#  include <uuid/uuid.h>
#elif defined(HAVE_UUID_H)
#  include <uuid.h>
#endif

/* implementation headers */
#include "sha1.h"
#include "bu/exit.h"

#ifndef HAVE_DECL_DRAND48
extern double drand48(void);
#endif


static void
uuid_sha1_update(SHA1_CTX *context, const uint8_t *bytes, size_t nbytes)
{
    while (nbytes > UINT32_MAX) {
	SHA1Update(context, bytes, UINT32_MAX);
	bytes += UINT32_MAX;
	nbytes -= UINT32_MAX;
    }

    if (nbytes > 0)
	SHA1Update(context, bytes, (uint32_t)nbytes);
}


int
bu_uuid_create(uint8_t uuid[STATIC_ARRAY(16)], size_t nbytes, const uint8_t *bytes, const uint8_t *namespace_uuid)
{
    int type = 4; /* random */

    if (nbytes > 0 && bytes && namespace_uuid)
	type = 5;

    memset(uuid, 0, sizeof(uint8_t) * 16);

    switch (type) {
	case 4: {
	    size_t i;
#ifdef HAVE_UUID_UUID_H
	    uuid_t generated_uuid;
	    uuid_generate(generated_uuid);
	    for (i=0; i<16; i++)
		uuid[i] = (uint8_t)generated_uuid[i];
#else
	    for (i=0; i< 16; i++) {
		uuid[i] = drand48() * 0x100; /* uniform [0,255] */
	    }
	    /* set the UUIDv4 reserved bits */
	    uuid[6] = (uuid[6] & 0x0F) | 0x40; /* version */
	    uuid[8] = (uuid[8] & 0x3F) | 0x80; /* 0b10 high-order byte */
#endif /* HAVE_UUID_GENERATE */
	    break;
	}

	case 5: {
	    unsigned char buffer[20];
	    SHA1_CTX context;

	    SHA1Init(&context);
	    SHA1Update(&context, (const unsigned char *)namespace_uuid, 16);
	    uuid_sha1_update(&context, bytes, nbytes);
	    SHA1Final(buffer, &context);

	    memcpy(uuid, buffer, 16);

	    /* set the UUIDv5 reserved bits */
	    uuid[6] = (uuid[6] & 0x0F) | 0x50; /* version */
	    uuid[8] = (uuid[8] & 0x3F) | 0x80; /* 0b10 high-order byte */
	    break;
	}

	default:
	    bu_bomb("bu_uuid_create(): invalid uuid type");
    }

    return type;
}


int
bu_uuid_compare(const void *uuid_left, const void *uuid_right)
{
    uint8_t *left = (uint8_t *)uuid_left;
    uint8_t *right = (uint8_t *)uuid_right;
    if (!left)
	return (right ? -1 : 0);
    if (!right)
	return 1;

    return memcmp(left, right, sizeof(uint8_t) * 16);
}


int
bu_uuid_encode(const uint8_t uuid[STATIC_ARRAY(16)], uint8_t cp[STATIC_ARRAY(37)])
{
    snprintf((char *)cp, 37, "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
	     uuid[0], uuid[1], uuid[2], uuid[3], uuid[4], uuid[5], uuid[6], uuid[7],
	     uuid[8], uuid[9], uuid[10], uuid[11], uuid[12], uuid[13], uuid[14], uuid[15]);

    return 0;
}


static int
uuid_hex_value(unsigned char character)
{
    if (character >= '0' && character <= '9')
	return character - '0';
    if (character >= 'A' && character <= 'F')
	return character - 'A' + 10;
    if (character >= 'a' && character <= 'f')
	return character - 'a' + 10;

    return -1;
}


int
bu_uuid_decode(const char *cp, uint8_t uuid[STATIC_ARRAY(16)])
{
    const unsigned char *input;
    uint8_t decoded[16];
    size_t byte_count = 0;
    int high_nibble = -1;

    /* STATIC_ARRAY requires uuid to be non-null; only cp is
     * optional. */
    if (!cp)
	return 1;

    for (input = (const unsigned char *)cp; *input; input++) {
	int value = uuid_hex_value(*input);

	if (value >= 0) {
	    if (high_nibble < 0) {
		high_nibble = value;
		continue;
	    }

	    if (byte_count == sizeof(decoded))
		return 2;
	    decoded[byte_count++] = (uint8_t)((high_nibble << 4) | value);
	    high_nibble = -1;
	    continue;
	}

	if (*input != '-' && *input != '{' && *input != '}')
	    return 2;
	}

    if (high_nibble >= 0 || byte_count != sizeof(decoded))
	return 2;

    memcpy(uuid, decoded, sizeof(decoded));
    return 0;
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
