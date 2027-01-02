/*                      V D B _ S O L I D . C P P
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
/** @addtogroup rt_vdb */
/** @{ */
/** @file primitives/vdb/vdb_solid.cpp
 *
 * The solid that the limits of a VDB object cut out of its grid.
 *
 * Grid values are interpolated linearly, one cell at a time.  The limits sort
 * the cells into solid, empty and mixed ones once, before any ray is shot.
 * Rays then pass through solid and empty cells in large blocks, and look for
 * the surface only in the mixed ones.
 *
 * Wireframes show the solid by lines around it where planes cut through.
 */
/** @} */

#include "common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <sstream>
#include <utility>
#include <vector>

#include <openvdb/openvdb.h>
#include <openvdb/tools/Dense.h>
#include <openvdb/tools/Prune.h>
#include <openvdb/tree/LeafManager.h>

#include "bu/log.h"
#include "bu/vls.h"
#include "bv/vlist.h"
#include "raytrace.h"
#include "../../librt_private.h"
#include "./vdb_private.h"


using openvdb::Coord;
using openvdb::CoordBBox;
using openvdb::Vec3d;


/* What the limits make of the cells of a grid */
class VdbCells
{
public:
    /* Solid cells have the value true.  Mixed ones, where only part may be
     * solid, are active instead.  Like cells share tiles of the tree. */
    using Tree = openvdb::BoolTree;

    VdbCells(const VdbGrid &vdb_grid, const VdbGrid::Limits &limits);

    double lo;
    double hi;
    Tree tree;
    CoordBBox extent;			/* cells that are not empty */
    openvdb::BBoxd bounds;		/* the solid itself, in index space */

private:
    void add_nodes(const VdbGrid &vdb_grid);
    void find_bounds(const VdbGrid &vdb_grid);
};


namespace {

using GridTree = openvdb::FloatTree;
using GridAccessor = openvdb::FloatGrid::ConstUnsafeAccessor;
using CellAccessor = VdbCells::Tree::ConstUnsafeAccessor;
using CellBlock = VdbCells::Tree::LeafNodeType;

constexpr openvdb::Int32 BLOCK_SIDE = CellBlock::DIM;

/* Halvings that take a crossing from the width of a cell to the last digits */
constexpr int CROSSING_HALVINGS = 48;

/* Fraction of a cell that is far above rounding and far below any detail.
 * Closer surfaces come from two cells that disagree on their common face. */
constexpr double SAME_PLACE = 1.0e-9;


/* Whether the grid says anything about a cell */
bool
has_data(const VdbGrid &grid, const GridAccessor &values, const Coord &cell)
{
    for (const Coord &corner : CoordBBox(cell, cell.offsetBy(1))) {
	float value;
	const bool active = values.probeValue(corner, value);
	if (grid.stored(value, active))
	    return true;
    }
    return false;
}


/* Sorts the cells of one block at a time */
class CellSorter
{
public:
    CellSorter(const VdbGrid &vdb_grid, const VdbCells &vdb_cells) :
	grid(vdb_grid), lo(vdb_cells.lo), hi(vdb_cells.hi)
    {
    }

    CellSorter(const CellSorter &other, tbb::split) :
	grid(other.grid), lo(other.lo), hi(other.hi)
    {
    }

    void join(const CellSorter &other)
    {
	extent.expand(other.extent);
    }

    void operator()(CellBlock &block, size_t)
    {
	/* The last cells reach into the next blocks */
	constexpr int SIDE = BLOCK_SIDE + 1;
	static const int CORNERS[] = {
	    0, 1, SIDE, SIDE + 1,
	    SIDE * SIDE, SIDE * SIDE + 1, SIDE * SIDE + SIDE, SIDE * SIDE + SIDE + 1
	};
	const Coord origin = block.origin();
	float voxels[SIDE * SIDE * SIDE];
	openvdb::tools::Dense<float> dense(
		CoordBBox(origin, origin.offsetBy(BLOCK_SIDE)), voxels);
	openvdb::tools::copyToDense(*grid.values, dense, true);

	const GridAccessor values = grid.values->getConstUnsafeAccessor();
	const float outside = grid.values->background();
	for (openvdb::Index i = 0; i < CellBlock::SIZE; ++i) {
	    const Coord place = CellBlock::offsetToLocalCoord(i);
	    const float *first = voxels +
		(place[0] * SIDE + place[1]) * SIDE + place[2];
	    float lowest = first[0];
	    float highest = first[0];
	    for (const int corner : CORNERS) {
		lowest = std::min(lowest, first[corner]);
		highest = std::max(highest, first[corner]);
	    }

	    bool empty = highest < lo || lowest > hi;
	    if (!empty && EQUAL(lowest, outside) && EQUAL(highest, outside))
		empty = !has_data(grid, values, origin + place);
	    const bool solid = !empty && lowest >= lo && highest <= hi;
	    block.setValueOnly(i, solid);
	    block.setActiveState(i, !empty && !solid);
	    if (!empty)
		extent.expand(origin + place);
	}
    }

