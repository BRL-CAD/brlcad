/*                    P I P E L I N E . C P P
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
/** @file pipeline.cpp
 *
 * Brief description
 *
 */

#include "common.h"

#include <set>
#include <map>
#include <limits>

#include "bu/log.h"
#include "bu/str.h"
#include "bu/malloc.h"
#include "bn/tol.h"
#include "shape_recognition.h"

#define L3_OFFSET 6
#define L4_OFFSET 8

static void
record_degenerate_edges(struct subbrep_shoal_data *data,
    const std::set<int> &edges)
{
    std::set<int> vertices;
    std::set<int> island_edges;
    array_to_set(&vertices, data->i->null_verts, data->i->null_vert_cnt);
    array_to_set(&island_edges, data->i->null_edges, data->i->null_edge_cnt);
    for (int edge_index : edges) {
	const ON_BrepEdge &edge = data->i->brep->m_E[edge_index];
	vertices.insert(edge.Vertex(0)->m_vertex_index);
	vertices.insert(edge.Vertex(1)->m_vertex_index);
	island_edges.insert(edge_index);
    }
    set_to_array(&(data->i->null_verts), &(data->i->null_vert_cnt),
	&vertices);
    set_to_array(&(data->i->null_edges), &(data->i->null_edge_cnt),
	&island_edges);
}

static int
append_arbn_clip(struct subbrep_shoal_data *data,
    ON_SimpleArray<ON_Plane> &planes, char bool_op, bool require_all = false)
{
    ON_SimpleArray<ON_Plane> unique_planes;
    for (int plane_index = planes.Count() - 1; plane_index >= 0;
	    --plane_index) {
	bool keep_plane = true;
	for (int candidate_index = plane_index - 1; candidate_index >= 0;
		--candidate_index) {
	    if (planes[plane_index].Normal().IsParallelTo(
		    planes[candidate_index].Normal(), VUNITIZE_TOL) == 1) {
		keep_plane = false;
		break;
	    }
	}
	if (keep_plane)
	    unique_planes.Append(planes[plane_index]);
    }

    int *planes_used = (int *)bu_calloc(unique_planes.Count(),
	sizeof(int), "ARBN plane usage");
    convex_plane_usage(&unique_planes, &planes_used);
    ON_SimpleArray<ON_Plane> arbn_planes;
    for (int plane_index = 0; plane_index < unique_planes.Count();
	    ++plane_index) {
	if (planes_used[plane_index] > 2)
	    arbn_planes.Append(unique_planes[plane_index]);
    }
    bu_free(planes_used, "ARBN plane usage");
    if (arbn_planes.Count() <= 3 ||
	    (require_all && arbn_planes.Count() != planes.Count()))
	return 0;

    struct csg_object_params *clip;
    BU_GET(clip, struct csg_object_params);
    csg_object_params_init(clip, data);
    clip->csg_id = (*(data->i->obj_cnt))++;
    clip->csg_type = ARBN;
    clip->bool_op = bool_op;
    clip->planes = (plane_t *)bu_calloc(arbn_planes.Count(),
	sizeof(plane_t), "ARBN planes");
    clip->plane_cnt = arbn_planes.Count();
    for (int plane_index = 0; plane_index < arbn_planes.Count();
	    ++plane_index) {
	const ON_Plane &plane = arbn_planes[plane_index];
	clip->planes[plane_index][0] = plane.Normal().x;
	clip->planes[plane_index][1] = plane.Normal().y;
	clip->planes[plane_index][2] = plane.Normal().z;
	clip->planes[plane_index][3] = -plane.DistanceTo(ON_3dPoint::Origin);
    }
    bu_ptbl_ins(data->shoal_children, (long *)clip);
    return 1;
}

struct stepped_cylinder_section {
    double station = 0.0;
    double sweep = 0.0;
    std::set<int> edges;
    std::map<int, int> degree;
    std::vector<ON_Arc> arcs;
};

