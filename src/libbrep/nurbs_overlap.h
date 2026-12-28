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
#include <memory>
#include <vector>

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


// A cut and a trim may run at different speeds from a common end.
// Use the speed ratio only to propose a trim interval. The knots and
// weighted controls must certify the entire interval in the same chart.
inline bool
coincident_trim_end(const ON_NurbsCurve &cut, int end, const ON_Curve &trim,
    double tolerance)
{
    const ON_Interval span = cut.Domain(), domain = trim.Domain();
    const ON_3dPoint tip = cut.PointAt(span[end]);
    if (!tip.IsValid() || !(tolerance > 0.0) || trim.Degree() != cut.Degree())
	return false;
    for (int side : {0, 1}) {
	const double t = domain[side];
	if (!(trim.PointAt(t).DistanceTo(tip) <= tolerance))
	    continue;
	const double speed = trim.DerivativeAt(t).Length();
	if (!(speed > 0.0))
	    continue;
	const double length = span.Length() * (cut.DerivativeAt(span[end]).Length() / speed);
	if (!(length > 0.0 && length <= domain.Length()))
	    continue;
	const ON_Interval part = side ? ON_Interval(t - length, t) : ON_Interval(t, t + length);
	ON_NurbsCurve rim;
	if (part.IsIncreasing() && domain.Includes(part) && trim.GetNurbForm(rim) == 1 &&
	    rim.Trim(part) && rim.Domain() == part && (side == end || rim.Reverse()) &&
	    rim.SetDomain(span.Min(), span.Max()) && coincident_nurbs_interval(cut, rim, tolerance))
	    return true;
    }
    return false;
}


inline bool
ordered_curve_controls(const ON_NurbsCurve &curve, const ON_3dVector &axis,
    double roundoff, double *stretch = nullptr)
{
    ON_3dPoint previous;
    for (int i = 0; i < curve.CVCount(); ++i) {
	ON_3dPoint p;
	if (!(curve.Weight(i) > 0.0) || !curve.GetCV(i, p) || !p.IsValid())
	    return false;
	if (i) {
	    const ON_3dVector step = p - previous;
	    const double rise = step * axis;
	    if (!(rise > roundoff))
		return false;
	    if (stretch)
		*stretch = std::max(*stretch, step.Length() / rise);
	}
	previous = p;
    }
    return true;
}


struct NurbsOverlapSpan {
    const ON_NurbsCurve &curve;
    const int index;
    ON_Interval domain;

    NurbsOverlapSpan(const ON_NurbsCurve &c, double t) : curve(c),
	index(ON_NurbsSpanIndex(c.Order(), c.CVCount(), c.Knot(), t, 1, 0))
    {
	const int k = index + c.Degree();
	domain.Set(c.Knot(k - 1), c.Knot(k));
    }

    // Use a common unit domain in traversal order.
    bool restrict_to(double start, double end, ON_NurbsCurve &result) const
    {
	const ON_Interval range(std::min(start, end), std::max(start, end));
	ON_BezierCurve piece;
	return range.IsIncreasing() && domain.Includes(range) &&
	    curve.ConvertSpanToBezier(index, piece) &&
	    piece.Trim(ON_Interval(domain.NormalizedParameterAt(range.Min()),
		domain.NormalizedParameterAt(range.Max()))) &&
	    (start < end || piece.Reverse()) && piece.GetNurbForm(result);
    }
};


// With unrelated rational weights the control polygons need not
// coincide even for identical curves. Form their difference over the
// product denominator. Its positive weights make the largest control
// displacement a bound for the whole Bezier span.
inline bool
bounded_bezier_difference(const ON_NurbsCurve &a, const ON_NurbsCurve &b, double tolerance)
{
    const int m = a.Degree(), n = b.Degree();
    // ON_BinomialCoefficient is exact and nonrecursive through degree 52.
    constexpr int max_product_degree = 52;
    if (m > max_product_degree - n || !a.IsClamped() || !b.IsClamped() ||
	a.CVCount() != m + 1 || b.CVCount() != n + 1)
	return false;
    // The common binomial factor cancels when dividing by the weight.
    for (int k = 0; k <= m + n; ++k) {
	ON_3dVector delta = ON_3dVector::ZeroVector;
	double weight = 0.0;
	for (int i = std::max(0, k - n); i <= std::min(m, k); ++i) {
	    const int j = k - i;
	    ON_3dPoint p, q;
	    if (!a.GetCV(i, p) || !b.GetCV(j, q) || !p.IsValid() || !q.IsValid() ||
		!(a.Weight(i) > 0.0 && b.Weight(j) > 0.0))
		return false;
	    const double w = ON_BinomialCoefficient(i, m - i) *
		ON_BinomialCoefficient(j, n - j) * a.Weight(i) * b.Weight(j);
	    delta += (p - q) * w;
	    weight += w;
	}
	if (!(weight > 0.0 && std::isfinite(weight) && delta.IsValid() &&
		delta.Length() <= tolerance * weight))
	    return false;
    }
    return true;
}


