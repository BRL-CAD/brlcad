/*                        S K E T C H _ T E S S . C P P
 * BRL-CAD
 *
 * Copyright (c) 2012-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @addtogroup primitives */
/** @{ */
/** @file primitives/sketch/sketch_tess.cpp
 *
 * Sketch area and Bezier bounds calculations.
 */
/** @} */

#include "common.h"

#include <vector>

#include "raytrace.h"
#include "rt/geom.h"
#include "vmath.h"


static long double
binomial_coefficient(int n, int k)
{
    long double coefficient = 1.0L;
    int factor;

    if (k < 0 || k > n)
	return 0.0L;
    if (k > n - k)
	k = n - k;
    for (factor = 1; factor <= k; factor++)
	coefficient *= (long double)(n - k + factor) / factor;
    return coefficient;
}


static fastf_t
bezier_twice_area(const struct rt_sketch_internal *sketch,
	const struct bezier_seg *segment)
{
    const int degree = segment->degree;
    long double integral = 0.0L;
    int control_index;
    int derivative_index;

    /* Green's theorem gives twice the signed area as integral(x dy - y dx).
     * A degree-n Bernstein curve and its degree-(n-1) derivative have an
     * exactly integrable Bernstein product, yielding the coefficient below. */
    for (control_index = 0; control_index <= degree; control_index++) {
	const point2d_t *control = &sketch->verts[
	    segment->ctl_points[control_index]];
	for (derivative_index = 0; derivative_index < degree;
		derivative_index++) {
	    const point2d_t *derivative_start = &sketch->verts[
		segment->ctl_points[derivative_index]];
	    const point2d_t *derivative_end = &sketch->verts[
		segment->ctl_points[derivative_index + 1]];
	    const long double product_integral =
		binomial_coefficient(degree, control_index) *
		binomial_coefficient(degree - 1, derivative_index) /
		(2.0L * degree * binomial_coefficient(2 * degree - 1,
		control_index + derivative_index));
	    const long double derivative_x = degree *
		((*derivative_end)[X] - (*derivative_start)[X]);
	    const long double derivative_y = degree *
		((*derivative_end)[Y] - (*derivative_start)[Y]);

	    integral += ((*control)[X] * derivative_y -
		(*control)[Y] * derivative_x) * product_integral;
	}
    }
    return (fastf_t)integral;
}


static fastf_t
arc_twice_area(const struct rt_sketch_internal *sketch,
	const struct carc_seg *segment)
{
    const point2d_t *start = &sketch->verts[segment->start];
    const point2d_t *end = &sketch->verts[segment->end];
    point2d_t center;
    fastf_t radius;
    fastf_t start_angle;
    fastf_t end_angle;
    fastf_t angle;

    if (segment->radius < 0.0) {
	fastf_t radius_vector[2];
	V2MOVE(center, *end);
	V2SUB2(radius_vector, *start, center);
	radius = MAGNITUDE2(radius_vector);
	angle = segment->orientation ? -M_2PI : M_2PI;
    } else {
	point2d_t midpoint;
	vect2d_t chord;
	vect2d_t offset_direction;
	fastf_t half_chord_sq;
	fastf_t offset;
	fastf_t direction_length;

	V2SUB2(chord, *end, *start);
	V2SCALE(chord, chord, 0.5);
	half_chord_sq = MAG2SQ(chord);
	radius = segment->radius;
	if (radius <= 0.0 || radius * radius < half_chord_sq)
	    return V2CROSS(*start, *end);
	V2ADD2(midpoint, *start, chord);
	V2SET(offset_direction, -chord[Y], chord[X]);
	direction_length = MAGNITUDE2(offset_direction);
	if (direction_length <= SMALL_FASTF)
	    return 0.0;
	offset = sqrt(radius * radius - half_chord_sq) / direction_length;
	if (!segment->center_is_left)
	    offset = -offset;
	V2JOIN1(center, midpoint, offset, offset_direction);
	start_angle = atan2((*start)[Y] - center[Y],
	    (*start)[X] - center[X]);
	end_angle = atan2((*end)[Y] - center[Y],
	    (*end)[X] - center[X]);
	if (segment->orientation) {
	    while (end_angle > start_angle)
		end_angle -= M_2PI;
	} else {
	    while (end_angle < start_angle)
		end_angle += M_2PI;
	}
	angle = end_angle - start_angle;
    }

    /* This is the same Green integral evaluated analytically for
     * center + radius(cos(theta), sin(theta)); its sign follows traversal. */
    start_angle = atan2((*start)[Y] - center[Y],
	(*start)[X] - center[X]);
    end_angle = start_angle + angle;
    return radius * (center[X] * (sin(end_angle) - sin(start_angle)) +
	center[Y] * (cos(start_angle) - cos(end_angle))) +
	radius * radius * angle;
}