    CoordBBox extent;			/* cells that are not empty */

private:
    const VdbGrid &grid;
    const double lo;
    const double hi;
};


/* The values along a straight line through a cell, from 0 where it enters to
 * 1 where it leaves */
class CellLine
{
public:
    CellLine(const VdbCell &cell, const Vec3d &enter, const Vec3d &leave)
    {
	/* Values are linear along each axis, so along a line they are a cubic.
	 * As a Bezier curve, its control points are averages of the values at
	 * places that mix the coordinates of both ends. */
	double near_enter = 0.0;
	double near_leave = 0.0;
	for (int axis = 0; axis < 3; ++axis) {
	    Vec3d mostly_enter = enter;
	    Vec3d mostly_leave = leave;
	    std::swap(mostly_enter[axis], mostly_leave[axis]);
	    near_enter += cell.value(mostly_enter);
	    near_leave += cell.value(mostly_leave);
	}
	const double first = cell.value(enter);
	const double last = cell.value(leave);
	c0 = first;
	c1 = near_enter - 3.0 * first;
	c2 = 3.0 * first - 2.0 * near_enter + near_leave;
	c3 = last - near_leave + near_enter - first;
    }

    double at(double s) const
    {
	return ((c3 * s + c2) * s + c1) * s + c0;
    }

    /* Places where the values turn from rising to falling or back.  Returns
     * how many there are, at most two. */
    int turns(double places[2]) const
    {
	const double a = 3.0 * c3;
	const double b = 2.0 * c2;
	const double under_root = b * b - 4.0 * a * c1;
	if (under_root < 0.0)
	    return 0;

	/* Both roots without subtracting nearly equal numbers.  One that does
	 * not exist comes out as infinite or not a number, and is no turn. */
	const double sum = -0.5 * (b + std::copysign(std::sqrt(under_root), b));
	int count = 0;
	for (const double place : {sum / a, c1 / sum}) {
	    if (place > 0.0 && place < 1.0)
		places[count++] = place;
	}
	if (count == 2 && places[0] > places[1])
	    std::swap(places[0], places[1]);
	return count;
    }

    /* Narrow a stretch without turns to where the values are from lo through
     * hi.  Returns whether anything is left. */
    bool clip(double lo, double hi, double &from, double &to) const
    {
	const double start = from;
	const double end = to;
	const double first = at(start);
	const double last = at(end);
	if (std::max(first, last) < lo || std::min(first, last) > hi)
	    return false;

	if (first < lo || first > hi)
	    from = crossing(first < lo ? lo : hi, start, end);
	if (last < lo || last > hi)
	    to = crossing(last < lo ? lo : hi, start, end);
	return true;
    }

private:
    double crossing(double level, double from, double to) const
    {
	const bool rises = at(from) < at(to);
	for (int i = 0; i < CROSSING_HALVINGS; ++i) {
	    const double middle = 0.5 * (from + to);
	    if ((at(middle) < level) == rises)
		from = middle;
	    else
		to = middle;
	}
	return 0.5 * (from + to);
    }

    double c0;
    double c1;
    double c2;
    double c3;
};


/* A ray in index space, keeping the distances of the model */
struct Path {
    Vec3d origin;
    Vec3d direction;

    Vec3d at(double t) const
    {
	return origin + direction * t;
    }

    /* Place within a cell, from 0 to 1 along each axis */
    Vec3d place(double t, const Coord &cell) const
    {
	Vec3d within = at(t) - cell.asVec3d();
	for (int axis = 0; axis < 3; ++axis)
	    within[axis] = std::min(std::max(within[axis], 0.0), 1.0);
	return within;
    }

    /* Which way the path moves along an axis: -1, 0 or 1 */
    int step(int axis) const
    {
	if (ZERO(direction[axis]))
	    return 0;
	return direction[axis] > 0.0 ? 1 : -1;
    }

