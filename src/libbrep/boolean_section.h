/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_BOOLEAN_SECTION_H
#define LIBBREP_BOOLEAN_SECTION_H

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <vector>

#include "brep.h"
#include "brep/assembly.h"
#include "affine_surface.h"
#include "bezier_lift.h"
#include "boolean_gap.h"
#include "boolean_topology.h"
#include "brep_except.h"
#include "brep_defines.h"
#include "nurbs_closest.h"
#include "nurbs_overlap.h"


// The overlap is an increasing intersection with the parent segment.
// TransformParameterTo can round a full segment end outside its native
// domain. Keep the stored bounds and transform only the interior cuts.
inline ON_Interval
boolean_segment_interval(const ON_Interval &parent, const ON_Interval &native,
    const ON_Interval &overlap)
{
    const auto endpoint = [&](int i) {
	return std::fpclassify(overlap[i] - parent[i]) == FP_ZERO ? native[i] :
	    parent.TransformParameterTo(native, overlap[i]);
    };
    return ON_Interval(endpoint(0), endpoint(1));
}


// Shortening a ruling interpolates the end profiles in homogeneous
// coordinates. Rounding even a constant component can turn a parallel
// extrusion into a slightly twisted surface at the next intersection.
inline void
boolean_shrink_surface(ON_Brep &brep, ON_BrepFace &face)
{
    const auto *surface = ON_NurbsSurface::Cast(face.SurfaceOf());
    if (!surface || !surface->IsRational() || surface->Dimension() != 3 ||
	(surface->CVCount(0) != 2 && surface->CVCount(1) != 2)) {
	brep.ShrinkSurface(face);
	return;
    }

    // ShrinkSurface may delete the old surface. Record invariants
    // across the entire profile before either direction is trimmed.
    const int ruling = surface->CVCount(0) == 2 ? 0 : 1;
    const ON_Interval domain = surface->Domain(ruling);
    const auto control = [ruling](const ON_NurbsSurface &s, int i, int end) {
	return s.CV(ruling ? i : end, ruling ? end : i);
    };
    std::array<bool, 4> constant = {true, true, true, true};
    for (int i = 0; i < surface->CVCount(1 - ruling); ++i) {
	const double *a = control(*surface, i, 0), *b = control(*surface, i, 1);
	for (int k = 0; k < 4; ++k)
	    constant[k] = constant[k] && EQUAL(a[k], b[k]);
    }
    if (!brep.ShrinkSurface(face) || !constant[3])
	return;

    // Only an original end supplies an independent reference. Its
    // controls already reflect any simultaneous trim across the profile.
    auto *part = ON_NurbsSurface::Cast(brep.m_S[face.m_si]);
    if (!part || !part->IsRational() || part->CVCount(ruling) != 2)
	return;
    const ON_Interval shortened = part->Domain(ruling);
    const bool kept_start = EQUAL(domain[0], shortened[0]);
    const bool kept_end = EQUAL(domain[1], shortened[1]);
    if (kept_start == kept_end)
	return;
    for (int i = 0; i < part->CVCount(1 - ruling); ++i) {
	const double *original = control(*part, i, kept_start ? 0 : 1);
	double *cut = control(*part, i, kept_start ? 1 : 0);
	for (int k = 0; k < 4; ++k)
	    if (constant[k])
		cut[k] = original[k];
    }
    part->DestroyRuntimeCache();
    face.DestroyRuntimeCache();
}


// A single box combines the angular and axial extremes of a winding
// strip even when they occur far apart. At each angle, the outer trim
// bounds all meridian parameters of the face. Keep separate boxes for
// the two halves of the sweep, including straddling spans in both.
class BooleanRevolutionBounds {
    ON_BoundingBox m_boxes[2];

public:
    BooleanRevolutionBounds(const ON_RevSurface &surface, const ON_BrepLoop &loop)
    {
	if (!loop.m_pbox.IsValid())
	    return;
	const int angle = surface.m_bTransposed ? 1 : 0;
	const double split = loop.m_pbox.Center()[angle];
	ON_BoundingBox uv[2];
	for (int i = 0; i < loop.TrimCount(); ++i) {
	    const ON_BrepTrim *trim = loop.Trim(i);
	    ON_NurbsCurve c;
	    if (!trim || !trim->GetNurbForm(c) || !c.IsValid())
		return;
	    // Positive weights enclose each span in its active control hull.
	    for (int start = 0; start < c.CVCount() - c.Degree(); ++start) {
		ON_BoundingBox span;
		for (int j = start; j <= start + c.Degree(); ++j) {
		    ON_3dPoint p;
		    if (!(c.Weight(j) > 0.0) || !c.GetCV(j, p) || !p.IsValid())
			return;
		    span.Set(p, true);
		}
		if (span.m_min[angle] <= split)
		    uv[0].Union(span);
		if (span.m_max[angle] >= split)
		    uv[1].Union(span);
	    }
	}
	for (int half : {0, 1}) {
	    const ON_BoundingBox &box = uv[half];
	    if (!box.IsValid())
		return;
	    ON_RevSurface patch(surface);
	    for (int d : {0, 1}) {
		ON_Interval active;
		if (!active.Intersection(patch.Domain(d), ON_Interval(box.m_min[d], box.m_max[d])) ||
		    !active.IsIncreasing() || !patch.Trim(d, active))
		    return;
	    }
	    m_boxes[half] = patch.BoundingBox();
	}
    }

    bool separated(const ON_BoundingBox &other) const
    {
	return other.IsValid() && m_boxes[0].IsValid() && m_boxes[1].IsValid() &&
	    m_boxes[0].MinimumDistanceTo(other) > INTERSECTION_TOL &&
	    m_boxes[1].MinimumDistanceTo(other) > INTERSECTION_TOL;
    }
};


using BooleanRim = std::vector<std::unique_ptr<ON_NurbsCurve>>;


// The start of an outer loop is arbitrary. Anchor on a unique
// common side, then follow the trim order dictated by the faces.
// Coincident vertices alone can hide a bowed side or a thin lens.
inline bool
boolean_same_rim(const BooleanRim &a, const BooleanRim &b, bool reverse, double tolerance)
{
    const size_t n = a.size();
    if (n < 3 || n != b.size())
	return false;
    const auto matches = [&](size_t i, size_t j) {
	bool reversed = false;
	return a[i] && b[j] && brep_curves_coincident(*a[i], *b[j], tolerance, &reversed) &&
	    reversed == reverse;
    };
    size_t start = n;
    for (size_t j = 0; j < n; ++j) {
	if (!matches(0, j))
	    continue;
	if (start != n)
	    return false;
	start = j;
    }
    if (start == n)
	return false;
    for (size_t i = 1; i < n; ++i) {
	if (!matches(i, (start + (reverse ? n - i : i)) % n))
	    return false;
    }
    return true;
}


// Positive weights bound the entire curve by the signed distances of
// its controls. A positive minimum requires strict separation.
inline bool
boolean_controls_on_side(const ON_NurbsCurve &curve, const ON_3dPoint &origin,
    const ON_3dVector &normal, double minimum)
{
    for (int i = 0; i < curve.CVCount(); ++i) {
	ON_3dPoint p;
	if (!(curve.Weight(i) > 0.0) || !curve.GetCV(i, p) || !p.IsValid() ||
	    !((p - origin) * normal >= minimum))
	    return false;
    }
    return true;
}


// When a corner approaches a straight trim, the two incident sections
// can both trigger a proximity hit. Positive rational weights keep each
// section inside its control hull, including between consecutive knots.
inline bool
boolean_corner_off_line(const ON_Curve &rim, const ON_Curve &incoming,
    const ON_Curve &outgoing, double tolerance)
{
    if (rim.Degree() != 1 || rim.SpanCount() != 1)
	return false;
    const auto a = rim.PointAtStart(), b = rim.PointAtEnd();
    ON_3dVector normal(a.y - b.y, b.x - a.x, 0.0);
    if (!normal.Unitize())
	return false;
    const double scale = std::max({1.0, a.MaximumCoordinate(), b.MaximumCoordinate()});
    const double clearance = boolean_uv_roundoff(scale, tolerance);
    if (!(clearance > 0.0))
	return false;
    if ((incoming.PointAtEnd() - a) * normal < 0.0)
	normal.Reverse();
    for (const auto *cut : {&incoming, &outgoing}) {
	ON_NurbsCurve curve;
	if (cut->GetNurbForm(curve) <= 0 || !curve.IsValid() ||
	    !boolean_controls_on_side(curve, a, normal, clearance))
	    return false;
    }
    return true;
}


// A straight side of a coplanar contact can separate two parts of
// an existing face. If every other side follows its boundary, reuse
// that run instead of intersecting independent fits of the same rim.
struct BooleanRimCut {
    int first = -1, last = -1;
    double start = 0.0, end = 0.0;

private:
    // Require one unambiguous interior projection. At a vertex the
    // adjacent edges would give two possible starts for the run.
    static int locate(const BooleanRim &rim, const ON_3dPoint &point,
	double tolerance, double clearance, double &t)
    {
	int side = -1;
	for (size_t i = 0; i < rim.size(); ++i) {
	    const ON_NurbsCurve &c = *rim[i];
	    if (point.DistanceTo(c.PointAtStart()) <= clearance ||
		point.DistanceTo(c.PointAtEnd()) <= clearance)
		return -1;
	    if (c.BoundingBox().MinimumDistanceTo(point) > tolerance)
		continue;
	    double u = c.Domain().Min();
	    if (!ON_NurbsCurve_GetClosestPoint(&u, &c, point))
		return -1;
	    if (point.DistanceTo(c.PointAt(u)) > tolerance)
		continue;
	    if (side >= 0 || !c.Domain().Includes(u, true))
		return -1;
	    side = static_cast<int>(i);
	    t = u;
	}
	return side;
    }

    bool separates(const BooleanRim &rim, const BooleanRim &patch, int cut, int direction,
	const ON_3dVector &normal, double tolerance, double clearance) const
    {
	const int n = static_cast<int>(rim.size()), m = static_cast<int>(patch.size());
	if ((first + m - 2) % n != last)
	    return false;
	const ON_3dPoint a = rim[first]->PointAt(start), b = rim[last]->PointAt(end);
	ON_3dVector across = ON_CrossProduct(normal, b - a);
	if (!across.Unitize() || a.DistanceTo(b) <= clearance)
	    return false;
	const double sign = (rim[first]->PointAtEnd() - a) * across;
	if (std::fabs(sign) <= clearance)
	    return false;
	if (sign < 0.0)
	    across.Reverse();

	for (int k = 0; k < n; ++k) {
	    const int edge = (first + k) % n;
	    const auto &side = *rim[edge];
	    if (k >= m - 1) {
		if (!boolean_controls_on_side(side, a, -across, -tolerance))
		    return false;
		continue;
	    }
	    ON_NurbsCurve shared(side);
	    if (edge == first || edge == last) {
		ON_NurbsCurve rest(side);
		const ON_Interval d = side.Domain();
		const double t = edge == first ? start : end;
		const ON_Interval before(d.Min(), t), after(t, d.Max());
		if (!shared.Trim(edge == first ? after : before) ||
		    !rest.Trim(edge == first ? before : after) ||
		    !boolean_controls_on_side(rest, a, -across, -tolerance))
		    return false;
	    }
	    const auto &peer = *patch[(cut + m + direction * (k + 1)) % m];
	    if (shared.PointAtStart().DistanceTo(peer.PointAt(peer.Domain()[direction < 0])) > tolerance ||
		shared.PointAtEnd().DistanceTo(peer.PointAt(peer.Domain()[direction > 0])) > tolerance ||
		!boolean_controls_on_side(shared, a, across, -tolerance) ||
		!boolean_controls_on_side(peer, a, across, -tolerance) ||
		!brep_curves_coincident(shared, peer, clearance))
		return false;
	}
	return true;
    }

public:
    bool find(const BooleanRim &rim, const BooleanRim &patch, const ON_3dVector &normal,
	double tolerance, double clearance)
    {
	if (patch.size() < 3 || rim.size() < patch.size() - 1)
	    return false;
	bool found = false;
	for (size_t i = 0; i < patch.size(); ++i) {
	    const auto &cut = *patch[i];
	    if (cut.Degree() != 1 || cut.SpanCount() != 1)
		continue;
	    BooleanRimCut trial;
	    trial.first = locate(rim, cut.PointAtEnd(), tolerance, clearance, trial.start);
	    if (trial.first < 0)
		continue;
	    trial.last = locate(rim, cut.PointAtStart(), tolerance, clearance, trial.end);
	    if (trial.last < 0 || trial.first == trial.last)
		continue;
	    for (int direction : {1, -1}) {
		if (trial.separates(rim, patch, static_cast<int>(i), direction, normal, tolerance, clearance)) {
		    if (found)
			return false;
		    *this = trial;
		    found = true;
		}
		std::swap(trial.first, trial.last);
		std::swap(trial.start, trial.end);
	    }
	}
	return found;
    }
};


