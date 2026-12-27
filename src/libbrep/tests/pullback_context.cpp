/*                  P U L L B A C K _ C O N T E X T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */

#include "common.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <thread>
#include <vector>

#include "bu/app.h"

#include "brep/pullback.h"
#include "brep/util.h"


static bool
poll_until_cancelled()
{
    /* CPU-clock and stall checks are intentionally coalesced in the hot
     * pullback loops.  Exercise the public query through more than one
     * internal polling interval without coupling this test to its exact
     * implementation constant. */
    constexpr int maximum_poll_attempts = 128;
    for (int attempt = 0; attempt < maximum_poll_attempts; ++attempt) {
	if (brlcad::PullbackWorkCancelled())
	    return true;
    }
    return false;
}


static bool
exercise_context(unsigned int worker)
{
    const double elevation = static_cast<double>(worker) * 3.0;
    ON_Plane plane(ON_3dPoint(0.0, 0.0, elevation), ON_3dVector::ZAxis);
    ON_PlaneSurface surface(plane);
    surface.SetDomain(0, -20.0, 20.0);
    surface.SetDomain(1, -20.0, 20.0);
    surface.SetExtents(0, surface.Domain(0));
    surface.SetExtents(1, surface.Domain(1));

    brlcad::PullbackContext context;
    for (int iteration = 0; iteration < 200; ++iteration) {
	const double u = -9.0 + static_cast<double>((iteration * 17 + worker) % 180) / 10.0;
	const double v = -8.0 + static_cast<double>((iteration * 29 + worker) % 160) / 10.0;
	const ON_3dPoint point = surface.PointAt(u, v);
	ON_2dPoint uv = ON_2dPoint::UnsetPoint;
	ON_3dPoint lifted = ON_3dPoint::UnsetPoint;
	double distance = ON_DBL_QNAN;
	if (!brlcad::surface_GetClosestPoint3dFirstOrder(context, &surface,
		point, uv, lifted, distance, 0, 1.0e-9, 1.0e-7))
	    return false;
	if (std::fabs(uv.x - u) > 1.0e-7 || std::fabs(uv.y - v) > 1.0e-7 ||
	    lifted.DistanceTo(point) > 1.0e-7 || distance > 1.0e-7)
	    return false;
    }
    return true;
}


// Normalizing a coordinate close to the origin against a large plane
// extent can round it to the midpoint. Only V needs a change of units.
static bool
exercise_plane_parameters()
{
    ON_PlaneSurface surface(ON_xy_plane);
    const double extent = 1.0e9;
    surface.SetExtents(0, ON_Interval(-extent, extent), true);
    surface.SetExtents(1, ON_Interval(-1.0, 1.0), true);
    surface.SetDomain(1, 0.0, 1.0);

    const ON_3dPoint point(0.001, 0.5, 0.0);
    ON_2dPoint uv = ON_2dPoint::UnsetPoint;
    ON_3dPoint lifted = ON_3dPoint::UnsetPoint;
    double distance = ON_DBL_QNAN;
    brlcad::PullbackContext context;
    return context.SurfaceClosestPoint(&surface, point, uv, lifted,
	    distance, 0, ON_ZERO_TOLERANCE, ON_ZERO_TOLERANCE) &&
	uv.DistanceTo(ON_2dPoint(point.x, 0.75)) <= ON_ZERO_TOLERANCE &&
	lifted.DistanceTo(point) <= ON_ZERO_TOLERANCE;
}


static bool
exercise_adaptive_pullback_refinement()
{
    ON_PlaneSurface surface(ON_xy_plane);
    surface.SetDomain(0, -20.0, 20.0);
    surface.SetDomain(1, -20.0, 20.0);
    surface.SetExtents(0, surface.Domain(0));
    surface.SetExtents(1, surface.Domain(1));

    ON_NurbsCurve curve(3, false, 4, 4);
    curve.SetCV(0, ON_3dPoint(-8.0, -8.0, 0.0));
    curve.SetCV(1, ON_3dPoint(-8.0,  8.0, 0.0));
    curve.SetCV(2, ON_3dPoint( 8.0, -8.0, 0.0));
    curve.SetCV(3, ON_3dPoint( 8.0,  8.0, 0.0));
    curve.MakeClampedUniformKnotVector();
    curve.SetDomain(0.0, 1.0);

    const size_t initial_samples = 3 * static_cast<size_t>(curve.Degree()) + 1;
    PBCData *data = pullback_samples(&surface, &curve, 1.0e-6, 1.0e-3,
	1.0e-9, 1.0e-4);
    bool valid = data && data->segments && data->segments->size() == 1;
    if (valid) {
	const ON_2dPointArray *samples = data->segments->front();
	valid = samples && static_cast<size_t>(samples->Count()) > initial_samples;
	for (int i = 0; valid && i < samples->Count(); ++i)
	    valid = (*samples)[i].IsValid();
    }
    if (data) {
	if (data->segments) {
	    while (!data->segments->empty()) {
		delete data->segments->front();
		data->segments->pop_front();
	    }
	    delete data->segments;
	}
	delete data;
    }
    return valid;
}


