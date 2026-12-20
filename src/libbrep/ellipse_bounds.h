/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_ELLIPSE_BOUNDS_H
#define LIBBREP_ELLIPSE_BOUNDS_H

#include "common.h"

#include <algorithm>
#include <cmath>

#include "brep.h"
#include "boolean_gap.h"
#include "boolean_loop.h"
#include "nurbs_overlap.h"
#include "quadratic_bounds.h"


// A fitted conic only proposes the implicit equation. Verify the
// complete boundary before using its equation to classify other UV
// curves, including portions between the point-classifier's probes.
class BooleanEllipseBoundary {
    ON_Ellipse ellipse;
    double roundoff = 0.0;
    double coordinate_scale = 1.0;
    double resolution = 0.0;
    bool prepared = false;

public:
    bool Prepare(const ON_Curve &curve, double tolerance)
    {
	prepared = false;
	if (!curve.IsClosed() || !(tolerance > 0.0) || !std::isfinite(tolerance))
	    return false;

	ON_NurbsCurve boundary;
	if (curve.GetNurbForm(boundary) <= 0 || !boundary.IsValid() ||
	    !boundary.ChangeDimension(3))
	    return false;
	const ON_BoundingBox bounds = boundary.BoundingBox();
	if (!bounds.IsValid())
	    return false;
	resolution = tolerance;
	coordinate_scale = std::max({1.0, bounds.m_min.MaximumCoordinate(),
	    bounds.m_max.MaximumCoordinate()});
	roundoff = boolean_uv_roundoff(coordinate_scale, ON_DBL_MAX);
	constexpr double budget_guard = 128.0 * ON_EPSILON;
	if (roundoff > resolution * (1.0 + budget_guard))
	    return false;
	const ON_3dPoint origin = bounds.Center();
	const ON_3dVector extent = bounds.Diagonal();
	const double scale = std::max(extent.x, extent.y);
	if (!(scale > 0.0) || !std::isfinite(scale) || !origin.IsValid())
	    return false;

	// A conic has six homogeneous coefficients. Center and scale
	// the proposal so translated charts do not dominate the fit.
	constexpr int conic_coefficients = 6;
	double points[2 * conic_coefficients], equation[conic_coefficients];
	for (int i = 0; i < conic_coefficients; ++i) {
	    const ON_3dPoint point = boundary.PointAt(boundary.Domain().ParameterAt(
		    static_cast<double>(i) / conic_coefficients));
	    if (!point.IsValid())
		return false;
	    points[2 * i] = (point.x - origin.x) / scale;
	    points[2 * i + 1] = (point.y - origin.y) / scale;
	}
	ON_2dPoint center;
	ON_2dVector xaxis, yaxis;
	double a, b;
	if (!ON_GetConicEquationThrough6Points(2, points, equation, nullptr, nullptr, nullptr) ||
	    !ON_IsConicEquationAnEllipse(equation, center, xaxis, yaxis, &a, &b))
	    return false;
	const ON_Plane plane(ON_3dPoint(origin.x + scale * center.x,
		origin.y + scale * center.y, 0.0), ON_3dVector(xaxis), ON_3dVector(yaxis));
	ellipse = ON_Ellipse(plane, scale * a, scale * b);
	ON_NurbsCurve proposed;
	if (!ellipse.IsValid() || !(std::min(ellipse.radius[0], ellipse.radius[1]) > roundoff) ||
	    !ellipse.GetNurbForm(proposed) ||
	    !closed_curve_loci_coincident(boundary, proposed, roundoff))
	    return false;
	prepared = true;
	return true;
    }

