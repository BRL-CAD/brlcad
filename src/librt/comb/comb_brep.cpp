/*                    C O M B _ B R E P . C P P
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
/** @file comb_brep.cpp
 *
 * Convert a combination to b-rep form (with NURBS boolean evaluations)
 *
 */

#include "common.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <iomanip>
#include <iterator>
#include <limits>
#include <list>
#include <locale>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "raytrace.h"
#include "bg/plane.h"
#include "bg/trimesh.h"
#include "bn/mat.h"
#include "bu/app.h"
#include "bu/datetime.h"
#include "bu/file.h"
#include "bu/process.h"
#include "bu/str.h"
#include "rt/geom.h"
#include "rt/comb.h"
#include "rt/primitives/pipe.h"
#include "nmg.h"
#include "brep.h"

#include "../librt_private.h"
#include "primitives/dsp/dsp.h"
#include "../../libbrep/boolean_caps.h"
#include "../../libbrep/boolean_gap.h"
#include "../../libbrep/boolean_source.h"
#include "../../libbrep/boolean_topology.h"

static const fastf_t BREP_BOOLEAN_REGULARIZATION_SCALES[] = {0.20, 0.50, 0.90};
static const unsigned int BREP_BOOLEAN_REGULARIZATION_JITTER_STEPS = 10;
static const fastf_t BREP_BOOLEAN_REGULARIZATION_JITTER_SPAN = 0.10;
static const double BREP_BOOLEAN_REGULARIZATION_ANGLE_TOLERANCE =
    ON_PI / 1800.0;
static const fastf_t BREP_BOOLEAN_HALFSPACE_INTERIOR_WITNESS_DISTANCE = 1.0;
static const double BREP_BOOLEAN_HALFSPACE_MARGIN_MULTIPLIER = 2.0;
static const double BREP_BOOLEAN_TRANSFORM_APPROXIMATION_TOLERANCE_SCALE = 0.5;
/* Legacy ARBs are commonly rounded enough to make nominally planar faces
 * fail the absolute modeling tolerance.  Accept a repaired ARB only when the
 * maximum vertex displacement is both a small fraction of its own span and
 * absolutely bounded in model space.  rt_arb_repair independently limits the
 * convex-hull volume change to two percent. */
static const fastf_t BREP_BOOLEAN_ARB_REPAIR_RELATIVE_LIMIT = 0.005;
static const fastf_t BREP_BOOLEAN_ARB_REPAIR_TOLERANCE_MULTIPLIER = 200.0;


const char *
rt_brep_failure_stage_description(enum rt_brep_failure_stage stage)
{
    switch (stage) {
	case RT_BREP_FAILURE_STAGE_NONE:
	    return "none";
	case RT_BREP_FAILURE_STAGE_TREE_STRUCTURE:
	    return "tree_structure";
	case RT_BREP_FAILURE_STAGE_LEAF_LOOKUP:
	    return "leaf_lookup";
	case RT_BREP_FAILURE_STAGE_LEAF_IMPORT:
	    return "leaf_import";
	case RT_BREP_FAILURE_STAGE_LEAF_CONVERSION:
	    return "leaf_conversion";
	case RT_BREP_FAILURE_STAGE_LEAF_TRANSFORM:
	    return "leaf_transform";
	case RT_BREP_FAILURE_STAGE_BOOLEAN_EVALUATION:
	    return "boolean_evaluation";
	case RT_BREP_FAILURE_STAGE_OUTPUT_VALIDATION:
	    return "output_validation";
	default:
	    return "unknown";
    }
}


const char *
rt_brep_failure_reason_description(enum rt_brep_failure_reason reason)
{
    switch (reason) {
	case RT_BREP_FAILURE_REASON_NONE:
	    return "none";
	case RT_BREP_FAILURE_REASON_INVALID_TREE:
	    return "invalid_tree";
	case RT_BREP_FAILURE_REASON_MISSING_OBJECT:
	    return "missing_object";
	case RT_BREP_FAILURE_REASON_INVALID_OBJECT:
	    return "invalid_object";
	case RT_BREP_FAILURE_REASON_UNSUPPORTED_OBJECT:
	    return "unsupported_object";
	case RT_BREP_FAILURE_REASON_INVALID_TRANSFORM:
	    return "invalid_transform";
	case RT_BREP_FAILURE_REASON_BOOLEAN_INDETERMINATE:
	    return "boolean_indeterminate";
	case RT_BREP_FAILURE_REASON_WORK_BUDGET:
	    return "work_budget";
	case RT_BREP_FAILURE_REASON_OUTPUT_INVALID:
	    return "output_invalid";
	case RT_BREP_FAILURE_REASON_OUTPUT_NOT_SOLID:
	    return "output_not_solid";
	case RT_BREP_FAILURE_REASON_INTERNAL_ERROR:
	    return "internal_error";
	default:
	    return "unknown";
    }
}


enum BooleanRegularizationBound {
    BREP_BOOLEAN_REGULARIZATION_INNER,
    BREP_BOOLEAN_REGULARIZATION_OUTER
};


/* Internal-only result.  A halfspace has no finite B-Rep by itself, but an
 * enclosing intersection may be able to evaluate the other operand first and
 * supply the finite clipping context it needs. */
static const int BREP_BOOLEAN_FINITE_CONTEXT_REQUIRED = -1000;


static bool
boolean_status_retryable(int status)
{
    return status == BREP_BOOLEAN_FAILURE ||
	status == BREP_BOOLEAN_INDETERMINATE;
}


namespace {

// At a pole every longitude has the same image. A single trim crossing
// it can arrive a full turn away from the next trim. The neighboring
// trims select the two meridians and the shared 3D arc selects the pole.
struct PoleCrossing {
    ON_2dPoint start, end;
    ON_3dPoint pole;
    double latitude;
    bool wrapped;
};


static bool
pole_crossing(PoleCrossing &crossing, const ON_BrepTrim &trim,
    const ON_Arc &arc, double tol)
{
    const auto *surface = ON_RevSurface::Cast(trim.SurfaceOf());
    const auto *loop = trim.Loop();
    ON_Sphere sphere;
    if (trim.m_type != ON_BrepTrim::mated || !loop || loop->m_type != ON_BrepLoop::outer ||
	!surface || surface->m_bTransposed || !surface->IsClosed(0) ||
	!surface->IsSingular(0) || !surface->IsSingular(2) ||
	!surface->IsSphere(&sphere, tol) || sphere.Center().DistanceTo(arc.Center()) > tol ||
	std::fabs(sphere.Radius() - arc.Radius()) > tol)
	return false;

    const int slot = loop->m_ti.Search(trim.m_trim_index);
    const int n = loop->TrimCount();
    if (slot < 0 || n < 2)
	return false;
    const ON_Interval u = surface->Domain(0), v = surface->Domain(1);
    const ON_2dPoint p(loop->Trim((slot + n - 1) % n)->PointAtEnd());
    const ON_2dPoint q(loop->Trim((slot + 1) % n)->PointAtStart());
    const double du = boolean_uv_roundoff(u.Length(), ON_ZERO_TOLERANCE);
    if (!p.IsValid() || !q.IsValid() || !v.Includes(p.y, true) || !v.Includes(q.y, true) ||
	std::min(p.x, q.x) < u.Min() - du || std::max(p.x, q.x) > u.Max() + du ||
	std::fabs(std::fabs(p.x - q.x) - 0.5 * u.Length()) > du)
	return false;

    crossing.wrapped = false;
    for (int end : {0, 1}) {
	const auto &uv = end ? q : p;
	const auto original = trim.PointAt(trim.Domain()[end]);
	const double gap = std::fabs(original.x - uv.x);
	if (gap > du) {
	    if (std::fabs(gap - u.Length()) > du)
		return false;
	    crossing.wrapped = true;
	}
	const auto point = surface->PointAt(uv.x, uv.y);
	const bool last = trim.m_bRev3d ? end == 0 : end == 1;
	const auto endpoint = last ? arc.EndPoint() : arc.StartPoint();
	if (!point.IsValid() || !original.IsValid() || point.DistanceTo(endpoint) > tol ||
	    point.DistanceTo(surface->PointAt(original.x, original.y)) > tol)
	    return false;
    }

    // The north boundary runs westward on a counterclockwise outer loop.
    crossing.start = p;
    crossing.end = q;
    crossing.latitude = p.x > q.x ? v.Max() : v.Min();
    crossing.pole = surface->PointAt(p.x, crossing.latitude);
    return arc.ClosestPointTo(crossing.pole).DistanceTo(crossing.pole) <= tol;
}


static bool
replace_pole_trim(ON_Brep &b, int ti, const PoleCrossing &crossing,
    const int edges[2], int vertex)
{
    auto &loop = *b.m_T[ti].Loop();
    const int n = loop.TrimCount();
    const int slot = loop.m_ti.Search(ti);
    const bool reversed = b.m_T[ti].m_bRev3d;
    if (slot < 0)
	return false;
    const auto &p = crossing.start;
    const auto &q = crossing.end;
    const auto side = p.x > q.x ? ON_Surface::N_iso : ON_Surface::S_iso;
    const ON_2dPoint a(p.x, crossing.latitude), c(q.x, crossing.latitude);
    auto meridian = [&](int edge, const ON_2dPoint &from, const ON_2dPoint &to) {
	int ci = b.AddTrimCurve(new ON_LineCurve(from, to));
	auto &trim = b.NewTrim(b.m_E[edge], reversed, loop, ci);
	trim.m_type = ON_BrepTrim::mated;
	trim.m_tolerance[0] = trim.m_tolerance[1] = 0.0;
	return b.SetTrimIsoFlags(trim);
    };
    if (!meridian(edges[reversed ? 1 : 0], p, a))
	return false;
    auto &pole = b.NewSingularTrim(b.m_V[vertex], loop, side,
	b.AddTrimCurve(new ON_LineCurve(a, c)));
    pole.m_tolerance[0] = pole.m_tolerance[1] = 0.0;
    if (!meridian(edges[reversed ? 0 : 1], c, q))
	return false;

    int *order = loop.m_ti.Array();
    std::rotate(order + slot, order + n, order + loop.TrimCount());
    b.DeleteTrim(b.m_T[ti], false);
    return b.SetTrimBoundingBoxes(loop, false);
}


static bool
split_pole_edge(ON_Brep &b, int ei, const ON_Arc &arc,
    const PoleCrossing sides[2], double tol)
{
    const auto &edge = b.m_E[ei];
    const auto &pole = sides[0].pole;
    if (pole.DistanceTo(sides[1].pole) > tol)
	return false;

    // The curve may use rational parameters. Bracket the pole using
    // its tangent and split the original curve in its own domain.
    const auto tangent = ON_CrossProduct(arc.Normal(), pole - arc.Center());
    ON_Interval range = edge.Domain();
    if ((edge.PointAtStart() - pole) * tangent >= 0.0 ||
	(edge.PointAtEnd() - pole) * tangent <= 0.0)
	return false;
    while (range.Includes(range.Mid(), true)) {
	const double mid = range.Mid();
	range[(edge.PointAt(mid) - pole) * tangent < 0.0 ? 0 : 1] = mid;
    }
    const double cut = range.Mid();
    if (edge.PointAt(cut).DistanceTo(pole) > tol)
	return false;
    const int trims[] = {edge.m_ti[0], edge.m_ti[1]};
    const double edge_tol = edge.m_tolerance;
    std::unique_ptr<ON_Curve> curve(edge.DuplicateCurve());
    ON_Curve *left = nullptr, *right = nullptr;
    const bool split = curve && curve->Split(cut, left, right);
    std::unique_ptr<ON_Curve> parts[2];
    parts[0].reset(left);
    parts[1].reset(right);
    if (!split || !left || !right || left->PointAtEnd().DistanceTo(pole) > tol ||
	right->PointAtStart().DistanceTo(pole) > tol)
	return false;

    const int vertex = b.NewVertex(pole, tol).m_vertex_index;
    const int vertices[] = {edge.m_vi[0], vertex, edge.m_vi[1]};
    int edges[2];
    for (int i : {0, 1}) {
	const int ci = b.AddEdgeCurve(parts[i].release());
	edges[i] = b.NewEdge(b.m_V[vertices[i]], b.m_V[vertices[i + 1]], ci,
	    nullptr, edge_tol).m_edge_index;
    }
    for (int i : {0, 1})
	if (!replace_pole_trim(b, trims[i], sides[i], edges, vertex))
	    return false;
    b.DeleteEdge(b.m_E[ei], false);
    return true;
}


static bool
split_stored_pole_edges(ON_Brep &b)
{
    // Full face validation also tests UV closure. Check incidence
    // independently before following references in an invalid input.
    for (int i = 0; i < b.m_V.Count(); ++i)
	if (!b.IsValidVertex(i, nullptr))
	    return false;
    for (int i = 0; i < b.m_E.Count(); ++i)
	if (!b.IsValidEdge(i, nullptr))
	    return false;
    for (int i = 0; i < b.m_T.Count(); ++i)
	if (!b.IsValidTrim(i, nullptr))
	    return false;
    for (int i = 0; i < b.m_L.Count(); ++i)
	if (!b.IsValidLoopTopology(i, nullptr))
	    return false;

    const int n = b.m_E.Count();
    bool changed = false;
    for (int i = 0; i < n; ++i) {
	const auto &edge = b.m_E[i];
	if (edge.TrimCount() != 2 || edge.Trim(0)->m_li == edge.Trim(1)->m_li)
	    continue;
	const double tol = boolean_coordinate_roundoff_tolerance(edge.BoundingBox());
	ON_Arc arc;
	PoleCrossing sides[2];
	if (!(tol > 0.0) || !edge.IsArc(nullptr, &arc, tol) ||
	    !pole_crossing(sides[0], *edge.Trim(0), arc, tol) ||
	    !pole_crossing(sides[1], *edge.Trim(1), arc, tol) ||
	    !(sides[0].wrapped || sides[1].wrapped))
	    continue;
	if (!split_pole_edge(b, i, arc, sides, tol))
	    return false;
	changed = true;
    }
    return changed && b.Compact() && b.IsValid() && b.IsSolid();
}

} // namespace


static int
converted_brep_status(ON_Brep *brep, const char *source, bool stored = false)
{
    if (brep == NULL) {
	bu_log("%s B-Rep conversion produced no result.\n", source);
	return BREP_BOOLEAN_UNSUPPORTED;
    }
    if (brep->m_F.Count() == 0) {
	bu_log("%s B-Rep conversion produced no faces.\n", source);
	return BREP_BOOLEAN_INDETERMINATE;
    }
    ON_wString validation_text;
    ON_TextLog validation_log(validation_text);
    if (!brep->IsValid(&validation_log)) {
	if (stored) {
	    ON_Brep candidate(*brep);
	    if (split_stored_pole_edges(candidate)) {
		*brep = candidate;
		return BREP_BOOLEAN_SUCCESS;
	    }
	}
	const ON_String message(validation_text);
	bu_log("%s B-Rep conversion produced invalid topology%s%s.\n", source,
	    message.Array() && message.Array()[0] ? ": " : "",
	    message.Array() ? message.Array() : "");
	return BREP_BOOLEAN_INDETERMINATE;
    }
    if (!brep->IsSolid()) {
	bu_log("%s B-Rep conversion produced a non-solid result.\n", source);
	return BREP_BOOLEAN_INDETERMINATE;
    }
    return BREP_BOOLEAN_SUCCESS;
}


/* BRL-CAD matrices encode uniform scale in the homogeneous divisor at MSA.
 * OpenNURBS applies a general projective matrix directly to control points,
 * but several analytic surface implementations transform their vector data
 * without that division.  Convert the BRL-CAD representation to an equivalent
 * conventional affine matrix so points and vectors receive the same scale. */
static bool
brlcad_mat_affine_candidate(ON_Xform &xform, fastf_t *determinant,
	vect_t projective, const mat_t matrix)
{
    if (matrix == NULL || determinant == NULL || projective == NULL ||
	!std::isfinite(matrix[MSA]) || ZERO(matrix[MSA]))
    {
	return false;
    }

    const fastf_t homogeneous_scale = matrix[MSA];
    mat_t affine = MAT_INIT_IDN;
    for (size_t i = 0; i < 12; ++i) {
	affine[i] = matrix[i] / homogeneous_scale;
	if (!std::isfinite(affine[i])) {
	    return false;
	}
    }
    for (size_t i = 12; i < MSA; ++i) {
	const fastf_t projective_term = matrix[i] / homogeneous_scale;
	if (!std::isfinite(projective_term)) {
	    return false;
	}
	projective[i - 12] = projective_term;
    }

    *determinant = bn_mat_det3(affine);
    xform = ON_Xform(affine);
    if (!std::isfinite(*determinant) || !xform.IsValid() ||
	!xform.IsAffine() || xform.Rank() != 4)
    {
	return false;
    }
    return true;
}


static bool
brlcad_mat_to_opennurbs_affine(ON_Xform &xform, fastf_t *determinant,
	const mat_t matrix)
{
    vect_t projective;
    if (!brlcad_mat_affine_candidate(xform, determinant, projective,
	    matrix))
    {
	return false;
    }
    return ON_NearZero(projective[X], ON_ZERO_TOLERANCE) &&
	ON_NearZero(projective[Y], ON_ZERO_TOLERANCE) &&
	ON_NearZero(projective[Z], ON_ZERO_TOLERANCE);
}


/* Bound the point displacement caused by dropping a legacy matrix's
 * numerically nonzero projective row.  After normalization by MSA, the exact
 * map is A(p)/(1 + q.p), while the affine replacement is A(p). */
static bool
brlcad_mat_to_bounded_opennurbs_affine(ON_Xform &xform,
	fastf_t *determinant, fastf_t *model_error, const mat_t matrix,
	const ON_BoundingBox &source_bounds, fastf_t downstream_expansion,
	const struct bn_tol &tol)
{
    if (model_error == NULL || !source_bounds.IsValid() ||
	!std::isfinite(downstream_expansion) || !(downstream_expansion > 0.0))
    {
	return false;
    }
    *model_error = 0.0;

    vect_t projective;
    if (!brlcad_mat_affine_candidate(xform, determinant, projective,
	    matrix))
    {
	return false;
    }

    const double coordinate_extent[3] = {
	std::max(fabs(source_bounds.m_min.x), fabs(source_bounds.m_max.x)),
	std::max(fabs(source_bounds.m_min.y), fabs(source_bounds.m_max.y)),
	std::max(fabs(source_bounds.m_min.z), fabs(source_bounds.m_max.z))
    };
    double denominator_variation = 0.0;
    for (size_t coordinate = 0; coordinate < 3; ++coordinate) {
	denominator_variation += fabs(projective[coordinate]) *
	    coordinate_extent[coordinate];
    }
    if (!std::isfinite(denominator_variation) ||
	denominator_variation >= 1.0)
    {
	return false;
    }
    if (ZERO(denominator_variation)) {
	return true;
    }

    double maximum_output_coordinate[3] = {0.0, 0.0, 0.0};
    for (size_t row = 0; row < 3; ++row) {
	double interval_minimum = xform.m_xform[row][3];
	double interval_maximum = xform.m_xform[row][3];
	for (size_t column = 0; column < 3; ++column) {
	    const double coefficient = xform.m_xform[row][column];
	    const double source_minimum = source_bounds.m_min[
		static_cast<int>(column)];
	    const double source_maximum = source_bounds.m_max[
		static_cast<int>(column)];
	    interval_minimum += coefficient >= 0.0 ?
		coefficient * source_minimum : coefficient * source_maximum;
	    interval_maximum += coefficient >= 0.0 ?
		coefficient * source_maximum : coefficient * source_minimum;
	}
	if (!std::isfinite(interval_minimum) ||
	    !std::isfinite(interval_maximum))
	{
	    return false;
	}
	maximum_output_coordinate[row] = std::max(fabs(interval_minimum),
	    fabs(interval_maximum));
    }
    const double maximum_output_magnitude = std::hypot(
	maximum_output_coordinate[X], std::hypot(
	    maximum_output_coordinate[Y], maximum_output_coordinate[Z]));
    const double local_error = maximum_output_magnitude *
	denominator_variation / (1.0 - denominator_variation);
    const double bounded_model_error = local_error *
	std::max(1.0, static_cast<double>(downstream_expansion));
    const double allowed_error =
	BREP_BOOLEAN_TRANSFORM_APPROXIMATION_TOLERANCE_SCALE *
	(tol.dist > SMALL_FASTF ? tol.dist : BN_TOL_DIST);
    if (!std::isfinite(bounded_model_error) ||
	bounded_model_error > allowed_error || bounded_model_error > MAX_FASTF)
    {
	return false;
    }

    *model_error = static_cast<fastf_t>(bounded_model_error);
    return true;
}


/* Return a conservative upper bound on the amount by which the affine
 * portion of a BRL-CAD matrix can enlarge a displacement.  The spectral norm
 * is bounded by sqrt(||A||_1 ||A||_inf); unlike the Frobenius norm this gives
 * exactly one for an identity transform. */
static bool
brlcad_mat_expansion_bound(fastf_t *expansion, const mat_t matrix)
{
    if (expansion == NULL)
	return false;
    if (matrix == NULL || bn_mat_is_identity(matrix)) {
	*expansion = 1.0;
	return true;
    }
    ON_Xform affine_transform;
    fastf_t determinant = 0.0;
    vect_t projective;
    if (!brlcad_mat_affine_candidate(affine_transform, &determinant,
	    projective, matrix))
	return false;

    double row_norm = 0.0;
    double column_norm = 0.0;
    for (size_t row = 0; row < 3; ++row) {
	double row_sum = 0.0;
	for (size_t column = 0; column < 3; ++column) {
	    const double coefficient = std::fabs(
		affine_transform.m_xform[row][column]);
	    if (!std::isfinite(coefficient))
		return false;
	    row_sum += coefficient;
	}
	row_norm = std::max(row_norm, row_sum);
    }
    for (size_t column = 0; column < 3; ++column) {
	double column_sum = 0.0;
	for (size_t row = 0; row < 3; ++row)
	    column_sum += std::fabs(
		affine_transform.m_xform[row][column]);
	column_norm = std::max(column_norm, column_sum);
    }

    const double bound = std::sqrt(row_norm * column_norm);
    if (!std::isfinite(bound) || !(bound > 0.0) || bound > MAX_FASTF)
	return false;
    *expansion = static_cast<fastf_t>(bound);
    return true;
}


static bool
combined_expansion_bound(fastf_t *combined, fastf_t downstream_expansion,
	const mat_t matrix)
{
    if (combined == NULL || !std::isfinite(downstream_expansion) ||
	!(downstream_expansion > 0.0))
    {
	return false;
    }
    fastf_t local_expansion = 1.0;
    if (!brlcad_mat_expansion_bound(&local_expansion, matrix))
	return false;
    const double product = static_cast<double>(downstream_expansion) *
	static_cast<double>(local_expansion);
    if (!std::isfinite(product) || !(product > 0.0) || product > MAX_FASTF)
	return false;
    *combined = static_cast<fastf_t>(product);
    return true;
}


static fastf_t
boolean_regularization_tolerance(const struct bn_tol &tol)
{
    return tol.dist > SMALL_FASTF ? tol.dist : BN_TOL_DIST;
}


static BooleanRegularizationBound
opposite_regularization_bound(BooleanRegularizationBound bound)
{
    return bound == BREP_BOOLEAN_REGULARIZATION_INNER ?
	BREP_BOOLEAN_REGULARIZATION_OUTER :
	BREP_BOOLEAN_REGULARIZATION_INNER;
}


static double
halfspace_proxy_margin(
    const ON_BoundingBox &bounds,
    const struct bn_tol &tol)
{
    double coordinate_scale = 1.0;
    coordinate_scale = std::max(coordinate_scale, std::fabs(bounds.m_min.x));
    coordinate_scale = std::max(coordinate_scale, std::fabs(bounds.m_min.y));
    coordinate_scale = std::max(coordinate_scale, std::fabs(bounds.m_min.z));
    coordinate_scale = std::max(coordinate_scale, std::fabs(bounds.m_max.x));
    coordinate_scale = std::max(coordinate_scale, std::fabs(bounds.m_max.y));
    coordinate_scale = std::max(coordinate_scale, std::fabs(bounds.m_max.z));

    const double margin = BREP_BOOLEAN_HALFSPACE_MARGIN_MULTIPLIER *
	std::max(static_cast<double>(boolean_regularization_tolerance(tol)),
	    ON_EPSILON * coordinate_scale);
    return std::isfinite(margin) && margin > 0.0 ? margin : 0.0;
}


static bool
halfspace_plane(
    point_t plane_point,
    vect_t outward_normal,
    const struct rt_half_internal *halfspace,
    const mat_t transform,
    fastf_t offset)
{
    if (halfspace == NULL) {
	return false;
    }

    VMOVE(outward_normal, halfspace->eqn);
    const fastf_t normal_length = MAGNITUDE(outward_normal);
    if (!std::isfinite(normal_length) || normal_length <= SMALL_FASTF) {
	return false;
    }

    const fastf_t inverse_normal_length = 1.0 / normal_length;
    const fastf_t distance = (halfspace->eqn[W] + offset) *
	inverse_normal_length;
    if (!std::isfinite(distance)) {
	return false;
    }
    VSCALE(outward_normal, outward_normal, inverse_normal_length);
    VSCALE(plane_point, outward_normal, distance);

    if (transform == NULL || bn_mat_is_identity(transform)) {
	return true;
    }

    vect_t tangent_u, tangent_v, interior_offset;
    bn_vec_perp(tangent_u, outward_normal);
    const fastf_t tangent_u_length = MAGNITUDE(tangent_u);
    if (!std::isfinite(tangent_u_length) || tangent_u_length <= SMALL_FASTF) {
	return false;
    }
    VSCALE(tangent_u, tangent_u, 1.0 / tangent_u_length);
    VCROSS(tangent_v, outward_normal, tangent_u);
    const fastf_t tangent_v_length = MAGNITUDE(tangent_v);
    if (!std::isfinite(tangent_v_length) || tangent_v_length <= SMALL_FASTF) {
	return false;
    }
    VSCALE(tangent_v, tangent_v, 1.0 / tangent_v_length);
    VSCALE(interior_offset, outward_normal,
	BREP_BOOLEAN_HALFSPACE_INTERIOR_WITNESS_DISTANCE);

    point_t tangent_u_point, tangent_v_point, interior_point;
    VADD2(tangent_u_point, plane_point, tangent_u);
    VADD2(tangent_v_point, plane_point, tangent_v);
    VSUB2(interior_point, plane_point, interior_offset);

    point_t transformed_plane_point, transformed_tangent_u_point;
    point_t transformed_tangent_v_point, transformed_interior_point;
    MAT4X3PNT(transformed_plane_point, transform, plane_point);
    MAT4X3PNT(transformed_tangent_u_point, transform, tangent_u_point);
    MAT4X3PNT(transformed_tangent_v_point, transform, tangent_v_point);
    MAT4X3PNT(transformed_interior_point, transform, interior_point);

    vect_t transformed_tangent_u, transformed_tangent_v;
    vect_t transformed_interior_offset;
    VSUB2(transformed_tangent_u, transformed_tangent_u_point,
	transformed_plane_point);
    VSUB2(transformed_tangent_v, transformed_tangent_v_point,
	transformed_plane_point);
    VSUB2(transformed_interior_offset, transformed_interior_point,
	transformed_plane_point);
    VCROSS(outward_normal, transformed_tangent_u, transformed_tangent_v);
    const fastf_t transformed_normal_length = MAGNITUDE(outward_normal);
    if (!std::isfinite(transformed_normal_length) ||
	transformed_normal_length <= SMALL_FASTF)
    {
	return false;
    }
    VSCALE(outward_normal, outward_normal, 1.0 / transformed_normal_length);
    if (VDOT(outward_normal, transformed_interior_offset) > 0.0) {
	VSCALE(outward_normal, outward_normal, -1.0);
    }
    VMOVE(plane_point, transformed_plane_point);
    return true;
}


static void
halfspace_proxy_corner(
    point_t corner,
    const point_t plane_point,
    const vect_t tangent_u,
    const vect_t tangent_v,
    const vect_t outward_normal,
    double u_coordinate,
    double v_coordinate,
    double normal_coordinate)
{
    vect_t u_offset, v_offset, normal_offset;
    VSCALE(u_offset, tangent_u, u_coordinate);
    VSCALE(v_offset, tangent_v, v_coordinate);
    VSCALE(normal_offset, outward_normal, normal_coordinate);
    VADD2(corner, plane_point, u_offset);
    VADD2(corner, corner, v_offset);
    VADD2(corner, corner, normal_offset);
}


struct BooleanRegularization {
    explicit BooleanRegularization(fastf_t unit_scale)
	: m_unit_scale(unit_scale),
	  m_maximum_magnitude(0.0),
	  m_supported(true)
	{}

    fastf_t
    Factor(
	const struct bn_tol &tol,
	BooleanRegularizationBound bound,
	const std::string &instance_key,
	fastf_t model_expansion = 1.0)
    {
	if (!std::isfinite(model_expansion) || !(model_expansion > 0.0)) {
	    MarkUnsupported();
	    return 0.0;
	}
	/* Use the complete tree-occurrence path and Boolean role rather than
	 * evaluation order.  A subtree may be visited more than once (notably
	 * while constructing a regularized XOR), and every visit to one logical
	 * primitive instance must receive the same offset.  FNV-1a is small,
	 * deterministic across processes, and sufficient for selecting one of
	 * the deliberately coarse jitter slots. */
	uint64_t hash = UINT64_C(1469598103934665603);
	for (const unsigned char character : instance_key) {
	    hash ^= character;
	    hash *= UINT64_C(1099511628211);
	}
	hash ^= bound == BREP_BOOLEAN_REGULARIZATION_INNER ?
	    static_cast<unsigned char>('i') : static_cast<unsigned char>('o');
	hash *= UINT64_C(1099511628211);
	const fastf_t tolerance = boolean_regularization_tolerance(tol);
	const fastf_t jitter = static_cast<fastf_t>(hash %
	    BREP_BOOLEAN_REGULARIZATION_JITTER_STEPS) /
	    static_cast<fastf_t>(BREP_BOOLEAN_REGULARIZATION_JITTER_STEPS);
	const fastf_t model_magnitude = tolerance *
	    (m_unit_scale + BREP_BOOLEAN_REGULARIZATION_JITTER_SPAN * jitter);
	const fastf_t magnitude = model_magnitude /
	    std::max(static_cast<fastf_t>(1.0), model_expansion);
	if (!std::isfinite(magnitude) || !(magnitude > 0.0)) {
	    MarkUnsupported();
	    return 0.0;
	}
	const fastf_t bounded_model_magnitude = magnitude * model_expansion;
	m_maximum_magnitude = std::max(m_maximum_magnitude,
	    bounded_model_magnitude);
	return bound == BREP_BOOLEAN_REGULARIZATION_INNER ?
	    -magnitude : magnitude;
    }

    bool
    IsSupported() const
    {
	return m_supported;
    }

    void
    MarkUnsupported()
    {
	m_supported = false;
    }

    fastf_t
    MaximumMagnitude() const
    {
	return m_maximum_magnitude;
    }

    fastf_t
    UnitScale() const
    {
	return m_unit_scale;
    }

private:
	fastf_t m_unit_scale;
	fastf_t m_maximum_magnitude;
	bool m_supported;
};


// Rewrites borrow the original leaves. Index their occurrences before
// reordering so two instances of the same primitive stay distinguishable.
struct BooleanOccurrence {
    std::string path;
    mat_t transform = MAT_INIT_IDN;
};

using BooleanOccurrences = std::map<const union tree *, BooleanOccurrence>;

static void
index_boolean_occurrences(BooleanOccurrences &leaves, const union tree *node,
    const std::string &path, const mat_t parent)
{
    if (!node)
	return;
    switch (node->tr_op) {
	case OP_DB_LEAF: {
	    auto &leaf = leaves[node];
	    leaf.path = path;
	    if (node->tr_l.tl_mat)
		bn_mat_mul(leaf.transform, parent, node->tr_l.tl_mat);
	    else
		MAT_COPY(leaf.transform, parent);
	    break;
	}
	case OP_SUBTRACT:
	case OP_INTERSECT:
	case OP_UNION:
	case OP_XOR:
	    index_boolean_occurrences(leaves, node->tr_b.tb_left, path + ".L", parent);
	    index_boolean_occurrences(leaves, node->tr_b.tb_right, path + ".R", parent);
	    break;
	default:
	    break;
    }
}


static void
label_boolean_faces(ON_Brep &brep, const BooleanOccurrence &occurrence,
    const char *name, const std::string &evaluation, BooleanRegularizationBound bound)
{
    std::ostringstream label;
    label.imbue(std::locale::classic());
    label << "source=" << occurrence.path << " evaluated=" << evaluation
	  << " bound=" << (bound == BREP_BOOLEAN_REGULARIZATION_INNER ? "inner" : "outer");
    if (!bn_mat_is_identity(occurrence.transform)) {
	label << " matrix=" << std::setprecision(std::numeric_limits<fastf_t>::max_digits10);
	for (size_t k = 0; k < 16; ++k)
	    label << (k ? "," : "") << occurrence.transform[k];
    }
    // Put the name last so spaces and punctuation in it are unambiguous.
    label << " object=" << name;
    const std::string suffix = label.str();
    for (int i = 0; i < brep.m_F.Count(); ++i) {
	const std::string text = "face=" + std::to_string(i) + " " + suffix;
	brep_boolean_set_face_source(brep.m_F[i], text.c_str());
    }
}


using PlateAdjustments = std::map<const union tree *, rt_arb_internal>;

struct SharedClips {
    const union tree *joint = nullptr;
    const union tree *stock = nullptr;
    const union tree *reference = nullptr;
};


struct BooleanConversionState {
    SharedClips clips;
    BooleanTopologyScope topology = std::make_shared<BooleanTopologyKeys>();
    fastf_t maximum_regularization = 0.0;
    fastf_t maximum_primitive_approximation = 0.0;
    fastf_t maximum_transform_approximation = 0.0;
    unsigned int regularization_attempts = 0;
    unsigned int whole_tree_regularization_attempts = 0;
    unsigned int repaired_arb_count = 0;
    const union tree *root_tree = NULL;
    const union tree *shell_pair = nullptr;
    const union tree *planar_group = nullptr;
    const PlateAdjustments *adjusted_plates = nullptr;
    std::set<const struct directory *> active_combinations;
    std::string failed_subtree;
    struct rt_brep_failure_info failure = RT_BREP_FAILURE_INFO_INIT;
    bool capture_failure_snapshot = false;
    bool trace_boolean = bu_str_true(getenv("LIBRT_BREP_BOOLEAN_TRACE"));
    const BooleanOccurrences *occurrences = nullptr;
    bool evaluated_boolean = false;
    bool prefer_planar = false;
    bool in_planar_union = false;
    bool grouping_cuts = false;
    bool retrying_exact = false;

    bool regularized_since(const BooleanConversionState &before) const
    {
	return maximum_regularization > 0.0 && regularization_attempts > before.regularization_attempts;
    }
};


// Nested combinations import a fresh tree. Keep the index local to that
// import, even when evaluation retries another ordering or throws.
class BooleanOccurrenceScope {
    BooleanConversionState &state;
    const BooleanOccurrences *parent;
    BooleanOccurrences nested;

public:
    BooleanOccurrenceScope(BooleanConversionState &s, const union tree *tree,
	const BooleanOccurrence &root) : state(s), parent(s.occurrences)
    {
	index_boolean_occurrences(nested, tree, root.path, root.transform);
	state.occurrences = &nested;
    }

    ~BooleanOccurrenceScope()
    {
	state.occurrences = parent;
    }
};


static std::atomic<uint64_t> boolean_snapshot_serial(0);


static void
initialize_failure_info(struct rt_brep_failure_info &failure)
{
    const struct rt_brep_failure_info initialized = RT_BREP_FAILURE_INFO_INIT;
    failure = initialized;
}


static enum rt_brep_failure_reason
failure_reason_for_status(int status,
    enum rt_brep_failure_reason fallback)
{
    switch (status) {
	case BREP_BOOLEAN_BUDGET_EXCEEDED:
	    return RT_BREP_FAILURE_REASON_WORK_BUDGET;
	case BREP_BOOLEAN_INTERNAL_ERROR:
	    return RT_BREP_FAILURE_REASON_INTERNAL_ERROR;
	default:
	    break;
    }
    if (fallback != RT_BREP_FAILURE_REASON_NONE)
	return fallback;
    return status == BREP_BOOLEAN_UNSUPPORTED ?
	RT_BREP_FAILURE_REASON_UNSUPPORTED_OBJECT :
	RT_BREP_FAILURE_REASON_INVALID_OBJECT;
}


static int
snapshot_tree_operation(op_type operation)
{
    switch (operation) {
	case BOOLEAN_UNION:
	    return OP_UNION;
	case BOOLEAN_INTERSECT:
	    return OP_INTERSECT;
	case BOOLEAN_DIFF:
	    return OP_SUBTRACT;
	case BOOLEAN_XOR:
	    return OP_XOR;
	default:
	    return OP_NOP;
    }
}


static int
tree_boolean_operation(int operation)
{
    switch (operation) {
	case OP_UNION:
	    return BOOLEAN_UNION;
	case OP_INTERSECT:
	    return BOOLEAN_INTERSECT;
	case OP_SUBTRACT:
	    return BOOLEAN_DIFF;
	case OP_XOR:
	    return BOOLEAN_XOR;
	default:
	    return -1;
    }
}


static size_t
brep_naked_edge_count(const ON_Brep *brep)
{
    if (brep == NULL)
	return 0;
    size_t count = 0;
    for (int edge_index = 0; edge_index < brep->m_E.Count(); ++edge_index) {
	if (brep->m_E[edge_index].TrimCount() != 2)
	    ++count;
    }
    return count;
}


static enum rt_brep_failure_reason
brep_failure_reason(const ON_Brep *brep,
    enum rt_brep_failure_reason fallback)
{
    if (brep == NULL || brep->m_F.Count() == 0)
	return fallback;
    if (!brep->IsValid())
	return RT_BREP_FAILURE_REASON_OUTPUT_INVALID;
    if (!brep->IsSolid())
	return RT_BREP_FAILURE_REASON_OUTPUT_NOT_SOLID;
    return fallback;
}


static bool
write_snapshot_brep(struct db_i *dbip, const char *name,
    const ON_Brep *brep)
{
    if (dbip == NULL || name == NULL || name[0] == '\0' || brep == NULL)
	return false;

    struct rt_brep_internal *brep_internal;
    BU_ALLOC(brep_internal, struct rt_brep_internal);
    brep_internal->magic = RT_BREP_INTERNAL_MAGIC;
    brep_internal->brep = ON_Brep::New(*brep);
    if (brep_internal->brep == NULL) {
	bu_free(brep_internal, "failure snapshot B-Rep internal");
	return false;
    }

    struct rt_db_internal internal;
    RT_DB_INTERNAL_INIT(&internal);
    internal.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    internal.idb_type = ID_BREP;
    internal.idb_minor_type = ID_BREP;
    internal.idb_meth = &OBJ[ID_BREP];
    internal.idb_ptr = brep_internal;
    for (int i = 0; i < brep->m_F.Count(); ++i) {
	const std::string key = "brep_source_" + std::to_string(i);
	const char *label = brep_boolean_face_source(brep->m_F[i]);
	bu_avs_add(&internal.idb_avs, key.c_str(), label ? label : "unknown");
    }
    struct directory *entry = db_diradd(dbip, name, RT_DIR_PHONY_ADDR, 0,
	RT_DIR_SOLID, (void *)&internal.idb_type);
    if (entry == RT_DIR_NULL || rt_db_put_internal(entry, dbip, &internal) < 0) {
	if (entry == RT_DIR_NULL)
	    rt_db_free_internal(&internal);
	return false;
    }
    return true;
}