static bool
exercise_shared_surface_cache()
{
    ON_PlaneSurface surface(ON_xy_plane);
    surface.SetDomain(0, -20.0, 20.0);
    surface.SetDomain(1, -20.0, 20.0);
    surface.SetExtents(0, surface.Domain(0));
    surface.SetExtents(1, surface.Domain(1));

    const unsigned int worker_count = 8;
    const int queries_per_worker = 200;
    brlcad::PullbackContext root;
    std::vector<std::shared_ptr<brlcad::PullbackContext> > contexts;
    contexts.reserve(worker_count);
    for (unsigned int worker = 0; worker < worker_count; ++worker)
	contexts.push_back(root.ForkWithSharedSurfaceCache());

    std::atomic<bool> valid(true);
    std::vector<std::thread> workers;
    workers.reserve(worker_count);
    for (unsigned int worker = 0; worker < worker_count; ++worker) {
	workers.emplace_back([worker, query_count = queries_per_worker,
		&surface, &contexts,
		&valid]() {
	    for (int iteration = 0; iteration < query_count; ++iteration) {
		const double u = -9.0 + static_cast<double>(
		    (iteration * 17 + worker) % 180) / 10.0;
		const double v = -8.0 + static_cast<double>(
		    (iteration * 29 + worker) % 160) / 10.0;
		const ON_3dPoint point = surface.PointAt(u, v);
		ON_2dPoint uv = ON_2dPoint::UnsetPoint;
		ON_3dPoint lifted = ON_3dPoint::UnsetPoint;
		double distance = ON_DBL_QNAN;
		if (!contexts[worker]->SurfaceClosestPoint(&surface, point, uv,
			lifted, distance, 0, 1.0e-9, 1.0e-7) ||
			uv.DistanceTo(ON_2dPoint(u, v)) > 1.0e-7 ||
			lifted.DistanceTo(point) > 1.0e-7)
		    valid.store(false);
	    }
	});
    }
    for (std::thread &worker : workers)
	worker.join();

    uint64_t preparations = 0;
    uint64_t queries = 0;
    uint64_t cache_hits = 0;
    for (const std::shared_ptr<brlcad::PullbackContext> &context : contexts) {
	const brlcad::PullbackStatistics stats = context->Statistics();
	preparations += stats.surfaces_prepared;
	queries += stats.closest_point_queries;
	cache_hits += stats.surface_cache_hits;
    }
    return valid.load() && preparations == 1 &&
	queries == worker_count * queries_per_worker &&
	cache_hits == queries - 1;
}


static bool
exercise_unwrapped_periodic_seed()
{
    ON_Circle circle(ON_xy_plane, 2.0);
    ON_Cylinder cylinder(circle, 5.0);
    ON_NurbsSurface surface;
    if (2 != cylinder.GetNurbForm(surface) || !surface.IsValid() ||
	    !surface.IsClosed(0))
	return false;

    const ON_Interval domains[2] = {
	surface.Domain(0), surface.Domain(1)
    };
    const bool closed[2] = {
	surface.IsClosed(0), surface.IsClosed(1)
    };
    const double period = domains[0].Length();
    const double native_u = domains[0].ParameterAt(0.17);
    const double native_v = domains[1].ParameterAt(0.43);
    const ON_3dPoint target = surface.PointAt(native_u, native_v);
    const double image = native_u + 19.0 * period;
    const ON_2dPoint seed(image + 0.03 * period,
	domains[1].ParameterAt(0.46));

    brlcad::PullbackContext context;
    ON_2dPoint uv = ON_2dPoint::UnsetPoint;
    ON_3dPoint lifted = ON_3dPoint::UnsetPoint;
    double distance = DBL_MAX;
    if (!context.SurfaceClosestPointFromSeed(&surface, target, seed, uv,
	    lifted, distance, 1.0e-8, closed, domains, 1.0e-10))
	return false;

    /* The result retains the seed's unwrapped periodic image for continuity,
     * while its surface evaluation must come from the native NURBS domain. */
    return fabs(uv.x - image) <= 1.0e-7 &&
	fabs(uv.y - native_v) <= 1.0e-7 &&
	lifted.DistanceTo(target) <= 1.0e-8 && distance <= 1.0e-8;
}


static bool
exercise_one_nappe_cone_closest_point()
{
    /* AP203 permits a conical face to use an arbitrary placement direction.
     * Exercise the finite one-nappe revolution emitted by step-g for the
     * LS3 water-pump cone.  Its two circular bounds and generator lines are
     * exact points on the analytic surface; the closest-point index must not
     * reject them because the generating curve begins at the apex. */
    const ON_3dPoint placement_origin(49.696, 0.0, 0.0);
    ON_3dVector axis(-1.0, 0.0, 0.0);
    ON_3dVector radial(0.0, 0.87758256189, -0.479425538604);
    if (!axis.Unitize() || !radial.Unitize())
	return false;
    const double radius = 6.0;
    const double tangent = tan(0.523598775598);
    const ON_3dPoint apex = placement_origin - (radius / tangent) * axis;
    const double reach = 24.0;

    ON_LineCurve *profile = new ON_LineCurve(apex,
	apex + reach * axis + (reach * tangent) * radial);
    profile->SetDomain(0.0, reach);
    ON_RevSurface surface;
    surface.m_curve = profile;
    surface.m_axis = ON_Line(apex, apex + axis);
    surface.SetAngleRadians(0.0, ON_2PI);
    surface.m_t.Set(0.0, ON_2PI);
    surface.m_bTransposed = false;
    surface.BoundingBox();
    if (!surface.IsValid())
	return false;

    const ON_3dPoint source_points[] = {
	ON_3dPoint(42.696, -8.81220306975, 4.81412847801),
	ON_3dPoint(39.7367078565, -10.3115951022, 5.6332500786),
	ON_3dPoint(39.7367078565, 10.3115951022, -5.6332500786),
	ON_3dPoint(42.696, 8.81220306975, -4.81412847801),
	/* Angle just below zero in (-2*pi*1e-12, -1e-12): verifies angle
	 * wrapping does not drop the primary branch and return phi + pi. */
	surface.PointAt(ON_2PI - 3.0e-12, 12.0),
	surface.PointAt(ON_2PI - 5.0e-12, 12.0)
    };
    brlcad::PullbackContext context;
    for (const ON_3dPoint &point : source_points) {
	ON_2dPoint uv = ON_2dPoint::UnsetPoint;
	ON_3dPoint lifted = ON_3dPoint::UnsetPoint;
	double distance = DBL_MAX;
	if (!context.SurfaceClosestPoint(&surface, point, uv, lifted, distance,
		0, 1.0e-9, 1.0e-5) ||
		lifted.DistanceTo(point) > 1.0e-5 || distance > 1.0e-5) {
	    std::cerr << "one-nappe cone closest point failed for "
		<< point.x << ',' << point.y << ',' << point.z
		<< ": uv=" << uv.x << ',' << uv.y
		<< " lift=" << lifted.x << ',' << lifted.y << ',' << lifted.z
		<< " distance=" << distance
		<< " domains=" << surface.Domain(0).Min() << ':'
		<< surface.Domain(0).Max() << ',' << surface.Domain(1).Min()
		<< ':' << surface.Domain(1).Max() << std::endl;
	    return false;
	}
    }
    return true;
}