static bool
stepped_cylinder(struct subbrep_shoal_data *data,
    const std::set<int> &faces, const std::set<int> &boundary,
    const std::set<int> &seams, const std::set<int> &generators)
{
    if (generators.size() != 2)
	return false;

    const ON_Brep &brep = *data->i->brep;
    const double tol = BN_TOL_DIST;
    const int face_index = *faces.begin();
    ON_Cylinder cylinder;
    if (!brep.m_F[face_index].SurfaceOf()->IsCylinder(&cylinder, tol) ||
	negative_cylinder(&brep, face_index, tol) != 1)
	return false;
    const ON_3dPoint center = cylinder.Center();
    const ON_3dVector axis = cylinder.Axis();
    const double radius = cylinder.circle.Radius();
    const ON_Line centerline(center, center + axis);
    for (int candidate : faces) {
	if (candidate == face_index)
	    continue;
	ON_Cylinder other;
	if (!brep.m_F[candidate].SurfaceOf()->IsCylinder(&other, tol) ||
	    !other.Axis().IsParallelTo(axis, VUNITIZE_TOL) ||
	    centerline.DistanceTo(other.Center()) > tol ||
	    !NEAR_EQUAL(other.circle.Radius(), radius, tol) ||
	    negative_cylinder(&brep, candidate, tol) != 1)
	    return false;
    }

    std::set<int> generator_ends;
    ON_3dPointArray chord_points;
    for (int edge_index : generators) {
	const ON_BrepEdge &edge = brep.m_E[edge_index];
	const ON_3dPoint start = edge.Vertex(0)->Point();
	const ON_3dPoint end = edge.Vertex(1)->Point();
	if (!(end - start).IsParallelTo(axis, VUNITIZE_TOL) ||
	    !NEAR_EQUAL(centerline.DistanceTo(start), radius, tol) ||
	    !NEAR_EQUAL(centerline.DistanceTo(end), radius, tol))
	    return false;
	generator_ends.insert(edge.m_vi[0]);
	generator_ends.insert(edge.m_vi[1]);
	chord_points.Append(start);
    }
    if (generator_ends.size() != 4)
	return false;
    ON_3dVector radial = ON_CrossProduct(axis, chord_points[1] - chord_points[0]);
    if (!radial.Unitize())
	return false;

    std::map<int, stepped_cylinder_section> sections;
    for (int edge_index : boundary) {
	if (generators.count(edge_index))
	    continue;
	const ON_BrepEdge &edge = brep.m_E[edge_index];
	ON_Arc arc;
	if (edge.TrimCount() != 2 || !edge.IsArc(nullptr, &arc, tol) ||
	    !arc.plane.Normal().IsParallelTo(axis, VUNITIZE_TOL) ||
	    centerline.DistanceTo(arc.Center()) > tol || !NEAR_EQUAL(arc.Radius(), radius, tol))
	    return false;
	const ON_BrepTrim *mate = edge.Trim(faces.count(edge.Trim(0)->Face()->m_face_index) ? 1 : 0);
	ON_Plane cap;
	if (mate->m_type != ON_BrepTrim::mated || !mate->Face()->SurfaceOf()->IsPlanar(&cap, tol) ||
	    !cap.Normal().IsParallelTo(axis, VUNITIZE_TOL) || fabs(cap.DistanceTo(arc.Center())) > tol)
	    return false;
	auto &section = sections[mate->m_li];
	section.station = (cap.Origin() - center) * axis;
	section.sweep += arc.AngleRadians();
	section.edges.insert(edge_index);
	section.degree[edge.m_vi[0]]++;
	section.degree[edge.m_vi[1]]++;
	section.arcs.push_back(arc);
    }
    if (sections.size() != 3)
	return false;

    std::set<int> remaining_ends = generator_ends;
    std::vector<const stepped_cylinder_section *> ordered;
    int full_loop = -1;
    for (const auto &entry : sections) {
	const auto &section = entry.second;
	const bool full = NEAR_EQUAL(section.sweep * radius, M_2PI * radius, tol);
	int ends = 0;
	for (const auto &vertex : section.degree) {
	    if (vertex.second == 1 && remaining_ends.erase(vertex.first))
		ends++;
	    else if (vertex.second != 2 || generator_ends.count(vertex.first))
		return false;
	}
	if (ends != (full ? 0 : 2))
	    return false;
	if (full)
	    full_loop = entry.first;
	ordered.push_back(&section);
    }
    if (!remaining_ends.empty() || full_loop < 0)
	return false;
    const auto &full = sections.at(full_loop);
    std::sort(ordered.begin(), ordered.end(), [](const auto *first, const auto *second) {
	return first->station < second->station;
    });
    if (ordered.front() == &full)
	std::reverse(ordered.begin(), ordered.end());
    if (ordered.back() != &full)
	return false;

    const ON_BrepLoop &terminal = brep.m_L[full_loop];
    if (terminal.m_type != ON_BrepLoop::outer || size_t(terminal.TrimCount()) != full.edges.size())
	return false;
    std::set<int> island_loops;
    array_to_set(&island_loops, data->i->island_loops, data->i->island_loops_cnt);
    for (int index = 0; index < terminal.Face()->LoopCount(); ++index) {
	const int loop_index = terminal.Face()->m_li[index];
	if (loop_index != full_loop && island_loops.count(loop_index))
	    return false;
    }

    const auto *partial = ordered.front();
    const auto *step = ordered[1];
    if (fabs(step->station - partial->station) <= tol || fabs(full.station - step->station) <= tol)
	return false;
    const ON_3dPoint chord_origin = chord_points[0];
    if ((partial->arcs.front().MidPoint() - chord_origin) * radial < 0.0)
	radial.Reverse();
    const double offset = (chord_origin - center) * radial;
    if (fabs(offset) >= radius - tol)
	return false;
    const double partial_sweep = 2.0 * acos(offset / radius);
    if (!NEAR_EQUAL(partial->sweep * radius, partial_sweep * radius, tol) ||
	!NEAR_EQUAL(step->sweep * radius, (M_2PI - partial_sweep) * radius, tol))
	return false;
    for (const auto *section : {partial, step}) {
	const ON_3dVector inward = section == partial ? radial : -radial;
	for (const ON_Arc &arc : section->arcs) {
	    const ON_3dPoint extreme = arc.ClosestPointTo(arc.Center() - radius * inward);
	    if ((extreme - chord_origin) * inward < -tol)
		return false;
	}
    }

    std::set<int> ignored = seams;
    ignored.insert(full.edges.begin(), full.edges.end());
    std::set<int> ignored_vertices;
    for (int edge_index : ignored) {
	const ON_BrepEdge &edge = brep.m_E[edge_index];
	for (int vertex_index : edge.m_vi) {
	    const ON_BrepVertex &vertex = brep.m_V[vertex_index];
	    if (generator_ends.count(vertex_index))
		return false;
	    for (int index = 0; index < vertex.EdgeCount(); ++index) {
		const int incident = vertex.m_ei[index];
		if (!boundary.count(incident) && !ignored.count(incident))
		    return false;
	    }
	    ignored_vertices.insert(vertex_index);
	}
    }
    for (const auto &entry : sections) {
	for (const auto &vertex : entry.second.degree) {
	    if (vertex.second == 2 && !ignored_vertices.count(vertex.first))
		return false;
	}
    }

    const ON_3dPoint start = center + partial->station * axis;
    const ON_3dPoint end = center + full.station * axis;
    const ON_3dVector height = end - start;
    const ON_3dVector travel = height.UnitVector();
    const ON_3dPoint split = center + step->station * axis;
    const ON_3dVector side = ON_CrossProduct(travel, radial);
    const double bound = 2.0 * radius;
    ON_SimpleArray<ON_Plane> notch;
    notch.Append(ON_Plane(start - radius * travel, -travel));
    notch.Append(ON_Plane(split, travel));
    notch.Append(ON_Plane(chord_origin, radial));
    notch.Append(ON_Plane(center - bound * radial, -radial));
    notch.Append(ON_Plane(center + bound * side, side));
    notch.Append(ON_Plane(center - bound * side, -side));
    if (!append_arbn_clip(data, notch, CSG_BOOL_SUBTRACT, true))
	return false;

    data->params->csg_type = CYLINDER;
    data->params->negative = 1;
    data->params->bool_op = CSG_BOOL_UNION;
    data->params->radius = radius;
    BN_VMOVE(data->params->origin, start);
    BN_VMOVE(data->params->hv, height);
    data->params->have_implicit_plane = 1;
    BN_VMOVE(data->params->implicit_plane_origin, chord_origin);
    BN_VMOVE(data->params->implicit_plane_normal, radial);
    record_degenerate_edges(data, ignored);
    return true;
}