    /* Distance to where the path enters a block of cells, and the axis of the
     * side that it enters through.  Infinite when it passes by. */
    double enter(const CoordBBox &block, int &axis) const
    {
	double latest = -std::numeric_limits<double>::infinity();
	for (int i = 0; i < 3; ++i) {
	    if (!step(i)) {
		if (origin[i] < block.min()[i] || origin[i] > block.max()[i] + 1)
		    return std::numeric_limits<double>::infinity();
		continue;
	    }
	    const int side = step(i) > 0 ? block.min()[i] : block.max()[i] + 1;
	    const double t = (side - origin[i]) / direction[i];
	    if (t > latest) {
		latest = t;
		axis = i;
	    }
	}
	return latest;
    }

    /* The same for where it leaves, for a path that does not pass by */
    double leave(const CoordBBox &block, int &axis) const
    {
	double soonest = std::numeric_limits<double>::infinity();
	for (int i = 0; i < 3; ++i) {
	    if (!step(i))
		continue;
	    const int side = step(i) > 0 ? block.max()[i] + 1 : block.min()[i];
	    const double t = (side - origin[i]) / direction[i];
	    if (t < soonest) {
		soonest = t;
		axis = i;
	    }
	}
	return soonest;
    }
};


/* The cell of a block that holds a point */
Coord
cell_within(const CoordBBox &block, const Vec3d &point)
{
    /* Rounding can put a point on the edge just outside */
    return Coord::minComponent(block.max(),
	    Coord::maxComponent(block.min(), Coord::floor(point)));
}


/* The block of cells around one that are all like it */
CoordBBox
block_around(const CellAccessor &cells, const Coord &cell)
{
    /* Sizes of what a tree stores as one value: nothing at all, then a tile
     * at each level from the root down, then a single one */
    using Upper = VdbCells::Tree::RootNodeType::ChildNodeType;
    using Lower = Upper::ChildNodeType;
    static const openvdb::Int32 SIDES[] = {
	Upper::DIM, Upper::DIM, Lower::DIM, CellBlock::DIM, 1
    };
    const openvdb::Int32 side = SIDES[cells.getValueDepth(cell) + 1];
    return CoordBBox::createCube(cell & ~(side - 1), side);
}


/* Where a path goes into or out of the solid */
struct Crossing {
    double t;
    Coord cell;				/* whose values change there */
    int face;				/* axis of the cell face it is on, or -1 for inside */
};

} /* namespace */


VdbCells::VdbCells(const VdbGrid &vdb_grid, const VdbGrid::Limits &limits) :
    lo(limits.first), hi(limits.second), tree(false)
{
    add_nodes(vdb_grid);
    openvdb::tree::LeafManager<Tree> blocks(tree);
    CellSorter sorter(vdb_grid, *this);
    blocks.reduce(sorter);
    extent = sorter.extent;
    find_bounds(vdb_grid);
    openvdb::tools::prune(tree);
}


/* Fill in what tiles of the grid settle, and add the blocks to be sorted */
void
VdbCells::add_nodes(const VdbGrid &vdb_grid)
{
    std::vector<CoordBBox> nodes;
    const GridTree &values = vdb_grid.values->tree();
    auto tile = values.cbeginValueAll();
    tile.setMaxDepth(GridTree::ValueAllCIter::LEAF_DEPTH - 1);
    for (; tile; ++tile) {
	if (!vdb_grid.stored(*tile, tile.isValueOn()))
	    continue;
	nodes.push_back(tile.getBoundingBox());
	if (*tile >= lo && *tile <= hi)
	    tree.fill(nodes.back(), true, false);
    }
    for (auto leaf = values.cbeginLeaf(); leaf; ++leaf)
	nodes.push_back(leaf->getNodeBoundingBox());

    /* Cells reach from one voxel to the next.  Those within a node are all
     * between its own voxels, which leaves the blocks along its sides, and the
     * ones before it that reach into it. */
    for (const CoordBBox &node : nodes) {
	const Coord first = node.min().offsetBy(-BLOCK_SIDE);
	const Coord last = node.max().offsetBy(1 - BLOCK_SIDE);
	for (openvdb::Int32 x = first[0]; x <= last[0]; x += BLOCK_SIDE) {
	    for (openvdb::Int32 y = first[1]; y <= last[1]; y += BLOCK_SIDE) {
		const bool side = x == first[0] || x == last[0] ||
		    y == first[1] || y == last[1];
		const openvdb::Int32 step = side ? BLOCK_SIDE : last[2] - first[2];
		for (openvdb::Int32 z = first[2]; z <= last[2]; z += step)
		    tree.touchLeaf(Coord(x, y, z));
	    }
	}
    }
}


