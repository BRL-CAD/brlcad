/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#include "common.h"

#include <initializer_list>
#include <memory>
#include <utility>

#include "bu/app.h"
#include "bu/log.h"

#include "brep.h"

#include "../brep_defines.h"
#include "../boolean_loop.h"
#include "../ellipse_bounds.h"


static const double LOOP_LENGTH = 10.0;
static const double FIRST_SUBDIVISION = 2.5;
static const double SECOND_SUBDIVISION = 7.5;


static void
free_loop(ON_SimpleArray<ON_Curve *> &loop)
{
    for (int curve_index = 0; curve_index < loop.Count(); ++curve_index) {
	delete loop[curve_index];
    }
    loop.Empty();
}


static int
check_loop(const char *description, ON_SimpleArray<ON_Curve *> &loop,
	bool expected)
{
    const bool actual = loop_is_degenerate(loop);
    free_loop(loop);
    if (actual == expected) {
	return 0;
    }

    bu_log("%s returned %d instead of %d\n", description, actual, expected);
    return 1;
}


static bool
sampled_loop_is_degenerate(const ON_SimpleArray<ON_Curve *> &loop)
{
    ON_PolyCurve loop_curve;
    for (int curve_index = 0; curve_index < loop.Count(); ++curve_index) {
	if (loop[curve_index] == NULL ||
	    !append_boolean_loop_curve_to_polycurve(
		loop[curve_index]->Duplicate(), loop_curve))
	{
	    return false;
	}
    }

    const ON_Interval domain = loop_curve.Domain();
    const ON_3dPoint first = loop_curve.PointAt(domain.ParameterAt(0.25));
    const ON_3dPoint second = loop_curve.PointAt(domain.ParameterAt(0.75));
    return first.DistanceTo(second) < INTERSECTION_TOL;
}


static bool
append_line(
    ON_SimpleArray<ON_Curve *> &loop,
    const ON_3dPoint &start,
    const ON_3dPoint &end,
    double domain_start,
    double domain_end)
{
    ON_LineCurve *curve = new ON_LineCurve(start, end);
    if (curve == NULL || !curve->SetDomain(domain_start, domain_end)) {
	delete curve;
	return false;
    }

    loop.Append(curve);
    return true;
}


static int
check_asymmetric_segmented_retrace()
{
    ON_SimpleArray<ON_Curve *> loop;
    if (!append_line(loop, ON_3dPoint::Origin,
	    ON_3dPoint(LOOP_LENGTH, 0.0, 0.0), 0.0, 100.0))
    {
	return 1;
    }

    ON_3dPointArray points;
    points.Append(ON_3dPoint(LOOP_LENGTH, 0.0, 0.0));
    points.Append(ON_3dPoint(SECOND_SUBDIVISION, 0.0, 0.0));
    points.Append(ON_3dPoint(FIRST_SUBDIVISION, 0.0, 0.0));
    points.Append(ON_3dPoint::Origin);
    ON_PolylineCurve *reverse = new ON_PolylineCurve(points);
    if (reverse == NULL || !reverse->SetDomain(100.0, 101.0)) {
	delete reverse;
	free_loop(loop);
	return 1;
    }
    loop.Append(reverse);

    if (sampled_loop_is_degenerate(loop)) {
	bu_log("asymmetric segmented retrace did not distinguish sampled failure\n");
	free_loop(loop);
	return 1;
	}
    return check_loop("asymmetric segmented retrace", loop, true);
}


static int
check_oblique_loop_bounds()
{
    // Both midpoints are inside the other polyline's bounding box.
    // Each lies outside all the other curve's individual spans.
    const ON_3dPoint end(LOOP_LENGTH, LOOP_LENGTH, 0.0);
    ON_3dPointArray points;
    points.Append(ON_3dPoint::Origin);
    points.Append(ON_3dPoint(FIRST_SUBDIVISION, SECOND_SUBDIVISION, 0.0));
    points.Append(end);
    ON_SimpleArray<ON_Curve *> loop;
    loop.Append(new ON_PolylineCurve(points));
    points.Reverse();
    points[1] = ON_3dPoint(SECOND_SUBDIVISION, FIRST_SUBDIVISION, 0.0);
    loop.Append(new ON_PolylineCurve(points));
    if (!boolean_loop_has_unmatched_point(loop)) {
	bu_log("Span bounds did not rule out an oblique retrace\n");
	free_loop(loop);
	return 1;
    }
    return check_loop("oblique polyline loop", loop, false);
}


static int
check_segmented_corner_retrace()
{
    // The reverse arc covers the whole polyline, but neither line alone
    // covers it.  Its midpoint falls on the boundary of both boxes.
    const ON_3dPoint corner(LOOP_LENGTH, 0.0, 0.0);
    const ON_3dPoint end(LOOP_LENGTH, LOOP_LENGTH, 0.0);
    ON_3dPointArray points;
    points.Append(ON_3dPoint::Origin);
    points.Append(corner);
    points.Append(end);

    ON_SimpleArray<ON_Curve *> loop;
    loop.Append(new ON_PolylineCurve(points));
    if (!append_line(loop, end, corner, 0.0, 1.0) ||
	!append_line(loop, corner, ON_3dPoint::Origin, 1.0, 2.0)) {
	free_loop(loop);
	return 1;
    }
    return check_loop("segmented corner retrace", loop, true);
}


static int
check_curved_retrace()
{
    ON_NurbsCurve *forward = new ON_NurbsCurve(3, false, 3, 3);
    if (forward == NULL ||
	!forward->SetCV(0, ON_3dPoint::Origin) ||
	!forward->SetCV(1, ON_3dPoint(LOOP_LENGTH * 0.5, 2.0, 0.0)) ||
	!forward->SetCV(2, ON_3dPoint(LOOP_LENGTH, 0.0, 0.0)) ||
	!forward->MakeClampedUniformKnotVector())
    {
	delete forward;
	return 1;
    }

    ON_Curve *reverse = forward->Duplicate();
    if (reverse == NULL || !reverse->Reverse()) {
	delete forward;
	delete reverse;
	return 1;
    }

    ON_SimpleArray<ON_Curve *> loop;
    loop.Append(forward);
    loop.Append(reverse);
    return check_loop("curved retrace", loop, true);
}


static int
check_rectangle_is_retained()
{
    ON_SimpleArray<ON_Curve *> loop;
    if (!append_line(loop, ON_3dPoint::Origin,
	    ON_3dPoint(LOOP_LENGTH, 0.0, 0.0), 0.0, 1.0) ||
	!append_line(loop, ON_3dPoint(LOOP_LENGTH, 0.0, 0.0),
	    ON_3dPoint(LOOP_LENGTH, LOOP_LENGTH, 0.0), 1.0, 2.0) ||
	!append_line(loop, ON_3dPoint(LOOP_LENGTH, LOOP_LENGTH, 0.0),
	    ON_3dPoint(0.0, LOOP_LENGTH, 0.0), 2.0, 3.0) ||
	!append_line(loop, ON_3dPoint(0.0, LOOP_LENGTH, 0.0),
	    ON_3dPoint::Origin, 3.0, 4.0))
    {
	free_loop(loop);
	return 1;
    }

    return check_loop("rectangle", loop, false);
}


// Use an ellipse so that the tangent contact is a rational knot.
// Both a short secant and a near miss must go to the general solver.
static int
check_tangent_knot()
{
    ON_NurbsCurve rim;
    const ON_Ellipse ellipse(ON_Plane::World_xy, LOOP_LENGTH, FIRST_SUBDIVISION);
    if (!ellipse.GetNurbForm(rim) || !rim.ChangeDimension(2))
	return 1;
    // The top of the ellipse is the first quarter point. An
    // intersection assembled from two arcs puts a join here.
    ON_PolyCurve arcs;
    const ON_Interval domain = rim.Domain();
    const double top_knot = domain.ParameterAt(0.25);
    for (const auto &part : {ON_Interval(domain.Min(), top_knot),
	    ON_Interval(top_knot, domain.Max())}) {
	std::unique_ptr<ON_Curve> arc(rim.DuplicateCurve());
	if (!arc || !arc->Trim(part) || !arcs.Append(arc.get()))
	    return 1;
	arc.release();
    }
    const ON_Curve *boundaries[] = {&rim, &arcs};
    for (int orientation : {0, 1}) {
	if (orientation && (!rim.Reverse() || !arcs.Reverse()))
	    return 1;
	const double offset = 0.5 * INTERSECTION_TOL;
	for (double delta : {0.0, offset, -offset}) {
	    const double y = FIRST_SUBDIVISION + delta;
	    ON_LineCurve line(ON_2dPoint(-LOOP_LENGTH, y), ON_2dPoint(LOOP_LENGTH, y));
	    ON_PolyCurve linked;
	    if (!linked.Append(line.DuplicateCurve()))
		return 1;
	    for (const ON_Curve *boundary : boundaries) {
		double t, knot;
		const bool found = boolean_isolated_line_hit(linked, *boundary,
		    INTERSECTION_TOL, t, knot);
		if (found != ZERO(delta))
		    return 1;
		if (found) {
		    const ON_3dPoint top(0.0, y, 0.0);
		    if (boundary->PointAt(knot).DistanceTo(top) > ON_ZERO_TOLERANCE ||
			linked.PointAt(t).DistanceTo(top) > ON_ZERO_TOLERANCE)
			return 1;
		}
	    }
	}
    }
    return 0;
}


// Two piecewise linear sides with unequal parameter domains. The
// inverted end is one quarter as wide as the retained part.
static int
check_inverted_tip()
{
    const double tolerance = 1.0 / 1024.0;
    const double offset = tolerance / 4.0;
    const ON_3dPoint start(0.125, 0.125, 0.0), end(0.875, 0.875, 0.0);
    ON_3dPointArray points;
    points.Append(end);
    points.Append(start);
    ON_PolylineCurve back(points);
    if (!back.ChangeDimension(2) || !back.SetDomain(-2.0, -1.0))
	return 1;

    ON_NurbsSurface plane(3, false, 2, 2, 2, 2);
    const auto set_scale = [&](double side) {
	return plane.MakeClampedUniformKnotVector(0) && plane.MakeClampedUniformKnotVector(1) &&
	    plane.SetCV(0, 0, ON_3dPoint::Origin) &&
	    plane.SetCV(1, 0, ON_3dPoint(side, 0.0, 0.0)) &&
	    plane.SetCV(0, 1, ON_3dPoint(0.0, side, 0.0)) &&
	    plane.SetCV(1, 1, ON_3dPoint(side, side, 0.0)) && plane.IsValid();
    };
    const auto check = [&](double tip, double body, bool expected) {
	points.Empty();
	points.Append(start);
	points.Append(ON_3dPoint(0.25 - tip, 0.25 + tip, 0.0));
	points.Append(ON_3dPoint(0.75 + body, 0.75 - body, 0.0));
	points.Append(end);
	ON_PolylineCurve first(points);
	double ta = 0.0, tb = 0.0;
	if (!first.ChangeDimension(2) ||
	    boolean_inverted_tip(first, back, plane, tolerance, tolerance, ta, tb) != expected)
	    return false;
	if (!expected)
	    return true;
	const double crossing = 0.25 + 0.5 * tip / (tip + body);
	const ON_3dPoint p(crossing, crossing, 0.0);
	return first.PointAt(ta).DistanceTo(p) <= ON_ZERO_TOLERANCE &&
	    back.PointAt(tb).DistanceTo(p) <= ON_ZERO_TOLERANCE;
    };
    if (!set_scale(1.0) || !check(offset, tolerance, true) ||
	!check(-offset, tolerance, false) || !check(tolerance, tolerance, false) ||
	!check(offset, offset, false) ||
	!set_scale(LOOP_LENGTH) || !check(offset, tolerance, false))
    {
	bu_log("Incorrect crossing of two trims at an inverted tip\n");
	return 1;
    }
    return 0;
}