static union tree *
snapshot_tree_leaf(const char *name)
{
    union tree *leaf;
    BU_GET(leaf, union tree);
    RT_TREE_INIT(leaf);
    leaf->tr_l.tl_op = OP_DB_LEAF;
    leaf->tr_l.tl_name = bu_strdup(name);
    leaf->tr_l.tl_mat = NULL;
    return leaf;
}


static void
add_snapshot_failure_attributes(struct rt_db_internal &internal,
    const struct rt_brep_failure_info &failure)
{
    char value[128] = {0};
    (void)bu_avs_add(&internal.idb_avs, "brep_failure_stage",
	rt_brep_failure_stage_description(failure.stage));
    (void)bu_avs_add(&internal.idb_avs, "brep_failure_reason",
	rt_brep_failure_reason_description(failure.reason));
    snprintf(value, sizeof(value), "%d", failure.status);
    (void)bu_avs_add(&internal.idb_avs, "brep_failure_status", value);
    (void)bu_avs_add(&internal.idb_avs, "brep_boolean_failure_stage",
	ON_BooleanFailureStageDescription(failure.boolean_failure.stage));
    (void)bu_avs_add(&internal.idb_avs, "brep_boolean_failure_reason",
	ON_BooleanFailureReasonDescription(failure.boolean_failure.reason));
    snprintf(value, sizeof(value), "%d", failure.boolean_failure.face_index);
    (void)bu_avs_add(&internal.idb_avs, "brep_boolean_failure_face", value);
    snprintf(value, sizeof(value), "%d",
	failure.boolean_failure.peer_face_index);
    (void)bu_avs_add(&internal.idb_avs, "brep_boolean_failure_peer_face",
	value);
    snprintf(value, sizeof(value), "%d", failure.boolean_failure.edge_index);
    (void)bu_avs_add(&internal.idb_avs, "brep_boolean_failure_edge", value);
    snprintf(value, sizeof(value), "%d",
	failure.boolean_failure.peer_edge_index);
    (void)bu_avs_add(&internal.idb_avs, "brep_boolean_failure_peer_edge",
	value);
    snprintf(value, sizeof(value), "%zu",
	failure.boolean_failure.intersection_candidates);
    (void)bu_avs_add(&internal.idb_avs,
	"brep_boolean_failure_intersection_candidates", value);
    snprintf(value, sizeof(value), "%zu",
	failure.boolean_failure.intersection_events);
    (void)bu_avs_add(&internal.idb_avs,
	"brep_boolean_failure_intersection_events", value);
    snprintf(value, sizeof(value), "%zu",
	failure.boolean_failure.projection_failures);
    (void)bu_avs_add(&internal.idb_avs,
	"brep_boolean_failure_projection_failures", value);
    snprintf(value, sizeof(value), "%zu",
	failure.boolean_failure.output_naked_edges);
    (void)bu_avs_add(&internal.idb_avs,
	"brep_boolean_failure_output_naked_edges", value);
    snprintf(value, sizeof(value), "%zu",
	failure.boolean_failure.output_nonmanifold_edges);
    (void)bu_avs_add(&internal.idb_avs,
	"brep_boolean_failure_output_nonmanifold_edges", value);
    snprintf(value, sizeof(value), "%zu",
	failure.boolean_failure.ambiguous_edge_matches);
    (void)bu_avs_add(&internal.idb_avs,
	"brep_boolean_failure_ambiguous_edge_matches", value);
    snprintf(value, sizeof(value), "%.17g",
	failure.boolean_failure.tolerance);
    (void)bu_avs_add(&internal.idb_avs, "brep_boolean_failure_tolerance",
	value);
}


struct BooleanTraceCall {
    unsigned long long number;
    const char *method;
};


static bool
write_snapshot_combination(struct db_i *dbip, op_type operation,
    const struct rt_brep_failure_info &failure, const struct bn_tol *tol,
    const BooleanTraceCall *trace)
{
    if (dbip == NULL)
	return false;
    const int tree_operation = snapshot_tree_operation(operation);
    if (tree_operation == OP_NOP)
	return false;

    struct rt_db_internal internal;
    RT_DB_INTERNAL_INIT(&internal);
    internal.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    internal.idb_type = ID_COMBINATION;
    internal.idb_minor_type = ID_COMBINATION;
    internal.idb_meth = &OBJ[ID_COMBINATION];
    struct rt_comb_internal *combination;
    BU_ALLOC(combination, struct rt_comb_internal);
    RT_COMB_INTERNAL_INIT(combination);
    combination->region_flag = 1;
    union tree *root;
    BU_GET(root, union tree);
    RT_TREE_INIT(root);
    root->tr_op = tree_operation;
    root->tr_b.tb_left = snapshot_tree_leaf("left.brep");
    root->tr_b.tb_right = snapshot_tree_leaf("right.brep");
    root->tr_b.tb_regionp = REGION_NULL;
    combination->tree = root;
    internal.idb_ptr = combination;

    char value[128] = {0};
    (void)bu_avs_add(&internal.idb_avs, "brep_failure_format", "1");
    (void)bu_avs_add(&internal.idb_avs, "brep_failure_tree_path",
	failure.tree_path);
    snprintf(value, sizeof(value), "%d", failure.operation);
    (void)bu_avs_add(&internal.idb_avs, "brep_failure_operation", value);
    if (trace) {
	snprintf(value, sizeof(value), "%llu", trace->number);
	(void)bu_avs_add(&internal.idb_avs, "brep_trace_call", value);
	(void)bu_avs_add(&internal.idb_avs, "brep_trace_method", trace->method);
	snprintf(value, sizeof(value), "%.17g", failure.regularization_scale);
	(void)bu_avs_add(&internal.idb_avs, "brep_trace_scale", value);
    } else {
	add_snapshot_failure_attributes(internal, failure);
    }
    snprintf(value, sizeof(value), "%.17g", tol ? tol->dist : BN_TOL_DIST);
    (void)bu_avs_add(&internal.idb_avs, "brep_failure_tolerance_dist", value);
    snprintf(value, sizeof(value), "%.17g", tol ? tol->perp : SMALL_FASTF);
    (void)bu_avs_add(&internal.idb_avs, "brep_failure_tolerance_perp", value);
    snprintf(value, sizeof(value), "%.17g", tol ? tol->para : 1.0 - SMALL_FASTF);
    (void)bu_avs_add(&internal.idb_avs, "brep_failure_tolerance_para", value);

    struct directory *entry = db_diradd(dbip, "failure.r",
	RT_DIR_PHONY_ADDR, 0, RT_DIR_COMB | RT_DIR_REGION,
	(void *)&internal.idb_type);
    if (entry == RT_DIR_NULL || rt_db_put_internal(entry, dbip, &internal) < 0) {
	if (entry == RT_DIR_NULL)
	    rt_db_free_internal(&internal);
	return false;
    }
    return true;
}


static bool
write_boolean_snapshot(struct rt_brep_failure_info &failure,
    const ON_Brep *left, const ON_Brep *right, op_type operation,
    const struct bn_tol *tol, const BooleanTraceCall *trace = nullptr)
{
    const char *directory = getenv("LIBRT_BREP_BOOLEAN_FAILURE_DIR");
    if (directory == NULL || directory[0] == '\0' ||
	BU_STR_EQUAL(directory, "0") || left == NULL || right == NULL)
    {
	return false;
    }
    if (!bu_file_directory(directory)) {
	bu_mkdir(directory);
	if (!bu_file_directory(directory)) {
	    bu_log("Unable to create B-Rep Boolean failure snapshot directory %s.\n",
		directory);
	    return false;
	}
    }

    std::string name;
    char path[MAXPATHLEN] = {0};
    for (size_t attempt = 0; attempt < 100; ++attempt) {
	const uint64_t serial = boolean_snapshot_serial.fetch_add(1,
	    std::memory_order_relaxed) + 1;
	char candidate[RT_BREP_FAILURE_SNAPSHOT_NAME_MAX] = {0};
	snprintf(candidate, sizeof(candidate), "brep_boolean_%s_%d_%llu.g",
	    trace ? "input" : "failure", bu_pid(), static_cast<unsigned long long>(serial));
	if (!bu_dir(path, sizeof(path), directory, candidate, NULL))
	    return false;
	if (bu_file_exists(path, NULL))
	    continue;
	name = candidate;
	break;
    }
    if (name.empty())
	return false;

    struct db_i *snapshot = db_create(path, BRLCAD_DB_FORMAT_LATEST);
    bool success = snapshot != DBI_NULL;
    if (success)
	success = db_update_ident(snapshot,
	    trace ? "BRL-CAD NURBS Boolean input replay" :
	    "BRL-CAD NURBS Boolean failure replay", 1.0) >= 0;
    if (success)
	success = write_snapshot_brep(snapshot, "left.brep", left);
    if (success)
	success = write_snapshot_brep(snapshot, "right.brep", right);
    if (success)
	success = write_snapshot_combination(snapshot, operation, failure, tol, trace);
    if (snapshot != DBI_NULL)
	db_close(snapshot);
    if (!success) {
	(void)bu_file_delete(path);
	bu_log("Unable to write B-Rep Boolean failure snapshot %s.\n", path);
	return false;
    }

    bu_strlcpy(failure.snapshot_name, name.c_str(),
	sizeof(failure.snapshot_name));
    if (trace)
	bu_log("B-Rep Boolean input snapshot id=%d/%llu name=%s (replay object failure.r).\n",
	    bu_pid(), trace->number, failure.snapshot_name);
    else
	bu_log("B-Rep Boolean failure snapshot: %s (replay object failure.r).\n", path);
    return true;
}


static void
record_tree_failure(BooleanConversionState &state,
    enum rt_brep_failure_stage stage, enum rt_brep_failure_reason reason,
    int status, const std::string &tree_path, const char *object_name,
    int operation, BooleanRegularization *regularization,
    const ON_Brep *left = NULL, const ON_Brep *right = NULL,
    const ON_Brep *output = NULL, const struct bn_tol *tol = NULL,
    const struct brep_boolean_failure_info *boolean_failure = NULL)
{
    if (state.failure.stage != RT_BREP_FAILURE_STAGE_NONE)
	return;
    initialize_failure_info(state.failure);
    state.failure.stage = stage;
    state.failure.reason = failure_reason_for_status(status, reason);
    state.failure.status = status;
    state.failure.operation = operation;
    state.failure.regularized = regularization != NULL ? 1 : 0;
    state.failure.regularization_scale = regularization != NULL ?
	regularization->UnitScale() : 0.0;
    state.failure.left_faces = left ? left->m_F.Count() : 0;
    state.failure.left_edges = left ? left->m_E.Count() : 0;
    state.failure.right_faces = right ? right->m_F.Count() : 0;
    state.failure.right_edges = right ? right->m_E.Count() : 0;
    state.failure.output_faces = output ? output->m_F.Count() : 0;
    state.failure.output_edges = output ? output->m_E.Count() : 0;
    state.failure.output_naked_edges = brep_naked_edge_count(output);
    if (boolean_failure != NULL)
	state.failure.boolean_failure = *boolean_failure;
    bu_strlcpy(state.failure.tree_path, tree_path.c_str(),
	sizeof(state.failure.tree_path));
    if (object_name != NULL)
	bu_strlcpy(state.failure.object_name, object_name,
	    sizeof(state.failure.object_name));

    if (state.capture_failure_snapshot &&
	stage == RT_BREP_FAILURE_STAGE_BOOLEAN_EVALUATION &&
	operation >= BOOLEAN_UNION && operation <= BOOLEAN_XOR)
    {
	(void)write_boolean_snapshot(state.failure, left, right,
	    static_cast<op_type>(operation), tol);
    }
}


// Repartitioning a pair of planes can change the parameterization
// used by a later curved cut. Only look through named combinations
// for whole-expression planning or an explicit regrouping on failure.
// Local simplifications still require primitive leaves.
using PolyhedralCombinations = std::map<const directory *, bool>;


static bool
polyhedral_expression(const union tree *tree, const struct db_i *dbip,
    PolyhedralCombinations *combinations = nullptr)
{
    if (!tree)
	return false;
    switch (tree->tr_op) {
	case OP_UNION:
	case OP_INTERSECT:
	case OP_SUBTRACT:
	    return polyhedral_expression(tree->tr_b.tb_left, dbip, combinations) &&
		polyhedral_expression(tree->tr_b.tb_right, dbip, combinations);
	case OP_DB_LEAF: {
	    if (!tree->tr_l.tl_name)
		return false;
	    const struct directory *dp = db_lookup(dbip, tree->tr_l.tl_name, LOOKUP_QUIET);
	    if (!dp || dp->d_major_type != DB5_MAJORTYPE_BRLCAD)
		return false;
	    if (dp->d_minor_type != DB5_MINORTYPE_BRLCAD_COMBINATION || !combinations)
		return dp->d_minor_type == DB5_MINORTYPE_BRLCAD_ARB8 ||
		    dp->d_minor_type == DB5_MINORTYPE_BRLCAD_ARBN ||
		    dp->d_minor_type == DB5_MINORTYPE_BRLCAD_DSP;

	    // A repeated instance has the same surface types under any
	    // affine transform. An active entry stays false on a cycle.
	    auto entry = combinations->emplace(dp, false);
	    if (!entry.second)
		return entry.first->second;
	    struct rt_db_internal internal;
	    RT_DB_INTERNAL_INIT(&internal);
	    if (rt_db_get_internal(&internal, dp, dbip, bn_mat_identity) < 0)
		return false;
	    const auto *comb = static_cast<const rt_comb_internal *>(internal.idb_ptr);
	    entry.first->second = internal.idb_type == ID_COMBINATION && comb &&
		comb->magic == RT_COMB_MAGIC && polyhedral_expression(comb->tree, dbip, combinations);
	    rt_db_free_internal(&internal);
	    return entry.first->second;
	}
	default:
	    return false;
    }
}


// A later operation can retain a large displacement while introducing
// a smaller one. Trace the unmatched ends even if the maximum is stable.
static void
trace_boolean_result(unsigned long long call, const ON_Brep &left,
    const ON_Brep &right, const ON_Brep &result, int first_key, int next_key)
{
    const auto after = boolean_trim_gaps(result);
    auto before = boolean_trim_gaps(left, &right);
    const size_t inputs = before.size();
    const double roundoff = boolean_coordinate_roundoff_tolerance(result.BoundingBox());
    for (const auto &gap : after) {
	if (boolean_take_trim_gap(before, gap, roundoff))
	    continue;
	const ON_BrepTrim &trim = result.m_T[gap.trim];
	const ON_Line &d = gap.displacement;
	const auto origin = brep_boolean_trim_origin(trim);
	bu_log("B-Rep Boolean gap id=%d/%llu face=%d edge=%d trim=%d end=%d "
	    "gap=%.17g lift=%.17g,%.17g,%.17g model=%.17g,%.17g,%.17g "
	    "support=%d vertex=%d edge_key=%d source=%d section=%d span=%.17g,%.17g trace_only=%d "
	    "input_edge=%d input_span=%.17g,%.17g\n",
	    bu_pid(), call, trim.FaceIndexOf(), trim.m_ei, gap.trim, gap.end,
	    d.Length(), V3ARGS(d.from), V3ARGS(d.to), trim.Face()->m_face_user.j[1],
	    trim.Vertex(gap.end)->m_vertex_user.j[1], trim.Edge()->m_edge_user.j[1],
	    origin.source, (int)origin.section, origin.span[0], origin.span[1], (int)origin.trace_only,
	    origin.input_edge, origin.input_span[0], origin.input_span[1]);
    }
    bu_log("B-Rep Boolean result id=%d/%llu result_crc=%08x input_gaps=%zu "
	"output_gaps=%zu matched=%zu keys=%d,%d\n", bu_pid(), call, static_cast<unsigned>(result.DataCRC(0)),
	inputs, after.size(), inputs - before.size(), first_key, next_key);
}


// A different ordering can change every subsequent call number.
// Capture alternative paths together, including discarded attempts.
static bool
snapshot_requested(unsigned long long call, const std::string &tree_path)
{
    const char *selection = getenv("LIBRT_BREP_BOOLEAN_SNAPSHOT_CALL");
    if (!selection || !*selection)
	return false;
    const std::string number = std::to_string(call);
    std::istringstream selectors(selection);
    std::string item;
    while (std::getline(selectors, item, ','))
	if (item == number || item == tree_path)
	    return true;
    return false;
}


static int
evaluate_tree_boolean(ON_Brep *result, const ON_Brep *left,
    const ON_Brep *right, op_type operation, const std::string &tree_path,
    const struct bn_tol *tol, BooleanRegularization *regularization,
    BooleanConversionState &state, bool planar_contact = false, double inner_expansion = 0.0)
{
    struct brep_boolean_failure_info boolean_failure =
	BREP_BOOLEAN_FAILURE_INFO_INIT;
    state.evaluated_boolean = true;
    const auto strategy = state.prefer_planar ? BrepBooleanStrategy::Polyhedral :
	(planar_contact ? BrepBooleanStrategy::PlanarContact : BrepBooleanStrategy::General);
    // Emit the inputs before the call so a worker timeout leaves a
    // useful last record. Retries can reuse a path for different solids.
    unsigned long long call = 0;
    int64_t start = 0;
    if (state.trace_boolean) {
	static std::atomic<uint64_t> serial(0);
	call = serial.fetch_add(1, std::memory_order_relaxed) + 1;
	const char *method = strategy == BrepBooleanStrategy::Polyhedral ? "polyhedral" :
	    (strategy == BrepBooleanStrategy::PlanarContact ? "planar_contact" : "general");
	bu_log("B-Rep Boolean begin id=%d/%llu path=%s op=%d method=%s scale=%g "
	    "left_faces=%d left_crc=%08x right_faces=%d right_crc=%08x\n",
	    bu_pid(), call, tree_path.c_str(), static_cast<int>(operation), method,
	    regularization ? regularization->UnitScale() : 0.0,
	    left->m_F.Count(), static_cast<unsigned>(left->DataCRC(0)),
	    right->m_F.Count(), static_cast<unsigned>(right->DataCRC(0)));
	// A speculative ordering may be discarded, or the worker may
	// time out before it can write a failure record. Save the chosen
	// pair before evaluation, independently of the reported failure.
	if (snapshot_requested(call, tree_path)) {
	    const BooleanTraceCall trace = {call, method};
	    struct rt_brep_failure_info input = RT_BREP_FAILURE_INFO_INIT;
	    input.operation = operation;
	    input.regularization_scale = regularization ? regularization->UnitScale() : 0.0;
	    bu_strlcpy(input.tree_path, tree_path.c_str(), sizeof(input.tree_path));
	    if (!write_boolean_snapshot(input, left, right, operation, tol, &trace))
		bu_log("Could not save Boolean inputs for call %llu. Check LIBRT_BREP_BOOLEAN_FAILURE_DIR.\n",
		    call);
	}
	start = bu_gettime();
    }
    const int first_key = state.topology->next;
    int status = ON_Boolean(result, left, right, operation, &boolean_failure, strategy);
    if (status < BREP_BOOLEAN_SUCCESS) {
	record_tree_failure(state, RT_BREP_FAILURE_STAGE_BOOLEAN_EVALUATION,
	    RT_BREP_FAILURE_REASON_BOOLEAN_INDETERMINATE, status, tree_path,
	    NULL, operation, regularization, left, right, result, tol,
	    &boolean_failure);
    }
    // A sphere nearly tangent to a curved wall can exhaust the
    // intersection budget. Construct its exposed patch directly if
    // it fits between two planar ends. Only an inner-bound union
    // can accept a smaller ball. Keep the original failure for review.
    if (status == BREP_BOOLEAN_BUDGET_EXCEEDED && tol && inner_expansion > 0.0 &&
	boolean_failure.stage == BREP_BOOLEAN_FAILURE_STAGE_SURFACE_INTERSECTION &&
	(left->m_F.Count() == 1 || right->m_F.Count() == 1)) {
	const double limit = boolean_regularization_tolerance(*tol) *
	    BREP_BOOLEAN_REGULARIZATION_SCALES[0] / inner_expansion;
	double displacement;
	if (brep_boolean_inscribe_edge_sphere(*result, *left, *right, limit, displacement)) {
	    ++state.regularization_attempts;
	    state.maximum_regularization = std::max(state.maximum_regularization,
		inner_expansion * displacement);
	    if (state.trace_boolean)
		bu_log("B-Rep inscribed corner sphere id=%d/%llu displacement=%.17g\n",
		    bu_pid(), call, displacement);
	    status = BREP_BOOLEAN_SUCCESS;
	}
    }
    if (status == BREP_BOOLEAN_SUCCESS)
	brep_boolean_track(*result, state.topology);
    if (state.trace_boolean) {
	const int64_t elapsed = bu_gettime() - start;
	if (status == BREP_BOOLEAN_SUCCESS)
	    trace_boolean_result(call, *left, *right, *result, first_key, state.topology->next);
	bu_log("B-Rep Boolean end id=%d/%llu elapsed_us=%lld status=%d faces=%d "
	    "stage=%s reason=%s\n", bu_pid(), call, static_cast<long long>(elapsed),
	    status, result->m_F.Count(), ON_BooleanFailureStageDescription(boolean_failure.stage),
	    ON_BooleanFailureReasonDescription(boolean_failure.reason));
    }
    return status;
}


// An equivalent operand can avoid a tangency in the original pair.
// Only report failures for the original inputs, and never retry a
// depleted evaluation budget.
static bool
try_boolean_proxy(int &status, ON_Brep &result, const ON_Brep *left,
    const ON_Brep *right, op_type operation, const std::string &tree_path,
    const bn_tol *tol, BooleanConversionState &state,
    BooleanRegularization *regularization = nullptr)
{
    BooleanConversionState trial(state);
    trial.capture_failure_snapshot = false;
    status = evaluate_tree_boolean(&result, left, right, operation,
	tree_path, tol, regularization, trial);
    if (status < BREP_BOOLEAN_SUCCESS && status != BREP_BOOLEAN_BUDGET_EXCEEDED) {
	result.Destroy();
	return false;
    }
    trial.capture_failure_snapshot = state.capture_failure_snapshot;
    state = trial;
    return true;
}


static bool
bounded_halfspace_brep(
    ON_Brep **brep,
    const struct rt_half_internal *halfspace,
    const mat_t transform,
    const ON_Brep *finite_context,
    const struct bn_tol &tol,
    BooleanRegularization *regularization,
    BooleanRegularizationBound bound,
    const std::string &instance_path,
    fastf_t model_expansion,
    double depth = 0.0)
{
    if (brep == NULL || *brep == NULL || finite_context == NULL) {
	return false;
    }

    const fastf_t offset = regularization == NULL ? 0.0 :
	regularization->Factor(tol, bound, instance_path, model_expansion);
    point_t plane_point;
    vect_t outward_normal;
    if (!halfspace_plane(plane_point, outward_normal, halfspace, transform,
	offset))
    {
	return false;
    }

    ON_BoundingBox bounds;
    if (!brep_GetTrimmedBoundingBox(*finite_context, bounds, false) ||
	!bounds.IsValid())
    {
	bounds = finite_context->BoundingBox();
    }
    if (!bounds.IsValid()) {
	return false;
    }

    const double margin = halfspace_proxy_margin(bounds, tol);
    if (!(margin > 0.0)) {
	return false;
    }

    vect_t tangent_u, tangent_v;
    bn_vec_perp(tangent_u, outward_normal);
    const fastf_t tangent_u_length = MAGNITUDE(tangent_u);
    if (!std::isfinite(tangent_u_length) || tangent_u_length <= SMALL_FASTF) {
	return false;
    }
    VSCALE(tangent_u, tangent_u, 1.0 / tangent_u_length);
    VCROSS(tangent_v, outward_normal, tangent_u);
    const fastf_t tangent_v_length = MAGNITUDE(tangent_v);
    if (!std::isfinite(tangent_v_length) || tangent_v_length <= SMALL_FASTF) {
	return false;
    }
    VSCALE(tangent_v, tangent_v, 1.0 / tangent_v_length);

    bool initialized = false;
    double minimum_u = 0.0, maximum_u = 0.0;
    double minimum_v = 0.0, maximum_v = 0.0;
    double minimum_normal = 0.0;
    for (int x_index = 0; x_index < 2; ++x_index) {
	const double x = x_index == 0 ? bounds.m_min.x : bounds.m_max.x;
	for (int y_index = 0; y_index < 2; ++y_index) {
	    const double y = y_index == 0 ? bounds.m_min.y : bounds.m_max.y;
	    for (int z_index = 0; z_index < 2; ++z_index) {
		const double z = z_index == 0 ? bounds.m_min.z : bounds.m_max.z;
		point_t point;
		VSET(point, x, y, z);
		vect_t offset_from_plane;
		VSUB2(offset_from_plane, point, plane_point);
		const double u_coordinate = VDOT(tangent_u, offset_from_plane);
		const double v_coordinate = VDOT(tangent_v, offset_from_plane);
		const double normal_coordinate = VDOT(outward_normal,
		    offset_from_plane);
		if (!std::isfinite(u_coordinate) || !std::isfinite(v_coordinate) ||
		    !std::isfinite(normal_coordinate))
		{
		    return false;
		}
		if (!initialized) {
		    minimum_u = maximum_u = u_coordinate;
		    minimum_v = maximum_v = v_coordinate;
		    minimum_normal = normal_coordinate;
		    initialized = true;
		} else {
		    minimum_u = std::min(minimum_u, u_coordinate);
		    maximum_u = std::max(maximum_u, u_coordinate);
		    minimum_v = std::min(minimum_v, v_coordinate);
		    maximum_v = std::max(maximum_v, v_coordinate);
		    minimum_normal = std::min(minimum_normal, normal_coordinate);
		}
	    }
	}
    }

    if (!initialized) {
	return false;
    }
    minimum_u -= margin;
    maximum_u += margin;
    minimum_v -= margin;
    maximum_v += margin;
    // A finite slab needs both cap planes. Only artificial boundaries
    // may extend beyond the operand by the safety margin.
    minimum_normal = depth > 0.0 ? -depth : std::min(minimum_normal - margin, -margin);

    point_t proxy_corners[8];
    halfspace_proxy_corner(proxy_corners[0], plane_point, tangent_u, tangent_v,
	outward_normal, minimum_u, minimum_v, minimum_normal);
    halfspace_proxy_corner(proxy_corners[1], plane_point, tangent_u, tangent_v,
	outward_normal, maximum_u, minimum_v, minimum_normal);
    halfspace_proxy_corner(proxy_corners[2], plane_point, tangent_u, tangent_v,
	outward_normal, maximum_u, maximum_v, minimum_normal);
    halfspace_proxy_corner(proxy_corners[3], plane_point, tangent_u, tangent_v,
	outward_normal, minimum_u, maximum_v, minimum_normal);
    halfspace_proxy_corner(proxy_corners[4], plane_point, tangent_u, tangent_v,
	outward_normal, minimum_u, minimum_v, 0.0);
    halfspace_proxy_corner(proxy_corners[5], plane_point, tangent_u, tangent_v,
	outward_normal, maximum_u, minimum_v, 0.0);
    halfspace_proxy_corner(proxy_corners[6], plane_point, tangent_u, tangent_v,
	outward_normal, maximum_u, maximum_v, 0.0);
    halfspace_proxy_corner(proxy_corners[7], plane_point, tangent_u, tangent_v,
	outward_normal, minimum_u, maximum_v, 0.0);

    ON_3dPoint corners[8];
    for (int corner_index = 0; corner_index < 8; ++corner_index) {
	corners[corner_index] = ON_3dPoint(proxy_corners[corner_index]);
    }
    ON_Brep *proxy = ON_BrepBox(corners);
    if (proxy == NULL || !proxy->IsValid() || !proxy->IsSolid()) {
	delete proxy;
	return false;
    }
    **brep = *proxy;
    delete proxy;
    return true;
}


static bool
breps_have_near_coplanar_planar_faces(
    const ON_Brep *first,
    const ON_Brep *second,
    const struct bn_tol &tol)
{
    if (first == NULL || second == NULL) {
	return false;
    }

    const fastf_t distance_tolerance = boolean_regularization_tolerance(tol);
    for (int first_index = 0; first_index < first->m_F.Count(); ++first_index) {
	const ON_BrepFace &first_face = first->m_F[first_index];
	const ON_Surface *first_surface = first_face.SurfaceOf();
	ON_Plane first_plane;
	if (first_surface == NULL || !first_surface->IsPlanar(&first_plane)) {
	    continue;
	}
	const ON_BoundingBox first_bounds = first_face.BoundingBox();
	if (!first_bounds.IsValid()) {
	    continue;
	}

	for (int second_index = 0; second_index < second->m_F.Count();
	     ++second_index)
	{
	    const ON_BrepFace &second_face = second->m_F[second_index];
	    const ON_Surface *second_surface = second_face.SurfaceOf();
	    ON_Plane second_plane;
	    if (second_surface == NULL || !second_surface->IsPlanar(&second_plane) ||
		first_plane.Normal().IsParallelTo(second_plane.Normal(),
		    BREP_BOOLEAN_REGULARIZATION_ANGLE_TOLERANCE) == 0 ||
		fabs(first_plane.DistanceTo(second_plane.Origin())) >
		    distance_tolerance)
	    {
		continue;
	    }

	    const ON_BoundingBox second_bounds = second_face.BoundingBox();
	    if (second_bounds.IsValid() && first_bounds.MinimumDistanceTo(
		second_bounds) <= distance_tolerance)
	    {
		return true;
	    }
	}
    }

    return false;
}


static bool
tree_transform_is_identity(const matp_t transform)
{
    if (transform == NULL)
	return true;
    for (size_t index = 0; index < 16; ++index) {
	const fastf_t expected = index % 5 == 0 ? 1.0 : 0.0;
	if (!EQUAL(transform[index], expected))
	    return false;
    }
    return true;
}


static bool
tree_transforms_identical(const matp_t first, const matp_t second)
{
    if (first == second)
	return true;
    if (first == NULL)
	return tree_transform_is_identity(second);
    if (second == NULL)
	return tree_transform_is_identity(first);
    for (size_t index = 0; index < 16; ++index)
	if (!EQUAL(first[index], second[index]))
	    return false;
    return true;
}


/* These identities are safe only when the complete operands, including leaf
 * transforms, are the same.  Recognizing them before surface intersection
 * avoids manufacturing coincident curves and zero-area topology for A union
 * A, A intersect A, A - A, and A xor A. */
static bool
trees_identical(const union tree *first, const union tree *second)
{
    if (first == second)
	return first != NULL;
    if (first == NULL || second == NULL || first->tr_op != second->tr_op)
	return false;

    switch (first->tr_op) {
	case OP_DB_LEAF:
	    return first->tr_l.tl_name != NULL &&
		second->tr_l.tl_name != NULL &&
		BU_STR_EQUAL(first->tr_l.tl_name, second->tr_l.tl_name) &&
		tree_transforms_identical(first->tr_l.tl_mat,
		    second->tr_l.tl_mat);
	case OP_UNION:
	case OP_INTERSECT:
	case OP_SUBTRACT:
	case OP_XOR:
	    return trees_identical(first->tr_b.tb_left,
		second->tr_b.tb_left) &&
		trees_identical(first->tr_b.tb_right,
		    second->tr_b.tb_right);
	case OP_NOT:
	case OP_GUARD:
	case OP_XNOP:
	    return trees_identical(first->tr_b.tb_left,
		second->tr_b.tb_left);
	case OP_NOP:
	    return true;
	default:
	    return false;
    }
}


// Each occurrence can be used just once. The order of successive
// subtractions does not matter, but a different transform does.
static bool
take_cutter(std::vector<const union tree *> &tools, const union tree *needle)
{
    const auto match = std::find_if(tools.begin(), tools.end(),
	[needle](const union tree *item) { return trees_identical(item, needle); });
    if (match == tools.end())
	return false;
    *match = tools.back();
    tools.pop_back();
    return true;
}


/* (A - B) - C and (A - C) - B both remove the union of B and C.
 * Follow only the left spine.  A right subtree such as (B - C) is
 * one cutter, and matching it includes all its leaf transforms. */
static bool
reordered_subtractions(const union tree *first, const union tree *second)
{
    std::vector<const union tree *> unmatched;
    const union tree *base = second;
    while (first && base && first->tr_op == OP_SUBTRACT &&
	base->tr_op == OP_SUBTRACT)
    {
	unmatched.push_back(first->tr_b.tb_right);
	first = first->tr_b.tb_left;
	base = base->tr_b.tb_left;
    }
    if (unmatched.size() < 2 || !trees_identical(first, base))
	return false;

    while (!unmatched.empty()) {
	if (!take_cutter(unmatched, second->tr_b.tb_right))
	    return false;
	second = second->tr_b.tb_left;
    }
    return true;
}


enum LooseSubtreeBoundsStatus {
    LOOSE_SUBTREE_BOUNDS_INVALID = -1,
    LOOSE_SUBTREE_BOUNDS_UNAVAILABLE = 0,
    LOOSE_SUBTREE_BOUNDS_AVAILABLE = 1
};


static bool
finite_bounding_box(const ON_BoundingBox &bounds)
{
    return bounds.IsValid() &&
	std::isfinite(bounds.m_min.x) &&
	std::isfinite(bounds.m_min.y) &&
	std::isfinite(bounds.m_min.z) &&
	std::isfinite(bounds.m_max.x) &&
	std::isfinite(bounds.m_max.y) &&
	std::isfinite(bounds.m_max.z);
}


static bool
primitive_bounds(ON_BoundingBox &bounds, rt_db_internal &internal, const bn_tol *tol)
{
    point_t minimum, maximum;
    if (!internal.idb_ptr || !internal.idb_meth || !internal.idb_meth->ft_bbox ||
	internal.idb_meth->ft_bbox(&internal, &minimum, &maximum, tol))
	return false;
    bounds = ON_BoundingBox(ON_3dPoint(minimum), ON_3dPoint(maximum));
    return finite_bounding_box(bounds);
}


static bool
transform_bounding_box(ON_BoundingBox &bounds, const ON_Xform &transform)
{
    if (!finite_bounding_box(bounds))
	return false;

    const ON_BoundingBox source(bounds);
    ON_BoundingBox transformed;
    bool grow = false;
    for (int x = 0; x < 2; ++x) {
	for (int y = 0; y < 2; ++y) {
	    for (int z = 0; z < 2; ++z) {
		ON_3dPoint corner(
		    x ? source.m_max.x : source.m_min.x,
		    y ? source.m_max.y : source.m_min.y,
		    z ? source.m_max.z : source.m_min.z);
		corner.Transform(transform);
		if (!corner.IsValid())
		    return false;
		transformed.Set(corner, grow);
		grow = true;
	    }
	}
    }
    if (!finite_bounding_box(transformed))
	return false;
    bounds = transformed;
    return true;
}


/* Calculate a conservative bound without converting primitive leaves to
 * B-Reps.  This is intentionally narrower than general database bounding:
 * it walks the unevaluated CSG tree, honors every leaf instance transform,
 * and never treats an unavailable or infinite bound as evidence of
 * disjointness.  A subtraction is contained by its left operand, but its
 * right subtree is still visited so missing members and malformed trees
 * cannot be hidden by pruning. */
static int
loose_subtree_bounds(
    ON_BoundingBox &bounds,
    const union tree *subtree,
    const struct db_i *dbip,
    const struct bn_tol *tol,
    std::set<const struct directory *> &active_combinations)
{
    if (subtree == NULL || dbip == NULL)
	return LOOSE_SUBTREE_BOUNDS_INVALID;

    switch (subtree->tr_op) {
	case OP_UNION:
	case OP_INTERSECT:
	case OP_SUBTRACT:
	case OP_XOR:
	    {
		if (subtree->tr_b.tb_left == NULL ||
		    subtree->tr_b.tb_right == NULL)
		{
		    return LOOSE_SUBTREE_BOUNDS_INVALID;
		}

		ON_BoundingBox left_bounds;
		ON_BoundingBox right_bounds;
		const int left_status = loose_subtree_bounds(left_bounds,
		    subtree->tr_b.tb_left, dbip, tol, active_combinations);
		const int right_status = loose_subtree_bounds(right_bounds,
		    subtree->tr_b.tb_right, dbip, tol, active_combinations);
		if (left_status == LOOSE_SUBTREE_BOUNDS_INVALID ||
		    right_status == LOOSE_SUBTREE_BOUNDS_INVALID)
		{
		    return LOOSE_SUBTREE_BOUNDS_INVALID;
		}

		if (subtree->tr_op == OP_SUBTRACT) {
		    if (left_status == LOOSE_SUBTREE_BOUNDS_AVAILABLE)
			bounds = left_bounds;
		    return left_status;
		}
		if (left_status != LOOSE_SUBTREE_BOUNDS_AVAILABLE ||
		    right_status != LOOSE_SUBTREE_BOUNDS_AVAILABLE)
		{
		    return LOOSE_SUBTREE_BOUNDS_UNAVAILABLE;
		}

		if (subtree->tr_op == OP_UNION || subtree->tr_op == OP_XOR) {
		    bounds = left_bounds;
		    bounds.Union(right_bounds);
		} else {
		    bounds.m_min.x = std::max(left_bounds.m_min.x,
			right_bounds.m_min.x);
		    bounds.m_min.y = std::max(left_bounds.m_min.y,
			right_bounds.m_min.y);
		    bounds.m_min.z = std::max(left_bounds.m_min.z,
			right_bounds.m_min.z);
		    bounds.m_max.x = std::min(left_bounds.m_max.x,
			right_bounds.m_max.x);
		    bounds.m_max.y = std::min(left_bounds.m_max.y,
			right_bounds.m_max.y);
		    bounds.m_max.z = std::min(left_bounds.m_max.z,
			right_bounds.m_max.z);
		}
		return finite_bounding_box(bounds) ?
		    LOOSE_SUBTREE_BOUNDS_AVAILABLE :
		    LOOSE_SUBTREE_BOUNDS_UNAVAILABLE;
	    }
	case OP_DB_LEAF:
	    break;
	default:
	    return LOOSE_SUBTREE_BOUNDS_INVALID;
    }

    const char *name = subtree->tr_l.tl_name;
    if (name == NULL || name[0] == '\0')
	return LOOSE_SUBTREE_BOUNDS_INVALID;
    struct directory *directory = db_lookup(dbip, name, LOOKUP_QUIET);
    if (directory == RT_DIR_NULL)
	return LOOSE_SUBTREE_BOUNDS_INVALID;

    ON_Xform leaf_transform;
    bool transform_bounds = subtree->tr_l.tl_mat != NULL &&
	!bn_mat_is_identity(subtree->tr_l.tl_mat);
    if (transform_bounds) {
	fastf_t determinant = 0.0;
	if (!brlcad_mat_to_opennurbs_affine(leaf_transform, &determinant,
		subtree->tr_l.tl_mat))
	{
	    return LOOSE_SUBTREE_BOUNDS_INVALID;
	}
    }

    struct rt_db_internal internal;
    RT_DB_INTERNAL_INIT(&internal);
    if (rt_db_get_internal(&internal, directory, dbip, bn_mat_identity) < 0)
	return LOOSE_SUBTREE_BOUNDS_INVALID;

    int status = LOOSE_SUBTREE_BOUNDS_UNAVAILABLE;
    if (internal.idb_type == ID_COMBINATION) {
	const struct rt_comb_internal *combination =
	    static_cast<const struct rt_comb_internal *>(internal.idb_ptr);
	if (combination == NULL || combination->magic != RT_COMB_MAGIC ||
	    combination->tree == NULL ||
	    active_combinations.find(directory) != active_combinations.end())
	{
	    status = LOOSE_SUBTREE_BOUNDS_INVALID;
	} else {
	    active_combinations.insert(directory);
	    status = loose_subtree_bounds(bounds, combination->tree, dbip, tol,
		active_combinations);
	    active_combinations.erase(directory);
	}
    } else if (internal.idb_meth == NULL) {
	status = LOOSE_SUBTREE_BOUNDS_INVALID;
    } else if (primitive_bounds(bounds, internal, tol)) {
	status = LOOSE_SUBTREE_BOUNDS_AVAILABLE;
    }
    rt_db_free_internal(&internal);

    if (status == LOOSE_SUBTREE_BOUNDS_AVAILABLE && transform_bounds &&
	!transform_bounding_box(bounds, leaf_transform))
    {
	return LOOSE_SUBTREE_BOUNDS_INVALID;
    }
    return status;
}


