/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_BOOLEAN_LOOP_H
#define LIBBREP_BOOLEAN_LOOP_H

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <utility>
#include <set>
#include <vector>

#include "bg/plane.h"
#include "brep.h"
#include "brep/intersect.h"
#include "nurbs_overlap.h"
#include "affine_surface.h"
#include "boolean_assembly.h"
#include "boolean_chart.h"
#include "boolean_gap.h"
#include "boolean_topology.h"


// Only arrangements can identify shared or projected vertices.
// During clipping a crossing must lie inside the two curves.
enum class BooleanEndpointMode { Ignore, Shared, Project };


// The tolerance bands of two straight trims can overlap far from the
// nearest endpoint. A point inside both segments cannot be a crossing
// if the entire rim stays on one side of the cut. Leave endpoint hits
// and potential full overlaps to the boundary tests.
inline bool
boolean_spurious_line_hit(const ON_Curve &cut, const ON_Curve &rim,
    const ON_X_EVENT &hit, double tolerance)
{
    if (hit.m_type != ON_X_EVENT::ccx_point || cut.Degree() != 1 || rim.Degree() != 1 ||
	cut.SpanCount() != 1 || rim.SpanCount() != 1 || cut.Dimension() != 2 || rim.Dimension() != 2)
	return false;
    const ON_3dPoint a = cut.PointAtStart(), b = cut.PointAtEnd();
    const ON_3dPoint c = rim.PointAtStart(), d = rim.PointAtEnd();
    if (hit.m_A[0].DistanceTo(a) <= tolerance || hit.m_A[0].DistanceTo(b) <= tolerance ||
	hit.m_B[0].DistanceTo(c) <= tolerance || hit.m_B[0].DistanceTo(d) <= tolerance)
	return false;
    ON_3dVector normal(a.y - b.y, b.x - a.x, 0.0);
    if (!normal.Unitize())
	return false;
    const double scale = std::max({1.0, a.MaximumCoordinate(), b.MaximumCoordinate(),
	c.MaximumCoordinate(), d.MaximumCoordinate()});
    const double roundoff = boolean_uv_roundoff(scale, tolerance);
    const double first = normal * (c - a), last = normal * (d - a);
    return (std::min(first, last) > roundoff && std::max(first, last) > tolerance) ||
	(std::max(first, last) < -roundoff && std::min(first, last) < -tolerance);
}


// With positive weights, one sign change of the Bezier controls
// implies exactly one crossing of the supporting line. A shallow
// crossing can stay in the overlap band for a long time, so stop
// on parameter resolution rather than distance to the line.
static double
boolean_bracketed_crossing(const ON_NurbsCurve &curve, const ON_3dPoint &origin,
    const ON_3dVector &normal, int last_side)
{
    ON_Interval bracket = curve.Domain();
    for (int i = 0; i < std::numeric_limits<double>::digits; ++i) {
	const double mid = bracket.Mid();
	if (!bracket.Includes(mid, true))
	    break;
	const double offset = normal * (curve.PointAt(mid) - origin);
	if (offset * last_side > 0.0)
	    bracket[1] = mid;
	else
	    bracket[0] = mid;
    }
    return bracket.Mid();
}


// The controls can certify a unique proper crossing, or support at
// a clamped endpoint or interpolated interior knot. Strict sides away
// from the contact rule out any further roots.
// Preserve the side-change certificate separately from mere contact.
static bool
boolean_isolated_line_hit(const ON_Curve &cut, const ON_Curve &boundary,
    double tolerance, double &cut_parameter, double &boundary_parameter,
    BooleanEndpointMode endpoints = BooleanEndpointMode::Ignore,
    bool *proper_crossing = nullptr)
{
    if (proper_crossing)
	*proper_crossing = false;
    if (cut.Degree() != 1 || cut.SpanCount() != 1)
	return false;

    const bool recover_endpoints = endpoints == BooleanEndpointMode::Project;
    const bool polyline = recover_endpoints && boundary.Degree() == 1 &&
	boundary.SpanCount() > 1;
    // The same section may reach the splitter inside a polycurve
    // and the clipper as a separate polyline. Only a parameter-
    // preserving conversion maps the contact back to both.
    ON_NurbsCurve joined;
    const ON_NurbsCurve *curve = ON_NurbsCurve::Cast(&boundary);
    if (!curve) {
	const ON_PolyCurve *poly = ON_PolyCurve::Cast(&boundary);
	if ((!polyline && (!poly || poly->Count() < 1)) || boundary.GetNurbForm(joined) != 1)
	    return false;
	curve = &joined;
    }
    // A unique proper crossing does not depend on endpoint ownership.
    // Resolve it before a proximity event can move a shared corner.
    const bool can_cross = curve->SpanCount() == 1 &&
	cut.Dimension() == 2 && boundary.Dimension() == 2;
    if ((!polyline && curve->Degree() < 2) || !curve->IsClamped())
	return false;

    // A degree-one rational segment is straight, but its
    // parameter need not be the fraction along the chord.
    double start_weight = 1.0, end_weight = 1.0;
    if (!ON_LineCurve::Cast(&cut)) {
	ON_NurbsCurve segment;
	if (cut.GetNurbForm(segment) != 1 || segment.CVCount() != 2 ||
	    (!recover_endpoints && segment.IsRational()))
	    return false;
	start_weight = segment.Weight(0);
	end_weight = segment.Weight(1);
	if (!(start_weight > ON_ZERO_TOLERANCE) || !(end_weight > ON_ZERO_TOLERANCE))
	    return false;
    }

    const ON_Line line(cut.PointAtStart(), cut.PointAtEnd());
    ON_3dVector normal(-line.Direction().y, line.Direction().x, 0.0);
    if (!normal.Unitize())
	return false;
    const double scale = std::max({1.0, line.from.MaximumCoordinate(),
	line.to.MaximumCoordinate()});
    const double transforms = recover_endpoints ? 2.0 : 1.0;
    const double roundoff = boolean_uv_roundoff(transforms * scale, tolerance);
    int first = -1, count = 0, side = 0;
    bool crossing = false;
    for (int i = 0; i < curve->CVCount(); ++i) {
	ON_3dPoint p;
	if (!(curve->Weight(i) > ON_ZERO_TOLERANCE) || !curve->GetCV(i, p) || !p.IsValid())
	    return false;
	const double d = normal * (p - line.from);
	if (std::fabs(d) <= roundoff) {
	    if (!count)
		first = i;
	    if (i != first + count)
		return false;
	    ++count;
	} else {
	    const int sign = d > 0.0 ? 1 : -1;
	    if (side && side != sign) {
		if (!can_cross || crossing || count)
		    return false;
		crossing = true;
	    }
	    side = sign;
	}
    }

    if (!crossing && !count)
	return false;
    const bool endpoint = count && (first == 0 || first + count == curve->CVCount());
    // A single control on the line at the tip of a polyline is an
    // isolated contact. Two consecutive ones imply a shared span.
    if (polyline && !endpoint)
	return false;
    if (crossing) {
	// Near an existing endpoint the topology can also require a rim
	// contact. Keep the ordinary events until both ends are resolved.
	if (count || std::fabs(normal * (curve->PointAtStart() - line.from)) <= tolerance ||
	    std::fabs(normal * (curve->PointAtEnd() - line.from)) <= tolerance)
	    return false;
	boundary_parameter = boolean_bracketed_crossing(*curve, line.from, normal, side);
    } else if (endpoint) {
	// A whole span of controls on the line would allow overlap.
	if (endpoints == BooleanEndpointMode::Ignore || count > curve->Degree())
	    return false;
	boundary_parameter = first == 0 ? curve->Domain().Min() : curve->Domain().Max();
    } else {
	constexpr int tangent_controls = 3; // Contact and one neighbour on each side.
	const int knot_controls = 2 * curve->Degree() + 1;
	if (count != tangent_controls || curve->CVCount() < knot_controls)
	    return false;
	const int center = first + 1;
	boundary_parameter = curve->Knot(center);
	if (!EQUAL(boundary_parameter, curve->Knot(center + curve->Degree() - 1)))
	    return false;
    }
    const ON_3dPoint touch = curve->PointAt(boundary_parameter);
    if (curve == &joined && !(boundary.PointAt(boundary_parameter).DistanceTo(touch) <= roundoff))
	return false;
    if (endpoint) {
	// The one-sided controls rule out a second crossing. Use the
	// existing vertex before a proximity test can turn a tangent
	// into a short overlap. Only the retry may add a new vertex
	// in the interior of the line.
	const double vertex_tol = std::min(tolerance, ON_ZERO_TOLERANCE);
	for (int end : {0, 1}) {
	    const double t = cut.Domain()[end];
	    if (touch.DistanceTo(cut.PointAt(t)) <= vertex_tol) {
		cut_parameter = t;
		return true;
	    }
	}
	if (!recover_endpoints)
	    return false;
    }
    double fraction;
    if (!line.ClosestPointTo(touch, &fraction))
	return false;
    if (crossing && !(fraction > 0.0 && fraction < 1.0))
	return false;
    fraction = std::clamp(fraction, 0.0, 1.0);
    const double numerator = fraction * start_weight;
    cut_parameter = cut.Domain().ParameterAt(numerator /
	(numerator + (1.0 - fraction) * end_weight));
    const bool resolved = cut.PointAt(cut_parameter).DistanceTo(touch) <= roundoff;
    if (proper_crossing)
	*proper_crossing = resolved && crossing;
    return resolved;
}


// Directed intervals start at the proposed contact. For positive
// weights, separating the remaining controls excludes a second hit
// even if subdivision cannot shrink the proximity band.
inline bool
boolean_separated_arcs(const ON_Curve &rim, const ON_Interval &rim_arc,
    const ON_Curve &cut, const ON_Interval &cut_arc,
    const ON_Surface *surface, double point_tolerance)
{
    ON_Interval intervals[] = {rim_arc, cut_arc};
    const double parameters[] = {rim_arc[0], cut_arc[0]};
    const ON_Curve *curves[] = {&rim, &cut};
    ON_NurbsCurve pieces[2];
    ON_3dPointArray controls[2];
    ON_3dPoint points[2];
    ON_3dVector directions[2];
    int endpoints[2];
    ON_BoundingBox bounds;
    for (int index : {0, 1}) {
	const bool at_start = intervals[index].IsIncreasing();
	intervals[index].MakeIncreasing();
	auto &piece = pieces[index];
	if (!intervals[index].IsIncreasing() || !curves[index]->Domain().Includes(intervals[index]) ||
	    curves[index]->GetNurbForm(piece) != 1 || !piece.Trim(intervals[index]) ||
	    piece.Domain() != intervals[index] || !piece.IsValid() || !piece.IsClamped())
	    return false;
	controls[index].Reserve(piece.CVCount());
	for (int i = 0; i < piece.CVCount(); ++i) {
	    ON_3dPoint point;
	    if (!(piece.Weight(i) > 0.0) || !std::isfinite(piece.Weight(i)) ||
		!piece.GetCV(i, point) || !point.IsValid() || !bounds.Set(point, bounds.IsValid()))
		return false;
	    controls[index].Append(point);
	}
	endpoints[index] = at_start ? 0 : piece.CVCount() - 1;
	points[index] = controls[index][endpoints[index]];
	directions[index] = piece.TangentAt(at_start ? piece.Domain().Min() : piece.Domain().Max());
	if (!at_start)
	    directions[index] = -directions[index];
	if (!directions[index].Unitize())
	    return false;
    }
    const double scale = std::max({1.0, bounds.m_min.MaximumCoordinate(),
	bounds.m_max.MaximumCoordinate()});
    const double roundoff = boolean_uv_roundoff(scale, point_tolerance);
    if (points[0].DistanceTo(points[1]) > 2.0 * roundoff)
	return false;

    // A UV coincidence can hide a resolvable gap on a stretched
    // surface. Include endpoint conversion error in the model budget.
    ON_3dPoint contacts[2][2] = {{curves[0]->PointAt(parameters[0]), points[0]},
	{curves[1]->PointAt(parameters[1]), points[1]}};
    ON_BoundingBox model_bounds;
    for (auto &contact : contacts) {
	for (auto &point : contact) {
	    if (!point.IsValid())
		return false;
	    if (surface)
		point = surface->PointAt(point.x, point.y);
	    if (!point.IsValid() || !model_bounds.Set(point, model_bounds.IsValid()))
		return false;
	}
    }
    const double uncertainty = contacts[0][0].DistanceTo(contacts[0][1]) +
	contacts[0][1].DistanceTo(contacts[1][1]) + contacts[1][1].DistanceTo(contacts[1][0]);
    if (uncertainty > boolean_coordinate_roundoff_tolerance(model_bounds))
	return false;

    ON_3dVector normal = directions[0] - directions[1];
    if (!normal.Unitize())
	return false;
    for (int index : {0, 1}) {
	for (int i = 0; i < controls[index].Count(); ++i) {
	    const ON_3dPoint &point = controls[index][i];
	    long double distance = 0.0L;
	    for (int d = 0; d < 3; ++d)
		distance += (static_cast<long double>(point[d]) - points[1][d]) * normal[d];
	    if (index)
		distance = -distance;
	    if (!std::isfinite(distance))
		return false;
	    // Only the designated contact control may touch the plane.
	    // A shared run or a returning arc cannot satisfy both hulls.
	    if (i == endpoints[index]) {
		if (distance < 0.0L)
		    return false;
	    } else if (!(distance > roundoff)) {
		return false;
	    }
	}
    }
    return true;
}


