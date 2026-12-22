/*                    V D B _ O P E N V D B . C P P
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
/** @file primitives/vdb/vdb_openvdb.cpp
 *
 * OpenVDB implementation of the renderer-neutral LIBRT field API.
 * OpenVDB types are confined to this translation unit so neither the
 * public C ABI nor ordinary LIBRT consumers inherit its C++ ABI.
 */
/** @} */

#include "common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>

#include <openvdb/io/File.h>
#include <openvdb/io/Stream.h>
#include <openvdb/math/Ray.h>
#include <openvdb/openvdb.h>
#include <openvdb/tools/Interpolation.h>
#include <openvdb/tools/Morphology.h>
#include <openvdb/tools/RayIntersector.h>

#include "bu/defines.h"
#include "bu/malloc.h"
#include "bu/path.h"
#include "bu/str.h"
#include "bu/vls.h"
#include "bn/mat.h"
#include "rt/db_instance.h"
#include "rt/field.h"
#include "rt/primitives/vdb.h"
#include "../../field_private.h"


namespace {

using TraversalGrid = openvdb::BoolGrid;
using Intersector = openvdb::tools::VolumeRayIntersector<TraversalGrid>;
using Ray = openvdb::math::Ray<double>;

constexpr size_t DENSITY_CHANNEL = 0;
constexpr int LINEAR_DILATION = 1;
constexpr size_t SHA256_BLOCK_BYTES = 64;
constexpr size_t SHA256_DIGEST_BYTES = RT_VDB_SHA256_LEN;
constexpr size_t HASH_READ_BYTES = 64 * 1024;


class FieldError : public std::runtime_error
{
public:
    FieldError(enum rt_field_status error_status, const std::string &message) :
	std::runtime_error(message), status(error_status)
    {
    }

    enum rt_field_status status;
};


/* A private streaming SHA-256 implementation keeps manifest verification
 * independent of optional cryptography libraries. */
class Sha256
{
public:
    Sha256()
    {
	state = {{
	    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
	    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
	}};
    }

    void update(const unsigned char *data, size_t size)
    {
	if (size > std::numeric_limits<uint64_t>::max() - byte_count)
	    throw FieldError(RT_FIELD_STATUS_BACKEND, "VDB source is too large to hash");
	byte_count += size;

	while (size) {
	    const size_t count = std::min(size, SHA256_BLOCK_BYTES - buffer_size);
	    std::memcpy(buffer.data() + buffer_size, data, count);
	    buffer_size += count;
	    data += count;
	    size -= count;
	    if (buffer_size == SHA256_BLOCK_BYTES) {
		compress(buffer.data());
		buffer_size = 0;
	    }
	}
    }

    std::array<unsigned char, SHA256_DIGEST_BYTES> finish()
    {
	const uint64_t bit_count = byte_count * 8u;
	buffer[buffer_size++] = 0x80u;
	if (buffer_size > SHA256_BLOCK_BYTES - sizeof(uint64_t)) {
	    std::fill(buffer.begin() + buffer_size, buffer.end(), 0u);
	    compress(buffer.data());
	    buffer_size = 0;
	}
	std::fill(buffer.begin() + buffer_size,
		buffer.end() - sizeof(uint64_t), 0u);
	for (size_t i = 0; i < sizeof(uint64_t); ++i)
	    buffer[SHA256_BLOCK_BYTES - 1 - i] = static_cast<unsigned char>(bit_count >> (8u * i));
	compress(buffer.data());

	std::array<unsigned char, SHA256_DIGEST_BYTES> digest = {};
	for (size_t i = 0; i < state.size(); ++i) {
	    digest[4 * i] = static_cast<unsigned char>(state[i] >> 24u);
	    digest[4 * i + 1] = static_cast<unsigned char>(state[i] >> 16u);
	    digest[4 * i + 2] = static_cast<unsigned char>(state[i] >> 8u);
	    digest[4 * i + 3] = static_cast<unsigned char>(state[i]);
	}
	return digest;
    }

private:
    static uint32_t rotate_right(uint32_t value, unsigned int count)
    {
	return (value >> count) | (value << (32u - count));
    }