static bool
bounding_boxes_separated(const ON_BoundingBox &first,
    const ON_BoundingBox &second, fastf_t distance_tolerance)
{
    if (!finite_bounding_box(first) || !finite_bounding_box(second) ||
	!std::isfinite(distance_tolerance) || distance_tolerance < 0.0)
    {
	return false;
    }
    return first.m_max.x < second.m_min.x - distance_tolerance ||
	second.m_max.x < first.m_min.x - distance_tolerance ||
	first.m_max.y < second.m_min.y - distance_tolerance ||
	second.m_max.y < first.m_min.y - distance_tolerance ||
	first.m_max.z < second.m_min.z - distance_tolerance ||
	second.m_max.z < first.m_min.z - distance_tolerance;
}


// A local retry may keep one member of the failed union unchanged.
// Descendants of this node have different operands.
struct UnionMember {
    std::unique_ptr<ON_Brep> solid;
    bool left = false;
};


// Keep the last successful split of a union until its neighbor has
// joined. A retry can then change association without replaying the
// prefix or losing the identities of its faces.
struct UnionSplit {
    std::unique_ptr<ON_Brep> prefix;
    std::unique_ptr<ON_Brep> member;
    bool regrouped = false;
};


static int
conv_tree(
    ON_Brep **b,
    const union tree *t,
    const struct db_i *dbip,
    const struct bn_tol *tol,
    BooleanRegularization *regularization,
    BooleanRegularizationBound bound,
    const ON_Brep *finite_context,
    std::string tree_path,
    fastf_t model_expansion,
    BooleanConversionState &state,
    int chain_op = OP_NOP,
    const UnionMember *fixed_member = nullptr,
    UnionSplit *split = nullptr);


/* A snapped ARB may also be reordered into its canonical storage.  Compare
 * vertex sets rather than array slots so a storage-only repair has zero
 * geometric cost.  The symmetric vertex-set distance bounds the Hausdorff
 * distance between the two convex hulls: every hull point is a convex
 * combination of vertices, each of which has a representative within the
 * returned distance. */
static fastf_t
arb_vertex_set_distance(const struct rt_arb_internal *first,
    const struct rt_arb_internal *second)
{
    if (first == NULL || second == NULL)
	return INFINITY;

    fastf_t maximum = 0.0;
    for (int direction = 0; direction < 2; ++direction) {
	const struct rt_arb_internal *source = direction ? second : first;
	const struct rt_arb_internal *target = direction ? first : second;
	for (int source_index = 0; source_index < 8; ++source_index) {
	    fastf_t nearest = INFINITY;
	    for (int target_index = 0; target_index < 8; ++target_index) {
		const fastf_t distance = DIST_PNT_PNT(source->pt[source_index],
		    target->pt[target_index]);
		nearest = std::min(nearest, distance);
	    }
	    maximum = std::max(maximum, nearest);
	}
    }
    return maximum;
}


static fastf_t
arb_vertex_span(const struct rt_arb_internal *arb)
{
    if (arb == NULL)
	return 0.0;

    fastf_t span = 0.0;
    for (int first = 0; first < 8; ++first) {
	for (int second = first + 1; second < 8; ++second)
	    span = std::max(span, DIST_PNT_PNT(arb->pt[first],
		arb->pt[second]));
    }
    return span;
}


// Moving all four radii by the same amount preserves a shallow taper
// and can lose the same crossings again. Both radii vary linearly, so
// the smallest and largest end radii bound every intermediate section.
// Keep the cap planes and the frame used by rt_tgc_brep.
static bool
bound_tgc_taper(rt_tgc_internal &cylinder, const rt_tgc_internal &shape, double offset)
{
    const double a = MAGNITUDE(shape.a), b = MAGNITUDE(shape.b);
    const double c = MAGNITUDE(shape.c), d = MAGNITUDE(shape.d);
    const auto radii = std::minmax({a, b, c, d});
    const double limit = std::fabs(offset);
    if (radii.first <= limit || radii.second - radii.first > limit ||
	(NEAR_EQUAL(a, c, ON_ZERO_TOLERANCE) && NEAR_EQUAL(b, d, ON_ZERO_TOLERANCE)) ||
	!NEAR_ZERO(VDOT(shape.a, shape.b) / (a * b), ON_ZERO_TOLERANCE) ||
	!NEAR_EQUAL(VDOT(shape.a, shape.c) / (a * c), 1.0, ON_ZERO_TOLERANCE) ||
	!NEAR_EQUAL(VDOT(shape.b, shape.d) / (b * d), 1.0, ON_ZERO_TOLERANCE))
	return false;

    cylinder = shape;
    const double radius = offset < 0.0 ? radii.first : radii.second;
    VSCALE(cylinder.a, shape.a, radius / a);
    VSCALE(cylinder.b, shape.b, radius / b);
    VMOVE(cylinder.c, cylinder.a);
    VMOVE(cylinder.d, cylinder.b);
    return true;
}


// TODO - there are multiple copies of this - need to find a good place for it...
static int
single_conversion(
    struct rt_db_internal *intern,
    ON_Brep **brep,
    const struct db_i *dbip,
    const struct bn_tol *tol,
    BooleanRegularization *regularization,
    BooleanRegularizationBound bound,
    const ON_Brep *finite_context,
    const std::string &instance_path,
    fastf_t model_expansion,
    BooleanConversionState &state)
{
    struct bn_tol default_tol = BN_TOL_INIT_TOL;
    const struct bn_tol *effective_tol = tol ? tol : &default_tol;
    const char *source = intern->idb_meth != NULL ?
	intern->idb_meth->ft_label : "primitive";
    bool exact_arb_conversion = false;
    struct rt_arb_internal repaired_arb = {};
    struct rt_bot_internal oriented_bot;
    std::vector<int> oriented_faces;
    struct rt_db_internal repaired_internal;
    struct rt_db_internal *conversion_internal = intern;

    if (intern->idb_type == ID_BOT) {
	const struct rt_bot_internal *bot =
	    static_cast<const struct rt_bot_internal *>(intern->idb_ptr);
	if (bot == NULL || bot->magic != RT_BOT_INTERNAL_MAGIC) {
	    *brep = NULL;
	    return BREP_BOOLEAN_INVALID_INPUT;
	}
	if (bot->mode != RT_BOT_SOLID) {
	    bu_log("BOT B-Rep conversion supports solid mode only; mode %u "
		"cannot be represented as an equivalent closed solid.\n",
		static_cast<unsigned int>(bot->mode));
	    *brep = NULL;
	    return BREP_BOOLEAN_UNSUPPORTED;
	}
	if (bot->num_vertices >
		static_cast<size_t>(std::numeric_limits<int>::max()) ||
	    bot->num_faces >
		static_cast<size_t>(std::numeric_limits<int>::max()) ||
	    bot->vertices == NULL || bot->faces == NULL)
	{
	    bu_log("BOT B-Rep conversion rejected malformed solid data.\n");
	    *brep = NULL;
	    return BREP_BOOLEAN_INVALID_INPUT;
	}

	/* A solid mode flag is only a declaration; it does not prove that the
	 * indexed triangle mesh is a closed, oriented manifold.  Converting an
	 * open or nonmanifold triangle soup through NMG yields an open B-Rep and
	 * previously disguised invalid source geometry as an indeterminate
	 * conversion failure.  Do not fill holes or otherwise invent a different
	 * solid here. */
	struct bg_trimesh_solid_errors errors =
	    BG_TRIMESH_SOLID_ERRORS_INIT_NULL;
	const int vertices = static_cast<int>(bot->num_vertices);
	const int faces = static_cast<int>(bot->num_faces);
	int invalid = bg_trimesh_solid2(vertices, faces, bot->vertices, bot->faces, &errors);
	// UNORIENTED solids make no promise about face winding. Propagate
	// orientation across paired edges on a private copy. NMG still
	// determines which side of each component faces outwards.
	if (invalid && bot->orientation == RT_BOT_UNORIENTED &&
	    errors.misoriented.count && !errors.degenerate.count &&
	    !errors.unmatched.count && !errors.excess.count) {
	    oriented_faces.resize(3 * bot->num_faces);
	    if (bg_trimesh_sync(oriented_faces.data(), bot->faces, faces) >= 0) {
		invalid = bg_trimesh_solid(vertices, faces, bot->vertices, oriented_faces.data(), nullptr);
		if (!invalid) {
		    oriented_bot = *bot;
		    oriented_bot.faces = oriented_faces.data();
		    repaired_internal = *intern;
		    repaired_internal.idb_ptr = &oriented_bot;
		    conversion_internal = &repaired_internal;
		}
	    }
	}
	if (invalid) {
	    bu_log("BOT B-Rep conversion rejected invalid solid topology "
		"(degenerate_faces=%d unmatched_edges=%d excess_edges=%d "
		"misoriented_edges=%d).\n", errors.degenerate.count,
		errors.unmatched.count, errors.excess.count,
		errors.misoriented.count);
	    bg_free_trimesh_solid_errors(&errors);
	    *brep = NULL;
	    return BREP_BOOLEAN_INVALID_INPUT;
	}
	bg_free_trimesh_solid_errors(&errors);

	// Edge incidence alone permits interpenetrating closed shells.
	// Their overlap can have different material parity in the BoT
	// and the converted B-Rep. Winding cannot resolve that conflict.
	const auto *points = reinterpret_cast<const point_t *>(bot->vertices);
	const int crossing = bg_trimesh_self_isect(bot->faces, bot->num_faces,
		points, bot->num_vertices);
	if (crossing) {
	    bu_log("BOT B-Rep conversion rejected solid mesh: %s.\n",
		    crossing > 0 ? "self-intersecting faces" : "could not verify face intersections");
	    *brep = NULL;
	    return crossing > 0 ? BREP_BOOLEAN_INVALID_INPUT : BREP_BOOLEAN_INDETERMINATE;
	}
    }

    if (intern->idb_type == ID_ARS) {
	const struct rt_ars_internal *ars =
	    static_cast<const struct rt_ars_internal *>(intern->idb_ptr);
	if (!_rt_ars_tessellable(ars, effective_tol, 1)) {
	    *brep = NULL;
	    return BREP_BOOLEAN_INVALID_INPUT;
	}
    }

    if (intern->idb_type == ID_TGC) {
	const struct rt_tgc_internal *tgc =
	    static_cast<const struct rt_tgc_internal *>(intern->idb_ptr);
	if (tgc == NULL || tgc->magic != RT_TGC_INTERNAL_MAGIC ||
	    intern->idb_meth == NULL || intern->idb_meth->ft_validate == NULL)
	{
	    *brep = NULL;
	    return BREP_BOOLEAN_INVALID_INPUT;
	}
	struct bu_vls diagnostic = BU_VLS_INIT_ZERO;
	const int issues = intern->idb_meth->ft_validate(&diagnostic, intern,
	    effective_tol);
	if (issues != 0) {
	    bu_log("TGC B-Rep conversion rejected invalid input%s%s\n",
		bu_vls_strlen(&diagnostic) ? ": " : ".",
		bu_vls_strlen(&diagnostic) ? bu_vls_cstr(&diagnostic) : "");
	    bu_vls_free(&diagnostic);
	    *brep = NULL;
	    return BREP_BOOLEAN_INVALID_INPUT;
	}
	bu_vls_free(&diagnostic);
    }

    if (intern->idb_type == ID_PIPE) {
	const struct rt_pipe_internal *pipe =
	    static_cast<const struct rt_pipe_internal *>(intern->idb_ptr);
	if (pipe == NULL || pipe->pipe_magic != RT_PIPE_INTERNAL_MAGIC ||
	    rt_pipe_validate(NULL, pipe, 0) != 0)
	{
	    bu_log("PIPE B-Rep conversion rejected invalid input.\n");
	    *brep = NULL;
	    return BREP_BOOLEAN_INVALID_INPUT;
	}
    }

    if (intern->idb_type == ID_CLINE) {
	const struct rt_cline_internal *cline =
	    static_cast<const struct rt_cline_internal *>(intern->idb_ptr);
	if (cline == NULL || cline->magic != RT_CLINE_INTERNAL_MAGIC) {
	    *brep = NULL;
	    return BREP_BOOLEAN_INVALID_INPUT;
	}
	/* Positive CLINE thickness is measured along every incident ray, not
	 * normal to a fixed inner surface.  Consequently its occupancy depends
	 * on viewing direction and no closed B-Rep can be semantically
	 * equivalent.  rt_cline_brep remains available to geometry exporters as
	 * a documented fixed-wall approximation, but exact CSG evaluation must
	 * not silently substitute that different solid. */
	if (cline->thickness > 0.0) {
	    bu_log("Plate-mode CLINE has ray-dependent line-of-sight thickness "
		"and no equivalent closed B-Rep.\n");
	    *brep = NULL;
	    return BREP_BOOLEAN_UNSUPPORTED;
	}
    }

    if (intern->idb_type == ID_DSP) {
	const struct rt_dsp_internal *dsp =
	    static_cast<const struct rt_dsp_internal *>(intern->idb_ptr);
	if (dsp == NULL || dsp->magic != RT_DSP_INTERNAL_MAGIC ||
	    dsp->dsp_xcnt < 2 || dsp->dsp_ycnt < 2 || dsp->dsp_buf == NULL)
	{
	    bu_log("DSP B-Rep conversion rejected invalid or unavailable "
		"height-field data.\n");
	    *brep = NULL;
	    return BREP_BOOLEAN_INVALID_INPUT;
	}
	if (dsp->dsp_xcnt > RT_DSP_BREP_MAX_SAMPLES / dsp->dsp_ycnt) {
	    bu_log("DSP B-Rep conversion exceeds the budget of %u samples "
		"for a %u by %u grid.\n", RT_DSP_BREP_MAX_SAMPLES,
		dsp->dsp_xcnt, dsp->dsp_ycnt);
	    *brep = NULL;
	    return BREP_BOOLEAN_BUDGET_EXCEEDED;
	}
    }

    if (intern->idb_type == ID_ARB8) {
	const struct rt_arb_internal *arb =
	    static_cast<const struct rt_arb_internal *>(intern->idb_ptr);
	struct bu_vls diagnostic = BU_VLS_INIT_ZERO;
	int issues = 0;
	int validation_result = arb != NULL &&
	    arb->magic == RT_ARB_INTERNAL_MAGIC ?
	    rt_arb_validate(&diagnostic, arb, effective_tol, &issues) :
	    RT_ARB_VALIDATE_TWISTED;
	if (validation_result & RT_ARB_VALIDATE_NONSTANDARD) {
	    if (rt_arb_repair(&repaired_arb, arb, effective_tol, 0) >= 0) {
		bu_vls_trunc(&diagnostic, 0);
		validation_result = rt_arb_validate(&diagnostic, &repaired_arb,
		    effective_tol, &issues);
		if (!(validation_result & ~RT_ARB_VALIDATE_CONCAVE)) {
		    repaired_internal = *intern;
		    repaired_internal.idb_ptr = &repaired_arb;
		    conversion_internal = &repaired_internal;
		    arb = &repaired_arb;
		}
	    }
	}
	/* A nearly planar authored ARB can be made representable by snapping its
	 * vertices to best-fit face-plane intersections.  A legacy vertex ordering
	 * can also describe the same convex point set with non-planar canonical
	 * faces; canonicalizing that ordering has zero vertex-set displacement.
	 * rt_arb_repair has a deliberately generous interactive repair allowance,
	 * so impose the stricter conversion contract here: after all pending
	 * transforms any nonzero symmetric vertex-set displacement must remain
	 * below an absolute cap and no more than 0.5 percent of the ARB's local
	 * span.  Twisted or concave inputs are not silently convexified. */
	// Validation stops at a nonstandard encoding.  If permutation
	// alone failed, its faces may also need the bounded planar repair.
	if ((validation_result & (RT_ARB_VALIDATE_NONCOPLANAR |
		RT_ARB_VALIDATE_NONSTANDARD)) &&
	    !(validation_result & (RT_ARB_VALIDATE_CONCAVE |
		RT_ARB_VALIDATE_TWISTED)) &&
	    rt_arb_repair(&repaired_arb, arb, effective_tol,
		RT_ARB_REPAIR_SNAP_VERTICES) >= 0)
	{
	    int repaired_issues = 0;
	    struct bu_vls repaired_diagnostic = BU_VLS_INIT_ZERO;
	    const int repaired_validation = rt_arb_validate(&repaired_diagnostic,
		&repaired_arb, effective_tol, &repaired_issues);
	    const fastf_t local_span = arb_vertex_span(arb);
	    const fastf_t expansion = std::max(static_cast<fastf_t>(1.0),
		model_expansion);
	    const fastf_t tolerance_budget =
		boolean_regularization_tolerance(*effective_tol) * 0.99 /
		expansion;
	    const fastf_t relative_budget = local_span *
		BREP_BOOLEAN_ARB_REPAIR_RELATIVE_LIMIT;
	    const fastf_t absolute_cap = boolean_regularization_tolerance(
		*effective_tol) * BREP_BOOLEAN_ARB_REPAIR_TOLERANCE_MULTIPLIER /
		expansion;
	    const fastf_t local_budget = std::max(tolerance_budget,
		std::min(relative_budget, absolute_cap));
	    const fastf_t local_displacement = arb_vertex_set_distance(arb,
		&repaired_arb);
	    const fastf_t model_displacement = local_displacement *
		model_expansion;
	    if (repaired_validation == 0 && repaired_issues == 0 &&
		std::isfinite(model_displacement) &&
		local_displacement <= local_budget)
	    {
		repaired_internal = *intern;
		repaired_internal.idb_ptr = &repaired_arb;
		conversion_internal = &repaired_internal;
		validation_result = 0;
		issues = 0;
		bu_vls_trunc(&diagnostic, 0);
		exact_arb_conversion = true;
		state.maximum_primitive_approximation = std::max(
		    state.maximum_primitive_approximation, model_displacement);
		state.repaired_arb_count++;
		bu_log("ARB B-Rep conversion repaired a nearly planar or "
		    "noncanonical input "
		    "with maximum model-space vertex displacement %.17g "
		    "(%.3g of modeling tolerance, %.3g of ARB span); output "
		    "is approximate.\n",
		    static_cast<double>(model_displacement),
		    static_cast<double>(model_displacement /
			boolean_regularization_tolerance(*effective_tol)),
		    static_cast<double>(local_span > SMALL_FASTF ?
			local_displacement / local_span : 0.0));
	    } else if (repaired_validation == 0 && repaired_issues == 0 &&
		std::isfinite(local_displacement))
	    {
		bu_log("ARB B-Rep repair candidate exceeded the conversion "
		    "budget (model-space displacement %.17g, limit %.17g).\n",
		    static_cast<double>(model_displacement),
		    static_cast<double>(local_budget * model_expansion));
	    }
	    bu_vls_free(&repaired_diagnostic);
	}
	if (validation_result & ~RT_ARB_VALIDATE_CONCAVE)
	{
	    bu_log("ARB B-Rep conversion rejected invalid input%s%s",
		bu_vls_strlen(&diagnostic) ? ": " : ".\n",
		bu_vls_strlen(&diagnostic) ? bu_vls_cstr(&diagnostic) : "");
	    bu_vls_free(&diagnostic);
	    *brep = NULL;
	    return BREP_BOOLEAN_INVALID_INPUT;
	}
	exact_arb_conversion = exact_arb_conversion ||
	    (validation_result & RT_ARB_VALIDATE_CONCAVE) != 0;
	bu_vls_free(&diagnostic);
    }

    /* Offsetting an ARB's face planes replaces a concave volume with their
     * convex intersection.  Its exact B-Rep is nevertheless both a valid
     * inner and outer bound, so retain it during a regularized retry. */
    if (regularization != NULL && !exact_arb_conversion &&
	conversion_internal->idb_type != ID_COMBINATION &&
	conversion_internal->idb_type != ID_BREP &&
	conversion_internal->idb_meth != NULL &&
	conversion_internal->idb_meth->ft_perturb != NULL)
    {
	const fastf_t offset = regularization->Factor(*effective_tol, bound,
	    instance_path, model_expansion);
	// Try the tight cylinder once. Later retries still need independent
	// offsets to separate coincident rims or caps.
	if (conversion_internal->idb_type == ID_TGC &&
	    EQUAL(regularization->UnitScale(), BREP_BOOLEAN_REGULARIZATION_SCALES[0])) {
	    rt_tgc_internal cylinder;
	    const auto *shape = static_cast<const rt_tgc_internal *>(conversion_internal->idb_ptr);
	    if (bound_tgc_taper(cylinder, *shape, offset)) {
		rt_db_internal candidate = *conversion_internal;
		candidate.idb_ptr = &cylinder;
		return single_conversion(&candidate, brep, dbip, effective_tol, NULL,
		    bound, finite_context, instance_path, model_expansion, state);
	    }
	}

	struct rt_db_internal *perturbed = NULL;
	const int perturb_result = conversion_internal->idb_meth->ft_perturb(
	    &perturbed, conversion_internal, 0, offset);
	if (perturb_result != BRLCAD_OK || perturbed == NULL) {
	    if (perturbed != NULL) {
		rt_db_free_internal(perturbed);
		BU_PUT(perturbed, struct rt_db_internal);
	    }
	    regularization->MarkUnsupported();
	    *brep = NULL;
	    return BREP_BOOLEAN_UNSUPPORTED;
	}

	ON_Brep *perturbed_brep = ON_Brep::New();
	ON_Brep *perturbed_owner = perturbed_brep;
	const int perturbed_result = single_conversion(perturbed, &perturbed_brep,
	    dbip, effective_tol, NULL, BREP_BOOLEAN_REGULARIZATION_INNER,
	    finite_context, instance_path, model_expansion, state);
	rt_db_free_internal(perturbed);
	BU_PUT(perturbed, struct rt_db_internal);
	if (perturbed_result >= BREP_BOOLEAN_SUCCESS && perturbed_brep != NULL) {
	    **brep = *perturbed_brep;
	    if (perturbed_brep != perturbed_owner) {
		delete perturbed_owner;
	    }
	    delete perturbed_brep;
	    return perturbed_result;
	}
	if (perturbed_brep != perturbed_owner) {
	    delete perturbed_brep;
	}
	delete perturbed_owner;
	*brep = NULL;
	return perturbed_result < BREP_BOOLEAN_SUCCESS ? perturbed_result :
	    BREP_BOOLEAN_INDETERMINATE;
    }

    if (intern->idb_type == ID_BREP) {
        // already a brep
        RT_BREP_CK_MAGIC(intern->idb_ptr);
        **brep = *((struct rt_brep_internal *)intern->idb_ptr)->brep;
    } else if (intern->idb_type == ID_COMBINATION) {
        struct rt_comb_internal *comb =
	    (struct rt_comb_internal *)intern->idb_ptr;
	if (comb == NULL || comb->tree == NULL) {
	    *brep = NULL;
	    return BREP_BOOLEAN_INVALID_INPUT;
	}
	const int status = conv_tree(brep, comb->tree, dbip, effective_tol,
	    regularization, bound, finite_context, instance_path + "/c",
	    model_expansion, state);
	if (status != BREP_BOOLEAN_SUCCESS)
	    return status;
	} else if (conversion_internal->idb_meth != NULL &&
	    conversion_internal->idb_meth->ft_brep != NULL)
	{
	fastf_t primitive_approximation = 0.0;
	if (conversion_internal->idb_type == ID_VOL) {
	    const int result = _rt_vol_brep_status(**brep,
		static_cast<const struct rt_vol_internal *>(conversion_internal->idb_ptr));
	    if (result < BREP_BOOLEAN_SUCCESS)
		*brep = NULL;
	    return result;
	}
	if (conversion_internal->idb_type == ID_PIPE) {
	    _rt_pipe_brep_with_info(brep, conversion_internal, effective_tol,
		&primitive_approximation);
	} else if (conversion_internal->idb_type == ID_ELL) {
	    _rt_ell_brep_with_info(brep, conversion_internal, effective_tol,
		&primitive_approximation);
	} else {
	    conversion_internal->idb_meth->ft_brep(brep, conversion_internal,
		effective_tol);
	}
	const int status = converted_brep_status(*brep, source);
	if (status == BREP_BOOLEAN_SUCCESS && primitive_approximation > 0.0) {
	    const double transformed_approximation =
		static_cast<double>(primitive_approximation) * model_expansion;
	    if (std::isfinite(transformed_approximation) &&
		transformed_approximation <= MAX_FASTF)
	    {
		state.maximum_primitive_approximation = std::max(
		    state.maximum_primitive_approximation,
		    static_cast<fastf_t>(transformed_approximation));
	    }
	}
	return status;
    } else {
        *brep = NULL;
        return BREP_BOOLEAN_UNSUPPORTED;
    }
    return converted_brep_status(*brep, source, intern->idb_type == ID_BREP);
}


static void
delete_tree_conversion(ON_Brep *converted, ON_Brep *owner)
{
    if (converted != owner) {
	delete converted;
    }
    delete owner;
}


static int
regularized_tree_difference(
    ON_Brep *difference,
    const std::string &tree_path,
    const union tree *minuend_tree,
    const std::string &minuend_path,
    BooleanRegularizationBound minuend_bound,
    const union tree *subtrahend_tree,
    const std::string &subtrahend_path,
    BooleanRegularizationBound subtrahend_bound,
    const struct db_i *dbip,
    const struct bn_tol *tol,
    BooleanRegularization *regularization,
    const ON_Brep *finite_context,
    fastf_t model_expansion,
    BooleanConversionState &state)
{
    ON_Brep *minuend_owner = ON_Brep::New();
    ON_Brep *minuend = minuend_owner;
    int ret = conv_tree(&minuend, minuend_tree, dbip, tol, regularization,
	minuend_bound, finite_context, minuend_path, model_expansion, state);
    if (ret < BREP_BOOLEAN_SUCCESS || ret == BREP_BOOLEAN_EMPTY) {
	delete_tree_conversion(minuend, minuend_owner);
	difference->Destroy();
	return ret;
    }

    ON_Brep *subtrahend_owner = ON_Brep::New();
    ON_Brep *subtrahend = subtrahend_owner;
    ret = conv_tree(&subtrahend, subtrahend_tree, dbip, tol, regularization,
	subtrahend_bound, minuend, subtrahend_path, model_expansion, state);
    if (ret < BREP_BOOLEAN_SUCCESS) {
	delete_tree_conversion(subtrahend, subtrahend_owner);
	delete_tree_conversion(minuend, minuend_owner);
	difference->Destroy();
	return ret;
    }

    if (ret == BREP_BOOLEAN_EMPTY) {
	*difference = *minuend;
	ret = BREP_BOOLEAN_SUCCESS;
    } else {
	ret = evaluate_tree_boolean(difference, minuend, subtrahend,
	    BOOLEAN_DIFF, tree_path, tol, regularization, state);
    }
    delete_tree_conversion(subtrahend, subtrahend_owner);
    delete_tree_conversion(minuend, minuend_owner);
    return ret;
}


static int
append_separate_shells(ON_Brep *result, const ON_Brep &first, const ON_Brep &second)
{
    *result = first;
    brep_boolean_append(*result, second);
    result->ShrinkSurfaces();
    if (!result->Compact() || !result->IsValid() || !result->IsSolid()) {
	result->Destroy();
	return BREP_BOOLEAN_INDETERMINATE;
    }
    return BREP_BOOLEAN_SUCCESS;
}


/* A direct XOR of two inner (or two outer) approximations is not itself a
 * certified bound: perturbing an overlap can exchange material between the
 * operands.  Construct the symmetric difference from bounded differences.
 *
 * inner: (A_inner - B_outer) union (B_inner - A_outer)
 * outer: (A_outer - B_inner) union (B_outer - A_inner)
 */
static int
regularized_tree_xor(
    ON_Brep *result,
    const union tree *first_tree,
    const union tree *second_tree,
    const struct db_i *dbip,
    const struct bn_tol *tol,
    BooleanRegularization *regularization,
    BooleanRegularizationBound bound,
    const ON_Brep *finite_context,
    const std::string &tree_path,
    fastf_t model_expansion,
    BooleanConversionState &state)
{
    ON_Brep first_difference;
    int first_status = regularized_tree_difference(&first_difference,
	tree_path + ".X0",
	first_tree, tree_path + ".L", bound, second_tree, tree_path + ".R",
	opposite_regularization_bound(bound), dbip, tol, regularization,
	finite_context, model_expansion, state);
    if (first_status < BREP_BOOLEAN_SUCCESS) {
	return first_status;
    }

    ON_Brep second_difference;
    int second_status = regularized_tree_difference(&second_difference,
	tree_path + ".X1",
	second_tree, tree_path + ".R", bound, first_tree, tree_path + ".L",
	opposite_regularization_bound(bound), dbip, tol, regularization,
	finite_context, model_expansion, state);
    if (second_status < BREP_BOOLEAN_SUCCESS) {
	return second_status;
    }

    if (first_status == BREP_BOOLEAN_EMPTY &&
	second_status == BREP_BOOLEAN_EMPTY)
    {
	result->Destroy();
	return BREP_BOOLEAN_EMPTY;
    }
    if (first_status == BREP_BOOLEAN_EMPTY) {
	*result = second_difference;
	return BREP_BOOLEAN_SUCCESS;
    }
    if (second_status == BREP_BOOLEAN_EMPTY) {
	*result = first_difference;
	return BREP_BOOLEAN_SUCCESS;
    }

    /* For an inner bound, these two terms cannot share material:
     *
     *   A_inner - B_outer
     *   B_inner - A_outer
     *
     * A_inner is contained by A_outer, and B_inner is contained by B_outer,
     * so membership in both terms would be contradictory.  Keep the two
     * components disconnected instead of asking the Boolean evaluator to
     * rediscover that fact across the deliberately narrow regularization gap.
     * The outer-bound terms may overlap in that gap and still require a true
     * union. */
    if (bound == BREP_BOOLEAN_REGULARIZATION_INNER) {
	return append_separate_shells(result, first_difference, second_difference);
    }
    return evaluate_tree_boolean(result, &first_difference,
	&second_difference, BOOLEAN_UNION, tree_path + ".XU", tol,
	regularization, state);
}


struct IntersectionOperand {
    const union tree *subtree = NULL;
    std::string path;
};


static bool
extend_tangent_prism(ON_Brep &extended, const ON_Brep &prism,
    const union tree *clip, const union tree *body, const db_i *dbip, const bn_tol *tol);


static bool
redundant_intersection_clip(const union tree *clip, const union tree *body,
    const db_i *dbip, const bn_tol *tol);


static bool
collect_intersection_operands(const union tree *subtree,
    const std::string &tree_path, std::vector<IntersectionOperand> &operands)
{
    if (subtree == NULL) {
	return false;
    }
    if (subtree->tr_op == OP_INTERSECT) {
	return collect_intersection_operands(subtree->tr_b.tb_left,
		tree_path + ".L", operands) &&
	    collect_intersection_operands(subtree->tr_b.tb_right,
		tree_path + ".R", operands);
    }
	operands.push_back({subtree, tree_path});
    return true;
}


/* Intersections are associative and commutative.  Flattening them lets a
 * finite operand (or an enclosing finite context) be established before any
 * halfspace-only operands are converted.  Each halfspace then clips the
 * accumulated finite result instead of being intersected with another proxy
 * box, whose artificial side faces can be coincident. */
static int
evaluate_intersection_tree(
    ON_Brep *result,
    const union tree *intersection_tree,
    const struct db_i *dbip,
    const struct bn_tol *tol,
    BooleanRegularization *regularization,
    BooleanRegularizationBound bound,
    const ON_Brep *finite_context,
    bool *retry_eligible,
    const std::string &tree_path,
    fastf_t model_expansion,
    BooleanConversionState &state)
{
	std::vector<IntersectionOperand> operands;
	if (!collect_intersection_operands(intersection_tree, tree_path, operands) ||
	operands.empty())
    {
	return BREP_BOOLEAN_INVALID_INPUT;
    }

    ON_Brep *accumulator_owner = NULL;
    ON_Brep *accumulator = NULL;
    std::vector<bool> processed(operands.size(), false);
    // A difference can already be bounded by a separate operand.
    // Check before choosing the accumulator so both orders retain the
    // original cut, including validation and its diagnostic path.
    if (!regularization) {
	for (size_t i = 0; i < operands.size(); ++i) {
	    const union tree *clip = operands[i].subtree;
	    if (clip->tr_op != OP_DB_LEAF)
		continue;
	    processed[i] = std::any_of(operands.begin(), operands.end(),
		[&](const IntersectionOperand &other) {
		    return other.subtree->tr_op == OP_SUBTRACT &&
			redundant_intersection_clip(clip, other.subtree, dbip, tol);
		});
	}
    }
    if (finite_context != NULL) {
	accumulator_owner = accumulator = ON_Brep::New(*finite_context);
    } else {
	for (size_t operand_index = 0; operand_index < operands.size();
	     ++operand_index)
	{
	    if (processed[operand_index])
		continue;
	    ON_Brep *candidate_owner = ON_Brep::New();
	    ON_Brep *candidate = candidate_owner;
	    const int status = conv_tree(&candidate,
		operands[operand_index].subtree,
		dbip, tol, regularization, bound, NULL,
		operands[operand_index].path, model_expansion, state);
	    if (status == BREP_BOOLEAN_FINITE_CONTEXT_REQUIRED) {
		delete_tree_conversion(candidate, candidate_owner);
		continue;
	    }
	    if (status < BREP_BOOLEAN_SUCCESS) {
		delete_tree_conversion(candidate, candidate_owner);
		return status;
	    }
	    if (status == BREP_BOOLEAN_EMPTY) {
		delete_tree_conversion(candidate, candidate_owner);
		result->Destroy();
		return BREP_BOOLEAN_EMPTY;
	    }
	    accumulator_owner = candidate_owner;
	    accumulator = candidate;
	    processed[operand_index] = true;
	    break;
	}
    }

    if (accumulator == NULL) {
	return BREP_BOOLEAN_FINITE_CONTEXT_REQUIRED;
    }

    for (size_t operand_index = 0; operand_index < operands.size();
	 operand_index++)
    {
	if (processed[operand_index]) {
	    continue;
	}
	// A clipped result already lies inside each earlier operand.
	// Intersecting it with the same operand again makes the solver
	// retrace its own trims. Keep the original indices for diagnostics
	// and retain every occurrence when a retry can perturb it.
	const IntersectionOperand &operand = operands[operand_index];
	if (!regularization && std::any_of(operands.begin(), operands.begin() + operand_index,
		[&operand](const IntersectionOperand &earlier) {
		    return trees_identical(earlier.subtree, operand.subtree);
		}))
	    continue;

	ON_Brep *candidate_owner = ON_Brep::New();
	ON_Brep *candidate = candidate_owner;
	int status = conv_tree(&candidate, operand.subtree, dbip,
	    tol, regularization, bound, accumulator, operand.path, model_expansion, state);
	if (status < BREP_BOOLEAN_SUCCESS) {
	    delete_tree_conversion(candidate, candidate_owner);
	    delete_tree_conversion(accumulator, accumulator_owner);
	    return status;
	}
	if (status == BREP_BOOLEAN_EMPTY) {
	    delete_tree_conversion(candidate, candidate_owner);
	    delete_tree_conversion(accumulator, accumulator_owner);
	    result->Destroy();
	    return BREP_BOOLEAN_EMPTY;
	}

	ON_Brep *combined = ON_Brep::New();
	const std::string path = tree_path + ".I" + std::to_string(operand_index);
	bool used_proxy = false;
	if (operands.size() == 2 && operand_index == 1 && !regularization &&
	    tol && ZERO(state.maximum_regularization)) {
	    ON_Brep extended;
	    const union tree *first = operands.front().subtree;
	    const bool right = extend_tangent_prism(extended, *candidate,
		operand.subtree, first, dbip, tol);
	    // With a finite context the accumulator may already be clipped.
	    // Stretching it could move boundaries unrelated to the prism.
	    if (right || (!finite_context && extend_tangent_prism(extended,
		    *accumulator, first, operand.subtree, dbip, tol))) {
		used_proxy = try_boolean_proxy(status, *combined,
		    right ? accumulator : &extended, right ? &extended : candidate,
		    BOOLEAN_INTERSECT, path, tol, state);
	    }
	}
	if (!used_proxy)
	    status = evaluate_tree_boolean(combined, accumulator, candidate,
		BOOLEAN_INTERSECT, path, tol, regularization, state);
	if (boolean_status_retryable(status) && regularization == NULL &&
	    tol != NULL && retry_eligible != NULL)
	{
	    *retry_eligible = breps_have_near_coplanar_planar_faces(
		accumulator, candidate, *tol);
	}
	delete_tree_conversion(candidate, candidate_owner);
	delete_tree_conversion(accumulator, accumulator_owner);
	if (status != BREP_BOOLEAN_SUCCESS) {
	    delete combined;
	    if (status == BREP_BOOLEAN_EMPTY) {
		result->Destroy();
	    }
	    return status;
	}
	accumulator_owner = accumulator = combined;
    }

    *result = *accumulator;
    delete_tree_conversion(accumulator, accumulator_owner);
    return BREP_BOOLEAN_SUCCESS;
}

// These short-lived expressions borrow both children. The database
// tree and leaf transforms must remain unchanged for any later retry.
static void
borrow_binary_operands(union tree &node, int op, const union tree *left,
    const union tree *right)
{
    RT_TREE_INIT(&node);
    node.tr_op = op;
    node.tr_b.tb_regionp = REGION_NULL;
    node.tr_b.tb_left = const_cast<union tree *>(left);
    node.tr_b.tb_right = const_cast<union tree *>(right);
}


