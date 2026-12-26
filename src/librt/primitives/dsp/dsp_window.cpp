/*                    D S P _ W I N D O W . C P P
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
/** @file dsp_window.cpp
 *
 * Intersect a displacement map with a grid-aligned box that spans
 * its height. Clip in sample space before constructing any B-Rep.
 */

#include "common.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>
#include <vector>

#include "raytrace.h"
#include "brep.h"
#include "../../librt_private.h"
#include "primitives/brep/primitive_brep.h"
#include "./dsp.h"


namespace dsp_window {

// Bound the two independent memory costs. A half million cells need
// about half a GiB of scratch topology. Only after grouping planes do
// we know the number of trims (about 1.2 GiB of B-Rep at this limit).
constexpr size_t max_cells = 512 * 1024;
constexpr size_t max_trims = 1536 * 1024;

using Ring = std::vector<int>;
using Edge = std::pair<int, int>;
using Polygon = std::vector<ON_3dPoint>;

struct Patch {
    Ring vertices;
    std::pair<int, int> slope;
    bool visited = false;
};


// Require one simple cycle. Multiple cycles may enclose a hole, and
// a repeated vertex may join two otherwise disjoint areas of material.
static bool
outline(Ring &loop, const std::vector<Edge> &edges)
{
    if (edges.size() < 3)
	return false;
    std::map<int, int> next;
    for (const auto &edge : edges)
	if (!next.emplace(edge).second)
	    return false;
    int i = edges.front().first;
    while (!next.empty()) {
	auto it = next.find(i);
	if (it == next.end())
	    return false;
	loop.push_back(i);
	i = it->second;
	next.erase(it);
    }
    return i == loop.front();
}


static void
clip(Polygon &face, int axis, double limit, int side)
{
    if (std::all_of(face.begin(), face.end(), [&](const ON_3dPoint &p) {
	return side * (p[axis] - limit) <= 0.0;
    }))
	return;
    Polygon clipped;
    auto previous = face.back();
    for (const auto &p : face) {
	if ((p[axis] - limit) * (previous[axis] - limit) < 0.0) {
	    // Evaluate both uses of a diagonal from the same endpoint.
	    const bool ascending = previous[axis] < p[axis];
	    const auto &a = ascending ? previous : p;
	    const auto &b = ascending ? p : previous;
	    auto intersection = a + (b - a) * ((limit - a[axis]) / (b[axis] - a[axis]));
	    intersection[axis] = limit;
	    clipped.push_back(intersection);
	}
	if (side * (p[axis] - limit) <= 0.0)
	    clipped.push_back(p);
	previous = p;
    }
    face.swap(clipped);
}


struct Grid {
    Polygon points;
    std::vector<Ring> faces;
    std::map<std::pair<double, double>, int> samples;
    std::vector<Patch> patches;
    std::map<Edge, int> incident;

    bool triangle(const ON_3dPoint &a, const ON_3dPoint &b, const ON_3dPoint &c,
	const ON_BoundingBox &box)
    {
	if (std::max({a.z, b.z, c.z}) > box.m_max.z)
	    return false;
	if (ZERO(a.z) && ZERO(b.z) && ZERO(c.z))
	    return true;

	// Each original triangle spans half a unit square with integral
	// heights. Its upward normal is exactly (-dz/dx, -dz/dy, 1).
	const auto normal = ON_CrossProduct(b - a, c - a);
	Polygon face{a, b, c};
	for (int axis : {X, Y}) {
	    clip(face, axis, box.m_min[axis], -1);
	    clip(face, axis, box.m_max[axis], 1);
	    if (face.size() < 3)
		return true;
	}

	Ring vertices;
	vertices.reserve(face.size());
	for (const auto &p : face) {
	    auto entry = samples.emplace(std::make_pair(p.x, p.y), points.size());
	    if (entry.second)
		points.push_back(p);
	    vertices.push_back(entry.first->second);
	}
	int previous = vertices.back();
	for (int i : vertices) {
	    if (i == previous || !incident.emplace(Edge(previous, i), patches.size()).second)
		return false;
	    previous = i;
	}
	patches.push_back({std::move(vertices), {-(int)normal.x, -(int)normal.y}});
	return true;
    }