static bool
make_quarter_cylinder(ON_RevSurface &wall)
{
    auto *profile = ON_NurbsCurve::New(3, false, 2, 2);
    wall.m_curve = profile;
    wall.m_axis = ON_Line(ON_3dPoint::Origin, ON_3dPoint(0.0, 0.0, 1.0));
    wall.m_angle = ON_Interval(0.0, ON_PI / 2.0);
    wall.m_t = ON_Interval(0.0, 1.0);
    return profile && profile->MakeClampedUniformKnotVector() &&
	profile->SetCV(0, ON_3dPoint(LOOP_LENGTH, 0.0, 0.0)) &&
	profile->SetCV(1, ON_3dPoint(LOOP_LENGTH, 0.0, LOOP_LENGTH));
}


static int
check_revolution_cycles()
{
    ON_RevSurface wall;
    if (!make_quarter_cylinder(wall))
	return 1;
    ON_RevSurface copy(wall);
    if (!boolean_same_revolution_chart(&wall, &copy))
	return 1;
    // An unchanged angular locus can still use a different UV map.
    copy.m_t = ON_Interval(-1.0, 1.0);
    if (boolean_same_revolution_chart(&wall, &copy))
	return 1;

    ON_Brep sheet;
    if (!sheet.NewFace(wall) || !sheet.NewFace(wall))
	return 1;
    auto &loop = *sheet.m_F[0].OuterLoop();
    const auto indices = [](const ON_BrepLoop &rim) {
	return std::vector<int>(rim.m_ti.Array(), rim.m_ti.Array() + rim.TrimCount());
    };
    auto boundary = indices(loop);
    std::reverse(boundary.begin(), boundary.end());
    if (!boolean_order_outer_cycle(sheet, boundary))
	return 1;
    // Two independent rings must not be joined by proximity.
    const auto other = indices(*sheet.m_F[1].OuterLoop());
    boundary.insert(boundary.end(), other.begin(), other.end());
    if (boolean_order_outer_cycle(sheet, boundary))
	return 1;
    sheet.FlipLoop(loop);
    boundary = indices(loop);
    return boolean_order_outer_cycle(sheet, boundary) ? 1 : 0;
}


static int
check_revolution_coverage()
{
    ON_RevSurface outer;
    if (!make_quarter_cylinder(outer))
	return 1;
    ON_RevSurface inner(outer);
    // A narrower sweep using the full parameter domain.
    inner.m_angle = ON_Interval(outer.m_angle.ParameterAt(0.25), outer.m_angle.ParameterAt(0.75));

    const double base = 0.25, rim = 0.75;
    const ON_2dPoint a(0, base), b(1, base), c(1, rim), d(0, rim);
    ON_LineCurve bottom(a, b), right(b, c), top(c, d), left(d, a);
    ON_NurbsCurve arc(2, false, 3, 3);
    if (!arc.MakeClampedUniformKnotVector() || !arc.SetCV(0, ON_3dPoint(c)) ||
	!arc.SetCV(2, ON_3dPoint(d)))
	return 1;
    ON_SimpleArray<ON_Curve *> wide, narrow;
    for (ON_Curve *edge : {&bottom, &right, &top, &left})
	wide.Append(edge);
    narrow = wide;
    narrow[2] = &arc;
    const auto covered = [&]() {
	return BooleanPatchOutline::covers(outer, wide, inner, narrow, INTERSECTION_TOL);
    };

    // Equal endpoints hide a departure in either direction. A
    // displacement in profile coordinates scales with model height.
    const double step = INTERSECTION_TOL / LOOP_LENGTH;
    if (!arc.SetCV(1, ON_3dPoint(0.5, rim + 4.0 * step, 0.0)) || covered() ||
	!arc.SetCV(1, ON_3dPoint(0.5, rim - step, 0.0)) || !covered() ||
	BooleanPatchOutline::covers(inner, narrow, outer, wide, INTERSECTION_TOL)) {
	bu_log("Incorrect containment of a curved revolution patch\n");
	return 1;
    }

    // A return along the top gives two intervals on the same
    // meridian. A single enclosing interval would bridge the gap.
    ON_3dPointArray points;
    for (const ON_2dPoint &p : {c, ON_2dPoint(0.4, rim), ON_2dPoint(0.4, 0.8),
	    ON_2dPoint(0.6, 0.8), ON_2dPoint(0.6, 0.9), ON_2dPoint(0, 0.9), d})
	points.Append(ON_3dPoint(p));
    ON_PolylineCurve folded(points);
    if (!folded.ChangeDimension(2))
	return 1;
    wide[2] = &folded;
    if (!covered() || !arc.SetCV(1, ON_3dPoint(0.5, 0.95, 0.0)) || covered()) {
	bu_log("Incorrect coverage across a gap on a revolution patch\n");
	return 1;
    }
    // The same turn on the inset is safe when every crossing lies
    // between the two outer rims. A protruding return must survive.
    wide[2] = &top;
    narrow[2] = &folded;
    if (covered() || !folded.Translate(ON_3dVector(0.0, -0.2, 0.0)))
	return 1;
    ON_LineCurve rise(b, ON_2dPoint(folded.PointAtStart()));
    ON_LineCurve fall(ON_2dPoint(folded.PointAtEnd()), a);
    narrow[1] = &rise;
    narrow[3] = &fall;
    if (!covered()) {
	bu_log("Covered return on a revolution patch rejected\n");
	return 1;
    }
    return 0;
}


static int
check_ruled_coverage()
{
    ON_NurbsSurface wall(3, false, 3, 2, 3, 2);
    if (!wall.MakeClampedUniformKnotVector(0) || !wall.MakeClampedUniformKnotVector(1))
	return 1;
    for (int i : {0, 1, 2})
	for (int j : {0, 1})
	    if (!wall.SetCV(i, j, ON_3dPoint(i, i == 1 ? 1.0 : 0.0, j * LOOP_LENGTH)))
		return 1;

    // At u > 1/4 the wall has two strips. A rectangle can land
    // entirely in either strip, or span their gap with all four
    // corners still inside.
    ON_3dPointArray points;
    for (const auto &p : {ON_2dPoint(0, 0), ON_2dPoint(1, 0), ON_2dPoint(1, 0.25),
	    ON_2dPoint(0.25, 0.25), ON_2dPoint(0.25, 0.75), ON_2dPoint(1, 0.75),
	    ON_2dPoint(1, 1), ON_2dPoint(0, 1), ON_2dPoint(0, 0)})
	points.Append(ON_3dPoint(p));
    ON_PolylineCurve rim(points);
    if (!rim.ChangeDimension(2))
	return 1;
    ON_SimpleArray<ON_Curve *> outline;
    outline.Append(&rim);
    ON_NurbsSurface patch(wall);
    const auto covered = [&](double low, double high) {
	const ON_2dPoint a(0.5, low), b(1, low), c(1, high), d(0.5, high);
	ON_LineCurve bottom(a, b), right(b, c), top(c, d), left(d, a);
	ON_SimpleArray<ON_Curve *> inset;
	for (ON_Curve *edge : {&bottom, &right, &top, &left})
	    inset.Append(edge);
	return BooleanPatchOutline::covers(wall, outline, patch, inset, INTERSECTION_TOL);
    };
    if (!covered(0.0, 0.25) || !covered(0.75, 1.0) || covered(0.125, 0.875) ||
	!rim.Reverse() || !covered(0.0, 0.25) ||
	!patch.Translate(ON_3dVector(0.0, INTERSECTION_TOL, 0.0)) || covered(0.0, 0.25)) {
	bu_log("Incorrect containment of a ruled wall patch\n");
	return 1;
    }
    return 0;
}


static int
check_polygon_coverage()
{
    const ON_2dPoint a(0, 0), b(0, LOOP_LENGTH), c(LOOP_LENGTH, LOOP_LENGTH), d(LOOP_LENGTH, 0);
    ON_LineCurve left(a, b), top(b, c), right(c, d), bottom(d, a);
    ON_SimpleArray<ON_Curve *> cutter, inner;
    cutter.Append(&left);
    cutter.Append(&top);
    cutter.Append(&right);
    cutter.Append(&bottom);

    ON_LineCurve base(a, d), rise(d, c), fall(b, a);
    ON_NurbsCurve arc(2, true, 3, 3);
    const double weight = 2.0;
    const auto set_height = [&](double height) {
	return arc.SetCV(1, ON_4dPoint(weight * LOOP_LENGTH / 2.0, weight * height, 0, weight));
    };
    const auto covered = [&]() {
	return boolean_loop_covered_by_polygon(inner, cutter, INTERSECTION_TOL);
    };
    if (!arc.MakeClampedUniformKnotVector() ||
	!arc.SetCV(0, ON_3dPoint(c)) || !arc.SetCV(2, ON_3dPoint(b)))
	return 1;
    inner.Append(&base);
    inner.Append(&rise);
    inner.Append(&arc);
    inner.Append(&fall);
    // Both endpoints remain on the boundary. Even a protrusion
    // smaller than the intersection tolerance must be preserved.
    if (!set_height(LOOP_LENGTH / 2.0) || !covered() ||
	!set_height(LOOP_LENGTH + INTERSECTION_TOL / 2.0) || covered())
    {
	bu_log("Incorrect polygon coverage of a tangent rational curve\n");
	return 1;
    }
    // A curved cutter cannot be replaced by its endpoint polygon.
    if (!set_height(LOOP_LENGTH / 2.0))
	return 1;
    ON_NurbsCurve bent(arc);
    if (!bent.Reverse())
	return 1;
    cutter[1] = &bent;
    return !set_height(LOOP_LENGTH) || covered() ? 1 : 0;
}


static int
check_line_proximity()
{
    const double near_gap = INTERSECTION_TOL / 4.0;
    const double far_gap = 2.0 * INTERSECTION_TOL;
    ON_LineCurve cut(ON_2dPoint::Origin, ON_2dPoint(LOOP_LENGTH, 0.0));
    for (double offset : {near_gap, -near_gap}) {
	ON_LineCurve rim(ON_2dPoint(0.0, far_gap), ON_2dPoint(LOOP_LENGTH, offset));
	// Both pairs are within tolerance here, but only one rim
	// actually crosses the cut. Retain the endpoint in either case.
	ON_X_EVENT hit;
	hit.m_type = ON_X_EVENT::ccx_point;
	const double fraction = SECOND_SUBDIVISION / LOOP_LENGTH;
	hit.m_A[0] = cut.PointAt(cut.Domain().ParameterAt(fraction));
	hit.m_B[0] = rim.PointAt(rim.Domain().ParameterAt(fraction));
	if (boolean_spurious_line_hit(cut, rim, hit, INTERSECTION_TOL) != (offset > 0.0))
	    return 1;
	hit.m_A[0] = cut.PointAtEnd();
	hit.m_B[0] = rim.PointAtEnd();
	if (boolean_spurious_line_hit(cut, rim, hit, INTERSECTION_TOL))
	    return 1;
    }
    return 0;
}


