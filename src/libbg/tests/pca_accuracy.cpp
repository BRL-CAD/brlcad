/*                   P C A _ A C C U R A C Y . C P P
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
 */

#include "common.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include <Eigen/Geometry>
#include <Eigen/SVD>

#include "bu/app.h"
#include "bu/log.h"
#include "bg/pca.h"


static int
compare_frame(const char *label, const char *mode,
    const struct bg_pca_frame &frame, const point_t center,
    const Eigen::Matrix3d &axes, const Eigen::Vector3d &singular_values,
    bool covariance_limited)
{
    const double epsilon = std::numeric_limits<double>::epsilon();
    const double roundoff_factor = 64.0;
    const double relative_spread_tolerance = 1.0e-12;
    const double roundoff = roundoff_factor * epsilon * singular_values[0];
    const double resolution = covariance_limited ?
	std::sqrt(roundoff_factor * epsilon) * singular_values[0] : roundoff;
    const fastf_t *output_axes[] = {frame.xaxis, frame.yaxis, frame.zaxis};
    int failures = 0;

    for (size_t axis = 0; axis < 3; axis++) {
	const double center_tolerance = std::max(roundoff,
	    std::fabs(std::nextafter(center[axis], INFINITY) - center[axis]));
	const double spread_tolerance = std::max(resolution,
	    relative_spread_tolerance * singular_values[axis]);
	if (!std::isfinite(frame.center[axis]) ||
	    std::fabs(frame.center[axis] - center[axis]) > center_tolerance ||
	    !std::isfinite(frame.singular_values[axis]) ||
	    std::fabs(frame.singular_values[axis] - singular_values[axis]) >
		spread_tolerance) {
	    bu_log("%s (%s): axis %zu center %.17g expected %.17g, "
		"spread %.17g expected %.17g\n", label, mode, axis,
		frame.center[axis], center[axis], frame.singular_values[axis],
		singular_values[axis]);
	    failures++;
	}

	if (!NEAR_EQUAL(MAGSQ(output_axes[axis]), 1.0, 1.0e-12))
	    failures++;
	for (size_t other = axis + 1; other < 3; other++)
	    if (!NEAR_ZERO(VDOT(output_axes[axis], output_axes[other]), 1.0e-12))
		failures++;

	/* Repeated singular values determine a subspace, not individual axes.
	 * Moment-only results also cannot resolve gaps below covariance noise. */
	double gap = singular_values[0];
	for (size_t other = 0; other < 3; other++) {
	    if (other != axis)
		gap = std::min(gap,
		    std::fabs(singular_values[axis] - singular_values[other]));
	}
	if (gap > resolution) {
	    const Eigen::Vector3d direction(output_axes[axis][X],
		output_axes[axis][Y], output_axes[axis][Z]);
	    if (std::fabs(direction.dot(axes.col(axis))) < 1.0 - 1.0e-10) {
		bu_log("%s (%s): axis %zu disagrees with direct SVD\n",
		    label, mode, axis);
		failures++;
	    }
	}
    }
    return failures;
}


