/*                           R E V O L V E . C
 * BRL-CAD
 *
 * Copyright (c) 1990-2026 United States Government as represented by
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
/** @file primitives/revolve/revolve.c
 *
 * Intersect a ray with an 'revolve' primitive object.
 *
 */
/** @} */

#include "common.h"

#include <stdio.h>
#include <string.h>
#include <math.h>

#include "vmath.h"
#include "bu/cv.h"
#include "bu/debug.h"
#include "bu/str.h"
#include "rt/db4.h"
#include "nmg.h"
#include "rt/geom.h"
#include "raytrace.h"
#include "../../librt_private.h"

/* local interface header */
#include "./revolve.h"


#define START_FACE_POS	-1
#define START_FACE_NEG	-2
#define END_FACE_POS	-3
#define END_FACE_NEG	-4
#define HORIZ_SURF_POS	-5
#define HORIZ_SURF_NEG	-6
#define PREPARED_SURF_BASE 1000000

#define MAX_HITS	64
#define REVOLVE_ROOT_INLINE_DEGREE 16
#define REVOLVE_ROOT_MAX_DEPTH 64
#define REVOLVE_ROOT_ITERATIONS 32
#define REVOLVE_ROOT_ZERO_SCALE 64.0


struct revolve_root_node {
    fastf_t begin;
    fastf_t end;
    int depth;
};


/* some sketch routines called here */
extern int rt_sketch_contains(struct rt_sketch_internal *, point2d_t);
extern void rt_sketch_bounds(struct rt_sketch_internal *, fastf_t *);
C_DECL void rt_revolve_free(struct soltab *);


static int
revolve_frame(vect_t x_unit, vect_t y_unit, vect_t z_unit,
    const struct rt_revolve_internal *revolve)
{
    VMOVE(z_unit, revolve->axis3d);
    if (MAGNITUDE(z_unit) <= RT_LEN_TOL)
	return -1;
    VUNITIZE(z_unit);

    /* The start vector defines a radial direction.  Project it into the
     * plane normal to the axis so malformed non-orthogonal inputs cannot
     * produce a skewed ray-tracing frame. */
    VCROSS(y_unit, z_unit, revolve->r);
    if (MAGNITUDE(y_unit) <= RT_LEN_TOL)
	return -1;
    VUNITIZE(y_unit);
    VCROSS(x_unit, y_unit, z_unit);
    VUNITIZE(x_unit);
    return 0;
}


static int
revolve_valid(const struct rt_revolve_internal *revolve)
{
    if (!revolve->skt || revolve->skt->vert_count < 1 ||
	!revolve->skt->verts || !isfinite(revolve->ang) ||
	ZERO(revolve->ang) || !isfinite(revolve->v3d[X]) ||
	!isfinite(revolve->v3d[Y]) || !isfinite(revolve->v3d[Z]) ||
	!isfinite(revolve->axis3d[X]) || !isfinite(revolve->axis3d[Y]) ||
	!isfinite(revolve->axis3d[Z]) || !isfinite(revolve->r[X]) ||
	!isfinite(revolve->r[Y]) || !isfinite(revolve->r[Z]))
	return 0;

    for (size_t vertex_index = 0;
	    vertex_index < revolve->skt->vert_count; ++vertex_index)
	if (!isfinite(revolve->skt->verts[vertex_index][X]) ||
		!isfinite(revolve->skt->verts[vertex_index][Y]))
	    return 0;

    return !rt_check_curve(&revolve->skt->curve, revolve->skt, 0);
}


static void
include_value(fastf_t value, fastf_t *minimum, fastf_t *maximum)
{
    if (value < *minimum)
	*minimum = value;
    if (value > *maximum)
	*maximum = value;
}


static int
opposite_signs(fastf_t first, fastf_t second, fastf_t tolerance)
{
    return (first < -tolerance && second > tolerance) ||
	(first > tolerance && second < -tolerance);
}


static int
bernstein_sign_changes(const fastf_t *values, int degree,
    fastf_t tolerance)
{
    int changes = 0;
    int previous_sign = 0;

    for (int control_index = 0; control_index <= degree; ++control_index) {
	int sign = 0;
	if (values[control_index] < -tolerance)
	    sign = -1;
	else if (values[control_index] > tolerance)
	    sign = 1;
	if (!sign)
	    continue;
	if (previous_sign && sign != previous_sign)
	    changes++;
	previous_sign = sign;
    }
    return changes;
}


static void
bernstein_split(const fastf_t *values, int degree, fastf_t *left,
    fastf_t *right, fastf_t *work)
{
    for (int control_index = 0; control_index <= degree; ++control_index)
	work[control_index] = values[control_index];
    left[0] = work[0];
    right[degree] = work[degree];
    for (int level = 1; level <= degree; ++level) {
	for (int control_index = 0;
		control_index <= degree - level; ++control_index)
	    work[control_index] = 0.5 *
		(work[control_index] + work[control_index + 1]);
	left[level] = work[0];
	right[degree - level] = work[degree - level];
    }
}


static fastf_t
bernstein_evaluate(const fastf_t *values, int degree, fastf_t parameter,
    fastf_t *derivative, fastf_t *work)
{
    fastf_t derivative_value = 0.0;
    if (derivative && degree > 0) {
	for (int index = 0; index < degree; ++index)
	    work[index] = degree * (values[index + 1] - values[index]);
	for (int level = 1; level < degree; ++level)
	    for (int index = 0; index < degree - level; ++index)
		work[index] = (1.0 - parameter) * work[index] +
		    parameter * work[index + 1];
	derivative_value = work[0];
    }
    for (int index = 0; index <= degree; ++index)
	work[index] = values[index];
    for (int level = 1; level <= degree; ++level)
	for (int index = 0; index <= degree - level; ++index)
	    work[index] = (1.0 - parameter) * work[index] +
		parameter * work[index + 1];
    if (derivative)
	*derivative = derivative_value;
    return work[0];
}


static fastf_t
refine_bernstein_root(const fastf_t *controls, int degree, fastf_t begin,
    fastf_t end, fastf_t begin_value, fastf_t zero_tolerance,
    fastf_t *work)
{
    fastf_t parameter = 0.5 * (begin + end);

    for (int iteration = 0; iteration < REVOLVE_ROOT_ITERATIONS;
	    ++iteration) {
	fastf_t derivative;
	fastf_t next_parameter;
	const fastf_t value = bernstein_evaluate(controls, degree,
	    parameter, &derivative, work);
	if (fabs(value) <= zero_tolerance)
	    return parameter;
	if (opposite_signs(begin_value, value, zero_tolerance)) {
	    end = parameter;
	} else {
	    begin = parameter;
	    begin_value = value;
	}
	if (end - begin <= DBL_EPSILON *
		(1.0 + fabs(begin) + fabs(end)))
	    break;
	if (fabs(derivative) <= DBL_MIN)
	    next_parameter = 0.5 * (begin + end);
	else
	    next_parameter = parameter - value / derivative;
	if (!isfinite(next_parameter) || next_parameter <= begin ||
		 next_parameter >= end)
	    next_parameter = 0.5 * (begin + end);
	parameter = next_parameter;
    }
    return 0.5 * (begin + end);
}


static int
store_root(fastf_t *roots, size_t *root_count, size_t capacity,
    fastf_t parameter)
{
    const fastf_t tolerance = 256.0 * DBL_EPSILON;
    parameter = FMAX(0.0, FMIN(1.0, parameter));
    for (size_t index = 0; index < *root_count; ++index)
	if (fabs(roots[index] - parameter) <= tolerance)
	    return 0;
    if (*root_count >= capacity)
	return -1;
    roots[(*root_count)++] = parameter;
    return 0;
}


/* Isolate real roots on [0,1] directly in Bernstein form.  The convex-hull
 * property rejects empty intervals, Descartes sign variation identifies
 * intervals containing one crossing, and de Casteljau subdivision handles
 * the rest.  A safeguarded Newton step refines each bracket without giving
 * up bisection's convergence guarantee.  Even-multiplicity tangent roots are
 * intentionally omitted because they do not enter or leave a solid. */
static int
bernstein_roots(fastf_t *roots, size_t capacity, const fastf_t *controls,
    int degree)
{
    const size_t stack_capacity = REVOLVE_ROOT_MAX_DEPTH + 1;
    const size_t inline_stride = REVOLVE_ROOT_INLINE_DEGREE + 1;
    fastf_t inline_workspace[(REVOLVE_ROOT_MAX_DEPTH + 3) *
	(REVOLVE_ROOT_INLINE_DEGREE + 1)];
    struct revolve_root_node nodes[REVOLVE_ROOT_MAX_DEPTH + 1];
    fastf_t *workspace = inline_workspace;
    fastf_t *node_values;
    fastf_t *split_work;
    fastf_t *evaluate_work;
    fastf_t maximum_value = 0.0;
    fastf_t zero_tolerance;
    size_t stride;
    size_t stack_count = 1;
    size_t root_count = 0;
    int heap_workspace = 0;

    if (!roots || !controls || degree < 1)
	return -1;
    stride = (size_t)degree + 1;
    if (stride > SIZE_MAX / (REVOLVE_ROOT_MAX_DEPTH + 3) /
	    sizeof(fastf_t))
	return -1;
    if (degree > REVOLVE_ROOT_INLINE_DEGREE) {
	workspace = (fastf_t *)bu_malloc((REVOLVE_ROOT_MAX_DEPTH + 3) *
	    stride * sizeof(fastf_t), "high-degree REVOLVE root workspace");
	heap_workspace = 1;
    } else {
	stride = inline_stride;
    }
    node_values = workspace;
    split_work = workspace + stack_capacity * stride;
    evaluate_work = split_work + stride;
    for (int index = 0; index <= degree; ++index) {
	node_values[index] = controls[index];
	maximum_value = FMAX(maximum_value, fabs(controls[index]));
    }
    zero_tolerance = REVOLVE_ROOT_ZERO_SCALE * DBL_EPSILON *
	FMAX(maximum_value, 1.0) * ((fastf_t)degree + 1.0);
    nodes[0].begin = 0.0;
    nodes[0].end = 1.0;
    nodes[0].depth = 0;

    while (stack_count) {
	struct revolve_root_node node;
	fastf_t *values;
	fastf_t minimum;
	fastf_t maximum;
	int changes;

	stack_count--;
	node = nodes[stack_count];
	values = node_values + stack_count * stride;
	minimum = maximum = values[0];
	for (int index = 1; index <= degree; ++index) {
	    minimum = FMIN(minimum, values[index]);
	    maximum = FMAX(maximum, values[index]);
	}
	if (minimum > zero_tolerance || maximum < -zero_tolerance)
	    continue;
	if (fabs(values[0]) <= zero_tolerance &&
		store_root(roots, &root_count, capacity, node.begin)) {
	    root_count = capacity + 1;
	    break;
	}
	changes = bernstein_sign_changes(values, degree, zero_tolerance);
	if (changes == 1 && opposite_signs(values[0], values[degree],
		zero_tolerance)) {
	    const fastf_t parameter = refine_bernstein_root(controls, degree,
		node.begin, node.end, values[0], zero_tolerance,
		evaluate_work);
	    if (store_root(roots, &root_count, capacity, parameter)) {
		root_count = capacity + 1;
		break;
	    }
	    continue;
	}
	if (!changes || node.depth >= REVOLVE_ROOT_MAX_DEPTH)
	    continue;
	if (stack_count + 2 > stack_capacity) {
	    root_count = capacity + 1;
	    break;
	}
	{
	    const fastf_t midpoint = 0.5 * (node.begin + node.end);
	    fastf_t *right = node_values + stack_count * stride;
	    fastf_t *left = right + stride;
	    bernstein_split(values, degree, left, right, split_work);
	    nodes[stack_count].begin = midpoint;
	    nodes[stack_count].end = node.end;
	    nodes[stack_count].depth = node.depth + 1;
	    stack_count++;
	    nodes[stack_count].begin = node.begin;
	    nodes[stack_count].end = midpoint;
	    nodes[stack_count].depth = node.depth + 1;
	    stack_count++;
	}
    }
    if (fabs(controls[degree]) <= zero_tolerance &&
	root_count <= capacity &&
	store_root(roots, &root_count, capacity, 1.0))
	root_count = capacity + 1;
    if (heap_workspace)
	bu_free(workspace, "high-degree REVOLVE root workspace");
    return root_count <= capacity ? (int)root_count : -1;
}


static int
bezier_point_tangent(const struct rt_sketch_bezier_span *span,
    fastf_t parameter, point2d_t point, vect2d_t tangent, fastf_t *work)
{
    const int degree = span->degree;
    fastf_t *homogeneous_x = work;
    fastf_t *homogeneous_y = homogeneous_x + degree + 1;
    fastf_t *homogeneous_w = homogeneous_y + degree + 1;

    for (int index = 0; index <= degree; ++index) {
	const fastf_t weight = span->weights ? span->weights[index] : 1.0;
	homogeneous_x[index] = span->ctl_points[index][X] * weight;
	homogeneous_y[index] = span->ctl_points[index][Y] * weight;
	homogeneous_w[index] = weight;
    }
    for (int level = 1; level < degree; ++level) {
	for (int index = 0; index <= degree - level; ++index) {
	    homogeneous_x[index] = (1.0 - parameter) *
		homogeneous_x[index] + parameter * homogeneous_x[index + 1];
	    homogeneous_y[index] = (1.0 - parameter) *
		homogeneous_y[index] + parameter * homogeneous_y[index + 1];
	    homogeneous_w[index] = (1.0 - parameter) *
		homogeneous_w[index] + parameter * homogeneous_w[index + 1];
	}
    }

    const fastf_t x = (1.0 - parameter) * homogeneous_x[0] +
	parameter * homogeneous_x[1];
    const fastf_t y = (1.0 - parameter) * homogeneous_y[0] +
	parameter * homogeneous_y[1];
    const fastf_t weight = (1.0 - parameter) * homogeneous_w[0] +
	parameter * homogeneous_w[1];
    const fastf_t dx = degree *
	(homogeneous_x[1] - homogeneous_x[0]);
    const fastf_t dy = degree *
	(homogeneous_y[1] - homogeneous_y[0]);
    const fastf_t dw = degree *
	(homogeneous_w[1] - homogeneous_w[0]);
    if (!isfinite(weight) || weight <= DBL_MIN)
	return -1;
    point[X] = x / weight;
    point[Y] = y / weight;
    tangent[X] = (dx * weight - x * dw) / (weight * weight);
    tangent[Y] = (dy * weight - y * dw) / (weight * weight);
    return !(isfinite(point[X]) && isfinite(point[Y]) &&
	isfinite(tangent[X]) && isfinite(tangent[Y]));
}


static long double
binomial_coefficient(int degree, int index)
{
    long double result = 1.0L;
    index = index < degree - index ? index : degree - index;
    for (int factor = 1; factor <= index; ++factor)
	result = result * (degree - index + factor) / factor;
    return result;
}


