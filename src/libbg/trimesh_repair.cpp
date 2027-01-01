/*                T R I M E S H _ R E P A I R . C P P
 * BRL-CAD
 *
 * Copyright (c) 2025 United States Government as represented by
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
/** @file trimesh_repair.cpp
 *
 * Implementation of bg_trimesh_repair: repair a non-manifold triangle mesh
 * using the Geometric Tools Engine (GTE) mesh repair and hole-filling routines
 * bundled inside libbg.
 */

#include "common.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <queue>
#include <set>
#include <utility>
#include <vector>

#include <Mathematics/Vector3.h>
#include <Mathematics/MeshRepair.h>
#include <Mathematics/MeshHoleFilling.h>
#include <Mathematics/MeshPreprocessing.h>
#include <Mathematics/MeshValidation.h>

#include "manifold/manifold.h"

#include "vmath.h"
#include "bu/malloc.h"
#include "bg/trimesh.h"
#include "RTree.h"

/* --------------------------------------------------------------------------
 * Internal helpers (mirrors analogous helpers in librt/primitives/bot/repair.cpp
 * but operating on bare GTE types rather than rt_bot_internal).
 * -------------------------------------------------------------------------- */

namespace {
class TrimeshComponents {
    std::vector<int> parents;
public:
    explicit TrimeshComponents(size_t count) : parents(count, -1) {}

    int root(int item) const
    {
	while (parents[(size_t)item] >= 0)
	    item = parents[(size_t)item];
	return item;
    }

    void unite(int a, int b)
    {
	a = root(a);
	b = root(b);
	if (a == b)
	    return;
	if (parents[(size_t)a] > parents[(size_t)b])
	    std::swap(a, b);
	parents[(size_t)a] += parents[(size_t)b];
	parents[(size_t)b] = a;
    }
};
}

static size_t
trimesh_topology_defect_score(
	std::vector<std::array<int32_t, 3>> const&, size_t);

static double
trimesh_gte_bbox_diag(std::vector<gte::Vector3<double>> const& verts)
{
    if (verts.empty())
	return 0.0;

    double mn[3] = { verts[0][0], verts[0][1], verts[0][2] };
    double mx[3] = { verts[0][0], verts[0][1], verts[0][2] };
    for (auto const& v : verts) {
	for (int c = 0; c < 3; c++) {
	    if (v[c] < mn[c]) mn[c] = v[c];
	    if (v[c] > mx[c]) mx[c] = v[c];
	}
    }
    double dx = mx[0]-mn[0], dy = mx[1]-mn[1], dz = mx[2]-mn[2];
    return std::sqrt(dx*dx + dy*dy + dz*dz);
}

static double
trimesh_gte_area(std::vector<gte::Vector3<double>> const& verts,
		 std::vector<std::array<int32_t, 3>> const& tris)
{
    double area = 0.0;
    for (auto const& tri : tris) {
	gte::Vector3<double> const& p0 = verts[tri[0]];
	gte::Vector3<double> const& p1 = verts[tri[1]];
	gte::Vector3<double> const& p2 = verts[tri[2]];
	gte::Vector3<double> e1 = p1 - p0;
	gte::Vector3<double> e2 = p2 - p0;
	gte::Vector3<double> cr = gte::Cross(e1, e2);
	area += gte::Length(cr) * 0.5;
    }
    return area;
}

static bool
trimesh_triangle_degenerate(
	std::vector<gte::Vector3<double>> const& vertices,
	std::array<int32_t, 3> const& triangle, double flat_tol = 0.0)
{
    gte::Vector3<double> e01 = vertices[triangle[1]] - vertices[triangle[0]];
    gte::Vector3<double> e02 = vertices[triangle[2]] - vertices[triangle[0]];
    gte::Vector3<double> e12 = vertices[triangle[2]] - vertices[triangle[1]];
    double longest_squared = std::max(gte::Dot(e01, e01),
	std::max(gte::Dot(e02, e02), gte::Dot(e12, e12)));
    if (!(longest_squared > 0.0))
	return true;
    const double area_roundoff = 64.0 * std::numeric_limits<double>::epsilon();
    double doubled_area = gte::Length(gte::Cross(e01, e02));
    return !(doubled_area > area_roundoff * longest_squared) ||
	(flat_tol > 0.0 && doubled_area <= flat_tol * std::sqrt(longest_squared));
}

static size_t
trimesh_remove_geometric_degenerate(
	std::vector<gte::Vector3<double>> const& vertices,
	std::vector<std::array<int32_t, 3>>& triangles)
{
    const size_t before = triangles.size();
    triangles.erase(std::remove_if(triangles.begin(), triangles.end(),
	[&vertices](std::array<int32_t, 3> const& triangle) {
	    return trimesh_triangle_degenerate(vertices, triangle);
	}), triangles.end());
    return before - triangles.size();
}

static void
trimesh_repair_triangle_bounds(double minimum[3], double maximum[3],
	const std::vector<gte::Vector3<double>> &vertices,
	const std::array<int32_t, 3> &triangle, double padding = 0.0)
{
    for (int axis = 0; axis < 3; ++axis) {
	minimum[axis] = std::numeric_limits<double>::infinity();
	maximum[axis] = -std::numeric_limits<double>::infinity();
    }
    for (int corner = 0; corner < 3; ++corner) {
	const gte::Vector3<double> &point = vertices[(size_t)triangle[corner]];
	for (int axis = 0; axis < 3; ++axis) {
	    minimum[axis] = std::min(minimum[axis], point[axis] - padding);
	    maximum[axis] = std::max(maximum[axis], point[axis] + padding);
	}
    }
}

static bool
trimesh_repair_collect_candidate(size_t triangle, void *context)
{
    std::vector<size_t> *candidates =
	(std::vector<size_t> *)context;
    candidates->push_back(triangle);
    return true;
}

static size_t
trimesh_reject_intersecting_new_components(
	std::vector<gte::Vector3<double>> const& vertices,
	std::vector<std::array<int32_t, 3>>& triangles,
	size_t first_new_face, bool allow_self_intersections)
{
    if (first_new_face >= triangles.size())
	return 0;
    if (allow_self_intersections)
	return 0;

    typedef std::pair<int32_t, int32_t> edge_key;
    const size_t new_face_count = triangles.size() - first_new_face;
    std::vector<size_t> parent(new_face_count);
    for (size_t face = 0; face < new_face_count; ++face)
	parent[face] = face;
    auto find_root = [&parent](size_t member) {
	size_t root = member;
	while (parent[root] != root)
	    root = parent[root];
	while (parent[member] != member) {
	    const size_t next = parent[member];
	    parent[member] = root;
	    member = next;
	}
	return root;
    };
    const auto key = [](int32_t first, int32_t second) {
	return first < second ? edge_key(first, second) :
	    edge_key(second, first);
    };
    std::map<edge_key, size_t> edge_owner;
    for (size_t face = first_new_face; face < triangles.size(); ++face) {
	const size_t member = face - first_new_face;
	for (int edge = 0; edge < 3; ++edge) {
	    const edge_key current = key(triangles[face][edge],
		triangles[face][(edge + 1) % 3]);
	    const auto inserted = edge_owner.insert(
		std::make_pair(current, member));
	    if (inserted.second)
		continue;
	    const size_t first_root = find_root(member);
	    const size_t second_root = find_root(inserted.first->second);
	    if (first_root != second_root)
		parent[std::max(first_root, second_root)] =
		    std::min(first_root, second_root);
	}
    }
    for (size_t face = 0; face < new_face_count; ++face)
	parent[face] = find_root(face);

    std::vector<bool> rejected_component(new_face_count, false);
    RTree<size_t, double, 3> triangle_index;
    for (size_t face = 0; face < triangles.size(); ++face) {
	double minimum[3], maximum[3];
	trimesh_repair_triangle_bounds(minimum, maximum, vertices, triangles[face]);
	if (face >= first_new_face) {
	    std::vector<size_t> candidates;
	    triangle_index.Search(minimum, maximum,
		trimesh_repair_collect_candidate, &candidates);
	    for (size_t candidate : candidates) {
		if (!gte::MeshValidation<double>::IntersectBeyondSharedFeature(
			vertices, triangles[face], triangles[candidate]))
		    continue;
		rejected_component[parent[face - first_new_face]] = true;
		if (candidate >= first_new_face)
		    rejected_component[parent[candidate - first_new_face]] =
			true;
	    }
	}
	triangle_index.Insert(minimum, maximum, face);
    }

    std::vector<std::array<int32_t, 3>> accepted;
    accepted.reserve(triangles.size());
    accepted.insert(accepted.end(), triangles.begin(),
	triangles.begin() + (ptrdiff_t)first_new_face);
    size_t rejected_faces = 0;
    for (size_t face = first_new_face; face < triangles.size(); ++face) {
	if (rejected_component[parent[face - first_new_face]]) {
	    rejected_faces++;
	    continue;
	}
	accepted.push_back(triangles[face]);
    }
    if (rejected_faces)
	triangles.swap(accepted);
    return rejected_faces;
}

static size_t
trimesh_split_hanging_boundary_edges(
	std::vector<gte::Vector3<double>> const& vertices,
	std::vector<std::array<int32_t, 3>>& triangles, double tolerance)
{
    if (!(tolerance > 0.0) || triangles.empty())
	return 0;
    typedef std::pair<int32_t, int32_t> edge_key;
    std::map<edge_key, size_t> edge_counts;
    const auto key = [](int32_t first, int32_t second) {
	return first < second ? edge_key(first, second) :
	    edge_key(second, first);
    };
    for (std::array<int32_t, 3> const& triangle : triangles) {
	for (int edge = 0; edge < 3; ++edge)
	    edge_counts[key(triangle[edge], triangle[(edge + 1) % 3])]++;
    }
    std::set<edge_key> unmatched_edges;
    std::set<int32_t> boundary_vertices;
    for (auto const& edge : edge_counts) {
	if (edge.second != 1)
	    continue;
	unmatched_edges.insert(edge.first);
	boundary_vertices.insert(edge.first.first);
	boundary_vertices.insert(edge.first.second);
    }
    if (unmatched_edges.empty())
	return 0;

    /* A scan of every boundary vertex for every open edge is quadratic even
     * when the boundaries are far apart.  The index only filters candidates;
     * the segment-distance and endpoint tests below still decide each split. */
    RTree<int32_t, double, 3> boundary_index;
    for (int32_t point : boundary_vertices) {
	const double location[3] = {vertices[point][0], vertices[point][1],
	    vertices[point][2]};
	boundary_index.Insert(location, location, point);
    }

    std::vector<std::array<int32_t, 3>> output;
    output.reserve(triangles.size());
    size_t added = 0;
    const double tolerance_squared = tolerance * tolerance;
    /* The squared-distance predicate can underflow for very small inputs.
     * Its spatial filter must include that uncertainty as well. */
    const double search_radius = std::max(tolerance,
	std::sqrt(std::numeric_limits<double>::min()));
    for (std::array<int32_t, 3> const& triangle : triangles) {
	bool split = false;
	for (int edge = 0; edge < 3 && !split; ++edge) {
	    const int32_t first = triangle[edge];
	    const int32_t second = triangle[(edge + 1) % 3];
	    const int32_t opposite = triangle[(edge + 2) % 3];
	    if (unmatched_edges.find(key(first, second)) ==
		    unmatched_edges.end())
		continue;
	    gte::Vector3<double> segment =
		vertices[second] - vertices[first];
	    const double length_squared = gte::Dot(segment, segment);
	    if (!(length_squared > tolerance_squared))
		continue;
	    const double length = std::sqrt(length_squared);
	    double minimum[3], maximum[3];
	    for (int axis = 0; axis < 3; ++axis) {
		/* Cover roundoff in the projected distance calculation as well as
		 * the requested radius.  This padding never changes acceptance. */
		constexpr double projection_roundoff_factor = 8.0;
		const double scale = std::max(std::fabs(vertices[first][axis]),
		    std::fabs(vertices[second][axis]));
		const double padding = search_radius + projection_roundoff_factor *
		    std::numeric_limits<double>::epsilon() * scale;
		minimum[axis] = std::min(vertices[first][axis], vertices[second][axis]) - padding;
		maximum[axis] = std::max(vertices[first][axis], vertices[second][axis]) + padding;
	    }
	    std::vector<std::pair<double, int32_t>> candidates;
	    boundary_index.Search(minimum, maximum, [&](int32_t point, void *) {
		if (point == first || point == second || point == opposite)
		    return true;
		gte::Vector3<double> offset =
		    vertices[point] - vertices[first];
		const double parameter = gte::Dot(offset, segment) /
		    length_squared;
		if (!(parameter > 0.0) || !(parameter < 1.0))
		    return true;
		const double along = parameter * length;
		if (along <= tolerance ||
		    length - along <= tolerance)
		    return true;
		gte::Vector3<double> separation = offset -
		    parameter * segment;
		if (gte::Dot(separation, separation) > tolerance_squared)
		    return true;
		candidates.push_back(std::make_pair(parameter, point));
		return true;
	    }, NULL);
	    if (candidates.empty())
		continue;
	    std::sort(candidates.begin(), candidates.end(),
		[](std::pair<double, int32_t> const& a,
			std::pair<double, int32_t> const& b) {
		    if (a.first < b.first)
			return true;
		    if (b.first < a.first)
			return false;
		    return a.second < b.second;
		});
	    int32_t previous = first;
	    for (auto const& candidate : candidates) {
		if (candidate.second == previous)
		    continue;
		output.push_back({previous, candidate.second, opposite});
		previous = candidate.second;
		added++;
	    }
	    output.push_back({previous, second, opposite});
	    split = true;
	}
	if (!split)
	    output.push_back(triangle);
    }
    if (added)
	triangles.swap(output);
    return added;
}

