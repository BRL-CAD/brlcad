/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#include "common.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <memory>

#include "bu/app.h"
#include "bu/log.h"

#include "brep.h"
#include "brep/intersect.h"

#include "../brep_defines.h"
#include "../nurbs_overlap.h"


static const int EXPECTED_OVERLAP_COUNT = 2;
static const double FIRST_OVERLAP_Y = 0.0;
static const double SECOND_OVERLAP_Y = 10.0;
static const double OVERLAP_START_X = 1.0;
static const double OVERLAP_END_X = 3.0;
static const double ROUTE_DEPTH = -4.0;
static const double ROUTE_LEFT_X = -2.0;
static const double ROUTE_HEIGHT = 12.0;
static const double CSI_ROUTE_ELEVATION = 2.0;
static const double CSI_SURFACE_MIN_PARAMETER = -4.0;
static const double CSI_SURFACE_MAX_U_PARAMETER = 4.0;
static const int CCI_SUBDIVISION_COUNT = 1 << (MAX_CCI_DEPTH + 1);
static const int CCI_FALSE_OVERLAP_SAMPLES = 16;
static const int CCI_FALSE_OVERLAP_SEGMENTS_PER_SAMPLE = 2;
static const double CCI_FALSE_OVERLAP_HEIGHT = 1.0;
static const double CURVED_OVERLAP_RADIUS = 1.0;
static const double NEAR_LINEAR_CURVE_HEIGHT = INTERSECTION_TOL * 0.25;


static bool
is_expected_overlap(const ON_X_EVENT &event, double expected_y)
{
    const ON_3dPoint first_point = event.m_A[0];
    const ON_3dPoint second_point = event.m_A[1];
    if (std::fabs(first_point.y - expected_y) > INTERSECTION_TOL ||
	std::fabs(second_point.y - expected_y) > INTERSECTION_TOL) {
	return false;
    }

    ON_Interval x_range(first_point.x, second_point.x);
    x_range.MakeIncreasing();
    return std::fabs(x_range.Min() - OVERLAP_START_X) <= INTERSECTION_TOL &&
	std::fabs(x_range.Max() - OVERLAP_END_X) <= INTERSECTION_TOL;
}


static int
check_line_overlap(const ON_LineCurve &edge, const ON_LineCurve &other,
    const ON_3dPoint &start)
{
    ON_SimpleArray<ON_X_EVENT> events;
    if (ON_Intersect(&edge, &other, events, INTERSECTION_TOL) != 1 ||
	events.Count() != 1 || events[0].m_type != ON_X_EVENT::ccx_overlap ||
	events[0].m_A[0].DistanceTo(start) > INTERSECTION_TOL ||
	events[0].m_A[1].DistanceTo(edge.PointAtEnd()) > INTERSECTION_TOL)
    {
	bu_log("Incorrect line overlap extent\n");
	return 1;
    }
    const ON_X_EVENT &event = events[0];
    for (int i = 0; i < 2; ++i) {
	if (event.m_A[i].DistanceTo(event.m_B[i]) > INTERSECTION_TOL ||
	    other.PointAt(event.m_b[i]).DistanceTo(event.m_B[i]) > INTERSECTION_TOL)
	{
	    bu_log("Mismatched line overlap endpoint %d\n", i);
	    return 1;
	}
    }
    return 0;
}


static int
check_line_overlap_endpoints()
{
    const ON_LineCurve edge(ON_3dPoint::Origin, ON_3dPoint(1.0, 0.0, 0.0));
    const ON_3dPoint midpoint(0.5, 0.0, 0.0);
    const double offset = NEAR_LINEAR_CURVE_HEIGHT;
    ON_LineCurve partial(ON_3dPoint(0.5, offset, 0.0), ON_3dPoint(1.5, offset, 0.0));
    ON_LineCurve full(edge);
    if (!partial.SetDomain(-2.0, 4.0) || !full.Reverse())
	return 1;
    int failures = check_line_overlap(edge, partial, midpoint);
    if (!partial.Reverse())
	return 1;
    return failures + check_line_overlap(edge, partial, midpoint) +
	check_line_overlap(edge, full, ON_3dPoint::Origin);
}


static int
check_shallow_contact(const ON_LineCurve &rim, const ON_LineCurve &cut,
    const ON_3dPoint &point)
{
    for (int order : {0, 1}) {
	const ON_Curve *a = order ? &cut : &rim;
	const ON_Curve *b = order ? &rim : &cut;
	ON_SimpleArray<ON_X_EVENT> events;
	if (ON_Intersect(a, b, events, INTERSECTION_TOL) != 1 ||
	    events.Count() != 1 || events[0].m_type != ON_X_EVENT::ccx_point ||
	    a->PointAt(events[0].m_a[0]).DistanceTo(point) > INTERSECTION_TOL ||
	    b->PointAt(events[0].m_b[0]).DistanceTo(point) > INTERSECTION_TOL)
	{
	    bu_log("Missed shallow line contact at x=%g (order %d)\n", point.x, order);
	    return 1;
	}
    }
    return 0;
}


static int
check_shallow_crossings(double length)
{
    /* These lines are within the default angular parallelism tolerance,
     * but diverge by many intersection tolerances on either side. */
    const double rise = 0.001;
    const ON_3dPoint crossing(0.5 * length, 0.0, 0.0);
    ON_LineCurve edge(ON_3dPoint::Origin, ON_3dPoint(length, 0.0, 0.0));
    ON_LineCurve cut(ON_3dPoint(0.0, -rise, 0.0), ON_3dPoint(length, rise, 0.0));
    if (!cut.SetDomain(-2.0, 4.0))
	return 1;

    // The second cut stops just short of the rim. Its supporting
    // line crosses beyond the tip. The tip itself is the closest
    // point on this segment in either traversal direction.
    ON_LineCurve approach(ON_3dPoint(0.0, rise, 0.0), ON_3dPoint(crossing.x, ON_EPSILON, 0.0));
    int failures = 0;
    for (int direction : {0, 1}) {
	if (direction && (!edge.Reverse() || !approach.Reverse()))
	    return 1;
	failures += check_shallow_contact(edge, cut, crossing);
	failures += check_shallow_contact(edge, approach, crossing);
    }

    const double gap = 2.0 * INTERSECTION_TOL;
    ON_LineCurve skew(ON_3dPoint(0.0, -rise, gap), ON_3dPoint(length, rise, gap));
    ON_SimpleArray<ON_X_EVENT> misses;
    if (ON_Intersect(&edge, &skew, misses, INTERSECTION_TOL) != 0 || misses.Count()) {
	bu_log("False crossing of skew lines\n");
	++failures;
    }

    /* A line in the plane enters the bounded patch at the crossing.
     * Only the second half is inside the patch. */
    ON_PlaneSurface patch(ON_Plane::World_xy);
    if (!patch.SetExtents(0, ON_Interval(0.0, length), true) ||
	!patch.SetExtents(1, ON_Interval(0.0, 1.0), true))
	return 1;
    ON_SimpleArray<ON_X_EVENT> events;
    if (ON_Intersect(&cut, &patch, events, INTERSECTION_TOL) != 1 ||
	events.Count() != 1 || events[0].m_type != ON_X_EVENT::csx_overlap ||
	events[0].m_A[0].DistanceTo(crossing) > INTERSECTION_TOL ||
	events[0].m_A[1].DistanceTo(cut.PointAtEnd()) > INTERSECTION_TOL)
    {
	bu_log("Incorrect extent of a shallow crossing of a planar patch\n");
	++failures;
    }
    return failures;
}