static int
check_shallow_crossing()
{
    // The rational quadratic crosses the line at its midpoint. With
    // weights 1,2,1 the signed numerator there is (-2 - 8 + 10)/4.
    const double gap = 2.0 * INTERSECTION_TOL;
    const double weight = 2.0;
    const double middle = 0.5 * LOOP_LENGTH;
    ON_LineCurve cut(ON_2dPoint(0.0, 0.0), ON_2dPoint(LOOP_LENGTH, 0.0));
    ON_NurbsCurve arc(2, true, 3, 3);
    if (!arc.MakeClampedUniformKnotVector() ||
	!arc.SetCV(0, ON_3dPoint(0.0, -gap, 0.0)) ||
	!arc.SetCV(1, ON_4dPoint(weight * middle, -weight * gap, 0.0, weight)) ||
	!arc.SetCV(2, ON_3dPoint(LOOP_LENGTH, 5.0 * gap, 0.0)))
	return 1;

    const ON_3dPoint hit(middle, 0.0, 0.0);
    double t, u;
    const auto crossing = [&](const ON_LineCurve &line, const ON_Curve &boundary) {
	return boolean_isolated_line_hit(line, boundary, INTERSECTION_TOL, t, u);
    };
    // A hit on the infinite extension is outside the finite cut.
    const ON_LineCurve short_cut(ON_2dPoint(0.0, 0.0), ON_2dPoint(middle * 0.5, 0.0));
    // Ruled sections can be quartics, and the splitter wraps even
    // a single section in a polycurve. Both must keep the same root.
    for (int degree : {2, 4}) {
	ON_NurbsCurve section(arc);
	if (section.Degree() < degree && !section.IncreaseDegree(degree))
	    return 1;
	for (bool reverse : {false, true}) {
	    if (reverse && !section.Reverse())
		return 1;
	    ON_PolyCurve linked;
	    const ON_Interval linked_domain(-FIRST_SUBDIVISION, SECOND_SUBDIVISION);
	    if (!linked.Append(section.DuplicateCurve()) ||
		!linked.SetDomain(linked_domain.Min(), linked_domain.Max()))
		return 1;
	    const ON_Curve *boundaries[] = {&section, &linked};
	    for (const auto *boundary : boundaries) {
		if (crossing(short_cut, *boundary))
		    return 1;
		for (bool reverse_cut : {false, true}) {
		    if ((reverse_cut && !cut.Reverse()) || !crossing(cut, *boundary) ||
			boundary->PointAt(u).DistanceTo(hit) > ON_ZERO_TOLERANCE ||
			cut.PointAt(t).DistanceTo(hit) > ON_ZERO_TOLERANCE)
			return 1;
		}
	    }
	}
    }
    // An endpoint inside the overlap band and two crossings both
    // require the ordinary intersection events.
    if (!arc.SetCV(2, ON_3dPoint(LOOP_LENGTH, 0.5 * INTERSECTION_TOL, 0.0)) ||
	crossing(cut, arc) ||
	!arc.SetCV(0, ON_3dPoint(0.0, gap, 0.0)) ||
	!arc.SetCV(2, ON_3dPoint(LOOP_LENGTH, gap, 0.0)) ||
	crossing(cut, arc))
	return 1;
    return 0;
}


// Both cubics bow to the same side of a seam, inside one tolerance
// band. The common endpoint is exact in both parameter directions.
static int
check_short_curve_contact()
{
    const double step = INTERSECTION_TOL / 10.0;
    const auto arc = [step](ON_NurbsCurve &curve, double rise) {
	ON_BezierCurve bezier(2, false, 4);
	return bezier.SetCV(0, ON_3dPoint::Origin) &&
	    bezier.SetCV(1, ON_3dPoint(-step, rise, 0.0)) &&
	    bezier.SetCV(2, ON_3dPoint(-step, 2.0 * rise, 0.0)) &&
	    bezier.SetCV(3, ON_3dPoint(0.0, 3.0 * rise, 0.0)) &&
	    bezier.GetNurbForm(curve) == 1;
    };
    ON_NurbsCurve lower, upper;
    if (!arc(lower, -step) || !arc(upper, step))
	return 1;
    double t, u;
    for (int i : {0, 1}) {
	for (int j : {0, 1}) {
	    ON_NurbsCurve a(lower), b(upper);
	    if ((i && !a.Reverse()) || (j && !b.Reverse()) ||
		!boolean_short_curve_contact(a, b, INTERSECTION_TOL, t, u) ||
		!EQUAL(t, a.Domain()[i]) || !EQUAL(u, b.Domain()[j]))
	    {
		bu_log("Lost a shared endpoint inside the spline intersection tolerance\n");
		return 1;
	    }
	}
    }
    // With equal x controls the modified upper arc dips below the
    // lower one at its midpoint, then crosses back before its end.
    ON_NurbsCurve returning(upper);
    if (!returning.SetCV(2, ON_3dPoint(-step, -8.0 * step, 0.0)) ||
	boolean_short_curve_contact(lower, returning, INTERSECTION_TOL, t, u) ||
	boolean_short_curve_contact(lower, lower, INTERSECTION_TOL, t, u) ||
	!upper.Translate(ON_3dVector(0.0, ON_EPSILON, 0.0)) ||
	boolean_short_curve_contact(lower, upper, INTERSECTION_TOL, t, u))
    {
	bu_log("An unresolved short spline pair was classified as one contact\n");
	return 1;
    }
    return 0;
}


static int
check_split_circle()
{
    const double step = INTERSECTION_TOL;
    const ON_Circle circle(ON_Plane::World_xy, 1.0);
    const double split = M_PI_4;
    ON_ArcCurve a(ON_Arc(circle, ON_Interval(split - step, split)), 0.0, step);
    ON_ArcCurve b(ON_Arc(circle, ON_Interval(split, split + step)), step, 2.0 * step);
    if (!a.ChangeDimension(2) || !b.ChangeDimension(2))
	return 1;
    double t, u;
    if (!boolean_short_curve_contact(a, b, step, t, u) || !EQUAL(t, step) || !EQUAL(u, step) ||
	!boolean_short_curve_contact(b, a, step, t, u) || !EQUAL(t, step) || !EQUAL(u, step))
	return 1;

    // Adjacent parameter ranges alone do not exclude a gap or a return
    // over the very same arc.
    ON_ArcCurve back(a);
    if (!back.Reverse() || !back.SetDomain(step, 2.0 * step) ||
	boolean_short_curve_contact(a, back, step, t, u) ||
	!b.Rotate(0.5 * step, ON_3dVector::ZAxis, ON_3dPoint::Origin) ||
	boolean_short_curve_contact(a, b, step, t, u))
	return 1;
    return 0;
}


// Shallow spline contacts can produce long proximity overlaps. The
// certificate must distinguish separation from a returning crossing
// and a genuinely shared run, independently of parameter direction.
static int
check_isolated_overlap_contact()
{
    const double rim_drop = 2.0 * INTERSECTION_TOL;
    const double cut_rise = 0.6 * INTERSECTION_TOL;
    const auto profile = [](ON_NurbsCurve &curve, std::initializer_list<ON_3dPoint> controls) {
	ON_BezierCurve bezier(2, false, static_cast<int>(controls.size()));
	int i = 0;
	for (const auto &point : controls)
	    if (!bezier.SetCV(i++, point))
		return false;
	return bezier.GetNurbForm(curve) == 1;
    };
    ON_NurbsCurve rim, cut;
    if (!profile(rim, {ON_3dPoint::Origin,
	    ON_3dPoint(0.5 * LOOP_LENGTH, -0.5 * rim_drop, 0.0),
	    ON_3dPoint(LOOP_LENGTH, -rim_drop, 0.0)}) ||
	!profile(cut, {ON_3dPoint::Origin,
	    ON_3dPoint(LOOP_LENGTH / 3.0, cut_rise / 6.0, 0.0),
	    ON_3dPoint(2.0 * LOOP_LENGTH / 3.0, 0.5 * cut_rise, 0.0),
	    ON_3dPoint(LOOP_LENGTH, cut_rise, 0.0)}))
	return 1;
    const auto overlap = [](const ON_Curve &a, const ON_Curve &b,
	bool reverse_a, bool reverse_b, bool reverse_event, double fraction) {
	ON_X_EVENT event;
	event.m_type = ON_X_EVENT::ccx_overlap;
	event.m_a[0] = a.Domain()[reverse_a ? 1 : 0];
	event.m_a[1] = a.Domain().ParameterAt(reverse_a ? 1.0 - fraction : fraction);
	event.m_b[0] = b.Domain()[reverse_b ? 1 : 0];
	event.m_b[1] = b.Domain().ParameterAt(reverse_b ? 1.0 - fraction : fraction);
	if (reverse_event) {
	    std::swap(event.m_a[0], event.m_a[1]);
	    std::swap(event.m_b[0], event.m_b[1]);
	}
	for (int i : {0, 1}) {
	    event.m_A[i] = a.PointAt(event.m_a[i]);
	    event.m_B[i] = b.PointAt(event.m_b[i]);
	}
	return event;
    };
    constexpr int quartic_degree = 4;
    constexpr double speed_ratio = 128.0;
    constexpr double translated_coordinate = 100000.0;
    for (int degree : {quartic_degree, BooleanQuadraticRadiusBounds::MAXIMUM_DEGREE}) {
	for (bool reverse_a : {false, true}) {
	    for (bool reverse_b : {false, true}) {
		for (double offset : {0.0, translated_coordinate}) {
		    for (double angle : {0.0, ON_PI / 7.0}) {
			ON_NurbsCurve a(rim), b(cut);
			const ON_3dVector translation(offset, -2.0 * offset, 0.0);
			const auto place = [&](ON_NurbsCurve &curve, bool reverse) {
			    return curve.IncreaseDegree(degree) &&
				curve.Rotate(angle, ON_zaxis, ON_3dPoint::Origin) && curve.Translate(translation) &&
				(!reverse || curve.Reverse());
			};
			if (!b.Reparameterize(speed_ratio) || !place(a, reverse_a) || !place(b, reverse_b))
			    return 1;
			for (bool reverse_event : {false, true}) {
			    const auto event = overlap(a, b, reverse_a, reverse_b, reverse_event, 0.25);
			    double t, u;
			    if (!boolean_isolated_overlap_contact(a, b, event, nullptr,
				    INTERSECTION_TOL, ON_ZERO_TOLERANCE, t, u) ||
				a.PointAt(t).DistanceTo(b.PointAt(u)) >
				    boolean_coordinate_roundoff_tolerance(a.BoundingBox()))
			    {
				bu_log("Lost an isolated spline endpoint contact\n");
				return 1;
			    }
			}
		    }
		}
	    }
	}
    }

    double t, u;
    ON_NurbsCurve crossing;
    if (!profile(crossing, {ON_3dPoint::Origin,
	    ON_3dPoint(0.25 * LOOP_LENGTH, cut_rise / 6.0, 0.0),
	    ON_3dPoint(0.5 * LOOP_LENGTH, cut_rise / 3.0, 0.0),
	    ON_3dPoint(0.75 * LOOP_LENGTH, -cut_rise / 6.0, 0.0),
	    ON_3dPoint(LOOP_LENGTH, -2.0 * rim_drop, 0.0)}))
	return 1;
    if (boolean_isolated_overlap_contact(rim, crossing,
	    overlap(rim, crossing, false, false, false, 0.99), nullptr,
	    INTERSECTION_TOL, ON_ZERO_TOLERANCE, t, u))
    {
	bu_log("An endpoint certificate removed a returning crossing\n");
	return 1;
    }
    ON_NurbsCurve coincident(rim);
    if (!coincident.IncreaseDegree(quartic_degree) || !coincident.Reparameterize(speed_ratio) ||
	boolean_isolated_overlap_contact(rim, coincident,
	    overlap(rim, coincident, false, false, false, 0.25), nullptr,
	    INTERSECTION_TOL, ON_ZERO_TOLERANCE, t, u))
    {
	bu_log("An endpoint certificate removed a shared spline run\n");
	return 1;
    }

    // The same small UV discrepancy exceeds coordinate precision
    // after lifting to a chart with a large scale.
    constexpr double model_scale = 1.0e8;
    const double endpoint_shift = 64.0 * ON_EPSILON;
    ON_NurbsCurve shifted_rim(rim);
    ON_PlaneSurface stretched(ON_xy_plane);
    if (!shifted_rim.Translate(ON_3dVector(0.0, -endpoint_shift, 0.0)) ||
	!stretched.SetDomain(0, -1.0, 1.0) || !stretched.SetDomain(1, -1.0, 1.0) ||
	!stretched.SetExtents(0, ON_Interval(-model_scale, model_scale), false) ||
	!stretched.SetExtents(1, ON_Interval(-model_scale, model_scale), false))
	return 1;
    const auto event = overlap(shifted_rim, cut, false, false, false, 0.25);
    if (!boolean_isolated_overlap_contact(shifted_rim, cut, event, nullptr,
	    INTERSECTION_TOL, ON_ZERO_TOLERANCE, t, u) ||
	boolean_isolated_overlap_contact(shifted_rim, cut, event, &stretched,
	    INTERSECTION_TOL, ON_ZERO_TOLERANCE, t, u))
    {
	bu_log("A UV endpoint certificate hid a model-space gap\n");
	return 1;
    }
    return 0;
}


