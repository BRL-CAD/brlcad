/*                      P R O T O C O L . C
 * BRL-CAD / ADRT
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */

#include "common.h"

#include "pkg.h"

#include "protocol.h"

void
adrt_protocol_pack_hello(char *buffer, uint16_t role)
{
    (void)pkg_plong(buffer, ADRT_PROTOCOL_MAGIC);
    (void)pkg_pshort(buffer + 4, ADRT_PROTOCOL_VERSION);
    (void)pkg_pshort(buffer + 6, role);
}


int
adrt_protocol_validate_hello(const char *buffer, size_t size, uint16_t role)
{
    if (!buffer || size != ADRT_PROTOCOL_HELLO_SIZE)
	return 0;

    return pkg_glong((char *)buffer) == ADRT_PROTOCOL_MAGIC &&
	pkg_gshort((char *)buffer + 4) == ADRT_PROTOCOL_VERSION &&
	pkg_gshort((char *)buffer + 6) == role;
}

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