static const union tree *
join_union_terms(const std::vector<const union tree *> &terms, std::list<union tree> &path)
{
    const union tree *joined = terms.front();
    for (size_t i = 1; i < terms.size(); ++i) {
	path.emplace_back();
	borrow_binary_operands(path.back(), OP_UNION, joined, terms[i]);
	joined = &path.back();
    }
    return joined;
}


// A left-deep union can split the same wall before each new
// attachment. Pair neighboring members in rounds to limit how
// often the intermediate boundaries have to be intersected.
static const union tree *
balanced_union(std::vector<const union tree *> &terms, std::list<union tree> &path)
{
    while (terms.size() > 1) {
	size_t count = 0;
	for (size_t i = 0; i < terms.size(); i += 2) {
	    const union tree *term = terms[i];
	    if (i + 1 < terms.size()) {
		path.emplace_back();
		borrow_binary_operands(path.back(), OP_UNION, term, terms[i + 1]);
		term = &path.back();
	    }
	    terms[count++] = term;
	}
	terms.resize(count);
    }
    return terms.front();
}


// A cut repeated on every term distributes over their union. Moving it
// outside exposes terms that can absorb other cuts, for example
// ((A - B) - D) union ((B - C) - D) union (C - D) = (C union (A union B)) - D.
// Start with the uncut terms. Only discard a subtractor once its entire
// transformed operand is present, so (A - B) union (B - A) cannot cancel.
static const union tree *
absorb_shared_cuts(const std::vector<const union tree *> &terms,
    size_t begin, size_t end, std::list<union tree> &path)
{
    std::vector<const union tree *> included;
    std::vector<const union tree *> pieces;
    for (size_t i = begin; i < end; ++i) {
	const union tree *base = terms[i]->tr_b.tb_left;
	if (!base)
	    return NULL;
	if (base->tr_op == OP_SUBTRACT)
	    pieces.push_back(base);
	else
	    included.push_back(base);
    }
    const size_t uncut = included.size();
    for (size_t i = 0; i < included.size(); ++i) {
	for (const union tree *&piece : pieces) {
	    if (piece->tr_op != OP_SUBTRACT || !piece->tr_b.tb_left ||
		!trees_identical(piece->tr_b.tb_right, included[i]))
		continue;
	    piece = piece->tr_b.tb_left;
	    included.push_back(piece);
	}
    }
    // Factoring alone can make an intersection much more expensive.
    // Require an actual absorption before replaying the combination.
    if (included.size() == uncut)
	return NULL;

    // Join the pieces in source order before attaching them to their
    // common support. Repeatedly cutting the support can split the same
    // short edge at each attachment.
    included.resize(uncut);
    included.push_back(join_union_terms(pieces, path));
    const union tree *joined = join_union_terms(included, path);
    path.emplace_back();
    borrow_binary_operands(path.back(), OP_SUBTRACT, joined, terms[begin]->tr_b.tb_right);
    return &path.back();
}


static bool
collect_union_terms(const union tree *node, std::vector<const union tree *> &terms)
{
    if (!node)
	return false;
    if (node->tr_op == OP_UNION)
	return collect_union_terms(node->tr_b.tb_left, terms) &&
	    collect_union_terms(node->tr_b.tb_right, terms);
    terms.push_back(node);
    return true;
}


static const union tree *
clip_by_union(const union tree *solid, const union tree *a, const union tree *b,
    std::list<union tree> &path)
{
    if (!solid || !a || !b)
	return NULL;

    path.emplace_back();
    borrow_binary_operands(path.back(), OP_UNION, a, b);
    const union tree *mask = &path.back();
    path.emplace_back();
    borrow_binary_operands(path.back(), OP_INTERSECT, solid, mask);
    return &path.back();
}


// Intersections and left-hand differences distribute over union.
// Combine (A & X) and (A & Y) as A & (X | Y) even when both pieces
// undergo the same later cuts. A differing subtractor is never a mask.
static const union tree *
merge_clipped_terms(const union tree *a, const union tree *b, std::list<union tree> &path)
{
    if (!a || !b || a->tr_op != b->tr_op ||
	(a->tr_op != OP_INTERSECT && a->tr_op != OP_SUBTRACT))
	return NULL;

    const union tree *left = a->tr_b.tb_left;
    const union tree *right = a->tr_b.tb_right;
    if (!left || !right || !b->tr_b.tb_left || !b->tr_b.tb_right)
	return NULL;
    if (trees_identical(right, b->tr_b.tb_right)) {
	left = merge_clipped_terms(left, b->tr_b.tb_left, path);
	if (!left)
	    return NULL;
    } else {
	// Only regroup clips of a constructed solid. Combining large
	// masks first can cost more than clipping a simple primitive.
	if (a->tr_op != OP_INTERSECT || left->tr_op == OP_DB_LEAF ||
	    !trees_identical(left, b->tr_b.tb_left))
	    return NULL;
	return clip_by_union(left, right, b->tr_b.tb_right, path);
    }
    path.emplace_back();
    borrow_binary_operands(path.back(), a->tr_op, left, right);
    return &path.back();
}


static const union tree *
apply_cuts(const union tree *joined, const std::vector<const union tree *> &tools,
    std::list<union tree> &path)
{
    // The walk down the left branches encountered the last cut first.
    for (auto it = tools.rbegin(); it != tools.rend(); ++it) {
	path.emplace_back();
	borrow_binary_operands(path.back(), OP_SUBTRACT, joined, *it);
	joined = &path.back();
    }
    return joined;
}


static const union tree *
cut_joined_terms(const std::vector<const union tree *> &terms,
    const std::vector<const union tree *> &tools, std::list<union tree> &path)
{
    return apply_cuts(join_union_terms(terms, path), tools, path);
}


// Only regroup differences of leaves. A compound right operand is
// one cutter, and an intersection may have its own clipping plan.
struct LeafDifference {
    const union tree *base;
    std::vector<const union tree *> tools;

    explicit LeafDifference(const union tree *term) : base(term)
    {
	while (base && base->tr_op == OP_SUBTRACT) {
	    const auto *tool = base->tr_b.tb_right;
	    if (!tool || tool->tr_op != OP_DB_LEAF)
		break;
	    tools.push_back(tool);
	    base = base->tr_b.tb_left;
	}
	if (!base || base->tr_op != OP_DB_LEAF)
	    tools.clear();
    }

    const union tree *without(const std::vector<const union tree *> &shared,
	    std::list<union tree> &path, bool &reordered) const
    {
	if (tools.size() < shared.size())
	    return nullptr;
	if (tools.size() == shared.size() &&
	    std::equal(tools.begin(), tools.end(), shared.begin(), trees_identical))
	    return base;

	std::vector<const union tree *> remaining(shared), local;
	bool crossed = false;
	for (const auto *tool : tools) {
	    const size_t index = shared.size() - remaining.size();
	    if (!take_cutter(remaining, tool))
		local.push_back(tool);
	    else if (!trees_identical(tool, shared[index]))
		crossed = true;
	}
	if (!remaining.empty())
	    return nullptr;
	reordered = reordered || crossed;
	return apply_cuts(base, local, path);
    }
};


// Cutting neighboring pieces in different orders creates independent
// approximations of the same crossing curves. Lift a complete sequence
// from one piece only if every other piece in the group shares it.
// Keep all private cuts local, including their original order.
// Report when the retry has exposed a single shared tool, since
// that plan was unavailable to the original multi-tool grouping.
static bool
group_repeated_cuts(const std::vector<const union tree *> &terms,
    std::list<union tree> &path, std::vector<const union tree *> &groups,
    std::vector<const union tree *> &staged, bool retry)
{
    bool single = false;
    std::vector<LeafDifference> pieces;
    pieces.reserve(terms.size());
    for (const auto *term : terms)
	pieces.emplace_back(term);

    for (size_t begin = 0, end = 0; begin < terms.size(); begin = end) {
	groups.push_back(terms[begin]);
	staged.push_back(terms[begin]);
	end = begin + 1;
	if (end == terms.size())
	    break;

	const auto &a = pieces[begin].tools;
	const auto &b = pieces[end].tools;
	const auto &tools = a.size() <= b.size() ? a : b;
	// A single shared bore can be buried under a private cut.
	// Only lift it on retry, since moving a successful joint
	// can change the split of a neighboring face.
	if (tools.empty() || (tools.size() == 1 && (!retry || a.size() == b.size())))
	    continue;

	bool crossed = false;
	std::vector<const union tree *> bases;
	for (size_t i = begin; i < pieces.size(); ++i) {
	    const auto *base = pieces[i].without(tools, path, crossed);
	    if (!base)
		break;
	    bases.push_back(base);
	}
	if (bases.size() < 2)
	    continue;

	end = begin + bases.size();
	single = single || tools.size() == 1;
	groups.back() = cut_joined_terms(bases, tools, path);
	if (!crossed) {
	    staged.back() = groups.back();
	    continue;
	}

	// If the joint cannot be cut as a whole, leave the other
	// bores on their original pieces. Try just one alternate
	// tree, regardless of how many groups have crossing cuts.
	const std::vector<const union tree *> first{tools.back()};
	for (size_t i = 0; i < bases.size(); ++i)
	    bases[i] = pieces[begin + i].without(first, path, crossed);
	staged.back() = cut_joined_terms(bases, first, path);
    }
    return single;
}


static bool
cut_or_clip(const union tree *node)
{
    return node && (node->tr_op == OP_SUBTRACT || node->tr_op == OP_INTERSECT);
}


static bool
removes_tool(const union tree *term, const union tree *tool)
{
    for (; cut_or_clip(term); term = term->tr_b.tb_left)
	if (term->tr_op == OP_SUBTRACT && trees_identical(term->tr_b.tb_right, tool))
	    return true;
    return false;
}


static bool
factor_clipped_union(std::vector<const union tree *> &terms,
    union tree &result, std::list<union tree> &path, const union tree *&alternate, bool grouped)
{
    std::vector<const union tree *> groups, staged;
    group_repeated_cuts(terms, path, groups, staged, false);
    // Keep successful prefixes intact. Only change the initial plan
    // for crossing cuts or a cut group spanning the entire union.
    if (groups != staged || (groups.size() == 1 && terms.size() > 1)) {
	if (groups != staged)
	    alternate = join_union_terms(staged, path);
	result = *join_union_terms(groups, path);
	return true;
    }
    // Absorb repeated operands before clipping creates coincident
    // walls. Only group adjacent terms with identical cuts, including
    // their transforms. Keep all other masks in source order.
    size_t count = 0;
    for (size_t begin = 0; begin < terms.size();) {
	size_t end = begin + 1;
	const union tree *term = terms[begin];
	if (term->tr_op == OP_SUBTRACT) {
	    while (end < terms.size() && terms[end]->tr_op == OP_SUBTRACT &&
		trees_identical(terms[end]->tr_b.tb_right, term->tr_b.tb_right))
		++end;
	}
	const union tree *group = end > begin + 1 ?
	    absorb_shared_cuts(terms, begin, end, path) : NULL;
	if (group) {
	    terms[count++] = group;
	} else {
	    for (size_t i = begin; i < end; ++i) {
		const auto *merged = count ?
		    merge_clipped_terms(terms[count - 1], terms[i], path) : nullptr;
		if (merged)
		    terms[count - 1] = merged;
		else
		    terms[count++] = terms[i];
	    }
	}
	begin = end;
    }
    if (!grouped && count == terms.size())
	return false;
    terms.resize(count);
    result = *join_union_terms(terms, path);
    return true;
}


static void
group_adjacent_polyhedra(std::vector<const union tree *> &terms,
    const db_i *dbip, std::list<union tree> &path)
{
    size_t count = 0;
    bool last_planar = false;
    for (const union tree *term : terms) {
	const bool planar = polyhedral_expression(term, dbip);
	if (planar && last_planar) {
	    path.emplace_back();
	    borrow_binary_operands(path.back(), OP_UNION, terms[count - 1], term);
	    terms[count - 1] = &path.back();
	} else {
	    terms[count++] = term;
	}
	last_planar = planar;
    }
    terms.resize(count);
}


// A cut distributes over a union and can move past a mask or another
// cut on the same solid. Look only down the left side of each term.
// Lifting a tool out of the right side of a difference would instead
// remove material that the original expression kept.
static const union tree *
factor_common_tools(const std::vector<const union tree *> &terms,
    const db_i *dbip, std::list<union tree> &path, bool nested = false)
{
    std::vector<const union tree *> tools;
    const auto shared = [&tools](const union tree *node) {
	return node->tr_op == OP_SUBTRACT &&
	    std::any_of(tools.begin(), tools.end(), [node](const union tree *tool) {
		return trees_identical(node->tr_b.tb_right, tool);
	    });
    };
    for (auto node = terms.front(); cut_or_clip(node); node = node->tr_b.tb_left) {
	if (node->tr_op != OP_SUBTRACT || shared(node))
	    continue;
	const union tree *tool = node->tr_b.tb_right;
	const auto removes = [tool](const union tree *term) {
	    return removes_tool(term, tool);
	};
	if (std::all_of(terms.begin() + 1, terms.end(), removes))
	    tools.push_back(tool);
    }
    if (tools.empty())
	return nullptr;

    // Join adjacent polyhedra before intersecting a curved wall.
    // Keep the remaining operations in their original order, including
    // the transforms on each mask and on each shared cutter.
    std::vector<const union tree *> groups;
    for (auto term : terms) {
	std::vector<const union tree *> keep;
	for (; cut_or_clip(term); term = term->tr_b.tb_left) {
	    if (!term->tr_b.tb_right)
		return nullptr;
	    if (!shared(term))
		keep.push_back(term);
	}
	if (!term)
	    return nullptr;
	for (auto it = keep.rbegin(); it != keep.rend(); ++it) {
	    path.emplace_back();
	    borrow_binary_operands(path.back(), (*it)->tr_op, term, (*it)->tr_b.tb_right);
	    term = &path.back();
	}
	groups.push_back(term);
    }
    group_adjacent_polyhedra(groups, dbip, path);
    if (groups.size() != terms.size())
	return cut_joined_terms(groups, tools, path);

    // A pair alone has no alternative association. In a nested
    // union its cutters can also be shared with a sibling group.
    if (groups.size() < 3 && !nested)
	return nullptr;
    return apply_cuts(balanced_union(groups, path), tools, path);
}


// (A - B) intersect C = (A intersect C) - B. Clipping a periodic
// wall first can keep a grazing cut away from the seam. The wall
// may already have an end cut. Replay at most that cut and the bore
// so a local retry cannot repeat a long chain of differences.
static const union tree *
clip_before_cut(const union tree *root, std::list<union tree> &path)
{
    const auto *cut = root->tr_b.tb_left;
    const auto *clip = root->tr_b.tb_right;
    if (!cut || !clip)
	return nullptr;
    if (clip->tr_op == OP_SUBTRACT)
	std::swap(cut, clip);
    if (clip->tr_op != OP_DB_LEAF)
	return nullptr;
    const LeafDifference difference(cut);
    if (difference.tools.empty() || difference.tools.size() > 2)
	return nullptr;

    path.emplace_back();
    borrow_binary_operands(path.back(), OP_INTERSECT, cut->tr_b.tb_left, clip);
    const auto *clipped = &path.back();
    path.emplace_back();
    borrow_binary_operands(path.back(), OP_SUBTRACT, clipped, cut->tr_b.tb_right);
    return &path.back();
}


// Adding the prefix first can split a shared wall before the two
// adjacent terms meet. Retry with those terms joined first, keeping
// the prefix and both masks in their original coordinate systems.
static const union tree *
shared_wall_union(const union tree *root, std::list<union tree> &path)
{
    const auto *left = root->tr_b.tb_left;
    if (!left || left->tr_op != OP_UNION)
	return nullptr;
    const auto *first = left->tr_b.tb_right;
    const auto *second = root->tr_b.tb_right;
    if (!first || !second)
	return nullptr;

    if (first->tr_op == OP_INTERSECT)
	std::swap(first, second);
    if (first->tr_op != OP_SUBTRACT)
	return nullptr;
    if (second->tr_op == OP_SUBTRACT) {
	// (A - B) union (C - A)
	if (!trees_identical(first->tr_b.tb_left, second->tr_b.tb_right))
	    return nullptr;
	std::swap(first, second);
    } else if (second->tr_op == OP_INTERSECT) {
	// (A - M) union (B intersect M). The exact retry cannot
	// branch again, so try clipping B before its last cut here.
	const auto *mask = first->tr_b.tb_right;
	if (!trees_identical(mask, second->tr_b.tb_left) &&
	    !trees_identical(mask, second->tr_b.tb_right))
	    return nullptr;
	if (const auto *clipped = clip_before_cut(second, path))
	    second = clipped;
    } else {
	return nullptr;
    }

    path.emplace_back();
    borrow_binary_operands(path.back(), OP_UNION, first, second);
    const auto *pair = &path.back();
    path.emplace_back();
    borrow_binary_operands(path.back(), OP_UNION, left->tr_b.tb_left, pair);
    return &path.back();
}


// Two branches can contain separately named copies of one solid.
// After clipping, their common wall may have incompatible trims at
// both ends. On an exact retry use A union A = A before either cut.
// Compare complete v5 records with only the name removed. Include the
// instance transform and leave non-union subexpressions intact.
static const union tree *
without_duplicate_solids(const union tree *node, const db_i *dbip,
    std::set<std::string> &seen, std::list<union tree> &path)
{
    if (node->tr_op == OP_UNION) {
	const auto &pair = node->tr_b;
	const auto *left = without_duplicate_solids(pair.tb_left, dbip, seen, path);
	const auto *right = without_duplicate_solids(pair.tb_right, dbip, seen, path);
	if (!left || !right)
	    return left ? left : right;
	if (left == pair.tb_left && right == pair.tb_right)
	    return node;
	path.emplace_back();
	borrow_binary_operands(path.back(), OP_UNION, left, right);
	return &path.back();
    }
    if (node->tr_op != OP_DB_LEAF || !node->tr_l.tl_name)
	return node;
    const auto *dp = db_lookup(dbip, node->tr_l.tl_name, LOOKUP_QUIET);
    if (!dp || !(dp->d_flags & RT_DIR_SOLID) || dp->d_major_type != DB5_MAJORTYPE_BRLCAD)
	return node;

    struct bu_external record = BU_EXTERNAL_INIT_ZERO;
    if (db_get_external(&record, dp, dbip) < 0)
	return node;
    if (db_wrap_v5_external(&record, "") < 0) {
	bu_free_external(&record);
	return node;
    }
    const auto *matrix = node->tr_l.tl_mat ? node->tr_l.tl_mat : bn_mat_identity;
    std::string key(reinterpret_cast<const char *>(matrix), sizeof(mat_t));
    key.append(reinterpret_cast<const char *>(record.ext_buf), record.ext_nbytes);
    bu_free_external(&record);
    return seen.insert(std::move(key)).second ? node : nullptr;
}


static const union tree *
factored_union(const union tree *root, const db_i *dbip, std::list<union tree> &path,
    const union tree *&separate)
{
    std::vector<const union tree *> terms;
    if (!collect_union_terms(root, terms))
	return NULL;

    if (db_version(dbip) == 5) {
	std::set<std::string> seen;
	const auto *reduced = without_duplicate_solids(root, dbip, seen, path);
	if (reduced != root)
	    return reduced;
    }

    // Clipping one leaf twice can leave coincident walls with different
    // limits. Only pay for the union of its masks after the original
    // pair has failed. The shared leaf can occur on either side.
    if (terms.size() == 2 && terms[0]->tr_op == OP_INTERSECT &&
	terms[1]->tr_op == OP_INTERSECT) {
	const auto &a = terms[0]->tr_b;
	const auto &b = terms[1]->tr_b;
	for (const union tree *solid : {a.tb_left, a.tb_right}) {
	    if (!solid || solid->tr_op != OP_DB_LEAF)
		continue;
	    const union tree *mask = solid == a.tb_left ? a.tb_right : a.tb_left;
	    if (trees_identical(solid, b.tb_left))
		return clip_by_union(solid, mask, b.tb_right, path);
	    if (trees_identical(solid, b.tb_right))
		return clip_by_union(solid, mask, b.tb_left, path);
	}
	return NULL;
    }

    if (const auto *factored = factor_common_tools(terms, dbip, path))
	return factored;

    // A single wall can meet both pieces of a drilled joint.
    // Attach it to the joint before the prefix splits the wall.
    // The common cutters must not reach the wall. A group with
    // crossing cuts has already had an alternate plan.
    std::vector<const union tree *> groups, staged;
    if (group_repeated_cuts(terms, path, groups, staged, true)) {
	// Finish adjacent planar pieces before attaching them to the
	// drilled joint. Otherwise each piece can split the same seam.
	group_adjacent_polyhedra(groups, dbip, path);
	return join_union_terms(groups, path);
    }
    if (groups != staged || groups.size() < 2 || groups.back() == terms.back() ||
	groups[groups.size() - 2]->tr_op != OP_DB_LEAF)
	return nullptr;

    const auto *joint = groups.back();
    groups.pop_back();
    const auto *wall = groups.back();
    groups.pop_back();
    const auto *attached = join_union_terms({wall, joint}, path);
    if (groups.empty())
	return attached;

    // Exact plans do not branch again. Keep complementary sides
    // of a shared mask together in the remaining prefix.
    const auto *prefix = join_union_terms(groups, path);
    if (prefix->tr_op == OP_UNION) {
	if (const auto *paired = shared_wall_union(prefix, path))
	    prefix = paired;
    }

    const auto *wall_first = join_union_terms({prefix, attached}, path);
    // The wall's position in the source ensures the drilled group
    // has exactly two members.
    if (terms.size() >= 3 && terms[terms.size() - 3] == wall &&
	polyhedral_expression(wall, dbip)) {
	const auto *a = terms[terms.size() - 2];
	const auto *b = terms.back();
	const bool flat_a = polyhedral_expression(LeafDifference(a).base, dbip);
	const bool flat_b = polyhedral_expression(LeafDifference(b).base, dbip);
	// Keep the wall with the prefix when drilling two planar
	// bases together to avoid an extra split at the new bore.
	if (flat_a && flat_b) {
	    separate = wall_first;
	    return join_union_terms({prefix, wall, joint}, path);
	}
	// A curved member can bridge a narrow gap between two flat
	// walls. If the drilled joint fails, join the walls before
	// adding that bridge. Each term retains its own cuts.
	if (flat_a != flat_b) {
	    const auto *walls = join_union_terms({flat_a ? a : b, wall}, path);
	    separate = join_union_terms({prefix, flat_a ? b : a, walls}, path);
	}
    }
    return wall_first;
}


// Rebuild only the path to one matching difference. Lifting a
// common cut is valid through intersections. Absorbing a tool
// already present in full is valid through unions. Keep these
// two identities separate and never descend into another cutter.
static const union tree *
without_matching_cut(const union tree *node, const union tree *cutter, int through,
    std::list<union tree> &path)
{
    if (!node)
	return NULL;
    if (node->tr_op == OP_SUBTRACT && trees_identical(node->tr_b.tb_right, cutter))
	return node->tr_b.tb_left;
    if (node->tr_op != through || !node->tr_b.tb_left || !node->tr_b.tb_right)
	return NULL;
    const union tree *left = node->tr_b.tb_left;
    const union tree *right = node->tr_b.tb_right;
    const union tree *uncut = without_matching_cut(left, cutter, through, path);
    if (uncut) {
	left = uncut;
    } else {
	right = without_matching_cut(right, cutter, through, path);
	if (!right)
	    return NULL;
    }
    path.emplace_back();
    borrow_binary_operands(path.back(), through, left, right);
    return &path.back();
}


// A subtraction can only shrink its left side. An intersection stays
// inside either operand, while a union must satisfy both constraints.
// Use the original instance, including its transform, as the witness.
static bool
contained_by_operand(const union tree *body, const union tree *mask)
{
    if (!body)
	return false;
    if (trees_identical(body, mask))
	return true;
    switch (body->tr_op) {
	case OP_SUBTRACT:
	    return contained_by_operand(body->tr_b.tb_left, mask);
	case OP_INTERSECT:
	    return contained_by_operand(body->tr_b.tb_left, mask) ||
		contained_by_operand(body->tr_b.tb_right, mask);
	case OP_UNION:
	    return contained_by_operand(body->tr_b.tb_left, mask) &&
		contained_by_operand(body->tr_b.tb_right, mask);
	default:
	    return false;
    }
}


// Further subtractions can shorten a shared wall without removing
// the common mask from the expression.
static bool
shares_cut_wall(const union tree *body, const union tree *cut)
{
    while (cut && cut->tr_op == OP_SUBTRACT) {
	if (contained_by_operand(body, cut->tr_b.tb_right))
	    return true;
	cut = cut->tr_b.tb_left;
    }
    return false;
}


// Try (P + A) + B first. If the prefix subdivided a shared wall,
// join A and B separately and attach the pair to P.
// Keep this split available for another neighbor on the same wall.
template <typename BuildPair>
static int
join_shared_wall(ON_Brep &result, const ON_Brep *left, const ON_Brep *right,
    const std::string &path, const bn_tol *tol, BooleanConversionState &state,
    bool contact, bool check_neighbor_caps, UnionSplit &previous, UnionSplit *split,
    bool factored, double inner_expansion, BuildPair build_pair)
{
    const BooleanConversionState before_join(state);
    const int original = evaluate_tree_boolean(&result, left, right,
	BOOLEAN_UNION, path, tol, nullptr, state, contact, inner_expansion);
    if (!boolean_status_retryable(original))
	return original;
    if (check_neighbor_caps &&
	(state.failure.boolean_failure.reason != BREP_BOOLEAN_FAILURE_REASON_OPEN_SSI_MISSING_MATE ||
	 !breps_have_near_coplanar_planar_faces(previous.member.get(), right, *tol)))
	return original;

    BooleanConversionState trial(before_join);
    std::unique_ptr<ON_Brep> pair;
    ON_Brep candidate;
    const auto attach = [&](bool factor) {
	trial.capture_failure_snapshot = false;
	pair.reset(ON_Brep::New());
	const int built = build_pair(pair.get(), trial, factor);
	if (built != BREP_BOOLEAN_SUCCESS)
	    return built;
	return evaluate_tree_boolean(&candidate, previous.prefix.get(),
	    pair.get(), BOOLEAN_UNION, path + ".S", tol, nullptr, trial);
    };
    int status = attach(factored);
    if (factored && boolean_status_retryable(status)) {
	// Moving a shared subtraction outside the union changes the
	// subdivision of its boundary. Retry the same association
	// with the two already clipped members and their original
	// trim intervals before perturbing any geometry.
	trial = before_join;
	candidate.Destroy();
	status = attach(false);
    }
    if (status == BREP_BOOLEAN_SUCCESS) {
	// A valid solid can still have trims sewn to the wrong endpoints.
	// Neither association may introduce a gap and pass it off as
	// inherited. Check both the last successful union and its parts.
	auto before = boolean_trim_gaps(*left, right);
	auto parts = boolean_trim_gaps(*previous.prefix, previous.member.get());
	auto incoming = boolean_trim_gaps(*right);
	const double roundoff = boolean_coordinate_roundoff_tolerance(candidate.BoundingBox());
	for (const auto &gap : boolean_trim_gaps(candidate)) {
	    if (!boolean_take_trim_gap(before, gap, roundoff) ||
		(!boolean_take_trim_gap(parts, gap, roundoff) &&
		 !boolean_take_trim_gap(incoming, gap, roundoff))) {
		if (state.trace_boolean)
		    bu_log("B-Rep Boolean reject path=%s.S trim=%d end=%d gap=%.17g\n",
			path.c_str(), gap.trim, gap.end, gap.displacement.Length());
		return original;
	    }
	}

	result = candidate;
	if (split) {
	    split->prefix = std::move(previous.prefix);
	    split->member = std::move(pair);
	    split->regrouped = true;
	}
    } else if (status != BREP_BOOLEAN_BUDGET_EXCEEDED) {
	return original;
    }
    trial.capture_failure_snapshot = state.capture_failure_snapshot;
    state = trial;
    return status;
}


// Anything inside A can meet C - A only on A's boundary. Other terms
// may stay attached in any order if their bounds prove separation.
static bool
planar_contact_union(const union tree *first, const union tree *second,
    const db_i *dbip, const bn_tol *tol)
{
    if (second->tr_op != OP_SUBTRACT)
	return false;
    const union tree *mask = second->tr_b.tb_right;
    if (!polyhedral_expression(mask, dbip))
	return false;
    if (first->tr_op != OP_UNION)
	return contained_by_operand(first, mask);

    std::vector<const union tree *> terms;
    if (!collect_union_terms(first, terms))
	return false;
    const auto other = std::partition(terms.begin(), terms.end(),
	[mask](const union tree *term) { return contained_by_operand(term, mask); });
    if (other == terms.begin())
	return false;
    if (other == terms.end())
	return true;

    ON_BoundingBox clipped;
    std::set<const directory *> active;
    if (loose_subtree_bounds(clipped, second, dbip, tol, active) != LOOSE_SUBTREE_BOUNDS_AVAILABLE)
	return false;
    for (auto it = other; it != terms.end(); ++it) {
	ON_BoundingBox bounds;
	if (loose_subtree_bounds(bounds, *it, dbip, tol, active) != LOOSE_SUBTREE_BOUNDS_AVAILABLE ||
	    !bounding_boxes_separated(bounds, clipped, tol->dist))
	    return false;
    }
    return true;
}


// (A - B) union (C - A) = (A union C) - (A intersect B).
// Joining first avoids intersecting A with a copy of its own wall
// on C - A. Restrict B to A so an overhang on C survives the cut.
static bool
join_at_shared_cut(const union tree *first, const union tree *second,
    const struct db_i *dbip, union tree &joined, union tree &difference,
    std::list<union tree> &path)
{
    if (first->tr_op != OP_SUBTRACT || second->tr_op != OP_SUBTRACT)
	return false;
    if (!trees_identical(first->tr_b.tb_left, second->tr_b.tb_right)) {
	std::swap(first, second);
	if (!trees_identical(first->tr_b.tb_left, second->tr_b.tb_right))
	    return false;
    }
    // Joining two curved bodies can introduce a harder intersection
    // than the original cut and bypass the simpler sleeve operation.
    const union tree *base = first->tr_b.tb_left;
    if (!first->tr_b.tb_right || !polyhedral_expression(second->tr_b.tb_left, dbip) ||
	polyhedral_expression(base, dbip))
	return false;

    borrow_binary_operands(joined, OP_UNION, base, second->tr_b.tb_left);
    path.emplace_back();
    borrow_binary_operands(path.back(), OP_INTERSECT, base, first->tr_b.tb_right);
    borrow_binary_operands(difference, OP_SUBTRACT, &joined, &path.back());
    return true;
}


// (A - C) union (B - C) = (A union B) - C. Cutting once avoids
// intersecting two copies of the same wall. The list keeps all
// borrowed child pointers stable until the conversion finishes.
static bool
factor_common_cut(const union tree *first, const union tree *second,
    union tree &joined, union tree &difference, std::list<union tree> &path)
{
    const union tree *cut = first->tr_op == OP_SUBTRACT ? first : second;
    if (cut->tr_op != OP_SUBTRACT || !cut->tr_b.tb_left || !cut->tr_b.tb_right)
	return false;
    // Only lift a cut buried under an intersection. Refactoring a
    // directly cut pair can change its shared boundary with the next
    // operand, even when the intermediate result itself is solid.
    const union tree *branch = cut == first ? second : first;
    if (branch->tr_op != OP_INTERSECT || cut->tr_b.tb_left->tr_op == OP_SUBTRACT)
	return false;
    const union tree *other = without_matching_cut(branch, cut->tr_b.tb_right, OP_INTERSECT, path);
    if (!other)
	return false;
    borrow_binary_operands(joined, OP_UNION, cut == first ? cut->tr_b.tb_left : other,
	cut == first ? other : cut->tr_b.tb_left);
    borrow_binary_operands(difference, OP_SUBTRACT, &joined, cut->tr_b.tb_right);
    return true;
}


static const struct directory *
untransformed_leaf(struct rt_db_internal &internal, const union tree *leaf,
    const struct db_i *dbip, int minor_type)
{
    if (!leaf || leaf->tr_op != OP_DB_LEAF || !leaf->tr_l.tl_name ||
	!tree_transform_is_identity(leaf->tr_l.tl_mat))
	return nullptr;
    const struct directory *dp = db_lookup(dbip, leaf->tr_l.tl_name, LOOKUP_QUIET);
    if (!dp || dp->d_major_type != DB5_MAJORTYPE_BRLCAD ||
	dp->d_minor_type != minor_type)
	return nullptr;
    RT_DB_INTERNAL_INIT(&internal);
    return rt_db_get_internal(&internal, dp, dbip, bn_mat_identity) >= 0 ? dp : nullptr;
}


// Two assemblies can share a cut even if each finishes with its
// own private tools. Lift common cuts within each union, then across
// their joint. Only use siblings in the parent's coordinate frame.
// The borrowed operands and their source paths must survive evaluation.
struct NamedCuts {
    rt_db_internal parts[2] = {RT_DB_INTERNAL_INIT_ZERO, RT_DB_INTERNAL_INIT_ZERO};
    BooleanOccurrences sources;
    const struct directory *expanded = nullptr;

    NamedCuts() = default;
    NamedCuts(const NamedCuts &) = delete;
    NamedCuts &operator=(const NamedCuts &) = delete;

    ~NamedCuts()
    {
	for (auto &part : parts)
	    if (part.idb_ptr)
		rt_db_free_internal(&part);
    }

    const union tree *join(const union tree *first, const union tree *second, const db_i *dbip,
	std::list<union tree> &path, const BooleanConversionState &state)
    {
	const union tree *members[2] = {};
	for (int i : {0, 1}) {
	    const auto *leaf = i ? second : first;
	    auto &part = parts[i];
	    const auto *dp = untransformed_leaf(part, leaf, dbip, DB5_MINORTYPE_BRLCAD_COMBINATION);
	    if (!dp || part.idb_type != ID_COMBINATION || !part.idb_ptr)
		continue;
	    if (state.active_combinations.count(dp))
		return nullptr;
	    const auto *comb = static_cast<const rt_comb_internal *>(part.idb_ptr);
	    members[i] = comb->tree;
	    if (state.occurrences) {
		const auto found = state.occurrences->find(leaf);
		if (found != state.occurrences->end())
		    index_boolean_occurrences(sources, comb->tree, found->second.path + "/c",
			found->second.transform);
	    }

	    // (A - B) union B = A union B also across a combination
	    // boundary. Keep the placement and source of the outer B.
	    const auto *tool = i ? first : second;
	    const auto *uncut = without_matching_cut(comb->tree, tool, OP_UNION, path);
	    if (!uncut)
		continue;
	    if (state.occurrences) {
		const auto found = state.occurrences->find(tool);
		if (found != state.occurrences->end())
		    sources.insert(*found);
	    }
	    expanded = dp;
	    path.emplace_back();
	    borrow_binary_operands(path.back(), OP_UNION, i ? tool : uncut, i ? uncut : tool);
	    return &path.back();
	}

	if (!members[0] || !members[1])
	    return nullptr;
	std::vector<const union tree *> groups;
	for (const auto *member : members) {
	    std::vector<const union tree *> terms;
	    if (!collect_union_terms(member, terms) || terms.size() < 2)
		return nullptr;
	    const auto *group = factor_common_tools(terms, dbip, path, true);
	    if (!group)
		return nullptr;
	    groups.push_back(group);
	}
	return factor_common_tools(groups, dbip, path, true);
    }
};


static bool
read_arb_vertices(rt_arb_internal &shape, const union tree *leaf, const db_i *dbip)
{
    struct rt_db_internal internal;
    if (!untransformed_leaf(internal, leaf, dbip, DB5_MINORTYPE_BRLCAD_ARB8))
	return false;
    const auto *arb = static_cast<const rt_arb_internal *>(internal.idb_ptr);
    const bool valid = internal.idb_type == ID_ARB8 && arb &&
	arb->magic == RT_ARB_INTERNAL_MAGIC;
    if (valid)
	shape = *arb;
    rt_db_free_internal(&internal);
    return valid;
}


static bool
read_validated_arb(rt_arb_internal &shape, const union tree *leaf,
    const struct db_i *dbip, const struct bn_tol *tol)
{
    return read_arb_vertices(shape, leaf, dbip) && !rt_arb_validate(NULL, &shape, tol, NULL);
}


// Use vertex extrema only for validated ARBs in the same frame. A
// repair can move a vertex and a general primitive bounding routine
// need not be accurate enough to certify exact contact.
static bool
validated_arb_bounds(ON_BoundingBox &bounds, const union tree *leaf,
    const struct db_i *dbip, const struct bn_tol *tol, rt_arb_internal *shape = nullptr)
{
    rt_arb_internal arb;
    if (!read_validated_arb(arb, leaf, dbip, tol))
	return false;
    if (shape)
	*shape = arb;
    for (const auto &vertex : arb.pt)
	bounds.Set(ON_3dPoint(vertex), true);
    return finite_bounding_box(bounds);
}


static bool
bounds_overlap_in_volume(const ON_BoundingBox &b, const ON_BoundingBox &c)
{
    for (int axis = X; axis <= Z; ++axis) {
	if (b.m_max[axis] <= c.m_min[axis] || c.m_max[axis] <= b.m_min[axis])
	    return false;
    }
    return true;
}


// Joining curved members first can split a wall where another member
// meets it flush. Several short sections then compete for the same
// edge. On a missing mate, try assembling the largest planar body and
// its flush members first. Bounds only suggest an association. Every
// operand still goes through the ordinary Boolean evaluation.
static const union tree *
supported_union(const std::vector<const union tree *> &terms,
    const struct db_i *dbip, const bn_tol *tol, std::list<union tree> &path)
{
    struct Part {
	const union tree *member;
	ON_BoundingBox box;
    };
    PolyhedralCombinations combinations;
    std::set<const struct directory *> active;
    std::vector<Part> planar;
    std::vector<const union tree *> curved;
    for (const auto *term : terms) {
	if (!polyhedral_expression(term, dbip, &combinations)) {
	    curved.push_back(term);
	    continue;
	}
	ON_BoundingBox box;
	if (loose_subtree_bounds(box, term, dbip, tol, active) != LOOSE_SUBTREE_BOUNDS_AVAILABLE)
	    return nullptr;
	planar.push_back({term, box});
    }
    if (curved.empty() || planar.size() < 2)
	return nullptr;

    const auto base = std::max_element(planar.begin(), planar.end(), [](const Part &a, const Part &b) {
	return a.box.Volume() < b.box.Volume();
    });
    const auto flush = [&](const ON_BoundingBox &box) {
	if (!bounds_overlap_in_volume(box, base->box))
	    return false;
	for (int axis = X; axis <= Z; ++axis) {
	    if (EQUAL(box.m_min[axis], base->box.m_min[axis]) ||
		EQUAL(box.m_max[axis], base->box.m_max[axis]))
		return true;
	}
	return false;
    };
    std::vector<const union tree *> aligned, attachments;
    for (auto part = planar.begin(); part != planar.end(); ++part) {
	if (part != base)
	    (flush(part->box) ? aligned : attachments).push_back(part->member);
    }
    if (aligned.empty())
	return nullptr;

    // Keep the order of curved members. Attach the remaining planar
    // parts together so they intersect the finished boundary only once.
    const auto join = [&](const union tree *left, const union tree *right) {
	path.emplace_back();
	borrow_binary_operands(path.back(), OP_UNION, left, right);
	return &path.back();
    };
    const union tree *result = join(base->member, join_union_terms(aligned, path));
    for (const auto *member : curved)
	result = join(member, result);
    if (!attachments.empty())
	result = join(result, join_union_terms(attachments, path));
    return result;
}


