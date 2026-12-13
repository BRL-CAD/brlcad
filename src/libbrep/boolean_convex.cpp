/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#include "common.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <set>
#include <vector>

#include "bn/tol.h"
#include "affine_surface.h"
#include "boolean_caps.h"


/* For two convex polyhedra the common volume is itself convex.  Its
 * boundary lies on the inputs, so subtracting each of its polygons from
 * the corresponding source face gives the boundary of the union.  Work
 * in model space with shared vertices: two ends of a real edge may be
 * indistinguishable at the usual surface intersection tolerance. */
namespace convex_union {

using Vertices = std::vector<ON_3dPoint>;
using Loop = std::vector<int>;
using Arc = std::pair<int, int>;
using Arcs = std::set<Arc>;

struct Face {
    const ON_Surface *surface;
    AffinePlanarSurface map;
    ON_3dVector normal;
    bool reversed;
    Loop outer;
    Loop cut;

    double distance(const ON_3dPoint &p) const
    {
	return ON_DotProduct(normal, p - map.m_southwest);
    }
};


static int
vertex(Vertices &points, const ON_3dPoint &p, double tol)
{
    for (size_t i = 0; i < points.size(); ++i)
	if (points[i].DistanceTo(p) <= tol)
	    return static_cast<int>(i);
    points.push_back(p);
    return static_cast<int>(points.size() - 1);
}


static bool
read_faces(std::vector<Face> &faces, Vertices &points, const ON_Brep &solid,
    double tol)
{
    if (!solid.IsSolid())
	return false;

    Loop ids;
    std::set<int> unique;
    for (int i = 0; i < solid.m_V.Count(); ++i) {
	const int id = vertex(points, solid.m_V[i].point, tol);
	if (!unique.insert(id).second)
	    return false;
	ids.push_back(id);
    }

    for (int i = 0; i < solid.m_F.Count(); ++i) {
	const ON_BrepFace &src = solid.m_F[i];
	const ON_BrepLoop *loop = src.OuterLoop();
	Face f;
	f.surface = src.SurfaceOf();
	if (!loop || src.LoopCount() != 1 || loop->TrimCount() < 3 ||
	    !affine_planar_surface_mapping(f.surface, f.map, tol))
	    return false;
	f.normal = ON_CrossProduct(f.map.m_u_direction, f.map.m_v_direction);
	if (!f.normal.Unitize())
	    return false;
	f.reversed = src.m_bRev;
	if (f.reversed)
	    f.normal = -f.normal;

	for (int j = 0; j < loop->TrimCount(); ++j) {
	    const ON_BrepTrim &trim = *loop->Trim(j);
	    const ON_BrepEdge *edge = trim.Edge();
	    if (!edge || edge->Degree() != 1 || edge->SpanCount() != 1 ||
		trim.Degree() != 1 || trim.SpanCount() != 1)
		return false;
	    int id = ids[trim.m_vi[0]];
	    const ON_3dPoint uv = trim.PointAtStart();
	    if (fabs(f.distance(points[id])) > tol ||
		f.surface->PointAt(uv.x, uv.y).DistanceTo(points[id]) > tol)
		return false;
	    f.outer.push_back(id);
	}

	// A supporting plane must contain a complete single facet.
	// Coplanar subdivisions cannot be clipped as independent planes.
	const std::set<int> boundary(f.outer.begin(), f.outer.end());
	if (boundary.size() != f.outer.size() || boundary.size() == ids.size())
	    return false;
	for (int id : ids)
	    if (!boundary.count(id) && f.distance(points[id]) >= -tol)
		return false;
	if (f.reversed)
	    std::reverse(f.outer.begin(), f.outer.end());
	faces.push_back(f);
    }
    return true;
}


// Opposite uses cancel on internal edges of the clipped shell and on
// portions of the original face boundary removed by the common volume.
static bool
insert_arc(Arcs &arcs, int a, int b)
{
    return a != b && (arcs.erase({b, a}) || arcs.emplace(a, b).second);
}


static bool
single_loop(Loop &loop, const Arcs &arcs)
{
    if (arcs.size() < 3)
	return false;
    std::map<int, int> next;
    for (const Arc &arc : arcs)
	if (!next.insert(arc).second)
	    return false;
    int p = next.begin()->first;
    do {
	auto it = next.find(p);
	if (it == next.end())
	    return false;
	loop.push_back(p);
	p = it->second;
	next.erase(it);
    } while (p != loop.front());
    return next.empty();
}


// Clip all current facets by one halfspace.  The unmatched directed
// edges in reverse order bound the new facet on the clipping plane.
static bool
clip(Vertices &points, std::vector<Face> &faces, size_t plane, double tol)
{
    std::vector<double> distance(points.size());
    bool inside = false;
    bool outside = false;
    for (size_t i = 0; i < plane; ++i) {
	for (int k : faces[i].cut) {
	    double d = faces[plane].distance(points[k]);
	    distance[k] = fabs(d) <= tol ? 0.0 : d;
	    inside |= distance[k] < 0.0;
	    outside |= distance[k] > 0.0;
	}
    }

    // Only positive volume cuts are eligible.  A redundant halfspace
    // keeps any coincident facet assigned to its original supporting face.
    if (!inside || !outside)
	return inside;

    Arcs cap;
    for (size_t i = 0; i < plane; ++i) {
	Loop &polygon = faces[i].cut;
	if (polygon.empty())
	    continue;
	Loop result;
	int a = polygon.back();
	for (int b : polygon) {
	    if (distance[a] * distance[b] < 0.0) {
		const double t = distance[a] / (distance[a] - distance[b]);
		const ON_Line line(points[a], points[b]);
		result.push_back(vertex(points, line.PointAt(t), tol));
	    }
	    if (distance[b] <= 0.0)
		result.push_back(b);
	    a = b;
	}
	polygon.clear();
	if (result.size() < 3)
	    continue;
	polygon.swap(result);
	a = polygon.back();
	for (int b : polygon) {
	    if (!insert_arc(cap, b, a))
		return false;
	    a = b;
	}
    }
    return single_loop(faces[plane].cut, cap);
}


// Subdivide the outer loop at the same vertices before cancellation.
// A hole, multiple output loops or an ambiguous junction is left to the
// general evaluator.
static bool
remaining_loop(Loop &loop, const Face &face, const Vertices &points,
    const std::set<int> &common, double tol)
{
    Arcs arcs;
    int a = face.outer.back();
    for (int b : face.outer) {
	if (a == b)
	    return false;
	const ON_Line edge(points[a], points[b]);
	std::map<double, int> splits;
	for (int p : common) {
	    if (p == a || p == b)
		continue;
	    double t;
	    if (edge.ClosestPointTo(points[p], &t) && t > 0.0 && t < 1.0 &&
		edge.PointAt(t).DistanceTo(points[p]) <= tol &&
		!splits.emplace(t, p).second)
		return false;
	}
	for (const auto &split : splits) {
	    if (!insert_arc(arcs, a, split.second))
		return false;
	    a = split.second;
	}
	if (!insert_arc(arcs, a, b))
	    return false;
	a = b;
    }
    if (!face.cut.empty()) {
	a = face.cut.back();
	for (int b : face.cut) {
	    if (!insert_arc(arcs, b, a))
		return false;
	    a = b;
	}
    }
    return arcs.empty() || single_loop(loop, arcs);
}


static bool
assemble(ON_Brep &out, const std::vector<Face> &faces, const Vertices &points,
    const std::set<int> &common, double tol)
{
    std::map<Arc, int> edges;
    std::vector<int> vertices(points.size(), -1);
    for (const Face &f : faces) {
	Loop loop;
	if (!remaining_loop(loop, f, points, common, tol))
	    return false;
	if (loop.empty())
	    continue;
	if (f.reversed)
	    std::reverse(loop.begin(), loop.end());

	// Use physical lengths for both parameter domains.  Along a long
	// face, a valid trim can collapse to a point in unit coordinates.
	std::unique_ptr<ON_Surface> surface(f.surface->DuplicateSurface());
	AffinePlanarSurface map = f.map;
	if (!surface || !surface->SetDomain(0, 0.0, map.m_u_direction.Length()) ||
	    !surface->SetDomain(1, 0.0, map.m_v_direction.Length()))
	    return false;
	map.m_u_domain = surface->Domain(0);
	map.m_v_domain = surface->Domain(1);
	ON_BrepFace &face = out.NewFace(out.AddSurface(surface.release()));
	face.m_bRev = f.reversed;
	ON_BrepLoop &wire = out.NewLoop(ON_BrepLoop::outer, face);

	for (int p : loop)
	    if (vertices[p] < 0)
		vertices[p] = out.NewVertex(points[p], 0.0).m_vertex_index;
	int p = loop.back();
	for (int q : loop) {
	    const Arc key = std::minmax(p, q);
	    auto entry = edges.emplace(key, -1);
	    if (entry.second) {
		ON_LineCurve *curve = new ON_LineCurve(points[p], points[q]);
		curve->SetDomain(0.0, 1.0);
		ON_BrepEdge &edge = out.NewEdge(out.m_V[vertices[p]],
		    out.m_V[vertices[q]], out.AddEdgeCurve(curve));
		entry.first->second = edge.m_edge_index;
	    }
	    ON_BrepEdge &edge = out.m_E[entry.first->second];
	    ON_2dPoint start, end;
	    if (!map.ParametersAt(points[p], start) ||
		!map.ParametersAt(points[q], end))
		return false;
	    ON_LineCurve *trim = new ON_LineCurve(start, end);
	    trim->SetDomain(0.0, 1.0);
	    out.NewTrim(edge, edge.m_vi[0] != vertices[p], wire,
		out.AddTrimCurve(trim));
	    p = q;
	}
    }
    return out.m_F.Count() > 0 && out.IsSolid();
}

} // namespace convex_union


