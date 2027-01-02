/*                   V D B _ P R I V A T E . H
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
/** @file primitives/vdb/vdb_private.h
 *
 * What the OpenVDB-based sources of the VDB primitive share: reading grids
 * (vdb_openvdb.cpp) and finding the solid within them (vdb_solid.cpp).
 * OpenVDB types are confined to these sources so neither the public C ABI nor
 * ordinary LIBRT consumers inherit its C++ ABI.
 */

#ifndef LIBRT_VDB_PRIVATE_H
#define LIBRT_VDB_PRIVATE_H

#include "common.h"

#include <array>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <openvdb/openvdb.h>
#include <openvdb/tools/Interpolation.h>

#include "bu/vls.h"
#include "vmath.h"
#include "rt/db_instance.h"
#include "rt/field.h"
#include "rt/primitives/vdb.h"


/** A failure to report to whoever asked for the grid. */
class VdbError : public std::runtime_error
{
public:
    VdbError(enum rt_field_status error_status, const std::string &message) :
	std::runtime_error(message), status(error_status)
    {
    }

    enum rt_field_status status;
};


void vdb_append_message(struct bu_vls *messages, const std::string &message);


/** Run action for a C caller, turning what it throws into a status and a message. */
template <typename Action>
enum rt_field_status
vdb_guard(struct bu_vls *messages, Action action)
{
    try {
	action();
	return RT_FIELD_STATUS_OK;
    } catch (const VdbError &error) {
	vdb_append_message(messages, error.what());
	return error.status;
    } catch (const std::bad_alloc &) {
	vdb_append_message(messages, "not enough memory for the VDB grid");
    } catch (const std::exception &error) {
	vdb_append_message(messages, error.what());
    } catch (...) {
	vdb_append_message(messages, "unknown failure while reading a VDB grid");
    }
    return RT_FIELD_STATUS_BACKEND;
}


/**
 * Shares one copy of something expensive.  By default that is for as long as
 * anyone uses it, while a cache of std::shared_ptr keeps it for good.
 */
template <typename Key, typename Value, template <typename> class Holder = std::weak_ptr>
class VdbCache
{
public:
    /** Return the value for key, calling make only if there is none yet. */
    template <typename Make>
    std::shared_ptr<const Value> get(const Key &key, Make make)
    {
	const std::shared_ptr<Slot> slot = find(key);
	/* Whoever wants the same value waits here; other keys go ahead */
	std::lock_guard<std::mutex> guard(slot->mutex);
	std::shared_ptr<const Value> value = held(slot->value);
	if (!value) {
	    value = make();
	    slot->value = value;
	}
	return value;
    }

private:
    struct Slot {
	std::mutex mutex;
	Holder<const Value> value;
    };

    /* Takes either holder, as a std::shared_ptr turns into a std::weak_ptr */
    static std::shared_ptr<const Value> held(const std::weak_ptr<const Value> &value)
    {
	return value.lock();
    }

    static bool abandoned(const std::shared_ptr<Slot> &slot)
    {
	if (slot.use_count() > 1)
	    return false;
	std::lock_guard<std::mutex> guard(slot->mutex);
	return !held(slot->value);
    }

    std::shared_ptr<Slot> find(const Key &key)
    {
	std::lock_guard<std::mutex> guard(mutex);
	for (auto entry = slots.begin(); entry != slots.end();) {
	    if (abandoned(entry->second))
		entry = slots.erase(entry);
	    else
		++entry;
	}
	std::shared_ptr<Slot> &slot = slots[key];
	if (!slot)
	    slot = std::make_shared<Slot>();
	return slot;
    }

    std::mutex mutex;
    std::map<Key, std::shared_ptr<Slot>> slots;
};


class VdbCells;
class VdbFile;

/** One grid of a file, shared by everything that uses it. */
class VdbGrid
{
public:
    /** Lowest and highest value inside a solid, at the precision of a grid. */
    using Limits = std::pair<float, float>;

    /** Throws when the grid is not usable. */
    VdbGrid(const std::shared_ptr<const VdbFile> &source,
	    const std::string &grid_name,
	    const openvdb::FloatGrid::ConstPtr &grid);

    /**
     * Whether a voxel says anything; space where none does is empty.  The
     * inside of a level set is not active, but its value is not that of the
     * space outside.
     */
    bool stored(float value, bool active) const
    {
	return active || !EQUAL(value, values->background());
    }