    void compress(const unsigned char *block)
    {
	static const uint32_t CONSTANTS[64] = {
	    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
	    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
	    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
	    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
	    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
	    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
	    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
	    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
	    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
	    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
	    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
	    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
	    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
	    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
	    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
	    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
	};
	uint32_t words[64];
	for (size_t i = 0; i < 16; ++i) {
	    words[i] = static_cast<uint32_t>(block[4 * i]) << 24u;
	    words[i] |= static_cast<uint32_t>(block[4 * i + 1]) << 16u;
	    words[i] |= static_cast<uint32_t>(block[4 * i + 2]) << 8u;
	    words[i] |= static_cast<uint32_t>(block[4 * i + 3]);
	}
	for (size_t i = 16; i < 64; ++i) {
	    const uint32_t s0 = rotate_right(words[i - 15], 7) ^
		rotate_right(words[i - 15], 18) ^ (words[i - 15] >> 3u);
	    const uint32_t s1 = rotate_right(words[i - 2], 17) ^
		rotate_right(words[i - 2], 19) ^ (words[i - 2] >> 10u);
	    words[i] = words[i - 16] + s0 + words[i - 7] + s1;
	}

	uint32_t a = state[0];
	uint32_t b = state[1];
	uint32_t c = state[2];
	uint32_t d = state[3];
	uint32_t e = state[4];
	uint32_t f = state[5];
	uint32_t g = state[6];
	uint32_t h = state[7];
	for (size_t i = 0; i < 64; ++i) {
	    const uint32_t sum1 = rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25);
	    const uint32_t choice = (e & f) ^ (~e & g);
	    const uint32_t temporary1 = h + sum1 + choice + CONSTANTS[i] + words[i];
	    const uint32_t sum0 = rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22);
	    const uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
	    const uint32_t temporary2 = sum0 + majority;
	    h = g;
	    g = f;
	    f = e;
	    e = d + temporary1;
	    d = c;
	    c = b;
	    b = a;
	    a = temporary1 + temporary2;
	}
	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;
	state[4] += e;
	state[5] += f;
	state[6] += g;
	state[7] += h;
    }

    std::array<uint32_t, 8> state = {};
    std::array<unsigned char, SHA256_BLOCK_BYTES> buffer = {};
    uint64_t byte_count = 0;
    size_t buffer_size = 0;
};


struct OpenVdbField {
    openvdb::FloatGrid::ConstPtr grid;
    TraversalGrid::Ptr traversal_grid;
    std::unique_ptr<Intersector> master_intersector;
    openvdb::Vec3d support_min;
    openvdb::Vec3d support_max;
    mat_t vdb_to_model;
    mat_t model_to_vdb;
    rt_vdb_mode mode = RT_VDB_MODE_MEDIUM;
    rt_vdb_interpolation interpolation = RT_VDB_INTERP_LINEAR;
    fastf_t majorant = RT_FIELD_MAJORANT_UNAVAILABLE;
    double traversal_offset = 0.0;
};


struct OpenVdbCursor {
    explicit OpenVdbCursor(const OpenVdbField &field) :
	intersector(*field.master_intersector),
	accessor(field.grid->getConstAccessor())
    {
    }

    Intersector intersector;
    openvdb::FloatGrid::ConstAccessor accessor;
    double ray_offset = 0.0;
    double nominal_step = 0.0;
    bool ray_has_spans = false;
};


void
append_message(struct bu_vls *messages, const std::string &message)
{
    if (!messages)
	return;
    if (bu_vls_strlen(messages))
	bu_vls_strcat(messages, "; ");
    bu_vls_strcat(messages, message.c_str());
}


void
initialize_openvdb()
{
    static std::once_flag flag;
    std::call_once(flag, []() { openvdb::initialize(); });
}


bool
path_is_absolute(const char *path)
{
    if (!path || !path[0])
	return false;
    if (path[0] == '/' || path[0] == '\\')
	return true;
    return path[0] && path[1] == ':' &&
	(path[2] == '/' || path[2] == '\\');
}


std::string
resolve_source(const struct rt_vdb_internal *vdb, const struct db_i *dbip)
{
    const char *source = bu_vls_cstr(&vdb->source);
    if (!source[0])
	throw FieldError(RT_FIELD_STATUS_INVALID, "VDB source reference is empty");
    if (path_is_absolute(source))
	return source;
    if (!dbip || !dbip->dbi_filename || !dbip->dbi_filename[0])
	throw FieldError(RT_FIELD_STATUS_INVALID,
		"relative VDB source requires a database filename");

    char *directory = bu_path_dirname(dbip->dbi_filename);
    std::string resolved(directory);
    bu_free(directory, "VDB source directory");
    if (!resolved.empty() && resolved.back() != '/' && resolved.back() != '\\')
	resolved.push_back(BU_DIR_SEPARATOR);
    resolved.append(source);
    return resolved;
}


