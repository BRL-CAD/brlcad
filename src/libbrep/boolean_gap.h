/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_BOOLEAN_GAP_H
#define LIBBREP_BOOLEAN_GAP_H

#include <algorithm>
#include <cmath>
#include <vector>

#include "bn/tol.h"
#include "brep.h"
#include "brep_defines.h"

// Resolve an ambiguous trim one decimal place below the usual intersection
// tolerance.  Reserve another place for distinguishing the sides of a cut
// from the computed section itself.
static constexpr double BOOLEAN_TRIM_REFINEMENT = 0.1;
static constexpr double BOOLEAN_REFINED_SSI_TOL = BOOLEAN_TRIM_REFINEMENT * INTERSECTION_TOL;
static constexpr double BOOLEAN_REFINED_TRIM_TOL = BOOLEAN_TRIM_REFINEMENT * BOOLEAN_REFINED_SSI_TOL;


// Two trims can have been transformed into this chart independently.
// The full intersection tolerance can hide a resolvable crossing.
inline double
boolean_uv_roundoff(double scale, double tolerance)
{
    constexpr double transform_roundoff = 256.0 * ON_EPSILON;
    return std::min(tolerance, transform_roundoff * scale);
}


inline double
boolean_coordinate_roundoff_tolerance(const ON_BoundingBox &bounds)
{
    if (!bounds.IsValid()) {
	return 0.0;
    }

    const double minimum_coordinate_scale = 1.0;
    double coordinate_scale = minimum_coordinate_scale;
    coordinate_scale = std::max(coordinate_scale, fabs(bounds.m_min.x));
    coordinate_scale = std::max(coordinate_scale, fabs(bounds.m_min.y));
    coordinate_scale = std::max(coordinate_scale, fabs(bounds.m_min.z));
    coordinate_scale = std::max(coordinate_scale, fabs(bounds.m_max.x));
    coordinate_scale = std::max(coordinate_scale, fabs(bounds.m_max.y));
    coordinate_scale = std::max(coordinate_scale, fabs(bounds.m_max.z));

    const double roundoff_multiplier = 2.0;
    const double tolerance = roundoff_multiplier *
	std::max(ON_ZERO_TOLERANCE, ON_EPSILON * coordinate_scale);
    return std::isfinite(tolerance) ? tolerance : 0.0;
}


inline ON_3dPoint
boolean_lifted_trim_endpoint(const ON_BrepTrim &trim, bool last)
{
    const ON_3dPoint uv = trim.PointAt(trim.Domain()[last]);
    return trim.SurfaceOf()->PointAt(uv.x, uv.y);
}


inline ON_3dPoint
boolean_trim_edge_endpoint(const ON_BrepTrim &trim, const ON_BrepEdge &edge, int end)
{
    const int side = trim.m_bRev3d ? 1 - end : end;
    return edge.PointAt(edge.Domain()[side]);
}


// Sewing can move a vertex without making every incident curve exact
// there. Only a corner resolved by both representations may locate a
// new subdivision on another edge.
inline bool
boolean_resolved_trim_vertex(const ON_BrepTrim &trim, bool last, double tolerance)
{
    const ON_BrepEdge *edge = trim.Edge();
    const ON_BrepVertex *vertex = trim.Vertex(last);
    if (!edge || !vertex || !trim.SurfaceOf() || !std::isfinite(tolerance) || !(tolerance > 0.0))
	return false;

    const ON_3dPoint point = vertex->Point();
    const ON_3dPoint model = boolean_trim_edge_endpoint(trim, *edge, last);
    const ON_3dPoint lifted = boolean_lifted_trim_endpoint(trim, last);
    return point.IsValid() && model.IsValid() && lifted.IsValid()
        && model.DistanceTo(point) <= tolerance && lifted.DistanceTo(point) <= tolerance;
}


