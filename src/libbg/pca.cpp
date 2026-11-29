/*                       P C A . C P P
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
/** @addtogroup pca */
/** @{ */
/** @file libbg/pca.cpp
 *
 * @brief
 * Principal Component Analysis.
 *
 */

#include "common.h"

#include <stdlib.h>
#include <math.h>
#include <float.h>
#include <stdint.h>
#include <algorithm>
#include <cmath>

#if defined(__GNUC__) && !defined(__clang__)
#  pragma GCC diagnostic push /* start new diagnostic pragma */
#  pragma GCC diagnostic ignored "-Wfloat-equal"
#elif defined(__clang__)
#  pragma clang diagnostic push /* start new diagnostic pragma */
#  pragma clang diagnostic ignored "-Wdocumentation"
#  pragma clang diagnostic ignored "-Wfloat-equal"
#endif
#include <Eigen/Eigenvalues>
#include <Eigen/QR>
#include <Eigen/SVD>
#if defined(__GNUC__) && !defined(__clang__)
#  pragma GCC diagnostic pop /* end ignoring warnings */
#elif defined(__clang__)
#  pragma clang diagnostic pop /* end ignoring warnings */
#endif


#include "vmath.h"
#include "bn/mat.h"
#include "bg/pca.h"

static void
pca_frame_set(struct bg_pca_frame *frame, const double center[3],
    const Eigen::Matrix3d &axes, const Eigen::Vector3d &singular_values)
{
    VMOVE(frame->center, center);
    for (int axis = 0; axis < 3; axis++) {
	frame->xaxis[axis] = axes(axis, 0);
	frame->yaxis[axis] = axes(axis, 1);
	frame->zaxis[axis] = axes(axis, 2);
	frame->singular_values[axis] = singular_values[axis];
    }
}


static int
pca_frame_from_moments(struct bg_pca_frame *frame, const double center[3],
	const double covariance[6])
{
    if (!frame || !center || !covariance)
	return BRLCAD_ERROR;
    for (size_t i = 0; i < 3; ++i)
	if (!isfinite(center[i]))
	    return BRLCAD_ERROR;
    for (size_t i = 0; i < 6; ++i)
	if (!isfinite(covariance[i]))
	    return BRLCAD_ERROR;

    Eigen::Matrix3d covarianceMatrix;
    covarianceMatrix << covariance[0], covariance[1], covariance[2],
	covariance[1], covariance[3], covariance[4],
	covariance[2], covariance[4], covariance[5];

    Eigen::SelfAdjointEigenSolver<Eigen::Matrix3d> solver(covarianceMatrix);
    if (solver.info() != Eigen::Success ||
	!solver.eigenvalues().allFinite() || !solver.eigenvectors().allFinite())
	return BRLCAD_ERROR;

    Eigen::Vector3d singular_values;
    for (int i = 0; i < 3; i++) {
	const int axisIndex = 2 - i;
	const double eigenvalue = std::max(0.0, solver.eigenvalues()(axisIndex));
	singular_values[i] = std::sqrt(eigenvalue);
    }
    if (!singular_values.allFinite())
	return BRLCAD_ERROR;
    pca_frame_set(frame, center, solver.eigenvectors().rowwise().reverse(),
	singular_values);

    return BRLCAD_OK;
}

static bool
pca_accumulator_finite(const struct bg_pca_accumulator *accumulator)
{
    if (!accumulator)
	return false;
    for (size_t axis = 0; axis < 3; ++axis)
	if (!isfinite(accumulator->mean[axis]) ||
	    !isfinite(accumulator->mean_correction[axis]))
	    return false;
    for (size_t value = 0; value < 6; ++value)
	if (!isfinite(accumulator->scatter[value]))
	    return false;
    return true;
}