/* Every cell that is not empty holds some of the solid, so only the outermost
 * layers of cells can reach its sides.  Tiles are never among them, as cells
 * that reach into a tile surround it. */
void
VdbCells::find_bounds(const VdbGrid &vdb_grid)
{
    const GridAccessor values = vdb_grid.values->getConstUnsafeAccessor();
    CoordBBox inner = extent;
    inner.expand(-1);
    for (auto block = tree.cbeginLeaf(); block; ++block) {
	if (inner.isInside(block->getNodeBoundingBox()))
	    continue;
	for (auto state = block->cbeginValueAll(); state; ++state) {
	    const Coord cell = state.getCoord();
	    if ((!*state && !state.isValueOn()) || inner.isInside(cell))
		continue;

	    /* The solid part of a cell reaches as far as it does on the cell's
	     * edges: it ends either where an edge crosses a limit or on a face,
	     * and what is on a face shows on the edges around it. */
	    const Vec3d base = cell.asVec3d();
	    const VdbCell corners(values, cell);
	    for (int edge = 0; edge < 12; ++edge) {
		const int axis = edge / 4;
		Vec3d start(0.0);
		start[(axis + 1) % 3] = edge & 1;
		start[(axis + 2) % 3] = (edge >> 1) & 1;
		Vec3d end = start;
		end[axis] = 1.0;
		double from = 0.0;
		double to = 1.0;
		if (CellLine(corners, start, end).clip(lo, hi, from, to)) {
		    bounds.expand(base + start + (end - start) * from);
		    bounds.expand(base + start + (end - start) * to);
		}
	    }
	}
    }
}


namespace {

using Line = VdbOutline::Line;
using Corners = decltype(VdbOutline::corners);

/* Steps from one corner of a box to the next along each axis */
constexpr int CORNER_STEPS[] = {1, 2, 4};


Corners
box_corners(const openvdb::BBoxd &box)
{
    const Vec3d ends[2] = {box.min(), box.max()};
    Corners corners;
    for (int i = 0; i < 8; ++i)
	corners[i] = Vec3d(ends[i & 1][0], ends[(i >> 1) & 1][1], ends[(i >> 2) & 1][2]);
    return corners;
}


template <typename Points>
Points
place(const Points &points, const mat_t matrix)
{
    Points placed = points;
    for (size_t i = 0; i < points.size(); ++i)
	MAT4X3PNT(placed[i], matrix, points[i]);
    return placed;
}


void
bound(const Corners &corners, point_t minimum, point_t maximum)
{
    VSETALL(minimum, INFINITY);
    VSETALL(maximum, -INFINITY);
    for (const Vec3d &corner : corners)
	VMINMAX(minimum, maximum, corner);
}

} /* namespace */


VdbSolid::VdbSolid(const std::shared_ptr<const VdbGrid> &grid,
	const struct rt_vdb_internal *vdb) :
    placement(grid, vdb->grid2model)
{
    const VdbGrid::Limits limits(static_cast<float>(vdb->lo),
	    static_cast<float>(vdb->hi));
    cells = grid->solids.get(limits,
	    [&]() { return std::make_shared<const VdbCells>(*grid, limits); });
    if (cells->bounds.empty()) {
	std::ostringstream message;
	message << "no part of grid '" << grid->name <<
	    "' lies within the limits; its values run from " <<
	    grid->lowest << " to " << grid->highest;
	throw VdbError(RT_FIELD_STATUS_INVALID, message.str());
    }
}


void
VdbSolid::bounds(point_t minimum, point_t maximum) const
{
    bound(place(box_corners(cells->bounds), placement.index2model), minimum, maximum);
}


