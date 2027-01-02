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
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <vector>

#include <manifold/manifold.h>
#include <manifold/polygon.h>

#include "boolean_planar.h"
#include "boolean_source.h"


bool
PlanarBooleanBuilder::AddFace(const ON_BrepFace &support, AffinePlanarSurface map,
    bool reversed, const std::vector<Loop> &loops)
{
    // Use physical lengths for both parameter domains. Along a long
    // face, a valid trim can collapse to a point in unit coordinates.
    std::unique_ptr<ON_Surface> surface(support.SurfaceOf()->DuplicateSurface());
    if (!surface || !surface->SetDomain(0, 0.0, map.m_u_direction.Length()) ||
	!surface->SetDomain(1, 0.0, map.m_v_direction.Length()))
	return false;
    map.m_u_domain = surface->Domain(0);
    map.m_v_domain = surface->Domain(1);
    ON_BrepFace &face = m_out.NewFace(m_out.AddSurface(surface.release()));
    face.m_bRev = reversed;
    copy_boolean_face_source(face, support);
    for (size_t i = 0; i < loops.size(); ++i) {
	const Loop &loop = loops[i];
	ON_BrepLoop &wire = m_out.NewLoop(i ? ON_BrepLoop::inner : ON_BrepLoop::outer, face);
	for (int p : loop)
	    if (m_vertices[p] < 0)
		m_vertices[p] = m_out.NewVertex(m_points[p], 0.0).m_vertex_index;

	int p = loop.back();
	for (int q : loop) {
	    auto entry = m_edges.emplace(std::minmax(p, q), -1);
	    if (entry.second) {
		ON_LineCurve *curve = new ON_LineCurve(m_points[p], m_points[q]);
		curve->SetDomain(0.0, 1.0);
		ON_BrepEdge &edge = m_out.NewEdge(m_out.m_V[m_vertices[p]],
		    m_out.m_V[m_vertices[q]], m_out.AddEdgeCurve(curve));
		entry.first->second = edge.m_edge_index;
	    }
	    ON_BrepEdge &edge = m_out.m_E[entry.first->second];
	    ON_2dPoint start, end;
	    if (!map.ParametersAt(m_points[p], start) ||
		!map.ParametersAt(m_points[q], end))
		return false;
	    ON_LineCurve *trim = new ON_LineCurve(start, end);
	    trim->SetDomain(0.0, 1.0);
	    m_out.NewTrim(edge, edge.m_vi[0] != m_vertices[p], wire,
		m_out.AddTrimCurve(trim));
	    p = q;
	}
    }
    return true;
}


namespace planar_boolean {

using Loop = PlanarBooleanBuilder::Loop;
using Arc = std::pair<int, int>;
using Mesh = manifold::MeshGL64;

struct Source {
    const ON_BrepFace *support;
    AffinePlanarSurface map;
    bool reversed;
    ON_BoundingBox bounds;
    ON_3dVector normal;

    double
    SupportGap(const Source &other) const
    {
	return fabs(ON_DotProduct(normal, other.map.m_southwest - map.m_southwest));
    }

