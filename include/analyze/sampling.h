/*                     S A M P L I N G . H
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
/** @addtogroup libanalyze */
/** @{ */
/** @file analyze/sampling.h */

#ifndef ANALYZE_SAMPLING_H
#define ANALYZE_SAMPLING_H

#include "common.h"
#include "analyze/defines.h"

__BEGIN_DECLS

/** Minimum independent replications accepted by the interval estimator. */
#define ANALYZE_SAMPLING_MIN_REPLICATES 10u

struct analyze_sampling_interval {
    double estimate;   /**< arithmetic mean of the replicate estimates */
    double half_width; /**< approximate two-sided 95% half-width */
};

/** Three-dimensional estimate and enclosing confidence-region radius. */
struct analyze_sampling_vector_region {
    double estimate[3]; /**< ratio-of-means vector estimate */
    double radius;      /**< radius of an approximate joint 95% sphere */
};

/**
 * Estimate a pointwise two-sided 95% sampling interval from independent
 * randomized replicate estimates.  At least ANALYZE_SAMPLING_MIN_REPLICATES
 * finite values are required.  The implementation uses the conservative
 * 95% Student-t critical value for nine degrees of freedom for every accepted
 * replicate count.
 *
 * This API is suitable for ordinary Monte Carlo or independently randomized
 * QMC replications.  Consecutive points from one deterministic or randomized
 * QMC sequence are not independent replications.
 *
 * @return ANALYZE_OK on success; ANALYZE_ERROR for invalid input.
 */
ANALYZE_EXPORT extern int analyze_sampling_interval95(
    struct analyze_sampling_interval *interval,
    const double *replicate_estimates,
    size_t replicate_count);

/**
 * Estimate a pointwise two-sided 95% interval for a ratio of replicate means.
 * Numerator and denominator values must be paired independent replications.
 * The point estimate is mean(numerator) / mean(denominator), and the standard
 * error uses their paired first-order delta-method residuals.  This retains
 * numerator/denominator covariance and is appropriate for derived quantities
 * such as a mass centroid.
 *
 * The denominator's own interval must exclude zero for the linearization
 * to be usable.  Sparse evidence does not establish a zero-width ratio.
 *
 * @return ANALYZE_OK on success; ANALYZE_ERROR for invalid input, a zero
 * denominator mean, or a denominator interval containing zero.
 */
ANALYZE_EXPORT extern int analyze_sampling_ratio_interval95(
    struct analyze_sampling_interval *interval,
    const double *replicate_numerators,
    const double *replicate_denominators,
    size_t replicate_count);

/**
 * Estimate an approximate joint 95% region for a three-dimensional ratio of
 * replicate means.  Numerators are interleaved XYZ triples, with one triple
 * paired to each denominator.  The implementation applies the multivariate
 * delta method, forms a Hotelling T-squared confidence ellipsoid, and reports
 * a conservative Euclidean sphere enclosing that ellipsoid.
 *
 * The denominator's pointwise interval must exclude zero.  At least
 * ANALYZE_SAMPLING_MIN_REPLICATES paired finite observations are required.
 *
 * @return ANALYZE_OK on success; ANALYZE_ERROR for invalid or insufficient
 * input, or when the denominator is not reliably separated from zero.
 */
ANALYZE_EXPORT extern int analyze_sampling_ratio_vector_region95(
    struct analyze_sampling_vector_region *region,
    const double *replicate_numerators,
    const double *replicate_denominators,
    size_t replicate_count);

__END_DECLS

#endif /* ANALYZE_SAMPLING_H */

/** @} */

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