std::vector<VdbSpan>
VdbSolid::spans(const point_t origin, const vect_t direction, double t_min, double t_max) const
{
    std::vector<VdbSpan> found;
    Path path = {placement.point_to_index(origin), placement.vector_to_index(direction)};
    int face = -1;
    int last_face = -1;
    double start = path.enter(cells->extent, face);
    if (start < t_min) {
	start = t_min;
	face = -1;
    }
    const double stop = std::min(path.leave(cells->extent, last_face), t_max);
    if (!(start < stop))
	return found;

    /* Measured from here, distances lose no digits to a far away origin */
    path.origin = path.at(start);

    const VdbGrid &grid = *placement.grid;
    const GridAccessor values = grid.values->getConstUnsafeAccessor();
    const CellAccessor states(cells->tree);
    const double same_place = SAME_PLACE / std::max({std::abs(path.direction[0]),
	    std::abs(path.direction[1]), std::abs(path.direction[2])});

    /* Write the direction that faces out of the solid */
    const auto set_normal = [&](vect_t normal, const Crossing &crossing, bool entering) {
	Vec3d index_normal(0.0);
	/* Past the end of the data there are no values to go by, only the end */
	if (crossing.face >= 0 && !has_data(grid, values, crossing.cell))
	    index_normal[crossing.face] = 1.0;
	else
	    index_normal = VdbCell(values, crossing.cell).gradient(
		    path.place(crossing.t, crossing.cell));
	/* However slowly the values change, they show where the surface faces.
	 * Where they do not change at all, let it face the ray. */
	if (index_normal.normalize(std::numeric_limits<double>::min()))
	    placement.normal_to_model(normal, index_normal);
	else
	    VMOVE(normal, direction);
	VUNITIZE(normal);
	if ((VDOT(normal, direction) > 0.0) == entering)
	    VREVERSE(normal, normal);
    };

    Crossing in = {0.0, Coord(), -1};
    Crossing out = {-std::numeric_limits<double>::infinity(), Coord(), -1};
    const auto finish = [&]() {
	if (out.t - in.t <= same_place)
	    return;
	found.emplace_back();
	VdbSpan &span = found.back();
	span.t0 = start + in.t;
	span.t1 = start + out.t;
	set_normal(span.normal0, in, true);
	set_normal(span.normal1, out, false);
    };
    const auto add = [&](const Crossing &from, const Crossing &to) {
	if (from.t - out.t > same_place) {
	    finish();
	    in = from;
	}
	out = to;
    };

    double t = 0.0;
    Coord cell = cell_within(cells->extent, path.origin);
    while (cells->extent.isInside(cell) && start + t < stop) {
	Coord previous = cell;
	if (face >= 0)
	    previous[face] -= path.step(face);

	const bool mixed = states.isValueOn(cell);
	CoordBBox block = mixed ? CoordBBox(cell, cell) : block_around(states, cell);
	/* A path that comes in from the far side starts on the edge of the
	 * extent, which a larger block would take for a cell outside of it */
	block.intersect(cells->extent);
	int next_face = 0;
	const double end = std::max(t, path.leave(block, next_face));
	Coord next = cell_within(block, path.at(end));
	next[next_face] = path.step(next_face) > 0 ?
	    block.max()[next_face] + 1 : block.min()[next_face] - 1;

	if (mixed) {
	    const CellLine line(VdbCell(values, cell), path.place(t, cell), path.place(end, cell));
	    double places[2];
	    const int turns = line.turns(places);
	    double from = 0.0;
	    for (int i = 0; i <= turns; ++i) {
		const double to = i < turns ? places[i] : 1.0;
		double first = from;
		double last = to;
		if (line.clip(cells->lo, cells->hi, first, last)) {
		    add(first > 0.0 ? Crossing{t + first * (end - t), cell, -1} :
			    Crossing{t, previous, face},
			    last < 1.0 ? Crossing{t + last * (end - t), cell, -1} :
			    Crossing{end, next, next_face});
		}
		from = to;
	    }
	} else if (states.getValue(cell)) {
	    add({t, previous, face}, {end, next, next_face});
	}

	t = end;
	cell = next;
	face = next_face;
    }
    finish();
    return found;
}


namespace {

/* Planes that cut the longest side of a solid, enough for thin slanted parts
 * to hold together.  Shorter sides get as many as fit at the same distance,
 * but at least one. */
constexpr int CUTS = 10;

/* How far kept lines may be off, as part of the longest side.  At a tenth of
 * the usual tolerance, they leave room for finer ones and are still small. */
constexpr double KEPT_TOLERANCE = 1.0e-3;


/* Where a plane cuts a solid.  The plane goes through a layer of voxels, which
 * spares interpolating between layers, and shows the cells that start there. */
class Cut
{
public:
    Cut(const VdbGrid &vdb_grid, const VdbCells &vdb_cells, int normal, openvdb::Int32 position) :
	lo(vdb_cells.lo), hi(vdb_cells.hi),
	values(vdb_grid.values->getConstUnsafeAccessor()), states(vdb_cells.tree),
	axis(normal), layer(position), right(0), up(0)
    {
	right[(axis + 1) % 3] = 1;
	up[(axis + 2) % 3] = 1;
    }

