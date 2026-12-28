/*                   G L T F _ W R I T E . C P P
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
/** @file gltf_write.cpp
 *
 * Convert a BRL-CAD model (in a .g file) to a glTF 2.0 model, written either
 * as JSON with an embedded buffer (.gltf) or as a binary container (.glb).
 */

#include "common.h"

#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "bu/color.h"
#include "bu/opt.h"
#include "bu/path.h"
#include "gcv.h"
#include "nmg.h"
#include "raytrace.h"
#include "vmath.h"

#include "gltf_read_util.h"

namespace {

constexpr size_t COLOR_CHANNELS = 3;
constexpr size_t COMPONENTS_PER_VERTEX = 3;
constexpr size_t INDICES_PER_TRIANGLE = 3;
constexpr size_t ATTRIBUTES_PER_PRIMITIVE = 2;
constexpr int MAX_COLOR_CHANNEL = 255;
constexpr double COLOR_CHANNEL_SCALE = 255.0;
constexpr double DEFAULT_ALPHA_CUTOFF = 0.5;

struct position_bounds {
    double min[COMPONENTS_PER_VERTEX];
    double max[COMPONENTS_PER_VERTEX];
};

struct material_key {
    unsigned char rgb[COLOR_CHANNELS];
    double alpha;

    bool operator<(const material_key &other) const
    {
	for (size_t i = 0; i < COLOR_CHANNELS; ++i) {
	    if (rgb[i] != other.rgb[i])
		return rgb[i] < other.rgb[i];
	}
	return alpha < other.alpha;
    }
};

struct vertex_key {
    long vertex_index;
    float normal[COMPONENTS_PER_VERTEX];

    bool operator<(const vertex_key &other) const
    {
	if (vertex_index != other.vertex_index)
	    return vertex_index < other.vertex_index;
	for (size_t i = 0; i < COMPONENTS_PER_VERTEX; ++i) {
	    if (normal[i] < other.normal[i])
		return true;
	    if (other.normal[i] < normal[i])
		return false;
	}
	return false;
    }
};

struct region_mesh {
    std::vector<float> positions;
    std::vector<float> normals;
    std::vector<uint32_t> indices;
    position_bounds bounds = {};
    bool has_bounds = false;
};

struct gltf_write_state {
    const struct gcv_opts *gcv_options = nullptr;
    struct db_i *dbip = nullptr;
    struct model *the_model = nullptr;
    struct bu_list *vlfree = nullptr;

    /* Deques keep tg3_str and accessor min/max pointers stable as entries grow. */
    std::deque<std::string> strings;
    std::deque<position_bounds> position_bounds_data;

    std::vector<uint8_t> buffer_data;
    tg3_buffer buffer = {};
    std::vector<tg3_buffer_view> buffer_views;
    std::vector<tg3_accessor> accessors;
    std::vector<tg3_material> materials;
    std::vector<tg3_mesh> meshes;
    std::vector<tg3_node> nodes;
    std::vector<int32_t> scene_nodes;
    std::vector<tg3_str_int_pair> attributes;
    std::vector<tg3_primitive> primitives;
    std::map<material_key, int32_t> material_indices;
    std::set<std::string> used_node_names;
    tg3_scene scene = {};
    tg3_model model = {};

    size_t regions_tried = 0;
    size_t regions_written = 0;
    size_t triangles = 0;
    size_t skipped_loops = 0;
    bool failed = false;
};

struct ptbl_guard {
    struct bu_ptbl *table;

    explicit ptbl_guard(struct bu_ptbl *t) : table(t) {}
    ~ptbl_guard() { bu_ptbl_free(table); }

