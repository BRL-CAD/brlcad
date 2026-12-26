/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_SPHEROID_BOUNDS_H
#define LIBBREP_SPHEROID_BOUNDS_H

#include "common.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "boolean_caps.h"
#include "quadratic_bounds.h"


// At an external pole contact the common tangent plane separates
// the open interiors. Check the actual positive-weight quadrants
// recognized by spheroid_quadrants, including the off-axis controls.
// A nested shell sharing a pole does not have opposing supports.
inline bool
boolean_spheroid_pole_contact(const BrepSpheroid &a, const ON_NurbsCurve &first,
    const BrepSpheroid &b, const ON_NurbsCurve &second)
{
    ON_3dVector normal = b.center - a.center;
    if (!normal.Unitize())
	return false;

    // Limit error in frame normalization and control projection to
    // roundoff on the smaller feature, independent of model tolerance.
    constexpr double projection_error = 32.0 * ON_EPSILON;
    const double roundoff = projection_error * std::min({a.radial_radius,
	a.axial_radius, b.radial_radius, b.axial_radius});
    const ON_3dPoint pole = a.center + a.axial_radius * normal;
    if (pole.DistanceTo(b.center - b.axial_radius * normal) > roundoff)
	return false;

    const auto supports = [&](const BrepSpheroid &shape, const ON_NurbsCurve &profile,
	    const ON_3dVector &outward) {
	const double sine = ON_CrossProduct(outward, shape.axis_direction).Length();
	if (sine > projection_error ||
	    (profile.PointAtStart().DistanceTo(pole) > roundoff &&
	     profile.PointAtEnd().DistanceTo(pole) > roundoff))
	    return false;
	// Bound the projection of every rotated control circle. Positive
	// weights then keep the entire profile in the same half-space.
	const double cosine = outward * shape.axis_direction;
	const double limit = (pole - shape.center) * outward + roundoff;
	for (int i = 0; i < profile.CVCount(); ++i) {
	    ON_3dPoint point;
	    if (!profile.GetCV(i, point))
		return false;
	    const ON_3dVector offset = point - shape.center;
	    const double axial = offset * shape.axis_direction;
	    const double radial = ON_CrossProduct(offset, shape.axis_direction).Length();
	    if (!(cosine * axial + sine * radial <= limit))
		return false;
	}
	return true;
    };
    return supports(a, first, normal) && supports(b, second, -normal);
}


// Bound the complete meridian between two homothetic spheroids. The
// squared homogeneous coordinates have degree-four Bernstein coefficients.
// Positive denominator coefficients make their ratios convex bounds on
// squared radius, including between samples and near a shared support.
struct BooleanSpheroidBand : BrepSpheroid {
    double minimum_scale = 0.0;
    double maximum_scale = 0.0;
    double roundoff = 0.0;

    explicit BooleanSpheroidBand(const BrepSpheroid &shape) : BrepSpheroid(shape) {}