/* Independently successful hole-fill methods can overlap when a boundary is
 * not a collection of disjoint simple cycles.  Accept only complete added
 * edge-connected components that strictly improve edge incidence and vertex
 * links.  Original triangles are immutable, each trial is bounded by the
 * number of added triangles, and callers still require complete solid/link
 * validation. */
static size_t
trimesh_reject_invalid_added_faces(
	std::vector<std::array<int32_t, 3>>& triangles,
	size_t first_added_face)
{
    if (first_added_face >= triangles.size())
	return 0;
    typedef std::pair<int32_t, int32_t> edge_key;
    struct edge_use {
	size_t count = 0;
	int direction = 0;
    };
    const auto key = [](int32_t first, int32_t second) {
	return first < second ? edge_key(first, second) :
	    edge_key(second, first);
    };
    std::map<edge_key, edge_use> edges;
    std::vector<std::array<int32_t, 3>> accepted(triangles.begin(),
	triangles.begin() + (ptrdiff_t)first_added_face);
    for (const std::array<int32_t, 3> &triangle : accepted) {
	for (int corner = 0; corner < 3; ++corner) {
	    const int32_t first = triangle[corner];
	    const int32_t second = triangle[(corner + 1) % 3];
	    edge_use &use = edges[key(first, second)];
	    use.count++;
	    use.direction += first < second ? 1 : -1;
	}
    }
    size_t rejected = 0;
    for (size_t face = first_added_face; face < triangles.size(); ++face) {
	const std::array<int32_t, 3> &triangle = triangles[face];
	bool valid = true;
	for (int corner = 0; corner < 3; ++corner) {
	    const int32_t first = triangle[corner];
	    const int32_t second = triangle[(corner + 1) % 3];
	    const edge_use &use = edges[key(first, second)];
	    const int direction = first < second ? 1 : -1;
	    if (use.count >= 2 || (use.count == 1 &&
		    use.direction == direction)) {
		valid = false;
		break;
	    }
	}
	if (!valid) {
	    rejected++;
	    continue;
	}
	accepted.push_back(triangle);
	for (int corner = 0; corner < 3; ++corner) {
	    const int32_t first = triangle[corner];
	    const int32_t second = triangle[(corner + 1) % 3];
	    edge_use &use = edges[key(first, second)];
	    use.count++;
	    use.direction += first < second ? 1 : -1;
	}
    }
    if (rejected)
	triangles.swap(accepted);
    return rejected;
}

static size_t
trimesh_reject_nonimproving_added_components(
	std::vector<std::array<int32_t, 3>>& triangles,
	size_t first_added_face, size_t vertex_count)
{
    if (first_added_face >= triangles.size())
	return 0;

    typedef std::pair<int32_t, int32_t> edge_key;
    const auto key = [](int32_t first, int32_t second) {
	return first < second ? edge_key(first, second) :
	    edge_key(second, first);
    };
    std::map<edge_key, std::vector<size_t>> added_edge_faces;
    for (size_t face = first_added_face; face < triangles.size(); ++face) {
	for (int corner = 0; corner < 3; ++corner) {
	    added_edge_faces[key(triangles[face][corner],
		triangles[face][(corner + 1) % 3])].push_back(face);
	}
    }
    TrimeshComponents sets(triangles.size() - first_added_face);
    for (const auto &entry : added_edge_faces) {
	const std::vector<size_t> &faces = entry.second;
	for (size_t index = 1; index < faces.size(); ++index)
	    sets.unite((int)(faces[0] - first_added_face),
		(int)(faces[index] - first_added_face));
    }
    std::map<int, std::vector<size_t>> components;
    for (size_t face = first_added_face; face < triangles.size(); ++face)
	components[sets.root((int)(face - first_added_face))].push_back(face);

    std::vector<std::array<int32_t, 3>> accepted(triangles.begin(),
	triangles.begin() + (ptrdiff_t)first_added_face);
    std::vector<std::vector<size_t>> incident_faces(vertex_count);
    for (size_t face = 0; face < first_added_face; ++face) {
	for (int32_t vertex : triangles[face])
	    incident_faces[(size_t)vertex].push_back(face);
    }
    size_t rejected = 0;
    for (const auto &component : components) {
	/* Only the new triangles' edges and vertex links can change score.
	 * Include every accepted triangle incident on those vertices, so their
	 * complete links and edge incidences are present.  All other terms are
	 * identical in both local scores and cancel.  Compact indices also keep
	 * the link check from allocating space for the entire mesh per cap. */
	std::set<size_t> neighborhood;
	for (size_t face : component.second) {
	    for (int32_t vertex : triangles[face]) {
		const auto &incident = incident_faces[(size_t)vertex];
		neighborhood.insert(incident.begin(), incident.end());
	    }
	}
	std::map<int32_t, int32_t> local_vertices;
	std::vector<std::array<int32_t, 3>> trial;
	trial.reserve(neighborhood.size() + component.second.size());
	const auto append_local_face = [&](size_t face) {
	    std::array<int32_t, 3> local_triangle;
	    for (int corner = 0; corner < 3; ++corner) {
		const int32_t vertex = triangles[face][corner];
		auto entry = local_vertices.emplace(vertex,
		    (int32_t)local_vertices.size());
		local_triangle[corner] = entry.first->second;
	    }
	    trial.push_back(local_triangle);
	};
	for (size_t face : neighborhood)
	    append_local_face(face);
	const size_t current_score = trimesh_topology_defect_score(trial,
	    local_vertices.size());
	for (size_t face : component.second)
	    append_local_face(face);
	const size_t trial_score = trimesh_topology_defect_score(trial,
	    local_vertices.size());
	if (trial_score >= current_score) {
	    rejected += component.second.size();
	    continue;
	}
	for (size_t face : component.second) {
	    accepted.push_back(triangles[face]);
	    for (int32_t vertex : triangles[face])
		incident_faces[(size_t)vertex].push_back(face);
	}
    }
    if (rejected)
	triangles.swap(accepted);
    return rejected;
}

/* A pair of four-edge holes can touch at one boundary vertex.  The generic
 * tracer then sees a figure eight rather than two simple polygons.  Enumerate
 * exact directed four-cycles and cap each with the only two-triangle fan from
 * its first vertex.  The collision gate and later topology checks remain the
 * authority on whether the local interpretation is usable. */
static size_t
trimesh_fill_boundary_quads(
	std::vector<gte::Vector3<double>> const& vertices,
	std::vector<std::array<int32_t, 3>>& triangles,
	double max_area, bool allow_self_intersections, size_t *rejected_faces)
{
    if (rejected_faces)
	*rejected_faces = 0;
    typedef std::pair<int32_t, int32_t> edge_key;
    const auto key = [](int32_t first, int32_t second) {
	return first < second ? edge_key(first, second) :
	    edge_key(second, first);
    };
    std::map<edge_key, size_t> counts;
    std::map<int32_t, std::vector<int32_t>> outgoing;
    for (const auto &triangle : triangles) {
	for (int corner = 0; corner < 3; ++corner)
	    counts[key(triangle[corner], triangle[(corner + 1) % 3])]++;
    }
    for (const auto &triangle : triangles) {
	for (int corner = 0; corner < 3; ++corner) {
	    const int32_t first = triangle[corner];
	    const int32_t second = triangle[(corner + 1) % 3];
	    if (counts[key(first, second)] == 1)
		outgoing[first].push_back(second);
	}
    }
    std::set<edge_key> used;
    std::vector<std::array<int32_t, 3>> caps;
    for (const auto &start : outgoing) {
	const int32_t a = start.first;
	for (int32_t b : start.second) {
	    const edge_key ab = key(a, b);
	    if (used.count(ab))
		continue;
	    const auto b_next = outgoing.find(b);
	    if (b_next == outgoing.end())
		continue;
	    for (int32_t c : b_next->second) {
		if (c == a)
		    continue;
		const auto c_next = outgoing.find(c);
		if (c_next == outgoing.end())
		    continue;
		for (int32_t d : c_next->second) {
		    if (d == a || d == b || d == c)
			continue;
		    const auto d_next = outgoing.find(d);
		    if (d_next == outgoing.end() ||
			    std::find(d_next->second.begin(), d_next->second.end(),
				a) == d_next->second.end())
			continue;
		    const edge_key bc = key(b, c);
		    const edge_key cd = key(c, d);
		    const edge_key da = key(d, a);
		    if (used.count(bc) || used.count(cd) || used.count(da))
			continue;
		    const std::array<int32_t, 3> first = {a, c, b};
		    const std::array<int32_t, 3> second = {a, d, c};
		    const double area = 0.5 * gte::Length(gte::Cross(
			vertices[(size_t)c] - vertices[(size_t)a],
			vertices[(size_t)b] - vertices[(size_t)a])) +
			0.5 * gte::Length(gte::Cross(
			vertices[(size_t)d] - vertices[(size_t)a],
			vertices[(size_t)c] - vertices[(size_t)a]));
		    if (!(area > 0.0) || !std::isfinite(area) ||
			    (max_area > 0.0 && area > max_area))
			continue;
		    caps.push_back(first);
		    caps.push_back(second);
		    used.insert(ab);
		    used.insert(bc);
		    used.insert(cd);
		    used.insert(da);
		}
	    }
	}
    }
    if (caps.empty())
	return 0;
    const size_t first_added = triangles.size();
    triangles.insert(triangles.end(), caps.begin(), caps.end());
    const size_t rejected = trimesh_reject_intersecting_new_components(
	vertices, triangles, first_added, allow_self_intersections);
    if (rejected_faces)
	*rejected_faces = rejected;
    return triangles.size() - first_added;
}

/* Fill the smallest unambiguous boundary components before general hole
 * tracing.  Two otherwise simple holes may touch at one vertex, producing a
 * figure-eight boundary.  Splitting that non-manifold boundary vertex first
 * destroys the two closed cycles, while planar or LSCM tracing sees one
 * self-touching polygon.  A three-edge component needs no parameterization:
 * its only possible cap is the oppositely oriented triangle using those exact
 * boundary vertices. */