static int
check_corner_crossings()
{
    // x = -y^2. A pointed corner projects a hundredth of the way
    // past the rim, so the crossings are much closer than the base.
    ON_NurbsCurve rim(2, false, 3, 3);
    if (!rim.MakeClampedUniformKnotVector() ||
	!rim.SetCV(0, ON_3dPoint(-1.0, -1.0, 0.0)) ||
	!rim.SetCV(1, ON_3dPoint(1.0, 0.0, 0.0)) ||
	!rim.SetCV(2, ON_3dPoint(-1.0, 1.0, 0.0)))
	return 1;

    const double reach = 0.01, width = INTERSECTION_TOL;
    const ON_2dPoint lower(-1.0, -width), upper(-1.0, width), tip(reach, 0.0);
    const ON_LineCurve incoming(lower, tip), outgoing(tip, upper);
    ON_3dPoint a, b;
    const auto crosses = [&](const ON_LineCurve &side) {
	return boolean_corner_crossings(rim, incoming, side, INTERSECTION_TOL, a, b);
    };
    for (bool reverse : {false, true}) {
	if ((reverse && !rim.Reverse()) || !crosses(outgoing) ||
	    !(a.y < 0.0 && b.y > 0.0 && a.DistanceTo(b) < INTERSECTION_TOL) ||
	    !NEAR_ZERO(a.y + b.y, ON_ZERO_TOLERANCE) ||
	    !NEAR_ZERO(a.y * a.y + a.x, ON_ZERO_TOLERANCE))
	    return 1;
    }
    // A retrace, an incomplete crossing and unrelated sides give
    // no evidence for a new edge on the rim.
    return crosses(ON_LineCurve(tip, lower)) ||
	crosses(ON_LineCurve(tip, ON_2dPoint(reach / 2.0, width))) ||
	crosses(ON_LineCurve(ON_2dPoint(reach, width), upper)) ? 1 : 0;
}


// The endpoint of this quarter ellipse touches the middle of
// a straight segment. Unequal weights move the parameter of that
// midpoint. A secant or near miss must go to ordinary intersection.
static int
check_supporting_endpoint()
{
    ON_NurbsCurve arc;
    const ON_Ellipse ellipse(ON_Plane::World_xy, LOOP_LENGTH, FIRST_SUBDIVISION);
    if (!ellipse.GetNurbForm(arc) || !arc.ChangeDimension(2) ||
	!arc.Trim(ON_Interval(arc.Domain().Min(), arc.Domain().ParameterAt(0.25))))
	return 1;
    const double weight = 2.0;
    const double offset = 0.5 * INTERSECTION_TOL;
    for (bool reverse : {false, true}) {
	if (reverse && !arc.Reverse())
	    return 1;
	// At a shared vertex, use the original endpoint on the first
	// pass. A slight downward tilt gives a second intersection
	// near the vertex and must still go to the general solver.
	for (double drop : {0.0, offset}) {
	    ON_LineCurve edge(ON_2dPoint(0.0, FIRST_SUBDIVISION),
		ON_2dPoint(LOOP_LENGTH, FIRST_SUBDIVISION - drop));
	    if (reverse && !edge.Reverse())
		return 1;
	    double t, knot;
	    if (boolean_isolated_line_hit(edge, arc, INTERSECTION_TOL, t, knot))
		return 1;
	    const bool found = boolean_isolated_line_hit(edge, arc,
		INTERSECTION_TOL, t, knot, BooleanEndpointMode::Shared);
	    if (found != ZERO(drop) || (found &&
		(!EQUAL(t, edge.Domain()[reverse ? 1 : 0]) ||
		 !EQUAL(knot, arc.Domain()[reverse ? 0 : 1]))))
		return 1;
	}
	for (double delta : {0.0, offset, -offset}) {
	    const double y = FIRST_SUBDIVISION + delta;
	    ON_NurbsCurve cut(2, true, 2, 2);
	    if (!cut.SetCV(0, ON_4dPoint(-LOOP_LENGTH * weight, y * weight, 0.0, weight)) ||
		!cut.SetCV(1, ON_3dPoint(LOOP_LENGTH, y, 0.0)) ||
		!cut.MakeClampedUniformKnotVector())
		return 1;
	    double t, knot;
	    const bool found = boolean_isolated_line_hit(cut, arc,
		INTERSECTION_TOL, t, knot, BooleanEndpointMode::Project);
	    if (found != ZERO(delta))
		return 1;
	    if (found && (arc.PointAt(knot).DistanceTo(cut.PointAt(t)) > ON_ZERO_TOLERANCE ||
		!ON_NearZero(t - weight / (weight + 1.0), ON_ZERO_TOLERANCE)))
		return 1;
	}
    }
    return 0;
}


// A fine polyline fit stays within the proximity band for several
// spans. A shared span or a return across the rim is not isolated.
static int
check_polyline_endpoint()
{
    const ON_LineCurve rim(ON_2dPoint(-LOOP_LENGTH, 0), ON_2dPoint(LOOP_LENGTH, 0));
    const double offset = 0.5 * INTERSECTION_TOL;
    for (double height : {offset, 0.0, -offset}) {
	ON_3dPointArray points;
	points.Append(ON_3dPoint::Origin);
	points.Append(ON_3dPoint(FIRST_SUBDIVISION, height, 0));
	points.Append(ON_3dPoint(SECOND_SUBDIVISION, offset, 0));
	points.Append(ON_3dPoint(LOOP_LENGTH, FIRST_SUBDIVISION, 0));
	ON_PolylineCurve path(points);
	if (!path.ChangeDimension(2))
	    return 1;
	for (bool reverse : {false, true}) {
	    if (reverse && !path.Reverse())
		return 1;
	    double t, u;
	    if (boolean_isolated_line_hit(rim, path, INTERSECTION_TOL, t, u, BooleanEndpointMode::Shared))
		return 1;
	    const bool found = boolean_isolated_line_hit(rim, path, INTERSECTION_TOL,
		t, u, BooleanEndpointMode::Project);
	    if (found != (height > 0.0) || (found &&
		(!EQUAL(t, rim.Domain().Mid()) || !EQUAL(u, path.Domain()[reverse ? 1 : 0]))))
		return 1;
	}
    }
    return 0;
}


// Matching ends alone cannot certify a short seam. Check a bowed
// model, a return along the line, and a lift that leaves the chord
// between its ends on a cylinder.
static int
check_seam_chord()
{
    const double tolerance = INTERSECTION_TOL;
    const ON_Line line(ON_3dPoint::Origin, ON_3dPoint(LOOP_LENGTH, 0.0, 0.0));
    ON_NurbsCurve model(3, true, 3, 3);
    for (int i : {0, 1}) {
	model.SetKnot(i, 0.0);
	model.SetKnot(i + 2, 1.0);
	model.SetCV(2 * i, line.PointAt(i));
    }
    const ON_3dVector offset = tolerance * ON_3dVector::YAxis;
    if (!model.SetCV(1, line.PointAt(0.5) + 0.5 * offset) ||
	!boolean_curve_follows_chord(model, line, tolerance) ||
	!model.SetCV(1, line.PointAt(0.5) + 3.0 * offset) ||
	boolean_curve_follows_chord(model, line, tolerance) ||
	!model.SetCV(1, line.PointAt(1.5)) ||
	boolean_curve_follows_chord(model, line, tolerance))
	return 1;

    ON_Brep brep;
    const ON_Cylinder cylinder(ON_Circle(ON_3dPoint::Origin, LOOP_LENGTH), LOOP_LENGTH);
    auto *wall = cylinder.RevSurfaceForm();
    if (!wall)
	return 1;
    ON_BrepFace &face = brep.NewFace(brep.AddSurface(wall));
    ON_BrepLoop &loop = brep.NewLoop(ON_BrepLoop::outer, face);
    const ON_2dPoint start(0.0, 0.0), end(ON_PI / 2.0, LOOP_LENGTH);
    auto *trace = new ON_LineCurve(start, end);
    const auto &trim = brep.NewTrim(false, loop, brep.AddTrimCurve(trace));
    const ON_Line chord(wall->PointAt(start.x, start.y), wall->PointAt(end.x, end.y));
    const double sag = LOOP_LENGTH * (1.0 - std::cos(end.x / 2.0));
    size_t subdivisions = 0;
    if (!boolean_trim_follows_chord(trim, chord, 2.0 * sag, subdivisions, false) ||
	boolean_trim_follows_chord(trim, chord, 2.0 * sag, subdivisions, true) ||
	boolean_trim_follows_chord(trim, chord, 0.5 * sag, subdivisions, false))
	return 1;
    return 0;
}


