/*           R E S I D U A L . C P P
 * BRL-CAD
 *
 * Copyright (c) 2019-2026 United States Government as represented by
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

#include "common.h"

#include <limits>
#include <queue>

#include "bu/log.h"
#include "bu/malloc.h"
#include "brep/assembly.h"
#include "brep/boolean.h"
#include "brep/intersect.h"
#include "brep/pullback.h"
#include "brep/util.h"

#include "recognition_private.h"

using brep_csg::make_partition_solid;
using brep_csg::projected_edge_bounds;

typedef std::vector<std::pair<int, bool>> boundary_cycle;

static bool
cap_edge_reversed(const ON_BrepEdge &edge, bool oriented)
{
    const ON_BrepTrim &trim = *edge.Trim(0);
    return trim.m_bRev3d == (oriented && trim.Face()->m_bRev);
}

static bool
naked_boundary_cycles(ON_Brep &brep, std::vector<boundary_cycle> &cycles,
    bool oriented = false)
{
    std::set<int> remaining;
    std::map<int, int> edge_from_vertex;
    for (int edge_index = 0; edge_index < brep.m_E.Count(); ++edge_index) {
	const ON_BrepEdge &edge = brep.m_E[edge_index];
	if (edge.TrimCount() != 1)
	    continue;
	const bool reverse = cap_edge_reversed(edge, oriented);
	const int start_vertex = edge.m_vi[reverse ? 1 : 0];
	if (start_vertex < 0 || edge_from_vertex.find(start_vertex) !=
		edge_from_vertex.end())
	    return false;
	remaining.insert(edge_index);
	edge_from_vertex[start_vertex] = edge_index;
    }

    while (remaining.empty() == false) {
	boundary_cycle cycle;
	const int first_edge = *remaining.begin();
	int edge_index = first_edge;
	int first_vertex = -1;
	bool closed = false;
	while (remaining.erase(edge_index)) {
	    const ON_BrepEdge &edge = brep.m_E[edge_index];
	    const bool reverse = cap_edge_reversed(edge, oriented);
	    const int start_vertex = edge.m_vi[reverse ? 1 : 0];
	    const int end_vertex = edge.m_vi[reverse ? 0 : 1];
	    if (cycle.empty())
		first_vertex = start_vertex;
	    cycle.push_back(std::make_pair(edge_index, reverse));
	    if (end_vertex == first_vertex) {
		closed = true;
		break;
	    }
	    const std::map<int, int>::const_iterator next =
		edge_from_vertex.find(end_vertex);
	    if (next == edge_from_vertex.end())
		return false;
	    edge_index = next->second;
	}
	if (cycle.empty() == false && closed)
	    cycles.push_back(cycle);
	else
	    return false;
    }
    return cycles.empty() == false;
}


static bool
boundary_plane(ON_Plane &plane, const ON_Brep &brep,
    const boundary_cycle &cycle)
{
    std::vector<ON_3dPoint> points;
    for (const std::pair<int, bool> &step : cycle) {
	const ON_BrepEdge &edge = brep.m_E[step.first];
	const ON_Interval domain = edge.Domain();
	points.push_back(edge.PointAt(domain.ParameterAt(step.second ? 1.0 : 0.0)));
	points.push_back(edge.PointAt(domain.Mid()));
    }
    if (points.size() < 3)
	return false;

    const ON_3dPoint origin = points[0];
    size_t second = 1;
    while (second < points.size() &&
	points[second].DistanceTo(origin) <= BREP_PLANAR_TOL)
	second++;
    if (second == points.size())
	return false;
    size_t third = second + 1;
    const ON_3dVector first_direction = points[second] - origin;
    while (third < points.size()) {
	const ON_3dVector normal = ON_CrossProduct(first_direction,
	    points[third] - origin);
	if (normal.Length() > BREP_PLANAR_TOL * first_direction.Length())
	    break;
	third++;
    }
    if (third == points.size() ||
	plane.CreateFromPoints(origin, points[second], points[third]) == false)
	return false;
    for (const std::pair<int, bool> &step : cycle) {
	if (brep.m_E[step.first].EdgeCurveOf()->IsInPlane(plane,
		BREP_PLANAR_TOL) == false)
	    return false;
    }
    return true;
}


static int
append_planar_boundary_cap(ON_Brep &brep, const boundary_cycle &cycle,
    const ON_Plane *cut_plane = nullptr, ON_BoundingBox *cap_bounds = nullptr)
{
    ON_Plane plane;
    if (cut_plane)
	plane = *cut_plane;
    else if (!boundary_plane(plane, brep, cycle))
	return 1;

    ON_Xform to_plane = ON_Xform::IdentityTransformation;
    for (int axis = 0; axis < 3; ++axis) {
	to_plane[0][axis] = plane.xaxis[axis];
	to_plane[1][axis] = plane.yaxis[axis];
	to_plane[2][axis] = plane.zaxis[axis];
    }
    to_plane[0][3] = -(plane.xaxis * plane.origin);
    to_plane[1][3] = -(plane.yaxis * plane.origin);
    to_plane[2][3] = -(plane.zaxis * plane.origin);

    std::vector<ON_Curve *> curves;
    ON_BoundingBox bounds;
    for (const std::pair<int, bool> &step : cycle) {
	ON_Curve *curve = brep.m_E[step.first].DuplicateCurve();
	int failure = (curve == NULL) ? 2 : 0;
	if (failure == 0 && step.second && curve->Reverse() == false) failure = 3;
	if (failure == 0 && curve->Transform(to_plane) == false) failure = 4;
	if (failure == 0 && curve->ChangeDimension(2) == false) failure = 5;
	if (failure == 0 &&
	    curve->GetBoundingBox(bounds, bounds.IsValid()) == false) failure = 6;
	if (failure) {
	    delete curve;
	    for (ON_Curve *owned_curve : curves)
		delete owned_curve;
	    return failure;
	}
	curves.push_back(curve);
    }

    ON_PlaneSurface *surface = new ON_PlaneSurface(plane);
    for (int axis = 0; axis < 2; ++axis) {
	const double minimum = bounds.m_min[axis] - BREP_PLANAR_TOL;
	const double maximum = bounds.m_max[axis] + BREP_PLANAR_TOL;
	if (surface->SetDomain(axis, minimum, maximum) == false ||
	    surface->SetExtents(axis, surface->Domain(axis)) == false) {
	    delete surface;
	    for (ON_Curve *owned_curve : curves)
		delete owned_curve;
	    return 7;
	}
    }
    ON_BrepFace &face = brep.NewFace(brep.AddSurface(surface));
    ON_BrepLoop &loop = brep.NewLoop(ON_BrepLoop::outer, face);
    for (size_t step_index = 0; step_index < cycle.size(); ++step_index) {
	const std::pair<int, bool> &step = cycle[step_index];
	ON_BrepTrim &trim = brep.NewTrim(brep.m_E[step.first], step.second,
	    loop, brep.AddTrimCurve(curves[step_index]));
	trim.m_tolerance[0] = BREP_PLANAR_TOL;
	trim.m_tolerance[1] = BREP_PLANAR_TOL;
    }
    brep.SetTrimIsoFlags(loop);
    if (cap_bounds)
	*cap_bounds = bounds;
    return 0;
}


static ON_3dPoint
trim_point_at(const ON_BrepTrim &trim, double fraction)
{
    const ON_BrepEdge *edge = trim.Edge();
    const double edge_fraction = trim.m_bRev3d ? 1.0 - fraction : fraction;
    return edge->PointAt(edge->Domain().ParameterAt(edge_fraction));
}


template <typename Evaluate>
static bool
curve_plane_crossing(const Evaluate &evaluate, bool from_start,
    const ON_Plane &plane, double &fraction)
{
    const int crossing_samples = 64;
    const int bisection_iterations = 64;

    double previous_fraction = from_start ? 0.0 : 1.0;
    double previous_distance = plane.DistanceTo(evaluate(previous_fraction));
    for (int sample = 1; sample <= crossing_samples; ++sample) {
	const double step = (double)sample / crossing_samples;
	const double current_fraction = from_start ? step : 1.0 - step;
	const double current_distance = plane.DistanceTo(evaluate(current_fraction));
	if (NEAR_ZERO(previous_distance, ON_ZERO_TOLERANCE)) {
	    fraction = previous_fraction;
	    return true;
	}
	if (NEAR_ZERO(current_distance, ON_ZERO_TOLERANCE) ||
		previous_distance * current_distance < 0.0) {
	    double first = previous_fraction;
	    double second = current_fraction;
	    double first_distance = previous_distance;
	    for (int iteration = 0; iteration < bisection_iterations;
		    ++iteration) {
		const double middle = 0.5 * (first + second);
		const double middle_distance = plane.DistanceTo(evaluate(middle));
		if (NEAR_ZERO(middle_distance, ON_ZERO_TOLERANCE)) {
		    first = middle;
		    second = middle;
		    break;
		}
		if (first_distance * middle_distance <= 0.0) {
		    second = middle;
		} else {
		    first = middle;
		    first_distance = middle_distance;
		}
	    }
	    fraction = 0.5 * (first + second);
	    return true;
	}
	previous_fraction = current_fraction;
	previous_distance = current_distance;
    }
    return false;
}


struct collar_crossing {
    double edge_fraction;
    double trim_fraction;
    ON_3dPoint point;
    ON_2dPoint uv;
};


static bool
trim_plane_crossing(const ON_BrepTrim &trim, bool from_start,
    const ON_Plane &plane, struct collar_crossing &crossing)
{
    const ON_Surface *surface = trim.Face()->SurfaceOf();
    if (!trim.Edge() || !surface)
	return false;
    const auto edge_point = [&trim](double fraction) {
	return trim_point_at(trim, fraction);
    };
    const auto trim_point = [&trim, surface](double fraction) {
	const ON_3dPoint uv = trim.PointAt(trim.Domain().ParameterAt(fraction));
	return surface->PointAt(uv.x, uv.y);
    };
    if (!curve_plane_crossing(edge_point, from_start, plane, crossing.edge_fraction) ||
	    !curve_plane_crossing(trim_point, from_start, plane, crossing.trim_fraction))
	return false;
    crossing.point = edge_point(crossing.edge_fraction);
    const ON_3dPoint uv = trim.PointAt(trim.Domain().ParameterAt(crossing.trim_fraction));
    crossing.uv.Set(uv.x, uv.y);
    return crossing.point.DistanceTo(surface->PointAt(uv.x, uv.y)) <= brep_support_tol;
}


static ON_Curve *
trim_curve_segment(const ON_Curve &source, double first_fraction,
    double second_fraction)
{
    ON_Curve *curve = source.DuplicateCurve();
    if (!curve)
	return NULL;
    const ON_Interval domain = curve->Domain();
    const bool reverse = second_fraction < first_fraction;
    const ON_Interval segment(domain.ParameterAt(std::min(first_fraction,
	second_fraction)), domain.ParameterAt(std::max(first_fraction,
	second_fraction)));
    if (!curve->Trim(segment) || (reverse && !curve->Reverse())) {
	delete curve;
	return NULL;
    }
    return curve;
}


static ON_Curve *
trim_edge_segment(const ON_BrepTrim &trim, double first_fraction,
    double second_fraction)
{
    const ON_BrepEdge *edge = trim.Edge();
    if (!edge)
	return NULL;
    const double first_edge_fraction = trim.m_bRev3d ?
	1.0 - first_fraction : first_fraction;
    const double second_edge_fraction = trim.m_bRev3d ?
	1.0 - second_fraction : second_fraction;
    return trim_curve_segment(*edge, first_edge_fraction,
	second_edge_fraction);
}


static bool
plane_surface_for_face(ON_PlaneSurface &plane_surface,
    const ON_BrepFace &face)
{
    const double domain_margin_fraction = 0.05;
    const ON_BoundingBox bounds = face.BoundingBox();
    if (!bounds.IsValid())
	return false;
    const ON_3dPoint corners[8] = {
	ON_3dPoint(bounds.m_min.x, bounds.m_min.y, bounds.m_min.z),
	ON_3dPoint(bounds.m_max.x, bounds.m_min.y, bounds.m_min.z),
	ON_3dPoint(bounds.m_max.x, bounds.m_max.y, bounds.m_min.z),
	ON_3dPoint(bounds.m_min.x, bounds.m_max.y, bounds.m_min.z),
	ON_3dPoint(bounds.m_min.x, bounds.m_min.y, bounds.m_max.z),
	ON_3dPoint(bounds.m_max.x, bounds.m_min.y, bounds.m_max.z),
	ON_3dPoint(bounds.m_max.x, bounds.m_max.y, bounds.m_max.z),
	ON_3dPoint(bounds.m_min.x, bounds.m_max.y, bounds.m_max.z)
    };
    ON_BoundingBox plane_bounds;
    for (const ON_3dPoint &corner : corners) {
	const ON_3dVector offset = corner - plane_surface.m_plane.Origin();
	plane_bounds.Set(ON_3dPoint(offset * plane_surface.m_plane.Xaxis(),
	    offset * plane_surface.m_plane.Yaxis(), 0.0),
	    plane_bounds.IsValid());
    }
    const double margin = std::max(bounds.Diagonal().Length() *
	domain_margin_fraction, 4.0 * BREP_PLANAR_TOL);
    for (int direction = 0; direction < 2; ++direction) {
	const ON_Interval domain(plane_bounds.m_min[direction] - margin,
	    plane_bounds.m_max[direction] + margin);
	if (!plane_surface.SetDomain(direction, domain.Min(), domain.Max()) ||
		!plane_surface.SetExtents(direction, domain))
	    return false;
    }
    return true;
}


static bool
curve_closest_parameter(const ON_Curve &curve, const ON_3dPoint &point,
    double &parameter)
{
    ON_NurbsCurve nurbs;
    if (!curve.GetNurbForm(nurbs))
	return false;
    const ON_Interval domain = nurbs.Domain();
    return ON_NurbsCurve_GetClosestPoint(&parameter, &nurbs, point, 0.0,
	&domain);
}


static bool
affine_planar_surface_uv(const ON_Surface &surface, const ON_3dPoint &point,
    ON_2dPoint &uv)
{
    const double samples[3] = {0.25, 0.5, 0.75};
    if (!surface.IsPlanar(NULL, BREP_PLANAR_TOL))
	return false;
    const ON_Interval u_domain = surface.Domain(0);
    const ON_Interval v_domain = surface.Domain(1);
    const ON_3dPoint origin = surface.PointAt(u_domain.Min(),
	v_domain.Min());
    const ON_3dVector u_vector = surface.PointAt(u_domain.Max(),
	v_domain.Min()) - origin;
    const ON_3dVector v_vector = surface.PointAt(u_domain.Min(),
	v_domain.Max()) - origin;
    for (double u_fraction : samples) {
	for (double v_fraction : samples) {
	    const ON_3dPoint expected = origin + u_fraction * u_vector +
		v_fraction * v_vector;
	    const ON_3dPoint evaluated = surface.PointAt(
		u_domain.ParameterAt(u_fraction),
		v_domain.ParameterAt(v_fraction));
	    if (expected.DistanceTo(evaluated) > BREP_PLANAR_TOL)
		return false;
	}
    }

    const double uu = u_vector * u_vector;
    const double uv_product = u_vector * v_vector;
    const double vv = v_vector * v_vector;
    const double determinant = uu * vv - uv_product * uv_product;
    if (determinant <= ON_ZERO_TOLERANCE * uu * vv)
	return false;
    const ON_3dVector offset = point - origin;
    const double up = offset * u_vector;
    const double vp = offset * v_vector;
    const double u_fraction = (up * vv - vp * uv_product) / determinant;
    const double v_fraction = (vp * uu - up * uv_product) / determinant;
    uv.Set(u_domain.ParameterAt(u_fraction),
	v_domain.ParameterAt(v_fraction));
    return surface.PointAt(uv.x, uv.y).DistanceTo(point) <=
	4.0 * BREP_PLANAR_TOL;
}


static bool
support_plane_curve(ON_Curve **curve3d, ON_Curve **curve2d,
    const ON_BrepFace &face, const ON_Plane &plane,
    const ON_3dPoint &start, const ON_3dPoint &end)
{
    *curve3d = NULL;
    *curve2d = NULL;
    ON_2dPoint start_uv;
    ON_2dPoint end_uv;
    if (affine_planar_surface_uv(*face.SurfaceOf(), start, start_uv) &&
	    affine_planar_surface_uv(*face.SurfaceOf(), end, end_uv)) {
	*curve3d = new ON_LineCurve(start, end);
	*curve2d = new ON_LineCurve(start_uv, end_uv);
	return true;
    }
    if (face.SurfaceOf()->IsPlanar(NULL, BREP_PLANAR_TOL)) {
	std::unique_ptr<ON_Curve> line(new ON_LineCurve(start, end));
	ON_Curve *pullback = brlcad::pullback_curve(
	    const_cast<ON_BrepFace *>(&face), line.get(), NULL,
	    BREP_PLANAR_TOL);
	if (!pullback)
	    return false;
	*curve3d = line.release();
	*curve2d = pullback;
	return true;
    }

    ON_PlaneSurface plane_surface(plane);
    if (!plane_surface_for_face(plane_surface, face))
	return false;

    ON_ClassArray<ON_SSX_EVENT> events;
    if (ON_Intersect(face.SurfaceOf(), &plane_surface, events,
	    BREP_PLANAR_TOL, 2.0 * BREP_PLANAR_TOL,
	    BREP_PLANAR_TOL) <= 0)
	return false;

    double best_error = DBL_MAX;
    for (int event_index = 0; event_index < events.Count(); ++event_index) {
	const ON_SSX_EVENT &event = events[event_index];
	if (!event.m_curve3d || !event.m_curveA)
	    continue;
	double start_parameter = 0.0;
	double end_parameter = 0.0;
	if (!curve_closest_parameter(*event.m_curve3d, start,
		start_parameter) ||
		!curve_closest_parameter(*event.m_curve3d, end, end_parameter))
	    continue;
	const double error = event.m_curve3d->PointAt(start_parameter).DistanceTo(
	    start) + event.m_curve3d->PointAt(end_parameter).DistanceTo(end);
	if (error >= best_error)
	    continue;
	const ON_Interval curve_domain = event.m_curve3d->Domain();
	const double start_fraction = curve_domain.NormalizedParameterAt(
	    start_parameter);
	const double end_fraction = curve_domain.NormalizedParameterAt(
	    end_parameter);
	ON_Curve *candidate3d = trim_curve_segment(*event.m_curve3d,
	    start_fraction, end_fraction);
	ON_Curve *candidate2d = trim_curve_segment(*event.m_curveA,
	    start_fraction, end_fraction);
	if (!candidate3d || !candidate2d) {
	    delete candidate3d;
	    delete candidate2d;
	    continue;
	}
	delete *curve3d;
	delete *curve2d;
	*curve3d = candidate3d;
	*curve2d = candidate2d;
	best_error = error;
    }
    if (!*curve3d || best_error > 8.0 * BREP_PLANAR_TOL) {
	delete *curve3d;
	delete *curve2d;
	*curve3d = NULL;
	*curve2d = NULL;
	return false;
    }
    return true;
}


static bool
append_face_edge(ON_Brep &brep, ON_BrepLoop &loop, ON_BrepVertex &start,
    ON_BrepVertex &end, ON_Curve *curve3d, ON_Curve *curve2d,
    const ON_Surface &surface, double tolerance = BREP_PLANAR_TOL)
{
    if (!curve3d || !curve2d) {
	delete curve3d;
	delete curve2d;
	return false;
    }
    ON_BrepEdge &edge = brep.NewEdge(start, end, brep.AddEdgeCurve(curve3d),
	NULL, tolerance);
    ON_BrepTrim &trim = brep.NewTrim(edge, false, loop,
	brep.AddTrimCurve(curve2d));
    trim.m_type = ON_BrepTrim::boundary;
    trim.m_iso = surface.IsIsoparametric(*trim.TrimCurveOf());
    trim.m_tolerance[0] = tolerance;
    trim.m_tolerance[1] = tolerance;
    return true;
}


using partition_segment = std::pair<std::unique_ptr<ON_Curve>, std::unique_ptr<ON_Curve>>;

struct partition_piece {
    int discarded_by;
    partition_segment curves;
    ON_2dPoint start;
    ON_2dPoint end;
};


template <typename Evaluate>
static std::vector<double>
partition_crossings(const Evaluate &evaluate, const ON_Plane &plane)
{
    constexpr int samples = 64;
    std::vector<double> hits;
    double lower = 0.0;
    double lower_distance = plane.DistanceTo(evaluate(lower));
    for (int sample = 1; sample <= samples; ++sample) {
	const double upper = double(sample) / samples;
	const double upper_distance = plane.DistanceTo(evaluate(upper));
	if (lower_distance * upper_distance < 0.0) {
	    double hit;
	    const auto interval = [&](double fraction) {
		return evaluate(lower + fraction * (upper - lower));
	    };
	    if (curve_plane_crossing(interval, true, plane, hit))
		hits.push_back(lower + hit * (upper - lower));
	} else if (sample < samples && fabs(upper_distance) <= ON_ZERO_TOLERANCE) {
	    hits.push_back(upper);
	}
	lower = upper;
	lower_distance = upper_distance;
    }
    return hits;
}


static bool
partition_trim(std::vector<struct partition_piece> &pieces,
    const ON_BrepTrim &trim, const ON_Surface &surface, const std::vector<ON_Plane> &cuts)
{
    if (!trim.Edge())
	return false;
    const auto uv = [&trim](double fraction) {
	const ON_3dPoint point = trim.PointAt(trim.Domain().ParameterAt(fraction));
	return ON_2dPoint(point.x, point.y);
    };
    const auto model_trim = [&](double fraction) {
	const ON_2dPoint point = uv(fraction);
	return surface.PointAt(point.x, point.y);
    };
    const auto edge = [&trim](double fraction) { return trim_point_at(trim, fraction); };
    std::vector<std::pair<double, double>> breaks = {{0.0, 0.0}, {1.0, 1.0}};
    for (const auto &plane : cuts) {
	const auto trim_hits = partition_crossings(model_trim, plane);
	const auto edge_hits = partition_crossings(edge, plane);
	if (trim_hits.size() != edge_hits.size())
	    return false;
	for (size_t hit = 0; hit < trim_hits.size(); ++hit) {
	    if (model_trim(trim_hits[hit]).DistanceTo(edge(edge_hits[hit])) > brep_support_tol)
		return false;
	    breaks.emplace_back(trim_hits[hit], edge_hits[hit]);
	}
    }
    std::sort(breaks.begin(), breaks.end());
    for (size_t index = 1; index < breaks.size(); ++index) {
	const auto &start = breaks[index - 1];
	const auto &end = breaks[index];
	if (end.first <= start.first || end.second <= start.second)
	    return false;
	const ON_3dPoint midpoint = model_trim(0.5 * (start.first + end.first));
	int discarded = -1;
	for (size_t cut = 0; cut < cuts.size(); ++cut) {
	    if (cuts[cut].DistanceTo(midpoint) >= 0.0)
		continue;
	    if (discarded >= 0)
		return false;
	    discarded = static_cast<int>(cut);
	}
	partition_piece piece{discarded, {}, uv(start.first), uv(end.first)};
	if (discarded < 0) {
	    piece.curves.first.reset(trim_edge_segment(trim, start.second, end.second));
	    piece.curves.second.reset(trim_curve_segment(trim, start.first, end.first));
	    if (!piece.curves.first || !piece.curves.second)
		return false;
	}
	pieces.push_back(std::move(piece));
    }
    return true;
}


bool
csg_isoparametric_plane_section(ON_Curve **curve3d, ON_Curve **curve2d,
    const ON_Surface &surface, const ON_Plane &plane, const ON_2dPoint &start,
    const ON_2dPoint &end)
{
    *curve3d = nullptr;
    *curve2d = nullptr;
    constexpr double section_tol = brep_support_tol / 10.0;
    for (int varying = 0; varying < 2; ++varying) {
	const int fixed = 1 - varying;
	const ON_Interval domain = surface.Domain(fixed);
	if (!domain.IsIncreasing() ||
	    fabs(start[fixed] - end[fixed]) > ON_SQRT_EPSILON * domain.Length())
	    continue;
	const ON_Interval span(std::min(start[varying], end[varying]),
	    std::max(start[varying], end[varying]));
	if (!span.IsIncreasing())
	    continue;
	const double parameter = 0.5 * (start[fixed] + end[fixed]);
	std::unique_ptr<ON_Curve> section(surface.IsoCurve(varying, parameter));
	ON_NurbsCurve nurbs;
	if (!section || !section->Domain().Includes(span) || !section->Trim(span) ||
	    !section->GetNurbForm(nurbs))
	    continue;
	bool planar = true;
	for (int cv = 0; cv < nurbs.CVCount(); ++cv) {
	    ON_3dPoint point;
	    if (!(nurbs.Weight(cv) > 0.0) || !nurbs.GetCV(cv, point) ||
		fabs(plane.DistanceTo(point)) > section_tol) {
		planar = false;
		break;
	    }
	}
	if (!planar || (end[varying] < start[varying] && !section->Reverse()) ||
	    section->PointAtStart().DistanceTo(surface.PointAt(start.x, start.y)) > section_tol ||
	    section->PointAtEnd().DistanceTo(surface.PointAt(end.x, end.y)) > section_tol)
	    continue;
	ON_2dPoint trim_start = start;
	ON_2dPoint trim_end = end;
	trim_start[fixed] = trim_end[fixed] = parameter;
	*curve2d = new ON_LineCurve(trim_start, trim_end);
	*curve3d = section.release();
	return true;
    }
    return false;
}


static bool
partition_section(partition_segment &segment, const ON_Surface &surface,
    const ON_Plane &plane, const ON_2dPoint &start, const ON_2dPoint &end)
{
    ON_Curve *model = nullptr;
    ON_Curve *trim = nullptr;
    if (csg_cylinder_plane_section(&model, &trim, surface, plane, start, end) ||
	csg_isoparametric_plane_section(&model, &trim, surface, plane, start, end)) {
	segment.first.reset(model);
	segment.second.reset(trim);
	return true;
    }
    constexpr double section_tol = brep_support_tol / 10.0;
    if (!surface.IsPlanar(nullptr, section_tol))
	return false;
    const ON_3dPoint first = surface.PointAt(start.x, start.y);
    const ON_3dPoint last = surface.PointAt(end.x, end.y);
    for (double fraction : {0.0, 0.25, 0.5, 0.75, 1.0}) {
	const ON_2dPoint uv = start + fraction * (end - start);
	const ON_3dPoint expected = first + fraction * (last - first);
	if (fabs(plane.DistanceTo(expected)) > section_tol ||
	    surface.PointAt(uv.x, uv.y).DistanceTo(expected) > section_tol)
	    return false;
    }
    segment.first = std::make_unique<ON_LineCurve>(first, last);
    segment.second = std::make_unique<ON_LineCurve>(start, end);
    return true;
}


static bool
append_partition_loop(ON_Brep &part, const ON_BrepFace &source,
    std::vector<partition_segment> &segments)
{
    const ON_Surface &surface = *source.SurfaceOf();
    ON_Surface *support = surface.Duplicate();
    if (!support)
	return false;
    ON_BrepFace &face = part.NewFace(part.AddSurface(support));
    face.m_bRev = source.m_bRev;
    ON_BrepLoop &loop = part.NewLoop(ON_BrepLoop::outer, face);
    std::vector<int> vertices;
    for (const auto &segment : segments)
	vertices.push_back(part.NewVertex(segment.first->PointAtStart(), brep_support_tol).m_vertex_index);
    for (size_t index = 0; index < segments.size(); ++index) {
	auto &segment = segments[index];
	ON_BrepVertex &end = part.m_V[vertices[(index + 1) % vertices.size()]];
	if (segment.first->PointAtEnd().DistanceTo(end.Point()) > brep_support_tol ||
	    !append_face_edge(part, loop, part.m_V[vertices[index]], end,
		segment.first.release(), segment.second.release(), surface, brep_support_tol))
	    return false;
    }
    part.SetTrimIsoFlags(loop);
    return true;
}


static bool
append_partition_face(ON_Brep &part, const ON_BrepFace &source, const std::vector<ON_Plane> &cuts)
{
    const ON_Surface &surface = *source.SurfaceOf();
    const ON_BrepLoop &outline = *source.OuterLoop();
    std::vector<struct partition_piece> pieces;
    for (int index = 0; index < outline.TrimCount(); ++index) {
	if (!partition_trim(pieces, *outline.Trim(index), surface, cuts))
	    return false;
    }
    const size_t count = pieces.size();
    struct crossing {
	size_t piece;
	bool entering;
	double station = 0.0;
    };
    std::vector<std::vector<crossing>> crossings(cuts.size());
    std::vector<size_t> next(count, count);
    std::vector<partition_segment> sections(count);
    for (size_t index = 0; index < count; ++index) {
	const size_t following = (index + 1) % count;
	const int before = pieces[index].discarded_by;
	const int after = pieces[following].discarded_by;
	if (before < 0 && after < 0)
	    next[index] = following;
	else if (before < 0)
	    crossings[after].push_back({index, false});
	else if (after < 0)
	    crossings[before].push_back({following, true});
	else if (before != after)
	    return false;
    }

    for (size_t cut = 0; cut < cuts.size(); ++cut) {
	auto &boundary = crossings[cut];
	if (boundary.size() % 2)
	    return false;
	if (boundary.size() > 2) {
	    ON_Plane face_plane;
	    if (!surface.IsPlanar(&face_plane, brep_support_tol / 10.0))
		return false;
	    ON_3dVector line = ON_CrossProduct(face_plane.Normal(), cuts[cut].Normal());
	    if (!line.Unitize())
		return false;
	    for (auto &point : boundary) {
		const auto &piece = pieces[point.piece];
		const auto &uv = point.entering ? piece.start : piece.end;
		point.station = surface.PointAt(uv.x, uv.y) * line;
	    }
	    std::sort(boundary.begin(), boundary.end(), [](const auto &left, const auto &right) {
		return left.station < right.station;
	    });
	    for (size_t index = 1; index < boundary.size(); ++index) {
		if (boundary[index].station - boundary[index - 1].station <= brep_support_tol)
		    return false;
	    }
	}
	for (size_t index = 0; index < boundary.size(); index += 2) {
	    const auto &first = boundary[index];
	    const auto &second = boundary[index + 1];
	    if (first.entering == second.entering)
		return false;
	    const size_t entry = first.entering ? first.piece : second.piece;
	    const size_t exit = first.entering ? second.piece : first.piece;
	    next[exit] = entry;
	    if (!partition_section(sections[exit], surface, cuts[cut], pieces[exit].end,
		    pieces[entry].start))
		return false;
	}
    }

    bool appended = false;
    for (size_t start = 0; start < count; ++start) {
	if (!pieces[start].curves.first)
	    continue;
	std::vector<partition_segment> segments;
	size_t index = start;
	do {
	    if (index == count || !pieces[index].curves.first)
		return false;
	    segments.push_back(std::move(pieces[index].curves));
	    if (sections[index].first)
		segments.push_back(std::move(sections[index]));
	    index = next[index];
	} while (index != start);
	if (!append_partition_loop(part, source, segments))
	    return false;
	appended = true;
    }
    return appended;
}


std::unique_ptr<ON_Brep>
brep_csg::make_partition_solid(const ON_Brep &source, const std::set<int> &whole,
    const std::set<int> &clipped, const std::vector<ON_Plane> &cuts,
    struct bu_vls *diagnostics, const char *piece)
{
    const auto reject = [&](const char *reason) -> std::unique_ptr<ON_Brep> {
	if (diagnostics)
	    bu_vls_printf(diagnostics, "Planar partition %s rejected: %s\n", piece, reason);
	return nullptr;
    };
    const std::vector<int> whole_faces(whole.begin(), whole.end());
    std::unique_ptr<ON_Brep> part(whole.empty() ? ON_Brep::New() :
	source.SubBrep(static_cast<int>(whole_faces.size()), whole_faces.data()));
    if (!part)
	return reject("could not copy uncut faces");
    for (int index = part->m_L.Count() - 1; index >= 0; --index) {
	ON_BrepLoop &loop = part->m_L[index];
	if (loop.Face()->OuterLoop() != &loop)
	    part->DeleteLoop(loop, true);
    }
    part->Compact();
    for (int face : clipped) {
	if (!append_partition_face(*part, source.m_F[face], cuts)) {
	    if (diagnostics)
		bu_vls_printf(diagnostics, "Planar partition %s rejected: could not clip source face %d\n",
		    piece, face);
	    return nullptr;
	}
    }
    brep_assembly_result assembly;
    if (!brep_assemble(*part, brep_support_tol, &assembly)) {
	if (diagnostics)
	    bu_vls_printf(diagnostics, "Planar partition %s rejected: assembly error %d (%d naked edges, %d nonmanifold edges)\n%s",
		piece, static_cast<int>(assembly.error), assembly.remaining_naked_edges,
		assembly.nonmanifold_edges, assembly.validation_log.c_str());
	return nullptr;
    }
    std::vector<boundary_cycle> cycles;
    if (!naked_boundary_cycles(*part, cycles, true))
	return reject("naked edges do not form closed cycles");
    if (cycles.size() < cuts.size()) {
	if (diagnostics)
	    bu_vls_printf(diagnostics, "Planar partition %s rejected: found %zu cap cycles for %zu cuts\n",
		piece, cycles.size(), cuts.size());
	return nullptr;
    }
    std::vector<std::vector<ON_BoundingBox>> matched(cuts.size());
    for (const auto &cycle : cycles) {
	size_t cap = cuts.size();
	for (size_t index = 0; index < cuts.size(); ++index) {
	    const bool planar = std::all_of(cycle.begin(), cycle.end(), [&](const auto &step) {
		return part->m_E[step.first].IsInPlane(cuts[index], brep_support_tol);
	    });
	    if (planar) {
		if (cap != cuts.size())
		    return reject("cap cycle matches more than one cutting plane");
		cap = index;
	    }
	}
	if (cap == cuts.size())
	    return reject("cap cycle does not lie on a cutting plane");
	ON_Plane cap_plane = cuts[cap];
	cap_plane.Flip();
	ON_BoundingBox bounds;
	if (append_planar_boundary_cap(*part, cycle, &cap_plane, &bounds))
	    return reject("could not construct planar cap");
	for (const auto &other : matched[cap]) {
	    if (!bounds.IsDisjoint(other))
		return reject("cap cycles on a cutting plane are not separated");
	}
	matched[cap].push_back(bounds);
    }
    if (std::any_of(matched.begin(), matched.end(), [](const auto &caps) { return caps.empty(); }))
	return reject("a cutting plane has no cap cycles");
    part->SetTrimTypeFlags();
    if (!part->IsValid() || !part->IsSolid())
	return reject("capped piece is not a valid solid");
    return part;
}


bool
csg_partition_outer_faces(std::unique_ptr<ON_Brep> &core,
    std::vector<std::unique_ptr<ON_Brep>> &residuals, const ON_Brep &source,
    const std::set<int> &faces, const std::vector<struct csg_face_partition> &partitions,
    struct bu_vls *diagnostics)
{
    if (faces.empty() || partitions.empty())
	return false;
    for (int face : faces) {
	if (face < 0 || face >= source.m_F.Count() || !source.m_F[face].OuterLoop())
	    return false;
    }
    std::set<int> core_faces(faces);
    std::set<int> clipped;
    std::vector<ON_Plane> cuts;
    for (const auto &spec : partitions) {
	if (!spec.plane.IsValid() || spec.cut_faces.empty() || spec.outside_faces.empty())
	    return false;
	for (int face : spec.outside_faces) {
	    if (!core_faces.erase(face))
		return false;
	}
	clipped.insert(spec.cut_faces.begin(), spec.cut_faces.end());
	cuts.push_back(spec.plane);
    }
    for (int face : clipped) {
	if (!core_faces.erase(face))
	    return false;
    }
    std::unique_ptr<ON_Brep> candidate = make_partition_solid(source, core_faces, clipped, cuts,
	diagnostics, "core");
    if (!candidate)
	return false;
    std::vector<std::unique_ptr<ON_Brep>> corners;
    for (const auto &spec : partitions) {
	ON_Plane opposite = spec.plane;
	opposite.Flip();
	auto corner = make_partition_solid(source, spec.outside_faces, spec.cut_faces, {opposite},
	    diagnostics, "residual");
	if (!corner)
	    return false;
	corners.push_back(std::move(corner));
    }
    core = std::move(candidate);
    residuals.swap(corners);
    return true;
}


static bool
outside_window_projection(const ON_BoundingBox &bounds, const ON_BoundingBox &window)
{
    for (int axis = 0; axis < 2; ++axis) {
	if (bounds.Max()[axis] + brep_support_tol < window.Min()[axis] ||
	    bounds.Min()[axis] - brep_support_tol > window.Max()[axis])
	    return true;
    }
    return false;
}


bool
brep_csg::projected_edge_bounds(ON_BoundingBox &bounds, const ON_BrepEdge &edge, const ON_Xform &to_frame)
{
    ON_NurbsCurve curve;
    if (!edge.GetNurbForm(curve) || !curve.Transform(to_frame))
	return false;
    for (int cv = 0; cv < curve.CVCount(); ++cv) {
	if (!(curve.Weight(cv) > 0.0))
	    return false;
    }
    return curve.GetBoundingBox(bounds) && bounds.IsValid();
}


std::unique_ptr<ON_Brep>
csg_projected_face_shell(const ON_Brep &source, int seed, const ON_Plane &frame,
    const ON_BoundingBox &window, struct bu_vls *diagnostics)
{
    const auto reject = [&](const char *reason) -> std::unique_ptr<ON_Brep> {
	if (diagnostics)
	    bu_vls_printf(diagnostics, "Projected shell from face %d rejected: %s\n", seed, reason);
	return nullptr;
    };
    ON_Xform to_frame;
    if (seed < 0 || seed >= source.m_F.Count() || !source.IsSolid() ||
	!frame.IsValid() || !window.IsValid() || !to_frame.ChangeBasis(ON_xy_plane, frame))
	return reject("invalid source, seed or window");

    std::set<int> faces{seed};
    std::set<int> visited_edges;
    std::vector<int> pending{seed};
    while (!pending.empty()) {
	const int face = pending.back();
	pending.pop_back();
	for (int loop_index = 0; loop_index < source.m_F[face].LoopCount(); ++loop_index) {
	    const auto &loop = *source.m_F[face].Loop(loop_index);
	    for (int trim_index = 0; trim_index < loop.TrimCount(); ++trim_index) {
		const auto &trim = *loop.Trim(trim_index);
		if (trim.m_type == ON_BrepTrim::singular)
		    continue;
		const auto *edge = trim.Edge();
		if (!edge || edge->TrimCount() != 2)
		    return reject("source has an unmated edge");
		if (!visited_edges.insert(edge->m_edge_index).second)
		    continue;
		ON_BoundingBox bounds;
		if (!projected_edge_bounds(bounds, *edge, to_frame))
		    return reject("could not bound a source edge");
		if (outside_window_projection(bounds, window))
		    continue;
		for (int side = 0; side < edge->TrimCount(); ++side) {
		    const int neighbor = edge->Trim(side)->Face()->m_face_index;
		    if (faces.insert(neighbor).second)
			pending.push_back(neighbor);
		}
	    }
	}
    }

    const std::vector<int> selected(faces.begin(), faces.end());
    std::unique_ptr<ON_Brep> part(source.SubBrep(static_cast<int>(selected.size()), selected.data()));
    std::vector<boundary_cycle> cycles;
    if (!part || !naked_boundary_cycles(*part, cycles, true) || cycles.size() != 1)
	return reject("selected faces do not have one oriented boundary cycle");

    double station = window.Max().z;
    for (const auto &step : cycles.front()) {
	ON_BoundingBox bounds;
	if (!projected_edge_bounds(bounds, part->m_E[step.first], to_frame) ||
	    !outside_window_projection(bounds, window))
	    return reject("closure wall may meet the window");
	station = std::max(station, bounds.Max().z);
    }
    const ON_Plane cap(frame.origin + (station + 2.0 * brep_support_tol) * frame.zaxis,
	frame.xaxis, frame.yaxis);
    ON_Xform projection;
    projection.PlanarProjection(cap);
    for (const auto &step : cycles.front()) {
	std::unique_ptr<ON_Curve> edge(part->m_E[step.first].DuplicateCurve());
	ON_NurbsCurve original;
	if (!edge || !edge->GetNurbForm(original) || (step.second && !original.Reverse()))
	    return reject("could not copy an oriented boundary curve");
	ON_NurbsCurve projected(original);
	ON_NurbsSurface wall;
	if (!projected.Transform(projection) || !projected.IsValid() ||
	    !wall.CreateRuledSurface(original, projected) || !part->NewFace(wall))
	    return reject("could not build a ruled closure wall");
    }

    part->SetTolerancesBoxesAndFlags(false);
    cycles.clear();
    brep_assembly_result assembly;
    if (!brep_assemble(*part, brep_support_tol, &assembly) || !naked_boundary_cycles(*part, cycles, true) ||
	cycles.size() != 1)
	return reject("walls do not leave one open cap boundary");
    for (const auto &step : cycles.front()) {
	if (!part->m_E[step.first].IsInPlane(cap, brep_support_tol))
	    return reject("a wall edge failed to mate");
    }
    if (append_planar_boundary_cap(*part, cycles.front(), &cap))
	return reject("could not cap the closure walls");
    part->SetTrimTypeFlags();
    if (!part->IsValid() || !part->IsSolid())
	return reject("closed patch is not a valid solid");
    if (part->SolidOrientation() < 0)
	part->Flip();
    return part;
}


static bool
adjacent_loop_trims(const ON_BrepTrim **previous, const ON_BrepTrim **next,
    const ON_BrepTrim &trim)
{
    const ON_BrepLoop *loop = trim.Loop();
    if (!loop || loop->m_type != ON_BrepLoop::outer ||
	    loop->m_ti.Count() < 3)
	return false;
    int trim_offset = -1;
    for (int offset = 0; offset < loop->m_ti.Count(); ++offset)
	if (loop->m_ti[offset] == trim.m_trim_index) {
	    trim_offset = offset;
	    break;
	}
    if (trim_offset < 0)
	return false;
    const int trim_count = loop->m_ti.Count();
    *previous = loop->Trim((trim_offset + trim_count - 1) % trim_count);
    *next = loop->Trim((trim_offset + 1) % trim_count);
    return *previous && *next;
}


static bool
append_analytic_collar_face(ON_Brep &brep, const ON_BrepFace &source_face,
    const std::vector<const ON_BrepTrim *> &boundary, const ON_Plane &backing_plane)
{
    const ON_BrepTrim *previous_trim = NULL;
    const ON_BrepTrim *next_trim = NULL;
    const ON_BrepTrim *unused = NULL;
    if (!adjacent_loop_trims(&previous_trim, &unused, *boundary.front()) ||
	    !adjacent_loop_trims(&unused, &next_trim, *boundary.back()))
	return false;
    const ON_BrepTrim &previous = *previous_trim;
    const ON_BrepTrim &next = *next_trim;
    struct collar_crossing previous_cut, next_cut;
    if (!trim_plane_crossing(previous, false, backing_plane, previous_cut) ||
	    !trim_plane_crossing(next, true, backing_plane, next_cut))
	return false;

    using collar_edge = std::pair<std::unique_ptr<ON_Curve>, std::unique_ptr<ON_Curve>>;
    std::vector<collar_edge> curves;
    const auto append_trim = [&curves](const ON_BrepTrim &trim,
	    double edge_start, double edge_end, double trim_start, double trim_end) {
	curves.emplace_back(trim_edge_segment(trim, edge_start, edge_end),
	    trim_curve_segment(trim, trim_start, trim_end));
	return curves.back().first && curves.back().second;
    };
    if (!append_trim(previous, previous_cut.edge_fraction, 1.0,
	    previous_cut.trim_fraction, 1.0))
	return false;
    for (const ON_BrepTrim *trim : boundary)
	if (!append_trim(*trim, 0.0, 1.0, 0.0, 1.0))
	    return false;
    if (!append_trim(next, 0.0, next_cut.edge_fraction, 0.0,
	    next_cut.trim_fraction))
	return false;
    ON_Curve *cap_curve = NULL;
    ON_Curve *cap_trim = NULL;
    if (!csg_cylinder_plane_section(&cap_curve, &cap_trim, *source_face.SurfaceOf(),
	    backing_plane, next_cut.uv, previous_cut.uv) &&
	    !support_plane_curve(&cap_curve, &cap_trim, source_face,
	    backing_plane, next_cut.point, previous_cut.point))
	return false;
    curves.emplace_back(cap_curve, cap_trim);

    ON_Surface *surface = source_face.SurfaceOf()->Duplicate();
    if (!surface)
	return false;
    ON_BrepFace &face = brep.NewFace(brep.AddSurface(surface));
    if (source_face.m_bRev)
	brep.FlipFace(face);
    ON_BrepLoop &loop = brep.NewLoop(ON_BrepLoop::outer, face);
    std::vector<int> vertices;
    for (const collar_edge &curve : curves)
	vertices.push_back(brep.NewVertex(curve.first->PointAtStart(),
	    BREP_PLANAR_TOL).m_vertex_index);
    for (size_t curve_index = 0; curve_index < curves.size(); ++curve_index) {
	if (!append_face_edge(brep, loop, brep.m_V[vertices[curve_index]],
		brep.m_V[vertices[(curve_index + 1) % curves.size()]], curves[curve_index].first.release(),
		curves[curve_index].second.release(), *surface))
	    return false;
    }
    brep.SetTrimIsoFlags(loop);
    return true;
}


bool
brep_csg_analytic_backing_plane(ON_Plane &plane, const ON_Brep *source,
    int face_index)
{
    const int normal_samples = 5;
    const int edge_samples = 8;
    const double backing_depth_fraction = 0.1;
    const double orientation_probe_fraction = 0.02;
    if (!source || face_index < 0 || face_index >= source->m_F.Count())
	return false;
    const ON_BrepFace &face = source->m_F[face_index];
    const ON_BrepLoop *boundary = face.OuterLoop();
    const ON_Surface *surface = face.SurfaceOf();
    if (!boundary || face.m_li.Count() != 1 || !surface)
	return false;

    ON_3dVector outward = ON_3dVector::ZeroVector;
    for (int u_sample = 0; u_sample < normal_samples; ++u_sample) {
	const double u = surface->Domain(0).ParameterAt(
	    (u_sample + 0.5) / normal_samples);
	for (int v_sample = 0; v_sample < normal_samples; ++v_sample) {
	    const double v = surface->Domain(1).ParameterAt(
		(v_sample + 0.5) / normal_samples);
	    ON_3dPoint point;
	    ON_3dVector normal;
	    if (!surface->EvNormal(u, v, point, normal) || !normal.Unitize())
		return false;
	    outward += face.m_bRev ? -normal : normal;
	}
    }
    if (!outward.Unitize())
	return false;

    const double minimum_depth = 2.0 * brep_support_tol;
    const double orientation_offset = std::max(minimum_depth,
	orientation_probe_fraction * face.BoundingBox().Diagonal().Length());
    ON_2dPoint orientation_parameters[2] = {
	ON_2dPoint(surface->Domain(0).Mid(), surface->Domain(1).Mid()),
	ON_2dPoint::Origin
    };
    for (int trim_offset = 0; trim_offset < boundary->m_ti.Count();
	    ++trim_offset) {
	const ON_3dPoint trim_start =
	    boundary->Trim(trim_offset)->PointAtStart();
	orientation_parameters[1].x += trim_start.x;
	orientation_parameters[1].y += trim_start.y;
    }
    orientation_parameters[1] /= boundary->m_ti.Count();
    bool oriented = false;
    for (const ON_2dPoint &parameters : orientation_parameters) {
	ON_3dPoint center;
	ON_3dVector center_normal;
	if (!surface->EvNormal(parameters.x, parameters.y, center,
		center_normal) || !center_normal.Unitize())
	    continue;
	if (face.m_bRev)
	    center_normal.Reverse();
	const bool normal_side_inside = ON_BrepPointInside(
	    center + orientation_offset * center_normal, source);
	const bool opposite_side_inside = ON_BrepPointInside(
	    center - orientation_offset * center_normal, source);
	if (normal_side_inside == opposite_side_inside)
	    continue;
	if (normal_side_inside)
	    outward.Reverse();
	oriented = true;
	break;
    }
    if (!oriented)
	return false;

    double boundary_floor = DBL_MAX;
    double continuation_floor = -DBL_MAX;
    std::set<int> boundary_edges;
    std::set<int> continuation_edges;
    for (int trim_offset = 0; trim_offset < boundary->m_ti.Count();
	    ++trim_offset) {
	const ON_BrepTrim &trim = *boundary->Trim(trim_offset);
	const ON_BrepEdge *edge = trim.Edge();
	const ON_BrepTrim *mate = NULL;
	if (!edge)
	    return false;
	boundary_edges.insert(edge->m_edge_index);
	for (int edge_trim_offset = 0; edge_trim_offset < edge->TrimCount();
		++edge_trim_offset) {
	    const ON_BrepTrim *candidate = edge->Trim(edge_trim_offset);
	    if (candidate && candidate->Face() != &face) {
		if (mate)
		    return false;
		mate = candidate;
	    }
	}
	const ON_BrepTrim *previous = NULL;
	const ON_BrepTrim *next = NULL;
	if (!mate || GetSurfaceType(mate->Face()->SurfaceOf()) ==
		SURFACE_GENERAL ||
		!adjacent_loop_trims(&previous, &next, *mate) ||
		!previous->Edge() || !next->Edge())
	    return false;
	continuation_edges.insert(previous->Edge()->m_edge_index);
	continuation_edges.insert(next->Edge()->m_edge_index);
	const ON_Interval domain = edge->Domain();
	for (int sample = 0; sample <= edge_samples; ++sample) {
	    const ON_3dPoint point = edge->PointAt(domain.ParameterAt(
		(double)sample / edge_samples));
	    boundary_floor = std::min(boundary_floor, point * outward);
	}
    }
    for (int edge_index : boundary_edges)
	continuation_edges.erase(edge_index);
    if (continuation_edges.empty())
	return false;
    for (int edge_index : continuation_edges) {
	const ON_BrepEdge &edge = source->m_E[edge_index];
	const ON_Interval domain = edge.Domain();
	double edge_floor = DBL_MAX;
	for (int sample = 0; sample <= edge_samples; ++sample) {
	    const ON_3dPoint point = edge.PointAt(domain.ParameterAt(
		(double)sample / edge_samples));
	    edge_floor = std::min(edge_floor, point * outward);
	}
	continuation_floor = std::max(continuation_floor, edge_floor);
    }
    const double available_depth = boundary_floor - continuation_floor;
    if (available_depth <= minimum_depth)
	return false;
    const double backing_depth = std::max(minimum_depth,
	backing_depth_fraction * available_depth);
    return plane.CreateFromNormal((boundary_floor - backing_depth) * outward,
	outward);
}


enum analytic_collar_status {
    ANALYTIC_COLLAR_OK = 0,
    ANALYTIC_COLLAR_INVALID_INPUT,
    ANALYTIC_COLLAR_UNSUPPORTED_FACE,
    ANALYTIC_COLLAR_INVALID_EDGE,
    ANALYTIC_COLLAR_AMBIGUOUS_MATE,
    ANALYTIC_COLLAR_NONANALYTIC_MATE,
    ANALYTIC_COLLAR_SIDE_CONSTRUCTION,
    ANALYTIC_COLLAR_INITIAL_ASSEMBLY,
    ANALYTIC_COLLAR_OPEN_BOUNDARY,
    ANALYTIC_COLLAR_CAP_CONSTRUCTION,
    ANALYTIC_COLLAR_FINAL_ASSEMBLY
};


static const char *
analytic_collar_status_string(enum analytic_collar_status status)
{
    switch (status) {
	case ANALYTIC_COLLAR_OK: return "complete";
	case ANALYTIC_COLLAR_INVALID_INPUT: return "invalid input";
	case ANALYTIC_COLLAR_UNSUPPORTED_FACE:
	    return "unsupported source face topology";
	case ANALYTIC_COLLAR_INVALID_EDGE: return "invalid boundary edge";
	case ANALYTIC_COLLAR_AMBIGUOUS_MATE:
	    return "ambiguous boundary mate";
	case ANALYTIC_COLLAR_NONANALYTIC_MATE:
	    return "non-analytic boundary mate";
	case ANALYTIC_COLLAR_SIDE_CONSTRUCTION:
	    return "analytic side construction failed";
	case ANALYTIC_COLLAR_INITIAL_ASSEMBLY:
	    return "initial assembly failed";
	case ANALYTIC_COLLAR_OPEN_BOUNDARY:
	    return "collar has multiple open boundaries";
	case ANALYTIC_COLLAR_CAP_CONSTRUCTION:
	    return "planar cap construction failed";
	case ANALYTIC_COLLAR_FINAL_ASSEMBLY:
	    return "closed solid assembly failed";
    }
    return "unknown failure";
}


static ON_Brep *
analytic_face_solid(const ON_Brep *source, int face_index,
    const ON_Plane &backing_plane, int *cap_face_index,
    enum analytic_collar_status *status)
{
    if (status)
	*status = ANALYTIC_COLLAR_INVALID_INPUT;
    if (cap_face_index)
	*cap_face_index = -1;
    if (!source || face_index < 0 || face_index >= source->m_F.Count() ||
	    !backing_plane.IsValid())
	return NULL;
    const ON_BrepFace &source_face = source->m_F[face_index];

    if (source_face.m_li.Count() != 1 || !source_face.OuterLoop()) {
	if (status)
	    *status = ANALYTIC_COLLAR_UNSUPPORTED_FACE;
	return NULL;
    }

    /* Each collar side is bounded by a run of source boundary edges, portions
     * of the two neighboring source edges, and the support/plane
     * intersection.  Consequently the side never extends beyond the source
     * face patch.  Stitching those sides to the unchanged free-form face and
     * closing their common planar boundary produces no positive material
     * outside the source topology. */
    const int loop_index = source_face.OuterLoop()->m_loop_index;
    std::unique_ptr<ON_Brep> solid(subbrep_make_brep_from_loops(source,
	&loop_index, 1, NULL, 0));
    if (!solid)
	return NULL;
    const ON_BrepLoop &boundary = *source_face.OuterLoop();
    std::map<int, std::set<int>> mate_loops;
    for (int trim_offset = 0; trim_offset < boundary.m_ti.Count();
	    ++trim_offset) {
	const ON_BrepTrim &trim = *boundary.Trim(trim_offset);
	const ON_BrepEdge *edge = trim.Edge();
	const ON_BrepTrim *mate = NULL;
	if (!edge) {
	    if (status)
		*status = ANALYTIC_COLLAR_INVALID_EDGE;
	    return NULL;
	}
	for (int edge_trim_offset = 0; edge_trim_offset < edge->TrimCount();
		++edge_trim_offset) {
	    const ON_BrepTrim *candidate = edge->Trim(edge_trim_offset);
	    if (candidate && candidate->Face() != &source_face) {
		if (mate) {
		    if (status)
			*status = ANALYTIC_COLLAR_AMBIGUOUS_MATE;
		    return NULL;
		}
		mate = candidate;
	    }
	}
	if (!mate) {
	    if (status)
		*status = ANALYTIC_COLLAR_AMBIGUOUS_MATE;
	    return NULL;
	}
	if (GetSurfaceType(mate->Face()->SurfaceOf()) == SURFACE_GENERAL) {
	    if (status)
		*status = ANALYTIC_COLLAR_NONANALYTIC_MATE;
	    return NULL;
	}
	mate_loops[mate->m_li].insert(mate->m_trim_index);
    }
    for (const auto &entry : mate_loops) {
	const ON_BrepLoop &mate_loop = source->m_L[entry.first];
	const int trim_count = mate_loop.m_ti.Count();
	if (entry.second.size() == static_cast<size_t>(trim_count)) {
	    if (status)
		*status = ANALYTIC_COLLAR_SIDE_CONSTRUCTION;
	    return NULL;
	}
	for (int offset = 0; offset < trim_count; ++offset) {
	    if (!entry.second.count(mate_loop.m_ti[offset]) ||
		    entry.second.count(mate_loop.m_ti[(offset + trim_count - 1) % trim_count]))
		continue;
	    std::vector<const ON_BrepTrim *> run;
	    for (int current = offset; entry.second.count(mate_loop.m_ti[current]);
		    current = (current + 1) % trim_count)
		run.push_back(mate_loop.Trim(current));
	    if (!append_analytic_collar_face(*solid, *mate_loop.Face(), run, backing_plane)) {
		if (status)
		    *status = ANALYTIC_COLLAR_SIDE_CONSTRUCTION;
		return NULL;
	    }
	}
    }

    brep_assembly_result assembly;
	if (!brep_assemble(*solid, BREP_PLANAR_TOL, &assembly)) {
	    if (status)
		*status = ANALYTIC_COLLAR_INITIAL_ASSEMBLY;
	return NULL;
	}
    std::vector<boundary_cycle> cycles;
	if (!naked_boundary_cycles(*solid, cycles) || cycles.size() != 1) {
	    if (status)
		*status = ANALYTIC_COLLAR_OPEN_BOUNDARY;
	return NULL;
	}
	if (append_planar_boundary_cap(*solid, cycles[0])) {
	    if (status)
		*status = ANALYTIC_COLLAR_CAP_CONSTRUCTION;
	return NULL;
	}
    const int cap_index = solid->m_F.Count() - 1;
	if (!brep_assemble(*solid, BREP_PLANAR_TOL, &assembly) ||
		!assembly.solid) {
	    if (status)
		*status = ANALYTIC_COLLAR_FINAL_ASSEMBLY;
	return NULL;
	}
    if (cap_face_index)
	*cap_face_index = cap_index;
    if (status)
	*status = ANALYTIC_COLLAR_OK;
    return solid.release();
}


