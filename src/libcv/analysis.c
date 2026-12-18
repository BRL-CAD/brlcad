/*                     A N A L Y S I S . C
 * BRL-CAD
 *
 * Copyright (c) 2004-2026 United States Government as represented by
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
#include "vmath.h"

int
cv_autocorrelation(double *lags, size_t lag_count, const double *samples, size_t count, int unbiased)
{
    if (lag_count > count || (lag_count && (!lags || !samples || lags == samples)))
	return -1;
    for (size_t lag = 0; lag < lag_count; lag++) {
	double sum = 0.0;
	for (size_t index = 0; index < count - lag; index++)
	    sum += samples[index] * samples[index + lag];
	lags[lag] = unbiased ? sum * (1.0 / (double)(count - lag)) : sum;
    }
    return 0;
}

int
cv_absolute_difference(double *lags, size_t lag_count, const double *samples, size_t count)
{
    if (lag_count > count || (lag_count && (!lags || !samples || lags == samples)))
	return -1;
    for (size_t lag = 0; lag < lag_count; lag++) {
	double sum = 0.0;
	for (size_t index = 0; index < count - lag; index++)
	    sum += fabs(samples[index] - samples[index + lag]);
	lags[lag] = sum;
    }
    return 0;
}

int
cv_highest_peak(size_t *peak, const double *samples, size_t count, size_t first_index)
{
    size_t best = 0;
    int rising = 0;

    if (!peak || (count && !samples))
	return -1;
    for (size_t index = 1; index < count; index++) {
	const double previous = samples[index - 1];
	const double current = samples[index];
	if (EQUAL(previous, current))
	    continue;
	if (rising && current < previous && index - 1 >= first_index &&
	    (!best || previous > samples[best])) {
	    best = index - 1;
	}
	rising = current > previous;
    }
    if (!best)
	return 1;
    *peak = best;
    return 0;
}