// A short corner and a nearly complete loop can both have
// endpoints closer together than the model tolerance.
static int
check_translated_segment()
{
    // A full circle has coincident endpoints at either scale. Only
    // the smaller circle fits inside the tolerance in every direction.
    const double small_radius = INTERSECTION_TOL / 4.0;
    const ON_3dVector offset(LOOP_LENGTH, -LOOP_LENGTH, LOOP_LENGTH);
    for (double radius : {small_radius, LOOP_LENGTH}) {
	ON_NurbsCurve curve;
	const bool small = radius < INTERSECTION_TOL;
	if (!ON_Circle(ON_3dPoint::Origin, radius).GetNurbForm(curve) ||
	    boolean_collapsible_segment(curve, INTERSECTION_TOL, true) != small ||
	    !curve.Translate(offset) ||
	    boolean_collapsible_segment(curve, INTERSECTION_TOL, true) != small ||
	    boolean_collapsible_segment(curve, INTERSECTION_TOL, false)) {
	    bu_log("Incorrect extent for a circular segment of radius %g\n", radius);
	    return 1;
	}
    }
    return 0;
}


static int
check_collapsed_trace()
{
    // The same UV excursion fits in the tolerance on a regular span
    // and covers half a panel on the compressed span. The trace always
    // returns to its start, so its endpoint chord cannot distinguish them.
    const double step = INTERSECTION_TOL / (32.0 * LOOP_LENGTH);
    ON_NurbsSurface wall(3, false, 2, 2, 4, 2);
    if (!wall.MakeClampedUniformKnotVector(0, 1.0) ||
	!wall.MakeClampedUniformKnotVector(1, 1.0) ||
	!wall.SetKnot(0, 1, step))
	return 1;
    for (int i = 0; i < wall.CVCount(0); ++i)
	for (int j : {0, 1})
	    if (!wall.SetCV(i, j, ON_3dPoint(i * LOOP_LENGTH, j * LOOP_LENGTH, 0.0)))
		return 1;
    ON_NurbsCurve trace(2, false, 3, 3);
    if (!trace.MakeClampedUniformKnotVector())
	return 1;
    for (double start : {0.0, FIRST_SUBDIVISION}) {
	for (int i : {0, 1, 2})
	    if (!trace.SetCV(i, ON_3dPoint(i == 1 ? start + step : start, 0.5, 0.0)))
		return 1;
	if (boolean_collapsed_trace(wall, trace, INTERSECTION_TOL, INTERSECTION_TOL) !=
		(start > 0.0)) {
	    bu_log("Incorrect surface displacement bound at u=%g\n", start);
	    return 1;
	}
	// The first eighth fits in half the UV allowance of the
	// complete excursion. The compressed span still amplifies it.
	const ON_Interval part = trace.Domain().ParameterAt(ON_Interval(0.0, 0.125));
	const double limit = step / 2.0;
	const ON_Interval outside(trace.Domain().Min() - step, part.Max());
	if (boolean_collapsed_trace(wall, trace, limit, INTERSECTION_TOL) ||
	    boolean_collapsed_trace(wall, trace, limit, INTERSECTION_TOL, &outside) ||
	    boolean_collapsed_trace(wall, trace, limit, INTERSECTION_TOL, &part) != (start > 0.0)) {
	    bu_log("Incorrect clipped trace bound at u=%g\n", start);
	    return 1;
	}
    }
    return 0;
}


static int
check_point_contact()
{
    const ON_Circle circle(ON_3dPoint::Origin, LOOP_LENGTH);
    ON_NurbsCurve rim;
    if (!circle.GetNurbForm(rim) || !rim.SetDomain(0.0, 1.0))
	return 1;
    const double step = INTERSECTION_TOL / (4.0 * circle.Circumference());
    const ON_Interval corner(0.5 - step, 0.5 + step);
    const ON_Interval loop(step, 1.0 - step);
    // A second pass resolves this corner into two distinct endpoints.
    const double refined = 0.5 * rim.PointAt(corner.Min()).DistanceTo(rim.PointAt(corner.Max()));
    if (!boolean_point_contact(rim, corner, INTERSECTION_TOL) ||
	boolean_point_contact(rim, corner, refined) ||
	rim.PointAt(loop.Min()).DistanceTo(rim.PointAt(loop.Max())) >= INTERSECTION_TOL ||
	boolean_point_contact(rim, loop, INTERSECTION_TOL))
	return 1;

    // A native circle can use a domain unrelated to its circumference.
    ON_ArcCurve arc(circle);
    const ON_Interval domain(-1.0, 3.0);
    if (!arc.SetDomain(domain.Min(), domain.Max()) ||
	!boolean_point_contact(arc, domain.ParameterAt(corner), INTERSECTION_TOL) ||
	boolean_point_contact(arc, domain.ParameterAt(corner), refined) ||
	boolean_point_contact(arc, domain.ParameterAt(loop), INTERSECTION_TOL))
    {
	bu_log("Incorrect point contact on a clipped circular arc\n");
	return 1;
    }

    // A polyline can reach the same point on both sides of a knot
    // even when its intervening vertex lies outside the tolerance.
    const ON_3dPoint base(LOOP_LENGTH, LOOP_LENGTH, 0.0);
    ON_3dPointArray points;
    points.Append(base);
    points.Append(base + LOOP_LENGTH * ON_3dVector::XAxis);
    points.Append(base);
    points.Append(base + LOOP_LENGTH * ON_3dVector::YAxis);
    ON_PolylineCurve path(points);
    path.m_t[0] = -1.0;
    path.m_t[1] = -0.75;
    path.m_t[2] = 0.0;
    path.m_t[3] = 1.0;
    const ON_Interval incoming(path.m_t[0], path.m_t[1]);
    const ON_Interval outgoing(path.m_t[1], path.m_t[2]);
    const double fraction = 0.5 * INTERSECTION_TOL / LOOP_LENGTH;
    const ON_Interval tip(incoming.ParameterAt(1.0 - fraction), outgoing.ParameterAt(fraction));
    const ON_Interval retrace(incoming.Min(), outgoing.Max());
    if (!path.IsValid() || !boolean_point_contact(path, tip, INTERSECTION_TOL) ||
	boolean_point_contact(path, tip, 0.25 * INTERSECTION_TOL) ||
	boolean_point_contact(path, retrace, INTERSECTION_TOL))
	return 1;
    return 0;
}


static int
check_corner_clip()
{
    ON_NurbsSurface wall(3, false, 2, 2, 2, 2);
    if (!wall.MakeClampedUniformKnotVector(0, 1.0) ||
	!wall.MakeClampedUniformKnotVector(1, 1.0))
	return 1;
    for (int i : {0, 1})
	for (int j : {0, 1})
	    if (!wall.SetCV(i, j, ON_3dPoint(i * LOOP_LENGTH, j * LOOP_LENGTH, 0.0)))
		return 1;

    ON_3dPointArray points;
    points.Append(ON_3dPoint::Origin);
    points.Append(ON_3dPoint(1.0, 1.0, 0.0));
    points.Append(ON_3dPoint::Origin);
    points.Append(ON_3dPoint(0.0, 1.0, 0.0));
    ON_PolylineCurve path(points);
    if (!path.ChangeDimension(2) || !path.IsValid())
	return 1;
    // The diagonal clip fits in the corner ball, even with the
    // control hull bound. Its retraced endpoints alone prove nothing.
    const double step = INTERSECTION_TOL / (32.0 * LOOP_LENGTH);
    const ON_Interval tip(0.0, step);
    const auto check = [&](const ON_Surface &s, bool unique) {
	ON_Brep brep;
	if (!brep.NewFace(s))
	    return false;
	const ON_BrepFace &face = brep.m_F[0];
	const auto clip = [&](const ON_Interval &interval, const ON_3dPoint &center) {
	    return boolean_corner_clip(face, path, interval, center, INTERSECTION_TOL);
	};
	const ON_3dPoint p = face.PointAt(0.0, 0.0);
	const auto corner = clip(tip, p);
	return corner.radius >= 0.0 && corner.radius <= INTERSECTION_TOL / 2.0 &&
	    (corner.vertex >= 0) == unique && clip(ON_Interval(path.m_t[0], path.m_t[2]), p).vertex < 0 &&
	    clip(ON_Interval(0.5, 0.5 + step), face.PointAt(0.5, 0.5)).vertex < 0;
    };
    if (!check(wall, true))
	return 1;
    // Two distinct vertices in the tolerance band require a split.
    for (int i : {0, 1})
	if (!wall.SetCV(i, 1, ON_3dPoint(i * LOOP_LENGTH, 0.75 * INTERSECTION_TOL, 0.0)))
	    return 1;
    if (!check(wall, false))
	return 1;

    ON_RevSurface rev;
    if (!make_quarter_cylinder(rev) || !check(rev, true) ||
	!rev.Transpose() || !check(rev, true))
	return 1;
    return 0;
}


static int
check_circle_parity()
{
    ON_Circle circle(ON_3dPoint::Origin, LOOP_LENGTH);
    ON_NurbsCurve curve;
    if (!circle.GetNurbForm(curve))
	return 1;
    ON_SimpleArray<ON_Curve *> loop;
    loop.Append(&curve);
    const double margin = INTERSECTION_TOL;
    // The horizontal ray passes through a quadrant junction, touches
    // an extremum, or crosses the hull of a curved span. A query
    // within the boundary band must defer to the surface test.
    for (int orientation = 0; orientation < 2; ++orientation) {
	if (orientation && !curve.Reverse())
	    return 1;
	bool inside = false;
	const auto classify = [&](double x, double y) {
	    return BooleanLoopParity::classify(loop, ON_2dPoint(x, y), margin, inside);
	};
	if (!classify(0, 0) || !inside ||
	    !classify(-LOOP_LENGTH, LOOP_LENGTH) || inside ||
	    !classify(SECOND_SUBDIVISION, SECOND_SUBDIVISION) || inside ||
	    !classify(FIRST_SUBDIVISION, SECOND_SUBDIVISION) || !inside ||
	    classify(LOOP_LENGTH - 0.5 * margin, 0))
	{
	    bu_log("Incorrect circle parity or unresolved boundary accepted\n");
	    return 1;
	}
    }
    return 0;
}


// The nominal offset crosses both rims. A smaller pair of probes
// fits inside the clearance to the second rim in either traversal.
static int
check_narrow_rim_sides()
{
    const double width = 0.5 * INTERSECTION_TOL;
    ON_NurbsCurve rim, outer, crossing;
    if (!ON_Circle(ON_3dPoint::Origin, LOOP_LENGTH).GetNurbForm(rim) ||
	!ON_Circle(ON_3dPoint::Origin, LOOP_LENGTH + width).GetNurbForm(outer) ||
	!ON_Circle(ON_3dPoint(0.0, 2.0 * width, 0.0), LOOP_LENGTH + width).GetNurbForm(crossing))
	return 1;

    ON_SimpleArray<ON_Curve *> owner, other;
    owner.Append(&rim);
    other.Append(&outer);
    bool left = false, peer = false;
    const auto classify = [&](ON_Curve &neighbor, double floor) {
	other[0] = &neighbor;
	return BooleanLoopParity::classify_sides(owner, other, rim,
	    INTERSECTION_TOL, floor, left, peer);
    };
    if (!classify(outer, ON_ZERO_TOLERANCE) || !left || !peer ||
	!rim.Reverse() || !classify(outer, ON_ZERO_TOLERANCE) || left || !peer ||
	classify(outer, width) || classify(rim, ON_ZERO_TOLERANCE) ||
	classify(crossing, ON_ZERO_TOLERANCE)) {
	bu_log("Incorrect material side or unresolved rim separation accepted\n");
	return 1;
    }
    return 0;
}


