/* BRL-CAD
 *
 * Copyright (c) 2007-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_NURBS_CLOSEST_H
#define LIBBREP_NURBS_CLOSEST_H

#include <algorithm>
#include <cmath>
#include <limits>

#include "brep.h"


// Select a parameter bracket by distance to its chord. Refining
// only within that bracket avoids false convergence of Newton's
// method at a bracket endpoint. Both a single search and repeated
// Boolean projections must pick the same bracket, including ties.
class NurbsCurveBrackets {
    const ON_NurbsCurve &m_curve;
    ON_Interval m_domain;
    ON_Polyline m_points;
    double m_step = 0.0;

public:
    NurbsCurveBrackets(const ON_NurbsCurve &curve, const ON_Interval &domain)
	: m_curve(curve), m_domain(domain)
    {
	constexpr int minimum = 16;
	constexpr int samples_per_control_degree = 2;
	const int max_count = std::numeric_limits<int>::max() - 1;
	if (curve.Degree() < 1 || curve.CVCount() > max_count / samples_per_control_degree / curve.Degree())
	    return;
	const int count = std::max(minimum,
	    curve.CVCount() * curve.Degree() * samples_per_control_degree);
	m_step = 1.0 / count;
	m_points.Reserve(count + 1);
	for (int i = 0; i <= count; ++i)
	    m_points.Append(curve.PointAt(domain.ParameterAt(i * m_step)));
    }

    const ON_Polyline &Points() const { return m_points; }

    struct Nearest {
	const ON_3dPoint &target;
	ON_3dPoint point = ON_3dPoint::UnsetPoint;
	double squared_distance = std::numeric_limits<double>::max();
	int end = 0;

	explicit Nearest(const ON_3dPoint &p) : target(p) {}

	// Segments are visited in curve order. Retain the first tie.
	void Consider(const ON_Polyline &points, int i)
	{
	    if (!points[i - 1].IsValid() || !points[i].IsValid())
		return;
	    const ON_Line segment(points[i - 1], points[i]);
	    double fraction = 0.0;
	    if (!segment.ClosestPointTo(target, &fraction) || !std::isfinite(fraction))
		return;
	    const ON_3dPoint candidate = segment.PointAt(std::clamp(fraction, 0.0, 1.0));
	    const double distance = (candidate - target).LengthSquared();
	    if (distance < squared_distance) {
		squared_distance = distance;
		end = i;
		point = candidate;
	    }
	}
    };

    bool Refine(const Nearest &nearest, double &parameter, double maximum_distance = 0.0) const
    {
	if (!nearest.end)
	    return false;
	constexpr int iterations = 80;
	const double d1 = m_domain.ParameterAt((nearest.end - 1) * m_step);
	const double d2 = m_domain.ParameterAt(nearest.end * m_step);
	const double golden_ratio_conjugate = 0.5 * (std::sqrt(5.0) - 1.0);
	const auto distance_squared = [this, &nearest](double t) {
	    const ON_3dPoint point = m_curve.PointAt(t);
	    return point.IsValid() ? (point - nearest.target).LengthSquared() :
		std::numeric_limits<double>::max();
	};

	double left = d1;
	double right = d2;
	double left_interior = right -
	    golden_ratio_conjugate * (right - left);
	double right_interior = left +
	    golden_ratio_conjugate * (right - left);
	double left_distance = distance_squared(left_interior);
	double right_distance = distance_squared(right_interior);
	for (int iteration = 0; iteration < iterations; ++iteration) {
	    if (left_distance > right_distance) {
		left = left_interior;
		left_interior = right_interior;
		left_distance = right_distance;
		right_interior = left +
		    golden_ratio_conjugate * (right - left);
		right_distance = distance_squared(right_interior);
	    } else {
		right = right_interior;
		right_interior = left_interior;
		right_distance = left_distance;
		left_interior = right -
		    golden_ratio_conjugate * (right - left);
		left_distance = distance_squared(left_interior);
	    }
	}

	double best_parameter = left_distance <= right_distance ?
	    left_interior : right_interior;
	double best_distance_squared = std::min(left_distance, right_distance);
	const double endpoint_parameters[] = {d1, d2};
	for (double endpoint : endpoint_parameters) {
	    const double endpoint_distance = distance_squared(endpoint);
	    if (endpoint_distance < best_distance_squared) {
		best_parameter = endpoint;
		best_distance_squared = endpoint_distance;
	    }
	}
	if (!std::isfinite(best_distance_squared))
	    return false;
	parameter = best_parameter;
	return !(maximum_distance > 0.0 && std::sqrt(best_distance_squared) > maximum_distance);
    }
};


#endif /* LIBBREP_NURBS_CLOSEST_H */
