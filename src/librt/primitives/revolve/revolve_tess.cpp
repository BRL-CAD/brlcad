/*                    R E V O L V E _ T E S S . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
/** @file revolve_tess.cpp
 *
 * Tessellate a revolved sketch without routing polar singularities through
 * an intermediate BRep.
 */

#include "common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "bg/polygon.h"
#include "bg/trimesh.h"
#include "raytrace.h"
#include "rt/geom.h"
#include "rt/primitives/bot.h"
#include "nmg.h"
#include "brep.h"
#include "../../librt_private.h"
#include "primitives/sketch/sketch_brep.h"

using profile_point = std::array<fastf_t, 2>;
using profile_loop = std::vector<profile_point>;

static const size_t MAX_REVOLVE_TESS_SEGMENTS = 1000000;
static const size_t MAX_REVOLVE_TESS_VERTICES = 1000000;


static fastf_t
point_segment_distance(const ON_3dPoint &point, const ON_3dPoint &start,
    const ON_3dPoint &end)
{
    const ON_3dVector chord = end - start;
    const double chord_squared = chord * chord;
    if (chord_squared <= ON_ZERO_TOLERANCE)
	return point.DistanceTo(start);
    const double parameter = std::max(0.0, std::min(1.0,
	((point - start) * chord) / chord_squared));
    return point.DistanceTo(start + parameter * chord);
}


static bool
bezier_flat_enough(const ON_BezierCurve &bezier, fastf_t distance_tolerance,
    fastf_t normal_tolerance)
{
    /* Positive rational Beziers stay inside the Euclidean control hull.
     * Bounding every control by the candidate chord therefore gives a
     * conservative geometric flatness test for polynomial and rational
     * spans alike.  Control-polygon directions also bound normal change. */
    const int control_count = bezier.CVCount();
    if (control_count < 2)
	return false;
    const ON_3dPoint start = bezier.PointAt(0.0);
    const ON_3dPoint end = bezier.PointAt(1.0);
    ON_3dVector chord = end - start;
    const bool have_chord = chord.Unitize();

    ON_3dPoint previous;
    for (int i = 0; i < control_count; ++i) {
	ON_3dPoint control;
	if (!bezier.GetCV(i, control) || !control.IsValid() ||
	    (bezier.IsRational() && bezier.Weight(i) <= 0.0) ||
	    point_segment_distance(control, start, end) > distance_tolerance)
	    return false;
	if (i && normal_tolerance < M_PI_2 && have_chord) {
	    ON_3dVector edge = control - previous;
	    if (edge.Unitize()) {
		const double cosine = std::max(-1.0, std::min(1.0,
		    edge * chord));
		if (acos(cosine) > normal_tolerance)
		    return false;
	    }
	}
	previous = control;
    }
    return true;
}


static bool
flatten_bezier(const ON_BezierCurve &bezier, fastf_t distance_tolerance,
    fastf_t normal_tolerance, int depth, profile_loop *points)
{
    const int max_depth = 32;
    const size_t max_points = 1000000;
    if (bezier_flat_enough(bezier, distance_tolerance, normal_tolerance)) {
	const ON_3dPoint end = bezier.PointAt(1.0);
	points->push_back({end.x, end.y});
	return points->size() <= max_points;
    }
    if (depth >= max_depth || points->size() >= max_points)
	return false;

    ON_BezierCurve left;
    ON_BezierCurve right;
    if (!bezier.Split(0.5, left, right))
	return false;
    return flatten_bezier(left, distance_tolerance, normal_tolerance,
	depth + 1, points) &&
	flatten_bezier(right, distance_tolerance, normal_tolerance,
	depth + 1, points);
}


static bool
flatten_curve(const ON_Curve &curve, fastf_t distance_tolerance,
    fastf_t normal_tolerance, profile_loop *points)
{
    ON_NurbsCurve nurbs;
    if (curve.GetNurbForm(nurbs) <= 0 || !nurbs.IsValid())
	return false;

    bool found_span = false;
    const int last_span = nurbs.CVCount() - nurbs.Order();
    for (int span_index = 0; span_index <= last_span; ++span_index) {
	ON_BezierCurve bezier;
	if (!nurbs.ConvertSpanToBezier(span_index, bezier))
	    continue;
	if (!found_span) {
	    const ON_3dPoint start = bezier.PointAt(0.0);
	    points->push_back({start.x, start.y});
	    found_span = true;
	}
	if (!flatten_bezier(bezier, distance_tolerance, normal_tolerance, 0,
		points))
	    return false;
    }
    return found_span;
}


