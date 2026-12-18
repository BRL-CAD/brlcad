/*                           C V . H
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
/** @file cv.h
 * Operations on contiguous, uniformly sampled one-dimensional data.
 */
#ifndef BRLCAD_CV_H
#define BRLCAD_CV_H

#include "common.h"
#include <stddef.h>
#include <stdint.h>

#ifndef CV_EXPORT
#  if defined(CV_DLL_EXPORTS) && defined(CV_DLL_IMPORTS)
#    error "Only CV_DLL_EXPORTS or CV_DLL_IMPORTS can be defined, not both."
#  elif defined(CV_DLL_EXPORTS)
#    define CV_EXPORT COMPILER_DLLEXPORT
#  elif defined(CV_DLL_IMPORTS)
#    define CV_EXPORT COMPILER_DLLIMPORT
#  else
#    define CV_EXPORT
#  endif
#endif

__BEGIN_DECLS

enum cv_sample_type {
    CV_SAMPLE_DOUBLE,
    CV_SAMPLE_INT16,
    CV_SAMPLE_UINT16
};

struct cv_stats {
    size_t count;
    double min;
    double max;
    double sum;
    double mean;
    double m2;
};

/** Zero-initialize state before the first update. Returns -1 for invalid
 * arguments, non-finite input, or overflow; state is unchanged on error.
 * Empty updates are valid. The input must point to count elements of type.
 */
CV_EXPORT extern int cv_stats_update(struct cv_stats *state, const void *samples,
				     size_t count, enum cv_sample_type type);

/** Use the sample variance for nonzero sample, or the population variance
 * otherwise. Returns -1 if the requested variance is undefined or an
 * argument is invalid; otherwise writes the variance and returns 0.
 */
CV_EXPORT extern int cv_stats_variance(const struct cv_stats *state, int sample,
				       double *variance);

#define CV_INT16_LEVELS ((size_t)UINT16_MAX + 1)

/** Accumulate exact signed sample counts into a caller-owned array of
 * CV_INT16_LEVELS bins, with INT16_MIN at index 0. On overflow, returns -1
 * after counting as many samples as possible. Zero-initialize bins to start.
 */
CV_EXPORT extern int cv_histogram_int16(size_t *bins, const int16_t *samples, size_t count);

enum cv_operation_kind {
    CV_OP_ADD,
    CV_OP_MULTIPLY,
    CV_OP_ABSOLUTE,
    CV_OP_POWER
};

struct cv_operation {
    enum cv_operation_kind kind;
    double operand;
};

/** Apply operations in order, in place, without clipping or rounding.
 * Floating-point domain errors and overflow produce normal math results
 * (including NaN and infinity). Returns -1 for invalid arguments without
 * modifying the samples. Null pointers are allowed for empty arrays.
 */
CV_EXPORT extern int cv_transform(double *samples, size_t count,
				   const struct cv_operation *ops, size_t op_count);

enum cv_window_kind {
    CV_WINDOW_HAMMING,
    CV_WINDOW_BARTLETT,
    CV_WINDOW_BIAS,
    CV_WINDOW_SPLIT_COSINE
};

/** Fill count coefficients. Hamming uses the periodic form. For split
 * cosine, fraction in [0, 1] is the total tapered fraction of the window;
 * each end receives half, rounded to the nearest sample. Other windows
 * ignore fraction. Returns -1 for invalid arguments, otherwise 0.
 */
CV_EXPORT extern int cv_window_weights(double *weights, size_t count,
				       enum cv_window_kind kind, double fraction);

/** Compute lags [0, lag_count) into a buffer disjoint from samples.
 * Unbiased autocorrelation divides each sum by count minus its lag.
 * Absolute difference returns sums, not means. Returns -1 if an argument
 * is invalid, otherwise 0. Both operations allow zero requested lags.
 */
CV_EXPORT extern int cv_autocorrelation(double *lags, size_t lag_count,
					const double *samples, size_t count, int unbiased);
CV_EXPORT extern int cv_absolute_difference(double *lags, size_t lag_count,
					     const double *samples, size_t count);

/** Find the highest interior local maximum at or after first_index and
 * write its index. Flat peaks use their last index; ties favor the first
 * peak. Returns 0 on success, 1 if no peak exists, or -1 for bad arguments.
 */
CV_EXPORT extern int cv_highest_peak(size_t *peak, const double *samples,
				      size_t count, size_t first_index);

struct cv_spectrum_bin {
    double real;
    double imag;
};

/** Return the number of nonredundant bins for a supported real FFT length,
 * or 0 otherwise. Length must be a power of two and at least two.
 */
CV_EXPORT extern size_t cv_spectrum_bins(size_t count);

/** Compute the unscaled forward DFT with a negative exponent. Bins run
 * from DC through Nyquist; their imaginary parts are zero at both ends.
 * Sample finiteness and floating-point overflow are not checked.
 * Returns -1 for invalid arguments or allocation failure, otherwise 0.
 */
CV_EXPORT extern int cv_spectrum(struct cv_spectrum_bin *bins, size_t bin_capacity,
				  const double *samples, size_t count);

struct cv_convolver;

/** Create a zero-initialized causal FIR filter. The kernel is copied, with
 * kernel[0] applied to the current sample. Returns NULL on failure.
 */
CV_EXPORT extern struct cv_convolver *cv_convolver_create(const double *kernel, size_t count);

/** Process count samples and produce count outputs. Input and output may
 * be identical or disjoint, but must not partially overlap. To emit the
 * full linear convolution tail, supply kernel length minus one zeros.
 * Chunk boundaries can affect roundoff. Non-finite values and overflow
 * are not checked and can affect other outputs in the same FFT block.
 * Each instance carries its own history and must not be used concurrently.
 * Returns -1 for invalid arguments, otherwise 0.
 */
CV_EXPORT extern int cv_convolver_update(struct cv_convolver *filter, double *output,
					 const double *input, size_t count);
CV_EXPORT extern void cv_convolver_destroy(struct cv_convolver *filter);

__END_DECLS

#endif
