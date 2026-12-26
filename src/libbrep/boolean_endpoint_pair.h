/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_BOOLEAN_ENDPOINT_PAIR_H
#define LIBBREP_BOOLEAN_ENDPOINT_PAIR_H

#include <algorithm>
#include <cmath>

#include "brep.h"
#include "brep/intersect.h"

#include "brep_defines.h"
#include "boolean_gap.h"


struct BooleanBoundaryEndpointHit {
    ON_3dPoint m_point;
    int m_boundary_curve_index;
    double m_boundary_parameter;
    double m_curve_parameter;
};

enum class BooleanBoundaryEndpointMatch { Unidentified, Missing, Matched };

// A retained junction supplies native parameters on the actual boundary
// use. Missing means the identified junction is not on this loop; a nearby
// independent boundary must not replace it through a proximity search.
BREP_EXPORT BooleanBoundaryEndpointMatch brep_boolean_boundary_endpoint(
    const ON_Curve &, double, const ON_SimpleArray<ON_Curve *> &, double,
    BooleanBoundaryEndpointHit &);


static inline bool
boolean_boundary_hit_tangents(const ON_Curve &curve, double parameter,
    const ON_Curve &boundary, double boundary_parameter, bool allow_tangent)
{
    const ON_3dVector first = curve.TangentAt(parameter);
    const ON_3dVector second = boundary.TangentAt(boundary_parameter);
    return first.Length() > ON_ZERO_TOLERANCE && second.Length() > ON_ZERO_TOLERANCE &&
	(allow_tangent || first.IsParallelTo(second, ANGLE_TOL) == 0);
}


// A repair allowance can exceed the entire gap in an open chain.
// Require disjoint endpoint neighborhoods before using a source edge
// to close it. Otherwise a transverse edge passing near one point can
// be stretched to span both ends of the chain.
inline bool
boolean_connector_resolves_gap(const ON_Curve &connector,
    const ON_3dPoint &start, const ON_3dPoint &end)
{
    const double radius = 0.5 * start.DistanceTo(end);
    return connector.PointAtStart().DistanceTo(start) < radius &&
	connector.PointAtEnd().DistanceTo(end) < radius;
}


// A greedy join can leave the end of one chain on an interior
// joint of another. More than one such contact would require a
// choice of paths through the graph.
struct BooleanSectionBranch {
    int chain;
    int joint;
    bool at_start;
};


inline bool
boolean_unique_section_branch(const ON_PolyCurve &first,
    const ON_PolyCurve &second, BooleanSectionBranch &branch)
{
    const ON_PolyCurve *chains[] = {&first, &second};
    bool found = false;
    for (int index : {0, 1}) {
	const ON_PolyCurve &chain = *chains[index];
	const ON_PolyCurve &other = *chains[1 - index];
	for (int joint = 1; joint < chain.Count(); ++joint) {
	    const ON_3dPoint a = chain.SegmentCurve(joint - 1)->PointAtEnd();
	    const ON_3dPoint b = chain.SegmentCurve(joint)->PointAtStart();
	    for (bool start : {false, true}) {
		const ON_3dPoint p = start ? other.PointAtStart() : other.PointAtEnd();
		if (a.DistanceTo(p) >= ON_ZERO_TOLERANCE || b.DistanceTo(p) >= ON_ZERO_TOLERANCE)
		    continue;
		if (found)
		    return false;
		branch = {index, joint, start};
		found = true;
	    }
	}
    }
    return found;
}


static inline bool
boolean_curve_parameter_is_endpoint(
    double curve_parameter,
    const ON_Interval &curve_domain,
    double parameter_tolerance)
{
    ON_Interval domain = curve_domain;
    domain.MakeIncreasing();
    if (!domain.IsIncreasing() || !std::isfinite(curve_parameter) ||
	!std::isfinite(parameter_tolerance) || parameter_tolerance < 0.0)
    {
	return false;
    }

    return std::fabs(curve_parameter - domain.Min()) <= parameter_tolerance ||
	std::fabs(curve_parameter - domain.Max()) <= parameter_tolerance;
}


static inline bool
boolean_curve_hits_are_endpoint_only(
    const ON_SimpleArray<double> &curve_parameters,
    const ON_Interval &curve_domain,
    double parameter_tolerance)
{
    for (int parameter_index = 0;
	 parameter_index < curve_parameters.Count(); ++parameter_index)
    {
	if (!boolean_curve_parameter_is_endpoint(curve_parameters[parameter_index],
		curve_domain, parameter_tolerance))
	{
	    return false;
	}
    }

    return true;
}