std::array<unsigned char, SHA256_DIGEST_BYTES>
hash_stream(std::ifstream &input)
{
    Sha256 hash;
    std::array<unsigned char, HASH_READ_BYTES> buffer = {};
    while (input) {
	input.read(reinterpret_cast<char *>(buffer.data()), buffer.size());
	const std::streamsize count = input.gcount();
	if (count > 0)
	    hash.update(buffer.data(), static_cast<size_t>(count));
    }
    if (!input.eof())
	throw FieldError(RT_FIELD_STATUS_BACKEND, "failed while reading VDB source digest");
    return hash.finish();
}


bool
digest_matches(const std::array<unsigned char, SHA256_DIGEST_BYTES> &actual,
	const unsigned char *expected)
{
    unsigned int difference = 0;
    for (size_t i = 0; i < actual.size(); ++i)
	difference |= static_cast<unsigned int>(actual[i] ^ expected[i]);
    return difference == 0;
}


openvdb::FloatGrid::Ptr
select_float_grid(const openvdb::GridPtrVec &grids, const char *requested_name)
{
    openvdb::GridBase::Ptr selected;
    if (requested_name && requested_name[0]) {
	for (const openvdb::GridBase::Ptr &candidate : grids) {
	    if (candidate && candidate->getName() == requested_name) {
		selected = candidate;
		break;
	    }
	}
	if (!selected)
	    throw FieldError(RT_FIELD_STATUS_BACKEND, "requested VDB grid was not found");
    } else {
	for (const openvdb::GridBase::Ptr &candidate : grids) {
	    if (!candidate || !candidate->isType<openvdb::FloatGrid>())
		continue;
	    if (selected)
		throw FieldError(RT_FIELD_STATUS_INVALID,
			"multiple FloatGrids require an explicit grid name");
	    selected = candidate;
	}
    }

    if (!selected)
	throw FieldError(RT_FIELD_STATUS_UNSUPPORTED, "VDB source contains no FloatGrid");
    openvdb::FloatGrid::Ptr grid = openvdb::gridPtrCast<openvdb::FloatGrid>(selected);
    if (!grid)
	throw FieldError(RT_FIELD_STATUS_UNSUPPORTED, "selected VDB grid is not a FloatGrid");
    return grid;
}


openvdb::FloatGrid::Ptr
load_float_grid_from_stream(std::ifstream &input, const char *requested_name)
{
    input.clear();
    input.seekg(0, std::ios::beg);
    if (!input)
	throw FieldError(RT_FIELD_STATUS_BACKEND, "could not rewind VDB source after hashing");

    // OpenVDB 14 removed delayed loading; older versions need the explicit opt-out.
#if OPENVDB_LIBRARY_MAJOR_VERSION_NUMBER >= 14
    openvdb::io::Stream archive(input);
#else
    openvdb::io::Stream archive(input, false);
#endif
    openvdb::GridPtrVecPtr grids = archive.getGrids();
    if (!grids)
	throw FieldError(RT_FIELD_STATUS_BACKEND, "VDB source contains no grids");
    return select_float_grid(*grids, requested_name);
}


openvdb::FloatGrid::Ptr
load_float_grid_from_file(const std::string &filename, const char *requested_name)
{
    openvdb::io::File file(filename);
#if OPENVDB_LIBRARY_MAJOR_VERSION_NUMBER >= 14
    file.open();
#else
    file.open(false);
#endif

    openvdb::GridBase::Ptr selected;
    if (requested_name && requested_name[0]) {
	selected = file.readGrid(requested_name);
    } else {
	bool found_float_grid = false;
	std::string only_float_grid;
	for (auto name = file.beginName(); name != file.endName(); ++name) {
	    const std::string candidate = name.gridName();
	    openvdb::GridBase::Ptr metadata = file.readGridMetadata(candidate);
	    if (!metadata || !metadata->isType<openvdb::FloatGrid>())
		continue;
	    if (found_float_grid)
		throw FieldError(RT_FIELD_STATUS_INVALID,
			"multiple FloatGrids require an explicit grid name");
	    found_float_grid = true;
	    only_float_grid = candidate;
	}
	if (found_float_grid)
	    selected = file.readGrid(only_float_grid);
    }
    file.close();

    if (!selected)
	throw FieldError(RT_FIELD_STATUS_UNSUPPORTED, "VDB source contains no FloatGrid");
    openvdb::FloatGrid::Ptr grid = openvdb::gridPtrCast<openvdb::FloatGrid>(selected);
    if (!grid)
	throw FieldError(RT_FIELD_STATUS_UNSUPPORTED, "selected VDB grid is not a FloatGrid");
    return grid;
}