int
shoal_csg(struct bu_vls *msgs, surface_t surface_type,
    struct subbrep_shoal_data *data)
{
    //bu_log("shoal processing %s\n", bu_vls_addr(data->i->key));
    int nonlinear_edge = -1;
    int implicit_plane_ind = -1;
    std::set<int> nonplanar_surfaces;
    std::set<int>::iterator c_it;

    const ON_Brep *brep = data->i->brep;

    // Collect faces, edges and edge midpoints.
    //
    // TODO - edge midpoints are not enough in situations (like certain sphereical faces)
    // where there *is* no edge that is not coplanar with the connecting loop.  Need to
    // construct medial axis of loop in 2D space and get the corresponding surface points
    // to ensure reliable orientation of planar faces...
    //
    // see http://www.cs.unc.edu/~snoeyink/papers/medaxis.ps.gz
    //
    ON_3dPointArray edge_midpnts;
    ON_3dPointArray interior_samples;
    std::set<int> edges;
    for (int i = 0; i < data->shoal_loops_cnt; i++) {
	const ON_BrepLoop *loop = &(brep->m_L[data->shoal_loops[i]]);
	nonplanar_surfaces.insert(loop->Face()->m_face_index);
	ON_3dPointArray loop_samples;
	append_loop_interior_samples(&loop_samples, loop);
	for (int sample_index = 0; sample_index < loop_samples.Count(); ++sample_index) {
	    interior_samples.Append(loop_samples[sample_index]);
	    edge_midpnts.Append(loop_samples[sample_index]);
	}
	for (int ti = 0; ti < loop->m_ti.Count(); ti++) {
	    const ON_BrepTrim *trim = &(brep->m_T[loop->m_ti[ti]]);
	    if (trim->m_ei == -1)
		continue;
	    const ON_BrepEdge *edge = &(brep->m_E[trim->m_ei]);
	    if (edge && edge->TrimCount() > 0) {
		edges.insert(trim->m_ei);
		ON_3dPoint midpt = edge->EdgeCurveOf()->PointAt(edge->EdgeCurveOf()->Domain().Mid());
		edge_midpnts.Append(midpt);
	    }
	}
    }


