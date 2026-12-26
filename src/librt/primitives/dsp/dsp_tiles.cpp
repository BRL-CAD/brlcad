/*                    D S P _ T I L E S . C P P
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
/** @file dsp_tiles.cpp
 *
 * Join clipped displacement maps along shared convex cell faces.
 */

#include "common.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "manifold/manifold.h"

#include "raytrace.h"
#include "bg/plane.h"
#include "brep.h"
#include "rt/primitives/arb8.h"
#include "../../librt_private.h"
#include "primitives/brep/primitive_brep.h"
#include "./dsp.h"


namespace dsp_partition {

using Mesh = manifold::MeshGL64;
using Solid = manifold::Manifold;
using Ring = std::vector<int>;
using Edge = std::pair<int, int>;
using Points = std::vector<ON_3dPoint>;

// Only one clipped mesh is resident at a time. Cap both the working
// set per map and the eventual B-Rep (roughly 4 GiB at this limit).
constexpr size_t max_samples = 512 * 1024;
constexpr size_t max_trims = 5 * 1024 * 1024;
constexpr size_t max_comparisons = 32 * 1024 * 1024;

struct Facet {
    Points corners;
    int panel = -1;
    int side = 0;

    int classify(const ON_3dPoint &p) const
    {
	return bg_orient3d(corners[0], corners[1], corners[2], p);
    }

    ON_3dVector normal() const
    {
	return ON_CrossProduct(corners[1] - corners[0], corners[2] - corners[0]);
    }
};


struct Cell {
    Points vertices;
    std::vector<Facet> facets;

    bool initialize(rt_arb_internal &arb, const bn_tol *tol)
    {
	int type, unique[RT_ARB_EDIT_MAX_VERTICES], duplicates[11];
	if (!rt_arb_get_cgtype(&type, &arb, tol, unique, duplicates) || type < ARB4 || type > ARB8)
	    return false;
	// Insist on exactly coincident repeated corners and planar,
	// convex masks. Rounded ARBs can require a different partition.
	for (const auto &corner : arb.pt) {
	    const ON_3dPoint p(corner);
	    if (!p.IsValid())
		return false;
	    // Leave exponent range for the exact determinant products.
	    constexpr int exponent_limit = std::numeric_limits<double>::max_exponent / 4;
	    for (int axis = 0; axis < 3; ++axis) {
		int exponent;
		std::frexp(p[axis], &exponent);
		if (std::abs(exponent) > exponent_limit)
		    return false;
	    }
	    if (std::find(vertices.begin(), vertices.end(), p) == vertices.end())
		vertices.push_back(p);
	}
	if (vertices.size() != static_cast<size_t>(type))
	    return false;

	static constexpr int indices[][RT_ARB_EDIT_MAX_FACES * RT_ARB_EDIT_MAX_FACE_VERTICES] =
	    rt_arb_faces;
	const auto &faces = indices[type - ARB4];
	for (size_t i = 0; i < std::size(faces) && faces[i] >= 0; i += RT_ARB_EDIT_MAX_FACE_VERTICES) {
	    Facet face;
	    auto &ring = face.corners;
	    for (int k = 0; k < RT_ARB_EDIT_MAX_FACE_VERTICES; ++k) {
		const ON_3dPoint p(arb.pt[faces[i + k]]);
		if (std::find(ring.begin(), ring.end(), p) == ring.end())
		    ring.push_back(p);
	    }
	    if (ring.size() < 3 || (ring.size() == 4 && face.classify(ring.back())))
		return false;
	    int sign = 0;
	    for (const auto &p : vertices)
		sign += face.classify(p);
	    if (std::abs(sign) != static_cast<int>(vertices.size() - ring.size()) || !sign)
		return false;
	    if (sign > 0)
		std::reverse(ring.begin(), ring.end());
	    facets.push_back(std::move(face));
	}
	return true;
    }

