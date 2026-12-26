/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#include "common.h"

#include <cfenv>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <memory>

#include "bu/app.h"
#include "bu/log.h"
#include "brep.h"
#include "../boolean_contacts.h"
#include "../boolean_chart.h"

static ON_NurbsCurve
curve(int count, const double (*coordinates)[3], double start, double finish)
{
    ON_NurbsCurve result(2, true, count, count);
    for (int i = 0; i < count; ++i) {
	result.SetCV(i, ON::homogeneous_rational, coordinates[i]);
    }
    for (int i = 0; i < count - 1; ++i) {
	result.SetKnot(i, start);
	result.SetKnot(count - 1 + i, finish);
    }
    return result;
}

static ON_NurbsCurve
scaled(const ON_NurbsCurve &source, int exponent)
{
    ON_NurbsCurve result(source);
    for (int i = 0; i < result.CVCount(); ++i) {
	ON_4dPoint point;
	result.GetCV(i, point);
	const double raw[] = {
	    std::scalbn(point.x, exponent), std::scalbn(point.y, exponent), std::scalbn(point.w, exponent)};
	result.SetCV(i, ON::homogeneous_rational, raw);
    }
    return result;
}

static bool
crossing(const ON_Curve &a, const ON_Curve &b, bool reverse, double expected_parameter)
{
    const double tolerance = 1.0e-10;
    ON_SimpleArray<ON_X_EVENT> events;
    if (!conic_contacts::intersect(reverse ? b : a, reverse ? a : b, tolerance, events) ||
        events.Count() != 1 || events[0].m_type != ON_X_EVENT::ccx_point)
	return false;
    const auto &event = events[0];
    const double conic_parameter = reverse ? event.m_b[0] : event.m_a[0];
    const double reference = std::sqrt(0.5);
    return fabs(conic_parameter - expected_parameter) <= tolerance &&
           fabs(event.m_A[0].x - reference) <= tolerance && fabs(event.m_A[0].y - reference) <= tolerance &&
           event.m_A[0].DistanceTo(event.m_B[0]) <= tolerance;
}

