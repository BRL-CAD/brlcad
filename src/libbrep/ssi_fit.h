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
#include <limits>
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


// A short final chord can be dominated by the uncertainty in a clipped
// endpoint. Extrapolating its slope over a longer span can turn a trim
// back across the adjoining edge. Use the common tangent and its two
// pullbacks when the surfaces supply a regular transverse intersection.
struct EndTangent {
    ON_3dVector model = ON_3dVector::ZeroVector;
    ON_3dVector first = ON_3dVector::ZeroVector;
    ON_3dVector second = ON_3dVector::ZeroVector;

    void evaluate(const ON_Surface &a, const ON_Surface &b,
	const ON_3dPoint &uv, const ON_3dPoint &st, const ON_3dVector &chord)
    {
	ON_3dPoint q;
	ON_3dVector au, av, bu, bv;
	if (!a.Ev1Der(uv.x, uv.y, q, au, av) || !b.Ev1Der(st.x, st.y, q, bu, bv))
	    return;
	ON_3dVector x = ON_CrossProduct(au, av), y = ON_CrossProduct(bu, bv);
	if (!x.Unitize() || !y.Unitize())
	    return;
	ON_3dVector direction = ON_CrossProduct(x, y);
	if (direction.Length() <= ON_SQRT_EPSILON || !direction.Unitize())
	    return;
	if (direction * chord < 0.0)
	    direction = -direction;

	// Resolve the unit model tangent in the possibly skew chart basis.
	const auto pullback = [&](const ON_3dVector &u, const ON_3dVector &v,
	    const ON_3dVector &normal) {
	    return ON_3dVector(ON_CrossProduct(direction, v) * normal,
		ON_CrossProduct(u, direction) * normal, 0.0) /
		(ON_CrossProduct(u, v) * normal);
	};
	const auto left = pullback(au, av, x), right = pullback(bu, bv, y);
	if (left.IsValid() && right.IsValid()) {
	    model = direction;
	    first = left;
	    second = right;
	}
    }
};


static std::unique_ptr<ON_NurbsCurve>
interpolant(const ON_3dPointArray &p, int dimension,
    const std::vector<double> &t, const std::vector<int> &keep,
    const ON_3dVector &begin_tangent, const ON_3dVector &end_tangent)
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
		const int next = j + step;
		const double interval = t[keep[next]] - t[i];
		// When both ends of one original chord are clamped,
		// degree-elevate that chord. A derivative from the next
		// span would smooth across the very bend we need to keep.
		if (keep[next] == i + step && (next == 0 || next == n - 1 ||
			keep[next] == keep[next + step]))
		    rhs[j] += (p[i + step] - p[i]) / 3.0;
		else if (i == 0 && !begin_tangent.IsZero())
		    rhs[j] += begin_tangent * (interval / 3.0);
		else if (i == last && !end_tangent.IsZero())
		    rhs[j] += end_tangent * (interval / 3.0);
		else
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
fit_in_patch(ON_NurbsCurve &curve, const ON_Surface &surface, bool constrain)
{
    const ON_Interval u = surface.Domain(0), v = surface.Domain(1);
    for (int i = 0; i < curve.CVCount(); ++i) {
	ON_3dPoint p;
	if (!curve.GetCV(i, p))
	    return false;
	if (u.Includes(p.x) && v.Includes(p.y))
	    continue;
	// One-sided derivatives can send a control just past a rim.
	// Constrain interior controls before checking both lifts again.
	if (!constrain || i == 0 || i == curve.CVCount() - 1)
	    return false;
	p.x = std::clamp(p.x, u.Min(), u.Max());
	p.y = std::clamp(p.y, v.Min(), v.Max());
	if (!curve.SetCV(i, p))
	    return false;
    }
    return true;
}


static bool
lifts_agree(const ON_3dPoint &model, const ON_3dPoint &u, const ON_3dPoint &v,
    const ON_Surface &a, const ON_Surface &b, double tolerance)
{
    const ON_3dPoint x = a.PointAt(u.x, u.y), y = b.PointAt(v.x, v.y);
    return model.DistanceTo(x) <= tolerance && model.DistanceTo(y) <= tolerance &&
	x.DistanceTo(y) <= tolerance;
}