static bool
exercise_narrow_singular_domain_guard()
{
    /* The legacy singularity detector uses an absolute 0.001 UV threshold.
     * On a narrow domain that threshold can cover a substantial, ordinary
     * part of the surface.  check_pullback_data must not move such a point to
     * the collapsed side unless doing so preserves its 3-D lift. */
    ON_NurbsSurface surface(3, false, 2, 2, 2, 2);
    if (!surface.MakeClampedUniformKnotVector(0) ||
	    !surface.MakeClampedUniformKnotVector(1))
	return false;
    surface.SetCV(0, 0, ON_3dPoint::Origin);
    surface.SetCV(0, 1, ON_3dPoint::Origin);
    surface.SetCV(1, 0, ON_3dPoint(10.0, 0.0, 0.0));
    surface.SetCV(1, 1, ON_3dPoint(10.0, 10.0, 0.0));
    surface.SetDomain(0, 0.0, 0.005);
    surface.SetDomain(1, 0.0, 1.0);
    if (!surface.IsValid() || !surface.IsSingular(3))
	return false;

    PBCData data = {};
    data.tolerance = 1.0e-5;
    data.surf = &surface;
    data.segments = new std::list<ON_2dPointArray *>();
    ON_2dPointArray *samples = new ON_2dPointArray();
    const ON_2dPoint near_side(0.0009, 0.25);
    samples->Append(near_side);
    samples->Append(ON_2dPoint(0.004, 0.75));
    data.segments->push_back(samples);
    std::list<PBCData *> pbcs;
    pbcs.push_back(&data);

    const ON_3dPoint before = surface.PointAt(near_side.x, near_side.y);
    const bool checked = check_pullback_data(pbcs);
    const ON_2dPoint after = (*samples)[0];
    const ON_3dPoint lifted = surface.PointAt(after.x, after.y);
    const bool valid = checked && after.DistanceTo(near_side) <= 1.0e-12 &&
	lifted.DistanceTo(before) <= data.tolerance;

    delete samples;
    delete data.segments;
    return valid;
}


static bool
exercise_singular_endpoint_pullback()
{
    ON_NurbsSurface surface(3, false, 2, 2, 2, 2);
    if (!surface.MakeClampedUniformKnotVector(0) ||
	    !surface.MakeClampedUniformKnotVector(1))
	return false;
    surface.SetCV(0, 0, ON_3dPoint::Origin);
    surface.SetCV(0, 1, ON_3dPoint::Origin);
    surface.SetCV(1, 0, ON_3dPoint(10.0, 0.0, 0.0));
    surface.SetCV(1, 1, ON_3dPoint(10.0, 10.0, 0.0));
    if (!surface.IsValid() || !surface.IsSingular(3))
	return false;

    std::unique_ptr<ON_Curve> source_curve(surface.IsoCurve(0, 0.5));
    if (!source_curve || !source_curve->IsValid())
	return false;
    std::string failure;
    std::unique_ptr<ON_Curve> parameter_curve(brlcad::pullback_curve(
	&surface, source_curve.get(), 1.0e-7, 1.0e-5, &failure));
    const ON_PolylineCurve *polyline =
	ON_PolylineCurve::Cast(parameter_curve.get());
    if (!polyline || polyline->PointCount() < 2)
	return false;

    bool found_singular_endpoint = false;
    for (int end = 0; end < 2; ++end) {
	const int endpoint = end == 0 ? 0 : polyline->PointCount() - 1;
	const int neighbor = end == 0 ? 1 : polyline->PointCount() - 2;
	const ON_2dPoint uv(polyline->m_pline[endpoint].x,
	    polyline->m_pline[endpoint].y);
	const int side = IsAtSingularity(&surface, uv);
	if (side < 0)
	    continue;
	found_singular_endpoint = true;
	const int varying_direction = side == 0 || side == 2 ? 0 : 1;
	if (fabs(polyline->m_pline[endpoint][varying_direction] -
		polyline->m_pline[neighbor][varying_direction]) > 1.0e-12)
	    return false;
    }
    return found_singular_endpoint;
}

static bool
contains(const ON_BoundingBox &box, const ON_3dPoint &point)
{
    const double tolerance = 1.0e-10 * std::max(1.0,
	box.Diagonal().Length());
    return point.x >= box.Min().x - tolerance &&
	point.x <= box.Max().x + tolerance &&
	point.y >= box.Min().y - tolerance &&
	point.y <= box.Max().y + tolerance &&
	point.z >= box.Min().z - tolerance &&
	point.z <= box.Max().z + tolerance;
}


static bool
check_patch_box(const ON_Surface &surface, const ON_Interval &u, const ON_Interval &v)
{
    ON_BoundingBox box;
    if (!surface_GetBoundingBox(&surface, u, v, box, false) || !box.IsValid())
	return false;
    constexpr int samples = 16;
    for (int i = 0; i <= samples; ++i) {
	for (int j = 0; j <= samples; ++j) {
	    const ON_3dPoint point = surface.PointAt(
		u.ParameterAt(double(i)/samples), v.ParameterAt(double(j)/samples));
	    if (!point.IsValid() || !contains(box, point))
		return false;
	}
    }
    return true;
}