    /* Look for the surface in a block of cells.  If they are all solid, it can
     * only be along the sides of the block. */
    void add(CoordBBox block, bool solid)
    {
	if (layer < block.min()[axis] || layer > block.max()[axis])
	    return;
	block.min()[axis] = layer;
	block.max()[axis] = layer;
	const CoordBBox inner(block.min() + right + up, block.max() - right - up);
	for (const Coord &cell : block) {
	    if (!(solid && inner.isInside(cell)) && !empty(cell))
		add_cell(cell);
	}
    }

    /* Join the pieces into lines.  With the solid to the left of every piece,
     * as many start at a place as end there, and so all lines close. */
    std::vector<Line> join()
    {
	std::vector<Line> lines;
	while (!pieces.empty()) {
	    Line line(1, pieces.begin()->first);
	    for (auto piece = pieces.begin(); piece != pieces.end(); piece = pieces.find(line.back())) {
		line.push_back(piece->second);
		pieces.erase(piece);
	    }
	    lines.push_back(line);
	}
	return lines;
    }

private:
    /* Any order will do to look up places */
    struct Order {
	bool operator()(const Vec3d &a, const Vec3d &b) const
	{
	    return std::lexicographical_compare(a.asPointer(), a.asPointer() + 3,
		    b.asPointer(), b.asPointer() + 3);
	}
    };

    bool empty(const Coord &cell) const
    {
	bool solid;
	const bool mixed = states.probeValue(cell, solid);
	return !mixed && !solid;
    }

    /* Where the values reach a limit between two corners.  The cells on either
     * side go past in opposite directions, but have to find the same place down
     * to the last digit. */
    Vec3d crossing(Coord a, Coord b, double limit) const
    {
	if (b < a)
	    std::swap(a, b);
	const double at_a = values.getValue(a);
	const double at_b = values.getValue(b);
	return a.asVec3d() + (b - a).asVec3d() * ((limit - at_a) / (at_b - at_a));
    }

    /* Narrow the side between two corners to what is in the solid.  Returns
     * whether anything is. */
    bool clip(const Coord &start, const Coord &end, Vec3d &from, Vec3d &to) const
    {
	const double first = values.getValue(start);
	const double last = values.getValue(end);
	if (std::max(first, last) < lo || std::min(first, last) > hi)
	    return false;

	const auto narrow = [&](const Coord &corner, double value) {
	    if (value < lo)
		return crossing(start, end, lo);
	    if (value > hi)
		return crossing(start, end, hi);
	    return corner.asVec3d();
	};
	from = narrow(start, first);
	to = narrow(end, last);
	return true;
    }

    void add_cell(const Coord &cell)
    {
	/* Counterclockwise, each side after its first corner */
	const Coord corners[] = {cell, cell + right, cell + right + up, cell + up};
	const bool ends[] = {
	    empty(cell - up), empty(cell + right), empty(cell + up), empty(cell - right)
	};
	if (!states.isValueOn(cell) && !(ends[0] || ends[1] || ends[2] || ends[3]))
	    return;

	Vec3d from[4];
	Vec3d to[4];
	int count = 0;
	for (int side = 0; side < 4; ++side) {
	    if (!clip(corners[side], corners[(side + 1) % 4], from[count], to[count]))
		continue;
	    /* The solid also ends where the data does */
	    if (ends[side])
		add_piece(from[count], to[count]);
	    ++count;
	}
	/* Within the cell, the surface leads from each side to the next.  Two
	 * opposite corners may instead be solid on their own, but that is too
	 * small to see. */
	for (int i = 0; i < count; ++i)
	    add_piece(to[i], from[(i + 1) % count]);
    }

    void add_piece(const Vec3d &from, const Vec3d &to)
    {
	if (from != to)
	    pieces.emplace(from, to);
    }

