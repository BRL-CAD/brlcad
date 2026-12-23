/*                      P L A N A R . C P P
 * BRL-CAD
 *
 * Copyright (c) 2020-2026 United States Government as represented by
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
/** @file planar.cpp
 *
 * Brief description
 *
 */

#include "common.h"

#include <vector>
#include <set>
#include <map>
#include <algorithm>
#include <utility>

#include "bu/log.h"
#include "bu/str.h"
#include "bu/malloc.h"
#include "bg/polygon.h"
#include "bg/tri_ray.h"
#include "bg/trimesh.h"
#include "brep/util.h"
#include "shape_recognition.h"


#define MAX_CNT_CONVEX_PLANE_TEST 15

// Check for plane intersection points that are inside/outside the
// arb.  If a set of three planes defines a point that is inside, those
// planes are part of the final arb.  Based on the arbn prep test.
void
convex_plane_usage(ON_SimpleArray<ON_Plane> *planes, int **pu)
{
    int *planes_used = (*pu);

    for (int i = 0; i < planes->Count()-2; i++) {
	for (int j = i + 1; j < planes->Count()-1; j++) {
	    // If normals are parallel, no intersection
	    if ((*planes)[i].Normal().IsParallelTo((*planes)[j].Normal(), 0.0005)) continue;
	    ON_Line l_plane;
	    ON_Intersect((*planes)[i], (*planes)[j], l_plane);
	    for (int k = j + 1; k < planes->Count(); k++) {
		if ((*planes)[k].Normal().IsPerpendicularTo(l_plane.Direction(), 0.0005)) continue;
		int not_used = 0;
		double l_param;
		ON_Plane p3 = (*planes)[k];
		ON_Intersect(l_plane, (*planes)[k], &l_param);
		ON_3dPoint p3d = l_plane.PointAt(l_param);
		/* See if point is outside arb */
		for (int m = 0; m < planes->Count(); m++) {
		    if (m == i || m == j || m == k) continue;
		    if (ON_DotProduct(p3d - (*planes)[m].origin, (*planes)[m].Normal()) > 0) {
			not_used = 1;
			break;
		    }
		}
		if (not_used) continue;
		planes_used[i]++;
		planes_used[j]++;
		planes_used[k]++;
	    }
	}
    }
}


int
triangulate_array(ON_2dPointArray &on2dpts, int *verts_map, int **ffaces, int loop_dir, int *rev_status)
{
    int num_faces = 0;

    if (!ffaces || !verts_map || on2dpts.Count() < 3)
	return 0;
    *ffaces = NULL;

    int *pt_ind = (int *)bu_calloc(on2dpts.Count(), sizeof(int), "pt_ind");
    point2d_t *verts2d = (point2d_t *)bu_calloc(on2dpts.Count(), sizeof(point2d_t), "bot verts");
    for (int i = 0; i < on2dpts.Count(); i++) {
	V2MOVE(verts2d[i], on2dpts[i]);
	pt_ind[i] = i;
    }

    int ccw = bg_polygon_direction(on2dpts.Count(), verts2d, pt_ind);

    if (loop_dir && ccw == loop_dir) {
	//bu_log("loop direction flipped - has consequences.\n");
	(*rev_status) = 1;
    }

    if (ccw == 0) {
	//bu_log("degenerate loop - skip\n");
	bu_free(verts2d, "free verts2d");
	bu_free(pt_ind, "free verts2d");
	return 0;
    }
    if (ccw == BG_CW) {
	for (int i = on2dpts.Count() - 1; i >= 0; i--) {
	    int d = on2dpts.Count() - 1 - i;
	    V2MOVE(verts2d[d], on2dpts[i]);
	}
	//bu_log("flip loop\n");
	std::vector<int> vert_map;
	for (int i = 0; i < on2dpts.Count(); i++) vert_map.push_back(verts_map[i]);
	std::reverse(vert_map.begin(), vert_map.end());
	for (int i = 0; i < on2dpts.Count(); i++) verts_map[i] = vert_map[i];
    }

    if (bg_poly_triangulate(ffaces, &num_faces, NULL, NULL, NULL, 0,
	    (const point2d_t *)verts2d, on2dpts.Count(), TRI_EAR_CLIPPING)) {
	if (*ffaces) {
	    bu_free(*ffaces, "failed polygon triangulation");
	    *ffaces = NULL;
	}
	bu_free(verts2d, "free verts2d");
	bu_free(pt_ind, "free verts2d");
	return 0;
    }

    // fix up vertex indices
    for (int i = 0; i < num_faces*3; i++) {
	int old_ind = (*ffaces)[i];
	(*ffaces)[i] = verts_map[old_ind];
    }

    bu_free(verts2d, "free verts2d");
    bu_free(pt_ind, "free verts2d");

    return num_faces;
}


