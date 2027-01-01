/*                       R E P A I R . C P P
 * BRL-CAD
 *
 * Copyright (c) 2020-2026 United States Government as represented by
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
/** @file libged/brep/repair.cpp
 *
 * LIBGED brep repair subcommand implementation - attempt various
 * types of repairs to brep data.
 *
 */

#include "common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <utility>
#include <vector>

#include <Eigen/Dense>

#include "bg/pca.h"
#include "bn/tol.h"
#include "bu/opt.h"
#include "brep/intersect.h"
#include "brep/pullback.h"
#include "./ged_brep.h"

static bool
lift_trim_point(const ON_BrepTrim &trim, const ON_Surface &surface, double param, ON_3dPoint &point)
{
    ON_3dPoint uv;
    return trim.EvPoint(param, uv) && uv.IsValid() &&
	surface.EvPoint(uv.x, uv.y, point) && point.IsValid();
}

static bool
loft_trim_span(ON_NurbsCurve &curve, const ON_BrepTrim &trim, const ON_Surface &surface,
	const ON_Interval &span, int depth, int &segments_left)
{
    constexpr int cubic_order = 4;
    constexpr int check_steps = 12;
    constexpr int max_depth = 10;
    constexpr double fit_tolerance = BN_TOL_DIST / 4;
    if (!span.IsIncreasing() || !segments_left)
	return false;

    ON_3dPointArray samples;
    for (int sample = 0; sample < cubic_order; ++sample) {
	ON_3dPoint point;
	if (!lift_trim_point(trim, surface, span.ParameterAt(double(sample) / (cubic_order - 1)), point))
	    return false;
	samples.Append(point);
    }

    ON_BezierCurve bezier;
    if (!bezier.Loft(samples))
	return false;
    ON_NurbsCurve segment(bezier);
    bool fits = segment.IsValid();
    for (int sample = 1; fits && sample < check_steps; ++sample) {
	const double fraction = double(sample) / check_steps;
	ON_3dPoint point;
	ON_3dPoint fitted;
	if (!lift_trim_point(trim, surface, span.ParameterAt(fraction), point))
	    return false;
	fits = segment.EvPoint(fraction, fitted) && fitted.IsValid() && fitted.DistanceTo(point) <= fit_tolerance;
    }
    if (fits) {
	--segments_left;
	return segment.SetDomain(span.Min(), span.Max()) && curve.Append(segment);
    }

    return depth < max_depth &&
	loft_trim_span(curve, trim, surface, ON_Interval(span.Min(), span.Mid()), depth + 1, segments_left) &&
	loft_trim_span(curve, trim, surface, ON_Interval(span.Mid(), span.Max()), depth + 1, segments_left);
}

static bool
loft_trim(ON_NurbsCurve &curve, const ON_BrepTrim &trim, const ON_Surface &surface,
	int max_segments = 1024)
{
    int segments_left = max_segments;
    const int span_count = trim.SpanCount();
    if (span_count < 1 || span_count > max_segments)
	return false;
    std::vector<double> spans(span_count + 1);
    if (!trim.GetSpanVector(spans.data()))
	return false;
    for (int span = 0; span < span_count; ++span) {
	if (!loft_trim_span(curve, trim, surface, ON_Interval(spans[span], spans[span + 1]), 0, segments_left))
	    return false;
    }
    return (!trim.m_bRev3d || curve.Reverse()) && curve.IsValid();
}

static bool
curve_samples_match(const ON_NurbsCurve &source, const ON_NurbsCurve &target, double tolerance)
{
    constexpr int checks_per_span = 4;
    const int span_count = source.SpanCount();
    if (span_count < 1)
	return false;
    std::vector<double> spans(static_cast<size_t>(span_count) + 1);
    if (!source.GetSpanVector(spans.data()))
	return false;

    const ON_Interval source_domain = source.Domain();
    const ON_Interval target_domain = target.Domain();
    if (source.PointAtStart().DistanceTo(target.PointAtStart()) > tolerance ||
	source.PointAtEnd().DistanceTo(target.PointAtEnd()) > tolerance)
	return false;

    for (int span = 0; span < span_count; ++span) {
	const ON_Interval interval(spans[span], spans[span + 1]);
	for (int sample = 0; sample < checks_per_span; ++sample) {
	    const double param = interval.ParameterAt(double(sample) / checks_per_span);
	    ON_3dPoint point;
	    ON_3dPoint other;
	    if (!source.EvPoint(param, point) || !point.IsValid())
		return false;
	    double other_param = target_domain.ParameterAt(source_domain.NormalizedParameterAt(param));
	    if (target.EvPoint(other_param, other) && other.IsValid() && other.DistanceTo(point) <= tolerance)
		continue;
	    if (!ON_NurbsCurve_GetClosestPoint(&other_param, &target, point, tolerance))
		return false;
	}
    }
    return true;
}

static bool
curves_match(const ON_NurbsCurve &first, const ON_NurbsCurve &second, double tolerance)
{
    return curve_samples_match(first, second, tolerance) && curve_samples_match(second, first, tolerance);
}

static double
repair_tolerance(double stored_tolerance)
{
    return ON_IsValid(stored_tolerance) ? std::max(BN_TOL_DIST, stored_tolerance) : BN_TOL_DIST;
}

static const char *
repair_edge(ON_Brep &brep, int edge_index, int &repaired)
{
    ON_BrepEdge &edge = brep.m_E[edge_index];
    const double tolerance = repair_tolerance(edge.m_tolerance);
    ON_NurbsCurve existing;

    bool keep_existing = edge.ProxyCurve() && edge.Dimension() == 3 && brep.IsValidEdge(edge_index, nullptr) &&
	edge.GetNurbForm(existing) && existing.IsValid();
    bool trims_agree = true;
    std::unique_ptr<ON_NurbsCurve> replacement;
    for (int trim_pos = 0; trim_pos < edge.m_ti.Count(); ++trim_pos) {
	const int trim_index = edge.m_ti[trim_pos];
	if (trim_index < 0 || trim_index >= brep.m_T.Count())
	    return "invalid trim index";
	const ON_BrepTrim &trim = brep.m_T[trim_index];
	const ON_Surface *surface = trim.SurfaceOf();
	const int curve_index = trim.TrimCurveIndexOf();
	if (trim.m_ei != edge_index || !surface || !surface->IsValid() || curve_index < 0 ||
	    !trim.ProxyCurve() || trim.ProxyCurve() != brep.m_C2[curve_index] || trim.Dimension() != 2 || !trim.IsValid())
	    continue;

	std::unique_ptr<ON_NurbsCurve> lifted(new ON_NurbsCurve);
	if (!loft_trim(*lifted, trim, *surface))
	    return "could not approximate an associated trim within tolerance";
	keep_existing = keep_existing && curves_match(existing, *lifted, tolerance);
	if (!replacement)
	    replacement = std::move(lifted);
	else
	    trims_agree = trims_agree && curves_match(*replacement, *lifted, tolerance);
    }

    if (!replacement)
	return "no usable 2D trim and surface";
    if (keep_existing)
	return nullptr;
    if (!trims_agree)
	return "associated trims disagree in 3D";

    for (int end = 0; end < 2; ++end) {
	const int vertex_index = edge.m_vi[end];
	if (vertex_index < 0 || vertex_index >= brep.m_V.Count())
	    return "invalid endpoint vertex index";
	const ON_BrepVertex &vertex = brep.m_V[vertex_index];
	const ON_3dPoint endpoint = end ? replacement->PointAtEnd() : replacement->PointAtStart();
	if (!vertex.point.IsValid() || endpoint.DistanceTo(vertex.point) > repair_tolerance(vertex.m_tolerance))
	    return "lifted trim does not meet an endpoint vertex";
    }

    const ON_Interval domain = edge.Domain();
    if (domain.IsIncreasing() && !replacement->SetDomain(domain.Min(), domain.Max()))
	return "could not preserve edge domain";
    const int curve_index = brep.AddEdgeCurve(replacement.get());
    if (curve_index < 0)
	return "could not add replacement curve";
    replacement.release();
    if (!edge.ChangeEdgeCurve(curve_index))
	return "could not assign replacement curve";
    edge.m_tolerance = tolerance;
    if (!brep.IsValidEdge(edge_index, nullptr))
	return "replacement did not produce a valid edge";
    ++repaired;
    return nullptr;
}

static bool
snap_trim_endpoint_2d(ON_Brep &brep, ON_BrepTrim &trim, bool at_end, const ON_2dPoint &target_uv)
{
    const ON_Curve *c2 = trim.TrimCurveOf();
    if (!c2)
	return false;
    std::unique_ptr<ON_NurbsCurve> nc(c2->NurbsCurve());
    if (!nc || !nc->IsValid() || nc->Dimension() != 2)
	return false;
    if (at_end) {
	if (!nc->SetEndPoint(ON_3dPoint(target_uv.x, target_uv.y, 0.0)))
	    return false;
    } else {
	if (!nc->SetStartPoint(ON_3dPoint(target_uv.x, target_uv.y, 0.0)))
	    return false;
    }
    const int c2i = brep.AddTrimCurve(nc.get());
    if (c2i < 0)
	return false;
    nc.release();
    if (!trim.ChangeTrimCurve(c2i))
	return false;
    brep.SetTrimBoundingBox(trim, false);
    brep.SetTrimIsoFlags(trim);
    return true;
}

/* All trace parameters run in edge direction.  Compare loci before
 * constructing a fit: equal parameter fractions need not correspond. */
static bool
trim_locus(ON_NurbsCurve &trace, const ON_BrepTrim &trim, const ON_Surface &surface)
{
    /* loft_trim appends spans. Discard any pre-fit trace first. */
    trace.Destroy();
    /* Imported pcurves can have thousands of short knot spans. */
    constexpr int trace_segment_limit = 2048;
    /* Keep the actual knots of isoparametric boundaries. A short
     * surface span can be invisible to sampling the 2D trim alone. */
    const ON_3dPoint a = trim.PointAtStart();
    const ON_3dPoint b = trim.PointAtEnd();
    if (!a.IsValid() || !b.IsValid())
	return false;
    const int dir = EQUAL(a.y, b.y) ? 0 : 1;
    if (!EQUAL(a[1-dir], b[1-dir]) ||
	    EQUAL(a[dir], b[dir]) || !trim.IsLinear(ON_ZERO_TOLERANCE))
	return loft_trim(trace, trim, surface, trace_segment_limit);
    std::unique_ptr<ON_Curve> iso(surface.IsoCurve(dir, a[1-dir]));
    ON_Interval range(std::min(a[dir], b[dir]), std::max(a[dir], b[dir]));
    if (!iso || !iso->Trim(range) || !iso->GetNurbForm(trace)) {
	trace.Destroy();
	return loft_trim(trace, trim, surface, trace_segment_limit);
    }
    const bool reverse = (a[dir] > b[dir]) != bool(trim.m_bRev3d);
    return (!reverse || trace.Reverse()) && trace.IsValid();
}

static bool
trim_matches_edge_3d(const ON_BrepTrim &trim, const ON_Surface &surface,
	const ON_BrepEdge &edge, double tolerance)
{
    constexpr int num_samples = 12;
    const ON_Interval tdom = trim.Domain();
    const ON_Interval edom = edge.Domain();
    if (!tdom.IsIncreasing() || !edom.IsIncreasing())
	return false;
    ON_NurbsCurve edge_nc;
    if (!edge.GetNurbForm(edge_nc) || !edge_nc.IsValid())
	return false;

    for (int i = 0; i <= num_samples; ++i) {
	const double frac = static_cast<double>(i) / num_samples;
	const double tp = tdom.ParameterAt(frac);
	ON_3dPoint p3;
	if (!lift_trim_point(trim, surface, tp, p3))
	    return false;
	const double efrac = trim.m_bRev3d ? (1.0 - frac) : frac;
	const double ep = edom.ParameterAt(efrac);
	ON_3dPoint pe;
	if (edge.EvPoint(ep, pe) && pe.IsValid() && pe.DistanceTo(p3) <= tolerance)
	    continue;
	double closest_t = ep;
	if (!ON_NurbsCurve_GetClosestPoint(&closest_t, &edge_nc, p3, tolerance))
	    return false;
    }
    return true;
}

static const char *
repair_pcurve(ON_Brep &brep, int trim_index, int &repaired)
{
    if (trim_index < 0 || trim_index >= brep.m_T.Count())
	return "invalid trim index";
    ON_BrepTrim &trim = brep.m_T[trim_index];
    if (trim.m_trim_index == -1 || trim.m_type == ON_BrepTrim::singular ||
	    trim.m_type == ON_BrepTrim::seam)
	return nullptr;
    if (trim.m_ei < 0 || trim.m_ei >= brep.m_E.Count())
	return "trim has no valid edge";
    const ON_BrepEdge &edge = brep.m_E[trim.m_ei];
    const ON_Surface *surface = trim.SurfaceOf();
    if (!surface || !surface->IsValid())
	return "trim has no valid surface";
    if (!edge.ProxyCurve() || edge.Dimension() != 3)
	return "associated 3D edge curve is invalid";

    const double tol = repair_tolerance(std::max(edge.m_tolerance,
	    std::max(trim.m_tolerance[0], trim.m_tolerance[1])));
    if (trim.ProxyCurve() && trim.Dimension() == 2 &&
	    brep.IsValidTrim(trim_index, nullptr) &&
	    trim_matches_edge_3d(trim, *surface, edge, tol))
	return nullptr;

    std::string fail_msg;
    std::unique_ptr<ON_Curve> pulled(
	    brlcad::pullback_curve(surface, &edge, tol, 1.0e-3, &fail_msg));
    if (!pulled || !pulled->IsValid() || pulled->Dimension() != 2)
	return "pullback_curve failed for edge";
    if (trim.m_bRev3d && !pulled->Reverse())
	return "could not reverse pulled 2D trim curve";

    /* A fresh pullback may land on a different copy of a periodic
     * seam, or open a small gap despite passing the 3D distance test.
     * Keep existing loop joins that already meet the edge endpoints. */
    if (trim.ProxyCurve() && trim.Dimension() == 2 && trim.Loop()) {
	const double edge_tol = repair_tolerance(edge.m_tolerance);
	bool constrained = false;
	for (bool end : {false, true}) {
	    const int adjacent = end ? brep.NextTrim(trim_index) : brep.PrevTrim(trim_index);
	    const ON_BrepTrim *neighbor = brep.Trim(adjacent);
	    if (!neighbor || !neighbor->ProxyCurve())
		continue;
	    const ON_3dPoint uv = end ? trim.PointAtEnd() : trim.PointAtStart();
	    const ON_3dPoint join = end ? neighbor->PointAtStart() : neighbor->PointAtEnd();
	    const ON_3dPoint vertex = end != trim.m_bRev3d ? edge.PointAtEnd() : edge.PointAtStart();
	    ON_3dPoint point;
	    if (!uv.IsValid() || !join.IsValid() || uv.DistanceTo(join) > ON_ZERO_TOLERANCE ||
		    !surface->EvPoint(uv.x, uv.y, point) || !point.IsValid() ||
		    !vertex.IsValid() || point.DistanceTo(vertex) > edge_tol)
		continue;
	    if (!(end ? pulled->SetEndPoint(uv) : pulled->SetStartPoint(uv)))
		return "could not preserve a trim loop join";
	    constrained = true;
	}
	if (constrained) {
	    ON_BrepTrim candidate;
	    candidate.SetProxyCurve(pulled.get());
	    candidate.m_bRev3d = trim.m_bRev3d;
	    ON_NurbsCurve trace;
	    if (!trim_locus(trace, candidate, *surface) || !brep_curves_coincident(trace, edge, edge_tol))
		return "pullback cannot preserve the trim loop and follow the edge";
	}
    }

    const int old_c2i = trim.m_c2i;
    const int new_c2i = brep.AddTrimCurve(pulled.get());
    if (new_c2i < 0)
	return "could not add pulled 2D trim curve";
    pulled.release();
    if (!trim.ChangeTrimCurve(new_c2i))
	return "could not assign pulled 2D trim curve";

    if (!trim_matches_edge_3d(trim, *surface, edge, std::max(tol, BN_TOL_DIST * 10.0))) {
	if (old_c2i >= 0)
	    trim.ChangeTrimCurve(old_c2i);
	return "pulled 2D trim does not lift back onto 3D edge";
    }

    trim.m_tolerance[0] = tol;
    trim.m_tolerance[1] = tol;
    brep.SetTrimBoundingBox(trim, false);
    brep.SetTrimIsoFlags(trim);
    ++repaired;
    return nullptr;
}

static bool
repair_loop_gaps(ON_Brep &brep, ON_BrepLoop &loop, const ON_Surface &surface, bool &changed)
{
    const int tcnt = loop.m_ti.Count();
    if (tcnt < 1)
	return false;

    const double uspan = surface.Domain(0).Length();
    const double vspan = surface.Domain(1).Length();
    const double max_uv_gap = 0.01 * std::max(uspan, vspan);

    for (int i = 0; i < tcnt; ++i) {
	ON_BrepTrim &prev_t = brep.m_T[loop.m_ti[i]];
	ON_BrepTrim &next_t = brep.m_T[loop.m_ti[(i + 1) % tcnt]];
	if (!prev_t.ProxyCurve() || !next_t.ProxyCurve())
	    continue;

	const ON_3dPoint p_end = prev_t.PointAtEnd();
	const ON_3dPoint p_start = next_t.PointAtStart();
	const double uv_gap = std::hypot(p_end.x - p_start.x, p_end.y - p_start.y);
	if (uv_gap <= 1.0e-9 || uv_gap > max_uv_gap)
	    continue;

	/* Verify the 3D lift points are also close so we never snap across a
	 * genuine periodic seam jump. */
	ON_3dPoint s_end, s_start;
	if (!surface.EvPoint(p_end.x, p_end.y, s_end) ||
		!surface.EvPoint(p_start.x, p_start.y, s_start))
	    continue;
	const double tol3d = std::max(0.5, 10.0 * repair_tolerance(
		std::max(prev_t.m_tolerance[0], next_t.m_tolerance[0])));
	if (s_end.DistanceTo(s_start) > tol3d)
	    continue;

	const ON_2dPoint mid(0.5 * (p_end.x + p_start.x), 0.5 * (p_end.y + p_start.y));
	if (snap_trim_endpoint_2d(brep, prev_t, true, mid) &&
		snap_trim_endpoint_2d(brep, next_t, false, mid))
	    changed = true;
    }
    return true;
}

