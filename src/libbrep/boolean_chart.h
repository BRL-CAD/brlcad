/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_BOOLEAN_CHART_H
#define LIBBREP_BOOLEAN_CHART_H

#include "common.h"
#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <memory>
#include "brep.h"
#include "affine_surface.h"
#include "boolean_section.h"


// A scalar UV tolerance loses its physical meaning on an anisotropic or
// sheared plane. Use centered orthonormal coordinates for a winding retry,
// while retaining the support surface and native curve parameters.
struct BooleanPlanarCoordinates {
    ON_Xform forward;
    ON_Xform inverse;
    ON_PlaneSurface surface;

    bool
    Initialize(const ON_Surface &original, const ON_BoundingBox &bounds, double roundoff)
    {
	AffinePlanarSurface mapping;
	if (!bounds.IsValid() || !(roundoff > 0.0) || !std::isfinite(roundoff) ||
	    !affine_planar_surface_mapping(&original, mapping))
	    return false;
	const auto center = bounds.Center();
	const auto du = mapping.m_u_direction / mapping.m_u_domain.Length();
	const auto dv = mapping.m_v_direction / mapping.m_v_domain.Length();
	ON_3dVector x = du, y = dv;
	if (!x.Unitize())
	    return false;
	y -= (y * x) * x;
	if (!y.Unitize())
	    return false;
	forward = ON_Xform::IdentityTransformation;
	forward[0][0] = x * du;
	forward[0][1] = x * dv;
	forward[1][0] = y * du;
	forward[1][1] = y * dv;
	forward[0][3] = -(forward[0][0] * center.x + forward[0][1] * center.y);
	forward[1][3] = -(forward[1][0] * center.x + forward[1][1] * center.y);
	inverse = forward;
	if (!inverse.Invert())
	    return false;
	surface = ON_PlaneSurface(ON_Plane(mapping.PointAt(ON_2dPoint(center.x, center.y)), x, y));

	// The accepted support is affine or nonrational bilinear. Its
	// discrepancy from this affine chart is bilinear on the active
	// rectangle, so the four corner residuals bound the whole image,
	// including curves that extend beyond the support's original domain.
	for (int u : {0, 1}) {
	    for (int v : {0, 1}) {
		const double a = u ? bounds.m_max.x : bounds.m_min.x;
		const double b = v ? bounds.m_max.y : bounds.m_min.y;
		const ON_3dPoint uv(a, b, 0.0);
		const ON_3dPoint mapped = forward * uv;
		const ON_3dPoint expected = original.PointAt(a, b);
		const ON_3dPoint actual = surface.m_plane.PointAt(mapped.x, mapped.y);
		if (!expected.IsValid() || !actual.IsValid() || expected.DistanceTo(actual) > roundoff)
		    return false;
	    }
	}
	return true;
    }

    bool
    Restore(ON_Curve *&curve, double roundoff) const
    {
	ON_NurbsCurve working;
	if (!curve || curve->GetNurbForm(working) != 1 || !curve->Transform(inverse))
	    return false;
	if (!curve->IsValid()) {
	    std::unique_ptr<ON_NurbsCurve> equivalent(boolean_linear_nurbs_form(*curve));
	    if (!equivalent)
		return false;
	    delete curve;
	    curve = equivalent.release();
	}
	// Bound the full rational curve after a round trip, not just its
	// endpoints. The working plane's unit axes express this error in
	// model units even when the restored UV span is extremely short.
	ON_NurbsCurve roundtrip;
	return curve->GetNurbForm(roundtrip) == 1 && roundtrip.Transform(forward) &&
	    coincident_nurbs_range(working, roundtrip, working.Domain(), roundoff);
    }
};