static int
check_disconnected_curve_overlaps()
{
    ON_3dPointArray first_points;
    first_points.Append(ON_3dPoint(0.0, FIRST_OVERLAP_Y, 0.0));
    first_points.Append(ON_3dPoint(4.0, FIRST_OVERLAP_Y, 0.0));
    first_points.Append(ON_3dPoint(4.0, SECOND_OVERLAP_Y, 0.0));
    first_points.Append(ON_3dPoint(0.0, SECOND_OVERLAP_Y, 0.0));

    ON_3dPointArray second_points;
    second_points.Append(ON_3dPoint(OVERLAP_START_X, FIRST_OVERLAP_Y, 0.0));
    second_points.Append(ON_3dPoint(OVERLAP_END_X, FIRST_OVERLAP_Y, 0.0));
    second_points.Append(ON_3dPoint(OVERLAP_END_X, ROUTE_DEPTH, 0.0));
    second_points.Append(ON_3dPoint(ROUTE_LEFT_X, ROUTE_DEPTH, 0.0));
    second_points.Append(ON_3dPoint(ROUTE_LEFT_X, ROUTE_HEIGHT, 0.0));
    second_points.Append(ON_3dPoint(OVERLAP_START_X, ROUTE_HEIGHT, 0.0));
    second_points.Append(ON_3dPoint(OVERLAP_START_X, SECOND_OVERLAP_Y, 0.0));
    second_points.Append(ON_3dPoint(OVERLAP_END_X, SECOND_OVERLAP_Y, 0.0));

    ON_PolylineCurve first_curve(first_points);
    ON_PolylineCurve second_curve(second_points);
    ON_SimpleArray<ON_X_EVENT> events;
    const int result = ON_Intersect(&first_curve, &second_curve, events,
	INTERSECTION_TOL);
    if (result != EXPECTED_OVERLAP_COUNT ||
	events.Count() != EXPECTED_OVERLAP_COUNT) {
	bu_log("disconnected curve overlap returned %d events instead of %d\n",
	       result, EXPECTED_OVERLAP_COUNT);
	return 1;
    }

    int first_overlap_count = 0;
    int second_overlap_count = 0;
    for (int event_index = 0; event_index < events.Count(); ++event_index) {
	const ON_X_EVENT &event = events[event_index];
	if (event.m_type != ON_X_EVENT::ccx_overlap) {
	    bu_log("disconnected curve overlap returned a non-overlap event\n");
	    return 1;
	}
	if (is_expected_overlap(event, FIRST_OVERLAP_Y)) {
	    first_overlap_count++;
	} else if (is_expected_overlap(event, SECOND_OVERLAP_Y)) {
	    second_overlap_count++;
	} else {
	    bu_log("disconnected curve overlap returned an unexpected interval\n");
	    return 1;
	}
    }

    if (first_overlap_count != 1 || second_overlap_count != 1) {
	bu_log("disconnected curve overlap did not preserve both intervals\n");
	return 1;
    }

    return 0;
}


// The vertical run has speeds 1, 4, 1 on consecutive unit intervals.
// A Newton step from y = -3 using the first speed lands at y = 3.
// Using the next segment's derivative there sends it back to the start.
// The final bend puts the third interval outside the candidate subcurve.
static int
check_polyline_crossing()
{
    ON_3dPointArray points;
    for (double y : {-3.0, -2.0, 2.0, 3.0})
	points.Append(ON_3dPoint(0.0, y, 0.0));
    points.Append(ON_3dPoint(1.0, 4.0, 0.0));
    ON_SimpleArray<double> parameters;
    for (int i = 0; i < points.Count(); ++i)
	parameters.Append(static_cast<double>(i));
    ON_PolylineCurve path(points, parameters);

    // y = x^2 crosses the middle of the fast segment at the origin.
    ON_NurbsCurve arc(3, false, 3, 3);
    if (!arc.MakeClampedUniformKnotVector() ||
	!arc.SetCV(0, ON_3dPoint(-1.0, 1.0, 0.0)) ||
	!arc.SetCV(1, ON_3dPoint(0.0, -1.0, 0.0)) ||
	!arc.SetCV(2, ON_3dPoint(1.0, 1.0, 0.0)))
	return 1;

    const ON_Curve *curves[] = {&path, &arc};
    for (int order : {0, 1}) {
	const ON_Curve *a = curves[order], *b = curves[1 - order];
	ON_SimpleArray<ON_X_EVENT> events;
	if (ON_Intersect(a, b, events, INTERSECTION_TOL) != 1 ||
	    events.Count() != 1 || events[0].m_type != ON_X_EVENT::ccx_point ||
	    a->PointAt(events[0].m_a[0]).DistanceTo(ON_3dPoint::Origin) > INTERSECTION_TOL ||
	    b->PointAt(events[0].m_b[0]).DistanceTo(ON_3dPoint::Origin) > INTERSECTION_TOL)
	{
	    bu_log("Lost the crossing on a nonuniform polyline in order %d\n", order);
	    return 1;
	}
    }
    return 0;
}


static int
check_disconnected_curve_surface_overlaps()
{
    const ON_Plane plane(ON_3dPoint::Origin, ON_3dVector::XAxis,
	ON_3dVector::YAxis);
    ON_PlaneSurface surface(plane);
    if (!surface.SetDomain(0, CSI_SURFACE_MIN_PARAMETER,
	CSI_SURFACE_MAX_U_PARAMETER) ||
	!surface.SetDomain(1, CSI_SURFACE_MIN_PARAMETER, ROUTE_HEIGHT) ||
	!surface.SetExtents(0, surface.Domain(0)) ||
	!surface.SetExtents(1, surface.Domain(1))) {
	return 1;
    }

    ON_3dPointArray points;
    points.Append(ON_3dPoint(OVERLAP_START_X, FIRST_OVERLAP_Y, 0.0));
    points.Append(ON_3dPoint(OVERLAP_END_X, FIRST_OVERLAP_Y, 0.0));
    points.Append(ON_3dPoint(OVERLAP_END_X, FIRST_OVERLAP_Y,
	CSI_ROUTE_ELEVATION));
    points.Append(ON_3dPoint(OVERLAP_END_X, ROUTE_HEIGHT,
	CSI_ROUTE_ELEVATION));
    points.Append(ON_3dPoint(OVERLAP_START_X, ROUTE_HEIGHT,
	CSI_ROUTE_ELEVATION));
    points.Append(ON_3dPoint(OVERLAP_START_X, SECOND_OVERLAP_Y,
	CSI_ROUTE_ELEVATION));
    points.Append(ON_3dPoint(OVERLAP_START_X, SECOND_OVERLAP_Y, 0.0));
    points.Append(ON_3dPoint(OVERLAP_END_X, SECOND_OVERLAP_Y, 0.0));

    ON_PolylineCurve curve(points);
    ON_SimpleArray<ON_X_EVENT> events;
    const int result = ON_Intersect(&curve, &surface, events,
	INTERSECTION_TOL);
    if (result != EXPECTED_OVERLAP_COUNT ||
	events.Count() != EXPECTED_OVERLAP_COUNT) {
	bu_log("disconnected curve-surface overlap returned %d events instead of %d\n",
	       result, EXPECTED_OVERLAP_COUNT);
	return 1;
    }

    int first_overlap_count = 0;
    int second_overlap_count = 0;
    for (int event_index = 0; event_index < events.Count(); ++event_index) {
	const ON_X_EVENT &event = events[event_index];
	if (event.m_type != ON_X_EVENT::csx_overlap) {
	    bu_log("disconnected curve-surface overlap returned a non-overlap event\n");
	    return 1;
	}
	if (is_expected_overlap(event, FIRST_OVERLAP_Y)) {
	    first_overlap_count++;
	} else if (is_expected_overlap(event, SECOND_OVERLAP_Y)) {
	    second_overlap_count++;
	} else {
	    bu_log("disconnected curve-surface overlap returned an unexpected interval\n");
	    return 1;
	}
    }

    if (first_overlap_count != 1 || second_overlap_count != 1) {
	bu_log("disconnected curve-surface overlap did not preserve both intervals\n");
	return 1;
    }

    return 0;
}