static int
check_conics()
{
    const double weight = std::sqrt(0.5);
    const double quarter_controls[3][3] = {{1, 0, 1}, {weight, weight, weight}, {0, 1, 1}};
    const double diagonal_controls[2][3] = {{0, 0, 0.5}, {2, 2, 2}};
    const auto quarter = curve(3, quarter_controls, -2.0, 6.0);
    const auto diagonal = curve(2, diagonal_controls, 7.0, 11.0);
    for (int exponent : {-400, 0, 400}) {
	for (bool reverse_a : {false, true})
	    for (bool reverse_b : {false, true}) {
		auto a = scaled(quarter, exponent), b = scaled(diagonal, exponent);
		if ((reverse_a && !a.Reverse()) || (reverse_b && !b.Reverse()))
		    return 2;
		for (bool swap : {false, true}) {
		    if (!crossing(a, b, swap, reverse_a ? -2.0 : 2.0)) {
			bu_log("projective crossing failed: exponent%d reverse%d/%d swap%d\n",
			    exponent,
			    reverse_a,
			    reverse_b,
			    swap);
			return 2;
		    }
		}
	    }
    }
    ON_SimpleArray<ON_X_EVENT> events;
    if (conic_contacts::intersect(quarter, quarter, 1.0e-10, events) || events.Count()) {
	bu_log("coincident conic must decline transactionally\n");
	return 3;
    }
    const double parabola_controls[3][3] = {{-1, 1, 1}, {0, -1, 1}, {1, 1, 1}};
    const auto parabola = curve(3, parabola_controls, 0.0, 1.0);
    for (double y : {0.0, 0.25}) {
	const double line_controls[2][3] = {{-1, y, 1}, {1, y, 1}};
	const auto horizontal = curve(2, line_controls, 0.0, 1.0);
	if (conic_contacts::intersect(parabola, horizontal, 1.0e-10, events) || events.Count()) {
	    bu_log("ambiguous/multiple roots must decline transactionally: y%.17g\n", y);
	    return 4;
	}
    }
    if (conic_contacts::intersect(quarter, diagonal, std::numeric_limits<double>::infinity(), events) ||
        events.Count()) {
	bu_log("nonfinite tolerance must decline\n");
	return 5;
    }
    auto excessive = quarter;
    ON_4dPoint first;
    excessive.GetCV(0, first);
    const double tiny[] = {
        std::scalbn(first.x, -200), std::scalbn(first.y, -200), std::scalbn(first.w, -200)};
    excessive.SetCV(0, ON::homogeneous_rational, tiny);
    if (conic_contacts::intersect(excessive, diagonal, 1.0e-10, events) || events.Count()) {
	bu_log("unsafe exact-product exponent spread must decline\n");
	return 6;
    }
    const double endpoint_controls[2][3] = {{0, 0, 1}, {0, 2, 1}};
    const auto endpoint_line = curve(2, endpoint_controls, 0.0, 1.0);
    if (!conic_contacts::intersect(parabola, endpoint_line, 1.0e-10, events) || events.Count() != 1 ||
        fabs(events[0].m_a[0] - 0.5) > 1.0e-10 || !ZERO(events[0].m_b[0])) {
	bu_log("An endpoint on the other curve's interior must not disappear\n");
	return 7;
    }
    events.Empty();
    const double below_controls[2][3] = {{-1, -1, 1}, {1, -1, 1}};
    const auto below = curve(2, below_controls, 0.0, 1.0);
    if (!conic_contacts::intersect(parabola, below, 1.0e-10, events) || events.Count()) {
	bu_log("Separated arcs should certify an empty contact set\n");
	return 8;
    }
    const double curved_controls[3][3] = {{0, 0.5, 1}, {0.5, 0.5, 1}, {1, 0.75, 1}};
    const auto curved = curve(3, curved_controls, 0.0, 1.0);
    const double expected_x = std::sqrt((std::sqrt(1.75) - 1.25) / 0.125);
    if (!conic_contacts::intersect(quarter, curved, 1.0e-10, events) || events.Count() != 1 ||
        fabs(events[0].m_B[0].x - expected_x) > 1.0e-10 ||
        events[0].m_A[0].DistanceTo(events[0].m_B[0]) > 1.0e-10) {
	bu_log("Quadratic/quadratic proper crossing failed\n");
	return 9;
    }
    bg_conic_contacts output{};
    output.count = 2;
    output.parameters[0][0] = 0.125;
    output.parameters[1][1] = 0.875;
    const double backend_line[3][3] = {{0, 0, 0.5}, {2, 2, 2}, {0, 0, 0}};
    const int rounding = std::fegetround();
    const bool changed_rounding = std::fesetround(FE_UPWARD) == 0;
    const bool declined =
        changed_rounding && !bg_bezier2d_conic_intersect(&output, quarter_controls, backend_line, 1, 1.0e-10);
    if (std::fesetround(rounding) || !declined || output.count != 2 ||
        !EQUAL(output.parameters[0][0], 0.125) || !EQUAL(output.parameters[1][1], 0.875)) {
	bu_log("Rounding guard must preserve the caller's output\n");
	return 10;
    }
    bu_log("native conic scaling, reversal, and guarded fallback controls passed\n");
    return 0;
}

static ON_NurbsCurve
line(double start, double finish, double y, double w0, double w1, double t0, double t1)
{
    ON_NurbsCurve curve(2, true, 2, 2);
    const double first[] = {start * w0, y * w0, w0};
    const double last[] = {finish * w1, y * w1, w1};
    curve.SetCV(0, ON::homogeneous_rational, first);
    curve.SetCV(1, ON::homogeneous_rational, last);
    curve.SetKnot(0, t0);
    curve.SetKnot(1, t1);
    return curve;
}

