/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_SSI_FIT_H
#define LIBBREP_SSI_FIT_H

#include "common.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <memory>
#include <vector>

#include "brep.h"


namespace ssi_fit {

// A smooth model curve can cross a surface knot where its pullback
// changes derivatives. Keep the actual crossing sample, never a nearby
// point or a point on a trace running along the knot.
static void
mark_crossings(const ON_Surface &surface, const ON_3dPointArray &uv,
    std::vector<bool> &crossing)
{
    for (int dir = 0; dir < 2; ++dir) {
	const int count = surface.SpanCount(dir);
	if (count < 2)
	    continue;
	std::vector<double> spans(count + 1);
	if (!surface.GetSpanVector(dir, spans.data()))
	    continue;
	for (int j = 1; j + 1 < uv.Count(); ++j) {
	    const double value = uv[j][dir];
	    if (std::binary_search(spans.begin() + 1, spans.end() - 1, value) &&
		    (uv[j - 1][dir] - value) * (uv[j + 1][dir] - value) < 0.0)
		crossing[j] = true;
	}
    }
}


// Use a single chord parameter and the same subset of samples for the
// spatial curve and both pullbacks.  A cubic through the selected points
// has one free derivative at either end.  Estimate these on the original
// fine grid, before decimation, by differentiating the local quadratic.
static ON_3dVector
end_derivative(const ON_3dPointArray &p, const std::vector<double> &t,
    int i, int step)
{
    const int j = i + step;
    const int k = j + step;
    const ON_3dVector v = (p[j] - p[i]) / (t[j] - t[i]);
    const ON_3dVector w = (p[k] - p[j]) / (t[k] - t[j]);
    return v + ((t[j] - t[i]) / (t[k] - t[i])) * (v - w);
}


static std::unique_ptr<ON_NurbsCurve>
interpolant(const ON_3dPointArray &p, int dimension,
    const std::vector<double> &t, const std::vector<int> &keep)
{
    constexpr int order = 4;
    const int n = static_cast<int>(keep.size());
    std::unique_ptr<ON_NurbsCurve> curve(new ON_NurbsCurve(dimension, false,
	    order, n + 2));
    // OpenNURBS omits one of the repeated clamping knots at each end.
    for (int j = 0; j < curve->KnotCount(); ++j) {
	const int index = std::min(n - 1, std::max(0, j - 2));
	if (!curve->SetKnot(j, t[keep[index]]))
	    return nullptr;
    }

    // At each simple interior knot only three basis functions contribute.
    // A triple knot separates two clamped cubics. Fix their shared point
    // and use one-sided derivatives for the two neighboring controls.
    std::vector<double> lower(n - 1), diag(n), upper(n - 1);
    std::vector<ON_3dPoint> rhs(n), controls(n);
    const int last = keep.back();
    for (int j = 0; j < n; ++j) {
	const int i = keep[j];
	rhs[j] = p[i];
	const bool start = j == 0 || keep[j - 1] == i;
	const bool end = j == n - 1 || keep[j + 1] == i;
	if (start || end) {
	    diag[j] = 1.0;
	    if (start != end) {
		const int step = start ? 1 : -1;
		const double interval = t[keep[j + step]] - t[i];
		rhs[j] += end_derivative(p, t, i, step) * (interval / 3.0);
	    }
	    continue;
	}
	double basis[order * order];
	if (!ON_EvaluateNurbsBasis(order, curve->Knot() + j, t[i], basis))
	    return nullptr;
	lower[j - 1] = basis[0];
	diag[j] = basis[1];
	upper[j] = basis[2];
    }
    if (ON_SolveTriDiagonal(3, n, lower.data(), diag.data(), upper.data(),
	    &rhs.front().x, &controls.front().x) < 0)
	return nullptr;
    if (!curve->SetCV(0, p[0]) || !curve->SetCV(n + 1, p[last]))
	return nullptr;
    for (int j = 0; j < n; ++j) {
	if (!curve->SetCV(j + 1, controls[j]))
	    return nullptr;
    }
    if (!curve->IsValid())
	return nullptr;
    return curve;
}


// Positive B-spline weights keep each pullback inside the convex hull
// of its controls. Never extrapolate a surface or cross a periodic seam.
static bool
inside_patch(const ON_NurbsCurve &curve, const ON_Surface &surface)
{
    const ON_Interval u = surface.Domain(0), v = surface.Domain(1);
    for (int i = 0; i < curve.CVCount(); ++i) {
	ON_3dPoint p;
	if (!curve.GetCV(i, p) || !u.Includes(p.x) || !v.Includes(p.y))
	    return false;
    }
    return true;
}


static bool
follows_samples(const ON_3dPointArray &points, const std::vector<double> &t,
    const ON_NurbsCurve &model, const ON_NurbsCurve &first,
    const ON_NurbsCurve &second, const ON_Surface &a, const ON_Surface &b,
    const std::vector<bool> &crossing, double chord_tolerance, double tolerance)
{
    if (!inside_patch(first, a) || !inside_patch(second, b))
	return false;
    const auto coherent = [&](double s, const ON_3dPoint &q) {
	const ON_3dPoint u = first.PointAt(s), v = second.PointAt(s);
	const ON_3dPoint x = a.PointAt(u.x, u.y), y = b.PointAt(v.x, v.y);
	return q.DistanceTo(x) <= tolerance && q.DistanceTo(y) <= tolerance &&
	    x.DistanceTo(y) <= tolerance;
    };

    // All knots are original samples. On each original interval the
    // difference from the chord is a single cubic. Bound it everywhere
    // by its four Bezier controls and require forward travel along the
    // chord. Each of the two curves may be one tolerance off the cut.
    const double bound = 2.0 * chord_tolerance;
    // The original samples have a quarter-tolerance allowance in
    // append_ssi_segment. On coarse sections also require the finer fit.
    const double sample_tolerance = std::min(0.25 * chord_tolerance, tolerance);
    ON_3dPoint previous;
    ON_3dVector velocity;
    for (int j = 0; j < points.Count(); ++j) {
	ON_3dPoint p;
	ON_3dVector derivative;
	if (!model.Ev1Der(t[j], p, derivative) ||
		!(p.DistanceTo(points[j]) <= sample_tolerance) || !coherent(t[j], p))
	    return false;
	if (j > 0) {
	    const double third = (t[j] - t[j - 1]) / 3.0;
	    const ON_3dVector chord = points[j] - points[j - 1];
	    const ON_3dPoint left = previous + third * velocity;
	    ON_3dVector incoming = derivative;
	    if (crossing[j] && !model.Ev1Der(t[j], p, incoming, -1))
		return false;
	    const ON_3dPoint right = p - third * incoming;
	    if (!(left.DistanceTo(points[j - 1] + chord / 3.0) <= bound &&
		    right.DistanceTo(points[j] - chord / 3.0) <= bound &&
		    ON_DotProduct(velocity, chord) > 0.0 &&
		    ON_DotProduct(right - left, chord) > 0.0 &&
		    ON_DotProduct(incoming, chord) > 0.0))
		return false;
	    const double mid = 0.5 * (t[j - 1] + t[j]);
	    if (!coherent(mid, model.PointAt(mid)))
		return false;
	}
	previous = p;
	velocity = derivative;
    }
    return true;
}


// Replace all three curves together, or leave the sampled event intact.
// The original points remain the error controls even on later attempts.
static bool
fit(ON_SSX_EVENT &event, const ON_Surface &a, const ON_Surface &b,
    double chord_tolerance, double tolerance)
{
    if (event.m_type != ON_SSX_EVENT::ssx_transverse)
	return false;
    const auto *line = ON_PolylineCurve::Cast(event.m_curve3d);
    const auto *uv = ON_PolylineCurve::Cast(event.m_curveA);
    const auto *st = ON_PolylineCurve::Cast(event.m_curveB);
    if (!line || !uv || !st || line->Domain() != uv->Domain() || line->Domain() != st->Domain())
	return false;

    // Restrict the extra work to dense sections and require a substantial
    // reduction in spans to offset the cost of cubic evaluations.
    constexpr int dense_spans = 1024;
    constexpr int minimum_reduction = 4;
    const int count = line->m_pline.Count();
    if (count <= dense_spans || count != uv->m_pline.Count() ||
	    count != st->m_pline.Count())
	return false;

    std::vector<bool> crossing(count);
    mark_crossings(a, uv->m_pline, crossing);
    mark_crossings(b, st->m_pline, crossing);
    std::vector<int> breaks;
    int previous = 0;
    for (int j = 1; j < count - 1; ++j) {
	if (!crossing[j])
	    continue;
	// Each one-sided derivative needs two samples on its own span.
	if (j - previous < 2 || count - 1 - j < 2)
	    return false;
	breaks.insert(breaks.end(), 3, j);
	previous = j;
    }
    // Keep ordinary coarse sections intact. Moving a grazing cut can
    // displace a clipped endpoint beyond the trim closure tolerance.
    if (chord_tolerance > tolerance && breaks.empty())
	return false;

    const auto &points = line->m_pline;
    std::vector<double> t(count);
    for (int j = 1; j < count; ++j) {
	t[j] = t[j - 1] + points[j].DistanceTo(points[j - 1]);
	if (!(t[j] > t[j - 1]) || !std::isfinite(t[j]))
	    return false;
    }

    const ON_Interval domain = line->Domain();
    // Double the knot density so the total number of unknowns grows
    // linearly with the size of the last trial.
    constexpr int initial_spans = 8;
    for (int spans = initial_spans; spans < count / minimum_reduction; spans *= 2) {
	std::vector<int> grid{0};
	for (int j = 1; j < spans; ++j) {
	    const int k = std::lower_bound(t.begin(), t.end(),
		    t.back() * (static_cast<double>(j) / spans)) - t.begin();
	    if (k > grid.back() && k < count - 1)
		grid.push_back(k);
	}
	grid.push_back(count - 1);
	std::vector<int> keep;
	std::set_union(grid.begin(), grid.end(), breaks.begin(), breaks.end(),
	    std::back_inserter(keep));
	if (keep.size() > static_cast<size_t>(count / minimum_reduction))
	    return false;
	if (keep.size() < 4)
	    continue;

	auto model = interpolant(points, 3, t, keep);
	auto first = interpolant(uv->m_pline, 2, t, keep);
	auto second = interpolant(st->m_pline, 2, t, keep);
	if (!model || !first || !second)
	    return false;
	if (!follows_samples(points, t, *model, *first, *second, a, b,
		crossing, chord_tolerance, tolerance))
	    continue;
	for (auto *curve : {model.get(), first.get(), second.get()}) {
	    if (!curve->SetDomain(domain.Min(), domain.Max()) || !curve->IsValid())
		return false;
	}
	delete event.m_curve3d;
	delete event.m_curveA;
	delete event.m_curveB;
	event.m_curve3d = model.release();
	event.m_curveA = first.release();
	event.m_curveB = second.release();
	return true;
    }
    return false;
}

} // namespace ssi_fit

#endif /* LIBBREP_SSI_FIT_H */