// Two short splines can fit entirely inside the intersection tolerance.
// Require identical native endpoints before applying the hull test
// without a surface to check the model-space distance.
inline bool
boolean_short_curve_contact(const ON_Curve &first, const ON_Curve &second,
    double tolerance, double &a, double &b)
{
    if (first.Dimension() != 2 || second.Dimension() != 2 ||
	first.Degree() <= 1 || second.Degree() <= 1 ||
	!(tolerance > 0.0) || !std::isfinite(tolerance))
	return false;
    // Splitting a circular trim preserves its native parameter, but
    // evaluating the two copies of the split point can round differently.
    // On the same oriented circle, adjacent pieces spanning at most
    // half a turn cannot meet again. Use the shared parameter directly.
    const auto *left = ON_ArcCurve::Cast(&first);
    const auto *right = ON_ArcCurve::Cast(&second);
    if (left && right) {
	if (left->Domain().Min() > right->Domain().Min())
	    std::swap(left, right);
	const ON_Arc &x = left->m_arc, &y = right->m_arc;
	const double split = left->Domain().Max();
	if (!EQUAL(split, right->Domain().Min()) || x.Center() != y.Center() ||
	    !EQUAL(x.Radius(), y.Radius()) || x.plane.zaxis != y.plane.zaxis ||
	    x.AngleRadians() + y.AngleRadians() > ON_PI)
	    return false;
	const double scale = std::max(x.Radius(), x.Center().MaximumCoordinate());
	if (left->PointAtEnd().DistanceTo(right->PointAtStart()) > boolean_uv_roundoff(scale, tolerance))
	    return false;
	a = split;
	b = right->Domain().Min();
	if (left != &first)
	    std::swap(a, b);
	return true;
    }
    const ON_3dPoint p[] = {first.PointAtStart(), first.PointAtEnd()};
    if (!(p[0].DistanceTo(p[1]) < tolerance))
	return false;
    const ON_3dPoint q[] = {second.PointAtStart(), second.PointAtEnd()};
    if (!(q[0].DistanceTo(q[1]) < tolerance))
	return false;
    const ON_Interval u = first.Domain(), v = second.Domain();
    for (int i : {0, 1}) {
	for (int j : {0, 1}) {
	    if (p[i] != q[j])
		continue;
	    if (!boolean_separated_arcs(first, ON_Interval(u[i], u[1 - i]),
		    second, ON_Interval(v[j], v[1 - j]), nullptr, tolerance))
		return false;
	    a = u[i];
	    b = v[j];
	    return true;
	}
    }
    return false;
}


// A proximity overlap can be a single transverse endpoint contact.
// Opposite control hulls certify that the complete reported arcs
// separate after that contact, even when neither curve is straight.
inline bool
boolean_isolated_overlap_contact(const ON_Curve &rim, const ON_Curve &cut,
    const ON_X_EVENT &event, const ON_Surface *surface, double point_tolerance,
    double parameter_tolerance, double &rim_parameter, double &cut_parameter)
{
    if (event.m_type != ON_X_EVENT::ccx_overlap || rim.Dimension() != 2 ||
	cut.Dimension() != 2 || !(point_tolerance > 0.0) ||
	!std::isfinite(point_tolerance) || !(parameter_tolerance >= 0.0) ||
	!std::isfinite(parameter_tolerance))
	return false;
    const ON_Interval domain = cut.Domain();
    if (!domain.IsIncreasing())
	return false;
    const auto terminal = [&](int i) {
	return std::fabs(event.m_b[i] - domain.Min()) <= parameter_tolerance ||
	    std::fabs(event.m_b[i] - domain.Max()) <= parameter_tolerance;
    };
    if (terminal(0) == terminal(1))
	return false;
    const int end = terminal(0) ? 0 : 1;
    const double parameters[] = {event.m_a[end],
	std::fabs(event.m_b[end] - domain.Min()) <= parameter_tolerance ? domain.Min() : domain.Max()};
    if (!boolean_separated_arcs(rim, ON_Interval(parameters[0], event.m_a[1 - end]),
	    cut, ON_Interval(parameters[1], event.m_b[1 - end]), surface, point_tolerance))
	return false;
    rim_parameter = parameters[0];
    cut_parameter = parameters[1];
    return true;
}


// Two sides of a pointed corner can cross the same trim closer
// together than the vertex tolerance. Merging those events turns
// the exposed end of the corner into a self-loop. Only constrain
// the tolerance for isolated, oppositely directed crossings that
// can be separated even after accounting for the crossing angles.
static inline bool
boolean_corner_crossings(const ON_Curve &boundary, const ON_Curve &incoming,
    const ON_Curve &outgoing, double tolerance, ON_3dPoint &a, ON_3dPoint &b)
{
    if (boundary.SpanCount() != 1 || boundary.Degree() < 2 ||
	incoming.Degree() != 1 || outgoing.Degree() != 1)
	return false;

    const ON_3dPoint tip = incoming.PointAtEnd();
    const ON_3dPoint start = incoming.PointAtStart(), end = outgoing.PointAtEnd();
    const double scale = std::max({1.0, start.MaximumCoordinate(),
	tip.MaximumCoordinate(), end.MaximumCoordinate()});
    const double roundoff = boolean_uv_roundoff(scale, tolerance);
    if (tip.DistanceTo(outgoing.PointAtStart()) > roundoff ||
	(tip - start) * (end - tip) >= 0.0)
	return false;

    double s, t, u, v;
    if (!boolean_isolated_line_hit(incoming, boundary, tolerance, s, t) ||
	!boolean_isolated_line_hit(outgoing, boundary, tolerance, u, v))
	return false;

    const double first = ON_CrossProduct(incoming.TangentAt(s), boundary.TangentAt(t)).z;
    const double second = ON_CrossProduct(outgoing.TangentAt(u), boundary.TangentAt(v)).z;
    if (!(first * second < 0.0))
	return false;
    a = boundary.PointAt(t);
    b = boundary.PointAt(v);
    return a.DistanceTo(b) > roundoff * (1.0 / std::fabs(first) + 1.0 / std::fabs(second));
}


template <typename Visitor>
static bool
for_each_boolean_bezier_span(const ON_NurbsCurve &curve, Visitor visit,
    const ON_Interval *clip = nullptr)
{
    bool found = false;
    for (int span = 0; span <= curve.CVCount() - curve.Order(); ++span) {
	const int knot = span + curve.Order() - 2;
	const ON_Interval domain(curve.Knot(knot), curve.Knot(knot + 1));
	ON_Interval part;
	if (!domain.IsIncreasing() ||
	    (clip && (!part.Intersection(domain, *clip) || !part.IsIncreasing())))
	    continue;
	ON_BezierCurve bezier;
	if (!curve.ConvertSpanToBezier(span, bezier) ||
	    (clip && part != domain && !bezier.Trim(domain.NormalizedParameterAt(part))) ||
	    !visit(bezier))
	    return false;
	found = true;
    }
    return found;
}


static bool
boolean_add_span_bounds(const ON_BezierCurve &span, ON_BoundingBox &bounds)
{
    for (int i = 0; i < span.CVCount(); ++i) {
	ON_3dPoint point;
	const double weight = span.Weight(i);
	if (!(weight > 0.0) || !std::isfinite(weight) || !span.GetCV(i, point) ||
	    !point.IsValid() || !bounds.Set(point, bounds.IsValid()))
	    return false;
    }
    return bounds.IsValid();
}


// A short curved arc may separate distinct cuts. Bound it only after
// topology identifies its endpoints. Including the origin in that box
// makes even a collapsed segment look long after translation.
static inline bool
boolean_collapsible_segment(const ON_Curve &curve, double tolerance, bool same_node)
{
    if (curve.IsLinear(tolerance))
	return curve.PointAtStart().DistanceTo(curve.PointAtEnd()) < tolerance;
    if (!same_node)
	return false;
    const ON_BoundingBox bounds = curve.BoundingBox();
    return bounds.IsValid() && bounds.Diagonal().Length() < tolerance;
}


// The endpoints and intervening vertices bound every straight span,
// even when the path doubles back on itself.
inline bool
boolean_polyline_bounds(const ON_PolylineCurve &path, const ON_Interval &clip,
    const ON_3dPoint &start, const ON_3dPoint &end, ON_BoundingBox &bounds)
{
    if (path.m_t.Count() != path.m_pline.Count() ||
	!bounds.Set(start) || !bounds.Set(end, true))
	return false;
    for (int i = 0; i < path.m_t.Count(); ++i) {
	if (clip.Includes(path.m_t[i], true) && !bounds.Set(path.m_pline[i], true))
	    return false;
    }
    return true;
}


static bool
boolean_small_spline_bounds(const ON_Curve &curve, double tolerance, ON_BoundingBox &bounds,
    const ON_Interval *clip = nullptr)
{
    const auto *nurbs = ON_NurbsCurve::Cast(&curve);
    return nurbs && for_each_boolean_bezier_span(*nurbs, [&](const ON_BezierCurve &span) {
	return boolean_add_span_bounds(span, bounds) && bounds.Diagonal().Length() < tolerance;
    }, clip);
}


// A shared corner can leave only a point of an intersection after
// clipping. Close endpoints alone do not exclude a curved loop. Bound
// all contributing spans in model space before splitting the UV curves.
static inline bool
boolean_point_contact(const ON_Curve &curve, const ON_Interval &clip, double tolerance)
{
    if (!curve.Domain().Includes(clip))
	return false;
    const ON_3dPoint start = curve.PointAt(clip.Min());
    const ON_3dPoint end = curve.PointAt(clip.Max());
    if (!start.IsValid() || !end.IsValid() || start.DistanceTo(end) >= tolerance)
	return false;
    if (ON_LineCurve::Cast(&curve))
	return true;
    if (!clip.IsIncreasing() || clip == curve.Domain())
	return false;

    if (const auto *arc = ON_ArcCurve::Cast(&curve)) {
	// The parameter of a native arc is linear in angle. Bound the
	// entire retained path before Split tries to construct an arc
	// too short to represent. A near-full turn has a short chord too.
	const double fraction = clip.Length() / arc->Domain().Length();
	const double length = fraction * arc->m_arc.Length();
	return length > 0.0 && length < tolerance;
    }

    ON_BoundingBox bounds;
    if (const auto *path = ON_PolylineCurve::Cast(&curve))
	return boolean_polyline_bounds(*path, clip, start, end, bounds) &&
	    bounds.Diagonal().Length() < tolerance;
    return boolean_small_spline_bounds(curve, tolerance, bounds, &clip);
}