// A proximity query admits the midpoint of this wholly exterior arc.
// Section clipping must use its complete side certificate instead.
static int
check_near_ellipse_interval()
{
    const double major_radius = 4.0 * LOOP_LENGTH;
    const double minor_radius = 1.5 * LOOP_LENGTH;
    const double radius_growth = 0.125 * INTERSECTION_TOL;
    const double center_shift = 1.25 * INTERSECTION_TOL;
    // This short arc ends before the first transverse intersection.
    const double exterior_fraction = 0.003;
    ON_NurbsCurve rim, cut;
    const ON_Plane shifted(ON_3dPoint(0.0, center_shift, 0.0), ON_zaxis);
    if (!ON_Ellipse(ON_xy_plane, major_radius, minor_radius).GetNurbForm(rim) ||
	!ON_Ellipse(shifted, major_radius + radius_growth, minor_radius + radius_growth).GetNurbForm(cut) ||
	!rim.ChangeDimension(2) || !cut.ChangeDimension(2) || !cut.Reverse() ||
	!cut.SetDomain(0.0, 1.0) || !cut.Trim(ON_Interval(0.0, exterior_fraction)))
	return 1;

    BooleanEllipseBoundary boundary;
    if (!boundary.Prepare(rim, INTERSECTION_TOL))
	return 1;
    ON_ClassArray<ON_PX_EVENT> contacts;
    if (!ON_Intersect(cut.PointAt(cut.Domain().Mid()), rim, contacts, INTERSECTION_TOL) ||
	contacts.Count() == 0)
    {
	bu_log("Missing exterior midpoint proximity counterexample\n");
	return 1;
    }
    for (int direction = 0; direction < 2; ++direction) {
	bool inside = false;
	if (!boundary.Classify(cut, inside) || inside || !cut.Reverse()) {
	    bu_log("Exterior interval admitted beside an elliptic boundary\n");
	    return 1;
	}
    }
    return 0;
}


// An edge can enter a narrow cap after the last of the three local
// probes. The complete conic bound must reject that classification.
static int
check_ellipse_curve_locations()
{
    const double major_radius = 4.0 * LOOP_LENGTH;
    const double minor_radius = 1.5 * LOOP_LENGTH;
    const double interior_half_width = 0.1;
    const double rational_speed_ratio = 128.0;
    const double ordinate = minor_radius - 0.5 * INTERSECTION_TOL;
    ON_NurbsCurve base;
    if (!ON_Ellipse(ON_xy_plane, major_radius, minor_radius).GetNurbForm(base))
	return 1;

    const ON_3dPoint corners[] = {
	ON_3dPoint(-major_radius - 1.0, ordinate, 0.0),
	ON_3dPoint(1.0, ordinate, 0.0),
	ON_3dPoint(1.0, minor_radius + 1.0, 0.0),
	ON_3dPoint(-major_radius - 1.0, minor_radius + 1.0, 0.0)
    };
    ON_LineCurve sides[4];
    ON_SimpleArray<ON_Curve *> owner, other;
    for (int i = 0; i < 4; ++i) {
	sides[i] = ON_LineCurve(corners[i], corners[(i + 1) % 4]);
	owner.Append(&sides[i]);
    }
    other.Append(&base);
    bool left = false, peer = false;
    const double floor = boolean_coordinate_roundoff_tolerance(base.BoundingBox());
    if (!BooleanLoopParity::classify_sides(owner, other, sides[0],
	    INTERSECTION_TOL, floor, left, peer) || !left || peer)
    {
	bu_log("Missing narrow-cap probe counterexample\n");
	return 1;
    }

    // Exercise chart translation and rotation independently of the
    // much smaller clearance which the implicit equation resolves.
    constexpr double translated_coordinate = 100000.0;
    for (double offset : {0.0, translated_coordinate}) {
	for (double angle : {0.0, ON_PI / 7.0}) {
	    const ON_3dVector translation(offset, -2.0 * offset, 0.0);
	    const auto place = [&](ON_Curve &curve) {
		return curve.Rotate(angle, ON_zaxis, ON_3dPoint::Origin) &&
		    curve.Translate(translation) && curve.ChangeDimension(2);
	    };
	    ON_NurbsCurve boundary(base);
	    if (!place(boundary))
		return 1;
	    BooleanEllipseBoundary ellipse;
	    const double roundoff = boolean_coordinate_roundoff_tolerance(boundary.BoundingBox());
	    if (!ellipse.Prepare(boundary, INTERSECTION_TOL)) {
		bu_log("Cannot certify a translated or rotated ellipse\n");
		return 1;
	    }
	    ON_LineCurve crossing(sides[0]);
	    ON_LineCurve interior(ON_3dPoint(-interior_half_width, ordinate, 0.0),
		ON_3dPoint(interior_half_width, ordinate, 0.0));
	    ON_LineCurve exterior(ON_3dPoint(-major_radius, minor_radius + INTERSECTION_TOL, 0.0),
		ON_3dPoint(major_radius, minor_radius + INTERSECTION_TOL, 0.0));
	    bool inside = false;
	    if (!place(crossing) || !place(interior) || !place(exterior) ||
		ellipse.Classify(crossing, inside) ||
		!ellipse.Classify(interior, inside) || !inside ||
		!ellipse.Classify(exterior, inside) || inside ||
		ellipse.Classify(boundary, inside))
	    {
		bu_log("Incorrect whole-curve ellipse classification\n");
		return 1;
	    }
	    // Degree elevation changes the spline basis without changing
	    // the cap crossing or the separated curve's geometric locus.
	    for (int degree : {3, BooleanQuadraticRadiusBounds::MAXIMUM_DEGREE}) {
		ON_NurbsCurve elevated_cut, elevated_rim;
		if (!crossing.GetNurbForm(elevated_cut) || !exterior.GetNurbForm(elevated_rim) ||
		    !elevated_cut.IncreaseDegree(degree) || !elevated_rim.IncreaseDegree(degree) ||
		    ellipse.Classify(elevated_cut, inside) ||
		    !ellipse.Classify(elevated_rim, inside) || inside)
		{
		    bu_log("Degree elevation changed a whole-curve ellipse side\n");
		    return 1;
		}
	    }
	    ON_NurbsCurve outer;
	    const double radial_scale = 1.0 + INTERSECTION_TOL / minor_radius;
	    if (!ON_Ellipse(ON_xy_plane, major_radius * radial_scale,
		    minor_radius * radial_scale).GetNurbForm(outer) || !place(outer) ||
		!outer.Reparameterize(rational_speed_ratio) || !ellipse.Classify(outer, inside) || inside)
	    {
		bu_log("Rational speed change lost certified ellipse separation\n");
		return 1;
	    }
	    if (!outer.IncreaseDegree(BooleanQuadraticRadiusBounds::MAXIMUM_DEGREE) ||
		!ellipse.Classify(outer, inside) || inside)
	    {
		bu_log("Degree elevation lost a reparameterized ellipse separation\n");
		return 1;
	    }
	    ON_NurbsCurve deformed(boundary);
	    ON_3dPoint control;
	    if (!deformed.GetCV(1, control))
		return 1;
	    control.x += 0.25 * INTERSECTION_TOL;
	    if (!deformed.SetCV(1, control) || ellipse.Prepare(deformed, roundoff) ||
		ellipse.Classify(interior, inside))
	    {
		bu_log("Unverified conic proposal retained a usable classifier\n");
		return 1;
	    }
	}
    }

    // A stretched chart gives a small UV error a large model-space
    // extent. Insufficient precision must leave a crossing unresolved.
    constexpr double chart_scale = 1.0e-8;
    ON_NurbsCurve small;
    ON_LineCurve crossing(sides[0]);
    if (!ON_Ellipse(ON_xy_plane, major_radius * chart_scale,
	    minor_radius * chart_scale).GetNurbForm(small) ||
	!small.ChangeDimension(2) || !crossing.Scale(chart_scale) ||
	!crossing.ChangeDimension(2))
	return 1;
    BooleanEllipseBoundary stretched;
    bool inside = false;
    if (stretched.Prepare(small, INTERSECTION_TOL * chart_scale) &&
	stretched.Classify(crossing, inside))
    {
	bu_log("UV uncertainty certified a resolvable model-space crossing\n");
	return 1;
    }

    // A small normalized-radius allowance on an eccentric ellipse
    // can hide a much larger crossing along the major axis.
    constexpr double eccentric_major_radius = 100000.0;
    constexpr double eccentric_minor_radius = 1.0;
    constexpr double eccentric_precision = 1.0e-7;
    ON_NurbsCurve eccentric;
    ON_LineCurve major_crossing(ON_3dPoint::Origin,
	ON_3dPoint(eccentric_major_radius + INTERSECTION_TOL, 0.0, 0.0));
    if (!ON_Ellipse(ON_xy_plane, eccentric_major_radius,
	eccentric_minor_radius).GetNurbForm(eccentric) ||
	!eccentric.ChangeDimension(2) || !major_crossing.ChangeDimension(2))
	return 1;
    BooleanEllipseBoundary long_axis;
    if (long_axis.Prepare(eccentric, eccentric_precision) &&
	long_axis.Classify(major_crossing, inside))
    {
	bu_log("Implicit-radius uncertainty hid a major-axis crossing\n");
	return 1;
    }
    return 0;
}


// The square in the corner misses a circular cap. The larger square
// also has its center outside, but its inner corner cuts into the disk.
static int
check_trim_rectangles()
{
    const ON_Cylinder cylinder(ON_Circle(ON_3dPoint::Origin, LOOP_LENGTH), LOOP_LENGTH);
    ON_Brep solid;
    if (!ON_BrepCylinder(cylinder, true, true, &solid))
	return 1;
    for (int i = 0; i < solid.m_F.Count(); ++i) {
	const ON_BrepFace &face = solid.m_F[i];
	if (!face.IsPlanar())
	    continue;
	BooleanLoopParity::OuterLoop loop;
	size_t remaining = BOOLEAN_LOOP_MAXIMUM_SUBDIVISIONS;
	const ON_Interval corner(SECOND_SUBDIVISION, LOOP_LENGTH);
	const ON_Interval crossing(0.5 * LOOP_LENGTH, LOOP_LENGTH);
	const ON_Interval middle(-FIRST_SUBDIVISION, FIRST_SUBDIVISION);
	if (!loop.prepare(face) || !loop.outside(corner, corner, remaining) ||
	    loop.outside(crossing, crossing, remaining) ||
	    loop.outside(middle, middle, remaining)) {
	    bu_log("Incorrect exclusion of a tile on a circular cap\n");
	    return 1;
	}
	remaining = 0;
	if (loop.outside(corner, corner, remaining)) {
	    bu_log("Excluded a tile without checking the trims\n");
	    return 1;
	}
	return 0;
    }
    return 1;
}


static int
check_single_circle_is_retained()
{
    ON_Circle circle(ON_3dPoint::Origin, LOOP_LENGTH);
    ON_NurbsCurve *curve = new ON_NurbsCurve();
    if (curve == NULL || circle.GetNurbForm(*curve) == 0) {
	delete curve;
	return 1;
    }

    ON_SimpleArray<ON_Curve *> loop;
    loop.Append(curve);
    return check_loop("single circle", loop, false);
}