    const double lo;
    const double hi;
    const GridAccessor values;
    const CellAccessor states;
    const int axis;
    const openvdb::Int32 layer;
    Coord right;			/* steps along the plane */
    Coord up;
    std::multimap<Vec3d, Vec3d, Order> pieces;	/* ends by starts */
};


/* Distance of a point from the straight line between two others */
double
distance_from(const Vec3d &point, const Vec3d &start, const Vec3d &end)
{
    const Vec3d way = end - start;
    const double length_sq = way.lengthSqr();
    const double part = length_sq > 0.0 ? (point - start).dot(way) / length_sq : 0.0;
    return (start + way * std::clamp(part, 0.0, 1.0) - point).length();
}


/* Leave out the points of a closed line that it does not need to stay within a
 * tolerance.  Nothing remains of a line that is no larger than that. */
Line
simplify(const Line &line, double tolerance)
{
    std::vector<bool> needed(line.size());
    std::vector<std::pair<size_t, size_t>> stretches = {{0, line.size() - 1}};
    while (!stretches.empty()) {
	const size_t first = stretches.back().first;
	const size_t last = stretches.back().second;
	stretches.pop_back();
	size_t farthest = first;
	double distance = tolerance;
	for (size_t i = first + 1; i < last; ++i) {
	    const double here = distance_from(line[i], line[first], line[last]);
	    if (here > distance) {
		farthest = i;
		distance = here;
	    }
	}
	if (farthest == first)
	    continue;
	needed[first] = needed[farthest] = needed[last] = true;
	stretches.emplace_back(first, farthest);
	stretches.emplace_back(farthest, last);
    }

    Line simple;
    for (size_t i = 0; i < line.size(); ++i) {
	if (needed[i])
	    simple.push_back(line[i]);
    }
    return simple;
}


void
draw(struct bu_list *vhead, const Line &line)
{
    int command = BV_VLIST_LINE_MOVE;
    for (const Vec3d &point : line) {
	BV_ADD_VLIST(&rt_vlfree, vhead, point, command);
	command = BV_VLIST_LINE_DRAW;
    }
}


/* Hand the outline of an object to action, or log why there is none */
template <typename Action>
int
with_outline(const struct rt_db_internal *ip, Action action)
{
    const struct rt_vdb_internal *vdb =
	static_cast<const struct rt_vdb_internal *>(ip->idb_ptr);
    RT_VDB_CK_MAGIC(vdb);

    struct bu_vls messages = BU_VLS_INIT_ZERO;
    const enum rt_field_status status = vdb_guard(&messages, [&]() {
	action(*vdb_outline(vdb), vdb->grid2model);
    });
    if (status != RT_FIELD_STATUS_OK)
	bu_log("VDB object: %s\n", bu_vls_cstr(&messages));
    bu_vls_free(&messages);
    return status == RT_FIELD_STATUS_OK ? 0 : -1;
}

} /* namespace */


VdbOutline
VdbSolid::outline() const
{
    const VdbGrid &grid = *placement.grid;
    const openvdb::math::Transform &index2grid = grid.values->transform();
    const Coord layers = cells->extent.dim();
    const Vec3d size = layers.asVec3d() * grid.values->voxelSize();
    const double longest = std::max({size[0], size[1], size[2]});

    std::vector<Cut> cuts;
    for (int axis = 0; axis < 3; ++axis) {
	const int count = std::clamp(static_cast<int>(std::lround(CUTS * size[axis] / longest)),
		1, layers[axis]);
	for (int i = 0; i < count; ++i)
	    cuts.emplace_back(grid, *cells, axis, cells->extent.min()[axis] +
		    static_cast<openvdb::Int32>((i + 0.5) * layers[axis] / count));
    }

    const auto add_block = [&](const CoordBBox &block, bool solid) {
	for (Cut &cut : cuts)
	    cut.add(block, solid);
    };
    for (auto block = cells->tree.cbeginLeaf(); block; ++block)
	add_block(block->getNodeBoundingBox(), false);
    auto tile = cells->tree.cbeginValueAll();
    tile.setMaxDepth(VdbCells::Tree::ValueAllCIter::LEAF_DEPTH - 1);
    for (; tile; ++tile) {
	if (*tile || tile.isValueOn())
	    add_block(tile.getBoundingBox(), *tile);
    }

    VdbOutline outline;
    for (Cut &cut : cuts) {
	for (Line &line : cut.join()) {
	    for (Vec3d &point : line)
		point = index2grid.indexToWorld(point);
	    line = simplify(line, KEPT_TOLERANCE * longest);
	    if (!line.empty())
		outline.lines.push_back(line);
	}
    }
    outline.corners = box_corners(cells->bounds);
    for (Vec3d &corner : outline.corners)
	corner = index2grid.indexToWorld(corner);
    return outline;
}


