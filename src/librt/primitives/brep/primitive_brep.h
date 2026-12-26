/*                 P R I M I T I V E _ B R E P . H
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
/** @file primitive_brep.h
 *
 * Shared internal helpers for implicit primitive BRep construction.
 */

#ifndef LIBRT_PRIMITIVES_BREP_PRIMITIVE_BREP_H
#define LIBRT_PRIMITIVES_BREP_PRIMITIVE_BREP_H


#include <algorithm>
#include <map>
#include <vector>


// Subtract an oriented polygon boundary from a sphere. Return false
// when the intersections do not form transverse, closed contours.
bool _rt_brep_sphere_cut(ON_Brep &out, const ON_Sphere &sphere,
	std::vector<ON_3dPoint> &points, const std::vector<std::vector<int>> &faces,
	double tolerance, size_t max_trims);


static inline bool
rt_brep_polygon_plane(ON_Plane &plane, const std::vector<ON_3dPoint> &points,
	const std::vector<int> &ring)
{
    // The first three vertices can be collinear. Accumulate area
    // about a nearby origin to retain the orientation of concave loops.
    const auto &origin = points[ring.front()];
    ON_3dVector normal(0, 0, 0), longest(0, 0, 0);
    int previous = ring.back();
    for (int i : ring) {
	normal += ON_CrossProduct(points[previous] - origin, points[i] - origin);
	const ON_3dVector edge = points[i] - points[previous];
	if (edge.LengthSquared() > longest.LengthSquared())
	    longest = edge;
	previous = i;
    }
    // On narrow strips cancellation can tilt the normal along the
    // long side. If this moves its ends off the plane, constrain that
    // direction explicitly. Otherwise keep the usual parameter axes
    // to avoid unnecessarily enlarging the untrimmed surface bounds.
    if (fabs(normal * longest) > ON_ZERO_TOLERANCE * normal.Length()) {
	if (!plane.CreateFromFrame(origin, longest, ON_CrossProduct(normal, longest)))
	    return false;
    } else if (!plane.CreateFromNormal(origin, normal)) {
	return false;
    }
    return true;
}


// The mate of each incoming polygon side is its trim index in the
// concatenated rings. Two distinct edges may occupy the same segment.
// Use the caller's incidence even when their endpoints coincide.
static inline bool
rt_brep_from_polygons(ON_Brep &out, std::vector<ON_3dPoint> &points,
	const std::vector<std::vector<int>> &faces, const mat_t matrix,
	const std::vector<int> &mates)
{
    size_t trims = 0;
    for (const auto &face : faces) {
	if (face.size() < 3)
	    return false;
	trims += face.size();
    }
    if (mates.size() != trims)
	return false;

    out.Destroy();
    out.m_F.Reserve(faces.size());
    out.m_L.Reserve(faces.size());
    out.m_S.Reserve(faces.size());
    out.m_E.Reserve(trims / 2);
    out.m_C3.Reserve(trims / 2);
    out.m_T.Reserve(trims);
    out.m_C2.Reserve(trims);
    out.m_V.Reserve(points.size());
    std::vector<int> vertices(points.size(), -1);

    for (auto &p : points) {
	point_t model;
	MAT4X3PNT(model, matrix, p);
	p = ON_3dPoint(model);
    }
    for (const auto &ring : faces) {
	ON_Plane plane;
	if (!rt_brep_polygon_plane(plane, points, ring))
	    return false;
	int previous = ring.back();
	std::vector<ON_2dPoint> uv;
	uv.reserve(ring.size());
	ON_Interval u(0, 0), v(0, 0);
	for (int i : ring) {
	    if (vertices[i] < 0)
		vertices[i] = out.NewVertex(points[i], 0.0).m_vertex_index;
	    ON_2dPoint pt;
	    if (!plane.ClosestPointTo(points[i], &pt.x, &pt.y))
		return false;
	    uv.push_back(pt);
	    u.Union(pt.x);
	    v.Union(pt.y);
	}
	auto *surface = new ON_PlaneSurface(plane);
	if (!surface->SetExtents(0, u, true) || !surface->SetExtents(1, v, true)) {
	    delete surface;
	    return false;
	}
	auto &face = out.NewFace(out.AddSurface(surface));
	auto &loop = out.NewLoop(ON_BrepLoop::outer, face);
	ON_2dPoint start = uv.back();
	for (size_t j = 0; j < ring.size(); ++j) {
	    const int i = ring[j];
	    const int current = out.m_T.Count();
	    const int other = mates[current];
	    if (other < 0 || (size_t)other >= trims || other == current || mates[other] != current)
		return false;
	    const bool reversed = other < current;
	    int edge;
	    if (reversed) {
		edge = out.m_T[other].m_ei;
		const auto &existing = out.m_E[edge];
		if (existing.m_vi[0] != vertices[i] || existing.m_vi[1] != vertices[previous])
		    return false;
	    } else {
		int curve = out.AddEdgeCurve(new ON_LineCurve(points[previous], points[i]));
		edge = out.NewEdge(out.m_V[vertices[previous]], out.m_V[vertices[i]],
		    curve, nullptr, 0.0).m_edge_index;
	    }
	    int curve = out.AddTrimCurve(new ON_LineCurve(start, uv[j]));
	    auto &trim = out.NewTrim(out.m_E[edge], reversed, loop, curve);
	    trim.m_type = ON_BrepTrim::mated;
	    trim.m_tolerance[0] = trim.m_tolerance[1] = 0.0;
	    start = uv[j];
	    previous = i;
	}
    }
    out.SetTrimIsoFlags();
    out.SetTrimBoundingBoxes();
    return out.IsSolid() && out.IsValid();
}