ON_Brep *
brep_csg_analytic_face_solid(const ON_Brep *source, int face_index,
    const ON_Plane &backing_plane, int *cap_face_index)
{
    return analytic_face_solid(source, face_index, backing_plane,
	cap_face_index, NULL);
}


static int
source_mating_loop(int *source_face_index, int *source_loop_index,
    std::vector<const ON_BrepTrim *> &source_trims,
    const boundary_cycle &cycle,
    const ON_Brep &source, const std::map<int, int> &source_edges,
    const std::set<int> &copied_faces, const surface_t *surface_types)
{
    /* A cap is traceable only when every local boundary edge maps to the
     * same complete loop on one analytic source face.  Partial loops would
     * silently fill holes or cross other source-face boundaries. */
    std::map<int, int> local_edges;
    for (const std::pair<const int, int> &entry : source_edges)
	local_edges[entry.second] = entry.first;

    *source_face_index = -1;
    *source_loop_index = -1;
    source_trims.clear();
    source_trims.reserve(cycle.size());
    for (const std::pair<int, bool> &step : cycle) {
	const std::map<int, int>::const_iterator source_edge =
	    local_edges.find(step.first);
	if (source_edge == local_edges.end())
	    return 1;
	const ON_BrepEdge &edge = source.m_E[source_edge->second];
	const ON_BrepTrim *mating_trim = NULL;
	for (int trim_offset = 0; trim_offset < edge.TrimCount();
		++trim_offset) {
	    const ON_BrepTrim *trim = edge.Trim(trim_offset);
	    if (!trim || !trim->Face())
		continue;
	    const int face_index = trim->Face()->m_face_index;
	    if (copied_faces.find(face_index) != copied_faces.end() ||
		surface_types[face_index] == SURFACE_GENERAL)
		continue;
	    if (*source_face_index >= 0 && face_index != *source_face_index)
		continue;
	    mating_trim = trim;
	    break;
	}
	if (!mating_trim)
	    return 2;
	if (*source_face_index < 0) {
	    *source_face_index = mating_trim->Face()->m_face_index;
	    *source_loop_index = mating_trim->Loop()->m_loop_index;
	} else if (mating_trim->Face()->m_face_index != *source_face_index ||
	    mating_trim->Loop()->m_loop_index != *source_loop_index) {
	    return 3;
	}
	source_trims.push_back(mating_trim);
    }

    const ON_BrepLoop &source_loop = source.m_L[*source_loop_index];
    if (source_loop.m_ti.Count() != (int)cycle.size())
	return 4;
    return 0;
}