/* A straight profile sweeps a cone, cylinder or planar annulus. Solve
 * directly in ray distance. Eliminating that distance with the axial
 * coordinate loses precision for shallow rays, and treating them as
 * horizontal can move a crossing or skip an entire cap. */
static int
revolve_line_roots(fastf_t *parameters, fastf_t *distances,
    const struct rt_sketch_bezier_span *span, const point_t start,
    const vect_t direction)
{
    const fastf_t *p = span->ctl_points[0];
    const fastf_t *q = span->ctl_points[1];
    const fastf_t dr = q[X] - p[X];
    const fastf_t dz = q[Y] - p[Y];
    const int planar = ZERO(dz);
    const fastf_t tolerance = REVOLVE_ROOT_ZERO_SCALE * DBL_EPSILON;
    fastf_t candidates[2];
    fastf_t offset = 0.0;
    point_t origin;
    int count = 0;
    int kept = 0;

    if (planar) {
	if (ZERO(dr) || ZERO(direction[Z]))
	    return 0;
	/* Both signs of the radius can occur in a sketch. */
	VMOVE(origin, start);
	candidates[0] = candidates[1] = (p[Y] - start[Z]) / direction[Z];
	count = 2;
    } else {
	/* Shift near the profile before expanding
	 * dz^2 (x^2 + y^2) = (dz r0 + dr (z - z0))^2. */
	offset = -(V2DOT(start, direction) +
	    (start[Z] - p[Y]) * direction[Z]) / MAGSQ(direction);
	VJOIN1(origin, start, offset, direction);
	const fastf_t r = dz*p[X] + dr*(origin[Z] - p[Y]);
	const fastf_t v = dr*direction[Z];
	const fastf_t a = dz*dz*V2DOT(direction, direction) - v*v;
	const fastf_t b = dz*dz*V2DOT(origin, direction) - r*v;
	const fastf_t radius_squared = dz*dz*V2DOT(origin, origin);
	const fastf_t c = radius_squared - r*r;
	if (ZERO(a)) {
	    if (ZERO(b))
		return 0;
	    candidates[count++] = -0.5*c/b;
	} else {
	    const fastf_t discriminant = b*b - a*c;
	    /* A ray tangent to a cylinder can cancel nearly all of c.
	     * Bound roundoff from the terms before that subtraction. */
	    const fastf_t error = tolerance * (b*b + fabs(a)*(radius_squared + r*r));
	    if (!(discriminant > error))
		return 0;
	    const fastf_t root = -b - copysign(sqrt(discriminant), b);
	    candidates[count++] = root/a;
	    candidates[count++] = c/root;
	}
    }

    for (int index = 0; index < count; ++index) {
	fastf_t fraction;
	if (planar) {
	    const fastf_t radius = hypot(origin[X] + candidates[index]*direction[X],
		origin[Y] + candidates[index]*direction[Y]);
	    fraction = ((index ? -radius : radius) - p[X]) / dr;
	} else {
	    fraction = ((origin[Z] - p[Y]) + candidates[index]*direction[Z]) / dz;
	}
	if (!isfinite(fraction) || fraction < -tolerance || fraction > 1.0 + tolerance)
	    continue;
	fraction = FMAX(0.0, FMIN(1.0, fraction));
	/* A rational line has a linear locus but a nonlinear parameter. */
	if (span->weights) {
	    const fastf_t numerator = fraction * span->weights[0];
	    fraction = numerator / (numerator + (1.0 - fraction) * span->weights[1]);
	}
	parameters[kept] = fraction;
	distances[kept++] = offset + candidates[index];
    }
    return kept;
}


/* Substitute the ray into a rational profile span without dehomogenizing.
 * For a ray with nonzero axial direction, eliminating ray distance gives
 *
 * (vz X)^2 - ((px vz - vx pz) W + vx Y)^2
 *           - ((py vz - vy pz) W + vy Y)^2 = 0.
 *
 * Bernstein products form the degree-2n equation exactly.  For a ray
 * parallel to the profile plane, Y - pz W = 0 is sufficient; the transverse
 * circle intersection is recovered after evaluating each profile root. */
static int
revolve_span_roots(fastf_t *roots, size_t capacity,
    const struct rt_sketch_bezier_span *span, const point_t ray_start,
    const vect_t ray_direction)
{
    fastf_t inline_work[5 * (REVOLVE_ROOT_INLINE_DEGREE + 1) +
	REVOLVE_ROOT_INLINE_DEGREE + 1];
    fastf_t *work = inline_work;
    fastf_t *radial;
    fastf_t *ray_x;
    fastf_t *ray_y;
    fastf_t *controls;
    fastf_t scale = 0.0;
    int heap_work = 0;
    int equation_degree;

    if (!span || span->degree < 1 || !span->ctl_points)
	return -1;
    equation_degree = fabs(ray_direction[Z]) > RT_DOT_TOL ?
	2 * span->degree : span->degree;
    const size_t work_count = 3 * ((size_t)span->degree + 1) +
	(size_t)equation_degree + 1;
    if (span->degree > REVOLVE_ROOT_INLINE_DEGREE) {
	if (work_count > SIZE_MAX / sizeof(fastf_t))
	    return -1;
	work = (fastf_t *)bu_malloc(work_count * sizeof(fastf_t),
	    "REVOLVE equation workspace");
	heap_work = 1;
    }
    radial = work;
    ray_x = radial + span->degree + 1;
    ray_y = ray_x + span->degree + 1;
    controls = ray_y + span->degree + 1;

    for (int index = 0; index <= span->degree; ++index) {
	const fastf_t weight = span->weights ? span->weights[index] : 1.0;
	const fastf_t homogeneous_x = span->ctl_points[index][X] * weight;
	const fastf_t homogeneous_y = span->ctl_points[index][Y] * weight;
	if (fabs(ray_direction[Z]) <= RT_DOT_TOL) {
	    controls[index] = homogeneous_y - ray_start[Z] * weight;
	    scale = FMAX(scale, fabs(controls[index]));
	    continue;
	}
	radial[index] = ray_direction[Z] * homogeneous_x;
	ray_x[index] =
	    (ray_start[X] * ray_direction[Z] -
	     ray_direction[X] * ray_start[Z]) * weight +
	    ray_direction[X] * homogeneous_y;
	ray_y[index] =
	    (ray_start[Y] * ray_direction[Z] -
	     ray_direction[Y] * ray_start[Z]) * weight +
	    ray_direction[Y] * homogeneous_y;
	scale = FMAX(scale, fabs(radial[index]));
	scale = FMAX(scale, fabs(ray_x[index]));
	scale = FMAX(scale, fabs(ray_y[index]));
    }
    if (!isfinite(scale) || scale <= DBL_MIN) {
	if (heap_work)
	    bu_free(work, "REVOLVE equation workspace");
	return 0;
    }

    if (fabs(ray_direction[Z]) <= RT_DOT_TOL) {
	for (int index = 0; index <= equation_degree; ++index)
	    controls[index] /= scale;
    } else {
	for (int index = 0; index <= span->degree; ++index) {
	    radial[index] /= scale;
	    ray_x[index] /= scale;
	    ray_y[index] /= scale;
	}
	for (int product_index = 0; product_index <= equation_degree;
		++product_index) {
	    long double coefficient = 0.0L;
	    const int first = product_index > span->degree ?
		product_index - span->degree : 0;
	    const int last = product_index < span->degree ?
		product_index : span->degree;
	    const long double denominator = binomial_coefficient(
		equation_degree, product_index);
	    for (int left = first; left <= last; ++left) {
		const int right = product_index - left;
		const long double factor =
		    binomial_coefficient(span->degree, left) *
		    binomial_coefficient(span->degree, right) / denominator;
		coefficient += factor *
		    ((long double)radial[left] * radial[right] -
		     (long double)ray_x[left] * ray_x[right] -
		     (long double)ray_y[left] * ray_y[right]);
	    }
	    controls[product_index] = (fastf_t)coefficient;
	}
    }
    const int root_count = bernstein_roots(roots, capacity, controls,
	equation_degree);
    if (heap_work)
	bu_free(work, "REVOLVE equation workspace");
    return root_count;
}


static int
revolve_sweep_angle_tol(fastf_t *angle, const point_t local_hit,
    fastf_t profile_radius, fastf_t sweep, fastf_t angular_tolerance)
{
    fastf_t candidate = atan2(local_hit[Y], local_hit[X]);
    if (profile_radius < 0.0)
	candidate -= M_PI;
    if (fabs(sweep) >= M_2PI) {
	while (candidate < 0.0)
	    candidate += M_2PI;
	while (candidate >= M_2PI)
	    candidate -= M_2PI;
	*angle = candidate;
	return 1;
    }

    const fastf_t start = FMIN(0.0, sweep);
    const fastf_t end = FMAX(0.0, sweep);
    candidate += ceil((start - candidate - angular_tolerance) / M_2PI) * M_2PI;
    if (candidate < start - angular_tolerance || candidate > end + angular_tolerance)
	return 0;
    *angle = FMAX(start, FMIN(end, candidate));
    return 1;
}


static int
revolve_sweep_angle(fastf_t *angle, const point_t local_hit,
    fastf_t profile_radius, fastf_t sweep)
{
    return revolve_sweep_angle_tol(angle, local_hit, profile_radius, sweep,
	sqrt(DBL_EPSILON));
}


static int
store_revolve_hit(struct hit *hits, size_t *hit_count, fastf_t distance,
    size_t segment_index, size_t span_index, fastf_t parameter,
    const point2d_t profile_point, const point_t local_hit, fastf_t sweep)
{
    fastf_t angle;
    if (!revolve_sweep_angle(&angle, local_hit, profile_point[X], sweep))
	return 0;
    if (*hit_count >= MAX_HITS)
	return -1;

    struct hit *hit = &hits[(*hit_count)++];
    hit->hit_magic = RT_HIT_MAGIC;
    hit->hit_dist = distance;
    hit->hit_surfno = PREPARED_SURF_BASE + (int)segment_index;
    VSET(hit->hit_vpriv, (fastf_t)span_index, parameter,
	profile_point[X]);
    VSET(hit->hit_point, profile_point[X], profile_point[Y], angle);
    return 0;
}


static int
revolve_conic_fraction(fastf_t *fraction, const struct revolve_conic *conic,
    fastf_t radius, fastf_t height, fastf_t distance_tolerance)
{
    const fastf_t radial = radius - conic->center[X];
    const fastf_t axial = height - conic->center[Y];
    const fastf_t circle_radius = hypot(radial, axial);
    if (fabs(circle_radius - conic->radius) > 8.0 * distance_tolerance)
	return 0;

    fastf_t angle_delta = atan2(axial, radial) - conic->start_angle;
    const fastf_t angular_tolerance = 8.0 * distance_tolerance /
	conic->radius;
    if (conic->sweep_angle > 0.0) {
	while (angle_delta < 0.0)
	    angle_delta += M_2PI;
	if (angle_delta > conic->sweep_angle + angular_tolerance)
	    return 0;
    } else {
	while (angle_delta > 0.0)
	    angle_delta -= M_2PI;
	if (angle_delta < conic->sweep_angle - angular_tolerance)
	    return 0;
    }
    *fraction = FMAX(0.0, FMIN(1.0,
	angle_delta / conic->sweep_angle));
    return 1;
}


static void
revolve_prepare_span_bounds(struct revolve_span_bounds *bounds,
    const struct rt_sketch_bezier_span *span)
{
    fastf_t minimum_radial_coordinate = INFINITY;
    fastf_t maximum_radial_coordinate = -INFINITY;

    bounds->minimum_height = INFINITY;
    bounds->maximum_height = -INFINITY;
    for (int control_index = 0; control_index <= span->degree;
	    ++control_index) {
	minimum_radial_coordinate = FMIN(minimum_radial_coordinate,
	    span->ctl_points[control_index][X]);
	maximum_radial_coordinate = FMAX(maximum_radial_coordinate,
	    span->ctl_points[control_index][X]);
	bounds->minimum_height = FMIN(bounds->minimum_height,
	    span->ctl_points[control_index][Y]);
	bounds->maximum_height = FMAX(bounds->maximum_height,
	    span->ctl_points[control_index][Y]);
    }
    bounds->minimum_radius =
	minimum_radial_coordinate <= 0.0 && maximum_radial_coordinate >= 0.0 ?
	0.0 : FMIN(fabs(minimum_radial_coordinate),
	    fabs(maximum_radial_coordinate));
    bounds->maximum_radius = FMAX(fabs(minimum_radial_coordinate),
	fabs(maximum_radial_coordinate));
}


/* A positive-weight rational Bezier remains inside its control hull.  Its
 * revolved span is therefore contained by the hull's axial slab and radial
 * annulus.  Reject only rays whose complete passage through that slab misses
 * the annulus; sweep-angle clipping is deliberately left to the exact solve. */
static int
revolve_ray_misses_span(const struct revolve_span_bounds *bounds,
    const point_t ray_start, const vect_t ray_direction,
    fastf_t distance_tolerance)
{
    const fastf_t minimum_height =
	bounds->minimum_height - distance_tolerance;
    const fastf_t maximum_height =
	bounds->maximum_height + distance_tolerance;
    const fastf_t minimum_radius = FMAX(0.0,
	bounds->minimum_radius - distance_tolerance);
    const fastf_t maximum_radius =
	bounds->maximum_radius + distance_tolerance;

    if (ZERO(ray_direction[Z]))
	return ray_start[Z] < minimum_height ||
	    ray_start[Z] > maximum_height;

    fastf_t first_distance =
	(minimum_height - ray_start[Z]) / ray_direction[Z];
    fastf_t second_distance =
	(maximum_height - ray_start[Z]) / ray_direction[Z];
    if (first_distance > second_distance) {
	const fastf_t swap = first_distance;
	first_distance = second_distance;
	second_distance = swap;
    }

    const fastf_t first_radius = hypot(
	ray_start[X] + first_distance * ray_direction[X],
	ray_start[Y] + first_distance * ray_direction[Y]);
    const fastf_t second_radius = hypot(
	ray_start[X] + second_distance * ray_direction[X],
	ray_start[Y] + second_distance * ray_direction[Y]);
    const fastf_t radial_direction_squared =
	ray_direction[X] * ray_direction[X] +
	ray_direction[Y] * ray_direction[Y];
    fastf_t closest_distance = first_distance;
    if (radial_direction_squared > SMALL_FASTF) {
	closest_distance = -(
	    ray_start[X] * ray_direction[X] +
	    ray_start[Y] * ray_direction[Y]) /
	    radial_direction_squared;
	closest_distance = FMAX(first_distance,
	    FMIN(second_distance, closest_distance));
    }
    const fastf_t closest_radius = hypot(
	ray_start[X] + closest_distance * ray_direction[X],
	ray_start[Y] + closest_distance * ray_direction[Y]);
    if (!isfinite(first_radius) || !isfinite(second_radius) ||
	!isfinite(closest_radius) || !isfinite(maximum_radius))
	return 0;

    fastf_t arithmetic_scale = FMAX(1.0, maximum_radius);
    arithmetic_scale = FMAX(arithmetic_scale, fabs(ray_start[X]));
    arithmetic_scale = FMAX(arithmetic_scale, fabs(ray_start[Y]));
    arithmetic_scale = FMAX(arithmetic_scale,
	fabs(first_distance * ray_direction[X]));
    arithmetic_scale = FMAX(arithmetic_scale,
	fabs(first_distance * ray_direction[Y]));
    arithmetic_scale = FMAX(arithmetic_scale,
	fabs(second_distance * ray_direction[X]));
    arithmetic_scale = FMAX(arithmetic_scale,
	fabs(second_distance * ray_direction[Y]));
    const fastf_t arithmetic_tolerance =
	64.0 * DBL_EPSILON * arithmetic_scale;

    return FMAX(first_radius, second_radius) + arithmetic_tolerance <
	minimum_radius ||
	closest_radius > maximum_radius + arithmetic_tolerance;
}


