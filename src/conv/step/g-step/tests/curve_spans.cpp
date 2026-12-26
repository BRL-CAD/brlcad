/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#include "common.h"

#include <cmath>

#include "bu/app.h"
#include "bu/log.h"

#include "../curve_spans.h"


// The two sides of a rim can use complementary parts of their
// respective surface domains. The second trim traverses it backwards.
static bool
check_split_rim()
{
    ON_Brep brep;
    ON_NurbsCurve arc(3, false, 3, 3);
    if (!arc.SetCV(0, ON_3dPoint(1.0, 0.0, 0.0)) ||
	!arc.SetCV(1, ON_3dPoint(1.0, 1.0, 0.0)) ||
	!arc.SetCV(2, ON_3dPoint(0.0, 1.0, 0.0)) ||
	!arc.MakeClampedUniformKnotVector() || !arc.SetDomain(0.0, 0.25))
	return false;
    const int model = brep.AddEdgeCurve(arc.DuplicateCurve());
    if (model < 0)
	return false;
    ON_BrepEdge &edge = brep.NewEdge(model);
    const ON_2dPoint start(0.0, 0.0), end(0.25, 0.0);
    for (bool reversed : {false, true}) {
	ON_LineCurve line(reversed ? end : start, reversed ? start : end);
	if (!line.SetDomain(reversed ? 0.75 : 0.0, reversed ? 1.0 : 0.25))
	    return false;
	const int index = brep.AddTrimCurve(line.DuplicateCurve());
	if (index < 0)
	    return false;
	const auto &trim = brep.NewTrim(edge, reversed, index);
	ON_NurbsCurve result;
	if (!brlcad::step::oriented_pcurve(trim, false, result) ||
	    result.Domain() != arc.Domain() || trim.Domain() != line.Domain() ||
	    result.PointAtStart().DistanceTo(ON_3dPoint(start)) > ON_ZERO_TOLERANCE ||
	    result.PointAtEnd().DistanceTo(ON_3dPoint(end)) > ON_ZERO_TOLERANCE)
	    return false;
    }
    return true;
}


// The same distance along the tangent and normal has different
// consequences. Preserve a gap or a crossing below vertex tolerance.
static bool
check_tangent_contact()
{
    const ON_Circle circle(ON_xy_plane, 1.0);
    const auto seam = circle.PointAt(0.0);
    const double offset = 0.25 * BREP_SAME_POINT_TOLERANCE;
    for (double gap : {-offset, 0.0, offset}) {
	const ON_3dPoint center = seam + gap * ON_3dVector::XAxis;
	const ON_Line side(center - ON_3dVector::YAxis, center + ON_3dVector::YAxis);
	const ON_3dPoint split = center + offset * ON_3dVector::YAxis;
	if (brlcad::step::tangent_contact(circle, seam, side, split) != ZERO(gap))
	    return false;
    }
    return true;
}


// Longitude is linear on the original equator. A short arc fits one
// cubic span in the new coordinates. On a long arc the interpolation
// sites still agree, but the interior departs from the master.
static bool
check_polar_trim()
{
    const ON_Sphere sphere(ON_3dPoint::Origin, 10.0);
    ON_RevSurface source;
    ON_NurbsSurface target;
    if (!sphere.RevSurfaceForm(false, &source) || source.GetNurbForm(target) != 2)
	return false;
    const ON_ArcCurve master(sphere.LatitudeRadians(0.0), 0.0, ON_2PI);
    const double start = 0.25, short_end = 0.26, long_end = 1.25;
    for (double end : {short_end, long_end}) {
	ON_LineCurve line(ON_2dPoint(start, 0.0), ON_2dPoint(end, 0.0));
	ON_NurbsCurve trim, mapped;
	if (!line.SetDomain(start, end) || !line.GetNurbForm(trim))
	    return false;
	const bool ok = brlcad::step::remap_pcurve(source, target, master, trim, mapped);
	if (ok != EQUAL(end, short_end))
	    return false;
	if (ok) {
	    const double t = trim.Domain().ParameterAt(0.125);
	    const ON_3dPoint uv = mapped.PointAt(t);
	    if (mapped.Domain() != trim.Domain() ||
		target.PointAt(uv.x, uv.y).DistanceTo(master.PointAt(t)) > BREP_SAME_POINT_TOLERANCE)
		return false;
	}
    }
    return true;
}


