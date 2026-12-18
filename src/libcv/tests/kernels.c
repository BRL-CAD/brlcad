/*                      K E R N E L S . C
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

#include "common.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "bu/app.h"
#include "cv.h"
#include "vmath.h"

static int
test_stats(void)
{
    struct cv_stats state = {0};
    const double first[] = {1000000001.0, 1000000002.0};
    const double second[] = {1000000003.0};
    const double invalid[] = {0.0, NAN};
    const int16_t signed_data[] = {INT16_MIN, -1, -1, INT16_MAX};
    const uint16_t unsigned_data[] = {0, UINT16_MAX};
    struct cv_stats signed_state = {0};
    struct cv_stats unsigned_state = {0};
    double variance;

    if (cv_stats_variance(&state, 0, &variance) == 0 ||
	cv_stats_update(&state, first, 2, CV_SAMPLE_DOUBLE) ||
	cv_stats_update(&state, second, 1, CV_SAMPLE_DOUBLE) ||
	cv_stats_update(&state, invalid, 2, CV_SAMPLE_DOUBLE) == 0 ||
	state.count != 3 || !EQUAL(state.mean, first[1]) ||
	!EQUAL(state.min, first[0]) || !EQUAL(state.max, second[0]) ||
	cv_stats_variance(&state, 0, &variance) || !EQUAL(variance, 2.0 / 3.0) ||
	cv_stats_variance(&state, 1, &variance) || !EQUAL(variance, 1.0))
	return 1;

    if (cv_stats_update(&signed_state, signed_data, 4, CV_SAMPLE_INT16) ||
	!EQUAL(signed_state.min, INT16_MIN) || !EQUAL(signed_state.sum, -3.0) ||
	cv_stats_update(&unsigned_state, unsigned_data, 2, CV_SAMPLE_UINT16) ||
	!EQUAL(unsigned_state.max, UINT16_MAX) || !EQUAL(unsigned_state.sum, UINT16_MAX))
	return 1;

    return 0;
}

static int
test_histogram(void)
{
    const int16_t samples[] = {INT16_MIN, -1, -1, INT16_MAX};
    size_t *bins = (size_t *)calloc(CV_INT16_LEVELS, sizeof(*bins));
    int failed;

    if (!bins)
	return 1;
    failed = cv_histogram_int16(bins, samples, 2) ||
	cv_histogram_int16(bins, samples + 2, 2) ||
	bins[0] != 1 || bins[-1 - INT16_MIN] != 2 || bins[CV_INT16_LEVELS - 1] != 1;
    free(bins);
    return failed;
}

static int
test_transform(void)
{
    double samples[] = {-3.0, 0.0, 4.0};
    const struct cv_operation ops[] = {
	{CV_OP_ADD, 2.0}, {CV_OP_ABSOLUTE, 0.0},
	{CV_OP_MULTIPLY, 0.5}, {CV_OP_POWER, 2.0}
    };

    return cv_transform(samples, 3, ops, sizeof(ops) / sizeof(ops[0])) ||
	!EQUAL(samples[0], 0.25) || !EQUAL(samples[1], 1.0) || !EQUAL(samples[2], 9.0);
}

static int
test_analysis(void)
{
    const double samples[] = {1.0, 2.0, 3.0, 2.0};
    const double peak_samples[] = {-4.0, -2.0, -2.0, -3.0, -2.0, -4.0};
    double result[4];
    size_t peak;

    if (cv_autocorrelation(result, 4, samples, 4, 1) ||
	!EQUAL(result[0], 4.5) || !NEAR_EQUAL(result[1], 14.0 / 3.0, VUNITIZE_TOL) ||
	!EQUAL(result[2], 3.5) || !EQUAL(result[3], 2.0) ||
	cv_absolute_difference(result, 4, samples, 4) ||
	!ZERO(result[0]) || !EQUAL(result[1], 3.0) ||
	!EQUAL(result[2], 2.0) || !EQUAL(result[3], 1.0) ||
	cv_highest_peak(&peak, peak_samples, 6, 0) || peak != 2 ||
	cv_highest_peak(&peak, peak_samples, 6, 3) || peak != 4 ||
	cv_highest_peak(&peak, samples, 3, 0) != 1)
	return 1;

    if (cv_window_weights(result, 4, CV_WINDOW_HAMMING, 0.0) ||
	!NEAR_EQUAL(result[0], 0.08, VUNITIZE_TOL) ||
	!NEAR_EQUAL(result[1], 0.54, VUNITIZE_TOL) || !NEAR_EQUAL(result[2], 1.0, VUNITIZE_TOL) ||
	cv_window_weights(result, 4, CV_WINDOW_BARTLETT, 0.0) ||
	!ZERO(result[0]) || !EQUAL(result[1], 0.5) || !EQUAL(result[2], 1.0) ||
	cv_window_weights(result, 4, CV_WINDOW_BIAS, 0.0) ||
	!EQUAL(result[0], 1.0) || !EQUAL(result[1], 0.75) || !EQUAL(result[3], 0.25) ||
	cv_window_weights(result, 4, CV_WINDOW_SPLIT_COSINE, 0.8) ||
	!ZERO(result[0]) || !NEAR_EQUAL(result[1], 0.5, VUNITIZE_TOL) || !ZERO(result[3]))
	return 1;
    return 0;
}

static int
test_spectrum(void)
{
    const double impulse[] = {0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
    struct cv_spectrum_bin bins[5];

    if (cv_spectrum_bins(0) || cv_spectrum_bins(3) || cv_spectrum_bins(SIZE_MAX) ||
	cv_spectrum_bins(8) != 5 || cv_spectrum(bins, 4, impulse, 8) == 0 ||
	cv_spectrum(bins, 5, impulse, 8))
	return 1;
    for (size_t bin = 0; bin < 5; bin++) {
	const double angle = -M_2PI * (double)bin / 8.0;
	if (!NEAR_EQUAL(bins[bin].real, cos(angle), VUNITIZE_TOL) ||
	    !NEAR_EQUAL(bins[bin].imag, sin(angle), VUNITIZE_TOL))
	    return 1;
    }
    return 0;
}

static int
test_convolution(void)
{
    const double kernel[] = {1.0, -1.0, 2.0, 0.5, -0.25};
    const double signal[] = {1.0, 0.0, 2.0, 3.0, -1.0, 4.0, -3.0, 5.0,
			     1.0, -2.0, 2.0, 0.0, -1.0, -1.0, 0.0, 0.0, 0.0, 0.0};
    const size_t kernel_count = sizeof(kernel) / sizeof(kernel[0]);
    const size_t count = sizeof(signal) / sizeof(signal[0]);
    const double tolerance = 1.0e-12;
    double result[sizeof(signal) / sizeof(signal[0])];
    struct cv_convolver *filter = cv_convolver_create(kernel, kernel_count);
    int failed;

    if (!filter)
	return 1;
    for (size_t index = 0; index < count; index++)
	result[index] = signal[index];
    failed = cv_convolver_update(filter, result, result, 2) ||
	cv_convolver_update(filter, NULL, NULL, 0) ||
	cv_convolver_update(filter, result + 2, result + 2, count - 2);
    cv_convolver_destroy(filter);
    if (failed)
	return 1;
    for (size_t index = 0; index < count; index++) {
	double expected = 0.0;
	for (size_t tap = 0; tap < kernel_count && tap <= index; tap++)
	    expected += kernel[tap] * signal[index - tap];
	if (!NEAR_EQUAL(result[index], expected, tolerance))
	    return 1;
    }
    return 0;
}

int
main(int UNUSED(argc), char *argv[])
{
    bu_setprogname(argv[0]);
    if (test_stats() || test_histogram() || test_transform() || test_analysis() ||
	test_spectrum() || test_convolution()) {
	fprintf(stderr, "sample-processing kernel check failed\n");
	return 1;
    }
    return 0;
}