static bool
exercise_ruled_bounding_boxes()
{
    // The two end curves have different heights and tangents. Restrict
    // both parameters inside an interior span, then swap the rulings.
    for (int order : {4, 15}) {
	ON_NurbsSurface strip(3, false, order, 2, order + 2, 2);
	if (!strip.MakeClampedUniformKnotVector(0) ||
		!strip.MakeClampedUniformKnotVector(1))
	    return false;
	for (int i = 0; i < strip.CVCount(0); ++i) {
	    if (!strip.SetCV(i, 0, ON_3dPoint(i, 0, std::sin(i))) ||
		    !strip.SetCV(i, 1, ON_3dPoint(i, 1, std::cos(i))))
		return false;
	}
	const ON_Interval profile(1.25, 1.75), ruling(0.2, 0.6);
	if (!check_patch_box(strip, profile, ruling) || !strip.Transpose() ||
		!check_patch_box(strip, ruling, profile))
	    return false;
    }

    // A skew line sweeps neither a cone nor a cylinder. Include angular
    // extrema away from the endpoints and a non-radian angle domain.
    ON_RevSurface rev;
    rev.m_curve = new ON_LineCurve(ON_3dPoint(4, 0, 1), ON_3dPoint(0, 2, 6));
    rev.m_axis = ON_Line(ON_3dPoint(1, 1, 0), ON_3dPoint(2, 2, 3));
    rev.m_angle = ON_Interval(0.2, 0.2 + ON_PI);
    rev.m_t = ON_Interval(-2, 2);
    const ON_Interval band = rev.Domain(1).ParameterAt(ON_Interval(0.15, 0.85));
    const ON_Interval turn(-1.75, 1.5);
    return check_patch_box(rev, turn, band) && rev.Transpose() &&
	check_patch_box(rev, band, turn);
}


static bool
exercise_revolution_bounding_boxes()
{
    const ON_Sphere sphere(ON_3dPoint::Origin, 1.0);
    std::unique_ptr<ON_RevSurface> surface(sphere.RevSurfaceForm(false, NULL));
    if (!surface)
	return false;

    // A quarter turn across the seam, restricted to the middle half of
    // the meridian, excludes the axis and both poles.  A whole-sphere box
    // would force every ray crossing the sphere to visit every patch.
    const ON_Interval angle = surface->Domain(0);
    const ON_Interval profile = surface->Domain(1);
    const double half_width = angle.Length() / 8.0;
    const ON_Interval turn(angle.Max() - half_width, angle.Max() + half_width);
    const ON_Interval band(profile.ParameterAt(0.25), profile.ParameterAt(0.75));
    ON_BoundingBox box;
    if (!surface_GetBoundingBox(surface.get(), turn, band, box, false) ||
	    !box.IsValid() || box.Min().x <= 0.0 ||
	    box.Min().z <= -sphere.radius || box.Max().z >= sphere.radius)
	return false;

    for (double u : {turn.Min(), angle.Max(), angle.Min() + half_width}) {
	for (double v : {band.Min(), band.Mid(), band.Max()}) {
	    if (!contains(box, surface->PointAt(u, v)))
		return false;
	}
    }
    // The low end of a trim control box can be just below the seam.
    // Adding a period rounds the overhang to a single meridian.
    ON_NurbsSurface nurbs;
    if (!surface->GetNurbForm(nurbs) || !nurbs.IsClosed(0))
	return false;
    const double seam = nurbs.Domain(0).Min();
    const ON_Interval overhang(seam - std::numeric_limits<double>::epsilon(), seam);
    ON_BoundingBox meridian = ON_BoundingBox::EmptyBoundingBox;
    if (!surface_GetBoundingBox(&nurbs, overhang, band, meridian, false) ||
	    !meridian.IsValid())
	return false;
    for (double v : {band.Min(), band.Mid(), band.Max()}) {
	if (!contains(meridian, nurbs.PointAt(seam, v)))
	    return false;
    }
    return true;
}


static bool
exercise_nurbs_span_bounding_boxes()
{
    ON_NurbsSurface surface(3, true, 4, 4, 8, 7);
    if (!surface.MakeClampedUniformKnotVector(0) ||
	    !surface.MakeClampedUniformKnotVector(1))
	return false;
    for (int u = 0; u < surface.CVCount(0); ++u) {
	for (int v = 0; v < surface.CVCount(1); ++v) {
	    const double x = 2.0 * u + 0.15 * v;
	    const double y = 1.7 * v - 0.1 * u;
	    const double z = std::sin(0.4 * u) * std::cos(0.3 * v);
	    const double weight = 1.0 + 0.05 * ((u + 2 * v) % 4);
	    if (!surface.SetCV(u, v, ON_4dPoint(x * weight, y * weight,
		    z * weight, weight)))
		return false;
	}
    }
    if (!surface.IsValid()) return false;

    std::vector<double> spans[2];
    for (int direction = 0; direction < 2; ++direction) {
	spans[direction].resize((size_t)surface.SpanCount(direction) + 1);
	if (!surface.GetSpanVector(direction, spans[direction].data()))
	    return false;
    }

    for (size_t u = 1; u < spans[0].size(); ++u) {
	for (size_t v = 1; v < spans[1].size(); ++v) {
	    const ON_Interval whole_u(spans[0][u - 1], spans[0][u]);
	    const ON_Interval whole_v(spans[1][v - 1], spans[1][v]);
	    const ON_Interval sub_u(whole_u.ParameterAt(0.2),
		whole_u.ParameterAt(0.8));
	    const ON_Interval sub_v(whole_v.ParameterAt(0.15),
		whole_v.ParameterAt(0.7));
	    if (!check_patch_box(surface, sub_u, sub_v))
		return false;
	}
    }

    /* Preserve ordinary grow-box semantics on the optimized path. */
    ON_BoundingBox grown(ON_3dPoint(-100.0, -100.0, -100.0),
	ON_3dPoint(-99.0, -99.0, -99.0));
    const ON_Interval first_u(spans[0][0], spans[0][1]);
    const ON_Interval first_v(spans[1][0], spans[1][1]);
    return surface_GetBoundingBox(&surface, first_u, first_v, grown, true) &&
	contains(grown, ON_3dPoint(-100.0, -100.0, -100.0)) &&
	contains(grown, surface.PointAt(first_u.Mid(), first_v.Mid()));
}