static bool
follows_samples(const ON_3dPointArray &points, const std::vector<double> &t,
    const ON_NurbsCurve &model, ON_NurbsCurve &first,
    ON_NurbsCurve &second, const ON_Surface &a, const ON_Surface &b,
    const std::vector<bool> &crossing, double chord_tolerance, double tolerance,
    bool clipped, std::vector<int> *missed)
{
    if (!fit_in_patch(first, a, missed != nullptr) ||
	!fit_in_patch(second, b, missed != nullptr))
	return false;
    const auto coherent = [&](double s, const ON_3dPoint &q) {
	// Triple knots at the first and last interior samples degree-elevate
	// the original end chords. Only those unchanged chords retain the
	// original intersection tolerance. Check the joins at fit precision.
	const bool original = clipped && (s < t[1] || s > t[t.size() - 2]);
	return lifts_agree(q, first.PointAt(s), second.PointAt(s), a, b,
	    original ? chord_tolerance : tolerance);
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
	if (!model.Ev1Der(t[j], p, derivative))
	    return false;
	bool valid = p.DistanceTo(points[j]) <= sample_tolerance && coherent(t[j], p);
	if (valid && j > 0) {
	    const double third = (t[j] - t[j - 1]) / 3.0;
	    const ON_3dVector chord = points[j] - points[j - 1];
	    const ON_3dPoint left = previous + third * velocity;
	    ON_3dVector incoming = derivative;
	    if (crossing[j] && !model.Ev1Der(t[j], p, incoming, -1))
		return false;
	    const ON_3dPoint right = p - third * incoming;
	    const double mid = 0.5 * (t[j - 1] + t[j]);
	    valid = left.DistanceTo(points[j - 1] + chord / 3.0) <= bound &&
		right.DistanceTo(points[j] - chord / 3.0) <= bound &&
		ON_DotProduct(velocity, chord) > 0.0 &&
		ON_DotProduct(right - left, chord) > 0.0 &&
		ON_DotProduct(incoming, chord) > 0.0 && coherent(mid, model.PointAt(mid));
	}
	if (!valid) {
	    if (!missed)
		return false;
	    missed->push_back(j);
	}
	previous = p;
	velocity = derivative;
    }
    return !missed || missed->empty();
}


// Subdivide only spans touching a rejected sample. Once the original
// samples are adjacent, give the failing chord independent tangents at
// each end by repeating those knots. Recheck the entire fit after
// each change since the spline solve also affects neighboring spans.
static bool
refine_grid(std::vector<int> &grid, std::vector<bool> &crossing,
    std::vector<int> &breaks, const std::vector<int> &missed)
{
    auto next = missed.begin();
    std::vector<int> refined{0};
    for (size_t i = 1; i < grid.size(); ++i) {
	const int lo = grid[i - 1], hi = grid[i];
	while (next != missed.end() && *next < lo)
	    ++next;
	if (next != missed.end() && *next <= hi && hi > lo + 1)
	    refined.push_back(lo + (hi - lo) / 2);
	refined.push_back(hi);
    }
    if (refined.size() > grid.size()) {
	grid.swap(refined);
	return true;
    }

    const size_t old_count = breaks.size();
    for (int j : missed) {
	for (int k : {j - 1, j}) {
	    if (k <= 0 || k >= grid.back() || crossing[k])
		continue;
	    crossing[k] = true;
	    breaks.insert(breaks.end(), 3, k);
	}
    }
    if (breaks.size() == old_count)
	return false;
    std::sort(breaks.begin(), breaks.end());
    return true;
}


