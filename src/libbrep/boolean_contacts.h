/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_BOOLEAN_CONTACTS_H
#define LIBBREP_BOOLEAN_CONTACTS_H

#include "common.h"
#include <algorithm>
#include <cmath>
#include <utility>
#include "brep.h"
#include "bg/bezier.h"
#include "boolean_topology.h"

namespace conic_contacts {
inline bool
intersect(const ON_Curve &a, const ON_Curve &b, double tolerance, ON_SimpleArray<ON_X_EVENT> &events)
{
    if (a.Dimension() != 2 || b.Dimension() != 2)
	return false;
    if (a.Degree() == 1 && b.Degree() == 2) {
	ON_SimpleArray<ON_X_EVENT> swapped;
	if (!intersect(b, a, tolerance, swapped))
	    return false;
	for (int i = 0; i < swapped.Count(); ++i)
	    for (int end : {0, 1}) {
		std::swap(swapped[i].m_a[end], swapped[i].m_b[end]);
		std::swap(swapped[i].m_A[end], swapped[i].m_B[end]);
	    }
	events.Append(swapped.Count(), swapped.Array());
	return true;
    }
    ON_NurbsCurve forms[2];
    if (a.GetNurbForm(forms[0]) != 1 || b.GetNurbForm(forms[1]) != 1 || forms[0].Degree() != 2 ||
        forms[0].CVCount() != 3 || forms[0].SpanCount() != 1 ||
        (forms[1].Degree() != 1 && forms[1].Degree() != 2) || forms[1].CVCount() != forms[1].Degree() + 1 ||
        forms[1].SpanCount() != 1)
	return false;
    // A single unclamped B-spline span has different Bernstein
    // controls. Its raw CVs cannot supply this implicit conic.
    if (!forms[0].IsClamped() || !forms[1].IsClamped())
	return false;
    double controls[2][3][3]{};
    for (int side : {0, 1})
	for (int i = 0; i < forms[side].CVCount(); ++i) {
	    ON_4dPoint point;
	    if (!forms[side].GetCV(i, point) || !point.IsValid())
		return false;
	    controls[side][i][0] = point.x;
	    controls[side][i][1] = point.y;
	    controls[side][i][2] = point.w;
	}
    bg_conic_contacts contacts{};
    if (!bg_bezier2d_conic_intersect(&contacts, controls[0], controls[1], forms[1].Degree(), tolerance))
	return false;
    ON_SimpleArray<ON_X_EVENT> staged;
    for (size_t i = 0; i < contacts.count; ++i) {
	ON_X_EVENT event;
	event.m_type = ON_X_EVENT::ccx_point;
	event.m_a[0] = event.m_a[1] = boolean_span_parameter(a.Domain(), contacts.parameters[i][0]);
	event.m_b[0] = event.m_b[1] = boolean_span_parameter(b.Domain(), contacts.parameters[i][1]);
	event.m_A[0] = event.m_A[1] = a.PointAt(event.m_a[0]);
	event.m_B[0] = event.m_B[1] = b.PointAt(event.m_b[0]);
	if (!event.m_A[0].IsValid() || !event.m_B[0].IsValid() ||
	    event.m_A[0].DistanceTo(event.m_B[0]) > tolerance)
	    return false;
	staged.Append(event);
    }
    events.Append(staged.Count(), staged.Array());
    return true;
}
}