// Restrict at every knot of either curve. A very short span still
// needs a bound when two nearby knots differ by less than the usual
// parameter tolerance.
template <typename SpanBound>
inline bool
bounded_nurbs_spans(const ON_NurbsCurve &first, const ON_NurbsCurve &second,
    const ON_Interval &range, double tolerance, SpanBound bound)
{
    if (!first.IsValid() || !second.IsValid() ||
	!range.IsIncreasing() || !first.Domain().Includes(range) ||
	!second.Domain().Includes(range) || !(tolerance > 0.0) || !std::isfinite(tolerance))
	return false;

    if (range == first.Domain() && range == second.Domain() &&
	coincident_nurbs_interval(first, second, tolerance))
	return true;

    double t = range.Min();
    while (t < range.Max()) {
	const NurbsOverlapSpan left(first, t), right(second, t);
	const double end = std::min({left.domain.Max(), right.domain.Max(), range.Max()});
	ON_NurbsCurve a, b;
	if (!(end > t) || !left.restrict_to(t, end, a) || !right.restrict_to(t, end, b) ||
	    !bound(a, b, tolerance))
	    return false;
	t = end;
    }
    return true;
}


inline bool
coincident_nurbs_range(const ON_NurbsCurve &first, const ON_NurbsCurve &second,
    const ON_Interval &range, double tolerance)
{
    return first.Order() == second.Order() &&
	bounded_nurbs_spans(first, second, range, tolerance, coincident_nurbs_interval);
}


// A meridian can be tangent to the end plane at a pole. Bound its
// travel per unit height only where contact is possible. A discarded
// end must lie wholly beyond the other profile's control hull in height.
inline bool
ordered_profile_overlap(const ON_NurbsCurve &curve, const ON_NurbsCurve &other,
    const ON_Interval &range, const ON_3dVector &axis, double roundoff, double &stretch)
{
    double bound = stretch;
    if (ordered_curve_controls(curve, axis, roundoff, &bound)) {
	stretch = bound;
	return true;
    }
    if (range == curve.Domain())
	return false;

    const ON_3dPoint origin = curve.PointAtStart();
    const auto heights = [&](const ON_NurbsCurve &profile, ON_Interval &extent) {
	extent.Set(DBL_MAX, -DBL_MAX);
	for (int i = 0; i < profile.CVCount(); ++i) {
	    ON_3dPoint p;
	    if (!(profile.Weight(i) > 0.0) || !profile.GetCV(i, p) || !p.IsValid())
		return false;
	    const double height = (p - origin) * axis;
	    extent[0] = std::min(extent[0], height);
	    extent[1] = std::max(extent[1], height);
	}
	return extent.IsValid();
    };
    ON_Interval opposite;
    if (!heights(other, opposite))
	return false;

    ON_NurbsCurve middle(curve);
    for (int end : {0, 1}) {
	if (EQUAL(range[end], curve.Domain()[end]))
	    continue;
	// Leave a margin for mismatches at the end of the common interval.
	const double split = ON_Interval(curve.Domain()[end], range[end]).Mid();
	ON_NurbsCurve tail;
	ON_Curve *left = end ? &middle : &tail;
	ON_Curve *right = end ? &tail : &middle;
	ON_Interval outside;
	if (!middle.Split(split, left, right) || !middle.Domain().Includes(range) ||
	    !heights(tail, outside))
	    return false;
	const double gap = end ? outside.Min() - opposite.Max() : opposite.Min() - outside.Max();
	if (!(gap > roundoff))
	    return false;
    }
    return ordered_curve_controls(middle, axis, roundoff, &stretch);
}