openvdb::FloatGrid::Ptr
load_float_grid(const std::string &filename, const struct rt_vdb_internal *vdb)
{
    const char *requested_name = bu_vls_cstr(&vdb->grid);
    if (!vdb->digest_present)
	return load_float_grid_from_file(filename, requested_name);

    std::ifstream input(filename, std::ios::binary);
    if (!input)
	throw FieldError(RT_FIELD_STATUS_BACKEND, "could not open VDB source");
    const std::array<unsigned char, SHA256_DIGEST_BYTES> actual = hash_stream(input);
    if (!digest_matches(actual, vdb->digest))
	throw FieldError(RT_FIELD_STATUS_BACKEND, "VDB source SHA-256 does not match manifest");
    return load_float_grid_from_stream(input, requested_name);
}


TraversalGrid::Ptr
make_traversal_grid(const openvdb::FloatGrid &grid,
	rt_vdb_interpolation interpolation)
{
    TraversalGrid::Ptr traversal = TraversalGrid::create(false);
    traversal->tree().topologyUnion(grid.tree(), true);
    if (interpolation == RT_VDB_INTERP_LINEAR) {
	/* A trilinear sample uses all eight cell corners.  Vertex-neighbor
	 * dilation therefore covers the full interpolation footprint. */
	openvdb::tools::dilateActiveValues(
		traversal->tree(), LINEAR_DILATION,
		openvdb::tools::NN_FACE_EDGE_VERTEX,
		openvdb::tools::PRESERVE_TILES);
    }
    traversal->setTransform(openvdb::math::Transform::createLinearTransform(1.0));
    return traversal;
}


fastf_t
validate_values(const openvdb::FloatGrid &grid, rt_vdb_mode mode)
{
    if (!std::isfinite(grid.background()))
	throw FieldError(RT_FIELD_STATUS_BACKEND, "selected FloatGrid has a non-finite background");
    if (mode == RT_VDB_MODE_MEDIUM && grid.background() != 0.0f)
	throw FieldError(RT_FIELD_STATUS_BACKEND,
		"bounded medium traversal requires a zero grid background");

    double majorant = 0.0;
    for (auto value = grid.tree().cbeginValueOn(); value; ++value) {
	if (!std::isfinite(*value))
	    throw FieldError(RT_FIELD_STATUS_BACKEND,
		    "selected FloatGrid has a non-finite active value");
	if (mode == RT_VDB_MODE_MEDIUM && *value < 0.0f)
	    throw FieldError(RT_FIELD_STATUS_BACKEND,
		    "density grids cannot contain negative active values");
	majorant = std::max(majorant, static_cast<double>(*value));
    }
    for (auto value = grid.tree().cbeginValueOff(); value; ++value) {
	if (!std::isfinite(*value))
	    throw FieldError(RT_FIELD_STATUS_BACKEND,
		    "selected FloatGrid has a non-finite inactive value");
	if (mode == RT_VDB_MODE_MEDIUM && *value != 0.0f)
	    throw FieldError(RT_FIELD_STATUS_BACKEND,
		    "bounded medium traversal requires every inactive value to be zero");
    }

    return mode == RT_VDB_MODE_MEDIUM ? static_cast<fastf_t>(majorant) :
	RT_FIELD_MAJORANT_UNAVAILABLE;
}


void
support_bounds(const openvdb::CoordBBox &active,
	rt_vdb_interpolation interpolation,
	openvdb::Vec3d &minimum, openvdb::Vec3d &maximum)
{
    minimum = active.min().asVec3d();
    maximum = active.max().asVec3d();
    if (interpolation == RT_VDB_INTERP_NEAREST) {
	minimum -= openvdb::Vec3d(0.5);
	maximum += openvdb::Vec3d(0.5);
    } else {
	minimum -= openvdb::Vec3d(1.0);
	maximum += openvdb::Vec3d(1.0);
    }
}


openvdb::Vec3d
to_vec3(const fastf_t value[3])
{
    return openvdb::Vec3d(value[0], value[1], value[2]);
}


bool
finite_vec3(const fastf_t value[3])
{
    return std::isfinite(value[0]) && std::isfinite(value[1]) &&
	std::isfinite(value[2]);
}


openvdb::Vec3d
transform_point(const mat_t matrix, const openvdb::Vec3d &point)
{
    point_t input = {point[0], point[1], point[2]};
    point_t output;
    MAT4X3PNT(output, matrix, input);
    return openvdb::Vec3d(output[0], output[1], output[2]);
}