static const char *
repair_face_loops(ON_Brep &brep, int face_index, int &repaired)
{
    if (face_index < 0 || face_index >= brep.m_F.Count())
	return "invalid face index";
    ON_BrepFace &face = brep.m_F[face_index];
    if (face.m_face_index == -1)
	return nullptr;
    const ON_Surface *surface = face.SurfaceOf();
    if (!surface || !surface->IsValid())
	return "face has no valid surface";

    const int lcnt = face.m_li.Count();
    if (lcnt < 1)
	return "face has no loops";

    bool changed = false;
    for (int li = 0; li < lcnt; ++li) {
	const int loop_index = face.m_li[li];
	if (loop_index < 0 || loop_index >= brep.m_L.Count())
	    return "invalid loop index";
	repair_loop_gaps(brep, brep.m_L[loop_index], *surface, changed);
    }

    brep.SetTrimBoundingBoxes(face, false);

    /* Identify the outermost loop by largest 2D parameter-space bbox area. */
    int best_pos = 0;
    double best_area = -1.0;
    for (int li = 0; li < lcnt; ++li) {
	const ON_BrepLoop &loop = brep.m_L[face.m_li[li]];
	const double du = std::max(0.0, loop.m_pbox.m_max.x - loop.m_pbox.m_min.x);
	const double dv = std::max(0.0, loop.m_pbox.m_max.y - loop.m_pbox.m_min.y);
	const double area = du * dv;
	if (area > best_area) {
	    best_area = area;
	    best_pos = li;
	}
    }
    if (best_pos != 0) {
	const int outer_li = face.m_li[best_pos];
	face.m_li[best_pos] = face.m_li[0];
	face.m_li[0] = outer_li;
	changed = true;
    }

    for (int li = 0; li < lcnt; ++li) {
	ON_BrepLoop &loop = brep.m_L[face.m_li[li]];
	const bool should_be_outer = (li == 0);
	const ON_BrepLoop::TYPE expected_type =
	    should_be_outer ? ON_BrepLoop::outer : ON_BrepLoop::inner;
	const int dir = brep.LoopDirection(loop);
	if ((should_be_outer && dir == -1) || (!should_be_outer && dir == 1)) {
	    brep.FlipLoop(loop);
	    changed = true;
	}
	if (loop.m_type != expected_type) {
	    loop.m_type = expected_type;
	    changed = true;
	}
    }

    if (changed) {
	brep.SetTrimBoundingBoxes(face, false);
	brep.SetTrimIsoFlags(face);
	++repaired;
    }
    return nullptr;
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

static void
set_face_surface(ON_Brep &brep, ON_BrepFace &face, int new_si)
{
    face.m_si = new_si;
    face.SetProxySurface((new_si >= 0 && new_si < brep.m_S.Count()) ? brep.m_S[new_si] : nullptr);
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
	const ON_Interval new_dom(dom.Min() - margin, dom.Max() + margin);
	if (ext->Extend(dir, new_dom))
	    extended = true;
    }
    return extended ? std::move(ext) : nullptr;
}