// With identical knots and homogeneous controls there is no height
// mismatch to amplify. Stationary tangents are harmless as long as
// the control heights never decrease and every active span rises.
inline bool
identical_rising_meridians(const ON_NurbsCurve &a, const ON_NurbsCurve &b,
    const ON_3dVector &axis, double roundoff)
{
    if (a.Degree() != b.Degree() || a.KnotCount() != b.KnotCount() ||
	!std::equal(a.Knot(), a.Knot() + a.KnotCount(), b.Knot()))
	return false;
    int level_steps = 0;
    ON_3dPoint previous;
    for (int i = 0; i < a.CVCount(); ++i) {
	ON_4dPoint p, q;
	if (!a.GetCV(i, p) || !b.GetCV(i, q) || p != q || !(p.w > 0.0))
	    return false;
	const ON_3dPoint point(p);
	if (!point.IsValid())
	    return false;
	if (i) {
	    const double rise = (point - previous) * axis;
	    if (!(rise >= 0.0))
		return false;
	    level_steps = rise > roundoff ? 0 : level_steps + 1;
	    if (level_steps >= a.Degree())
		return false;
	}
	previous = point;
    }
    return true;
}


// At a given height, a strictly ordered profile sweeps just one circle.
// Compare the profiles at their shared knot coordinates, including the
// part of a span beyond a knot on the other curve.
inline bool
coincident_revolution_patches(const ON_Surface *first, const ON_Surface *second,
    double roundoff)
{
    const auto *a = ON_RevSurface::Cast(first);
    const auto *b = ON_RevSurface::Cast(second);
    if (!a || !b || a->m_axis.from != b->m_axis.from || a->m_axis.to != b->m_axis.to)
	return false;
    const auto *p = ON_NurbsCurve::Cast(a->m_curve);
    const auto *q = ON_NurbsCurve::Cast(b->m_curve);
    ON_Interval range;
    if (!p || !q || p->Order() != q->Order() || !p->IsValid() || !q->IsValid() ||
	!p->IsClamped() || !q->IsClamped() ||
	!range.Intersection(p->Domain(), q->Domain()) || !range.IsIncreasing())
	return false;
    ON_3dVector axis = a->m_axis.Tangent();
    if (axis * (p->PointAtEnd() - p->PointAtStart()) < 0.0)
	axis.Reverse();

    if (identical_rising_meridians(*p, *q, axis, roundoff))
	return true;

    // With positive weights, every secant lies in the cone of the
    // directed control polygon steps. Thus stretch bounds the distance
    // travelled per unit height, even on a nearly radial part of a rim.
    double stretch = 1.0;
    for (const auto *curve : {p, q}) {
	const ON_3dVector span = curve->PointAt(range.Max()) - curve->PointAt(range.Min());
	if (!(span * axis > 2.0 * roundoff) ||
	    !ordered_profile_overlap(*curve, curve == p ? *q : *p, range, axis, roundoff, stretch))
	    return false;
    }

    // For any shared height at least one profile reaches it in range.
    // A gap d at equal parameters can cost up to stretch*d more to
    // reach equal heights, including just beyond the ends of range.
    const double limit = roundoff / (1.0 + stretch);
    return coincident_nurbs_range(*p, *q, range, limit);
}


// A straight trim across a closed ruled surface can have a small
// offset along the seam. At every parameter its lift lies between
// the two isocurves through its ends. Bound both against the same
// oriented edge before retaining the closed rim of the source face.
inline bool
closed_ruled_rim(const ON_Surface &surface, const ON_Curve &trim,
    const ON_Curve &edge, double tolerance)
{
    const auto *wall = ON_NurbsSurface::Cast(&surface);
    if (!wall || !edge.IsClosed() || trim.Degree() != 1 || trim.SpanCount() != 1)
	return false;
    const int axis = surface.IsClosed(0) ? 0 : 1;
    const int ruling = 1 - axis;
    const ON_3dPoint a = trim.PointAtStart(), b = trim.PointAtEnd();
    ON_Interval span(a[axis], b[axis]);
    span.MakeIncreasing();
    if (!surface.IsClosed(axis) || surface.Degree(ruling) != 1 ||
	surface.SpanCount(ruling) != 1 || span != surface.Domain(axis) ||
	!surface.Domain(ruling).Includes(a[ruling]) ||
	!surface.Domain(ruling).Includes(b[ruling]))
	return false;
    if (wall->IsRational()) {
	for (int i = 0; i < wall->CVCount(0); ++i)
	    for (int j = 0; j < wall->CVCount(1); ++j)
		if (!(wall->Weight(i, j) > 0.0))
		    return false;
    }

    ON_NurbsCurve rim;
    if (edge.GetNurbForm(rim) != 1 || (a[axis] > b[axis] && !rim.Reverse()) ||
	!rim.SetDomain(span.Min(), span.Max()))
	return false;
    for (double t : {a[ruling], b[ruling]}) {
	std::unique_ptr<ON_Curve> iso(surface.IsoCurve(axis, t));
	ON_NurbsCurve rail;
	if (!iso || iso->GetNurbForm(rail) != 1 ||
	    !coincident_nurbs_interval(rim, rail, tolerance))
	    return false;
    }
    return true;
}