// Sampled speed need not bound the speed near a crossing. A chord
// longer than the model tolerance resolves two distinct hits, even
// when the estimated parameter tolerance would merge them.
inline bool
boolean_section_chord_close(const ON_Curve &curve, const ON_Surface &surface,
    double a, double b, double model_tolerance)
{
    const auto lift = [&](double t, ON_3dPoint &point) {
	const ON_3dPoint uv = curve.PointAt(t);
	return uv.IsValid() && surface.EvPoint(uv.x, uv.y, point) && point.IsValid();
    };
    ON_3dPoint start, end;
    return lift(a, start) && lift(b, end) && start.DistanceTo(end) <= model_tolerance;
}


inline bool
boolean_section_parameters_close(const ON_Curve &curve, const ON_Surface *surface,
    double a, double b, double parameter_tolerance, double model_tolerance)
{
    return ON_NearZero(b - a, parameter_tolerance) &&
	(!surface || b <= a || boolean_section_chord_close(curve, *surface, a, b, model_tolerance));
}


// Linear curve classes impose a minimum length that can hide a resolved
// model feature in a compressed UV chart. Their exact NURBS forms retain
// every span, native parameter, and source-boundary annotation.
inline ON_NurbsCurve *
boolean_linear_nurbs_form(const ON_Curve &curve)
{
    if (!ON_LineCurve::Cast(&curve) && !ON_PolylineCurve::Cast(&curve))
	return nullptr;
    std::unique_ptr<ON_NurbsCurve> equivalent(new ON_NurbsCurve);
    if (curve.GetNurbForm(*equivalent) != 1 || !equivalent->IsValid() ||
	equivalent->Domain() != curve.Domain())
	return nullptr;
    equivalent->CopyUserData(curve);
    return equivalent.release();
}


// Moving a polyline end can put its final span below the UV coincidence
// floor without making the physical boundary degenerate.
inline bool
boolean_set_trim_endpoint(ON_Curve *&curve, const ON_3dPoint &point, bool start)
{
    if (!curve || !point.IsValid() ||
	!(start ? curve->SetStartPoint(point) : curve->SetEndPoint(point)))
	return false;
    if (curve->IsValid())
	return true;
    if (!ON_PolylineCurve::Cast(curve))
	return false;
    std::unique_ptr<ON_NurbsCurve> equivalent(boolean_linear_nurbs_form(*curve));
    if (!equivalent)
	return false;
    delete curve;
    curve = equivalent.release();
    return true;
}


// LineCurve's minimum UV length need not resolve a physical feature on
// a large surface. Its degree-one NURBS form retains the same native
// interval and locus without imposing that representation's length floor.
inline ON_Curve *
boolean_trim_line_as_nurbs(const ON_Curve &curve, const ON_Interval &span)
{
    if (!ON_LineCurve::Cast(&curve) || !span.IsIncreasing() || !curve.Domain().Includes(span))
	return nullptr;
    std::unique_ptr<ON_NurbsCurve> line(boolean_linear_nurbs_form(curve));
    if (!line || !line->Trim(span) || !line->IsValid() ||
	line->Domain() != span || ZERO(line->PointAtStart().DistanceTo(line->PointAtEnd())))
	return nullptr;
    return line.release();
}


inline ON_Curve *
boolean_trim_exact_domain(const ON_Curve &curve, const ON_Interval &span)
{
    std::unique_ptr<ON_Curve> cut(curve.DuplicateCurve());
    if (cut && cut->Trim(span) && cut->IsValid() && cut->Domain() == span)
	return cut.release();
    return boolean_trim_line_as_nurbs(curve, span);
}


// A tangent hit can divide the short return between two long cuts.
// Split may reject one part and snap the other back to the joint.
// Use the same native parameter on both sides, even when the shorter
// polyline would have adjacent points below its coincidence limit.
inline ON_Curve *
boolean_linked_polyline_interval(const ON_PolylineCurve &path, const ON_Interval &span)
{
    if (!span.IsIncreasing() || !path.Domain().Includes(span))
	throw InvalidInterval("Invalid linked polyline interval.\n");

    // Trim can return the requested domain with a snapped endpoint.
    // Copy the interior samples directly and evaluate just the two ends.
    const double *knots = path.m_t.Array();
    const double *end = knots + path.m_t.Count();
    const double *first = std::upper_bound(knots, end, span.Min());
    const double *last = std::lower_bound(first, end, span.Max());
    std::unique_ptr<ON_PolylineCurve> part(new ON_PolylineCurve);
    part->m_pline.Append(path.PointAt(span.Min()));
    part->m_t.Append(span.Min());
    if (last > first) {
	part->m_pline.Append(int(last - first), path.m_pline.Array() + (first - knots));
	part->m_t.Append(int(last - first), first);
    }
    part->m_pline.Append(path.PointAt(span.Max()));
    part->m_t.Append(span.Max());
    if (!part->ChangeDimension(path.Dimension()))
	throw InvalidInterval("Unable to set the linked polyline dimension.\n");
    part->CopyUserData(path);
    if (part->IsValid())
	return part.release();
    if (ON_Curve *linear = boolean_linear_nurbs_form(*part))
	return linear;
    throw InvalidInterval("Unable to retain a linked polyline interval.\n");
}


// Split may reject a hit close to a knot or silently move it to the
// knot. A small parameter interval can still separate distinct model
// edges. Replace both sides together, preserving the other endpoints.
inline bool
boolean_recover_trim_split(const ON_Curve &rim, const ON_Interval &span,
    double t, const ON_3dPoint &hit, double tolerance, ON_Curve *&first, ON_Curve *&last)
{
    const auto *path = ON_PolylineCurve::Cast(&rim);
    if (!last || !hit.IsValid() || rim.Dimension() != 2 || (!path && !ON_NurbsCurve::Cast(&rim)) ||
	!span.Includes(t, true) || !rim.Domain().Includes(span) ||
	rim.PointAt(t).DistanceTo(hit) > tolerance)
	return false;

    const auto part = [&](const ON_Interval &range) -> ON_Curve * {
	if (path) {
	    try {
		return boolean_linked_polyline_interval(*path, range);
	    } catch (const InvalidInterval &) {
		return nullptr;
	    }
	}
	return boolean_trim_exact_domain(rim, range);
    };
    std::unique_ptr<ON_Curve> a(part(ON_Interval(span.Min(), t)));
    std::unique_ptr<ON_Curve> b(part(ON_Interval(t, span.Max())));
    const ON_Curve *start = first ? first : last;
    if (!a || !b || a->PointAtEnd().DistanceTo(hit) > tolerance ||
	b->PointAtStart().DistanceTo(hit) > tolerance ||
	a->PointAtStart().DistanceTo(start->PointAtStart()) > tolerance ||
	b->PointAtEnd().DistanceTo(last->PointAtEnd()) > tolerance)
	return false;

    delete first;
    delete last;
    first = a.release();
    last = b.release();
    return true;
}


// Check a directed part of the original carrier. In particular, the
// return at the tip of a section must follow the entire discarded
// interval. Matching its two endpoints would also accept a bowed lens.
inline bool
boolean_matches_section_span(const ON_Curve &section, ON_Interval span,
    const ON_Curve &other, double tolerance)
{
    const bool reverse = span.IsDecreasing();
    span.MakeIncreasing();
    if (!span.IsIncreasing() || !section.Domain().Includes(span))
	return false;
    std::unique_ptr<ON_Curve> piece(boolean_trim_exact_domain(section, span));
    bool backwards = false;
    return piece && (!reverse || piece->Reverse()) &&
	brep_curves_coincident(*piece, other, tolerance, &backwards) && !backwards;
}


// A rim's parameter is not a UV distance. Two reports of a cut
// endpoint agree only if the rim stays at the hit between them.
// Checking just the chord could hide a return to the same point.
inline bool
boolean_same_rim_hit(const ON_Curve &rim, double a, double b,
    const ON_3dPoint &hit, double tolerance)
{
    ON_Interval span(a, b);
    span.MakeIncreasing();
    if (!span.IsValid() || !rim.Domain().Includes(span))
	return false;
    if (span.IsSingleton())
	return true;
    // The two evaluations can round to the same point, leaving no
    // valid standalone segment to trim. Convexity of the ball lets
    // us check straight spans directly, including intervening bends.
    const auto *path = ON_PolylineCurve::Cast(&rim);
    if (path || ON_LineCurve::Cast(&rim)) {
	if (path) {
	    const double *knots = path->m_t.Array();
	    const double *end = knots + path->m_t.Count();
	    for (auto t = std::upper_bound(knots, end, span.Min()); t != end && *t < span.Max(); ++t) {
		if (path->m_pline[t - knots].DistanceTo(hit) > tolerance)
		    return false;
	    }
	}
	return rim.PointAt(a).DistanceTo(hit) <= tolerance &&
	    rim.PointAt(b).DistanceTo(hit) <= tolerance;
    }
    std::unique_ptr<ON_Curve> arc(boolean_trim_exact_domain(rim, span));
    return arc && brep_curve_locus_within_ball(*arc, hit, tolerance);
}


// Mapping a cut back from a polycurve can leave one floating-point
// step between the hit and the native joint. Keep the joint only if
// the entire intervening trace agrees with the boundary hit as well.
inline ON_Interval
boolean_linked_polyline_span(const ON_PolylineCurve &path, ON_Interval span,
    const ON_3dPoint *hits, double tolerance)
{
    const ON_Interval domain = path.Domain();
    if (!span.IsIncreasing() || !domain.Includes(span))
	return span;
    for (int end : {0, 1}) {
	const double native = domain[end];
	const double gap = std::fabs(span[end] - native);
	const double step = std::fabs(std::nextafter(native, domain[1 - end]) - native);
	if (!(gap > 0.0 && gap <= step) || !hits[end].IsValid())
	    continue;
	const double scale = std::max(1.0, hits[end].MaximumCoordinate());
	if (boolean_same_rim_hit(path, native, span[end], hits[end], boolean_uv_roundoff(scale, tolerance)))
	    span[end] = native;
    }
    return span;
}


// A small parameter shift at an end knot can move a boundary hit
// outside its UV tolerance. Preserve the requested interval when
// both endpoints are known, even if Split snapped to an end knot.
inline ON_Curve *
boolean_section_interval(const ON_Curve *curve, double start, double end,
    double point_tolerance = ON_DBL_MAX)
{
    const ON_Interval span(start, end);
    std::unique_ptr<ON_Curve> piece;
    try {
	piece.reset(sub_curve(curve, start, end));
	if (piece->Domain() == span ||
	    (!ON_LineCurve::Cast(curve) && !ON_NurbsCurve::Cast(curve)) ||
	    (piece->PointAtStart().DistanceTo(curve->PointAt(start)) <= point_tolerance &&
	     piece->PointAtEnd().DistanceTo(curve->PointAt(end)) <= point_tolerance))
	    return piece.release();
    } catch (InvalidInterval &) {
	// A line can also be trimmed when Split cannot construct
	// the discarded remainder. A missing spline needs more evidence.
	if (!ON_LineCurve::Cast(curve) || !span.IsIncreasing() ||
	    !curve->Domain().Includes(span))
	    throw;
    }
    piece.reset(boolean_trim_exact_domain(*curve, span));
    if (!piece || piece->PointAtStart().DistanceTo(curve->PointAt(start)) > point_tolerance ||
	piece->PointAtEnd().DistanceTo(curve->PointAt(end)) > point_tolerance ||
	(ON_LineCurve::Cast(curve) &&
	 piece->PointAtStart().DistanceTo(piece->PointAtEnd()) <= ON_ZERO_TOLERANCE))
	throw InvalidInterval("Unable to retain the section between boundary hits.\n");
    return piece.release();
}


