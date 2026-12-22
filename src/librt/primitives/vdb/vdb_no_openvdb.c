/*                  V D B _ N O _ O P E N V D B . C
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
/** @addtogroup rt_vdb */
/** @{ */
/** @file primitives/vdb/vdb_no_openvdb.c
 *
 * Diagnostic field factory used when LIBRT is built without OpenVDB.
 */
/** @} */

#include "common.h"

#include "bu/vls.h"
#include "rt/field.h"
#include "rt/primitives/vdb.h"


enum rt_field_status
rt_vdb_field_open(struct rt_field **field,
	const struct rt_vdb_internal *vdb,
	const struct db_i *UNUSED(dbip), struct bu_vls *messages)
{
    if (!field)
	return RT_FIELD_STATUS_INVALID;
    *field = NULL;
    if (!vdb)
	return RT_FIELD_STATUS_INVALID;

    if (messages) {
	if (bu_vls_strlen(messages))
	    bu_vls_strcat(messages, "; ");
	bu_vls_strcat(messages,
		"OpenVDB field support is not available in this build");
    }
    return RT_FIELD_STATUS_UNSUPPORTED;
}

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