// A reflected pair may have additional crossings away from the
// reflection plane. Exclude these by showing that the projection
// onto that plane is one-to-one wherever reflected points can meet.
inline bool
reflected_strip_plane(const ON_NurbsSurface &a, const ON_NurbsSurface &b,
    double roundoff, ON_Plane &plane)
{
    // A single quadratic span on each rail has the same basis after
    // an affine change of domain. Equal weights along each ruling
    // make interpolation between the two rails linear.
    for (const auto *wall : {&a, &b}) {
	if (wall->Degree(0) != 2 || wall->CVCount(0) != 3 ||
	    wall->Degree(1) != 1 || wall->CVCount(1) != 2)
	    return false;
	for (int i = 0; i < 3; ++i) {
	    const double w = wall->Weight(i, 0);
	    if (!(w > 0.0) || !NEAR_EQUAL(w, wall->Weight(i, 1), ON_EPSILON * w))
		return false;
	}
    }

    // Use the most widely separated pair to condition the normal.
    using Rails = ON_3dPoint[2][3];
    Rails first, second;
    double separation = roundoff;
    for (int j = 0; j < 2; ++j) {
	for (int i = 0; i < 3; ++i) {
	    ON_3dPoint &p = first[j][i], &q = second[j][i];
	    if (!a.GetCV(i, j, p) || !b.GetCV(i, j, q))
		return false;
	    const double distance = p.DistanceTo(q);
	    if (distance > separation) {
		separation = distance;
		plane = ON_Plane(0.5 * (p + q), p - q);
	    }
	}
    }
    if (separation <= roundoff || !plane.IsValid())
	return false;

    // Parallel rail planes make height determine a unique ruling
    // parameter. The control polygon in each of those planes must
    // project in the same direction, allowing a stationary endpoint.
    const auto ordered_projection = [&](const Rails &rails, const ON_NurbsSurface &wall) {
	const ON_3dVector normal = plane.Normal();
	ON_3dVector height = ON_CrossProduct(normal, rails[0][2] - rails[0][0]);
	if (!height.Unitize() || std::fabs((rails[1][0] - rails[0][0]) * height) <= roundoff)
	    return false;
	const ON_3dVector along = ON_CrossProduct(height, normal);
	double span = DBL_MAX;
	for (const auto &row : rails) {
	    span = std::min(span, (row[2] - row[0]) * along);
	    for (int i = 1; i < 3; ++i) {
		if (std::fabs((row[i] - row[0]) * height) > roundoff)
		    return false;
	    }
	}
	if (!(span > roundoff))
	    return false;

	// At fixed height a quadratic can repeat a projected value
	// only beyond an endpoint. A stationary end can overshoot
	// slightly after trimming. Prove the entire return lies on
	// one side of the mirror, so it cannot meet its reflection.
	for (int end : {0, 2}) {
	    const ON_3dVector outward = end ? along : -along;
	    double excess = 0.0;
	    for (const auto &row : rails)
		excess = std::max(excess, (row[1] - row[end]) * outward);
	    if (excess <= 0.0)
		continue;

	    // In Bernstein coordinates measured from this end, a
	    // point beyond it satisfies 2 w1 excess >= s w2 span,
	    // where s = t/(1-t). Bound the signed distance numerator
	    // for every such s and every interpolation of the rails.
	    const int opposite_end = 2 - end;
	    const double w0 = wall.Weight(end, 0), w1 = wall.Weight(1, 0);
	    const double w2 = wall.Weight(opposite_end, 0);
	    const double limit = 2.0 * w1 * excess / (w2 * span);
	    if (!std::isfinite(limit))
		return false;
	    const double side = plane.DistanceTo(rails[0][end]) > 0.0 ? 1.0 : -1.0;
	    for (const auto &row : rails) {
		const auto clearance = [&](int i) {
		    return side * plane.DistanceTo(row[i]) - roundoff;
		};
		const double lower = w0 * clearance(end) +
		    2.0 * w1 * limit * std::min(0.0, clearance(1)) +
		    w2 * limit * limit * std::min(0.0, clearance(opposite_end));
		if (!(lower > 0.0))
		    return false;
	    }
	}
	return true;
    };
    if (!ordered_projection(first, a) && !ordered_projection(second, b))
	return false;

    // A trim can change the rational weights. Bound the discrepancy
    // of the complete reflected curves, including between controls.
    ON_Xform mirror;
    mirror.Mirror(plane.origin, plane.Normal());
    for (int end = 0; end < 2; ++end) {
	std::unique_ptr<ON_Curve> first_rail(a.IsoCurve(0, a.Domain(1)[end]));
	std::unique_ptr<ON_Curve> second_rail(b.IsoCurve(0, b.Domain(1)[end]));
	ON_NurbsCurve *left = ON_NurbsCurve::Cast(first_rail.get());
	ON_NurbsCurve *right = ON_NurbsCurve::Cast(second_rail.get());
	if (!left || !right || !left->Transform(mirror) ||
	    !right->SetDomain(left->Domain().Min(), left->Domain().Max()) ||
	    !coincident_nurbs_interval(*left, *right, roundoff))
	    return false;
    }
    return true;
}