static size_t
trimesh_fill_triangular_boundary_cycles(
	std::vector<gte::Vector3<double>> const& vertices,
	std::vector<std::array<int32_t, 3>>& triangles, double max_area,
	bool allow_self_intersections, size_t *rejected_faces)
{
    if (rejected_faces)
	*rejected_faces = 0;
    typedef std::pair<int32_t, int32_t> edge_key;
    struct edge_use {
	size_t count = 0;
	int32_t first = -1;
	int32_t second = -1;
    };
    const auto key = [](int32_t first, int32_t second) {
	return first < second ? edge_key(first, second) :
	    edge_key(second, first);
    };
    std::map<edge_key, edge_use> uses;
    for (std::array<int32_t, 3> const& triangle : triangles) {
	for (int edge = 0; edge < 3; ++edge) {
	    const int32_t first = triangle[(size_t)edge];
	    const int32_t second = triangle[(size_t)(edge + 1) % 3];
	    edge_use &use = uses[key(first, second)];
	    use.count++;
	    use.first = first;
	    use.second = second;
	}
    }
    std::map<int32_t, std::set<int32_t>> boundary;
    for (auto const& entry : uses) {
	if (entry.second.count != 1)
	    continue;
	boundary[entry.first.first].insert(entry.first.second);
	boundary[entry.first.second].insert(entry.first.first);
    }
    if (boundary.size() < 3)
	return 0;

    std::set<edge_key> used_edges;
    std::vector<std::array<int32_t, 3>> caps;
    for (auto const& first_entry : boundary) {
	const int32_t a = first_entry.first;
	for (int32_t b : first_entry.second) {
	    if (b <= a)
		continue;
	    const auto b_entry = boundary.find(b);
	    if (b_entry == boundary.end())
		continue;
	    for (int32_t c : b_entry->second) {
		if (c <= b || !first_entry.second.count(c))
		    continue;
		const edge_key ab = key(a, b);
		const edge_key bc = key(b, c);
		const edge_key ca = key(c, a);
		if (used_edges.count(ab) || used_edges.count(bc) ||
			used_edges.count(ca))
		    continue;
		std::map<int32_t, int32_t> outgoing;
		std::map<int32_t, size_t> incoming;
		for (edge_key current : {ab, bc, ca}) {
		    const edge_use &use = uses[current];
		    if (outgoing.count(use.first)) {
			outgoing.clear();
			break;
		    }
		    outgoing[use.first] = use.second;
		    incoming[use.second]++;
		}
		if (outgoing.size() != 3 || incoming[a] != 1 ||
			incoming[b] != 1 || incoming[c] != 1)
		    continue;
		const int32_t next = outgoing[a];
		const auto next_out = outgoing.find(next);
		if (next_out == outgoing.end() ||
			outgoing[next_out->second] != a)
		    continue;
		const int32_t final = next_out->second;
		const gte::Vector3<double> ab_vector =
		    vertices[(size_t)final] - vertices[(size_t)a];
		const gte::Vector3<double> ac_vector =
		    vertices[(size_t)next] - vertices[(size_t)a];
		const double area = 0.5 * gte::Length(gte::Cross(ab_vector,
		    ac_vector));
		if (!(area > 0.0) || !std::isfinite(area) ||
			(max_area > 0.0 && area > max_area))
		    continue;
		caps.push_back({a, final, next});
		used_edges.insert(ab);
		used_edges.insert(bc);
		used_edges.insert(ca);
	    }
	}
    }
    if (caps.empty())
	return 0;
    const size_t first_new_face = triangles.size();
    triangles.insert(triangles.end(), caps.begin(), caps.end());
    const size_t rejected = trimesh_reject_intersecting_new_components(
	vertices, triangles, first_new_face, allow_self_intersections);
    if (rejected_faces)
	*rejected_faces = rejected;
    return triangles.size() - first_new_face;
}

static bool
trimesh_gte_valid_vertex_links(
	std::vector<std::array<int32_t, 3>> const& triangles,
	size_t vertex_count, size_t *invalid_count = NULL,
	bool allow_boundary = false)
{
    typedef std::pair<int32_t, int32_t> link_edge;
    std::vector<std::vector<link_edge>> links(vertex_count);
    for (std::array<int32_t, 3> const& triangle : triangles) {
	for (int corner = 0; corner < 3; ++corner) {
	    const int32_t vertex = triangle[corner];
	    if (vertex < 0 || (size_t)vertex >= vertex_count) {
		if (invalid_count)
		    *invalid_count = 1;
		return false;
	    }
	    links[(size_t)vertex].push_back(link_edge(
		triangle[(corner + 1) % 3], triangle[(corner + 2) % 3]));
	}
    }
    size_t invalid_links = 0;
    for (std::vector<link_edge> const& vertex_links : links) {
	if (vertex_links.empty())
	    continue;
	std::map<int32_t, std::vector<int32_t>> adjacency;
	for (link_edge const& edge : vertex_links) {
	    adjacency[edge.first].push_back(edge.second);
	    adjacency[edge.second].push_back(edge.first);
	}
	std::set<int32_t> reached;
	std::queue<int32_t> work;
	work.push(adjacency.begin()->first);
	reached.insert(adjacency.begin()->first);
	bool valid_link = true;
	while (!work.empty()) {
	    const int32_t current = work.front();
	    work.pop();
	    std::vector<int32_t> const& neighbors = adjacency[current];
	    if (neighbors.size() != 2 && !(allow_boundary && neighbors.size() == 1)) {
		valid_link = false;
		break;
	    }
	    for (int32_t neighbor : neighbors) {
		if (reached.insert(neighbor).second)
		    work.push(neighbor);
	    }
	}
	if (!valid_link || reached.size() != adjacency.size())
	    invalid_links++;
    }
    if (invalid_count)
	*invalid_count = invalid_links;
    return !invalid_links;
}

static size_t
trimesh_topology_defect_score(
	std::vector<std::array<int32_t, 3>> const& triangles,
	size_t vertex_count)
{
    struct edge_use {
	size_t count = 0;
	int direction = 0;
    };
    typedef std::pair<int32_t, int32_t> edge_key;
    std::map<edge_key, edge_use> edges;
    for (std::array<int32_t, 3> const& triangle : triangles) {
	for (int edge = 0; edge < 3; ++edge) {
	    const int32_t first = triangle[edge];
	    const int32_t second = triangle[(edge + 1) % 3];
	    const edge_key key = first < second ?
		edge_key(first, second) : edge_key(second, first);
	    edge_use &use = edges[key];
	    use.count++;
	    use.direction += first < second ? 1 : -1;
	}
    }
    size_t score = 0;
    for (auto const& edge : edges) {
	const edge_use &use = edge.second;
	if (use.count == 1)
	    score++;
	else if (use.count > 2)
	    score += use.count - 2;
	else if (use.direction != 0)
	    score++;
    }
    size_t invalid_links = 0;
    trimesh_gte_valid_vertex_links(triangles, vertex_count,
	&invalid_links);
    return score + invalid_links;
}

static size_t
trimesh_separate_touching_vertices(
	std::vector<gte::Vector3<double>>& vertices,
	std::vector<std::array<int32_t, 3>> const& triangles,
	double distance, double *maximum_displacement)
{
    if (vertices.empty() || triangles.empty() || !(distance > 0.0))
	return 0;
    typedef std::array<double, 3> coordinate_key;
    std::map<coordinate_key, std::vector<int32_t>> coordinate_vertices;
    std::vector<gte::Vector3<double>> normals(vertices.size(),
	gte::Vector3<double>{0.0, 0.0, 0.0});
    std::vector<bool> used(vertices.size(), false);
    std::vector<std::vector<size_t>> incident_faces(vertices.size());
    for (size_t face = 0; face < triangles.size(); ++face) {
	std::array<int32_t, 3> const& triangle = triangles[face];
	const gte::Vector3<double> normal = gte::Cross(
	    vertices[(size_t)triangle[1]] - vertices[(size_t)triangle[0]],
	    vertices[(size_t)triangle[2]] - vertices[(size_t)triangle[0]]);
	for (int corner = 0; corner < 3; ++corner) {
	    const size_t vertex = (size_t)triangle[corner];
	    normals[vertex] += normal;
	    used[vertex] = true;
	    incident_faces[vertex].push_back(face);
	}
    }
    for (size_t vertex = 0; vertex < vertices.size(); ++vertex) {
	if (!used[vertex])
	    continue;
	coordinate_vertices[coordinate_key{
	    vertices[vertex][0], vertices[vertex][1], vertices[vertex][2]
	}].push_back((int32_t)vertex);
    }

    /* Candidate vertices move by less than distance.  Index boxes expanded by
     * that amount remain conservative for every trial, including movements
     * accepted for earlier duplicate groups. */
    RTree<size_t, double, 3> triangle_index;
    for (size_t face = 0; face < triangles.size(); ++face) {
	double minimum[3], maximum[3];
	trimesh_repair_triangle_bounds(minimum, maximum, vertices,
	    triangles[face], distance);
	triangle_index.Insert(minimum, maximum, face);
    }

    size_t separated = 0;
    double max_moved = 0.0;
    for (auto &entry : coordinate_vertices) {
	std::vector<int32_t> &group = entry.second;
	if (group.size() < 2)
	    continue;
	std::sort(group.begin(), group.end());
	std::vector<gte::Vector3<double>> directions;
	directions.reserve(group.size());
	bool valid_group = true;
	for (int32_t vertex : group) {
	    gte::Vector3<double> direction = normals[(size_t)vertex];
	    const double length = gte::Length(direction);
	    if (!(length > 0.0) || !std::isfinite(length)) {
		valid_group = false;
		break;
	    }
	    directions.push_back(direction / length);
	}
	if (!valid_group)
	    continue;

	std::set<size_t> affected_faces;
	for (int32_t vertex : group) {
	    affected_faces.insert(incident_faces[(size_t)vertex].begin(),
		incident_faces[(size_t)vertex].end());
	}
	const auto candidate_intersects = [&]() {
	    for (size_t face : affected_faces) {
		double minimum[3], maximum[3];
		trimesh_repair_triangle_bounds(minimum, maximum, vertices,
		    triangles[face]);
		std::vector<size_t> candidates;
		triangle_index.Search(minimum, maximum,
		    trimesh_repair_collect_candidate, &candidates);
		for (size_t candidate : candidates) {
		    if (candidate == face ||
			(affected_faces.count(candidate) && candidate < face))
			continue;
		    if (gte::MeshValidation<double>::IntersectBeyondSharedFeature(
			    vertices, triangles[face], triangles[candidate]))
			return true;
		}
	    }
	    return false;
	};

	/* Area-weighted inward normals are normally the safest direction, but a
	 * nonconvex fan can cross a neighboring fan when both move inward.  Try a
	 * bounded deterministic set of sign choices and retain only a locally
	 * intersection-free candidate. */
	std::vector<std::vector<bool>> sign_candidates;
	std::set<std::vector<bool>> unique_candidates;
	const auto add_candidate = [&](std::vector<bool> const& signs) {
	    if (unique_candidates.insert(signs).second)
		sign_candidates.push_back(signs);
	};
	add_candidate(std::vector<bool>(group.size(), false));
	for (size_t use = 0; use < group.size(); ++use) {
	    std::vector<bool> signs(group.size(), false);
	    signs[use] = true;
	    add_candidate(signs);
	}
	add_candidate(std::vector<bool>(group.size(), true));
	for (size_t use = 0; use < group.size(); ++use) {
	    std::vector<bool> signs(group.size(), true);
	    signs[use] = false;
	    add_candidate(signs);
	}

	bool accepted = false;
	for (std::vector<bool> const& signs : sign_candidates) {
	    for (size_t use = 0; use < group.size(); ++use) {
		const double displacement = distance * (double)(use + 1) /
		    (double)(group.size() + 1);
		const double sign = signs[use] ? 1.0 : -1.0;
		vertices[(size_t)group[use]] = gte::Vector3<double>{
		    entry.first[0], entry.first[1], entry.first[2]
		} + sign * directions[use] * displacement;
	    }
	    if (!candidate_intersects()) {
		accepted = true;
		break;
	    }
	}
	if (!accepted) {
	    for (int32_t vertex : group) {
		vertices[(size_t)vertex] = gte::Vector3<double>{
		    entry.first[0], entry.first[1], entry.first[2]
		};
	    }
	    continue;
	}
	for (size_t use = 0; use < group.size(); ++use) {
	    max_moved = std::max(max_moved, distance * (double)(use + 1) /
		(double)(group.size() + 1));
	    separated++;
	}
    }
    if (maximum_displacement)
	*maximum_displacement = max_moved;
    return separated;
}

