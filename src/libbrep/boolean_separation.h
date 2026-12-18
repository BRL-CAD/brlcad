/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_BOOLEAN_SEPARATION_H
#define LIBBREP_BOOLEAN_SEPARATION_H

#include <algorithm>
#include <memory>
#include <vector>

#include "boolean_caps.h"
#include "boolean_loop.h"


// A planar cut may leave much of a supporting surface on the other
// side of the cut. Vertices and edges can suggest a separating plane,
// but only bounds on the actual faces can prove a gap.
class BooleanTrimSeparation {
    ON_3dPoint origin;
    ON_3dVector normal;
    double gap = 0.0;
    size_t patches = 0;
    // Bound the product of tile count and trim complexity as well as
    // the number of surface splits. Fall back to SSI on exhaustion.
    size_t remaining_arc_tests = 32 * 1024 * 1024;

    bool bounded(const ON_Surface &surface, const ON_3dVector &direction,
	double limit, const ON_BrepFace &face, BooleanLoopParity::OuterLoop &loop,
	unsigned int depth)
    {
	if (++patches > BOOLEAN_LOOP_MAXIMUM_SUBDIVISIONS)
	    return false;

	// A revolution surface can change parameterization in NURBS
	// form. Only use that form for its hull. Split the original
	// surface so its parameter rectangles still address the trims.
	ON_NurbsSurface nurbs;
	const ON_Surface *hull = &surface;
	if (ON_RevSurface::Cast(&surface)) {
	    if (surface.GetNurbForm(nurbs) <= 0)
		return false;
	    hull = &nurbs;
	} else if (!ON_NurbsSurface::Cast(hull) && !ON_PlaneSurface::Cast(hull)) {
	    return false;
	}

	if (boolean_surface_in_halfspace(hull, origin, direction, limit))
	    return true;
	// Ignore holes. A tile outside the outer loop cannot contain
	// material, regardless of how many holes the face has.
	if (!depth) {
	    if (!loop.prepare(face))
		return false;
	    // Tiling a long oblique rim can exhaust the subdivision
	    // budget even when the trim itself proves separation.
	    if (loop.in_halfspace(surface, origin, direction, limit))
		return true;
	}
	if (loop.outside(surface.Domain(0), surface.Domain(1), remaining_arc_tests))
	    return true;
	if (!remaining_arc_tests || depth >= BOOLEAN_LOOP_MAXIMUM_DEPTH ||
	    boolean_surface_in_halfspace(hull, origin, -direction, -limit))
	    return false;

	const int axis = depth % 2;
	ON_Surface *left = nullptr, *right = nullptr;
	const ON_Interval range = surface.Domain(axis);
	const bool split = surface.Split(axis, range.Mid(), left, right);
	std::unique_ptr<ON_Surface> a(left), b(right);
	return split && a && b &&
	    a->Domain(axis) == ON_Interval(range.Min(), range.Mid()) &&
	    b->Domain(axis) == ON_Interval(range.Mid(), range.Max()) &&
	    a->Domain(1 - axis) == surface.Domain(1 - axis) &&
	    b->Domain(1 - axis) == surface.Domain(1 - axis) &&
	    bounded(*a, direction, limit, face, loop, depth + 1) &&
	    bounded(*b, direction, limit, face, loop, depth + 1);
    }

    bool bounded(const ON_Brep &solid, const ON_3dVector &direction, double limit)
    {
	for (int i = 0; i < solid.m_F.Count(); ++i) {
	    const ON_BrepFace &face = solid.m_F[i];
	    const ON_Surface *surface = face.SurfaceOf();
	    BooleanLoopParity::OuterLoop loop;
	    if (!surface || !bounded(*surface, direction, limit, face, loop, 0))
		return false;
	}
	return true;
    }