static bool
exercise_collapsed_curve_pullback()
{
    ON_PlaneSurface surface(ON_xy_plane);
    if (!surface.SetExtents(0, ON_Interval(-1.0, 1.0), true) ||
	    !surface.SetExtents(1, ON_Interval(-1.0, 1.0), true) ||
	    !surface.IsValid())
	return false;

    const double tolerance = 1.0e-6;
    ON_LineCurve source_curve(ON_3dPoint(0.0, 0.0, -0.5 * tolerance),
	ON_3dPoint(0.0, 0.0, 0.5 * tolerance));
    if (!source_curve.IsValid())
	return false;

    std::string message;
    PullbackFailureReason failure = PullbackFailureReason::None;
    std::unique_ptr<ON_Curve> parameter_curve(brlcad::pullback_curve(
	&surface, &source_curve, tolerance, tolerance, &message, &failure));
    return !parameter_curve &&
	failure == PullbackFailureReason::ParameterCurveCollapsed;
}


static bool
exercise_validated_curve_pullback()
{
    ON_Circle cylinder_circle(ON_xy_plane, 2.0);
    ON_Cylinder cylinder(cylinder_circle, 5.0);
    ON_NurbsSurface surface;
    if (2 != cylinder.GetNurbForm(surface) || !surface.IsValid())
	return false;

    ON_Plane curve_plane(ON_3dPoint(0.0, 0.0, 2.5),
	ON_3dVector::XAxis, ON_3dVector::YAxis);
    ON_Arc source_arc(ON_Circle(curve_plane, 2.0),
	ON_Interval(0.35, ON_PI + 0.35));
    ON_NurbsCurve source_curve;
    if (!source_arc.GetNurbForm(source_curve) || !source_curve.IsValid())
	return false;
    source_curve.SetDomain(-2.0, 3.0);

    std::string failure;
    std::unique_ptr<ON_Curve> parameter_curve(brlcad::pullback_curve(
	&surface, &source_curve, 1.0e-7, 1.0e-5, &failure));
    if (!parameter_curve || !parameter_curve->IsValid() ||
	    parameter_curve->Dimension() != 2 ||
	    parameter_curve->Domain() != source_curve.Domain()) {
	if (!failure.empty())
	    std::cerr << failure << std::endl;
	return false;
    }

    const ON_Interval domain = parameter_curve->Domain();
    const int sample_count = 32;
    for (int sample = 0; sample <= sample_count; ++sample) {
	const ON_3dPoint uv = parameter_curve->PointAt(domain.ParameterAt(
	    static_cast<double>(sample) / sample_count));
	const ON_3dPoint lifted = surface.PointAt(uv.x, uv.y);
	if (!lifted.IsValid() || fabs(lifted.z - 2.5) > 1.0e-6 ||
		fabs(hypot(lifted.x, lifted.y) - 2.0) > 1.0e-6)
	    return false;
    }
    return true;
}


static bool
exercise_collapsed_surface_bounding_boxes()
{
    ON_PlaneSurface surface(ON_xy_plane);
    surface.SetDomain(0, -2.0, 3.0);
    surface.SetDomain(1, -4.0, 5.0);
    surface.SetExtents(0, surface.Domain(0));
    surface.SetExtents(1, surface.Domain(1));

    ON_BoundingBox line_box = ON_BoundingBox::EmptyBoundingBox;
    if (!surface_GetBoundingBox(&surface, ON_Interval(-1.0, 2.0),
	    ON_Interval(1.25, 1.25), line_box, false) ||
	    !line_box.IsValid() ||
	    line_box.Min().DistanceTo(ON_3dPoint(-1.0, 1.25, 0.0)) >
		1.0e-12 ||
	    line_box.Max().DistanceTo(ON_3dPoint(2.0, 1.25, 0.0)) >
		1.0e-12)
	return false;

    ON_BoundingBox point_box = ON_BoundingBox::EmptyBoundingBox;
    const ON_3dPoint expected_point(0.75, -0.5, 0.0);
    if (!surface_GetBoundingBox(&surface, ON_Interval(0.75, 0.75),
	    ON_Interval(-0.5, -0.5), point_box, false) ||
	    !point_box.IsValid() ||
	    point_box.Min().DistanceTo(expected_point) > 1.0e-12 ||
	    point_box.Max().DistanceTo(expected_point) > 1.0e-12)
	return false;

    ON_Brep brep;
    ON_PlaneSurface *face_surface = new ON_PlaneSurface(surface);
    ON_BrepFace &face = brep.NewFace(brep.AddSurface(face_surface));
    ON_BrepLoop &loop = brep.NewLoop(ON_BrepLoop::outer, face);
    const int first_index = brep.NewVertex(
	ON_3dPoint(-1.0, 1.25, 0.0)).m_vertex_index;
    const int second_index = brep.NewVertex(
	ON_3dPoint(2.0, 1.25, 0.0)).m_vertex_index;
    for (int direction = 0; direction < 2; ++direction) {
	ON_BrepVertex &start = brep.m_V[direction ? second_index :
	    first_index];
	ON_BrepVertex &end = brep.m_V[direction ? first_index :
	    second_index];
	ON_LineCurve *edge_curve = new ON_LineCurve(start.Point(),
	    end.Point());
	const int edge_curve_index = brep.AddEdgeCurve(edge_curve);
	ON_BrepEdge &edge = brep.NewEdge(start, end, edge_curve_index);
	ON_NurbsCurve *trim_curve = new ON_NurbsCurve(2, false, 2, 2);
	trim_curve->SetCV(0, ON_3dPoint(start.Point().x, 1.25, 0.0));
	trim_curve->SetCV(1, ON_3dPoint(end.Point().x, 1.25, 0.0));
	trim_curve->MakeClampedUniformKnotVector();
	trim_curve->SetDomain(0.0, 1.0);
	const int trim_curve_index = brep.AddTrimCurve(trim_curve);
	ON_BrepTrim &trim = brep.NewTrim(edge, false, loop,
	    trim_curve_index);
	trim.m_type = ON_BrepTrim::boundary;
	trim.m_iso = ON_Surface::x_iso;
    }

    ON_BoundingBox face_box = ON_BoundingBox::EmptyBoundingBox;
    return face_GetBoundingBox(face, face_box, false) &&
	face_box.IsValid() &&
	face_box.Min().DistanceTo(ON_3dPoint(-1.0, 1.25, 0.0)) <=
	    1.0e-12 &&
	face_box.Max().DistanceTo(ON_3dPoint(2.0, 1.25, 0.0)) <=
	    1.0e-12;
}