// A closed rim may be a single trim or a chain of smooth segments.
// At a join both trims report the same hit. Give the forward loop
// walk a unique location by taking the start of the outgoing trim.
static inline bool
boolean_find_rim_vertex_hit(
    const ON_Curve &curve,
    double curve_parameter,
    const ON_SimpleArray<ON_Curve *> &boundary,
    const ON_Surface &surface,
    double tolerance,
    BooleanBoundaryEndpointHit &hit)
{
    if (!(tolerance > 0.0) || !std::isfinite(tolerance) ||
	    !boolean_curve_parameter_is_endpoint(curve_parameter, curve.Domain(), ON_ZERO_TOLERANCE))
	return false;

    const ON_3dPoint endpoint = curve.PointAt(curve_parameter);
    const ON_3dVector tangent = curve.TangentAt(curve_parameter);
    if (!endpoint.IsValid() || !(tangent.Length() > ON_ZERO_TOLERANCE))
	return false;
    int index = -1;
    for (int i = 0; i < boundary.Count(); ++i) {
	if (!boundary[i])
	    return false;
	if (boundary[i]->PointAtStart().DistanceTo(endpoint) <= tolerance) {
	    if (index >= 0)
		return false;
	    index = i;
	}
    }
    if (index < 0)
	return false;

    const ON_Curve &next = *boundary[index];
    const ON_3dPoint vertex = next.PointAtStart();
    const ON_3dVector after = next.TangentAt(next.Domain().Min());
    const ON_3dPoint model = surface.PointAt(endpoint.x, endpoint.y);
    const auto coincident = [&](const ON_3dPoint &uv) {
	const ON_3dPoint p = surface.PointAt(uv.x, uv.y);
	return p.IsValid() && model.IsValid() && model.DistanceTo(p) <= INTERSECTION_TOL;
    };
    if (!vertex.IsValid() || !next.Domain().IsIncreasing() || !coincident(vertex) ||
	    !(after.Length() > ON_ZERO_TOLERANCE) || tangent.IsParallelTo(after, ANGLE_TOL))
	return false;
    if (boundary.Count() == 1) {
	if (!next.IsClosed())
	    return false;
    } else {
	// Use only existing vertices here. A near hit or a corner
	// can put the two branches on different sides of the cut.
	const ON_Curve &prev = *boundary[(index + boundary.Count() - 1) % boundary.Count()];
	const ON_3dVector before = prev.TangentAt(prev.Domain().Max());
	const ON_3dPoint end = prev.PointAtEnd();
	if (vertex.DistanceTo(endpoint) > ON_ZERO_TOLERANCE ||
		!end.IsValid() || end.DistanceTo(endpoint) > std::min(tolerance, ON_ZERO_TOLERANCE) ||
		!coincident(end) || before.IsParallelTo(after, ANGLE_TOL) != 1 ||
		tangent.IsParallelTo(before, ANGLE_TOL))
	    return false;
    }

    hit.m_point = vertex;
    hit.m_boundary_curve_index = index;
    hit.m_boundary_parameter = next.Domain().Min();
    hit.m_curve_parameter = curve_parameter;
    return true;
}