// Sweep both faces on the model curve. Projected traces can overlap
// themselves at a seam, so count coverage on each face independently.
// Parameter proximity only nominates a contact. A short parameter
// interval can still contain a wall, or a gap between two walls.
static inline std::vector<ON_Interval>
boolean_common_sections(const ON_Curve &model, const std::vector<ON_Interval> &first,
    const std::vector<ON_Interval> &second, double parameter_tolerance, double distance)
{
    struct Event {
	double t;
	int face;
	int delta;
    };
    std::vector<Event> events;
    events.reserve(2 * (first.size() + second.size()));
    const auto collect = [&](const std::vector<ON_Interval> &spans, int face) {
	for (const auto &span : spans) {
	    if (!span.IsIncreasing())
		continue;
	    events.push_back({span.Min(), face, 1});
	    events.push_back({span.Max(), face, -1});
	}
    };
    collect(first, 0);
    collect(second, 1);
    std::sort(events.begin(), events.end(), [](const Event &a, const Event &b) {
	return a.t < b.t;
    });

    const auto contact = [&](const ON_Interval &span) {
	return span.Length() <= parameter_tolerance && boolean_point_contact(model, span, distance);
    };
    std::vector<ON_Interval> result;
    int active[2] = {0, 0};
    double start = 0.0;
    for (size_t i = 0; i < events.size();) {
	const bool before = active[0] && active[1];
	const double t = events[i].t;
	// Apply all changes at an identical knot before deciding whether
	// a run begins or ends. A shared endpoint alone has no interior.
	do {
	    const auto &event = events[i++];
	    active[event.face] += event.delta;
	} while (i < events.size() && events[i].t <= t);
	const bool after = active[0] && active[1];
	if (!before && after) {
	    start = t;
	} else if (before && !after && !contact(ON_Interval(start, t))) {
	    if (!result.empty() && contact(ON_Interval(result.back().Max(), start)))
		result.back().Set(result.back().Min(), t);
	    else
		result.emplace_back(start, t);
	}
    }
    return result;
}


// When a surface trace is projected independently, its parameter
// interval need not correspond point for point with the model curve.
// Bound its entire image and identify one unambiguous source vertex.
struct BooleanCornerClip {
    double radius = -1.0;
    int vertex = -1;
};


// Bound the displacement across a UV box in one rational spline span.
// Each difference in the derivative control net has a knot denominator
// at least as wide as the occupied span. In the quotient derivative
// each control contributes its weighted displacement from the surface
// point, bounded by the local control box diagonal times the largest
// weight. The denominator is at least the smallest positive weight.
inline bool
boolean_patch_motion(const ON_Surface *surface, const ON_BoundingBox &uv, double &motion)
{
    if (!surface || !uv.IsValid())
	return false;
    for (int d : {0, 1})
	if (!surface->Domain(d).Includes(uv.m_min[d]) || !surface->Domain(d).Includes(uv.m_max[d]))
	    return false;
    ON_BoundingBox controls;
    double least = std::numeric_limits<double>::max(), greatest = 0.0;
    const auto add = [&](const ON_3dPoint &p, double w) {
	if (!(w > 0.0) || !std::isfinite(w) || !p.IsValid() || !controls.Set(p, true))
	    return false;
	least = std::min(least, w);
	greatest = std::max(greatest, w);
	return true;
    };
    const ON_3dVector extent = uv.Diagonal();
    double variation = 0.0, sweep = 0.0;
    ON_3dPoint p;
    if (const auto *s = ON_NurbsSurface::Cast(surface)) {
	int span[2];
	for (int d : {0, 1}) {
	    span[d] = ON_NurbsSpanIndex(s->Order(d), s->CVCount(d), s->Knot(d), uv.m_min[d], 1, 0);
	    if (span[d] < 0 || span[d] + s->Order(d) > s->CVCount(d))
		return false;
	    const int end = span[d] + s->Degree(d);
	    const ON_Interval domain(s->Knot(d, end - 1), s->Knot(d, end));
	    if (!domain.IsIncreasing() || !domain.Includes(uv.m_max[d]))
		return false;
	    variation += s->Degree(d) * extent[d] / domain.Length();
	}
	for (int i = span[0]; i < span[0] + s->Order(0); ++i)
	    for (int j = span[1]; j < span[1] + s->Order(1); ++j)
		if (!s->GetCV(i, j, p) || !add(p, s->Weight(i, j)))
		    return false;
    } else if (const auto *rev = ON_RevSurface::Cast(surface)) {
	// Rotate the first profile point, then move along the rotated
	// profile. Rotation preserves the second displacement bound.
	const int angle = rev->m_bTransposed ? 1 : 0;
	const int profile = 1 - angle;
	const auto *c = ON_NurbsCurve::Cast(rev->m_curve);
	if (!c || c->CVCount() != c->Order() || !c->IsClamped())
	    return false;
	for (int i = 0; i < c->CVCount(); ++i)
	    if (!c->GetCV(i, p) || !add(p, c->Weight(i)))
		return false;
	variation = c->Degree() * extent[profile] / c->Domain().Length();
	const double radius = rev->m_axis.DistanceTo(c->PointAt(uv.m_min[profile]));
	sweep = radius * rev->m_angle.Length() * extent[angle] / rev->Domain(angle).Length();
    } else {
	return false;
    }
    motion = sweep + 2.0 * variation * (greatest / least) * controls.Diagonal().Length();
    return std::isfinite(motion) && motion >= 0.0;
}


// A section can be too short for the 3D fitter to construct a curve.
// Require the whole parameter trace and its image to fit, even when
// the endpoints already have the same topological identity.
inline bool
boolean_collapsed_trace(const ON_Surface &surface, const ON_Curve &trace,
    double point_tolerance, double arc_tolerance, const ON_Interval *clip = nullptr)
{
    ON_BoundingBox uv;
    double motion;
    return (!clip || (clip->IsIncreasing() && trace.Domain().Includes(*clip))) &&
	boolean_small_spline_bounds(trace, point_tolerance, uv, clip) &&
	boolean_patch_motion(&surface, uv, motion) && motion < arc_tolerance;
}


inline BooleanCornerClip
boolean_corner_clip(const ON_BrepFace &face, const ON_Curve &curve,
    const ON_Interval &clip, const ON_3dPoint &center, double tolerance)
{
    BooleanCornerClip result;
    ON_BoundingBox uv;
    const auto *path = ON_PolylineCurve::Cast(&curve);
    if (!path || !clip.IsIncreasing() || !path->Domain().Includes(clip) ||
	!path->IsValid() || !boolean_polyline_bounds(*path, clip, path->PointAt(clip.Min()),
	    path->PointAt(clip.Max()), uv))
	return result;
    double motion;
    if (!boolean_patch_motion(face.SurfaceOf(), uv, motion))
	return result;
    result.radius = face.PointAt(uv.m_min.x, uv.m_min.y).DistanceTo(center) + motion;
    // Both traces, both vertices and the model curve must fit in a
    // single ball whose diameter is the current intersection tolerance.
    if (!(result.radius <= tolerance / 2.0))
	return result;
    const ON_BrepVertex *found = nullptr;
    for (int i = 0; i < face.LoopCount(); ++i) {
	const auto *loop = face.Loop(i);
	for (int j = 0; j < loop->TrimCount(); ++j) {
	    const auto *vertex = loop->Trim(j)->Vertex(0);
	    if (vertex && vertex->Point().DistanceTo(center) <= tolerance) {
		if (found && found != vertex)
		    return result;
		found = vertex;
	    }
	}
    }
    if (found && found->Point().DistanceTo(center) <= tolerance / 2.0)
	result.vertex = found->m_vertex_index;
    return result;
}


static const unsigned int BOOLEAN_LOOP_MAXIMUM_DEPTH = 48;
static const size_t BOOLEAN_LOOP_MAXIMUM_SUBDIVISIONS = 65536;


// A plane touching the rim of an affine patch cannot partition its
// interior if the entire rim stays on one side. Only points on the
// curve establish that side. A straddling control hull is inconclusive
// near a tangency, so subdivide it before giving up.
// Return the side of the plane, or zero without a certificate.
inline int
boolean_rim_halfspace(const ON_SimpleArray<ON_Curve *> &rim,
    const AffinePlanarSurface &map, const ON_Plane &plane, double roundoff,
    size_t &remaining, bool curved_only = false)
{
    int side = 0;
    const auto confined = [&](const auto &self, const ON_BezierCurve &arc, unsigned depth) -> bool {
	if (!remaining)
	    return false;
	--remaining;
	double low = 0.0, high = 0.0;
	for (int i = 0; i < arc.CVCount(); ++i) {
	    ON_3dPoint uv;
	    if (!(arc.Weight(i) > 0.0) || !arc.GetCV(i, uv) || !uv.IsValid())
		return false;
	    const auto point = map.PointAt(ON_2dPoint(uv));
	    const double offset = (point - plane.origin) * plane.zaxis;
	    if (!point.IsValid() || !std::isfinite(offset))
		return false;
	    low = std::min(low, offset);
	    high = std::max(high, offset);
	    if ((i == 0 || i + 1 == arc.CVCount()) && std::abs(offset) > roundoff) {
		if (side * offset < 0.0)
		    return false;
		side = offset > 0.0 ? 1 : -1;
	    }
	}
	if ((low >= -roundoff || side < 0) && (high <= roundoff || side > 0))
	    return true;
	if (depth >= BOOLEAN_LOOP_MAXIMUM_DEPTH)
	    return false;
	ON_BezierCurve left, right;
	return arc.Split(0.5, left, right) &&
	    self(self, left, depth + 1) && self(self, right, depth + 1);
    };

    bool curved = false;
    for (int i = 0; i < rim.Count(); ++i) {
	ON_NurbsCurve curve;
	if (!rim[i] || rim[i]->GetNurbForm(curve) <= 0 || !curve.IsValid() ||
	    !for_each_boolean_bezier_span(curve, [&](const ON_BezierCurve &span) {
		return confined(confined, span, 0);
	    }))
	    return 0;
	curved = curved || curve.Degree() > 1;
    }
    return curved_only && !curved ? 0 : side;
}


inline bool
boolean_curved_rim_in_halfspace(const ON_SimpleArray<ON_Curve *> &rim,
    const AffinePlanarSurface &map, const ON_Plane &plane, double roundoff)
{
    size_t remaining = BOOLEAN_LOOP_MAXIMUM_SUBDIVISIONS;
    return boolean_rim_halfspace(rim, map, plane, roundoff, remaining, true) != 0;
}


// A positive-weight Bezier curve lies in the convex hull of its
// controls. A span wholly to the right of the query contributes an
// odd number of crossings precisely when its endpoint sides differ.
// This counts tangencies and shared vertices without finding roots.
// For a rectangle, the same ray classifies the entire rectangle once
// all hulls miss it. Leave boundary cases to the full intersection tests.
class BooleanLoopParity {
    const ON_2dPoint lower, upper;
    const double ray_y;
    const double margin;
    ON_3dPoint previous;
    bool inside = false;
    size_t subdivisions = 0;

    bool excluded(ON_BoundingBox bounds, const ON_3dPoint &end)
    {
	// Include the join in the exclusion test so the same half-open
	// rule applies on both sides of a roundoff-sized gap.
	bounds.Set(previous, true);
	const bool right = bounds.m_min.x > upper.x;
	if (!right && bounds.m_max.x >= lower.x &&
	    bounds.m_min.y <= upper.y && bounds.m_max.y >= lower.y)
	    return false;
	if (right && (previous.y > ray_y) != (end.y > ray_y))
	    inside = !inside;
	previous = end;
	return true;
    }

    bool contains(const ON_3dPoint &p) const
    {
	return p.x >= lower.x && p.x <= upper.x && p.y >= lower.y && p.y <= upper.y;
    }

    bool span(const ON_BezierCurve &curve, unsigned int depth)
    {
	ON_BoundingBox bounds;
	ON_3dPoint start, end;
	if (++subdivisions > BOOLEAN_LOOP_MAXIMUM_SUBDIVISIONS ||
	    !boolean_add_span_bounds(curve, bounds) ||
	    !curve.GetCV(0, start) || !curve.GetCV(curve.CVCount() - 1, end) ||
	    previous.DistanceTo(start) > margin)
	    return false;
	if (excluded(bounds, end))
	    return true;
	if (depth >= BOOLEAN_LOOP_MAXIMUM_DEPTH || contains(previous) || contains(end))
	    return false;
	ON_BezierCurve left, right;
	return curve.Split(0.5, left, right) &&
	    span(left, depth + 1) && span(right, depth + 1);
    }

