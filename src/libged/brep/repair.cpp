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
#include <memory>
#include <set>
#include <vector>

#include "bn/tol.h"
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

int
brep_repair(struct _ged_brep_info *gb, int argc, const char **argv)
{
    struct bu_vls *vls = gb->gedp->ged_result_str;
    const char *usage = "brep [options] <objname> repair EC [edge-index ...]\n"
	"Rebuild invalid 3D edge curves from 2D trims; omit indices to check all edges.\n";
    if (!argc || BU_STR_EQUAL(argv[0], HELPFLAG) ||
	(argc == 2 && BU_STR_EQUAL(argv[0], "EC") && BU_STR_EQUAL(argv[1], HELPFLAG))) {
	bu_vls_printf(vls, "%s", usage);
	return BRLCAD_OK;
    }
    if (!BU_STR_EQUAL(argv[0], "EC")) {
	bu_vls_printf(vls, "Invalid repair subcommand: %s\n%s", argv[0], usage);
	return BRLCAD_ERROR;
    }

    GED_CHECK_READ_ONLY(gb->gedp, BRLCAD_ERROR);
    const auto *bip = static_cast<const struct rt_brep_internal *>(gb->intern.idb_ptr);
    ON_Brep &brep = *bip->brep;
    std::set<int> edges;
    if (_brep_indices(edges, vls, argc - 1, argv + 1, brep.m_E.Count()) != BRLCAD_OK)
	return BRLCAD_ERROR;
    for (int edge_index : edges) {
	if (edge_index < 0 || edge_index >= brep.m_E.Count()) {
	    bu_vls_printf(vls, "Invalid edge index: %d\n", edge_index);
	    return BRLCAD_ERROR;
	}
    }
    if (edges.empty()) {
	if (argc > 1) {
	    bu_vls_printf(vls, "No edge indices specified.\n");
	    return BRLCAD_ERROR;
	}
	for (int edge_index = 0; edge_index < brep.m_E.Count(); ++edge_index) {
	    if (brep.m_E[edge_index].m_edge_index != -1)
		edges.insert(edge_index);
	}
    }

    int repaired = 0;
    for (int edge_index : edges) {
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

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