static bool
exercise_analytic_revsurface_closest_point()
{
    auto verify_surface = [](const ON_Surface *surf, double tol) -> bool {
	if (!surf || !surf->IsValid())
	    return false;
	const ON_Interval udom = surf->Domain(0);
	const ON_Interval vdom = surf->Domain(1);
	brlcad::PullbackContext ctx;
	for (int iu = 0; iu <= 6; ++iu) {
	    const double u = udom.ParameterAt(static_cast<double>(iu) / 6.0);
	    for (int iv = 0; iv <= 4; ++iv) {
		const double v = vdom.ParameterAt(static_cast<double>(iv) / 4.0);
		const ON_3dPoint target = surf->PointAt(u, v);
		ON_2dPoint uv = ON_2dPoint::UnsetPoint;
		ON_3dPoint lift = ON_3dPoint::UnsetPoint;
		double dist = DBL_MAX;
		if (!ctx.SurfaceClosestPoint(surf, target, uv, lift, dist, 0,
			1.0e-9, tol))
		    return false;
		if (dist > tol || lift.DistanceTo(target) > tol)
		    return false;

		/* Seeded query with unwrapped periodic seed must preserve branch. */
		ON_2dPoint seed(u + (surf->IsClosed(0) ? 2.0 * udom.Length() : 0.0) + 0.01,
		    v + (surf->IsClosed(1) ? -1.0 * vdom.Length() : 0.0) - 0.01);
		ON_2dPoint suv = ON_2dPoint::UnsetPoint;
		ON_3dPoint slift = ON_3dPoint::UnsetPoint;
		double sdist = DBL_MAX;
		if (!ctx.SurfaceClosestPointFromSeed(surf, target, seed, suv,
			slift, sdist, tol))
		    return false;
		if (sdist > tol || slift.DistanceTo(target) > tol)
		    return false;
	    }
	}
	/* Point far off surface must return false with finite closest point. */
	const ON_3dPoint far_pt(1000.0, -500.0, 250.0);
	ON_2dPoint fuv = ON_2dPoint::UnsetPoint;
	ON_3dPoint flift = ON_3dPoint::UnsetPoint;
	double fdist = DBL_MAX;
	if (ctx.SurfaceClosestPoint(surf, far_pt, fuv, flift, fdist, 0,
		1.0e-9, 1.0e-5))
	    return false;
	if (!fuv.IsValid() || !flift.IsValid() || !(fdist > 100.0 && fdist < DBL_MAX))
	    return false;
	return true;
    };

    ON_Cylinder cyl(ON_Circle(ON_xy_plane, 3.5), 10.0);
    std::unique_ptr<ON_RevSurface> cyl_s(cyl.RevSurfaceForm());
    if (!verify_surface(cyl_s.get(), 1.0e-6))
	return false;

    // A point just before the periodic seam must not project onto
    // the opposite ruling. This offset lies between the old radian
    // and turn-based endpoint tolerances.
    constexpr double seam_offset = 3.0e-12;
    constexpr double lift_tolerance = 1.0e-9;
    const ON_3dPoint near_seam = cyl_s->PointAt(
	cyl_s->Domain(0).Max() - seam_offset, cyl_s->Domain(1).Mid());
    brlcad::PullbackContext seam_context;
    ON_2dPoint uv;
    ON_3dPoint lift;
    double distance = DBL_MAX;
    if (!seam_context.SurfaceClosestPoint(cyl_s.get(), near_seam, uv, lift,
		distance, 0, lift_tolerance, lift_tolerance) ||
	    lift.DistanceTo(near_seam) > lift_tolerance)
	return false;

    ON_Sphere sph(ON_3dPoint(1.0, -2.0, 3.0), 4.0);
    std::unique_ptr<ON_RevSurface> sph_s(sph.RevSurfaceForm(false, nullptr));
    if (!verify_surface(sph_s.get(), 1.0e-6))
	return false;

    ON_Torus tor(ON_xy_plane, 6.0, 1.5);
    std::unique_ptr<ON_RevSurface> tor_s(tor.RevSurfaceForm());
    if (!verify_surface(tor_s.get(), 1.0e-6))
	return false;

    /* Partial revolution (quarter cylinder). */
    cyl_s->SetAngleRadians(0.25, 1.75);
    if (!verify_surface(cyl_s.get(), 1.0e-6))
	return false;

    /* Horn/degenerate torus represented with a rational ON_NurbsCurve profile. */
    ON_Plane prof_plane(ON_3dPoint(2.0, 0.0, 0.0), ON_3dVector::XAxis, ON_3dVector::ZAxis);
    ON_Circle prof_circle(prof_plane, 2.0);
    ON_NurbsCurve *prof_nurbs = ON_NurbsCurve::New();
    if (!prof_circle.GetNurbForm(*prof_nurbs)) {
	delete prof_nurbs;
	return false;
    }
    std::unique_ptr<ON_RevSurface> horn_s(ON_RevSurface::New());
    horn_s->m_curve = prof_nurbs;
    horn_s->m_axis = ON_Line(ON_3dPoint::Origin, ON_3dPoint(0.0, 0.0, 1.0));
    horn_s->SetAngleRadians(0.0, 2.0 * ON_PI);
    horn_s->m_t.Set(0.0, 2.0 * ON_PI);
    horn_s->BoundingBox();
    if (!verify_surface(horn_s.get(), 1.0e-6))
	return false;

    return true;
}