// This shouldn't actually be needed if we don't have self intersecting islands...
int
triangulate_array_with_holes(ON_2dPointArray &on2dpts, int *verts_map, int loop_cnt, int *loop_starts, int **ffaces, const ON_Brep *UNUSED(brep))
{
    int ccw;
    int num_faces = 0;

    // Only use this to triangulate loops with holes.
    if (!ffaces || !verts_map || !loop_starts || loop_cnt <= 1 ||
	on2dpts.Count() < 3)
	return 0;
    *ffaces = NULL;

    point2d_t *verts2d = (point2d_t *)bu_calloc(on2dpts.Count(), sizeof(point2d_t), "bot verts");
    for (int i = 0; i < on2dpts.Count(); i++) {
	V2MOVE(verts2d[i], on2dpts[i]);
    }

    // Outer loop first
    size_t outer_npts = loop_starts[1] - loop_starts[0];
    int *outer_pt_ind = (int *)bu_calloc(outer_npts, sizeof(int), "pt_ind");
    for (unsigned int i = 0; i < outer_npts; i++) { outer_pt_ind[i] = i; }
    ccw = bg_polygon_direction(outer_npts, verts2d, outer_pt_ind);
    if (ccw == 0) {
	//bu_log("outer loop is degenerate - skip\n");
	bu_free(verts2d, "free verts2d");
	bu_free(outer_pt_ind, "free verts2d");
	return 0;
    }
    if (ccw == BG_CW) {
	for (int i = outer_npts - 1; i >= 0; i--) {
	    int d = outer_npts - 1 - i;
	    V2MOVE(verts2d[d], on2dpts[i]);
	}
	ccw = bg_polygon_direction(outer_npts, verts2d, outer_pt_ind);
	if (ccw == BG_CW) bu_log("huh?? loop ccw after flip??\n");
	std::vector<int> vert_map;
	for (unsigned int i = 0; i < outer_npts; i++) vert_map.push_back(verts_map[i]);
	std::reverse(vert_map.begin(), vert_map.end());
	for (unsigned int i = 0; i < outer_npts; i++) verts_map[i] = vert_map[i];
	//bu_log("flip outer loop\n");
    }

    // Now, holes
    std::vector<std::vector<int>> hole_indices;
    std::vector<size_t> hole_sizes;
    for (int i = 1; i < loop_cnt; i++) {
	size_t array_start = loop_starts[i];
	size_t array_end = (i == loop_cnt - 1) ? on2dpts.Count() : loop_starts[i + 1];
	if (array_end <= array_start || array_end > (size_t)on2dpts.Count()) {
	    bu_free(verts2d, "free verts2d");
	    bu_free(outer_pt_ind, "free outer point indices");
	    return 0;
	}
	size_t nhole_pts = array_end - array_start;
	std::vector<int> hole(nhole_pts);
	for (size_t j = 0; j < nhole_pts; j++)
	    hole[j] = (int)(array_start + j);
	ccw = bg_polygon_direction(nhole_pts, verts2d, hole.data());
	if (ccw == 0) {
	    bu_free(verts2d, "free verts2d");
	    bu_free(outer_pt_ind, "free outer point indices");
	    return 0;
	}
	if (ccw == BG_CCW) {
	    for (size_t j = array_end; j-- > array_start;) {
		int d = array_end - 1 - j;
		V2MOVE(verts2d[array_start + d], on2dpts[j]);
	    }
	    std::vector<int> vert_map;
	    for (unsigned int j = array_start; j < array_end ; j++) vert_map.push_back(verts_map[j]);
	    std::reverse(vert_map.begin(), vert_map.end());
	    for (size_t j = 0; j < array_end - array_start; j++)
		verts_map[array_start + j] = vert_map[j];

	    //bu_log("flip inner loop\n");
	}
	hole_indices.push_back(std::move(hole));
	hole_sizes.push_back(nhole_pts);
    }

    std::vector<const int *> holes;
    for (const std::vector<int> &hole : hole_indices)
	holes.push_back(hole.data());

    if (bg_nested_poly_triangulate(ffaces, &num_faces, NULL, NULL,
	    outer_pt_ind, outer_npts, holes.data(), hole_sizes.data(),
	    holes.size(),
	    NULL, 0, (const point2d_t *)verts2d, on2dpts.Count(),
	    TRI_EAR_CLIPPING)) {
	if (*ffaces) {
	    bu_free(*ffaces, "failed nested polygon triangulation");
	    *ffaces = NULL;
	}
	num_faces = 0;
    }

    // fix up vertex indices
    for (int i = 0; i < num_faces*3; i++) {
	int old_ind = (*ffaces)[i];
	(*ffaces)[i] = verts_map[old_ind];
    }

    bu_free(verts2d, "free verts2d");
    bu_free(outer_pt_ind, "free outer point indices");

    return num_faces;
}


/* TODO -rename to planar_polygon_tri */
static bool
append_loop_vertices(const ON_Brep *brep, const ON_BrepLoop *loop,
    const std::set<int> &ignored_verts, ON_2dPointArray &points,
    std::vector<int> &vertex_indices)
{
    if (!brep || !loop)
	return false;

    const int point_start = points.Count();
    for (int trim_pos = 0; trim_pos < loop->m_ti.Count(); ++trim_pos) {
	const int trim_index = loop->m_ti[trim_pos];
	if (trim_index < 0 || trim_index >= brep->m_T.Count())
	    return false;

	const ON_BrepTrim &trim = brep->m_T[trim_index];
	/* Singular trims collapse to one 3D vertex and intentionally have no
	 * edge.  They add no boundary segment to the polygon. */
	if (trim.m_type == ON_BrepTrim::singular)
	    continue;

	const int vertex_index = trim.m_vi[1];
	if (vertex_index < 0 || vertex_index >= brep->m_V.Count())
	    return false;
	if (ignored_verts.find(vertex_index) != ignored_verts.end())
	    continue;

	const ON_Curve *trim_curve = trim.TrimCurveOf();
	if (!trim_curve)
	    return false;
	const ON_2dPoint point = trim_curve->PointAt(trim_curve->Domain().Max());
	if (!point.IsValid())
	    return false;

	points.Append(point);
	vertex_indices.push_back(vertex_index);
    }

    return points.Count() - point_start >= 3;
}


int
subbrep_polygon_tri(struct bu_vls *UNUSED(msgs), struct subbrep_island_data *data, int *loops, int loop_cnt, int *rev_status, int **ffaces)
{
    if (ffaces)
	*ffaces = NULL;
    if (rev_status)
	*rev_status = 0;

    if (!data || !data->brep || !loops || loop_cnt < 1 || !rev_status ||
	!ffaces)
	return 0;

    const ON_Brep *brep = data->brep;
    int num_faces = 0;

    // Get ignored vertices reported from shoal building - this is where they'll matter
    std::set<int> ignored_verts;
    array_to_set(&ignored_verts, data->null_verts, data->null_vert_cnt);

    /* Only one loop is easier */
    if (loop_cnt == 1) {
	if (loops[0] < 0 || loops[0] >= brep->m_L.Count())
	    return 0;

	ON_2dPointArray on2dpts;
	const ON_BrepLoop *b_loop = &(brep->m_L[loops[0]]);
	int loop_dir = 0;

	/* Trim vertex 1 is the endpoint in loop order, independent of the
	 * underlying edge direction.  Pairing it with the 2D trim endpoint
	 * gives libbg indices that map directly back to BRep vertices. */
	std::vector<int> vert_array;
	if (!append_loop_vertices(brep, b_loop, ignored_verts, on2dpts,
		vert_array))
	    return 0;
	if ((int)vert_array.size() < b_loop->m_ti.Count())
	    loop_dir = brep->LoopDirection(*b_loop);

	int *vert_map = (int *)bu_calloc(vert_array.size(), sizeof(int), "vertex map");
	for (unsigned int i = 0; i < vert_array.size(); i++) {
	    vert_map[i] = vert_array[i];
	}

	num_faces = triangulate_array(on2dpts, vert_map, ffaces, loop_dir, rev_status);
	bu_free(vert_map, "free vertex map");

    } else {

	/* We've got multiple loops - more complex setup since we need to define a polygon
	 * with holes.  This shouldn't happen if we're restricting ourselves to non-self-intersecting
	 * islands. */
	ON_2dPointArray on2dpts;
	std::vector<int> vert_array;
	// Ensure the outer loop is first
	std::vector<int> ordered_loops;
	std::set<int> input_loops;
	const ON_BrepFace *face = NULL;
	for (int i = 0; i < loop_cnt; ++i) {
	    if (loops[i] < 0 || loops[i] >= brep->m_L.Count())
		return 0;
	    const ON_BrepFace *loop_face = brep->m_L[loops[i]].Face();
	    if (!loop_face || (face && face != loop_face))
		return 0;
	    face = loop_face;
	    input_loops.insert(loops[i]);
	}
	const ON_BrepLoop *outer = face ? face->OuterLoop() : NULL;
	if (!outer || input_loops.find(outer->m_loop_index) == input_loops.end())
	    return 0;
	int outer_loop = outer->m_loop_index;
	ordered_loops.push_back(outer_loop);
	for (int i = 0; i < loop_cnt; i++) {
	    if (loops[i] != outer_loop)
		ordered_loops.push_back(loops[i]);
	}
	if ((int)ordered_loops.size() != loop_cnt)
	    return 0;

	std::vector<int> loop_starts(loop_cnt);
	for (int i = 0; i < loop_cnt; i++) {
	    const ON_BrepLoop *b_loop = &(brep->m_L[ordered_loops[i]]);
	    loop_starts[i] = on2dpts.Count();
	    if (!append_loop_vertices(brep, b_loop, ignored_verts, on2dpts,
		    vert_array))
		return 0;
	}

	int *vert_map = (int *)bu_calloc(vert_array.size(), sizeof(int), "vertex map");
	for (unsigned int i = 0; i < vert_array.size(); i++) {
	    vert_map[i] = vert_array[i];
	}

	num_faces = triangulate_array_with_holes(on2dpts, vert_map, loop_cnt,
	    loop_starts.data(), ffaces, brep);
	bu_free(vert_map, "free vertex map");
    }
    return num_faces;
}