openvdb::Vec3d
transform_vector(const mat_t matrix, const openvdb::Vec3d &vector)
{
    vect_t input = {vector[0], vector[1], vector[2]};
    vect_t output;
    MAT4X3VEC(output, matrix, input);
    return openvdb::Vec3d(output[0], output[1], output[2]);
}


void
model_bounds(const OpenVdbField &field, point_t minimum, point_t maximum)
{
    VSETALL(minimum, std::numeric_limits<fastf_t>::infinity());
    VSETALL(maximum, -std::numeric_limits<fastf_t>::infinity());
    for (size_t mask = 0; mask < 8; ++mask) {
	const openvdb::Vec3d index(
		(mask & 1u) ? field.support_max[0] : field.support_min[0],
		(mask & 2u) ? field.support_max[1] : field.support_min[1],
		(mask & 4u) ? field.support_max[2] : field.support_min[2]);
	const openvdb::Vec3d vdb_world = field.grid->indexToWorld(index);
	const openvdb::Vec3d model = transform_point(field.vdb_to_model, vdb_world);
	if (!std::isfinite(model[0]) || !std::isfinite(model[1]) ||
		!std::isfinite(model[2]))
	    throw FieldError(RT_FIELD_STATUS_BACKEND,
		    "VDB transform produced non-finite model bounds");
	for (size_t axis = 0; axis < 3; ++axis) {
	    minimum[axis] = std::min(minimum[axis], static_cast<fastf_t>(model[axis]));
	    maximum[axis] = std::max(maximum[axis], static_cast<fastf_t>(model[axis]));
	}
    }
}


bool
clip_axis(double origin, double direction, double minimum, double maximum,
	double &t0, double &t1)
{
    if (direction == 0.0)
	return origin >= minimum && origin <= maximum;

    double near_time = (minimum - origin) / direction;
    double far_time = (maximum - origin) / direction;
    if (near_time > far_time)
	std::swap(near_time, far_time);
    t0 = std::max(t0, near_time);
    t1 = std::min(t1, far_time);
    return t0 < t1;
}


bool
clip_ray(const openvdb::Vec3d &origin, const openvdb::Vec3d &direction,
	const openvdb::Vec3d &minimum, const openvdb::Vec3d &maximum,
	double &t0, double &t1)
{
    for (size_t axis = 0; axis < 3; ++axis) {
	if (!clip_axis(origin[axis], direction[axis], minimum[axis],
		maximum[axis], t0, t1))
	    return false;
    }
    return t0 < t1;
}


enum rt_field_status
cursor_open(const void *field_data, void **cursor_data)
{
    if (!field_data || !cursor_data)
	return RT_FIELD_STATUS_INVALID;
    *cursor_data = nullptr;

    try {
	*cursor_data = new OpenVdbCursor(
		*static_cast<const OpenVdbField *>(field_data));
	return RT_FIELD_STATUS_OK;
    } catch (...) {
	return RT_FIELD_STATUS_BACKEND;
    }
}


void
cursor_close(const void *, void *cursor_data)
{
    delete static_cast<OpenVdbCursor *>(cursor_data);
}


