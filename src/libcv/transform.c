/*                    T R A N S F O R M . C
 * BRL-CAD
 *
 * Copyright (c) 1986-2026 United States Government as represented by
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

#include "common.h"

#include <math.h>

#include "cv.h"

int
cv_transform(double *samples, size_t count, const struct cv_operation *ops, size_t op_count)
{
    if ((count && !samples) || (op_count && !ops))
	return -1;
    for (size_t op = 0; op < op_count; op++) {
	if (ops[op].kind < CV_OP_ADD || ops[op].kind > CV_OP_POWER)
	    return -1;
    }
    for (size_t op = 0; op < op_count; op++) {
	const double operand = ops[op].operand;
	switch (ops[op].kind) {
	    case CV_OP_ADD:
		for (size_t index = 0; index < count; index++)
		    samples[index] += operand;
		break;
	    case CV_OP_MULTIPLY:
		for (size_t index = 0; index < count; index++)
		    samples[index] *= operand;
		break;
	    case CV_OP_ABSOLUTE:
		for (size_t index = 0; index < count; index++)
		    if (samples[index] < 0.0)
			samples[index] = -samples[index];
		break;
	    case CV_OP_POWER:
		for (size_t index = 0; index < count; index++)
		    samples[index] = pow(samples[index], operand);
		break;
	}
    }
    return 0;
}
