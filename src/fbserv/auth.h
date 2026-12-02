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
 * Session authentication token generation and verification for fbserv.
 *
 * Provides a simple shared-secret mechanism to prevent accidental
 * cross-talk between unrelated fbserv sessions sharing TCP ports.
 *
 * DESIGN
 * ------
 * fbserv generates a 256-bit (32-byte) random token at startup and
 * prints it to stderr for reference.  Client programs (e.g. rt, pix-fb)
 * that need to authenticate read the token from the FBSERV_TOKEN
 * environment variable OR from the -S <token> command-line option and
 * send it to the server via the MSG_FBAUTH message before MSG_FBOPEN.
 *
 * For the embedded fbserv (in MGED/Archer/qged), the hosting application
 * generates a token when starting the fbserv listener and passes it to
 * child processes via the FBSERV_TOKEN environment variable.
 *
 * Clients that do not carry the token are still accepted to preserve
 * backward compatibility.  Pass '-A' to fbserv for strict mode where
 * ALL connecting clients must authenticate.
 *
 * Token generation uses libbu's operating-system-backed CSPRNG and fails
 * closed if secure entropy is unavailable.
 */

#ifndef FBSERV_AUTH_H
#define FBSERV_AUTH_H

#include "common.h"

#include <string.h>

/**
 * Length of the hex-encoded authentication token string (not counting
 * the NUL terminator).  32 raw bytes => 64 hex characters.
 */
#define FBSERV_AUTH_TOKEN_LEN 64

/**
 * Environment variable that client programs check for the session token.
 */
#define FBSERV_AUTH_TOKEN_ENVVAR "FBSERV_TOKEN"


/**
 * Constant-time token comparison to resist timing side-channels.
 *
 * Compiled only when FBSERV_AUTH_IMPL is defined before including
 * this header.  Protocol handlers (server.c, libdm/fbserv.c) define
 * FBSERV_AUTH_IMPL to get this function.
 */
#ifdef FBSERV_AUTH_IMPL
static int
fbserv_verify_token(const char *provided, const char *expected)
{
    int diff = 0;
    size_t i;

    if (!provided || !expected)
	return 0;
    if (strlen(provided) != FBSERV_AUTH_TOKEN_LEN
	|| strlen(expected) != FBSERV_AUTH_TOKEN_LEN)
	return 0;

    for (i = 0; i < FBSERV_AUTH_TOKEN_LEN; i++)
	diff |= (unsigned char)provided[i] ^ (unsigned char)expected[i];

    return (diff == 0) ? 1 : 0;
}

#endif /* FBSERV_AUTH_IMPL */

#endif /* FBSERV_AUTH_H */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
