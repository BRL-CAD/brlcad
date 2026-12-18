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
#include "rt/primitives/sketch.h"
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
bezier_span_polynomial_twice_area(
	const struct rt_sketch_bezier_span *span)
{
    const int degree = span->degree;
    long double integral = 0.0L;

    for (int control_index = 0; control_index <= degree;
	    control_index++) {
	for (int derivative_index = 0; derivative_index < degree;
		derivative_index++) {
	    const long double product_integral =
		binomial_coefficient(degree, control_index) *
		binomial_coefficient(degree - 1, derivative_index) /
		(2.0L * degree * binomial_coefficient(2 * degree - 1,
		control_index + derivative_index));
	    const long double derivative_x = degree *
		(span->ctl_points[derivative_index + 1][X] -
		 span->ctl_points[derivative_index][X]);
	    const long double derivative_y = degree *
		(span->ctl_points[derivative_index + 1][Y] -
		 span->ctl_points[derivative_index][Y]);

	    integral += (span->ctl_points[control_index][X] *
		derivative_y - span->ctl_points[control_index][Y] *
		derivative_x) * product_integral;
	}
    }
    return (fastf_t)integral;
}


struct sketch_homogeneous_point {
    fastf_t coordinates[3];
};


static fastf_t
rational_bezier_area_integrand(
	const struct rt_sketch_bezier_span *span, fastf_t parameter,
	struct sketch_homogeneous_point *work)
{
    for (int control_index = 0; control_index <= span->degree;
	    control_index++) {
	const fastf_t weight = span->weights[control_index];
	work[control_index].coordinates[X] =
	    span->ctl_points[control_index][X] * weight;
	work[control_index].coordinates[Y] =
	    span->ctl_points[control_index][Y] * weight;
	work[control_index].coordinates[Z] = weight;
    }
    for (int level = 1; level < span->degree; level++) {
	for (int control_index = 0;
		control_index <= span->degree - level; control_index++) {
	    for (int coordinate = X; coordinate <= Z; coordinate++)
		work[control_index].coordinates[coordinate] =
		    (1.0 - parameter) *
		    work[control_index].coordinates[coordinate] +
		    parameter *
		    work[control_index + 1].coordinates[coordinate];
	}
    }
    fastf_t homogeneous[3];
    fastf_t derivative[3];
    for (int coordinate = X; coordinate <= Z; coordinate++) {
	homogeneous[coordinate] = (1.0 - parameter) *
	    work[0].coordinates[coordinate] + parameter *
	    work[1].coordinates[coordinate];
	derivative[coordinate] = span->degree *
	    (work[1].coordinates[coordinate] -
	     work[0].coordinates[coordinate]);
    }
    /* For p = (X/W, Y/W), the W' terms cancel in x*y' - y*x'. */
    return (homogeneous[X] * derivative[Y] -
	homogeneous[Y] * derivative[X]) /
	(homogeneous[Z] * homogeneous[Z]);
}


static fastf_t
adaptive_area_integral(const struct rt_sketch_bezier_span *span,
	fastf_t begin, fastf_t end, fastf_t begin_value,
	fastf_t midpoint_value, fastf_t end_value, fastf_t whole,
	fastf_t tolerance, int depth,
	struct sketch_homogeneous_point *work)
{
    const fastf_t midpoint = 0.5 * (begin + end);
    const fastf_t left_midpoint = 0.5 * (begin + midpoint);
    const fastf_t right_midpoint = 0.5 * (midpoint + end);
    const fastf_t left_midpoint_value =
	rational_bezier_area_integrand(span, left_midpoint, work);
    const fastf_t right_midpoint_value =
	rational_bezier_area_integrand(span, right_midpoint, work);
    const fastf_t left = (midpoint - begin) / 6.0 *
	(begin_value + 4.0 * left_midpoint_value + midpoint_value);
    const fastf_t right = (end - midpoint) / 6.0 *
	(midpoint_value + 4.0 * right_midpoint_value + end_value);
    const fastf_t difference = left + right - whole;

    /* Adaptive Simpson comparison supplies a fourth-order error estimate;
     * Richardson correction divides the split/whole difference by 15. */
    if (depth <= 0 || fabs(difference) <= 15.0 * tolerance)
	return left + right + difference / 15.0;
    return adaptive_area_integral(span, begin, midpoint, begin_value,
	left_midpoint_value, midpoint_value, left, 0.5 * tolerance,
	depth - 1, work) +
	adaptive_area_integral(span, midpoint, end, midpoint_value,
	    right_midpoint_value, end_value, right, 0.5 * tolerance,
	    depth - 1, work);
}