static int
append_analytic_boundary_cap(ON_Brep &brep, const boundary_cycle &cycle,
    const ON_Brep &source, int source_face_index, int source_loop_index,
    const std::vector<const ON_BrepTrim *> &source_trims)
{
    const ON_BrepFace &source_face = source.m_F[source_face_index];
    const ON_BrepLoop &source_loop = source.m_L[source_loop_index];
    ON_Surface *surface = source_face.SurfaceOf()->Duplicate();
    if (!surface)
	return 5;
    std::vector<ON_Curve *> trim_curves;
    trim_curves.reserve(cycle.size());
    for (size_t step_index = 0; step_index < cycle.size(); ++step_index) {
	const std::pair<int, bool> &step = cycle[step_index];
	const ON_BrepTrim &source_trim = *source_trims[step_index];
	ON_Curve *trim_curve = source_trim.TrimCurveOf()->Duplicate();
	if (!trim_curve) {
	    for (ON_Curve *owned_curve : trim_curves)
		delete owned_curve;
	    delete surface;
	    return 6;
	}
	if (source_trim.m_bRev3d != step.second && !trim_curve->Reverse()) {
	    delete trim_curve;
	    for (ON_Curve *owned_curve : trim_curves)
		delete owned_curve;
	    delete surface;
	    return 7;
	}
	trim_curves.push_back(trim_curve);
    }

    ON_BrepFace &face = brep.NewFace(brep.AddSurface(surface));
    /* The new trims traverse the local boundary opposite the retained
     * free-form face.  An outer source loop therefore needs the opposite
     * face orientation; an inner loop already has the required parity. */
    if (source_face.m_bRev == (source_loop.m_type == ON_BrepLoop::inner))
	brep.FlipFace(face);
    ON_BrepLoop &loop = brep.NewLoop(ON_BrepLoop::outer, face);
    for (size_t step_index = 0; step_index < cycle.size(); ++step_index) {
	const std::pair<int, bool> &step = cycle[step_index];
	const ON_BrepTrim &source_trim = *source_trims[step_index];
	ON_Curve *trim_curve = trim_curves[step_index];
	ON_BrepTrim &trim = brep.NewTrim(brep.m_E[step.first], step.second,
	    loop, brep.AddTrimCurve(trim_curve));
	trim.m_type = ON_BrepTrim::mated;
	trim.m_iso = surface->IsIsoparametric(*trim_curve);
	trim.m_tolerance[0] = source_trim.m_tolerance[0];
	trim.m_tolerance[1] = source_trim.m_tolerance[1];
    }
    return 0;
}