static bool
trimesh_gte_solid(std::vector<gte::Vector3<double>> const& vertices,
	std::vector<std::array<int32_t, 3>> const& triangles)
{
    if (vertices.empty() || triangles.empty() || vertices.size() > INT_MAX ||
	    triangles.size() > INT_MAX)
	return false;
    std::vector<fastf_t> points(vertices.size() * 3);
    std::vector<int> faces(triangles.size() * 3);
    for (size_t vertex = 0; vertex < vertices.size(); ++vertex) {
	for (int axis = 0; axis < 3; ++axis)
	    points[vertex * 3 + (size_t)axis] = vertices[vertex][axis];
    }
    for (size_t face = 0; face < triangles.size(); ++face) {
	for (int corner = 0; corner < 3; ++corner)
	    faces[face * 3 + (size_t)corner] = triangles[face][corner];
    }
    return !bg_trimesh_solid2((int)vertices.size(), (int)triangles.size(),
	points.data(), faces.data(), NULL);
}

/* Preserve actionable topology diagnostics even when a requested Manifold
 * import rejects the candidate before the ordinary export path. */
static void
trimesh_repair_report_topology(
	struct bg_trimesh_repair_report *report,
	std::vector<gte::Vector3<double>> const& vertices,
	std::vector<std::array<int32_t, 3>> const& triangles)
{
    if (!report || vertices.empty() || triangles.empty() ||
	    vertices.size() > INT_MAX || triangles.size() > INT_MAX)
	return;

    size_t invalid_vertex_links = 0;
    trimesh_gte_valid_vertex_links(triangles, vertices.size(),
	&invalid_vertex_links);
    report->invalid_vertex_links = (int)std::min(invalid_vertex_links,
	(size_t)INT_MAX);
    std::vector<std::array<int32_t, 3>> geometric_check = triangles;
    report->geometric_degenerate_faces = (int)std::min(
	trimesh_remove_geometric_degenerate(vertices, geometric_check),
	(size_t)INT_MAX);
    struct edge_use {
	size_t count = 0;
	int direction = 0;
    };
    typedef std::pair<int32_t, int32_t> edge_key;
    std::map<edge_key, edge_use> edges;
    for (std::array<int32_t, 3> const& triangle : triangles) {
	for (int edge = 0; edge < 3; ++edge) {
	    const int32_t first = triangle[edge];
	    const int32_t second = triangle[(edge + 1) % 3];
	    const edge_key key = first < second ? edge_key(first, second) :
		edge_key(second, first);
	    edge_use &use = edges[key];
	    use.count++;
	    use.direction += first < second ? 1 : -1;
	}
    }
    report->unmatched_edges = 0;
    report->excess_edges = 0;
    report->misoriented_edges = 0;
    for (const auto &edge : edges) {
	const edge_use &use = edge.second;
	if (use.count == 1)
	    report->unmatched_edges++;
	else if (use.count > 2)
	    report->excess_edges++;
	else if (use.direction != 0)
	    report->misoriented_edges++;
    }
    report->solid = !report->geometric_degenerate_faces &&
	!report->invalid_vertex_links && !report->unmatched_edges &&
	!report->excess_edges && !report->misoriented_edges;
}

/* Minimize winding changes independently on each connected component.
 * Seeding from the first face alone can invert an otherwise coherent sheet. */
static int
trimesh_sync_components(const std::vector<std::array<int32_t, 3>> &triangles,
	std::vector<int> &candidate, bool allow_boundary)
{
    if (triangles.size() > INT_MAX / 3)
	return -1;
    candidate.clear();
    for (const auto &t : triangles)
	candidate.insert(candidate.end(), t.begin(), t.end());
    int changes = bg_trimesh_sync(candidate.data(), candidate.data(), (int)triangles.size());
    if (changes <= 0)
	return changes;

    TrimeshComponents sets(triangles.size());
    typedef std::pair<int, int> edge_key;
    std::map<edge_key, std::vector<int>> edge_faces;
    for (size_t face = 0; face < triangles.size(); ++face) {
	for (int corner = 0; corner < 3; ++corner) {
	    int first = triangles[face][corner];
	    int second = triangles[face][(corner + 1) % 3];
	    if (second < first)
		std::swap(first, second);
	    edge_faces[edge_key(first, second)].push_back((int)face);
	}
    }
    for (const auto &edge : edge_faces) {
	if (allow_boundary && edge.second.size() == 1)
	    continue;
	if (edge.second.size() != 2)
	    return -1;
	sets.unite(edge.second[0], edge.second[1]);
    }

    std::vector<int> balance(triangles.size(), 0);
    for (size_t face = 0; face < triangles.size(); ++face) {
	bool flipped = candidate[3*face] != triangles[face][0];
	balance[sets.root((int)face)] += flipped ? -1 : 1;
    }
    changes = 0;
    for (size_t face = 0; face < triangles.size(); ++face) {
	if (balance[sets.root((int)face)] < 0)
	    std::swap(candidate[3*face], candidate[3*face+1]);
	if (candidate[3*face] != triangles[face][0])
	    ++changes;
    }
    return changes;
}

/* Synchronize winding only when it is the mesh's sole edge-incidence defect.
 * Preserve the majority source winding independently in each closed connected
 * component.  The operation changes no indices or point coordinates, and is
 * accepted only after the complete indexed mesh passes the solid test. */
static int
trimesh_sync_closed_orientation(
	std::vector<gte::Vector3<double>> const& vertices,
	std::vector<std::array<int32_t, 3>>& triangles)
{
    if (vertices.size() < 4 || triangles.size() < 4 ||
	    vertices.size() > INT_MAX || triangles.size() > INT_MAX)
	return -1;

    struct bg_trimesh_repair_report topology =
	BG_TRIMESH_REPAIR_REPORT_INIT;
    trimesh_repair_report_topology(&topology, vertices, triangles);
    if (topology.geometric_degenerate_faces || topology.unmatched_edges ||
	    topology.excess_edges || !topology.misoriented_edges)
	return -1;

    std::vector<int> candidate;
    int changes = trimesh_sync_components(triangles, candidate, false);
    if (changes < 0)
	return -1;

    std::vector<std::array<int32_t, 3>> synchronized(triangles.size());
    for (size_t face = 0; face < triangles.size(); ++face) {
	for (int corner = 0; corner < 3; ++corner)
	    synchronized[face][(size_t)corner] =
		candidate[face * 3 + (size_t)corner];
    }
    if (!trimesh_gte_solid(vertices, synchronized))
	return -1;

    triangles.swap(synchronized);
    return changes;
}

static manifold::Manifold
trimesh_manifold_input(
	std::vector<gte::Vector3<double>> const& vertices,
	std::vector<std::array<int32_t, 3>> const& triangles)
{
    manifold::MeshGL64 mesh;
    mesh.vertProperties.reserve(vertices.size() * 3);
    mesh.triVerts.reserve(triangles.size() * 3);
    for (gte::Vector3<double> const& vertex : vertices) {
	mesh.vertProperties.push_back(vertex[0]);
	mesh.vertProperties.push_back(vertex[1]);
	mesh.vertProperties.push_back(vertex[2]);
    }
    for (std::array<int32_t, 3> const& triangle : triangles) {
	for (int corner = 0; corner < 3; ++corner)
	    mesh.triVerts.push_back((uint64_t)triangle[corner]);
    }
    return manifold::Manifold(mesh);
}

/* An isolated triangle and its reverse enclose no volume.  Remove only
 * such pairs, never a thin component with distinct faces. */
static bool
trimesh_remove_opposed_pairs(
	std::vector<std::array<int32_t, 3>>& triangles,
	struct bg_trimesh_repair_report *report)
{
    std::vector<int> faces;
    faces.reserve(triangles.size() * 3);
    for (const auto &triangle : triangles)
	faces.insert(faces.end(), triangle.begin(), triangle.end());
    int *indices = NULL;
    int *offsets = NULL;
    const int component_count = bg_trimesh_separate(&indices, &offsets,
	faces.data(), (int)triangles.size());
    const auto release = [](int *data) {
	bu_free(data, "repair component topology");
    };
    std::unique_ptr<int, decltype(release)> owned_indices(indices, release);
    std::unique_ptr<int, decltype(release)> owned_offsets(offsets, release);
    if (component_count <= 0)
	return false;

    std::vector<std::array<int32_t, 3>> retained;
    retained.reserve(triangles.size());
    for (int component = 0; component < component_count; ++component) {
	int begin = offsets[component];
	if (offsets[component + 1] - begin == 2) {
	    const auto &a = triangles[indices[begin]];
	    const auto &b = triangles[indices[begin + 1]];
	    auto corner = std::find(b.begin(), b.end(), a[0]);
	    if (corner != b.end()) {
		size_t k = (size_t)(corner - b.begin());
		if (a[1] == b[(k+2)%3] && a[2] == b[(k+1)%3])
		    continue;
	    }
	}
	for (int face = offsets[component]; face < offsets[component + 1]; ++face) {
	    retained.push_back(triangles[(size_t)indices[face]]);
	}
    }
    if (retained.empty())
	return false;
    if (retained.size() != triangles.size()) {
	report->removed_faces += (int)(triangles.size() - retained.size());
	report->manifold_normalization_applied = 1;
	triangles.swap(retained);
    }
    return true;
}

/* The caller has certified indexed edge incidence and vertex links.  Keep
 * that triangulation when the importer accepts but simplifies it.  Exporting
 * its normalized geometry can change source facets or remove thin components
 * needed for surface coverage.  Only isolated opposed triangle pairs are
 * unambiguously redundant; they represent the same facet twice. */
static bool
trimesh_manifold_certify(
	std::vector<gte::Vector3<double>> const& vertices,
	std::vector<std::array<int32_t, 3>>& triangles,
	struct bg_trimesh_repair_report *report)
{
    /* A final hole cap can close indexed topology while remaining collinear
     * in 3-D.  Such a mesh needs normalization before geometry validation. */
    if (std::any_of(triangles.begin(), triangles.end(),
	[&vertices](std::array<int32_t, 3> const& triangle) {
	    return trimesh_triangle_degenerate(vertices, triangle);
	}))
	return false;
    const manifold::Manifold input = trimesh_manifold_input(vertices, triangles);
    if (input.Status() != manifold::Manifold::Error::NoError)
	return false;
    if ((size_t)input.NumTri() == triangles.size())
	return true;

    return trimesh_remove_opposed_pairs(triangles, report);
}

/* With perform_union false, round-trip an accepted Manifold input through its
 * topology normalizer without a Boolean operation.  In both modes, publish a
 * candidate only after libbg independently certifies its indexed topology. */
