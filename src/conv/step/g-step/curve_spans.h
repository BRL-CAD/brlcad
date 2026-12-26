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
#include <climits>
#include <cmath>
#include <vector>

#include "brep.h"

namespace brlcad {
namespace step {

// A line split can drift along a tangent without changing the wall.
// Only share the vertex at the circle seam if the full straight side
// and the circle meet there to coordinate precision. A small positive
// clearance must survive even when both vertices fit the edge tolerance.
inline bool
tangent_contact(const ON_Circle &circle, const ON_3dPoint &seam,
		const ON_Line &side, const ON_3dPoint &split)
{
    double t;
    if (split.DistanceTo(seam) > BREP_SAME_POINT_TOLERANCE ||
	!side.ClosestPointTo(circle.Center(), &t) || !(t > 0.0 && t < 1.0))
	return false;
    const ON_3dPoint contact = side.PointAt(t);
    return contact.DistanceTo(seam) <= ON_ZERO_TOLERANCE &&
	side.DistanceTo(split) <= ON_ZERO_TOLERANCE &&
	std::fabs(circle.Plane().DistanceTo(side.from)) <= ON_ZERO_TOLERANCE &&
	std::fabs(circle.Plane().DistanceTo(side.to)) <= ON_ZERO_TOLERANCE &&
	std::fabs(contact.DistanceTo(circle.Center()) - circle.Radius()) <= ON_ZERO_TOLERANCE;
}


// Both pcurves follow the stored 3D curve. Reversing an OpenNURBS
// trim also negates its parameter interval. On a split spline rim
// this can leave the two faces with disjoint ranges for the same arc.
inline bool
oriented_pcurve(const ON_BrepTrim &trim, bool conic_cusp, ON_NurbsCurve &curve)
{
    const ON_BrepEdge *edge = trim.Edge();
    if (!edge || !trim.GetNurbForm(curve) || curve.Dimension() != 2)
	return false;
    if (bool(trim.m_bRev3d) != edge->ProxyCurveIsReversed() && !curve.Reverse())
	return false;

    // Complete circles can have analytic STEP masters. Leave linear
    // trims of straight edges alone as well. Mapping a short line to
    // a tiny interval near a large knot can lose parameter resolution.
    const ON_NurbsCurve *model = ON_NurbsCurve::Cast(edge->EdgeCurveOf());
    if (!conic_cusp && (!model || model->Degree() < 2 || model->IsClosed()))
	return true;
    const ON_Interval domain = edge->ProxyCurveDomain();
    return domain == curve.Domain() || curve.SetDomain(domain.Min(), domain.Max());
}


// GetNurbForm can preserve a surface while changing its parameter
// speed. Interpolate the mapped UVs on the native trim spans. Retain
// the 3D master's knots and geometry separately, and reject a fit
// that crosses the seam or fails to track that master.
inline bool
remap_pcurve(const ON_Surface &source, const ON_NurbsSurface &target,
	     const ON_Curve &master, const ON_NurbsCurve &trim, ON_NurbsCurve &result)
{
    constexpr int degree = 3;
    const int count = trim.SpanCount();
    if (count < 1 || count > (INT_MAX - degree) / degree)
	return false;
    std::vector<double> knots(count + 1);
    if (!trim.GetSpanVector(knots.data()) || !result.Create(2, false, degree + 1, degree * count + 1))
	return false;

    // Solve for the first interior cubic Bezier control given values
    // at thirds. Reversing those values gives the other control.
    auto control = [](ON_3dPoint a, ON_3dPoint b, ON_3dPoint c, ON_3dPoint d) {
	return a + ((b - a) * 18.0 - (c - a) * 9.0 + (d - a) * 2.0) / 6.0;
    };
    for (int i = 0; i <= count; ++i) {
	const int start = degree * i;
	for (int k = 0; k < degree; ++k)
	    if (!result.SetKnot(start + k, knots[i]))
		return false;
	if (i == count)
	    break;
	const ON_Interval span(knots[i], knots[i + 1]);
	ON_3dPoint p[degree + 1];
	for (int k = 0; k <= degree; ++k) {
	    const ON_3dPoint uv = trim.PointAt(span.ParameterAt(double(k) / degree));
	    p[k].z = 0.0;
	    if (!source.GetNurbFormParameterFromSurfaceParameter(uv.x, uv.y, &p[k].x, &p[k].y))
		return false;
	}
	if (!result.SetCV(start, p[0]) ||
	    !result.SetCV(start + 1, control(p[0], p[1], p[2], p[3])) ||
	    !result.SetCV(start + 2, control(p[3], p[2], p[1], p[0])) ||
	    !result.SetCV(start + 3, p[3]))
	    return false;
    }
    if (!result.IsValid())
	return false;
    const ON_Interval u = target.Domain(0), v = target.Domain(1);
    for (int i = 0; i < result.CVCount(); ++i) {
	ON_3dPoint p;
	if (!result.GetCV(i, p) || !u.Includes(p.x) || !v.Includes(p.y))
	    return false;
    }
    // Check each interpolation site and three interior probes between
    // sites. A valid UV curve alone says nothing about the 3D error.
    constexpr int samples = 4 * degree;
    for (int i = 0; i < count; ++i) {
	const ON_Interval span(knots[i], knots[i + 1]);
	for (int k = 0; k <= samples; ++k) {
	    const double t = span.ParameterAt(double(k) / samples);
	    const ON_3dPoint uv = result.PointAt(t);
	    const double error = target.PointAt(uv.x, uv.y).DistanceTo(master.PointAt(t));
	    if (!(error <= BREP_SAME_POINT_TOLERANCE))
		return false;
	}
    }
    return true;
}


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


// Readers commonly project a 3D boundary onto an analytic plane.
// Shorten chords that can span the gap to an opposing rim. Stop at
// the angular resolution even when the ends almost touch. Inserting
// knots does not move the curve or add topological vertices.
inline const ON_NurbsCurve &
export_strip_spans(const ON_NurbsCurve &source, ON_NurbsCurve &copy, double gap)
{
    if (!(gap > 0.0) || source.Degree() < 2)
	return source;
    return refine_spans(source, copy, [gap](const ON_BezierCurve &span) {
	ON_3dPoint a, b;
	if (!span.GetCV(0, a) || !span.GetCV(span.Degree(), b))
	    return false;
	const ON_Line chord(a, b);
	const double limit = std::max(0.5 * gap, chord.Length() * ON_DEFAULT_ANGLE_TOLERANCE_RADIANS);
	for (int i = 1; i < span.Degree(); ++i) {
	    ON_3dPoint p;
	    if (!span.GetCV(i, p))
		return false;
	    if (chord.DistanceTo(p) > limit)
		return true;
	}
	return false;
    });
}


// At a cusp or across a narrow strip, a reader can cross two nearby
// arcs by sampling them with different chords. Give each side half the
// angular budget. Sum the turns along the Bezier control polygon so
// opposite bends within a higher degree span cannot cancel.
inline const ON_NurbsCurve &
export_turning_spans(const ON_NurbsCurve &source, ON_NurbsCurve &copy)
{
    if (source.Dimension() != 2 || source.Degree() < 2 || !source.IsRational())
	return source;
    return refine_spans(source, copy, [](const ON_BezierCurve &arc) {
	ON_3dPoint a;
	if (arc.Weight(0) <= 0.0 || !arc.GetCV(0, a))
	    return false;
	ON_3dVector previous;
	double turn = 0.0;
	for (int i = 1; i < arc.CVCount(); ++i) {
	    ON_3dPoint b;
	    if (arc.Weight(i) <= 0.0 || !arc.GetCV(i, b))
		return false;
	    ON_3dVector leg = b - a;
	    if (leg.IsTiny() || !leg.Unitize())
		return false;
	    if (i > 1)
		turn += std::atan2(ON_CrossProduct(previous, leg).Length(), previous * leg);
	    previous = leg;
	    a = b;
	}
	return turn > ON_DEFAULT_ANGLE_TOLERANCE_RADIANS / 2.0;
    });
}

} // namespace step
} // namespace brlcad

#endif