static bool
check_overlap(const ON_Curve &first, const ON_Curve &second, bool reversed, double tolerance)
{
    ON_SimpleArray<ON_X_EVENT> events;
    if (!linear_contacts::intersect(first, first.Domain(), second, second.Domain(), tolerance, events) ||
        events.Count() != 1 || events[0].m_type != ON_X_EVENT::ccx_overlap)
	return false;
    const auto &event = events[0];
    for (int end : {0, 1}) {
	const double expected = (end != reversed) ? 10.0 : 2.0;
	if (fabs(event.m_A[end].x - expected) > tolerance || fabs(event.m_B[end].x - expected) > tolerance ||
	    event.m_A[end].DistanceTo(event.m_B[end]) > tolerance)
	    return false;
    }
    const double a_start = -3.0 + 8.0 / 17.0;
    const double a_expected[] = {a_start, 5.0};
    const double b_expected[] = {6.0, 4.0};
    for (int end : {0, 1}) {
	const int position = reversed ? 1 - end : end;
	if (fabs(event.m_a[end] - (reversed ? b_expected[position] : a_expected[position])) > tolerance ||
	    fabs(event.m_b[end] - (reversed ? a_expected[position] : b_expected[position])) > tolerance)
	    return false;
    }
    return true;
}

static int
check_linear_intervals()
{
    const double tolerance = 1.0e-9;
    const auto a = line(0.0, 10.0, 0.0, 0.5, 2.0, -3.0, 5.0);
    const auto b = line(12.0, 2.0, tolerance / 8.0, 2.0, 0.5, 2.0, 6.0);
    if (!check_overlap(a, b, false, tolerance) || !check_overlap(b, a, true, tolerance)) {
	bu_log("rational native overlap failed\n");
	return 2;
    }
    ON_SimpleArray<ON_X_EVENT> events;
    const double a_middle = -3.0 + 8.0 / 7.0;
    const double b_middle = 2.0 + 4.0 * (16.0 / 17.0);
    if (!linear_contacts::intersect(
            a, ON_Interval(a_middle, 5.0), b, ON_Interval(b_middle, 6.0), tolerance, events) ||
        events.Count() != 1 || events[0].m_type != ON_X_EVENT::ccx_point ||
        fabs(events[0].m_A[0].x - 4.0) > tolerance || fabs(events[0].m_B[0].x - 4.0) > tolerance) {
	bu_log("restricted native endpoint contact failed\n");
	return 3;
    }
    events.Empty();
    const auto separate = line(10.0 + 10.0 * tolerance, 12.0, 0.0, 1.0, 1.0, 0.0, 1.0);
    if (!linear_contacts::intersect(a, a.Domain(), separate, separate.Domain(), tolerance, events) ||
        events.Count() != 0) {
	bu_log("separated line intervals failed\n");
	return 4;
    }
    const auto displaced = line(2.0, 12.0, tolerance, 1.0, 1.0, 0.0, 1.0);
    if (linear_contacts::intersect(a, a.Domain(), displaced, displaced.Domain(), tolerance, events)) {
	bu_log("unsupported separated supports were accepted\n");
	return 5;
    }
    const auto short_overlap = line(10.0 - 4.0 * tolerance, 12.0, 0.0, 1.0, 1.0, 0.0, 1.0);
    if (!linear_contacts::intersect(
            a, a.Domain(), short_overlap, short_overlap.Domain(), tolerance, events) ||
        events.Count() != 1 || events[0].m_type != ON_X_EVENT::ccx_overlap ||
        !(events[0].m_a[1] > events[0].m_a[0])) {
	bu_log("resolvable short overlap was collapsed\n");
	return 6;
    }
    bu_log("rational native overlap and restricted contacts passed\n");
    return 0;
}