static bool
trimesh_manifold_union(
	std::vector<gte::Vector3<double>>& vertices,
	std::vector<std::array<int32_t, 3>>& triangles,
	bool *manifold_accepted, bool perform_union)
{
    /* Closed triangle meshes have paired halfedges and an even face count.
     * The importer leaves an uninitialized halfedge for odd candidates.
     * Even candidates may still need its opposed-face cancellation before
     * their indexed topology can be certified. */
    if (triangles.size() % 2 != 0)
	return false;

    /* Release the interchange mesh before allocating the normalized output. */
    manifold::Manifold input = trimesh_manifold_input(vertices, triangles);
    if (input.Status() != manifold::Manifold::Error::NoError)
	return false;
    if (manifold_accepted)
	*manifold_accepted = true;
    manifold::Manifold normalized = input;
    if (perform_union) {
	std::vector<manifold::Manifold> components = input.Decompose();
	if (components.size() < 2)
	    return false;
	normalized = manifold::Manifold::BatchBoolean(components,
	    manifold::OpType::Add);
	if (normalized.Status() != manifold::Manifold::Error::NoError)
	    return false;
	normalized = normalized.Simplify();
	if (normalized.Status() != manifold::Manifold::Error::NoError)
	    return false;
    }
    manifold::MeshGL64 result = normalized.GetMeshGL64();
    if (result.numProp < 3 || result.vertProperties.empty() ||
	    result.triVerts.empty() ||
	    result.vertProperties.size() % result.numProp ||
	    result.triVerts.size() % 3 ||
	    result.vertProperties.size() / result.numProp > INT_MAX ||
	    result.triVerts.size() / 3 > INT_MAX)
	return false;

    const size_t property_vertex_count =
	result.vertProperties.size() / result.numProp;
    if (result.mergeFromVert.size() != result.mergeToVert.size())
	return false;

    /* MeshGL may duplicate a geometric vertex when non-position properties
     * differ.  Its merge vectors are the authoritative indexed topology;
     * dropping them turns otherwise manifold output into coincident cracks
     * and false nonadjacent intersections. */
    std::vector<size_t> parent(property_vertex_count);
    for (size_t vertex = 0; vertex < property_vertex_count; ++vertex)
	parent[vertex] = vertex;
    auto find_root = [&parent](size_t vertex) {
	size_t root = vertex;
	while (parent[root] != root)
	    root = parent[root];
	while (parent[vertex] != vertex) {
	    const size_t next = parent[vertex];
	    parent[vertex] = root;
	    vertex = next;
	}
	return root;
    };
    for (size_t merge = 0; merge < result.mergeFromVert.size(); ++merge) {
	const uint64_t from = result.mergeFromVert[merge];
	const uint64_t to = result.mergeToVert[merge];
	if (from >= property_vertex_count || to >= property_vertex_count)
	    return false;
	const size_t from_root = find_root((size_t)from);
	const size_t to_root = find_root((size_t)to);
	if (from_root != to_root) {
	    const size_t keep = std::min(from_root, to_root);
	    const size_t remove = std::max(from_root, to_root);
	    parent[remove] = keep;
	}
    }
    for (size_t vertex = 0; vertex < property_vertex_count; ++vertex)
	parent[vertex] = find_root(vertex);

    std::vector<int32_t> compact_index(property_vertex_count, -1);
    std::vector<gte::Vector3<double>> union_vertices;
    union_vertices.reserve(property_vertex_count);
    for (uint64_t index : result.triVerts) {
	if (index >= property_vertex_count)
	    return false;
	const size_t root = parent[(size_t)index];
	if (compact_index[root] >= 0)
	    continue;
	if (union_vertices.size() >= (size_t)INT32_MAX)
	    return false;
	compact_index[root] = (int32_t)union_vertices.size();
	gte::Vector3<double> vertex;
	for (int axis = 0; axis < 3; ++axis) {
	    const double coordinate =
		result.vertProperties[root * result.numProp + (size_t)axis];
	    if (!std::isfinite(coordinate))
		return false;
	    vertex[axis] = coordinate;
	}
	union_vertices.push_back(vertex);
    }
    std::vector<std::array<int32_t, 3>> union_triangles(
	result.triVerts.size() / 3);
    for (size_t face = 0; face < union_triangles.size(); ++face) {
	for (int corner = 0; corner < 3; ++corner) {
	    const uint64_t index = result.triVerts[face * 3 + (size_t)corner];
	    union_triangles[face][corner] =
		compact_index[parent[(size_t)index]];
	}
	if (union_triangles[face][0] == union_triangles[face][1] ||
		union_triangles[face][1] == union_triangles[face][2] ||
		union_triangles[face][2] == union_triangles[face][0])
	    return false;
    }
    std::vector<std::array<int32_t, 3>> nondegenerate_check =
	union_triangles;
    if (trimesh_remove_geometric_degenerate(union_vertices,
	    nondegenerate_check))
	return false;
    if (!trimesh_gte_solid(union_vertices, union_triangles) ||
	    !trimesh_gte_valid_vertex_links(union_triangles,
	    union_vertices.size()))
	return false;
    vertices.swap(union_vertices);
    triangles.swap(union_triangles);
    return true;
}

int
bg_trimesh_manifold_accepted(int vertex_count, int face_count,
	const fastf_t *vertices, const int *faces)
{
	if (vertex_count <= 0 || face_count <= 0 || !vertices || !faces) {
	return 0;
	}
	try {
	    std::vector<gte::Vector3<double>> manifold_vertices(
		(size_t)vertex_count);
	    for (int vertex = 0; vertex < vertex_count; ++vertex) {
		for (int axis = 0; axis < 3; ++axis) {
		    const double coordinate =
			vertices[(size_t)vertex * 3 + axis];
		    if (!std::isfinite(coordinate))
			return 0;
		    manifold_vertices[(size_t)vertex][axis] = coordinate;
		}
	    }
	    std::vector<std::array<int32_t, 3>> manifold_faces(
		(size_t)face_count);
	    for (int face = 0; face < face_count; ++face) {
		for (int corner = 0; corner < 3; ++corner) {
		    const int vertex = faces[(size_t)face * 3 + corner];
		    if (vertex < 0 || vertex >= vertex_count)
			return 0;
		    manifold_faces[(size_t)face][corner] = vertex;
		}
	    }
	    bool accepted = false;
	    return trimesh_manifold_union(manifold_vertices, manifold_faces,
		&accepted, false) && accepted ? 1 : 0;
	} catch (const std::bad_alloc &) {
	    return 0;
	} catch (const std::exception &) {
	    return 0;
	} catch (...) {
	    return 0;
	}
}

static int
trimesh_repair_export(int **ofaces, int *n_ofaces,
	point_t **opnts, int *n_opnts,
	const std::vector<gte::Vector3<double>> &vertices,
	const std::vector<std::array<int32_t, 3>> &triangles,
	const struct bg_trimesh_repair_settings *settings,
	struct bg_trimesh_repair_report *report)
{
    /* Face removal and a Manifold acceptance-only check can leave vertices
     * which are no longer referenced.  They are harmless to edge incidence,
     * but they make the exported indexed mesh fail complete validation.
     * Compact them here, preserving the original order of all used vertices.
     * Invalid indices are deliberately left for the normal validation path. */
    std::vector<gte::Vector3<double>> compact_vertices;
    std::vector<std::array<int32_t, 3>> compact_triangles;
    const std::vector<gte::Vector3<double>> *export_vertices = &vertices;
    const std::vector<std::array<int32_t, 3>> *export_triangles = &triangles;
    std::vector<bool> used(vertices.size(), false);
    bool valid_indices = true;
    size_t used_count = 0;
    for (const std::array<int32_t, 3> &triangle : triangles) {
	for (int corner = 0; corner < 3; ++corner) {
	    const int32_t index = triangle[(size_t)corner];
	    if (index < 0 || (size_t)index >= vertices.size()) {
		valid_indices = false;
		continue;
	    }
	    if (!used[(size_t)index]) {
		used[(size_t)index] = true;
		used_count++;
	    }
	}
    }
    if (valid_indices && used_count < vertices.size()) {
	std::vector<int32_t> compact_index(vertices.size(), -1);
	compact_vertices.reserve(used_count);
	for (size_t vertex = 0; vertex < vertices.size(); ++vertex) {
	    if (!used[vertex])
		continue;
	    compact_index[vertex] = (int32_t)compact_vertices.size();
	    compact_vertices.push_back(vertices[vertex]);
	}
	compact_triangles = triangles;
	for (std::array<int32_t, 3> &triangle : compact_triangles) {
	    for (int corner = 0; corner < 3; ++corner)
		triangle[(size_t)corner] =
		    compact_index[(size_t)triangle[(size_t)corner]];
	}
	export_vertices = &compact_vertices;
	export_triangles = &compact_triangles;
    }

    const int vertex_count = (int)export_vertices->size();
    const int face_count = (int)export_triangles->size();
    point_t *output_points = (point_t *)bu_calloc((size_t)vertex_count,
	sizeof(point_t), "bg_trimesh_repair verts");
    int *output_faces = (int *)bu_calloc((size_t)face_count * 3,
	sizeof(int), "bg_trimesh_repair faces");

    for (int vertex = 0; vertex < vertex_count; ++vertex) {
	output_points[vertex][X] = (*export_vertices)[(size_t)vertex][0];
	output_points[vertex][Y] = (*export_vertices)[(size_t)vertex][1];
	output_points[vertex][Z] = (*export_vertices)[(size_t)vertex][2];
    }
    for (int face = 0; face < face_count; ++face) {
	output_faces[3 * face] = (*export_triangles)[(size_t)face][0];
	output_faces[3 * face + 1] = (*export_triangles)[(size_t)face][1];
	output_faces[3 * face + 2] = (*export_triangles)[(size_t)face][2];
    }

    *opnts = output_points;
    *n_opnts = vertex_count;
    *ofaces = output_faces;
    *n_ofaces = face_count;
    report->output_vertices = vertex_count;
    report->output_faces = face_count;
    report->output_area = trimesh_gte_area(*export_vertices,
	*export_triangles);

    std::vector<std::array<int32_t, 3>> geometric_check =
	*export_triangles;
    report->geometric_degenerate_faces =
	(int)trimesh_remove_geometric_degenerate(*export_vertices,
	    geometric_check);
    size_t invalid_vertex_links = 0;

    trimesh_gte_valid_vertex_links(*export_triangles,
	export_vertices->size(),
	&invalid_vertex_links);
    report->invalid_vertex_links = (int)invalid_vertex_links;
    struct bg_trimesh_solid_errors solid_errors =
	BG_TRIMESH_SOLID_ERRORS_INIT_NULL;
    const int not_solid = bg_trimesh_solid2(vertex_count, face_count,
	(fastf_t *)output_points, output_faces, &solid_errors);
    report->unmatched_edges = solid_errors.unmatched.count;
    report->excess_edges = solid_errors.excess.count;
    report->misoriented_edges = solid_errors.misoriented.count;
    if (solid_errors.degenerate.count > report->geometric_degenerate_faces)
	report->geometric_degenerate_faces = solid_errors.degenerate.count;
    bg_free_trimesh_solid_errors(&solid_errors);
    report->solid = !report->geometric_degenerate_faces &&
	!report->invalid_vertex_links && !not_solid;
    if (settings->require_solid && !report->solid) {
	bu_free(output_faces, "bg_trimesh_repair faces");
	bu_free(output_points, "bg_trimesh_repair verts");
	*ofaces = NULL;
	*n_ofaces = 0;
	*opnts = NULL;
	*n_opnts = 0;
	return -1;
    }
    if (report->solid)
	report->output_volume = bg_trimesh_volume(output_faces,
	    (size_t)face_count, output_points, (size_t)vertex_count);
    return 0;
}


/* --------------------------------------------------------------------------
 * Public API
 * -------------------------------------------------------------------------- */

static bool
trimesh_valid_input(const int *ifaces, int n_ifaces, const point_t *ipnts, int n_ipnts)
{
    if (!ifaces || n_ifaces <= 0 || !ipnts || n_ipnts <= 0)
	return false;
    for (int vertex = 0; vertex < n_ipnts; ++vertex) {
	if (!std::isfinite(ipnts[vertex][X]) ||
		!std::isfinite(ipnts[vertex][Y]) ||
		!std::isfinite(ipnts[vertex][Z]))
	    return false;
    }
    for (size_t corner = 0; corner < (size_t)n_ifaces * 3; ++corner) {
	if (ifaces[corner] < 0 || ifaces[corner] >= n_ipnts)
	    return false;
    }
    return true;
}