static int
pca_frame_from_points(struct bg_pca_frame *frame, size_t count,
    const point_t *points, const double offset[3])
{
    /* Reducing fixed-size blocks to R preserves the singular values and
     * right singular vectors without forming a rounded normal matrix or
     * retaining an N-point copy.  Only poorly conditioned clouds need this
     * additional pass; ordinary meshes keep the covariance fast path. */
    constexpr int batch_points = 32;
    typedef Eigen::Matrix<double, batch_points + 3, 3> QrBlock;
    Eigen::HouseholderQR<QrBlock> qr;
    Eigen::Matrix3d factor = Eigen::Matrix3d::Zero();
    const double scale = frame->singular_values[0];
    const double inverse_scale = 1.0 / scale;
    for (size_t start = 0; start < count;) {
	const size_t batch_count = std::min(count - start,
	    static_cast<size_t>(batch_points));
	QrBlock block = QrBlock::Zero();
	block.topRows<3>() = factor;
	for (size_t i = 0; i < batch_count; i++)
	    for (size_t axis = 0; axis < 3; axis++)
		block(i + 3, axis) = ((points[start + i][axis] -
		    points[0][axis]) - offset[axis]) * inverse_scale;
	qr.compute(block);
	factor = qr.matrixQR().topRows<3>().triangularView<Eigen::Upper>();
	start += batch_count;
    }
    if (!factor.allFinite())
	return BRLCAD_ERROR;
    Eigen::JacobiSVD<Eigen::Matrix3d> solver(factor, Eigen::ComputeFullV);
    if (solver.info() != Eigen::Success || !solver.matrixV().allFinite())
	return BRLCAD_ERROR;
    const Eigen::Vector3d singular_values = solver.singularValues() * scale;
    if (!singular_values.allFinite())
	return BRLCAD_ERROR;
    pca_frame_set(frame, frame->center, solver.matrixV(), singular_values);
    return BRLCAD_OK;
}


static int
pca_frame(struct bg_pca_frame *frame, size_t npnts, const point_t *pnts)
{
    if (!frame || npnts == 0 || !pnts)
	return BRLCAD_ERROR;

    /* Summing offsets avoids overflowing a large common translation and
     * keeps rounding the absolute output center out of the scatter sum. */
    double offset[3] = {0.0, 0.0, 0.0};
    double centerCompensation[3] = {0.0, 0.0, 0.0};
    for (size_t i = 0; i < npnts; i++) {
	if (!isfinite(pnts[i][X]) || !isfinite(pnts[i][Y]) ||
	    !isfinite(pnts[i][Z]))
	    return BRLCAD_ERROR;
	for (int axis = 0; axis < 3; axis++) {
	    const double corrected = (pnts[i][axis] - pnts[0][axis]) -
		centerCompensation[axis];
	    const double next = offset[axis] + corrected;
	    centerCompensation[axis] = (next - offset[axis]) - corrected;
	    offset[axis] = next;
	}
    }
    double center[3];
    for (int axis = 0; axis < 3; axis++) {
	offset[axis] /= static_cast<double>(npnts);
	center[axis] = pnts[0][axis] + offset[axis];
    }

    /* Six symmetric scatter terms avoid a 3-by-N point copy for the initial
     * solve.  The QR fallback handles spreads lost to covariance roundoff. */
    double covariance[6] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
    double covarianceCompensation[6] = {0.0, 0.0, 0.0,
	0.0, 0.0, 0.0};
    for (size_t i = 0; i < npnts; i++) {
	const double dx = (pnts[i][X] - pnts[0][X]) - offset[X];
	const double dy = (pnts[i][Y] - pnts[0][Y]) - offset[Y];
	const double dz = (pnts[i][Z] - pnts[0][Z]) - offset[Z];
	const double values[6] = {dx * dx, dx * dy, dx * dz,
	    dy * dy, dy * dz, dz * dz};
	for (size_t valueIndex = 0; valueIndex < 6; valueIndex++) {
	    const double corrected = values[valueIndex] -
		covarianceCompensation[valueIndex];
	    const double next = covariance[valueIndex] + corrected;
	    covarianceCompensation[valueIndex] =
		(next - covariance[valueIndex]) - corrected;
	    covariance[valueIndex] = next;
	}
    }

    if (pca_frame_from_moments(frame, center, covariance) != BRLCAD_OK)
	return BRLCAD_ERROR;
    /* Small eigenvalues of a rounded covariance matrix have an absolute
     * error proportional to its largest eigenvalue. */
    const double covariance_roundoff_factor = 64.0;
    const double covariance_resolution =
	std::sqrt(covariance_roundoff_factor * DBL_EPSILON);
    if (frame->singular_values[0] > 0.0 &&
	frame->singular_values[2] <=
	    frame->singular_values[0] * covariance_resolution)
	return pca_frame_from_points(frame, npnts, pnts, offset);
    return BRLCAD_OK;
}