    BooleanLoopParity(const ON_Interval &u, const ON_Interval &v,
	double distance, const ON_3dPoint &start)
	: lower(u.Min() - distance, v.Min() - distance),
	  upper(u.Max() + distance, v.Max() + distance),
	  ray_y(v.Mid()), margin(distance), previous(start)
    {
    }

public:
    // A rectangle disjoint from the entire loop has constant parity.
    // Cache the control hulls when testing many tiles of the same face.
    class OuterLoop {
	struct Arc {
	    ON_BezierCurve curve;
	    ON_BoundingBox bounds;
	    ON_3dPoint end;
	};
	std::vector<Arc> arcs;
	double margin = 0.0;

	// Entire runs of consecutive spans have the same crossing
	// parity as their chord when the box misses the query. Build
	// a balanced hierarchy in trim order for densely sampled rims.
	struct Run {
	    ON_BoundingBox bounds;
	    size_t end, next;
	};
	std::vector<Run> runs;

	ON_BoundingBox index_run(size_t begin, size_t end)
	{
	    const size_t index = runs.size();
	    runs.emplace_back();
	    ON_BoundingBox box;
	    // Small groups are cheaper to test directly.
	    constexpr size_t leaf_size = 8;
	    if (end - begin <= leaf_size) {
		for (size_t i = begin; i < end; ++i)
		    box.Union(arcs[i].bounds);
	    } else {
		const size_t mid = begin + (end - begin) / 2;
		box = index_run(begin, mid);
		box.Union(index_run(mid, end));
	    }
	    runs[index] = {box, end, runs.size()};
	    return box;
	}

    public:
	bool prepare(const ON_BrepFace &face)
	{
	    arcs.clear();
	    runs.clear();
	    const ON_BrepLoop *loop = face.OuterLoop();
	    if (!loop || !loop->TrimCount())
		return false;
	    const ON_Interval u = face.Domain(0), v = face.Domain(1);
	    const double scale = std::max({1.0, fabs(u.Min()), fabs(u.Max()),
		    fabs(v.Min()), fabs(v.Max())});
	    margin = ON_SQRT_EPSILON * scale;
	    for (int i = 0; i < loop->TrimCount(); ++i) {
		const ON_BrepTrim *trim = loop->Trim(i);
		ON_NurbsCurve curve;
		if (!trim || trim->GetNurbForm(curve) <= 0 || !curve.IsValid() ||
		    !for_each_boolean_bezier_span(curve, [&](const ON_BezierCurve &piece) {
			if (arcs.size() >= BOOLEAN_LOOP_MAXIMUM_SUBDIVISIONS)
			    return false;
			arcs.push_back({piece, ON_BoundingBox(), piece.PointAt(1.0)});
			return boolean_add_span_bounds(piece, arcs.back().bounds);
		    }))
		    return false;
	    }
	    if (arcs.empty())
		return false;
	    ON_3dPoint previous_end = arcs.back().end;
	    for (const auto &arc : arcs) {
		if (previous_end.DistanceTo(arc.curve.PointAt(0.0)) > margin)
		    return false;
		previous_end = arc.end;
	    }
	    index_run(0, arcs.size());
	    return true;
	}

	// On an affine patch, signed distance to a plane is affine in
	// UV. Its extrema over the trimmed face are bounded by the
	// outer loop's positive-weight controls, even for curved rims.
	bool in_halfspace(const ON_Surface &surface, const ON_3dPoint &origin,
	    const ON_3dVector &direction, double limit) const
	{
	    AffinePlanarSurface map;
	    if (arcs.empty() || !affine_planar_surface_mapping(&surface, map))
		return false;

	    // The affine check allows one corner to deviate by up to
	    // ON_ZERO_TOLERANCE. Reserve that distance for the bilinear
	    // remainder throughout the parameter rectangle.
	    for (const auto &arc : arcs) {
		for (int i = 0; i < arc.curve.CVCount(); ++i) {
		    ON_3dPoint uv;
		    if (!arc.curve.GetCV(i, uv))
			return false;
		    const ON_3dPoint p = map.PointAt(ON_2dPoint(uv.x, uv.y));
		    if (!p.IsValid() || !((p - origin) * direction <= limit - ON_ZERO_TOLERANCE))
			return false;
		}
	    }
	    return true;
	}

	bool classify_rectangle(const ON_Interval &u, const ON_Interval &v,
	    size_t &remaining, bool &inside) const
	{
	    if (runs.empty() || arcs.size() > remaining) {
		remaining = 0;
		return false;
	    }
	    remaining -= arcs.size();
	    BooleanLoopParity test(u, v, margin, arcs.back().end);
	    size_t i = 0;
	    for (size_t node = 0; node < runs.size();) {
		const Run &run = runs[node++];
		if (test.excluded(run.bounds, arcs[run.end - 1].end)) {
		    i = run.end;
		    node = run.next;
		} else if (node == run.next) {
		    for (; i < run.end; ++i) {
			const Arc &arc = arcs[i];
			if (!test.excluded(arc.bounds, arc.end) && !test.span(arc.curve, 0))
			    return false;
		    }
		}
	    }
	    inside = test.inside;
	    return true;
	}

	bool outside(const ON_Interval &u, const ON_Interval &v, size_t &remaining) const
	{
	    bool rectangle_inside;
	    return classify_rectangle(u, v, remaining, rectangle_inside) && !rectangle_inside;
	}
    };

    // The caller has already validated the loop and normalized its seams.
    static bool classify(const ON_SimpleArray<ON_Curve *> &loop,
	const ON_2dPoint &point, double margin, bool &inside)
    {
	if (!loop.Count() || !point.IsValid() || !(margin > 0.0) || !std::isfinite(margin))
	    return false;
	const ON_3dPoint start = loop[0]->PointAtStart();
	BooleanLoopParity test(ON_Interval(point.x, point.x), ON_Interval(point.y, point.y),
	    margin, start);
	for (int i = 0; i < loop.Count(); ++i) {
	    ON_NurbsCurve converted;
	    const ON_NurbsCurve *curve = ON_NurbsCurve::Cast(loop[i]);
	    if (!curve) {
		if (loop[i]->GetNurbForm(converted) <= 0 || !converted.IsValid())
		    return false;
		curve = &converted;
	    }
	    if (!for_each_boolean_bezier_span(*curve,
		    [&](const ON_BezierCurve &piece) { return test.span(piece, 0); }))
		return false;
	}
	if (test.previous.DistanceTo(start) > margin ||
	    !test.excluded(ON_BoundingBox(start, start), start))
	    return false;
	inside = test.inside;
	return true;
    }

    // A fixed offset can step over a narrow return. First exclude
    // the other loop from a square about the cut. Both probes and
    // their clearance bands must fit inside that same square.
    static bool classify_sides(const ON_SimpleArray<ON_Curve *> &owner,
	const ON_SimpleArray<ON_Curve *> &other, const ON_Curve &cut,
	double radius, double roundoff, bool &owner_left, bool &other_inside)
    {
	const ON_Interval domain = cut.Domain();
	if (!domain.IsIncreasing() || !std::isfinite(radius) || !(roundoff > 0.0))
	    return false;

	// Require agreement along the cut. Near a tapered end a
	// smaller square may be needed than at the midpoint.
	bool first = true;
	for (double fraction : {0.25, 0.5, 0.75}) {
	    const double t = domain.ParameterAt(fraction);
	    const ON_2dPoint p = cut.PointAt(t);
	    const ON_3dVector tangent = cut.TangentAt(t);
	    ON_2dVector normal(-tangent.y, tangent.x);
	    if (!p.IsValid() || !tangent.IsValid() || !normal.Unitize())
		return false;

	    bool left = false, right = false, peer = false;
	    for (double step = 0.5 * radius; ; step *= 0.5) {
		const double clearance = 0.5 * step;
		if (clearance <= roundoff)
		    return false;
		if (classify(other, p, 2.0 * step, peer) &&
		    classify(owner, p + normal * step, clearance, left) &&
		    classify(owner, p - normal * step, clearance, right))
		    break;
	    }
	    if (left == right || (!first && (owner_left != left || other_inside != peer)))
		return false;
	    owner_left = left;
	    other_inside = peer;
	    first = false;
	}
	return true;
    }
};


// The two sides of a thin crescent can have very different span counts.
// Replacing them with inscribed polygons can lose more area on the outer
// arc than the entire crescent contains, reversing the material side.
// Integrate x dy - y dx in local UV coordinates on each smooth span.
struct BooleanLoopArea {
    long double sum = 0.0;
    long double magnitude = 0.0;
    size_t subdivisions = 0;

    void add(double term)
    {
	sum += term;
	magnitude += std::fabs(term);
    }

    bool integrate(const ON_Curve &curve, const ON_3dPoint &origin,
	double start, double end, int parts, unsigned int depth = 0)
    {
	// Four-point Gauss-Legendre integrates polynomial spans through
	// degree four exactly.  The nodes and weights come in symmetric pairs.
	static const double node[] = {0.3399810435848563, 0.8611363115940526};
	static const double weight[] = {0.6521451548625461, 0.3478548451374539};
	const double step = (end - start) / parts;
	double a = start;
	ON_3dPoint first = curve.PointAt(a);
	for (int k = 0; k < parts; ++k) {
	    const double b = k + 1 == parts ? end : start + (k + 1) * step;
	    const double half = (b - a) * 0.5;
	    const double mid = a + half;
	    BooleanLoopArea panel;
	    ON_3dVector displacement = ON_3dVector::ZeroVector;
	    for (int q = 0; q < 2; ++q) {
		for (int side : {-1, 1}) {
		    const double t = mid + side * node[q] * half;
		    ON_3dPoint p;
		    ON_3dVector derivative;
		    if (!curve.Ev1Der(t, p, derivative))
			return false;
		    const ON_3dVector delta = derivative * (weight[q] * half);
		    displacement += delta;
		    panel.add(ON_CrossProduct(p - origin, delta).z);
		}
	    }
	    // Two successive area estimates can both miss a rapid traverse
	    // near a rational span's endpoint. The same quadrature applied
	    // to the derivative must reproduce the known endpoint chord.
	    const ON_3dPoint last = curve.PointAt(b);
	    if (!first.IsValid() || !last.IsValid() || !displacement.IsValid())
		return false;
	    const ON_3dVector chord = last - first;
	    const double tolerance = ON_ZERO_TOLERANCE + ON_SQRT_EPSILON * chord.Length();
	    if ((displacement - chord).Length() > tolerance) {
		if (depth >= BOOLEAN_LOOP_MAXIMUM_DEPTH ||
		    ++subdivisions > BOOLEAN_LOOP_MAXIMUM_SUBDIVISIONS || !(a < mid && mid < b) ||
		    !integrate(curve, origin, a, b, 2, depth + 1))
		    return false;
	    } else {
		sum += panel.sum;
		magnitude += panel.magnitude;
	    }
	    first = last;
	    a = b;
	}
	return true;
    }
};


template <typename CurveAt>
static int
boolean_loop_direction(int count, CurveAt curve_at)
{
    if (count < 1 || !curve_at(0))
	return 0;

    // Clipping can leave one straight segment stored as a rational
    // spline. Roundoff in its area integral cannot make it a hole.
    if (count == 1 && !curve_at(0)->IsClosed() && curve_at(0)->IsLinear(ON_ZERO_TOLERANCE))
	return 0;

    // Check convergence for rational curves and higher degrees.  Leave
    // the direction unresolved if refinement cannot separate the sign
    // from roundoff and the change in area on the last pass.
    const int max_subdivisions = 16;
    const ON_3dPoint origin = curve_at(0)->PointAtStart();
    std::vector<double> knots;
    long double previous = 0.0;
    for (int parts = 1; parts <= max_subdivisions; parts *= 2) {
	BooleanLoopArea area;
	ON_3dVector last = ON_3dVector::ZeroVector;
	bool curved = false;
	for (int i = 0; i < count; ++i) {
	    const ON_Curve *curve = curve_at(i);
	    const int spans = curve ? curve->SpanCount() : 0;
	    if (spans < 1)
		return 0;
	    knots.resize(spans + 1);
	    if (!curve->GetSpanVector(knots.data()))
		return 0;

	    // Include the chord across any residual gap between trims.
	    const bool linear = curve->Degree() == 1;
	    const int last_chord = linear ? spans : 0;
	    for (int j = 0; j <= last_chord; ++j) {
		const ON_3dVector next = curve->PointAt(knots[j]) - origin;
		area.add(ON_CrossProduct(last, next).z);
		last = next;
	    }
	    if (linear)
		continue;

	    curved = true;
	    for (int j = 0; j < spans; ++j) {
		if (!area.integrate(*curve, origin, knots[j], knots[j + 1], parts))
		    return 0;
	    }
	    last = curve->PointAtEnd() - origin;
	}

	const long double noise = ON_EPSILON * area.magnitude;
	if (!curved || (parts > 1 &&
		std::fabs(area.sum) > std::fabs(area.sum - previous) + noise))
	    return area.sum > noise ? 1 : (area.sum < -noise ? -1 : 0);
	previous = area.sum;
    }
    return 0;
}