// (A - B) intersect C = A intersect C when B and C have disjoint
// interiors. A common supporting plane has no volume in regularized
// CSG. Do not pad either side or discard a small positive overlap.
static bool
cut_outside_intersection(const union tree *cut, const union tree *clip,
    const struct db_i *dbip, const struct bn_tol *tol)
{
    if (cut->tr_op != OP_SUBTRACT || !cut->tr_b.tb_left || clip->tr_op != OP_DB_LEAF)
	return false;
    ON_BoundingBox b, c;
    if (!validated_arb_bounds(b, cut->tr_b.tb_right, dbip, tol) ||
	!validated_arb_bounds(c, clip, dbip, tol))
	return false;
    return !bounds_overlap_in_volume(b, c);
}


static bool
read_tgc(struct rt_tgc_internal &shape, const union tree *leaf,
    const struct db_i *dbip, const bn_tol *tol = nullptr, ON_BoundingBox *bounds = nullptr)
{
    struct rt_db_internal internal;
    if (!untransformed_leaf(internal, leaf, dbip, DB5_MINORTYPE_BRLCAD_TGC))
	return false;
    const auto *tgc = static_cast<const rt_tgc_internal *>(internal.idb_ptr);
    bool valid = internal.idb_type == ID_TGC && tgc && tgc->magic == RT_TGC_INTERNAL_MAGIC;
    if (valid && tol) {
	struct bu_vls diagnostic = BU_VLS_INIT_ZERO;
	valid = internal.idb_meth && internal.idb_meth->ft_validate &&
	    !internal.idb_meth->ft_validate(&diagnostic, &internal, tol);
	bu_vls_free(&diagnostic);
    }
    if (valid && bounds)
	valid = primitive_bounds(*bounds, internal, tol);
    if (valid)
	shape = *tgc;
    rt_db_free_internal(&internal);
    return valid;
}


// Both section arrangement and comparing cutter extents require
// pairwise tests. Limit the input size before doing any database I/O.
static constexpr size_t BREP_MAX_PAIRWISE_PROFILES = 64;


// Differences and intersections stay inside the left operand.
static const union tree *
enclosing_operand(const union tree *node)
{
    while (node && (node->tr_op == OP_SUBTRACT || node->tr_op == OP_INTERSECT))
	node = node->tr_b.tb_left;
    return node;
}


// A cutter box may overlap the box of a tilted member while
// remaining outside one of its supporting planes. Test the corner
// closest to the interior against the planes used by ray prep.
static bool
cutter_box_outside_arb(const ON_BoundingBox &tool, const union tree *leaf,
    const db_i *dbip, const bn_tol *tol)
{
    rt_arb_internal body;
    plane_t planes[6];
    if (!read_validated_arb(body, leaf, dbip, tol) ||
	!_rt_arb8_brep_planes(planes, &body, tol))
	return false;
    for (const auto &plane : planes) {
	point_t nearest;
	int components = 0;
	for (int i = X; i <= Z; ++i) {
	    nearest[i] = plane[i] < 0.0 ? tool.m_max[i] : tool.m_min[i];
	    if (!ZERO(plane[i]))
		++components;
	}
	// An axis-aligned face can be tangent to the bore. Require
	// positive clearance for a dot product with cancelling terms.
	const double distance = DIST_PNT_PLANE(nearest, plane);
	if (distance > tol->dist || (components == 1 && distance >= 0.0))
	    return true;
    }
    return false;
}


// Split at the midpoint so the two operands have comparable numbers
// of members even when the group size is not a power of two.
static const union tree *
join_planar_halves(const union tree *const *terms, size_t count, std::list<union tree> &path)
{
    if (count == 1)
	return terms[0];
    const size_t left = (count + 1) / 2;
    const auto *first = join_planar_halves(terms, left, path);
    const auto *second = join_planar_halves(terms + left, count - left, path);
    path.emplace_back();
    borrow_binary_operands(path.back(), OP_UNION, first, second);
    return &path.back();
}


// A curved attachment between two planar subassemblies can split the
// very rims needed to join them. Give the planar members a common
// subdivision, then attach them to the first curved body and preserve
// the order of the other attachments. Only regroup independent named
// parts. Primitive and clipped expressions have their own cut orders.
static const union tree *
group_named_planes(const std::vector<const union tree *> &terms,
    const db_i *dbip, std::list<union tree> &path, const union tree *&group)
{
    // At least two planar parts separated by a curved one.
    if (terms.size() < 3)
	return nullptr;
    for (const auto *term : terms) {
	if (term->tr_op != OP_DB_LEAF || !term->tr_l.tl_name)
	    return nullptr;
	const auto *dp = db_lookup(dbip, term->tr_l.tl_name, LOOKUP_QUIET);
	if (!dp || dp->d_major_type != DB5_MAJORTYPE_BRLCAD ||
	    dp->d_minor_type != DB5_MINORTYPE_BRLCAD_COMBINATION)
	    return nullptr;
    }

    PolyhedralCombinations catalog;
    std::vector<const union tree *> planes, curved;
    bool interrupted = false;
    size_t previous = 0;
    for (size_t i = 0; i < terms.size(); ++i) {
	if (polyhedral_expression(terms[i], dbip, &catalog)) {
	    interrupted |= !planes.empty() && i != previous + 1;
	    previous = i;
	    planes.push_back(terms[i]);
	} else {
	    curved.push_back(terms[i]);
	}
    }
    if (!interrupted)
	return nullptr;

    // With just one curved member, keep it out of every intermediate
    // union. Pair adjacent planar members in the same rounds used for
    // an independent assembly so the final cut sees the complete rim.
    if (curved.size() == 1) {
	group = balanced_union(planes, path);
	return join_union_terms({group, curved.front()}, path);
    }

    group = join_planar_halves(planes.data(), planes.size(), path);
    const auto *body = join_union_terms({curved.front(), group}, path);
    const auto *attachments = join_planar_halves(curved.data() + 1, curved.size() - 1, path);
    return join_union_terms({body, attachments}, path);
}


using CutterList = std::vector<const union tree *>;


// If every stock piece is clipped by the same set of masks, their
// union is (union of stock) intersect (union of masks). Form each
// wall once, before attaching repeated uncut members. A cut on the
// whole assembly also absorbs the same cut on an individual term.
static const union tree *
factor_shared_clips(const union tree *root, std::list<union tree> &path, SharedClips &clips)
{
    if (root->tr_op != OP_SUBTRACT || !root->tr_b.tb_left ||
	root->tr_b.tb_left->tr_op != OP_UNION || !root->tr_b.tb_right)
	return root;

    CutterList terms, stock, members;
    if (!collect_union_terms(root->tr_b.tb_left, terms) || terms.size() > BREP_MAX_PAIRWISE_PROFILES)
	return root;

    std::vector<CutterList> masks;
    bool repeated_member = false;
    const auto intern = [](CutterList &items, const union tree *item) {
	for (size_t i = 0; i < items.size(); ++i)
	    if (trees_identical(items[i], item))
		return i;
	items.push_back(item);
	return items.size() - 1;
    };
    for (const auto *term : terms) {
	if (term->tr_op == OP_SUBTRACT && trees_identical(term->tr_b.tb_right, root->tr_b.tb_right))
	    term = term->tr_b.tb_left;
	if (!term)
	    return root;
	if (term->tr_op == OP_DB_LEAF) {
	    const size_t count = members.size();
	    if (intern(members, term) < count)
		repeated_member = true;
	    continue;
	}
	if (term->tr_op != OP_INTERSECT || !term->tr_b.tb_left || !term->tr_b.tb_right ||
	    term->tr_b.tb_left->tr_op != OP_DB_LEAF || term->tr_b.tb_right->tr_op != OP_DB_LEAF)
	    return root;

	const size_t i = intern(stock, term->tr_b.tb_left);
	if (i == masks.size())
	    masks.emplace_back();
	intern(masks[i], term->tr_b.tb_right);
    }
    if (!repeated_member || stock.size() < 2 || masks.front().size() < 2)
	return root;
    // A missing or differently transformed clip would add material.
    const auto &common = masks.front();
    for (const auto &row : masks)
	if (!std::equal(row.begin(), row.end(), common.begin(), common.end(), trees_identical))
	    return root;

    clips.stock = join_union_terms(stock, path);
    clips.reference = common.front();
    const auto *mask = join_union_terms(common, path);
    const auto *inserts = join_union_terms(members, path);
    path.emplace_back();
    borrow_binary_operands(path.back(), OP_INTERSECT, clips.stock, mask);
    clips.joint = join_union_terms({&path.back(), inserts}, path);
    path.emplace_back();
    borrow_binary_operands(path.back(), OP_SUBTRACT, clips.joint, root->tr_b.tb_right);
    return &path.back();
}


// A shared bore can be buried under different private pockets.
// Keep each pocket on its own member, in its original order. Join
// the planar parts before cutting the bore through the assembly.
static const union tree *
factor_buried_bore(std::vector<const union tree *> &terms, std::vector<CutterList> &cuts,
    const std::vector<const union tree *> &uncut, const db_i *dbip,
    const bn_tol *tol, std::list<union tree> &path)
{
    const union tree *bore = nullptr;
    for (size_t i = 0; i < terms.size(); ++i) {
	auto &local = cuts[i];
	if (local.empty())
	    continue;
	// Each list ends with its innermost curved cutter.
	if (bore && !trees_identical(bore, local.back()))
	    return nullptr;
	bore = local.back();
	local.pop_back();
	for (const auto *cut : local) {
	    if (!polyhedral_expression(cut, dbip))
		return nullptr;
	}
	terms[i] = apply_cuts(terms[i], local, path);
    }
    ON_BoundingBox bounds;
    rt_tgc_internal cutter;
    if (!read_tgc(cutter, bore, dbip, tol, &bounds))
	return nullptr;
    for (const auto *part : uncut) {
	if (!cutter_box_outside_arb(bounds, part, dbip, tol))
	    return nullptr;
    }
    return apply_cuts(join_planar_halves(terms.data(), terms.size(), path), {bore}, path);
}


// If a repeated set of cutters misses every uncut term, the cuts can
// follow the whole union. This keeps the common planar subdivision
// available until all the pieces have been joined.
static const union tree *
factor_disjoint_cuts(std::vector<const union tree *> terms, const db_i *dbip,
    const bn_tol *tol, std::list<union tree> &path)
{
    if (!tol || terms.size() < 3 || terms.size() > BREP_MAX_PAIRWISE_PROFILES)
	return nullptr;

    std::vector<CutterList> cuts(terms.size());
    std::vector<const union tree *> uncut;
    CutterList tools;
    bool identical = true;
    for (size_t i = 0; i < terms.size(); ++i) {
	auto &term = terms[i];
	if (polyhedral_expression(term, dbip)) {
	    uncut.push_back(enclosing_operand(term));
	    continue;
	}
	// Only peel the left spine through the innermost curved
	// cutter. Locate it in one walk so a long chain of pockets
	// does not need a full subtree check after each subtraction.
	size_t count = 0;
	for (auto *node = term; node && node->tr_op == OP_SUBTRACT; node = node->tr_b.tb_left) {
	    const auto *tool = node->tr_b.tb_right;
	    if (!tool)
		return nullptr;
	    cuts[i].push_back(tool);
	    if (!polyhedral_expression(tool, dbip)) {
		count = cuts[i].size();
		term = node->tr_b.tb_left;
	    }
	}
	if (!count || !polyhedral_expression(term, dbip))
	    return nullptr;
	cuts[i].resize(count);
	if (tools.empty())
	    tools = cuts[i];
	else if (!std::equal(tools.begin(), tools.end(), cuts[i].begin(), cuts[i].end(), trees_identical))
	    identical = false;
    }
    if (uncut.empty() || terms.size() - uncut.size() < 2)
	return nullptr;
    if (!identical)
	return factor_buried_bore(terms, cuts, uncut, dbip, tol, path);

    // Reject instances requiring repair or a change of coordinate
    // system before relying on their vertex extrema.
    ON_BoundingBox untouched;
    for (auto term : uncut) {
	ON_BoundingBox bounds;
	if (!validated_arb_bounds(bounds, term, dbip, tol))
	    return nullptr;
	untouched.Union(bounds);
    }
    for (auto tool : tools) {
	ON_BoundingBox bounds;
	rt_tgc_internal tgc;
	if (!validated_arb_bounds(bounds, tool, dbip, tol) &&
	    !read_tgc(tgc, tool, dbip, tol, &bounds))
	    return nullptr;
	if (!bounding_boxes_separated(bounds, untouched, boolean_regularization_tolerance(*tol)))
	    return nullptr;
    }
    // cut_joined_terms applies the tools in reverse. Preserve the
    // relative order of the planar cuts and finish with curved cuts.
    std::stable_partition(tools.begin(), tools.end(), [dbip](const union tree *tool) {
	return !polyhedral_expression(tool, dbip);
    });
    return cut_joined_terms(terms, tools, path);
}


static bool
collect_clipped_leaves(const union tree *node, const union tree *clip,
    std::vector<const union tree *> &leaves)
{
    if (!node || leaves.size() >= BREP_MAX_PAIRWISE_PROFILES)
	return false;
    if (node->tr_op == OP_UNION)
	return collect_clipped_leaves(node->tr_b.tb_left, clip, leaves) &&
	    collect_clipped_leaves(node->tr_b.tb_right, clip, leaves);
    if (node->tr_op != OP_INTERSECT)
	return false;
    const union tree *a = node->tr_b.tb_left, *b = node->tr_b.tb_right;
    if (!a || !b || a->tr_op != OP_DB_LEAF || b->tr_op != OP_DB_LEAF)
	return false;
    if (trees_identical(b, clip))
	leaves.push_back(a);
    else if (trees_identical(a, clip))
	leaves.push_back(b);
    else
	return false;
    return true;
}


// (A & C) | (B & C) = (A | B) & C. Retain the shared clip as a
// pair of planes only when they cut through every generator in the
// section. All other trees go through the ordinary binary evaluator.
static bool
clipped_union(ON_Brep &result, const union tree *node, const db_i *dbip,
    const bn_tol *tol, double model_expansion)
{
    const union tree *first = node;
    for (size_t depth = 0; first && first->tr_op == OP_UNION; ++depth) {
	if (depth >= BREP_MAX_PAIRWISE_PROFILES)
	    return false;
	first = first->tr_b.tb_left;
    }
    if (!first || first->tr_op != OP_INTERSECT || !first->tr_b.tb_left ||
	!first->tr_b.tb_right || first->tr_b.tb_left->tr_op != OP_DB_LEAF ||
	first->tr_b.tb_right->tr_op != OP_DB_LEAF)
	return false;
    const union tree *clip = first->tr_b.tb_right;
    std::vector<const union tree *> leaves;
    if (!collect_clipped_leaves(node, clip, leaves)) {
	clip = first->tr_b.tb_left;
	leaves.clear();
	if (!collect_clipped_leaves(node, clip, leaves))
	    return false;
    }

    rt_arb_internal arb;
    plane_t planes[6];
    if (!read_validated_arb(arb, clip, dbip, tol) ||
	!_rt_arb8_brep_planes(planes, &arb, tol))
	return false;
    std::vector<rt_tgc_internal> cylinders;
    std::vector<rt_arb_internal> prisms;
    for (const auto *leaf : leaves) {
	rt_tgc_internal tgc;
	if (read_tgc(tgc, leaf, dbip, tol))
	    cylinders.push_back(tgc);
	else if (read_validated_arb(arb, leaf, dbip, tol))
	    prisms.push_back(arb);
	else
	    return false;
    }
    return _rt_brep_clipped_union(result, planes, cylinders.data(), cylinders.size(),
	prisms.data(), prisms.size(), tol->dist / std::max(1.0, model_expansion));
}


// For an extrusion with section A cos(t) + B sin(t), the support
// radius in direction n is hypot(n.A, n.B). Require both the raw
// end vectors and their orthonormalized B-Rep versions to be within
// one modelling tolerance of the same extrusion.
struct ExtrusionBounds {
    ON_3dVector v, h, a, b;
    double margin = 0.0;

    bool read(const union tree *leaf, const db_i *dbip, double distance)
    {
	rt_tgc_internal tgc;
	return read_tgc(tgc, leaf, dbip) && set(tgc, distance);
    }

    bool set(const rt_tgc_internal &tgc, double distance)
    {
	v = ON_3dVector(tgc.v);
	h = ON_3dVector(tgc.h);
	a = ON_3dVector(tgc.a);
	b = ON_3dVector(tgc.b);
	margin = distance;
	const auto aligned = [&](ON_3dVector x, ON_3dVector y) {
	    const ON_Plane plane(ON_3dPoint::Origin, x, y);
	    return plane.IsValid() && (a - x).Length() + (b - y).Length() <= margin &&
		(a - x.Length() * plane.xaxis).Length() +
		(b - y.Length() * plane.yaxis).Length() <= margin;
	};
	return v.IsValid() && h.IsValid() && aligned(a, b) &&
	    aligned(ON_3dVector(tgc.c), ON_3dVector(tgc.d));
    }

    double support(const ON_3dVector &origin, const ON_3dVector &n) const
    {
	return (v - origin) * n + std::max(0.0, h * n) +
	    std::hypot(a * n, b * n) + margin * n.Length();
    }

    // Bound the plate along the sleeve axis and the bore across it.
    // In sleeve coordinates the section is the unit disk, even for
    // an oblique extrusion. A box around the bore would reject a
    // concentric circle filling more than half that disk's area.
    bool encloses_cut(const ON_BoundingBox &plate, const ExtrusionBounds &bore) const
    {
	const auto normal = ON_CrossProduct(a, b);
	const double det = normal * h;
	if (!(std::fabs(det) > margin * normal.Length()))
	    return false;
	const auto n = normal / det;
	const double guard = margin * n.Length();
	const auto mid = ON_3dVector(plate.Center()) - v;
	const auto diagonal = plate.Diagonal();
	const double half = 0.5 * (std::fabs(diagonal.x * n.x) +
	    std::fabs(diagonal.y * n.y) + std::fabs(diagonal.z * n.z));
	if (!(mid * n > half + guard && mid * n < 1.0 - half - guard))
	    return false;

	const auto u = ON_CrossProduct(b, h) / det;
	const auto w = ON_CrossProduct(h, a) / det;
	const auto radius = [&](const ON_3dVector &p) { return std::hypot(p * u, p * w); };
	const auto delta = bore.v - v;
	const double center = std::max(radius(delta), radius(delta + bore.h));
	// The largest absolute row sum bounds the largest eigenvalue
	// of the projected section's Gram matrix.
	const ON_2dVector x(bore.a * u, bore.a * w), y(bore.b * u, bore.b * w);
	const double extent = std::sqrt(std::max(x * x, y * y) + std::fabs(x * y));
	return center + extent + (margin + bore.margin) * std::hypot(u.Length(), w.Length()) < 1.0;
    }

    // Prove connector intersect bore is strictly inside this sleeve.
    // In the basis (a,b,h) the sleeve is a unit disk times [0,1].
    // Allow the full endpoint uncertainty on each supporting plane.
    bool encloses_cut(const ExtrusionBounds &connector, const ExtrusionBounds &bore) const
    {
	ON_3dVector n = ON_CrossProduct(a, b);
	const double det = n * h;
	if (!(fabs(det) > margin * n.Length()))
	    return false;
	n /= det;
	const auto transverse = [&](const ON_3dVector &axis) {
	    return std::max(bore.support(v, axis), bore.support(v, -axis)) +
		margin * axis.Length();
	};
	if (!(std::hypot(transverse(ON_CrossProduct(b, h) / det),
		transverse(ON_CrossProduct(h, a) / det)) < 1.0))
	    return false;

	// The far end of a long connector can extend beyond either cap.
	// Split n into directions perpendicular to the two axes. For a
	// point in both solids each term is bounded by its own support.
	const ON_3dVector across = ON_CrossProduct(bore.h, ON_CrossProduct(connector.h, bore.h));
	const double extent = across * connector.h;
	if (!(extent > margin * across.Length()))
	    return false;
	const ON_3dVector along = across * ((n * connector.h) / extent);
	const auto axial = [&](double sign) {
	    return connector.support(v, sign * (n - along)) + bore.support(v, sign * along);
	};
	const double guard = margin * n.Length();
	return axial(-1.0) < -guard && axial(1.0) < 1.0 - guard;
    }
};


// (A - B) union (E - A) = (A union E) - B when E intersect B is
// inside A. Apply the identity across a row of sleeves only if each
// bore also misses all other sleeves. This avoids computing a curved
// intersection on E and then trying to retrace it on A.
template <typename Connector>
static const union tree *
bore_sleeves(const union tree *base, const CutterList &pieces, const Connector &connector,
    const db_i *dbip, double margin, std::list<union tree> &path)
{
    std::vector<ExtrusionBounds> sleeves(pieces.size()), bores(pieces.size());
    for (size_t i = 0; i < pieces.size(); ++i) {
	if (!sleeves[i].read(pieces[i]->tr_b.tb_left, dbip, margin) ||
	    !bores[i].read(pieces[i]->tr_b.tb_right, dbip, margin) ||
	    !sleeves[i].encloses_cut(connector, bores[i]))
	    return nullptr;
    }
    for (size_t i = 0; i < pieces.size(); ++i) {
	for (size_t j = 0; j < pieces.size(); ++j) {
	    if (i == j)
		continue;
	    const ON_3dVector axis = sleeves[j].v - bores[i].v;
	    if (!(bores[i].support(bores[i].v, axis) + sleeves[j].support(bores[i].v, -axis) < 0.0))
		return nullptr;
	}
    }

    for (const int op : {OP_UNION, OP_SUBTRACT}) {
	for (const union tree *piece : pieces) {
	    path.emplace_back();
	    const union tree *operand = op == OP_UNION ? piece->tr_b.tb_left : piece->tr_b.tb_right;
	    borrow_binary_operands(path.back(), op, base, operand);
	    base = &path.back();
	}
    }
    return base;
}


static bool
join_before_boring(const union tree *shells, const union tree *link,
    const db_i *dbip, const bn_tol *tol, union tree &result, std::list<union tree> &path)
{
    if (!tol || !std::isfinite(tol->dist) || !(tol->dist > 0.0) || link->tr_op != OP_SUBTRACT ||
	(shells->tr_op != OP_SUBTRACT && shells->tr_op != OP_UNION))
	return false;
    std::vector<const union tree *> tools;
    const union tree *base = link;
    while (base && base->tr_op == OP_SUBTRACT) {
	tools.push_back(base->tr_b.tb_right);
	base = base->tr_b.tb_left;
    }
    if (!base || base->tr_op != OP_DB_LEAF)
	return false;

    std::vector<const union tree *> pieces;
    while (shells && shells->tr_op == OP_UNION && pieces.size() < tools.size()) {
	pieces.push_back(shells->tr_b.tb_right);
	shells = shells->tr_b.tb_left;
    }
    pieces.push_back(shells);
    if (pieces.size() != tools.size())
	return false;
    std::reverse(pieces.begin(), pieces.end());
    for (const union tree *piece : pieces) {
	if (!piece || piece->tr_op != OP_SUBTRACT || !take_cutter(tools, piece->tr_b.tb_left))
	    return false;
    }

    ExtrusionBounds connector;
    if (!connector.read(base, dbip, tol->dist))
	return false;
    const auto *joined = bore_sleeves(base, pieces, connector, dbip, tol->dist, path);
    if (!joined)
	return false;
    result = *joined;
    return true;
}


// A plate can be cut around several sleeves while neighboring
// members already carry the bores. Cut the common pockets before
// attaching the sleeves. Even a pocket intersecting a sleeve must
// remove material only from the members that specified the cut.
static const union tree *
join_bored_plate(const CutterList &terms, const db_i *dbip, const bn_tol *tol,
    std::list<union tree> &path)
{
    if (!tol || terms.size() < 2 || terms.size() > BREP_MAX_PAIRWISE_PROFILES ||
	std::any_of(terms.begin(), terms.end(), [](const auto *t) { return t->tr_op != OP_SUBTRACT; }))
	return nullptr;

    for (const auto *term : terms) {
	LeafDifference plate(term);
	if (plate.tools.empty() || plate.tools.size() > BREP_MAX_PAIRWISE_PROFILES)
	    continue;

	CutterList members, sleeves, shared;
	for (const auto *part : terms) {
	    if (part == term)
		continue;
	    if (take_cutter(plate.tools, part->tr_b.tb_left)) {
		sleeves.push_back(part);
		shared.push_back(part->tr_b.tb_right);
	    } else {
		members.push_back(part);
	    }
	}
	if (sleeves.empty())
	    continue;

	ON_BoundingBox bounds;
	if (!validated_arb_bounds(bounds, plate.base, dbip, tol))
	    continue;

	shared.insert(shared.end(), plate.tools.begin(), plate.tools.end());
	bool reordered = false;
	for (auto &member : members) {
	    member = LeafDifference(member).without(shared, path, reordered);
	    if (!member)
		return nullptr;
	}
	members.push_back(plate.base);
	const auto *base = cut_joined_terms(members, plate.tools, path);
	// The plate may sit less than one modeling tolerance inside
	// the sleeve caps. Accept only extrusions whose raw and mapped
	// end sections agree to the precision of these coordinates.
	return bore_sleeves(base, sleeves, bounds, dbip,
	    boolean_coordinate_roundoff_tolerance(bounds), path);
    }
    return nullptr;
}


enum class CutOrder { GroupPlanes, ShellFirst, Retry, Exchange };


struct SubtractionCut {
    const union tree *operand;
    double overlap;
};


static bool
reverse_tapered_profile(const rt_tgc_internal &shape)
{
    // A translated profile already has parallel rulings. Preserve its
    // parameterization, particularly at grazing cuts through cylinders.
    if (VEQUAL(shape.a, shape.c) && VEQUAL(shape.b, shape.d))
	return false;
    vect_t normal;
    VCROSS(normal, shape.a, shape.b);
    return VDOT(normal, shape.h) > 0.0;
}


// Form a hollow TGC while both rims are still complete. Matching end
// centers and smaller radii only suggest an order. Retain every cutter
// and preserve the relative order of the other cuts.
static bool
shell_cut_first(std::vector<SubtractionCut> &cuts, const union tree *base,
    const struct db_i *dbip, const struct bn_tol *tol)
{
    rt_tgc_internal body;
    if (cuts.size() < 2 || !read_tgc(body, base, dbip, tol))
	return false;

    for (auto it = cuts.rbegin(); it != cuts.rend(); ++it) {
	rt_tgc_internal tool;
	if (!read_tgc(tool, it->operand, dbip, tol) ||
	    !VEQUAL(body.v, tool.v) || !VEQUAL(body.h, tool.h) ||
	    MAGSQ(tool.a) >= MAGSQ(body.a) || MAGSQ(tool.b) >= MAGSQ(body.b) ||
	    MAGSQ(tool.c) >= MAGSQ(body.c) || MAGSQ(tool.d) >= MAGSQ(body.d))
	    continue;
	if (it == cuts.rbegin())
	    return reverse_tapered_profile(body) || reverse_tapered_profile(tool);
	std::rotate(cuts.rbegin(), it, it + 1);
	return true;
    }
    return false;
}


// A shallow cut followed by a deeper one can force the same side
// planes to intersect a thin wall twice. Exchange the two cuts when
// their bounds differ at just one end. Matching bounds do not prove
// containment of the solids, so both cuts must still be evaluated.
static bool
deeper_cuts_first(std::vector<SubtractionCut> &planar, const struct db_i *dbip,
    const struct bn_tol *tol)
{
    if (planar.size() < 2 || planar.size() > BREP_MAX_PAIRWISE_PROFILES)
	return false;
    std::vector<ON_BoundingBox> bounds(planar.size());
    bool changed = false;
    for (size_t i = 0; i < planar.size(); ++i) {
	if (!validated_arb_bounds(bounds[i], planar[i].operand, dbip, tol))
	    return false;
	// The left spine stores the later cutters at lower indices.
	for (size_t j = 0; j < i; ++j) {
	    if (!bounds[j].Includes(bounds[i], true))
		continue;
	    int differences = 0;
	    for (int axis = X; axis <= Z; ++axis) {
		if (!EQUAL(bounds[i].m_min[axis], bounds[j].m_min[axis]))
		    ++differences;
		if (!EQUAL(bounds[i].m_max[axis], bounds[j].m_max[axis]))
		    ++differences;
	    }
	    if (differences == 1) {
		std::swap(planar[i], planar[j]);
		std::swap(bounds[i], bounds[j]);
		changed = true;
	    }
	}
    }
    return changed;
}


static bool
arb8_predicates_supported(rt_arb_internal &arb, const struct bn_tol *tol)
{
    // Use the same vertex equivalence as ARB conversion. Distinct stored
    // coordinates need not produce eight distinct vertices.
    int type, unique[RT_ARB_EDIT_MAX_VERTICES], duplicates[11]; // rt_arb_get_cgtype layout
    if (!rt_arb_get_cgtype(&type, &arb, tol, unique, duplicates) || type != ARB8)
	return false;

    // Leave a quarter of the exponent range for rounding residuals
    // and carries in the products of three coordinate differences.
    constexpr int limit = std::numeric_limits<fastf_t>::max_exponent / 4;
    for (const auto &corner : arb.pt) {
	for (const auto coordinate : corner) {
	    int exponent;
	    std::frexp(coordinate, &exponent);
	    if (std::abs(exponent) > limit)
		return false;
	}
    }
    return true;
}


static const auto &
arb8_face_indices()
{
    static constexpr int faces[][RT_ARB_EDIT_MAX_FACES * RT_ARB_EDIT_MAX_FACE_VERTICES] =
	rt_arb_faces;
    return faces[ARB8 - ARB4];
}


// A model-space tolerance is too large for a containment decision.
// Each supporting plane of a true ARB8 contains four vertices and has
// all four other vertices strictly on one side. Reject warped faces
// on either solid since conversion may reconstruct their corners.
static bool
arb8_supports(const rt_arb_internal &arb, const rt_arb_internal *inner = nullptr)
{
    const auto &indices = arb8_face_indices();
    for (size_t i = 0; i < std::size(indices); i += RT_ARB_EDIT_MAX_FACE_VERTICES) {
	const int *face = indices + i;
	const auto side = [&](const point_t point) {
	    return bg_orient3d(arb.pt[face[0]], arb.pt[face[1]], arb.pt[face[2]], point);
	};
	if (side(arb.pt[face[3]]))
	    return false;
	// The four nonincident vertices must give the same nonzero sign.
	int orientation = 0;
	for (const auto &corner : arb.pt)
	    orientation += side(corner);
	if (std::abs(orientation) != RT_ARB_EDIT_MAX_VERTICES - RT_ARB_EDIT_MAX_FACE_VERTICES)
	    return false;
	if (inner) {
	    for (const auto &corner : inner->pt)
		if (side(corner) * orientation < 0)
		    return false;
	}
    }
    return true;
}


// In a chain of differences the union of the cutters determines the
// material removed. A cut covered by another can introduce narrow
// faces that have no place in the result. Keep the original order and
// do not look through a compound cutter or a different operation.
static const union tree *
without_covered_cuts(const union tree *node, const struct db_i *dbip,
    const struct bn_tol *tol, std::list<union tree> &path)
{
    struct Cut {
	const union tree *operand = nullptr;
	ON_BoundingBox bounds;
	rt_arb_internal arb;
    };
    std::vector<Cut> cuts;
    while (node && node->tr_op == OP_SUBTRACT) {
	if (!node->tr_b.tb_right || cuts.size() == BREP_MAX_PAIRWISE_PROFILES)
	    return nullptr;
	cuts.emplace_back().operand = node->tr_b.tb_right;
	node = node->tr_b.tb_left;
    }
    if (!node || cuts.size() < 2 || !tol)
	return nullptr;

    for (auto &cut : cuts)
	if (!validated_arb_bounds(cut.bounds, cut.operand, dbip, tol, &cut.arb) ||
	    !arb8_predicates_supported(cut.arb, tol))
	    cut.bounds.Destroy();

    std::vector<const union tree *> retained;
    for (auto &cut : cuts) {
	for (const auto &cover : cuts) {
	    if (&cut == &cover || !cover.operand)
		continue;
	    // The last cut is visited first. Keep the earliest use of
	    // a repeated tool, including its complete leaf transforms.
	    if (trees_identical(cut.operand, cover.operand) ||
		(cut.bounds.IsValid() && cover.bounds.IsValid() &&
		 cover.bounds.Includes(cut.bounds) &&
		 arb8_supports(cover.arb, &cut.arb) && arb8_supports(cut.arb))) {
		cut.operand = nullptr;
		break;
	    }
	}
	if (cut.operand)
	    retained.push_back(cut.operand);
    }
    return retained.size() < cuts.size() ? apply_cuts(node, retained, path) : nullptr;
}


// A recess can share one end of an ARB and inset the opposite
// face by a common displacement. Form that shell before a curved
// cutter fragments the nearly coincident side faces. This test
// only suggests an order. No cutter or vertex is removed.
static bool
arb_shell_first(std::vector<SubtractionCut> &cuts, const union tree *base,
    const struct db_i *dbip, const struct bn_tol *tol)
{
    rt_arb_internal body;
    if (!tol || cuts.size() < 2 || !read_validated_arb(body, base, dbip, tol) ||
	!arb8_predicates_supported(body, tol) || polyhedral_expression(cuts.back().operand, dbip))
	return false;

    const auto &indices = arb8_face_indices();
    // The left spine stores the first cutter last. Skip it since
    // the shell cutter must follow it for the order to change.
    for (auto it = cuts.rbegin() + 1; it != cuts.rend(); ++it) {
	rt_arb_internal tool;
	if (!read_validated_arb(tool, it->operand, dbip, tol) ||
	    !arb8_predicates_supported(tool, tol))
	    continue;
	ON_3dVector delta[RT_ARB_EDIT_MAX_VERTICES];
	int moved = 0;
	for (int i = 0; i < RT_ARB_EDIT_MAX_VERTICES; ++i) {
	    delta[i] = ON_3dPoint(tool.pt[i]) - ON_3dPoint(body.pt[i]);
	    if (delta[i].Length() > tol->dist)
		++moved;
	}
	if (moved != RT_ARB_EDIT_MAX_FACE_VERTICES)
	    continue;
	for (size_t i = 0; i < std::size(indices); i += RT_ARB_EDIT_MAX_FACE_VERTICES) {
	    const int *face = indices + i;
	    const auto translated = [&](int vertex) {
		return delta[vertex].Length() > tol->dist &&
		    (delta[vertex] - delta[face[0]]).Length() <= tol->dist;
	    };
	    if (!std::all_of(face, face + RT_ARB_EDIT_MAX_FACE_VERTICES, translated))
		continue;
	    std::rotate(cuts.rbegin(), it, it + 1);
	    return true;
	}
    }
    return false;
}


// In a chain of differences the union of the cutters determines
// the removed volume. A shell cut must be free to precede planar cuts.
// Only flatten the left spine so every cutter keeps its complete
// expression and leaf transforms.
static const union tree *
ordered_subtractions(const union tree *node, const struct db_i *dbip,
    const struct bn_tol *tol, CutOrder order, std::list<union tree> &path)
{
    std::vector<SubtractionCut> planar, other;
    bool curved_before_planar = false;
    const bool retry = order == CutOrder::Retry || order == CutOrder::Exchange;
    const bool group_planes = order == CutOrder::GroupPlanes || order == CutOrder::Retry;
    while (node && node->tr_op == OP_SUBTRACT) {
	const union tree *cut = node->tr_b.tb_right;
	if (!cut || (retry && cut->tr_op != OP_DB_LEAF))
	    return nullptr;
	if (group_planes && polyhedral_expression(cut, dbip)) {
	    planar.push_back({cut, 0.0});
	} else {
	    // The left spine visits cutters in reverse evaluation order.
	    if (!planar.empty())
		curved_before_planar = true;
	    other.push_back({cut, 0.0});
	}
	node = node->tr_b.tb_left;
    }
    if (!node)
	return nullptr;

    if (order == CutOrder::Exchange && node->tr_op == OP_INTERSECT && other.size() >= 2) {
	// A late cut across a clipped shell may lose the short edge
	// left by its predecessor. Exchange just those two tools so
	// earlier cuts on the shell keep their established order.
	std::swap(other[0], other[1]);
    } else if (node->tr_op != OP_DB_LEAF) {
	return nullptr;
    } else if (order == CutOrder::Exchange) {
	std::reverse(other.begin(), other.end());
    } else if (order == CutOrder::ShellFirst) {
	if (!shell_cut_first(other, node, dbip, tol) && !arb_shell_first(other, node, dbip, tol))
	    return nullptr;
    } else if (order == CutOrder::GroupPlanes) {
	// The base is part of the planar group too. A curved first cut
	// separates it from the planar tools and can leave a narrow
	// strip on the new surface when the next tool hollows the base.
	const bool interrupted = curved_before_planar && polyhedral_expression(node, dbip);
	if (!interrupted && (other.empty() || !deeper_cuts_first(planar, dbip, tol)))
	    return nullptr;
    } else if (planar.empty() && other.size() == 2) {
	// There is only one other order. A long cutter can have the
	// larger bounding box even where a taper removes more material.
	if (trees_identical(other.front().operand, other.back().operand))
	    return nullptr;
	std::swap(other.front(), other.back());
    } else {
	// After a failed cut, try forming broad features such as a shell
	// before cutting details into them. A bounding box estimates how
	// much of the base a cutter can remove. It never replaces a solid.
	if (other.size() < 2)
	    return nullptr;
	std::set<const struct directory *> active;
	ON_BoundingBox base;
	if (loose_subtree_bounds(base, node, dbip, tol, active) != LOOSE_SUBTREE_BOUNDS_AVAILABLE)
	    return nullptr;
	for (auto &cut : other) {
	    ON_BoundingBox bounds, overlap;
	    if (loose_subtree_bounds(bounds, cut.operand, dbip, tol, active) != LOOSE_SUBTREE_BOUNDS_AVAILABLE)
		return nullptr;
	    if (overlap.Intersection(base, bounds))
		cut.overlap = overlap.Volume();
	    if (!std::isfinite(cut.overlap))
		return nullptr;
	}
	const auto larger = [](const SubtractionCut &a, const SubtractionCut &b) {
	    return a.overlap > b.overlap;
	};
	if (std::is_sorted(other.rbegin(), other.rend(), larger))
	    return nullptr;
	std::stable_sort(other.rbegin(), other.rend(), larger);
    }

    // The left spine visits the last cutter first.
    for (const auto *group : {&planar, &other}) {
	for (auto it = group->rbegin(); it != group->rend(); ++it) {
	    path.emplace_back();
	    borrow_binary_operands(path.back(), OP_SUBTRACT, node, it->operand);
	    node = &path.back();
	}
    }
    return node;
}


