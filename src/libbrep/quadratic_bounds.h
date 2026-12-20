/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_QUADRATIC_BOUNDS_H
#define LIBBREP_QUADRATIC_BOUNDS_H

#include "common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>


// Positive denominator coefficients make squared rational radius a
// convex combination of coefficient ratios. The common product-degree
// binomial divisor cancels between numerator and denominator.
struct BooleanQuadraticRadiusBounds {
    // Boolean curve lifting already bounds composed sections at
    // degree twelve. Keep this coefficient convolution bounded too.
    static constexpr int MAXIMUM_DEGREE = 12;
    using Controls = std::array<std::array<long double, 3>, MAXIMUM_DEGREE + 1>;
    using Weights = std::array<long double, MAXIMUM_DEGREE + 1>;

    long double lower = 0.0L;
    long double upper = 0.0L;
    long double magnitude = 0.0L;

    bool Bound(const Controls &controls, const Weights &weights, int degree)
    {
	if (degree < 1 || degree > MAXIMUM_DEGREE)
	    return false;
	for (int i = 0; i <= degree; ++i) {
	    if (!(weights[i] > 0.0L) || !std::isfinite(weights[i]))
		return false;
	    for (long double coordinate : controls[i])
		if (!std::isfinite(coordinate))
		    return false;
	}

	lower = std::numeric_limits<long double>::max();
	upper = -std::numeric_limits<long double>::max();
	magnitude = 0.0L;
	Weights binomial;
	binomial[0] = 1.0L;
	for (int i = 1; i <= degree; ++i)
	    binomial[i] = binomial[i - 1] * (degree - i + 1) / i;
	constexpr long double minimum_operations = 64.0L;
	constexpr long double operations_per_control = 16.0L;
	const long double coefficient_guard = std::max(minimum_operations,
	    operations_per_control * (degree + 1)) *
	    std::numeric_limits<long double>::epsilon();
	for (int k = 0; k <= 2 * degree; ++k) {
	    long double numerator = 0.0L, denominator = 0.0L, absolute_sum = 0.0L;
	    for (int i = 0; i <= degree; ++i) {
		const int j = k - i;
		if (j < 0 || j > degree)
		    continue;
		const long double weight = binomial[i] * binomial[j] * weights[i] * weights[j];
		denominator += weight;
		for (size_t d = 0; d < controls[i].size(); ++d) {
		    const long double term = weight * controls[i][d] * controls[j][d];
		    numerator += term;
		    absolute_sum += std::fabs(term);
		}
	    }
	    if (!(denominator > 0.0L) || !std::isfinite(denominator) ||
		!std::isfinite(numerator) || !std::isfinite(absolute_sum))
		return false;
	    const long double low = numerator - coefficient_guard * absolute_sum;
	    const long double high = numerator + coefficient_guard * absolute_sum;
	    // Squared norm can have negative Bernstein coefficients.
	    // Division must widen their bounds in the opposite direction.
	    lower = std::min(lower, low /
		(denominator * (1.0L + (low >= 0.0L ? coefficient_guard : -coefficient_guard))));
	    upper = std::max(upper, high /
		(denominator * (1.0L + (high >= 0.0L ? -coefficient_guard : coefficient_guard))));
	    magnitude = std::max(magnitude, absolute_sum / denominator);
	}
	return std::isfinite(lower) && std::isfinite(upper) && std::isfinite(magnitude);
    }
};

#endif