// Emit just the final polygon boundaries. Building a B-Rep from the
// complete mesh first would also allocate every discarded interior edge.
static inline bool
rt_brep_from_shared_edges(ON_Brep &out, std::vector<ON_3dPoint> &points,
	std::vector<std::vector<int>> &faces, const mat_t matrix, size_t max_trims)
{
    using Edge = std::pair<int, int>;
    size_t trims = 0;
    for (const auto &face : faces) {
	if (face.size() < 3 || face.size() > max_trims - trims)
	    return false;
	trims += face.size();
    }

    const bool flip = bn_mat_determinant(matrix) < 0.0;
    std::vector<int> mates(trims, -1);
    std::map<Edge, int> pending;
    int current = 0;
    for (auto &ring : faces) {
	if (flip)
	    std::reverse(ring.begin(), ring.end());
	int previous = ring.back();
	for (int i : ring) {
	    const auto other = pending.find({i, previous});
	    if (other != pending.end()) {
		mates[current] = other->second;
		mates[other->second] = current;
		pending.erase(other);
	    } else if (!pending.emplace(Edge(previous, i), current).second) {
		return false;
	    }
	    ++current;
	    previous = i;
	}
    }
    return pending.empty() && rt_brep_from_polygons(out, points, faces, matrix, mates);
}


/* Trim the plane of each triangle instead of collapsing one side of
 * a surface to a point. Mesh conversion can leave unset tolerances
 * even though the adjacent faces share exactly the same straight edge. */
static inline bool
rt_brep_from_triangles(ON_Brep &brep, const ON_Mesh &mesh)
{
    if (!mesh.IsValid())
	return false;
    brep.Destroy();
    if (ON_BrepFromMesh(mesh.Topology(), true, &brep) != &brep)
	return false;
    for (int vertex = 0; vertex < brep.m_V.Count(); ++vertex)
	brep.m_V[vertex].m_tolerance = 0.0;
    for (int edge = 0; edge < brep.m_E.Count(); ++edge)
	brep.m_E[edge].m_tolerance = 0.0;
    for (int trim = 0; trim < brep.m_T.Count(); ++trim) {
	brep.m_T[trim].m_tolerance[0] = 0.0;
	brep.m_T[trim].m_tolerance[1] = 0.0;
    }
    return true;
}


/* Add a planar cap trimmed by a duplicate of an existing naked closed edge,
 * then merge the duplicate vertex and edge so the cap and side are one
 * topological manifold. */
