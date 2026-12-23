/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef STEP_EXPORT_CURVE_SPANS_H
#define STEP_EXPORT_CURVE_SPANS_H

#include <algorithm>

#include "brep.h"

namespace brlcad {
namespace step {

// The positive Bernstein basis bounds the rational denominator by
// the extreme weights. Limit its variation to a factor of two per
// span so projection and quadrature see the low-weight end of an arc.
template <typename Curve>
inline bool
wide_weight_range(const Curve &curve)
{
    double low = curve.Weight(0), high = low;
    for (int i = 1; i < curve.CVCount(); ++i) {
	const double weight = curve.Weight(i);
	low = std::min(low, weight);
	high = std::max(high, weight);
    }
    return low > 0.0 && high > 2.0 * low;
}


// Keep the edge and its trims in their original parameterizations.
// Full multiplicity gives the reader independent Bezier spans without
// adding vertices to the B-Rep. A failed insertion or an interval at
// machine precision must leave the original curve available for export.
template <typename Split>
inline const ON_NurbsCurve &
refine_spans(const ON_NurbsCurve &source, ON_NurbsCurve &copy, Split split)
{
    copy = source;
    const int degree = copy.Degree();
    for (int i = 0; i <= copy.CVCount() - copy.Order();) {
	const int k = i + degree - 1;
	const ON_Interval span(copy.Knot(k), copy.Knot(k + 1));
	if (!span.IsIncreasing()) {
	    ++i;
	    continue;
	}
	ON_BezierCurve segment;
	if (!copy.ConvertSpanToBezier(i, segment))
	    return source;
	if (!split(segment)) {
	    ++i;
	    continue;
	}
	// Revisit the first half only if insertion shortened this span.
	const double mid = span.Mid();
	if (!span.Includes(mid, true) || !copy.InsertKnot(mid, degree) ||
	    !(copy.Knot(k + 1) < span.Max()))
	    return source;
    }
    return copy.IsValid() ? copy : source;
}


inline const ON_NurbsCurve &
export_curve_spans(const ON_NurbsCurve &source, ON_NurbsCurve &copy)
{
    if (!source.IsRational() || !wide_weight_range(source))
	return source;
    return refine_spans(source, copy, wide_weight_range<ON_BezierCurve>);
}


// At a cusp the reader can reverse a thin loop if it samples the two
// arcs with different chords. Give each side half the angular budget.
// For a positive-weight quadratic the control legs give the endpoint
// tangents and bound the turning within the span.
inline const ON_NurbsCurve &
export_cusp_spans(const ON_NurbsCurve &source, ON_NurbsCurve &copy)
{
    if (source.Dimension() != 2 || source.Degree() != 2 || !source.IsRational())
	return source;
    return refine_spans(source, copy, [](const ON_BezierCurve &arc) {
	ON_3dPoint a, b, c;
	if (arc.Weight(0) <= 0.0 || arc.Weight(1) <= 0.0 || arc.Weight(2) <= 0.0 ||
	    !arc.GetCV(0, a) || !arc.GetCV(1, b) || !arc.GetCV(2, c))
	    return false;
	const ON_3dVector first = b - a, last = c - b;
	return !first.IsTiny() && !last.IsTiny() &&
	    first.IsParallelTo(last, ON_DEFAULT_ANGLE_TOLERANCE_RADIANS / 2.0) != 1;
    });
}

} // namespace step
} // namespace brlcad

#endif
