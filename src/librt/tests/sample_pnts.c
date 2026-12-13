/*                       S A M P L E _ P N T S . C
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

#include "bu/app.h"
#include "bu/log.h"
#include "raytrace.h"
#include "wdb.h"


static const point_t center = {5.0, 0.0, 0.0};
static const fastf_t radius = 4.0;
static const fastf_t base_radius = 6.0;

static int
make_region(struct db_i *dbip)
{
    struct rt_wdb *wdbp = wdb_dbopen(dbip, RT_WDB_TYPE_DB_INMEM);
    point_t base = {0.0, 0.0, -5.0};
    vect_t height = {0.0, 0.0, 10.0};
    struct wmember members;

    if (!wdbp || mk_trc_h(wdbp, "cone.s", base, height, base_radius, 4.0) < 0 ||
	mk_sph(wdbp, "sphere.s", center, radius) < 0)
	return -1;

    BU_LIST_INIT(&members.l);
    if (!mk_addmember("cone.s", &members.l, NULL, WMOP_UNION) ||
	!mk_addmember("sphere.s", &members.l, NULL, WMOP_UNION)) {
	mk_freemembers(&members.l);
	return -1;
    }
    return mk_lcomb(wdbp, "mixed.r", &members, 1, NULL, NULL, NULL, 0);
}


static int
check_normals(struct db_i *dbip, int flags)
{
    struct bn_tol tol = BN_TOL_INIT_TOL;
    struct rt_pnts_internal pnts = {0};
    struct pnt_normal *head, *pt;
    size_t checked = 0, wrong = 0;

    /* A one millimeter grid crosses the overlap in several rows. */
    tol.dist = 1.0;
    tol.dist_sq = tol.dist * tol.dist;
    if (rt_gen_obj_pnts(&pnts, NULL, dbip, "mixed.r", &tol, flags, 0, 0, 0) || !pnts.point) {
	bu_log("Could not sample mixed.r (flags %d)\n", flags);
	return 1;
    }

    head = (struct pnt_normal *)pnts.point;
    while (BU_LIST_WHILE(pt, pnt_normal, &head->l)) {
	/* Rays along +X can enter the cone and leave through the sphere.
	 * Beyond the cone's widest extent every normal must be radial. */
	if (pt->v[X] > base_radius + BN_TOL_DIST) {
	    vect_t expected;
	    VSUB2(expected, pt->v, center);
	    VSCALE(expected, expected, 1.0 / radius);
	    if (!VNEAR_EQUAL(expected, pt->n, tol.perp))
		wrong++;
	    checked++;
	}
	BU_LIST_DEQUEUE(&pt->l);
	bu_free(pt, "sample point");
    }
    bu_free(head, "sample head");
    if (!checked || wrong) {
	bu_log("mixed.r (flags %d) had %zu wrong sphere normals in %zu samples\n",
	       flags, wrong, checked);
	return 1;
    }
    return 0;
}


int
main(int UNUSED(argc), char **argv)
{
    struct db_i *dbip;
    int ret = 1;
    bu_setprogname(argv[0]);
    dbip = db_open_inmem();
    if (!dbip)
	return 1;
    if (make_region(dbip) < 0) {
	bu_log("Could not create mixed.r\n");
    } else {
	ret = check_normals(dbip, RT_GEN_OBJ_PNTS_GRID);
	ret |= check_normals(dbip, RT_GEN_OBJ_PNTS_GRID | RT_GEN_OBJ_PNTS_SURF);
    }
    db_close(dbip);
    return ret;
}