// Positive rational basis functions bound the surface and its homogeneous
// derivatives by their control hulls. Centering the numerator avoids a bound
// dominated by the model's distance from the origin.
inline double
winding_nurbs_lipschitz(const ON_Surface &surface, const ON_BoundingBox &bounds)
{
    ON_NurbsSurface patch;
    if (surface.GetNurbForm(patch) != 1 ||
        !patch.Domain(0).Includes(ON_Interval(bounds.m_min.x, bounds.m_max.x)) ||
        !patch.Domain(1).Includes(ON_Interval(bounds.m_min.y, bounds.m_max.y)))
	return 0.0;
    ON_BoundingBox hull;
    double minimum_weight = ON_DBL_MAX;
    for (int i = 0; i < patch.CVCount(0); ++i) {
	for (int j = 0; j < patch.CVCount(1); ++j) {
	    ON_3dPoint point;
	    const double weight = patch.Weight(i, j);
	    if (!(weight > 0.0) || !std::isfinite(weight) || !patch.GetCV(i, j, point) || !point.IsValid())
		return 0.0;
	    minimum_weight = std::min(minimum_weight, weight);
	    hull.Set(point, hull.IsValid());
	}
    }
    const ON_3dPoint center = hull.Center();
    const double radius = 0.5 * hull.Diagonal().Length();
    double derivative[2] = {0.0, 0.0};
    for (int direction : {0, 1}) {
	const int degree = patch.Degree(direction);
	for (int i = 0; i < patch.CVCount(0) - (direction == 0); ++i) {
	    for (int j = 0; j < patch.CVCount(1) - (direction == 1); ++j) {
		const int position = direction ? j : i;
		const double span =
		    patch.Knot(direction, position + degree) - patch.Knot(direction, position);
		if (!(span > 0.0))
		    return 0.0;
		const int ni = i + (direction == 0), nj = j + (direction == 1);
		ON_3dPoint first, second;
		if (!patch.GetCV(i, j, first) || !patch.GetCV(ni, nj, second))
		    return 0.0;
		const double before = patch.Weight(i, j), after = patch.Weight(ni, nj);
		const ON_3dVector numerator = after * (second - center) - before * (first - center);
		const double bound =
		    (numerator.Length() + radius * fabs(after - before)) * degree / span / minimum_weight;
		if (!std::isfinite(bound))
		    return 0.0;
		derivative[direction] = std::max(derivative[direction], bound);
	    }
	}
    }
    const double bound = derivative[0] + derivative[1];
    if (!(bound > 0.0) || !std::isfinite(bound))
	return 0.0;
    const double upper = std::nextafter(bound, std::numeric_limits<double>::infinity());
    return std::isfinite(upper) ? upper : 0.0;
}

// Bound the speed on each rational Bezier span of the meridian.
// In the quotient derivative, each pair i < j of controls contributes
// (j-i) B_i B_j w_i w_j (P_j-P_i) / (t (1-t) W^2). Bound the chord
// by j-i control steps. The sum of (j-i)^2 B_i B_j is the binomial
// variance, degree * t * (1-t).
inline double
boolean_meridian_speed_bound(const ON_NurbsCurve &curve)
{
    double speed = 0.0;
    for (int i = 0; i <= curve.CVCount() - curve.Order(); ++i) {
	const int k = i + curve.Degree();
	const double width = curve.Knot(k) - curve.Knot(k - 1);
	if (!(width > 0.0))
	    continue;
	ON_BezierCurve span;
	if (!curve.ConvertSpanToBezier(i, span))
	    return 0.0;
	ON_3dPoint previous;
	double step = 0.0, low = std::numeric_limits<double>::max(), high = 0.0;
	for (int j = 0; j < span.CVCount(); ++j) {
	    ON_3dPoint p;
	    const double weight = span.Weight(j);
	    if (!(weight > 0.0) || !std::isfinite(weight) || !span.GetCV(j, p) || !p.IsValid())
		return 0.0;
	    if (j)
		step = std::max(step, p.DistanceTo(previous));
	    previous = p;
	    low = std::min(low, weight);
	    high = std::max(high, weight);
	}
	const double ratio = high / low;
	speed = std::max(speed, step * span.Degree() * ratio * ratio / width);
    }
    return speed;
}


// A NURBS form of a revolution can cover the same points at
// different angles. Bound speed in the original parameters.
inline double
winding_revolution_bound(const ON_RevSurface &surface, const ON_BoundingBox &bounds,
    const ON_2dVector &change)
{
    const auto *profile = ON_NurbsCurve::Cast(surface.m_curve);
    ON_3dVector axis = surface.m_axis.Direction();
    if (!profile || !axis.Unitize() || !surface.m_t.IsIncreasing() ||
	!surface.m_angle.IsIncreasing())
	return 0.0;
    for (int d : {0, 1})
	if (!surface.Domain(d).Includes(ON_Interval(bounds.m_min[d], bounds.m_max[d])))
	    return 0.0;

    // With positive weights the largest control radius bounds
    // the distance to the axis over the complete meridian.
    double radius = 0.0;
    for (int i = 0; i < profile->CVCount(); ++i) {
	ON_3dPoint point;
	if (!(profile->Weight(i) > 0.0) || !profile->GetCV(i, point) || !point.IsValid())
	    return 0.0;
	radius = std::max(radius, ON_CrossProduct(point - surface.m_axis.from, axis).Length());
    }
    const double speed = boolean_meridian_speed_bound(*profile);
    if (!(speed > 0.0))
	return 0.0;
    const double angular = radius * surface.m_angle.Length() / surface.m_t.Length();
    const int turn = surface.m_bTransposed ? 1 : 0;
    const double bound = speed * std::fabs(change[1 - turn]) + angular * std::fabs(change[turn]);
    const double upper = std::nextafter(bound, std::numeric_limits<double>::infinity());
    return std::isfinite(upper) ? upper : 0.0;
}