namespace {
using SheetTriangle = std::array<int32_t, 3>;
using SheetEdge = std::pair<int, int>;
using SheetPoint = gte::Vector3<double>;

/* A chain of collapsed boundary triangles may be listed in any order.
 * Follow the long edge from its supporting face through each subdivision.
 * Every split must have exactly one support, including intermediate edges. */
static bool
sheet_subdivide(const std::vector<SheetPoint> &points, const int *faces,
	int count, double flat_tol, bool merge_duplicates, bg_trimesh_sheet &report,
	std::vector<SheetTriangle> &triangles, std::vector<int> &sources)
{
    std::map<SheetEdge, int> splits;
    std::set<SheetTriangle> seen;
    for (int i = 0; i < count; ++i) {
	SheetTriangle t = {faces[3*i], faces[3*i+1], faces[3*i+2]};
	SheetTriangle sorted = t;
	std::sort(sorted.begin(), sorted.end());
	if (sorted[0] == sorted[1] || sorted[1] == sorted[2]) {
	    ++report.degenerate_faces;
	    continue;
	}
	if (!seen.insert(sorted).second) {
	    if (!merge_duplicates)
		return false;
	    ++report.duplicate_faces;
	    continue;
	}
	if (!trimesh_triangle_degenerate(points, t, flat_tol)) {
	    triangles.push_back(t);
	    sources.push_back(i);
	    continue;
	}
	++report.degenerate_faces;
	int longest = 0;
	double length_squared = 0.0;
	for (int j = 0; j < 3; ++j) {
	    SheetPoint edge = points[t[(j+1)%3]] - points[t[j]];
	    double squared = gte::Dot(edge, edge);
	    if (squared > length_squared) {
		longest = j;
		length_squared = squared;
	    }
	}
	int a = t[longest], b = t[(longest+1)%3], c = t[(longest+2)%3];
	double projection = gte::Dot(points[c] - points[a], points[b] - points[a]);
	if (!(projection > 0.0 && projection < length_squared) ||
		!splits.emplace(std::minmax(a, b), c).second)
	    return false;
    }

    seen.clear();
    for (size_t i = 0; i < triangles.size();) {
	SheetTriangle t = triangles[i];
	bool split = false;
	for (int j = 0; j < 3; ++j) {
	    int a = t[j], b = t[(j+1)%3], d = t[(j+2)%3];
	    auto it = splits.find(std::minmax(a, b));
	    if (it == splits.end())
		continue;
	    int c = it->second;
	    if (c < 0)
		return false;
	    it->second = -1;
	    ++report.edge_splits;
	    triangles[i] = {a, c, d};
	    triangles.push_back({c, b, d});
	    sources.push_back(sources[i]);
	    split = true;
	    break;
	}
	if (split)
	    continue;
	if (trimesh_triangle_degenerate(points, t, flat_tol))
	    return false;
	const int *source = faces + 3*sources[i];
	auto normal = [&](int a, int b, int c) {
	    return gte::Cross(points[b] - points[a], points[c] - points[a]);
	};
	double alignment = gte::Dot(normal(t[0], t[1], t[2]),
		normal(source[0], source[1], source[2]));
	if (!(alignment > 0.0) || !std::isfinite(alignment))
	    return false;
	std::sort(t.begin(), t.end());
	if (!seen.insert(t).second)
	    return false;
	++i;
    }
    return !triangles.empty() && (size_t)report.edge_splits == splits.size();
}

/* Corners at the same vertex belong to one fan only when connected via
 * two-use edges.  Never choose an arbitrary pair at a multiway junction. */
static bool
sheet_separate_fans(std::vector<SheetTriangle> &triangles,
	std::vector<int> &vertices, int &vertex_splits)
{
    typedef std::pair<int, int> corners;
    std::map<SheetEdge, std::vector<corners>> edges;
    int base = 0;
    for (const auto &t : triangles) {
	for (int j = 0; j < 3; ++j) {
	    int a = j, b = (j+1)%3;
	    if (t[b] < t[a])
		std::swap(a, b);
	    edges[{t[a], t[b]}].emplace_back(base+a, base+b);
	}
	base += 3;
    }
    TrimeshComponents fans(triangles.size()*3);
    for (const auto &entry : edges) {
	const auto &uses = entry.second;
	if (uses.size() == 2) {
	    fans.unite(uses[0].first, uses[1].first);
	    fans.unite(uses[0].second, uses[1].second);
	}
    }
    std::vector<int> indices(triangles.size()*3, -1);
    std::set<int> used;
    int corner = 0;
    for (auto &t : triangles) {
	for (auto &v : t) {
	    int &index = indices[fans.root(corner++)];
	    if (index < 0) {
		index = (int)vertices.size();
		vertices.push_back(v);
		if (!used.insert(v).second)
		    ++vertex_splits;
	    }
	    v = index;
	}
    }
    return trimesh_gte_valid_vertex_links(triangles, vertices.size(), NULL, true);
}
}

void
bg_trimesh_sheet_free(struct bg_trimesh_sheet *sheet)
{
    if (!sheet)
	return;
    bu_free(sheet->vertex_sources, "sheet vertices");
    bu_free(sheet->faces, "sheet faces");
    bu_free(sheet->face_sources, "sheet sources");
    bu_free(sheet->face_reversed, "sheet winding");
    *sheet = BG_TRIMESH_SHEET_INIT;
}

int
bg_trimesh_repair_sheet(struct bg_trimesh_sheet *out,
	const int *ifaces, int n_ifaces, const point_t *ipnts, int n_ipnts,
	fastf_t flat_tol, int merge_duplicates)
{
    if (!std::isfinite(flat_tol) || flat_tol < 0.0 ||
	    !out || out->vertex_sources || out->faces || out->face_sources ||
	    out->face_reversed || n_ifaces > INT_MAX / 3 ||
	    !trimesh_valid_input(ifaces, n_ifaces, ipnts, n_ipnts))
	return -1;

    bg_trimesh_sheet result = BG_TRIMESH_SHEET_INIT;
    try {
	std::vector<SheetPoint> points;
	for (int i = 0; i < n_ipnts; ++i)
	    points.push_back({ipnts[i][X], ipnts[i][Y], ipnts[i][Z]});
	std::vector<SheetTriangle> triangles;
	std::vector<int> sources, vertices;
	if (!sheet_subdivide(points, ifaces, n_ifaces, flat_tol, merge_duplicates != 0,
		result, triangles, sources) ||
		!sheet_separate_fans(triangles, vertices, result.vertex_splits))
	    return -1;

	std::vector<int> faces;
	result.num_faces = (int)triangles.size();
	result.num_vertices = (int)vertices.size();
	if (trimesh_sync_components(triangles, faces, true) < 0)
	    return -1;

	result.vertex_sources = (int *)bu_calloc(vertices.size(), sizeof(int), "sheet vertices");
	result.faces = (int *)bu_calloc(faces.size(), sizeof(int), "sheet faces");
	result.face_sources = (int *)bu_calloc(sources.size(), sizeof(int), "sheet sources");
	result.face_reversed = (int *)bu_calloc(sources.size(), sizeof(int), "sheet winding");
	std::copy(vertices.begin(), vertices.end(), result.vertex_sources);
	std::copy(faces.begin(), faces.end(), result.faces);
	std::copy(sources.begin(), sources.end(), result.face_sources);
	for (size_t i = 0; i < triangles.size(); ++i)
	    result.face_reversed[i] = faces[3*i] != triangles[i][0];
	*out = result;
	return 0;
    } catch (...) {
	bg_trimesh_sheet_free(&result);
	return -1;
    }
}


static int
bg_trimesh_repair_ex_impl(
	int **ofaces, int *n_ofaces,
	point_t **opnts, int *n_opnts,
	const int *ifaces, int n_ifaces,
	const point_t *ipnts, int n_ipnts,
	const struct bg_trimesh_repair_settings *settings,
	struct bg_trimesh_repair_report *report)
{
    struct bg_trimesh_repair_report local_report =
	BG_TRIMESH_REPAIR_REPORT_INIT;
    if (!report)
	report = &local_report;
    *report = local_report;
    report->input_vertices = n_ipnts;
    report->input_faces = n_ifaces;

    if (!ofaces || !n_ofaces || !opnts || !n_opnts)
	return -1;
    if (!trimesh_valid_input(ifaces, n_ifaces, ipnts, n_ipnts))
	return -1;

    /* Initialize output pointers */
    *ofaces = NULL;
    *n_ofaces = 0;
    *opnts = NULL;
    *n_opnts = 0;

    struct bg_trimesh_repair_settings default_settings =
	BG_TRIMESH_REPAIR_SETTINGS_INIT;
    if (!settings)
	settings = &default_settings;
    report->self_intersections_allowed =
	settings->allow_self_intersections != 0;
    if (!std::isfinite(settings->vertex_tolerance) ||
	    settings->vertex_tolerance < 0.0 ||
	    !std::isfinite(settings->max_component_area) ||
	    settings->max_component_area < 0.0 ||
	    !std::isfinite(settings->max_component_area_percent) ||
	    settings->max_component_area_percent < 0.0 ||
	    !std::isfinite(settings->max_hole_area) ||
	    settings->max_hole_area < 0.0 ||
	    !std::isfinite(settings->max_hole_area_percent) ||
	    settings->max_hole_area_percent < 0.0 ||
	    settings->max_iterations < 0)
	return -1;

    /* A topological solid may still contain a triangle whose distinct
     * vertices are geometrically collinear.  Delay the already-solid return
     * until that independent condition has also been checked. */
    int not_solid = bg_trimesh_solid2(n_ipnts, n_ifaces,
				      (fastf_t *)ipnts, (int *)ifaces,
				      NULL);

    /* Convert input arrays to GTE types. */
    std::vector<gte::Vector3<double>> verts((size_t)n_ipnts);
    for (int i = 0; i < n_ipnts; i++) {
	verts[i][0] = ipnts[i][X];
	verts[i][1] = ipnts[i][Y];
	verts[i][2] = ipnts[i][Z];
    }
    std::vector<std::array<int32_t, 3>> tris((size_t)n_ifaces);
    for (int i = 0; i < n_ifaces; i++) {
	tris[i][0] = ifaces[3*i+0];
	tris[i][1] = ifaces[3*i+1];
	tris[i][2] = ifaces[3*i+2];
    }
    report->input_area = trimesh_gte_area(verts, tris);

    /* Preserve edge closure while separating independent fans that share one
     * indexed vertex.  Geometric-degenerate removal can open small holes; if
     * it happens first, those boundaries can connect thousands of otherwise
     * independent fans and turn a topology-only split into a global repair. */
    size_t closed_invalid_links = 0;
    bool closed_links_valid = trimesh_gte_valid_vertex_links(tris,
	verts.size(), &closed_invalid_links);
    struct bg_trimesh_repair_report closed_topology =
	BG_TRIMESH_REPAIR_REPORT_INIT;
    trimesh_repair_report_topology(&closed_topology, verts, tris);
    const bool closed_edges = !closed_topology.unmatched_edges &&
	!closed_topology.excess_edges && !closed_topology.misoriented_edges;
    bool closed_links_split = false;
    if (closed_edges && !closed_links_valid &&
	    !settings->remove_small_components &&
	    !settings->separate_touching_vertices &&
	    !settings->union_components) {
	std::vector<gte::Vector3<double>> split_vertices = verts;
	std::vector<std::array<int32_t, 3>> split_triangles = tris;
	std::vector<int32_t> adjacency;
	gte::MeshRepair<double>::ConnectFacets(split_triangles, adjacency);
	gte::MeshRepair<double>::SplitNonManifoldVertices(split_vertices,
	    split_triangles, adjacency);
	if (trimesh_gte_solid(split_vertices, split_triangles) &&
		trimesh_gte_valid_vertex_links(split_triangles,
		    split_vertices.size())) {
	    report->separated_vertices += (int)(split_vertices.size() -
		verts.size());
	    verts.swap(split_vertices);
	    tris.swap(split_triangles);
	    closed_links_split = true;
	}
    }
    const size_t initial_geometric_degenerate =
	trimesh_remove_geometric_degenerate(verts, tris);
    if (!not_solid && !initial_geometric_degenerate &&
	    !settings->separate_touching_vertices &&
	    !settings->union_components && !settings->require_manifold) {
	report->output_vertices = n_ipnts;
	report->output_faces = n_ifaces;
	report->solid = 1;
	report->output_area = report->input_area;
	report->output_volume = bg_trimesh_volume(ifaces,
	    (size_t)n_ifaces, ipnts, (size_t)n_ipnts);
	if (closed_links_split)
	    return trimesh_repair_export(ofaces, n_ofaces, opnts, n_opnts,
		verts, tris, settings, report);
	return 1;
    }
    report->removed_faces += (int)initial_geometric_degenerate;
    if (tris.empty())
	return -1;