// A shoal, unlike a planar face, may define it's bounding planar loop using
// data from multiple face loops.  For this situation we walk the edges, and if
// we hit a null vertex we need to use that vertex to find the next edge that
// is not null.  The opposite vertex is then checked - if it is also null, continue
// to the next non-null edge.  Otherwise, resume the loop building with that vertex.
//
// This will generate a loop using 3d points.  Next, project those points into the
// 2D implicit plane from the shoal. Check the new 2D loop to determine if it is
// counterclockwise - if not, reverse it.
int
shoal_polygon_tri(struct bu_vls *UNUSED(msgs), struct subbrep_shoal_data *data, int **ffaces)
{
    int num_faces;
    const ON_Brep *brep = data->i->brep;

    // polygon verts
    std::vector<int> polygon_verts;

    // Get the set of ignored edges
    std::set<int> ignored_edges;
    array_to_set(&ignored_edges, data->i->null_edges, data->i->null_edge_cnt);

    // Get the set of ignored verts
    std::set<int> ignored_verts;
    array_to_set(&ignored_verts, data->i->null_verts, data->i->null_vert_cnt);

    // Get the set of edges associated with the shoal's loops.
    std::set<int> faces;
    std::set<int> shoal_edges;
    std::set<int>::iterator se_it;
    for (int i = 0; i < data->shoal_loops_cnt; i++) {
	const ON_BrepLoop *loop = &(data->i->brep->m_L[data->shoal_loops[i]]);
	faces.insert(loop->Face()->m_face_index);
	for (int ti = 0; ti < loop->m_ti.Count(); ti++) {
	    const ON_BrepTrim *trim = &(brep->m_T[loop->m_ti[ti]]);
	    if (trim->m_ei < 0)
		continue;
	    const ON_BrepEdge *edge = &(brep->m_E[trim->m_ei]);
	    if (ignored_edges.find(edge->m_edge_index) == ignored_edges.end()) {
		shoal_edges.insert(edge->m_edge_index);
	    }
	}
    }

    // Find a suitable seed vert
    int seed_vert = -1;
    const ON_BrepEdge *first_edge = NULL;
    for (se_it = shoal_edges.begin(); se_it != shoal_edges.end(); se_it++) {
	first_edge = &(brep->m_E[(int)(*se_it)]);
	if (ignored_verts.find(first_edge->Vertex(0)->m_vertex_index) == ignored_verts.end()) {
	    seed_vert = first_edge->Vertex(0)->m_vertex_index;
	    break;
	}
	if (ignored_verts.find(first_edge->Vertex(1)->m_vertex_index) == ignored_verts.end()) {
	    seed_vert = first_edge->Vertex(1)->m_vertex_index;
	    break;
	}
    }

    // If we have the degenerate case, there is no triangulation.
    if (seed_vert == -1) return 0;

    polygon_verts.push_back(seed_vert);

    // Walk the edges collecting non-ignored verts.
    int curr_vert = -1;
    int curr_edge = -1;
    int prev_edge = -1;
    //bu_log("first edge: %d\n", first_edge->m_edge_index);
    while (first_edge && curr_edge != first_edge->m_edge_index && curr_vert != seed_vert) {
	// Once we're past the first edge, initialize our terminating condition if not already set.
	if (curr_edge == -1) curr_edge = first_edge->m_edge_index;
	if (curr_vert == -1) curr_vert = seed_vert;

	for (int i = 0; i < brep->m_V[curr_vert].m_ei.Count(); i++) {
	    const ON_BrepEdge *e = &(brep->m_E[brep->m_V[curr_vert].m_ei[i]]);
	    int ce = e->m_edge_index;
	    //bu_log("considering : %d\n", ce);
	    if (ce != curr_edge && ignored_edges.find(ce) == ignored_edges.end()) {
		int has_face_in_shoal = 0;
		for (int j = 0; j < e->m_ti.Count(); j++) {
		    const ON_BrepTrim *trim = &(brep->m_T[e->m_ti[j]]);
		    const ON_BrepFace *f = trim->Face();
		    if (faces.find(f->m_face_index) != faces.end()) {
			has_face_in_shoal = 1;
			break;
		    } else {
			//bu_log("face %d not in shoal\n", f->m_face_index);
		    }
		}
		if (has_face_in_shoal) {
		    // Have a viable edge - find our new vert.
		    //bu_log("  passed: %d\n", ce);
		    int nv = (e->Vertex(0)->m_vertex_index == curr_vert) ? e->Vertex(1)->m_vertex_index : e->Vertex(0)->m_vertex_index;
		    if (ignored_verts.find(nv) == ignored_verts.end()) {
			//bu_log("  next vert: %d\n", curr_vert);
			polygon_verts.push_back(nv);
		    }
		    curr_vert = nv;
		    prev_edge = curr_edge;
		    curr_edge = ce;
		    break;
		    //bu_log("  next edge: %d\n", curr_edge);
		}
	    }
	}
	if (curr_edge == prev_edge) {
	    bu_log("infinite loop?? - couldn't find next edge, fatal error\n");
	    return 0;
	}
    }
    // Don't double count the start/end vertex
    polygon_verts.pop_back();

    std::vector<int>::iterator v_it;
    for(v_it = polygon_verts.begin(); v_it != polygon_verts.end(); v_it++) {
	//bu_log("shoal vert found: %d\n", (int)*v_it);
    }

    // Have the verts - now we need 2d coordinates in the implicit plane
    ON_3dPoint imp_origin;
    ON_3dVector imp_normal;
    ON_VMOVE(imp_origin, data->params->implicit_plane_origin);
    ON_VMOVE(imp_normal, data->params->implicit_plane_normal);
    ON_Plane p(imp_origin, imp_normal);
    ON_3dVector xaxis = p.Xaxis();
    ON_3dVector yaxis = p.Yaxis();
    //bu_log("implicit origin: %f, %f, %f\n", p.Origin().x, p.Origin().y, p.Origin().z);
    //bu_log("implicit normal: %f, %f, %f\n", p.Normal().x, p.Normal().y, p.Normal().z);
    ON_2dPointArray on2dpts;
    for(v_it = polygon_verts.begin(); v_it != polygon_verts.end(); v_it++) {
	const ON_BrepVertex *v = &(brep->m_V[(int)*v_it]);
	ON_3dVector v3d = v->Point() - p.Origin();
	double xcoord = ON_DotProduct(v3d, xaxis);
	double ycoord = ON_DotProduct(v3d, yaxis);
	on2dpts.Append(ON_2dPoint(xcoord, ycoord));
	//bu_log("x, y: %f, %f\n", xcoord, ycoord);
    }

    if (polygon_verts.empty()) return 0;

    int *vert_map = (int *)bu_calloc(polygon_verts.size(), sizeof(int), "vertex map");
    for (unsigned int i = 0; i < polygon_verts.size(); i++) {
	vert_map[i] = polygon_verts[i];
    }

    num_faces = triangulate_array(on2dpts, vert_map, ffaces, 0, NULL);


    return num_faces;
}