    ptbl_guard(const ptbl_guard &) = delete;
    ptbl_guard &operator=(const ptbl_guard &) = delete;
};

static tg3_str
store_string(gltf_write_state *state, const std::string &value)
{
    if (value.size() > std::numeric_limits<uint32_t>::max()) {
	bu_log("Error: glTF output string exceeds the 32-bit size limit\n");
	state->failed = true;
	return {};
    }
    state->strings.push_back(value);
    const std::string &stored = state->strings.back();
    return {stored.c_str(), static_cast<uint32_t>(stored.size())};
}

static bool
append_buffer_data(gltf_write_state *state, const void *data, size_t byte_count, uint64_t *offset)
{
    const size_t max_buffer_bytes = std::numeric_limits<uint32_t>::max();
    const size_t alignment = sizeof(float);

    if ((!data && byte_count > 0) || state->buffer_data.size() > max_buffer_bytes) {
	bu_log("Error: invalid glTF output buffer data\n");
	state->failed = true;
	return false;
    }

    size_t remainder = state->buffer_data.size() % alignment;
    size_t padding = remainder ? alignment - remainder : 0;
    size_t available = max_buffer_bytes - state->buffer_data.size();
    if (padding > available || byte_count > available - padding) {
	bu_log("Error: glTF output buffer exceeds the 32-bit buffer size limit\n");
	state->failed = true;
	return false;
    }

    state->buffer_data.resize(state->buffer_data.size() + padding, 0);
    *offset = static_cast<uint64_t>(state->buffer_data.size());
    const uint8_t *bytes = static_cast<const uint8_t *>(data);
    if (byte_count > 0)
	state->buffer_data.insert(state->buffer_data.end(), bytes, bytes + byte_count);
    return true;
}

static tg3_material
make_material(tg3_str name, const material_key &key)
{
    tg3_material material = {};
    material.name = name;
    material.alpha_cutoff = DEFAULT_ALPHA_CUTOFF;
    material.alpha_mode = (key.alpha < 1.0) ? tg3_str{"BLEND", 5} : tg3_str{"OPAQUE", 6};
    material.double_sided = 1;
    material.pbr_metallic_roughness.base_color_factor[0] =
	key.rgb[0] / COLOR_CHANNEL_SCALE;
    material.pbr_metallic_roughness.base_color_factor[1] =
	key.rgb[1] / COLOR_CHANNEL_SCALE;
    material.pbr_metallic_roughness.base_color_factor[2] =
	key.rgb[2] / COLOR_CHANNEL_SCALE;
    material.pbr_metallic_roughness.base_color_factor[3] = key.alpha;
    material.pbr_metallic_roughness.metallic_factor = 0.0;
    material.pbr_metallic_roughness.roughness_factor = 1.0;
    material.pbr_metallic_roughness.base_color_texture.index = TG3_INDEX_NONE;
    material.pbr_metallic_roughness.metallic_roughness_texture.index = TG3_INDEX_NONE;
    material.normal_texture.index = TG3_INDEX_NONE;
    material.occlusion_texture.index = TG3_INDEX_NONE;
    material.emissive_texture.index = TG3_INDEX_NONE;
    return material;
}

static std::string
material_name(const material_key &key)
{
    char name[64];

    if (key.alpha >= 1.0) {
	std::snprintf(name, sizeof(name), "color_%u_%u_%u",
	    static_cast<unsigned>(key.rgb[0]),
	    static_cast<unsigned>(key.rgb[1]),
	    static_cast<unsigned>(key.rgb[2]));
    } else {
	long alpha = std::lrint(key.alpha * COLOR_CHANNEL_SCALE);
	if (alpha < 0)
	    alpha = 0;
	if (alpha > MAX_COLOR_CHANNEL)
	    alpha = MAX_COLOR_CHANNEL;
	std::snprintf(name, sizeof(name), "color_%u_%u_%u_a%03ld",
	    static_cast<unsigned>(key.rgb[0]),
	    static_cast<unsigned>(key.rgb[1]),
	    static_cast<unsigned>(key.rgb[2]), alpha);
    }
    return name;
}

static bool
gltf_state_init(gltf_write_state *state)
{
    state->model.default_scene = 0;
    state->model.asset.version = store_string(state, "2.0");
    state->model.asset.generator = store_string(state, "BRL-CAD gcv");
    state->scene.name = store_string(state, "default");
    if (state->failed)
	return false;

    const material_key default_key = {{MAX_COLOR_CHANNEL, MAX_COLOR_CHANNEL, MAX_COLOR_CHANNEL}, 1.0};
    tg3_material default_material = make_material(store_string(state, "default"), default_key);
    if (state->failed)
	return false;
    state->materials.push_back(default_material);
    state->material_indices.emplace(default_key, 0);
    return true;
}

static int32_t
find_or_create_material(gltf_write_state *state, const unsigned char rgb[COLOR_CHANNELS], double alpha)
{
    material_key key = {};
    for (size_t i = 0; i < COLOR_CHANNELS; ++i)
	key.rgb[i] = rgb[i];
    key.alpha = alpha;

    auto found = state->material_indices.find(key);
    if (found != state->material_indices.end())
	return found->second;

    if (state->materials.size() >= static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
	bu_log("Error: glTF export created too many materials\n");
	state->failed = true;
	return TG3_INDEX_NONE;
    }

    tg3_str name = store_string(state, material_name(key));
    if (state->failed)
	return TG3_INDEX_NONE;

    const int32_t index = static_cast<int32_t>(state->materials.size());
    state->materials.push_back(make_material(name, key));
    state->material_indices.emplace(key, index);
    return index;
}

static void
rgb_from_mater(unsigned char rgb[COLOR_CHANNELS], const struct mater_info *mater)
{
    for (size_t i = 0; i < COLOR_CHANNELS; ++i) {
	long channel = std::lrint(mater->ma_color[i] * COLOR_CHANNEL_SCALE);
	if (channel < 0)
	    channel = 0;
	if (channel > MAX_COLOR_CHANNEL)
	    channel = MAX_COLOR_CHANNEL;
	rgb[i] = static_cast<unsigned char>(channel);
    }
}

static int
get_path_color(struct db_i *dbip, const struct db_full_path *pathp, unsigned char rgb[COLOR_CHANNELS])
{
    int found = 0;

    if (!dbip || !pathp)
	return 0;

    for (size_t i = 0; i < pathp->fp_len; ++i) {
	struct bu_attribute_value_set avs = BU_AVS_INIT_ZERO;
	const char *color_val;
	int inherit;

	if (db5_get_attributes(dbip, &avs, pathp->fp_names[i]) != 0)
	    continue;

	inherit = BU_STR_EQUAL(bu_avs_get(&avs, "inherit"), "1");

	if (db_mater_head(dbip)) {
	    int region_id = -1;
	    const char *region_id_val = bu_avs_get(&avs, "region_id");
	    const struct mater *mp;

	    if (region_id_val) {
		bu_opt_int(NULL, 1, &region_id_val, (void *)&region_id);
	    } else if (pathp->fp_names[i]->d_flags & RT_DIR_REGION) {
		region_id = 0;
	    }

	    if (region_id >= 0) {
		for (mp = db_mater_head(dbip); mp != MATER_NULL; mp = mp->mt_forw) {
		    if (region_id > mp->mt_high || region_id < mp->mt_low)
			continue;
		    rgb[0] = mp->mt_r;
		    rgb[1] = mp->mt_g;
		    rgb[2] = mp->mt_b;
		    found = 1;
		    break;
		}
		if (found && inherit) {
		    bu_avs_free(&avs);
		    return 1;
		}
		if (found) {
		    bu_avs_free(&avs);
		    continue;
		}
	    }
	}

	color_val = bu_avs_get(&avs, "color");
	if (!color_val)
	    color_val = bu_avs_get(&avs, "rgb");
	if (color_val && bu_str_to_rgb(color_val, rgb))
	    found = 1;

	bu_avs_free(&avs);

	if (found && inherit)
	    return 1;
    }

    return found;
}

static int
get_export_color(struct db_i *dbip, int region_id, const struct mater_info *mater, unsigned char rgb[COLOR_CHANNELS])
{
    struct region reg;

    if (mater->ma_color_valid) {
	rgb_from_mater(rgb, mater);
	return 1;
    }

    if (!dbip)
	return 0;

    memset(&reg, 0, sizeof(reg));
    reg.reg_regionid = region_id;
    reg.reg_mater = *mater;
    db_mater_color_region(dbip, &reg);

    if (!reg.reg_mater.ma_color_valid)
	return 0;

    rgb_from_mater(rgb, &reg.reg_mater);
    return 1;
}

static double
shader_transparency(const char *shader)
{
    if (!shader)
	return 0.0;

    const char *cursor = shader;
    while (*cursor) {
	while (*cursor && std::isspace(static_cast<unsigned char>(*cursor)))
	    ++cursor;
	if (!*cursor)
	    break;
	const char *token = cursor;
	while (*cursor && !std::isspace(static_cast<unsigned char>(*cursor)))
	    ++cursor;
	const size_t length = static_cast<size_t>(cursor - token);
	if (length > 3 && token[0] == 't' && token[1] == 'r' && token[2] == '=') {
	    const std::string value(token + 3, length - 3);
	    char *end = nullptr;
	    double tr = std::strtod(value.c_str(), &end);
	    if (end && *end == '\0' && std::isfinite(tr)) {
		if (tr < 0.0)
		    tr = 0.0;
		if (tr > 1.0)
		    tr = 1.0;
		return tr;
	    }
	}
    }
    return 0.0;
}

static bool
extract_region_mesh(gltf_write_state *state, struct nmgregion *r, region_mesh &mesh)
{
    if (!r || !r->m_p) {
	bu_log("Error: glTF export encountered an empty NMG region\n");
	return false;
    }

    const double scale_factor = state->gcv_options->scale_factor;
    struct model *m = r->m_p;
    NMG_CK_MODEL(m);

    nmg_triangulate_model(m, state->vlfree, &state->gcv_options->calculational_tolerance);

    struct bu_ptbl verts = BU_PTBL_INIT_ZERO;
    nmg_vertex_tabulate(&verts, &r->l.magic, state->vlfree);
    ptbl_guard verts_guard(&verts);

    const size_t numverts = BU_PTBL_LEN(&verts);
    std::unordered_map<const struct vertex *, long> vertex_locations;
    vertex_locations.reserve(numverts);
    for (size_t i = 0; i < numverts; ++i) {
	struct vertex *v = (struct vertex *)BU_PTBL_GET(&verts, i);
	NMG_CK_VERTEX(v);
	vertex_locations.emplace(v, static_cast<long>(i));
    }

    /* Split vertices when one position needs different normals at a hard edge. */
    std::map<vertex_key, uint32_t> unique_vertices;
    struct shell *s;

    for (BU_LIST_FOR(s, shell, &r->s_hd)) {
	struct faceuse *fu;
	NMG_CK_SHELL(s);

	for (BU_LIST_FOR(fu, faceuse, &s->fu_hd)) {
	    struct loopuse *lu;
	    NMG_CK_FACEUSE(fu);

	    if (fu->orientation != OT_SAME)
		continue;

	    for (BU_LIST_FOR(lu, loopuse, &fu->lu_hd)) {
		NMG_CK_LOOPUSE(lu);

		if (BU_LIST_FIRST_MAGIC(&lu->down_hd) != NMG_EDGEUSE_MAGIC)
		    continue;

		struct edgeuse *eus[INDICES_PER_TRIANGLE] = {};
		size_t edge_count = 0;
		struct edgeuse *eu;
		for (BU_LIST_FOR(eu, edgeuse, &lu->down_hd)) {
		    NMG_CK_EDGEUSE(eu);
		    if (edge_count < INDICES_PER_TRIANGLE)
			eus[edge_count] = eu;
		    edge_count++;
		}
		if (edge_count != INDICES_PER_TRIANGLE) {
		    state->skipped_loops++;
		    continue;
		}

		double corner_pos[INDICES_PER_TRIANGLE][COMPONENTS_PER_VERTEX];
		long vertex_locs[INDICES_PER_TRIANGLE];
		bool has_plane_normal[INDICES_PER_TRIANGLE] = {};
		double plane_normals[INDICES_PER_TRIANGLE][COMPONENTS_PER_VERTEX];

		for (size_t i = 0; i < INDICES_PER_TRIANGLE; ++i) {
		    const struct edgeuse *corner = eus[i];
		    struct vertex *v = corner->vu_p->v_p;
		    NMG_CK_VERTEX(v);

		    auto location = vertex_locations.find(v);
		    if (location == vertex_locations.end()) {
			bu_log("Error: glTF export could not locate an NMG vertex in the region\n");
			return false;
		    }
		    vertex_locs[i] = location->second;

		    for (size_t axis = 0; axis < COMPONENTS_PER_VERTEX; ++axis) {
			double coord = v->vg_p->coord[axis] * scale_factor;
			if (!std::isfinite(coord)) {
			    bu_log("Error: glTF export encountered a non-finite vertex coordinate\n");
			    return false;
			}
			float value = static_cast<float>(coord);
			if (!std::isfinite(value)) {
			    bu_log("Error: glTF export encountered a vertex coordinate outside FLOAT range\n");
			    return false;
			}
			corner_pos[i][axis] = static_cast<double>(value);
		    }

		    if (corner->vu_p->a.magic_p &&
			*corner->vu_p->a.magic_p == NMG_VERTEXUSE_A_PLANE_MAGIC) {
			const struct vertexuse_a_plane *va =
			    (const struct vertexuse_a_plane *)corner->vu_p->a.magic_p;
			double length = std::sqrt(
			    va->N[0] * va->N[0] + va->N[1] * va->N[1] + va->N[2] * va->N[2]);
			if (length > 0.0 && std::isfinite(length)) {
			    has_plane_normal[i] = true;
			    for (size_t axis = 0; axis < COMPONENTS_PER_VERTEX; ++axis)
				plane_normals[i][axis] = va->N[axis] / length;
			}
		    }
		}

		vect_t edge1, edge2, face_normal;
		VSUB2(edge1, corner_pos[1], corner_pos[0]);
		VSUB2(edge2, corner_pos[2], corner_pos[0]);
		VCROSS(face_normal, edge1, edge2);
		double face_length = MAGNITUDE(face_normal);
		if (!std::isfinite(face_length) || !(face_length > 0.0)) {
		    state->skipped_loops++;
		    continue;
		}
		VSCALE(face_normal, face_normal, 1.0 / face_length);

		uint32_t corner_indices[INDICES_PER_TRIANGLE];
		for (size_t i = 0; i < INDICES_PER_TRIANGLE; ++i) {
		    double normal[COMPONENTS_PER_VERTEX];
		    for (size_t axis = 0; axis < COMPONENTS_PER_VERTEX; ++axis)
			normal[axis] = has_plane_normal[i] ? plane_normals[i][axis] : face_normal[axis];

		    vertex_key key = {};
		    key.vertex_index = vertex_locs[i];
		    for (size_t axis = 0; axis < COMPONENTS_PER_VERTEX; ++axis) {
			float value = static_cast<float>(normal[axis]);
			if (!std::isfinite(value)) {
			    bu_log("Error: glTF export encountered a non-finite vertex normal\n");
			    return false;
			}
			key.normal[axis] = value;
		    }

		    const size_t vertex_count =
			mesh.positions.size() / COMPONENTS_PER_VERTEX;
		    if (vertex_count >=
			static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
			bu_log("Error: glTF export region has too many vertices\n");
			return false;
		    }

		    auto result = unique_vertices.emplace(
			key, static_cast<uint32_t>(vertex_count));
		    if (result.second) {
			for (size_t axis = 0; axis < COMPONENTS_PER_VERTEX; ++axis) {
			    float value = static_cast<float>(corner_pos[i][axis]);
			    mesh.positions.push_back(value);
			    mesh.normals.push_back(key.normal[axis]);
			    if (!mesh.has_bounds) {
				mesh.bounds.min[axis] = value;
				mesh.bounds.max[axis] = value;
			    } else {
				if (value < mesh.bounds.min[axis])
				    mesh.bounds.min[axis] = value;
				if (value > mesh.bounds.max[axis])
				    mesh.bounds.max[axis] = value;
			    }
			}
			mesh.has_bounds = true;
		    }
		    corner_indices[i] = result.first->second;
		}

		if (mesh.indices.size() >
		    static_cast<size_t>(std::numeric_limits<int32_t>::max()) - INDICES_PER_TRIANGLE) {
		    bu_log("Error: glTF export region has too many triangle indices\n");
		    return false;
		}
		for (size_t i = 0; i < INDICES_PER_TRIANGLE; ++i)
		    mesh.indices.push_back(corner_indices[i]);
	    }
	}
    }

    return true;
}

static std::string
node_name_for_path(gltf_write_state *state, const struct db_full_path *pathp)
{
    char *path_str = db_path_to_string(pathp);
    std::string base;
    if (path_str) {
	base = path_str;
	bu_free(path_str, "db_path_to_string");
    }

    const size_t start = base.find_first_not_of('/');
    base = (start == std::string::npos) ? std::string() : base.substr(start);
    if (base.empty())
	base = "region_" + std::to_string(state->meshes.size());

    std::string name = base;
    if (state->used_node_names.insert(name).second)
	return name;
    for (size_t suffix = 1;; ++suffix) {
	name = base + "_" + std::to_string(suffix);
	if (state->used_node_names.insert(name).second)
	    return name;
    }
}

static void
append_region(gltf_write_state *state, const region_mesh &mesh, const std::string &name, int32_t material_index)
{
    const size_t vertex_count = mesh.positions.size() / COMPONENTS_PER_VERTEX;
    const size_t index_count = mesh.indices.size();
    tg3_str stored_name = store_string(state, name);
    if (state->failed)
	return;

    uint64_t offset = 0;
    const size_t position_bytes = mesh.positions.size() * sizeof(float);
    if (!append_buffer_data(state, mesh.positions.data(), position_bytes, &offset))
	return;

    tg3_buffer_view position_view = {};
    position_view.buffer = 0;
    position_view.byte_offset = offset;
    position_view.byte_length = position_bytes;
    position_view.target = TG3_TARGET_ARRAY_BUFFER;
    state->buffer_views.push_back(position_view);

    state->position_bounds_data.push_back(mesh.bounds);
    const position_bounds &bounds = state->position_bounds_data.back();

    tg3_accessor position_accessor = {};
    position_accessor.buffer_view = static_cast<int32_t>(state->buffer_views.size() - 1);
    position_accessor.component_type = TG3_COMPONENT_TYPE_FLOAT;
    position_accessor.count = vertex_count;
    position_accessor.type = TG3_TYPE_VEC3;
    position_accessor.min_values = bounds.min;
    position_accessor.min_values_count = COMPONENTS_PER_VERTEX;
    position_accessor.max_values = bounds.max;
    position_accessor.max_values_count = COMPONENTS_PER_VERTEX;
    state->accessors.push_back(position_accessor);
    const int32_t position_accessor_index = static_cast<int32_t>(state->accessors.size() - 1);

    const size_t normal_bytes = mesh.normals.size() * sizeof(float);
    if (!append_buffer_data(state, mesh.normals.data(), normal_bytes, &offset))
	return;

    tg3_buffer_view normal_view = {};
    normal_view.buffer = 0;
    normal_view.byte_offset = offset;
    normal_view.byte_length = normal_bytes;
    normal_view.target = TG3_TARGET_ARRAY_BUFFER;
    state->buffer_views.push_back(normal_view);

    tg3_accessor normal_accessor = {};
    normal_accessor.buffer_view = static_cast<int32_t>(state->buffer_views.size() - 1);
    normal_accessor.component_type = TG3_COMPONENT_TYPE_FLOAT;
    normal_accessor.count = vertex_count;
    normal_accessor.type = TG3_TYPE_VEC3;
    state->accessors.push_back(normal_accessor);
    const int32_t normal_accessor_index = static_cast<int32_t>(state->accessors.size() - 1);

    const size_t index_bytes = mesh.indices.size() * sizeof(uint32_t);
    if (!append_buffer_data(state, mesh.indices.data(), index_bytes, &offset))
	return;

    tg3_buffer_view index_view = {};
    index_view.buffer = 0;
    index_view.byte_offset = offset;
    index_view.byte_length = index_bytes;
    index_view.target = TG3_TARGET_ELEMENT_ARRAY_BUFFER;
    state->buffer_views.push_back(index_view);

    tg3_accessor index_accessor = {};
    index_accessor.buffer_view = static_cast<int32_t>(state->buffer_views.size() - 1);
    index_accessor.component_type = TG3_COMPONENT_TYPE_UNSIGNED_INT;
    index_accessor.count = index_count;
    index_accessor.type = TG3_TYPE_SCALAR;
    state->accessors.push_back(index_accessor);
    const int32_t index_accessor_index = static_cast<int32_t>(state->accessors.size() - 1);

    tg3_str_int_pair position_attribute = {};
    position_attribute.key = {"POSITION", 8};
    position_attribute.value = position_accessor_index;
    state->attributes.push_back(position_attribute);

    tg3_str_int_pair normal_attribute = {};
    normal_attribute.key = {"NORMAL", 6};
    normal_attribute.value = normal_accessor_index;
    state->attributes.push_back(normal_attribute);

    tg3_primitive primitive = {};
    primitive.material = material_index;
    primitive.indices = index_accessor_index;
    primitive.mode = TG3_MODE_TRIANGLES;
    state->primitives.push_back(primitive);

    tg3_mesh gltf_mesh = {};
    gltf_mesh.name = stored_name;
    state->meshes.push_back(gltf_mesh);

    tg3_node node = {};
    node.camera = TG3_INDEX_NONE;
    node.skin = TG3_INDEX_NONE;
    node.mesh = static_cast<int32_t>(state->meshes.size() - 1);
    node.light = TG3_INDEX_NONE;
    node.emitter = TG3_INDEX_NONE;
    node.rotation[3] = 1.0;
    node.scale[0] = 1.0;
    node.scale[1] = 1.0;
    node.scale[2] = 1.0;
    node.name = stored_name;
    state->nodes.push_back(node);
    state->scene_nodes.push_back(static_cast<int32_t>(state->nodes.size() - 1));

    state->regions_written++;
    state->triangles += index_count / INDICES_PER_TRIANGLE;
}

static void
nmg_to_gltf(struct nmgregion *r, const struct db_full_path *pathp, struct db_tree_state *tsp, void *client_data)
{
    gltf_write_state *state = static_cast<gltf_write_state *>(client_data);
    if (!state || state->failed)
	return;

    state->regions_tried++;

    region_mesh mesh;
    if (!extract_region_mesh(state, r, mesh)) {
	char *path_str = pathp ? db_path_to_string(pathp) : nullptr;
	bu_log("Error: failed to convert region %s to glTF\n",
	    path_str ? path_str : "(unknown)");
	if (path_str)
	    bu_free(path_str, "db_path_to_string");
	state->failed = true;
	return;
    }
    if (mesh.indices.empty())
	return;

    unsigned char rgb[COLOR_CHANNELS] = {MAX_COLOR_CHANNEL, MAX_COLOR_CHANNEL, MAX_COLOR_CHANNEL};
    struct db_i *dbip = tsp->ts_dbip ? tsp->ts_dbip : state->dbip;
    if (!get_path_color(dbip, pathp, rgb) &&
	!get_export_color(dbip, tsp->ts_regionid, &tsp->ts_mater, rgb)) {
	rgb[0] = MAX_COLOR_CHANNEL;
	rgb[1] = MAX_COLOR_CHANNEL;
	rgb[2] = MAX_COLOR_CHANNEL;
    }

    const double alpha = 1.0 - shader_transparency(tsp->ts_mater.ma_shader);
    const int32_t material_index = find_or_create_material(state, rgb, alpha);
    if (state->failed)
	return;

    const std::string name = node_name_for_path(state, pathp);
    append_region(state, mesh, name, material_index);
}

static void
prepare_model(gltf_write_state *state)
{
    state->buffer.byte_length = state->buffer_data.size();
    state->buffer.data.data = state->buffer_data.empty() ? nullptr : state->buffer_data.data();
    state->buffer.data.count = state->buffer_data.size();

    for (size_t i = 0; i < state->primitives.size(); ++i) {
	state->primitives[i].attributes = &state->attributes[i * ATTRIBUTES_PER_PRIMITIVE];
	state->primitives[i].attributes_count = ATTRIBUTES_PER_PRIMITIVE;
	state->meshes[i].primitives = &state->primitives[i];
	state->meshes[i].primitives_count = 1;
    }

    state->scene.nodes = state->scene_nodes.empty() ? nullptr : state->scene_nodes.data();
    state->scene.nodes_count = static_cast<uint32_t>(state->scene_nodes.size());

    state->model.buffers = state->buffer_data.empty() ? nullptr : &state->buffer;
    state->model.buffers_count = state->buffer_data.empty() ? 0 : 1;
    state->model.buffer_views = state->buffer_views.empty() ? nullptr : state->buffer_views.data();
    state->model.buffer_views_count = static_cast<uint32_t>(state->buffer_views.size());
    state->model.accessors = state->accessors.empty() ? nullptr : state->accessors.data();
    state->model.accessors_count = static_cast<uint32_t>(state->accessors.size());
    state->model.materials = state->materials.empty() ? nullptr : state->materials.data();
    state->model.materials_count = static_cast<uint32_t>(state->materials.size());
    state->model.meshes = state->meshes.empty() ? nullptr : state->meshes.data();
    state->model.meshes_count = static_cast<uint32_t>(state->meshes.size());
    state->model.nodes = state->nodes.empty() ? nullptr : state->nodes.data();
    state->model.nodes_count = static_cast<uint32_t>(state->nodes.size());
    state->model.scenes = &state->scene;
    state->model.scenes_count = 1;
}

static bool
destination_is_glb(const char *dest_path)
{
    struct bu_vls ext = BU_VLS_INIT_ZERO;
    bool is_glb = false;

    if (dest_path && bu_path_component(&ext, dest_path, BU_PATH_EXT) > 0)
	is_glb = BU_STR_EQUIV(bu_vls_addr(&ext), "glb");
    bu_vls_free(&ext);
    return is_glb;
}

static int
gltf_write(struct gcv_context *context, const struct gcv_opts *gcv_options, const void *UNUSED(options_data), const char *dest_path)
{
    if (!context || !context->dbip || !gcv_options || !dest_path) {
	bu_log("Error: invalid arguments for glTF output\n");
	return 0;
    }

    gltf_write_state state;
    state.gcv_options = gcv_options;
    state.dbip = context->dbip;
    state.vlfree = &rt_vlfree;

    if (!gltf_state_init(&state)) {
	bu_log("Error: failed to initialize glTF writer for %s\n", dest_path ? dest_path : "(null)");
	return 0;
    }

    state.the_model = nmg_mm();

    struct db_tree_state tree_state;
    RT_DBTS_INIT(&tree_state);
    tree_state.ts_tol = &gcv_options->calculational_tolerance;
    tree_state.ts_ttol = &gcv_options->tessellation_tolerance;
    tree_state.ts_m = &state.the_model;

    struct gcv_region_end_data gcvwriter = {NULL, NULL, NULL};
    gcvwriter.write_region = nmg_to_gltf;
    gcvwriter.vlfree = &rt_vlfree;
    gcvwriter.client_data = &state;

    const int walk_result = db_walk_tree(context->dbip, gcv_options->num_objects, (const char **)gcv_options->object_names,
	1,
	&tree_state,
	0,			/* take all regions */
	(gcv_options->tessellation_algorithm == GCV_TESS_MARCHING_CUBES) ? gcv_region_end_mc : gcv_region_end,
	(gcv_options->tessellation_algorithm == GCV_TESS_MARCHING_CUBES) ? NULL : rt_booltree_leaf_tess,
	(void *)&gcvwriter);

    nmg_km(state.the_model);
    rt_vlist_cleanup();

    if (walk_result != 0 && !state.failed) {
	bu_log("Error: failed to walk geometry for glTF output %s\n", dest_path ? dest_path : "(null)");
	state.failed = true;
    }
    if (state.failed) {
	bu_log("Error: glTF export failed for %s\n", dest_path ? dest_path : "(null)");
	return 0;
    }
    if (state.regions_tried > 0 && gcv_options->verbosity_level)
	bu_log("Tried %zu regions, %zu converted to glTF meshes.\n",
	    state.regions_tried, state.regions_written);
    if (state.skipped_loops > 0)
	bu_log("Warning: skipped %zu degenerate or non-triangular loop(s) during glTF export\n",
	    state.skipped_loops);
    if (state.regions_written == 0 || state.triangles == 0) {
	bu_log("Error: no triangles were produced; refusing to write empty glTF file %s\n",
	    dest_path ? dest_path : "(null)");
	return 0;
    }
    bu_log("%zu triangles written\n", state.triangles);

    prepare_model(&state);

    const bool binary = destination_is_glb(dest_path);
    tg3_write_options write_options;
    tg3_write_options_init(&write_options);
    write_options.write_binary = binary ? 1 : 0;
    write_options.embed_buffers = binary ? 0 : 1;
    write_options.pretty_print = binary ? 0 : 1;

    tg3_error_stack errors;
    tg3_error_stack_init(&errors);
    tg3_error_code result = TG3_ERR_WRITE_FAILED;
    const size_t path_length = dest_path ? std::strlen(dest_path) : 0;
    if (dest_path && path_length <= std::numeric_limits<uint32_t>::max())
	result = tg3_write_to_file(&state.model, &errors, dest_path,
	    static_cast<uint32_t>(path_length), &write_options);
    brlcad_gltf::log_errors(errors);
    tg3_error_stack_free(&errors);

    if (result != TG3_OK) {
	bu_log("Error: unable to write %s file %s\n",
	    binary ? "GLB" : "glTF", dest_path ? dest_path : "(null)");
	return 0;
    }

    return 1;
}

} // namespace

extern "C" const struct gcv_filter gcv_conv_gltf_write = {
    "GLTF Writer", GCV_FILTER_WRITE, BU_MIME_MODEL_GLTF, NULL,
    NULL, NULL, gltf_write
};

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
