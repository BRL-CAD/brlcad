/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_NURBS_OVERLAP_H
#define LIBBREP_NURBS_OVERLAP_H

#include <algorithm>
#include <cfloat>
#include <cmath>

#include "brep.h"


// Trimming preserves the knot coordinate. Reversal changes its sign.
// If two restrictions still have the same basis, their rational weights
// need only agree up to a common scale. Bound the remaining discrepancy
// across the whole interval, including between intersection samples.
inline bool
coincident_nurbs_interval(const ON_NurbsCurve &first, const ON_NurbsCurve &second,
    double tolerance)
{
    if (!first.IsValid() || !second.IsValid() || first.Order() != second.Order() ||
	first.KnotCount() != second.KnotCount())
	return false;
    for (int i = 0; i < first.KnotCount(); ++i) {
	if (!EQUAL(first.Knot(i), second.Knot(i)))
	    return false;
    }

    ON_BoundingBox bounds;
    double gap = 0.0, low = DBL_MAX, high = 0.0;
    for (int i = 0; i < first.CVCount(); ++i) {
	ON_3dPoint p, q;
	if (!(first.Weight(i) > 0.0) || !(second.Weight(i) > 0.0) ||
	    !first.GetCV(i, p) || !second.GetCV(i, q) || !p.IsValid() || !q.IsValid())
	    return false;
	const double ratio = second.Weight(i) / first.Weight(i);
	if (!(ratio > 0.0) || !std::isfinite(ratio))
	    return false;
	low = std::min(low, ratio);
	high = std::max(high, ratio);
	gap = std::max(gap, p.DistanceTo(q));
	bounds.Set(q, i > 0);
    }
    // Moving the controls costs at most gap. With the first curve's
    // normalized basis as probabilities, reweighting shifts the mean
    // by covariance(point, ratio) / mean(ratio). Project onto the
    // shift direction. Each standard deviation is at most half its
    // range, so Cauchy-Schwarz bounds the covariance by one quarter
    // of the product of the ranges.
    const double diameter = bounds.Diagonal().Length();
    const double reweighting = 0.25 * diameter * ((high - low) / low);
    return gap + reweighting <= tolerance;
}


inline bool
shared_parameter_overlap(const ON_NurbsCurve &first, const ON_Interval &domainA,
    const ON_NurbsCurve &second, const ON_Interval &domainB, bool reverse,
    double tolerance, ON_X_EVENT &overlap)
{
    const ON_Interval oriented = reverse ? ON_Interval(-domainB.Max(), -domainB.Min()) : domainB;
    ON_Interval a;
    if (!a.Intersection(domainA, oriented) || !a.IsIncreasing())
	return false;
    const ON_Interval b = reverse ? ON_Interval(-a.Min(), -a.Max()) : a;
    const ON_3dPoint start = first.PointAt(a.Min()), end = first.PointAt(a.Max());
    const ON_3dPoint other_start = second.PointAt(b[0]), other_end = second.PointAt(b[1]);
    const double roundoff = std::min(tolerance, ON_ZERO_TOLERANCE);
    if (start.DistanceTo(end) <= tolerance || start.DistanceTo(other_start) > roundoff ||
	end.DistanceTo(other_end) > roundoff)
	return false;

    ON_NurbsCurve left(first), right(second);
    if ((reverse && !right.Reverse()) || !left.Trim(a) || !right.Trim(a) ||
	left.Domain() != a || right.Domain() != a || !coincident_nurbs_interval(left, right, roundoff))
	return false;

    overlap.m_type = ON_X_EVENT::ccx_overlap;
    overlap.m_A[0] = start;
    overlap.m_A[1] = end;
    overlap.m_B[0] = other_start;
    overlap.m_B[1] = other_end;
    for (int i = 0; i < 2; ++i) {
	overlap.m_a[i] = a[i];
	overlap.m_b[i] = overlap.m_b[i + 2] = b[i];
    }
    return true;
}

#endif
