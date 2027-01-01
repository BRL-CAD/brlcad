/*             T R I M E S H _ S E L F _ I S E C T . C P P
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
/** @file trimesh_self_isect.cpp */

#include "common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <exception>
#include <utility>
#include <vector>

#include "bg/trimesh.h"
#include "Mathematics/MeshValidation.h"

namespace {
using Point = gte::Vector3<fastf_t>;
using Face = std::array<int32_t, 3>;
using Points = std::vector<Point>;
using Faces = std::vector<Face>;
using Validation = gte::MeshValidation<fastf_t>;


static Point
normal(const Face &t, const Points &p)
{
    return Cross(p[t[1]] - p[t[0]], p[t[2]] - p[t[0]]);
}


// The two face normals and the nine edge cross products are the
// separating axes of a pair of noncoplanar triangles. For coplanar
// contact a normal offset suffices. Work in differences so translating
// the model does not change the choice of axis.
static void
separate(const Face &a, const Face &b, Points &p, const Points &source, const fastf_t *limits)
{
    fastf_t best = std::numeric_limits<fastf_t>::max();
    Point axis{};
    auto consider = [&](Point d) {
	if (!(Normalize(d) > 0))
	    return;
	fastf_t hi = 0, lo = 0;
	for (int i : a) {
	    for (int j : b) {
		const fastf_t q = Dot(d, p[i] - p[j]);
		hi = std::max(hi, q);
		lo = std::min(lo, q);
	    }
	}
	if (hi < best) {
	    best = hi;
	    axis = d;
	}
	if (-lo < best) {
	    best = -lo;
	    axis = -d;
	}
    };
    consider(normal(a, p));
    consider(normal(b, p));
    for (int i = 0; i < 3; ++i)
	for (int j = 0; j < 3; ++j)
	    consider(Cross(p[a[i]] - p[a[(i+1)%3]], p[b[j]] - p[b[(j+1)%3]]));

    // Split the correction in proportion to the available movement.
    // A shared vertex fixes the plane. Never detach a shared edge.
    auto capacity = [&](const Face &t) {
	return std::max({limits[t[0]], limits[t[1]], limits[t[2]]});
    };
    const fastf_t left = capacity(a), right = capacity(b);
    const fastf_t total = left + right;
    if (!(total > 0) || !std::isfinite(total) || best > 2*total)
	return;
    const Point origin = p[a[0]];
    auto project = [&](int i) { return Dot(axis, p[i] - origin); };
    fastf_t hi = 0, lo = project(b[0]);
    for (int i : a)
	hi = std::max(hi, project(i));
    for (int i : b)
	lo = std::min(lo, project(i));
    fastf_t plane = hi - (hi-lo)*(left/total);
    for (int i : a)
	for (int j : b)
	    if (i == j)
		plane = project(i);

    // Leave a small gap to prevent contact after separation.
    // Use the smaller nonzero allowance so thin details on one side
    // are not opened up at the scale of the larger shell.
    constexpr fastf_t clearance_fraction = 1.e-4;
    const fastf_t margin = clearance_fraction * (left > 0 && right > 0 ? std::min(left, right) : total);
    auto move = [&](const Face &t, const Face &other, fastf_t sign) {
	for (int i : t) {
	    if (!(limits[i] > 0) || std::find(other.begin(), other.end(), i) != other.end())
		continue;
	    const fastf_t step = margin + sign*(plane - project(i));
	    if (!(step > 0))
		continue;
	    Point delta = p[i] - source[i] + (sign*step)*axis;
	    const fastf_t length = Length(delta);
	    if (length > limits[i])
		delta *= limits[i]/length;
	    p[i] = source[i] + delta;
	}
    };
    move(a, b, -1);
    move(b, a, 1);
}


// A small normal displacement on a long sliver can reverse its
// orientation. Project the signed area constraint along its gradient,
// then recheck the entire mesh since neighbors share the corrections.
static bool
restore_area(const Faces &faces, Points &p, const Points &source, const fastf_t *limits)
{
    constexpr fastf_t area_floor = 0.05;
    bool unchanged = true;
    for (const Face &t : faces) {
	const Point n = normal(t, source);
	const fastf_t deficit = area_floor*Dot(n, n) - Dot(n, normal(t, p));
	if (deficit <= 0)
	    continue;
	Point gradient[3]{};
	fastf_t sum = 0;
	for (int j = 0; j < 3; ++j) {
	    if (!(limits[t[j]] > 0))
		continue;
	    gradient[j] = Cross(p[t[(j+1)%3]] - p[t[(j+2)%3]], n);
	    sum += Dot(gradient[j], gradient[j]);
	}
	if (!(sum > 0))
	    continue;
	for (int j = 0; j < 3; ++j)
	    p[t[j]] += gradient[j]*(deficit/sum);
	unchanged = false;
    }
    return unchanged;
}


static bool
untangle(Points &p, const Faces &triangles, const fastf_t *limits)
{
    const Points source = p;
    // Limit the work on heavily overlapping input. No trial is committed
    // unless a new hierarchy over the displaced triangles reports no hits.
    constexpr int max_sweeps = 16;
    constexpr int area_sweeps = 4;
    std::vector<std::pair<size_t, size_t>> pairs;
    for (int sweep = 0; sweep < max_sweeps; ++sweep) {
	pairs.clear();
	if (Validation::VisitSelfIntersections(p, triangles, [&](size_t i, size_t j) {
	    pairs.emplace_back(i, j);
	    return pairs.size() > triangles.size();
	}))
	    return false;
	if (pairs.empty())
	    return true;
	for (const auto &pair : pairs)
	    separate(triangles[pair.first], triangles[pair.second], p, source, limits);
	for (int j = 0; j < area_sweeps; ++j)
	    if (restore_area(triangles, p, source, limits))
		break;
	for (size_t i = 0; i < p.size(); ++i)
	    if (!(Length(p[i] - source[i]) <= limits[i]))
		return false;
	for (const Face &t : triangles) {
	    const Point n = normal(t, p);
	    if (!(Dot(n, normal(t, source)) > 0) || !std::isfinite(Dot(n, n)))
		return false;
	}
    }
    return !Validation::HasSelfIntersections(p, triangles);
}


// Opposite signs exclude contact at an endpoint. The three tetrahedra
// around the directed edge have matching signs only when the piercing
// point is strictly inside the target triangle.
static bool
pierces(const Points &p, const Face &edges, const Face &target)
{
    auto side = [&](int a, int b, int c, int d) {
	const auto v = predicates::adaptive::orient3d(&p[a][0], &p[b][0], &p[c][0], &p[d][0]);
	return (v > 0) - (v < 0);
    };
    const auto [a, b, c] = target;
    int signs[3];
    for (int i = 0; i < 3; ++i)
	signs[i] = side(a, b, c, edges[i]);
    for (int i = 0; i < 3; ++i) {
	const int j = (i+1)%3;
	if (signs[i]*signs[j] >= 0)
	    continue;
	const int x = edges[i], y = edges[j];
	const int s = side(x, y, a, b);
	if (s && s == side(x, y, b, c) && s == side(x, y, c, a))
	    return true;
    }
    return false;
}


template <typename Test>
static int
check_mesh(const int *faces, size_t num_faces,
	const point_t *points, size_t num_points, const fastf_t *limits, Test test)
{
    if (num_faces == 0)
	return 0;
    if (!faces || !points || num_points == 0 ||
	num_points > static_cast<size_t>(std::numeric_limits<int32_t>::max()) ||
	num_faces > std::numeric_limits<size_t>::max() / 3)
	return -1;

    try {
	Points vertices;
	vertices.reserve(num_points);
	for (size_t i = 0; i < num_points; ++i) {
	    if (limits && (!std::isfinite(limits[i]) || limits[i] < 0))
		return -1;
	    if (!std::isfinite(points[i][0]) || !std::isfinite(points[i][1]) ||
		!std::isfinite(points[i][2]))
		return -1;
	    vertices.push_back({points[i][0], points[i][1], points[i][2]});
	}

	Faces triangles;
	triangles.reserve(num_faces);
	for (size_t i = 0; i < num_faces; ++i) {
	    std::array<int32_t, 3> tri;
	    for (size_t j = 0; j < 3; ++j) {
		int index = faces[3 * i + j];
		if (index < 0 || static_cast<size_t>(index) >= num_points)
		    return -1;
		tri[j] = static_cast<int32_t>(index);
	    }
	    if (tri[0] == tri[1] || tri[1] == tri[2] || tri[2] == tri[0])
		return -1;
	    auto normal = Cross(vertices[tri[1]] - vertices[tri[0]],
		vertices[tri[2]] - vertices[tri[0]]);
	    fastf_t area_squared = Dot(normal, normal);
	    if (!(area_squared > 0.0) || !std::isfinite(area_squared))
		return -1;
	    triangles.push_back(tri);
	}

	return test(vertices, triangles);
    } catch (std::exception const&) {
	// A C caller must receive an error code rather than a C++ exception.
	return -1;
    }
}

} // namespace