static int
cap_local_boundaries(ON_Brep &brep, const ON_Brep &source,
    const std::map<int, int> &source_edges,
    const std::set<int> &copied_faces, const surface_t *surface_types,
    int *single_cap_face, bool *all_caps_have_exact_mates)
{
    if (single_cap_face)
	*single_cap_face = -1;
    if (all_caps_have_exact_mates)
	*all_caps_have_exact_mates = false;
    bool has_naked_edge = false;
    for (int edge_index = 0; edge_index < brep.m_E.Count(); ++edge_index) {
	if (brep.m_E[edge_index].TrimCount() == 1) {
	    has_naked_edge = true;
	    break;
	}
    }
    if (has_naked_edge == false) {
	const bool closed = brep.IsValid() && brep.IsSolid();
	if (closed && all_caps_have_exact_mates)
	    *all_caps_have_exact_mates = true;
	return closed ? 0 : 5;
    }
    std::vector<boundary_cycle> cycles;
    if (naked_boundary_cycles(brep, cycles) == false)
	return 1;
    const int first_cap_face = brep.m_F.Count();
    bool exact_mates = true;
    for (const boundary_cycle &cycle : cycles) {
	int source_face_index = -1;
	int source_loop_index = -1;
	std::vector<const ON_BrepTrim *> source_trims;
	const int mate_failure = source_mating_loop(&source_face_index,
	    &source_loop_index, source_trims, cycle, source, source_edges,
	    copied_faces, surface_types);
	exact_mates = exact_mates && mate_failure == 0;
	int cap_failure = append_planar_boundary_cap(brep, cycle);
	if (cap_failure && !mate_failure)
	    cap_failure = append_analytic_boundary_cap(brep, cycle, source,
		source_face_index, source_loop_index, source_trims);
	if (cap_failure)
	    return 20 + cap_failure;
    }
    if (brep.IsValid() == false)
	return 3;
    if (brep.IsSolid() == false)
	return 4;
    if (single_cap_face && cycles.size() == 1)
	*single_cap_face = first_cap_face;
    if (all_caps_have_exact_mates)
	*all_caps_have_exact_mates = exact_mates;
    return 0;
}