    bool
    ContainsSupport(const Source &other, double tol) const
    {
	return SupportGap(other) <= tol &&
	    fabs(ON_DotProduct(normal, other.map.m_u_direction)) <= tol &&
	    fabs(ON_DotProduct(normal, other.map.m_v_direction)) <= tol;
    }
};


// An affine patch with straight trims is exactly a polygon. Its triangles
// are only a partition for computing incidence. Curved faces and even
// planar faces with curved edges must stay on the surface-intersection path.
static bool
operand(Mesh &mesh, std::vector<Source> &sources, const ON_Brep &solid,
    bool flip, const ON_3dPoint &origin, double tol, bool allow_convex)
{
    if (!solid.IsSolid())
	return false;
    for (int i = 0; i < solid.m_V.Count(); ++i) {
	const ON_3dVector p = solid.m_V[i].Point() - origin;
	mesh.vertProperties.insert(mesh.vertProperties.end(), {p.x, p.y, p.z});
    }

    for (int i = 0; i < solid.m_F.Count(); ++i) {
	const ON_BrepFace &face = solid.m_F[i];
	Source source;
	source.support = &face;
	source.reversed = face.m_bRev != flip;
	if (!affine_planar_surface_mapping(source.support->SurfaceOf(), source.map, tol))
	    return false;
	source.normal = ON_CrossProduct(source.map.m_u_direction, source.map.m_v_direction);
	if (!source.normal.Unitize())
	    return false;
	if (source.reversed)
	    source.normal = -source.normal;

	manifold::PolygonsIdx contours;
	size_t boundary_vertices = 0;
	for (int j = 0; j < face.LoopCount(); ++j) {
	    const ON_BrepLoop &loop = *face.Loop(j);
	    if (loop.TrimCount() < 3)
		return false;
	    contours.emplace_back();
	    boundary_vertices += loop.TrimCount();
	    for (int k = 0; k < loop.TrimCount(); ++k) {
		const ON_BrepTrim &trim = *loop.Trim(k);
		const ON_BrepEdge *edge = trim.Edge();
		if (!edge || edge->TrimCount() != 2 ||
		    trim.Degree() != 1 || trim.SpanCount() != 1 ||
		    edge->Degree() != 1 || edge->SpanCount() != 1)
		    return false;

		// A topologically valid edge can have a large stored
		// tolerance. Replacing it by the vertex chord is exact only
		// when both incident trims agree with it to roundoff.
		for (int end = 0; end < 2; ++end) {
		    const int edge_end = trim.m_bRev3d ? 1 - end : end;
		    const ON_3dPoint &point = solid.m_V[trim.m_vi[end]].point;
		    const ON_3dPoint uv = trim.PointAt(trim.Domain()[end]);
		    if (edge->PointAt(edge->Domain()[edge_end]).DistanceTo(point) > tol ||
			source.support->SurfaceOf()->PointAt(uv.x, uv.y).DistanceTo(point) > tol)
			return false;
		}
		const ON_3dPoint uv = trim.PointAtStart();
		source.bounds.Set(solid.m_V[trim.m_vi[0]].point, true);
		contours.back().push_back({{uv.x, uv.y}, trim.m_vi[0]});
	    }
	}
	if (contours.empty())
	    return false;
	constexpr double automatic_epsilon = -1.0;
	const auto triangles = manifold::TriangulateIdx(contours, automatic_epsilon, allow_convex);
	// A polygon with n boundary vertices and h holes has n + 2h - 2
	// triangles without Steiner points. Partial coverage is unsafe.
	const size_t holes = contours.size() - 1;
	if (triangles.size() != boundary_vertices + 2 * holes - 2)
	    return false;
	for (auto tri : triangles) {
	    if (face.m_bRev)
		std::swap(tri[0], tri[1]);
	    for (int k = 0; k < 3; ++k)
		mesh.triVerts.push_back(tri[k]);
	    mesh.faceID.push_back(sources.size());
	}
	sources.push_back(source);
    }
    return true;
}


static void
align_contact(Mesh &mesh, const std::vector<Source> &sources, const Source &plane,
    int axis, double level, double tol)
{
    // Only put vertices of coincident faces on the plane. A nearby
    // vertex of a different wall can bound a real sliver.
    for (size_t i = 0; i < mesh.NumTri(); ++i) {
	const Source &source = sources[mesh.faceID[i]];
	if (!plane.ContainsSupport(source, tol))
	    continue;
	for (int j = 0; j < 3; ++j) {
	    double &coord = mesh.vertProperties[3 * mesh.triVerts[3 * i + j] + axis];
	    if (fabs(coord - level) <= tol)
		coord = level;
	}
    }
}


// A sign error across a tilted contact can leave two opposite faces
// spanning an opening, or separate two pieces meeting along a wall.
// Use signed distance as one coordinate of the polygon computation.
// A shear keeps the other coordinates (and their flush cuts) intact.
struct ContactFrame {
    int axis = -1;
    const Source *plane = nullptr;
    ON_3dVector offset = ON_3dVector::ZeroVector;

    void
    Align(Mesh &mesh, const std::vector<Source> &sources, double tol) const
    {
	if (axis < 0)
	    return;
	const auto &normal = plane->normal;
	for (size_t i = 0; i < mesh.NumVert(); ++i) {
	    double *p = &mesh.vertProperties[3 * i];
	    p[axis] = ON_DotProduct(normal, ON_3dVector(p) - offset) / normal[axis];
	}
	align_contact(mesh, sources, *plane, axis, 0.0, tol);
    }