    // Include edge midpoints so a long arc with nearby endpoints does
    // not suggest a plane through its bulge. These are hints only.
    static bool samples(const ON_Brep &solid, std::vector<ON_3dPoint> &points,
	ON_BoundingBox &bounds)
    {
	points.reserve(solid.m_V.Count() + solid.m_E.Count());
	for (int i = 0; i < solid.m_V.Count(); ++i)
	    points.push_back(solid.m_V[i].Point());
	for (int i = 0; i < solid.m_E.Count(); ++i) {
	    const ON_BrepEdge &edge = solid.m_E[i];
	    points.push_back(edge.PointAt(edge.Domain().Mid()));
	}
	for (const auto &point : points) {
	    if (!point.IsValid() || !bounds.Set(point, true))
		return false;
	}
	return bounds.IsValid();
    }

    // A short Gilbert iteration on the sampled convex hulls can find
    // a gap even when no planar face points across it. Stop at the
    // first candidate. Failure falls through to ordinary intersection.
    bool propose(const ON_Brep &first, const ON_Brep &second, double roundoff)
    {
	std::vector<ON_3dPoint> a, b;
	ON_BoundingBox box_a, box_b;
	if (!samples(first, a, box_a) || !samples(second, b, box_b))
	    return false;

	ON_3dVector closest = box_b.Center() - box_a.Center();
	constexpr int maximum_iterations = 8;
	for (int step = 0; step < maximum_iterations; ++step) {
	    normal = closest;
	    if (!normal.Unitize()) return false;
	    const auto before = [&](const ON_3dPoint &p, const ON_3dPoint &q) {
		return (p - q) * normal < 0.0;
	    };
	    const ON_3dPoint &left = *std::max_element(a.begin(), a.end(), before);
	    const ON_3dPoint &right = *std::min_element(b.begin(), b.end(), before);
	    const ON_3dVector support = right - left;
	    gap = support * normal;
	    if (gap > roundoff) {
		origin = left + 0.5 * support;
		return true;
	    }

	    // Move to the closest point on the segment joining the
	    // previous difference to the new support difference.
	    const ON_3dVector delta = closest - support;
	    const double squared = delta * delta;
	    if (!(squared > roundoff * roundoff)) return false;
	    closest -= std::min(1.0, (closest * delta) / squared) * delta;
	}
	return false;
    }

    bool verify(const ON_Brep &first, const ON_Brep &second, double roundoff)
    {
	// Reserve the central quarter of the proposed gap as empty,
	// leaving the rest for curvature and loose control hulls.
	const double half_width = gap / 8.0;
	return half_width > roundoff && origin.IsValid() &&
	    bounded(first, normal, -half_width) && bounded(second, -normal, -half_width);
    }

public:
    void consider(const ON_Brep &first, const ON_Brep &second,
	const ON_Surface &surface, const ON_3dPoint &point, const ON_3dVector &axis,
	double roundoff, bool reversed)
    {
	if (!first.m_V.Count() || !second.m_V.Count() || !axis.IsUnitVector() ||
	    !point.IsValid())
	    return;
	double clearance = ON_DBL_MAX;
	for (int i = 0; i < second.m_V.Count(); ++i) {
	    const double distance = (second.m_V[i].point - point) * axis;
	    if (!(distance > gap))
		return;
	    clearance = std::min(clearance, distance);
	}
	for (int i = 0; i < first.m_V.Count(); ++i) {
	    if ((first.m_V[i].point - point) * axis > roundoff)
		return;
	}
	if (!surface.IsPlanar(nullptr, roundoff))
	    return;
	gap = clearance;
	origin = point + 0.5 * gap * axis;
	normal = reversed ? -axis : axis;
    }

    bool separated(const ON_Brep &first, const ON_Brep &second, double roundoff)
    {
	return first.IsSolid() && second.IsSolid() &&
	    (verify(first, second, roundoff) ||
	     (propose(first, second, roundoff) && verify(first, second, roundoff)));
    }
};

#endif
