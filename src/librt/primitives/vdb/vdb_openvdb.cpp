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
 * Reads OpenVDB files for the VDB primitive, and offers their grids through
 * the renderer-neutral LIBRT field API.
 */
/** @} */

#include "common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include <openvdb/io/File.h>
#include <openvdb/openvdb.h>
#include <openvdb/tree/LeafManager.h>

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
#include "./vdb_private.h"


namespace {

constexpr size_t SHA256_BLOCK_BYTES = 64;
constexpr size_t SHA256_DIGEST_BYTES = RT_VDB_SHA256_LEN;
constexpr size_t HASH_READ_BYTES = 64 * 1024;

using Digest = std::array<unsigned char, SHA256_DIGEST_BYTES>;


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
	    throw VdbError(RT_FIELD_STATUS_BACKEND, "VDB source is too large to hash");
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

    Digest finish()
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

	Digest digest = {};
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


Digest
hash_file(const std::string &path)
{
    std::ifstream input(path, std::ios::binary);
    Sha256 hash;
    std::array<unsigned char, HASH_READ_BYTES> buffer = {};
    while (input) {
	input.read(reinterpret_cast<char *>(buffer.data()), buffer.size());
	const std::streamsize count = input.gcount();
	if (count > 0)
	    hash.update(buffer.data(), static_cast<size_t>(count));
    }
    if (!input.eof())
	throw VdbError(RT_FIELD_STATUS_BACKEND, "could not read VDB file " + path);
    return hash.finish();
}


/* Tells what a file holds now from what it held before someone rewrote it */
using FileState = std::pair<std::filesystem::file_time_type, std::uintmax_t>;

FileState
file_state(const std::string &path)
{
    std::error_code time_error;
    std::error_code size_error;
    const FileState state(std::filesystem::last_write_time(path, time_error),
	    std::filesystem::file_size(path, size_error));
    if (time_error || size_error)
	throw VdbError(RT_FIELD_STATUS_BACKEND, "could not open VDB file " + path);
    return state;
}


enum rt_field_semantic
grid_semantic(const openvdb::GridBase &grid)
{
    switch (grid.getGridClass()) {
	case openvdb::GRID_LEVEL_SET:
	    return RT_FIELD_SEMANTIC_SIGNED_DISTANCE;
	case openvdb::GRID_FOG_VOLUME:
	    return RT_FIELD_SEMANTIC_DENSITY;
	default:
	    return RT_FIELD_SEMANTIC_UNSPECIFIED;
    }
}


/* Finds the smallest and largest value of a grid */
class ValueRange
{
public:
    explicit ValueRange(const std::string &name) : grid_name(name)
    {
    }

    ValueRange(const ValueRange &other, tbb::split) : grid_name(other.grid_name)
    {
    }

    void operator()(const openvdb::FloatTree::LeafNodeType &leaf, size_t)
    {
	const float *values = leaf.buffer().data();
	for (openvdb::Index i = 0; i < openvdb::FloatTree::LeafNodeType::SIZE; ++i)
	    add(values[i]);
    }

    void join(const ValueRange &other)
    {
	lowest = std::min(lowest, other.lowest);
	highest = std::max(highest, other.highest);
    }

    void add(float value)
    {
	if (!std::isfinite(value))
	    throw VdbError(RT_FIELD_STATUS_BACKEND,
		    "grid '" + grid_name + "' has values that are not finite numbers");
	lowest = std::min(lowest, value);
	highest = std::max(highest, value);
    }

    float lowest = std::numeric_limits<float>::infinity();
    float highest = -std::numeric_limits<float>::infinity();

private:
    const std::string &grid_name;
};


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
	throw VdbError(RT_FIELD_STATUS_INVALID, "no source file is set");
    if (path_is_absolute(source))
	return source;

    std::string resolved(bu_vls_cstr(&vdb->source_dir));
    if (dbip && dbip->dbi_filename) {
	char *directory = bu_path_dirname(dbip->dbi_filename);
	resolved = directory;
	bu_free(directory, "VDB source directory");
    }
    if (resolved.empty())
	throw VdbError(RT_FIELD_STATUS_INVALID,
		"relative VDB source requires a database filename");
    if (resolved.back() != '/' && resolved.back() != '\\')
	resolved.push_back(BU_DIR_SEPARATOR);
    resolved.append(source);
    return resolved;
}

} /* namespace */