static int
boolean_loop_direction(const ON_SimpleArray<ON_Curve *> &loop)
{
    return boolean_loop_direction(loop.Count(), [&](int i) { return loop[i]; });
}


static int
boolean_loop_direction(const ON_BrepLoop &loop)
{
    return boolean_loop_direction(loop.TrimCount(), [&](int i) { return loop.Trim(i); });
}


// Moving a trim between faces requires identical parameterizations.
// A different angular origin or profile speed invalidates trim transfer.
static inline bool
boolean_same_revolution_chart(const ON_Surface *first, const ON_Surface *second)
{
    const auto *a = ON_RevSurface::Cast(first);
    const auto *b = ON_RevSurface::Cast(second);
    if (!a || !b || a->m_bTransposed != b->m_bTransposed ||
	a->m_axis.from != b->m_axis.from || a->m_axis.to != b->m_axis.to ||
	a->m_t != b->m_t || a->m_angle != b->m_angle)
	return false;
    const auto *p = ON_NurbsCurve::Cast(a->m_curve);
    const auto *q = ON_NurbsCurve::Cast(b->m_curve);
    return p && q && p->IsDuplicate(*q, false, 0.0);
}


// Each vertex must have a unique successor. A positive winding on the
// exposed edges distinguishes duplicate coverage from a missing patch.
static inline bool
boolean_order_outer_cycle(const ON_Brep &brep, std::vector<int> &trims)
{
    std::map<int, int> next;
    for (int ti : trims) {
	if (!next.emplace(brep.m_T[ti].m_vi[0], ti).second)
	    return false;
    }
    if (next.empty())
	return false;
    const int start = next.begin()->first;
    int vertex = start;
    for (int &ti : trims) {
	auto it = next.find(vertex);
	if (it == next.end())
	    return false;
	ti = it->second;
	vertex = brep.m_T[ti].m_vi[1];
	next.erase(it);
    }
    if (vertex != start)
	return false;
    const int count = static_cast<int>(trims.size());
    for (int i = 0; i < count; ++i) {
	const auto &a = brep.m_T[trims[i]];
	const auto &b = brep.m_T[trims[(i + 1) % count]];
	// A periodic seam can have matching lifts in different charts.
	if (a.m_li != b.m_li && (a.PointAtEnd().DistanceTo(b.PointAtStart()) > INTERSECTION_TOL ||
		boolean_lifted_trim_endpoint(a, true).DistanceTo(
		    boolean_lifted_trim_endpoint(b, false)) > INTERSECTION_TOL))
	    return false;
    }
    return boolean_loop_direction(count, [&](int i) { return &brep.m_T[trims[i]]; }) > 0;
}


// An unresolved area cannot establish a reversal.
static inline bool
boolean_loop_direction_preserved(int before, int after)
{
    return !before || !after || before == after;
}


// Partition repair retains the loops in their original order, including
// through compaction. Check the complete trial, since normalization and
// trim replacement can change different loops in successive steps.
static inline bool
boolean_partition_preserves_loop_directions(const ON_Brep &before, const ON_Brep &after)
{
    if (before.m_L.Count() != after.m_L.Count())
	return false;
    for (int i = 0; i < before.m_L.Count(); ++i) {
	if (before.m_L[i].m_type != after.m_L[i].m_type ||
	    !boolean_loop_direction_preserved(boolean_loop_direction(before.m_L[i]),
		boolean_loop_direction(after.m_L[i])))
	    return false;
    }
    return true;
}


// Endpoint motion within a fitting tolerance can still turn a thin loop
// inside out. Test the candidate with the trim's native proxy orientation
// before changing the shared curve geometry.
static inline bool
boolean_trim_preserves_loop_direction(const ON_BrepTrim &trim, const ON_Curve &candidate)
{
    const ON_BrepLoop *loop = trim.Loop();
    if (!loop)
	return false;
    const int before = boolean_loop_direction(*loop);
    ON_CurveProxy replacement;
    replacement.SetProxyCurve(&candidate, trim.ProxyCurveDomain());
    if ((trim.ProxyCurveIsReversed() && !replacement.Reverse()) ||
	!replacement.SetDomain(trim.Domain()))
	return false;
    const int after = boolean_loop_direction(loop->TrimCount(), [&](int i) -> const ON_Curve * {
	const ON_BrepTrim *side = loop->Trim(i);
	return side == &trim ? &replacement : side;
    });
    return boolean_loop_direction_preserved(before, after);
}


static inline bool
boolean_reversed_loop(const ON_BrepLoop &loop)
{
    const int direction = boolean_loop_direction(loop);
    return (loop.m_type == ON_BrepLoop::outer && direction < 0) ||
	(loop.m_type == ON_BrepLoop::inner && direction > 0);
}


static inline int
boolean_first_reversed_loop(const ON_Brep &brep)
{
    for (int i = 0; i < brep.m_L.Count(); ++i)
	if (boolean_reversed_loop(brep.m_L[i]))
	    return i;
    return -1;
}


template <typename Match>
static inline bool
boolean_repeated_loop_vertex(const ON_Brep &brep, std::pair<int, int> *visits, Match match)
{
    std::vector<int> previous(brep.m_V.Count(), -1);
    for (int i = 0; i < brep.m_L.Count(); ++i) {
	const ON_BrepLoop &loop = brep.m_L[i];
	for (int k = 0; k < loop.TrimCount(); ++k) {
	    const ON_BrepTrim &trim = *loop.Trim(k);
	    // A singular trim and its successor share one corner.
	    if (trim.m_type == ON_BrepTrim::singular || trim.m_vi[0] < 0 ||
		trim.m_vi[0] >= brep.m_V.Count())
		continue;
	    int &prior = previous[trim.m_vi[0]];
	    if (prior >= 0 && brep.m_T[prior].m_li == i && match(brep.m_T[prior], trim)) {
		if (visits)
		    *visits = {prior, trim.m_trim_index};
		return true;
	    }
	    prior = trim.m_trim_index;
	}
    }
    return false;
}


// Stitching can close a narrow planar strip by folding both sides
// onto one vertex. OpenNURBS accepts that pinched loop.
static inline bool
boolean_pinched_planar_loop(const ON_Brep &brep, std::pair<int, int> *visits = nullptr)
{
    return boolean_repeated_loop_vertex(brep, visits, [](const ON_BrepTrim &, const ON_BrepTrim &trim) {
	return trim.SurfaceOf() && trim.SurfaceOf()->IsPlanar();
    });
}


static inline bool
boolean_open_plane(const ON_BrepTrim &trim)
{
    const ON_Surface *surface = trim.SurfaceOf();
    return surface && !surface->IsClosed(0) && !surface->IsClosed(1) && surface->IsPlanar();
}


struct BooleanLineSpan {
    int edge;
    bool backwards;
    double end;
};


// A stitch can consume both ends of a strip while leaving subdivisions
// along one side. The resulting face has distinct edges and can pass
// IsSolid. Require a monotone return along the entire longest side in
// both parameter and model space, independent of the sewing tolerance.
static inline const ON_BrepTrim *
boolean_partitioned_return(const ON_BrepLoop &loop, std::vector<BooleanLineSpan> *spans = nullptr)
{
    if (loop.TrimCount() < 3 || loop.m_type != ON_BrepLoop::outer ||
	!loop.Face() || loop.Face()->LoopCount() != 1)
	return nullptr;

    int longest = -1;
    double length = 0.0;
    for (int i = 0; i < loop.TrimCount(); ++i) {
	const auto *trim = loop.Trim(i);
	if (!trim || trim->Degree() != 1 || trim->SpanCount() != 1)
	    return nullptr;
	const double span = trim->PointAtStart().DistanceTo(trim->PointAtEnd());
	if (span > length) {
	    length = span;
	    longest = i;
	}
    }
    if (longest < 0)
	return nullptr;

    const auto &whole = *loop.Trim(longest);
    const ON_Line axis(whole.PointAtEnd(), whole.PointAtStart());
    const double scale = std::max({1.0, axis.from.MaximumCoordinate(), axis.to.MaximumCoordinate()});
    const double precision = boolean_uv_roundoff(scale, ON_ZERO_TOLERANCE);
    std::vector<BooleanLineSpan> parts;
    double previous = 0.0;
    for (int i = 1; i < loop.TrimCount(); ++i) {
	const auto &trim = *loop.Trim((longest + i) % loop.TrimCount());
	const auto uv = trim.PointAtEnd();
	double fraction = 1.0;
	if ((i + 1 < loop.TrimCount() && !axis.ClosestPointTo(uv, &fraction)) ||
	    !(fraction > previous && fraction <= 1.0) ||
	    axis.PointAt(previous).DistanceTo(trim.PointAtStart()) > precision ||
	    axis.PointAt(fraction).DistanceTo(uv) > precision)
	    return nullptr;
	parts.push_back({trim.m_ei, trim.m_bRev3d, fraction});
	previous = fraction;
    }

    if (!boolean_open_plane(whole) || !straight_bilinear_lift(*whole.SurfaceOf(), whole))
	return nullptr;
    const ON_Line lift(boolean_lifted_trim_endpoint(whole, true), boolean_lifted_trim_endpoint(whole, false));
    const double roundoff = boolean_coordinate_roundoff_tolerance(loop.Face()->BoundingBox());
    previous = 0.0;
    int index = longest;
    for (const auto &part : parts) {
	index = (index + 1) % loop.TrimCount();
	const auto &trim = *loop.Trim(index);
	if (!straight_bilinear_lift(*whole.SurfaceOf(), trim) ||
	    lift.PointAt(previous).DistanceTo(boolean_lifted_trim_endpoint(trim, false)) > roundoff ||
	    lift.PointAt(part.end).DistanceTo(boolean_lifted_trim_endpoint(trim, true)) > roundoff)
	    return nullptr;
	previous = part.end;
    }
    if (spans)
	spans->swap(parts);
    return &whole;
}


static inline int
boolean_folded_edge(const ON_Brep &brep)
{
    // IsSolid accepts paired trims on one face as a seam. On an open
    // planar support a loop can double back for the length of a wall
    // and still pass both the closure and sampled volume checks.
    for (int i = 0; i < brep.m_E.Count(); ++i) {
	const ON_BrepEdge &edge = brep.m_E[i];
	if (edge.TrimCount() != 2)
	    continue;
	const int a = edge.m_ti[0], b = edge.m_ti[1];
	const auto &first = brep.m_T[a], &second = brep.m_T[b];
	if (first.m_li != second.m_li)
	    continue;
	if (brep.NextTrim(a) == b || brep.NextTrim(b) == a) {
	    if (boolean_open_plane(first))
		return i;
	    continue;
	}
	// Stitching can also join opposite sides of a thin wall. A true
	// seam follows opposite domain sides or lifts to one locus.
	// Check both ends in edge order before treating a fit error at
	// an isolated corner as a missing wall.
	if (opposite_boolean_seam_trims(first, second))
	    continue;
	const double roundoff = boolean_coordinate_roundoff_tolerance(edge.BoundingBox());
	const auto separated = [&](bool last) {
	    const auto p = boolean_lifted_trim_endpoint(first, last != first.m_bRev3d);
	    const auto q = boolean_lifted_trim_endpoint(second, last != second.m_bRev3d);
	    return p.DistanceTo(q) > roundoff;
	};
	if (separated(false) && separated(true))
	    return i;
    }
    return -1;
}