    void
    Restore(Mesh &mesh) const
    {
	if (axis < 0)
	    return;
	const auto &normal = plane->normal;
	for (size_t i = 0; i < mesh.NumVert(); ++i) {
	    double *p = &mesh.vertProperties[3 * i];
	    ON_3dVector point(p);
	    point[axis] = 0.0;
	    p[axis] -= ON_DotProduct(normal, point - offset) / normal[axis];
	}
    }
};


static ContactFrame
contact_frame(const std::vector<Source> &sources, int split,
    const ON_3dPoint &origin, double tol)
{
    ON_RTree tree(split);
    for (int i = 0; i < split; ++i) {
	const auto &box = sources[i].bounds;
	if (!tree.Insert(box.m_min, box.m_max, i))
	    return {};
    }
    const ON_3dVector pad(tol, tol, tol);
    // Reserve axes which already give flush contacts. Of the remaining
    // planes, the most oblique has the largest cancellation error.
    bool occupied[3] = {};
    const Source *tilted = nullptr;
    const Source *flush = nullptr;
    double largest_gap = 0.0;
    for (size_t i = split; i < sources.size(); ++i) {
	const Source &b = sources[i];
	ON_SimpleArray<int> candidates;
	tree.Search(b.bounds.m_min - pad, b.bounds.m_max + pad, candidates);
	for (int j = 0; j < candidates.Count(); ++j) {
	    const Source &a = sources[candidates[j]];
	    if (ON_DotProduct(a.normal, b.normal) >= 0.0 ||
		!a.ContainsSupport(b, tol) || !b.ContainsSupport(a, tol))
		continue;
	    const int axis = a.normal.MaximumCoordinateIndex();
	    if (fabs(a.normal[axis]) >= 1.0 - ON_EPSILON) {
		occupied[axis] = true;
		// Even axis-aligned supports can differ by roundoff.
		// The polygon difference then builds a wall too thin
		// to represent with valid OpenNURBS line segments.
		const double gap = a.SupportGap(b);
		// Even with identical supports, a vertex a few ulps
		// outside the opposite face can leave two internal sheets.
		// Use the frame for such gaps if no support offset needs
		// it. Vertices that only overlap cannot open a gap.
		const double separation = a.normal[axis] > 0.0 ?
		    b.bounds.m_max[axis] - a.bounds.m_min[axis] :
		    a.bounds.m_max[axis] - b.bounds.m_min[axis];
		if (gap > largest_gap || (!flush && separation > 0.0 && separation <= tol)) {
		    largest_gap = gap;
		    flush = &a;
		}
	    } else if (!tilted || a.normal.MaximumCoordinate() < tilted->normal.MaximumCoordinate())
		tilted = &a;
	}
    }
    ContactFrame frame;
    frame.plane = tilted ? tilted : flush;
    if (!frame.plane)
	return frame;
    frame.offset = frame.plane->map.m_southwest - origin;
    const auto &normal = frame.plane->normal;
    if (!tilted) {
	frame.axis = normal.MaximumCoordinateIndex();
	return frame;
    }

    // Bound amplification of the coordinate error by a factor of two.
    const double minimum_component = 0.5;
    for (int i = 0; i < 3; ++i) {
	if (!occupied[i] && fabs(normal[i]) >= minimum_component &&
	    (frame.axis < 0 || fabs(normal[i]) > fabs(normal[frame.axis])))
	    frame.axis = i;
    }
    return frame;
}


// Walk the remaining directed boundary in surface coordinates. A component
// needs one positive outer loop. Holes run in the opposite direction.
static bool
boundary_loops(std::vector<Loop> &loops, std::map<int, int> &next,
    const std::vector<ON_3dPoint> &points, const AffinePlanarSurface &map)
{
    const ON_3dVector normal = ON_CrossProduct(map.m_u_direction, map.m_v_direction);
    bool have_outer = false;
    while (!next.empty()) {
	Loop loop;
	const int start = next.begin()->first;
	int p = start;
	ON_3dVector area(0.0, 0.0, 0.0);
	do {
	    loop.push_back(p);
	    auto edge = next.find(p);
	    if (edge == next.end())
		return false;
	    const int q = edge->second;
	    area += ON_CrossProduct(points[p] - points[start], points[q] - points[start]);
	    p = q;
	    next.erase(edge);
	} while (p != start);
	if (loop.size() < 3)
	    return false;
	loops.emplace_back(std::move(loop));
	if (ON_DotProduct(area, normal) > 0.0) {
	    if (have_outer)
		return false;
	    loops.front().swap(loops.back());
	    have_outer = true;
	}
    }
    return have_outer;
}


// The two sides of every edge must use the same indices in opposite
// directions. Flood across internal diagonals only, so disconnected pieces
// of one source face become distinct trimmed faces on the original plane.
static bool
assemble(ON_Brep &out, const Mesh &mesh, const std::vector<Source> &sources,
    const ON_3dPoint &origin, double tol, int &fold)
{
    if (mesh.numProp != 3 || !mesh.mergeFromVert.empty() ||
	mesh.faceID.size() != mesh.NumTri() ||
	mesh.NumVert() > static_cast<size_t>(std::numeric_limits<int>::max()))
	return false;

    std::vector<ON_3dPoint> points;
    points.reserve(mesh.NumVert());
    for (size_t i = 0; i < mesh.NumVert(); ++i) {
	const ON_3dVector offset(&mesh.vertProperties[3 * i]);
	points.push_back(origin + offset);
    }

    // A cut across a diagonal can put two corners closer than
    // OpenNURBS permits for a line. Contract only an actual mesh edge,
    // never a gap between sheets. Use the same coordinate-dependent
    // coincidence test as ON_Line, and bound both endpoints' motion
    // to the midpoint. Abstain on chains of short edges.
    const auto vertex = [&mesh](size_t tri, int side) {
	return static_cast<int>(mesh.triVerts[3 * tri + side % 3]);
    };
    std::vector<int> representative(points.size(), -1);
    for (size_t i = 0; i < mesh.NumTri(); ++i) {
	for (int j = 0; j < 3; ++j) {
	    const int p = vertex(i, j), q = vertex(i, j + 1);
	    if (p >= q || !ON_PointsAreCoincident(points[p], points[q]))
		continue;
	    if (representative[p] >= 0 || representative[q] >= 0 ||
		points[p].DistanceTo(points[q]) > 2.0 * tol)
		return false;
	    representative[p] = representative[q] = p;
	}
    }
    for (size_t i = 0; i < points.size(); ++i) {
	const int p = representative[i];
	if (p >= 0 && p != static_cast<int>(i))
	    points[p] = ON_3dPoint::Midpoint(points[p], points[i]);
    }
    const auto corner = [&](size_t tri, int side) {
	const int p = vertex(tri, side);
	return representative[p] < 0 ? p : representative[p];
    };
    const auto arc = [&](size_t tri, int side) {
	return Arc(corner(tri, side), corner(tri, side + 1));
    };
    std::map<Arc, size_t> adjacent;
    std::vector<bool> seen(mesh.NumTri());
    for (size_t i = 0; i < mesh.NumTri(); ++i) {
	if (mesh.faceID[i] >= sources.size())
	    return false;
	const int p = corner(i, 0), q = corner(i, 1), r = corner(i, 2);
	if (p == q || q == r || r == p) {
	    seen[i] = true;
	    continue;
	}
	// The two incident triangles disappear. Check surviving triangles
	// at both ends for flips, including those retaining their indices.
	if (representative[p] >= 0 || representative[q] >= 0 || representative[r] >= 0) {
	    const auto normal = ON_CrossProduct(points[q] - points[p], points[r] - points[p]);
	    if (!(normal * sources[mesh.faceID[i]].normal > 0.0))
		return false;
	}
	for (int j = 0; j < 3; ++j)
	    if (!adjacent.emplace(arc(i, j), i).second)
		return false;
    }

    PlanarBooleanBuilder builder(out, points);
    std::vector<bool> separate(mesh.NumTri());
    for (size_t seed = 0; seed < mesh.NumTri();) {
	if (seen[seed]) {
	    ++seed;
	    continue;
	}
	const size_t id = mesh.faceID[seed];
	const Source &source = sources[id];
	std::vector<size_t> component(1, seed);
	seen[seed] = true;
	std::map<int, int> next;
	std::set<int> pinches;
	for (size_t i = 0; i < component.size(); ++i) {
	    for (int j = 0; j < 3; ++j) {
		Arc edge = arc(component[i], j);
		const auto other = adjacent.find(Arc(edge.second, edge.first));
		if (other == adjacent.end())
		    return false;
		const size_t neighbor = other->second;
		if (mesh.faceID[neighbor] == id && !separate[seed] && !separate[neighbor]) {
		    if (!seen[neighbor]) {
			seen[neighbor] = true;
			component.push_back(neighbor);
		    }
		    continue;
		}
		// A closed triangle mesh can still double back on itself.
		// Recompute the contact before turning it into trim loops.
		const Source &peer = sources[mesh.faceID[neighbor]];
		if ((source.normal + peer.normal).Length() <= ON_ZERO_TOLERANCE &&
		    source.ContainsSupport(peer, tol) && peer.ContainsSupport(source, tol)) {
		    fold = static_cast<int>(id);
		    return false;
		}
		if (source.reversed)
		    std::swap(edge.first, edge.second);
		if (!next.insert(edge).second)
		    pinches.insert(edge.first);
	    }
	}
	// A connected patch can touch itself at one vertex. Retain
	// the diagonals around that vertex and flood the remainder
	// again. Each retry isolates at least one more triangle.
	if (!pinches.empty()) {
	    for (size_t tri : component) {
		seen[tri] = false;
		for (int j = 0; j < 3; ++j)
		    if (pinches.count(corner(tri, j)))
			separate[tri] = true;
	    }
	    continue;
	}
	std::vector<Loop> loops;
	if (!boundary_loops(loops, next, points, source.map) ||
	    !builder.AddFace(*source.support, source.map, source.reversed, loops))
	    return false;
    }
    return out.IsSolid();
}


static bool
evaluate(ON_Brep &out, const ON_Brep &a, const ON_Brep &b,
    op_type operation, const ON_3dPoint &origin, double tol, bool allow_convex, int &fold)
{
    Mesh left, right;
    std::vector<Source> sources;
    if (!operand(left, sources, a, false, origin, tol, allow_convex) ||
	!operand(right, sources, b, operation == BOOLEAN_DIFF, origin, tol, allow_convex))
	return false;

    if (fold >= 0) {
	// The ordinary frame centers only one support. At another
	// flush joint the triangulations can still differ by a few ulps.
	// Give vertices on that support one common axial coordinate.
	const Source &support = sources[fold];
	const int axis = support.normal.MaximumCoordinateIndex();
	if (fabs(support.normal[axis]) < 1.0 - ON_EPSILON ||
	    support.bounds.Diagonal()[axis] > tol)
	    return false;
	const double level = support.map.m_southwest[axis] - origin[axis];
	align_contact(left, sources, support, axis, level, tol);
	align_contact(right, sources, support, axis, level, tol);
    }

    const ContactFrame frame = contact_frame(sources, a.m_F.Count(), origin, tol);
    frame.Align(left, sources, tol);
    frame.Align(right, sources, tol);
    const uint32_t id = manifold::Manifold::ReserveIDs(2);
    left.runOriginalID = {id};
    right.runOriginalID = {id + 1};
    left.runIndex = {0, left.triVerts.size()};
    right.runIndex = {0, right.triVerts.size()};
    const manifold::Manifold first(left), second(right);
    if (first.Status() != manifold::Manifold::Error::NoError ||
	second.Status() != manifold::Manifold::Error::NoError ||
	!(first.Volume() > 0.0) || !(second.Volume() > 0.0))
	return false;

    manifold::Manifold result;
    switch (operation) {
	case BOOLEAN_UNION:
	    result = first + second;
	    break;
	case BOOLEAN_DIFF:
	    result = first - second;
	    break;
	case BOOLEAN_INTERSECT:
	    result = first ^ second;
	    break;
	default:
	    return false;
    }
    if (result.Status() != manifold::Manifold::Error::NoError)
	return false;

    if (result.IsEmpty())
	return operation != BOOLEAN_UNION;
    Mesh mesh = result.GetMeshGL64();
    frame.Restore(mesh);
    return assemble(out, mesh, sources, origin, tol, fold);
}

} // namespace planar_boolean


bool
brep_boolean_planar(ON_Brep &out, const ON_Brep &a, const ON_Brep &b,
    op_type operation, const ON_3dPoint &origin, double tol, bool allow_convex)
{
    using namespace planar_boolean;
    // XOR can retain both orientations of one source face.
    if (operation == BOOLEAN_XOR)
	return false;

    int fold = -1;
    if (evaluate(out, a, b, operation, origin, tol, allow_convex, fold))
	return true;
    if (fold < 0)
	return false;
    out.Destroy();
    return evaluate(out, a, b, operation, origin, tol, allow_convex, fold);
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// End:
// ex: shiftwidth=4 tabstop=8