static bool
matching_insert(const union tree *shell, const union tree *insert)
{
    return insert && insert->tr_op == OP_INTERSECT && insert->tr_b.tb_right &&
	insert->tr_b.tb_right->tr_op == OP_DB_LEAF && removes_tool(shell, insert->tr_b.tb_right);
}


// Matching runs of shells and inserts use each cutter with opposite
// senses. Join adjacent shells and their inserts in the same order,
// before unrelated cuts on the remaining shells subdivide the rims.
static bool
group_matching_inserts(std::vector<const union tree *> &terms, std::list<union tree> &path)
{
    // An insert run can end before the shell run. Locate the first
    // matching cutter and verify the entire suffix before regrouping.
    // With fewer than two pairs of terms there is no intervening wall.
    if (terms.size() < 4)
	return false;
    size_t shells = (terms.size() + 1) / 2;
    while (shells < terms.size() && !matching_insert(terms.front(), terms[shells]))
	++shells;
    const size_t inserts = terms.size() - shells;
    if (!inserts)
	return false;
    for (size_t i = 1; i < inserts; ++i) {
	const auto *insert = terms[shells + i];
	if (!matching_insert(terms[i], insert))
	    return false;
	for (size_t j = 0; j < i; ++j)
	    if (trees_identical(terms[shells + j]->tr_b.tb_right, insert->tr_b.tb_right))
		return false;
    }

    const auto pair = [&](size_t i, size_t end) {
	return i + 1 < end ? join_union_terms({terms[i], terms[i + 1]}, path) : terms[i];
    };
    std::vector<const union tree *> joints;
    size_t i = 0;
    for (; i < inserts; i += 2) {
	const auto *walls = pair(i, shells);
	const auto *fill = pair(shells + i, terms.size());
	joints.push_back(join_union_terms({walls, fill}, path));
    }
    // Preserve the source order of every remaining shell.
    for (; i < shells; ++i)
	joints.push_back(terms[i]);
    terms.swap(joints);
    return true;
}


// A tool passing through two parts meets their common wall at a
// single rim. Build that joint before other terms divide the wall.
static bool
group_wall_extension(std::vector<const union tree *> &terms,
    std::list<union tree> &path)
{
    if (terms.size() < 3 || terms.size() > BREP_MAX_PAIRWISE_PROFILES)
	return false;
    for (size_t i = 0; i + 2 < terms.size(); ++i) {
	const auto *base = terms[i];
	while (cut_or_clip(base))
	    base = base->tr_b.tb_left;
	if (!base || base->tr_op != OP_DB_LEAF)
	    continue;
	size_t match = terms.size();
	for (size_t j = i + 2; j < terms.size(); ++j) {
	    if (!removes_tool(terms[j], base))
		continue;
	    for (auto *p = terms[i]; cut_or_clip(p); p = p->tr_b.tb_left) {
		if (p->tr_op != OP_SUBTRACT || p->tr_b.tb_right->tr_op != OP_DB_LEAF ||
		    !removes_tool(terms[j], p->tr_b.tb_right))
		    continue;
		if (match != terms.size())
		    return false;
		match = j;
		break;
	    }
	}
	if (match != terms.size()) {
	    terms[i] = join_union_terms({terms[i], terms[match]}, path);
	    terms.erase(terms.begin() + match);
	    return true;
	}
    }
    return false;
}


// Joining a sequence of hollow sections to a crossing body one at
// a time makes each shared end a new cut through that body. Assemble
// the end-to-end run first. Bounds suggest an order only. No operand
// or gap is removed, even if the profiles disagree.
static bool
group_aligned_sections(std::vector<const union tree *> &terms,
    const db_i *dbip, const bn_tol *tol, std::list<union tree> &path)
{
    // Two consecutive joints need three sections after the initial body.
    if (!tol || terms.size() < 4 || terms.size() > BREP_MAX_PAIRWISE_PROFILES)
	return false;

    std::set<const directory *> active;
    ON_BoundingBox prior;
    size_t start = 0;
    int direction = 0;
    for (size_t i = 1; i <= terms.size(); ++i) {
	ON_BoundingBox box;
	const union tree *part = i < terms.size() ? terms[i] : nullptr;
	const auto *shell = part && part->tr_op == OP_INTERSECT ? part->tr_b.tb_left : part;
	const bool bounded = shell && shell->tr_op == OP_SUBTRACT &&
	    shell->tr_b.tb_left->tr_op == OP_DB_LEAF && shell->tr_b.tb_right->tr_op == OP_DB_LEAF &&
	    loose_subtree_bounds(box, part, dbip, tol, active) == LOOSE_SUBTREE_BOUNDS_AVAILABLE;
	int joint = 0;
	if (bounded && prior.IsValid()) {
	    const auto offset = box.Center() - prior.Center();
	    const int axis = offset.MaximumCoordinateIndex();
	    if (std::fabs(offset[(axis + 1) % 3]) <= tol->dist &&
		std::fabs(offset[(axis + 2) % 3]) <= tol->dist) {
		if (std::fabs(prior.m_max[axis] - box.m_min[axis]) <= tol->dist)
		    joint = axis + 1;
		else if (std::fabs(box.m_max[axis] - prior.m_min[axis]) <= tol->dist)
		    joint = -(axis + 1);
	    }
	}
	if (!joint || (direction && joint != direction)) {
	    if (direction && i - start >= 3) {
		const std::vector<const union tree *> run(terms.begin() + start, terms.begin() + i);
		terms[start] = join_union_terms(run, path);
		terms.erase(terms.begin() + start + 1, terms.begin() + i);
		return true;
	    }
	    start = joint ? i - 1 : i;
	}
	direction = joint;
	prior = box;
    }
    return false;
}


enum class JointOrder { SharedCut, WallsFirst };

// When two walls stop at a common insert, assemble their joint
// before the preceding union subdivides the shared rim. Retain
// all private cuts and masks on the pieces that use them.
static bool
group_clipped_joints(const union tree *root, std::vector<const union tree *> &terms,
    const db_i *dbip, const bn_tol *tol, std::list<union tree> &path, JointOrder order)
{
    // Preserve explicit grouping and never replay our own plan.
    for (auto node = root; node->tr_op == OP_UNION; node = node->tr_b.tb_left)
	if (node->tr_b.tb_right->tr_op == OP_UNION)
	    return false;

    if (order == JointOrder::SharedCut) {
	if (group_matching_inserts(terms, path))
	    return true;
	const bool extended = group_wall_extension(terms, path);
	if (group_aligned_sections(terms, dbip, tol, path) || extended)
	    return true;
    }

    size_t count = 0, prefix = 0;
    for (size_t i = 0; i < terms.size(); ++i) {
	const auto *first = terms[i];
	terms[count++] = first;
	if (i + 2 >= terms.size() || (!i && order == JointOrder::SharedCut))
	    continue;

	const LeafDifference insert(terms[i + 1]);
	const auto *last = terms[i + 2];
	if (insert.tools.empty() || !removes_tool(first, insert.base) ||
	    !removes_tool(last, insert.base))
	    continue;
	const auto shared = [&](const union tree *tool) {
	    return removes_tool(first, tool) && removes_tool(last, tool);
	};
	const bool common_cut = std::any_of(insert.tools.begin(), insert.tools.end(), shared);
	if (common_cut != (order == JointOrder::SharedCut))
	    continue;
	const auto *middle = terms[i + 1];
	if (common_cut) {
	    // The exact plan disables nested ordering trials. Preserve
	    // the shell-first order for a recessed polyhedral insert so
	    // the common cutter cannot fragment its matching faces.
	    if (polyhedral_expression(insert.base, dbip)) {
		if (const auto *shell = ordered_subtractions(middle, dbip, tol, CutOrder::ShellFirst, path))
		    middle = shell;
	    }
	} else {
	    // When only the walls share a final cut, join them first.
	    // Adding the insert to one side splits the rim on that
	    // side alone and can pinch off the opposite return.
	    if (first->tr_op != OP_SUBTRACT || last->tr_op != OP_SUBTRACT ||
		!trees_identical(first->tr_b.tb_right, last->tr_b.tb_right) ||
		trees_identical(first->tr_b.tb_right, insert.base))
		continue;
	    // The far wall of a leading joint can bound the next one.
	    // If we find more joints, assemble them with that wall,
	    // then add the insert before closing with the first wall.
	    if (!i) {
		terms[count++] = middle;
		prefix = count;
		++i;
		continue;
	    }
	    std::swap(middle, last);
	}
	terms[count - 1] = join_union_terms({first, middle, last}, path);
	i += 2;
    }
    if (count == terms.size())
	return false;
    terms.resize(count);
    if (prefix) {
	const std::vector<const union tree *> rest(terms.begin() + prefix, terms.end());
	terms.resize(prefix);
	terms.back() = join_union_terms({terms.back(), join_union_terms(rest, path)}, path);
    }
    return true;
}


static bool
arb_has_vertex(const rt_arb_internal &arb, const point_t point)
{
    return std::any_of(std::begin(arb.pt), std::end(arb.pt),
	[&](const point_t &vertex) { return VEQUAL(point, vertex); });
}


// Adjacent bounds alone can hide two almost coincident outlines.
// Combining the cutters there introduces sliver faces before we
// reach the solid. Require a common segment between actual vertices.
static bool
arb_share_segment(const rt_arb_internal &a, const rt_arb_internal &b)
{
    const fastf_t *first = nullptr;
    for (const auto &vertex : a.pt) {
	if (!arb_has_vertex(b, vertex))
	    continue;
	if (first && !VEQUAL(first, vertex))
	    return true;
	first = vertex;
    }
    return false;
}


// Two cutters meeting along an edge can leave a nonmanifold
// intermediate. If the next cutter crosses that edge, apply it
// between the two. Bounds select an order only. Keep all three
// operands intact and use the original expression as a fallback.
static const union tree *
cut_across_contact(const union tree *node, const db_i *dbip, const bn_tol *tol,
    std::list<union tree> &path)
{
    const union tree *middle = node->tr_b.tb_left;
    if (!tol || !middle || middle->tr_op != OP_SUBTRACT)
	return nullptr;
    const union tree *first = middle->tr_b.tb_left;
    if (!first || first->tr_op != OP_SUBTRACT)
	return nullptr;

    rt_arb_internal left, tool, last;
    ON_BoundingBox bounds;
    plane_t planes[6];
    if (!read_validated_arb(tool, middle->tr_b.tb_right, dbip, tol) ||
	!_rt_arb8_brep_planes(planes, &tool, tol) ||
	!read_arb_vertices(left, first->tr_b.tb_right, dbip) ||
	!validated_arb_bounds(bounds, node->tr_b.tb_right, dbip, tol, &last))
	return nullptr;

    for (const auto &plane : planes) {
	const auto distance = [&](const point_t v) { return DIST_PNT_PLANE(v, plane); };
	if (std::any_of(std::begin(left.pt), std::end(left.pt),
		[&](const point_t v) { return distance(v) < -ON_ZERO_TOLERANCE; }))
	    continue;

	// The earlier cut may still need ARB repair. Use its vertices
	// only to suggest a shared edge on the finite supporting face.
	ON_3dPointArray contact;
	for (const auto &v : left.pt) {
	    if (distance(v) <= ON_ZERO_TOLERANCE &&
		std::all_of(std::begin(planes), std::end(planes),
		    [&](const plane_t p) { return DIST_PNT_PLANE(v, p) <= ON_ZERO_TOLERANCE; }))
		contact.Append(ON_3dPoint(v));
	}
	if (contact.Count() != 2 || contact[0].DistanceTo(contact[1]) <= tol->dist ||
	    !bounds.IsPointIn(contact[0]) || !bounds.IsPointIn(contact[1]))
	    continue;

	bool inside = false, outside = false;
	for (const auto &v : last.pt) {
	    inside |= distance(v) < -ON_ZERO_TOLERANCE;
	    outside |= distance(v) > ON_ZERO_TOLERANCE;
	}
	if (inside && outside)
	    return apply_cuts(first, {middle->tr_b.tb_right, node->tr_b.tb_right}, path);
    }
    return nullptr;
}


// A common end plane can cut the body twice. A pair of tools
// spanning an entire thin plate need not share a cut on it.
static bool
shared_cut_extent(const ON_BoundingBox &body, const ON_BoundingBox &a,
    const ON_BoundingBox &b, int axis)
{
    const ON_Interval extent(body.m_min[axis], body.m_max[axis]);
    return EQUAL(a.m_min[axis], b.m_min[axis]) && EQUAL(a.m_max[axis], b.m_max[axis]) &&
	(extent.Includes(a.m_min[axis], true) || extent.Includes(a.m_max[axis], true));
}


// ARBs with a shared end plane can cut the same curve twice. Resolve
// their common boundary on the polyhedra. Bounds choose an evaluation
// order only. Both operations still use both complete solids.
// (A - B) - C = A - (B union C)
// (A - B) intersect C = A intersect (C - B)
static bool
group_coplanar_cuts(const union tree *expression,
    const struct db_i *dbip, const struct bn_tol *tol,
    union tree &joined, union tree &result)
{
    const bool intersect = expression->tr_op == OP_INTERSECT;
    const union tree *first = expression->tr_b.tb_left;
    const union tree *second = expression->tr_b.tb_right;
    if (intersect && first->tr_op == OP_DB_LEAF)
	std::swap(first, second);
    if (first->tr_op != OP_SUBTRACT || second->tr_op != OP_DB_LEAF)
	return false;
    const union tree *previous = first->tr_b.tb_right;
    ON_BoundingBox b, c, overlap;
    rt_arb_internal left, right;
    if (!validated_arb_bounds(b, previous, dbip, tol, &left) ||
	!validated_arb_bounds(c, second, dbip, tol, &right) || !overlap.Intersection(b, c))
	return false;
    // A contact along an edge or at a point has no shared face.
    int contact = -1;
    for (int axis = X; axis <= Z; ++axis) {
	if (overlap.m_max[axis] > overlap.m_min[axis])
	    continue;
	if (contact >= 0)
	    return false;
	contact = axis;
    }
    // A cutter touching only the outside of the clip is redundant
    // and handled by cut_outside_intersection.
    if (contact >= 0 && (intersect || !arb_share_segment(left, right)))
	return false;
    const union tree *base = first->tr_b.tb_left;
    ON_BoundingBox bounds;
    std::set<const struct directory *> active;
    if (polyhedral_expression(base, dbip) ||
	loose_subtree_bounds(bounds, base, dbip, tol, active) != LOOSE_SUBTREE_BOUNDS_AVAILABLE)
	return false;
    for (int axis = X; axis <= Z; ++axis) {
	if (contact >= 0) {
	    const ON_Interval extent(bounds.m_min[axis], bounds.m_max[axis]);
	    if (axis != contact || !extent.Includes(overlap.m_min[axis], true))
		continue;
	} else if (!shared_cut_extent(bounds, b, c, axis)) {
	    continue;
	}
	if (intersect)
	    borrow_binary_operands(joined, OP_SUBTRACT, second, previous);
	else
	    borrow_binary_operands(joined, OP_UNION, previous, second);
	borrow_binary_operands(result, expression->tr_op, base, &joined);
	return true;
    }
    return false;
}


// A straight elliptical extrusion lies between two circular ones.
// Bound the squared radius in every direction using
// 2 |cos(t) sin(t)| <= 1. Include any loss of orthogonality in the
// source axes as well as the orthogonal frame used for the B-Rep.
struct ExtrusionRadii {
    ON_3dVector normal;
    double minimum = 0.0;
    double maximum = 0.0;

    bool read(const rt_tgc_internal &shape)
    {
	if (!VEQUAL(shape.a, shape.c) || !VEQUAL(shape.b, shape.d))
	    return false;
	const ON_3dVector a(shape.a), b(shape.b);
	normal = ON_CrossProduct(a, b);
	const double cross_term = std::fabs(a * b);
	const double lower = std::min(a * a, b * b) - cross_term;
	if (!(lower > 0.0) || !normal.Unitize())
	    return false;
	minimum = std::sqrt(lower);
	maximum = std::sqrt(std::max(a * a, b * b) + cross_term);
	return std::isfinite(maximum);
    }
};


// A part inside A that removes B can only meet a part inside B
// that removes A on the intersection of their boundaries. Further
// cuts on either part preserve that restriction. For straight
// elliptical extrusions with nonparallel rulings and nonparallel
// section planes, neither walls nor caps can share an area. Keep
// the shells separate at their common edges and points.
static bool
mutually_cut_extrusions(const union tree *first, const union tree *second,
    const db_i *dbip, const bn_tol *tol)
{
    if ((!cut_or_clip(first) && first->tr_op != OP_UNION) ||
	(!cut_or_clip(second) && second->tr_op != OP_UNION))
	return false;
    std::vector<const union tree *> terms;
    if (!collect_union_terms(first, terms) || terms.size() >= BREP_MAX_PAIRWISE_PROFILES)
	return false;
    const size_t split = terms.size();
    if (!collect_union_terms(second, terms) || terms.size() > BREP_MAX_PAIRWISE_PROFILES)
	return false;

    // Check the expression before importing any profiles. The same
    // cutter at another placement does not establish exclusion.
    std::vector<const union tree *> bases;
    for (const auto *term : terms) {
	const auto *base = enclosing_operand(term);
	if (!base || base == term || base->tr_op != OP_DB_LEAF)
	    return false;
	bases.push_back(base);
    }
    for (size_t i = 0; i < split; ++i)
	for (size_t j = split; j < terms.size(); ++j)
	    if (!removes_tool(terms[i], bases[j]) || !removes_tool(terms[j], bases[i]))
		return false;

    struct Directions {
	ON_3dVector ruling, normal;
    };
    std::vector<Directions> axes;
    for (const auto *base : bases) {
	rt_tgc_internal shape;
	ExtrusionRadii profile;
	if (!read_tgc(shape, base, dbip, tol) || !profile.read(shape))
	    return false;
	ON_3dVector ruling(shape.h);
	if (!ruling.Unitize())
	    return false;
	axes.push_back({ruling, profile.normal});
    }
    for (size_t i = 0; i < split; ++i)
	for (size_t j = split; j < axes.size(); ++j)
	    if (ON_CrossProduct(axes[i].ruling, axes[j].ruling).Length() <= ON_SQRT_EPSILON ||
		ON_CrossProduct(axes[i].normal, axes[j].normal).Length() <= ON_SQRT_EPSILON)
		return false;
    return true;
}


// Recutting a clipped surface with its own support can fragment a
// single intersection into hundreds of tiny pieces. Different names
// can denote copies of the same extrusion. Require all six defining
// vectors of validated, untransformed TGCs to agree in that case.
static bool
redundant_intersection_clip(const union tree *clip, const union tree *body,
    const db_i *dbip, const bn_tol *tol)
{
    const union tree *outer = enclosing_operand(body);
    if (trees_identical(clip, outer))
	return true;

    if (!tol || !outer || outer->tr_op != OP_DB_LEAF)
	return false;

    rt_tgc_internal a, b;
    return read_tgc(a, clip, dbip, tol) && read_tgc(b, outer, dbip, tol) &&
	VEQUAL(a.v, b.v) && VEQUAL(a.h, b.h) &&
	VEQUAL(a.a, b.a) && VEQUAL(a.b, b.b) &&
	VEQUAL(a.c, b.c) && VEQUAL(a.d, b.d);
}


// Return a strict side only if every projected vertex is on that
// side or on the line. A degenerate line has no strict witness.
static int
arb_projected_side(const rt_arb_internal &arb, int u, int v,
    const point2d_t start, const point2d_t end)
{
    int side = 0;
    for (const auto &vertex : arb.pt) {
	const point2d_t point = {vertex[u], vertex[v]};
	const int sign = bg_orient2d(start, end, point);
	if (!sign)
	    continue;
	if (side && sign != side)
	    return 0;
	side = sign;
    }
    return side;
}


// Only bypass a cut along an existing boundary. A partial contact
// without shared corners can introduce splits used by a later union.
// A line through two shared vertices separating the projected hulls
// proves their interiors are disjoint in 3D.
static bool
separated_arb_cut(const union tree *cut, const db_i *dbip, const bn_tol *tol)
{
    rt_arb_internal body, cutter;
    if (!read_validated_arb(cutter, cut->tr_b.tb_right, dbip, tol) ||
	!read_validated_arb(body, enclosing_operand(cut->tr_b.tb_left), dbip, tol))
	return false;
    for (const auto &a : body.pt) {
	if (!arb_has_vertex(cutter, a))
	    continue;
	for (const auto &b : cutter.pt) {
	    if (VEQUAL(a, b) || !arb_has_vertex(body, b))
		continue;
	    for (int axis = X; axis <= Z; ++axis) {
		const int u = (axis + 1) % 3;
		const int v = (axis + 2) % 3;
		const point2d_t start = {a[u], a[v]};
		const point2d_t end = {b[u], b[v]};
		const int side = arb_projected_side(body, u, v, start, end);
		if (side && arb_projected_side(cutter, u, v, start, end) == -side)
		    return true;
	    }
	}
    }
    return false;
}


// A convex ARB is an extrusion along this axis if its vertices occur
// in identical pairs on the two end planes. Moving the planes apart
// then preserves every side plane, including oblique ones.
static bool
prism_along_axis(const rt_arb_internal &arb, int axis, double low, double high)
{
    for (const auto &vertex : arb.pt) {
	if (!EQUAL(vertex[axis], low) && !EQUAL(vertex[axis], high))
	    return false;
	point_t opposite;
	VMOVE(opposite, vertex);
	opposite[axis] = EQUAL(vertex[axis], low) ? high : low;
	if (!arb_has_vertex(arb, opposite))
	    return false;
    }
    return true;
}


// Test alignment in the sample frame. Normalize the homogeneous
// divisor before inversion to keep zero matrix entries exact.
static bool
dsp_window_bounds(point_t lower, point_t upper, rt_arb_internal &box,
    const rt_dsp_internal *dsp)
{
    ON_Xform inverse;
    fastf_t determinant;
    vect_t projective;
    if (!dsp || dsp->magic != RT_DSP_INTERNAL_MAGIC ||
	!brlcad_mat_affine_candidate(inverse, &determinant, projective, dsp->dsp_stom) ||
	!VZERO(projective) || !inverse.Invert())
	return false;

    ON_BoundingBox bounds;
    for (auto &vertex : box.pt) {
	const ON_3dPoint sample = inverse * ON_3dPoint(vertex);
	VMOVE(vertex, sample);
	bounds.Set(sample, true);
    }
    if (!finite_bounding_box(bounds))
	return false;
    VMOVE(lower, bounds.m_min);
    VMOVE(upper, bounds.m_max);
    for (int axis = X; axis <= Z; ++axis)
	if (lower[axis] >= upper[axis] || !prism_along_axis(box, axis, lower[axis], upper[axis]))
	    return false;
    return true;
}


static bool
read_dsp_clip(rt_dsp_clip &tile, const union tree *node, const db_i *dbip, const bn_tol *tol)
{
    if (!node || node->tr_op != OP_INTERSECT)
	return false;
    const auto &pair = node->tr_b;
    for (bool reverse : {false, true}) {
	const auto *leaf = reverse ? pair.tb_right : pair.tb_left;
	const auto *mask = reverse ? pair.tb_left : pair.tb_right;
	if (untransformed_leaf(tile.map, leaf, dbip, DB5_MINORTYPE_BRLCAD_DSP))
	    return read_validated_arb(tile.mask, mask, dbip, tol);
    }
    return false;
}


static bool
clipped_dsp(ON_Brep &out, const union tree *node, const db_i *dbip, const bn_tol *tol)
{
    rt_dsp_clip tile;
    point_t lower, upper;
    return read_dsp_clip(tile, node, dbip, tol) &&
	dsp_window_bounds(lower, upper, tile.mask, rt_dsp_internal_from_ip(&tile.map)) &&
	_rt_dsp_brep_window(out, &tile.map, lower, upper);
}


static bool
untransformed_ellipsoid(rt_db_internal &internal, const union tree *leaf, const db_i *dbip)
{
    return untransformed_leaf(internal, leaf, dbip, DB5_MINORTYPE_BRLCAD_ELL) ||
	untransformed_leaf(internal, leaf, dbip, DB5_MINORTYPE_BRLCAD_SPH);
}


// Adjacent prism and TGC cuts can fit incompatible copies of the
// same section on an ellipsoid. Form the common profile first.
// Leave ruled bodies to the shell and planar section strategies.
// Stop where the tools no longer overlap as a group. Extending a
// union through a chain of pairwise contacts adds unrelated seams.
// Bounds choose an order only. Keep every cutter in the expression.
static const union tree *
group_ellipsoid_cuts(const union tree *node, const db_i *dbip,
    const bn_tol *tol, std::list<union tree> &path, const union tree *&plane_group)
{
    std::vector<const union tree *> cuts;
    while (node && node->tr_op == OP_SUBTRACT) {
	if (!node->tr_b.tb_right)
	    return nullptr;
	cuts.push_back(node->tr_b.tb_right);
	node = node->tr_b.tb_left;
    }
    rt_db_internal internal;
    if (!tol || cuts.size() < 2 || !untransformed_ellipsoid(internal, node, dbip))
	return nullptr;
    ON_BoundingBox body, common;
    const bool bounded = primitive_bounds(body, internal, tol);
    rt_db_free_internal(&internal);
    if (!bounded)
	return nullptr;

    // Overlapping polyhedra inside the body bounds can form one
    // cavity. Keep the curved surface out of their planar union.
    // The Boolean evaluator still has to establish containment.
    std::set<const directory *> active;
    const auto interior_tool = [&](const union tree *cut) {
	ON_BoundingBox bounds;
	return polyhedral_expression(cut, dbip) &&
	    loose_subtree_bounds(bounds, cut, dbip, tol, active) == LOOSE_SUBTREE_BOUNDS_AVAILABLE &&
	    body.Includes(bounds) && common.Intersection(bounds);
    };
    common = body;
    if (std::all_of(cuts.begin(), cuts.end(), interior_tool)) {
	std::reverse(cuts.begin(), cuts.end());
	plane_group = join_union_terms(cuts, path);
	return apply_cuts(node, {plane_group}, path);
    }

    // A rectangular prism can be extruded along more than one axis.
    // Keep all possible cap directions until the other profiles agree.
    bool axes[] = {true, true, true};
    bool curved = false, planar = false;
    std::vector<const union tree *> tools;
    while (!cuts.empty()) {
	const auto *cut = cuts.back();
	ON_BoundingBox bounds, overlap;
	rt_tgc_internal tgc;
	rt_arb_internal arb;
	const bool prism = validated_arb_bounds(bounds, cut, dbip, tol, &arb);
	if (!prism && !read_tgc(tgc, cut, dbip, tol, &bounds))
	    break;
	if (!tools.empty() && (!bounds_overlap_in_volume(common, bounds) ||
	    !overlap.Intersection(common, bounds)))
	    break;
	bool shared = false;
	for (int axis = X; axis <= Z; ++axis) {
	    if (!axes[axis])
		continue;
	    if (!tools.empty() && !shared_cut_extent(body, common, bounds, axis))
		axes[axis] = false;
	    else if (prism)
		axes[axis] = prism_along_axis(arb, axis, bounds.m_min[axis], bounds.m_max[axis]);
	    else
		axes[axis] = NEAR_ZERO(tgc.a[axis], ON_ZERO_TOLERANCE) && NEAR_ZERO(tgc.b[axis], ON_ZERO_TOLERANCE) &&
		    NEAR_ZERO(tgc.c[axis], ON_ZERO_TOLERANCE) && NEAR_ZERO(tgc.d[axis], ON_ZERO_TOLERANCE);
	    shared |= axes[axis];
	}
	if (!shared)
	    break;
	common = tools.empty() ? bounds : overlap;
	planar |= prism;
	curved |= !prism;
	tools.push_back(cut);
	cuts.pop_back();
    }
    if (!curved || !planar)
	return nullptr;
    cuts.push_back(join_union_terms(tools, path));
    return apply_cuts(node, cuts, path);
}


// Tangent caps can turn a line of contact into an extra intersection
// branch. The analytic TGC bounds enclose every ruling. Only move caps
// outside that whole interval, without a tolerance on containment.
static bool
extend_tangent_prism(ON_Brep &extended, const ON_Brep &prism,
    const union tree *clip, const union tree *body, const db_i *dbip, const bn_tol *tol)
{
    rt_arb_internal arb;
    ON_BoundingBox bounds;
    if (!validated_arb_bounds(bounds, clip, dbip, tol, &arb))
	return false;
    rt_tgc_internal tgc;
    ON_BoundingBox envelope;
    if (!read_tgc(tgc, enclosing_operand(body), dbip, tol, &envelope))
	return false;

    for (int axis = X; axis <= Z; ++axis) {
	// A common nonconstant projection of the two end ellipses puts
	// the extremum on an entire ruling. Keep coincident end faces
	// intact so later unions can reuse their original boundaries.
	if (!ZERO(tgc.h[axis]) || (ZERO(tgc.a[axis]) && ZERO(tgc.b[axis])) ||
	    !EQUAL(tgc.a[axis], tgc.c[axis]) || !EQUAL(tgc.b[axis], tgc.d[axis]))
	    continue;
	const double low = bounds.m_min[axis], high = bounds.m_max[axis];
	if (low > envelope.m_min[axis] || high < envelope.m_max[axis] ||
	    (low < envelope.m_min[axis] && high > envelope.m_max[axis]) ||
	    !prism_along_axis(arb, axis, low, high))
	    continue;
	// Double the span about its midpoint to separate the caps
	// without introducing a distance tied to model units.
	ON_Xform stretch = ON_Xform::IdentityTransformation;
	stretch[axis][axis] = 2.0;
	stretch[axis][3] = -bounds.Center()[axis];
	extended = prism;
	return extended.Transform(stretch) && extended.IsValid() && extended.IsSolid();
    }
    return false;
}


// Bound an ellipsoid by the largest absolute row sum of its axis Gram
// matrix, which bounds the squared distance from the center in every
// direction.
static bool
ellipsoid_envelope(const union tree *node, const db_i *dbip,
    ON_3dPoint &center, double &radius, ON_3dVector (&axes)[3])
{
    node = enclosing_operand(node);
    rt_db_internal internal;
    if (!untransformed_ellipsoid(internal, node, dbip))
	return false;
    const auto *ell = static_cast<const rt_ell_internal *>(internal.idb_ptr);
    if (!ell || ell->magic != RT_ELL_INTERNAL_MAGIC) {
	rt_db_free_internal(&internal);
	return false;
    }
    center = ON_3dPoint(ell->v);
    axes[0] = ON_3dVector(ell->a);
    axes[1] = ON_3dVector(ell->b);
    axes[2] = ON_3dVector(ell->c);
    rt_db_free_internal(&internal);

    double bound = 0.0;
    for (const auto &axis : axes) {
	const double row = std::fabs(axis * axes[0]) + std::fabs(axis * axes[1]) +
	    std::fabs(axis * axes[2]);
	if (!std::isfinite(row))
	    return false;
	bound = std::max(bound, row);
    }
    radius = std::sqrt(bound);
    return center.IsValid() && radius > 0.0;
}


// Recognize a partition before expanding the individual height fields.
// Accept a single named intersection as well as an inline one. A nested
// assembly or a transformed occurrence needs the ordinary tree evaluator.
static bool
dsp_tiles(ON_Brep &out, const union tree *node, const db_i *dbip, const bn_tol *tol,
    double &displacement)
{
    std::vector<const union tree *> terms;
    ON_Sphere sphere;
    const bool difference = node->tr_op == OP_SUBTRACT;
    if (difference) {
	// A - B - C = A - (B union C). Preserve the sphere until
	// the masks have been joined, including on triple edges.
	std::vector<const union tree *> cuts;
	while (node && node->tr_op == OP_SUBTRACT) {
	    if (!node->tr_b.tb_right || cuts.size() >= BREP_MAX_PAIRWISE_PROFILES)
		return false;
	    cuts.push_back(node->tr_b.tb_right);
	    node = node->tr_b.tb_left;
	}
	if (!node || node->tr_op != OP_DB_LEAF)
	    return false;
	for (auto it = cuts.rbegin(); it != cuts.rend(); ++it)
	    if (!collect_union_terms(*it, terms) || terms.size() > BREP_MAX_PAIRWISE_PROFILES)
		return false;
	ON_3dPoint center;
	double radius;
	ON_3dVector axes[3];
	if (terms.size() < 2 || !ellipsoid_envelope(node, dbip, center, radius, axes))
	    return false;
	for (int i = 0; i < 3; ++i)
	    if (!EQUAL(axes[i].Length(), radius) || !ZERO(axes[i] * axes[(i + 1) % 3]))
		return false;
	sphere = ON_Sphere(center, radius);
    } else if (!collect_union_terms(node, terms) || terms.size() > BREP_MAX_PAIRWISE_PROFILES) {
	return false;
    }
    std::vector<rt_dsp_clip> tiles(terms.size());
    bool oversized = false;
    for (size_t i = 0; i < terms.size(); ++i) {
	auto &tile = tiles[i];
	if (terms[i]->tr_op == OP_DB_LEAF) {
	    rt_db_internal internal;
	    if (!untransformed_leaf(internal, terms[i], dbip, DB5_MINORTYPE_BRLCAD_COMBINATION))
		return false;
	    const auto *comb = static_cast<const rt_comb_internal *>(internal.idb_ptr);
	    const bool ok = comb && read_dsp_clip(tile, comb->tree, dbip, tol);
	    rt_db_free_internal(&internal);
	    if (!ok)
		return false;
	} else if (!read_dsp_clip(tile, terms[i], dbip, tol)) {
	    return false;
	}

	// Preserve exact conversion when each operand fits the ordinary
	// sample budget or admits clipping in its own grid frame.
	const auto *dsp = rt_dsp_internal_from_ip(&tile.map);
	if (!dsp)
	    return false;
	if (dsp->dsp_xcnt > RT_DSP_BREP_MAX_SAMPLES / dsp->dsp_ycnt) {
	    rt_arb_internal box = tile.mask;
	    point_t lower, upper;
	    if (!dsp_window_bounds(lower, upper, box, dsp))
		oversized = true;
	}
    }
    return oversized && _rt_dsp_brep_tiles(out, tiles.data(), tiles.size(), tol, displacement,
	    difference ? &sphere : nullptr);
}

// Project the ellipsoid along the rulings. If the two cap axes are
// exactly two of its axes and the third projects to zero, the image
// is the cap ellipse. The wall can touch the equator but cannot cut
// into it. Do not use modeling tolerance to infer matching profiles.
static bool
matches_ellipsoid_projection(const ON_3dVector (&axes)[3], const rt_tgc_internal &shape,
    const ON_3dPoint &center)
{
    const ON_3dVector a(shape.a), b(shape.b), h(shape.h);
    if (!ZERO(ON_CrossProduct(center - ON_3dPoint(shape.v), h).Length()) ||
	!ZERO(a * b) || !ZERO(a * h) || !ZERO(b * h))
	return false;

    const auto matches = [](const ON_3dVector &u, const ON_3dVector &v) {
	const ON_3dVector reversed = -v;
	return VEQUAL(u, v) || VEQUAL(u, reversed);
    };
    for (int i = 0; i < 3; ++i) {
	if (!ZERO(ON_CrossProduct(axes[i], h).Length()))
	    continue;
	const auto &u = axes[(i + 1) % 3], &v = axes[(i + 2) % 3];
	if ((matches(u, a) && matches(v, b)) || (matches(u, b) && matches(v, a)))
	    return true;
    }
    return false;
}


// An oblique extrusion covers a disk of radius r cos(tilt) in
// projection. If that disk covers the entire envelope or the cutter
// matches its projected ellipse, only the caps can remove material.
static bool
extrusion_clip(rt_half_internal &plane, double &depth, const union tree *tree,
    const db_i *dbip)
{
    ON_3dPoint center;
    ON_3dVector axes[3];
    double radius;
    rt_tgc_internal tgc;
    ExtrusionRadii rim;
    if (!ellipsoid_envelope(tree->tr_b.tb_left, dbip, center, radius, axes) ||
	!read_tgc(tgc, tree->tr_b.tb_right, dbip) || !rim.read(tgc))
	return false;

    const ON_3dPoint start(tgc.v);
    const ON_3dVector h(tgc.h);
    ON_3dVector axis(h);
    if (!axis.Unitize())
	return false;
    const double scale = std::max({1.0, center.MaximumCoordinate(), start.MaximumCoordinate(),
	h.Length(), rim.maximum, radius});
    // Use the same allowance for source coordinate roundoff as the
    // ruled surface identity checks in the intersection kernel.
    const double guard = std::max(ON_ZERO_TOLERANCE, 1024.0 * ON_EPSILON * scale);
    const double offset = ON_CrossProduct(center - start, axis).Length();
    const bool covers = offset + radius + guard < rim.minimum * std::fabs(axis * rim.normal);
    if (!covers && !matches_ellipsoid_projection(axes, tgc, center))
	return false;

    ON_3dVector normal = (h * rim.normal > 0.0) ? rim.normal : -rim.normal;
    const double low = (center - start) * normal;
    const double high = (start + h - center) * normal;
    if (!(std::fabs(std::min(low, high)) < radius - guard))
	return false;
    depth = std::max(low, high) > radius + guard ? 0.0 : std::fabs(h * normal);
    if (low < high)
	normal = -normal;
    plane.magic = RT_HALF_INTERNAL_MAGIC;
    VMOVE(plane.eqn, normal);
    plane.eqn[W] = normal * (low < high ? start : start + h);
    return true;
}


// Cutting the wider extrusion first can leave just a thin step for
// the narrower cutter. Compare the cap centers in the same direction
// even when the extrusions were defined from opposite ends.
static bool
shallow_cap_step(const rt_tgc_internal &wide, const rt_tgc_internal &narrow,
    const ON_3dVector &normal, double distance)
{
    const auto axis = [&normal](const rt_tgc_internal &shape) {
	const ON_3dPoint start(shape.v);
	const ON_3dVector h(shape.h);
	return h * normal > 0.0 ? ON_Line(start, start + h) : ON_Line(start + h, start);
    };
    const ON_Line outer = axis(wide);
    const ON_Line inner = axis(narrow);
    const ON_3dVector low = inner.from - outer.from;
    const ON_3dVector high = inner.to - outer.to;
    return low.Length() <= distance && high.Length() <= distance &&
	(low * normal < 0.0 || high * normal > 0.0);
}


// Consecutive differences remove the union of their cutters. With
// identical end planes and translations, strict containment of the
// profiles proves containment at every station. Validate both leaves
// before eliding either one.
static bool
paired_tgc_cuts(const union tree *first, const union tree *second,
    const struct db_i *dbip, const bn_tol *tol,
    union tree &inner, union tree &difference)
{
    if (first->tr_op != OP_SUBTRACT || !first->tr_b.tb_left ||
	second->tr_op != OP_DB_LEAF)
	return false;
    const union tree *previous = first->tr_b.tb_right;
    struct rt_tgc_internal a, b;
    if (!read_tgc(a, previous, dbip, tol) || !read_tgc(b, second, dbip, tol))
	return false;
    const bool same_span = VEQUAL(a.v, b.v) && VEQUAL(a.h, b.h);
    bool narrow_first = false;
    ExtrusionRadii left, right;
    if (tol && tol->dist > 0.0 && left.read(a) && right.read(b) &&
	ZERO(ON_CrossProduct(left.normal, right.normal).Length())) {
	const bool wider_first = right.maximum + tol->dist < left.minimum;
	if (same_span && (wider_first || left.maximum + tol->dist < right.minimum)) {
	    const union tree *outer = wider_first ? previous : second;
	    borrow_binary_operands(difference, OP_SUBTRACT, first->tr_b.tb_left, outer);
	    return true;
	}
	// Nearby caps only suggest an order. The smaller extrusion can
	// still remove material beyond the end of the larger one.
	narrow_first = wider_first && shallow_cap_step(a, b, left.normal, tol->dist);
    }