static bool
check_unclamped_span()
{
    // The uniform B-spline dips below zero, while the Bezier curve
    // with the same raw controls stays above it. Misreading that
    // basis can certify an empty set despite two real crossings.
    ON_NurbsCurve span(2, false, 3, 3);
    span.SetCV(0, ON_3dPoint(-1.0, 1.0, 0.0));
    span.SetCV(1, ON_3dPoint(0.0, -1.0, 0.0));
    span.SetCV(2, ON_3dPoint(1.0, 1.0, 0.0));
    for (int i = 0; i < span.KnotCount(); ++i)
	span.SetKnot(i, i - 1.0);
    const double depth = 0.4, tolerance = 1.0e-10;
    const ON_LineCurve horizontal(ON_2dPoint(-1.0, -depth), ON_2dPoint(1.0, -depth));
    const double root = 0.5 * (1.0 - std::sqrt(1.0 - 2.0 * depth));
    if (!span.IsValid() || span.SpanCount() != 1 || span.IsClamped() ||
	std::fabs(span.PointAt(root).y + depth) > tolerance)
	return false;
    ON_SimpleArray<ON_X_EVENT> events;
    return !conic_contacts::intersect(span, horizontal, tolerance, events) &&
	!conic_contacts::intersect(horizontal, span, tolerance, events) && events.Count() == 0;
}


static bool
check_chart_bounds()
{
    const double width = 10.0, roundoff_factor = 64.0;
    const double roundoff = roundoff_factor * ON_EPSILON;
    const ON_BoundingBox bounds(ON_3dPoint(0.0, 0.0, 0.0), ON_3dPoint(1.0, 1.0, 0.0));
    for (bool nonuniform : {false, true}) {
	const double ratio = nonuniform ? 10.0 : 1.0;
	double reference = 0.0;
	bool have_reference = false;
	for (double origin : {0.0, 1.0e7}) {
	    for (int exponent : {-400, 0, 400}) {
		ON_NurbsSurface surface(3, true, 2, 2, 2, 2);
		for (int u : {0, 1}) {
		    for (int v : {0, 1}) {
			const double weight = std::scalbn(u ? ratio : 1.0, exponent);
			surface.SetCV(u, v, ON_4dPoint((origin + u * width) * weight,
			    (-2.0 * origin + v * width) * weight, 3.0 * origin * weight, weight));
		    }
		    surface.SetKnot(u, 0, 0.0);
		    surface.SetKnot(u, 1, 1.0);
		}
		if (!surface.IsValid())
		    return false;
		const double bound = winding_chart_lipschitz(surface, bounds);
		const double inverse = winding_chart_inverse_lipschitz(surface, bounds);
		if (!(bound > 0.0) || !std::isfinite(bound) ||
		    !std::isfinite(inverse) || inverse < 0.0 || (!nonuniform && !(inverse > 0.0)))
		    return false;
		// This separable chart has minimum speed width/ratio. A
		// positive inverse bound must cover that speed everywhere.
		if (inverse > 0.0 && inverse < ratio / width * (1.0 - roundoff))
		    return false;
		if (have_reference && std::fabs(bound - reference) > roundoff * reference)
		    return false;
		reference = bound;
		have_reference = true;
		const int samples = 8;
		for (int u = 0; u <= samples; ++u) {
		    for (int v = 0; v <= samples; ++v) {
			ON_3dPoint point;
			ON_3dVector du, dv;
			if (!surface.Ev1Der(double(u) / samples, double(v) / samples, point, du, dv) ||
			    du.Length() + dv.Length() > bound * (1.0 + roundoff))
			    return false;
		    }
		}
	    }
	}
    }
    return true;
}