/* Intersect an exact circular profile as a sphere or torus implicit.  After
 * scaling the torus major radius to one, substitution of the ray into
 *
 *   (x^2 + y^2 + z^2 + 1 - a^2)^2 - 4(x^2 + y^2) = 0
 *
 * gives a quartic in ray distance.  Moving the ray origin to its closest
 * approach to the torus origin reduces coefficient range before solving.
 * Arc and REVOLVE sweep checks trim real roots back to the source surface.
 * Return zero when handled, one to request the Bernstein fallback, and a
 * negative value for a hard failure. */
static int
revolve_conic_hits(struct hit *hits, size_t *hit_count,
    const struct revolve_specific *revolve, size_t segment_index,
    const point_t ray_start, const vect_t ray_direction,
    fastf_t distance_tolerance)
{
    const struct revolve_conic *conic = &revolve->conics[segment_index];
    fastf_t distances[4];
    size_t distance_count = 0;
    const fastf_t major_radius = fabs(conic->center[X]);

    /* The normalized torus quartic loses the minor-radius terms when the
     * radius ratio approaches floating-point resolution.  The Bernstein
     * profile equation retains the original local coordinates and is the
     * numerically appropriate path for these shallow, huge-radius cases. */
    if (major_radius > distance_tolerance &&
	conic->radius / major_radius <= sqrt(DBL_EPSILON))
	return 1;

    if (major_radius <= distance_tolerance) {
	const fastf_t px = ray_start[X];
	const fastf_t py = ray_start[Y];
	const fastf_t pz = ray_start[Z] - conic->center[Y];
	const fastf_t quadratic = MAGSQ(ray_direction);
	const fastf_t linear = 2.0 * (px * ray_direction[X] +
	    py * ray_direction[Y] + pz * ray_direction[Z]);
	const fastf_t constant = px * px + py * py + pz * pz -
	    conic->radius * conic->radius;
	fastf_t discriminant = linear * linear -
	    4.0 * quadratic * constant;
	if (quadratic <= SMALL_FASTF || discriminant < 0.0)
	    return 0;
	discriminant = sqrt(FMAX(0.0, discriminant));
	distances[distance_count++] = (-linear - discriminant) /
	    (2.0 * quadratic);
	if (discriminant > distance_tolerance)
	    distances[distance_count++] = (-linear + discriminant) /
		(2.0 * quadratic);
    } else {
	const fastf_t direction_magnitude = MAGNITUDE(ray_direction);
	if (direction_magnitude <= SMALL_FASTF)
	    return -1;
	vect_t direction;
	VSCALE(direction, ray_direction, 1.0 / direction_magnitude);
	point_t normalized_start = {
	    ray_start[X] / major_radius,
	    ray_start[Y] / major_radius,
	    (ray_start[Z] - conic->center[Y]) / major_radius
	};
	const fastf_t projection = VDOT(normalized_start, direction);
	point_t closest;
	VJOIN1(closest, normalized_start, -projection, direction);

	bn_poly_t radial_squared = {0};
	bn_poly_t sum = {0};
	bn_poly_t sum_squared = {0};
	bn_poly_t equation = {0};
	const fastf_t ratio = conic->radius / major_radius;
	radial_squared.dgr = 2;
	radial_squared.cf[0] = direction[X] * direction[X] +
	    direction[Y] * direction[Y];
	radial_squared.cf[1] = 2.0 * (direction[X] * closest[X] +
	    direction[Y] * closest[Y]);
	radial_squared.cf[2] = closest[X] * closest[X] +
	    closest[Y] * closest[Y];
	sum.dgr = 2;
	sum.cf[0] = radial_squared.cf[0] +
	    direction[Z] * direction[Z];
	sum.cf[1] = radial_squared.cf[1] +
	    2.0 * direction[Z] * closest[Z];
	sum.cf[2] = radial_squared.cf[2] + closest[Z] * closest[Z] +
	    1.0 - ratio * ratio;
	sum_squared.dgr = 4;
	sum_squared.cf[0] = sum.cf[0] * sum.cf[0];
	sum_squared.cf[1] = 2.0 * sum.cf[0] * sum.cf[1];
	sum_squared.cf[2] = 2.0 * sum.cf[0] * sum.cf[2] +
	    sum.cf[1] * sum.cf[1];
	sum_squared.cf[3] = 2.0 * sum.cf[1] * sum.cf[2];
	sum_squared.cf[4] = sum.cf[2] * sum.cf[2];
	equation.dgr = 4;
	equation.cf[0] = sum_squared.cf[0];
	equation.cf[1] = sum_squared.cf[1];
	equation.cf[2] = sum_squared.cf[2] -
	    4.0 * radial_squared.cf[0];
	equation.cf[3] = sum_squared.cf[3] -
	    4.0 * radial_squared.cf[1];
	equation.cf[4] = sum_squared.cf[4] -
	    4.0 * radial_squared.cf[2];

	bn_complex_t roots[4];
	if (rt_poly_roots(&equation, roots, "REVOLVE conic") != 4)
	    return 1;
	const fastf_t imaginary_tolerance = FMAX(64.0 * DBL_EPSILON,
	    distance_tolerance / major_radius);
	for (size_t root_index = 0; root_index < 4; ++root_index)
	    if (fabs(roots[root_index].im) <= imaginary_tolerance)
		distances[distance_count++] = (roots[root_index].re -
		    projection) * major_radius / direction_magnitude;
    }

    for (size_t distance_index = 0; distance_index < distance_count;
	    ++distance_index) {
	point_t local_hit;
	VJOIN1(local_hit, ray_start, distances[distance_index], ray_direction);
	const fastf_t unsigned_radius = hypot(local_hit[X], local_hit[Y]);
	const fastf_t candidate_radii[2] = {
	    unsigned_radius, -unsigned_radius
	};
	for (size_t radius_index = 0; radius_index < 2; ++radius_index) {
	    fastf_t fraction;
	    if (!revolve_conic_fraction(&fraction, conic,
		    candidate_radii[radius_index], local_hit[Z],
		    distance_tolerance))
		continue;
	    const size_t span_count = revolve->curves[segment_index].count;
	    const fastf_t span_position = fraction * span_count;
	    const size_t span_index = fraction >= 1.0 ? span_count - 1 :
		(size_t)span_position;
	    const fastf_t span_parameter = fraction >= 1.0 ? 1.0 :
		span_position - span_index;
	    point2d_t profile_point = {
		candidate_radii[radius_index], local_hit[Z]
	    };
	    if (store_revolve_hit(hits, hit_count,
		    distances[distance_index], segment_index, span_index,
		    span_parameter, profile_point, local_hit, revolve->ang))
		return -1;
	    break;
	}
    }
    return 0;
}


static int
revolve_curve_hits(struct hit *hits, size_t *hit_count,
    const struct revolve_specific *revolve, size_t segment_index,
    const point_t ray_start, const vect_t ray_direction,
    fastf_t distance_tolerance)
{
    const struct rt_sketch_bezier_curve *curve =
	&revolve->curves[segment_index];
    if (revolve->conics[segment_index].valid) {
	size_t span_index = 0;
	while (span_index < curve->count && revolve_ray_misses_span(
		&revolve->span_bounds[segment_index][span_index],
		ray_start, ray_direction, distance_tolerance))
	    ++span_index;
	if (span_index == curve->count)
	    return 0;
	if (fabs(ray_direction[Z]) > RT_DOT_TOL ||
	    fabs(revolve->conics[segment_index].center[X]) <=
	    distance_tolerance) {
	    const int conic_result = revolve_conic_hits(hits, hit_count,
		revolve, segment_index, ray_start, ray_direction,
		distance_tolerance);
	    if (conic_result <= 0)
		return conic_result;
	}
    }

    for (size_t span_index = 0; span_index < curve->count; ++span_index) {
	const struct rt_sketch_bezier_span *span = &curve->spans[span_index];
	if (revolve_ray_misses_span(
		&revolve->span_bounds[segment_index][span_index],
		ray_start, ray_direction, distance_tolerance))
	    continue;
	fastf_t parameters[MAX_HITS];
	fastf_t inline_work[3 * (REVOLVE_ROOT_INLINE_DEGREE + 1)];
	fastf_t *evaluate_work = inline_work;
	int heap_work = 0;
	fastf_t line_distances[2];
	const int root_count = span->degree == 1 ?
	    revolve_line_roots(parameters, line_distances, span, ray_start, ray_direction) :
	    revolve_span_roots(parameters, MAX_HITS, span, ray_start, ray_direction);
	if (root_count < 0)
	    return -1;
	if (span->degree > REVOLVE_ROOT_INLINE_DEGREE) {
	    evaluate_work = (fastf_t *)bu_malloc(3 *
		((size_t)span->degree + 1) * sizeof(fastf_t),
		"REVOLVE Bezier evaluation workspace");
	    heap_work = 1;
	}
	for (int root_index = 0; root_index < root_count; ++root_index) {
	    point2d_t profile_point;
	    vect2d_t profile_tangent;
	    if (bezier_point_tangent(span, parameters[root_index],
		    profile_point, profile_tangent, evaluate_work))
		continue;

	    if (span->degree == 1 || fabs(ray_direction[Z]) > RT_DOT_TOL) {
		const fastf_t distance = span->degree == 1 ? line_distances[root_index] :
		    (profile_point[Y] - ray_start[Z]) / ray_direction[Z];
		point_t local_hit;
		VJOIN1(local_hit, ray_start, distance, ray_direction);
		if (store_revolve_hit(hits, hit_count, distance,
			segment_index, span_index, parameters[root_index],
			profile_point, local_hit, revolve->ang)) {
		    if (heap_work)
			bu_free(evaluate_work,
			    "REVOLVE Bezier evaluation workspace");
		    return -1;
		}
		continue;
	    }

	    const fastf_t quadratic = ray_direction[X] * ray_direction[X] +
		ray_direction[Y] * ray_direction[Y];
	    const fastf_t linear = 2.0 *
		(ray_start[X] * ray_direction[X] +
		 ray_start[Y] * ray_direction[Y]);
	    const fastf_t constant = ray_start[X] * ray_start[X] +
		ray_start[Y] * ray_start[Y] -
		profile_point[X] * profile_point[X];
	    fastf_t discriminant = linear * linear -
		4.0 * quadratic * constant;
	    const fastf_t discriminant_tolerance = DBL_EPSILON * 64.0 *
		FMAX(linear * linear,
		    fabs(4.0 * quadratic * constant));
	    if (quadratic <= SMALL_FASTF ||
		discriminant <= discriminant_tolerance)
		continue;
	    discriminant = sqrt(discriminant);
	    const fastf_t distances[2] = {
		(-linear - discriminant) / (2.0 * quadratic),
		(-linear + discriminant) / (2.0 * quadratic)
	    };
	    for (int distance_index = 0; distance_index < 2;
		    ++distance_index) {
		point_t local_hit;
		VJOIN1(local_hit, ray_start, distances[distance_index],
		    ray_direction);
		if (store_revolve_hit(hits, hit_count,
			distances[distance_index], segment_index, span_index,
			parameters[root_index], profile_point, local_hit,
			revolve->ang)) {
		    if (heap_work)
			bu_free(evaluate_work,
			    "REVOLVE Bezier evaluation workspace");
		    return -1;
		}
	    }
	}
	if (heap_work)
	    bu_free(evaluate_work, "REVOLVE Bezier evaluation workspace");
    }
    return 0;
}


/* Account for the implicit lines that close open profile chains.  Distinct
 * endpoint heights close through the revolve axis; endpoints at the same
 * height close directly to one another.  The latter are horizontal and do
 * not alter an ordinary horizontal-ray crossing count, but all closure
 * segments still need explicit boundary tests. */
static size_t
revolve_profile_closure_crossings(const struct revolve_specific *revolve,
	const point2d_t point, fastf_t distance_tolerance, int *on_boundary)
{
    size_t crossing_count = 0;

    *on_boundary = 0;

    for (size_t endpoint_index = 0;
	    endpoint_index + 1 < revolve->skt->vert_count &&
	    revolve->ends[endpoint_index] != -1 &&
	    revolve->ends[endpoint_index + 1] != -1;
	    endpoint_index += 2) {
	const fastf_t *first =
	    revolve->skt->verts[revolve->ends[endpoint_index]];
	const fastf_t *second =
	    revolve->skt->verts[revolve->ends[endpoint_index + 1]];
	const fastf_t minimum_height = FMIN(first[Y], second[Y]);
	const fastf_t maximum_height = FMAX(first[Y], second[Y]);

	if (NEAR_EQUAL(first[Y], second[Y], distance_tolerance)) {
	    const fastf_t minimum_radius = FMIN(first[X], second[X]);
	    const fastf_t maximum_radius = FMAX(first[X], second[X]);
	    if (fabs(point[Y] - first[Y]) <= distance_tolerance &&
		point[X] >= minimum_radius - distance_tolerance &&
		point[X] <= maximum_radius + distance_tolerance) {
		*on_boundary = 1;
		return 0;
	    }
	    continue;
	}

	const fastf_t *endpoints[2] = {first, second};
	for (size_t endpoint = 0; endpoint < 2; ++endpoint) {
	    const fastf_t minimum_radius = FMIN(0.0, endpoints[endpoint][X]);
	    const fastf_t maximum_radius = FMAX(0.0, endpoints[endpoint][X]);
	    if (fabs(point[Y] - endpoints[endpoint][Y]) <=
		    distance_tolerance &&
		point[X] >= minimum_radius - distance_tolerance &&
		point[X] <= maximum_radius + distance_tolerance) {
		*on_boundary = 1;
		return 0;
	    }
	}
	if (fabs(point[X]) <= distance_tolerance &&
	    point[Y] >= minimum_height - distance_tolerance &&
	    point[Y] <= maximum_height + distance_tolerance) {
	    *on_boundary = 1;
	    return 0;
	}
	if (point[X] < 0.0 && point[Y] >= minimum_height &&
	    point[Y] < maximum_height)
	    ++crossing_count;
    }
    return crossing_count;
}


/* Apply the even/odd rule to the exact prepared spans and implicit closure.
 * Root de-duplication prevents shared Bezier endpoints from being counted
 * twice, and roots with zero vertical tangent are ignored because touching a
 * scanline does not cross the profile boundary. */