    bool Classify(const ON_Curve &cut, bool &inside) const
    {
	if (!prepared)
	    return false;
	ON_NurbsCurve nurbs;
	if (cut.GetNurbForm(nurbs) <= 0 || !nurbs.IsValid() ||
	    nurbs.Degree() < 1 || nurbs.Degree() > BooleanQuadraticRadiusBounds::MAXIMUM_DEGREE)
	    return false;
	const ON_BoundingBox bounds = nurbs.BoundingBox();
	if (!bounds.IsValid())
	    return false;
	const double scale = std::max({coordinate_scale, bounds.m_min.MaximumCoordinate(),
	    bounds.m_max.MaximumCoordinate()});
	constexpr double normalization_guard = 128.0 * ON_EPSILON;
	const double coordinate_error = std::max(roundoff, normalization_guard * scale);
	if (coordinate_error > resolution * (1.0 + normalization_guard))
	    return false;
	const long double error = 2.0L * coordinate_error /
	    std::min(ellipse.radius[0], ellipse.radius[1]);

	size_t work = 0;
	const auto classify = [&](const auto &self, const ON_BezierCurve &piece,
	    unsigned int depth, bool &result) -> bool {
	    if (++work > BOOLEAN_LOOP_MAXIMUM_SUBDIVISIONS)
		return false;
	    const int degree = piece.Degree();
	    double weight_scale = 0.0;
	    for (int i = 0; i <= degree; ++i)
		weight_scale = std::max(weight_scale, piece.Weight(i));
	    if (!(weight_scale > 0.0) || !std::isfinite(weight_scale))
		return false;
	    BooleanQuadraticRadiusBounds::Controls controls;
	    BooleanQuadraticRadiusBounds::Weights weights;
	    for (int i = 0; i <= degree; ++i) {
		ON_4dPoint point;
		if (!piece.GetCV(i, point) || !point.IsValid() || !(point.w > 0.0))
		    return false;
		weights[i] = static_cast<long double>(point.w) / weight_scale;
		controls[i][2] = 0.0L;
		if (std::fabs(static_cast<long double>(point.z) / point.w) > coordinate_error)
		    return false;
		for (int direction : {0, 1}) {
		    const ON_3dVector axis = direction ? ellipse.plane.yaxis : ellipse.plane.xaxis;
		    long double projection = 0.0L;
		    for (int d = 0; d < 3; ++d)
			projection += (static_cast<long double>(point[d]) / point.w -
			    ellipse.plane.origin[d]) * axis[d];
		    controls[i][direction] = projection / ellipse.radius[direction];
		}
	    }
	    BooleanQuadraticRadiusBounds radius;
	    if (!radius.Bound(controls, weights, degree))
		return false;
	    const long double allowance = error + normalization_guard * (radius.magnitude + 1.0L);
	    // The implicit radius is dimensionless. Its uncertainty can
	    // move the ellipse most along its major axis; bound that
	    // displacement before accepting a soft sign at a contact.
	    if (allowance >= 1.0L || roundoff +
		std::max(ellipse.radius[0], ellipse.radius[1]) * allowance >
		resolution * (1.0 + normalization_guard))
		return false;
	    const bool inner = radius.upper <= 1.0L + allowance;
	    const bool outer = radius.lower >= 1.0L - allowance;
	    if (inner != outer) {
		result = inner;
		return true;
	    }
	    // An entire span in the uncertainty band cannot distinguish
	    // coincidence from separation. Otherwise refine the bound.
	    if ((inner && outer) || depth >= BOOLEAN_LOOP_MAXIMUM_DEPTH)
		return false;
	    ON_BezierCurve a, b;
	    bool left = false, right = false;
	    if (!piece.Split(0.5, a, b) || !self(self, a, depth + 1, left) ||
		!self(self, b, depth + 1, right) || left != right)
		return false;
	    result = left;
	    return true;
	};
	bool first = true;
	return for_each_boolean_bezier_span(nurbs, [&](const ON_BezierCurve &piece) {
	    bool value = false;
	    if (!classify(classify, piece, 0, value) || (!first && value != inside))
		return false;
	    inside = value;
	    first = false;
	    return true;
	}) && !first;
    }
};

#endif