static fastf_t
loop_area(const profile_loop &loop)
{
    fastf_t twice_area = 0.0;
    for (size_t i = 0; i < loop.size(); ++i) {
	const profile_point &first = loop[i];
	const profile_point &second = loop[(i + 1) % loop.size()];
	twice_area += first[X] * second[Y] - first[Y] * second[X];
    }
    return 0.5 * twice_area;
}


static bool
order_profile_chains(ON_Brep &curve_owner, const struct bn_tol *tol,
    std::vector<ON_SimpleArray<ON_Curve *> > *chains,
    std::vector<bool> *closed)
{
    /* Sketch storage order is not topological order.  Grow both ends of each
     * chain so closed loops and profiles intentionally open toward the axis
     * are handled without modifying the referenced SKETCH. */
    const double tolerance = tol->dist > 0.0 ? tol->dist : RT_LEN_TOL;
    const int curve_count = curve_owner.m_C3.Count();
    std::vector<bool> used((size_t)curve_count, false);
    chains->clear();
    closed->clear();

    for (int first_index = 0; first_index < curve_count; ++first_index) {
	if (used[(size_t)first_index])
	    continue;
	chains->emplace_back();
	ON_SimpleArray<ON_Curve *> &chain = chains->back();
	chain.Append(curve_owner.m_C3[first_index]);
	used[(size_t)first_index] = true;

	bool extended = true;
	while (extended) {
	    extended = false;
	    const ON_3dPoint end = chain[chain.Count() - 1]->PointAtEnd();
	    for (int i = 0; i < curve_count; ++i) {
		if (used[(size_t)i])
		    continue;
		ON_Curve *candidate = curve_owner.m_C3[i];
		if (end.DistanceTo(candidate->PointAtStart()) <= tolerance ||
		    (end.DistanceTo(candidate->PointAtEnd()) <= tolerance &&
		    candidate->Reverse())) {
		    chain.Append(candidate);
		    used[(size_t)i] = true;
		    extended = true;
		    break;
		}
	    }
	}

	extended = true;
	while (extended) {
	    extended = false;
	    const ON_3dPoint start = chain[0]->PointAtStart();
	    for (int i = 0; i < curve_count; ++i) {
		if (used[(size_t)i])
		    continue;
		ON_Curve *candidate = curve_owner.m_C3[i];
		if (start.DistanceTo(candidate->PointAtEnd()) <= tolerance ||
		    (start.DistanceTo(candidate->PointAtStart()) <= tolerance &&
		    candidate->Reverse())) {
		    chain.Insert(0, candidate);
		    used[(size_t)i] = true;
		    extended = true;
		    break;
		}
	    }
	}
	closed->push_back(chain[0]->PointAtStart().DistanceTo(
	    chain[chain.Count() - 1]->PointAtEnd()) <= tolerance);
    }
    return !chains->empty();
}