static int
revolve_profile_contains(const struct revolve_specific *revolve,
    const point2d_t point, fastf_t distance_tolerance)
{
    fastf_t crossings[MAX_HITS];
    size_t crossing_count = 0;
    int on_closure = 0;
    const size_t closure_crossings = revolve_profile_closure_crossings(
	revolve, point, distance_tolerance, &on_closure);

    if (on_closure)
	return 1;

    for (size_t curve_index = 0;
	    curve_index < revolve->skt->curve.count; ++curve_index) {
	const struct rt_sketch_bezier_curve *curve =
	    &revolve->curves[curve_index];
	for (size_t span_index = 0; span_index < curve->count; ++span_index) {
	    const struct rt_sketch_bezier_span *span =
		&curve->spans[span_index];
	    const struct revolve_span_bounds *bounds =
		&revolve->span_bounds[curve_index][span_index];
	    if (point[Y] < bounds->minimum_height - distance_tolerance ||
		point[Y] > bounds->maximum_height + distance_tolerance)
		continue;
	    fastf_t inline_controls[REVOLVE_ROOT_INLINE_DEGREE + 1];
	    fastf_t inline_evaluate[3 *
		(REVOLVE_ROOT_INLINE_DEGREE + 1)];
	    fastf_t *controls = inline_controls;
	    fastf_t *evaluate_work = inline_evaluate;
	    fastf_t parameters[MAX_HITS];
	    int heap_work = 0;
	    int equation_is_zero = 1;

	    if (span->degree > REVOLVE_ROOT_INLINE_DEGREE) {
		controls = (fastf_t *)bu_malloc(
		    ((size_t)span->degree + 1) * sizeof(fastf_t),
		    "REVOLVE profile equation");
		evaluate_work = (fastf_t *)bu_malloc(3 *
		    ((size_t)span->degree + 1) * sizeof(fastf_t),
		    "REVOLVE profile evaluation");
		heap_work = 1;
	    }
	    for (int control_index = 0; control_index <= span->degree;
		    ++control_index) {
		const fastf_t weight = span->weights ?
		    span->weights[control_index] : 1.0;
		controls[control_index] =
		    (span->ctl_points[control_index][Y] - point[Y]) *
		    weight;
		if (!NEAR_ZERO(controls[control_index], distance_tolerance))
		    equation_is_zero = 0;
	    }
	    if (equation_is_zero) {
		fastf_t minimum = INFINITY;
		fastf_t maximum = -INFINITY;
		for (int control_index = 0; control_index <= span->degree;
			++control_index) {
		    minimum = FMIN(minimum,
			span->ctl_points[control_index][X]);
		    maximum = FMAX(maximum,
			span->ctl_points[control_index][X]);
		}
		if (point[X] >= minimum - distance_tolerance &&
		    point[X] <= maximum + distance_tolerance) {
		    if (heap_work) {
			bu_free(controls, "REVOLVE profile equation");
			bu_free(evaluate_work,
			    "REVOLVE profile evaluation");
		    }
		    return 1;
		}
		if (heap_work) {
		    bu_free(controls, "REVOLVE profile equation");
		    bu_free(evaluate_work, "REVOLVE profile evaluation");
		}
		continue;
	    }

	    const int root_count = bernstein_roots(parameters, MAX_HITS,
		controls, span->degree);
	    if (root_count < 0) {
		if (heap_work) {
		    bu_free(controls, "REVOLVE profile equation");
		    bu_free(evaluate_work, "REVOLVE profile evaluation");
		}
		return -1;
	    }
	    for (int root_index = 0; root_index < root_count; ++root_index) {
		point2d_t curve_point;
		vect2d_t tangent;
		if (bezier_point_tangent(span, parameters[root_index],
			curve_point, tangent, evaluate_work))
		    continue;
		if (fabs(curve_point[X] - point[X]) <= distance_tolerance &&
		    fabs(curve_point[Y] - point[Y]) <= distance_tolerance) {
		    if (heap_work) {
			bu_free(controls, "REVOLVE profile equation");
			bu_free(evaluate_work,
			    "REVOLVE profile evaluation");
		    }
		    return 1;
		}
		if (curve_point[X] <= point[X] + distance_tolerance ||
		    NEAR_ZERO(tangent[Y], distance_tolerance))
		    continue;
		int duplicate = 0;
		for (size_t crossing_index = 0;
			crossing_index < crossing_count; ++crossing_index) {
		    if (fabs(crossings[crossing_index] - curve_point[X]) <=
			    distance_tolerance) {
			duplicate = 1;
			break;
		    }
		}
		if (!duplicate) {
		    if (crossing_count >= MAX_HITS) {
			if (heap_work) {
			    bu_free(controls, "REVOLVE profile equation");
			    bu_free(evaluate_work,
				"REVOLVE profile evaluation");
			}
			return -1;
		    }
		    crossings[crossing_count++] = curve_point[X];
		}
	    }
	    if (heap_work) {
		bu_free(controls, "REVOLVE profile equation");
		bu_free(evaluate_work, "REVOLVE profile evaluation");
	    }
	}
    }
    return (int)((crossing_count + closure_crossings) % 2);
}


static int
revolve_open_cap_surface(const struct revolve_specific *revolve,
    fastf_t first_radius, fastf_t second_radius, fastf_t height)
{
    const fastf_t radius = 0.5 * (first_radius + second_radius);
    const fastf_t probe_distance = FMAX(4.0 * RT_LEN_TOL,
	sqrt(DBL_EPSILON) * FMAX(1.0, hypot(radius, height)));
    point2d_t below = {radius, height - probe_distance};
    point2d_t above = {radius, height + probe_distance};
    const int below_inside = revolve_profile_contains(revolve, below,
	RT_LEN_TOL) > 0;
    const int above_inside = revolve_profile_contains(revolve, above,
	RT_LEN_TOL) > 0;

    /* The closure normal points away from whichever side of the endpoint
     * enters the open profile.  Ambiguous non-manifold profiles fail toward
     * the historical positive normal and are rejected later if inconsistent. */
    if (above_inside && !below_inside)
	return HORIZ_SURF_NEG;
    return HORIZ_SURF_POS;
}


static int
revolve_cap_hit(struct hit *hits, size_t *hit_count,
    const struct revolve_specific *revolve, const point_t ray_start,
    const vect_t ray_direction, fastf_t cap_angle, int start_cap,
    fastf_t distance_tolerance)
{
    vect2d_t radial = {cos(cap_angle), sin(cap_angle)};
    vect2d_t tangent = {-radial[Y], radial[X]};
    const fastf_t denominator = tangent[X] * ray_direction[X] +
	tangent[Y] * ray_direction[Y];
    point_t local_hit;
    point2d_t profile_point;
    fastf_t distance;
    int contains;

    /* Only discard parallelism within roundoff of the unit directions. */
    if (NEAR_ZERO(denominator, DBL_EPSILON))
	return 0;
    distance = -(tangent[X] * ray_start[X] +
	tangent[Y] * ray_start[Y]) / denominator;
    VJOIN1(local_hit, ray_start, distance, ray_direction);
    V2SET(profile_point,
	local_hit[X] * radial[X] + local_hit[Y] * radial[Y],
	local_hit[Z]);
    const fastf_t boundary_tolerance = FMIN(distance_tolerance, RT_LEN_TOL);
    contains = revolve_profile_contains(revolve, profile_point,
	boundary_tolerance);
    if (contains <= 0)
	return contains;

    if (fabs(revolve->ang) > M_PI) {
	point2d_t alternate = {-profile_point[X], profile_point[Y]};
	fastf_t alternate_angle;
	contains = revolve_profile_contains(revolve, alternate,
	    boundary_tolerance);
	if (contains < 0)
	    return -1;
	if (contains &&
	    revolve_sweep_angle(&alternate_angle, local_hit,
		alternate[X], revolve->ang) &&
	    fabs(alternate_angle - cap_angle) > sqrt(DBL_EPSILON))
	    return 0;
    }

    if (*hit_count >= MAX_HITS)
	return -1;

    struct hit *hit = &hits[(*hit_count)++];
    const int positive_normal =
	(revolve->ang * profile_point[X] >= 0.0);
    hit->hit_magic = RT_HIT_MAGIC;
    hit->hit_dist = distance;
    hit->hit_surfno = start_cap ?
	(positive_normal ? START_FACE_POS : START_FACE_NEG) :
	(positive_normal ? END_FACE_POS : END_FACE_NEG);
    VSET(hit->hit_vpriv, profile_point[X], profile_point[Y], 0.0);
    VSET(hit->hit_point, profile_point[X], profile_point[Y], cap_angle);
    return 0;
}


static int
revolve_local_contains(const struct revolve_specific *revolve,
    const point_t point, fastf_t distance_tolerance)
{
    const fastf_t radius = hypot(point[X], point[Y]);
    const fastf_t radii[2] = {radius, -radius};
    const size_t radius_count = radius <= distance_tolerance ? 1 : 2;

    for (size_t radius_index = 0; radius_index < radius_count; ++radius_index) {
	point2d_t profile_point = {radii[radius_index], point[Z]};
	fastf_t angle;
	if (!revolve_sweep_angle_tol(&angle, point, radii[radius_index],
		revolve->ang, 0.0))
	    continue;
	const int contains = revolve_profile_contains(revolve, profile_point,
	    distance_tolerance);
	if (contains)
	    return contains;
    }
    return 0;
}


static fastf_t
revolve_ray_roundoff(const point_t ray_start, fastf_t distance)
{
    const fastf_t roundoff_scale = 8.0 * DBL_EPSILON;
    return roundoff_scale * FMAX(1.0, FMAX(fabs(distance),
	FMAX(fabs(ray_start[X]), FMAX(fabs(ray_start[Y]), fabs(ray_start[Z])))));
}


static int
revolve_gap_contains(const struct revolve_specific *revolve,
    const point_t ray_start, const vect_t ray_direction,
    fastf_t first, fastf_t last)
{
    point_t midpoint;
    const fastf_t distance = first + 0.5 * (last - first);
    VJOIN1(midpoint, ray_start, distance, ray_direction);
    return revolve_local_contains(revolve, midpoint,
	revolve_ray_roundoff(ray_start, distance));
}


/* Proximity selects candidates for inspection, not deletion.  The open
 * intervals on either side of each event distinguish crossings from a
 * shared edge reported by multiple faces or an isolated grazing contact.
 * Distances indistinguishable at ray-coordinate precision form one event. */
static int
revolve_resolve_close_hits(struct hit **hits, size_t *hit_count,
    const struct revolve_specific *revolve, const point_t ray_start,
    const vect_t ray_direction, fastf_t close_tolerance)
{
    size_t output_count = 0;
    fastf_t previous = 0.0;

    for (size_t first = 0; first < *hit_count;) {
	size_t end = first + 1;
	const fastf_t start = hits[first]->hit_dist;
	const fastf_t roundoff = revolve_ray_roundoff(ray_start, start);
	const fastf_t neighborhood = FMAX(close_tolerance, 2.0 * roundoff);
	while (end < *hit_count && hits[end]->hit_dist -
		hits[end - 1]->hit_dist <= neighborhood)
	    ++end;
	if (end == first + 1) {
	    hits[output_count++] = hits[first];
	    previous = start;
	    first = end;
	    continue;
	}

	const fastf_t last = hits[end - 1]->hit_dist;
	int before = first ? revolve_gap_contains(revolve, ray_start,
	    ray_direction, previous, start) : 0;
	if (before < 0)
	    return -1;
	for (size_t event = first; event < end;) {
	    size_t next = event + 1;
	    struct hit *representative = hits[event];
	    while (next < end && hits[next]->hit_dist - hits[event]->hit_dist <=
		    2.0 * roundoff) {
		if (hits[next] < representative)
		    representative = hits[next];
		++next;
	    }
	    const int after = next < *hit_count ? revolve_gap_contains(revolve,
		ray_start, ray_direction, hits[next - 1]->hit_dist,
		hits[next]->hit_dist) : 0;
	    if (after < 0)
		return -1;
	    if (before != after)
		hits[output_count++] = representative;
	    before = after;
	    event = next;
	}
	previous = last;
	first = end;
    }

    *hit_count = output_count;
    return 0;
}


/* A cap edge, prepared-span endpoint or repeated conic root can report an
 * isolated touch.  Check these candidates on the odd-hit recovery path. */
static int
revolve_filter_tangencies(struct hit **hits, size_t *hit_count,
    const struct revolve_specific *revolve, const point_t ray_start,
    const vect_t ray_direction, fastf_t distance_tolerance)
{
    size_t output_count = 0;
    fastf_t previous = 0.0;

    for (size_t hit_index = 0; hit_index < *hit_count; ++hit_index) {
	struct hit *hit = hits[hit_index];
	const fastf_t distance = hit->hit_dist;
	int needs_classification = hit->hit_surfno <= START_FACE_POS &&
	    hit->hit_surfno >= END_FACE_NEG;
	if (hit->hit_surfno >= PREPARED_SURF_BASE) {
	    const size_t segment_index = (size_t)(hit->hit_surfno -
		PREPARED_SURF_BASE);
	    const size_t span_index = (size_t)hit->hit_vpriv[X];
	    if (segment_index < revolve->skt->curve.count &&
		span_index < revolve->curves[segment_index].count) {
		needs_classification = revolve->conics[segment_index].valid;
		const struct rt_sketch_bezier_span *span =
		    &revolve->curves[segment_index].spans[span_index];
		const fastf_t *start = span->ctl_points[0];
		const fastf_t *end = span->ctl_points[span->degree];
		needs_classification = needs_classification ||
		    hypot(hit->hit_point[X] - start[X],
		    hit->hit_point[Y] - start[Y]) <=
		    2.0 * distance_tolerance ||
		    hypot(hit->hit_point[X] - end[X],
		    hit->hit_point[Y] - end[Y]) <=
		    2.0 * distance_tolerance;
	    }
	}
	if (needs_classification) {
	    const fastf_t probe_distance = FMAX(16.0 * distance_tolerance,
		sqrt(DBL_EPSILON) * FMAX(1.0, fabs(distance)));
	    const fastf_t left = hit_index ? FMAX(previous, distance - probe_distance) :
		distance - probe_distance;
	    const fastf_t right = hit_index + 1 < *hit_count ?
		FMIN(hits[hit_index + 1]->hit_dist, distance + probe_distance) :
		distance + probe_distance;
	    const int before_inside = revolve_gap_contains(revolve, ray_start,
		ray_direction, left, distance);
	    const int after_inside = revolve_gap_contains(revolve, ray_start,
		ray_direction, distance, right);
	    if (before_inside < 0 || after_inside < 0)
		return -1;
	    if (before_inside == after_inside) {
		previous = distance;
		continue;
	    }
	}
	previous = distance;
	hits[output_count++] = hit;
    }
    *hit_count = output_count;
    return 0;
}


