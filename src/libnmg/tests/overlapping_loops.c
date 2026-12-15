/*             O V E R L A P P I N G _ L O O P S . C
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
#include "vmath.h"
#include "nmg.h"

static struct faceuse *
make_overlapping_face(struct model *m,
		      const point_t *outer_pts, int n_outer,
		      const point_t *inner_pts, int n_inner,
		      struct bu_list *vlfree,
		      const struct bn_tol *tol)
{
    struct nmgregion *r = BU_LIST_FIRST(nmgregion, &m->r_hd);
    struct shell *s = nmg_msv(r);
    struct faceuse *fu;
    struct vertex **verts_outer;
    struct vertex ***vt_outer;
    struct vertex **verts_inner;
    int i;

    verts_outer = (struct vertex **)bu_calloc((size_t)n_outer, sizeof(struct vertex *), "verts_outer");
    vt_outer = (struct vertex ***)bu_calloc((size_t)n_outer, sizeof(struct vertex **), "vt_outer");
    for (i = 0; i < n_outer; i++) {
	vt_outer[i] = &verts_outer[i];
    }
    fu = nmg_cmface(s, vt_outer, n_outer);
    for (i = 0; i < n_outer; i++) {
	nmg_vertex_gv(verts_outer[i], outer_pts[i]);
    }
    bu_free(vt_outer, "vt_outer");
    bu_free(verts_outer, "verts_outer");

    if (nmg_calc_face_g(fu, vlfree)) {
	return NULL;
    }

    verts_inner = (struct vertex **)bu_calloc((size_t)n_inner, sizeof(struct vertex *), "verts_inner");
    fu = nmg_add_loop_to_face(s, fu, verts_inner, n_inner, OT_OPPOSITE);
    for (i = 0; i < n_inner; i++) {
	nmg_vertex_gv(verts_inner[i], inner_pts[i]);
    }
    bu_free(verts_inner, "verts_inner");

    nmg_rebound(m, tol);

    return fu;
}

static int
loop_has_point(const struct loopuse *lu, const point_t pt, const struct bn_tol *tol)
{
    const struct edgeuse *eu;

    for (BU_LIST_FOR(eu, edgeuse, &lu->down_hd)) {
	if (VNEAR_EQUAL(eu->vu_p->v_p->vg_p->coord, pt, tol->dist)) {
	    return 1;
	}
    }
    return 0;
}

static int
count_loop_edges(const struct loopuse *lu)
{
    const struct edgeuse *eu;
    int count = 0;

    for (BU_LIST_FOR(eu, edgeuse, &lu->down_hd)) {
	count++;
    }
    return count;
}

static int
test_tjunction_outer_vertices_on_hole_edge(const struct bn_tol *tol)
{
    /* Outer trapezoid (CCW) whose right vertices (10,2,0) and (10,8,0)
     * lie strictly at the midpoints of the CW triangular hole's edges
     * (15,-1,0)->(5,5,0) and (5,5,0)->(15,11,0).  Every crossing is a
     * T-junction with 0 < dist[1] < 1 and dist[0] in {0, 1}.
     */
    const point_t outer_pts[4] = {
	{0.0, 0.0, 0.0},
	{10.0, 2.0, 0.0},
	{10.0, 8.0, 0.0},
	{0.0, 10.0, 0.0}
    };
    const point_t inner_pts[3] = {
	{5.0, 5.0, 0.0},
	{15.0, 11.0, 0.0},
	{15.0, -1.0, 0.0}
    };
    struct model *m = nmg_mmr();
    struct bu_list vlfree = BU_LIST_INIT_ZERO;
    struct faceuse *fu;
    struct loopuse *lu;
    int found_repaired_loop = 0;

    BU_LIST_INIT(&vlfree);
    fu = make_overlapping_face(m, outer_pts, 4, inner_pts, 3, &vlfree, tol);
    if (!fu) {
	bu_log("Failed to construct test face\n");
	nmg_km(m);
	return 1;
    }

    nmg_fix_overlapping_loops(fu->s_p, &vlfree, tol);

    /* After T-junction splitting on lu2 at (10,2,0) and (10,8,0), the
     * repaired OT_SAME loop must trace the 5-vertex notched boundary:
     * (0,0)->(10,2)->(5,5)->(10,8)->(0,10).
     */
    for (BU_LIST_FOR(lu, loopuse, &fu->lu_hd)) {
	if (lu->orientation != OT_SAME) {
	    continue;
	}
	if (count_loop_edges(lu) == 5 &&
	    loop_has_point(lu, outer_pts[0], tol) &&
	    loop_has_point(lu, outer_pts[1], tol) &&
	    loop_has_point(lu, inner_pts[0], tol) &&
	    loop_has_point(lu, outer_pts[2], tol) &&
	    loop_has_point(lu, outer_pts[3], tol)) {
	    found_repaired_loop = 1;
	    break;
	}
    }

    nmg_km(m);

    if (!found_repaired_loop) {
	bu_log("Expected repaired 5-edge OT_SAME loop with notched vertex (5,5,0) after T-junction split\n");
	return 1;
    }
    return 0;
}

int
main(int UNUSED(argc), char **argv)
{
    const struct bn_tol tol = BN_TOL_INIT_TOL;
    int ret = 0;

    bu_setprogname(argv[0]);

    ret |= test_tjunction_outer_vertices_on_hole_edge(&tol);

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