static bool
trim_curve_subsegment(std::unique_ptr<ON_Curve> &out, const ON_Curve &src,
	double t0, double t1, bool reverse_needed)
{
    const double lo = std::min(t0, t1);
    const double hi = std::max(t0, t1);
    if (hi - lo <= SMALL_FASTF)
	return false;
    std::unique_ptr<ON_Curve> copy(src.DuplicateCurve());
    if (!copy)
	return false;
    if (!copy->Trim(ON_Interval(lo, hi)))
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

static const char *
repair_edge_ssi(ON_Brep &brep, int edge_index, int &repaired)
{
    if (edge_index < 0 || edge_index >= brep.m_E.Count())
	return "invalid edge index";
    ON_BrepEdge &edge = brep.m_E[edge_index];
    if (edge.m_edge_index == -1 || edge.m_ti.Count() != 2)
	return nullptr;

    ON_BrepTrim &t0 = brep.m_T[edge.m_ti[0]];
    ON_BrepTrim &t1 = brep.m_T[edge.m_ti[1]];
    const int fi0 = t0.FaceIndexOf();
    const int fi1 = t1.FaceIndexOf();
    if (fi0 < 0 || fi1 < 0 || fi0 == fi1)
	return nullptr;

    ON_BrepFace &f0 = brep.m_F[fi0];
    ON_BrepFace &f1 = brep.m_F[fi1];
    const ON_Surface *s0 = f0.SurfaceOf();
    const ON_Surface *s1 = f1.SurfaceOf();
    if (!s0 || !s1 || !s0->IsValid() || !s1->IsValid())
	return "adjacent face surface is invalid";

    const double tol = repair_tolerance(edge.m_tolerance);
    if (brep.IsValidEdge(edge_index, nullptr) &&
	    trim_matches_edge_3d(t0, *s0, edge, tol) &&
	    trim_matches_edge_3d(t1, *s1, edge, tol))
	return nullptr;

    if (edge.m_vi[0] < 0 || edge.m_vi[0] >= brep.m_V.Count() ||
	    edge.m_vi[1] < 0 || edge.m_vi[1] >= brep.m_V.Count())
	return "invalid endpoint vertex index";
    const ON_3dPoint v0_pt = brep.m_V[edge.m_vi[0]].point;
    const ON_3dPoint v1_pt = brep.m_V[edge.m_vi[1]].point;
    const ON_3dPoint old_mid = edge.ProxyCurve() ?
	edge.PointAt(edge.Domain().Mid()) : (0.5 * (v0_pt + v1_pt));

    const double ssi_tol = std::max(BN_TOL_DIST, 1.0e-3);
    ON_ClassArray<ON_SSX_EVENT> events;
    ON_Intersect(s0, s1, events, ssi_tol, 2.0 * ssi_tol, ssi_tol);

    std::unique_ptr<ON_Surface> s0_ext, s1_ext;
    bool used_ext0 = false, used_ext1 = false;

    auto find_best_event = [&](const ON_ClassArray<ON_SSX_EVENT> &ev,
	    int &best_idx, double &best_t0, double &best_t1, double &best_err) {
	best_idx = -1;
	best_err = std::numeric_limits<double>::max();
	for (int i = 0; i < ev.Count(); ++i) {
	    const ON_SSX_EVENT &x = ev[i];
	    if ((x.m_type != ON_SSX_EVENT::ssx_transverse &&
		    x.m_type != ON_SSX_EVENT::ssx_tangent) ||
		    !x.m_curve3d || !x.m_curveA || !x.m_curveB)
		continue;
	    ON_NurbsCurve nc3;
	    if (!x.m_curve3d->GetNurbForm(nc3) || !nc3.IsValid())
		continue;
	    double p0 = 0.0, p1 = 0.0;
	    if (!ON_NurbsCurve_GetClosestPoint(&p0, &nc3, v0_pt) ||
		    !ON_NurbsCurve_GetClosestPoint(&p1, &nc3, v1_pt))
		continue;
	    if (std::fabs(p1 - p0) <= SMALL_FASTF)
		continue;
	    const double d0 = nc3.PointAt(p0).DistanceTo(v0_pt);
	    const double d1 = nc3.PointAt(p1).DistanceTo(v1_pt);
	    const double dm = nc3.PointAt(0.5 * (p0 + p1)).DistanceTo(old_mid);
	    const double err = std::max(d0, d1) + 0.25 * dm;
	    if (err < best_err) {
		best_err = err;
		best_idx = i;
		best_t0 = p0;
		best_t1 = p1;
	    }
	}
    };

    int best_idx = -1;
    double best_t0 = 0.0, best_t1 = 0.0, best_err = 0.0;
    find_best_event(events, best_idx, best_t0, best_t1, best_err);

    const double max_accept_err = std::max(2.0, 0.25 * v0_pt.DistanceTo(v1_pt));
    if (best_idx < 0 || best_err > max_accept_err) {
	s0_ext = extend_surface_margin(*s0, 0.1);
	s1_ext = extend_surface_margin(*s1, 0.1);
	if (s0_ext || s1_ext) {
	    ON_ClassArray<ON_SSX_EVENT> ext_events;
	    const ON_Surface *q0 = s0_ext ? s0_ext.get() : s0;
	    const ON_Surface *q1 = s1_ext ? s1_ext.get() : s1;
	    ON_Intersect(q0, q1, ext_events, ssi_tol, 2.0 * ssi_tol, ssi_tol);
	    int ext_idx = -1;
	    double et0 = 0.0, et1 = 0.0, eerr = 0.0;
	    find_best_event(ext_events, ext_idx, et0, et1, eerr);
	    if (ext_idx >= 0 && (best_idx < 0 || eerr < best_err)) {
		events = ext_events;
		best_idx = ext_idx;
		best_t0 = et0;
		best_t1 = et1;
		best_err = eerr;
		used_ext0 = (s0_ext != nullptr);
		used_ext1 = (s1_ext != nullptr);
	    }
	}
    }

    if (best_idx < 0 || best_err > max_accept_err)
	return "surface-surface intersection did not produce a matching edge";

    const ON_SSX_EVENT &win = events[best_idx];
    const ON_Interval d3 = win.m_curve3d->Domain();
    const double n0 = d3.NormalizedParameterAt(best_t0);
    const double n1 = d3.NormalizedParameterAt(best_t1);

    std::unique_ptr<ON_Curve> new_c3, new_cA, new_cB;
    if (!trim_curve_subsegment(new_c3, *win.m_curve3d, best_t0, best_t1, false) ||
	    !trim_curve_subsegment(new_cA, *win.m_curveA,
		win.m_curveA->Domain().ParameterAt(n0),
		win.m_curveA->Domain().ParameterAt(n1), t0.m_bRev3d != 0) ||
	    !trim_curve_subsegment(new_cB, *win.m_curveB,
		win.m_curveB->Domain().ParameterAt(n0),
		win.m_curveB->Domain().ParameterAt(n1), t1.m_bRev3d != 0))
	return "could not extract trimmed SSI curve segments";

    if (used_ext0 && s0_ext) {
	const int new_si = brep.AddSurface(s0_ext.get());
	if (new_si >= 0) {
	    s0_ext.release();
	    set_face_surface(brep, f0, new_si);
	}
    }
    if (used_ext1 && s1_ext) {
	const int new_si = brep.AddSurface(s1_ext.get());
	if (new_si >= 0) {
	    s1_ext.release();
	    set_face_surface(brep, f1, new_si);
	}
    }

    const int c3i = brep.AddEdgeCurve(new_c3.get());
    const int cAi = brep.AddTrimCurve(new_cA.get());
    const int cBi = brep.AddTrimCurve(new_cB.get());
    if (c3i < 0 || cAi < 0 || cBi < 0)
	return "could not add SSI replacement curves";
    new_c3.release();
    new_cA.release();
    new_cB.release();

    if (!edge.ChangeEdgeCurve(c3i) || !t0.ChangeTrimCurve(cAi) || !t1.ChangeTrimCurve(cBi))
	return "could not assign SSI replacement curves";

    edge.m_tolerance = std::max(tol, ssi_tol);
    t0.m_tolerance[0] = t0.m_tolerance[1] = edge.m_tolerance;
    t1.m_tolerance[0] = t1.m_tolerance[1] = edge.m_tolerance;
    brep.SetTrimBoundingBox(t0, false);
    brep.SetTrimBoundingBox(t1, false);
    brep.SetTrimIsoFlags(t0);
    brep.SetTrimIsoFlags(t1);
    ++repaired;
    return nullptr;
}

/* -----------------------------------------------------------------------
 * Geometric minimal-adjustment repairs:
 *   FILL  — Ruled fill strip across open/naked edge pairs (NewRuledFace)
 *   SNAP  — Localized NURBS boundary CV fit via Eigen regularized LSQ
 *   PATCH — Irreparable face replacement (ruled / Coons / thin-plate NURBS)
 * ---------------------------------------------------------------------- */

static bool
add_ruled_fill_for_pair(ON_Brep &brep, int eA_idx, int eB_idx)
{
    if (eA_idx < 0 || eA_idx >= brep.m_E.Count() ||
	    eB_idx < 0 || eB_idx >= brep.m_E.Count() || eA_idx == eB_idx)
	return false;

    const ON_BrepEdge &eA = brep.m_E[eA_idx];
    const ON_BrepEdge &eB = brep.m_E[eB_idx];
    if (eA.m_edge_index == -1 || eB.m_edge_index == -1 ||
	    eA.m_ti.Count() != 1 || eB.m_ti.Count() != 1)
	return false;
    if (!eA.ProxyCurve() || !eB.ProxyCurve() || !brep.Trim(eA.m_ti[0]) || !brep.Trim(eB.m_ti[0]))
	return false;

    /* Orient the south edge opposite its existing trim. */
    const bool bRevA = (brep.m_T[eA.m_ti[0]].m_bRev3d == 0);
    /* NewRuledFace expects both curves in the surface u direction.
     * It reverses the north trim when constructing the loop. */
    const ON_3dPoint a0 = bRevA ? eA.PointAtEnd() : eA.PointAtStart();
    const ON_3dPoint a1 = bRevA ? eA.PointAtStart() : eA.PointAtEnd();
    const ON_3dPoint b0 = eB.PointAtStart();
    const ON_3dPoint b1 = eB.PointAtEnd();
    const double opposite = a0.DistanceTo(b1) + a1.DistanceTo(b0);
    const double parallel_dist = a0.DistanceTo(b0) + a1.DistanceTo(b1);
    const bool bRevB = opposite < parallel_dist;

    return brep.NewRuledFace(eA, bRevA, eB, bRevB) != nullptr;
}

static const char *
repair_fill_auto(ON_Brep &brep, int &repaired)
{
    std::vector<int> naked;
    for (int i = 0; i < brep.m_E.Count(); ++i) {
	const ON_BrepEdge &e = brep.m_E[i];
	if (e.m_edge_index != -1 && e.m_ti.Count() == 1 && e.ProxyCurve())
	    naked.push_back(i);
    }
    if (naked.size() < 2)
	return nullptr;

    const ON_BoundingBox bbox = brep.BoundingBox();
    const double diag = bbox.Diagonal().Length();
    if (diag <= SMALL_FASTF)
	return nullptr;
    const double max_gap = 0.1 * diag;

    std::set<int> used;
    for (size_t i = 0; i < naked.size(); ++i) {
	const int eA_idx = naked[i];
	if (used.count(eA_idx))
	    continue;
	const ON_BrepEdge &eA = brep.m_E[eA_idx];
	const ON_3dPoint a_mid = eA.PointAt(eA.Domain().Mid());
	const double a_len = eA.PointAtStart().DistanceTo(eA.PointAtEnd());

	int best_B = -1;
	double best_dist = max_gap;
	for (size_t j = i + 1; j < naked.size(); ++j) {
	    const int eB_idx = naked[j];
	    if (used.count(eB_idx))
		continue;
	    const ON_BrepEdge &eB = brep.m_E[eB_idx];
	    if (brep.m_T[eA.m_ti[0]].FaceIndexOf() == brep.m_T[eB.m_ti[0]].FaceIndexOf())
		continue;
	    const double d_mid = a_mid.DistanceTo(eB.PointAt(eB.Domain().Mid()));
	    const double b_len = eB.PointAtStart().DistanceTo(eB.PointAtEnd());
	    const double ref_len = std::max(a_len, b_len);
	    if (d_mid < best_dist && (ref_len <= SMALL_FASTF || d_mid < ref_len)) {
		best_dist = d_mid;
		best_B = eB_idx;
	    }
	}
	if (best_B >= 0 && add_ruled_fill_for_pair(brep, eA_idx, best_B)) {
	    used.insert(eA_idx);
	    used.insert(best_B);
	    ++repaired;
	}
    }
    return nullptr;
}

namespace {

struct seam_station {
    double length;
    double parameter;
};

/* Approximate inverse arc length on the directed lift. Check linear
 * interpolation error even on straight spans with nonuniform speed. */
static bool
append_stations(std::vector<seam_station> &stations, const ON_NurbsCurve &trace,
	const ON_Interval &span, int depth = 0)
{
    constexpr size_t max_stations = 16384;
    constexpr int max_depth = 16;
    constexpr int subdivisions = 4;
    constexpr double interpolation_tol = BN_TOL_DIST / 8;
    const ON_Line chord(trace.PointAt(span.Min()), trace.PointAt(span.Max()));
    if (stations.size() >= max_stations || !span.IsIncreasing() ||
	    !chord.from.IsValid() || !chord.to.IsValid())
	return false;
    for (int k = 1; k < subdivisions; ++k) {
	const double f = double(k) / subdivisions;
	const ON_3dPoint p = trace.PointAt(span.ParameterAt(f));
	if (!p.IsValid())
	    return false;
	if (p.DistanceTo(chord.PointAt(f)) > interpolation_tol)
	    return depth < max_depth &&
		append_stations(stations, trace, ON_Interval(span.Min(), span.Mid()), depth + 1) &&
		append_stations(stations, trace, ON_Interval(span.Mid(), span.Max()), depth + 1);
    }
    if (chord.Length() <= ON_ZERO_TOLERANCE)
	return false;
    stations.push_back({stations.back().length + chord.Length(), span.Max()});
    return true;
}

struct seam_side {
    const ON_BrepTrim &trim;
    ON_NurbsCurve trace;
    std::unique_ptr<ON_NurbsSurface> surface;
    std::vector<seam_station> stations;
    std::map<std::pair<int, int>, int> controls;

    explicit seam_side(const ON_BrepTrim &t) : trim(t) {}

    const char *prepare(bool fixed)
    {
	if (!fixed) {
	    surface.reset(new ON_NurbsSurface);
	    /* Conversion with a parameter change would invalidate every
	     * existing pcurve on this face. */
	    const int form = trim.SurfaceOf()->GetNurbForm(*surface);
	    if (form == 2)
		return "NURBS conversion would change trim parameters";
	    if (form != 1 || !surface->IsValid())
		return "could not obtain a valid NURBS surface";
	    if (surface->IsRational())
		for (int i = 0; i < surface->CVCount(0); ++i)
		    for (int j = 0; j < surface->CVCount(1); ++j)
			if (!(surface->Weight(i, j) > 0.0))
			    return "surface has a nonpositive rational weight";
	}
	/* Unlike the exact iso locus, the loft preserves trim speed. */
	ON_NurbsCurve lift;
	if (!loft_trim(lift, trim, *trim.SurfaceOf()))
	    return "could not resolve trim arc length";
	const int count = lift.SpanCount();
	if (count < 1)
	    return "could not resolve trim arc length";
	std::vector<double> knots(count + 1);
	if (!lift.GetSpanVector(knots.data()))
	    return "could not resolve trim arc length";
	stations.push_back({0.0, knots.front()});
	for (int i = 0; i < count; ++i)
	    if (!append_stations(stations, lift, ON_Interval(knots[i], knots[i+1])))
		return "could not resolve trim arc length";
	return nullptr;
    }

    bool evaluate(double fraction, ON_3dPoint &uv, ON_3dPoint &point) const
    {
	const double length = fraction * stations.back().length;
	auto b = std::lower_bound(stations.begin() + 1, stations.end(), length,
		[](const seam_station &s, double x) { return s.length < x; });
	if (b == stations.end())
	    return false;
	const seam_station &a = *(b - 1);
	const double t = ON_Interval(a.parameter, b->parameter).ParameterAt(
		(length - a.length) / (b->length - a.length));
	return trim.EvPoint(trim.m_bRev3d ? -t : t, uv) && uv.IsValid() &&
	    trim.SurfaceOf()->EvPoint(uv.x, uv.y, point) && point.IsValid();
    }
};

using seam_row = std::vector<std::pair<int, double>>;

/* With weights fixed, Euclidean CV displacements contribute linearly
 * through the normalized rational basis. */
static bool
seam_basis(seam_side &side, const ON_3dPoint &uv, int &unknowns, seam_row &row)
{
    if (!side.surface)
	return true;
    const ON_NurbsSurface &ns = *side.surface;
    int span[2];
    std::vector<double> basis[2];
    for (int d = 0; d < 2; ++d) {
	const int order = ns.Order(d);
	if (!ns.Domain(d).Includes(uv[d]))
	    return false;
	span[d] = ON_NurbsSpanIndex(order, ns.CVCount(d), ns.Knot(d), uv[d], 0, 0);
	basis[d].resize(size_t(order) * order);
	if (span[d] < 0 || !ON_EvaluateNurbsBasis(order, ns.Knot(d) + span[d], uv[d], basis[d].data()))
	    return false;
    }
    double sum = 0.0;
    for (int i = 0; i < ns.Order(0); ++i) {
	for (int j = 0; j < ns.Order(1); ++j) {
	    const int u = span[0] + i;
	    const int v = span[1] + j;
	    const double value = basis[0][i] * basis[1][j] * ns.Weight(u, v);
	    if (ZERO(value))
		continue;
	    auto entry = side.controls.emplace(std::make_pair(u, v), unknowns);
	    if (entry.second)
		++unknowns;
	    row.emplace_back(entry.first->second, value);
	    sum += value;
	}
    }
    if (!std::isfinite(sum) || ZERO(sum))
	return false;
    for (auto &term : row)
	term.second /= sum;
    return true;
}

struct seam_sample {
    seam_row basis[2];
    ON_3dPoint point[2];
};

static bool
fit_seam(seam_side (&sides)[2], const ON_3dPoint (&vertices)[2])
{
    constexpr int min_intervals = 32;
    constexpr int intervals_per_span = 8;
    constexpr int max_intervals = 1024;
    constexpr int max_controls = 256;
    const int spans = std::max(sides[0].trace.SpanCount(), sides[1].trace.SpanCount());
    if (spans > max_intervals / intervals_per_span)
	return false;
    const int intervals = std::max(min_intervals, intervals_per_span * spans);
    std::vector<seam_sample> samples(intervals + 1);
    int n = 0;
    double max_gap = 0.0;
    for (int k = 0; k <= intervals; ++k) {
	for (int s = 0; s < 2; ++s) {
	    ON_3dPoint uv;
	    if (!sides[s].evaluate(double(k) / intervals, uv, samples[k].point[s]) ||
		    !seam_basis(sides[s], uv, n, samples[k].basis[s]) || n > max_controls)
		return false;
	}
	max_gap = std::max(max_gap, samples[k].point[0].DistanceTo(samples[k].point[1]));
    }
    if (!n || max_gap <= BN_TOL_DIST)
	return false;

    /* One coupled solve minimizes separation. Penalize change in
     * position, tangent and bending on each side independently,
     * so a crease never acquires a cross-edge smoothness condition.
     * Endpoint interpolation is an equality constraint. */
    constexpr double displacement_weight = 1.0e-5;
    constexpr double tangent_weight = 1.0e-3;
    constexpr double bending_weight = 1.0e-2;
    const int constraints = (sides[0].surface && sides[1].surface) ? 4 : 2;
    Eigen::MatrixXd system = Eigen::MatrixXd::Zero(n + constraints, n + constraints);
    Eigen::MatrixXd rhs = Eigen::MatrixXd::Zero(n + constraints, 3);
    system.diagonal().head(n).setConstant(displacement_weight);
    auto penalize = [&](const seam_row &row, double weight) {
	for (const auto &a : row)
	    for (const auto &b : row)
		system(a.first, b.first) += weight * a.second * b.second;
    };
    auto append = [](seam_row &row, const seam_row &other, double factor) {
	for (const auto &term : other)
	    row.emplace_back(term.first, factor * term.second);
    };
    int constraint = n;
    for (int k = 0; k <= intervals; ++k) {
	const seam_sample &sample = samples[k];
	seam_row gap = sample.basis[0];
	append(gap, sample.basis[1], -1.0);
	penalize(gap, 1.0);
	for (const auto &term : gap)
	    for (int d = 0; d < 3; ++d)
		rhs(term.first, d) += term.second * (sample.point[1][d] - sample.point[0][d]);
	for (int s = 0; s < 2; ++s) {
	    if (!sides[s].surface)
		continue;
	    if (!k || k == intervals) {
		for (const auto &term : sample.basis[s])
		    system(term.first, constraint) = system(constraint, term.first) = term.second;
		for (int d = 0; d < 3; ++d)
		    rhs(constraint, d) = vertices[k ? 1 : 0][d] - sample.point[s][d];
		++constraint;
	    }
	    if (k > 0) {
		seam_row difference = sample.basis[s];
		append(difference, samples[k-1].basis[s], -1.0);
		penalize(difference, tangent_weight);
		if (k > 1) {
		    append(difference, samples[k-1].basis[s], -1.0);
		    append(difference, samples[k-2].basis[s], 1.0);
		    penalize(difference, bending_weight);
		}
	    }
	}
    }
    Eigen::FullPivLU<Eigen::MatrixXd> lu(system);
    if (!lu.isInvertible())
	return false;
    const Eigen::MatrixXd delta = lu.solve(rhs);
    if (!delta.allFinite())
	return false;
    /* Positive rational basis functions form a partition of unity.
     * Bound displacement everywhere by capping each Euclidean CV
     * shift, including those with very little support on the seam. */
    constexpr double max_gap_factor = 2.0;
    for (seam_side &side : sides) {
	for (const auto &control : side.controls) {
	    if (delta.row(control.second).norm() > max_gap_factor * max_gap)
		return false;
	    const int u = control.first.first;
	    const int v = control.first.second;
	    ON_4dPoint cv;
	    if (!side.surface->GetCV(u, v, cv))
		return false;
	    for (int d = 0; d < 3; ++d)
		cv[d] += cv.w * delta(control.second, d);
	    if (!side.surface->SetCV(u, v, cv))
		return false;
	}
    }
    return true;
}

static bool
seam_neighbors_preserved(const seam_side &side)
{
    const ON_BrepFace &face = *side.trim.Face();
    for (int i = 0; i < face.m_li.Count(); ++i) {
	const ON_BrepLoop *loop = face.Loop(i);
	if (!loop)
	    return false;
	for (int j = 0; j < loop->m_ti.Count(); ++j) {
	    const ON_BrepTrim *trim = loop->Trim(j);
	    if (!trim || !trim->ProxyCurve())
		return false;
	    if (trim == &side.trim)
		continue;
	    ON_NurbsCurve before, after;
	    if (!trim_locus(before, *trim, *face.SurfaceOf()) ||
		    !trim_locus(after, *trim, *side.surface))
		return false;
	    if (brep_curves_coincident(before, after, BN_TOL_DIST))
		continue;
	    const ON_BrepEdge *edge = trim->Edge();
	    if (!edge || !edge->ProxyCurve())
		return false;
	    if (!brep_curves_coincident(after, *edge, repair_tolerance(edge->m_tolerance)))
		return false;
	}
    }
    return true;
}

static bool
validate_seam_edit(ON_Brep &brep, bool require_solid, struct bu_vls *vls)
{
    ON_wString errors;
    ON_TextLog log(errors);
    if (!brep.IsValid(&log)) {
	const ON_String message(errors);
	bu_vls_printf(vls, "Invalid BRep. No changes written.\n%s", message.Array());
	return false;
    }
    if (require_solid && !brep.IsSolid()) {
	bu_vls_printf(vls, "Repair opened a solid. No changes written.\n");
	return false;
    }
    return true;
}

static bool
seam_trim_agrees(const ON_BrepTrim &trim)
{
    const ON_BrepEdge *edge = trim.Edge();
    const ON_Surface *surface = trim.SurfaceOf();
    ON_NurbsCurve trace;
    if (!edge || !edge->ProxyCurve() || !surface || !trim.ProxyCurve() ||
	    !trim_locus(trace, trim, *surface))
	return false;
    const double tol = repair_tolerance(edge->m_tolerance);
    return trace.PointAtStart().DistanceTo(edge->PointAtStart()) <= tol &&
	trace.PointAtEnd().DistanceTo(edge->PointAtEnd()) <= tol &&
	brep_curves_coincident(trace, *edge, tol);
}

/* Only replace arcs at opposite profile extremes. A short arc can
 * retrace an adjacent trim even when both lift onto their edges.
 * Conservatively require the interior of each arc to be clear of
 * other trim boxes at that level. */
static bool
arcs_bound_strip(const ON_Brep &brep, const ON_BrepLoop &loop,
	const std::set<int> &crossings, int angular)
{
    const int profile = 1 - angular;
    const ON_BoundingBox &box = loop.m_pbox;
    if (box.m_max[profile] - box.m_min[profile] <= ON_ZERO_TOLERANCE)
	return false;
    bool lower = false, upper = false;
    for (int ti : crossings) {
	const ON_BrepTrim &arc = brep.m_T[ti];
	const double level = arc.PointAtStart()[profile];
	lower |= NEAR_EQUAL(level, box.m_min[profile], ON_ZERO_TOLERANCE);
	upper |= NEAR_EQUAL(level, box.m_max[profile], ON_ZERO_TOLERANCE);
	for (int i = 0; i < loop.TrimCount(); ++i) {
	    const ON_BrepTrim &other = *loop.Trim(i);
	    const ON_BoundingBox &bounds = other.m_pbox;
	    if (other.m_trim_index == ti || bounds.m_min[profile] > level + ON_ZERO_TOLERANCE ||
		    bounds.m_max[profile] < level - ON_ZERO_TOLERANCE)
		continue;
	    if (bounds.m_min[angular] < arc.m_pbox.m_max[angular] - ON_ZERO_TOLERANCE &&
		    bounds.m_max[angular] > arc.m_pbox.m_min[angular] + ON_ZERO_TOLERANCE)
		return false;
	}
    }
    return lower && upper;
}

static bool
shift_revolution(ON_Brep &brep, ON_BrepFace &face, const ON_RevSurface &rev, double shift)
{
    const double angle = rev.m_angle.Min() - ON_2PI * shift / rev.m_t.Length();
    std::unique_ptr<ON_RevSurface> moved(ON_RevSurface::New(rev));
    if (!moved || !moved->SetAngleRadians(angle, angle + ON_2PI) || !moved->IsValid())
	return false;
    const int si = brep.AddSurface(moved.get());
    if (si < 0)
	return false;
    moved.release();
    set_face_surface(brep, face, si);
    face.DestroyMesh(ON::any_mesh);
    face.ClearBoundingBox();
    return true;
}

static bool
install_pcurve(ON_Brep &brep, ON_BrepTrim &trim, std::unique_ptr<ON_Curve> curve)
{
    if (!curve->SetDomain(trim.Domain().Min(), trim.Domain().Max()) || !curve->IsValid())
	return false;
    const int ci = brep.AddTrimCurve(curve.get());
    if (ci < 0)
	return false;
    curve.release();
    return trim.ChangeTrimCurve(ci);
}

static bool
set_linear_pcurve(ON_Brep &brep, ON_BrepTrim &trim, const ON_2dPoint &a, const ON_2dPoint &b)
{
    return install_pcurve(brep, trim, std::make_unique<ON_LineCurve>(a, b));
}

static bool
translate_pcurve(ON_Brep &brep, ON_BrepTrim &trim, const ON_3dVector &shift)
{
    std::unique_ptr<ON_Curve> curve(trim.DuplicateCurve());
    return curve && curve->Translate(shift) && install_pcurve(brep, trim, std::move(curve));
}

static const char *
check_relocated_loop(const ON_BrepLoop &loop)
{
    const int count = loop.TrimCount();
    /* Check naked edges too, which a shared-edge check would miss. */
    for (int i = 0; i < count; ++i) {
	const ON_BrepTrim &trim = *loop.Trim(i);
	const ON_BrepTrim &next = *loop.Trim((i + 1) % count);
	if (trim.PointAtEnd().DistanceTo(next.PointAtStart()) > ON_ZERO_TOLERANCE)
	    return "relocated loop has an open join";
	for (int end = 0; end < 2; ++end) {
	    const ON_BrepVertex *vertex = trim.Vertex(end);
	    ON_3dPoint point;
	    if (!vertex || !lift_trim_point(trim, *trim.SurfaceOf(), trim.Domain()[end], point) ||
		    point.DistanceTo(vertex->point) > repair_tolerance(vertex->m_tolerance))
		return "relocated trim misses its endpoint vertex";
	}
	if (trim.m_type == ON_BrepTrim::singular)
	    continue;
	const ON_BrepEdge &edge = *trim.Edge();
	for (int j = 0; j < edge.TrimCount(); ++j)
	    if (!seam_trim_agrees(*edge.Trim(j)))
		return "relocated boundary or its neighbor disagrees with the 3D edge";
    }
    return nullptr;
}

/* A pole on a sphere is a single 3D vertex with an entire interval
 * of longitudes. Some imports close the loop with an extra trip along
 * the cut to a private pole vertex and back. Keep the physical edges
 * in loop order, starting with the edge leaving the shared pole. */
struct pole_sector {
    ON_BrepTrim *connector = nullptr;
    std::vector<ON_BrepTrim *> boundary;
    ON_Sphere sphere;
    double latitude = 0.0;
    int mate = -1;
};

static bool
find_pole_sector(ON_BrepFace &face, pole_sector &sector)
{
    const auto *rev = ON_RevSurface::Cast(face.SurfaceOf());
    ON_BrepLoop *loop = face.OuterLoop();
    if (!rev || rev->m_bTransposed || face.ProxySurfaceIsTransposed() ||
	    !loop || face.LoopCount() != 1 || !rev->IsClosed(0) || !rev->m_t.IsIncreasing() ||
	    !NEAR_EQUAL(rev->m_angle.Length(), ON_2PI, ON_ZERO_TOLERANCE) ||
	    !rev->IsSingular(0) || !rev->IsSingular(2))
	return false;

    int seams = 0;
    const int count = loop->TrimCount();
    for (int i = 0; i < count; ++i) {
	ON_BrepTrim *trim = loop->Trim(i);
	if (!trim->ProxyCurve())
	    return false;
	if (trim->m_type == ON_BrepTrim::mated) {
	    if (!trim->Edge() || trim->Edge()->TrimCount() != 2)
		return false;
	    sector.boundary.push_back(trim);
	} else if (trim->m_type == ON_BrepTrim::seam) {
	    ++seams;
	} else if (trim->m_type == ON_BrepTrim::singular && !sector.connector) {
	    ON_BrepTrim *prev = loop->Trim((i + count - 1) % count);
	    ON_BrepTrim *next = loop->Trim((i + 1) % count);
	    /* Only a private out-and-back edge may be removed. */
	    if (prev->m_type != ON_BrepTrim::seam || next->m_type != ON_BrepTrim::seam ||
		    prev->m_ei != next->m_ei || !prev->Edge() || prev->Edge()->TrimCount() != 2 ||
		    prev->m_bRev3d == next->m_bRev3d || prev->m_vi[0] != next->m_vi[1] ||
		    !trim->Vertex(0) || trim->Vertex(0)->m_ei.Count() != 1)
		return false;
	    sector.connector = trim;
	} else {
	    return false;
	}
    }
    auto &path = sector.boundary;
    if (!sector.connector || seams != 2 || path.size() < 3 || !rev->IsSphere(&sector.sphere))
	return false;

    /* Locate the true pole by geometry and connectivity, independently
     * of which pole the artificial connector used. */
    auto start = path.end();
    for (auto it = path.begin(); it != path.end(); ++it) {
	const ON_BrepVertex *v = (*it)->Vertex(0);
	if (!v || v->m_ei.Count() != 2)
	    continue;
	for (int end = 0; end < 2; ++end) {
	    const double level = rev->Domain(1)[end];
	    if (rev->PointAt(rev->Domain(0).Mid(), level).DistanceTo(v->point) >
		    repair_tolerance(v->m_tolerance))
		continue;
	    if (start != path.end())
		return false;
	    start = it;
	    sector.latitude = level;
	}
    }
    if (start == path.end())
	return false;
    std::rotate(path.begin(), start, path.end());
    for (const auto *trim : {path.front(), path.back()}) {
	const ON_BrepEdge &edge = *trim->Edge();
	const ON_BrepTrim *other = edge.Trim(edge.Trim(0) == trim ? 1 : 0);
	if (other->FaceIndexOf() == face.m_face_index ||
		(sector.mate >= 0 && sector.mate != other->FaceIndexOf()))
	    return false;
	sector.mate = other->FaceIndexOf();
    }
    return !seam_trim_agrees(*path.front()) || !seam_trim_agrees(*path.back());
}

static const char *
rebuild_pole_sector(ON_Brep &brep, pole_sector &sector)
{
    ON_BrepTrim &connector = *sector.connector;
    ON_BrepLoop &loop = *connector.Loop();
    ON_BrepFace &face = *loop.Face();
    const auto &path = sector.boundary;
    const auto &rev = *ON_RevSurface::Cast(face.SurfaceOf());
    const ON_Interval domain = rev.Domain(0);
    /* The intact chain between meridians determines which angular
     * interval to keep. Longitude at the pole itself is arbitrary. */
    ON_2dPoint a(path[1]->PointAtStart()), b(path[path.size()-2]->PointAtEnd());
    const double shift = domain.Mid() - (a.x + b.x) / 2;
    a.x += shift;
    b.x += shift;
    if (!a.IsValid() || !b.IsValid() || !domain.Includes(a.x, true) ||
	    !domain.Includes(b.x, true) || NEAR_EQUAL(a.x, b.x, ON_ZERO_TOLERANCE))
	return "ambiguous longitude interval at pole";
    if (!shift_revolution(brep, face, rev, shift))
	return "could not move the cut clear of the pole sector";
    for (size_t i = 1; i + 1 < path.size(); ++i) {
	ON_BrepTrim &trim = *path[i];
	if (!translate_pcurve(brep, trim, ON_3dVector(shift, 0, 0)))
	    return "could not translate pole sector boundary";
	const ON_BoundingBox &box = trim.m_pbox;
	if (!box.IsValid() || box.m_min.x < std::min(a.x, b.x) - ON_ZERO_TOLERANCE ||
		box.m_max.x > std::max(a.x, b.x) + ON_ZERO_TOLERANCE ||
		!rev.Domain(1).Includes(box.m_min.y, true) || !rev.Domain(1).Includes(box.m_max.y, true))
	    return "boundary crosses a pole or leaves the meridians";
    }

    const ON_2dPoint p(a.x, sector.latitude), q(b.x, sector.latitude);
    if (!set_linear_pcurve(brep, *path.front(), p, a) ||
	    !set_linear_pcurve(brep, *path.back(), b, q) ||
	    !set_linear_pcurve(brep, connector, q, p))
	return "could not rebuild meridians and pole connector";

    const int before = brep.PrevTrim(connector.m_trim_index);
    const int after = brep.NextTrim(connector.m_trim_index);
    if (before < 0 || after < 0)
	return "missing seam trim at pole";
    connector.m_vi[0] = connector.m_vi[1] = path.front()->m_vi[0];
    brep.DeleteTrim(brep.m_T[before], true);
    brep.DeleteTrim(brep.m_T[after], true);
    loop.m_ti.Empty();
    for (const auto *trim : path)
	loop.m_ti.Append(trim->m_trim_index);
    loop.m_ti.Append(connector.m_trim_index);
    /* Reestablish outer winding without changing the sphere normal. */
    if (brep.LoopDirection(loop) < 0)
	brep.FlipLoop(loop);
    if (brep.LoopDirection(loop) != 1 || !brep.SetTrimBoundingBoxes(face, false) ||
	    !brep.SetTrimIsoFlags(face))
	return "invalid pole loop orientation or bounds";
    return nullptr;
}

static const char *
repair_pole_pair(ON_Brep &brep, ON_BrepFace &face, const std::set<int> &faces, int &repaired)
{
    pole_sector first, second;
    if (!find_pole_sector(face, first))
	return nullptr;
    if (!faces.count(first.mate))
	return "select both faces meeting at the pole";
    if (!find_pole_sector(brep.m_F[first.mate], second) || second.mate != face.m_face_index ||
	    first.boundary.front()->m_ei != second.boundary.back()->m_ei ||
	    first.boundary.back()->m_ei != second.boundary.front()->m_ei ||
	    first.boundary.front()->m_vi[0] != second.boundary.front()->m_vi[0] ||
	    first.sphere.Center().DistanceTo(second.sphere.Center()) > ON_ZERO_TOLERANCE ||
	    !NEAR_EQUAL(first.sphere.Radius(), second.sphere.Radius(), ON_ZERO_TOLERANCE))
	return "could not confirm paired spherical sectors";
    for (pole_sector *sector : {&first, &second})
	if (const char *error = rebuild_pole_sector(brep, *sector))
	    return error;

    /* The two sectors must cover opposite sides of the meridians.
     * Checking only the lifted edges would also accept overlapping
     * sectors occupying the same side. */
    const ON_Surface &a = *face.SurfaceOf();
    const ON_Surface &b = *brep.m_F[first.mate].SurfaceOf();
    const ON_3dPoint mid_a = a.PointAt(a.Domain(0).Mid(), a.Domain(1).Mid());
    const ON_3dPoint mid_b = b.PointAt(b.Domain(0).Mid(), b.Domain(1).Mid());
    const ON_3dPoint center = first.sphere.Center();
    if (!mid_a.IsValid() || !mid_b.IsValid() || (mid_a - center) * (mid_b - center) >= 0.0)
	return "pole sectors occupy the same side";
    /* Near a pole even widely separated longitudes can lift to
     * almost the same point. Compare each meridian at the equator
     * as well, where angular disagreement is most visible. */
    for (const auto *trim : {first.boundary.front(), first.boundary.back()}) {
	const ON_BrepEdge &edge = *trim->Edge();
	const ON_BrepTrim &mate = *edge.Trim(edge.Trim(0) == trim ? 1 : 0);
	const ON_3dPoint pa = a.PointAt(trim->PointAtStart().x, a.Domain(1).Mid());
	const ON_3dPoint pb = b.PointAt(mate.PointAtStart().x, b.Domain(1).Mid());
	if (!pa.IsValid() || !pb.IsValid() || pa.DistanceTo(pb) > repair_tolerance(edge.m_tolerance) ||
		(trim->m_bRev3d != face.m_bRev) == (mate.m_bRev3d != mate.Face()->m_bRev))
	    return "pole meridians disagree in longitude or edge orientation";
    }
    for (const pole_sector *sector : {&first, &second})
	if (const char *error = check_relocated_loop(*sector->connector->Loop()))
	    return error;
    repaired += 2;
    return nullptr;
}

/* A full surface of revolution has two copies of its angular cut.
 * A compact patch straddling the cut can acquire long, sometimes
 * oscillating, pcurves between endpoints on opposite copies. Move
 * the cut half a turn away. The angular parameter need not be radians. */
static const char *
repair_revolution_seam(ON_Brep &brep, ON_BrepFace &face, int &repaired)
{
    const ON_RevSurface *rev = ON_RevSurface::Cast(face.SurfaceOf());
    if (!rev || face.ProxySurfaceIsTransposed() || face.LoopCount() != 1 ||
	    !NEAR_EQUAL(rev->m_angle.Length(), ON_2PI, ON_ZERO_TOLERANCE))
	return nullptr;
    const int angular = rev->m_bTransposed ? 1 : 0;
    const int profile = 1 - angular;
    const ON_Interval domain = rev->Domain(angular);
    ON_BrepLoop *loop = face.OuterLoop();
    if (!loop || !rev->IsClosed(angular) || !domain.IsIncreasing())
	return nullptr;

    const double half = domain.Length() / 2;
    std::set<int> crossings;
    const int count = loop->TrimCount();
    for (int i = 0; i < count; ++i) {
	const ON_BrepTrim &trim = *loop->Trim(i);
	/* Explicit seam pairs and pole connectors need a topology edit. */
	if (trim.m_type != ON_BrepTrim::boundary && trim.m_type != ON_BrepTrim::mated)
	    return nullptr;
	if (!trim.ProxyCurve() || !trim.Edge())
	    return "missing pcurve or edge";
	const ON_3dPoint a = trim.PointAtStart(), b = trim.PointAtEnd();
	if (std::abs(a[angular] - b[angular]) > half &&
		NEAR_EQUAL(a[profile], b[profile], ON_ZERO_TOLERANCE) &&
		!seam_trim_agrees(trim))
	    crossings.insert(trim.m_trim_index);
    }
    if (crossings.empty())
	return nullptr;
    if (crossings.size() != 2)
	return "expected two mismatched circular boundaries across the cut";

    if (!shift_revolution(brep, face, *rev, -half))
	return "could not relocate the angular cut";
    auto offset = [half, &domain](double angle) { return angle < domain.Mid() ? half : -half; };
    for (int i = 0; i < count; ++i) {
	ON_BrepTrim &trim = *loop->Trim(i);
	ON_3dPoint a = trim.PointAtStart(), b = trim.PointAtEnd();
	if (crossings.count(trim.m_trim_index)) {
	    /* The short arc is an exact isocurve. Unwrapping individual
	     * control points would retain overshoot in the old pcurve. */
	    a[angular] += offset(a[angular]);
	    b[angular] += offset(b[angular]);
	    if (!set_linear_pcurve(brep, trim, ON_2dPoint(a), ON_2dPoint(b)))
		return "could not install relocated pcurve";
	} else {
	    ON_3dVector shift(0, 0, 0);
	    shift[angular] = offset(a[angular]);
	    if (!translate_pcurve(brep, trim, shift))
		return "could not translate a boundary";
	}
    }

    /* Choosing the short arcs may reverse the outer loop. Reverse
     * the face as well to preserve each oriented use of an edge. */
    if (brep.LoopDirection(*loop) < 0) {
	brep.FlipLoop(*loop);
	face.m_bRev = !face.m_bRev;
    }
    if (brep.LoopDirection(*loop) != 1 || !brep.SetTrimBoundingBoxes(face, false) ||
	    !brep.SetTrimIsoFlags(face))
	return "could not establish outer loop orientation and bounds";
    const ON_BoundingBox &box = loop->m_pbox;
    const ON_Interval height = rev->Domain(profile);
    if (!box.IsValid() || !height.Includes(box.m_min[profile]) || !height.Includes(box.m_max[profile]) ||
	    !domain.Includes(box.m_min[angular], true) ||
	    !domain.Includes(box.m_max[angular], true) ||
	    box.m_max[angular] - box.m_min[angular] >= half)
	return "relocated loop does not occupy a compact angular interval";

    if (const char *error = check_relocated_loop(*loop))
	return error;
    if (!arcs_bound_strip(brep, *loop, crossings, angular))
	return "short arcs do not bound opposite ends of the patch or overlap another trim";
    ++repaired;
    return nullptr;
}

static bool
install_seam_curve(ON_Brep &brep, ON_BrepEdge &edge, const ON_NurbsCurve &trace)
{
    const ON_Interval domain = edge.Domain();
    std::unique_ptr<ON_NurbsCurve> curve(new ON_NurbsCurve(trace));
    if (domain.IsIncreasing() && !curve->SetDomain(domain.Min(), domain.Max()))
	return false;
    const int ci = brep.AddEdgeCurve(curve.get());
    if (ci < 0)
	return false;
    curve.release();
    return edge.ChangeEdgeCurve(ci);
}

/* A uniformly displaced face cannot be recovered by moving a
 * single boundary row. Prefer a rigid correction only when every
 * other affected trim also returns to its own edge. */
static bool
restore_displaced_face(seam_side &side, const ON_BrepEdge &edge)
{
    const ON_3dVector offset = edge.PointAtStart() - side.trace.PointAtStart();
    const double tol = repair_tolerance(edge.m_tolerance);
    if (offset.Length() <= tol ||
	    (side.trace.PointAtEnd() + offset).DistanceTo(edge.PointAtEnd()) > tol)
	return false;
    side.surface.reset(new ON_NurbsSurface);
    ON_NurbsCurve shifted;
    return side.trim.SurfaceOf()->GetNurbForm(*side.surface) == 1 &&
	side.surface->Translate(offset) &&
	trim_locus(shifted, side.trim, *side.surface) &&
	brep_curves_coincident(shifted, edge, tol) &&
	seam_neighbors_preserved(side);
}

static const char *
repair_edge_snap(ON_Brep &brep, int edge_index, int &repaired)
{
    ON_BrepEdge &edge = brep.m_E[edge_index];
    if (edge.m_ti.Count() != 2)
	return nullptr;
    if (!brep.Trim(edge.m_ti[0]) || !brep.Trim(edge.m_ti[1]) ||
	    !brep.Vertex(edge.m_vi[0]) || !brep.Vertex(edge.m_vi[1]))
	return "missing trim or endpoint vertex";
    seam_side sides[] = {seam_side(brep.m_T[edge.m_ti[0]]), seam_side(brep.m_T[edge.m_ti[1]])};
    if (!sides[0].trim.Face() || !sides[1].trim.Face())
	return "missing adjacent face";
    if (sides[0].trim.FaceIndexOf() == sides[1].trim.FaceIndexOf())
	return nullptr;

    const double tol = repair_tolerance(edge.m_tolerance);
    for (seam_side &side : sides) {
	const ON_Surface *surface = side.trim.SurfaceOf();
	if (!surface || !surface->IsValid() || !side.trim.ProxyCurve() ||
		!trim_locus(side.trace, side.trim, *surface))
	    return "could not trace the boundary on its surface";
    }
    if (brep_curves_coincident(sides[0].trace, sides[1].trace, tol))
	return nullptr;
    const ON_3dPoint vertices[] = {brep.m_V[edge.m_vi[0]].point, brep.m_V[edge.m_vi[1]].point};
    const bool usable_edge = edge.ProxyCurve() && edge.IsValid() &&
	edge.PointAtStart().DistanceTo(vertices[0]) <= tol && edge.PointAtEnd().DistanceTo(vertices[1]) <= tol;
    const bool fixed0 = usable_edge && brep_curves_coincident(sides[0].trace, edge, tol);
    const bool fixed1 = usable_edge && brep_curves_coincident(sides[1].trace, edge, tol);
    if (fixed0 && fixed1)
	return nullptr;
    const bool translated = (fixed0 || fixed1) &&
	restore_displaced_face(sides[fixed0 ? 1 : 0], edge);
    if (!translated) {
	if (const char *error = sides[0].prepare(fixed0))
	    return error;
	if (const char *error = sides[1].prepare(fixed1))
	    return error;
	if (!fit_seam(sides, vertices))
	    return "could not fit a bounded seam with fixed endpoints";
    }

    for (seam_side &side : sides) {
	if (!side.surface)
	    continue;
	if (!side.surface->IsValid() || !trim_locus(side.trace, side.trim, *side.surface) ||
		side.trace.PointAtStart().DistanceTo(vertices[0]) > tol ||
		side.trace.PointAtEnd().DistanceTo(vertices[1]) > tol)
	    return "adjusted boundary does not meet its vertices";
	if (!translated && !seam_neighbors_preserved(side))
	    return "adjustment would disturb another boundary";
    }
    if (!brep_curves_coincident(sides[0].trace, sides[1].trace, tol))
	return "adjusted boundaries still disagree in 3D";

    if (!usable_edge || !brep_curves_coincident(sides[0].trace, edge, tol) ||
	    !brep_curves_coincident(sides[1].trace, edge, tol)) {
	if (!install_seam_curve(brep, edge, sides[0].trace))
	    return "could not install the fitted edge";
    }
    for (seam_side &side : sides) {
	if (!side.surface)
	    continue;
	const int si = brep.AddSurface(side.surface.get());
	if (si < 0)
	    return "could not add adjusted NURBS surface";
	side.surface.release();
	set_face_surface(brep, brep.m_F[side.trim.FaceIndexOf()], si);
    }
    ++repaired;
    return nullptr;
}


/* The ruled face supplies common knots, edge orientation and topology.
 * Keep its boundary rows, replacing only the two interior rows of a
 * cubic cross-section. The projected chord gives endpoint tangents
 * without imposing a direction along the neighboring surface. */
static bool
smooth_fill(ON_Brep &brep, int first, int second)
{
    constexpr int degree = 3;
    constexpr int checks_per_span = 8;
    constexpr double min_normal_dot = 0.999; /* about 2.6 degrees */
    constexpr double min_projection = 0.1;
    const int indices[] = {first, second};
    bool oriented = false;
    if (!brep.IsManifold(&oriented) || !oriented)
	return false;
    ON_BrepFace &face = brep.m_F[brep.m_F.Count() - 1];
    ON_NurbsSurface *strip = ON_NurbsSurface::Cast(brep.m_S[face.m_si]);
    if (!strip || !strip->IncreaseDegree(1, degree) || strip->CVCount(1) != degree + 1)
	return false;

    ON_NurbsCurve traces[2];
    for (int s = 0; s < 2; ++s) {
	const ON_BrepEdge &edge = brep.m_E[indices[s]];
	if (edge.m_ti.Count() != 2)
	    return false;
	const ON_BrepTrim &trim = brep.m_T[edge.m_ti[0]];
	if (!trim.Face() || !trim.SurfaceOf() || !loft_trim(traces[s], trim, *trim.SurfaceOf()) ||
		!brep_curves_coincident(traces[s], edge, repair_tolerance(edge.m_tolerance)))
	    return false;
    }
    auto adjacent_normal = [&](int s, const ON_3dPoint &point, ON_3dVector &normal) {
	const ON_BrepEdge &edge = brep.m_E[indices[s]];
	const ON_BrepTrim &trim = brep.m_T[edge.m_ti[0]];
	double t;
	if (!ON_NurbsCurve_GetClosestPoint(&t, &traces[s], point, repair_tolerance(edge.m_tolerance)))
	    return false;
	ON_3dPoint uv;
	if (!trim.EvPoint(trim.m_bRev3d ? -t : t, uv) ||
		!trim.SurfaceOf()->EvNormal(uv.x, uv.y, normal))
	    return false;
	if (trim.Face()->m_bRev != face.m_bRev)
	    normal = -normal;
	return true;
    };

    const ON_Interval v = strip->Domain(1);
    for (int i = 0; i < strip->CVCount(0); ++i) {
	const double u = strip->GrevilleAbcissa(0, i);
	const ON_3dPoint ends[] = {strip->PointAt(u, v.Min()), strip->PointAt(u, v.Max())};
	for (int s = 0; s < 2; ++s) {
	    ON_3dVector normal;
	    if (!adjacent_normal(s, ends[s], normal))
		return false;
	    const ON_3dVector chord = ends[1-s] - ends[s];
	    const ON_3dVector tangent = chord - (chord * normal) * normal;
	    if (chord.Length() <= BN_TOL_DIST || tangent.Length() < min_projection * chord.Length())
		return false;
	    ON_4dPoint cv;
	    if (!strip->GetCV(i, s * degree, cv))
		return false;
	    for (int d = 0; d < 3; ++d)
		cv[d] += cv.w * tangent[d] / degree;
	    if (!strip->SetCV(i, s ? degree - 1 : 1, cv))
		return false;
	}
    }
    if (!strip->IsValid())
	return false;

    /* Greville interpolation is approximate on curved rails. Reject
     * poor tangency, reversals and degenerate cross sections. */
    const int count = strip->SpanCount(0);
    if (count < 1)
	return false;
    std::vector<double> spans(count + 1);
    if (!strip->GetSpanVector(0, spans.data()))
	return false;
    for (int i = 0; i < count; ++i) {
	const ON_Interval span(spans[i], spans[i+1]);
	for (int k = 0; k <= checks_per_span; ++k) {
	    const double u = span.ParameterAt(double(k) / checks_per_span);
	    const ON_3dVector chord = strip->PointAt(u, v.Max()) - strip->PointAt(u, v.Min());
	    for (int j = 0; j <= checks_per_span; ++j) {
		ON_3dPoint p;
		ON_3dVector du, dv, normal;
		if (!strip->Ev1Der(u, v.ParameterAt(double(j) / checks_per_span), p, du, dv) ||
			dv * chord <= 0.0)
		    return false;
		normal = ON_CrossProduct(du, dv);
		if (!normal.Unitize())
		    return false;
		if (!j || j == checks_per_span) {
		    ON_3dVector adjacent;
		    if (!adjacent_normal(j ? 1 : 0, p, adjacent) || normal * adjacent < min_normal_dot)
			return false;
		}
	    }
	}
    }

    /* Curved end sections may replace only the strip's own new edges.
     * An existing connector is a hard boundary of another face. */
    const ON_BrepLoop &loop = brep.m_L[face.m_li[0]];
    for (int i = 0; i < loop.m_ti.Count(); ++i) {
	ON_BrepTrim &trim = brep.m_T[loop.m_ti[i]];
	ON_BrepEdge *edge = trim.Edge();
	ON_NurbsCurve trace;
	if (!edge || !trim_locus(trace, trim, *strip))
	    return false;
	if (edge->m_ti.Count() == 1) {
	    if (!install_seam_curve(brep, *edge, trace))
		return false;
	} else if (edge->m_ti.Count() != 2 ||
		!brep_curves_coincident(trace, *edge, repair_tolerance(edge->m_tolerance))) {
	    return false;
	}
    }
    return true;
}

/* A vertex is constrained by both ends of every incident edge and
 * by the lifts of all incident trim ends, including singular trims.
 * Gather by endpoint index so closed edges contribute both ends. */
struct vertex_constraints {
    std::vector<ON_3dPoint> points;
    size_t edge_ends = 0;  // Prefix of points before adding the lifted trims.
    std::set<int> faces;
};

static bool
gather_vertex_constraints(const ON_Brep &brep, std::map<int, vertex_constraints> &constraints,
	struct bu_vls *vls)
{
    for (int i = 0; i < brep.m_E.Count(); ++i) {
	const ON_BrepEdge &edge = brep.m_E[i];
	if (edge.m_edge_index < 0)
	    continue;
	for (int end = 0; end < 2; ++end) {
	    auto it = constraints.find(edge.m_vi[end]);
	    if (it == constraints.end())
		continue;
	    ON_3dPoint p;
	    if (!edge.ProxyCurve() || !edge.EvPoint(edge.Domain()[end], p) || !p.IsValid()) {
		bu_vls_printf(vls, "Cannot evaluate edge %d at vertex %d.\n", i, it->first);
		return false;
	    }
	    it->second.points.push_back(p);
	    ++it->second.edge_ends;
	}
    }
    for (int i = 0; i < brep.m_T.Count(); ++i) {
	const ON_BrepTrim &trim = brep.m_T[i];
	if (trim.m_trim_index < 0)
	    continue;
	for (int end = 0; end < 2; ++end) {
	    auto it = constraints.find(trim.m_vi[end]);
	    if (it == constraints.end())
		continue;
	    const ON_Surface *s = trim.SurfaceOf();
	    ON_3dPoint p;
	    if (!s || !trim.ProxyCurve() || !lift_trim_point(trim, *s, trim.Domain()[end], p)) {
		bu_vls_printf(vls, "Cannot lift trim %d at vertex %d.\n", i, it->first);
		return false;
	    }
	    it->second.points.push_back(p);
	    it->second.faces.insert(trim.FaceIndexOf());
	}
    }
    return true;
}

/* A positive-weight profile lies in its control hull. Projection on
 * one radial direction bounds its minimum radius from below. Every
 * point swept about a second axis is at most its own radius plus its
 * axis offset from the first axis. Both upper bounds are convex in
 * the profile point, so checking control points suffices. This test
 * can prove a gap even if the pcurves and 3D edges were free to move. */
static double
revolution_gap(const ON_RevSurface &outer, const ON_RevSurface &inner)
{
    ON_NurbsCurve a, b;
    if (!outer.m_curve || !inner.m_curve || !outer.m_axis.IsValid() || !inner.m_axis.IsValid() ||
	    !outer.m_curve->GetNurbForm(a) || !inner.m_curve->GetNurbForm(b) ||
	    !a.IsValid() || !b.IsValid())
	return 0.0;
    const ON_3dPoint mid = a.PointAt(a.Domain().Mid());
    ON_3dVector radial = mid - outer.m_axis.ClosestPointTo(mid);
    if (!radial.Unitize())
	return 0.0;
    double lo = std::numeric_limits<double>::max(), hi = 0.0;
    for (int i = 0; i < a.CVCount(); ++i) {
	ON_3dPoint p;
	if (!(a.Weight(i) > 0.0) || !a.GetCV(i, p) || !p.IsValid())
	    return 0.0;
	lo = std::min(lo, (p - outer.m_axis.ClosestPointTo(p)) * radial);
    }
    for (int i = 0; i < b.CVCount(); ++i) {
	ON_3dPoint p;
	if (!(b.Weight(i) > 0.0) || !b.GetCV(i, p) || !p.IsValid())
	    return 0.0;
	const ON_3dPoint axis = inner.m_axis.ClosestPointTo(p);
	hi = std::max(hi, p.DistanceTo(axis) + outer.m_axis.DistanceTo(axis));
    }
    return lo - hi;
}

static bool
report_support_gap(const ON_Brep &brep, const std::set<int> &faces, double tol, struct bu_vls *vls)
{
    double largest = 2 * tol + ON_ZERO_TOLERANCE;
    int first = -1, second = -1;
    for (int fi : faces) {
	const auto *a = ON_RevSurface::Cast(brep.m_F[fi].SurfaceOf());
	if (!a)
	    continue;
	for (int fj : faces) {
	    const auto *b = ON_RevSurface::Cast(brep.m_F[fj].SurfaceOf());
	    if (!b || a == b)
		continue;
	    const double gap = revolution_gap(*a, *b);
	    if (gap > largest) {
		largest = gap;
		first = fi;
		second = fj;
	    }
	}
    }
    if (first >= 0 && vls)
	bu_vls_printf(vls, "  Faces %d and %d have a support gap of at least %.9g mm "
		"(twice vertex tolerance %.9g mm).\n", first, second, largest, 2 * tol);
    return first >= 0;
}

enum class vertex_fit { within, conflict, unresolved };

/* A center enclosing all endpoints proves feasibility. Conversely,
 * any convex combination of endpoints gives a lower bound on the
 * squared enclosing radius via its weighted variance. Add weight to
 * the farthest point to maximize that bound along each step. Work in
 * local coordinates to keep the variance independent of model origin. */
static vertex_fit
fit_vertex(const ON_3dPoint *points, size_t count, double tol, ON_3dPoint &center, double &lower)
{
    constexpr int max_iterations = 512;
    const ON_3dPoint &origin = points[0];
    ON_3dVector offset(0, 0, 0);
    double variance = 0.0;
    for (int i = 0; i < max_iterations; ++i) {
	ON_3dVector farthest(0, 0, 0);
	double radius_sq = 0.0;
	for (size_t j = 0; j < count; ++j) {
	    const ON_3dVector diff = (points[j] - origin) - offset;
	    const double d = diff.LengthSquared();
	    if (!std::isfinite(d))
		return vertex_fit::unresolved;
	    if (d > radius_sq) {
		radius_sq = d;
		farthest = diff;
	    }
	}
	if (radius_sq <= tol * tol) {
	    center = origin + offset;
	    if (center.IsValid() && std::all_of(points, points + count,
		    [&](const ON_3dPoint &p) { return p.DistanceTo(center) <= tol; }))
		return vertex_fit::within;
	    return vertex_fit::unresolved;
	}
	if (radius_sq <= variance)
	    break;
	const double weight = (radius_sq - variance) / (2 * radius_sq);
	offset += weight * farthest;
	variance = (1 - weight) * (variance + weight * radius_sq);
	lower = std::sqrt(variance);
	if (lower > tol + ON_ZERO_TOLERANCE)
	    return vertex_fit::conflict;
    }
    return vertex_fit::unresolved;
}

static bool
independent_conflict(const ON_Brep &brep, const vertex_constraints &c, double tol, struct bu_vls *vls)
{
    ON_3dPoint candidate;
    double lower = 0.0;
    const bool edge_conflict = c.edge_ends > 1 &&
	fit_vertex(c.points.data(), c.edge_ends, tol, candidate, lower) == vertex_fit::conflict;
    if (edge_conflict && vls)
	bu_vls_printf(vls, "  Edge ends alone require at least %.9g mm.\n", lower);
    return report_support_gap(brep, c.faces, tol, vls) || edge_conflict;
}

static double
endpoint_error(const ON_BrepVertex &vertex, const vertex_constraints &constraints)
{
    double error = 0.0;
    for (const auto &p : constraints.points)
	error = std::max(error, p.DistanceTo(vertex.point));
    return error;
}

static int
repair_vertices(ON_Brep &brep, const std::set<int> &selection, bool preview,
	struct bu_vls *vls, int &repaired)
{
    if (!brep.IsValidTopology()) {
	bu_vls_printf(vls, "VERTEX requires valid topology. No changes written.\n");
	return BRLCAD_ERROR;
    }
    std::map<int, vertex_constraints> constraints;
    for (int vi : selection)
	if (brep.m_V[vi].m_vertex_index >= 0)
	    constraints.emplace(vi, vertex_constraints{});
    if (!gather_vertex_constraints(brep, constraints, vls))
	return BRLCAD_ERROR;

    std::map<int, ON_3dPoint> moves;
    int conflicts = 0, unresolved = 0;
    for (const auto &entry : constraints) {
	const int vi = entry.first;
	const ON_BrepVertex &vertex = brep.m_V[vi];
	const auto &points = entry.second.points;
	if (points.empty())
	    continue;
	if (!vertex.point.IsValid() || !ON_IsValid(vertex.m_tolerance) || vertex.m_tolerance < 0.0) {
	    bu_vls_printf(vls, "Vertex %d has no usable position or tolerance.\n", vi);
	    ++unresolved;
	    continue;
	}
	/* A stored zero means ON_ZERO_TOLERANCE, not the modeling
	 * tolerance normally used for approximating replacement curves. */
	const double tol = std::max(ON_ZERO_TOLERANCE, vertex.m_tolerance);
	const double error = endpoint_error(vertex, entry.second);
	if (error <= tol)
	    continue;

	ON_3dPoint candidate;
	double lower = 0.0;
	const vertex_fit result = fit_vertex(points.data(), points.size(), tol, candidate, lower);
	bu_vls_printf(vls, "Vertex %d maximum endpoint error %.9g mm, tolerance %.9g mm. ", vi, error, tol);
	if (result == vertex_fit::within) {
	    moves.emplace(vi, candidate);
	    bu_vls_printf(vls, "Feasible move %.9g mm.\n", candidate.DistanceTo(vertex.point));
	} else if (result == vertex_fit::conflict) {
	    ++conflicts;
	    bu_vls_printf(vls, "Fixed endpoints require at least %.9g mm.\n", lower);
	    independent_conflict(brep, entry.second, tol, vls);
	} else {
	    ++unresolved;
	    bu_vls_printf(vls, "Could not verify a common position.\n");
	}
    }
    bu_vls_printf(vls, "VERTEX movable=%zu conflicting=%d unresolved=%d.\n",
	    moves.size(), conflicts, unresolved);
    if (preview || conflicts || unresolved) {
	bu_vls_printf(vls, "No changes written.\n");
	return preview ? BRLCAD_OK : BRLCAD_ERROR;
    }
    for (const auto &move : moves) {
	/* SetPoint clears the tolerance. Keep the original constraint. */
	brep.m_V[move.first].point = move.second;
	++repaired;
    }
    return BRLCAD_OK;
}


/* Each positive-weight Bezier patch is inside its control box. A
 * successful exclusion therefore covers the entire surface domain.
 * Bound the search on near contacts and return unknown on any failure. */
static bool
patch_clear(const ON_BezierSurface &patch, const ON_BoundingBox &box,
	double margin, int depth, int &budget)
{
    if (--budget < 0)
	return false;
    ON_BoundingBox hull;
    for (int i = 0; i < patch.Order(0); ++i) {
	for (int j = 0; j < patch.Order(1); ++j) {
	    ON_3dPoint p;
	    if (!(patch.Weight(i, j) > 0.0) || !patch.GetCV(i, j, p) || !p.IsValid())
		return false;
	    hull.Set(p, true);
	}
    }
    if (hull.MinimumDistanceTo(box) > margin)
	return true;
    constexpr int max_depth = 40; // Up to twenty bisections in each direction.
    ON_BezierSurface left, right;
    return depth < max_depth && patch.Split(depth % 2, 0.5, left, right) &&
	patch_clear(left, box, margin, depth + 1, budget) &&
	patch_clear(right, box, margin, depth + 1, budget);
}

static bool
support_clear(const ON_Surface &surface, const ON_BoundingBox &box, double margin)
{
    ON_NurbsSurface s;
    if (!surface.GetNurbForm(s) || !s.IsValid())
	return false;
    int budget = 4096; // Maximum number of patch boxes per exclusion test.
    for (int i = 0; i <= s.CVCount(0) - s.Order(0); ++i) {
	const int u = i + s.Order(0) - 2;
	if (s.Knot(0, u) >= s.Knot(0, u+1))
	    continue;
	for (int j = 0; j <= s.CVCount(1) - s.Order(1); ++j) {
	    const int v = j + s.Order(1) - 2;
	    if (s.Knot(1, v) >= s.Knot(1, v+1))
		continue;
	    ON_BezierSurface patch;
	    if (!s.ConvertSpanToBezier(i, j, patch) || !patch_clear(patch, box, margin, 0, budget))
		return false;
	}
    }
    return true;
}

struct wall_rim {
    int edge;
    int trim[2];
    ON_NurbsCurve curve[2];
};

/* A single turn of the control polygon about an interior point
 * excludes folds and self-crossings. Positive weights preserve angular
 * order within each span. This deliberately skips non-star-shaped rims. */
static bool
simple_rim(const ON_Brep &brep, const std::vector<wall_rim> &rims, const ON_Plane &plane)
{
    ON_BoundingBox box;
    for (const auto &rim : rims)
	box.Union(rim.curve[0].BoundingBox());
    const ON_3dPoint center = plane.ClosestPointTo(box.Center());
    double angle = 0.0;
    for (const auto &rim : rims) {
	const ON_NurbsCurve &curve = rim.curve[0];
	const bool reverse = brep.m_T[rim.trim[0]].m_bRev3d;
	ON_3dVector last;
	std::vector<double> angles;
	for (int i = 0; i < curve.CVCount(); ++i) {
	    const int j = reverse ? curve.CVCount() - i - 1 : i;
	    ON_3dPoint p;
	    if (!(curve.Weight(j) > 0.0) || !curve.GetCV(j, p) || !p.IsValid())
		return false;
	    const ON_3dVector radial = p - center;
	    if (i) {
		const double turn = std::atan2(ON_CrossProduct(last, radial) * plane.zaxis, last * radial);
		if (!(turn * angle >= 0.0) || ZERO(turn))
		    return false;
		angle += turn;
	    }
	    /* All controls contributing to one span must lie
	     * within an open half-plane through the center. */
	    angles.push_back(angle);
	    if (i >= curve.Degree() && std::abs(angle - angles[i-curve.Degree()]) >= ON_PI)
		return false;
	    last = radial;
	}
    }
    return NEAR_EQUAL(std::abs(angle), ON_2PI, ON_SQRT_EPSILON);
}

static bool
opposite_uses(const ON_BrepEdge &edge)
{
    if (edge.TrimCount() != 2)
	return false;
    const ON_BrepTrim &a = *edge.Trim(0), &b = *edge.Trim(1);
    return a.m_type == ON_BrepTrim::mated && b.m_type == ON_BrepTrim::mated &&
	(a.m_bRev3d != a.Face()->m_bRev) != (b.m_bRev3d != b.Face()->m_bRev);
}

/* The original spline controls may overshoot the curve. Subdivide
 * ambiguous spans until the control hull bounds the displacement to
 * both cap planes, or decline the projection. */
static bool
projection_fits(const ON_BezierCurve &span, const ON_Plane planes[2], double tol, int depth)
{
    bool inside = true;
    for (int i = 0; i < span.Order(); ++i) {
	ON_3dPoint p;
	if (!(span.Weight(i) > 0.0) || !span.GetCV(i, p) || !p.IsValid())
	    return false;
	if (std::abs(planes[0].DistanceTo(p)) > tol || std::abs(planes[1].DistanceTo(p)) > tol) {
	    if (i == 0 || i == span.Order() - 1)
		return false;
	    inside = false;
	}
    }
    if (inside)
	return true;
    constexpr int max_depth = 12;
    ON_BezierCurve left, right;
    return depth < max_depth && span.Split(0.5, left, right) &&
	projection_fits(left, planes, tol, depth+1) && projection_fits(right, planes, tol, depth+1);
}

/* Two inner loops on opposing planar caps may have been sewn to
 * a single ring instead of the two rims of a through hole. Only split
 * a complete, isolated cycle. External uses would also need refitting. */
static const char *
plan_walls(const ON_Brep &brep, const std::set<int> &group,
	const std::map<int, vertex_constraints> &constraints, std::vector<wall_rim> &rims)
{
    /* A single closed edge needs a seam on the wall instead
     * of mated connectors between adjacent faces. */
    if (group.size() < 2)
	return "no multi-edge cycle";
    double max_tol = ON_ZERO_TOLERANCE;
    for (int vi : group) {
	const ON_BrepVertex &v = brep.m_V[vi];
	const auto &c = constraints.at(vi);
	/* Each rim vertex has two edge ends, each with two trim ends. */
	if (v.EdgeCount() != 2 || c.edge_ends != 2 || c.points.size() != 3 * c.edge_ends || c.faces.size() != 2)
	    return "not an isolated two-face cycle";
	max_tol = std::max(max_tol, v.m_tolerance);
    }
    const ON_BrepEdge &first = brep.m_E[brep.m_V[*group.begin()].m_ei[0]];
    if (!opposite_uses(first))
	return "expected opposite mated uses";
    const ON_BrepLoop *loops[] = {first.Trim(0)->Loop(), first.Trim(1)->Loop()};
    ON_Plane planes[2];
    ON_3dVector normals[2];
    for (int side = 0; side < 2; ++side) {
	const ON_BrepLoop &loop = *loops[side];
	if (loop.m_type != ON_BrepLoop::inner || size_t(loop.TrimCount()) != group.size() ||
		brep.LoopDirection(loop) != -1)
	    return "expected two complete inner loops";
	const ON_BrepFace &face = *loop.Face();
	if (!face.SurfaceOf()->IsPlanar(&planes[side], ON_ZERO_TOLERANCE))
	    return "nonplanar cap";
	const ON_3dPoint uv = loop.Trim(0)->PointAtStart();
	normals[side] = face.NormalAt(uv.x, uv.y) * (face.m_bRev ? -1.0 : 1.0);
    }
    if ((normals[0] + normals[1]).Length() > ON_ZERO_TOLERANCE ||
	    (planes[1].origin - planes[0].origin) * normals[1] <= 2 * max_tol + ON_ZERO_TOLERANCE)
	return "caps must be separated, parallel and facing out";
    std::set<int> remaining = group;
    ON_BoundingBox region;
    for (int i = 0; i < loops[0]->TrimCount(); ++i) {
	const ON_BrepTrim &a = *loops[0]->Trim(i);
	const ON_BrepEdge *edge = a.Edge();
	if (!edge || !opposite_uses(*edge) || !remaining.erase(a.m_vi[0]))
	    return "incomplete or branched ring";
	const ON_BrepTrim &b = *(edge->Trim(0) == &a ? edge->Trim(1) : edge->Trim(0));
	if (b.Loop() != loops[1] || !ON_IsValid(edge->m_tolerance) || edge->m_tolerance <= 0.0)
	    return "inconsistent mate or missing edge tolerance";

	rims.emplace_back();
	wall_rim &rim = rims.back();
	rim.edge = edge->m_edge_index;
	rim.trim[0] = a.m_trim_index;
	rim.trim[1] = b.m_trim_index;
	if (!edge->GetNurbForm(rim.curve[0]) || !rim.curve[0].IsValid() || !rim.curve[0].IsClamped())
	    return "cannot project the edge";
	const ON_NurbsCurve &source = rim.curve[0];
	for (int j = 0; j <= source.CVCount() - source.Order(); ++j) {
	    const int k = j + source.Order() - 2;
	    if (source.Knot(k) >= source.Knot(k+1))
		continue;
	    ON_BezierCurve span;
	    if (!source.ConvertSpanToBezier(j, span) || !projection_fits(span, planes, edge->m_tolerance, 0))
		return "cannot bound projection within the original edge tolerance";
	}
	rim.curve[1] = rim.curve[0];
	for (int side = 0; side < 2; ++side) {
	    const ON_BrepTrim &trim = brep.m_T[rim.trim[side]];
	    ON_NurbsCurve &curve = rim.curve[side];
	    ON_Xform projection;
	    projection.PlanarProjection(planes[side]);
	    ON_NurbsCurve trace;
	    if (!curve.Transform(projection) || !curve.IsValid() ||
		    !trim_locus(trace, trim, *trim.SurfaceOf()) ||
		    !brep_curves_coincident(trace, curve, std::min(BN_TOL_DIST, edge->m_tolerance)) ||
		    !brep_curves_coincident(trace, *edge, edge->m_tolerance))
		return "projected rim disagrees with a cap trim";
	    for (int end = 0; end < 2; ++end) {
		const ON_BrepVertex &v = *edge->Vertex(end);
		const double tol = std::max(ON_ZERO_TOLERANCE, v.m_tolerance);
		const ON_3dPoint p = curve.PointAt(curve.Domain()[end]);
		if (edge->PointAt(edge->Domain()[end]).DistanceTo(v.point) > tol ||
			p.DistanceTo(planes[side].ClosestPointTo(v.point)) > ON_ZERO_TOLERANCE ||
			p.DistanceTo(trace.PointAt(trace.Domain()[end])) > tol)
		    return "rim endpoints disagree";
	    }
	    region.Union(curve.BoundingBox());
	}
    }
    if (!simple_rim(brep, rims, planes[0]))
	return "cannot verify a simple projected rim";
    for (int fi = 0; fi < brep.m_F.Count(); ++fi) {
	const ON_BrepFace &face = brep.m_F[fi];
	if (face.m_face_index < 0 || &face == loops[0]->Face() || &face == loops[1]->Face())
	    continue;
	if (face.BoundingBox().MinimumDistanceTo(region) <= BN_TOL_DIST &&
		!support_clear(*face.SurfaceOf(), region, BN_TOL_DIST))
	    return "cannot exclude another face in the wall region";
    }
    return nullptr;
}

static bool
build_walls(ON_Brep &brep, const std::vector<wall_rim> &rims)
{
    for (int ti : rims.front().trim)
	brep.m_T[ti].Face()->DestroyMesh(ON::any_mesh);
    std::map<int, int> copies;
    for (const auto &rim : rims) {
	const ON_BrepTrim &t = brep.m_T[rim.trim[0]];
	const int vi = t.m_vi[0];
	const int end = t.m_bRev3d ? 1 : 0;
	brep.m_V[vi].point = rim.curve[0].PointAt(rim.curve[0].Domain()[end]);
	const ON_3dPoint p = rim.curve[1].PointAt(rim.curve[1].Domain()[end]);
	copies[vi] = brep.NewVertex(p, brep.m_V[vi].m_tolerance).m_vertex_index;
    }
    const int first_wall = brep.m_F.Count();
    for (const auto &rim : rims) {
	ON_BrepEdge &edge = brep.m_E[rim.edge];
	if (!install_seam_curve(brep, edge, rim.curve[0]))
	    return false;
	edge.m_tolerance = std::min(BN_TOL_DIST, edge.m_tolerance);
	std::unique_ptr<ON_Curve> curve(new ON_NurbsCurve(rim.curve[1]));
	const int ci = brep.AddEdgeCurve(curve.get());
	if (ci < 0)
	    return false;
	curve.release();
	const int other = brep.NewEdge(brep.m_V[copies.at(edge.m_vi[0])], brep.m_V[copies.at(edge.m_vi[1])],
		ci, nullptr, edge.m_tolerance).m_edge_index;
	ON_BrepTrim &mate = brep.m_T[rim.trim[1]];
	if (!mate.AttachToEdge(other, mate.m_bRev3d))
	    return false;
	brep.m_T[rim.trim[0]].m_type = mate.m_type = ON_BrepTrim::boundary;
	/* NewRuledFace reuses the linear connectors at common
	 * vertices. Check them after closing the entire cycle. */
	ON_BrepFace *wall = brep.NewRuledFace(brep.m_E[rim.edge], false, brep.m_E[other], false);
	if (!wall)
	    return false;
	/* The automatic orientation considers raw trim directions.
	 * Include face reversals when propagating the cap orientation. */
	if (!opposite_uses(brep.m_E[rim.edge]))
	    brep.FlipFace(*wall);
    }
    for (int fi = first_wall; fi < brep.m_F.Count(); ++fi) {
	const ON_BrepLoop *wall = brep.m_F[fi].OuterLoop();
	if (!wall || check_relocated_loop(*wall))
	    return false;
	for (int j = 0; j < wall->TrimCount(); ++j)
	    if (!wall->Trim(j)->Edge() || !opposite_uses(*wall->Trim(j)->Edge()))
		return false;
    }
    return true;
}

/* If a fixed edge end is more than two vertex tolerances from
 * any incident support, no vertex and retrim can bridge the gap. */
static int
excluded_support(const ON_Brep &brep, const vertex_constraints &c, double tol)
{
    for (int fi : c.faces) {
	const ON_Surface &surface = *brep.m_F[fi].SurfaceOf();
	for (size_t i = 0; i < c.edge_ends; ++i) {
	    const ON_3dPoint &p = c.points[i];
	    if (support_clear(surface, ON_BoundingBox(p, p), 2 * tol + ON_ZERO_TOLERANCE))
		return fi;
	}
    }
    return -1;
}


/* A repair that keeps the supports must place the vertex within
 * tolerance of every support somewhere in the allowed displacement
 * box. Different subboxes may be excluded by different faces. */
static bool
exclude_corner(const ON_Brep &brep, const std::set<int> &faces, const ON_BoundingBox &box,
	double tol, int &budget)
{
    if (--budget < 0)
	return false;
    for (int fi : faces) {
	const ON_Surface &s = *brep.m_F[fi].SurfaceOf();
	if (const auto *plane = ON_PlaneSurface::Cast(&s)) {
	    if (box.MinimumDistanceTo(plane->m_plane) > tol)
		return true;
	} else if (support_clear(s, box, tol)) {
	    return true;
	}
    }
    const ON_3dVector diagonal = box.Diagonal();
    const int axis = diagonal.MaximumCoordinateIndex();
    if (diagonal[axis] <= tol)
	return false;
    ON_BoundingBox left = box, right = box;
    left.m_max[axis] = right.m_min[axis] = box.Center()[axis];
    return exclude_corner(brep, faces, left, tol, budget) &&
	exclude_corner(brep, faces, right, tol, budget);
}

struct corner_use {
    int trim;
    ON_2dPoint uv;
    ON_3dPoint point;
    ON_3dVector du, dv, normal;
};

/* Intersect the incident tangent planes, then pull the correction
 * back to each parameter domain. Damping limits steps in directions
 * weakly constrained by parallel or nearly tangent supports. */
static bool
fit_corner(const ON_Brep &brep, std::vector<corner_use> &uses, ON_3dPoint &point, double tol)
{
    constexpr int max_steps = 32;
    constexpr double damping = 1.0e-3;
    for (int step = 0; step < max_steps; ++step) {
	Eigen::Matrix3d system = damping * Eigen::Matrix3d::Identity();
	Eigen::Vector3d rhs = Eigen::Vector3d::Zero();
	double error = 0.0;
	for (auto &use : uses) {
	    const ON_Surface &s = *brep.m_T[use.trim].SurfaceOf();
	    if (!s.Ev1Der(use.uv.x, use.uv.y, use.point, use.du, use.dv) ||
		    !use.point.IsValid() || !use.du.IsValid() || !use.dv.IsValid())
		return false;
	    use.normal = ON_CrossProduct(use.du, use.dv);
	    if (!use.normal.Unitize())
		return false;
	    const Eigen::Vector3d n(use.normal.x, use.normal.y, use.normal.z);
	    system += n * n.transpose();
	    rhs += n * ((use.point - point) * use.normal);
	    error = std::max(error, point.DistanceTo(use.point));
	}
	if (error <= tol)
	    return true;
	const Eigen::LDLT<Eigen::Matrix3d> solver(system);
	if (solver.info() != Eigen::Success)
	    return false;
	const Eigen::Vector3d correction = solver.solve(rhs);
	point += ON_3dVector(correction[0], correction[1], correction[2]);
	if (!point.IsValid())
	    return false;
	for (auto &use : uses) {
	    double u, v, h;
	    if (!(point - use.point).Decompose(use.du, use.dv, use.normal, &u, &v, &h))
		return false;
	    use.uv += ON_2dVector(u, v);
	    const ON_Surface &s = *brep.m_T[use.trim].SurfaceOf();
	    if (!use.uv.IsValid())
		return false;
	    /* A damped step can overshoot a valid domain corner.
	     * Clamp the iterate and still require the 3D fit above. */
	    for (int dir = 0; dir < 2; ++dir)
		use.uv[dir] = std::clamp(use.uv[dir], s.Domain(dir).Min(), s.Domain(dir).Max());
	}
    }
    return false;
}

/* The affine plane pullback preserves the weights and knots of the
 * other side's lifted trim. Loop joins take precedence at both ends. */
static std::unique_ptr<ON_Curve>
plane_trim(const ON_PlaneSurface &s, const ON_NurbsCurve &edge, bool reverse,
	const ON_2dPoint &start, const ON_2dPoint &end)
{
    auto curve = std::make_unique<ON_NurbsCurve>(edge);
    if (!curve->ChangeDimension(2))
	return nullptr;
    for (int i = 0; i < edge.CVCount(); ++i) {
	ON_3dPoint p;
	double u, v;
	const double w = edge.Weight(i);
	if (!(w > 0.0) || !edge.GetCV(i, p) || !s.m_plane.ClosestPointTo(p, &u, &v))
	    return nullptr;
	u = s.Domain(0).ParameterAt(s.Extents(0).NormalizedParameterAt(u));
	v = s.Domain(1).ParameterAt(s.Extents(1).NormalizedParameterAt(v));
	if (!curve->SetCV(i, ON_4dPoint(w*u, w*v, 0.0, w)))
	    return nullptr;
    }
    if ((reverse && !curve->Reverse()) || !curve->SetStartPoint(ON_3dPoint(start)) ||
	    !curve->SetEndPoint(ON_3dPoint(end)))
	return nullptr;
    return curve;
}

/* Try straight segments in parameter space. A plane can instead
 * follow the other side's full curve. Require agreement in both
 * directions with the old loci as well as between the new lifts. */
static bool
refit_edge(ON_Brep &brep, ON_BrepEdge &edge, const std::map<int, ON_2dPoint> &joins, double limit)
{
    if (!opposite_uses(edge) || edge.m_vi[0] == edge.m_vi[1])
	return false;
    const int first = ON_PlaneSurface::Cast(edge.Trim(0)->SurfaceOf()) ? 1 : 0;
    ON_NurbsCurve path;
    for (int side : {first, 1-first}) {
	ON_BrepTrim &trim = *edge.Trim(side);
	const int ti = trim.m_trim_index;
	auto a = joins.find(ti), b = joins.find(brep.NextTrim(ti));
	const ON_2dPoint start = a == joins.end() ? ON_2dPoint(trim.PointAtStart()) : a->second;
	const ON_2dPoint end = b == joins.end() ? ON_2dPoint(trim.PointAtEnd()) : b->second;
	const ON_Surface &s = *trim.SurfaceOf();
	ON_NurbsCurve before, after;
	if (!trim_locus(before, trim, s))
	    return false;
	const auto *plane = ON_PlaneSurface::Cast(&s);
	if (side != first && plane) {
	    auto curve = plane_trim(*plane, path, trim.m_bRev3d, start, end);
	    if (!curve || !install_pcurve(brep, trim, std::move(curve)))
		return false;
	} else if (!set_linear_pcurve(brep, trim, start, end)) {
	    return false;
	}
	if (!trim_locus(after, trim, s) || !brep_curves_coincident(before, after, limit))
	    return false;
	if (side == first)
	    path = after;
	else if (!brep_curves_coincident(path, after, std::max(ON_ZERO_TOLERANCE, edge.m_tolerance)))
	    return false;
    }
    return brep_curves_coincident(edge, path, limit) && install_seam_curve(brep, edge, path);
}

/* A changed trim may touch its loop neighbors at their shared
 * endpoints. Crossings with other loops can invalidate an otherwise
 * closed, correctly wound boundary. */
static bool
clear_trim_path(const ON_Brep &brep, const ON_BrepTrim &trim)
{
    const ON_BrepFace &face = *trim.Face();
    const int prev = brep.PrevTrim(trim.m_trim_index), next = brep.NextTrim(trim.m_trim_index);
    for (int i = 0; i < face.LoopCount(); ++i) {
	const ON_BrepLoop &loop = *face.Loop(i);
	for (int j = 0; j < loop.TrimCount(); ++j) {
	    const ON_BrepTrim &other = *loop.Trim(j);
	    if (&other == &trim || trim.m_pbox.IsDisjoint(other.m_pbox))
		continue;
	    /* The intersection routine subdivides its inputs. Use
	     * standalone curves so it never splits a BRep proxy. */
	    ON_NurbsCurve a, b;
	    if (!trim.GetNurbForm(a) || !other.GetNurbForm(b) ||
		    !a.ChangeDimension(3) || !b.ChangeDimension(3))
		return false;
	    ON_SimpleArray<ON_X_EVENT> hits;
	    ON_Intersect(&a, &b, hits, ON_ZERO_TOLERANCE);
	    for (int k = 0; k < hits.Count(); ++k) {
		const ON_X_EVENT &hit = hits[k];
		if (hit.m_type != ON_X_EVENT::ccx_point)
		    return false;
		const ON_3dPoint &p = hit.m_A[0];
		if (other.m_trim_index == prev && p.DistanceTo(trim.PointAtStart()) <= ON_ZERO_TOLERANCE)
		    continue;
		if (other.m_trim_index == next && p.DistanceTo(trim.PointAtEnd()) <= ON_ZERO_TOLERANCE)
		    continue;
		return false;
	    }
	}
    }
    return true;
}

static bool
verify_endpoints(const ON_Brep &brep, std::map<int, vertex_constraints> &changed, struct bu_vls *vls)
{
    if (!gather_vertex_constraints(brep, changed, vls))
	return false;
    for (const auto &entry : changed) {
	const ON_BrepVertex &v = brep.m_V[entry.first];
	if (endpoint_error(v, entry.second) > std::max(ON_ZERO_TOLERANCE, v.m_tolerance)) {
	    bu_vls_printf(vls, "Vertex %d misses an endpoint.\n", entry.first);
	    return false;
	}
    }
    return true;
}

static const char *
refit_region(ON_Brep &brep, const std::set<int> &region, const std::set<int> &edges,
	const std::set<int> &anchors, double limit, struct bu_vls *vls)
{
    std::map<int, std::vector<corner_use>> corners;
    for (int ti = 0; ti < brep.m_T.Count(); ++ti) {
	const ON_BrepTrim &trim = brep.m_T[ti];
	if (trim.m_trim_index < 0 || !region.count(trim.m_vi[0]))
	    continue;
	if (trim.m_type != ON_BrepTrim::mated)
	    return "unsupported trim at a moving corner";
	corner_use &use = corners[trim.m_vi[0]].emplace_back();
	use.trim = ti;
	use.uv = trim.PointAtStart();
    }
    std::map<int, ON_2dPoint> joins;
    std::map<int, ON_3dPoint> moves;
    for (int vi : region) {
	const ON_BrepVertex &v = brep.m_V[vi];
	ON_3dPoint p = v.point;
	/* Reserve most of the curve fitting tolerance for the subsequent lift. */
	constexpr double corner_accuracy = BN_TOL_DIST / 100;
	const double tol = std::max(ON_ZERO_TOLERANCE, std::min(v.m_tolerance, corner_accuracy));
	if (corners[vi].empty() || !fit_corner(brep, corners[vi], p, tol) || p.DistanceTo(v.point) > limit)
	    return "no verified corner fit within limit";
	moves.emplace(vi, p);
	for (const auto &use : corners[vi])
	    joins.emplace(use.trim, use.uv);
    }

    ON_Brep trial(brep);
    for (const auto &move : moves)
	trial.m_V[move.first].point = move.second;
    std::set<int> loops;
    for (int ei : edges) {
	ON_BrepEdge &e = trial.m_E[ei];
	if (!refit_edge(trial, e, joins, limit)) {
	    bu_vls_printf(vls, "  Edge %d failed refit.\n", ei);
	    return "cannot verify both trim paths and edge displacement";
	}
	for (int j = 0; j < e.TrimCount(); ++j)
	    loops.insert(e.Trim(j)->m_li);
    }
    for (int li : loops) {
	ON_BrepLoop &loop = trial.m_L[li];
	ON_BrepFace &face = *loop.Face();
	face.DestroyMesh(ON::any_mesh);
	face.ClearBoundingBox();
	const int winding = brep.LoopDirection(brep.m_L[li]);
	if (!trial.SetTrimBoundingBoxes(face, false) || !winding || trial.LoopDirection(loop) != winding)
	    return "loop winding failed validation";
	for (int j = 0; j < loop.TrimCount(); ++j) {
	    ON_BrepTrim &trim = *loop.Trim(j);
	    if (!edges.count(trim.m_ei))
		continue;
	    const ON_BrepTrim &prev = trial.m_T[trial.PrevTrim(trim.m_trim_index)];
	    const ON_BrepTrim &next = trial.m_T[trial.NextTrim(trim.m_trim_index)];
	    if (!trial.SetTrimIsoFlags(trim) || !seam_trim_agrees(trim) ||
		    trim.PointAtStart().DistanceTo(prev.PointAtEnd()) > ON_ZERO_TOLERANCE ||
		    trim.PointAtEnd().DistanceTo(next.PointAtStart()) > ON_ZERO_TOLERANCE)
		return "loop join or trim lift failed validation";
	    if (!clear_trim_path(trial, trim))
		return "changed trim crosses another boundary";
	}
    }
    std::map<int, vertex_constraints> check;
    for (int vi : anchors)
	check.emplace(vi, vertex_constraints{});
    for (int vi : region)
	check.emplace(vi, vertex_constraints{});
    if (!verify_endpoints(trial, check, vls))
	return "corner or fixed boundary failed validation";
    trial.ClearBoundingBox();
    trial.CullUnused2dCurves();
    trial.CullUnused3dCurves();
    if (!trial.IsValid() || (brep.IsSolid() && !trial.IsSolid()))
	return "invalid region or loss of solid";
    brep = trial;
    return nullptr;
}

/* All edges at a moving vertex must be reconsidered, including
 * both incident trim loops. A sound opposite corner is a boundary
 * condition. No edit may escape through it or change its position. */
static bool
propagate_region(ON_Brep &brep, const std::set<int> &region,
	const std::map<int, vertex_constraints> &constraints, double limit, struct bu_vls *vls)
{
    std::set<int> anchors, edges, excluded;
    const ON_3dVector pad(limit, limit, limit);
    bool needs_refit = false;
    for (int vi : region) {
	const ON_BrepVertex &v = brep.m_V[vi];
	for (int j = 0; j < v.EdgeCount(); ++j) {
	    const int ei = v.m_ei[j];
	    edges.insert(ei);
	    for (int other : brep.m_E[ei].m_vi)
		if (!region.count(other))
		    anchors.insert(other);
	}
	const auto &points = constraints.at(vi).points;
	ON_3dPoint candidate;
	double lower = 0.0;
	if (fit_vertex(points.data(), points.size(), std::max(ON_ZERO_TOLERANCE, v.m_tolerance),
		    candidate, lower) == vertex_fit::within)
	    continue;
	needs_refit = true;
	const ON_BoundingBox box(v.point-pad, v.point+pad);
	int budget = 128; // Limit spatial subdivision per corner.
	if (box.IsValid() && exclude_corner(brep, constraints.at(vi).faces, box,
		    std::max(v.m_tolerance, ON_ZERO_TOLERANCE) + ON_ZERO_TOLERANCE, budget))
	    excluded.insert(vi);
    }
    bu_vls_printf(vls, "  Incident edges=%zu fixed boundary=%zu", edges.size(), anchors.size());
    for (int vi : anchors)
	bu_vls_printf(vls, " %d", vi);
    bu_vls_printf(vls, ".\n");
    if (!needs_refit) {
	bu_vls_printf(vls, "  Skipped. Use VERTEX for independently movable corners.\n");
	return false;
    }
    if (!excluded.empty()) {
	bu_vls_printf(vls, "  Skipped. No common support fit within limit at vertices");
	for (int vi : excluded)
	    bu_vls_printf(vls, " %d", vi);
	bu_vls_printf(vls, ".\n");
	return false;
    }
    if (const char *reason = refit_region(brep, region, edges, anchors, limit, vls)) {
	bu_vls_printf(vls, "  Skipped, %s.\n", reason);
	return false;
    }
    bu_vls_printf(vls, "  Verified refit of %zu vertices and %zu edges.\n", region.size(), edges.size());
    return true;
}

static bool
repair_groups(ON_Brep &brep, const std::set<int> &seeds, double limit, struct bu_vls *vls, int &repaired)
{
    std::map<int, vertex_constraints> constraints;
    for (int vi = 0; vi < brep.m_V.Count(); ++vi)
	if (brep.m_V[vi].m_vertex_index >= 0)
	    constraints.emplace(vi, vertex_constraints{});
    if (!gather_vertex_constraints(brep, constraints, vls))
	return false;

    /* Wall reconstruction only considers combined conflicts.
     * Propagation crosses every out-of-tolerance endpoint, even
     * those with an independent edge or support conflict. */
    std::set<int> pending;
    for (const auto &entry : constraints) {
	const ON_BrepVertex &v = brep.m_V[entry.first];
	const vertex_constraints &c = entry.second;
	if (!v.point.IsValid() || !ON_IsValid(v.m_tolerance) || v.m_tolerance < 0.0 || c.points.empty())
	    continue;
	const double tol = std::max(ON_ZERO_TOLERANCE, v.m_tolerance);
	if (endpoint_error(v, c) <= tol)
	    continue;
	ON_3dPoint center;
	double lower = 0.0;
	if (limit > 0.0 || (fit_vertex(c.points.data(), c.points.size(), tol, center, lower) == vertex_fit::conflict &&
		!independent_conflict(brep, c, tol, nullptr)))
	    pending.insert(entry.first);
    }

    std::map<int, vertex_constraints> changed;
    int groups = 0, fixed = 0;
    size_t vertices = 0;
    while (!pending.empty()) {
	std::vector<int> stack{*pending.begin()};
	pending.erase(pending.begin());
	std::set<int> group;
	bool selected = false;
	while (!stack.empty()) {
	    const int vi = stack.back();
	    stack.pop_back();
	    selected = selected || seeds.count(vi);
	    group.insert(vi);
	    const ON_BrepVertex &v = brep.m_V[vi];
	    for (int i = 0; i < v.EdgeCount(); ++i) {
		const ON_BrepEdge &e = brep.m_E[v.m_ei[i]];
		const int other = e.m_vi[e.m_vi[0] == vi ? 1 : 0];
		if (pending.erase(other))
		    stack.push_back(other);
	    }
	}
	if (!selected)
	    continue;
	++groups;
	vertices += group.size();
	bu_vls_printf(vls, "Group %d vertices", groups);
	for (int vi : group)
	    bu_vls_printf(vls, " %d", vi);
	bu_vls_printf(vls, ".\n");
	if (limit > 0.0) {
	    if (propagate_region(brep, group, constraints, limit, vls))
		++repaired;
	    continue;
	}
	for (int vi : group) {
	    const double tol = std::max(ON_ZERO_TOLERANCE, brep.m_V[vi].m_tolerance);
	    const int fi = excluded_support(brep, constraints.at(vi), tol);
	    if (fi >= 0) {
		++fixed;
		bu_vls_printf(vls, "  Vertex %d fixed edge end excludes face %d within %.9g mm.\n", vi, fi, 2 * tol);
	    }
	}
	std::vector<wall_rim> rims;
	if (const char *reason = plan_walls(brep, group, constraints, rims)) {
	    bu_vls_printf(vls, "  Skipped group %d, %s.\n", groups, reason);
	    continue;
	}
	const int first_copy = brep.m_V.Count();
	if (!build_walls(brep, rims)) {
	    bu_vls_printf(vls, "Cannot close wall group %d. No changes written.\n", groups);
	    return false;
	}
	for (int vi : group)
	    changed.emplace(vi, vertex_constraints{});
	for (int vi = first_copy; vi < brep.m_V.Count(); ++vi)
	    changed.emplace(vi, vertex_constraints{});
	bu_vls_printf(vls, "  Group %d can be split into two rims with %zu wall faces.\n", groups, rims.size());
	++repaired;
    }
    if (limit > 0.0) {
	bu_vls_printf(vls, "GROUP regions=%d vertices=%zu refitted=%d limit=%.9g mm.\n",
		groups, vertices, repaired, limit);
	return true;
    }
    bu_vls_printf(vls, "GROUP components=%d vertices=%zu fixed-edge-conflicts=%d wall-groups=%d.\n",
	    groups, vertices, fixed, repaired);
    if (changed.empty())
	return true;
    brep.CullUnused3dCurves();
    return verify_endpoints(brep, changed, vls);
}

} /* namespace */

static bool
build_clamped_cubic_grid(ON_NurbsSurface &ns, int cv_u, int cv_v)
{
    if (!ns.Create(3, false, 4, 4, cv_u, cv_v))
	return false;
    ns.MakeClampedUniformKnotVector(0, 1.0 / (cv_u - 3));
    ns.MakeClampedUniformKnotVector(1, 1.0 / (cv_v - 3));
    return true;
}

static bool
fit_nurbs_grid_lsq(ON_NurbsSurface &ns,
	const std::vector<ON_2dPoint> &uvs,
	const std::vector<ON_3dPoint> &pts,
	double smooth_weight)
{
    const int cv_u = ns.CVCount(0);
    const int cv_v = ns.CVCount(1);
    const int ord_u = ns.Order(0);
    const int ord_v = ns.Order(1);
    const double *ku = ns.Knot(0);
    const double *kv = ns.Knot(1);
    const int K = cv_u * cv_v;
    const size_t M = uvs.size();
    if (M < 4)
	return false;

    Eigen::MatrixXd ATA = Eigen::MatrixXd::Zero(K, K);
    Eigen::MatrixXd ATR = Eigen::MatrixXd::Zero(K, 3);
    std::vector<double> Nu(static_cast<size_t>(ord_u * ord_u));
    std::vector<double> Nv(static_cast<size_t>(ord_v * ord_v));

    for (size_t k = 0; k < M; ++k) {
	const double u = std::clamp(uvs[k].x, ns.Domain(0).Min(), ns.Domain(0).Max());
	const double v = std::clamp(uvs[k].y, ns.Domain(1).Min(), ns.Domain(1).Max());
	const int iu = ON_NurbsSpanIndex(ord_u, cv_u, ku, u, 0, 0);
	const int iv = ON_NurbsSpanIndex(ord_v, cv_v, kv, v, 0, 0);
	if (!ON_EvaluateNurbsBasis(ord_u, ku + iu, u, Nu.data()) ||
		!ON_EvaluateNurbsBasis(ord_v, kv + iv, v, Nv.data()))
	    return false;

	Eigen::VectorXd row = Eigen::VectorXd::Zero(K);
	for (int a = 0; a < ord_u; ++a)
	    for (int b = 0; b < ord_v; ++b)
		row((iu + a) * cv_v + (iv + b)) =
		    Nu[static_cast<size_t>(a)] * Nv[static_cast<size_t>(b)];

	ATA.noalias() += row * row.transpose();
	ATR.col(0).noalias() += row * pts[k].x;
	ATR.col(1).noalias() += row * pts[k].y;
	ATR.col(2).noalias() += row * pts[k].z;
    }

    /* Second-difference thin-plate regularization for interior smoothness. */
    if (smooth_weight > 0.0) {
	auto add_stencil = [&](int i0, int i1, int i2) {
	    const double c[3] = {1.0, -2.0, 1.0};
	    const int idx[3] = {i0, i1, i2};
	    for (int a = 0; a < 3; ++a)
		for (int b = 0; b < 3; ++b)
		    ATA(idx[a], idx[b]) += smooth_weight * c[a] * c[b];
	};
	for (int i = 1; i < cv_u - 1; ++i)
	    for (int j = 0; j < cv_v; ++j)
		add_stencil((i - 1) * cv_v + j, i * cv_v + j, (i + 1) * cv_v + j);
	for (int i = 0; i < cv_u; ++i)
	    for (int j = 1; j < cv_v - 1; ++j)
		add_stencil(i * cv_v + (j - 1), i * cv_v + j, i * cv_v + (j + 1));
    }
    ATA.diagonal().array() += 1.0e-8;

    Eigen::LDLT<Eigen::MatrixXd> ldlt(ATA);
    if (ldlt.info() != Eigen::Success)
	return false;
    const Eigen::MatrixXd P = ldlt.solve(ATR);
    if (!P.allFinite())
	return false;

    for (int i = 0; i < cv_u; ++i) {
	for (int j = 0; j < cv_v; ++j) {
	    const int idx = i * cv_v + j;
	    if (!ns.SetCV(i, j, ON_3dPoint(P(idx, 0), P(idx, 1), P(idx, 2))))
		return false;
	}
    }
    return ns.IsValid();
}

static const char *
repair_face_patch(ON_Brep &brep, int face_index, int &repaired)
{
    if (face_index < 0 || face_index >= brep.m_F.Count())
	return "invalid face index";
    ON_BrepFace &face = brep.m_F[face_index];
    if (face.m_face_index == -1 || face.m_li.Count() < 1)
	return "face has no outer loop";

    const ON_BrepLoop &outer = brep.m_L[face.m_li[0]];
    struct OrientedEdge {
	int trim_idx;
	const ON_Curve *curve;
	bool rev;
    };
    std::vector<OrientedEdge> bnd;
    for (int i = 0; i < outer.m_ti.Count(); ++i) {
	const int ti = outer.m_ti[i];
	const ON_BrepTrim &tr = brep.m_T[ti];
	if (tr.m_type == ON_BrepTrim::singular || tr.m_ei < 0)
	    continue;
	const ON_BrepEdge &e = brep.m_E[tr.m_ei];
	if (!e.ProxyCurve() || e.Dimension() != 3)
	    continue;
	bnd.push_back({ti, e.ProxyCurve(), tr.m_bRev3d != 0});
    }
    if (bnd.size() < 2)
	return "face outer loop has fewer than 2 valid 3D boundary curves";

    auto eval_bnd = [](const OrientedEdge &oe, double frac) -> ON_3dPoint {
	const double f = oe.rev ? (1.0 - frac) : frac;
	return oe.curve->PointAt(oe.curve->Domain().ParameterAt(f));
    };

    std::unique_ptr<ON_NurbsSurface> patch(new ON_NurbsSurface);
    if (bnd.size() == 2) {
	std::unique_ptr<ON_Curve> c0(bnd[0].curve->DuplicateCurve());
	std::unique_ptr<ON_Curve> c1(bnd[1].curve->DuplicateCurve());
	if (!c0 || !c1)
	    return "could not duplicate boundary curves";
	if (bnd[0].rev)
	    c0->Reverse();
	if (!bnd[1].rev)
	    c1->Reverse();
	if (!patch->CreateRuledSurface(*c0, *c1))
	    return "CreateRuledSurface failed for 2-edge face";
    } else if (bnd.size() == 3 || bnd.size() == 4) {
	/* Bilinearly blended Coons patch over [0, 1]^2 fitted as a clamped
	 * bicubic NURBS surface. */
	auto eval_south = [&](double u) { return eval_bnd(bnd[0], u); };
	auto eval_east  = [&](double v) { return eval_bnd(bnd[1], v); };
	auto eval_north = [&](double u) { return eval_bnd(bnd[2], 1.0 - u); };
	auto eval_west  = [&](double v) {
	    return (bnd.size() == 4) ? eval_bnd(bnd[3], 1.0 - v) : eval_bnd(bnd[0], 0.0);
	};
	const ON_3dPoint P00 = eval_south(0.0);
	const ON_3dPoint P10 = eval_south(1.0);
	const ON_3dPoint P11 = eval_east(1.0);
	const ON_3dPoint P01 = eval_north(0.0);

	constexpr int G = 17;
	std::vector<ON_2dPoint> uvs;
	std::vector<ON_3dPoint> pts;
	uvs.reserve(G * G);
	pts.reserve(G * G);
	for (int iu = 0; iu < G; ++iu) {
	    const double u = static_cast<double>(iu) / (G - 1);
	    for (int iv = 0; iv < G; ++iv) {
		const double v = static_cast<double>(iv) / (G - 1);
		const ON_3dPoint Lu = (1.0 - v) * eval_south(u) + v * eval_north(u);
		const ON_3dPoint Lv = (1.0 - u) * eval_west(v) + u * eval_east(v);
		const ON_3dPoint B  = (1.0 - u) * (1.0 - v) * P00 +
				      u * (1.0 - v) * P10 +
				      (1.0 - u) * v * P01 +
				      u * v * P11;
		uvs.push_back(ON_2dPoint(u, v));
		pts.push_back(Lu + Lv - B);
	    }
	}
	if (!build_clamped_cubic_grid(*patch, 8, 8) ||
		!fit_nurbs_grid_lsq(*patch, uvs, pts, 1.0e-3))
	    return "Coons patch NURBS fit failed";
    } else {
	/* N > 4 boundary edges: project onto PCA best-fit plane and solve
	 * thin-plate regularized least-squares bicubic NURBS surface. */
	constexpr int samples_per_edge = 12;
	std::vector<ON_3dPoint> pts;
	std::vector<std::array<fastf_t, 3>> pca_pts;
	for (const auto &oe : bnd) {
	    for (int s = 0; s < samples_per_edge; ++s) {
		const ON_3dPoint p = eval_bnd(oe, static_cast<double>(s) / samples_per_edge);
		pts.push_back(p);
		pca_pts.push_back({static_cast<fastf_t>(p.x),
		    static_cast<fastf_t>(p.y), static_cast<fastf_t>(p.z)});
	    }
	}
	point_t centroid = VINIT_ZERO;
	vect_t ax0 = VINIT_ZERO, ax1 = VINIT_ZERO, ax2 = VINIT_ZERO;
	if (bg_pca(&centroid, &ax0, &ax1, &ax2, pca_pts.size(),
		reinterpret_cast<const point_t *>(pca_pts.data())) != BRLCAD_OK)
	    return "PCA projection failed for N-sided patch";
	VUNITIZE(ax0);
	VUNITIZE(ax1);

	double umin = std::numeric_limits<double>::max();
	double umax = -std::numeric_limits<double>::max();
	double vmin = std::numeric_limits<double>::max();
	double vmax = -std::numeric_limits<double>::max();
	std::vector<ON_2dPoint> uvs(pts.size());
	for (size_t i = 0; i < pts.size(); ++i) {
	    const double dx = pts[i].x - centroid[0];
	    const double dy = pts[i].y - centroid[1];
	    const double dz = pts[i].z - centroid[2];
	    const double u = dx * ax0[0] + dy * ax0[1] + dz * ax0[2];
	    const double v = dx * ax1[0] + dy * ax1[1] + dz * ax1[2];
	    uvs[i] = ON_2dPoint(u, v);
	    umin = std::min(umin, u); umax = std::max(umax, u);
	    vmin = std::min(vmin, v); vmax = std::max(vmax, v);
	}
	const double uspan = umax - umin;
	const double vspan = vmax - vmin;
	if (uspan <= SMALL_FASTF || vspan <= SMALL_FASTF)
	    return "degenerate boundary projection for N-sided patch";
	const double um = 0.1 * uspan;
	const double vm = 0.1 * vspan;
	for (auto &uv : uvs) {
	    uv.x = (uv.x - (umin - um)) / (uspan + 2.0 * um);
	    uv.y = (uv.y - (vmin - vm)) / (vspan + 2.0 * vm);
	}
	if (!build_clamped_cubic_grid(*patch, 8, 8) ||
		!fit_nurbs_grid_lsq(*patch, uvs, pts, 1.0e-2))
	    return "thin-plate NURBS fit failed for N-sided patch";
    }

    const int new_si = brep.AddSurface(patch.get());
    if (new_si < 0)
	return "could not add replacement patch surface";
    patch.release();
    set_face_surface(brep, face, new_si);

    /* Re-pull all trims on this face onto the replacement surface and fix loops. */
    int pc_dummy = 0;
    for (int li = 0; li < face.m_li.Count(); ++li) {
	const ON_BrepLoop &lp = brep.m_L[face.m_li[li]];
	for (int ti = 0; ti < lp.m_ti.Count(); ++ti)
	    (void)repair_pcurve(brep, lp.m_ti[ti], pc_dummy);
    }
    int loop_dummy = 0;
    (void)repair_face_loops(brep, face_index, loop_dummy);
    ++repaired;
    return nullptr;
}

int
brep_repair(struct _ged_brep_info *gb, int argc, const char **argv)
{
    struct bu_vls *vls = gb->gedp->ged_result_str;
    const char *usage =
	"brep [options] <objname> repair EC [edge-index ...]\n"
	"  Rebuild invalid 3D edge curves from matching 2D trims.\n"
	"brep [options] <objname> repair PC [trim-index ...]\n"
	"  Rebuild invalid/drifted 2D trim pcurves from 3D edges via pullback.\n"
	"brep [options] <objname> repair VERTEX [-n] [vertex-index ...]\n"
	"  Fit vertices to incident edge and lifted trim ends. Use -n to report without writing.\n"
	"brep [options] <objname> repair GROUP (-n|-w) [vertex-index ...]\n"
	"  Preview connected conflicts (-n) or rebuild eligible through-hole walls (-w).\n"
	"brep [options] <objname> repair GROUP [-n] -p limit-mm [vertex-index ...]\n"
	"  Propagate a bounded refit to sound boundary vertices on fixed surfaces.\n"
	"brep [options] <objname> repair LOOPS [face-index ...]\n"
	"  Fix 2D loop closure, orientation, and outer/inner classification.\n"
	"brep [options] <objname> repair SSI [edge-index ...]\n"
	"  Re-intersect adjacent surfaces (with optional domain extension) and\n"
	"  re-trim drifted edges.\n"
	"brep [options] <objname> repair FILL [[-s] edgeA edgeB]\n"
	"  Add ruled fill strip face(s) across naked boundary edge pairs.\n"
	"  With -s, fit a tangent cubic strip to the specified edges.\n"
	"brep [options] <objname> repair SEAM [-p] [face-index ...]\n"
	"  Relocate a periodic cut across miswrapped circular trims on a surface of revolution.\n"
	"  Use -p for paired spherical pole loops. Component indices can change.\n"
	"brep [options] <objname> repair SNAP [edge-index ...]\n"
	"  Minimally adjust local NURBS boundary CVs to close edge seam gaps.\n"
	"brep [options] <objname> repair PATCH [face-index ...]\n"
	"  Replace face surface(s) via ruled/Coons/thin-plate NURBS fit.\n"
	"brep [options] <objname> repair ALL\n"
	"  Run non-deforming EC, PC, SSI, and LOOPS repairs in sequence.\n";
    if (!argc || BU_STR_EQUAL(argv[0], HELPFLAG) ||
	(argc == 2 && BU_STR_EQUAL(argv[1], HELPFLAG))) {
	bu_vls_printf(vls, "%s", usage);
	return BRLCAD_OK;
    }

    const bool do_ec = BU_STR_EQUAL(argv[0], "EC");
    const bool do_pc = BU_STR_EQUAL(argv[0], "PC");
    const bool do_vertex = BU_STR_EQUAL(argv[0], "VERTEX");
    const bool do_group = BU_STR_EQUAL(argv[0], "GROUP");
    const bool do_loops = BU_STR_EQUAL(argv[0], "LOOPS");
    const bool do_ssi = BU_STR_EQUAL(argv[0], "SSI");
    const bool do_fill = BU_STR_EQUAL(argv[0], "FILL");
    const bool do_seam = BU_STR_EQUAL(argv[0], "SEAM");
    const bool do_snap = BU_STR_EQUAL(argv[0], "SNAP");
    const bool do_patch = BU_STR_EQUAL(argv[0], "PATCH");
    const bool do_all = BU_STR_EQUAL(argv[0], "ALL");
    if (!do_ec && !do_pc && !do_vertex && !do_group && !do_loops && !do_ssi && !do_fill &&
	    !do_seam && !do_snap && !do_patch && !do_all) {
	bu_vls_printf(vls, "Invalid repair subcommand: %s\n%s", argv[0], usage);
	return BRLCAD_ERROR;
    }

    const bool preview = (do_vertex || do_group) && argc > 1 && BU_STR_EQUAL(argv[1], "-n");
    const int option = preview ? 2 : 1;
    const bool propagate = do_group && argc > option && BU_STR_EQUAL(argv[option], "-p");
    fastf_t limit = 0.0;
    if (propagate && (argc <= option + 1 || bu_opt_fastf_t(vls, 1, argv + option + 1, &limit) < 0 ||
		!ON_IsValid(limit) || limit <= 0.0)) {
	bu_vls_printf(vls, "GROUP -p requires a positive finite distance in mm.\n");
	return BRLCAD_ERROR;
    }
    if (do_group && !preview && !propagate && (argc < 2 || !BU_STR_EQUAL(argv[1], "-w"))) {
	bu_vls_printf(vls, "GROUP requires -n, -w or -p limit-mm.\n");
	return BRLCAD_ERROR;
    }
    if (!preview) {
	GED_CHECK_READ_ONLY(gb->gedp, BRLCAD_ERROR);
    }
    const auto *bip = static_cast<const struct rt_brep_internal *>(gb->intern.idb_ptr);
    ON_Brep &brep = *bip->brep;

    const bool poles = do_seam && argc > 1 && BU_STR_EQUAL(argv[1], "-p");
    const int first_index = propagate ? option + 2 : (poles || do_group ? 2 : option);
    auto collect_indices = [&](std::set<int> &out, int max_count) -> bool {
	if (_brep_indices(out, vls, argc - first_index, argv + first_index, max_count) != BRLCAD_OK)
	    return false;
	for (int idx : out) {
	    if (idx < 0 || idx >= max_count) {
		bu_vls_printf(vls, "Invalid index: %d\n", idx);
		return false;
	    }
	}
	if (out.empty()) {
	    if (argc > first_index) {
		bu_vls_printf(vls, "No indices specified.\n");
		return false;
	    }
	    for (int idx = 0; idx < max_count; ++idx)
		out.insert(idx);
	}
	return true;
    };

    if (do_all) {
	int n_ec = 0, n_pc = 0, n_ssi = 0, n_loops = 0;
	for (int i = 0; i < brep.m_E.Count(); ++i)
	    if (brep.m_E[i].m_edge_index != -1)
		(void)repair_edge(brep, i, n_ec);
	for (int i = 0; i < brep.m_T.Count(); ++i)
	    if (brep.m_T[i].m_trim_index != -1)
		(void)repair_pcurve(brep, i, n_pc);
	for (int i = 0; i < brep.m_E.Count(); ++i)
	    if (brep.m_E[i].m_edge_index != -1)
		(void)repair_edge_ssi(brep, i, n_ssi);
	for (int i = 0; i < brep.m_F.Count(); ++i)
	    if (brep.m_F[i].m_face_index != -1)
		(void)repair_face_loops(brep, i, n_loops);

	const int total = n_ec + n_pc + n_ssi + n_loops;
	if (total > 0) {
	    brep.CullUnused2dCurves();
	    brep.CullUnused3dCurves();
	    brep.CullUnusedSurfaces();
	    refresh_brep_flags(brep);
	}
	/* Query validity before _brep_write_edit(), since rt_db_put_internal()
	 * frees gb->intern (including brep). */
	const bool is_valid = brep.IsValid();
	if (total > 0 && _brep_write_edit(gb) != BRLCAD_OK)
	    return BRLCAD_ERROR;
	bu_vls_printf(vls, "Repaired EC=%d, PC=%d, SSI=%d, LOOPS=%d (valid=%s).\n",
		n_ec, n_pc, n_ssi, n_loops, is_valid ? "yes" : "no");
	return BRLCAD_OK;
    }

    int repaired = 0;
    if (do_ec) {
	std::set<int> edges;
	if (!collect_indices(edges, brep.m_E.Count()))
	    return BRLCAD_ERROR;
	for (int edge_index : edges) {
	    if (brep.m_E[edge_index].m_edge_index == -1)
		continue;
	    const char *error = repair_edge(brep, edge_index, repaired);
	    if (error) {
		bu_vls_printf(vls, "Cannot repair edge %d: %s. No changes written.\n", edge_index, error);
		return BRLCAD_ERROR;
	    }
	}
	if (repaired) {
	    if (!brep.CullUnused3dCurves()) {
		bu_vls_printf(vls, "Could not remove unused 3D curves. No changes written.\n");
		return BRLCAD_ERROR;
	    }
	    if (_brep_write_edit(gb) != BRLCAD_OK)
		return BRLCAD_ERROR;
	}
	bu_vls_printf(vls, "Repaired %d edge curve(s).\n", repaired);
	return BRLCAD_OK;
    }

    if (do_pc) {
	std::set<int> trims;
	if (!collect_indices(trims, brep.m_T.Count()))
	    return BRLCAD_ERROR;
	for (int trim_index : trims) {
	    if (brep.m_T[trim_index].m_trim_index == -1)
		continue;
	    const char *error = repair_pcurve(brep, trim_index, repaired);
	    if (error) {
		bu_vls_printf(vls, "Cannot repair trim %d: %s. No changes written.\n", trim_index, error);
		return BRLCAD_ERROR;
	    }
	}
	if (repaired) {
	    brep.CullUnused2dCurves();
	    if (_brep_write_edit(gb) != BRLCAD_OK)
		return BRLCAD_ERROR;
	}
	bu_vls_printf(vls, "Repaired %d trim pcurve(s).\n", repaired);
	return BRLCAD_OK;
    }

    if (do_vertex || do_group) {
	std::set<int> vertices;
	if (!collect_indices(vertices, brep.m_V.Count()))
	    return BRLCAD_ERROR;
	const bool was_solid = brep.IsSolid();
	if (do_group) {
	    if (!brep.IsValid()) {
		bu_vls_printf(vls, "GROUP requires a structurally valid BRep. No changes written.\n");
		return BRLCAD_ERROR;
	    }
	    if (!repair_groups(brep, vertices, limit, vls, repaired))
		return BRLCAD_ERROR;
	} else if (repair_vertices(brep, vertices, preview, vls, repaired) != BRLCAD_OK) {
	    return BRLCAD_ERROR;
	}
	if (repaired) {
	    brep.ClearBoundingBox();
	    if (!validate_seam_edit(brep, was_solid, vls))
		return BRLCAD_ERROR;
	    if (!preview && _brep_write_edit(gb) != BRLCAD_OK)
		return BRLCAD_ERROR;
	}
	if (do_group) {
	    const char *result = propagate ? "Refitted eligible regions.\n" : "Rebuilt eligible wall groups.\n";
	    bu_vls_printf(vls, "%s", preview || !repaired ? "No changes written.\n" : result);
	}
	return BRLCAD_OK;
    }

    if (do_loops) {
	std::set<int> faces;
	if (!collect_indices(faces, brep.m_F.Count()))
	    return BRLCAD_ERROR;
	for (int face_index : faces) {
	    if (brep.m_F[face_index].m_face_index == -1)
		continue;
	    const char *error = repair_face_loops(brep, face_index, repaired);
	    if (error) {
		bu_vls_printf(vls, "Cannot repair face %d loops: %s. No changes written.\n", face_index, error);
		return BRLCAD_ERROR;
	    }
	}
	if (repaired) {
	    brep.CullUnused2dCurves();
	    if (_brep_write_edit(gb) != BRLCAD_OK)
		return BRLCAD_ERROR;
	}
	bu_vls_printf(vls, "Repaired %d face loop set(s).\n", repaired);
	return BRLCAD_OK;
    }

    if (do_fill) {
	const bool smooth = argc == 4 && BU_STR_EQUAL(argv[1], "-s");
	if (argc == 1) {
	    const char *error = repair_fill_auto(brep, repaired);
	    if (error) {
		bu_vls_printf(vls, "Cannot FILL gaps: %s. No changes written.\n", error);
		return BRLCAD_ERROR;
	    }
	} else if (argc == 3 || smooth) {
	    int edges[2];
	    for (int i = 0; i < 2; ++i) {
		const char *arg = argv[argc - 2 + i];
		char *end = nullptr;
		const long value = std::strtol(arg, &end, 10);
		if (arg == end || *end || value < 0 || value >= brep.m_E.Count()) {
		    bu_vls_printf(vls, "Invalid boundary edge: %s.\n", arg);
		    return BRLCAD_ERROR;
		}
		edges[i] = static_cast<int>(value);
	    }
	    if (!add_ruled_fill_for_pair(brep, edges[0], edges[1]) ||
		    (smooth && !smooth_fill(brep, edges[0], edges[1]))) {
		bu_vls_printf(vls, "Cannot create %s fill between edges %d and %d. No changes written.\n",
			smooth ? "smooth" : "ruled", edges[0], edges[1]);
		return BRLCAD_ERROR;
	    }
	    ++repaired;
	} else {
	    bu_vls_printf(vls, "Usage: brep <objname> repair FILL [[-s] edgeA edgeB]\n");
	    return BRLCAD_ERROR;
	}
	if (repaired) {
	    if (smooth)
		brep.CullUnused3dCurves();
	    refresh_brep_flags(brep);
	    if (smooth && !validate_seam_edit(brep, false, vls))
		return BRLCAD_ERROR;
	    if (_brep_write_edit(gb) != BRLCAD_OK)
		return BRLCAD_ERROR;
	}
	bu_vls_printf(vls, "Added %d %s fill face(s).\n", repaired, smooth ? "smooth" : "ruled");
	return BRLCAD_OK;
    }

    if (do_seam) {
	std::set<int> faces;
	if (!collect_indices(faces, brep.m_F.Count()))
	    return BRLCAD_ERROR;
	if (!brep.IsValidTopology()) {
	    bu_vls_printf(vls, "SEAM requires valid BRep topology. No changes written.\n");
	    return BRLCAD_ERROR;
	}
	const bool was_solid = brep.IsSolid();
	for (int fi : faces) {
	    ON_BrepFace &face = brep.m_F[fi];
	    if (face.m_face_index == -1)
		continue;
	    const char *error = poles ? repair_pole_pair(brep, face, faces, repaired) :
		repair_revolution_seam(brep, face, repaired);
	    if (error) {
		bu_vls_printf(vls, "Cannot relocate seam on face %d: %s. No changes written.\n", fi, error);
		return BRLCAD_ERROR;
	    }
	}
	if (repaired) {
	    const bool compacted = poles ? brep.Compact() :
		brep.CullUnused2dCurves() && brep.CullUnusedSurfaces();
	    if (!compacted) {
		bu_vls_printf(vls, "Could not remove unused geometry. No changes written.\n");
		return BRLCAD_ERROR;
	    }
	    brep.ClearBoundingBox();
	    if (!validate_seam_edit(brep, was_solid, vls) || _brep_write_edit(gb) != BRLCAD_OK)
		return BRLCAD_ERROR;
	}
	bu_vls_printf(vls, "Relocated %d periodic seam(s).\n", repaired);
	return BRLCAD_OK;
    }

    if (do_snap) {
	const bool was_solid = brep.IsSolid();
	std::set<int> edges;
	if (!collect_indices(edges, brep.m_E.Count()))
	    return BRLCAD_ERROR;
	for (int edge_index : edges) {
	    if (brep.m_E[edge_index].m_edge_index == -1)
		continue;
	    const char *error = repair_edge_snap(brep, edge_index, repaired);
	    if (error) {
		bu_vls_printf(vls, "Cannot SNAP-repair edge %d: %s. No changes written.\n", edge_index, error);
		return BRLCAD_ERROR;
	    }
	}
	if (repaired) {
	    brep.CullUnused3dCurves();
	    brep.CullUnusedSurfaces();
	    refresh_brep_flags(brep);
	    if (!validate_seam_edit(brep, was_solid, vls))
		return BRLCAD_ERROR;
	    if (_brep_write_edit(gb) != BRLCAD_OK)
		return BRLCAD_ERROR;
	}
	bu_vls_printf(vls, "Snapped %d edge seam(s).\n", repaired);
	return BRLCAD_OK;
    }

    if (do_patch) {
	std::set<int> faces;
	if (!collect_indices(faces, brep.m_F.Count()))
	    return BRLCAD_ERROR;
	for (int face_index : faces) {
	    if (brep.m_F[face_index].m_face_index == -1)
		continue;
	    const char *error = repair_face_patch(brep, face_index, repaired);
	    if (error) {
		bu_vls_printf(vls, "Cannot PATCH face %d: %s. No changes written.\n", face_index, error);
		return BRLCAD_ERROR;
	    }
	}
	if (repaired) {
	    brep.CullUnused2dCurves();
	    brep.CullUnusedSurfaces();
	    refresh_brep_flags(brep);
	    if (_brep_write_edit(gb) != BRLCAD_OK)
		return BRLCAD_ERROR;
	}
	bu_vls_printf(vls, "Patched %d face(s).\n", repaired);
	return BRLCAD_OK;
    }

    /* do_ssi */
    std::set<int> edges;
    if (!collect_indices(edges, brep.m_E.Count()))
	return BRLCAD_ERROR;
    for (int edge_index : edges) {
	if (brep.m_E[edge_index].m_edge_index == -1)
	    continue;
	const char *error = repair_edge_ssi(brep, edge_index, repaired);
	if (error) {
	    bu_vls_printf(vls, "Cannot SSI-repair edge %d: %s. No changes written.\n", edge_index, error);
	    return BRLCAD_ERROR;
	}
    }
    if (repaired) {
	brep.CullUnused2dCurves();
	brep.CullUnused3dCurves();
	brep.CullUnusedSurfaces();
	brep.SetTolerancesBoxesAndFlags(false, true, true, true, true, true, true, true);
	if (_brep_write_edit(gb) != BRLCAD_OK)
	    return BRLCAD_ERROR;
    }
    bu_vls_printf(vls, "Repaired %d edge(s) via SSI.\n", repaired);
    return BRLCAD_OK;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