    bool separated(const Cell &other) const
    {
	// Cells pointing away from one another may only share a tip,
	// with no facet strictly separating the two.
	for (int axis = 0; axis < 3; ++axis) {
	    const auto less = [axis](const auto &a, const auto &b) { return a[axis] < b[axis]; };
	    const double high = (*std::max_element(vertices.begin(), vertices.end(), less))[axis];
	    const double low = (*std::min_element(other.vertices.begin(), other.vertices.end(), less))[axis];
	    if (high <= low && std::count_if(vertices.begin(), vertices.end(),
			[&](const auto &p) { return p[axis] >= high; }) < 3)
		return true;
	}

	for (const auto &face : facets) {
	    size_t contacts = 0;
	    bool outside = true;
	    for (const auto &p : other.vertices) {
		const int side = face.classify(p);
		if (side < 0)
		    outside = false;
		if (!side)
		    ++contacts;
	    }
	    if (outside && contacts < 3)
		return true;
	}
	return false;
    }
};


static Edge
reverse_edge(Edge e)
{
    return {e.second, e.first};
}


static Edge
undirected(Edge e)
{
    return std::min(e, reverse_edge(e));
}


struct Interface {
    // Use a single projection for both sides. The positive winding
    // in this frame belongs to the first cell.
    int x, y;
    std::set<Edge> borders[2];

    explicit Interface(const ON_3dVector &normal)
    {
	const int axis = normal.MaximumCoordinateIndex();
	x = (axis + 1) % 3;
	y = (axis + 2) % 3;
	if (normal[axis] < 0.0)
	    std::swap(x, y);
    }

    bool inside(const ON_3dPoint &p, int side, const Points &points) const
    {
	bool interior = false;
	for (auto edge : borders[side]) {
	    const auto &a = points[edge.first], &b = points[edge.second];
	    if ((a[y] > p[y]) == (b[y] > p[y]))
		continue;
	    if ((a[x] - p[x]) + (b[x] - a[x]) * ((p[y] - a[y]) / (b[y] - a[y])) > 0.0)
		interior = !interior;
	}
	return interior;
    }
};


// Interior overlap or only partial face coincidence requires the general
// Boolean. A complete common facet certifies the separating plane.
static bool
pair_cells(Cell &a, Cell &b, std::vector<Interface> &panels, double limit)
{
    // Rotations of a common mask can round a shared corner differently
    // on each side. Bound the correspondence by both coordinate precision
    // and modeling tolerance. Do not move the planes used for clipping.
    const auto same = [limit](const ON_3dPoint &p, const ON_3dPoint &q) {
	const double scale = std::max(p.MaximumCoordinate(), q.MaximumCoordinate());
	constexpr double roundoff = 4.0 * std::numeric_limits<double>::epsilon();
	return p.DistanceTo(q) <= std::min(limit, roundoff * scale);
    };
    for (auto &f : a.facets) {
	for (auto &g : b.facets) {
	    if (!std::is_permutation(f.corners.begin(), f.corners.end(),
			g.corners.begin(), g.corners.end(), same))
		continue;
	    if (f.panel >= 0 || g.panel >= 0 || f.normal() * g.normal() >= 0.0)
		return false;
	    f.panel = g.panel = panels.size();
	    g.side = 1;
	    panels.emplace_back(f.normal());
	    return true;
	}
    }
    return a.separated(b) || b.separated(a);
}


// Each clipped triangle must still lie on its original supporting
// plane. Manifold's relative epsilon can exceed the model tolerance
// by orders of magnitude for large maps.
static ON_3dPoint
corner(const Mesh &mesh, size_t offset)
{
    return ON_3dPoint(&mesh.vertProperties[3 * mesh.triVerts[offset]]);
}


static bool
supported(const Mesh &mesh, size_t offset, const Mesh &source, double limit)
{
    const size_t t = mesh.faceID[offset / 3];
    if (t >= source.NumTri())
	return false;
    const auto a = corner(source, 3 * t);
    ON_3dVector n = ON_CrossProduct(corner(source, 3 * t + 1) - a, corner(source, 3 * t + 2) - a);
    if (!n.Unitize())
	return false;
    const auto p = corner(mesh, offset), q = corner(mesh, offset + 1), r = corner(mesh, offset + 2);
    const auto area = ON_CrossProduct(q - p, r - p);
    return (area * n > 0.0 || area.IsZero()) &&
	std::abs((p - a) * n) <= limit && std::abs((q - a) * n) <= limit &&
	std::abs((r - a) * n) <= limit;
}


struct Partition {
    Points points;
    std::vector<Ring> faces;
    std::vector<Interface> panels;
    std::map<Edge, Ring> cuts;
    std::multimap<double, int> boundary;
    double limit;