static bool
pca_accumulator_update_mean(struct bg_pca_accumulator *accumulator,
    const double delta[3], double weight)
{
    /* Preserve increments smaller than an ULP of the absolute mean. */
    for (size_t axis = 0; axis < 3; axis++) {
	const double increment = delta[axis] * weight -
	    accumulator->mean_correction[axis];
	const double next = accumulator->mean[axis] + increment;
	accumulator->mean_correction[axis] =
	    (next - accumulator->mean[axis]) - increment;
	accumulator->mean[axis] = next;
	if (!isfinite(next) || !isfinite(accumulator->mean_correction[axis]))
	    return false;
    }
    return true;
}

extern "C" void
bg_pca_accumulator_init(struct bg_pca_accumulator *accumulator)
{
    if (!accumulator)
	return;
    *accumulator = BG_PCA_ACCUMULATOR_INIT;
}

extern "C" int
bg_pca_accumulator_add(struct bg_pca_accumulator *accumulator,
	const point_t point)
{
    if (!accumulator || !point || accumulator->point_count == UINT64_MAX ||
	!isfinite(point[X]) || !isfinite(point[Y]) || !isfinite(point[Z]))
	return BRLCAD_ERROR;

    struct bg_pca_accumulator candidate = *accumulator;
    const uint64_t nextCount = candidate.point_count + 1;
    const double delta[3] = {
	(point[X] - candidate.mean[X]) + candidate.mean_correction[X],
	(point[Y] - candidate.mean[Y]) + candidate.mean_correction[Y],
	(point[Z] - candidate.mean[Z]) + candidate.mean_correction[Z]
    };
    const double inverseCount = 1.0 / static_cast<double>(nextCount);
    if (!pca_accumulator_update_mean(&candidate, delta, inverseCount))
	return BRLCAD_ERROR;
    const double weight = static_cast<double>(candidate.point_count) *
	inverseCount;
    const double weightedDelta[3] = {
	delta[X] * weight, delta[Y] * weight, delta[Z] * weight
    };
    const double products[6] = {
	delta[X] * weightedDelta[X], delta[X] * weightedDelta[Y],
	delta[X] * weightedDelta[Z], delta[Y] * weightedDelta[Y],
	delta[Y] * weightedDelta[Z], delta[Z] * weightedDelta[Z]
    };
    for (size_t value = 0; value < 6; ++value) {
	candidate.scatter[value] += products[value];
	if (!isfinite(candidate.scatter[value]))
	    return BRLCAD_ERROR;
    }
    candidate.point_count = nextCount;
    *accumulator = candidate;
    return BRLCAD_OK;
}

