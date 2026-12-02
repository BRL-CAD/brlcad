/*                         A U T H . H
 * BRL-CAD
 *
 * Copyright (c) 2025 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file auth.h
 *
 * Session authentication token generation and verification for remrt.
 *
 * Provides a simple shared-secret mechanism to prevent accidental
 * cross-talk between unrelated remrt sessions sharing TCP ports.
 *
 * DESIGN
 * ------
 * remrt generates a 256-bit (32-byte) random token at startup and
 * prints it to stderr for reference.  When remrt auto-launches an
 * rtsrv worker via SSH it appends "-S <token>" to the rtsrv command
 * line.  The rtsrv worker includes the token as a suffix of its
 * MSG_VERSION handshake string; remrt's ph_version() verifies the
 * token before accepting the worker.
 *
 * Workers started manually must be given the token using '-S'.  remrt
 * rejects all workers that do not authenticate to the current session.
 *
 * Token generation uses libbu's operating-system-backed CSPRNG and fails
 * closed if secure entropy is unavailable.
 */

#ifndef REMRT_AUTH_H
#define REMRT_AUTH_H

#include "common.h"

#include <string.h>

/**
 * Length of the hex-encoded authentication token string (not counting
 * the NUL terminator).  32 raw bytes => 64 hex characters.
 */
#define REMRT_AUTH_TOKEN_LEN 64

/**
 * The separator used between the protocol version string and the
 * session token in the MSG_VERSION payload, e.g.
 *   "BRL-CAD REMRT Protocol v2.0 token=abc123..."
 */
#define REMRT_AUTH_TOKEN_PREFIX " token="


#ifdef REMRT_AUTH_IMPL
/**
 * Constant-time token comparison to resist timing side-channels.
 *
 * Returns 1 if @p provided matches @p expected (both must be exactly
 * REMRT_AUTH_TOKEN_LEN characters long), 0 otherwise.
 */
static int
remrt_verify_token(const char *provided, const char *expected)
{
    int diff = 0;
    size_t i;

    if (!provided || !expected)
	return 0;
    if (strlen(provided) != REMRT_AUTH_TOKEN_LEN
	|| strlen(expected) != REMRT_AUTH_TOKEN_LEN)
	return 0;

    for (i = 0; i < REMRT_AUTH_TOKEN_LEN; i++)
	diff |= (unsigned char)provided[i] ^ (unsigned char)expected[i];

    return (diff == 0) ? 1 : 0;
}

#endif /* REMRT_AUTH_IMPL */

#endif /* REMRT_AUTH_H */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