extern "C" int
rt_vdb_prep(struct soltab *stp, struct rt_db_internal *ip, struct rt_i *UNUSED(rtip))
{
    const struct rt_vdb_internal *vdb =
	static_cast<const struct rt_vdb_internal *>(ip->idb_ptr);
    RT_VDB_CK_MAGIC(vdb);

    struct bu_vls messages = BU_VLS_INIT_ZERO;
    const enum rt_field_status status = vdb_guard(&messages, [&]() {
	std::unique_ptr<VdbSolid> solid = std::make_unique<VdbSolid>(vdb_grid(vdb, NULL), vdb);
	const VdbGrid &grid = *solid->placement.grid;
	if (std::isfinite(vdb->lo) && static_cast<float>(vdb->lo) < grid.lowest)
	    bu_log("WARNING: VDB '%s': lo %g has no effect, as no value is below %g\n",
		    stp->st_name, vdb->lo, grid.lowest);
	if (std::isfinite(vdb->hi) && static_cast<float>(vdb->hi) > grid.highest)
	    bu_log("WARNING: VDB '%s': hi %g has no effect, as no value is above %g\n",
		    stp->st_name, vdb->hi, grid.highest);
	solid->bounds(stp->st_min, stp->st_max);
	stp->st_specific = solid.release();
    });
    if (status != RT_FIELD_STATUS_OK)
	bu_log("VDB '%s': %s\n", stp->st_name, bu_vls_cstr(&messages));
    bu_vls_free(&messages);
    if (status != RT_FIELD_STATUS_OK)
	return -1;

    vect_t half;
    VADD2SCALE(stp->st_center, stp->st_max, stp->st_min, 0.5);
    VSUB2SCALE(half, stp->st_max, stp->st_min, 0.5);
    stp->st_aradius = std::max({half[X], half[Y], half[Z]});
    stp->st_bradius = MAGNITUDE(half);
    return 0;
}


extern "C" int
rt_vdb_shot(struct soltab *stp, struct xray *rp, struct application *ap, struct seg *seghead)
{
    const std::vector<VdbSpan> spans =
	static_cast<const VdbSolid *>(stp->st_specific)->spans(rp->r_pt, rp->r_dir,
		-INFINITY, INFINITY);

    for (const VdbSpan &span : spans) {
	struct seg *segp;
	RT_GET_SEG(segp, ap->a_resource);
	segp->seg_stp = stp;
	segp->seg_in.hit_dist = span.t0;
	segp->seg_in.hit_surfno = 0;
	VMOVE(segp->seg_in.hit_vpriv, span.normal0);
	segp->seg_out.hit_dist = span.t1;
	segp->seg_out.hit_surfno = 0;
	VMOVE(segp->seg_out.hit_vpriv, span.normal1);
	BU_LIST_INSERT(&(seghead->l), &(segp->l));
    }
    return static_cast<int>(2 * spans.size());
}


extern "C" void
rt_vdb_free(struct soltab *stp)
{
    delete static_cast<VdbSolid *>(stp->st_specific);
    stp->st_specific = NULL;
}


extern "C" int
rt_vdb_bbox(struct rt_db_internal *ip, point_t *min, point_t *max,
	const struct bn_tol *UNUSED(tol))
{
    return with_outline(ip, [&](const VdbOutline &outline, const mat_t grid2model) {
	bound(place(outline.corners, grid2model), *min, *max);
    });
}


extern "C" int
rt_vdb_plot(struct bu_list *vhead, struct rt_db_internal *ip,
	const struct bg_tess_tol *ttol, const struct bn_tol *UNUSED(tol),
	const struct bview *UNUSED(info))
{
    BU_CK_LIST_HEAD(vhead);
    return with_outline(ip, [&](const VdbOutline &outline, const mat_t grid2model) {
	const Corners corners = place(outline.corners, grid2model);
	double longest = 0.0;
	for (const int step : CORNER_STEPS)
	    longest = std::max(longest, (corners[step] - corners[0]).length());
	const double tolerance = primitive_get_absolute_tolerance(ttol, longest);
	bool missed = true;
	for (const Line &line : outline.lines) {
	    const Line simple = simplify(place(line, grid2model), tolerance);
	    draw(vhead, simple);
	    missed = missed && simple.empty();
	}
	if (!missed)
	    return;

	/* Small things can lie between the planes, but should show up too */
	for (int corner = 0; corner < 8; ++corner) {
	    for (const int step : CORNER_STEPS) {
		if (!(corner & step))
		    draw(vhead, {corners[corner], corners[corner + step]});
	    }
	}
    });
}

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
