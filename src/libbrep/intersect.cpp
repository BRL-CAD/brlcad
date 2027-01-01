/*                  I N T E R S E C T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2013-2026 United States Government as represented by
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
/** @file intersect.cpp
 *
 * Implementation of intersection routines openNURBS left out.
 *
 * Additional documentation can be found in the "NURBS Boolean Evaluation
 * Development Guide" docbook article (bool_eval_development.html).
 */

#include "common.h"

#include <array>
#include <atomic>
#include <assert.h>
#include <vector>
#include <algorithm> // for std::sort
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <type_traits>

#include <Mathematics/BSNumber.h>
#include <Mathematics/UIntegerAP32.h>

#include "vmath.h"

#include "bio.h"
#include "bg/bezier.h"
#include "bu/log.h"
#include "bu/malloc.h"
#include "brep/defines.h"
#include "brep/intersect.h"
#include "brep/pullback.h"
#include "brep/util.h"
#include "debug_plot.h"
#include "brep_except.h"
#include "brep_defines.h"
#include "affine_surface.h"
#include "intersect_matrix.h"
#include "nurbs_overlap.h"
#include "rim_separator.h"
#include "ssi_point_pair.h"
#include "bezier_lift.h"
#include "boolean_caps.h"
#include "boolean_shell.h"
#include "spheroid_bounds.h"


// Whether to output the debug messages about b-rep intersections.
static int DEBUG_BREP_INTERSECT = 0;

class brlcad::IntersectionWorkBudget {
public:
    explicit IntersectionWorkBudget(size_t maximum_candidate_pairs)
	: m_maximum_candidate_pairs(maximum_candidate_pairs),
	  m_candidate_pair_count(0),
	  m_exhausted(false)
    {
    }

    bool ConsumeCandidatePair()
    {
	if (m_exhausted.load()) {
	    return false;
	}

	size_t candidate_pair_count = m_candidate_pair_count.load();
	while (true) {
	    if (candidate_pair_count >= m_maximum_candidate_pairs) {
		m_exhausted.store(true);
		return false;
	    }
	    if (m_candidate_pair_count.compare_exchange_weak(candidate_pair_count,
		    candidate_pair_count + 1)) {
		return true;
	    }
	    if (m_exhausted.load()) {
		return false;
	    }
	}
    }

    void MarkExhausted()
    {
	m_exhausted.store(true);
    }

    bool IsExceeded() const
    {
	return m_exhausted.load();
    }

private:
    const size_t m_maximum_candidate_pairs;
    std::atomic<size_t> m_candidate_pair_count;
    std::atomic<bool> m_exhausted;
};


static thread_local brlcad::IntersectionWorkBudgetHandle intersection_work_budget;
static thread_local unsigned int intersection_call_depth = 0;
static thread_local bool intersection_budget_exhausted = false;


brlcad::IntersectionWorkBudgetHandle
brlcad::CreateIntersectionWorkBudget(size_t maximum_candidate_pairs)
{
    return maximum_candidate_pairs ? IntersectionWorkBudgetHandle(
	new IntersectionWorkBudget(maximum_candidate_pairs)) :
	IntersectionWorkBudgetHandle();
}


brlcad::IntersectionWorkBudgetHandle
brlcad::CurrentIntersectionWorkBudget()
{
    return intersection_work_budget;
}


void
brlcad::SetIntersectionWorkBudget(
    const IntersectionWorkBudgetHandle &work_budget)
{
    intersection_work_budget = work_budget;
    intersection_budget_exhausted = intersection_work_budget &&
	intersection_work_budget->IsExceeded();
}


void
brlcad::ClearIntersectionWorkBudget()
{
    intersection_work_budget.reset();
    intersection_budget_exhausted = false;
}


bool
brlcad::IntersectionWorkBudgetExceeded()
{
    return intersection_work_budget && intersection_work_budget->IsExceeded();
}

// Accumulate the existing local subdivision counts once per solver
// call, including early exits. The optional operation-wide budget
// can be absent or shared with work outside the current face pair.
struct RefinementTrace {
    const size_t &count;
    size_t DebugPlot::*total;

    ~RefinementTrace()
    {
	if (DebugPlot::current)
	    DebugPlot::current->*total += count;
    }
};


class IntersectionBudgetScope {
public:
    IntersectionBudgetScope()
	: m_outermost(intersection_call_depth++ == 0)
    {
	if (m_outermost) {
	    intersection_budget_exhausted = intersection_work_budget &&
		intersection_work_budget->IsExceeded();
	}
    }

    ~IntersectionBudgetScope()
    {
	--intersection_call_depth;
    }

    bool IsBudgetExceeded() const
    {
	return intersection_budget_exhausted ||
	    (intersection_work_budget && intersection_work_budget->IsExceeded());
    }

    bool ConsumeCandidatePair()
    {
	if (IsBudgetExceeded()) {
	    intersection_budget_exhausted = true;
	    return false;
	}
	if (intersection_work_budget &&
	    !intersection_work_budget->ConsumeCandidatePair()) {
	    intersection_budget_exhausted = true;
	    return false;
	}
	return true;
    }

    int BudgetExceededResult()
    {
	intersection_budget_exhausted = true;
	if (intersection_work_budget) {
	    intersection_work_budget->MarkExhausted();
	}
	return m_outermost ? BREP_INTERSECTION_BUDGET_EXCEEDED : 0;
    }

private:
    bool m_outermost;
};

class XEventProxy {
public:
    XEventProxy(ON_X_EVENT::TYPE type);

    void SetAPoint(const ON_3dPoint &pt);
    void SetAPoints(const ON_3dPoint &start, const ON_3dPoint &end);

    void SetBPoint(const ON_3dPoint &pt);
    void SetBPoints(const ON_3dPoint &start, const ON_3dPoint &end);

    void SetAOverlapRange(const ON_Interval &interval);
    void SetAOverlapRange(double start, double end);
    void SetAOverlapRange(double t);
    void SetACurveParameter(double t);

    void SetBOverlapRange(const ON_Interval &interval);
    void SetBOverlapRange(double start, double end);
    void SetBOverlapRange(double t);
    void SetBCurveParameter(double t);
    void SetBSurfaceParameter(double u, double v);
    void SetBSurfaceParameters(double u1, double v1, double u2, double v2);

    ON_X_EVENT Event(void);

private:
    ON_X_EVENT event;
};


XEventProxy::XEventProxy(ON_X_EVENT::TYPE type)
{
    event.m_type = type;
}


void
XEventProxy::SetAPoint(const ON_3dPoint &pt)
{
    event.m_A[0] = event.m_A[1] = pt;
}


void
XEventProxy::SetAPoints(const ON_3dPoint &start, const ON_3dPoint &end)
{
    event.m_A[0] = start;
    event.m_A[1] = end;
}


void
XEventProxy::SetBPoint(const ON_3dPoint &pt)
{
    event.m_B[0] = event.m_B[1] = pt;
}


void
XEventProxy::SetBPoints(const ON_3dPoint &start, const ON_3dPoint &end)
{
    event.m_B[0] = start;
    event.m_B[1] = end;
}


void
XEventProxy::SetAOverlapRange(const ON_Interval &interval)
{
    event.m_a[0] = interval.Min();
    event.m_a[1] = interval.Max();
}


void
XEventProxy::SetAOverlapRange(double start, double end)
{
    SetAOverlapRange(ON_Interval(start, end));
}


void
XEventProxy::SetAOverlapRange(double t)
{
    SetAOverlapRange(t, t);
}


void
XEventProxy::SetACurveParameter(double t)
{
    event.m_a[0] = event.m_a[1] = t;
}


void
XEventProxy::SetBOverlapRange(const ON_Interval &interval)
{
    // The second curve may traverse the overlap in reverse.
    event.m_b[0] = event.m_b[2] = interval[0];
    event.m_b[1] = event.m_b[3] = interval[1];
}


void
XEventProxy::SetBOverlapRange(double start, double end)
{
    SetBOverlapRange(ON_Interval(start, end));
}


void
XEventProxy::SetBOverlapRange(double t)
{
    SetBOverlapRange(t, t);
}


void
XEventProxy::SetBCurveParameter(double t)
{
    event.m_b[0] = event.m_b[1] = t;
}


void
XEventProxy::SetBSurfaceParameters(double u1, double v1, double u2, double v2)
{
    event.m_b[0] = u1;
    event.m_b[1] = v1;
    event.m_b[2] = u2;
    event.m_b[3] = v2;
}


void
XEventProxy::SetBSurfaceParameter(double u, double v)
{
    SetBSurfaceParameters(u, v, u, v);
}


ON_X_EVENT
XEventProxy::Event(void)
{
    return event;
}


ON_Curve *
sub_curve(const ON_Curve *in, double a, double b)
{
    ON_Interval dom = in->Domain();

    if (b < a) {
	std::swap(a, b);
    }

    ON_Curve *min_to_a = NULL, *a_to_max = NULL;
    ON_Curve *a_to_b = NULL, *b_to_max = NULL;

    if (a < dom.m_t[0] || b > dom.m_t[1]) {
	throw InvalidInterval("sub_curve() interval outside curve domain\n");
    }

    // Note that ON_SQRT_EPSILON is the tolerance used inside
    // ON_PolylineCurve::Split() to determine if the split parameter
    // should snap to an end of the domain.
    if (ON_NearZero(a - dom.m_t[0], ON_SQRT_EPSILON)) {
	if (ON_NearZero(dom.m_t[1] - b, ON_SQRT_EPSILON)) {
	    // a == dom.m_t[0] && b == dom.m_t[1]
	    a_to_b = in->Duplicate();
	} else {
	    // a == dom.m_t[0] && b < dom.m_t[1]
	    in->Split(b, a_to_b, b_to_max);
	    delete b_to_max;
	}
	if (!a_to_b) {
	    // dom.m_t[0] == a == b
	    throw InvalidInterval("sub_curve() degenerate interval\n");
	}
	return a_to_b;
    }

    if (ON_NearZero(dom.m_t[1] - b, ON_SQRT_EPSILON)) {
	// a > dom.m_t[0] && b == dom.m_t[1]
	in->Split(a, min_to_a, a_to_b);
	delete min_to_a;

	if (!a_to_b) {
	    // a == b == dom.m_t[1]
	    throw InvalidInterval("sub_curve() degenerate interval\n");
	}
	return a_to_b;
    }

    // a > dom.m_t[0] && b < dom.m_t[1]
    in->Split(a, min_to_a, a_to_max);
    delete min_to_a;

    if (!a_to_max) {
	// a == b == dom.m_t[1]
	throw InvalidInterval("sub_curve() interval is degenerate\n");
    }
    a_to_max->Split(b, a_to_b, b_to_max);
    delete a_to_max;
    delete b_to_max;

    if (!a_to_b) {
	// a == b
	throw InvalidInterval("sub_curve() interval is degenerate\n");
    }
    return a_to_b;
}


ON_Surface *
sub_surface(const ON_Surface *in, int dir, double a, double b)
{
    // approach: call ON_Surface::Split() twice with a and b respectively.
    // [min, max] -> [min, a] & [a, max]
    // [a, max] -> [a, b] & [b, max]

    ON_Interval dom = in->Domain(dir);
    ON_Interval sub(a, b);
    sub.MakeIncreasing();
    if (!sub.Intersection(dom)) {
	return NULL;
    }
    ON_Surface *left = NULL, *right = NULL, *three = NULL;

    in->Split(dir, sub.m_t[0], left, right);
    if (left) {
	delete left;
    }
    left = NULL;
    if (!right) {
	right = in->Duplicate();
    }

    right->Split(dir, sub.m_t[1], left, three);
    if (!left) {
	left = right->Duplicate();
    }

    if (right) {
	delete right;
    }
    if (three) {
	delete three;
    }
    return left;
}


static const ON_Interval
check_domain(const ON_Interval *in, const ON_Interval &domain, const char *name)
{
    // Check the validity of the input domain.
    // Returns the intersection of the input interval and the curve/surface's
    // domain.
    // If the input interval is NULL, just returns the whole domain.

    if (in) {
	if (!in->IsIncreasing()) {
	    bu_log("Bogus %s passed in", name);
	    return domain;
	}
	ON_Interval dom;
	dom.Intersection(*in, domain);
	if (dom.IsEmptyInterval()) {
	    bu_log("%s is disjoint from the whole domain.\n", name);
	} else {
	    return dom;
	}
    }
    return domain;
}


static bool
build_curve_root(const ON_Curve *curve, const ON_Interval *domain, Subcurve &root)
{
    // Build the curve tree root within a given domain

    if (curve == NULL) {
	return false;
    }

    if (domain == NULL || *domain == curve->Domain()) {
	root.m_curve = curve->Duplicate();
	root.m_t = curve->Domain();
    } else {
	// Call sub_curve() to get the curve segment inside the input domain.
	try {
	    root.m_curve = sub_curve(curve, domain->Min(), domain->Max());
	} catch (InvalidInterval &) {
	    root.m_curve = NULL;
	}
	root.m_t = *domain;
    }

    if (root.m_curve) {
	root.SetBBox(root.m_curve->BoundingBox());
	root.m_islinear = root.m_curve->IsLinear();
	return true;
    } else {
	return false;
    }
}


static Subcurve *
get_curve_root(
    const ON_Curve *curve,
    const ON_Interval *domain)
{
    Subcurve *root = new Subcurve;
    if (!build_curve_root(curve, domain, *root)) {
	delete root;
	root = NULL;
    }
    if (root == NULL) {
	throw std::bad_alloc();
    }
    return root;
}


static bool
build_surface_root(const ON_Surface *surf, const ON_Interval *u_domain, const ON_Interval *v_domain, Subsurface &root)
{
    // Build the surface tree root within a given domain

    if (surf == NULL) {
	return false;
    }

    ON_Surface *u_splitted_surf = NULL;
    const ON_Surface *root_surface = surf;

    // First, do u split
    if (u_domain == NULL || *u_domain == surf->Domain(0)) {
	root.m_u = surf->Domain(0);
    } else {
	// Call sub_surface() to get the sub-surface inside the input U domain.
	u_splitted_surf = sub_surface(surf, 0, u_domain->Min(), u_domain->Max());
	root.m_u = *u_domain;
	root_surface = u_splitted_surf;
    }

    if (root_surface == NULL) {
	return false;
    }

    // Then v split
    if (v_domain == NULL || *v_domain == surf->Domain(1)) {
	root.m_surf = root_surface->Duplicate();
	root.m_v = surf->Domain(1);
    } else {
	// Call sub_surface() to get the sub-surface inside the input V domain.
	root.m_surf = sub_surface(root_surface, 1, v_domain->Min(), v_domain->Max());
	root.m_v = *v_domain;
    }
    delete u_splitted_surf;

    if (root.m_surf) {
	if (!root.UpdateBBox()) {
	    vect_t corners_min = VINIT_ZERO;
	    vect_t corners_max = VINIT_ZERO;
	    for (int i = 0; i < 2; ++i) {
		for (int j = 0; j < 2; ++j) {
		    ON_3dPoint corner = root.m_surf->PointAt(root.m_u.m_t[i],
							 root.m_v.m_t[j]);
		    VMINMAX(corners_min, corners_max, corner);
		}
	    }
	    root.SetBBox(ON_BoundingBox(ON_3dPoint(corners_min), ON_3dPoint(corners_max)));
	}
	root.m_isplanar = root.m_surf->IsPlanar();
	return true;
    } else {
	return false;
    }
}


static Subsurface *
get_surface_root(
    const ON_Surface *surf,
    const ON_Interval *u_domain,
    const ON_Interval *v_domain)
{
    Subsurface *root = new Subsurface;
    if (!build_surface_root(surf, u_domain, v_domain, *root)) {
	delete root;
	root = NULL;
    }
    if (root == NULL) {
	throw std::bad_alloc();
    }
    return root;
}


static ON_Curve *
curve_fitting(ON_Curve *in, double fitting_tol = ON_ZERO_TOLERANCE, bool delete_curve = true)
{
    // Fit a *2D* curve into line, arc, ellipse or other conic curves.

    if (in == NULL) {
	return NULL;
    }

    bool changed = false;

    // First, for a polyline, eliminate some unnecessary points (if three
    // neighbor points are collinear, the middle one can be removed)

    ON_3dPointArray points;
    if (in->IsPolyline(&points)) {
	int point_count = points.Count();
	ON_3dPointArray new_points;
	ON_3dPoint start = points[0];
	new_points.Append(start);
	for (int i = 2; i < point_count; i++) {
	    ON_3dVector v1 = points[i - 1] - start;
	    ON_3dVector v2 = points[i] - points[i - 1];
	    if (!ON_NearZero(ON_CrossProduct(v1, v2).Length()) || ON_DotProduct(v1, v2) < -ON_ZERO_TOLERANCE) {
		// start, points[i-1], points[i] are not collinear,
		// or v1 and v2 have opposite directions.
		// No points can be eliminated
		start = points[i - 1];
		new_points.Append(start);
	    }
	}
	new_points.Append(points[point_count - 1]);
	if (new_points.Count() != point_count) {
	    // Some points have been eliminated
	    if (delete_curve) {
		delete in;
	    }
	    in = new ON_PolylineCurve(new_points);
	    changed = true;
	    if (DEBUG_BREP_INTERSECT) {
		bu_log("fitting: %d => %d points.\n", point_count, new_points.Count());
	    }
	}
    }

    // Linear fitting
    if (in->IsLinear(fitting_tol)) {
	ON_LineCurve *linecurve = new ON_LineCurve(in->PointAtStart(), in->PointAtEnd());
	linecurve->ChangeDimension(in->Dimension());
	if (delete_curve || changed) {
	    delete in;
	}
	return linecurve;
    }

    // Conic fitting (ellipse, parabola, hyperbola)
    // Now we only have the ellipse fitting

    // It's only meaningful to fit the curve when it's a complex one
    // For a polyline curve, the number of points should not be less than 10.
    const int fit_minimum_knots = 10;
    int knot_count = in->SpanCount();
    if (knot_count < fit_minimum_knots) {
	return in;
    }

    double *knots = new double [knot_count + 1];
    in->GetSpanVector(knots);

    // Sample 6 points along the curve, and call ON_GetConicEquationThrough6Points().
    double conic[6];
    double sample_pts[12];
    int plotres = in->IsClosed() ? 6 : 5;

    // The sample points should be knots (which are accurate if the curve
    // is a polyline curve).
    for (int i = 0; i < 6; i++) {
	double knot_t = knots[ON_Round((double)i / plotres * knot_count)];
	ON_3dPoint pt3d = in->PointAt(knot_t);
	sample_pts[2 * i] = pt3d.x;
	sample_pts[2 * i + 1] = pt3d.y;
    }

    if (ON_GetConicEquationThrough6Points(2, sample_pts, conic, NULL, NULL, NULL)) {
	// It may be a conic.
	ON_2dPoint ell_center;
	ON_2dVector ell_A, ell_B;
	double ell_a, ell_b;
	// First, fitting an ellipse. It seems that ON_Curve::IsEllipse()
	// doesn't work, so we use conic fitting first. If this is not ideal,
	// an alternative solution is to use least squares fitting on all
	// points.
	if (ON_IsConicEquationAnEllipse(conic, ell_center, ell_A, ell_B, &ell_a, &ell_b)) {
	    // The conic equation is an ellipse. But since we only considered
	    // the 6 sampled points, now we need to check whether all the points
	    // are on the ellipse.

	    ON_Plane ell_plane = ON_Plane(ON_3dPoint(ell_center), ON_3dVector(ell_A), ON_3dVector(ell_B));
	    ON_Ellipse ell(ell_plane, ell_a, ell_b);
	    int i;
	    for (i = 0; i <= knot_count; i++) {
		ON_3dPoint pt = in->PointAt(knots[i]);
		ON_3dPoint ell_pt;
		ell_pt = ell.ClosestPointTo(pt);
		if (ell_pt.DistanceTo(pt) > fitting_tol) {
		    break;
		}
	    }

	    if (i == knot_count + 1) {
		// All points are on the ellipse
		ON_NurbsCurve nurbscurve;
		ell.GetNurbForm(nurbscurve);

		// It may not be a complete ellipse.
		// We find the domain of its parameter.
		// The params of the nurbscurve is between [0, 2*pi]
		double t_min, t_max;
		if (in->IsClosed()) {
		    t_max = ON_PI * 2.0;
		    t_min = 0.0;
		} else {
		    double t_mid;
		    ell.ClosestPointTo(in->PointAtStart(), &t_min);
		    ell.ClosestPointTo(in->PointAtEnd(), &t_max);
		    ell.ClosestPointTo(in->PointAt(knots[knot_count / 2]), &t_mid);
		    if (t_min > t_max) {
			std::swap(t_min, t_max);
		    }
		    if (!ON_Interval(t_min, t_max).Includes(t_mid)) {
			// The arc crosses where t = 0 (2*PI).
			// We make the curve "two rounds" of the ellipse.
			t_min += 2.0 * ON_PI;
			std::swap(t_min, t_max);
			nurbscurve.Append(nurbscurve);
		    }
		}

		delete []knots;
		if (delete_curve || changed) {
		    delete in;
		}

		// The domain of the nurbscurve is [0, 4*pi]
		// t_min \in [0, 2*pi], t_max \in [0, 4*pi]
		return sub_curve(&nurbscurve, t_min, t_max);
	    }
	}
    }

    // We have tried all fittings, but none of them succeed.
    // So we just return the original curve.
    delete []knots;
    return in;
}


/**
 * Point-point intersections (PPI)
 *
 * approach:
 *
 * - Calculate the distance of the two points.
 *
 * - If the distance is within the tolerance, the two points
 *   intersect. The mid-point of them is the intersection point,
 *   and half of the distance is the uncertainty radius.
 */


bool
ON_Intersect(const ON_3dPoint &pointA,
	     const ON_3dPoint &pointB,
	     ON_ClassArray<ON_PX_EVENT> &x,
	     double tol)
{
    if (tol <= 0.0) {
	tol = ON_ZERO_TOLERANCE;
    }

    if (pointA.DistanceTo(pointB) <= tol) {
	ON_PX_EVENT event;
	event.m_type = ON_PX_EVENT::ppx_point;
	event.m_A = pointA;
	event.m_B = pointB;
	event.m_Mid = (pointA + pointB) * 0.5;
	event.m_radius = pointA.DistanceTo(pointB) * 0.5;
	x.Append(event);
	return true;
    }
    return false;
}


/**
 * Point-curve intersections (PCI)
 *
 * approach:
 *
 * - Sub-divide the curve, calculating bounding boxes.
 *
 * - If the bounding box intersects with the point, go deeper until
 *   we reach the maximal depth or the sub-curve is linear.
 *
 * - Use linear approximation to get an estimated intersection point.
 *
 * - Use Newton-Raphson iterations to calculate an accurate intersection
 *   point, with the estimated one as a start.
 */
static bool
newton_pci(double &t, const ON_3dPoint &pointA, const ON_Curve &curveB, double tol)
{
    ON_3dPoint closest_point = curveB.PointAt(t);
    double dist;

    // Use Newton-Raphson method with the starting point from linear
    // approximation.
    // It's similar to point projection (or point inversion, or get
    // closest point on curve). We calculate the root of:
    //       (curve(t) - pointA) \dot tangent(t) = 0 (*)
    // Then curve(t) may be the closest point on the curve to pointA.
    //
    // In some cases, the closest point (intersection point) is the
    // endpoints of the curve, it does not satisfy (*), but that's
    // OK because it already comes out with the linear approximation
    // above.

    double last_t = DBL_MAX;
    int iterations = 0;
    while (!ON_NearZero(last_t - t)
	   && iterations++ < PCI_MAX_ITERATIONS) {
	ON_3dVector tangent, s_deriv;
	last_t = t;
	curveB.Ev2Der(t, closest_point, tangent, s_deriv);
	// F = (curve(t) - pointA) \dot curve'(t)
	// F' = (curve(t) - pointA) \dot curve''(t) + curve'(t) \dot curve'(t)
	double F = ON_DotProduct(closest_point - pointA, tangent);
	double derivF = ON_DotProduct(closest_point - pointA, s_deriv) + ON_DotProduct(tangent, tangent);
	if (!ON_NearZero(derivF)) {
	    t -= F / derivF;
	}
    }

    t = std::min(curveB.Domain().Max(), t);
    t = std::max(curveB.Domain().Min(), t);
    closest_point = curveB.PointAt(t);
    dist = closest_point.DistanceTo(pointA);
    return dist <= tol && !std::isnan(t);
}


bool
ON_Intersect(const ON_3dPoint &pointA,
	     const ON_Curve &curveB,
	     ON_ClassArray<ON_PX_EVENT> &x,
	     double tol,
	     const ON_Interval *curveB_domain,
	     Subcurve *treeB)
{
    if (tol <= 0.0) {
	tol = PCI_DEFAULT_TOLERANCE;
    }

    check_domain(curveB_domain, curveB.Domain(), "curveB_domain");

    Subcurve *root = treeB;
    try {
	if (root == NULL) {
	    root = get_curve_root(&curveB, curveB_domain);
	}
    } catch (std::bad_alloc &e) {
	bu_log("%s", e.what());
	return false;
    }

    if (!root->IsPointIn(pointA, tol)) {
	if (treeB == NULL) {
	    delete root;
	}
	return false;
    }

    std::vector<Subcurve *> candidates, next_candidates;
    candidates.push_back(root);

    // find the sub-curves that possibly intersect the point
    for (int i = 0; i < MAX_PCI_DEPTH; i++) {
	next_candidates.clear();
	for (size_t j = 0; j < candidates.size(); j++) {
	    if (candidates[j]->m_islinear) {
		next_candidates.push_back(candidates[j]);
	    } else {
		if (candidates[j]->Split() == 0) {
		    if (candidates[j]->m_children[0]->IsPointIn(pointA, tol)) {
			next_candidates.push_back(candidates[j]->m_children[0]);
		    }
		    if (candidates[j]->m_children[1]->IsPointIn(pointA, tol)) {
			next_candidates.push_back(candidates[j]->m_children[1]);
		    }
		} else {
		    next_candidates.push_back(candidates[j]);
		}
	    }
	}
	candidates = next_candidates;
    }

    for (size_t i = 0; i < candidates.size(); i++) {
	// use linear approximation to get an estimated intersection point
	ON_Line line(candidates[i]->m_curve->PointAtStart(), candidates[i]->m_curve->PointAtEnd());
	double line_t;
	line.ClosestPointTo(pointA, &line_t);

	// make sure line_t belongs to [0, 1]
	CLAMP(line_t, 0.0, 1.0);
	double closest_point_t = candidates[i]->m_t.ParameterAt(line_t);

	// use Newton iterations to get an accurate intersection point
	if (newton_pci(closest_point_t, pointA, curveB, tol)) {
	    ON_PX_EVENT event;
	    event.m_type = ON_PX_EVENT::pcx_point;
	    event.m_A = pointA;
	    event.m_B = curveB.PointAt(closest_point_t);
	    event.m_b[0] = closest_point_t;
	    event.m_Mid = (pointA + event.m_B) * 0.5;
	    event.m_radius = event.m_B.DistanceTo(pointA) * 0.5;
	    x.Append(event);
	    if (treeB == NULL) {
		delete root;
	    }
	    return true;
	}
    }

    // all candidates have no intersection
    if (treeB == NULL) {
	delete root;
    }
    return false;
}


/**
 * Point-surface intersections (PSI)
 *
 * approach:
 *
 * - Sub-divide the surface, calculating bounding boxes.
 *
 * - If the bounding box intersects with the point, go deeper until
 *   we reach the maximal depth or the sub-surface is planar.
 *
 * - Use Newton-Raphson iterations to compute the closest point on
 *   the surface to that point.
 *
 * - If the closest point is within the given tolerance, there is an
 *   intersection.
 */
static bool
newton_psi(double &u, double &v, const ON_3dPoint &pointA, const ON_Surface &surfB, double tol)
{
    ON_3dPoint closest_point = surfB.PointAt(u, v);
    double dist;

    // Use Newton-Raphson method to get an accurate point of PSI.
    // We actually calculate the closest point on the surface to that point.
    //       (surface(u, v) - pointA) \dot deriv_u(u, v) = 0 (1)
    //	     (surface(u, v) - pointA) \dot deriv_v(u, v) = 0 (2)
    // Then surface(u, v) may be the closest point on the surface to pointA.

    double last_u = DBL_MAX * .5, last_v = DBL_MAX * .5;
    int iterations = 0;
    while (fabs(last_u - u) + fabs(last_v - v) > ON_ZERO_TOLERANCE
	   && iterations++ < PSI_MAX_ITERATIONS) {
	ON_3dVector du, dv, duu, duv, dvv;
	last_u = u;
	last_v = v;
	surfB.Ev2Der(u, v, closest_point, du, dv, duu, duv, dvv);
	brep_newton::Matrix<2, 1> f, delta;
	brep_newton::Matrix<2, 2> j;
	// F0 = (surface(u, v) - pointA) \dot du(u, v);
	f[0][0] = ON_DotProduct(closest_point - pointA, du);
	// F1 = (surface(u, v) - pointA) \dot dv(u, v);
	f[1][0] = ON_DotProduct(closest_point - pointA, dv);
	// dF0/du = du(u, v) \dot du(u, v) + (surface(u, v) - pointA) \dot duu(u, v)
	j[0][0] = ON_DotProduct(du, du) + ON_DotProduct(closest_point - pointA, duu);
	// dF0/dv = dv(u, v) \dot du(u, v) + (surface(u, v) - pointA) \dot duv(u, v)
	// dF1/du = du(u, v) \dot dv(u, v) + (surface(u, v) - pointA) \dot dvu(u, v)
	// dF0/dv = dF1/du
	j[0][1] = j[1][0] = ON_DotProduct(du, dv) + ON_DotProduct(closest_point - pointA, duv);
	// dF1/dv = dv(u, v) \dot dv(u, v) + (surface(u, v) - pointA) \dot dvv(u, v)
	j[1][1] = ON_DotProduct(dv, dv) + ON_DotProduct(closest_point - pointA, dvv);

	if (!brep_newton::step(j, f, delta)) {
	    break;
	}
	u -= delta[0][0];
	v -= delta[1][0];
    }

    u = std::min(u, surfB.Domain(0).Max());
    u = std::max(u, surfB.Domain(0).Min());
    v = std::min(v, surfB.Domain(1).Max());
    v = std::max(v, surfB.Domain(1).Min());
    closest_point = surfB.PointAt(u, v);
    dist = closest_point.DistanceTo(pointA);
    return dist <= tol && !std::isnan(u) && !std::isnan(v);
}


bool
ON_Intersect(const ON_3dPoint &pointA,
	     const ON_Surface &surfaceB,
	     ON_ClassArray<ON_PX_EVENT> &x,
	     double tol,
	     const ON_Interval *surfaceB_udomain,
	     const ON_Interval *surfaceB_vdomain,
	     Subsurface *treeB)
{
    if (tol <= 0.0) {
	tol = PCI_DEFAULT_TOLERANCE;
    }

    ON_Interval u_domain, v_domain;
    u_domain = check_domain(surfaceB_udomain, surfaceB.Domain(0), "surfaceB_udomain");
    v_domain = check_domain(surfaceB_vdomain, surfaceB.Domain(1), "surfaceB_vdomain");

    Subsurface *root = treeB;
    try {
	if (root == NULL) {
	    root = get_surface_root(&surfaceB, &u_domain, &v_domain);
	}
    } catch (std::bad_alloc &e) {
	bu_log("%s", e.what());
	return false;
    }

    if (!root->IsPointIn(pointA, tol)) {
	if (treeB == NULL) {
	    delete root;
	}
	return false;
    }

    std::vector<Subsurface *> candidates, next_candidates;
    candidates.push_back(root);

    // find the sub-surfaces that possibly intersect the point
    for (int i = 0; i < MAX_PSI_DEPTH; i++) {
	next_candidates.clear();
	for (size_t j = 0; j < candidates.size(); j++) {
	    if (candidates[j]->m_isplanar) {
		next_candidates.push_back(candidates[j]);
	    } else {
		if (candidates[j]->Split() == 0) {
		    for (int k = 0; k < 4; k++) {
			if (candidates[j]->m_children[k] && candidates[j]->m_children[k]->IsPointIn(pointA, tol)) {
			    next_candidates.push_back(candidates[j]->m_children[k]);
			}
		    }
		} else {
		    next_candidates.push_back(candidates[j]);
		}
	    }
	}
	candidates = next_candidates;
    }

    for (size_t i = 0; i < candidates.size(); i++) {
	// Use the mid point of the bounding box as the starting point,
	// and use Newton iterations to get an accurate intersection.
	double u = candidates[i]->m_u.Mid(), v = candidates[i]->m_v.Mid();
	if (newton_psi(u, v, pointA, surfaceB, tol)) {
	    ON_PX_EVENT event;
	    event.m_type = ON_PX_EVENT::psx_point;
	    event.m_A = pointA;
	    event.m_B = surfaceB.PointAt(u, v);
	    event.m_b[0] = u;
	    event.m_b[1] = v;
	    event.m_Mid = (pointA + event.m_B) * 0.5;
	    event.m_radius = event.m_B.DistanceTo(pointA) * 0.5;
	    x.Append(event);
	    if (treeB == NULL) {
		delete root;
	    }
	    return true;
	}
    }

    // all candidates have no intersection
    if (treeB == NULL) {
	delete root;
    }
    return false;
}


/**
 * Curve-curve intersection (CCI)
 *
 * approach:
 *
 * - Sub-divide the curves and calculate their bounding boxes.
 *
 * - Calculate the intersection of the bounding boxes, and go deeper if
 *   they intersect, until we reach the maximal depth or they are linear.
 *
 * - Use Newton-Raphson iterations to calculate an accurate intersection
 *   point.
 *
 * - Detect overlaps, eliminate duplications, and merge the continuous
 *   overlap events.
 */

static void
newton_cci(double &t_a, double &t_b, const ON_Curve *curveA, const ON_Curve *curveB,
    const ON_Interval &part_a, const ON_Interval &part_b, double isect_tol)
{
    // Equations:
    //   x_a(t_a) - x_b(t_b) = 0 (1)
    //   y_a(t_a) - y_b(t_b) = 0 (2)
    //   z_a(t_a) - z_b(t_b) = 0 (3)
    // It's an over-determined system.
    // We use Newton-Raphson iterations to solve two equations of the three,
    // and use the third for checking.
    double last_t_a = DBL_MAX * .5, last_t_b = DBL_MAX * .5;
    ON_3dPoint pointA = curveA->PointAt(t_a);
    ON_3dPoint pointB = curveB->PointAt(t_b);
    if (pointA.DistanceTo(pointB) < isect_tol) {
	return;
    }

    int iteration = 0;
    while (fabs(last_t_a - t_a) + fabs(last_t_b - t_b) > ON_ZERO_TOLERANCE
	   && iteration++ < CCI_MAX_ITERATIONS) {
	last_t_a = t_a, last_t_b = t_b;
	ON_3dVector derivA, derivB;
	if (!curveA->Ev1Der(t_a, pointA, derivA) || !curveB->Ev1Der(t_b, pointB, derivB))
	    break;
	brep_newton::Matrix<2, 1> delta;
	const auto projected_step = [&](int i, int k) {
	    const brep_newton::Matrix<2, 2> j = {{
		{derivA[i], -derivB[i]}, {derivA[k], -derivB[k]}
	    }};
	    const brep_newton::Matrix<2, 1> f = {{
		{pointA[i] - pointB[i]}, {pointA[k] - pointB[k]}
	    }};
	    return brep_newton::step(j, f, delta);
	};
	using brep_newton::Projection;
	const auto plane = brep_newton::curve_projection({derivA.x, derivA.y, derivA.z},
	    {derivB.x, derivB.y, derivB.z});
	if (plane != Projection::XY && projected_step(plane == Projection::XZ ? 0 : 1, 2)) {
	    // Switching planes can select a different crossing. Only
	    // take a local correction that improves all three coordinates
	    // together. Otherwise keep the original projection order.
	    const double a = t_a - delta[0][0], b = t_b - delta[1][0];
	    ON_3dPoint p, q;
	    if (part_a.Includes(a) && part_b.Includes(b) &&
		curveA->EvPoint(a, p) && curveB->EvPoint(b, q) &&
		p.IsValid() && q.IsValid() && p.DistanceTo(q) < pointA.DistanceTo(pointB)) {
		t_a = a;
		t_b = b;
		continue;
	    }
	}
	if (!projected_step(0, 1) && !projected_step(0, 2) && !projected_step(1, 2))
	    break;
	t_a -= delta[0][0];
	t_b -= delta[1][0];
    }

    // make sure the solution is inside the domains
    t_a = std::min(t_a, curveA->Domain().Max());
    t_a = std::max(t_a, curveA->Domain().Min());
    t_b = std::min(t_b, curveB->Domain().Max());
    t_b = std::max(t_b, curveB->Domain().Min());
}


static int
compare_by_m_a0(const ON_X_EVENT *a, const ON_X_EVENT *b)
{
    if (a->m_a[0] < b->m_a[0]) {
	return -1;
    }
    if (a->m_a[0] > b->m_a[0]) {
	return 1;
    }
    return 0;
}


double
tolerance_2d_from_3d(
    double tol_3d,
    Subcurve *root,
    const ON_Curve *curve,
    const ON_Interval *curve_domain)
{
    double tol_2d = tol_3d;

    double approx_len_3d = root->m_curve->BoundingBox().Diagonal().Length();
    if (!ON_NearZero(approx_len_3d)) {
	const ON_Interval dom = curve_domain ? *curve_domain : curve->Domain();
	double approx_len_2d = dom.Length();

	tol_2d = tol_3d * (approx_len_2d / approx_len_3d);
    }
    return tol_2d;
}


static bool
curve_bounds_within_chord_tolerance(const ON_Curve &curve, const ON_Line &chord,
    double tolerance)
{
    ON_BoundingBox bbox;
    if (!curve.GetTightBoundingBox(bbox))
	bbox = curve.BoundingBox();
    if (!bbox.IsValid() || tolerance < 0.0) {
	return false;
    }

    const ON_3dVector direction = chord.Direction();
    const double direction_length_squared = direction.LengthSquared();
    if (direction_length_squared <= ON_ZERO_TOLERANCE * ON_ZERO_TOLERANCE) {
	return false;
    }

    const double parameter_tolerance = tolerance /
	std::sqrt(direction_length_squared);
    for (int x_index = 0; x_index < 2; ++x_index) {
	for (int y_index = 0; y_index < 2; ++y_index) {
	    for (int z_index = 0; z_index < 2; ++z_index) {
		const ON_3dPoint corner(x_index ? bbox.m_max.x : bbox.m_min.x,
		    y_index ? bbox.m_max.y : bbox.m_min.y,
		    z_index ? bbox.m_max.z : bbox.m_min.z);
		const ON_3dVector offset = corner - chord.from;
		const double parameter = ON_DotProduct(offset, direction) /
		    direction_length_squared;
		if (parameter < -parameter_tolerance ||
		    parameter > 1.0 + parameter_tolerance) {
		    return false;
		}
		const ON_3dPoint closest_point = chord.PointAt(
		    std::max(0.0, std::min(1.0, parameter)));
		if (corner.DistanceTo(closest_point) > tolerance) {
		    return false;
		}
	    }
	}
    }

    return true;
}


static bool
curve_segment_is_within_chord_tolerance(const ON_Curve *curve,
					double first_parameter,
					double second_parameter,
					const ON_Line &chord,
					double tolerance)
{
    ON_Curve *segment = NULL;
    try {
	segment = sub_curve(curve, first_parameter, second_parameter);
    } catch (InvalidInterval &) {
	return false;
    }

    if (!segment) {
	return false;
    }

    const bool within = curve_bounds_within_chord_tolerance(*segment, chord, tolerance);
    delete segment;
    return within;
}


static bool
overlap_candidate_fits_common_chord(const ON_Curve *curveA,
				    double t_a1,
				    double t_a2,
				    const ON_Curve *curveB,
				    double t_b1,
				    double t_b2,
				    const ON_3dPoint &pointA1,
				    const ON_3dPoint &pointA2,
				    double overlap_tol)
{
    // A common chord tube checks complete segment bounds rather than
    // promoting a finite set of point hits to a continuous overlap.
    const ON_Line chord(pointA1, pointA2);
    const double chord_tolerance = overlap_tol * 0.5;
    return curve_segment_is_within_chord_tolerance(curveA, t_a1, t_a2,
	chord, chord_tolerance) &&
	curve_segment_is_within_chord_tolerance(curveB, t_b1, t_b2,
	chord, chord_tolerance);
}


static bool
nurbs_forms_match(const ON_NurbsCurve &curveA, const ON_NurbsCurve &curveB)
{
    // Equal homogeneous control vertices and normalized knots prove the same
    // curve under an affine parameter-domain transformation.
    if (curveA.Degree() != curveB.Degree() ||
	curveA.CVCount() != curveB.CVCount() ||
	curveA.KnotCount() != curveB.KnotCount()) {
	return false;
    }

    const ON_Interval domainA = curveA.Domain();
    const ON_Interval domainB = curveB.Domain();
    if (!domainA.IsIncreasing() || !domainB.IsIncreasing()) {
	return false;
    }

    for (int cv_index = 0; cv_index < curveA.CVCount(); ++cv_index) {
	ON_4dPoint cvA, cvB;
	if (!curveA.GetCV(cv_index, cvA) || !curveB.GetCV(cv_index, cvB) ||
	    cvA != cvB) {
	    return false;
	}
    }

    for (int knot_index = 0; knot_index < curveA.KnotCount();
	 ++knot_index) {
	const double knotA = (curveA.m_knot[knot_index] - domainA.Min()) /
	    domainA.Length();
	const double knotB = (curveB.m_knot[knot_index] - domainB.Min()) /
	    domainB.Length();
	if (!EQUAL(knotA, knotB)) {
	    return false;
	}
    }

    return true;
}


static bool
curves_have_matching_nurbs_forms(const ON_Curve *curveA,
				 const ON_Curve *curveB,
				 bool reverse_second,
				 double certificate_tolerance)
{
    if (curveA == NULL || curveB == NULL) {
	return false;
    }

    ON_Curve *oriented_curveB = curveB->Duplicate();
    if (oriented_curveB == NULL) {
	return false;
    }
    if (reverse_second && !oriented_curveB->Reverse()) {
	delete oriented_curveB;
	return false;
    }

    ON_NurbsCurve nurbsA;
    ON_NurbsCurve nurbsB;
    // A common rational weight scale and an affine parameter change
    // preserve the locus. With a common knot basis, positive control
    // bounds also certify nearby copies without flattening both curves.
    const bool matches = curveA->GetNurbForm(nurbsA) > 0 &&
	oriented_curveB->GetNurbForm(nurbsB) > 0 &&
	(nurbs_forms_match(nurbsA, nurbsB) ||
	 (certificate_tolerance > 0.0 && nurbsA.SetDomain(0.0, 1.0) &&
	  nurbsB.SetDomain(0.0, 1.0) &&
	  coincident_nurbs_range(nurbsA, nurbsB, ON_Interval(0.0, 1.0), certificate_tolerance)));
    delete oriented_curveB;
    return matches;
}


static const int CURVE_EQUIVALENCE_MAXIMUM_SUBDIVISION_DEPTH = MAX_CCI_DEPTH;
static const double CURVE_EQUIVALENCE_CERTIFICATE_TOLERANCE_FRACTION = 0.25;
static const double CURVE_EQUIVALENCE_PARAMETER_TOLERANCE_SCALE = 8.0;


class CurveNurbsForm {
public:
    explicit CurveNurbsForm(const ON_Curve *curve)
	: m_curve(curve),
	  m_nurbs_form(0)
    {
    }

    bool Initialize()
    {
	if (m_curve == NULL) {
	    return false;
	}

	m_nurbs_form = m_curve->GetNurbForm(m_nurbs);
	return (m_nurbs_form == 1 || m_nurbs_form == 2) &&
	    m_nurbs.Domain().IsIncreasing();
    }

    const ON_Curve *Curve() const
    {
	return m_curve;
    }

    bool ClosestCurveParameter(const ON_3dPoint &point,
			       double maximum_distance,
			       const ON_Interval &curve_domain,
			       double &curve_parameter) const
    {
	if (m_curve == NULL || !point.IsValid() || !(maximum_distance > 0.0) ||
	    !curve_domain.IsIncreasing())
	{
	    return false;
	}

	double nurbs_start = 0.0;
	double nurbs_end = 0.0;
	if (!NurbsParameter(curve_domain.Min(), nurbs_start) ||
	    !NurbsParameter(curve_domain.Max(), nurbs_end))
	{
	    return false;
	}

	ON_Interval nurbs_domain(nurbs_start, nurbs_end);
	nurbs_domain.MakeIncreasing();
	if (!nurbs_domain.IsIncreasing() ||
	    !m_nurbs.Domain().Includes(nurbs_domain.Min()) ||
	    !m_nurbs.Domain().Includes(nurbs_domain.Max()))
	{
	    return false;
	}

	double nurbs_parameter = nurbs_domain.Mid();
	if (!ON_NurbsCurve_GetClosestPoint(&nurbs_parameter, &m_nurbs, point,
		maximum_distance, &nurbs_domain) ||
	    !CurveParameter(nurbs_parameter, curve_parameter) ||
	    !curve_domain.Includes(curve_parameter))
	{
	    return false;
	}

	const ON_3dPoint closest_point = m_curve->PointAt(curve_parameter);
	return closest_point.IsValid() &&
	    closest_point.DistanceTo(point) <= maximum_distance;
    }

private:
    bool NurbsParameter(double curve_parameter, double &nurbs_parameter) const
    {
	nurbs_parameter = curve_parameter;
	return m_nurbs_form != 2 ||
	    m_curve->GetNurbFormParameterFromCurveParameter(curve_parameter,
		&nurbs_parameter);
    }

    bool CurveParameter(double nurbs_parameter, double &curve_parameter) const
    {
	curve_parameter = nurbs_parameter;
	return m_nurbs_form != 2 ||
	    m_curve->GetCurveParameterFromNurbFormParameter(nurbs_parameter,
		&curve_parameter);
    }

    const ON_Curve *m_curve;
    ON_NurbsCurve m_nurbs;
    int m_nurbs_form;
};


static double
curve_equivalence_parameter_tolerance(const ON_Interval &domain)
{
    return CURVE_EQUIVALENCE_PARAMETER_TOLERANCE_SCALE *
	ON_ZERO_TOLERANCE * std::max(1.0, fabs(domain.Length()));
}


static bool
curve_equivalence_interval_has_interior(const ON_Interval &interval,
					double parameter,
					double parameter_tolerance)
{
    return interval.IsIncreasing() &&
	parameter > interval.Min() + parameter_tolerance &&
	parameter < interval.Max() - parameter_tolerance;
}


static bool
curve_segment_follows_chord(const ON_Curve *curve, const ON_Interval &interval,
    const ON_Line &chord, double tolerance)
{
    std::unique_ptr<ON_Curve> segment;
    try {
	segment.reset(sub_curve(curve, interval.Min(), interval.Max()));
    } catch (InvalidInterval &) {
	return false;
    }

    ON_NurbsCurve nurbs;
    if (!segment || segment->GetNurbForm(nurbs) <= 0 || !nurbs.IsValid())
	return false;

    const ON_3dVector chord_direction = chord.Direction();
    const double chord_length = chord_direction.Length();
    if (!std::isfinite(chord_length) || chord_length <= tolerance) {
	return false;
    }

    // With positive weights the curve stays inside the convex hull of
    // its controls. Projecting ordered controls onto the chord gives
    // ordered scalar B-spline values as well. A world-aligned box can
    // extend far outside this tube even for an exactly straight line.
    const double roundoff = std::min(tolerance, ON_ZERO_TOLERANCE);
    bool on_chord = true;
    double previous = 0.0;
    for (int i = 0; i < nurbs.CVCount(); ++i) {
	ON_3dPoint control;
	const double weight = nurbs.Weight(i);
	if (!(weight > 0.0) || !std::isfinite(weight) ||
	    !nurbs.GetCV(i, control) || !control.IsValid())
	    return false;

	const double projection = ((control - chord.from) * chord_direction) / chord_length;
	if (!std::isfinite(projection) || (i && projection < previous))
	    return false;
	const double fraction = std::max(0.0, std::min(1.0, projection / chord_length));
	if (control.DistanceTo(chord.PointAt(fraction)) > roundoff)
	    on_chord = false;
	previous = projection;
    }

    // Reserve this shortcut for coincidence to roundoff. Two distinct
    // sides of a shallow wedge can both fit the wider tolerance tube.
    if (on_chord)
	return true;
    return !nurbs.IsRational() && curve_bounds_within_chord_tolerance(*segment, chord, tolerance);
}


static bool
curve_interval_pair_has_equivalence_certificate(
	const ON_Curve *curveA,
	const ON_Interval &intervalA,
	const ON_Curve *curveB,
	const ON_Interval &intervalB,
	double certificate_tolerance)
{
    const ON_3dPoint startA = curveA->PointAt(intervalA.Min());
    const ON_3dPoint endA = curveA->PointAt(intervalA.Max());
    const ON_3dPoint startB = curveB->PointAt(intervalB.Min());
    const ON_3dPoint endB = curveB->PointAt(intervalB.Max());
    if (!startA.IsValid() || !endA.IsValid() || !startB.IsValid() ||
	!endB.IsValid() ||
	startA.DistanceTo(startB) > certificate_tolerance ||
	endA.DistanceTo(endB) > certificate_tolerance)
    {
	return false;
    }

    const ON_Line chord(startA, endA);
    return curve_segment_follows_chord(curveA, intervalA, chord, certificate_tolerance) &&
	curve_segment_follows_chord(curveB, intervalB, chord, certificate_tolerance);
}


static bool
certify_curve_equivalence(const CurveNurbsForm &curveA_form,
			  const ON_Interval &intervalA,
			  const CurveNurbsForm &curveB_form,
			  const ON_Interval &intervalB,
			  double certificate_tolerance,
			  int depth)
{
    const ON_Curve *curveA = curveA_form.Curve();
    const ON_Curve *curveB = curveB_form.Curve();
    if (curveA == NULL || curveB == NULL || !intervalA.IsIncreasing() ||
	!intervalB.IsIncreasing())
    {
	return false;
    }

    if (curve_interval_pair_has_equivalence_certificate(curveA, intervalA,
	    curveB, intervalB, certificate_tolerance))
    {
	return true;
    }
    if (depth >= CURVE_EQUIVALENCE_MAXIMUM_SUBDIVISION_DEPTH) {
	return false;
    }

    const double midpointA = intervalA.Mid();
    const ON_3dPoint pointA = curveA->PointAt(midpointA);
    if (!pointA.IsValid()) {
	return false;
    }

    double midpointB = 0.0;
    if (!curveB_form.ClosestCurveParameter(pointA, certificate_tolerance,
	intervalB, midpointB) ||
	!curve_equivalence_interval_has_interior(intervalB, midpointB,
	    curve_equivalence_parameter_tolerance(intervalB)))
    {
	return false;
    }

    const double unpaired_midpointB = intervalB.Mid();
    const ON_3dPoint unpaired_pointB = curveB->PointAt(unpaired_midpointB);
    double paired_midpointA = 0.0;
    if (!unpaired_pointB.IsValid() ||
	!curveA_form.ClosestCurveParameter(unpaired_pointB,
	    certificate_tolerance, intervalA, paired_midpointA) ||
	!intervalA.Includes(paired_midpointA))
    {
	return false;
    }

    return certify_curve_equivalence(curveA_form,
	ON_Interval(intervalA.Min(), midpointA), curveB_form,
	ON_Interval(intervalB.Min(), midpointB), certificate_tolerance,
	depth + 1) &&
	certify_curve_equivalence(curveA_form,
	ON_Interval(midpointA, intervalA.Max()), curveB_form,
	ON_Interval(midpointB, intervalB.Max()), certificate_tolerance,
	depth + 1);
}


bool
ON_CurvesAreEquivalent(const ON_Curve *curveA,
		       const ON_Curve *curveB,
		       double tolerance,
		       bool reverse_second)
{
    if (curveA == NULL || curveB == NULL || !(tolerance > 0.0) ||
	!std::isfinite(tolerance))
    {
	return false;
    }

    const double certificate_tolerance = tolerance *
	CURVE_EQUIVALENCE_CERTIFICATE_TOLERANCE_FRACTION;
    if (curves_have_matching_nurbs_forms(curveA, curveB, reverse_second,
	    certificate_tolerance)) {
	return true;
    }

    const auto *first = ON_NurbsCurve::Cast(curveA);
    const auto *second = ON_NurbsCurve::Cast(curveB);
    if (first && second && first->IsClosed() &&
	coincident_rim_arc(*first, *second, reverse_second, tolerance))
	return true;

    ON_Curve *oriented_curveB = curveB->Duplicate();
    if (oriented_curveB == NULL) {
	return false;
    }
    if (reverse_second && !oriented_curveB->Reverse()) {
	delete oriented_curveB;
	return false;
    }

    const ON_Interval domainA = curveA->Domain();
    const ON_Interval domainB = oriented_curveB->Domain();
    const ON_3dPoint startA = curveA->PointAt(domainA.Min());
    const ON_3dPoint endA = curveA->PointAt(domainA.Max());
    const ON_3dPoint startB = oriented_curveB->PointAt(domainB.Min());
    const ON_3dPoint endB = oriented_curveB->PointAt(domainB.Max());
    if (!domainA.IsIncreasing() || !domainB.IsIncreasing() ||
	!(certificate_tolerance > 0.0) || !startA.IsValid() || !endA.IsValid() ||
	!startB.IsValid() || !endB.IsValid() ||
	startA.DistanceTo(startB) > certificate_tolerance ||
	endA.DistanceTo(endB) > certificate_tolerance)
    {
	delete oriented_curveB;
	return false;
    }

    CurveNurbsForm curveA_form(curveA);
    CurveNurbsForm curveB_form(oriented_curveB);
    const bool matches = curveA_form.Initialize() && curveB_form.Initialize() &&
	certify_curve_equivalence(curveA_form, domainA, curveB_form, domainB,
	    certificate_tolerance, 0);
    delete oriented_curveB;
    return matches;
}


static bool
curve_segments_have_matching_nurbs_forms(const ON_Curve *curveA,
					  double t_a1,
					  double t_a2,
					  const ON_Curve *curveB,
					  double t_b1,
					  double t_b2)
{
    ON_Curve *segmentA = NULL;
    ON_Curve *segmentB = NULL;
    try {
	segmentA = sub_curve(curveA, t_a1, t_a2);
	segmentB = sub_curve(curveB, t_b1, t_b2);
    } catch (InvalidInterval &) {
	delete segmentA;
	delete segmentB;
	return false;
    }

    if (!segmentA || !segmentB) {
	delete segmentA;
	delete segmentB;
	return false;
    }

	const bool reverse_second = (t_a2 - t_a1) * (t_b2 - t_b1) < 0.0;
	const bool matches = curves_have_matching_nurbs_forms(segmentA, segmentB,
	reverse_second, 0.0);
	delete segmentA;
	delete segmentB;
	return matches;
}


static int
curve_intervals_equivalence_orientation(
    const ON_Curve *curveA,
    const ON_Interval &domainA,
    const ON_Curve *curveB,
    const ON_Interval &domainB,
    double tolerance)
{
    std::unique_ptr<ON_Curve> segmentA;
    std::unique_ptr<ON_Curve> segmentB;
    try {
	segmentA.reset(sub_curve(curveA, domainA.Min(), domainA.Max()));
	segmentB.reset(sub_curve(curveB, domainB.Min(), domainB.Max()));
    } catch (InvalidInterval &) {
	return 0;
    }
    if (!segmentA || !segmentB) {
	return 0;
    }

    if (ON_CurvesAreEquivalent(segmentA.get(), segmentB.get(), tolerance,
	false))
    {
	return 1;
    }
    return ON_CurvesAreEquivalent(segmentA.get(), segmentB.get(), tolerance,
	true) ? -1 : 0;
}


/* An angular parallelism test also admits shallow transverse crossings.
 * Project the finite segments onto each other and check both paired ends.
 * The difference of two linear interpolants is affine, so these distances
 * bound the separation everywhere on the proposed overlap. */
static bool
coincident_line_intervals(const ON_Line &lineA, const ON_Line &lineB,
    double tolerance, ON_Interval &a, ON_Interval &b)
{
    if (!lineA.Direction().IsParallelTo(lineB.Direction()) ||
	!lineA.ClosestPointTo(lineB.from, &a[0]) ||
	!lineA.ClosestPointTo(lineB.to, &a[1]) ||
	!lineB.ClosestPointTo(lineA.from, &b[0]) ||
	!lineB.ClosestPointTo(lineA.to, &b[1]))
	return false;

    // B follows A's orientation and may run backwards.
    a.MakeIncreasing();
    for (int end = 0; end < 2; ++end) {
	CLAMP(a[end], 0.0, 1.0);
	CLAMP(b[end], 0.0, 1.0);
	if (lineA.PointAt(a[end]).DistanceTo(lineB.PointAt(b[end])) > tolerance)
	    return false;
    }
    return true;
}


static bool
intersect_line_segments(const ON_Line &lineA, const ON_Line &lineB,
    double tolerance, double &ta, double &tb, bool whole_segments)
{
    const ON_3dVector a = lineA.Direction();
    const ON_3dVector b = lineB.Direction();
    const bool shallow = a.IsParallelTo(b);
    if (shallow) {
	// At a shallow crossing, subtracting squared dot products in the
	// normal equations can lose the entire determinant.  Project onto
	// the common perpendicular instead, then check the two 3D points.
	const ON_3dVector normal = ON_CrossProduct(a, b);
	const double denominator = normal.LengthSquared();
	if (denominator > 0.0 && std::isfinite(denominator)) {
	    const ON_3dVector delta = lineB.from - lineA.from;
	    ta = ON_DotProduct(ON_CrossProduct(delta, b), normal) / denominator;
	    tb = ON_DotProduct(ON_CrossProduct(delta, a), normal) / denominator;
	    if (ta >= 0.0 && ta <= 1.0 && tb >= 0.0 && tb <= 1.0)
		return lineA.PointAt(ta).DistanceTo(lineB.PointAt(tb)) <= tolerance;
	}
    }

    if (!shallow || !whole_segments)
	return ON_IntersectLineLine(lineA, lineB, &ta, &tb, tolerance, true);

    // When the closest point on either supporting line lies beyond
    // its segment, the minimum is on the boundary of the parameter
    // square. Retrying the ill-conditioned line solve can move a
    // shared endpoint far along both segments.
    double best = std::numeric_limits<double>::infinity();
    const auto consider = [&](double u, double v) {
	const double distance = lineA.PointAt(u).DistanceTo(lineB.PointAt(v));
	if (distance < best) {
	    best = distance;
	    ta = u;
	    tb = v;
	}
    };
    for (double end : {0.0, 1.0}) {
	double t;
	if (lineB.ClosestPointTo(lineA.PointAt(end), &t))
	    consider(end, std::clamp(t, 0.0, 1.0));
	if (lineA.ClosestPointTo(lineB.PointAt(end), &t))
	    consider(std::clamp(t, 0.0, 1.0), end);
    }
    return best <= tolerance;
}


// A different branch can cross the shared arc. A point belongs to
// the overlap only if both parameters fall inside the paired ranges.
static bool
point_in_curve_overlap(const ON_X_EVENT &point, const ON_X_EVENT &overlap,
    double toleranceA, double toleranceB)
{
    const ON_Interval rangeB(overlap.m_b[0], overlap.m_b[1]);
    return point.m_a[0] > overlap.m_a[0] - toleranceA &&
	point.m_a[0] < overlap.m_a[1] + toleranceA &&
	point.m_b[0] > rangeB.Min() - toleranceB &&
	point.m_b[0] < rangeB.Max() + toleranceB;
}


static void
append_curve_overlap(const ON_Curve &first, ON_Interval a,
    const ON_Curve &second, ON_Interval b, ON_SimpleArray<ON_X_EVENT> &events)
{
    // The first parameter always increases. The second records
    // whether the curves traverse the shared interval in reverse.
    if (a.IsDecreasing()) {
	a.Swap();
	b.Swap();
    }
    XEventProxy event(ON_X_EVENT::ccx_overlap);
    event.SetAPoints(first.PointAt(a[0]), first.PointAt(a[1]));
    event.SetBPoints(second.PointAt(b[0]), second.PointAt(b[1]));
    event.SetAOverlapRange(a);
    event.SetBOverlapRange(b);
    events.Append(event.Event());
}


// For a rational quadratic, divide the barycentric coordinates in
// its control triangle by the corresponding weights. Points on the
// conic satisfy y^2 - 4xz = 0. Polarizing gives the mixed terms in
// the Bernstein product of two quadratic polynomials.
static double
conic_form(const ON_3dVector &p, const ON_3dVector &q)
{
    return p.y * q.y - 2.0 * (p.x * q.z + p.z * q.x);
}


static constexpr int PLANAR_CONIC_MAX_SPANS = 4;


// Bound the analytic path to rational quadratic Bezier chains,
// with at most one ellipse in quadrants and no knot insertion.
static bool
planar_conic_chain(const ON_NurbsCurve &curve)
{
    if (curve.Dimension() != 2 || !curve.IsClamped() || !curve.IsRational() || curve.Degree() != 2
        || curve.CVCount() % 2 != 1 || curve.CVCount() > 2 * PLANAR_CONIC_MAX_SPANS + 1)
	return false;
    for (int i = 0; i < curve.CVCount(); i += 2)
	if (curve.KnotMultiplicity(i) != 2)
	    return false;
    return true;
}


struct PlanarConicSpan {
    ON_3dPoint point[3];
    double weight[3];

    bool load(const ON_NurbsCurve &curve, int start)
    {
	for (int i = 0; i < 3; ++i) {
	    weight[i] = curve.Weight(start + i);
	    if (!curve.GetCV(start + i, point[i]) || !point[i].IsValid() ||
		!(weight[i] > 0.0) || !std::isfinite(weight[i]))
		return false;
	}
	const double scale = std::max({weight[0], weight[1], weight[2]});
	for (double &w : weight) {
	    w /= scale;
	    if (w < ON_SQRT_EPSILON)
		return false;
	}
	return true;
    }

    // Only report contacts at shared knots. A strict sign on the
    // open span excludes further intersections, including a second
    // crossing close to a common endpoint.
    bool separated(const PlanarConicSpan &other, double roundoff) const
    {
	const ON_3dVector x = point[1] - point[0], y = point[2] - point[0];
	const double area = ON_CrossProduct(x, y).z;
	if (!(std::fabs(area) > ON_SQRT_EPSILON * std::max(x*x, y*y)))
	    return false;

	ON_3dVector bary[3];
	for (int i = 0; i < 3; ++i) {
	    for (int j = 0; j < 3; ++j) {
		const ON_3dVector a = point[(j + 1) % 3] - other.point[i];
		const ON_3dVector b = point[(j + 2) % 3] - other.point[i];
		bary[i][j] = ON_CrossProduct(a, b).z / (area * weight[j]);
	    }
	    if (!bary[i].IsValid())
		return false;
	}

	const double basis[] = {other.weight[0], 2.0 * other.weight[1], other.weight[2]};
	double coefficient[5] = {};
	for (int i = 0; i < 3; ++i)
	    for (int j = 0; j < 3; ++j)
		coefficient[i+j] += basis[i] * basis[j] * conic_form(bary[i], bary[j]);

	// A common tangent gives two zero coefficients. Reserve
	// roundoff for the coordinate changes and Bernstein products.
	// If every coefficient is small we may have a shared arc.
	constexpr double guard = 256.0 * ON_EPSILON;
	for (double c : coefficient)
	    if (!std::isfinite(c))
		return false;
	// A zero on the extension of the conic is harmless outside
	// the control triangle. All other endpoint zeros must match.
	for (int i : {0, 2}) {
	    if (std::fabs(coefficient[2*i]) > guard)
		continue;
	    const auto &v = bary[i];
	    if (other.point[i].DistanceTo(point[0]) > roundoff &&
		other.point[i].DistanceTo(point[2]) > roundoff &&
		std::min({v.x, v.y, v.z}) >= -guard)
		return false;
	}
	const auto range = std::minmax_element(coefficient, coefficient + 5);
	return (*range.first >= -guard && *range.second > ON_SQRT_EPSILON) ||
	    (*range.second <= guard && *range.first < -ON_SQRT_EPSILON);
    }
};


// Match the native parameter at each joint, including both copies
// of a closed curve's seam. Subdivision can otherwise turn one
// tangency into several short overlaps at modeling tolerance.
static int
conic_knot_contacts(const ON_Curve &first, const ON_Curve &second,
    double tolerance, ON_SimpleArray<ON_X_EVENT> &events)
{
    if (first.Dimension() != 2 || second.Dimension() != 2 ||
	first.Degree() != 2 || second.Degree() != 2)
	return 0;
    const auto chain = [](const ON_Curve &curve, ON_NurbsCurve &storage) -> const ON_NurbsCurve * {
	const auto *c = ON_NurbsCurve::Cast(&curve);
	if (!c && ON_PolyCurve::Cast(&curve) && curve.GetNurbForm(storage) == 1)
	    c = &storage;
	if (!c || !planar_conic_chain(*c) || c->Domain() != curve.Domain())
	    return nullptr;
	return c;
    };
    ON_NurbsCurve left, right;
    const auto *a = chain(first, left);
    const auto *b = a ? chain(second, right) : nullptr;
    if (!b)
	return 0;

    const double scale = std::max({1.0, a->PointAtStart().MaximumCoordinate(),
	b->PointAtStart().MaximumCoordinate(), a->PointAtEnd().MaximumCoordinate(),
	b->PointAtEnd().MaximumCoordinate()});
    const double roundoff = std::min(tolerance, 256.0 * ON_EPSILON * scale);
    std::vector<std::pair<double, double>> pairs;
    for (int i = 0; i < a->CVCount(); i += 2) {
	const double u = a->Knot(i);
	const ON_3dPoint p = first.PointAt(u);
	for (int j = 0; j < b->CVCount(); j += 2) {
	    const double v = b->Knot(j);
	    if (p.DistanceTo(second.PointAt(v)) <= roundoff)
		pairs.emplace_back(u, v);
	}
    }
    if (pairs.empty())
	return 0;

    for (int i = 0; i < a->CVCount() - 1; i += 2) {
	PlanarConicSpan x;
	if (!x.load(*a, i))
	    return 0;
	for (int j = 0; j < b->CVCount() - 1; j += 2) {
	    PlanarConicSpan y;
	    if (!y.load(*b, j) || (!x.separated(y, roundoff) && !y.separated(x, roundoff)))
		return 0;
	}
    }

    for (const auto &pair : pairs) {
	XEventProxy event(ON_X_EVENT::ccx_point);
	event.SetACurveParameter(pair.first);
	event.SetBCurveParameter(pair.second);
	event.SetAPoint(first.PointAt(pair.first));
	event.SetBPoint(second.PointAt(pair.second));
	events.Append(event.Event());
    }
    return static_cast<int>(pairs.size());
}


// A native arc and a rational circle can have different seams and
// speeds. Match the entire spline against a circle with its seam and
// direction before using angular order to split the overlap.
static int
circle_arc_overlap(const ON_Curve &first, const ON_Curve &second,
    double tolerance, ON_SimpleArray<ON_X_EVENT> &events)
{
    const auto *arc = ON_ArcCurve::Cast(&first);
    const bool arc_first = arc != nullptr;
    if (!arc)
	arc = ON_ArcCurve::Cast(&second);
    if (!arc)
	return 0;
    const auto *curve = ON_NurbsCurve::Cast(arc_first ? &second : &first);
    if (!curve || curve->Degree() != 2 || !curve->IsRational() || !curve->IsClosed())
	return 0;

    const double limit = std::min(tolerance, ON_ZERO_TOLERANCE);
    const ON_Interval domain = curve->Domain(), path = arc->Domain();
    const ON_3dPoint seam = curve->PointAtStart();
    ON_Circle circle(arc->m_arc);
    const ON_3dVector normal = circle.Normal();
    double offset;
    if (!circle.ClosestPointTo(seam, &offset) || !circle.Rotate(offset, normal))
	return 0;
    const bool reverse = curve->TangentAt(domain.Min()) * circle.plane.yaxis < 0.0;
    ON_NurbsCurve reference;
    if ((reverse && !circle.Reverse()) || !circle.GetNurbForm(reference) ||
	!reference.SetDomain(domain.Min(), domain.Max()) ||
	!coincident_nurbs_interval(*curve, reference, limit))
	return 0;

    // At a seam use the copy belonging to the interior of the arc.
    // Elsewhere the arc parameter is linear in angle. Map it to
    // the spline's knot parameter before evaluating the endpoints.
    double angle[2];
    ON_Interval range;
    for (int i : {0, 1}) {
	const ON_3dPoint p = arc->PointAt(path[i]);
	if (p.DistanceTo(seam) <= limit) {
	    const int side = reverse ? 1 - i : i;
	    angle[i] = side ? ON_2PI : 0.0;
	    range[i] = domain[side];
	} else {
	    double u;
	    if (!circle.ClosestPointTo(p, &angle[i]) ||
		!circle.GetNurbFormParameterFromRadian(angle[i], &u))
		return 0;
	    range[i] = domain.ParameterAt(u / ON_2PI);
	}
	if (!domain.Includes(range[i]) || !(p.DistanceTo(curve->PointAt(range[i])) <= limit))
	    return 0;
    }

    const double sweep = arc->m_arc.AngleRadians();
    const double delta = reverse ? angle[0] - angle[1] : angle[1] - angle[0];
    const bool crosses = delta <= 0.0;
    if (std::fabs((crosses ? ON_2PI + delta : delta) - sweep) * arc->Radius() > limit)
	return 0;

    const auto append = [&](const ON_Interval &spline, const ON_Interval &native) {
	append_curve_overlap(first, arc_first ? native : spline,
	    second, arc_first ? spline : native, events);
    };
    if (!crosses) {
	append(range, path);
	return 1;
    }

    const double split = path.ParameterAt((reverse ? angle[0] : ON_2PI - angle[0]) / sweep);
    if (!path.Includes(split, true) || !(arc->PointAt(split).DistanceTo(seam) <= limit))
	return 0;
    // As in the subdivision path, report intervals in increasing
    // parameter order on the first curve.
    const ON_Interval parts[] = {{range[0], domain[reverse ? 0 : 1]},
	{domain[reverse ? 1 : 0], range[1]}};
    const ON_Interval spans[] = {{path.Min(), split}, {split, path.Max()}};
    const int initial = arc_first || reverse ? 0 : 1;
    append(parts[initial], spans[initial]);
    append(parts[1 - initial], spans[1 - initial]);
    return 2;
}


// A single Bezier arc can be an entire span of another trim even
// when their knot coordinates differ. Certify that the other spans
// cannot return to the arc before replacing subdivision by one event.
// Project each positive-weight hull onto the chord of the whole path.
// Ordered span endpoints and disjoint open ranges exclude crossings.
static bool
coincident_bezier_span(const ON_NurbsCurve &arc, const ON_NurbsCurve &path,
    double tolerance, ON_Interval &range)
{
    const int degree = arc.Degree();
    if (degree < 2 || degree != path.Degree() || arc.CVCount() != arc.Order() ||
	path.CVCount() <= path.Order() || !arc.IsClamped() || !path.IsClamped())
	return false;

    ON_3dVector axis = path.PointAtEnd() - path.PointAtStart();
    if (!axis.Unitize())
	return false;
    const ON_3dPoint a = arc.PointAtStart(), b = arc.PointAtEnd();
    const double roundoff = std::min(tolerance, ON_ZERO_TOLERANCE);
    ON_Interval match = ON_Interval::EmptyInterval;
    for (int i = 0; i + degree < path.CVCount(); ++i) {
	const ON_Interval d(path.Knot(i + degree - 1), path.Knot(i + degree));
	if (!d.IsIncreasing())
	    continue;
	const ON_3dPoint start = path.PointAt(d.Min()), end = path.PointAt(d.Max());
	if ((end - start) * axis <= tolerance)
	    return false;
	for (int j = i; j <= i + degree; ++j) {
	    ON_3dPoint p;
	    if (!(path.Weight(j) > 0.0) || !path.GetCV(j, p) || !p.IsValid() ||
		(p - start) * axis < -roundoff || (p - end) * axis > roundoff)
		return false;
	}

	const bool forward = start.DistanceTo(a) <= roundoff && end.DistanceTo(b) <= roundoff;
	const bool reverse = start.DistanceTo(b) <= roundoff && end.DistanceTo(a) <= roundoff;
	if (!forward && !reverse)
	    continue;
	ON_NurbsCurve piece(path);
	if (match.IsValid() || !piece.Trim(d) || (reverse && !piece.Reverse()) ||
	    !piece.SetDomain(arc.Domain().Min(), arc.Domain().Max()) ||
	    !coincident_nurbs_interval(arc, piece, roundoff))
	    return false;
	match = forward ? d : ON_Interval(d.Max(), d.Min());
    }
    if (!match.IsValid())
	return false;
    range = match;
    return true;
}


// Trims of a common arc may have unrelated parameters and different
// knots. Strictly ordered controls with positive weights make projection
// onto the chord one-to-one on each curve. Thus any intersection must
// lie in the common projected range. Use projection only to pair spans,
// then bound their separation over each entire rational Bezier piece.
static bool
coincident_ordered_arcs(const ON_NurbsCurve &first, const ON_NurbsCurve &second,
    double tolerance, ON_Interval &rangeA, ON_Interval &rangeB)
{
    if (first.Degree() < 2 || first.Degree() != second.Degree())
	return false;
    const ON_3dPoint origin = first.PointAtStart();
    ON_3dVector axis = first.PointAtEnd() - origin;
    if (!axis.Unitize())
	return false;
    const double roundoff = std::min(tolerance, ON_ZERO_TOLERANCE);
    const auto project = [&](const ON_3dPoint &pt) { return (pt - origin) * axis; };
    const ON_Interval other(project(second.PointAtStart()), project(second.PointAtEnd()));
    ON_Interval common;
    if (!common.Intersection(ON_Interval(0.0, project(first.PointAtEnd())),
	    ON_Interval(other.Min(), other.Max())) ||
	common.Length() <= tolerance)
	return false;

    const bool reverse = other.IsDecreasing();
    ON_NurbsCurve reversed;
    if (reverse) {
	reversed = second;
	if (!reversed.Reverse())
	    return false;
    }
    const ON_NurbsCurve *curves[] = {&first, reverse ? &reversed : &second};
    for (const ON_NurbsCurve *curve : curves)
	if (!ordered_curve_controls(*curve, axis, roundoff))
	    return false;

    // Invert the monotone projection down to adjacent representable
    // parameters. Keep knot values exact at shared span boundaries.
    const auto parameter = [&](const ON_NurbsCurve &curve, ON_Interval d, double target) {
	if (std::fabs(project(curve.PointAt(d.Min())) - target) <= roundoff)
	    return d.Min();
	if (std::fabs(project(curve.PointAt(d.Max())) - target) <= roundoff)
	    return d.Max();
	for (;;) {
	    const double mid = d.Mid();
	    if (!(mid > d.Min() && mid < d.Max()))
		return mid;
	    d[project(curve.PointAt(mid)) < target ? 0 : 1] = mid;
	}
    };

    ON_Interval ranges[2];
    for (int end : {0, 1}) {
	for (int i : {0, 1})
	    ranges[i][end] = parameter(*curves[i], curves[i]->Domain(), common[end]);
	// Inverting the projection across several spans can land one
	// representable value before a shared knot. That would split off
	// an extra interval on just one curve. Recover the knot only
	// when it agrees with the opposite endpoint in all coordinates.
	for (int i : {0, 1}) {
	    const auto &curve = *curves[i];
	    double &t = ranges[i][end];
	    if (!curve.Domain().Includes(t, true) || curve.CVCount() == curve.Order())
		continue;
	    const auto point = curves[1 - i]->PointAt(ranges[1 - i][end]);
	    const auto span = NurbsOverlapSpan(curve, t).domain;
	    for (int side : {0, 1}) {
		if (curve.PointAt(span[side]).DistanceTo(point) <= roundoff) {
		    t = span[side];
		    break;
		}
	    }
	}
	if (first.PointAt(ranges[0][end]).DistanceTo(curves[1]->PointAt(ranges[1][end])) > roundoff)
	    return false;
    }

    if (!ranges[0].IsIncreasing() || !ranges[1].IsIncreasing())
	return false;

    // Advance to the next knot on either curve. Each step compares
    // restrictions of just two spans in the same unit parameter.
    double t[] = {ranges[0].Min(), ranges[1].Min()};
    while (t[0] < ranges[0].Max() && t[1] < ranges[1].Max()) {
	const NurbsOverlapSpan spans[] = {{*curves[0], t[0]}, {*curves[1], t[1]}};
	double limit = common.Max();
	for (const auto &span : spans)
	    limit = std::min(limit, project(span.curve.PointAt(span.domain.Max())));

	ON_NurbsCurve pieces[2];
	for (int i : {0, 1}) {
	    const double next = common.Max() - limit <= roundoff ? ranges[i].Max() :
		parameter(spans[i].curve, spans[i].domain, limit);
	    if (!(next > t[i]) || !spans[i].restrict_to(t[i], next, pieces[i]))
		return false;
	    t[i] = next;
	}
	if (!coincident_nurbs_interval(pieces[0], pieces[1], roundoff))
	    return false;
    }
    if (t[0] < ranges[0].Max() || t[1] < ranges[1].Max())
	return false;
    rangeA = ranges[0];
    rangeB = ranges[1];
    if (reverse)
	rangeB.Set(-rangeB[0], -rangeB[1]);
    return true;
}


// At a shallow crossing many subdivision endpoints can already be
// within tolerance before Newton takes a step. Keep the accurate hit
// if both arcs run together all the way from the sample to that hit.
// A knot, reversal or intervening separation defeats this test.
static bool
sample_follows_crossing(const ON_NurbsCurve &first, const ON_NurbsCurve &second,
    const ON_X_EVENT &sample, const ON_X_EVENT &hit, double tolerance)
{
    ON_3dVector axis = hit.m_A[0] - sample.m_A[0];
    const NurbsOverlapSpan spanA(first, std::min(sample.m_a[0], hit.m_a[0]));
    const NurbsOverlapSpan spanB(second, std::min(sample.m_b[0], hit.m_b[0]));
    ON_NurbsCurve a, b;
    return axis.Unitize() &&
	spanA.restrict_to(sample.m_a[0], hit.m_a[0], a) &&
	spanB.restrict_to(sample.m_b[0], hit.m_b[0], b) &&
	ordered_curve_controls(a, axis, ON_ZERO_TOLERANCE) &&
	ordered_curve_controls(b, axis, ON_ZERO_TOLERANCE) &&
	coincident_nurbs_interval(a, b, tolerance);
}


static double
default_overlap_tolerance(double intersection_tolerance)
{
    return 2.0 * intersection_tolerance;
}


// A diagonal line's box can contain every descendant of a disjoint
// curve or surface. Test its support against the expanded boxes.
// Only use exact lines here. A nearly linear chord can miss a hit.
template <typename Part>
static bool
line_intersects_box(const ON_LineCurve *line, Part *part, double tolerance)
{
    if (!line)
	return true;
    ON_3dPoint lo, hi;
    part->GetBBox(lo, hi);
    return ON_Intersect(ON_BoundingBox(lo, hi), line->m_line, tolerance, NULL);
}


namespace planar_conic_crossings
{
// Outward bounds certify signs for the stored homogeneous controls.
// Uncertain tangencies and shared arcs remain in the subdivision path.
using Scalar = long double;
// Reserve separate eighths of the query tolerance for root localization
// and event residuals; leave the remainder for native curve evaluation.
constexpr Scalar ROOT_ERROR_FRACTION = 0.125L;
struct Interval {
    Scalar value, lo, hi;
    Interval(Scalar v = 0)
        : value(v), lo(v), hi(v)
    {
    }
    Interval(Scalar v, Scalar l, Scalar h)
        : value(v), lo(l), hi(h)
    {
    }
    // One representable step encloses rounding in each elementary operation.
    static Scalar down(Scalar v)
    {
	return std::nextafter(v, -std::numeric_limits<Scalar>::infinity());
    }
    static Scalar up(Scalar v)
    {
	return std::nextafter(v, std::numeric_limits<Scalar>::infinity());
    }
    bool finite() const
    {
	return std::isfinite(value) && std::isfinite(lo) && std::isfinite(hi);
    }
    int sign() const
    {
	return lo > 0 ? 1 : hi < 0 ? -1 : 0;
    }
};


static Interval
operator+(Interval a, Interval b)
{
    return {a.value + b.value, Interval::down(a.lo + b.lo), Interval::up(a.hi + b.hi)};
}


static Interval
operator-(Interval a, Interval b)
{
    return {a.value - b.value, Interval::down(a.lo - b.hi), Interval::up(a.hi - b.lo)};
}


static Interval
operator*(Interval a, Interval b)
{
    const Scalar v[] = {a.lo * b.lo, a.lo * b.hi, a.hi * b.lo, a.hi * b.hi};
    return {a.value * b.value, Interval::down(*std::min_element(v, v + 4)),
        Interval::up(*std::max_element(v, v + 4))};
}


static Interval
operator/(Interval a, Interval b)
{
    if (!b.sign())
	return {
	    0, -std::numeric_limits<Scalar>::infinity(), std::numeric_limits<Scalar>::infinity()};
    return a * Interval(1 / b.value, Interval::down(1 / b.hi), Interval::up(1 / b.lo));
}
using Vector = std::array<Interval, 3>;
using Polynomial = std::array<Interval, 5>;


struct Span {
    Vector h[3];
    ON_Interval domain;
    Scalar weight(int i) const
    {
	return h[i][2].value;
    }
    Scalar x(int i) const
    {
	return h[i][0].value / weight(i);
    }
    Scalar y(int i) const
    {
	return h[i][1].value / weight(i);
    }
};


static bool
spans(const ON_Curve &curve, const ON_Interval &domain, std::vector<Span> &out)
{
    if (const auto *poly = ON_PolyCurve::Cast(&curve)) {
	// Read each segment's stored controls rather than joining and
	// rescaling their weights through GetNurbForm.
	if (poly->Count() > PLANAR_CONIC_MAX_SPANS)
	    return false;
	for (int i = 0; i < poly->Count(); ++i) {
	    ON_Interval native = poly->SegmentDomain(i), mapped;
	    for (int j : {0, 1})
		mapped[j] = domain.ParameterAt(curve.Domain().NormalizedParameterAt(native[j]));
	    if (!poly->SegmentCurve(i) || !spans(*poly->SegmentCurve(i), mapped, out))
		return false;
	}
	return !out.empty();
    }
    const auto *n = ON_NurbsCurve::Cast(&curve);
    if (!n || !planar_conic_chain(*n))
	return false;
    for (int i = 0; i < n->CVCount() - 1; i += 2) {
	if (out.size() >= PLANAR_CONIC_MAX_SPANS)
	    return false;
	Span span;
	for (int j : {0, 1})
	    span.domain[j] = domain == curve.Domain()
	        ? n->Knot(i + 2 * j)
	        : domain.ParameterAt(curve.Domain().NormalizedParameterAt(n->Knot(i + 2 * j)));
	if (!span.domain.IsIncreasing())
	    return false;
	for (int j = 0; j < 3; ++j) {
	    ON_4dPoint cv;
	    if (!n->GetCV(i + j, cv) || !(cv.w > 0) || !cv.IsValid())
		return false;
	    span.h[j] = {{cv.x, cv.y, cv.w}};
	}
	out.push_back(span);
    }
    return !out.empty();
}


using brep_newton::determinant;


static bool
disjoint(const Span &a, const Span &b)
{
    for (int dir : {0, 1}) {
	Interval ar = a.h[0][dir] / a.h[0][2], br = b.h[0][dir] / b.h[0][2];
	for (int i = 1; i < 3; ++i) {
	    Interval av = a.h[i][dir] / a.h[i][2], bv = b.h[i][dir] / b.h[i][2];
	    ar.lo = std::min(ar.lo, av.lo);
	    ar.hi = std::max(ar.hi, av.hi);
	    br.lo = std::min(br.lo, bv.lo);
	    br.hi = std::max(br.hi, bv.hi);
	}
	if (ar.hi < br.lo || br.hi < ar.lo)
	    return true;
    }
    return false;
}


static Scalar
condition(const Span &s)
{
    Scalar ax = s.x(1) - s.x(0), ay = s.y(1) - s.y(0), bx = s.x(2) - s.x(0), by = s.y(2) - s.y(0);
    return std::fabs(ax * by - ay * bx) / std::max(ax * ax + ay * ay, bx * bx + by * by);
}


template <size_t N>
static Interval
evaluate(std::array<Interval, N> p, Interval t)
{
    for (size_t level = N - 1; level > 0; --level)
	for (size_t j = 0; j < level; ++j)
	    p[j] = (Interval(1) - t) * p[j] + t * p[j + 1];
    return p[0];
}


static Vector
point(const Vector (&h)[3], Interval t)
{
    Vector q;
    for (int i = 0; i < 3; ++i)
	q[i] = evaluate<3>({{h[0][i], h[1][i], h[2][i]}}, t);
    return q;
}


static Scalar
value_at(const Polynomial &p, Scalar t)
{
    std::array<Scalar, 5> values;
    for (size_t i = 0; i < p.size(); ++i)
	values[i] = p[i].value;
    for (size_t level = values.size() - 1; level > 0; --level)
	for (size_t i = 0; i < level; ++i)
	    values[i] = (1 - t) * values[i] + t * values[i + 1];
    return values[0];
}


struct Root {
    Scalar lo, hi, parameter;
};


static bool
isolate(Polynomial p, Scalar lo, Scalar hi, std::vector<Root> &out, IntersectionBudgetScope &budget,
    int depth = 0)
{
    if (!budget.ConsumeCandidatePair() || depth > std::numeric_limits<Scalar>::digits)
	return false;
    bool positive = true, negative = true;
    for (auto c : p) {
	if (!c.finite())
	    return false;
	positive = positive && c.sign() > 0;
	negative = negative && c.sign() < 0;
    }
    if (positive || negative)
	return true;
    bool increasing = true, decreasing = true;
    Interval derivative;
    for (int i = 0; i < 4; ++i) {
	Interval d = Interval(4) * (p[i + 1] - p[i]);
	increasing = increasing && d.sign() > 0;
	decreasing = decreasing && d.sign() < 0;
	if (!i)
	    derivative = d;
	else {
	    derivative.lo = std::min(derivative.lo, d.lo);
	    derivative.hi = std::max(derivative.hi, d.hi);
	}
    }
    // A monotone polynomial with opposite endpoint signs has one
    // simple root. Interval Newton retains an enclosure of that root;
    // nominal bisection supplies the event parameter inside it.
    if ((increasing || decreasing) && p[0].sign() * p[4].sign() == -1) {
	Interval root(.5L, 0, 1);
	const int iterations = 2 * std::numeric_limits<Scalar>::digits;
	for (int i = 0; i < iterations; ++i) {
	    if (!budget.ConsumeCandidatePair())
		return false;
	    Scalar mid = (root.lo + root.hi) * .5L;
	    Interval next = Interval(mid) - evaluate(p, Interval(mid)) / derivative;
	    next.lo = std::max(root.lo, next.lo);
	    next.hi = std::min(root.hi, next.hi);
	    if (!next.finite() || !(next.lo <= next.hi))
		return false;
	    if (!(next.lo > root.lo || next.hi < root.hi))
		break;
	    root = next;
	}
	Scalar a = 0, b = 1;
	for (int i = 0; i < iterations; ++i) {
	    Scalar mid = (a + b) * .5L;
	    if (!(mid > a && mid < b))
		break;
	    Scalar v = value_at(p, mid);
	    if (std::fpclassify(v) == FP_ZERO) {
		a = mid;
		b = mid;
		break;
	    }
	    if ((v > 0) == (p[0].value > 0))
		a = mid;
	    else
		b = mid;
	}
	Scalar parameter = (a + b) * .5L;
	if (parameter < root.lo || parameter > root.hi)
	    return false;
	Interval range = Interval(lo) + Interval(hi - lo) * Interval(parameter, root.lo, root.hi);
	out.push_back({range.lo, range.hi, lo + (hi - lo) * parameter});
	return true;
    }
    Polynomial left, right;
    for (int i = 0; i < 5; ++i) {
	left[i] = p[0];
	right[4 - i] = p[4 - i];
	for (int j = 0; j < 4 - i; ++j)
	    p[j] = (p[j] + p[j + 1]) * Interval(.5L);
    }
    Scalar mid = (lo + hi) * .5L;
    if (!(mid > lo && mid < hi))
	return false;
    return isolate(left, lo, mid, out, budget, depth + 1)
        && isolate(right, mid, hi, out, budget, depth + 1);
}


using Dyadic = gte::BSNumber<gte::UIntegerAP32>;

template <typename T>
struct Equation {
    using Control = std::array<T, 3>;
    Control coordinates[3];
    std::array<T, 5> polynomial{};

    static T weight(int i, int j)
    {
	constexpr int basis[] = {1, 2, 1}, binomial[] = {1, 4, 6, 4, 1};
	if constexpr (std::is_same_v<T, Interval>) {
	    return T(basis[i]) * T(basis[j]) / T(binomial[i + j]);
	} else {
	    // The common multiple clears all Bernstein divisors without
	    // introducing a non-dyadic quotient or changing any roots.
	    constexpr int common = 12;
	    return T(basis[i] * basis[j] * (common / binomial[i + j]));
	}
    }

    // Cramer's numerators give homogeneous barycentric coordinates.
    // The determinant's common scale cancels from y^2 - 4xz.
    void build(const Control (&a)[3], const Control (&b)[3], int orientation)
    {
	for (int i = 0; i < 3; ++i) {
	    coordinates[i][0] = determinant(b[i], a[1], a[2]);
	    coordinates[i][1] = determinant(a[0], b[i], a[2]);
	    coordinates[i][2] = determinant(a[0], a[1], b[i]);
	    if (orientation < 0)
		for (auto &v : coordinates[i])
		    v = T(-1) * v;
	}
	for (int i = 0; i < 3; ++i) {
	    const auto &u = coordinates[i];
	    for (int j = 0; j < 3; ++j) {
		const auto &v = coordinates[j];
		polynomial[i + j] = polynomial[i + j] + weight(i, j) *
		    (u[1] * v[1] - T(2) * (u[0] * v[2] + u[2] * v[0]));
	    }
	}
    }
};


// Each homogeneous coordinate triple and the quartic must retain their
// relative scales across the whole span. Normalize each set by a common
// power of two before converting even very large determinants to double.
static Interval
enclose(const Dyadic &value, int exponent)
{
    if (!value.GetSign())
	return Interval(0);
    const double d = static_cast<double>(std::ldexp(value, -exponent));
    // BSNumber rounds to binary64. Take adjacent doubles even on hosts
    // where Scalar has more precision than double.
    constexpr double infinity = std::numeric_limits<double>::infinity();
    return {d, std::nextafter(d, -infinity), std::nextafter(d, infinity)};
}


static bool
exact_equation(const Span &first, const Span &second, Equation<Interval> &result)
{
    // The original span controls are stored doubles. Reconstructing from
    // the translated interval centers would preserve cancellation error.
    Equation<Dyadic>::Control a[3], b[3];
    for (int i = 0; i < 3; ++i)
	for (int j = 0; j < 3; ++j) {
	    a[i][j] = Dyadic(static_cast<double>(first.h[i][j].value));
	    b[i][j] = Dyadic(static_cast<double>(second.h[i][j].value));
	}
    const int orientation = determinant(a[0], a[1], a[2]).GetSign();
    if (!orientation)
	return false;
    Equation<Dyadic> exact;
    exact.build(a, b, orientation);
    if (!exact.polynomial.front().GetSign() || !exact.polynomial.back().GetSign())
	return false;

    const auto max_exponent = [](const auto &values) {
	int exponent = std::numeric_limits<int>::lowest();
	for (const auto &v : values)
	    if (v.GetSign())
		exponent = std::max(exponent, v.GetExponent());
	return exponent;
    };
    const int scale = max_exponent(exact.polynomial);
    for (size_t i = 0; i < exact.polynomial.size(); ++i)
	result.polynomial[i] = enclose(exact.polynomial[i], scale);
    const int frame = std::max({max_exponent(exact.coordinates[0]),
	max_exponent(exact.coordinates[1]), max_exponent(exact.coordinates[2])});
    for (int i = 0; i < 3; ++i)
	for (int j = 0; j < 3; ++j)
	    result.coordinates[i][j] = enclose(exact.coordinates[i][j], frame);
    return true;
}


static bool
solve(const Equation<Interval> &equation, const Span &a, const Span &b, double tolerance,
    std::vector<std::pair<double, double>> &out, IntersectionBudgetScope &budget)
{
    const auto &p = equation.polynomial;
    if (!p[0].sign() || !p[4].sign())
	return false;
    std::vector<Root> roots;
    if (!isolate(p, 0, 1, roots, budget))
	return false;
    for (auto r : roots) {
	Interval t(r.parameter, r.lo, r.hi);
	Vector q = point(equation.coordinates, t);
	if (q[0].hi < 0 || q[1].hi < 0 || q[2].hi < 0)
	    continue;
	if (q[0].lo <= 0 || q[1].lo <= 0 || q[2].lo <= 0)
	    return false;
	Vector h = point(b.h, t);
	Interval px = h[0] / h[2], py = h[1] / h[2];
	if (!px.finite() || !py.finite()
	    || std::hypot(px.hi - px.lo, py.hi - py.lo) > tolerance * ROOT_ERROR_FRACTION)
	    return false;
	Scalar s = q[0].value > q[2].value ? q[1].value / (2 * q[0].value + q[1].value)
	                                   : 2 * q[2].value / (q[1].value + 2 * q[2].value);
	if (!(s > 0 && s < 1))
	    return false;
	out.emplace_back(a.domain.ParameterAt(static_cast<double>(s)),
	    b.domain.ParameterAt(static_cast<double>(r.parameter)));
    }
    return true;
}


static bool
pair(const Span &first, const Span &second, double tolerance,
    std::vector<std::pair<double, double>> &out, IntersectionBudgetScope &budget)
{
    // A common projective translation preserves the conics while
    // keeping large model offsets out of the determinants.
    Span a = first, b = second;
    Scalar x = a.x(0), y = a.y(0);
    for (Span *s : {&a, &b})
	for (auto &h : s->h) {
	    h[0] = h[0] - Interval(x) * h[2];
	    h[1] = h[1] - Interval(y) * h[2];
	}
    Equation<Interval> equation;
    const int orientation = determinant(a.h[0], a.h[1], a.h[2]).sign();
    if (orientation) {
	equation.build(a.h, b.h, orientation);
	const size_t previous = out.size();
	if (solve(equation, a, b, tolerance, out, budget))
	    return true;
	// A later root can be uncertain even after earlier roots passed.
	out.resize(previous);
    }
    return budget.ConsumeCandidatePair() && exact_equation(first, second, equation) &&
	solve(equation, a, b, tolerance, out, budget);
}


// Report certified interior crossings, then retain the public API's
// endpoint proximity contacts. Never merge distinct certified roots.
static int
intersect(const ON_Curve &a, const ON_Curve &b, double tolerance,
    ON_SimpleArray<ON_X_EVENT> &events, IntersectionBudgetScope &budget)
{
    if (a.Dimension() != 2 || b.Dimension() != 2)
	return -1;
    std::vector<Span> as, bs;
    if (!spans(a, a.Domain(), as) || !spans(b, b.Domain(), bs))
	return -1;
    // Event points and native parameters are evaluated in double precision.
    // Decline the shortcut if coordinate roundoff consumes the error budget.
    constexpr Scalar event_roundoff_factor = 16 * ON_EPSILON;
    Scalar coordinate_scale = 1;
    for (const auto *list : {&as, &bs})
	for (const auto &span : *list)
	    for (int i = 0; i < 3; ++i)
		coordinate_scale
		    = std::max({coordinate_scale, std::fabs(span.x(i)), std::fabs(span.y(i))});
    if (!std::isfinite(coordinate_scale)
        || event_roundoff_factor * coordinate_scale > tolerance * ROOT_ERROR_FRACTION)
	return -1;
    std::vector<std::pair<double, double>> hits;
    for (const auto &x : as)
	for (const auto &y : bs) {
	    if (!budget.ConsumeCandidatePair())
		return -1;
	    if (disjoint(x, y))
		continue;
	    if (condition(x) >= condition(y)) {
		if (!pair(x, y, tolerance, hits, budget))
		    return -1;
	    } else {
		std::vector<std::pair<double, double>> swap;
		if (!pair(y, x, tolerance, swap, budget))
		    return -1;
		for (auto p : swap)
		    hits.emplace_back(p.second, p.first);
	    }
	}
    // With no transverse crossing the query may represent a proximity
    // contact or an overlap; preserve the existing classification.
    if (hits.empty())
	return -1;
    for (auto p : hits) {
	const auto pa = a.PointAt(p.first), pb = b.PointAt(p.second);
	if (!pa.IsValid() || !pb.IsValid() || pa.DistanceTo(pb) > tolerance * ROOT_ERROR_FRACTION)
	    return -1;
	// A lone crossing within the endpoint tolerance can describe the
	// same join as a proximity contact. Let subdivision classify that
	// join, but preserve distinct crossings even near a common end.
	if (hits.size() == 1) {
	    for (int end : {0, 1})
		if (pa.DistanceTo(a.PointAt(a.Domain()[end])) <= tolerance
		    || pb.DistanceTo(b.PointAt(b.Domain()[end])) <= tolerance)
		    return -1;
	}
    }
    const auto append = [&](double u, double v) {
	const auto pa = a.PointAt(u), pb = b.PointAt(v);
	if (!pa.IsValid() || !pb.IsValid() || pa.DistanceTo(pb) > tolerance)
	    return;
	const bool covered
	    = std::any_of(hits.begin(), hits.end(), [&](const std::pair<double, double> &hit) {
	          return a.PointAt(hit.first).DistanceTo(pa) <= tolerance
	              && b.PointAt(hit.second).DistanceTo(pb) <= tolerance;
	      });
	if (!covered)
	    hits.emplace_back(u, v);
    };
    for (int i : {0, 1})
	for (int j : {0, 1})
	    append(a.Domain()[i], b.Domain()[j]);
    for (int end : {0, 1})
	for (int order : {0, 1}) {
	    if (!budget.ConsumeCandidatePair())
		return -1;
	    const ON_Curve &from = order ? b : a, &to = order ? a : b;
	    double u = from.Domain()[end];
	    ON_ClassArray<ON_PX_EVENT> contacts;
	    if (ON_Intersect(from.PointAt(u), to, contacts, tolerance) && contacts.Count()) {
		double v = contacts[0].m_b[0];
		if (order)
		    append(v, u);
		else
		    append(u, v);
	    }
	}
    for (auto p : hits) {
	XEventProxy event(ON_X_EVENT::ccx_point);
	event.SetACurveParameter(p.first);
	event.SetBCurveParameter(p.second);
	event.SetAPoint(a.PointAt(p.first));
	event.SetBPoint(b.PointAt(p.second));
	events.Append(event.Event());
    }
    return static_cast<int>(hits.size());
}
}



int
ON_Intersect(const ON_Curve *curveA,
	     const ON_Curve *curveB,
	     ON_SimpleArray<ON_X_EVENT> &x,
	     double isect_tol,
	     double overlap_tol,
	     const ON_Interval *curveA_domain,
	     const ON_Interval *curveB_domain,
	     Subcurve *treeA,
	     Subcurve *treeB)
{
    IntersectionBudgetScope budget_scope;
    if (budget_scope.IsBudgetExceeded()) {
	return budget_scope.BudgetExceededResult();
    }

    if (curveA == NULL || curveB == NULL) {
	return 0;
    }

    int original_count = x.Count();

    if (isect_tol <= 0.0) {
	isect_tol = CCI_DEFAULT_TOLERANCE;
    }
    if (overlap_tol < isect_tol) {
	overlap_tol = default_overlap_tolerance(isect_tol);
    }
    double t1_tol = isect_tol;
    double t2_tol = isect_tol;

    check_domain(curveA_domain, curveA->Domain(), "curveA_domain");
    check_domain(curveB_domain, curveB->Domain(), "curveB_domain");

    // handle degenerate cases (one or both of them is a "point")
    bool ispoint_curveA = curveA->BoundingBox().Diagonal().Length() < ON_ZERO_TOLERANCE;
    bool ispoint_curveB = curveB->BoundingBox().Diagonal().Length() < ON_ZERO_TOLERANCE;
    ON_3dPoint startpointA = curveA->PointAtStart();
    ON_3dPoint startpointB = curveB->PointAtStart();
    ON_ClassArray<ON_PX_EVENT> px_event;
    if (ispoint_curveA && ispoint_curveB) {
	// both curves are degenerate (point-point intersection)
	if (ON_Intersect(startpointA, startpointB, px_event, isect_tol)) {
	    XEventProxy event(ON_X_EVENT::ccx_overlap);
	    event.SetAPoints(startpointA, curveA->PointAtEnd());
	    event.SetBPoints(startpointB, curveB->PointAtEnd());
	    event.SetAOverlapRange(curveA->Domain());
	    event.SetBOverlapRange(curveB->Domain());
	    x.Append(event.Event());
	    return 1;
	} else {
	    return 0;
	}
    } else if (ispoint_curveA) {
	// curveA is degenerate (point-curve intersection)
	if (ON_Intersect(startpointA, *curveB, px_event, isect_tol)) {
	    XEventProxy event(ON_X_EVENT::ccx_overlap);
	    event.SetAPoints(startpointA, curveA->PointAtEnd());
	    event.SetBPoint(px_event[0].m_B);
	    event.SetAOverlapRange(curveA->Domain());
	    event.SetBOverlapRange(px_event[0].m_b[0]);
	    x.Append(event.Event());
	    return 1;
	} else {
	    return 0;
	}
    } else if (ispoint_curveB) {
	// curveB is degenerate (point-curve intersection)
	if (ON_Intersect(startpointB, *curveA, px_event, isect_tol)) {
	    XEventProxy event(ON_X_EVENT::ccx_overlap);
	    event.SetAPoint(px_event[0].m_B);
	    event.SetBPoints(startpointB, curveB->PointAtEnd());
	    event.SetAOverlapRange(px_event[0].m_b[0]);
	    event.SetBOverlapRange(curveB->Domain());
	    x.Append(event.Event());
	    return 1;
	} else {
	    return 0;
	}
    }

    const ON_Interval equivalence_domainA = curveA_domain ?
	*curveA_domain : curveA->Domain();
    const ON_Interval equivalence_domainB = curveB_domain ?
	*curveB_domain : curveB->Domain();
    // Equivalence certification replaces subdivision of the initial curve
    // pair, but it is still intersection work and must participate in an
    // operation-wide budget.  Reuse this charge if subdivision is needed.
    if (!budget_scope.ConsumeCandidatePair()) {
	return budget_scope.BudgetExceededResult();
    }
    if (equivalence_domainA == curveA->Domain() && equivalence_domainB == curveB->Domain()) {
	int count = circle_arc_overlap(*curveA, *curveB, isect_tol, x);
	if (!count)
	    count = conic_knot_contacts(*curveA, *curveB, isect_tol, x);
	if (count)
	    return count;
	const int crossings = planar_conic_crossings::intersect(
	    *curveA, *curveB, isect_tol, x, budget_scope);
	if (crossings >= 0)
	    return crossings;
	if (budget_scope.IsBudgetExceeded())
	    return budget_scope.BudgetExceededResult();
    }
    const int equivalence_orientation =
	curve_intervals_equivalence_orientation(curveA, equivalence_domainA,
	    curveB, equivalence_domainB, overlap_tol);
    ON_Interval overlapA = equivalence_domainA;
    ON_Interval overlapB = equivalence_orientation < 0 ?
	ON_Interval(equivalence_domainB.Max(), equivalence_domainB.Min()) : equivalence_domainB;
    bool equivalent = equivalence_orientation != 0;
    const ON_NurbsCurve *first = ON_NurbsCurve::Cast(curveA);
    const ON_NurbsCurve *second = ON_NurbsCurve::Cast(curveB);
    if (!equivalent && first && second && overlapA == first->Domain() &&
	overlapB == second->Domain()) {
	equivalent = coincident_bezier_span(*first, *second, isect_tol, overlapB) ||
	    coincident_bezier_span(*second, *first, isect_tol, overlapA) ||
	    coincident_ordered_arcs(*first, *second, isect_tol, overlapA, overlapB);
    }
    if (equivalent) {
	append_curve_overlap(*curveA, overlapA, *curveB, overlapB, x);
	return 1;
    }

    // generate the roots of the two curve trees if necessary
    Subcurve *rootA = treeA;
    Subcurve *rootB = treeB;
    try {
	if (rootA == NULL) {
	    rootA = get_curve_root(curveA, curveA_domain);
	}
	if (rootB == NULL) {
	    rootB = get_curve_root(curveB, curveB_domain);
	}
    } catch (std::bad_alloc &e) {
	bu_log("%s", e.what());
	if (treeA == NULL) {
	    delete rootA;
	}
	return 0;
    }

    t1_tol = tolerance_2d_from_3d(isect_tol, rootA, curveA,
				  curveA_domain);
    t2_tol = tolerance_2d_from_3d(isect_tol, rootB, curveB,
				  curveB_domain);

    const ON_LineCurve *straightA = ON_LineCurve::Cast(curveA);
    const ON_LineCurve *straightB = ON_LineCurve::Cast(curveB);
    const auto candidate = [&](Subcurve *a, Subcurve *b) {
	return a->Intersect(*b, isect_tol) &&
	    line_intersects_box(straightA, b, isect_tol) &&
	    line_intersects_box(straightB, a, isect_tol);
    };

    typedef std::vector<std::pair<Subcurve *, Subcurve *> > NodePairs;
    NodePairs candidates, next_candidates;
    if (candidate(rootA, rootB)) {
	candidates.push_back(std::make_pair(rootA, rootB));
    }
    size_t candidate_pair_count = candidates.size();
    const RefinementTrace trace{candidate_pair_count, &DebugPlot::cci_candidates};

    // use sub-division and bounding box intersections first
    for (int h = 0; h <= MAX_CCI_DEPTH; h++) {
	if (candidates.empty()) {
	    break;
	}
	next_candidates.clear();
	for (NodePairs::iterator i = candidates.begin(); i != candidates.end(); i++) {
	    std::vector<Subcurve *> splittedA, splittedB;
	    if (i->first->m_islinear || i->first->Split() != 0) {
		splittedA.push_back(i->first);
	    } else {
		splittedA.push_back(i->first->m_children[0]);
		splittedA.push_back(i->first->m_children[1]);
	    }
	    if (i->second->m_islinear || i->second->Split() != 0) {
		splittedB.push_back(i->second);
	    } else {
		splittedB.push_back(i->second->m_children[0]);
		splittedB.push_back(i->second->m_children[1]);
	    }
	    // intersected children go to the next step
	    for (size_t j = 0; j < splittedA.size(); j++)
		for (size_t k = 0; k < splittedB.size(); k++)
		    if (candidate(splittedA[j], splittedB[k])) {
			if (candidate_pair_count >= MAX_CCI_CANDIDATE_PAIRS ||
			    !budget_scope.ConsumeCandidatePair()) {
			    x.SetCount(original_count);
			    if (treeA == NULL) {
				delete rootA;
			    }
			    if (treeB == NULL) {
				delete rootB;
			    }
			    return budget_scope.BudgetExceededResult();
			}
			++candidate_pair_count;
			next_candidates.push_back(std::make_pair(splittedA[j], splittedB[k]));
		    }
	}
	candidates = next_candidates;
    }

    const bool polylineA = ON_PolylineCurve::Cast(curveA) != nullptr;
    const bool polylineB = ON_PolylineCurve::Cast(curveB) != nullptr;
    // A subdivision chord may end inside a curved trace. Promoting
    // that endpoint to a contact can trim away the next span.
    const bool whole_segments = rootA->m_islinear && rootB->m_islinear &&
	curveA->Degree() == 1 && curveA->SpanCount() == 1 &&
	curveB->Degree() == 1 && curveB->SpanCount() == 1;
    ON_SimpleArray<ON_X_EVENT> tmp_x;
    // calculate an accurate intersection point for intersected
    // bounding boxes
    for (NodePairs::iterator i = candidates.begin(); i != candidates.end(); i++) {
	// special handling for linear curves
	if (i->first->m_islinear && i->second->m_islinear) {
	    const ON_Interval &domainA = i->first->m_t;
	    const ON_Interval &domainB = i->second->m_t;
	    const ON_Line lineA(curveA->PointAt(domainA.Min()), curveA->PointAt(domainA.Max()));
	    const ON_Line lineB(curveB->PointAt(domainB.Min()), curveB->PointAt(domainB.Max()));
	    ON_Interval a, b;
	    double ta, tb;
	    if (coincident_line_intervals(lineA, lineB, isect_tol, a, b)) {
		if (lineA.PointAt(a[0]).DistanceTo(lineA.PointAt(a[1])) > isect_tol) {
		    XEventProxy event(ON_X_EVENT::ccx_overlap);
		    event.SetAPoints(lineA.PointAt(a[0]), lineA.PointAt(a[1]));
		    event.SetBPoints(lineB.PointAt(b[0]), lineB.PointAt(b[1]));
		    event.SetAOverlapRange(domainA.ParameterAt(a[0]), domainA.ParameterAt(a[1]));
		    event.SetBOverlapRange(domainB.ParameterAt(b[0]), domainB.ParameterAt(b[1]));
		    tmp_x.Append(event.Event());
		    continue;
		}
		ta = a.Mid();
		tb = b.Mid();
	    } else if (!intersect_line_segments(lineA, lineB, isect_tol, ta, tb, whole_segments)) {
		continue;
	    }

	    double u = domainA.ParameterAt(ta), v = domainB.ParameterAt(tb);
	    ON_3dPoint p = lineA.PointAt(ta), q = lineB.PointAt(tb);
	    // Subcurve uses IsLinear() at ON_ZERO_TOLERANCE. A tighter
	    // query can resolve the bow of either chord. Test each side
	    // independently: a larger offset on the other curve can be
	    // caused by nonuniform speed and gives no evidence of a bow.
	    const auto resolved_bow = [isect_tol](const ON_Curve &curve, double t, const ON_3dPoint &hit) {
		const double error = curve.PointAt(t).DistanceTo(hit);
		return error > isect_tol && error <= ON_ZERO_TOLERANCE;
	    };
	    // Within the chord's uncertainty of a native end the same
	    // correction can cross the corner onto a different trim.
	    const auto interior = [](const ON_Curve &curve, const ON_3dPoint &hit) {
		return hit.DistanceTo(curve.PointAtStart()) > ON_ZERO_TOLERANCE &&
		    hit.DistanceTo(curve.PointAtEnd()) > ON_ZERO_TOLERANCE;
	    };
	    if (isect_tol < ON_ZERO_TOLERANCE &&
		(resolved_bow(*curveA, u, p) || resolved_bow(*curveB, v, q)) &&
		interior(*curveA, p) && interior(*curveB, q)) {
		double s = u, t = v;
		newton_cci(s, t, curveA, curveB, domainA, domainB, isect_tol);
		if (domainA.Includes(s) && domainB.Includes(t)) {
		    const auto a_hit = curveA->PointAt(s), b_hit = curveB->PointAt(t);
		    if (a_hit.DistanceTo(b_hit) <= isect_tol) {
			u = s;
			v = t;
			p = a_hit;
			q = b_hit;
		    }
		}
	    }
	    XEventProxy event(ON_X_EVENT::ccx_point);
	    event.SetAPoint(p);
	    event.SetBPoint(q);
	    event.SetACurveParameter(u);
	    event.SetBCurveParameter(v);
	    tmp_x.Append(event.Event());
	} else {
	    // They are not both linear.

	    // Use two different start points - the two end-points of the interval
	    // If they converge to one point, it's considered an intersection
	    // point, otherwise it's considered an overlap event.
	    // FIXME: Find a better mechanism to check overlapping, because this method
	    // may miss some overlap cases. (Overlap events can also converge to one
	    // point).
	    // A polyline can change speed even at a collinear vertex.
	    // Use the candidate's one-sided derivatives at its ends and
	    // when extrapolating a Newton step. Check the resulting
	    // parameters against the original curves below.
	    const ON_Curve *a = polylineA ? i->first->m_curve : curveA;
	    const ON_Curve *b = polylineB ? i->second->m_curve : curveB;
	    double t_a1 = i->first->m_t.Min(), t_b1 = i->second->m_t.Min();
	    newton_cci(t_a1, t_b1, a, b, i->first->m_t, i->second->m_t, isect_tol);
	    double t_a2 = i->first->m_t.Max(), t_b2 = i->second->m_t.Max();
	    newton_cci(t_a2, t_b2, a, b, i->first->m_t, i->second->m_t, isect_tol);
	    if (std::isnan(t_a1) || std::isnan(t_b1)) {
		// the first iteration result is not sufficient
		std::swap(t_a1, t_a2);
		std::swap(t_b1, t_b2);
	    }
	    if (std::isnan(t_a1) || std::isnan(t_b1)) {
		continue;
	    }

	    ON_3dPoint pointA1 = curveA->PointAt(t_a1);
	    ON_3dPoint pointB1 = curveB->PointAt(t_b1);
	    ON_3dPoint pointA2 = curveA->PointAt(t_a2);
	    ON_3dPoint pointB2 = curveB->PointAt(t_b2);
	    if ((pointA1.DistanceTo(pointA2) < isect_tol && pointB1.DistanceTo(pointB2) < isect_tol)
		|| (std::isnan(t_a2) || std::isnan(t_b2))) {
		// it's considered the same point
		ON_3dPoint pointA = curveA->PointAt(t_a1);
		ON_3dPoint pointB = curveB->PointAt(t_b1);
		double distance = pointA.DistanceTo(pointB);
		// check the validity of the solution
		if (distance < isect_tol) {
		    XEventProxy event(ON_X_EVENT::ccx_point);
		    event.SetAPoint(pointA);
		    event.SetBPoint(pointB);
		    event.SetACurveParameter(t_a1);
		    event.SetBCurveParameter(t_b1);
		    tmp_x.Append(event.Event());
		}
	    } else {
		// check overlap
		// bu_log("Maybe overlap.\n");
		double distance1 = pointA1.DistanceTo(pointB1);
		double distance2 = pointA2.DistanceTo(pointB2);

		// check the validity of the solution
		if (distance1 < isect_tol && distance2 < isect_tol) {
		    if (curve_segments_have_matching_nurbs_forms(curveA, t_a1,
			    t_a2, curveB, t_b1, t_b2) ||
			overlap_candidate_fits_common_chord(curveA, t_a1, t_a2,
			    curveB, t_b1, t_b2, pointA1, pointA2, overlap_tol)) {
			XEventProxy event(ON_X_EVENT::ccx_overlap);
			if (t_a1 <= t_a2) {
			    event.SetAPoints(pointA1, pointA2);
			    event.SetBPoints(pointB1, pointB2);
			    event.SetAOverlapRange(t_a1, t_a2);
			    event.SetBOverlapRange(t_b1, t_b2);
			} else {
			    event.SetAPoints(pointA2, pointA1);
			    event.SetBPoints(pointB2, pointB1);
			    event.SetAOverlapRange(t_a2, t_a1);
			    event.SetBOverlapRange(t_b2, t_b1);
			}
			tmp_x.Append(event.Event());
			continue;
		    }
		    // A non-flat candidate may contain only endpoint intersections.
		    // Fall through to report those points instead of an overlap.
		}
		if (distance1 < isect_tol) {
		    XEventProxy event(ON_X_EVENT::ccx_point);
		    event.SetAPoint(pointA1);
		    event.SetBPoint(pointB1);
		    event.SetACurveParameter(t_a1);
		    event.SetBCurveParameter(t_b1);
		    tmp_x.Append(event.Event());
		}
		if (distance2 < isect_tol) {
		    XEventProxy event(ON_X_EVENT::ccx_point);
		    event.SetAPoint(pointA2);
		    event.SetBPoint(pointB2);
		    event.SetACurveParameter(t_a2);
		    event.SetBCurveParameter(t_b2);
		    tmp_x.Append(event.Event());
		}
	    }
	}
    }

    // Retain contacts outside the common range. A shared interval need
    // not cover either complete curve, so keep the subdivision results.
    ON_X_EVENT common;
    const bool shared = first && second && first->Degree() > 1 &&
	first->Degree() == second->Degree() &&
	(shared_parameter_overlap(*first, equivalence_domainA, *second,
		equivalence_domainB, false, isect_tol, common) ||
	    shared_parameter_overlap(*first, equivalence_domainA, *second,
		equivalence_domainB, true, isect_tol, common));

    // use an O(n^2) naive approach to eliminate duplications
    ON_SimpleArray<ON_X_EVENT> points, overlap;
    if (shared)
	overlap.Append(common);
    for (int i = 0; i < tmp_x.Count(); i++) {
	int j;
	if (tmp_x[i].m_type == ON_X_EVENT::ccx_overlap) {
	    // handled later (merge)
	    overlap.Append(tmp_x[i]);
	    continue;
	}
	// Hundreds of Newton iterates can converge onto the common
	// arc. Exclude them before the pairwise duplicate search.
	if (shared && point_in_curve_overlap(tmp_x[i], common, t1_tol, t2_tol))
	    continue;
	for (j = 0; j < points.Count(); j++) {
	    if (tmp_x[i].m_A[0].DistanceTo(points[j].m_A[0]) < isect_tol
		&& tmp_x[i].m_A[1].DistanceTo(points[j].m_A[1]) < isect_tol
		&& tmp_x[i].m_B[0].DistanceTo(points[j].m_B[0]) < isect_tol
		&& tmp_x[i].m_B[1].DistanceTo(points[j].m_B[1]) < isect_tol) {
		break;
	    }
	}
	if (j == points.Count()) {
	    points.Append(tmp_x[i]);
	}
    }

    // Merge only ranges that are continuous on both curves.  Sort along A,
    // retaining the direction on B so corresponding endpoints stay paired.
    overlap.QuickSort(compare_by_m_a0);
    for (int i = 0; i < overlap.Count(); ++i) {
	ON_X_EVENT pending = overlap[i];
	ON_Interval rangeB(pending.m_b[0], pending.m_b[1]);
	const bool reverse = rangeB.IsDecreasing();
	rangeB.MakeIncreasing();
	while (i + 1 < overlap.Count()) {
	    const ON_X_EVENT &next = overlap[i + 1];
	    const ON_Interval nextB(next.m_b[0], next.m_b[1]);
	    if (next.m_a[0] > pending.m_a[1] + t1_tol ||
		nextB.IsDecreasing() != reverse ||
		nextB.Min() > rangeB.Max() + t2_tol ||
		nextB.Max() < rangeB.Min() - t2_tol)
		break;

	    pending.m_a[1] = std::max(pending.m_a[1], next.m_a[1]);
	    rangeB.Union(nextB);
	    ++i;
	}
	for (int end = 0; end < 2; ++end) {
	    pending.m_b[end] = rangeB[reverse ? 1 - end : end];
	    pending.m_A[end] = curveA->PointAt(pending.m_a[end]);
	    pending.m_B[end] = curveB->PointAt(pending.m_b[end]);
	}
	x.Append(pending);
    }

    // Only consolidate interior samples of planar conics. Keep every
    // resolved root and contacts at the ends of either requested range.
    std::vector<int> roots;
    if (points.Count() > 1 && first && second && first->Degree() == 2 &&
	second->Degree() == 2 && first->Dimension() == 2 && second->Dimension() == 2) {
	for (int i = 0; i < points.Count(); ++i) {
	    if (points[i].m_A[0].DistanceTo(points[i].m_B[0]) <= ON_ZERO_TOLERANCE &&
		equivalence_domainA.Includes(points[i].m_a[0]) &&
		equivalence_domainB.Includes(points[i].m_b[0]))
		roots.push_back(i);
	}
    }

    // the intersection points shouldn't be inside the overlapped parts.
    int overlap_events = x.Count();
    for (int i = 0; i < points.Count(); i++) {
	int j;
	for (j = original_count; j < overlap_events; j++) {
	    if (point_in_curve_overlap(points[i], x[j], t1_tol, t2_tol)) {
		break;
	    }
	}
	if (j < overlap_events)
	    continue;
	const ON_X_EVENT &point = points[i];
	if (!roots.empty() && point.m_A[0].DistanceTo(point.m_B[0]) > ON_ZERO_TOLERANCE &&
	    equivalence_domainA.Includes(point.m_a[0], true) &&
	    equivalence_domainB.Includes(point.m_b[0], true) &&
	    std::any_of(roots.begin(), roots.end(), [&](int root) {
		return sample_follows_crossing(*first, *second, point, points[root], isect_tol);
	    }))
	    continue;
	x.Append(point);
    }

    if (treeA == NULL) {
	delete rootA;
    }
    if (treeB == NULL) {
	delete rootB;
    }
    return x.Count() - original_count;
}


/**
 * Curve-surface intersection (CSI)
 *
 * approach:
 *
 * - Sub-divide the curve and the surface, calculate bounding boxes.
 *
 * - If their bounding boxes intersect, go deeper until we reach the maximal
 *   depth, or the sub-curve is linear and the sub-surface is planar.
 *
 * - Use two starting points within the bounding boxes, and perform Newton-
 *   Raphson iterations to get an accurate result.
 *
 * - Detect overlaps, eliminate duplications, and merge the continuous
 *   overlap events.
 */

// A local step can cross one seam.  A jump beyond the neighboring
// interval is no longer a reliable refinement of the original seed.
static bool
wrap_csi_step(double &parameter, const ON_Interval &domain)
{
    parameter += parameter < domain.Min() ? domain.Length() : -domain.Length();
    return domain.Includes(parameter);
}


static bool
refine_csi(double &t, double &u, double &v, const ON_Curve *curveA,
    const ON_Surface *surfB, double residual_limit = DBL_MAX)
{
    // Equations:
    //   C_x(t) - S_x(u, v) = 0
    //   C_y(t) - S_y(u, v) = 0
    //   C_z(t) - S_z(u, v) = 0
    // We use Newton-Raphson iterations to solve these equations.
    double last_t = DBL_MAX / 3, last_u = DBL_MAX / 3, last_v = DBL_MAX / 3;
    int iteration = 0;
    while (fabs(last_t - t) + fabs(last_u - u) + fabs(last_v - v) > ON_ZERO_TOLERANCE
	   && iteration++ < CSI_MAX_ITERATIONS) {
	last_t = t, last_u = u, last_v = v;
	// F[0] = C_x(t) - S_x(u, v)
	// F[1] = C_y(t) - S_y(u, v)
	// F[2] = C_z(t) - S_z(u, v)
	// J[i][0] = dF[i]/dt = C'(t)
	// J[i][1] = dF[i]/du = -dS(u, v)/du
	// J[i][2] = dF[i]/dv = -dS(u, v)/dv
	ON_3dPoint pointA, pointB;
	ON_3dVector derivA, derivBu, derivBv;
	if (!curveA->Ev1Der(t, pointA, derivA) ||
	    !surfB->Ev1Der(u, v, pointB, derivBu, derivBv))
	    return false;
	// A refinement of an existing contact must stay within its
	// tolerance.  An unconstrained solve can find a different root.
	if (residual_limit < DBL_MAX && pointA.DistanceTo(pointB) > residual_limit)
	    return false;
	brep_newton::Matrix<3, 3> j;
	brep_newton::Matrix<3, 1> f, delta;
	for (int i = 0; i < 3; i++) {
	    j[i][0] = derivA[i];
	    j[i][1] = -derivBu[i];
	    j[i][2] = -derivBv[i];
	    f[i][0] = pointA[i] - pointB[i];
	}
	if (!brep_newton::step(j, f, delta)) {
	    break;
	}
	t -= delta[0][0];
	u -= delta[1][0];
	v -= delta[2][0];
	if (!std::isfinite(t) || !std::isfinite(u) || !std::isfinite(v))
	    return false;

	// Evaluate the next residual on the adjoining span of a closed
	// curve or surface.  Extrapolating and then clamping at the seam
	// can leave a band of near-contact seeds looking like an overlap.
	if (residual_limit < DBL_MAX) {
	    if (!curveA->Domain().Includes(t) && curveA->IsClosed() &&
		!wrap_csi_step(t, curveA->Domain()))
		return false;
	    if (!surfB->Domain(0).Includes(u) && surfB->IsClosed(0) &&
		!wrap_csi_step(u, surfB->Domain(0)))
		return false;
	    if (!surfB->Domain(1).Includes(v) && surfB->IsClosed(1) &&
		!wrap_csi_step(v, surfB->Domain(1)))
		return false;
	}
    }

    // make sure the solution is inside the domains
    t = std::min(t, curveA->Domain().Max());
    t = std::max(t, curveA->Domain().Min());
    u = std::min(u, surfB->Domain(0).Max());
    u = std::max(u, surfB->Domain(0).Min());
    v = std::min(v, surfB->Domain(1).Max());
    v = std::max(v, surfB->Domain(1).Min());
    return true;
}


// Neighboring surface patches can supply the same curve endpoint
// thousands of times. Its projection uses the whole surface tree and
// is independent of the patch. A miss still needs each patch's own
// Newton step, since those steps can converge to different crossings.
using CSISeedProjections = std::map<double, std::optional<ON_2dPoint>>;


static bool
newton_csi(double &t, double &u, double &v, const ON_Curve *curveA,
    const ON_Surface *surfB, double isect_tol, Subsurface *tree, CSISeedProjections &seeds)
{
    const ON_3dPoint seed = curveA->PointAt(t);
    double residual = seed.DistanceTo(surfB->PointAt(u, v));
    if (residual >= isect_tol) {
	auto [entry, inserted] = seeds.try_emplace(t);
	if (inserted) {
	    ON_ClassArray<ON_PX_EVENT> projections;
	    if (ON_Intersect(seed, *surfB, projections, isect_tol, 0, 0, tree))
		entry->second = projections[0].m_b;
	}
	if (!entry->second)
	    return refine_csi(t, u, v, curveA, surfB);
	u = entry->second->x;
	v = entry->second->y;
	if (!std::isfinite(u) || !std::isfinite(v))
	    return false;
	residual = seed.DistanceTo(surfB->PointAt(u, v));
    }

    // Near a grazing intersection many distinct seeds project within
    // tolerance.  Returning them as roots creates a false overlap.
    // Keep the projection for genuine overlaps and singular contacts
    // unless Newton finds a root to numerical precision.
    const double precision = std::min(isect_tol, ON_ZERO_TOLERANCE);
    if (residual > precision) {
	double root_t = t, root_u = u, root_v = v;
	if (refine_csi(root_t, root_u, root_v, curveA, surfB, isect_tol) &&
	    curveA->PointAt(root_t).DistanceTo(surfB->PointAt(root_u, root_v)) <= precision)
	{
	    t = root_t;
	    u = root_u;
	    v = root_v;
	}
    }
    return true;
}


double
tolerance_2d_from_3d(
    double tol_3d,
    Subsurface *root,
    const ON_Surface *surf,
    const ON_Interval *surf_udomain,
    const ON_Interval *surf_vdomain)
{
    double tol_2d = tol_3d;

    double diagonal_3d = root->m_surf->BoundingBox().Diagonal().Length();
    if (!ON_NearZero(diagonal_3d)) {
	double surf_ulen = surf_udomain ? surf_udomain->Length() : surf->Domain(0).Length();
	double surf_vlen = surf_vdomain ? surf_vdomain->Length() : surf->Domain(1).Length();
	double diagonal_2d = ON_2dVector(surf_ulen, surf_vlen).Length();

	tol_2d = (tol_3d * diagonal_2d) / diagonal_3d;
    }
    return tol_2d;
}


static void
boundary_t_to_uv(
    double &surf_u,
    double &surf_v,
    const Subsurface *surf,
    int boundary_index,
    double boundary_t)
{
    switch (boundary_index) {
	case 0:
	    surf_u = surf->m_u.Min();
	    surf_v = surf->m_v.ParameterAt(boundary_t);
	    break;
	case 1:
	    surf_u = surf->m_u.ParameterAt(boundary_t);
	    surf_v = surf->m_v.Max();
	    break;
	case 2:
	    surf_u = surf->m_u.Max();
	    surf_v = surf->m_v.ParameterAt(boundary_t);
	    break;
	case 3:
	    surf_u = surf->m_u.ParameterAt(boundary_t);
	    surf_v = surf->m_v.Min();
	    break;
    }
}


// On a tapered wall an arc can follow a single isocurve within
// tolerance while running at a slightly different speed. A midpoint
// projection only proposes a new knot. Certify the entire span on
// either side before accepting it, including the rational weights.
static bool
seam_overlap_spans(const ON_NurbsCurve &source, const ON_NurbsCurve &rail,
    const ON_Interval &model, const ON_Interval &part, double tolerance,
    int depth, std::vector<ON_2dPoint> &knots)
{
    // Both whole curves start on the same domain. After a split
    // the source and the wall generally have different parameters.
    ON_NurbsCurve section;
    const ON_NurbsCurve *candidate = &rail;
    if (depth > 0) {
	if (rail.GetNurbForm(section, 0.0, &part) != 1 || section.Domain() != part ||
	    !section.SetDomain(model.Min(), model.Max()))
	    return false;
	candidate = &section;
    }
    if (coincident_nurbs_range(source, *candidate, model, tolerance)) {
	knots.emplace_back(model.Max(), part.Max());
	return true;
    }
    if (depth >= MAX_CSI_DEPTH)
	return false;

    const double mid = model.Mid();
    double t = part.Mid();
    const ON_3dPoint point = source.PointAt(mid);
    if (!model.Includes(mid, true) ||
	!ON_NurbsCurve_GetClosestPoint(&t, &rail, point, tolerance, &part) ||
	!part.Includes(t, true) || !(point.DistanceTo(rail.PointAt(t)) <= tolerance))
	return false;
    return seam_overlap_spans(source, rail, ON_Interval(model.Min(), mid),
	    ON_Interval(part.Min(), t), tolerance, depth + 1, knots) &&
	seam_overlap_spans(source, rail, ON_Interval(mid, model.Max()),
	    ON_Interval(t, part.Max()), tolerance, depth + 1, knots);
}


// Both ends of a closed surface domain lift to the same seam. An
// independently projected endpoint can therefore send a trim the long
// way round or collapse a full turn. Only change its image if the whole
// restricted isocurve agrees with the source, including its direction.
static std::unique_ptr<ON_Curve>
align_overlap_at_seam(ON_X_EVENT &event, const ON_Curve &curve,
    const ON_Surface &surface, double u_tol, double v_tol, double tolerance)
{
    const ON_Interval model(event.m_a[0], event.m_a[1]);
    if (!model.IsIncreasing())
	return nullptr;
    const double uv_tol[] = {u_tol, v_tol};
    for (int dir = 0; dir < 2; ++dir) {
	const int fixed = 1 - dir;
	if (std::fabs(event.m_b[fixed] - event.m_b[fixed + 2]) > uv_tol[fixed] ||
	    !surface.IsClosed(dir))
	    continue;

	const ON_Interval range = surface.Domain(dir);
	const double c = 0.5 * (event.m_b[fixed] + event.m_b[fixed + 2]);
	for (int end = 0; end < 2; ++end) {
	    double ends[] = {event.m_b[dir], event.m_b[dir + 2]};
	    if (NEAR_EQUAL(ends[end], range.Min(), uv_tol[dir]))
		ends[end] = range.Max();
	    else if (NEAR_EQUAL(ends[end], range.Max(), uv_tol[dir]))
		ends[end] = range.Min();
	    else
		continue;

	    ON_Interval part(ends[0], ends[1]);
	    part.MakeIncreasing();
	    if (!part.IsIncreasing() || !range.Includes(part))
		continue;
	    std::unique_ptr<ON_Curve> rail(surface.IsoCurve(dir, c));
	    ON_NurbsCurve source, section;
	    // Independent trims can shift an interior knot or insert
	    // one on just one rail. Bound both sides of every break.
	    if (!rail || curve.GetNurbForm(source, 0.0, &model) != 1 ||
		rail->GetNurbForm(section, 0.0, &part) != 1 ||
		(ends[0] > ends[1] && !section.Reverse()) ||
		!section.SetDomain(model.Min(), model.Max()))
		continue;

	    std::vector<ON_2dPoint> knots{ON_2dPoint(model.Min(), model.Min())};
	    if (!seam_overlap_spans(source, section, model, model, tolerance, 0, knots))
		continue;

	    const ON_Interval image(ends[0], ends[1]);
	    const auto uv_at = [&](double t) {
		ON_2dPoint uv;
		uv[dir] = image.ParameterAt(model.NormalizedParameterAt(t));
		uv[fixed] = c;
		return uv;
	    };
	    std::unique_ptr<ON_Curve> trace;
	    if (knots.size() == 2) {
		trace.reset(new ON_LineCurve(uv_at(model.Min()), uv_at(model.Max())));
	    } else {
		// Collinear vertices encode the change of speed. Fitting a
		// line through them would lose the verified correspondence.
		const int count = static_cast<int>(knots.size());
		auto *map = new ON_NurbsCurve(2, false, 2, count);
		trace.reset(map);
		for (int k = 0; k < count; ++k) {
		    if (!map->SetKnot(k, knots[k].x) ||
			!map->SetCV(k, ON_3dPoint(uv_at(knots[k].y))))
			return nullptr;
		}
	    }
	    if (!trace->IsValid())
		continue;
	    for (int i = 0; i < 2; ++i) {
		double *uv = event.m_b + 2 * i;
		uv[dir] = ends[i];
		uv[fixed] = c;
		event.m_B[i] = surface.PointAt(uv[0], uv[1]);
	    }
	    return trace;
	}
    }
    return nullptr;
}


// A transverse root can be surrounded by a long interval of near
// contact. At a knot, check both one-sided tangents so a curve turning
// back or following the surface on one side still qualifies for overlap.
static bool
csi_crossing(const ON_Curve &curve, const ON_Surface &surface, const ON_X_EVENT &point)
{
    const double t = point.m_a[0];
    ON_3dPoint p;
    ON_3dVector before, after, normal;
    if (!curve.Domain().Includes(t, true) ||
	point.m_A[0].DistanceTo(point.m_B[0]) > ON_ZERO_TOLERANCE ||
	!surface.EvNormal(point.m_b[0], point.m_b[1], normal) ||
	!curve.EvTangent(t, p, before, -1) || !curve.EvTangent(t, p, after, 1))
	return false;

    const double incoming = before * normal;
    const double outgoing = after * normal;
    return std::fabs(incoming) > ON_SQRT_EPSILON && std::fabs(outgoing) > ON_SQRT_EPSILON &&
	incoming * outgoing > 0.0;
}


static bool
surface_control_hull_projection(const ON_Surface *, const ON_3dVector &, double &, double &);


// A line may pass through the boxes of many adjacent spans of a
// narrow strip. Look for a separating plane parallel to the line and
// the patch diagonal. Only the full positive-weight hull can reject
// the pair, even when the diagonal is a poor guide to the strip.
static bool
line_may_meet_patch(const ON_Line &line, Subsurface &patch, double tolerance)
{
    const ON_NurbsSurface *surface = ON_NurbsSurface::Cast(patch.m_surf);
    ON_3dPoint a, b;
    if (!surface || !surface->GetCV(0, 0, a) ||
	!surface->GetCV(surface->CVCount(0) - 1, surface->CVCount(1) - 1, b))
	return true;

    ON_3dVector axis = ON_CrossProduct(b - a, line.Direction());
    double low, high;
    if (!axis.Unitize() || !surface_control_hull_projection(surface, axis, low, high))
	return true;

    // Project both ends to include any error in perpendicularity.
    // Allow 32 rounding units per side for division and projection.
    ON_3dPoint lo, hi;
    patch.GetBBox(lo, hi);
    const double scale = std::max({1.0, lo.MaximumCoordinate(), hi.MaximumCoordinate(),
	line.from.MaximumCoordinate(), line.to.MaximumCoordinate()});
    constexpr double projection_units = 32.0;
    const double margin = tolerance + 2.0 * projection_units * ON_EPSILON * scale;
    const double start = axis * line.from, end = axis * line.to;
    return !(high < std::min(start, end) - margin || low > std::max(start, end) + margin);
}


static std::vector<Subsurface *>
subdivide_subsurface_direction(Subsurface *, int,
    std::vector<std::unique_ptr<Subsurface> > &,
    std::map<std::pair<Subsurface *, int>, std::pair<Subsurface *, Subsurface *> > &);


// With identical weights across a linear direction, every ruling is
// a convex combination of corresponding control-point displacements.
// If their complete extent is below the intersection tolerance, keep
// that interval intact and refine the profile. Splitting the ruling
// again duplicates nearby candidates without improving resolution.
static int
physical_strip_split_direction(const ON_Surface *input, double tolerance)
{
    const auto *surface = ON_NurbsSurface::Cast(input);
    if (!surface || surface->CVCount(0) < 2 || surface->CVCount(1) < 2 ||
	!std::isfinite(tolerance) || !(tolerance > 0.0))
	return -1;
    for (int ruling : {0, 1}) {
	if (surface->Degree(ruling) != 1 || surface->CVCount(ruling) != 2)
	    continue;
	bool bounded = true;
	for (int i = 0; i < surface->CVCount(1 - ruling); ++i) {
	    ON_3dPoint a, b;
	    const double first_weight = surface->Weight(ruling ? i : 0, ruling ? 0 : i);
	    const double last_weight = surface->Weight(ruling ? i : 1, ruling ? 1 : i);
	    // Approximate weight equality cannot certify separability.
	    if (!std::isfinite(first_weight) || !(first_weight > 0.0) ||
		std::fpclassify(first_weight - last_weight) != FP_ZERO ||
		!surface->GetCV(ruling ? i : 0, ruling ? 0 : i, a) ||
		!surface->GetCV(ruling ? i : 1, ruling ? 1 : i, b) || !a.IsValid() || !b.IsValid())
	    {
		bounded = false;
		break;
	    }
	    const double scale = std::max({1.0, a.MaximumCoordinate(), b.MaximumCoordinate()});
	    // Reserve rounding for both divided controls, subtraction,
	    // and the three-dimensional displacement length.
	    constexpr double coordinate_roundoff_units = 8.0;
	    const double margin = coordinate_roundoff_units *
		std::max(ON_ZERO_TOLERANCE, ON_EPSILON * scale);
	    if (a.DistanceTo(b) + margin > tolerance) {
		bounded = false;
		break;
	    }
	}
	if (bounded)
	    return 1 - ruling;
    }
    return -1;
}


enum class CurveSurfaceUse { Proximity, SurfaceSection };


static int
intersect_curve_surface(const ON_Curve *curveA, const ON_Surface *surfaceB,
    ON_SimpleArray<ON_X_EVENT> &x, double isect_tol, double overlap_tol,
    const ON_Interval *curveA_domain, const ON_Interval *surfaceB_udomain,
    const ON_Interval *surfaceB_vdomain, ON_CurveArray *overlap2d,
    Subcurve *treeA, Subsurface *treeB, CurveSurfaceUse use)
{
    IntersectionBudgetScope budget_scope;
    if (budget_scope.IsBudgetExceeded()) {
	return budget_scope.BudgetExceededResult();
    }

    std::vector<ON_Curve *> ovlp2d;

    if (curveA == NULL || surfaceB == NULL) {
	return 0;
    }

    int original_count = x.Count();
    if (overlap2d) {
	while (overlap2d->Count() < original_count)
	    overlap2d->Append(NULL);
    }

    if (isect_tol <= 0.0) {
	isect_tol = CSI_DEFAULT_TOLERANCE;
    }
    if (overlap_tol < isect_tol) {
	overlap_tol = default_overlap_tolerance(isect_tol);
    }

    check_domain(curveA_domain, curveA->Domain(), "curveA_domain");
    check_domain(surfaceB_udomain, surfaceB->Domain(0), "surfaceB_udomain");
    check_domain(surfaceB_vdomain, surfaceB->Domain(1), "surfaceB_vdomain");

    // if the curve is degenerated to a point...
    if (curveA->BoundingBox().Diagonal().Length() < ON_ZERO_TOLERANCE) {
	// point-surface intersections
	ON_3dPoint pointA = curveA->PointAtStart();
	ON_ClassArray<ON_PX_EVENT> px_event;
	if (ON_Intersect(pointA, *surfaceB, px_event, isect_tol)) {
	    XEventProxy event(ON_X_EVENT::csx_overlap);
	    event.SetAPoints(pointA, curveA->PointAtEnd());
	    event.SetBPoint(px_event[0].m_B);
	    event.SetAOverlapRange(curveA->Domain());
	    event.SetBSurfaceParameter(px_event[0].m_b[0], px_event[0].m_b[1]);
	    x.Append(event.Event());
	    if (overlap2d) {
		const ON_2dPoint surface_parameter(px_event[0].m_b[0],
		    px_event[0].m_b[1]);
		overlap2d->Append(new ON_LineCurve(surface_parameter,
		    surface_parameter));
	    }
	    return 1;
	} else {
	    return 0;
	}
    }

    // generate the roots of the two curve trees if necessary
    Subcurve *rootA = treeA;
    Subsurface *rootB = treeB;
    try {
	if (rootA == NULL) {
	    rootA = get_curve_root(curveA, curveA_domain);
	}
	if (rootB == NULL) {
	    rootB = get_surface_root(surfaceB, surfaceB_udomain,
				     surfaceB_vdomain);
	}
    } catch (std::bad_alloc &e) {
	bu_log("%s", e.what());
	if (treeA == NULL) {
	    delete rootA;
	}
	return 0;
    }

    // adjust the tolerance from 3D scale to respective 2D scales
    double t_tol = tolerance_2d_from_3d(isect_tol, rootA, curveA,
					curveA_domain);

    double u_tol = isect_tol;
    double diagonal_3d = rootB->m_surf->BoundingBox().Diagonal().Length();
    if (!ON_NearZero(diagonal_3d)) {
	double diagonal_2d =
	    surfaceB_udomain ? surfaceB_udomain->Length() : surfaceB->Domain(0).Length();
	u_tol = isect_tol * (diagonal_2d / diagonal_3d);
    }
    double v_tol = isect_tol;
    if (!ON_NearZero(diagonal_3d)) {
	double diagonal_2d =
	    surfaceB_vdomain ? surfaceB_vdomain->Length() : surfaceB->Domain(1).Length();
	v_tol = isect_tol * (diagonal_2d / diagonal_3d);
    }

    const ON_LineCurve *straight = ON_LineCurve::Cast(curveA);
    const auto candidate = [&](Subcurve *a, Subsurface *b) {
	return b->Intersect(*a, isect_tol) &&
	    line_intersects_box(straight, b, isect_tol) &&
	    (!straight || line_may_meet_patch(straight->m_line, *b, isect_tol));
    };

    typedef std::vector<std::pair<Subcurve *, Subsurface *> > NodePairs;
    NodePairs candidates, next_candidates;
    std::vector<std::unique_ptr<Subsurface> > directional_nodes;
    std::map<std::pair<Subsurface *, int>,
	std::pair<Subsurface *, Subsurface *> > directional_splits;
    if (candidate(rootA, rootB)) {
	if (!budget_scope.ConsumeCandidatePair()) {
	    if (treeA == NULL) {
		delete rootA;
	    }
	    if (treeB == NULL) {
		delete rootB;
	    }
	    return budget_scope.BudgetExceededResult();
	}
	candidates.push_back(std::make_pair(rootA, rootB));
    }
    size_t candidate_pair_count = candidates.size();
    const RefinementTrace trace{candidate_pair_count, &DebugPlot::csi_candidates};

    // use sub-division and bounding box intersections first
    for (int h = 0; h <= MAX_CSI_DEPTH; h++) {
	if (candidates.empty()) {
	    break;
	}
	next_candidates.clear();
	for (NodePairs::iterator i = candidates.begin(); i != candidates.end(); i++) {
	    std::vector<Subcurve *> splittedA;
	    std::vector<Subsurface *> splittedB;
	    if (i->first->m_islinear && i->second->m_isplanar) {
		splittedA.push_back(i->first);
		splittedB.push_back(i->second);
	    } else {
		if (i->first->Split() != 0) {
		    splittedA.push_back(i->first);
		} else {
		    splittedA.push_back(i->first->m_children[0]);
		    splittedA.push_back(i->first->m_children[1]);
		}
		const int direction = physical_strip_split_direction(i->second->m_surf, isect_tol);
		if (direction >= 0) {
		    splittedB = subdivide_subsurface_direction(i->second, direction,
			directional_nodes, directional_splits);
		} else if (i->second->Split() != 0) {
		    splittedB.push_back(i->second);
		} else {
		    for (int j = 0; j < 4; j++) {
			splittedB.push_back(i->second->m_children[j]);
		    }
		}
	    }
	    for (size_t j = 0; j < splittedA.size(); j++)
		for (size_t k = 0; k < splittedB.size(); k++)
		    if (candidate(splittedA[j], splittedB[k])) {
			if (candidate_pair_count >= MAX_CSI_CANDIDATE_PAIRS ||
			    !budget_scope.ConsumeCandidatePair()) {
			    x.SetCount(original_count);
			    if (treeA == NULL) {
				delete rootA;
			    }
			    if (treeB == NULL) {
				delete rootB;
			    }
			    return budget_scope.BudgetExceededResult();
			}
			++candidate_pair_count;
			next_candidates.push_back(std::make_pair(splittedA[j], splittedB[k]));
		    }
	}
	candidates = next_candidates;
    }

    auto on_surface = [&](double t) {
	ON_ClassArray<ON_PX_EVENT> projections;
	return ON_Intersect(curveA->PointAt(t), *surfaceB, projections,
	    overlap_tol, 0, 0, rootB) > 0;
    };

    // Newton can converge on the other side of a seam. A single
    // midpoint cannot justify an overlap across intervening subcurves.
    // Check the splits it crosses, reusing checks for coincident arcs
    // where many seeds converge to the same distant endpoint.
    std::map<double, bool> split_contacts;
    auto check_splits = [&](auto &check, const Subcurve &node,
	    const ON_Interval &range) -> bool {
	if (!node.m_children[0])
	    return true;
	const double t = node.m_children[0]->m_t.Max();
	if (range.Includes(t, true)) {
	    auto [contact, inserted] = split_contacts.try_emplace(t, false);
	    if (inserted)
		contact->second = on_surface(t);
	    if (!contact->second)
		return false;
	}
	return (range.Min() >= t || check(check, *node.m_children[0], range)) &&
	    (range.Max() <= t || check(check, *node.m_children[1], range));
    };

    ON_SimpleArray<ON_X_EVENT> tmp_x;
    CSISeedProjections seeds;
    for (NodePairs::iterator i = candidates.begin(); i != candidates.end(); i++) {
	if (i->first->m_islinear && i->second->m_isplanar) {
	    // try optimized approach for line-plane intersections
	    ON_Line line(curveA->PointAt(i->first->m_t.Min()), curveA->PointAt(i->first->m_t.Max()));
	    ON_Plane plane;
	    bool success = true;
	    ON_3dPoint point1 = surfaceB->PointAt(i->second->m_u.Min(), i->second->m_v.Min());
	    ON_3dPoint point2 = surfaceB->PointAt(i->second->m_u.Min(), i->second->m_v.Max());
	    ON_3dPoint point3 = surfaceB->PointAt(i->second->m_u.Max(), i->second->m_v.Max());
	    ON_3dPoint point4 = surfaceB->PointAt(i->second->m_u.Max(), i->second->m_v.Min());
	    if (!plane.CreateFromPoints(point1, point2, point3))
		if (!plane.CreateFromPoints(point1, point2, point4))
		    if (!plane.CreateFromPoints(point1, point3, point4))
			if (!plane.CreateFromPoints(point2, point3, point4)) {
			    success = false;
			}

	    if (success && !ON_NearZero(line.Length())) {
		if (line.Direction().IsPerpendicularTo(plane.Normal())) {
		    // they are parallel (or overlap)

		    if (plane.DistanceTo(line.from) < isect_tol) {
			// The line is on the surface's plane. The end-points of
			// the overlap must be the linecurve's end-points or
			// the intersection between the linecurve and the boundary
			// of the surface.

			ON_X_EVENT event;

			ON_Line boundary[4];
			ON_SimpleArray<double> line_t, boundary_t;
			ON_SimpleArray<int> boundary_index;
			boundary[0] = ON_Line(point1, point2);
			boundary[1] = ON_Line(point2, point3);
			boundary[2] = ON_Line(point4, point3);
			boundary[3] = ON_Line(point1, point4);

			int intersections = 0;

			// first, if the line overlaps any of the boundaries
			// then that is the one and only intersection
			for (int j = 0; j < 4; j++) {
			    ON_Interval a, b;
			    if (!coincident_line_intervals(line, boundary[j], isect_tol, a, b) ||
				line.PointAt(a[0]).DistanceTo(line.PointAt(a[1])) <= isect_tol)
				continue;

			    event.m_type = ON_X_EVENT::csx_overlap;
			    for (int end = 0; end < 2; ++end) {
				event.m_A[end] = line.PointAt(a[end]);
				event.m_B[end] = boundary[j].PointAt(b[end]);
				event.m_a[end] = i->first->m_t.ParameterAt(a[end]);
				boundary_t_to_uv(event.m_b[2 * end], event.m_b[2 * end + 1],
				    i->second, j, b[end]);
			    }
			    tmp_x.Append(event);
			    ++intersections;
			    break;
			}

			if (intersections > 0) {
			    continue;
			}

			// having ruled out a boundary overlap, there
			// must be one intersection point inside the
			// boundary of the surface, and another either
			// inside or on the boundary
			//
			// first we check the endpoints of the line segment (PSI)
			ON_ClassArray<ON_PX_EVENT> px_event1, px_event2;
			if (ON_Intersect(line.from, *surfaceB, px_event1, isect_tol, 0, 0, treeB)) {
			    event.m_A[intersections] = line.from;
			    event.m_B[intersections] = px_event1[0].m_B;
			    event.m_a[intersections] = i->first->m_t.Min();
			    event.m_b[2 * intersections] = px_event1[0].m_b[0];
			    event.m_b[2 * intersections + 1] = px_event1[0].m_b[1];
			    intersections++;
			}
			if (ON_Intersect(line.to, *surfaceB, px_event2, isect_tol, 0, 0, treeB)) {
			    event.m_A[intersections] = line.to;
			    event.m_B[intersections] = px_event2[0].m_B;
			    event.m_a[intersections] = i->first->m_t.Max();
			    event.m_b[2 * intersections] = px_event2[0].m_b[0];
			    event.m_b[2 * intersections + 1] = px_event2[0].m_b[1];
			    intersections++;
			}

			// then we check the intersection of the line segment
			// and the boundaries of the surface (CCI)
			for (int j = 0; j < 4; j++) {
			    double t1, t2;
			    if (intersect_line_segments(line, boundary[j], isect_tol, t1, t2, false)) {
				int k;
				for (k = 0; k < line_t.Count(); k++) {
				    // Check duplication
				    if (ON_NearZero(t1 - line_t[k])) {
					break;
				    }
				}
				if (k == line_t.Count()) {
				    line_t.Append(t1);
				    boundary_t.Append(t2);
				    boundary_index.Append(j);
				}
			    }
			}
			int count = line_t.Count();

			for (int j = 0; j < count && intersections < 2; j++) {
			    ON_3dPoint line_pt = line.PointAt(line_t[j]);

			    if (intersections > 0 &&
				event.m_A[0].DistanceTo(line_pt) < isect_tol)
			    {
				// skip duplicate intersection point
				continue;
			    }

			    // convert from the boxes' domain to the whole surface's domain
			    double surf_u = 0.0, surf_v = 0.0;
			    boundary_t_to_uv(surf_u, surf_v, i->second,
					     boundary_index[j], boundary_t[j]);

			    event.m_A[intersections] = line_pt;
			    event.m_B[intersections] = surfaceB->PointAt(surf_u, surf_v);
			    event.m_a[intersections] = i->first->m_t.ParameterAt(line_t[j]);
			    event.m_b[2 * intersections] = surf_u;
			    event.m_b[2 * intersections + 1] = surf_v;
			    ++intersections;
			}

			// generate an ON_X_EVENT
			if (intersections == 0) {
			    continue;
			}

			if (intersections == 1) {
			    event.m_type = ON_X_EVENT::csx_point;
			    event.m_A[1] = event.m_A[0];
			    event.m_B[1] = event.m_B[0];
			    event.m_a[1] = event.m_a[0];
			    event.m_b[2] = event.m_b[0];
			    event.m_b[3] = event.m_b[1];
			} else {
			    event.m_type = ON_X_EVENT::csx_overlap;
			    if (event.m_a[0] > event.m_a[1]) {
				std::swap(event.m_A[0], event.m_A[1]);
				std::swap(event.m_B[0], event.m_B[1]);
				std::swap(event.m_a[0], event.m_a[1]);
				std::swap(event.m_b[0], event.m_b[2]);
				std::swap(event.m_b[1], event.m_b[3]);
			    }
			}
			tmp_x.Append(event);
			continue;
		    } else {
			continue;
		    }
		} else {
		    // not parallel (not that this means cos_angle != 0), check intersection point
		    double cos_angle = fabs(ON_DotProduct(plane.Normal(), line.Direction())) / (plane.Normal().Length() * line.Direction().Length());
		    double distance = fabs(plane.DistanceTo(line.from));
		    double line_t = distance / cos_angle / line.Length();
		    if (line_t > 1.0 + t_tol) {
			continue;
		    }
		    ON_3dPoint intersection = line.from + line.Direction() * line_t;
		    ON_ClassArray<ON_PX_EVENT> px_event;
		    if (!ON_Intersect(intersection, *(i->second->m_surf), px_event, isect_tol, 0, 0, treeB)) {
			continue;
		    }

		    XEventProxy event(ON_X_EVENT::csx_point);
		    event.SetAPoint(intersection);
		    event.SetBPoint(px_event[0].m_B);
		    event.SetACurveParameter(i->first->m_t.ParameterAt(line_t));
		    event.SetBSurfaceParameter(px_event[0].m_b.x, px_event[0].m_b.y);
		    tmp_x.Append(event.Event());
		}
	    }
	}

	// Either Newton seed can diverge, especially at a stationary point
	// of the signed distance to a plane.  Only paired, verified points
	// can define an overlap.  Keep a single good root from either end.
	struct Candidate {
	    double t, u, v;
	    ON_3dPoint curve_point, surface_point;
	};
	Candidate hits[2];
	int count = 0;
	for (double seed : {i->first->m_t.Min(), i->first->m_t.Max()}) {
	    Candidate &hit = hits[count];
	    hit.t = seed;
	    hit.u = i->second->m_u.Mid();
	    hit.v = i->second->m_v.Mid();
	    if (!newton_csi(hit.t, hit.u, hit.v, curveA, surfaceB, isect_tol, rootB, seeds))
		continue;

	    hit.curve_point = curveA->PointAt(hit.t);
	    hit.surface_point = surfaceB->PointAt(hit.u, hit.v);
	    if (!hit.curve_point.IsValid() || !hit.surface_point.IsValid() ||
		hit.curve_point.DistanceTo(hit.surface_point) >= isect_tol)
		continue;
	    if (count && hits[0].curve_point.DistanceTo(hit.curve_point) < isect_tol &&
		hits[0].surface_point.DistanceTo(hit.surface_point) < isect_tol)
		continue;
	    ++count;
	}

	if (count == 2) {
	    if (hits[0].t > hits[1].t)
		std::swap(hits[0], hits[1]);
	    const Candidate &first = hits[0];
	    const Candidate &last = hits[1];
	    const ON_Interval interval(first.t, last.t);
	    if (on_surface(interval.Mid()) &&
		(i->first->m_t.Includes(interval) ||
		    check_splits(check_splits, *rootA, interval)))
	    {
		XEventProxy event(ON_X_EVENT::csx_overlap);
		event.SetAPoints(first.curve_point, last.curve_point);
		event.SetBPoints(first.surface_point, last.surface_point);
		event.SetAOverlapRange(first.t, last.t);
		event.SetBSurfaceParameters(first.u, first.v, last.u, last.v);
		tmp_x.Append(event.Event());
		continue;
	    }
	}

	for (int j = 0; j < count; ++j) {
	    const Candidate &hit = hits[j];
	    XEventProxy event(ON_X_EVENT::csx_point);
	    event.SetAPoint(hit.curve_point);
	    event.SetBPoint(hit.surface_point);
	    event.SetACurveParameter(hit.t);
	    event.SetBSurfaceParameter(hit.u, hit.v);
	    tmp_x.Append(event.Event());
	}
    }

    ON_SimpleArray<ON_X_EVENT> points, overlap;
    // use an O(n^2) naive approach to eliminate duplications
    for (int i = 0; i < tmp_x.Count(); i++) {
	int j;
	if (tmp_x[i].m_type == ON_X_EVENT::csx_overlap) {
	    overlap.Append(tmp_x[i]);
	    continue;
	}
	// csx_point
	for (j = 0; j < points.Count(); j++) {
	    if (tmp_x[i].m_A[0].DistanceTo(points[j].m_A[0]) < isect_tol
		&& tmp_x[i].m_A[1].DistanceTo(points[j].m_A[1]) < isect_tol
		&& tmp_x[i].m_B[0].DistanceTo(points[j].m_B[0]) < isect_tol
		&& tmp_x[i].m_B[1].DistanceTo(points[j].m_B[1]) < isect_tol) {
		break;
	    }
	}
	if (j == points.Count()) {
	    points.Append(tmp_x[i]);
	}
    }

    // merge the overlap events that are continuous
    ON_X_EVENT pending;
    ON_3dPointArray ptarrayB;
    const auto emit_overlap = [&]() {
	// The public curve query reports intervals within overlap tolerance.
	// SSI would promote that interval to a cut and suppress the very
	// points that show the isocurve crossing the other surface.
	if (use == CurveSurfaceUse::SurfaceSection) {
	    for (int i = 0; i < points.Count(); ++i) {
		const ON_X_EVENT &point = points[i];
		if (point.m_a[0] >= pending.m_a[0] - t_tol &&
		    point.m_a[0] <= pending.m_a[1] + t_tol &&
		    csi_crossing(*curveA, *surfaceB, point)) {
		    ptarrayB.Empty();
		    return;
		}
	    }
	}
	std::unique_ptr<ON_Curve> aligned;
	if (!surfaceB_udomain && !surfaceB_vdomain)
	    aligned = align_overlap_at_seam(pending, *curveA, *surfaceB, u_tol, v_tol, isect_tol);
	x.Append(pending);
	if (overlap2d) {
	    if (aligned) {
		ovlp2d.push_back(aligned.release());
		ptarrayB.Empty();
		return;
	    }
	    ptarrayB.Append(ON_3dPoint(pending.m_b[2], pending.m_b[3], 0.0));
	    ON_PolylineCurve *polyline = new ON_PolylineCurve(ptarrayB);
	    polyline->ChangeDimension(2);
	    ovlp2d.push_back(curve_fitting(polyline));
	    ptarrayB.Empty();
	}
    };
    overlap.QuickSort(compare_by_m_a0);
    if (overlap.Count()) {
	pending = overlap[0];
	ptarrayB.Append(ON_3dPoint(pending.m_b[0], pending.m_b[1], 0.0));
	for (int i = 1; i < overlap.Count(); i++) {
	    if (pending.m_a[1] < overlap[i].m_a[0] - t_tol) {
		// Sorted starts exclude any later extension of this overlap.
		emit_overlap();
		if (overlap2d)
		    ptarrayB.Append(ON_3dPoint(overlap[i].m_b[0], overlap[i].m_b[1], 0.0));
		pending = overlap[i];
	    } else if (overlap[i].m_a[0] < pending.m_a[1] + t_tol) {
		if (overlap2d) {
		    ptarrayB.Append(ON_3dPoint(overlap[i].m_b[0], overlap[i].m_b[1], 0.0));
		}
		ON_Interval interval_u1(overlap[i].m_b[0], overlap[i].m_b[2]);
		ON_Interval interval_u2(pending.m_b[0], pending.m_b[2]);
		ON_Interval interval_v1(overlap[i].m_b[1], overlap[i].m_b[3]);
		ON_Interval interval_v2(pending.m_b[1], pending.m_b[3]);
		interval_u1.MakeIncreasing();
		interval_u1.m_t[0] -= u_tol;
		interval_u1.m_t[1] += u_tol;
		interval_v1.MakeIncreasing();
		interval_v1.m_t[0] -= v_tol;
		interval_v1.m_t[1] += v_tol;
		if (interval_u1.Intersection(interval_u2) && interval_v1.Intersection(interval_v2)) {
		    // If the uv rectangle of them intersects, it's considered overlap.
		    // need to merge: pending[j] = union(pending[j], overlap[i])
		    if (overlap[i].m_a[1] > pending.m_a[1]) {
			pending.m_a[1] = overlap[i].m_a[1];
			pending.m_b[2] = overlap[i].m_b[2];
			pending.m_b[3] = overlap[i].m_b[3];
			pending.m_A[1] = overlap[i].m_A[1];
			pending.m_B[1] = overlap[i].m_B[1];
		    }
		}
	    }
	}
	emit_overlap();
    }

    // The intersection points shouldn't be inside the overlapped parts.
    int overlap_events = x.Count();
    for (int i = 0; i < points.Count(); i++) {
	int j;
	for (j = original_count; j < overlap_events; j++) {
	    if (points[i].m_a[0] > x[j].m_a[0] - t_tol
		&& points[i].m_a[0] < x[j].m_a[1] + t_tol) {
		break;
	    }
	}
	if (j == overlap_events) {
	    x.Append(points[i]);
	    if (overlap2d) {
		ovlp2d.push_back(NULL);
	    }
	}
    }

    if (overlap2d) {
	for (size_t i = 0; i < ovlp2d.size(); i++) {
	    overlap2d->Append(ovlp2d[i]);
	}
    }

    if (treeA == NULL) {
	delete rootA;
    }
    if (treeB == NULL) {
	delete rootB;
    }
    return x.Count() - original_count;
}


int
ON_Intersect(const ON_Curve *curveA, const ON_Surface *surfaceB,
    ON_SimpleArray<ON_X_EVENT> &x, double isect_tol, double overlap_tol,
    const ON_Interval *curveA_domain, const ON_Interval *surfaceB_udomain,
    const ON_Interval *surfaceB_vdomain, ON_CurveArray *overlap2d,
    Subcurve *treeA, Subsurface *treeB)
{
    return intersect_curve_surface(curveA, surfaceB, x, isect_tol, overlap_tol,
	curveA_domain, surfaceB_udomain, surfaceB_vdomain, overlap2d,
	treeA, treeB, CurveSurfaceUse::Proximity);
}


/**
 * Surface-surface intersections (SSI)
 *
 * approach:
 *
 * - Generate the bounding box of the two surfaces.
 *
 * - If their bounding boxes intersect:
 *
 * -- Split the two surfaces, both into four parts, and calculate the
 *    sub-surfaces' bounding boxes.
 *
 * -- Calculate the intersection of sub-surfaces' bboxes, if they do
 *    intersect, go deeper with splitting surfaces and smaller bboxes,
 *    otherwise trace back.
 *
 * - After getting the intersecting bboxes, approximate the surface
 *   inside the bbox as two triangles, and calculate the intersection
 *   points of the triangles (both in 3d space and two surfaces' UV
 *   space).
 *
 * - If an intersection point is accurate enough (within the tolerance),
 *   we append it to the list. Otherwise, we use Newton-Raphson iterations
 *   to solve an under-determined system to get an more accurate inter-
 *   section point.
 *
 * - Fit the intersection points into polyline curves, and then to NURBS
 *   curves. Points with distance less than max_dist are considered in
 *   one curve. Points that cannot be fitted to a curve are regarded as
 *   single points.
 *
 * - Linear fittings and conic fittings are done to simplify the curves'
 *   representations.
 *
 * - Note: the overlap cases are handled at the beginning separately.
 *
 * See: Adarsh Krishnamurthy, Rahul Khardekar, Sara McMains, Kirk Haller,
 * and Gershon Elber. 2008.
 * Performing efficient NURBS modeling operations on the GPU.
 * In Proceedings of the 2008 ACM symposium on Solid and physical modeling
 * (SPM '08). ACM, New York, NY, USA, 257-268. DOI=10.1145/1364901.1364937
 * http://doi.acm.org/10.1145/1364901.1364937
 */
struct Triangle {
    ON_3dPoint a, b, c;
    ON_2dPoint a_2d, b_2d, c_2d;
    inline void CreateFromPoints(ON_3dPoint &pA, ON_3dPoint &pB, ON_3dPoint &pC)
    {
	a = pA;
	b = pB;
	c = pC;
    }
    ON_3dPoint BarycentricCoordinate(const ON_3dPoint &pt) const
    {
	double x, y, z, pivot_ratio;
	if (ON_Solve2x2(a[0] - c[0], b[0] - c[0], a[1] - c[1], b[1] - c[1], pt[0] - c[0], pt[1] - c[1], &x, &y, &pivot_ratio) == 2) {
	    return ON_3dPoint(x, y, 1 - x - y);
	}
	if (ON_Solve2x2(a[0] - c[0], b[0] - c[0], a[2] - c[2], b[2] - c[2], pt[0] - c[0], pt[2] - c[2], &x, &z, &pivot_ratio) == 2) {
	    return ON_3dPoint(x, 1 - x - z, z);
	}
	if (ON_Solve2x2(a[1] - c[1], b[1] - c[1], a[2] - c[2], b[2] - c[2], pt[1] - c[1], pt[2] - c[2], &y, &z, &pivot_ratio) == 2) {
	    return ON_3dPoint(1 - y - z, y, z);
	}
	return ON_3dPoint::UnsetPoint;
    }
    void GetLineSegments(ON_Line line[3]) const
    {
	line[0] = ON_Line(a, b);
	line[1] = ON_Line(a, c);
	line[2] = ON_Line(b, c);
    }
};


static bool
triangle_intersection(const struct Triangle &triA, const struct Triangle &triB, ON_3dPoint &center)
{
    ON_Plane plane_a(triA.a, triA.b, triA.c);
    ON_Plane plane_b(triB.a, triB.b, triB.c);
    ON_Line intersect;
    if (plane_a.Normal().IsParallelTo(plane_b.Normal())) {
	if (!ON_NearZero(plane_a.DistanceTo(plane_b.origin))) {
	    // parallel
	    return false;
	}
	// the two triangles are in the same plane
	ON_3dPoint pt(0.0, 0.0, 0.0);
	int count = 0;
	ON_Line lineA[3], lineB[3];
	triA.GetLineSegments(lineA);
	triB.GetLineSegments(lineB);
	for (int i = 0; i < 3; i++) {
	    for (int j = 0; j < 3; j++) {
		double t_a, t_b;
		if (ON_IntersectLineLine(lineA[i], lineB[j], &t_a, &t_b, ON_ZERO_TOLERANCE, true)) {
		    // we don't care if they are parallel or coincident
		    pt += lineA[i].PointAt(t_a);
		    count++;
		}
	    }
	}
	if (!count) {
	    return false;
	}
	center = pt / count;
	return true;
    }

    if (!ON_Intersect(plane_a, plane_b, intersect)) {
	return false;
    }
    ON_3dVector line_normal = ON_CrossProduct(plane_a.Normal(), intersect.Direction());

    // dpi - >0: one side of the line, <0: another side, ==0: on the line
    double dp1 = ON_DotProduct(triA.a - intersect.from, line_normal);
    double dp2 = ON_DotProduct(triA.b - intersect.from, line_normal);
    double dp3 = ON_DotProduct(triA.c - intersect.from, line_normal);

    int points_on_one_side = (dp1 >= ON_ZERO_TOLERANCE) + (dp2 >= ON_ZERO_TOLERANCE) + (dp3 >= ON_ZERO_TOLERANCE);
    if (points_on_one_side == 0 || points_on_one_side == 3) {
	return false;
    }

    line_normal = ON_CrossProduct(plane_b.Normal(), intersect.Direction());
    double dp4 = ON_DotProduct(triB.a - intersect.from, line_normal);
    double dp5 = ON_DotProduct(triB.b - intersect.from, line_normal);
    double dp6 = ON_DotProduct(triB.c - intersect.from, line_normal);
    points_on_one_side = (dp4 >= ON_ZERO_TOLERANCE) + (dp5 >= ON_ZERO_TOLERANCE) + (dp6 >= ON_ZERO_TOLERANCE);
    if (points_on_one_side == 0 || points_on_one_side == 3) {
	return false;
    }

    double t[4];
    int count = 0;
    double t1, t2;
    // dpi*dpj <= 0 - the corresponding points are on different sides,
    // or at least one of them is on the intersection line
    // - the line segment between them is intersected by the plane-plane
    // intersection line
    if (dp1 * dp2 < ON_ZERO_TOLERANCE) {
	intersect.ClosestPointTo(triA.a, &t1);
	intersect.ClosestPointTo(triA.b, &t2);
	double d1 = triA.a.DistanceTo(intersect.PointAt(t1));
	double d2 = triA.b.DistanceTo(intersect.PointAt(t2));
	if (!ZERO(d1 + d2)) {
	    t[count++] = t1 + d1 / (d1 + d2) * (t2 - t1);
	}
    }
    if (dp1 * dp3 < ON_ZERO_TOLERANCE) {
	intersect.ClosestPointTo(triA.a, &t1);
	intersect.ClosestPointTo(triA.c, &t2);
	double d1 = triA.a.DistanceTo(intersect.PointAt(t1));
	double d2 = triA.c.DistanceTo(intersect.PointAt(t2));
	if (!ZERO(d1 + d2)) {
	    t[count++] = t1 + d1 / (d1 + d2) * (t2 - t1);
	}
    }
    if (dp2 * dp3 < ON_ZERO_TOLERANCE && count != 2) {
	intersect.ClosestPointTo(triA.b, &t1);
	intersect.ClosestPointTo(triA.c, &t2);
	double d1 = triA.b.DistanceTo(intersect.PointAt(t1));
	double d2 = triA.c.DistanceTo(intersect.PointAt(t2));
	if (!ZERO(d1 + d2)) {
	    t[count++] = t1 + d1 / (d1 + d2) * (t2 - t1);
	}
    }
    if (count != 2) {
	return false;
    }
    if (dp4 * dp5 < ON_ZERO_TOLERANCE) {
	intersect.ClosestPointTo(triB.a, &t1);
	intersect.ClosestPointTo(triB.b, &t2);
	double d1 = triB.a.DistanceTo(intersect.PointAt(t1));
	double d2 = triB.b.DistanceTo(intersect.PointAt(t2));
	if (!ZERO(d1 + d2)) {
	    t[count++] = t1 + d1 / (d1 + d2) * (t2 - t1);
	}
    }
    if (dp4 * dp6 < ON_ZERO_TOLERANCE) {
	intersect.ClosestPointTo(triB.a, &t1);
	intersect.ClosestPointTo(triB.c, &t2);
	double d1 = triB.a.DistanceTo(intersect.PointAt(t1));
	double d2 = triB.c.DistanceTo(intersect.PointAt(t2));
	if (!ZERO(d1 + d2)) {
	    t[count++] = t1 + d1 / (d1 + d2) * (t2 - t1);
	}
    }
    if (dp5 * dp6 < ON_ZERO_TOLERANCE && count != 4) {
	intersect.ClosestPointTo(triB.b, &t1);
	intersect.ClosestPointTo(triB.c, &t2);
	double d1 = triB.b.DistanceTo(intersect.PointAt(t1));
	double d2 = triB.c.DistanceTo(intersect.PointAt(t2));
	if (!ZERO(d1 + d2)) {
	    t[count++] = t1 + d1 / (d1 + d2) * (t2 - t1);
	}
    }
    if (count != 4) {
	return false;
    }
    if (t[0] > t[1]) {
	std::swap(t[1], t[0]);
    }
    if (t[2] > t[3]) {
	std::swap(t[3], t[2]);
    }
    double left = std::max(t[0], t[2]);
    double right = std::min(t[1], t[3]);
    if (left > right) {
	return false;
    }
    center = intersect.PointAt((left + right) / 2);
    return true;
}


static void
add_points_to_closed_seams(
    const ON_Surface *surfA,
    const ON_Surface *surfB,
    ON_3dPointArray &curvept,
    ON_2dPointArray &curve_uvA,
    ON_2dPointArray &curve_uvB)
{

    if (!curve_uvA.Count() || !curve_uvB.Count()) {
	return;
    }

    for (int i = 0; i < 4; ++i) {
	int dir = i % 2;
	bool doA = i < 2;

	bool is_closed = (doA ? surfA : surfB)->IsClosed(dir);
	if (!is_closed) {
	    continue;
	}
	const ON_Interval domain = (doA ? surfA : surfB)->Domain(dir);
	double dmin = domain.Min();
	double dmax = domain.Max();

	int orig_count = curvept.Count();
	for (int j = 0; j < orig_count; ++j) {
	    ON_2dPoint uvA = curve_uvA[j];
	    ON_2dPoint uvB = curve_uvB[j];
	    double &dval = (doA ? uvA : uvB)[dir];

	    // if this uv point is NEAR the closed seam, add a new
	    // point ON the seam with the same 3D coordinates
	    if (ON_NearZero(dval - dmin)) {
		dval = dmax;
	    } else if (ON_NearZero(dval - dmax)) {
		dval = dmin;
	    } else {
		continue;
	    }
	    curvept.Append(curvept[j]);
	    curve_uvA.Append(uvA);
	    curve_uvB.Append(uvB);
	}
    }
}


enum class SSISolve { Native, Normalized, PivotedQR };


// Reserve most of the distance budget for the chord joining two
// samples. Limit the displacement due to each sample's residual.
static constexpr double SSI_SOLVE_FRACTION = 0.25;


static bool
solve_ssi_parameters(double &uA, double &vA, double &uB, double &vB,
    const ON_Surface *surfA, const ON_Surface *surfB, double isect_tol,
    SSISolve method)
{
    ON_3dPoint pointA, pointB;

    // Equations:
    //   x_a(uA, vA) - x_b(uB, vB) = 0
    //   y_a(uA, vA) - y_b(uB, vB) = 0
    //   z_a(uA, vA) - z_b(uB, vB) = 0
    // It's an under-determined system. We use Moore-Penrose pseudoinverse:
    // pinv(A) = transpose(A) * inv(A * transpose(A)) (A is a 3x4 Jacobian)
    // A * pinv(A) = I_3
    //
    // The pseudoinverse minimizes the length of the parameter step.
    // To measure that step in fractions of the domains, scale the
    // Jacobian columns and map the correction back to native UV.
    const bool normalized = method != SSISolve::Native;
    const double au = normalized ? surfA->Domain(0).Length() : 1.0;
    const double av = normalized ? surfA->Domain(1).Length() : 1.0;
    const double bu = normalized ? surfB->Domain(0).Length() : 1.0;
    const double bv = normalized ? surfB->Domain(1).Length() : 1.0;
    for (int iteration = 0; iteration < SSI_MAX_ITERATIONS; ++iteration) {
	ON_3dVector deriv_uA, deriv_vA, deriv_uB, deriv_vB;
	if (!surfA->Ev1Der(uA, vA, pointA, deriv_uA, deriv_vA) ||
	    !surfB->Ev1Der(uB, vB, pointB, deriv_uB, deriv_vB))
	    return false;
	brep_newton::Matrix<3, 4> j;
	brep_newton::Matrix<3, 1> f;
	brep_newton::Matrix<4, 1> delta;
	for (int i = 0; i < 3; i++) {
	    j[i][0] = deriv_uA[i] * au;
	    j[i][1] = deriv_vA[i] * av;
	    j[i][2] = -deriv_uB[i] * bu;
	    j[i][3] = -deriv_vB[i] * bv;
	    f[i][0] = pointA[i] - pointB[i];
	}
	const auto step = brep_newton::surface_step(j, f, delta, method == SSISolve::PivotedQR);
	if (step == brep_newton::SurfaceStep::Failed)
	    break;
	const double u = uA - delta[0][0] * au, v = vA - delta[1][0] * av;
	const double s = uB - delta[2][0] * bu, t = vB - delta[3][0] * bv;
	if (step == brep_newton::SurfaceStep::QR) {
	    // A reliable linear solve can still jump off the patch or
	    // increase the nonlinear residual near a grazing contact.
	    ON_3dPoint a, b;
	    if (!surfA->Domain(0).Includes(u) || !surfA->Domain(1).Includes(v) ||
		!surfB->Domain(0).Includes(s) || !surfB->Domain(1).Includes(t) ||
		!surfA->EvPoint(u, v, a) || !surfB->EvPoint(s, t, b) ||
		!a.IsValid() || !b.IsValid() || !(a.DistanceTo(b) < pointA.DistanceTo(pointB)))
		break;
	}
	uA = u;
	vA = v;
	uB = s;
	vB = t;
	if (fabs(delta[0][0]) + fabs(delta[1][0]) +
	    fabs(delta[2][0]) + fabs(delta[3][0]) <= ON_ZERO_TOLERANCE)
	    break;
    }

    // make sure the solution is inside the domains
    uA = std::min(uA, surfA->Domain(0).Max());
    uA = std::max(uA, surfA->Domain(0).Min());
    vA = std::min(vA, surfA->Domain(1).Max());
    vA = std::max(vA, surfA->Domain(1).Min());
    uB = std::min(uB, surfB->Domain(0).Max());
    uB = std::max(uB, surfB->Domain(0).Min());
    vB = std::min(vB, surfB->Domain(1).Max());
    vB = std::max(vB, surfB->Domain(1).Min());

    pointA = surfA->PointAt(uA, vA);
    pointB = surfB->PointAt(uB, vB);
    return (pointA.DistanceTo(pointB) < isect_tol) && !std::isnan(uA) && !std::isnan(vA) && !std::isnan(uB) && !std::isnan(vB);
}


static bool
newton_ssi(double &uA, double &vA, double &uB, double &vB,
    const ON_Surface *surfA, const ON_Surface *surfB, double isect_tol,
    SSISolve method = SSISolve::Native)
{
    const ON_3dPoint a = surfA->PointAt(uA, vA);
    const ON_3dPoint b = surfB->PointAt(uB, vB);
    const double gap = a.DistanceTo(b);
    if (!(gap < isect_tol))
	return solve_ssi_parameters(uA, vA, uB, vB, surfA, surfB, isect_tol, method);

    // At shallow crossings the positional error can approach the
    // residual divided by the sine of the crossing angle. Keep an
    // accepted seed if polishing fails or leaves that band.
    ON_3dVector first, second;
    if (gap <= ON_ZERO_TOLERANCE || !surfA->EvNormal(uA, vA, first) ||
	!surfB->EvNormal(uB, vB, second))
	return true;
    const double slope = ON_CrossProduct(first, second).Length();
    if (!(slope > std::sin(ANGLE_TOL)) || gap < SSI_SOLVE_FRACTION * isect_tol * slope)
	return true;
    double u = uA, v = vA, s = uB, t = vB;
    if (solve_ssi_parameters(u, v, s, t, surfA, surfB, gap, method) &&
	surfA->PointAt(u, v).DistanceTo(a) <= isect_tol / slope &&
	surfB->PointAt(s, t).DistanceTo(b) <= isect_tol / slope) {
	uA = u;
	vA = v;
	uB = s;
	vB = t;
    }
    return true;
}


// On a narrow strip a small native parameter step can leave the
// entire surface. Keep local solutions, since changing the metric
// can also move a good sample along the intersection. If the solve
// fails or travels more than one subdivision cell, try again from
// the triangle seed and prefer the nearer solution in cell units.
static bool
refine_ssi_seed(ON_2dPoint &a, ON_2dPoint &b,
    const ON_Surface *surfA, const ON_Surface *surfB,
    const Subsurface &partA, const Subsurface &partB, double tolerance)
{
    const ON_2dPoint seedA = a, seedB = b;
    const auto motion = [&](const ON_2dPoint &uv, const ON_2dPoint &st) {
	return std::max({fabs(uv.x - seedA.x) / partA.m_u.Length(),
	    fabs(uv.y - seedA.y) / partA.m_v.Length(),
	    fabs(st.x - seedB.x) / partB.m_u.Length(),
	    fabs(st.y - seedB.y) / partB.m_v.Length()});
    };
    const bool found = newton_ssi(a.x, a.y, b.x, b.y, surfA, surfB, tolerance);
    const double distance = found ? motion(a, b) : ON_DBL_MAX;
    if (distance <= 1.0)
	return true;

    // On nearly coincident surfaces two accurate solves can select
    // different branches. Preserve a successful solve in either
    // metric. Only recover a failed seed with QR in domain fractions,
    // and require the new point to stay within one subdivision cell.
    for (const auto method : {SSISolve::Normalized, SSISolve::PivotedQR}) {
	ON_2dPoint uv = seedA, st = seedB;
	if (!newton_ssi(uv.x, uv.y, st.x, st.y, surfA, surfB, tolerance, method)) {
	    if (found)
		return true;
	    continue;
	}
	const double travel = motion(uv, st);
	if (method == SSISolve::PivotedQR && !(travel <= 1.0))
	    return false;
	if (travel >= distance)
	    return found;
	a = uv;
	b = st;
	return true;
    }
    return false;
}


struct SSIPolylineSample {
    ON_3dPoint point;
    ON_2dPoint a, b;
};


// On a long surface, distinct samples can fall within the polyline
// coincidence test in UV. Preserve the knots shared with the model
// curve by using the exact degree-one spline in that chart. A truly
// collapsed span must still fail the usual curve validity checks.
static ON_Curve *
ssi_parameter_curve(const ON_3dPointArray &points)
{
    std::unique_ptr<ON_PolylineCurve> curve(new ON_PolylineCurve(points));
    curve->ChangeDimension(2);
    if (curve->IsValid())
	return curve.release();

    for (int i = 1; i < points.Count(); ++i) {
	if (!(points[i].DistanceTo(points[i - 1]) > ON_EPSILON))
	    return curve.release();
    }
    std::unique_ptr<ON_NurbsCurve> spline(new ON_NurbsCurve);
    if (curve->GetNurbForm(*spline) == 1 && spline->IsValid())
	return spline.release();
    return curve.release();
}


// A linear ruling with equal weights and a common translation at
// every control pair is an extrusion over the entire profile. Trimming
// can round the two copies of a rational weight one step apart.
static bool
ssi_extrusion_vector(const ON_Surface &surface, double roundoff,
    ON_3dVector &translation)
{
    const ON_NurbsSurface *nurbs = ON_NurbsSurface::Cast(&surface);
    if (!nurbs)
	return false;
    const int ruling = nurbs->Degree(0) == 1 ? 0 : 1;
    if (nurbs->Degree(ruling) != 1 || nurbs->CVCount(ruling) != 2)
	return false;

    for (int i = 0; i < nurbs->CVCount(1 - ruling); ++i) {
	const int u = ruling ? i : 0;
	const int v = ruling ? 0 : i;
	const int end_u = ruling ? i : 1;
	const int end_v = ruling ? 1 : i;
	ON_3dPoint a, b;
	if (!nurbs->GetCV(u, v, a) || !nurbs->GetCV(end_u, end_v, b) ||
	    !NEAR_EQUAL(nurbs->Weight(u, v), nurbs->Weight(end_u, end_v),
		ON_EPSILON * std::fabs(nurbs->Weight(u, v))))
	    return false;
	if (!i)
	    translation = b - a;
	else if ((b - a - translation).Length() > roundoff)
	    return false;
    }
    return translation.Length() > roundoff;
}


// Away from overlaps, two parallel extrusions intersect only along
// their common ruling direction. A failed midpoint solve across these
// lines must not leave a chord joining distinct branches.
static bool
ssi_crosses_rulings(const ON_Surface &a, const ON_Surface &b,
    const ON_3dVector &step, double tolerance)
{
    const double roundoff = std::min(tolerance, ON_ZERO_TOLERANCE);
    ON_3dVector first, second;
    if (!ssi_extrusion_vector(a, roundoff, first) ||
	!ssi_extrusion_vector(b, roundoff, second))
	return false;
    if (first.Length() > second.Length())
	std::swap(first, second);
    return first.Unitize() && ON_CrossProduct(first, second).Length() <= roundoff &&
	ON_CrossProduct(first, step).Length() > tolerance;
}


// Signed rates of departure from the peer tangent plane per unit of
// model distance along each parameter direction.
static bool
ssi_normal_rates(const ON_Surface &patch, const ON_2dPoint &uv,
    const ON_Surface &peer, const ON_2dPoint &other, ON_2dVector &rates)
{
    ON_3dPoint point;
    ON_3dVector du, dv, normal;
    if (!patch.Ev1Der(uv.x, uv.y, point, du, dv) ||
	!peer.EvNormal(other.x, other.y, normal) ||
	!du.Unitize() || !dv.Unitize())
	return false;

    rates.Set(du * normal, dv * normal);
    return true;
}


// At grazing incidence a small distance between two patches can
// correspond to a large displacement on the patch.  An unconverged
// boundary sample there can create an extra branch.  Try solving on the
// rim before discarding such a sample.  Leave overlaps and singular
// parameterizations to their respective classifiers.
static bool
ssi_unresolved_rim_sample(const ON_Surface &patch, const ON_2dPoint &uv,
    const ON_Surface &peer, const ON_2dPoint &other, double tolerance)
{
    for (int fixed = 0; fixed < 2; ++fixed) {
	const double t = patch.Domain(fixed).NormalizedParameterAt(uv[fixed]);
	if ((!ON_NearZero(t) && !ON_NearZero(1.0 - t)) || patch.IsClosed(fixed))
	    continue;

	ON_3dPoint point;
	ON_3dVector derivatives[2], other_normal;
	if (!patch.Ev1Der(uv.x, uv.y, point, derivatives[0], derivatives[1]) ||
	    !peer.EvNormal(other.x, other.y, other_normal))
	    continue;

	const double separation = (point - peer.PointAt(other.x, other.y)) * other_normal;
	if (std::fabs(separation) <= ON_ZERO_TOLERANCE)
	    continue;

	// Resolve the peer normal along the rim and perpendicular to it
	// in the tangent plane. The parameter axes need not be orthogonal.
	const int along = 1 - fixed;
	ON_3dVector tangent = derivatives[along];
	ON_3dVector inward = derivatives[fixed];
	if (!tangent.Unitize() || !inward.Unitize())
	    continue;
	inward -= (inward * tangent) * tangent;
	if (inward.IsTiny(ON_SQRT_EPSILON) || !inward.Unitize())
	    continue;
	if (ON_NearZero(1.0 - t))
	    inward.Reverse();

	// Allow a crossing just inside the rim. If the fastest approach
	// points outside the patch, only motion along the rim can close
	// the gap at first order.
	const double along_rate = tangent * other_normal;
	const double inward_rate = inward * other_normal;
	const double slope = std::hypot(along_rate, inward_rate);
	const double approach = separation * inward_rate > 0.0 ? std::fabs(along_rate) : slope;
	if (ON_NearZero(slope) || std::fabs(separation) <= tolerance * approach)
	    continue;

	std::unique_ptr<ON_Curve> edge(patch.IsoCurve(along, uv[fixed]));
	double s = uv[along], u = other.x, v = other.y;
	if (edge && edge->PointAt(s).DistanceTo(point) <= tolerance &&
	    (!refine_csi(s, u, v, edge.get(), &peer, tolerance) ||
	    edge->PointAt(s).DistanceTo(peer.PointAt(u, v)) > ON_ZERO_TOLERANCE ||
	    edge->PointAt(s).DistanceTo(point) > tolerance))
	    return true;
    }
    return false;
}


// Subdivision leaves affine planes intact.  A short transverse section
// can therefore span a whole parameter direction in only a few samples.
// Identify branches by the sign of the peer normal along the other axis.
// Only trust that sign when each branch has one crossing on each opposite
// side of the strip and interior support.  Multiple crossings of the same
// sign are ambiguous.
static std::vector<int>
ssi_planar_crossings(const ON_Surface &plane, const ON_2dPointArray &uv,
    const ON_Surface &peer, const ON_2dPointArray &other, int direction,
    double transverse_limit)
{
    if (uv.Count() < 3)
	return {};
    const int transverse = 1 - direction;
    double low = uv[0][transverse];
    double high = low;
    for (int i = 1; i < uv.Count(); ++i) {
	low = std::min(low, uv[i][transverse]);
	high = std::max(high, uv[i][transverse]);
	if (high - low >= transverse_limit)
	    return {};
    }

    struct Crossing {
	int starts = 0;
	int ends = 0;
	int interior = 0;
    } crossings[2];
    std::vector<int> branches;
    branches.reserve(uv.Count());
    const ON_Interval domain = plane.Domain(direction);
    for (int i = 0; i < uv.Count(); ++i) {
	ON_2dVector rates;
	if (!ssi_normal_rates(plane, uv[i], peer, other[i], rates) ||
	    ON_NearZero(rates[transverse]))
	    return {};
	const int branch = rates[transverse] > 0.0 ? 1 : 0;
	branches.push_back(branch);
	Crossing &crossing = crossings[branch];
	const double t = domain.NormalizedParameterAt(uv[i][direction]);
	if (ON_NearZero(t))
	    ++crossing.starts;
	else if (ON_NearZero(1.0 - t))
	    ++crossing.ends;
	else
	    ++crossing.interior;
    }
    for (const Crossing &crossing : crossings) {
	if (!crossing.starts && !crossing.ends && !crossing.interior)
	    continue;
	if (crossing.starts != 1 || crossing.ends != 1 || !crossing.interior)
	    return {};
    }
    return branches;
}


// If the side of the parameter rectangle crosses the peer surface,
// the intersection must end here in this UV chart, even at a periodic
// seam.  A tangential touch can still be part of a closed loop.
static bool
ssi_crosses_boundary(const ON_Surface &patch, const ON_2dPoint &uv,
    const ON_Surface &peer, const ON_2dPoint &other)
{
    for (int fixed = 0; fixed < 2; ++fixed) {
	const double t = patch.Domain(fixed).NormalizedParameterAt(uv[fixed]);
	if (!ON_NearZero(t) && !ON_NearZero(1.0 - t))
	    continue;

	ON_2dVector rates;
	if (ssi_normal_rates(patch, uv, peer, other, rates) &&
	    !ON_NearZero(rates[1 - fixed]))
	    return true;
    }
    return false;
}


// The intersection tangent is perpendicular to the peer normal.  Its
// cross-boundary component has the sign of -step * along / across.
static bool
ssi_step_exits_patch(const ON_Surface &patch, const ON_2dPoint &uv,
    const ON_Surface &peer, const ON_2dPoint &other, int fixed, bool lower,
    double step)
{
    ON_2dVector rates;
    if (!ssi_normal_rates(patch, uv, peer, other, rates) ||
	ON_NearZero(rates.x) || ON_NearZero(rates.y))
	return false;

    const double direction = step * rates[1 - fixed] * rates[fixed];
    return lower ? direction > 0.0 : direction < 0.0;
}


// Two nearby samples on the same patch boundary can be the ends of
// different arcs.  Check the intersection tangent at both ends before
// spanning the gap.  Even on a periodic surface the continuation past
// a seam belongs on the opposite side of the parameter rectangle.
static bool
ssi_exits_patch(const ON_Surface &patch, const ON_2dPoint &from,
    const ON_2dPoint &to, const ON_Surface &peer, const ON_2dPoint &peer_from,
    const ON_2dPoint &peer_to)
{
    for (int fixed = 0; fixed < 2; ++fixed) {
	const ON_Interval domain = patch.Domain(fixed);
	const double start = domain.NormalizedParameterAt(from[fixed]);
	const double end = domain.NormalizedParameterAt(to[fixed]);
	const bool lower = ON_NearZero(start) && ON_NearZero(end);
	const bool upper = ON_NearZero(1.0 - start) && ON_NearZero(1.0 - end);
	if (!lower && !upper)
	    continue;

	const int along = 1 - fixed;
	const double step = to[along] - from[along];
	if (ssi_step_exits_patch(patch, from, peer, peer_from, fixed, lower, step) &&
	    ssi_step_exits_patch(patch, to, peer, peer_to, fixed, lower, -step))
	    return true;
    }
    return false;
}


// At a grazing exit a subdivision sample can still lie within tolerance
// of both surfaces well past a true rim crossing. Check the direction
// of exit and independently solve the rim intersection from the suspect
// sample before discarding it. Never shorten a section at a periodic seam.
static bool
ssi_past_rim(const ON_Surface &patch, const ON_Surface &peer,
    const ON_2dPoint &end, const ON_2dPoint &other_end,
    const ON_2dPoint &rim, const ON_2dPoint &other_rim,
    const ON_2dPoint &interior, double tolerance)
{
    for (int fixed = 0; fixed < 2; ++fixed) {
	const ON_Interval domain = patch.Domain(fixed);
	const double position = domain.NormalizedParameterAt(rim[fixed]);
	const bool lower = ON_NearZero(position);
	if ((!lower && !ON_NearZero(1.0 - position)) || patch.IsClosed(fixed))
	    continue;

	const int along = 1 - fixed;
	const double step = end[along] - rim[along];
	if (step * (interior[along] - rim[along]) >= 0.0 ||
	    !ssi_step_exits_patch(patch, rim, peer, other_rim, fixed, lower, step))
	    continue;

	const ON_3dPoint crossing = patch.PointAt(rim.x, rim.y);
	if (crossing.DistanceTo(peer.PointAt(other_rim.x, other_rim.y)) >
	    ON_ZERO_TOLERANCE)
	    continue;
	const ON_3dPoint tip = patch.PointAt(end.x, end.y);
	const ON_3dPoint other_tip = peer.PointAt(other_end.x, other_end.y);
	const double residual = tip.DistanceTo(other_tip);
	if (tip.DistanceTo(crossing) <= tolerance || residual <= ON_ZERO_TOLERANCE)
	    continue;

	std::unique_ptr<ON_Curve> edge(patch.IsoCurve(along, rim[fixed]));
	if (!edge)
	    continue;
	double t = end[along], u = other_end.x, v = other_end.y;
	const ON_3dPoint seed = edge->PointAt(t);
	const double gap = std::max(seed.DistanceTo(tip), seed.DistanceTo(other_tip));
	// At a shallow crossing the positional uncertainty in the tangent
	// plane grows as the reciprocal sine of the angle between normals.
	// Only expand the seed search. The solve must still recover the
	// same independently known crossing to the original tolerance.
	double limit = tolerance;
	if (gap > tolerance) {
	    ON_3dVector normal, other_normal;
	    if (residual > tolerance || !patch.EvNormal(rim.x, rim.y, normal) ||
		!peer.EvNormal(other_rim.x, other_rim.y, other_normal))
		continue;
	    const double slope = ON_CrossProduct(normal, other_normal).Length();
	    if (!(slope > std::sin(ANGLE_TOL)))
		continue;
	    limit /= slope;
	}
	if (gap <= limit &&
	    refine_csi(t, u, v, edge.get(), &peer, limit) &&
	    edge->PointAt(t).DistanceTo(peer.PointAt(u, v)) <= ON_ZERO_TOLERANCE &&
	    edge->PointAt(t).DistanceTo(crossing) <= tolerance)
	    return true;
    }
    return false;
}


// At a shallow crossing the distance between the two lifts can be
// much smaller than their distance to the intersection. Fix the
// otherwise free direction along the section with the perpendicular
// bisector plane of the chord. A singular or nonlocal solve gives no
// evidence to replace the ordinary chord test.
static bool
shallow_ssi_midpoint(const ON_Surface &first, const ON_Surface &second,
    const ON_3dPoint &center, const ON_3dVector &chord, double length,
    double tolerance, double solve_tolerance, SSIPolylineSample &mid)
{
    ON_2dPoint uv = mid.a, st = mid.b;
    ON_3dVector direction;
    double previous = ON_DBL_MAX;
    for (int i = 0; i < SSI_MAX_ITERATIONS; ++i) {
	ON_3dPoint a, b;
	ON_3dVector du, dv, ds, dt;
	if (!first.Domain(0).Includes(uv.x) || !first.Domain(1).Includes(uv.y) ||
	    !second.Domain(0).Includes(st.x) || !second.Domain(1).Includes(st.y) ||
	    !first.Ev1Der(uv.x, uv.y, a, du, dv) || !second.Ev1Der(st.x, st.y, b, ds, dt))
	    return false;
	if (!i) {
	    ON_3dVector na = ON_CrossProduct(du, dv), nb = ON_CrossProduct(ds, dt);
	    if (!na.Unitize() || !nb.Unitize() ||
		(!na.IsParallelTo(nb, ANGLE_TOL) &&
		    a.DistanceTo(b) <= tolerance * ON_CrossProduct(na, nb).Length()))
		return false;
	    direction = chord / length;
	}

	const ON_3dVector gap = b - a;
	const double x[] = {du.x, dv.x, -ds.x, -dt.x};
	const double y[] = {du.y, dv.y, -ds.y, -dt.y};
	const double z[] = {du.z, dv.z, -ds.z, -dt.z};
	const double plane[] = {direction * du, direction * dv, 0.0, 0.0};
	ON_2dVector step_a, step_b;
	double ratio;
	if (ON_Solve4x4(x, y, z, plane, gap.x, gap.y, gap.z, (center - a) * direction,
		&step_a.x, &step_a.y, &step_b.x, &step_b.y, &ratio) != 4 ||
	    !(ratio > ON_SQRT_EPSILON))
	    return false;
	const double step = std::max((step_a.x * du + step_a.y * dv).Length(),
	    (step_b.x * ds + step_b.y * dt).Length());
	if (!(step < previous) || (!i && step <= tolerance))
	    return false;
	if (step <= solve_tolerance && gap.Length() <= solve_tolerance) {
	    const double offset = a.DistanceTo(center);
	    if (!(offset > tolerance && offset < 0.5 * length))
		return false;
	    mid = {a, uv, st};
	    return true;
	}
	previous = step;
	uv += step_a;
	st += step_b;
    }
    return false;
}


// The lifts can disagree between two good samples.  Subdivide only
// those chords and insert the same intersection sample in all three
// curves.  Reject an unsupported join across a patch boundary before
// emitting any samples for that segment.
static bool
append_ssi_segment(const SSIPolylineSample &start, const SSIPolylineSample &end,
    const Subsurface &first, const Subsurface &second,
    double chord_tolerance, double intersection_tolerance, IntersectionBudgetScope &budget, int depth,
    ON_3dPointArray &model, ON_3dPointArray &uvA, ON_3dPointArray &uvB)
{
    const double length = start.point.DistanceTo(end.point);
    // Limit the search for intersection samples separately from chord
    // refinement. Even when both lifts already agree, a curved section
    // can still miss the chord after the last solve. Allow another
    // block of bisections for these samples under the same work budget.
    constexpr int max_chord_depth = 2 * MAX_SSI_DEPTH;
    if (depth < max_chord_depth && length > chord_tolerance && !budget.IsBudgetExceeded()) {
	const ON_2dPoint first_uv = 0.5 * (start.a + end.a);
	const ON_2dPoint second_uv = 0.5 * (start.b + end.b);
	const ON_3dPoint chord = 0.5 * (start.point + end.point);
	const ON_3dPoint a = first.m_surf->PointAt(first_uv.x, first_uv.y);
	const ON_3dPoint b = second.m_surf->PointAt(second_uv.x, second_uv.y);
	const double solve_tolerance = SSI_SOLVE_FRACTION * chord_tolerance;
	const bool valid = a.IsValid() && b.IsValid();
	const double gap = valid ? a.DistanceTo(b) : 0.0;
	// Each lift can lie on a different side of the chord and still
	// fit it. Bisection reduces chord error, but cannot close a
	// persistent gap between the surfaces at a shallow contact.
	const bool disagree = gap > intersection_tolerance;
	SSIPolylineSample mid{ON_3dPoint::UnsetPoint, first_uv, second_uv};
	const bool refined = !disagree && gap > ON_ZERO_TOLERANCE &&
	    shallow_ssi_midpoint(*first.m_surf, *second.m_surf, chord,
		end.point - start.point, length, chord_tolerance, solve_tolerance, mid);
	if (valid && (refined || disagree || a.DistanceTo(chord) > chord_tolerance ||
		b.DistanceTo(chord) > chord_tolerance) &&
	    (!disagree || depth < MAX_SSI_DEPTH) && budget.ConsumeCandidatePair())
	{
	    if (!refined) {
		if (gap <= ON_ZERO_TOLERANCE)
		    mid.point = a;
		else if (depth < MAX_SSI_DEPTH && newton_ssi(mid.a.x, mid.a.y,
			mid.b.x, mid.b.y, first.m_surf, second.m_surf, solve_tolerance))
		    mid.point = first.m_surf->PointAt(mid.a.x, mid.a.y);
	    }

	    // Limit excursions near other branches.  Inside the sphere
	    // on this chord both child chords are strictly shorter.
	    const auto local = [&]() {
		return mid.point.IsValid() && mid.point.DistanceTo(chord) < 0.5 * length;
	    };
	    // Near tangency the stricter solve can miss or leave the arc.
	    // If the original lifts agree, their mean is within half the
	    // intersection tolerance of each. Keep subdividing the curved section.
	    if (!local() && !disagree)
		mid = {0.5 * (a + b), first_uv, second_uv};
	    if (local()) {
		append_ssi_segment(start, mid, first, second, chord_tolerance,
		    intersection_tolerance, budget, depth + 1, model, uvA, uvB);
		append_ssi_segment(mid, end, first, second, chord_tolerance,
		    intersection_tolerance, budget, depth + 1, model, uvA, uvB);
		return true;
	    }
	}
	if (depth == 0 && disagree &&
	    (ssi_crosses_rulings(*first.m_surf, *second.m_surf, end.point - start.point, intersection_tolerance) ||
	     ssi_exits_patch(*first.m_surf, start.a, end.a, *second.m_surf, start.b, end.b) ||
	     ssi_exits_patch(*second.m_surf, start.b, end.b, *first.m_surf, start.a, end.a)))
	    return false;
    }

    model.Append(end.point);
    uvA.Append(end.a);
    uvB.Append(end.b);
    return true;
}


// if curve end is greater than tol distance from pt, append a linear
// segment to the curve so it extends to the pt
static void
extend_curve_end_to_pt(ON_Curve *&curve, ON_3dPoint pt, double tol)
{
    ON_NurbsCurve *nc = curve->NurbsCurve();
    if (nc->PointAtEnd().DistanceTo(pt) > tol) {
	ON_LineCurve line_bridge(nc->PointAtEnd(), pt);

	ON_NurbsCurve bridge;
	if (line_bridge.GetNurbForm(bridge)) {
	    nc->Append(bridge);
	}
	delete curve;
	curve = nc;
    }
}

static ON_Curve *
link_curves(ON_Curve *&c1, ON_Curve *&c2)
{
    extend_curve_end_to_pt(c1, c2->PointAtStart(), ON_ZERO_TOLERANCE);

    ON_NurbsCurve *nc1 = c1->NurbsCurve();
    ON_NurbsCurve *nc2 = c2->NurbsCurve();
    if (nc1 && nc2) {
	nc1->Append(*nc2);
	delete c1;
	delete c2;
	c1 = NULL;
	c2 = NULL;
	delete nc2;
	return nc1;
    } else if (nc1) {
	delete nc1;
    } else if (nc2) {
	delete nc2;
    }
    return NULL;
}

// if curve start and end are within tolerance, append a linear
// segment to the curve to close it completely so it passes
// IsClosed() tests
static void
fill_gap_if_closed(ON_Curve *&curve, double tol)
{
    if (curve->PointAtStart().DistanceTo(curve->PointAtEnd()) <= tol) {
	extend_curve_end_to_pt(curve, curve->PointAtStart(), ON_ZERO_TOLERANCE);
    }
}

struct OverlapSegment {
    ON_Curve *m_curve3d, *m_curveA, *m_curveB;

    int m_from;	    // 0: iso-curve from A, 1: from B
    int m_dir;	    // 0: u iso-curve, 1: v iso-curve
    double m_fix;   // the param fixed in the iso-curve
    // m_dir==0: m_fix==u; m_dir==1: m_fix==v
    double m_min;   // minimum of the variable param in the iso-curve
    double m_max;   // maximum of the variable param in the iso-curve

    OverlapSegment(void)
    {
	m_curve3d = m_curveA = m_curveB = NULL;
    }

    OverlapSegment(const OverlapSegment *other)
	: m_from(other->m_from), m_dir(other->m_dir), m_fix(other->m_fix),
	  m_min(other->m_min), m_max(other->m_max)
    {
	m_curve3d = other->m_curve3d->Duplicate();
	m_curveA = other->m_curveA->Duplicate();
	m_curveB = other->m_curveB->Duplicate();
    }

    ON_2dPoint Get2DParam(double t)
    {
	return m_dir ? ON_2dPoint(t, m_fix) : ON_2dPoint(m_fix, t);
    }

    void SetCurvesToNull()
    {
	m_curve3d = m_curveA = m_curveB = NULL;
    }

    ~OverlapSegment()
    {
	if (m_curve3d) {
	    delete m_curve3d;
	}
	m_curve3d = NULL;
	if (m_curveA) {
	    delete m_curveA;
	}
	m_curveA = NULL;
	if (m_curveB) {
	    delete m_curveB;
	}
	m_curveB = NULL;
    }
};


struct Overlapevent {
    // Resolve events by array index because appending can relocate them.
    ON_ClassArray<ON_SSX_EVENT> *m_events;
    int m_event_index;
    ON_BoundingBox m_bboxA; // 2D surfA bounding box of the closed region.
    enum TYPE {
	undefined = 0,
	outer = 1,
	inner = 2
    } m_type;

    std::vector<int> m_inside;

    Overlapevent() : m_events(NULL), m_event_index(-1), m_type(undefined) {}

    Overlapevent(ON_ClassArray<ON_SSX_EVENT> *events, int event_index) :
	m_events(events), m_event_index(event_index), m_type(undefined)
    {
	assert(m_events != NULL && m_event_index >= 0 &&
	       m_event_index < m_events->Count());
	m_bboxA = Event().m_curveA->BoundingBox();
    }

    ON_SSX_EVENT &Event()
    {
	assert(m_events != NULL && m_event_index >= 0 &&
	       m_event_index < m_events->Count());
	return (*m_events)[m_event_index];
    }

    const ON_SSX_EVENT &Event() const
    {
	assert(m_events != NULL && m_event_index >= 0 &&
	       m_event_index < m_events->Count());
	return (*m_events)[m_event_index];
    }

    bool IsPointOnBoundary(const ON_2dPoint &_pt) const
    {
	ON_ClassArray<ON_PX_EVENT> px_event;
	return ON_Intersect(ON_3dPoint(_pt), *(Event().m_curveA), px_event);
    }

    // Test whether a point is inside the closed region (including boundary).
    // Approach: Use line-curve intersections. If the line between this point
    // and a point outside the b-box has an odd number of intersections with
    // the boundary, it's considered inside, otherwise outside. (Tangent
    // intersections are counted too.)
    bool IsPointIn(const ON_2dPoint &_pt) const
    {
	if (!m_bboxA.IsPointIn(_pt)) {
	    return false;
	}
	if (IsPointOnBoundary(_pt)) {
	    return true;
	}
	ON_ClassArray<ON_PX_EVENT> px_event;
	// this point must be outside the closed region
	ON_2dPoint out = _pt + ON_2dVector(m_bboxA.Diagonal());
	ON_LineCurve linecurve(_pt, out);
	ON_SimpleArray<ON_X_EVENT> x_event;
	ON_Intersect(&linecurve, Event().m_curveA, x_event);
	int count = x_event.Count();
	for (int i = 0; i < x_event.Count(); i++) {
	    // Find tangent intersections.
	    // What should we do if it's ccx_overlap?
	    if (Event().m_curveA->TangentAt(x_event[i].m_a[0]).IsParallelTo(linecurve.m_line.Direction())) {
		count++;
	    }
	}
	return count % 2 ? true : false;
    }

    // return false if the point is on the boundary
    bool IsPointOut(const ON_2dPoint &_pt) const
    {
	return !IsPointIn(_pt);
    }

    // Test whether there are intersections between the box boundaries
    // and the boundary curve.
    // If there are not intersection, there can be 3 cases:
    // 1) The box is completely in.
    // 2) The box is completely out.
    // 3) The box completely contains the closed region bounded by that curve.
    bool IsBoxIntersected(const ON_2dPoint &_min, const ON_2dPoint &_max) const
    {
	ON_2dPoint corner[4] = {
	    _min,
	    ON_2dPoint(_max.x, _min.y),
	    _max,
	    ON_2dPoint(_min.x, _max.y)
	};
	ON_LineCurve linecurve[4] = {
	    ON_LineCurve(corner[0], corner[1]),
	    ON_LineCurve(corner[1], corner[2]),
	    ON_LineCurve(corner[2], corner[3]),
	    ON_LineCurve(corner[3], corner[0])
	};
	ON_SimpleArray<ON_X_EVENT> x_event[4];
	for (int i = 0; i < 4; i++) {
	    if (ON_Intersect(&linecurve[i], Event().m_curveA, x_event[i])) {
		return true;
	    }
	}
	return false;
    }

    bool IsBoxCompletelyIn(const ON_2dPoint &_min, const ON_2dPoint &_max) const
    {
	// there should not be intersections between the box boundaries
	// and the boundary curve
	if (IsBoxIntersected(_min, _max)) {
	    return false;
	}
	ON_2dPoint center = (_min + _max) * 0.5;
	return m_bboxA.Includes(ON_BoundingBox(_min, _max)) && IsPointIn(center);
    }

    bool IsBoxCompletelyOut(const ON_2dPoint &_min, const ON_2dPoint &_max) const
    {
	if (IsBoxIntersected(_min, _max)) {
	    return false;
	}
	ON_2dPoint center = (_min + _max) * 0.5;
	return !IsPointIn(center) && !ON_BoundingBox(_min, _max).Includes(m_bboxA);
    }

    bool IsCurveCompletelyIn(const ON_Curve *_curve) const
    {
	ON_SimpleArray<ON_X_EVENT> x_event;
	return !ON_Intersect(Event().m_curve3d, _curve, x_event) && IsPointIn(_curve->PointAtStart());
    }
};


static std::vector<double>
get_bezier_knots(const ON_Surface *surf, int dir);


enum {
    INSIDE_OVERLAP,
    ON_OVERLAP_BOUNDARY,
    OUTSIDE_OVERLAP
};


enum OverlapSideLocation {
    OVERLAP_SIDES_UNDEFINED,
    OVERLAP_SIDES_INSIDE,
    OVERLAP_SIDES_OUTSIDE,
    OVERLAP_SIDES_LEFT,
    OVERLAP_SIDES_RIGHT
};


static bool
is_pt_in_surf_overlap(
    ON_2dPoint surf1_pt,
    const ON_Surface *surf1,
    const ON_Surface *surf2,
    Subsurface *surf2_tree,
    double isect_tol)
{
    if (!surf1->Domain(0).Includes(surf1_pt.x) ||
	!surf1->Domain(1).Includes(surf1_pt.y))
    {
	return false;
    }
    bool surf1_pt_intersects_surf2, surfs_parallel_at_pt = false;
    ON_ClassArray<ON_PX_EVENT> px_event;

    surf1_pt_intersects_surf2 = ON_Intersect(surf1->PointAt(surf1_pt.x, surf1_pt.y),
					     *surf2, px_event, isect_tol, 0, 0, surf2_tree);

    if (surf1_pt_intersects_surf2) {
	surfs_parallel_at_pt = surf1->NormalAt(surf1_pt.x, surf1_pt.y).IsParallelTo(
	    surf2->NormalAt(px_event[0].m_b[0], px_event[0].m_b[1])) != 0;
    }
    return surf1_pt_intersects_surf2 && surfs_parallel_at_pt;
}


static void
append_overlap_parameter(
    std::vector<double> &parameters,
    double parameter,
    const ON_Interval &domain,
    double tolerance)
{
    if (parameter > domain.Min() + tolerance &&
	parameter < domain.Max() - tolerance) {
	parameters.push_back(parameter);
    }
}


static bool
append_curve_span_parameters(
    std::vector<double> &parameters,
    const ON_Curve *curve,
    const ON_Interval &domain,
    double tolerance)
{
    const int span_count = curve->SpanCount();
    if (span_count < 1) {
	return false;
    }

    std::vector<double> spans(static_cast<size_t>(span_count) + 1);
    if (!curve->GetSpanVector(spans.data())) {
	return false;
    }

    for (size_t span_index = 0; span_index < spans.size(); ++span_index) {
	append_overlap_parameter(parameters, spans[span_index], domain,
	    tolerance);
    }
    return true;
}


static bool
normalize_overlap_parameters(
    std::vector<double> &parameters,
    const ON_Interval &domain,
    double tolerance)
{
    parameters.push_back(domain.Min());
    parameters.push_back(domain.Max());
    std::sort(parameters.begin(), parameters.end());

    std::vector<double> unique_parameters;
    for (size_t parameter_index = 0;
	 parameter_index < parameters.size(); ++parameter_index) {
	if (unique_parameters.empty() || parameters[parameter_index] -
	    unique_parameters.back() > tolerance) {
	    unique_parameters.push_back(parameters[parameter_index]);
	}
    }
    if (unique_parameters.size() < 2) {
	return false;
    }

    unique_parameters.front() = domain.Min();
    unique_parameters.back() = domain.Max();
    parameters.swap(unique_parameters);
    return true;
}


static bool
append_curve_intersection_parameters(
    std::vector<double> &parameters,
    const ON_Curve *curve,
    const ON_Curve *boundary_curve,
    const ON_Interval &domain,
    double isect_tol,
    double parameter_tolerance)
{
    ON_SimpleArray<ON_X_EVENT> events;
    const int result = ON_Intersect(curve, boundary_curve, events, isect_tol);
    if (result < 0) {
	return false;
    }

    for (int event_index = 0; event_index < events.Count(); ++event_index) {
	append_overlap_parameter(parameters, events[event_index].m_a[0], domain,
	    parameter_tolerance);
	append_overlap_parameter(parameters, events[event_index].m_a[1], domain,
	    parameter_tolerance);
    }
    return true;
}


static bool
append_surface_knot_parameters(
    std::vector<double> &parameters,
    const ON_Curve *curve,
    const ON_Surface *surface,
    const ON_Interval &domain,
    double isect_tol,
    double parameter_tolerance)
{
    for (int direction = 0; direction < 2; ++direction) {
	const std::vector<double> knots = get_bezier_knots(surface, direction);
	for (size_t knot_index = 0; knot_index < knots.size(); ++knot_index) {
	    ON_Curve *knot_curve = surface->IsoCurve(direction,
		knots[knot_index]);
	    if (knot_curve == NULL) {
		return false;
	    }

	    const bool appended = append_curve_intersection_parameters(
		parameters, curve, knot_curve, domain, isect_tol,
		parameter_tolerance);
	    delete knot_curve;
	    if (!appended) {
		return false;
	    }
	}
    }
    return true;
}


static bool
append_surface_parameter_knot_parameters(
    std::vector<double> &parameters,
    const ON_Curve *curve,
    const ON_Surface *surface,
    const ON_Interval &domain,
    double isect_tol,
    double parameter_tolerance)
{
    const ON_Interval u_domain = surface->Domain(0);
    const ON_Interval v_domain = surface->Domain(1);
    for (int direction = 0; direction < 2; ++direction) {
	const std::vector<double> knots = get_bezier_knots(surface, direction);
	for (size_t knot_index = 0; knot_index < knots.size(); ++knot_index) {
	    ON_LineCurve knot_curve(direction == 0 ?
		ON_2dPoint(knots[knot_index], v_domain.Min()) :
		ON_2dPoint(u_domain.Min(), knots[knot_index]),
		direction == 0 ?
		ON_2dPoint(knots[knot_index], v_domain.Max()) :
		ON_2dPoint(u_domain.Max(), knots[knot_index]));
	    if (!append_curve_intersection_parameters(parameters, curve,
		&knot_curve, domain, isect_tol, parameter_tolerance)) {
		return false;
	    }
	}
    }
    return true;
}


static OverlapSideLocation
overlap_side_location(
    const ON_2dPoint &left_point,
    const ON_2dPoint &right_point,
    const ON_Surface *surf1,
    const ON_Surface *surf2,
    Subsurface *surf2_tree,
    double isect_tol)
{
    const bool left_inside = is_pt_in_surf_overlap(left_point, surf1, surf2,
	surf2_tree, isect_tol);
    const bool right_inside = is_pt_in_surf_overlap(right_point, surf1, surf2,
	surf2_tree, isect_tol);
    if (left_inside && right_inside) {
	return OVERLAP_SIDES_INSIDE;
    }
    if (!left_inside && !right_inside) {
	return OVERLAP_SIDES_OUTSIDE;
    }
    return left_inside ? OVERLAP_SIDES_LEFT : OVERLAP_SIDES_RIGHT;
}


static OverlapSideLocation
overlap_curve_side_location(
    const ON_Curve *curve,
    const ON_Surface *surfA,
    const ON_Surface *surfB,
    Subsurface *treeB,
    double isect_tol,
    double isect_tolA)
{
    const ON_Interval domain = curve->Domain();
    const double parameter_tolerance = std::max(ON_ZERO_TOLERANCE,
	isect_tolA);
    std::vector<double> parameters;
    if (!append_curve_span_parameters(parameters, curve, domain,
	parameter_tolerance) ||
	!append_surface_parameter_knot_parameters(parameters, curve, surfA,
	    domain, parameter_tolerance, parameter_tolerance) ||
	!normalize_overlap_parameters(parameters, domain, parameter_tolerance)) {
	return OVERLAP_SIDES_UNDEFINED;
    }

    const double test_distance = 2.0 * parameter_tolerance;
    OverlapSideLocation boundary_location = OVERLAP_SIDES_UNDEFINED;
    bool found_nonboundary = false;
    for (size_t parameter_index = 0;
	 parameter_index + 1 < parameters.size(); ++parameter_index) {
	const double start = parameters[parameter_index];
	const double end = parameters[parameter_index + 1];
	if (end - start <= parameter_tolerance) {
	    continue;
	}

	const double sample = (start + end) * 0.5;
	const ON_3dPoint curve_point = curve->PointAt(sample);
	ON_3dVector normal = ON_CrossProduct(curve->TangentAt(sample),
	    ON_3dVector::ZAxis);
	if (!normal.Unitize()) {
	    return OVERLAP_SIDES_UNDEFINED;
	}
	const ON_3dVector offset = normal * test_distance;
	const ON_2dPoint left_point(curve_point.x - offset.x,
	    curve_point.y - offset.y);
	const ON_2dPoint right_point(curve_point.x + offset.x,
	    curve_point.y + offset.y);
	const OverlapSideLocation sample_location = overlap_side_location(
	    left_point, right_point, surfA, surfB, treeB, isect_tol);
	if (sample_location == OVERLAP_SIDES_INSIDE ||
	    sample_location == OVERLAP_SIDES_OUTSIDE) {
	    if (boundary_location != OVERLAP_SIDES_UNDEFINED) {
		return OVERLAP_SIDES_UNDEFINED;
	    }
	    found_nonboundary = true;
	    continue;
	}
	if (found_nonboundary ||
	    (boundary_location != OVERLAP_SIDES_UNDEFINED &&
	     boundary_location != sample_location)) {
	    return OVERLAP_SIDES_UNDEFINED;
	}
	boundary_location = sample_location;
    }

    return boundary_location;
}


static bool
is_subsurfaceA_completely_inside_overlap(
    const ON_ClassArray<Overlapevent> &overlap_events,
    const Subsurface *subA,
    double isect_tolA)
{
    ON_2dPoint bbox_min(subA->m_u.Min(), subA->m_v.Min());
    ON_2dPoint bbox_max(subA->m_u.Max(), subA->m_v.Max());

    // shrink bbox slightly
    ON_2dPoint offset(isect_tolA, isect_tolA);
    bbox_min += offset;
    bbox_max -= offset;

    // the bbox is considered to be inside an overlap if it's inside
    // an Overlapevent's outer loop and outside any of its inner loops
    bool inside_overlap = false;
    for (int i = 0; i < overlap_events.Count() && !inside_overlap; ++i) {
	const Overlapevent *outerloop = &overlap_events[i];
	if (outerloop->m_type == Overlapevent::outer &&
	    outerloop->IsBoxCompletelyIn(bbox_min, bbox_max))
	{
	    inside_overlap = true;
	    for (size_t j = 0; j < outerloop->m_inside.size(); ++j) {
		const int inner_index = outerloop->m_inside[j];
		if (inner_index < 0 || inner_index >= overlap_events.Count()) {
		    return false;
		}
		const Overlapevent *innerloop = &overlap_events[inner_index];
		if (innerloop->m_type == Overlapevent::inner &&
		    !innerloop->IsBoxCompletelyOut(bbox_min, bbox_max))
		{
		    inside_overlap = false;
		    break;
		}
	    }
	}
    }
    return inside_overlap;
}


static bool
is_uvA_completely_inside_overlap(
    const ON_ClassArray<Overlapevent> &overlap_events,
    const ON_2dPoint &pt)
{
    // the pt is considered to be inside an overlap if it's inside
    // an Overlapevent's outer loop and outside any of its inner loops
    bool inside_overlap = false;
    for (int i = 0; i < overlap_events.Count() && !inside_overlap; ++i) {
	const Overlapevent *outerloop = &overlap_events[i];
	if (outerloop->m_type == Overlapevent::outer &&
	    outerloop->IsPointIn(pt))
	{
	    inside_overlap = true;
	    for (size_t j = 0; j < outerloop->m_inside.size(); ++j) {
		const int inner_index = outerloop->m_inside[j];
		if (inner_index < 0 || inner_index >= overlap_events.Count()) {
		    return false;
		}
		const Overlapevent *innerloop = &overlap_events[inner_index];
		if (innerloop->m_type == Overlapevent::inner &&
		    innerloop->IsPointIn(pt) &&
		    !innerloop->IsPointOnBoundary(pt))
		{
		    inside_overlap = false;
		    break;
		}
	    }
	}
    }
    return inside_overlap;
}


static ON_2dPoint
point_xy_or_yx(double x, double y, bool swap)
{
    ON_2dPoint pt(x, y);
    if (swap) {
	std::swap(pt.x, pt.y);
    }
    return pt;
}

struct SurfaceKnot {
    double c;
    int dir;
    std::vector<double> v;
    int idx;

    SurfaceKnot(int k_dir, std::vector<double> k_v, int k_idx)
	: dir(k_dir), v(k_v), idx(k_idx)
    {
	c = v[idx];
    }

    bool
    IsFirst() {
	return idx == 0;
    }

    bool
    IsLast() {
	return idx == ((int)v.size() - 1);
    }
};


struct KnotIsocurveSource {
    bool is_surfA;
    const ON_Surface *surf;
    SurfaceKnot knot;

    KnotIsocurveSource(bool iso_surfA, const ON_Surface *iso_surf,
		       SurfaceKnot iso_knot)
	: is_surfA(iso_surfA), surf(iso_surf), knot(iso_knot)
    {
    }
};


struct OverlapIsocurve {
    KnotIsocurveSource src;
    const ON_Curve *curve;
    double overlap_t[2];
    ON_2dPoint overlap_uv[2];

    OverlapIsocurve(KnotIsocurveSource iso_src, const ON_Curve *iso_curve,
		    double ol_start, double ol_end)
	: src(iso_src), curve(iso_curve)
    {
	overlap_t[0] = ol_start;
	overlap_t[1] = ol_end;

	bool swap_xy = src.knot.dir != 0;
	overlap_uv[0] = point_xy_or_yx(overlap_t[0], src.knot.c, swap_xy);
	overlap_uv[1] = point_xy_or_yx(overlap_t[1], src.knot.c, swap_xy);
    }
};


static int
isocurve_surface_overlap_location(
    OverlapIsocurve iso,
    const ON_Surface *surf1,
    const ON_Surface *surf2,
    Subsurface *surf2_tree,
    double isect_tol,
    double isect_tol1)
{
    ON_Interval interval(iso.overlap_t[0], iso.overlap_t[1]);
    interval.MakeIncreasing();
    const double parameter_tolerance = std::max(ON_ZERO_TOLERANCE,
	isect_tol1);
    std::vector<double> parameters;
    if (!append_curve_span_parameters(parameters, iso.curve, interval,
	parameter_tolerance) ||
	!append_surface_knot_parameters(parameters, iso.curve, surf2, interval,
	    isect_tol, parameter_tolerance) ||
	!normalize_overlap_parameters(parameters, interval, parameter_tolerance)) {
	return ON_OVERLAP_BOUNDARY;
    }

    const double test_distance = 2.0 * parameter_tolerance;
    const double knot = iso.src.knot.c;
    const bool swap_xy = iso.src.knot.dir == 1;
    bool found_inside = false;
    bool found_outside = false;
    bool found_boundary = false;
    for (size_t parameter_index = 0;
	 parameter_index + 1 < parameters.size(); ++parameter_index) {
	const double start = parameters[parameter_index];
	const double end = parameters[parameter_index + 1];
	if (end - start <= parameter_tolerance) {
	    continue;
	}

	const double sample = (start + end) * 0.5;
	const ON_2dPoint left_point = point_xy_or_yx(sample,
	    knot - test_distance, swap_xy);
	const ON_2dPoint right_point = point_xy_or_yx(sample,
	    knot + test_distance, swap_xy);
	switch (overlap_side_location(left_point, right_point, surf1, surf2,
	    surf2_tree, isect_tol)) {
	    case OVERLAP_SIDES_INSIDE:
		found_inside = true;
		break;
	    case OVERLAP_SIDES_OUTSIDE:
		found_outside = true;
		break;
	    case OVERLAP_SIDES_LEFT:
	    case OVERLAP_SIDES_RIGHT:
		found_boundary = true;
		break;
	    default:
		return ON_OVERLAP_BOUNDARY;
	}
    }

    if (found_boundary || (found_inside && found_outside)) {
	return ON_OVERLAP_BOUNDARY;
    }
    if (found_inside) {
	return INSIDE_OVERLAP;
    }
    if (found_outside) {
	return OUTSIDE_OVERLAP;
    }
    return ON_OVERLAP_BOUNDARY;
}


static bool
is_curve_on_overlap_boundary(
    OverlapIsocurve iso,
    const ON_Surface *surf1,
    const ON_Surface *surf2,
    Subsurface *surf2_tree,
    double isect_tol,
    double isect_tol1)
{
    bool ret = false;

    if (iso.overlap_t[0] < iso.overlap_t[1]) {
	int location = isocurve_surface_overlap_location(iso, surf1, surf2,
		surf2_tree, isect_tol, isect_tol1);

	ret = (location == ON_OVERLAP_BOUNDARY);
    }
    return ret;
}


ON_ClassArray<ON_3dPointArray>
get_overlap_intersection_parameters(
    const ON_SimpleArray<OverlapSegment *> &overlaps,
    const ON_Surface *surfA,
    const ON_Surface *surfB,
    Subsurface *treeA,
    Subsurface *treeB,
    double isect_tol,
    double isect_tolA,
    double isect_tolB)
{
    int count_before = overlaps.Count();

    ON_ClassArray<ON_3dPointArray> params(count_before);

    // count must equal capacity for array copy to work as expected
    // when the result of the function is assigned
    params.SetCount(params.Capacity());

    for (int i = 0; i < count_before; i++) {

	// split the curves from the intersection points between them
	for (int j = i + 1; j < count_before; j++) {

	    ON_SimpleArray<ON_X_EVENT> x_event;
	    ON_Intersect(overlaps[i]->m_curve3d, overlaps[j]->m_curve3d, x_event, isect_tol);

	    for (int k = 0; k < x_event.Count(); k++) {
		ON_3dPoint param;
		ON_2dPoint uvA, uvB;
		ON_ClassArray<ON_PX_EVENT> psxA, psxB, pcxA, pcxB;

		ON_3dPoint start_i = x_event[k].m_A[0];
		ON_3dPoint start_j = x_event[k].m_B[0];
		ON_3dPoint end_i = x_event[k].m_A[1];
		ON_3dPoint end_j = x_event[k].m_B[1];
		double start_ti = x_event[k].m_a[0];
		double start_tj = x_event[k].m_b[0];
		double end_ti = x_event[k].m_a[1];
		double end_tj = x_event[k].m_b[1];

		// the curves may have opposite directions, so make
		// sure the ends are consistent
		if (x_event[k].m_type == ON_X_EVENT::ccx_overlap &&
		    start_i.DistanceTo(start_j) > start_i.DistanceTo(end_j)) {
		    std::swap(start_j, end_j);
		    std::swap(start_tj, end_tj);
		}
		// ensure that the curve intersection point also
		// intersects both surfaces (i.e. the point is in the
		// overlap)
		if (ON_Intersect(start_i, *surfA, psxA, isect_tolA, 0, 0, treeA)
		    && ON_Intersect(start_j, *surfB, psxB, isect_tolB, 0, 0, treeB)) {
		    // pull the 3D curve back to the 2D space
		    uvA = psxA[0].m_b;
		    uvB = psxB[0].m_b;

		    // Convert the uv points into the equivalent curve
		    // parameters by intersecting them with the 2D
		    // versions of the curves. The 2D intersection is
		    // done in 3D; note that uvA/uvB are implicitly
		    // converted to ON_3dPoint with z=0.0.
		    if (ON_Intersect(uvA, *(overlaps[i]->m_curveA), pcxA, isect_tolA)
			&& ON_Intersect(uvB, *(overlaps[i]->m_curveB), pcxB, isect_tolB)) {
			param.x = start_ti;
			param.y = pcxA[0].m_b[0];
			param.z = pcxB[0].m_b[0];
			params[i].Append(param);
		    }
		    pcxA.SetCount(0);
		    pcxB.SetCount(0);
		    if (ON_Intersect(uvA, *(overlaps[j]->m_curveA), pcxA, isect_tolA)
			&& ON_Intersect(uvB, *(overlaps[j]->m_curveB), pcxB, isect_tolB)) {
			// the same routine for overlaps[j]
			param.x = start_tj;
			param.y = pcxA[0].m_b[0];
			param.z = pcxB[0].m_b[0];
			params[j].Append(param);
		    }
		}
		if (x_event[k].m_type == ON_X_EVENT::ccx_overlap) {
		    // for overlap, have to do the same with the intersection end points
		    psxA.SetCount(0);
		    psxB.SetCount(0);
		    if (ON_Intersect(end_i, *surfA, psxA, isect_tol, 0, 0, treeA)
			&& ON_Intersect(end_j, *surfB, psxB, isect_tol, 0, 0, treeB)) {
			// pull the 3D curve back to the 2D space
			uvA = psxA[0].m_b;
			uvB = psxB[0].m_b;
			pcxA.SetCount(0);
			pcxB.SetCount(0);
			if (ON_Intersect(uvA, *(overlaps[i]->m_curveA), pcxA, isect_tolA)
			    && ON_Intersect(uvB, *(overlaps[i]->m_curveB), pcxB, isect_tolB)) {
			    param.x = end_ti;
			    param.y = pcxA[0].m_b[0];
			    param.z = pcxB[0].m_b[0];
			    params[i].Append(param);
			}
			pcxA.SetCount(0);
			pcxB.SetCount(0);
			if (ON_Intersect(uvA, *(overlaps[j]->m_curveA), pcxA, isect_tolA)
			    && ON_Intersect(uvB, *(overlaps[j]->m_curveB), pcxB, isect_tolB)) {
			    // the same routine for overlaps[j]
			    param.x = end_tj;
			    param.y = pcxA[0].m_b[0];
			    param.z = pcxB[0].m_b[0];
			    params[j].Append(param);
			}
		    }
		}
	    }
	}
    }

    return params;
}


static bool
is_valid_overlap(const OverlapSegment *overlap)
{
    if (overlap            &&
	overlap->m_curve3d &&
	overlap->m_curveA  &&
	overlap->m_curveB) {
	return true;
    }
    return false;
}


static void
split_overlaps_at_intersections(
    ON_SimpleArray<OverlapSegment *> &overlaps,
    const ON_Surface *surfA,
    const ON_Surface *surfB,
    Subsurface *treeA,
    Subsurface *treeB,
    double isect_tol,
    double isect_tolA,
    double isect_tolB)
{
    // Not points, but a bundle of params:
    // params[i] - the separating params on overlaps[i]
    // x - curve3d, y - curveA, z - curveB
    ON_ClassArray<ON_3dPointArray> params = get_overlap_intersection_parameters(
	overlaps, surfA, surfB, treeA, treeB, isect_tol,
	isect_tolA, isect_tolB);

    // split overlap curves at intersection parameters into subcurves
    for (int i = 0; i < params.Count(); i++) {
	params[i].QuickSort(ON_CompareIncreasing);
	int start = 0;
	bool splitted = false;
	for (int j = 1; j < params[i].Count(); j++) {
	    if (params[i][j].x - params[i][start].x < isect_tol) {
		continue;
	    }
	    ON_Curve *subcurveA = NULL;
	    try {
		subcurveA = sub_curve(overlaps[i]->m_curveA,
				      params[i][start].y, params[i][j].y);
	    } catch (InvalidInterval &) {
		continue;
	    }
	    bool isvalid = false, isreversed = false;
	    const OverlapSideLocation side_location = overlap_curve_side_location(
		subcurveA, surfA, surfB, treeB, isect_tol, isect_tolA);
	    if (side_location == OVERLAP_SIDES_LEFT) {
		isvalid = true;
	    } else if (side_location == OVERLAP_SIDES_RIGHT) {
		isvalid = true;
		isreversed = true;
	    }
	    if (isvalid) {
		OverlapSegment *seg = new OverlapSegment;
		seg->m_curve3d = sub_curve(overlaps[i]->m_curve3d, params[i][start].x, params[i][j].x);
		seg->m_curveA = subcurveA;
		seg->m_curveB = sub_curve(overlaps[i]->m_curveB, params[i][start].z, params[i][j].z);
		if (isreversed) {
		    seg->m_curve3d->Reverse();
		    seg->m_curveA->Reverse();
		    seg->m_curveB->Reverse();
		}
		seg->m_dir = overlaps[i]->m_dir;
		seg->m_fix = overlaps[i]->m_fix;
		overlaps.Append(seg);
	    } else {
		delete subcurveA;
	    }
	    start = j;
	    splitted = true;
	}
	if (splitted) {
	    delete overlaps[i];
	    overlaps[i] = NULL;
	}
    }

    for (int i = 0; i < overlaps.Count(); i++) {
	for (int j = i + 1; j < overlaps.Count(); j++) {
	    if (!is_valid_overlap(overlaps[i]) || !is_valid_overlap(overlaps[j])) {
		continue;
	    }
	    // eliminate duplications
	    ON_SimpleArray<ON_X_EVENT> x_event1, x_event2;
	    if (ON_Intersect(overlaps[i]->m_curveA, overlaps[j]->m_curveA, x_event1, isect_tolA)
		&& ON_Intersect(overlaps[i]->m_curveB, overlaps[j]->m_curveB, x_event2, isect_tolB)) {
		if (x_event1[0].m_type == ON_X_EVENT::ccx_overlap
		    && x_event2[0].m_type == ON_X_EVENT::ccx_overlap) {
		    if (ON_NearZero(x_event1[0].m_a[0] - overlaps[i]->m_curveA->Domain().Min())
			&& ON_NearZero(x_event1[0].m_a[1] - overlaps[i]->m_curveA->Domain().Max())
			&& ON_NearZero(x_event2[0].m_a[0] - overlaps[i]->m_curveB->Domain().Min())
			&& ON_NearZero(x_event2[0].m_a[1] - overlaps[i]->m_curveB->Domain().Max())) {
			// overlaps[i] is completely inside overlaps[j]
			delete overlaps[i];
			overlaps[i] = NULL;
		    } else if (ON_NearZero(x_event1[0].m_b[0] - overlaps[j]->m_curveA->Domain().Min())
			       && ON_NearZero(x_event1[0].m_b[1] - overlaps[j]->m_curveA->Domain().Max())
			       && ON_NearZero(x_event2[0].m_b[0] - overlaps[j]->m_curveB->Domain().Min())
			       && ON_NearZero(x_event2[0].m_b[1] - overlaps[j]->m_curveB->Domain().Max())) {
			// overlaps[j] is completely inside overlaps[i]
			delete overlaps[j];
			overlaps[j] = NULL;
		    }
		}
	    }
	}
    }
}


static std::vector<Subsurface *>
subdivide_subsurface(Subsurface *sub)
{
    std::vector<Subsurface *> parts;
    if (sub->Split() != 0) {
	parts.push_back(sub);
    } else {
	for (int i = 0; i < 4; ++i) {
	    parts.push_back(sub->m_children[i]);
	}
    }
    return parts;
}


static std::vector<Subsurface *>
subdivide_subsurface_direction(Subsurface *sub, int direction,
	std::vector<std::unique_ptr<Subsurface> > &owned_nodes,
	std::map<std::pair<Subsurface *, int>,
	    std::pair<Subsurface *, Subsurface *> > &split_cache)
{
    std::vector<Subsurface *> parts;
    if (sub == NULL || sub->m_surf == NULL ||
	(direction != 0 && direction != 1))
    {
	parts.push_back(sub);
	return parts;
    }

    const std::pair<Subsurface *, int> cache_key(sub, direction);
    const auto cached = split_cache.find(cache_key);
    if (cached != split_cache.end()) {
	if (cached->second.second == NULL) {
	    parts.push_back(sub);
	} else {
	    parts.push_back(cached->second.first);
	    parts.push_back(cached->second.second);
	}
	return parts;
    }

    ON_Surface *first_surface = NULL;
    ON_Surface *second_surface = NULL;
    const ON_Interval domain = sub->m_surf->Domain(direction);
    double split_parameter = domain.Mid();
    const ON_RevSurface *revolution = ON_RevSurface::Cast(sub->m_surf);
    const int profile_direction = revolution && revolution->m_bTransposed ?
	0 : 1;
    if (revolution != NULL && revolution->m_curve != NULL &&
	direction == profile_direction && domain.IsIncreasing())
    {
	ON_3dVector axis_direction = revolution->m_axis.Direction();
	const ON_3dPoint first_point =
	    revolution->m_curve->PointAt(domain.Min());
	const ON_3dPoint second_point =
	    revolution->m_curve->PointAt(domain.Max());
	if (axis_direction.Unitize() && first_point.IsValid() &&
	    second_point.IsValid())
	{
	    const double first_axis = ON_DotProduct(
		first_point - revolution->m_axis.from, axis_direction);
	    const double second_axis = ON_DotProduct(
		second_point - revolution->m_axis.from, axis_direction);
	    if (std::isfinite(first_axis) && std::isfinite(second_axis) &&
		!EQUAL(first_axis, second_axis))
	    {
		const double target_axis = 0.5 * (first_axis + second_axis);
		double lower_parameter = domain.Min();
		double upper_parameter = domain.Max();
		double lower_value = first_axis - target_axis;
		for (unsigned int iteration = 0; iteration < 48; ++iteration) {
		    const double middle_parameter =
			0.5 * (lower_parameter + upper_parameter);
		    const ON_3dPoint middle_point =
			revolution->m_curve->PointAt(middle_parameter);
		    if (!middle_point.IsValid())
			break;
		    const double middle_value = ON_DotProduct(
			middle_point - revolution->m_axis.from,
			axis_direction) - target_axis;
		    if (!std::isfinite(middle_value))
			break;
		    split_parameter = middle_parameter;
		    if (ZERO(middle_value))
			break;
		    if ((lower_value < 0.0 && middle_value > 0.0) ||
			(lower_value > 0.0 && middle_value < 0.0))
		    {
			upper_parameter = middle_parameter;
		    } else {
			lower_parameter = middle_parameter;
			lower_value = middle_value;
		    }
		}
	    }
	}
    }
    if (!domain.IsIncreasing() || !domain.Includes(split_parameter, true) ||
	!sub->m_surf->Split(direction, split_parameter,
	    first_surface, second_surface) ||
	!first_surface || !second_surface)
    {
	delete first_surface;
	delete second_surface;
	split_cache[cache_key] = std::make_pair(sub,
	    static_cast<Subsurface *>(NULL));
	parts.push_back(sub);
	return parts;
    }

    std::unique_ptr<Subsurface> first(new Subsurface(first_surface));
    std::unique_ptr<Subsurface> second(new Subsurface(second_surface));
    first->m_u = second->m_u = sub->m_u;
    first->m_v = second->m_v = sub->m_v;
    if (direction == 0) {
	first->m_u = ON_Interval(sub->m_u.Min(), split_parameter);
	second->m_u = ON_Interval(split_parameter, sub->m_u.Max());
    } else {
	first->m_v = ON_Interval(sub->m_v.Min(), split_parameter);
	second->m_v = ON_Interval(split_parameter, sub->m_v.Max());
    }

    Subsurface *first_part = first.get();
    Subsurface *second_part = second.get();
    parts.push_back(first_part);
    parts.push_back(second_part);
    owned_nodes.push_back(std::move(first));
    owned_nodes.push_back(std::move(second));
    split_cache[cache_key] = std::make_pair(first_part, second_part);
    return parts;
}


static int
nearly_linear_revolution_profile_direction(const ON_Surface *surface,
	double tolerance)
{
    const ON_RevSurface *revolution = ON_RevSurface::Cast(surface);
    if (revolution == NULL || revolution->m_curve == NULL ||
	!(tolerance > 0.0))
    {
	return -1;
    }

    const double angle = std::fabs(revolution->m_angle.Length());
    ON_3dVector axis_direction = revolution->m_axis.Direction();
    const ON_BoundingBox profile_bounds =
	revolution->m_curve->BoundingBox();
    if (!(angle > 0.0) || angle >= ON_PI ||
	!axis_direction.Unitize() || !profile_bounds.IsValid())
    {
	return -1;
    }

    double maximum_radius = 0.0;
    for (int x = 0; x < 2; ++x) {
	for (int y = 0; y < 2; ++y) {
	    for (int z = 0; z < 2; ++z) {
		const ON_3dPoint corner(
		    x ? profile_bounds.m_max.x : profile_bounds.m_min.x,
		    y ? profile_bounds.m_max.y : profile_bounds.m_min.y,
		    z ? profile_bounds.m_max.z : profile_bounds.m_min.z);
		const ON_3dVector offset = corner - revolution->m_axis.from;
		const ON_3dVector radial = offset - axis_direction *
		    ON_DotProduct(offset, axis_direction);
		maximum_radius = std::max(maximum_radius, radial.Length());
	    }
	}
    }

    /* A chord in the sweep direction differs from the exact revolution by
     * at most this sag.  When that error is already below the requested SSI
     * tolerance, refine only the profile direction; Newton refinement still
     * evaluates the original exact surface. */
    const double maximum_sag = maximum_radius *
	(1.0 - std::cos(0.5 * angle));
    if (!std::isfinite(maximum_sag) || maximum_sag > tolerance)
	return -1;
    return revolution->m_bTransposed ? 0 : 1;
}


struct RevolutionRefinementGeometry {
    ON_Line axis;
    int profile_direction;
};


static bool
revolution_refinement_geometry(const ON_Surface *surface, double tolerance,
	RevolutionRefinementGeometry &geometry)
{
    if (surface == NULL)
	return false;

    const ON_RevSurface *revolution = ON_RevSurface::Cast(surface);
    if (revolution != NULL && revolution->m_curve != NULL) {
	ON_3dVector direction = revolution->m_axis.Direction();
	if (!direction.Unitize())
	    return false;
	geometry.axis = ON_Line(revolution->m_axis.from,
	    revolution->m_axis.from + direction);
	geometry.profile_direction = revolution->m_bTransposed ? 0 : 1;
	return true;
    }

    ON_Cylinder cylinder;
    if (!surface->IsCylinder(&cylinder,
	    std::max(tolerance, ON_ZERO_TOLERANCE)) || !cylinder.IsValid())
    {
	return false;
    }
    ON_3dVector axis_direction = cylinder.Axis();
    if (!axis_direction.Unitize())
	return false;

    const ON_Interval u_domain = surface->Domain(0);
    const ON_Interval v_domain = surface->Domain(1);
    ON_3dPoint point;
    ON_3dVector derivative_u;
    ON_3dVector derivative_v;
    if (!u_domain.IsIncreasing() || !v_domain.IsIncreasing() ||
	!surface->Ev1Der(u_domain.Mid(), v_domain.Mid(), point,
	    derivative_u, derivative_v) ||
	!derivative_u.Unitize() || !derivative_v.Unitize())
    {
	return false;
    }
    const double axial_u = std::fabs(ON_DotProduct(derivative_u,
	axis_direction));
    const double axial_v = std::fabs(ON_DotProduct(derivative_v,
	axis_direction));
    if (std::max(axial_u, axial_v) < 0.9 ||
	std::fabs(axial_u - axial_v) < 0.5)
    {
	return false;
    }

    geometry.axis = ON_Line(cylinder.Center(),
	cylinder.Center() + axis_direction);
    geometry.profile_direction = axial_u > axial_v ? 0 : 1;
    return true;
}


static bool
parallel_revolution_refinement_directions(const ON_Surface *surface_a,
	const ON_Surface *surface_b, double tolerance,
	int &profile_direction_a, int &profile_direction_b,
	ON_Line &axis_a, ON_Line &axis_b)
{
    RevolutionRefinementGeometry geometry_a;
    RevolutionRefinementGeometry geometry_b;
    if (!revolution_refinement_geometry(surface_a, tolerance, geometry_a) ||
	!revolution_refinement_geometry(surface_b, tolerance, geometry_b))
    {
	return false;
    }

    ON_3dVector direction_a = geometry_a.axis.Direction();
    ON_3dVector direction_b = geometry_b.axis.Direction();
    if (!direction_a.Unitize() || !direction_b.Unitize() ||
	ON_CrossProduct(direction_a, direction_b).Length() >
	    std::max(ON_ZERO_TOLERANCE, 256.0 * ON_EPSILON))
    {
	return false;
    }

    profile_direction_a = geometry_a.profile_direction;
    profile_direction_b = geometry_b.profile_direction;
    axis_a = geometry_a.axis;
    axis_b = geometry_b.axis;
    return true;
}


static bool
coaxial_revolution_refinement_directions(const ON_Surface *surface_a,
	const ON_Surface *surface_b, double tolerance,
	int &profile_direction_a, int &profile_direction_b,
	ON_Line &common_axis)
{
    RevolutionRefinementGeometry geometry_a;
    RevolutionRefinementGeometry geometry_b;
    if (!revolution_refinement_geometry(surface_a, tolerance, geometry_a) ||
	!revolution_refinement_geometry(surface_b, tolerance, geometry_b))
    {
	return false;
    }

    ON_3dVector direction_a = geometry_a.axis.Direction();
    ON_3dVector direction_b = geometry_b.axis.Direction();
    if (!direction_a.Unitize() || !direction_b.Unitize() ||
	ON_CrossProduct(direction_a, direction_b).Length() >
	    std::max(ON_ZERO_TOLERANCE, 256.0 * ON_EPSILON))
    {
	return false;
    }

    const ON_3dVector axis_offset =
	geometry_b.axis.from - geometry_a.axis.from;
    double coordinate_scale = 1.0;
    for (int axis = 0; axis < 3; ++axis) {
	coordinate_scale = std::max(coordinate_scale,
	    std::fabs(geometry_a.axis.from[axis]));
	coordinate_scale = std::max(coordinate_scale,
	    std::fabs(geometry_b.axis.from[axis]));
    }
    const double axis_tolerance = std::max(tolerance,
	1024.0 * ON_EPSILON * coordinate_scale);
    if (ON_CrossProduct(axis_offset, direction_a).Length() > axis_tolerance)
	return false;

    profile_direction_a = geometry_a.profile_direction;
    profile_direction_b = geometry_b.profile_direction;
    common_axis = geometry_a.axis;
    return true;
}


static bool
project_revolution_profile_to_radius_axis(
    const ON_RevSurface &revolution,
    const ON_3dPoint &axis_origin,
    const ON_3dVector &axis_direction,
    double tolerance,
    ON_NurbsCurve &projected)
{
    if (revolution.m_curve == NULL || !(tolerance > 0.0) ||
	!axis_origin.IsValid() || !axis_direction.IsUnitVector() ||
	revolution.m_curve->GetNurbForm(projected) <= 0 ||
	!projected.IsValid() || projected.Dimension() != 3)
    {
	return false;
    }

    std::vector<ON_3dPoint> controls;
    std::vector<double> weights;
    controls.reserve(projected.CVCount());
    weights.reserve(projected.CVCount());
    ON_3dVector radial_direction;
    double maximum_radial_length = 0.0;
    double coordinate_scale = 1.0;
    for (int control_index = 0; control_index < projected.CVCount();
	 ++control_index)
    {
	ON_3dPoint control;
	double weight = 1.0;
	if (projected.IsRational()) {
	    ON_4dPoint homogeneous;
	    if (!projected.GetCV(control_index, homogeneous) ||
		!std::isfinite(homogeneous.w) ||
		homogeneous.w <= ON_ZERO_TOLERANCE)
	    {
		return false;
	    }
	    weight = homogeneous.w;
	    control = ON_3dPoint(homogeneous.x / weight,
		homogeneous.y / weight, homogeneous.z / weight);
	} else if (!projected.GetCV(control_index, control)) {
	    return false;
	}
	if (!control.IsValid())
	    return false;

	controls.push_back(control);
	weights.push_back(weight);
	const ON_3dVector offset = control - axis_origin;
	const ON_3dVector radial = offset - axis_direction *
	    ON_DotProduct(offset, axis_direction);
	if (radial.Length() > maximum_radial_length) {
	    maximum_radial_length = radial.Length();
	    radial_direction = radial;
	}
	for (int axis_index = 0; axis_index < 3; ++axis_index)
	    coordinate_scale = std::max(coordinate_scale,
		std::fabs(control[axis_index]));
    }
    if (!radial_direction.Unitize())
	return false;

    const double representation_tolerance = std::max(tolerance,
	1024.0 * ON_EPSILON * coordinate_scale);
    const ON_3dVector binormal = ON_CrossProduct(axis_direction,
	radial_direction);
    double minimum_radius = std::numeric_limits<double>::infinity();
    double maximum_radius = -std::numeric_limits<double>::infinity();
    double maximum_off_plane = 0.0;
    for (const ON_3dPoint &control : controls) {
	const ON_3dVector offset = control - axis_origin;
	const double radius = ON_DotProduct(offset, radial_direction);
	minimum_radius = std::min(minimum_radius, radius);
	maximum_radius = std::max(maximum_radius, radius);
	maximum_off_plane = std::max(maximum_off_plane,
	    std::fabs(ON_DotProduct(offset, binormal)));
    }
    if (std::fabs(minimum_radius) > std::fabs(maximum_radius)) {
	radial_direction = -radial_direction;
	minimum_radius = -maximum_radius;
    }
    if (minimum_radius < -representation_tolerance ||
	maximum_off_plane > representation_tolerance)
    {
	return false;
    }

    for (int control_index = 0; control_index < projected.CVCount();
	 ++control_index)
    {
	const ON_3dVector offset = controls[control_index] - axis_origin;
	double radius = ON_DotProduct(offset, radial_direction);
	if (radius < 0.0 && radius >= -representation_tolerance)
	    radius = 0.0;
	const double axis_parameter = ON_DotProduct(offset, axis_direction);
	const double weight = weights[control_index];
	const bool set = projected.IsRational() ?
	    projected.SetCV(control_index, ON_4dPoint(radius * weight,
		axis_parameter * weight, 0.0, weight)) :
	    projected.SetCV(control_index,
		ON_3dPoint(radius, axis_parameter, 0.0));
	if (!set)
	    return false;
    }

    return projected.IsValid();
}


static bool
coaxial_revolution_profiles_are_disjoint(
    const ON_Surface *surface_a,
    const ON_Surface *surface_b,
    const ON_Line &axis,
    double tolerance,
    bool &disjoint)
{
    disjoint = false;
    const ON_RevSurface *revolution_a = ON_RevSurface::Cast(surface_a);
    const ON_RevSurface *revolution_b = ON_RevSurface::Cast(surface_b);
    ON_3dVector axis_direction = axis.Direction();
    if (revolution_a == NULL || revolution_b == NULL ||
	!axis_direction.Unitize() || !(tolerance > 0.0))
    {
	return false;
    }

    ON_NurbsCurve profile_a;
    ON_NurbsCurve profile_b;
    if (!project_revolution_profile_to_radius_axis(*revolution_a,
	    axis.from, axis_direction, tolerance, profile_a) ||
	!project_revolution_profile_to_radius_axis(*revolution_b,
	    axis.from, axis_direction, tolerance, profile_b))
    {
	return false;
    }

    ON_SimpleArray<ON_X_EVENT> profile_events;
    const int intersection_count = ON_Intersect(&profile_a, &profile_b,
	profile_events, tolerance, 2.0 * tolerance);
    if (intersection_count < 0)
	return false;

    disjoint = intersection_count == 0 && profile_events.Count() == 0;
    return true;
}


static bool
subsurface_control_hull_projection(const Subsurface *subsurface,
	const ON_3dVector &direction, double &minimum_projection,
	double &maximum_projection);


struct CoaxialProfileBounds {
    double minimum_radius;
    double maximum_radius;
    double minimum_axis;
    double maximum_axis;
};


static bool
revolution_profile_bounds(const ON_RevSurface &revolution,
	const ON_3dPoint &axis_origin, const ON_3dVector &axis_direction,
	double tolerance, CoaxialProfileBounds &bounds)
{
    if (revolution.m_curve == NULL)
	return false;
    ON_NurbsCurve profile;
    if (revolution.m_curve->GetNurbForm(profile) <= 0 || !profile.IsValid())
	return false;

    std::vector<ON_3dPoint> controls;
    controls.reserve(profile.CVCount());
    ON_3dVector radial_direction;
    double maximum_radial_length = 0.0;
    for (int control_index = 0; control_index < profile.CVCount();
	 ++control_index)
    {
	ON_3dPoint control;
	if (profile.IsRational()) {
	    ON_4dPoint homogeneous;
	    if (!profile.GetCV(control_index, homogeneous) ||
		!std::isfinite(homogeneous.w) ||
		homogeneous.w <= ON_ZERO_TOLERANCE)
	    {
		return false;
	    }
	    control = ON_3dPoint(homogeneous.x / homogeneous.w,
		homogeneous.y / homogeneous.w,
		homogeneous.z / homogeneous.w);
	} else if (!profile.GetCV(control_index, control)) {
	    return false;
	}
	if (!control.IsValid())
	    return false;
	controls.push_back(control);
	const ON_3dVector offset = control - axis_origin;
	const ON_3dVector radial = offset - axis_direction *
	    ON_DotProduct(offset, axis_direction);
	if (radial.Length() > maximum_radial_length) {
	    maximum_radial_length = radial.Length();
	    radial_direction = radial;
	}
    }
    if (!radial_direction.Unitize())
	return false;

    const ON_3dVector binormal = ON_CrossProduct(axis_direction,
	radial_direction);
    double minimum_signed_radius = std::numeric_limits<double>::infinity();
    double maximum_signed_radius = -std::numeric_limits<double>::infinity();
    bounds.minimum_axis = std::numeric_limits<double>::infinity();
    bounds.maximum_axis = -std::numeric_limits<double>::infinity();
    double coordinate_scale = 1.0;
    double maximum_off_plane = 0.0;
    for (const ON_3dPoint &control : controls) {
	const ON_3dVector offset = control - axis_origin;
	const double signed_radius = ON_DotProduct(offset, radial_direction);
	const double axis_parameter = ON_DotProduct(offset, axis_direction);
	minimum_signed_radius = std::min(minimum_signed_radius, signed_radius);
	maximum_signed_radius = std::max(maximum_signed_radius, signed_radius);
	bounds.minimum_axis = std::min(bounds.minimum_axis, axis_parameter);
	bounds.maximum_axis = std::max(bounds.maximum_axis, axis_parameter);
	maximum_off_plane = std::max(maximum_off_plane,
	    std::fabs(ON_DotProduct(offset, binormal)));
	for (int axis = 0; axis < 3; ++axis)
	    coordinate_scale = std::max(coordinate_scale,
		std::fabs(control[axis]));
    }
    const double plane_tolerance = std::max(tolerance,
	1024.0 * ON_EPSILON * coordinate_scale);
    if (maximum_off_plane > plane_tolerance)
	return false;

    bounds.maximum_radius = std::max(std::fabs(minimum_signed_radius),
	std::fabs(maximum_signed_radius));
    bounds.minimum_radius = minimum_signed_radius <= 0.0 &&
	maximum_signed_radius >= 0.0 ? 0.0 :
	std::min(std::fabs(minimum_signed_radius),
	    std::fabs(maximum_signed_radius));
    return std::isfinite(bounds.minimum_radius) &&
	std::isfinite(bounds.maximum_radius) &&
	std::isfinite(bounds.minimum_axis) &&
	std::isfinite(bounds.maximum_axis);
}


static bool
coaxial_subsurface_profile_bounds(const Subsurface *subsurface,
	const ON_3dPoint &axis_origin, const ON_3dVector &axis_direction,
	double tolerance, CoaxialProfileBounds &bounds)
{
    if (subsurface == NULL || subsurface->m_surf == NULL)
	return false;
    const ON_RevSurface *revolution =
	ON_RevSurface::Cast(subsurface->m_surf);
    if (revolution != NULL)
	return revolution_profile_bounds(*revolution, axis_origin,
	    axis_direction, tolerance, bounds);

    ON_Cylinder cylinder;
    if (!subsurface->m_surf->IsCylinder(&cylinder,
	    std::max(tolerance, ON_ZERO_TOLERANCE)) || !cylinder.IsValid())
    {
	return false;
    }
    const double radius = std::fabs(cylinder.circle.Radius());
    if (!std::isfinite(radius) ||
	!subsurface_control_hull_projection(subsurface, axis_direction,
	    bounds.minimum_axis, bounds.maximum_axis))
    {
	return false;
    }
    const double origin_parameter = axis_origin.x * axis_direction.x +
	axis_origin.y * axis_direction.y + axis_origin.z * axis_direction.z;
    bounds.minimum_axis -= origin_parameter;
    bounds.maximum_axis -= origin_parameter;
    bounds.minimum_radius = radius;
    bounds.maximum_radius = radius;
    return true;
}


static bool
coaxial_subsurface_profiles_may_intersect(const Subsurface *surface_a,
	const Subsurface *surface_b, const ON_Line &axis, double tolerance)
{
    ON_3dVector axis_direction = axis.Direction();
    if (!axis_direction.Unitize())
	return true;
    CoaxialProfileBounds bounds_a;
    CoaxialProfileBounds bounds_b;
    if (!coaxial_subsurface_profile_bounds(surface_a, axis.from,
	    axis_direction, tolerance, bounds_a) ||
	!coaxial_subsurface_profile_bounds(surface_b, axis.from,
	    axis_direction, tolerance, bounds_b))
    {
	return true;
    }
    return !(bounds_a.maximum_radius < bounds_b.minimum_radius - tolerance ||
	bounds_b.maximum_radius < bounds_a.minimum_radius - tolerance ||
	bounds_a.maximum_axis < bounds_b.minimum_axis - tolerance ||
	bounds_b.maximum_axis < bounds_a.minimum_axis - tolerance);
}


static bool
parallel_revolution_subsurface_profiles_may_intersect(
    const Subsurface *surface_a, const Subsurface *surface_b,
    const ON_Line &axis_a, const ON_Line &axis_b, double tolerance)
{
    ON_3dVector axis_direction_a = axis_a.Direction();
    ON_3dVector axis_direction_b = axis_b.Direction();
    if (!axis_direction_a.Unitize() || !axis_direction_b.Unitize() ||
	ON_CrossProduct(axis_direction_a, axis_direction_b).Length() >
	    std::max(ON_ZERO_TOLERANCE, 256.0 * ON_EPSILON))
    {
	return true;
    }

    CoaxialProfileBounds bounds_a;
    CoaxialProfileBounds bounds_b;
    if (!coaxial_subsurface_profile_bounds(surface_a, axis_a.from,
	    axis_direction_a, tolerance, bounds_a) ||
	!coaxial_subsurface_profile_bounds(surface_b, axis_b.from,
	    axis_direction_a, tolerance, bounds_b))
    {
	return true;
    }

    const ON_3dVector axis_offset = axis_b.from - axis_a.from;
    const double axial_offset = ON_DotProduct(axis_offset,
	axis_direction_a);
    bounds_b.minimum_axis += axial_offset;
    bounds_b.maximum_axis += axial_offset;
    if (bounds_a.maximum_axis < bounds_b.minimum_axis - tolerance ||
	bounds_b.maximum_axis < bounds_a.minimum_axis - tolerance)
    {
	return false;
    }

    const ON_3dVector transverse_offset = axis_offset -
	axis_direction_a * axial_offset;
    const double axis_separation = transverse_offset.Length();
    if (!std::isfinite(axis_separation))
	return true;

    /* At any common axial coordinate the two revolution surfaces lie on
	 * circles about their respective axes.  Circle intersection requires the
	 * center separation to lie between the sum and absolute difference of
	 * their radii.  Interval bounds give a conservative rejection test for
	 * whole profile bands without constraining either angular sector. */
    if (axis_separation > bounds_a.maximum_radius +
	bounds_b.maximum_radius + tolerance)
    {
	return false;
    }
    double minimum_radius_difference = 0.0;
    if (bounds_a.minimum_radius > bounds_b.maximum_radius) {
	minimum_radius_difference = bounds_a.minimum_radius -
	    bounds_b.maximum_radius;
    } else if (bounds_b.minimum_radius > bounds_a.maximum_radius) {
	minimum_radius_difference = bounds_b.minimum_radius -
	    bounds_a.maximum_radius;
    }
    return minimum_radius_difference <= axis_separation + tolerance;
}


struct SSIRefinementCandidate {
    SSIRefinementCandidate(Subsurface *surface_a, Subsurface *surface_b,
	unsigned int depth_a = 0, unsigned int depth_b = 0)
	: surfaceA(surface_a), surfaceB(surface_b), depthA(depth_a),
	  depthB(depth_b)
    {
    }

    Subsurface *surfaceA;
    Subsurface *surfaceB;
    unsigned int depthA;
    unsigned int depthB;
};


static double
subsurface_physical_span(Subsurface *subsurface)
{
    if (subsurface == NULL)
	return 0.0;

    ON_3dPoint minimum;
    ON_3dPoint maximum;
    subsurface->GetBBox(minimum, maximum);
    const double span = minimum.DistanceTo(maximum);
    return std::isfinite(span) ? span : 0.0;
}


static bool
refine_first_ssi_surface(const SSIRefinementCandidate &candidate,
	bool can_refine_A, bool can_refine_B)
{
    if (!can_refine_B)
	return true;
    if (!can_refine_A)
	return false;

    const double spanA = subsurface_physical_span(candidate.surfaceA);
    const double spanB = subsurface_physical_span(candidate.surfaceB);
    if (!EQUAL(spanA, spanB))
	return spanA > spanB;

    /* Keep equal-sized patches at comparable refinement depths. */
    return candidate.depthA <= candidate.depthB;
}


static bool
surface_control_hull_projection(
    const ON_Surface *surface,
    const ON_3dVector &direction,
    double &minimum_projection,
    double &maximum_projection)
{
    if (!surface) {
	return false;
    }

    ON_NurbsSurface nurbs_form;
    const ON_NurbsSurface *nurbs = ON_NurbsSurface::Cast(surface);
    if (nurbs == NULL) {
	/* Directional refinement deliberately preserves analytic surface
	 * classes such as ON_RevSurface.  Their boxes can remain much looser
	 * than the exact rational control hull, especially while one parameter
	 * direction is still unsplit.  Use an exact NURBS form for the separating
	 * projection test without replacing the surface used by Newton solving. */
	if (surface->GetNurbForm(nurbs_form, 0.0) <= 0 ||
	    !nurbs_form.IsValid())
	{
	    return false;
	}
	nurbs = &nurbs_form;
    }

    bool have_projection = false;
    for (int u_index = 0; u_index < nurbs->CVCount(0); ++u_index) {
	for (int v_index = 0; v_index < nurbs->CVCount(1); ++v_index) {
	    ON_3dPoint control_point;
	    if (nurbs->IsRational()) {
		ON_4dPoint control_vertex;
		if (!nurbs->GetCV(u_index, v_index, control_vertex) ||
		    !std::isfinite(control_vertex.x) ||
		    !std::isfinite(control_vertex.y) ||
		    !std::isfinite(control_vertex.z) ||
		    !std::isfinite(control_vertex.w) ||
		    control_vertex.w <= ON_ZERO_TOLERANCE)
		{
		    return false;
		}
		control_point = ON_3dPoint(control_vertex.x / control_vertex.w,
		    control_vertex.y / control_vertex.w,
		    control_vertex.z / control_vertex.w);
	    } else if (!nurbs->GetCV(u_index, v_index, control_point)) {
		return false;
	    }

	    if (!control_point.IsValid()) {
		return false;
	    }
	    const double projection = control_point.x * direction.x +
		control_point.y * direction.y + control_point.z * direction.z;
	    if (!std::isfinite(projection)) {
		return false;
	    }
	    if (!have_projection) {
		minimum_projection = projection;
		maximum_projection = projection;
		have_projection = true;
	    } else {
		minimum_projection = std::min(minimum_projection, projection);
		maximum_projection = std::max(maximum_projection, projection);
	    }
	}
    }

    return have_projection;
}


static bool
subsurface_control_hull_projection(const Subsurface *subsurface,
    const ON_3dVector &direction, double &minimum_projection, double &maximum_projection)
{
    return subsurface && surface_control_hull_projection(subsurface->m_surf,
	direction, minimum_projection, maximum_projection);
}


bool
brep_surface_control_hulls_may_intersect(const ON_Surface *a, const ON_Surface *b,
    double tolerance)
{
    const double separation_tolerance = std::max(0.0, tolerance);
    for (const ON_Surface *surface : {a, b}) {
	if (!surface)
	    continue;

	ON_Interval u_domain = surface->Domain(0);
	ON_Interval v_domain = surface->Domain(1);
	u_domain.MakeIncreasing();
	v_domain.MakeIncreasing();
	if (!u_domain.IsIncreasing() || !v_domain.IsIncreasing()) {
	    continue;
	}

	ON_3dVector normal = surface->NormalAt(u_domain.Mid(),
	    v_domain.Mid());
	if (!normal.Unitize()) {
	    continue;
	}

	double minimum_a = 0.0;
	double maximum_a = 0.0;
	double minimum_b = 0.0;
	double maximum_b = 0.0;
	if (!surface_control_hull_projection(a, normal, minimum_a,
		maximum_a) ||
	    !surface_control_hull_projection(b, normal, minimum_b,
		maximum_b))
	{
	    continue;
	}

	if (maximum_a < minimum_b - separation_tolerance ||
	    maximum_b < minimum_a - separation_tolerance)
	{
	    return false;
	}
    }

    return true;
}


static std::pair<Triangle, Triangle>
get_subsurface_triangles(const Subsurface *sub, const ON_Surface *surf)
{
    double min_u = sub->m_u.Min();
    double max_u = sub->m_u.Max();
    double min_v = sub->m_v.Min();
    double max_v = sub->m_v.Max();

    ON_2dPoint corners2d[4] = {
	ON_2dPoint(min_u, min_v),
	ON_2dPoint(min_u, max_v),
	ON_2dPoint(max_u, min_v),
	ON_2dPoint(max_u, max_v)};

    ON_3dPoint corners3d[4];
    for (int i = 0; i < 4; ++i) {
	corners3d[i] = surf->PointAt(corners2d[i].x, corners2d[i].y);
    }

    std::pair<Triangle, Triangle> triangles;
    triangles.first.a_2d = corners2d[0];
    triangles.first.b_2d = corners2d[1];
    triangles.first.c_2d = corners2d[2];
    triangles.first.a = corners3d[0];
    triangles.first.b = corners3d[1];
    triangles.first.c = corners3d[2];
    triangles.second.a_2d = corners2d[1];
    triangles.second.b_2d = corners2d[2];
    triangles.second.c_2d = corners2d[3];
    triangles.second.a = corners3d[1];
    triangles.second.b = corners3d[2];
    triangles.second.c = corners3d[3];

    return triangles;
}


static ON_2dPoint
barycentric_to_uv(const ON_3dPoint &bc, const Triangle &tri)
{
    ON_3dVector vertx(tri.a_2d.x, tri.b_2d.x, tri.c_2d.x);
    ON_3dVector verty(tri.a_2d.y, tri.b_2d.y, tri.c_2d.y);
    ON_2dPoint uv(ON_DotProduct(bc, vertx), ON_DotProduct(bc, verty));
    return uv;
}


static bool
join_continuous_ppair_to_polyline(ON_SimpleArray<int> *polyline, const SSIPointPair &ppair)
{
    int polyline_first = (*polyline)[0];
    int polyline_last = (*polyline)[polyline->Count() - 1];

    if (polyline_first == ppair.indexA) {
	polyline->Insert(0, ppair.indexB);
	return true;
    }
    if (polyline_first == ppair.indexB) {
	polyline->Insert(0, ppair.indexA);
	return true;
    }
    if (polyline_last == ppair.indexA) {
	polyline->Append(ppair.indexB);
	return true;
    }
    if (polyline_last == ppair.indexB) {
	polyline->Append(ppair.indexA);
	return true;
    }
    return false;
}


static std::vector<double>
get_knots(const ON_Surface *surf, int dir)
{
    int knot_count = surf->SpanCount(dir) + 1;

    double *surf_knots = new double[knot_count];
    surf->GetSpanVector(dir, surf_knots);

    std::vector<double> out;
    for (int i = 0; i < knot_count; ++i) {
	out.push_back(surf_knots[i]);
    }
    delete[] surf_knots;

    return out;
}


// get surface knots in given direction that can be boundaries of
// Bezier patches
static std::vector<double>
get_bezier_knots(
    const ON_Surface *surf,
    int dir)
{
    std::vector<double> bezier_knots, knots = get_knots(surf, dir);

    bezier_knots.push_back(knots[0]);
    for (size_t i = 1; i < knots.size(); ++i) {
	if (knots[i] > bezier_knots.back()) {
	    bezier_knots.push_back(knots[i]);
	}
    }
    if (surf->IsClosed(dir)) {
	bezier_knots.pop_back();
    }
    return bezier_knots;
}


static void
append_overlap_segments(
    ON_SimpleArray<OverlapSegment *> &overlaps,
    OverlapIsocurve iso,
    const ON_Curve *overlap2d,
    const ON_Surface *surf1)
{
    std::vector<OverlapSegment *> ovlps;
    OverlapSegment *seg = new OverlapSegment;
    try {
	seg->m_curve3d = sub_curve(iso.curve, iso.overlap_t[0],
				   iso.overlap_t[1]);
    } catch (InvalidInterval &e) {
	bu_log("%s", e.what());
	delete seg;
	return;
    }
    seg->m_curveA = overlap2d->Duplicate();
    seg->m_curveB = new ON_LineCurve(iso.overlap_uv[0], iso.overlap_uv[1]);
    if (iso.src.is_surfA) {
	std::swap(seg->m_curveA, seg->m_curveB);
    }
    int surf_dir = 1 - iso.src.knot.dir;
    seg->m_dir = surf_dir;
    seg->m_fix = iso.src.knot.c;

    ovlps.push_back(seg);

    if (iso.src.knot.IsFirst() && surf1->IsClosed(surf_dir)) {
	// Something like close_domain().
	// If the domain is closed, the iso-curve
	// on the first knot and the last knot is
	// the same, so we don't need to compute
	// the intersections twice.
	seg = new OverlapSegment(seg);
	seg->m_fix = get_knots(surf1, surf_dir).back();
	bool swap_xy = (1 - surf_dir) != 0;
	ON_2dPoint iso_pt1 = point_xy_or_yx(iso.overlap_t[0], seg->m_fix, swap_xy);
	ON_2dPoint iso_pt2 = point_xy_or_yx(iso.overlap_t[1], seg->m_fix, swap_xy);
	ON_Curve *&surf1_curve = iso.src.is_surfA ? seg->m_curveA :
	    seg->m_curveB;
	delete surf1_curve;
	surf1_curve = new ON_LineCurve(iso_pt1, iso_pt2);

	ovlps.push_back(seg);
    }

    for (size_t i = 0; i < ovlps.size(); i++) {
	overlaps.Append(ovlps[i]);
    }
}


static void
append_csx_event_points(
    ON_3dPointArray &curveA_3d,
    ON_2dPointArray &surfB_2d,
    const ON_SimpleArray<ON_X_EVENT> &events)
{
    for (int i = 0; i < events.Count(); ++i) {
	const ON_X_EVENT &event = events[i];

	curveA_3d.Append(event.m_A[0]);
	surfB_2d.Append(ON_2dPoint(event.m_b[0], event.m_b[1]));

	if (event.m_type == ON_X_EVENT::csx_overlap) {
	    curveA_3d.Append(event.m_A[1]);
	    surfB_2d.Append(ON_2dPoint(event.m_b[2], event.m_b[3]));
	}
    }
}


// Make a transverse or tangent ssx curve event from matching 3d and surface
// A/B curves.
static int
set_ssx_event_from_curves(
    ON_SSX_EVENT &event,
    ON_Curve *c3d,
    ON_Curve *uvA,
    ON_Curve *uvB,
    const ON_Surface *surfA,
    const ON_Surface *surfB,
    bool known_transverse = false,
    double orientation_fraction = 0.0,
    int orientation = 0)
{
    int status = 0;

    event.m_curve3d = c3d;
    event.m_curveA = uvA;
    event.m_curveB = uvB;

    // Normalize the curves, so that their domains are the same,
    // which is required by ON_SSX_EVENT::IsValid().
    event.m_curve3d->SetDomain(ON_Interval(0.0, 1.0));
    event.m_curveA->SetDomain(ON_Interval(0.0, 1.0));
    event.m_curveB->SetDomain(ON_Interval(0.0, 1.0));

    // If the surfA and surfB normals of all points are
    // parallel, the intersection is considered tangent.
    bool is_tangent = !known_transverse;
    int count = std::min(event.m_curveA->SpanCount(), event.m_curveB->SpanCount());
    for (int j = 0; is_tangent && j <= count; ++j) {
	ON_3dVector normalA, normalB;
	ON_3dPoint pointA = event.m_curveA->PointAt((double)j / count);
	ON_3dPoint pointB = event.m_curveB->PointAt((double)j / count);
	if (!(surfA->EvNormal(pointA.x, pointA.y, normalA) &&
	      surfB->EvNormal(pointB.x, pointB.y, normalB) &&
	      normalA.IsParallelTo(normalB)))
	{
	    is_tangent = false;
	    break;
	}
    }
    if (is_tangent || known_transverse) {
	// Prefer an analytic orientation when available. Otherwise
	// use normal B cross normal A even if the angular test above
	// treated the normals as parallel.
	bool reverse = orientation < 0;
	if (!orientation) {
	    const ON_3dVector direction = event.m_curve3d->TangentAt(orientation_fraction);
	    const ON_3dPoint uv_a = event.m_curveA->PointAt(orientation_fraction);
	    const ON_3dPoint uv_b = event.m_curveB->PointAt(orientation_fraction);
	    const ON_3dVector SurfaceNormalA = surfA->NormalAt(uv_a.x, uv_a.y);
	    const ON_3dVector SurfaceNormalB = surfB->NormalAt(uv_b.x, uv_b.y);
	    reverse = ON_DotProduct(direction, ON_CrossProduct(SurfaceNormalB, SurfaceNormalA)) < 0;
	}
	if (reverse) {
	    if (!(event.m_curve3d->Reverse() &&
		  event.m_curveA->Reverse() &&
		  event.m_curveB->Reverse()))
	    {
		status = 1;
	    }
	}
    }
    event.m_type = is_tangent ? ON_SSX_EVENT::ssx_tangent : ON_SSX_EVENT::ssx_transverse;

    return status;
}


static bool
affine_planar_surface_line_interval(
    const AffinePlanarSurface &surface,
    const ON_Line &line,
    double parameter_tolerance,
    const ON_Interval *u_domain,
    const ON_Interval *v_domain,
    bool &has_interval,
    double &minimum,
    double &maximum)
{
    has_interval = false;
    ON_2dPoint line_start, line_end;
    if (!surface.ParametersAt(line.from, line_start) ||
	!surface.ParametersAt(line.to, line_end))
    {
	return false;
    }

    minimum = -DBL_MAX;
    maximum = DBL_MAX;
    const ON_2dVector line_direction = line_end - line_start;
    ON_Interval domains[2] = {surface.m_u_domain, surface.m_v_domain};
    const ON_Interval *restrictions[2] = {u_domain, v_domain};
    const double coordinates[2] = {line_start.x, line_start.y};
    const double directions[2] = {line_direction.x, line_direction.y};
    for (int coordinate_index = 0; coordinate_index < 2;
	 ++coordinate_index)
    {
	if (restrictions[coordinate_index]) {
	    if (!restrictions[coordinate_index]->IsIncreasing())
		return false;
	    if (!domains[coordinate_index].Intersection(*restrictions[coordinate_index]))
		return true;
	}
	// Only a parallel line needs a tolerance for deciding which side of
	// a boundary it lies on.  Extending a transverse cut beyond the
	// patch moves the endpoints when its UV curves are clipped later.
	const double lower = domains[coordinate_index].Min();
	const double upper = domains[coordinate_index].Max();
	if (!std::isfinite(coordinates[coordinate_index]) ||
	    !std::isfinite(directions[coordinate_index]) ||
	    !std::isfinite(lower) || !std::isfinite(upper))
	{
	    return false;
	}
	if (ON_NearZero(directions[coordinate_index])) {
	    if (coordinates[coordinate_index] < lower - parameter_tolerance ||
		coordinates[coordinate_index] > upper + parameter_tolerance)
	    {
		return true;
	    }
	    continue;
	}

	double first = (lower - coordinates[coordinate_index]) /
	    directions[coordinate_index];
	double second = (upper - coordinates[coordinate_index]) /
	    directions[coordinate_index];
	if (first > second) {
	    std::swap(first, second);
	}
	minimum = std::max(minimum, first);
	maximum = std::min(maximum, second);
	if (minimum > maximum) {
	    return true;
	}
    }

    has_interval = true;
    return true;
}


static double
ruled_coordinate_scale(const ON_Surface &surface)
{
    const ON_BoundingBox bounds = surface.BoundingBox();
    if (!bounds.IsValid())
	return 1.0;
    return std::max({1.0, bounds.m_min.MaximumCoordinate(),
	bounds.m_max.MaximumCoordinate()});
}


static double
ruled_identity_tolerance(double coordinate_scale, double intersection_tolerance)
{
    const double roundoff = 1024.0 * ON_EPSILON * coordinate_scale;
    return std::min(intersection_tolerance, std::max(ON_ZERO_TOLERANCE, roundoff));
}


static bool
append_affine_planar_ssi_event(
    const ON_Surface *surfA,
    const ON_Surface *surfB,
    ON_ClassArray<ON_SSX_EVENT> &events,
    double isect_tol,
    double overlap_tol,
    double isect_tolA,
    double isect_tolB,
    const ON_Interval *surfaceA_udomain,
    const ON_Interval *surfaceA_vdomain,
    const ON_Interval *surfaceB_udomain,
    const ON_Interval *surfaceB_vdomain)
{
    AffinePlanarSurface affineA, affineB;
    ON_Plane planeA, planeB;
    double errorA, errorB;
    const double allowance = std::max(ON_ZERO_TOLERANCE, isect_tol);
    const auto frame = [allowance](const ON_Surface *surface, AffinePlanarSurface &map,
	    double &error, ON_Plane &plane) {
	if (!affine_planar_surface_mapping(surface, map, allowance, &error))
	    return false;
	if (surface->IsPlanar(&plane))
	    return true;
	// A translated parallelogram may fail the sampled planarity
	// test. Its two independent sides still define the plane.
	if (error > ON_ZERO_TOLERANCE)
	    return false;
	plane = map.SupportingPlane();
	return plane.IsValid();
    };
    if (!frame(surfA, affineA, errorA, planeA) || !frame(surfB, affineB, errorB, planeB))
    {
	return false;
    }

    const bool affine = errorA <= ON_ZERO_TOLERANCE && errorB <= ON_ZERO_TOLERANCE;
    ON_Line line;
    if (!ON_Intersect(planeA, planeB, line)) {
	return false;
    }

    // The plane solver adds the cross product of unit normals to a
    // model point. At a shallow angle the subtraction of those rounded
    // endpoints can lose the direction long before we reach the rim.
    // Use a patch-sized baseline for a transverse cut. Leave contacts
    // inside the overlap band to the existing boundary handling.
    const auto crosses = [overlap_tol](const AffinePlanarSurface &patch, const ON_Plane &plane) {
	bool above = false, below = false;
	for (int i : {0, 1}) {
	    for (int j : {0, 1}) {
		const double distance = plane.DistanceTo(patch.m_southwest +
		    i * patch.m_u_direction + j * patch.m_v_direction);
		above |= distance > overlap_tol;
		below |= distance < -overlap_tol;
	    }
	}
	return above && below;
    };
    const bool shallow_crossing = planeA.Normal().IsParallelTo(planeB.Normal(), ANGLE_TOL) &&
	crosses(affineA, planeB) && crosses(affineB, planeA);
    if (shallow_crossing) {
	ON_3dVector direction = ON_CrossProduct(planeA.Normal(), planeB.Normal());
	if (!direction.Unitize())
	    return false;
	const double extent = std::max(
	    affineA.m_u_direction.Length() + affineA.m_v_direction.Length(),
	    affineB.m_u_direction.Length() + affineB.m_v_direction.Length());
	line.to = line.from + extent * direction;
    }

    bool has_intervalA = false;
    bool has_intervalB = false;
    double minimumA = 0.0;
    double maximumA = 0.0;
    double minimumB = 0.0;
    double maximumB = 0.0;
    if (!affine_planar_surface_line_interval(affineA, line, isect_tolA,
	surfaceA_udomain, surfaceA_vdomain, has_intervalA, minimumA, maximumA) ||
	!affine_planar_surface_line_interval(affineB, line, isect_tolB,
	surfaceB_udomain, surfaceB_vdomain, has_intervalB, minimumB, maximumB))
    {
	return false;
    }
    if (!has_intervalA || !has_intervalB) {
	return affine;
    }

    const double line_start_parameter = std::max(minimumA, minimumB);
    const double line_end_parameter = std::min(maximumA, maximumB);
    if (line_start_parameter > line_end_parameter) {
	return affine;
    }

    const ON_3dPoint line_start = line.PointAt(line_start_parameter);
    const ON_3dPoint line_end = line.PointAt(line_end_parameter);
    if (!line_start.IsValid() || !line_end.IsValid())
	return false;

    // A short transverse section can join different rims. Falling
    // back to proximity tests can then collapse one chart to a point.
    // Preserve the common interval only when the affine maps and all
    // four endpoint lifts agree to coordinate roundoff.
    double lift_tolerance = isect_tol;
    const double length = line_start.DistanceTo(line_end);
    if (length <= isect_tol) {
	if (!affine)
	    return false;
	lift_tolerance = ruled_identity_tolerance(std::max(
	    ruled_coordinate_scale(*surfA), ruled_coordinate_scale(*surfB)), isect_tol);
	if (length <= lift_tolerance)
	    return false;
    }

    ON_2dPoint line_startA, line_endA, line_startB, line_endB;
    if (!affineA.ParametersAt(line_start, line_startA) ||
	!affineA.ParametersAt(line_end, line_endA) ||
	!affineB.ParametersAt(line_start, line_startB) ||
	!affineB.ParametersAt(line_end, line_endB))
    {
	return false;
    }
    if (surfA->PointAt(line_startA.x, line_startA.y).DistanceTo(line_start) >
	lift_tolerance ||
	surfA->PointAt(line_endA.x, line_endA.y).DistanceTo(line_end) >
	lift_tolerance ||
	surfB->PointAt(line_startB.x, line_startB.y).DistanceTo(line_start) >
	lift_tolerance ||
	surfB->PointAt(line_endB.x, line_endB.y).DistanceTo(line_end) >
	lift_tolerance)
    {
	return false;
    }

    ON_LineCurve *curve3d = new ON_LineCurve(line_start, line_end);
    ON_LineCurve *curveA = new ON_LineCurve(line_startA, line_endA);
    ON_LineCurve *curveB = new ON_LineCurve(line_startB, line_endB);
    // The inverse map omits the bilinear corner residual. Bound that
    // term over the complete line, together with the affine endpoint
    // error, before replacing general surface marching by this section.
    const auto certified = [&](const AffinePlanarSurface &map, double error, const ON_Curve &uv) {
	if (error <= ON_ZERO_TOLERANCE)
	    return true;
	const double residual = std::max(
	    map.PointAt(ON_2dPoint(uv.PointAtStart())).DistanceTo(line_start),
	    map.PointAt(ON_2dPoint(uv.PointAtEnd())).DistanceTo(line_end));
	return bounded_bilinear_section(map, error, uv, isect_tol - residual);
    };
    if (!curveA->ChangeDimension(2) || !curveB->ChangeDimension(2) ||
	!certified(affineA, errorA, *curveA) || !certified(affineB, errorB, *curveB)) {
	delete curve3d;
	delete curveA;
	delete curveB;
	return false;
    }

    ON_SSX_EVENT event;
    if (set_ssx_event_from_curves(event, curve3d, curveA, curveB, surfA, surfB,
	    shallow_crossing))
	return false;
    events.Append(event);
    event.m_curve3d = NULL;
    event.m_curveA = NULL;
    event.m_curveB = NULL;
    return true;
}


static bool
surface_control_vertex(const ON_NurbsSurface &surface, int u_index,
	int v_index, ON_4dPoint &control_vertex)
{
    if (surface.IsRational()) {
	if (!surface.GetCV(u_index, v_index, control_vertex))
	    return false;
    } else {
	ON_3dPoint control_point;
	if (!surface.GetCV(u_index, v_index, control_point))
	    return false;
	control_vertex = ON_4dPoint(control_point.x, control_point.y,
	    control_point.z, 1.0);
    }

    return std::isfinite(control_vertex.x) &&
	std::isfinite(control_vertex.y) &&
	std::isfinite(control_vertex.z) &&
	std::isfinite(control_vertex.w) &&
	control_vertex.w > ON_ZERO_TOLERANCE;
}


static double
homogeneous_plane_value(const ON_Plane &plane,
	const ON_4dPoint &control_vertex)
{
    const ON_3dPoint control_point(control_vertex.x / control_vertex.w,
	control_vertex.y / control_vertex.w,
	control_vertex.z / control_vertex.w);
    return control_vertex.w * plane.DistanceTo(control_point);
}


static double
homogeneous_plane_roundoff(const ON_Plane &plane, const ON_4dPoint &p)
{
    // Scale by the terms of the plane equation rather than every
    // coordinate. Allow 32 rounding units for dehomogenization and projection.
    constexpr double rounding_units = 32.0;
    const ON_PlaneEquation &e = plane.plane_equation;
    const double scale = std::fabs(e.x * p.x) + std::fabs(e.y * p.y) +
	std::fabs(e.z * p.z) + std::fabs(e.d * p.w);
    return rounding_units * ON_EPSILON * scale;
}


enum class PlaneRuledSection { Unresolved, Disjoint, Isocurve };


static constexpr int cubic_degree = 3;

static bool
polynomial_bicubic(const ON_NurbsSurface &surface)
{
    return !surface.IsRational() && surface.Degree(0) == cubic_degree &&
	surface.Degree(1) == cubic_degree;
}


/* A plane can cut across the rulings or contain an entire ruling.  In
 * either case the plane equation restricted to the surface is a scalar
 * spline in homogeneous coordinates.  Strictly ordered coefficients
 * along one direction make its root unique for each parameter in the
 * other direction.  Check the whole candidate isocurve before using it. */
static PlaneRuledSection
plane_ruled_isocurve(const ON_Plane &plane,
	const ON_NurbsSurface &surface, int direction,
	double identity_tolerance, double &parameter,
	std::unique_ptr<ON_Curve> &curve)
{
    const int other = 1 - direction;
    const int count = surface.CVCount(direction);
    const bool linear = surface.Degree(direction) == 1 && count == 2;
    if (surface.IsClosed(direction) ||
	(!linear && !polynomial_bicubic(surface) &&
	    (surface.Degree(other) != 1 || surface.CVCount(other) != 2)))
	return PlaneRuledSection::Unresolved;

    int first_nonpositive = count, last_nonpositive = -1;
    int first_nonnegative = count, last_nonnegative = -1;
    bool increasing = true, decreasing = true;
    double largest_change = 0.0;
    double fraction = 0.0;
    for (int j = 0; j < surface.CVCount(other); ++j) {
	double previous = 0.0;
	double previous_weight = 0.0;
	for (int i = 0; i < count; ++i) {
	    ON_4dPoint control;
	    if (!surface_control_vertex(surface, direction ? j : i,
		    direction ? i : j, control))
		return PlaneRuledSection::Unresolved;
	    const double value = homogeneous_plane_value(plane, control);
	    const double distance = value / control.w;
	    if (!std::isfinite(distance))
		return PlaneRuledSection::Unresolved;
	    if (distance <= identity_tolerance) {
		first_nonpositive = std::min(first_nonpositive, i);
		last_nonpositive = std::max(last_nonpositive, i);
	    }
	    if (distance >= -identity_tolerance) {
		first_nonnegative = std::min(first_nonnegative, i);
		last_nonnegative = std::max(last_nonnegative, i);
	    }
	    if (i) {
		const double delta = value - previous;
		if (!std::isfinite(delta))
		    return PlaneRuledSection::Unresolved;
		const double guard = identity_tolerance *
		    std::max(control.w, previous_weight);
		increasing = increasing && delta > guard;
		decreasing = decreasing && delta < -guard;
		const double change = std::fabs(distance - previous / previous_weight);
		if (linear && std::fabs(delta) > guard && change > largest_change) {
		    fraction = -previous / delta;
		    largest_change = change;
		}
	    }
	    previous = value;
	    previous_weight = control.w;
	}
    }

    // The positive-weight control hull separates even very close surfaces.
    if (first_nonpositive == count || first_nonnegative == count)
	return PlaneRuledSection::Disjoint;
    if (!increasing && !decreasing) {
	// A curved profile can turn before it crosses the plane.  If
	// both rails change sign once at the same control index, every
	// intermediate section also has one sign change.  The variation
	// diminishing property then guarantees a unique crossing.  A
	// coefficient close to zero belongs to both ranges and prevents
	// this shortcut.
	if (linear || (last_nonpositive >= first_nonnegative &&
		last_nonnegative >= first_nonpositive))
	    return PlaneRuledSection::Unresolved;
	increasing = last_nonpositive < first_nonnegative;
    }

    const ON_Interval domain = surface.Domain(direction);
    if (linear) {
	if (largest_change <= identity_tolerance || !std::isfinite(fraction))
	    return PlaneRuledSection::Unresolved;
	parameter = domain.ParameterAt(std::max(0.0, std::min(1.0, fraction)));
    } else {
	// Bisect a middle section, then verify every control of the
	// resulting isocurve. The profile need not be a straight ruling.
	const double middle = surface.Domain(other).Mid();
	ON_Interval bracket = domain;
	for (;;) {
	    parameter = bracket.Mid();
	    if (!bracket.Includes(parameter, true))
		return PlaneRuledSection::Unresolved;
	    const ON_3dPoint point = direction ? surface.PointAt(middle, parameter) :
		surface.PointAt(parameter, middle);
	    const double distance = plane.DistanceTo(point);
	    if (!point.IsValid() || !std::isfinite(distance))
		return PlaneRuledSection::Unresolved;
	    if (std::fabs(distance) <= 0.5 * identity_tolerance)
		break;
	    if ((distance < 0.0) == increasing)
		bracket.Set(parameter, bracket.Max());
	    else
		bracket.Set(bracket.Min(), parameter);
	}
    }

    if (!std::isfinite(parameter))
	return PlaneRuledSection::Unresolved;
    curve.reset(surface.IsoCurve(other, parameter));
    const ON_NurbsCurve *nurbs = ON_NurbsCurve::Cast(curve.get());
    if (!nurbs || nurbs->Dimension() != 3 || !nurbs->IsValid())
	return PlaneRuledSection::Unresolved;
    for (int i = 0; i < nurbs->CVCount(); ++i) {
	ON_4dPoint cv;
	if (!nurbs->GetCV(i, cv) || !(cv.w > ON_ZERO_TOLERANCE) ||
	    !(std::fabs(homogeneous_plane_value(plane, cv)) <= identity_tolerance * cv.w))
	    return PlaneRuledSection::Unresolved;
    }
    return PlaneRuledSection::Isocurve;
}


static bool
parameter_in_domain(double parameter, const ON_Interval &domain,
	double tolerance)
{
    return std::isfinite(parameter) &&
	parameter >= domain.Min() - tolerance &&
	parameter <= domain.Max() + tolerance;
}


ON_Curve *
affine_planar_parameter_curve(const ON_Curve &model_curve,
	const ON_Plane &plane, const AffinePlanarSurface &mapping,
	double identity_tolerance, bool require_closed)
{
    const double u_dot_u = ON_DotProduct(mapping.m_u_direction,
	mapping.m_u_direction);
    const double u_dot_v = ON_DotProduct(mapping.m_u_direction,
	mapping.m_v_direction);
    const double v_dot_v = ON_DotProduct(mapping.m_v_direction,
	mapping.m_v_direction);
    const double determinant = u_dot_u * v_dot_v - u_dot_v * u_dot_v;
    if (std::isfinite(determinant) &&
	determinant > ON_EPSILON * u_dot_u * v_dot_v)
    {
	const ON_3dVector u_dual = (v_dot_v * mapping.m_u_direction -
	    u_dot_v * mapping.m_v_direction) / determinant;
	const ON_3dVector v_dual = (u_dot_u * mapping.m_v_direction -
	    u_dot_v * mapping.m_u_direction) / determinant;
	const ON_3dVector u_coeff = mapping.m_u_domain.Length() * u_dual;
	const ON_3dVector v_coeff = mapping.m_v_domain.Length() * v_dual;
	ON_3dVector normal = plane.Normal();
	if (normal.Unitize()) {
	    ON_Xform parameter_transform = ON_Xform::IdentityTransformation;
	    for (int coordinate = 0; coordinate < 3; ++coordinate) {
		parameter_transform.m_xform[0][coordinate] = u_coeff[coordinate];
		parameter_transform.m_xform[1][coordinate] = v_coeff[coordinate];
		parameter_transform.m_xform[2][coordinate] = normal[coordinate];
	    }
	    parameter_transform.m_xform[0][3] = mapping.m_u_domain.Min() -
		ON_DotProduct(mapping.m_southwest, u_coeff);
	    parameter_transform.m_xform[1][3] = mapping.m_v_domain.Min() -
		ON_DotProduct(mapping.m_southwest, v_coeff);
	    parameter_transform.m_xform[2][3] =
		-ON_DotProduct(mapping.m_southwest, normal);

	    std::unique_ptr<ON_Curve> transformed(model_curve.DuplicateCurve());
	    ON_BoundingBox parameter_bounds;
	    const bool have_bounds = transformed &&
		transformed->Transform(parameter_transform) &&
		transformed->ChangeDimension(2) && transformed->IsValid() &&
		(!require_closed || transformed->IsClosed()) &&
		transformed->GetTightBoundingBox(parameter_bounds) &&
		parameter_bounds.IsValid();
	    bool synchronized = have_bounds;
	    if (synchronized) {
		const ON_Interval domain = model_curve.Domain();
		const int sample_count = std::max(16,
		    2 * model_curve.SpanCount());
		for (int sample_index = 0; sample_index <= sample_count;
		     ++sample_index)
		{
		    const double parameter = domain.ParameterAt(
			(double)sample_index / sample_count);
		    const ON_3dPoint model_point = model_curve.PointAt(parameter);
		    const ON_3dPoint uv = transformed->PointAt(parameter);
		    if (!model_point.IsValid() || !uv.IsValid() ||
			mapping.m_southwest.IsValid() == false ||
			plane.DistanceTo(model_point) > identity_tolerance ||
			plane.DistanceTo(model_point) < -identity_tolerance)
		    {
			synchronized = false;
			break;
		    }
		    const ON_3dPoint lifted = mapping.PointAt(uv);
		    if (!lifted.IsValid() ||
			lifted.DistanceTo(model_point) > identity_tolerance)
		    {
			synchronized = false;
			break;
		    }
		}
	    }
	    if (synchronized) {
		return transformed.release();
	    }
	}
    }

    ON_NurbsCurve model_nurbs;
	if (model_curve.GetNurbForm(model_nurbs) <= 0 ||
	!model_nurbs.IsValid())
    {
	return NULL;
    }

    std::unique_ptr<ON_NurbsCurve> parameter_curve(ON_NurbsCurve::New(2,
	model_nurbs.IsRational(), model_nurbs.Order(),
	model_nurbs.CVCount()));
    if (!parameter_curve)
	return NULL;
    for (int knot_index = 0; knot_index < model_nurbs.KnotCount();
	 ++knot_index)
    {
	if (!parameter_curve->SetKnot(knot_index,
		model_nurbs.Knot(knot_index)))
	{
	    return NULL;
	}
    }

    for (int control_index = 0;
	 control_index < model_nurbs.CVCount(); ++control_index)
    {
	ON_4dPoint control_vertex;
	if (!model_nurbs.GetCV(control_index, control_vertex) ||
	    !std::isfinite(control_vertex.x) ||
	    !std::isfinite(control_vertex.y) ||
	    !std::isfinite(control_vertex.z) ||
	    !std::isfinite(control_vertex.w) ||
	    control_vertex.w <= ON_ZERO_TOLERANCE)
	{
	    return NULL;
	}
	const ON_3dPoint control_point(control_vertex.x / control_vertex.w,
	    control_vertex.y / control_vertex.w,
	    control_vertex.z / control_vertex.w);
	if (!control_point.IsValid() ||
	    std::fabs(plane.DistanceTo(control_point)) > identity_tolerance)
	{
	    return NULL;
	}

	ON_2dPoint parameter;
	if (!mapping.ParametersAt(control_point, parameter))
	{
	    return NULL;
	}

	if (model_nurbs.IsRational()) {
	    const double homogeneous[3] = {
		parameter.x * control_vertex.w,
		parameter.y * control_vertex.w,
		control_vertex.w
	    };
	    if (!parameter_curve->SetCV(control_index,
		    ON::homogeneous_rational, homogeneous))
	    {
		return NULL;
	    }
	} else {
	    const double coordinates[2] = {parameter.x, parameter.y};
	    if (!parameter_curve->SetCV(control_index, ON::not_rational,
		    coordinates))
	    {
		return NULL;
	    }
	}
    }

    if (!parameter_curve->IsValid() ||
	(require_closed && !parameter_curve->IsClosed()))
	return NULL;
    return parameter_curve.release();
}


static bool
planar_ruled_event_is_coherent(const ON_Curve &model_curve,
	const ON_Curve &plane_curve, const ON_Curve &ruled_curve,
	const ON_Surface &plane_surface, const ON_Surface &ruled_surface,
	double tolerance, const AffinePlanarSurface *extension = nullptr)
{
    const ON_Interval domain = model_curve.Domain();
    if (plane_curve.Domain() != domain || ruled_curve.Domain() != domain)
	return false;
    const int sample_count = std::max(16, 2 * model_curve.SpanCount());
    for (int sample_index = 0; sample_index <= sample_count; ++sample_index) {
	const double parameter = domain.ParameterAt(
	    (double)sample_index / sample_count);
	const ON_3dPoint model_point = model_curve.PointAt(parameter);
	const ON_3dPoint plane_parameter = plane_curve.PointAt(parameter);
	const ON_3dPoint ruled_parameter = ruled_curve.PointAt(parameter);
	if (!model_point.IsValid() || !plane_parameter.IsValid() || !ruled_parameter.IsValid())
	    return false;
	// A complete section can extend many patch widths past a trim.
	// Extrapolating a bilinear patch amplifies corner roundoff there.
	// Still check the actual surface everywhere on the patch.
	const bool outside = extension && (!extension->m_u_domain.Includes(plane_parameter.x) ||
	    !extension->m_v_domain.Includes(plane_parameter.y));
	const ON_3dPoint lifted = outside ? extension->PointAt(plane_parameter) :
	    plane_surface.PointAt(plane_parameter.x, plane_parameter.y);
	const ON_3dPoint ruled_point = ruled_surface.PointAt(ruled_parameter.x, ruled_parameter.y);
	if (!lifted.IsValid() || !ruled_point.IsValid())
	    return false;
	const double plane_distance = lifted.DistanceTo(model_point);
	const double ruled_distance = ruled_point.DistanceTo(model_point);
	if (plane_distance > tolerance || ruled_distance > tolerance)
	{
	    bu_log("planar event coherence failed at sample %d: plane %.17g ruled %.17g tolerance %.17g, model %.17g, plane %.17g, ruled %.17g\n",
		sample_index, plane_distance, ruled_distance, tolerance,
		parameter, plane_parameter.x, ruled_parameter.x);
	    return false;
	}
    }
    return true;
}


struct PlanarRuledSectionSample {
    double ruling_parameter;
    ON_3dPoint model_points[2];
    ON_3dPoint plane_parameters[2];
    ON_3dPoint ruled_parameters[2];
};


static bool
sample_planar_ruled_section(const ON_Plane &plane,
	const ON_PlaneSurface &broad_plane_surface,
	const AffinePlanarSurface &plane_mapping,
	const ON_Surface &ruled_surface, int ruling_direction,
	const ON_Interval &curve_domain, double ruling_parameter,
	double isect_tol, double ruled_parameter_tolerance,
	PlanarRuledSectionSample &sample)
{
    const int curve_direction = 1 - ruling_direction;
    std::unique_ptr<ON_Curve> section_curve(ruled_surface.IsoCurve(
	curve_direction, ruling_parameter));
    if (!section_curve || !section_curve->IsValid() ||
	section_curve->Dimension() != 3)
    {
	return false;
    }

    ON_Interval section_domain = section_curve->Domain();
    section_domain.MakeIncreasing();
    if (!section_domain.IsIncreasing() ||
	std::fabs(section_domain.Min() - curve_domain.Min()) >
	    ruled_parameter_tolerance ||
	std::fabs(section_domain.Max() - curve_domain.Max()) >
	    ruled_parameter_tolerance)
    {
	return false;
    }

    ON_SimpleArray<ON_X_EVENT> section_events;
    const int section_count = ON_Intersect(section_curve.get(),
	&broad_plane_surface, section_events, isect_tol, 2.0 * isect_tol,
	&section_domain, NULL, NULL);
    if (section_count <= 0)
	return false;

    const double curve_length = curve_domain.Length();
    const double parameter_guard = std::max(
	8.0 * ruled_parameter_tolerance,
	4096.0 * ON_EPSILON * std::max(1.0, curve_length));
    // A periodic section needs extra clearance to keep a root from
    // switching ends at the seam.  On a trimmed, open section a root
    // just inside the domain has a unique parameter.
    const double end_guard = section_curve->IsClosed() ?
	parameter_guard : ruled_parameter_tolerance;
    std::vector<double> roots;
    for (int event_index = 0; event_index < section_events.Count();
	 ++event_index)
    {
	const ON_X_EVENT &section_event = section_events[event_index];
	if (section_event.m_type != ON_X_EVENT::csx_point)
	    return false;
	const double parameter = section_event.m_a[0];
	if (!std::isfinite(parameter) ||
	    parameter <= curve_domain.Min() + end_guard ||
	    parameter >= curve_domain.Max() - end_guard)
	{
	    return false;
	}

	bool duplicate = false;
	for (size_t root_index = 0; root_index < roots.size(); ++root_index) {
	    if (std::fabs(parameter - roots[root_index]) <= parameter_guard) {
		duplicate = true;
		break;
	    }
	}
	if (!duplicate)
	    roots.push_back(parameter);
    }
    if (roots.size() != 2)
	return false;
    std::sort(roots.begin(), roots.end());
    if (roots[1] - roots[0] <= parameter_guard)
	return false;

    ON_3dVector plane_normal = plane.Normal();
    if (!plane_normal.Unitize())
	return false;
    const double angular_tolerance = std::max(1.0e-10,
	isect_tol / std::max(1.0, section_curve->BoundingBox().Diagonal().Length()));
    sample.ruling_parameter = ruling_parameter;
    for (int branch = 0; branch < 2; ++branch) {
	const ON_2dPoint ruled_parameter = ruling_direction == 0 ?
	    ON_2dPoint(ruling_parameter, roots[branch]) :
	    ON_2dPoint(roots[branch], ruling_parameter);
	const ON_3dPoint model_point = ruled_surface.PointAt(
	    ruled_parameter.x, ruled_parameter.y);
	ON_2dPoint plane_parameter;
	ON_3dVector ruled_normal;
	if (!model_point.IsValid() ||
	    std::fabs(plane.DistanceTo(model_point)) > 2.0 * isect_tol ||
	    !plane_mapping.ParametersAt(model_point, plane_parameter) ||
	    !plane_parameter.IsValid() ||
	    !ruled_surface.EvNormal(ruled_parameter.x, ruled_parameter.y,
		ruled_normal) ||
	    !ruled_normal.Unitize() ||
	    ON_CrossProduct(plane_normal, ruled_normal).Length() <=
		angular_tolerance)
	{
	    return false;
	}

	sample.model_points[branch] = model_point;
	sample.plane_parameters[branch] = ON_3dPoint(plane_parameter.x,
	    plane_parameter.y, 0.0);
	sample.ruled_parameters[branch] = ON_3dPoint(ruled_parameter.x,
	    ruled_parameter.y, 0.0);
    }

    return sample.model_points[0].DistanceTo(sample.model_points[1]) >
	4.0 * isect_tol;
}


static bool
planar_ruled_sample_pairing_is_stable(
	const std::vector<PlanarRuledSectionSample> &samples,
	int curve_direction, const ON_Interval &curve_domain,
	double isect_tol)
{
    if (samples.size() < 2)
	return false;

    const double maximum_parameter_step = 0.45 * curve_domain.Length();
    for (size_t sample_index = 1; sample_index < samples.size();
	 ++sample_index)
    {
	const PlanarRuledSectionSample &previous = samples[sample_index - 1];
	const PlanarRuledSectionSample &current = samples[sample_index];
	const double direct_distance =
	    previous.model_points[0].DistanceTo(current.model_points[0]) +
	    previous.model_points[1].DistanceTo(current.model_points[1]);
	const double crossed_distance =
	    previous.model_points[0].DistanceTo(current.model_points[1]) +
	    previous.model_points[1].DistanceTo(current.model_points[0]);
	if (!std::isfinite(direct_distance) ||
	    !std::isfinite(crossed_distance) ||
	    direct_distance + 4.0 * isect_tol >= crossed_distance)
	{
	    return false;
	}

	for (int branch = 0; branch < 2; ++branch) {
	    if (std::fabs(current.ruled_parameters[branch][curve_direction] -
		    previous.ruled_parameters[branch][curve_direction]) >
		maximum_parameter_step)
	    {
		/* This is either a periodic seam crossing or an under-resolved
		 * pairing.  Both require a split that this conservative path does
		 * not attempt. */
		return false;
	    }
	}
    }
    return true;
}


static bool
make_planar_ruled_sample_curves(
	const std::vector<PlanarRuledSectionSample> &samples, int branch,
	std::unique_ptr<ON_Curve> &model_curve,
	std::unique_ptr<ON_Curve> &plane_curve,
	std::unique_ptr<ON_Curve> &ruled_curve)
{
    ON_3dPointArray model_points;
    ON_3dPointArray plane_parameters;
    ON_3dPointArray ruled_parameters;
    ON_SimpleArray<double> curve_parameters;
    for (size_t sample_index = 0; sample_index < samples.size();
	 ++sample_index)
    {
	model_points.Append(samples[sample_index].model_points[branch]);
	plane_parameters.Append(samples[sample_index].plane_parameters[branch]);
	ruled_parameters.Append(samples[sample_index].ruled_parameters[branch]);
	curve_parameters.Append(samples[sample_index].ruling_parameter);
    }

    std::unique_ptr<ON_PolylineCurve> model_polyline(
	new ON_PolylineCurve(model_points, curve_parameters));
    std::unique_ptr<ON_PolylineCurve> plane_polyline(
	new ON_PolylineCurve(plane_parameters, curve_parameters));
    std::unique_ptr<ON_PolylineCurve> ruled_polyline(
	new ON_PolylineCurve(ruled_parameters, curve_parameters));
    if (!model_polyline || !plane_polyline || !ruled_polyline ||
	!plane_polyline->ChangeDimension(2) ||
	!ruled_polyline->ChangeDimension(2) ||
	!model_polyline->IsValid() || !plane_polyline->IsValid() ||
	!ruled_polyline->IsValid() || model_polyline->IsClosed() ||
	plane_polyline->IsClosed() || ruled_polyline->IsClosed())
    {
	return false;
    }

    model_curve.reset(model_polyline.release());
    plane_curve.reset(plane_polyline.release());
    ruled_curve.reset(ruled_polyline.release());
    return true;
}


static bool
append_general_planar_ruled_ssi_events(
	const ON_Plane &plane, const AffinePlanarSurface &plane_mapping,
	const ON_Surface *plane_surface, const ON_Surface *ruled_surface,
	bool plane_is_surfaceA, int ruling_direction,
	const ON_Interval &ruling_domain, const ON_Interval &curve_domain,
	double coordinate_scale, double isect_tol,
	double ruled_parameter_tolerance,
	ON_ClassArray<ON_SSX_EVENT> &events)
{
    ON_PlaneSurface broad_plane_surface(plane);
    const double plane_extent = 4.0 * std::max(1.0, coordinate_scale);
    if (!broad_plane_surface.SetExtents(0,
	    ON_Interval(-plane_extent, plane_extent)) ||
	!broad_plane_surface.SetExtents(1,
	    ON_Interval(-plane_extent, plane_extent)))
    {
	return false;
    }

    for (int segment_count = 8; segment_count <= 256;
	 segment_count *= 2)
    {
	std::vector<PlanarRuledSectionSample> samples;
	samples.reserve(segment_count + 1);
	bool sampled = true;
	for (int sample_index = 0; sample_index <= segment_count;
	     ++sample_index)
	{
	    PlanarRuledSectionSample sample;
	    const double ruling_parameter = ruling_domain.ParameterAt(
		(double)sample_index / segment_count);
	    if (!sample_planar_ruled_section(plane, broad_plane_surface,
		    plane_mapping, *ruled_surface, ruling_direction,
		    curve_domain, ruling_parameter, isect_tol,
		    ruled_parameter_tolerance, sample))
	    {
		sampled = false;
		break;
	    }
	    samples.push_back(sample);
	}
	if (!sampled)
	    return false;
	if (!planar_ruled_sample_pairing_is_stable(samples,
		1 - ruling_direction, curve_domain, isect_tol))
	{
	    continue;
	}

	std::unique_ptr<ON_Curve> model_curves[2];
	std::unique_ptr<ON_Curve> plane_curves[2];
	std::unique_ptr<ON_Curve> ruled_curves[2];
	bool coherent = true;
	for (int branch = 0; branch < 2; ++branch) {
	    if (!make_planar_ruled_sample_curves(samples, branch,
		    model_curves[branch], plane_curves[branch],
		    ruled_curves[branch]) ||
		!planar_ruled_event_is_coherent(*model_curves[branch],
		    *plane_curves[branch], *ruled_curves[branch],
		    *plane_surface, *ruled_surface, isect_tol))
	    {
		coherent = false;
		break;
	    }
	}
	if (!coherent)
	    continue;

	for (int branch = 0; branch < 2; ++branch) {
	    ON_SSX_EVENT event;
	    ON_Curve *curveA = plane_is_surfaceA ?
		plane_curves[branch].release() : ruled_curves[branch].release();
	    ON_Curve *curveB = plane_is_surfaceA ?
		ruled_curves[branch].release() : plane_curves[branch].release();
	    set_ssx_event_from_curves(event, model_curves[branch].release(),
		curveA, curveB, plane_is_surfaceA ? plane_surface :
		ruled_surface, plane_is_surfaceA ? ruled_surface :
		plane_surface);
	    events.Append(event);
	    event.m_curve3d = NULL;
	    event.m_curveA = NULL;
	    event.m_curveB = NULL;
	}
	return true;
    }
    return false;
}


/* Intersect a plane with every ruling of a NURBS strip.  In
 * homogeneous coordinates the two rails A(t), B(t) have signed plane
 * values a(t), b(t).  The section is aB - bA and its ruling fraction is
 * a/(a-b).  Construct both curves on the same Bezier spans so the model
 * and parameter curves agree even across the surface seam.  Strictly
 * opposite control hulls prove that every ruling has exactly one cut.
 * At the ends of a clipped strip the cut can be on a rail itself. */
static bool
planar_ruled_section(const ON_NurbsSurface &surface, int ruling,
    const ON_Plane &plane, double tolerance,
    ON_NurbsCurve &model, ON_NurbsCurve &parameters)
{
    const int profile = 1 - ruling;
    const int degree = surface.Degree(profile);
    const int spans = surface.SpanCount(profile);
    // ON_BinomialCoefficient is exact and nonrecursive through degree 52.
    constexpr int max_product_degree = 52;
    if (surface.Degree(ruling) != 1 || surface.CVCount(ruling) != 2 ||
	degree < 1 || degree > max_product_degree / 2 || spans < 1)
	return false;

    const int product_degree = 2 * degree;
    if (spans >= std::numeric_limits<int>::max() / product_degree - 1)
	return false;
    const int count = spans * product_degree + 1;
    if (!model.Create(3, true, product_degree + 1, count) ||
	!parameters.Create(2, true, product_degree + 1, count))
	return false;

    const ON_Interval domain = surface.Domain(ruling);
    const bool closed = surface.IsClosed(profile);
    int offset = 0;
    for (int span = 0; span < surface.CVCount(profile) - degree; ++span) {
	const ON_Interval interval(surface.Knot(profile, span + degree - 1),
	    surface.Knot(profile, span + degree));
	if (!interval.IsIncreasing())
	    continue;

	ON_BezierSurface patch;
	if (!surface.ConvertSpanToBezier(profile == 0 ? span : 0,
		profile == 1 ? span : 0, patch))
	    return false;

	struct RailPair {
	    ON_4dPoint start, end;
	    double start_distance, end_distance;
	};
	std::vector<RailPair> rails(degree + 1);
	for (int i = 0; i <= degree; ++i) {
	    RailPair &pair = rails[i];
	    if (!patch.GetCV(profile == 0 ? i : 0, profile == 1 ? i : 0, pair.start) ||
		!patch.GetCV(profile == 0 ? i : 1, profile == 1 ? i : 1, pair.end) ||
		!(pair.start.w > 0.0) || !(pair.end.w > 0.0))
		return false;
	    double a = homogeneous_plane_value(plane, pair.start);
	    double b = homogeneous_plane_value(plane, pair.end);
	    const bool at_start = !offset && !i;
	    const bool at_end = offset + product_degree == count - 1 && i == degree;
	    const bool on_start = std::fabs(a) <= tolerance * pair.start.w;
	    const bool on_end = std::fabs(b) <= tolerance * pair.end.w;
	    if (on_start || on_end) {
		const bool tangent_control = degree == 2 && i == 1;
		if (closed || !(at_start || at_end || tangent_control) || (on_start && on_end))
		    return false;
		if (on_start)
		    a = 0.0;
		else
		    b = 0.0;
	    } else if ((a > 0.0) == (b > 0.0)) {
		return false;
	    }
	    if (i && (a > b) != (rails[0].start_distance > rails[0].end_distance))
		return false;
	    pair.start_distance = a;
	    pair.end_distance = b;
	}

	// A quadratic tangent to the plane at an end has two zero
	// coefficients there. The other endpoint must lie strictly
	// off the plane so the open span stays on one side.
	if (degree == 2) {
	    for (auto distance : {&RailPair::start_distance, &RailPair::end_distance}) {
		if (ZERO(rails[1].*distance) &&
		    ZERO(rails[0].*distance) == ZERO(rails[2].*distance))
		    return false;
	    }
	}

	// Products of Bernstein polynomials share one coefficient per i+j.
	// The profile parameter is the degree-elevated linear function t.
	for (int k = 0; k <= product_degree; ++k) {
	    if (offset && !k)
		continue;
	    ON_4dPoint point(0.0, 0.0, 0.0, 0.0);
	    ON_4dPoint uv(0.0, 0.0, 0.0, 0.0);
	    const double divisor = ON_BinomialCoefficient(k, product_degree - k);
	    for (int i = std::max(0, k - degree); i <= std::min(k, degree); ++i) {
		const int j = k - i;
		const double coefficient = ON_BinomialCoefficient(i, degree - i) *
		    ON_BinomialCoefficient(j, degree - j) / divisor;
		const double a = coefficient * std::fabs(rails[i].start_distance);
		const double b = coefficient * std::fabs(rails[i].end_distance);
		for (int c = 0; c < 4; ++c)
		    point[c] += a * rails[j].end[c] + b * rails[j].start[c];
		uv[profile] += (a + b) * interval.ParameterAt(double(j) / degree);
		uv[ruling] += a * domain.Max() + b * domain.Min();
		uv.w += a + b;
	    }
	    if (!model.SetCV(offset + k, point) || !parameters.SetCV(offset + k, uv))
		return false;
	}
	for (int i = 0; i < product_degree; ++i) {
	    if (!model.SetKnot(offset + i, interval.Min()) ||
		!parameters.SetKnot(offset + i, interval.Min()))
		return false;
	}
	offset += product_degree;
    }
    for (int i = offset; i < model.KnotCount(); ++i) {
	if (!model.SetKnot(i, surface.Domain(profile).Max()) ||
	    !parameters.SetKnot(i, surface.Domain(profile).Max()))
	    return false;
    }
    return offset == count - 1 && model.IsValid() && parameters.IsValid() &&
	model.IsClosed() == closed;
}


// A quadratic rail can enter and leave a plane in the same knot span.
// Split at stationary values as well as roots so the control hulls on
// either side certify the sign even near a grazing cut.
template <typename SpanControls>
static bool
quadratic_plane_breaks(int count, const double *knots, bool closed,
    const ON_Plane &plane, double tolerance, std::vector<double> &roots,
    std::vector<double> &extrema, bool split_tangencies,
    std::vector<double> *tangencies, SpanControls controls)
{
    int seam_side = 0, incoming_side = 0;
    bool incoming_tangent = false, seam_tangent = false;
    // A rail uses every contact as an interval boundary. A meridian
    // needs two incident spans to distinguish a tangent from a crossing
    // and collects those roots separately.
    auto *tangent_knots = split_tangencies ? &roots : tangencies;
    for (int span = 0; span < count - 2; ++span) {
	const ON_Interval domain(knots[span + 1], knots[span + 2]);
	if (!domain.IsIncreasing())
	    continue;

	ON_4dPoint cv[3];
	if (!controls(span, cv))
	    return false;
	double values[3];
	double max_weight = 0.0;
	for (int i = 0; i < 3; ++i) {
	    const ON_4dPoint &point = cv[i];
	    if (!(point.w > ON_ZERO_TOLERANCE))
		return false;
	    values[i] = homogeneous_plane_value(plane, point);
	    max_weight = std::max(max_weight, point.w);
	}

	const double guard = max_weight * tolerance;
	const bool at_start = std::fabs(values[0]) <= guard;
	const bool at_end = std::fabs(values[2]) <= guard;
	if (at_start || at_end) {
	    // A double root has its adjacent control on the plane.
	    // The far control still bounds the entire open span on
	    // one side. Require agreement across an interior knot.
	    const double far_value = values[at_start ? 2 : 0];
	    const int side = far_value > guard ? 1 : -1;
	    const bool tangent = tangent_knots && std::fabs(values[1]) <= guard;
	    if (side * far_value <= guard || (!tangent && side * values[1] <= guard))
		return false;
	    if (at_start) {
		if (span == 0) {
		    if (tangent && !split_tangencies)
			return false;
		    seam_tangent = tangent;
		    seam_side = side;
		} else {
		    if (tangent != incoming_tangent ||
			incoming_side != (tangent ? side : -side))
			return false;
		    (tangent ? *tangent_knots : roots).push_back(domain.Min());
		}
		incoming_side = 0;
		incoming_tangent = false;
	    } else {
		if (incoming_side)
		    return false;
		incoming_side = side;
		incoming_tangent = tangent;
	    }
	    continue;
	}
	if (incoming_side)
	    return false;
	if ((values[0] > guard && values[1] > guard && values[2] > guard) ||
	    (values[0] < -guard && values[1] < -guard && values[2] < -guard))
	    continue;

	const double a = values[0] - 2.0 * values[1] + values[2];
	const double b = 2.0 * (values[1] - values[0]);
	const double c = values[0];
	if (!ZERO(a)) {
	    const double t = -b / (2.0 * a);
	    if (t > 0.0 && t < 1.0) {
		if (std::fabs((a * t + b) * t + c) <= guard)
		    return false;
		extrema.push_back(domain.ParameterAt(t));
	    }
	}

	double first, second;
	const int status = ON_SolveQuadraticEquation(a, b, c, &first, &second);
	if (status == 2)
	    continue; // Complex conjugate pair.
	// OpenNURBS returns -1 and the linear root when a is zero.
	if (status != 0 && status != -1)
	    return false;
	if (first > 0.0 && first < 1.0)
	    roots.push_back(domain.ParameterAt(first));
	if (status == 0 && second > 0.0 && second < 1.0)
	    roots.push_back(domain.ParameterAt(second));
    }
    if (closed) {
	// A meridian needs an explicit root in the requested domain.
	// Leave seam contacts to the general curve/plane intersection.
	// A rail already has a cut here. Check whether the incident
	// spans approach it from the same side or opposite sides.
	if (tangencies && seam_side)
	    return false;
	return incoming_tangent == seam_tangent &&
	    incoming_side == (seam_tangent ? seam_side : -seam_side);
    }
    if (incoming_tangent && !split_tangencies)
	return false;

    // An open profile has two distinct ends. Either may lie in
    // the plane with just one incident span to certify the root.
    if (seam_side)
	roots.push_back(knots[1]);
    if (incoming_side)
	roots.push_back(knots[count - 1]);
    return true;
}


static bool
quadratic_rail_breaks(const ON_NurbsSurface &surface, int profile, int rail,
    const ON_Plane &plane, double tolerance, std::vector<double> &roots,
    std::vector<double> &extrema, bool allow_tangent_knots = false)
{
    return quadratic_plane_breaks(surface.CVCount(profile), surface.m_knot[profile],
	surface.IsClosed(profile), plane, tolerance, roots, extrema,
	allow_tangent_knots, nullptr,
	[&](int span, ON_4dPoint *cv) {
	    ON_BezierSurface patch;
	    if (!surface.ConvertSpanToBezier(profile ? 0 : span, profile ? span : 0, patch))
		return false;
	    for (int i = 0; i < 3; ++i) {
		if (!patch.GetCV(profile ? rail : i, profile ? i : rail, cv[i]))
		    return false;
	    }
	    return true;
	});
}


// A meridian tangent at a knot can look like a curve/plane overlap.
// Require both incident spans to agree before emitting a single root.
static bool
quadratic_meridian_roots(const ON_Curve &curve, const ON_Plane &plane,
    double roundoff, std::vector<double> &roots, std::vector<double> &tangencies)
{
    const ON_NurbsCurve *profile = ON_NurbsCurve::Cast(&curve);
    if (!profile || profile->Degree() != 2)
	return false;
    std::vector<double> extrema;
    return quadratic_plane_breaks(profile->CVCount(), profile->Knot(), profile->IsClosed(),
	plane, roundoff, roots, extrema, false, &tangencies, [&](int span, ON_4dPoint *cv) {
	    ON_BezierCurve patch;
	    if (!profile->ConvertSpanToBezier(span, patch))
		return false;
	    for (int i = 0; i < 3; ++i) {
		if (!patch.GetCV(i, cv[i]))
		    return false;
	    }
	    return true;
	});
}


// Extend the support plane across the profile. The finite face may
// miss this section even when it crosses the surface elsewhere.
static bool
section_plane_roots(const ON_Curve *profile, const ON_Plane &plane,
    const ON_Interval &range, double scale, double tolerance,
    std::vector<double> &parameters)
{
    ON_PlaneSurface support(plane);
    const ON_Interval extent(-2.0 * scale, 2.0 * scale);
    if (!support.SetExtents(0, extent) || !support.SetExtents(1, extent))
	return false;
    ON_SimpleArray<ON_X_EVENT> events;
    if (ON_Intersect(profile, &support, events, tolerance, 2.0 * tolerance,
	    &range, NULL, NULL) < 0)
	return false;

    for (int i = 0; i < events.Count(); ++i) {
	if (events[i].m_type != ON_X_EVENT::csx_point)
	    return false;
	parameters.push_back(events[i].m_a[0]);
    }
    return true;
}


enum class PlaneExtent { Patch, SupportingPlane };


static bool
parameter_curve_in_patch(const ON_Curve &curve, const ON_Interval &u, const ON_Interval &v)
{
    const ON_BoundingBox box = curve.BoundingBox();
    return box.IsValid() && u.Includes(box.Min().x) && u.Includes(box.Max().x) &&
	v.Includes(box.Min().y) && v.Includes(box.Max().y);
}


static bool
append_planar_ruled_ssi_event_ordered(
	const ON_Surface *plane_surface, const ON_Surface *ruled_surface,
	bool plane_is_surfaceA, ON_ClassArray<ON_SSX_EVENT> &events,
	double isect_tol, double ruled_parameter_tolerance,
	const ON_Interval *ruled_udomain, const ON_Interval *ruled_vdomain,
	const ON_Interval *plane_udomain, const ON_Interval *plane_vdomain,
	PlaneExtent extent = PlaneExtent::Patch);


// Keep incomplete branch sets private so a fallback can start cleanly.
static bool
append_section_events(ON_ClassArray<ON_SSX_EVENT> &events,
    ON_ClassArray<ON_SSX_EVENT> &pending)
{
    for (int i = 0; i < pending.Count(); ++i) {
	ON_SSX_EVENT &event = pending[i];
	events.Append(event);
	event.m_curve3d = event.m_curveA = event.m_curveB = nullptr;
    }
    return pending.Count() > 0;
}


// A clamped profile ends on a straight ruling. Equal weights at
// its ends make the model and parameter lines run at the same rate.
struct BoundaryRuling {
    const ON_NurbsSurface &surface;
    int along;
    int side;

    ON_2dPoint uv(double fraction) const
    {
	ON_2dPoint p;
	p[along] = surface.Domain(along).ParameterAt(fraction);
	p[1 - along] = surface.Domain(1 - along)[side];
	return p;
    }

    ON_3dPoint point(int end) const
    {
	const ON_2dPoint p = uv(end);
	return surface.PointAt(p.x, p.y);
    }

    ON_3dVector normal(double fraction) const
    {
	const ON_2dPoint p = uv(fraction);
	return surface.NormalAt(p.x, p.y);
    }

    bool offsets(const ON_3dPoint &origin, bool reflect,
	std::vector<ON_3dVector> &directions) const
    {
	const int count = surface.CVCount(1 - along);
	const int edge = side * (count - 1);
	if (!EQUAL(surface.Weight(along ? edge : 0, along ? 0 : edge),
		surface.Weight(along ? edge : 1, along ? 1 : edge)))
	    return false;
	for (int i = 0; i < count; ++i) {
	    for (int end = 0; end < 2; ++end) {
		const int u = along ? i : end;
		const int v = along ? end : i;
		ON_3dPoint cv;
		if (!(surface.Weight(u, v) > 0.0) || !surface.GetCV(u, v, cv) || !cv.IsValid())
		    return false;
		if (i != edge)
		    directions.push_back(reflect ? origin - cv : cv - origin);
	    }
	}
	return true;
    }
};


// A plane through the common ruling must strictly separate all other
// control vertices. Reflect the second hull through the ruling in a
// normal section. If the projected directions fit in an open semicircle,
// its bisector supplies a normal. Verify it against the full hulls.
static bool
separated_at_ruling(const BoundaryRuling &a, const BoundaryRuling &b,
    const ON_3dPoint &origin, ON_3dVector axis, double tolerance)
{
    std::vector<ON_3dVector> directions;
    if (axis.Length() <= tolerance || !axis.Unitize() ||
	!a.offsets(origin, false, directions) || !b.offsets(origin, true, directions))
	return false;

    ON_3dVector y = ON_CrossProduct(axis, directions.front());
    if (!y.Unitize())
	return false;
    const ON_3dVector x = ON_CrossProduct(y, axis);
    double lo = 0.0, hi = 0.0;
    for (const auto &d : directions) {
	const double angle = std::atan2(y * d, x * d);
	lo = std::min(lo, angle);
	hi = std::max(hi, angle);
    }
    const double mid = 0.5 * (lo + hi);
    const ON_3dVector normal = std::cos(mid) * x + std::sin(mid) * y;
    const double roundoff = ruled_identity_tolerance(std::max(
	ruled_coordinate_scale(a.surface), ruled_coordinate_scale(b.surface)), tolerance);
    for (const auto &d : directions) {
	if (!(normal * d > roundoff))
	    return false;
    }
    return true;
}


// Marching a shared tangent edge can retrace the exact isocurve with
// hundreds of samples and zero-length segments. Use its endpoints
// only when the hulls exclude every other branch.
static bool
shared_ruling_section(const ON_Surface *a, const ON_Surface *b,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance)
{
    const auto *first = ON_NurbsSurface::Cast(a);
    const auto *second = ON_NurbsSurface::Cast(b);
    if (!first || !second)
	return false;
    const auto ruling = [](const ON_NurbsSurface &s) {
	const int along = s.Degree(0) == 1 ? 0 : 1;
	return s.CVCount(along) == 2 && s.Degree(1 - along) > 1 &&
	    s.IsClamped(1 - along) ? along : -1;
    };
    const int u = ruling(*first), v = ruling(*second);
    if (u < 0 || v < 0)
	return false;

    // Trimming can leave different extents of one straight generator.
    // A short near-coincidence alone cannot support the separating
    // plane. Check the entire rulings at roundoff before clipping.
    const double roundoff = std::min(tolerance, ON_ZERO_TOLERANCE);
    for (int i = 0; i < 2; ++i) {
	const BoundaryRuling left{*first, u, i};
	const ON_Line first_line(left.point(0), left.point(1));
	for (int j = 0; j < 2; ++j) {
	    const BoundaryRuling right{*second, v, j};
	    const ON_Line second_line(right.point(0), right.point(1));
	    ON_Interval left_span, right_span;
	    if (!coincident_line_intervals(first_line, second_line, roundoff, left_span, right_span) ||
		!left_span.IsIncreasing() || right_span.IsSingleton() ||
		first_line.DistanceTo(second_line.from) > roundoff ||
		first_line.DistanceTo(second_line.to) > roundoff ||
		second_line.DistanceTo(first_line.from) > roundoff ||
		second_line.DistanceTo(first_line.to) > roundoff)
		continue;
	    const ON_3dPoint p = first_line.PointAt(left_span[0]);
	    const ON_3dPoint q = first_line.PointAt(left_span[1]);
	    if (!separated_at_ruling(left, right, p, q - p, tolerance))
		return false;
	    // A transverse event needs an orientation even when the
	    // surface normals happen to be parallel at an endpoint.
	    double orientation = 0.5;
	    bool transverse = false;
	    for (double t : {0.5, 0.0, 1.0}) {
		const auto normal = left.normal(left_span.ParameterAt(t));
		if (!normal.IsParallelTo(right.normal(right_span.ParameterAt(t)))) {
		    orientation = t;
		    transverse = true;
		    break;
		}
	    }
	    ON_ClassArray<ON_SSX_EVENT> pending;
	    if (set_ssx_event_from_curves(pending.AppendNew(), new ON_LineCurve(p, q),
		    new ON_LineCurve(left.uv(left_span[0]), left.uv(left_span[1])),
		    new ON_LineCurve(right.uv(right_span[0]), right.uv(right_span[1])),
		    a, b, transverse, orientation))
		return false;
	    return append_section_events(events, pending);
	}
    }
    return false;
}


namespace elliptical_sections {
static bool circular_crossings(const ON_Surface *, const ON_Surface *,
    const ON_3dVector &, double, ON_2dPointArray &);


// Use the original Bezier controls where quadratic extrusion
// profiles meet. Knot insertion can change the side on which two
// nearly tangent curves leave a common ruling.
struct RimArc {
    const ON_NurbsSurface &surface;
    int direction;
    int start;

    int step;

    int index(int i) const { return start + step * i; }
    int count() const { return step < 0 ? start + 1 : surface.CVCount(direction) - start; }

    RimArc reverse() const { return {surface, direction, start, -step}; }

    bool control(int i, const ON_3dVector &axis, ON_4dPoint &p) const
    {
	const int j = index(i);
	ON_4dPoint q;
	if (!surface.GetCV(direction ? 0 : j, direction ? j : 0, p) ||
	    !surface.GetCV(direction ? 1 : j, direction ? j : 1, q) ||
	    !p.IsValid() || !q.IsValid() || !EQUAL(p.w, q.w) ||
	    !(p.w >= ON_EPSILON && p.w <= 1.0 / ON_EPSILON))
	    return false;
	// Agreement within a model tolerance cannot establish the sign
	// of a small crossing. Require the very same projected controls.
	const ON_3dVector delta(q.x - p.x, q.y - p.y, q.z - p.z);
	return ON_CrossProduct(axis, delta).IsZero();
    }

    bool bezier() const
    {
	// On a reversed arc the knot preceding a repeated knot may
	// be simple. Only exactly repeated knots expose the original
	// Bezier controls. Check both pairs, including the end.
	for (int i : {start, index(2)})
	    if (std::fpclassify(surface.Knot(direction, i) - surface.Knot(direction, i + 1)) != FP_ZERO)
		return false;
	return true;
    }

    ON_Interval span() const
    {
	return ON_Interval(surface.Knot(direction, start), surface.Knot(direction, index(2)));
    }
};


enum class RimRoots { Unknown, SharedOnly, Pair };


// Factor out the shared endpoint. One variation of sign in the
// Bernstein coefficients of the quotient proves there is exactly
// one more root on the open interval, and that it is simple.
static RimRoots
second_rim_root(const ON_3dVector *basis, const ON_3dVector *bound,
    double error, double &root)
{
    double coeff[5] = {}, magnitude[5] = {};
    for (int i = 0; i < 3; ++i) {
	for (int k = 0; k < 3; ++k) {
	    coeff[i + k] += basis[i].y * basis[k].y - 4.0 * basis[i].x * basis[k].z;
	    magnitude[i + k] += bound[i].y * bound[k].y + 4.0 * bound[i].x * bound[k].z;
	}
    }
    const double sign = coeff[1] > 0.0 ? 1.0 : -1.0;
    bool changed = false;
    for (int i = 1; i <= 4; ++i) {
	if (!std::isfinite(coeff[i]) || !(std::fabs(coeff[i]) > error * magnitude[i]))
	    return RimRoots::Unknown;
	if (sign * coeff[i] < 0.0)
	    changed = true;
	else if (changed)
	    return RimRoots::Unknown;
    }
    if (!changed)
	return RimRoots::SharedOnly;

    // A distance tolerance could return the shared endpoint twice.
    double lo = 0.0, hi = 1.0;
    for (;;) {
	const double t = 0.5 * (lo + hi), s = 1.0 - t;
	if (!(t > lo && t < hi))
	    break;
	const double value = s*s*(s*coeff[1] + t*coeff[2]) + t*t*(s*coeff[3] + t*coeff[4]);
	if (sign * value > 0.0)
	    lo = t;
	else
	    hi = t;
    }
    root = hi;
    return RimRoots::Pair;
}


// In the projective basis formed by the three controls of A, its
// points have coordinates proportional to ((1-t)^2,2t(1-t),t^2).
// Substitution of B in y^2 - 4xz therefore gives a quartic. Its
// constant term vanishes at a shared end. Recover the corresponding
// parameter t on A from y/(2x+y), then check both finite spans.
static RimRoots
rim_arc_crossings(const RimArc &a, const RimArc &b, const ON_3dVector &axis,
    double roundoff, ON_2dPoint &hit, int &orientation)
{
    ON_4dPoint p[3], q[3];
    if (b.count() != 3 || !a.control(0, axis, p[0]) || !b.control(0, axis, q[0]))
	return RimRoots::Unknown;
    const ON_3dPoint origin(p[0]);
    if (!ON_CrossProduct(axis, rim_offset(origin, p[0])).IsZero() ||
	!ON_CrossProduct(axis, rim_offset(origin, q[0])).IsZero())
	return RimRoots::Unknown;

    if (!a.bezier() || !b.bezier())
	return RimRoots::Unknown;
    for (int i : {1, 2})
	if (!a.control(i, axis, p[i]) || !b.control(i, axis, q[i]))
	    return RimRoots::Unknown;

    // B is a single span. Exclude the rest of A by separating its
    // projected control hull from all three controls of B.
    const int count = a.count();
    if (count > 3) {
	ON_3dVector chord = rim_offset(origin, p[2]);
	chord -= (axis * chord) * axis;
	if (!chord.Unitize())
	    return RimRoots::Unknown;
	double limit = 0.0;
	for (const auto &c : q)
	    limit = std::max(limit, rim_offset(origin, c) * chord / c.w);
	for (int i = 2; i < count; ++i) {
	    ON_4dPoint c;
	    if (!a.control(i, axis, c) || !(rim_offset(origin, c) * chord / c.w > limit + roundoff))
		return RimRoots::Unknown;
	}
    }

    // Carry absolute term sums alongside the determinants and the
    // polynomial. Reject signs lost to cancellation. Each term uses
    // fewer than 64 operations, including the homogeneous offsets.
    const double error = 64.0 * ON_EPSILON;
    const auto det = [&](const ON_3dVector &u, const ON_3dVector &v, double &bound) {
	bound = 0.0;
	for (int i = 0; i < 3; ++i) {
	    const int j = (i + 1) % 3, k = (i + 2) % 3;
	    bound += std::fabs(axis[i]) * (std::fabs(u[j] * v[k]) + std::fabs(u[k] * v[j]));
	}
	return axis * ON_CrossProduct(u, v);
    };
    const ON_3dVector u = rim_offset(origin, p[1]), v = rim_offset(origin, p[2]);
    double scale;
    const double d = det(u, v, scale);
    if (!(std::fabs(d) > error * scale))
	return RimRoots::Unknown;
    ON_3dVector basis[3], bound[3];
    basis[0].Set(d * q[0].w / p[0].w, 0.0, 0.0);
    bound[0].Set(scale * q[0].w / p[0].w, 0.0, 0.0);
    for (int i : {1, 2}) {
	const ON_3dVector r = rim_offset(origin, q[i]);
	ON_3dVector &c = basis[i], &m = bound[i];
	c.y = det(r, v, m.y);
	c.z = det(u, r, m.z);
	c.x = (d * q[i].w - c.y * p[1].w - c.z * p[2].w) / p[0].w;
	m.x = (scale * q[i].w + m.y * p[1].w + m.z * p[2].w) / p[0].w;
	if (i == 1) {
	    c *= 2.0;
	    m *= 2.0;
	}
    }
    // The determinant of the two profile tangents gives the sign
    // of normal B cross normal A along the ruling. Evaluating the
    // normals independently can lose this sign. The second simple
    // crossing has the opposite orientation.
    orientation = basis[1].z < 0.0 ? 1 : -1;
    if (a.step != b.step)
	orientation = -orientation;
    if (a.direction != b.direction)
	orientation = -orientation;

    double root;
    const RimRoots roots = second_rim_root(basis, bound, error, root);
    if (roots != RimRoots::Pair)
	return roots;
    const double s = 1.0 - root;
    const ON_3dVector c = s*s*basis[0] + s*root*basis[1] + root*root*basis[2];
    const double t = c.y / (2.0 * c.x + c.y);
    hit.Set(a.span().ParameterAt(t), b.span().ParameterAt(root));
    if (!a.span().Includes(hit.x, true) || !b.span().Includes(hit.y, true))
	return RimRoots::Unknown;

    return RimRoots::Pair;
}


// At an interior knot both profiles continue. A plane through the
// shared ruling must separate the two pairs of half profiles. Positive
// weights then exclude all crossings between opposite halves.
static bool
isolated_rim_pair(const RimArc &a, const RimArc &b, const ON_3dVector &axis,
    double roundoff, int orientation)
{
    ON_4dPoint p, q;
    if (!a.control(0, axis, p) || !a.control(1, axis, q))
	return false;
    const ON_3dPoint origin(p);
    ON_3dVector dir = rim_offset(origin, q);
    dir -= (dir * axis) * axis;
    if (!dir.Unitize())
	return false;
    const auto positive = [&](const RimArc &arc, const ON_3dVector &normal) {
	for (int i = 1; i < arc.count(); ++i) {
	    ON_4dPoint c;
	    if (!arc.control(i, axis, c) ||
		!(RimSeparator::project(rim_offset(origin, c), normal, false) > roundoff * c.w))
		return false;
	}
	return true;
    };
    if (!positive(a, dir) || !positive(b, dir) ||
	!positive(a.reverse(), -dir) || !positive(b.reverse(), -dir))
	return false;

    // No other root on the far side, and the order of the two
    // tangents must agree across the knot. A cusp can touch here.
    ON_2dPoint unused;
    int sign;
    return (rim_arc_crossings(a.reverse(), b.reverse(), axis, roundoff, unused, sign) ==
	RimRoots::SharedOnly && sign == orientation) ||
	(rim_arc_crossings(b.reverse(), a.reverse(), axis, roundoff, unused, sign) ==
	RimRoots::SharedOnly && sign == -orientation);
}


static int
rim_crossings(const ON_NurbsSurface &a, int u, const ON_NurbsSurface &b, int v,
    const ON_3dVector &axis, double roundoff, ON_2dPointArray &parameters)
{
    for (int swap : {0, 1}) {
	const ON_NurbsSurface &x = swap ? b : a, &y = swap ? a : b;
	const int dx = swap ? v : u, dy = swap ? u : v;
	// One half of Y must be a single Bezier span. Its shared
	// knot is either the other end of Y or one span from an end.
	const int nx = x.CVCount(dx), ny = y.CVCount(dy);
	if (ny != 3 && (ny < 5 || nx < 5))
	    continue;
	for (int step : {-1, 1}) {
	    const RimArc second{y, dy, step < 0 ? 2 : ny - 3, step};
	    for (int sense : {-1, 1}) {
		const int end = sense < 0 ? nx - 1 : 0;
		const int begin = ny == 3 ? end : 2;
		const int last = ny == 3 ? end : nx - 3;
		for (int i = begin; i <= last; ++i) {
		    const RimArc first{x, dx, i, sense};
		    ON_2dPoint hit;
		    int orientation;
		    const auto roots = rim_arc_crossings(first, second, axis, roundoff, hit, orientation);
		    if (roots == RimRoots::Unknown ||
			(ny != 3 && !isolated_rim_pair(first, second, axis, roundoff, orientation)))
			continue;
		    // A constant sign after factoring out the common root
		    // proves that the shared ruling is the only crossing.
		    ON_2dPoint start(first.span()[0], second.span()[0]);
		    if (swap) {
			std::swap(start.x, start.y);
			orientation = -orientation;
		    }
		    parameters.Append(start);
		    if (roots == RimRoots::Pair) {
			if (swap)
			    std::swap(hit.x, hit.y);
			parameters.Append(hit);
		    }
		    return orientation;
		}
	    }
	}
    }
    return 0;
}
}


// For an extrusion along a coordinate axis we can drop that coordinate
// without rotating, translating or subdividing the original controls.
// The signs in the implicit conic test then refer to the input itself.
static bool
projected_conic_sections(const ON_NurbsSurface &a, int u, const ON_NurbsSurface &b, int v,
    const ON_3dVector &axis, double roundoff, ON_2dPointArray &parameters)
{
    // Double knots expose the native Bezier controls. Bound conic
    // queries by the input control count so a pair of long profiles
    // cannot incur quadratic work here.
    const int first_count = a.CVCount(u), second_count = b.CVCount(v);
    if (first_count < 3 || second_count < 3 || first_count % 2 == 0 || second_count % 2 == 0)
	return false;
    const size_t query_limit = static_cast<size_t>(first_count) + second_count;
    if (static_cast<size_t>(first_count / 2) > query_limit / (second_count / 2))
	return false;
    const int drop = axis.MaximumCoordinateIndex();
    const ON_3dVector &direction = ON_3dVector::UnitVector(drop);
    const auto profile = [&](const elliptical_sections::RimArc &arc, double controls[3][3]) {
	if (!arc.bezier())
	    return false;
	for (int k = 0; k < 3; ++k) {
	    ON_4dPoint cv;
	    if (!arc.control(k, direction, cv))
		return false;
	    controls[k][0] = cv[(drop + 1) % 3];
	    controls[k][1] = cv[(drop + 2) % 3];
	    controls[k][2] = cv.w;
	}
	return true;
    };
    const ON_Interval interior(0.0, 1.0);
    for (int i = 0; i + 2 < a.CVCount(u); i += 2) {
	const elliptical_sections::RimArc left{a, u, i, 1};
	double first[3][3];
	if (!profile(left, first))
	    return false;
	for (int j = 0; j + 2 < b.CVCount(v); j += 2) {
	    const elliptical_sections::RimArc right{b, v, j, 1};
	    double second[3][3];
	    bg_conic_contacts hits{};
	    if (!profile(right, second) ||
		!bg_bezier2d_conic_intersect(&hits, first, second, 2, roundoff))
		return false;
	    // A knot or endpoint can be shared by adjacent spans.
	    // Leave such contacts to the common ruling test.
	    for (size_t k = 0; k < hits.count; ++k) {
		const auto &hit = hits.parameters[k];
		if (!interior.Includes(hit[0], true) || !interior.Includes(hit[1], true))
		    return false;
		parameters.Append(ON_2dPoint(left.span().ParameterAt(hit[0]),
		    right.span().ParameterAt(hit[1])));
	    }
	}
    }
    return true;
}


enum class ExtrusionQuery { NativeProfiles, General };


// Parallel extrusions intersect along their common ruling direction.
// One transverse section gives all the profile crossings, including
// on shortened or reversed rails. At a transverse crossing only the
// shared portion of the two finite generators belongs to the result.
static bool
parallel_extrusion_sections(const ON_Surface *a, const ON_Surface *b,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance, ExtrusionQuery query)
{
    const int u = a->Degree(0) == 2 ? 0 : 1;
    const int v = b->Degree(0) == 2 ? 0 : 1;
    const ON_NurbsSurface *first_surface = ON_NurbsSurface::Cast(a);
    const ON_NurbsSurface *second_surface = ON_NurbsSurface::Cast(b);
    if (!first_surface || !second_surface || a->Degree(u) != 2 || b->Degree(v) != 2 ||
	a->Degree(1 - u) != 1 || b->Degree(1 - v) != 1)
	return false;
    const double scale = std::max(ruled_coordinate_scale(*a), ruled_coordinate_scale(*b));
    const double roundoff = ruled_identity_tolerance(scale, tolerance);
    ON_3dVector first, second;
    if (!ssi_extrusion_vector(*a, roundoff, first) ||
	!ssi_extrusion_vector(*b, roundoff, second))
	return false;
    ON_3dVector axis = first.Length() < second.Length() ? first : second;
    if (!axis.Unitize() || ON_CrossProduct(axis, first).Length() > roundoff ||
	ON_CrossProduct(axis, second).Length() > roundoff)
	return false;

    const ON_Interval height_a = a->Domain(1 - u), height_b = b->Domain(1 - v);
    ON_2dPointArray parameters;
    const bool native = query == ExtrusionQuery::NativeProfiles;
    const bool circular = !native &&
	elliptical_sections::circular_crossings(a, b, axis, roundoff, parameters);
    int orientation = (native || circular) ? 0 : elliptical_sections::rim_crossings(
	*first_surface, u, *second_surface, v, axis, roundoff, parameters);
    if (first * second < 0.0)
	orientation = -orientation;
    const bool analytic = circular || orientation;
    if (native) {
	if (!projected_conic_sections(*first_surface, u, *second_surface, v, axis, roundoff, parameters))
	    return false;
	if (!parameters.Count())
	    return true;
    } else if (!analytic) {
	std::unique_ptr<ON_Curve> rail_a(a->IsoCurve(u, height_a.Min()));
	std::unique_ptr<ON_Curve> rail_b(b->IsoCurve(v, height_b.Min()));
	if (!rail_a || !rail_b)
	    return false;
	// A large constant normal coordinate can make rational controls
	// lose their common plane through roundoff. Intersect both profiles
	// in a local transverse chart with an identically zero third row.
	const ON_Plane section(rail_a->PointAtStart(), axis);
	if (!section.IsValid())
	    return false;
	ON_Xform project;
	project.Rotation(section, ON_Plane::World_xy);
	for (int column = 0; column < 4; ++column)
	    project[2][column] = 0.0;
	if (!rail_a->Transform(project) || !rail_b->Transform(project))
	    return false;
	ON_SimpleArray<ON_X_EVENT> crossings;
	const int count = ON_Intersect(rail_a.get(), rail_b.get(), crossings, tolerance);
	if (count <= 0 || count != crossings.Count())
	    return false;
	for (int i = 0; i < count; ++i) {
	    const ON_X_EVENT &hit = crossings[i];
	    if (hit.m_type != ON_X_EVENT::ccx_point)
		return false;
	    parameters.Append(ON_2dPoint(hit.m_a[0], hit.m_b[0]));
	}
    }

    ON_ClassArray<ON_SSX_EVENT> pending;
    for (int i = 0; i < parameters.Count(); ++i) {
	const ON_2dPoint &hit = parameters[i];
	if (!a->Domain(u).Includes(hit.x) || !b->Domain(v).Includes(hit.y))
	    return false;
	ON_2dPoint uv_a[2], uv_b[2];
	uv_a[0][u] = uv_a[1][u] = hit.x;
	uv_b[0][v] = uv_b[1][v] = hit.y;
	uv_a[0][1 - u] = height_a.Min();
	uv_b[0][1 - v] = height_b.Min();
	if (!analytic) {
	    // A certified interior root is simple. Only require enough
	    // angular separation to orient its generator numerically.
	    ON_3dVector na, nb;
	    if (!a->EvNormal(uv_a[0].x, uv_a[0].y, na) ||
		!b->EvNormal(uv_b[0].x, uv_b[0].y, nb) ||
		(native ? ON_CrossProduct(na, nb).Length() <= ON_SQRT_EPSILON : na.IsParallelTo(nb)))
		return false;
	}

	const ON_3dPoint p = a->PointAt(uv_a[0].x, uv_a[0].y);
	const ON_3dPoint q = b->PointAt(uv_b[0].x, uv_b[0].y);
	const double offset = axis * (q - p);
	const ON_Interval range_a(0.0, first * axis);
	const ON_Interval range_b(offset, offset + second * axis);
	const ON_Interval range(std::max(range_a.Min(), range_b.Min()),
	    std::min(range_a.Max(), range_b.Max()));
	if (range.Length() < -tolerance)
	    continue;
	if (range.Length() <= tolerance)
	    return false;

	// A line on each chart lifts linearly. Endpoint agreement
	// therefore bounds the residual over the complete section.
	ON_3dPoint points[2];
	for (int end = 0; end < 2; ++end) {
	    uv_a[end][1 - u] = height_a.ParameterAt(range_a.NormalizedParameterAt(range[end]));
	    uv_b[end][1 - v] = height_b.ParameterAt(range_b.NormalizedParameterAt(range[end]));
	    const ON_3dPoint pa = a->PointAt(uv_a[end].x, uv_a[end].y);
	    const ON_3dPoint pb = b->PointAt(uv_b[end].x, uv_b[end].y);
	    if (!pa.IsValid() || !pb.IsValid() || pa.DistanceTo(pb) > roundoff)
		return false;
	    points[end] = 0.5 * (pa + pb);
	}
	if (set_ssx_event_from_curves(pending.AppendNew(),
		new ON_LineCurve(points[0], points[1]), new ON_LineCurve(uv_a[0], uv_a[1]),
		new ON_LineCurve(uv_b[0], uv_b[1]), a, b, true, 0.0,
		i ? -orientation : orientation))
	    return false;
    }
    return append_section_events(events, pending);
}


static bool
planar_iso_sections(const ON_Surface *flat, const ON_NurbsSurface &surface,
    const ON_Plane &plane, const AffinePlanarSurface &mapping, bool plane_first,
    ON_ClassArray<ON_SSX_EVENT> &events, double roundoff, double tolerance,
    PlaneExtent extent);


// Require one planar neighbor to share the entire isocurve.
// Proximity to a rim alone does not establish cap contact.
static bool
has_matching_cap(const ON_BrepFace &face, int around, int end, const ON_3dPoint &center,
    const ON_3dVector &axis, double tolerance)
{
    const ON_BrepLoop *loop = face.OuterLoop();
    if (!loop)
	return false;
    const ON_Interval domain = face.Domain(around);
    const double v = face.Domain(1 - around)[end];
    const auto iso = around ? (end ? ON_Surface::E_iso : ON_Surface::W_iso) :
	(end ? ON_Surface::N_iso : ON_Surface::S_iso);
    const auto point = [&](double u) {
	return around ? face.PointAt(v, u) : face.PointAt(u, v);
    };
    for (int i = 0; i < loop->TrimCount(); ++i) {
	const ON_BrepTrim *trim = loop->Trim(i);
	if (!trim || trim->m_iso != iso)
	    continue;
	// Shrinking a surface can move a parameter by one rounding
	// step. Check the extent on the model, including closed rims.
	const ON_BrepEdge *edge = trim->Edge();
	ON_Interval span(trim->PointAtStart()[around], trim->PointAtEnd()[around]);
	span.MakeIncreasing();
	if (!edge || edge->TrimCount() != 2 || !span.Includes(domain.Mid()) ||
	    !(point(span.Min()).DistanceTo(point(domain.Min())) <= tolerance) ||
	    !(point(span.Max()).DistanceTo(point(domain.Max())) <= tolerance))
	    continue;
	const ON_BrepTrim *mate = edge->Trim(edge->Trim(0) == trim ? 1 : 0);
	const ON_BrepFace *cap = mate ? mate->Face() : nullptr;
	ON_Plane plane;
	if (cap && cap != &face && cap->IsPlanar(&plane, tolerance) &&
	    std::fabs(plane.DistanceTo(center)) <= tolerance &&
	    ON_CrossProduct(plane.Normal(), axis).Length() <= tolerance)
	    return true;
    }
    return false;
}


// Planes can meet at the center yet part across a large rim.
// Scale the normal by the reach of the wall so the cross product
// bounds that separation in model units, as for a ruling vector.
static bool
has_coplanar_cap(const ON_BrepFace &face, int around, int end,
    const ON_Plane &plane, double tolerance)
{
    const ON_BoundingBox box = face.BoundingBox();
    if (!box.IsValid())
	return false;
    const double radius = box.MaximumDistanceTo(plane.origin);
    return radius > tolerance && has_matching_cap(face, around, end, plane.origin,
	radius * plane.Normal(), tolerance);
}


// Positive weights bound each rail by its controls even when the
// weights vary along a ruling.
static bool
ruled_rail_range(const ON_NurbsSurface &strip, int ruling, int end,
    const ON_Plane &plane, ON_Interval &range)
{
    for (int i = 0; i < strip.CVCount(1 - ruling); ++i) {
	const int u = ruling ? i : end;
	const int v = ruling ? end : i;
	ON_3dPoint p;
	if (!(strip.Weight(u, v) > 0.0) || !strip.GetCV(u, v, p) ||
	    !p.IsValid() || !range.Union(plane.DistanceTo(p)))
	    return false;
    }
    return range.IsValid();
}


static bool
append_planar_isocurve(ON_ClassArray<ON_SSX_EVENT> &pending,
    const ON_Surface *flat, const ON_NurbsSurface &surface, bool plane_first,
    int along, double t, std::unique_ptr<ON_Curve> model,
    std::unique_ptr<ON_Curve> planar, double tolerance)
{
    const int around = 1 - along;
    ON_2dPoint a, b;
    a[around] = b[around] = t;
    a[along] = surface.Domain(along).Min();
    b[along] = surface.Domain(along).Max();
    std::unique_ptr<ON_LineCurve> uv(new ON_LineCurve(a, b));
    if (!uv->SetDomain(model->Domain().Min(), model->Domain().Max()) ||
	!planar_ruled_event_is_coherent(*model, *planar, *uv,
	    *flat, surface, tolerance))
	return false;
    constexpr double interior = 0.5;
    return !set_ssx_event_from_curves(pending.AppendNew(), model.release(),
	    plane_first ? planar.release() : uv.release(),
	    plane_first ? uv.release() : planar.release(),
	    plane_first ? flat : &surface, plane_first ? &surface : flat, true, interior);
}


// A small tilt of the wall can leave only part of its end on
// the supporting plane even though both caps occupy the same plane.
// Bound both control hulls before using the complete end as a cut.
static bool
shared_cap_section(const ON_BrepFace &wall, const ON_NurbsSurface &strip,
    const ON_Surface *flat, const ON_Plane &plane, const AffinePlanarSurface &mapping,
    bool plane_first, int around, ON_ClassArray<ON_SSX_EVENT> &events,
    double roundoff, double tolerance)
{
    const int along = 1 - around;
    ON_Interval rail[2];
    if (!strip.IsClamped(along) || !ruled_rail_range(strip, along, 0, plane, rail[0]) ||
	!ruled_rail_range(strip, along, 1, plane, rail[1]))
	return false;
    for (int end : {0, 1}) {
	const double gap = std::max(std::fabs(rail[end].Min()), std::fabs(rail[end].Max()));
	const ON_Interval &other = rail[1 - end];
	if (gap <= roundoff || gap > tolerance ||
	    (other.Min() <= tolerance && other.Max() >= -tolerance) ||
	    !has_coplanar_cap(wall, around, end, plane, roundoff))
	    continue;
	const double v = strip.Domain(along)[end];
	std::unique_ptr<ON_Curve> model(strip.IsoCurve(around, v));
	if (!model)
	    return false;
	std::unique_ptr<ON_Curve> planar(affine_planar_parameter_curve(*model,
	    plane, mapping, tolerance, true));
	ON_ClassArray<ON_SSX_EVENT> pending;
	if (!planar || !append_planar_isocurve(pending, flat, strip, plane_first, around, v,
		std::move(model), std::move(planar), tolerance))
	    return false;
	return append_section_events(events, pending);
    }
    return false;
}


// Work on the supporting plane here.  The Boolean caller clips all
// three curves to both trimmed faces, including holes and plane extent.
static bool
supporting_plane_sections(const ON_Surface *first,
    const ON_Surface *second, ON_ClassArray<ON_SSX_EVENT> &events,
    double isect_tol, const ON_BrepFace *face_a = nullptr,
    const ON_BrepFace *face_b = nullptr)
{
    const bool plane_first = first->Degree(0) == 1 && first->Degree(1) == 1;
    const ON_Surface *flat = plane_first ? first : second;
    const ON_NurbsSurface *strip = ON_NurbsSurface::Cast(plane_first ? second : first);
    if (!strip)
	return false;
    if (strip->Degree(0) > 1 && strip->Degree(1) > 1 &&
	flat->Degree(0) == 1 && flat->Degree(1) == 1)
	return append_planar_ruled_ssi_event_ordered(flat, strip, plane_first,
	    events, isect_tol, 0.0, NULL, NULL, NULL, NULL, PlaneExtent::SupportingPlane);

    // A ruling crosses the plane when its endpoints are on opposite
    // sides. The sign on either rail changes only at a plane crossing.
    const int profile = strip->Degree(0) == 2 ? 0 : 1;
    const int ruling = 1 - profile;
    if (strip->Degree(profile) != 2 || strip->Degree(ruling) != 1 ||
	strip->CVCount(ruling) != 2)
	return false;

    // A previous Boolean may have removed the seam. Try isocurves
    // and complete rulings first. An oblique plane can still cut
    // the remaining strip along a rational section of the rails.
    const bool closed = strip->IsClosed(profile);
    if (!closed && append_planar_ruled_ssi_event_ordered(flat, strip, plane_first,
	    events, isect_tol, 0.0, NULL, NULL, NULL, NULL,
	    PlaneExtent::SupportingPlane))
	return true;

    ON_Plane plane;
    AffinePlanarSurface mapping;
    // A narrow strip may be flat to working precision while its UV
    // mapping is still rational. The rail construction handles that
    // case too. A coincident strip cannot certify a crossing.
    if (!affine_planar_surface_mapping(flat, mapping) || !flat->IsPlanar(&plane))
	return false;

    // A rail can miss the plane by less than the isocurve tolerance.
    // Bound both control hulls, even when the nominally flat surface is
    // slightly warped. Allow 32 rounding units for dehomogenization,
    // translation and projection on each hull. Leave one further unit
    // of projection error between their worst-case positions.
    const double strip_scale = ruled_coordinate_scale(*strip);
    const double projection_error = 32.0 * ON_EPSILON *
	std::max(ruled_coordinate_scale(*flat), strip_scale);
    const double clearance = 4.0 * projection_error;
    for (const auto &normal : {plane.zaxis, -plane.zaxis}) {
	if (boolean_surface_in_halfspace(strip, plane.origin, normal, -clearance) &&
	    boolean_surface_in_halfspace(flat, plane.origin, -normal, projection_error))
	    return true;
    }

    const double tolerance = ruled_identity_tolerance(strip_scale, isect_tol);
    const ON_BrepFace *wall = plane_first ? face_b : face_a;
    if (wall && closed && shared_cap_section(*wall, *strip, flat, plane, mapping,
	    plane_first, profile, events, tolerance, isect_tol))
	return true;
    if (planar_iso_sections(flat, *strip, plane, mapping, plane_first, events,
	    tolerance, isect_tol, PlaneExtent::SupportingPlane))
	return true;
    std::vector<double> cuts, extrema;
    for (int rail = 0; rail < 2; ++rail) {
	if (!quadratic_rail_breaks(*strip, profile, rail, plane,
		tolerance, cuts, extrema, true))
	    return false;
    }
    // Only the Boolean caller will clip a complete section to
    // both face trims. It may need the affine extension of the plane.
    if (closed && cuts.empty() && extrema.empty())
	return append_planar_ruled_ssi_event_ordered(flat, strip, plane_first,
	    events, isect_tol, 0.0, nullptr, nullptr, nullptr, nullptr,
	    PlaneExtent::SupportingPlane);
    std::sort(cuts.begin(), cuts.end());
    const ON_Interval range = strip->Domain(profile);
    if (cuts.empty() || cuts.front() > range.Min())
	cuts.insert(cuts.begin(), range.Min());
    if (cuts.back() < range.Max())
	cuts.push_back(range.Max());

    // Stage all branches before committing any.  An unresolved branch
    // must leave the caller free to intersect the original surface pair.
    ON_ClassArray<ON_SSX_EVENT> sections;
    const ON_BoundingBox patch = flat->BoundingBox();
    bool outside = false;
    const ON_Interval ruling_domain = strip->Domain(ruling);
    for (size_t i = 1; i < cuts.size(); ++i) {
	const ON_Interval interval(cuts[i - 1], cuts[i]);
	if (!interval.IsIncreasing())
	    return false;
	double distance[2];
	for (int rail = 0; rail < 2; ++rail) {
	    const double t = ruling_domain[rail];
	    const ON_3dPoint sample = strip->PointAt(profile ? t : interval.Mid(),
		profile ? interval.Mid() : t);
	    distance[rail] = plane.DistanceTo(sample);
	    if (!sample.IsValid() || std::fabs(distance[rail]) <= tolerance)
		return false;
	}
	if ((distance[0] > 0.0) == (distance[1] > 0.0))
	    continue;

	// Even a complete ruling inside the overlap tolerance can cross
	// the plane. Certify the signs on this interval's Bezier hulls
	// in planar_ruled_section. A coincident ruling would make both
	// rail values vanish and cannot pass that test.
	ON_NurbsSurface piece(*strip);
	if (!piece.Trim(profile, interval))
	    return false;
	for (double t : extrema) {
	    if (interval.Includes(t, true) && !piece.InsertKnot(profile, t, 2))
		return false;
	}
	std::unique_ptr<ON_NurbsCurve> model(ON_NurbsCurve::New());
	std::unique_ptr<ON_NurbsCurve> uv(ON_NurbsCurve::New());
	if (!planar_ruled_section(piece, ruling, plane, tolerance, *model, *uv))
	    return false;
	// Extrapolating a small bilinear patch can amplify coordinate
	// roundoff far outside its domain and reject an accurate section.
	if (planar_section_misses_patch(*model, patch, isect_tol + clearance)) {
	    outside = true;
	    continue;
	}
	std::unique_ptr<ON_Curve> planar(affine_planar_parameter_curve(*model,
	    plane, mapping, tolerance, false));
	if (!planar || !planar_ruled_event_is_coherent(*model, *planar, *uv,
		*flat, *strip, isect_tol))
	    return false;
	if (set_ssx_event_from_curves(sections.AppendNew(), model.release(),
		plane_first ? planar.release() : uv.release(),
		plane_first ? uv.release() : planar.release(), first, second))
	    return false;
    }
    return append_section_events(events, sections) || outside;
}


// After trimming, two reflected strips can meet very close to a
// tangency. Once the reflection plane is known to contain every
// crossing, its section supplies both parameter curves.
static bool
reflected_strip_section(const ON_Surface *first, const ON_Surface *second,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance)
{
    const auto *a = ON_NurbsSurface::Cast(first);
    const auto *b = ON_NurbsSurface::Cast(second);
    if (!a || !b)
	return false;

    ON_Plane plane;
    if (!reflected_strip_plane(*a, *b, std::min(tolerance, ON_ZERO_TOLERANCE), plane))
	return false;

    ON_PlaneSurface support(plane);
    const double radius = a->BoundingBox().MaximumDistanceTo(plane.origin);
    const ON_Interval extent(-radius, radius);
    ON_ClassArray<ON_SSX_EVENT> cuts;
    if (!support.SetExtents(0, extent, true) || !support.SetExtents(1, extent, true) ||
	!supporting_plane_sections(a, &support, cuts, tolerance) || !cuts.Count())
	return false;

    // Clipping can leave the two strips on different knot intervals.
    ON_Xform u, v;
    if (!u.IntervalChange(0, a->Domain(0), b->Domain(0)) ||
	!v.IntervalChange(1, a->Domain(1), b->Domain(1)))
	return false;

    const ON_Xform remap = u * v;
    constexpr double interior = 0.5;
    ON_ClassArray<ON_SSX_EVENT> pending;
    for (int i = 0; i < cuts.Count(); ++i) {
	ON_SSX_EVENT &cut = cuts[i];
	if (cut.m_type != ON_SSX_EVENT::ssx_transverse || !cut.m_curve3d || !cut.m_curveA)
	    return false;
	std::unique_ptr<ON_Curve> other(cut.m_curveA->DuplicateCurve());
	if (!other || !other->Transform(remap))
	    return false;

	ON_Curve *model = cut.m_curve3d, *uv = cut.m_curveA;
	cut.m_curve3d = cut.m_curveA = nullptr;
	if (set_ssx_event_from_curves(pending.AppendNew(), model, uv,
		other.release(), a, b, true, interior))
	    return false;
    }
    return append_section_events(events, pending);
}


// A point contact at a collapsed side does not partition either face.
// With a clamped basis, controls at least one degree in from the pole
// have positive total influence everywhere except the pole itself.
static bool
isolated_pole_contact(const ON_NurbsSurface &surface, const ON_Plane &plane,
    int around, bool high, double roundoff)
{
    const int along = 1 - around;
    const int last = surface.CVCount(along) - 1;
    int side = 0;
    for (int i = 0; i < surface.CVCount(around); ++i) {
	for (int k = 0; k <= last; ++k) {
	    const int j = high ? last - k : k;
	    ON_4dPoint p;
	    if (!surface_control_vertex(surface, around ? j : i, around ? i : j, p))
		return false;
	    const double d = homogeneous_plane_value(plane, p) / p.w;
	    if (!std::isfinite(d))
		return false;
	    if (std::fabs(d) <= roundoff) {
		if (k >= surface.Degree(along))
		    return false;
	    } else {
		const int sign = d > 0.0 ? 1 : -1;
		if (k == 0 || (side && side != sign))
		    return false;
		side = sign;
	    }
	}
    }
    return side != 0;
}


// A plane can contain whole knot lines or pass through both poles
// between knots. Boolean callers clip the sections to the face later.
static bool
planar_iso_sections(const ON_Surface *flat, const ON_NurbsSurface &surface,
    const ON_Plane &plane, const AffinePlanarSurface &mapping, bool plane_first,
    ON_ClassArray<ON_SSX_EVENT> &events, double roundoff, double tolerance,
    PlaneExtent extent)
{
    const bool polar = surface.Degree(0) > 1 && surface.Degree(1) > 1;
    // South and north collapse when u runs around the poles.
    // On a transposed surface east and west collapse instead.
    const bool profile_u = polar ? surface.IsSingular(0) : surface.Degree(0) == 2;
    const int around = profile_u ? 0 : 1;
    const int along = 1 - around;
    const bool closed = surface.IsClosed(around);
    if (!surface.IsClamped(around) || !surface.IsClamped(along))
	return false;
    if (polar) {
	if (!surface.IsSingular(around) || !surface.IsSingular(around + 2) ||
	    surface.CVCount(along) < 3)
	    return false;
	if (extent == PlaneExtent::SupportingPlane &&
	    (isolated_pole_contact(surface, plane, around, false, roundoff) ||
		isolated_pole_contact(surface, plane, around, true, roundoff)))
	    return true;
    } else if (extent != PlaneExtent::SupportingPlane || !surface.IsRational() ||
	surface.Degree(around) != 2 || surface.Degree(along) != 1 ||
	surface.CVCount(along) != 2)
	return false;

    if (!polar) {
	// IsPlanar accepts a warped patch within its default tolerance.
	// A strip on one side of that fitted plane could still cross the
	// patch. Certify its control net before relying on plane signs.
	ON_NurbsSurface patch;
	if (flat->GetNurbForm(patch) != 1)
	    return false;
	for (int i = 0; i < patch.CVCount(0); ++i) {
	    for (int j = 0; j < patch.CVCount(1); ++j) {
		ON_4dPoint p;
		if (!surface_control_vertex(patch, i, j, p) ||
		    !(std::fabs(homogeneous_plane_value(plane, p)) <=
			homogeneous_plane_roundoff(plane, p)))
		    return false;
	    }
	}
    }

    const int last = surface.CVCount(around) - 1;
    const int top = surface.CVCount(along) - 1;
    std::vector<int> sides;
    sides.reserve(last + 1);
    for (int i = 0; i <= last; ++i) {
	int side = 0;
	for (int j = 0; j <= top; ++j) {
	    ON_4dPoint p;
	    if (!surface_control_vertex(surface, around ? j : i, around ? i : j, p))
		return false;
	    const double offset = homogeneous_plane_value(plane, p) / p.w;
	    if (!std::isfinite(offset))
		return false;
	    const double uncertainty = polar ? roundoff :
		std::min(roundoff, homogeneous_plane_roundoff(plane, p) / p.w);
	    const int sign = std::fabs(offset) <= uncertainty ? 0 : (offset > 0.0 ? 1 : -1);
	    if (polar && (j == 0 || j == top)) {
		if (sign)
		    return false;
	    } else if (j == (polar ? 1 : 0)) {
		side = sign;
	    } else if (sign != side) {
		return false;
	    }
	}
	sides.push_back(side);
    }
    if (closed && sides.front() != sides.back())
	return false;

    // A one-sided strip can only touch or miss the supporting plane.
    // The positive-weight basis gives this bound even on open strips.
    // Exclude a coincident patch by checking that every open knot span
    // has at least one strictly off-plane control row.
    if (!polar) {
	const auto limits = std::minmax_element(sides.begin(), sides.end());
	if (*limits.first * *limits.second >= 0) {
	    const int degree = surface.Degree(around);
	    for (int i = degree; i <= last; ++i) {
		if (surface.Knot(around, i - 1) < surface.Knot(around, i) &&
		    std::all_of(sides.begin() + i - degree, sides.begin() + i + 1,
			[](int side) { return !side; }))
		    return false;
	    }
	    return true;
	}
    }

    std::vector<double> parameters;
    size_t changes = 0;
    const int rows = closed ? last : last + 1;
    for (int i = 0; i < rows; ++i) {
	if (sides[i]) {
	    if (i < last && sides[i] * sides[i + 1] < 0)
		++changes;
	    continue;
	}
	// Interior cuts must cross the plane, including at a periodic
	// seam. An open end has only one neighbouring row.
	if (!closed && (i == 0 || i == last)) {
	    if (!sides[i ? last - 1 : 1])
		return false;
	} else if (sides[i ? i - 1 : last - 1] * sides[i + 1] != -1) {
	    return false;
	}
	const double t = surface.Knot(around, i);
	if (!EQUAL(t, surface.Knot(around, i + surface.Degree(around) - 1)))
	    return false;
	parameters.push_back(t);
    }

    if (changes) {
	// Every transverse profile has the same control point signs.
	// Variation diminishing bounds its crossings by the sign changes.
	// Solve on one noncollapsed rail and verify that many complete
	// meridians or rulings in the plane, even on nearly flat strips.
	if (surface.Degree(around) != 2 || !parameters.empty())
	    return false;
	// The ruled solver leaves apparently planar strips here.
	// For an extrusion parallel to the plane, a root on one
	// rail gives a ruling at the same parameter on the other.
	if (!polar) {
	    ON_3dVector translation;
	    if (closed || !surface.IsPlanar() ||
		!ssi_extrusion_vector(surface, roundoff, translation) ||
		std::fabs(translation * plane.Normal()) > roundoff)
		return false;
	}
	std::vector<double> extrema;
	if (!quadratic_rail_breaks(surface, around, polar ? 1 : 0, plane, roundoff,
		parameters, extrema) ||
	    parameters.size() != changes)
	    return false;
    }

    ON_ClassArray<ON_SSX_EVENT> pending;
    for (double t : parameters) {
	std::unique_ptr<ON_Curve> model(surface.IsoCurve(along, t));
	if (!model || !model->IsValid() || model->IsClosed())
	    return false;
	if (changes) {
	    const ON_NurbsCurve *meridian = ON_NurbsCurve::Cast(model.get());
	    if (!meridian)
		return false;
	    for (int cv = 0; cv < meridian->CVCount(); ++cv) {
		ON_3dPoint p;
		if (!meridian->GetCV(cv, p) || !p.IsValid() ||
		    std::fabs(plane.DistanceTo(p)) > roundoff)
		    return false;
	    }
	}
	std::unique_ptr<ON_Curve> planar(affine_planar_parameter_curve(*model,
	    plane, mapping, roundoff, false));
	if (!planar)
	    return false;
	if (extent == PlaneExtent::Patch) {
	    const ON_BoundingBox bounds = planar->BoundingBox();
	    const auto inside = [&](int dir, const ON_Interval &domain,
		    const ON_3dVector &axis) {
		const double margin = roundoff * domain.Length() / axis.Length();
		return bounds.Min()[dir] >= domain.Min() - margin &&
		    bounds.Max()[dir] <= domain.Max() + margin;
	    };
	    if (!bounds.IsValid() ||
		!inside(0, mapping.m_u_domain, mapping.m_u_direction) ||
		!inside(1, mapping.m_v_domain, mapping.m_v_direction))
		return false;
	}
	if (!append_planar_isocurve(pending, flat, surface, plane_first, along, t,
		std::move(model), std::move(planar), tolerance))
	    return false;
    }
    return append_section_events(events, pending);
}


static bool
append_planar_ruled_ssi_event_ordered(
	const ON_Surface *plane_surface, const ON_Surface *ruled_surface,
	bool plane_is_surfaceA, ON_ClassArray<ON_SSX_EVENT> &events,
	double isect_tol, double ruled_parameter_tolerance,
	const ON_Interval *ruled_udomain, const ON_Interval *ruled_vdomain,
	const ON_Interval *plane_udomain, const ON_Interval *plane_vdomain,
	PlaneExtent extent)
{
    ON_Plane plane;
    AffinePlanarSurface plane_mapping;
    const ON_NurbsSurface *ruled = ON_NurbsSurface::Cast(ruled_surface);
    const bool ruled_is_planar = ruled_surface->IsPlanar();
    if (!ruled || ruled_is_planar || !plane_surface->IsPlanar(&plane))
	return false;

    const double coordinate_scale = ruled_coordinate_scale(*ruled);
    const double identity_tolerance = ruled_identity_tolerance(coordinate_scale,
	isect_tol);
    // Reserve the error of the model isocurve before bounding
    // the additional displacement of its parameter curve.
    const double allowance = isect_tol - identity_tolerance;
    double error;
    if (!affine_planar_surface_mapping(plane_surface, plane_mapping,
	    std::max(ON_ZERO_TOLERANCE, allowance), &error))
	return false;
    const bool affine = error <= ON_ZERO_TOLERANCE;

    if (affine && !ruled_udomain && !ruled_vdomain && !plane_udomain && !plane_vdomain &&
	ruled->Degree(0) > 1 && ruled->Degree(1) > 1 &&
	planar_iso_sections(plane_surface, *ruled, plane, plane_mapping,
	    plane_is_surfaceA, events, identity_tolerance, isect_tol, extent))
	return true;

    const ON_Interval ruled_domains[2] = {
	ruled_udomain ? *ruled_udomain : ruled_surface->Domain(0),
	ruled_vdomain ? *ruled_vdomain : ruled_surface->Domain(1)
    };

    for (int ruling_direction = 0; ruling_direction < 2;
	 ++ruling_direction)
    {
	const int curve_direction = 1 - ruling_direction;
	const ON_Interval full_curve_domain = ruled_surface->Domain(
	    curve_direction);
	if (std::fabs(ruled_domains[curve_direction].Min() -
		full_curve_domain.Min()) > ruled_parameter_tolerance ||
	    std::fabs(ruled_domains[curve_direction].Max() -
		full_curve_domain.Max()) > ruled_parameter_tolerance)
	{
	    continue;
	}

	double ruling_parameter = 0.0;
	std::unique_ptr<ON_Curve> model_curve;
	const PlaneRuledSection section = plane_ruled_isocurve(plane, *ruled,
	    ruling_direction, identity_tolerance, ruling_parameter, model_curve);
	if (section == PlaneRuledSection::Disjoint)
	    return affine;
	if (section != PlaneRuledSection::Isocurve ||
	    !ruled_domains[ruling_direction].Includes(ruling_parameter))
	{
	    continue;
	}

	const bool closed = model_curve->IsClosed();
	std::unique_ptr<ON_Curve> plane_curve(
	    affine_planar_parameter_curve(*model_curve, plane, plane_mapping,
		identity_tolerance, closed));
	if (!plane_curve || (!affine && !bounded_bilinear_section(plane_mapping,
		error, *plane_curve, allowance)))
	    continue;

	// The public surface intersection must respect the plane's bounds.
	if ((!closed || !affine) && extent == PlaneExtent::Patch) {
	    const ON_Interval &u = plane_udomain ?
		*plane_udomain : plane_mapping.m_u_domain;
	    const ON_Interval &v = plane_vdomain ?
		*plane_vdomain : plane_mapping.m_v_domain;
	    if (!parameter_curve_in_patch(*plane_curve, u, v))
		continue;
	}

	const ON_3dPoint ruled_start = curve_direction == 0 ?
	    ON_3dPoint(full_curve_domain.Min(), ruling_parameter, 0.0) :
	    ON_3dPoint(ruling_parameter, full_curve_domain.Min(), 0.0);
	const ON_3dPoint ruled_end = curve_direction == 0 ?
	    ON_3dPoint(full_curve_domain.Max(), ruling_parameter, 0.0) :
	    ON_3dPoint(ruling_parameter, full_curve_domain.Max(), 0.0);
	std::unique_ptr<ON_LineCurve> ruled_curve(
	    new ON_LineCurve(ruled_start, ruled_end));
	const ON_Interval model_domain = model_curve->Domain();
	const bool ruled_dimension_changed = ruled_curve &&
	    ruled_curve->ChangeDimension(2);
	const bool ruled_domain_set = ruled_dimension_changed &&
	    ruled_curve->SetDomain(model_domain.Min(), model_domain.Max());
	const bool ruled_valid = ruled_domain_set && ruled_curve->IsValid();
	// A complete rim is fixed by the wall, independently of how
	// the other surface extends past its patch. In that case use
	// the affine extension that defined the trace. Interior cuts
	// can move with the extrapolated plane and need the full check.
	const bool rim = !ruled->Domain(ruling_direction).Includes(ruling_parameter, true);
	const auto *extension = rim && affine && extent == PlaneExtent::SupportingPlane ?
	    &plane_mapping : nullptr;
	const bool coherent = ruled_valid &&
	    planar_ruled_event_is_coherent(*model_curve, *plane_curve,
		*ruled_curve, *plane_surface, *ruled_surface, isect_tol, extension);
	if (!coherent)
	{
	    continue;
	}

	ON_SSX_EVENT event;
	ON_Curve *curveA = plane_is_surfaceA ? plane_curve.release() :
	    ruled_curve.release();
	ON_Curve *curveB = plane_is_surfaceA ? ruled_curve.release() :
	    plane_curve.release();
	set_ssx_event_from_curves(event, model_curve.release(), curveA, curveB,
	    plane_is_surfaceA ? plane_surface : ruled_surface,
	    plane_is_surfaceA ? ruled_surface : plane_surface);
	events.Append(event);
	event.m_curve3d = NULL;
	event.m_curveA = NULL;
	event.m_curveB = NULL;
	return true;
    }

    // The other constructions require an affine parameterization.
    if (!affine)
	return false;

    for (int ruling = 0; ruling < 2; ++ruling) {
	if (ruled_domains[0] != ruled->Domain(0) ||
	    ruled_domains[1] != ruled->Domain(1))
	    break;
	if (!ruled->IsClosed(1 - ruling))
	    continue;
	const auto section_on_plane = [&](const ON_Plane &support,
		const AffinePlanarSurface *extension) {
	    std::unique_ptr<ON_NurbsCurve> section(ON_NurbsCurve::New());
	    std::unique_ptr<ON_NurbsCurve> uv(ON_NurbsCurve::New());
	    if (!planar_ruled_section(*ruled, ruling, support, identity_tolerance, *section, *uv))
		return false;
	    std::unique_ptr<ON_Curve> planar(affine_planar_parameter_curve(*section,
		support, plane_mapping, identity_tolerance));
	    if (!planar || !planar_ruled_event_is_coherent(*section, *planar, *uv,
		    *plane_surface, *ruled_surface, isect_tol, extension))
		return false;
	    ON_SSX_EVENT &event = events.AppendNew();
	    set_ssx_event_from_curves(event, section.release(),
		plane_is_surfaceA ? planar.release() : uv.release(),
		plane_is_surfaceA ? uv.release() : planar.release(),
		plane_is_surfaceA ? plane_surface : ruled_surface,
		plane_is_surfaceA ? ruled_surface : plane_surface);
	    return true;
	};
	if (section_on_plane(plane, nullptr))
	    return true;
	if (extent == PlaneExtent::SupportingPlane) {
	    // A normal fitted over a narrow patch can drift off its
	    // affine extension before the section returns to the patch.
	    // Intersect and project with the same basis in that case.
	    const ON_Plane support = plane_mapping.SupportingPlane();
	    if (support.IsValid() && section_on_plane(support, &plane_mapping))
		return true;
	}
    }

    /* If the plane contains the ruling direction, each intersection of a
     * transverse section curve with the plane identifies a complete ruling
     * line on the intersection.  Generic SSI can mistake one of these lines
     * for a short closed retrace when the plane and ruled surface meet near a
     * patch boundary.  Certify the ruling analytically from both endpoint
     * curves before emitting it. */
    for (int ruling_direction = 0; ruling_direction < 2;
	 ++ruling_direction)
    {
	if (ruled->Degree(ruling_direction) != 1 ||
	    ruled->CVCount(ruling_direction) != 2)
	{
	    continue;
	}
	const int curve_direction = 1 - ruling_direction;
	const bool closed = ruled_surface->IsClosed(curve_direction);
	if (!closed && extent == PlaneExtent::Patch)
	    continue;

	ON_Interval ruling_domain = ruled_domains[ruling_direction];
	ON_Interval curve_domain = ruled_domains[curve_direction];
	ruling_domain.MakeIncreasing();
	curve_domain.MakeIncreasing();
	if (!ruling_domain.IsIncreasing() || !curve_domain.IsIncreasing()) {
	    continue;
	}

	// A near-tangent plane may cross one quadratic span twice.
	// Solve on a rail before the curve-plane tolerance merges the
	// crossings. The rail splitter treats the seam as an implicit
	// endpoint, so leave a cut through it to the section solver.
	std::vector<double> roots, extrema;
	ON_3dVector translation;
	const bool analytic = ruled->Degree(curve_direction) == 2 &&
	    curve_domain == ruled->Domain(curve_direction) &&
	    ssi_extrusion_vector(*ruled, identity_tolerance, translation) &&
	    std::fabs(translation * plane.Normal()) <= identity_tolerance &&
	    (!closed || std::fabs(plane.DistanceTo(ruled->PointAt(
		ruled->Domain(0).Min(), ruled->Domain(1).Min()))) > identity_tolerance) &&
	    quadratic_rail_breaks(*ruled, curve_direction, 0, plane,
		identity_tolerance, roots, extrema);
	if (!analytic) {
	    // Extending beyond the face requires a complete set of
	    // roots. Leave uncertain contacts to the bounded solver.
	    if (extent == PlaneExtent::SupportingPlane)
		return false;
	    roots.clear();
	    std::unique_ptr<ON_Curve> section(ruled_surface->IsoCurve(
		curve_direction, ruling_domain.Mid()));
	    if (!section || !section->IsValid() ||
		!section_plane_roots(section.get(), plane, curve_domain,
		    coordinate_scale, isect_tol, roots) || roots.empty())
		continue;
	}

	std::vector<ON_3dPoint> accepted_points;
	ON_ClassArray<ON_SSX_EVENT> pending;
	for (double curve_parameter : roots) {
	    if (!parameter_in_domain(curve_parameter, curve_domain,
		    ruled_parameter_tolerance))
	    {
		continue;
	    }
	    curve_parameter = std::max(curve_domain.Min(),
		std::min(curve_domain.Max(), curve_parameter));

	    const ON_2dPoint ruled_start = ruling_direction == 0 ?
		ON_2dPoint(ruling_domain.Min(), curve_parameter) :
		ON_2dPoint(curve_parameter, ruling_domain.Min());
	    const ON_2dPoint ruled_end = ruling_direction == 0 ?
		ON_2dPoint(ruling_domain.Max(), curve_parameter) :
		ON_2dPoint(curve_parameter, ruling_domain.Max());
	    const ON_3dPoint model_start = ruled_surface->PointAt(
		ruled_start.x, ruled_start.y);
	    const ON_3dPoint model_end = ruled_surface->PointAt(
		ruled_end.x, ruled_end.y);
	    if (!model_start.IsValid() || !model_end.IsValid() ||
		model_start.DistanceTo(model_end) <= identity_tolerance ||
		std::fabs(plane.DistanceTo(model_start)) > identity_tolerance ||
		std::fabs(plane.DistanceTo(model_end)) > identity_tolerance)
	    {
		continue;
	    }

	    bool duplicate = false;
	    for (size_t accepted_index = 0;
		 accepted_index < accepted_points.size(); ++accepted_index)
	    {
		if (model_start.DistanceTo(accepted_points[accepted_index]) <=
		    identity_tolerance)
		{
		    duplicate = true;
		    break;
		}
	    }
	    if (duplicate) {
		continue;
	    }

	    std::unique_ptr<ON_Curve> model_curve(ruled_surface->IsoCurve(
		ruling_direction, curve_parameter));
	    if (!model_curve || !model_curve->IsValid() ||
		model_curve->Dimension() != 3)
	    {
		continue;
	    }
	    ON_Interval model_domain = model_curve->Domain();
	    model_domain.MakeIncreasing();
	    if (!model_domain.IsIncreasing() ||
		((std::fabs(model_domain.Min() - ruling_domain.Min()) >
		    ruled_parameter_tolerance ||
		 std::fabs(model_domain.Max() - ruling_domain.Max()) >
		    ruled_parameter_tolerance) &&
		!model_curve->Trim(ruling_domain)))
	    {
		continue;
	    }
	    model_domain = model_curve->Domain();

	    ON_2dPoint plane_start;
	    ON_2dPoint plane_end;
	    if (!plane_mapping.ParametersAt(model_start, plane_start) ||
		!plane_mapping.ParametersAt(model_end, plane_end))
	    {
		continue;
	    }

	    std::unique_ptr<ON_LineCurve> plane_curve(
		new ON_LineCurve(plane_start, plane_end));
	    std::unique_ptr<ON_LineCurve> ruled_curve(
		new ON_LineCurve(ruled_start, ruled_end));
	    if (!plane_curve || !ruled_curve ||
		!plane_curve->ChangeDimension(2) ||
		!ruled_curve->ChangeDimension(2) ||
		!plane_curve->SetDomain(model_domain.Min(), model_domain.Max()) ||
		!ruled_curve->SetDomain(model_domain.Min(), model_domain.Max()) ||
		!plane_curve->IsValid() || !ruled_curve->IsValid() ||
		!planar_ruled_event_is_coherent(*model_curve, *plane_curve,
		    *ruled_curve, *plane_surface, *ruled_surface, isect_tol))
	    {
		continue;
	    }

	    ON_Curve *curveA = plane_is_surfaceA ? plane_curve.release() :
		ruled_curve.release();
	    ON_Curve *curveB = plane_is_surfaceA ? ruled_curve.release() :
		plane_curve.release();
	    if (set_ssx_event_from_curves(pending.AppendNew(), model_curve.release(),
		    curveA, curveB, plane_is_surfaceA ? plane_surface : ruled_surface,
		    plane_is_surfaceA ? ruled_surface : plane_surface, analytic))
		return false;
	    accepted_points.push_back(model_start);
	}
	if (analytic && accepted_points.size() != roots.size())
	    return false;
	if (roots.empty() || append_section_events(events, pending))
	    return true;
    }

    if (extent == PlaneExtent::SupportingPlane)
	return false;

    /* For an oblique plane, the intersection need not contain any complete
     * ruling.  A transverse section of a degree-one ruled surface can
     * nevertheless provide two continuously paired roots at every ruling
     * parameter.  Emit those two branches only when the root count, pairing,
     * and synchronized model/UV polylines remain unambiguous under adaptive
     * refinement. */
    for (int ruling_direction = 0; ruling_direction < 2;
	 ++ruling_direction)
    {
	if (ruled->Degree(ruling_direction) != 1 ||
	    ruled->CVCount(ruling_direction) != 2)
	{
	    continue;
	}
	const int curve_direction = 1 - ruling_direction;
	const ON_Interval full_curve_domain = ruled_surface->Domain(
	    curve_direction);
	if (std::fabs(ruled_domains[curve_direction].Min() -
		full_curve_domain.Min()) > ruled_parameter_tolerance ||
	    std::fabs(ruled_domains[curve_direction].Max() -
		full_curve_domain.Max()) > ruled_parameter_tolerance)
	{
	    continue;
	}

	ON_Interval ruling_domain = ruled_domains[ruling_direction];
	ON_Interval curve_domain = full_curve_domain;
	ruling_domain.MakeIncreasing();
	curve_domain.MakeIncreasing();
	if (!ruling_domain.IsIncreasing() || !curve_domain.IsIncreasing())
	    continue;
	if (append_general_planar_ruled_ssi_events(plane, plane_mapping,
		plane_surface, ruled_surface, plane_is_surfaceA,
		ruling_direction, ruling_domain, curve_domain, coordinate_scale,
		isect_tol, ruled_parameter_tolerance, events))
	{
	    return true;
	}
    }
    return false;
}


static bool
append_planar_ruled_ssi_event(
	const ON_Surface *surfA, const ON_Surface *surfB,
	ON_ClassArray<ON_SSX_EVENT> &events, double isect_tol,
	double isect_tolA, double isect_tolB,
	const ON_Interval *surfaceA_udomain,
	const ON_Interval *surfaceA_vdomain,
	const ON_Interval *surfaceB_udomain,
	const ON_Interval *surfaceB_vdomain)
{
    return append_planar_ruled_ssi_event_ordered(surfA, surfB, true,
	events, isect_tol, isect_tolB, surfaceB_udomain,
	surfaceB_vdomain, surfaceA_udomain, surfaceA_vdomain) ||
	append_planar_ruled_ssi_event_ordered(surfB, surfA, false,
	    events, isect_tol, isect_tolA, surfaceA_udomain,
	    surfaceA_vdomain, surfaceB_udomain, surfaceB_vdomain);
}


static bool
append_planar_revolution_ssi_event_ordered(
	const ON_Surface *plane_surface, const ON_Surface *revolution_surface,
	bool plane_is_surfaceA, ON_ClassArray<ON_SSX_EVENT> &events,
	double isect_tol, double revolution_parameter_tolerance,
	const ON_Interval *revolution_udomain,
	const ON_Interval *revolution_vdomain)
{
    ON_Plane plane;
    AffinePlanarSurface plane_mapping;
    const ON_RevSurface *revolution =
	ON_RevSurface::Cast(revolution_surface);
    const ON_LineCurve *profile = revolution && revolution->m_curve ?
	ON_LineCurve::Cast(revolution->m_curve) : NULL;
    if (revolution == NULL || profile == NULL ||
	!plane_surface->IsPlanar(&plane) ||
	!affine_planar_surface_mapping(plane_surface, plane_mapping))
    {
	return false;
    }

    const int profile_direction = revolution->m_bTransposed ? 0 : 1;
    const int rotation_direction = 1 - profile_direction;
    if (!revolution_surface->IsClosed(rotation_direction))
	return false;

    ON_3dVector axis_direction = revolution->m_axis.Direction();
    ON_3dVector plane_normal = plane.Normal();
    const ON_3dPoint profile_start = profile->PointAtStart();
    const ON_3dPoint profile_end = profile->PointAtEnd();
    const double profile_length = profile_start.DistanceTo(profile_end);
    if (!axis_direction.Unitize() || !plane_normal.Unitize() ||
	!profile_start.IsValid() || !profile_end.IsValid() ||
	!(profile_length > ON_ZERO_TOLERANCE))
    {
	return false;
    }

    const ON_BoundingBox bounds = revolution_surface->BoundingBox();
    double coordinate_scale = 1.0;
    if (bounds.IsValid()) {
	coordinate_scale = std::max(coordinate_scale,
	    std::fabs(bounds.m_min.x));
	coordinate_scale = std::max(coordinate_scale,
	    std::fabs(bounds.m_min.y));
	coordinate_scale = std::max(coordinate_scale,
	    std::fabs(bounds.m_min.z));
	coordinate_scale = std::max(coordinate_scale,
	    std::fabs(bounds.m_max.x));
	coordinate_scale = std::max(coordinate_scale,
	    std::fabs(bounds.m_max.y));
	coordinate_scale = std::max(coordinate_scale,
	    std::fabs(bounds.m_max.z));
    }
    const double identity_tolerance = std::min(isect_tol,
	std::max(ON_ZERO_TOLERANCE,
	    1024.0 * ON_EPSILON * coordinate_scale));
    const double angular_tolerance = std::max(1024.0 * ON_EPSILON,
	identity_tolerance / std::max(1.0, profile_length));
    if (ON_CrossProduct(axis_direction, plane_normal).Length() >
	angular_tolerance)
    {
	return false;
    }

    const double start_distance = plane.DistanceTo(profile_start);
    const double end_distance = plane.DistanceTo(profile_end);
    const double distance_change = end_distance - start_distance;
    if (!std::isfinite(start_distance) || !std::isfinite(end_distance) ||
	std::fabs(distance_change) <= identity_tolerance)
    {
	return false;
    }
    double profile_fraction = -start_distance / distance_change;
    const double fraction_tolerance = std::max(64.0 * ON_EPSILON,
	identity_tolerance / std::fabs(distance_change));
    if (!std::isfinite(profile_fraction) ||
	profile_fraction < -fraction_tolerance ||
	profile_fraction > 1.0 + fraction_tolerance)
    {
	return false;
    }
    profile_fraction = std::max(0.0, std::min(1.0, profile_fraction));

    const ON_Interval revolution_domains[2] = {
	revolution_udomain ? *revolution_udomain :
	    revolution_surface->Domain(0),
	revolution_vdomain ? *revolution_vdomain :
	    revolution_surface->Domain(1)
    };
    const ON_Interval full_rotation_domain = revolution_surface->Domain(
	rotation_direction);
    const ON_Interval full_profile_domain = revolution_surface->Domain(
	profile_direction);
    if (std::fabs(revolution_domains[rotation_direction].Min() -
	    full_rotation_domain.Min()) > revolution_parameter_tolerance ||
	std::fabs(revolution_domains[rotation_direction].Max() -
	    full_rotation_domain.Max()) > revolution_parameter_tolerance ||
	std::fabs(profile->Domain().Min() - full_profile_domain.Min()) >
	    revolution_parameter_tolerance ||
	std::fabs(profile->Domain().Max() - full_profile_domain.Max()) >
	    revolution_parameter_tolerance)
    {
	return false;
    }

    const double profile_parameter = profile->Domain().ParameterAt(
	profile_fraction);
    if (!parameter_in_domain(profile_parameter,
	    revolution_domains[profile_direction],
	    revolution_parameter_tolerance))
    {
	return false;
    }

    std::unique_ptr<ON_Curve> model_curve(revolution_surface->IsoCurve(
	rotation_direction, profile_parameter));
    if (!model_curve || !model_curve->IsValid() ||
	!model_curve->IsClosed() || model_curve->Dimension() != 3)
    {
	return false;
    }
    const ON_Interval model_domain = model_curve->Domain();
    if (std::fabs(model_domain.Min() - full_rotation_domain.Min()) >
	    revolution_parameter_tolerance ||
	std::fabs(model_domain.Max() - full_rotation_domain.Max()) >
	    revolution_parameter_tolerance)
    {
	return false;
    }
    for (int sample_index = 0; sample_index <= 16; ++sample_index) {
	const ON_3dPoint point = model_curve->PointAt(model_domain.ParameterAt(
	    (double)sample_index / 16.0));
	if (!point.IsValid() ||
	    std::fabs(plane.DistanceTo(point)) > identity_tolerance)
	{
	    return false;
	}
    }

    std::unique_ptr<ON_Curve> plane_curve(
	affine_planar_parameter_curve(*model_curve, plane, plane_mapping,
	    identity_tolerance));
    if (!plane_curve)
	return false;

    const ON_3dPoint revolution_start = rotation_direction == 0 ?
	ON_3dPoint(full_rotation_domain.Min(), profile_parameter, 0.0) :
	ON_3dPoint(profile_parameter, full_rotation_domain.Min(), 0.0);
    const ON_3dPoint revolution_end = rotation_direction == 0 ?
	ON_3dPoint(full_rotation_domain.Max(), profile_parameter, 0.0) :
	ON_3dPoint(profile_parameter, full_rotation_domain.Max(), 0.0);
    std::unique_ptr<ON_LineCurve> revolution_curve(
	new ON_LineCurve(revolution_start, revolution_end));
    if (!revolution_curve || !revolution_curve->ChangeDimension(2) ||
	!revolution_curve->SetDomain(model_domain.Min(), model_domain.Max()) ||
	!revolution_curve->IsValid() ||
	!planar_ruled_event_is_coherent(*model_curve, *plane_curve,
	    *revolution_curve, *plane_surface, *revolution_surface, isect_tol))
    {
	return false;
    }

    ON_SSX_EVENT event;
    ON_Curve *curveA = plane_is_surfaceA ? plane_curve.release() :
	revolution_curve.release();
    ON_Curve *curveB = plane_is_surfaceA ? revolution_curve.release() :
	plane_curve.release();
    set_ssx_event_from_curves(event, model_curve.release(), curveA, curveB,
	plane_is_surfaceA ? plane_surface : revolution_surface,
	plane_is_surfaceA ? revolution_surface : plane_surface);
    events.Append(event);
    event.m_curve3d = NULL;
    event.m_curveA = NULL;
    event.m_curveB = NULL;
    return true;
}


static double
angle_near(double angle, double reference)
{
    const double period = 2.0 * ON_PI;
    return angle + period * std::round((reference - angle) / period);
}


// In the generating plane the height above the section plane is
// d + r cos(angle - phase).  A double root must give one precise
// radius, even when a transverse cut reaches the same circle.
static bool
arc_section_parameters(const ON_ArcCurve &profile, const ON_Plane &plane,
    const ON_Interval &range, std::vector<double> &parameters,
    double radial_roundoff = 0.0)
{
    const ON_Arc &arc = profile.m_arc;
    const ON_3dVector normal = plane.Normal();
    const double x = normal * arc.plane.xaxis;
    const double y = normal * arc.plane.yaxis;
    const double r = arc.Radius() * std::hypot(x, y);
    double d = plane.DistanceTo(arc.Center());
    // Fitting a cylinder and projecting its radius onto the meridian
    // can put an equatorial contact on either side of a double root.
    // Use the terms of this projection, not the model-wide tolerance,
    // to distinguish roundoff from a resolvable pair of sections.
    if (radial_roundoff > 0.0 && std::fabs(std::fabs(d) - r) <=
	std::min(radial_roundoff, homogeneous_plane_roundoff(plane, ON_4dPoint(arc.Center()))))
	d = std::copysign(r, d);
    if (!(r > ON_ZERO_TOLERANCE) || !(std::fabs(d) <= r))
	return false;

    const double phase = std::atan2(y, x);
    const double half_chord = std::sqrt((r - d) * (r + d));
    const double offset = std::atan2(half_chord, -d);
    const ON_Interval angles = arc.Domain();
    const ON_Interval domain = profile.Domain();
    const double middle = angles.ParameterAt(domain.NormalizedParameterAt(range.Mid()));
    for (double angle : {phase - offset, phase + offset}) {
	const double t = angles.NormalizedParameterAt(angle_near(angle, middle));
	parameters.push_back(domain.ParameterAt(t));
	if (ZERO(half_chord))
	    break;
    }
    return true;
}


// Trimming a planar bilinear patch can leave its fourth corner a
// few rounding units short of a parallelogram. Charge the entire projected
// section, including extrapolation, against the intersection tolerance.
static ON_Curve *
revolution_plane_trace(const ON_Curve &model, const ON_Plane &plane,
    const AffinePlanarSurface &map, double error, double identity, double tolerance, bool closed)
{
    if (error <= ON_ZERO_TOLERANCE)
	return affine_planar_parameter_curve(model, plane, map, identity, closed);
    // Reserve half the budget for each of projection and bilinear lift.
    const double projection = std::min(identity, 0.5 * tolerance);
    std::unique_ptr<ON_Curve> trace(affine_planar_parameter_curve(model,
	plane, map, projection, closed));
    if (!trace || !bounded_bilinear_section(map, error, *trace, tolerance - projection))
	return nullptr;
    return trace.release();
}


// A rational ellipse preserves the locus of a projected circle, but its
// parameter is no longer proportional to angle. Clipping a partial sweep
// needs the same parameter on the model arc and both surface traces.
static ON_Curve *
angular_plane_trace(const ON_ArcCurve &arc, const AffinePlanarSurface &map,
    double closure, double tolerance)
{
    // Match position and two derivatives at both ends of each span.
    // In angle coordinates the sixth derivative has norm R and the
    // Hermite error factor |(t-a)(t-b)|^3 / 6! is at most h^6 / (64 * 6!).
    // Reserve a quarter of the tolerance each for interpolation and
    // control point projection, and half for bilinear lift.
    constexpr int degree = 5;
    constexpr double denominator = 64.0 * 720.0;
    constexpr int max_spans = 256; // Bound work before falling back to general SSI.
    const double allowance = 0.25 * tolerance;
    const double radius = arc.m_arc.Radius();
    double h = arc.m_arc.AngleRadians();
    int spans = 1;
    while (radius * std::pow(h, 6) > denominator * allowance) {
	if (spans >= max_spans)
	    return nullptr;
	spans *= 2;
	h *= 0.5;
    }

    std::unique_ptr<ON_NurbsCurve> trace(ON_NurbsCurve::New(
	2, false, degree + 1, degree * spans + 1));
    if (!trace)
	return nullptr;
    const ON_Interval domain = arc.Domain();
    for (int i = 0; i <= spans; ++i) {
	const double t = domain.ParameterAt(static_cast<double>(i) / spans);
	const int base = i * degree;
	for (int k = 0; k < degree; ++k) {
	    if (!trace->SetKnot(base + k, t))
		return nullptr;
	}

	// Adjacent Bezier spans share the endpoint and use opposite
	// first differences. The second difference points to the center.
	const ON_3dPoint p = arc.PointAt(t);
	const ON_3dVector first = arc.TangentAt(t) * (radius * h / degree);
	const ON_3dVector second = (arc.m_arc.Center() - p) * (h * h / (degree * (degree - 1)));
	for (int j = i ? -2 : 0; j <= (i < spans ? 2 : 0); ++j) {
	    const ON_3dPoint q = p + j * first + (std::abs(j) == 2 ? second : ON_3dVector::ZeroVector);
	    ON_2dPoint uv;
	    if (!map.ParametersAt(q, uv) || !(map.PointAt(uv).DistanceTo(q) <= allowance) ||
		!trace->SetCV(base + j, ON_3dPoint(uv)))
		return nullptr;
	}
    }
    if (!trace->IsValid() || !bounded_bilinear_section(map, closure, *trace, 0.5 * tolerance))
	return nullptr;
    return trace.release();
}


/* A non-linear revolution profile can cross a plane normal to the revolution
 * axis more than once.  Each profile/plane point intersection sweeps out one
 * rotation isocurve, possibly shortened by an earlier cut.  This
 * avoids subdividing a two-dimensional tangent neighborhood around
 * the entire circle. */
static bool
append_general_planar_revolution_ssi_events_ordered(
	const ON_Surface *plane_surface, const ON_Surface *revolution_surface,
	bool plane_is_surfaceA, ON_ClassArray<ON_SSX_EVENT> &events,
	double isect_tol, double revolution_parameter_tolerance,
	const ON_Interval *revolution_udomain,
	const ON_Interval *revolution_vdomain)
{
    ON_Plane plane;
    AffinePlanarSurface plane_mapping;
    double closure;
    const ON_RevSurface *revolution =
	ON_RevSurface::Cast(revolution_surface);
    const ON_Curve *profile = revolution ? revolution->m_curve : NULL;
    if (revolution == NULL || profile == NULL ||
	ON_LineCurve::Cast(profile) != NULL ||
	!plane_surface->IsPlanar(&plane) ||
	!affine_planar_surface_mapping(plane_surface, plane_mapping, isect_tol, &closure))
    {
	return false;
    }

    const int profile_direction = revolution->m_bTransposed ? 0 : 1;
    const int rotation_direction = 1 - profile_direction;
    const bool closed = revolution_surface->IsClosed(rotation_direction);

    ON_3dVector axis_direction = revolution->m_axis.Direction();
    ON_3dVector plane_normal = plane.Normal();
    const ON_BoundingBox bounds = revolution_surface->BoundingBox();
    const ON_BoundingBox profile_bounds = profile->BoundingBox();
    if (!axis_direction.Unitize() || !plane_normal.Unitize() ||
	!bounds.IsValid() || !profile_bounds.IsValid())
    {
	return false;
    }

    double coordinate_scale = 1.0;
    for (int axis = 0; axis < 3; ++axis) {
	coordinate_scale = std::max(coordinate_scale,
	    std::fabs(bounds.m_min[axis]));
	coordinate_scale = std::max(coordinate_scale,
	    std::fabs(bounds.m_max[axis]));
    }
    const double profile_scale = profile_bounds.Diagonal().Length();
    if (!(profile_scale > ON_ZERO_TOLERANCE) ||
	!std::isfinite(profile_scale))
    {
	return false;
    }
    const double identity_tolerance = std::min(isect_tol,
	std::max(ON_ZERO_TOLERANCE,
	    1024.0 * ON_EPSILON * coordinate_scale));
    const double angular_tolerance = std::max(1024.0 * ON_EPSILON,
	identity_tolerance / std::max(1.0, profile_scale));
    if (ON_CrossProduct(axis_direction, plane_normal).Length() >
	angular_tolerance)
    {
	return false;
    }

    ON_Interval revolution_domains[2] = {
	revolution_udomain ? *revolution_udomain :
	    revolution_surface->Domain(0),
	revolution_vdomain ? *revolution_vdomain :
	    revolution_surface->Domain(1)
    };
    for (int direction = 0; direction < 2; ++direction)
	revolution_domains[direction].MakeIncreasing();
    ON_Interval full_rotation_domain = revolution_surface->Domain(
	rotation_direction);
    ON_Interval full_profile_domain = revolution_surface->Domain(
	profile_direction);
    full_rotation_domain.MakeIncreasing();
    full_profile_domain.MakeIncreasing();
    ON_Interval profile_domain = profile->Domain();
    profile_domain.MakeIncreasing();
    if (!revolution_domains[0].IsIncreasing() ||
	!revolution_domains[1].IsIncreasing() ||
	!full_rotation_domain.IsIncreasing() ||
	!full_profile_domain.IsIncreasing() || !profile_domain.IsIncreasing() ||
	std::fabs(revolution_domains[rotation_direction].Min() -
	    full_rotation_domain.Min()) > revolution_parameter_tolerance ||
	std::fabs(revolution_domains[rotation_direction].Max() -
	    full_rotation_domain.Max()) > revolution_parameter_tolerance ||
	std::fabs(profile_domain.Min() - full_profile_domain.Min()) >
	    revolution_parameter_tolerance ||
	std::fabs(profile_domain.Max() - full_profile_domain.Max()) >
	    revolution_parameter_tolerance)
    {
	return false;
    }

    std::vector<double> roots;
    const ON_ArcCurve *arc = ON_ArcCurve::Cast(profile);
    const bool circular = arc && arc_section_parameters(*arc, plane,
	revolution_domains[profile_direction], roots);
    if (!circular) {
	// A finite plane patch can be tiny compared with its meridian.
	// Solve the homogeneous quadratic before constructing a plane
	// spanning the model, which can lose the root at large scales.
	std::vector<double> tangencies;
	if (quadratic_meridian_roots(*profile, plane, identity_tolerance, roots, tangencies)) {
	    roots.insert(roots.end(), tangencies.begin(), tangencies.end());
	} else {
	    if (!closed)
		return false;
	    roots.clear();
	    if (!section_plane_roots(profile, plane, revolution_domains[profile_direction],
		    coordinate_scale, isect_tol, roots))
		return false;
	}
	if (roots.empty())
	    return false;
    }

    // Two distinct roots are crossings even when their normals
    // are within the generic angular tolerance for tangency.
    const bool transverse = circular && roots.size() == 2;
    std::vector<double> profile_parameters;
    std::vector<ON_3dPoint> profile_points;
    for (double parameter : roots) {
	if (!parameter_in_domain(parameter,
		revolution_domains[profile_direction],
		revolution_parameter_tolerance))
	{
	    continue;
	}
	parameter = std::max(revolution_domains[profile_direction].Min(),
	    std::min(revolution_domains[profile_direction].Max(), parameter));
	const ON_3dPoint point = profile->PointAt(parameter);
	if (!point.IsValid() ||
	    std::fabs(plane.DistanceTo(point)) > identity_tolerance)
	{
	    return false;
	}

	bool duplicate = false;
	for (size_t point_index = 0; point_index < profile_points.size();
	     ++point_index)
	{
	    if (point.DistanceTo(profile_points[point_index]) <=
		identity_tolerance)
	    {
		duplicate = true;
		break;
	    }
	}
	if (!duplicate) {
	    profile_parameters.push_back(parameter);
	    profile_points.push_back(point);
	}
    }
    if (profile_parameters.empty()) {
	bu_log("transverse-plane revolution SSI retained no profile roots\n");
	return false;
    }

    ON_ClassArray<ON_SSX_EVENT> generated_events;
    for (size_t parameter_index = 0;
	 parameter_index < profile_parameters.size(); ++parameter_index)
    {
	const double profile_parameter = profile_parameters[parameter_index];
	std::unique_ptr<ON_Curve> model_curve(revolution_surface->IsoCurve(
	    rotation_direction, profile_parameter));
	if (!model_curve || !model_curve->IsValid() ||
	    model_curve->IsClosed() != closed || model_curve->Dimension() != 3)
	{
	    bu_log("transverse-plane revolution SSI rejected model curve\n");
	    return false;
	}
	const ON_Interval model_domain = model_curve->Domain();
	if (std::fabs(model_domain.Min() - full_rotation_domain.Min()) >
		revolution_parameter_tolerance ||
	    std::fabs(model_domain.Max() - full_rotation_domain.Max()) >
		revolution_parameter_tolerance)
	{
	    return false;
	}
	for (int sample_index = 0; sample_index <= 16; ++sample_index) {
	    const ON_3dPoint point = model_curve->PointAt(
		model_domain.ParameterAt((double)sample_index / 16.0));
	    if (!point.IsValid() ||
		std::fabs(plane.DistanceTo(point)) > identity_tolerance)
	    {
		return false;
	    }
	}

	std::unique_ptr<ON_Curve> plane_curve(
	    revolution_plane_trace(*model_curve, plane, plane_mapping, closure,
		identity_tolerance, isect_tol, closed));
	if (!closed && !ON_ArcCurve::Cast(plane_curve.get())) {
	    const auto *sweep = ON_ArcCurve::Cast(model_curve.get());
	    if (!sweep)
		return false;
	    plane_curve.reset(angular_plane_trace(*sweep, plane_mapping, closure, isect_tol));
	}
	if (!plane_curve) {
	    bu_log("transverse-plane revolution SSI rejected plane curve\n");
	    return false;
	}

	const ON_3dPoint revolution_start = rotation_direction == 0 ?
	    ON_3dPoint(full_rotation_domain.Min(), profile_parameter, 0.0) :
	    ON_3dPoint(profile_parameter, full_rotation_domain.Min(), 0.0);
	const ON_3dPoint revolution_end = rotation_direction == 0 ?
	    ON_3dPoint(full_rotation_domain.Max(), profile_parameter, 0.0) :
	    ON_3dPoint(profile_parameter, full_rotation_domain.Max(), 0.0);
	std::unique_ptr<ON_LineCurve> revolution_curve(
	    new ON_LineCurve(revolution_start, revolution_end));
	if (!revolution_curve || !revolution_curve->ChangeDimension(2) ||
	    !revolution_curve->SetDomain(model_domain.Min(), model_domain.Max()) ||
	    !revolution_curve->IsValid())
	{
	    bu_log("transverse-plane revolution SSI rejected coherence\n");
	    return false;
	}
	for (int sample_index = 0; sample_index <= 32; ++sample_index) {
	    const double parameter = model_domain.ParameterAt(
		(double)sample_index / 32.0);
	    const ON_3dPoint model_point = model_curve->PointAt(parameter);
	    const ON_3dPoint uv = revolution_curve->PointAt(parameter);
	    if (!model_point.IsValid() || !uv.IsValid() ||
		revolution_surface->PointAt(uv.x, uv.y).DistanceTo(model_point) >
		    isect_tol)
	    {
		bu_log("transverse-plane revolution SSI rejected revolution "
		    "parameter curve\n");
		return false;
	    }
	}

	ON_SSX_EVENT event;
	ON_Curve *curveA = plane_is_surfaceA ? plane_curve.release() :
	    revolution_curve.release();
	ON_Curve *curveB = plane_is_surfaceA ? revolution_curve.release() :
	    plane_curve.release();
	set_ssx_event_from_curves(event, model_curve.release(), curveA, curveB,
	    plane_is_surfaceA ? plane_surface : revolution_surface,
	    plane_is_surfaceA ? revolution_surface : plane_surface, transverse);
	generated_events.Append(event);
	event.m_curve3d = NULL;
	event.m_curveA = NULL;
	event.m_curveB = NULL;
    }

    for (int event_index = 0; event_index < generated_events.Count();
	 ++event_index)
    {
	events.Append(generated_events[event_index]);
	generated_events[event_index].m_curve3d = NULL;
	generated_events[event_index].m_curveA = NULL;
	generated_events[event_index].m_curveB = NULL;
    }
    if (DEBUG_BREP_INTERSECT)
	bu_log("Plane-revolution SSI generated %d sections.\n", generated_events.Count());
    return generated_events.Count() > 0;
}


static bool
append_axis_planar_revolution_ssi_events_ordered(
	const ON_Surface *plane_surface, const ON_Surface *revolution_surface,
	bool plane_is_surfaceA, ON_ClassArray<ON_SSX_EVENT> &events,
	double isect_tol, double revolution_parameter_tolerance,
	const ON_Interval *revolution_udomain,
	const ON_Interval *revolution_vdomain);


static bool
append_planar_spheroid_ssi_events_ordered(
	const ON_Surface *plane_surface, const ON_Surface *revolution_surface,
	bool plane_is_surfaceA, ON_ClassArray<ON_SSX_EVENT> &events,
	double isect_tol, double revolution_parameter_tolerance,
	const ON_Interval *plane_udomain, const ON_Interval *plane_vdomain,
	const ON_Interval *revolution_udomain,
	const ON_Interval *revolution_vdomain,
	PlaneExtent extent = PlaneExtent::Patch);


static bool
append_planar_torus_ssi_events_ordered(
	const ON_Surface *plane_surface, const ON_Surface *revolution_surface,
	bool plane_is_surfaceA, ON_ClassArray<ON_SSX_EVENT> &events,
	double isect_tol, double revolution_parameter_tolerance,
	const ON_Interval *plane_udomain, const ON_Interval *plane_vdomain,
	const ON_Interval *revolution_udomain,
	const ON_Interval *revolution_vdomain,
	PlaneExtent extent = PlaneExtent::Patch);


static bool
append_planar_revolution_ssi_event(
	const ON_Surface *surfA, const ON_Surface *surfB,
	ON_ClassArray<ON_SSX_EVENT> &events, double isect_tol,
	double isect_tolA, double isect_tolB,
	const ON_Interval *surfaceA_udomain,
	const ON_Interval *surfaceA_vdomain,
	const ON_Interval *surfaceB_udomain,
	const ON_Interval *surfaceB_vdomain)
{
    return append_planar_revolution_ssi_event_ordered(surfA, surfB, true,
	events, isect_tol, isect_tolB, surfaceB_udomain,
	surfaceB_vdomain) ||
	append_general_planar_revolution_ssi_events_ordered(surfA, surfB, true,
	    events, isect_tol, isect_tolB, surfaceB_udomain,
	    surfaceB_vdomain) ||
	append_planar_spheroid_ssi_events_ordered(surfA, surfB,
	    true, events, isect_tol, isect_tolB, surfaceA_udomain, surfaceA_vdomain,
	    surfaceB_udomain, surfaceB_vdomain) ||
	append_planar_torus_ssi_events_ordered(surfA, surfB, true,
	    events, isect_tol, isect_tolB, surfaceA_udomain, surfaceA_vdomain,
	    surfaceB_udomain, surfaceB_vdomain) ||
	append_axis_planar_revolution_ssi_events_ordered(surfA, surfB, true,
	    events, isect_tol, isect_tolB, surfaceB_udomain,
	    surfaceB_vdomain) ||
	append_planar_revolution_ssi_event_ordered(surfB, surfA, false,
	    events, isect_tol, isect_tolA, surfaceA_udomain,
	    surfaceA_vdomain) ||
	append_general_planar_revolution_ssi_events_ordered(surfB, surfA,
	    false, events, isect_tol, isect_tolA, surfaceA_udomain,
	    surfaceA_vdomain) ||
	append_planar_spheroid_ssi_events_ordered(surfB, surfA,
	    false, events, isect_tol, isect_tolA, surfaceB_udomain, surfaceB_vdomain,
	    surfaceA_udomain, surfaceA_vdomain) ||
	append_planar_torus_ssi_events_ordered(surfB, surfA, false,
	    events, isect_tol, isect_tolA, surfaceB_udomain, surfaceB_vdomain,
	    surfaceA_udomain, surfaceA_vdomain) ||
	append_axis_planar_revolution_ssi_events_ordered(surfB, surfA, false,
	    events, isect_tol, isect_tolA, surfaceA_udomain,
	    surfaceA_vdomain);
}


static bool
revolution_meridian_frame(const ON_RevSurface &revolution,
	double identity_tolerance, ON_3dVector &axis_direction,
	ON_3dVector &radial_direction)
{
    if (revolution.m_curve == NULL)
	return false;
    axis_direction = revolution.m_axis.Direction();
    if (!axis_direction.Unitize())
	return false;

    ON_NurbsCurve profile;
    if (revolution.m_curve->GetNurbForm(profile) <= 0 ||
	!profile.IsValid())
    {
	return false;
    }

    std::vector<ON_3dPoint> controls;
    controls.reserve(profile.CVCount());
    double maximum_radius = 0.0;
    for (int control_index = 0; control_index < profile.CVCount();
	 ++control_index)
    {
	ON_3dPoint control;
	if (profile.IsRational()) {
	    ON_4dPoint homogeneous;
	    if (!profile.GetCV(control_index, homogeneous) ||
		!std::isfinite(homogeneous.w) ||
		homogeneous.w <= ON_ZERO_TOLERANCE)
	    {
		return false;
	    }
	    control = ON_3dPoint(homogeneous.x / homogeneous.w,
		homogeneous.y / homogeneous.w,
		homogeneous.z / homogeneous.w);
	} else if (!profile.GetCV(control_index, control)) {
	    return false;
	}
	if (!control.IsValid())
	    return false;
	controls.push_back(control);
	const ON_3dVector offset = control - revolution.m_axis.from;
	const ON_3dVector radial = offset - axis_direction *
	    ON_DotProduct(offset, axis_direction);
	if (radial.Length() > maximum_radius) {
	    maximum_radius = radial.Length();
	    radial_direction = radial;
	}
    }
    if (!radial_direction.Unitize())
	return false;

    ON_3dVector meridian_normal = ON_CrossProduct(axis_direction,
	radial_direction);
    if (!meridian_normal.Unitize())
	return false;
    for (const ON_3dPoint &control : controls) {
	const ON_3dVector offset = control - revolution.m_axis.from;
	if (std::fabs(ON_DotProduct(offset, meridian_normal)) >
		identity_tolerance)
	{
	    return false;
	}
    }
    return true;
}


struct RevolutionFrame {
    ON_3dVector axis_direction;
    const ON_RevSurface *revolution;
    const ON_Curve *profile;
    ON_NurbsCurve profile_nurbs;
    int profile_nurbs_form;
    int profile_direction;
    int rotation_direction;
    ON_Interval domains[2];
    ON_Interval full_domains[2];
    ON_Interval angle_domain;
    ON_3dVector radial_direction;
    ON_3dVector azimuthal_direction;
    double identity_tolerance;
};


struct SpheroidRevolutionGeometry : RevolutionFrame {
    ON_3dPoint center;
    double radial_radius;
    double axial_radius;
    double profile_tolerance;
    int pole_side = 0; // Signed axial direction for a half. Zero includes both poles.
};


static bool
complete_revolution_frame(const ON_Surface *surface,
	double intersection_tolerance, double parameter_tolerance,
	const ON_Interval *udomain, const ON_Interval *vdomain,
	RevolutionFrame &geometry)
{
    const ON_RevSurface *revolution = ON_RevSurface::Cast(surface);
    const ON_Curve *profile = revolution ? revolution->m_curve : NULL;
    if (revolution == NULL || profile == NULL ||
	!surface->IsClosed(revolution->m_bTransposed ? 1 : 0))
    {
	return false;
    }

    geometry.revolution = revolution;
    geometry.profile = profile;
    geometry.profile_direction = revolution->m_bTransposed ? 0 : 1;
    geometry.rotation_direction = 1 - geometry.profile_direction;
    geometry.domains[0] = udomain ? *udomain : surface->Domain(0);
    geometry.domains[1] = vdomain ? *vdomain : surface->Domain(1);
    geometry.full_domains[0] = surface->Domain(0);
    geometry.full_domains[1] = surface->Domain(1);
    for (int direction = 0; direction < 2; ++direction) {
	geometry.domains[direction].MakeIncreasing();
	geometry.full_domains[direction].MakeIncreasing();
	if (!geometry.domains[direction].IsIncreasing() ||
	    !geometry.full_domains[direction].IsIncreasing() ||
	    std::fabs(geometry.domains[direction].Min() -
		geometry.full_domains[direction].Min()) >
		parameter_tolerance ||
	    std::fabs(geometry.domains[direction].Max() -
		geometry.full_domains[direction].Max()) >
		parameter_tolerance)
	{
	    return false;
	}
    }

    geometry.angle_domain = ON_Interval(revolution->m_angle);
    geometry.angle_domain.MakeIncreasing();
    if (!geometry.angle_domain.IsIncreasing() ||
	std::fabs(geometry.angle_domain.Length() - 2.0 * ON_PI) >
	    std::max(parameter_tolerance, 1024.0 * ON_EPSILON))
    {
	return false;
    }

    const ON_BoundingBox bounds = surface->BoundingBox();
    if (!bounds.IsValid())
	return false;
    double coordinate_scale = 1.0;
    for (int coordinate = 0; coordinate < 3; ++coordinate) {
	coordinate_scale = std::max(coordinate_scale,
	    std::fabs(bounds.m_min[coordinate]));
	coordinate_scale = std::max(coordinate_scale,
	    std::fabs(bounds.m_max[coordinate]));
    }
    geometry.identity_tolerance = std::min(intersection_tolerance,
	std::max(ON_ZERO_TOLERANCE,
	    1024.0 * ON_EPSILON * coordinate_scale));
    if (!(geometry.identity_tolerance > 0.0) ||
	!revolution_meridian_frame(*revolution,
	    geometry.identity_tolerance, geometry.axis_direction,
	    geometry.radial_direction))
    {
	return false;
    }
    geometry.azimuthal_direction = ON_CrossProduct(
	geometry.axis_direction, geometry.radial_direction);
    if (!geometry.azimuthal_direction.Unitize())
	return false;

    ON_Interval profile_domain = profile->Domain();
    profile_domain.MakeIncreasing();
    if (!profile_domain.IsIncreasing() ||
	std::fabs(profile_domain.Min() -
	    geometry.full_domains[geometry.profile_direction].Min()) >
	    parameter_tolerance ||
	std::fabs(profile_domain.Max() -
	    geometry.full_domains[geometry.profile_direction].Max()) >
	    parameter_tolerance)
    {
	return false;
    }

    geometry.profile_nurbs_form = profile->GetNurbForm(
	geometry.profile_nurbs);
    return (geometry.profile_nurbs_form == 1 ||
	geometry.profile_nurbs_form == 2) &&
	geometry.profile_nurbs.IsValid();
}


// A clipped spheroid can have just one pole. Require each
// pole-to-equator arc to be a rational quadratic quadrant.
// The middle control is the intersection of the two endpoint
// tangents and its relative weight determines the conic.
static bool
spheroid_quadrants(const ON_Surface *surface, double tolerance,
    SpheroidRevolutionGeometry &geometry)
{
    const ON_RevSurface *rev = ON_RevSurface::Cast(surface);
    if (!rev || !rev->m_curve || rev->m_curve->Degree() != 2 ||
	rev->m_curve->SpanCount() > 2 ||
	!complete_revolution_frame(surface, tolerance, ON_ZERO_TOLERANCE,
	    nullptr, nullptr, geometry))
	return false;

    const ON_NurbsCurve &profile = geometry.profile_nurbs;
    const int count = profile.SpanCount();
    if (profile.Degree() != 2 || (count != 1 && count != 2) ||
	profile.CVCount() != 2 * count + 1 || !profile.IsClamped())
	return false;

    const double tol = geometry.identity_tolerance;
    const ON_Line &axis = rev->m_axis;
    // A single quadrant can run in either direction. On a complete
    // meridian the two quadrants share the equatorial control.
    const int mid = count == 2 || axis.DistanceTo(profile.PointAtStart()) <= tol ? 2 : 0;
    ON_3dPoint equator;
    if (!profile.GetCV(mid, equator))
	return false;
    geometry.center = axis.ClosestPointTo(equator);
    const ON_3dVector radial = equator - geometry.center;
    geometry.radial_radius = radial.Length();
    geometry.profile_tolerance = tol;
    if (!(geometry.radial_radius > tol))
	return false;

    double first_height = 0.0;
    for (int i = 0; i < count; ++i) {
	const int corner = 2 * i + 1;
	const int pole = 2 * corner - mid;
	ON_3dPoint tip, control;
	if (!profile.GetCV(pole, tip) || !profile.GetCV(corner, control) ||
	    !(axis.DistanceTo(tip) <= tol) ||
	    !(control.DistanceTo(tip + radial) <= tol))
	    return false;

	const double height = (tip - geometry.center) * geometry.axis_direction;
	if (!(std::fabs(height) > tol))
	    return false;
	if (!i)
	    first_height = height;
	else if (std::fabs(height + first_height) > tol)
	    return false;

	const double a = profile.Weight(mid);
	const double b = profile.Weight(corner);
	const double c = profile.Weight(pole);
	const double scale = std::max(geometry.radial_radius, std::fabs(height));
	if (!(a > 0.0 && b > 0.0 && c > 0.0) ||
	    !(std::fabs(b / std::sqrt(a * c) - std::sqrt(0.5)) * scale <= tol))
	    return false;
    }
    geometry.axial_radius = std::fabs(first_height);
    if (count == 1)
	geometry.pole_side = first_height > 0.0 ? 1 : -1;
    return true;
}


static bool
spheroid_revolution_geometry(const ON_Surface *surface,
	double intersection_tolerance, double parameter_tolerance,
	const ON_Interval *udomain, const ON_Interval *vdomain,
	SpheroidRevolutionGeometry &geometry)
{
    if (!complete_revolution_frame(surface, intersection_tolerance,
	    parameter_tolerance, udomain, vdomain, geometry))
	return false;
    const ON_RevSurface *revolution = geometry.revolution;
    const ON_Curve *profile = geometry.profile;
    const ON_Interval profile_domain = profile->Domain();
    const ON_3dPoint first = profile->PointAt(profile_domain.Min());
    const ON_3dPoint middle = profile->PointAt(profile_domain.Mid());
    const ON_3dPoint last = profile->PointAt(profile_domain.Max());
    if (!first.IsValid() || !middle.IsValid() || !last.IsValid())
	return false;
    const ON_3dVector first_offset = first - revolution->m_axis.from;
    const ON_3dVector middle_offset = middle - revolution->m_axis.from;
    const ON_3dVector last_offset = last - revolution->m_axis.from;
    const double first_axis = ON_DotProduct(first_offset,
	geometry.axis_direction);
    const double middle_axis = ON_DotProduct(middle_offset,
	geometry.axis_direction);
    const double last_axis = ON_DotProduct(last_offset,
	geometry.axis_direction);
    const double center_axis = 0.5 * (first_axis + last_axis);
    const ON_3dVector first_radial = first_offset -
	first_axis * geometry.axis_direction;
    const ON_3dVector middle_radial = middle_offset -
	middle_axis * geometry.axis_direction;
    const ON_3dVector last_radial = last_offset -
	last_axis * geometry.axis_direction;
    geometry.radial_radius = ON_DotProduct(middle_radial,
	geometry.radial_direction);
    geometry.axial_radius = 0.5 * std::fabs(last_axis - first_axis);
    geometry.center = revolution->m_axis.from +
	center_axis * geometry.axis_direction;
    if (!(geometry.radial_radius > geometry.identity_tolerance) ||
	!(geometry.axial_radius > geometry.identity_tolerance) ||
	first_radial.Length() > geometry.identity_tolerance ||
	last_radial.Length() > geometry.identity_tolerance ||
	std::fabs(middle_axis - center_axis) >
	    geometry.identity_tolerance)
    {
	return false;
    }

    /* Certify that the complete meridian is the positive-radius half of
     * one axis-aligned ellipse.  This deliberately recognizes only the
     * spheroid representation; arbitrary surfaces of revolution continue
     * through the general SSI implementation. */
    static const int profile_sample_count = 32;
    const double radius_scale = std::max(geometry.radial_radius,
	geometry.axial_radius);
    geometry.profile_tolerance = 8.0 * geometry.identity_tolerance;
    for (int sample_index = 0; sample_index <= profile_sample_count;
	 ++sample_index)
    {
	const ON_3dPoint point = profile->PointAt(profile_domain.ParameterAt(
	    (double)sample_index / profile_sample_count));
	if (!point.IsValid())
	    return false;
	const ON_3dVector offset = point - geometry.center;
	const double axis_coordinate = ON_DotProduct(offset,
	    geometry.axis_direction);
	const double radial_coordinate = ON_DotProduct(offset,
	    geometry.radial_direction);
	const double off_meridian = std::fabs(ON_DotProduct(offset,
	    geometry.azimuthal_direction));
	if (radial_coordinate < -geometry.identity_tolerance ||
	    off_meridian > geometry.identity_tolerance)
	{
	    return false;
	}
	const double normalized_radius = std::sqrt(
	    (radial_coordinate * radial_coordinate) /
		(geometry.radial_radius * geometry.radial_radius) +
	    (axis_coordinate * axis_coordinate) /
		(geometry.axial_radius * geometry.axial_radius));
	if (!std::isfinite(normalized_radius) ||
	    std::fabs(normalized_radius - 1.0) * radius_scale >
		geometry.profile_tolerance)
	{
	    return false;
	}
    }

    return true;
}


static BrepSpheroid
spheroid_dimensions(const SpheroidRevolutionGeometry &geometry)
{
    return {geometry.center, geometry.axis_direction, geometry.radial_radius,
	geometry.axial_radius, geometry.profile_tolerance};
}


SpheroidRelation
brep_boolean_spheroid_relation(const ON_Surface *first_surface,
    const ON_Surface *second_surface, double tolerance)
{
    SpheroidRevolutionGeometry first, second;
    if (!spheroid_quadrants(first_surface, tolerance, first) ||
	!spheroid_quadrants(second_surface, tolerance, second))
	return SpheroidRelation::Unresolved;

    BooleanSpheroidBand first_band(spheroid_dimensions(first));
    BooleanSpheroidBand second_band(spheroid_dimensions(second));
    if (boolean_spheroid_pole_contact(first_band, first.profile_nurbs, second_band, second.profile_nurbs))
	return SpheroidRelation::PoleContact;
    if (first_band.Bound(first.profile_nurbs) && second_band.Bound(second.profile_nurbs) &&
	(first_band.Contains(second_band) || second_band.Contains(first_band)))
	return SpheroidRelation::Separated;
    return SpheroidRelation::Unresolved;
}


bool
brep_boolean_complete_spheroid(const ON_Surface *surface, BrepSpheroid *dimensions)
{
    if (!ON_RevSurface::Cast(surface))
	return false;
    SpheroidRevolutionGeometry geometry;
    if (!spheroid_revolution_geometry(surface, INTERSECTION_TOL,
	ON_ZERO_TOLERANCE, NULL, NULL, geometry))
	return false;
    if (dimensions)
	*dimensions = spheroid_dimensions(geometry);
    return true;
}


static bool
meridian_surface_parameter(const RevolutionFrame &geometry,
	const ON_3dPoint &model_point, double rotation_seed,
	double tolerance, ON_2dPoint &parameter)
{
    if (!model_point.IsValid() || !std::isfinite(rotation_seed))
	return false;
    const ON_3dVector axis_offset = model_point -
	geometry.revolution->m_axis.from;
    const double axis_coordinate = ON_DotProduct(axis_offset,
	geometry.axis_direction);
    const ON_3dVector radial = axis_offset -
	axis_coordinate * geometry.axis_direction;
    const double radial_length = radial.Length();
    if (!(radial_length > geometry.identity_tolerance))
	return false;

    double angle = std::atan2(ON_DotProduct(radial,
	geometry.azimuthal_direction), ON_DotProduct(radial,
	geometry.radial_direction));
    while (angle < geometry.angle_domain.Min())
	angle += 2.0 * ON_PI;
    while (angle > geometry.angle_domain.Max())
	angle -= 2.0 * ON_PI;
    double rotation_parameter = geometry.revolution->m_t.ParameterAt(
	geometry.angle_domain.NormalizedParameterAt(angle));
    const double rotation_period =
	geometry.full_domains[geometry.rotation_direction].Length();
    if (!(rotation_period > ON_ZERO_TOLERANCE) ||
	!std::isfinite(rotation_parameter))
    {
	return false;
    }
    rotation_parameter += std::round((rotation_seed -
	rotation_parameter) / rotation_period) * rotation_period;

    const ON_3dPoint profile_point = geometry.revolution->m_axis.from +
	axis_coordinate * geometry.axis_direction +
	radial_length * geometry.radial_direction;
    double nurbs_parameter = geometry.profile_nurbs.Domain().Mid();
    const double projection_tolerance = std::max(tolerance,
	8.0 * geometry.identity_tolerance);
    if (!ON_NurbsCurve_GetClosestPoint(&nurbs_parameter,
	    &geometry.profile_nurbs, profile_point, projection_tolerance,
	    NULL))
    {
	return false;
    }
    double profile_parameter = nurbs_parameter;
    if (geometry.profile_nurbs_form == 2 &&
	!geometry.profile->GetCurveParameterFromNurbFormParameter(
	    nurbs_parameter, &profile_parameter))
    {
	return false;
    }
    if (!parameter_in_domain(profile_parameter,
	    geometry.full_domains[geometry.profile_direction],
	    8.0 * ON_EPSILON * std::max(1.0,
		geometry.full_domains[geometry.profile_direction].Length())))
    {
	return false;
    }

    if (geometry.rotation_direction == 0) {
	parameter = ON_2dPoint(rotation_parameter, profile_parameter);
    } else {
	parameter = ON_2dPoint(profile_parameter, rotation_parameter);
    }
    const ON_3dPoint lifted = geometry.revolution->PointAt(parameter.x,
	parameter.y);
    return lifted.IsValid() &&
	lifted.DistanceTo(model_point) <= tolerance;
}


static bool
append_meridian_parameter_beziers(
	const RevolutionFrame &geometry,
	const ON_Curve &model_curve, double first_parameter,
	double second_parameter, const ON_2dPoint &first_surface_parameter,
	const ON_2dPoint &second_surface_parameter, double tolerance,
	int depth, size_t &segment_count,
	std::vector<std::unique_ptr<ON_Curve> > &segments)
{
    static const int maximum_depth = 20;
    static const size_t maximum_segment_count = 16384;
    const double interval = second_parameter - first_parameter;
    if (!(interval > ON_ZERO_TOLERANCE) || depth > maximum_depth ||
	segment_count >= maximum_segment_count)
    {
	return false;
    }

    const double one_third_parameter = first_parameter + interval / 3.0;
    const double two_thirds_parameter = first_parameter +
	2.0 * interval / 3.0;
    ON_2dPoint one_third_surface_parameter;
    ON_2dPoint two_thirds_surface_parameter;
    const double rotation_one_third = (2.0 / 3.0) *
	first_surface_parameter[geometry.rotation_direction] + (1.0 / 3.0) *
	second_surface_parameter[geometry.rotation_direction];
    const double rotation_two_thirds = (1.0 / 3.0) *
	first_surface_parameter[geometry.rotation_direction] + (2.0 / 3.0) *
	second_surface_parameter[geometry.rotation_direction];
    if (!meridian_surface_parameter(geometry,
	    model_curve.PointAt(one_third_parameter), rotation_one_third,
	    tolerance, one_third_surface_parameter) ||
	!meridian_surface_parameter(geometry,
	    model_curve.PointAt(two_thirds_parameter), rotation_two_thirds,
	    tolerance, two_thirds_surface_parameter))
    {
	return false;
    }

    const ON_3dPoint first(first_surface_parameter.x,
	first_surface_parameter.y, 0.0);
    const ON_3dPoint second(second_surface_parameter.x,
	second_surface_parameter.y, 0.0);
    const ON_3dPoint third_sample(one_third_surface_parameter.x,
	one_third_surface_parameter.y, 0.0);
    const ON_3dPoint two_thirds_sample(two_thirds_surface_parameter.x,
	two_thirds_surface_parameter.y, 0.0);
    const ON_3dPoint first_control(
	(54.0 * third_sample.x - 27.0 * two_thirds_sample.x -
	    15.0 * first.x + 6.0 * second.x) / 18.0,
	(54.0 * third_sample.y - 27.0 * two_thirds_sample.y -
	    15.0 * first.y + 6.0 * second.y) / 18.0,
	0.0);
    const ON_3dPoint second_control(
	(54.0 * two_thirds_sample.x - 27.0 * third_sample.x +
	    6.0 * first.x - 15.0 * second.x) / 18.0,
	(54.0 * two_thirds_sample.y - 27.0 * third_sample.y +
	    6.0 * first.y - 15.0 * second.y) / 18.0,
	0.0);
    ON_3dPointArray controls;
    controls.Append(first);
    controls.Append(first_control);
    controls.Append(second_control);
    controls.Append(second);

    ON_BezierCurve bezier(controls);
    std::unique_ptr<ON_NurbsCurve> candidate_nurbs(ON_NurbsCurve::New());
    std::unique_ptr<ON_Curve> candidate;
    if (bezier.IsValid() && candidate_nurbs &&
	bezier.GetNurbForm(*candidate_nurbs) > 0)
    {
	candidate.reset(candidate_nurbs.release());
    }
    bool accepted = candidate && candidate->ChangeDimension(2) &&
	candidate->SetDomain(first_parameter, second_parameter) &&
	candidate->IsValid();
    static const double validation_fractions[9] = {
	0.0625, 0.125, 0.25, 0.375, 0.5,
	0.625, 0.75, 0.875, 0.9375
    };
    if (accepted) {
	for (int sample_index = 0; sample_index < 9; ++sample_index) {
	    const double parameter = first_parameter +
		validation_fractions[sample_index] * interval;
	    const ON_3dPoint model_point = model_curve.PointAt(parameter);
	    const ON_3dPoint surface_parameter = candidate->PointAt(parameter);
	    const ON_3dPoint lifted = geometry.revolution->PointAt(
		surface_parameter.x, surface_parameter.y);
	    if (!model_point.IsValid() || !surface_parameter.IsValid() ||
		!lifted.IsValid() || lifted.DistanceTo(model_point) >
		    0.5 * tolerance)
	    {
		accepted = false;
		break;
	    }
	}
    }
    if (accepted) {
	segments.push_back(std::move(candidate));
	++segment_count;
	return true;
    }

    if (depth == maximum_depth || segment_count >= maximum_segment_count)
	return false;
    const double middle_parameter = 0.5 * (first_parameter +
	second_parameter);
    const double middle_rotation = 0.5 *
	(first_surface_parameter[geometry.rotation_direction] +
	 second_surface_parameter[geometry.rotation_direction]);
    ON_2dPoint middle_surface_parameter;
    if (!meridian_surface_parameter(geometry,
	    model_curve.PointAt(middle_parameter), middle_rotation, tolerance,
	    middle_surface_parameter))
    {
	return false;
    }
    return append_meridian_parameter_beziers(geometry, model_curve,
	first_parameter, middle_parameter, first_surface_parameter,
	middle_surface_parameter, tolerance, depth + 1, segment_count,
	segments) &&
	append_meridian_parameter_beziers(geometry, model_curve,
	    middle_parameter, second_parameter, middle_surface_parameter,
	    second_surface_parameter, tolerance, depth + 1, segment_count,
	    segments);
}


static ON_Curve *
meridian_parameter_curve(const RevolutionFrame &geometry,
	const ON_Curve &model_curve, double tolerance)
{
    ON_Interval domain = model_curve.Domain();
    domain.MakeIncreasing();
    if (!domain.IsIncreasing())
	return NULL;

    ON_2dPoint first;
    ON_2dPoint middle;
    ON_2dPoint second;
    const double initial_rotation =
	geometry.full_domains[geometry.rotation_direction].Mid();
    // A closed circle contained in one chart must return to its
    // starting longitude. Extrapolating across a wide excursion
    // can instead choose the adjacent period for the last point.
    if (!meridian_surface_parameter(geometry, model_curve.PointAtStart(),
	    initial_rotation, tolerance, first) ||
	!meridian_surface_parameter(geometry,
	    model_curve.PointAt(domain.Mid()),
	    first[geometry.rotation_direction], tolerance, middle) ||
	!meridian_surface_parameter(geometry, model_curve.PointAtEnd(),
	    model_curve.IsClosed() ? first[geometry.rotation_direction] :
		2.0 * middle[geometry.rotation_direction] -
		    first[geometry.rotation_direction], tolerance, second))
    {
	return NULL;
    }
    const double rotation_period =
	geometry.full_domains[geometry.rotation_direction].Length();
    const double rotation_shift = std::round((
	geometry.full_domains[geometry.rotation_direction].Mid() -
	middle[geometry.rotation_direction]) / rotation_period) *
	rotation_period;
    first[geometry.rotation_direction] += rotation_shift;
    middle[geometry.rotation_direction] += rotation_shift;
    second[geometry.rotation_direction] += rotation_shift;

    std::vector<std::unique_ptr<ON_Curve> > segments;
    size_t segment_count = 0;
    if (!append_meridian_parameter_beziers(geometry, model_curve,
	    domain.Min(), domain.Max(), first, second, tolerance, 0,
	    segment_count, segments) || segments.empty())
    {
	return NULL;
    }
    if (segments.size() == 1)
	return segments.front().release();

    std::unique_ptr<ON_PolyCurve> result(new ON_PolyCurve());
    result->Reserve(static_cast<int>(segments.size()));
    for (size_t segment_index = 0; segment_index < segments.size();
	 ++segment_index)
    {
	if (!result->Append(segments[segment_index].release()))
	    return NULL;
    }
    if (!result->IsValid() || result->Domain() != domain)
	return NULL;
    std::unique_ptr<ON_NurbsCurve> joined(ON_NurbsCurve::New());
    if (!joined || result->GetNurbForm(*joined) <= 0 ||
	!joined->IsValid() || joined->Domain() != domain)
    {
	return NULL;
    }
    return joined.release();
}


struct ParallelRevolutionGeometry {
    const ON_Surface *surface;
    const ON_RevSurface *revolution;
    const ON_Curve *profile;
    int profile_direction;
    int rotation_direction;
    ON_Interval domains[2];
    ON_Interval full_domains[2];
    ON_Interval angle_domain;
    ON_3dVector axis_direction;
    ON_3dVector radial_direction;
    ON_3dVector azimuthal_direction;
    double identity_tolerance;
};


static bool
parallel_revolution_geometry(const ON_Surface *surface,
	double intersection_tolerance, double parameter_tolerance,
	const ON_Interval *udomain, const ON_Interval *vdomain,
	ParallelRevolutionGeometry &geometry)
{
    const ON_RevSurface *revolution = ON_RevSurface::Cast(surface);
    const ON_Curve *profile = revolution ? revolution->m_curve : NULL;
    if (revolution == NULL || profile == NULL)
	return false;

    geometry.surface = surface;
    geometry.revolution = revolution;
    geometry.profile = profile;
    geometry.profile_direction = revolution->m_bTransposed ? 0 : 1;
    geometry.rotation_direction = 1 - geometry.profile_direction;
    if (!surface->IsClosed(geometry.rotation_direction))
	return false;

    geometry.domains[0] = udomain ? *udomain : surface->Domain(0);
    geometry.domains[1] = vdomain ? *vdomain : surface->Domain(1);
    geometry.full_domains[0] = surface->Domain(0);
    geometry.full_domains[1] = surface->Domain(1);
    for (int direction = 0; direction < 2; ++direction) {
	geometry.domains[direction].MakeIncreasing();
	geometry.full_domains[direction].MakeIncreasing();
	if (!geometry.domains[direction].IsIncreasing() ||
	    !geometry.full_domains[direction].IsIncreasing() ||
	    std::fabs(geometry.domains[direction].Min() -
		geometry.full_domains[direction].Min()) > parameter_tolerance ||
	    std::fabs(geometry.domains[direction].Max() -
		geometry.full_domains[direction].Max()) > parameter_tolerance)
	{
	    return false;
	}
    }

    ON_Interval profile_domain = profile->Domain();
    profile_domain.MakeIncreasing();
    if (!profile_domain.IsIncreasing() ||
	std::fabs(profile_domain.Min() -
	    geometry.full_domains[geometry.profile_direction].Min()) >
		parameter_tolerance ||
	std::fabs(profile_domain.Max() -
	    geometry.full_domains[geometry.profile_direction].Max()) >
		parameter_tolerance)
    {
	return false;
    }

    geometry.angle_domain = ON_Interval(revolution->m_angle);
    geometry.angle_domain.MakeIncreasing();
    if (!geometry.angle_domain.IsIncreasing() ||
	std::fabs(geometry.angle_domain.Length() - 2.0 * ON_PI) >
	    std::max(parameter_tolerance, 1024.0 * ON_EPSILON))
    {
	return false;
    }

    const ON_BoundingBox bounds = surface->BoundingBox();
    if (!bounds.IsValid())
	return false;
    double coordinate_scale = 1.0;
    for (int coordinate = 0; coordinate < 3; ++coordinate) {
	coordinate_scale = std::max(coordinate_scale,
	    std::fabs(bounds.m_min[coordinate]));
	coordinate_scale = std::max(coordinate_scale,
	    std::fabs(bounds.m_max[coordinate]));
    }
    geometry.identity_tolerance = std::min(intersection_tolerance,
	std::max(ON_ZERO_TOLERANCE,
	    1024.0 * ON_EPSILON * coordinate_scale));
    if (!(geometry.identity_tolerance > 0.0) ||
	!revolution_meridian_frame(*revolution,
	    geometry.identity_tolerance, geometry.axis_direction,
	    geometry.radial_direction))
    {
	return false;
    }
    geometry.azimuthal_direction = ON_CrossProduct(
	geometry.axis_direction, geometry.radial_direction);
    if (!geometry.azimuthal_direction.Unitize())
	return false;

    /* The specialized construction uses the profile parameter as an axial
	 * coordinate.  Restrict it to simple, one-sided, axially monotone
	 * meridians; folded or signed-radius profiles stay on general SSI. */
    static const int certification_sample_count = 64;
    int axial_direction = 0;
    double previous_axis = 0.0;
    for (int sample_index = 0; sample_index <= certification_sample_count;
	 ++sample_index)
    {
	const double parameter = profile_domain.ParameterAt(
	    (double)sample_index / certification_sample_count);
	const ON_3dPoint point = profile->PointAt(parameter);
	if (!point.IsValid())
	    return false;
	const ON_3dVector offset = point - revolution->m_axis.from;
	const double axis_coordinate = ON_DotProduct(offset,
	    geometry.axis_direction);
	const ON_3dVector radial = offset -
	    axis_coordinate * geometry.axis_direction;
	const double signed_radius = ON_DotProduct(radial,
	    geometry.radial_direction);
	const double off_meridian = std::fabs(ON_DotProduct(radial,
	    geometry.azimuthal_direction));
	if (signed_radius < -geometry.identity_tolerance ||
	    off_meridian > geometry.identity_tolerance)
	{
	    return false;
	}
	if (sample_index > 0) {
	    const double delta = axis_coordinate - previous_axis;
	    if (std::fabs(delta) > geometry.identity_tolerance) {
		const int direction = delta > 0.0 ? 1 : -1;
		if (axial_direction != 0 && direction != axial_direction)
		    return false;
		axial_direction = direction;
	    }
	}
	previous_axis = axis_coordinate;
    }
    return axial_direction != 0;
}


struct ParallelRevolutionCircle {
    double profile_parameter;
    double profile_radius;
    double spheroid_radius;
    double line_coordinate;
    double height_squared;
    ON_3dPoint spheroid_axis_point;
    ON_3dPoint profile_axis_point;
};


static bool
parallel_revolution_circle(const SpheroidRevolutionGeometry &spheroid,
	const ParallelRevolutionGeometry &profile_geometry,
	double axis_separation, double profile_parameter,
	ParallelRevolutionCircle &circle)
{
    const ON_3dPoint profile_point =
	profile_geometry.profile->PointAt(profile_parameter);
    if (!profile_point.IsValid() || !(axis_separation > 0.0))
	return false;

    const ON_3dVector profile_axis_offset = profile_point -
	profile_geometry.revolution->m_axis.from;
    const double profile_axis_coordinate = ON_DotProduct(
	profile_axis_offset, profile_geometry.axis_direction);
    const ON_3dVector profile_radial = profile_axis_offset -
	profile_axis_coordinate * profile_geometry.axis_direction;
    const double profile_radius = ON_DotProduct(profile_radial,
	profile_geometry.radial_direction);
    if (!std::isfinite(profile_radius) ||
	profile_radius < -profile_geometry.identity_tolerance)
    {
	return false;
    }

    const double spheroid_axis_coordinate = ON_DotProduct(
	profile_point - spheroid.center, spheroid.axis_direction);
    double normalized_height = spheroid_axis_coordinate /
	spheroid.axial_radius;
    const double normalized_tolerance = spheroid.identity_tolerance /
	spheroid.axial_radius;
    if (normalized_height < -1.0 - normalized_tolerance ||
	normalized_height > 1.0 + normalized_tolerance)
    {
	return false;
    }
    normalized_height = std::max(-1.0,
	std::min(1.0, normalized_height));
    const double spheroid_radius = spheroid.radial_radius * std::sqrt(
	std::max(0.0, 1.0 - normalized_height * normalized_height));

    const ON_3dPoint spheroid_axis_point = spheroid.center +
	spheroid_axis_coordinate * spheroid.axis_direction;
    const double profile_plane_coordinate = ON_DotProduct(
	profile_point - profile_geometry.revolution->m_axis.from,
	spheroid.axis_direction);
    const ON_3dPoint profile_axis_point =
	profile_geometry.revolution->m_axis.from +
	profile_plane_coordinate * spheroid.axis_direction;
    const double line_coordinate = (axis_separation * axis_separation +
	spheroid_radius * spheroid_radius - profile_radius * profile_radius) /
	(2.0 * axis_separation);

    circle.profile_parameter = profile_parameter;
    circle.profile_radius = std::max(0.0, profile_radius);
    circle.spheroid_radius = spheroid_radius;
    circle.line_coordinate = line_coordinate;
    circle.height_squared = spheroid_radius * spheroid_radius -
	line_coordinate * line_coordinate;
    circle.spheroid_axis_point = spheroid_axis_point;
    circle.profile_axis_point = profile_axis_point;
    return std::isfinite(circle.height_squared) &&
	std::isfinite(circle.line_coordinate) &&
	circle.spheroid_axis_point.IsValid() &&
	circle.profile_axis_point.IsValid();
}


static bool
parallel_revolution_profile_parameter(
	const ParallelRevolutionGeometry &geometry,
	const ON_3dPoint &model_point, double profile_parameter,
	double rotation_seed, ON_2dPoint &parameter)
{
    const ON_3dVector offset = model_point - geometry.revolution->m_axis.from;
    const double axis_coordinate = ON_DotProduct(offset,
	geometry.axis_direction);
    ON_3dVector radial = offset -
	axis_coordinate * geometry.axis_direction;
    if (!radial.Unitize())
	return false;

    double angle = std::atan2(ON_DotProduct(radial,
	geometry.azimuthal_direction), ON_DotProduct(radial,
	geometry.radial_direction));
    while (angle < geometry.angle_domain.Min())
	angle += 2.0 * ON_PI;
    while (angle > geometry.angle_domain.Max())
	angle -= 2.0 * ON_PI;
    double rotation_parameter = geometry.revolution->m_t.ParameterAt(
	geometry.angle_domain.NormalizedParameterAt(angle));
    const double period =
	geometry.full_domains[geometry.rotation_direction].Length();
    if (!(period > ON_ZERO_TOLERANCE) ||
	!std::isfinite(rotation_parameter))
    {
	return false;
    }
    rotation_parameter += std::round((rotation_seed - rotation_parameter) /
	period) * period;

    if (geometry.rotation_direction == 0) {
	parameter = ON_2dPoint(rotation_parameter, profile_parameter);
    } else {
	parameter = ON_2dPoint(profile_parameter, rotation_parameter);
    }
    return parameter.IsValid();
}


struct ParallelRevolutionSample {
    double parameter;
    ON_3dPoint model_point;
    ON_2dPoint spheroid_parameter;
    ON_2dPoint profile_parameter;
};


static ON_3dPoint
periodic_surface_point(const ON_Surface *surface, ON_2dPoint parameter,
	int rotation_direction, const ON_Interval &rotation_domain)
{
    const double period = rotation_domain.Length();
    if (surface == NULL || !(period > ON_ZERO_TOLERANCE))
	return ON_3dPoint::UnsetPoint;
    while (parameter[rotation_direction] < rotation_domain.Min())
	parameter[rotation_direction] += period;
    while (parameter[rotation_direction] > rotation_domain.Max())
	parameter[rotation_direction] -= period;
    return surface->PointAt(parameter.x, parameter.y);
}


static bool
parallel_revolution_sample(
	const SpheroidRevolutionGeometry &spheroid,
	const ParallelRevolutionGeometry &profile_geometry,
	double axis_separation, const ON_3dVector &line_direction,
	const ON_3dVector &transverse_direction, double tangent_parameter,
	double boundary_parameter, double curve_parameter,
	double spheroid_rotation_seed, double profile_rotation_seed,
	double tolerance, ParallelRevolutionSample &sample)
{
    const double profile_parameter = tangent_parameter +
	curve_parameter * curve_parameter *
	(boundary_parameter - tangent_parameter);
    ParallelRevolutionCircle circle;
    if (!parallel_revolution_circle(spheroid, profile_geometry,
	    axis_separation, profile_parameter, circle))
    {
	return false;
    }

    double height_squared = circle.height_squared;
    const double squared_tolerance = tolerance * tolerance;
    if (std::fabs(curve_parameter) <= 64.0 * ON_EPSILON) {
	height_squared = 0.0;
    } else if (height_squared < -squared_tolerance) {
	return false;
    }
    const double height = std::sqrt(std::max(0.0, height_squared));
    const double signed_height = curve_parameter < 0.0 ? height : -height;
    const ON_3dPoint model_point = circle.spheroid_axis_point +
	circle.line_coordinate * line_direction +
	signed_height * transverse_direction;
    if (!model_point.IsValid())
	return false;

    ON_2dPoint spheroid_parameter;
    ON_2dPoint revolution_parameter;
    if (!meridian_surface_parameter(spheroid, model_point,
	    spheroid_rotation_seed, tolerance, spheroid_parameter) ||
	!parallel_revolution_profile_parameter(profile_geometry, model_point,
	    profile_parameter, profile_rotation_seed, revolution_parameter))
    {
	return false;
    }

    const ON_3dPoint spheroid_lift = periodic_surface_point(
	spheroid.revolution, spheroid_parameter, spheroid.rotation_direction,
	spheroid.full_domains[spheroid.rotation_direction]);
    const ON_3dPoint profile_lift = periodic_surface_point(
	profile_geometry.surface, revolution_parameter,
	profile_geometry.rotation_direction,
	profile_geometry.full_domains[profile_geometry.rotation_direction]);
    if (!spheroid_lift.IsValid() || !profile_lift.IsValid() ||
	spheroid_lift.DistanceTo(model_point) > tolerance ||
	profile_lift.DistanceTo(model_point) > tolerance)
    {
	return false;
    }

    sample.parameter = curve_parameter;
    sample.model_point = model_point;
    sample.spheroid_parameter = spheroid_parameter;
    sample.profile_parameter = revolution_parameter;
    return true;
}


static double
parallel_revolution_interval_error(
	const SpheroidRevolutionGeometry &spheroid,
	const ParallelRevolutionGeometry &profile_geometry,
	const ParallelRevolutionSample &first,
	const ParallelRevolutionSample &middle,
	const ParallelRevolutionSample &second)
{
    const ON_3dPoint model_linear(
	0.5 * (first.model_point.x + second.model_point.x),
	0.5 * (first.model_point.y + second.model_point.y),
	0.5 * (first.model_point.z + second.model_point.z));
    const ON_2dPoint spheroid_linear(
	0.5 * (first.spheroid_parameter.x + second.spheroid_parameter.x),
	0.5 * (first.spheroid_parameter.y + second.spheroid_parameter.y));
    const ON_2dPoint profile_linear(
	0.5 * (first.profile_parameter.x + second.profile_parameter.x),
	0.5 * (first.profile_parameter.y + second.profile_parameter.y));
    const ON_3dPoint spheroid_lift = periodic_surface_point(
	spheroid.revolution, spheroid_linear, spheroid.rotation_direction,
	spheroid.full_domains[spheroid.rotation_direction]);
    const ON_3dPoint profile_lift = periodic_surface_point(
	profile_geometry.surface, profile_linear,
	profile_geometry.rotation_direction,
	profile_geometry.full_domains[profile_geometry.rotation_direction]);
    if (!model_linear.IsValid() || !spheroid_lift.IsValid() ||
	!profile_lift.IsValid())
    {
	return DBL_MAX;
    }
    return std::max(model_linear.DistanceTo(middle.model_point),
	std::max(spheroid_lift.DistanceTo(middle.model_point),
	    profile_lift.DistanceTo(middle.model_point)));
}


static bool
append_adaptive_parallel_revolution_interval(
	const SpheroidRevolutionGeometry &spheroid,
	const ParallelRevolutionGeometry &profile_geometry,
	double axis_separation, const ON_3dVector &line_direction,
	const ON_3dVector &transverse_direction, double tangent_parameter,
	double boundary_parameter, const ParallelRevolutionSample &first,
	const ParallelRevolutionSample &second, double tolerance, int depth,
	size_t &sample_count, std::vector<ParallelRevolutionSample> &samples)
{
    static const int maximum_depth = 20;
    static const size_t maximum_sample_count = 32769;
    if (depth > maximum_depth || sample_count >= maximum_sample_count)
	return false;

    const double middle_parameter = 0.5 *
	(first.parameter + second.parameter);
    ParallelRevolutionSample middle;
    if (!parallel_revolution_sample(spheroid, profile_geometry,
	    axis_separation, line_direction, transverse_direction,
	    tangent_parameter, boundary_parameter, middle_parameter,
	    0.5 * (first.spheroid_parameter[spheroid.rotation_direction] +
		second.spheroid_parameter[spheroid.rotation_direction]),
	    0.5 * (first.profile_parameter[
		profile_geometry.rotation_direction] +
		second.profile_parameter[
		profile_geometry.rotation_direction]),
	    tolerance, middle))
    {
	return false;
    }

    const double error = parallel_revolution_interval_error(spheroid,
	profile_geometry, first, middle, second);
    if (error <= 0.25 * tolerance) {
	samples.push_back(second);
	++sample_count;
	return true;
    }
    if (depth == maximum_depth || sample_count + 2 > maximum_sample_count)
	return false;
    return append_adaptive_parallel_revolution_interval(spheroid,
	profile_geometry, axis_separation, line_direction,
	transverse_direction, tangent_parameter, boundary_parameter, first,
	middle, tolerance, depth + 1, sample_count, samples) &&
	append_adaptive_parallel_revolution_interval(spheroid,
	    profile_geometry, axis_separation, line_direction,
	    transverse_direction, tangent_parameter, boundary_parameter,
	    middle, second, tolerance, depth + 1, sample_count, samples);
}


static bool
parallel_revolution_seam_sample(
	const SpheroidRevolutionGeometry &spheroid,
	const ParallelRevolutionGeometry &profile_geometry,
	double axis_separation, const ON_3dVector &line_direction,
	const ON_3dVector &transverse_direction, double tangent_parameter,
	double boundary_parameter, const ParallelRevolutionSample &first,
	const ParallelRevolutionSample &second, bool spheroid_seam,
	double seam_parameter, double parameter_tolerance, double tolerance,
	ParallelRevolutionSample &root)
{
    const int direction = spheroid_seam ? spheroid.rotation_direction :
	profile_geometry.rotation_direction;
    double first_value = spheroid_seam ?
	first.spheroid_parameter[direction] : first.profile_parameter[direction];
    double second_value = spheroid_seam ?
	second.spheroid_parameter[direction] : second.profile_parameter[direction];
    if ((first_value - seam_parameter) * (second_value - seam_parameter) >
	0.0)
    {
	return false;
    }

    ParallelRevolutionSample lower(first);
    ParallelRevolutionSample upper(second);
    for (int iteration = 0; iteration < 80; ++iteration) {
	const double middle_parameter = 0.5 *
	    (lower.parameter + upper.parameter);
	ParallelRevolutionSample middle;
	if (!parallel_revolution_sample(spheroid, profile_geometry,
		axis_separation, line_direction, transverse_direction,
		tangent_parameter, boundary_parameter, middle_parameter,
		0.5 * (lower.spheroid_parameter[
		    spheroid.rotation_direction] +
		    upper.spheroid_parameter[spheroid.rotation_direction]),
		0.5 * (lower.profile_parameter[
		    profile_geometry.rotation_direction] +
		    upper.profile_parameter[
		    profile_geometry.rotation_direction]),
		tolerance, middle))
	{
	    return false;
	}
	const double middle_value = spheroid_seam ?
	    middle.spheroid_parameter[direction] :
	    middle.profile_parameter[direction];
	root = middle;
	if (std::fabs(middle_value - seam_parameter) <=
		0.01 * parameter_tolerance ||
	    upper.parameter - lower.parameter <=
		128.0 * ON_EPSILON)
	{
	    break;
	}
	if ((first_value - seam_parameter) *
	    (middle_value - seam_parameter) <= 0.0)
	{
	    upper = middle;
	    second_value = middle_value;
	} else {
	    lower = middle;
	    first_value = middle_value;
	}
    }
    if (spheroid_seam) {
	root.spheroid_parameter[direction] = seam_parameter;
    } else {
	root.profile_parameter[direction] = seam_parameter;
    }
    return root.model_point.IsValid();
}


static bool
normalize_parallel_revolution_parameters(
	std::vector<ParallelRevolutionSample> &samples, bool spheroid_parameters,
	int rotation_direction, const ON_Interval &rotation_domain,
	double parameter_tolerance)
{
    if (samples.empty() || !rotation_domain.IsIncreasing())
	return false;
    const double period = rotation_domain.Length();
    if (!(period > ON_ZERO_TOLERANCE))
	return false;

    const ON_2dPoint &first_parameter = spheroid_parameters ?
	samples.front().spheroid_parameter : samples.front().profile_parameter;
    const ON_2dPoint &last_parameter = spheroid_parameters ?
	samples.back().spheroid_parameter : samples.back().profile_parameter;
    const double middle_rotation = 0.5 *
	(first_parameter[rotation_direction] +
	 last_parameter[rotation_direction]);
    const double shift = std::round((rotation_domain.Mid() -
	middle_rotation) / period) * period;
    for (ParallelRevolutionSample &sample : samples) {
	ON_2dPoint &parameter = spheroid_parameters ?
	    sample.spheroid_parameter : sample.profile_parameter;
	parameter[rotation_direction] += shift;
	if (std::fabs(parameter[rotation_direction] -
		rotation_domain.Min()) <= parameter_tolerance)
	{
	    parameter[rotation_direction] = rotation_domain.Min();
	}
	if (std::fabs(parameter[rotation_direction] -
		rotation_domain.Max()) <= parameter_tolerance)
	{
	    parameter[rotation_direction] = rotation_domain.Max();
	}
	if (parameter[rotation_direction] < rotation_domain.Min() -
		parameter_tolerance ||
	    parameter[rotation_direction] > rotation_domain.Max() +
		parameter_tolerance)
	{
	    if (DEBUG_BREP_INTERSECT)
		bu_log("parallel revolution normalization rejected %s %.17g in %.17g %.17g, shift %.17g midpoint %.17g tolerance %.17g\n",
		    spheroid_parameters ? "spheroid" : "profile",
		    parameter[rotation_direction], rotation_domain.Min(),
		    rotation_domain.Max(), shift,
		    middle_rotation + shift, parameter_tolerance);
	    return false;
	}
    }
    return true;
}


struct SectionCurveSegment {
    std::unique_ptr<ON_Curve> model_curve;
    std::unique_ptr<ON_Curve> first_curve;
    std::unique_ptr<ON_Curve> second_curve;
};


static ON_Curve *
section_cubic_curve(const ON_3dPoint &first,
	const ON_3dPoint &one_third, const ON_3dPoint &two_thirds,
	const ON_3dPoint &second, const ON_Interval &domain, int dimension)
{
    const ON_3dPoint first_control(
	(54.0 * one_third.x - 27.0 * two_thirds.x - 15.0 * first.x +
	    6.0 * second.x) / 18.0,
	(54.0 * one_third.y - 27.0 * two_thirds.y - 15.0 * first.y +
	    6.0 * second.y) / 18.0,
	(54.0 * one_third.z - 27.0 * two_thirds.z - 15.0 * first.z +
	    6.0 * second.z) / 18.0);
    const ON_3dPoint second_control(
	(54.0 * two_thirds.x - 27.0 * one_third.x + 6.0 * first.x -
	    15.0 * second.x) / 18.0,
	(54.0 * two_thirds.y - 27.0 * one_third.y + 6.0 * first.y -
	    15.0 * second.y) / 18.0,
	(54.0 * two_thirds.z - 27.0 * one_third.z + 6.0 * first.z -
	    15.0 * second.z) / 18.0);
    ON_3dPointArray controls;
    controls.Append(first);
    controls.Append(first_control);
    controls.Append(second_control);
    controls.Append(second);
    ON_BezierCurve bezier(controls);
    std::unique_ptr<ON_NurbsCurve> curve(ON_NurbsCurve::New());
    if (!bezier.IsValid() || !curve || bezier.GetNurbForm(*curve) <= 0 ||
	!curve->ChangeDimension(dimension) ||
	!curve->SetDomain(domain.Min(), domain.Max()) || !curve->IsValid())
    {
	return NULL;
    }
    return curve.release();
}


static bool
append_parallel_revolution_cubic_segments(
	const SpheroidRevolutionGeometry &spheroid,
	const ParallelRevolutionGeometry &profile_geometry,
	double axis_separation, const ON_3dVector &line_direction,
	const ON_3dVector &transverse_direction, double tangent_parameter,
	double boundary_parameter, const ParallelRevolutionSample &first,
	const ParallelRevolutionSample &second, double tolerance, int depth,
	size_t &segment_count,
	std::vector<SectionCurveSegment> &segments)
{
    static const int maximum_depth = 18;
    static const size_t maximum_segment_count = 4096;
    const ON_Interval domain(first.parameter, second.parameter);
    if (!domain.IsIncreasing() || depth > maximum_depth ||
	segment_count >= maximum_segment_count)
    {
	return false;
    }

    ParallelRevolutionSample one_third;
    ParallelRevolutionSample two_thirds;
    const double one_third_parameter = first.parameter +
	domain.Length() / 3.0;
    const double two_thirds_parameter = first.parameter +
	2.0 * domain.Length() / 3.0;
    const double spheroid_first_rotation =
	first.spheroid_parameter[spheroid.rotation_direction];
    const double spheroid_second_rotation =
	second.spheroid_parameter[spheroid.rotation_direction];
    const double profile_first_rotation =
	first.profile_parameter[profile_geometry.rotation_direction];
    const double profile_second_rotation =
	second.profile_parameter[profile_geometry.rotation_direction];
    if (!parallel_revolution_sample(spheroid, profile_geometry,
	    axis_separation, line_direction, transverse_direction,
	    tangent_parameter, boundary_parameter, one_third_parameter,
	    (2.0 * spheroid_first_rotation + spheroid_second_rotation) / 3.0,
	    (2.0 * profile_first_rotation + profile_second_rotation) / 3.0,
	    tolerance, one_third) ||
	!parallel_revolution_sample(spheroid, profile_geometry,
	    axis_separation, line_direction, transverse_direction,
	    tangent_parameter, boundary_parameter, two_thirds_parameter,
	    (spheroid_first_rotation + 2.0 * spheroid_second_rotation) / 3.0,
	    (profile_first_rotation + 2.0 * profile_second_rotation) / 3.0,
	    tolerance, two_thirds))
    {
	return false;
    }

    const ON_3dPoint first_spheroid(first.spheroid_parameter.x,
	first.spheroid_parameter.y, 0.0);
    const ON_3dPoint one_third_spheroid(one_third.spheroid_parameter.x,
	one_third.spheroid_parameter.y, 0.0);
    const ON_3dPoint two_thirds_spheroid(two_thirds.spheroid_parameter.x,
	two_thirds.spheroid_parameter.y, 0.0);
    const ON_3dPoint second_spheroid(second.spheroid_parameter.x,
	second.spheroid_parameter.y, 0.0);
    const ON_3dPoint first_profile(first.profile_parameter.x,
	first.profile_parameter.y, 0.0);
    const ON_3dPoint one_third_profile(one_third.profile_parameter.x,
	one_third.profile_parameter.y, 0.0);
    const ON_3dPoint two_thirds_profile(two_thirds.profile_parameter.x,
	two_thirds.profile_parameter.y, 0.0);
    const ON_3dPoint second_profile(second.profile_parameter.x,
	second.profile_parameter.y, 0.0);

    SectionCurveSegment candidate;
    candidate.model_curve.reset(section_cubic_curve(
	first.model_point, one_third.model_point, two_thirds.model_point,
	second.model_point, domain, 3));
    candidate.first_curve.reset(section_cubic_curve(
	first_spheroid, one_third_spheroid, two_thirds_spheroid,
	second_spheroid, domain, 2));
    candidate.second_curve.reset(section_cubic_curve(
	first_profile, one_third_profile, two_thirds_profile,
	second_profile, domain, 2));

    bool accepted = candidate.model_curve && candidate.first_curve &&
	candidate.second_curve;
    static const double validation_fractions[9] = {
	0.0625, 0.125, 0.25, 0.375, 0.5,
	0.625, 0.75, 0.875, 0.9375
    };
    if (accepted) {
	for (int sample_index = 0; sample_index < 9; ++sample_index) {
	    const double parameter = domain.ParameterAt(
		validation_fractions[sample_index]);
	    const ON_3dPoint candidate_model =
		candidate.model_curve->PointAt(parameter);
	    const ON_3dPoint candidate_spheroid =
		candidate.first_curve->PointAt(parameter);
	    const ON_3dPoint candidate_profile =
		candidate.second_curve->PointAt(parameter);
	    ParallelRevolutionSample exact;
	    if (!candidate_model.IsValid() || !candidate_spheroid.IsValid() ||
		!candidate_profile.IsValid() ||
		!parallel_revolution_sample(spheroid, profile_geometry,
		    axis_separation, line_direction, transverse_direction,
		    tangent_parameter, boundary_parameter, parameter,
		    candidate_spheroid[spheroid.rotation_direction],
		    candidate_profile[profile_geometry.rotation_direction],
		    tolerance, exact))
	    {
		accepted = false;
		break;
	    }
	    const ON_3dPoint spheroid_lift = periodic_surface_point(
		spheroid.revolution,
		ON_2dPoint(candidate_spheroid.x, candidate_spheroid.y),
		spheroid.rotation_direction,
		spheroid.full_domains[spheroid.rotation_direction]);
	    const ON_3dPoint profile_lift = periodic_surface_point(
		profile_geometry.surface,
		ON_2dPoint(candidate_profile.x, candidate_profile.y),
		profile_geometry.rotation_direction,
		profile_geometry.full_domains[
		    profile_geometry.rotation_direction]);
	    if (!spheroid_lift.IsValid() || !profile_lift.IsValid() ||
		candidate_model.DistanceTo(exact.model_point) >
		    0.25 * tolerance ||
		spheroid_lift.DistanceTo(exact.model_point) >
		    0.5 * tolerance ||
		profile_lift.DistanceTo(exact.model_point) >
		    0.5 * tolerance)
	    {
		accepted = false;
		break;
	    }
	}
    }
    if (accepted) {
	segments.push_back(std::move(candidate));
	++segment_count;
	return true;
    }

    if (depth == maximum_depth || segment_count >= maximum_segment_count)
	return false;
    ParallelRevolutionSample middle;
    if (!parallel_revolution_sample(spheroid, profile_geometry,
	    axis_separation, line_direction, transverse_direction,
	    tangent_parameter, boundary_parameter, domain.Mid(),
	    0.5 * (spheroid_first_rotation + spheroid_second_rotation),
	    0.5 * (profile_first_rotation + profile_second_rotation),
	    tolerance, middle))
    {
	return false;
    }
    return append_parallel_revolution_cubic_segments(spheroid,
	profile_geometry, axis_separation, line_direction,
	transverse_direction, tangent_parameter, boundary_parameter, first,
	middle, tolerance, depth + 1, segment_count, segments) &&
	append_parallel_revolution_cubic_segments(spheroid, profile_geometry,
	    axis_separation, line_direction, transverse_direction,
	    tangent_parameter, boundary_parameter, middle, second, tolerance,
	    depth + 1, segment_count, segments);
}


// Join the same spans on all three curves. A reparameterization
// of just one curve would move a clipping point off the section.
static bool
join_section_segments(std::vector<SectionCurveSegment> &segments,
    std::unique_ptr<ON_Curve> &model, std::unique_ptr<ON_Curve> &first,
    std::unique_ptr<ON_Curve> &second)
{
    if (segments.empty())
	return false;
    const auto join = [&](std::unique_ptr<ON_Curve> SectionCurveSegment::*member,
	    std::unique_ptr<ON_Curve> &result) {
	if (segments.size() == 1) {
	    result = std::move(segments.front().*member);
	    return result != nullptr;
	}
	ON_PolyCurve chain;
	chain.Reserve(static_cast<int>(segments.size()));
	for (auto &segment : segments) {
	    auto &curve = segment.*member;
	    if (!curve || !chain.Append(curve.get()))
		return false;
	    curve.release();
	}
	std::unique_ptr<ON_NurbsCurve> joined(ON_NurbsCurve::New());
	if (!chain.IsValid() || !joined || chain.GetNurbForm(*joined) <= 0 ||
	    !joined->IsValid() || joined->Domain() != chain.Domain())
	    return false;
	result = std::move(joined);
	return true;
    };
    return join(&SectionCurveSegment::model_curve, model) &&
	join(&SectionCurveSegment::first_curve, first) &&
	join(&SectionCurveSegment::second_curve, second);
}


// One closed section of a ring torus, split into two branches by
// the meridian nearest the cutting plane.
struct TorusOval {
    double profile_turns = 1.0;
    ON_3dPoint center;
    ON_3dVector radial;
    ON_3dVector lateral;
    double major;
    double minor;
    double distance;
    double transverse;
    double axial;
    double tilt;
    double depth = 0.0;
    double half_sine;
    double profile_start;
    double profile_sign;
    double rotation_start;
    ON_2dPoint midpoint_turns;
};


struct ParallelPlanarTorusGeometry {
    const ON_Surface *plane_surface;
    const ON_Surface *revolution_surface;
    const ON_RevSurface *revolution;
    const ON_Curve *profile;
    AffinePlanarSurface plane_mapping;
    ON_Plane plane;
    int profile_direction;
    int rotation_direction;
    ON_Interval domains[2];
    ON_Interval full_domains[2];
    ON_Interval angle_domain;
    ON_3dVector axis_direction;
    ON_3dVector radial_direction;
    ON_3dVector azimuthal_direction;
    ON_3dVector plane_normal;
    ON_3dVector plane_direction;
    double plane_distance;
    double identity_tolerance;
    TorusOval oval;
};


struct ParallelPlanarTorusSample {
    double parameter;
    ON_3dPoint model_point;
    ON_2dPoint plane_parameter;
    ON_2dPoint revolution_parameter;
};


// Write the plane as c*x + s*z = d in coordinates about the torus
// axis, with c >= 0 and d >= 0. For profile angle a and radius rho,
// c*(rho - x) = c*R - d + r*cos(a - tilt). A single oval occurs
// when this factor changes sign and c*(rho + x) stays positive.
// Substituting sin((a - tilt)/2) = half_sine * sin(t) makes the
// first factor depth*cos(t)^2. This avoids a singular derivative
// and loss of precision at both ends of a shallow cut.
static bool
prepare_torus_oval(ParallelPlanarTorusGeometry &g, const ON_Arc &profile,
    double major, std::array<std::vector<double>, 2> &branches)
{
    // The inverse angular map below requires a linear angle parameter.
    if (!ON_ArcCurve::Cast(g.profile))
	return false;
    TorusOval &oval = g.oval;
    oval.major = major;
    oval.minor = profile.Radius();
    oval.center = profile.Center() - major * g.radial_direction;
    oval.distance = -g.plane.DistanceTo(oval.center);
    ON_3dVector normal = g.plane_normal;
    if (oval.distance < 0.0) {
	oval.distance = -oval.distance;
	normal = -normal;
    }
    oval.axial = ON_DotProduct(normal, g.axis_direction);
    oval.radial = normal - oval.axial * g.axis_direction;
    oval.transverse = oval.radial.Length();
    const double projected_radius = oval.transverse * major;
    oval.depth = projected_radius + oval.minor - oval.distance;
    if (!oval.radial.Unitize() || !(oval.depth > g.identity_tolerance) ||
	oval.depth >= 2.0 * oval.minor - g.identity_tolerance ||
	projected_radius + oval.distance - oval.minor <= g.identity_tolerance)
	return false;

    oval.lateral = ON_CrossProduct(g.axis_direction, oval.radial);
    oval.tilt = std::atan2(oval.axial, oval.transverse);
    oval.half_sine = std::sqrt(oval.depth / (2.0 * oval.minor));
    const ON_3dVector start = g.profile->PointAtStart() - profile.Center();
    oval.profile_start = std::atan2(ON_DotProduct(start, g.axis_direction),
	ON_DotProduct(start, g.radial_direction));
    const ON_3dVector tangent = std::cos(oval.profile_start) * g.axis_direction -
	std::sin(oval.profile_start) * g.radial_direction;
    oval.profile_sign = ON_DotProduct(tangent,
	g.profile->TangentAt(g.profile->Domain().Min())) > 0.0 ? 1.0 : -1.0;
    oval.rotation_start = std::atan2(ON_DotProduct(oval.radial, g.azimuthal_direction),
	ON_DotProduct(oval.radial, g.radial_direction)) - g.angle_domain.Min();

    // Split at both periodic seams. The rotation seam is a meridian
    // circle, so substituting its radial direction in the plane
    // equation gives at most two additional profile angles.
    const double half_pi = 0.5 * ON_PI;
    const auto split = [&](std::vector<double> &spans, double angle) {
	const double delta = std::remainder(angle - oval.tilt, 2.0 * ON_PI);
	const double sine = std::sin(0.5 * delta) / oval.half_sine;
	if (std::fabs(sine) >= 1.0 - ON_EPSILON)
	    return;
	const double t = std::asin(sine);
	for (double existing : spans) {
	    if (ON_NearZero(t - existing))
		return;
	}
	spans.push_back(t);
    };
    branches[0] = {-half_pi, half_pi};
    split(branches[0], oval.profile_start);
    // A previous cut can leave an arc. Both ends bound the
    // surviving spans, whose parameters cover only part of a turn.
    if (!profile.IsCircle()) {
	oval.profile_turns = profile.AngleRadians() / (2.0 * ON_PI);
	split(branches[0], oval.profile_start + oval.profile_sign * profile.AngleRadians());
    }
    branches[1] = branches[0];
    const double side = -std::sin(oval.rotation_start);
    const double projection = oval.transverse * std::cos(oval.rotation_start);
    const double amplitude = oval.minor * std::hypot(projection, oval.axial);
    const double offset = oval.distance - major * projection;
    if (!ON_NearZero(side) && amplitude > g.identity_tolerance && std::fabs(offset) <= amplitude) {
	auto &spans = branches[side > 0.0 ? 0 : 1];
	const double phase = std::atan2(oval.axial, projection);
	const double angle = std::acos(offset / amplitude);
	split(spans, phase + angle);
	split(spans, phase - angle);
    }
    for (auto &spans : branches)
	std::sort(spans.begin(), spans.end());
    return true;
}


static ON_2dPoint
torus_oval_point(const ParallelPlanarTorusGeometry &g, int branch,
    double t, ON_3dPoint &model)
{
    const TorusOval &oval = g.oval;
    const double angle = oval.tilt + 2.0 * std::asin(oval.half_sine * std::sin(t));
    const double z = oval.minor * std::sin(angle);
    const double radius = oval.major + oval.minor * std::cos(angle);
    const double x = (oval.distance - z * oval.axial) / oval.transverse;
    const double height = std::cos(t) *
	std::sqrt(oval.depth * (radius + x) / oval.transverse);
    const double y = branch == 0 ? height : -height;
    model = oval.center + x * oval.radial + y * oval.lateral + z * g.axis_direction;

    // Keep the angles continuous across each span. Its midpoint
    // determines which side of a seam each endpoint belongs to.
    ON_2dPoint turns;
    turns[g.profile_direction] = oval.profile_sign * (angle - oval.profile_start) / (2.0 * ON_PI);
    turns[g.rotation_direction] = (oval.rotation_start + std::atan2(y, x)) / (2.0 * ON_PI);
    return turns;
}


static bool
torus_profile_point(const ParallelPlanarTorusGeometry &geometry,
    int branch, double profile_parameter, ON_3dPoint &model_point,
    ON_2dPoint &revolution_parameter)
{
    const ON_3dPoint profile_point = geometry.profile->PointAt(
	profile_parameter);
    if (!profile_point.IsValid())
	return false;

    const ON_3dVector profile_offset = profile_point -
	geometry.revolution->m_axis.from;
    const double axis_coordinate = ON_DotProduct(profile_offset,
	geometry.axis_direction);
    const ON_3dVector profile_radial = profile_offset -
	axis_coordinate * geometry.axis_direction;
    const double radius = ON_DotProduct(profile_radial,
	geometry.radial_direction);
    const double off_meridian = std::fabs(ON_DotProduct(profile_radial,
	geometry.azimuthal_direction));
    const double squared_height = radius * radius -
	geometry.plane_distance * geometry.plane_distance;
    if (!std::isfinite(axis_coordinate) || !std::isfinite(radius) ||
	off_meridian > geometry.identity_tolerance ||
	!(squared_height > 0.0))
    {
	return false;
    }

    const ON_3dPoint axis_point = geometry.revolution->m_axis.from +
	axis_coordinate * geometry.axis_direction;
    const double height = std::sqrt(squared_height);
    model_point = axis_point -
	geometry.plane_distance * geometry.plane_normal +
	(branch == 0 ? height : -height) * geometry.plane_direction;
    ON_3dVector model_radial = model_point - axis_point;
    if (!model_point.IsValid() || !model_radial.Unitize())
	return false;

    double angle = std::atan2(ON_DotProduct(model_radial,
	geometry.azimuthal_direction), ON_DotProduct(model_radial,
	geometry.radial_direction));
    while (angle < geometry.angle_domain.Min())
	angle += 2.0 * ON_PI;
    while (angle >= geometry.angle_domain.Max())
	angle -= 2.0 * ON_PI;
    const double rotation_parameter = geometry.revolution->m_t.ParameterAt(
	geometry.angle_domain.NormalizedParameterAt(angle));
    if (geometry.rotation_direction == 0) {
	revolution_parameter = ON_2dPoint(rotation_parameter,
	    profile_parameter);
    } else {
	revolution_parameter = ON_2dPoint(profile_parameter,
	    rotation_parameter);
    }
    return std::isfinite(rotation_parameter);
}


static bool
parallel_planar_torus_sample(const ParallelPlanarTorusGeometry &geometry,
	int branch, double parameter,
	ParallelPlanarTorusSample &sample)
{
    ON_3dPoint model_point;
    ON_2dPoint revolution_parameter;
    if (geometry.oval.depth > 0.0) {
	const ON_2dPoint turns = torus_oval_point(geometry, branch, parameter, model_point);
	if (!turns.IsValid())
	    return false;
	for (int dir = 0; dir < 2; ++dir) {
	    double t = turns[dir] - std::floor(geometry.oval.midpoint_turns[dir]);
	    if (dir == geometry.profile_direction)
		t /= geometry.oval.profile_turns;
	    if (t < -ON_ZERO_TOLERANCE || t > 1.0 + ON_ZERO_TOLERANCE)
		return false;
	    revolution_parameter[dir] = geometry.full_domains[dir].ParameterAt(
		std::max(0.0, std::min(1.0, t)));
	}
    } else if (!torus_profile_point(geometry, branch, parameter,
	    model_point, revolution_parameter)) {
	return false;
    }
    ON_2dPoint plane_parameter;
    if (!model_point.IsValid() ||
	!revolution_parameter.IsValid() ||
	!geometry.plane_mapping.ParametersAt(model_point, plane_parameter))
    {
	return false;
    }

    const ON_3dPoint revolution_lift = periodic_surface_point(
	geometry.revolution_surface, revolution_parameter,
	geometry.rotation_direction,
	geometry.full_domains[geometry.rotation_direction]);
    const ON_3dPoint plane_lift = geometry.plane_surface->PointAt(
	plane_parameter.x, plane_parameter.y);
    if (!revolution_lift.IsValid() || !plane_lift.IsValid() ||
	revolution_lift.DistanceTo(model_point) > geometry.identity_tolerance ||
	plane_lift.DistanceTo(model_point) > geometry.identity_tolerance)
    {
	return false;
    }

    sample.parameter = parameter;
    sample.model_point = model_point;
    sample.plane_parameter = plane_parameter;
    sample.revolution_parameter = revolution_parameter;
    return true;
}


static bool
append_parallel_planar_torus_cubic_segments(
	const ParallelPlanarTorusGeometry &geometry, int branch,
	const ParallelPlanarTorusSample &first,
	const ParallelPlanarTorusSample &second, double tolerance, int depth,
	size_t &segment_count,
	std::vector<SectionCurveSegment> &segments)
{
    static const int maximum_depth = 18;
    static const size_t maximum_segment_count = 4096;
    const ON_Interval domain(first.parameter, second.parameter);
    if (!domain.IsIncreasing() || depth > maximum_depth ||
	segment_count >= maximum_segment_count)
    {
	return false;
    }

    ParallelPlanarTorusSample one_third;
    ParallelPlanarTorusSample two_thirds;
    if (!parallel_planar_torus_sample(geometry, branch,
	    domain.ParameterAt(1.0 / 3.0), one_third) ||
	!parallel_planar_torus_sample(geometry, branch,
	    domain.ParameterAt(2.0 / 3.0), two_thirds))
    {
	return false;
    }

    const ON_3dPoint first_plane(first.plane_parameter.x,
	first.plane_parameter.y, 0.0);
    const ON_3dPoint one_third_plane(one_third.plane_parameter.x,
	one_third.plane_parameter.y, 0.0);
    const ON_3dPoint two_thirds_plane(two_thirds.plane_parameter.x,
	two_thirds.plane_parameter.y, 0.0);
    const ON_3dPoint second_plane(second.plane_parameter.x,
	second.plane_parameter.y, 0.0);
    const ON_3dPoint first_revolution(first.revolution_parameter.x,
	first.revolution_parameter.y, 0.0);
    const ON_3dPoint one_third_revolution(one_third.revolution_parameter.x,
	one_third.revolution_parameter.y, 0.0);
    const ON_3dPoint two_thirds_revolution(two_thirds.revolution_parameter.x,
	two_thirds.revolution_parameter.y, 0.0);
    const ON_3dPoint second_revolution(second.revolution_parameter.x,
	second.revolution_parameter.y, 0.0);

    SectionCurveSegment candidate;
    candidate.model_curve.reset(section_cubic_curve(
	first.model_point, one_third.model_point, two_thirds.model_point,
	second.model_point, domain, 3));
    candidate.first_curve.reset(section_cubic_curve(first_plane,
	one_third_plane, two_thirds_plane, second_plane, domain, 2));
    candidate.second_curve.reset(section_cubic_curve(
	first_revolution, one_third_revolution, two_thirds_revolution,
	second_revolution, domain, 2));

    bool accepted = candidate.model_curve && candidate.first_curve &&
	candidate.second_curve;
    static const double validation_fractions[9] = {
	0.0625, 0.125, 0.25, 0.375, 0.5,
	0.625, 0.75, 0.875, 0.9375
    };
    if (accepted) {
	for (int sample_index = 0; sample_index < 9; ++sample_index) {
	    const double parameter = domain.ParameterAt(
		validation_fractions[sample_index]);
	    const ON_3dPoint candidate_model =
		candidate.model_curve->PointAt(parameter);
	    const ON_3dPoint candidate_plane =
		candidate.first_curve->PointAt(parameter);
	    const ON_3dPoint candidate_revolution =
		candidate.second_curve->PointAt(parameter);
	    ParallelPlanarTorusSample exact;
	    if (!candidate_model.IsValid() || !candidate_plane.IsValid() ||
		!candidate_revolution.IsValid() ||
		!parallel_planar_torus_sample(geometry, branch, parameter,
		    exact))
	    {
		accepted = false;
		break;
	    }
	    const ON_3dPoint plane_lift = geometry.plane_surface->PointAt(
		candidate_plane.x, candidate_plane.y);
	    const ON_3dPoint revolution_lift = periodic_surface_point(
		geometry.revolution_surface,
		ON_2dPoint(candidate_revolution.x, candidate_revolution.y),
		geometry.rotation_direction,
		geometry.full_domains[geometry.rotation_direction]);
	    if (!plane_lift.IsValid() || !revolution_lift.IsValid() ||
		candidate_model.DistanceTo(exact.model_point) >
		    0.25 * tolerance ||
		plane_lift.DistanceTo(candidate_model) > 0.25 * tolerance ||
		revolution_lift.DistanceTo(candidate_model) >
		    0.25 * tolerance)
	    {
		accepted = false;
		break;
	    }
	}
    }
    if (accepted) {
	segments.push_back(std::move(candidate));
	++segment_count;
	return true;
    }

    if (depth == maximum_depth || segment_count >= maximum_segment_count)
	return false;
    ParallelPlanarTorusSample middle;
    if (!parallel_planar_torus_sample(geometry, branch, domain.Mid(),
	    middle))
    {
	return false;
    }
    return append_parallel_planar_torus_cubic_segments(geometry, branch,
	first, middle, tolerance, depth + 1, segment_count, segments) &&
	append_parallel_planar_torus_cubic_segments(geometry, branch, middle,
	    second, tolerance, depth + 1, segment_count, segments);
}


// A plane parallel to the axis and inside the inner radius gives two
// closed sections. Use the exact profile spans to preserve their turns.
static bool
torus_profile_spans(const ParallelPlanarTorusGeometry &geometry,
    const ON_Interval &profile_domain, std::vector<double> &span_parameters)
{
    // The two-branch parameterization does not split rotation seams.
    const double rotation_period =
	geometry.full_domains[geometry.rotation_direction].Length();
    for (int branch = 0; branch < 2; ++branch) {
	double minimum_rotation = DBL_MAX;
	double maximum_rotation = -DBL_MAX;
	for (int sample_index = 0; sample_index <= 128; ++sample_index) {
	    ParallelPlanarTorusSample sample;
	    if (!parallel_planar_torus_sample(geometry, branch,
		    profile_domain.ParameterAt((double)sample_index / 128.0),
		    sample))
	    {
		return false;
	    }
	    const double rotation =
		sample.revolution_parameter[geometry.rotation_direction];
	    minimum_rotation = std::min(minimum_rotation, rotation);
	    maximum_rotation = std::max(maximum_rotation, rotation);
	}
	if (!(rotation_period > ON_ZERO_TOLERANCE) ||
	    maximum_rotation - minimum_rotation > 0.5 * rotation_period)
	{
	    return false;
	}
    }

    const int span_count = geometry.profile->SpanCount();
    if (span_count <= 0)
	return false;
    span_parameters.resize(span_count + 1);
    return geometry.profile->GetSpanVector(span_parameters.data());
}


static bool
append_planar_torus_ssi_events_ordered(
	const ON_Surface *plane_surface, const ON_Surface *revolution_surface,
	bool plane_is_surfaceA, ON_ClassArray<ON_SSX_EVENT> &events,
	double isect_tol, double revolution_parameter_tolerance,
	const ON_Interval *plane_udomain, const ON_Interval *plane_vdomain,
	const ON_Interval *revolution_udomain,
	const ON_Interval *revolution_vdomain,
	PlaneExtent extent)
{
    ParallelPlanarTorusGeometry geometry;
    geometry.plane_surface = plane_surface;
    geometry.revolution_surface = revolution_surface;
    geometry.revolution = ON_RevSurface::Cast(revolution_surface);
    geometry.profile = geometry.revolution ? geometry.revolution->m_curve :
	NULL;
    if (plane_surface == NULL || geometry.revolution == NULL ||
	geometry.profile == NULL ||
	!plane_surface->IsPlanar(&geometry.plane) ||
	!affine_planar_surface_mapping(plane_surface, geometry.plane_mapping))
    {
	return false;
    }

    geometry.profile_direction = geometry.revolution->m_bTransposed ? 0 : 1;
    geometry.rotation_direction = 1 - geometry.profile_direction;
    if (!revolution_surface->IsClosed(geometry.rotation_direction))
	return false;
    geometry.domains[0] = revolution_udomain ? *revolution_udomain :
	revolution_surface->Domain(0);
    geometry.domains[1] = revolution_vdomain ? *revolution_vdomain :
	revolution_surface->Domain(1);
    geometry.full_domains[0] = revolution_surface->Domain(0);
    geometry.full_domains[1] = revolution_surface->Domain(1);
    for (int direction = 0; direction < 2; ++direction) {
	geometry.domains[direction].MakeIncreasing();
	geometry.full_domains[direction].MakeIncreasing();
	if (!geometry.domains[direction].IsIncreasing() ||
	    !geometry.full_domains[direction].IsIncreasing() ||
	    std::fabs(geometry.domains[direction].Min() -
		geometry.full_domains[direction].Min()) >
		revolution_parameter_tolerance ||
	    std::fabs(geometry.domains[direction].Max() -
		geometry.full_domains[direction].Max()) >
		revolution_parameter_tolerance)
	{
	    return false;
	}
    }
    ON_Interval profile_domain = geometry.profile->Domain();
    profile_domain.MakeIncreasing();
    if (!profile_domain.IsIncreasing() ||
	std::fabs(profile_domain.Min() -
	    geometry.full_domains[geometry.profile_direction].Min()) >
	    revolution_parameter_tolerance ||
	std::fabs(profile_domain.Max() -
	    geometry.full_domains[geometry.profile_direction].Max()) >
	    revolution_parameter_tolerance)
    {
	return false;
    }

    const ON_BoundingBox bounds = revolution_surface->BoundingBox();
    if (!bounds.IsValid())
	return false;
    double coordinate_scale = 1.0;
    for (int coordinate = 0; coordinate < 3; ++coordinate) {
	coordinate_scale = std::max(coordinate_scale,
	    std::fabs(bounds.m_min[coordinate]));
	coordinate_scale = std::max(coordinate_scale,
	    std::fabs(bounds.m_max[coordinate]));
    }
    geometry.identity_tolerance = std::min(isect_tol,
	std::max(ON_ZERO_TOLERANCE,
	    1024.0 * ON_EPSILON * coordinate_scale));
    geometry.plane_normal = geometry.plane.Normal();
    if (!geometry.plane_normal.Unitize() ||
	!revolution_meridian_frame(*geometry.revolution,
	    geometry.identity_tolerance, geometry.axis_direction,
	    geometry.radial_direction))
    {
	return false;
    }
    geometry.azimuthal_direction = ON_CrossProduct(geometry.axis_direction,
	geometry.radial_direction);
    geometry.plane_direction = ON_CrossProduct(geometry.axis_direction,
	geometry.plane_normal);
    if (!geometry.azimuthal_direction.Unitize() ||
	!geometry.plane_direction.Unitize())
    {
	return false;
    }

    ON_Arc profile_arc;
    const double profile_scale = geometry.profile->BoundingBox().Diagonal().
	Length();
    const double angular_tolerance = std::max(1024.0 * ON_EPSILON,
	geometry.identity_tolerance / std::max(1.0, profile_scale));
    ON_3dVector profile_normal;
    if (!(profile_scale > ON_ZERO_TOLERANCE) ||
	!geometry.profile->IsArc(NULL, &profile_arc,
	    geometry.identity_tolerance) ||
	!profile_arc.plane.IsValid() ||
	!(profile_arc.Radius() > geometry.identity_tolerance))
    {
	return false;
    }
    profile_normal = profile_arc.plane.Normal();
    if (!profile_normal.Unitize() ||
	ON_CrossProduct(profile_normal,
	    geometry.azimuthal_direction).Length() > angular_tolerance)
    {
	return false;
    }

    const ON_3dPoint profile_center = profile_arc.Center();
    const ON_3dVector center_offset = profile_center -
	geometry.revolution->m_axis.from;
    const double center_axis_coordinate = ON_DotProduct(center_offset,
	geometry.axis_direction);
    const ON_3dVector center_radial = center_offset -
	center_axis_coordinate * geometry.axis_direction;
    const double major_radius = ON_DotProduct(center_radial,
	geometry.radial_direction);
    const double center_off_meridian = std::fabs(ON_DotProduct(center_radial,
	geometry.azimuthal_direction));
    const double minimum_radius = major_radius - profile_arc.Radius();
    geometry.plane_distance = geometry.plane.DistanceTo(
	geometry.revolution->m_axis.from);
    if (!std::isfinite(major_radius) ||
	center_off_meridian > geometry.identity_tolerance ||
	!(minimum_radius > geometry.identity_tolerance))
    {
	return false;
    }

    geometry.angle_domain = ON_Interval(geometry.revolution->m_angle);
    geometry.angle_domain.MakeIncreasing();
    if (!geometry.angle_domain.IsIncreasing() ||
	std::fabs(geometry.angle_domain.Length() - 2.0 * ON_PI) >
	    std::max(revolution_parameter_tolerance,
		1024.0 * ON_EPSILON))
    {
	return false;
    }

    std::array<std::vector<double>, 2> branches;
    if (std::fabs(ON_DotProduct(geometry.axis_direction,
	    geometry.plane_normal)) <= angular_tolerance &&
	std::fabs(geometry.plane_distance) > geometry.identity_tolerance &&
	std::fabs(geometry.plane_distance) < minimum_radius - geometry.identity_tolerance)
    {
	if (!profile_arc.IsCircle() || !geometry.profile->IsClosed() ||
	    extent == PlaneExtent::SupportingPlane ||
	    !torus_profile_spans(geometry, profile_domain, branches[0]))
	    return false;
	branches[1] = branches[0];
    } else if (!prepare_torus_oval(geometry, profile_arc, major_radius, branches)) {
	return false;
    }

    ON_ClassArray<ON_SSX_EVENT> generated_events;
    for (int branch = 0; branch < 2; ++branch) {
	const auto &span_parameters = branches[branch];
	for (size_t span_index = 0; span_index + 1 < span_parameters.size(); ++span_index) {
	    const ON_Interval span_domain(span_parameters[span_index],
		span_parameters[span_index + 1]);
	    if (geometry.oval.depth > 0.0) {
		ON_3dPoint middle;
		geometry.oval.midpoint_turns = torus_oval_point(geometry,
		    branch, span_domain.Mid(), middle);
		const double t = geometry.oval.midpoint_turns[geometry.profile_direction];
		if (t - std::floor(t) > geometry.oval.profile_turns)
		    continue;
	    }
	    ParallelPlanarTorusSample first;
	    ParallelPlanarTorusSample second;
	    if (!span_domain.IsIncreasing() ||
		!parallel_planar_torus_sample(geometry, branch,
		    span_domain.Min(), first) ||
		!parallel_planar_torus_sample(geometry, branch,
		    span_domain.Max(), second))
	    {
		return false;
	    }

	    size_t segment_count = 0;
	    std::vector<SectionCurveSegment> segments;
	    if (!append_parallel_planar_torus_cubic_segments(geometry, branch,
		    first, second, isect_tol, 0, segment_count, segments))
	    {
		return false;
	    }
	    std::unique_ptr<ON_Curve> model_curve;
	    std::unique_ptr<ON_Curve> plane_curve;
	    std::unique_ptr<ON_Curve> revolution_curve;
	    if (!join_section_segments(segments,
		    model_curve, plane_curve, revolution_curve) ||
		!planar_ruled_event_is_coherent(*model_curve, *plane_curve,
		    *revolution_curve, *plane_surface, *revolution_surface,
		    isect_tol))
	    {
		return false;
	    }

	    // Public SSI must respect the supplied patch. Boolean clipping
	    // needs the whole oval to find every entry into a narrow face.
	    if (geometry.oval.depth > 0.0 && extent == PlaneExtent::Patch) {
		const ON_Interval &u = plane_udomain ? *plane_udomain :
		    geometry.plane_mapping.m_u_domain;
		const ON_Interval &v = plane_vdomain ? *plane_vdomain :
		    geometry.plane_mapping.m_v_domain;
		if (!parameter_curve_in_patch(*plane_curve, u, v))
		    return false;
	    }

	    ON_SSX_EVENT event;
	    ON_Curve *curveA = plane_is_surfaceA ? plane_curve.release() :
		revolution_curve.release();
	    ON_Curve *curveB = plane_is_surfaceA ?
		revolution_curve.release() : plane_curve.release();
	    // The two disjoint profiles and the single oval both exclude
	    // the limiting planes where a section becomes tangent.
	    if (set_ssx_event_from_curves(event, model_curve.release(), curveA,
		curveB, plane_is_surfaceA ? plane_surface : revolution_surface,
		plane_is_surfaceA ? revolution_surface : plane_surface, true))
		return false;
	    generated_events.Append(event);
	    event.m_curve3d = NULL;
	    event.m_curveA = NULL;
	    event.m_curveB = NULL;
	}
    }

    if (DEBUG_BREP_INTERSECT) {
	bu_log("plane-torus SSI generated %d span events\n",
	    generated_events.Count());
    }
    // All spans can lie outside the surviving profile arc.
    return !generated_events.Count() || append_section_events(events, generated_events);
}


// Reserve most of the tolerance for subsequent trim operations.
static constexpr double section_fit_fraction = 0.05;


namespace torus_sections {

struct Sweep {
    const ON_RevSurface *surface;
    int rotation;
    ON_3dVector axis, x, y;

    ON_3dVector seam() const
    {
	return std::cos(surface->m_angle.Min()) * x + std::sin(surface->m_angle.Min()) * y;
    }

    double turn(const ON_3dVector &radial) const
    {
	const double a = std::atan2(radial * y, radial * x);
	return surface->m_angle.NormalizedParameterAt(angle_near(a, surface->m_angle.Mid()));
    }

    ON_2dPoint point(double fraction, double profile) const
    {
	ON_2dPoint p;
	p[rotation] = surface->m_t.ParameterAt(fraction);
	p[1 - rotation] = profile;
	return p;
    }
};


// The generating arc can be shortened after an earlier cut. Recover
// the frame directly from the profile so a trim still has the correct
// angular parameterization on that patch.
struct Ring : Sweep {
    const ON_Arc *arc;
    ON_3dPoint center;
    double major, minor;

    bool load_support(const ON_Surface *input, double roundoff)
    {
	surface = ON_RevSurface::Cast(input);
	const ON_ArcCurve *profile = surface ? ON_ArcCurve::Cast(surface->m_curve) : nullptr;
	if (!profile || profile->Dimension() != 3 || !profile->IsValid())
	    return false;
	rotation = surface->m_bTransposed ? 1 : 0;
	arc = &profile->m_arc;
	axis = surface->m_axis.Direction();
	if (!axis.Unitize())
	    return false;
	center = surface->m_axis.ClosestPointTo(arc->Center());
	x = arc->Center() - center;
	major = x.Length();
	minor = arc->Radius();
	if (major <= minor + roundoff || !x.Unitize())
	    return false;
	y = ON_CrossProduct(axis, x);
	return ON_CrossProduct(arc->plane.zaxis, y).Length() * minor <= roundoff;
    }

    bool load(const ON_Surface *input, double roundoff)
    {
	return load_support(input, roundoff) && surface->IsClosed(rotation) &&
	    surface->m_t.IsIncreasing() &&
	    std::fabs(surface->m_angle.Length() - 2.0 * ON_PI) <= ON_ZERO_TOLERANCE;
    }

    ON_3dVector radial_vector(const ON_3dVector &p) const
    {
	return p - (p * axis) * axis;
    }

    double centerline_distance(const ON_3dVector &p) const
    {
	return std::hypot(radial_vector(p).Length() - major, p * axis);
    }

    double profile_angle(double dr, double h) const
    {
	const ON_3dVector v = dr * x + h * axis;
	return std::atan2(v * arc->plane.yaxis, v * arc->plane.xaxis);
    }

    // Recomputing a cut on the shortened arc can land one roundoff
    // step past its end. A larger overshoot must remain distinguishable
    // from a real contact.
    double meridian(double dr, double h, double roundoff) const
    {
	const ON_Interval domain = arc->Domain();
	const double angle = angle_near(profile_angle(dr, h), domain.Mid());
	if (outside(angle, roundoff))
	    return angle;
	return std::min(domain.Max(), std::max(domain.Min(), angle));
    }

    bool outside(double angle, double tolerance) const
    {
	const ON_Interval domain = arc->Domain();
	return angle < domain.Min() - tolerance / minor ||
	    angle > domain.Max() + tolerance / minor;
    }

    // An unwrapped branch must fit entirely in the gap between
    // consecutive copies of the retained arc before we can omit it.
    bool outside(const ON_Interval &range, double tolerance) const
    {
	const ON_Interval domain = arc->Domain();
	const double period = 2.0 * ON_PI;
	const double margin = tolerance / minor;
	return (range.Min() > domain.Max() + margin && range.Max() < domain.Min() + period - margin) ||
	    (range.Max() < domain.Min() - margin && range.Min() > domain.Max() - period + margin);
    }

    double profile_parameter(double angle) const
    {
	return surface->Domain(1 - rotation).ParameterAt(arc->Domain().NormalizedParameterAt(angle));
    }

    ON_2dPoint uv(double fraction, double angle) const
    {
	return point(fraction, profile_parameter(angle));
    }

    ON_2dPoint parameters(const ON_3dVector &delta) const
    {
	const double h = delta * axis;
	const ON_3dVector radial = delta - h * axis;
	const double angle = angle_near(profile_angle(radial.Length() - major, h), arc->Domain().Mid());
	return ON_2dPoint(turn(radial), arc->Domain().NormalizedParameterAt(angle));
    }

    bool branch_uv(const ON_3dVector &delta, const ON_2dPoint &reference, ON_3dPoint &uv) const
    {
	// Each chart coordinate spans at most half a turn. Use the
	// interior to choose the copy of a seam at either endpoint.
	ON_2dPoint p = parameters(delta);
	for (int i : {0, 1}) {
	    p[i] += std::round(reference[i] - p[i]);
	    if (p[i] < -ON_ZERO_TOLERANCE || p[i] > 1.0 + ON_ZERO_TOLERANCE)
		return false;
	    p[i] = std::clamp(p[i], 0.0, 1.0);
	}
	uv = point(p.x, surface->Domain(1 - rotation).ParameterAt(p.y));
	return true;
    }
};


static bool
append_latitude(const Sweep &first, double alpha, const Sweep &second, double beta,
    double scale, double roundoff, ON_ClassArray<ON_SSX_EVENT> &pending)
{
    const auto *a = first.surface;
    const auto *b = second.surface;
    // Splitting at the second seam keeps both angular trims linear.
    // Reversing the second axis reverses the traversal of its chart.
    const double sense = first.axis * second.axis < 0.0 ? -1.0 : 1.0;
    double split = first.turn(second.seam());
    if ((first.seam() - second.seam()).Length() * scale <= roundoff)
	split = 0.0;

    if (!(split >= 0.0 && split < 1.0))
	return false;
    for (const ON_Interval &span : {ON_Interval(0.0, split), ON_Interval(split, 1.0)}) {
	if (!span.IsIncreasing())
	    continue;
	const double offset = span.Min() < split ? 1.0 - split : -split;
	const auto parameter = [&](double t) {
	    return sense > 0.0 ? t + offset : 1.0 - (t + offset);
	};
	const ON_2dPoint a0 = first.point(span.Min(), alpha);
	const ON_2dPoint a1 = first.point(span.Max(), alpha);
	const ON_2dPoint b0 = second.point(parameter(span.Min()), beta);
	const ON_2dPoint b1 = second.point(parameter(span.Max()), beta);
	std::unique_ptr<ON_Curve> circle(
	    a->IsoCurve(first.rotation, a0[1 - first.rotation]));
	if (!circle || !ON_ArcCurve::Cast(circle.get()) ||
	    !circle->Trim(ON_Interval(a0[first.rotation], a1[first.rotation])) ||
	    !circle->IsValid() ||
	    circle->PointAtStart().DistanceTo(b->PointAt(b0.x, b0.y)) > roundoff ||
	    circle->PointAtEnd().DistanceTo(b->PointAt(b1.x, b1.y)) > roundoff)
	    return false;
	if (set_ssx_event_from_curves(pending.AppendNew(), circle.release(),
		new ON_LineCurve(a0, a1), new ON_LineCurve(b0, b1), a, b, true))
	    return false;
    }
    return true;
}


static bool
coaxial(const ON_Surface *a, const ON_Surface *b,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance)
{
    if (!ON_RevSurface::Cast(a) || !ON_RevSurface::Cast(b))
	return false;
    const double scale = std::max(ruled_coordinate_scale(*a), ruled_coordinate_scale(*b));
    const double roundoff = ruled_identity_tolerance(scale, tolerance);
    Ring first, second;
    if (!first.load(a, roundoff) || !second.load(b, roundoff))
	return false;
    const ON_3dVector delta = second.center - first.center;
    if (ON_CrossProduct(first.axis, second.axis).Length() * scale > roundoff ||
	ON_CrossProduct(first.axis, delta).Length() > roundoff)
	return false;

    // In a meridian half-plane the two profiles are circles. A
    // transverse crossing sweeps out a complete circle in space.
    const double dr = second.major - first.major;
    const double dz = delta * first.axis;
    const double distance = std::hypot(dr, dz);
    const double sum = first.minor + second.minor;
    const double diff = first.minor - second.minor;
    if (distance > sum + tolerance || distance < std::fabs(diff) - tolerance)
	return true;
    if (distance >= sum - tolerance || distance <= std::fabs(diff) + tolerance)
	return false;
    const double along = 0.5 * (distance + diff * sum / distance);
    const double across = std::sqrt((first.minor - along) * (first.minor + along));
    if (!std::isfinite(across) || across <= tolerance)
	return false;

    const double sense = first.axis * second.axis < 0.0 ? -1.0 : 1.0;
    ON_ClassArray<ON_SSX_EVENT> pending;
    for (int side : {-1, 1}) {
	const double r = (along * dr - side * across * dz) / distance;
	const double h = (along * dz + side * across * dr) / distance;
	const double alpha = first.meridian(r, h, roundoff);
	const double beta = second.meridian(r - dr, sense * (h - dz), roundoff);

	if (!first.arc->Domain().Includes(alpha) || !second.arc->Domain().Includes(beta)) {
	    // Leave contacts at an arc end to the bounded surface solver.
	    if (first.outside(alpha, tolerance) || second.outside(beta, tolerance))
		continue;
	    return false;
	}

	if (!append_latitude(first, first.profile_parameter(alpha),
		second, second.profile_parameter(beta), scale, roundoff, pending))
	    return false;
    }

    return !pending.Count() || append_section_events(events, pending);
}


// Project each meridian to a common (radius, height) half-plane.
// Unlike a circular profile, a tilted ellipse can have a control
// across the axis even though the entire arc stays on one side.
struct Meridian {
    ON_Interval span;
    double controls[3][3];

    // Subdivide in homogeneous coordinates so the two halves retain
    // their original parameter speeds, including the middle weight.
    bool bisect(Meridian &right)
    {
	const double mid = span.Mid();
	if (!span.Includes(mid, true))
	    return false;
	right = *this;
	span[1] = right.span[0] = mid;
	for (int i = 0; i < 3; ++i) {
	    controls[1][i] = 0.5 * (controls[0][i] + controls[1][i]);
	    right.controls[1][i] = 0.5 * (right.controls[1][i] + right.controls[2][i]);
	    controls[2][i] = right.controls[0][i] = 0.5 * (controls[1][i] + right.controls[1][i]);
	}
	return true;
    }

    bool load(const RevolutionFrame &frame, int knot, const RevolutionFrame &reference, double roundoff)
    {
	const auto &curve = frame.profile_nurbs;
	span = ON_Interval(curve.Knot(knot + 1), curve.Knot(knot + 2));
	ON_BezierCurve bez;
	if (!curve.ConvertSpanToBezier(knot, bez))
	    return false;
	double radius[3];
	for (int i = 0; i < 3; ++i) {
	    ON_3dPoint p;
	    const double w = bez.Weight(i);
	    if (!bez.GetCV(i, p) || !(w > 0.0))
		return false;
	    const ON_3dVector v = p - reference.revolution->m_axis.from;
	    controls[i][0] = w * (v * frame.radial_direction);
	    controls[i][1] = w * (v * reference.axis_direction);
	    controls[i][2] = w;
	    radius[i] = controls[i][0] - w * roundoff;
	}
	// A pole at a profile end is admissible if the span
	// immediately leaves the axis. An interior crossing would
	// require intersecting the reflected meridian as well.
	for (int end : {0, 1}) {
	    const int i = end * 2;
	    if (radius[i] > 0.0)
		continue;
	    if (std::fabs(controls[i][0]) > roundoff * controls[i][2] ||
		!EQUAL(span[end], curve.Domain()[end]) || !(radius[1] > 0.0))
		return false;
	    radius[i] = 0.0;
	}
	// Completing the square proves positivity even with a
	// negative middle Bernstein coefficient.
	return radius[1] > -std::sqrt(radius[0]) * std::sqrt(radius[2]);
    }
};


static bool
coaxial_conics(const ON_Surface *a, const ON_Surface *b,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance)
{
    const auto *left = ON_RevSurface::Cast(a);
    const auto *right = ON_RevSurface::Cast(b);
    if (!left || !right || !left->m_curve || !right->m_curve ||
	(!ON_NurbsCurve::Cast(left->m_curve) && !ON_NurbsCurve::Cast(right->m_curve)))
	return false;
    const double scale = std::max(ruled_coordinate_scale(*a), ruled_coordinate_scale(*b));
    const double roundoff = ruled_identity_tolerance(scale, tolerance);
    RevolutionFrame frames[2];
    if (!complete_revolution_frame(a, tolerance, ON_ZERO_TOLERANCE, nullptr, nullptr, frames[0]) ||
	!complete_revolution_frame(b, tolerance, ON_ZERO_TOLERANCE, nullptr, nullptr, frames[1]))
	return false;
    const auto &axis = frames[0].axis_direction;
    if (ON_CrossProduct(axis, frames[1].axis_direction).Length() * scale > roundoff ||
	ON_CrossProduct(axis, right->m_axis.from - left->m_axis.from).Length() > roundoff)
	return false;
    Sweep sweep[2];
    std::vector<Meridian> profiles[2];
    for (int side : {0, 1}) {
	const auto &frame = frames[side];
	const auto &curve = frame.profile_nurbs;
	// One quadrant per span suffices for a complete ellipse.
	// Bound the pair search even for arbitrary imported splines.
	constexpr int quadrants = 4;
	if (curve.Degree() != 2 || curve.SpanCount() > quadrants)
	    return false;
	sweep[side] = {frame.revolution, frame.rotation_direction, frame.axis_direction,
	    frame.radial_direction, frame.azimuthal_direction};
	for (int i = 0; i <= curve.CVCount() - curve.Order(); ++i) {
	    if (curve.Knot(i + 1) >= curve.Knot(i + 2))
		continue;
	    Meridian arc;
	    if (!arc.load(frame, i, frames[0], roundoff))
		return false;
	    profiles[side].push_back(arc);
	}
    }
    // A transverse crossing sweeps out a latitude circle. Commit
    // only a complete set, leaving tangencies, shared knots and
    // uncertified span pairs to the general solver.
    ON_ClassArray<ON_SSX_EVENT> pending;
    for (const auto &p : profiles[0]) {
	// A quartic restriction can have multiple crossings in one
	// quadrant. Isolate them on the second meridian, bounding the
	// total work even if the conics coincide.
	auto arcs = profiles[1];
	int splits = std::numeric_limits<double>::digits;
	while (!arcs.empty()) {
	    Meridian q = arcs.back();
	    arcs.pop_back();
	    bg_conic_contacts hits{};
	    const bool swapped = !bg_bezier2d_conic_intersect(&hits, p.controls, q.controls, 2, roundoff);
	    if (swapped && !bg_bezier2d_conic_intersect(&hits, q.controls, p.controls, 2, roundoff)) {
		Meridian right_half;
		if (--splits < 0 || !q.bisect(right_half))
		    return false;
		arcs.push_back(right_half);
		arcs.push_back(q);
		continue;
	    }
	    for (size_t k = 0; k < hits.count; ++k) {
		double parameters[2];
		for (int side : {0, 1}) {
		    const auto &frame = frames[side];
		    const double fraction = hits.parameters[k][swapped ? 1 - side : side];
		    if (!(fraction > 0.0 && fraction < 1.0))
			return false;
		    const double t = (side ? q : p).span.ParameterAt(fraction);
		    parameters[side] = t;
		    if (frame.profile_nurbs_form == 2 &&
			!frame.profile->GetCurveParameterFromNurbFormParameter(t, &parameters[side]))
			return false;
		}
		if (!append_latitude(sweep[0], parameters[0], sweep[1], parameters[1],
			scale, roundoff, pending))
		    return false;
	    }
	}
    }
    return !pending.Count() || append_section_events(events, pending);
}


// Subtract the sphere and tube equations in the common meridian.
// This fixes the distance to the axis and leaves at most two circles.
// Only the trace on the sphere requires fitting.
static bool
centered_sphere(const ON_Surface *a, const ON_Surface *b,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance, double clearance)
{
    if (!ON_RevSurface::Cast(a) || !ON_RevSurface::Cast(b))
	return false;
    const double scale = std::max(ruled_coordinate_scale(*a), ruled_coordinate_scale(*b));
    const double roundoff = ruled_identity_tolerance(scale, tolerance);
    Ring ring;
    const bool reverse = !ring.load(a, roundoff);
    if (reverse && !ring.load(b, roundoff))
	return false;
    const ON_Surface *other = reverse ? a : b;
    SpheroidRevolutionGeometry sphere;
    if (!spheroid_revolution_geometry(other, tolerance, ON_ZERO_TOLERANCE,
	    nullptr, nullptr, sphere) ||
	std::fabs(sphere.radial_radius - sphere.axial_radius) > roundoff ||
	sphere.center.DistanceTo(ring.center) > roundoff)
	return false;

    const double radius = sphere.radial_radius;
    if (std::fabs(radius - ring.major) > ring.minor + clearance)
	return true;
    const double dr = ((radius - ring.major) * (radius + ring.major) -
	ring.minor * ring.minor) / (2.0 * ring.major);
    if (std::fabs(dr) >= ring.minor - clearance)
	return false;
    const double height = std::sqrt((ring.minor - dr) * (ring.minor + dr));

    // A circle wholly on one side of the sphere's seam plane avoids
    // both poles and has a single closed trace in the chart.
    const double angle = sphere.angle_domain.Min();
    const ON_3dVector normal = std::cos(angle) * sphere.azimuthal_direction -
	std::sin(angle) * sphere.radial_direction;
    const double extent = (ring.major + dr) * ON_CrossProduct(normal, ring.axis).Length();
    if (height * std::fabs(normal * ring.axis) <= extent + clearance)
	return false;

    ON_ClassArray<ON_SSX_EVENT> pending;
    for (int side : {-1, 1}) {
	const double alpha = ring.meridian(dr, side * height, roundoff);
	if (ring.outside(alpha, clearance))
	    continue;
	if (!ring.arc->Domain().Includes(alpha))
	    return false;
	const ON_2dPoint start = ring.uv(0.0, alpha), end = ring.uv(1.0, alpha);
	std::unique_ptr<ON_Curve> circle(
	    ring.surface->IsoCurve(ring.rotation, start[1 - ring.rotation]));
	if (!circle || !circle->IsClosed() || !ON_ArcCurve::Cast(circle.get()))
	    return false;
	std::unique_ptr<ON_Curve> trace(
	    meridian_parameter_curve(sphere, *circle, section_fit_fraction * tolerance));
	std::unique_ptr<ON_Curve> line(new ON_LineCurve(start, end));
	if (!trace || !line->SetDomain(circle->Domain()) ||
	    !planar_ruled_event_is_coherent(*circle, *line, *trace, *ring.surface, *other, tolerance))
	    return false;
	if (reverse)
	    std::swap(line, trace);
	if (set_ssx_event_from_curves(pending.AppendNew(), circle.release(),
		line.release(), trace.release(), a, b, true))
	    return false;
    }
    return !pending.Count() || append_section_events(events, pending);
}

// Pair points on the center circles by the shorter rotation of
// their axes. The chord of that rotation bounds the displacement
// at the smaller radius, even if one axis was reversed.
static double
center_circle_bound(const ON_3dVector &offset, const ON_3dVector &a,
    const ON_3dVector &b, double r, double s)
{
    const double chord = std::min((a - b).Length(), (a + b).Length());
    return offset.Length() + std::fabs(r - s) + std::min(r, s) * chord;
}

} // namespace torus_sections


bool
brep_boolean_same_torus(const ON_Surface *a, const ON_Surface *b)
{
    if (!ON_RevSurface::Cast(a) || !ON_RevSurface::Cast(b))
	return false;
    const double scale = std::max(ruled_coordinate_scale(*a), ruled_coordinate_scale(*b));
    const double roundoff = ruled_identity_tolerance(scale, INTERSECTION_TOL);
    torus_sections::Ring first, second;
    if (!first.load_support(a, roundoff) || !second.load_support(b, roundoff))
	return false;

    // Bound differences of the entire rings, independently of the
    // profile intervals, seam locations and choice of axis sign.
    const double bound = torus_sections::center_circle_bound(first.center - second.center,
	first.axis, second.axis, first.major, second.major);
    return bound + std::fabs(first.minor - second.minor) <= roundoff;
}


namespace elliptical_sections {

// An ellipse has four rational quadratic quadrants. A meridian
// through both poles has two. Check every knot as well as every
// control point and weight before pairing their parameters.
static bool
quadratic_quadrants(const ON_NurbsSurface &surface, int direction, int count)
{
    if (surface.Degree(direction) != 2 || surface.CVCount(direction) != 2 * count + 1)
	return false;
    const ON_Interval domain = surface.Domain(direction);
    for (int i = 0; i < surface.KnotCount(direction); ++i) {
	const double knot = domain.ParameterAt(double(i / 2) / count);
	if (!EQUAL(surface.Knot(direction, i), knot))
	    return false;
    }
    return true;
}


static bool
ellipsoid_quadrants(const ON_NurbsSurface &shell, bool &whole)
{
    if (!quadratic_quadrants(shell, 1, 2))
	return false;
    whole = quadratic_quadrants(shell, 0, 4) && shell.IsClosed(0);
    return whole || quadratic_quadrants(shell, 0, 2);
}


static const ON_NurbsSurface *
elliptical_strip(const ON_Surface *input)
{
    const ON_NurbsSurface *surface = ON_NurbsSurface::Cast(input);
    if (!surface || surface->Degree(1) != 1 || surface->CVCount(1) != 2 ||
	!quadratic_quadrants(*surface, 0, 4) || !surface->IsClosed(0))
	return nullptr;
    return surface;
}


struct Rail {
    ON_3dPoint center;
    ON_3dVector a, b;

    ON_3dPoint position(double u) const
    {
	// Both ends of a complete turn must use the same ruling.
	if (u >= 2.0 * ON_PI)
	    u = 0.0;
	return center + std::cos(u) * a + std::sin(u) * b;
    }

    bool circular(const ON_3dVector &axis, double roundoff) const
    {
	const double radius = a.Length();
	return radius > roundoff && std::fabs(radius - b.Length()) <= roundoff &&
	    std::fabs(axis * a) <= roundoff && std::fabs(axis * b) <= roundoff &&
	    std::fabs(a * b) <= roundoff * radius;
    }

    bool matches(const ON_NurbsSurface &surface, int rail,
	const ON_3dPoint &origin, double tolerance, double scale = 1.0,
	double weight_tolerance = ON_EPSILON) const
    {
	const ON_3dVector axes[4] = {a, b, -a, -b};
	for (int i = 0; i < surface.CVCount(0); ++i) {
	    const int quadrant = i / 2;
	    ON_3dPoint cv = origin + axes[quadrant % 4];
	    if (i % 2)
		cv += axes[(quadrant + 1) % 4];
	    const double weight = i % 2 ? std::sqrt(0.5) : 1.0;
	    ON_3dPoint actual;
	    if (!surface.GetCV(i, rail, actual) || !actual.IsValid() ||
		actual.DistanceTo(cv) > tolerance ||
		std::fabs(surface.Weight(i, rail) - scale * weight) > weight_tolerance)
		return false;
	}
	return true;
    }

    bool load(const ON_NurbsSurface &surface, int rail, double tolerance)
    {
	ON_3dPoint p, q, r;
	if (!surface.GetCV(0, rail, p) || !surface.GetCV(2, rail, q) ||
	    !surface.GetCV(4, rail, r))
	    return false;
	center = 0.5 * (p + r);
	a = p - center;
	b = q - center;
	return matches(surface, rail, center, tolerance);
    }
};


// The equator and the two collapsed pole rows fix the affine image
// of the unit sphere. Check both intermediate rows and their weights
// as well, since the parameter inversion depends on the entire net.
static bool
ellipsoid_frame(const ON_NurbsSurface &shell, double roundoff,
    Rail &equator, ON_3dVector &pole)
{
    ON_3dPoint north;
    if (!equator.load(shell, 2, roundoff) || !shell.GetCV(0, 4, north))
	return false;
    pole = north - equator.center;
    const Rail tip{equator.center, ON_3dVector::ZeroVector, ON_3dVector::ZeroVector};
    for (int end : {0, 1}) {
	const ON_3dPoint point = equator.center + (end ? pole : -pole);
	if (!tip.matches(shell, end ? 4 : 0, point, roundoff) ||
	    !equator.matches(shell, end ? 3 : 1, point, roundoff, std::sqrt(0.5)))
	    return false;
    }
    return true;
}


// Express both rails in the axes of the one through the shell center.
// Corresponding controls and weights must describe the same angular
// parameter at both ends. A twist invalidates the ruling equation.
struct MeridianWall {
    Rail rim;
    int end;
    ON_3dVector axis;
    double loss_a, loss_b;

    bool load(const ON_NurbsSurface &wall, const ON_3dPoint &center,
	double tol, double weight_tol = ON_EPSILON)
    {
	Rail rails[2];
	for (int i : {0, 1}) {
	    // The first quadratic span completes a parallelogram even
	    // when a previous cut retained only one quadrant.
	    ON_3dPoint p, q, r;
	    if (!wall.GetCV(0, i, p) || !wall.GetCV(1, i, q) || !wall.GetCV(2, i, r))
		return false;
	    const ON_3dPoint origin = p + (r - q);
	    rails[i] = Rail{origin, p - origin, r - origin};
	    if (!rails[i].matches(wall, i, origin, tol, 1.0, weight_tol))
		return false;
	}
	end = rails[0].center.DistanceTo(center) <= tol ? 0 : 1;
	rim = rails[end];
	const Rail &opposite_rail = rails[1 - end];
	axis = opposite_rail.center - rim.center;
	const auto loss = [tol](const ON_3dVector &a, const ON_3dVector &b, double &value) {
	    if (std::min(a.Length(), b.Length()) <= tol || a * b <= 0.0)
		return false;
	    value = (a - b).Length() <= tol ? 0.0 : ((a - b) * a) / (a * a);
	    return ((1.0 - value) * a - b).Length() <= tol;
	};
	return rim.center.DistanceTo(center) <= tol &&
	    loss(rim.a, opposite_rail.a, loss_a) && loss(rim.b, opposite_rail.b, loss_b);
    }

    // Both rational quadrants must use the same parameter. Verify
    // the model curve and both lifts before publishing either branch.
    bool append(ON_ClassArray<ON_SSX_EVENT> &pending, const ON_Surface &wall,
	const ON_Surface &shell, bool wall_first, std::unique_ptr<ON_Curve> arc,
	const ON_2dPoint &start, const ON_2dPoint &finish, double roundoff) const
    {
	const ON_Interval span = arc->Domain();
	const double rim_t = wall.Domain(1)[end];
	ON_LineCurve polar(start, finish);
	ON_LineCurve rail(ON_2dPoint(span.Min(), rim_t), ON_2dPoint(span.Max(), rim_t));
	if (!polar.SetDomain(span.Min(), span.Max()) || !rail.SetDomain(span.Min(), span.Max()) ||
	    !planar_ruled_event_is_coherent(*arc, rail, polar, wall, shell, roundoff))
	    return false;
	ON_SSX_EVENT &event = pending.AppendNew();
	if (set_ssx_event_from_curves(event, arc.release(),
		wall_first ? rail.DuplicateCurve() : polar.DuplicateCurve(),
		wall_first ? polar.DuplicateCurve() : rail.DuplicateCurve(),
		wall_first ? &wall : &shell, wall_first ? &shell : &wall))
	    return false;
	if (ZERO(loss_a) && ZERO(loss_b))
	    event.m_type = ON_SSX_EVENT::ssx_tangent;
	return true;
    }
};


// In affine unit-sphere coordinates a meridian has y^2 + z^2 = 1.
// If neither wall radius decreases, every point away from the rim
// has x^2 + y^2 + z^2 > 1. Only the original meridians intersect.
static bool
outward_meridians(const ON_Surface *first, const ON_Surface *second,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance)
{
    const bool wall_first = first->Degree(1) == 1;
    const ON_NurbsSurface *wall = ON_NurbsSurface::Cast(wall_first ? first : second);
    const ON_NurbsSurface *shell = ON_NurbsSurface::Cast(wall_first ? second : first);
    bool whole;
    if (!wall || !shell || wall->Degree(1) != 1 || wall->CVCount(1) != 2 ||
	wall->CVCount(0) > 9 || !quadratic_quadrants(*wall, 0, wall->CVCount(0) / 2) ||
	!ellipsoid_quadrants(*shell, whole))
	return false;

    const double scale = std::max(ruled_coordinate_scale(*wall),
	ruled_coordinate_scale(*shell));
    const double roundoff = ruled_identity_tolerance(scale, tolerance);
    Rail equator;
    ON_3dVector pole;
    if (!ellipsoid_frame(*shell, roundoff, equator, pole))
	return false;
    const ON_3dPoint north = equator.center + pole;

    MeridianWall strip;
    if (!strip.load(*wall, equator.center, roundoff) ||
	strip.loss_a > 0.0 || strip.loss_b > 0.0 ||
	strip.axis.Length() <= tolerance || !strip.axis.Unitize())
	return false;
    const ON_3dVector &axis = strip.axis;
    const bool along_a = ON_CrossProduct(axis, equator.a).Length() <= roundoff;
    const ON_3dVector other = along_a ? equator.b : equator.a;
    const ON_3dVector ruling = along_a ? equator.a : equator.b;
    ON_3dVector normal = ON_CrossProduct(other, pole);
    if (std::min(other.Length(), pole.Length()) <= tolerance ||
	ON_CrossProduct(axis, ruling).Length() > roundoff ||
	!normal.Unitize() || std::fabs(normal * ruling) <= tolerance)
	return false;

    // Split at the two pole vertices and at the wall's quadrant
    // boundaries. The rational parameters agree within each span.
    const double rim_t = wall->Domain(1)[strip.end];
    std::unique_ptr<ON_Curve> profile(wall->IsoCurve(0, rim_t));
    if (!profile)
	return false;
    const ON_Interval v = shell->Domain(1);
    ON_ClassArray<ON_SSX_EVENT> pending;
    for (int i = 0; i < wall->CVCount(0) / 2; ++i) {
	const ON_Interval span(wall->Knot(0, 2 * i), wall->Knot(0, 2 * i + 2));
	std::unique_ptr<ON_Curve> arc(profile->DuplicateCurve());
	if (!arc || !arc->Trim(span))
	    return false;
	const ON_3dPoint p = arc->PointAtStart(), q = arc->PointAtEnd();
	const bool first_pole = p.DistanceTo(north) <= roundoff ||
	    p.DistanceTo(equator.center - pole) <= roundoff;
	const ON_3dPoint &vertex = first_pole ? p : q;
	const ON_3dPoint &mid = first_pole ? q : p;
	const bool positive = mid.DistanceTo(equator.center + other) <= roundoff;
	const bool upper = vertex.DistanceTo(north) <= roundoff;
	if ((!positive && mid.DistanceTo(equator.center - other) > roundoff) ||
	    (!upper && vertex.DistanceTo(equator.center - pole) > roundoff))
	    return false;

	// A shell shortened by a previous cut can end at the
	// opposite equatorial vertex. Only emit retained meridians.
	const int quadrant = (along_a ? 1 : 0) + (positive ? 0 : 2);
	if (2 * quadrant >= shell->CVCount(0))
	    continue;
	const double meridian = shell->Knot(0, 2 * quadrant);
	const ON_2dPoint a(meridian, v[upper ? 1 : 0]), b(meridian, v.Mid());
	if (!strip.append(pending, *wall, *shell, wall_first, std::move(arc),
		first_pole ? a : b, first_pole ? b : a, roundoff))
	    return false;
    }
    return append_section_events(events, pending);
}


// Two ruled walls fan out from a common ellipse to translated copies
// of another ellipse. At a given height the profiles differ only by a
// translation along their second axis. Equating the first coordinates
// gives equal or opposite angles. Equal angles give only the common rim.
// Opposite angles give a section in the plane of reflection, including
// both contacts with that rim where the surface normals coincide.
static bool
mirrored(const ON_Surface *first, const ON_Surface *second,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance)
{
    const ON_NurbsSurface *a = elliptical_strip(first);
    const ON_NurbsSurface *b = elliptical_strip(second);
    if (!a || !b || a->Domain(0) != b->Domain(0) || a->Domain(1) != b->Domain(1))
	return false;

    const double scale = std::max(ruled_coordinate_scale(*a), ruled_coordinate_scale(*b));
    const double roundoff = ruled_identity_tolerance(scale, tolerance);
    ON_3dPoint p, q;
    if (!a->GetCV(0, 0, p) || !b->GetCV(0, 0, q))
	return false;
    const int common = p.DistanceTo(q) <= roundoff ? 0 : 1;
    const int separate = 1 - common;
    Rail rim, base;
    if (!rim.load(*a, common, roundoff) || !rim.matches(*b, common, rim.center, roundoff) ||
	!base.load(*a, separate, roundoff) || !b->GetCV(0, separate, q) ||
	!base.matches(*b, separate, q - base.a, roundoff))
	return false;

    const ON_3dPoint middle = 0.5 * (base.center + (q - base.a));
    ON_3dVector axis = base.center - middle;
    if (axis.Length() <= base.b.Length() + tolerance || !axis.Unitize())
	return false;

    // Parallel, nondegenerate profile planes make height a one-to-one
    // ruling parameter. Neither interpolated axis may collapse or turn.
    ON_3dVector normal = ON_CrossProduct(axis, base.a);
    const ON_3dVector height = rim.center - middle;
    if (!normal.Unitize() || std::fabs(height * normal) <= tolerance ||
	std::fabs(height * axis) > roundoff || std::fabs(rim.a * normal) > roundoff ||
	std::fabs(base.a * axis) > roundoff || std::fabs(rim.a * axis) > roundoff ||
	ON_CrossProduct(axis, base.b).Length() > roundoff ||
	ON_CrossProduct(axis, rim.b).Length() > roundoff ||
	base.a * rim.a <= 0.0 || base.b * rim.b <= 0.0 ||
	std::min({base.a.Length(), base.b.Length(), rim.a.Length(), rim.b.Length()}) <= tolerance)
	return false;

    const ON_Interval u = a->Domain(0);
    const double v = a->Domain(1)[common];
    const ON_Interval halves[] = {ON_Interval(u.Min(), u.Mid()), ON_Interval(u.Mid(), u.Max())};
    const ON_Interval &half = halves[base.b * axis < 0.0 ? 0 : 1];
    ON_NurbsSurface strip(*a);
    ON_NurbsCurve model, uv;
    if (!strip.Trim(0, half) ||
	!planar_ruled_section(strip, 1, ON_Plane(middle, axis), roundoff, model, uv))
	return false;

    ON_NurbsCurve reflected(uv);
    ON_Xform mirror(1.0);
    mirror[0][0] = -1.0;
    mirror[0][3] = u.Min() + u.Max();
    if (!reflected.Transform(mirror))
	return false;

    // The cross product of the normals reverses across each contact.
    // Split the rim there and orient all three arcs in their interiors.
    constexpr double interior = 0.5;
    ON_ClassArray<ON_SSX_EVENT> pending;
    for (const ON_Interval &arc : halves) {
	std::unique_ptr<ON_Curve> edge(a->IsoCurve(0, v));
	if (!edge || !edge->Trim(arc))
	    return false;
	const ON_LineCurve line(ON_2dPoint(arc.Min(), v), ON_2dPoint(arc.Max(), v));
	if (set_ssx_event_from_curves(pending.AppendNew(), edge.release(),
		line.DuplicateCurve(), line.DuplicateCurve(), a, b, true, interior))
	    return false;
    }
    if (set_ssx_event_from_curves(pending.AppendNew(), model.DuplicateCurve(),
	    uv.DuplicateCurve(), reflected.DuplicateCurve(), a, b, true, interior))
	return false;
    return append_section_events(events, pending);
}


static double
quadrant_fraction(double angle)
{
    // Invert a rational quadratic quadrant by the half-angle formula.
    const int quadrant = std::min(3, static_cast<int>(angle / M_PI_2));
    const double half = 0.5 * (angle - quadrant * M_PI_2);
    const double t = std::sin(half) / (std::sin(half) + std::sin(M_PI_4 - half));
    return 0.25 * (quadrant + t);
}


static double
quadrant_fraction(double cosine, double sine)
{
    const double angle = std::atan2(sine, cosine);
    return quadrant_fraction(angle < 0.0 ? angle + 2.0 * ON_PI : angle);
}


// The two intersections of circular rails may be close enough for
// a curve walk to miss both. Strict triangle inequalities certify
// two transverse crossings even when the normals appear parallel.
static bool
circular_crossings(const ON_Surface *first, const ON_Surface *second,
    const ON_3dVector &axis, double roundoff, ON_2dPointArray &parameters)
{
    const auto circle = [&](const ON_Surface *surface, Rail &rail) {
	const ON_NurbsSurface *wall = elliptical_strip(surface);
	return wall && rail.load(*wall, 0, roundoff) && rail.circular(axis, roundoff);
    };
    Rail a, b;
    if (!circle(first, a) || !circle(second, b))
	return false;

    ON_3dVector along = b.center - a.center;
    along -= (axis * along) * axis;
    const double distance = along.Length(), r = a.a.Length(), s = b.a.Length();
    if (distance >= r + s - roundoff || distance <= std::fabs(r - s) + roundoff ||
	!along.Unitize())
	return false;

    // Factor the differences of squares to retain the short chord
    // near either internal or external tangency.
    const double t = 0.5 * (distance + (r - s) * (r + s) / distance);
    if (std::fabs(t) >= r)
	return false;
    const double half = std::sqrt((r - t) * (r + t));
    if (!std::isfinite(half) || half <= roundoff)
	return false;
    const ON_3dVector offset = half * ON_CrossProduct(axis, along);
    for (int sign : {-1, 1}) {
	const ON_3dVector p = t * along + sign * offset;
	const ON_3dVector q = p - distance * along;
	ON_2dPoint &hit = parameters.AppendNew();
	hit.x = first->Domain(0).ParameterAt(quadrant_fraction(p * a.a, p * a.b));
	hit.y = second->Domain(0).ParameterAt(quadrant_fraction(q * b.a, q * b.b));
    }
    return true;
}


// Slice parallel to both ruling directions. Each extruded ellipse
// supplies two straight lines in a slice. Intersect all four pairs
// independently. When the projected radii are nearly equal a walk
// based on proximity can switch pairs at a turn, even though the
// intersection curves never meet.
struct Profile : Rail {
    const ON_NurbsSurface *surface;
    ON_3dVector ruling;
    double offset, x, y, radius;
    int side;
    double reference;

    bool load(const ON_Surface *input, double tolerance)
    {
	surface = elliptical_strip(input);
	ON_3dPoint p, top;
	if (!surface || !Rail::load(*surface, 0, tolerance) ||
	    !surface->GetCV(0, 0, p) || !surface->GetCV(0, 1, top))
	    return false;
	ruling = top - p;
	return matches(*surface, 1, center + ruling, tolerance);
    }

    void project(const ON_3dVector &normal, const ON_3dPoint &origin)
    {
	offset = (center - origin) * normal;
	x = a * normal;
	y = b * normal;
	radius = std::hypot(x, y);
    }

    // Resolve the projected component and its perpendicular from
    // the distances to the lower and upper support planes.
    ON_3dPoint generator(double below, double above, double &fraction) const
    {
	const double along = (below - above) / (2.0 * radius);
	const double across = side * std::sqrt(below * above) / radius;
	const double cosine = (along * x - across * y) / radius;
	const double sine = (along * y + across * x) / radius;
	fraction = quadrant_fraction(cosine, sine);
	return center + cosine * a + sine * b;
    }

    ON_3dPoint parameter(double fraction, double height) const
    {
	// Each branch spans at most half a turn. Choose the seam copy
	// that shares a parameter rectangle with the interior sample.
	if (std::fabs(fraction - reference) > 0.5)
	    fraction = reference < 0.5 ? 0.0 : 1.0;
	return uv(fraction, height);
    }

    ON_3dPoint uv(double fraction, double height) const
    {
	return ON_3dPoint(surface->Domain(0).ParameterAt(fraction),
	    surface->Domain(1).ParameterAt(height), 0.0);
    }
};


// Synchronize the space curve and both parameter curves. Each
// section supplies an analytic sample at a common parameter value.
struct Sample {
    ON_3dPoint model, uv1, uv2;
};

struct SectionFit {
    static constexpr size_t max_segments = 4096;
    static constexpr int max_depth = 22;
    const ON_Surface &first, &second;
    double tolerance, first_lift, second_lift;

    SectionFit(const ON_Surface &a, const ON_Surface &b, double limit)
	: first(a), second(b), tolerance(section_fit_fraction * limit),
	  first_lift(tolerance), second_lift(tolerance) {}

    template <typename Evaluate>
    bool fit(const Evaluate &sample, const ON_Interval &span, int depth,
	std::vector<SectionCurveSegment> &segments) const
    {
	// Bound subdivision as for the other analytic sections. No
	// events are published if any branch fails to resolve.
	if (depth > max_depth || segments.size() >= max_segments)
	    return false;
	const Sample a = sample(span.Min());
	const Sample b = sample(span.ParameterAt(1.0 / 3.0));
	const Sample c = sample(span.ParameterAt(2.0 / 3.0));
	const Sample d = sample(span.Max());
	if (!a.model.IsValid() || !b.model.IsValid() || !c.model.IsValid() || !d.model.IsValid())
	    return false;
	SectionCurveSegment piece;
	piece.model_curve.reset(section_cubic_curve(
	    a.model, b.model, c.model, d.model, span, 3));
	piece.first_curve.reset(section_cubic_curve(
	    a.uv1, b.uv1, c.uv1, d.uv1, span, 2));
	piece.second_curve.reset(section_cubic_curve(
	    a.uv2, b.uv2, c.uv2, d.uv2, span, 2));
	if (!piece.model_curve || !piece.first_curve || !piece.second_curve)
	    return false;

	// Check between interpolation sites on the model and both surfaces.
	for (double fraction : {1.0 / 6.0, 0.5, 5.0 / 6.0}) {
	    const double t = span.ParameterAt(fraction);
	    const ON_3dPoint p = piece.model_curve->PointAt(t);
	    const ON_3dPoint u = piece.first_curve->PointAt(t);
	    const ON_3dPoint v = piece.second_curve->PointAt(t);
	    if (p.DistanceTo(sample(t).model) <= tolerance &&
		p.DistanceTo(first.PointAt(u.x, u.y)) <= first_lift &&
		p.DistanceTo(second.PointAt(v.x, v.y)) <= second_lift)
		continue;
	    return fit(sample, ON_Interval(span.Min(), span.Mid()), depth + 1, segments) &&
		fit(sample, ON_Interval(span.Mid(), span.Max()), depth + 1, segments);
	}
	segments.push_back(std::move(piece));
	return true;
    }

    template <typename Evaluate>
    bool append(ON_ClassArray<ON_SSX_EVENT> &events, const ON_Interval &span,
	const Evaluate &sample, double orientation_fraction = 0.0) const
    {
	std::vector<SectionCurveSegment> segments;
	std::unique_ptr<ON_Curve> model, uv1, uv2;
	return fit(sample, span, 0, segments) &&
	    join_section_segments(segments, model, uv1, uv2) &&
	    !set_ssx_event_from_curves(events.AppendNew(), model.release(),
		uv1.release(), uv2.release(), &first, &second, true, orientation_fraction);
    }
};


// The latitude of a rational sphere runs from the south pole to
// the north pole over two quadratic quadrants.
static ON_2dPoint
ellipsoid_uv(const ON_NurbsSurface &shell, const ON_3dVector &w, double longitude)
{
    const double latitude = 2.0 * quadrant_fraction(std::atan2(std::hypot(w.x, w.y), -w.z));
    return ON_2dPoint(shell.Domain(0).ParameterAt(longitude), shell.Domain(1).ParameterAt(latitude));
}


struct EllipsoidFrame {
    ON_3dPoint origin;
    ON_3dVector dual_x, dual_y, dual_z;
    double inverse_scale;

    ON_3dVector unit_coordinates(const ON_3dVector &p) const
    {
	return ON_3dVector(p * dual_x, p * dual_y, p * dual_z);
    }

    bool load(const ON_NurbsSurface &shell, double tolerance, double model_roundoff)
    {
	Rail equator;
	ON_3dVector pole;
	if (!ellipsoid_frame(shell, model_roundoff, equator, pole))
	    return false;

	// The stored axes need not be exactly perpendicular. Use the
	// reciprocal basis and bound the resulting coordinate error.
	origin = equator.center;
	dual_x = ON_CrossProduct(equator.b, pole);
	dual_y = ON_CrossProduct(pole, equator.a);
	dual_z = ON_CrossProduct(equator.a, equator.b);
	const double determinant = dual_x * equator.a;
	const double area = std::max({dual_x.Length(), dual_y.Length(), dual_z.Length()});
	if (!(std::fabs(determinant) > tolerance * area))
	    return false;
	dual_x /= determinant;
	dual_y /= determinant;
	dual_z /= determinant;
	inverse_scale = area / std::fabs(determinant);
	return true;
    }
};


// The two sphere hits on a ruling coalesce where its squared half
// chord vanishes. Isolate those turns, both end rims and the sphere
// seam before fitting. A walk starting on either rim may otherwise
// miss almost the entire intersection of nearly tangent surfaces.
struct SphereSection {
    using Quadratic = std::array<double, 3>;
    using Quartic = std::array<double, 5>;
    // Each coefficient combines up to three weighted dot products.
    static constexpr double coefficient_roundoff = 64.0 * ON_EPSILON;

    // Sign variations bound the number of roots inside a Bernstein
    // interval. Leave multiple or unresolved roots to the general SSI.
    static bool roots(Quartic p, double a, double b, std::vector<double> &out)
    {
	int changes = 0, sign = 0;
	for (double c : p) {
	    if (!std::isfinite(c))
		return false;
	    const int next = (c > 0.0) - (c < 0.0);
	    if (!next)
		continue;
	    if (sign && sign != next)
		++changes;
	    sign = next;
	}
	if (!changes)
	    return sign != 0;
	const double mid = 0.5 * (a + b);
	if (b - a <= ON_EPSILON) {
	    if (changes != 1)
		return false;
	    out.push_back(mid);
	    return true;
	}
	Quartic left, right;
	for (int i = 0; i <= 4; ++i) {
	    left[i] = p[0];
	    right[4-i] = p[4-i];
	    for (int j = 0; j < 4-i; ++j)
		p[j] = 0.5 * (p[j] + p[j+1]);
	}
	// A root exactly at subdivision belongs to neither open half.
	if (ZERO(p[0]))
	    out.push_back(mid);
	return roots(left, a, mid, out) && roots(right, mid, b, out);
    }

    enum Boundary { PROFILE_SEAM, TURN, BASE, TOP, MERIDIAN, POLE };
    struct Cut {
	double u;
	Boundary boundary;
	bool rising; // sign of the seam-plane crossing in increasing u
    };

    Profile strip;
    SpheroidRevolutionGeometry sphere;
    const ON_NurbsSurface *ellipsoid = nullptr;
    EllipsoidFrame frame;
    ON_3dVector axis, seam, meridian;
    double length, roundoff;
    std::vector<Cut> cuts[2];

    struct Span {
	Quartic chord;
	Quadratic height, plane;
	Quadratic weights = {1.0, std::sqrt(0.5), 1.0};
    };
    static constexpr int quadrants = 4;
    Span spans[quadrants];
    int span_count = quadrants;
    bool check_meridian = true;

    struct Ruling {
	double height, plane, chord;
    };

    // De Casteljau's penultimate row also gives the derivative.
    static double evaluate(Quartic p, double t, double *derivative = nullptr)
    {
	for (int i = 4; i > 1; --i)
	    for (int j = 0; j < i; ++j)
		p[j] = (1.0 - t) * p[j] + t * p[j+1];
	if (derivative)
	    *derivative = 4.0 * (p[1] - p[0]);
	return (1.0 - t) * p[0] + t * p[1];
    }

    Ruling ruling(double u) const
    {
	const double s = span_count * u;
	const int index = std::min(span_count - 1, static_cast<int>(s));
	const double t = s - index, r = 1.0 - t;
	const auto &span = spans[index];
	const auto &weights = span.weights;
	const double w = r*r*weights[0] + 2*r*t*weights[1] + t*t*weights[2];
	const auto quadratic = [&](const Quadratic &p) {
	    return (r*r*p[0] + 2*r*t*p[1] + t*t*p[2]) / w;
	};
	return {quadratic(span.height), quadratic(span.plane), evaluate(span.chord, t) / (w*w)};
    }

    bool add_cut(double u, Boundary boundary, double slope, double derivative)
    {
	if (boundary == TURN) {
	    for (auto &branch : cuts)
		branch.push_back({u, TURN, false});
	    return true;
	}

	const Ruling line = ruling(u);
	if (boundary != MERIDIAN) {
	    const double h = line.height + (boundary == TOP ? length : 0.0);
	    if (std::fabs(h) <= roundoff || line.chord < 0.0)
		return false;
	    cuts[h > 0.0].push_back({u, boundary, false});
	    return true;
	}

	// The seam plane contains two meridians. Keep only the forward
	// half and the branch satisfying the unsquared plane equation.
	if (line.chord < 0.0)
	    return ZERO(slope);
	for (int side : {-1, 1}) {
	    if (!ZERO(slope) && side * line.plane * slope > 0.0)
		continue;
	    const double z = side * std::sqrt(line.chord);
	    const double height = (z - line.height) / length;
	    if (height < 0.0 || height > 1.0)
		continue;
	    const auto uv = strip.uv(u, height);
	    const auto p = strip.surface->PointAt(uv.x, uv.y);
	    const double radial = ellipsoid ? frame.unit_coordinates(p - frame.origin).x :
		(p - sphere.center) * meridian;
	    if (!p.IsValid() || std::fabs(line.plane + slope*z) > roundoff)
		return false;
	    if (std::fabs(radial) <= roundoff) {
		// A ruling through the rotation axis meets both halves
		// of the meridian plane. Split at the pole so each arc
		// can use its own limiting longitude.
		if (ellipsoid || !ZERO(slope) ||
		    ON_CrossProduct(strip.ruling, sphere.axis_direction).Length() > roundoff)
		    return false;
		cuts[side > 0].push_back({u, POLE, false});
		continue;
	    }
	    if (radial < 0.0)
		continue;
	    // At the root the other factor equals twice the plane offset.
	    const bool rising = ZERO(slope) ? derivative > 0.0 : derivative * line.plane > 0.0;
	    cuts[side > 0].push_back({u, MERIDIAN, rising});
	}
	return true;
    }

    bool load(const ON_Surface *wall, const ON_Surface *other, double tolerance)
    {
	if (!ON_RevSurface::Cast(other) || !ON_NurbsSurface::Cast(wall))
	    return false;
	const double scale = std::max(ruled_coordinate_scale(*wall), ruled_coordinate_scale(*other));
	roundoff = ruled_identity_tolerance(scale, tolerance);
	return strip.load(wall, roundoff) && spheroid_quadrants(other, tolerance, sphere) &&
	    !sphere.pole_side;
    }

    bool spherical() const
    {
	return std::fabs(sphere.radial_radius - sphere.axial_radius) <= roundoff;
    }

    // After trimming, a rail need no longer contain a whole quadrant.
    // Verify the translation in homogeneous coordinates before using
    // the same profile parameter on both ends of each ruling.
    bool load_span(const ON_NurbsSurface &patch, int start, double tolerance, ON_3dPoint (&base)[3])
    {
	for (int i = 0; i < 3; ++i) {
	    ON_3dPoint top;
	    const double weight = patch.Weight(start + i, 0);
	    if (!(weight > 0.0) || !std::isfinite(weight) ||
		    !(std::fabs(weight - patch.Weight(start + i, 1)) <= ON_EPSILON * weight) ||
		    !patch.GetCV(start + i, 0, base[i]) || !patch.GetCV(start + i, 1, top) ||
		    !base[i].IsValid() || !top.IsValid())
		return false;
	    if (i == 0)
		strip.ruling = top - base[i];
	    else if ((top - base[i] - strip.ruling).Length() > tolerance)
		return false;
	    spans[0].weights[i] = weight;
	}
	// The projected control polygon must progress along its
	// chord. This excludes folded and collapsed patches.
	ON_3dVector direction = strip.ruling;
	if (!direction.Unitize())
	    return false;
	ON_3dVector forward = base[2] - base[0];
	forward -= (direction * forward) * direction;
	if (!forward.Unitize() || (base[1] - base[0]) * forward <= tolerance ||
		(base[2] - base[1]) * forward <= tolerance)
	    return false;
	return true;
    }

    bool load_arc(const ON_Surface *wall, double tolerance)
    {
	ON_3dPoint base[3];
	const auto *patch = ON_NurbsSurface::Cast(wall);
	if (!patch || !quadratic_quadrants(*patch, 0, 1) ||
		patch->Degree(1) != 1 || patch->CVCount(1) != 2 ||
		!load_span(*patch, 0, tolerance, base))
	    return false;
	strip.surface = patch;
	span_count = 1;
	return true;
    }

    bool load_frame(const ON_Surface *wall, const ON_Surface *other, double tolerance,
	double &model_roundoff)
    {
	ellipsoid = ON_NurbsSurface::Cast(other);
	bool whole;
	if (!ellipsoid || !ellipsoid_quadrants(*ellipsoid, whole) || !whole)
	    return false;
	const double scale = std::max(ruled_coordinate_scale(*wall), ruled_coordinate_scale(*other));
	model_roundoff = ruled_identity_tolerance(scale, tolerance);
	if (!frame.load(*ellipsoid, tolerance, model_roundoff))
	    return false;
	roundoff = model_roundoff * frame.inverse_scale;
	return true;
    }

    // Divide the Bernstein coefficients of 1 - |p(t)|^2 by the
    // corresponding coefficients of the squared weight polynomial.
    // Only the middle coefficient mixes different products of weights.
    bool outside_disk(const ON_3dPoint (&base)[3]) const
    {
	ON_3dVector direction = frame.unit_coordinates(strip.ruling);
	if (!direction.Unitize())
	    return false;
	ON_3dVector p[3];
	const auto &w = spans[0].weights;
	for (int i = 0; i < 3; ++i) {
	    if (!(w[i] >= ON_EPSILON && w[i] <= 1.0 / ON_EPSILON))
		return false;
	    const ON_3dVector offset = frame.unit_coordinates(base[i] - frame.origin);
	    p[i] = offset - (offset * direction) * direction;
	}
	const double a = w[0] * w[2], b = 2.0 * w[1] * w[1];
	const double middle = (a * (1.0 - p[0] * p[2]) + b * (1.0 - p[1] * p[1])) / (a + b);
	bool strict = false;
	for (double value : {1.0 - p[0]*p[0], 1.0 - p[0]*p[1], middle,
		1.0 - p[1]*p[2], 1.0 - p[2]*p[2]}) {
	    if (!std::isfinite(value) || value > coefficient_roundoff)
		return false;
	    strict |= value < -coefficient_roundoff;
	}
	return strict;
    }

    // A ruling misses the unit sphere when its perpendicular offset
    // has length greater than one. If all Bernstein coefficients have
    // that sign and at least one is strict, the entire open span misses.
    // Isolated contacts at span ends need no Boolean section. A shared
    // rim has no strict coefficient and stays on the intersection path.
    bool outside_ellipsoid(const ON_Surface *wall, const ON_Surface *other, double tolerance)
    {
	const auto *patch = ON_NurbsSurface::Cast(wall);
	if (!patch || patch->Degree(0) != 2 || patch->Degree(1) != 1 ||
	    patch->CVCount(1) != 2 || patch->CVCount(0) % 2 != 1)
	    return false;
	double model_roundoff;
	if (!load_frame(wall, other, tolerance, model_roundoff))
	    return false;
	for (int start = 0; start < patch->CVCount(0) - 1; start += 2) {
	    ON_3dPoint base[3];
	    if (patch->KnotMultiplicity(0, start) != 2 ||
		patch->KnotMultiplicity(0, start + 2) != 2 ||
		!load_span(*patch, start, model_roundoff, base) || !outside_disk(base))
		return false;
	}
	return true;
    }

    // An affine map preserves both the rail parameters and the
    // fraction along a ruling. Solve for them on the unit sphere,
    // then evaluate and fit the original wall in model coordinates.
    bool load_ellipsoid(const ON_Surface *wall, const ON_Surface *other, double tolerance)
    {
	double model_roundoff;
	if (!load_frame(wall, other, tolerance, model_roundoff) ||
	    (!strip.load(wall, model_roundoff) && !load_arc(wall, model_roundoff)))
	    return false;
	strip.ruling = frame.unit_coordinates(strip.ruling);
	if (span_count == quadrants) {
	    strip.a = frame.unit_coordinates(strip.a);
	    strip.b = frame.unit_coordinates(strip.b);
	    // Only the forward half of the meridian plane is a seam.
	    // If the whole wall lies behind it, a quadrant endpoint on
	    // the opposite meridian must not disqualify the section.
	    const double support = std::max(0.0, strip.ruling.x) + std::hypot(strip.a.x, strip.b.x);
	    check_meridian = frame.unit_coordinates(strip.center - frame.origin).x + support >= -roundoff;
	}
	return true;
    }

    bool initialize()
    {
	axis = strip.ruling;
	length = axis.Length();
	if (length <= roundoff || !axis.Unitize())
	    return false;
	if (span_count == quadrants &&
		std::fabs(ON_CrossProduct(strip.a, strip.b) * axis) <=
		roundoff * std::max(strip.a.Length(), strip.b.Length()))
	    return false;
	// For parallel rulings, stretching just the axial distances
	// turns a spheroid into a sphere. The projected rail and the
	// fraction along a ruling are unchanged. Fit in model space.
	double stretch = 1.0;
	if (!ellipsoid && !spherical()) {
	    if (ON_CrossProduct(strip.ruling, sphere.axis_direction).Length() > roundoff)
		return false;
	    stretch = sphere.radial_radius / sphere.axial_radius;
	    length *= stretch;
	}
	if (ellipsoid) {
	    // Longitude starts at +X in unit coordinates. Use the
	    // same meridian equation as for a sphere of revolution.
	    seam = ON_3dVector::YAxis;
	} else {
	    const double angle = sphere.angle_domain.Min();
	    meridian = std::cos(angle)*sphere.radial_direction + std::sin(angle)*sphere.azimuthal_direction;
	    seam = ON_CrossProduct(sphere.axis_direction, meridian);
	}
	const double slope = seam * axis;
	const double r = ellipsoid ? 1.0 : sphere.radial_radius;
	const double guard = coefficient_roundoff * r*r;
	for (int k = 0; k < span_count; ++k) {
	    Span &span = spans[k];
	    const Quadratic &weights = span.weights;
	    ON_3dVector projected[3];
	    for (int i = 0; i < 3; ++i) {
		ON_3dPoint cv;
		if (!strip.surface->GetCV(2*k + i, 0, cv))
		    return false;
		ON_3dVector offset = ellipsoid ? frame.unit_coordinates(cv - frame.origin) :
		    cv - sphere.center;
		offset *= weights[i];
		span.height[i] = offset * axis;
		projected[i] = offset - span.height[i]*axis;
		span.height[i] *= stretch;
		span.plane[i] = projected[i] * seam;
	    }

	    // With homogeneous offset p perpendicular to the ruling,
	    // D = r^2 w^2 - p.p. The ends solve D = h^2, and the seam
	    // solves p.seam = +/- slope sqrt(D). For parallel rulings
	    // keep the unsquared plane equation to avoid double roots.
	    Quartic base = {}, top = {}, plane = {};
	    span.chord.fill(0.0);
	    for (int i = 0; i < 3; ++i) {
		for (int j = 0; j < 3; ++j) {
		    const int m = i+j;
		    const double factor = ON_BinomialCoefficient(i, 2-i) *
			ON_BinomialCoefficient(j, 2-j) / ON_BinomialCoefficient(m, 4-m);
		    const double chord = r*r*weights[i]*weights[j] - projected[i]*projected[j];
		    const double a = span.height[i], b = span.height[j];
		    span.chord[m] += factor * chord;
		    base[m] += factor * (chord - a*b);
		    top[m] += factor * (chord - (a+length*weights[i])*(b+length*weights[j]));
		    plane[m] += factor * (ZERO(slope) ? r*span.plane[i]*weights[j] :
			span.plane[i]*span.plane[j] - slope*slope*chord);
		}
	    }

	    for (Boundary boundary : {TURN, BASE, TOP, MERIDIAN}) {
		if (boundary == MERIDIAN && !check_meridian)
		    continue;
		Quartic p = boundary == TURN ? span.chord :
		    boundary == BASE ? base : boundary == TOP ? top : plane;
		// For a ruling parallel to the seam plane the meridian
		// polynomial is unsquared. The complete ellipse has
		// matching first derivatives at consecutive quadrants.
		// Count a transverse knot once, on the outgoing span.
		if (std::fabs(p.front()) <= guard || std::fabs(p.back()) <= guard) {
		    if (boundary != MERIDIAN || !ZERO(slope) || span_count != quadrants)
			return false;
		    if (std::fabs(p.front()) <= guard) {
			if (std::fabs(p[1]) <= guard ||
			    !add_cut(double(k) / span_count, boundary, slope, p[1]))
			    return false;
			p.front() = 0.0;
		    }
		    if (std::fabs(p.back()) <= guard) {
			if (std::fabs(p[3]) <= guard)
			    return false;
			p.back() = 0.0;
		    }
		}
		std::vector<double> zeros;
		if (!roots(p, 0.0, 1.0, zeros))
		    return false;
		for (double t : zeros) {
		    const double u = (k + t) / span_count;
		    double derivative;
		    evaluate(p, t, &derivative);
		    if (u <= double(k) / span_count || u >= double(k+1) / span_count ||
			std::fabs(derivative) <= guard ||
			!add_cut(u, boundary, slope, derivative))
			return false;
		}
	    }
	}
	return true;
    }

    bool parameters(const ON_3dPoint &p, const Cut *end, bool start, double tolerance,
	ON_2dPoint &uv) const
    {
	const int rotation = ellipsoid ? 0 : sphere.rotation_direction;
	const ON_Interval domain = ellipsoid ? ellipsoid->Domain(rotation) :
	    sphere.full_domains[rotation];
	if (end && end->boundary == POLE) {
	    // The radial vector vanishes. The transverse derivative
	    // along the rail gives the one-sided direction instead.
	    const auto q = strip.uv(end->u, 0.0);
	    ON_3dPoint base;
	    ON_3dVector du, dv;
	    if (!strip.surface->Ev1Der(q.x, q.y, base, du, dv))
		return false;
	    if (!start)
		du.Reverse();
	    double angle = std::atan2(du * seam, du * meridian);
	    if (angle < 0.0)
		angle += 2.0 * ON_PI;
	    uv[rotation] = domain.ParameterAt(angle / (2.0 * ON_PI));
	    const int profile = sphere.profile_direction;
	    for (int i : {0, 1}) {
		uv[profile] = sphere.full_domains[profile][i];
		if (sphere.revolution->PointAt(uv.x, uv.y).DistanceTo(p) <= roundoff)
		    return true;
	    }
	    return false;
	}
	if (ellipsoid) {
	    const ON_3dVector w = frame.unit_coordinates(p - frame.origin);
	    uv = ellipsoid_uv(*ellipsoid, w, quadrant_fraction(w.x, w.y));
	    if (!uv.IsValid())
		return false;
	} else if (!meridian_surface_parameter(sphere, p, domain.Mid(), tolerance, uv)) {
	    return false;
	}
	if (!end || end->boundary != MERIDIAN)
	    return true;
	uv[rotation] = end->rising == start ? domain.Min() : domain.Max();
	const ON_Surface *surface = ellipsoid ? static_cast<const ON_Surface *>(ellipsoid) :
	    sphere.revolution;
	return surface->PointAt(uv.x, uv.y).DistanceTo(p) <= tolerance;
    }

    bool append(ON_ClassArray<ON_SSX_EVENT> &events, const SectionFit &fit, bool reverse)
    {
	for (int side : {-1, 1}) {
	    auto &branch = cuts[side > 0];
	    // At a common seam both profile endpoints need the
	    // meridian's crossing direction to select longitude.
	    const auto start = std::find_if(branch.begin(), branch.end(), [](const Cut &cut) {
		return (cut.boundary == MERIDIAN || cut.boundary == POLE) && ZERO(cut.u);
	    });
	    if (start != branch.end()) {
		branch.push_back({1.0, start->boundary, start->rising});
	    } else {
		branch.push_back({0.0, PROFILE_SEAM, false});
		branch.push_back({1.0, PROFILE_SEAM, false});
	    }
	    std::sort(branch.begin(), branch.end(), [](Cut a, Cut b) { return a.u < b.u; });
	    for (size_t i = 1; i < branch.size(); ++i) {
		const Cut a = branch[i-1], b = branch[i];
		const ON_Interval part(a.u, b.u);
		if (!part.IsIncreasing())
		    return false;
		const Ruling middle = ruling(part.Mid());
		if (middle.chord < 0.0)
		    continue;
		const double h = side * std::sqrt(middle.chord) - middle.height;
		if (h < 0.0 || h > length)
		    continue;
		const auto sample = [&](double t) -> Sample {
		    // Quadratic approach cancels the square root singularity
		    // in the height at a simple turn.
		    double v = t;
		    if (a.boundary == TURN && b.boundary == TURN)
			v = 0.5 * (1.0 - std::cos(ON_PI*t));
		    else if (a.boundary == TURN)
			v = t*t;
		    else if (b.boundary == TURN)
			v = t*(2.0-t);
		    const double u = part.ParameterAt(v);
		    const Ruling line = ruling(u);
		    const Cut *end = t <= 0.0 ? &a : t >= 1.0 ? &b : nullptr;
		    const double z = end && end->boundary == TURN ? 0.0 :
			side * std::sqrt(std::max(0.0, line.chord));
		    const double height = end && end->boundary == BASE ? 0.0 :
			end && end->boundary == TOP ? 1.0 : (z - line.height) / length;
		    const auto uv = strip.uv(u, height);
		    const Sample invalid = {ON_3dPoint::UnsetPoint, uv, uv};
		    if (!(height >= 0.0 && height <= 1.0) || (!end && line.chord < 0.0))
			return invalid;
		    const ON_3dPoint p = strip.surface->PointAt(uv.x, uv.y);
		    ON_2dPoint st;
		    if (!parameters(p, end, end == &a, fit.tolerance, st))
			return invalid;
		    return {p, reverse ? ON_3dPoint(st) : uv, reverse ? uv : ON_3dPoint(st)};
		};
		if (!fit.append(events, ON_Interval(0.0, 1.0), sample, 0.5))
		    return false;
	    }
	}
	return true;
    }
};


static bool
sphere_extrusion(const ON_Surface *a, const ON_Surface *b,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance)
{
    const bool revolution = ON_RevSurface::Cast(a) || ON_RevSurface::Cast(b);
    const bool reverse = revolution ? ON_RevSurface::Cast(a) != nullptr : a->Degree(1) == 2;
    const ON_Surface *wall = reverse ? b : a;
    const ON_Surface *shell = reverse ? a : b;
    SphereSection section;
    const bool loaded = revolution ? section.load(wall, shell, tolerance) :
	section.load_ellipsoid(wall, shell, tolerance);
    if (!loaded || !section.initialize())
	return false;
    ON_ClassArray<ON_SSX_EVENT> pending;
    return section.append(pending, SectionFit(*a, *b, tolerance), reverse) &&
	append_section_events(events, pending);
}


// Two aligned tapers can break through one another just before a
// common end plane. In each parallel slice let (a cos u, b sin u)
// be the inner ellipse and A,B the outer radii. The center offset
// h is along A. With c = cos u, the crossing equation is
//
//     ((h + a c) / A)^2 + (b / B)^2 (1 - c^2) = 1.
//
// At a simple discriminant zero the two roots join. Follow both
// halves of each curve in one parameter, including that turn.
struct TaperSlice {
    double A, B, a, b, h;

    double discriminant() const
    {
	const double p = h*b*B;
	return p*p - (A*b - a*B)*(A*b + a*B)*(B - b)*(B + b);
    }

    double cosine(int sign) const
    {
	const double root = std::sqrt(std::max(0.0, discriminant()));
	return (h*a*B*B + sign*A*root) / ((A*b - a*B)*(A*b + a*B));
    }
};


// Clear the positive denominators of the discriminant to get
// h^2 b^2 B^2 - (B^2 - b^2)(A^2 b^2 - a^2 B^2). Each length is
// linear in height. Multiply its degree-two squares in Bernstein
// form, retaining the binomial weights since only signs matter.
// One sign variation proves a single turn in the open interval.
static bool
single_taper_turn(const TaperSlice (&ends)[2])
{
    const auto square = [](double a, double b) {
	return std::array<double, 3>{a*a, 2.0*a*b, b*b};
    };
    const auto A = square(ends[0].A, ends[1].A);
    const auto B = square(ends[0].B, ends[1].B);
    const auto a = square(ends[0].a, ends[1].a);
    const auto b = square(ends[0].b, ends[1].b);
    const auto h = square(ends[0].h, ends[1].h);
    std::array<double, 7> coeff = {}, scale = {};
    for (int i = 0; i <= 2; ++i) {
	for (int j = 0; j <= 2; ++j) {
	    for (int k = 0; k <= 2; ++k) {
		const double offset = h[i]*b[j]*B[k];
		const double outer = A[j]*b[k], inner = a[j]*B[k];
		coeff[i+j+k] += offset - (B[i] - b[i])*(outer - inner);
		scale[i+j+k] += std::fabs(offset) + (B[i] + b[i])*(outer + inner);
	    }
	}
    }
    int changes = 0;
    for (size_t i = 0; i < coeff.size(); ++i) {
	// Decline signs that could be lost in the products and sums.
	if (!std::isfinite(scale[i]) || std::fabs(coeff[i]) <= ON_SQRT_EPSILON * scale[i])
	    return false;
	if (i && (coeff[i] > 0.0) != (coeff[i-1] > 0.0))
	    ++changes;
    }
    return changes == 1;
}


static bool
taper_section(const ON_Surface *first, const ON_Surface *second,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance)
{
    const auto *outer = elliptical_strip(first);
    const auto *inner = elliptical_strip(second);
    if (!outer || !inner)
	return false;
    const double scale = std::max(ruled_coordinate_scale(*outer), ruled_coordinate_scale(*inner));
    const double roundoff = ruled_identity_tolerance(scale, tolerance);
    Rail p[2], q[2];
    for (int i : {0, 1}) {
	if (!p[i].load(*outer, i, roundoff) || !q[i].load(*inner, i, roundoff))
	    return false;
    }
    const bool flip = p[0].a.Length() < q[0].a.Length();
    if (flip) {
	std::swap(outer, inner);
	std::swap(p, q);
    }
    ON_3dVector x = p[0].a, y = p[0].b;
    if (!x.Unitize() || !y.Unitize() ||
	std::fabs((p[1].center - p[0].center) * ON_CrossProduct(x, y)) <= tolerance)
	return false;
    TaperSlice ends[2];
    for (int i : {0, 1}) {
	const ON_3dVector offset = q[i].center - p[i].center;
	auto &e = ends[i];
	e = {p[i].a * x, p[i].b * y, q[i].a * x, q[i].b * y, offset * x};
	if (std::min(e.a, e.b) <= tolerance ||
	    e.A - e.a <= std::fabs(e.h) + tolerance || e.B - e.b <= tolerance ||
	    (p[i].a - e.A*x).Length() > roundoff || (p[i].b - e.B*y).Length() > roundoff ||
	    (q[i].a - e.a*x).Length() > roundoff || (q[i].b - e.b*y).Length() > roundoff ||
	    (offset - e.h*x).Length() > roundoff)
	    return false;
    }

    // The poles stay strictly inside by linear interpolation. Two
    // crossings at the rim therefore cannot leave the cosine domain
    // or pass through a parameter seam before they meet at the turn.
    const int rim = ends[1].discriminant() > 0.0 ? 1 : 0;
    const auto &edge = ends[rim];
    if (edge.discriminant() <= 0.0 || ends[1 - rim].discriminant() >= 0.0 ||
	edge.A*edge.b <= edge.a*edge.B || !single_taper_turn(ends) ||
	edge.cosine(-1) <= -1.0 || edge.cosine(1) >= 1.0)
	return false;

    const auto slice = [&](double t) {
	const auto &l = ends[0], &r = ends[1];
	const double s = 1.0 - t;
	return TaperSlice{s*l.A + t*r.A, s*l.B + t*r.B, s*l.a + t*r.a,
	    s*l.b + t*r.b, s*l.h + t*r.h};
    };
    // Keep the negative and positive ends of the bracket in that
    // order even when the two surfaces run from tip to base.
    double low = 1 - rim, high = rim;
    while (std::fabs(high - low) > ON_EPSILON) {
	const double mid = 0.5 * (low + high);
	if (slice(mid).discriminant() > 0.0)
	    high = mid;
	else
	    low = mid;
    }
    const double turn = 0.5 * (low + high);
    const SectionFit fit(*first, *second, tolerance);
    ON_ClassArray<ON_SSX_EVENT> pending;
    for (int side : {-1, 1}) {
	const auto sample = [&](double u) -> Sample {
	    // Squared distance from the turn removes the square-root
	    // singularity in the slope of each branch.
	    const double t = (1.0 - u*u)*turn + u*u*rim;
	    const auto e = slice(t);
	    const double c = e.cosine((u > 0.0) - (u < 0.0));
	    if (!(std::fabs(c) < 1.0))
		return {ON_3dPoint::UnsetPoint, ON_3dPoint::UnsetPoint, ON_3dPoint::UnsetPoint};
	    const double s = side*std::sqrt(1.0 - c*c);
	    const double X = e.h + e.a*c, Y = e.b*s;
	    const ON_3dPoint point = p[0].center + t*(p[1].center - p[0].center) + X*x + Y*y;
	    ON_3dPoint a(outer->Domain(0).ParameterAt(quadrant_fraction(X/e.A, Y/e.B)),
		outer->Domain(1).ParameterAt(t), 0.0);
	    ON_3dPoint b(inner->Domain(0).ParameterAt(quadrant_fraction(c, s)),
		inner->Domain(1).ParameterAt(t), 0.0);
	    if (flip)
		std::swap(a, b);
	    return {point, a, b};
	};
	if (!fit.append(pending, ON_Interval(-1.0, 1.0), sample, 0.5))
	    return false;
    }
    return append_section_events(events, pending);
}


// Extrusions of the same ellipse can have slightly different ruling
// directions. In the plane of a rail, normalize the two ellipses to
// unit circles. Their center displacement varies linearly with height,
// so neither branch needs a solve along nearly parallel rulings.
static bool
translated_profiles(const ON_Surface *first, const ON_Surface *second,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance)
{
    if (first->Degree(0) != 2 || second->Degree(0) != 2 ||
	first->Degree(1) != 1 || second->Degree(1) != 1)
	return false;
    const double scale = std::max(ruled_coordinate_scale(*first), ruled_coordinate_scale(*second));
    const double roundoff = ruled_identity_tolerance(scale, tolerance);
    Profile a, b;
    if (!a.load(first, roundoff) || !b.load(second, roundoff) ||
	(a.a - b.a).Length() > roundoff || (a.b - b.b).Length() > roundoff)
	return false;

    ON_3dVector normal = ON_CrossProduct(a.a, a.b);
    const double area = normal.Length();
    if (!normal.Unitize())
	return false;
    const double ha = normal * a.ruling;
    const double hb = normal * b.ruling;
    const ON_3dVector base = b.center - a.center;
    const double start = normal * base;
    ON_Interval span;
    if (std::fabs(ha) <= roundoff || std::fabs(hb) <= roundoff ||
	!span.Intersection(ON_Interval(std::min(0.0, ha), std::max(0.0, ha)),
	    ON_Interval(std::min(start, start + hb), std::max(start, start + hb))) ||
	span.Length() <= roundoff)
	return false;

    // Use the dual basis so a skew pair of axes also maps to a circle.
    const ON_3dVector dx = ON_CrossProduct(a.b, normal) / area;
    const ON_3dVector dy = ON_CrossProduct(normal, a.a) / area;
    const auto offset = [&](double h) {
	const ON_3dVector d = base + ((h - start) / hb) * b.ruling - (h / ha) * a.ruling;
	return ON_2dVector(d * dx, d * dy);
    };
    const ON_2dVector lo = offset(span.Min()), hi = offset(span.Max());
    const double margin = roundoff * (dx.Length() + dy.Length());
    const double reach = std::max(lo.Length(), hi.Length());
    // Both crossings must persist without switching seam copies.
    // The +X seam of either rail lies on its peer if |d|^2 +/- 2d.x
    // vanishes. The three Bernstein coefficients of each quadratic
    // bound its sign over the entire interval, including the interior.
    if (reach >= 2.0 - margin)
	return false;
    for (int sign : {-1, 1}) {
	const double p = lo * lo + sign * 2.0 * lo.x;
	const double q = lo * hi + sign * (lo.x + hi.x);
	const double r = hi * hi + sign * 2.0 * hi.x;
	if (std::min({p, q, r}) <= margin && std::max({p, q, r}) >= -margin)
	    return false;
    }

    const SectionFit fit(*first, *second, tolerance);
    ON_ClassArray<ON_SSX_EVENT> pending;
    for (int side : {-1, 1}) {
	const auto sample = [&](double h) -> Sample {
	    const ON_2dVector d = offset(h);
	    const double r = d.Length();
	    // The perpendicular bisector labels both branches even if
	    // their section points are close to a quadrant boundary.
	    const double across = side * std::sqrt(1.0 - 0.25 * r * r) / r;
	    const double x = 0.5 * d.x - across * d.y;
	    const double y = 0.5 * d.y + across * d.x;
	    return {a.center + (h / ha) * a.ruling + x * a.a + y * a.b,
		a.uv(quadrant_fraction(x, y), h / ha),
		b.uv(quadrant_fraction(x - d.x, y - d.y), (h - start) / hb)};
	};
	if (!fit.append(pending, span, sample, 0.5))
	    return false;
    }
    return append_section_events(events, pending);
}


// Two crossing elliptical strips can taper along their common
// normal. In the plane perpendicular to that normal the two signed
// radial coordinates determine both ruling heights by a linear solve.
struct TaperRail : Rail {
    const ON_NurbsSurface *surface;
    ON_3dVector ruling;
    double radius, slope;
    double station, own_scale, peer_scale;

    bool load(const ON_NurbsSurface &input, double roundoff)
    {
	surface = &input;
	Rail top;
	if (!Rail::load(*surface, 0, roundoff) || !top.load(*surface, 1, roundoff) ||
	    (top.a - a).Length() > roundoff)
	    return false;
	ruling = top.center - center;
	radius = b.Length();
	const double end_radius = top.b.Length();
	slope = end_radius - radius;
	return radius > roundoff && end_radius > roundoff &&
	    (top.b - (end_radius / radius) * b).Length() <= roundoff;
    }

    bool project(const TaperRail &other, const ON_3dVector &normal, double roundoff)
    {
	if (ON_CrossProduct(b, normal).Length() > roundoff || std::fabs(a * normal) > roundoff)
	    return false;
	const ON_3dVector dual = ON_CrossProduct(other.ruling, normal);
	const double divisor = dual * ruling;
	if (std::fabs(divisor) <= roundoff * dual.Length())
	    return false;
	station = (other.center - center) * dual / divisor;
	own_scale = -(a * dual) / divisor;
	peer_scale = (other.a * dual) / divisor;
	// No section may run off a finite end.
	return std::min(station, 1.0 - station) > std::fabs(own_scale) + std::fabs(peer_scale) +
	    roundoff * dual.Length() / std::fabs(divisor);
    }

    double height(double u, double v) const { return station + own_scale*u + peer_scale*v; }
    double width(double u, double v) const { return radius + slope*height(u, v); }
    double variation() const { return std::fabs(slope) * (std::fabs(own_scale) + std::fabs(peer_scale)); }

    // The smaller profile supplies its angle. At fixed cosine u,
    // intersect this rail's width times sqrt(1-v^2) with the other
    // rail's linear height in v. On either half this is strictly
    // concave for the shallow slopes admitted below. Its endpoint
    // signs bracket a single crossing. Factor the difference of
    // squares to retain the separation near a turn.
    double branch_cosine(const TaperRail &other, double u, double sine, int side) const
    {
	double lo = std::fabs(u), hi = 1.0;
	while (hi - lo > ON_EPSILON) {
	    const double mid = 0.5 * (lo + hi);
	    const double small = other.width(u, side * mid);
	    const double large = width(side * mid, u);
	    if ((mid - std::fabs(u)) * (mid + std::fabs(u)) * large * large <
		(large - small) * (large + small) * sine * sine)
		lo = mid;
	    else
		hi = mid;
	}
	return side * (0.5 * (lo + hi));
    }

    ON_3dPoint uv(double u, double sine, double v, int bank) const
    {
	const double fraction = quadrant_fraction(u, sine);
	return ON_3dPoint(surface->Domain(0).ParameterAt(bank > 0 ? fraction : 1.0 - fraction),
	    surface->Domain(1).ParameterAt(height(u, v)), 0.0);
    }
};


static bool
crossed_tapers(const ON_Surface *first, const ON_Surface *second,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance)
{
    const auto *left = elliptical_strip(first);
    const auto *right = elliptical_strip(second);
    if (!left || !right)
	return false;
    const double scale = std::max(ruled_coordinate_scale(*first), ruled_coordinate_scale(*second));
    const double roundoff = ruled_identity_tolerance(scale, tolerance);
    TaperRail a, b;
    if (!a.load(*left, roundoff) || !b.load(*right, roundoff) ||
	(std::fabs(a.slope) <= roundoff && std::fabs(b.slope) <= roundoff))
	return false;
    ON_3dVector normal = ON_CrossProduct(a.ruling, b.ruling);
    if (!normal.Unitize() || std::fabs((a.center - b.center) * normal) > roundoff ||
	!a.project(b, normal, roundoff) || !b.project(a, normal, roundoff))
	return false;

    const SectionFit fit(*first, *second, tolerance);
    const double difference = b.width(0, 0) - a.width(0, 0);
    const bool flip = difference < 0.0;
    if (flip)
	std::swap(a, b);
    const double variation = a.variation() + b.variation();
    const bool contact = std::fabs(difference) <= roundoff;
    // At a common support the two arcs meet. Use the limiting
    // branches only if the width error over the entire crossing
    // fits inside the lift allowance.
    if (contact) {
	if (variation + roundoff >= fit.tolerance)
	    return false;
    } else if (std::fabs(difference) <= variation + roundoff) {
	return false;
    }
    // For width w(v), the curvature numerator is
    // -w(v) - 2*w'(v)*v*(1-v^2). Bound it over the full rail.
    if (b.width(0, 0) - b.variation() <= 2.0 * std::fabs(b.slope * b.own_scale))
	return false;

    // Each half turn has a single sign of sine. Assign both seam
    // copies from that sign, including at a shared endpoint.
    const int sense = a.b * b.b > 0.0 ? 1 : -1;
    ON_ClassArray<ON_SSX_EVENT> pending;
    for (int bank : {-1, 1}) {
	for (int side : {-1, 1}) {
	    const auto sample = [&](double angle) -> Sample {
		const double u = EQUAL(angle, M_PI_2) ? 0.0 : std::cos(angle);
		const double sine = angle >= ON_PI ? 0.0 : std::sin(angle);
		double v = side * std::fabs(u);
		double other = sine;
		if (!contact && sine > 0.0) {
		    v = b.branch_cosine(a, u, sine, side);
		    other = sine * a.width(u, v) / b.width(v, u);
		}
		const auto p = a.uv(u, sine, v, bank);
		const auto q = b.uv(v, other, u, bank * sense);
		const auto model = a.surface->PointAt(p.x, p.y);
		return flip ? Sample{model, q, p} : Sample{model, p, q};
	    };
	    if (contact) {
		if (!fit.append(pending, ON_Interval(0.0, M_PI_2), sample, 0.5) ||
		    !fit.append(pending, ON_Interval(M_PI_2, ON_PI), sample, 0.5))
		    return false;
	    } else if (!fit.append(pending, ON_Interval(0.0, ON_PI), sample, 0.5))
		return false;
	}
    }
    return append_section_events(events, pending);
}


struct Section {
    Profile first, second;
    ON_3dVector normal;
    double cross_length;
    ON_Interval range;
    bool common_supports = false;

    double lower_margin(const Profile &p) const
    {
	return common_supports ? 0.0 : range.Min() - (p.offset - p.radius);
    }

    double upper_margin(const Profile &p) const
    {
	return common_supports ? 0.0 : (p.offset + p.radius) - range.Max();
    }

    // Recovering the distance to a support from 1 +/- cos(angle)
    // loses the last part of the arc near a turn. Use half angles
    // for both distances, including when the other profile sets
    // one end of the common range.
    ON_3dPoint generator(const Profile &p, double angle, double &fraction) const
    {
	const double s = std::sin(0.5 * angle);
	const double c = angle >= ON_PI ? 0.0 : std::cos(0.5 * angle);
	const double width = common_supports ? 2.0 * p.radius : range.Length();
	const double below = lower_margin(p) + width * s * s;
	const double above = upper_margin(p) + width * c * c;
	return p.generator(below, above, fraction);
    }

    Sample sample(double angle) const
    {
	double u, v;
	const ON_3dPoint p = generator(first, angle, u);
	const ON_3dPoint q = generator(second, angle, v);
	const double s = ON_CrossProduct(q - p, second.ruling) * normal / cross_length;
	const double t = ON_CrossProduct(q - p, first.ruling) * normal / cross_length;
	return {p + s * first.ruling, first.parameter(u, s), second.parameter(v, t)};
    }

    // Equal cylinders with intersecting axes meet in the two bisector
    // planes. At either common support the axial coordinates equal
    // those of the axis intersection. Each signed branch therefore has
    // height h + k sin(angle) on both cylinders. Clip against the four
    // finite rims before fitting, including a rim touched at mid-arc.
    bool rim_cuts(std::vector<double> &cuts, double roundoff) const
    {
	const ON_3dVector delta = second.center - first.center;
	// At mid-arc the generating radii are perpendicular to the
	// common normal. Project their difference onto each ruling.
	const auto radial = [](const Profile &p) {
	    return (p.side / p.radius) * (p.x * p.b - p.y * p.a);
	};
	const ON_3dVector swing = radial(second) - radial(first);
	for (const Profile *other : {&first, &second}) {
	    const ON_3dVector n = ON_CrossProduct(other->ruling, normal) / cross_length;
	    const double origin = delta * n;
	    const double amplitude = swing * n;
	    const double error = roundoff * n.Length();
	    if (std::fabs(amplitude) <= error)
		return false;
	    for (double rim : {0.0, 1.0}) {
		const double offset = rim - origin;
		if (std::fabs(offset) <= error)
		    continue;
		if (std::fabs(offset - amplitude) <= error) {
		    cuts.push_back(M_PI_2);
		    continue;
		}
		const double ratio = offset / amplitude;
		if (ratio > 0.0 && ratio < 1.0) {
		    const double t = std::asin(ratio);
		    cuts.push_back(t);
		    cuts.push_back(ON_PI - t);
		}
	    }
	}
	return true;
    }

    bool branch(ON_ClassArray<ON_SSX_EVENT> &events, const SectionFit &fit, double roundoff)
    {
	std::vector<double> cuts = {0.0, ON_PI};
	if (common_supports && !rim_cuts(cuts, roundoff))
	    return false;
	for (const Profile *p : {&first, &second}) {
	    // A seam on the common support is already a branch end.
	    // Its computed projection can otherwise introduce a second
	    // cut within roundoff of that end on every face pair.
	    if (p->side * p->y >= 0.0 || (common_supports && std::fabs(p->y) <= roundoff))
		continue;
	    // At the seam the projected coordinate is x. Evaluate
	    // radius - |x| without subtracting nearly equal numbers.
	    const double longer = p->radius + std::fabs(p->x);
	    const double shorter = p->y * p->y / longer;
	    const double below = (p->x < 0.0 ? shorter : longer) - lower_margin(*p);
	    const double above = (p->x < 0.0 ? longer : shorter) - upper_margin(*p);
	    if (below > 0.0 && above > 0.0)
		cuts.push_back(2.0 * std::atan2(std::sqrt(below), std::sqrt(above)));
	}
	std::sort(cuts.begin(), cuts.end());
	for (size_t i = 1; i < cuts.size(); ++i) {
	    const ON_Interval span(cuts[i - 1], cuts[i]);
	    if (!span.IsIncreasing())
		continue;
	    generator(first, span.Mid(), first.reference);
	    generator(second, span.Mid(), second.reference);
	    if (common_supports) {
		const auto mid = sample(span.Mid());
		if (!first.surface->Domain(1).Includes(mid.uv1.y, true) ||
		    !second.surface->Domain(1).Includes(mid.uv2.y, true))
		    continue;
	    }
	    // At a common support plane the surface normals are parallel.
	    // The orientation is determined in the open branch.
	    constexpr double interior = 0.5;
	    if (!fit.append(events, span, [&](double t) { return sample(t); }, interior))
		return false;
	}
	return true;
    }
};


static bool
crossed_extrusions(const ON_Surface *a, const ON_Surface *b,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance)
{
    if (!ON_NurbsSurface::Cast(a) || !ON_NurbsSurface::Cast(b) ||
	a->Degree(0) != 2 || b->Degree(0) != 2)
	return false;

    const double scale = std::max(ruled_coordinate_scale(*a), ruled_coordinate_scale(*b));
    const double roundoff = ruled_identity_tolerance(scale, tolerance);
    Section cut;
    if (!cut.first.load(a, roundoff) || !cut.second.load(b, roundoff))
	return false;
    cut.normal = ON_CrossProduct(cut.first.ruling, cut.second.ruling);
    cut.cross_length = cut.normal.Length();
    // The line intersection amplifies roundoff by 1 / sin(angle).
    const SectionFit fit(*a, *b, tolerance);
    if (!cut.normal.Unitize() || cut.cross_length * fit.tolerance <=
	    roundoff * cut.first.ruling.Length() * cut.second.ruling.Length())
	return false;
    cut.first.project(cut.normal, cut.first.center);
    cut.second.project(cut.normal, cut.first.center);

    // Compare the two lower supports and the two upper supports
    // along the common normal. The bounded solver tests for overlap
    // beyond the point tolerance and can join separate branches there.
    // Keep the same construction on a tighter retry, but fit to the
    // requested accuracy. Both supports coincide for equal circular
    // cylinders with intersecting axes. Only use the bisector planes
    // when that identity holds to coordinate roundoff.
    const double delta = std::fabs(cut.first.radius - cut.second.radius);
    const double offset = std::fabs(cut.second.offset);
    const double near_gap = std::fabs(delta - offset);
    const double far_gap = delta + offset;
    const double turn_tolerance = std::max(INTERSECTION_TOL, tolerance);
    const bool same_radius = delta <= roundoff && roundoff < tolerance &&
	cut.first.circular(cut.first.ruling / cut.first.ruling.Length(), roundoff) &&
	cut.second.circular(cut.second.ruling / cut.second.ruling.Length(), roundoff);
    cut.common_supports = same_radius && far_gap <= roundoff;
    if (!cut.common_supports) {
	// A tangent step spanning the axis offset misses a circular
	// profile by r - sqrt(r*r - offset*offset). If that sagitta
	// is unresolved, track the two turns independently even when
	// their support planes are outside the overlap tolerance.
	const double radius = std::min(cut.first.radius, cut.second.radius);
	const bool shallow = same_radius && radius > turn_tolerance &&
	    offset*offset <= turn_tolerance * (2.0 * radius - turn_tolerance);
	if ((!shallow && near_gap > default_overlap_tolerance(turn_tolerance)) ||
	    (far_gap <= turn_tolerance && near_gap <= 2.0 * roundoff))
	    return false;
	// For other profiles leave double contact and common end
	// stations to the bounded solver.
	for (const auto &p : {cut.first.center, cut.first.center + cut.first.ruling}) {
	    for (const auto &q : {cut.second.center, cut.second.center + cut.second.ruling}) {
		if (p.DistanceTo(q) <= tolerance)
		    return false;
	    }
	}
    }
    cut.range.Set(std::max(-cut.first.radius, cut.second.offset - cut.second.radius),
	std::min(cut.first.radius, cut.second.offset + cut.second.radius));
    if (cut.range.Length() <= tolerance)
	return false;

    ON_ClassArray<ON_SSX_EVENT> pending;
    for (int i : {-1, 1}) {
	cut.first.side = i;
	for (int j : {-1, 1}) {
	    cut.second.side = j;
	    if (!cut.branch(pending, fit, roundoff))
		return false;
	}
    }
    return append_section_events(events, pending);
}


// In a plane almost normal to the ring axis, each meridian can
// intersect twice even when the entire cap is in the tangency band.
// Bound the plane offset at every profile center before fitting either
// branch. The caller clips these curves to the finite planar face.
static bool
torus_latitudes(const ON_Surface *a, const ON_Surface *b, const ON_BrepFace &wall,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance)
{
    const bool first = ON_RevSurface::Cast(a) != nullptr;
    const ON_Surface *flat = first ? b : a;
    ON_Plane plane;
    AffinePlanarSurface chart;
    if (!flat->IsPlanar(&plane) || !affine_planar_surface_mapping(flat, chart))
	return false;

    const double scale = std::max(ruled_coordinate_scale(*a), ruled_coordinate_scale(*b));
    const double roundoff = ruled_identity_tolerance(scale, tolerance);
    torus_sections::Ring ring;
    if (!ring.load(first ? a : b, roundoff))
	return false;

    const ON_3dVector normal = plane.Normal();
    const double axial = normal * ring.axis;
    const double slope = ON_CrossProduct(normal, ring.axis).Length();
    const double variation = slope * ring.major;
    const double height = -plane.DistanceTo(ring.center);
    if (variation <= roundoff)
	return false;
    if (std::fabs(height) > ring.minor + variation + roundoff)
	return true;
    if (std::fabs(height) + variation + roundoff >= std::fabs(axial) * ring.minor)
	return false;

    // At a shallow crossing the cap rim can amplify a tiny fit
    // error into a gap between adjacent cuts. On refinement reserve
    // another fit margin for clipping, down to coordinate precision.
    const double limit = tolerance < INTERSECTION_TOL ?
	std::clamp(roundoff / section_fit_fraction, section_fit_fraction * tolerance, tolerance) :
	tolerance;
    ON_ClassArray<ON_SSX_EVENT> pending;
    for (int side : {-1, 1}) {
	// In radial and axial coordinates the cut is a chord of
	// the profile circle. Factor the squared half length near
	// tangency and take one endpoint for each complete turn.
	const auto meridian = [&](double radial) {
	    const double d = height - ring.major * radial;
	    const double length = std::hypot(radial, axial);
	    const double r = ring.minor * length;
	    const double k = side * std::sqrt((r - d) * (r + d));
	    return ON_2dPoint((radial * d + axial * k) / (length * length),
		    (axial * d - radial * k) / (length * length));
	};
	const ON_2dPoint mid = meridian(0.0);
	const double anchor = angle_near(ring.profile_angle(mid.x, mid.y), ring.arc->Domain().Mid());
	const auto angle = [&](const ON_2dPoint &p) {
	    return angle_near(ring.profile_angle(p.x, p.y), anchor);
	};
	// The contact angle is monotone in the radial component of
	// the normal since major + dr stays positive and the chord
	// never vanishes. Do not cross the seam or leave a trimmed arc.
	const ON_Interval arc = ring.arc->Domain();
	const ON_Interval range(angle(meridian(-slope)), angle(meridian(slope)));
	SectionFit fit(*a, *b, limit);
	if (!arc.Includes(range.Min()) || !arc.Includes(range.Max())) {
	    if (ring.outside(range, roundoff))
		continue;
	    // The old cap may have shortened the profile just inside
	    // the section. Reserve half the error budget for that lift.
	    // Preserve the tighter model and planar fits at crossings.
	    const double allowance = 0.5 * tolerance;
	    const int end = range.Max() > arc.Max() ? 1 : 0;
	    if (std::max(std::fabs(range.Min() - arc[end]),
		    std::fabs(range.Max() - arc[end])) * ring.minor > allowance ||
		!has_coplanar_cap(wall, ring.rotation, end, plane, roundoff))
		return false;
	    (first ? fit.first_lift : fit.second_lift) = tolerance;
	}
	const auto sample = [&](double t) -> Sample {
	    const double turn = ring.surface->m_angle.ParameterAt(t);
	    const ON_3dVector direction = std::cos(turn) * ring.x + std::sin(turn) * ring.y;
	    const ON_2dPoint p = meridian(normal * direction);
	    const ON_3dPoint point = ring.center + (ring.major + p.x) * direction + p.y * ring.axis;
	    ON_2dPoint st;
	    if (!chart.ParametersAt(point, st))
		return {ON_3dPoint::UnsetPoint, {}, {}};
	    const ON_3dPoint uv(ring.uv(t, std::clamp(angle(p), arc.Min(), arc.Max())));
	    return {point, first ? uv : ON_3dPoint(st), first ? ON_3dPoint(st) : uv};
	};
	if (!fit.append(pending, ON_Interval(0.0, 1.0), sample))
	    return false;
    }
    return !pending.Count() || append_section_events(events, pending);
}


// The endpoints bracket a single transition. Resolve its parameter
// independently of the model tolerance at shallow crossing angles.
template <typename Predicate>
static double
section_transition(ON_Interval span, const Predicate &before)
{
    for (int i = 0; i < std::numeric_limits<double>::digits; ++i) {
	const double t = span.Mid();
	span[before(t) ? 0 : 1] = t;
    }
    return span.Mid();
}


// Restrict a branch to a parameter domain. The caller has proved
// that the parameter varies strictly monotonically on this branch.
template <typename Evaluate>
static bool
clip_monotone(ON_Interval &span, const ON_Interval &domain, const Evaluate &value)
{
    const bool increasing = value(span.Min()) < value(span.Max());
    for (int i : {0, 1}) {
	const double bound = domain[increasing ? i : 1 - i];
	const auto inside = [&](double t) {
	    return (increasing == (i == 0)) ? value(t) >= bound : value(t) <= bound;
	};
	if (inside(span[i]))
	    continue;
	if (!inside(span[1 - i]))
	    return false;
	span[i] = section_transition(span, [&](double t) { return inside(t) == (i == 1); });
    }
    return span.IsIncreasing();
}


// At squared distance x from the common center, the radial coordinate
// of a ring is (x + R^2 - r^2)/(2R). This fixes the magnitude of its
// axial coordinate. With perpendicular axes only three signs remain.
struct CrossedRing : torus_sections::Ring {
    double low, high, below, above;

    bool load(const ON_Surface *input, double roundoff)
    {
	if (!Ring::load(input, roundoff) || !surface->IsClosed(1 - rotation))
	    return false;
	low = major - minor;
	high = major + minor;
	return true;
    }

    void restrict_range(double lo, double hi, double roundoff)
    {
	// Evaluating coincident extrema independently leaves a spurious
	// height of order sqrt(roundoff) at a four-way junction.
	below = lo - low > roundoff ? (lo - low) * (lo + low) : 0.0;
	above = high - hi > roundoff ? (high - hi) * (high + hi) : 0.0;
    }

    double height(double rise, double fall) const
    {
	return std::sqrt((below + rise) * (above + fall)) / (2.0 * major);
    }

    void seams(std::vector<double> &cuts, double width, int side, const CrossedRing &peer,
	int other_side, const ON_3dVector &direction, double roundoff) const
    {
	// Use the distances from both extrema to avoid cancellation
	// when a seam crosses just before a turn.
	const auto split = [&](double from_low, double from_high) {
	    if (from_low > 0.0 && from_high > 0.0)
		cuts.push_back(std::atan2(std::sqrt(from_low), std::sqrt(from_high)));
	};
	const ON_3dVector start = arc->StartPoint() - arc->Center();
	if (side * (start * axis) > roundoff) {
	    const double radial = start * x;
	    split(2.0 * major * (minor + radial) - below,
		2.0 * major * (minor - radial) - above);
	}

	// On the rotation seam, the peer's height equals the radial
	// coordinate times the projection of the seam onto its axis.
	// In q = (x - peer.low^2)/(4 R' r') the squared equation is
	// q(1-q) = (u + v q)^2. Test the signs before squaring.
	const double projection = other_side * (seam() * peer.axis);
	if (seam() * direction <= 0.0 || projection * high <= roundoff)
	    return;
	const double range = 4.0 * peer.major * peer.minor;
	const double slope = projection / (4.0 * major * peer.minor);
	const double u = slope * (peer.low * peer.low + low * high);
	const double v = slope * range;
	const double discriminant = 0.25 - u * (u + v);
	if (discriminant < 0.0)
	    return;
	const double root = std::sqrt(discriminant);
	const double lower = range * u * u / (0.5 - u * v + root) - peer.below;
	const double upper = range * (u + v) * (u + v) / (0.5 + v * (u + v) + root) - peer.above;
	split(lower, width - lower);
	if (root > 0.0)
	    split(width - upper, upper);
    }
};


static bool
crossed_rings(const ON_Surface *a, const ON_Surface *b,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance)
{
    if (!ON_RevSurface::Cast(a) || !ON_RevSurface::Cast(b))
	return false;
    const double scale = std::max(ruled_coordinate_scale(*a), ruled_coordinate_scale(*b));
    const double roundoff = ruled_identity_tolerance(scale, tolerance);
    CrossedRing first, second;
    if (!first.load(a, roundoff) || !second.load(b, roundoff) ||
	first.center.DistanceTo(second.center) > roundoff ||
	std::fabs(first.axis * second.axis) * scale > roundoff)
	return false;
    const double lo = std::max(first.low, second.low);
    const double hi = std::min(first.high, second.high);
    // Keep the two crossings separated by the plane of the axes.
    if (lo <= std::hypot(first.minor, second.minor) + roundoff || hi - lo <= roundoff)
	return false;
    first.restrict_range(lo, hi, roundoff);
    second.restrict_range(lo, hi, roundoff);
    const double width = (hi - lo) * (hi + lo);
    ON_3dVector transverse = ON_CrossProduct(first.axis, second.axis);
    if (!transverse.Unitize())
	return false;

    const SectionFit fit(*a, *b, tolerance);
    ON_ClassArray<ON_SSX_EVENT> pending;
    for (int i : {-1, 1}) for (int j : {-1, 1}) for (int k : {-1, 1}) {
	const ON_3dVector direction = k * transverse;
	const auto offset = [&](double t) {
	    // A sine-squared parameter removes the square root at
	    // either turn and gives adjacent branches identical ends.
	    const double s = std::sin(t), c = t >= M_PI_2 ? 0.0 : std::cos(t);
	    const double rise = width * s * s, fall = width * c * c;
	    const double h = i * first.height(rise, fall);
	    const double g = j * second.height(rise, fall);
	    const double w = std::sqrt(lo * lo + rise - h * h - g * g);
	    return h * first.axis + g * second.axis + w * direction;
	};
	std::vector<double> cuts = {0.0, M_PI_2};
	first.seams(cuts, width, i, second, j, direction, roundoff);
	second.seams(cuts, width, j, first, i, direction, roundoff);
	std::sort(cuts.begin(), cuts.end());
	for (size_t n = 1; n < cuts.size(); ++n) {
	    const ON_Interval span(cuts[n - 1], cuts[n]);
	    if (!span.IsIncreasing())
		continue;
	    const ON_3dVector mid = offset(span.Mid());
	    const ON_2dPoint u = first.parameters(mid), v = second.parameters(mid);
	    const auto sample = [&](double t) -> Sample {
		const ON_3dVector p = offset(t);
		ON_3dPoint uv, st;
		if (!first.branch_uv(p, u, uv) || !second.branch_uv(p, v, st))
		    return {ON_3dPoint::UnsetPoint, {}, {}};
		return {first.center + p, uv, st};
	    };
	    // At a common extremum the normals are parallel.
	    constexpr double interior = 0.5;
	    if (!fit.append(pending, span, sample, interior))
		return false;
	}
    }
    return append_section_events(events, pending);
}


// At an outer tangency a short axial cut can split the intersection
// into two partial arcs. Slice by torus height when the rail and both
// seams share a meridian. Each half ellipse is then quadratic in its
// cosine, including when the rulings lean in the meridian plane.
static bool
outer_torus_turns(const ON_Surface &a, const ON_Surface &b,
    ON_ClassArray<ON_SSX_EVENT> &events, const torus_sections::Ring &ring,
    const Profile &wall, bool reverse, double tolerance, double roundoff)
{
    const ON_3dVector offset = wall.center - ring.center;
    const ON_3dVector x = ring.seam(), y = ON_CrossProduct(ring.axis, x);
    if (std::fabs(offset * y) > roundoff || std::fabs(wall.a * y) > roundoff ||
	std::fabs(wall.b * x) > roundoff || std::fabs(wall.b * ring.axis) > roundoff)
	return false;

    // Measure cosine c from the closest ruling. At height h the
    // ellipse has coordinates (d + slope*h - radius*c, width*sin).
    // Its base need not be normal to the axis.
    const double height = wall.ruling * ring.axis;
    const double base = offset * ring.axis;
    const double lean = (wall.ruling * x) / height;
    const double center = offset * x - lean * base;
    const double dir = center < 0.0 ? -1.0 : 1.0;
    const double d = std::fabs(center), slope = dir * lean;
    const double horizontal = wall.a * x - lean * (wall.a * ring.axis);
    const double sign = dir * horizontal > 0.0 ? -1.0 : 1.0;
    // The two halves meet at a parameter seam. Leave an unsplit
    // interior turn to the general solver.
    if (sign < 0.0 && dir > 0.0)
	return false;
    const double radius = std::fabs(horizontal), width = wall.b * y;
    const double tilt = sign * (wall.a * ring.axis);
    const double r = ring.minor, R = ring.major;
    const double shift = std::fabs(slope) * r;
    const double k = (radius - width) * (radius + width);
    // Require the squared radius to decrease strictly on [-1,1]
    // throughout the tube. Exclude its inner half and the far ruling.
    const double gradient = radius * (d - shift) - std::fabs(k);
    if (gradient <= radius * roundoff || radius - d - shift <= R + roundoff ||
	radius + d - shift <= R + r + roundoff)
	return false;

    // Intersect the closest ruling with the generating circle.
    const double gap = radius - d - R;
    const double factor = 1.0 + slope * slope;
    const double delta = (r - gap) * (r + gap) + r * r * slope * slope;
    if (delta <= r * roundoff)
	return false;
    const double mid = gap * slope / factor, half = std::sqrt(delta) / factor;
    const double limit = std::fabs(mid) + half;
    if (limit >= r - roundoff)
	return false;
    const auto rise = [r](double h) { return std::sqrt((r - h) * (r + h)); };

    // Bound |dc/dh| by implicit differentiation. The wall's axial
    // parameter must be monotone for its two ends to clip the branch.
    const double rate = (std::fabs(slope) * (radius + d + shift) +
	limit * (1.0 + R / rise(limit))) / gradient;
    if (std::fabs(tilt) * rate >= 1.0)
	return false;
    // A sine parameter gives a regular curve through each turn,
    // where height alone would have a square-root singularity.
    const auto level = [&](double t) { return mid + half * std::sin(t); };
    const auto versine = [&](double t) {
	const double h = level(t), offset_x = d + slope * h;
	const double z = rise(h), span = half * std::cos(t);
	// Solve for 1-c. Factor the residual at c=1 using the two
	// heights above so it vanishes accurately at either turn.
	const double residual = factor * span * span *
	    (radius - offset_x + R + z) / (gap - slope * h + z);
	const double m = radius * offset_x - k;
	return residual / (m + std::sqrt(m * m + k * residual));
    };
    const auto axial = [&](double t) {
	return (level(t) - base - tilt * (1.0 - versine(t))) / height;
    };
    const auto meridian = [&](double t) {
	const double h = level(t);
	return ring.profile_angle(rise(h), h);
    };
    const SectionFit fit(a, b, tolerance);
    const ON_Interval angles = ring.arc->Domain();
    ON_Interval wall_span(-M_PI_2, M_PI_2);
    if (!clip_monotone(wall_span, ON_Interval(0.0, 1.0), axial))
	return false;
    ON_ClassArray<ON_SSX_EVENT> pending;
    const double anchor = angle_near(meridian(0.0), angles.Mid());
    for (int turn : {-1, 0, 1}) {
	const auto angle = [&](double t) {
	    return angle_near(meridian(t), anchor) + turn * 2.0 * ON_PI;
	};
	ON_Interval span = wall_span;
	if (!clip_monotone(span, angles, angle))
	    continue;
	for (int side : {-1, 1}) {
	    const auto sample = [&](double t) -> Sample {
		const double h = level(t), q = versine(t);
		if (!(q >= 0.0 && q <= 2.0))
		    return {ON_3dPoint::UnsetPoint, {}, {}};
		const double c = sign * (1.0 - q);
		const double sine = side * std::sqrt(q * (2.0 - q));
		const double v = std::clamp(axial(t), 0.0, 1.0);
		const ON_3dPoint p = wall.center + c * wall.a + sine * wall.b + v * wall.ruling;
		const ON_3dVector radial = p - ring.center - h * ring.axis;
		double u = quadrant_fraction(c, sine);
		double f = ring.turn(radial);
		if (u < ON_ZERO_TOLERANCE && side < 0)
		    u = 1.0;
		if (f < ON_ZERO_TOLERANCE && side * width < 0.0)
		    f = 1.0;
		if (f > 1.0 - ON_ZERO_TOLERANCE && side * width > 0.0)
		    f = 0.0;
		const ON_3dPoint uv(ring.uv(f, std::clamp(angle(t), angles.Min(), angles.Max())));
		const ON_3dPoint st(wall.uv(u, v));
		return {p, reverse ? st : uv, reverse ? uv : st};
	    };
	    // An end on the profile seam can leave a roundoff-sized
	    // copy on the neighboring period. Check physical extent
	    // since the height derivative vanishes at a turn.
	    if (sample(span.Min()).model.DistanceTo(sample(span.Max()).model) <= roundoff)
		continue;
	    if (!fit.append(pending, span, sample))
		return false;
	}
    }
    return pending.Count() && append_section_events(events, pending);
}


// Bound a complete angular sector at a time. Both position and
// angular derivative move by at most half the sector width times
// the norm of the two rail axes. A failed bound leaves the entire
// pair to the ordinary surface intersection code.
static bool
single_tube_entry(const torus_sections::Ring &ring, const Rail &base, const Rail &tip,
    double u, double step, double roundoff, int &orientation)
{
    const double R = ring.major, r = ring.minor;
    const ON_3dVector &n = ring.axis;
    const double error[] = {
	0.5 * step * std::hypot(base.a.Length(), base.b.Length()) + roundoff,
	0.5 * step * std::hypot(tip.a.Length(), tip.b.Length()) + roundoff
    };
    const double delta = error[0] + error[1];
    const ON_3dVector p[] = {base.position(u) - ring.center, tip.position(u) - ring.center};
    const double inside = ring.centerline_distance(p[1]) + error[1];
    if (ring.centerline_distance(p[0]) - error[0] <= r || inside >= r)
	return false;
    const ON_3dVector d = p[1] - p[0];
    const double length = d.Length(), upper = length + delta, lower = length - delta;

    // For half the squared distance F to the center circle,
    // F'' = |d|^2 - R (n.(p x d))^2 / rho^3 along a ruling.
    // The triple product is constant there. A projection bounds
    // rho from below, so convexity certifies a single crossing.
    const ON_3dVector foot = ring.radial_vector(p[0]);
    const double rho = foot.Length();
    if (rho <= error[0] || lower <= 0.0)
	return false;
    const double low = std::min(rho - error[0], p[1] * (foot / rho) - error[1]);
    const double cross = std::fabs(ON_CrossProduct(foot, d) * n) + rho * delta + upper * error[0];
    if (lower * lower * low * low * low <= R * cross * cross)
	return false;

    // The Jacobian of the projection to (rho,height), times
    // rho, is (p x n).(d x p_u). Both p and p_u interpolate
    // linearly. Require one strict orientation for all four
    // endpoint products, hence for the full ruling. The meridian
    // angle at the crossing must then vary monotonically.
    for (int j : {0, 1}) {
	const Rail &rail = j ? tip : base;
	const ON_3dVector tangent = std::cos(u) * rail.b - std::sin(u) * rail.a;
	const ON_3dVector normal = ON_CrossProduct(d, tangent);
	const double variation = delta * tangent.Length() + upper * error[j];
	for (int k : {0, 1}) {
	    const ON_3dVector lateral = ON_CrossProduct(p[k], n);
	    const double det = lateral * normal;
	    if (!orientation)
		orientation = det < 0.0 ? -1 : 1;
	    if (orientation * det <= error[k] * normal.Length() + (lateral.Length() + error[k]) * variation)
		return false;
	}

	// Convexity bounds |F'| below by F(crossing)-F(tip).
	// The angle derivative is the projected Jacobian divided
	// by F'. Limit its integral to unwrap without losing a turn.
	if (step * upper * (tangent.Length() + error[j]) >= M_PI_4 * (r - inside) * (r + inside))
	    return false;
    }
    return true;
}


// A taper with one rim inside a ring tube can cut a full turn of
// the meridian in a very small part of the revolution. Follow the
// rulings instead of searching for seeds in both surface domains.
static bool
entering_taper(const ON_Surface &a, const ON_Surface &b,
    ON_ClassArray<ON_SSX_EVENT> &events, const torus_sections::Ring &ring,
    const ON_NurbsSurface &wall, const Rail &first, const Rail &last,
    bool reverse, double tolerance, double roundoff)
{
    const double R = ring.major, r = ring.minor;
    const ON_3dVector &n = ring.axis;
    const double period = 2.0 * ON_PI;
    const bool swapped = ring.centerline_distance(first.position(0.0) - ring.center) < r;
    const Rail &base = swapped ? last : first, &tip = swapped ? first : last;
    if (ring.centerline_distance(base.position(0.0) - ring.center) <= r + roundoff ||
	ring.centerline_distance(tip.position(0.0) - ring.center) >= r - roundoff)
	return false;

    // Stay on one side of the rotation seam plane. Extrema of a
    // projection of each rail bound the whole intervening strip.
    const ON_3dVector side = ON_CrossProduct(n, ring.seam());
    const double sense = (tip.center - ring.center) * side < 0.0 ? -1.0 : 1.0;
    for (const auto *rail : {&base, &tip})
	if (sense * ((rail->center - ring.center) * side) <=
	    std::hypot(rail->a * side, rail->b * side) + roundoff)
	    return false;

    struct Hit {
	ON_3dPoint p;
	double fraction, turn, angle;
    };
    const auto crossing = [&](double u) {
	const ON_3dPoint start = base.position(u);
	const ON_3dVector d = tip.position(u) - start;
	const double t = section_transition(ON_Interval(0.0, 1.0), [&](double v) {
	    return ring.centerline_distance(start + v * d - ring.center) > r;
	});
	const ON_3dPoint p = start + t * d;
	const ON_3dVector off = p - ring.center, foot = ring.radial_vector(off);
	return Hit{p, t, ring.turn(foot), ring.profile_angle(foot.Length() - R, off * n)};
    };

    // Limit the cost of certification for nearly tangent pairs.
    constexpr int sectors = 1024;
    const double step = period / sectors;
    const ON_Interval arc = ring.arc->Domain();
    std::array<double, sectors + 1> angles;
    angles[0] = angle_near(crossing(0.0).angle, arc.Mid());
    int orientation = 0;
    for (int i = 0; i < sectors; ++i) {
	if (!single_tube_entry(ring, base, tip, (i + 0.5) * step, step, roundoff, orientation))
	    return false;
	angles[i + 1] = angle_near(crossing((i + 1) * step).angle, angles[i]);
    }
    if (std::fabs(std::fabs(angles.back() - angles.front()) - period) * r > roundoff)
	return false;

    const auto unwrap = [&](double u, double angle) {
	return angle_near(angle, angles[std::min(sectors, static_cast<int>(u / step))]);
    };
    // Split at each meridian limit once. In particular, the two
    // copies of a closed seam must have the same ruling parameter.
    const auto angle = [&](double u) { return unwrap(u, crossing(u).angle); };
    const bool increasing = angles.front() < angles.back();
    const ON_Interval range(std::min(angles.front(), angles.back()),
	std::max(angles.front(), angles.back()));
    std::vector<double> cuts{0.0, period};
    const int limits = ring.surface->IsClosed(1 - ring.rotation) ? 1 : 2;
    for (int i = 0; i < limits; ++i) {
	const double limit = angle_near(arc[i], range.Mid());
	if (!range.Includes(limit, true))
	    continue;
	cuts.push_back(section_transition(ON_Interval(0.0, period), [&](double u) {
	    return increasing ? angle(u) < limit : angle(u) > limit;
	}));
    }
    std::sort(cuts.begin(), cuts.end());
    const SectionFit fit(a, b, tolerance);
    ON_ClassArray<ON_SSX_EVENT> pending;
    for (size_t i = 1; i < cuts.size(); ++i) {
	const ON_Interval span(cuts[i - 1], cuts[i]);
	const double mid = angle(span.Mid());
	const double reference = angle_near(mid, arc.Mid());
	if (!arc.Includes(reference))
	    continue;
	const auto sample = [&](double u) -> Sample {
	    const Hit h = crossing(u);
	    const double value = unwrap(u, h.angle) + (reference - mid);
	    if (ring.outside(value, roundoff))
		return {ON_3dPoint::UnsetPoint, {}, {}};
	    const double theta = std::clamp(value, arc.Min(), arc.Max());
	    const ON_3dPoint uv(ring.uv(h.turn, theta));
	    const ON_3dPoint st(wall.Domain(0).ParameterAt(quadrant_fraction(u)),
		wall.Domain(1).ParameterAt(swapped ? 1.0 - h.fraction : h.fraction), 0.0);
	    return {h.p, reverse ? st : uv, reverse ? uv : st};
	};
	if (!fit.append(pending, span, sample))
	    return false;
    }
    return pending.Count() && append_section_events(events, pending);
}


// A ruled taper can enter the tube twice on most generators while
// its base clips one of the branches. Bracket both crossings with
// a complete rail inside the tube. The squared distance to the
// center circle is convex outside the major cylinder, so no other
// crossings are possible there.
static bool
taper_torus(const ON_Surface &a, const ON_Surface &b,
    ON_ClassArray<ON_SSX_EVENT> &events, const torus_sections::Ring &ring,
    const ON_NurbsSurface &wall, bool reverse, double tolerance, double roundoff)
{
    Rail start, end;
    if (!start.load(wall, 0, roundoff) || !end.load(wall, 1, roundoff))
	return false;

    if (entering_taper(a, b, events, ring, wall, start, end, reverse, tolerance, roundoff))
	return true;

    const double R = ring.major, r = ring.minor;
    const ON_3dVector x = ring.seam(), y = ON_CrossProduct(ring.axis, x);
    const bool swapped = std::fabs((end.center - ring.center) * ring.axis) <
	std::fabs((start.center - ring.center) * ring.axis);
    if (swapped)
	std::swap(start, end);
    const double dir = (start.center - ring.center) * ring.axis < 0.0 ? -1.0 : 1.0;
    const ON_3dVector z = dir * ring.axis;
    struct Slice {
	double center, a, b, h, tilt;
	double low() const { return std::min(std::fabs(a), std::fabs(b)) - std::fabs(center); }
	double high() const { return std::max(std::fabs(a), std::fabs(b)) + std::fabs(center); }
    };
    const auto project = [&](const Rail &rail) {
	const ON_3dVector origin = rail.center - ring.center;
	return Slice{origin * x, rail.a * x, rail.b * y, origin * z, rail.a * z};
    };
    for (const Rail *rail : {&start, &end}) {
	if (std::fabs((rail->center - ring.center) * y) > roundoff ||
	    std::fabs(rail->a * y) > roundoff || std::fabs(rail->b * x) > roundoff ||
	    std::fabs(rail->b * z) > roundoff)
	    return false;
    }
    const Slice p = project(start), q = project(end);
    const double h0 = p.h - std::fabs(p.tilt), h1 = q.h - std::fabs(q.tilt);
    if (p.a * q.a <= 0.0 || p.b * q.b <= 0.0 || h0 <= roundoff ||
	h0 >= r - roundoff || h1 <= r + roundoff)
	return false;
    // The lower bounds on height and radius interpolate conservatively
    // because the axes keep their signs. Beyond limit all points are
    // above the tube. Check the entire remaining angular range below.
    const double limit = (r + roundoff - h0) / (h1 - h0);
    const double low = std::min(p.low(), p.low() + limit * (q.low() - p.low()));
    if (low <= R + roundoff)
	return false;
    // On each ruling the upper bounds on radius and height
    // interpolate linearly. Minimize their combined distance.
    const double dr = p.high() - R, dh = p.h + std::fabs(p.tilt);
    const double du = q.high() - p.high(), dv = q.h + std::fabs(q.tilt) - dh;
    if (du >= 0.0 || dv <= 0.0)
	return false;
    const double split = -(dr * du + dh * dv) / (du * du + dv * dv);
    if (!(split > 0.0 && split < limit) ||
	std::hypot(dr + split * du, dh + split * dv) >= r - roundoff)
	return false;
    const ON_Interval angles = ring.arc->Domain();
    const double anchor = angle_near(ring.profile_angle(dr, dir * h0), angles.Mid());
    if (!angles.Includes(anchor))
	return false;
    if (!angles.Includes(angle_near(ring.profile_angle(low - R, dir * r), anchor))) {
	// The height bound alone may leave a shortened profile. The
	// lower bounds on radius and height trace a line starting inside
	// the tube at split. Beyond its exit every ruling is outside.
	const double exit_fraction = section_transition(ON_Interval(split, limit), [&](double t) {
	    return std::hypot(p.low() + t * (q.low() - p.low()) - R,
		h0 + t * (h1 - h0)) < r + roundoff;
	});
	const double radial = std::min(p.low(), p.low() + exit_fraction * (q.low() - p.low())) - R;
	const double height = dh + exit_fraction * dv;
	if (!angles.Includes(angle_near(ring.profile_angle(radial, dir * height), anchor)))
	    return false;
    }

    const auto residual = [&](double c, double s, double t) {
	const double u = p.center + p.a * c, v = p.h + p.tilt * c;
	const double radius = std::hypot(u + t * (q.center + q.a * c - u),
	    (p.b + t * (q.b - p.b)) * s);
	return std::hypot(radius - R, v + t * (q.h + q.tilt * c - v)) - r;
    };
    // On the first rim differentiate half the squared distance
    // with respect to cosine. The radial term must dominate the
    // axial one, so the sign changes at most once per half rim.
    const double k = (p.a - p.b) * (p.a + p.b);
    const double gradient = (std::fabs(p.center * p.a) - std::fabs(k)) * (1.0 - R / p.low());
    if (gradient <= dh * std::fabs(p.tilt) + r * roundoff)
	return false;
    const double left = residual(1.0, 0.0, 0.0), right = residual(-1.0, 0.0, 0.0);
    if (std::fabs(left) <= roundoff || std::fabs(right) <= roundoff)
	return false;
    const double period = 2.0 * ON_PI;
    const bool partial = left * right < 0.0;
    const double angle = partial ? section_transition(ON_Interval(0.0, ON_PI), [&](double t) {
	return left * residual(std::cos(t), std::sin(t), 0.0) > 0.0;
    }) : 0.0;
    const SectionFit fit(a, b, tolerance);
    ON_ClassArray<ON_SSX_EVENT> pending;
    for (bool upper_bracket : {false, true}) {
	if (!upper_bracket && !partial && left < 0.0)
	    continue;
	const ON_Interval bracket = upper_bracket ? ON_Interval(split, limit) : ON_Interval(0.0, split);
	const double lo = !upper_bracket && partial && left < 0.0 ? angle : 0.0;
	const double hi = !upper_bracket && partial && left > 0.0 ? angle : ON_PI;
	// Opposite seams split the section at pi. If both surfaces
	// start together, keep a continuous arc across that meridian.
	const bool joined = p.a > 0.0 && EQUAL(hi, ON_PI);
	for (int half = 0; half < (joined ? 1 : 2); ++half) {
	    const ON_Interval span = half ? ON_Interval(period - hi, period - lo) :
		ON_Interval(lo, joined ? period - lo : hi);
	    const auto sample = [&](double t) -> Sample {
		const double c = std::cos(t), s = std::sin(t);
		const double f = section_transition(bracket, [&](double v) {
		    return upper_bracket ? residual(c, s, v) < 0.0 : residual(c, s, v) > 0.0;
		});
		const ON_3dPoint base = start.position(t);
		const ON_3dPoint point = base + f * (end.position(t) - base);
		const ON_3dVector off = point - ring.center;
		const double h = off * ring.axis;
		const ON_3dVector radial = off - h * ring.axis;
		const double alpha = angle_near(ring.profile_angle(radial.Length() - R, h), anchor);
		double turn = ring.turn(radial);
		if (turn <= ON_ZERO_TOLERANCE || turn >= 1.0 - ON_ZERO_TOLERANCE)
		    turn = ((joined ? t : span.Mid()) < ON_PI) == (p.b > 0.0) ? 0.0 : 1.0;
		const ON_3dPoint uv(ring.uv(turn, alpha));
		const ON_3dPoint st(wall.Domain(0).ParameterAt(quadrant_fraction(t)),
		    wall.Domain(1).ParameterAt(swapped ? 1.0 - f : f), 0.0);
		return {point, reverse ? st : uv, reverse ? uv : st};
	    };
	    if (!fit.append(pending, span, sample))
		return false;
	}
    }
    return append_section_events(events, pending);
}


// A coplanar cylinder and ring with equal tube radii r have four
// branches at each pole. At height r sin(t) the lateral coordinate
// is y = q +/- h and the radial distance rho = R +/- h, with q the
// signed offset of the axis and h = r cos(t). The h^2 terms cancel
// in x^2 = rho^2 - y^2. Split each branch at seams and cylinder caps.
static bool
chord_sections(const ON_Surface &a, const ON_Surface &b,
    ON_ClassArray<ON_SSX_EVENT> &events, const torus_sections::Ring &ring,
    const ON_RevSurface &patch, Profile &wall, bool reverse, double tolerance, double roundoff)
{
    const ON_Interval &turn = patch.m_angle;
    const double R = ring.major, r = ring.minor;
    ON_3dVector axis = wall.ruling;
    const double length = axis.Length();
    if (!ring.surface->IsClosed(1 - ring.rotation) || !axis.Unitize() ||
	!wall.circular(axis, roundoff) || std::fabs(wall.a.Length() - r) > roundoff ||
	R * std::fabs(axis * ring.axis) > roundoff)
	return false;
    const ON_3dVector lateral = ON_CrossProduct(ring.axis, axis);
    const ON_3dVector offset = wall.center - ring.center;
    const double x0 = offset * axis;
    const double q = std::fabs(offset * lateral) <= roundoff ? 0.0 : offset * lateral;
    // Keep both roots separated, even on the inner branch.
    if (std::fabs(q) + 2.0 * r + roundoff >= R ||
	(offset - x0 * axis - q * lateral).Length() > roundoff)
	return false;
    const double pole = std::sqrt((R - q) * (R + q));
    const ON_3dVector start = ring.arc->StartPoint() - ring.arc->Center();
    const SectionFit fit(a, b, tolerance);
    ON_ClassArray<ON_SSX_EVENT> pending;
    for (int along : {-1, 1}) for (int across : {-1, 1}) for (int outer : {-1, 1}) {
	const double shift = outer * across * q;
	const auto position = [&](double h) {
	    return along * std::sqrt((R - shift) * (R + shift + outer * 2.0 * h));
	};
	std::vector<double> cuts = {-M_PI_2, M_PI_2};
	const auto split = [&](double h) {
	    if (h > roundoff && h <= r) {
		const double t = std::acos(h / r);
		cuts.push_back(t);
		cuts.push_back(-t);
	    }
	};
	for (double bound : {along * x0, along * (x0 + length)}) {
	    if (bound > 0.0)
		split((bound - pole) * (bound + pole) / (2.0 * outer * (R - shift)));
	}
	if (across * (wall.a * lateral) > roundoff)
	    cuts.push_back(std::atan2(wall.a * ring.axis, across * (wall.a * lateral)));
	if (outer * (start * ring.x) > roundoff)
	    cuts.push_back(std::atan2(start * ring.axis, outer * (start * ring.x)));

	// On a meridian of the retained patch the lateral projection
	// of its radial unit vector is y / rho.
	for (double theta : {turn.Min(), turn.Max()}) {
	    const ON_3dVector seam = std::cos(theta) * ring.x + std::sin(theta) * ring.y;
	    const double projection = across * (seam * lateral);
	    if (along * (seam * axis) <= 0.0 ||
		std::fabs(projection) * (R - r) > std::fabs(q) + r + roundoff)
		continue;
	    split((R * projection - across * q) / (1.0 - outer * projection));
	}
	std::sort(cuts.begin(), cuts.end());
	const auto section = [&](double t) {
	    const double h = std::fabs(t) >= M_PI_2 ? 0.0 : r * std::cos(t);
	    const ON_3dVector radial = (across * h) * lateral + (r * std::sin(t)) * ring.axis;
	    return std::make_pair(position(h), radial);
	};
	const auto fraction = [&](const ON_3dVector &v) {
	    // Measure the angle before adding the much larger axial offset.
	    return quadrant_fraction(v * wall.a, v * wall.b);
	};
	for (size_t i = 1; i < cuts.size(); ++i) {
	    const ON_Interval span(cuts[i - 1], cuts[i]);
	    if (span.Length() <= ON_ZERO_TOLERANCE)
		continue;
	    const auto mid = section(span.Mid());
	    if (mid.first < x0 - roundoff || mid.first > x0 + length + roundoff)
		continue;
	    const ON_2dPoint reference = ring.parameters(mid.first * axis + q * lateral + mid.second);
	    if (!turn.Includes(ring.surface->m_angle.ParameterAt(reference.x)))
		continue;
	    wall.reference = fraction(mid.second);
	    const auto sample = [&](double t) -> Sample {
		const auto at = section(t);
		const ON_3dVector p = at.first * axis + q * lateral + at.second;
		ON_3dPoint uv;
		if (!ring.branch_uv(p, reference, uv))
		    return {ON_3dPoint::UnsetPoint, {}, {}};
		// Computing a meridian in the extended chart can put its
		// endpoint a few ulps beyond the original parameter bound.
		double &u = uv[ring.rotation];
		const double clipped = std::clamp(u, patch.m_t.Min(), patch.m_t.Max());
		if (std::fabs(u - clipped) * turn.Length() * R > roundoff * patch.m_t.Length())
		    return {ON_3dPoint::UnsetPoint, {}, {}};
		u = clipped;
		const ON_3dPoint st = wall.parameter(fraction(at.second),
		    std::clamp((at.first - x0) / length, 0.0, 1.0));
		return {ring.center + p, reverse ? st : uv, reverse ? uv : st};
	    };
	    // At the poles the two surface normals are parallel.
	    constexpr double interior = 0.5;
	    if (!fit.append(pending, span, sample, interior))
		return false;
	}
    }
    return !pending.Count() || append_section_events(events, pending);
}


static bool
full_turn_sections(const ON_Surface *a, const ON_Surface *b,
    ON_ClassArray<ON_SSX_EVENT> &events, const torus_sections::Ring &ring,
    const ON_RevSurface &patch, bool reverse, double tolerance, double clearance, double roundoff)
{
    const ON_Surface *other = reverse ? a : b;
    Profile wall;
    if (!wall.load(other, roundoff)) {
	const auto *strip = elliptical_strip(other);
	return strip && taper_torus(*a, *b, events, ring, *strip, reverse, tolerance, roundoff);
    }
    if (chord_sections(*a, *b, events, ring, patch, wall, reverse, tolerance, roundoff))
	return true;

    // An elliptical rail enclosing the ring axis crosses the rotation
    // seam once. Solve for each height along the rulings when the
    // wall stays inside the radial span of the tube.
    const double height = wall.ruling * ring.axis;
    const double start = (wall.center - ring.center) * ring.axis;
    const ON_3dPoint origin = ring.center + start * ring.axis;
    const double offset = wall.center.DistanceTo(origin);
    const ON_3dVector drift = wall.ruling - height * ring.axis;
    const ON_3dVector seam = ring.seam();
    const ON_3dVector normal = ON_CrossProduct(ring.axis, seam);
    if (offset <= roundoff || std::fabs(height) <= tolerance ||
	std::fabs(wall.ruling * normal) > roundoff)
	return false;

    // Bound the radial distance over both rails. The mixed term in
    // the squared radius is bounded by |a.b| since |2 cos t sin t|
    // never exceeds one. Include the drift of an oblique ruling.
    const double variation = std::hypot(wall.a * ring.axis, wall.b * ring.axis);
    const double aa = wall.a.LengthSquared(), bb = wall.b.LengthSquared();
    const double skew = std::fabs(wall.a * wall.b);
    const double drift_length = drift.Length();
    const double extent = offset + drift_length;
    const double inner = std::min(aa, bb) - skew - variation * variation;
    if (inner <= (extent + tolerance) * (extent + tolerance))
	return false;
    const double minimum = std::sqrt(inner) - extent - ring.major;
    const double maximum = std::sqrt(std::max(aa, bb) + skew) + extent - ring.major;
    const double farthest = std::max(std::fabs(minimum), std::fabs(maximum));
    const double nearest = std::max({0.0, minimum, -maximum});
    if (nearest > ring.minor + clearance)
	return true;
    if (farthest >= ring.minor - clearance)
	return outer_torus_turns(*a, *b, events, ring, wall, reverse, tolerance, roundoff);
    const auto rise = [&](double dr) {
	return std::sqrt((ring.minor - dr) * (ring.minor + dr));
    };

    // The section height must change more slowly than the axial
    // coordinate on each ruling. Otherwise the same branch can
    // meet a ruling twice. The seam plane is parallel to the rulings.
    if (drift_length * farthest >= std::fabs(height) * rise(farthest))
	return false;
    wall.project(normal, origin);
    double split = 0.0;
    for (int side : {-1, 1}) {
	wall.side = side;
	double t;
	const ON_3dPoint p = wall.generator(wall.radius - wall.offset, wall.radius + wall.offset, t);
	if ((p - origin) * seam > 0.0 && t > ON_ZERO_TOLERANCE && t < 1.0 - ON_ZERO_TOLERANCE)
	    split = t;
    }
    const bool forward = ON_CrossProduct(wall.a, wall.b) * ring.axis > 0.0;
    const ON_Interval levels(start, start + height);
    const double end_clearance = clearance + variation;
    const double interval_limit = roundoff / wall.ruling.Length();
    const ON_Interval angles = ring.arc->Domain();
    const SectionFit fit(*a, *b, tolerance);
    ON_ClassArray<ON_SSX_EVENT> pending;
    for (int side : {-1, 1}) {
	const ON_Interval branch(side * rise(farthest), side * rise(nearest));
	if (branch.Max() < levels.Min() - end_clearance || branch.Min() > levels.Max() + end_clearance)
	    continue;
	if (branch.Max() > levels.Max() - end_clearance || branch.Min() < levels.Min() + end_clearance)
	    return false;

	// The signed meridian angle varies monotonically with radius on
	// either half. Both ends must stay on the same unwrapped arc.
	const auto angle = [&](double dr) { return ring.profile_angle(dr, side * rise(dr)); };
	const double anchor = angle_near(angle(0.5 * (minimum + maximum)), angles.Mid());
	const ON_Interval range(angle_near(angle(minimum), anchor), angle_near(angle(maximum), anchor));
	if (ring.outside(range, roundoff))
	    continue;
	if (!angles.Includes(range.Min()) || !angles.Includes(range.Max()))
	    return false;

	for (const ON_Interval &span : {ON_Interval(0.0, split), ON_Interval(split, 1.0)}) {
	    if (!span.IsIncreasing())
		continue;
	    const auto sample = [&](double t) -> Sample {
		const double u = other->Domain(0).ParameterAt(t);
		const ON_3dPoint base = other->PointAt(u, other->Domain(1).Min());
		const double delta = (base - origin) * ring.axis;
		const ON_3dVector foot = base - origin - delta * ring.axis;
		double f;
		if (drift_length <= roundoff) {
		    f = levels.NormalizedParameterAt(side * rise(foot.Length() - ring.major) - delta);
		} else {
		    // The branch bounds bracket the unique root. Stop when
		    // the whole bracket fits in the model roundoff budget.
		    ON_Interval bracket(0.0, 1.0);
		    for (int i = 0; i < std::numeric_limits<double>::digits; ++i) {
			if (bracket.Length() <= interval_limit)
			    break;
			const double mid = bracket.Mid();
			const double dr = (foot + mid * drift).Length() - ring.major;
			const double gap = levels.ParameterAt(mid) + delta - side * rise(dr);
			bracket[gap * height > 0.0 ? 1 : 0] = mid;
		    }
		    f = bracket.Mid();
		}
		const ON_3dVector radial = foot + f * drift;
		const double dr = radial.Length() - ring.major;
		const double h = side * rise(dr);
		double turn = ring.turn(radial);
		if ((EQUAL(t, span.Min()) || EQUAL(t, span.Max())) &&
		    (turn <= ON_ZERO_TOLERANCE || turn >= 1.0 - ON_ZERO_TOLERANCE))
		    turn = (t < span.Mid()) == forward ? 0.0 : 1.0;
		const double alpha = angle_near(ring.profile_angle(dr, h), anchor);
		const ON_3dPoint uv(ring.uv(turn, alpha));
		const ON_3dPoint st(u, other->Domain(1).ParameterAt(f), 0.0);
		return {base + f * wall.ruling, reverse ? st : uv, reverse ? uv : st};
	    };
	    if (!fit.append(pending, span, sample))
		return false;
	}
    }
    return !pending.Count() || append_section_events(events, pending);
}


// A cylinder concentric with a shortened torus cuts its profile at
// fixed heights. A walk along the shortened rim can oscillate across
// that height, leaving many small loops at the next coplanar join.
static bool
partial_coaxial_sections(const ON_Surface &a, const ON_Surface &b,
    ON_ClassArray<ON_SSX_EVENT> &events, const torus_sections::Ring &ring,
    bool reverse, double tolerance, double clearance, double roundoff)
{
    Profile wall;
    if (!wall.load(reverse ? &a : &b, roundoff) || !wall.circular(ring.axis, roundoff))
	return false;
    const double start = (wall.center - ring.center) * ring.axis;
    const double height = wall.ruling * ring.axis;
    if (std::fabs(height) <= tolerance ||
	(wall.center - ring.center - start * ring.axis).Length() > roundoff ||
	(wall.ruling - height * ring.axis).Length() > roundoff)
	return false;

    const double radius = wall.a.Length();
    const double dr = radius - ring.major;
    if (std::fabs(dr) >= ring.minor - clearance)
	return false;
    const double rise = std::sqrt((ring.minor - dr) * (ring.minor + dr));
    const ON_3dVector x = wall.a / radius, y = wall.b / radius;
    const bool forward = ON_CrossProduct(x, y) * ring.axis > 0.0;
    const double seam = ring.turn(x);
    const double split = seam > 0.0 && seam < 1.0 ? seam : 1.0;
    const ON_Interval levels(start, start + height);
    const SectionFit fit(a, b, tolerance);
    ON_ClassArray<ON_SSX_EVENT> pending;
    for (double h : {-rise, rise}) {
	const double angle = ring.meridian(dr, h, roundoff);
	if (ring.outside(angle, tolerance) || h < levels.Min() - tolerance ||
	    h > levels.Max() + tolerance)
	    continue;
	if (ring.outside(angle, roundoff) || h < levels.Min() - roundoff ||
	    h > levels.Max() + roundoff)
	    return false;
	const double f = std::clamp(levels.NormalizedParameterAt(h), 0.0, 1.0);
	const double v = wall.surface->Domain(1).ParameterAt(f);

	// Split at the cylinder seam. Its rational circle parameter
	// and the torus rotation advance at different rates.
	for (const ON_Interval &span : {ON_Interval(0.0, split), ON_Interval(split, 1.0)}) {
	    if (!span.IsIncreasing())
		continue;
	    const auto sample = [&](double t) -> Sample {
		const double theta = ring.surface->m_angle.ParameterAt(t);
		const ON_3dVector radial = std::cos(theta) * ring.x + std::sin(theta) * ring.y;
		double u = quadrant_fraction(x * radial, y * radial);
		if ((EQUAL(t, span.Min()) || EQUAL(t, span.Max())) &&
		    (radial - x).Length() * radius <= roundoff)
		    u = (t < span.Mid()) == forward ? 0.0 : 1.0;
		const ON_3dPoint uv(ring.uv(t, angle));
		const ON_3dPoint st(wall.surface->Domain(0).ParameterAt(u), v, 0.0);
		const ON_3dPoint point = ring.center + radius * radial + h * ring.axis;
		return {point, reverse ? st : uv, reverse ? uv : st};
	    };
	    if (!fit.append(pending, span, sample))
		return false;
	}
    }
    return !pending.Count() || append_section_events(events, pending);
}


static bool
ruled_torus(const ON_Surface *a, const ON_Surface *b,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance, double clearance)
{
    const bool reverse = !ON_RevSurface::Cast(a);
    const ON_Surface *other = reverse ? a : b;
    const auto *source = ON_RevSurface::Cast(reverse ? b : a);
    if (!source || !ON_NurbsSurface::Cast(other) ||
	other->Degree(0) != 2 || other->Degree(1) != 1)
	return false;

    const double scale = std::max(ruled_coordinate_scale(*a), ruled_coordinate_scale(*b));
    const double roundoff = ruled_identity_tolerance(scale, tolerance);
    torus_sections::Ring ring;
    if (ring.load(source, roundoff))
	return full_turn_sections(a, b, events, ring, *source, reverse, tolerance, clearance, roundoff);

    // Shrinking a face can remove the rotation seam. Complete the
    // turn in the same parameterization and require the entire trace
    // to lie in the retained chart. A partial cut needs clipping.
    const ON_Interval turn(0.0, 2.0 * ON_PI);
    if (!source->m_angle.IsIncreasing() || !turn.Includes(source->m_angle) ||
	source->m_angle.Length() >= turn.Length() || !source->m_t.IsIncreasing() ||
	!ring.load_support(source, roundoff))
	return false;
    if (partial_coaxial_sections(*a, *b, events, ring, reverse, tolerance, clearance, roundoff))
	return true;
    ON_RevSurface support(*source);
    for (int end : {0, 1})
	support.m_t[end] = source->m_t.ParameterAt(source->m_angle.NormalizedParameterAt(turn[end]));
    support.m_angle = turn;
    ON_ClassArray<ON_SSX_EVENT> pending;
    if (!ring.load(&support, roundoff) ||
	!full_turn_sections(reverse ? a : &support, reverse ? &support : b,
	    pending, ring, *source, reverse, tolerance, clearance, roundoff))
	return false;
    for (int i = 0; i < pending.Count(); ++i) {
	const ON_Curve *curve = reverse ? pending[i].m_curveB : pending[i].m_curveA;
	if (!curve)
	    return false;
	const ON_BoundingBox box = curve->BoundingBox();
	if (!box.IsValid() || !source->m_t.Includes(box.m_min[ring.rotation]) ||
	    !source->m_t.Includes(box.m_max[ring.rotation]))
	    return false;
    }
    return !pending.Count() || append_section_events(events, pending);
}


// With only part of the cap left, its plane no longer supplies the
// entire contact. An outward wall meets the spheroid only on its
// rim. Split at the poles, where longitude changes discontinuously.
static bool
rim_meridians(const ON_NurbsSurface &wall, const MeridianWall &strip,
    const SpheroidRevolutionGeometry &shape, bool wall_first, bool first_pole,
    ON_ClassArray<ON_SSX_EVENT> &events)
{
    const auto &profile = shape.profile_nurbs;
    // The complete profile has two quadratic spans with a double
    // equator knot. Arc-length parameters require a different lift.
    if (shape.pole_side || shape.profile_nurbs_form != 1 ||
	!quadratic_quadrants(wall, 0, 4) || !wall.IsClosed(0) ||
	!EQUAL(profile.Knot(2), profile.Domain().Mid()) ||
	!EQUAL(profile.Knot(3), profile.Domain().Mid()))
	return false;
    // spheroid_quadrants verifies each conic. Uniform endpoint
    // weights additionally give it the wall's parameterization.
    const double tol = shape.identity_tolerance;
    const double weight_tol = tol / std::max(shape.radial_radius, shape.axial_radius);
    for (int i : {2, 4}) {
	if (std::fabs(profile.Weight(i) / profile.Weight(0) - 1.0) > weight_tol)
	    return false;
    }

    const double rim_t = wall.Domain(1)[strip.end];
    const ON_Interval v = profile.Domain();
    const double seed = shape.full_domains[shape.rotation_direction].Mid();
    const auto latitude = [&](const ON_3dPoint &point) {
	if (point.DistanceTo(profile.PointAtStart()) <= tol)
	    return v.Min();
	if (point.DistanceTo(profile.PointAtEnd()) <= tol)
	    return v.Max();
	return v.Mid();
    };
    ON_ClassArray<ON_SSX_EVENT> pending;
    // A pole-to-pole branch spans two quadrants. An equatorial
    // seam leaves a single quadrant at each end of the domain.
    const int quadrants = wall.SpanCount(0);
    for (int i = 0; i < quadrants;) {
	const int next = std::min(quadrants, i == 0 && !first_pole ? 1 : i + 2);
	const ON_Interval span(wall.Knot(0, 2 * i), wall.Knot(0, 2 * next));
	std::unique_ptr<ON_Curve> arc(wall.IsoCurve(0, rim_t));
	ON_2dPoint start;
	if (!arc || !arc->Trim(span) || !meridian_surface_parameter(shape,
		arc->PointAt(span.Mid()), seed, tol, start))
	    return false;
	ON_2dPoint finish(start);
	start[shape.profile_direction] = latitude(arc->PointAtStart());
	finish[shape.profile_direction] = latitude(arc->PointAtEnd());
	if (!strip.append(pending, wall, *shape.revolution, wall_first, std::move(arc),
		start, finish, tol))
	    return false;
	i = next;
    }
    return append_section_events(events, pending);
}


// A capped taper can cut a spheroid twice, once at the equator and
// again just inside the wall. In unit spheroid coordinates the ruling
// starts at e = (cos u, sin u, 0) and advances by (w, h). Factoring
// out the cap root gives t = -2 e.w / (h^2 + |w|^2).
static bool
equatorial_cap_sections(const ON_BrepFace &face, const ON_NurbsSurface &wall,
    const MeridianWall &strip, const SpheroidRevolutionGeometry &shape, bool wall_first,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance)
{
    const double tol = shape.identity_tolerance;
    const ON_3dVector &axis = shape.axis_direction;
    if (shape.pole_side || !elliptical_strip(&wall) ||
	!has_matching_cap(face, 0, strip.end, shape.center, axis, tol))
	return false;

    const Rail &rim = strip.rim;
    const double r = shape.radial_radius;
    const double h = (strip.axis * axis) / shape.axial_radius;
    const double height = std::fabs(h) * shape.axial_radius;
    if (height <= tolerance)
	return false;
    const double da = strip.loss_a, db = strip.loss_b;
    const double x = (strip.axis * rim.a) / (r*r);
    const double y = (strip.axis * rim.b) / (r*r);
    const double drift = std::hypot(x, y);
    // Bound -e.w = da cos^2 + db sin^2 - x cos - y sin.
    // Completing the square along the steeper taper sharpens the
    // bound when the axis leans farther than the smaller radial loss.
    double lower = std::min(da, db) - drift;
    if (da > db)
	lower = std::max(lower, db - std::fabs(y) - x*x / (4.0 * (da - db)));
    if (db > da)
	lower = std::max(lower, da - std::fabs(x) - y*y / (4.0 * (db - da)));
    const double taper = std::max(std::fabs(da), std::fabs(db));
    const double width = drift + taper;
    const double limit = 2.0 * width / (h*h);
    // The cap root was factored out, so a small positive second
    // root is unambiguous even within the intersection tolerance.
    // Require separation above the uncertainty of the shared rim.
    if (2.0 * lower * height <= tol * (h*h + width*width) ||
	(1.0 - limit) * height <= tolerance)
	return false;

    // A positive angular derivative guarantees just one seam crossing.
    // Bound the change in det(e,e') = 1 from adding t*w to e.
    const double rate = 2.0 * (drift + std::fabs(da - db) + limit * width * taper) / (h*h);
    const double displacement = limit * width;
    const double change = rate * width + limit * taper;
    if (displacement + change + displacement * change >= 1.0)
	return false;

    const ON_Interval v = wall.Domain(1);
    const auto parameter = [&](double u) {
	const ON_3dVector e = wall.PointAt(u, v[strip.end]) - rim.center;
	const double a = (e * rim.a) / (r*r), b = (e * rim.b) / (r*r);
	const double p = x - da*a, q = y - db*b;
	const double t = -2.0 * (a*p + b*q) / (h*h + p*p + q*q);
	return ON_3dPoint(u, v.ParameterAt(strip.end ? 1.0 - t : t), 0.0);
    };
    const ON_Interval domain = wall.Domain(0);
    const auto angle = [&](double u) {
	const ON_3dPoint uv = parameter(u);
	const ON_3dVector p = wall.PointAt(uv.x, uv.y) - shape.center;
	return std::atan2(p * shape.azimuthal_direction, p * shape.radial_direction)
	    - shape.angle_domain.Min();
    };
    const double turn = 2.0 * ON_PI;
    const int direction = ON_CrossProduct(rim.a, rim.b) * axis > 0.0 ? 1 : -1;
    const double start = angle_near(angle(domain.Min()), ON_PI);
    const auto phase = [&](double u) {
	return angle_near(angle(u), start + direction * turn * domain.NormalizedParameterAt(u));
    };
    double split = domain.Min();
    if (std::min(start, turn - start) * r > tol) {
	split = section_transition(domain, [&](double u) {
	    return direction > 0 ? phase(u) < turn : phase(u) > 0.0;
	});
    }
    const ON_Surface &other = *shape.revolution;
    const SectionFit fit(wall_first ? wall : other, wall_first ? other : wall, tolerance);
    ON_ClassArray<ON_SSX_EVENT> pending;
    for (const ON_Interval &span : {ON_Interval(domain.Min(), split), ON_Interval(split, domain.Max())}) {
	if (!span.IsIncreasing())
	    continue;
	const double offset = std::floor(phase(span.Mid()) / turn);
	const auto sample = [&](double u) -> Sample {
	    const ON_3dPoint uv = parameter(u);
	    const ON_3dPoint point = wall.PointAt(uv.x, uv.y);
	    const double seed = shape.revolution->m_t.ParameterAt(phase(u) / turn - offset);
	    ON_2dPoint st;
	    if (!meridian_surface_parameter(shape, point, seed, tolerance, st))
		return {ON_3dPoint::UnsetPoint, uv, uv};
	    return {point, wall_first ? uv : ON_3dPoint(st), wall_first ? ON_3dPoint(st) : uv};
	};
	if (!fit.append(pending, span, sample, 0.5))
	    return false;
    }
    return append_section_events(events, pending);
}


// In unit spheroid coordinates a ruling starts at (a,b,0) and
// moves by (-da*a,-db*b,h). A full cap supplies the rim root.
// Factoring it out leaves a linear equation.
static bool
meridian_cap_sections(const ON_BrepFace &face, const ON_Surface *other,
    bool wall_first, ON_ClassArray<ON_SSX_EVENT> &events, double tolerance)
{
    const ON_NurbsSurface *wall = ON_NurbsSurface::Cast(face.SurfaceOf());
    SpheroidRevolutionGeometry shape;
    if (!wall || wall->Degree(1) != 1 || wall->CVCount(1) != 2 ||
	wall->Degree(0) != 2 || wall->CVCount(0) > 9 || !wall->IsClamped(0) ||
	wall->CVCount(0) != 2 * wall->SpanCount(0) + 1 ||
	!spheroid_quadrants(other, tolerance, shape))
	return false;

    const double tol = shape.identity_tolerance;
    const double weight_tol = tol / std::max(shape.radial_radius, shape.axial_radius);
    MeridianWall strip;
    if (!strip.load(*wall, shape.center, tol, weight_tol) || strip.axis.Length() <= tolerance)
	return false;

    if (strip.rim.circular(shape.axis_direction, tol) &&
	std::fabs(strip.rim.a.Length() - shape.radial_radius) <= tol)
	return equatorial_cap_sections(face, *wall, strip, shape, wall_first, events, tolerance);

    const ON_3dVector pole = shape.axial_radius * shape.axis_direction;
    const auto at_pole = [&](const ON_3dVector &v) {
	return (v - pole).Length() <= tol || (v + pole).Length() <= tol;
    };
    const Rail &rim = strip.rim;
    const bool first_pole = at_pole(rim.a);
    const ON_3dVector radial = first_pole ? rim.b : rim.a;
    ON_3dVector normal = ON_CrossProduct(shape.axis_direction, radial);
    if ((!first_pole && !at_pole(rim.b)) ||
	std::fabs(radial * shape.axis_direction) > tol ||
	std::fabs(radial.Length() - shape.radial_radius) > tol ||
	!normal.Unitize() || ON_CrossProduct(normal, strip.axis).Length() > tol)
	return false;

    const double da = strip.loss_a, db = strip.loss_b;
    const bool capped = has_matching_cap(face, 0, strip.end, shape.center, strip.axis, tol);
    if (std::max(da, db) <= 0.0)
	return capped || rim_meridians(*wall, strip, shape, wall_first, first_pole, events);
    if (!capped)
	return false;

    // Since a^2 + b^2 = 1 the second root is bounded by the
    // two principal-axis roots. Only fit a complete crossing away
    // from both ends, the poles and the revolution seam.
    const double length = strip.axis.Length();
    const double h = length / shape.radial_radius;
    const auto depth = [h, length](double loss) {
	return length * 2.0 * loss / (h*h + loss*loss);
    };
    const ON_3dVector seam = std::cos(shape.angle_domain.Min()) * shape.radial_direction +
	std::sin(shape.angle_domain.Min()) * shape.azimuthal_direction;
    if (shape.pole_side || strip.axis * seam >= -tol ||
	!quadratic_quadrants(*wall, 0, 4) || !wall->IsClosed(0) ||
	std::min(depth(da), depth(db)) <= tolerance ||
	std::max(depth(da), depth(db)) >= length - tolerance)
	return false;

    const ON_Interval v = wall->Domain(1);
    const double seed = shape.full_domains[shape.rotation_direction].Mid();
    const auto sample = [&](double u) -> Sample {
	const ON_3dVector p = wall->PointAt(u, v[strip.end]) - rim.center;
	const double a = (p * rim.a) / (rim.a * rim.a);
	const double b = (p * rim.b) / (rim.b * rim.b);
	const double t = 2.0 * (da*a*a + db*b*b) / (h*h + da*da*a*a + db*db*b*b);
	const ON_3dPoint uv(u, v.ParameterAt(strip.end ? 1.0 - t : t), 0.0);
	const ON_3dPoint point = wall->PointAt(uv.x, uv.y);
	ON_2dPoint parameter;
	if (!meridian_surface_parameter(shape, point, seed, tolerance, parameter))
	    return {ON_3dPoint::UnsetPoint, uv, uv};
	const ON_3dPoint st(parameter);
	return {point, wall_first ? uv : st, wall_first ? st : uv};
    };
    const SectionFit fit(wall_first ? *wall : *other, wall_first ? *other : *wall, tolerance);
    ON_ClassArray<ON_SSX_EVENT> pending;
    return fit.append(pending, wall->Domain(0), sample) && append_section_events(events, pending);
}


// At the seam the side of the arc determines whether to use the
// start or end of the longitude domain, even when y is exactly zero.
static double
half_longitude(const ON_3dVector &w, bool whole, bool back)
{
    const double u = quadrant_fraction(std::atan2(std::fabs(w.y), w.x));
    if (!whole)
	return 2.0 * u;
    return back ? 1.0 - u : u;
}


// In unit-sphere coordinates y = 0 contains the longitude seam and
// both poles. Split transverse sections at that plane so each arc
// stays on one branch of longitude, including at its endpoints.
// A half ellipsoid retains only the arc on the y >= 0 side.
static bool
plane_ellipsoid(const ON_Surface *first, const ON_Surface *second,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance)
{
    const bool plane_first = first->Degree(0) == 1 && first->Degree(1) == 1;
    const ON_Surface *flat = plane_first ? first : second;
    const ON_NurbsSurface *shell = ON_NurbsSurface::Cast(plane_first ? second : first);
    bool whole;
    if (!shell || flat->Degree(0) != 1 || flat->Degree(1) != 1 ||
	!ellipsoid_quadrants(*shell, whole))
	return false;

    const double roundoff = ruled_identity_tolerance(ruled_coordinate_scale(*shell), tolerance);
    Rail equator;
    ON_3dVector pole;
    AffinePlanarSurface mapping;
    ON_Plane plane;
    if (!ellipsoid_frame(*shell, roundoff, equator, pole) ||
	!affine_planar_surface_mapping(flat, mapping) || !flat->IsPlanar(&plane))
	return false;
    ON_3dVector rim_normal = ON_CrossProduct(equator.a, pole);
    if (!rim_normal.Unitize() || std::fabs(rim_normal * equator.b) <= tolerance)
	return false;

    // The support of the sphere along the pulled-back normal is its
    // length. Restricting the same dot product to y = 0 drops one term.
    const ON_3dVector n = plane.Normal();
    ON_3dVector normal(n * equator.a, n * equator.b, n * pole);
    const double offset = -plane.DistanceTo(equator.center);
    const double rim = std::hypot(normal.x, normal.z);
    const bool ring = whole && std::fabs(offset) > rim + tolerance;
    if (ring) {
	if (std::fabs(offset) + tolerance >= normal.Length())
	    return false;
    } else if (std::fabs(offset) + tolerance >= rim ||
	std::fabs(offset - normal.z) <= tolerance || std::fabs(offset + normal.z) <= tolerance) {
	return false;
    }
    const double distance = offset / normal.Length();
    if (!normal.Unitize())
	return false;
    const ON_3dVector center = distance * normal;
    const double radius = std::sqrt((1.0 - distance) * (1.0 + distance));
    ON_3dVector across;
    if (ring)
	across.PerpendicularTo(normal);
    else
	across = ON_CrossProduct(normal, ON_3dVector::YAxis);
    if (!across.Unitize())
	return false;
    const ON_3dVector x = radius * ON_CrossProduct(across, normal);
    const ON_3dVector y = radius * across;
    if (!ring && !(x.y > std::fabs(center.y)))
	return false;
    const double angle = ring ? ON_PI : std::acos(-center.y / x.y);
    const auto sample = [&](double t, bool negative_y) -> Sample {
	const ON_3dVector w = center + std::cos(t) * x + std::sin(t) * y;
	const ON_3dPoint point = equator.center + w.x * equator.a + w.y * equator.b + w.z * pole;
	ON_2dPoint uv;
	if (!mapping.ParametersAt(point, uv))
	    return {ON_3dPoint::UnsetPoint, {}, {}};
	const double u = ring ? quadrant_fraction(w.x, w.y) : half_longitude(w, whole, negative_y);
	const ON_3dPoint st(ellipsoid_uv(*shell, w, u));
	const ON_3dPoint ab(uv);
	return {point, plane_first ? ab : st, plane_first ? st : ab};
    };
    const SectionFit fit(*first, *second, tolerance);
    ON_ClassArray<ON_SSX_EVENT> pending;
    if (!fit.append(pending, ON_Interval(-angle, angle),
	    [&](double t) { return sample(t, false); }))
	return false;
    if (whole && !ring && !fit.append(pending, ON_Interval(angle, 2.0 * ON_PI - angle),
	    [&](double t) { return sample(t, true); }))
	return false;
    return append_section_events(events, pending);
}


// The centers lie on a principal axis of the ellipsoid. In its
// normalized coordinates, measure t from the tip nearest the other
// center. With x = +/- (1-t), both implicit equations are linear in
// the squares of the remaining coordinates:
//
//     y^2 + z^2 = t(2-t)
//     beta*y^2 + gamma*z^2 = radius^2 - (tip - a*t)^2
//
// Solve the two end sections first. Sampling through a tip can miss
// the narrow turn between the two sides of the intersection.
static bool
aligned_spheroid_sections(const ON_Surface *surface, const ON_Surface *other,
    bool shell_first, ON_ClassArray<ON_SSX_EVENT> &events, double tolerance)
{
    const auto *shell = ON_NurbsSurface::Cast(surface);
    bool whole;
    SpheroidRevolutionGeometry shape;
    if (!shell || !ellipsoid_quadrants(*shell, whole) ||
	!spheroid_quadrants(other, tolerance, shape) || shape.pole_side)
	return false;

    Rail rim;
    ON_3dVector pole;
    const double tol = shape.identity_tolerance;
    if (!ellipsoid_frame(*shell, tol, rim, pole))
	return false;
    const double a = rim.a.Length(), b = rim.b.Length(), c = pole.Length();
    const double radius = shape.radial_radius;
    const ON_3dVector delta = shape.center - rim.center;
    const double d = delta.Length();
    if (std::min({a, b, c}) <= tolerance || d <= radius + tol)
	return false;
    const ON_3dVector axis = delta / d;
    const double tip = a - d;
    if (tip <= tol || tip >= radius - tol ||
	ON_CrossProduct(axis, rim.a).Length() > tol ||
	ON_CrossProduct(shape.axis_direction, rim.b).Length() > tol ||
	std::fabs(axis * rim.b) > tol || std::fabs(axis * pole) > tol ||
	std::fabs(pole * shape.axis_direction) > tol)
	return false;

    // With the tip inside the spheroid and both quadratics concave,
    // each squared coordinate has exactly one positive root. Use
    // factored differences at the tip and avoid cancellation for
    // either sign of the linear term.
    const double scaled = b * radius / shape.axial_radius;
    if (a <= scaled + tol || scaled <= c + tol)
	return false;
    const double beta = scaled*scaled, gamma = c*c;
    const double gap = (radius - tip) * (radius + tip);
    const auto root = [&](double weight) {
	const double A = a*a - weight, B = a*tip - weight;
	const double disc = std::sqrt(B*B + A*gap);
	return B > 0.0 ? (disc + B) / A : gap / (disc - B);
    };
    const double lo = root(beta), hi = root(gamma);
    // Keep both branches beyond the spheroid center, clear of the
    // rotation seam and poles. Leave other charts to the general SSI.
    if (!(lo > 0.0 && lo < hi && a*hi < tip - tol) ||
	axis * shape.radial_direction > tol / radius)
	return false;

    // A sine parameter cancels the square-root singularity at both
    // ends. Evaluate the factored quadratics so both charts use the
    // same zero at the meridian and the same turn at the equator.
    const double sign = axis * rim.a < 0.0 ? -1.0 : 1.0;
    const double factor = (hi - lo) / (beta - gamma);
    const double seed = shape.full_domains[shape.rotation_direction].Mid();
    const ON_Interval span(-M_PI_2, M_PI_2);
    const auto sample = [&](double angle, bool back) -> Sample {
	const double s = std::sin(angle);
	const double t = lo + (hi - lo)*s*s;
	const double y = span.Includes(angle, true) ?
	    std::cos(angle) * std::sqrt(factor * ((a*a - gamma)*t + gap/hi)) : 0.0;
	const double z = s * std::sqrt(factor * ((a*a - beta)*t + gap/lo));
	const ON_3dVector w(sign * (1.0 - t), back ? -y : y, z);
	const ON_3dPoint p = rim.center + w.x*rim.a + w.y*rim.b + w.z*pole;
	const ON_3dPoint uv(ellipsoid_uv(*shell, w, half_longitude(w, whole, back)));
	ON_2dPoint st;
	if (!meridian_surface_parameter(shape, p, seed, tolerance, st))
	    return {ON_3dPoint::UnsetPoint, {}, {}};
	return {p, shell_first ? uv : ON_3dPoint(st), shell_first ? ON_3dPoint(st) : uv};
    };
    const SectionFit fit(shell_first ? *surface : *other,
	shell_first ? *other : *surface, tolerance);
    ON_ClassArray<ON_SSX_EVENT> pending;
    for (bool back : {false, true}) {
	if (back && !whole)
	    break;
	if (!fit.append(pending, span, [&](double s) { return sample(s, back); }, 0.5))
	    return false;
    }
    return append_section_events(events, pending);
}


} // namespace elliptical_sections


// A plane cuts a polynomial patch along the zero set of its signed
// height. Isolate regular arcs in individual Bezier spans so a bend
// at a multiple knot cannot be smoothed away by the section fit.
struct BicubicSection {
    const ON_NurbsSurface &surface;
    const AffinePlanarSurface &mapping;
    ON_Plane plane;
    bool plane_first;
    elliptical_sections::SectionFit fit;
    double roundoff;
    ON_ClassArray<ON_SSX_EVENT> pending;
    // Bound the entire patch walk as well as each individual fit.
    size_t visited = 0;

    using Box = std::array<ON_Interval, 2>;

    ON_2dPoint root(int dir, const ON_Interval &span, double fixed) const
    {
	const auto uv = [&](double t) {
	    return dir ? ON_2dPoint(fixed, t) : ON_2dPoint(t, fixed);
	};
	const auto negative = [&](double t) {
	    const auto p = uv(t);
	    return plane.DistanceTo(surface.PointAt(p.x, p.y)) < 0.0;
	};
	const bool start = negative(span.Min());
	return uv(elliptical_sections::section_transition(span,
	    [&](double t) { return negative(t) == start; }));
    }

    bool trace(const ON_BezierSurface &patch, const Box &box, int depth)
    {
	if (++visited > fit.max_segments)
	    return false;
	constexpr int degree = cubic_degree;
	double height[degree + 1][degree + 1];
	bool positive = true, negative = true;
	for (int i = 0; i <= degree; ++i) {
	    for (int j = 0; j <= degree; ++j) {
		ON_3dPoint point;
		if (!patch.GetCV(i, j, point))
		    return false;
		const double h = plane.DistanceTo(point);
		height[i][j] = h;
		positive = positive && h > roundoff;
		negative = negative && h < -roundoff;
	    }
	}
	if (positive || negative)
	    return true;

	// A strict derivative sign makes each line in that direction
	// meet the plane at most once. Prefer the better conditioned
	// coordinate if both partials are bounded away from zero.
	int solve = -1;
	double best = roundoff;
	ON_2dPoint ends[2];
	int hits = 0;
	for (int dir : {0, 1}) {
	    const auto value = [&](int i, int j) {
		return dir ? height[j][i] : height[i][j];
	    };
	    double increasing = ON_DBL_MAX, decreasing = ON_DBL_MAX;
	    for (int j = 0; j <= degree; ++j) {
		int changes = 0;
		for (int i = 0; i < degree; ++i) {
		    const double a = value(i, j), b = value(i + 1, j);
		    increasing = std::min(increasing, b - a);
		    decreasing = std::min(decreasing, a - b);
		    if ((a < 0.0) != (b < 0.0))
			++changes;
		}
		if (j && j != degree)
		    continue;
		// Bernstein sign variation bounds the number of edge
		// roots. Subdivide if the edge may hide a second hit.
		// A corner on the plane survives every subdivision.
		// Leave vertex contacts to the general evaluator.
		if (std::fabs(value(0, j)) <= roundoff || std::fabs(value(degree, j)) <= roundoff)
		    return false;
		if (changes > 1 || (changes && hits == 2))
		    return split(patch, box, depth);
		if (changes)
		    ends[hits++] = root(dir, box[dir], box[1 - dir][j ? 1 : 0]);
	    }
	    const double slope = std::max(increasing, decreasing);
	    if (slope > best) {
		solve = dir;
		best = slope;
	    }
	}
	if (solve >= 0 && !hits)
	    return true;
	if (solve < 0 || hits != 2)
	    return split(patch, box, depth);

	const int along = 1 - solve;
	if (ends[0][along] > ends[1][along])
	    std::swap(ends[0], ends[1]);
	const ON_Interval span(ends[0][along], ends[1][along]);
	const auto sample = [&](double t) -> elliptical_sections::Sample {
	    const ON_2dPoint uv = t <= span.Min() ? ends[0] :
		t >= span.Max() ? ends[1] : root(solve, box[solve], t);
	    const ON_3dPoint point = surface.PointAt(uv.x, uv.y);
	    ON_2dPoint st;
	    if (!mapping.ParametersAt(point, st))
		return {ON_3dPoint::UnsetPoint, {}, {}};
	    return {point, plane_first ? st : uv, plane_first ? uv : st};
	};
	return span.IsIncreasing() && fit.append(pending, span, sample, 0.5);
    }

    bool split(const ON_BezierSurface &patch, Box box, int depth)
    {
	const int dir = depth % 2;
	ON_BezierSurface left, right;
	if (depth >= fit.max_depth || !patch.Split(dir, 0.5, left, right))
	    return false;
	const ON_Interval span = box[dir];
	box[dir][1] = span.Mid();
	if (!trace(left, box, depth + 1))
	    return false;
	box[dir] = ON_Interval(span.Mid(), span.Max());
	return trace(right, box, depth + 1);
    }
};


static bool
bicubic_plane_sections(const ON_Surface *first, const ON_Surface *second,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance)
{
    const bool plane_first = first->Degree(0) == 1 && first->Degree(1) == 1;
    const ON_Surface *flat = plane_first ? first : second;
    const auto *s = ON_NurbsSurface::Cast(plane_first ? second : first);
    AffinePlanarSurface mapping;
    if (!s || !polynomial_bicubic(*s) ||
	!affine_planar_surface_mapping(flat, mapping) || s->IsPlanar())
	return false;
    const double roundoff = ruled_identity_tolerance(ruled_coordinate_scale(*s), tolerance);
    BicubicSection cut{*s, mapping, mapping.SupportingPlane(), plane_first,
	elliptical_sections::SectionFit(*first, *second, tolerance), roundoff, {}};
    if (!cut.plane.IsValid())
	return false;
    const auto span = [&](int dir, int index) {
	const int knot = index + s->Degree(dir) - 1;
	return ON_Interval(s->Knot(dir, knot), s->Knot(dir, knot + 1));
    };
    for (int i = 0; i < s->CVCount(0) - s->Degree(0); ++i) {
	for (int j = 0; j < s->CVCount(1) - s->Degree(1); ++j) {
	    const BicubicSection::Box box{span(0, i), span(1, j)};
	    if (!box[0].IsIncreasing() || !box[1].IsIncreasing())
		continue;
	    ON_BezierSurface patch;
	    if (!s->ConvertSpanToBezier(i, j, patch) || !cut.trace(patch, box, 0))
		return false;
	}
    }
    return append_section_events(events, cut.pending);
}


// The wall and cap cuts meet at the two crossings of the rim and
// the spheroid's planar section. Solve the circles first, even when
// the strip left on the cap is narrower than the fitting tolerance.
bool
boolean_spheroid_rim_section(SpheroidRimSection &section,
    const ON_Surface &side, const ON_Surface &dome, const BrepSpheroid &shape,
    const ON_Plane &rim, double tol, double fit_limit)
{
    using namespace elliptical_sections;
    const ON_NurbsSurface *wall = elliptical_strip(&side);
    MeridianWall strip;
    const ON_3dVector &axis = rim.zaxis;
    const ON_RevSurface *rev = ON_RevSurface::Cast(&dome);
    if (!wall || !strip.load(*wall, rim.origin, tol) ||
	!strip.rim.circular(axis, tol) || !rev || rev->m_bTransposed)
	return false;
    const double r = strip.rim.a.Length();
    const double growth = -strip.loss_a * r;
    const double height = strip.axis * axis;
    const ON_3dVector drift = strip.axis - height * axis;
    if (height <= tol || std::fabs(growth + strip.loss_b * r) > tol ||
	growth < drift.Length() - tol)
	return false;

    // Scale only the axial coordinate to turn the spheroid into a
    // sphere. The cap plane and both angular parameters are unchanged.
    const double radius = shape.radial_radius;
    const double scale = radius / shape.axial_radius;
    const ON_3dVector delta = rim.origin - shape.center;
    const double z = (delta * axis) * scale;
    const double h = height * scale;
    const ON_3dVector offset = delta - (delta * axis) * axis;
    const double d = offset.Length();
    const double constant = (r - radius) * (r + radius) + d*d + z*z;
    const double slope = 2.0 * r * d;
    if (d <= tol || d >= r || h + z <= radius + tol ||
	slope - std::fabs(constant) <= tol * (r + radius))
	return false;

    // Along a ruling in radial direction e the implicit equation is
    // A t^2 + 2 B t + C = 0. C < 0 gives exactly one exit. For C >= 0
    // exclude a second, detached cut. Since A >= h^2, only C <=
    // min(B,0)^2 / h^2 can admit one. Bound B on that angular range.
    const double base = r * growth + offset * drift + z*h;
    const ON_3dVector linear = r * drift + growth * offset;
    const double minimum = base - linear.Length();
    const double uncertainty = tol * (radius + h + r);
    if (minimum <= uncertainty) {
	const double depth = (minimum - uncertainty) / h;
	const double limit = (depth*depth + uncertainty - constant) / slope;
	const double along = linear * rim.xaxis;
	if (along >= 0.0 || limit >= 1.0 ||
	    base + along * limit - std::fabs(linear * rim.yaxis) <= uncertainty)
	    return false;
    }

    // Both seams must lie on retained arcs. Keep the original wall
    // seam, including any earlier cuts at its far end.
    const double cosine = -constant / slope;
    const double sine = std::sqrt((1.0 - cosine) * (1.0 + cosine));
    if (strip.rim.a * rim.xaxis <= r * cosine + tol)
	return false;
    const ON_Interval u = wall->Domain(0), v = wall->Domain(1);
    ON_Interval span;
    for (int i : {0, 1}) {
	const ON_3dVector e = cosine * rim.xaxis + (i ? sine : -sine) * rim.yaxis;
	span[i] = u.ParameterAt(quadrant_fraction(e * strip.rim.a, e * strip.rim.b));
    }
    span.MakeIncreasing();
    if (!span.IsIncreasing() || !u.Includes(span, true))
	return false;

    // The dome starts at the retained arc's midpoint. Its meridian
    // may have a rational parameter. Height is monotone up to the pole.
    const ON_Interval longitude = dome.Domain(0), latitude = dome.Domain(1);
    const double sense = rev->m_axis.Tangent() * axis;
    const auto level = [&](double t) {
	return (rev->m_curve->PointAt(t) - rim.origin) * axis;
    };
    const bool ascending = level(latitude.Min()) < level(latitude.Max());
    const auto sample = [&](double a) -> Sample {
	const ON_3dPoint p = wall->PointAt(a, v[strip.end]);
	const ON_3dVector e = (p - strip.rim.center) / r;
	const ON_3dVector velocity = drift + growth * e;
	const double A = h*h + velocity * velocity;
	const double B = base + linear * e;
	const double C = std::min(0.0, constant + 2.0 * r * (offset * e));
	const double root = std::sqrt(B*B - A*C);
	const double t = !span.Includes(a, true) ? 0.0 :
	    (B < 0.0 ? (root - B) / A : -C / (root + B));
	const ON_3dPoint uv(a, v.ParameterAt(strip.end ? 1.0 - t : t), 0.0);
	const ON_3dPoint point = wall->PointAt(uv.x, uv.y);
	const ON_3dVector q = point - shape.center;
	const double angle = std::atan2(sense * (q * rim.yaxis), q * rim.xaxis);
	const double turn = 2.0 * ON_PI;
	const double s = longitude.ParameterAt((angle < 0.0 ? angle + turn : angle) / turn);
	const double meridian = section_transition(latitude, [&](double parameter) {
	    return (level(parameter) < height * t) == ascending;
	});
	return {point, uv, ON_3dPoint(s, meridian, 0.0)};
    };
    const SectionFit fit(side, dome, std::min(fit_limit, d));
    std::vector<SectionCurveSegment> segments;
    return fit.fit(sample, span, 0, segments) &&
	join_section_segments(segments, section.model, section.wall, section.dome);
}


bool
brep_boolean_complete_ellipsoid(const ON_Surface *surface)
{
    const auto *shell = ON_NurbsSurface::Cast(surface);
    bool whole;
    if (!shell || !elliptical_sections::ellipsoid_quadrants(*shell, whole) || !whole)
	return false;
    elliptical_sections::Rail equator;
    ON_3dVector pole;
    const double roundoff = ruled_identity_tolerance(ruled_coordinate_scale(*shell), INTERSECTION_TOL);
    return elliptical_sections::ellipsoid_frame(*shell, roundoff, equator, pole);
}


// An affine image of the box is the convex hull of its eight corners.
// Strict clearance at every corner excludes even tangential contact.
bool
brep_boolean_ellipsoid_contains(const ON_Brep &solid, const ON_BoundingBox &box, double tol)
{
    ON_3dPoint corners[8];
    if (!solid.IsSurface() || !solid.IsSolid() || !box.IsValid() || !box.GetCorners(corners))
	return false;
    const auto &face = solid.m_F[0];
    const auto *surface = face.SurfaceOf();
    if (ON_RevSurface::Cast(surface)) {
	for (const auto &point : corners) {
	    bool inside;
	    if (!brep_boolean_spheroid_side(solid, point, tol, inside) || !inside)
		return false;
	}
	return true;
    }

    const auto *shell = ON_NurbsSurface::Cast(surface);
    bool whole;
    if (!shell || !elliptical_sections::ellipsoid_quadrants(*shell, whole) || !whole)
	return false;
    elliptical_sections::EllipsoidFrame frame;
    const double roundoff = ruled_identity_tolerance(ruled_coordinate_scale(*shell), tol);
    if (!frame.load(*shell, tol, roundoff))
	return false;
    ON_3dPoint point;
    ON_3dVector normal;
    if (!shell->EvNormal(shell->Domain(0).Mid(), shell->Domain(1).Mid(), point, normal) ||
	!((point - frame.origin) * (face.m_bRev ? -normal : normal) > tol))
	return false;

    // Each reciprocal axis bounds one coordinate error, so the
    // Euclidean error is at most sqrt(3) times the largest bound.
    const double margin = std::sqrt(3.0) * (tol + roundoff) * frame.inverse_scale;
    for (const auto &corner : corners)
	if (!(frame.unit_coordinates(corner - frame.origin).Length() < 1.0 - margin))
	    return false;
    return true;
}


// A supporting strip may run past the rim of its face. Restrict the
// ruling parameter to the outer loop before testing for an end contact.
static bool
ruled_face_range(const ON_BrepFace &face, const ON_NurbsSurface &surface,
    int ruling, const ON_Plane &plane, double roundoff, ON_Interval &range)
{
    const ON_BrepLoop *loop = face.OuterLoop();
    if (!loop || !loop->m_pbox.IsValid())
	return false;
    const ON_Interval active(loop->m_pbox.m_min[ruling], loop->m_pbox.m_max[ruling]);
    ON_NurbsSurface strip(surface);
    if (!active.IsIncreasing() || !surface.Domain(ruling).Includes(active) ||
	!strip.Trim(ruling, active))
	return false;

    // Separated rails put every interior station strictly inside
    // the projected range.
    ON_Interval rails[2];
    for (int end : {0, 1}) {
	if (!ruled_rail_range(strip, ruling, end, plane, rails[end]))
	    return false;
    }
    if (rails[0].Min() > rails[1].Min())
	std::swap(rails[0], rails[1]);
    range.Set(rails[0].Min(), rails[1].Max());
    return rails[0].Max() + roundoff < rails[1].Min();
}


// Projection onto the plane normal to a cylinder's axis cannot increase
// the radius of a centered disk. At equal radii an oblique disk touches
// the cylinder only at the two ends of its unforeshortened diameter.
static bool
disk_inside_cylinder(const ON_BrepFace &face, const ON_Surface *wall, double tolerance)
{
    const ON_Surface *flat = face.SurfaceOf();
    if (!flat || !wall || flat->Degree(0) != 1 || flat->Degree(1) != 1 ||
	wall->Degree(0) != 2 || wall->Degree(1) != 1)
	return false;
    const ON_BrepLoop *loop = face.OuterLoop();
    const ON_BrepTrim *trim = loop && loop->TrimCount() == 1 ? loop->Trim(0) : nullptr;
    const ON_BrepEdge *edge = trim ? trim->Edge() : nullptr;
    if (!edge || !edge->IsClosed())
	return false;

    const double scale = std::max(ruled_coordinate_scale(*flat), ruled_coordinate_scale(*wall));
    const double roundoff = ruled_identity_tolerance(scale, tolerance);
    elliptical_sections::Profile cylinder;
    ON_Plane plane;
    ON_Arc rim;
    if (roundoff >= tolerance || !cylinder.load(wall, roundoff) ||
	!cylinder.ruling.Unitize() || !cylinder.circular(cylinder.ruling, roundoff) ||
	!flat->IsPlanar(&plane, roundoff) ||
	!edge->IsArc(&plane, &rim, roundoff) || !rim.IsCircle())
	return false;

    return ON_CrossProduct(rim.Center() - cylinder.center, cylinder.ruling).Length() <= roundoff &&
	rim.Radius() <= cylinder.a.Length() + roundoff &&
	ON_CrossProduct(plane.Normal(), cylinder.ruling).Length() * rim.Radius() > tolerance;
}


// If one rail touches a wall plane and the other is strictly clear
// on the same side, only the first rail can meet the wall. Its plane
// must also support the trimmed wall, or a cut across the wall's
// interior may still be needed.
static bool
ruled_contact_on_wall_rim(const ON_BrepFace &wall, const ON_Surface *surface,
    double tolerance)
{
    const auto *strip = ON_NurbsSurface::Cast(surface);
    const ON_Surface *flat = wall.SurfaceOf();
    if (!strip || !flat || flat->Degree(0) != 1 || flat->Degree(1) != 1)
	return false;
    const int ruling = strip->Degree(0) == 1 ? 0 : 1;
    if (strip->Degree(ruling) != 1 || strip->CVCount(ruling) != 2 ||
	strip->Degree(1 - ruling) < 2)
	return false;
    const double scale = std::max(ruled_coordinate_scale(*strip), ruled_coordinate_scale(*flat));
    const double roundoff = ruled_identity_tolerance(scale, tolerance);
    AffinePlanarSurface map;
    const ON_BrepLoop *rim = wall.OuterLoop();
    if (!rim || roundoff >= tolerance || !affine_planar_surface_mapping(flat, map, roundoff))
	return false;

    const ON_Plane plane = map.SupportingPlane();
    ON_Interval rails[2];
    if (!plane.IsValid() || !ruled_rail_range(*strip, ruling, 0, plane, rails[0]) ||
	!ruled_rail_range(*strip, ruling, 1, plane, rails[1]))
	return false;
    for (int end : {0, 1}) {
	const auto &near_rail = rails[end], &far_rail = rails[1 - end];
	if (near_rail.Min() > roundoff || near_rail.Max() < -roundoff)
	    continue;
	if (!((near_rail.Min() >= -roundoff && far_rail.Min() > tolerance) ||
	      (near_rail.Max() <= roundoff && far_rail.Max() < -tolerance)))
	    continue;

	std::unique_ptr<ON_Curve> rail(strip->IsoCurve(1 - ruling, strip->Domain(ruling)[end]));
	ON_Plane cap;
	ON_Interval controls, wall_range;
	if (!rail || !rail->IsPlanar(&cap, roundoff) ||
	    !ruled_rail_range(*strip, ruling, end, cap, controls) ||
	    controls.Min() < -roundoff || controls.Max() > roundoff)
	    return false;
	for (int i = 0; i < rim->TrimCount(); ++i) {
	    const auto *trim = rim->Trim(i);
	    if (!trim || trim->Degree() != 1 || trim->SpanCount() != 1)
		return false;
	    for (bool last : {false, true}) {
		const auto uv = trim->PointAt(trim->Domain()[last]);
		const auto p = flat->PointAt(uv.x, uv.y);
		if (!p.IsValid() || !wall_range.Union(cap.DistanceTo(p)))
		    return false;
	    }
	}
	return (wall_range.Min() >= -roundoff && wall_range.Max() > tolerance) ||
	    (wall_range.Max() <= roundoff && wall_range.Min() < -tolerance);
    }
    return false;
}


// Spend at most the split count along one ordinary two-surface
// refinement path. A single unresolved piece requires full SSI.
static constexpr int RULED_PROFILE_SPLITS = 2 * (MAX_SSI_DEPTH + 1);


template <typename Separated>
static bool
ruled_spans_separated(const ON_Interval &span, const Separated &separated)
{
    std::vector<ON_Interval> pending{span};
    int splits_left = RULED_PROFILE_SPLITS;
    while (!pending.empty()) {
	const ON_Interval interval = pending.back();
	pending.pop_back();
	if (separated(interval))
	    continue;
	const double mid = interval.Mid();
	if (!splits_left || !interval.Includes(mid, true))
	    return false;
	--splits_left;
	pending.emplace_back(interval.Min(), mid);
	pending.emplace_back(mid, interval.Max());
    }
    return true;
}


// A long, thin strip can lie inside the other wall's bounding box
// and still miss the entire profile. Bound both patches normal to
// the strip and across its rulings. Split only the curved profile
// until every positive-weight hull misses on at least one axis.
static bool
ruled_profile_separated(const ON_NurbsSurface &strip, int along,
    const ON_NurbsSurface &wall, int profile, double roundoff)
{
    ON_Plane plane;
    if (!strip.IsPlanar(&plane, roundoff))
	return false;
    ON_3dPoint p, q;
    if (!strip.GetCV(0, 0, p) || !strip.GetCV(1 - along, along, q))
	return false;
    ON_3dVector across = ON_CrossProduct(plane.zaxis, q - p);
    if (!across.Unitize())
	return false;
    const ON_3dVector axes[] = {plane.zaxis, across};
    double low[2], high[2];
    for (int i = 0; i < 2; ++i) {
	if (!surface_control_hull_projection(&strip, axes[i], low[i], high[i]))
	    return false;
    }
    return ruled_spans_separated(wall.Domain(profile), [&](const ON_Interval &interval) {
	ON_NurbsSurface piece(wall);
	if (!piece.Trim(profile, interval))
	    return false;
	for (int i = 0; i < 2; ++i) {
	    double a, b;
	    if (!surface_control_hull_projection(&piece, axes[i], a, b))
		return false;
	    if (a > high[i] + roundoff || b < low[i] - roundoff)
		return true;
	}
	return false;
    });
}


// A pair of close quadratic strips may stay strictly apart across
// their entire common axial range. In a plane normal to the axis,
// the control triangle of one rail defines a conic. In barycentric
// coordinates divided by the corresponding weights the equation is
// y^2 - 4xz = 0. Bound this same quadratic form on BOTH patches, so
// neither strip needs to follow the reference conic exactly.
struct ConicStrip {
    ON_3dPoint cv[2][3];
    double weight[3];
    ON_Interval height;

    bool load(const ON_NurbsSurface &surface, int ruling,
	const ON_Plane &plane, double roundoff, ON_BoundingBox &bounds)
    {
	if (surface.CVCount(1 - ruling) != 3 || surface.Degree(1 - ruling) != 2)
	    return false;
	for (int end : {0, 1}) {
	    for (int i = 0; i < 3; ++i) {
		const int u = ruling ? i : end;
		const int v = ruling ? end : i;
		ON_3dPoint &p = cv[end][i];
		if (!surface.GetCV(u, v, p) || !p.IsValid() || !bounds.Set(p, true))
		    return false;
		const double w = surface.Weight(u, v);
		if (!(w > 0.0) || !std::isfinite(w) || (end && !EQUAL(w, weight[i])))
		    return false;
		weight[i] = w;
		const double h = plane.DistanceTo(p);
		if (!i)
		    height[end] = h;
		else if (std::fabs(h - height[end]) > roundoff)
		    return false;
	    }
	}
	// A common scale cancels from the rational basis. Bound
	// products away from overflow and underflow.
	const double scale = std::max({weight[0], weight[1], weight[2]});
	for (double &w : weight) {
	    w /= scale;
	    if (w < ON_EPSILON)
		return false;
	}
	return std::fabs(height.Length()) > roundoff;
    }

    ON_3dPoint point(int i, double h) const
    {
	const double t = std::max(0.0, std::min(1.0, height.NormalizedParameterAt(h)));
	return cv[0][i] + t * (cv[1][i] - cv[0][i]);
    }
};


// On a conic strip with parallel rail planes the height fixes the
// ruling parameter. Bound the remaining parameter for every crossing,
// then enclose the directions of all secants between possible roots.
struct ConicSectionBounds {
    ON_Interval parameter;
    ON_3dVector directions[2][3];

    bool bracket(const ConicStrip &strip, const ConicStrip &peer,
	const ON_Interval &span, const ON_3dVector &normal, double diameter, double roundoff)
    {
	// Both end controls must strictly bracket the other control
	// hull in this projection. Heights between the limits inherit
	// the inequalities by linear interpolation.
	double margin = DBL_MAX;
	for (int end : {0, 1}) {
	    const auto start = strip.point(0, span[end]);
	    const auto finish = strip.point(2, span[end]);
	    for (int i = 0; i < 3; ++i) {
		const auto q = peer.point(i, span[end]);
		margin = std::min({margin, (q - start) * normal, (finish - q) * normal});
	    }
	}
	if (!(margin > roundoff))
	    return false;

	// With weights scaled to at most one the displacement from
	// the first control is at most 2*t*diameter/min_weight. Apply
	// the same bound at the far end. This excludes parallel end
	// tangents that cannot participate in a crossing.
	const auto &w = strip.weight;
	const double pad = margin * std::min({w[0], w[1], w[2]}) / (2.0 * diameter);
	parameter.Set(pad, 1.0 - pad);
	if (!parameter.IsIncreasing())
	    return false;

	for (int end : {0, 1}) {
	    const auto &p = strip.cv[end];
	    // After division by the parameter difference the rational
	    // secant numerator is bilinear in s and t. Its diagonal
	    // gives the tangent. The two off-diagonal corners agree.
	    int n = 0;
	    for (int i : {0, 1}) {
		for (int j = i; j < 2; ++j) {
		    const double s = parameter[i], t = parameter[j];
		    auto &direction = directions[end][n++];
		    direction =
			(2.0*w[0]*w[1]*(1.0-s)*(1.0-t)) * (p[1] - p[0]) +
			(w[0]*w[2]*(s*(1.0-t) + t*(1.0-s))) * (p[2] - p[0]) +
			(2.0*w[1]*w[2]*s*t) * (p[2] - p[1]);
		    if (!direction.Unitize())
			return false;
		}
	    }
	}
	return true;
    }
};


static bool
conic_section_endpoint(const ON_NurbsSurface *const surfaces[2], const int ruling[2],
    const ON_3dVector &axis, ON_2dPoint uv[2], ON_3dPoint &point, double roundoff)
{
    // Newton only proposes the two endpoints. A failed solve or a
    // curved section goes back to the general intersection routine.
    constexpr int max_iterations = 16;
    for (int n = 0; n < max_iterations; ++n) {
	ON_3dPoint p[2];
	ON_3dVector tangent[2];
	for (int k : {0, 1}) {
	    ON_3dVector du, dv;
	    if (!surfaces[k]->Ev1Der(uv[k].x, uv[k].y, p[k], du, dv))
		return false;
	    tangent[k] = ruling[k] ? du : dv;
	}
	const ON_3dVector d = p[1] - p[0];
	if (d.Length() <= roundoff) {
	    point = 0.5 * (p[0] + p[1]);
	    return true;
	}
	const double det = ON_CrossProduct(tangent[0], tangent[1]) * axis;
	if (!(det > 0.0))
	    return false;
	for (int k : {0, 1}) {
	    const int u = 1 - ruling[k];
	    uv[k][u] += (ON_CrossProduct(d, tangent[1 - k]) * axis) / det;
	    if (!surfaces[k]->Domain(u).Includes(uv[k][u], true))
		return false;
	}
    }
    return false;
}


static bool
crossing_conic_strips(const ON_Surface *first, const ON_Surface *second,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance)
{
    const ON_NurbsSurface *surfaces[] = {ON_NurbsSurface::Cast(first), ON_NurbsSurface::Cast(second)};
    int ruling[2];
    ON_3dVector chord[2];
    ON_3dPoint start[2];
    for (int k : {0, 1}) {
	const auto *s = surfaces[k];
	if (!s)
	    return false;
	const int r = s->Degree(0) == 1 ? 0 : 1;
	ON_3dPoint end;
	if (s->Degree(r) != 1 || s->CVCount(r) != 2 ||
	    s->Degree(1 - r) != 2 || s->CVCount(1 - r) != 3 ||
	    !s->GetCV(0, 0, start[k]) || !s->GetCV(r ? 2 : 0, r ? 0 : 2, end))
	    return false;
	ruling[k] = r;
	chord[k] = end - start[k];
    }
    ON_3dVector axis = ON_CrossProduct(chord[0], chord[1]);
    if (!axis.Unitize())
	return false;
    const ON_Plane plane(start[0], axis);
    const double scale = std::max(ruled_coordinate_scale(*first), ruled_coordinate_scale(*second));
    const double roundoff = ruled_identity_tolerance(scale, tolerance);
    ON_BoundingBox bounds;
    ConicStrip strip[2];
    for (int k : {0, 1})
	if (!strip[k].load(*surfaces[k], ruling[k], plane, roundoff, bounds))
	    return false;
    const ON_Interval span(std::max(strip[0].height.Min(), strip[1].height.Min()),
	std::min(strip[0].height.Max(), strip[1].height.Max()));
    if (!(span.Length() > tolerance))
	return false;

    // The two independent projections bracket a root on opposite
    // sides of the parameter square (Poincare-Miranda).
    ConicSectionBounds region[2];
    for (int k : {0, 1}) {
	ON_3dVector normal = ON_CrossProduct(chord[1 - k], axis);
	if (!normal.Unitize())
	    return false;
	if (normal * chord[k] < 0.0)
	    normal = -normal;
	if (!region[k].bracket(strip[k], strip[1 - k], span, normal,
		bounds.Diagonal().Length(), roundoff))
	    return false;
    }

    // Two distinct crossings would give a common secant. The sign
    // and minimum sine extend to positive combinations of these
    // directions, including interpolation between the rails.
    double sine = 1.0;
    for (const auto &a : region[0].directions)
	for (const auto &b : region[1].directions)
	    for (const auto &u : a)
		for (const auto &v : b)
		    sine = std::min(sine, ON_CrossProduct(u, v) * axis);
    if (!(sine * (tolerance - roundoff) > 2.0 * roundoff))
	return false;

    ON_2dPoint uv[2][2];
    ON_3dPoint ends[2];
    for (int h : {0, 1}) {
	for (int k : {0, 1}) {
	    const int r = ruling[k];
	    const double t = strip[k].height.NormalizedParameterAt(span[h]);
	    uv[h][k][r] = surfaces[k]->Domain(r).ParameterAt(t);
	    uv[h][k][1 - r] = surfaces[k]->Domain(1 - r).Mid();
	}
	if (!conic_section_endpoint(surfaces, ruling, axis, uv[h], ends[h], roundoff))
	    return false;
	for (int k : {0, 1}) {
	    const int u = 1 - ruling[k];
	    if (!region[k].parameter.Includes(surfaces[k]->Domain(u).NormalizedParameterAt(uv[h][k][u])))
		return false;
	}
    }

    // The linear UV traces lift to rational cubics. Bound both
    // against the chord everywhere. Their gap is at most twice
    // roundoff, amplified at the crossing by at most 1/sine.
    ON_LineCurve model(ends[0], ends[1]);
    ON_LineCurve traces[] = {ON_LineCurve(uv[0][0], uv[1][0]), ON_LineCurve(uv[0][1], uv[1][1])};
    ON_NurbsCurve line;
    constexpr int lift_degree = 3;
    if (!model.SetDomain(0.0, 1.0) || model.GetNurbForm(line) != 1 || !line.IncreaseDegree(lift_degree))
	return false;
    for (int k : {0, 1}) {
	if (!traces[k].SetDomain(0.0, 1.0))
	    return false;
	const auto lift = boolean_bezier_lift(*surfaces[k], traces[k]);
	if (!lift || !coincident_nurbs_interval(*lift, line, roundoff))
	    return false;
    }
    ON_ClassArray<ON_SSX_EVENT> pending;
    if (set_ssx_event_from_curves(pending.AppendNew(), model.DuplicateCurve(),
	    traces[0].DuplicateCurve(), traces[1].DuplicateCurve(), first, second, true))
	return false;
    return append_section_events(events, pending);
}


static bool
separated_conic_strips(const ON_NurbsSurface &first, int ra,
    const ON_NurbsSurface &second, int rb, const ON_Plane &plane,
    double roundoff)
{
    ConicStrip a, b;
    ON_BoundingBox bounds;
    if (!a.load(first, ra, plane, roundoff, bounds) ||
	!b.load(second, rb, plane, roundoff, bounds))
	return false;

    // With equal weights along each ruling the axial coordinate is
    // linear to within the maximum rail deviation. Enlarge each slab
    // to include that deviation and coordinate arithmetic.
    const double pad = 2.0 * roundoff;
    const ON_Interval span(std::max(a.height.Min(), b.height.Min()) - pad,
	std::min(a.height.Max(), b.height.Max()) + pad);
    if (!span.IsIncreasing())
	return false;
    ON_3dPoint rim[3];
    for (int i = 0; i < 3; ++i)
	rim[i] = a.point(i, span.Mid());
    const double length = bounds.Diagonal().Length();
    if (!(length > pad))
	return false;
    // Bound every normalized triangle area by one. The common
    // weight scale preserves that bound after the division.
    const double w = std::min({a.weight[0], a.weight[1], a.weight[2]});
    const auto range = [&](const ConicStrip &strip, const ON_Interval &slab) {
	ON_3dVector bary[2][3];
	const double basis[3] = {strip.weight[0], 2.0 * strip.weight[1], strip.weight[2]};
	for (int end : {0, 1}) {
	    for (int i = 0; i < 3; ++i) {
		const ON_3dPoint p = strip.point(i, slab[end] + (end ? pad : -pad));
		for (int j = 0; j < 3; ++j) {
		    const ON_3dVector u = (rim[(j + 1) % 3] - p) / length;
		    const ON_3dVector v = (rim[(j + 2) % 3] - p) / length;
		    bary[end][i][j] = (ON_CrossProduct(u, v) * plane.zaxis) * (w / a.weight[j]);
		}
	    }
	}
	// Products of two quadratic Bernstein bases have degree four.
	// Divide by the corresponding positive denominator coefficient
	// to enclose the rational form, including the mixed station term.
	ON_Interval result;
	for (int s : {0, 1}) {
	    for (int t = s; t <= 1; ++t) {
		double num[5] = {}, den[5] = {};
		for (int i = 0; i < 3; ++i) {
		    for (int j = 0; j < 3; ++j) {
			const auto &p = bary[s][i], &q = bary[t][j];
			const double factor = basis[i] * basis[j];
			num[i + j] += factor * conic_form(p, q);
			den[i + j] += factor;
		    }
		}
		for (int i = 0; i < 5; ++i)
		    if (!result.Union(num[i] / den[i]))
			return ON_Interval::EmptyInterval;
	    }
	}
	return result;
    };

    const double margin = roundoff / length;
    return ruled_spans_separated(span, [&](const ON_Interval &slab) {
	const ON_Interval x = range(a, slab), y = range(b, slab);
	return x.IsValid() && y.IsValid() &&
	    (x.Min() > y.Max() + margin || y.Min() > x.Max() + margin);
    });
}


static bool
separated_ruled_faces(const ON_BrepFace &a, const ON_BrepFace &b, double tolerance)
{
    const ON_NurbsSurface *first = ON_NurbsSurface::Cast(a.SurfaceOf());
    const ON_NurbsSurface *second = ON_NurbsSurface::Cast(b.SurfaceOf());
    if (!first || !second)
	return false;
    const int ra = first->Degree(0) == 1 ? 0 : 1;
    const int rb = second->Degree(0) == 1 ? 0 : 1;
    if (first->CVCount(ra) != 2 || second->CVCount(rb) != 2 ||
	first->Degree(1 - ra) < 2 || second->Degree(1 - rb) < 2)
	return false;
    const double scale = std::max(ruled_coordinate_scale(*first), ruled_coordinate_scale(*second));
    const double roundoff = ruled_identity_tolerance(scale, tolerance);
    // A trimmed rail can clear a neighboring wall by less than the
    // section tolerance. Use the normals only to propose directions.
    // Both complete positive-weight hulls must prove the separation.
    if (!brep_surface_control_hulls_may_intersect(first, second, roundoff))
	return true;
    // Fitting a plane to a short arc can tilt it enough to put a
    // distant control point on the wrong side. Let either rail propose
    // the plane, still requiring a bound on both faces.
    const auto separated = [&](const ON_NurbsSurface &strip, int ruling,
	const ON_NurbsSurface &peer, int other) {
	const std::unique_ptr<ON_Curve> rail(strip.IsoCurve(1 - ruling, strip.Domain(ruling).Min()));
	ON_Plane plane;
	ON_Interval x, y;
	return rail && rail->IsPlanar(&plane, roundoff) &&
	    ruled_face_range(a, *first, ra, plane, roundoff, x) &&
	    ruled_face_range(b, *second, rb, plane, roundoff, y) &&
	    (x.Max() <= y.Min() + roundoff || y.Max() <= x.Min() + roundoff ||
		separated_conic_strips(strip, ruling, peer, other, plane, roundoff));
    };
    if (separated(*first, ra, *second, rb) || separated(*second, rb, *first, ra))
	return true;
    return ruled_profile_separated(*first, ra, *second, 1 - rb, roundoff) ||
	ruled_profile_separated(*second, rb, *first, 1 - ra, roundoff) ||
	separated_at_rim(*first, ra, *second, rb, roundoff) ||
	separated_at_rim(*second, rb, *first, ra, roundoff);
}


// At a fixed profile parameter the occupied part of a ruling ends
// on the outer loop. Every such endpoint over a profile interval is
// in a trim box meeting that interval. Include the gaps between
// adjacent trims and ignore holes, enlarging the enclosure.
static bool
trimmed_ruled_patch(ON_NurbsSurface &surface, int profile,
    const ON_Interval &interval, const ON_BrepLoop &loop, double &width)
{
    const int height = 1 - profile;
    ON_Interval range;
    const int count = loop.TrimCount();
    const auto *previous = count ? loop.Trim(count - 1) : nullptr;
    for (int i = 0; i < count; ++i) {
	const auto *trim = loop.Trim(i);
	if (!trim || !previous)
	    return false;
	ON_BoundingBox box = trim->BoundingBox();
	if (!box.IsValid() || !box.Set(previous->PointAtEnd(), true))
	    return false;
	previous = trim;
	if (box.m_min[profile] > interval.Max() || box.m_max[profile] < interval.Min())
	    continue;
	range.Union(box.m_min[height]);
	range.Union(box.m_max[height]);
    }
    if (!range.Intersection(surface.Domain(height)) || !range.IsIncreasing() ||
	!surface.Trim(profile, interval) || !surface.Trim(height, range))
	return false;

    // The chord only chooses which profile to subdivide next.
    ON_3dPoint start, end;
    const int last = surface.CVCount(profile) - 1;
    if (!surface.GetCV(0, 0, start) || !surface.GetCV(profile ? 0 : last, profile ? last : 0, end))
	return false;
    width = start.DistanceTo(end);
    return std::isfinite(width);
}


// A shared ruling on two supporting surfaces can fall outside the
// trims even when both faces span its full height elsewhere. Split
// only the profiles and bound the active heights independently in
// each pair of intervals. A single unresolved pair requires SSI.
static bool
trimmed_ruled_faces_separated(const ON_BrepFace &a, const ON_BrepFace &b, double tolerance)
{
    const auto *first = ON_NurbsSurface::Cast(a.SurfaceOf());
    const auto *second = ON_NurbsSurface::Cast(b.SurfaceOf());
    if (!first || !second)
	return false;
    const int u = first->Degree(0) > 1 ? 0 : 1;
    const int v = second->Degree(0) > 1 ? 0 : 1;
    if (first->Degree(u) < 2 || second->Degree(v) < 2 ||
	first->CVCount(1 - u) != 2 || second->CVCount(1 - v) != 2 ||
	!a.Brep() || !b.Brep() ||
	(a.Brep()->FaceIsSurface(a.m_face_index) && b.Brep()->FaceIsSurface(b.m_face_index)))
	return false;
    const auto *left = a.OuterLoop();
    const auto *right = b.OuterLoop();
    if (!left || !right)
	return false;

    // Both the box test and the projected hull test require positive
    // rational weights. Check the originals before taking subpatches.
    for (const auto *surface : {first, second}) {
	if (!surface->IsRational())
	    continue;
	for (int i = 0; i < surface->CVCount(0); ++i) {
	    for (int j = 0; j < surface->CVCount(1); ++j) {
		ON_4dPoint cv;
		if (!surface_control_vertex(*surface, i, j, cv))
		    return false;
	    }
	}
    }

    std::vector<std::pair<ON_Interval, ON_Interval>> pending{{first->Domain(u), second->Domain(v)}};
    int splits_left = RULED_PROFILE_SPLITS;
    while (!pending.empty()) {
	auto pair = pending.back();
	pending.pop_back();
	ON_NurbsSurface x(*first), y(*second);
	double width_x, width_y;
	if (!trimmed_ruled_patch(x, u, pair.first, *left, width_x) ||
	    !trimmed_ruled_patch(y, v, pair.second, *right, width_y))
	    return false;

	const auto box_x = x.BoundingBox(), box_y = y.BoundingBox();
	if (!box_x.IsValid() || !box_y.IsValid())
	    return false;
	if (box_x.MinimumDistanceTo(box_y) > tolerance ||
	    !brep_surface_control_hulls_may_intersect(&x, &y, tolerance))
	    continue;

	const bool split_x = width_x > width_y;
	ON_Interval &span = split_x ? pair.first : pair.second;
	const double mid = span.Mid();
	if (!splits_left || !span.Includes(mid, true))
	    return false;
	--splits_left;
	pending.push_back(pair);
	(split_x ? pending.back().first : pending.back().second)[1] = mid;
	span[0] = mid;
	pending.push_back(pair);
    }
    return true;
}


// A cylinder cut parallel to its axis has two generators. Tilting the
// plane can turn them into two arcs running between the end circles.
// Solve on the rational rails, then recover the original longitude on
// the revolution surface. Its NURBS form has a different angular speed.
static bool
cylinder_plane_sections(const ON_Surface *first, const ON_Surface *second,
    ON_ClassArray<ON_SSX_EVENT> &events, double tolerance, PlaneExtent extent)
{
    const bool plane_first = ON_RevSurface::Cast(second) != nullptr;
    const ON_Surface *flat = plane_first ? first : second;
    const ON_RevSurface *rev = ON_RevSurface::Cast(plane_first ? second : first);
    if (!rev || !ON_LineCurve::Cast(rev->m_curve) ||
	flat->Degree(0) != 1 || flat->Degree(1) != 1)
	return false;

    ON_Plane plane;
    RevolutionFrame frame;
    if (!flat->IsPlanar(&plane) ||
	!complete_revolution_frame(rev, tolerance, ON_ZERO_TOLERANCE,
	    nullptr, nullptr, frame))
	return false;
    const ON_3dPoint start = frame.profile->PointAtStart(), end = frame.profile->PointAtEnd();
    const ON_3dVector side = end - start;
    if (ON_CrossProduct(side, frame.axis_direction).Length() > frame.identity_tolerance)
	return false;

    // A strict crossing of each end circle gives two distinct roots
    // on every intermediate circle. Exclude tangent and closed sections.
    const double projection = ON_CrossProduct(plane.Normal(), frame.axis_direction).Length();
    for (const ON_3dPoint &p : {start, end}) {
	const ON_3dPoint center = rev->m_axis.ClosestPointTo(p);
	const double reach = p.DistanceTo(center) * projection;
	if (!(reach > fabs(plane.DistanceTo(center)) + frame.identity_tolerance))
	    return false;
    }
    ON_NurbsSurface strip;
    if (rev->GetNurbForm(strip) <= 0)
	return false;
    ON_ClassArray<ON_SSX_EVENT> pending;
    if (fabs(side * plane.Normal()) <= frame.identity_tolerance) {
	if (!append_planar_ruled_ssi_event_ordered(flat, &strip, plane_first, pending,
		tolerance, 0.0, nullptr, nullptr, nullptr, nullptr, PlaneExtent::SupportingPlane))
	    return false;
    } else if (!supporting_plane_sections(plane_first ? flat : &strip,
	    plane_first ? &strip : flat, pending, tolerance)) {
	return false;
    }

    // A seam can split a branch into two pieces. Keep the original
    // evaluator in charge if either branch needs more than one chart.
    if (pending.Count() != 2)
	return false;
    for (int i = 0; i < pending.Count(); ++i) {
	ON_SSX_EVENT &event = pending[i];
	const ON_Curve *planar = plane_first ? event.m_curveA : event.m_curveB;
	if (extent == PlaneExtent::Patch &&
	    !parameter_curve_in_patch(*planar, flat->Domain(0), flat->Domain(1)))
	    return false;
	std::unique_ptr<ON_Curve> mapped(meridian_parameter_curve(frame,
		*event.m_curve3d, tolerance));
	if (!mapped || !planar_ruled_event_is_coherent(*event.m_curve3d, *planar,
		*mapped, *flat, *rev, tolerance))
	    return false;
	ON_Curve *&uv = plane_first ? event.m_curveB : event.m_curveA;
	delete uv;
	uv = mapped.release();
	if (set_ssx_event_from_curves(event, event.m_curve3d, event.m_curveA,
		event.m_curveB, first, second, true))
	    return false;
    }
    return append_section_events(events, pending);
}


// The plane must cut every ruling exactly once, on the existing rim.
// Compare the two rational Bezier curves in parameter space. Trimming
// the strip can rescale all weights by a common factor.
static bool
complete_ruled_rim(const ON_NurbsSurface &strip, int ruling,
    const ON_BrepTrim &trim, const ON_BoundingBox &box,
    const ON_Plane &plane, double roundoff)
{
    const int profile = 1 - ruling;
    ON_Interval span(trim.PointAtStart()[profile], trim.PointAtEnd()[profile]);
    const bool reverse = span.IsDecreasing();
    span.MakeIncreasing();
    const double unit_tol = 1024.0 * ON_EPSILON;
    const double slack = unit_tol * strip.Domain(profile).Length();
    if (!span.IsIncreasing() || !strip.Domain(profile).Includes(span) ||
	span.Min() > box.m_min[profile] + slack ||
	span.Max() < box.m_max[profile] - slack)
	return false;

    ON_NurbsSurface band(strip);
    ON_NurbsCurve model, uv, rim;
    if (!band.Trim(profile, span) || band.SpanCount(profile) != 1 ||
	!planar_ruled_section(band, ruling, plane, roundoff, model, uv) ||
	trim.GetNurbForm(rim) != 1 || (reverse && !rim.Reverse()) ||
	rim.Degree() != uv.Degree() || rim.CVCount() != uv.CVCount() ||
	!(rim.Weight(0) > 0.0) || !(uv.Weight(0) > 0.0))
	return false;

    for (int i = 0; i < uv.CVCount(); ++i) {
	ON_3dPoint a, b;
	if (!uv.GetCV(i, a) || !rim.GetCV(i, b) || !a.IsValid() || !b.IsValid() ||
	    !(uv.Weight(i) > 0.0) || !(rim.Weight(i) > 0.0) ||
	    !(std::fabs(uv.Weight(i) / uv.Weight(0) - rim.Weight(i) / rim.Weight(0)) <= unit_tol))
	    return false;
	for (int axis : {0, 1}) {
	    if (std::fabs(a[axis] - b[axis]) > unit_tol * strip.Domain(axis).Length())
		return false;
	}
    }
    return true;
}


// Two curved walls can meet along an oblique cut already supplied by
// a cap. Intersecting the untrimmed surfaces near this contact can
// generate hundreds of spurious short sections. A rim spanning the
// entire profile separates the strip into two connected sides. Only
// omit the wall pair if the peer's active hull is on the other side.
static bool
separated_by_ruled_rim(const ON_BrepFace &face, const ON_BrepFace &other,
    double tolerance)
{
    const auto *strip = ON_NurbsSurface::Cast(face.SurfaceOf());
    const auto *peer = ON_NurbsSurface::Cast(other.SurfaceOf());
    if (!strip || !peer || peer->Degree(0) <= 1 || peer->Degree(1) <= 1)
	return false;
    const int ruling = strip->Degree(0) == 1 ? 0 : 1;
    if (strip->Degree(ruling) != 1 || strip->CVCount(ruling) != 2 ||
	strip->Degree(1 - ruling) != 2)
	return false;
    const ON_BrepLoop *loop = face.OuterLoop();
    const ON_BrepLoop *boundary = other.OuterLoop();
    if (!loop || !boundary || !loop->m_pbox.IsValid() || !boundary->m_pbox.IsValid())
	return false;

    const double roundoff = ruled_identity_tolerance(std::max(
	ruled_coordinate_scale(*strip), ruled_coordinate_scale(*peer)), tolerance);
    for (int i = 0; i < loop->TrimCount(); ++i) {
	const ON_BrepTrim *trim = loop->Trim(i);
	const ON_BrepEdge *edge = trim ? trim->Edge() : nullptr;
	if (!edge || edge->TrimCount() != 2 || trim->SpanCount() != 1 ||
	    trim->Degree() != 2 * strip->Degree(1 - ruling))
	    continue;
	const ON_BrepTrim *mate = edge->Trim(edge->Trim(0) == trim ? 1 : 0);
	const ON_BrepFace *cap = mate ? mate->Face() : nullptr;
	ON_Plane plane;
	if (!cap || cap == &face || !cap->IsPlanar(&plane, roundoff) ||
	    !complete_ruled_rim(*strip, ruling, *trim, loop->m_pbox, plane, roundoff))
	    continue;

	// The rim proves separation. An off-plane vertex identifies
	// which side the trimmed wall occupies.
	double side = 0.0;
	for (int j = 0; j < loop->TrimCount(); ++j) {
	    const ON_BrepTrim *boundary_trim = loop->Trim(j);
	    if (!boundary_trim)
		return false;
	    const ON_3dPoint st = boundary_trim->PointAtStart();
	    const double h = plane.DistanceTo(strip->PointAt(st.x, st.y));
	    if (!std::isfinite(h))
		return false;
	    if (std::fabs(h) <= roundoff)
		continue;
	    if (side * h < 0.0)
		return false;
	    side = h;
	}
	if (std::fabs(side) <= roundoff)
	    continue;
	const ON_3dVector normal = side > 0.0 ? plane.zaxis : -plane.zaxis;
	const ON_BoundingBox &box = boundary->m_pbox;
	ON_NurbsSurface piece(*peer);
	if (piece.Trim(0, ON_Interval(box.m_min.x, box.m_max.x)) &&
	    piece.Trim(1, ON_Interval(box.m_min.y, box.m_max.y)) &&
	    boolean_surface_in_halfspace(&piece, plane.origin, normal, roundoff))
	    return true;
    }
    return false;
}


bool
brep_boolean_supporting_sections(const ON_BrepFace &face_a,
    const ON_BrepFace &face_b, ON_ClassArray<ON_SSX_EVENT> &events,
    double tolerance)
{
    const ON_Surface *first = face_a.SurfaceOf();
    const ON_Surface *second = face_b.SurfaceOf();
    if (disk_inside_cylinder(face_a, second, tolerance) ||
	disk_inside_cylinder(face_b, first, tolerance) ||
	ruled_contact_on_wall_rim(face_a, second, tolerance) ||
	ruled_contact_on_wall_rim(face_b, first, tolerance) ||
	separated_ruled_faces(face_a, face_b, tolerance) ||
	parallel_extrusion_sections(first, second, events, tolerance, ExtrusionQuery::NativeProfiles) ||
	separated_by_ruled_rim(face_a, face_b, tolerance) ||
	separated_by_ruled_rim(face_b, face_a, tolerance) ||
	elliptical_sections::crossed_extrusions(first, second, events, tolerance) ||
	elliptical_sections::crossed_tapers(first, second, events, tolerance) ||
	trimmed_ruled_faces_separated(face_a, face_b, tolerance))
	return true;
    const bool rev_second = ON_RevSurface::Cast(second) != nullptr;
    const ON_RevSurface *rev = ON_RevSurface::Cast(rev_second ? second : first);
    elliptical_sections::SphereSection section;
    if (!rev) {
	const bool wall_first = first->Degree(1) == 1;
	if (section.outside_ellipsoid(wall_first ? first : second,
		wall_first ? second : first, tolerance))
	    return true;
	return supporting_plane_sections(first, second, events, tolerance, &face_a, &face_b) ||
	    bicubic_plane_sections(first, second, events, tolerance) ||
	    elliptical_sections::plane_ellipsoid(first, second, events, tolerance);
    }

    const ON_BrepFace &peer = rev_second ? face_a : face_b;
    const ON_Surface *surface = peer.SurfaceOf();
    // Isolated contacts supply no trimming curves. Keep this check
    // local to Boolean evaluation so direct SSI can report points.
    if (section.load(surface, rev, tolerance) && section.spherical() &&
	extrusion_encloses_sphere(section.strip.a, section.strip.b, section.strip.ruling,
	    section.strip.center - section.sphere.center, section.sphere.radial_radius, section.roundoff))
	return true;

    if (cylinder_plane_sections(first, second, events, tolerance, PlaneExtent::SupportingPlane) ||
	elliptical_sections::aligned_spheroid_sections(surface, rev, rev_second, events, tolerance) ||
	elliptical_sections::meridian_cap_sections(peer, rev, rev_second, events, tolerance))
	return true;
    if (elliptical_sections::torus_latitudes(first, second,
	    rev_second ? face_b : face_a, events, tolerance))
	return true;
    if (append_planar_spheroid_ssi_events_ordered(surface, rev, rev_second,
	    events, tolerance, ON_ZERO_TOLERANCE, nullptr, nullptr, nullptr, nullptr,
	    PlaneExtent::SupportingPlane))
	return true;
    return append_planar_torus_ssi_events_ordered(surface, rev, rev_second,
	events, tolerance, 0.0, NULL, NULL, NULL, NULL, PlaneExtent::SupportingPlane);
}


/* Parallel offset surfaces of revolution reduce at each axial coordinate to
 * two circles.  Generic two-dimensional SSI refinement obscures that simple
 * structure near a circle tangency and can leave disconnected curve
 * fragments.  When one operand is a certified spheroid and the other has a
 * one-sided monotone meridian, construct the two circle-intersection branches
 * as one synchronized curve.  The squared profile parameterization makes the
 * joined curve regular at its tangent point. */
static bool
append_parallel_spheroid_revolution_ssi_events_ordered(
	const ON_Surface *spheroid_surface,
	const ON_Surface *profile_surface, bool spheroid_is_surfaceA,
	ON_ClassArray<ON_SSX_EVENT> &events, double isect_tol,
	double spheroid_parameter_tolerance,
	double profile_parameter_tolerance,
	const ON_Interval *spheroid_udomain,
	const ON_Interval *spheroid_vdomain,
	const ON_Interval *profile_udomain,
	const ON_Interval *profile_vdomain)
{
    SpheroidRevolutionGeometry spheroid;
    ParallelRevolutionGeometry profile_geometry;
    const bool have_spheroid = spheroid_revolution_geometry(
	spheroid_surface, isect_tol, spheroid_parameter_tolerance,
	spheroid_udomain, spheroid_vdomain, spheroid);
    const bool have_profile = parallel_revolution_geometry(profile_surface,
	isect_tol, profile_parameter_tolerance, profile_udomain,
	profile_vdomain, profile_geometry);
    if (DEBUG_BREP_INTERSECT)
	bu_log("parallel spheroid/revolution SSI recognition %d %d\n",
	    have_spheroid, have_profile);
    if (!have_spheroid || !have_profile)
    {
	return false;
    }

    ON_3dVector spheroid_axis = spheroid.axis_direction;
    ON_3dVector profile_axis = profile_geometry.axis_direction;
    if (!spheroid_axis.Unitize() || !profile_axis.Unitize() ||
	ON_CrossProduct(spheroid_axis, profile_axis).Length() >
	    std::max(1024.0 * ON_EPSILON,
		isect_tol / std::max(1.0,
		    spheroid_surface->BoundingBox().Diagonal().Length())))
    {
	return false;
    }

    const ON_3dVector axis_offset =
	profile_geometry.revolution->m_axis.from -
	spheroid.revolution->m_axis.from;
    const ON_3dVector transverse_offset = axis_offset - spheroid_axis *
	ON_DotProduct(axis_offset, spheroid_axis);
    const double axis_separation = transverse_offset.Length();
    if (!(axis_separation > isect_tol) || !std::isfinite(axis_separation))
	return false;
    ON_3dVector line_direction = transverse_offset;
    if (!line_direction.Unitize())
	return false;
    ON_3dVector transverse_direction = ON_CrossProduct(spheroid_axis,
	line_direction);
    if (!transverse_direction.Unitize())
	return false;

    ON_Interval profile_domain = profile_geometry.profile->Domain();
    profile_domain.MakeIncreasing();
    if (!profile_domain.IsIncreasing())
	return false;

    static const int root_scan_count = 256;
    bool previous_inside = false;
    bool have_previous = false;
    int transition_count = 0;
    double transition_first = 0.0;
    double transition_second = 0.0;
    ParallelRevolutionCircle first_circle;
    ParallelRevolutionCircle last_circle;
    for (int sample_index = 0; sample_index <= root_scan_count;
	 ++sample_index)
    {
	const double parameter = profile_domain.ParameterAt(
	    (double)sample_index / root_scan_count);
	ParallelRevolutionCircle circle;
	if (!parallel_revolution_circle(spheroid, profile_geometry,
		axis_separation, parameter, circle))
	{
	    return false;
	}
	if (sample_index == 0)
	    first_circle = circle;
	if (sample_index == root_scan_count)
	    last_circle = circle;
	const bool inside = circle.height_squared >= 0.0;
	if (have_previous && inside != previous_inside) {
	    ++transition_count;
	    transition_first = profile_domain.ParameterAt(
		(double)(sample_index - 1) / root_scan_count);
	    transition_second = parameter;
	}
	previous_inside = inside;
	have_previous = true;
    }
    const bool first_inside = first_circle.height_squared >
	isect_tol * isect_tol;
    const bool last_inside = last_circle.height_squared >
	isect_tol * isect_tol;
    if (DEBUG_BREP_INTERSECT)
	bu_log("parallel spheroid/revolution SSI roots transitions %d endpoints %d %d h2 %.17g %.17g\n",
	    transition_count, first_inside, last_inside,
	    first_circle.height_squared, last_circle.height_squared);
    if (transition_count != 1 || first_inside == last_inside)
	return false;

    double inside_parameter = first_inside ? transition_first :
	transition_second;
    double outside_parameter = first_inside ? transition_second :
	transition_first;
    for (int iteration = 0; iteration < 96; ++iteration) {
	const double middle = 0.5 * (inside_parameter + outside_parameter);
	ParallelRevolutionCircle circle;
	if (!parallel_revolution_circle(spheroid, profile_geometry,
		axis_separation, middle, circle))
	{
	    return false;
	}
	if (circle.height_squared >= 0.0)
	    inside_parameter = middle;
	else
	    outside_parameter = middle;
    }
    const double tangent_parameter = 0.5 *
	(inside_parameter + outside_parameter);
    const double boundary_parameter = first_inside ? profile_domain.Min() :
	profile_domain.Max();
    if (std::fabs(tangent_parameter - boundary_parameter) <=
	    128.0 * ON_EPSILON * std::max(1.0, profile_domain.Length()))
    {
	return false;
    }
    if (DEBUG_BREP_INTERSECT)
	bu_log("parallel spheroid/revolution SSI tangent %.17g boundary %.17g\n",
	    tangent_parameter, boundary_parameter);

    static const int initial_half_segment_count = 32;
    std::vector<ParallelRevolutionSample> initial_samples;
    initial_samples.resize(2 * initial_half_segment_count + 1);
    const double spheroid_seed =
	spheroid.full_domains[spheroid.rotation_direction].Mid();
    const double profile_seed = profile_geometry.full_domains[
	profile_geometry.rotation_direction].Mid();
    ParallelRevolutionSample center;
    if (!parallel_revolution_sample(spheroid, profile_geometry,
	    axis_separation, line_direction, transverse_direction,
	    tangent_parameter, boundary_parameter, 0.0, spheroid_seed,
	    profile_seed, isect_tol, center))
    {
	if (DEBUG_BREP_INTERSECT)
	    bu_log("parallel spheroid/revolution SSI rejected center sample\n");
	return false;
    }
    initial_samples[initial_half_segment_count] = center;

    ParallelRevolutionSample previous = center;
    for (int sample_index = 1; sample_index <= initial_half_segment_count;
	 ++sample_index)
    {
	const double parameter = -(double)sample_index /
	    initial_half_segment_count;
	ParallelRevolutionSample sample;
	if (!parallel_revolution_sample(spheroid, profile_geometry,
		axis_separation, line_direction, transverse_direction,
		tangent_parameter, boundary_parameter, parameter,
		previous.spheroid_parameter[spheroid.rotation_direction],
		previous.profile_parameter[
		    profile_geometry.rotation_direction],
		isect_tol, sample))
	{
	    if (DEBUG_BREP_INTERSECT)
		bu_log("parallel spheroid/revolution SSI rejected left sample %d\n",
		    sample_index);
	    return false;
	}
	initial_samples[initial_half_segment_count - sample_index] = sample;
	previous = sample;
    }
    previous = center;
    for (int sample_index = 1; sample_index <= initial_half_segment_count;
	 ++sample_index)
    {
	const double parameter = (double)sample_index /
	    initial_half_segment_count;
	ParallelRevolutionSample sample;
	if (!parallel_revolution_sample(spheroid, profile_geometry,
		axis_separation, line_direction, transverse_direction,
		tangent_parameter, boundary_parameter, parameter,
		previous.spheroid_parameter[spheroid.rotation_direction],
		previous.profile_parameter[
		    profile_geometry.rotation_direction],
		isect_tol, sample))
	{
	    if (DEBUG_BREP_INTERSECT)
		bu_log("parallel spheroid/revolution SSI rejected right sample %d\n",
		    sample_index);
	    return false;
	}
	initial_samples[initial_half_segment_count + sample_index] = sample;
	previous = sample;
    }

    /* These samples locate periodic seam crossings.  Final curves are fitted
     * independently below with synchronized adaptive cubics, so the SSI does
     * not expose tens of thousands of linear spans to loop arrangement. */
    std::vector<ParallelRevolutionSample> samples(initial_samples);

    std::vector<ParallelRevolutionSample> seam_samples;
    std::vector<double> split_parameters;
    split_parameters.push_back(-1.0);
    split_parameters.push_back(1.0);
    const auto find_seams = [&](bool spheroid_seams,
	const ON_Interval &rotation_domain, int rotation_direction,
	double parameter_tolerance) -> bool {
	const double period = rotation_domain.Length();
	if (!(period > ON_ZERO_TOLERANCE))
	    return false;
	for (size_t sample_index = 1; sample_index + 1 < samples.size();
	     ++sample_index)
	{
	    const ParallelRevolutionSample &sample = samples[sample_index];
	    const double value = spheroid_seams ?
		sample.spheroid_parameter[rotation_direction] :
		sample.profile_parameter[rotation_direction];
	    const double seam = rotation_domain.Min() + std::round(
		(value - rotation_domain.Min()) / period) * period;
	    if (std::fabs(value - seam) <= parameter_tolerance)
		split_parameters.push_back(sample.parameter);
	}
	for (size_t sample_index = 1; sample_index < samples.size();
	     ++sample_index)
	{
	    const ParallelRevolutionSample &first = samples[sample_index - 1];
	    const ParallelRevolutionSample &second = samples[sample_index];
	    const double first_value = spheroid_seams ?
		first.spheroid_parameter[rotation_direction] :
		first.profile_parameter[rotation_direction];
	    const double second_value = spheroid_seams ?
		second.spheroid_parameter[rotation_direction] :
		second.profile_parameter[rotation_direction];
	    const double minimum_value = std::min(first_value, second_value);
	    const double maximum_value = std::max(first_value, second_value);
	    const long long first_boundary = static_cast<long long>(std::ceil(
		(minimum_value - rotation_domain.Min()) / period));
	    const long long last_boundary = static_cast<long long>(std::floor(
		(maximum_value - rotation_domain.Min()) / period));
	    for (long long boundary_index = first_boundary;
		 boundary_index <= last_boundary; ++boundary_index)
	    {
		const double seam = rotation_domain.Min() +
		    boundary_index * period;
		if (seam <= minimum_value + parameter_tolerance ||
		    seam >= maximum_value - parameter_tolerance)
		{
		    continue;
		}
		ParallelRevolutionSample root;
		if (!parallel_revolution_seam_sample(spheroid,
			profile_geometry, axis_separation, line_direction,
			transverse_direction, tangent_parameter,
			boundary_parameter, first, second, spheroid_seams,
			seam, parameter_tolerance, isect_tol, root))
		{
		    return false;
		}
		seam_samples.push_back(root);
		split_parameters.push_back(root.parameter);
	    }
	}
	return true;
    };
    if (!find_seams(true,
	    spheroid.full_domains[spheroid.rotation_direction],
	    spheroid.rotation_direction, spheroid_parameter_tolerance) ||
	!find_seams(false, profile_geometry.full_domains[
		profile_geometry.rotation_direction],
	    profile_geometry.rotation_direction,
	    profile_parameter_tolerance))
    {
	if (DEBUG_BREP_INTERSECT)
	    bu_log("parallel spheroid/revolution SSI rejected seam construction\n");
	return false;
    }

    samples.insert(samples.end(), seam_samples.begin(), seam_samples.end());
    std::sort(samples.begin(), samples.end(),
	[](const ParallelRevolutionSample &first,
	    const ParallelRevolutionSample &second) {
	    return first.parameter < second.parameter;
	});
    std::vector<ParallelRevolutionSample> unique_samples;
    unique_samples.reserve(samples.size());
    for (const ParallelRevolutionSample &sample : samples) {
	if (!unique_samples.empty() &&
	    std::fabs(sample.parameter - unique_samples.back().parameter) <=
		128.0 * ON_EPSILON)
	{
	    unique_samples.back() = sample;
	} else {
	    unique_samples.push_back(sample);
	}
    }
    samples.swap(unique_samples);

    std::sort(split_parameters.begin(), split_parameters.end());
    split_parameters.erase(std::unique(split_parameters.begin(),
	split_parameters.end(), [](double first, double second) {
	    return std::fabs(first - second) <= 128.0 * ON_EPSILON;
	}), split_parameters.end());
    if (split_parameters.size() < 2)
	return false;
    if (DEBUG_BREP_INTERSECT) {
	bu_log("parallel spheroid/revolution SSI split parameters:");
	for (double parameter : split_parameters)
	    bu_log(" %.17g", parameter);
	bu_log("\n");
    }

    ON_ClassArray<ON_SSX_EVENT> generated_events;
    for (size_t split_index = 1; split_index < split_parameters.size();
	 ++split_index)
    {
	const double first_parameter = split_parameters[split_index - 1];
	const double second_parameter = split_parameters[split_index];
	std::vector<ParallelRevolutionSample> segment_samples;
	for (const ParallelRevolutionSample &sample : samples) {
	    if (std::fabs(sample.parameter - first_parameter) <=
		    128.0 * ON_EPSILON ||
		std::fabs(sample.parameter - second_parameter) <=
		    128.0 * ON_EPSILON)
	    {
		segment_samples.push_back(sample);
	    }
	}
	std::sort(segment_samples.begin(), segment_samples.end(),
	    [](const ParallelRevolutionSample &first,
		const ParallelRevolutionSample &second) {
		return first.parameter < second.parameter;
	    });
	if (segment_samples.size() != 2 ||
	    std::fabs(segment_samples.front().parameter - first_parameter) >
		128.0 * ON_EPSILON ||
	    std::fabs(segment_samples.back().parameter - second_parameter) >
		128.0 * ON_EPSILON ||
	    !normalize_parallel_revolution_parameters(segment_samples, true,
		spheroid.rotation_direction,
		spheroid.full_domains[spheroid.rotation_direction],
		spheroid_parameter_tolerance) ||
	    !normalize_parallel_revolution_parameters(segment_samples, false,
		profile_geometry.rotation_direction,
		profile_geometry.full_domains[
		    profile_geometry.rotation_direction],
		profile_parameter_tolerance))
	{
	    if (DEBUG_BREP_INTERSECT)
		bu_log("parallel spheroid/revolution SSI rejected segment %zu normalization\n",
		    split_index);
	    return false;
	}

	std::vector<SectionCurveSegment> cubic_segments;
	size_t cubic_segment_count = 0;
	if (!append_parallel_revolution_cubic_segments(spheroid,
		profile_geometry, axis_separation, line_direction,
		transverse_direction, tangent_parameter, boundary_parameter,
		segment_samples.front(), segment_samples.back(), isect_tol, 0,
		cubic_segment_count, cubic_segments))
	{
	    if (DEBUG_BREP_INTERSECT)
		bu_log("parallel spheroid/revolution SSI rejected segment %zu cubic fit\n",
		    split_index);
	    return false;
	}
	std::unique_ptr<ON_Curve> model_curve;
	std::unique_ptr<ON_Curve> spheroid_curve;
	std::unique_ptr<ON_Curve> profile_curve;
	if (!join_section_segments(cubic_segments,
		model_curve, spheroid_curve, profile_curve) ||
	    !planar_ruled_event_is_coherent(*model_curve, *spheroid_curve,
		*profile_curve, *spheroid_surface, *profile_surface,
		isect_tol))
	{
	    if (DEBUG_BREP_INTERSECT)
		bu_log("parallel spheroid/revolution SSI rejected segment %zu coherence\n",
		    split_index);
	    return false;
	}

	ON_SSX_EVENT event;
	ON_Curve *curveA = spheroid_is_surfaceA ?
	    static_cast<ON_Curve *>(spheroid_curve.release()) :
	    static_cast<ON_Curve *>(profile_curve.release());
	ON_Curve *curveB = spheroid_is_surfaceA ?
	    static_cast<ON_Curve *>(profile_curve.release()) :
	    static_cast<ON_Curve *>(spheroid_curve.release());
	set_ssx_event_from_curves(event, model_curve.release(), curveA, curveB,
	    spheroid_is_surfaceA ? spheroid_surface : profile_surface,
	    spheroid_is_surfaceA ? profile_surface : spheroid_surface);
	generated_events.Append(event);
	event.m_curve3d = NULL;
	event.m_curveA = NULL;
	event.m_curveB = NULL;
    }

    if (generated_events.Count() == 0)
	return false;
    if (DEBUG_BREP_INTERSECT)
	bu_log("parallel spheroid/revolution SSI generated %d events from %zu samples\n",
	    generated_events.Count(), samples.size());
    for (int event_index = 0; event_index < generated_events.Count();
	 ++event_index)
    {
	events.Append(generated_events[event_index]);
	generated_events[event_index].m_curve3d = NULL;
	generated_events[event_index].m_curveA = NULL;
	generated_events[event_index].m_curveB = NULL;
    }
    return true;
}


static bool
append_parallel_spheroid_revolution_ssi_events(
	const ON_Surface *surfA, const ON_Surface *surfB,
	ON_ClassArray<ON_SSX_EVENT> &events, double isect_tol,
	double isect_tolA, double isect_tolB,
	const ON_Interval *surfaceA_udomain,
	const ON_Interval *surfaceA_vdomain,
	const ON_Interval *surfaceB_udomain,
	const ON_Interval *surfaceB_vdomain)
{
    return append_parallel_spheroid_revolution_ssi_events_ordered(
	surfA, surfB, true, events, isect_tol, isect_tolA, isect_tolB,
	surfaceA_udomain, surfaceA_vdomain, surfaceB_udomain,
	surfaceB_vdomain) ||
	append_parallel_spheroid_revolution_ssi_events_ordered(
	    surfB, surfA, false, events, isect_tol, isect_tolB, isect_tolA,
	    surfaceB_udomain, surfaceB_vdomain, surfaceA_udomain,
	    surfaceA_vdomain);
}


// The plane meets the rotation seam at most once on a half spheroid.
// Split there so each trim stays in one UV chart. The equator and
// the axial extremum are already knots of the section ellipse.
static bool
split_spheroid_section_at_seam(const SpheroidRevolutionGeometry &geometry,
    const ON_Ellipse &section, const ON_3dVector &normal, double center_distance,
    const ON_Interval &domain, std::vector<double> &parameters)
{
    const double start = geometry.angle_domain.Min();
    const ON_3dVector seam = std::cos(start) * geometry.radial_direction +
	std::sin(start) * geometry.azimuthal_direction;
    const double projection = seam * normal;
    if (projection * center_distance >= 0.0 ||
	std::fabs(projection) * geometry.radial_radius <=
	    std::fabs(center_distance) + geometry.identity_tolerance)
	return true;

    const double x = -center_distance * (seam * section.plane.xaxis) / projection;
    if (std::fabs(x) <= geometry.identity_tolerance)
	return true;
    if (!(std::fabs(x) < section.radius[0]))
	return false;
    double angle = std::acos(x / section.radius[0]);
    if (geometry.pole_side < 0)
	angle = 2.0 * ON_PI - angle;
    const double t = domain.ParameterAt(elliptical_sections::quadrant_fraction(angle));
    parameters.insert(std::lower_bound(parameters.begin(), parameters.end(), t), t);
    return true;
}


// Each crossing of the positive longitude seam needs its own knot
// so a trim never interpolates across the parameter wrap. Intersect
// the section ellipse with the plane containing the axis and seam,
// then discard roots on the opposite half of that plane.
static bool
split_full_spheroid_section(const SpheroidRevolutionGeometry &geometry,
    const ON_Ellipse &ellipse, const ON_NurbsCurve &curve, std::vector<double> &knots)
{
    const double start = geometry.angle_domain.Min();
    const ON_3dVector seam = std::cos(start) * geometry.radial_direction +
	std::sin(start) * geometry.azimuthal_direction;
    const ON_3dVector transverse = ON_CrossProduct(geometry.axis_direction, seam);
    const double a = (ellipse.plane.xaxis * transverse) * ellipse.radius[0];
    const double b = (ellipse.plane.yaxis * transverse) * ellipse.radius[1];
    const double c = (geometry.center - ellipse.plane.origin) * transverse;
    const double amplitude = std::hypot(a, b);
    const double tol = geometry.identity_tolerance;
    if (std::fabs(c) > amplitude + tol)
	return true;
    if (std::fabs(c) >= amplitude - tol)
	return false;

    const double phase = std::atan2(b, a);
    const double offset = std::acos(c / amplitude);
    for (double angle : {phase - offset, phase + offset}) {
	const double fraction = elliptical_sections::quadrant_fraction(std::cos(angle), std::sin(angle));
	const double t = curve.Domain().ParameterAt(fraction);
	const ON_3dPoint point = curve.PointAt(t);
	const double side = (point - geometry.center) * seam;
	if (std::fabs(side) <= tol)
	    return false;
	if (side < 0.0)
	    continue;
	const auto at_seam = [&](double knot) { return curve.PointAt(knot).DistanceTo(point) <= tol; };
	if (std::none_of(knots.begin(), knots.end(), at_seam))
	    knots.insert(std::lower_bound(knots.begin(), knots.end(), t), t);
    }
    return true;
}


// The section has a horizontal principal axis even for an oblique,
// offset plane. Fit only the revolution parameters. A small error in
// the planar ellipse can cause many false crossings with a nearby rim.
static bool
append_planar_spheroid_ssi_events_ordered(
	const ON_Surface *plane_surface, const ON_Surface *revolution_surface,
	bool plane_is_surfaceA, ON_ClassArray<ON_SSX_EVENT> &events,
	double isect_tol, double revolution_parameter_tolerance,
	const ON_Interval *plane_udomain, const ON_Interval *plane_vdomain,
	const ON_Interval *revolution_udomain,
	const ON_Interval *revolution_vdomain,
	PlaneExtent extent)
{
    ON_Plane plane;
    AffinePlanarSurface plane_mapping;
    double closure;
    SpheroidRevolutionGeometry geometry;
    if (plane_surface == NULL || revolution_surface == NULL ||
	!plane_surface->IsPlanar(&plane) || !plane.IsValid() ||
	!affine_planar_surface_mapping(plane_surface, plane_mapping, isect_tol, &closure))
	return false;

    const bool supporting = extent == PlaneExtent::SupportingPlane;
    if (supporting) {
	if (!spheroid_quadrants(revolution_surface, isect_tol, geometry))
	    return false;
    } else if (!spheroid_revolution_geometry(revolution_surface, isect_tol,
	    revolution_parameter_tolerance, revolution_udomain,
	    revolution_vdomain, geometry)) {
	return false;
    }

    ON_3dVector normal = plane.Normal();
    if (!normal.Unitize())
	return false;
    const double radius_scale = std::max(geometry.radial_radius, geometry.axial_radius);
    const double tol = geometry.identity_tolerance;
    const double angular_tolerance = std::max(1024.0 * ON_EPSILON, tol / std::max(1.0, radius_scale));
    const double axis_dot = normal * geometry.axis_direction;
    const double center_distance = plane.DistanceTo(geometry.center);
    const bool central = std::fabs(center_distance) <= tol;
    const bool tilted = std::fabs(axis_dot) > angular_tolerance;
    if (central) {
	// A meridian through the poles has its own construction.
	if (geometry.pole_side || !tilted)
	    return false;
    } else if (tilted && (!supporting || geometry.pole_side)) {
	return false;
    }

    ON_3dVector horizontal = ON_CrossProduct(geometry.axis_direction, normal);
    const double sine = horizontal.Length();
    if (sine <= angular_tolerance || !horizontal.Unitize())
	return false;
    if (tilted && !central) {
	// A section missing the axis stays within half a revolution.
	// A ring around a pole crosses the longitude seam once. Only
	// handle it within one hemisphere, away from the equator
	// and the singularity at the pole.
	const double distance = std::fabs(center_distance);
	const double pole_gap = distance - std::fabs(axis_dot) * geometry.axial_radius;
	if (std::fabs(pole_gap) <= tol ||
	    (pole_gap < 0.0 && distance <= sine * geometry.radial_radius + tol))
	    return false;
    }
    const ON_3dVector vertical = ON_CrossProduct(normal, horizontal);
    const double radial = geometry.radial_radius;
    const double axial = geometry.axial_radius;
    const double offset = central ? 0.0 : center_distance;

    // Scaling the unit sphere by D maps the plane normal to D*n.
    // Project the origin onto that plane and scale back. The center
    // shift is along D^2*n, generally oblique to the original normal.
    const double support = tilted ? std::hypot(radial * sine, axial * axis_dot) : radial;
    if (std::fabs(offset) >= support - tol)
	return false;
    const double fraction = offset / support;
    const double scale = std::sqrt((1.0 - fraction) * (1.0 + fraction));
    // An almost central section turns sharply in longitude near
    // each pole. If the axial extrema cannot be distinguished from
    // the pole heights, leave both ends to the general solver.
    if (supporting && !tilted && !geometry.pole_side &&
	axial * fraction * fraction / (1.0 + scale) <= isect_tol)
	return false;
    const ON_3dVector shift = tilted ?
	(radial / support) * (radial * normal) +
	((axial - radial) / support) * ((axial + radial) * axis_dot) * geometry.axis_direction :
	radial * normal;
    const ON_Plane section_plane(geometry.center - fraction * shift, horizontal, vertical);
    const double horizontal_radius = radial * scale;
    const double axial_radius = tilted ? (radial / support) * axial * scale : axial * scale;
    const ON_Ellipse section_ellipse(section_plane, horizontal_radius,
	axial_radius);
    ON_NurbsCurve complete_model_curve;
    if (!section_plane.IsValid() || !section_ellipse.IsValid() ||
	section_ellipse.GetNurbForm(complete_model_curve) <= 0 ||
	!complete_model_curve.IsValid() ||
	!complete_model_curve.IsClosed())
    {
	return false;
    }

    const int span_count = complete_model_curve.SpanCount();
    if (span_count <= 0)
	return false;
    std::vector<double> span_parameters(span_count + 1, 0.0);
    if (!complete_model_curve.GetSpanVector(span_parameters.data()))
	return false;

    if (geometry.pole_side &&
	!split_spheroid_section_at_seam(geometry, section_ellipse, normal,
	    center_distance, complete_model_curve.Domain(), span_parameters))
	return false;

    // An offset plane parallel to the axis can cross the seam twice
    // just like a tilted one. Keep both crossings on the exact ellipse
    // before clipping the section against the planar face.
    if ((tilted || (supporting && !geometry.pole_side)) &&
	!split_full_spheroid_section(geometry, section_ellipse, complete_model_curve, span_parameters))
	return false;

    ON_ClassArray<ON_SSX_EVENT> generated_events;
    for (size_t span_index = 0; span_index + 1 < span_parameters.size(); ++span_index) {
	const ON_Interval span_domain(span_parameters[span_index],
	    span_parameters[span_index + 1]);
	// Ellipse knots split at the equator and both axial extrema.
	const ON_3dPoint mid = complete_model_curve.PointAt(span_domain.Mid());
	if (geometry.pole_side * ((mid - geometry.center) * geometry.axis_direction) < 0.0)
	    continue;
	std::unique_ptr<ON_Curve> model_curve(
	    complete_model_curve.DuplicateCurve());
	if (!span_domain.IsIncreasing() || !model_curve ||
	    !model_curve->Trim(span_domain) || !model_curve->IsValid() ||
	    model_curve->Dimension() != 3)
	{
	    return false;
	}

	std::unique_ptr<ON_Curve> plane_curve(
	    revolution_plane_trace(*model_curve, plane, plane_mapping, closure,
		geometry.identity_tolerance, isect_tol, false));
	std::unique_ptr<ON_Curve> revolution_curve(
	    meridian_parameter_curve(geometry, *model_curve, isect_tol));
	if (!plane_curve || !revolution_curve ||
	    !planar_ruled_event_is_coherent(*model_curve, *plane_curve,
		*revolution_curve, *plane_surface, *revolution_surface,
		isect_tol))
	{
	    return false;
	}
	if (central && !supporting) {
	    const ON_Interval &u = plane_udomain ? *plane_udomain : plane_mapping.m_u_domain;
	    const ON_Interval &v = plane_vdomain ? *plane_vdomain : plane_mapping.m_v_domain;
	    if (!parameter_curve_in_patch(*plane_curve, u, v))
		return false;
	}
	if (DEBUG_BREP_INTERSECT) {
	    const ON_3dPoint uv_start = revolution_curve->PointAtStart();
	    const ON_3dPoint uv_middle = revolution_curve->PointAt(
		revolution_curve->Domain().Mid());
	    const ON_3dPoint uv_end = revolution_curve->PointAtEnd();
	    bu_log("planar spheroid SSI span %zu UV %.17g %.17g -> "
		"%.17g %.17g -> %.17g %.17g\n", span_index,
		uv_start.x, uv_start.y, uv_middle.x, uv_middle.y,
		uv_end.x, uv_end.y);
	}

	ON_Curve *curveA = plane_is_surfaceA ? plane_curve.release() :
	    revolution_curve.release();
	ON_Curve *curveB = plane_is_surfaceA ? revolution_curve.release() :
	    plane_curve.release();
	if (set_ssx_event_from_curves(generated_events.AppendNew(),
		model_curve.release(), curveA, curveB,
		plane_is_surfaceA ? plane_surface : revolution_surface,
		plane_is_surfaceA ? revolution_surface : plane_surface, central, 0.5))
	    return false;
    }
    return append_section_events(events, generated_events);
}


/* A plane containing the axis of a complete surface of revolution intersects
 * it in two opposite meridians.  Asking general SSI to discover those curves
 * is particularly ill-conditioned when the model coordinates are large: the
 * surface is singular at both shared pole endpoints and the two branches are
 * coincident in parameter space only at those boundaries.  Construct the two
 * exact isocurves and their synchronized parameter curves directly. */
static bool
append_axis_planar_revolution_ssi_events_ordered(
	const ON_Surface *plane_surface, const ON_Surface *revolution_surface,
	bool plane_is_surfaceA, ON_ClassArray<ON_SSX_EVENT> &events,
	double isect_tol, double revolution_parameter_tolerance,
	const ON_Interval *revolution_udomain,
	const ON_Interval *revolution_vdomain)
{
    ON_Plane plane;
    AffinePlanarSurface plane_mapping;
    const ON_RevSurface *revolution =
	ON_RevSurface::Cast(revolution_surface);
    if (revolution == NULL || revolution->m_curve == NULL ||
	!plane_surface->IsPlanar(&plane) ||
	!affine_planar_surface_mapping(plane_surface, plane_mapping))
    {
	return false;
    }

    const int profile_direction = revolution->m_bTransposed ? 0 : 1;
    const int rotation_direction = 1 - profile_direction;
    if (!revolution_surface->IsClosed(rotation_direction)) {
	bu_log("axis-plane SSI rejected nonclosed revolution\n");
	return false;
    }

    ON_Interval domains[2] = {
	revolution_udomain ? *revolution_udomain :
	    revolution_surface->Domain(0),
	revolution_vdomain ? *revolution_vdomain :
	    revolution_surface->Domain(1)
    };
    ON_Interval full_domains[2] = {
	revolution_surface->Domain(0), revolution_surface->Domain(1)
    };
    for (int direction = 0; direction < 2; ++direction) {
	domains[direction].MakeIncreasing();
	full_domains[direction].MakeIncreasing();
	if (!domains[direction].IsIncreasing() ||
	    !full_domains[direction].IsIncreasing() ||
	    std::fabs(domains[direction].Min() -
		full_domains[direction].Min()) >
		revolution_parameter_tolerance ||
	    std::fabs(domains[direction].Max() -
		full_domains[direction].Max()) >
		revolution_parameter_tolerance)
	{
	    bu_log("axis-plane SSI rejected domain %d\n", direction);
	    return false;
	}
    }

    const ON_BoundingBox bounds = revolution_surface->BoundingBox();
    if (!bounds.IsValid()) {
	bu_log("axis-plane SSI rejected bounds\n");
	return false;
    }
    double coordinate_scale = 1.0;
    for (int coordinate = 0; coordinate < 3; ++coordinate) {
	coordinate_scale = std::max(coordinate_scale,
	    std::fabs(bounds.m_min[coordinate]));
	coordinate_scale = std::max(coordinate_scale,
	    std::fabs(bounds.m_max[coordinate]));
    }
    const double profile_scale = revolution->m_curve->BoundingBox().
	Diagonal().Length();
    if (!(profile_scale > ON_ZERO_TOLERANCE) ||
	!std::isfinite(profile_scale))
    {
	bu_log("axis-plane SSI rejected profile scale\n");
	return false;
    }
    const double identity_tolerance = std::min(isect_tol,
	std::max(ON_ZERO_TOLERANCE,
	    1024.0 * ON_EPSILON * coordinate_scale));
    const double angular_tolerance = std::max(1024.0 * ON_EPSILON,
	identity_tolerance / std::max(1.0, profile_scale));

    ON_3dVector axis_direction(0.0, 0.0, 0.0);
    ON_3dVector base_radial(0.0, 0.0, 0.0);
    ON_3dVector plane_normal = plane.Normal();
    if (!plane_normal.Unitize() ||
	!revolution_meridian_frame(*revolution, identity_tolerance,
	    axis_direction, base_radial) ||
	std::fabs(axis_direction * plane_normal) > angular_tolerance ||
	std::fabs(plane.DistanceTo(revolution->m_axis.from)) >
	    identity_tolerance)
    {
	bu_log("axis-plane SSI rejected frame: ndot %.17g distance %.17g tol %.17g angular %.17g\n",
	    axis_direction * plane_normal,
	    plane.DistanceTo(revolution->m_axis.from), identity_tolerance,
	    angular_tolerance);
	return false;
    }

    ON_3dVector plane_radial = ON_CrossProduct(plane_normal,
	axis_direction);
    if (!plane_radial.Unitize()) {
	bu_log("axis-plane SSI rejected radial\n");
	return false;
    }

    ON_Interval angle_domain(revolution->m_angle);
    angle_domain.MakeIncreasing();
    if (!angle_domain.IsIncreasing() ||
	std::fabs(angle_domain.Length() - 2.0 * ON_PI) > angular_tolerance)
    {
	bu_log("axis-plane SSI rejected angle domain %.17g %.17g\n",
	    angle_domain.Min(), angle_domain.Max());
	return false;
    }

    ON_ClassArray<ON_SSX_EVENT> generated_events;
    for (int branch = 0; branch < 2; ++branch) {
	const ON_3dVector target = branch == 0 ? plane_radial : -plane_radial;
	const double cosine = std::max(-1.0, std::min(1.0,
	    base_radial * target));
	const double sine = axis_direction * ON_CrossProduct(base_radial,
	    target);
	double angle = std::atan2(sine, cosine);
	while (angle < angle_domain.Min())
	    angle += 2.0 * ON_PI;
	while (angle >= angle_domain.Max())
	    angle -= 2.0 * ON_PI;
	if (angle_domain.Max() - angle <= angular_tolerance)
	    angle = angle_domain.Min();
	const double rotation_parameter = revolution->m_t.ParameterAt(
	    angle_domain.NormalizedParameterAt(angle));
	if (!parameter_in_domain(rotation_parameter,
		domains[rotation_direction], revolution_parameter_tolerance))
	{
	    bu_log("axis-plane SSI rejected rotation parameter %.17g\n",
		rotation_parameter);
	    return false;
	}

	std::unique_ptr<ON_Curve> model_curve(revolution_surface->IsoCurve(
	    profile_direction, rotation_parameter));
	if (!model_curve || !model_curve->IsValid() ||
	    model_curve->IsClosed() || model_curve->Dimension() != 3)
	{
	    bu_log("axis-plane SSI rejected branch %d model curve\n", branch);
	    return false;
	}
	ON_Interval model_domain = model_curve->Domain();
	model_domain.MakeIncreasing();
	if (!model_domain.IsIncreasing() ||
	    std::fabs(model_domain.Min() -
		full_domains[profile_direction].Min()) >
		revolution_parameter_tolerance ||
	    std::fabs(model_domain.Max() -
		full_domains[profile_direction].Max()) >
		revolution_parameter_tolerance)
	{
	    bu_log("axis-plane SSI rejected branch %d model domain %.17g %.17g\n",
		branch, model_domain.Min(), model_domain.Max());
	    return false;
	}
	for (int sample_index = 0; sample_index <= 16; ++sample_index) {
	    const ON_3dPoint point = model_curve->PointAt(
		model_domain.ParameterAt((double)sample_index / 16.0));
	    if (!point.IsValid() ||
		std::fabs(plane.DistanceTo(point)) > identity_tolerance)
	    {
		bu_log("axis-plane SSI rejected branch %d sample %d distance %.17g tolerance %.17g\n",
		    branch, sample_index, plane.DistanceTo(point),
		    identity_tolerance);
		return false;
	    }
	}

	std::unique_ptr<ON_Curve> plane_curve(
	    affine_planar_parameter_curve(*model_curve, plane, plane_mapping,
		identity_tolerance, false));
	if (!plane_curve) {
	    bu_log("axis-plane SSI rejected branch %d plane curve\n", branch);
	    return false;
	}

	const ON_3dPoint revolution_start = rotation_direction == 0 ?
	    ON_3dPoint(rotation_parameter, model_domain.Min(), 0.0) :
	    ON_3dPoint(model_domain.Min(), rotation_parameter, 0.0);
	const ON_3dPoint revolution_end = rotation_direction == 0 ?
	    ON_3dPoint(rotation_parameter, model_domain.Max(), 0.0) :
	    ON_3dPoint(model_domain.Max(), rotation_parameter, 0.0);
	std::unique_ptr<ON_LineCurve> revolution_curve(
	    new ON_LineCurve(revolution_start, revolution_end));
	if (!revolution_curve || !revolution_curve->ChangeDimension(2) ||
	    !revolution_curve->SetDomain(model_domain.Min(), model_domain.Max()) ||
	    !revolution_curve->IsValid() ||
	    !planar_ruled_event_is_coherent(*model_curve, *plane_curve,
		*revolution_curve, *plane_surface, *revolution_surface,
		isect_tol))
	{
	    bu_log("axis-plane SSI rejected branch %d coherence\n", branch);
	    return false;
	}

	ON_SSX_EVENT event;
	ON_Curve *curveA = plane_is_surfaceA ? plane_curve.release() :
	    revolution_curve.release();
	ON_Curve *curveB = plane_is_surfaceA ? revolution_curve.release() :
	    plane_curve.release();
	set_ssx_event_from_curves(event, model_curve.release(), curveA, curveB,
	    plane_is_surfaceA ? plane_surface : revolution_surface,
	    plane_is_surfaceA ? revolution_surface : plane_surface);
	generated_events.Append(event);
	event.m_curve3d = NULL;
	event.m_curveA = NULL;
	event.m_curveB = NULL;
    }

    if (generated_events.Count() != 2)
	return false;
    for (int event_index = 0; event_index < generated_events.Count();
	 ++event_index)
    {
	events.Append(generated_events[event_index]);
	generated_events[event_index].m_curve3d = NULL;
	generated_events[event_index].m_curveA = NULL;
	generated_events[event_index].m_curveB = NULL;
    }
    bu_log("axis-plane revolution SSI generated two meridians\n");
    return true;
}


static bool
parameter_curve_profile_is_in_domain(const ON_Curve &parameter_curve,
	int profile_direction, const ON_Interval &profile_domain,
	double parameter_tolerance)
{
    if (parameter_curve.Dimension() != 2 ||
	!parameter_curve.Domain().IsIncreasing() ||
	!profile_domain.IsIncreasing())
    {
	return false;
    }
    const int sample_count = std::max(16, 2 * parameter_curve.SpanCount());
    for (int sample_index = 0; sample_index <= sample_count; ++sample_index) {
	const ON_3dPoint parameter = parameter_curve.PointAt(
	    parameter_curve.Domain().ParameterAt(
		(double)sample_index / sample_count));
	const double profile_parameter = parameter[profile_direction];
	if (!parameter.IsValid() ||
	    !parameter_in_domain(profile_parameter, profile_domain,
		parameter_tolerance))
	{
	    return false;
	}
    }
    return true;
}


struct CoaxialParameterSample {
    double model_parameter;
    ON_2dPoint surface_parameter;
};


static bool
coaxial_project_surface_parameter(brlcad::PullbackContext &context,
	const ON_Surface *surface, const ON_3dPoint &model_point,
	const ON_2dPoint &seed, const bool closed[2],
	const ON_Interval domains[2], double tolerance,
	ON_2dPoint &surface_parameter)
{
    ON_2dPoint native_seed(seed);
    for (int direction = 0; direction < 2; ++direction) {
	if (!closed[direction])
	    continue;
	const double period = domains[direction].Length();
	if (!(period > ON_ZERO_TOLERANCE))
	    return false;
	while (native_seed[direction] < domains[direction].Min())
	    native_seed[direction] += period;
	while (native_seed[direction] > domains[direction].Max())
	    native_seed[direction] -= period;
    }

    ON_3dPoint lifted_point;
    double distance = DBL_MAX;
    bool projected = context.SurfaceClosestPointFromSeed(surface,
	model_point, native_seed, surface_parameter, lifted_point, distance,
	tolerance, closed, domains,
	std::max(ON_ZERO_TOLERANCE, 0.01 * tolerance));
    if (!projected || !surface_parameter.IsValid() ||
	!lifted_point.IsValid() || !std::isfinite(distance) ||
	distance > tolerance)
    {
	distance = DBL_MAX;
	projected = context.SurfaceClosestPoint(surface, model_point,
	    surface_parameter, lifted_point, distance, 0,
	    ON_ZERO_TOLERANCE, tolerance);
    }
    if (!projected || !surface_parameter.IsValid() ||
	!lifted_point.IsValid() || !std::isfinite(distance) ||
	distance > tolerance)
    {
	return false;
    }

    for (int direction = 0; direction < 2; ++direction) {
	if (!closed[direction])
	    continue;
	const double period = domains[direction].Length();
	surface_parameter[direction] += std::round(
	    (seed[direction] - surface_parameter[direction]) / period) *
	    period;
    }
    return true;
}


static double
coaxial_parameter_interval_error(const ON_Surface *surface,
	const ON_Curve &model_curve, const CoaxialParameterSample &first,
	const CoaxialParameterSample &second)
{
    static const double fractions[7] = {
	0.125, 0.25, 0.375, 0.5, 0.625, 0.75, 0.875
    };
    double maximum_error = 0.0;
    for (int sample_index = 0; sample_index < 7; ++sample_index) {
	const double fraction = fractions[sample_index];
	const double parameter = (1.0 - fraction) * first.model_parameter +
	    fraction * second.model_parameter;
	const ON_2dPoint uv(
	    (1.0 - fraction) * first.surface_parameter.x +
		fraction * second.surface_parameter.x,
	    (1.0 - fraction) * first.surface_parameter.y +
		fraction * second.surface_parameter.y);
	const ON_3dPoint lifted = surface->PointAt(uv.x, uv.y);
	const ON_3dPoint model = model_curve.PointAt(parameter);
	if (!lifted.IsValid() || !model.IsValid())
	    return DBL_MAX;
	maximum_error = std::max(maximum_error, lifted.DistanceTo(model));
    }
    return maximum_error;
}


static ON_Curve *
coaxial_synchronized_parameter_curve(const ON_Surface *surface,
	const ON_Curve &model_curve, const ON_Curve &seed_curve,
	double tolerance)
{
    if (surface == NULL || !(tolerance > 0.0) ||
	!model_curve.Domain().IsIncreasing() ||
	seed_curve.Domain() != model_curve.Domain())
    {
	return NULL;
    }

    const ON_Interval domains[2] = {
	surface->Domain(0), surface->Domain(1)
    };
    const bool closed[2] = {
	surface->IsClosed(0), surface->IsClosed(1)
    };
    if (!domains[0].IsIncreasing() || !domains[1].IsIncreasing())
	return NULL;

    static const int initial_segment_count = 16;
    static const int maximum_refinement_passes = 12;
    static const size_t maximum_sample_count = 8193;
    const double refinement_tolerance = 0.5 * tolerance;
    const ON_Interval model_domain = model_curve.Domain();
    brlcad::PullbackContext context;
    std::vector<CoaxialParameterSample> samples;
    samples.reserve(initial_segment_count + 1);
    for (int sample_index = 0; sample_index <= initial_segment_count;
	 ++sample_index)
    {
	CoaxialParameterSample sample;
	sample.model_parameter = model_domain.ParameterAt(
	    (double)sample_index / initial_segment_count);
	const ON_3dPoint seed = seed_curve.PointAt(sample.model_parameter);
	if (!coaxial_project_surface_parameter(context, surface,
		model_curve.PointAt(sample.model_parameter),
		ON_2dPoint(seed.x, seed.y), closed, domains, tolerance,
		sample.surface_parameter))
	{
	    return NULL;
	}
	samples.push_back(sample);
    }

    bool converged = false;
    for (int refinement = 0; refinement < maximum_refinement_passes;
	 ++refinement)
    {
	std::vector<CoaxialParameterSample> refined;
	refined.reserve(std::min(maximum_sample_count,
	    2 * samples.size() - 1));
	refined.push_back(samples.front());
	bool changed = false;
	for (size_t sample_index = 1; sample_index < samples.size();
	     ++sample_index)
	{
	    const CoaxialParameterSample &first = samples[sample_index - 1];
	    const CoaxialParameterSample &second = samples[sample_index];
	    if (coaxial_parameter_interval_error(surface, model_curve, first,
		    second) > refinement_tolerance)
	    {
		if (refined.size() + samples.size() - sample_index + 1 >
			maximum_sample_count)
		{
		    return NULL;
		}
		CoaxialParameterSample middle;
		middle.model_parameter = 0.5 * (first.model_parameter +
		    second.model_parameter);
		const ON_2dPoint seed(
		    0.5 * (first.surface_parameter.x +
			second.surface_parameter.x),
		    0.5 * (first.surface_parameter.y +
			second.surface_parameter.y));
		if (!coaxial_project_surface_parameter(context, surface,
			model_curve.PointAt(middle.model_parameter), seed,
			closed, domains, tolerance, middle.surface_parameter))
		{
		    return NULL;
		}
		refined.push_back(middle);
		changed = true;
	    }
	    refined.push_back(second);
	}
	samples.swap(refined);
	if (!changed) {
	    converged = true;
	    break;
	}
    }
    if (!converged)
	return NULL;

    ON_3dPointArray parameter_points;
    ON_SimpleArray<double> parameters;
    parameter_points.Reserve(static_cast<int>(samples.size()));
    parameters.Reserve(static_cast<int>(samples.size()));
    for (const CoaxialParameterSample &sample : samples) {
	parameter_points.Append(ON_3dPoint(sample.surface_parameter.x,
	    sample.surface_parameter.y, 0.0));
	parameters.Append(sample.model_parameter);
    }
    std::unique_ptr<ON_PolylineCurve> result(
	new ON_PolylineCurve(parameter_points, parameters));
    if (!result || !result->ChangeDimension(2) || !result->IsValid())
	return NULL;
    return result.release();
}


// Use the native pullback to seed a complete ring. Reconstructing
// the phase from a rim's geometric angle can change which point the
// projected trim uses at a periodic seam.
static bool
closed_cylinder_section_sweep(const ON_Surface &cylinder, int rotation,
    const ON_Curve &circle, const ON_Interval &height, double tolerance,
    double parameter_tolerance, ON_Interval &sweep, double &profile)
{
    std::unique_ptr<ON_Curve> uv(brlcad::pullback_curve(&cylinder, &circle,
	tolerance, std::max(tolerance, ON_ZERO_TOLERANCE)));
    if (!uv || !uv->IsValid() || !parameter_curve_profile_is_in_domain(
	    *uv, 1 - rotation, height, parameter_tolerance))
	return false;

    const ON_3dPoint first = uv->PointAtStart();
    const ON_3dPoint middle = uv->PointAt(uv->Domain().Mid());
    profile = middle[1 - rotation];
    const ON_Interval domain = cylinder.Domain(rotation);
    double delta = uv->PointAtEnd()[rotation] - first[rotation];
    if (std::fabs(delta) < 0.5 * domain.Length())
	delta = middle[rotation] - first[rotation];
    double offset = domain.NormalizedParameterAt(first[rotation]);
    offset -= std::floor(offset);
    if (std::min(offset, 1.0 - offset) <=
	std::max(64.0 * ON_EPSILON, parameter_tolerance / domain.Length()))
	offset = 0.0;
    if (delta < 0.0)
	sweep.Set(1.0 + offset, offset);
    else
	sweep.Set(1.0 - offset, 2.0 - offset);
    return sweep.IsValid();
}


// Express the cylinder rim in turns of the revolution circle. A cut
// cylinder has no inverse outside its patch, so determine the extent
// before attempting to pull back any points. Preserve the orientation
// in case the two angular coordinates run in opposite directions.
static bool
open_cylinder_section_sweep(const ON_Surface &cylinder, int rotation,
    const ON_ArcCurve &circle, double roundoff, ON_Interval &sweep)
{
    ON_3dVector translation;
    if (!ON_RevSurface::Cast(&cylinder) &&
	!ssi_extrusion_vector(cylinder, roundoff, translation))
	return false;
    std::unique_ptr<ON_Curve> rim(cylinder.IsoCurve(rotation,
	cylinder.Domain(1 - rotation).Mid()));
    ON_Arc arc;
    if (!rim || !rim->IsArc(nullptr, &arc, roundoff) || !arc.IsValid() ||
	arc.IsCircle())
	return false;

    const ON_3dVector radial = rim->PointAtStart() - arc.Center();
    ON_3dVector x = circle.PointAtStart() - circle.m_arc.Center();
    if (!x.Unitize())
	return false;
    const ON_3dVector y = circle.TangentAt(circle.Domain().Min());
    const double period = 2.0 * ON_PI;
    const double start = std::atan2(radial * y, radial * x) / period;
    const double sign = arc.Normal() * circle.m_arc.Normal() < 0.0 ? -1.0 : 1.0;
    sweep.Set(start, start + sign * arc.AngleRadians() / period);

    // Snap only roundoff at the seam. A real short arc on either
    // side still needs its own parameter curve.
    const double epsilon = roundoff / (period * circle.m_arc.Radius());
    for (int end : {0, 1}) {
	const double seam = std::round(sweep[end]);
	if (std::fabs(sweep[end] - seam) <= epsilon)
	    sweep[end] = seam;
    }
    const double turn = std::floor(sweep.Min());
    sweep.Set(sweep[0] - turn, sweep[1] - turn);
    return sweep.IsValid() && sweep.Max() > sweep.Min() && sweep.Max() <= 2.0;
}


// The center fitted to a short circular arc is poorly conditioned.
// Use the revolution axis to measure the radius only if the entire
// patch has that radius about this axis to coordinate roundoff.
static bool
coaxial_patch_radius(const ON_Surface &surface, int rotation,
    const ON_3dPoint &origin, const ON_3dVector &axis, double roundoff,
    double &radius)
{
    const ON_NurbsSurface *wall = ON_NurbsSurface::Cast(&surface);
    if (!wall || wall->Degree(rotation) != 2 || wall->Degree(1 - rotation) != 1 ||
	wall->CVCount(1 - rotation) != 2 || wall->IsClosed(rotation))
	return false;

    const ON_3dPoint corner = wall->PointAt(wall->Domain(0).Min(), wall->Domain(1).Min());
    const double r = ON_CrossProduct(corner - origin, axis).Length();
    if (!corner.IsValid() || !std::isfinite(r) || !(r > roundoff))
	return false;

    const double *knots = wall->m_knot[rotation];
    bool found_span = false;
    for (int span = 0; span < wall->CVCount(rotation) - 2; ++span) {
	if (!(knots[span + 1] < knots[span + 2]))
	    continue;
	ON_BezierSurface patch;
	if (!wall->ConvertSpanToBezier(rotation ? 0 : span, rotation ? span : 0, patch))
	    return false;

	ON_3dVector radial[2][3];
	double weight[2][3];
	for (int end : {0, 1}) {
	    for (int i = 0; i < 3; ++i) {
		ON_4dPoint cv;
		if (!patch.GetCV(rotation ? end : i, rotation ? i : end, cv) ||
		    !(cv.w > 0.0) || !cv.IsValid())
		    return false;
		radial[end][i] = ON_CrossProduct(ON_3dPoint(cv) - origin, axis);
		weight[end][i] = i == 1 ? 2.0 * cv.w : cv.w;
	    }
	}

	// Squaring a rational quadratic gives five Bernstein coefficients.
	// Test both rims and their mixed product to include every ruling.
	// Positive denominator coefficients bound the squared radius error.
	for (int a : {0, 1}) {
	    for (int b = a; b < 2; ++b) {
		double error[5] = {}, denominator[5] = {};
		for (int i = 0; i < 3; ++i) {
		    for (int j = 0; j < 3; ++j) {
			const double w = weight[a][i] * weight[b][j];
			error[i + j] += w * (radial[a][i] * radial[b][j] - r * r);
			denominator[i + j] += w;
		    }
		}
		for (int i = 0; i < 5; ++i)
		    if (!(denominator[i] > 0.0) || !std::isfinite(denominator[i]) ||
			!(std::fabs(error[i]) <= roundoff * r * denominator[i]))
			return false;
	    }
	}
	found_span = true;
    }
    if (!found_span)
	return false;
    radius = r;
    return true;
}


/* A cylinder coaxial with a surface of revolution intersects it wherever the
 * revolution profile reaches the cylinder radius.  Each isolated profile
 * point sweeps out a circle. Clip it to the cylinder before projection.
 * General refinement can fragment tangent arcs into disconnected pieces. */
static bool
append_coaxial_cylinder_revolution_ssi_events_ordered(
	const ON_Surface *cylinder_surface,
	const ON_Surface *revolution_surface, bool cylinder_is_surfaceA,
	ON_ClassArray<ON_SSX_EVENT> &events, double isect_tol,
	double cylinder_parameter_tolerance,
	double revolution_parameter_tolerance,
	const ON_Interval *cylinder_udomain,
	const ON_Interval *cylinder_vdomain,
	const ON_Interval *revolution_udomain,
	const ON_Interval *revolution_vdomain)
{
    ON_Cylinder cylinder;
    const ON_RevSurface *revolution =
	ON_RevSurface::Cast(revolution_surface);
    if (cylinder_surface == NULL || revolution == NULL ||
	revolution->m_curve == NULL ||
	!cylinder_surface->IsCylinder(&cylinder,
	    std::max(isect_tol, ON_ZERO_TOLERANCE)) ||
	!cylinder.IsValid())
    {
	return false;
    }
    /* Coincident or disjoint cylinder/cylinder pairs are overlap problems,
     * not isolated profile roots. */
    ON_Cylinder revolution_cylinder;
    if (revolution_surface->IsCylinder(&revolution_cylinder,
	    std::max(isect_tol, ON_ZERO_TOLERANCE)))
    {
	return false;
    }

    RevolutionRefinementGeometry cylinder_geometry;
    RevolutionRefinementGeometry revolution_geometry;
    if (!revolution_refinement_geometry(cylinder_surface, isect_tol,
	    cylinder_geometry) ||
	!revolution_refinement_geometry(revolution_surface, isect_tol,
	    revolution_geometry))
    {
	return false;
    }
    ON_3dVector cylinder_axis = cylinder_geometry.axis.Direction();
    ON_3dVector revolution_axis = revolution->m_axis.Direction();
    if (!cylinder_axis.Unitize() || !revolution_axis.Unitize())
	return false;

    const ON_BoundingBox cylinder_bounds = cylinder_surface->BoundingBox();
    const ON_BoundingBox revolution_bounds =
	revolution_surface->BoundingBox();
    double coordinate_scale = 1.0;
    const ON_BoundingBox bounds[2] = {cylinder_bounds, revolution_bounds};
    for (int bounds_index = 0; bounds_index < 2; ++bounds_index) {
	if (!bounds[bounds_index].IsValid())
	    return false;
	for (int axis = 0; axis < 3; ++axis) {
	    coordinate_scale = std::max(coordinate_scale,
		std::fabs(bounds[bounds_index].m_min[axis]));
	    coordinate_scale = std::max(coordinate_scale,
		std::fabs(bounds[bounds_index].m_max[axis]));
	}
    }
    const double identity_tolerance = ruled_identity_tolerance(coordinate_scale, isect_tol);
    const int cylinder_profile_direction =
	cylinder_geometry.profile_direction;
    const int cylinder_rotation_direction =
	1 - cylinder_profile_direction;
    double cylinder_radius = std::fabs(cylinder.circle.Radius());
    if (coaxial_patch_radius(*cylinder_surface, cylinder_rotation_direction,
	    revolution->m_axis.from, revolution_axis, identity_tolerance, cylinder_radius)) {
	cylinder_axis = revolution_axis;
	cylinder_geometry.axis = revolution_geometry.axis;
    } else {
	const double angular_tolerance = std::max(1024.0 * ON_EPSILON,
	    isect_tol / std::max(1.0, revolution_bounds.Diagonal().Length()));
	const ON_3dVector offset = revolution_geometry.axis.from - cylinder_geometry.axis.from;
	if (ON_CrossProduct(cylinder_axis, revolution_axis).Length() > angular_tolerance ||
	    ON_CrossProduct(offset, cylinder_axis).Length() > isect_tol)
	    return false;
    }

    const int revolution_profile_direction =
	revolution_geometry.profile_direction;
    const int revolution_rotation_direction =
	1 - revolution_profile_direction;
    if (!revolution_surface->IsClosed(revolution_rotation_direction))
	return false;

    ON_Interval cylinder_domains[2] = {
	cylinder_udomain ? *cylinder_udomain : cylinder_surface->Domain(0),
	cylinder_vdomain ? *cylinder_vdomain : cylinder_surface->Domain(1)
    };
    ON_Interval revolution_domains[2] = {
	revolution_udomain ? *revolution_udomain :
	    revolution_surface->Domain(0),
	revolution_vdomain ? *revolution_vdomain :
	    revolution_surface->Domain(1)
    };
    for (int direction = 0; direction < 2; ++direction) {
	cylinder_domains[direction].MakeIncreasing();
	revolution_domains[direction].MakeIncreasing();
    }
    ON_Interval cylinder_rotation_domain = cylinder_surface->Domain(
	cylinder_rotation_direction);
    ON_Interval revolution_rotation_domain = revolution_surface->Domain(
	revolution_rotation_direction);
    ON_Interval revolution_profile_domain = revolution->m_curve->Domain();
    cylinder_rotation_domain.MakeIncreasing();
    revolution_rotation_domain.MakeIncreasing();
    revolution_profile_domain.MakeIncreasing();
    if (!cylinder_domains[0].IsIncreasing() ||
	!cylinder_domains[1].IsIncreasing() ||
	!revolution_domains[0].IsIncreasing() ||
	!revolution_domains[1].IsIncreasing() ||
	!cylinder_rotation_domain.IsIncreasing() ||
	!revolution_rotation_domain.IsIncreasing() ||
	!revolution_profile_domain.IsIncreasing() ||
	std::fabs(cylinder_domains[cylinder_rotation_direction].Min() -
	    cylinder_rotation_domain.Min()) > cylinder_parameter_tolerance ||
	std::fabs(cylinder_domains[cylinder_rotation_direction].Max() -
	    cylinder_rotation_domain.Max()) > cylinder_parameter_tolerance ||
	std::fabs(revolution_domains[revolution_rotation_direction].Min() -
	    revolution_rotation_domain.Min()) >
		revolution_parameter_tolerance ||
	std::fabs(revolution_domains[revolution_rotation_direction].Max() -
	    revolution_rotation_domain.Max()) >
		revolution_parameter_tolerance ||
	std::fabs(revolution_surface->Domain(
	    revolution_profile_direction).Min() -
	    revolution_profile_domain.Min()) >
		revolution_parameter_tolerance ||
	std::fabs(revolution_surface->Domain(
	    revolution_profile_direction).Max() -
	    revolution_profile_domain.Max()) >
		revolution_parameter_tolerance)
    {
	return false;
    }

    ON_3dVector meridian_axis;
    ON_3dVector radial_direction;
    if (!revolution_meridian_frame(*revolution, identity_tolerance,
	    meridian_axis, radial_direction))
    {
	return false;
    }
    if (ON_DotProduct(meridian_axis, cylinder_axis) < 0.0)
	cylinder_axis.Reverse();

    if (!(cylinder_radius > ON_ZERO_TOLERANCE) ||
	!std::isfinite(cylinder_radius))
    {
	return false;
    }

    struct ProfileRoot {
	double parameter;
	double radius;
	double axis_parameter;
	bool transverse;
    };
    std::vector<ProfileRoot> roots;
    const ON_ArcCurve *arc = ON_ArcCurve::Cast(revolution->m_curve);
    const ON_Interval &range = revolution_domains[revolution_profile_direction];
    for (int side = -1; side <= 1; side += 2) {
	const ON_3dPoint plane_origin = revolution->m_axis.from +
	    (side * cylinder_radius) * radial_direction;
	const ON_Plane radial_plane(plane_origin, radial_direction);
	if (!radial_plane.IsValid())
	    return false;
	// Near the outer equator the radial plane can cut a circular
	// profile twice within the tolerance band of a single tangency.
	std::vector<double> parameters;
	const bool circular = arc && arc_section_parameters(*arc, radial_plane, range,
	    parameters, identity_tolerance);
	std::vector<double> tangencies;
	const bool quadratic = !circular && quadratic_meridian_roots(*revolution->m_curve,
	    radial_plane, identity_tolerance, parameters, tangencies);
	// A shallow pair of simple roots can have nearly parallel
	// normals. Preserve the crossing decision from the profile.
	const size_t crossings = quadratic || (circular && parameters.size() == 2) ?
	    parameters.size() : 0;
	if (quadratic) {
	    parameters.insert(parameters.end(), tangencies.begin(), tangencies.end());
	} else if (!circular) {
	    parameters.clear();
	    if (!section_plane_roots(revolution->m_curve, radial_plane,
		range, coordinate_scale, isect_tol, parameters))
		return false;
	}

	for (size_t index = 0; index < parameters.size(); ++index) {
	    double parameter = parameters[index];
	    if (!parameter_in_domain(parameter, range, revolution_parameter_tolerance))
		continue;
	    parameter = std::clamp(parameter, range.Min(), range.Max());
	    const ON_3dPoint point = revolution->m_curve->PointAt(parameter);
	    if (!point.IsValid())
		return false;
	    const ON_3dVector offset = point - cylinder_geometry.axis.from;
	    const double axis_parameter = ON_DotProduct(offset,
		cylinder_axis);
	    const ON_3dVector radial = offset - cylinder_axis *
		axis_parameter;
	    const double radius = radial.Length();
	    if (!std::isfinite(radius) ||
		std::fabs(radius - cylinder_radius) > isect_tol)
	    {
		continue;
	    }

	    bool duplicate = false;
	    for (const ProfileRoot &root : roots) {
		if (std::fabs(root.radius - radius) <= identity_tolerance &&
		    std::fabs(root.axis_parameter - axis_parameter) <=
			identity_tolerance)
		{
		    duplicate = true;
		    break;
		}
	    }
	    if (!duplicate)
		roots.push_back({parameter, radius, axis_parameter, index < crossings});
	}
    }
    if (roots.empty())
	return false;
    // A profile on the infinite cylinder can have rings beyond
    // either cap of the actual surface. Every point of one ring has
    // the same projection on the revolution axis. Discard it only
    // when that plane misses the entire cylinder control hull.
    double low, high;
    if (!surface_control_hull_projection(cylinder_surface, meridian_axis, low, high))
	return false;
    ON_ClassArray<ON_SSX_EVENT> generated_events;
    for (const ProfileRoot &root : roots) {
	const ON_3dPoint p = revolution->m_curve->PointAt(root.parameter);
	const double level = ON_DotProduct(meridian_axis, p - ON_3dPoint::Origin);
	if (level < low - isect_tol || level > high + isect_tol)
	    continue;
	std::unique_ptr<ON_Curve> model_curve(
	    revolution_surface->IsoCurve(revolution_rotation_direction,
		root.parameter));
	if (!model_curve || !model_curve->IsValid() ||
	    model_curve->Dimension() != 3 || !model_curve->IsClosed())
	{
	    return false;
	}
	const ON_Interval model_domain = model_curve->Domain();
	if (!model_domain.IsIncreasing() ||
	    std::fabs(model_domain.Min() - revolution_rotation_domain.Min()) >
		revolution_parameter_tolerance ||
	    std::fabs(model_domain.Max() - revolution_rotation_domain.Max()) >
		revolution_parameter_tolerance)
	{
	    return false;
	}

	const ON_Interval &height = cylinder_domains[cylinder_profile_direction];
	double cylinder_profile = height.Mid();
	ON_Interval sweep;
	if (cylinder_surface->IsClosed(cylinder_rotation_direction)) {
	    if (!closed_cylinder_section_sweep(*cylinder_surface, cylinder_rotation_direction,
		    *model_curve, height, isect_tol, cylinder_parameter_tolerance,
		    sweep, cylinder_profile))
		return false;
	} else {
	    const ON_ArcCurve *circle = ON_ArcCurve::Cast(model_curve.get());
	    if (!circle || !open_cylinder_section_sweep(*cylinder_surface,
		    cylinder_rotation_direction, *circle, identity_tolerance, sweep))
		return false;
	}

	// Each turn of the model circle belongs to one chart. Split
	// where the cylinder patch crosses the revolution seam,
	// visiting the low end of the model domain first.
	for (int turn = 1; turn >= 0; --turn) {
	    const double first_fraction = std::max(0.0, sweep.Min() - turn);
	    const double second_fraction = std::min(1.0, sweep.Max() - turn);
	    if (!(second_fraction > first_fraction))
		continue;
	    const double first_parameter = model_domain.ParameterAt(
		first_fraction);
	    const double second_parameter = model_domain.ParameterAt(
		second_fraction);
	    std::unique_ptr<ON_Curve> model_segment(
		model_curve->DuplicateCurve());
	    if (!model_segment ||
		((first_fraction > 0.0 || second_fraction < 1.0) &&
		 !model_segment->Trim(ON_Interval(first_parameter,
		     second_parameter))) ||
		!model_segment->IsValid())
	    {
		return false;
	    }

	    // Angle need not be linear in a NURBS parameter. These
	    // values only seed the synchronized projection below.
	    const double cylinder_first = cylinder_rotation_domain.ParameterAt(
		sweep.NormalizedParameterAt(first_fraction + turn));
	    const double cylinder_second = cylinder_rotation_domain.ParameterAt(
		sweep.NormalizedParameterAt(second_fraction + turn));
	    const ON_3dPoint cylinder_uv_start =
		cylinder_rotation_direction == 0 ?
		ON_3dPoint(cylinder_first, cylinder_profile, 0.0) :
		ON_3dPoint(cylinder_profile, cylinder_first, 0.0);
	    const ON_3dPoint cylinder_uv_end =
		cylinder_rotation_direction == 0 ?
		ON_3dPoint(cylinder_second, cylinder_profile, 0.0) :
		ON_3dPoint(cylinder_profile, cylinder_second, 0.0);
	    std::unique_ptr<ON_LineCurve> cylinder_segment(
		new ON_LineCurve(cylinder_uv_start, cylinder_uv_end));

	    const ON_3dPoint revolution_uv_start =
		revolution_rotation_direction == 0 ?
		ON_3dPoint(first_parameter, root.parameter, 0.0) :
		ON_3dPoint(root.parameter, first_parameter, 0.0);
	    const ON_3dPoint revolution_uv_end =
		revolution_rotation_direction == 0 ?
		ON_3dPoint(second_parameter, root.parameter, 0.0) :
		ON_3dPoint(root.parameter, second_parameter, 0.0);
	    std::unique_ptr<ON_LineCurve> revolution_segment(
		new ON_LineCurve(revolution_uv_start, revolution_uv_end));
	    const ON_Interval segment_domain = model_segment->Domain();
	    if (!cylinder_segment || !revolution_segment ||
		!cylinder_segment->ChangeDimension(2) ||
		!revolution_segment->ChangeDimension(2) ||
		!cylinder_segment->SetDomain(segment_domain.Min(),
		    segment_domain.Max()) ||
		!revolution_segment->SetDomain(segment_domain.Min(),
		    segment_domain.Max()) ||
		!cylinder_segment->IsValid() ||
		!revolution_segment->IsValid())
	    {
		return false;
	    }
	    std::unique_ptr<ON_Curve> synchronized_cylinder(
		coaxial_synchronized_parameter_curve(cylinder_surface,
		    *model_segment, *cylinder_segment, isect_tol));
	    if (!synchronized_cylinder ||
		!parameter_curve_profile_is_in_domain(*synchronized_cylinder,
		    cylinder_profile_direction,
		    cylinder_domains[cylinder_profile_direction],
		    cylinder_parameter_tolerance) ||
		!planar_ruled_event_is_coherent(*model_segment,
		    *synchronized_cylinder, *revolution_segment,
		    *cylinder_surface, *revolution_surface, isect_tol))
	    {
		return false;
	    }

	    ON_Curve *curveA = cylinder_is_surfaceA ?
		synchronized_cylinder.release() : revolution_segment.release();
	    ON_Curve *curveB = cylinder_is_surfaceA ?
		revolution_segment.release() : synchronized_cylinder.release();
	    if (set_ssx_event_from_curves(generated_events.AppendNew(),
		    model_segment.release(), curveA, curveB,
		    cylinder_is_surfaceA ? cylinder_surface : revolution_surface,
		    cylinder_is_surfaceA ? revolution_surface : cylinder_surface,
		    root.transverse))
		return false;
	}
    }
    // All profile roots may be outside the bounded cylinder.
    return !generated_events.Count() || append_section_events(events, generated_events);
}


static bool
append_coaxial_cylinder_revolution_ssi_events(
	const ON_Surface *surfA, const ON_Surface *surfB,
	ON_ClassArray<ON_SSX_EVENT> &events, double isect_tol,
	double isect_tolA, double isect_tolB,
	const ON_Interval *surfaceA_udomain,
	const ON_Interval *surfaceA_vdomain,
	const ON_Interval *surfaceB_udomain,
	const ON_Interval *surfaceB_vdomain)
{
    return append_coaxial_cylinder_revolution_ssi_events_ordered(
	surfA, surfB, true, events, isect_tol, isect_tolA, isect_tolB,
	surfaceA_udomain, surfaceA_vdomain, surfaceB_udomain,
	surfaceB_vdomain) ||
	append_coaxial_cylinder_revolution_ssi_events_ordered(
	    surfB, surfA, false, events, isect_tol, isect_tolB, isect_tolA,
	    surfaceB_udomain, surfaceB_vdomain, surfaceA_udomain,
	    surfaceA_vdomain);
}


struct ParallelConeCylinderGeometry {
    ON_Cone cone;
    ON_Cylinder cylinder;
    ON_3dVector cone_axis;
    ON_3dVector cylinder_axis;
    double axis_alignment;
    double cylinder_axis_at_cone_apex;
    double cone_height_per_radius;
};


static ON_3dPoint
parallel_cone_cylinder_point(const ParallelConeCylinderGeometry &geometry,
	double angle)
{
    const ON_3dPoint circle_point = geometry.cylinder.PointAt(angle, 0.0);
    const ON_3dVector cone_offset = circle_point - geometry.cone.ApexPoint();
    const ON_3dVector radial_offset = cone_offset - geometry.cone_axis *
	ON_DotProduct(cone_offset, geometry.cone_axis);
    const double cone_height = geometry.cone_height_per_radius *
	radial_offset.Length();
    const double cylinder_height = (cone_height -
	geometry.cylinder_axis_at_cone_apex) / geometry.axis_alignment;
    return geometry.cylinder.PointAt(angle, cylinder_height);
}


static double
parallel_cone_cylinder_chord_error(
	const ParallelConeCylinderGeometry &geometry, double first_angle,
	double second_angle, const ON_3dPoint &first_point,
	const ON_3dPoint &second_point)
{
    static const double fractions[3] = {0.25, 0.5, 0.75};
    double maximum_error = 0.0;
    for (int sample_index = 0; sample_index < 3; ++sample_index) {
	const double fraction = fractions[sample_index];
	const ON_3dPoint point = parallel_cone_cylinder_point(geometry,
	    (1.0 - fraction) * first_angle + fraction * second_angle);
	const ON_3dPoint chord = (1.0 - fraction) * first_point +
	    fraction * second_point;
	if (!point.IsValid() || !chord.IsValid())
	    return DBL_MAX;
	maximum_error = std::max(maximum_error, point.DistanceTo(chord));
    }
    return maximum_error;
}


static bool
append_parallel_cone_cylinder_samples(
	const ParallelConeCylinderGeometry &geometry, double first_angle,
	double second_angle, const ON_3dPoint &first_point,
	const ON_3dPoint &second_point, double tolerance, int depth,
	ON_3dPointArray &points, ON_SimpleArray<double> &parameters)
{
    static const int maximum_depth = 20;
    static const int maximum_sample_count = 8193;
    if (parallel_cone_cylinder_chord_error(geometry, first_angle,
	    second_angle, first_point, second_point) <= tolerance)
    {
	points.Append(second_point);
	parameters.Append(second_angle);
	return true;
    }
    if (depth >= maximum_depth || points.Count() >= maximum_sample_count)
	return false;

    const double middle_angle = 0.5 * (first_angle + second_angle);
    const ON_3dPoint middle_point = parallel_cone_cylinder_point(geometry,
	middle_angle);
    return middle_point.IsValid() &&
	append_parallel_cone_cylinder_samples(geometry, first_angle,
	    middle_angle, first_point, middle_point, tolerance, depth + 1,
	    points, parameters) &&
	append_parallel_cone_cylinder_samples(geometry, middle_angle,
	    second_angle, middle_point, second_point, tolerance, depth + 1,
	    points, parameters);
}


static ON_Curve *
parallel_cone_cylinder_model_curve(
	const ParallelConeCylinderGeometry &geometry, double first_angle,
	double second_angle, double tolerance)
{
    if (!(second_angle > first_angle) || !(tolerance > 0.0))
	return NULL;

    const ON_3dPoint first_point = parallel_cone_cylinder_point(geometry,
	first_angle);
    const ON_3dPoint second_point = parallel_cone_cylinder_point(geometry,
	second_angle);
    ON_3dPointArray points;
    ON_SimpleArray<double> parameters;
    points.Append(first_point);
    parameters.Append(first_angle);
    if (!first_point.IsValid() || !second_point.IsValid() ||
	!append_parallel_cone_cylinder_samples(geometry, first_angle,
	    second_angle, first_point, second_point, 0.25 * tolerance, 0,
	    points, parameters))
    {
	return NULL;
    }

    std::unique_ptr<ON_PolylineCurve> curve(
	new ON_PolylineCurve(points, parameters));
    if (!curve || !curve->IsValid())
	return NULL;
    return curve.release();
}


static ON_Curve *
parallel_cone_cylinder_parameter_seed(const ON_Surface *surface,
	const ON_Curve &model_curve, double tolerance)
{
    if (surface == NULL || !model_curve.Domain().IsIncreasing())
	return NULL;

    const ON_Interval domain = model_curve.Domain();
    ON_3dPointArray points;
    ON_SimpleArray<double> parameters;
    brlcad::PullbackContext context;
    ON_2dPoint previous;
    for (int sample_index = 0; sample_index < 3; ++sample_index) {
	const double parameter = domain.ParameterAt(0.5 * sample_index);
	ON_2dPoint surface_parameter;
	ON_3dPoint lifted_point;
	double distance = DBL_MAX;
	if (!context.SurfaceClosestPoint(surface, model_curve.PointAt(parameter),
		surface_parameter, lifted_point, distance, 0,
		ON_ZERO_TOLERANCE, tolerance) ||
	    !surface_parameter.IsValid() || !lifted_point.IsValid() ||
	    !std::isfinite(distance) || distance > tolerance)
	{
	    return NULL;
	}
	if (sample_index > 0) {
	    for (int direction = 0; direction < 2; ++direction) {
		if (!surface->IsClosed(direction))
		    continue;
		const double period = surface->Domain(direction).Length();
		if (!(period > ON_ZERO_TOLERANCE))
		    return NULL;
		surface_parameter[direction] += std::round(
		    (previous[direction] - surface_parameter[direction]) /
		    period) * period;
	    }
	}
	points.Append(ON_3dPoint(surface_parameter.x,
	    surface_parameter.y, 0.0));
	parameters.Append(parameter);
	previous = surface_parameter;
    }

    std::unique_ptr<ON_PolylineCurve> seed(
	new ON_PolylineCurve(points, parameters));
    if (!seed || !seed->ChangeDimension(2) || !seed->IsValid())
	return NULL;
    return seed.release();
}


static bool
parallel_cone_cylinder_profile_range(const ON_Surface *surface,
	int profile_direction, const ON_Interval &profile_domain,
	const ON_3dPoint &axis_origin, const ON_3dVector &axis_direction,
	double &minimum_height, double &maximum_height)
{
    if (surface == NULL || !profile_domain.IsIncreasing())
	return false;
    const int rotation_direction = 1 - profile_direction;
    const double rotation_parameter = surface->Domain(rotation_direction).Mid();
    ON_3dPoint parameters[2];
    for (int end = 0; end < 2; ++end) {
	parameters[end][profile_direction] = end ? profile_domain.Max() :
	    profile_domain.Min();
	parameters[end][rotation_direction] = rotation_parameter;
    }
    const ON_3dPoint first = surface->PointAt(parameters[0].x,
	parameters[0].y);
    const ON_3dPoint second = surface->PointAt(parameters[1].x,
	parameters[1].y);
    if (!first.IsValid() || !second.IsValid())
	return false;
    const double first_height = ON_DotProduct(first - axis_origin,
	axis_direction);
    const double second_height = ON_DotProduct(second - axis_origin,
	axis_direction);
    minimum_height = std::min(first_height, second_height);
    maximum_height = std::max(first_height, second_height);
    return std::isfinite(minimum_height) && std::isfinite(maximum_height);
}


static double
normalized_radians(double angle)
{
    angle = std::fmod(angle, 2.0 * ON_PI);
    return angle < 0.0 ? angle + 2.0 * ON_PI : angle;
}


static bool
append_parallel_axis_cone_cylinder_ssi_events_ordered(
	const ON_Surface *cone_surface, const ON_Surface *cylinder_surface,
	bool cone_is_surfaceA, ON_ClassArray<ON_SSX_EVENT> &events,
	double isect_tol, double cone_parameter_tolerance,
	double cylinder_parameter_tolerance,
	const ON_Interval *cone_udomain, const ON_Interval *cone_vdomain,
	const ON_Interval *cylinder_udomain,
	const ON_Interval *cylinder_vdomain)
{
    ParallelConeCylinderGeometry geometry;
    if (cone_surface == NULL || cylinder_surface == NULL ||
	!cone_surface->IsCone(&geometry.cone,
	    std::max(isect_tol, ON_ZERO_TOLERANCE)) ||
	!cylinder_surface->IsCylinder(&geometry.cylinder,
	    std::max(isect_tol, ON_ZERO_TOLERANCE)) ||
	!geometry.cone.IsValid() || !geometry.cylinder.IsValid())
    {
	return false;
    }
    ON_Cylinder cone_cylinder;
    ON_Cone cylinder_cone;
    if (cone_surface->IsCylinder(&cone_cylinder,
	    std::max(isect_tol, ON_ZERO_TOLERANCE)) ||
	cylinder_surface->IsCone(&cylinder_cone,
	    std::max(isect_tol, ON_ZERO_TOLERANCE)))
    {
	return false;
    }

    geometry.cone_axis = geometry.cone.Axis();
    geometry.cylinder_axis = geometry.cylinder.Axis();
    if (!geometry.cone_axis.Unitize() ||
	!geometry.cylinder_axis.Unitize())
    {
	return false;
    }
    geometry.axis_alignment = ON_DotProduct(geometry.cylinder_axis,
	geometry.cone_axis);
    const double angular_tolerance = std::max(1024.0 * ON_EPSILON,
	isect_tol / std::max(1.0,
	    std::max(cone_surface->BoundingBox().Diagonal().Length(),
		cylinder_surface->BoundingBox().Diagonal().Length())));
    if (std::fabs(std::fabs(geometry.axis_alignment) - 1.0) >
	angular_tolerance)
    {
	return false;
    }

    RevolutionRefinementGeometry cylinder_geometry;
    if (!revolution_refinement_geometry(cylinder_surface, isect_tol,
	cylinder_geometry))
    {
	return false;
    }
    const ON_Interval cone_native_domains[2] = {
	cone_surface->Domain(0), cone_surface->Domain(1)
    };
    const ON_Interval cylinder_native_domains[2] = {
	cylinder_surface->Domain(0), cylinder_surface->Domain(1)
    };
    const ON_Interval cone_domains[2] = {
	cone_udomain ? *cone_udomain : cone_native_domains[0],
	cone_vdomain ? *cone_vdomain : cone_native_domains[1]
    };
    const ON_Interval cylinder_domains[2] = {
	cylinder_udomain ? *cylinder_udomain : cylinder_native_domains[0],
	cylinder_vdomain ? *cylinder_vdomain : cylinder_native_domains[1]
    };

    const ON_Interval cone_u_domain = cone_surface->Domain(0);
    const ON_Interval cone_v_domain = cone_surface->Domain(1);
    ON_3dPoint cone_point;
    ON_3dVector cone_derivative_u;
    ON_3dVector cone_derivative_v;
    if (!cone_u_domain.IsIncreasing() || !cone_v_domain.IsIncreasing() ||
	!cone_surface->Ev1Der(cone_u_domain.Mid(), cone_v_domain.Mid(),
	    cone_point, cone_derivative_u, cone_derivative_v) ||
	!cone_derivative_u.Unitize() || !cone_derivative_v.Unitize())
    {
	return false;
    }
    const double cone_axial_u = std::fabs(ON_DotProduct(
	cone_derivative_u, geometry.cone_axis));
    const double cone_axial_v = std::fabs(ON_DotProduct(
	cone_derivative_v, geometry.cone_axis));
    if (std::max(cone_axial_u, cone_axial_v) < 0.5 ||
	std::fabs(cone_axial_u - cone_axial_v) < 0.25)
    {
	return false;
    }
    const int cone_profile_direction =
	cone_axial_u > cone_axial_v ? 0 : 1;
    const int cone_rotation_direction = 1 - cone_profile_direction;
    const int cylinder_profile_direction = cylinder_geometry.profile_direction;
    const int cylinder_rotation_direction = 1 - cylinder_profile_direction;
    if (!cone_surface->IsClosed(cone_rotation_direction) ||
	!cylinder_surface->IsClosed(cylinder_rotation_direction) ||
	std::fabs(cone_domains[cone_rotation_direction].Min() -
	    cone_native_domains[cone_rotation_direction].Min()) >
	    cone_parameter_tolerance ||
	std::fabs(cone_domains[cone_rotation_direction].Max() -
	    cone_native_domains[cone_rotation_direction].Max()) >
	    cone_parameter_tolerance ||
	std::fabs(cylinder_domains[cylinder_rotation_direction].Min() -
	    cylinder_native_domains[cylinder_rotation_direction].Min()) >
	    cylinder_parameter_tolerance ||
	std::fabs(cylinder_domains[cylinder_rotation_direction].Max() -
	    cylinder_native_domains[cylinder_rotation_direction].Max()) >
	    cylinder_parameter_tolerance)
    {
	return false;
    }

    double minimum_cone_height;
    double maximum_cone_height;
    double minimum_cylinder_height;
    double maximum_cylinder_height;
    if (!parallel_cone_cylinder_profile_range(cone_surface,
	    cone_profile_direction, cone_domains[cone_profile_direction],
	    geometry.cone.ApexPoint(), geometry.cone_axis,
	    minimum_cone_height, maximum_cone_height) ||
	!parallel_cone_cylinder_profile_range(cylinder_surface,
	    cylinder_profile_direction,
	    cylinder_domains[cylinder_profile_direction],
	    geometry.cylinder.Center(), geometry.cylinder_axis,
	    minimum_cylinder_height, maximum_cylinder_height))
    {
	return false;
    }

    geometry.cylinder_axis_at_cone_apex = ON_DotProduct(
	geometry.cylinder.Center() - geometry.cone.ApexPoint(),
	geometry.cone_axis);
    geometry.cone_height_per_radius = geometry.cone.height /
	geometry.cone.radius;
    if (!std::isfinite(geometry.cone_height_per_radius) ||
	ZERO(geometry.cone_height_per_radius))
    {
	return false;
    }
    double cylinder_cone_height[2] = {
	geometry.cylinder_axis_at_cone_apex + geometry.axis_alignment *
	    minimum_cylinder_height,
	geometry.cylinder_axis_at_cone_apex + geometry.axis_alignment *
	    maximum_cylinder_height
    };
    if (cylinder_cone_height[0] > cylinder_cone_height[1])
	std::swap(cylinder_cone_height[0], cylinder_cone_height[1]);
    const double minimum_height = std::max(minimum_cone_height,
	cylinder_cone_height[0]);
    const double maximum_height = std::min(maximum_cone_height,
	cylinder_cone_height[1]);
    if (!(maximum_height > minimum_height))
	return false;

    double radial_limits[2] = {
	minimum_height / geometry.cone_height_per_radius,
	maximum_height / geometry.cone_height_per_radius
    };
    if (radial_limits[0] > radial_limits[1])
	std::swap(radial_limits[0], radial_limits[1]);
    if (radial_limits[1] < 0.0)
	return false;
    radial_limits[0] = std::max(0.0, radial_limits[0]);

    const ON_3dVector center_offset = geometry.cylinder.Center() -
	geometry.cone.ApexPoint();
    const ON_3dVector axis_offset = center_offset - geometry.cone_axis *
	ON_DotProduct(center_offset, geometry.cone_axis);
    const double axis_distance = axis_offset.Length();
    const double cylinder_radius = std::fabs(geometry.cylinder.circle.radius);
    if (!(axis_distance > isect_tol) ||
	!(cylinder_radius > ON_ZERO_TOLERANCE))
    {
	return false;
    }
    const double possible_minimum_radius = std::fabs(axis_distance -
	cylinder_radius);
    const double possible_maximum_radius = axis_distance + cylinder_radius;
    radial_limits[0] = std::max(radial_limits[0], possible_minimum_radius);
    radial_limits[1] = std::min(radial_limits[1], possible_maximum_radius);
    if (!(radial_limits[1] > radial_limits[0]))
	return false;

    const ON_3dVector radial_x = geometry.cylinder.circle.plane.xaxis;
    const ON_3dVector radial_y = geometry.cylinder.circle.plane.yaxis;
    const double phase = std::atan2(ON_DotProduct(axis_offset, radial_y),
	ON_DotProduct(axis_offset, radial_x));
    std::vector<double> boundaries;
    boundaries.push_back(0.0);
    boundaries.push_back(2.0 * ON_PI);
    const double radial_denominator = 2.0 * axis_distance * cylinder_radius;
    for (int limit_index = 0; limit_index < 2; ++limit_index) {
	const double radius = radial_limits[limit_index];
	double cosine = (radius * radius - axis_distance * axis_distance -
	    cylinder_radius * cylinder_radius) / radial_denominator;
	if (cosine <= -1.0 || cosine >= 1.0)
	    continue;
	cosine = std::max(-1.0, std::min(1.0, cosine));
	const double offset = std::acos(cosine);
	boundaries.push_back(normalized_radians(phase - offset));
	boundaries.push_back(normalized_radians(phase + offset));
    }
    std::sort(boundaries.begin(), boundaries.end());
    const double angular_merge_tolerance = 1024.0 * ON_EPSILON;
    boundaries.erase(std::unique(boundaries.begin(), boundaries.end(),
	[angular_merge_tolerance](double first, double second) {
	    return std::fabs(first - second) <= angular_merge_tolerance;
	}), boundaries.end());

    std::vector<ON_Interval> accepted;
    for (size_t boundary_index = 1; boundary_index < boundaries.size();
	 ++boundary_index)
    {
	const double first = boundaries[boundary_index - 1];
	const double second = boundaries[boundary_index];
	const ON_3dPoint middle = parallel_cone_cylinder_point(geometry,
	    0.5 * (first + second));
	const double height = ON_DotProduct(middle - geometry.cone.ApexPoint(),
	    geometry.cone_axis);
	if (middle.IsValid() && height >= minimum_height - isect_tol &&
	    height <= maximum_height + isect_tol)
	{
	    accepted.push_back(ON_Interval(first, second));
	}
    }
    if (accepted.empty())
	return false;
    if (accepted.size() > 1 &&
	ZERO(accepted.front().Min()) &&
	EQUAL(accepted.back().Max(), 2.0 * ON_PI))
    {
	accepted.front().Set(accepted.back().Min(),
	    accepted.front().Max() + 2.0 * ON_PI);
	accepted.pop_back();
    }

    ON_ClassArray<ON_SSX_EVENT> generated_events;
    for (const ON_Interval &angle_domain : accepted) {
	std::unique_ptr<ON_Curve> model_curve(
	    parallel_cone_cylinder_model_curve(geometry,
		angle_domain.Min(), angle_domain.Max(), isect_tol));
	if (!model_curve)
	    return false;
	std::unique_ptr<ON_Curve> cone_seed(
	    parallel_cone_cylinder_parameter_seed(cone_surface,
		*model_curve, isect_tol));
	std::unique_ptr<ON_Curve> cylinder_seed(
	    parallel_cone_cylinder_parameter_seed(cylinder_surface,
		*model_curve, isect_tol));
	if (!cone_seed || !cylinder_seed)
	    return false;
	std::unique_ptr<ON_Curve> cone_curve(
	    coaxial_synchronized_parameter_curve(cone_surface, *model_curve,
		*cone_seed, isect_tol));
	std::unique_ptr<ON_Curve> cylinder_curve(
	    coaxial_synchronized_parameter_curve(cylinder_surface,
		*model_curve, *cylinder_seed, isect_tol));
	if (!cone_curve || !cylinder_curve ||
	    !parameter_curve_profile_is_in_domain(*cone_curve,
		cone_profile_direction,
		cone_domains[cone_profile_direction],
		cone_parameter_tolerance) ||
	    !parameter_curve_profile_is_in_domain(*cylinder_curve,
		cylinder_profile_direction,
		cylinder_domains[cylinder_profile_direction],
		cylinder_parameter_tolerance) ||
	    !planar_ruled_event_is_coherent(*model_curve, *cone_curve,
		*cylinder_curve, *cone_surface, *cylinder_surface, isect_tol))
	{
	    return false;
	}

	ON_SSX_EVENT event;
	ON_Curve *curveA = cone_is_surfaceA ? cone_curve.release() :
	    cylinder_curve.release();
	ON_Curve *curveB = cone_is_surfaceA ? cylinder_curve.release() :
	    cone_curve.release();
	set_ssx_event_from_curves(event, model_curve.release(), curveA, curveB,
	    cone_is_surfaceA ? cone_surface : cylinder_surface,
	    cone_is_surfaceA ? cylinder_surface : cone_surface);
	generated_events.Append(event);
	event.m_curve3d = NULL;
	event.m_curveA = NULL;
	event.m_curveB = NULL;
    }

    for (int event_index = 0; event_index < generated_events.Count();
	 ++event_index)
    {
	events.Append(generated_events[event_index]);
	generated_events[event_index].m_curve3d = NULL;
	generated_events[event_index].m_curveA = NULL;
	generated_events[event_index].m_curveB = NULL;
    }
    return generated_events.Count() > 0;
}


static bool
append_parallel_axis_cone_cylinder_ssi_events(
	const ON_Surface *surfA, const ON_Surface *surfB,
	ON_ClassArray<ON_SSX_EVENT> &events, double isect_tol,
	double isect_tolA, double isect_tolB,
	const ON_Interval *surfaceA_udomain,
	const ON_Interval *surfaceA_vdomain,
	const ON_Interval *surfaceB_udomain,
	const ON_Interval *surfaceB_vdomain)
{
    return append_parallel_axis_cone_cylinder_ssi_events_ordered(
	surfA, surfB, true, events, isect_tol, isect_tolA, isect_tolB,
	surfaceA_udomain, surfaceA_vdomain, surfaceB_udomain,
	surfaceB_vdomain) ||
	append_parallel_axis_cone_cylinder_ssi_events_ordered(
	    surfB, surfA, false, events, isect_tol, isect_tolB, isect_tolA,
	    surfaceB_udomain, surfaceB_vdomain, surfaceA_udomain,
	    surfaceA_vdomain);
}


/* A coaxial cone and surface of revolution intersect at profile points on
 * either cone generator.  Each isolated point away from the apex sweeps one
 * circle.  This exact reduction avoids the artificial fixed-parameter drift
 * produced when general SSI refinement follows a full-period circle. */
static bool
append_coaxial_cone_revolution_ssi_events_ordered(
	const ON_Surface *cone_surface,
	const ON_Surface *revolution_surface, bool cone_is_surfaceA,
	ON_ClassArray<ON_SSX_EVENT> &events, double isect_tol,
	double cone_parameter_tolerance,
	double revolution_parameter_tolerance,
	const ON_Interval *cone_udomain,
	const ON_Interval *cone_vdomain,
	const ON_Interval *revolution_udomain,
	const ON_Interval *revolution_vdomain)
{
    ON_Cone cone;
    const ON_RevSurface *revolution =
	ON_RevSurface::Cast(revolution_surface);
    if (cone_surface == NULL || revolution == NULL ||
	revolution->m_curve == NULL ||
	!cone_surface->IsCone(&cone,
	    std::max(isect_tol, ON_ZERO_TOLERANCE)) || !cone.IsValid())
    {
	return false;
    }
    ON_Cone revolution_cone;
    if (revolution_surface->IsCone(&revolution_cone,
	    std::max(isect_tol, ON_ZERO_TOLERANCE)))
    {
	return false;
    }

    RevolutionRefinementGeometry revolution_geometry;

    if (!revolution_refinement_geometry(revolution_surface, isect_tol,
	    revolution_geometry))
    {
	return false;
    }
    ON_3dVector cone_axis = cone.Axis();
    ON_3dVector revolution_axis = revolution_geometry.axis.Direction();
    if (!cone_axis.Unitize() || !revolution_axis.Unitize())
	return false;

    const ON_BoundingBox cone_bounds = cone_surface->BoundingBox();
    const ON_BoundingBox revolution_bounds =
	revolution_surface->BoundingBox();
    double coordinate_scale = 1.0;
    const ON_BoundingBox bounds[2] = {cone_bounds, revolution_bounds};
    for (int bounds_index = 0; bounds_index < 2; ++bounds_index) {
	if (!bounds[bounds_index].IsValid())
	    return false;
	for (int axis = 0; axis < 3; ++axis) {
	    coordinate_scale = std::max(coordinate_scale,
		std::fabs(bounds[bounds_index].m_min[axis]));
	    coordinate_scale = std::max(coordinate_scale,
		std::fabs(bounds[bounds_index].m_max[axis]));
	}
    }
    const double identity_tolerance = std::min(isect_tol,
	std::max(ON_ZERO_TOLERANCE,
	    1024.0 * ON_EPSILON * coordinate_scale));
    const double angular_tolerance = std::max(1024.0 * ON_EPSILON,
	isect_tol / std::max(1.0, revolution_bounds.Diagonal().Length()));
    if (ON_CrossProduct(cone_axis, revolution_axis).Length() >
	angular_tolerance ||
	ON_CrossProduct(revolution_geometry.axis.from - cone.ApexPoint(),
	    cone_axis).Length() > isect_tol)
    {
	return false;
    }

    const ON_Interval cone_u_domain = cone_surface->Domain(0);
    const ON_Interval cone_v_domain = cone_surface->Domain(1);
    ON_3dPoint cone_point;
    ON_3dVector cone_derivative_u;
    ON_3dVector cone_derivative_v;
    if (!cone_u_domain.IsIncreasing() || !cone_v_domain.IsIncreasing() ||
	!cone_surface->Ev1Der(cone_u_domain.Mid(), cone_v_domain.Mid(),
	    cone_point, cone_derivative_u, cone_derivative_v) ||
	!cone_derivative_u.Unitize() || !cone_derivative_v.Unitize())
    {
	return false;
    }
    const double cone_axial_u = std::fabs(ON_DotProduct(
	cone_derivative_u, cone_axis));
    const double cone_axial_v = std::fabs(ON_DotProduct(
	cone_derivative_v, cone_axis));
    if (std::max(cone_axial_u, cone_axial_v) < 0.5 ||
	std::fabs(cone_axial_u - cone_axial_v) < 0.25)
    {
	return false;
    }
    const int cone_profile_direction =
	cone_axial_u > cone_axial_v ? 0 : 1;
    const int cone_rotation_direction = 1 - cone_profile_direction;
    const int revolution_profile_direction =
	revolution_geometry.profile_direction;
    const int revolution_rotation_direction =
	1 - revolution_profile_direction;
    if (!cone_surface->IsClosed(cone_rotation_direction) ||
	!revolution_surface->IsClosed(revolution_rotation_direction))
    {
	return false;
    }

    ON_Interval cone_domains[2] = {
	cone_udomain ? *cone_udomain : cone_surface->Domain(0),
	cone_vdomain ? *cone_vdomain : cone_surface->Domain(1)
    };
    ON_Interval revolution_domains[2] = {
	revolution_udomain ? *revolution_udomain :
	    revolution_surface->Domain(0),
	revolution_vdomain ? *revolution_vdomain :
	    revolution_surface->Domain(1)
    };
    for (int direction = 0; direction < 2; ++direction) {
	cone_domains[direction].MakeIncreasing();
	revolution_domains[direction].MakeIncreasing();
    }
    ON_Interval cone_rotation_domain = cone_surface->Domain(
	cone_rotation_direction);
    ON_Interval revolution_rotation_domain = revolution_surface->Domain(
	revolution_rotation_direction);
    ON_Interval revolution_profile_domain = revolution->m_curve->Domain();
    cone_rotation_domain.MakeIncreasing();
    revolution_rotation_domain.MakeIncreasing();
    revolution_profile_domain.MakeIncreasing();
    if (!cone_domains[0].IsIncreasing() ||
	!cone_domains[1].IsIncreasing() ||
	!revolution_domains[0].IsIncreasing() ||
	!revolution_domains[1].IsIncreasing() ||
	!cone_rotation_domain.IsIncreasing() ||
	!revolution_rotation_domain.IsIncreasing() ||
	!revolution_profile_domain.IsIncreasing() ||
	std::fabs(cone_domains[cone_rotation_direction].Min() -
	    cone_rotation_domain.Min()) > cone_parameter_tolerance ||
	std::fabs(cone_domains[cone_rotation_direction].Max() -
	    cone_rotation_domain.Max()) > cone_parameter_tolerance ||
	std::fabs(revolution_domains[revolution_rotation_direction].Min() -
	    revolution_rotation_domain.Min()) >
		revolution_parameter_tolerance ||
	std::fabs(revolution_domains[revolution_rotation_direction].Max() -
	    revolution_rotation_domain.Max()) >
		revolution_parameter_tolerance ||
	std::fabs(revolution_surface->Domain(
	    revolution_profile_direction).Min() -
	    revolution_profile_domain.Min()) >
		revolution_parameter_tolerance ||
	std::fabs(revolution_surface->Domain(
	    revolution_profile_direction).Max() -
	    revolution_profile_domain.Max()) >
		revolution_parameter_tolerance)
    {
	return false;
    }

    ON_3dVector meridian_axis;
    ON_3dVector radial_direction;
    if (!revolution_meridian_frame(*revolution, identity_tolerance,
	    meridian_axis, radial_direction))
    {
	return false;
    }
    double cone_slope = cone.radius / cone.height;
    if (ON_DotProduct(meridian_axis, cone_axis) < 0.0) {
	cone_axis.Reverse();
	cone_slope = -cone_slope;
    }
    if (!std::isfinite(cone_slope) || ZERO(cone_slope))
	return false;

    struct ProfileRoot {
	double parameter;
	double radius;
	double axis_parameter;
    };
    std::vector<ProfileRoot> roots;
    const double plane_extent = 2.0 * coordinate_scale;
    for (int side = -1; side <= 1; side += 2) {
	ON_3dVector generator_plane_normal = radial_direction -
	    (side * cone_slope) * cone_axis;
	if (!generator_plane_normal.Unitize())
	    return false;
	const ON_Plane generator_plane(cone.ApexPoint(),
	    generator_plane_normal);
	if (!generator_plane.IsValid())
	    return false;
	ON_PlaneSurface generator_plane_surface(generator_plane);
	if (!generator_plane_surface.SetExtents(0,
		ON_Interval(-plane_extent, plane_extent)) ||
	    !generator_plane_surface.SetExtents(1,
		ON_Interval(-plane_extent, plane_extent)))
	{
	    return false;
	}

	ON_SimpleArray<ON_X_EVENT> profile_events;
	const int event_count = ON_Intersect(revolution->m_curve,
	    &generator_plane_surface, profile_events, isect_tol,
	    2.0 * isect_tol,
	    &revolution_domains[revolution_profile_direction], NULL, NULL);
	if (event_count < 0)
	    return false;
	for (int event_index = 0; event_index < profile_events.Count();
	     ++event_index)
	{
	    const ON_X_EVENT &profile_event = profile_events[event_index];
	    if (profile_event.m_type != ON_X_EVENT::csx_point)
		return false;
	    double parameter = profile_event.m_a[0];
	    if (!parameter_in_domain(parameter,
		    revolution_domains[revolution_profile_direction],
		    revolution_parameter_tolerance))
	    {
		continue;
	    }
	    parameter = std::max(
		revolution_domains[revolution_profile_direction].Min(),
		std::min(
		    revolution_domains[revolution_profile_direction].Max(),
		    parameter));
	    const ON_3dPoint point = revolution->m_curve->PointAt(parameter);
	    if (!point.IsValid())
		return false;
	    const ON_3dVector offset = point - cone.ApexPoint();
	    const double axis_parameter = ON_DotProduct(offset, cone_axis);
	    const ON_3dVector radial = offset - cone_axis * axis_parameter;
	    const double radius = radial.Length();
	    if (!std::isfinite(radius) || radius <= identity_tolerance ||
		std::fabs(radius - std::fabs(cone_slope * axis_parameter)) >
		    isect_tol)
	    {
		continue;
	    }

	    bool duplicate = false;
	    for (const ProfileRoot &root : roots) {
		if (std::fabs(root.radius - radius) <= identity_tolerance &&
		    std::fabs(root.axis_parameter - axis_parameter) <=
			identity_tolerance)
		{
		    duplicate = true;
		    break;
		}
	    }
	    if (!duplicate)
		roots.push_back({parameter, radius, axis_parameter});
	}
    }
    if (roots.empty())
	return false;

    ON_ClassArray<ON_SSX_EVENT> generated_events;
    for (const ProfileRoot &root : roots) {
	std::unique_ptr<ON_Curve> model_curve(
	    revolution_surface->IsoCurve(revolution_rotation_direction,
		root.parameter));
	if (!model_curve || !model_curve->IsValid() ||
	    model_curve->Dimension() != 3 || !model_curve->IsClosed())
	{
	    return false;
	}
	const ON_Interval model_domain = model_curve->Domain();
	if (!model_domain.IsIncreasing() ||
	    std::fabs(model_domain.Min() - revolution_rotation_domain.Min()) >
		revolution_parameter_tolerance ||
	    std::fabs(model_domain.Max() - revolution_rotation_domain.Max()) >
		revolution_parameter_tolerance)
	{
	    return false;
	}

	std::string pullback_failure_reason;
	PullbackFailureReason pullback_failure = PullbackFailureReason::None;
	std::unique_ptr<ON_Curve> cone_curve(brlcad::pullback_curve(
	    cone_surface, model_curve.get(), isect_tol,
	    std::max(isect_tol, ON_ZERO_TOLERANCE),
	    &pullback_failure_reason, &pullback_failure));
	if (!cone_curve || cone_curve->Dimension() != 2 ||
	    !cone_curve->IsValid() ||
	    !parameter_curve_profile_is_in_domain(*cone_curve,
		cone_profile_direction, cone_domains[cone_profile_direction],
		cone_parameter_tolerance))
	{
	    return false;
	}

	const ON_3dPoint projected_start = cone_curve->PointAtStart();
	const ON_3dPoint projected_middle = cone_curve->PointAt(
	    cone_curve->Domain().Mid());
	const ON_3dPoint projected_end = cone_curve->PointAtEnd();
	const double rotation_period = cone_rotation_domain.Length();
	double cone_start = projected_start[cone_rotation_direction];
	while (cone_start < cone_rotation_domain.Min())
	    cone_start += rotation_period;
	while (cone_start > cone_rotation_domain.Max())
	    cone_start -= rotation_period;
	if (std::fabs(cone_start - cone_rotation_domain.Min()) <=
		cone_parameter_tolerance)
	{
	    cone_start = cone_rotation_domain.Min();
	} else if (std::fabs(cone_start - cone_rotation_domain.Max()) <=
		cone_parameter_tolerance)
	{
	    cone_start = cone_rotation_domain.Max();
	}

	double rotation_delta = projected_end[cone_rotation_direction] -
	    projected_start[cone_rotation_direction];
	if (std::fabs(rotation_delta) < 0.5 * rotation_period)
	    rotation_delta = projected_middle[cone_rotation_direction] -
		projected_start[cone_rotation_direction];
	const double rotation_sign = rotation_delta < 0.0 ? -1.0 : 1.0;
	std::vector<double> split_fractions;
	split_fractions.push_back(0.0);
	const double seam_fraction = rotation_sign > 0.0 ?
	    (cone_rotation_domain.Max() - cone_start) / rotation_period :
	    (cone_start - cone_rotation_domain.Min()) / rotation_period;
	const double split_fraction_tolerance = std::max(64.0 * ON_EPSILON,
	    cone_parameter_tolerance / rotation_period);
	if (seam_fraction > split_fraction_tolerance &&
	    seam_fraction < 1.0 - split_fraction_tolerance)
	{
	    split_fractions.push_back(seam_fraction);
	}
	split_fractions.push_back(1.0);

	ON_ClassArray<ON_SSX_EVENT> root_events;
	for (size_t split_index = 1;
	     split_index < split_fractions.size(); ++split_index)
	{
	    const double first_fraction = split_fractions[split_index - 1];
	    const double second_fraction = split_fractions[split_index];
	    const double first_parameter = model_domain.ParameterAt(
		first_fraction);
	    const double second_parameter = model_domain.ParameterAt(
		second_fraction);
	    std::unique_ptr<ON_Curve> model_segment(
		model_curve->DuplicateCurve());
	    if (!model_segment ||
		((first_fraction > 0.0 || second_fraction < 1.0) &&
		 !model_segment->Trim(ON_Interval(first_parameter,
		     second_parameter))) || !model_segment->IsValid())
	    {
		return false;
	    }

	    double cone_first = cone_start + rotation_sign *
		rotation_period * first_fraction;
	    double cone_second = cone_start + rotation_sign *
		rotation_period * second_fraction;
	    double cone_middle = 0.5 * (cone_first + cone_second);
	    while (cone_middle < cone_rotation_domain.Min()) {
		cone_first += rotation_period;
		cone_second += rotation_period;
		cone_middle += rotation_period;
	    }
	    while (cone_middle > cone_rotation_domain.Max()) {
		cone_first -= rotation_period;
		cone_second -= rotation_period;
		cone_middle -= rotation_period;
	    }
	    if (std::fabs(cone_first - cone_rotation_domain.Min()) <=
		    cone_parameter_tolerance)
		cone_first = cone_rotation_domain.Min();
	    if (std::fabs(cone_first - cone_rotation_domain.Max()) <=
		    cone_parameter_tolerance)
		cone_first = cone_rotation_domain.Max();
	    if (std::fabs(cone_second - cone_rotation_domain.Min()) <=
		    cone_parameter_tolerance)
		cone_second = cone_rotation_domain.Min();
	    if (std::fabs(cone_second - cone_rotation_domain.Max()) <=
		    cone_parameter_tolerance)
		cone_second = cone_rotation_domain.Max();

	    const double cone_profile =
		projected_middle[cone_profile_direction];
	    const ON_3dPoint cone_uv_start =
		cone_rotation_direction == 0 ?
		ON_3dPoint(cone_first, cone_profile, 0.0) :
		ON_3dPoint(cone_profile, cone_first, 0.0);
	    const ON_3dPoint cone_uv_end =
		cone_rotation_direction == 0 ?
		ON_3dPoint(cone_second, cone_profile, 0.0) :
		ON_3dPoint(cone_profile, cone_second, 0.0);
	    std::unique_ptr<ON_LineCurve> cone_seed(
		new ON_LineCurve(cone_uv_start, cone_uv_end));

	    const ON_3dPoint revolution_uv_start =
		revolution_rotation_direction == 0 ?
		ON_3dPoint(first_parameter, root.parameter, 0.0) :
		ON_3dPoint(root.parameter, first_parameter, 0.0);
	    const ON_3dPoint revolution_uv_end =
		revolution_rotation_direction == 0 ?
		ON_3dPoint(second_parameter, root.parameter, 0.0) :
		ON_3dPoint(root.parameter, second_parameter, 0.0);
	    std::unique_ptr<ON_LineCurve> revolution_curve(
		new ON_LineCurve(revolution_uv_start, revolution_uv_end));
	    const ON_Interval segment_domain = model_segment->Domain();
	    if (!cone_seed || !revolution_curve ||
		!cone_seed->ChangeDimension(2) ||
		!revolution_curve->ChangeDimension(2) ||
		!cone_seed->SetDomain(segment_domain.Min(),
		    segment_domain.Max()) ||
		!revolution_curve->SetDomain(segment_domain.Min(),
		    segment_domain.Max()) ||
		!cone_seed->IsValid() || !revolution_curve->IsValid())
	    {
		return false;
	    }
	    std::unique_ptr<ON_Curve> synchronized_cone(
		coaxial_synchronized_parameter_curve(cone_surface,
		    *model_segment, *cone_seed, isect_tol));
	    if (!synchronized_cone ||
		!parameter_curve_profile_is_in_domain(*synchronized_cone,
		    cone_profile_direction,
		    cone_domains[cone_profile_direction],
		    cone_parameter_tolerance) ||
		!parameter_curve_profile_is_in_domain(*synchronized_cone,
		    cone_rotation_direction,
		    cone_domains[cone_rotation_direction],
		    cone_parameter_tolerance) ||
		!planar_ruled_event_is_coherent(*model_segment,
		    *synchronized_cone, *revolution_curve, *cone_surface,
		    *revolution_surface, isect_tol))
	    {
		return false;
	    }

	    ON_SSX_EVENT event;
	    ON_Curve *curveA = cone_is_surfaceA ?
		synchronized_cone.release() : revolution_curve.release();
	    ON_Curve *curveB = cone_is_surfaceA ?
		revolution_curve.release() : synchronized_cone.release();
	    set_ssx_event_from_curves(event, model_segment.release(), curveA,
		curveB, cone_is_surfaceA ? cone_surface : revolution_surface,
		cone_is_surfaceA ? revolution_surface : cone_surface);
	    root_events.Append(event);
	    event.m_curve3d = NULL;
	    event.m_curveA = NULL;
	    event.m_curveB = NULL;
	}

	for (int event_index = 0; event_index < root_events.Count();
	     ++event_index)
	{
	    generated_events.Append(root_events[event_index]);
	    root_events[event_index].m_curve3d = NULL;
	    root_events[event_index].m_curveA = NULL;
	    root_events[event_index].m_curveB = NULL;
	}
    }

    for (int event_index = 0; event_index < generated_events.Count();
	 ++event_index)
    {
	events.Append(generated_events[event_index]);
	generated_events[event_index].m_curve3d = NULL;
	generated_events[event_index].m_curveA = NULL;
	generated_events[event_index].m_curveB = NULL;
    }
    return generated_events.Count() > 0;
}


static bool
append_coaxial_cone_revolution_ssi_events(
	const ON_Surface *surfA, const ON_Surface *surfB,
	ON_ClassArray<ON_SSX_EVENT> &events, double isect_tol,
	double isect_tolA, double isect_tolB,
	const ON_Interval *surfaceA_udomain,
	const ON_Interval *surfaceA_vdomain,
	const ON_Interval *surfaceB_udomain,
	const ON_Interval *surfaceB_vdomain)
{
    return append_coaxial_cone_revolution_ssi_events_ordered(
	surfA, surfB, true, events, isect_tol, isect_tolA, isect_tolB,
	surfaceA_udomain, surfaceA_vdomain, surfaceB_udomain,
	surfaceB_vdomain) ||
	append_coaxial_cone_revolution_ssi_events_ordered(
	    surfB, surfA, false, events, isect_tol, isect_tolB, isect_tolA,
	    surfaceB_udomain, surfaceB_vdomain, surfaceA_udomain,
	    surfaceA_vdomain);
}


// Find curves that contain the boundaries of overlap regions.
//
// The portion of a NURBS surface inside a span defined by two pairs
// of strictly increasing knots (one in each of the u and v
// directions) is a rational Bezier surface [1].
//
// Thus a NURBS surface can be decomposed into Bezier patches whose
// boundaries coincide with the isocurves at the surface's strictly
// increasing (Bezier) knots.
//
// When two Bezier patches overlap, the boundary of the overlap region
// is formed completely from the boundaries of the patches [2].
//
// Therefore, the boundaries of the overlap regions between two NURBS
// surfaces are formed completely from the isocurves at the surfaces'
// Bezier knots. More narrowly, the subcurves of said isocurves which
// overlap the opposing surface contain all subcurves needed to bound
// the overlap regions.
//
// 1. See ON_NurbsSurface::ConvertSpanToBezier().
// 2. Theorem 3 in
// http://libgen.org/scimag1/10.1016/S0010-4485%252896%252900099-1.pdf
static void
find_overlap_boundary_curves(
    ON_SimpleArray<OverlapSegment *> &overlaps,
    ON_ClassArray<ON_SSX_EVENT> &csx_events,
    ON_3dPointArray &isocurve_3d,
    ON_2dPointArray &isocurveA_2d,
    ON_2dPointArray &isocurveB_2d,
    const ON_Surface *surfA,
    const ON_Surface *surfB,
    Subsurface *treeA,
    Subsurface *treeB,
    double isect_tol,
    double isect_tolA,
    double isect_tolB,
    double overlap_tol)
{
    for (int i = 0; i < 4; i++) {
	bool is_surfA_iso = i < 2;
	int knot_dir = i % 2;
	int surf_dir = 1 - knot_dir;

	const ON_Surface *surf1 = is_surfA_iso ? surfA : surfB;
	const ON_Surface *surf2 = is_surfA_iso ? surfB : surfA;
	double isect_tol1 = is_surfA_iso ? isect_tolA : isect_tolB;
	Subsurface *tree2 = is_surfA_iso ? treeB : treeA;

	ON_2dPointArray &isocurve1_2d = is_surfA_iso ? isocurveA_2d :
	    isocurveB_2d;

	ON_2dPointArray &isocurve2_2d = is_surfA_iso ? isocurveB_2d :
	    isocurveA_2d;

	std::vector<double> surf1_bezier_knots;
	surf1_bezier_knots = get_bezier_knots(surf1, surf_dir);

	for (size_t j = 0; j < surf1_bezier_knots.size(); ++j) {
	    SurfaceKnot surf1_knot(knot_dir, surf1_bezier_knots, j);
	    ON_Curve *surf1_isocurve = surf1->IsoCurve(surf1_knot.dir,
						       surf1_knot.c);

	    ON_SimpleArray<ON_X_EVENT> events;
	    ON_CurveArray overlap2d;
	    intersect_curve_surface(surf1_isocurve, surf2, events, isect_tol,
		overlap_tol, NULL, NULL, NULL, &overlap2d, NULL, NULL,
		CurveSurfaceUse::SurfaceSection);

	    if (DebugPlot::current && DebugPlot::current->collecting_isocurves && events.Count())
		DebugPlot::current->IsoCSX(events, surf1_isocurve, is_surfA_iso);

	    append_csx_event_points(isocurve_3d, isocurve2_2d, events);

	    for (int k = 0; k < events.Count(); k++) {
		ON_X_EVENT &event = events[k];

		KnotIsocurveSource iso_src(is_surfA_iso, surf1, surf1_knot);
		OverlapIsocurve iso(iso_src, surf1_isocurve, event.m_a[0],
				    event.m_a[1]);

		isocurve1_2d.Append(iso.overlap_uv[0]);

		if (event.m_type == ON_X_EVENT::csx_overlap) {
		    isocurve1_2d.Append(iso.overlap_uv[1]);
		    if (k >= overlap2d.Count() || overlap2d[k] == NULL) {
			throw GeometryGenerationError(
			    "curve-surface overlap is missing its parameter curve\n");
		    }

		    bool curve_on_overlap_boundary =
			is_curve_on_overlap_boundary(iso, surf1, surf2, tree2,
						     isect_tol, isect_tol1);

		    if (curve_on_overlap_boundary) {
			append_overlap_segments(overlaps, iso, overlap2d[k],
						surf1);
		    } else {
			// the intersection isn't part of a
			// surface-surface overlap, but we want it all
			// the same
			ON_SimpleArray<OverlapSegment *> tmp_overlaps;

			append_overlap_segments(tmp_overlaps, iso, overlap2d[k], surf1);

			for (int l = 0; l < tmp_overlaps.Count(); ++l) {
			    ON_SSX_EVENT ssx_event;

			    int ret = set_ssx_event_from_curves(ssx_event,
				    tmp_overlaps[l]->m_curve3d,
				    tmp_overlaps[l]->m_curveA,
				    tmp_overlaps[l]->m_curveB, surfA, surfB);
			    if (ret != 0) {
				bu_log("warning: reverse failed.");
			    }
			    csx_events.Append(ssx_event);

			    // set the curves to NULL so they aren't
			    // deleted by destructors
			    tmp_overlaps[l]->m_curve3d = NULL;
			    tmp_overlaps[l]->m_curveA = NULL;
			    tmp_overlaps[l]->m_curveB = NULL;

			    ssx_event.m_curve3d = NULL;
			    ssx_event.m_curveA = NULL;
			    ssx_event.m_curveB = NULL;
			}
		    }
		}
	    }
	    delete surf1_isocurve;
	}
    }
}


// A ring torus is a level set of distance to its center circle.
// Pair points on the circles by rotating one axis to the other.
// Translation, change of radius and the chord of that rotation
// bound the difference of the two distance functions everywhere,
// including on trimmed patches.
static bool
separated_torus_surfaces(const ON_Surface *a, const ON_Surface *b, double tolerance)
{
    const ON_RevSurface *ra = ON_RevSurface::Cast(a);
    const ON_RevSurface *rb = ON_RevSurface::Cast(b);
    if (!ra || !rb || !ON_ArcCurve::Cast(ra->m_curve) || !ON_ArcCurve::Cast(rb->m_curve))
	return false;
    ON_Torus first, second;
    if (!ra->IsTorus(&first) || !rb->IsTorus(&second) ||
	!first.IsValid() || !second.IsValid() ||
	first.MajorRadius() <= first.MinorRadius() ||
	second.MajorRadius() <= second.MinorRadius())
	return false;
    const double bound = torus_sections::center_circle_bound(first.Center() - second.Center(),
	first.Axis(), second.Axis(), first.MajorRadius(), second.MajorRadius());
    // Reserve uncertainty for both torus recognitions. Fall back
    // for close approaches, including near the scale of roundoff.
    const double scale = std::max(ruled_coordinate_scale(*a), ruled_coordinate_scale(*b));
    const double uncertainty = std::max(ON_ZERO_TOLERANCE, ON_SQRT_EPSILON * scale);
    return std::fabs(first.MinorRadius() - second.MinorRadius()) >
	bound + tolerance + 2.0 * uncertainty;
}


// Algorithm Overview
//
// 1) Find overlap intersections (regions where the two surfaces are
//    flush to one another).
//    a) Intersect the isocurves of surfA with surfB and vice versa
//       (any intersection points found are saved for later).
//    b) We save any overlap intersection curves that appear to be
//       boundary curves (curves which contain part of the boundary
//       of the overlap region).
//       i) If the overlap intersection curve is at the edge of the
//          surface, it's automatically a boundary curve.
//      ii) If the surfaces overlap on only one side of the overlap
//          intersection curve, it's a boundary curve (or at least
//          contains a boundary curve).
//    c) Because our boundary test is rather simple, not all of the
//       saved overlap curves actually overlap the surfaces over their
//       whole domain, so we do additional processing to get the real
//       overlaps.
//       i) The overlap curves are intersected with each other.
//      ii) The curves are split into subcurves at the points where
//          they intersect.
//     iii) We retest the subcurves to see if they are truly part of
//          the overlap region boundary, discarding those that aren't.
//      iv) Any overlap curve which is completely contained by another
//          overlap curve is discarded, hopefully leaving a set of
//          genuine and unique overlap curves.
//    d) Overlap curves that share endpoints are merged together.
//    e) Any of the resulting overlap curves which don't form closed
//       loops are discarded.
//    f) The overlap loops are turned into overlap intersection
//       events, with the orientation of outer and inner loops
//       adjusted as needed to ensure the overlapping regions are
//       correctly defined.
// 2) Find non-overlap intersections.
//    a) The two surfaces are repeatedly subdivided into subsurfaces
//       until the MAX_SSI_DEPTH is reached. The subsurface pairs
//       whose bounding boxes intersect are saved.
//    b) Each pair of potentially intersecting subsurfaces is
//       intersected.
//       i) Each subsurface is approximated by two triangles which
//          share an edge.
//      ii) The triangles are intersected.
//     iii) The Newton solver is used to get the center point of the
//          intersection, using the averaged center point of the
//          triangle intersections as the initial guess.
//    c) The center points of the subsurface intersections are
//       combined with the isocurve/surface intersection points found
//       in step 1) above.
//    d) For surface seams that are closed, additional points are
//       generated on the seams (3d points near the seams are copied,
//       and their uv values are adjusted to put them over the seam).
//    e) The list of intersection points is reduced to just the unique
//       intersection points that are not inside any overlap regions.
//    f) Polylines are created from the intersection points.
//       i) Each point starts as its own polyline, and serves as both
//          endpoints of the line.
//      ii) The closest pair of endpoints are joined together, then
//          the next closest, and so on, growing the length of the
//          polylines.
//      iv) Endpoints that are too far apart (distance > max_dist) are
//          not joined, and some intersection points may remain by
//          themselves.
//    g) Intersection curves are generated from the polylines, and are
//       used to make intersection events.
//    h) Any single intersection points found in step 2-f-iv) above
//       that aren't contained by one of the generated intersection
//       curves are used to make additional point intersection
//       events.
int
ON_Intersect(const ON_Surface *surfA,
	     const ON_Surface *surfB,
	     ON_ClassArray<ON_SSX_EVENT> &x,
	     double isect_tol,
	     double overlap_tol,
	     double fitting_tol,
	     const ON_Interval *surfaceA_udomain,
	     const ON_Interval *surfaceA_vdomain,
	     const ON_Interval *surfaceB_udomain,
	     const ON_Interval *surfaceB_vdomain,
	     Subsurface *treeA,
	     Subsurface *treeB)
{
    IntersectionBudgetScope budget_scope;
    if (budget_scope.IsBudgetExceeded()) {
	return budget_scope.BudgetExceededResult();
    }

    if (surfA == NULL || surfB == NULL) {
	return 0;
    }

    int original_count = x.Count();

    if (isect_tol <= 0.0) {
	isect_tol = SSI_DEFAULT_TOLERANCE;
    }
    if (overlap_tol < isect_tol) {
	overlap_tol = default_overlap_tolerance(isect_tol);
    }
    V_MAX(fitting_tol, isect_tol);

    check_domain(surfaceA_udomain, surfA->Domain(0), "surfaceA_udomain");
    check_domain(surfaceA_vdomain, surfA->Domain(1), "surfaceA_vdomain");
    check_domain(surfaceB_udomain, surfB->Domain(0), "surfaceB_udomain");
    check_domain(surfaceB_vdomain, surfB->Domain(1), "surfaceB_vdomain");

    /* First step: Initialize the first two Subsurface.
     * It's just like getting the root of the surface tree.
     */
    Subsurface *rootA = treeA;
    Subsurface *rootB = treeB;
    try {
	if (rootA == NULL) {
	    rootA = get_surface_root(surfA, surfaceA_udomain,
				     surfaceA_vdomain);
	}
	if (rootB == NULL) {
	    rootB = get_surface_root(surfB, surfaceB_udomain,
				     surfaceB_vdomain);
	}
    } catch (std::bad_alloc &e) {
	bu_log("%s", e.what());
	if (treeA == NULL) {
	    delete rootA;
	}
	return 0;
    }

    if (!rootA->Intersect(*rootB, isect_tol) ||
	separated_torus_surfaces(surfA, surfB, overlap_tol)) {
	if (treeA == NULL) {
	    delete rootA;
	}
	if (treeB == NULL) {
	    delete rootB;
	}
	return 0;
    }

    double isect_tolA =
	tolerance_2d_from_3d(isect_tol, rootA, surfA,
			     surfaceA_udomain, surfaceA_vdomain);

    double fitting_tolA = tolerance_2d_from_3d(fitting_tol,
					       rootA, surfA, surfaceA_udomain, surfaceA_vdomain);

    double isect_tolB =
	tolerance_2d_from_3d(isect_tol, rootB, surfB,
			     surfaceB_udomain, surfaceB_vdomain);

    double fitting_tolB = tolerance_2d_from_3d(fitting_tol,
					       rootB, surfB, surfaceB_udomain, surfaceB_vdomain);

    const bool full_domains = !surfaceA_udomain && !surfaceA_vdomain &&
	!surfaceB_udomain && !surfaceB_vdomain;
    if ((full_domains && (cylinder_plane_sections(surfA, surfB, x, isect_tol, PlaneExtent::Patch) ||
		parallel_extrusion_sections(surfA, surfB, x, isect_tol, ExtrusionQuery::General) ||
		shared_ruling_section(surfA, surfB, x, isect_tol) ||
		reflected_strip_section(surfA, surfB, x, isect_tol) ||
		crossing_conic_strips(surfA, surfB, x, isect_tol) ||
		elliptical_sections::sphere_extrusion(surfA, surfB, x, isect_tol) ||
		elliptical_sections::translated_profiles(surfA, surfB, x, isect_tol) ||
		elliptical_sections::taper_section(surfA, surfB, x, isect_tol) ||
		elliptical_sections::outward_meridians(surfA, surfB, x, isect_tol) ||
		elliptical_sections::mirrored(surfA, surfB, x, isect_tol) ||
		torus_sections::coaxial(surfA, surfB, x, overlap_tol) ||
		torus_sections::coaxial_conics(surfA, surfB, x, isect_tol) ||
		torus_sections::centered_sphere(surfA, surfB, x, isect_tol, overlap_tol) ||
		elliptical_sections::crossed_rings(surfA, surfB, x, isect_tol) ||
		elliptical_sections::ruled_torus(surfA, surfB, x, isect_tol, overlap_tol))) ||
	append_affine_planar_ssi_event(surfA, surfB, x, isect_tol, overlap_tol,
	    isect_tolA, isect_tolB, surfaceA_udomain, surfaceA_vdomain,
	    surfaceB_udomain, surfaceB_vdomain))
    {
	if (treeA == NULL) {
	    delete rootA;
	}
	if (treeB == NULL) {
	    delete rootB;
	}
	return x.Count() - original_count;
    }

    if (append_planar_ruled_ssi_event(surfA, surfB, x, isect_tol,
	    isect_tolA, isect_tolB, surfaceA_udomain, surfaceA_vdomain,
	    surfaceB_udomain, surfaceB_vdomain))
    {
	if (treeA == NULL) {
	    delete rootA;
	}
	if (treeB == NULL) {
	    delete rootB;
	}
	return x.Count() - original_count;
    }

    if (append_planar_revolution_ssi_event(surfA, surfB, x, isect_tol,
	    isect_tolA, isect_tolB, surfaceA_udomain, surfaceA_vdomain,
	    surfaceB_udomain, surfaceB_vdomain))
    {
	if (treeA == NULL) {
	    delete rootA;
	}
	if (treeB == NULL) {
	    delete rootB;
	}
	return x.Count() - original_count;
    }

    if (append_parallel_spheroid_revolution_ssi_events(surfA, surfB, x,
	    isect_tol, isect_tolA, isect_tolB, surfaceA_udomain,
	    surfaceA_vdomain, surfaceB_udomain, surfaceB_vdomain))
    {
	if (treeA == NULL) {
	    delete rootA;
	}
	if (treeB == NULL) {
	    delete rootB;
	}
	return x.Count() - original_count;
    }

    if (append_coaxial_cylinder_revolution_ssi_events(surfA, surfB, x,
	    isect_tol, isect_tolA, isect_tolB, surfaceA_udomain,
	    surfaceA_vdomain, surfaceB_udomain, surfaceB_vdomain))
    {
	if (treeA == NULL) {
	    delete rootA;
	}
	if (treeB == NULL) {
	    delete rootB;
	}
	return x.Count() - original_count;
    }

    if (append_parallel_axis_cone_cylinder_ssi_events(surfA, surfB, x,
	    isect_tol, isect_tolA, isect_tolB, surfaceA_udomain,
	    surfaceA_vdomain, surfaceB_udomain, surfaceB_vdomain))
    {
	if (treeA == NULL) {
	    delete rootA;
	}
	if (treeB == NULL) {
	    delete rootB;
	}
	return x.Count() - original_count;
    }

    if (append_coaxial_cone_revolution_ssi_events(surfA, surfB, x,
	    isect_tol, isect_tolA, isect_tolB, surfaceA_udomain,
	    surfaceA_vdomain, surfaceB_udomain, surfaceB_vdomain))
    {
	if (treeA == NULL) {
	    delete rootA;
	}
	if (treeB == NULL) {
	    delete rootB;
	}
	return x.Count() - original_count;
    }

    /* An affine planar patch is represented exactly by its two corner
     * triangles at every scale.  Keeping that patch intact while the other
     * surface is refined avoids multiplying every candidate by four without
     * improving either its bounding box or the eventual Newton seed.  This
     * matters in particular for small planar pipe caps tested against long,
     * narrow ruled pipe surfaces. */
    AffinePlanarSurface affine_mapping;
    const bool affine_planar_A = affine_planar_surface_mapping(
	rootA->m_surf, affine_mapping);
    const bool affine_planar_B = affine_planar_surface_mapping(
	rootB->m_surf, affine_mapping);
    const int shallow_revolution_direction_A =
	nearly_linear_revolution_profile_direction(rootA->m_surf, isect_tol);
    const int shallow_revolution_direction_B =
	nearly_linear_revolution_profile_direction(rootB->m_surf, isect_tol);
    int coaxial_profile_direction_A = -1;
    int coaxial_profile_direction_B = -1;
    ON_Line coaxial_axis;
    const bool coaxial_revolution_pair =
	coaxial_revolution_refinement_directions(rootA->m_surf, rootB->m_surf,
	    isect_tol, coaxial_profile_direction_A,
	    coaxial_profile_direction_B, coaxial_axis);
    int parallel_profile_direction_A = -1;
    int parallel_profile_direction_B = -1;
    ON_Line parallel_axis_A;
    ON_Line parallel_axis_B;
    const bool parallel_revolution_pair = !coaxial_revolution_pair &&
	parallel_revolution_refinement_directions(rootA->m_surf,
	    rootB->m_surf, isect_tol, parallel_profile_direction_A,
	    parallel_profile_direction_B, parallel_axis_A, parallel_axis_B);

    ON_3dPointArray curvept, tmp_curvept;
    ON_2dPointArray curve_uvA, curve_uvB, tmp_curve_uvA, tmp_curve_uvB;

    ON_SimpleArray<OverlapSegment *> overlaps;
    ON_ClassArray<ON_SSX_EVENT> csx_events;
    const auto return_budget_exceeded = [&]() {
	for (int overlap_index = 0;
	     overlap_index < overlaps.Count(); ++overlap_index)
	{
	    delete overlaps[overlap_index];
	    overlaps[overlap_index] = NULL;
	}
	x.SetCount(original_count);
	if (treeA == NULL) {
	    delete rootA;
	}
	if (treeB == NULL) {
	    delete rootB;
	}
	return budget_scope.BudgetExceededResult();
    };

    if (coaxial_revolution_pair) {
	bool profiles_disjoint = false;
	const bool profiles_classified =
	    coaxial_revolution_profiles_are_disjoint(rootA->m_surf,
		rootB->m_surf, coaxial_axis, isect_tol,
		profiles_disjoint);
	if (budget_scope.IsBudgetExceeded()) {
	    return return_budget_exceeded();
	}
	if (profiles_classified && profiles_disjoint) {
	    if (treeA == NULL) {
		delete rootA;
	    }
	    if (treeB == NULL) {
		delete rootB;
	    }
	    return 0;
	}
    }

    find_overlap_boundary_curves(overlaps, csx_events, tmp_curvept, tmp_curve_uvA,
				 tmp_curve_uvB, surfA, surfB, treeA, treeB, isect_tol, isect_tolA,
				 isect_tolB, overlap_tol);

    split_overlaps_at_intersections(overlaps, surfA, surfB, treeA, treeB,
				    isect_tol, isect_tolA, isect_tolB);
    if (budget_scope.IsBudgetExceeded()) {
	return return_budget_exceeded();
    }

    // add csx_events
    for (int i = 0; i < csx_events.Count(); ++i) {
	x.Append(csx_events[i]);

	// set the curves to NULL so they aren't deleted by destructor
	csx_events[i].m_curve3d = NULL;
	csx_events[i].m_curveA = NULL;
	csx_events[i].m_curveB = NULL;
    }

    // find the neighbors for every overlap segment
    ON_SimpleArray<bool> start_linked(overlaps.Count()), end_linked(overlaps.Count());
    for (int i = 0; i < overlaps.Count(); i++) {
	start_linked[i] = end_linked[i] = false;
    }
    for (int i = 0; i < overlaps.Count(); i++) {
	if (!is_valid_overlap(overlaps[i])) {
	    continue;
	}

	if (overlaps[i]->m_curve3d->IsClosed() && overlaps[i]->m_curveA->IsClosed() && overlaps[i]->m_curveB->IsClosed()) {
	    start_linked[i] = end_linked[i] = true;
	}

	for (int j = i + 1; j < overlaps.Count(); j++) {
	    if (!is_valid_overlap(overlaps[j])) {
		continue;
	    }

	    // check whether the start and end points are linked to
	    // another curve
#define OVERLAPS_LINKED(from, to) \
	    overlaps[i]->m_curve3d->PointAt##from().DistanceTo(overlaps[j]->m_curve3d->PointAt##to()) < isect_tol && \
		overlaps[i]->m_curveA->PointAt##from().DistanceTo(overlaps[j]->m_curveA->PointAt##to()) < isect_tolA && \
		overlaps[i]->m_curveB->PointAt##from().DistanceTo(overlaps[j]->m_curveB->PointAt##to()) < isect_tolB

	    if (OVERLAPS_LINKED(Start, End)) {
		start_linked[i] = end_linked[j] = true;
	    } else if (OVERLAPS_LINKED(End, Start)) {
		start_linked[j] = end_linked[i] = true;
	    } else if (OVERLAPS_LINKED(Start, Start)) {
		start_linked[i] = start_linked[j] = true;
	    } else if (OVERLAPS_LINKED(End, End)) {
		end_linked[i] = end_linked[j] = true;
	    }
	}
    }

    for (int i = 0; i < overlaps.Count(); i++) {
	if (!is_valid_overlap(overlaps[i])) {
	    continue;
	}
	if (!start_linked[i] || !end_linked[i]) {
	    if (surfA->IsPlanar() && surfB->IsPlanar()) {
		ON_SSX_EVENT event;

		int ret = set_ssx_event_from_curves(event,
						    overlaps[i]->m_curve3d, overlaps[i]->m_curveA,
						    overlaps[i]->m_curveB, surfA, surfB);

		if (ret != 0) {
		    bu_log("warning: reverse failed. The direction of %d "
			   "might be wrong.\n", x.Count() - original_count);
		}

		x.Append(event);

		// set the curves to NULL so they aren't deleted by
		// ~ON_SSX_EVENT()
		event.m_curve3d = event.m_curveA = event.m_curveB = NULL;
	    } else {
		delete overlaps[i];
	    }
	    overlaps[i] = NULL;
	}
    }

    // create overlap events
    ON_ClassArray<Overlapevent> overlap_events;
    for (int i = 0; i < overlaps.Count(); i++) {
	if (!is_valid_overlap(overlaps[i])) {
	    continue;
	}

	for (int j = 0; j <= overlaps.Count(); j++) {
	    if (overlaps[i]->m_curve3d->IsClosed() &&
		overlaps[i]->m_curveA->IsClosed()  &&
		overlaps[i]->m_curveB->IsClosed())
	    {
		// i-th curve is a closed loop, completely bounding an overlap region
		ON_SSX_EVENT event;
		event.m_curve3d = curve_fitting(overlaps[i]->m_curve3d, fitting_tol);
		event.m_curveA = curve_fitting(overlaps[i]->m_curveA, fitting_tolA);
		event.m_curveB = curve_fitting(overlaps[i]->m_curveB, fitting_tolB);
		event.m_type = ON_SSX_EVENT::ssx_overlap;

		// normalize the curves
		event.m_curve3d->SetDomain(ON_Interval(0.0, 1.0));
		event.m_curveA->SetDomain(ON_Interval(0.0, 1.0));
		event.m_curveB->SetDomain(ON_Interval(0.0, 1.0));

		x.Append(event);
		overlap_events.Append(Overlapevent(&x, x.Count() - 1));

		// Set the curves to NULL so they aren't deleted by
		// ~ON_SSX_EVENT() or ~ON_CurveArray().
		event.m_curve3d = event.m_curveA = event.m_curveB = NULL;
		overlaps[i]->SetCurvesToNull();

		delete overlaps[i];
		overlaps[i] = NULL;
		break;
	    }

	    if (j == overlaps.Count() || j == i || !is_valid_overlap(overlaps[j])) {
		continue;
	    }

	    // merge the curves that link together
	    if (OVERLAPS_LINKED(Start, End)) {
		overlaps[i]->m_curve3d = link_curves(overlaps[j]->m_curve3d, overlaps[i]->m_curve3d);
		overlaps[i]->m_curveA = link_curves(overlaps[j]->m_curveA, overlaps[i]->m_curveA);
		overlaps[i]->m_curveB = link_curves(overlaps[j]->m_curveB, overlaps[i]->m_curveB);
	    } else if (OVERLAPS_LINKED(End, Start)) {
		overlaps[i]->m_curve3d = link_curves(overlaps[i]->m_curve3d, overlaps[j]->m_curve3d);
		overlaps[i]->m_curveA = link_curves(overlaps[i]->m_curveA, overlaps[j]->m_curveA);
		overlaps[i]->m_curveB = link_curves(overlaps[i]->m_curveB, overlaps[j]->m_curveB);
	    } else if (OVERLAPS_LINKED(Start, Start)) {
		if (overlaps[i]->m_curve3d->Reverse() && overlaps[i]->m_curveA->Reverse() && overlaps[i]->m_curveB->Reverse()) {
		    overlaps[i]->m_curve3d = link_curves(overlaps[i]->m_curve3d, overlaps[j]->m_curve3d);
		    overlaps[i]->m_curveA = link_curves(overlaps[i]->m_curveA, overlaps[j]->m_curveA);
		    overlaps[i]->m_curveB = link_curves(overlaps[i]->m_curveB, overlaps[j]->m_curveB);
		}
	    } else if (OVERLAPS_LINKED(End, End)) {
		if (overlaps[j]->m_curve3d->Reverse() && overlaps[j]->m_curveA->Reverse() && overlaps[j]->m_curveB->Reverse()) {
		    overlaps[i]->m_curve3d = link_curves(overlaps[i]->m_curve3d, overlaps[j]->m_curve3d);
		    overlaps[i]->m_curveA = link_curves(overlaps[i]->m_curveA, overlaps[j]->m_curveA);
		    overlaps[i]->m_curveB = link_curves(overlaps[i]->m_curveB, overlaps[j]->m_curveB);
		}
	    }
	    if (!is_valid_overlap(overlaps[j])) {
		delete overlaps[j];
		overlaps[j] = NULL;
	    }
	    fill_gap_if_closed(overlaps[i]->m_curve3d, isect_tol);
	    fill_gap_if_closed(overlaps[i]->m_curveA, isect_tolA);
	    fill_gap_if_closed(overlaps[i]->m_curveB, isect_tolB);
	}
    }

    for (int i = 0; i < overlap_events.Count(); ++i) {
	ON_SSX_EVENT &event = overlap_events[i].Event();
	// The overlap region should be to the LEFT of that *m_curveA*.
	// (see opennurbs/opennurbs_x.h)

	// find a point with a single tangent
	double start_t = event.m_curveA->Domain().Mid();
	if (!event.m_curveA->IsContinuous(ON::continuity::G1_continuous, start_t)) {
	    // if mid point doesn't work, try a couple other points
	    // TODO: what happens if none of them work?
	    start_t = event.m_curveA->Domain().NormalizedParameterAt(1.0 / 3.0);
	    if (!event.m_curveA->IsContinuous(ON::continuity::G1_continuous, start_t)) {
		start_t = event.m_curveA->Domain().NormalizedParameterAt(2.0 / 3.0);
	    }
	}

	ON_3dPoint start_ptA = event.m_curveA->PointAt(start_t);
	ON_3dVector normA = ON_CrossProduct(ON_3dVector::ZAxis,
					    event.m_curveA->TangentAt(start_t));
	double line_len = 1.0 + event.m_curveA->BoundingBox().Diagonal().Length();

	// get a line that should be extending left, through the loop
	ON_3dPoint left_ptA = start_ptA + normA * line_len;
	ON_LineCurve inside_lineA(start_ptA, left_ptA);

	// get a line that should be extending right, away from the loop
	ON_3dPoint right_ptA = start_ptA - normA * line_len;
	ON_LineCurve outside_lineA(start_ptA, right_ptA);

	// outside line should intersect at start only
	// inside line should intersect at start and exit
	// otherwise we've got them backwards
	// TODO: seems like this should really be an even/odd test
	ON_SimpleArray<ON_X_EVENT> inside_events, outside_events;
	ON_Intersect(&inside_lineA, event.m_curveA, inside_events, isect_tol);
	ON_Intersect(&outside_lineA, event.m_curveA, outside_events, isect_tol);
	std::vector<double> line_t;
	if (inside_events.Count() != 2 && outside_events.Count() == 2) {
	    // the direction of the curve should be opposite
	    event.m_curve3d->Reverse();
	    event.m_curveA->Reverse();
	    event.m_curveB->Reverse();
	    inside_lineA = outside_lineA;
	    line_t.push_back(outside_events[0].m_a[0]);
	    line_t.push_back(outside_events[1].m_a[0]);
	} else if (inside_events.Count() == 2 && outside_events.Count() != 2) {
	    line_t.push_back(inside_events[0].m_a[0]);
	    line_t.push_back(inside_events[1].m_a[0]);
	} else {
	    bu_log("error: Cannot determine the correct direction of overlap event %d\n", i);
	    continue;
	}

	// need to reverse inner loops to indicate overlap is outside
	// the closed region
	for (int j = 0; j < overlap_events.Count(); j++) {
	    // any curves that intersect the line crossing through the
	    // loop may be inside the loop
	    // FIXME: What about curves inside the loop that the line
	    //        happens to miss?
	    if (i == j) {
		continue;
	    }
	    ON_SimpleArray<ON_X_EVENT> x_event;
	    ON_Intersect(&inside_lineA, overlap_events[j].Event().m_curveA, x_event, isect_tol);
	    for (int k = 0; k < x_event.Count(); k++) {
		line_t.push_back(x_event[k].m_a[0]);
	    }
	}

	// normalize all params in line_t
	for (size_t j = 0; j < line_t.size(); j++) {
	    line_t[j] = inside_lineA.Domain().NormalizedParameterAt(line_t[j]);
	}

	std::sort(line_t.begin(), line_t.end());
	if (!ON_NearZero(line_t[0])) {
	    bu_log("Error: param 0 is not in line_t!\n");
	    continue;
	}

	// get a test point inside the region
	ON_3dPoint test_pt2d = inside_lineA.PointAt(line_t[1] * 0.5);
	ON_3dPoint test_pt = surfA->PointAt(test_pt2d.x, test_pt2d.y);
	ON_ClassArray<ON_PX_EVENT> px_event;
	if (!ON_Intersect(test_pt, *surfB, px_event, overlap_tol, 0, 0, treeB)) {
	    // the test point is not overlapped
	    event.m_curve3d->Reverse();
	    event.m_curveA->Reverse();
	    event.m_curveB->Reverse();
	    overlap_events[i].m_type = Overlapevent::inner;
	} else {
	    // the test point inside that region is an overlap point
	    overlap_events[i].m_type = Overlapevent::outer;
	}
    }

    // find the inner events inside each outer event
    for (int i = 0; i < overlap_events.Count(); i++) {
	for (int j = 0; j < overlap_events.Count(); j++) {
	    if (i == j || overlap_events[i].m_type != Overlapevent::outer || overlap_events[j].m_type != Overlapevent::inner) {
		continue;
	    }
	    if (overlap_events[i].IsCurveCompletelyIn(overlap_events[j].Event().m_curve3d)) {
		overlap_events[i].m_inside.push_back(j);
	    }
	}
    }

    if (DEBUG_BREP_INTERSECT) {
	bu_log("%d overlaps.\n", overlaps.Count());
	bu_log("%d overlap events.\n", overlap_events.Count());
    }

    if (surfA->IsPlanar() && surfB->IsPlanar() && overlaps.Count()) {
	if (budget_scope.IsBudgetExceeded()) {
	    return return_budget_exceeded();
	}
	return x.Count() - original_count;
    }

    /* Second step: calculate the intersection of the bounding boxes.
     * Only the children of intersecting b-box pairs need to be considered.
     * The children will be generated only when they are needed, using the
     * method of splitting a NURBS surface.
     * So finally only a small subset of the surface tree is created.
     */
    typedef std::vector<SSIRefinementCandidate> NodePairs;
    NodePairs candidates, next_candidates;
    std::vector<std::unique_ptr<Subsurface> > directional_refinement_nodes;
    std::map<std::pair<Subsurface *, int>,
	std::pair<Subsurface *, Subsurface *> > directional_split_cache;
    if (!budget_scope.ConsumeCandidatePair()) {
	return return_budget_exceeded();
    }
    candidates.push_back(SSIRefinementCandidate(rootA, rootB));
    size_t candidate_pair_count = candidates.size();
    const RefinementTrace trace{candidate_pair_count, &DebugPlot::ssi_candidates};

    /* The previous simultaneous refinement performed MAX_SSI_DEPTH + 1
     * splits on each surface.  Preserve that per-surface resolution, but
     * split only one side of a candidate at a time.  Testing the resulting
     * children before splitting the other side prunes spatially irrelevant
     * combinations instead of eagerly multiplying every pair by sixteen. */
    const unsigned int standard_refinement_depth = MAX_SSI_DEPTH + 1;
    /* For coaxial surfaces of revolution, first localize intersections in
     * each meridian profile and then refine their sweep directions.  A
     * directional split at each stage reaches the same final resolution as
     * a quadtree split without multiplying two rotationally symmetric
     * parameter grids before their relevant profile bands are known. */
    const bool staged_coaxial_refinement =
	coaxial_revolution_pair && overlap_events.Count() == 0;
    /* Parallel but offset revolutions lose their most useful spatial
     * separation when both parameter directions are split at once.  First
     * localize their meridian profiles, then refine their angular sectors.
     * This reaches the same per-direction depth as quadtree refinement while
     * allowing profile separation to reject irrelevant radial bands early. */
    const bool staged_parallel_revolution_refinement =
	parallel_revolution_pair && overlap_events.Count() == 0;
    const bool staged_directional_refinement = staged_coaxial_refinement ||
	staged_parallel_revolution_refinement;
    const unsigned int staged_initial_refinement_depth =
	standard_refinement_depth;
    const unsigned int maximum_refinement_depth =
	staged_directional_refinement ?
	    staged_initial_refinement_depth + standard_refinement_depth :
	    standard_refinement_depth;
    const unsigned int maximum_refinement_rounds =
	2 * maximum_refinement_depth;
    /* Coplanar overlap loops need samples from both parameter domains.
     * Preserve an affine patch only for ordinary, non-overlap SSI. */
    const bool preserve_affine_planar_A =
	affine_planar_A && overlap_events.Count() == 0;
    const bool preserve_affine_planar_B =
	affine_planar_B && overlap_events.Count() == 0;
    const auto staged_split_direction = [&](bool refine_A,
	bool initial_stage) {
	if (staged_coaxial_refinement) {
	    const int profile_direction = refine_A ?
		coaxial_profile_direction_A : coaxial_profile_direction_B;
	    return initial_stage ? profile_direction : 1 - profile_direction;
	}
	if (staged_parallel_revolution_refinement) {
	    const int profile_direction = refine_A ?
		parallel_profile_direction_A : parallel_profile_direction_B;
	    return initial_stage ? profile_direction : 1 - profile_direction;
	}
	return refine_A ? shallow_revolution_direction_A :
	    shallow_revolution_direction_B;
    };
    for (unsigned int refinement_round = 0;
	 refinement_round < maximum_refinement_rounds && !candidates.empty();
	 ++refinement_round)
    {
	next_candidates.clear();
	for (NodePairs::iterator i = candidates.begin(); i != candidates.end();
	     ++i)
	{
	    // If the Subsurface from either surfA or surfB (we're
	    // checking surfA in this case) is completely inside an
	    // overlap region, then we know that there is no
	    // (non-overlap) intersection between this pair of
	    // Subsurfaces, and thus no point in subdividing them
	    // further.
	    if (is_subsurfaceA_completely_inside_overlap(overlap_events,
		    i->surfaceA, isect_tolA))
	    {
		continue;
	    }

	    const bool directional_initial_stage = staged_directional_refinement &&
		(i->depthA < staged_initial_refinement_depth ||
		 i->depthB < staged_initial_refinement_depth);
	    const unsigned int refinement_limit = directional_initial_stage ?
		staged_initial_refinement_depth : maximum_refinement_depth;
	    bool can_refine_A = !preserve_affine_planar_A &&
		i->depthA < refinement_limit;
	    bool can_refine_B = !preserve_affine_planar_B &&
		i->depthB < refinement_limit;
	    if (!can_refine_A && !can_refine_B) {
		next_candidates.push_back(*i);
		continue;
	    }

	    bool refine_A = refine_first_ssi_surface(*i, can_refine_A,
		can_refine_B);
	    int first_direction = staged_split_direction(refine_A,
		directional_initial_stage);
	    if (first_direction < 0)
		first_direction = physical_strip_split_direction(
		    (refine_A ? i->surfaceA : i->surfaceB)->m_surf, isect_tol);
	    std::vector<Subsurface *> parts = first_direction >= 0 ?
		subdivide_subsurface_direction(
		    refine_A ? i->surfaceA : i->surfaceB, first_direction,
		    directional_refinement_nodes, directional_split_cache) :
		subdivide_subsurface(refine_A ? i->surfaceA : i->surfaceB);
	    if (parts.size() == 1 &&
		parts[0] == (refine_A ? i->surfaceA : i->surfaceB))
	    {
		/* A failed surface split cannot gain resolution on later rounds.
		 * Retire that side and, when possible, refine the other one. */
		if (refine_A) {
		    i->depthA = refinement_limit;
		    can_refine_A = false;
		} else {
		    i->depthB = refinement_limit;
		    can_refine_B = false;
		}
		if (!can_refine_A && !can_refine_B) {
		    next_candidates.push_back(*i);
		    continue;
		}
		refine_A = can_refine_A;
		int second_direction = staged_split_direction(refine_A,
		    directional_initial_stage);
		if (second_direction < 0)
		    second_direction = physical_strip_split_direction(
			(refine_A ? i->surfaceA : i->surfaceB)->m_surf, isect_tol);
		parts = second_direction >= 0 ?
		    subdivide_subsurface_direction(
			refine_A ? i->surfaceA : i->surfaceB,
			second_direction, directional_refinement_nodes,
			directional_split_cache) :
		    subdivide_subsurface(refine_A ? i->surfaceA : i->surfaceB);
		if (parts.size() == 1 &&
		    parts[0] == (refine_A ? i->surfaceA : i->surfaceB))
		{
		    if (refine_A)
			i->depthA = refinement_limit;
		    else
			i->depthB = refinement_limit;
		    next_candidates.push_back(*i);
		    continue;
		}
	    }
	    const unsigned int child_depthA = i->depthA + (refine_A ? 1 : 0);
	    const unsigned int child_depthB = i->depthB + (refine_A ? 0 : 1);
	    for (size_t part_index = 0; part_index < parts.size(); ++part_index) {
		Subsurface *partA = refine_A ? parts[part_index] : i->surfaceA;
		Subsurface *partB = refine_A ? i->surfaceB : parts[part_index];
	if (partB->Intersect(*partA, isect_tol) &&
	    (!staged_coaxial_refinement ||
	     coaxial_subsurface_profiles_may_intersect(partA, partB,
		 coaxial_axis, isect_tol)) &&
	    (!staged_parallel_revolution_refinement ||
	     parallel_revolution_subsurface_profiles_may_intersect(partA,
		 partB, parallel_axis_A, parallel_axis_B, isect_tol)) &&
	    brep_surface_control_hulls_may_intersect(partA->m_surf, partB->m_surf, isect_tol))
		{
		    if (candidate_pair_count >= MAX_SSI_CANDIDATE_PAIRS ||
			!budget_scope.ConsumeCandidatePair())
		    {
			bu_log("SSI refinement work limit reached in round %u "
			    "with %zu active and %zu admitted candidates "
			    "(depths %u/%u, spans %.17g/%.17g).\n",
			    refinement_round, candidates.size(),
			    candidate_pair_count, i->depthA, i->depthB,
			    subsurface_physical_span(i->surfaceA),
			    subsurface_physical_span(i->surfaceB));
			return return_budget_exceeded();
		    }
		    ++candidate_pair_count;
		    next_candidates.push_back(SSIRefinementCandidate(partA, partB,
			child_depthA, child_depthB));
		}
	    }
	}
	candidates = next_candidates;
    }
    if (DEBUG_BREP_INTERSECT) {
	bu_log("We get %zu intersection bounding boxes.\n", candidates.size());
    }

    // Two independently clipped fits to the same ruled surfaces can
    // each spend half of the allowed chord error.
    const auto ruled = [](const ON_Surface &surf) {
	return (surf.Degree(0) == 1) != (surf.Degree(1) == 1);
    };
    const double chord_tol = ruled(*surfA) && ruled(*surfB) ? 0.5 * isect_tol : isect_tol;

    /* Third step: get the intersection points using triangular approximation,
     * and then Newton iterations.
     */
    for (NodePairs::iterator i = candidates.begin(); i != candidates.end();
	 ++i)
    {
	// We have arrived at the bottom of the trees.
	// Get an estimate of the intersection point lying on the intersection curve.

	// Get the corners of each surface sub-patch inside the bounding-box.
	ON_BoundingBox box_intersect;
	i->surfaceA->Intersect(*(i->surfaceB), isect_tol, &box_intersect);

	/* We approximate each surface sub-patch inside the bounding-box with two
	 * triangles that share an edge.
	 * The intersection of the surface sub-patches is approximated as the
	 * intersection of triangles.
	 */
	std::pair<Triangle, Triangle> trianglesA =
	    get_subsurface_triangles(i->surfaceA, surfA);
	std::pair<Triangle, Triangle> trianglesB =
	    get_subsurface_triangles(i->surfaceB, surfB);

	// calculate the intersection centers' uv coordinates
	int num_intersects = 0;
	ON_3dPoint average(0.0, 0.0, 0.0);
	ON_2dPoint avg_uvA(0.0, 0.0), avg_uvB(0.0, 0.0);
	for (int j = 0; j < 2; ++j) {
	    const Triangle &triA = j ? trianglesA.second : trianglesA.first;

	    for (int k = 0; k < 2; ++k) {
		const Triangle &triB = k ? trianglesB.second : trianglesB.first;

		ON_3dPoint intersection_center;
		if (triangle_intersection(triA, triB, intersection_center)) {
		    ON_3dPoint bcA = triA.BarycentricCoordinate(intersection_center);
		    ON_3dPoint bcB = triB.BarycentricCoordinate(intersection_center);
		    ON_2dPoint uvA = barycentric_to_uv(bcA, triA);
		    ON_2dPoint uvB = barycentric_to_uv(bcB, triB);
		    average += intersection_center;
		    avg_uvA += uvA;
		    avg_uvB += uvB;
		    ++num_intersects;
		}
	    }
	}

	// The centroid of these intersection centers is the
	// intersection point we want.
	if (num_intersects) {
	    average /= num_intersects;
	    avg_uvA /= num_intersects;
	    avg_uvB /= num_intersects;
	    if (box_intersect.IsPointIn(average)) {
		// use Newton iterations to get an accurate intersection
		if (refine_ssi_seed(avg_uvA, avg_uvB, surfA, surfB,
			*i->surfaceA, *i->surfaceB, isect_tol)) {
		    average = surfA->PointAt(avg_uvA.x, avg_uvA.y);
		    tmp_curvept.Append(average);
		    tmp_curve_uvA.Append(avg_uvA);
		    tmp_curve_uvB.Append(avg_uvB);
		}
	    }
	}
    }

    add_points_to_closed_seams(surfA, surfB, tmp_curvept, tmp_curve_uvA, tmp_curve_uvB);

    // get just the unique, non-overlap intersection points
    for (int i = 0; i < tmp_curvept.Count(); i++) {
	if (ssi_unresolved_rim_sample(*surfA, tmp_curve_uvA[i],
		*surfB, tmp_curve_uvB[i], isect_tol) ||
	    ssi_unresolved_rim_sample(*surfB, tmp_curve_uvB[i],
		*surfA, tmp_curve_uvA[i], isect_tol))
	    continue;
	bool unique_pt = true;
	for (int j = 0; j < curvept.Count(); j++) {
	    if (tmp_curvept[i].DistanceTo(curvept[j]) < isect_tol &&
		tmp_curve_uvA[i].DistanceTo(curve_uvA[j]) < isect_tolA &&
		tmp_curve_uvB[i].DistanceTo(curve_uvB[j]) < isect_tolB)
	    {
		unique_pt = false;
		break;
	    }
	}
	if (unique_pt) {
	    if (!is_uvA_completely_inside_overlap(overlap_events, tmp_curve_uvA[i])) {
		curvept.Append(tmp_curvept[i]);
		curve_uvA.Append(tmp_curve_uvA[i]);
		curve_uvB.Append(tmp_curve_uvB[i]);
	    }
	}
    }
    if (DEBUG_BREP_INTERSECT) {
	bu_log("%d points on the intersection curves.\n", curvept.Count());
    }

    if (!curvept.Count()) {
    if (budget_scope.IsBudgetExceeded()) {
	return return_budget_exceeded();
    }
    if (treeA == NULL) {
	    delete rootA;
	}
	if (treeB == NULL) {
	    delete rootB;
	}

	// should not return 0 as there might be overlap events
	return x.Count() - original_count;
    }

    // Fourth step: Fit the points in curvept into NURBS curves.
    // Here we use polyline approximation.
    // TODO: Find a better fitting algorithm unless this is good enough.
    // Time complexity: O(n^2*log(n)), really slow when n is large.
    // (n is the number of points generated above)

    // need to automatically generate a threshold
    // TODO: need more tests to find a better threshold
    double max_dist = std::min(rootA->m_surf->BoundingBox().Diagonal().Length(), rootB->m_surf->BoundingBox().Diagonal().Length()) * 0.1;

    double max_dist_uA = surfA->Domain(0).Length() * 0.05;
    double max_dist_vA = surfA->Domain(1).Length() * 0.05;
    double max_dist_uB = surfB->Domain(0).Length() * 0.05;
    double max_dist_vB = surfB->Domain(1).Length() * 0.05;
    if (DEBUG_BREP_INTERSECT) {
	bu_log("max_dist: %f\n", max_dist);
	bu_log("max_dist_uA: %f\n", max_dist_uA);
	bu_log("max_dist_vA: %f\n", max_dist_vA);
	bu_log("max_dist_uB: %f\n", max_dist_uB);
	bu_log("max_dist_vB: %f\n", max_dist_vB);
    }

    // Relax only the spanning coordinate during initial linking.  Keep
    // the model and peer UV bounds, and the original seam and loop tests.
    std::vector<int> span_uA, span_vA, span_uB, span_vB;
    if (affine_planar_A) {
	span_uA = ssi_planar_crossings(*surfA, curve_uvA, *surfB, curve_uvB, 0, max_dist_vA);
	span_vA = ssi_planar_crossings(*surfA, curve_uvA, *surfB, curve_uvB, 1, max_dist_uA);
    }
    if (affine_planar_B) {
	span_uB = ssi_planar_crossings(*surfB, curve_uvB, *surfA, curve_uvA, 0, max_dist_vB);
	span_vB = ssi_planar_crossings(*surfB, curve_uvB, *surfA, curve_uvA, 1, max_dist_uB);
    }

    std::vector<SSIPointPair> ptpairs;
    const auto add_pair = [&](int i, int j, bool use_spans, double nearest) {
	const double distance = curvept[i].DistanceTo(curvept[j]);
	if (!(distance < max_dist && distance - nearest <= isect_tol))
	    return max_dist;

	const auto neighbors = [i, j, use_spans](double gap, double bound, const std::vector<int> &span) {
	    return use_spans && !span.empty() ? span[i] == span[j] : gap < bound;
	};
	const double ua = std::fabs(curve_uvA[i].x - curve_uvA[j].x);
	const double va = std::fabs(curve_uvA[i].y - curve_uvA[j].y);
	const double ub = std::fabs(curve_uvB[i].x - curve_uvB[j].x);
	const double vb = std::fabs(curve_uvB[i].y - curve_uvB[j].y);
	if (!neighbors(ua, max_dist_uA, span_uA) || !neighbors(va, max_dist_vA, span_vA) ||
	    !neighbors(ub, max_dist_uB, span_uB) || !neighbors(vb, max_dist_vB, span_vB))
	    return max_dist;
	const double parameter_distance = ua + va + ub + vb;
	if (!std::isfinite(parameter_distance))
	    return max_dist;
	ptpairs.push_back({i, j, distance, parameter_distance});
	return distance;
    };
    for (int i = 0; i < curvept.Count(); ++i) {
	for (int j = i + 1; j < curvept.Count(); ++j)
	    add_pair(i, j, true, max_dist);
    }
    order_ssi_point_pairs(ptpairs, isect_tol);

    std::vector<ON_SimpleArray<int>*> polylines(curvept.Count());

    // Crossing the two oriented normals gives a consistent direction
    // along a regular section. Close branches can run in opposite
    // directions even when their samples are nearest in 3D and UV.
    std::vector<ON_3dVector> tangents(curvept.Count(), ON_3dVector::ZeroVector);
    for (int i = 0; i < curvept.Count(); ++i) {
	const ON_2dPoint &a = curve_uvA[i];
	const ON_2dPoint &b = curve_uvB[i];
	ON_3dVector normalA, normalB;
	if (surfA->EvNormal(a.x, a.y, normalA) &&
	    surfB->EvNormal(b.x, b.y, normalB) &&
	    !normalA.IsParallelTo(normalB, ANGLE_TOL)) {
	    tangents[i] = ON_CrossProduct(normalA, normalB);
	    tangents[i].Unitize();
	}
    }

    // polyline_of_terminal[i] = j means curvept[i] is a startpoint/endpoint of polylines[j]
    int *polyline_of_terminal = (int *)bu_malloc(curvept.Count() * sizeof(int), "int");

    // index of startpoints and endpoints of polylines[i]
    int *startpt = (int *)bu_malloc(curvept.Count() * sizeof(int), "int");
    int *endpt = (int *)bu_malloc(curvept.Count() * sizeof(int), "int");

    // initialize each polyline with only one point
    for (int i = 0; i < curvept.Count(); i++) {
	ON_SimpleArray<int> *single = new ON_SimpleArray<int>();
	single->Append(i);
	polylines[i] = single;
	polyline_of_terminal[i] = i;
	startpt[i] = i;
	endpt[i] = i;
    }

    const auto transverse = [&](int index) {
	return !tangents[index].IsZero();
    };

    // At a turn the tangents alone can point apart. Require the
    // proposed step to advance on one branch and retreat on the
    // other by more than the positional uncertainty. A tangency
    // has no reliable orientation and keeps the usual linking rules.
    const auto opposed = [&](int i, int j) {
	if (tangents[i] * tangents[j] >= 0.0)
	    return false;
	const ON_3dVector step = curvept[j] - curvept[i];
	const double start = step * tangents[i];
	const double end = step * tangents[j];
	return std::min(start, end) < -isect_tol && std::max(start, end) > isect_tol;
    };

    // merge polylines with distance less than max_dist
    for (size_t i = 0; i < ptpairs.size(); i++) {
	int terminal1 = ptpairs[i].indexA;
	int terminal2 = ptpairs[i].indexB;
	int poly1 = polyline_of_terminal[terminal1];
	int poly2 = polyline_of_terminal[terminal2];
	if (poly1 == -1 || poly2 == -1 || poly1 == poly2 ||
	    opposed(terminal1, terminal2)) {
	    continue;
	}
	// to merge poly2 into poly1, first start by making start/end points belong to poly1
	polyline_of_terminal[startpt[poly1]] = polyline_of_terminal[endpt[poly1]] = poly1;
	polyline_of_terminal[startpt[poly2]] = polyline_of_terminal[endpt[poly2]] = poly1;

	ON_SimpleArray<int> *line1 = polylines[poly1];
	ON_SimpleArray<int> *line2 = polylines[poly2];
	if (line1 != NULL && line2 != NULL) {
	    // Join the two polylines so that terminal1 and terminal2
	    // are adjacent in the new unionline, reflecting the
	    // spatial adjacency of the corresponding curve points.
	    ON_SimpleArray<int> *unionline = new ON_SimpleArray<int>();
	    bool start1 = (*line1)[0] == terminal1;
	    bool start2 = (*line2)[0] == terminal2;
	    if (start1) {
		if (start2) {
		    // line1: [terminal1, ..., end1]
		    // line2: [terminal2, ..., end2]
		    // unionline: [end1, ..., terminal1, terminal2, ..., end2]
		    line1->Reverse();
		    unionline->Append(line1->Count(), line1->Array());
		    unionline->Append(line2->Count(), line2->Array());
		    startpt[poly1] = endpt[poly1];
		    endpt[poly1] = endpt[poly2];
		} else {
		    // line1: [terminal1, ..., end1]
		    // line2: [start2, ..., terminal2]
		    // unionline: [start2, ..., terminal2, terminal1, ..., end1]
		    unionline->Append(line2->Count(), line2->Array());
		    unionline->Append(line1->Count(), line1->Array());
		    startpt[poly1] = startpt[poly2];
		    endpt[poly1] = endpt[poly1];
		}
	    } else {
		if (start2) {
		    // line1: [start1, ..., terminal1]
		    // line2: [terminal2, ..., end2]
		    // unionline: [start1, ..., terminal1, terminal2, ..., end2]
		    unionline->Append(line1->Count(), line1->Array());
		    unionline->Append(line2->Count(), line2->Array());
		    startpt[poly1] = startpt[poly1];
		    endpt[poly1] = endpt[poly2];
		} else {
		    // line1: [start1, ..., terminal1]
		    // line2: [start2, ..., terminal2]
		    // unionline: [start1, ..., terminal1, terminal2, ..., start2]
		    unionline->Append(line1->Count(), line1->Array());
		    line2->Reverse();
		    unionline->Append(line2->Count(), line2->Array());
		    startpt[poly1] = startpt[poly1];
		    endpt[poly1] = startpt[poly2];
		}
	    }
	    polylines[poly1] = unionline;
	    polylines[poly2] = NULL;

	    // If lineN has more than one point, then joining to
	    // terminalN has made it an interior point and it must be
	    // invalidated as a terminal.
	    if (line1->Count() >= 2) {
		polyline_of_terminal[terminal1] = -1;
	    }
	    if (line2->Count() >= 2) {
		polyline_of_terminal[terminal2] = -1;
	    }
	    delete line1;
	    delete line2;
	}
    }

    // A sample beyond a grazing exit can hide the crossing from the
    // linking pass. Resolve the actual ends before looking for neighbors.
    const auto beyond_rim = [&](int end, int rim, int interior) {
	return ssi_past_rim(*surfA, *surfB, curve_uvA[end], curve_uvB[end],
	    curve_uvA[rim], curve_uvB[rim], curve_uvA[interior], isect_tol) ||
	    ssi_past_rim(*surfB, *surfA, curve_uvB[end], curve_uvA[end],
		curve_uvB[rim], curve_uvA[rim], curve_uvB[interior], isect_tol);
    };
    for (auto *line : polylines) {
	if (!line || line->Count() < 3)
	    continue;
	ON_SimpleArray<int> &polyline = *line;
	const int last = polyline.Count() - 1;
	const auto trim_end = [&](int tip, int step) {
	    for (int i = tip + step; i > 0 && i < last; i += step) {
		const int rim = polyline[i];
		const int interior = polyline[i + step];
		if (!beyond_rim(polyline[tip], rim, interior))
		    continue;
		// Every intervening sample must independently recover this
		// crossing. A later one cannot discard this exact rim hit.
		for (int j = tip + step; j != i; j += step) {
		    if (!beyond_rim(polyline[j], rim, interior))
			return tip;
		}
		return i;
	    }
	    return tip;
	};
	const int first = trim_end(0, 1);
	const int end = trim_end(last, -1);
	if (first >= end || (first == 0 && end == last))
	    continue;
	if (first)
	    std::copy(polyline.Array() + first, polyline.Array() + end + 1, polyline.Array());
	polyline.SetCount(end - first + 1);
    }

    // Merging assigns each sample to only one polyline.  A second
    // polyline sharing that point may need a connecting segment.  Two
    // complete loops have no loose ends, even when their UV endpoints
    // lie on opposite sides of a periodic seam.
    const auto closed_in_model = [&curvept](const ON_SimpleArray<int> &line) {
	return line.Count() > 2 &&
	    curvept[line[0]].DistanceTo(curvept[line[line.Count() - 1]]) <=
		ON_ZERO_TOLERANCE;
    };
    const auto crosses_boundary = [&](int index) {
	const ON_2dPoint &a = curve_uvA[index];
	const ON_2dPoint &b = curve_uvB[index];
	return ssi_crosses_boundary(*rootA->m_surf, a, *rootB->m_surf, b) ||
	    ssi_crosses_boundary(*rootB->m_surf, b, *rootA->m_surf, a);
    };
    // A transverse crossing has just one neighbor in this chart.
    // Once connected, it cannot also extend to a nearby branch.
    const auto terminates = [&](const ON_SimpleArray<int> &line, int index) {
	return line.Count() > 1 && crosses_boundary(index) && transverse(index);
    };
    size_t num_curves = polylines.size();
    for (size_t i = 0; i < num_curves; i++) {
	if (!polylines[i]) {
	    continue;
	}
	for (size_t j = i + 1; j < num_curves; j++) {
	    if (!polylines[j]) {
		continue;
	    }
	    ON_SimpleArray<int> &polyline1 = *polylines[i];
	    ON_SimpleArray<int> &polyline2 = *polylines[j];

	    if (closed_in_model(polyline1) && closed_in_model(polyline2))
		continue;

	    // Only points within one tolerance of the shortest eligible
	    // separation can win. A later pair may narrow this interval.
	    ptpairs.clear();
	    double minimum = max_dist;
	    for (int k = 0; k < polyline1.Count(); ++k) {
		for (int m = 0; m < polyline2.Count(); ++m) {
		    minimum = std::min(minimum,
			add_pair(polyline1[k], polyline2[m], false, minimum));
		}
	    }
	    if (!ptpairs.empty()) {
		const auto last = std::partition(ptpairs.begin(), ptpairs.end(),
		    [minimum, isect_tol](const SSIPointPair &p) {
			return p.distance3d - minimum <= isect_tol;
		    });
		const SSIPointPair &pair = *std::min_element(ptpairs.begin(), last,
		    SSIPointPair::parameter_order);
		if (pair.distance3d > isect_tol &&
		    (terminates(polyline1, pair.indexA) || terminates(polyline2, pair.indexB) ||
		     opposed(pair.indexA, pair.indexB)))
		    continue;

		// Generate a seaming curve if there are currently no
		// intersections.
		// TODO: These curve-curve intersections are
		//       expensive. Is this really necessary?
		ON_3dPointArray uvA1, uvA2, uvB1, uvB2;
		for (int k = 0; k < polyline1.Count(); k++) {
		    uvA1.Append(curve_uvA[polyline1[k]]);
		    uvB1.Append(curve_uvB[polyline1[k]]);
		}
		for (int k = 0; k < polyline2.Count(); k++) {
		    uvA2.Append(curve_uvA[polyline2[k]]);
		    uvB2.Append(curve_uvB[polyline2[k]]);
		}
		ON_PolylineCurve curveA1(uvA1), curveA2(uvA2), curveB1(uvB1), curveB2(uvB2);
		ON_SimpleArray<ON_X_EVENT> x_event1, x_event2;
		if (ON_Intersect(&curveA1, &curveA2, x_event1, isect_tol) &&
		    ON_Intersect(&curveB1, &curveB2, x_event2, isect_tol)) {
		    continue;
		}

		// If the seaming curve is continuous to polylines[i]
		// or polylines[j], we can just merge the curve with
		// the polyline, otherwise we generate a new segment.
		if (!join_continuous_ppair_to_polyline(polylines[i], pair) &&
		    !join_continuous_ppair_to_polyline(polylines[j], pair))
		{
		    // Both samples are interior. At a transverse crossing
		    // the intersection has one local branch, so each sample
		    // already has both neighbors. Adding a chord would give
		    // each of them a spurious third edge.
		    if (transverse(pair.indexA) && transverse(pair.indexB))
			continue;
		    ON_SimpleArray<int> *seam = new ON_SimpleArray<int>;
		    seam->Append(pair.indexA);
		    seam->Append(pair.indexB);
		    polylines.push_back(seam);
		}
	    }
	}
    }

    // generate ON_Curves from the polylines
    std::vector<ON_Curve *>intersect3d, intersect_uvA, intersect_uvB;
    ON_SimpleArray<int> single_pts;
    for (size_t i = 0; i < polylines.size(); i++) {
	if (polylines[i] == NULL) {
	    continue;
	}
	bool is_seam = (i >= num_curves);

	ON_SimpleArray<int> &polyline = *polylines[i];
	int startpoint = polyline[0];
	int endpoint = polyline[polyline.Count() - 1];

	const double endpoint_distance =
	    curvept[startpoint].DistanceTo(curvept[endpoint]);
	// Distinct UV samples can describe a single model-space contact.
	// Keep the point for the existing point-on-curve check below.
	if (polyline.Count() == 1 ||
	    (polyline.Count() == 2 && endpoint_distance < isect_tol))
	{
	    single_pts.Append(startpoint);
	    delete polylines[i];
	    continue;
	}

	const auto sample = [&](int index) {
	    return SSIPolylineSample{curvept[index], curve_uvA[index], curve_uvB[index]};
	};
	const SSIPolylineSample start = sample(startpoint);
	SSIPolylineSample end = start;
	ON_3dPointArray points3d(polyline.Count()), pointsA(polyline.Count()),
	    pointsB(polyline.Count());
	const auto emit = [&](int last) {
	    if (points3d.Count() == 1) {
		single_pts.Append(last);
		return;
	    }
	    intersect3d.push_back(new ON_PolylineCurve(points3d));
	    intersect_uvA.push_back(ssi_parameter_curve(pointsA));
	    intersect_uvB.push_back(ssi_parameter_curve(pointsB));
	};
	const auto begin_piece = [&](const SSIPolylineSample &first) {
	    points3d.SetCount(0);
	    pointsA.SetCount(0);
	    pointsB.SetCount(0);
	    points3d.Append(first.point);
	    pointsA.Append(first.a);
	    pointsB.Append(first.b);
	};
	begin_piece(start);
	for (int j = 1; j < polyline.Count(); ++j) {
	    const SSIPolylineSample next = sample(polyline[j]);
	    if (!append_ssi_segment(end, next, *rootA, *rootB, chord_tol, isect_tol,
		    budget_scope, 0, points3d, pointsA, pointsB)) {
		emit(polyline[j - 1]);
		begin_piece(next);
	    }
	    end = next;
	}

	// Decide closure on the original samples.  Appending the first UV
	// point again on an already closed section changes its parameterization.
	// Refining a closing chord between distinct boundary crossings
	// can simply trace the same curved arc in reverse.
	if (!is_seam && polyline.Count() > 2 &&
	    endpoint_distance > ON_ZERO_TOLERANCE &&
	    endpoint_distance < max_dist &&
	    fabs(start.a.x - end.a.x) < max_dist_uA &&
	    fabs(start.a.y - end.a.y) < max_dist_vA &&
	    fabs(start.b.x - end.b.x) < max_dist_uB &&
	    fabs(start.b.y - end.b.y) < max_dist_vB &&
	    (endpoint_distance <= isect_tol ||
		(!crosses_boundary(startpoint) && !crosses_boundary(endpoint) &&
		 !opposed(startpoint, endpoint))))
	{
	    const ON_Line chord(start.point, end.point);
	    for (int j = 1; j < polyline.Count() - 1; ++j) {
		if (chord.MinimumDistanceTo(curvept[polyline[j]]) <= isect_tol)
		    continue;

		append_ssi_segment(end, start, *rootA, *rootB, chord_tol, isect_tol,
		    budget_scope, 0, points3d, pointsA, pointsB);
		break;
	    }
	}

	emit(endpoint);

	delete polylines[i];
    }

    if (DEBUG_BREP_INTERSECT) {
	bu_log("%zd curve segments and %d single points.\n", intersect3d.size(), single_pts.Count());
    }
    bu_free(polyline_of_terminal, "int");
    bu_free(startpt, "int");
    bu_free(endpt, "int");

    // generate transverse and tangent ON_SSX_EVENTs (overlap events
    // handled above)
    if (intersect3d.size() == intersect_uvA.size() && intersect3d.size() == intersect_uvB.size()) {
	for (size_t i = 0; i < intersect3d.size(); i++) {
	    ON_SSX_EVENT event;

	    int ret = set_ssx_event_from_curves(event, intersect3d[i],
		    intersect_uvA[i], intersect_uvB[i], surfA, surfB);

	    if (ret != 0) {
		bu_log("warning: reverse failed. The direction of %d might be "
			"wrong.\n", x.Count() - original_count);
	    }

	    x.Append(event);

	    // set the curves to NULL so they aren't deleted by
	    // ~ON_SSX_EVENT()
	    event.m_curve3d = event.m_curveA = event.m_curveB = NULL;
	}
    }

    for (int i = 0; i < single_pts.Count(); i++) {
	bool unique_pt = true;
	for (size_t j = 0; j < intersect3d.size(); ++j) {
	    ON_ClassArray<ON_PX_EVENT> px_event;
	    if (ON_Intersect(curvept[single_pts[i]], *intersect3d[j], px_event)) {
		unique_pt = false;
		break;
	    }
	}
	if (unique_pt) {
	    ON_SSX_EVENT event;
	    event.m_point3d = curvept[single_pts[i]];
	    event.m_pointA = curve_uvA[single_pts[i]];
	    event.m_pointB = curve_uvB[single_pts[i]];
	    // If the surfA and surfB normals are parallel, the
	    // intersection is considered tangent.
	    ON_3dVector normalA, normalB;
	    if (surfA->EvNormal(event.m_pointA.x, event.m_pointA.y, normalA) &&
		surfB->EvNormal(event.m_pointB.x, event.m_pointB.y, normalB) &&
		normalA.IsParallelTo(normalB))
	    {
		event.m_type = ON_SSX_EVENT::ssx_tangent_point;
	    } else {
		event.m_type = ON_SSX_EVENT::ssx_transverse_point;
	    }
	    x.Append(event);
	}
    }

	if (budget_scope.IsBudgetExceeded()) {
	    return return_budget_exceeded();
	}
	if (treeA == NULL) {
	delete rootA;
    }
    if (treeB == NULL) {
	delete rootB;
    }
    return x.Count() - original_count;
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