static bool
sample_profile(const struct rt_revolve_internal *revolve,
    const struct bg_tess_tol *ttol, const struct bn_tol *tol,
    std::vector<profile_loop> *loops, size_t *outer_loop,
    fastf_t *distance_tolerance, fastf_t *maximum_radius)
{
    ON_Brep curve_owner;
    const ON_3dPoint origin(0.0, 0.0, 0.0);
    const ON_3dVector x_direction(1.0, 0.0, 0.0);
    const ON_3dVector y_direction(0.0, 1.0, 0.0);
    ON_Xform embedding;
    if (!rt_sketch_brep_embedding(&embedding, origin, x_direction,
	    y_direction))
	return false;
    for (size_t i = 0; i < revolve->skt->curve.count; ++i) {
	enum rt_sketch_brep_curve_status status;
	ON_Curve *curve = rt_sketch_brep_curve(revolve->skt, i, embedding,
	    tol, &status);
	if (status == RT_SKETCH_BREP_CURVE_DEGENERATE)
	    continue;
	if (!curve)
	    return false;
	curve_owner.m_C3.Append(curve);
    }

    std::vector<ON_SimpleArray<ON_Curve *> > ordered;
    std::vector<bool> closed;
    if (!order_profile_chains(curve_owner, tol, &ordered, &closed))
	return false;

    ON_BoundingBox bounds;
    for (int i = 0; i < curve_owner.m_C3.Count(); ++i)
	curve_owner.m_C3[i]->GetBoundingBox(bounds, true);
    const fastf_t diagonal = bounds.Diagonal().Length();
    if (!(diagonal > 0.0) || !std::isfinite(diagonal))
	return false;
    *distance_tolerance = primitive_get_absolute_tolerance(ttol, diagonal);
    fastf_t normal_tolerance = ttol->norm > 0.0 ? ttol->norm : M_PI;
    primitive_clamp_tess_tol(distance_tolerance, &normal_tolerance,
	diagonal);

    const fastf_t model_tolerance = tol->dist > 0.0 ?
	tol->dist : RT_LEN_TOL;
    loops->clear();
    loops->reserve(ordered.size());
    *maximum_radius = 0.0;
    for (size_t loop_index = 0; loop_index < ordered.size(); ++loop_index) {
	profile_loop sampled;
	for (int curve_index = 0;
		curve_index < ordered[loop_index].Count(); ++curve_index) {
	    profile_loop curve_points;
	    if (!flatten_curve(*ordered[loop_index][curve_index],
		    *distance_tolerance, normal_tolerance, &curve_points))
		return false;
	    if (!sampled.empty() && !curve_points.empty())
		curve_points.erase(curve_points.begin());
	    sampled.insert(sampled.end(), curve_points.begin(),
		curve_points.end());
	}
	if (!closed[loop_index] && !sampled.empty()) {
	    /* Direct REVOLVE semantics close open profile ends radially to the
	     * revolution axis.  Materialize those exact line segments before cap
	     * triangulation and side-wall generation. */
	    const profile_point start = sampled.front();
	    const profile_point end = sampled.back();
	    if (fabs(end[X]) > model_tolerance)
		sampled.push_back({0.0, end[Y]});
	    if (fabs(start[X]) > model_tolerance)
		sampled.push_back({0.0, start[Y]});
	}
	if (sampled.size() > 1 &&
	    hypot(sampled.front()[X] - sampled.back()[X],
		sampled.front()[Y] - sampled.back()[Y]) <= model_tolerance)
	    sampled.pop_back();
	profile_loop cleaned;
	for (const profile_point &point : sampled) {
	    if (cleaned.empty() ||
		hypot(point[X] - cleaned.back()[X],
		    point[Y] - cleaned.back()[Y]) > model_tolerance)
		cleaned.push_back(point);
	}
	if (cleaned.size() < 3 || fabs(loop_area(cleaned)) <=
		model_tolerance * model_tolerance)
	    return false;
	for (const profile_point &point : cleaned)
	    *maximum_radius = std::max(*maximum_radius, fabs(point[X]));
	loops->push_back(std::move(cleaned));
    }
    *outer_loop = 0;
    for (size_t loop_index = 1; loop_index < loops->size(); ++loop_index)
	if (fabs(loop_area((*loops)[loop_index])) >
		fabs(loop_area((*loops)[*outer_loop])))
	    *outer_loop = loop_index;
    for (size_t loop_index = 0; loop_index < loops->size(); ++loop_index) {
	const bool should_be_counterclockwise = loop_index == *outer_loop;
	if ((loop_area((*loops)[loop_index]) > 0.0) !=
		should_be_counterclockwise)
	    std::reverse((*loops)[loop_index].begin(),
		(*loops)[loop_index].end());
    }
    return !loops->empty() && *maximum_radius > model_tolerance;
}