enum rt_field_status
set_ray(const void *field_data, void *cursor_data, size_t channel_index,
	const struct xray *ray)
{
    if (!field_data || !cursor_data || !ray || channel_index != DENSITY_CHANNEL)
	return RT_FIELD_STATUS_INVALID;
    if (!finite_vec3(ray->r_pt) || !finite_vec3(ray->r_dir) ||
	std::isnan(ray->r_min) || std::isnan(ray->r_max) ||
	ray->r_min > ray->r_max)
	return RT_FIELD_STATUS_INVALID;

    const OpenVdbField &field = *static_cast<const OpenVdbField *>(field_data);
    OpenVdbCursor &cursor = *static_cast<OpenVdbCursor *>(cursor_data);
    cursor.ray_has_spans = false;
    cursor.ray_offset = 0.0;
    cursor.nominal_step = 0.0;
    const openvdb::Vec3d model_origin = to_vec3(ray->r_pt);
    const openvdb::Vec3d model_direction = to_vec3(ray->r_dir);
    if (!(model_direction.lengthSqr() > 0.0))
	return RT_FIELD_STATUS_INVALID;
    /* Active topology is complete support only for bounded media.  Level-set
     * and isovalue grids may have meaningful inactive tiles, so sampling is
     * supported for them but sparse ray traversal is not yet advertised. */
    if (field.mode != RT_VDB_MODE_MEDIUM)
	return RT_FIELD_STATUS_UNSUPPORTED;
    if (ray->r_min == ray->r_max)
	return RT_FIELD_STATUS_OK;

    try {
	const openvdb::Vec3d vdb_origin =
	    transform_point(field.model_to_vdb, model_origin);
	const openvdb::Vec3d vdb_direction =
	    transform_vector(field.model_to_vdb, model_direction);
	const openvdb::math::MapBase::ConstPtr map =
	    field.grid->transform().baseMap();
	const openvdb::Vec3d index_origin = map->applyInverseMap(vdb_origin);
	const openvdb::Vec3d index_direction =
	    map->applyInverseJacobian(vdb_direction);

	double clipped_min = ray->r_min;
	double clipped_max = ray->r_max;
	cursor.ray_has_spans = clip_ray(index_origin, index_direction,
		field.support_min, field.support_max,
		clipped_min, clipped_max);
	cursor.ray_offset = clipped_min;

	const double max_component = std::max({
		std::abs(index_direction[0]), std::abs(index_direction[1]),
		std::abs(index_direction[2])});
	if (!(max_component > 0.0) || !std::isfinite(max_component))
	    return RT_FIELD_STATUS_INVALID;
	cursor.nominal_step = model_direction.length() / max_component;
	if (!(cursor.nominal_step > 0.0) || !std::isfinite(cursor.nominal_step))
	    return RT_FIELD_STATUS_INVALID;

	if (!cursor.ray_has_spans)
	    return RT_FIELD_STATUS_OK;
	openvdb::Vec3d clipped_origin =
	    index_origin + index_direction * clipped_min;
	clipped_origin += openvdb::Vec3d(field.traversal_offset);
	const Ray index_ray(clipped_origin, index_direction, 0.0,
		clipped_max - clipped_min);
	cursor.ray_has_spans = cursor.intersector.setIndexRay(index_ray);
	return RT_FIELD_STATUS_OK;
    } catch (...) {
	cursor.ray_has_spans = false;
	return RT_FIELD_STATUS_BACKEND;
    }
}


enum rt_field_status
next_span(const void *field_data, void *cursor_data,
	struct rt_field_span *span)
{
    if (!field_data || !cursor_data || !span)
	return RT_FIELD_STATUS_INVALID;

    const OpenVdbField &field = *static_cast<const OpenVdbField *>(field_data);
    OpenVdbCursor &cursor = *static_cast<OpenVdbCursor *>(cursor_data);
    if (!cursor.ray_has_spans)
	return RT_FIELD_STATUS_END;

    try {
	double t0 = 0.0;
	double t1 = 0.0;
	if (!cursor.intersector.march(t0, t1)) {
	    cursor.ray_has_spans = false;
	    return RT_FIELD_STATUS_END;
	}
	span->t0 = cursor.ray_offset + t0;
	span->t1 = cursor.ray_offset + t1;
	span->nominal_step = cursor.nominal_step;
	span->majorant = field.majorant;
	return RT_FIELD_STATUS_OK;
    } catch (...) {
	cursor.ray_has_spans = false;
	return RT_FIELD_STATUS_BACKEND;
    }
}


enum rt_field_status
sample_scalar(const void *field_data, void *cursor_data,
	size_t channel_index, const point_t point, fastf_t *value)
{
    if (!field_data || !cursor_data || !point || !value ||
	channel_index != DENSITY_CHANNEL)
	return RT_FIELD_STATUS_INVALID;
    *value = 0.0;
    if (!finite_vec3(point))
	return RT_FIELD_STATUS_INVALID;

    const OpenVdbField &field = *static_cast<const OpenVdbField *>(field_data);
    OpenVdbCursor &cursor = *static_cast<OpenVdbCursor *>(cursor_data);
    try {
	const openvdb::Vec3d vdb_world =
	    transform_point(field.model_to_vdb, to_vec3(point));
	const openvdb::Vec3d index = field.grid->worldToIndex(vdb_world);
	double sampled_value = 0.0;
	if (field.interpolation == RT_VDB_INTERP_NEAREST)
	    sampled_value = openvdb::tools::PointSampler::sample(cursor.accessor, index);
	else
	    sampled_value = openvdb::tools::BoxSampler::sample(cursor.accessor, index);
	if (!std::isfinite(sampled_value))
	    return RT_FIELD_STATUS_BACKEND;
	*value = static_cast<fastf_t>(sampled_value);
	return RT_FIELD_STATUS_OK;
    } catch (...) {
	return RT_FIELD_STATUS_BACKEND;
    }
}


enum rt_field_status
sample_vec3(const void *, void *, size_t, const point_t, vect_t)
{
    return RT_FIELD_STATUS_UNSUPPORTED;
}