    // Collect edges that link to one plane in the shoal.  Two non-planar faces
    // both in the shoal means a culled edge and verts
    std::set<int> nondegen_edges;
    std::set<int> degen_edges;
    for (c_it = edges.begin(); c_it != edges.end(); c_it++) {
	const ON_BrepEdge *edge = &(brep->m_E[*c_it]);
	int face_cnt = 0;
	for (int i = 0; i < edge->m_ti.Count(); i++) {
	    const ON_BrepTrim *trim = &(brep->m_T[edge->m_ti[i]]);
	    if (((surface_t *)data->i->face_surface_types)[trim->Face()->m_face_index] == SURFACE_PLANE) continue;
	    if (nonplanar_surfaces.find(trim->Face()->m_face_index) != nonplanar_surfaces.end())
		face_cnt++;
	}
	if (face_cnt == 2) {
	    degen_edges.insert(*c_it);
	    //bu_log("edge %d is degenerate\n", *s_it);
	} else {
	    nondegen_edges.insert(*c_it);
	}
    }

    // Now, any non-linear edge that isn't degenerate should be supplying a
    // plane.  (We don't currently handle non-planar edges like those from a
    // sphere subtracted from a cylinder.) Liner curves are saved - they need
    // special interpretation for cylinders and cones (spheres shouldn't have
    // any.)
    ON_SimpleArray<ON_Plane> non_linear_edge_planes;
    std::set<int> linear_edges;
    for (c_it = nondegen_edges.begin(); c_it != nondegen_edges.end(); c_it++) {
	const ON_BrepEdge *edge = &(brep->m_E[*c_it]);
	ON_Curve *ecv = edge->EdgeCurveOf()->Duplicate();
	if (!ecv->IsLinear()) {
	    if (nonlinear_edge == -1) nonlinear_edge = edge->m_edge_index;
	    ON_Plane eplane;
	    int have_planar_face = 0;
	    // First, see if the edge has a real planar face associated with it.  If it does,
	    // go with that plane.
	    for (int ti = 0; ti < edge->m_ti.Count(); ti++) {
		const ON_BrepTrim *t = &(brep->m_T[edge->m_ti[ti]]);
		const ON_BrepFace *f = t->Face();
		surface_t st = ((surface_t *)data->i->face_surface_types)[f->m_face_index];
		if (st == SURFACE_PLANE) {
		    f->SurfaceOf()->IsPlanar(&eplane, BREP_PLANAR_TOL);
		    have_planar_face = 1;
		    break;
		}
	    }
	    // No real face - deduce a plane from the curve
	    if (!have_planar_face) {
		ON_Curve *ecv2 = edge->EdgeCurveOf()->Duplicate();
		if (!ecv2->IsPlanar(&eplane, BREP_PLANAR_TOL)) {
		    if (msgs) {
			bu_vls_printf(msgs, "%*sCurved boundary edge %d for surface type %d mates with",
			    L3_OFFSET, " ", edge->m_edge_index, surface_type);
			for (int ti = 0; ti < edge->m_ti.Count(); ++ti) {
			    const ON_BrepTrim *trim = &(brep->m_T[edge->m_ti[ti]]);
			    const int face_index = trim->Face()->m_face_index;
			    if (nonplanar_surfaces.find(face_index) != nonplanar_surfaces.end())
				continue;
			    bu_vls_printf(msgs, " face %d (surface type %d)", face_index,
				((surface_t *)data->i->face_surface_types)[face_index]);
			}
			bu_vls_printf(msgs, "\n");
		    }
		    if (msgs) bu_vls_printf(msgs, "%*sNonplanar edge in shoal (%s) - no go\n", L3_OFFSET, " ", bu_vls_addr(data->i->key));
		    delete ecv;
		    delete ecv2;
		    return 0;
		}
		delete ecv2;
	    }
	    non_linear_edge_planes.Append(eplane);
	} else {
	    linear_edges.insert(*c_it);
	}
	delete ecv;
    }

