/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_INTERSECT_MATRIX_H
#define LIBBREP_INTERSECT_MATRIX_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>

#include <Mathematics/BSNumber.h>
#include <Mathematics/UIntegerAP32.h>

namespace brep_newton {

// These workspaces live for one Newton iteration. Keep the pivot order
// and product grouping of ON_Matrix so a storage change does not select
// a different root near a seam or a tangency.
template<size_t Rows, size_t Cols>
using Matrix = std::array<std::array<double, Cols>, Rows>;

template<typename T>
inline T
determinant(const std::array<T, 3> &a, const std::array<T, 3> &b, const std::array<T, 3> &c)
{
    return a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0])
	+ a[2] * (b[0] * c[1] - b[1] * c[0]);
}


// Elimination can manufacture a nonzero last pivot even for duplicate
// rows. Check the original derivatives, since forming J J^T may itself
// have changed the rank. One nonzero maximal minor proves full row rank.
template<size_t Rows, size_t Cols>
inline bool
full_row_rank(const Matrix<Rows, Cols> &j)
{
    using Exact = gte::BSNumber<gte::UIntegerAP32>;
    for (const auto &row : j)
	for (double v : row)
	    if (!std::isfinite(v))
		return false;
    if constexpr (Rows == 2) {
	return (Exact(j[0][0]) * Exact(j[1][1]) - Exact(j[0][1]) * Exact(j[1][0])).GetSign() != 0;
    } else {
	std::array<std::array<Exact, Rows>, Cols> columns;
	for (size_t i = 0; i < Cols; ++i)
	    for (size_t k = 0; k < Rows; ++k)
		columns[i][k] = Exact(j[k][i]);
	for (size_t i = 0; i < Cols - 2; ++i)
	    for (size_t k = i + 1; k < Cols - 1; ++k)
		for (size_t l = k + 1; l < Cols; ++l)
		    if (determinant(columns[i], columns[k], columns[l]).GetSign())
			return true;
	return false;
    }
}


template<size_t Rows, size_t Inner, size_t Cols>
inline Matrix<Rows, Cols>
product(const Matrix<Rows, Inner> &a, const Matrix<Inner, Cols> &b)
{
    Matrix<Rows, Cols> result{};
    for (size_t i = 0; i < Rows; ++i)
	for (size_t j = 0; j < Cols; ++j)
	    for (size_t k = 0; k < Inner; ++k)
		result[i][j] += a[i][k] * b[k][j];
    return result;
}


// Full-pivot Gauss-Jordan elimination. Like ON_Matrix::Invert(0.0),
// test the pivot for exact zero. A fixed absolute cutoff would reject
// valid systems merely because a surface domain was rescaled.
template<size_t N, size_t Cols>
inline bool
inverse(Matrix<N, N> a, const Matrix<N, Cols> &jacobian, Matrix<N, N> &result)
{
    static_assert(N == 2 || N == 3, "Unexpected Newton system size");
    std::array<size_t, N> columns;
    result = {};
    for (size_t i = 0; i < N; ++i)
	result[i][i] = 1.0;

    double screen = 0.0;
    bool uncertain = false;
    for (size_t k = 0; k < N; ++k) {
	size_t row = k, col = k;
	for (size_t i = k; i < N; ++i) {
	    for (size_t j = k; j < N; ++j) {
		if (std::fabs(a[i][j]) > std::fabs(a[row][col])) {
		    row = i;
		    col = j;
		}
	    }
	}
	const double pivot = std::fabs(a[row][col]);
	if (!(pivot > 0.0) || !std::isfinite(pivot))
	    return false;
	// Full pivoting starts with the largest entry. Allow for the
	// four-term dot products and two rounds of elimination. This
	// threshold only selects the exact check, never the rank.
	constexpr double rank_screen = 64.0 * std::numeric_limits<double>::epsilon();
	if (k == 0)
	    screen = pivot * rank_screen;
	else if (pivot <= screen)
	    uncertain = true;
	if (row != k) {
	    std::swap(a[row], a[k]);
	    std::swap(result[row], result[k]);
	}
	columns[k] = col;
	if (col != k) {
	    for (auto &r : a)
		std::swap(r[k], r[col]);
	}

	const double scale = 1.0 / a[k][k];
	for (size_t j = k + 1; j < N; ++j)
	    a[k][j] *= scale;
	for (double &v : result[k])
	    v *= scale;
	for (size_t i = 0; i < N; ++i) {
	    if (i == k || !(std::fabs(a[i][k]) > 0.0))
		continue;
	    const double factor = -a[i][k];
	    for (size_t j = k + 1; j < N; ++j)
		a[i][j] += factor * a[k][j];
	    for (size_t j = 0; j < N; ++j)
		result[i][j] += factor * result[k][j];
	}
    }
    if (uncertain && !full_row_rank(jacobian))
	return false;
    // Column pivots permute the unknowns. Undo them in reverse order.
    for (size_t k = N; k-- > 0;) {
	if (columns[k] != k)
	    std::swap(result[k], result[columns[k]]);
    }
    return true;
}


template<size_t N>
inline bool
step(const Matrix<N, N> &j, const Matrix<N, 1> &f, Matrix<N, 1> &delta)
{
    Matrix<N, N> inv;
    if (!inverse(j, j, inv))
	return false;
    delta = product(inv, f);
    return true;
}


// With four surface parameters the minimum-length correction is
// J^T (J J^T)^-1 f. Reassociating the last two products can change
// the correction substantially for nearly parallel surfaces.
inline bool
step(const Matrix<3, 4> &j, const Matrix<3, 1> &f, Matrix<4, 1> &delta)
{
    Matrix<4, 3> transpose;
    for (size_t i = 0; i < j.size(); ++i)
	for (size_t k = 0; k < transpose.size(); ++k)
	    transpose[k][i] = j[i][k];
    Matrix<3, 3> inv;
    if (!inverse(product(j, transpose), j, inv))
	return false;
    delta = product(product(transpose, inv), f);
    return true;
}

} // namespace brep_newton

#endif
