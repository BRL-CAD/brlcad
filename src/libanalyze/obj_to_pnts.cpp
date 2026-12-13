/*                    O B J _ T O _ P N T S . C P P
 * BRL-CAD
 *
 * Copyright (c) 2015-2026 United States Government as represented by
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

#include "raytrace.h"
#include "analyze.h"


/* Keep the deprecated entry point on the same sampler as librt. */
static_assert(ANALYZE_OBJ_TO_PNTS_SURF == RT_GEN_OBJ_PNTS_SURF &&
	      ANALYZE_OBJ_TO_PNTS_GRID == RT_GEN_OBJ_PNTS_GRID &&
	      ANALYZE_OBJ_TO_PNTS_RAND == RT_GEN_OBJ_PNTS_RAND &&
	      ANALYZE_OBJ_TO_PNTS_SOBOL == RT_GEN_OBJ_PNTS_SOBOL,
	      "Sampling flags must agree across the two APIs");

int
analyze_obj_to_pnts(struct rt_pnts_internal *rpnts, fastf_t *avg_thickness, struct db_i *dbip,
       const char *obj, struct bn_tol *tol, int flags, int max_pnts, int max_time, int verbosity)
{
    return rt_gen_obj_pnts(rpnts, avg_thickness, dbip, obj, tol, flags,
			   max_pnts, max_time, verbosity);
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8