    explicit Partition(double tolerance) : limit(tolerance) {}

    // Only identify vertices on a certified shared face, never nearby
    // independent roof vertices. Every incident face uses the same ID.
    int vertex(const ON_3dPoint &p, bool seam)
    {
	const int id = points.size();
	if (seam) {
	    auto it = boundary.lower_bound(p.x - limit);
	    for (; it != boundary.end() && it->first <= p.x + limit; ++it) {
		if (p.DistanceTo(points[it->second]) <= limit)
		    return it->second;
	    }
	    boundary.emplace(p.x, id);
	}
	points.push_back(p);
	return id;
    }

    bool collect(const Cell &cell, const Mesh &map, const Mesh &mask, const Ring &facet,
	    const Mesh &mesh)
    {
	if (mesh.NumTri() > max_trims / 3 - faces.size() ||
	    mesh.faceID.size() != mesh.NumTri())
	    return false;
	std::vector<const Facet *> walls(mesh.NumTri());
	std::vector<bool> seam(mesh.NumVert());
	for (size_t run = 0; run < mesh.NumRun(); ++run) {
	    const auto id = mesh.runOriginalID[run];
	    const bool from_mask = id == mask.runOriginalID.front();
	    if (!from_mask && id != map.runOriginalID.front())
		return false;
	    for (size_t i = mesh.runIndex[run]; i < mesh.runIndex[run + 1]; i += 3) {
		if (!supported(mesh, i, from_mask ? mask : map, limit))
		    return false;
		if (!from_mask)
		    continue;
		const auto &f = cell.facets[facet[mesh.faceID[i / 3]]];
		if (f.panel < 0)
		    continue;
		walls[i / 3] = &f;
		for (size_t k = i; k < i + 3; ++k)
		    seam[mesh.triVerts[k]] = true;
	    }
	}

	Ring indices;
	for (size_t i = 0; i < mesh.NumVert(); ++i)
	    indices.push_back(vertex(ON_3dPoint(&mesh.vertProperties[3 * i]), seam[i]));
	for (size_t i = 0; i < mesh.NumTri(); ++i) {
	    const auto *f = walls[i];
	    int v[3];
	    for (int k = 0; k < 3; ++k)
		v[k] = indices[mesh.triVerts[3 * i + k]];
	    if (v[0] == v[1] || v[1] == v[2] || v[2] == v[0])
		return false;
	    // A clip through a grid vertex can leave a collinear
	    // triangle. Its middle vertex splits the opposing side.
	    const auto u = points[v[1]] - points[v[0]], w = points[v[2]] - points[v[0]];
	    if (!f && ON_CrossProduct(u, w).IsZero()) {
		int middle = 0;
		if (u * w > 0.0)
		    middle = u.LengthSquared() < w.LengthSquared() ? 1 : 2;
		if (!on_edge({v[(middle + 1) % 3], v[(middle + 2) % 3]}, v[middle]))
		    return false;
		continue;
	    }
	    if (!f) {
		faces.emplace_back(v, v + 3);
		continue;
	    }
	    // Discard the triangulation of the interface. Only its
	    // directed boundary participates in the common refinement.
	    auto &border = panels[f->panel].borders[f->side];
	    for (int k = 0; k < 3; ++k) {
		const Edge e{v[k], v[(k + 1) % 3]};
		if (!border.erase(reverse_edge(e)) && !border.insert(e).second)
		    return false;
	    }
	}
	return true;
    }