static int
check_degenerate_curve_surface_overlap_mapping()
{
    const ON_Plane plane(ON_3dPoint::Origin, ON_3dVector::XAxis,
	ON_3dVector::YAxis);
    ON_PlaneSurface surface(plane);
    if (!surface.SetDomain(0, -1.0, 1.0) ||
	!surface.SetDomain(1, -1.0, 1.0) ||
	!surface.SetExtents(0, surface.Domain(0)) ||
	!surface.SetExtents(1, surface.Domain(1)))
    {
	return 1;
    }

    ON_LineCurve point_curve(ON_3dPoint::Origin, ON_3dPoint::Origin);
    ON_SimpleArray<ON_X_EVENT> events;
    ON_CurveArray overlap_curves;
    const int result = ON_Intersect(&point_curve, &surface, events,
	INTERSECTION_TOL, 2.0 * INTERSECTION_TOL, NULL, NULL, NULL,
	&overlap_curves);
    if (result != 1 || events.Count() != 1 || overlap_curves.Count() != 1 ||
	events[0].m_type != ON_X_EVENT::csx_overlap ||
	overlap_curves[0] == NULL || overlap_curves[0]->Dimension() != 2)
    {
	bu_log("degenerate curve-surface overlap did not preserve its mapped "
	    "parameter curve\n");
	return 1;
    }
    return 0;
}


static int
check_overlap_trace(const ON_Curve &curve, const ON_Interval &overlap,
    const ON_Surface &surface, const ON_Curve &trace, double tolerance)
{
    const int samples = 2 * std::max(curve.SpanCount(), trace.SpanCount());
    for (int i = 0; i <= samples; ++i) {
	const double fraction = (double)i / samples;
	const ON_3dPoint uv = trace.PointAt(trace.Domain().ParameterAt(fraction));
	const ON_3dPoint p = curve.PointAt(overlap.ParameterAt(fraction));
	if (!(p.DistanceTo(surface.PointAt(uv.x, uv.y)) <= tolerance)) {
	    bu_log("Overlap left the source arc at fraction %g\n", fraction);
	    return 1;
	}
    }
    return 0;
}


enum class SeamCase { Standard, Thin, Refined };


static int
check_closed_surface_overlap(bool transposed, bool reverse, double start,
    SeamCase test = SeamCase::Standard)
{
    const double height = 12.0;
    const ON_Cylinder cylinder(ON_Circle(ON_Plane::World_xy, 8.0), height);
    ON_NurbsSurface surface;
    if (!cylinder.GetNurbForm(surface) || !surface.SetDomain(0, 0.0, 1.0) ||
	!surface.SetDomain(1, 0.0, 1.0) || (transposed && !surface.Transpose()))
	return 1;

    const int around = transposed ? 1 : 0;
    // A curved strip below the physical tolerance still has its full
    // angular extent. Repeated ruling splits used to exhaust CSI.
    if (test == SeamCase::Thin &&
	    !surface.Trim(1 - around, ON_Interval(0.0, INTERSECTION_TOL / (4.0 * height))))
	return 1;
    const ON_Interval arc(start, 1.0);
    std::unique_ptr<ON_Curve> curve(surface.IsoCurve(around, surface.Domain(1 - around).Mid()));
    if (!curve || !curve->Trim(arc) || (reverse && !curve->Reverse()))
	return 1;
    if (test == SeamCase::Refined) {
	// Split one quadrant of the half-circle. Knot insertion leaves
	// its path unchanged, including the side that reaches the seam.
	auto *nurbs = ON_NurbsCurve::Cast(curve.get());
	if (!nurbs || !nurbs->InsertKnot(curve->Domain().ParameterAt(0.75), 1))
	    return 1;
    }

    ON_SimpleArray<ON_X_EVENT> events;
    ON_CurveArray traces;
    if (ON_Intersect(curve.get(), &surface, events, INTERSECTION_TOL,
	    2.0 * INTERSECTION_TOL, NULL, NULL, NULL, &traces) != 1 ||
	events.Count() != 1 || events[0].m_type != ON_X_EVENT::csx_overlap ||
	traces.Count() != 1 || !traces[0] || traces[0]->Dimension() != 2)
	return 1;

    // Both seam images lift to the same endpoint. Check which one
    // the overlap actually reaches and follow the intervening arc.
    const ON_X_EVENT &event = events[0];
    if (!NEAR_EQUAL(event.m_b[around], arc[reverse ? 1 : 0], ON_ZERO_TOLERANCE) ||
	!NEAR_EQUAL(event.m_b[around + 2], arc[reverse ? 0 : 1], ON_ZERO_TOLERANCE)) {
	bu_log("Overlap used the wrong seam endpoint on axis %d\n", around);
	return 1;
    }
    return check_overlap_trace(*curve, curve->Domain(), surface, *traces[0], INTERSECTION_TOL);
}


static int
check_tapered_surface_overlap(double tolerance, bool reverse)
{
    // The arc lies just inside the end of a tapered elliptical wall.
    // Changing its major radius shifts the parameter at the start of
    // the overlap and hence the weights after trimming. The end is
    // still on the high side of the seam. At tighter tolerances a
    // linear map to the matching isocurve fails between the ends.
    const ON_Plane plane(ON_3dPoint(100.0, 0.0, 0.0),
	ON_3dVector::ZAxis, ON_3dVector::YAxis);
    const double minor = 1.5;
    ON_NurbsCurve base, top;
    ON_NurbsSurface wall;
    if (!ON_Ellipse(plane, minor, 600.0).GetNurbForm(base) ||
	!ON_Ellipse(plane, minor, 700.0).GetNurbForm(top) ||
	!top.Translate(-400.0 * ON_3dVector::XAxis) ||
	!wall.CreateRuledSurface(base, top) ||
	!wall.SetDomain(0, 0.0, 1.0) || !wall.SetDomain(1, 0.0, 1.0))
	return 1;

    ON_NurbsCurve arc(base);
    if (!arc.SetDomain(0.0, 1.0) || !arc.Translate(-0.001 * ON_3dVector::XAxis) ||
	!arc.Trim(ON_Interval(0.93, 1.0)) || (reverse && !arc.Reverse()))
	return 1;

    ON_SimpleArray<ON_X_EVENT> events;
    ON_CurveArray traces;
    if (ON_Intersect(&arc, &wall, events, tolerance, 2.0 * tolerance,
	    NULL, NULL, NULL, &traces) != 1 || events.Count() != 1 ||
	events[0].m_type != ON_X_EVENT::csx_overlap ||
	traces.Count() != 1 || !traces[0] || traces[0]->Dimension() != 2 ||
	!NEAR_EQUAL(events[0].m_b[reverse ? 0 : 2], wall.Domain(0).Max(), ON_ZERO_TOLERANCE)) {
	bu_log("Tapered wall overlap missed the upper seam endpoint\n");
	return 1;
    }
    const ON_Interval overlap(events[0].m_a[0], events[0].m_a[1]);
    return check_overlap_trace(arc, overlap, wall, *traces[0], tolerance);
}