static void
revolve_direction_range(fastf_t *minimum, fastf_t *maximum,
    fastf_t cosine_coefficient, fastf_t sine_coefficient, fastf_t angle)
{
    const fastf_t start = FMIN(0.0, angle);
    const fastf_t end = FMAX(0.0, angle);
    const fastf_t amplitude = hypot(cosine_coefficient, sine_coefficient);

    if (end - start >= M_2PI) {
	*minimum = -amplitude;
	*maximum = amplitude;
	return;
    }

    *minimum = INFINITY;
    *maximum = -INFINITY;
    include_value(cosine_coefficient * cos(start) +
	sine_coefficient * sin(start), minimum, maximum);
    include_value(cosine_coefficient * cos(end) +
	sine_coefficient * sin(end), minimum, maximum);

    const fastf_t phase = atan2(sine_coefficient, cosine_coefficient);
    for (int extremum = 0; extremum < 2; ++extremum) {
	const fastf_t base = phase + extremum * M_PI;
	const fastf_t turns = ceil((start - base) / M_2PI);
	const fastf_t candidate = base + turns * M_2PI;
	if (candidate <= end)
	    include_value(cosine_coefficient * cos(candidate) +
		sine_coefficient * sin(candidate), minimum, maximum);
    }
}


static int
revolve_bounds(point_t minimum, point_t maximum, const point_t vertex,
    const vect_t x_unit, const vect_t y_unit, const vect_t z_unit,
    const fastf_t sketch_bounds[4], fastf_t angle)
{
    for (int coordinate = 0; coordinate < 3; ++coordinate) {
	fastf_t direction_minimum;
	fastf_t direction_maximum;
	fastf_t radial_minimum = INFINITY;
	fastf_t radial_maximum = -INFINITY;
	const fastf_t axial_first = sketch_bounds[2] * z_unit[coordinate];
	const fastf_t axial_second = sketch_bounds[3] * z_unit[coordinate];

	revolve_direction_range(&direction_minimum, &direction_maximum,
	    x_unit[coordinate], y_unit[coordinate], angle);
	include_value(sketch_bounds[0] * direction_minimum,
	    &radial_minimum, &radial_maximum);
	include_value(sketch_bounds[0] * direction_maximum,
	    &radial_minimum, &radial_maximum);
	include_value(sketch_bounds[1] * direction_minimum,
	    &radial_minimum, &radial_maximum);
	include_value(sketch_bounds[1] * direction_maximum,
	    &radial_minimum, &radial_maximum);

	minimum[coordinate] = vertex[coordinate] +
	    FMIN(axial_first, axial_second) + radial_minimum;
	maximum[coordinate] = vertex[coordinate] +
	    FMAX(axial_first, axial_second) + radial_maximum;
	if (!isfinite(minimum[coordinate]) || !isfinite(maximum[coordinate]))
	    return -1;
    }
    return 0;
}

/**
 * Routine to make a new REVOLVE solid. The only purpose of this routine
 * is to initialize the internal to legal values (e.g., vls)
 */
C_DECL int
rt_revolve_make(const struct rt_functab *ftp, struct rt_db_internal *intern, const char *UNUSED(variant), const point_t UNUSED(origin), double UNUSED(scale))
{
    struct rt_revolve_internal *rev;

    intern->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern->idb_type = ID_REVOLVE;
    BU_ASSERT(&OBJ[intern->idb_type] == ftp);

    intern->idb_meth = ftp;
    BU_ALLOC(rev, struct rt_revolve_internal);

    intern->idb_ptr = (void *)rev;
    rev->magic = RT_REVOLVE_INTERNAL_MAGIC;

    BU_VLS_INIT(&rev->sketch_name);
    rev->skt = NULL;
    return BRLCAD_OK;
}


/**
 * Calculate a bounding RPP around a sketch
 */
C_DECL int
rt_revolve_bbox(struct rt_db_internal *ip, point_t *min, point_t *max, const struct bn_tol *UNUSED(tol)) {
    struct rt_revolve_internal *rip;
    vect_t xUnit, yUnit, zUnit;
    fastf_t bounds[4]; /* 2D sketch bounds */
    int result;

    int *endcount = NULL;
    size_t nseg, i, j, k;

    RT_CK_DB_INTERNAL(ip);
    rip = (struct rt_revolve_internal *)ip->idb_ptr;
    RT_REVOLVE_CK_MAGIC(rip);

    if (!revolve_valid(rip)) {
	return -1;
    }

    /* count the number of times an endpoint is used:
     * if even, the point is ok
     * if odd, the point is at the end of a path
     */
    endcount = (int *)bu_calloc(rip->skt->vert_count, sizeof(int), "endcount");
    nseg = rip->skt->curve.count;

    for (i=0; i<nseg; i++) {
	uint32_t *lng;
	struct line_seg *lsg;
	struct carc_seg *csg;
	struct nurb_seg *nsg;
	struct bezier_seg *bsg;

	lng = (uint32_t *)rip->skt->curve.segment[i];

	switch (*lng) {
	    case CURVE_LSEG_MAGIC:
		lsg = (struct line_seg *)lng;
		endcount[lsg->start]++;
		endcount[lsg->end]++;
		break;
	    case CURVE_CARC_MAGIC:
		csg = (struct carc_seg *)lng;
		if (csg->radius <= 0.0) break;
		endcount[csg->start]++;
		endcount[csg->end]++;
		break;
	    case CURVE_BEZIER_MAGIC:
		bsg = (struct bezier_seg *)lng;
		endcount[bsg->ctl_points[0]]++;
		endcount[bsg->ctl_points[bsg->degree]]++;
		break;
	    case CURVE_NURB_MAGIC:
		nsg = (struct nurb_seg *)lng;
		endcount[nsg->ctl_points[0]]++;
		endcount[nsg->ctl_points[nsg->c_size-1]]++;
		break;
	    default:
		bu_log("rt_revolve_prep: ERROR: unrecognized segment type!\n");
		break;
	}
    }

    /* convert endcounts to store which endpoints are odd */
    for (i=0, j=0; i<rip->skt->vert_count; i++) {
	if (endcount[i] % 2 != 0) {
	    /* add 'i' to list, insertion sort by vert[i][Y] */
	    for (k=j; k>0; k--) {
		if ((ZERO(rip->skt->verts[i][Y] - rip->skt->verts[endcount[k-1]][Y])
		     && rip->skt->verts[i][X] > rip->skt->verts[endcount[k-1]][X])
		    || (!ZERO(rip->skt->verts[i][Y] - rip->skt->verts[endcount[k-1]][Y])
			&& rip->skt->verts[i][Y] < rip->skt->verts[endcount[k-1]][Y])) {
		    endcount[k] = endcount[k-1];
		} else {
		    break;
		}
	    }
	    endcount[k] = i;
	    j++;
	}
    }
    while (j < rip->skt->vert_count)
	endcount[j++] = -1;

    /* bounding volume */
    rt_sketch_bounds(rip->skt, bounds);
    if (endcount[0] != -1 && bounds[0] > 0) bounds[0] = 0;
    result = revolve_frame(xUnit, yUnit, zUnit, rip);
    if (!result)
	result = revolve_bounds(*min, *max, rip->v3d, xUnit, yUnit,
	    zUnit, bounds, rip->ang);
    bu_free(endcount, "endcount");
    return result;
}

/**
 * Given a pointer to a GED database record, and a transformation
 * matrix, determine if this is a valid REVOLVE, and if so, precompute
 * various terms of the formula.
 *
 * Returns -
 * 0 REVOLVE is OK
 * !0 Error in description
 *
 * Implicit return -
 * A struct revolve_specific is created, and its address is stored
 * in stp->st_specific for use by revolve_shot().
 */
C_DECL int
rt_revolve_prep(struct soltab *stp, struct rt_db_internal *ip, struct rt_i *rtip)
{
    struct rt_revolve_internal *rip;
    struct revolve_specific *rev;

    vect_t xEnd, yEnd;
    vect_t xUnit, yUnit, zUnit;
    vect_t diagonal;

    int *endcount = NULL;
    size_t nseg, i, j, k;

    if (rtip) RT_CK_RTI(rtip);

    RT_CK_DB_INTERNAL(ip);
    rip = (struct rt_revolve_internal *)ip->idb_ptr;
    RT_REVOLVE_CK_MAGIC(rip);

    if (!revolve_valid(rip)) {
	return -1;
    }
    if (revolve_frame(xUnit, yUnit, zUnit, rip))
	return -1;

    stp->st_id = ID_REVOLVE;
    stp->st_meth = &OBJ[ID_REVOLVE];

    BU_GET(rev, struct revolve_specific);
    stp->st_specific = (void *)rev;
    rev->skt = NULL;
    rev->curves = NULL;
    rev->span_bounds = NULL;
    rev->conics = NULL;
    rev->ends = NULL;
    rev->sketch_name = NULL;

    VMOVE(rev->v3d, rip->v3d);
    VMOVE(rev->xUnit, xUnit);
    VMOVE(rev->yUnit, yUnit);
    VMOVE(rev->zUnit, zUnit);

    rev->ang = rip->ang;
    rev->sketch_name = bu_strdup(bu_vls_addr(&rip->sketch_name));
    rev->skt = rt_copy_sketch(rip->skt);
    if (!rev->skt) {
	rt_revolve_free(stp);
	return -1;
    }
    rev->curves = (struct rt_sketch_bezier_curve *)bu_calloc(
	rev->skt->curve.count, sizeof(struct rt_sketch_bezier_curve),
	"revolve Bezier curves");
    rev->span_bounds = (struct revolve_span_bounds **)bu_calloc(
	rev->skt->curve.count, sizeof(struct revolve_span_bounds *),
	"revolve span bounds");
    rev->conics = (struct revolve_conic *)bu_calloc(
	rev->skt->curve.count, sizeof(struct revolve_conic),
	"revolve conics");
    for (i = 0; i < rev->skt->curve.count; ++i) {
	if (rt_sketch_segment_to_beziers(&rev->curves[i], rev->skt, i)) {
	    rt_revolve_free(stp);
	    return -1;
	}
	rev->span_bounds[i] = (struct revolve_span_bounds *)bu_calloc(
	    rev->curves[i].count, sizeof(struct revolve_span_bounds),
	    "revolve span bounds");
	for (size_t span_index = 0;
		span_index < rev->curves[i].count; ++span_index)
	    revolve_prepare_span_bounds(&rev->span_bounds[i][span_index],
		&rev->curves[i].spans[span_index]);
	const uint32_t *magic =
	    (const uint32_t *)rev->skt->curve.segment[i];
	if (*magic == CURVE_CARC_MAGIC) {
	    struct revolve_conic *conic = &rev->conics[i];
	    conic->valid = rt_sketch_arc_parameters(conic->center,
		&conic->radius, &conic->start_angle, &conic->sweep_angle,
		rev->skt, (const struct carc_seg *)magic);
	}
    }

    /* calculate end plane */
    VSCALE(xEnd, rev->xUnit, cos(rev->ang));
    VSCALE(yEnd, rev->yUnit, sin(rev->ang));
    VADD2(rev->rEnd, xEnd, yEnd);
    VUNITIZE(rev->rEnd);

    /* check the sketch - degree & closed/open */

    /* count the number of times an endpoint is used:
     * if even, the point is ok
     * if odd, the point is at the end of a path
     */
    endcount = (int *)bu_calloc(rev->skt->vert_count, sizeof(int), "endcount");
    nseg = rev->skt->curve.count;

    for (i=0; i<nseg; i++) {
	uint32_t *lng;
	struct line_seg *lsg;
	struct carc_seg *csg;
	struct nurb_seg *nsg;
	struct bezier_seg *bsg;

	lng = (uint32_t *)rev->skt->curve.segment[i];

	switch (*lng) {
	    case CURVE_LSEG_MAGIC:
		lsg = (struct line_seg *)lng;
		endcount[lsg->start]++;
		endcount[lsg->end]++;
		break;
	    case CURVE_CARC_MAGIC:
		csg = (struct carc_seg *)lng;
		if (csg->radius <= 0.0) break;
		endcount[csg->start]++;
		endcount[csg->end]++;
		break;
	    case CURVE_BEZIER_MAGIC:
		bsg = (struct bezier_seg *)lng;
		endcount[bsg->ctl_points[0]]++;
		endcount[bsg->ctl_points[bsg->degree]]++;
		break;
	    case CURVE_NURB_MAGIC:
		nsg = (struct nurb_seg *)lng;
		endcount[nsg->ctl_points[0]]++;
		endcount[nsg->ctl_points[nsg->c_size-1]]++;
		break;
	    default:
		bu_log("rt_revolve_prep: ERROR: unrecognized segment type!\n");
		break;
	}
    }

    /* convert endcounts to store which endpoints are odd */
    for (i=0, j=0; i<rip->skt->vert_count; i++) {
	if (endcount[i] % 2 != 0) {
	    /* add 'i' to list, insertion sort by vert[i][Y] */
	    for (k=j; k>0; k--) {
		if ((ZERO(rip->skt->verts[i][Y] - rip->skt->verts[endcount[k-1]][Y])
		     && rip->skt->verts[i][X] > rip->skt->verts[endcount[k-1]][X])
		    || (!ZERO(rip->skt->verts[i][Y] - rip->skt->verts[endcount[k-1]][Y])
			&& rip->skt->verts[i][Y] < rip->skt->verts[endcount[k-1]][Y])) {
		    endcount[k] = endcount[k-1];
		} else {
		    break;
		}
	    }
	    endcount[k] = i;
	    j++;
	}
    }
    while (j < rev->skt->vert_count)
	endcount[j++] = -1;

    rev->ends = endcount;

    /* bounding volume */
    rt_sketch_bounds(rev->skt, rev->bounds);
    if (endcount[0] != -1 && rev->bounds[0] > 0) rev->bounds[0] = 0;
    if (revolve_bounds(stp->st_min, stp->st_max, rev->v3d,
	    rev->xUnit, rev->yUnit, rev->zUnit, rev->bounds, rev->ang)) {
	rt_revolve_free(stp);
	return -1;
    }
    VBLEND2(stp->st_center, 0.5, stp->st_min, 0.5, stp->st_max);
    VSUB2(diagonal, stp->st_max, stp->st_min);
    stp->st_aradius = stp->st_bradius = 0.5 * MAGNITUDE(diagonal);

    return 0;			/* OK */
}


C_DECL void
rt_revolve_print(const struct soltab *stp)
{
    const struct revolve_specific *rev =
	(struct revolve_specific *)stp->st_specific;

    VPRINT("V", rev->v3d);
    VPRINT("Axis", rev->zUnit);
    VPRINT("Start", rev->xUnit);
    VPRINT("End", rev->rEnd);
    fprintf(stderr, "angle = %g\n", rev->ang);
    fprintf(stderr, "sketch = %s\n", rev->sketch_name);
}


/**
 * Intersect a ray with a revolve.  If an intersection occurs, a struct
 * seg will be acquired and filled in.
 *
 * Returns -
 * 0 MISS
 * >0 HIT
 */