static inline bool
rt_brep_mate_planar_cap(ON_Brep &brep, int side_edge_index,
	const ON_Plane &plane, bool flip_face, const struct bn_tol *tol,
	int *cap_face_index)
{
    if (side_edge_index < 0 || side_edge_index >= brep.m_E.Count() ||
	brep.m_E[side_edge_index].m_ti.Count() != 1 ||
	!brep.m_E[side_edge_index].IsClosed())
	return false;

    ON_Curve *cap_curve = brep.m_E[side_edge_index].DuplicateCurve();
    if (!cap_curve)
	return false;

    const ON_BoundingBox bbox = cap_curve->BoundingBox();
    double umin = 0.0;
    double umax = 1.0;
    double vmin = 0.0;
    double vmax = 1.0;
    if (bbox.IsValid()) {
	bool first = true;
	for (unsigned int corner = 0; corner < 8; ++corner) {
	    const ON_3dPoint point((corner & 1) ? bbox.m_max.x : bbox.m_min.x,
		(corner & 2) ? bbox.m_max.y : bbox.m_min.y,
		(corner & 4) ? bbox.m_max.z : bbox.m_min.z);
	    double u = 0.0;
	    double v = 0.0;
	    if (!plane.ClosestPointTo(point, &u, &v))
		continue;
	    if (first) {
		umin = umax = u;
		vmin = vmax = v;
		first = false;
	    } else {
		if (u < umin) umin = u;
		if (u > umax) umax = u;
		if (v < vmin) vmin = v;
		if (v > vmax) vmax = v;
	    }
	}
    }
    const double padding = (tol && tol->dist > 0.0) ? tol->dist : RT_LEN_TOL;
    umin -= padding;
    umax += padding;
    vmin -= padding;
    vmax += padding;

    ON_PlaneSurface *cap_surface = new ON_PlaneSurface(plane);
    cap_surface->SetDomain(0, umin, umax);
    cap_surface->SetDomain(1, vmin, vmax);
    cap_surface->SetExtents(0, cap_surface->Domain(0));
    cap_surface->SetExtents(1, cap_surface->Domain(1));
    const int surface_index = brep.AddSurface(cap_surface);
    ON_BrepFace &cap_face = brep.NewFace(surface_index);
    const int face_index = cap_face.m_face_index;
    ON_SimpleArray<ON_Curve *> boundary;
    boundary.Append(cap_curve);
    const bool loop_created = brep.NewPlanarFaceLoop(face_index,
	ON_BrepLoop::outer, boundary, true);
    delete cap_curve;
    if (!loop_created)
	return false;

    const ON_BrepLoop *cap_loop = brep.m_L.Last();
    cap_surface->SetDomain(0, cap_loop->m_pbox.m_min.x, cap_loop->m_pbox.m_max.x);
    cap_surface->SetDomain(1, cap_loop->m_pbox.m_min.y, cap_loop->m_pbox.m_max.y);
    cap_surface->SetExtents(0, cap_surface->Domain(0));
    cap_surface->SetExtents(1, cap_surface->Domain(1));
    if (flip_face)
	brep.FlipFace(brep.m_F[face_index]);
    brep.SetTrimIsoFlags(brep.m_F[face_index]);

    const int cap_edge_index = brep.m_E.Count() - 1;
    const int side_vertex_index = brep.m_E[side_edge_index].m_vi[0];
    const int cap_vertex_index = brep.m_E[cap_edge_index].m_vi[0];
    if (side_vertex_index < 0 || cap_vertex_index < 0 ||
	(side_vertex_index != cap_vertex_index && !brep.CombineCoincidentVertices(
	    brep.m_V[side_vertex_index], brep.m_V[cap_vertex_index])) ||
	!brep.CombineCoincidentEdges(brep.m_E[side_edge_index],
	    brep.m_E[cap_edge_index]))
	return false;

    if (cap_face_index)
	*cap_face_index = face_index;
    return true;
}


/* Add a planar cap with one outer profile and zero or more closed inner
 * edges.  Every cap curve is copied from its corresponding swept boundary,
 * and each duplicate is immediately merged back into that boundary edge.
 * A profile from pole to pole closes along the shared rotation axis. */
