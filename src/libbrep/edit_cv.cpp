/*                      E D I T _ C V . C P P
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
/** @file libbrep/edit_cv.cpp
 *
 * Manifold-preserving NURBS surface control-vertex translation.
 *
 * When a moved CV's B-spline knot support overlaps trims/edges shared with
 * neighboring faces, this module preserves closed-manifold validity using a
 * hybrid strategy:
 *   1. Sharp creases against rigid analytic neighbors (planes, cylinders,
 *      cones, spheres, tori) with corner valence <= 3 are re-intersected via
 *      SSI (ON_Intersect) and curve-surface corner intersection, preserving
 *      exact analytic neighbor geometry.
 *   2. Smooth/G1 seams, freeform NURBS neighbors, high-valence corners, and
 *      SSI fallbacks use coupled multi-surface regularized least-squares CV
 *      deformation with automatic local knot insertion to decouple moving
 *      trims from fixed opposite boundaries.
 *   3. All multi-face edits run transactionally on a cloned ON_Brep and roll
 *      back cleanly if topology would invert or collapse.
 */

#include "common.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <utility>
#include <vector>

#include "vmath.h"
#include "bn/tol.h"
#include "bu/log.h"
#include "brep/intersect.h"
#include "brep/pullback.h"

namespace {

static void
set_face_surface(ON_Brep &brep, ON_BrepFace &face, int new_si)
{
    face.m_si = new_si;
    face.SetProxySurface((new_si >= 0 && new_si < brep.m_S.Count()) ?
	    brep.m_S[new_si] : nullptr);
}

/* Replace a face's surface in-place when it is the sole owner of its m_S slot,
 * preserving m_S indices for callers holding an active surface selection. */
static bool
replace_face_surface(ON_Brep &brep, ON_BrepFace &face, std::unique_ptr<ON_Surface> new_srf)
{
    if (!new_srf)
	return false;
    const int old_si = face.m_si;
    int ref_cnt = 0;
    if (old_si >= 0 && old_si < brep.m_S.Count()) {
	for (int fi = 0; fi < brep.m_F.Count(); ++fi) {
	    if (brep.m_F[fi].m_face_index != -1 && brep.m_F[fi].m_si == old_si)
		++ref_cnt;
	}
    }
    if (ref_cnt == 1) {
	delete brep.m_S[old_si];
	brep.m_S[old_si] = new_srf.release();
	face.SetProxySurface(brep.m_S[old_si]);
	return true;
    }
    const int new_si = brep.AddSurface(new_srf.get());
    if (new_si < 0)
	return false;
    new_srf.release();
    set_face_surface(brep, face, new_si);
    return true;
}

static bool
translate_cv_raw(ON_NurbsSurface &ns, int i, int j, double dx, double dy, double dz)
{
    ON_3dPoint pt;
    if (!ns.GetCV(i, j, pt))
	return false;
    pt.x += dx;
    pt.y += dy;
    pt.z += dz;
    if (ns.IsRational()) {
	const double w = ns.Weight(i, j);
	return ns.SetCV(i, j, ON_4dPoint(pt.x * w, pt.y * w, pt.z * w, w));
    }
    return ns.SetCV(i, j, pt);
}

static void
refresh_brep_flags(ON_Brep &brep)
{
    brep.SetTrimBoundingBoxes(false);
    brep.SetTrimIsoFlags();
    brep.SetTolerancesBoxesAndFlags(true, true, false, false, true, true, true, false);
    for (int i = 0; i < brep.m_E.Count(); ++i) {
	if (brep.m_E[i].m_edge_index != -1 &&
		(!ON_IsValid(brep.m_E[i].m_tolerance) || brep.m_E[i].m_tolerance < 0.0))
	    brep.m_E[i].m_tolerance = BN_TOL_DIST;
    }
    for (int i = 0; i < brep.m_V.Count(); ++i) {
	if (brep.m_V[i].m_vertex_index != -1 &&
		(!ON_IsValid(brep.m_V[i].m_tolerance) || brep.m_V[i].m_tolerance < 0.0))
	    brep.m_V[i].m_tolerance = BN_TOL_DIST;
    }
    for (int i = 0; i < brep.m_T.Count(); ++i) {
	if (brep.m_T[i].m_trim_index != -1) {
	    if (!ON_IsValid(brep.m_T[i].m_tolerance[0]) || brep.m_T[i].m_tolerance[0] < 0.0)
		brep.m_T[i].m_tolerance[0] = BN_TOL_DIST;
	    if (!ON_IsValid(brep.m_T[i].m_tolerance[1]) || brep.m_T[i].m_tolerance[1] < 0.0)
		brep.m_T[i].m_tolerance[1] = BN_TOL_DIST;
	}
    }
}

/* Compute exact B-spline parameter support [u_lo, u_hi] x [v_lo, v_hi] of
 * control vertex (cv_i, cv_j).  OpenNURBS stores cv_count + order - 2 knots
 * with knot[k] corresponding to mathematical knot t_{k+1}. */
static void
cv_knot_support(const ON_NurbsSurface &ns, int cv_i, int cv_j,
	ON_Interval &u_sup, ON_Interval &v_sup)
{
    auto axis_support = [&](int dir, int idx) -> ON_Interval {
	const int ord = ns.Order(dir);
	const int cnt = ns.CVCount(dir);
	const double *knot = ns.Knot(dir);
	const int kmax = cnt + ord - 3;
	const int k0 = std::clamp(idx - 1, 0, kmax);
	const int k1 = std::clamp(idx + ord - 1, 0, kmax);
	return ON_Interval(knot[k0], knot[k1]);
    };
    u_sup = axis_support(0, cv_i);
    v_sup = axis_support(1, cv_j);
}

static bool
trim_overlaps_support(const ON_BrepTrim &trim, const ON_Interval &u_sup,
	const ON_Interval &v_sup)
{
    if (!trim.ProxyCurve())
	return false;
    const ON_BoundingBox &pb = trim.m_pbox;
    if (!pb.IsValid())
	return true;
    const double eps = 1.0e-7;
    if (pb.m_max.x < u_sup.Min() - eps || pb.m_min.x > u_sup.Max() + eps)
	return false;
    if (pb.m_max.y < v_sup.Min() - eps || pb.m_min.y > v_sup.Max() + eps)
	return false;
    return true;
}

/* Dense symmetric positive-definite LDL^T solver for K x K normal equations
 * with 3 right-hand-side columns (x, y, z). */
static bool
ldlt_solve_3(int K, const std::vector<double> &A_in,
	const std::vector<double> &B_in, std::vector<double> &X_out)
{
    if (K <= 0)
	return false;
    std::vector<double> L(static_cast<size_t>(K * K), 0.0);
    std::vector<double> D(static_cast<size_t>(K), 0.0);

    for (int i = 0; i < K; ++i) {
	double sum = A_in[static_cast<size_t>(i * K + i)];
	for (int k = 0; k < i; ++k) {
	    const double lik = L[static_cast<size_t>(i * K + k)];
	    sum -= lik * lik * D[static_cast<size_t>(k)];
	}
	if (sum <= 1.0e-18 || !std::isfinite(sum))
	    return false;
	D[static_cast<size_t>(i)] = sum;
	L[static_cast<size_t>(i * K + i)] = 1.0;

	for (int j = i + 1; j < K; ++j) {
	    double s = A_in[static_cast<size_t>(j * K + i)];
	    for (int k = 0; k < i; ++k)
		s -= L[static_cast<size_t>(j * K + k)] *
		     L[static_cast<size_t>(i * K + k)] * D[static_cast<size_t>(k)];
	    L[static_cast<size_t>(j * K + i)] = s / D[static_cast<size_t>(i)];
	}
    }

    X_out.assign(static_cast<size_t>(K * 3), 0.0);
    std::vector<double> y(static_cast<size_t>(K), 0.0);
    for (int col = 0; col < 3; ++col) {
	for (int i = 0; i < K; ++i) {
	    double s = B_in[static_cast<size_t>(i * 3 + col)];
	    for (int k = 0; k < i; ++k)
		s -= L[static_cast<size_t>(i * K + k)] * y[static_cast<size_t>(k)];
	    y[static_cast<size_t>(i)] = s;
	}
	for (int i = 0; i < K; ++i)
	    y[static_cast<size_t>(i)] /= D[static_cast<size_t>(i)];
	for (int i = K - 1; i >= 0; --i) {
	    double s = y[static_cast<size_t>(i)];
	    for (int k = i + 1; k < K; ++k)
		s -= L[static_cast<size_t>(k * K + i)] * X_out[static_cast<size_t>(k * 3 + col)];
	    if (!std::isfinite(s))
		return false;
	    X_out[static_cast<size_t>(i * 3 + col)] = s;
	}
    }
    return true;
}

static bool
lift_trim_pt(const ON_BrepTrim &trim, const ON_Surface &surf, double t, ON_3dPoint &pt)
{
    ON_3dPoint uv;
    return trim.EvPoint(t, uv) && uv.IsValid() &&
	surf.EvPoint(uv.x, uv.y, pt) && pt.IsValid();
}

static bool
loft_trim_span(ON_NurbsCurve &curve, const ON_BrepTrim &trim, const ON_Surface &surf,
	const ON_Interval &span, int depth, int &segments_left)
{
    constexpr int cubic_order = 4;
    constexpr int check_steps = 10;
    constexpr int max_depth = 8;
    constexpr double fit_tol = BN_TOL_DIST / 2.0;
    if (!span.IsIncreasing() || !segments_left)
	return false;

    ON_3dPointArray samples;
    for (int s = 0; s < cubic_order; ++s) {
	ON_3dPoint pt;
	if (!lift_trim_pt(trim, surf, span.ParameterAt(double(s) / (cubic_order - 1)), pt))
	    return false;
	samples.Append(pt);
    }

    ON_BezierCurve bez;
    if (!bez.Loft(samples))
	return false;
    ON_NurbsCurve seg(bez);
    bool fits = seg.IsValid();
    for (int s = 1; fits && s < check_steps; ++s) {
	const double f = double(s) / check_steps;
	ON_3dPoint p, q;
	if (!lift_trim_pt(trim, surf, span.ParameterAt(f), p))
	    return false;
	fits = seg.EvPoint(f, q) && q.IsValid() && q.DistanceTo(p) <= fit_tol;
    }
    if (fits) {
	--segments_left;
	return seg.SetDomain(span.Min(), span.Max()) && curve.Append(seg);
    }
    return depth < max_depth &&
	loft_trim_span(curve, trim, surf, ON_Interval(span.Min(), span.Mid()), depth + 1, segments_left) &&
	loft_trim_span(curve, trim, surf, ON_Interval(span.Mid(), span.Max()), depth + 1, segments_left);
}

static bool
rebuild_edge_from_trim(ON_Brep &brep, int edge_idx, int trim_idx)
{
    ON_BrepEdge &edge = brep.m_E[edge_idx];
    const ON_BrepTrim &trim = brep.m_T[trim_idx];
    const ON_Surface *surf = trim.SurfaceOf();
    if (!surf || !trim.ProxyCurve())
	return false;

    constexpr int max_segs = 512;
    int segs_left = max_segs;
    const int sc = trim.SpanCount();
    if (sc < 1 || sc > max_segs)
	return false;
    std::vector<double> spans(static_cast<size_t>(sc + 1));
    if (!trim.GetSpanVector(spans.data()))
	return false;

    std::unique_ptr<ON_NurbsCurve> nc(new ON_NurbsCurve);
    for (int s = 0; s < sc; ++s) {
	if (!loft_trim_span(*nc, trim, *surf, ON_Interval(spans[s], spans[s + 1]), 0, segs_left))
	    return false;
    }
    if (trim.m_bRev3d && !nc->Reverse())
	return false;
    if (!nc->IsValid())
	return false;

    const ON_Interval edom = edge.Domain();
    if (edom.IsIncreasing())
	nc->SetDomain(edom.Min(), edom.Max());
    const int c3i = brep.AddEdgeCurve(nc.get());
    if (c3i < 0)
	return false;
    nc.release();
    return edge.ChangeEdgeCurve(c3i);
}

struct SurfConstraint {
    ON_2dPoint uv;
    ON_3dPoint target;
    double weight;
};

/* Collect active CV indices touched by a set of UV points on a NURBS surface. */
static void
collect_active_cvs(const ON_NurbsSurface &ns,
	const std::vector<ON_2dPoint> &uvs, std::set<std::pair<int, int>> &out)
{
    const int ord_u = ns.Order(0);
    const int ord_v = ns.Order(1);
    const int cv_u = ns.CVCount(0);
    const int cv_v = ns.CVCount(1);
    const double *ku = ns.Knot(0);
    const double *kv = ns.Knot(1);
    for (const ON_2dPoint &p : uvs) {
	const double u = std::clamp(p.x, ns.Domain(0).Min(), ns.Domain(0).Max());
	const double v = std::clamp(p.y, ns.Domain(1).Min(), ns.Domain(1).Max());
	const int iu = ON_NurbsSpanIndex(ord_u, cv_u, ku, u, 0, 0);
	const int iv = ON_NurbsSpanIndex(ord_v, cv_v, kv, v, 0, 0);
	for (int a = 0; a < ord_u; ++a)
	    for (int b = 0; b < ord_v; ++b)
		out.insert({iu + a, iv + b});
    }
}

/* Automatically insert interior midpoint knots when moving and fixed trims on
 * a coarse neighbor surface share CVs, or when the neighbor has fewer knot
 * spans than the edited surface so it can match the deformed seam accurately. */
static void
auto_refine_neighbor_knots(ON_NurbsSurface &ns,
	const std::vector<ON_2dPoint> &moving_uvs,
	const std::vector<ON_2dPoint> &fixed_uvs,
	int min_spans = 1)
{
    if (moving_uvs.empty() || fixed_uvs.empty())
	return;

    for (int pass = 0; pass < 3; ++pass) {
	std::set<std::pair<int, int>> mov_cvs, fix_cvs;
	collect_active_cvs(ns, moving_uvs, mov_cvs);
	collect_active_cvs(ns, fixed_uvs, fix_cvs);

	bool overlap = false;
	for (const auto &k : mov_cvs) {
	    if (fix_cvs.count(k)) {
		overlap = true;
		break;
	    }
	}
	const bool needs_spans = (ns.SpanCount(0) < min_spans || ns.SpanCount(1) < min_spans);
	if (!overlap && !needs_spans)
	    break;

	bool refined = false;
	for (int dir = 0; dir < 2; ++dir) {
	    const int sc = ns.SpanCount(dir);
	    if (sc < 1 || ns.CVCount(dir) >= 12)
		continue;
	    if (!overlap && sc >= min_spans)
		continue;
	    std::vector<double> spans(static_cast<size_t>(sc + 1));
	    if (!ns.GetSpanVector(dir, spans.data()))
		continue;
	    for (int s = 0; s < sc; ++s) {
		const double mid = 0.5 * (spans[s] + spans[s + 1]);
		if (ns.InsertKnot(dir, mid, 1))
		    refined = true;
	    }
	}
	if (!refined)
	    break;
    }
}

/* Solve weighted regularized least-squares CV displacement on a NURBS surface
 * for both moving-boundary and fixed-boundary constraints.  When fair_interior
 * is true, includes all surface CVs and adds discrete membrane (first-diff)
 * and thin-plate bending (second-diff) fairing energies so displacement tapers
 * smoothly across the interior instead of forming a steep cliff near the seam. */
static bool
solve_surface_constraints(ON_NurbsSurface &ns,
	const std::vector<SurfConstraint> &constraints,
	bool fair_interior = false)
{
    const size_t M = constraints.size();
    if (M == 0 || !ns.IsValid())
	return false;

    const int ord_u = ns.Order(0);
    const int ord_v = ns.Order(1);
    const int cv_u = ns.CVCount(0);
    const int cv_v = ns.CVCount(1);
    const double *ku = ns.Knot(0);
    const double *kv = ns.Knot(1);
    const bool is_rat = ns.IsRational();

    const bool use_fairing = fair_interior && (cv_u * cv_v <= 400);
    std::map<std::pair<int, int>, int> active_cvs;
    std::vector<std::pair<int, int>> cv_list;
    if (use_fairing) {
	cv_list.reserve(static_cast<size_t>(cv_u * cv_v));
	for (int i = 0; i < cv_u; ++i) {
	    for (int j = 0; j < cv_v; ++j) {
		const int col = static_cast<int>(cv_list.size());
		active_cvs.emplace(std::make_pair(i, j), col);
		cv_list.push_back({i, j});
	    }
	}
    }
    std::vector<std::vector<std::pair<int, double>>> row_entries(M);
    std::vector<ON_3dVector> res(M);
    std::vector<double> Nu(static_cast<size_t>(ord_u * ord_u));
    std::vector<double> Nv(static_cast<size_t>(ord_v * ord_v));

    for (size_t k = 0; k < M; ++k) {
	const double u = std::clamp(constraints[k].uv.x, ns.Domain(0).Min(), ns.Domain(0).Max());
	const double v = std::clamp(constraints[k].uv.y, ns.Domain(1).Min(), ns.Domain(1).Max());
	ON_3dPoint cur;
	if (!ns.EvPoint(u, v, cur) || !cur.IsValid())
	    return false;
	res[k] = constraints[k].target - cur;

	const int iu = ON_NurbsSpanIndex(ord_u, cv_u, ku, u, 0, 0);
	const int iv = ON_NurbsSpanIndex(ord_v, cv_v, kv, v, 0, 0);
	if (!ON_EvaluateNurbsBasis(ord_u, ku + iu, u, Nu.data()) ||
		!ON_EvaluateNurbsBasis(ord_v, kv + iv, v, Nv.data()))
	    return false;

	double denom = 0.0;
	for (int a = 0; a < ord_u; ++a)
	    for (int b = 0; b < ord_v; ++b)
		denom += (is_rat ? ns.Weight(iu + a, iv + b) : 1.0) *
		    Nu[static_cast<size_t>(a)] * Nv[static_cast<size_t>(b)];
	if (std::fabs(denom) <= SMALL_FASTF)
	    return false;

	for (int a = 0; a < ord_u; ++a) {
	    for (int b = 0; b < ord_v; ++b) {
		const double w = is_rat ? ns.Weight(iu + a, iv + b) : 1.0;
		const double basis = (w * Nu[static_cast<size_t>(a)] *
			Nv[static_cast<size_t>(b)]) / denom;
		if (std::fabs(basis) <= 1.0e-12)
		    continue;
		const std::pair<int, int> key(iu + a, iv + b);
		auto it = active_cvs.find(key);
		int col = -1;
		if (it == active_cvs.end()) {
		    col = static_cast<int>(cv_list.size());
		    active_cvs.emplace(key, col);
		    cv_list.push_back(key);
		} else {
		    col = it->second;
		}
		row_entries[k].push_back({col, basis});
	    }
	}
    }

    const int K = static_cast<int>(cv_list.size());
    if (K == 0)
	return false;

    std::vector<double> ATA(static_cast<size_t>(K * K), 0.0);
    std::vector<double> ATR(static_cast<size_t>(K * 3), 0.0);
    for (size_t k = 0; k < M; ++k) {
	const double w2 = constraints[k].weight * constraints[k].weight;
	for (const auto &e1 : row_entries[k]) {
	    const double wb1 = w2 * e1.second;
	    ATR[static_cast<size_t>(e1.first * 3 + 0)] += wb1 * res[k].x;
	    ATR[static_cast<size_t>(e1.first * 3 + 1)] += wb1 * res[k].y;
	    ATR[static_cast<size_t>(e1.first * 3 + 2)] += wb1 * res[k].z;
	    for (const auto &e2 : row_entries[k])
		ATA[static_cast<size_t>(e1.first * K + e2.first)] += wb1 * e2.second;
	}
    }
    if (use_fairing) {
	auto add_stencil = [&](const int *cols, const double *coeffs, int n, double w2) {
	    for (int a = 0; a < n; ++a)
		for (int b = 0; b < n; ++b)
		    ATA[static_cast<size_t>(cols[a] * K + cols[b])] += w2 * coeffs[a] * coeffs[b];
	};
	constexpr double w_mem2 = 0.10 * 0.10;
	constexpr double w_bend2 = 0.15 * 0.15;
	const double c2[2] = {1.0, -1.0};
	const double c3[3] = {1.0, -2.0, 1.0};
	for (int i = 0; i < cv_u; ++i) {
	    for (int j = 0; j < cv_v; ++j) {
		const int c00 = i * cv_v + j;
		if (i + 1 < cv_u) {
		    const int cols[2] = {c00, (i + 1) * cv_v + j};
		    add_stencil(cols, c2, 2, w_mem2);
		}
		if (j + 1 < cv_v) {
		    const int cols[2] = {c00, i * cv_v + (j + 1)};
		    add_stencil(cols, c2, 2, w_mem2);
		}
		if (i > 0 && i + 1 < cv_u) {
		    const int cols[3] = {(i - 1) * cv_v + j, c00, (i + 1) * cv_v + j};
		    add_stencil(cols, c3, 3, w_bend2);
		}
		if (j > 0 && j + 1 < cv_v) {
		    const int cols[3] = {i * cv_v + (j - 1), c00, i * cv_v + (j + 1)};
		    add_stencil(cols, c3, 3, w_bend2);
		}
	    }
	}
    }

    constexpr double lambda = 1.0e-5;
    for (int i = 0; i < K; ++i)
	ATA[static_cast<size_t>(i * K + i)] += lambda;

    std::vector<double> dP;
    if (!ldlt_solve_3(K, ATA, ATR, dP))
	return false;

    for (int c = 0; c < K; ++c) {
	const int i = cv_list[static_cast<size_t>(c)].first;
	const int j = cv_list[static_cast<size_t>(c)].second;
	if (!translate_cv_raw(ns, i, j,
		dP[static_cast<size_t>(c * 3 + 0)],
		dP[static_cast<size_t>(c * 3 + 1)],
		dP[static_cast<size_t>(c * 3 + 2)]))
	    return false;
    }
    return ns.IsValid();
}

static bool
surface_is_analytic(const ON_Surface &s)
{
    return s.IsPlanar(nullptr, BN_TOL_DIST * 10.0) ||
	s.IsCylinder(nullptr, BN_TOL_DIST * 10.0) ||
	s.IsCone(nullptr, BN_TOL_DIST * 10.0) ||
	s.IsSphere(nullptr, BN_TOL_DIST * 10.0) ||
	s.IsTorus(nullptr, BN_TOL_DIST * 10.0);
}

static int
vertex_face_valence(const ON_Brep &brep, int vi)
{
    if (vi < 0 || vi >= brep.m_V.Count())
	return 0;
    const ON_BrepVertex &v = brep.m_V[vi];
    std::set<int> faces;
    for (int i = 0; i < v.m_ei.Count(); ++i) {
	const ON_BrepEdge &e = brep.m_E[v.m_ei[i]];
	for (int j = 0; j < e.m_ti.Count(); ++j) {
	    const int fi = brep.m_T[e.m_ti[j]].FaceIndexOf();
	    if (fi >= 0)
		faces.insert(fi);
	}
    }
    return static_cast<int>(faces.size());
}

/* Classify whether edge E between face_A and face_B is G1-smooth (normals
 * agree within ~10 degrees along the interior of the seam) prior to editing. */
static bool
edge_is_g1_smooth(const ON_Brep &orig, int edge_idx, int face_A, int face_B)
{
    const ON_BrepEdge &edge = orig.m_E[edge_idx];
    if (edge.m_ti.Count() != 2)
	return false;
    const ON_BrepFace &fA = orig.m_F[face_A];
    const ON_BrepFace &fB = orig.m_F[face_B];
    const ON_Surface *sA = fA.SurfaceOf();
    const ON_Surface *sB = fB.SurfaceOf();
    if (!sA || !sB)
	return false;
    const ON_BrepTrim &t0 = orig.m_T[edge.m_ti[0]];
    const ON_BrepTrim &t1 = orig.m_T[edge.m_ti[1]];
    const ON_BrepTrim &tA = (t0.FaceIndexOf() == face_A) ? t0 : t1;
    const ON_BrepTrim &tB = (t0.FaceIndexOf() == face_B) ? t0 : t1;

    constexpr int NSAMP = 5;
    int valid_cnt = 0;
    for (int k = 1; k <= NSAMP; ++k) {
	const double frac = static_cast<double>(k) / (NSAMP + 1);
	const double pA = tA.Domain().ParameterAt(tA.m_bRev3d ? (1.0 - frac) : frac);
	const double pB = tB.Domain().ParameterAt(tB.m_bRev3d ? (1.0 - frac) : frac);
	ON_3dPoint uvA, uvB;
	if (!tA.EvPoint(pA, uvA) || !tB.EvPoint(pB, uvB))
	    continue;
	ON_3dVector nA, nB;
	if (!sA->EvNormal(uvA.x, uvA.y, nA) || !sB->EvNormal(uvB.x, uvB.y, nB))
	    continue;
	if (fA.m_bRev)
	    nA = -nA;
	if (fB.m_bRev)
	    nB = -nB;
	if (ON_DotProduct(nA, nB) < 0.985)
	    return false;
	++valid_cnt;
    }
    return valid_cnt >= 3;
}

/* Classify whether edge E between edited face_A and neighbor face_B is a good
 * candidate for rigid-neighbor SSI re-intersection (sharp crease > 15 deg,
 * analytic neighbor, and corner valence <= 3). */
static bool
edge_is_ssi_candidate(const ON_Brep &orig, int edge_idx, int face_A, int face_B)
{
    const ON_BrepEdge &edge = orig.m_E[edge_idx];
    if (edge.m_ti.Count() != 2)
	return false;
    if (vertex_face_valence(orig, edge.m_vi[0]) > 3 ||
	    vertex_face_valence(orig, edge.m_vi[1]) > 3)
	return false;

    const ON_Surface *sA = orig.m_F[face_A].SurfaceOf();
    const ON_Surface *sB = orig.m_F[face_B].SurfaceOf();
    if (!sA || !sB || !surface_is_analytic(*sB))
	return false;

    const ON_BrepTrim &t0 = orig.m_T[edge.m_ti[0]];
    const ON_BrepTrim &t1 = orig.m_T[edge.m_ti[1]];
    const ON_BrepTrim &tA = (t0.FaceIndexOf() == face_A) ? t0 : t1;
    const ON_BrepTrim &tB = (t0.FaceIndexOf() == face_B) ? t0 : t1;
    ON_3dPoint uvA, uvB;
    if (!tA.EvPoint(tA.Domain().Mid(), uvA) || !tB.EvPoint(tB.Domain().Mid(), uvB))
	return false;
    ON_3dVector nA = sA->NormalAt(uvA.x, uvA.y);
    ON_3dVector nB = sB->NormalAt(uvB.x, uvB.y);
    if (!nA.Unitize() || !nB.Unitize())
	return false;
    static const double SHARP_COS = 0.9659258262890683; /* cos(15 deg) */
    return std::fabs(ON_DotProduct(nA, nB)) < SHARP_COS;
}

static std::unique_ptr<ON_Surface>
extend_surface_margin(const ON_Surface &surf, double frac)
{
    std::unique_ptr<ON_Surface> ext(surf.DuplicateSurface());
    if (!ext)
	return nullptr;
    bool extended = false;
    for (int dir = 0; dir < 2; ++dir) {
	if (ext->IsClosed(dir))
	    continue;
	const ON_Interval dom = ext->Domain(dir);
	const double margin = dom.Length() * frac;
	if (margin <= SMALL_FASTF)
	    continue;
	if (ext->Extend(dir, ON_Interval(dom.Min() - margin, dom.Max() + margin)))
	    extended = true;
    }
    return extended ? std::move(ext) : nullptr;
}

static bool
trim_curve_subseg(std::unique_ptr<ON_Curve> &out, const ON_Curve &src,
	double t0, double t1, bool reverse_needed)
{
    const double lo = std::min(t0, t1);
    const double hi = std::max(t0, t1);
    if (hi - lo <= SMALL_FASTF)
	return false;
    std::unique_ptr<ON_Curve> copy(src.DuplicateCurve());
    if (!copy || !copy->Trim(ON_Interval(lo, hi)))
	return false;
    if ((t0 > t1) != reverse_needed) {
	if (!copy->Reverse())
	    return false;
    }
    if (!copy->IsValid())
	return false;
    out = std::move(copy);
    return true;
}

static bool
snap_trim_end_2d(ON_Brep &brep, ON_BrepTrim &trim, bool at_end, const ON_2dPoint &uv)
{
    const ON_Curve *c2 = trim.TrimCurveOf();
    if (!c2)
	return false;
    std::unique_ptr<ON_NurbsCurve> nc(c2->NurbsCurve());
    if (!nc || !nc->IsValid() || nc->Dimension() != 2)
	return false;
    const ON_3dPoint pt(uv.x, uv.y, 0.0);
    if (at_end ? !nc->SetEndPoint(pt) : !nc->SetStartPoint(pt))
	return false;
    const int c2i = brep.AddTrimCurve(nc.get());
    if (c2i < 0)
	return false;
    nc.release();
    if (!trim.ChangeTrimCurve(c2i))
	return false;
    brep.SetTrimBoundingBox(trim, false);
    return true;
}

static double
edge_max_seam_gap(const ON_Brep &brep, int edge_idx)
{
    if (edge_idx < 0 || edge_idx >= brep.m_E.Count())
	return 0.0;
    const ON_BrepEdge &e = brep.m_E[edge_idx];
    if (e.m_edge_index == -1 || e.m_ti.Count() != 2)
	return 0.0;
    const ON_BrepTrim &t0 = brep.m_T[e.m_ti[0]];
    const ON_BrepTrim &t1 = brep.m_T[e.m_ti[1]];
    const ON_Surface *s0 = t0.SurfaceOf();
    const ON_Surface *s1 = t1.SurfaceOf();
    if (!s0 || !s1)
	return 0.0;
    double max_gap = 0.0;
    for (int k = 0; k <= 10; ++k) {
	const double f = static_cast<double>(k) / 10.0;
	const double p0 = t0.Domain().ParameterAt(t0.m_bRev3d ? (1.0 - f) : f);
	const double p1 = t1.Domain().ParameterAt(t1.m_bRev3d ? (1.0 - f) : f);
	ON_3dPoint uv0, uv1, q0, q1;
	if (t0.EvPoint(p0, uv0) && t1.EvPoint(p1, uv1) &&
		s0->EvPoint(uv0.x, uv0.y, q0) && s1->EvPoint(uv1.x, uv1.y, q1)) {
	    max_gap = std::max(max_gap, q0.DistanceTo(q1));
	}
    }
    return max_gap;
}

/* Attempt rigid-neighbor SSI re-intersection for a single edge E between
 * modified face_A and rigid analytic neighbor face_B.  Computes corner
 * endpoints via curve-surface intersection against any 3rd face at V0/V1. */
static bool
try_ssi_retrim_edge(ON_Brep &work, int edge_idx, int face_A, int face_B,
	double move_mag, std::map<int, ON_3dPoint> &moved_verts)
{
    ON_BrepEdge &edge = work.m_E[edge_idx];
    ON_BrepFace &fA = work.m_F[face_A];
    ON_BrepFace &fB = work.m_F[face_B];
    const ON_Surface *sA = fA.SurfaceOf();
    const ON_Surface *sB = fB.SurfaceOf();
    if (!sA || !sB)
	return false;

    const int ti0 = edge.m_ti[0];
    const int ti1 = edge.m_ti[1];
    ON_BrepTrim &tA = (work.m_T[ti0].FaceIndexOf() == face_A) ? work.m_T[ti0] : work.m_T[ti1];
    ON_BrepTrim &tB = (work.m_T[ti0].FaceIndexOf() == face_B) ? work.m_T[ti0] : work.m_T[ti1];

    const ON_3dPoint v0_old = work.m_V[edge.m_vi[0]].point;
    const ON_3dPoint v1_old = work.m_V[edge.m_vi[1]].point;
    const ON_3dPoint old_mid = edge.ProxyCurve() ?
	edge.PointAt(edge.Domain().Mid()) : (0.5 * (v0_old + v1_old));

    const double ssi_tol = std::max(BN_TOL_DIST, 1.0e-3);
    ON_ClassArray<ON_SSX_EVENT> events;
    (void)ON_Intersect(sA, sB, events, ssi_tol, 2.0 * ssi_tol, ssi_tol);

    std::unique_ptr<ON_Surface> sB_ext;
    bool used_extB = false;

    auto pick_event = [&](const ON_ClassArray<ON_SSX_EVENT> &ev,
	    int &best_idx, double &bt0, double &bt1, double &berr) {
	best_idx = -1;
	berr = std::numeric_limits<double>::max();
	for (int k = 0; k < ev.Count(); ++k) {
	    const ON_SSX_EVENT &x = ev[k];
	    if (x.m_type != ON_SSX_EVENT::ssx_transverse ||
		    !x.m_curve3d || !x.m_curveA || !x.m_curveB)
		continue;
	    ON_NurbsCurve nc3;
	    if (!x.m_curve3d->GetNurbForm(nc3) || !nc3.IsValid())
		continue;
	    double p0 = 0.0, p1 = 0.0;
	    if (!ON_NurbsCurve_GetClosestPoint(&p0, &nc3, v0_old) ||
		    !ON_NurbsCurve_GetClosestPoint(&p1, &nc3, v1_old))
		continue;
	    if (std::fabs(p1 - p0) <= SMALL_FASTF)
		continue;
	    const double d0 = nc3.PointAt(p0).DistanceTo(v0_old);
	    const double d1 = nc3.PointAt(p1).DistanceTo(v1_old);
	    const double dm = nc3.PointAt(0.5 * (p0 + p1)).DistanceTo(old_mid);
	    const double err = std::max(d0, d1) + 0.25 * dm;
	    if (err < berr) {
		berr = err;
		best_idx = k;
		bt0 = p0;
		bt1 = p1;
	    }
	}
    };

    int best_idx = -1;
    double bt0 = 0.0, bt1 = 0.0, berr = 0.0;
    pick_event(events, best_idx, bt0, bt1, berr);

    const double edge_len = v0_old.DistanceTo(v1_old);
    const double max_err = std::max(1.0, 0.5 * edge_len);
    if (best_idx < 0 || berr > max_err) {
	sB_ext = extend_surface_margin(*sB, 0.15);
	if (sB_ext) {
	    ON_ClassArray<ON_SSX_EVENT> ext_ev;
	    ON_Intersect(sA, sB_ext.get(), ext_ev, ssi_tol, 2.0 * ssi_tol, ssi_tol);
	    int eidx = -1;
	    double et0 = 0.0, et1 = 0.0, eerr = 0.0;
	    pick_event(ext_ev, eidx, et0, et1, eerr);
	    if (eidx >= 0 && (best_idx < 0 || eerr < berr)) {
		events = ext_ev;
		best_idx = eidx;
		bt0 = et0;
		bt1 = et1;
		berr = eerr;
		used_extB = true;
	    }
	}
    }
    if (best_idx < 0 || berr > max_err)
	return false;

    const ON_SSX_EVENT &win = events[best_idx];

    /* Refine corner endpoints via curve-surface intersection with the 3rd
     * incident face when a corner vertex moved off the 3rd surface. */
    auto refine_corner = [&](int end_idx, double &param) {
	const int vi = edge.m_vi[end_idx];
	const ON_3dPoint cur_pt = win.m_curve3d->PointAt(param);
	if (cur_pt.DistanceTo(work.m_V[vi].point) <= BN_TOL_DIST)
	    return;
	const ON_BrepVertex &v = work.m_V[vi];
	for (int i = 0; i < v.m_ei.Count(); ++i) {
	    const ON_BrepEdge &oe = work.m_E[v.m_ei[i]];
	    for (int j = 0; j < oe.m_ti.Count(); ++j) {
		const int fi = work.m_T[oe.m_ti[j]].FaceIndexOf();
		if (fi < 0 || fi == face_A || fi == face_B)
		    continue;
		const ON_Surface *sC = work.m_F[fi].SurfaceOf();
		if (!sC)
		    continue;
		ON_SimpleArray<ON_X_EVENT> csx;
		ON_Intersect(win.m_curve3d, sC, csx, ssi_tol, 2.0 * ssi_tol);
		double best_d = max_err;
		for (int k = 0; k < csx.Count(); ++k) {
		    if (csx[k].m_type == ON_X_EVENT::csx_point) {
			const double d = csx[k].m_A[0].DistanceTo(cur_pt);
			if (d < best_d) {
			    best_d = d;
			    param = csx[k].m_a[0];
			}
		    }
		}
		return;
	    }
	}
    };
    refine_corner(0, bt0);
    refine_corner(1, bt1);

    const ON_Interval d3 = win.m_curve3d->Domain();
    const double n0 = d3.NormalizedParameterAt(bt0);
    const double n1 = d3.NormalizedParameterAt(bt1);

    std::unique_ptr<ON_Curve> new_c3, new_cA, new_cB;
    if (!trim_curve_subseg(new_c3, *win.m_curve3d, bt0, bt1, false) ||
	    !trim_curve_subseg(new_cA, *win.m_curveA,
		win.m_curveA->Domain().ParameterAt(n0),
		win.m_curveA->Domain().ParameterAt(n1), tA.m_bRev3d != 0) ||
	    !trim_curve_subseg(new_cB, *win.m_curveB,
		win.m_curveB->Domain().ParameterAt(n0),
		win.m_curveB->Domain().ParameterAt(n1), tB.m_bRev3d != 0))
	return false;

    if (used_extB && sB_ext) {
	if (!replace_face_surface(work, fB, std::move(sB_ext)))
	    return false;
    }

    const int c3i = work.AddEdgeCurve(new_c3.get());
    const int cAi = work.AddTrimCurve(new_cA.get());
    const int cBi = work.AddTrimCurve(new_cB.get());
    if (c3i < 0 || cAi < 0 || cBi < 0)
	return false;
    new_c3.release();
    new_cA.release();
    new_cB.release();

    if (!edge.ChangeEdgeCurve(c3i) || !tA.ChangeTrimCurve(cAi) || !tB.ChangeTrimCurve(cBi))
	return false;

    /* Snap adjacent trims in both face loops to the new trim endpoints. */
    auto snap_neighbors_in_loop = [&](ON_BrepTrim &tr) {
	if (tr.m_li < 0 || tr.m_li >= work.m_L.Count())
	    return;
	const ON_BrepLoop &lp = work.m_L[tr.m_li];
	const int n = lp.m_ti.Count();
	for (int k = 0; k < n; ++k) {
	    if (lp.m_ti[k] == tr.m_trim_index) {
		ON_BrepTrim &prev = work.m_T[lp.m_ti[(k + n - 1) % n]];
		ON_BrepTrim &next = work.m_T[lp.m_ti[(k + 1) % n]];
		const ON_3dPoint ps = tr.PointAtStart();
		const ON_3dPoint pe = tr.PointAtEnd();
		snap_trim_end_2d(work, prev, true, ON_2dPoint(ps.x, ps.y));
		snap_trim_end_2d(work, next, false, ON_2dPoint(pe.x, pe.y));
		break;
	    }
	}
    };
    snap_neighbors_in_loop(tA);
    snap_neighbors_in_loop(tB);

    const ON_3dPoint p_start = edge.PointAtStart();
    const ON_3dPoint p_end = edge.PointAtEnd();
    const double max_v_shift = std::max(0.05, 4.0 * move_mag);
    if (p_start.DistanceTo(v0_old) > max_v_shift ||
	    p_end.DistanceTo(v1_old) > max_v_shift)
	return false;
    if (p_start.DistanceTo(v0_old) > BN_TOL_DIST)
	moved_verts[edge.m_vi[0]] = p_start;
    if (p_end.DistanceTo(v1_old) > BN_TOL_DIST)
	moved_verts[edge.m_vi[1]] = p_end;

    work.SetTrimBoundingBox(tA, false);
    work.SetTrimBoundingBox(tB, false);
    return edge_max_seam_gap(work, edge_idx) <= std::max(0.005, 10.0 * edge.m_tolerance);
}

static bool
validate_topology_preserved(const ON_Brep &orig, const ON_Brep &work)
{
    if (!work.IsValid())
	return false;
    for (int li = 0; li < orig.m_L.Count() && li < work.m_L.Count(); ++li) {
	if (orig.m_L[li].m_loop_index == -1)
	    continue;
	const int d_orig = orig.LoopDirection(orig.m_L[li]);
	const int d_work = work.LoopDirection(work.m_L[li]);
	if (d_orig != 0 && d_work != d_orig)
	    return false;
    }
    for (int ei = 0; ei < work.m_E.Count(); ++ei) {
	const ON_BrepEdge &e = work.m_E[ei];
	if (e.m_edge_index == -1 || !e.ProxyCurve())
	    continue;
	if (!e.IsClosed() && e.PointAtStart().DistanceTo(e.PointAtEnd()) <= BN_TOL_DIST * 0.1)
	    return false;
    }
    return true;
}

} /* anonymous namespace */