C_DECL int
rt_revolve_shot(struct soltab *stp, struct xray *rp, struct application *ap, struct seg *seghead)
{
    struct revolve_specific *rev =
	(struct revolve_specific *)stp->st_specific;
    struct seg *segp;

    struct hit *hitp;
    struct hit *hits[MAX_HITS], hit[MAX_HITS];

    size_t i, nseg, nhits;

    point_t pr, xlated;
    vect_t vr;

    fastf_t angle;
    point2d_t hit2d, pt1;

    nhits = 0;

    vr[X] = VDOT(rev->xUnit, rp->r_dir);
    vr[Y] = VDOT(rev->yUnit, rp->r_dir);
    vr[Z] = VDOT(rev->zUnit, rp->r_dir);

    VSUB2(xlated, rp->r_pt, rev->v3d);
    pr[X] = VDOT(rev->xUnit, xlated);
    pr[Y] = VDOT(rev->yUnit, xlated);
    pr[Z] = VDOT(rev->zUnit, xlated);

    const fastf_t distance_tolerance = ap && ap->a_rt_i ?
	ap->a_rt_i->rti_tol.dist : RT_LEN_TOL;
    if (fabs(rev->ang) < M_2PI) {
	if (revolve_cap_hit(hit, &nhits, rev, pr, vr, 0.0, 1,
		distance_tolerance) ||
	    revolve_cap_hit(hit, &nhits, rev, pr, vr, rev->ang, 0,
		distance_tolerance))
	    return -1;
    }

    /* Open chains close in planes of constant height. Intersect them
     * directly, including shallow rays and rays through the axis. */
    if (!NEAR_ZERO(vr[Z], DBL_EPSILON)) {
	for (i=0; i<rev->skt->vert_count && rev->ends[i] != -1; i++) {
	    V2MOVE(pt1, rev->skt->verts[rev->ends[i]]);
	    const fastf_t distance = (pt1[Y] - pr[Z]) / vr[Z];
	    point_t local_hit;
	    VJOIN1(local_hit, pr, distance, vr);
	    hit2d[Y] = pt1[Y];
	    hit2d[X] = copysign(hypot(local_hit[X], local_hit[Y]), pt1[X]);
	    if (fabs(hit2d[X]) < fabs(pt1[X])) {
		/* valid hit */
		if (nhits >= MAX_HITS) return -1; /* too many hits */
		hitp = &hit[nhits++];
		hitp->hit_magic = RT_HIT_MAGIC;
		hitp->hit_dist = distance;
		VMOVE(hitp->hit_vpriv, local_hit);
		hitp->hit_point[X] = hit2d[X];
		hitp->hit_point[Y] = hit2d[Y];
		hitp->hit_point[Z] = 0;

		if (!revolve_sweep_angle(&angle, hitp->hit_vpriv,
			pt1[X], rev->ang)) {
		    nhits--;
		    continue;
		}
		hit2d[X] = -hit2d[X];
		if ((angle + M_PI < FMIN(0.0, rev->ang) ||
			angle - M_PI > FMAX(0.0, rev->ang))
			   && rt_sketch_contains(rev->skt, hit2d)
			   && hit2d[X] > 0) {
		    nhits--;
		    continue;
		}
		/* X and Y are used for uv(), Z is used for norm() */
		hitp->hit_vpriv[X] = pt1[X];
		hitp->hit_vpriv[Y] = angle;
		if (i+1 < rev->skt->vert_count && rev->ends[i+1] != -1 &&
		    NEAR_EQUAL(rev->skt->verts[rev->ends[i]][Y],
			       rev->skt->verts[rev->ends[i+1]][Y], SQRT_SMALL_FASTF)) {
		    hitp->hit_vpriv[Z] = rev->skt->verts[rev->ends[i+1]][X];
		    i++;
		    if (fabs(hit2d[X]) < fabs(hitp->hit_vpriv[Z])) {
			nhits--;
		    }
		} else {
		    hitp->hit_vpriv[Z] = 0;
		}
		hitp->hit_surfno = revolve_open_cap_surface(rev,
		    hitp->hit_vpriv[X], hitp->hit_vpriv[Z], pt1[Y]);
	    }
	}
    }

    /* Intersect every prepared profile span with the ray surface. */
    nseg = rev->skt->curve.count;
    for (i=0; i<nseg; i++) {
	if (revolve_curve_hits(hit, &nhits, rev, i, pr, vr,
		distance_tolerance))
	    return -1;
    }

    for (i = 0; i < nhits; ++i) {
	size_t position = i;
	while (position && hits[position - 1]->hit_dist > hit[i].hit_dist) {
	    hits[position] = hits[position - 1];
	    --position;
	}
	hits[position] = &hit[i];
    }
    if (nhits > 1 && revolve_resolve_close_hits(hits, &nhits, rev, pr, vr,
	    FMIN(distance_tolerance, RT_LEN_TOL)))
	return -1;
    if ((nhits % 2) && revolve_filter_tangencies(hits, &nhits,
	    rev, pr, vr, distance_tolerance))
	return -1;

    if (nhits%2 != 0) {
	bu_log("odd number of hits: %zu\n", nhits);
	for (i=0; i<nhits; i++) {
	    bu_log("\t(%6.2f, %6.2f)\t%6.2f\t%2d\n",
		   hits[i]->hit_point[X], hits[i]->hit_point[Y], hits[i]->hit_dist, hits[i]->hit_surfno);
	}
	return -1;
    }

    for (i = 0; i < nhits; i += 2) {
	RT_GET_SEG(segp, ap->a_resource);
	segp->seg_stp = stp;
	segp->seg_in = *hits[i];
	segp->seg_out = *hits[i + 1];
	BU_LIST_INSERT(&(seghead->l), &(segp->l));
    }

    return nhits;
}


/**
 * Baseline flat-array vshot: delegates to the scalar shot via rt_vshot_via_shot().
 */
C_DECL void
rt_revolve_vshot(struct soltab *stp[], struct xray *rp[], struct seg *segp, int n, struct application *ap)
{
    rt_vshot_via_shot(rt_revolve_shot, stp, rp, segp, n, ap);
}


/**
 * Given ONE ray distance, return the normal and entry/exit point.
 */
C_DECL void
rt_revolve_norm(struct hit *hitp, struct soltab *stp, struct xray *rp)
{
    struct revolve_specific *rev =
	(struct revolve_specific *)stp->st_specific;
    vect_t n, nT;

    VJOIN1(hitp->hit_point, rp->r_pt, hitp->hit_dist, rp->r_dir);

/*
  XXX debug printing
  VPRINT("hitp", hitp->hit_point);
  VPRINT("vpriv", hitp->hit_vpriv);
*/

    switch (hitp->hit_surfno) {
	case START_FACE_POS:
	    VREVERSE(hitp->hit_normal, rev->yUnit);
	    break;
	case START_FACE_NEG:
	    VMOVE(hitp->hit_normal, rev->yUnit);
	    break;
	case END_FACE_POS:
	    VCROSS(hitp->hit_normal, rev->zUnit, rev->rEnd);
	    VUNITIZE(hitp->hit_normal);
	    break;
	case END_FACE_NEG:
	    VCROSS(hitp->hit_normal, rev->rEnd, rev->zUnit);
	    VUNITIZE(hitp->hit_normal);
	    break;
	default:
	    if (hitp->hit_surfno >= PREPARED_SURF_BASE) {
		const size_t segment_index =
		    (size_t)(hitp->hit_surfno - PREPARED_SURF_BASE);
		if (segment_index < rev->skt->curve.count &&
			rev->conics[segment_index].valid) {
		    vect_t translated;
		    point_t local_hit;
		    point2d_t profile_point;
		    point2d_t profile_probe;
		    vect2d_t profile_normal;
		    fastf_t radial_distance;
		    VSUB2(translated, hitp->hit_point, rev->v3d);
		    VSET(local_hit, VDOT(translated, rev->xUnit),
			VDOT(translated, rev->yUnit),
			VDOT(translated, rev->zUnit));
		    radial_distance = hypot(local_hit[X], local_hit[Y]);
		    V2SET(profile_point, hitp->hit_vpriv[Z], local_hit[Z]);
		    V2SUB2(profile_normal, profile_point,
			rev->conics[segment_index].center);
		    if (radial_distance > SMALL_FASTF &&
			MAGNITUDE2(profile_normal) > SMALL_FASTF) {
			const fastf_t radius_sign = profile_point[X] < 0.0 ?
			    -1.0 : 1.0;
			const fastf_t probe_distance = FMAX(4.0 * RT_LEN_TOL,
			    sqrt(DBL_EPSILON) * FMAX(1.0,
				hypot(profile_point[X], profile_point[Y])));
			V2UNITIZE(profile_normal);
			V2JOIN1(profile_probe, profile_point, probe_distance,
			    profile_normal);
			if (revolve_profile_contains(rev, profile_probe,
				RT_LEN_TOL) > 0)
			    V2REVERSE(profile_normal, profile_normal);
			VSET(n,
			    radius_sign * profile_normal[X] * local_hit[X] /
				radial_distance,
			    radius_sign * profile_normal[X] * local_hit[Y] /
				radial_distance,
			    profile_normal[Y]);
			nT[X] = rev->xUnit[X] * n[X] +
			    rev->yUnit[X] * n[Y] + rev->zUnit[X] * n[Z];
			nT[Y] = rev->xUnit[Y] * n[X] +
			    rev->yUnit[Y] * n[Y] + rev->zUnit[Y] * n[Z];
			nT[Z] = rev->xUnit[Z] * n[X] +
			    rev->yUnit[Z] * n[Y] + rev->zUnit[Z] * n[Z];
			VUNITIZE(nT);
			VMOVE(hitp->hit_normal, nT);
		    }
		    break;
		}
		const size_t span_index = (size_t)hitp->hit_vpriv[X];
		const fastf_t parameter = hitp->hit_vpriv[Y];
		if (segment_index < rev->skt->curve.count &&
			span_index < rev->curves[segment_index].count) {
		    const struct rt_sketch_bezier_span *span =
			&rev->curves[segment_index].spans[span_index];
		    fastf_t inline_work[3 *
			(REVOLVE_ROOT_INLINE_DEGREE + 1)];
		    fastf_t *work = inline_work;
		    int heap_work = 0;
		    point2d_t profile_point;
		    point2d_t profile_probe;
		    vect2d_t tangent;
		    vect2d_t profile_normal;
		    vect_t translated;
		    point_t local_hit;
		    fastf_t radial_distance;
		    if (span->degree > REVOLVE_ROOT_INLINE_DEGREE) {
			work = (fastf_t *)bu_malloc(3 *
			    ((size_t)span->degree + 1) * sizeof(fastf_t),
			    "REVOLVE normal workspace");
			heap_work = 1;
		    }
		    VSUB2(translated, hitp->hit_point, rev->v3d);
		    VSET(local_hit, VDOT(translated, rev->xUnit),
			VDOT(translated, rev->yUnit),
			VDOT(translated, rev->zUnit));
		    radial_distance = hypot(local_hit[X], local_hit[Y]);
		    if (!bezier_point_tangent(span, parameter, profile_point,
			    tangent, work) && radial_distance > SMALL_FASTF) {
			const fastf_t radius_sign = profile_point[X] < 0.0 ?
			    -1.0 : 1.0;
			const fastf_t probe_distance = FMAX(4.0 * RT_LEN_TOL,
			    sqrt(DBL_EPSILON) * FMAX(1.0,
				hypot(profile_point[X], profile_point[Y])));
			V2SET(profile_normal, tangent[Y], -tangent[X]);
			V2UNITIZE(profile_normal);
			V2JOIN1(profile_probe, profile_point, probe_distance,
			    profile_normal);
			if (revolve_profile_contains(rev, profile_probe,
				RT_LEN_TOL) > 0)
			    V2REVERSE(profile_normal, profile_normal);
			VSET(n,
			    radius_sign * profile_normal[X] * local_hit[X] /
				radial_distance,
			    radius_sign * profile_normal[X] * local_hit[Y] /
				radial_distance,
			    profile_normal[Y]);
			nT[X] = rev->xUnit[X] * n[X] +
			    rev->yUnit[X] * n[Y] + rev->zUnit[X] * n[Z];
			nT[Y] = rev->xUnit[Y] * n[X] +
			    rev->yUnit[Y] * n[Y] + rev->zUnit[Y] * n[Z];
			nT[Z] = rev->xUnit[Z] * n[X] +
			    rev->yUnit[Z] * n[Y] + rev->zUnit[Z] * n[Z];
			VUNITIZE(nT);
			VMOVE(hitp->hit_normal, nT);
		    }
		    if (heap_work)
			bu_free(work, "REVOLVE normal workspace");
		}
		break;
	    }
	    VMOVE(n, hitp->hit_vpriv);
	    n[Z] *= sqrt((hitp->hit_vpriv[X] * hitp->hit_vpriv[X]) + (hitp->hit_vpriv[Y] * hitp->hit_vpriv[Y]));

	    if (hitp->hit_surfno == HORIZ_SURF_POS ||
		    hitp->hit_surfno == HORIZ_SURF_NEG) {
		VSET(n, 0, 0,
		    hitp->hit_surfno == HORIZ_SURF_POS ? 1 : -1);
	    }

	    nT[X] = (rev->xUnit[X] * n[X])
		+ (rev->yUnit[X] * n[Y])
		+ (rev->zUnit[X] * n[Z]);
	    nT[Y] = (rev->xUnit[Y] * n[X])
		+ (rev->yUnit[Y] * n[Y])
		+ (rev->zUnit[Y] * n[Z]);
	    nT[Z] = (rev->xUnit[Z] * n[X])
		+ (rev->yUnit[Z] * n[Y])
		+ (rev->zUnit[Z] * n[Z]);

	    VUNITIZE(nT);
	    if (hitp->hit_surfno == HORIZ_SURF_POS ||
		    hitp->hit_surfno == HORIZ_SURF_NEG) {
		VMOVE(hitp->hit_normal, nT);
		break;
	    }

/* XXX Debug printing
   VPRINT("xUnit", rev->xUnit);
   VPRINT("yUnit", rev->yUnit);
   VPRINT("zUnit", rev->zUnit);
   VPRINT("n", n);
   VPRINT("nT", nT);
*/

	    if (VDOT(nT, rp->r_dir) < 0) {
		VMOVE(hitp->hit_normal, nT);
	    } else {
		VREVERSE(hitp->hit_normal, nT);
	    }
	    break;
    }
}


/**
 * Return the curvature of the revolve.
 */
C_DECL void
rt_revolve_curve(struct curvature *cvp, struct hit *hitp, struct soltab *stp)
{
    if (!cvp || !hitp)
	return;
    RT_CK_HIT(hitp);
    if (stp) RT_CK_SOLTAB(stp);

    cvp->crv_c1 = cvp->crv_c2 = 0;

    /* any tangent direction */
    bn_vec_ortho(cvp->crv_pdir, hitp->hit_normal);
}


/**
 * For a hit on the surface of an revolve, return the (u, v) coordinates
 * of the hit point, 0 <= u, v <= 1.

 * u = azimuth,  v = elevation
 */
