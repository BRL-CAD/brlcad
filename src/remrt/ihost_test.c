/*                   I H O S T _ T E S T . C
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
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

#include "common.h"

#include <stdio.h>

#include "bnetwork.h"
#include "bu/app.h"

#include "ihost.h"


int
main(int UNUSED(argc), char **argv)
{
    const char *loopback = "127.0.0.1";
    const char *malformed = "300.300.300.300";
    struct ihost *first;
    struct ihost *second;

    bu_setprogname(argv[0]);
#if defined(_WIN32) && !defined(__CYGWIN__)
    WSADATA winsock_data;
    if (WSAStartup(MAKEWORD(2, 2), &winsock_data) != 0) {
	fprintf(stderr, "network initialization failed\n");
	return 1;
    }
#endif

    BU_LIST_INIT(&HostHead);
    first = host_lookup_by_name(loopback, 1);
    second = host_lookup_by_name(loopback, 1);
    if (first == IHOST_NULL || second != first) {
	fprintf(stderr, "numeric IPv4 lookup was not stable\n");
	return 1;
    }
    if (host_lookup_by_name(malformed, 0) != IHOST_NULL) {
	fprintf(stderr, "malformed numeric IPv4 address was accepted\n");
	return 1;
    }

#if defined(_WIN32) && !defined(__CYGWIN__)
    WSACleanup();
#endif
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