    if (surface_type == SURFACE_CYLINDER &&
	stepped_cylinder(data, nonplanar_surfaces, nondegen_edges, degen_edges, linear_edges))
	return 1;

    // Now, build a list of unique planes
    ON_SimpleArray<ON_Plane> shoal_planes;
    for (int i = 0; i < non_linear_edge_planes.Count(); i++) {
	int have_plane = 0;
	ON_Plane p1 = non_linear_edge_planes[i];
	ON_3dVector p1n = p1.Normal();
	for (int j = 0; j < shoal_planes.Count(); j++) {
	    ON_Plane p2 = shoal_planes[j];
	    ON_3dVector p2n = p2.Normal();
	    if (p2n.IsParallelTo(p1n, 0.01) && fabs(p2.DistanceTo(p1.Origin())) < 0.001) {
		have_plane = 1;
		break;
	    }
	}
	if (!have_plane) {
	    shoal_planes.Append(p1);
	}
    }

    if (surface_type == SURFACE_SPHERICAL_SECTION || surface_type == SURFACE_SPHERE) {
	shoal_planes.SetCount(0);
	if (!sph_clipping_planes(data, &shoal_planes)) {
	    if (msgs) bu_vls_printf(msgs, "Shoal rejected: unsupported sphere boundary\n");
	    return 0;
	}
    }