C_DECL void
rt_revolve_uv(struct application *ap, struct soltab *stp, struct hit *hitp, struct uvcoord *uvp)
{
    struct revolve_specific *rev = (struct revolve_specific *)stp->st_specific;

    point_t hitpoint;
    fastf_t angle;
    uint32_t *lng;
    struct line_seg *lsg;

    /*
    struct carc_seg *csg;
    struct nurb_seg *nsg;
    struct bezier_seg *bsg;
    */

    if (ap) RT_CK_APPLICATION(ap);

    VJOIN1(hitpoint, hitp->hit_rayp->r_pt, hitp->hit_dist, hitp->hit_rayp->r_dir);

    switch (hitp->hit_surfno) {
	case START_FACE_POS:
	case START_FACE_NEG:
	case END_FACE_POS:
	case END_FACE_NEG:
	    uvp->uv_u = fabs((hitp->hit_vpriv[X] - rev->bounds[0]) / (rev->bounds[1] - rev->bounds[0]));
	    uvp->uv_v = fabs((hitp->hit_vpriv[Y] - rev->bounds[2]) / (rev->bounds[3] - rev->bounds[2]));
	    break;
	case HORIZ_SURF_POS:
	case HORIZ_SURF_NEG:
	    hitpoint[Z] = 0;

	    /* Y is the angle: [0, 2pi] */
	    uvp->uv_u = hitp->hit_vpriv[Y] / rev->ang;

	    /* X is the coord of the endpoint that we're connecting to the revolve axis */
	    uvp->uv_v = fabs((MAGNITUDE(hitpoint) - hitp->hit_vpriv[Z])
			     / (hitp->hit_vpriv[X]- hitp->hit_vpriv[Z]));
	    /* bu_log("\tmin: %3.2f\tmax: %3.2f\n", hitp->hit_vpriv[Z], hitp->hit_vpriv[X]); */
	    break;
	default:
	    if (hitp->hit_surfno >= PREPARED_SURF_BASE) {
		const size_t segment_index =
		    (size_t)(hitp->hit_surfno - PREPARED_SURF_BASE);
		const size_t span_index = (size_t)hitp->hit_vpriv[X];
		const fastf_t parameter = hitp->hit_vpriv[Y];
		vect_t translated;
		point_t local_hit;
		fastf_t sweep_angle = 0.0;
		VSUB2(translated, hitpoint, rev->v3d);
		VSET(local_hit, VDOT(translated, rev->xUnit),
		    VDOT(translated, rev->yUnit),
		    VDOT(translated, rev->zUnit));
		if (revolve_sweep_angle(&sweep_angle, local_hit,
			hitp->hit_vpriv[Z], rev->ang) && !ZERO(rev->ang))
		    uvp->uv_u = sweep_angle / rev->ang;
		else
		    uvp->uv_u = 0.0;
		if (segment_index < rev->skt->curve.count &&
			span_index < rev->curves[segment_index].count)
		    uvp->uv_v = (span_index + parameter) /
			(fastf_t)rev->curves[segment_index].count;
		else
		    uvp->uv_v = 0.0;
		break;
	    }
	    angle = atan2(hitp->hit_vpriv[Y], hitp->hit_vpriv[X]);
	    if (angle < 0) angle += M_2PI;
	    uvp->uv_u = angle / rev->ang;

	    lng = (uint32_t *)rev->skt->curve.segment[hitp->hit_surfno];

	    switch (*lng) {
		case CURVE_LSEG_MAGIC:
		    lsg = (struct line_seg *)lng;
		    if (ZERO(1.0/hitp->hit_vpriv[Z])) {
			/* use hitpoint radius and sketch's X values */
			hitpoint[Z] = 0;
			uvp->uv_v = (MAGNITUDE(hitpoint) - rev->skt->verts[lsg->end][X]) /
			    (rev->skt->verts[lsg->start][X] - rev->skt->verts[lsg->end][X]);
		    } else {
			/* use hitpoint Z and sketch's Y values */
			uvp->uv_v = (hitpoint[Z] - rev->skt->verts[lsg->end][Y]) /
			    (rev->skt->verts[lsg->start][Y] - rev->skt->verts[lsg->end][Y]);
		    }
		    break;
		case CURVE_CARC_MAGIC:
		    /* csg = (struct carc_seg *)lng; */
		    break;
		case CURVE_BEZIER_MAGIC:
		    /* bsg = (struct bezier_seg *)lng; */
		    break;
		case CURVE_NURB_MAGIC:
		    /* nsg = (struct nurb_seg *)lng; */
		    break;
		default:
		    bu_log("rt_revolve_prep: ERROR: unrecognized segment type!\n");
		    break;
	    }

	    break;
    }
    if (uvp->uv_v > 1 || uvp->uv_v < 0 || uvp->uv_u > 1 || uvp->uv_u < 0) {
	bu_log("UV error:\t%d\t%2.2f\t%2.2f\t", hitp->hit_surfno, uvp->uv_u, uvp->uv_v);
	bu_log("\tX: (%3.2f, %3.2f)\tY: (%3.2f, %3.2f)\n", rev->bounds[0], rev->bounds[1], rev->bounds[2], rev->bounds[3]);
    }
    /* sanity checks */
    if (uvp->uv_u < 0.0)
	uvp->uv_u = 0.0;
    else if (uvp->uv_u > 1.0)
	uvp->uv_u = 1.0;
    if (uvp->uv_v < 0.0)
	uvp->uv_v = 0.0;
    else if (uvp->uv_v > 1.0)
	uvp->uv_v = 1.0;
}


static void
revolve_free_sketch(struct rt_sketch_internal *skt)
{
    if (!skt)
	return;

    struct rt_db_internal sketch_ip;
    RT_DB_INTERNAL_INIT(&sketch_ip);
    sketch_ip.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    sketch_ip.idb_type = ID_SKETCH;
    sketch_ip.idb_ptr = skt;
    sketch_ip.idb_meth = &OBJ[ID_SKETCH];
    rt_db_free_internal(&sketch_ip);
}


C_DECL void
rt_revolve_free(struct soltab *stp)
{
    struct revolve_specific *revolve =
	(struct revolve_specific *)stp->st_specific;
    if (!revolve)
	return;

    if (revolve->ends)
	bu_free(revolve->ends, "endcount");
    if (revolve->sketch_name)
	bu_free(revolve->sketch_name, "revolve sketch name");
    if (revolve->curves) {
	for (size_t segment_index = 0;
		revolve->skt && segment_index < revolve->skt->curve.count;
		++segment_index)
	    rt_sketch_bezier_curve_free(&revolve->curves[segment_index]);
	bu_free(revolve->curves, "revolve Bezier curves");
    }
    if (revolve->span_bounds) {
	for (size_t segment_index = 0;
		revolve->skt && segment_index < revolve->skt->curve.count;
		++segment_index) {
	    if (revolve->span_bounds[segment_index])
		bu_free(revolve->span_bounds[segment_index],
		    "revolve span bounds");
	}
	bu_free(revolve->span_bounds, "revolve span bounds");
    }
    if (revolve->conics)
	bu_free(revolve->conics, "revolve conics");
    revolve_free_sketch(revolve->skt);
    BU_PUT(revolve, struct revolve_specific);
    stp->st_specific = NULL;
}

#define VVECT_INIT16 {VINIT_ZERO, VINIT_ZERO, VINIT_ZERO, VINIT_ZERO, VINIT_ZERO, VINIT_ZERO, VINIT_ZERO, VINIT_ZERO, VINIT_ZERO, VINIT_ZERO, VINIT_ZERO, VINIT_ZERO, VINIT_ZERO, VINIT_ZERO, VINIT_ZERO, VINIT_ZERO}

C_DECL int
rt_revolve_plot(struct bu_list *vhead, struct rt_db_internal *ip, const struct bg_tess_tol *ttol, const struct bn_tol *UNUSED(tol), const struct bview *UNUSED(info))
{
    struct rt_revolve_internal *rip;

    size_t nvert, narc, nadd, nseg, i, j, k;
    point2d_t *verts;
    struct rt_curve *crv;

    vect_t ell[16] = VVECT_INIT16;
    vect_t cir[16], ucir[16], height, xdir, ydir, ux, uy, uz, rEnd, xEnd, yEnd;
    fastf_t cos22_5 = 0.9238795325112867385;
    fastf_t cos67_5 = 0.3826834323650898373;
    int *endcount = NULL, ang_sign;
    point_t add, add2, add3;

    BU_CK_LIST_HEAD(vhead);
    RT_CK_DB_INTERNAL(ip);
    struct bu_list *vlfree = &rt_vlfree;
    rip = (struct rt_revolve_internal *)ip->idb_ptr;
    RT_REVOLVE_CK_MAGIC(rip);
    if (!rip->skt)
	return -1;

    nseg = rip->skt->curve.count;
    nvert = rip->skt->vert_count;

    if (nseg && !nvert) {
	bu_log("Trying to plot a revolve with segments but no vertices??\n");
	return -1;
    }

    verts = rip->skt->verts;
    crv = &rip->skt->curve;

    if (rip->ang < M_2PI) {
	narc = ceil(fabs(rip->ang * 8 * M_1_PI));
    } else {
	narc = 16;
    }
    VSCALE(xEnd, rip->r, cos(rip->ang));
    VCROSS(rEnd, rip->axis3d, rip->r);	/* using rEnd for temp storage */
    VSCALE(yEnd, rEnd, sin(rip->ang));
    VADD2(rEnd, xEnd, yEnd);

    VMOVE(uz, rip->axis3d);
    VMOVE(ux, rip->r);
    VCROSS(uy, uz, ux);

    VUNITIZE(ux);
    VUNITIZE(uy);
    VUNITIZE(uz);

    /* setup unit circle to be scaled */
    ang_sign = rip->ang < 0 ? -1 : 1;
    VMOVE(ucir[ 0], ux);
    VREVERSE(ucir[ 8], ucir[0]);

    VSCALE(xdir, ux, cos22_5);
    VSCALE(ydir, uy, ang_sign * cos67_5);
    VADD2(ucir[ 1], xdir, ydir);
    VREVERSE(ucir[ 9], ucir[1]);
    VREVERSE(xdir, xdir);
    VADD2(ucir[ 7], xdir, ydir);
    VREVERSE(ucir[15], ucir[7]);

    VSCALE(xdir, ux, M_SQRT1_2);
    VSCALE(ydir, uy, ang_sign * M_SQRT1_2);
    VADD2(ucir[ 2], xdir, ydir);
    VREVERSE(ucir[10], ucir[2]);
    VREVERSE(xdir, xdir);
    VADD2(ucir[ 6], xdir, ydir);
    VREVERSE(ucir[14], ucir[6]);


    VSCALE(xdir, ux, cos67_5);
    VSCALE(ydir, uy, ang_sign * cos22_5);
    VADD2(ucir[ 3], xdir, ydir);
    VREVERSE(ucir[11], ucir[3]);
    VREVERSE(xdir, xdir);
    VADD2(ucir[ 5], xdir, ydir);
    VREVERSE(ucir[13], ucir[5]);

    VSCALE(ydir, uy, ang_sign);
    VMOVE(ucir[ 4], ydir);
    VREVERSE(ucir[12], ucir[4]);

    /* find open endpoints, and determine which points are used */
    if (nvert)
	endcount = (int *)bu_calloc(nvert, sizeof(int), "endcount");


    for (i=0; i<nseg; i++) {
	uint32_t *lng;
	struct line_seg *lsg;
	struct carc_seg *csg;
	struct nurb_seg *nsg;
	struct bezier_seg *bsg;

	lng = (uint32_t *)rip->skt->curve.segment[i];

	switch (*lng) {
	    case CURVE_LSEG_MAGIC:
		lsg = (struct line_seg *)lng;
		endcount[lsg->start]++;
		endcount[lsg->end]++;
		break;
	    case CURVE_CARC_MAGIC:
		csg = (struct carc_seg *)lng;
		if (csg->radius <= 0.0) break;
		endcount[csg->start]++;
		endcount[csg->end]++;
		break;
	    case CURVE_BEZIER_MAGIC:
		bsg = (struct bezier_seg *)lng;
		endcount[bsg->ctl_points[0]]++;
		endcount[bsg->ctl_points[bsg->degree]]++;
		break;
	    case CURVE_NURB_MAGIC:
		nsg = (struct nurb_seg *)lng;
		endcount[nsg->ctl_points[0]]++;
		endcount[nsg->ctl_points[nsg->c_size-1]]++;
		break;
	    default:
		bu_log("rt_revolve_prep: ERROR: unrecognized segment type!\n");
		break;
	}
    }

    /* draw circles */
    for (i=0; i<nvert; i++) {
	if (endcount[i] == 0) continue;
	VSCALE(height, uz, verts[i][Y]);
	for (j=0; j<narc; j++) {
	    VSCALE(cir[j], ucir[j], verts[i][X]);
	    VADD3(ell[j], rip->v3d, cir[j], height);
	}
	BV_ADD_VLIST(vlfree, vhead, ell[0], BV_VLIST_LINE_MOVE);
	for (j=1; j<narc; j++) {
	    BV_ADD_VLIST(vlfree, vhead, ell[j], BV_VLIST_LINE_DRAW);
	}
	if (narc < 16) {
	    VSCALE(cir[narc], rEnd, verts[i][X]);
	    VADD3(ell[narc], rip->v3d, cir[narc], height);
	    BV_ADD_VLIST(vlfree, vhead, ell[narc], BV_VLIST_LINE_DRAW);
	} else {
	    BV_ADD_VLIST(vlfree, vhead, ell[0], BV_VLIST_LINE_DRAW);
	}
    }

    /* convert endcounts to store which endpoints are odd */
    for (i=0, j=0; i<rip->skt->vert_count; i++) {
	if (endcount[i] % 2 != 0) {
	    /* add 'i' to list, insertion sort by vert[i][Y] */
	    for (k=j; k>0; k--) {
		if ((ZERO(verts[i][Y] - verts[endcount[k-1]][Y])
		     && verts[i][X] > verts[endcount[k-1]][X])
		    || (!ZERO(verts[i][Y] - verts[endcount[k-1]][Y])
			&& verts[i][Y] < verts[endcount[k-1]][Y])) {
		    endcount[k] = endcount[k-1];
		} else {
		    break;
		}
	    }
	    endcount[k] = i;
	    j++;
	}
    }
    nadd = j;
    while (j < rip->skt->vert_count) {
	endcount[j++] = -1;
    }

    /* draw sketch outlines */
    for (i=0; i<narc; i++) {
	curve_to_vlist(vlfree, vhead, ttol, rip->v3d, ucir[i], uz, rip->skt, crv);
	for (j=0; j<nadd; j++) {
	    if (j+1 < nadd &&
		ZERO(verts[endcount[j]][Y] - verts[endcount[j+1]][Y])) {
		VJOIN1(add, rip->v3d, verts[endcount[j]][Y], rip->axis3d);
		VJOIN1(add2, add, verts[endcount[j]][X], ucir[i]);
		VJOIN1(add3, add, verts[endcount[j+1]][X], ucir[i]);
		BV_ADD_VLIST(vlfree, vhead, add2, BV_VLIST_LINE_MOVE);
		BV_ADD_VLIST(vlfree, vhead, add3, BV_VLIST_LINE_DRAW);
		j++;
	    } else {
		VJOIN1(add, rip->v3d, verts[endcount[j]][Y], rip->axis3d);
		VJOIN1(add2, add, verts[endcount[j]][X], ucir[i]);
		BV_ADD_VLIST(vlfree, vhead, add, BV_VLIST_LINE_MOVE);
		BV_ADD_VLIST(vlfree, vhead, add2, BV_VLIST_LINE_DRAW);
	    }
	}
    }
    if (narc < 16) {
	curve_to_vlist(vlfree, vhead, ttol, rip->v3d, rEnd, uz, rip->skt, crv);
	for (j=0; j<nadd; j++) {
	    if (j+1 < nadd &&
		ZERO(verts[endcount[j]][Y] - verts[endcount[j+1]][Y])) {
		VJOIN1(add, rip->v3d, verts[endcount[j]][Y], rip->axis3d);
		VJOIN1(add2, add, verts[endcount[j]][X], rEnd);
		VJOIN1(add3, add, verts[endcount[j+1]][X], rEnd);
		BV_ADD_VLIST(vlfree, vhead, add2, BV_VLIST_LINE_MOVE);
		BV_ADD_VLIST(vlfree, vhead, add3, BV_VLIST_LINE_DRAW);
		j++;
	    } else {
		VJOIN1(add, rip->v3d, verts[endcount[j]][Y], rip->axis3d);
		VJOIN1(add2, add, verts[endcount[j]][X], rEnd);
		BV_ADD_VLIST(vlfree, vhead, add, BV_VLIST_LINE_MOVE);
		BV_ADD_VLIST(vlfree, vhead, add2, BV_VLIST_LINE_DRAW);
	    }
	}
	for (j=0; j<nadd; j+=2) {
	    if (!ZERO(verts[endcount[j]][Y] - verts[endcount[j+1]][Y])) {
		VJOIN1(add, rip->v3d, verts[endcount[j]][Y], rip->axis3d);
		VJOIN1(add2, rip->v3d, verts[endcount[j+1]][Y], rip->axis3d);
		BV_ADD_VLIST(vlfree, vhead, add, BV_VLIST_LINE_MOVE);
		BV_ADD_VLIST(vlfree, vhead, add2, BV_VLIST_LINE_DRAW);
	    }
	}
    }

    if (nvert)
	bu_free(endcount, "endcount");
    return 0;
}