// The NURBS form of a surface of revolution has a different
// angular parameter. Test both native directions and a rescaled turn.
static bool
check_revolution_chart()
{
    const double radius = 10.0;
    const ON_Plane meridian(ON_3dPoint::Origin, -ON_3dVector::ZAxis, ON_3dVector::XAxis);
    ON_RevSurface shell;
    ON_NurbsCurve *profile = ON_NurbsCurve::New();
    shell.m_curve = profile;
    shell.m_axis = ON_Line(ON_3dPoint::Origin, ON_3dPoint(0.0, 0.0, 1.0));
    shell.m_angle = ON_Interval(0.0, 2.0 * ON_PI);
    shell.m_t = ON_Interval(0.0, 1.0);
    if (!ON_Ellipse(meridian, 2.0 * radius, radius).GetNurbForm(*profile) ||
	!profile->Trim(ON_Interval(0.0, ON_PI)) || !shell.IsValid())
	return false;

    for (bool transpose : {false, true}) {
	if (transpose && !shell.Transpose())
	    return false;
	const auto u = shell.Domain(0), v = shell.Domain(1);
	ON_BoundingBox extent(ON_3dPoint(u.Min(), v.Min(), 0.0), ON_3dPoint(u.Max(), v.Max(), 0.0));
	const double bound = winding_chart_lipschitz(shell, extent);
	const double limit = boolean_coordinate_roundoff_tolerance(shell.BoundingBox());
	const double budget = winding_chart_budget(&shell, extent, limit, limit);
	if (!(bound > 0.0) || !(budget > 0.0) || budget > limit)
	    return false;
	const int samples = 8;
	for (int i = 0; i <= samples; ++i) {
	    ON_3dPoint point;
	    ON_3dVector du, dv;
	    const double fraction = double(i) / samples;
	    if (!shell.Ev1Der(u.ParameterAt(fraction), v.ParameterAt(fraction), point, du, dv) ||
		du.Length() > winding_revolution_bound(shell, extent, ON_2dVector(1.0, 0.0)) ||
		dv.Length() > winding_revolution_bound(shell, extent, ON_2dVector(0.0, 1.0)) ||
		du.Length() + dv.Length() > bound || std::hypot(du.Length(), dv.Length()) * budget > limit)
		return false;
	}
	extent.m_max.x += u.Length();
	if (winding_chart_budget(&shell, extent, limit, limit) > 0.0)
	    return false;
    }
    return true;
}


static bool
check_planar_coordinates(const ON_Surface &surface)
{
    const ON_BoundingBox bounds(ON_3dPoint(-3.0, 2.0, 0.0), ON_3dPoint(5.0, 6.0, 0.0));
    const double roundoff = boolean_coordinate_roundoff_tolerance(surface.BoundingBox());
    BooleanPlanarCoordinates coordinates;
    if (!coordinates.Initialize(surface, bounds, roundoff))
	return false;
    // A positive rational curve exercises nonuniform native parameters.
    const double controls[3][3] = {{-1.0, 1.25, 0.5}, {6.0, 6.5, 2.0}, {6.0, 8.25, 1.5}};
    const auto native = curve(3, controls, -7.0, 11.0);
    for (bool reverse : {false, true}) {
	ON_NurbsCurve expected(native);
	if ((reverse && !expected.Reverse()) || !expected.SetUserString(L"boundary", L"native trim"))
	    return false;
	ON_Curve *working = expected.DuplicateCurve();
	const bool restored = working && working->Transform(coordinates.forward) &&
	    coordinates.Restore(working, roundoff);
	std::unique_ptr<ON_Curve> owned(working);
	ON_wString tag;
	if (!restored || !working->IsValid() || working->Domain() != expected.Domain() ||
	    !working->GetUserString(L"boundary", tag) || tag != L"native trim")
	    return false;
	const int samples = 16;
	for (int i = 0; i <= samples; ++i) {
	    const double t = expected.Domain().ParameterAt(static_cast<double>(i) / samples);
	    const auto a = expected.PointAt(t), b = working->PointAt(t);
	    if (surface.PointAt(a.x, a.y).DistanceTo(surface.PointAt(b.x, b.y)) > roundoff)
		return false;
	}
    }
    // A model-resolved interval can become invalid as a LineCurve in
    // the compressed native chart. Restoration must retain both ends.
    const double length = 4.0 * ON_ZERO_TOLERANCE;
    ON_Curve *short_curve = new ON_LineCurve(ON_2dPoint(0.0, 0.0), ON_2dPoint(0.0, length));
    const bool restored = short_curve->SetDomain(-7.0, 11.0) &&
	short_curve->SetUserString(L"boundary", L"short native interval") &&
	coordinates.Restore(short_curve, roundoff);
    std::unique_ptr<ON_Curve> owned(short_curve);
    ON_wString tag;
    if (!restored || !short_curve->IsValid() || ON_LineCurve::Cast(short_curve) ||
	short_curve->Domain() != ON_Interval(-7.0, 11.0) ||
	!short_curve->GetUserString(L"boundary", tag) || tag != L"short native interval")
	return false;
    const ON_3dPoint first = coordinates.forward * short_curve->PointAtStart();
    const ON_3dPoint last = coordinates.forward * short_curve->PointAtEnd();
    return first.DistanceTo(ON_3dPoint::Origin) <= roundoff &&
	last.DistanceTo(ON_3dPoint(0.0, length, 0.0)) <= roundoff &&
	first.DistanceTo(last) > roundoff;
}