    // Find the implicit plane, if there is one
    int lc;
    int *le = NULL;
    bool sphere_corner = false;
    set_to_array(&le, &lc, &linear_edges);
    switch (surface_type) {
	case SURFACE_CYLINDRICAL_SECTION:
	case SURFACE_CYLINDER:
	    implicit_plane_ind = cyl_implicit_plane(brep, lc, le, &shoal_planes);
	    break;
	case SURFACE_CONE:
	    implicit_plane_ind = cone_implicit_plane(brep, lc, le, &shoal_planes);
	    break;
	case SURFACE_SPHERICAL_SECTION:
	case SURFACE_SPHERE:
	    implicit_plane_ind = sph_corner_plane(data, nondegen_edges,
		interior_samples, &shoal_planes);
	    sphere_corner = implicit_plane_ind >= 0;
	    break;
	case SURFACE_TORUS:
	    break;
	default:
	    break;
    }
    if (le) bu_free(le, "linear edges");
    // -1 means no implicit plane, -2 means an error
    if (implicit_plane_ind == -2) {
	if (msgs) bu_vls_printf(msgs, "Shoal rejected: implicit plane construction failed\n");
	return 0;
    }
    // Need to make sure the normals are pointed the "right way"
    //
    // Check each normal direction to see whether it would trim away any edge
    // midpoints known to be present.  If both directions do so, we have a
    // concave situation and we're done.
    std::vector<std::vector<int>> convex_cells;
    bool partitioned_planes = false;
    for (int i = 0; !sphere_corner && i < shoal_planes.Count(); i++) {
	ON_Plane p = shoal_planes[i];
	const double orientation_tol = (i == implicit_plane_ind || surface_type == SURFACE_CONE) ?
	    brep_support_tol : BREP_PLANAR_TOL;
	//bu_log("in rcc_%d.s rcc %f, %f, %f %f, %f, %f 0.1\n", i, p.origin.x, p.origin.y, p.origin.z, p.Normal().x, p.Normal().y, p.Normal().z);
	int flipped = 0;
	for (int j = 0; j < edge_midpnts.Count(); j++) {
	    ON_3dVector v = edge_midpnts[j] - p.origin;
	    double dotp = ON_DotProduct(v, p.Normal());
	    //bu_log("dotp: %f\n", dotp);
	    if (dotp > orientation_tol) {
		if (!flipped) {
		    j = -1; // Check all points again
		    p.Flip();
		    flipped = 1;
		} else {
		    bool all_planar_mates = surface_type == SURFACE_CYLINDER ||
			 surface_type == SURFACE_CYLINDRICAL_SECTION;
		    for (int edge_index : nondegen_edges) {
			const ON_BrepEdge &boundary_edge = brep->m_E[edge_index];
			for (int trim_index = 0; trim_index < boundary_edge.TrimCount(); ++trim_index) {
			    const ON_BrepFace *mate = boundary_edge.Trim(trim_index)->Face();
			    if (!mate || nonplanar_surfaces.find(mate->m_face_index) != nonplanar_surfaces.end())
				continue;
			    if (((surface_t *)data->i->face_surface_types)[mate->m_face_index] != SURFACE_PLANE)
				all_planar_mates = false;
			}
		    }
		    if (all_planar_mates) {
			for (int sample_index = 0; sample_index < interior_samples.Count(); ++sample_index) {
			    std::vector<int> cell;
			    bool boundary_sample = false;
			    for (int plane_index = 0; plane_index < shoal_planes.Count(); ++plane_index) {
				const double distance = shoal_planes[plane_index].DistanceTo(interior_samples[sample_index]);
				if (NEAR_ZERO(distance, BREP_PLANAR_TOL)) {
				    boundary_sample = true;
				    break;
				}
				cell.push_back(distance > 0.0 ? 1 : 0);
			    }
			    if (!boundary_sample && std::find(convex_cells.begin(), convex_cells.end(), cell) == convex_cells.end())
				convex_cells.push_back(cell);
			}
		    }
		    if (convex_cells.size() > 1) {
			partitioned_planes = true;
			break;
		    }
		    if (msgs) {
			bu_vls_printf(msgs, "Shoal rejected: clipping planes are concave; loops");
			for (int loop_index = 0; loop_index < data->shoal_loops_cnt; ++loop_index) {
			    const ON_BrepLoop &failed_loop = brep->m_L[data->shoal_loops[loop_index]];
			    bu_vls_printf(msgs, " %d(face %d,%s)",
				data->shoal_loops[loop_index], failed_loop.Face()->m_face_index,
				failed_loop.m_type == ON_BrepLoop::outer ? "outer" : "inner");
			}
			bu_vls_printf(msgs, "\n");
		    }
		    return 0;
		}
	    }
	}
	if (flipped) shoal_planes[i].Flip();
    }

    ON_SimpleArray<ON_Plane> partition_planes = shoal_planes;
    if (partitioned_planes)
	shoal_planes.SetCount(0);