static void
characterize_loop_set(const ON_Brep *brep, const std::set<int> &loops,
    std::set<int> &faces, std::set<int> &outer_faces,
    std::set<int> &inner_faces)
{
    for (int loop_index : loops) {
	const ON_BrepLoop &loop = brep->m_L[loop_index];
	const ON_BrepFace *face = loop.Face();
	faces.insert(face->m_face_index);
	if (face->OuterLoop()->m_loop_index == loop_index)
	    outer_faces.insert(face->m_face_index);
	else
	    inner_faces.insert(face->m_face_index);
    }
    for (int face_index : outer_faces)
	inner_faces.erase(face_index);
}


static void
append_island_face_loops(std::set<int> &loops, std::set<int> *processed,
    const ON_Brep *brep, const std::set<int> &island_loops, int face_index)
{
    const ON_BrepFace &face = brep->m_F[face_index];
    for (int loop_offset = 0; loop_offset < face.m_li.Count();
	    ++loop_offset) {
	const int loop_index = face.m_li[loop_offset];
	if (island_loops.find(loop_index) == island_loops.end())
	    continue;
	loops.insert(loop_index);
	if (processed)
	    processed->insert(loop_index);
    }
}


static void
general_loop_cluster(std::set<int> &cluster, std::set<int> &processed,
    const ON_Brep *brep, const surface_t *surface_types,
    const std::set<int> &island_loops, int seed_loop)
{
    std::queue<int> pending_faces;
    std::set<int> queued_faces;
    const int seed_face = brep->m_L[seed_loop].m_fi;
    pending_faces.push(seed_face);
    queued_faces.insert(seed_face);
    while (!pending_faces.empty()) {
	const int face_index = pending_faces.front();
	pending_faces.pop();
	std::set<int> face_loops;
	append_island_face_loops(face_loops, &processed, brep, island_loops,
	    face_index);
	cluster.insert(face_loops.begin(), face_loops.end());
	for (int loop_index : face_loops) {
	    const ON_BrepLoop &loop = brep->m_L[loop_index];
	    for (int trim_offset = 0; trim_offset < loop.m_ti.Count();
		    ++trim_offset) {
		const ON_BrepTrim &trim = brep->m_T[loop.m_ti[trim_offset]];
		if (trim.m_ei < 0)
		    continue;
		const ON_BrepEdge &edge = brep->m_E[trim.m_ei];
		for (int edge_trim_offset = 0;
			edge_trim_offset < edge.m_ti.Count();
			++edge_trim_offset) {
		    const ON_BrepTrim &mate =
			brep->m_T[edge.m_ti[edge_trim_offset]];
		    const int mate_loop = mate.Loop()->m_loop_index;
		    const int mate_face = mate.Face()->m_face_index;
		    if (island_loops.find(mate_loop) == island_loops.end() ||
			surface_types[mate_face] != SURFACE_GENERAL ||
			queued_faces.find(mate_face) != queued_faces.end())
			continue;
		    queued_faces.insert(mate_face);
		    pending_faces.push(mate_face);
		}
	    }
	}
    }
}


