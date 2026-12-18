/*                     S P E C T R A L . C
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

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "cv.h"
#include "fft.h"

struct cv_convolver {
    size_t fft_count;
    size_t history_count;
    double *spectrum;
    double *work;
    double *history;
};

static size_t
cv_fft_limit(void)
{
    const size_t index_limit = INT_MAX / 8;
    const size_t alloc_limit = SIZE_MAX / sizeof(double);
    return index_limit < alloc_limit ? index_limit : alloc_limit;
}

size_t
cv_spectrum_bins(size_t count)
{
    if (count < 2 || count > cv_fft_limit() || (count & (count - 1)))
	return 0;
    return count / 2 + 1;
}

int
cv_spectrum(struct cv_spectrum_bin *bins, size_t bin_capacity, const double *samples, size_t count)
{
    const size_t bin_count = cv_spectrum_bins(count);
    double *work;

    if (!bin_count || bin_capacity < bin_count || !bins || !samples)
	return -1;
    work = (double *)malloc(count * sizeof(*work));
    if (!work)
	return -1;
    memcpy(work, samples, count * sizeof(*work));
    rfft(work, (int)count);
    for (size_t bin = 0; bin < bin_count; bin++) {
	bins[bin].real = work[bin];
	bins[bin].imag = (bin == 0 || bin == count / 2) ? 0.0 : work[count - bin];
    }
    free(work);
    return 0;
}

void
cv_convolver_destroy(struct cv_convolver *filter)
{
    if (!filter)
	return;
    free(filter->spectrum);
    free(filter->work);
    free(filter->history);
    free(filter);
}

struct cv_convolver *
cv_convolver_create(const double *kernel, size_t count)
{
    size_t fft_count = 2;
    struct cv_convolver *filter;

    if (!kernel || !count || count > cv_fft_limit() / 2)
	return NULL;
    while (fft_count < 2 * count)
	fft_count *= 2;
    if (!cv_spectrum_bins(fft_count))
	return NULL;

    filter = (struct cv_convolver *)calloc(1, sizeof(*filter));
    if (!filter)
	return NULL;
    filter->fft_count = fft_count;
    filter->history_count = count - 1;
    filter->spectrum = (double *)calloc(fft_count, sizeof(double));
    filter->work = (double *)malloc(fft_count * sizeof(double));
    if (filter->history_count)
	filter->history = (double *)calloc(filter->history_count, sizeof(double));
    if (!filter->spectrum || !filter->work || (filter->history_count && !filter->history)) {
	cv_convolver_destroy(filter);
	return NULL;
    }
    memcpy(filter->spectrum, kernel, count * sizeof(*kernel));
    rfft(filter->spectrum, (int)fft_count);
    return filter;
}

static void
cv_multiply_spectra(double *work, const double *kernel, size_t count)
{
    const size_t half = count / 2;
    work[0] *= kernel[0];
    work[half] *= kernel[half];
    for (size_t bin = 1; bin < half; bin++) {
	const double real = work[bin];
	const double imag = work[count - bin];
	work[bin] = real * kernel[bin] - imag * kernel[count - bin];
	work[count - bin] = real * kernel[count - bin] + imag * kernel[bin];
    }
}

int
cv_convolver_update(struct cv_convolver *filter, double *output, const double *input, size_t count)
{
    if (!filter || (count && (!output || !input)))
	return -1;
    const size_t fft_count = filter->fft_count;
    const size_t history = filter->history_count;
    const size_t advance = fft_count - history;
    const size_t history_bytes = history * sizeof(double);
    double *work = filter->work;

    while (count) {
	const size_t take = count < advance ? count : advance;
	if (history)
	    memcpy(work, filter->history, history_bytes);
	memcpy(work + history, input, take * sizeof(*input));
	memset(work + history + take, 0, (advance - take) * sizeof(*work));
	if (history)
	    memcpy(filter->history, work + take, history_bytes);
	rfft(work, (int)fft_count);
	cv_multiply_spectra(work, filter->spectrum, fft_count);
	irfft(work, (int)fft_count);
	memcpy(output, work + history, take * sizeof(*output));
	input += take;
	output += take;
	count -= take;
    }
    return 0;
}