enum rt_field_status
gradient_scalar(const void *field_data, void *cursor_data,
	size_t channel_index, const point_t point, vect_t gradient)
{
    if (!field_data || !cursor_data || !point || !gradient ||
	channel_index != DENSITY_CHANNEL)
	return RT_FIELD_STATUS_INVALID;
    VSETALL(gradient, 0.0);
    if (!finite_vec3(point))
	return RT_FIELD_STATUS_INVALID;

    const OpenVdbField &field = *static_cast<const OpenVdbField *>(field_data);
    if (field.interpolation == RT_VDB_INTERP_NEAREST)
	return RT_FIELD_STATUS_UNSUPPORTED;
    OpenVdbCursor &cursor = *static_cast<OpenVdbCursor *>(cursor_data);
    try {
	const openvdb::Vec3d vdb_world =
	    transform_point(field.model_to_vdb, to_vec3(point));
	const openvdb::Vec3d index = field.grid->worldToIndex(vdb_world);
	const openvdb::Coord base = openvdb::Coord::floor(index);
	const openvdb::Vec3d weight = index - base.asVec3d();
	float values[2][2][2];
	openvdb::tools::BoxSampler::getValues(values, cursor.accessor, base);

	const double one_x = 1.0 - weight[0];
	const double one_y = 1.0 - weight[1];
	const double one_z = 1.0 - weight[2];
	openvdb::Vec3d index_gradient(0.0);
	for (size_t y = 0; y < 2; ++y) {
	    const double wy = y ? weight[1] : one_y;
	    for (size_t z = 0; z < 2; ++z) {
		const double wz = z ? weight[2] : one_z;
		index_gradient[0] +=
		    (values[1][y][z] - values[0][y][z]) * wy * wz;
	    }
	}
	for (size_t x = 0; x < 2; ++x) {
	    const double wx = x ? weight[0] : one_x;
	    for (size_t z = 0; z < 2; ++z) {
		const double wz = z ? weight[2] : one_z;
		index_gradient[1] +=
		    (values[x][1][z] - values[x][0][z]) * wx * wz;
	    }
	}
	for (size_t x = 0; x < 2; ++x) {
	    const double wx = x ? weight[0] : one_x;
	    for (size_t y = 0; y < 2; ++y) {
		const double wy = y ? weight[1] : one_y;
		index_gradient[2] +=
		    (values[x][y][1] - values[x][y][0]) * wx * wy;
	    }
	}

	const openvdb::Vec3d vdb_gradient =
	    field.grid->transform().baseMap()->applyIJT(index_gradient, index);
	vect_t vdb_gradient_array = {
	    vdb_gradient[0], vdb_gradient[1], vdb_gradient[2]
	};
	VEC3X4MAT(gradient, vdb_gradient_array, field.model_to_vdb);
	if (!finite_vec3(gradient)) {
	    VSETALL(gradient, 0.0);
	    return RT_FIELD_STATUS_BACKEND;
	}
	return RT_FIELD_STATUS_OK;
    } catch (...) {
	VSETALL(gradient, 0.0);
	return RT_FIELD_STATUS_BACKEND;
    }
}


enum rt_field_status
scalar_majorant(const void *field_data, size_t channel_index,
	fastf_t *majorant)
{
    if (!field_data || !majorant || channel_index != DENSITY_CHANNEL)
	return RT_FIELD_STATUS_INVALID;
    const OpenVdbField &field = *static_cast<const OpenVdbField *>(field_data);
    if (field.majorant < 0.0)
	return RT_FIELD_STATUS_UNSUPPORTED;
    *majorant = field.majorant;
    return RT_FIELD_STATUS_OK;
}


void
destroy(void *field_data)
{
    delete static_cast<OpenVdbField *>(field_data);
}


const struct rt_field_ops &
openvdb_ops()
{
    static const struct rt_field_ops operations = {
	cursor_open,
	cursor_close,
	set_ray,
	next_span,
	sample_scalar,
	sample_vec3,
	gradient_scalar,
	scalar_majorant,
	destroy
    };
    return operations;
}


enum rt_field_semantic
field_semantic(rt_vdb_mode mode)
{
    switch (mode) {
	case RT_VDB_MODE_MEDIUM:
	    return RT_FIELD_SEMANTIC_DENSITY;
	case RT_VDB_MODE_LEVEL_SET:
	    return RT_FIELD_SEMANTIC_SIGNED_DISTANCE;
	case RT_VDB_MODE_ISOVALUE:
	    return RT_FIELD_SEMANTIC_UNSPECIFIED;
    }
    return RT_FIELD_SEMANTIC_UNSPECIFIED;
}

} /* namespace */