/*
 * To determine if a polyhedron is inside or outside, we do a ray-based
 * test.  We will assume that determining the positive/negative status of one
 * face is sufficient - i.e., we will not check for flipped normals on faces.
 *
 1.  Construct a ray with a point outside the bounding box and
 *     a point on one of the faces (try to make sure the face normal is not
 *     close to perpendicular relative to the constructed ray.) Intersect this
 *     ray with all triangles in the BoT (unless BoTs regularly appear that are
 *     *far* larger than expected here, it's not worth building acceleration
 *     structures for a one time, one ray conversion process.
 * 2.  Count the intersections, and determine whether to test for an angle
 *     between the face normal and the ray of >ON_PI or <ON_PI.
 * 3.  Do the test as determined by #2.
 */

// How close to parallel will we tolerate before moving to another corner?
#define NPOLY_DOTP_TOL 0.01

int
negative_polygon(struct bu_vls *UNUSED(msgs), struct csg_object_params *data)
{

    /* Get bounding box from the vertices */
    ON_BoundingBox vert_bbox;
    ON_MinMaxInit(&vert_bbox.m_min, &vert_bbox.m_max);
    for (int i = 0; i < data->csg_vert_cnt; i++) {
	ON_3dPoint p;
	ON_VMOVE(p, data->csg_verts[i]);
	vert_bbox.Set(p, true);
    }

    /* Get normal from first triangle in array - TODO - fiddle with this to get the correct normal... */
    ON_3dPoint tp1, tp2, tp3;
    ON_VMOVE(tp1, data->csg_verts[data->csg_faces[0]]);
    ON_VMOVE(tp2, data->csg_verts[data->csg_faces[1]]);
    ON_VMOVE(tp3, data->csg_verts[data->csg_faces[2]]);
    ON_3dVector v1 = tp2 - tp1;
    ON_3dVector v2 = tp3 - tp1;
    ON_3dVector triangle_normal = ON_CrossProduct(v1, v2);
    if (!triangle_normal.Unitize())
	return 0;
    ON_3dPoint origin_pnt = (tp1 + tp2 + tp3) / 3;

    // Scale bounding box to make sure corners are away from the volume
    vert_bbox.m_min = vert_bbox.m_min * 1.1;
    vert_bbox.m_max = vert_bbox.m_max * 1.1;

    // Pick a ray direction
    ON_3dVector rdir;
    ON_3dPoint box_corners[8];
    vert_bbox.GetCorners(box_corners);
    int have_dir = 0;
    int corner = 0;
    double dotp;
    while (!have_dir && corner < 8) {
	rdir = box_corners[corner] - origin_pnt;
	dotp = ON_DotProduct(triangle_normal, rdir);
	(NEAR_ZERO(dotp, NPOLY_DOTP_TOL)) ? corner++ : have_dir = 1;
    }
    if (!have_dir) {
	bu_log("Error: NONE of the corners worked??\n");
	return 0;
    }
    point_t origin, dir;
    BN_VMOVE(origin, origin_pnt);
    BN_VMOVE(dir, rdir);

    // Test the ray against the triangle set
    int hit_cnt = 0;
    point_t p1, p2, p3, isect;
    ON_3dPointArray hit_pnts;
    for (int i = 0; i < data->csg_face_cnt; i++) {
	ON_3dPoint onp1, onp2, onp3, hit_pnt;
	VMOVE(p1, data->csg_verts[data->csg_faces[i*3+0]]);
	VMOVE(p2, data->csg_verts[data->csg_faces[i*3+1]]);
	VMOVE(p3, data->csg_verts[data->csg_faces[i*3+2]]);
	ON_VMOVE(onp1, p1);
	ON_VMOVE(onp2, p2);
	ON_VMOVE(onp3, p3);
	ON_Plane fplane(onp1, onp2, onp3);
	int is_hit = bg_isect_tri_ray(origin, dir, p1, p2, p3, &isect);
	ON_VMOVE(hit_pnt, isect);
	// Don't count the point on the ray origin
	if (hit_pnt.DistanceTo(origin_pnt) < 0.0001) is_hit = 0;
	if (is_hit) {
	    // No double-counting
	    for (int j = 0; j < hit_pnts.Count(); j++) {
		if (hit_pnts[j].DistanceTo(hit_pnt) < 0.001) is_hit = 0;
	    }
	    if (is_hit) {
		//bu_log("in hit_cnt%d.s sph %f %f %f 0.1\n", hit_pnts.Count()+1, isect[0], isect[1], isect[2]);
		hit_pnts.Append(hit_pnt);
	    }
	}
    }
    hit_cnt = hit_pnts.Count();
    //bu_log("hit count: %d\n", hit_cnt);
    //bu_log("dotp : %f\n", dotp);

    int io_state;
    // Final inside/outside determination
    if (hit_cnt % 2) {
	io_state = (dotp > 0) ? -1 : 1;
    } else {
	io_state = (dotp < 0) ? -1 : 1;
    }

    //bu_log("inside out state: %d\n", io_state);

    return io_state;
}


