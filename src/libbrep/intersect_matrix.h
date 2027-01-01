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

#include <Eigen/QR>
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
inverse(Matrix<N, N> a, const Matrix<N, Cols> &jacobian, Matrix<N, N> &result,
    bool reject_small_pivot = false)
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
    if (uncertain && (reject_small_pivot || !full_row_rank(jacobian)))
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


enum class Projection { XY, XZ, YZ };


// The three projected determinants are components of the tangent
// cross product. Preserve the usual XY solve unless that projection
// loses at least half the working precision relative to the tangents.
inline Projection
curve_projection(std::array<double, 3> a, std::array<double, 3> b)
{
    const auto normalize = [](std::array<double, 3> &v) {
	const double scale = std::max({std::fabs(v[0]), std::fabs(v[1]), std::fabs(v[2])});
	if (!(scale > 0.0) || !std::isfinite(scale))
	    return false;
	for (double &value : v)
	    value /= scale;
	return true;
    };
    if (!normalize(a) || !normalize(b))
	return Projection::XY;
    const auto area = [&](int i, int k) {
	return std::fabs(a[i] * b[k] - a[k] * b[i]);
    };
    const double xy = area(0, 1);
    if (xy > std::sqrt(std::numeric_limits<double>::epsilon()))
	return Projection::XY;
    const double xz = area(0, 2), yz = area(1, 2);
    if (xy >= std::max(xz, yz))
	return Projection::XY;
    return xz >= yz ? Projection::XZ : Projection::YZ;
}


enum class SurfaceStep { Failed, Gram, QR };


// Screen the backward error of the linear solve in the infinity norm.
// Even a nonsingular Gram matrix can yield a poor correction at a
// shallow crossing. The scale includes cancellation in J times delta.
inline bool
accurate_step(const Matrix<3, 4> &j, const Matrix<3, 1> &f, const Matrix<4, 1> &delta)
{
    double step_norm = 0.0;
    for (const auto &d : delta)
	step_norm = std::max(step_norm, std::fabs(d[0]));
    const auto fit = product(j, delta);
    double error = 0.0, norm = 0.0, rhs = 0.0;
    for (size_t i = 0; i < j.size(); ++i) {
	double row = 0.0;
	for (double v : j[i])
	    row += std::fabs(v);
	const double residual = std::fabs(fit[i][0] - f[i][0]);
	if (!std::isfinite(residual))
	    return false;
	error = std::max(error, residual);
	norm = std::max(norm, row);
	rhs = std::max(rhs, std::fabs(f[i][0]));
    }
    const double scale = norm * step_norm + rhs;
    constexpr double roundoff = 64.0 * std::numeric_limits<double>::epsilon();
    return std::isfinite(scale) && error <= roundoff * scale;
}


// With four surface parameters the minimum-length correction is
// J^T (J J^T)^-1 f. Reassociating the last two products can change
// the correction substantially for nearly parallel surfaces.
inline SurfaceStep
surface_step(const Matrix<3, 4> &j, const Matrix<3, 1> &f, Matrix<4, 1> &delta,
    bool allow_qr)
{
    Matrix<4, 3> transpose;
    for (size_t i = 0; i < j.size(); ++i)
	for (size_t k = 0; k < transpose.size(); ++k)
	    transpose[k][i] = j[i][k];
    Matrix<3, 3> inv;
    if (inverse(product(j, transpose), j, inv, allow_qr)) {
	delta = product(product(transpose, inv), f);
	if (!allow_qr || accurate_step(j, f, delta))
	    return SurfaceStep::Gram;
    }
    if (!allow_qr)
	return SurfaceStep::Failed;

    // Forming J J^T squares the condition number. Pivot on J itself
    // and use the complete decomposition for the minimum-norm step.
    // A true tangency is not a transverse intersection.
    Eigen::Matrix<double, 3, 4> a;
    Eigen::Vector3d b;
    for (size_t i = 0; i < j.size(); ++i) {
	b[i] = f[i][0];
	for (size_t k = 0; k < delta.size(); ++k)
	    a(i, k) = j[i][k];
    }
    if (!a.allFinite() || !b.allFinite())
	return SurfaceStep::Failed;
    const auto qr = a.completeOrthogonalDecomposition();
    if (qr.rank() != a.rows() || !full_row_rank(j))
	return SurfaceStep::Failed;
    const Eigen::Vector4d x = qr.solve(b);
    for (size_t k = 0; k < delta.size(); ++k)
	delta[k][0] = x[k];
    return accurate_step(j, f, delta) ? SurfaceStep::QR : SurfaceStep::Failed;
}

} // namespace brep_newton

#endif