bool
brep_boolean_convex_planes(const ON_Brep &solid,
    std::vector<ON_Plane> &planes, double tol)
{
    std::vector<convex_union::Face> faces;
    convex_union::Vertices points;
    if (!convex_union::read_faces(faces, points, solid, tol))
	return false;
    for (const auto &face : faces)
	planes.emplace_back(face.map.m_southwest, face.normal);
    return true;
}


bool
brep_boolean_thin_convex_union(ON_Brep &out, const ON_Brep &a, const ON_Brep &b,
    double tol)
{
    using namespace convex_union;
    Vertices points;
    std::vector<Face> faces;
    if (!(tol > 0.0) || !read_faces(faces, points, a, tol) ||
	!read_faces(faces, points, b, tol))
	return false;

    const size_t first_clip = a.m_F.Count();
    for (size_t i = 0; i < first_clip; ++i)
	faces[i].cut = faces[i].outer;
    for (size_t i = first_clip; i < faces.size(); ++i)
	if (!clip(points, faces, i, tol))
	    return false;

    std::set<int> common;
    for (const Face &f : faces)
	common.insert(f.cut.begin(), f.cut.end());
    if (common.size() < 4)
	return false;

    // The volume must lie inside every supporting plane and fit in
    // a modeling-tolerance slab along at least one of its facets.
    bool thin = false;
    for (const Face &f : faces) {
	double depth = 0.0;
	for (int k : common) {
	    double d = f.distance(points[k]);
	    if (d > tol)
		return false;
	    depth = std::max(depth, -d);
	}
	if (depth <= tol)
	    return false;
	if (!f.cut.empty() && depth <= BN_TOL_DIST)
	    thin = true;
    }
    return thin && assemble(out, faces, points, common, tol);
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// End:
// ex: shiftwidth=4 tabstop=8