static void
append_mating_loops(std::set<int> &local_loops, const ON_Brep *brep,
    const std::set<int> &island_loops,
    const std::set<int> &general_loops)
{
    local_loops = general_loops;
    for (int loop_index : general_loops) {
	const ON_BrepLoop &loop = brep->m_L[loop_index];
	for (int trim_offset = 0; trim_offset < loop.m_ti.Count();
		++trim_offset) {
	    const ON_BrepTrim &trim = brep->m_T[loop.m_ti[trim_offset]];
	    if (trim.m_ei < 0)
		continue;
	    const ON_BrepEdge &edge = brep->m_E[trim.m_ei];
	    for (int edge_trim_offset = 0;
		    edge_trim_offset < edge.m_ti.Count(); ++edge_trim_offset) {
		const ON_BrepTrim &mate =
		    brep->m_T[edge.m_ti[edge_trim_offset]];
		const int mate_loop = mate.Loop()->m_loop_index;
		if (island_loops.find(mate_loop) != island_loops.end()) {
		    /* A face is its surface plus all of its trimming loops.
		     * Copying only the adjacent loop can lose holes or create an
		     * invalid partial face.  Loops assigned to other islands remain
		     * separate Boolean contributions. */
		    append_island_face_loops(local_loops, NULL, brep,
			island_loops, mate.Face()->m_face_index);
		}
	    }
	}
    }
}