static inline bool
boolean_find_exact_boundary_endpoint_hit(
    const ON_Curve *curve,
    double curve_parameter,
    const ON_SimpleArray<ON_Curve *> &boundary,
    double intersection_tolerance,
    BooleanBoundaryEndpointHit &hit,
    bool allow_tangent = false,
    const ON_Surface *support = nullptr)
{
    /* Parameter-space tolerances are derived from the surface metric and can
     * legitimately be smaller than ON_ZERO_TOLERANCE on high-scale surfaces.
     * Reject only a nonpositive tolerance; imposing the global OpenNURBS
     * constant here discards otherwise exact endpoint incidences. */
    if (curve == NULL || boundary.Count() < 1 ||
	!std::isfinite(intersection_tolerance) ||
	intersection_tolerance <= 0.0)
    {
	return false;
    }

    ON_Interval curve_domain = curve->Domain();
    curve_domain.MakeIncreasing();
    if (!curve_domain.IsIncreasing() ||
	!boolean_curve_parameter_is_endpoint(curve_parameter, curve_domain,
	    ON_ZERO_TOLERANCE))
    {
	return false;
    }

    const ON_3dPoint endpoint = curve->PointAt(curve_parameter);
    if (!endpoint.IsValid()) {
	return false;
    }

    const auto identified = brep_boolean_boundary_endpoint(*curve, curve_parameter,
	boundary, intersection_tolerance, hit);
    if (identified == BooleanBoundaryEndpointMatch::Missing)
	return false;
    if (identified == BooleanBoundaryEndpointMatch::Matched)
	return boolean_boundary_hit_tangents(*curve, curve_parameter,
	    *boundary[hit.m_boundary_curve_index], hit.m_boundary_parameter, allow_tangent);

    bool found = false;
    for (int boundary_index = 0; boundary_index < boundary.Count();
	 ++boundary_index)
    {
	const ON_Curve *boundary_curve = boundary[boundary_index];
	if (boundary_curve == NULL) {
	    return false;
	}

	ON_ClassArray<ON_PX_EVENT> events;
	if (!ON_Intersect(endpoint, *boundary_curve, events,
		intersection_tolerance))
	{
	    continue;
	}
	if (events.Count() != 1) {
	    return false;
	}

	const ON_PX_EVENT &event = events[0];
	const ON_Interval boundary_domain = boundary_curve->Domain();
	if (event.m_type != ON_PX_EVENT::pcx_point ||
	    !boundary_domain.Includes(event.m_b[0]) ||
	    !event.m_A.IsValid() || !event.m_B.IsValid() ||
	    event.m_A.DistanceTo(endpoint) > ON_ZERO_TOLERANCE)
	{
	    return false;
	}

	// Independent fits can round the same point differently in UV.
	// Only recover an incidence inside the original search radius
	// when both parameters lift to the same point at model precision.
	const double gap = event.m_B.DistanceTo(endpoint);
	if (gap > ON_ZERO_TOLERANCE) {
	    if (!support || gap > intersection_tolerance)
		return false;
	    const ON_3dPoint cut = support->PointAt(endpoint.x, endpoint.y);
	    const ON_3dPoint rim = support->PointAt(event.m_B.x, event.m_B.y);
	    if (!cut.IsValid() || !rim.IsValid() ||
		cut.DistanceTo(rim) > boolean_coordinate_roundoff_tolerance(support->BoundingBox()))
		return false;
	}

	const ON_3dPoint boundary_start = boundary_curve->PointAtStart();
	const ON_3dPoint boundary_end = boundary_curve->PointAtEnd();
	if (!boundary_start.IsValid() || !boundary_end.IsValid() ||
	    event.m_B.DistanceTo(boundary_start) <= intersection_tolerance ||
	    event.m_B.DistanceTo(boundary_end) <= intersection_tolerance)
	{
	    return false;
	}

	if (!boolean_boundary_hit_tangents(*curve, curve_parameter,
		*boundary_curve, event.m_b[0], allow_tangent))
	{
	    return false;
	}

	if (found) {
	    return false;
	}

	hit.m_point = event.m_B;
	hit.m_boundary_curve_index = boundary_index;
	hit.m_boundary_parameter = event.m_b[0];
	hit.m_curve_parameter = curve_parameter;
	found = true;
    }

    return found;
}


// The caller has already resolved a corner to the start of its
// outgoing trim. Only the opposite end needs a unique trim interior.
static inline bool
boolean_endpoint_opposite_vertex(
    const ON_Curve *curve,
    const ON_SimpleArray<ON_Curve *> &boundary,
    int outgoing, double parameter, double point_tolerance,
    double parameter_tolerance, BooleanBoundaryEndpointHit &hit)
{
    if (!curve || outgoing < 0 || outgoing >= boundary.Count() || !boundary[outgoing])
	return false;
    const ON_Interval domain = curve->Domain();
    if (!boolean_curve_parameter_is_endpoint(parameter, domain, parameter_tolerance) ||
	domain.Length() <= 2.0 * parameter_tolerance)
	return false;

    const bool start = parameter < domain.Mid();
    const ON_3dPoint vertex = boundary[outgoing]->PointAtStart();
    const ON_3dPoint endpoint = start ? curve->PointAtStart() : curve->PointAtEnd();
    if (!endpoint.IsValid() || !vertex.IsValid() ||
	endpoint.DistanceTo(vertex) > std::min(point_tolerance, ON_ZERO_TOLERANCE) ||
	!boolean_find_exact_boundary_endpoint_hit(curve, start ? domain.Max() : domain.Min(),
	    boundary, point_tolerance, hit, true))
	return false;

    // A tangency on either incident trim may follow the rim.
    const int incoming = outgoing ? outgoing - 1 : boundary.Count() - 1;
    return hit.m_boundary_curve_index != incoming && hit.m_boundary_curve_index != outgoing &&
	hit.m_point.DistanceTo(vertex) > point_tolerance;
}