/* A file of grids, as it was when first looked at */
class VdbFile
{
public:
    /* A grid that holds single numbers; the name tells it from all others */
    struct Entry {
	std::string name;
	enum rt_field_semantic semantic;
    };

    VdbFile(const std::string &file_path, const FileState &present_state);

    const Entry &find(const std::string &name) const;
    openvdb::FloatGrid::Ptr read(const std::string &name) const;
    void check_digest(const unsigned char *expected) const;

    const FileState state;
    std::vector<Entry> entries;		/* in order of name */
    mutable VdbCache<std::string, VdbGrid> grids;
    /* By name of the grid, lo and hi */
    mutable VdbCache<std::tuple<std::string, fastf_t, fastf_t>, VdbOutline, std::shared_ptr> outlines;

private:
    void open(openvdb::io::File &archive) const;

    std::string path;
    mutable std::mutex digest_mutex;
    mutable std::unique_ptr<const Digest> digest;
};


VdbFile::VdbFile(const std::string &file_path, const FileState &present_state) :
    state(present_state), path(file_path)
{
    openvdb::io::File archive(path);
    open(archive);
    for (auto name = archive.beginName(); name != archive.endName(); ++name) {
	const openvdb::GridBase::Ptr grid = archive.readGridMetadata(*name);
	if (grid->isType<openvdb::FloatGrid>())
	    entries.push_back({*name, grid_semantic(*grid)});
    }
    if (entries.empty())
	throw VdbError(RT_FIELD_STATUS_UNSUPPORTED,
		"VDB file " + path + " contains no FloatGrid");
}


void
VdbFile::open(openvdb::io::File &archive) const
{
    // OpenVDB 14 removed delayed loading; older versions need the explicit opt-out.
#if OPENVDB_LIBRARY_MAJOR_VERSION_NUMBER >= 14
    archive.open();
#else
    archive.open(false);
#endif
}


/* Look up a grid, where an empty name asks for the only one */
const VdbFile::Entry &
VdbFile::find(const std::string &name) const
{
    if (name.empty() && entries.size() == 1)
	return entries.front();

    std::string known;
    for (const Entry &entry : entries) {
	if (entry.name == name)
	    return entry;
	known += " '" + entry.name + "'";
    }
    throw VdbError(RT_FIELD_STATUS_INVALID, (name.empty() ?
	    "a grid must be named because the VDB file has several:" :
	    "FloatGrid '" + name + "' is not in the VDB file, which has:") + known);
}


openvdb::FloatGrid::Ptr
VdbFile::read(const std::string &name) const
{
    /* Grids are read when first used, which can be long after the listing */
    if (file_state(path) != state)
	throw VdbError(RT_FIELD_STATUS_BACKEND,
		"VDB file " + path + " changed while it was in use");

    openvdb::io::File archive(path);
    open(archive);
    return openvdb::gridPtrCast<openvdb::FloatGrid>(archive.readGrid(name));
}


void
VdbFile::check_digest(const unsigned char *expected) const
{
    std::lock_guard<std::mutex> guard(digest_mutex);
    if (!digest)
	digest = std::make_unique<const Digest>(hash_file(path));
    if (!std::equal(digest->begin(), digest->end(), expected))
	throw VdbError(RT_FIELD_STATUS_BACKEND,
		"VDB file " + path + " does not match the object's SHA-256 digest");
}


namespace {

std::shared_ptr<const VdbFile>
open_file(const struct rt_vdb_internal *vdb, const struct db_i *dbip)
{
    /* Every file stays known until it changes, and its outlines with it */
    static std::mutex mutex;
    static std::map<std::string, std::shared_ptr<const VdbFile>> files;

    initialize_openvdb();
    const std::string path = resolve_source(vdb, dbip);
    const FileState state = file_state(path);
    std::shared_ptr<const VdbFile> file;
    {
	std::lock_guard<std::mutex> guard(mutex);
	std::shared_ptr<const VdbFile> &latest = files[path];
	if (!latest || latest->state != state)
	    latest = std::make_shared<const VdbFile>(path, state);
	file = latest;
    }
    if (vdb->digest_present)
	file->check_digest(vdb->digest);
    return file;
}


std::shared_ptr<const VdbGrid>
read_grid(const std::shared_ptr<const VdbFile> &file, const std::string &name)
{
    return file->grids.get(name, [&]() {
	return std::make_shared<const VdbGrid>(file, name, file->read(name));
    });
}

} /* namespace */