static bool
check_planar_coordinate_bounds()
{
    const double long_side = 1024.0, shear = 0.375;
    for (double origin : {0.0, 10320.0}) {
	ON_NurbsSurface patch(3, false, 2, 2, 2, 2);
	for (int u : {0, 1}) {
	    for (int v : {0, 1})
		patch.SetCV(u, v, ON_3dPoint(origin + u + shear * v, -origin + long_side * v, 31.0));
	}
	if (!patch.SetKnot(0, 0, -3.0) || !patch.SetKnot(0, 1, 5.0) ||
	    !patch.SetKnot(1, 0, 2.0) || !patch.SetKnot(1, 1, 6.0) ||
	    !patch.IsValid() || !check_planar_coordinates(patch))
	    return false;
	ON_PlaneSurface plane(ON_Plane(ON_3dPoint(origin, -origin, 31.0),
	    ON_3dVector(0.6, 0.8, 0.0), ON_3dVector(-0.8, 0.6, 0.0)));
	if (!plane.SetExtents(0, ON_Interval(-4.0, 4.0), true) ||
	    !plane.SetExtents(1, ON_Interval(-long_side / 2.0, long_side / 2.0), true) ||
	    !plane.SetDomain(0, -3.0, 5.0) || !plane.SetDomain(1, 2.0, 6.0) ||
	    !check_planar_coordinates(plane))
	    return false;
    }
    // A small fourth-corner residual can grow beyond the original
    // patch. The active rectangle, rather than its old domain, must
    // bound the discrepancy from the working plane.
    ON_NurbsSurface twisted(3, false, 2, 2, 2, 2);
    for (int u : {0, 1}) {
	for (int v : {0, 1})
	    twisted.SetCV(u, v, ON_3dPoint(u, v, u * v * ON_ZERO_TOLERANCE / 4.0));
	twisted.SetKnot(u, 0, 0.0);
	twisted.SetKnot(u, 1, 1.0);
    }
    AffinePlanarSurface mapping;
    const ON_BoundingBox extended(ON_3dPoint::Origin, ON_3dPoint(long_side, long_side, 0.0));
    const double roundoff = boolean_coordinate_roundoff_tolerance(twisted.BoundingBox());
    BooleanPlanarCoordinates coordinates;
    if (!twisted.IsValid() || !affine_planar_surface_mapping(&twisted, mapping) ||
	coordinates.Initialize(twisted, extended, roundoff))
	return false;
    ON_NurbsSurface rational(twisted);
    if (!rational.MakeRational() || !rational.SetWeight(1, 1, 2.0) ||
	coordinates.Initialize(rational, extended, roundoff))
	return false;
    return true;
}


int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 1)
	return 1;
    if (check_linear_intervals())
	return 2;
    if (check_conics())
	return 3;
    if (!check_unclamped_span()) {
	bu_log("Unclamped spans require the general curve-intersection path\n");
	return 4;
    }
    if (!check_chart_bounds()) {
	bu_log("Chart bounds must cover derivatives independently of projective scale and translation\n");
	return 5;
    }
    if (!check_planar_coordinate_bounds()) {
	bu_log("Planar coordinates must preserve native intervals and bound the full active image\n");
	return 6;
    }
    if (!check_revolution_chart()) {
	bu_log("Revolution bounds must account for the native angular parameter\n");
	return 7;
    }
    return 0;
}