    bool Bound(const ON_NurbsCurve &curve)
    {
	minimum_scale = 0.0;
	maximum_scale = 0.0;
	const int spans = curve.SpanCount();
	if (curve.Dimension() != 3 || curve.Degree() != 2 ||
	    (spans != 1 && spans != 2) || curve.CVCount() != 2 * spans + 1 ||
	    !curve.IsValid() || !curve.IsClamped() || !center.IsValid() ||
	    !(radial_radius > 0.0) || !(axial_radius > 0.0) ||
	    !std::isfinite(radial_radius) || !std::isfinite(axial_radius) ||
	    !axis_direction.Unitize())
	    return false;
	if (spans == 2 && !EQUAL(curve.Knot(2), curve.Knot(3)))
	    return false;

	double coordinate_scale = std::max(1.0, center.MaximumCoordinate());
	long double lower_squared = 1.0L, upper_squared = 1.0L;
	std::array<long double, 3> axis;
	long double length_squared = 0.0L;
	for (int k = 0; k < 3; ++k)
	    length_squared += static_cast<long double>(axis_direction[k]) * axis_direction[k];
	const long double length = std::sqrt(length_squared);
	for (int k = 0; k < 3; ++k)
	    axis[k] = static_cast<long double>(axis_direction[k]) / length;

	for (int span = 0; span < spans; ++span) {
	    BooleanQuadraticRadiusBounds::Controls controls;
	    BooleanQuadraticRadiusBounds::Weights weights;
	    const double weight_scale = std::max({curve.Weight(2 * span),
		curve.Weight(2 * span + 1), curve.Weight(2 * span + 2)});
	    if (!(weight_scale > 0.0) || !std::isfinite(weight_scale))
		return false;
	    for (int i = 0; i < 3; ++i) {
		ON_4dPoint point;
		if (!curve.GetCV(2 * span + i, point) || !point.IsValid() || !(point.w > 0.0))
		    return false;
		weights[i] = static_cast<long double>(point.w) / weight_scale;
		long double offset[3], axial = 0.0L;
		for (int k = 0; k < 3; ++k) {
		    const long double position = static_cast<long double>(point[k]) / point.w;
		    if (!std::isfinite(position) || std::fabs(position) > ON_DBL_MAX)
			return false;
		    coordinate_scale = std::max(coordinate_scale, static_cast<double>(std::fabs(position)));
		    offset[k] = position - center[k];
		    axial += offset[k] * axis[k];
		}
		for (int k = 0; k < 3; ++k)
		    controls[i][k] = (offset[k] - axis[k] * axial) / radial_radius +
			axis[k] * axial / axial_radius;
	    }

	    BooleanQuadraticRadiusBounds bounds;
	    if (!bounds.Bound(controls, weights, 2))
		return false;
	    lower_squared = std::min(lower_squared, bounds.lower);
	    upper_squared = std::max(upper_squared, bounds.upper);
	}

	// Cover frame normalization and homogeneous control conversion
	// independently of modeling tolerance. The coefficient calculation
	// above uses extended precision, but the frame and radii are doubles.
	const double normalization_guard = 128.0 * ON_EPSILON;
	roundoff = std::max(ON_ZERO_TOLERANCE, normalization_guard * coordinate_scale);
	const double error = roundoff / std::min(radial_radius, axial_radius);
	const double lower = std::max(0.0, static_cast<double>(std::sqrt(std::max(0.0L, lower_squared))) - error);
	const double upper = static_cast<double>(std::sqrt(upper_squared)) + error;
	if (!std::isfinite(lower) || !std::isfinite(upper))
	    return false;
	minimum_scale = lower;
	maximum_scale = upper;
	return true;
    }

    bool Contains(const BooleanSpheroidBand &inner) const
    {
	if (!(minimum_scale > 0.0) || !(inner.maximum_scale > 0.0) || !std::isfinite(inner.maximum_scale))
	    return false;
	const double outer_axial = axial_radius * minimum_scale;
	const double outer_radial = radial_radius * minimum_scale;
	const double inner_axial = inner.axial_radius * inner.maximum_scale;
	const double inner_radial = inner.radial_radius * inner.maximum_scale;
	const double relative_gap = std::min((outer_axial - inner_axial) / outer_axial,
	    (outer_radial - inner_radial) / outer_radial);
	if (!(relative_gap > 0.0))
	    return false;

	// In aligned coordinates the inner ellipsoid fits in a smaller
	// homothetic copy of the outer one. Its shortest semiaxis bounds
	// the remaining distance. The map from a unit ball is r*I +
	// (a-r)*n*n^T, so only anisotropy contributes an axis-change error.
	// The projector difference is bounded by the minimal axis chord.
	const double chord = std::min((axis_direction - inner.axis_direction).Length(),
	    (axis_direction + inner.axis_direction).Length());
	const double displacement = center.DistanceTo(inner.center) +
	    std::fabs(inner_axial - inner_radial) * chord;
	const double gap = relative_gap * std::min(outer_axial, outer_radial);
	return std::isfinite(gap) && std::isfinite(displacement) &&
	    gap > displacement + roundoff + inner.roundoff;
    }
};

#endif
