/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_RIM_SEPARATOR_H
#define LIBBREP_RIM_SEPARATOR_H

#include "common.h"

#include <algorithm>
#include <cmath>

#include "brep.h"


// Keep the homogeneous difference local. Rounding two Cartesian
// positions separately can lose the entire depth of a short span.
inline ON_3dVector
rim_offset(const ON_3dPoint &origin, const ON_4dPoint &p)
{
    return ON_3dVector(std::fma(-origin.x, p.w, p.x),
	std::fma(-origin.y, p.w, p.y), std::fma(-origin.z, p.w, p.z));
}


// At a nearly tangent rim, depth from the tangent plane can be much
// smaller than the uncertainty in a fitted intersection. Look for a
// parabolic cylinder separating the two complete strips. The first
// must have y > 0 and y^2 > k*x, the second y^2 <= k*x where y > 0,
// except at a shared boundary where neither face needs splitting.
// Here y runs into the first profile and x measures inward depth.
struct RimSeparator {
    ON_3dPoint origin;
    ON_3dVector tangent, inward;
    bool shared = false;

    bool init(const ON_NurbsSurface &surface, int ruling, int end)
    {
	const int last = surface.CVCount(1 - ruling) - 1;
	const auto point = [&](int i, int rail, ON_3dPoint &p) {
	    const int index = end ? last - i : i;
	    return surface.GetCV(ruling ? index : rail, ruling ? rail : index, p) && p.IsValid();
	};
	ON_3dPoint other, adjacent, third_point;
	if (!point(0, 0, origin) || !point(0, 1, other) ||
	    !point(1, 0, adjacent) || !point(2, 0, third_point))
	    return false;
	const ON_3dVector axis = other - origin;
	inward = ON_CrossProduct(adjacent - origin, axis);
	tangent = ON_CrossProduct(axis, inward);
	if (inward * (third_point - origin) < 0.0)
	    inward.Reverse();
	return tangent.Unitize() && inward.Unitize();
    }

    // Keep exact zeros and bound the error in the fused differences,
    // products and sums locally.
    static double project(const ON_3dVector &d, const ON_3dVector &dir, bool upper)
    {
	const double magnitude = std::fabs(d.x * dir.x) + std::fabs(d.y * dir.y) +
	    std::fabs(d.z * dir.z);
	// Three differences, three products and two additions.
	const double error = 8.0 * ON_EPSILON * magnitude;
	return d * dir + (upper ? error : -error);
    }

    // The first strip has y > 0. A peer control with negative depth
    // may be harmless if its influence is confined near a negative y
    // endpoint. Measure t from that end and put z = (1-t)/t. Then
    // Y/t^2 <= y[end]*z^2 + y[1]*z + y[opposite_end]. For z >= 1, Y > 0
    // bounds z by the sum of the positive coefficients over -y[end].
    // Charge the worst negative terms of X/t^2 to its constant term.
    static bool bound_reachable_depth(double x[3], const double y[3])
    {
	if (x[0] >= 0.0 && x[1] >= 0.0 && x[2] >= 0.0)
	    return true;
	for (int end : {0, 2}) {
	    const int opposite_end = 2 - end;
	    if (!(y[end] < 0.0 && x[opposite_end] > 0.0))
		continue;
	    const double positive = std::max(0.0, y[1]) + std::max(0.0, y[opposite_end]);
	    const double z = std::max(1.0, positive / -y[end]);
	    const double loss = z * (std::max(0.0, -x[1]) + z * std::max(0.0, -x[end]));
	    const double margin = loss * (1.0 + ON_SQRT_EPSILON);
	    if (!(x[opposite_end] > margin))
		continue;
	    x[opposite_end] -= margin;
	    x[end] = x[1] = 0.0;
	    return true;
	}
	return false;
    }