    if (implicit_plane_ind != -1) {
	//bu_log("have implicit plane\n");
	ON_Plane shoal_implicit_plane = shoal_planes[implicit_plane_ind];
	shoal_implicit_plane.Flip();
	BN_VMOVE(data->params->implicit_plane_origin, shoal_implicit_plane.Origin());
	BN_VMOVE(data->params->implicit_plane_normal, shoal_implicit_plane.Normal());
	data->params->have_implicit_plane = 1;

	// All well and good to have an implicit plane, but if we have face edges being cut by it 
	// we've got a no-go.
	std::set<int> shoal_connected_edges;
	std::set<int>::iterator scl_it;
	for (int i = 0; i < data->shoal_loops_cnt; i++) {
	    const ON_BrepLoop *loop = &(brep->m_L[data->shoal_loops[i]]);
	    for (int ti = 0; ti < loop->m_ti.Count(); ti++) {
		int vert_ind;
		const ON_BrepTrim *trim = &(brep->m_T[loop->m_ti[ti]]);
		if (trim->m_ei != -1) {
		    const ON_BrepEdge *edge = &(brep->m_E[trim->m_ei]);
		    if (trim->m_bRev3d) {
			vert_ind = edge->Vertex(0)->m_vertex_index;
		    } else {
			vert_ind = edge->Vertex(1)->m_vertex_index;
		    }
		    // Get vertex edges.
		    const ON_BrepVertex *v = &(brep->m_V[vert_ind]);
		    for (int ei = 0; ei < v->EdgeCount(); ei++) {
			const ON_BrepEdge *e = &(brep->m_E[v->m_ei[ei]]);
			//bu_log("insert edge %d\n", e->m_edge_index);
			shoal_connected_edges.insert(e->m_edge_index);
		    }
		}
	    }
	}
	for (scl_it = shoal_connected_edges.begin(); scl_it != shoal_connected_edges.end(); scl_it++) {
	    const ON_BrepEdge *edge= &(brep->m_E[(int)*scl_it]);
	    //bu_log("Edge: %d\n", edge->m_edge_index);
	    ON_3dPoint p1 = brep->m_V[edge->Vertex(0)->m_vertex_index].Point();
	    ON_3dPoint p2 = brep->m_V[edge->Vertex(1)->m_vertex_index].Point();
	    double dotp1 = ON_DotProduct(p1 - shoal_implicit_plane.origin, shoal_implicit_plane.Normal());
	    double dotp2 = ON_DotProduct(p2 - shoal_implicit_plane.origin, shoal_implicit_plane.Normal());
	    if (NEAR_ZERO(dotp1, BREP_PLANAR_TOL) || NEAR_ZERO(dotp2, BREP_PLANAR_TOL)) continue;
	    if ((dotp1 < 0 && dotp2 > 0) || (dotp1 > 0 && dotp2 < 0)) {
		if (msgs) bu_vls_printf(msgs, "Shoal rejected: implicit plane crosses connected edge %d\n",
		    edge->m_edge_index);
		return 0;
	    }
	}
    }

    int ndc;
    int *nde = NULL;
    set_to_array(&nde, &ndc, &nondegen_edges);
    int need_arbn = 1;
    switch (surface_type) {
	case SURFACE_CYLINDRICAL_SECTION:
	case SURFACE_CYLINDER:
	    need_arbn = cyl_implicit_params(data, &shoal_planes, implicit_plane_ind, ndc, nde, *nonplanar_surfaces.begin(), nonlinear_edge);
	    break;
	case SURFACE_CONE:
	    need_arbn = cone_implicit_params(data, &shoal_planes, implicit_plane_ind, ndc, nde, *nonplanar_surfaces.begin(), nonlinear_edge);
	    break;
	case SURFACE_SPHERICAL_SECTION:
	case SURFACE_SPHERE:
	    need_arbn = sph_implicit_params(data, &shoal_planes,
		*nonplanar_surfaces.begin(), !sphere_corner);
	    break;
	case SURFACE_TORUS:
	    need_arbn = tor_implicit_params(data,
		*nonplanar_surfaces.begin(), nondegen_edges);
	    break;
	default:
	    break;
    }
    if (need_arbn == -1) {
	if (msgs) bu_vls_printf(msgs, "Shoal rejected: implicit primitive parameters failed\n");
	return 0;
    }