    /* Reassess orientation after the closed-link split and flat removal. */
    const int input_reoriented = trimesh_sync_closed_orientation(verts, tris);
    if (input_reoriented > 0) {
	report->reoriented_faces += input_reoriented;
	/* The synchronized candidate has already passed the indexed solid
	 * test.  It is authoritative over the unchanged source arrays. */
	not_solid = 0;
    }
    /* A caller asking only for Manifold acceptance has not authorized a
     * geometric rewrite of an already valid indexed solid.  In particular,
     * coordinate welding can merge distinct topological vertices that happen
     * to coincide and turn a valid shell into a non-manifold one.  Enabling
     * hole filling does not change this: an indexed solid has no holes, so
     * preserve it when Manifold accepts the existing topology. */
    if (!not_solid && !initial_geometric_degenerate &&
	    (closed_links_valid || closed_links_split) &&
	    !settings->separate_touching_vertices &&
	    !settings->remove_small_components &&
	    !settings->union_components && settings->require_manifold) {
	/* Only acceptance is needed here: the original indexed solid is already
	 * certified and must be preserved.  Exporting and validating a normalized
	 * copy wastes memory and can fail after Manifold accepted the input. */
	const bool manifold_accepted = trimesh_manifold_certify(verts, tris,
	    report);
	report->manifold_accepted = manifold_accepted;
	if (manifold_accepted)
	    return trimesh_repair_export(ofaces, n_ofaces, opnts, n_opnts,
		verts, tris, settings, report);
    }

    /* Duplicate removal would turn an opposed pair into one isolated
     * facet.  A displaced hole fan could then create volume around it
     * before Manifold certification sees the original component. */
    if (settings->require_manifold && settings->fill_holes &&
	    !trimesh_remove_opposed_pairs(tris, report))
	return -1;

    /* --- Pass 1: initial colocate + degenerate removal ------------------- */
    const double bbox_diag = trimesh_gte_bbox_diag(verts);
    const double vertex_tolerance = settings->vertex_tolerance > 0.0 ?
	settings->vertex_tolerance :
	((bbox_diag > 0.0) ? 1e-8 * bbox_diag : 0.0);
    /* Moving disconnected duplicate-coordinate fans does not require the
     * destructive repair sequence when the input is already an indexed
     * solid.  Recolocating first would merge a point contact into a
     * non-manifold vertex and a later split could reopen seams. */
    if (!not_solid && !initial_geometric_degenerate &&
	    settings->separate_touching_vertices &&
	    !settings->remove_small_components && !settings->fill_holes &&
	    !settings->union_components && !settings->require_manifold) {
	double displacement = 0.0;
	report->separated_vertices = (int)trimesh_separate_touching_vertices(
	    verts, tris, vertex_tolerance, &displacement);
	report->max_vertex_displacement = displacement;
	return trimesh_repair_export(ofaces, n_ofaces, opnts, n_opnts,
	    verts, tris, settings, report);
    }
    {
	gte::MeshRepair<double>::Parameters rp;
	rp.epsilon = vertex_tolerance;
	const size_t before = tris.size();
	gte::MeshRepair<double>::Repair(verts, tris, rp);
	report->removed_faces += (int)(before - tris.size());
    }
    report->removed_faces +=
	(int)trimesh_remove_geometric_degenerate(verts, tris);

    if (tris.empty())
	return -1;

    /* A fast fallback face and a rigorous neighboring face can sample their
     * shared curved edge at different densities.  Colocation alone leaves a
     * long unmatched edge opposite a chain of shorter edges.  Split such
     * boundary edges at nearby boundary vertices before classifying holes, so
     * repair closes T-junctions instead of capping both sides of the same
     * narrow crack. */
    const int max_hanging_iterations = settings->max_iterations > 0 ?
	settings->max_iterations : 10;
    for (int iteration = 0; iteration < max_hanging_iterations; ++iteration) {
	const size_t added = trimesh_split_hanging_boundary_edges(verts, tris,
	    vertex_tolerance);
	if (!added)
	    break;
	report->added_faces += (int)added;
	report->removed_faces +=
	    (int)trimesh_remove_geometric_degenerate(verts, tris);
	if (tris.empty())
	    return -1;
    }

    /* --- Pass 2: remove small disconnected components -------------------- */
    if (settings->remove_small_components) {
	double area = trimesh_gte_area(verts, tris);
	double min_comp_area = settings->max_component_area > SMALL_FASTF ?
	    settings->max_component_area : area *
	    (settings->max_component_area_percent / 100.0);
	if (min_comp_area > 0.0) {
	    size_t nf_before = tris.size();
	    gte::MeshPreprocessing<double>::RemoveSmallComponents(verts, tris, min_comp_area);
	    if (tris.size() != nf_before) {
		report->removed_faces += (int)(nf_before - tris.size());
		/* Re-run basic repair after component removal. */
		double component_bbox_diag = trimesh_gte_bbox_diag(verts);
		gte::MeshRepair<double>::Parameters rp;
		rp.epsilon = settings->vertex_tolerance > 0.0 ?
		    settings->vertex_tolerance :
		    ((component_bbox_diag > 0.0) ?
		    1e-8 * component_bbox_diag : 0.0);
		const size_t before = tris.size();
		gte::MeshRepair<double>::Repair(verts, tris, rp);
		report->removed_faces += (int)(before - tris.size());
	    }
	}
    }

    if (tris.empty())
	return -1;

    const auto hole_area_limit = [&]() {
	if (settings->max_hole_area > SMALL_FASTF)
	    return (double)settings->max_hole_area;
	if (settings->max_hole_area_percent > SMALL_FASTF)
	    return trimesh_gte_area(verts, tris) *
		((double)settings->max_hole_area_percent / 100.0);
	return 1e30;
    };

    /* --- Pass 2b: pre-fill topology normalisation -----------------------
     * The old Geogram-based repair called mesh_repair(MESH_REPAIR_DEFAULT)
     * which includes G4 (connect) + G5 (reorient) + G6 (split non-manifold)
     * BEFORE hole filling.  Without this, GTE's hole-boundary tracer can
     * encounter non-simple (self-touching) boundary loops that it aborts on,
     * leaving those holes unfilled.  Calling the full G4-G6 sequence here
     * fixes non-manifold vertices first so hole detection sees clean,
     * simple boundary loops. */
    {
	std::vector<int32_t> adj;
	gte::MeshRepair<double>::ConnectFacets(tris, adj);
	gte::MeshRepair<double>::ReorientFacetsAntiMoebius(verts, tris, adj);
	/* Look only at the surviving mesh, before even the small-cycle
	 * passes can synthesize a donor. A partial copy is never usable.
	 * Roll back the entire trial on a collision or topology failure
	 * and leave the openings to the ordinary local methods. */
	if (settings->fill_holes == BG_TRIMESH_FILL_SYMMETRY &&
		std::find(adj.begin(), adj.end(), -1) != adj.end()) {
	    using Filler = gte::MeshHoleFilling<double>;
	    Filler::Parameters fp;
	    fp.method = Filler::TriangulationMethod::Symmetry;
	    fp.maxArea = hole_area_limit();
	    fp.maxEdges = settings->max_hole_edges;
	    const size_t first = tris.size();
	    const size_t vertex_count = verts.size();
	    Filler::FillHoles(verts, tris, fp);
	    const size_t added = tris.size() - first;
	    if (trimesh_reject_intersecting_new_components(verts, tris, first, false) ||
		    trimesh_reject_invalid_added_faces(tris, first) ||
		    trimesh_reject_nonimproving_added_components(tris, first, verts.size())) {
		report->rejected_hole_faces += (int)added;
		tris.resize(first);
		verts.resize(vertex_count);
	    } else {
		report->added_faces += (int)added;
	    }
	}
	if (settings->fill_holes && settings->max_hole_edges >= 3) {
	    const double hole_limit = hole_area_limit();
	    size_t rejected = 0;
	    report->added_faces +=
		(int)trimesh_fill_triangular_boundary_cycles(verts, tris,
		    hole_limit,
		    settings->allow_self_intersections != 0, &rejected);
	    report->rejected_hole_faces += (int)rejected;
	    rejected = 0;
	    report->added_faces += (int)trimesh_fill_boundary_quads(verts,
		tris, hole_limit,
		settings->allow_self_intersections != 0, &rejected);
	    report->rejected_hole_faces += (int)rejected;
	}

	gte::MeshRepair<double>::ConnectFacets(tris, adj);
	gte::MeshRepair<double>::SplitNonManifoldVertices(verts, tris, adj);
    }

    /* --- Pass 3 + 4: iterative hole-fill + topology-repair loop -----------
     * Run fill-then-repair repeatedly.  Each post-fill round of G4-G6 may
     * expose previously blocked hole boundaries (non-simple loops caused by
     * non-manifold vertices) so subsequent FillHoles passes can fill them.
     * Stop when no new faces are added (convergence) or after a safety limit.
     *
     * This mirrors the old Geogram approach:
     *   GEO::fill_holes(gm, hole_size);
     *   GEO::mesh_repair(gm, GEO::MESH_REPAIR_DEFAULT);  // G1-G8 incl. G4-G6
     * where a single pass was sufficient because Geogram's fill_holes handles
     * complex boundary loops natively.  GTE's FillHoles requires the extra
     * G4-G6 steps to untangle the topology between iterations. */
    const int max_iterations = settings->max_iterations > 0 ?
	settings->max_iterations : 10;
    for (int iter = 0; iter < max_iterations; ++iter) {
	size_t nf_before = tris.size();

	/* Pass 3: hole filling */
	if (settings->fill_holes) {
	    gte::MeshHoleFilling<double>::Parameters fp;
	    fp.maxArea      = hole_area_limit();
	    fp.maxEdges     = settings->max_hole_edges;
	    /* Exact ear selection is quadratic in the boundary size.  When the
	     * caller explicitly permits crossings, very large boundaries are
	     * better served by the bounded linear centroid fan; downstream solid,
	     * link, and application-level fidelity checks remain mandatory. */
	    fp.steinerAboveEdges = settings->allow_self_intersections ? 512 : 0;
	    using Filler = gte::MeshHoleFilling<double>;
	    using Method = Filler::TriangulationMethod;
	    fp.autoFallback = false;
	    const auto fill = [&](Method method) {
		const size_t first = tris.size();
		const size_t vertex_count = verts.size();
		fp.method = method;
		Filler::FillHoles(verts, tris, fp);
		/* Reject an intersecting component before trying a different
		 * triangulation of the same opening. */
		report->rejected_hole_faces += (int)
		    trimesh_reject_intersecting_new_components(verts, tris,
			    first, settings->allow_self_intersections != 0);
		report->rejected_hole_faces += (int)
		    trimesh_reject_invalid_added_faces(tris, first);
		report->rejected_hole_faces += (int)
		    trimesh_reject_nonimproving_added_components(tris,
			    first, verts.size());
		if (tris.size() == first)
		    verts.resize(vertex_count);
	    };
	    fill(Method::PlanarProjection);
	    fill(Method::LSCM);

	    fp.maxValidatedEdges = 2048;
	    RTree<size_t, double, 3> ear_triangle_index;
	    size_t indexed_ear_faces = 0;
	    const auto index_ear_faces = [&]() {
		while (indexed_ear_faces < tris.size()) {
		    double minimum[3], maximum[3];
		    trimesh_repair_triangle_bounds(minimum, maximum, verts,
			tris[indexed_ear_faces]);
		    ear_triangle_index.Insert(minimum, maximum,
			indexed_ear_faces);
		    indexed_ear_faces++;
		}
	    };
	    index_ear_faces();
	    fp.triangleValidator = [&](const std::array<int32_t, 3> &candidate,
		    const std::vector<std::array<int32_t, 3>> &accepted) {
		index_ear_faces();
		double minimum[3], maximum[3];
		trimesh_repair_triangle_bounds(minimum, maximum, verts, candidate);
		std::vector<size_t> candidates;
		ear_triangle_index.Search(minimum, maximum,
		    trimesh_repair_collect_candidate, &candidates);
		for (size_t face : candidates) {
		    if (gte::MeshValidation<double>::IntersectBeyondSharedFeature(
			verts, candidate, tris[face]))
			return false;
		}
		for (const std::array<int32_t, 3> &triangle : accepted) {
		    if (gte::MeshValidation<double>::IntersectBeyondSharedFeature(
			verts, candidate, triangle))
			return false;
		}
		return true;
	    };
	    if (settings->allow_self_intersections)
		fp.triangleValidator = {};
	    fill(Method::EarClipping3D);

	    /* A non-planar hole can require an interior vertex when every
	     * boundary diagonal intersects the surrounding mesh.  Rebuild the
	     * collision index after the ear attempt.  Try a centroid fan
	     * on the full opening and, if needed, after clipping safe ears. */
	    ear_triangle_index.RemoveAll();
	    indexed_ear_faces = 0;
	    index_ear_faces();
	    fill(Method::SteinerFan);
	    report->added_faces += (int)(tris.size() - nf_before);
	}

	if (tris.empty())
	    return -1;
	report->removed_faces +=
	    (int)trimesh_remove_geometric_degenerate(verts, tris);
	if (tris.empty())
	    return -1;

	/* Pass 4: post-fill topology repair (G4+G5+G6+G8) */
	{
	    std::vector<int32_t> adj;
	    gte::MeshRepair<double>::ConnectFacets(tris, adj);
	    gte::MeshRepair<double>::ReorientFacetsAntiMoebius(verts, tris, adj);
	    const size_t unsplit_score = trimesh_topology_defect_score(tris,
		verts.size());
	    std::vector<gte::Vector3<double>> split_vertices = verts;
	    std::vector<std::array<int32_t, 3>> split_triangles = tris;
	    gte::MeshRepair<double>::ConnectFacets(split_triangles, adj);
	    gte::MeshRepair<double>::SplitNonManifoldVertices(split_vertices,
		split_triangles, adj);
	    const size_t split_score = trimesh_topology_defect_score(
		split_triangles, split_vertices.size());
	    if (split_score < unsplit_score) {
		verts.swap(split_vertices);
		tris.swap(split_triangles);
	    }
	}
	gte::MeshPreprocessing<double>::OrientNormals(verts, tris);
	bool welded_progress = false;
	if (!settings->separate_touching_vertices) {
	    const size_t before_score = trimesh_topology_defect_score(tris,
		verts.size());
	    std::vector<gte::Vector3<double>> welded_vertices = verts;
	    std::vector<std::array<int32_t, 3>> welded_triangles = tris;
	    gte::MeshRepair<double>::Parameters rp;
	    rp.epsilon = vertex_tolerance;
	    gte::MeshRepair<double>::Repair(welded_vertices,
		welded_triangles, rp);
	    const size_t after_score = trimesh_topology_defect_score(
		welded_triangles, welded_vertices.size());
	    if (after_score < before_score) {
		if (tris.size() > welded_triangles.size())
		    report->removed_faces +=
			(int)(tris.size() - welded_triangles.size());
		verts.swap(welded_vertices);
		tris.swap(welded_triangles);
		welded_progress = true;
	    }
	}
	report->repair_iterations = iter + 1;

	/* A defect-reducing re-weld can expose a simpler boundary without adding
	 * faces.  Give that boundary one more bounded fill pass before declaring
	 * convergence. */
	if (tris.size() == nf_before && !welded_progress)
	    break;
    }