// A section can start on a trim and cross a different trim before
// ending outside the face. Keep the measured crossing at its own
// parameter. Only a unique transverse endpoint can complete the cut.
static inline bool
boolean_endpoint_opposite_crossing(
    const ON_Curve *curve,
    const ON_SimpleArray<ON_Curve *> &boundary,
    int crossed, double parameter, double point_tolerance,
    double parameter_tolerance, BooleanBoundaryEndpointHit &hit)
{
    if (!curve || crossed < 0 || crossed >= boundary.Count() || !boundary[crossed])
	return false;
    const ON_Interval domain = curve->Domain();
    if (!domain.IsIncreasing() || !domain.Includes(parameter, true) ||
	boolean_curve_parameter_is_endpoint(parameter, domain, parameter_tolerance))
	return false;

    BooleanBoundaryEndpointHit first, last;
    const bool start = boolean_find_exact_boundary_endpoint_hit(curve,
	domain.Min(), boundary, point_tolerance, first);
    const bool end = boolean_find_exact_boundary_endpoint_hit(curve,
	domain.Max(), boundary, point_tolerance, last);
    if (start == end)
	return false;

    hit = start ? first : last;
    const ON_3dPoint crossing = curve->PointAt(parameter);
    return hit.m_boundary_curve_index != crossed && crossing.IsValid() &&
	hit.m_point.DistanceTo(crossing) > point_tolerance;
}


// An apparent overlap between two interior runs may be a single
// contact at a joint of the section. Require both incident curves
// to meet the same trim there. Two joints can bound a real run along
// the boundary, even if they are closer than the search tolerance.
static inline bool
boolean_isolated_boundary_joint(
    const ON_Curve *linked,
    const ON_SimpleArray<ON_Curve *> &boundary,
    const ON_Interval &overlap,
    const ON_Interval &neighbors,
    double tolerance,
    BooleanBoundaryEndpointHit &hit)
{
    const ON_PolyCurve *chain = ON_PolyCurve::Cast(linked);
    if (!chain || chain->Count() < 2)
	return false;

    const ON_3dPoint start = chain->PointAt(overlap.Min());
    const ON_3dPoint end = chain->PointAt(overlap.Max());
    int joint = -1;
    for (int i = 1; i < chain->Count(); ++i) {
	const double t = chain->SegmentDomain(i).Min();
	if (!neighbors.Includes(t, true))
	    continue;
	const ON_3dPoint point = chain->PointAt(t);
	if (point.DistanceTo(start) > tolerance && point.DistanceTo(end) > tolerance &&
	    !overlap.Includes(t))
	    continue;
	if (joint >= 0)
	    return false;
	joint = i;
    }
    if (joint < 0)
	return false;

    const ON_Curve *left = chain->SegmentCurve(joint - 1);
    const ON_Curve *right = chain->SegmentCurve(joint);
    BooleanBoundaryEndpointHit other;
    if (!left || !right ||
	!boolean_find_exact_boundary_endpoint_hit(left, left->Domain().Max(),
	    boundary, tolerance, hit, true) ||
	!boolean_find_exact_boundary_endpoint_hit(right, right->Domain().Min(),
	    boundary, tolerance, other, true) ||
	hit.m_boundary_curve_index != other.m_boundary_curve_index ||
	hit.m_point.DistanceTo(other.m_point) > ON_ZERO_TOLERANCE)
	return false;

    hit.m_curve_parameter = chain->SegmentDomain(joint).Min();
    return true;
}


static inline bool
boolean_find_certified_open_curve_endpoint_pair(
    const ON_Curve *curve,
    const ON_SimpleArray<ON_Curve *> &boundary,
    double intersection_tolerance,
    BooleanBoundaryEndpointHit hits[2],
    bool allow_tangent = false,
    bool allow_same_boundary = false,
    const ON_Surface *support = nullptr)
{
    if (curve == NULL || hits == NULL) {
	return false;
    }

    ON_Interval curve_domain = curve->Domain();
    curve_domain.MakeIncreasing();
    if (!curve_domain.IsIncreasing()) {
	return false;
    }

    const ON_3dPoint curve_start = curve->PointAtStart();
    const ON_3dPoint curve_end = curve->PointAtEnd();
    if (!curve_start.IsValid() || !curve_end.IsValid() ||
	curve_start.DistanceTo(curve_end) <= ON_ZERO_TOLERANCE ||
	!boolean_find_exact_boundary_endpoint_hit(curve, curve_domain.Min(),
	    boundary, intersection_tolerance, hits[0], allow_tangent, support) ||
	!boolean_find_exact_boundary_endpoint_hit(curve, curve_domain.Max(),
	    boundary, intersection_tolerance, hits[1], allow_tangent, support))
    {
	return false;
    }

    if (allow_tangent && !allow_same_boundary &&
	hits[0].m_boundary_curve_index == hits[1].m_boundary_curve_index)
    {
	return false;
    }

    return hits[0].m_point.DistanceTo(hits[1].m_point) >
	intersection_tolerance;
}


