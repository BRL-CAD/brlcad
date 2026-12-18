/*                        S T A T S . C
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
cv_stats_update(struct cv_stats *state, const void *samples, size_t count, enum cv_sample_type type)
{
    struct cv_stats next;

    if (!state || (count && !samples) || count > SIZE_MAX - state->count)
	return -1;
    if (type != CV_SAMPLE_DOUBLE && type != CV_SAMPLE_INT16 && type != CV_SAMPLE_UINT16)
	return -1;

    next = *state;
    for (size_t index = 0; index < count; index++) {
	double value;
	double delta;
	switch (type) {
	    case CV_SAMPLE_INT16: value = ((const int16_t *)samples)[index]; break;
	    case CV_SAMPLE_UINT16: value = ((const uint16_t *)samples)[index]; break;
	    default: value = ((const double *)samples)[index]; break;
	}
	if (!isfinite(value))
	    return -1;
	if (!next.count || value < next.min)
	    next.min = value;
	if (!next.count || value > next.max)
	    next.max = value;
	next.count++;
	next.sum += value;
	delta = value - next.mean;
	next.mean += delta / (double)next.count;
	next.m2 += delta * (value - next.mean);
	if (!isfinite(next.sum) || !isfinite(next.m2))
	    return -1;
    }

    *state = next;
    return 0;
}

int
cv_stats_variance(const struct cv_stats *state, int sample, double *variance)
{
    const size_t correction = sample ? 1 : 0;
    if (!state || !variance || state->count <= correction)
	return -1;
    *variance = state->m2 / (double)(state->count - correction);
    return 0;
}

int
cv_histogram_int16(size_t *bins, const int16_t *samples, size_t count)
{
    if (!bins || (count && !samples))
	return -1;
    for (size_t index = 0; index < count; index++) {
	size_t bin = (size_t)((int)samples[index] - INT16_MIN);
	if (bins[bin] == SIZE_MAX)
	    return -1;
	bins[bin]++;
    }
    return 0;
}
