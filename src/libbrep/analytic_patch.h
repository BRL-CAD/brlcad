/*               A N A L Y T I C _ P A T C H . H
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

#ifndef LIBBREP_ANALYTIC_PATCH_H
#define LIBBREP_ANALYTIC_PATCH_H

#include "common.h"

#include <cmath>
#include <utility>

#include "brep.h"
#include "bn/poly.h"

namespace brlcad {

// A constant translation between the two control rows permits elimination
// of the ruling parameter. During shooting only the active span matters.
inline bool
surface_translation(const ON_NurbsSurface &patch, int dir, int first, int count,
    ON_3dVector &translation)
{
    if (patch.IsRational() || patch.Degree(dir) != 1 || patch.CVCount(dir) != 2 ||
	    first < 0 || count <= 0 || first > patch.CVCount(1 - dir) - count)
	return false;
    for (int i = first; i < first + count; ++i) {
	ON_3dPoint a, b;
	if (!patch.GetCV(dir ? i : 0, dir ? 0 : i, a) ||
		!patch.GetCV(dir ? i : 1, dir ? 1 : i, b))
	    return false;
	if (i == first)
	    translation = b - a;
	else if (!(b - a - translation).IsZero())
	    return false;
    }
    return !translation.IsZero();
}


// On an affine patch the tangent vectors are constant. Subdividing a
// long, narrow parameter rectangle cannot improve the Newton seed. Mere
// planarity is insufficient: a planar chart can fold back over itself.
inline bool
surface_has_affine_chart(const ON_Surface *surface)
{
    if (ON_PlaneSurface::Cast(surface))
	return true;
    const auto *patch = ON_NurbsSurface::Cast(surface);
    if (!patch || patch->IsRational() || patch->CVCount(0) != 2 ||
	    patch->CVCount(1) != 2 || patch->Degree(0) != 1 || patch->Degree(1) != 1)
	return false;

    ON_3dPoint a, b, c, d;
    if (!patch->GetCV(0, 0, a) || !patch->GetCV(1, 0, b) ||
	    !patch->GetCV(0, 1, c) || !patch->GetCV(1, 1, d))
	return false;
    const ON_3dVector du = b - a;
    const ON_3dVector dv = c - a;
    return (d - c - du).IsZero() && (d - b - dv).IsZero() &&
	ON_CrossProduct(du, dv).Length() > ON_ZERO_TOLERANCE;
}


// Only isolated real roots are useful as a shortcut. Leave repeated,
// ill-conditioned and absent roots to the caller's general solver.
inline int
simple_quadratic_roots(double a, double b, double c, double roots[2])
{
    if (!std::isfinite(a) || !std::isfinite(b) || !std::isfinite(c))
	return 0;
    const bool linear = std::fpclassify(a) == FP_ZERO;
    const double disc = std::fma(-4.0 * a, c, b * b);
    const double uncertainty = BREP_INTERSECTION_ROOT_EPSILON *
	BREP_INTERSECTION_ROOT_EPSILON * (b * b + fabs(4.0 * a * c));
    if (!std::isfinite(disc) || !(disc > uncertainty))
	return 0;
    bn_poly_t polynomial = BN_POLY_INIT_ZERO;
    polynomial.dgr = 2;
    polynomial.cf[0] = a;
    polynomial.cf[1] = b;
    polynomial.cf[2] = c;
    bn_complex_t pair[2];
    if (!bn_poly_quadratic_roots(pair, &polynomial))
	return 0;
    for (int i = 0; i < 2; ++i) {
	if (!std::isfinite(pair[i].re) || std::fpclassify(pair[i].im) != FP_ZERO)
	    return 0;
	roots[i] = pair[i].re;
    }
    if (linear)
	return 1;
    return std::fpclassify(roots[0] - roots[1]) == FP_ZERO ? 0 : 2;
}


// On one quadratic span, a coordinate crossing is a zero of X - target*W.
// Restrict to the original proxy interval, including reversed trims. Keep
// the bracketed solver for multiple spans, tangencies and uncertain roots.
inline bool
quadratic_trim_coordinate(const ON_Curve &curve, const ON_Interval &domain,
    int axis, double target, double tolerance, double &other)
{
    const auto *proxy = ON_CurveProxy::Cast(&curve);
    const auto *n = ON_NurbsCurve::Cast(proxy ? proxy->ProxyCurve() : &curve);
    if (!n || n->Order() != 3 || n->CVCount() < 3 || !n->Knot())
	return false;

    double lo = proxy ? proxy->RealCurveParameter(domain.Min()) : domain.Min();
    double hi = proxy ? proxy->RealCurveParameter(domain.Max()) : domain.Max();
    if (lo > hi)
	std::swap(lo, hi);
    if (!std::isfinite(lo) || !std::isfinite(hi) || !(lo < hi))
	return false;
    const int span = ON_NurbsSpanIndex(n->Order(), n->CVCount(), n->Knot(), lo, 1, 0);
    if (span < 0 || span > n->CVCount() - n->Order())
	return false;
    const double *knots = n->Knot() + span;
    if (lo < knots[1] || hi > knots[2])
	return false;
    double values[3];
    for (int i = 0; i < 3; ++i) {
	ON_4dPoint cv;
	if (!n->GetCV(span + i, cv) || !(cv.w > 0.0))
	    return false;
	values[i] = std::fma(-target, cv.w, cv[axis]);
    }
    ON_ConvertNurbSpanToBezier(1, 3, 1, values, knots, lo, hi);
    double roots[2];
    const int count = simple_quadratic_roots(values[0] - 2.0 * values[1] + values[2],
	2.0 * (values[1] - values[0]), values[0], roots);
    double fraction = -1.0;
    for (int i = 0; i < count; ++i) {
	if (roots[i] > 0.0 && roots[i] < 1.0) {
	    if (fraction > 0.0)
		return false;
	    fraction = roots[i];
	}
    }
    if (!(fraction > 0.0))
	return false;
    const double real = ON_Interval(lo, hi).ParameterAt(fraction);
    const double t = proxy ? proxy->ThisCurveParameter(real) : real;
    if (!domain.Includes(t, true))
	return false;
    const ON_3dPoint point = curve.PointAt(t);
    if (!point.IsValid() || !(fabs(point[axis] - target) <= tolerance))
	return false;
    other = point[axis == X ? Y : X];
    return true;
}


} // namespace brlcad

#endif