extern "C" int
bg_trimesh_self_isect(const int *faces, size_t num_faces,
	const point_t *points, size_t num_points)
{
    return check_mesh(faces, num_faces, points, num_points, nullptr,
	    [](const Points &p, const Faces &t) { return Validation::HasSelfIntersections(p, t); });
}


extern "C" int
bg_trimesh_crossings(const int *faces, size_t num_faces,
	const point_t *points, size_t num_points,
	int (*consider)(size_t, size_t, void *), int (*visit)(size_t, size_t, void *), void *data)
{
    return check_mesh(faces, num_faces, points, num_points, nullptr, [&](const Points &p, const Faces &t) {
	bool found = false;
	Validation::VisitOverlappingBounds(p, t, [&](size_t i, size_t j) {
	    if (consider && !consider(i, j, data))
		return false;
	    if (!pierces(p, t[i], t[j]) && !pierces(p, t[j], t[i]))
		return false;
	    found = true;
	    return !visit || visit(i, j, data);
	});
	return found;
    });
}


extern "C" int
bg_trimesh_untangle(const int *faces, size_t num_faces,
	point_t *points, size_t num_points, const fastf_t *limits)
{
    if (!limits)
	return -1;
    return check_mesh(faces, num_faces, points, num_points, limits, [&](Points &p, const Faces &t) {
	if (!Validation::HasSelfIntersections(p, t))
	    return 0;
	if (std::none_of(limits, limits+num_points, [](fastf_t r) { return r > 0; }) ||
		!untangle(p, t, limits))
	    return -2;
	for (size_t i = 0; i < num_points; ++i)
	    for (int j = 0; j < 3; ++j)
		points[i][j] = p[i][j];
	return 1;
    });
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