void
vdb_append_message(struct bu_vls *messages, const std::string &message)
{
    if (!messages)
	return;
    if (bu_vls_strlen(messages))
	bu_vls_strcat(messages, "; ");
    bu_vls_strcat(messages, message.c_str());
}


VdbGrid::VdbGrid(const std::shared_ptr<const VdbFile> &source,
	const std::string &grid_name, const openvdb::FloatGrid::ConstPtr &grid) :
    name(grid_name), values(grid), file(source)
{
    if (!values->transform().isLinear())
	throw VdbError(RT_FIELD_STATUS_UNSUPPORTED,
		"grid '" + name + "' is placed by a transform that is not linear");
    if (values->empty())
	throw VdbError(RT_FIELD_STATUS_INVALID, "grid '" + name + "' is empty");

    ValueRange range(name);
    /* Values at the edge of what is stored blend into this one */
    range.add(values->background());
    auto tile = values->tree().cbeginValueAll();
    tile.setMaxDepth(openvdb::FloatTree::ValueAllCIter::LEAF_DEPTH - 1);
    for (; tile; ++tile)
	range.add(*tile);
    openvdb::tree::LeafManager<const openvdb::FloatTree> leaves(values->tree());
    leaves.reduce(range);
    lowest = range.lowest;
    highest = range.highest;
}


std::shared_ptr<const VdbGrid>
vdb_grid(const struct rt_vdb_internal *vdb, const struct db_i *dbip)
{
    const std::shared_ptr<const VdbFile> file = open_file(vdb, dbip);
    return read_grid(file, file->find(bu_vls_cstr(&vdb->grid)).name);
}


std::shared_ptr<const VdbOutline>
vdb_outline(const struct rt_vdb_internal *vdb)
{
    const std::shared_ptr<const VdbFile> file = open_file(vdb, NULL);
    const std::string &name = file->find(bu_vls_cstr(&vdb->grid)).name;
    return file->outlines.get({name, vdb->lo, vdb->hi}, [&]() {
	return std::make_shared<const VdbOutline>(VdbSolid(read_grid(file, name), vdb).outline());
    });
}


VdbPlacement::VdbPlacement(const std::shared_ptr<const VdbGrid> &vdb_grid,
	const mat_t grid2model) :
    grid(vdb_grid)
{
    /* OpenVDB multiplies row vectors, so its matrix is the transpose of ours */
    const openvdb::Mat4d index2grid =
	grid->values->transform().baseMap()->getAffineMap()->getMat4();
    mat_t to_grid;
    for (int row = 0; row < 4; ++row)
	for (int column = 0; column < 4; ++column)
	    to_grid[4 * row + column] = index2grid(column, row);

    bn_mat_mul(index2model, grid2model, to_grid);
    if (!bn_mat_inverse(model2index, index2model))
	throw VdbError(RT_FIELD_STATUS_INVALID,
		"the transform of grid '" + grid->name + "' cannot be inverted");
    /* The inverse of an affine map is affine.  Rounding left in this row would
     * misplace points in proportion to their distance. */
    VSETALL(&model2index[12], 0.0);
}


openvdb::Vec3d
VdbPlacement::point_to_index(const point_t point) const
{
    point_t index;
    MAT4X3PNT(index, model2index, point);
    return openvdb::Vec3d(index);
}


openvdb::Vec3d
VdbPlacement::vector_to_index(const vect_t vector) const
{
    vect_t index;
    MAT4X3VEC(index, model2index, vector);
    return openvdb::Vec3d(index);
}


void
VdbPlacement::normal_to_model(vect_t normal, const openvdb::Vec3d &index_normal) const
{
    const vect_t index = {index_normal[0], index_normal[1], index_normal[2]};
    VEC3X4MAT(normal, index, model2index);
}