    bool top(std::vector<Edge> &rim)
    {
	// Adjacency supplies the common height. Equal integer slopes
	// across a shared edge prove coplanarity without a distance test.
	for (size_t start = 0; start < patches.size(); ++start) {
	    if (patches[start].visited)
		continue;
	    std::vector<int> group{(int)start};
	    patches[start].visited = true;
	    std::vector<Edge> boundary;
	    for (size_t k = 0; k < group.size(); ++k) {
		const auto &patch = patches[group[k]];
		int previous = patch.vertices.back();
		for (int i : patch.vertices) {
		    const auto other = incident.find({i, previous});
		    if (other == incident.end()) {
			rim.emplace_back(previous, i);
			boundary.emplace_back(previous, i);
		    } else {
			// A buried zero edge has material on both sides
			// meeting only along the base.
			if (ZERO(points[i].z) && ZERO(points[previous].z))
			    return false;
			auto &neighbor = patches[other->second];
			if (neighbor.slope != patch.slope) {
			    boundary.emplace_back(previous, i);
			} else if (!neighbor.visited) {
			    group.push_back(other->second);
			    neighbor.visited = true;
			}
		    }
		    previous = i;
		}
	    }
	    Ring loop;
	    if (outline(loop, boundary))
		faces.push_back(std::move(loop));
	    else
		for (int i : group)
		    faces.push_back(std::move(patches[i].vertices));
	}
	return true;
    }

    bool close()
    {
	std::vector<Edge> rim;
	Ring perimeter;
	if (!top(rim) || !outline(perimeter, rim))
	    return false;

	// Every zero sample must be on that rim. An isolated point
	// contact would pierce the interior of the bottom face.
	size_t zeros = std::count_if(points.begin(), points.end(),
	    [](const ON_3dPoint &p) { return ZERO(p.z); });
	Ring bottom;
	for (int i : perimeter) {
	    const auto p = points[i];
	    if (ZERO(p.z)) {
		bottom.push_back(i);
		--zeros;
	    } else {
		bottom.push_back(points.size());
		points.emplace_back(p.x, p.y, 0.0);
	    }
	}
	if (zeros)
	    return false;

	for (size_t i = 0, j = perimeter.size() - 1; i < perimeter.size(); j = i++) {
	    Ring wall{perimeter[i], perimeter[j]};
	    if (bottom[j] != perimeter[j])
		wall.push_back(bottom[j]);
	    if (bottom[i] != perimeter[i])
		wall.push_back(bottom[i]);
	    if (wall.size() > 2)
		faces.push_back(std::move(wall));
	}
	std::reverse(bottom.begin(), bottom.end());
	faces.push_back(std::move(bottom));
	return true;
    }
};

} // namespace dsp_window


bool
_rt_dsp_brep_window(ON_Brep &out, const rt_db_internal *internal,
	const point_t lower, const point_t upper)
{
    const auto *dsp = rt_dsp_internal_from_ip(internal);
    if (!dsp || lower[Z] > 0.0 || upper[Z] <= 0.0)
	return false;
    ON_BoundingBox box{ON_3dPoint(lower), ON_3dPoint(upper)};
    box.m_min.x = std::max(0.0, box.m_min.x);
    box.m_min.y = std::max(0.0, box.m_min.y);
    box.m_max.x = std::min(dsp->dsp_xcnt - 1.0, box.m_max.x);
    box.m_max.y = std::min(dsp->dsp_ycnt - 1.0, box.m_max.y);
    const double x0 = std::floor(box.m_min.x), y0 = std::floor(box.m_min.y);
    if (box.m_min.x >= box.m_max.x || box.m_min.y >= box.m_max.y ||
	(std::ceil(box.m_max.x) - x0) * (std::ceil(box.m_max.y) - y0) > dsp_window::max_cells)
	return false;

    dsp_window::Grid grid;
    for (size_t y = (size_t)y0; y < box.m_max.y; ++y) {
	for (size_t x = (size_t)x0; x < box.m_max.x; ++x) {
	    const ON_3dPoint a(x, y, DSP(dsp, x, y)), b(x+1, y, DSP(dsp, x+1, y));
	    const ON_3dPoint c(x, y+1, DSP(dsp, x, y+1)), d(x+1, y+1, DSP(dsp, x+1, y+1));
	    // Adaptive cuts depend on samples outside the clipped window.
	    const bool ad = rt_dsp_cell_cut(dsp, x, y,
		dsp->dsp_xcnt - 1, dsp->dsp_ycnt - 1) == DSP_CUT_DIR_llUR;
	    if (!grid.triangle(a, b, ad ? d : c, box) || !grid.triangle(ad ? a : b, d, c, box))
		return false;
	}
    }
    grid.samples.clear();
    if (!grid.close())
	return false;
    grid.incident.clear();
    grid.patches.clear();
    if (rt_brep_from_shared_edges(out, grid.points, grid.faces, dsp->dsp_stom, dsp_window::max_trims))
	return true;
    out.Destroy();
    return false;
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