static int
make_general_shoal(struct bu_vls *msgs, struct subbrep_island_data *island,
    const std::set<int> &general_loops, const std::set<int> &local_loops,
    int seed_loop)
{
    const ON_Brep *brep = island->brep;
    std::set<int> faces;
    std::set<int> outer_faces;
    std::set<int> inner_faces;
    characterize_loop_set(brep, general_loops, faces, outer_faces,
	inner_faces);

    struct subbrep_island_data test_island;
    subbrep_island_init(&test_island, brep);
    test_island.face_surface_types = island->face_surface_types;
    std::set<int> mutable_loops = local_loops;
    set_to_array(&test_island.island_loops,
	&test_island.island_loops_cnt, &mutable_loops);
    set_to_array(&test_island.island_faces,
	&test_island.island_faces_cnt, &faces);
    set_to_array(&test_island.fol, &test_island.fol_cnt, &outer_faces);
    set_to_array(&test_island.fil, &test_island.fil_cnt, &inner_faces);
    const int boolean_sign = subbrep_brep_boolean(&test_island);
    subbrep_island_free(&test_island);
    if (boolean_sign != 1 && boolean_sign != -1) {
	if (msgs)
	    bu_vls_printf(msgs, "Free-form cluster %d has ambiguous polarity\n",
		seed_loop);
	return 0;
    }

    std::vector<int> loop_array(general_loops.begin(), general_loops.end());
    std::vector<int> inner_face_array(inner_faces.begin(), inner_faces.end());
    std::map<int, int> copied_edges;
    ON_Brep *local_brep = subbrep_make_brep_from_loops(brep,
	loop_array.data(), (int)loop_array.size(), inner_face_array.data(),
	(int)inner_face_array.size(), &copied_edges);
    int cap_face_index = -1;
    bool exact_mating_caps = false;
    int cap_failure = local_brep ?
	cap_local_boundaries(*local_brep, *brep, copied_edges, faces,
	    static_cast<const surface_t *>(island->face_surface_types),
	    &cap_face_index, &exact_mating_caps) : 5;
    if (cap_failure && faces.size() == 1) {
	ON_Plane backing_plane;
	const int face_index = *faces.begin();
	if (brep_csg_analytic_backing_plane(backing_plane, brep,
		face_index)) {
	    enum analytic_collar_status collar_status;
	    std::unique_ptr<ON_Brep> collar(analytic_face_solid(brep,
		face_index, backing_plane, &cap_face_index, &collar_status));
	    if (!collar && msgs)
		bu_vls_printf(msgs, "Free-form face %d analytic collar: %s\n",
		    face_index, analytic_collar_status_string(collar_status));
	    if (collar) {
		delete local_brep;
		local_brep = collar.release();
		cap_failure = 0;
		exact_mating_caps = true;
	    }
	}
    }
    if (cap_failure) {
	if (msgs) {
	    bu_vls_printf(msgs, "Free-form cluster %d cap failure %d using loops",
		seed_loop, cap_failure);
	    for (int loop_index : general_loops)
		bu_vls_printf(msgs, " %d", loop_index);
	    bu_vls_printf(msgs, "\n");
	}
	delete local_brep;
	return 0;
    }

    struct subbrep_shoal_data *shoal;
    BU_GET(shoal, struct subbrep_shoal_data);
    subbrep_shoal_init(shoal, island);
    shoal->local_brep = local_brep;
    shoal->local_brep_has_exact_mates = exact_mating_caps ? 1 : 0;
    shoal->shoal_type = BREP;
    shoal->shoal_id = (*(island->obj_cnt))++;
    shoal->params->csg_type = BREP;
    shoal->params->csg_id = shoal->shoal_id;
    shoal->params->negative = boolean_sign;
    shoal->params->bool_op = (boolean_sign == -1) ? '-' : 'u';
    if (cap_face_index >= 0) {
	const ON_BrepFace &cap_face = local_brep->m_F[cap_face_index];
	ON_Plane cap_plane;
	if (cap_face.SurfaceOf()->IsPlanar(&cap_plane, BREP_PLANAR_TOL)) {
	    if (cap_face.m_bRev)
		cap_plane.Flip();
	    shoal->params->have_implicit_plane = 1;
	    BN_VMOVE(shoal->params->implicit_plane_origin,
		cap_plane.Origin());
	    BN_VMOVE(shoal->params->implicit_plane_normal,
		cap_plane.Normal());
	}
    }
    std::set<int> mutable_local_loops = general_loops;
    set_to_array(&shoal->shoal_loops, &shoal->shoal_loops_cnt,
	&mutable_local_loops);
    if (boolean_sign == -1)
	shoal->local_brep->Flip();
    bu_ptbl_ins(island->island_children, (long *)shoal);
    return (int)general_loops.size();
}