    // Tangent generators can also make a second cut retrace the
    // first. Width alone selects an order. Keep both operands here.
    const bool wider_a = VEQUAL(a.b, b.b) && VEQUAL(a.d, b.d) &&
	MAGSQ(a.a) < MAGSQ(b.a) && MAGSQ(a.c) < MAGSQ(b.c);
    const bool wider_b = VEQUAL(a.a, b.a) && VEQUAL(a.c, b.c) &&
	MAGSQ(a.b) < MAGSQ(b.b) && MAGSQ(a.d) < MAGSQ(b.d);
    if (!narrow_first && !(same_span && (wider_a || wider_b)))
	return false;
    borrow_binary_operands(inner, OP_SUBTRACT, first->tr_b.tb_left, second);
    borrow_binary_operands(difference, OP_SUBTRACT, &inner, previous);
    return true;
}


// Each subtraction can only shrink its left operand. Removing that
// original instance at the end makes the whole chain empty. Restrict
// this proof to leaves, including their transforms, so an intervening
// union or a compound cutter cannot be mistaken for another cut.
static bool
cancelled_subtraction_chain(const union tree *left, const union tree *right,
    const struct db_i *dbip, const struct bn_tol *tol, BooleanRegularizationBound bound,
    const std::string &tree_path, fastf_t model_expansion, BooleanConversionState &state)
{
    if (left->tr_op != OP_SUBTRACT || right->tr_op != OP_DB_LEAF)
	return false;
    const union tree *base = left;
    while (base && base->tr_op == OP_SUBTRACT) {
	if (!base->tr_b.tb_right || base->tr_b.tb_right->tr_op != OP_DB_LEAF)
	    return false;
	base = base->tr_b.tb_left;
    }
    if (!trees_identical(base, right))
	return false;

    // Validate the operands without intersecting them. On failure use
    // normal evaluation, which retains failure paths and can prune a
    // disjoint cutter or supply a finite context for a halfspace.
    BooleanConversionState trial(state);
    trial.capture_failure_snapshot = false;
    const union tree *node = left;
    std::string path = tree_path + ".L";
    for (;;) {
	const bool source = node == base;
	const union tree *operand = source ? base : node->tr_b.tb_right;
	const char *name = operand->tr_l.tl_name;
	const struct directory *dp = name ? db_lookup(dbip, name, LOOKUP_QUIET) : RT_DIR_NULL;
	if (!dp || (dp->d_flags & RT_DIR_COMB))
	    return false;
	ON_Brep *owner = ON_Brep::New();
	ON_Brep *converted = owner;
	const int status = conv_tree(&converted, operand, dbip, tol, NULL,
	    source ? bound : opposite_regularization_bound(bound), NULL,
	    source ? path : path + ".R", model_expansion, trial);
	delete_tree_conversion(converted, owner);
	if (status < BREP_BOOLEAN_SUCCESS)
	    return false;
	if (source)
	    break;
	node = node->tr_b.tb_left;
	path += ".L";
    }
    trial.capture_failure_snapshot = state.capture_failure_snapshot;
    state = trial;
    return true;
}


// With nearly flush plates and sleeves the same cap can appear on
// either side of the plate at opposite ends of the cut. Align only
// plates pierced by a shared bore, within the first regularization
// bound. Carry the replacements by occurrence so a different instance
// of a plate retains its original coordinates.
struct FlushSleeves {
    PlateAdjustments plates;
    double displacement = 0.0;

    const union tree *
    join(const union tree *tree, const db_i *dbip, const bn_tol &tol,
	double expansion, std::list<union tree> &path)
    {
	CutterList terms;
	if (!(tol.dist > 0.0) || !std::isfinite(tol.dist) ||
	    !collect_union_terms(tree, terms) || terms.size() > BREP_MAX_PAIRWISE_PROFILES)
	    return nullptr;
	// At least a plate and a sleeve must request the same cut.
	if (std::count_if(terms.begin(), terms.end(), [](const union tree *term) {
	    return term->tr_op == OP_SUBTRACT;
	}) < 2)
	    return nullptr;

	struct Member {
	    LeafDifference part;
	    ON_BoundingBox box;
	    explicit Member(const union tree *term) : part(term) {}
	};
	std::vector<Member> members;
	CutterList panels, sleeves, tools;
	std::vector<ON_BoundingBox> bores;
	ExtrusionBounds reference;
	ON_3dVector normal;
	for (const auto *term : terms) {
	    members.emplace_back(term);
	    auto &member = members.back();
	    const auto &part = member.part;
	    rt_arb_internal arb;
	    if (validated_arb_bounds(member.box, part.base, dbip, &tol, &arb)) {
		panels.push_back(part.base);
		if (!part.tools.empty())
		    plates.emplace(part.base, arb);
		continue;
	    }

	    rt_tgc_internal shape;
	    if (part.tools.size() != 1 || !read_tgc(shape, part.base, dbip, &tol, &member.box))
		return nullptr;
	    ExtrusionBounds sleeve;
	    const double margin = boolean_coordinate_roundoff_tolerance(member.box);
	    if (!sleeve.set(shape, margin))
		return nullptr;
	    if (sleeves.empty()) {
		reference = sleeve;
		normal = ON_CrossProduct(reference.a, reference.b);
		if (!normal.Unitize())
		    return nullptr;
	    } else if (fabs((sleeve.v - reference.v) * normal) > margin ||
		fabs((sleeve.h - reference.h) * normal) > margin ||
		fabs(sleeve.a * normal) > margin || fabs(sleeve.b * normal) > margin) {
		// All sleeve caps must share the same two supports.
		return nullptr;
	    }
	    sleeves.push_back(part.base);
	    bores.emplace_back();
	    if (!read_tgc(shape, part.tools.front(), dbip, &tol, &bores.back()))
		return nullptr;
	    tools.push_back(part.tools.front());
	}
	if (sleeves.empty() || plates.empty())
	    return nullptr;

	// Move the cuts outside the union only when each bore misses
	// every member that did not request it, even after alignment.
	for (const auto &member : members) {
	    if (member.part.tools.size() > tools.size())
		return nullptr;
	    auto cuts = member.part.tools;
	    for (size_t i = 0; i < tools.size(); ++i) {
		if (!take_cutter(cuts, tools[i]) &&
		    !bounding_boxes_separated(member.box, bores[i], tol.dist))
		    return nullptr;
	    }
	    if (!cuts.empty())
		return nullptr;
	}

	// Project along the extrusion, including on oblique sleeves.
	// The two caps must be distinguishable at modeling tolerance.
	const double height = normal * reference.h;
	if (!(fabs(height) > tol.dist))
	    return nullptr;
	normal /= height;
	const double limit = tol.dist * BREP_BOOLEAN_REGULARIZATION_SCALES[0];
	for (auto &item : plates) {
	    auto &arb = item.second;
	    if (!arb8_predicates_supported(arb, &tol))
		return nullptr;
	    for (auto &vertex : arb.pt) {
		const double t = (ON_3dVector(vertex) - reference.v) * normal;
		const auto delta = ((t < 0.5 ? 0.0 : 1.0) - t) * reference.h;
		const ON_3dPoint original(vertex);
		VADD2(vertex, vertex, delta);
		const double distance = original.DistanceTo(ON_3dPoint(vertex)) * expansion;
		if (!(distance <= limit))
		    return nullptr;
		displacement = std::max(displacement, distance);
	    }
	    if (rt_arb_validate(nullptr, &arb, &tol, nullptr) || !arb8_predicates_supported(arb, &tol))
		return nullptr;
	}

	const auto *body = balanced_union(panels, path);
	const auto *joined = join_union_terms({body, join_union_terms(sleeves, path)}, path);
	const auto *drill = join_union_terms(tools, path);
	path.emplace_back();
	borrow_binary_operands(path.back(), OP_SUBTRACT, joined, drill);
	return &path.back();
    }
};


// A union of shallow tapers can lose both sides of a crossing.
// Retry the complete group locally only if the first scale bounds
// every member by a cylinder. Otherwise the ordinary perturbation
// could move individual bars and change their common radius.
static bool
bounded_taper_union(const union tree *tree, const db_i *dbip,
    const bn_tol &tol, fastf_t model_expansion)
{
    std::vector<const union tree *> members;
    if (!collect_union_terms(tree, members))
	return false;

    // Factor can increase the base displacement for an instance.
    // Require the bound even at the smallest possible displacement.
    const double limit = boolean_regularization_tolerance(tol) *
	BREP_BOOLEAN_REGULARIZATION_SCALES[0] / std::max(1.0, model_expansion);
    for (const auto *member : members) {
	rt_tgc_internal shape, cylinder;
	if (!read_tgc(shape, member, dbip, &tol) || !bound_tgc_taper(cylinder, shape, -limit))
	    return false;
    }
    return true;
}


static int
conv_tree(
    ON_Brep **b,
    const union tree *t,
    const struct db_i *dbip,
    const struct bn_tol *tol,
    BooleanRegularization *regularization,
    BooleanRegularizationBound bound,
    const ON_Brep *finite_context,
    std::string tree_path,
    fastf_t model_expansion,
    BooleanConversionState &state,
    int chain_op,
    const UnionMember *fixed_member,
    UnionSplit *split)
{
    if (b == NULL || *b == NULL || t == NULL || dbip == NULL) {
	record_tree_failure(state, RT_BREP_FAILURE_STAGE_TREE_STRUCTURE,
	    RT_BREP_FAILURE_REASON_INVALID_TREE, BREP_BOOLEAN_INVALID_INPUT,
	    tree_path, NULL, -1, regularization);
	if (b != NULL)
	    *b = NULL;
	return BREP_BOOLEAN_INVALID_INPUT;
    }

    if (t == state.planar_group && !state.prefer_planar) {
	state.prefer_planar = true;
	const int status = conv_tree(b, t, dbip, tol, regularization, bound,
	    finite_context, tree_path, model_expansion, state, chain_op);
	state.prefer_planar = false;
	return status;
    }

    // Keep the first clip of each stock piece intact on a local
    // retry. Moving both sides of an almost coincident joint can
    // leave the conflict in place and erase an unrelated thin end.
    if (regularization && (t == state.clips.stock || t == state.clips.reference))
	regularization = nullptr;

    // Preserve a successful group's parameterization for later curved
    // cuts. If it failed or required perturbation, retry the entire
    // polyhedral union. Repartitioning only the final pair cannot
    // recover a supporting plane lost in an earlier subtraction.
    // An exact regrouping can expose a new all-planar subtree. The
    // two planar flags bound this retry independently of tree ordering.
    if (!regularization && !state.prefer_planar &&
	!state.in_planar_union && t->tr_op == OP_UNION && polyhedral_expression(t, dbip)) {
	BooleanConversionState trial(state);
	ON_Brep *original = *b;
	state.in_planar_union = true;
	const int initial = conv_tree(b, t, dbip, tol, nullptr, bound, finite_context,
	    tree_path, model_expansion, state, chain_op);
	state.in_planar_union = false;
	const bool perturbed = initial >= BREP_BOOLEAN_SUCCESS && state.regularized_since(trial);
	if (!perturbed && !boolean_status_retryable(initial))
	    return initial;

	trial.prefer_planar = true;
	trial.retrying_exact = true;
	trial.capture_failure_snapshot = false;
	ON_Brep *owner = ON_Brep::New();
	ON_Brep *candidate = owner;
	const int status = conv_tree(&candidate, t, dbip, tol, nullptr, bound,
	    finite_context, tree_path, model_expansion, trial, chain_op);
	if (status >= BREP_BOOLEAN_SUCCESS) {
	    *original = *candidate;
	    *b = original;
	}
	delete_tree_conversion(candidate, owner);
	if (status < BREP_BOOLEAN_SUCCESS && status != BREP_BOOLEAN_BUDGET_EXCEEDED)
	    return initial;
	if (status == BREP_BOOLEAN_BUDGET_EXCEEDED)
	    *b = nullptr;
	trial.prefer_planar = false;
	trial.retrying_exact = state.retrying_exact;
	trial.capture_failure_snapshot = state.capture_failure_snapshot;
	trial.regularization_attempts = state.regularization_attempts;
	state = trial;
	return status;
    }

    // Containment also holds in exact plans built for a parent union.
    // A regularized retry can move individual cutters independently.
    const union tree *original = t;
    const bool at_root = t == state.root_tree;
    std::list<union tree> reduced_path;
    if (!regularization && t->tr_op == OP_SUBTRACT && chain_op != OP_SUBTRACT &&
	t->tr_b.tb_left && t->tr_b.tb_left->tr_op == OP_SUBTRACT) {
	if (const auto *reduced = without_covered_cuts(t, dbip, tol, reduced_path)) {
	    t = reduced;
	    tree_path += ".S";
	}
    }

    // Retry a chain at its enclosing operation. Local identities can
    // resolve adjacent operands before regularization moves them.
    const union tree *local_retry = nullptr;
    std::unique_ptr<BooleanConversionState> chain_trial;
    if (!regularization && !state.retrying_exact) {
	if (t->tr_op == OP_UNION)
	    local_retry = shared_wall_union(t, reduced_path);
	else if (t->tr_op == OP_INTERSECT && !finite_context)
	    local_retry = clip_before_cut(t, reduced_path);
	const bool chain = t->tr_op == OP_UNION ||
	    (t->tr_op == OP_SUBTRACT && !state.prefer_planar &&
	     t->tr_b.tb_left && t->tr_b.tb_left->tr_op == OP_SUBTRACT);
	if (local_retry || (chain && chain_op != t->tr_op))
	    chain_trial.reset(new BooleanConversionState(state));
    }

    ON_Brep *left = NULL, *right = NULL, *old = NULL;
    int ret = 0;
    bool retry_eligible = false;
    UnionMember retained;
    UnionSplit previous;
    bool check_neighbor_caps = false;
    const union tree *joint = nullptr;
    BooleanRegularizationBound right_bound = bound;
    enum rt_brep_failure_stage failure_stage = RT_BREP_FAILURE_STAGE_NONE;
    enum rt_brep_failure_reason failure_reason =
	RT_BREP_FAILURE_REASON_NONE;
    const char *failure_object = NULL;
    switch (t->tr_op) {
	case OP_UNION:
	case OP_INTERSECT:
	case OP_SUBTRACT:
	case OP_XOR:
	    if (t->tr_b.tb_left == NULL || t->tr_b.tb_right == NULL) {
		ret = BREP_BOOLEAN_INVALID_INPUT;
		failure_stage = RT_BREP_FAILURE_STAGE_TREE_STRUCTURE;
		failure_reason = RT_BREP_FAILURE_REASON_INVALID_TREE;
		break;
	    }
	    /* (A - B) - B = A - B.  Intersecting B with the face it just
	     * created can exhaust the surface intersection budget.  Evaluate
	     * the first cut normally, including operand validation, and skip
	     * the second only for identical unperturbed instances. */
	    if (t->tr_op == OP_SUBTRACT && regularization == NULL &&
		t->tr_b.tb_left->tr_op == OP_SUBTRACT &&
		trees_identical(t->tr_b.tb_left->tr_b.tb_right, t->tr_b.tb_right))
	    {
		return conv_tree(b, t->tr_b.tb_left, dbip, tol,
		    regularization, bound, finite_context, tree_path + ".L",
		    model_expansion, state);
	    }
	    if (t->tr_op == OP_SUBTRACT && regularization == NULL &&
		cancelled_subtraction_chain(t->tr_b.tb_left, t->tr_b.tb_right,
		    dbip, tol, bound, tree_path, model_expansion, state)) {
		(*b)->Destroy();
		return BREP_BOOLEAN_EMPTY;
	    }
	    // Perturbation retries can assign different offsets to occurrences
	    // of the same leaf.  Only compare reordered cuts in the original tree.
	    if (trees_identical(t->tr_b.tb_left, t->tr_b.tb_right) ||
		(!regularization && reordered_subtractions(t->tr_b.tb_left,
		    t->tr_b.tb_right)))
	    {
		if (t->tr_op == OP_UNION || t->tr_op == OP_INTERSECT) {
		    return conv_tree(b, t->tr_b.tb_left, dbip, tol,
			regularization, bound, finite_context, tree_path + ".L",
			model_expansion, state);
		}

		/* Validate/convert the operand once before declaring A-A or A xor A
		 * empty.  This preserves errors for missing or malformed operands. */
		ON_Brep *operand_owner = ON_Brep::New();
		ON_Brep *operand = operand_owner;
		const int operand_status = conv_tree(&operand,
		    t->tr_b.tb_left, dbip, tol, regularization, bound,
		    finite_context, tree_path + ".L", model_expansion, state);
		delete_tree_conversion(operand, operand_owner);
		if (operand_status >= BREP_BOOLEAN_SUCCESS) {
		    (*b)->Destroy();
		    return BREP_BOOLEAN_EMPTY;
		}
		return operand_status;
	    }
	    if (t->tr_op == OP_INTERSECT && !regularization && tol &&
		clipped_dsp(**b, t, dbip, tol))
		return BREP_BOOLEAN_SUCCESS;
	    if (at_root && (t->tr_op == OP_UNION || t->tr_op == OP_SUBTRACT) && !regularization && tol) {
		double displacement = 0.0;
		if (dsp_tiles(**b, t, dbip, tol, displacement)) {
		    state.maximum_primitive_approximation = std::max(
			state.maximum_primitive_approximation, displacement * model_expansion);
		    return BREP_BOOLEAN_SUCCESS;
		}
	    }
	    if (t->tr_op == OP_UNION && !regularization && tol &&
		clipped_union(**b, t, dbip, tol, model_expansion))
		return BREP_BOOLEAN_SUCCESS;

	    // (P union (A - B)) union B = (P union A) union B. Intersecting
	    // the newly cut wall with its own tool can exhaust the section
	    // budget. On a perturbation retry the two copies of B may differ.
	    if (t->tr_op == OP_UNION && !regularization) {
		const union tree *first = t->tr_b.tb_left;
		const union tree *second = t->tr_b.tb_right;
		const auto *uncut_first = without_matching_cut(first, second, OP_UNION, reduced_path);
		const auto *uncut_second = uncut_first ? nullptr :
		    without_matching_cut(second, first, OP_UNION, reduced_path);
		if (uncut_first || uncut_second) {
		    union tree simplified;
		    borrow_binary_operands(simplified, OP_UNION, uncut_first ? uncut_first : first,
			uncut_second ? uncut_second : second);
		    return conv_tree(b, &simplified, dbip, tol, regularization,
			bound, finite_context, tree_path + ".S", model_expansion, state);
		}
	    }
	    if (!regularization && (t->tr_op == OP_UNION || t->tr_op == OP_SUBTRACT ||
		(t->tr_op == OP_INTERSECT && !state.retrying_exact))) {
		std::list<union tree> path;
		union tree inner, difference;
		const union tree *first = t->tr_b.tb_left;
		const union tree *second = t->tr_b.tb_right;
		// The shallow and deep pair can justify cutting the planes
		// before the shell. Keep that information for ordering. The
		// exact plan will drop covered cuts when it is evaluated.
		const union tree *planar = t->tr_op == OP_SUBTRACT && chain_op != OP_SUBTRACT &&
		    !state.prefer_planar && original->tr_b.tb_left->tr_op == OP_SUBTRACT ?
		    ordered_subtractions(original, dbip, tol, CutOrder::GroupPlanes, path) : nullptr;
		const union tree *plane_group = nullptr;
		const union tree *ordered = planar;
		if (!ordered && t->tr_op == OP_SUBTRACT && chain_trial)
		    ordered = ordered_subtractions(t, dbip, tol, CutOrder::ShellFirst, path);
		const bool shell_first = ordered && !planar;
		if (!ordered && t->tr_op == OP_SUBTRACT && chain_trial)
		    ordered = cut_across_contact(t, dbip, tol, path);
		if (!ordered && t->tr_op == OP_SUBTRACT && chain_trial)
		    ordered = group_ellipsoid_cuts(t, dbip, tol, path, plane_group);
		if (ordered)
		    difference = *ordered;
		const bool grouped = t->tr_op != OP_UNION && !ordered &&
		    !state.grouping_cuts &&
		    group_coplanar_cuts(t, dbip, tol, inner, difference);
		std::vector<const union tree *> terms;
		const bool whole_union = t->tr_op == OP_UNION && chain_op != OP_UNION &&
		    collect_union_terms(t, terms);
		const auto *shared = whole_union && chain_trial && !state.prefer_planar ?
		    factor_disjoint_cuts(terms, dbip, tol, path) : nullptr;
		const auto *assembled = !shared && whole_union && chain_trial ?
		    join_bored_plate(terms, dbip, tol, path) : shared;
		if (assembled)
		    difference = *assembled;
		const bool joints = whole_union && chain_trial && !assembled &&
		    group_clipped_joints(t, terms, dbip, tol, path, JointOrder::SharedCut);
		const union tree *staged = nullptr;
		const bool clipped = t->tr_op == OP_UNION &&
		    (assembled || (whole_union && factor_clipped_union(terms, difference, path, staged, joints)) ||
		     join_at_shared_cut(first, second, dbip, inner, difference, path));
		const bool reordered = t->tr_op == OP_UNION ?
		    clipped || factor_common_cut(first, second, inner, difference, path) ||
		    join_before_boring(first, second, dbip, tol, difference, path) :
		    ordered || grouped || (t->tr_op == OP_SUBTRACT &&
			paired_tgc_cuts(first, second, dbip, tol, inner, difference));
		const union tree *plan = reordered ? &difference : nullptr;
		// A named curved member can itself contain an interrupted
		// planar group. The enclosing plan passes OP_UNION to keep
		// its own chain fixed. Independent combinations start anew.
		if (!plan && whole_union && chain_trial && !state.prefer_planar)
		    plan = group_named_planes(terms, dbip, path, plane_group);
		std::unique_ptr<NamedCuts> named;
		if (!plan && t->tr_op == OP_UNION && !state.retrying_exact &&
		    !state.in_planar_union && !state.prefer_planar &&
		    first->tr_op == OP_DB_LEAF && second->tr_op == OP_DB_LEAF) {
		    named.reset(new NamedCuts);
		    plan = named->join(first, second, dbip, path, state);
		}
		while (plan) {
		    // A reordered operation can be harder than the original.
		    // Keep the original tree as a fallback, within the
		    // same intersection work budget.
		    BooleanConversionState trial(state);
		    // Nested grouping retries in a chain of overlapping
		    // cutters would replay the same prefix exponentially.
		    trial.grouping_cuts = state.grouping_cuts || grouped;
		    // A failed reordered cut must fall back to the source
		    // tree before a local retry can perturb any operand.
		    trial.prefer_planar = state.prefer_planar || planar || shared;
		    // The first node built on the left spine is the shell.
		    // Limit the profile convention to its two direct leaves.
		    if (shell_first)
			trial.shell_pair = &path.front();
		    // An absorbed cut still leaves an independent subtree.
		    // Allow its own ordering retries, with the same cycle
		    // guard as an ordinary visit to this combination.
		    if (named && named->expanded)
			trial.active_combinations.insert(named->expanded);
		    else if (ordered || clipped || named)
			trial.retrying_exact = true;
		    if (named && state.occurrences)
			trial.occurrences = &named->sources;
		    // The association is fixed, but independent combinations
		    // still need their own exact retries and local bounds.
		    if (plane_group)
			trial.planar_group = plane_group;
		    trial.capture_failure_snapshot = false;
		    if (at_root)
			trial.root_tree = plan;
		    ON_Brep *candidate = *b;
		    const int status = conv_tree(&candidate, plan, dbip, tol,
			NULL, bound, finite_context, tree_path + ".S", model_expansion, trial,
			plane_group ? OP_UNION : OP_NOP);
		    if (status >= BREP_BOOLEAN_SUCCESS || status == BREP_BOOLEAN_BUDGET_EXCEEDED) {
			if (named && named->expanded)
			    trial.active_combinations.erase(named->expanded);
			trial.root_tree = state.root_tree;
			trial.shell_pair = state.shell_pair;
			trial.planar_group = state.planar_group;
			trial.occurrences = state.occurrences;
			trial.grouping_cuts = state.grouping_cuts;
			trial.prefer_planar = state.prefer_planar;
			trial.retrying_exact = state.retrying_exact;
			trial.capture_failure_snapshot = state.capture_failure_snapshot;
			state = trial;
			*b = candidate;
			return status;
		    }
		    (*b)->Destroy();
		    // Never branch again while replaying a larger expression.
		    plan = chain_trial && boolean_status_retryable(status) ? staged : nullptr;
		    staged = nullptr;
		}
	    }
	    if (t->tr_op == OP_XOR && regularization != NULL) {
		ret = regularized_tree_xor(*b, t->tr_b.tb_left,
		    t->tr_b.tb_right, dbip, tol, regularization, bound,
		    finite_context, tree_path, model_expansion, state);
		break;
	    }
	    if (t->tr_op == OP_INTERSECT) {
		if (!regularization) {
		    const union tree *first = t->tr_b.tb_left;
		    const union tree *second = t->tr_b.tb_right;
		    const bool cut_first = first->tr_op == OP_SUBTRACT;
		    if (cut_outside_intersection(cut_first ? first : second,
			    cut_first ? second : first, dbip, tol)) {
			union tree clipped;
			borrow_binary_operands(clipped, OP_INTERSECT,
			    cut_first ? first->tr_b.tb_left : first,
			    cut_first ? second : second->tr_b.tb_left);
			return conv_tree(b, &clipped, dbip, tol, NULL, bound,
			    finite_context, tree_path + ".S", model_expansion, state);
		    }
		}
		ret = evaluate_intersection_tree(*b, t, dbip, tol,
		    regularization, bound, finite_context, &retry_eligible,
		    tree_path, model_expansion, state);
		break;
	    }
	    if (t->tr_op == OP_SUBTRACT) {
		old = left = ON_Brep::New();
		ret = conv_tree(&left, t->tr_b.tb_left, dbip, tol,
		    regularization, bound, finite_context, tree_path + ".L",
		    model_expansion, state, OP_SUBTRACT);
		if (ret < BREP_BOOLEAN_SUCCESS) {
		    delete old;
		    break;
		}
		if (ret == BREP_BOOLEAN_EMPTY) {
		    (*b)->Destroy();
		    delete left;
		    break;
		}
		const ON_Brep *cut_context = left;
		/* A spatially disjoint subtractor cannot change the converted
		 * minuend.  Prove that before converting the right subtree so an
		 * irrelevant unsupported or geometrically invalid primitive does
		 * not reject an otherwise exact result.  Regularized evaluation is
		 * intentionally excluded because its perturbed bounds differ. */
		if (regularization == NULL) {
		    ON_BoundingBox left_bounds;
		    ON_BoundingBox right_bounds;
		    std::set<const struct directory *> active_combinations;
		    const int right_bounds_status = loose_subtree_bounds(
			right_bounds, t->tr_b.tb_right, dbip, tol,
			active_combinations);
		    // A bounded cutter supplies its own finite operands,
		    // including intersections inside named combinations.
		    // Starting with the minuend would clip the cutter to it
		    // and intersect the same boundaries again on subtraction.
		    if (right_bounds_status == LOOSE_SUBTREE_BOUNDS_AVAILABLE)
			cut_context = nullptr;
		    const fastf_t distance_tolerance = tol != NULL ?
			boolean_regularization_tolerance(*tol) : BN_TOL_DIST;
		    const bool boxes_disjoint = right_bounds_status == LOOSE_SUBTREE_BOUNDS_AVAILABLE &&
			brep_GetTrimmedBoundingBox(*left, left_bounds, false) &&
			bounding_boxes_separated(left_bounds, right_bounds, distance_tolerance);
		    if (boxes_disjoint || (tol && ZERO(state.maximum_regularization) &&
			    separated_arb_cut(t, dbip, tol)))
		    {
			**b = *left;
			delete left;
			return BREP_BOOLEAN_SUCCESS;
		    }
		}
		old = right = ON_Brep::New();
		right_bound = opposite_regularization_bound(bound);
		ret = conv_tree(&right, t->tr_b.tb_right, dbip, tol,
		    regularization, right_bound, cut_context, tree_path + ".R",
		    model_expansion, state);
		if (ret < BREP_BOOLEAN_SUCCESS) {
		    delete old;
		    delete left;
		    break;
		}
		if (ret == BREP_BOOLEAN_EMPTY) {
		    **b = *left;
		    delete left;
		    delete right;
		    return BREP_BOOLEAN_SUCCESS;
		}
		rt_half_internal plane;
		double depth;
		if (!regularization && tol && ZERO(state.maximum_regularization) &&
		    right->m_F.Count() == 3 && t->tr_b.tb_right->tr_op == OP_DB_LEAF &&
		    extrusion_clip(plane, depth, t, dbip))
		{
		    // The primitive conversion above validates the original
		    // cutter. Fall back to it if the planar trial fails.
		    ON_Brep cut;
		    ON_Brep *proxy = &cut;
		    if (bounded_halfspace_brep(&proxy, &plane, nullptr, left, *tol,
			    nullptr, right_bound, tree_path, model_expansion, depth))
		    {
			ON_Brep candidate;
			int status;
			if (try_boolean_proxy(status, candidate, left, proxy,
				BOOLEAN_DIFF, tree_path, tol, state)) {
			    **b = candidate;
			    delete left;
			    delete right;
			    return status;
			}
		    }
		}
	    } else {
		// A whole-tree retry can spend most of its time rebuilding
		// the sibling of a failed union operand. Evaluate that operand
		// first, preserving both its path and the final operand order.
		const bool left_first = regularization && t->tr_op == OP_UNION &&
		    state.failed_subtree == tree_path + ".L";
		const auto evaluate_child = [&](bool is_left, UnionSplit *parts) {
		    ON_Brep *&child = is_left ? left : right;
		    ON_Brep *owner = ON_Brep::New();
		    child = owner;
		    const int status = conv_tree(&child, is_left ? t->tr_b.tb_left : t->tr_b.tb_right,
			dbip, tol, regularization, bound, finite_context,
			tree_path + (is_left ? ".L" : ".R"), model_expansion, state, t->tr_op,
			nullptr, parts);
		    if (status < BREP_BOOLEAN_SUCCESS)
			delete owner;
		    return status;
		};
		ret = evaluate_child(left_first, nullptr);
		if (ret < BREP_BOOLEAN_SUCCESS)
		    break;
		const bool first_empty = ret == BREP_BOOLEAN_EMPTY;
		ON_Brep *const first = left_first ? left : right;
		const union tree *adjacent = t->tr_op == OP_UNION && !regularization &&
		    !first_empty && t->tr_b.tb_left->tr_op == OP_UNION ?
		    t->tr_b.tb_left->tr_b.tb_right : nullptr;
		// A pair of inserts spans two different masks. If joining
		// the shells first divided a shared rim, reuse the two
		// individual shells to attach the inserts in turn. This
		// changes only the association of already evaluated solids.
		const auto *member = t->tr_b.tb_right;
		const bool shared = adjacent &&
		    (shares_cut_wall(adjacent, member) || shares_cut_wall(member, adjacent) ||
		     (member->tr_op == OP_UNION && matching_insert(adjacent, member->tr_b.tb_right) &&
		      matching_insert(t->tr_b.tb_left->tr_b.tb_left, member->tr_b.tb_left)));
		// A prefix need not share the tools of its two neighbors.
		// Keep it intact while retrying just their planar union
		// before the shared cuts. Never branch inside an exact retry.
		if (adjacent && !shared && !state.retrying_exact &&
		    adjacent->tr_op == OP_SUBTRACT && t->tr_b.tb_right->tr_op == OP_SUBTRACT)
		    joint = factor_common_tools({adjacent, t->tr_b.tb_right}, dbip, reduced_path);
		// Independently clipped neighbors can meet at nearly coplanar
		// caps without sharing a cutter. Retain the last pair of operands
		// until the next union succeeds. Defer the face search to failure.
		check_neighbor_caps = adjacent && !shared && !joint && tol &&
		    !fixed_member && !state.retrying_exact && !state.prefer_planar;
		ret = evaluate_child(!left_first,
		    shared || joint || check_neighbor_caps ? &previous : nullptr);
		if (ret < BREP_BOOLEAN_SUCCESS) {
		    delete first;
		    break;
		}
		/* Union and XOR both have the empty set as their identity.
		 * Validate both children before propagating an empty result.
		 * A successful empty conversion has no surface to intersect. */
		if (first_empty || ret == BREP_BOOLEAN_EMPTY) {
		    if (first_empty && ret == BREP_BOOLEAN_EMPTY) {
			(*b)->Destroy();
		    } else {
			const bool left_empty = left_first ? first_empty : ret == BREP_BOOLEAN_EMPTY;
			**b = left_empty ? *right : *left;
			ret = BREP_BOOLEAN_SUCCESS;
		    }
		    delete left;
		    delete right;
		    break;
		}
	    }
	    if (ret >= BREP_BOOLEAN_SUCCESS) {
		// Perform NURBS evaluations
		if (t->tr_op == OP_UNION) {
		    const auto &node = t->tr_b;
		    const bool exact = tol && !regularization && !state.prefer_planar &&
			ZERO(state.maximum_regularization) && ZERO(state.maximum_primitive_approximation) &&
			ZERO(state.maximum_transform_approximation);
		    const double inner_expansion = tol && !regularization && !state.retrying_exact &&
			bound == BREP_BOOLEAN_REGULARIZATION_INNER ? std::max(1.0, model_expansion) : 0.0;
		    const bool contact = exact &&
			(planar_contact_union(node.tb_left, node.tb_right, dbip, tol) ||
			 planar_contact_union(node.tb_right, node.tb_left, dbip, tol));
		    if (exact && !fixed_member && !state.adjusted_plates &&
			mutually_cut_extrusions(node.tb_left, node.tb_right, dbip, tol) &&
			append_separate_shells(*b, *left, *right) == BREP_BOOLEAN_SUCCESS) {
			ret = BREP_BOOLEAN_SUCCESS;
		    }
		    // A regrouped member includes more than the adjacent
		    // source term. Rebuilding only that term would lose material.
		    else if (previous.prefix && ZERO(state.maximum_regularization) &&
			(!joint || !previous.regrouped)) {
			const auto build_pair = [&](ON_Brep *pair, BooleanConversionState &trial, bool factor) {
			    if (!factor)
				return evaluate_tree_boolean(pair, previous.member.get(), right,
				    BOOLEAN_UNION, tree_path + ".S.R", tol, nullptr, trial);
			    trial.retrying_exact = true;
			    const int status = conv_tree(&pair, joint, dbip, tol, nullptr, bound,
				finite_context, tree_path + ".S.R", model_expansion, trial);
			    // Both members' repairs were counted on the original pass.
			    trial.repaired_arb_count = state.repaired_arb_count;
			    trial.retrying_exact = false;
			    return status;
			};
			ret = join_shared_wall(**b, left, right, tree_path, tol,
			    state, contact, check_neighbor_caps, previous, split, joint != nullptr,
			    inner_expansion, build_pair);
		    }
		    // A displacement in the accumulated union can resolve
		    // the contact on its own. Try it before moving the new
		    // member as well, which would affect subsequent joins.
		    else if (!fixed_member || !fixed_member->solid ||
			!try_boolean_proxy(ret, **b,
			    fixed_member->left ? fixed_member->solid.get() : left,
			    fixed_member->left ? right : fixed_member->solid.get(),
			    BOOLEAN_UNION, tree_path, tol, state, regularization))
			ret = evaluate_tree_boolean(*b, left, right,
			    BOOLEAN_UNION, tree_path, tol, regularization, state, contact, inner_expansion);
		    if (split && !split->prefix && ret == BREP_BOOLEAN_SUCCESS) {
			split->prefix.reset(left);
			split->member.reset(right);
			left = right = nullptr;
		    }
		} else if (t->tr_op == OP_INTERSECT)
		    ret = evaluate_tree_boolean(*b, left, right,
			BOOLEAN_INTERSECT, tree_path, tol, regularization,
			state);
		else if (t->tr_op == OP_SUBTRACT)
		    ret = evaluate_tree_boolean(*b, left, right,
			BOOLEAN_DIFF, tree_path, tol, regularization, state);
		else if (t->tr_op == OP_XOR)
		    ret = evaluate_tree_boolean(*b, left, right,
			BOOLEAN_XOR, tree_path, tol, regularization, state);
		else {
		    bu_log("operation %d isn't supported yet.\n", t->tr_op);
		    ret = BREP_BOOLEAN_UNSUPPORTED;
		    failure_stage = RT_BREP_FAILURE_STAGE_TREE_STRUCTURE;
		    failure_reason = RT_BREP_FAILURE_REASON_UNSUPPORTED_OBJECT;
		}
	if (boolean_status_retryable(ret) && regularization == NULL &&
	    tol != NULL)
	{
	    // The shared clips have their own fixed operands. Retaining
	    // the entire clipped group would also freeze the other masks.
	    const bool shared_clips = t == state.clips.joint;
	    retry_eligible = shared_clips || breps_have_near_coplanar_planar_faces(left, right, *tol);
	    if (retry_eligible && !shared_clips && t->tr_op == OP_UNION && !at_root && !state.retrying_exact) {
		const bool left_group = t->tr_b.tb_left->tr_op == OP_UNION;
		const bool right_group = t->tr_b.tb_right->tr_op == OP_UNION;
		if (left_group != right_group) {
		    retained.left = right_group;
		    ON_Brep *&keep = retained.left ? left : right;
		    retained.solid.reset(keep);
		    keep = nullptr;
		}
	    }
	}
		delete left;
		delete right;
	    }
	    break;
	case OP_NOT:
	case OP_GUARD:
	case OP_XNOP:
	    bu_log("operation %d isn't supported yet.\n", t->tr_op);
	    ret = BREP_BOOLEAN_UNSUPPORTED;
	    failure_stage = RT_BREP_FAILURE_STAGE_TREE_STRUCTURE;
	    failure_reason = RT_BREP_FAILURE_REASON_UNSUPPORTED_OBJECT;
	    break;
	case OP_DB_LEAF:
	    {
		char *name = t->tr_l.tl_name;
	if (name == NULL || name[0] == '\0') {
	    ret = BREP_BOOLEAN_INVALID_INPUT;
	    failure_stage = RT_BREP_FAILURE_STAGE_TREE_STRUCTURE;
	    failure_reason = RT_BREP_FAILURE_REASON_INVALID_TREE;
	    break;
	}
	failure_object = name;
	fastf_t leaf_model_expansion = 1.0;
	if (!combined_expansion_bound(&leaf_model_expansion,
		model_expansion, t->tr_l.tl_mat))
	{
	    ret = BREP_BOOLEAN_INVALID_INPUT;
	    failure_stage = RT_BREP_FAILURE_STAGE_LEAF_TRANSFORM;
	    failure_reason = RT_BREP_FAILURE_REASON_INVALID_TRANSFORM;
	    break;
	}
	directory *dir;
		dir = db_lookup(dbip, name, LOOKUP_QUIET);
		if (dir != RT_DIR_NULL) {
		    rt_db_internal intern;
		    RT_DB_INTERNAL_INIT(&intern);
		    if (rt_db_get_internal(&intern, dir, dbip,
			    bn_mat_identity) < 0)
		    {
			ret = BREP_BOOLEAN_INVALID_INPUT;
			failure_stage = RT_BREP_FAILURE_STAGE_LEAF_IMPORT;
			failure_reason = RT_BREP_FAILURE_REASON_INVALID_OBJECT;
			break;
		    }
		    RT_CK_DB_INTERNAL(&intern);
		    if (intern.idb_type == ID_HALF) {
			struct rt_half_internal *halfspace =
			    (struct rt_half_internal *)intern.idb_ptr;
			if (halfspace == NULL ||
			    halfspace->magic != RT_HALF_INTERNAL_MAGIC)
			{
			    ret = BREP_BOOLEAN_INVALID_INPUT;
			    failure_stage = RT_BREP_FAILURE_STAGE_LEAF_CONVERSION;
			    failure_reason = RT_BREP_FAILURE_REASON_INVALID_OBJECT;
			} else if (finite_context == NULL) {
			    ret = BREP_BOOLEAN_FINITE_CONTEXT_REQUIRED;
			} else {
			    bool affine_halfspace_transform = true;
			    if (t->tr_l.tl_mat != NULL &&
				!bn_mat_is_identity(t->tr_l.tl_mat))
			    {
				ON_Xform affine_transform;
				fastf_t determinant = 0.0;
				affine_halfspace_transform =
				    brlcad_mat_to_opennurbs_affine(
					affine_transform, &determinant,
					t->tr_l.tl_mat);
			    }
			    if (!affine_halfspace_transform) {
				bu_log("Halfspace B-Rep conversion rejected a "
				    "non-affine leaf transform.\n");
				ret = BREP_BOOLEAN_INVALID_INPUT;
				failure_stage = RT_BREP_FAILURE_STAGE_LEAF_TRANSFORM;
				failure_reason = RT_BREP_FAILURE_REASON_INVALID_TRANSFORM;
			    } else {
				ret = bounded_halfspace_brep(b, halfspace,
				    t->tr_l.tl_mat, finite_context, *tol,
				    regularization, bound,
				    tree_path, leaf_model_expansion) ?
				    BREP_BOOLEAN_SUCCESS :
				    BREP_BOOLEAN_INDETERMINATE;
				if (ret < BREP_BOOLEAN_SUCCESS) {
				    failure_stage =
					RT_BREP_FAILURE_STAGE_LEAF_CONVERSION;
				    failure_reason =
					RT_BREP_FAILURE_REASON_BOOLEAN_INDETERMINATE;
				}
			    }
			}
		    } else if (intern.idb_type == ID_COMBINATION &&
			!state.active_combinations.insert(dir).second)
		    {
			bu_log("Combination B-Rep conversion detected a cyclic "
			    "reference to %s.\n", name);
			ret = BREP_BOOLEAN_INVALID_INPUT;
			failure_stage = RT_BREP_FAILURE_STAGE_TREE_STRUCTURE;
			failure_reason = RT_BREP_FAILURE_REASON_INVALID_TREE;
		    } else {
			if (state.adjusted_plates && intern.idb_type == ID_ARB8) {
			    const auto found = state.adjusted_plates->find(t);
			    if (found != state.adjusted_plates->end())
				*static_cast<rt_arb_internal *>(intern.idb_ptr) = found->second;
			}
			// Wind tapered profiles outward at the base. A reflected
			// frame otherwise reverses parameter traversal through
			// narrow cuts. Negating B and D together maps t to -t
			// on every section and keeps the seam and rulings fixed.
			if (state.shell_pair && intern.idb_type == ID_TGC &&
			    (t == state.shell_pair->tr_b.tb_left ||
			     t == state.shell_pair->tr_b.tb_right))
			{
			    auto *shape = static_cast<rt_tgc_internal *>(intern.idb_ptr);
			    if (shape && shape->magic == RT_TGC_INTERNAL_MAGIC &&
				reverse_tapered_profile(*shape))
			    {
				VREVERSE(shape->b, shape->b);
				VREVERSE(shape->d, shape->d);
			    }
			}
			const BooleanOccurrence *source = nullptr;
			std::unique_ptr<BooleanOccurrenceScope> scope;
			if (state.occurrences) {
			    const auto found = state.occurrences->find(t);
			    if (found != state.occurrences->end())
				source = &found->second;
			    if (source && intern.idb_type == ID_COMBINATION && intern.idb_ptr) {
				const auto *comb = static_cast<const rt_comb_internal *>(intern.idb_ptr);
				BooleanOccurrence root = *source;
				root.path += "/c";
				scope.reset(new BooleanOccurrenceScope(state, comb->tree, root));
			    }
			}
			ret = single_conversion(&intern, b, dbip, tol,
			    regularization, bound, finite_context,
			    tree_path, leaf_model_expansion, state);
			if (source && intern.idb_type != ID_COMBINATION &&
			    ret == BREP_BOOLEAN_SUCCESS && *b)
			    label_boolean_faces(**b, *source, name, tree_path, bound);
			if (intern.idb_type == ID_COMBINATION)
			    state.active_combinations.erase(dir);
		    }
		    if (ret == BREP_BOOLEAN_SUCCESS && *b != NULL &&
			intern.idb_type != ID_HALF)
		    {
		    if (t->tr_l.tl_mat != NULL && !bn_mat_is_identity(t->tr_l.tl_mat)) {
			    ON_Xform xform;
			    fastf_t determinant = 0.0;
			    fastf_t transform_approximation = 0.0;
			    ON_BoundingBox source_bounds;
			    if ((!brep_GetTrimmedBoundingBox(**b, source_bounds,
					false) &&
				    !(source_bounds = (*b)->BoundingBox()).IsValid()) ||
				!brlcad_mat_to_bounded_opennurbs_affine(xform,
				    &determinant, &transform_approximation,
				    t->tr_l.tl_mat, source_bounds, model_expansion,
				    *tol))
			    {
				ret = BREP_BOOLEAN_INVALID_INPUT;
				failure_stage = RT_BREP_FAILURE_STAGE_LEAF_TRANSFORM;
				failure_reason = RT_BREP_FAILURE_REASON_INVALID_TRANSFORM;
			    } else if ((*b)->Transform(xform)) {
				state.maximum_transform_approximation = std::max(
				    state.maximum_transform_approximation,
				    transform_approximation);
				if (determinant < 0.0)
				    (*b)->Flip();
				ret = converted_brep_status(*b,
				    intern.idb_meth != NULL ?
				    intern.idb_meth->ft_label : "primitive");
			    } else {
				ret = BREP_BOOLEAN_INDETERMINATE;
				failure_stage = RT_BREP_FAILURE_STAGE_LEAF_TRANSFORM;
				failure_reason = RT_BREP_FAILURE_REASON_INVALID_TRANSFORM;
			    }
			}
		    }
		    // A single primitive at the root never enters a Boolean.
		    // Duplicating its curves and surfaces for later splits
		    // can cost more memory than the entire converted solid.
		    if (!at_root && ret == BREP_BOOLEAN_SUCCESS && *b &&
			intern.idb_type != ID_COMBINATION) {
			const int first_key = state.topology->next;
			brep_boolean_track(**b, state.topology);
			if (state.trace_boolean)
			    bu_log("B-Rep Boolean leaf pid=%d path=%s keys=%d,%d object=%s\n",
				bu_pid(), tree_path.c_str(), first_key, state.topology->next, name);
		    }
		    rt_db_free_internal(&intern);
		} else {
		    bu_log("Cannot find %s.\n", name);
		    ret = BREP_BOOLEAN_INVALID_INPUT;
		    failure_stage = RT_BREP_FAILURE_STAGE_LEAF_LOOKUP;
		    failure_reason = RT_BREP_FAILURE_REASON_MISSING_OBJECT;
		}
		break;
	    }
	default:
	    bu_log("OPCODE NOT IMPLEMENTED: %d\n", t->tr_op);
	    ret = BREP_BOOLEAN_UNSUPPORTED;
	    failure_stage = RT_BREP_FAILURE_STAGE_TREE_STRUCTURE;
	    failure_reason = RT_BREP_FAILURE_REASON_UNSUPPORTED_OBJECT;
    }
    if (regularization != NULL && !regularization->IsSupported()) {
	ret = BREP_BOOLEAN_UNSUPPORTED;
    }
    // A named combination inside a leaf can regularize locally. Even a
    // successful union can then include a displaced child. Try the exact
    // regrouping before accepting that displacement or retrying the
    // entire expression at a different scale.
    const bool perturbed = chain_trial && t->tr_op == OP_UNION &&
	ret >= BREP_BOOLEAN_SUCCESS && state.regularized_since(*chain_trial);
    if (chain_trial && (perturbed || boolean_status_retryable(ret))) {
	std::list<union tree> path;
	const union tree *separate = nullptr;
	const union tree *alternate = local_retry ? local_retry :
	    (t->tr_op == OP_UNION ? factored_union(t, dbip, path, separate) :
		ordered_subtractions(t, dbip, tol, CutOrder::Retry, path));
	// Preserve an exact source-order join. Pairing the walls can
	// change which side of a narrow return acquires a split vertex.
	if (!alternate && t->tr_op == OP_UNION) {
	    std::vector<const union tree *> terms;
	    if (collect_union_terms(t, terms)) {
		// A locally displaced pair can close yet lose a thin wall.
		// With three terms there is just one other association in
		// source order. Try it before accepting the displacement.
		const bool triple = terms.size() == 3;
		if (group_clipped_joints(t, terms, dbip, tol, path, JointOrder::WallsFirst))
		    alternate = join_union_terms(terms, path);
		else {
		    // A child can recover a missing mate by displacing a
		    // primitive. Its successful return still leaves the flush
		    // supports eligible for the exact association. Inspect the
		    // original terms before balanced_union consumes them.
		    const auto *supported = !separate &&
			state.failure.boolean_failure.reason == BREP_BOOLEAN_FAILURE_REASON_OPEN_SSI_MISSING_MATE ?
			supported_union(terms, dbip, tol, path) : nullptr;
		    // Pairing from the left repeats (A u B) u C. With
		    // three terms the only other association joins the
		    // last two before either acquires cuts from A.
		    if (triple && t->tr_b.tb_left->tr_op == OP_UNION) {
			const auto *pair = join_union_terms({terms[1], terms[2]}, path);
			alternate = join_union_terms({terms[0], pair}, path);
		    } else if (!perturbed || triple) {
			const auto *balanced = balanced_union(terms, path);
			if (balanced && !trees_identical(t, balanced))
			    alternate = balanced;
		    }
		    if (supported && !trees_identical(t, supported) && !trees_identical(supported, alternate))
			separate = supported;
		}
	    }
	}
	if (t->tr_op == OP_SUBTRACT) {
	    // Ordering by removed volume can leave two overlapping tools
	    // in their original order. Exchange the cutters so either tool can
	    // meet the unbroken wall first.
	    const auto *reverse = ordered_subtractions(t, dbip, tol, CutOrder::Exchange, path);
	    if (reverse && !trees_identical(reverse, t) && !trees_identical(reverse, alternate))
		separate = reverse;
	}
	std::unique_ptr<ON_Brep> fallback;
	if (perturbed && (alternate || separate))
	    fallback.reset(ON_Brep::New(**b));
	int status = ret;
	const auto attempt = [&](const union tree *plan, const FlushSleeves *fit = nullptr) {
	    BooleanConversionState trial(*chain_trial);
	    trial.retrying_exact = true;
	    trial.capture_failure_snapshot = false;
	    if (fit) {
		trial.adjusted_plates = &fit->plates;
		trial.prefer_planar = true;
		trial.maximum_regularization = std::max(trial.maximum_regularization, fit->displacement);
		trial.failure = state.failure;
		++state.regularization_attempts;
	    }
	    ON_Brep *candidate = *b;
	    candidate->Destroy();
	    status = conv_tree(&candidate, plan, dbip, tol, NULL,
		bound, finite_context, tree_path + ".S", model_expansion, trial);
	    if (status >= BREP_BOOLEAN_SUCCESS || status == BREP_BOOLEAN_BUDGET_EXCEEDED) {
		trial.retrying_exact = false;
		trial.adjusted_plates = state.adjusted_plates;
		trial.prefer_planar = state.prefer_planar;
		trial.capture_failure_snapshot = state.capture_failure_snapshot;
		trial.regularization_attempts = state.regularization_attempts;
		state = trial;
		*b = candidate;
		return true;
	    }
	    (*b)->Destroy();
	    return false;
	};
	for (const auto *plan : {alternate, separate}) {
	    if (!plan)
		continue;
	    if (attempt(plan))
		return status;
	    if (!boolean_status_retryable(status))
		break;
	}
	if (!perturbed && t->tr_op == OP_UNION && tol && boolean_status_retryable(status)) {
	    FlushSleeves fit;
	    const auto *aligned = fit.join(t, dbip, *tol, std::max(1.0, model_expansion), path);
	    if (aligned && attempt(aligned, &fit))
		return status;
	}
	if (fallback)
	    **b = *fallback;
    }
    const bool local_retryable = boolean_status_retryable(ret) && !regularization &&
	!state.retrying_exact && !at_root;
    const bool taper_group = local_retryable && !retry_eligible && tol &&
	t->tr_op == OP_UNION && chain_op != OP_UNION &&
	state.failure.boolean_failure.reason == BREP_BOOLEAN_FAILURE_REASON_OPEN_SSI_MISSING_MATE &&
	bounded_taper_union(t, dbip, *tol, model_expansion);
    if (local_retryable && (retry_eligible || taper_group)) {
	for (fastf_t scale : BREP_BOOLEAN_REGULARIZATION_SCALES) {
	    if (taper_group && scale > BREP_BOOLEAN_REGULARIZATION_SCALES[0])
		break;
	    state.regularization_attempts++;
	    BooleanRegularization retry(scale);
	    ON_Brep *retry_owner = ON_Brep::New();
	    ON_Brep *retry_result = retry_owner;
	    bu_log("Retrying Boolean operation %d with regularized primitive "
		"operands at %.2g of modeling tolerance.\n", t->tr_op,
		static_cast<double>(scale));
	    const int retry_status = conv_tree(&retry_result, t, dbip, tol,
		&retry, bound, finite_context, tree_path, model_expansion,
		state, OP_NOP, &retained);
	    if (!retry.IsSupported()) {
		delete_tree_conversion(retry_result, retry_owner);
		ret = BREP_BOOLEAN_UNSUPPORTED;
		break;
	    }
	    if (retry_status >= BREP_BOOLEAN_SUCCESS) {
		**b = *retry_result;
		delete_tree_conversion(retry_result, retry_owner);
		ret = retry_status;
		state.maximum_regularization = std::max(
		    state.maximum_regularization, retry.MaximumMagnitude());
		break;
	    }
	    delete_tree_conversion(retry_result, retry_owner);
	    ret = retry_status;
	    if (!boolean_status_retryable(retry_status))
		break;
	}
    }
    if (ret < BREP_BOOLEAN_SUCCESS &&
	ret != BREP_BOOLEAN_FINITE_CONTEXT_REQUIRED &&
	state.failure.stage == RT_BREP_FAILURE_STAGE_NONE)
    {
	if (failure_stage == RT_BREP_FAILURE_STAGE_NONE) {
	    if (t->tr_op == OP_DB_LEAF) {
		failure_stage = RT_BREP_FAILURE_STAGE_LEAF_CONVERSION;
		failure_reason = ret == BREP_BOOLEAN_INDETERMINATE ?
		    brep_failure_reason(*b,
			RT_BREP_FAILURE_REASON_OUTPUT_INVALID) :
		    RT_BREP_FAILURE_REASON_NONE;
	    } else if (tree_boolean_operation(t->tr_op) >= 0) {
		failure_stage = RT_BREP_FAILURE_STAGE_BOOLEAN_EVALUATION;
		failure_reason = RT_BREP_FAILURE_REASON_BOOLEAN_INDETERMINATE;
	    } else {
		failure_stage = RT_BREP_FAILURE_STAGE_TREE_STRUCTURE;
		failure_reason = RT_BREP_FAILURE_REASON_INVALID_TREE;
	    }
	}
	record_tree_failure(state, failure_stage, failure_reason, ret,
	    tree_path, failure_object, tree_boolean_operation(t->tr_op),
	    regularization, NULL, NULL, *b, tol);
    }
    if (ret < BREP_BOOLEAN_SUCCESS) {
	*b = NULL;
    }

    return ret;
}