namespace {

/* An object as a field: its own grid is channel 0, and the others follow in
 * order of name.  The object's solid tells where the field is. */
class OpenVdbField
{
public:
    OpenVdbField(const struct rt_vdb_internal *vdb, const struct db_i *dbip) :
	solid(vdb_grid(vdb, dbip), vdb), file(open_file(vdb, dbip))
    {
	entries.push_back(file->find(solid.placement.grid->name));
	for (const VdbFile::Entry &entry : file->entries) {
	    if (entry.name != entries.front().name)
		entries.push_back(entry);
	}
	placements.resize(entries.size());
	placements.front() = std::make_shared<const VdbPlacement>(solid.placement);
	MAT_COPY(grid2model, vdb->grid2model);
    }

    std::vector<struct rt_field_channel> channels() const
    {
	std::vector<struct rt_field_channel> descriptions;
	for (const VdbFile::Entry &entry : entries) {
	    struct rt_field_channel description = {};
	    /* Files may leave a grid unnamed, but channels need a name */
	    bu_strlcpy(description.name, entry.name.empty() ? "unnamed" : entry.name.c_str(),
		    sizeof(description.name));
	    description.components = RT_FIELD_COMPONENTS_SCALAR;
	    description.semantic = entry.semantic;
	    descriptions.push_back(description);
	}
	return descriptions;
    }

    /* Grid of a channel, read when first asked for */
    std::shared_ptr<const VdbPlacement> channel(size_t index) const
    {
	std::lock_guard<std::mutex> guard(mutex);
	std::shared_ptr<const VdbPlacement> &placement = placements[index];
	if (!placement)
	    placement = std::make_shared<const VdbPlacement>(
		    read_grid(file, entries[index].name), grid2model);
	return placement;
    }

    VdbSolid solid;

private:
    std::shared_ptr<const VdbFile> file;
    std::vector<VdbFile::Entry> entries;	/* by channel */
    mat_t grid2model;
    mutable std::mutex mutex;
    mutable std::vector<std::shared_ptr<const VdbPlacement>> placements;	/* by channel */
};


/* What one thread needs to look up the values of a channel */
struct ChannelReader {
    explicit ChannelReader(const std::shared_ptr<const VdbPlacement> &channel) :
	placement(channel),
	values(channel->grid->values->getConstUnsafeAccessor())
    {
    }

    fastf_t majorant() const
    {
	return std::max(0.0f, placement->grid->highest);
    }

    std::shared_ptr<const VdbPlacement> placement;
    /* Not registered with the tree, which never changes */
    openvdb::FloatGrid::ConstUnsafeAccessor values;
};


class OpenVdbCursor
{
public:
    explicit OpenVdbCursor(const OpenVdbField &vdb_field) : field(vdb_field)
    {
    }

    ChannelReader &reader(size_t channel)
    {
	if (channel >= readers.size())
	    readers.resize(channel + 1);
	if (!readers[channel])
	    readers[channel] = std::make_unique<ChannelReader>(field.channel(channel));
	return *readers[channel];
    }

    void set_ray(size_t channel, const struct xray *ray);
    bool next_span(struct rt_field_span *span);

private:
    const OpenVdbField &field;
    std::vector<std::unique_ptr<ChannelReader>> readers;	/* by channel */