// Replace all three curves together, or leave the sampled section intact.
// The original points remain the error controls even on later attempts.
static bool
fit(ON_Curve *&curve3d, ON_Curve *&curve_a, ON_Curve *&curve_b,
    const ON_Surface &a, const ON_Surface &b,
    double chord_tolerance, double tolerance)
{
    const auto *line = ON_PolylineCurve::Cast(curve3d);
    const auto *uv = ON_PolylineCurve::Cast(curve_a);
    const auto *st = ON_PolylineCurve::Cast(curve_b);
    if (!line || !uv || !st || line->Domain() != uv->Domain() || line->Domain() != st->Domain())
	return false;

    // A clipped chord can prevent the entire interior from fitting.
    // Its two lifts can then give different crossings on the next cut.
    // For those sections require a useful reduction in spans even
    // below the usual threshold for fitting dense polylines.
    constexpr int dense_spans = 1024;
    constexpr int initial_spans = 8;
    constexpr int minimum_reduction = 4;
    const int count = line->m_pline.Count();
    if (count <= initial_spans * minimum_reduction ||
	count != uv->m_pline.Count() || count != st->m_pline.Count())
	return false;

    const auto &points = line->m_pline;
    const auto off_surface = [&](int i) {
	return !lifts_agree(points[i], uv->m_pline[i], st->m_pline[i], a, b, tolerance);
    };
    const bool clipped = chord_tolerance > tolerance && (off_surface(0) || off_surface(count - 1));
    if (!clipped && count <= dense_spans)
	return false;

    std::vector<bool> crossing(count);
    mark_crossings(a, uv->m_pline, crossing);
    mark_crossings(b, st->m_pline, crossing);
    std::vector<int> breaks;
    int previous = 0;
    for (int j = 1; j < count - 1; ++j) {
	if (!crossing[j])
	    continue;
	// A single chord cannot resolve how the section approaches a
	// surface knot. Preserve the original trace through such corners.
	if (j - previous < 2 || count - 1 - j < 2)
	    return false;
	breaks.insert(breaks.end(), 3, j);
	previous = j;
    }
    // Preserve the directions and both lifted endpoints of a clipped
    // section. The spacing guard above keeps these knots distinct
    // from all chart breaks. Leave ordinary coarse sections intact
    // to avoid moving a grazing cut across a nearby rim.
    if (clipped) {
	crossing[1] = crossing[count - 2] = true;
	breaks.insert(breaks.begin(), 3, 1);
	breaks.insert(breaks.end(), 3, count - 2);
    } else if (chord_tolerance > tolerance && breaks.empty()) {
	return false;
    }

    std::vector<double> t(count);
    for (int j = 1; j < count; ++j) {
	t[j] = t[j - 1] + points[j].DistanceTo(points[j - 1]);
	if (!(t[j] > t[j - 1]) || !std::isfinite(t[j]))
	    return false;
    }

    const ON_Interval domain = line->Domain();
    EndTangent begin, end;
    const auto try_grid = [&](const std::vector<int> &grid, std::vector<int> *missed) {
	std::vector<int> keep;
	std::set_union(grid.begin(), grid.end(), breaks.begin(), breaks.end(),
	    std::back_inserter(keep));
	if (keep.size() < 4 || keep.size() > static_cast<size_t>(count / minimum_reduction))
	    return false;

	auto model = interpolant(points, 3, t, keep, begin.model, end.model);
	auto first = interpolant(uv->m_pline, 2, t, keep, begin.first, end.first);
	auto second = interpolant(st->m_pline, 2, t, keep, begin.second, end.second);
	if (!model || !first || !second)
	    return false;
	if (!follows_samples(points, t, *model, *first, *second, a, b,
		crossing, chord_tolerance, tolerance, clipped, missed))
	    return false;
	for (auto *curve : {model.get(), first.get(), second.get()}) {
	    if (!curve->SetDomain(domain.Min(), domain.Max()) || !curve->IsValid())
		return false;
	}
	delete curve3d;
	delete curve_a;
	delete curve_b;
	curve3d = model.release();
	curve_a = first.release();
	curve_b = second.release();
	return true;
    };

    // Double the knot density so the total number of unknowns grows
    // linearly with the size of the last trial.
    for (int spans = initial_spans; spans < count / minimum_reduction; spans *= 2) {
	std::vector<int> grid{0};
	for (int j = 1; j < spans; ++j) {
	    const int k = std::lower_bound(t.begin(), t.end(),
		    t.back() * (static_cast<double>(j) / spans)) - t.begin();
	    if (k > grid.back() && k < count - 1)
		grid.push_back(k);
	}
	grid.push_back(count - 1);
	if (try_grid(grid, nullptr))
	    return true;
    }

    // A short bend can exhaust a uniform grid long before nearby
    // smooth arcs need another knot. Start from four samples and
    // refine by sample index so even very short chords can be isolated.
    const int last = count - 1;
    begin.evaluate(a, b, uv->m_pline[0], st->m_pline[0], points[1] - points[0]);
    end.evaluate(a, b, uv->m_pline[last], st->m_pline[last], points[last] - points[last - 1]);
    std::vector<int> grid{0, count / 3, static_cast<int>(2LL * count / 3), count - 1};
    std::vector<int> missed;
    // Budget one full bisection path, with one extra round per
    // level for one-sided tangents. New errors can move to a neighbor.
    constexpr int max_rounds = 2 * std::numeric_limits<int>::digits;
    for (int round = 0; round < max_rounds; ++round) {
	missed.clear();
	if (try_grid(grid, &missed))
	    return true;
	if (missed.empty() || !refine_grid(grid, crossing, breaks, missed))
	    break;
    }
    return false;
}

} // namespace ssi_fit

#endif /* LIBBREP_SSI_FIT_H */