int
island_general_shoals(struct bu_vls *msgs,
    struct subbrep_island_data *island, std::set<int> *active_loops)
{
    if (island == NULL || active_loops == NULL)
	return 0;

    const ON_Brep *brep = island->brep;
    const surface_t *surface_types =
	static_cast<const surface_t *>(island->face_surface_types);
    std::set<int> island_loops;
    std::set<int> processed;
    array_to_set(&island_loops, island->island_loops,
	island->island_loops_cnt);
    int accepted = 0;

    for (int seed_loop : island_loops) {
	const ON_BrepFace *seed_face = brep->m_L[seed_loop].Face();
	if (surface_types[seed_face->m_face_index] != SURFACE_GENERAL ||
	    processed.find(seed_loop) != processed.end())
	    continue;
	std::set<int> general_loops;
	general_loop_cluster(general_loops, processed, brep, surface_types,
	    island_loops, seed_loop);
	std::set<int> residual_loops = general_loops;
	std::set<int> mating_loops;
	int made_shoal = 0;
	while (made_shoal == 0) {
	    if (residual_loops == island_loops)
		break;
	    append_mating_loops(mating_loops, brep, island_loops,
		residual_loops);
	    made_shoal = make_general_shoal(NULL, island, residual_loops,
		mating_loops, seed_loop);
	    if (made_shoal || mating_loops == residual_loops)
		break;
	    residual_loops.swap(mating_loops);
	}
	if (made_shoal == 0) {
	    if (residual_loops != island_loops)
		make_general_shoal(msgs, island, residual_loops, mating_loops,
		    seed_loop);
	    continue;
	}
	for (int loop_index : residual_loops)
	    active_loops->erase(loop_index);
	accepted++;
    }
    return accepted;
}