static fastf_t
bezier_span_twice_area(const struct rt_sketch_bezier_span *span)
{
    const fastf_t integration_tolerance = 1.0e-12;
    const int maximum_depth = 20;

    if (!span->weights)
	return bezier_span_polynomial_twice_area(span);
    std::vector<sketch_homogeneous_point> work(
	(size_t)span->degree + 1);
    const fastf_t begin_value = rational_bezier_area_integrand(span, 0.0,
	work.data());
    const fastf_t midpoint_value = rational_bezier_area_integrand(span, 0.5,
	work.data());
    const fastf_t end_value = rational_bezier_area_integrand(span, 1.0,
	work.data());
    const fastf_t whole = (begin_value + 4.0 * midpoint_value +
	end_value) / 6.0;
    return adaptive_area_integral(span, 0.0, 1.0, begin_value,
	midpoint_value, end_value, whole,
	integration_tolerance * FMAX(1.0, fabs(whole)), maximum_depth,
	work.data());
}


extern "C" int
rt_sketch_arc_parameters(point2d_t center, fastf_t *radius,
    fastf_t *start_angle,
    fastf_t *sweep_angle, const struct rt_sketch_internal *sketch,
    const struct carc_seg *segment)
{
    if (!center || !radius || !start_angle || !sweep_angle || !sketch ||
	!sketch->verts || !segment || segment->start < 0 ||
	segment->end < 0 || (size_t)segment->start >= sketch->vert_count ||
	(size_t)segment->end >= sketch->vert_count ||
	!isfinite(segment->radius))
	return 0;
    const point2d_t *start = &sketch->verts[segment->start];
    const point2d_t *end = &sketch->verts[segment->end];
    if (!isfinite((*start)[X]) || !isfinite((*start)[Y]) ||
	!isfinite((*end)[X]) || !isfinite((*end)[Y]))
	return 0;
    fastf_t end_angle;

    if (segment->radius < 0.0) {
	fastf_t radius_vector[2];
	V2MOVE(center, *end);
	V2SUB2(radius_vector, *start, center);
	*radius = MAGNITUDE2(radius_vector);
	*sweep_angle = segment->orientation ? -M_2PI : M_2PI;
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
	*radius = segment->radius;
	if (*radius <= 0.0 || *radius * *radius < half_chord_sq)
	    return false;
	V2ADD2(midpoint, *start, chord);
	V2SET(offset_direction, -chord[Y], chord[X]);
	direction_length = MAGNITUDE2(offset_direction);
	if (direction_length <= SMALL_FASTF)
	    return false;
	offset = sqrt(*radius * *radius - half_chord_sq) / direction_length;
	if (!segment->center_is_left)
	    offset = -offset;
	V2JOIN1(center, midpoint, offset, offset_direction);
	*start_angle = atan2((*start)[Y] - center[Y],
	    (*start)[X] - center[X]);
	end_angle = atan2((*end)[Y] - center[Y],
	    (*end)[X] - center[X]);
	if (segment->orientation) {
	    while (end_angle > *start_angle)
		end_angle -= M_2PI;
	} else {
	    while (end_angle < *start_angle)
		end_angle += M_2PI;
	}
	*sweep_angle = end_angle - *start_angle;
    }

    *start_angle = atan2((*start)[Y] - center[Y],
	(*start)[X] - center[X]);
    return isfinite(*radius) && *radius > SMALL_FASTF;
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
    fastf_t angle;

    if (!rt_sketch_arc_parameters(center, &radius, &start_angle, &angle,
	    sketch,
	    segment))
	return V2CROSS(*start, *end);

    /* This is the same Green integral evaluated analytically for
     * center + radius(cos(theta), sin(theta)); its sign follows traversal. */
    const fastf_t end_angle = start_angle + angle;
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
rt_sketch_bezier_curve_free(struct rt_sketch_bezier_curve *curve)
{
    if (!curve)
	return;
    for (size_t span_index = 0; span_index < curve->count; span_index++) {
	if (curve->spans[span_index].ctl_points)
	    bu_free(curve->spans[span_index].ctl_points,
		"sketch Bezier controls");
	if (curve->spans[span_index].weights)
	    bu_free(curve->spans[span_index].weights,
		"sketch Bezier weights");
    }
    if (curve->spans)
	bu_free(curve->spans, "sketch Bezier spans");
    curve->count = 0;
    curve->spans = NULL;
}


static int
nurbs_to_beziers(struct rt_sketch_bezier_curve *result,
    const ON_NurbsCurve &nurbs)
{
    std::vector<ON_BezierCurve> beziers;

    /* Knot insertion is implicit in ConvertSpanToBezier.  Skip zero-width
     * knot intervals because they have no geometric image. */
    for (int span_index = 0;
	    span_index <= nurbs.CVCount() - nurbs.Order(); span_index++) {
	if (!(nurbs.Knot(span_index + nurbs.Order() - 2) <
		nurbs.Knot(span_index + nurbs.Order() - 1)))
	    continue;
	beziers.emplace_back();
	if (!nurbs.ConvertSpanToBezier(span_index, beziers.back()))
	    return -1;
    }
    if (beziers.empty())
	return -1;

    result->count = beziers.size();
    result->spans = (struct rt_sketch_bezier_span *)bu_calloc(
	result->count, sizeof(struct rt_sketch_bezier_span),
	"sketch Bezier spans");
    for (size_t span_index = 0; span_index < result->count;
	    span_index++) {
	const ON_BezierCurve &bezier = beziers[span_index];
	struct rt_sketch_bezier_span *span = &result->spans[span_index];
	fastf_t weight_scale = 1.0;

	span->degree = bezier.Degree();
	span->ctl_points = (point2d_t *)bu_calloc(
	    (size_t)span->degree + 1, sizeof(point2d_t),
	    "sketch Bezier controls");
	if (bezier.IsRational()) {
	    span->weights = (fastf_t *)bu_calloc(
		(size_t)span->degree + 1, sizeof(fastf_t),
		"sketch Bezier weights");
	    weight_scale = 0.0;
	    for (int control_index = 0; control_index <= span->degree;
		    control_index++) {
		ON_4dPoint control;
		if (!bezier.GetCV(control_index, control) ||
		    !isfinite(control.w) || control.w <= DBL_MIN) {
		    rt_sketch_bezier_curve_free(result);
		    return -1;
		}
		weight_scale = FMAX(weight_scale, control.w);
	    }
	}
	/* Convert homogeneous controls back to Euclidean points.  Uniform weight
	 * scaling leaves a rational curve unchanged, so normalize by the largest
	 * weight to keep later Bernstein calculations well scaled. */
	for (int control_index = 0; control_index <= span->degree;
		control_index++) {
	    ON_4dPoint control;
	    if (!bezier.GetCV(control_index, control) ||
		!isfinite(control.x) || !isfinite(control.y) ||
		!isfinite(control.w) || control.w <= DBL_MIN) {
		rt_sketch_bezier_curve_free(result);
		return -1;
	    }
	    V2SET(span->ctl_points[control_index], control.x / control.w,
		control.y / control.w);
	    if (span->weights)
		span->weights[control_index] = control.w / weight_scale;
	}
    }
    return 0;
}


extern "C" int
rt_sketch_nurb_to_beziers(struct rt_sketch_bezier_curve *result,
	const struct rt_sketch_internal *sketch,
	const struct nurb_seg *segment)
{
    const bool rational = segment &&
	RT_NURB_IS_PT_RATIONAL(segment->pt_type);

    if (!result)
	return -1;
    result->count = 0;
    result->spans = NULL;
    if (!sketch || !segment || segment->order < 2 ||
	segment->c_size < segment->order || !segment->ctl_points ||
	!segment->k.knots ||
	segment->k.k_size != segment->c_size + segment->order ||
	(rational && !segment->weights))
	return -1;
    for (int knot_index = 0; knot_index < segment->k.k_size;
	    knot_index++) {
	if (!isfinite(segment->k.knots[knot_index]) ||
	    (knot_index && segment->k.knots[knot_index] <
	    segment->k.knots[knot_index - 1]))
	    return -1;
    }
    if (!(segment->k.knots[segment->order - 1] <
	    segment->k.knots[segment->c_size]))
	return -1;

    /* A rational sketch stores the homogeneous numerators w*x and w*y in
     * its vertex table, with w in the parallel weights array. */
    ON_NurbsCurve nurbs(2, rational, segment->order, segment->c_size);
    for (int knot_index = 1; knot_index < segment->k.k_size - 1;
	    knot_index++)
	if (!nurbs.SetKnot(knot_index - 1, segment->k.knots[knot_index]))
	    return -1;
    for (int control_index = 0; control_index < segment->c_size;
	    control_index++) {
	const int vertex_index = segment->ctl_points[control_index];
	if (vertex_index < 0 || (size_t)vertex_index >= sketch->vert_count ||
	    !isfinite(sketch->verts[vertex_index][X]) ||
	    !isfinite(sketch->verts[vertex_index][Y]))
	    return -1;
	if (rational) {
	    const fastf_t weight = segment->weights[control_index];
	    double homogeneous[3] = {sketch->verts[vertex_index][X],
		sketch->verts[vertex_index][Y], weight};
	    if (!isfinite(weight) || weight <= DBL_MIN ||
		!nurbs.SetCV(control_index, ON::homogeneous_rational,
		    homogeneous))
		return -1;
	} else {
	    double point[2] = {sketch->verts[vertex_index][X],
		sketch->verts[vertex_index][Y]};
	    if (!nurbs.SetCV(control_index, ON::not_rational, point))
		return -1;
	}
    }
    if (!nurbs.IsValid())
	return -1;
    return nurbs_to_beziers(result, nurbs);
}


extern "C" int
rt_sketch_segment_to_beziers(struct rt_sketch_bezier_curve *result,
	const struct rt_sketch_internal *sketch, size_t segment_index)
{
    if (!result)
	return -1;
    result->count = 0;
    result->spans = NULL;
    if (!sketch || segment_index >= sketch->curve.count ||
	!sketch->curve.segment[segment_index])
	return -1;

    const uint32_t *magic =
	(const uint32_t *)sketch->curve.segment[segment_index];
    if (*magic == CURVE_NURB_MAGIC)
	return rt_sketch_nurb_to_beziers(result, sketch,
	    (const struct nurb_seg *)magic);

    result->count = 1;
    result->spans = (struct rt_sketch_bezier_span *)bu_calloc(1,
	sizeof(struct rt_sketch_bezier_span), "sketch Bezier spans");
    struct rt_sketch_bezier_span *span = result->spans;
    if (*magic == CURVE_LSEG_MAGIC) {
	const struct line_seg *line = (const struct line_seg *)magic;
	if (line->start < 0 || line->end < 0 ||
	    (size_t)line->start >= sketch->vert_count ||
	    (size_t)line->end >= sketch->vert_count)
	    goto fail;
	span->degree = 1;
	span->ctl_points = (point2d_t *)bu_calloc(2, sizeof(point2d_t),
	    "sketch Bezier controls");
	V2MOVE(span->ctl_points[0], sketch->verts[line->start]);
	V2MOVE(span->ctl_points[1], sketch->verts[line->end]);
	return 0;
    }
    if (*magic == CURVE_BEZIER_MAGIC) {
	const struct bezier_seg *bezier = (const struct bezier_seg *)magic;
	if (bezier->degree < 1 || !bezier->ctl_points)
	    goto fail;
	span->degree = bezier->degree;
	span->ctl_points = (point2d_t *)bu_calloc(
	    (size_t)span->degree + 1, sizeof(point2d_t),
	    "sketch Bezier controls");
	for (int control_index = 0; control_index <= span->degree;
		control_index++) {
	    const int vertex_index = bezier->ctl_points[control_index];
	    if (vertex_index < 0 ||
		(size_t)vertex_index >= sketch->vert_count)
		goto fail;
	    V2MOVE(span->ctl_points[control_index],
		sketch->verts[vertex_index]);
	}
	return 0;
    }
    if (*magic == CURVE_CARC_MAGIC) {
	const struct carc_seg *arc_segment = (const struct carc_seg *)magic;
	point2d_t center;
	fastf_t radius;
	fastf_t start_angle;
	fastf_t sweep_angle;
	if (arc_segment->start < 0 || arc_segment->end < 0 ||
	    (size_t)arc_segment->start >= sketch->vert_count ||
	    (size_t)arc_segment->end >= sketch->vert_count ||
	    !rt_sketch_arc_parameters(center, &radius, &start_angle,
		&sweep_angle,
		sketch, arc_segment))
	    goto fail;

	ON_Plane plane(ON_3dPoint(center[X], center[Y], 0.0),
	    ON_3dVector::ZAxis);
	ON_Circle circle(plane, radius);
	const fastf_t end_angle = start_angle + sweep_angle;
	ON_Interval interval(FMIN(start_angle, end_angle),
	    FMAX(start_angle, end_angle));
	ON_ArcCurve arc(ON_Arc(circle, interval));
	ON_NurbsCurve nurbs;
	if (arc.GetNurbForm(nurbs) <= 0 || !nurbs.IsValid())
	    goto fail;
	rt_sketch_bezier_curve_free(result);
	return nurbs_to_beziers(result, nurbs);
    }

fail:
    rt_sketch_bezier_curve_free(result);
    return -1;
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
	    case CURVE_NURB_MAGIC: {
		struct rt_sketch_bezier_curve curve = {0, NULL};
		if (!rt_sketch_nurb_to_beziers(&curve, sketch,
			(const struct nurb_seg *)magic)) {
		    for (size_t span_index = 0; span_index < curve.count;
			    span_index++)
			twice_area += direction *
			    bezier_span_twice_area(&curve.spans[span_index]);
		    rt_sketch_bezier_curve_free(&curve);
		}
		break;
	    }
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