static int
check_curve_samples_do_not_prove_overlap()
{
    // Every former probe lands at a zero-height vertex.  Interleaved vertices
    // depart from the line far enough to disprove a continuous overlap.
    const int segment_count = CCI_SUBDIVISION_COUNT *
	CCI_FALSE_OVERLAP_SAMPLES * CCI_FALSE_OVERLAP_SEGMENTS_PER_SAMPLE;
    ON_LineCurve line(ON_3dPoint::Origin, ON_3dPoint(1.0, 0.0, 0.0));
    ON_3dPointArray points;
    for (int segment_index = 0; segment_index <= segment_count;
	++segment_index) {
	const double x = static_cast<double>(segment_index) / segment_count;
	const double y = segment_index % CCI_FALSE_OVERLAP_SEGMENTS_PER_SAMPLE ?
	    CCI_FALSE_OVERLAP_HEIGHT : 0.0;
	points.Append(ON_3dPoint(x, y, 0.0));
    }

    ON_PolylineCurve zigzag(points);
    ON_SimpleArray<ON_X_EVENT> events;
    const int result = ON_Intersect(&line, &zigzag, events,
	INTERSECTION_TOL);
    if (result < 0) {
	bu_log("curve sample overlap test exhausted its intersection budget\n");
	return 1;
    }

    for (int event_index = 0; event_index < events.Count(); ++event_index) {
	if (events[event_index].m_type == ON_X_EVENT::ccx_overlap) {
	    bu_log("curve sample overlap test reported a false overlap\n");
	    return 1;
	}
    }

    return 0;
}


static int
check_near_linear_curve_overlap()
{
    ON_NurbsCurve curve(3, false, 3, 3);
    if (!curve.SetCV(0, ON_3dPoint::Origin) ||
	!curve.SetCV(1, ON_3dPoint(0.5, NEAR_LINEAR_CURVE_HEIGHT * 2.0,
	    0.0)) ||
	!curve.SetCV(2, ON_3dPoint(1.0, 0.0, 0.0)) ||
	!curve.MakeClampedUniformKnotVector()) {
	return 1;
    }

    ON_LineCurve line(ON_3dPoint::Origin, ON_3dPoint(1.0, 0.0, 0.0));
    ON_SimpleArray<ON_X_EVENT> events;
    const int result = ON_Intersect(&line, &curve, events,
	INTERSECTION_TOL);
    if (result != 1 || events.Count() != 1 ||
	events[0].m_type != ON_X_EVENT::ccx_overlap) {
	bu_log("near-linear curve overlap returned %d with %d events\n", result,
	    events.Count());
	for (int event_index = 0; event_index < events.Count(); ++event_index) {
	    bu_log("  event %d type %d, A %.17g -> %.17g, B %.17g -> "
		"%.17g\n", event_index, events[event_index].m_type,
		events[event_index].m_a[0], events[event_index].m_a[1],
		events[event_index].m_b[0], events[event_index].m_b[1]);
	}
	return 1;
    }

    return 0;
}


// With identical weights and strictly ordered x controls, intersections
// must have the same parameter. Only the homogeneous y difference matters.
static int
check_shallow_conics(double start, double middle, double end,
    std::initializer_list<double> expected)
{
    // Keep subdivision chords measurably curved near the crossings.
    const double width = 256.0, weight = 0.75;
    ON_NurbsCurve a(2, true, 3, 3);
    ON_4dPoint control(weight * width * 0.5, weight * width, 0.0, weight);
    if (!a.MakeClampedUniformKnotVector() ||
	!a.SetCV(0, ON_3dPoint::Origin) || !a.SetCV(1, control) ||
	!a.SetCV(2, ON_3dPoint(width, 0.0, 0.0)))
	return 1;

    ON_NurbsCurve b(a);
    control.y += middle * INTERSECTION_TOL;
    if (!b.SetCV(0, ON_3dPoint(0.0, start * INTERSECTION_TOL, 0.0)) ||
	!b.SetCV(1, control) ||
	!b.SetCV(2, ON_3dPoint(width, end * INTERSECTION_TOL, 0.0)))
	return 1;

    for (bool reverse : {false, true}) {
	if (reverse && !b.Reverse())
	    return 1;
	for (bool swap : {false, true}) {
	    ON_SimpleArray<ON_X_EVENT> events;
	    const int count = ON_Intersect(swap ? &b : &a, swap ? &a : &b, events, INTERSECTION_TOL);
	    if (count != (int)expected.size() || events.Count() != count) {
		bu_log("Shallow conics returned %d events, expected %zu\n", count, expected.size());
		return 1;
	    }
	    for (double t : expected) {
		bool found = false;
		for (int i = 0; i < count; ++i) {
		    const ON_X_EVENT &e = events[i];
		    if (e.m_type == ON_X_EVENT::ccx_point &&
			NEAR_EQUAL(swap ? e.m_b[0] : e.m_a[0], t, ON_ZERO_TOLERANCE) &&
			NEAR_EQUAL(swap ? e.m_a[0] : e.m_b[0], reverse ? -t : t, ON_ZERO_TOLERANCE))
			found = true;
		}
		if (!found) {
		    bu_log("Missing conic contact at %g (reverse %d, swap %d)\n", t, reverse, swap);
		    return 1;
		}
	    }
	}
    }
    return 0;
}


