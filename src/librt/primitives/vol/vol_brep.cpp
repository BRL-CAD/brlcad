/*                    V O L _ B R E P . C P P
 * BRL-CAD
 *
 * Copyright (c) 2008-2026 United States Government as represented by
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
/** @file vol_brep.cpp
 *
 * Construct the oriented boundary of a thresholded voxel grid.
 */

#include "common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <climits>
#include <utility>
#include <vector>

#include "raytrace.h"
#include "rt/geom.h"
#include "brep.h"
#include "brep/boolean.h"
#include "../../librt_private.h"
#include "primitives/brep/primitive_brep.h"


namespace vol_boundary {

// Bound the corner bitmap to 256 MiB and the openNURBS topology to
// about 6.5 GiB. A rectangle needs at least four trims, but neighboring
// rectangles can introduce additional vertices along any of its sides.
constexpr size_t max_padded_samples = size_t(1) << 31;
constexpr size_t max_trims = 8 * 1024 * 1024;
constexpr size_t rectangle_sides = 4;

using Ring = std::vector<int>;
using Index = std::array<size_t, 3>;

struct Rectangle {
    size_t first;
    int u, v, normal;
    size_t width, height;
    bool positive;
};

struct Span {
    size_t low, high, row;
    bool operator<(const Span &other) const
    {
	return low != other.low ? low < other.low : high < other.high;
    }
};

struct Side {
    size_t low;
    int axis;
    size_t voxel;
    int start, end;
    bool operator<(const Side &other) const
    {
	if (low != other.low)
	    return low < other.low;
	return axis != other.axis ? axis < other.axis : voxel < other.voxel;
    }
};


// Grid positions are linear indices in the (dimensions + 1) corner
// lattice. Keep them integral until all adjacency has been resolved.
struct Grid {
    const rt_vol_internal &vol;
    const Index dims;
    const Index step;
    std::vector<bool> corners;
    std::vector<Rectangle> rectangles;
    std::vector<Side> sides;
    std::vector<size_t> positions;
    std::vector<Ring> faces;
    std::vector<ON_3dPoint> points;
    std::vector<int> mates;

    explicit Grid(const rt_vol_internal &v) : vol(v), dims{v.xdim, v.ydim, v.zdim},
	step{1, dims[X] + 1, (dims[X] + 1) * (dims[Y] + 1)},
	corners(step[Z] * (dims[Z] + 1)) {}

    bool filled(const Index &p) const
    {
	if (p[X] >= dims[X] || p[Y] >= dims[Y] || p[Z] >= dims[Z])
	    return false;
	const size_t index = RT_VOL_INDEX(dims[X], dims[Y], p[X], p[Y], p[Z]);
	const auto value = vol.map[index];
	return value >= vol.lo && value <= vol.hi;
    }

    // Extend equal exposed runs across consecutive rows. The extra
    // column and row terminate all pending runs, including at a border.
    bool scan(int axis, bool positive, bool reflected)
    {
	const int u = axis == X ? Y : X;
	const int v = axis == Z ? Y : Z;
	std::vector<Span> active, current;
	Index p{};
	for (size_t slice = 0; slice < dims[axis]; ++slice) {
	    p[axis] = slice;
	    for (size_t row = 0; row <= dims[v]; ++row) {
		p[v] = row;
		current.clear();
		size_t low = 0;
		bool running = false;
		for (size_t x = 0; x <= dims[u]; ++x) {
		    p[u] = x;
		    Index other = p;
		    if (positive)
			++other[axis];
		    else if (slice > 0)
			--other[axis];
		    const bool exposed = filled(p) &&
			((!positive && slice == 0) || !filled(other));
		    if (exposed && !running)
			low = x;
		    if (!exposed && running) {
			if (current.size() >= max_trims / rectangle_sides)
			    return false;
			current.push_back({low, x, row});
		    }
		    running = exposed;
		}
		size_t i = 0;
		for (const Span &span : active) {
		    while (i < current.size() && current[i] < span)
			++i;
		    if (i < current.size() && !(span < current[i])) {
			current[i].row = span.row;
			continue;
		    }
		    const size_t first = (slice + positive)*step[axis] +
			span.row*step[v] + span.low*step[u];
		    Rectangle rect{first, u, v, axis, span.high - span.low,
			row - span.row, positive};
		    const bool forward = (u + 1) % 3 == v;
		    if (forward != (positive != reflected)) {
			std::swap(rect.u, rect.v);
			std::swap(rect.width, rect.height);
		    }
		    if (rectangles.size() >= max_trims / rectangle_sides)
			return false;
		    rectangles.push_back(rect);
		    const size_t du = rect.width * step[rect.u];
		    const size_t dv = rect.height * step[rect.v];
		    for (size_t id : {first, first + du, first + dv, first + du + dv})
			corners[id] = true;
		}
		active.swap(current);
	    }
	}
	return true;
    }

    // Split both uses of every T junction at the same lattice corner.
    // Save the occupied voxel just inside each side, sampled at its
    // lower end. This also identifies the correct mate at edge contacts.
    bool split()
    {
	positions.reserve(rectangle_sides * rectangles.size());
	sides.reserve(rectangle_sides * rectangles.size());
	faces.reserve(rectangles.size());
	for (const auto &r : rectangles) {
	    const int first = positions.size();
	    size_t prev = r.first;
	    const size_t inward = r.positive ? step[r.normal] : 0;
	    auto side = [&](int axis, size_t count, bool forward, size_t offset) {
		size_t pos = prev;
		for (size_t k = 0; k < count; ++k) {
		    pos = forward ? pos + step[axis] : pos - step[axis];
		    if (!corners[pos])
			continue;
		    if (sides.size() >= max_trims)
			return false;
		    const size_t low = std::min(prev, pos);
		    const int start = positions.size();
		    sides.push_back({low, axis, low - inward - offset, start, start + 1});
		    positions.push_back(prev);
		    prev = pos;
		}
		return true;
	    };
	    if (!side(r.u, r.width, true, 0) ||
		!side(r.v, r.height, true, step[r.u]) ||
		!side(r.u, r.width, false, step[r.v]) ||
		!side(r.v, r.height, false, 0))
		return false;
	    sides.back().end = first;
	    faces.emplace_back(positions.size() - first);
	}
	return true;
    }

