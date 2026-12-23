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
// Only the planar cusp policy should introduce knots.
static bool
check_cusp()
{
    const double w = std::sqrt(0.5);
    ON_NurbsCurve arc(2, true, 3, 3);
    if (!arc.SetCV(0, ON_4dPoint(1.0, 0.0, 0.0, 1.0)) ||
	!arc.SetCV(1, ON_4dPoint(w, w, 0.0, w)) ||
	!arc.SetCV(2, ON_4dPoint(0.0, 1.0, 0.0, 1.0)) ||
	!arc.MakeClampedUniformKnotVector() || !arc.Reverse())
	return false;

    ON_NurbsCurve copy;
    if (&brlcad::step::export_curve_spans(arc, copy) != &arc)
	return false;
    const auto &result = brlcad::step::export_cusp_spans(arc, copy);
    if (arc.SpanCount() != 1 || result.SpanCount() <= 1 ||
	result.Domain() != arc.Domain() || result.Degree() != arc.Degree())
	return false;
    for (int i = 0; i < result.SpanCount(); ++i) {
	const int k = i * result.Degree() + result.Degree() - 1;
	const ON_Interval span(result.Knot(k), result.Knot(k + 1));
	if (!span.IsIncreasing() ||
	    result.TangentAt(span.Min()).IsParallelTo(result.TangentAt(span.Max()),
		ON_DEFAULT_ANGLE_TOLERANCE_RADIANS / 2.0) != 1)
	    return false;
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
    if (!check_cusp()) {
	bu_log("Failed to preserve a planar cusp arc during STEP subdivision\n");
	return 1;
    }
    for (int dimension : {2, 3}) {
	if (!check_curve(dimension)) {
	    bu_log("Failed to preserve the %dD rational section during STEP subdivision\n", dimension);
	    return 1;
	}
    }
    return 0;
}