// Two nearly tangent quarter conics, each with a short terminal span.
// Their stored homogeneous controls have two simple interior crossings;
// a smaller distance tolerance must not create extra interior contacts.
// MSVC and Intel returned nine contacts at 1e-6 before the exact retry.
// On Linux, wider long double may certify the unscaled case on the first
// pass. Check all three scales against the same reference positions.
static int
check_near_tangent_conic_crossings(int exponent)
{
    const ON_4dPoint controls[][5]
        = {{ON_4dPoint(-1.822778585847118e-05, 713.2436323067717, 0.0, 1.000000000000039),
               ON_4dPoint(-1.8807958781508205e-05, 729.9064722716623, 0.0, 0.7071067811865279),
               ON_4dPoint(-318.9990500013355, 1032.243623875062, 0.0, 1.0),
               ON_4dPoint(-318.99905577676344, 1032.243610660217, 0.0, 0.99999998719794),
               ON_4dPoint(-318.99906155219173, 1032.2435974453724, 0.0, 0.9999999743958812)},
            {ON_4dPoint(-318.9990385302993, 1032.2435871775601, 0.0, 0.9999999645777948),
                ON_4dPoint(-318.9990305402506, 1032.243605459733, 0.0, 0.9999999822888963),
                ON_4dPoint(-318.99902255020226, 1032.2436237419074, 0.0, 1.0),
                ON_4dPoint(-0.0001720585784710238, 729.9064721716121, 0.0, 0.7071067811865475),
                ON_4dPoint(-0.00023499754649947135, 713.2436322089943, 0.0, 1.0)}};
    const double knots[][6] = {{0.0, 0.0, 0.9999999562910352, 0.9999999562910352, 1.0, 1.0},
        {-0.5000000151173726, -0.5000000151173726, -0.5, -0.5, -0.2499999999999834,
            -0.2499999999999834}};
    const double scale = std::ldexp(1.0, exponent);
    ON_NurbsCurve curves[] = {ON_NurbsCurve(2, true, 3, 5), ON_NurbsCurve(2, true, 3, 5)};
    for (int i : {0, 1}) {
	for (int j = 0; j < curves[i].CVCount(); ++j) {
	    const auto &p = controls[i][j];
	    if (!curves[i].SetCV(j, ON_4dPoint(p.x * scale, p.y * scale, p.z * scale, p.w * scale)))
		return 1;
	}
	for (int j = 0; j < curves[i].KnotCount(); ++j)
	    if (!curves[i].SetKnot(j, knots[i][j]))
		return 1;
    }
    // Reference parameters from the exact rational polynomial of the
    // stored doubles, rather than from a distance-based intersection.
    const ON_3dPoint reference[]
        = {curves[0].PointAt(0.92553553483567181524), curves[0].PointAt(0.99641031402150129569)};
    for (bool reparameterize : {false, true}) {
	ON_NurbsCurve a(curves[0]), b(curves[1]);
	if (reparameterize && (!a.SetDomain(-2.0, 4.0) || !b.SetDomain(3.0, 11.0)))
	    return 1;
	for (bool reverse : {false, true}) {
	    if (reverse && !b.Reverse())
		return 1;
	    for (bool swap : {false, true}) {
		const ON_Curve *first = swap ? &b : &a, *second = swap ? &a : &b;
		for (double tolerance : {INTERSECTION_TOL, INTERSECTION_TOL * 0.01}) {
		    ON_SimpleArray<ON_X_EVENT> events;
		    const int count = ON_Intersect(first, second, events, tolerance, tolerance);
		    // Two crossings plus one endpoint proximity contact.
		    if (count != 3 || events.Count() != count) {
			bu_log("Near tangent conics returned %d contacts at %g "
			       "(exponent %d, reparameterize %d, reverse %d, swap %d)\n",
			       count, tolerance, exponent, reparameterize, reverse, swap);
			return 1;
		    }
		    bool found[] = {false, false};
		    for (int i = 0; i < count; ++i) {
			const ON_X_EVENT &event = events[i];
			if (event.m_type != ON_X_EVENT::ccx_point
			    || event.m_A[0].DistanceTo(event.m_B[0]) > tolerance)
			    return 1;
			for (int j : {0, 1})
			    if (event.m_A[0].DistanceTo(reference[j]) <= tolerance * 0.25
			        && event.m_B[0].DistanceTo(reference[j]) <= tolerance * 0.25)
				found[j] = true;
		    }
		    if (!found[0] || !found[1]) {
			bu_log("Near tangent conics missed an interior crossing\n");
			return 1;
		    }
		}
	    }
	}
    }

    const auto budget = brlcad::CreateIntersectionWorkBudget(2);
    brlcad::SetIntersectionWorkBudget(budget);
    ON_SimpleArray<ON_X_EVENT> limited;
    const int count = ON_Intersect(&curves[0], &curves[1], limited, INTERSECTION_TOL);
    const bool exhausted = brlcad::IntersectionWorkBudgetExceeded();
    brlcad::ClearIntersectionWorkBudget();
    if (count != BREP_INTERSECTION_BUDGET_EXCEEDED || !exhausted || limited.Count()) {
	bu_log("Conic crossings bypassed the intersection work budget\n");
	return 1;
    }
    return 0;
}

// Only one transverse intersection exists, but both endpoints of the
// shorter parabola lie within tolerance of the longer one's interior.
static int
check_conic_endpoint_interiors()
{
    const double offset = 0.75 * INTERSECTION_TOL;
    ON_NurbsCurve a(2, true, 3, 3), b(2, true, 3, 3);
    if (!a.MakeClampedUniformKnotVector() || !b.MakeClampedUniformKnotVector()
        || !a.SetCV(0, ON_3dPoint(0.0, 0.0, 0.0)) || !a.SetCV(1, ON_3dPoint(1.0, 0.0, 0.0))
        || !a.SetCV(2, ON_3dPoint(2.0, 1.0, 0.0))
        || !b.SetCV(0, ON_3dPoint(-1.0, 0.25 - 2.0 * offset, 0.0))
        || !b.SetCV(1, ON_3dPoint(1.0, -0.75, 0.0))
        || !b.SetCV(2, ON_3dPoint(3.0, 2.25 + 2.0 * offset, 0.0)))
	return 1;
    for (bool reverse : {false, true}) {
	if (reverse && !b.Reverse())
	    return 1;
	for (bool swap : {false, true}) {
	    ON_SimpleArray<ON_X_EVENT> events;
	    const int count
	        = ON_Intersect(swap ? &b : &a, swap ? &a : &b, events, INTERSECTION_TOL);
	    if (count != 3 || events.Count() != count) {
		bu_log("Conic crossing discarded endpoint to interior contacts\n");
		return 1;
	    }
	    for (double parameter : {0.0, 0.5, 1.0}) {
		bool found = false;
		for (int i = 0; i < count; ++i) {
		    const ON_X_EVENT &event = events[i];
		    if (event.m_type == ON_X_EVENT::ccx_point
		        && NEAR_EQUAL(
		            swap ? event.m_b[0] : event.m_a[0], parameter, ON_ZERO_TOLERANCE)
		        && event.m_A[0].DistanceTo(event.m_B[0]) <= INTERSECTION_TOL)
			found = true;
		}
		if (!found) {
		    bu_log("Conic crossing missed a contact at %g\n", parameter);
		    return 1;
		}
	    }
	}
    }
    return 0;
}


// The second span crosses the shared parabola at parameter 1/3 on
// the first curve and 1 + 2/3 on the second. Testing the first range
// alone would discard this additional contact.
static int
check_overlap_and_crossing()
{
    ON_NurbsCurve route(3, false, 3, 5);
    if (!route.SetCV(0, ON_3dPoint::Origin) ||
	!route.SetCV(1, ON_3dPoint(1.0, 1.0, 0.0)) ||
	!route.SetCV(2, ON_3dPoint(2.0, 0.0, 0.0)) ||
	!route.SetCV(3, ON_3dPoint(1.0, 0.0, 0.0)) ||
	!route.SetCV(4, ON_3dPoint(0.0, 1.0, 0.0)))
	return 1;
    // A double knot joins the two quadratic pieces at their common end.
    for (int i = 0; i < route.KnotCount(); ++i) {
	if (!route.SetKnot(i, i / 2))
	    return 1;
    }
    ON_NurbsCurve arc(route);
    if (!arc.Trim(ON_Interval(0.0, 1.0)))
	return 1;
    ON_SimpleArray<ON_X_EVENT> events;
    const int count = ON_Intersect(&arc, &route, events, INTERSECTION_TOL);
    if (count != 2 || events.Count() != 2 || events[0].m_type != ON_X_EVENT::ccx_overlap ||
	events[1].m_type != ON_X_EVENT::ccx_point ||
	!NEAR_EQUAL(events[1].m_a[0], 1.0 / 3.0, INTERSECTION_TOL) ||
	!NEAR_EQUAL(events[1].m_b[0], 5.0 / 3.0, INTERSECTION_TOL)) {
	bu_log("Lost independent crossing beside a shared arc\n");
	return 1;
    }
    return 0;
}