static int
angular_segments(fastf_t sweep, fastf_t maximum_radius,
    fastf_t distance_tolerance, const struct bg_tess_tol *ttol)
{
    fastf_t delta = M_PI_2;
    if (distance_tolerance > 0.0 && distance_tolerance < maximum_radius)
	delta = std::min(delta, 2.0 * acos(std::max(-1.0,
	    1.0 - distance_tolerance / maximum_radius)));
    if (ttol->rel > 0.0 && ttol->rel < 1.0)
	delta = std::min(delta, 2.0 * acos(1.0 - ttol->rel));
    if (ttol->norm > 0.0)
	delta = std::min(delta, 2.0 * ttol->norm);
    if (!(delta > 0.0) || !std::isfinite(delta))
	return -1;
    const double requested = ceil(fabs(sweep) / delta);
    if (requested > (double)MAX_REVOLVE_TESS_SEGMENTS)
	return -1;
    return std::max(fabs(sweep) >= M_2PI ? 3 : 1, (int)requested);
}


static void
append_triangle(std::vector<int> *faces, int first, int second, int third,
    bool reverse)
{
    if (first == second || second == third || third == first)
	return;
    faces->push_back(first);
    faces->push_back(reverse ? third : second);
    faces->push_back(reverse ? second : third);
}