static void
split_scalar_bezier(const std::vector<fastf_t> &values,
	std::vector<fastf_t> &left, std::vector<fastf_t> &right)
{
    const size_t degree = values.size() - 1;
    std::vector<fastf_t> work(values);

    /* Midpoint de Casteljau subdivision preserves Bernstein form on each
     * half interval, so their control ranges remain conservative bounds. */
    left[0] = work[0];
    right[degree] = work[degree];
    for (size_t level = 1; level <= degree; level++) {
	for (size_t control_index = 0; control_index <= degree - level;
		control_index++)
	    work[control_index] = 0.5 *
		(work[control_index] + work[control_index + 1]);
	left[level] = work[0];
	right[degree - level] = work[degree - level];
    }
}


static void
store_parameter(std::vector<fastf_t> &parameters, fastf_t parameter)
{
    const fastf_t parameter_tolerance = 1.0e-12;

    for (size_t index = 0; index < parameters.size(); index++)
	if (fabs(parameters[index] - parameter) <= parameter_tolerance)
	    return;
    parameters.push_back(parameter);
}


static void
bezier_scalar_roots(const std::vector<fastf_t> &values, fastf_t begin,
	fastf_t end, int depth, fastf_t zero_tolerance,
	std::vector<fastf_t> &parameters)
{
    const int maximum_depth = 64;
    const fastf_t parameter_tolerance = 1.0e-12;
    fastf_t minimum = values[0];
    fastf_t maximum = values[0];

    /* A Bernstein polynomial lies in its control-value range.  Reject a
     * one-sided range; otherwise subdivide until the candidate root is
     * isolated to parameter tolerance.  Bounds need root locations, not
     * multiplicities, so coincident candidates are merged by the caller. */
    for (size_t index = 1; index < values.size(); index++) {
	minimum = FMIN(minimum, values[index]);
	maximum = FMAX(maximum, values[index]);
    }
    if (minimum > zero_tolerance || maximum < -zero_tolerance)
	return;
    if (fabs(values.front()) <= zero_tolerance)
	store_parameter(parameters, begin);
    if (fabs(values.back()) <= zero_tolerance)
	store_parameter(parameters, end);
    if (minimum >= -zero_tolerance || maximum <= zero_tolerance)
	return;
    if (depth >= maximum_depth || end - begin <= parameter_tolerance) {
	store_parameter(parameters, 0.5 * (begin + end));
	return;
    }

    std::vector<fastf_t> left(values.size());
    std::vector<fastf_t> right(values.size());
    const fastf_t midpoint = 0.5 * (begin + end);
    split_scalar_bezier(values, left, right);
    bezier_scalar_roots(left, begin, midpoint, depth + 1,
	zero_tolerance, parameters);
    bezier_scalar_roots(right, midpoint, end, depth + 1,
	zero_tolerance, parameters);
}


struct sketch_bezier_point {
    point2d_t coordinates;
};


static void
evaluate_bezier(const std::vector<sketch_bezier_point> &controls,
	fastf_t parameter, point2d_t point)
{
    std::vector<sketch_bezier_point> work(controls);
    const size_t degree = controls.size() - 1;

    for (size_t level = 1; level <= degree; level++) {
	for (size_t control_index = 0; control_index <= degree - level;
		control_index++) {
	    work[control_index].coordinates[X] =
		(1.0 - parameter) *
		work[control_index].coordinates[X] +
		parameter * work[control_index + 1].coordinates[X];
	    work[control_index].coordinates[Y] =
		(1.0 - parameter) *
		work[control_index].coordinates[Y] +
		parameter * work[control_index + 1].coordinates[Y];
	}
    }
    V2MOVE(point, work[0].coordinates);
}


