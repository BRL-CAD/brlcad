/*                 C O P L A N A R _ C U T . C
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

#include <math.h>
#include "bu/app.h"
#include "bu/log.h"
#include "vmath.h"
#include "nmg.h"

int
main(int UNUSED(argc), char **argv)
{
    const struct bn_tol tol = BN_TOL_INIT_TOL;
    struct bu_list vlfree = BU_LIST_INIT_ZERO;
    struct model *m = nmg_mmr();
    struct nmgregion *r = BU_LIST_FIRST(nmgregion, &m->r_hd);
    struct shell *s1 = nmg_msv(r);
    struct shell *s2 = nmg_msv(r);
    struct faceuse *fu1, *fu2;
    struct loopuse *lu_outer;
    struct vertex *verts_outer[4] = {NULL, NULL, NULL, NULL};
    struct vertex **vt_outer[4];
    struct vertex *verts_hole[3] = {NULL, NULL, NULL};
    struct vertex *verts_cut[3] = {NULL, NULL, NULL};
    struct vertex **vt_cut[3];
    const point_t outer_pts[4] = {
	{0.0, 0.0, 0.0},
	{5.0, -5.0, 0.0},
	{10.0, 0.0, 0.0},
	{8.0, 0.0, 0.0}
    };
    const point_t hole_pts[3] = {
	{2.0, 0.0, 0.0},
	{6.0, 0.0, 0.0},
	{4.0, -1.0, 0.0}
    };
    const point_t cut_pts[3] = {
	{-1.0, 0.0, -1.0},
	{11.0, 0.0, -1.0},
	{5.0, 0.0, 5.0}
    };
    plane_t cut_pl = {0.0, 1.0, 0.0, 0.0};
    struct nmg_inter_struct is;
    struct bu_ptbl l1 = BU_PTBL_INIT_ZERO;
    struct bu_ptbl l2 = BU_PTBL_INIT_ZERO;
    int i;
    int ret = 0;

    bu_setprogname(argv[0]);
    BU_LIST_INIT(&vlfree);

    for (i = 0; i < 4; i++) {
	vt_outer[i] = &verts_outer[i];
    }
    fu1 = nmg_cmface(s1, vt_outer, 4);
    for (i = 0; i < 4; i++) {
	nmg_vertex_gv(verts_outer[i], outer_pts[i]);
    }
    if (nmg_calc_face_g(fu1, &vlfree)) {
	bu_log("Failed to compute face geometry\n");
	nmg_km(m);
	return 1;
    }

    lu_outer = BU_LIST_FIRST(loopuse, &fu1->lu_hd);

    /* Add a hole loop with a single collinear edge (2,0,0)->(6,0,0) on
     * y = 0 strictly inside the cut segment (0,0,0)->(10,0,0).  Its end
     * vertex (6,0,0) is only enlisted by the dists[1] branch.
     */
    fu1 = nmg_add_loop_to_face(s1, fu1, verts_hole, 3, OT_OPPOSITE);
    for (i = 0; i < 3; i++) {
	nmg_vertex_gv(verts_hole[i], hole_pts[i]);
    }

    for (i = 0; i < 3; i++) {
	vt_cut[i] = &verts_cut[i];
    }
    fu2 = nmg_cmface(s2, vt_cut, 3);
    for (i = 0; i < 3; i++) {
	nmg_vertex_gv(verts_cut[i], cut_pts[i]);
    }
    if (nmg_calc_face_g(fu2, &vlfree)) {
	bu_log("Failed to compute cutting face geometry\n");
	nmg_km(m);
	return 1;
    }

    nmg_rebound(m, &tol);

    memset(&is, 0, sizeof(is));
    is.magic = NMG_INTER_STRUCT_MAGIC;
    bu_ptbl_init(&l1, 16, "l1");
    bu_ptbl_init(&l2, 16, "l2");
    is.l1 = &l1;
    is.l2 = &l2;
    is.mag_len = 16;
    is.mag1 = (fastf_t *)bu_calloc(is.mag_len, sizeof(fastf_t), "mag1");
    is.mag2 = (fastf_t *)bu_calloc(is.mag_len, sizeof(fastf_t), "mag2");
    is.s1 = s1;
    is.s2 = s2;
    is.fu1 = fu1;
    is.fu2 = fu2;
    is.tol = tol;

    nmg_cut_lu_into_coplanar_and_non(lu_outer, cut_pl, &is, &vlfree);

    /* Before the fix, (6,0,0) is enlisted at len = 10.0 instead of
     * dist = 6.0, leaving it mis-ordered in is.l1 at 10.0.  Verify no
     * vertexuse at (6,0,0) is left enlisted at a bogus distance, and
     * that (6,0,0) is now connected along the cut line to (8,0,0) (the
     * next vertex along y = 0) rather than directly to (10,0,0).
     */
    for (size_t idx = 0; idx < BU_PTBL_LEN(is.l1); idx++) {
	const struct vertexuse *vu = (const struct vertexuse *)BU_PTBL_GET(is.l1, idx);
	if (VNEAR_EQUAL(vu->v_p->vg_p->coord, hole_pts[1], tol.dist) &&
	    !NEAR_EQUAL(is.mag1[idx], 6.0, tol.dist)) {
	    bu_log("Collinear edge end vertex (6,0,0) enlisted at dist=%g, expected 6.0\n",
		   is.mag1[idx]);
	    ret = 1;
	}
    }

    {
	const struct loopuse *lu;
	int found_6_to_8 = 0;
	for (BU_LIST_FOR(lu, loopuse, &fu1->lu_hd)) {
	    const struct edgeuse *eu;
	    if (BU_LIST_FIRST_MAGIC(&lu->down_hd) != NMG_EDGEUSE_MAGIC) {
		continue;
	    }
	    for (BU_LIST_FOR(eu, edgeuse, &lu->down_hd)) {
		const fastf_t *p1 = eu->vu_p->v_p->vg_p->coord;
		const fastf_t *p2 = eu->eumate_p->vu_p->v_p->vg_p->coord;
		if ((VNEAR_EQUAL(p1, hole_pts[1], tol.dist) &&
		     VNEAR_EQUAL(p2, outer_pts[3], tol.dist)) ||
		    (VNEAR_EQUAL(p1, outer_pts[3], tol.dist) &&
		     VNEAR_EQUAL(p2, hole_pts[1], tol.dist))) {
		    found_6_to_8 = 1;
		}
	    }
	}
	if (!found_6_to_8) {
	    bu_log("Expected cut edge between (6,0,0) and (8,0,0) on fu1\n");
	    ret = 1;
	}
    }

    bu_free(is.mag1, "mag1");
    bu_free(is.mag2, "mag2");
    bu_ptbl_free(&l1);
    bu_ptbl_free(&l2);
    nmg_km(m);

    return ret;
}

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * c-basic-offset: 4
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