    bool clip(const Cell &cell, const ON_Mesh &grid)
    {
	Mesh map, mask;
	Ring facet;
	for (int i = 0; i < grid.m_dV.Count(); ++i) {
	    const auto &p = grid.m_dV[i];
	    map.vertProperties.insert(map.vertProperties.end(), {p.x, p.y, p.z});
	}
	for (int i = 0; i < grid.m_F.Count(); ++i) {
	    const auto *v = grid.m_F[i].vi;
	    map.triVerts.insert(map.triVerts.end(), v, v + 3);
	}
	const auto &v = cell.vertices;
	for (const auto &p : v)
	    mask.vertProperties.insert(mask.vertProperties.end(), {p.x, p.y, p.z});
	for (size_t i = 0; i < cell.facets.size(); ++i) {
	    const auto &ring = cell.facets[i].corners;
	    for (size_t k = 2; k < ring.size(); ++k) {
		for (const auto &p : {ring[0], ring[k - 1], ring[k]})
		    mask.triVerts.push_back(std::find(v.begin(), v.end(), p) - v.begin());
		facet.push_back(i);
	    }
	}
	for (auto *m : {&map, &mask}) {
	    m->runOriginalID.push_back(Solid::ReserveIDs(1));
	    m->runIndex = {0, m->triVerts.size()};
	}
	const Solid tile = Solid(map) ^ Solid(mask);
	return tile.Status() == Solid::Error::NoError && !tile.IsEmpty() &&
	    collect(cell, map, mask, facet, tile.GetMeshGL64());
    }

    void split(Edge e, int id)
    {
	if (e.first != id && e.second != id)
	    cuts[undirected(e)].push_back(id);
    }

    bool on_edge(Edge e, int id)
    {
	const auto &a = points[e.first];
	const auto dir = points[e.second] - a;
	const double t = ((points[id] - a) * dir) / dir.LengthSquared();
	if (t < 0.0 || t > 1.0 || points[id].DistanceTo(a + t * dir) > limit)
	    return false;
	split(e, id);
	return true;
    }

    // An endpoint on the opposite edge includes the collinear case.
    // Otherwise a transverse crossing creates one vertex for both edges.
    bool intersect(Edge a, Edge b)
    {
	const auto &p = points[a.first], &q = points[b.first];
	for (int k = 0; k < 3; ++k) {
	    const double r = points[a.second][k], s = points[b.second][k];
	    if (std::max(p[k], r) + limit < std::min(q[k], s) ||
		std::max(q[k], s) + limit < std::min(p[k], r))
		return true;
	}
	bool hit = on_edge(a, b.first);
	hit |= on_edge(a, b.second);
	hit |= on_edge(b, a.first);
	hit |= on_edge(b, a.second);
	if (hit)
	    return true;
	const auto u = points[a.second] - p, v = points[b.second] - q;
	const auto n = ON_CrossProduct(u, v);
	const double norm = n.LengthSquared();
	if (norm <= 0.0)
	    return true;
	const double t = (ON_CrossProduct(q - p, v) * n) / norm;
	const double s = (ON_CrossProduct(q - p, u) * n) / norm;
	if (t > 0.0 && t < 1.0 && s > 0.0 && s < 1.0) {
	    const auto point = p + t * u;
	    if (point.DistanceTo(q + s * v) > limit)
		return false;
	    const int id = vertex(point, true);
	    split(a, id);
	    split(b, id);
	}
	return true;
    }

    // Collinear triangles can form chains. A split of a subedge
    // applies even if its parent is the only edge on the opposite face.
    bool append(Ring &ring, Edge edge) const
    {
	std::vector<Edge> pending;
	for (;;) {
	    const auto found = cuts.find(undirected(edge));
	    if (found == cuts.end()) {
		ring.push_back(edge.first);
	    } else {
		const auto &ids = found->second;
		int end = edge.second;
		for (size_t i = 0; i < ids.size(); ++i) {
		    const int v = ids[edge.first < edge.second ? ids.size() - 1 - i : i];
		    pending.emplace_back(v, end);
		    end = v;
		}
		pending.emplace_back(edge.first, end);
	    }
	    if (ring.size() + pending.size() > max_trims)
		return false;
	    if (pending.empty())
		return true;
	    edge = pending.back();
	    pending.pop_back();
	}
    }