extern "C" int
rt_sketch_bezier_bounds(fastf_t *bounds,
	const struct rt_sketch_internal *sketch,
	const struct bezier_seg *segment)
{
    std::vector<sketch_bezier_point> controls;
    std::vector<fastf_t> parameters;
    int control_index;

    if (!bounds || !sketch || !segment || segment->degree < 1 ||
	!segment->ctl_points)
	return 0;
    controls.resize((size_t)segment->degree + 1);
    for (control_index = 0; control_index <= segment->degree;
	    control_index++) {
	const int vertex_index = segment->ctl_points[control_index];
	if (vertex_index < 0 || (size_t)vertex_index >= sketch->vert_count)
	    return 0;
	V2MOVE(controls[control_index].coordinates,
	    sketch->verts[vertex_index]);
    }

    /* Coordinate extrema occur only at the curve endpoints or where the
     * corresponding derivative coordinate is zero.  Evaluating exactly
     * those parameters produces tighter bounds than the control hull. */
    store_parameter(parameters, 0.0);
    store_parameter(parameters, 1.0);
    for (int coordinate = X; coordinate <= Y; coordinate++) {
	std::vector<fastf_t> derivative(segment->degree);
	fastf_t derivative_scale = 0.0;
	for (control_index = 0; control_index < segment->degree;
		control_index++) {
	    derivative[control_index] = segment->degree *
		(controls[control_index + 1].coordinates[coordinate] -
		 controls[control_index].coordinates[coordinate]);
	    derivative_scale = FMAX(derivative_scale,
		fabs(derivative[control_index]));
	}
	const fastf_t zero_tolerance = 64.0 * DBL_EPSILON *
	    FMAX(derivative_scale, 1.0) * segment->degree;
	bezier_scalar_roots(derivative, 0.0, 1.0, 0,
	    zero_tolerance, parameters);
    }

    for (size_t parameter_index = 0;
	    parameter_index < parameters.size(); parameter_index++) {
	point2d_t point;
	evaluate_bezier(controls, parameters[parameter_index], point);
	V_MIN(bounds[0], point[X]);
	V_MAX(bounds[1], point[X]);
	V_MIN(bounds[2], point[Y]);
	V_MAX(bounds[3], point[Y]);
    }
    return 1;
}


extern "C" void
rt_sketch_surf_area(fastf_t *area, const struct rt_db_internal *ip)
{
    const struct rt_sketch_internal *sketch;
    fastf_t twice_area = 0.0;
    size_t segment_index;

    if (!area || !ip)
	return;
    *area = 0.0;
    RT_CK_DB_INTERNAL(ip);
    sketch = (const struct rt_sketch_internal *)ip->idb_ptr;
    RT_SKETCH_CK_MAGIC(sketch);

    for (segment_index = 0; segment_index < sketch->curve.count;
	    segment_index++) {
	const uint32_t *magic =
	    (const uint32_t *)sketch->curve.segment[segment_index];
	const fastf_t direction = sketch->curve.reverse &&
	    sketch->curve.reverse[segment_index] ? -1.0 : 1.0;

	switch (*magic) {
	    case CURVE_LSEG_MAGIC: {
		const struct line_seg *line = (const struct line_seg *)magic;
		twice_area += direction * V2CROSS(sketch->verts[line->start],
		    sketch->verts[line->end]);
		break;
	    }
	    case CURVE_CARC_MAGIC:
		twice_area += direction * arc_twice_area(sketch,
		    (const struct carc_seg *)magic);
		break;
	    case CURVE_BEZIER_MAGIC:
		twice_area += direction * bezier_twice_area(sketch,
		    (const struct bezier_seg *)magic);
		break;
	    case CURVE_NURB_MAGIC:
	    default:
		break;
	}
    }
    *area = 0.5 * fabs(twice_area);
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