// Positive rational weights preserve strict ordering of the controls
// in a scalar projection. Order every rail in both projections and
// every ruling in opposite directions. For any two parameter pairs,
// one projection then orders the changes in u and v in the same
// direction. For points on different patches compare through a point
// of the shared rectangle between them in both coordinates.
inline bool
ordered_ruled_projections(const ON_NurbsSurface &a, const ON_NurbsSurface &b,
    const ON_3dVector &along, const ON_3dVector &rise, double roundoff)
{
    ON_3dVector plus = along + rise, minus = along - rise;
    if (!plus.Unitize() || !minus.Unitize())
	return false;
    for (const auto *wall : {&a, &b}) {
	ON_3dPoint p[2], previous[2];
	for (int i = 0; i < wall->CVCount(0); ++i) {
	    for (int end : {0, 1}) {
		if (!wall->GetCV(i, end, p[end]))
		    return false;
		if (i) {
		    const ON_3dVector step = p[end] - previous[end];
		    if (!(step * plus > roundoff && step * minus > roundoff))
			return false;
		}
		previous[end] = p[end];
	    }
	    const ON_3dVector ruling = p[1] - p[0];
	    if (!(ruling * plus > roundoff && ruling * minus < -roundoff))
		return false;
	}
    }
    return true;
}


// With a common rail domain the only unshared parts are beyond
// the ends of the ruling interval. Each section plane separates
// those parts from the other patch if every ruling crosses it in
// the same direction. The two planes need not be parallel.
inline bool
separates_ruled_ends(const ON_NurbsSurface &a, const ON_NurbsSurface &b,
    const ON_NurbsCurve &first, const ON_NurbsCurve &second,
    const ON_Interval &v, double roundoff)
{
    ON_Plane plane;
    if (!first.IsPlanar(&plane, roundoff) || !plane.IsValid())
	return false;
    for (const auto *rail : {&first, &second}) {
	for (int i = 0; i < rail->CVCount(); ++i) {
	    ON_3dPoint p;
	    if (!rail->GetCV(i, p) || !(std::fabs(plane.DistanceTo(p)) <= roundoff))
		return false;
	}
    }

    // Positive, equal weights along each ruling make the rise
    // across the common band a convex combination of these rises.
    // Both ends of the band have a roundoff allowance.
    int direction = 0;
    for (const auto *s : {&a, &b}) {
	const double fraction = v.Length() / s->Domain(1).Length();
	for (int i = 0; i < s->CVCount(0); ++i) {
	    const double w = s->Weight(i, 0);
	    ON_3dPoint p, q;
	    if (!(w > 0.0) || !NEAR_EQUAL(w, s->Weight(i, 1), ON_EPSILON * w) ||
		!s->GetCV(i, 0, p) || !s->GetCV(i, 1, q))
		return false;
	    const double rise = ((q - p) * plane.Normal()) * fraction;
	    if (!direction)
		direction = rise > 0.0 ? 1 : -1;
	    if (!(direction * rise > 2.0 * roundoff))
		return false;
	}
    }
    return true;
}