    std::vector<VdbSpan> spans;
    size_t next = 0;
    fastf_t t_min = 0.0;
    fastf_t t_max = 0.0;
    fastf_t nominal_step = 0.0;
    fastf_t majorant = 0.0;
};


void
OpenVdbCursor::set_ray(size_t channel, const struct xray *ray)
{
    const ChannelReader &values = reader(channel);
    const openvdb::Vec3d direction = values.placement->vector_to_index(ray->r_dir);

    spans = field.solid.spans(ray->r_pt, ray->r_dir, ray->r_min, ray->r_max);
    next = 0;
    t_min = ray->r_min;
    t_max = ray->r_max;
    /* As far as the ray gets while it passes one voxel */
    nominal_step = MAGNITUDE(ray->r_dir) / openvdb::math::Max(
	    std::abs(direction[0]), std::abs(direction[1]), std::abs(direction[2]));
    majorant = values.majorant();
}


bool
OpenVdbCursor::next_span(struct rt_field_span *span)
{
    while (next < spans.size()) {
	const VdbSpan &inside = spans[next++];
	span->t0 = std::max(inside.t0, t_min);
	span->t1 = std::min(inside.t1, t_max);
	span->nominal_step = nominal_step;
	span->majorant = majorant;
	if (span->t0 < span->t1)
	    return true;
    }
    return false;
}


bool
finite_vec3(const fastf_t value[3])
{
    return std::isfinite(value[0]) && std::isfinite(value[1]) &&
	std::isfinite(value[2]);
}


enum rt_field_status
cursor_open(const void *field_data, void **cursor_data)
{
    return vdb_guard(NULL, [&]() {
	*cursor_data = new OpenVdbCursor(*static_cast<const OpenVdbField *>(field_data));
    });
}


void
cursor_close(const void *, void *cursor_data)
{
    delete static_cast<OpenVdbCursor *>(cursor_data);
}


enum rt_field_status
set_ray(const void *, void *cursor_data, size_t channel, const struct xray *ray)
{
    if (!finite_vec3(ray->r_pt) || !finite_vec3(ray->r_dir) ||
	    ZERO(MAGSQ(ray->r_dir)))
	return RT_FIELD_STATUS_INVALID;
    return vdb_guard(NULL, [&]() {
	static_cast<OpenVdbCursor *>(cursor_data)->set_ray(channel, ray);
    });
}


enum rt_field_status
next_span(const void *, void *cursor_data, struct rt_field_span *span)
{
    return static_cast<OpenVdbCursor *>(cursor_data)->next_span(span) ?
	RT_FIELD_STATUS_OK : RT_FIELD_STATUS_END;
}


/* Hand action the cell around a point and the point's place within it */
template <typename Action>
enum rt_field_status
look_up(void *cursor_data, size_t channel, const point_t point, Action action)
{
    if (!finite_vec3(point))
	return RT_FIELD_STATUS_INVALID;
    return vdb_guard(NULL, [&]() {
	const ChannelReader &reader =
	    static_cast<OpenVdbCursor *>(cursor_data)->reader(channel);
	const openvdb::Vec3d index = reader.placement->point_to_index(point);
	const openvdb::Coord cell = openvdb::Coord::floor(index);
	action(*reader.placement, VdbCell(reader.values, cell), index - cell.asVec3d());
    });
}


enum rt_field_status
sample_scalar(const void *, void *cursor_data, size_t channel,
	const point_t point, fastf_t *value)
{
    return look_up(cursor_data, channel, point,
	    [&](const VdbPlacement &, const VdbCell &cell, const openvdb::Vec3d &place) {
		*value = cell.value(place);
	    });
}


enum rt_field_status
gradient_scalar(const void *, void *cursor_data, size_t channel,
	const point_t point, vect_t gradient)
{
    return look_up(cursor_data, channel, point,
	    [&](const VdbPlacement &placement, const VdbCell &cell, const openvdb::Vec3d &place) {
		placement.normal_to_model(gradient, cell.gradient(place));
	    });
}


enum rt_field_status
scalar_majorant(const void *field_data, size_t channel, fastf_t *majorant)
{
    return vdb_guard(NULL, [&]() {
	*majorant = ChannelReader(
		static_cast<const OpenVdbField *>(field_data)->channel(channel)).majorant();
    });
}


void
destroy(void *field_data)
{
    delete static_cast<OpenVdbField *>(field_data);
}


const struct rt_field_ops operations = {
    cursor_open,
    cursor_close,
    set_ray,
    next_span,
    sample_scalar,
    NULL /* sample_vec3 */,
    gradient_scalar,
    scalar_majorant,
    destroy
};

} /* namespace */


extern "C" enum rt_field_status
rt_vdb_field_open(struct rt_field **field, const struct rt_vdb_internal *vdb,
	const struct db_i *dbip, struct bu_vls *messages)
{
    if (!field)
	return RT_FIELD_STATUS_INVALID;
    *field = NULL;
    if (rt_vdb_validate(vdb, messages))
	return RT_FIELD_STATUS_INVALID;

    return vdb_guard(messages, [&]() {
	std::unique_ptr<OpenVdbField> data = std::make_unique<OpenVdbField>(vdb, dbip);
	const std::vector<struct rt_field_channel> channels = data->channels();
	point_t minimum;
	point_t maximum;
	data->solid.bounds(minimum, maximum);
	const enum rt_field_status status = rt_field_backend_create(field,
		&operations, data.get(), channels.data(), channels.size(),
		minimum, maximum);
	if (status != RT_FIELD_STATUS_OK)
	    throw VdbError(status,
		    "renderer-neutral field wrapper rejected the VDB backend");
	data.release();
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