extern "C" int
rt_revolve_tess(struct nmgregion **region, struct model *model,
    struct rt_db_internal *ip, const struct bg_tess_tol *ttol,
    const struct bn_tol *tol)
{
    if (!region || !model || !ip || !ttol || !tol)
	return -1;
    RT_CK_DB_INTERNAL(ip);
    struct rt_revolve_internal *revolve =
	(struct rt_revolve_internal *)ip->idb_ptr;
    RT_REVOLVE_CK_MAGIC(revolve);
    if (!revolve->skt || !revolve->skt->curve.count ||
	!revolve->skt->vert_count || !revolve->skt->verts ||
	!std::isfinite(revolve->ang) || ZERO(revolve->ang) ||
	!std::isfinite(revolve->v3d[X]) ||
	!std::isfinite(revolve->v3d[Y]) ||
	!std::isfinite(revolve->v3d[Z]) ||
	!std::isfinite(revolve->axis3d[X]) ||
	!std::isfinite(revolve->axis3d[Y]) ||
	!std::isfinite(revolve->axis3d[Z]) ||
	!std::isfinite(revolve->r[X]) || !std::isfinite(revolve->r[Y]) ||
	!std::isfinite(revolve->r[Z]))
	return -1;
    RT_SKETCH_CK_MAGIC(revolve->skt);
    for (size_t i = 0; i < revolve->skt->vert_count; ++i)
	if (!std::isfinite(revolve->skt->verts[i][X]) ||
	    !std::isfinite(revolve->skt->verts[i][Y]))
	    return -1;
    if (rt_check_curve(&revolve->skt->curve, revolve->skt, 0))
	return -1;

    vect_t axis;
    vect_t radial;
    vect_t angular;
    VMOVE(axis, revolve->axis3d);
    if (MAGNITUDE(axis) <= RT_LEN_TOL)
	return -1;
    VUNITIZE(axis);
    VCROSS(angular, axis, revolve->r);
    if (MAGNITUDE(angular) <= RT_LEN_TOL)
	return -1;
    VUNITIZE(angular);
    VCROSS(radial, angular, axis);
    VUNITIZE(radial);

    std::vector<profile_loop> loops;
    size_t outer_loop = 0;
    fastf_t distance_tolerance = 0.0;
    fastf_t maximum_radius = 0.0;
    if (!sample_profile(revolve, ttol, tol, &loops, &outer_loop,
	    &distance_tolerance, &maximum_radius))
	return -1;

    std::vector<profile_point> profile_points;
    std::vector<std::vector<int> > loop_indices;
    for (const profile_loop &loop : loops) {
	loop_indices.emplace_back();
	for (const profile_point &point : loop) {
	    loop_indices.back().push_back((int)profile_points.size());
	    profile_points.push_back(point);
	}
    }
    std::vector<const int *> hole_pointers;
    std::vector<size_t> hole_sizes;
    for (size_t i = 0; i < loop_indices.size(); ++i) {
	if (i == outer_loop)
	    continue;
	hole_pointers.push_back(loop_indices[i].data());
	hole_sizes.push_back(loop_indices[i].size());
    }
    int *cap_faces = nullptr;
    int cap_face_count = 0;
    point2d_t *triangulated_points = nullptr;
    int triangulated_point_count = 0;
    struct bg_triangulation_report report = {
	BG_TRIANGULATION_OK, -1, {0}
    };
    if (bg_nested_poly_triangulate_strict(&cap_faces, &cap_face_count,
	    &triangulated_points, &triangulated_point_count,
	    loop_indices[outer_loop].data(), loop_indices[outer_loop].size(),
	    hole_pointers.empty() ? nullptr : hole_pointers.data(),
	    hole_sizes.empty() ? nullptr : hole_sizes.data(),
	    hole_pointers.size(), nullptr, 0, nullptr, 0,
	    reinterpret_cast<const point2d_t *>(profile_points.data()),
	    profile_points.size(), &report) || cap_face_count <= 0 ||
	triangulated_point_count != (int)profile_points.size()) {
	bu_log("rt_revolve_tess: profile triangulation failed: %s\n",
	    report.message);
	bu_free(cap_faces, "REVOLVE cap faces");
	return -1;
    }

    const bool full_revolution = fabs(revolve->ang) >= M_2PI;
    const fastf_t sweep = full_revolution ?
	(revolve->ang < 0.0 ? -M_2PI : M_2PI) : revolve->ang;
    const fastf_t model_tolerance = tol->dist > 0.0 ?
	tol->dist : RT_LEN_TOL;
    if (!full_revolution && fabs(sweep) <=
	    model_tolerance / maximum_radius) {
	bu_free(cap_faces, "REVOLVE cap faces");
	return -1;
    }
    const int segment_count = angular_segments(sweep, maximum_radius,
	distance_tolerance, ttol);
    if (segment_count < 1) {
	bu_free(cap_faces, "REVOLVE cap faces");
	return -1;
    }
    const int ring_count = full_revolution ? segment_count :
	segment_count + 1;
    if (profile_points.size() > MAX_REVOLVE_TESS_VERTICES /
	    (size_t)ring_count) {
	bu_free(cap_faces, "REVOLVE cap faces");
	return -1;
    }
    std::vector<ON_3dPoint> vertices;
    std::vector<std::vector<int> > grid((size_t)ring_count,
	std::vector<int>(profile_points.size(), -1));
    const fastf_t axis_tolerance = model_tolerance;
    for (size_t point_index = 0; point_index < profile_points.size();
	    ++point_index) {
	const fastf_t profile_radius =
	    fabs(profile_points[point_index][X]) <= axis_tolerance ?
	    0.0 : profile_points[point_index][X];
	const int point_rings = ZERO(profile_radius) ? 1 : ring_count;
	for (int ring = 0; ring < point_rings; ++ring) {
	    const fastf_t angle = sweep * ring / segment_count;
	    const fastf_t cosine = cos(angle);
	    const fastf_t sine = sin(angle);
	    ON_3dPoint point(revolve->v3d);
	    point += profile_points[point_index][Y] * ON_3dVector(axis);
	    point += profile_radius * (cosine * ON_3dVector(radial) +
		sine * ON_3dVector(angular));
	    if (!point.IsValid()) {
		bu_free(cap_faces, "REVOLVE cap faces");
		return -1;
	    }
	    grid[(size_t)ring][point_index] = (int)vertices.size();
	    vertices.push_back(point);
	}
	if (ZERO(profile_radius))
	    for (int ring = 1; ring < ring_count; ++ring)
		grid[(size_t)ring][point_index] = grid[0][point_index];
    }

    std::vector<int> faces;
    const bool reverse_sides = sweep < 0.0;
    /* Sweep each ordered profile edge through adjacent angular rings.  Axis
     * vertices are shared across all rings, so radial profile edges produce
     * triangle fans rather than degenerate quads. */
    for (const std::vector<int> &loop : loop_indices) {
	for (size_t edge = 0; edge < loop.size(); ++edge) {
	    const int first_profile = loop[edge];
	    const int second_profile = loop[(edge + 1) % loop.size()];
	    for (int segment = 0; segment < segment_count; ++segment) {
		const int next_ring = full_revolution ?
		    (segment + 1) % ring_count : segment + 1;
		const int first = grid[(size_t)segment][first_profile];
		const int next_first = grid[(size_t)next_ring][first_profile];
		const int second = grid[(size_t)segment][second_profile];
		const int next_second = grid[(size_t)next_ring][second_profile];
		append_triangle(&faces, first, next_first, next_second,
		    reverse_sides);
		append_triangle(&faces, first, next_second, second,
		    reverse_sides);
	    }
	}
    }
    if (!full_revolution) {
	/* libbg returns consistently oriented profile triangles.  The start and
	 * end caps use opposite senses, with both senses exchanged for a negative
	 * sweep. */
	for (int face = 0; face < cap_face_count; ++face) {
	    int indices[3] = {
		cap_faces[3 * face], cap_faces[3 * face + 1],
		cap_faces[3 * face + 2]
	    };
	    if (bg_orient2d(profile_points[(size_t)indices[0]].data(),
		    profile_points[(size_t)indices[1]].data(),
		    profile_points[(size_t)indices[2]].data()) < 0)
		std::swap(indices[1], indices[2]);
	    append_triangle(&faces, grid[0][indices[0]],
		grid[0][indices[1]], grid[0][indices[2]], sweep < 0.0);
	    append_triangle(&faces, grid.back()[indices[0]],
		grid.back()[indices[1]], grid.back()[indices[2]], sweep > 0.0);
	}
    }
    bu_free(cap_faces, "REVOLVE cap faces");

    if (vertices.empty() || faces.empty())
	return -1;
    fastf_t signed_volume = 0.0;
    const ON_3dPoint volume_origin = vertices.front();
    for (size_t face = 0; face < faces.size(); face += 3) {
	const ON_3dVector first = vertices[(size_t)faces[face]] - volume_origin;
	const ON_3dVector second =
	    vertices[(size_t)faces[face + 1]] - volume_origin;
	const ON_3dVector third =
	    vertices[(size_t)faces[face + 2]] - volume_origin;
	signed_volume += first * ON_CrossProduct(second, third);
    }
    if (signed_volume < 0.0)
	for (size_t face = 0; face < faces.size(); face += 3)
	    std::swap(faces[face + 1], faces[face + 2]);

    struct rt_bot_internal *bot;
    BU_ALLOC(bot, struct rt_bot_internal);
    bot->magic = RT_BOT_INTERNAL_MAGIC;
    bot->mode = RT_BOT_SOLID;
    bot->orientation = RT_BOT_CCW;
    bot->num_vertices = vertices.size();
    bot->num_faces = faces.size() / 3;
    bot->vertices = (fastf_t *)bu_malloc(3 * vertices.size() *
	sizeof(fastf_t), "REVOLVE tessellation vertices");
    bot->faces = (int *)bu_malloc(faces.size() * sizeof(int),
	"REVOLVE tessellation faces");
    for (size_t i = 0; i < vertices.size(); ++i) {
	bot->vertices[3 * i] = vertices[i].x;
	bot->vertices[3 * i + 1] = vertices[i].y;
	bot->vertices[3 * i + 2] = vertices[i].z;
    }
    std::copy(faces.begin(), faces.end(), bot->faces);
    if (bg_trimesh_solid2((int)bot->num_vertices, (int)bot->num_faces,
	    bot->vertices, bot->faces, nullptr)) {
	rt_bot_internal_free(bot);
	bu_free(bot, "REVOLVE tessellation BoT");
	return -1;
    }

    struct rt_db_internal bot_db;
    RT_DB_INTERNAL_INIT(&bot_db);
    bot_db.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    bot_db.idb_type = ID_BOT;
    bot_db.idb_meth = &OBJ[ID_BOT];
    bot_db.idb_ptr = bot;
    const int result = rt_bot_tess(region, model, &bot_db, ttol, tol);
    rt_db_free_internal(&bot_db);
    return result;
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