inline bool
boolean_line_section(const ON_Curve *model, const ON_Curve *first, const ON_Curve *second)
{
    return ON_LineCurve::Cast(model) && ON_LineCurve::Cast(first) && ON_LineCurve::Cast(second);
}


// A ruled surface can supply an isocurve as a two-control NURBS
// even when its mate is a line. Splitting off the unused end may
// snap a resolved trim hit back to a knot on just one of the three
// curves. Trim their synchronized intervals directly on refinement.
inline bool
boolean_refined_line_section(const ON_Curve *model, const ON_Curve *first,
    const ON_Curve *second, double tolerance)
{
    if (tolerance >= INTERSECTION_TOL)
	return false;
    for (const auto *curve : {model, first, second}) {
	if (ON_LineCurve::Cast(curve))
	    continue;
	const auto *line = ON_NurbsCurve::Cast(curve);
	if (!line || line->Degree() != 1 || line->CVCount() != 2)
	    return false;
    }
    return true;
}


// A shared section can verify both lifts against its model curve.
// A loop arrangement can instead establish two distinct nodes on
// the same trim. In either case keep the original spline between
// them if Split cannot produce the discarded pieces.
inline ON_Curve *
boolean_resolved_interval(const ON_Curve *curve, const ON_Interval &part,
    bool preserve_clip)
{
    if (!preserve_clip) {
	try {
	    return boolean_section_interval(curve, part.Min(), part.Max());
	} catch (const InvalidInterval &) {
	    if (!ON_NurbsCurve::Cast(curve) || !part.IsIncreasing() ||
		!curve->Domain().Includes(part))
		throw;
	}
    }
    return boolean_trim_exact_domain(*curve, part);
}


// Distinct arrangement nodes bound an exact native interval. Split may
// snap to an end knot even when it reports a usable curve. Retain the
// requested domain before the graph decides whether to collapse nodes.
inline ON_Curve *
boolean_native_graph_interval(const ON_Curve *curve, const ON_Interval &span)
{
    const bool native = ON_NurbsCurve::Cast(curve) || ON_LineCurve::Cast(curve);
    std::unique_ptr<ON_Curve> part;
    try {
	part.reset(boolean_section_interval(curve, span.Min(), span.Max()));
	if (!native || (part && part->Domain() == span))
	    return part.release();
    } catch (const InvalidInterval &) {
	if (!native || !span.IsIncreasing() || !curve->Domain().Includes(span))
	    throw;
    }
    part.reset(boolean_trim_exact_domain(*curve, span));
    if (part)
	return part.release();
    throw InvalidInterval("Unable to retain the native graph interval.\n");
}


// Both sides of a split must agree on the hit. When a short end
// resolves on the surface, snapping the complementary piece back
// to the end knot can reopen an otherwise closed loop.
inline ON_Curve *
boolean_arrangement_interval(const ON_Curve *curve, const ON_Interval &span,
    const ON_Surface *surface, double arc_tolerance)
{
    const ON_Interval domain = curve->Domain();

    try {
	if (span.Min() - domain.Min() <= ON_SQRT_EPSILON ||
	    domain.Max() - span.Max() <= ON_SQRT_EPSILON) {
	    if (surface && span.IsIncreasing() && domain.Includes(span) &&
		(ON_NurbsCurve::Cast(curve) || ON_LineCurve::Cast(curve))) {
		const auto resolved = [&](double a, double b) {
		    return b > a && b - a < ON_SQRT_EPSILON &&
			!boolean_section_parameters_close(*curve, surface, a, b,
			    ON_SQRT_EPSILON, arc_tolerance);
		};
		const bool preserve = span.Length() < ON_SQRT_EPSILON ?
		    resolved(span.Min(), span.Max()) :
		    resolved(domain.Min(), span.Min()) || resolved(span.Max(), domain.Max());
		if (preserve) {
		    ON_Curve *part = boolean_trim_exact_domain(*curve, span);
		    if (part)
			return part;
		    throw InvalidInterval("Unable to extract the resolved graph interval.\n");
		}
	    }
	    return boolean_section_interval(curve, span.Min(), span.Max());
	}
	// For two interior nodes the first split can create an end knot
	// beside the second hit even though neither was near a boundary.
	return boolean_resolved_interval(curve, span, false);
    } catch (const InvalidInterval &) {
	// LineCurve trimming rejects spans below its minimum line length.
	// Keep the same locus and parameter as a degree-one spline so the
	// graph can retain the connection or explicitly collapse its nodes.
	ON_Curve *line = boolean_trim_line_as_nurbs(*curve, span);
	if (!line)
	    throw;
	return line;
    }
}


// A boundary overlap can stand in for the second hit only when it
// extends away from the segment. An overlap across its interior may
// be part of the trim itself.
inline int
boolean_section_overlap_end(const ON_Interval &part, double hit,
    const std::vector<ON_Interval> &overlaps, double tolerance)
{
    const bool start = std::fabs(hit - part.Min()) <= tolerance;
    const bool end = std::fabs(hit - part.Max()) <= tolerance;
    if (!part.IsIncreasing() || start == end)
	return -1;
    bool adjacent = false;
    for (const auto &span : overlaps) {
	if (span.Min() < part.Max() - tolerance &&
	    span.Max() > part.Min() + tolerance)
	    return -1;
	const double gap = start ? span.Min() - part.Max() : part.Min() - span.Max();
	if (std::fabs(gap) <= tolerance)
	    adjacent = true;
    }
    return adjacent ? (start ? 1 : 0) : -1;
}


// Split can reject a fragment ending just across a polycurve joint.
// A short chord alone does not rule out a loop. Bound the entire
// retained span in the same ball used to join adjacent UV pieces.
inline bool
boolean_section_at_joint(const ON_Curve &curve, const ON_Interval &part,
	const ON_3dPoint &joint, const ON_3dPoint *hit = nullptr,
	double tolerance = ON_ZERO_TOLERANCE)
{
    if (!part.IsIncreasing() || !curve.Domain().Includes(part) || !joint.IsValid())
	return false;
    // Only a boundary point at the joint can certify that the hit
    // parameter wandered onto its neighbor. Classification probes
    // and nearby but distinct hits still need roundoff agreement.
    if (!hit || !hit->IsValid() || hit->DistanceTo(joint) > ON_ZERO_TOLERANCE)
	tolerance = ON_ZERO_TOLERANCE;
    if (ON_LineCurve::Cast(&curve))
	return curve.PointAt(part.Min()).DistanceTo(joint) < tolerance &&
	    curve.PointAt(part.Max()).DistanceTo(joint) < tolerance;

    const ON_NurbsCurve *nurbs = ON_NurbsCurve::Cast(&curve);
    if (!nurbs || !nurbs->IsValid())
	return false;
    // A single nonempty knot span suffices at the end of a trim.
    for (int i = 0; i <= nurbs->CVCount() - nurbs->Order(); ++i) {
	const int k = i + nurbs->Order() - 2;
	const ON_Interval span(nurbs->Knot(k), nurbs->Knot(k + 1));
	if (!span.IsIncreasing() || !span.Includes(part))
	    continue;
	ON_BezierCurve arc;
	if (!nurbs->ConvertSpanToBezier(i, arc) || !arc.Trim(span.NormalizedParameterAt(part)))
	    return false;
	for (int j = 0; j < arc.CVCount(); ++j) {
	    ON_3dPoint point;
	    if (!(arc.Weight(j) > 0.0) || !arc.GetCV(j, point) ||
		!point.IsValid() || point.DistanceTo(joint) >= tolerance)
		return false;
	}
	return true;
    }
    return false;
}


// On a closed surface the two ends of the domain lift to the same
// point. Changing just an endpoint can pull the adjacent span across
// the entire face. Translate whole trims by periods, then place the
// seam in the unused part of the domain. Only an untrimmed support
// can change charts without also remapping its source loops.
inline bool
boolean_cap_chart(const ON_BrepFace &face,
    std::vector<std::unique_ptr<ON_Curve>> &boundary,
    std::unique_ptr<ON_Brep> &chart)
{
    if (boundary.empty())
	return false;
    const ON_Surface *surface = face.SurfaceOf();
    std::unique_ptr<ON_NurbsSurface> copy;
    for (int dir : {0, 1}) {
	if (!surface->IsClosed(dir) && !surface->IsPeriodic(dir))
	    continue;
	const ON_Interval domain = surface->Domain(dir);
	if (!domain.IsIncreasing())
	    return false;
	const double period = domain.Length();
	double previous = boundary.back()->PointAtEnd()[dir];
	bool moved = false;
	for (auto &curve : boundary) {
	    const double gap = previous - curve->PointAtStart()[dir];
	    if (std::fabs(gap) > 0.5 * period) {
		ON_3dVector shift = ON_3dVector::ZeroVector;
		shift[dir] = std::round(gap / period) * period;
		if (!curve->Translate(shift))
		    return false;
		moved = true;
	    }
	    previous = curve->PointAtEnd()[dir];
	}
	if (!moved)
	    continue;

	ON_BoundingBox box;
	for (const auto &curve : boundary) {
	    const ON_BoundingBox bounds = curve->BoundingBox();
	    if (!bounds.IsValid())
		return false;
	    box.Union(bounds);
	}
	// A winding cycle cannot be represented by a single loop here.
	if (box.Diagonal()[dir] >= period ||
		std::fabs(previous - boundary.front()->PointAtStart()[dir]) > 0.5 * period)
	    return false;
	if (!copy) {
	    const auto *nurbs = ON_NurbsSurface::Cast(surface);
	    if (!nurbs || !face.Brep()->FaceIsSurface(face.m_face_index))
		return false;
	    copy.reset(new ON_NurbsSurface(*nurbs));
	}
	const double start = box.Center()[dir] - 0.5 * period;
	ON_3dVector shift = ON_3dVector::ZeroVector;
	shift[dir] = -std::floor((start - domain.Min()) / period) * period;
	if (!copy->ChangeSurfaceSeam(dir, start + shift[dir]) || !copy->IsValid())
	    return false;
	for (auto &curve : boundary) {
	    if (!ZERO(shift[dir]) && !curve->Translate(shift))
		return false;
	}
    }
    if (copy) {
	chart.reset(new ON_Brep());
	if (!chart->NewFace(*copy))
	    return false;
    }
    return true;
}


// Cropping a rational boundary can leave the section and the trim
// running at different speeds. On an affine chart the surface scale
// used for the UV tolerance bounds the entire span, even between
// samples. Check the full curve loci before dropping a cut.
inline bool
boolean_planar_boundary_span(const ON_Surface &surface, const ON_Curve &section,
    const ON_Curve &boundary, double uv_tolerance)
{
    AffinePlanarSurface chart;
    return affine_planar_surface_mapping(&surface, chart) &&
	brep_curves_coincident(section, boundary, uv_tolerance);
}


// A trim can depart from the section beyond a cluster of point events.
// Certify just the two spans identified by those events, retaining each
// curve's native parameters even when the trim runs in reverse.
inline bool
boolean_planar_boundary_span(const ON_Surface &surface,
    const ON_Curve &section, const ON_Interval &section_span,
    const ON_Curve &boundary, const ON_Interval &boundary_span, double uv_tolerance)
{
    if (!section_span.IsIncreasing() || !boundary_span.IsIncreasing())
	return false;
    std::unique_ptr<ON_Curve> cut(boolean_trim_exact_domain(section, section_span));
    std::unique_ptr<ON_Curve> rim(boolean_trim_exact_domain(boundary, boundary_span));
    return cut && rim && boolean_planar_boundary_span(surface, *cut, *rim, uv_tolerance);
}