    bool bound(const ON_NurbsSurface &surface, int ruling, bool first, double &limit) const
    {
	const int profile = 1 - ruling;
	// Require Bezier spans with their original controls. Knot
	// insertion can displace an extremum across the tangent plane.
	const int last = surface.CVCount(profile) - 1;
	if (last % 2)
	    return false;
	for (int i = 0; i <= last; i += 2)
	    if (surface.KnotMultiplicity(profile, i) != 2)
		return false;

	for (int span = 0; span < last; span += 2) {
	    double x[3], y[3], w[3];
	    for (int i = 0; i < 3; ++i) {
		// Bound each homogeneous coefficient along its whole ruling.
		ON_Interval depths, offsets, weights;
		for (int rail : {0, 1}) {
		    ON_4dPoint p;
		    if (!surface.GetCV(ruling ? span + i : rail, ruling ? rail : span + i, p) ||
			!p.IsValid() || !(p.w >= ON_EPSILON && p.w <= 1.0 / ON_EPSILON))
			return false;
		    const ON_3dVector d = rim_offset(origin, p);
		    const double depth = project(d, inward, first);
		    const double along = project(d, tangent, !first);
		    if (!std::isfinite(depth) || !std::isfinite(along) ||
			(!first && shared && depth < 0.0))
			return false;
		    // At a shared rim allow y = 0 only at profile ends.
		    // Both open profiles must have strictly positive y.
		    if (first || shared) {
			const double low = first ? along : project(d, tangent, false);
			const bool rim = shared && (span + i == 0 || span + i == last);
			if (rim ? low < 0.0 : !(low > 0.0))
			    return false;
		    }
		    const double basis = i == 1 ? 2.0 : 1.0;
		    if (!depths.Union(basis * depth) || !offsets.Union(basis * along) ||
			!weights.Union(basis * p.w))
			return false;
		}
		x[i] = first ? std::max(0.0, depths.Max()) : depths.Min();
		y[i] = first ? offsets.Min() : offsets.Max();
		w[i] = first ? weights.Max() : weights.Min();
	    }
	    if (!first && !bound_reachable_depth(x, y))
		return false;
	    // Only nonnegative products enter the comparison. Increasing
	    // the peer's Y coefficients preserves its upper bound at Y > 0.
	    for (double &offset : y)
		offset = std::max(0.0, offset);
	    // Common binomial divisors cancel from each degree-four
	    // coefficient of Y^2 and X*W. A single k must work on
	    // every span of both strips.
	    double yy[5] = {}, xw[5] = {};
	    for (int i = 0; i < 3; ++i) {
		for (int j = 0; j < 3; ++j) {
		    yy[i + j] += y[i] * y[j];
		    xw[i + j] += x[i] * w[j];
		}
	    }
	    // At a shared end both polynomials can vanish. In the
	    // interior, the middle control alone gives a positive
	    // term of Y^2. Any positive X*W still constrains k.
	    for (int i = 0; i < 5; ++i) {
		if (!std::isfinite(yy[i]) || !std::isfinite(xw[i]) ||
		    (first && (!shared || i == 2) && !(yy[i] > 0.0)))
		    return false;
		if (xw[i] > 0.0) {
		    const double ratio = yy[i] / xw[i];
		    limit = first ? std::min(limit, ratio) : std::max(limit, ratio);
		} else if (!first && yy[i] > 0.0)
		    return false;
	    }
	}
	return true;
    }
};


inline bool
separated_at_rim(const ON_NurbsSurface &a, int ra,
    const ON_NurbsSurface &b, int rb, double roundoff)
{
    if (a.Degree(1 - ra) != 2 || b.Degree(1 - rb) != 2)
	return false;
    const auto separated = [&](const RimSeparator &rim) {
	double upper = ON_DBL_MAX, lower = 0.0;
	return rim.bound(a, ra, true, upper) && rim.bound(b, rb, false, lower) &&
	    lower * (1.0 + ON_SQRT_EPSILON) < upper;
    };
    for (int end : {0, 1}) {
	RimSeparator rim;
	if (!rim.init(a, ra, end))
	    continue;
	// Put the origin just beyond the first rim so even its
	// endpoint can satisfy the strict bound. Both strips are
	// measured in the same translated frame.
	RimSeparator shifted = rim;
	shifted.origin -= 2.0 * roundoff * rim.tangent;
	if (separated(shifted))
	    return true;

	// A shared ruling is already a boundary of both profiles.
	// Aim the separator between the tangents, using homogeneous
	// differences on the second profile even for a very short span.
	// Only the bounds on the complete strips can rule out a crossing.
	const int last = b.CVCount(1 - rb) - 1;
	for (int peer : {0, last}) {
	    ON_3dPoint start;
	    ON_4dPoint adjacent;
	    const int next = peer ? last - 1 : 1;
	    if (!b.GetCV(rb ? peer : 0, rb ? 0 : peer, start) ||
		!start.IsValid() || rim.origin.DistanceTo(start) > roundoff ||
		!b.GetCV(rb ? next : 0, rb ? 0 : next, adjacent) || !adjacent.IsValid())
		continue;
	    const ON_3dVector direction = rim_offset(rim.origin, adjacent);
	    const double along = direction * rim.tangent;
	    if (!(along > 0.0))
		continue;
	    RimSeparator common = rim;
	    common.shared = true;
	    common.inward -= (0.5 * (direction * rim.inward) / along) * rim.tangent;
	    if (common.inward.Unitize() && separated(common))
		return true;
	}
    }
    return false;
}


#endif /* LIBBREP_RIM_SEPARATOR_H */