// A long curved wall can turn past the direction of its chord far
// from a shorter patch on the same support. Keep every knot span
// reaching the peer. Discard an end only if its positive-weight
// control hull cannot reach any part of the other surface.
inline bool
restrict_ruled_overlap(ON_NurbsSurface &part, const ON_NurbsSurface &wall,
    const ON_NurbsSurface &peer, double roundoff)
{
    const ON_Interval domain = wall.Domain(0), other = peer.Domain(0);
    if (wall.SpanCount(0) < 2 || !domain.Includes(other))
	return false;
    ON_Interval keep = domain;
    for (int i = 0; i < wall.KnotCount(0); ++i) {
	const double knot = wall.Knot(0, i);
	if (knot <= other.Min())
	    keep[0] = std::max(keep.Min(), knot);
	if (knot >= other.Max())
	    keep[1] = std::min(keep.Max(), knot);
    }
    if (keep == domain)
	return false;

    for (const auto *surface : {&wall, &peer})
	for (int i = 0; i < surface->CVCount(0); ++i)
	    for (int end : {0, 1})
		if (!(surface->Weight(i, end) > 0.0))
		    return false;
    const ON_BoundingBox box = peer.BoundingBox();
    if (!box.IsValid())
	return false;
    for (const auto &end : {ON_Interval(domain.Min(), keep.Min()), ON_Interval(keep.Max(), domain.Max())}) {
	if (!end.IsIncreasing())
	    continue;
	ON_NurbsSurface discarded(wall);
	if (!discarded.Trim(0, end) || discarded.Domain(0) != end)
	    return false;
	const ON_BoundingBox bounds = discarded.BoundingBox();
	if (!bounds.IsValid() || !(bounds.MinimumDistanceTo(box) > roundoff))
	    return false;
    }
    part = wall;
    return part.Trim(0, keep) && part.Domain(0) == keep;
}