// A straight trim can cross several rational patches. Split at the
// native knots so each piece can be composed without fitting. Keep
// each crossed coordinate exactly on its knot, even when the crossing
// is very close to an endpoint or shared by two knot lines.
inline bool
boolean_split_linear_trim(const ON_NurbsSurface &surface, ON_NurbsCurve &uv, size_t max_spans)
{
    const ON_Line line(uv.PointAtStart(), uv.PointAtEnd());
    const ON_Interval domain = uv.Domain();
    std::map<double, ON_3dPoint> points = {{0.0, line.from}, {1.0, line.to}};
    for (int dir : {0, 1}) {
	const ON_Interval axis(line.from[dir], line.to[dir]);
	for (int i = surface.Degree(dir); i < surface.CVCount(dir) - 1; ++i) {
	    const double knot = surface.Knot(dir, i);
	    if (!axis.Includes(knot, true))
		continue;
	    const double fraction = axis.NormalizedParameterAt(knot);
	    if (!(fraction > 0.0 && fraction < 1.0))
		return false;
	    auto it = points.emplace(fraction, line.PointAt(fraction)).first;
	    it->second[dir] = knot;
	    if (points.size() - 1 > max_spans)
		return false;
	}
    }

    if (points.size() == 2)
	return true;
    if (!uv.Create(2, false, 2, static_cast<int>(points.size())))
	return false;
    int index = 0;
    for (const auto &point : points) {
	if (!uv.SetCV(index, point.second) || !uv.SetKnot(index, domain.ParameterAt(point.first)))
	    return false;
	++index;
    }
    return uv.IsValid();
}


// A trim knot may also be a patch boundary. Select a candidate patch
// at the span midpoint, then let boolean_bezier_lift verify containment
// of the whole control polygon. Never extrapolate across a surface knot.
inline std::unique_ptr<ON_NurbsCurve>
boolean_piecewise_trim_lift(const ON_Surface &surface, const ON_Curve &trim,
    int control_budget)
{
    const auto *s = ON_NurbsSurface::Cast(&surface);
    ON_NurbsCurve uv;
    if (!s || trim.GetNurbForm(uv) != 1 || !uv.IsValid() || uv.Dimension() != 2)
	return nullptr;
    const int degree_sum = s->Degree(0) + s->Degree(1);
    if (uv.Degree() < 1 || degree_sum < 2 || control_budget <= degree_sum)
	return nullptr;
    const int max_spans = (control_budget - 1) / degree_sum / uv.Degree();
    if (uv.Degree() == 1 && uv.SpanCount() == 1 && !uv.IsRational() &&
	!boolean_split_linear_trim(*s, uv, max_spans))
	return nullptr;
    const int spans = uv.SpanCount();
    if (spans < 1 || spans > max_spans)
	return nullptr;

    std::unique_ptr<ON_NurbsCurve> model;
    for (int i = 0; i <= uv.CVCount() - uv.Order(); ++i) {
	const int end = i + uv.Degree();
	const ON_Interval domain(uv.Knot(end - 1), uv.Knot(end));
	if (!domain.IsIncreasing())
	    continue;
	ON_BezierCurve arc;
	if (!uv.ConvertSpanToBezier(i, arc))
	    return nullptr;
	ON_NurbsCurve piece(arc);
	if (!piece.SetDomain(domain.Min(), domain.Max()))
	    return nullptr;

	const ON_3dPoint mid = piece.PointAt(domain.Mid());
	int span[2];
	ON_Interval bounds[2];
	for (int d : {0, 1}) {
	    span[d] = ON_NurbsSpanIndex(s->Order(d), s->CVCount(d), s->Knot(d), mid[d], 1, 0);
	    if (span[d] < 0 || span[d] + s->Order(d) > s->CVCount(d))
		return nullptr;
	    const int knot = span[d] + s->Degree(d);
	    bounds[d].Set(s->Knot(d, knot - 1), s->Knot(d, knot));
	}
	ON_BezierSurface local;
	if (!s->ConvertSpanToBezier(span[0], span[1], local))
	    return nullptr;
	ON_NurbsSurface patch(local);
	for (int d : {0, 1}) {
	    if (!patch.SetDomain(d, bounds[d].Min(), bounds[d].Max()))
		return nullptr;
	}
	auto lifted = boolean_bezier_lift(patch, piece);
	if (!lifted)
	    return nullptr;
	if (!model)
	    model = std::move(lifted);
	else if (!model->Append(*lifted))
	    return nullptr;
    }
    if (!model || !model->IsValid() || model->SpanCount() != spans)
	return nullptr;
    return model;
}


// A split at a contact can trace A-B-A on the same face. Check
// both charts and lifts since even a small UV displacement can
// be large on a poorly scaled surface.
inline bool
boolean_retraced_trim(const ON_Surface &surface, const ON_Curve &first,
    const ON_Curve &back)
{
    if (first.SpanCount() != 1 || back.SpanCount() != 1 ||
	(first.Degree() != 1 && back.Degree() != 1))
	return false;
    const bool lines = first.Degree() == 1 && back.Degree() == 1;
    const ON_3dPoint a = first.PointAtStart();
    const ON_3dPoint b = first.PointAtEnd();
    // Allow roundoff from trimming and reversing an interpolated span.
    // Its two endpoint neighborhoods must remain disjoint.
    const double scale = std::max({1.0, a.MaximumCoordinate(), b.MaximumCoordinate()});
    const double roundoff = lines ? 8.0 * ON_EPSILON * scale :
	boolean_uv_roundoff(scale, ON_ZERO_TOLERANCE);
    if (!(a.DistanceTo(b) > std::max(ON_ZERO_TOLERANCE, 2.0 * roundoff)))
	return false;

    const auto same_corner = [&](const ON_3dPoint &p, const ON_3dPoint &q) {
	if (!(p.DistanceTo(q) <= roundoff))
	    return false;
	const ON_3dPoint point = surface.PointAt(p.x, p.y);
	return point.IsValid() &&
	    point.DistanceTo(surface.PointAt(q.x, q.y)) <= ON_ZERO_TOLERANCE;
    };
    if (!same_corner(a, back.PointAtEnd()) || !same_corner(b, back.PointAtStart()))
	return false;
    if (lines)
	return true;

    // A connector may double back along a very short conic. Its
    // endpoints alone cannot distinguish a retrace from a lens.
    // On an affine chart the positive-weight control hull bounds
    // the entire return in both parameter and model space.
    const ON_Curve &curve = first.Degree() == 1 ? back : first;
    AffinePlanarSurface chart;
    ON_NurbsCurve arc;
    if (!affine_planar_surface_mapping(&surface, chart) || curve.GetNurbForm(arc) <= 0 ||
	arc.SpanCount() != 1)
	return false;
    const ON_Line chord(a, b);
    const ON_Line model(surface.PointAt(a.x, a.y), surface.PointAt(b.x, b.y));
    if (!model.IsValid())
	return false;
    for (int i = 0; i < arc.CVCount(); ++i) {
	ON_3dPoint p;
	if (!(arc.Weight(i) > 0.0) || !arc.GetCV(i, p) || !p.IsValid() ||
	    !(chord.MinimumDistanceTo(p) <= roundoff) ||
	    !(model.MinimumDistanceTo(chart.PointAt(ON_2dPoint(p))) <= ON_ZERO_TOLERANCE))
	    return false;
    }
    return true;
}


// Two adjacent uses of an isolated edge cannot bound material on an
// affine plane when their complete straight lifts retrace to coordinate
// roundoff. Keep resolved wedges, curved lenses and periodic seams.
inline bool
boolean_remove_isolated_planar_slit(ON_Brep &brep, int index)
{
    if (index < 0 || index >= brep.m_E.Count())
	return false;
    const ON_BrepEdge &edge = brep.m_E[index];
    if (edge.m_edge_index < 0 || edge.TrimCount() != 2 || edge.IsClosed())
	return false;
    const ON_BrepTrim *first = edge.Trim(0), *back = edge.Trim(1);
    if (!first || !back || first->m_li < 0 || !first->Loop() ||
	first->m_li != back->m_li)
	return false;
    if (brep.NextTrim(first->m_trim_index) != back->m_trim_index)
	std::swap(first, back);
    if (brep.NextTrim(first->m_trim_index) != back->m_trim_index ||
	first->m_bRev3d == back->m_bRev3d || first->m_vi[0] != back->m_vi[1] ||
	first->m_vi[1] != back->m_vi[0] || first->m_vi[0] == first->m_vi[1] ||
	!first->Vertex(1) || first->Vertex(1)->EdgeCount() != 1)
	return false;
    // Leave at least three sides of the planar polygon.
    if (first->Loop()->TrimCount() < 5)
	return false;

    const int before = brep.PrevTrim(first->m_trim_index);
    const int after = brep.NextTrim(back->m_trim_index);
    if (before < 0 || after < 0 || before == after)
	return false;
    const ON_BrepTrim *neighbors[] = {first, back, &brep.m_T[before], &brep.m_T[after]};
    for (const auto *trim : neighbors) {
	ON_NurbsCurve curve;
	if (trim->Degree() != 1 || trim->SpanCount() != 1 || trim->GetNurbForm(curve) != 1 ||
	    curve.Dimension() != 2 || !curve.IsValid())
	    return false;
	for (int i = 0; i < curve.CVCount(); ++i)
	    if (!(curve.Weight(i) > 0.0))
		return false;
    }

    const double roundoff = boolean_coordinate_roundoff_tolerance(edge.BoundingBox());
    AffinePlanarSurface plane;
    if (!affine_planar_surface_mapping(first->SurfaceOf(), plane, roundoff))
	return false;
    const auto point = [&](const ON_3dPoint &uv) { return plane.PointAt(ON_2dPoint(uv)); };
    const ON_3dPoint start = point(first->PointAtStart()), tip = point(first->PointAtEnd());
    const ON_3dPoint previous = point(brep.m_T[before].PointAtEnd());
    const ON_3dPoint next = point(brep.m_T[after].PointAtStart());
    if (!start.IsValid() || !tip.IsValid() || !previous.IsValid() || !next.IsValid() ||
	!(start.DistanceTo(tip) > 2.0 * roundoff) ||
	start.DistanceTo(point(back->PointAtEnd())) > roundoff ||
	tip.DistanceTo(point(back->PointAtStart())) > roundoff ||
	previous.DistanceTo(next) > roundoff)
	return false;

    // MatchTrimEnds changes only the adjacent endpoint controls. Positive
    // weights bound the whole adjustment by the model-space corner shift.
    ON_Brep trial(brep);
    trial.DeleteTrim(trial.m_T[first->m_trim_index], true);
    trial.DeleteTrim(trial.m_T[back->m_trim_index], true);
    if (!trial.MatchTrimEnds(trial.m_T[before], trial.m_T[after]) ||
	!trial.m_C2[trial.m_T[before].m_c2i]->IsValid() ||
	!trial.m_C2[trial.m_T[after].m_c2i]->IsValid() ||
	point(trial.m_T[before].PointAtEnd()).DistanceTo(previous) > roundoff ||
	point(trial.m_T[after].PointAtStart()).DistanceTo(next) > roundoff ||
	!trial.Compact())
	return false;
    brep = trial;
    return true;
}


// The two parameterizations need not agree. Anchor the overlap at
// the shared end of the lifted rim, then check the complete return
// before using the projected parameter to shorten the source trim.
// Both arguments are in model space. The rim is a disposable copy.
inline bool
boolean_rim_remainder(const ON_Curve &cut, ON_NurbsCurve &rim,
    bool cut_first, ON_Interval &remainder)
{
    const ON_3dPoint a = cut.PointAtStart(), b = cut.PointAtEnd();
    if (cut.Degree() != 1 || rim.Degree() != 1 || rim.IsClosed() ||
	!(a.DistanceTo(b) > 2.0 * INTERSECTION_TOL))
	return false;

    const ON_Interval domain = rim.Domain();
    double t = domain.Min();
    if (!ON_NurbsCurve_GetClosestPoint(&t, &rim, cut_first ? a : b) ||
	!domain.Includes(t, true))
	return false;
    const ON_Interval left(domain.Min(), t), right(t, domain.Max());
    const ON_Interval shared = cut_first ? left : right;
    bool reversed = false;
    if (!rim.Trim(shared) || rim.Domain() != shared ||
	!brep_curves_coincident(cut, rim, INTERSECTION_TOL, &reversed) || !reversed)
	return false;
    remainder = cut_first ? right : left;
    return true;
}