extern "C" enum rt_field_status
rt_vdb_field_open(struct rt_field **field, const struct rt_vdb_internal *vdb,
	const struct db_i *dbip, struct bu_vls *messages)
{
    if (!field)
	return RT_FIELD_STATUS_INVALID;
    *field = nullptr;
    if (rt_vdb_validate(vdb, messages))
	return RT_FIELD_STATUS_INVALID;
    if (vdb->interpolation == RT_VDB_INTERP_QUADRATIC) {
	append_message(messages,
		"quadratic VDB interpolation is not supported by this backend");
	return RT_FIELD_STATUS_UNSUPPORTED;
    }

    try {
	initialize_openvdb();
	const std::string filename = resolve_source(vdb, dbip);
	std::unique_ptr<OpenVdbField> data = std::make_unique<OpenVdbField>();
	data->grid = load_float_grid(filename, vdb);
	if (data->grid->empty())
	    throw FieldError(RT_FIELD_STATUS_BACKEND, "selected FloatGrid is empty");
	if (!data->grid->transform().baseMap()->isLinear())
	    throw FieldError(RT_FIELD_STATUS_UNSUPPORTED,
		    "nonlinear VDB grid transforms are not supported");

	MAT_COPY(data->vdb_to_model, vdb->grid2model);
	if (!bn_mat_inverse(data->model_to_vdb, data->vdb_to_model))
	    throw FieldError(RT_FIELD_STATUS_INVALID,
		    "VDB model transform is not invertible");
	data->mode = vdb->mode;
	data->interpolation = vdb->interpolation;
	data->traversal_offset =
	    vdb->interpolation == RT_VDB_INTERP_NEAREST ? 0.5 : 0.0;
	data->majorant = validate_values(*data->grid, vdb->mode);
	const openvdb::CoordBBox active =
	    data->grid->evalActiveVoxelBoundingBox();
	support_bounds(active, vdb->interpolation,
		data->support_min, data->support_max);
	data->traversal_grid =
	    make_traversal_grid(*data->grid, vdb->interpolation);
	data->master_intersector =
	    std::make_unique<Intersector>(*data->traversal_grid);
	/* OpenVDB 13's VolumeRayIntersector copy constructor copies mTmax,
	 * while its master constructors leave that member uninitialized until
	 * setIndexRay() succeeds.  Seed the master with a ray that starts inside
	 * its non-empty topology bounds before cursors make shallow copies. */
	const openvdb::CoordBBox &traversal_bounds =
	    data->master_intersector->bbox();
	const openvdb::Vec3d seed_origin =
	    traversal_bounds.min().asVec3d() + openvdb::Vec3d(0.5);
	const double seed_component = 1.0 / std::sqrt(3.0);
	const Ray seed_ray(seed_origin,
		openvdb::Vec3d(seed_component), 0.0, 1.0);
	if (!data->master_intersector->setIndexRay(seed_ray))
	    throw FieldError(RT_FIELD_STATUS_BACKEND,
		    "could not initialize VDB traversal state");

	point_t bounds_min;
	point_t bounds_max;
	model_bounds(*data, bounds_min, bounds_max);
	struct rt_field_channel channel = {};
	bu_strlcpy(channel.name, data->grid->getName().c_str(),
		sizeof(channel.name));
	if (!channel.name[0])
	    bu_strlcpy(channel.name,
		    vdb->mode == RT_VDB_MODE_MEDIUM ? "density" : "field",
		    sizeof(channel.name));
	channel.components = RT_FIELD_COMPONENTS_SCALAR;
	channel.semantic = field_semantic(vdb->mode);

	const struct rt_field_ops &operations = openvdb_ops();
	const enum rt_field_status status = rt_field_backend_create(
		field, &operations, data.get(), &channel, 1,
		bounds_min, bounds_max);
	if (status != RT_FIELD_STATUS_OK) {
	    append_message(messages,
		    "renderer-neutral field wrapper rejected the VDB backend");
	    return status;
	}
	data.release();
	return RT_FIELD_STATUS_OK;
    } catch (const FieldError &error) {
	append_message(messages, error.what());
	return error.status;
    } catch (const std::bad_alloc &) {
	append_message(messages, "memory allocation failed while opening VDB field");
	return RT_FIELD_STATUS_BACKEND;
    } catch (const std::exception &error) {
	append_message(messages, error.what());
	return RT_FIELD_STATUS_BACKEND;
    } catch (...) {
	append_message(messages, "unknown failure while opening VDB field");
	return RT_FIELD_STATUS_BACKEND;
    }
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