// The model curves on either side of a corner can locate a cut
// more accurately than their sewn vertex. Require both lifts as
// well as a mated edge to corroborate that position.
inline ON_3dPoint
boolean_common_trim_endpoint(const ON_BrepTrim &trim, bool last, double tolerance)
{
    const ON_Brep *brep = trim.Brep();
    const auto *edge = trim.Edge();
    if (!brep || !edge || !trim.SurfaceOf() || !std::isfinite(tolerance) || !(tolerance > 0.0))
	return ON_3dPoint::UnsetPoint;
    const int next = last ? brep->NextTrim(trim.m_trim_index) : brep->PrevTrim(trim.m_trim_index);
    if (next < 0 || next >= brep->m_T.Count())
	return ON_3dPoint::UnsetPoint;
    const ON_BrepTrim &adjacent = brep->m_T[next];
    const auto *boundary = adjacent.Edge();
    if (!boundary || boundary == edge || boundary->TrimCount() != 2 || !adjacent.SurfaceOf() ||
	adjacent.m_vi[!last] != trim.m_vi[last])
	return ON_3dPoint::UnsetPoint;

    const auto point = boolean_lifted_trim_endpoint(trim, last);
    const auto agrees = [&](const ON_3dPoint &p) {
	return p.IsValid() && point.DistanceTo(p) <= tolerance;
    };
    if (!point.IsValid() || !agrees(boolean_trim_edge_endpoint(trim, *edge, last)) ||
	!agrees(boolean_lifted_trim_endpoint(adjacent, !last)) ||
	!agrees(boolean_trim_edge_endpoint(adjacent, *boundary, !last)))
	return ON_3dPoint::UnsetPoint;
    return point;
}


inline double
boolean_trim_endpoint_gap(const ON_BrepTrim &trim, const ON_BrepEdge &edge, int end)
{
    return boolean_lifted_trim_endpoint(trim, end).DistanceTo(boolean_trim_edge_endpoint(trim, edge, end));
}


struct BooleanTrimGap {
    ON_Line displacement;
    int trim;
    int end;
};


inline std::vector<BooleanTrimGap>
boolean_trim_gaps(const ON_Brep &first, const ON_Brep *second = nullptr,
    double tolerance = BN_TOL_DIST)
{
    std::vector<BooleanTrimGap> gaps;
    for (const ON_Brep *brep : {&first, second}) {
	if (!brep)
	    continue;
	for (int i = 0; i < brep->m_T.Count(); ++i) {
	    const ON_BrepTrim &trim = brep->m_T[i];
	    const ON_BrepEdge *edge = trim.Edge();
	    if (!edge)
		continue;
	    for (int end : {0, 1}) {
		ON_Line gap(boolean_lifted_trim_endpoint(trim, end),
		    boolean_trim_edge_endpoint(trim, *edge, end));
		if (gap.Length() > tolerance)
		    gaps.push_back({gap, i, end});
	    }
	}
    }
    return gaps;
}


// Indices and traversal direction can change during assembly. Match the
// lifted point and the model point independently, consuming each input
// displacement once so a duplicated gap is still observable.
inline bool
boolean_take_trim_gap(std::vector<BooleanTrimGap> &before, const BooleanTrimGap &gap, double roundoff)
{
    const auto found = std::find_if(before.begin(), before.end(), [&](const BooleanTrimGap &old) {
	return gap.displacement.from.DistanceTo(old.displacement.from) <= roundoff &&
	    gap.displacement.to.DistanceTo(old.displacement.to) <= roundoff;
    });
    if (found == before.end())
	return false;
    *found = before.back();
    before.pop_back();
    return true;
}


inline bool
boolean_has_new_trim_gaps(const ON_Brep &first, const ON_Brep &second,
    const ON_Brep &candidate, double tolerance, const std::vector<ON_Line> *sections = nullptr)
{
    auto input = boolean_trim_gaps(first, &second, tolerance);
    const double roundoff = boolean_coordinate_roundoff_tolerance(candidate.BoundingBox());
    for (const auto &gap : boolean_trim_gaps(candidate, nullptr, tolerance)) {
	if (boolean_take_trim_gap(input, gap, roundoff))
	    continue;
	if (!sections)
	    return true;
	// An unrelated gap of the same size gives no evidence that a
	// dropped section was needed. Match both ends in either order.
	const ON_Line &span = gap.displacement;
	for (const auto &cut : *sections) {
	    if ((span.from.DistanceTo(cut.from) <= roundoff && span.to.DistanceTo(cut.to) <= roundoff) ||
		(span.from.DistanceTo(cut.to) <= roundoff && span.to.DistanceTo(cut.from) <= roundoff))
		return true;
	}
    }
    return false;
}


#endif