// Clipping two independent fits of a common rim can leave alternating
// intervals inside and outside the face. Anchor the comparison at the
// original edge vertices and include any overhang in the candidate.
// The caller must still compare the complete curves on both sides.
inline bool
boolean_rim_candidate(const ON_Curve &model, const ON_Curve &edge,
    const std::vector<ON_Interval> &cuts, ON_NurbsCurve &piece)
{
    if ((edge.SpanCount() < 2 && edge.Degree() == 1) ||
	edge.PointAtStart().DistanceTo(edge.PointAtEnd()) <= 2.0 * INTERSECTION_TOL)
	return false;
    const ON_BoundingBox bounds = model.BoundingBox();
    if (!bounds.IsValid() || bounds.MinimumDistanceTo(edge.PointAtStart()) > INTERSECTION_TOL ||
	bounds.MinimumDistanceTo(edge.PointAtEnd()) > INTERSECTION_TOL ||
	model.GetNurbForm(piece) != 1 || !piece.IsValid())
	return false;
    ON_Interval span;
    for (int end : {0, 1}) {
	const ON_3dPoint p = end ? edge.PointAtEnd() : edge.PointAtStart();
	span[end] = piece.Domain().Min();
	if (!ON_NurbsCurve_GetClosestPoint(&span[end], &piece, p) ||
	    !piece.Domain().Includes(span[end]) ||
	    !(piece.PointAt(span[end]).DistanceTo(p) <= INTERSECTION_TOL))
	    return false;
    }
    span.MakeIncreasing();
    for (const auto &cut : cuts) {
	if (!cut.IsIncreasing() || !span.Union(cut))
	    return false;
    }
    return span.IsIncreasing() && piece.Trim(span) && piece.Domain() == span && piece.IsValid();
}


// The model section can cover only part of a longer edge. Project
// its ends onto that edge to propose the matching restriction. Require
// agreement of the full rational curves at coordinate precision.
inline bool
boolean_rim_contains_arc(const ON_Curve &edge, const ON_NurbsCurve &arc, double limit)
{
    ON_NurbsCurve piece;
    if (edge.Degree() != arc.Degree() || !boolean_rim_candidate(edge, arc, {}, piece))
	return false;
    if (arc.PointAtStart().DistanceTo(piece.PointAtStart()) > limit && !piece.Reverse())
	return false;
    return piece.SetDomain(arc.Domain().Min(), arc.Domain().Max()) &&
	coincident_nurbs_interval(arc, piece, limit);
}


// A polygonal section can run along both sides of a narrow
// face within the comparison tolerance. Identify a single edge
// before considering what surface lies on its other side.
template <typename Matches>
inline const ON_BrepTrim *
boolean_polygonal_rim(const ON_BrepLoop &loop, const ON_Curve &model,
    double limit, Matches matches)
{
    if (model.Degree() != 1 || model.SpanCount() < 2)
	return nullptr;
    const ON_3dPoint start = model.PointAtStart(), end = model.PointAtEnd();
    if (start.DistanceTo(end) <= 2.0 * limit)
	return nullptr;

    const ON_BrepTrim *found = nullptr;
    for (int i = 0; i < loop.TrimCount(); ++i) {
	const ON_BrepTrim *trim = loop.Trim(i);
	const ON_BrepEdge *edge = trim ? trim->Edge() : nullptr;
	if (!edge)
	    continue;
	const ON_BoundingBox bounds = edge->BoundingBox();
	if (bounds.MinimumDistanceTo(start) > limit || bounds.MinimumDistanceTo(end) > limit)
	    continue;
	if (!matches(*edge))
	    continue;
	if (found || edge->SpanCount() < 2)
	    return nullptr;
	found = trim;
    }
    return found;
}


// Both ends must identify unique vertices before choosing a path
// around the rim. A nearby second vertex makes that choice ambiguous.
inline bool
boolean_rim_vertices(const ON_BrepLoop &loop, const ON_Curve &model,
    double tolerance, int &first, int &last)
{
    const ON_3dPoint ends[] = {model.PointAtStart(), model.PointAtEnd()};
    if (ends[0].DistanceTo(ends[1]) <= 2.0 * tolerance)
	return false;

    first = last = -1;
    for (int i = 0; i < loop.TrimCount(); ++i) {
	const ON_BrepTrim *trim = loop.Trim(i);
	const ON_BrepVertex *vertex = trim ? trim->Vertex(0) : nullptr;
	if (!vertex)
	    return false;
	for (int end : {0, 1}) {
	    if (vertex->Point().DistanceTo(ends[end]) > tolerance)
		continue;
	    int &index = end ? last : first;
	    if (index != -1)
		return false;
	    index = i;
	}
    }
    return first >= 0 && last >= 0 && first != last;
}


// A previous cut can divide a shared rim. Compare the complete path
// through the edge that generated the fragmented events.
template <typename Accept>
inline bool
boolean_divided_rim(const ON_BrepLoop &loop, int anchor, const ON_Curve &model,
    double tolerance, double roundoff, Accept accept)
{
    const int count = loop.TrimCount();
    int first, last;
    if (anchor < 0 || anchor >= count || model.Degree() != 1 ||
	!boolean_rim_vertices(loop, model, tolerance, first, last))
	return false;

    // Either orientation of the intersection is possible. Follow
    // the loop in trim order, including a run across its seam.
    const auto offset = [count](int i, int start) { return (i + count - start) % count; };
    if (offset(anchor, first) >= offset(last, first))
	std::swap(first, last);
    if (offset(last, first) < 2)
	return false;
    ON_Polyline rim;
    for (int i = first; i != last; i = (i + 1) % count) {
	const ON_BrepTrim &trim = *loop.Trim(i);
	const ON_BrepEdge *edge = trim.Edge();
	ON_NurbsCurve curve;
	ON_Polyline points;
	if (!edge || edge->Degree() != 1 || !accept(i) ||
	    trim.m_vi[1] != loop.Trim((i + 1) % count)->m_vi[0] ||
	    !edge->GetNurbForm(curve) || curve.IsPolyline(&points) < 2)
	    return false;
	if (trim.m_bRev3d)
	    points.Reverse();
	if (rim.Count() && rim.Last()->DistanceTo(points[0]) > roundoff)
	    return false;
	for (int j = rim.Count() ? 1 : 0; j < points.Count(); ++j)
	    rim.Append(points[j]);
    }
    return brep_curves_coincident(model, ON_PolylineCurve(rim), tolerance);
}


// Walk from the end with a unique continuation. Two openings may
// touch at the destination. No choice is needed there, but the
// remaining incident edges must still be pairable.
template <typename Visit, typename Accept>
inline bool
boolean_boundary_chain(const ON_Brep &brep, const ON_BrepEdge &reference, Visit visit, Accept accept)
{
    const auto degree = [&](int index, int previous, int &next) {
	if (index < 0 || index >= brep.m_V.Count())
	    return 0;
	const ON_BrepVertex &vertex = brep.m_V[index];
	int count = 0;
	bool incident = false;
	for (int i = 0; i < vertex.EdgeCount(); ++i) {
	    const int ei = vertex.m_ei[i];
	    if (ei < 0 || ei >= brep.m_E.Count())
		return 0;
	    if (brep.m_E[ei].TrimCount() != 1 || !accept(brep.m_E[ei]))
		continue;
	    ++count;
	    if (ei == previous)
		incident = true;
	    else
		next = ei;
	}
	return incident ? count : 0;
    };

    int current = reference.m_vi[0], stop = reference.m_vi[1];
    int next = -1;
    const int start_degree = degree(current, reference.m_edge_index, next);
    if (start_degree != 2) {
	if (start_degree < 2 || start_degree % 2)
	    return false;
	std::swap(current, stop);
	if (degree(current, reference.m_edge_index, next) != 2)
	    return false;
    }
    for (int count = 1; count < brep.m_E.Count(); ++count) {
	if (next < 0 || next == reference.m_edge_index || !visit(next))
	    return false;
	const ON_BrepEdge &edge = brep.m_E[next];
	current = edge.m_vi[edge.m_vi[0] == current ? 1 : 0];
	if (current == stop) {
	    const int end_degree = degree(stop, reference.m_edge_index, next);
	    return count >= 2 && end_degree >= 2 && end_degree % 2 == 0;
	}
	if (degree(current, edge.m_edge_index, next) != 2)
	    return false;
    }
    return false;
}


template <typename Visit>
inline bool
boolean_boundary_chain(const ON_Brep &brep, const ON_BrepEdge &reference, Visit visit)
{
    return boolean_boundary_chain(brep, reference, visit, [](const ON_BrepEdge &) { return true; });
}


// A trim clipped just beyond a knot can have several samples that
// lift to the same model point. A zero-length segment invalidates the
// whole polyline. Keep both exact endpoints and their parameters,
// even when a run of indistinguishable samples reaches the last one.
// Use the polyline validator's coincidence test; a diagonal step can
// exceed the distance tolerance while each coordinate stays inside it.
inline ON_PolylineCurve *
boolean_lifted_trim_polyline(ON_3dPointArray &points, ON_SimpleArray<double> &parameters)
{
    const int last = points.Count() - 1;
    if (last < 1 || points.Count() != parameters.Count())
	return nullptr;

    int kept = 0;
    for (int i = 1; i < last; ++i) {
	if (points[kept].IsCoincident(points[i]))
	    continue;
	++kept;
	points[kept] = points[i];
	parameters[kept] = parameters[i];
    }
    while (kept && points[kept].IsCoincident(points[last]))
	--kept;
    points[kept + 1] = points[last];
    parameters[kept + 1] = parameters[last];
    points.SetCount(kept + 2);
    parameters.SetCount(kept + 2);

    std::unique_ptr<ON_PolylineCurve> curve(new ON_PolylineCurve(points, parameters));
    return curve->IsValid() ? curve.release() : nullptr;
}


// Closing a UV loop can move a single end control. Require the original
// knot vector, weights and all other controls, including an interior
// control that distinguishes this trim from a line joining two corners.
inline bool
boolean_adjusted_trim_end(const ON_Surface &surface, const ON_Curve &source,
    const ON_Curve &trim, double tolerance)
{
    if (source.Domain() != trim.Domain() || source.Degree() < 2)
	return false;
    const bool same_start = source.PointAtStart() == trim.PointAtStart();
    if (same_start == (source.PointAtEnd() == trim.PointAtEnd()))
	return false;
    ON_NurbsCurve original, restored;
    if (source.GetNurbForm(original) != 1 || trim.GetNurbForm(restored) != 1 ||
	!original.IsClamped() || !restored.IsClamped() ||
	original.CVCount() != restored.CVCount())
	return false;

    const int index = same_start ? original.CVCount() - 1 : 0;
    ON_4dPoint control;
    if (!original.GetCV(index, control) || !EQUAL(control.w, restored.Weight(index)) ||
	!restored.SetCV(index, control) || !original.IsDuplicate(restored, false, 0.0))
	return false;

    const double t = source.Domain()[same_start ? 1 : 0];
    const ON_3dPoint a = source.PointAt(t), b = trim.PointAt(t);
    const ON_3dPoint p = surface.PointAt(a.x, a.y), q = surface.PointAt(b.x, b.y);
    return p.IsValid() && q.IsValid() && p.DistanceTo(q) <= tolerance;
}