    std::string name;
    openvdb::FloatGrid::ConstPtr values;
    float lowest;			/**< smallest value, stored or background */
    float highest;			/**< largest value, stored or background */

    /** What the limits of each solid cut from this grid make of its cells. */
    mutable VdbCache<Limits, VdbCells> solids;

private:
    /** Knows which of its grids are in use, and so has to last as long as they do. */
    std::shared_ptr<const VdbFile> file;
};


/** A grid at its place in the model. */
class VdbPlacement
{
public:
    VdbPlacement(const std::shared_ptr<const VdbGrid> &grid, const mat_t grid2model);

    openvdb::Vec3d point_to_index(const point_t point) const;
    openvdb::Vec3d vector_to_index(const vect_t vector) const;

    /** Bring a gradient or face normal, both given along the grid's axes, to the model. */
    void normal_to_model(vect_t normal, const openvdb::Vec3d &index_normal) const;

    std::shared_ptr<const VdbGrid> grid;
    mat_t index2model;
    mat_t model2index;
};


/**
 * A cell is the cube between eight neighboring voxels, named after the one
 * with the lowest coordinates.  Linear interpolation gives the values within.
 */
class VdbCell
{
public:
    template <typename Accessor>
    VdbCell(const Accessor &values, const openvdb::Coord &cell)
    {
	openvdb::tools::BoxSampler::getValues(corners, values, cell);
    }

    /** Value at a place given from 0 to 1 along each axis of the cell. */
    double value(const openvdb::Vec3d &place) const
    {
	double along_x[2];
	for (int x = 0; x < 2; ++x) {
	    along_x[x] = mix(
		    mix(corners[x][0][0], corners[x][0][1], place[2]),
		    mix(corners[x][1][0], corners[x][1][1], place[2]), place[1]);
	}
	return mix(along_x[0], along_x[1], place[0]);
    }

    /** Change of the value along each axis, per voxel. */
    openvdb::Vec3d gradient(const openvdb::Vec3d &place) const
    {
	openvdb::Vec3d change;
	for (int axis = 0; axis < 3; ++axis) {
	    openvdb::Vec3d from = place;
	    openvdb::Vec3d to = place;
	    from[axis] = 0.0;
	    to[axis] = 1.0;
	    change[axis] = value(to) - value(from);
	}
	return change;
    }

private:
    static double mix(double a, double b, double weight)
    {
	return a + (b - a) * weight;
    }

    float corners[2][2][2];
};


/** Stretch of a ray inside a solid. */
struct VdbSpan {
    double t0;
    double t1;
    vect_t normal0;			/**< outward at t0, of unit length */
    vect_t normal1;			/**< outward at t1, of unit length */
};


/**
 * What to draw of a solid: lines around it where planes cut through, and the
 * box that it fits in.  These are in the space of the grid, which grid2model
 * then places.  They are small enough to keep, and spare reading the grid again.
 */
struct VdbOutline {
    using Line = std::vector<openvdb::Vec3d>;

    std::vector<Line> lines;		/**< closed, so each ends where it starts */
    std::array<openvdb::Vec3d, 8> corners;	/**< far along x, y, z if bit 0, 1, 2 of the index is set */
};


/** The part of a placed grid that an object occupies. */
class VdbSolid
{
public:
    /** Throws when the limits leave nothing. */
    VdbSolid(const std::shared_ptr<const VdbGrid> &grid,
	    const struct rt_vdb_internal *vdb);

    void bounds(point_t minimum, point_t maximum) const;

    VdbOutline outline() const;

    /**
     * All stretches of a line inside the solid, in the order that it gets
     * there.  One that reaches beyond t_min or t_max may be cut off there or
     * farther on.
     */
    std::vector<VdbSpan> spans(const point_t origin, const vect_t direction,
	    double t_min, double t_max) const;

    VdbPlacement placement;

private:
    std::shared_ptr<const VdbCells> cells;
};


/** Read the grid that an object refers to. */
std::shared_ptr<const VdbGrid> vdb_grid(const struct rt_vdb_internal *vdb,
	const struct db_i *dbip);

/** Return the outline of an object, reading its grid only the first time. */
std::shared_ptr<const VdbOutline> vdb_outline(const struct rt_vdb_internal *vdb);


#endif /* LIBRT_VDB_PRIVATE_H */

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