static int
check_points(const char *label, size_t count, const point_t *points,
    bool well_conditioned)
{
    /* Center the reference relative to an input point as well.  Otherwise
     * rounding a large absolute centroid can hide the error under test. */
    long double offset[3] = {0.0L, 0.0L, 0.0L};
    point_t center;
    for (size_t i = 0; i < count; i++)
	for (size_t axis = 0; axis < 3; axis++)
	    offset[axis] += static_cast<long double>(points[i][axis]) -
		points[0][axis];
    for (size_t axis = 0; axis < 3; axis++) {
	offset[axis] /= static_cast<long double>(count);
	center[axis] = static_cast<fastf_t>(points[0][axis] + offset[axis]);
    }
    Eigen::Matrix<double, 3, Eigen::Dynamic> centered =
	Eigen::Matrix<double, 3, Eigen::Dynamic>::Zero(3,
	    std::max(count, static_cast<size_t>(3)));
    for (size_t i = 0; i < count; i++)
	for (size_t axis = 0; axis < 3; axis++)
	    centered(axis, i) = static_cast<double>(
		(static_cast<long double>(points[i][axis]) - points[0][axis]) -
		offset[axis]);
    Eigen::JacobiSVD<Eigen::Matrix<double, 3, Eigen::Dynamic>> reference(
	centered, Eigen::ComputeFullU);
    if (reference.info() != Eigen::Success)
	return 1;

    struct bg_pca_frame frame;
    if (bg_pca_get_frame(&frame, count, points) != BRLCAD_OK)
	return 1;
    int failures = compare_frame(label, "array", frame, center,
	reference.matrixU(), reference.singularValues(), false);

    struct bg_pca_accumulator streamed = BG_PCA_ACCUMULATOR_INIT;
    struct bg_pca_accumulator left = BG_PCA_ACCUMULATOR_INIT;
    struct bg_pca_accumulator right = BG_PCA_ACCUMULATOR_INIT;
    for (size_t i = 0; i < count; i++) {
	struct bg_pca_accumulator *partition = i < count / 2 ? &left : &right;
	if (bg_pca_accumulator_add(&streamed, points[i]) != BRLCAD_OK ||
	    bg_pca_accumulator_add(partition, points[i]) != BRLCAD_OK)
	    return failures + 1;
    }
    if (bg_pca_accumulator_frame(&frame, &streamed) != BRLCAD_OK)
	return failures + 1;
    failures += compare_frame(label, "streamed", frame, center,
	reference.matrixU(), reference.singularValues(), !well_conditioned);
    struct bg_pca_accumulator merged = left;
    if (bg_pca_accumulator_merge(&merged, &right) != BRLCAD_OK ||
	bg_pca_accumulator_frame(&frame, &merged) != BRLCAD_OK)
	return failures + 1;
    failures += compare_frame(label, "merged", frame, center,
	reference.matrixU(), reference.singularValues(), !well_conditioned);
    if (bg_pca_accumulator_merge(&right, &left) != BRLCAD_OK ||
	bg_pca_accumulator_frame(&frame, &right) != BRLCAD_OK)
	return failures + 1;
    failures += compare_frame(label, "reverse merge", frame, center,
	reference.matrixU(), reference.singularValues(), !well_conditioned);
    return failures;
}


int
main(int UNUSED(argc), const char **argv)
{
    bu_setprogname(argv[0]);
    const struct {
	const char *label;
	vect_t radii;
	bool well_conditioned;
    } cases[] = {
	{"solid", {4.0, 2.0, 1.0}, true},
	{"thin plate", {4.0, 2.0, 1.0e-9}, false},
	{"thin rod", {4.0, 1.0e-8, 1.0e-9}, false},
	{"plane", {4.0, 2.0, 0.0}, false},
	{"line", {4.0, 0.0, 0.0}, false},
	{"large scale", {4.0e100, 2.0e100, 1.0e100}, true},
	{"small scale", {4.0e-100, 2.0e-100, 1.0e-100}, true}
    };
    /* Oblique axes expose cancellation hidden by axis-aligned fixtures. */
    const Eigen::Matrix3d rotation = Eigen::AngleAxisd(0.731,
	Eigen::Vector3d(1.0, 2.0, 3.0).normalized()).toRotationMatrix();
    int failures = 0;
    for (const auto &test : cases) {
	point_t corners[8];
	for (size_t i = 0; i < 8; i++) {
	    const Eigen::Vector3d corner = rotation * Eigen::Vector3d(
		(i & 1) ? test.radii[X] : -test.radii[X],
		(i & 2) ? test.radii[Y] : -test.radii[Y],
		(i & 4) ? test.radii[Z] : -test.radii[Z]);
	    VSET(corners[i], corner[X], corner[Y], corner[Z]);
	}
	failures += check_points(test.label, 8, corners, test.well_conditioned);
	/* Cross several QR block boundaries and leave a partial final block. */
	point_t repeated[257];
	for (size_t i = 0; i < 257; i++)
	    VMOVE(repeated[i], corners[i % 8]);
	failures += check_points(test.label, 257, repeated,
	    test.well_conditioned);
    }

    point_t translated[19];
    for (size_t i = 0; i < 19; i++) {
	VSET(translated[i], 1.0e15 + ((i * 7) % 17) * 0.125,
	    -1.0e15 + ((i * 11) % 13) * 0.125,
	    5.0e14 + ((i * 3) % 7) * 0.125);
    }
    failures += check_points("large translation", 19, translated, true);

    /* A constant cloud has zero scatter even when summing its coordinates
     * would overflow.  It must still yield a valid orthonormal frame. */
    const point_t coincident[] = {
	{1.0e308, -1.0e308, 1.0e308},
	{1.0e308, -1.0e308, 1.0e308},
	{1.0e308, -1.0e308, 1.0e308}
    };
    failures += check_points("coincident points", 3, coincident, true);
    failures += check_points("single point", 1, coincident, true);
    return failures ? 1 : 0;
}


/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * c-basic-offset: 4
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