// A previous intersection may encode a straight side as a higher-degree
// trim. On an affine plane the lifted controls bound the entire span.
// Require forward progress so a folded trim cannot supply one contact.
inline bool
boolean_strip_side(const ON_BrepTrim &trim, const AffinePlanarSurface &map,
    const ON_Line &line, double tolerance, double &deviation)
{
    deviation = 0.0;
    if (trim.Degree() == 1)
	return true;

    ON_NurbsCurve span;
    if (trim.GetNurbForm(span) != 1 || !span.IsClamped() ||
	span.CVCount() != span.Order() || !(span.Weight(0) > 0.0) ||
	!(span.Weight(span.CVCount() - 1) > 0.0))
	return false;
    double previous = 0.0;
    for (int i = 1; i < span.CVCount() - 1; ++i) {
	ON_3dPoint uv;
	if (!(span.Weight(i) > 0.0) || !span.GetCV(i, uv) || !uv.IsValid())
	    return false;
	const auto p = map.PointAt(ON_2dPoint(uv));
	double t;
	if (!line.ClosestPointTo(p, &t) || !(t > previous && t < 1.0))
	    return false;
	deviation = std::max(deviation, line.PointAt(t).DistanceTo(p));
	if (deviation > tolerance)
	    return false;
	previous = t;
    }
    return true;
}


// A short cut through a strip and a contact near a corner can have
// the same length. Require two distinct sides of one face, each
// crossed in its interior and clear of the opposite hit.
inline bool
boolean_crosses_strip(const ON_BrepFace &face, const ON_Line &section, double tolerance)
{
    const ON_BrepLoop *rim = face.OuterLoop();
    AffinePlanarSurface map;
    if (!rim || rim->TrimCount() < 3 || !affine_planar_surface_mapping(face.SurfaceOf(), map))
	return false;
    int sides[2] = {-1, -1};
    ON_Line contacts[2];
    for (int i = 0; i < rim->TrimCount(); ++i) {
	const ON_BrepTrim &trim = *rim->Trim(i);
	if (trim.SpanCount() != 1)
	    continue;
	const ON_Line line(boolean_lifted_trim_endpoint(trim, false),
	    boolean_lifted_trim_endpoint(trim, true));
	double deviation;
	if (!boolean_strip_side(trim, map, line, tolerance, deviation))
	    continue;
	// Account for the chord error in both the contact test and
	// the clearance required at the other end of the cut.
	for (int end : {0, 1}) {
	    const ON_3dPoint point = section.PointAt(end);
	    double t;
	    if (!line.ClosestPointTo(point, &t) || !(t > 0.0 && t < 1.0) ||
		line.PointAt(t).DistanceTo(point) + deviation > tolerance ||
		std::min(point.DistanceTo(line.from), point.DistanceTo(line.to)) <= tolerance)
		continue;
	    if (sides[end] >= 0 || line.DistanceTo(section.PointAt(1 - end)) <= tolerance + deviation)
		return false;
	    sides[end] = i;
	    contacts[end] = line;
	}
    }
    const int separation = std::abs(sides[0] - sides[1]);
    if (sides[0] < 0 || sides[1] < 0 || !separation)
	return false;
    if (separation > 1 && separation < rim->TrimCount() - 1)
	return true;

    // The sides of a taper can share a distant vertex. At a section
    // through its narrow end each contact projects into the opposite
    // side, clear of both corners even at the unrefined tolerance.
    for (int end : {0, 1}) {
	const auto &line = contacts[end];
	const auto other = section.PointAt(1 - end);
	double t;
	if (!line.ClosestPointTo(other, &t) || !(t > 0.0 && t < 1.0) ||
	    std::min(line.from.DistanceTo(other), line.to.DistanceTo(other)) <= INTERSECTION_TOL)
	    return false;
    }
    return true;
}


struct BooleanInputSpan {
    ON_Interval interval;
    bool cut_start;
    bool cut_end;
};


// Split the directed uses of one input edge at every change of
// ownership. A singly covered interval next to a double-covered
// interval only identifies a missed cut when a new section ends
// there. Independently parameterized input trims can disagree at
// an inherited corner even when there was no cut on that edge.
inline bool
boolean_partial_input_coverage(const std::vector<BooleanInputSpan> &uses)
{
    if (uses.size() < 2)
	return false;
    struct Change {
	int delta[2] = {};
	bool cut = false;
    };
    std::map<double, Change> changes;
    for (const auto &use : uses) {
	const auto &span = use.interval;
	if (!span.IsValid() || span.Max() - span.Min() <= BOOLEAN_SPAN_ROUNDOFF)
	    return false;
	const int side = span.IsDecreasing();
	++changes[span.Min()].delta[side];
	--changes[span.Max()].delta[side];
	if (use.cut_start)
	    changes[span[0]].cut = true;
	if (use.cut_end)
	    changes[span[1]].cut = true;
    }

    int active[2] = {};
    bool transition = false;
    int previous = 0;
    for (auto it = changes.begin(); it != changes.end();) {
	const double start = it->first;
	bool cut = false;
	do {
	    for (int side : {0, 1})
		active[side] += it->second.delta[side];
	    cut = cut || it->second.cut;
	    ++it;
	} while (it != changes.end() && it->first - start <= BOOLEAN_SPAN_ROUNDOFF);
	// A third use or two sheets going the same way is ambiguous.
	if (active[0] > 1 || active[1] > 1)
	    return false;
	const int count = active[0] + active[1];
	if (cut && previous && count && previous != count)
	    transition = true;
	previous = count;
    }
    return transition;
}


struct BooleanSourceEdgeUse {
    int m_edge_index = -1;
    int m_trim_index = -1;
    double m_source_start = ON_UNSET_VALUE;
    double m_source_end = ON_UNSET_VALUE;

    double Low() const { return std::min(m_source_start, m_source_end); }
    double High() const { return std::max(m_source_start, m_source_end); }
    int LowVertex(const ON_Brep &brep) const
    {
	return brep.m_E[m_edge_index].m_vi[m_source_start > m_source_end];
    }
    int HighVertex(const ON_Brep &brep) const
    {
	return brep.m_E[m_edge_index].m_vi[m_source_start < m_source_end];
    }
};


// Only infer an interval when its two vertices identify a unique
// new section. The caller must still verify the entire lifted
// partition against the opposite use of the operand edge.
inline const ON_BrepEdge *
boolean_unique_section(const ON_Brep &brep, int start, int end)
{
    const auto *vertex = brep.Vertex(start);
    if (start == end || !vertex || !brep.Vertex(end))
	return nullptr;

    const ON_BrepEdge *section = nullptr;
    for (int i = 0; i < vertex->m_ei.Count(); ++i) {
	const auto *edge = brep.Edge(vertex->m_ei[i]);
	if (!edge || edge->TrimCount() != 1 || edge->m_vi[edge->m_vi[0] == start] != end)
	    continue;
	if (section)
	    return nullptr;
	section = edge;
    }
    if (!section)
	return nullptr;
    const auto origin = brep_boolean_trim_origin(*section->Trim(0));
    return origin.section && !origin.input_edge && !origin.trace_only ? section : nullptr;
}


inline bool
boolean_section_between(const ON_Brep &brep, int start, int end,
    double low, double high, BooleanSourceEdgeUse &piece)
{
    if (!(low + BOOLEAN_SPAN_ROUNDOFF < high))
	return false;
    const auto *section = boolean_unique_section(brep, start, end);
    if (!section)
	return false;

    piece = {section->m_edge_index, section->m_ti[0], low, high};
    if (section->m_vi[0] != start)
	std::swap(piece.m_source_start, piece.m_source_end);
    return true;
}


inline bool
boolean_partition_section(const ON_Brep &brep, const BooleanSourceEdgeUse &whole,
    const BooleanSourceEdgeUse &left, const BooleanSourceEdgeUse &right,
    BooleanSourceEdgeUse &middle)
{
    return fabs(whole.Low() - left.Low()) <= BOOLEAN_SPAN_ROUNDOFF &&
	fabs(whole.High() - right.High()) <= BOOLEAN_SPAN_ROUNDOFF &&
	boolean_section_between(brep, left.HighVertex(brep), right.LowVertex(brep),
	    left.High(), right.Low(), middle);
}


// A cut reaching an end leaves just one retained interval. Require
// agreement at the uncut end before using the other two vertices.
inline bool
boolean_partition_remainder(const ON_Brep &brep, const BooleanSourceEdgeUse &whole,
    const BooleanSourceEdgeUse &part, double tolerance, BooleanSourceEdgeUse &remainder)
{
    const auto same_end = [&](int a, int b) {
	return a == b || brep.m_V[a].Point().DistanceTo(brep.m_V[b].Point()) <= tolerance;
    };
    if (fabs(whole.Low() - part.Low()) <= BOOLEAN_SPAN_ROUNDOFF)
	return same_end(whole.LowVertex(brep), part.LowVertex(brep)) &&
	    boolean_section_between(brep, part.HighVertex(brep), whole.HighVertex(brep),
		part.High(), whole.High(), remainder);
    return fabs(whole.High() - part.High()) <= BOOLEAN_SPAN_ROUNDOFF &&
	same_end(whole.HighVertex(brep), part.HighVertex(brep)) &&
	boolean_section_between(brep, whole.LowVertex(brep), part.LowVertex(brep),
	    whole.Low(), part.Low(), remainder);
}


inline bool
boolean_partition_common_end(const ON_BrepTrim &whole, const ON_BrepTrim &piece, int &i, int &j)
{
    const auto a = brep_boolean_trim_origin(whole);
    const auto b = brep_boolean_trim_origin(piece);
    if (!a.source || a.source != b.source || a.trace_only || b.trace_only ||
	!whole.Edge() || !piece.Edge())
	return false;

    for (i = 0; i < 2; ++i) {
	for (j = 0; j < 2; ++j) {
	    if (whole.m_vi[i] < 0 || whole.m_vi[i] != piece.m_vi[j] ||
		!EQUAL(a.span[i], b.span[j]) || !a.span.Includes(b.span[1 - j], true))
		continue;
	    return true;
	}
    }
    return false;
}


// A clipping operation can retain the ends of an edge on one face
// and replace its middle on the other. The model curves at a retained
// corner may differ even when the reference edge hits its vertex
// exactly. Measure that residual only for a proven common endpoint.
inline double
boolean_partition_end_gap(const ON_BrepTrim &whole, const ON_BrepTrim &piece)
{
    int i, j;
    if (!boolean_partition_common_end(whole, piece, i, j))
	return 0.0;
    const ON_3dPoint p = boolean_trim_edge_endpoint(whole, *whole.Edge(), i);
    const ON_3dPoint q = boolean_trim_edge_endpoint(piece, *piece.Edge(), j);
    const double roundoff = boolean_coordinate_roundoff_tolerance(whole.Edge()->BoundingBox());
    const double gap = p.DistanceTo(q);
    if (p.IsValid() && q.IsValid() && gap > roundoff && gap <= INTERSECTION_TOL &&
	whole.Edge()->IsLinear(roundoff) && piece.Edge()->IsLinear(roundoff))
	return std::min(INTERSECTION_TOL, gap + roundoff);
    return 0.0;
}


// A single input vertex can have two distinct lifts. Only inherit
// their separation if the reference edge still ends on one lift and
// the shared vertex of the proposed partition is on the other.
inline bool
boolean_partition_corner(const ON_BrepTrim &source, bool last,
    const ON_3dPoint &endpoint, const ON_3dPoint &vertex, double roundoff)
{
    const ON_BrepEdge *edge = source.Edge();
    if (!edge || edge->TrimCount() != 2 || edge->IsClosed())
	return false;
    const ON_BrepTrim *mate = edge->Trim(edge->Trim(0) == &source ? 1 : 0);
    if (!mate || mate->FaceIndexOf() == source.FaceIndexOf())
	return false;
    const bool other_end = (last != source.m_bRev3d) != mate->m_bRev3d;
    const ON_3dPoint a = boolean_lifted_trim_endpoint(source, last);
    const ON_3dPoint b = boolean_lifted_trim_endpoint(*mate, other_end);
    return a.IsValid() && b.IsValid() && endpoint.DistanceTo(a) <= roundoff &&
	vertex.DistanceTo(b) <= roundoff && a.DistanceTo(b) <= BN_TOL_DIST;
}


