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


static const point_t sphere_center = {5.0, 0.0, 0.0};
static const fastf_t sphere_radius = 4.0;
static const fastf_t cone_base_radius = 6.0;
static const fastf_t sample_spacing = 1.0;


static int
make_region(struct rt_wdb *wdbp, const char *name, const char *first,
	const char *second, int second_op)
{
    struct wmember members;

    BU_LIST_INIT(&members.l);
    if (!mk_addmember(first, &members.l, NULL, WMOP_UNION) ||
	!mk_addmember(second, &members.l, NULL, second_op)) {
	mk_freemembers(&members.l);
	return -1;
    }

    return mk_lcomb(wdbp, name, &members, 1, NULL, NULL, NULL, 0);
}


static int
make_test_geometry(struct db_i *dbip)
{
    struct rt_wdb *wdbp = wdb_dbopen(dbip, RT_WDB_TYPE_DB_INMEM);
    point_t cone_base = {0.0, 0.0, -5.0};
    point_t clipped_center = VINIT_ZERO;
    vect_t cone_height = {0.0, 0.0, 10.0};
    vect_t plane_normal = {1.0, 0.0, 0.0};

    if (!wdbp ||
	mk_trc_h(wdbp, "cone.s", cone_base, cone_height, cone_base_radius, sphere_radius) < 0 ||
	mk_sph(wdbp, "sphere.s", sphere_center, sphere_radius) < 0 ||
	mk_sph(wdbp, "clipped-sphere.s", clipped_center, sphere_radius) < 0 ||
	mk_half(wdbp, "half.s", plane_normal, 0.0) < 0 ||
	make_region(wdbp, "mixed.r", "cone.s", "sphere.s", WMOP_UNION) < 0 ||
	make_region(wdbp, "clipped.r", "clipped-sphere.s", "half.s", WMOP_INTERSECT) < 0)
	return -1;

    return 0;
}


static void
free_points(struct rt_pnts_internal *pnts)
{
    struct pnt_normal *head = (struct pnt_normal *)pnts->point;
    struct pnt_normal *point;

    while (BU_LIST_WHILE(point, pnt_normal, &head->l)) {
	BU_LIST_DEQUEUE(&point->l);
	bu_free(point, "sample point");
    }
    bu_free(head, "sample head");
    pnts->point = NULL;
}


static int
check_mixed_normals(struct db_i *dbip, int flags)
{
    struct bn_tol tol = BN_TOL_INIT_TOL;
    struct rt_pnts_internal pnts = {0};
    struct pnt_normal *head;
    struct pnt_normal *point;
    size_t checked = 0;
    size_t wrong = 0;

    tol.dist = sample_spacing;
    tol.dist_sq = tol.dist * tol.dist;
    if (rt_gen_obj_pnts(&pnts, NULL, dbip, "mixed.r", &tol, flags, 0, 0, 0) || !pnts.point) {
	bu_log("Could not sample mixed.r (flags %d)\n", flags);
	return 1;
    }

    head = (struct pnt_normal *)pnts.point;
    for (BU_LIST_FOR(point, pnt_normal, &head->l)) {
	/* Rays along +X enter the cone and leave through the sphere here. */
	if (point->v[X] > cone_base_radius + BN_TOL_DIST) {
	    vect_t expected;

	    VSUB2(expected, point->v, sphere_center);
	    VSCALE(expected, expected, 1.0 / sphere_radius);
	    if (!VNEAR_EQUAL(expected, point->n, tol.perp))
		wrong++;
	    checked++;
	}
    }
    free_points(&pnts);

    if (!checked || wrong) {
	bu_log("mixed.r (flags %d) had %zu wrong sphere normals in %zu samples\n",
		flags, wrong, checked);
	return 1;
    }

    return 0;
}


static int
check_halfspace_boundary(struct db_i *dbip, int flags)
{
    struct bn_tol tol = BN_TOL_INIT_TOL;
    struct rt_pnts_internal pnts = {0};
    struct pnt_normal *head;
    struct pnt_normal *point;
    vect_t expected = {1.0, 0.0, 0.0};
    size_t checked = 0;
    size_t wrong = 0;

    tol.dist = sample_spacing;
    tol.dist_sq = tol.dist * tol.dist;
    if (rt_gen_obj_pnts(&pnts, NULL, dbip, "clipped.r", &tol, flags, 0, 0, 0) || !pnts.point) {
	bu_log("Could not sample clipped.r (flags %d)\n", flags);
	return 1;
    }

    head = (struct pnt_normal *)pnts.point;
    for (BU_LIST_FOR(point, pnt_normal, &head->l)) {
	fastf_t radial_sq = point->v[Y] * point->v[Y] + point->v[Z] * point->v[Z];
	fastf_t interior_radius = sphere_radius - sample_spacing;

	if (NEAR_ZERO(point->v[X], BN_TOL_DIST) &&
	    radial_sq < interior_radius * interior_radius) {
	    if (!VNEAR_EQUAL(expected, point->n, tol.perp))
		wrong++;
	    checked++;
	}
    }
    free_points(&pnts);

    if (!checked || wrong) {
	bu_log("clipped.r (flags %d) had %zu wrong plane normals in %zu samples\n",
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

    if (make_test_geometry(dbip) < 0) {
	bu_log("Could not create point sampling test geometry\n");
    } else {
	ret = check_mixed_normals(dbip, RT_GEN_OBJ_PNTS_GRID);
	ret |= check_mixed_normals(dbip, RT_GEN_OBJ_PNTS_GRID | RT_GEN_OBJ_PNTS_SURF);
	ret |= check_halfspace_boundary(dbip, RT_GEN_OBJ_PNTS_GRID);
	ret |= check_halfspace_boundary(dbip, RT_GEN_OBJ_PNTS_GRID | RT_GEN_OBJ_PNTS_SURF);
    }

    db_close(dbip);
    return ret;
}
