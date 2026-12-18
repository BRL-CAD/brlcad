/*                        I N T E R P . C
 * BRL-CAD
 *
 * Copyright (c) 2004-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file interp.c
 * Do the interpolation necessary to change a set of points from
 * linear to log scale.
 *
 * Input: a set of linearly separated samples.
 * Output: the same number of samples on a log baseline.
 *
 * This uses fourth order Lagrange Interpolation and may
 * be too wiggly for our purposes.
 *
 * Sure this is ugly.... I'll be happy if it works at all.
 */

#include "common.h"

#include <math.h>

void
sig_log_spectrum(const double *input, double *output, int count)
{
    const int support = 4;
    const double step = pow((double)count, 1.0 / (double)(count - 1));
    double place = 1.0;

    for (int index = 0; index < count; index++, place *= step) {
	const double position = place - 1.0;
	int left = (int)position - 1;
	if (left < 0)
	    left = 0;
	if (left > count - support)
	    left = count - support;

	double value = 0.0;
	for (int tap = 0; tap < support; tap++) {
	    const int sample_index = left + tap;
	    double numer = 1.0, denom = 1.0;
	    for (int neighbor = 0; neighbor < support; neighbor++) {
		if (neighbor == tap)
		    continue;
		numer *= position - (left + neighbor);
		denom *= tap - neighbor;
	    }
	    value += input[sample_index] * numer / denom;
	}
	output[index] = value;
    }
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