// At a partition vertex other incident edges can follow a different
// lift. Require both arms of this corner to meet at the model vertex
// and an independent face to locate the same point there.
inline bool
boolean_supported_trim_corner(const ON_BrepTrim &incoming,
    const ON_BrepTrim &outgoing, double roundoff)
{
    const ON_BrepVertex *vertex = incoming.Vertex(1);
    if (!vertex || outgoing.Vertex(0) != vertex || incoming.FaceIndexOf() != outgoing.FaceIndexOf() ||
	!incoming.Edge() || !outgoing.Edge() || incoming.Edge() == outgoing.Edge())
	return false;

    const ON_3dPoint point = vertex->Point();
    const ON_3dPoint lifted = boolean_lifted_trim_endpoint(incoming, true);
    const double gap = lifted.DistanceTo(point);
    if (!point.IsValid() || !lifted.IsValid() || gap > BN_TOL_DIST || gap > vertex->m_tolerance ||
	lifted.DistanceTo(boolean_lifted_trim_endpoint(outgoing, false)) > roundoff ||
	boolean_trim_edge_endpoint(incoming, *incoming.Edge(), true).DistanceTo(point) > roundoff ||
	boolean_trim_edge_endpoint(outgoing, *outgoing.Edge(), false).DistanceTo(point) > roundoff)
	return false;
    return boolean_partition_corner(incoming, true, lifted, point, roundoff) ||
	boolean_partition_corner(outgoing, false, lifted, point, roundoff);
}


// A coplanar union can move a whole side to a different parameter
// chart. On two affine planes the directed model endpoints bound the
// full straight span even when neither UV coordinate was preserved.
inline bool
boolean_mapped_planar_side(const ON_Surface &surface, const ON_Curve &curve,
    const ON_BrepTrim &source, double roundoff)
{
    AffinePlanarSurface chart;
    if (curve.Degree() != 1 || curve.SpanCount() != 1 ||
	source.Degree() != 1 || source.SpanCount() != 1 ||
	!affine_planar_surface_mapping(&surface, chart, roundoff) ||
	!affine_planar_surface_mapping(source.SurfaceOf(), chart, roundoff))
	return false;

    for (bool last : {false, true}) {
	const ON_3dPoint uv = curve.PointAt(curve.Domain()[last]);
	const ON_3dPoint p = surface.PointAt(uv.x, uv.y);
	const ON_3dPoint q = boolean_lifted_trim_endpoint(source, last);
	if (!p.IsValid() || !q.IsValid() || !(p.DistanceTo(q) <= roundoff))
	    return false;
    }
    return true;
}


// A linear trim on an affine plane lifts to the segment between
// its ends. Equal displacements then describe a translated side.
// On a curved or nonlinear chart the interior can bow away.
inline bool
boolean_translated_trim(const ON_BrepTrim &trim, const ON_BrepEdge &edge)
{
    if (trim.Degree() != 1 || trim.SpanCount() != 1)
	return false;
    const double roundoff = boolean_coordinate_roundoff_tolerance(edge.BoundingBox());
    const auto shift = [&](int end) {
	return boolean_lifted_trim_endpoint(trim, end) - boolean_trim_edge_endpoint(trim, edge, end);
    };
    AffinePlanarSurface chart;
    return (shift(0) - shift(1)).Length() <= roundoff &&
	affine_planar_surface_mapping(trim.SurfaceOf(), chart, roundoff);
}


// IsValid accepts the tolerances recorded by the builder.  Measure the
// physical gap independently on valid solids, including reversed trims.
inline double
boolean_maximum_trim_gap(const ON_Brep &solid, bool *offset_side = nullptr,
    double side_limit = INTERSECTION_TOL)
{
    double worst = 0.0;
    if (offset_side)
	*offset_side = false;
    for (int i = 0; i < solid.m_T.Count(); ++i) {
	const ON_BrepTrim &trim = solid.m_T[i];
	const ON_BrepEdge *edge = trim.Edge();
	if (!edge)
	    continue; // Singular trims have no corresponding model edge.
	double gap[2];
	for (int end = 0; end < 2; ++end) {
	    gap[end] = boolean_trim_endpoint_gap(trim, *edge, end);
	    worst = std::max(worst, gap[end]);
	}
	// A displaced corner alone can result from fitting. A straight
	// edge missing the same trim at both vertices can instead be a
	// seam stitched to a separate, nearly parallel cut.
	const double common = std::min(gap[0], gap[1]);
	if (offset_side && !*offset_side && common > side_limit &&
	    edge->m_vi[0] != edge->m_vi[1] && edge->Degree() == 1 && edge->SpanCount() == 1 &&
	    (common > INTERSECTION_TOL || boolean_translated_trim(trim, *edge)))
	    *offset_side = true;
    }
    return worst;
}


// A large gap inherited from an earlier operation may set the maximum
// for both solids. Count a local improvement only if every remaining
// displacement was already present at the same two points. Matching
// each occurrence once prevents a new gap from hiding behind an old one.
inline bool
boolean_reduces_trim_gaps(const ON_Brep &solid, const ON_Brep &candidate,
    double roundoff, double tolerance)
{
    auto before = boolean_trim_gaps(solid, nullptr, tolerance);
    const auto after = boolean_trim_gaps(candidate, nullptr, tolerance);
    if (after.size() >= before.size())
	return false;
    for (const auto &gap : after) {
	if (!boolean_take_trim_gap(before, gap, roundoff))
	    return false;
    }
    return true;
}


// Changing ownership can resolve a fold without changing a remote
// displacement. Do not restore a gap removed by the first evaluation
// or keep one introduced by both orders of the same operation.
inline bool
boolean_inherited_trim_gaps(const ON_Brep &first, const ON_Brep &second,
    const ON_Brep &original, const ON_Brep &candidate, double roundoff, double tolerance)
{
    auto input = boolean_trim_gaps(first, &second, tolerance);
    auto initial = boolean_trim_gaps(original, nullptr, tolerance);
    for (const auto &gap : boolean_trim_gaps(candidate, nullptr, tolerance)) {
	if (!boolean_take_trim_gap(input, gap, roundoff) ||
	    !boolean_take_trim_gap(initial, gap, roundoff))
	    return false;
    }
    return true;
}


// The same polyline is queried at every sample. A previous
// closest point gives an upper bound even when the next sample crosses a
// seam or jumps to a different branch. Keep the exact segment projection.
class BooleanPolylineIndex {
    const ON_Polyline &m_points;
    ON_RTree m_tree;
    ON_SimpleArray<int> m_segments;
    ON_3dPoint m_hint = ON_3dPoint::UnsetPoint;
    double m_scale = 1.0;

public:
    explicit BooleanPolylineIndex(const ON_Polyline &points) : m_points(points)
    {
	if (points.Count() < 2 || !points[0].IsValid())
	    return;
	m_scale = std::max(m_scale, points[0].MaximumCoordinate());
	for (int i = 1; i < points.Count(); ++i) {
	    if (!points[i].IsValid() ||
		!std::isfinite((points[i] - points[i - 1]).LengthSquared()))
		return;
	    m_scale = std::max(m_scale, points[i].MaximumCoordinate());
	    // A tree with a single leaf node cannot prune any subtrees.
	    if (points.Count() - 1 <= ON_RTree_MAX_NODE_COUNT) {
		m_segments.Append(i);
		continue;
	    }
	    ON_BoundingBox box(points[i - 1], points[i - 1]);
	    box.Set(points[i], true);
	    if (!m_tree.Insert(box.m_min, box.m_max, i))
		return;
	}
	m_hint = points[0];
    }

private:
    bool FindSegments(const ON_3dPoint &point)
    {
	if (!m_hint.IsValid() || !point.IsValid())
	    return false;
	if (m_points.Count() - 1 > ON_RTree_MAX_NODE_COUNT) {
	    // Expand only the search box for roundoff. Preserve the first
	    // segment in curve order when several points tie for closest.
	    const double pad = ON_SQRT_EPSILON * std::max(m_scale, point.MaximumCoordinate());
	    const double radius = point.DistanceTo(m_hint) + pad;
	    const ON_3dVector half(radius, radius, radius);
	    m_segments.SetCount(0);
	    if (!std::isfinite(radius) ||
		!m_tree.Search(point - half, point + half, m_segments) || !m_segments.Count())
		return false;
	    std::sort(m_segments.Array(), m_segments.Array() + m_segments.Count());
	}
	return true;
    }

public:
    bool ClosestChord(NurbsCurveBrackets::Nearest &nearest)
    {
	if (!FindSegments(nearest.target))
	    return false;
	for (int j = 0; j < m_segments.Count(); ++j)
	    nearest.Consider(m_points, m_segments[j]);
	if (!nearest.end)
	    return false;
	// Only a point on the sampled polyline bounds the next
	// chord search. The refined point may be off that polyline.
	m_hint = nearest.point;
	return true;
    }

    bool ClosestPoint(const ON_3dPoint &point, ON_3dPoint &closest)
    {
	if (!FindSegments(point))
	    return false;
	double best = std::numeric_limits<double>::max();
	closest = ON_3dPoint::UnsetPoint;
	for (int j = 0; j < m_segments.Count(); ++j) {
	    const int i = m_segments[j];
	    const ON_3dPoint &start = m_points[i - 1];
	    const ON_3dVector segment = m_points[i] - start;
	    const double length_squared = segment * segment;
	    const double fraction = length_squared > 0.0 ?
		std::clamp(((point - start) * segment) / length_squared, 0.0, 1.0) : 0.0;
	    const ON_3dPoint candidate = start + fraction * segment;
	    const ON_3dVector separation = point - candidate;
	    const double distance_squared = separation * separation;
	    if (!candidate.IsValid() || !std::isfinite(distance_squared))
		return false;
	    if (distance_squared < best) {
		best = distance_squared;
		closest = candidate;
	    }
	}
	m_hint = closest;
	return closest.IsValid();
    }
};


// Keep all original polyline segments, even on unevenly spaced
// intersections. For a higher degree curve index only the chords
// used to select the bracket for continuous refinement.
class BooleanCurveProjection {
    const ON_Curve &m_curve;
    ON_NurbsCurve m_nurbs;
    std::unique_ptr<ON_Polyline> m_points;
    std::unique_ptr<NurbsCurveBrackets> m_brackets;
    std::unique_ptr<BooleanPolylineIndex> m_segments;
    bool m_valid;

public:
    // The bracket table borrows the NURBS member of this object.
    BooleanCurveProjection(BooleanCurveProjection &&) = delete;

    explicit BooleanCurveProjection(const ON_Curve &curve) : m_curve(curve)
    {
	if (const auto *polyline = ON_PolylineCurve::Cast(&curve)) {
	    m_valid = polyline->IsValid();
	    if (m_valid)
		m_segments.reset(new BooleanPolylineIndex(polyline->m_pline));
	} else {
	    m_valid = curve.GetNurbForm(m_nurbs) > 0 && m_nurbs.IsValid();
	    // Convert the edge itself so trimmed and reversed proxies
	    // contribute only the segments in their own domain.
	    if (m_valid && m_nurbs.Degree() == 1) {
		m_points.reset(new ON_Polyline);
		if (m_nurbs.IsPolyline(m_points.get()) >= 2)
		    m_segments.reset(new BooleanPolylineIndex(*m_points));
	    } else if (m_valid) {
		m_brackets.reset(new NurbsCurveBrackets(m_nurbs, m_nurbs.Domain()));
		m_segments.reset(new BooleanPolylineIndex(m_brackets->Points()));
	    }
	}
    }

    bool IsValid() const { return m_valid; }
    const ON_Curve &Curve() const { return m_curve; }