static inline void
standardize_loop_orientations(ON_Brep &brep)
{
    for (int i = 0; i < brep.m_L.Count(); ++i) {
	ON_BrepLoop &loop = brep.m_L[i];
	if (boolean_reversed_loop(loop)) {
	    // Reverse the trims in place.  Duplicating a model edge here
	    // disconnects adjacent faces or leaves the old edge unused.
	    brep_boolean_flip_loop(brep, loop);
	}
    }
    brep.SetTrimBoundingBoxes(false);
}


static bool
append_boolean_loop_curve_to_polycurve(ON_Curve *curve,
	ON_PolyCurve &polycurve)
{
    if (curve == NULL) {
	return false;
    }

    ON_PolyCurve *nested = ON_PolyCurve::Cast(curve);
    if (nested != NULL) {
	const ON_CurveArray &segments = nested->SegmentCurves();
	for (int segment_index = 0; segment_index < segments.Count();
	     ++segment_index)
	{
	    if (segments[segment_index] == NULL ||
		!append_boolean_loop_curve_to_polycurve(
		    segments[segment_index]->Duplicate(),
		    polycurve))
	    {
		delete nested;
		return false;
	    }
	}
	delete nested;
	return true;
    }

    polycurve.Append(curve);
    return true;
}


static bool
boolean_loop_is_continuous_and_closed(
    const ON_SimpleArray<ON_Curve *> &loop, double tolerance = ON_ZERO_TOLERANCE)
{
    if (loop.Count() < 1) {
	return false;
    }

    for (int curve_index = 0; curve_index < loop.Count(); ++curve_index) {
	const ON_Curve *curve = loop[curve_index];
	const ON_Curve *next_curve =
	    loop[(curve_index + 1) % loop.Count()];
	if (curve == NULL || next_curve == NULL ||
	    !curve->Domain().IsIncreasing())
	{
	    return false;
	}

	const ON_3dPoint curve_end = curve->PointAtEnd();
	const ON_3dPoint next_start = next_curve->PointAtStart();
	if (!curve_end.IsValid() || !next_start.IsValid() ||
	    curve_end.DistanceTo(next_start) > tolerance)
	{
	    return false;
	}
    }

    return true;
}


// Positive rational controls enclose the complete locus. Keep their
// homogeneous coordinates for exact side predicates; dividing by a
// weight first can round a control onto the other side of a line.
static bool
boolean_boundary_cell_hull(const ON_Curve *curve, ON_BoundingBox &bounds,
    std::vector<ON_4dPoint> *controls = nullptr)
{
    ON_NurbsCurve nurbs;
    if (!curve || !curve->GetNurbForm(nurbs) || !nurbs.IsValid())
	return false;
    const double limit = std::sqrt(std::sqrt(ON_DBL_MAX));
    const double floor = 1.0 / limit;
    for (int i = 0; i < nurbs.CVCount(); ++i) {
	ON_3dPoint point;
	ON_4dPoint weighted;
	if (!std::isfinite(nurbs.Weight(i)) || !(nurbs.Weight(i) > 0.0) ||
	    !nurbs.GetCV(i, point) || !nurbs.GetCV(i, weighted) ||
	    !point.IsValid() || std::fpclassify(weighted.z) != FP_ZERO)
	    return false;
	// Leave exponent room for the exact-sign predicate's products.
	for (double value : {point.x, point.y, weighted.x, weighted.y, weighted.w}) {
	    const double magnitude = std::fabs(value);
	    if (!std::isfinite(value) || magnitude > limit ||
		(std::fpclassify(value) != FP_ZERO && magnitude < floor))
		return false;
	}
	// Enclose rounding when a homogeneous control is divided by its weight.
	for (double direction : {-ON_DBL_MAX, ON_DBL_MAX}) {
	    bounds.Set(ON_3dPoint(std::nextafter(point.x, direction),
		std::nextafter(point.y, direction), 0.0), true);
	}
	if (controls)
	    controls->push_back(weighted);
    }
    return bounds.IsValid();
}


// If only one straight peer boundary meets the candidate's control
// box and every candidate control is on one side, the whole loop
// occupies one connected boundary cell. Classification of a strict
// witness then applies to the complete loop, without offset probes.
// The witness need not lie inside the candidate, only in that cell.
static inline bool
boolean_loop_boundary_cell_witness(const ON_SimpleArray<ON_Curve *> &candidate,
    const ON_SimpleArray<ON_Curve *> &peer, double point_tolerance,
    const ON_Surface *surface, ON_2dPoint &witness)
{
    witness = ON_2dPoint::UnsetPoint;
    if (!std::isfinite(point_tolerance) || !(point_tolerance > 0.0) ||
	!candidate.Count() || !peer.Count() ||
	!boolean_loop_is_continuous_and_closed(candidate, std::min(point_tolerance, ON_ZERO_TOLERANCE)) ||
	!boolean_loop_is_continuous_and_closed(peer, point_tolerance))
	return false;
    ON_BoundingBox bounds, peer_bounds;
    std::vector<ON_4dPoint> controls;
    for (int i = 0; i < candidate.Count(); ++i) {
	if (!boolean_boundary_cell_hull(candidate[i], bounds, &controls))
	    return false;
    }
    const double scale = std::max({1.0, bounds.m_min.MaximumCoordinate(),
	bounds.m_max.MaximumCoordinate()});
    const double separation = std::max(point_tolerance,
	boolean_uv_roundoff(scale, ON_DBL_MAX));
    int boundary = -1;
    for (int i = 0; i < peer.Count(); ++i) {
	ON_BoundingBox hull;
	if (!boolean_boundary_cell_hull(peer[i], hull))
	    return false;
	peer_bounds.Union(hull);
	if (hull.MinimumDistanceTo(bounds) <= separation) {
	    if (boundary >= 0 || peer[i]->Degree() != 1 || peer[i]->SpanCount() != 1)
		return false;
	    boundary = i;
	}
	if (!peer[(i + 1) % peer.Count()])
	    return false;
	ON_BoundingBox bridge;
	bridge.Set(peer[i]->PointAtEnd());
	bridge.Set(peer[(i + 1) % peer.Count()]->PointAtStart(), true);
	if (!bridge.IsValid() || bridge.MinimumDistanceTo(bounds) <= separation)
	    return false;
    }
    if (boundary < 0)
	return false;
    // A periodic translation must not introduce a second boundary into
    // this cell. Keep both outlines in the same native representative.
    if (surface) {
	for (int axis : {0, 1}) {
	    if (!surface->IsClosed(axis))
		continue;
	    const ON_Interval domain = surface->Domain(axis);
	    if (!domain.IsIncreasing() || bounds.m_min[axis] <= domain.Min() + separation ||
		bounds.m_max[axis] >= domain.Max() - separation ||
		peer_bounds.m_min[axis] < domain.Min() - separation ||
		peer_bounds.m_max[axis] > domain.Max() + separation)
		return false;
	}
    }
    ON_NurbsCurve line;
    ON_4dPoint first, last;
    if (!peer[boundary]->GetNurbForm(line) || line.Degree() != 1 || line.CVCount() != 2 ||
	!line.GetCV(0, first) || !line.GetCV(1, last))
	return false;
    const ON_3dPoint start(first), end(last);
    ON_2dVector normal(start.y - end.y, end.x - start.x);
    if (!normal.Unitize())
	return false;
    const point_t origin = {0.0, 0.0, 0.0};
    const point_t a = {first.x, first.y, first.w}, b = {last.x, last.y, last.w};
    int side = 0;
    double clearance = 0.0;
    for (const auto &weighted : controls) {
	const point_t test = {weighted.x, weighted.y, weighted.w};
	const int orientation = bg_orient3d(origin, a, b, test);
	const ON_3dPoint point(weighted);
	if (!orientation)
	    continue;
	if (side && side != orientation)
	    return false;
	side = orientation;
	const double distance = std::fabs(normal.x * (point.x - start.x) +
	    normal.y * (point.y - start.y));
	// The classified witness uses divided coordinates, so confirm
	// that rounding left it in the same strict cell as its control.
	const point_t rounded = {point.x, point.y, 1.0};
	if (distance > clearance && bg_orient3d(origin, a, b, rounded) == side) {
	    clearance = distance;
	    witness = ON_2dPoint(point);
	}
    }
    return side && witness.IsValid();
}


// Compare the complete outlines at common angles on a revolution
// or at common rulings on a ruled patch. Between consecutive chord
// endpoints the separation is linear, so check both ends of each slab.
class BooleanPatchOutline {
    struct Segment {
	ON_2dPoint a, b;
	bool lower;

	double at(double x) const
	{
	    return a.y + (b.y - a.y) * ((x - a.x) / (b.x - a.x));
	}
    };
    std::vector<Segment> segments;
    size_t subdivisions = 0;
    const ON_RevSurface *revolution;
    const double tolerance;
    bool reverse = false;

    ON_2dPoint chart(const ON_3dPoint &p) const
    {
	if (!revolution)
	    return ON_2dPoint(p);
	const int angle = revolution->m_bTransposed ? 1 : 0;
	return ON_2dPoint(revolution->m_angle.ParameterAt(revolution->m_t.NormalizedParameterAt(p[angle])),
	    p[1 - angle]);
    }

    bool append(const ON_BezierCurve &curve, unsigned int depth)
    {
	if (++subdivisions > BOOLEAN_LOOP_MAXIMUM_SUBDIVISIONS)
	    return false;
	const ON_2dPoint a = chart(curve.PointAt(0.0)), b = chart(curve.PointAt(1.0));
	if (!a.IsValid() || !b.IsValid())
	    return false;
	const bool forward = a.x < b.x;
	const Segment line = forward ? Segment{a, b, !reverse} : Segment{b, a, reverse};
	// The signed departure in profile parameter from the line is
	// affine in chart coordinates. Positive weights bound it by
	// the departures of the controls, even for a steep segment.
	bool flat = true;
	double last = a.x;
	for (int i = 0; i < curve.CVCount(); ++i) {
	    ON_3dPoint p;
	    if (!(curve.Weight(i) > 0.0) || !std::isfinite(curve.Weight(i)) ||
		!curve.GetCV(i, p) || !p.IsValid())
		return false;
	    const ON_2dPoint uv = chart(p);
	    if (forward ? uv.x < last : uv.x > last)
		return false;
	    last = uv.x;
	    // A vertical side contributes no sweep interval. Its
	    // endpoints must bound the whole side for this to be safe.
	    if (!(line.b.x > line.a.x) && (uv.y < std::min(a.y, b.y) || uv.y > std::max(a.y, b.y)))
		return false;
	    if (i && i + 1 < curve.CVCount() && line.b.x > line.a.x &&
		std::fabs(uv.y - line.at(uv.x)) > tolerance)
		flat = false;
	}
	if (!(line.b.x > line.a.x))
	    return true;
	if (flat) {
	    segments.push_back(line);
	    return true;
	}
	ON_BezierCurve left, right;
	return depth < BOOLEAN_LOOP_MAXIMUM_DEPTH && curve.Split(0.5, left, right) &&
	    append(left, depth + 1) && append(right, depth + 1);
    }

    bool build(const ON_SimpleArray<ON_Curve *> &loop)
    {
	if (!boolean_loop_is_continuous_and_closed(loop, ON_ZERO_TOLERANCE))
	    return false;
	const int direction = boolean_loop_direction(loop);
	if (!direction)
	    return false;
	reverse = (direction < 0) != (revolution && revolution->m_bTransposed);
	for (int i = 0; i < loop.Count(); ++i) {
	    ON_NurbsCurve c;
	    if (loop[i]->GetNurbForm(c) <= 0 || !c.IsValid() ||
		!for_each_boolean_bezier_span(c, [&](const ON_BezierCurve &span) {
		    return append(span, 0);
		}))
		return false;
	}
	return !segments.empty();
    }

    BooleanPatchOutline(const ON_RevSurface *s, double error)
	: revolution(s), tolerance(error) {}

    // The boundaries of a filled interval run in opposite directions.
    // Crossing order must hold throughout the slab, including its ends.
    struct Slice {
	std::set<const Segment *> active;
	std::vector<const Segment *> cuts;

