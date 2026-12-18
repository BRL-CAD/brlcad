/*                       W I N D O W . C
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
cv_window_weights(double *weights, size_t count, enum cv_window_kind kind, double fraction)
{
    const double length = (double)count;
    const double half = length / 2.0;
    const double hamming_center = 0.54;
    const double hamming_cosine = 0.46;

    if ((count && !weights) || kind < CV_WINDOW_HAMMING || kind > CV_WINDOW_SPLIT_COSINE)
	return -1;
    if (kind == CV_WINDOW_SPLIT_COSINE) {
	if (!(fraction >= 0.0 && fraction <= 1.0))
	    return -1;
	const size_t taper = (size_t)(fraction * half + 0.5);
	for (size_t index = 0; index < count; index++)
	    weights[index] = 1.0;
	for (size_t index = 0; index < taper; index++) {
	    double gain = 0.5 - 0.5 * cos(M_PI * (double)index / (double)taper);
	    weights[index] *= gain;
	    weights[count - 1 - index] *= gain;
	}
	return 0;
    }
    for (size_t index = 0; index < count; index++) {
	switch (kind) {
	    case CV_WINDOW_HAMMING:
		weights[index] = hamming_center - hamming_cosine * cos(M_2PI * (double)index / length);
		break;
	    case CV_WINDOW_BARTLETT:
		weights[index] = (double)(index < count / 2 ? index : count - index) / half;
		break;
	    case CV_WINDOW_BIAS:
		weights[index] = (double)(count - index) / length;
		break;
	    case CV_WINDOW_SPLIT_COSINE:
		break;
	}
    }
    return 0;
}