int
main(int, const char **argv)
{
    const unsigned int worker_count = 8;
    std::atomic<bool> valid(true);

    bu_setprogname(argv[0]);

    /* Disabling a CPU-work deadline must not disable independent stall
     * cancellation, and the caller must be able to distinguish the reason. */
    brlcad::SetPullbackWorkLimit(NULL, NULL, 0, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (!poll_until_cancelled() ||
	    !brlcad::PullbackWorkStalled() ||
	    brlcad::PullbackWorkDeadlineExpired()) {
	std::cerr << "stall-only cancellation check failed" << std::endl;
	valid.store(false);
    }
    brlcad::ClearPullbackWorkLimit();

    /* A worker that is descheduled or blocked must not spend its geometry
     * budget.  The same bounded busy loop must eventually consume it. */
    brlcad::SetPullbackWorkLimit(NULL, NULL, 10, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    if (brlcad::PullbackWorkCancelled() ||
	    brlcad::PullbackWorkDeadlineExpired()) {
	std::cerr << "sleep consumed CPU-work budget" << std::endl;
	valid.store(false);
    }
    volatile double work = 1.0;
    const std::chrono::steady_clock::time_point work_ceiling =
	std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!brlcad::PullbackWorkCancelled() &&
	    std::chrono::steady_clock::now() < work_ceiling) {
	for (int iteration = 1; iteration <= 10000; ++iteration)
	    work += std::sin(work + static_cast<double>(iteration));
    }
    if (!brlcad::PullbackWorkDeadlineExpired()) {
	std::cerr << "busy loop did not consume CPU-work budget" << std::endl;
	valid.store(false);
    }
    brlcad::ClearPullbackWorkLimit();

    /* Nested workers join one critical-path budget instead of restarting an
     * independent timer. */
    const brlcad::PullbackWorkBudgetHandle shared_budget =
	brlcad::CreatePullbackWorkBudget(10);
    brlcad::SetPullbackWorkLimit(NULL, NULL, shared_budget, 0);
    std::thread budget_helper([shared_budget]() {
	brlcad::SetPullbackWorkLimit(NULL, NULL, shared_budget, 0);
	volatile double helper_work = 1.0;
	const std::chrono::steady_clock::time_point helper_ceiling =
	    std::chrono::steady_clock::now() + std::chrono::seconds(2);
	while (!brlcad::PullbackWorkCancelled() &&
		std::chrono::steady_clock::now() < helper_ceiling) {
	    for (int iteration = 1; iteration <= 10000; ++iteration)
		helper_work += std::cos(helper_work +
		    static_cast<double>(iteration));
	}
	brlcad::ClearPullbackWorkLimit();
    });
    budget_helper.join();
    if (!poll_until_cancelled() ||
	    !brlcad::PullbackWorkDeadlineExpired()) {
	std::cerr << "shared worker CPU-work budget did not expire" << std::endl;
	valid.store(false);
    }
    brlcad::ClearPullbackWorkLimit();

    /* A completed operation refreshes only the no-progress timer. */
    brlcad::SetPullbackWorkLimit(NULL, NULL, 0, 50);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    brlcad::PullbackWorkProgress();
    if (brlcad::PullbackWorkCancelled() || brlcad::PullbackWorkStalled()) {
	std::cerr << "progress heartbeat did not refresh stall timer" << std::endl;
	valid.store(false);
    }
    brlcad::ClearPullbackWorkLimit();

    brlcad::SetPullbackWorkLimit(NULL, NULL, 0, 50);
    brlcad::PropagatePullbackWorkStop(false, true);
    if (!brlcad::PullbackWorkStalled() ||
	    brlcad::PullbackWorkDeadlineExpired()) {
	std::cerr << "propagated stall reason was not preserved" << std::endl;
	valid.store(false);
    }
    brlcad::ClearPullbackWorkLimit();
    std::vector<std::thread> workers;
    workers.reserve(worker_count);
    for (unsigned int worker = 0; worker < worker_count; ++worker) {
	workers.emplace_back([worker, &valid]() {
	    if (!exercise_context(worker)) {
		std::cerr << "parallel plane context failed for worker " << worker
		    << std::endl;
		valid.store(false);
	    }
	});
    }
    for (std::thread &worker : workers)
	worker.join();

    /* The source-compatible adapter must remain usable without a context. */
    ON_PlaneSurface surface(ON_xy_plane);
    surface.SetDomain(0, -1.0, 1.0);
    surface.SetDomain(1, -1.0, 1.0);
    surface.SetExtents(0, surface.Domain(0));
    surface.SetExtents(1, surface.Domain(1));
    ON_2dPoint uv = ON_2dPoint::UnsetPoint;
    ON_3dPoint lifted = ON_3dPoint::UnsetPoint;
    double distance = ON_DBL_QNAN;
    if (!surface_GetClosestPoint3dFirstOrder(&surface, ON_3dPoint(0.25, -0.5, 0.0),
	    uv, lifted, distance, 0, 1.0e-9, 1.0e-7)) {
	std::cerr << "source-compatible closest-point adapter failed" << std::endl;
	valid.store(false);
    }

    uv = ON_2dPoint::UnsetPoint;
    lifted = ON_3dPoint::UnsetPoint;
    distance = ON_DBL_QNAN;
    const ON_3dPoint midpoint = surface.PointAt(0.0, 0.0);
    if (!surface_GetClosestPoint3dFirstOrder(&surface, midpoint, uv, lifted,
	    distance, 0, 1.0e-9, 1.0e-7) || !uv.IsValid() ||
	    !lifted.IsValid() || uv.DistanceTo(ON_2dPoint(0.0, 0.0)) > 1.0e-7 ||
	    lifted.DistanceTo(midpoint) > 1.0e-7 || distance > 1.0e-7) {
	std::cerr << "midpoint closest-point adapter failed" << std::endl;
	valid.store(false);
    }

    /* A closed adaptive sample ring must not acquire opposing endpoint
     * tangents merely because the local cubic fitter treats it as open. */
    ON_2dPointArray closed_samples;
    closed_samples.Append(ON_2dPoint(1.0, 0.0));
    closed_samples.Append(ON_2dPoint(0.0, 1.0));
    closed_samples.Append(ON_2dPoint(-1.0, 0.0));
    closed_samples.Append(ON_2dPoint(0.0, -1.0));
    closed_samples.Append(ON_2dPoint(1.0, 0.0));
    ON_Curve *closed_curve = interpolateCurve(closed_samples);
    if (!closed_curve || !closed_curve->IsValid() || !closed_curve->IsClosed() ||
	    closed_curve->Dimension() != 2) {
	valid.store(false);
    } else {
	ON_3dVector start_tangent = closed_curve->TangentAt(closed_curve->Domain().Min());
	ON_3dVector end_tangent = closed_curve->TangentAt(closed_curve->Domain().Max());
	if (!start_tangent.Unitize() || !end_tangent.Unitize() ||
		start_tangent * end_tangent < 0.0)
	    valid.store(false);
    }
    delete closed_curve;

    if (!exercise_plane_parameters())
	std::cerr << "plane parameter projection failed" << std::endl,
	valid.store(false);

    /* A successful open-surface refinement contains more UV samples than the
     * original parameter/distance arrays.  Exercise that path directly so
     * bounds-checked and sanitizer builds catch cross-indexing the arrays. */
    if (!exercise_adaptive_pullback_refinement())
	std::cerr << "adaptive pullback refinement failed" << std::endl,
	valid.store(false);

    /* A 3-D trim lying inside a periodic surface must yield a validated 2-D
     * parameter curve, not merely a set of individually projected points. */
    if (!exercise_validated_curve_pullback())
	std::cerr << "validated curve pullback failed" << std::endl,
	valid.store(false);

    /* A source boundary which lies within tolerance of one surface point has
     * no usable parametric span.  Report that case explicitly so an importer
     * can make a bounded topology decision. */
    if (!exercise_collapsed_curve_pullback())
	std::cerr << "collapsed curve pullback classification failed" << std::endl,
	valid.store(false);

    /* Related edge jobs may share immutable surface span boxes without
     * sharing mutable closest-point state or rebuilding the cache. */
    if (!exercise_shared_surface_cache())
	std::cerr << "shared surface cache failed" << std::endl,
	valid.store(false);

    /* Newton continuity may retain an integral-period UV image, but a closed
     * OpenNURBS surface must always be evaluated in its declared domain. */
    if (!exercise_unwrapped_periodic_seed())
	std::cerr << "unwrapped periodic seed failed" << std::endl,
	valid.store(false);

    /* A finite cone whose profile starts at its apex must retain conservative
     * span bounds and converge for exact points on its ordinary nappe. */
    if (!exercise_one_nappe_cone_closest_point())
	std::cerr << "one-nappe cone closest-point check failed" << std::endl,
	valid.store(false);

    /* UV proximity alone cannot prove that a sample lies on a singular side;
     * the proposed snap must also preserve its represented 3-D point. */
    if (!exercise_narrow_singular_domain_guard())
	std::cerr << "narrow singular-domain guard failed" << std::endl,
	valid.store(false);

    /* A pole endpoint has no unique parameter in the varying direction; use
     * its adjacent sample to keep the recovered trim on the intended branch. */
    if (!exercise_singular_endpoint_pullback())
	std::cerr << "singular endpoint pullback failed" << std::endl,
	valid.store(false);

    /* NURBS sub-span bounds must remain conservative while avoiding a copy of
     * the complete surface for each prepared span. */
    if (!exercise_nurbs_span_bounding_boxes())
	std::cerr << "NURBS span bounding-box check failed" << std::endl,
	valid.store(false);

    if (!exercise_revolution_bounding_boxes())
	std::cerr << "revolution patch bounding-box check failed" << std::endl,
	valid.store(false);

    if (!exercise_ruled_bounding_boxes())
	std::cerr << "ruled patch bounding-box check failed" << std::endl,
	valid.store(false);

    /* Degenerate but valid imported faces can have a collapsed trim-domain
     * direction.  Their line or point image still has a finite 3-D bound. */
    if (!exercise_collapsed_surface_bounding_boxes())
	std::cerr << "collapsed surface bounding-box check failed" << std::endl,
	valid.store(false);

    if (!exercise_analytic_revsurface_closest_point())
	std::cerr << "analytic revsurface closest-point check failed" << std::endl,
	valid.store(false);

    return valid.load() ? 0 : 1;
}

/*
 * Local Variables:
 * tab-width: 8
 * mode: C++
 * c-file-style: "stroustrup"
 * indent-tabs-mode: t
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