namespace linear_contacts {

// Keep the native rational parameter while comparing geometric positions.
// Endpoint witnesses belong to the restricted interval, not a new curve
// produced by trimming and rounding its control points.
inline bool
intersect(const ON_Curve &a,
    const ON_Interval &first,
    const ON_Curve &b,
    const ON_Interval &second,
    double tolerance,
    ON_SimpleArray<ON_X_EVENT> &events)
{
    if (!(tolerance > 0.0) || !std::isfinite(tolerance) || a.Dimension() != 2 || b.Dimension() != 2 ||
        a.Degree() != 1 || b.Degree() != 1 || !first.IsIncreasing() || !second.IsIncreasing() ||
        !a.Domain().Includes(first) || !b.Domain().Includes(second))
	return false;
    const ON_Curve *curves[] = {&a, &b};
    const ON_Interval ranges[] = {first, second};
    ON_NurbsCurve forms[2];
    double weights[2][2];
    ON_3dPoint points[4];
    for (int side : {0, 1}) {
	if (curves[side]->GetNurbForm(forms[side]) != 1 || forms[side].CVCount() != 2 ||
	    forms[side].SpanCount() != 1)
	    return false;
	for (int end : {0, 1}) {
	    weights[side][end] = forms[side].Weight(end);
	    points[2 * side + end] = curves[side]->PointAt(ranges[side][end]);
	    if (!(weights[side][end] > 0.0) || !std::isfinite(weights[side][end]) ||
	        !points[2 * side + end].IsValid())
		return false;
	}
    }
    const double lengths[] = {points[0].DistanceTo(points[1]), points[2].DistanceTo(points[3])};
    const int carrier = lengths[0] >= lengths[1] ? 0 : 1;
    const double length = lengths[carrier];
    if (!(length > tolerance))
	return false;
    const auto origin = points[2 * carrier];
    ON_3dVector axis = points[2 * carrier + 1] - origin;
    if (!axis.Unitize())
	return false;
    double coordinate[4];
    // Reserve the rest of the contact budget for the opposite support
    // and for the two independently evaluated native endpoints.
    const double radius = 0.25 * tolerance;
    for (int i = 0; i < 4; ++i) {
	coordinate[i] = (points[i] - origin) * axis;
	if ((points[i] - (origin + coordinate[i] * axis)).Length() > radius)
	    return false;
    }
    const int low_a = coordinate[0] <= coordinate[1] ? 0 : 1;
    const int low_b = coordinate[2] <= coordinate[3] ? 2 : 3;
    const int high_a = 1 - low_a, high_b = 5 - low_b;
    const int lower = coordinate[low_a] >= coordinate[low_b] ? low_a : low_b;
    const int upper = coordinate[high_a] <= coordinate[high_b] ? high_a : high_b;
    const double overlap = coordinate[upper] - coordinate[lower];
    if (overlap < -tolerance)
	return true;
    const bool point_contact = overlap <= tolerance;
    const auto parameter = [&](int side, const ON_3dPoint &point, int witness, double &value) {
	if (witness >= 0 && witness / 2 == side) {
	    value = ranges[side][witness % 2];
	    return true;
	}
	const auto start = curves[side]->PointAtStart(), finish = curves[side]->PointAtEnd();
	const auto direction = finish - start;
	long double numerator = 0.0L, denominator = 0.0L;
	for (int i = 0; i < 3; ++i) {
	    numerator += static_cast<long double>(point[i] - start[i]) * direction[i];
	    denominator += static_cast<long double>(direction[i]) * direction[i];
	}
	if (!(denominator > 0.0L) || !std::isfinite(denominator))
	    return false;
	const long double fraction = std::clamp(numerator / denominator, 0.0L, 1.0L);
	const long double divisor = (1.0L - fraction) * weights[side][1] + fraction * weights[side][0];
	if (!(divisor > 0.0L) || !std::isfinite(divisor))
	    return false;
	const long double native = fraction * weights[side][0] / divisor;
	const double result = boolean_span_parameter(curves[side]->Domain(), static_cast<double>(native));
	if (!std::isfinite(result))
	    return false;
	value = std::clamp(result, ranges[side].Min(), ranges[side].Max());
	return true;
    };
    ON_X_EVENT event;
    event.m_type = point_contact ? ON_X_EVENT::ccx_point : ON_X_EVENT::ccx_overlap;
    for (int end : {0, 1}) {
	const int witness = point_contact ? -1 : end ? upper : lower;
	const auto point =
	    point_contact ? origin + (0.5 * (coordinate[lower] + coordinate[upper])) * axis : points[witness];
	if (!parameter(0, point, witness, event.m_a[end]) || !parameter(1, point, witness, event.m_b[end]))
	    return false;
	event.m_A[end] = a.PointAt(event.m_a[end]);
	event.m_B[end] = b.PointAt(event.m_b[end]);
	if (event.m_A[end].DistanceTo(event.m_B[end]) > tolerance)
	    return false;
    }
    if (!point_contact && (event.m_a[0] > event.m_a[1])) {
	std::swap(event.m_a[0], event.m_a[1]);
	std::swap(event.m_b[0], event.m_b[1]);
	std::swap(event.m_A[0], event.m_A[1]);
	std::swap(event.m_B[0], event.m_B[1]);
    }
    if (!point_contact && (!(event.m_a[1] > event.m_a[0]) || !(fabs(event.m_b[1] - event.m_b[0]) > 0.0)))
	return false;
    events.Append(event);
    return true;
}
}

#endif /* LIBBREP_BOOLEAN_CONTACTS_H */