static int
check_single_collinear_retrace()
{
    ON_3dPointArray points;
    points.Append(ON_3dPoint::Origin);
    points.Append(ON_3dPoint(LOOP_LENGTH, 0.0, 0.0));
    points.Append(ON_3dPoint(SECOND_SUBDIVISION, 0.0, 0.0));
    points.Append(ON_3dPoint(FIRST_SUBDIVISION, 0.0, 0.0));
    points.Append(ON_3dPoint::Origin);

    ON_SimpleArray<ON_Curve *> loop;
    loop.Append(new ON_PolylineCurve(points));
    return check_loop("single collinear retrace", loop, true);
}


static int
check_thin_rectangle_is_retained()
{
    const double width = 1.0e-8;
    ON_SimpleArray<ON_Curve *> loop;
    if (!append_line(loop, ON_3dPoint::Origin,
	    ON_3dPoint(LOOP_LENGTH, 0.0, 0.0), 0.0, 1.0) ||
	!append_line(loop, ON_3dPoint(LOOP_LENGTH, 0.0, 0.0),
	    ON_3dPoint(LOOP_LENGTH, width, 0.0), 1.0, 2.0) ||
	!append_line(loop, ON_3dPoint(LOOP_LENGTH, width, 0.0),
	    ON_3dPoint(0.0, width, 0.0), 2.0, 3.0) ||
	!append_line(loop, ON_3dPoint(0.0, width, 0.0),
	    ON_3dPoint::Origin, 3.0, 4.0))
    {
	free_loop(loop);
	return 1;
    }

    return check_loop("thin rectangle", loop, false);
}


static int
check_repeated_crossing_is_retained()
{
    const ON_3dPoint origin = ON_3dPoint::Origin;
    ON_SimpleArray<ON_Curve *> loop;
    if (!append_line(loop, origin, ON_3dPoint(3.0, 0.0, 0.0),
	    0.0, 1.0 / 3.0) ||
	!append_line(loop, ON_3dPoint(3.0, 0.0, 0.0),
	    ON_3dPoint(1.0, 2.0, 0.0), 1.0 / 3.0, 2.0 / 3.0) ||
	!append_line(loop, ON_3dPoint(1.0, 2.0, 0.0), origin,
	    2.0 / 3.0, 1.0) ||
	!append_line(loop, origin, ON_3dPoint(-3.0, 0.0, 0.0),
	    1.0, 5.0 / 3.0) ||
	!append_line(loop, ON_3dPoint(-3.0, 0.0, 0.0),
	    ON_3dPoint(-1.0, -2.0, 0.0), 5.0 / 3.0, 7.0 / 3.0) ||
	!append_line(loop, ON_3dPoint(-1.0, -2.0, 0.0), origin,
	    7.0 / 3.0, 3.0) ||
	!append_line(loop, origin, ON_3dPoint(0.0, 3.0, 0.0),
	    3.0, 10.0 / 3.0) ||
	!append_line(loop, ON_3dPoint(0.0, 3.0, 0.0),
	    ON_3dPoint(2.0, 1.0, 0.0), 10.0 / 3.0, 11.0 / 3.0) ||
	!append_line(loop, ON_3dPoint(2.0, 1.0, 0.0), origin,
	    11.0 / 3.0, 4.0))
    {
	free_loop(loop);
	return 1;
    }

    if (!sampled_loop_is_degenerate(loop)) {
	bu_log("repeated crossing did not distinguish sampled failure\n");
	free_loop(loop);
	return 1;
    }
    return check_loop("repeated crossing", loop, false);
}


static int
check_crescent_direction()
{
    // The upper parabola runs right to left.  Its control point is
    // slightly higher, so the signed area between the arcs is positive
    // regardless of how many knots are inserted on the return path.
    const double height_difference = 1.0 / 2048.0;
    const int inner_spans = 64;
    ON_NurbsCurve upper(2, false, 3, 3);
    if (!upper.SetCV(0, ON_3dPoint(1.0, 0.0, 0.0)) ||
	!upper.SetCV(1, ON_3dPoint(0.5, 1.0, 0.0)) ||
	!upper.SetCV(2, ON_3dPoint::Origin) ||
	!upper.MakeClampedUniformKnotVector())
	return 1;
    ON_NurbsCurve lower(upper);
    if (!lower.SetCV(1, ON_3dPoint(0.5, 1.0 - height_difference, 0.0)) ||
	!lower.Reverse())
	return 1;

    ON_SimpleArray<ON_Curve *> loop;
    loop.Append(&upper);
    loop.Append(&lower);
    if (boolean_loop_direction(loop) != 1)
	return 1;
    for (int i = 1; i < inner_spans; ++i) {
	const double t = lower.Domain().ParameterAt(double(i) / inner_spans);
	if (!lower.InsertKnot(t, 1))
	    return 1;
    }
    if (boolean_loop_direction(loop) != 1 || !upper.Reverse() ||
	!lower.Reverse() || boolean_loop_direction(loop) != -1)
    {
	bu_log("Uneven knot spacing reversed a thin Boolean loop\n");
	return 1;
    }
    // The same parabola can traverse half its length in the first
    // 1/129 of its parameter domain, before the first quadrature node.
    const double speed_ratio = 128.0;
    if (!upper.MakeRational() || !upper.Reparameterize(speed_ratio) ||
	boolean_loop_direction(loop) != -1 || !upper.Reverse() ||
	!lower.Reverse() || boolean_loop_direction(loop) != 1)
    {
	bu_log("Rational reparameterization reversed a thin Boolean loop\n");
	return 1;
    }
    return 0;
}


static int
check_endpoint_motion_preserves_direction()
{
    // Moving one end through four strip widths reverses the area,
    // while remaining within half of the ordinary fitting tolerance.
    const double width = INTERSECTION_TOL / 8.0;
    ON_PlaneSurface plane(ON_Plane::World_xy);
    if (!plane.SetExtents(0, ON_Interval(0.0, LOOP_LENGTH), true) ||
	!plane.SetExtents(1, ON_Interval(0.0, width), true))
	return 1;
    ON_Brep sheet;
    if (!sheet.NewFace(plane) || !sheet.IsValid())
	return 1;

    ON_BrepLoop &loop = sheet.m_L[0];
    for (bool reverse : {false, true}) {
	if (reverse)
	    sheet.FlipLoop(loop);
	const int direction = boolean_loop_direction(loop);
	const ON_BrepTrim *side = nullptr;
	for (int i = 0; i < loop.TrimCount(); ++i) {
	    const ON_BrepTrim *trim = loop.Trim(i);
	    if (trim->PointAtStart().DistanceTo(trim->PointAtEnd()) > LOOP_LENGTH / 2.0) {
		side = trim;
		break;
	    }
	}
	if (!side || !direction)
	    return 1;
	ON_3dVector along = side->PointAtEnd() - side->PointAtStart();
	if (!along.Unitize())
	    return 1;
	const ON_3dVector inward = direction * ON_3dVector(-along.y, along.x, 0.0);
	const auto original = sheet.DataCRC(0);
	for (bool end : {false, true}) {
	    for (double scale : {0.5, 4.0}) {
		std::unique_ptr<ON_Curve> candidate(side->ProxyCurve()->DuplicateCurve());
		const ON_3dPoint endpoint = (end ? side->PointAtEnd() : side->PointAtStart()) +
		    scale * width * inward;
		const bool start = end == side->ProxyCurveIsReversed();
		if (!candidate || !(start ? candidate->SetStartPoint(endpoint) :
			candidate->SetEndPoint(endpoint)) ||
		    boolean_trim_preserves_loop_direction(*side, *candidate) != (scale < 1.0) ||
		    sheet.DataCRC(0) != original)
		{
		    bu_log("A tolerance-bounded endpoint move reversed a thin loop\n");
		    return 1;
		}
		ON_Brep trial(sheet);
		ON_Curve *changed = trial.m_C2[side->m_c2i];
		if (!(start ? changed->SetStartPoint(endpoint) : changed->SetEndPoint(endpoint)) ||
		    boolean_partition_preserves_loop_directions(sheet, trial) != (scale < 1.0))
		    return 1;
	    }
	}
    }
    return 0;
}


