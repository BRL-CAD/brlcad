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
loft_trim(ON_NurbsCurve &curve, const ON_BrepTrim &trim, const ON_Surface &surface)
{
    constexpr int max_segments = 1024;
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
    if (!eA.ProxyCurve() || !eB.ProxyCurve())
	return false;

    /* Orient each boundary edge opposite its existing trim so the new fill
     * face forms valid manifold mated edges. */
    const bool bRevA = (brep.m_T[eA.m_ti[0]].m_bRev3d == 0);
    const bool bRevB = (brep.m_T[eB.m_ti[0]].m_bRev3d == 0);

    /* Verify anti-parallel alignment around the strip loop (south A goes
     * start->end, north B goes end->start in NewRuledFace). */
    const ON_3dPoint a0 = bRevA ? eA.PointAtEnd() : eA.PointAtStart();
    const ON_3dPoint a1 = bRevA ? eA.PointAtStart() : eA.PointAtEnd();
    const ON_3dPoint b0 = bRevB ? eB.PointAtEnd() : eB.PointAtStart();
    const ON_3dPoint b1 = bRevB ? eB.PointAtStart() : eB.PointAtEnd();
    const double aligned_dist = a0.DistanceTo(b1) + a1.DistanceTo(b0);
    const double twisted_dist = a0.DistanceTo(b0) + a1.DistanceTo(b1);
    const bool use_revB = (aligned_dist <= twisted_dist) ? bRevB : !bRevB;

    return brep.NewRuledFace(brep.m_E[eA_idx], bRevA, brep.m_E[eB_idx], use_revB) != nullptr;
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

static bool
fit_nurbs_surface_boundary_cvs(ON_NurbsSurface &ns,
	const std::vector<ON_2dPoint> &uvs,
	const std::vector<ON_3dPoint> &targets)
{
    const size_t M = uvs.size();
    if (M < 2 || M != targets.size() || !ns.IsValid())
	return false;

    const int ord_u = ns.Order(0);
    const int ord_v = ns.Order(1);
    const int cv_u = ns.CVCount(0);
    const int cv_v = ns.CVCount(1);
    const double *ku = ns.Knot(0);
    const double *kv = ns.Knot(1);
    if (!ku || !kv || ord_u < 2 || ord_v < 2)
	return false;

    const bool is_rat = ns.IsRational();
    std::map<std::pair<int, int>, int> active_cvs;
    std::vector<std::pair<int, int>> cv_list;
    std::vector<std::vector<std::pair<int, double>>> row_entries(M);
    std::vector<double> Nu(static_cast<size_t>(ord_u * ord_u));
    std::vector<double> Nv(static_cast<size_t>(ord_v * ord_v));

    Eigen::MatrixXd R(static_cast<Eigen::Index>(M), 3);
    for (size_t k = 0; k < M; ++k) {
	const double u = std::clamp(uvs[k].x, ns.Domain(0).Min(), ns.Domain(0).Max());
	const double v = std::clamp(uvs[k].y, ns.Domain(1).Min(), ns.Domain(1).Max());
	ON_3dPoint cur;
	if (!ns.EvPoint(u, v, cur) || !cur.IsValid())
	    return false;
	R(static_cast<Eigen::Index>(k), 0) = targets[k].x - cur.x;
	R(static_cast<Eigen::Index>(k), 1) = targets[k].y - cur.y;
	R(static_cast<Eigen::Index>(k), 2) = targets[k].z - cur.z;

	const int iu = ON_NurbsSpanIndex(ord_u, cv_u, ku, u, 0, 0);
	const int iv = ON_NurbsSpanIndex(ord_v, cv_v, kv, v, 0, 0);
	if (!ON_EvaluateNurbsBasis(ord_u, ku + iu, u, Nu.data()) ||
		!ON_EvaluateNurbsBasis(ord_v, kv + iv, v, Nv.data()))
	    return false;

	double denom = 0.0;
	for (int a = 0; a < ord_u; ++a) {
	    for (int b = 0; b < ord_v; ++b) {
		const double w = is_rat ? ns.Weight(iu + a, iv + b) : 1.0;
		denom += w * Nu[static_cast<size_t>(a)] * Nv[static_cast<size_t>(b)];
	    }
	}
	if (std::fabs(denom) <= SMALL_FASTF)
	    return false;

	for (int a = 0; a < ord_u; ++a) {
	    for (int b = 0; b < ord_v; ++b) {
		const double w = is_rat ? ns.Weight(iu + a, iv + b) : 1.0;
		const double basis = (w * Nu[static_cast<size_t>(a)] * Nv[static_cast<size_t>(b)]) / denom;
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

    const Eigen::Index K = static_cast<Eigen::Index>(cv_list.size());
    if (K == 0)
	return false;

    Eigen::MatrixXd A = Eigen::MatrixXd::Zero(static_cast<Eigen::Index>(M), K);
    for (size_t k = 0; k < M; ++k) {
	for (const auto &e : row_entries[k])
	    A(static_cast<Eigen::Index>(k), e.first) += e.second;
    }

    /* Regularized normal equations: minimize boundary error + lambda * ||dP||^2
     * so control points move minimally and stay well-conditioned. */
    constexpr double lambda = 1.0e-4;
    Eigen::MatrixXd ATA = A.transpose() * A;
    ATA.diagonal().array() += lambda;
    Eigen::LDLT<Eigen::MatrixXd> ldlt(ATA);
    if (ldlt.info() != Eigen::Success)
	return false;
    const Eigen::MatrixXd dP = ldlt.solve(A.transpose() * R);
    if (!dP.allFinite())
	return false;

    for (size_t c = 0; c < cv_list.size(); ++c) {
	const int i = cv_list[c].first;
	const int j = cv_list[c].second;
	ON_3dPoint pt;
	if (!ns.GetCV(i, j, pt))
	    return false;
	pt.x += dP(static_cast<Eigen::Index>(c), 0);
	pt.y += dP(static_cast<Eigen::Index>(c), 1);
	pt.z += dP(static_cast<Eigen::Index>(c), 2);
	if (is_rat) {
	    const double w = ns.Weight(i, j);
	    ON_4dPoint hpt(pt.x * w, pt.y * w, pt.z * w, w);
	    if (!ns.SetCV(i, j, hpt))
		return false;
	} else if (!ns.SetCV(i, j, pt)) {
	    return false;
	}
    }
    return ns.IsValid();
}

static const char *
repair_edge_snap(ON_Brep &brep, int edge_index, int &repaired)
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
    if (!s0 || !s1 || !s0->IsValid() || !s1->IsValid() ||
	    !t0.ProxyCurve() || !t1.ProxyCurve())
	return "adjacent trim or surface is invalid";

    constexpr int M = 25;
    std::vector<ON_2dPoint> uv0(M), uv1(M);
    std::vector<ON_3dPoint> mids(M);
    const ON_Interval d0 = t0.Domain();
    const ON_Interval d1 = t1.Domain();
    double max_gap = 0.0;
    for (int k = 0; k < M; ++k) {
	const double frac = static_cast<double>(k) / (M - 1);
	const double p0 = d0.ParameterAt(t0.m_bRev3d ? (1.0 - frac) : frac);
	const double p1 = d1.ParameterAt(t1.m_bRev3d ? (1.0 - frac) : frac);
	ON_3dPoint q0, q1, r0, r1;
	if (!t0.EvPoint(p0, q0) || !t1.EvPoint(p1, q1) ||
		!s0->EvPoint(q0.x, q0.y, r0) || !s1->EvPoint(q1.x, q1.y, r1))
	    return "could not sample trim curves on adjacent surfaces";
	uv0[static_cast<size_t>(k)] = ON_2dPoint(q0.x, q0.y);
	uv1[static_cast<size_t>(k)] = ON_2dPoint(q1.x, q1.y);
	mids[static_cast<size_t>(k)] = 0.5 * (r0 + r1);
	max_gap = std::max(max_gap, r0.DistanceTo(r1));
    }

    const double tol = repair_tolerance(edge.m_tolerance);
    if (max_gap <= tol)
	return nullptr;

    std::unique_ptr<ON_NurbsSurface> ns0(new ON_NurbsSurface);
    std::unique_ptr<ON_NurbsSurface> ns1(new ON_NurbsSurface);
    if (!s0->GetNurbForm(*ns0) || !s1->GetNurbForm(*ns1))
	return "could not convert adjacent surfaces to NURBS form";

    if (!fit_nurbs_surface_boundary_cvs(*ns0, uv0, mids) ||
	    !fit_nurbs_surface_boundary_cvs(*ns1, uv1, mids))
	return "regularized CV boundary fit failed";

    const int si0 = brep.AddSurface(ns0.get());
    const int si1 = brep.AddSurface(ns1.get());
    if (si0 < 0 || si1 < 0)
	return "could not add adjusted NURBS surfaces";
    ns0.release();
    ns1.release();
    set_face_surface(brep, f0, si0);
    set_face_surface(brep, f1, si1);

    /* Rebuild the 3D edge curve from the snapped surface trim. */
    std::unique_ptr<ON_NurbsCurve> lifted(new ON_NurbsCurve);
    if (loft_trim(*lifted, t0, *f0.SurfaceOf())) {
	const ON_Interval edom = edge.Domain();
	if (edom.IsIncreasing())
	    lifted->SetDomain(edom.Min(), edom.Max());
	const int c3i = brep.AddEdgeCurve(lifted.get());
	if (c3i >= 0) {
	    lifted.release();
	    edge.ChangeEdgeCurve(c3i);
	}
    }
    ++repaired;
    return nullptr;
}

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
	"brep [options] <objname> repair LOOPS [face-index ...]\n"
	"  Fix 2D loop closure, orientation, and outer/inner classification.\n"
	"brep [options] <objname> repair SSI [edge-index ...]\n"
	"  Re-intersect adjacent surfaces (with optional domain extension) and\n"
	"  re-trim drifted edges.\n"
	"brep [options] <objname> repair FILL [edgeA edgeB]\n"
	"  Add ruled fill strip face(s) across naked boundary edge pairs.\n"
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
    const bool do_loops = BU_STR_EQUAL(argv[0], "LOOPS");
    const bool do_ssi = BU_STR_EQUAL(argv[0], "SSI");
    const bool do_fill = BU_STR_EQUAL(argv[0], "FILL");
    const bool do_snap = BU_STR_EQUAL(argv[0], "SNAP");
    const bool do_patch = BU_STR_EQUAL(argv[0], "PATCH");
    const bool do_all = BU_STR_EQUAL(argv[0], "ALL");
    if (!do_ec && !do_pc && !do_loops && !do_ssi && !do_fill && !do_snap && !do_patch && !do_all) {
	bu_vls_printf(vls, "Invalid repair subcommand: %s\n%s", argv[0], usage);
	return BRLCAD_ERROR;
    }

    GED_CHECK_READ_ONLY(gb->gedp, BRLCAD_ERROR);
    const auto *bip = static_cast<const struct rt_brep_internal *>(gb->intern.idb_ptr);
    ON_Brep &brep = *bip->brep;

    auto collect_indices = [&](std::set<int> &out, int max_count) -> bool {
	if (_brep_indices(out, vls, argc - 1, argv + 1, max_count) != BRLCAD_OK)
	    return false;
	for (int idx : out) {
	    if (idx < 0 || idx >= max_count) {
		bu_vls_printf(vls, "Invalid index: %d\n", idx);
		return false;
	    }
	}
	if (out.empty()) {
	    if (argc > 1) {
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
	if (argc == 1) {
	    const char *error = repair_fill_auto(brep, repaired);
	    if (error) {
		bu_vls_printf(vls, "Cannot FILL gaps: %s. No changes written.\n", error);
		return BRLCAD_ERROR;
	    }
	} else if (argc == 3) {
	    char *endA = nullptr;
	    char *endB = nullptr;
	    const int eA = static_cast<int>(std::strtol(argv[1], &endA, 10));
	    const int eB = static_cast<int>(std::strtol(argv[2], &endB, 10));
	    if (!endA || *endA != '\0' || !endB || *endB != '\0' ||
		    !add_ruled_fill_for_pair(brep, eA, eB)) {
		bu_vls_printf(vls, "Cannot create ruled fill face between edges %d and %d. No changes written.\n", eA, eB);
		return BRLCAD_ERROR;
	    }
	    ++repaired;
	} else {
	    bu_vls_printf(vls, "Usage: brep <objname> repair FILL [edgeA edgeB]\n");
	    return BRLCAD_ERROR;
	}
	if (repaired) {
	    refresh_brep_flags(brep);
	    if (_brep_write_edit(gb) != BRLCAD_OK)
		return BRLCAD_ERROR;
	}
	bu_vls_printf(vls, "Added %d ruled fill face(s).\n", repaired);
	return BRLCAD_OK;
    }

    if (do_snap) {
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