// Check for a hard-to-spot degenerate nucleus case that can crop up if we
// have an island with one child.
//
// Return 1 if degenerate, 0 otherwise
int
arbn_nucleus_degeneracy(struct subbrep_island_data *data, std::set<int> *planar_faces)
{
    const ON_Brep *brep = data->brep;
    if (BU_PTBL_LEN(data->island_children) == 1) {

	// Build the set of all arbn shoal planes
	ON_SimpleArray<ON_Plane> arbn_planes;
	for (size_t i = 0; i < BU_PTBL_LEN(data->island_children); i++) {
	    struct subbrep_shoal_data *d = (struct subbrep_shoal_data *)BU_PTBL_GET(data->island_children, i);
	    if (d->shoal_children) {
		for (size_t j = 0; j < BU_PTBL_LEN(d->shoal_children); j++) {
		    struct csg_object_params *c = (struct csg_object_params *)BU_PTBL_GET(d->shoal_children, j);
		    if (c->plane_cnt > 0) {
			for (size_t k = 0; k < c->plane_cnt; k++) {
			    ON_3dVector n;
			    n.x = c->planes[k][0];
			    n.y = c->planes[k][1];
			    n.z = c->planes[k][2];
			    ON_3dPoint o = n * c->planes[k][3];
			    ON_Plane ap(o, n);
			    arbn_planes.Append(ap);
			}
		    }
		}
	    }
	}
	if (arbn_planes.Count() > 0) {
	    // Check if the island planar faces are coplanar with one of the shoal
	    // arbn planes (if any).  If *all* the island planes are coplanar in
	    // that fashion, the nucleus is degenerate.
	    std::set<int> arbg_coplanar_faces;
	    std::set<int>::iterator p_it;
	    for (p_it = planar_faces->begin(); p_it != planar_faces->end(); p_it++) {
		const ON_BrepFace *face = &(brep->m_F[(int)*p_it]);
		ON_Plane p;
		face->SurfaceOf()->IsPlanar(&p, BREP_PLANAR_TOL);
		if (face->m_bRev) p.Flip();
		// Check for face coplanarity with shoal arbns.
		for (int i = 0; i < arbn_planes.Count(); i++) {
		    if (arbn_planes[i].Normal().IsParallelTo(p.Normal(), BREP_PLANAR_TOL)) {
			if (fabs(arbn_planes[i].DistanceTo(p.origin)) < BREP_PLANAR_TOL) {
			    arbg_coplanar_faces.insert(face->m_face_index);
			    //bu_log("found coplanar face: %d\n", face->m_face_index);
			    break;
			}
		    }
		}
	    }
	    if (arbg_coplanar_faces.size() == planar_faces->size()) return 1;
	}
    }

    return 0;
}


static std::pair<int, int>
triangle_edge(const int *vertices, size_t index)
{
    const int first = vertices[index];
    const int second = vertices[(index + 1) % 3];
    return {std::min(first, second), std::max(first, second)};
}

static void
report_nucleus_open_edges(struct bu_vls *msgs, const std::vector<int> &faces,
    const ON_Brep &brep)
{
    std::map<std::pair<int, int>, std::vector<size_t>> edge_faces;
    for (size_t triangle = 0; triangle < faces.size() / 3; ++triangle) {
	for (size_t edge = 0; edge < 3; ++edge)
	    edge_faces[triangle_edge(&faces[triangle * 3], edge)].push_back(triangle);
    }
    constexpr size_t diagnostic_limit = 16;
    size_t count = 0;
    for (const auto &entry : edge_faces) {
	if (entry.second.size() == 2 || ++count > diagnostic_limit)
	    continue;
	bu_vls_printf(msgs, "  nucleus edge V%d-V%d: %zu uses",
	    entry.first.first, entry.first.second, entry.second.size());
	for (size_t index = 0; index < std::min(entry.second.size(), diagnostic_limit); ++index) {
	    const int *triangle = &faces[entry.second[index] * 3];
	    bu_vls_printf(msgs, " (%d,%d,%d)", triangle[0], triangle[1], triangle[2]);
	}
	const int first = entry.first.first;
	const int second = entry.first.second;
	bool found = false;
	if (first >= 0 && first < brep.m_V.Count()) {
	    const auto &vertex = brep.m_V[first];
	    for (int index = 0; index < vertex.EdgeCount(); ++index) {
		const auto *edge = brep.Edge(vertex.m_ei[index]);
		if (!edge || (edge->m_vi[0] != second && edge->m_vi[1] != second))
		    continue;
		found = true;
		bu_vls_printf(msgs, "; source edge E%d faces", edge->m_edge_index);
		for (int trim = 0; trim < edge->TrimCount(); ++trim)
		    bu_vls_printf(msgs, " %d", edge->Trim(trim)->Face()->m_face_index);
	    }
	}
	if (!found)
	    bu_vls_printf(msgs, "; no direct source edge");
	bu_vls_printf(msgs, "\n");
    }
    if (count > diagnostic_limit)
	bu_vls_printf(msgs, "  %zu additional nonmanifold nucleus edges\n", count - diagnostic_limit);
}

bool
brep_csg_closed_triangle_mesh(const int *faces, size_t face_count,
    const ON_Brep *brep)
{
    if (!faces || face_count == 0)
	return false;

    std::map<std::pair<int, int>, size_t> edge_uses;
    for (size_t face_index = 0; face_index < face_count; ++face_index) {
	const size_t vertex_index = face_index * 3;
	const int vertices[] = {
	    faces[vertex_index], faces[vertex_index + 1],
	    faces[vertex_index + 2]
	};
	if (vertices[0] == vertices[1] || vertices[1] == vertices[2] ||
		vertices[2] == vertices[0])
	    return false;
	if (brep) {
	    for (size_t vertex_offset = 0; vertex_offset < 3;
		    ++vertex_offset)
		if (vertices[vertex_offset] < 0 ||
			vertices[vertex_offset] >= brep->m_V.Count())
		    return false;
	    const ON_3dPoint first = brep->m_V[vertices[0]].Point();
	    const ON_3dVector first_edge =
		brep->m_V[vertices[1]].Point() - first;
	    const ON_3dVector second_edge =
		brep->m_V[vertices[2]].Point() - first;
	    if (ON_CrossProduct(first_edge, second_edge).IsTiny(
		    ON_ZERO_TOLERANCE))
		return false;
	}
	for (size_t edge_index = 0; edge_index < 3; ++edge_index)
	    edge_uses[triangle_edge(vertices, edge_index)]++;
    }

    for (const auto &edge_use : edge_uses) {
	if (edge_use.second != 2)
	    return false;
    }
    return true;
}