// Boolean trims can leave different rectangles of one ruled wall.
// Certify its shared area and exclude additional, transverse crossings
// outside that rectangle before treating the two supports as one.
inline bool
coincident_ruled_patches(const ON_NurbsSurface &a, const ON_NurbsSurface &b,
    double roundoff, const char **reason = nullptr)
{
    const auto result = [reason](bool accepted, const char *detail) {
	if (reason)
	    *reason = detail;
	return accepted;
    };
    if (a.Degree(0) < 2 || a.Degree(0) != b.Degree(0) ||
	a.Degree(1) != 1 || b.Degree(1) != 1 || a.CVCount(1) != 2 || b.CVCount(1) != 2)
	return result(false, "shape");

    ON_Interval u, v;
    if (!u.Intersection(a.Domain(0), b.Domain(0)) || !u.IsIncreasing() ||
	!v.Intersection(a.Domain(1), b.Domain(1)) || !v.IsIncreasing())
	return result(false, "domains");
    if (a.PointAt(u.Min(), v.Min()).DistanceTo(b.PointAt(u.Min(), v.Min())) > roundoff)
	return result(false, "position");

    const bool full_turn = a.Domain(0) == b.Domain(0) && a.IsClosed(0) && b.IsClosed(0);
    // Equal ruling weights give linear interpolation between the two
    // end sections. Compare the entire rational curves at both ends.
    for (int end : {0, 1}) {
	std::unique_ptr<ON_Curve> first(a.IsoCurve(0, v[end]));
	std::unique_ptr<ON_Curve> second(b.IsoCurve(0, v[end]));
	ON_NurbsCurve *left = ON_NurbsCurve::Cast(first.get());
	ON_NurbsCurve *right = ON_NurbsCurve::Cast(second.get());
	if (!left || !right)
	    return result(false, "isocurve");
	if (!left->Trim(u) || !right->Trim(u) ||
	    left->Domain() != u || right->Domain() != u ||
	    !coincident_nurbs_interval(*left, *right, roundoff))
	    return result(false, "rail");
	if (full_turn && !separates_ruled_ends(a, b, *left, *right, v, roundoff))
	    return result(false, "section_plane");
    }
    if (full_turn)
	return result(true, "closed_rails");

    // Parallel section planes make height select a unique ruling
    // parameter. A strictly increasing projection of both control
    // rows keeps the rational profiles ordered at every height.
    const ON_NurbsSurface &start = a.Domain(0).Min() < b.Domain(0).Min() ? a : b;
    const ON_NurbsSurface &finish = a.Domain(0).Max() > b.Domain(0).Max() ? a : b;
    ON_3dVector chord = finish.PointAt(finish.Domain(0).Max(), v.Min()) -
	start.PointAt(start.Domain(0).Min(), v.Min());
    if (!chord.Unitize())
	return result(false, "chord");

    // An eccentric arc can turn back along its chord. Try the bisector
    // of the end tangents as well. One direction must work for both
    // complete patches, including the parts outside their common area.
    const auto tangent = [](const ON_NurbsSurface &patch, int i) {
	ON_3dPoint p, q;
	if (!patch.GetCV(i, 0, p) || !patch.GetCV(i + 1, 0, q))
	    return ON_3dVector::ZeroVector;
	ON_3dVector d = q - p;
	return d.Unitize() ? d : ON_3dVector::ZeroVector;
    };
    ON_3dVector bisector = tangent(start, 0) + tangent(finish, finish.CVCount(0) - 2);
    bool ordered_along_bisector = bisector.Unitize();
    bool ordered_along_chord = true;

    // A short, almost straight rail can determine a very inaccurate
    // plane. Use the spread of all four control rows to find a common
    // normal, then check every control against its own row origin.
    std::vector<ON_3dVector> offsets;
    ON_3dVector longest = ON_3dVector::ZeroVector;
    ON_3dVector rulings[2];
    int patch = 0;
    for (const ON_NurbsSurface *s : {&a, &b}) {
	ON_3dPoint previous[2];
	ON_3dPoint origin[2];
	for (int i = 0; i < s->CVCount(0); ++i) {
	    const double weight = s->Weight(i, 0);
	    if (!(weight > 0.0) || !NEAR_EQUAL(weight, s->Weight(i, 1), ON_EPSILON * weight))
		return result(false, "weights");
	    for (int end : {0, 1}) {
		ON_3dPoint p;
		if (!s->GetCV(i, end, p) || !p.IsValid())
		    return result(false, "control");
		if (!i)
		    origin[end] = p;
		else {
		    const ON_3dVector offset = p - origin[end];
		    offsets.push_back(offset);
		    if (offset.LengthSquared() > longest.LengthSquared())
			longest = offset;
		    const ON_3dVector step = p - previous[end];
		    ordered_along_chord = ordered_along_chord && step * chord > roundoff;
		    ordered_along_bisector = ordered_along_bisector && step * bisector > roundoff;
		    if (!ordered_along_chord && !ordered_along_bisector) {
			// Only a containing wall can shrink. All remaining
			// spans meet the peer, so this retry cannot recur.
			ON_NurbsSurface part;
			if (restrict_ruled_overlap(part, a, b, roundoff))
			    return coincident_ruled_patches(part, b, roundoff, reason);
			if (restrict_ruled_overlap(part, b, a, roundoff))
			    return coincident_ruled_patches(a, part, roundoff, reason);
			return result(false, "order");
		    }
		}
		previous[end] = p;
	    }
	}
	rulings[patch++] = (origin[1] - origin[0]) * (v.Length() / s->Domain(1).Length());
    }
    ON_3dVector normal = ON_3dVector::ZeroVector;
    for (const auto &offset : offsets) {
	const ON_3dVector n = ON_CrossProduct(longest, offset);
	if (n.LengthSquared() > normal.LengthSquared())
	    normal = n;
    }
    if (!normal.Unitize()) {
	// Parallel straight rows leave the normal underdetermined.
	// Choose the direction of maximum rise perpendicular to them.
	normal = ON_CrossProduct(longest, ON_CrossProduct(rulings[0], longest));
	if (!normal.Unitize())
	    return result(false, "rail");
    }
    for (const auto &offset : offsets) {
	if (std::fabs(normal * offset) <= roundoff)
	    continue;
	// The rails can be ordered even if their planes differ.
	// Retain the original rail equality and weight requirements.
	ON_3dVector rise = rulings[0] + rulings[1];
	if (rise.Unitize() &&
	    ((ordered_along_chord && ordered_ruled_projections(a, b, chord, rise, roundoff)) ||
	     (ordered_along_bisector && ordered_ruled_projections(a, b, bisector, rise, roundoff))))
	    return result(true, "projected_order");
	return result(false, "height");
    }
    // Each end of the common interval has its own error bound.
    for (const auto &ruling : rulings)
	if (std::fabs(normal * ruling) <= 2.0 * roundoff)
	    return result(false, "rise");
    return result(true, ordered_along_chord ? "chord_order" : "bisector_order");
}