    bool pair()
    {
	// Four uses mean two diagonally occupied voxels. Pair around
	// each voxel even if the sheets reconnect elsewhere in the grid.
	std::sort(sides.begin(), sides.end());
	mates.resize(sides.size());
	std::vector<int> next(sides.size());
	for (size_t i = 0; i < sides.size();) {
	    size_t end = i + 1;
	    while (end < sides.size() && sides[i].low == sides[end].low &&
		sides[i].axis == sides[end].axis)
		++end;
	    const size_t count = end - i;
	    if (count != 2 && count != 4)
		return false;
	    for (; i < end; i += 2) {
		const auto &a = sides[i], &b = sides[i + 1];
		if (positions[a.start] != positions[b.end] ||
		    positions[a.end] != positions[b.start] ||
		    (count == 4 && a.voxel != b.voxel))
		    return false;
		mates[a.end] = b.end;
		mates[b.end] = a.end;
		next[a.end] = b.start;
		next[b.end] = a.start;
	    }
	}

	// Walking from an incoming side to its mate's start traces one
	// connected fan. Coincident fans get distinct topological vertices.
	std::vector<int> ids(positions.size(), -1);
	int i = 0;
	for (auto &ring : faces) {
	    for (int &vertex : ring) {
		if (ids[i] < 0) {
		    const size_t id = positions[i];
		    int j = i;
		    do {
			if (ids[j] >= 0)
			    return false;
			ids[j] = points.size();
			j = next[j];
		    } while (j != i);
		    // rt_vol_shot uses cell corners at integer multiples
		    // of the cell size, including the origin of voxel zero.
		    points.emplace_back((id % step[Y]) * vol.cellsize[X],
			(id % step[Z] / step[Y]) * vol.cellsize[Y],
			(id / step[Z]) * vol.cellsize[Z]);
		}
		vertex = ids[i++];
	    }
	}
	return true;
    }
};
} // namespace vol_boundary


extern "C" int
_rt_vol_brep_status(ON_Brep &out, const struct rt_vol_internal *vol)
{
    using namespace vol_boundary;
    out.Destroy();
    if (!vol || vol->magic != RT_VOL_INTERNAL_MAGIC || !vol->map ||
	!vol->xdim || !vol->ydim || !vol->zdim ||
	vol->lo > vol->hi || vol->hi > UCHAR_MAX)
	return BREP_BOOLEAN_INVALID_INPUT;

    const double determinant = bn_mat_determinant(vol->mat);
    if (!std::isfinite(determinant) || ZERO(determinant) || ZERO(vol->mat[MSA]) ||
	!ZERO(vol->mat[12]) || !ZERO(vol->mat[13]) || !ZERO(vol->mat[14]))
	return BREP_BOOLEAN_INVALID_INPUT;
    size_t count = 1;
    const Index dims{vol->xdim, vol->ydim, vol->zdim};
    for (int axis = X; axis <= Z; ++axis) {
	if (!std::isfinite(vol->cellsize[axis]) || vol->cellsize[axis] <= 0.0)
	    return BREP_BOOLEAN_INVALID_INPUT;
	const size_t padding = 2 * RT_VOL_PAD;
	if (dims[axis] > max_padded_samples - padding ||
	    dims[axis] + padding > max_padded_samples / count)
	    return BREP_BOOLEAN_BUDGET_EXCEEDED;
	count *= dims[axis] + padding;
    }

    std::vector<Ring> faces;
    std::vector<ON_3dPoint> points;
    std::vector<int> mates;
    {
	// Release the lattice and pairing tables before allocating surfaces.
	Grid grid(*vol);
	for (int axis = X; axis <= Z; ++axis) {
	    for (bool positive : {false, true}) {
		if (!grid.scan(axis, positive, determinant < 0.0))
		    return BREP_BOOLEAN_BUDGET_EXCEEDED;
	    }
	}
	if (grid.rectangles.empty())
	    return BREP_BOOLEAN_EMPTY;
	if (!grid.split())
	    return BREP_BOOLEAN_BUDGET_EXCEEDED;
	if (!grid.pair())
	    return BREP_BOOLEAN_INDETERMINATE;
	faces.swap(grid.faces);
	points.swap(grid.points);
	mates.swap(grid.mates);
    }
    if (!rt_brep_from_polygons(out, points, faces, vol->mat, mates)) {
	out.Destroy();
	return BREP_BOOLEAN_INDETERMINATE;
    }
    return BREP_BOOLEAN_SUCCESS;
}


extern "C" void
rt_vol_brep(ON_Brep **b, const struct rt_db_internal *ip, const struct bn_tol *tol)
{
    if (!b || !*b || !ip || !tol)
	return;
    RT_CK_DB_INTERNAL(ip);
    const int status = _rt_vol_brep_status(**b,
	static_cast<const struct rt_vol_internal *>(ip->idb_ptr));
    if (status < BREP_BOOLEAN_SUCCESS)
	bu_log("VOL B-Rep conversion failed (status %d).\n", status);
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