extern "C" int
bg_pca_accumulator_merge(struct bg_pca_accumulator *target,
	const struct bg_pca_accumulator *source)
{
    if (!pca_accumulator_finite(target) ||
	!pca_accumulator_finite(source))
	return BRLCAD_ERROR;
    if (!source->point_count)
	return BRLCAD_OK;
    if (!target->point_count) {
	*target = *source;
	return BRLCAD_OK;
    }
    if (source->point_count > UINT64_MAX - target->point_count)
	return BRLCAD_ERROR;

    struct bg_pca_accumulator candidate = *target;
    const uint64_t combinedCount =
	candidate.point_count + source->point_count;
    const double targetWeight = static_cast<double>(candidate.point_count);
    const double sourceWeight = static_cast<double>(source->point_count);
    const double combinedWeight = static_cast<double>(combinedCount);
    const double delta[3] = {
	(source->mean[X] - candidate.mean[X]) - source->mean_correction[X] +
	    candidate.mean_correction[X],
	(source->mean[Y] - candidate.mean[Y]) - source->mean_correction[Y] +
	    candidate.mean_correction[Y],
	(source->mean[Z] - candidate.mean[Z]) - source->mean_correction[Z] +
	    candidate.mean_correction[Z]
    };
    const double crossWeight = targetWeight * sourceWeight / combinedWeight;
    const double weightedDelta[3] = {
	delta[X] * crossWeight, delta[Y] * crossWeight, delta[Z] * crossWeight
    };
    const double products[6] = {
	delta[X] * weightedDelta[X], delta[X] * weightedDelta[Y],
	delta[X] * weightedDelta[Z], delta[Y] * weightedDelta[Y],
	delta[Y] * weightedDelta[Z], delta[Z] * weightedDelta[Z]
    };
    for (size_t value = 0; value < 6; ++value) {
	candidate.scatter[value] += source->scatter[value] +
	    products[value];
	if (!isfinite(candidate.scatter[value]))
	    return BRLCAD_ERROR;
    }
    if (!pca_accumulator_update_mean(&candidate, delta,
	sourceWeight / combinedWeight))
	return BRLCAD_ERROR;
    candidate.point_count = combinedCount;
    *target = candidate;
    return BRLCAD_OK;
}

extern "C" int
bg_pca_accumulator_frame(struct bg_pca_frame *frame,
	const struct bg_pca_accumulator *accumulator)
{
    if (!frame || !accumulator || !accumulator->point_count ||
	!pca_accumulator_finite(accumulator))
	return BRLCAD_ERROR;
    const double center[3] = {
	accumulator->mean[X] - accumulator->mean_correction[X],
	accumulator->mean[Y] - accumulator->mean_correction[Y],
	accumulator->mean[Z] - accumulator->mean_correction[Z]
    };
    return pca_frame_from_moments(frame, center, accumulator->scatter);
}

static int
pca_axis_sign(vect_t axis, const point_t center, size_t npnts,
	const point_t *pnts)
{
    fastf_t largest = 0.0;
    fastf_t sign = 0.0;
    const fastf_t relativeTolerance = 64.0 * DBL_EPSILON;
    for (size_t i = 0; i < npnts; i++) {
	vect_t delta;
	VSUB2(delta, pnts[i], center);
	const fastf_t projection = VDOT(delta, axis);
	const fastf_t magnitude = fabs(projection);
	if (magnitude > largest * (1.0 + relativeTolerance)) {
	    largest = magnitude;
	    sign = projection;
	    continue;
	}
	if (largest > 0.0 &&
	    fabs(magnitude - largest) <= largest * relativeTolerance &&
	    projection * sign < 0.0)
	    return BRLCAD_ERROR;
    }
    if (largest <= SMALL_FASTF || fabs(sign) <= SMALL_FASTF)
	return BRLCAD_ERROR;
    if (sign < 0.0)
	VREVERSE(axis, axis);
    return BRLCAD_OK;
}

extern "C" int
bg_pca_get_frame(struct bg_pca_frame *frame, size_t npnts, const point_t *pnts)
{
    return pca_frame(frame, npnts, pnts);
}