static inline bool
rt_brep_mate_planar_cap_loops(ON_Brep &brep,
	const ON_SimpleArray<int> &side_edge_indices, const ON_Plane &plane,
	bool flip_face, const struct bn_tol *tol, int *cap_face_index, bool mate_axis)
{
    if (side_edge_indices.Count() < 1)
	return false;

    int outer_position = -1;
    double largest_diagonal = -1.0;
    ON_BoundingBox cap_bbox;
    for (int position = 0; position < side_edge_indices.Count(); ++position) {
	const int edge_index = side_edge_indices[position];
	if (edge_index < 0 || edge_index >= brep.m_E.Count() ||
	    brep.m_E[edge_index].m_ti.Count() != 1)
	    return false;
	const ON_BoundingBox edge_bbox = brep.m_E[edge_index].BoundingBox();
	if (!edge_bbox.IsValid())
	    return false;
	cap_bbox.Union(edge_bbox);
	const double diagonal = edge_bbox.Diagonal().Length();
	if (diagonal > largest_diagonal) {
	    largest_diagonal = diagonal;
	    outer_position = position;
	}
    }
    if (outer_position < 0 || !cap_bbox.IsValid())
	return false;

    double umin = 0.0;
    double umax = 0.0;
    double vmin = 0.0;
    double vmax = 0.0;
    bool first = true;
    for (unsigned int corner = 0; corner < 8; ++corner) {
	const ON_3dPoint point((corner & 1) ? cap_bbox.m_max.x : cap_bbox.m_min.x,
	    (corner & 2) ? cap_bbox.m_max.y : cap_bbox.m_min.y,
	    (corner & 4) ? cap_bbox.m_max.z : cap_bbox.m_min.z);
	double u = 0.0;
	double v = 0.0;
	if (!plane.ClosestPointTo(point, &u, &v))
	    continue;
	if (first) {
	    umin = umax = u;
	    vmin = vmax = v;
	    first = false;
	} else {
	    if (u < umin) umin = u;
	    if (u > umax) umax = u;
	    if (v < vmin) vmin = v;
	    if (v > vmax) vmax = v;
	}
    }
    if (first)
	return false;
    const double padding = (tol && tol->dist > 0.0) ? tol->dist : RT_LEN_TOL;
    ON_PlaneSurface *cap_surface = new ON_PlaneSurface(plane);
    cap_surface->SetDomain(0, umin - padding, umax + padding);
    cap_surface->SetDomain(1, vmin - padding, vmax + padding);
    cap_surface->SetExtents(0, cap_surface->Domain(0));
    cap_surface->SetExtents(1, cap_surface->Domain(1));
    const int surface_index = brep.AddSurface(cap_surface);
    ON_BrepFace &cap_face = brep.NewFace(surface_index);
    const int face_index = cap_face.m_face_index;

    for (int pass = 0; pass < side_edge_indices.Count(); ++pass) {
	const int position = (pass == 0) ? outer_position :
	    ((pass <= outer_position) ? pass - 1 : pass);
	const int side_edge_index = side_edge_indices[position];
	ON_Curve *cap_curve = brep.m_E[side_edge_index].DuplicateCurve();
	if (!cap_curve)
	    return false;
	ON_SimpleArray<ON_Curve *> boundary;
	boundary.Append(cap_curve);
	const bool pole_to_pole = !cap_curve->IsClosed();
	ON_LineCurve axis_edge;
	if (pole_to_pole) {
	    axis_edge = ON_LineCurve(cap_curve->PointAtEnd(), cap_curve->PointAtStart());
	    boundary.Append(&axis_edge);
	}
	const ON_BrepLoop::TYPE loop_type = (position == outer_position) ?
	    ON_BrepLoop::outer : ON_BrepLoop::inner;
	const bool loop_created = brep.NewPlanarFaceLoop(face_index, loop_type,
	    boundary, true);
	delete cap_curve;
	// The first cap leaves the axis naked. The second mates it
	// as well as the edge shared with the swept wall.
	const int expected = pole_to_pole && mate_axis ? 2 : 1;
	if (!loop_created || brep_stitch_naked_edges(brep, padding) != expected)
	    return false;
    }

    const ON_BrepLoop *outer_loop = brep.m_F[face_index].OuterLoop();
    const int current_surface_index = brep.m_F[face_index].m_si;
    ON_PlaneSurface *current_cap_surface = current_surface_index >= 0 &&
	current_surface_index < brep.m_S.Count() ? ON_PlaneSurface::Cast(
	    brep.m_S[current_surface_index]) : NULL;
    if (!outer_loop || !current_cap_surface)
	return false;
    /* brep_stitch_naked_edges() may replace brep with a validated copy.
     * Reacquire the owned surface from the current face instead of retaining
     * the pointer passed to AddSurface() across that transactional update. */
    current_cap_surface->SetDomain(0, outer_loop->m_pbox.m_min.x,
	outer_loop->m_pbox.m_max.x);
    current_cap_surface->SetDomain(1, outer_loop->m_pbox.m_min.y,
	outer_loop->m_pbox.m_max.y);
    current_cap_surface->SetExtents(0, current_cap_surface->Domain(0));
    current_cap_surface->SetExtents(1, current_cap_surface->Domain(1));
    if (flip_face)
	brep.FlipFace(brep.m_F[face_index]);
    brep.SetTrimIsoFlags(brep.m_F[face_index]);
    if (cap_face_index)
	*cap_face_index = face_index;
    return true;
}


#endif /* LIBRT_PRIMITIVES_BREP_PRIMITIVE_BREP_H */