bool
brep_csg_normalize_triangle_mesh(std::vector<int> *faces,
    const ON_Brep *brep)
{
    if (!faces || !brep || faces->empty() || faces->size() % 3)
	return false;

    std::vector<int> candidate(*faces);
    const size_t initial_face_count = candidate.size() / 3;
    for (size_t pass = 0; pass < initial_face_count; ++pass) {
	size_t degenerate_face = initial_face_count;
	int middle = -1;
	int endpoint[2] = {-1, -1};

	for (size_t face_index = 0; face_index < candidate.size() / 3;
		face_index++) {
	    const int *vertices = &candidate[3 * face_index];
	    for (size_t vertex_offset = 0; vertex_offset < 3;
		    vertex_offset++)
		if (vertices[vertex_offset] < 0 ||
			vertices[vertex_offset] >= brep->m_V.Count())
		    return false;

	    const ON_3dPoint origin = brep->m_V[vertices[0]].Point();
	    if (!ON_CrossProduct(brep->m_V[vertices[1]].Point() - origin,
		    brep->m_V[vertices[2]].Point() - origin).IsTiny(
		    ON_ZERO_TOLERANCE))
		continue;

	    for (size_t middle_offset = 0; middle_offset < 3;
		    middle_offset++) {
		const int first = vertices[(middle_offset + 1) % 3];
		const int second = vertices[(middle_offset + 2) % 3];
		const ON_3dPoint first_point = brep->m_V[first].Point();
		const ON_3dVector span = brep->m_V[second].Point() -
		    first_point;
		const double span_squared = span.LengthSquared();
		if (span_squared <= ON_ZERO_TOLERANCE * ON_ZERO_TOLERANCE)
		    continue;
		const ON_3dPoint middle_point =
		    brep->m_V[vertices[middle_offset]].Point();
		const double parameter = ON_DotProduct(middle_point -
		    first_point, span) / span_squared;
		if (parameter <= ON_ZERO_TOLERANCE ||
			parameter >= 1.0 - ON_ZERO_TOLERANCE)
		    continue;
		if (!(middle_point - (first_point + parameter * span)).IsTiny(
			ON_ZERO_TOLERANCE))
		    continue;

		degenerate_face = face_index;
		middle = vertices[middle_offset];
		endpoint[0] = first;
		endpoint[1] = second;
		break;
	    }
	    if (middle >= 0)
		break;
	    return false;
	}

	if (middle < 0) {
	    if (!brep_csg_closed_triangle_mesh(candidate.data(),
		    candidate.size() / 3, brep))
		return false;
	    /* Preserve the first retained source triangle and propagate its
	     * winding through the repaired shell.  negative_polygon() later
	     * identifies an inward shell and flips all faces before the positive
	     * primitive is created. */
	    if (bg_trimesh_sync(candidate.data(), candidate.data(),
		    candidate.size() / 3) < 0)
		return false;
	    std::vector<fastf_t> points(3 * brep->m_V.Count());
	    for (int vertex_index = 0; vertex_index < brep->m_V.Count();
		    vertex_index++) {
		const ON_3dPoint point = brep->m_V[vertex_index].Point();
		points[3 * vertex_index] = point.x;
		points[3 * vertex_index + 1] = point.y;
		points[3 * vertex_index + 2] = point.z;
	    }
	    if (bg_trimesh_solid2(brep->m_V.Count(), candidate.size() / 3,
		    points.data(), candidate.data(), NULL))
		return false;
	    faces->swap(candidate);
	    return true;
	}

	size_t neighbor_face = candidate.size() / 3;
	size_t neighbor_edge = 0;
	size_t neighbor_count = 0;
	for (size_t face_index = 0; face_index < candidate.size() / 3;
		face_index++) {
	    if (face_index == degenerate_face)
		continue;
	    const int *vertices = &candidate[3 * face_index];
	    for (size_t edge_offset = 0; edge_offset < 3; edge_offset++) {
		const int first = vertices[edge_offset];
		const int second = vertices[(edge_offset + 1) % 3];
		if (!((first == endpoint[0] && second == endpoint[1]) ||
			(first == endpoint[1] && second == endpoint[0])))
		    continue;
		neighbor_face = face_index;
		neighbor_edge = edge_offset;
		neighbor_count++;
	    }
	}
	if (neighbor_count != 1)
	    return false;

	const int edge_start = candidate[3 * neighbor_face + neighbor_edge];
	const int edge_end = candidate[3 * neighbor_face +
	    (neighbor_edge + 1) % 3];
	const int opposite = candidate[3 * neighbor_face +
	    (neighbor_edge + 2) % 3];
	if (opposite == middle)
	    return false;

	std::vector<int> normalized;
	normalized.reserve(candidate.size());
	for (size_t face_index = 0; face_index < candidate.size() / 3;
		face_index++) {
	    if (face_index == degenerate_face)
		continue;
	    if (face_index != neighbor_face) {
		normalized.insert(normalized.end(), candidate.begin() +
		    3 * face_index, candidate.begin() + 3 * face_index + 3);
		continue;
	    }
	    const int split_faces[] = {
		edge_start, middle, opposite,
		middle, edge_end, opposite
	    };
	    normalized.insert(normalized.end(), split_faces, split_faces + 6);
	}
	candidate.swap(normalized);
    }

    return false;
}