/**
 * Returns -
 * -1 failure
 * 0 OK.  *r points to nmgregion that holds this tessellation.
 */
C_DECL const char *
rt_revolve_keypoint(point_t *pt, const char *keystr, const mat_t mat,
		    const struct rt_db_internal *ip, const struct bn_tol *UNUSED(tol))
{
    if (!pt || !ip)
	return NULL;

    struct rt_revolve_internal *rip = (struct rt_revolve_internal *)ip->idb_ptr;
    RT_REVOLVE_CK_MAGIC(rip);

    static const char *default_keystr = "V";
    const char *k = (keystr) ? keystr : default_keystr;

    /* The vertex in 3-D space is the natural keypoint */
    if (BU_STR_EQUAL(k, default_keystr)) {
	point_t mpt;
	VMOVE(mpt, rip->v3d);
	MAT4X3PNT(*pt, mat, mpt);
	return k;
    }

    return NULL;
}


C_DECL int
rt_revolve_mat(struct rt_db_internal *rop, const mat_t mat, const struct rt_db_internal *ip)
{
    if (!rop || !ip || !mat)
	return BRLCAD_OK;

    struct rt_revolve_internal *tip = (struct rt_revolve_internal *)ip->idb_ptr;
    RT_REVOLVE_CK_MAGIC(tip);
    struct rt_revolve_internal *top = (struct rt_revolve_internal *)rop->idb_ptr;
    RT_REVOLVE_CK_MAGIC(top);

    vect_t v3d, axis3d, r;
    VMOVE(v3d, tip->v3d);
    VMOVE(axis3d, tip->axis3d);
    VMOVE(r, tip->r);
    MAT4X3PNT(top->v3d, mat, v3d);
    MAT4X3VEC(top->axis3d, mat, axis3d);
    MAT4X3VEC(top->r, mat, r);

   return BRLCAD_OK;
}

/**
 * Import an REVOLVE from the database format to the internal format.
 * Note that the data read will be in network order.  This means
 * Big-Endian integers and IEEE doubles for floating point.
 *
 * Apply modeling transformations as well.
 */
C_DECL int
rt_revolve_import5(struct rt_db_internal *ip, const struct bu_external *ep, const mat_t mat, const struct db_i *dbip)
{
    struct rt_revolve_internal *rip;

    /* must be double for import and export */
    double vv[ELEMENTS_PER_VECT*3 + 1];

    char *sketch_name;
    unsigned char *ptr;
    struct directory *dp;
    struct rt_db_internal tmp_ip;

    if (dbip) RT_CK_DBI(dbip);

    RT_CK_DB_INTERNAL(ip);
    BU_CK_EXTERNAL(ep);

    /* set up the internal structure */
    ip->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    ip->idb_type = ID_REVOLVE;
    ip->idb_meth = &OBJ[ID_REVOLVE];
    BU_ALLOC(ip->idb_ptr, struct rt_revolve_internal);

    rip = (struct rt_revolve_internal *)ip->idb_ptr;
    rip->magic = RT_REVOLVE_INTERNAL_MAGIC;

    /* Convert the data in ep->ext_buf into internal format.  Note the
     * conversion from network data (Big Endian ints, IEEE double
     * floating point) to host local data representations.
     */

    ptr = (unsigned char *)ep->ext_buf;
    sketch_name = (char *)ptr + (ELEMENTS_PER_VECT*3 + 1)*SIZEOF_NETWORK_DOUBLE;
    if (!dbip)
	rip->skt = (struct rt_sketch_internal *)NULL;
    else if ((dp=db_lookup(dbip, sketch_name, LOOKUP_NOISY)) == RT_DIR_NULL) {
	bu_log("ERROR: Cannot find sketch (%s) for revolve\n", sketch_name);
	rip->skt = (struct rt_sketch_internal *)NULL;
    } else {
	RT_DB_INTERNAL_INIT(&tmp_ip);
	int id = rt_db_get_internal(&tmp_ip, dp, dbip, bn_mat_identity);
	if (id != ID_SKETCH) {
	    if (id > 0)
		rt_db_free_internal(&tmp_ip);
	    bu_log("ERROR: Cannot import sketch (%s) for revolve\n", sketch_name);
	    bu_free(ip->idb_ptr, "revolve");
	    ip->idb_ptr = NULL;
	    return -1;
	}
	rip->skt = (struct rt_sketch_internal *)tmp_ip.idb_ptr;
    }

    bu_cv_ntohd((unsigned char *)&vv, (unsigned char *)ep->ext_buf, ELEMENTS_PER_VECT*3 + 1);

    /* Assign values */
    VMOVE(rip->v3d, &vv[0*3]);
    VMOVE(rip->axis3d, &vv[1*3]);
    VMOVE(rip->r, &vv[2*3]);
    rip->ang = vv[9];

    /* convert name of data location */
    bu_vls_init(&rip->sketch_name);
    bu_vls_strcpy(&rip->sketch_name, (char *)ep->ext_buf + (ELEMENTS_PER_VECT * 3 + 1) * SIZEOF_NETWORK_DOUBLE);

    /* Apply the modeling transformation */
    if (mat == NULL) mat = bn_mat_identity;
    return rt_revolve_mat(ip, mat, ip);
}


/**
 * Apply a transformation matrix to the specified 'ip' input revolve
 * object, storing the results in the specified 'op' out pointer or
 * creating a copy if NULL.
 */
C_DECL int
rt_revolve_xform(
    struct rt_db_internal *op,
    const mat_t mat,
    struct rt_db_internal *ip,
    int release,
    struct db_i *dbip)
{
    struct rt_revolve_internal *rip, *rop;
    point_t tmp_vec;

    if (dbip) RT_CK_DBI(dbip);
    RT_CK_DB_INTERNAL(ip);
    rip = (struct rt_revolve_internal *)ip->idb_ptr;
    RT_REVOLVE_CK_MAGIC(rip);

    if (op != ip) {
	RT_DB_INTERNAL_INIT(op);
	BU_ALLOC(rop, struct rt_revolve_internal);
	rop->magic = RT_REVOLVE_INTERNAL_MAGIC;
	bu_vls_init(&rop->sketch_name);
	bu_vls_vlscat(&rop->sketch_name, &rip->sketch_name);
	op->idb_ptr = (void *)rop;
	op->idb_meth = &OBJ[ID_REVOLVE];
	op->idb_major_type = DB5_MAJORTYPE_BRLCAD;
	op->idb_type = ID_REVOLVE;
	if (ip->idb_avs.magic == BU_AVS_MAGIC) {
	    bu_avs_init(&op->idb_avs, ip->idb_avs.count, "avs");
	    bu_avs_merge(&op->idb_avs, &ip->idb_avs);
	}
    } else {
	rop = (struct rt_revolve_internal *)ip->idb_ptr;
    }
    MAT4X3PNT(tmp_vec, mat, rip->v3d);
    VMOVE(rop->v3d, tmp_vec);
    MAT4X3VEC(tmp_vec, mat, rip->axis3d);
    VMOVE(rop->axis3d, tmp_vec);
    MAT4X3VEC(tmp_vec, mat, rip->r);
    VMOVE(rop->r, tmp_vec);
    rop->ang = rip->ang;
    V2MOVE(rop->v2d, rip->v2d);
    V2MOVE(rop->axis2d, rip->axis2d);

    if (op != ip) {
	if (release) {
	    rop->skt = rip->skt;
	    rip->skt = (struct rt_sketch_internal *)NULL;
	    rt_db_free_internal(ip);
	} else if (rip->skt) {
	    rop->skt = rt_copy_sketch(rip->skt);
	} else {
	    rop->skt = (struct rt_sketch_internal *)NULL;
	}
    }

    return 0;
}


/**
 * Export an REVOLVE from internal form to external format.  Note that
 * this means converting all integers to Big-Endian format and
 * floating point data to IEEE double.
 *
 * Apply the transformation to mm units as well.
 */
C_DECL int
rt_revolve_export5(struct bu_external *ep, const struct rt_db_internal *ip, double local2mm, const struct db_i *dbip)
{
    struct rt_revolve_internal *rip;

    /* must be double for import and export */
    double vec[ELEMENTS_PER_VECT*3 + 1];

    unsigned char *ptr;

    if (dbip) RT_CK_DBI(dbip);

    RT_CK_DB_INTERNAL(ip);
    if (ip->idb_type != ID_REVOLVE) return -1;
    rip = (struct rt_revolve_internal *)ip->idb_ptr;
    RT_REVOLVE_CK_MAGIC(rip);

    BU_CK_EXTERNAL(ep);
    ep->ext_nbytes = SIZEOF_NETWORK_DOUBLE * (ELEMENTS_PER_VECT*3 + 1) + bu_vls_strlen(&rip->sketch_name) + 1;
    ep->ext_buf = (uint8_t *)bu_calloc(1, ep->ext_nbytes, "revolve external");

    ptr = (unsigned char *)ep->ext_buf;

    /* Since libwdb users may want to operate in units other than mm,
     * we offer the opportunity to scale the solid (to get it into mm)
     * on the way out.
     */
    VSCALE(&vec[0*3], rip->v3d, local2mm);
    VSCALE(&vec[1*3], rip->axis3d, local2mm);
    VSCALE(&vec[2*3], rip->r, local2mm);
    vec[9] = rip->ang;

    bu_cv_htond(ptr, (unsigned char *)vec, ELEMENTS_PER_VECT*3 + 1);
    ptr += (ELEMENTS_PER_VECT*3 + 1) * SIZEOF_NETWORK_DOUBLE;

    bu_strlcpy((char *)ptr, bu_vls_addr(&rip->sketch_name), bu_vls_strlen(&rip->sketch_name) + 1);

    return 0;
}


/**
 * Make human-readable formatted presentation of this solid.  First
 * line describes type of solid.  Additional lines are indented one
 * tab, and give parameter values.
 */
C_DECL int
rt_revolve_describe(struct bu_vls *str, const struct rt_db_internal *ip, int verbose, double mm2local)
{
    struct rt_revolve_internal *rip =
	(struct rt_revolve_internal *)ip->idb_ptr;
    char buf[256];

    RT_REVOLVE_CK_MAGIC(rip);
    bu_vls_strcat(str, "truncated general revolve (REVOLVE)\n");

    if (!verbose)
	return 0;

    sprintf(buf, "\tV (%g, %g, %g)\n",
	    INTCLAMP(rip->v3d[X] * mm2local),
	    INTCLAMP(rip->v3d[Y] * mm2local),
	    INTCLAMP(rip->v3d[Z] * mm2local));
    bu_vls_strcat(str, buf);

    sprintf(buf, "\tAxis (%g, %g, %g)\n",
	    INTCLAMP(rip->axis3d[X] * mm2local),
	    INTCLAMP(rip->axis3d[Y] * mm2local),
	    INTCLAMP(rip->axis3d[Z] * mm2local));
    bu_vls_strcat(str, buf);

    sprintf(buf, "\tR (%g, %g, %g)\n",
	    INTCLAMP(rip->r[X] * mm2local),
	    INTCLAMP(rip->r[Y] * mm2local),
	    INTCLAMP(rip->r[Z] * mm2local));
    bu_vls_strcat(str, buf);

    sprintf(buf, "\tAngle=%g\n", INTCLAMP(rip->ang * RAD2DEG));
    bu_vls_strcat(str, buf);

    sprintf(buf, "\tsketch name: ");
    bu_vls_strcat(str, buf);
    bu_vls_vlscat(str, &rip->sketch_name);

    return 0;
}


/**
 * Free the storage associated with the rt_db_internal version of this
 * solid.
 */
C_DECL void
rt_revolve_ifree(struct rt_db_internal *ip)
{
    struct rt_revolve_internal *revolve_ip;

    RT_CK_DB_INTERNAL(ip);

    revolve_ip = (struct rt_revolve_internal *)ip->idb_ptr;
    RT_REVOLVE_CK_MAGIC(revolve_ip);
    revolve_ip->magic = 0;			/* sanity */

    revolve_free_sketch(revolve_ip->skt);

    if (BU_VLS_IS_INITIALIZED(&revolve_ip->sketch_name))
	bu_vls_free(&revolve_ip->sketch_name);
    else
	bu_log("Freeing bogus revolve, VLS string not initialized\n");

    bu_free((char *)revolve_ip, "revolve ifree");
    ip->idb_ptr = ((void *)0);	/* sanity */
}


/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