int
brep_translate_scv_manifold(
	ON_Brep *brep,
	int surface_index,
	int cv_i,
	int cv_j,
	fastf_t dx,
	fastf_t dy,
	fastf_t dz,
	int continuity)
{
    if (!brep || surface_index < 0 || surface_index >= brep->m_S.Count())
	return -1;
    ON_NurbsSurface *ns = dynamic_cast<ON_NurbsSurface *>(brep->m_S[surface_index]);
    if (!ns)
	return -2;

    if (ZERO(dx) && ZERO(dy) && ZERO(dz))
	return 0;

    /* Find the face(s) referencing surface_index. */
    int edited_face = -1;
    for (int fi = 0; fi < brep->m_F.Count(); ++fi) {
	if (brep->m_F[fi].m_face_index != -1 && brep->m_F[fi].m_si == surface_index) {
	    edited_face = fi;
	    break;
	}
    }

    /* Fast path: single-face B-Rep, invalid input B-Rep, or pure interior CV
     * whose knot support does not touch any mated edge to another face. */
    ON_Interval u_sup, v_sup;
    cv_knot_support(*ns, cv_i, cv_j, u_sup, v_sup);

    std::vector<int> affected_mated_edges;
    if (edited_face >= 0 && brep->m_F.Count() > 1 && brep->IsValid()) {
	const ON_BrepFace &fA = brep->m_F[edited_face];
	std::set<int> seen_edges;
	for (int li = 0; li < fA.m_li.Count(); ++li) {
	    const ON_BrepLoop &lp = brep->m_L[fA.m_li[li]];
	    for (int k = 0; k < lp.m_ti.Count(); ++k) {
		const ON_BrepTrim &tr = brep->m_T[lp.m_ti[k]];
		if (tr.m_type == ON_BrepTrim::singular || tr.m_ei < 0)
		    continue;
		if (!trim_overlaps_support(tr, u_sup, v_sup))
		    continue;
		const ON_BrepEdge &e = brep->m_E[tr.m_ei];
		if (e.m_ti.Count() == 2) {
		    const int f0 = brep->m_T[e.m_ti[0]].FaceIndexOf();
		    const int f1 = brep->m_T[e.m_ti[1]].FaceIndexOf();
		    if (f0 != f1 && seen_edges.insert(tr.m_ei).second)
			affected_mated_edges.push_back(tr.m_ei);
		}
	    }
	}
    }

    if (affected_mated_edges.empty()) {
	if (!translate_cv_raw(*ns, cv_i, cv_j, dx, dy, dz))
	    return -3;
	return 0;
    }

    /* Transactional multi-face edit on a cloned ON_Brep. */
    ON_Brep work(*brep);
    ON_NurbsSurface *work_ns = dynamic_cast<ON_NurbsSurface *>(work.m_S[surface_index]);
    if (!work_ns || !translate_cv_raw(*work_ns, cv_i, cv_j, dx, dy, dz))
	return -3;

    /* Bilateral G1 mode: when requested and the moved CV touches at least one
     * pre-edit G1-smooth seam, apply a linear proportional falloff to the
     * immediate inward CV ring on face_A so face_A's cross-boundary slope at
     * the seam is rounded rather than a one-sided cliff. */
    std::set<int> g1_smooth_edges;
    if (continuity == 1) {
	for (int ei : affected_mated_edges) {
	    const ON_BrepEdge &e = brep->m_E[ei];
	    const int f0 = brep->m_T[e.m_ti[0]].FaceIndexOf();
	    const int f1 = brep->m_T[e.m_ti[1]].FaceIndexOf();
	    const int face_B = (f0 == edited_face) ? f1 : f0;
	    if (edge_is_g1_smooth(*brep, ei, edited_face, face_B))
		g1_smooth_edges.insert(ei);
	}
	if (!g1_smooth_edges.empty()) {
	    const int nu = work_ns->CVCount(0);
	    const int nv = work_ns->CVCount(1);
	    const bool on_u0 = (cv_i == 0);
	    const bool on_u1 = (cv_i == nu - 1);
	    const bool on_v0 = (cv_j == 0);
	    const bool on_v1 = (cv_j == nv - 1);
	    auto falloff_cv = [&](int ti, int tj, double w) {
		if (ti >= 0 && ti < nu && tj >= 0 && tj < nv &&
			!(ti == cv_i && tj == cv_j))
		    translate_cv_raw(*work_ns, ti, tj, dx * w, dy * w, dz * w);
	    };
	    if (on_u0 && nu > 2)
		falloff_cv(1, cv_j, 0.6);
	    if (on_u1 && nu > 2)
		falloff_cv(nu - 2, cv_j, 0.6);
	    if (on_v0 && nv > 2)
		falloff_cv(cv_i, 1, 0.6);
	    if (on_v1 && nv > 2)
		falloff_cv(cv_i, nv - 2, 0.6);
	    if ((on_u0 || on_u1) && (on_v0 || on_v1) && nu > 2 && nv > 2)
		falloff_cv(on_u0 ? 1 : nu - 2, on_v0 ? 1 : nv - 2, 0.45);
	}
    }

    std::map<int, ON_3dPoint> moved_verts;
    std::set<int> ssi_resolved_edges;

    /* Phase 2 (Hybrid SSI): try rigid-neighbor SSI on sharp creases against
     * analytic surfaces first. */
    const double move_mag = std::sqrt(dx * dx + dy * dy + dz * dz);
    for (int ei : affected_mated_edges) {
	const ON_BrepEdge &e = work.m_E[ei];
	const int f0 = work.m_T[e.m_ti[0]].FaceIndexOf();
	const int f1 = work.m_T[e.m_ti[1]].FaceIndexOf();
	const int face_B = (f0 == edited_face) ? f1 : f0;
	if (!edge_is_ssi_candidate(*brep, ei, edited_face, face_B))
	    continue;
	ON_Brep trial(work);
	std::map<int, ON_3dPoint> trial_verts = moved_verts;
	if (try_ssi_retrim_edge(trial, ei, edited_face, face_B, move_mag, trial_verts)) {
	    work = trial;
	    moved_verts = trial_verts;
	    ssi_resolved_edges.insert(ei);
	}
    }

    /* Phase 1 (Coupled Multi-Surface Deformation): handle all remaining
     * affected edges (smooth/freeform seams, high-valence corners, or SSI
     * fallbacks) by deforming neighbor surfaces smoothly while pinning their
     * untouched boundaries. */
    std::map<int, std::vector<int>> neighbor_edges;
    for (int ei : affected_mated_edges) {
	if (ssi_resolved_edges.count(ei))
	    continue;
	const ON_BrepEdge &e = work.m_E[ei];
	const int f0 = work.m_T[e.m_ti[0]].FaceIndexOf();
	const int f1 = work.m_T[e.m_ti[1]].FaceIndexOf();
	const int face_B = (f0 == edited_face) ? f1 : f0;
	neighbor_edges[face_B].push_back(ei);
    }

    std::set<int> deformed_faces;
    deformed_faces.insert(edited_face);
    std::set<int> edges_to_rebuild;

    for (const auto &kv : neighbor_edges) {
	const int face_B = kv.first;
	const std::vector<int> &m_edges = kv.second;
	ON_BrepFace &fB = work.m_F[face_B];
	const ON_Surface *sB_orig = fB.SurfaceOf();
	const ON_Surface *sA_new = work.m_F[edited_face].SurfaceOf();
	if (!sB_orig || !sA_new)
	    continue;

	std::unique_ptr<ON_NurbsSurface> nsB(new ON_NurbsSurface);
	if (!sB_orig->GetNurbForm(*nsB))
	    continue;

	std::set<int> moving_trims;
	std::vector<ON_2dPoint> moving_uvs, fixed_uvs;
	std::vector<SurfConstraint> constraints;

	constexpr int M = 33;
	const ON_Surface *sA_orig = brep->m_F[edited_face].SurfaceOf();
	const ON_Interval domA_u = sA_new->Domain(0);
	const ON_Interval domA_v = sA_new->Domain(1);
	const ON_Interval domB_u = sB_orig->Domain(0);
	const ON_Interval domB_v = sB_orig->Domain(1);
	for (int ei : m_edges) {
	    const ON_BrepEdge &e = work.m_E[ei];
	    const int ti0 = e.m_ti[0];
	    const int ti1 = e.m_ti[1];
	    const ON_BrepTrim &tA = (work.m_T[ti0].FaceIndexOf() == edited_face) ?
		work.m_T[ti0] : work.m_T[ti1];
	    const ON_BrepTrim &tB = (work.m_T[ti0].FaceIndexOf() == face_B) ?
		work.m_T[ti0] : work.m_T[ti1];
	    moving_trims.insert(tB.m_trim_index);
	    edges_to_rebuild.insert(ei);
	    const bool preserve_g1 = (sA_orig != nullptr) && (g1_smooth_edges.count(ei) > 0);

	    for (int s = 0; s < M; ++s) {
		const double frac = static_cast<double>(s) / (M - 1);
		const double pA = tA.Domain().ParameterAt(tA.m_bRev3d ? (1.0 - frac) : frac);
		const double pB = tB.Domain().ParameterAt(tB.m_bRev3d ? (1.0 - frac) : frac);
		ON_3dPoint uvA, uvB, target_pt;
		ON_3dVector tanA, tanB;
		if (!tA.Ev1Der(pA, uvA, tanA) || !tB.Ev1Der(pB, uvB, tanB) ||
			!sA_new->EvPoint(uvA.x, uvA.y, target_pt))
		    continue;
		const ON_2dPoint qB(uvB.x, uvB.y);
		moving_uvs.push_back(qB);
		constraints.push_back({qB, target_pt, 25.0});
		if (s == 0 && target_pt.DistanceTo(work.m_V[e.m_vi[0]].point) > BN_TOL_DIST)
		    moved_verts[e.m_vi[0]] = target_pt;
		if (s == M - 1 && target_pt.DistanceTo(work.m_V[e.m_vi[1]].point) > BN_TOL_DIST)
		    moved_verts[e.m_vi[1]] = target_pt;

		/* Bilateral G1 mirror-displacement strips: mirror face_A's
		 * linear inward displacement field across the seam into face_B
		 * so both patches slope smoothly and symmetrically without
		 * overhang, and reverse edits cancel exactly. */
		if (preserve_g1 && s > 0 && s < M - 1) {
		    ON_2dVector inA(-tanA.y, tanA.x);
		    ON_2dVector inB(-tanB.y, tanB.x);
		    if (inA.Unitize() && inB.Unitize()) {
			if (inA.x * (domA_u.Mid() - uvA.x) + inA.y * (domA_v.Mid() - uvA.y) < 0.0)
			    inA = -inA;
			if (inB.x * (domB_u.Mid() - uvB.x) + inB.y * (domB_v.Mid() - uvB.y) < 0.0)
			    inB = -inB;
			constexpr double offsets[3] = {0.12, 0.25, 0.40};
			constexpr double weights[3] = {2.5, 1.5, 0.8};
			for (int r = 0; r < 3; ++r) {
			    const double ua = std::clamp(uvA.x + inA.x * offsets[r] * domA_u.Length(),
				    domA_u.Min(), domA_u.Max());
			    const double va = std::clamp(uvA.y + inA.y * offsets[r] * domA_v.Length(),
				    domA_v.Min(), domA_v.Max());
			    const double ub = std::clamp(uvB.x + inB.x * offsets[r] * domB_u.Length(),
				    domB_u.Min(), domB_u.Max());
			    const double vb = std::clamp(uvB.y + inB.y * offsets[r] * domB_v.Length(),
				    domB_v.Min(), domB_v.Max());
			    ON_3dPoint pA0, pA1, pB0;
			    if (sA_orig->EvPoint(ua, va, pA0) && sA_new->EvPoint(ua, va, pA1) &&
				    sB_orig->EvPoint(ub, vb, pB0)) {
				constraints.push_back({ON_2dPoint(ub, vb), pB0 + (pA1 - pA0), weights[r]});
			    }
			}
		    }
		}
	    }
	}

	/* Pin untouched trims of face_B so the bend stays localized.  If an
	 * untouched trim shares a moved corner vertex, smoothly ramp its target
	 * from the moved corner to its stationary far endpoint instead of
	 * fighting the corner motion. */
	constexpr int F_SAMPLES = 9;
	for (int li = 0; li < fB.m_li.Count(); ++li) {
	    const ON_BrepLoop &lp = work.m_L[fB.m_li[li]];
	    for (int k = 0; k < lp.m_ti.Count(); ++k) {
		const int ti = lp.m_ti[k];
		if (moving_trims.count(ti))
		    continue;
		const ON_BrepTrim &tr = work.m_T[ti];
		if (!tr.ProxyCurve() || tr.m_ei < 0)
		    continue;
		const ON_BrepEdge &te = work.m_E[tr.m_ei];
		const int vs = tr.m_bRev3d ? te.m_vi[1] : te.m_vi[0];
		const int ve = tr.m_bRev3d ? te.m_vi[0] : te.m_vi[1];
		const auto its = moved_verts.find(vs);
		const auto ite = moved_verts.find(ve);
		const ON_3dVector ds = (its != moved_verts.end()) ?
		    (its->second - work.m_V[vs].point) : ON_3dVector(0, 0, 0);
		const ON_3dVector de = (ite != moved_verts.end()) ?
		    (ite->second - work.m_V[ve].point) : ON_3dVector(0, 0, 0);
		const bool trim_moves = (its != moved_verts.end() || ite != moved_verts.end());
		if (trim_moves)
		    edges_to_rebuild.insert(tr.m_ei);
		for (int s = 1; s < F_SAMPLES - 1; ++s) {
		    const double frac = static_cast<double>(s) / (F_SAMPLES - 1);
		    ON_3dPoint uv, p3;
		    if (!tr.EvPoint(tr.Domain().ParameterAt(frac), uv) ||
			    !sB_orig->EvPoint(uv.x, uv.y, p3))
			continue;
		    const ON_2dPoint q(uv.x, uv.y);
		    if (trim_moves) {
			const ON_3dPoint ramped = p3 + (1.0 - frac) * ds + frac * de;
			moving_uvs.push_back(q);
			constraints.push_back({q, ramped, 15.0});
		    } else {
			fixed_uvs.push_back(q);
			constraints.push_back({q, p3, 10.0});
		    }
		}
	    }
	}

	const int min_spans = std::max(sA_new->SpanCount(0), sA_new->SpanCount(1));
	auto_refine_neighbor_knots(*nsB, moving_uvs, fixed_uvs, min_spans);
	if (!solve_surface_constraints(*nsB, constraints, true))
	    return -4;

	if (!replace_face_surface(work, fB, std::move(nsB)))
	    return -4;
	deformed_faces.insert(face_B);
    }

    /* Pin any 3rd faces incident to moved corner vertices so corners stay
     * closed, and mark their incident edges for 3D curve rebuild. */
    if (!moved_verts.empty()) {
	std::map<int, std::vector<std::pair<ON_2dPoint, ON_3dPoint>>> third_pins;
	for (const auto &mv : moved_verts) {
	    const int vi = mv.first;
	    work.m_V[vi].point = mv.second;
	    const ON_BrepVertex &v = work.m_V[vi];
	    for (int i = 0; i < v.m_ei.Count(); ++i) {
		const int ei = v.m_ei[i];
		const ON_BrepEdge &e = work.m_E[ei];
		if (!ssi_resolved_edges.count(ei))
		    edges_to_rebuild.insert(ei);
		for (int j = 0; j < e.m_ti.Count(); ++j) {
		    const ON_BrepTrim &tr = work.m_T[e.m_ti[j]];
		    const int fi = tr.FaceIndexOf();
		    if (fi < 0 || deformed_faces.count(fi) || !tr.ProxyCurve())
			continue;
		    const bool at_start = (e.m_vi[0] == vi) ? (tr.m_bRev3d == 0) : (tr.m_bRev3d != 0);
		    const ON_3dPoint uv = at_start ? tr.PointAtStart() : tr.PointAtEnd();
		    third_pins[fi].push_back({ON_2dPoint(uv.x, uv.y), mv.second});
		}
	    }
	}

	for (const auto &tp : third_pins) {
	    const int fi = tp.first;
	    ON_BrepFace &fC = work.m_F[fi];
	    const ON_Surface *sC_orig = fC.SurfaceOf();
	    if (!sC_orig)
		continue;
	    std::unique_ptr<ON_NurbsSurface> nsC(new ON_NurbsSurface);
	    if (!sC_orig->GetNurbForm(*nsC))
		continue;

	    std::vector<ON_2dPoint> moving_uvs, fixed_uvs;
	    std::vector<SurfConstraint> constraints;
	    for (const auto &pin : tp.second) {
		moving_uvs.push_back(pin.first);
		constraints.push_back({pin.first, pin.second, 25.0});
	    }
	    for (int li = 0; li < fC.m_li.Count(); ++li) {
		const ON_BrepLoop &lp = work.m_L[fC.m_li[li]];
		for (int k = 0; k < lp.m_ti.Count(); ++k) {
		    const ON_BrepTrim &tr = work.m_T[lp.m_ti[k]];
		    if (!tr.ProxyCurve() || tr.m_ei < 0)
			continue;
		    const ON_BrepEdge &te = work.m_E[tr.m_ei];
		    const int vs = tr.m_bRev3d ? te.m_vi[1] : te.m_vi[0];
		    const int ve = tr.m_bRev3d ? te.m_vi[0] : te.m_vi[1];
		    const auto its = moved_verts.find(vs);
		    const auto ite = moved_verts.find(ve);
		    const bool trim_moves = (its != moved_verts.end() || ite != moved_verts.end());
		    /* If this edge was already deformed on an adjacent face_B,
		     * match face_B's new surface along this trim directly! */
		    const ON_BrepTrim *other_tr = nullptr;
		    if (trim_moves && te.m_ti.Count() == 2) {
			const int oti = (te.m_ti[0] == tr.m_trim_index) ? te.m_ti[1] : te.m_ti[0];
			const int ofi = work.m_T[oti].FaceIndexOf();
			if (ofi >= 0 && deformed_faces.count(ofi))
			    other_tr = &work.m_T[oti];
		    }
		    for (int s = 1; s < 32; ++s) {
			const double frac = static_cast<double>(s) / 32.0;
			ON_3dPoint uv, p3;
			if (!tr.EvPoint(tr.Domain().ParameterAt(frac), uv) ||
				!sC_orig->EvPoint(uv.x, uv.y, p3))
			    continue;
			const ON_2dPoint q(uv.x, uv.y);
			if (other_tr && other_tr->SurfaceOf()) {
			    const double ofrac = (tr.m_bRev3d == other_tr->m_bRev3d) ? frac : (1.0 - frac);
			    ON_3dPoint ouv, op3;
			    if (other_tr->EvPoint(other_tr->Domain().ParameterAt(ofrac), ouv) &&
				    other_tr->SurfaceOf()->EvPoint(ouv.x, ouv.y, op3)) {
				moving_uvs.push_back(q);
				constraints.push_back({q, op3, 25.0});
				continue;
			    }
			}
			if (trim_moves)
			    continue;
			fixed_uvs.push_back(q);
			constraints.push_back({q, p3, 10.0});
		    }
		}
	    }
	    int min_spans_c = 1;
	    for (int dfi : deformed_faces) {
		const ON_Surface *dsrf = work.m_F[dfi].SurfaceOf();
		if (dsrf)
		    min_spans_c = std::max(min_spans_c, std::max(dsrf->SpanCount(0), dsrf->SpanCount(1)));
	    }
	    auto_refine_neighbor_knots(*nsC, moving_uvs, fixed_uvs, min_spans_c);
	    if (solve_surface_constraints(*nsC, constraints, true))
		replace_face_surface(work, fC, std::move(nsC));
	}
    }

    /* Rebuild all affected 3D edge curves from their deformed trims. */
    for (int ei : edges_to_rebuild) {
	const ON_BrepEdge &e = work.m_E[ei];
	if (e.m_ti.Count() < 1)
	    continue;
	int pref_ti = e.m_ti[0];
	for (int j = 0; j < e.m_ti.Count(); ++j) {
	    if (work.m_T[e.m_ti[j]].FaceIndexOf() == edited_face) {
		pref_ti = e.m_ti[j];
		break;
	    }
	}
	rebuild_edge_from_trim(work, ei, pref_ti);
    }

    work.CullUnused2dCurves();
    work.CullUnused3dCurves();
    refresh_brep_flags(work);

    if (!validate_topology_preserved(*brep, work)) {
	bu_log("brep_translate_scv: move rejected (would invert or break manifold topology)\n");
	return -4;
    }

    *brep = work;
    return 0;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
