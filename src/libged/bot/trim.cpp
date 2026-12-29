/*                      T R I M . C P P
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
/** @file trim.cpp
 * Cut a plate's reference surface with a closed BoT.
 */

#include "common.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <CGAL/Exact_predicates_exact_constructions_kernel.h>
#include <kigumi/Corefine.h>
#include <kigumi/Point_list.h>
#include <kigumi/Side_of_triangle_soup.h>

#include "bg/trimesh.h"
#include "raytrace.h"
#include "trim.h"

namespace {

using Kernel = CGAL::Exact_predicates_exact_constructions_kernel;
using Point = Kernel::Point_3;
using Soup = kigumi::Triangle_soup<Kernel, size_t>;
using Weights = std::array<double, 3>;

Soup
to_soup(const rt_bot_internal &bot)
{
    if (!bot.vertices || !bot.faces || !bot.num_faces || !bot.num_vertices ||
	bot.num_vertices > INT_MAX || bot.num_faces > INT_MAX / 3)
	throw std::runtime_error("invalid or unsupported BoT size");

    Soup soup;
    for (size_t i = 0; i < bot.num_vertices; ++i) {
	const fastf_t *v = bot.vertices + 3*i;
	if (!std::isfinite(v[X]) || !std::isfinite(v[Y]) || !std::isfinite(v[Z]))
	    throw std::runtime_error("non-finite BoT vertex");
	soup.add_vertex({v[X], v[Y], v[Z]});
    }
    for (size_t i = 0; i < bot.num_faces; ++i) {
	kigumi::Face face;
	for (size_t j = 0; j < 3; ++j) {
	    int index = bot.faces[3*i+j];
	    if (index < 0 || static_cast<size_t>(index) >= bot.num_vertices)
		throw std::runtime_error("invalid BoT vertex index");
	    face[j] = kigumi::Vertex_index{static_cast<size_t>(index)};
	}
	// A zero-area plate face contributes no surface. Keep the
	// cutter intact so its topology and side tests agree.
	if (CGAL::collinear(soup.point(face[0]), soup.point(face[1]), soup.point(face[2]))) {
	    if (bot.mode == RT_BOT_SOLID)
		throw std::runtime_error("degenerate cutter face " + std::to_string(i));
	    continue;
	}
	auto fi = soup.add_face(face);
	soup.data(fi) = i;
    }
    return soup;
}


void
check_cutter(const rt_bot_internal &bot)
{
    int count = static_cast<int>(bot.num_faces);
    if (bg_trimesh_solid(static_cast<int>(bot.num_vertices), count, bot.vertices, bot.faces, NULL))
	throw std::runtime_error("cutter must be closed, manifold and consistently wound");

    // A single exterior reference cannot calibrate independently wound shells.
    int *faces = NULL;
    int *offsets = NULL;
    int shells = bg_trimesh_separate(&faces, &offsets, bot.faces, count);
    bu_free(faces, "component faces");
    bu_free(offsets, "component offsets");
    if (shells != 1)
	throw std::runtime_error("cutter must have one connected shell");

    int isect = bg_trimesh_self_isect(bot.faces, bot.num_faces,
	    reinterpret_cast<const point_t *>(bot.vertices), bot.num_vertices);
    if (isect)
	throw std::runtime_error(isect > 0 ? "cutter self-intersects" : "cannot validate cutter");
}


// Compute weights on the original triangle before rounding new positions.
// Per-corner attributes may have seams even where two faces share a vertex.
Weights
weights(const Kernel::Triangle_3 &tri, const Point &p)
{
    auto u = tri[1] - tri[0];
    auto v = tri[2] - tri[0];
    auto w = p - tri[0];
    auto n = CGAL::cross_product(u, v);
    auto d = n.squared_length();
    auto b = CGAL::cross_product(w, v) * n / d;
    auto c = CGAL::cross_product(u, w) * n / d;
    return {CGAL::to_double(1-b-c), CGAL::to_double(b), CGAL::to_double(c)};
}


struct Trim {
    std::vector<fastf_t> vertices;
    std::vector<int> faces;
    std::vector<size_t> parents;
    std::vector<Weights> corners;
    size_t skipped = 0;
};


const fastf_t *
vertex(const Trim &trim, size_t corner)
{
    return trim.vertices.data() + 3 * trim.faces[corner];
}


// Test the stored coordinates both exactly and with the ordinary BoT
// cross product, which can itself lose the sign on a thin triangle.
bool
preserves_winding(const Kernel::Vector_3 &normal,
	const fastf_t *a, const fastf_t *b, const fastf_t *c)
{
    vect_t u, v, n;
    VSUB2(u, b, a);
    VSUB2(v, c, a);
    VCROSS(n, u, v);
    if (!std::isfinite(n[X]) || !std::isfinite(n[Y]) || !std::isfinite(n[Z]) ||
	CGAL::sign(normal * Kernel::Vector_3{n[X], n[Y], n[Z]}) != CGAL::POSITIVE)
	return false;

    Point p{a[X], a[Y], a[Z]}, q{b[X], b[Y], b[Z]}, r{c[X], c[Y], c[Z]};
    return CGAL::sign(normal * CGAL::cross_product(q-p, r-p)) == CGAL::POSITIVE;
}


struct Rounding {
    std::array<fastf_t, 3> xyz;
    Kernel::FT error_squared;
};


// The rational backend gives tight bounds. An exactly representable
// coordinate (including every input vertex) has only one choice.
std::vector<Rounding>
roundings(const Point &p)
{
    const auto &exact = p.exact();
    auto endpoints = [](const auto &coordinate) {
	auto bounds = CGAL::to_interval(coordinate);
	std::vector<fastf_t> values{bounds.first};
	if (bounds.first < bounds.second)
	    values.push_back(bounds.second);
	return values;
    };
    auto xs = endpoints(exact.x());
    auto ys = endpoints(exact.y());
    auto zs = endpoints(exact.z());
    std::vector<Rounding> choices;
    choices.reserve(xs.size() * ys.size() * zs.size());
    for (auto x : xs) {
	for (auto y : ys) {
	    for (auto z : zs)
		choices.push_back({{x, y, z}, CGAL::squared_distance(p, Point{x, y, z})});
	}
    }
    return choices;
}


// Independent rounding can merge two nearby cut points or reverse a
// sliver. Minimize total squared displacement over the bracketing
// doubles, without moving any coordinate beyond its enclosing interval.
void
round_piece(Trim &trim, size_t parent, const Kernel::Vector_3 &normal,
	const Point &p, const Point &q, const Point &r)
{
    if (CGAL::sign(normal * CGAL::cross_product(q-p, r-p)) != CGAL::POSITIVE)
	throw std::runtime_error("invalid exact trim triangle");

    auto a = roundings(p);
    auto b = roundings(q);
    auto c = roundings(r);
    Kernel::FT best;
    std::array<const Rounding *, 3> chosen{};
    for (const auto &x : a) {
	for (const auto &y : b) {
	    for (const auto &z : c) {
		auto error = x.error_squared + y.error_squared + z.error_squared;
		if (chosen[0] && error >= best)
		    continue;
		if (!preserves_winding(normal, x.xyz.data(), y.xyz.data(), z.xyz.data()))
		    continue;
		best = error;
		chosen = {&x, &y, &z};
	    }
	}
    }
    if (!chosen[0])
	throw std::runtime_error("no safe BoT rounding for plate face " +
		std::to_string(parent));
    size_t first = trim.faces.size() - chosen.size();
    for (size_t i = 0; i < chosen.size(); ++i) {
	int index = trim.faces[first+i];
	std::copy(chosen[i]->xyz.begin(), chosen[i]->xyz.end(), trim.vertices.data()+3*index);
    }
}


using Polygon = std::vector<Point>;
using Patches = std::vector<Polygon>;


// Split a convex patch at one edge of a coplanar triangle. The triangle's
// own normal makes the inside test independent of its winding.
Polygon
split_patch(const Polygon &patch, const Point &a, const Point &b,
	const Kernel::Vector_3 &normal, Polygon &outside)
{
    Polygon inside;
    auto offset = [&](const Point &p) { return CGAL::cross_product(b-a, p-a) * normal; };
    auto prev = &patch.back();
    auto d = offset(*prev);
    for (const auto &p : patch) {
	auto next = offset(p);
	if (CGAL::sign(d) * CGAL::sign(next) < 0) {
	    auto cut = *prev + (p-*prev) * (d / (d-next));
	    inside.push_back(cut);
	    outside.push_back(cut);
	}
	if (CGAL::sign(next) != CGAL::NEGATIVE)
	    inside.push_back(p);
	if (CGAL::sign(next) != CGAL::POSITIVE)
	    outside.push_back(p);
	prev = &p;
	d = next;
    }
    return inside;
}


// Partition the unclaimed area only. Duplicated or overlapping mask
// triangles must never contribute the same area twice.
Patches
surface_patches(const Kernel::Triangle_3 &source, const Soup &mask, bool inside)
{
    Polygon original{source[0], source[1], source[2]};
    Patches remaining{original}, covered;
    std::vector<const Soup::Leaf *> hits;
    mask.aabb_tree().get_intersecting_leaves(std::back_inserter(hits), source.bbox());
    for (const auto *leaf : hits) {
	auto tri = mask.triangle(leaf->face_index());
	auto on_plane = [&](const Point &p) { return CGAL::coplanar(source[0], source[1], source[2], p); };
	if (!on_plane(tri[0]) || !on_plane(tri[1]) || !on_plane(tri[2]))
	    continue;

	auto n = CGAL::cross_product(tri[1]-tri[0], tri[2]-tri[0]);
	Patches next;
	for (auto &patch : remaining) {
	    const size_t start = next.size();
	    Polygon overlap = patch;
	    for (int j = 0; j < 3 && overlap.size() >= 3; ++j) {
		Polygon outside;
		overlap = split_patch(overlap, tri[j], tri[(j+1)%3], n, outside);
		if (outside.size() >= 3)
		    next.push_back(std::move(outside));
	    }
	    if (overlap.size() < 3) {
		// A bounding-box candidate can miss or only touch. Discard
		// artificial cuts from extending its edges across the patch.
		next.resize(start);
		next.push_back(std::move(patch));
	    } else if (inside) {
		covered.push_back(std::move(overlap));
	    }
	}
	remaining.swap(next);
	if (remaining.empty()) {
	    // A fully covered source face needs no new edges.
	    if (inside)
		remaining.push_back(std::move(original));
	    return remaining;
	}
    }
    if (inside)
	return covered;
    return remaining;
}


Trim
trim_plate(const rt_bot_internal &plate, const rt_bot_internal &operand, bool inside)
{
    if (!ged_bot_is_plate(plate))
	throw std::runtime_error("first operand must be a plate BoT");
    if (!plate.thickness || !plate.face_mode || plate.face_mode->nbits < plate.num_faces)
	throw std::runtime_error("missing plate thickness or face modes");
    const bool surface = ged_bot_is_plate(operand);
    if (!surface && operand.mode != RT_BOT_SOLID)
	throw std::runtime_error("expected a solid or plate cutter");

    auto sheet = to_soup(plate);
    if (!sheet.num_faces())
	throw std::runtime_error("plate has no nonzero-area faces");
    auto cutter = to_soup(operand);
    auto box = cutter.bbox();
    kigumi::Side_of_triangle_soup<Kernel, size_t> side;
    auto exterior = CGAL::ON_ORIENTED_BOUNDARY;
    std::optional<kigumi::Corefine<Kernel, size_t>> refine;
    std::vector<Point> points;
    kigumi::Point_list<Kernel> surface_points;
    if (surface) {
	surface_points.start_uniqueness_check();
    } else {
	check_cutter(operand);
	// Calibrate the exterior independently of global cutter winding.
	Point outside{Kernel::FT(box.xmax()) + 1, 0, 0};
	exterior = side(cutter, outside);
	refine.emplace(sheet, cutter, kigumi::Corefine_mode::LEFT_ONLY);
	points = refine->take_points();
    }
    std::vector<int> indices(points.size(), -1);
    std::vector<kigumi::Face> pieces;
    Trim result;
    result.skipped = plate.num_faces - sheet.num_faces();
    bool adjusted = false;
    bool attributes = plate.bot_flags & (RT_BOT_HAS_SURFACE_NORMALS | RT_BOT_HAS_TEXTURE_UVS);
    for (auto fi : sheet.faces()) {
	pieces.clear();
	auto source = sheet.triangle(fi);
	auto normal = CGAL::cross_product(source[1]-source[0], source[2]-source[0]);
	if (surface) {
	    for (const auto &patch : surface_patches(source, cutter, inside)) {
		// The patch is convex and follows the source winding.
		auto id = [&](const Point &p) { return kigumi::Vertex_index{surface_points.insert(p)}; };
		auto first = id(patch.front());
		auto last = id(patch[1]);
		for (size_t j = 2; j < patch.size(); ++j) {
		    auto next = id(patch[j]);
		    pieces.push_back({first, last, next});
		    last = next;
		}
	    }
	    indices.resize(surface_points.size(), -1);
	} else {
	    refine->get_left_faces(fi, std::back_inserter(pieces));
	}
	auto point = [&](size_t i) -> const Point & {
	    return surface ? surface_points.at(i) : points.at(i);
	};
	for (const auto &f : pieces) {
	    const auto &p = point(f[0].idx());
	    const auto &q = point(f[1].idx());
	    const auto &r = point(f[2].idx());
	    if (!surface) {
		// A coincident patch belongs to both closed solid selections.
		auto location = exterior;
		if (CGAL::do_overlap(box, p.bbox()+q.bbox()+r.bbox()))
		    location = side(cutter, CGAL::centroid(p, q, r));
		bool keep = inside ? location != exterior : location == exterior;
		if (!keep && location != CGAL::ON_ORIENTED_BOUNDARY)
		    continue;
	    }
	    if (result.parents.size() >= INT_MAX / 3)
		throw std::runtime_error("trim exceeds BoT index range");

	    size_t first = result.faces.size();
	    for (size_t j = 0; j < 3; ++j) {
		size_t id = f[j].idx();
		const auto &pt = point(id);
		int &index = indices.at(id);
		if (index < 0) {
		    index = static_cast<int>(result.vertices.size()/3);
		    pt.exact();
		    result.vertices.insert(result.vertices.end(), {CGAL::to_double(pt.x()),
				CGAL::to_double(pt.y()), CGAL::to_double(pt.z())});
		}
		result.faces.push_back(index);
		if (attributes)
		    result.corners.push_back(weights(source, pt));
	    }
	    result.parents.push_back(fi.idx());
	    if (!preserves_winding(normal, vertex(result, first), vertex(result, first+1),
			vertex(result, first+2))) {
		round_piece(result, sheet.data(fi), normal, p, q, r);
		adjusted = true;
	    }
	}
    }

    // Vertices are shared. A later adjustment must not invalidate any
    // previously accepted neighbor, including one on another source face.
    for (size_t i = 0; i < result.parents.size(); ++i) {
	kigumi::Face_index fi{result.parents[i]};
	// Restore the original BoT index for all per-face and per-corner data.
	result.parents[i] = sheet.data(fi);
	if (adjusted) {
	    auto source = sheet.triangle(fi);
	    auto normal = CGAL::cross_product(source[1]-source[0], source[2]-source[0]);
	    if (!preserves_winding(normal, vertex(result, 3*i), vertex(result, 3*i+1),
			vertex(result, 3*i+2)))
		throw std::runtime_error("incompatible BoT rounding at plate face " +
			std::to_string(result.parents[i]));
	}
    }
    return result;
}


void
copy_channel(const Trim &trim, bool normal, const fastf_t *values, size_t count,
	const int *indices, size_t nfaces, fastf_t *&out, int *&out_indices)
{
    if (!values || !indices)
	throw std::runtime_error("missing plate corner data");

    size_t corners = trim.corners.size();
    out = static_cast<fastf_t *>(bu_calloc(corners, sizeof(vect_t), "BoT corner data"));
    out_indices = static_cast<int *>(bu_malloc(corners * sizeof(int), "BoT corner indices"));
    for (size_t i = 0; i < corners; ++i) {
	size_t parent = trim.parents[i/3];
	if (parent >= nfaces)
	    throw std::runtime_error("incomplete plate corner data");
	fastf_t *v = out + 3*i;
	for (size_t j = 0; j < 3; ++j) {
	    int index = indices[3*parent+j];
	    if (index < 0 || static_cast<size_t>(index) >= count)
		throw std::runtime_error("invalid plate corner index");
	    const fastf_t *value = values + 3*static_cast<size_t>(index);
	    VJOIN1(v, v, trim.corners[i][j], value);
	}
	if (normal) {
	    if (NEAR_ZERO(MAGNITUDE(v), SMALL_FASTF))
		throw std::runtime_error("undefined interpolated normal");
	    VUNITIZE(v);
	}
	out_indices[i] = static_cast<int>(i);
    }
}


void
make_output(rt_db_internal &output, const rt_bot_internal &plate, const Trim &trim)
{
    rt_bot_internal *bot;
    BU_ALLOC(bot, struct rt_bot_internal);
    output.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    output.idb_type = ID_BOT;
    output.idb_meth = &OBJ[ID_BOT];
    output.idb_ptr = bot;
    bot->magic = RT_BOT_INTERNAL_MAGIC;
    bot->mode = plate.mode;
    bot->orientation = plate.orientation;
    bot->bot_flags = plate.bot_flags;
    bot->num_vertices = trim.vertices.size()/3;
    bot->num_faces = trim.parents.size();
    bot->vertices = static_cast<fastf_t *>(bu_malloc(trim.vertices.size()*sizeof(fastf_t), "BoT vertices"));
    bot->faces = static_cast<int *>(bu_malloc(trim.faces.size()*sizeof(int), "BoT faces"));
    std::copy(trim.vertices.begin(), trim.vertices.end(), bot->vertices);
    std::copy(trim.faces.begin(), trim.faces.end(), bot->faces);
    bot->face_mode = bu_bitv_new(bot->num_faces);
    bot->thickness = static_cast<fastf_t *>(bu_malloc(bot->num_faces*sizeof(fastf_t), "BoT thickness"));
    for (size_t i = 0; i < bot->num_faces; ++i) {
	size_t parent = trim.parents[i];
	bot->thickness[i] = plate.thickness[parent];
	if (BU_BITTEST(plate.face_mode, parent))
	    BU_BITSET(bot->face_mode, i);
    }

    if (bot->bot_flags & RT_BOT_HAS_SURFACE_NORMALS) {
	copy_channel(trim, true, plate.normals, plate.num_normals, plate.face_normals,
		plate.num_face_normals, bot->normals, bot->face_normals);
	bot->num_normals = trim.corners.size();
	bot->num_face_normals = bot->num_faces;
    }
    if (bot->bot_flags & RT_BOT_HAS_TEXTURE_UVS) {
	copy_channel(trim, false, plate.uvs, plate.num_uvs, plate.face_uvs,
		plate.num_face_uvs, bot->uvs, bot->face_uvs);
	bot->num_uvs = trim.corners.size();
	bot->num_face_uvs = bot->num_faces;
    }
}

} // namespace


size_t
ged_bot_trim(rt_db_internal &output, const rt_bot_internal &plate,
	const rt_bot_internal &operand, bool inside)
{
    auto trim = trim_plate(plate, operand, inside);
    if (!trim.parents.empty())
	make_output(output, plate, trim);
    return trim.skipped;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