static int
check_boundary_cell_containment()
{
    // Resolve a strip narrower than the ordinary intersection band.
    const double length = LOOP_LENGTH;
    const double width = INTERSECTION_TOL / 4.0;
    const double precision = width / 10.0;
    ON_NurbsCurve bottom(2, false, 3, 3);
    if (!bottom.MakeClampedUniformKnotVector() ||
	!bottom.SetCV(0, ON_3dPoint(0, 0, 0)) ||
	!bottom.SetCV(1, ON_3dPoint(length / 2.0, -length / 2.0, 0)) ||
	!bottom.SetCV(2, ON_3dPoint(length, 0, 0)))
	return 1;
    ON_LineCurve right(ON_2dPoint(length, 0), ON_2dPoint(length, length));
    ON_LineCurve top(ON_2dPoint(length, length), ON_2dPoint(0, length));
    ON_LineCurve left(ON_2dPoint(0, length), ON_2dPoint(0, 0));
    ON_SimpleArray<ON_Curve *> peer;
    for (ON_Curve *curve : std::initializer_list<ON_Curve *>{&bottom, &right, &top, &left})
	peer.Append(curve);

    ON_LineCurve entry(ON_2dPoint(length / 5.0, length),
	ON_2dPoint(length / 5.0, length - width));
    ON_NurbsCurve strip(2, true, 3, 3);
    const double middle_weight = 0.5;
    if (!strip.MakeClampedUniformKnotVector() ||
	!strip.SetCV(0, ON_3dPoint(length / 5.0, length - width, 0)) ||
	!strip.SetCV(1, ON_4dPoint(middle_weight * length / 2.0,
	    middle_weight * (length - 2.0 * width), 0, middle_weight)) ||
	!strip.SetCV(2, ON_3dPoint(4.0 * length / 5.0, length - width / 4.0, 0)))
	return 1;
    ON_LineCurve exit(ON_2dPoint(4.0 * length / 5.0, length - width / 4.0),
	ON_2dPoint(4.0 * length / 5.0, length));
    ON_LineCurve rim(ON_2dPoint(4.0 * length / 5.0, length),
	ON_2dPoint(length / 5.0, length));
    ON_SimpleArray<ON_Curve *> candidate;
    for (ON_Curve *curve : std::initializer_list<ON_Curve *>{&entry, &strip, &exit, &rim})
	candidate.Append(curve);
    const ON_LineCurve original_entry(entry), original_exit(exit), original_rim(rim);
    const ON_NurbsCurve original_strip(strip);
    const auto restore = [&]() {
	entry = original_entry;
	strip = original_strip;
	exit = original_exit;
	rim = original_rim;
    };
    int failures = 0;
    const auto check = [&](const char *label, bool expected_cell, bool expected_inside,
	const ON_Surface *surface = nullptr) {
	ON_2dPoint witness;
	const bool cell = boolean_loop_boundary_cell_witness(candidate, peer,
	    precision, surface, witness);
	bool inside = false;
	const bool classified = cell && BooleanLoopParity::classify(peer, witness, precision, inside);
	if (cell != expected_cell || (cell && (!classified || inside != expected_inside))) {
	    bu_log("%s: boundary cell %d, classified %d, inside %d\n", label, cell, classified, inside);
	    ++failures;
	}
    };
    check("curved contained strip", true, true);

    ON_Xform reflect(1.0);
    reflect[1][1] = -1.0;
    reflect[1][3] = 2.0 * length;
    for (int i = 0; i < candidate.Count(); ++i)
	candidate[i]->Transform(reflect);
    check("exterior strip sharing the rim", true, false);
    restore();

    for (int i = 0; i < candidate.Count(); ++i)
	candidate[i]->Translate(ON_3dVector(0, width / 2.0, 0));
    check("strip crossing the rim", false, false);
    restore();

    ON_LineCurve neighboring(ON_2dPoint(0, length - width / 2.0),
	ON_2dPoint(length, length - width / 2.0));
    ON_LineCurve short_right(neighboring.PointAtEnd(), top.PointAtStart());
    ON_LineCurve short_left(top.PointAtEnd(), neighboring.PointAtStart());
    peer[0] = &neighboring;
    peer[1] = &short_right;
    peer[3] = &short_left;
    check("second neighboring boundary", false, false);
    peer[0] = &bottom;
    peer[1] = &right;
    peer[3] = &left;
    ON_LineCurve gap(ON_2dPoint(length, length - 4.0 * width), ON_2dPoint(0, 0));
    peer[3] = &gap;
    check("unresolved peer closure", false, false);
    peer[3] = &left;
    candidate[1] = nullptr;
    check("missing candidate curve", false, false);
    candidate[1] = &strip;
    strip.SetWeight(1, -middle_weight);
    check("negative rational weight", false, false);
    strip = original_strip;

    ON_NurbsCurve rational_rim(2, true, 2, 2);
    const double start_weight = 1.25, end_weight = 0.75;
    if (!rational_rim.MakeClampedUniformKnotVector() ||
	!rational_rim.SetCV(0, ON_4dPoint(start_weight * length,
	    start_weight * length, 0, start_weight)) ||
	!rational_rim.SetCV(1, ON_4dPoint(0, end_weight * length, 0, end_weight)))
	return failures + 1;
    peer[2] = &rational_rim;
    check("rational straight boundary", true, true);
    peer[2] = &top;

    for (auto *outline : {&candidate, &peer}) {
	for (int i = 0; i < outline->Count(); ++i)
	    (*outline)[i]->Reverse();
	outline->Reverse();
    }
    check("reversed outlines", true, true);
    ON_Xform scale(1.0);
    scale[0][0] = 1.0 / length;
    for (auto *outline : {&candidate, &peer})
	for (int i = 0; i < outline->Count(); ++i)
	    (*outline)[i]->Transform(scale);
    ON_NurbsSurface wall;
    if (!ON_Cylinder(ON_Circle(ON_Plane::World_xy, 1.0), length).GetNurbForm(wall) ||
	!wall.SetDomain(0, 0.0, 1.0))
	return failures + 1;
    check("periodic native cell", true, true, &wall);
    for (int i = 0; i < candidate.Count(); ++i)
	candidate[i]->Translate(ON_3dVector(-0.2, 0, 0));
    check("periodic seam crossing", false, false, &wall);

    // The homogeneous control (1,2,3) lies exactly on x+y=1.
    // Dividing first rounds it onto the opposite side of the strip.
    ON_LineCurve diagonal(ON_2dPoint(0, 1), ON_2dPoint(1, 0));
    ON_LineCurve vertical(ON_2dPoint(1, 0), ON_2dPoint(1, 1));
    ON_LineCurve horizontal(ON_2dPoint(1, 1), ON_2dPoint(0, 1));
    peer.Empty();
    for (ON_Curve *curve : {&diagonal, &vertical, &horizontal})
	peer.Append(curve);
    ON_LineCurve diagonal_entry(ON_2dPoint(0.25, 0.75),
	ON_2dPoint(0.25 + width, 0.75 + width));
    ON_LineCurve diagonal_inside(diagonal_entry.PointAtEnd(),
	ON_3dPoint(0.75 + width, 0.25 + width, 0));
    ON_LineCurve diagonal_exit(diagonal_inside.PointAtEnd(), ON_3dPoint(0.75, 0.25, 0));
    ON_NurbsCurve diagonal_rim(2, true, 3, 3);
    if (!diagonal_rim.MakeClampedUniformKnotVector() ||
	!diagonal_rim.SetCV(0, ON_3dPoint(0.75, 0.25, 0)) ||
	!diagonal_rim.SetCV(1, ON_4dPoint(1, 2, 0, 3)) ||
	!diagonal_rim.SetCV(2, ON_3dPoint(0.25, 0.75, 0)))
	return failures + 1;
    candidate.Empty();
    for (ON_Curve *curve : std::initializer_list<ON_Curve *>{&diagonal_entry,
	&diagonal_inside, &diagonal_exit, &diagonal_rim})
	candidate.Append(curve);
    check("homogeneous rim contact", true, true);
    return failures;
}


static int
check_loop_reversal_preserves_edges()
{
    const ON_3dPoint corners[] = {
	ON_3dPoint(0, 0, 0), ON_3dPoint(1, 0, 0),
	ON_3dPoint(1, 1, 0), ON_3dPoint(0, 1, 0),
	ON_3dPoint(0, 0, 1), ON_3dPoint(1, 0, 1),
	ON_3dPoint(1, 1, 1), ON_3dPoint(0, 1, 1)
    };
    std::unique_ptr<ON_Brep> box(ON_BrepBox(corners));
    if (!box || !box->IsValid() || !box->IsSolid())
	return 1;
    std::unique_ptr<ON_Brep> sheet(box->DuplicateFace(0, false));
    if (!sheet || !sheet->IsValid())
	return 1;

    // Exercise both an edge shared by adjacent faces and a naked edge
    // which would be orphaned if its only trim moved to a copy.
    for (ON_Brep *brep : {box.get(), sheet.get()}) {
	ON_BrepLoop &loop = brep->m_L[0];
	const int edge_count = brep->m_E.Count();
	brep->FlipLoop(loop);
	if (brep->LoopDirection(loop) >= 0)
	    return 1;
	standardize_loop_orientations(*brep);
	if (brep->LoopDirection(loop) <= 0 || brep->m_E.Count() != edge_count ||
	    !brep->IsValid() || (brep == box.get() && !brep->IsSolid()))
	{
	    bu_log("Boolean loop reversal changed edge topology\n");
	    return 1;
	}
    }
    return 0;
}


// The quadratic has a supporting tangent at its midpoint even though
// the control polygon crosses the plane. Moving the plane slightly
// inward creates two real crossings on the same span.
static int
check_curved_rim_halfspace()
{
    ON_PlaneSurface surface(ON_Plane::World_xy);
    const ON_Interval extent(-1.0, 1.0);
    AffinePlanarSurface map;
    ON_NurbsCurve arc(2, false, 3, 3);
    if (!surface.SetExtents(0, extent, true) || !surface.SetExtents(1, extent, true) ||
	!affine_planar_surface_mapping(&surface, map) ||
	!arc.MakeClampedUniformKnotVector(1.0) ||
	!arc.SetCV(0, ON_3dPoint(-1.0, 1.0, 0.0)) ||
	!arc.SetCV(1, ON_3dPoint(0.0, -1.0, 0.0)) ||
	!arc.SetCV(2, ON_3dPoint(1.0, 1.0, 0.0)))
	return 1;
    ON_LineCurve chord(arc.PointAtEnd(), arc.PointAtStart());
    ON_SimpleArray<ON_Curve *> rim;
    rim.Append(&arc);
    rim.Append(&chord);
    const double roundoff = boolean_coordinate_roundoff_tolerance(surface.BoundingBox());
    for (const auto &normal : {ON_3dVector::YAxis, -ON_3dVector::YAxis}) {
	ON_Plane tangent(ON_3dPoint::Origin, normal);
	ON_Plane crossing(ON_3dPoint(0.0, 0.5 * INTERSECTION_TOL, 0.0), normal);
	if (!boolean_curved_rim_in_halfspace(rim, map, tangent, roundoff) ||
	    boolean_curved_rim_in_halfspace(rim, map, crossing, roundoff)) {
	    bu_log("Incorrect half-space test at a curved trim tangency\n");
	    return 1;
	}
    }
    return 0;
}


static int
check_common_sections()
{
    const ON_Interval domain(0.0, 1.0);
    const double candidate = ON_ZERO_TOLERANCE;
    const double half = domain.Mid();
    const double next = half + candidate / 2.0;
    const ON_Interval left(0.0, half), right(next, 1.0), wall(half, next);
    using Spans = std::vector<ON_Interval>;
    // The same parameter separation is a point on the short line
    // and a feature twice the model tolerance on the long one.
    for (bool resolved : {false, true}) {
	const double length = resolved ? 4.0 * INTERSECTION_TOL / candidate : 1.0;
	ON_LineCurve line(ON_3dPoint::Origin, ON_3dPoint(length, 0.0, 0.0));
	if (!line.SetDomain(domain.Min(), domain.Max()))
	    return 1;
	const auto check = [&](const Spans &a, const Spans &b, const Spans &expected) {
	    return boolean_common_sections(line, a, b, candidate, INTERSECTION_TOL) == expected &&
		boolean_common_sections(line, b, a, candidate, INTERSECTION_TOL) == expected;
	};
	if (!check({right, left, left}, {domain}, resolved ? Spans{left, right} : Spans{domain}) ||
	    !check({ON_Interval(0.0, next)}, {ON_Interval(half, 1.0)}, resolved ? Spans{wall} : Spans{}) ||
	    !check({left}, {right}, {}) || !check({left}, {ON_Interval(half, 1.0)}, {}) ||
	    !check({right, wall, left}, {domain}, {domain})) {
	    bu_log("Incorrect shared section at model length %.17g\n", length);
	    return 1;
	}
    }
    return 0;
}


int
main(int, char *argv[])
{
    bu_setprogname(argv[0]);

    ON_SimpleArray<ON_Curve *> empty_loop;
    return check_loop("empty loop", empty_loop, true) +
	check_common_sections() +
	check_crescent_direction() + check_curved_rim_halfspace() +
	check_endpoint_motion_preserves_direction() +
	check_boundary_cell_containment() +
	check_loop_reversal_preserves_edges() +
	check_asymmetric_segmented_retrace() +
	check_oblique_loop_bounds() +
	check_segmented_corner_retrace() +
	check_curved_retrace() +
	check_rectangle_is_retained() +
	check_single_circle_is_retained() +
	check_circle_parity() +
	check_narrow_rim_sides() +
	check_near_ellipse_interval() +
	check_ellipse_curve_locations() +
	check_trim_rectangles() +
	check_seam_chord() + check_translated_segment() +
	check_collapsed_trace() + check_polyline_endpoint() +
	check_tangent_knot() + check_supporting_endpoint() + check_point_contact() + check_corner_clip() +
	check_inverted_tip() + check_polygon_coverage() + check_revolution_cycles() + check_revolution_coverage() +
	check_ruled_coverage() +
	check_shallow_crossing() + check_line_proximity() + check_short_curve_contact() + check_split_circle() +
	check_isolated_overlap_contact() +
	check_corner_crossings() + check_single_collinear_retrace() +
	check_thin_rectangle_is_retained() +
	check_repeated_crossing_is_retained();
}