    /* Splitting a non-manifold boundary vertex before filling gives the hole
     * tracer simple loops, but it leaves duplicate coordinates after those
     * loops have been closed.  Re-weld them only when the resulting indexed
     * mesh is itself a closed solid and every vertex has one circular link.
     * This reconnects intended patch seams while preserving genuinely
     * separate shells that merely touch at a point. */
    if (!settings->separate_touching_vertices) {
	std::vector<gte::Vector3<double>> welded_vertices = verts;
	std::vector<std::array<int32_t, 3>> welded_triangles = tris;
	gte::MeshRepair<double>::Parameters rp;
	rp.epsilon = vertex_tolerance;
	gte::MeshRepair<double>::Repair(welded_vertices, welded_triangles, rp);
	if (trimesh_gte_solid(welded_vertices, welded_triangles) &&
		trimesh_gte_valid_vertex_links(welded_triangles,
		welded_vertices.size())) {
	    if (tris.size() > welded_triangles.size())
		report->removed_faces +=
		    (int)(tris.size() - welded_triangles.size());
	    verts.swap(welded_vertices);
	    tris.swap(welded_triangles);
	}
    }

    /* Transactional split decisions above can expose a final small simple
     * boundary after the main fill loop has converged.  Give only that bounded
     * residue one last topology-guarded 3-D fill; the helper rejects any
     * triangle that would overuse or misorient an existing edge. */
    if (settings->fill_holes) {
	struct bg_trimesh_repair_report residue =
	    BG_TRIMESH_REPAIR_REPORT_INIT;
	trimesh_repair_report_topology(&residue, verts, tris);
	if (residue.unmatched_edges >= 3 &&
		(size_t)residue.unmatched_edges <= settings->max_hole_edges &&
		!residue.excess_edges && !residue.misoriented_edges) {
	    const size_t first_added = tris.size();
	    size_t triangular_rejected = 0;
	    (void)trimesh_fill_triangular_boundary_cycles(verts, tris, 1e30,
		settings->allow_self_intersections != 0,
		&triangular_rejected);
	    report->rejected_hole_faces += (int)triangular_rejected;
	    size_t quad_rejected = 0;
	    (void)trimesh_fill_boundary_quads(verts, tris, 1e30,
		settings->allow_self_intersections != 0, &quad_rejected);
	    report->rejected_hole_faces += (int)quad_rejected;
	    gte::MeshHoleFilling<double>::Parameters parameters;
	    parameters.maxEdges = settings->max_hole_edges;
	    parameters.maxArea = hole_area_limit();
	    if (tris.size() == first_added) {
		parameters.method = gte::MeshHoleFilling<double>::
		    TriangulationMethod::PlanarProjection;
		parameters.autoFallback = false;
		gte::MeshHoleFilling<double>::FillHoles(verts, tris,
		    parameters);
	    }
	    if (tris.size() == first_added) {
		parameters.method = gte::MeshHoleFilling<double>::
		    TriangulationMethod::LSCM;
		gte::MeshHoleFilling<double>::FillHoles(verts, tris,
		    parameters);
	    }
	    if (tris.size() == first_added) {
		parameters.method = gte::MeshHoleFilling<double>::
		    TriangulationMethod::EarClipping3D;
		gte::MeshHoleFilling<double>::FillHoles(verts, tris,
		    parameters);
	    }
	    report->rejected_hole_faces += (int)
		trimesh_reject_intersecting_new_components(verts, tris,
		    first_added,
		    settings->allow_self_intersections != 0);
	    const size_t rejected = trimesh_reject_invalid_added_faces(tris,
		first_added);
	    report->rejected_hole_faces += (int)rejected;
	    report->added_faces += (int)(tris.size() - first_added);
	}
    }

    if (settings->separate_touching_vertices) {
	double displacement = 0.0;
	report->separated_vertices = (int)trimesh_separate_touching_vertices(
	    verts, tris, vertex_tolerance, &displacement);
	report->max_vertex_displacement = displacement;
    }

    const int final_reoriented = trimesh_sync_closed_orientation(verts, tris);
    if (final_reoriented > 0)
	report->reoriented_faces += final_reoriented;

    if (settings->union_components) {
	const size_t faces_before_union = tris.size();
	bool manifold_accepted = false;
	if (trimesh_manifold_union(verts, tris, &manifold_accepted, true)) {
	    report->component_union_applied = 1;
	    if (tris.size() > faces_before_union)
		report->added_faces +=
		    (int)(tris.size() - faces_before_union);
	    else
		report->removed_faces +=
		    (int)(faces_before_union - tris.size());
	}
	report->manifold_accepted = manifold_accepted;
    }

    if (settings->require_manifold && !report->manifold_accepted) {
	bool manifold_accepted = false;
	if (trimesh_gte_solid(verts, tris) &&
		trimesh_gte_valid_vertex_links(tris, verts.size())) {
	    manifold_accepted = trimesh_manifold_certify(verts, tris, report);
	}
	if (!manifold_accepted) {
	    std::vector<gte::Vector3<double>> manifold_vertices = verts;
	    std::vector<std::array<int32_t, 3>> manifold_triangles = tris;
	    const size_t faces_before_normalization = tris.size();
	    if (trimesh_manifold_union(manifold_vertices, manifold_triangles,
		    &manifold_accepted, false)) {
		bool normalization_changed = verts.size() !=
		    manifold_vertices.size() || tris != manifold_triangles;
		if (!normalization_changed) {
		    for (size_t vertex = 0; vertex < verts.size() &&
			    !normalization_changed; ++vertex) {
			for (int axis = 0; axis < 3; ++axis) {
			    if (std::fabs(verts[vertex][axis] -
				    manifold_vertices[vertex][axis]) > 0.0) {
				normalization_changed = true;
				break;
			    }
			}
		    }
		}
		if (normalization_changed) {
		    report->manifold_normalization_applied = 1;
		    if (manifold_triangles.size() > faces_before_normalization)
			report->added_faces += (int)(manifold_triangles.size() -
			    faces_before_normalization);
		    else
			report->removed_faces += (int)(faces_before_normalization -
			    manifold_triangles.size());
		    verts.swap(manifold_vertices);
		    tris.swap(manifold_triangles);
		}
	    } else {
		manifold_accepted = false;
	    }
	}
	report->manifold_accepted = manifold_accepted;
	if (!manifold_accepted) {
	    trimesh_repair_report_topology(report, verts, tris);
	    return -1;
	}
    }

    return trimesh_repair_export(ofaces, n_ofaces, opnts, n_opnts,
	verts, tris, settings, report);
}

extern "C" int
bg_trimesh_repair_ex(
	int **ofaces, int *n_ofaces,
	point_t **opnts, int *n_opnts,
	const int *ifaces, int n_ifaces,
	const point_t *ipnts, int n_ipnts,
	const struct bg_trimesh_repair_settings *settings,
	struct bg_trimesh_repair_report *report)
{
    auto fail = [&](bool allocation_failed) {
	if (ofaces && n_ofaces) *ofaces = NULL;
	if (n_ofaces) *n_ofaces = 0;
	if (opnts && n_opnts) *opnts = NULL;
	if (n_opnts) *n_opnts = 0;
	if (report) {
	    struct bg_trimesh_repair_report reset_report =
		BG_TRIMESH_REPAIR_REPORT_INIT;
	    *report = reset_report;
	    report->input_vertices = n_ipnts;
	    report->input_faces = n_ifaces;
	    report->allocation_failed = allocation_failed ? 1 : 0;
	}
	return -1;
    };
    try {
	return bg_trimesh_repair_ex_impl(ofaces, n_ofaces, opnts, n_opnts,
		ifaces, n_ifaces, ipnts, n_ipnts, settings, report);
    } catch (const std::bad_alloc &) {
	return fail(true);
    } catch (const std::exception &) {
	return fail(false);
    } catch (...) {
	return fail(false);
    }
}

extern "C" int
bg_trimesh_repair(
	int **ofaces, int *n_ofaces,
	point_t **opnts, int *n_opnts,
	const int *ifaces, int n_ifaces,
	const point_t *ipnts, int n_ipnts,
	struct bg_trimesh_repair_opts *opts)
{
    struct bg_trimesh_repair_opts default_opts =
	BG_TRIMESH_REPAIR_OPTS_DEFAULT;
    if (!opts)
	opts = &default_opts;

    struct bg_trimesh_repair_settings settings =
	BG_TRIMESH_REPAIR_SETTINGS_INIT;
    settings.remove_small_components = 1;
    settings.max_component_area_percent = 3.0;
    settings.fill_holes = 1;
    settings.max_hole_area = opts->max_hole_area;
    settings.max_hole_area_percent = opts->max_hole_area_percent;
    return bg_trimesh_repair_ex(ofaces, n_ofaces, opnts, n_opnts,
	ifaces, n_ifaces, ipnts, n_ipnts, &settings, NULL);
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