// On a long strip a hit in parameter space can still miss the rim
// in the model, so check the lifts independently.
inline bool
boolean_rim_hit_agrees(const ON_Curve &cut, const ON_SimpleArray<ON_Curve *> &rim,
    const ON_Surface &surface, const BooleanBoundaryEndpointHit &hit, double roundoff)
{
    const ON_3dPoint a = cut.PointAt(hit.m_curve_parameter);
    const ON_3dPoint b = rim[hit.m_boundary_curve_index]->PointAt(hit.m_boundary_parameter);
    const ON_3dPoint p = surface.PointAt(a.x, a.y);
    const ON_3dPoint q = surface.PointAt(b.x, b.y);
    return p.IsValid() && q.IsValid() && p.DistanceTo(q) <= roundoff;
}


// Two ends that already cross distinct sides need no connector.
inline bool
boolean_crosses_rim(const ON_Curve &cut, const ON_SimpleArray<ON_Curve *> &rim,
    const ON_Surface &surface, double roundoff)
{
    BooleanBoundaryEndpointHit hits[2];
    if (!boolean_find_certified_open_curve_endpoint_pair(&cut, rim, ON_ZERO_TOLERANCE, hits) ||
	hits[0].m_boundary_curve_index == hits[1].m_boundary_curve_index)
	return false;

    return boolean_rim_hit_agrees(cut, rim, surface, hits[0], roundoff) &&
	boolean_rim_hit_agrees(cut, rim, surface, hits[1], roundoff);
}


// Two nearby ends on one rim can bound an exposed corner. Joining
// them would turn an existing part of the rim into an interior cut.
// Require distinct, noninterleaving chords on an affine face.
inline bool
boolean_separate_rim_chords(const ON_Curve &a, const ON_Curve &b,
    const ON_SimpleArray<ON_Curve *> &rim, const ON_Surface &surface,
    double roundoff, double trim_tolerance)
{
    if (a.Degree() != 1 || a.SpanCount() != 1 || b.Degree() != 1 || b.SpanCount() != 1)
	return false;

    const auto lift = [&](const ON_3dPoint &p) { return surface.PointAt(p.x, p.y); };
    const ON_3dPoint first[] = {lift(a.PointAtStart()), lift(a.PointAtEnd())};
    const ON_3dPoint second[] = {lift(b.PointAtStart()), lift(b.PointAtEnd())};
    int i = -1, j = -1;
    for (int u : {0, 1}) {
	for (int v : {0, 1}) {
	    const double gap = first[u].DistanceTo(second[v]);
	    if (gap > INTERSECTION_TOL)
		continue;
	    if (i >= 0 || !(gap > 2.0 * roundoff))
		return false;
	    i = u;
	    j = v;
	}
    }
    if (i < 0)
	return false;

    BooleanBoundaryEndpointHit left[2], right[2];
    if (!boolean_find_certified_open_curve_endpoint_pair(&a, rim, ON_ZERO_TOLERANCE, left) ||
	!boolean_find_certified_open_curve_endpoint_pair(&b, rim, ON_ZERO_TOLERANCE, right) ||
	!boolean_rim_hit_agrees(a, rim, surface, left[i], roundoff) ||
	!boolean_rim_hit_agrees(b, rim, surface, right[j], roundoff) ||
	!boolean_rim_hit_agrees(a, rim, surface, left[1 - i], trim_tolerance) ||
	!boolean_rim_hit_agrees(b, rim, surface, right[1 - j], trim_tolerance))
	return false;

    // Walk from the common side. The later departure must return
    // first, or the chords cross before reaching the opposite rim.
    const int side = left[i].m_boundary_curve_index;
    if (side != right[j].m_boundary_curve_index ||
	rim[side]->Degree() != 1 || rim[side]->SpanCount() != 1)
	return false;
    const int count = rim.Count();
    const int x = (left[1 - i].m_boundary_curve_index - side + count) % count;
    const int y = (right[1 - j].m_boundary_curve_index - side + count) % count;
    return x && y && x != y &&
	(left[i].m_boundary_parameter < right[j].m_boundary_parameter) == (x > y);
}


#endif