    bool loops(const Interface &panel, const std::multimap<int, int> &links, int winding)
    {
	// A crossing can leave several exits at one point. Follow the
	// first one clockwise from the reverse edge for a CCW boundary.
	const int x = panel.x, y = panel.y;
	std::map<Edge, Edge> next;
	for (const auto &link : links) {
	    const int a = link.first, b = link.second;
	    const auto u = points[a] - points[b];
	    auto range = links.equal_range(b);
	    int exit = -1;
	    double best = std::numeric_limits<double>::infinity();
	    for (auto it = range.first; it != range.second; ++it) {
		const auto v = points[it->second] - points[b];
		double angle = std::atan2(winding * (u[y] * v[x] - u[x] * v[y]),
		    u[x] * v[x] + u[y] * v[y]);
		if (angle <= 0.0)
		    angle += ON_2PI;
		if (angle < best) {
		    best = angle;
		    exit = it->second;
		}
	    }
	    if (exit < 0)
		return false;
	    next.emplace(link, Edge{b, exit});
	}
	while (!next.empty()) {
	    Ring loop;
	    const Edge first = next.begin()->first;
	    Edge e = first;
	    const auto &origin = points[first.first];
	    double area = 0.0;
	    do {
		auto it = next.find(e);
		if (it == next.end())
		    return false;
		const auto u = points[e.first] - origin, v = points[e.second] - origin;
		area += u[x] * v[y] - u[y] * v[x];
		loop.push_back(e.first);
		e = it->second;
		next.erase(it);
	    } while (e != first);
	    // The polygon builder takes one outer loop per face.
	    // A hole may not be filled with an independent cap.
	    if (loop.size() < 3 || winding * area <= 0.0 ||
		std::set<int>(loop.begin(), loop.end()).size() != loop.size())
		return false;
	    faces.push_back(std::move(loop));
	}
	return true;
    }

    bool expose(const Interface &panel)
    {
	std::map<Edge, int> pieces;
	for (int side : {0, 1}) {
	    for (auto edge : panel.borders[side]) {
		Ring ids;
		if (!append(ids, edge))
		    return false;
		ids.push_back(edge.second);
		for (size_t i = 1; i < ids.size(); ++i) {
		    const Edge e{ids[i - 1], ids[i]};
		    if (!pieces.erase(reverse_edge(e)) && !pieces.emplace(e, side).second)
			return false;
		}
	    }
	}
	// Along each split segment the other cell's occupancy is
	// constant. If it is occupied, the exposed wall faces back
	// into this cell. Its boundary direction stays unchanged.
	std::multimap<int, int> links[2];
	for (const auto &piece : pieces) {
	    const auto e = piece.first;
	    const auto &p = points[e.first], &q = points[e.second];
	    int side = piece.second;
	    if (panel.inside(p + 0.5 * (q - p), 1 - side, points))
		side = 1 - side;
	    links[side].insert(e);
	}
	return loops(panel, links[0], 1) && loops(panel, links[1], -1);
    }

