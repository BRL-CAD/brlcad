/*                    B R E P _ A N A L Y T I C . C P P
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

#include "common.h"

#include <cmath>
#include <cstdio>

#include "bu/app.h"
#include "brep.h"
#include "brep/brnode.h"
#include "../primitives/brep/analytic.h"


// Check the candidate generator itself so a Newton fallback cannot mask
// a disabled shortcut. Compare in model space after recovering UV.
static bool
crossings(const ON_Surface &s, ON_3dPoint origin, ON_3dVector direction,
    const ON_3dPoint &first, const ON_3dPoint *second = nullptr)
{
    constexpr double tolerance = 1.0e-10;
    for (int reverse = 0; reverse < 2; ++reverse) {
	ON_Ray ray(origin, direction);
	ON_2dPoint uv[2];
	brep_analytic::Leaf leaf{ray, {s.Domain(0), s.Domain(1)}, uv, 2};
	if (!leaf.solve(s) || leaf.count != (second ? 2 : 1))
	    return false;
	const ON_3dPoint a = s.PointAt(uv[0].x, uv[0].y);
	if (second) {
	    const ON_3dPoint b = s.PointAt(uv[1].x, uv[1].y);
	    if (!((a.DistanceTo(first) < tolerance && b.DistanceTo(*second) < tolerance) ||
		    (a.DistanceTo(*second) < tolerance && b.DistanceTo(first) < tolerance)))
		return false;
	    // Insufficient capacity must send the whole leaf back to Newton.
	    brep_analytic::Leaf limited{ray, {s.Domain(0), s.Domain(1)}, uv, 1};
	    if (limited.solve(s))
		return false;
	} else if (!(a.DistanceTo(first) < tolerance)) {
	    return false;
	}
	origin = ray.PointAt(10.0);
	direction = -direction;
    }
    return true;
}


static bool
planes_and_saddle()
{
    ON_PlaneSurface plane(ON_xy_plane);
    if (!plane.SetExtents(0, ON_Interval(-1, 3), true) ||
	    !plane.SetExtents(1, ON_Interval(-2, 2), true) ||
	    !plane.SetDomain(0, 10, 30) || !plane.SetDomain(1, -10, 10) ||
	    !crossings(plane, ON_3dPoint(1, 0, -2), ON_3dVector(0, 0, 2), ON_3dPoint(1, 0, 0)))
	return false;

    ON_NurbsSurface patch(3, false, 2, 2, 2, 2);
    if (!patch.MakeClampedUniformKnotVector(0) || !patch.MakeClampedUniformKnotVector(1) ||
	    !patch.SetCV(0, 0, ON_3dPoint::Origin) ||
	    !patch.SetCV(1, 0, ON_3dPoint(1, 0, 0)) ||
	    !patch.SetCV(0, 1, ON_3dPoint(1, 1, 0)) ||
	    !patch.SetCV(1, 1, ON_3dPoint(2, 1, 0)) ||
	    !brlcad::surface_has_affine_chart(&patch) ||
	    !crossings(patch, ON_3dPoint(1, 0.25, -1), ON_3dVector::ZAxis, ON_3dPoint(1, 0.25, 0)))
	return false;
    // On z = xy and x+y = 1, z = 3/16 has two roots. At 1/4
    // they coalesce, so the isolated-root shortcut must decline.
    const ON_3dPoint first(0.25, 0.75, 0.1875), second(0.75, 0.25, 0.1875);
    ON_3dVector direction(1, -1, 0);
    ON_3dPoint origin(0, 1, 0.25);
    ON_Ray tangent(origin, direction);
    ON_2dPoint uv[2];
    brep_analytic::Leaf leaf{tangent, {patch.Domain(0), patch.Domain(1)}, uv, 2};
    return patch.SetCV(0, 1, ON_3dPoint(0, 1, 0)) &&
	patch.SetCV(1, 1, ON_3dPoint(1, 1, 1)) && !brlcad::surface_has_affine_chart(&patch) &&
	crossings(patch, ON_3dPoint(0, 1, first.z), direction, first, &second) && !leaf.solve(patch);
}


static bool
revolutions()
{
    // A cylinder, a tapered wall and a skew generator. At half
    // profile height both intersections lie on the x axis.
    for (const auto &end : {ON_3dPoint(1, 0, 1), ON_3dPoint(2, 0, 1), ON_3dPoint(1, 1, 1)}) {
	ON_RevSurface rev;
	rev.m_axis = ON_Line(ON_3dPoint::Origin, ON_3dPoint(0, 0, 1));
	rev.m_curve = new ON_LineCurve(ON_3dPoint(1, 0, -1), end);
	rev.m_angle = ON_Interval(0.25, ON_2PI + 0.25);
	rev.m_t = ON_Interval(-7, 10);
	if (!rev.m_curve->SetDomain(5, 11))
	    return false;
	const double radius = 0.5 * hypot(1.0 + end.x, end.y);
	const ON_3dPoint first(-radius, 0, 0), second(radius, 0, 0);
	for (bool transpose : {false, true}) {
	    rev.m_bTransposed = transpose;
	    if (!crossings(rev, ON_3dPoint(-4, 0, 0), ON_3dVector(2, 0, 0), first, &second))
		return false;
	}
    }
    return true;
}


static bool
extrusions()
{
    // Elevate y = x(1-x) to degree three and translate it along z.
    ON_NurbsSurface s(3, false, 4, 2, 4, 2);
    if (!s.MakeClampedUniformKnotVector(0) || !s.MakeClampedUniformKnotVector(1))
	return false;
    for (int i = 0; i < 4; ++i) {
	for (int j = 0; j < 2; ++j)
	    if (!s.SetCV(i, j, ON_3dPoint(i / 3.0, (i == 1 || i == 2) ? 1.0 / 3.0 : 0.0, j)))
		return false;
    }
    const ON_3dPoint first(0.25, 0.1875, 0.5), second(0.75, 0.1875, 0.5);
    ON_3dPoint origin(-1, first.y, first.z);
    ON_3dVector direction(2, 0, 0);
    if (!crossings(s, origin, direction, first, &second) || !s.Transpose() ||
	    !crossings(s, origin, direction, first, &second))
	return false;
    ON_Ray ray(origin, direction);
    ON_2dPoint uv[2];
    brep_analytic::Leaf leaf{ray, {s.Domain(0), s.Domain(1)}, uv, 2};
    // Splitting a spline span preserves the translated profile but a
    // leaf crossing the new knot must defer to the general solver.
    if (!s.InsertKnot(1, 0.5) || leaf.solve(s))
	return false;
    leaf.domain[1] = ON_Interval(0.125, 0.375);
    if (!leaf.solve(s) || leaf.count != 1 ||
	    s.PointAt(uv[0].x, uv[0].y).DistanceTo(first) > ON_ZERO_TOLERANCE)
	return false;
    // A bowed control row is no longer a translation.
    return s.SetCV(1, 1, ON_3dPoint(0.3, 0.3, 1)) && !leaf.solve(s);
}


static bool
quadratic_trims()
{
    ON_NurbsCurve arc(2, true, 3, 3);
    const double w = sqrt(0.5);
    if (!arc.MakeClampedUniformKnotVector(1.0) ||
	    !arc.SetCV(0, ON_4dPoint(1, 0, 0, 1)) ||
	    !arc.SetCV(1, ON_4dPoint(w, w, 0, w)) ||
	    !arc.SetCV(2, ON_4dPoint(0, 1, 0, 1)))
	return false;
    ON_CurveProxy proxy(&arc, ON_Interval(0.1, 0.9));
    if (!proxy.Reverse() || !proxy.SetDomain(4, 9))
	return false;
    const brlcad::BRNode leaf(&proxy, 0, -1, arc.BoundingBox(), proxy.Domain(), false);
    constexpr double tolerance = 1.0e-12;
    double u, v;
    return brlcad::quadratic_trim_coordinate(proxy, proxy.Domain(), Y, 0.6, tolerance, u) &&
	brlcad::quadratic_trim_coordinate(proxy, proxy.Domain(), X, 0.8, tolerance, v) &&
	fabs(u - 0.8) < tolerance && fabs(v - 0.6) < tolerance &&
	fabs(leaf.getCurveEstimateOfU(0.6, tolerance) - 0.8) < tolerance &&
	fabs(leaf.getCurveEstimateOfV(0.8, tolerance) - 0.6) < tolerance;
}


// A cubic bypasses the quadratic shortcut. Both coordinates are
// monotone, with a horizontal tangent at the start of the curve.
static bool
cubic_trims()
{
    ON_NurbsCurve curve(2, false, 4, 4);
    if (!curve.MakeClampedUniformKnotVector(1.0))
	return false;
    for (int i = 0; i < 4; ++i)
	if (!curve.SetCV(i, ON_3dPoint(i / 3.0, i == 3 ? 1.0 : 0.0, 0.0)))
	    return false;
    constexpr double tolerance = 1.0e-12;
    for (bool reverse : {false, true}) {
	ON_CurveProxy proxy(&curve);
	if ((reverse && !proxy.Reverse()) || !proxy.SetDomain(-3, 7))
	    return false;
	const brlcad::BRNode leaf(&proxy, 0, -1, curve.BoundingBox(), proxy.Domain(), false);
	for (double u : {0.125, 0.5, 0.875}) {
	    const double v = u * u * u;
	    const double x = leaf.getCurveEstimateOfU(v, tolerance);
	    const double y = leaf.getCurveEstimateOfV(u, tolerance);
	    if (!(fabs(x * x * x - v) <= tolerance && fabs(y - v) <= tolerance))
		return false;
	}
	if (!(leaf.curveDistance(ON_2dPoint(0, 0)) < tolerance &&
		leaf.curveDistance(ON_2dPoint(1, 1)) < tolerance))
	    return false;
    }
    return true;
}


static bool
span_fallback()
{
    // A sliver like the Havoc pylon attachment. At a shared knot the
    // right-hand span must be checked even if the hint is on the left.
    ON_NurbsSurface s(3, true, 3, 2, 5, 2);
    constexpr double knot = 0.75;
    constexpr double width = 1.5e-12;
    const double knots[] = {0.0, 0.0, knot, knot, knot + width, knot + width};
    for (int i = 0; i < s.KnotCount(0); ++i)
	if (!s.SetKnot(0, i, knots[i]))
	    return false;
    if (!s.MakeClampedUniformKnotVector(1))
	return false;
    for (int i = 0; i < s.CVCount(0); ++i)
	for (int j = 0; j < s.CVCount(1); ++j)
	    if (!s.SetCV(i, j, ON_3dPoint(i, j, i * j)))
		return false;

    const brep_analytic::SpanEvaluator evaluator(&s);
    ON_3dPoint p;
    ON_3dVector du, dv;
    int hint[2] = {};
    const ON_2dPoint left(knot * 0.5, 0.5);
    if (!evaluator.evaluate(left, true, p, du, dv, hint))
	return false;
    for (double u : {knot, knot + width * 0.5, knot + width}) {
	const ON_2dPoint uv(u, 0.5);
	if (!s.Ev1Der(uv.x, uv.y, p, du, dv) ||
		evaluator.evaluate(uv, true, p, du, dv, hint) ||
		evaluator.evaluate(uv, false, p, du, dv, hint))
	    return false;
    }
    // A nearly stationary profile can have an ordinary knot interval.
    for (int i = 0; i < 3; ++i)
	for (int j = 0; j < 2; ++j)
	    if (!s.SetCV(i, j, ON_3dPoint(1.0 + i * width, j, 0.0)))
		return false;
    return !evaluator.evaluate(left, true, p, du, dv, hint);
}


// Cross a repeated quadratic knot and a simple cubic knot, reusing the
// hint in both directions. Transposition also swaps the two CV strides.
static bool
span_evaluation()
{
    const struct {
	int u_order;
	int v_order;
	bool rational;
    } cases[] = {
	{3, 2, true}, {4, 2, false}, {4, 4, false}, {4, 4, true}, {4, 5, true}
    };
    for (const auto &test : cases) {
	const bool quadratic = test.u_order == 3;
	const bool rational = test.rational;
	ON_NurbsSurface s(3, rational, test.u_order, test.v_order, 5, test.v_order);
	if (!s.MakeClampedUniformKnotVector(0) || !s.MakeClampedUniformKnotVector(1))
	    return false;
	if (quadratic && (!s.SetKnot(0, 2, 1.5) || !s.SetKnot(0, 3, 1.5)))
	    return false;
	if (!s.SetDomain(0, -4, 8) || !s.SetDomain(1, 2, 6))
	    return false;
	for (int i = 0; i < s.CVCount(0); ++i) {
	    for (int j = 0; j < s.CVCount(1); ++j) {
		const double w = rational ? 1.0 + (i + j) / 4.0 : 1.0;
		if (!s.SetCV(i, j, ON_4dPoint(i * w, j * w, (i * i + j) * w, w)))
		    return false;
	    }
	}
	for (bool transpose : {false, true}) {
	    if (transpose && (!s.Reverse(1) || !s.Transpose()))
		return false;
	    const brep_analytic::SpanEvaluator evaluator(&s);
	    int hint[2] = {};
	    const double knot = 2.0;
	    for (double u : {-4.0, std::nextafter(knot, -INFINITY), knot,
		    std::nextafter(knot, INFINITY), 8.0, 5.3, -1.7}) {
		for (double v : {2.0, 3.25, 6.0}) {
		    const ON_2dPoint uv = transpose ? ON_2dPoint(-v, u) : ON_2dPoint(u, v);
		    ON_3dPoint p, expected;
		    ON_3dVector a, b, du, dv;
		    if (!s.Ev1Der(uv.x, uv.y, expected, du, dv))
			return false;
		    constexpr double tolerance = 1.0e-12;
		    for (bool derivatives : {false, true}) {
			if (!evaluator.evaluate(uv, derivatives, p, a, b, hint) ||
				!(p.DistanceTo(expected) < tolerance))
			    return false;
			if (derivatives && !((du - a).Length() < tolerance &&
				(dv - b).Length() < tolerance))
			    return false;
		    }
		}
	    }
	}
    }
    return true;
}


int
main(int, char **argv)
{
    bu_setprogname(argv[0]);
    const struct {
	const char *name;
	bool (*run)();
    } cases[] = {
	{"plane and bilinear", planes_and_saddle}, {"revolution", revolutions},
	{"extrusion", extrusions}, {"quadratic trim", quadratic_trims},
	{"cubic trim", cubic_trims}, {"span evaluation", span_evaluation},
	{"span fallback", span_fallback}
    };
    for (const auto &test : cases) {
	if (!test.run()) {
	    std::fprintf(stderr, "BREP analytic test failed on %s\n", test.name);
	    return 1;
	}
    }
    return 0;
}