    if (sphere_corner) {
	if (!append_arbn_clip(data, shoal_planes, CSG_BOOL_INTERSECT, true)) {
	    if (msgs)
		bu_vls_printf(msgs, "Shoal rejected: spherical corner clip construction failed\n");
	    return 0;
	}
	record_degenerate_edges(data, degen_edges);
	return 1;
    }

    if (partitioned_planes) {
	/* A non-convex planar trim cannot be expressed as one intersection.
	 * Its boundary planes partition space into convex cells, so distribute
	 * the analytic primitive over the cells reached from the trimmed face:
	 *
	 *   P intersect (C1 union C2 ...) =
	 *       (P intersect C1) union (P intersect C2) ...
	 *
	 * This path is limited to cylinders whose every external mate is planar.
	 * Consequently, all source boundaries of a selected cell are represented
	 * by the cell planes; no free-form boundary is approximated here. */
	int clip_count = 0;
	for (const std::vector<int> &cell : convex_cells) {
	    ON_SimpleArray<ON_Plane> cell_planes = shoal_planes;
	    for (int plane_index = 0; plane_index < partition_planes.Count();
		    ++plane_index) {
		ON_Plane plane = partition_planes[plane_index];
		if (cell[plane_index])
		    plane.Flip();
		cell_planes.Append(plane);
	    }
	    clip_count += append_arbn_clip(data, cell_planes,
		CSG_BOOL_INTERSECT_CELL);
	}
	if (clip_count != (int)convex_cells.size()) {
	    if (msgs)
		bu_vls_printf(msgs, "Shoal rejected: convex cell construction failed\n");
	    return 0;
	}
	record_degenerate_edges(data, degen_edges);
	return 1;
    }

    if (!need_arbn) {
	//bu_log("Perfect implicit found in %s\n", bu_vls_addr(data->i->key));
	record_degenerate_edges(data, degen_edges);
	return 1;
    }


    /* "Cull" any planes that are not needed to form a bounding arbn.  We do this
     * both for data minimization and because the arbn primitive doesn't tolerate
     * "extra" planes that don't contribute to the final shape. */

    // First, remove any arb planes that are parallel (*not* anti-parallel) with another plane.
    // This will always be a bounding arb plane if any planes are to be removed, so we use that knowledge
    // and start at the top.
    ON_SimpleArray<ON_Plane> uniq_planes;
    for (int i = shoal_planes.Count() - 1; i >= 0; i--) {
	int keep_plane = 1;
	ON_Plane p1 = shoal_planes[i];
	for (int j = i - 1; j >= 0; j--) {
	    ON_Plane p2 = shoal_planes[j];
	    // Check for one to avoid removing anti-parallel planes
	    if (p1.Normal().IsParallelTo(p2.Normal(), VUNITIZE_TOL) == 1) {
		keep_plane = 0;
		break;
	    }
	}
	if (keep_plane) {
	    uniq_planes.Append(p1);
	}
    }

    // Second, check for plane intersection points that are inside/outside the
    // arb.  If a set of three planes defines a point that is inside, those
    // planes are part of the final arb.  Based on the arbn prep test.
    int *planes_used = (int *)bu_calloc(uniq_planes.Count(), sizeof(int), "usage flags");
    convex_plane_usage(&uniq_planes, &planes_used);
    // Finally, based on usage tests, construct the set of planes that will define the arbn.
    // If it doesn't have 3 or more uses, it's not a net contributor to the shape.
    ON_SimpleArray<ON_Plane> arbn_planes;
    for (int i = 0; i < uniq_planes.Count(); i++) {
	//if (planes_used[i] != 0 && planes_used[i] < 3) bu_log("%d: have %d uses for plane %d\n", *data->i->obj_cnt + 1, planes_used[i], i);
	if (planes_used[i] != 0 && planes_used[i] > 2) arbn_planes.Append(uniq_planes[i]);
    }
    bu_free(planes_used, "planes_used");


    // Construct the arbn to intersect with the implicit to form the final shape
    if (arbn_planes.Count() > 3)
	(void)append_arbn_clip(data, arbn_planes, CSG_BOOL_INTERSECT);


    record_degenerate_edges(data, degen_edges);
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