	bool order(double x, double y, double allowance, size_t &work)
	{
	    work += active.size();
	    if (work > BOOLEAN_LOOP_MAXIMUM_SUBDIVISIONS || active.empty() || active.size() % 2)
		return false;
	    cuts.assign(active.begin(), active.end());
	    const double mid = x + 0.5 * (y - x);
	    std::sort(cuts.begin(), cuts.end(), [mid](const Segment *a, const Segment *b) {
		return a->at(mid) < b->at(mid);
	    });
	    for (size_t i = 0; i < cuts.size(); ++i) {
		if (cuts[i]->lower != (i % 2 == 0))
		    return false;
		for (double u : {x, y})
		    if (i && !(cuts[i-1]->at(u) <= cuts[i]->at(u) + allowance))
			return false;
	    }
	    return true;
	}

	bool contains(const Slice &inner, double x, double y, double allowance) const
	{
	    size_t j = 0;
	    for (size_t i = 0; i < inner.cuts.size(); i += 2) {
		const auto fits = [&](double u) {
		    return cuts[j]->at(u) <= inner.cuts[i]->at(u) + allowance &&
			cuts[j+1]->at(u) >= inner.cuts[i+1]->at(u) - allowance;
		};
		while (j < cuts.size() && (!fits(x) || !fits(y)))
		    j += 2;
		if (j == cuts.size())
		    return false;
	    }
	    return true;
	}
    };

    // Check one contiguous outer interval per inner interval. Comparing
    // only the two extreme crossings could bridge a gap between bands.
    bool encloses(const BooleanPatchOutline &inner, double allowance, double roundoff) const
    {
	struct Event {
	    double x;
	    Slice *slice;
	    const Segment *line;
	    bool start;
	};
	std::vector<Event> events;
	events.reserve(2 * (segments.size() + inner.segments.size()));
	const auto add = [&](const std::vector<Segment> &lines, Slice &slice) {
	    for (const auto &line : lines) {
		events.push_back({line.a.x, &slice, &line, true});
		events.push_back({line.b.x, &slice, &line, false});
	    }
	};
	Slice outer, inset;
	add(segments, outer);
	add(inner.segments, inset);
	std::sort(events.begin(), events.end(), [](const Event &a, const Event &b) {
	    return a.x < b.x;
	});

	size_t work = 0;
	bool checked = false;
	for (size_t i = 0; i < events.size(); ) {
	    // Adjacent trim endpoints can differ by chart roundoff.
	    // Bound each cluster from its first point to avoid drift.
	    const double start = events[i].x;
	    do {
		const Event &event = events[i++];
		if (event.start)
		    event.slice->active.insert(event.line);
		else
		    event.slice->active.erase(event.line);
	    } while (i < events.size() && events[i].x - start <= roundoff);
	    if (i == events.size() || inset.active.empty())
		continue;
	    const double x = events[i-1].x, y = events[i].x;
	    if (!outer.order(x, y, allowance, work) || !inset.order(x, y, allowance, work) ||
		!outer.contains(inset, x, y, allowance))
		return false;
	    checked = true;
	}
	return checked;
    }

    // Equal weights along each ruling make its velocity a convex
    // combination of the control rulings at every profile parameter.
    static double ruling_speed(const ON_NurbsSurface &wall, const ON_NurbsSurface &inset)
    {
	if (!coincident_ruled_patches(wall, inset, ON_ZERO_TOLERANCE))
	    return 0.0;
	for (int dir : {0, 1})
	    if (inset.Domain(dir).Min() < wall.Domain(dir).Min() - ON_ZERO_TOLERANCE ||
		inset.Domain(dir).Max() > wall.Domain(dir).Max() + ON_ZERO_TOLERANCE)
		return 0.0;
	double length = 0.0;
	for (int i = 0; i < wall.CVCount(0); ++i) {
	    ON_3dPoint a, b;
	    if (!wall.GetCV(i, 0, a) || !wall.GetCV(i, 1, b))
		return 0.0;
	    length = std::max(length, a.DistanceTo(b));
	}
	return length / wall.Domain(1).Length();
    }

public:
    static bool covers(const ON_Surface &outer, const ON_SimpleArray<ON_Curve *> &outline,
	const ON_Surface &inner, const ON_SimpleArray<ON_Curve *> &inset, double distance)
    {
	const auto *a = ON_RevSurface::Cast(&outer);
	const auto *b = ON_RevSurface::Cast(&inner);
	double speed = 0.0;
	double roundoff = ON_ZERO_TOLERANCE;
	if (a && b) {
	    const auto *profile = ON_NurbsCurve::Cast(a->m_curve);
	    if (!profile || !b->m_curve || !profile->Domain().Includes(b->m_curve->Domain()) ||
		!coincident_revolution_patches(b, a, ON_ZERO_TOLERANCE))
		return false;
	    speed = boolean_meridian_speed_bound(*profile);
	    roundoff = boolean_uv_roundoff(2.0 * ON_PI, ON_ZERO_TOLERANCE);
	} else {
	    const auto *wall = ON_NurbsSurface::Cast(&outer);
	    const auto *patch = ON_NurbsSurface::Cast(&inner);
	    if (!wall || !patch)
		return false;
	    speed = ruling_speed(*wall, *patch);
	}
	if (!(speed > 0.0) || !std::isfinite(speed) || !(distance > 0.0) || !std::isfinite(distance))
	    return false;
	// Reserve one eighth per outline for the chord approximation.
	const double gap = distance / speed;
	const double error = gap / 8.0;
	BooleanPatchOutline wide(a, error), narrow(b, error);
	return narrow.build(inset) && wide.build(outline) &&
	    wide.encloses(narrow, gap - 2.0 * error, roundoff);
    }
};


// Convert the trimmed surface of revolution only after restricting
// its angular range. Its NURBS form has a different parameterization.
static bool
boolean_trim_patch(ON_NurbsSurface &patch, const ON_Surface &surface, const ON_BoundingBox &uv)
{
    const auto restrict_patch = [&uv](ON_Surface &part) {
	for (int axis = 0; axis < 2; ++axis) {
	    const ON_Interval range(uv.m_min[axis], uv.m_max[axis]);
	    if (!range.IsIncreasing() || !part.Domain(axis).Includes(range) ||
		!part.Trim(axis, range))
		return false;
	}
	return true;
    };
    if (const auto *spline = ON_NurbsSurface::Cast(&surface)) {
	patch = *spline;
	return restrict_patch(patch);
    }
    if (const auto *rev = ON_RevSurface::Cast(&surface)) {
	ON_RevSurface part(*rev);
	return restrict_patch(part) && part.GetNurbForm(patch) > 0;
    }
    return false;
}


// Positive NURBS weights bound a trim by its control polygon, and
// each corresponding surface patch by its control net. The points
// within tolerance of the model segment form a convex set.
static bool
boolean_trim_inside_segment(const ON_BezierCurve &trim, const ON_Surface &surface,
    const ON_Line &line, double tolerance, unsigned int depth, size_t &subdivisions)
{
    if (++subdivisions > BOOLEAN_LOOP_MAXIMUM_SUBDIVISIONS)
	return false;

    ON_BoundingBox uv;
    for (int i = 0; i < trim.CVCount(); ++i) {
	ON_3dPoint p;
	if (!(trim.Weight(i) > 0.0) || !std::isfinite(trim.Weight(i)) ||
	    !trim.GetCV(i, p) || !p.IsValid() || !uv.Set(p, true))
	    return false;
    }
    ON_NurbsSurface patch;
    if (!boolean_trim_patch(patch, surface, uv))
	return false;

    bool inside = true;
    for (int i = 0; i < patch.CVCount(0); ++i) {
	for (int j = 0; j < patch.CVCount(1); ++j) {
	    ON_3dPoint p;
	    double t;
	    if (!(patch.Weight(i, j) > 0.0) || !std::isfinite(patch.Weight(i, j)) ||
		!patch.GetCV(i, j, p) || !p.IsValid() || !line.ClosestPointTo(p, &t))
		return false;
	    const ON_3dPoint closest = line.PointAt(std::max(0.0, std::min(t, 1.0)));
	    if (!(closest.DistanceTo(p) <= tolerance))
		inside = false;
	}
    }
    if (inside)
	return true;
    if (depth >= BOOLEAN_LOOP_MAXIMUM_DEPTH)
	return false;
    ON_BezierCurve left, right;
    return trim.Split(0.5, left, right) &&
	boolean_trim_inside_segment(left, surface, line, tolerance, depth + 1, subdivisions) &&
	boolean_trim_inside_segment(right, surface, line, tolerance, depth + 1, subdivisions);
}


// A polyline lift reserves part of the tolerance for approximation.
// On a straight edge we can instead bound the original trim directly.
// Matching the endpoints in trim order also proves coverage of the
// segment by continuity of the projection onto the line.
static inline bool
boolean_trim_follows_chord(const ON_BrepTrim &trim, const ON_Line &line,
    double tolerance, size_t &subdivisions, bool reverse)
{
    if (trim.SpanCount() != 1)
	return false;
    const ON_Surface *surface = trim.SurfaceOf();
    if (!surface || !(line.Length() > 2.0 * tolerance))
	return false;

    ON_NurbsSurface plane;
    if (ON_PlaneSurface::Cast(surface)) {
	if (surface->GetNurbForm(plane) != 1)
	    return false;
	surface = &plane;
    }
    for (bool last : {false, true}) {
	const ON_3dPoint p = boolean_lifted_trim_endpoint(trim, (last != trim.m_bRev3d) != reverse);
	if (!p.IsValid() || p.DistanceTo(last ? line.to : line.from) > tolerance)
	    return false;
    }

    ON_NurbsCurve curve;
    ON_BezierCurve span;
    return trim.GetNurbForm(curve) == 1 && curve.SpanCount() == 1 &&
	curve.ConvertSpanToBezier(0, span) &&
	boolean_trim_inside_segment(span, *surface, line, tolerance, 0, subdivisions);
}


// A single rational span with positive weights stays inside its control
// hull. Ordered projections rule out a return along the chord.
static inline bool
boolean_curve_follows_chord(const ON_Curve &curve, const ON_Line &line, double tolerance)
{
    ON_NurbsCurve spline;
    if (curve.SpanCount() != 1 || curve.GetNurbForm(spline) != 1 || spline.SpanCount() != 1 ||
	curve.PointAtStart().DistanceTo(line.from) > tolerance ||
	curve.PointAtEnd().DistanceTo(line.to) > tolerance)
	return false;
    double previous = 0.0;
    for (int i = 0; i < spline.CVCount(); ++i) {
	ON_3dPoint p;
	double t;
	if (!(spline.Weight(i) > 0.0) || !std::isfinite(spline.Weight(i)) ||
	    !spline.GetCV(i, p) || !p.IsValid() || !line.ClosestPointTo(p, &t) ||
	    !(t >= previous && t <= 1.0) || !(p.DistanceTo(line.PointAt(t)) <= tolerance))
	    return false;
	previous = t;
    }
    return true;
}