// Exact weight equality is required for the bilinear formulas. A
// geometric epsilon on weights changes meaning under projective scaling.
// The bilinear derivatives are affine in the opposite coordinate. Their
// norms attain their bounds at the ends of the chart rectangle.
inline double
winding_chart_lipschitz(const ON_Surface &surface, const ON_BoundingBox &bounds)
{
    if (!bounds.IsValid())
	return 0.0;
    if (const auto *plane = ON_PlaneSurface::Cast(&surface)) {
	AffinePlanarSurface mapping;
	if (!affine_planar_surface_mapping(plane, mapping))
	    return 0.0;
	return mapping.m_u_direction.Length() / mapping.m_u_domain.Length() +
	       mapping.m_v_direction.Length() / mapping.m_v_domain.Length();
    }
    if (const auto *rev = ON_RevSurface::Cast(&surface))
	return winding_revolution_bound(*rev, bounds, ON_2dVector(1.0, 1.0));
    const auto *patch = ON_NurbsSurface::Cast(&surface);
    if (!patch || patch->Degree(0) != 1 || patch->Degree(1) != 1 || patch->CVCount(0) != 2 ||
        patch->CVCount(1) != 2)
	return winding_nurbs_lipschitz(surface, bounds);
    ON_3dPoint points[2][2];
    const double weight = patch->Weight(0, 0);
    if (!(weight > 0.0) || !std::isfinite(weight))
	return 0.0;
    for (int i : {0, 1}) {
	for (int j : {0, 1}) {
	    if (std::fpclassify(patch->Weight(i, j) - weight) != FP_ZERO)
		return winding_nurbs_lipschitz(surface, bounds);
	    if (!patch->GetCV(i, j, points[i][j]))
		return 0.0;
	}
    }
    const auto u = patch->Domain(0), v = patch->Domain(1);
    if (!u.IsIncreasing() || !v.IsIncreasing())
	return 0.0;
    double du = 0.0, dv = 0.0;
    for (int end : {0, 1}) {
	const double a = u.NormalizedParameterAt(end ? bounds.m_max.x : bounds.m_min.x);
	const double b = v.NormalizedParameterAt(end ? bounds.m_max.y : bounds.m_min.y);
	du = std::max(du,
	    ((1.0 - b) * (points[1][0] - points[0][0]) + b * (points[1][1] - points[0][1])).Length() /
	        u.Length());
	dv = std::max(dv,
	    ((1.0 - a) * (points[0][1] - points[0][0]) + a * (points[1][1] - points[1][0])).Length() /
	        v.Length());
    }
    return du + dv;
}


// The same junction must agree in UV and after lifting. A missing
// speed bound cannot certify a change of coordinates.
inline double
winding_chart_budget(const ON_Surface *surface, const ON_BoundingBox &bounds,
    double uv_limit, double model_limit)
{
    if (!bounds.IsValid())
	return 0.0;
    const double speed = surface ? winding_chart_lipschitz(*surface, bounds) : 1.0;
    if (!(speed > 0.0) || !std::isfinite(speed))
	return 0.0;
    return std::min(uv_limit, model_limit / speed);
}


// Bound the inverse chart metric over the arrangement rectangle.
// A bilinear derivative varies linearly; its largest perturbation
// from the center is bounded by the mixed derivative and half extents.
inline double
winding_chart_inverse_lipschitz(const ON_Surface &surface, const ON_BoundingBox &bounds)
{
    if (!bounds.IsValid())
	return 0.0;
    ON_3dVector mixed = ON_3dVector::ZeroVector;
    if (!ON_PlaneSurface::Cast(&surface)) {
	const auto *patch = ON_NurbsSurface::Cast(&surface);
	if (!patch || patch->Degree(0) != 1 || patch->Degree(1) != 1 || patch->CVCount(0) != 2 ||
	    patch->CVCount(1) != 2)
	    return 0.0;
	ON_3dPoint p[2][2];
	const double weight = patch->Weight(0, 0);
	if (!(weight > 0.0) || !std::isfinite(weight))
	    return 0.0;
	for (int u : {0, 1}) {
	    for (int v : {0, 1}) {
		if (std::fpclassify(weight - patch->Weight(u, v)) != FP_ZERO || !patch->GetCV(u, v, p[u][v]))
		    return 0.0;
	    }
	}
	mixed = ((p[1][1] - p[0][1]) - (p[1][0] - p[0][0])) /
	        (surface.Domain(0).Length() * surface.Domain(1).Length());
    }
    const auto center = bounds.Center();
    ON_3dPoint point;
    ON_3dVector du, dv;
    if (!surface.Ev1Der(center.x, center.y, point, du, dv))
	return 0.0;
    const double frobenius = std::hypot(du.Length(), dv.Length());
    if (!(frobenius > 0.0) || !std::isfinite(frobenius))
	return 0.0;
    const double center_minimum = ON_CrossProduct(du, dv).Length() / frobenius;
    const auto extent = 0.5 * bounds.Diagonal();
    const double variation = mixed.Length() * std::hypot(extent.x, extent.y);
    const double minimum = center_minimum - variation;
    return minimum > 0.0 && std::isfinite(minimum) ? 1.0 / minimum : 0.0;
}

#endif /* LIBBREP_BOOLEAN_CHART_H */