// Comparing the initial curves must suffice. Subdivision can generate
// thousands of duplicate contacts along a common span.
static int
intersect_initial_pair(const ON_Curve *first, const ON_Curve *second, ON_SimpleArray<ON_X_EVENT> &events)
{
    constexpr size_t initial_pair = 1;
    brlcad::SetIntersectionWorkBudget(brlcad::CreateIntersectionWorkBudget(initial_pair));
    const int count = ON_Intersect(first, second, events, INTERSECTION_TOL);
    brlcad::ClearIntersectionWorkBudget();
    return count;
}


// The whole quadratic lies inside the diagonal's bounding box and
// entirely on one side of the line. No descendant pair can meet.
static int
check_disjoint_line()
{
    ON_LineCurve diagonal(ON_3dPoint::Origin, ON_3dPoint(8.0, 8.0, 0.0));
    ON_NurbsCurve arc(3, false, 3, 3);
    if (!arc.MakeClampedUniformKnotVector() ||
	!arc.SetCV(0, ON_3dPoint(0.0, 6.0, 0.0)) ||
	!arc.SetCV(1, ON_3dPoint(1.0, 8.0, 0.0)) ||
	!arc.SetCV(2, ON_3dPoint(2.0, 6.0, 0.0)))
	return 1;

    const ON_Curve *curves[] = {&diagonal, &arc};
    for (int order : {0, 1}) {
	ON_SimpleArray<ON_X_EVENT> events;
	const int count = intersect_initial_pair(curves[order], curves[1 - order], events);
	if (count != 0 || events.Count()) {
	    bu_log("Unnecessary subdivision for a disjoint line and arc\n");
	    return 1;
	}
    }
    return 0;
}


static int
check_shared_arc(ON_NurbsCurve arc, ON_Interval part,
    const ON_NurbsCurve &path, const ON_Interval &span)
{
    for (bool reverse : {false, true}) {
	if (reverse) {
	    if (!arc.Reverse())
		return 1;
	    part.Reverse();
	}
	const ON_Curve *curves[] = {&arc, &path};
	for (int order : {0, 1}) {
	    ON_SimpleArray<ON_X_EVENT> events;
	    const int count = intersect_initial_pair(curves[order], curves[1 - order], events);
	    if (count != 1 || events.Count() != 1 || events[0].m_type != ON_X_EVENT::ccx_overlap) {
		bu_log("Expected one shared span without subdivision, got %d\n", count);
		return 1;
	    }
	    const ON_X_EVENT &event = events[0];
	    const ON_Interval ranges[] = {part, span};
	    for (int i = 0; i < 2; ++i) {
		if (!NEAR_EQUAL(event.m_a[i], ranges[order][i], ON_ZERO_TOLERANCE) ||
		    !NEAR_EQUAL(event.m_b[i], ranges[1 - order][reverse ? 1 - i : i], ON_ZERO_TOLERANCE) ||
		    event.m_A[i].DistanceTo(event.m_B[i]) > ON_ZERO_TOLERANCE)
		    return 1;
	    }
	}
    }
    return 0;
}


// Multiplying both homogeneous coordinates of x = t by 1 + t
// changes the degree and weights while preserving every point.
static int
check_rational_difference_bound()
{
    ON_NurbsCurve line(3, false, 2, 2), lifted(3, true, 3, 3);
    if (!line.MakeClampedUniformKnotVector(1.0) ||
	!line.SetCV(0, ON_3dPoint::Origin) || !line.SetCV(1, ON_3dPoint(1, 0, 0)) ||
	!lifted.MakeClampedUniformKnotVector(1.0) ||
	!lifted.SetCV(0, ON_4dPoint(0, 0, 0, 1)) ||
	!lifted.SetCV(1, ON_4dPoint(0.5, 0, 0, 1.5)) ||
	!lifted.SetCV(2, ON_4dPoint(2, 0, 0, 2)) ||
	!line.InsertKnot(line.Domain().Mid(), 1))
	return 1;

    const auto agrees = [&]() {
	return bounded_nurbs_spans(line, lifted, line.Domain(), INTERSECTION_TOL,
	    bounded_bezier_difference);
    };
    if (!agrees()) {
	bu_log("Equivalent rational traces were separated at a subdivision.\n");
	return 1;
    }
    // At the midpoint y is one third of the weighted middle control.
    if (!lifted.SetCV(1, ON_4dPoint(0.5, 6.0 * INTERSECTION_TOL, 0, 1.5)) || agrees()) {
	bu_log("Matching endpoints hid an interior gap in a rational trace.\n");
	return 1;
    }
    return 0;
}


// One span of the half ellipse is an independently parameterized
// trim. The shared interval must follow the correct knot range on
// each curve, including when the shorter arc runs backwards.
static int
check_reparameterized_span()
{
    const ON_Ellipse ellipse(ON_Plane::World_xy, 120.0, 25.0);
    ON_NurbsCurve path;
    if (!ellipse.GetNurbForm(path) || !path.SetDomain(0.0, 1.0) ||
	!path.Trim(ON_Interval(0.25, 0.75)))
	return 1;
    const ON_Interval span(path.Domain().Mid(), path.Domain().Max());
    ON_NurbsCurve arc(path);
    if (!arc.Trim(span) || !arc.SetDomain(2.0, 5.0))
	return 1;

    return check_shared_arc(arc, arc.Domain(), path, span);
}


// Scaling one homogeneous control preserves every Euclidean control
// and both endpoints but moves the interior of the first span.
static int
check_changed_weight(const ON_Curve &first, ON_NurbsCurve changed, double t)
{
    const ON_3dPoint before = changed.PointAt(t);
    ON_4dPoint control;
    if (!changed.GetCV(1, control) ||
	!changed.SetCV(1, control * 2.0) ||
	changed.PointAt(t).DistanceTo(before) <= INTERSECTION_TOL)
	return 1;
    ON_SimpleArray<ON_X_EVENT> contacts;
    if (ON_Intersect(&first, &changed, contacts, INTERSECTION_TOL) < 0)
	return 1;
    for (int i = 0; i < contacts.Count(); ++i) {
	const ON_X_EVENT &event = contacts[i];
	if (event.m_type == ON_X_EVENT::ccx_overlap &&
	    ON_Interval(event.m_b[0], event.m_b[1]).Includes(t)) {
	    bu_log("Unequal rational weights produced a false arc overlap\n");
	    return 1;
	}
    }
    return 0;
}


