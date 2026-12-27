/*                     A N A L Y T I C . H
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

#ifndef LIBRT_BREP_ANALYTIC_H
#define LIBRT_BREP_ANALYTIC_H

#include "common.h"

#include <algorithm>
#include <cfloat>

#include "../../../libbrep/analytic_patch.h"
#include "../bezier_scalar.h"

static constexpr int BREP_DIRECT_BEZIER_MAX_ORDER = 16;

namespace brep_analytic {

// Evaluate the active tensor-product span without building an extra copy
// of its control net. A Newton step can cross a knot even within one leaf.
// Use the same one-sided span selection as the original surface.
class SpanEvaluator {
public:
    explicit SpanEvaluator(const ON_Surface *surface) :
	nurbs(ON_NurbsSurface::Cast(surface))
    {
    }

    bool evaluate(const ON_2dPoint &uv, bool derivatives, ON_3dPoint &p,
	ON_3dVector &du, ON_3dVector &dv, int hint[2]) const
    {
	if (!nurbs || nurbs->m_dim != 3 || !nurbs->m_cv)
	    return false;
	const int u = nurbs->m_order[0], v = nurbs->m_order[1];
	// Limit instantiations to common degree pairs that reach Newton.
	// A transposed surface needs the original order of partials.
	if (!nurbs->m_is_rat) {
	    if (u == 4 && v == 4)
		return patch<4, 4, 3>(uv, derivatives, p, du, dv, hint);
	    if (u == 4 && v == 2)
		return patch<4, 2, 3>(uv, derivatives, p, du, dv, hint);
	    if (u == 2 && v == 4)
		return patch<2, 4, 3>(uv, derivatives, p, du, dv, hint);
	    return false;
	}
	if (u == 3 && v == 2)
	    return patch<3, 2, 4>(uv, derivatives, p, du, dv, hint);
	if (u == 2 && v == 3)
	    return patch<2, 3, 4>(uv, derivatives, p, du, dv, hint);
	if (u == 4 && v == 4)
	    return patch<4, 4, 4>(uv, derivatives, p, du, dv, hint);
	if (u == 4 && v == 5)
	    return patch<4, 5, 4>(uv, derivatives, p, du, dv, hint);
	if (u == 5 && v == 4)
	    return patch<5, 4, 4>(uv, derivatives, p, du, dv, hint);
	return false;
    }

    const ON_NurbsSurface *const nurbs;

private:
    template <int Order>
    bool basis(int axis, double t, bool derivatives, double *b, int &span, double &width) const
    {
	const double *knots = nurbs->m_knot[axis];
	const int count = nurbs->m_cv_count[axis];
	if (count < Order || !knots)
	    return false;
	span = count == Order ? 0 : ON_NurbsSpanIndex(Order, count, knots, t, 0, span);
	if (span < 0 || span > count - Order)
	    return false;
	knots += span;
	constexpr int degree = Order - 1;
	const double lo = knots[degree - 1], hi = knots[degree];
	// Differentiation magnifies cancellation on very short spans.
	// Leave both point and derivative evaluation to OpenNURBS there,
	// including its choice of the next span at a shared knot.
	width = hi - lo;
	const double knot_scale = std::max({1.0, fabs(lo), fabs(hi)});
	if (!(width > BREP_INTERSECTION_ROOT_EPSILON * knot_scale && t >= lo && t <= hi))
	    return false;

	// Use the native basis for quartics and non-Bezier spans. A small
	// nonzero knot gap can change the surface, so test exact multiplicity.
	if (degree > 3 || std::fpclassify(knots[0] - lo) != FP_ZERO ||
		std::fpclassify(knots[2 * degree - 1] - hi) != FP_ZERO)
	    return ON_EvaluateNurbsBasis(Order, knots, t, b) &&
		(!derivatives || ON_EvaluateNurbsBasisDerivatives(Order, knots, 1, b));

	const double inverse = 1.0 / width;
	if (!(inverse > 0.0) || !std::isfinite(inverse))
	    return false;
	const double x = (t - lo) * inverse, y = (hi - t) * inverse;
	if constexpr (degree == 1) {
	    b[0] = y;
	    b[1] = x;
	    if (derivatives) {
		b[2] = -inverse;
		b[3] = inverse;
	    }
	} else if constexpr (degree == 2) {
	    b[0] = y * y;
	    b[1] = 2.0 * x * y;
	    b[2] = x * x;
	    if (derivatives) {
		const double scale = degree * inverse;
		b[3] = -scale * y;
		b[4] = scale * (y - x);
		b[5] = scale * x;
	    }
	} else if constexpr (degree == 3) {
	    const double xx = x * x, yy = y * y;
	    b[0] = yy * y;
	    b[1] = 3.0 * yy * x;
	    b[2] = 3.0 * xx * y;
	    b[3] = xx * x;
	    if (derivatives) {
		const double scale = degree * inverse;
		const double xy = 2.0 * x * y;
		b[4] = -scale * yy;
		b[5] = scale * (yy - xy);
		b[6] = scale * (xy - xx);
		b[7] = scale * xx;
	    }
	}
	return true;
    }

    template <int U, int V, int Dim>
    bool patch(const ON_2dPoint &uv, bool derivatives, ON_3dPoint &p,
	ON_3dVector &du, ON_3dVector &dv, int hint[2]) const
    {
	double u[U * U], v[V * V], u_width, v_width;
	if (!basis<U>(0, uv.x, derivatives, u, hint[0], u_width) ||
		!basis<V>(1, uv.y, derivatives, v, hint[1], v_width))
	    return false;
	const int us = nurbs->m_cv_stride[0], vs = nurbs->m_cv_stride[1];
	const double *first = nurbs->CV(hint[0], hint[1]);
	double point[Dim] = {}, a[Dim] = {}, b[Dim] = {};
	for (int i = 0; i < U; ++i) {
	    for (int j = 0; j < V; ++j) {
		const double *cv = first + i * us + j * vs;
		if constexpr (Dim == 4) {
		    if (!(cv[3] > 0.0))
			return false;
		}
		const double weight = u[i] * v[j];
		for (int k = 0; k < Dim; ++k)
		    point[k] += weight * cv[k];
		if (derivatives) {
		    const double wu = u[U + i] * v[j], wv = u[i] * v[V + j];
		    for (int k = 0; k < Dim; ++k) {
			a[k] += wu * cv[k];
			b[k] += wv * cv[k];
		    }
		}
	    }
	}
	if constexpr (Dim == 4) {
	    // Apply the quotient rule to homogeneous coordinates. Keep
	    // nonpositive weights and ill-conditioned divisors on the
	    // general evaluation path.
	    if (!(point[3] > DBL_MIN) || !std::isfinite(point[3]))
		return false;
	    const double reciprocal = 1.0 / point[3];
	    for (int k = 0; k < 3; ++k) {
		point[k] *= reciprocal;
		if (derivatives) {
		    a[k] = (a[k] - point[k] * a[3]) * reciprocal;
		    b[k] = (b[k] - point[k] * b[3]) * reciprocal;
		}
	    }
	}
	p.Set(point[0], point[1], point[2]);
	if (derivatives) {
	    du.Set(a[0], a[1], a[2]);
	    dv.Set(b[0], b[1], b[2]);
	    // A wide parameter interval can still describe a tiny change
	    // in a large model coordinate. Avoid relying on cancellation
	    // of weighted positions for a near-zero tangent.
	    const double limit = BREP_INTERSECTION_ROOT_EPSILON * p.MaximumCoordinate();
	    if (!(du.MaximumCoordinate() * u_width > limit &&
		    dv.MaximumCoordinate() * v_width > limit))
		return false;
	}
	return p.IsValid() && (!derivatives || (du.IsValid() && dv.IsValid()));
    }
};


// Generate candidates only. The caller checks every root on the original
// surface before accepting the set. No shortcut establishes a miss.
struct Leaf {
    const ON_Ray &ray;
    ON_Interval domain[2];
    ON_2dPoint *uv;
    int capacity;
    int count = 0;

    bool add(const ON_2dPoint &point)
    {
	if (!point.IsValid())
	    return false;
	// Near a leaf boundary, preserve the general solver's ownership,
	// including both parameter images of a periodic seam.
	const double guard = BREP_INTERSECTION_ROOT_EPSILON;
	bool boundary = false;
	for (int i = 0; i < 2; ++i) {
	    const double t = domain[i].NormalizedParameterAt(point[i]);
	    if (!std::isfinite(t))
		return false;
	    if (t < -guard || t > 1.0 + guard)
		return true;
	    if (t <= guard || t >= 1.0 - guard)
		boundary = true;
	}
	if (boundary || count >= capacity)
	    return false;
	uv[count++] = point;
	return true;
    }

    // Solve P + u*U + v*V = O + t*D. The parameter axes can be skew,
    // and its parameter domain may differ from the plane extents.
    bool plane(const ON_3dPoint &p, const ON_3dVector &u, const ON_3dVector &v,
	const ON_Interval &du, const ON_Interval &dv)
    {
	const ON_3dVector normal = ON_CrossProduct(u, v);
	const double det = normal * ray.m_dir;
	if (!(fabs(det) > BREP_INTERSECTION_ROOT_EPSILON * normal.Length() * ray.m_dir.Length()))
	    return false;
	const ON_3dVector cross = ON_CrossProduct(ray.m_origin - p, ray.m_dir);
	return add(ON_2dPoint(du.ParameterAt(-(cross * v) / det),
	    dv.ParameterAt((cross * u) / det)));
    }

    bool bilinear(const ON_NurbsSurface &s)
    {
	ON_3dPoint a, b, c, d;
	if (!s.GetCV(0, 0, a) || !s.GetCV(1, 0, b) ||
		!s.GetCV(0, 1, c) || !s.GetCV(1, 1, d))
	    return false;
	const ON_3dVector u = b - a, v = c - a, twist = (d - c) - u;
	const ON_Interval du = s.Domain(0), dv = s.Domain(1);
	if (twist.IsZero() && (d - b - v).IsZero())
	    return plane(a, u, v, du, dv);

	// The line a + x*u + y*(v + x*twist) intersects the ray only
	// when the two lines are coplanar. Eliminate y by a triple product.
	const ON_3dVector p = a - ray.m_origin;
	const ON_3dVector m = ON_CrossProduct(p, ray.m_dir);
	const ON_3dVector n = ON_CrossProduct(u, ray.m_dir);
	double roots[2];
	const int nr = brlcad::simple_quadratic_roots(n * twist,
	    (m * twist) + (n * v), m * v, roots);
	for (int i = 0; i < nr; ++i) {
	    const double x = roots[i];
	    const ON_3dVector ruling = v + x * twist;
	    const ON_3dVector across = ON_CrossProduct(ruling, ray.m_dir);
	    const double norm = across * across;
	    if (!(norm > DBL_MIN))
		return false;
	    const double y = -((m + x * n) * across) / norm;
	    if (!add(ON_2dPoint(du.ParameterAt(x), dv.ParameterAt(y))))
		return false;
	}
	return nr > 0;
    }

    bool revolution(const ON_RevSurface &s)
    {
	const auto *line = ON_LineCurve::Cast(s.m_curve);
	if (!line || !s.m_t.IsIncreasing() || !s.m_angle.IsIncreasing() ||
		s.m_angle.Length() > ON_2PI)
	    return false;
	const ON_3dVector axis = s.m_axis.Tangent();
	const ON_3dVector step = line->m_line.to - line->m_line.from;
	const double height = step * axis;
	if (!(fabs(height) > BREP_INTERSECTION_ROOT_EPSILON * step.Length()))
	    return false;
	// Shift the ray near the profile to avoid subtracting large squared
	// distances for a remote origin. Axial height determines the profile
	// fraction f(t). Both radial vectors are then linear in t, even for
	// skew generators. Equate their squared lengths.
	const ON_3dVector dir = ray.m_dir;
	const double length2 = dir * dir;
	if (!(length2 > DBL_MIN))
	    return false;
	const ON_3dVector base = line->m_line.from - s.m_axis.from;
	const ON_3dVector offset = ray.m_origin - line->m_line.from;
	const ON_3dVector closest = offset - ((offset * dir) / length2) * dir;
	const double f0 = (closest * axis) / height, df = (dir * axis) / height;
	const ON_3dVector radial = base - (base * axis) * axis;
	const ON_3dVector slope = step - height * axis;
	const ON_3dVector p = radial + closest - (closest * axis) * axis;
	const ON_3dVector q = dir - (dir * axis) * axis;
	const ON_3dVector a = radial + f0 * slope, b = df * slope;
	double roots[2];
	const int nr = brlcad::simple_quadratic_roots(q*q - b*b,
	    2.0 * (p*q - a*b), p*p - a*a, roots);
	const int sweep = s.m_bTransposed ? 1 : 0;
	const double center = s.m_angle.ParameterAt(
	    s.m_t.NormalizedParameterAt(domain[sweep].Mid()));
	for (int i = 0; i < nr; ++i) {
	    const ON_3dVector from = a + roots[i] * b, to = p + roots[i] * q;
	    if (!(from * from > DBL_MIN) || !(to * to > DBL_MIN))
		return false;
	    const double angle = atan2(axis * ON_CrossProduct(from, to), from * to);
	    const double unwrapped = center + std::remainder(angle - center, ON_2PI);
	    ON_2dPoint point;
	    point[sweep] = s.m_t.ParameterAt(s.m_angle.NormalizedParameterAt(unwrapped));
	    point[1 - sweep] = line->Domain().ParameterAt(f0 + roots[i] * df);
	    if (!add(point))
		return false;
	}
	return nr > 0;
    }

    bool extrusion(const ON_NurbsSurface &s, int ruling)
    {
	const int profile = 1 - ruling;
	const int order = s.Order(profile);
	const ON_Interval interval = domain[profile];
	const double *knots = s.Knot(profile);
	if (!knots || !interval.IsIncreasing() || order < 3 ||
		order > BREP_DIRECT_BEZIER_MAX_ORDER || s.CVCount(profile) < order)
	    return false;
	const int span = ON_NurbsSpanIndex(order, s.CVCount(profile), knots, interval.Min(), 1, 0);
	ON_3dVector step;
	if (!brlcad::surface_translation(s, ruling, span, order, step))
	    return false;
	knots += span;
	if (interval.Min() < knots[order - 2] || interval.Max() > knots[order - 1])
	    return false;
	// The plane containing the ray and parallel to the rulings cuts
	// the profile at exactly the desired parameters.
	ON_3dVector normal = ON_CrossProduct(step, ray.m_dir);
	if (!normal.Unitize())
	    return false;
	double controls[BREP_DIRECT_BEZIER_MAX_ORDER];
	double scale = 1.0;
	for (int i = 0; i < order; ++i) {
	    ON_3dPoint p;
	    if (!s.GetCV(ruling ? span + i : 0, ruling ? 0 : span + i, p))
		return false;
	    const ON_3dVector delta = p - ray.m_origin;
	    controls[i] = delta * normal;
	    scale = std::max(scale, delta.MaximumCoordinate());
	}
	ON_ConvertNurbSpanToBezier(1, order, 1, controls, knots, interval.Min(), interval.Max());
	const double zero = RT_BEZIER_ZERO_SCALE * DBL_EPSILON * scale * order;
	const ON_3dVector across = ON_CrossProduct(ray.m_dir, normal);
	const double denominator = step * across;
	if (!(fabs(denominator) > BREP_INTERSECTION_ROOT_EPSILON *
		step.Length() * across.Length()))
	    return false;
	const auto crossing = [&](double t) {
	    ON_2dPoint point;
	    point[profile] = interval.ParameterAt(t);
	    const ON_Interval extent = s.Domain(ruling);
	    point[ruling] = extent.Min();
	    const ON_3dPoint p = s.PointAt(point.x, point.y);
	    if (!p.IsValid())
		return false;
	    point[ruling] = extent.ParameterAt(((ray.m_origin - p) * across) / denominator);
	    return add(point);
	};
	return crossings(controls, order - 1, zero, ON_Interval(0.0, 1.0), crossing, 0);
    }

    // Bound stack use and defer clusters to the existing multi-seed solve.
    // Never retain a partial set when a sibling interval is uncertain.
    template <typename Crossing>
    static bool crossings(const double *values, int degree, double zero,
	const ON_Interval &interval, const Crossing &crossing, int depth)
    {
	for (int i = 0; i <= degree; ++i)
	    if (!(fabs(values[i]) > zero) || !std::isfinite(values[i]))
		return false;
	const int changes = bezier_sign_changes(values, degree, zero);
	if (!changes)
	    return true;
	double work[BREP_DIRECT_BEZIER_MAX_ORDER];
	if (changes == 1) {
	    const double root = bezier_refine_root(values, degree, 0.0, 1.0,
		values[0], values[degree], zero, work);
	    return crossing(interval.ParameterAt(root));
	}
	// Separate crossings down to 1/256 of a leaf apart on the fast path.
	constexpr int split_limit = 8;
	if (depth >= split_limit)
	    return false;
	double left[BREP_DIRECT_BEZIER_MAX_ORDER], right[BREP_DIRECT_BEZIER_MAX_ORDER];
	bezier_split_scalar(values, degree, left, right, work);
	return crossings(left, degree, zero, ON_Interval(interval.Min(), interval.Mid()),
		crossing, depth + 1) &&
	    crossings(right, degree, zero, ON_Interval(interval.Mid(), interval.Max()),
		crossing, depth + 1);
    }

    bool solve(const ON_Surface &s)
    {
	count = 0;
	if (const auto *plane_surface = ON_PlaneSurface::Cast(&s)) {
	    const ON_Interval x = plane_surface->Extents(0), y = plane_surface->Extents(1);
	    const ON_Plane &frame = plane_surface->m_plane;
	    return plane(frame.PointAt(x.Min(), y.Min()), x.Length() * frame.xaxis,
		y.Length() * frame.yaxis, s.Domain(0), s.Domain(1));
	}
	if (const auto *rev = ON_RevSurface::Cast(&s))
	    return revolution(*rev);
	const auto *n = ON_NurbsSurface::Cast(&s);
	if (!n || n->IsRational())
	    return false;
	const bool u = n->Order(0) == 2 && n->CVCount(0) == 2;
	const bool v = n->Order(1) == 2 && n->CVCount(1) == 2;
	if (u && v)
	    return bilinear(*n);
	return (u || v) && extrusion(*n, u ? 0 : 1);
    }
};

} // namespace brep_analytic

#endif
