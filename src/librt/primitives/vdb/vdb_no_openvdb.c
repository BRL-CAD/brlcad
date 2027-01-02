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
 * Stands in for the OpenVDB-based sources when LIBRT is built without OpenVDB.
 * VDB objects can still be stored and edited, but not read as grids.
 */
/** @} */

#include "common.h"

#include "bu/log.h"
#include "bu/vls.h"
#include "raytrace.h"
#include "rt/field.h"
#include "rt/primitives/vdb.h"

#define VDB_UNAVAILABLE "this build has no OpenVDB support, so it cannot read VDB grids"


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
	bu_vls_strcat(messages, VDB_UNAVAILABLE);
    }
    return RT_FIELD_STATUS_UNSUPPORTED;
}


int
rt_vdb_prep(struct soltab *stp, struct rt_db_internal *UNUSED(ip),
	struct rt_i *UNUSED(rtip))
{
    bu_log("VDB '%s': " VDB_UNAVAILABLE "\n", stp->st_name);
    return -1;
}


int
rt_vdb_shot(struct soltab *UNUSED(stp), struct xray *UNUSED(rp),
	struct application *UNUSED(ap), struct seg *UNUSED(seghead))
{
    return 0;
}


void
rt_vdb_free(struct soltab *UNUSED(stp))
{
}


int
rt_vdb_bbox(struct rt_db_internal *UNUSED(ip), point_t *UNUSED(min),
	point_t *UNUSED(max), const struct bn_tol *UNUSED(tol))
{
    bu_log("VDB object: " VDB_UNAVAILABLE "\n");
    return -1;
}


int
rt_vdb_plot(struct bu_list *UNUSED(vhead), struct rt_db_internal *UNUSED(ip),
	const struct bg_tess_tol *UNUSED(ttol), const struct bn_tol *UNUSED(tol),
	const struct bview *UNUSED(info))
{
    bu_log("VDB object: " VDB_UNAVAILABLE "\n");
    return -1;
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