// The two sides of a cut can cross just before a common tip. Walk
// both polylines away from the tip along the chord. Their signed
// separation is linear between consecutive projected vertices. Only
// accept one crossing from inverted to positive width in a CCW loop.
static inline bool
boolean_inverted_tip(const ON_PolylineCurve &a, const ON_PolylineCurve &b,
    const ON_NurbsSurface &surface, double uv_tolerance, double model_tolerance,
    double &ta, double &tb)
{
    if (a.Dimension() != 2 || b.Dimension() != 2 || !a.IsValid() || !b.IsValid())
	return false;
    const ON_3dPoint origin = a.PointAtStart();
    ON_3dVector axis = a.PointAtEnd() - origin;
    if (!axis.Unitize() || origin.DistanceTo(b.PointAtEnd()) > uv_tolerance ||
	a.PointAtEnd().DistanceTo(b.PointAtStart()) > uv_tolerance)
	return false;

    const ON_3dVector normal(-axis.y, axis.x, 0.0);
    const auto station = [&](const ON_3dPoint &p) { return axis * (p - origin); };
    const double scale = std::max(1.0, std::max(origin.MaximumCoordinate(),
	a.PointAtEnd().MaximumCoordinate()));
    const double roundoff = boolean_uv_roundoff(scale, uv_tolerance);
    const auto &x = a.m_pline;
    const auto &y = b.m_pline;
    int i = 0, j = y.Count() - 1;
    double previous = 0.0, prev_a = 0.0, prev_b = 0.0;
    bool resolved = false;
    for (;;) {
	const ON_Interval u(station(x[i]), station(x[i + 1]));
	const ON_Interval v(station(y[j]), station(y[j - 1]));
	if (!u.IsIncreasing() || !v.IsIncreasing())
	    return false;
	if (i + 2 == x.Count() && j == 1)
	    break;
	const double next = std::min(u.Max(), v.Max());
	if (!(next > std::max(u.Min(), v.Min())) ||
	    (i + 2 == x.Count() && u.Max() <= v.Max()) ||
	    (j == 1 && v.Max() <= u.Max()))
	    return false;

	const double s = u.NormalizedParameterAt(next), t = v.NormalizedParameterAt(next);
	const double pa = ON_Interval(a.m_t[i], a.m_t[i + 1]).ParameterAt(s);
	const double pb = ON_Interval(b.m_t[j], b.m_t[j - 1]).ParameterAt(t);
	const ON_3dVector gap = (y[j] - x[i]) +
	    t * (y[j - 1] - y[j]) - s * (x[i + 1] - x[i]);
	const double width = normal * gap;
	if (width < -roundoff) {
	    if (previous > 0.0 || -width > uv_tolerance)
		return false;
	} else if (width > roundoff && !ZERO(previous)) {
	    if (previous < 0.0) {
		const double fraction = -previous / (width - previous);
		ta = ON_Interval(prev_a, pa).ParameterAt(fraction);
		tb = ON_Interval(prev_b, pb).ParameterAt(fraction);
	    }
	    resolved = resolved || width > uv_tolerance;
	} else {
	    return false;
	}
	previous = width;
	prev_a = pa;
	prev_b = pb;
	if (u.Max() <= v.Max())
	    ++i;
	if (v.Max() <= u.Max())
	    --j;
    }
    if (!resolved || !(a.PointAt(ta).DistanceTo(b.PointAt(tb)) <= roundoff))
	return false;

    // Bound both discarded paths against the same model segment.
    // A narrow loop in UV can still lift to a substantial feature.
    const ON_3dPoint end = a.PointAt(ta);
    const ON_Line line(surface.PointAt(origin.x, origin.y), surface.PointAt(end.x, end.y));
    size_t subdivisions = 0;
    const auto follows = [&](const ON_PolylineCurve &path, ON_Interval span) {
	ON_NurbsCurve curve;
	if (path.GetNurbForm(curve) != 1 || !curve.Trim(span) || curve.Domain() != span)
	    return false;
	for (int k = 0; k < curve.SpanCount(); ++k) {
	    ON_BezierCurve arc;
	    if (!curve.ConvertSpanToBezier(k, arc) || !boolean_trim_inside_segment(
		    arc, surface, line, model_tolerance * 0.5, 0, subdivisions))
		return false;
	}
	return true;
    };
    return follows(a, ON_Interval(a.Domain().Min(), ta)) &&
	follows(b, ON_Interval(tb, b.Domain().Max()));
}


static inline bool
boolean_loop_covered_by_polygon(const ON_SimpleArray<ON_Curve *> &loop,
    const ON_SimpleArray<ON_Curve *> &polygon, double tolerance)
{
    if (polygon.Count() < 3 || !boolean_loop_is_continuous_and_closed(loop, tolerance))
	return false;

    // Subtraction orients the cutter clockwise. Only accept a straight,
    // strictly convex loop, with every other corner inside each side.
    double scale = 1.0;
    std::vector<ON_3dPoint> corners;
    for (int i = 0; i < polygon.Count(); ++i) {
	const ON_Curve *side = polygon[i];
	ON_NurbsCurve segment;
	if (!side || side->Dimension() != 2 || side->Degree() != 1 ||
	    side->GetNurbForm(segment) <= 0 || segment.CVCount() != 2 ||
	    !(segment.Weight(0) > 0.0) || !(segment.Weight(1) > 0.0))
	    return false;
	const ON_3dPoint corner = side->PointAtStart();
	scale = std::max(scale, corner.MaximumCoordinate());
	corners.push_back(corner);
    }
    const double roundoff = boolean_uv_roundoff(scale, tolerance);
    if (!boolean_loop_is_continuous_and_closed(polygon, roundoff))
	return false;
    std::vector<ON_3dVector> normals;
    for (size_t i = 0; i < corners.size(); ++i) {
	const size_t next = (i + 1) % corners.size();
	const ON_3dVector side = corners[next] - corners[i];
	ON_3dVector inward(side.y, -side.x, 0.0);
	if (side.Length() <= roundoff || !inward.Unitize())
	    return false;
	for (size_t j = 0; j < corners.size(); ++j) {
	    if (j != i && j != next && !(inward * (corners[j] - corners[i]) > roundoff))
		return false;
	}
	normals.push_back(inward);
    }

    // Positive weights bound the whole curve by its control hull.
    // An exterior control leaves containment undecided.
    for (int i = 0; i < loop.Count(); ++i) {
	ON_NurbsCurve curve;
	if (loop[i]->Dimension() != 2 || loop[i]->GetNurbForm(curve) <= 0 || !curve.IsValid())
	    return false;
	for (int j = 0; j < curve.CVCount(); ++j) {
	    ON_3dPoint point;
	    if (!(curve.Weight(j) > 0.0) || !curve.GetCV(j, point) || !point.IsValid())
		return false;
	    for (size_t k = 0; k < corners.size(); ++k) {
		if (!(normals[k] * (point - corners[k]) >= -roundoff))
		    return false;
	    }
	}
    }
    return true;
}


static bool
append_boolean_loop_arc(
    const ON_SimpleArray<ON_Curve *> &loop,
    int start_index,
    int curve_count,
    ON_PolyCurve &arc)
{
    const int loop_curve_count = loop.Count();
    for (int curve_offset = 0; curve_offset < curve_count; ++curve_offset) {
	const int curve_index =
	    (start_index + curve_offset) % loop_curve_count;
	if (loop[curve_index] == NULL ||
	    !append_boolean_loop_curve_to_polycurve(
		loop[curve_index]->Duplicate(), arc))
	{
	    return false;
	}
    }

    return true;
}


/* A continuous closed loop whose complete NURBS control polygon is collinear
 * cannot enclose parameter-space area.  This catches one-curve polylines
 * which run out and retrace themselves: their bounding-box diagonal and
 * curve length are nonzero, so point-collapse tests alone miss them.  The
 * proof uses only coordinate-roundoff tolerance, preserving narrow loops
 * with any resolvable transverse extent. */
static bool
boolean_loop_is_collinear(const ON_SimpleArray<ON_Curve *> &loop)
{
    ON_SimpleArray<ON_3dPoint> control_points;
    double coordinate_scale = 1.0;
    for (int curve_index = 0; curve_index < loop.Count(); ++curve_index) {
	if (loop[curve_index] == NULL) {
	    return false;
	}

	ON_NurbsCurve nurbs;
	if (loop[curve_index]->GetNurbForm(nurbs) <= 0) {
	    return false;
	}
	for (int control_index = 0; control_index < nurbs.CVCount();
	     ++control_index)
	{
	    ON_3dPoint point;
	    if (!nurbs.GetCV(control_index, point) || !point.IsValid()) {
		return false;
	    }
	    coordinate_scale = std::max(coordinate_scale, fabs(point.x));
	    coordinate_scale = std::max(coordinate_scale, fabs(point.y));
	    coordinate_scale = std::max(coordinate_scale, fabs(point.z));
	    control_points.Append(point);
	}
    }
    if (control_points.Count() < 1) {
	return true;
    }

    const double tolerance = 2.0 * std::max(ON_ZERO_TOLERANCE,
	ON_EPSILON * coordinate_scale);
    const ON_3dPoint origin = control_points[0];
    int direction_index = 0;
    double maximum_distance = 0.0;
    for (int point_index = 1; point_index < control_points.Count();
	 ++point_index)
    {
	const double distance = origin.DistanceTo(control_points[point_index]);
	if (distance > maximum_distance) {
	    maximum_distance = distance;
	    direction_index = point_index;
	}
    }
    if (maximum_distance <= tolerance) {
	return true;
    }

    ON_3dVector direction = control_points[direction_index] - origin;
    if (!direction.Unitize()) {
	return true;
    }
    for (int point_index = 1; point_index < control_points.Count();
	 ++point_index)
    {
	const ON_3dVector offset = control_points[point_index] - origin;
	if (ON_CrossProduct(offset, direction).Length() > tolerance) {
	    return false;
	}
    }
    return true;
}


// A long oblique edge can enclose the whole loop in its bounding
// box. A witness outside every positive-weight span rules out a
// retrace without constructing and comparing all pairs of arcs.
static bool
boolean_point_off_curve(const ON_3dPoint &point, const ON_Curve &curve,
    double tolerance)
{
    ON_NurbsCurve nurbs;
    if (!curve.GetNurbForm(nurbs))
	return false;
    return for_each_boolean_bezier_span(nurbs, [&](const ON_BezierCurve &span) {
	ON_BoundingBox bounds;
	if (!boolean_add_span_bounds(span, bounds))
	    return false;
	if (bounds.MinimumDistanceTo(point) > tolerance)
	    return true;
	if (span.Degree() != 1)
	    return false;
	const ON_Line line(span.PointAt(0.0), span.PointAt(1.0));
	return line.IsValid() && line.MinimumDistanceTo(point) > tolerance;
    });
}


// Every split below assigns each whole curve to just one of the two
// arcs.  On a retrace, every point of that curve must also occur on a
// different curve. Check the whole-curve boxes first. If every probe
// could still lie on another curve, keep the full equivalence test.
static bool
boolean_loop_has_unmatched_point(const ON_SimpleArray<ON_Curve *> &loop)
{
    std::vector<ON_BoundingBox> bounds(loop.Count());
    double scale = 1.0;
    for (int i = 0; i < loop.Count(); ++i) {
	ON_BoundingBox &box = bounds[i];
	if (!loop[i]->GetBoundingBox(box) || !box.IsValid())
	    return false;
	scale = std::max(scale, std::max(box.m_min.MaximumCoordinate(),
	    box.m_max.MaximumCoordinate()));
    }

    const double tolerance = std::max(ON_ZERO_TOLERANCE, ON_SQRT_EPSILON * scale);
    for (int i = 0; i < loop.Count(); ++i) {
	const ON_3dPoint point = loop[i]->PointAt(loop[i]->Domain().Mid());
	if (!point.IsValid())
	    continue;
	bool covered = false;
	for (int j = 0; j < loop.Count(); ++j) {
	    if (i != j && bounds[j].MinimumDistanceTo(point) <= tolerance &&
		!boolean_point_off_curve(point, *loop[j], tolerance)) {
		covered = true;
		break;
	    }
	}
	if (!covered)
	    return true;
    }
    return false;
}


static inline bool
loop_is_degenerate(const ON_SimpleArray<ON_Curve *> &loop)
{
    if (loop.Count() < 1) {
	return true;
    }
    if (!boolean_loop_is_continuous_and_closed(loop)) {
	return false;
    }
    if (boolean_loop_is_collinear(loop)) {
	return true;
    }
    if (loop.Count() == 1) {
	ON_BoundingBox bbox;
	return loop[0]->GetTightBoundingBox(bbox) &&
	    bbox.Diagonal().Length() <= ON_ZERO_TOLERANCE;
    }
    if (boolean_loop_has_unmatched_point(loop))
	return false;

    for (int first_start = 0; first_start < loop.Count(); ++first_start) {
	for (int first_curve_count = 1;
	     first_curve_count < loop.Count(); ++first_curve_count)
	{
	    ON_PolyCurve first_arc;
	    ON_PolyCurve second_arc;
	    const int second_start =
		(first_start + first_curve_count) % loop.Count();
	    if (!append_boolean_loop_arc(loop, first_start, first_curve_count,
		    first_arc) ||
		!append_boolean_loop_arc(loop, second_start,
		    loop.Count() - first_curve_count, second_arc))
	    {
		return false;
	    }
	    if (ON_CurvesAreEquivalent(&first_arc, &second_arc,
		ON_ZERO_TOLERANCE, true))
	    {
		return true;
	    }
	}
    }

    return false;
}


#endif
