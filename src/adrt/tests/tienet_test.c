/*                 T I E N E T _ T E S T . C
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
#include "bu/str.h"
#include "tienet.h"


int
main(int UNUSED(argc), char **argv)
{
    const char *loopback = "127.0.0.1";
    char address_text[TIENET_ADDRSTRLEN] = {0};
    uint32_t address;

    bu_setprogname(argv[0]);
    if (tienet_init() != 0) {
	fprintf(stderr, "network initialization failed\n");
	return 1;
    }
    if (tienet_resolve(loopback, &address) != 0) {
	fprintf(stderr, "numeric IPv4 resolution failed\n");
	return 1;
    }
    if (tienet_ntop(address, address_text, sizeof(address_text)) != 0) {
	fprintf(stderr, "IPv4 formatting failed\n");
	return 1;
    }
    if (!BU_STR_EQUAL(address_text, loopback)) {
	fprintf(stderr, "IPv4 round trip produced %s\n", address_text);
	return 1;
    }
    if (tienet_resolve(NULL, &address) == 0 ||
	tienet_resolve(loopback, NULL) == 0 ||
	tienet_ntop(address, NULL, sizeof(address_text)) == 0 ||
	tienet_ntop(address, address_text, 0) == 0) {
	fprintf(stderr, "invalid resolver argument accepted\n");
	return 1;
    }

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