// Rotate the seam and start partway through a rational span. The
// angular parameter of a point generally differs from its knot value.
static int
check_circle_seam(double start, double sweep, int expected)
{
    const ON_Circle circle(ON_Plane::World_xy, 520.0);
    ON_NurbsCurve spline;
    ON_ArcCurve arc(ON_Arc(circle, ON_Interval(start, start + sweep)));
    if (!circle.GetNurbForm(spline) || !spline.SetDomain(0.0, 1.0) ||
	!arc.IsValid() || !arc.SetDomain(2.0, 5.0))
	return 1;

    for (bool reverse : {false, true}) {
	if (reverse && !arc.Reverse())
	    return 1;
	const ON_Curve *curves[] = {&arc, &spline};
	for (int order : {0, 1}) {
	    if (arc.IsClosed() && !closed_curve_loci_coincident(*curves[order],
		    *curves[1 - order], INTERSECTION_TOL)) {
		bu_log("Lost a circular rim at seam angle %g in order %d\n", start, order);
		return 1;
	    }
	    ON_SimpleArray<ON_X_EVENT> events;
	    const int count = intersect_initial_pair(curves[order], curves[1 - order], events);
	    if (count != expected || events.Count() != expected) {
		bu_log("Expected %d circular overlaps, got %d\n", expected, count);
		return 1;
	    }
	    double length = 0.0;
	    for (int i = 0; i < count; ++i) {
		const ON_X_EVENT &event = events[i];
		const ON_Interval a(event.m_a[0], event.m_a[1]);
		const ON_Interval b(event.m_b[0], event.m_b[1]);
		if (event.m_type != ON_X_EVENT::ccx_overlap || !a.IsIncreasing() ||
		    (i && events[i - 1].m_a[1] > a.Min()) ||
		    (reverse ? !b.IsDecreasing() : !b.IsIncreasing()))
		    return 1;
		for (int end : {0, 1}) {
		    if (!curves[order]->Domain().Includes(a[end]) ||
			!curves[1 - order]->Domain().Includes(b[end]) ||
			curves[order]->PointAt(a[end]).DistanceTo(
			    curves[1 - order]->PointAt(b[end])) > ON_ZERO_TOLERANCE)
			return 1;
		}
		length += std::fabs((order ? b : a).Length());
	    }
	    if (!NEAR_EQUAL(length, arc.Domain().Length(), ON_ZERO_TOLERANCE))
		return 1;
	}
    }
    // The first span still meets a full circle at both ends
    // when just its middle weight changes.
    if (arc.IsClosed())
	return check_changed_weight(arc, spline, 0.125);
    return 0;
}


// A restriction beginning at a non-dyadic knot must intersect
// the full cubic in one interval, even after reparameterization.
static int
check_internal_knot_overlap()
{
    constexpr int degree = 3;
    const double knot = 0.4;
    const ON_Interval part(knot, ON_Interval(knot, 1.0).Mid());
    ON_NurbsCurve curve(3, false, degree + 1, 2 * degree + 1);
    for (int i = 0; i < curve.CVCount(); ++i) {
	const double height = std::abs(i - degree) <= 1 ? 1.0 : 0.0;
	if (!curve.SetCV(i, ON_3dPoint(i, height, 0.0)))
	    return 1;
    }
    for (int i = 0; i < degree; ++i) {
	if (!curve.SetKnot(i, 0.0) || !curve.SetKnot(i + degree, knot) ||
	    !curve.SetKnot(i + 2 * degree, 1.0))
	    return 1;
    }
    ON_NurbsCurve piece(curve);
    if (!curve.IsValid() || !piece.Trim(part) || !piece.SetDomain(2.0, 3.0))
	return 1;
    return check_shared_arc(piece, piece.Domain(), curve, part);
}


// Neither trim contains the other. Split one inside the common arc
// and assign unrelated parameter domains before intersecting them.
static int
check_partial_spans()
{
    ON_NurbsCurve first;
    if (!ON_Ellipse(ON_Plane::World_xy, 8.0, 3.0).GetNurbForm(first) ||
	!first.SetDomain(0.0, 4.0) || !first.Trim(ON_Interval(0.0, 1.0)))
	return 1;
    ON_NurbsCurve second(first);
    if (!first.Trim(ON_Interval(0.0, 0.75)) ||
	!second.Trim(ON_Interval(0.25, 1.0)) || !second.InsertKnot(0.5, 1) ||
	!first.SetDomain(2.0, 5.0) || !second.SetDomain(10.0, 16.0))
	return 1;
    const ON_Interval part(3.0, 5.0);
    int failures = check_shared_arc(first, part, second, ON_Interval(10.0, 14.0));

    // Make the middle knot fully multiple, then move it from 12 to
    // 11. Only the second piece now runs from 11 to 16, so its midpoint
    // is 13.5. A single affine map would still report 14.
    const int degree = second.Degree();
    if (!second.InsertKnot(12.0, degree))
	return 1;
    for (int i = degree; i < 2 * degree; ++i) {
	if (!second.SetKnot(i, 11.0))
	    return 1;
    }
    failures += check_shared_arc(first, part, second, ON_Interval(10.0, 13.5));
    return failures + check_changed_weight(first, second, 10.5);
}


// Two independent trims of one rational semicircle retain a shared
// interior arc even though neither is the complete source curve.
static int
check_trimmed_arc_overlap(const ON_NurbsCurve &semicircle)
{
    ON_NurbsCurve first(semicircle), second(semicircle);
    const ON_Interval domain = first.Domain();
    const ON_Interval shared(domain.ParameterAt(0.25), domain.ParameterAt(0.75));
    if (!first.Trim(ON_Interval(domain.Min(), shared.Max())) ||
	!second.Trim(ON_Interval(shared.Min(), domain.Max())))
	return 1;

    for (int reverse = 0; reverse < 2; ++reverse) {
	if (reverse && !second.Reverse())
	    return 1;
	ON_SimpleArray<ON_X_EVENT> events;
	if (ON_Intersect(&first, &second, events, INTERSECTION_TOL) != 1 ||
	    events.Count() != 1 || events[0].m_type != ON_X_EVENT::ccx_overlap) {
	    bu_log("Trimmed arcs produced %d events instead of one overlap\n", events.Count());
	    return 1;
	}
	const ON_X_EVENT &event = events[0];
	for (int i = 0; i < 2; ++i) {
	    const double paired = reverse ? -shared[i] : shared[i];
	    if (!NEAR_EQUAL(event.m_a[i], shared[i], ON_ZERO_TOLERANCE) ||
		!NEAR_EQUAL(event.m_b[i], paired, ON_ZERO_TOLERANCE) ||
		event.m_A[i].DistanceTo(event.m_B[i]) > ON_ZERO_TOLERANCE)
		return 1;
	}
    }
    ON_NurbsCurve quarter(semicircle);
    if (!quarter.Trim(ON_Interval(domain.Min(), domain.Mid())))
	return 1;
    return check_changed_weight(semicircle, quarter, quarter.Domain().Mid());
}


