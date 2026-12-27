/*                B E Z I E R _ S C A L A R . H
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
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

#ifndef LIBRT_BEZIER_SCALAR_H
#define LIBRT_BEZIER_SCALAR_H

#include "common.h"

#include <float.h>
#include <math.h>

#include "vmath.h"

/* Shared by sketch extrusions and ruled BREP patches. The caller supplies
 * degree + 1 scratch values and isolates a simple crossing before refinement. */
#define RT_BEZIER_ZERO_SCALE 32.0
#define RT_BEZIER_ROOT_ITERATIONS 32

static int
bezier_opposite_signs(fastf_t first, fastf_t second, fastf_t tolerance)
{
    return (first < -tolerance && second > tolerance) ||
	(first > tolerance && second < -tolerance);
}


static int
bezier_sign_changes(const fastf_t *values, int degree, fastf_t tolerance)
{
    int changes = 0;
    int previous_sign = 0;
    int control_index;

    /* Zeros are ignored as in the Bernstein form of Descartes' rule.  A
     * tolerance prevents roundoff-level controls from creating false roots. */
    for (control_index = 0; control_index <= degree; control_index++) {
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
bezier_split_scalar(const fastf_t *values, int degree, fastf_t *left,
	fastf_t *right, fastf_t *work)
{
    int level;
    int control_index;

    /* The two outer edges of the de Casteljau triangle are the Bernstein
     * controls for the parameter intervals [0, 1/2] and [1/2, 1]. */
    for (control_index = 0; control_index <= degree; control_index++)
	work[control_index] = values[control_index];
    left[0] = work[0];
    right[degree] = work[degree];
    for (level = 1; level <= degree; level++) {
	for (control_index = 0; control_index <= degree - level;
		control_index++)
	    work[control_index] = 0.5 *
		(work[control_index] + work[control_index + 1]);
	left[level] = work[0];
	right[degree - level] = work[degree - level];
    }
}


static fastf_t
bezier_scalar_eval(const fastf_t *values, int degree, fastf_t parameter,
	fastf_t *derivative, fastf_t *work)
{
    int level;
    int control_index;

    /* Stop de Casteljau one level early.  The final pair evaluates both the
     * polynomial and n(P_1 - P_0), its derivative at the same parameter. */
    for (control_index = 0; control_index <= degree; control_index++)
	work[control_index] = values[control_index];
    for (level = 1; level < degree; level++) {
	for (control_index = 0; control_index <= degree - level;
		control_index++)
	    work[control_index] = (1.0 - parameter) * work[control_index] +
		parameter * work[control_index + 1];
    }
    if (degree > 0) {
	if (derivative)
	    *derivative = degree * (work[1] - work[0]);
	return (1.0 - parameter) * work[0] + parameter * work[1];
    }
    if (derivative)
	*derivative = 0.0;
    return work[0];
}


static fastf_t
bezier_refine_root(const fastf_t *values, int degree, fastf_t begin,
	fastf_t end, fastf_t begin_value, fastf_t end_value,
	fastf_t zero_tolerance, fastf_t *work)
{
    /* Start with a secant estimate.  Every iteration preserves the sign
     * bracket; a Newton step is accepted only when it remains inside that
     * bracket, otherwise bisection supplies guaranteed progress. */
    fastf_t parameter = begin - begin_value * (end - begin) /
	(end_value - begin_value);
    int iteration;

    if (!isfinite(parameter) || parameter <= begin || parameter >= end)
	parameter = 0.5 * (begin + end);
    for (iteration = 0; iteration < RT_BEZIER_ROOT_ITERATIONS;
	    iteration++) {
	fastf_t derivative;
	fastf_t next_parameter;
	fastf_t value = bezier_scalar_eval(values, degree, parameter,
	    &derivative, work);

	if (fabs(value) <= zero_tolerance)
	    return parameter;
	if (bezier_opposite_signs(begin_value, value, zero_tolerance)) {
	    end = parameter;
	    end_value = value;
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

#endif