extern "C" int
bg_pca(point_t *c, vect_t *xa, vect_t *ya, vect_t *za, size_t npnts,
	const point_t *pnts)
{
    if (!c || !xa || !ya || !za)
	return BRLCAD_ERROR;
    struct bg_pca_frame frame;
    if (pca_frame(&frame, npnts, pnts) != BRLCAD_OK)
	return BRLCAD_ERROR;
    VMOVE(*c, frame.center);
    VMOVE(*xa, frame.xaxis);
    VMOVE(*ya, frame.yaxis);
    VMOVE(*za, frame.zaxis);
    return BRLCAD_OK;
}

extern "C" int
bg_pca_canonical_frame(struct bg_pca_frame *frame, size_t npnts,
	const point_t *pnts, fastf_t min_relative_axis_gap)
{
    if (pca_frame(frame, npnts, pnts) != BRLCAD_OK)
	return BRLCAD_ERROR;

    const fastf_t minimumGap = min_relative_axis_gap > 0.0 ?
	min_relative_axis_gap : 1.0e-6;
    const fastf_t first = frame->singular_values[0];
    const fastf_t second = frame->singular_values[1];
    const fastf_t third = frame->singular_values[2];
    if (!isfinite(first) || !isfinite(second) || !isfinite(third) ||
	first <= SMALL_FASTF || second <= SMALL_FASTF ||
	first - second <= first * minimumGap ||
	(third > SMALL_FASTF && second - third <= second * minimumGap))
	return BRLCAD_ERROR;

    if (pca_axis_sign(frame->xaxis, frame->center, npnts, pnts) !=
	BRLCAD_OK ||
	pca_axis_sign(frame->yaxis, frame->center, npnts, pnts) !=
	BRLCAD_OK)
	return BRLCAD_ERROR;

    VCROSS(frame->zaxis, frame->xaxis, frame->yaxis);
    if (MAGNITUDE(frame->zaxis) <= SMALL_FASTF)
	return BRLCAD_ERROR;
    VUNITIZE(frame->zaxis);
    VCROSS(frame->yaxis, frame->zaxis, frame->xaxis);
    if (MAGNITUDE(frame->yaxis) <= SMALL_FASTF)
	return BRLCAD_ERROR;
    VUNITIZE(frame->yaxis);
    return BRLCAD_OK;
}

extern "C" int
bg_pca_frame_to_matrix(mat_t matrix, const struct bg_pca_frame *frame)
{
    if (!matrix || !frame || MAGNITUDE(frame->xaxis) <= SMALL_FASTF ||
	MAGNITUDE(frame->yaxis) <= SMALL_FASTF ||
	MAGNITUDE(frame->zaxis) <= SMALL_FASTF)
	return BRLCAD_ERROR;

    mat_t rotation;
    mat_t translation;
    MAT_IDN(rotation);
    VMOVE(&rotation[0], frame->xaxis);
    VMOVE(&rotation[4], frame->yaxis);
    VMOVE(&rotation[8], frame->zaxis);
    MAT_IDN(translation);
    MAT_DELTAS_VEC_NEG(translation, frame->center);
    bn_mat_mul(matrix, rotation, translation);
    return BRLCAD_OK;
}

extern "C" int
bg_pca_frame_relative_matrix(mat_t matrix,
	const struct bg_pca_frame *sourceFrame,
	const struct bg_pca_frame *targetFrame)
{
    if (!matrix || !sourceFrame || !targetFrame)
	return BRLCAD_ERROR;

    mat_t sourceToCanonical;
    mat_t targetToCanonical;
    mat_t canonicalToTarget;
    if (bg_pca_frame_to_matrix(sourceToCanonical, sourceFrame) != BRLCAD_OK ||
	bg_pca_frame_to_matrix(targetToCanonical, targetFrame) != BRLCAD_OK ||
	!bn_mat_inverse(canonicalToTarget, targetToCanonical))
	return BRLCAD_ERROR;
    bn_mat_mul(matrix, canonicalToTarget, sourceToCanonical);
    return BRLCAD_OK;
}

/** @} */
// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