// Reconstructing a conic from a surface section can change its
// homogeneous controls by roundoff and traverse the rim backwards.
static int
check_reversed_rim()
{
    ON_NurbsCurve rim;
    if (!ON_Ellipse(ON_Plane::World_xy, 84.0, 20.0).GetNurbForm(rim) ||
	!rim.ChangeDimension(2) || !rim.SetDomain(0.0, 1.0))
	return 1;

    ON_NurbsCurve section(rim);
    ON_4dPoint point;
    if (!section.GetCV(1, point))
	return 1;
    point.x += 0.25 * ON_ZERO_TOLERANCE;
    if (!section.SetCV(1, point) || !section.Reverse() || !section.SetDomain(0.0, 1.0))
	return 1;

    for (bool swap : {false, true}) {
	ON_SimpleArray<ON_X_EVENT> events;
	const int count = ON_Intersect(swap ? &section : &rim, swap ? &rim : &section,
	    events, INTERSECTION_TOL);
	if (count != 1 || events.Count() != 1 || events[0].m_type != ON_X_EVENT::ccx_overlap ||
	    ON_Interval(events[0].m_a[0], events[0].m_a[1]) != rim.Domain() ||
	    ON_Interval(events[0].m_b[1], events[0].m_b[0]) != section.Domain()) {
	    bu_log("Reversed rim returned %d events instead of one complete overlap\n", count);
	    return 1;
	}
    }

    // Clip just past the opposite knot, retaining either seam end.
    const double overlap = INTERSECTION_TOL * 0.01;
    for (const auto &part : {ON_Interval(0.0, 0.5 + overlap), ON_Interval(0.5 - overlap, 1.0)}) {
	ON_NurbsCurve arc(section);
	if (!arc.Trim(part) || !coincident_rim_arc(arc, rim, true, INTERSECTION_TOL) ||
	    coincident_rim_arc(arc, rim, false, INTERSECTION_TOL))
	    return 1;
	// The same Euclidean controls with a changed weight can bulge
	// away from the rim even though both endpoints still agree.
	if (!arc.GetCV(1, point) || !arc.SetCV(1, point * 0.5) ||
	    coincident_rim_arc(arc, rim, true, INTERSECTION_TOL))
	    return 1;
    }
    return 0;
}


static int
check_curved_curve_overlap()
{
    const ON_Arc arc(ON_3dPoint(CURVED_OVERLAP_RADIUS, 0.0, 0.0),
	ON_3dPoint(0.0, CURVED_OVERLAP_RADIUS, 0.0),
	ON_3dPoint(-CURVED_OVERLAP_RADIUS, 0.0, 0.0));
    ON_ArcCurve arc_curve(arc);
    ON_NurbsCurve nurbs_curve;
    if (!arc.IsValid() || arc_curve.GetNurbForm(nurbs_curve) <= 0) {
	return 1;
    }

    ON_SimpleArray<ON_X_EVENT> events;
    const int result = ON_Intersect(&arc_curve, &nurbs_curve, events,
	INTERSECTION_TOL);
    if (result != 1 || events.Count() != 1 ||
	events[0].m_type != ON_X_EVENT::ccx_overlap) {
	bu_log("curved curve overlap returned %d events instead of one overlap\n",
	       result);
	return 1;
    }

    return check_trimmed_arc_overlap(nurbs_curve);
}


static int
check_trim_end(bool reverse)
{
    ON_NurbsCurve rim(2, false, 3, 3);
    if (!rim.MakeClampedUniformKnotVector() ||
	!rim.SetCV(0, ON_3dPoint(0.0, 0.0, 0.0)) ||
	!rim.SetCV(1, ON_3dPoint(0.5, 0.0, 0.0)) ||
	!rim.SetCV(2, ON_3dPoint(1.0, 1.0, 0.0)))
	return 1;
    // Independently parameterize part of the parabola. The second
    // trim has the same endpoint and derivative but bends away.
    ON_NurbsCurve cut(rim), diverging(rim);
    if (!cut.Trim(ON_Interval(0.0, 0.25)) || !cut.SetDomain(2.0, 3.0) ||
	(reverse && !cut.Reverse()) || !diverging.SetCV(2, ON_3dPoint(1.0, -1.0, 0.0)))
	return 1;
    const int end = reverse ? 1 : 0;
    if (!coincident_trim_end(cut, end, rim, ON_ZERO_TOLERANCE) ||
	coincident_trim_end(cut, end, diverging, ON_ZERO_TOLERANCE) ||
	coincident_trim_end(cut, 1 - end, rim, ON_ZERO_TOLERANCE)) {
	bu_log("Incorrect partial rim contact, reverse %d\n", reverse);
	return 1;
    }
    return 0;
}


int
main(int, char *argv[])
{
    // Power-of-two rescaling preserves the conics exactly. The cubic
    // determinants fit in double, but their products overflow or underflow.
    constexpr int large_exponent = std::numeric_limits<double>::max_exponent / 4;
    bu_setprogname(argv[0]);
    // Keep the rise fixed while reducing the angle until the usual
    // line-line normal equations lose precision or become singular.
    const double long_edge = 10000.0;
    const double nearly_parallel_edge = 100000.0;
    return check_line_overlap_endpoints() +
	check_trim_end(false) + check_trim_end(true) +
	check_shallow_crossings(1.0) +
	check_shallow_crossings(long_edge) +
	check_shallow_crossings(nearly_parallel_edge) +
	check_disconnected_curve_overlaps() +
	check_polyline_crossing() +
	check_disconnected_curve_surface_overlaps() +
	check_degenerate_curve_surface_overlap_mapping() +
	check_closed_surface_overlap(false, false, 0.75) +
	check_closed_surface_overlap(true, true, 0.25) +
	check_closed_surface_overlap(false, true, 0.0) +
	check_closed_surface_overlap(false, false, 0.125, SeamCase::Thin) +
	check_closed_surface_overlap(true, true, 0.25, SeamCase::Thin) +
	check_closed_surface_overlap(false, true, 0.0, SeamCase::Thin) +
	check_closed_surface_overlap(false, false, 0.5, SeamCase::Refined) +
	check_closed_surface_overlap(false, true, 0.5, SeamCase::Refined) +
	check_tapered_surface_overlap(INTERSECTION_TOL / 10.0, false) +
	check_tapered_surface_overlap(INTERSECTION_TOL / 100.0, false) +
	check_tapered_surface_overlap(INTERSECTION_TOL / 100.0, true) +
	check_tapered_surface_overlap(INTERSECTION_TOL / 1000.0, false) +
	check_curve_samples_do_not_prove_overlap() +
	check_near_linear_curve_overlap() +
	// A single root, the same root with two near endpoints, and
	// two distinct roots of 3 - 16 t (1 - t).
	check_shallow_conics(-4.0, 0.0, 4.0, {0.5}) +
	check_shallow_conics(-0.75, 0.0, 0.75, {0.0, 0.5, 1.0}) +
	check_shallow_conics(3.0, -5.0, 3.0, {0.25, 0.75}) +
	check_near_tangent_conic_crossings(0) +
	check_near_tangent_conic_crossings(large_exponent) +
	check_near_tangent_conic_crossings(-large_exponent) +
	check_conic_endpoint_interiors() +
	// A shared tangent at the first knot, then a shared endpoint
	// with a second intersection in the interior of the span.
	check_shallow_conics(0.0, 0.0, 16.0, {0.0}) +
	check_shallow_conics(0.0, -8.0, 16.0, {0.0, 0.5}) +
	check_overlap_and_crossing() +
	check_circle_seam(0.0, ON_2PI, 1) +
	check_circle_seam(ON_PI / 3.0, ON_2PI, 2) +
	check_circle_seam(ON_PI / 3.0, ON_PI, 1) +
	check_circle_seam(-ON_PI / 6.0, ON_PI / 2.0, 2) +
	check_rational_difference_bound() +
	check_reparameterized_span() +
	check_internal_knot_overlap() +
	check_partial_spans() +
	check_disjoint_line() +
	check_reversed_rim() +
	check_curved_curve_overlap();
}