    bool join()
    {
	// A split on a three-cell junction also belongs to the other
	// panels and to the roof. Collect all cuts before emitting faces.
	size_t remaining = max_comparisons;
	for (const auto &panel : panels) {
	    const auto &a = panel.borders[0], &b = panel.borders[1];
	    if (!a.empty() && b.size() > remaining / a.size())
		return false;
	    remaining -= a.size() * b.size();
	    for (auto e : a)
		for (auto f : b)
		    if (!intersect(e, f))
			return false;
	}
	for (auto &cut : cuts) {
	    const auto &p = points[cut.first.first];
	    auto &ids = cut.second;
	    std::sort(ids.begin(), ids.end(), [&](int a, int b) {
		return (points[a] - p).LengthSquared() < (points[b] - p).LengthSquared();
	    });
	    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
	}
	Ring split_face;
	for (auto &face : faces) {
	    split_face.clear();
	    int previous = face.back();
	    for (int v : face) {
		if (!append(split_face, {previous, v}))
		    return false;
		previous = v;
	    }
	    if (split_face.size() > face.size())
		face.swap(split_face);
	}
	for (const auto &panel : panels)
	    if (!expose(panel))
		return false;
	return true;
    }
};


// Solid edges alone do not rule out two disjoint fans touching at a
// welded vertex. Every edge here is straight with two opposed uses.
static bool
check_boundary(const ON_Brep &solid, double limit)
{
    for (int i = 0; i < solid.m_V.Count(); ++i) {
	const auto &vertex = solid.m_V[i];
	const int degree = vertex.m_ei.Count();
	if (!degree)
	    return false;
	const auto &edge = solid.m_E[vertex.m_ei[0]];
	const int first = edge.m_ti[solid.m_T[edge.m_ti[0]].m_vi[0] == i ? 0 : 1];
	int current = first;
	for (int j = 0; j < degree; ++j) {
	    const auto &trim = solid.m_T[current];
	    const auto uv = trim.PointAtStart();
	    if (trim.m_vi[0] != i || trim.Face()->PointAt(uv.x, uv.y).DistanceTo(vertex.point) > limit)
		return false;
	    const auto &uses = solid.m_E[trim.m_ei].m_ti;
	    current = solid.NextTrim(uses[uses[0] == current ? 1 : 0]);
	    if (current < 0 || (current == first) != (j + 1 == degree))
		return false;
	}
    }
    return true;
}

} // namespace dsp_partition


bool
_rt_dsp_brep_tiles(ON_Brep &result, rt_dsp_clip *tiles, size_t count,
    const struct bn_tol *tol, double &displacement, const ON_Sphere *sphere)
{
    // Budget roundoff for clipping, matching vertices, splitting both
    // uses and lifting the two trims. Do not use the full model tolerance
    // to merge distinct features of small parts.
    double extent = 0.0;
    for (size_t i = 0; i < count; ++i)
	for (const auto &p : tiles[i].mask.pt)
	    extent = std::max(extent, ON_3dPoint(p).MaximumCoordinate());
    constexpr double roundoff = 32.0 * std::numeric_limits<double>::epsilon();
    constexpr double stages = 8.0;
    const double limit = std::min(tol->dist / stages, extent * roundoff);
    if (!std::isfinite(limit) || limit <= 0.0)
	return false;
    dsp_partition::Partition partition(limit);
    std::vector<dsp_partition::Cell> cells(count);
    for (size_t i = 0; i < count; ++i) {
	if (!cells[i].initialize(tiles[i].mask, tol))
	    return false;
	for (size_t k = 0; k < i; ++k)
	    if (!dsp_partition::pair_cells(cells[k], cells[i], partition.panels, partition.limit))
		return false;
    }
    if (partition.panels.empty())
	return false;
    for (size_t i = 0; i < count; ++i) {
	const auto *dsp = rt_dsp_internal_from_ip(&tiles[i].map);
	ON_Mesh mesh;
	if (!dsp || dsp->dsp_xcnt > dsp_partition::max_samples / dsp->dsp_ycnt ||
	    !_rt_dsp_boundary_mesh(mesh, dsp) || !partition.clip(cells[i], mesh))
	    return false;
    }
    if (!partition.join())
	return false;
    const bool built = sphere ?
	_rt_brep_sphere_cut(result, *sphere, partition.points, partition.faces, limit, dsp_partition::max_trims) :
	rt_brep_from_shared_edges(result, partition.points, partition.faces, bn_mat_identity, dsp_partition::max_trims);
    if (!built || !dsp_partition::check_boundary(result, limit)) {
	result.Destroy();
	return false;
    }
    displacement = limit * stages;
    return true;
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