// A section of a cap can retain the parameter spacing of its
// generating conic. A seam endpoint fixes the translation, including
// after a reversal. Use this only to propose the interval, then bound
// the entire arc against the restricted rim.
inline bool
coincident_rim_arc(const ON_NurbsCurve &arc, const ON_NurbsCurve &rim,
    bool reverse, double tolerance)
{
    if (arc.Dimension() != 2 || rim.Dimension() != 2 ||
	arc.Degree() != 2 || rim.Degree() != 2 || !arc.IsRational() ||
	!rim.IsRational() || !rim.IsClosed())
	return false;

    const double roundoff = std::min(ON_ZERO_TOLERANCE, tolerance);
    const ON_3dPoint seam = rim.PointAtStart();
    const ON_Interval domain = arc.Domain();
    ON_Interval full = domain;
    if (!arc.IsClosed()) {
	const double length = rim.Domain().Length();
	if (length <= domain.Length())
	    return false;
	if (seam.DistanceTo(arc.PointAtStart()) <= roundoff)
	    full.Set(domain.Min(), domain.Min() + length);
	else if (seam.DistanceTo(arc.PointAtEnd()) <= roundoff)
	    full.Set(domain.Max() - length, domain.Max());
	else
	    return false;
    } else if (seam.DistanceTo(arc.PointAtStart()) > roundoff) {
	return false;
    }

    ON_NurbsCurve piece(rim);
    return (!reverse || piece.Reverse()) && piece.SetDomain(full.Min(), full.Max()) &&
	(full == domain || piece.Trim(domain)) && piece.Domain() == domain &&
	coincident_nurbs_interval(arc, piece, roundoff);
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


// Closed curves may use different parameter seams for the same locus.
inline bool
closed_curve_loci_coincident(
    const ON_Curve &first,
    const ON_Curve &second,
    double tolerance)
{
    if (!first.IsClosed() || !second.IsClosed() ||
	first.Dimension() != second.Dimension() || !(tolerance > 0.0) ||
	!std::isfinite(tolerance))
    {
	return false;
    }
    if (brep_curves_coincident(first, second, tolerance)) {
	return true;
    }

    ON_NurbsCurve second_nurbs;
    const int form = second.GetNurbForm(second_nurbs);
    if (form <= 0 || !second_nurbs.IsValid())
    {
	return false;
    }
    double seam_parameter = second_nurbs.Domain().Min();
    const ON_3dPoint first_start = first.PointAtStart();
    if (!first_start.IsValid() || !ON_NurbsCurve_GetClosestPoint(
	    &seam_parameter, &second_nurbs, first_start) ||
	second_nurbs.PointAt(seam_parameter).DistanceTo(first_start) > tolerance)
    {
	return false;
    }

    // An arc and its rational spline can share a domain while running
    // at different speeds. Move the seam on the original curve using
    // its own parameter, including any edge proxy transformation.
    if (form == 2) {
	double original;
	if (!second.GetCurveParameterFromNurbFormParameter(seam_parameter, &original))
	    return false;
	seam_parameter = original;
    }

    std::unique_ptr<ON_Curve> reseamed(second.DuplicateCurve());
    return reseamed && reseamed->ChangeClosedCurveSeam(seam_parameter) &&
	reseamed->IsValid() &&
	brep_curves_coincident(first, *reseamed, tolerance);
}

#endif