static void
initialize_conversion_info(struct rt_brep_conversion_info *info,
    enum rt_brep_conversion_fidelity fidelity)
{
    if (info == NULL)
	return;
    info->fidelity = fidelity;
    info->declared_relative_tolerance = 0.0;
    info->approximation_flags = 0;
    info->regularization_attempts = 0;
    info->whole_tree_regularization_attempts = 0;
    info->repaired_arb_count = 0;
    info->initial_status = BREP_BOOLEAN_INTERNAL_ERROR;
    initialize_failure_info(info->failure);
}


static void
mark_approximate_conversion(struct rt_brep_conversion_info &info,
    double relative_tolerance)
{
    info.fidelity = RT_BREP_CONVERSION_FIDELITY_APPROXIMATE;
    info.declared_relative_tolerance = std::max(
	info.declared_relative_tolerance, relative_tolerance);
}


static void
record_conversion_metrics(struct rt_brep_conversion_info *info,
    const BooleanConversionState &state, int initial_status)
{
    if (info == NULL)
	return;
    info->regularization_attempts = state.regularization_attempts;
    info->whole_tree_regularization_attempts =
	state.whole_tree_regularization_attempts;
    info->repaired_arb_count = state.repaired_arb_count;
    info->initial_status = initial_status;
    info->failure = state.failure;
    if (state.maximum_primitive_approximation > 0.0)
	info->approximation_flags |= RT_BREP_APPROXIMATION_PRIMITIVE;
    if (state.maximum_transform_approximation > 0.0)
	info->approximation_flags |= RT_BREP_APPROXIMATION_TRANSFORM;
    if (state.maximum_regularization > 0.0)
	info->approximation_flags |= RT_BREP_APPROXIMATION_REGULARIZATION;
    if (state.repaired_arb_count > 0)
	info->approximation_flags |= RT_BREP_APPROXIMATION_ARB_REPAIR;
}


static bool
collect_conversion_info(const union tree *subtree, const struct db_i *dbip,
    struct rt_brep_conversion_info &info,
    std::set<const struct directory *> &active_combinations,
    std::set<const struct directory *> &scanned_combinations)
{
    if (subtree == NULL || dbip == NULL)
	return false;

    switch (subtree->tr_op) {
	case OP_UNION:
	case OP_INTERSECT:
	case OP_SUBTRACT:
	case OP_XOR:
	    return collect_conversion_info(subtree->tr_b.tb_left, dbip, info,
		active_combinations, scanned_combinations) &&
		collect_conversion_info(subtree->tr_b.tb_right, dbip, info,
		active_combinations, scanned_combinations);
	case OP_DB_LEAF:
	    break;
	default:
	    return false;
    }

    const char *name = subtree->tr_l.tl_name;
    if (name == NULL || name[0] == '\0')
	return false;
    struct directory *directory = db_lookup(dbip, name, LOOKUP_QUIET);
    if (directory == RT_DIR_NULL)
	return false;

    struct rt_db_internal internal;
    RT_DB_INTERNAL_INIT(&internal);
    if (rt_db_get_internal(&internal, directory, dbip, bn_mat_identity) < 0)
	return false;

    bool complete = true;
    if (internal.idb_type == ID_CLINE) {
	// The nominal cylinder agrees with tessellation. FASTGEN volume
	// rays skip axial hits and clip chords using projected endpoints.
	// There is no geometric tolerance to declare for that difference.
	mark_approximate_conversion(info, 0.0);
	info.approximation_flags |= RT_BREP_APPROXIMATION_PRIMITIVE;
    } else if (internal.idb_type == ID_HRT) {
	mark_approximate_conversion(info, RT_HRT_BREP_RELATIVE_TOLERANCE);
	info.approximation_flags |= RT_BREP_APPROXIMATION_PRIMITIVE;
    } else if (internal.idb_type == ID_METABALL) {
	mark_approximate_conversion(info,
	    RT_METABALL_BREP_RELATIVE_TOLERANCE);
	info.approximation_flags |= RT_BREP_APPROXIMATION_PRIMITIVE;
    } else if (internal.idb_type == ID_COMBINATION) {
	const struct rt_comb_internal *combination =
	    static_cast<const struct rt_comb_internal *>(internal.idb_ptr);
	if (combination == NULL || combination->magic != RT_COMB_MAGIC ||
	    combination->tree == NULL ||
	    active_combinations.find(directory) != active_combinations.end())
	{
	    complete = false;
	} else if (scanned_combinations.find(directory) ==
	    scanned_combinations.end())
	{
	    active_combinations.insert(directory);
	    complete = collect_conversion_info(combination->tree, dbip, info,
		active_combinations, scanned_combinations);
	    active_combinations.erase(directory);
	    if (complete)
		scanned_combinations.insert(directory);
	}
    }
    rt_db_free_internal(&internal);
    return complete;
}


// A split can leave two copies of the same support, one shrunk to the
// surviving patch. Only identify them when the actual NURBS data agree
// in the original parameterization, including the restricted domain.
static bool
restricted_support(const ON_BrepFace &whole, const ON_BrepFace &part)
{
    const ON_NurbsSurface *base = ON_NurbsSurface::Cast(whole.SurfaceOf());
    const ON_NurbsSurface *patch = ON_NurbsSurface::Cast(part.SurfaceOf());
    if (!base || !patch || !base->Domain(0).Includes(patch->Domain(0)) ||
	!base->Domain(1).Includes(patch->Domain(1)) ||
	(base->Domain(0) == patch->Domain(0) && base->Domain(1) == patch->Domain(1)))
	return false;

    ON_NurbsSurface restricted(*base);
    for (int axis = 0; axis < 2; ++axis) {
	if (restricted.Domain(axis) != patch->Domain(axis) &&
	    !restricted.Trim(axis, patch->Domain(axis)))
	    return false;
    }
    return restricted.IsDuplicate(*patch, false, 0.0);
}


// A periodic seam can share a spatial edge without sharing a UV curve.
static bool
opposite_trims(const ON_BrepEdge &edge)
{
    if (edge.TrimCount() != 2)
	return false;
    const ON_BrepTrim &a = *edge.Trim(0);
    const ON_BrepTrim &b = *edge.Trim(1);
    ON_NurbsCurve left, right;
    return a.m_bRev3d != b.m_bRev3d && a.FaceIndexOf() != b.FaceIndexOf() &&
	a.GetNurbForm(left) == 1 && b.GetNurbForm(right) == 1 &&
	right.Reverse() && right.SetDomain(left.Domain().Min(), left.Domain().Max()) &&
	left.IsDuplicate(right, false, ON_ZERO_TOLERANCE);
}


// A loose 3D intersection edge may cross a nearby boundary even when
// the two UV trims partition a surface exactly. Remove only redundant
// internal cuts after the entire tree has been evaluated. Distance
// selects edges for inspection, never the equivalence of the surfaces.
static void
remove_redundant_cuts(ON_Brep &solid, double distance)
{
    std::unique_ptr<ON_Brep> trial;
    for (int i = 0; i < solid.m_E.Count(); ++i) {
	const ON_BrepEdge &edge = solid.m_E[i];
	if (!(edge.m_tolerance > distance) || !opposite_trims(edge))
	    continue;
	int a = edge.Trim(0)->FaceIndexOf();
	int b = edge.Trim(1)->FaceIndexOf();
	const ON_BrepFace &first = solid.m_F[a], &second = solid.m_F[b];
	if (first.m_si == second.m_si || first.m_bRev != second.m_bRev ||
	    first.LoopCount() != 1 || second.LoopCount() != 1)
	    continue;
	if (!restricted_support(first, second)) {
	    if (!restricted_support(second, first))
		continue;
	    std::swap(a, b);
	}

	if (!trial)
	    trial.reset(new ON_Brep(solid));
	ON_BrepFace &whole = trial->m_F[a], &part = trial->m_F[b];
	if (whole.m_face_index < 0 || part.m_face_index < 0)
	    continue;
	part.m_si = whole.m_si;
	part.SetProxySurface(whole.SurfaceOf());
	if (ON_BrepMergeFaces(*trial, a, b) < 0)
	    return;
    }
    if (!trial)
	return;

    // MergeFaces may remove more than one edge along a common border.
    // Check every removed pair before compacting away the source indices.
    for (int i = 0; i < solid.m_E.Count(); ++i) {
	if (trial->m_E[i].m_edge_index < 0 && !opposite_trims(solid.m_E[i]))
	    return;
    }
    if (!trial->Compact())
	return;
    trial->SetTrimIsoFlags();
    if (trial->IsValid() && trial->IsSolid())
	solid = *trial;
}


int
rt_comb_brep_status_info(ON_Brep **b, const struct rt_db_internal *ip,
    const struct bn_tol *tol, const struct db_i *dbip,
    struct rt_brep_conversion_info *info)
{
    initialize_conversion_info(info, RT_BREP_CONVERSION_FIDELITY_UNKNOWN);
    BooleanConversionState state;
    const char *failure_directory = getenv(
	"LIBRT_BREP_BOOLEAN_FAILURE_DIR");
    state.capture_failure_snapshot = failure_directory != NULL &&
	failure_directory[0] != '\0' && !BU_STR_EQUAL(failure_directory, "0");
    if (b == NULL || *b == NULL || ip == NULL || dbip == NULL ||
	ip->idb_magic != RT_DB_INTERNAL_MAGIC ||
	ip->idb_type != ID_COMBINATION || ip->idb_ptr == NULL ||
	dbip->dbi_magic != DBI_MAGIC)
    {
	record_tree_failure(state, RT_BREP_FAILURE_STAGE_TREE_STRUCTURE,
	    RT_BREP_FAILURE_REASON_INVALID_TREE, BREP_BOOLEAN_INVALID_INPUT,
	    "r", NULL, -1, NULL);
	record_conversion_metrics(info, state, BREP_BOOLEAN_INVALID_INPUT);
	if (b != NULL)
	    *b = NULL;
	return BREP_BOOLEAN_INVALID_INPUT;
    }

    RT_CK_DB_INTERNAL(ip);
    RT_CK_DBI(dbip);

    struct rt_comb_internal *cip;
    cip = (struct rt_comb_internal *)ip->idb_ptr;
    if (cip->magic != RT_COMB_MAGIC) {
	record_tree_failure(state, RT_BREP_FAILURE_STAGE_TREE_STRUCTURE,
	    RT_BREP_FAILURE_REASON_INVALID_OBJECT,
	    BREP_BOOLEAN_INVALID_INPUT, "r", NULL, -1, NULL);
	record_conversion_metrics(info, state, BREP_BOOLEAN_INVALID_INPUT);
	*b = NULL;
	return BREP_BOOLEAN_INVALID_INPUT;
    }
    RT_CK_COMB(cip);

    if (cip->tree == NULL) {
	record_tree_failure(state, RT_BREP_FAILURE_STAGE_TREE_STRUCTURE,
	    RT_BREP_FAILURE_REASON_INVALID_TREE, BREP_BOOLEAN_INVALID_INPUT,
	    "r", NULL, -1, NULL);
	record_conversion_metrics(info, state, BREP_BOOLEAN_INVALID_INPUT);
	*b = NULL;
	return BREP_BOOLEAN_INVALID_INPUT;
    }

    struct bn_tol default_tol = BN_TOL_INIT_TOL;
    const struct bn_tol *effective_tol = tol ? tol : &default_tol;
    int status = BREP_BOOLEAN_INTERNAL_ERROR;
    std::list<union tree> clip_path;
    try {
	state.root_tree = factor_shared_clips(cip->tree, clip_path, state.clips);
	PolyhedralCombinations combinations;
	state.prefer_planar = polyhedral_expression(cip->tree, dbip, &combinations);
	std::unique_ptr<BooleanOccurrenceScope> scope;
	if (state.capture_failure_snapshot) {
	    BooleanOccurrence root;
	    root.path = "r";
	    scope.reset(new BooleanOccurrenceScope(state, cip->tree, root));
	}
	status = conv_tree(b, state.root_tree, dbip, effective_tol, NULL,
	    BREP_BOOLEAN_REGULARIZATION_INNER, NULL, "r", 1.0, state);
    } catch (const std::exception &e) {
	bu_log("Combination B-Rep conversion failed: %s\n", e.what());
	status = BREP_BOOLEAN_INTERNAL_ERROR;
	record_tree_failure(state, RT_BREP_FAILURE_STAGE_BOOLEAN_EVALUATION,
	    RT_BREP_FAILURE_REASON_INTERNAL_ERROR, status, "r", NULL,
	    tree_boolean_operation(cip->tree->tr_op), NULL);
    } catch (...) {
	bu_log("Combination B-Rep conversion failed with an unknown exception.\n");
	status = BREP_BOOLEAN_INTERNAL_ERROR;
	record_tree_failure(state, RT_BREP_FAILURE_STAGE_BOOLEAN_EVALUATION,
	    RT_BREP_FAILURE_REASON_INTERNAL_ERROR, status, "r", NULL,
	    tree_boolean_operation(cip->tree->tr_op), NULL);
    }
    /* FINITE_CONTEXT_REQUIRED is private to the recursive evaluator.  Do not
     * leak it through public conversion metadata (or worker protocol fields)
     * when a standalone halfspace has no finite sibling context. */
    const int initial_status = status == BREP_BOOLEAN_FINITE_CONTEXT_REQUIRED ?
	BREP_BOOLEAN_UNSUPPORTED : status;
    if (initial_status < BREP_BOOLEAN_SUCCESS &&
	state.failure.stage == RT_BREP_FAILURE_STAGE_NONE)
    {
	const bool leaf = cip->tree->tr_op == OP_DB_LEAF;
	record_tree_failure(state, leaf ?
	    RT_BREP_FAILURE_STAGE_LEAF_CONVERSION :
	    RT_BREP_FAILURE_STAGE_BOOLEAN_EVALUATION,
	    failure_reason_for_status(initial_status,
		RT_BREP_FAILURE_REASON_NONE), initial_status, "r",
	    leaf ? cip->tree->tr_l.tl_name : NULL,
	    tree_boolean_operation(cip->tree->tr_op), NULL, NULL, NULL,
	    b != NULL ? *b : NULL, effective_tol);
    }
    const struct rt_brep_failure_info exact_failure = state.failure;

    /* A failed intermediate often no longer contains enough usable topology
     * to prove which original faces were coincident.  Retry the complete
     * combination for every otherwise-indeterminate result, using one
     * deterministic, Boolean-role-aware perturbation plan for the whole tree.
     * This is the B-Rep analogue of facetize's region-scoped fallback. */
    if (boolean_status_retryable(status)) {
	const unsigned int subtree_attempts = state.regularization_attempts;
	unsigned int whole_tree_attempts = 0;
	for (fastf_t scale : BREP_BOOLEAN_REGULARIZATION_SCALES) {
	    whole_tree_attempts++;
	    BooleanRegularization retry(scale);
	    BooleanConversionState retry_state;
	    retry_state.root_tree = cip->tree;
	    retry_state.prefer_planar = state.prefer_planar;
	    retry_state.failed_subtree = exact_failure.tree_path;
	    ON_Brep *retry_owner = ON_Brep::New();
	    ON_Brep *retry_result = retry_owner;
	    bu_log("Retrying complete combination with deterministic "
		"regularized primitive instances at %.2g of modeling "
		"tolerance.\n", static_cast<double>(scale));
	    int retry_status = BREP_BOOLEAN_INTERNAL_ERROR;
	    try {
		retry_status = conv_tree(&retry_result, cip->tree, dbip,
		    effective_tol, &retry, BREP_BOOLEAN_REGULARIZATION_INNER,
		    NULL, "r", 1.0, retry_state);
	    } catch (const std::exception &error) {
		bu_log("Whole-combination B-Rep retry failed: %s\n",
		    error.what());
		retry_status = BREP_BOOLEAN_INTERNAL_ERROR;
	    } catch (...) {
		bu_log("Whole-combination B-Rep retry failed with an unknown "
		    "exception.\n");
		retry_status = BREP_BOOLEAN_INTERNAL_ERROR;
	    }

	    if (!retry.IsSupported())
		retry_status = BREP_BOOLEAN_UNSUPPORTED;
	    if (retry_status >= BREP_BOOLEAN_SUCCESS) {
		if (retry_result != retry_owner)
		    delete retry_owner;
		*b = retry_result;
		state = retry_state;
		state.root_tree = cip->tree;
		state.failure = exact_failure;
		state.regularization_attempts += subtree_attempts +
		    whole_tree_attempts;
		state.whole_tree_regularization_attempts = whole_tree_attempts;
		state.maximum_regularization = std::max(
		    state.maximum_regularization, retry.MaximumMagnitude());
		status = retry_status;
		break;
	    }

	    delete_tree_conversion(retry_result, retry_owner);
	    status = retry_status;
	    state.regularization_attempts = subtree_attempts +
		whole_tree_attempts;
	    state.whole_tree_regularization_attempts = whole_tree_attempts;
	    /* No leaf accepted an offset, so larger scales would only repeat the
	     * identical exact geometry (for example a tree made solely of B-Reps).
	     * Preserve the original result and avoid three expensive no-op passes. */
	    if (retry.MaximumMagnitude() <= 0.0) {
		status = initial_status;
		break;
	    }
	    if (!boolean_status_retryable(retry_status))
		break;
	}
    }
    if (status == BREP_BOOLEAN_FINITE_CONTEXT_REQUIRED) {
	status = BREP_BOOLEAN_UNSUPPORTED;
    }
    if (status == BREP_BOOLEAN_SUCCESS) {
	// The Boolean kernel keeps complete ellipsoids for later
	// intersections.  Once the whole tree has been evaluated, limit
	// tracing to the surviving face domains.  ShrinkSurface returns
	// false when no smaller domain is available.
	if (state.evaluated_boolean && *b) {
	    bool changed = false;
	    for (int i = 0; i < (*b)->m_F.Count(); ++i) {
		ON_BrepFace &face = (*b)->m_F[i];
		const ON_Surface *surface = face.SurfaceOf();
		const bool poles = ON_NurbsSurface::Cast(surface) && surface->IsClosed(0) &&
		    surface->IsSingular(0) && surface->IsSingular(2);
		if ((ON_RevSurface::Cast(surface) || poles) && (*b)->ShrinkSurface(face))
		    changed = true;
	    }
	    if (changed && !(*b)->Compact())
		status = BREP_BOOLEAN_INTERNAL_ERROR;
	}
	if (status == BREP_BOOLEAN_SUCCESS)
	    status = converted_brep_status(*b, "Combination");
	if (status == BREP_BOOLEAN_SUCCESS && state.evaluated_boolean) {
	    remove_redundant_cuts(**b, effective_tol->dist);
	    // Changing the chart earlier can move a subsequent section
	    // even when the consolidated boundary agrees to roundoff.
	    brep_boolean_join_planar_partitions(**b);
	}
	if (status < BREP_BOOLEAN_SUCCESS) {
	    record_tree_failure(state, RT_BREP_FAILURE_STAGE_OUTPUT_VALIDATION,
		brep_failure_reason(*b,
		    RT_BREP_FAILURE_REASON_OUTPUT_INVALID), status, "r", NULL,
		tree_boolean_operation(cip->tree->tr_op), NULL, NULL, NULL,
		*b, effective_tol);
	}
    }
    if (status == BREP_BOOLEAN_EMPTY && *b != NULL &&
	(*b)->m_F.Count() != 0)
    {
	bu_log("Combination B-Rep conversion reported an empty result with faces.\n");
	status = BREP_BOOLEAN_INTERNAL_ERROR;
	record_tree_failure(state, RT_BREP_FAILURE_STAGE_OUTPUT_VALIDATION,
	    RT_BREP_FAILURE_REASON_OUTPUT_INVALID, status, "r", NULL,
	    tree_boolean_operation(cip->tree->tr_op), NULL, NULL, NULL, *b,
	    effective_tol);
    }
    if (*b)
	brep_boolean_forget(**b);
    if (state.capture_failure_snapshot && status == BREP_BOOLEAN_SUCCESS && *b) {
	for (int i = 0; i < (*b)->m_F.Count(); ++i)
	    brep_boolean_set_face_source((*b)->m_F[i], nullptr);
    }
    if (status < BREP_BOOLEAN_SUCCESS) {
	record_conversion_metrics(info, state, initial_status);
	*b = NULL;
    } else if (info != NULL) {
	initialize_conversion_info(info, RT_BREP_CONVERSION_FIDELITY_EXACT);
	std::set<const struct directory *> active_combinations;
	std::set<const struct directory *> scanned_combinations;
	try {
	    if (!collect_conversion_info(cip->tree, dbip, *info,
		    active_combinations, scanned_combinations))
	    {
		initialize_conversion_info(info,
		    RT_BREP_CONVERSION_FIDELITY_UNKNOWN);
	    }
	} catch (...) {
	    initialize_conversion_info(info,
		RT_BREP_CONVERSION_FIDELITY_UNKNOWN);
	}
	const double maximum_absolute_approximation = std::max(
	    static_cast<double>(state.maximum_regularization),
	    std::max(static_cast<double>(state.maximum_primitive_approximation),
		static_cast<double>(state.maximum_transform_approximation)));
	/* A zero-displacement ARB canonicalization preserves the point set, but
	 * it still repaired an invalid legacy encoding.  Report that intervention
	 * as approximate while retaining an honest zero declared displacement. */
	if (info->fidelity != RT_BREP_CONVERSION_FIDELITY_UNKNOWN &&
	    (maximum_absolute_approximation > 0.0 ||
	     state.repaired_arb_count > 0))
	{
	    double relative_tolerance = 0.0;
	    if (status == BREP_BOOLEAN_SUCCESS && *b != NULL) {
		const ON_BoundingBox bounds = (*b)->BoundingBox();
		const double diagonal = bounds.IsValid() ?
		    bounds.Diagonal().Length() : 0.0;
		if (std::isfinite(diagonal) && diagonal > SMALL_FASTF)
		    relative_tolerance = maximum_absolute_approximation / diagonal;
	    }
	    mark_approximate_conversion(*info, relative_tolerance);
	}
	record_conversion_metrics(info, state, initial_status);
    }
    return status;
}


int
rt_comb_brep_status(ON_Brep **b, const struct rt_db_internal *ip,
    const struct bn_tol *tol, const struct db_i *dbip)
{
    return rt_comb_brep_status_info(b, ip, tol, dbip, NULL);
}


void
rt_comb_brep(ON_Brep **b, const struct rt_db_internal *ip,
    const struct bn_tol *tol, const struct db_i *dbip)
{
    const int status = rt_comb_brep_status(b, ip, tol, dbip);
    if (status < BREP_BOOLEAN_SUCCESS) {
	bu_log("Combination B-Rep conversion failed: %s.\n",
	    ON_BooleanStatusDescription(status));
    }
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