// A quartic section of a tapered wall can cover most of its length
// within the first ten-thousandth of its domain. Check the spatial
// curve and a reversed parameter curve on that same scale.
static bool
check_curve(int dimension)
{
    const double weights[] = {1.0, 3200.0, 5200.0, 7000.0, 9000.0};
    const int order = sizeof(weights) / sizeof(weights[0]);
    ON_NurbsCurve source(dimension, true, order, order);
    for (int i = 0; i < order; ++i) {
	const double w = weights[i];
	if (!source.SetCV(i, ON_4dPoint(w * i, w * i * i, 0.0, w)))
	    return false;
    }
    if (!source.MakeClampedUniformKnotVector() ||
	!source.SetDomain(2.0, 5.0) || (dimension == 2 && !source.Reverse()) ||
	!source.IsValid())
	return false;

    ON_NurbsCurve copy;
    const auto &result = brlcad::step::export_curve_spans(source, copy);
    if (source.CVCount() != order || result.SpanCount() <= source.SpanCount() ||
	result.Domain() != source.Domain() || result.Degree() != source.Degree())
	return false;

    for (int i = 0; i <= result.CVCount() - order; i += result.Degree()) {
	ON_BezierCurve span;
	if (!result.ConvertSpanToBezier(i, span) || brlcad::step::wide_weight_range(span))
	    return false;
	const ON_Interval domain(result.Knot(i + order - 2), result.Knot(i + order - 1));
	for (int j = 0; j <= order; ++j) {
	    const double t = domain.ParameterAt(double(j) / order);
	    if (source.PointAt(t).DistanceTo(result.PointAt(t)) > ON_ZERO_TOLERANCE)
		return false;
	}
    }
    return true;
}


// A reversed quarter circle has modest weights but substantial turning.
// Elevating its degree exercises the same policy on a strip boundary.
static bool
check_arc_spans(int dimension, int degree)
{
    const double w = std::sqrt(0.5);
    ON_NurbsCurve arc(dimension, true, 3, 3);
    if (!arc.SetCV(0, ON_4dPoint(1.0, 0.0, 0.0, 1.0)) ||
	!arc.SetCV(1, ON_4dPoint(w, w, 0.0, w)) ||
	!arc.SetCV(2, ON_4dPoint(0.0, 1.0, 0.0, 1.0)) ||
	!arc.MakeClampedUniformKnotVector() || !arc.Reverse() ||
	(degree > arc.Degree() && !arc.IncreaseDegree(degree)))
	return false;

    ON_NurbsCurve copy;
    if (&brlcad::step::export_curve_spans(arc, copy) != &arc)
	return false;
    // Only a narrow gap should trigger subdivision of the model arc.
    const double gap = 0.01;
    if (dimension == 3 && brlcad::step::export_strip_spans(arc, copy, 2.0).SpanCount() != 1)
	return false;
    const auto &result = dimension == 2
	? brlcad::step::export_turning_spans(arc, copy)
	: brlcad::step::export_strip_spans(arc, copy, gap);
    if (arc.SpanCount() != 1 || result.SpanCount() <= 1 ||
	result.Domain() != arc.Domain() || result.Degree() != arc.Degree())
	return false;
    for (int i = 0; i < result.SpanCount(); ++i) {
	const int k = i * result.Degree() + result.Degree() - 1;
	const ON_Interval span(result.Knot(k), result.Knot(k + 1));
	if (!span.IsIncreasing())
	    return false;
	if (dimension == 2) {
	    if (result.TangentAt(span.Min()).IsParallelTo(result.TangentAt(span.Max()),
		    ON_DEFAULT_ANGLE_TOLERANCE_RADIANS / 2.0) != 1)
		return false;
	} else {
	    const ON_Line chord(result.PointAt(span.Min()), result.PointAt(span.Max()));
	    if (chord.DistanceTo(result.PointAt(span.Mid())) > gap / 2.0)
		return false;
	}
	for (double t : {span.Min(), span.Mid(), span.Max()}) {
	    if (arc.PointAt(t).DistanceTo(result.PointAt(t)) > ON_ZERO_TOLERANCE)
		return false;
	}
    }
    return true;
}


int
main(int, char **argv)
{
    bu_setprogname(argv[0]);
    if (!check_tangent_contact()) {
	bu_log("Incorrect STEP contact between a hole and a straight rim\n");
	return 1;
    }
    if (!check_polar_trim()) {
	bu_log("STEP equator trim failed its 3D accuracy check\n");
	return 1;
    }
    if (!check_split_rim()) {
	bu_log("Paired STEP trims lost their common spline interval\n");
	return 1;
    }
    for (int dimension : {2, 3}) {
	if (!check_arc_spans(dimension, 2) || !check_arc_spans(dimension, 4)) {
	    bu_log("Failed to preserve a %dD arc during STEP subdivision\n", dimension);
	    return 1;
	}
	if (!check_curve(dimension)) {
	    bu_log("Failed to preserve the %dD rational section during STEP subdivision\n", dimension);
	    return 1;
	}
    }
    return 0;
}