    bool ClosestPoint(const ON_3dPoint &point, ON_3dPoint &closest)
    {
	if (!m_valid)
	    return false;
	if (m_segments && !m_brackets)
	    return m_segments->ClosestPoint(point, closest);
	double parameter;
	NurbsCurveBrackets::Nearest nearest(point);
	if (m_brackets && m_segments->ClosestChord(nearest)) {
	    if (!m_brackets->Refine(nearest, parameter))
		return false;
	} else if (!ON_NurbsCurve_GetClosestPoint(&parameter, &m_nurbs, point)) {
	    return false;
	}
	closest = m_nurbs.PointAt(parameter);
	return closest.IsValid();
    }
};


// Refine a transverse edge/surface crossing locally. Two endpoints near
// the same edge can represent distinct crossings. Each must converge
// independently to the same root before the sections can share it.
inline bool
boolean_edge_crossing(const ON_Curve &edge, const ON_Surface &surface,
    double &t, ON_3dPoint &uv, double roundoff)
{
    const int max_steps = 8; // Seeds are already within intersection tolerance.
    for (int i = 0; i < max_steps; ++i) {
	ON_3dPoint a, b;
	ON_3dVector tangent, du, dv;
	if (!std::isfinite(t) || !uv.IsValid() || !edge.Domain().Includes(t) ||
	    !surface.Domain(0).Includes(uv.x) || !surface.Domain(1).Includes(uv.y) ||
	    !edge.Ev1Der(t, a, tangent) || !surface.Ev1Der(uv.x, uv.y, b, du, dv))
	    return false;
	const ON_3dVector delta = b - a;
	const double x[] = {tangent.x, -du.x, -dv.x};
	const double y[] = {tangent.y, -du.y, -dv.y};
	const double z[] = {tangent.z, -du.z, -dv.z};
	double dt, u, v, ratio;
	if (ON_Solve3x3(x, y, z, delta.x, delta.y, delta.z, &dt, &u, &v, &ratio) != 3 ||
	    !(ratio > ON_SQRT_EPSILON))
	    return false;
	if (delta.Length() <= roundoff && fabs(dt) * tangent.Length() <= roundoff)
	    return true;
	t += dt;
	uv.x += u;
	uv.y += v;
    }
    return false;
}


// A cut can turn back along only part of a trim. Align copies in
// order away from their common vertex and restrict both to the full
// length of the shorter path. Keep the original knot coordinate at
// the other end so the caller can recover the unpaired remainder.
inline bool
boolean_trim_return(ON_NurbsCurve &arrival, ON_NurbsCurve &departure,
    double point_tolerance, double parameter_tolerance)
{
    if (arrival.Order() != departure.Order() || !arrival.Reverse())
	return false;
    const ON_Interval a = arrival.Domain(), b = departure.Domain();
    const double end = std::min(a.Max(), b.Max());
    if (std::fabs(a.Min() - b.Min()) > parameter_tolerance ||
	std::fabs(a.Max() - b.Max()) <= parameter_tolerance ||
	!(end > std::max(a.Min(), b.Min())))
	return false;

    const ON_Interval first(a.Min(), end), second(b.Min(), end);
    return arrival.Trim(first) && arrival.Domain() == first &&
	departure.Trim(second) && departure.Domain() == second &&
	arrival.SetDomain(second.Min(), second.Max()) &&
	coincident_nurbs_interval(arrival, departure, point_tolerance);
}


// Use only on restrictions of the same source trim. Splitting
// preserves knot coordinates and reversing negates them. Require one
// entire restriction to match so a crossing outside a partial overlap
// still goes through the general intersection routine.
inline bool
boolean_nurbs_trim_overlap(const ON_NurbsCurve &a, const ON_Interval &first,
    const ON_NurbsCurve &b, const ON_Interval &second, double tolerance,
    ON_X_EVENT &event)
{
    if ((!first.Includes(second) && !second.Includes(first)) ||
	!first.IsInterval() || !second.IsInterval())
	return false;
    const bool reverse = first.IsIncreasing() != second.IsIncreasing();
    const ON_Interval da = a.Domain();
    const ON_Interval db = b.Domain();
    const ON_Interval oriented = reverse ? ON_Interval(-db.Max(), -db.Min()) : db;
    if (!da.Includes(oriented) && !oriented.Includes(da))
	return false;

    return shared_parameter_overlap(a, da, b, db, reverse, tolerance, event);
}


// The overlap of two copies of a polyline trim has only two ends.
// Intersecting the individual segments introduces a split at every knot,
// so a run of short segments can disappear during loop simplification.
// Verify both sets of knots since closing a loop may have moved a point.
inline bool
boolean_polyline_trim_overlap(const ON_PolylineCurve &a, const ON_Interval &first,
    const ON_PolylineCurve &b, const ON_Interval &second, double tolerance,
    ON_X_EVENT &event)
{
    const ON_Interval overlap(std::max(first.Min(), second.Min()),
	std::min(first.Max(), second.Max()));
    if (!overlap.IsIncreasing())
	return false;

    const ON_Interval da = a.Domain();
    const ON_Interval db = b.Domain();
    // Between consecutive knots both maps are affine. The maximum
    // deviation on each interval occurs at one of its endpoints.
    const auto agrees = [&](const ON_PolylineCurve &curve, const ON_Interval &span) {
	const ON_Interval domain = curve.Domain();
	for (int i = 0; i < curve.m_t.Count(); ++i) {
	    const double t = boolean_span_parameter(span, domain.NormalizedParameterAt(curve.m_t[i]));
	    if (!overlap.Includes(t))
		continue;
	    const ON_3dPoint p = a.PointAt(boolean_span_parameter(da, first.NormalizedParameterAt(t)));
	    const ON_3dPoint q = b.PointAt(boolean_span_parameter(db, second.NormalizedParameterAt(t)));
	    if (!p.IsValid() || !q.IsValid() || p.DistanceTo(q) > tolerance)
		return false;
	}
	return true;
    };
    if (!agrees(a, first) || !agrees(b, second))
	return false;

    event.m_type = ON_X_EVENT::ccx_overlap;
    for (int end = 0; end < 2; ++end) {
	const double t = overlap[first.IsIncreasing() ? end : 1 - end];
	event.m_a[end] = boolean_span_parameter(da, first.NormalizedParameterAt(t));
	event.m_b[end] = boolean_span_parameter(db, second.NormalizedParameterAt(t));
	event.m_A[end] = a.PointAt(event.m_a[end]);
	event.m_B[end] = b.PointAt(event.m_b[end]);
    }
    return true;
}


// Distinct trims on a simple loop meet only at its vertices. Before
// using that fact on a copy, rule out changes made while closing gaps.
// A curved trim can move between two unchanged endpoints.
inline bool
boolean_trim_follows_source(const ON_Curve &curve, const ON_Curve &original,
    const ON_Interval &span, double roundoff)
{
    if (!span.IsInterval() || span.Min() < 0.0 || span.Max() > 1.0)
	return false;
    if (original.Degree() != 1 || original.SpanCount() != 1 ||
	curve.Degree() != 1 || curve.SpanCount() != 1) {
	ON_X_EVENT event;
	const ON_Interval full(0.0, 1.0);
	if (const auto *polyline = ON_PolylineCurve::Cast(&curve)) {
	    const auto *source = ON_PolylineCurve::Cast(&original);
	    return source && boolean_polyline_trim_overlap(*polyline, span,
		*source, full, roundoff, event);
	}
	const auto *copy = ON_NurbsCurve::Cast(&curve);
	const auto *source = ON_NurbsCurve::Cast(&original);
	return copy && source &&
	    boolean_nurbs_trim_overlap(*copy, span, *source, full,
		roundoff, event) && ON_Interval(event.m_a[0], event.m_a[1]) == curve.Domain();
    }

    for (int end : {0, 1}) {
	const double t = boolean_span_parameter(original.Domain(), span[end]);
	const ON_3dPoint point = curve.PointAt(curve.Domain()[end]);
	if (!(point.DistanceTo(original.PointAt(t)) <= roundoff))
	    return false;
    }
    return true;
}


// Each face can introduce additional vertices when it clips a section.
// Agree on their order in the original model curve's normalized domain
// before either face creates output edges.
class BooleanSectionPartition {
    struct Break {
	unsigned starts = 0;
	unsigned ends = 0;
	int use_delta = 0;
	double parameter = 0.0;

	unsigned Sides() const { return starts | ends; }
    };
    std::map<double, Break> m_breaks;

public:
    void Add(int side, const ON_Interval &span)
    {
	Break &start = m_breaks[span.Min()];
	Break &end = m_breaks[span.Max()];
	start.starts |= 1u << side;
	end.ends |= 1u << side;
	++start.use_delta;
	--end.use_delta;
    }

    void Resolve(const ON_Curve &curve, double tolerance, double fraction)
    {
	if (m_breaks.size() < 2)
	    return;

	const ON_Interval domain = curve.Domain();
	const double limit = std::min(tolerance,
	    fraction * curve.BoundingBox().Diagonal().Length());
	auto close = [&](double a, double b, double clearance) {
	    return b - a < fraction * clearance &&
		curve.PointAt(domain.ParameterAt(a)).DistanceTo(
		    curve.PointAt(domain.ParameterAt(b))) <= limit;
	};

	// Only reconcile isolated pairs from opposite sides.  Two distinct
	// vertices on one face bound a real interval, however small it is.
	for (auto it = m_breaks.begin(); it != m_breaks.end(); ) {
	    auto first = it++;
	    const double left = first == m_breaks.begin() ?
		1.0 : first->first - std::prev(first)->first;
	    if (it != m_breaks.end() && !(first->second.Sides() & it->second.Sides())) {
		const auto after = std::next(it);
		const double right = after == m_breaks.end() ?
		    1.0 : after->first - it->first;
		if (close(first->first, it->first, std::min(left, right)))
		    ++it;
	    }

	    // A near-complete cut can terminate a little short of its
	    // endpoint after numerical clipping.  Retain a true endpoint
	    // when present, and never extend past another retained cut.
	    const auto last = std::prev(it);
	    double t = ON_Interval(first->first, last->first).Mid();
	    if (first == m_breaks.begin() && it != m_breaks.end() &&
		close(0.0, first->first, it->first - last->first))
		t = 0.0;
	    else if (it == m_breaks.end() && first != m_breaks.begin() &&
		close(last->first, 1.0, left))
		t = 1.0;
	    first->second.parameter = last->second.parameter = t;
	}
    }

    // The side masks lose multiplicity when both pieces of a split
    // face survive. Count uses between distinct resolved vertices.
    bool Contested() const
    {
	int uses = 0;
	for (auto it = m_breaks.begin(); it != m_breaks.end(); ++it) {
	    uses += it->second.use_delta;
	    const auto next = std::next(it);
	    if (uses > 2 && next != m_breaks.end() &&
		it->second.parameter < next->second.parameter)
		return true;
	}
	return false;
    }

    // Only a whole, unsplit section retained on exactly one face can
    // replace an interval of the opposite face's original boundary.
    int MissingSide() const
    {
	if (m_breaks.size() != 2)
	    return -1;
	const Break &a = m_breaks.begin()->second;
	const Break &b = m_breaks.rbegin()->second;
	if (!ZERO(a.parameter) || !EQUAL(b.parameter, 1.0) || a.starts != b.ends)
	    return -1;
	for (int side : {0, 1}) {
	    if (a.starts == (1u << side))
		return 1 - side;
	}
	return -1;
    }

    std::vector<double> Parameters(const ON_Interval &span, bool include_ends = false) const
    {
	std::vector<double> cuts;
	for (auto it = m_breaks.lower_bound(span.Min());
	     it != m_breaks.end() && it->first <= span.Max(); ++it) {
	    // At coarse resolution only propagate subdivisions. Once
	    // the cut and both trims have been refined, the peer's last
	    // use can end inside this interval. The remainder can then
	    // pair with a different neighbor.
	    if (!include_ends && it->first > span.Min() && it->first < span.Max() &&
		!(it->second.starts & it->second.ends))
		continue;
	    const double t = it->second.parameter;
	    if (cuts.empty() || t > cuts.back())
		cuts.push_back(t);
	}
	if (span.IsDecreasing())
	    std::reverse(cuts.begin(), cuts.end());
	return cuts;
    }
};

#endif