int
island_nucleus(struct bu_vls *msgs, struct subbrep_island_data *data)
{
    bool negative_nucleus = false;
    int convex_polyhedron = 1;
    int parallel_planes = 0;
    int curr_vert = 0;
    ON_Plane seed_plane;
    std::map<int, int> vert_map;
    std::vector<int> all_faces;
    std::set<int> all_used_verts;
    std::set<int>::iterator auv_it;

    const ON_Brep *brep = data->brep;
    std::set<int> island_loops;
    array_to_set(&island_loops, data->island_loops, data->island_loops_cnt);

    // Accumulate per face triangle information
    std::vector< int * > face_arrays;
    std::vector< int > face_cnts;

    // Collect the set of all planes for convexity testing - if convex, we'll use an arbn
    // instead of a triangle mesh
    ON_SimpleArray<ON_Plane> planes;

    // For this step, loops alone are not enough.  It's quite possible to have
    // an island containing a face with both inner and outer loops, so we need
    // the set of planar faces and for each face the set of loops in the
    // island.
    std::set<int> planar_faces;
    std::set<int>::iterator p_it;
    for (int i = 0; i < data->island_loops_cnt; i++) {
	const ON_BrepLoop *loop = &(brep->m_L[data->island_loops[i]]);
	const ON_BrepFace *face = loop->Face();
	surface_t surface_type = ((surface_t *)data->face_surface_types)[face->m_face_index];
	if (surface_type == SURFACE_PLANE) {
	    planar_faces.insert(face->m_face_index);
	}
    }

    // Start out by checking for a single shoal island with all planar faces
    // accounted for by the shoal - in that situation, no polyhedron nucleus is
    // needed.
    if (arbn_nucleus_degeneracy(data, &planar_faces)) goto degenerate;

    // First, deal with planar faces
    for (p_it = planar_faces.begin(); p_it != planar_faces.end(); p_it++) {
	std::vector<int> active_loops;
	const ON_BrepFace *face = &(brep->m_F[(int)*p_it]);
	ON_Plane face_plane;
	face->SurfaceOf()->IsPlanar(&face_plane, BREP_PLANAR_TOL);
	for (int loop_offset = 0; loop_offset < face->LoopCount(); ++loop_offset)
	    if (island_loops.count(face->m_li[loop_offset]))
		active_loops.push_back(face->m_li[loop_offset]);
	const bool cap = !island_loops.count(face->OuterLoop()->m_loop_index);
	const size_t group_count = cap ? active_loops.size() : 1;
	const int loop_count = cap ? 1 : static_cast<int>(active_loops.size());
	bool have_plane = false;
	for (size_t group = 0; group < group_count; ++group) {
	    int *faces = NULL;
	    int loop_rev = 0;
	    const int face_count = subbrep_polygon_tri(msgs, data,
		active_loops.data() + group, loop_count, &loop_rev, &faces);
	    negative_nucleus |= loop_rev != 0;
	    if (face_count <= 0)
		continue;
	    const bool reverse = face->m_bRev ^ (loop_rev != 0) ^ cap;
	    if (reverse)
		for (int index = 0; index < face_count; ++index)
		    std::swap(faces[index * 3 + 1], faces[index * 3 + 2]);
	    face_cnts.push_back(face_count);
	    face_arrays.push_back(faces);
	    if (!have_plane) {
		if (reverse)
		    face_plane.Flip();
		planes.Append(face_plane);
		have_plane = true;
	    }
	}
    }
    // Second, deal with non-planar shoals.
    for (size_t i = 0; i < BU_PTBL_LEN(data->island_children); i++) {
	struct subbrep_shoal_data *d = (struct subbrep_shoal_data *)BU_PTBL_GET(data->island_children, i);
	if (d->params->have_implicit_plane) {
	    int *faces;
	    int face_cnt = shoal_polygon_tri(msgs, d, &faces);
	    // If the face is not degenerate in the nucleus, record it.
	    if (face_cnt > 0) {
		face_cnts.push_back(face_cnt);
		face_arrays.push_back(faces);
		ON_3dPoint o;
		ON_3dVector n;
		ON_VMOVE(o, d->params->implicit_plane_origin);
		ON_VMOVE(n, d->params->implicit_plane_normal);
		ON_Plane p(o, n);

		if (d->params->bool_op == '-') p.Flip();

		planes.Append(p);
	    }
	}
    }
    if (planes.Count() < 4) {
	for (int *face_array : face_arrays)
	    bu_free(face_array, "degenerate planar nucleus face array");
	goto degenerate;
    }

    // Third, generate compact vertex list for csg params and create the final
    // vertex array for the w
    for (unsigned int i = 0; i < face_arrays.size(); i++) {
	int *fa = face_arrays[i];
	int fc = face_cnts[i];
	for (int j = 0; j < fc*3; j++) all_used_verts.insert(fa[j]);
	for (int j = 0; j < fc*3; j++) all_faces.push_back(fa[j]);
	bu_free(fa, "planar nucleus face array");
    }
    if (!brep_csg_closed_triangle_mesh(all_faces.data(),
	    all_faces.size() / 3, brep) &&
	    !brep_csg_normalize_triangle_mesh(&all_faces, brep)) {
	if (msgs) {
	    bu_vls_printf(msgs, "Planar nucleus is not a closed two-manifold; "
		"retaining exact island BRep\n");
	    report_nucleus_open_edges(msgs, all_faces, *brep);
	    for (size_t child_index = 0;
		    child_index < BU_PTBL_LEN(data->island_children);
		    ++child_index) {
		const struct subbrep_shoal_data *child =
		    (const struct subbrep_shoal_data *)BU_PTBL_GET(
			data->island_children, child_index);
		if (!child->local_brep)
		    continue;
		bu_vls_printf(msgs, "  residual shoal %d: %d faces, loops",
		    child->shoal_id, child->local_brep->m_F.Count());
		for (int loop_offset = 0;
			loop_offset < child->shoal_loops_cnt; ++loop_offset)
		    bu_vls_printf(msgs, " %d", child->shoal_loops[loop_offset]);
		bu_vls_printf(msgs, "\n");
	    }
	}
	return 0;
    }
    // Allocate and initialize nucleus
    BU_GET(data->nucleus, struct subbrep_shoal_data);
    subbrep_shoal_init(data->nucleus, data);
    data->nucleus->params->csg_id = (*(data->obj_cnt))++;
    data->nucleus->params->csg_type = PLANAR_VOLUME;
    data->nucleus->shoal_id = data->nucleus->params->csg_id;
    data->nucleus->shoal_type = PLANAR_VOLUME;

    // The nucleus shoal in this configuration will have the same
    // number of loops in play as the island itself.
    data->nucleus->shoal_loops_cnt = data->island_loops_cnt;
    data->nucleus->shoal_loops = (int *)bu_calloc(data->island_loops_cnt, sizeof(int), "shoal loops");
    for (int m = 0; m != data->island_loops_cnt; m++) {
	data->nucleus->shoal_loops[m] = data->island_loops[m];
    }

    // Assign the verts and faces to the csg parameters structure
    data->nucleus->params->csg_verts = (point_t *)bu_calloc(all_used_verts.size(), sizeof(point_t), "final verts array");
    data->nucleus->params->csg_vert_cnt = all_used_verts.size();
    data->nucleus->params->csg_faces = (int *)bu_calloc(all_faces.size(), sizeof(int), "final faces array");
    data->nucleus->params->csg_face_cnt = all_faces.size() / 3;
    curr_vert = 0;
    for (auv_it = all_used_verts.begin(); auv_it != all_used_verts.end(); auv_it++) {
	ON_3dPoint vp = brep->m_V[(int)(*auv_it)].Point();
	BN_VMOVE(data->nucleus->params->csg_verts[curr_vert], vp);
	vert_map.insert(std::pair<int, int>((int)*auv_it, curr_vert));
	curr_vert++;
    }
    for (unsigned int i = 0; i < all_faces.size(); i++) {
	data->nucleus->params->csg_faces[i] = vert_map.find(all_faces[i])->second;
    }
    // Check whether the polyhedron nucleus is degenerate
    seed_plane = planes[0];
    parallel_planes++;
    for (int i = 1; i < planes.Count(); i++) {
	if (planes[i].Normal().IsParallelTo(seed_plane.Normal(), VUNITIZE_TOL)) parallel_planes++;
    }
    if (parallel_planes == planes.Count()) goto degenerate;


    // Test for a negative polyhedron - if negative, handle accordingly
    const int polygon_sign = negative_polygon(msgs, data->nucleus->params);
    if (!polygon_sign) {
	subbrep_shoal_free(data->nucleus);
	BU_PUT(data->nucleus, struct subbrep_shoal_data);
	data->nucleus = NULL;
	return 0;
    }
    if (polygon_sign == -1) {
	data->nucleus->params->negative = -1;
	data->nucleus->params->bool_op = '-';
	// Flip triangles and planes so the resulting BoT/arbn is a positive
	// shape.  All csg params need to describe positive shapes for
	// primitive creation - their "negative" flag preserves their original
	// role per their original B-Rep face normals
	for (int i = 0; i < data->nucleus->params->csg_face_cnt; i++) {
	    int tmp = data->nucleus->params->csg_faces[i*3+1];
	    data->nucleus->params->csg_faces[i*3+1] = data->nucleus->params->csg_faces[i*3+2];
	    data->nucleus->params->csg_faces[i*3+2] = tmp;
	}
	for (int i = 0; i < planes.Count(); i++) {
	    planes[i].Flip();
	}
    } else {
	data->nucleus->params->negative = 1;
	data->nucleus->params->bool_op = 'u';
    }


    // Test for a convex polyhedron. This can be an expensive test, so only do
    // it for a small number of planes
    if (planes.Count() < MAX_CNT_CONVEX_PLANE_TEST) {
	int *planes_used = (int *)bu_calloc(planes.Count(), sizeof(int), "usage flags");
	convex_plane_usage(&planes, &planes_used);
	for (int i = 0; i < planes.Count(); i++) {
	    if (planes_used[i] == 0) {
		convex_polyhedron = 0;
		break;
	    }
	}
	bu_free(planes_used, "free used array");
    } else {
	convex_polyhedron = 0;
    }

    // If the planes can form an arbn, we still need to make sure that none of the known vertices
    // from the planar faces are trimmed away by any of the arbn planes
    if (convex_polyhedron) {
	for (int v = 0; v < data->nucleus->params->csg_vert_cnt; v++) {
	    ON_3dPoint p3d;
	    ON_VMOVE(p3d, data->nucleus->params->csg_verts[v]);
	    /* See if point is outside arb */
	    for (int m = 0; m < planes.Count(); m++) {
		double dotp = ON_DotProduct(p3d - planes[m].origin, planes[m].Normal());
		if (dotp > 0 && !NEAR_ZERO(dotp, VUNITIZE_TOL)) {
		    convex_polyhedron = 0;
		    break;
		}
	    }
	    if (!convex_polyhedron) break;
	}
    }

    if (convex_polyhedron) {
	// If we do in fact have a convex polyhedron, we can create an arbn
	// instead of a BoT for this nucleus shape
	data->nucleus->params->csg_type = ARBN;
	data->nucleus->shoal_type = ARBN;
	data->nucleus->params->plane_cnt = planes.Count();
	data->nucleus->params->planes = (plane_t *)bu_calloc(planes.Count(), sizeof(plane_t), "planes");
	for (int i = 0; i < planes.Count(); i++) {
	    ON_Plane p = planes[i];
	    double d = p.DistanceTo(ON_3dPoint(0, 0, 0));
	    data->nucleus->params->planes[i][0] = p.Normal().x;
	    data->nucleus->params->planes[i][1] = p.Normal().y;
	    data->nucleus->params->planes[i][2] = p.Normal().z;
	    data->nucleus->params->planes[i][3] = -1 * d;
	}
    } else {
	// Otherwise, confirm as BoT
	data->nucleus->params->csg_type = PLANAR_VOLUME;
    }

    // There is one final wrinkle.  It is possible for a polyhedron nucleus to
    // be volumetrically inside a shoal (shape + arbn).  In this situation, the
    // nucleus is subtracted from the shoal shape.
    if (negative_nucleus) {
	//bu_log("flip nucleus and child\n");
	if (BU_PTBL_LEN(data->island_children) != 1) {
	    bu_log("huh? flipped loops and child count != 1?\n");
	} else {
	    struct subbrep_shoal_data *tmp_n = data->nucleus;
	    struct subbrep_shoal_data *d = (struct subbrep_shoal_data *)BU_PTBL_GET(data->island_children, 0);
	    data->nucleus = d;
	    bu_ptbl_rm(data->island_children, (long *)d);
	    bu_ptbl_ins(data->island_children, (long *)tmp_n);
	}
    }

    return 1;

degenerate:
    // If the polyhedron nucleus is degenerate, one of the shoals is the nucleus.
    //
    // First, check whether the shoal negative/positive flags are the same.
    if (BU_PTBL_LEN(data->island_children) == 0) {
	if (data->nucleus) {
	    subbrep_shoal_free(data->nucleus);
	    BU_PUT(data->nucleus, struct subbrep_shoal_data);
	    data->nucleus = NULL;
	}
	return 0;
    }
    int shoal_same_status = 1;
    struct subbrep_shoal_data *cn = (struct subbrep_shoal_data *)BU_PTBL_GET(data->island_children, 0);
    for (size_t i = 1; i < BU_PTBL_LEN(data->island_children); i++) {
	struct subbrep_shoal_data *d = (struct subbrep_shoal_data *)BU_PTBL_GET(data->island_children, i);
	if (cn->params->negative != d->params->negative) shoal_same_status = 0;
    }
    if (shoal_same_status) {
	// If they all are the same, then any of them may serve as the
	// nucleus and whether the nucleus is negative be based on the
	// negative shape status of the shoal.  The island's children
	// will be unioned.
	//bu_log("shoal negative status is uniform\n");
	subbrep_shoal_free(data->nucleus);
	data->nucleus = cn;
	bu_ptbl_rm(data->island_children, (long *)cn);
    } else {
	// If we get here and we've got more than two shoals, we don't currently
	// handle it
	if (BU_PTBL_LEN(data->island_children) != 2) return 0;
	struct subbrep_shoal_data *s1 = (struct subbrep_shoal_data *)BU_PTBL_GET(data->island_children, 0);
	struct subbrep_shoal_data *s2 = (struct subbrep_shoal_data *)BU_PTBL_GET(data->island_children, 1);
	volume_t s1t = (volume_t)s1->params->csg_type;
	volume_t s2t = (volume_t)s2->params->csg_type;

	if (s1->shoal_type == COMB || s2->shoal_type == COMB) {
	    cn = (s1->params->negative == -1) ? s1 : s2;
	    struct subbrep_shoal_data *child = (cn == s1) ? s2 : s1;
	    child->params->negative = cn->params->negative;
	    child->params->bool_op = cn->params->bool_op;
	    subbrep_shoal_free(data->nucleus);
	    data->nucleus = cn;
	    bu_ptbl_rm(data->island_children, (long *)cn);
	    return 1;
	}

	// If we've got shoals with different boolean status, then we have
	// to decide which shape is "inside" the other to make a call.  If
	// two cylinders the smaller radius is the new nucleus, for
	// example. cyl/cone is also possible - any others? sph/cyl with
	// sph as end cap will be degenerate...  Need to give this some
	// thought, but suspect a general solution isn't possible unless
	// based on raytracing.  For the time being, use type
	// specific rules.  Probably need to break this bit out into
	// separate functions/routines.

	if ((s1t == CYLINDER && s2t == CYLINDER)) {
	    double r1 = s1->params->radius;
	    double r2 = s2->params->radius;
	    struct subbrep_shoal_data *smaller = (r1 < r2) ? s1 : s2;
	    struct subbrep_shoal_data *larger = (r1 > r2) ? s1 : s2;
	    cn = (larger->params->half_cyl != 1) ? larger : smaller;
	    subbrep_shoal_free(data->nucleus);
	    data->nucleus = cn;
	    bu_ptbl_rm(data->island_children, (long *)cn);
	    return 1;
	}

	if ((s1t == CYLINDER && s2t == TORUS) || (s1t == TORUS && s2t == CYLINDER)) {
	    cn = (s1->params->negative == -1) ? s1 : s2;
	    struct subbrep_shoal_data *child = (cn == s1) ? s2 : s1;
	    child->params->negative = cn->params->negative;
	    child->params->bool_op = cn->params->bool_op;
	    subbrep_shoal_free(data->nucleus);
	    data->nucleus = cn;
	    bu_ptbl_rm(data->island_children, (long *)cn);
	    return 1;
	}

	//TODO with sphere and cylinder/cone, might be able to check the normal of the
	//implicit face of the sphere against the normal of the cylinder's face that's
	//connected with the sphere...

	// Other option is to flag this island's shoals as all top-level
	// objects.  The subtractions and then the unions will be made
	// after all other csg logic has been built up.  Bad for locality
	// but may serve as a fall-back if nucleus resolution doesn't resolve...
	bu_log("\n\n\nshoals have different negative status - currently unhandled!\n\n\n");
    }


    return 1;
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
