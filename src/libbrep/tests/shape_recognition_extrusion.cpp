/*       S H A P E _ R E C O G N I T I O N _ E X T R U S I O N . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License version 2.1
 * as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this file; see the file named COPYING for more information.
 */

#include <common.h>

#include <algorithm>
#include <cmath>
#include <vector>

#include <bu/app.h>
#include <shape_recognition/shape_recognition.h>

static ON_NurbsSurface
make_surface(int path_direction, bool rational,
    const std::vector<double> &path_fractions)
{
    const int profile_count = 4;
    const int path_count = (int)path_fractions.size();
    const int path_order = std::min(path_count, 4);
    const int u_order = path_direction == 0 ? path_order : 4;
    const int v_order = path_direction == 0 ? 4 : path_order;
    const int u_count = path_direction == 0 ? path_count : profile_count;
    const int v_count = path_direction == 0 ? profile_count : path_count;
    ON_NurbsSurface surface(3, rational, u_order, v_order, u_count, v_count);
    surface.MakeClampedUniformKnotVector(0);
    surface.MakeClampedUniformKnotVector(1);

    const ON_3dPoint profile[] = {
	ON_3dPoint(-2.0, 0.0, 0.0),
	ON_3dPoint(-1.0, 3.0, 0.5),
	ON_3dPoint(2.0, 2.0, -0.5),
	ON_3dPoint(3.0, 0.0, 0.0)
    };
    const double profile_weights[] = {1.0, 0.75, 1.25, 1.0};
    const ON_3dVector sweep(4.0, -2.0, 7.0);

    for (int path_index = 0; path_index < path_count; ++path_index) {
	for (int profile_index = 0; profile_index < profile_count;
		++profile_index) {
	    const int u = path_direction == 0 ? path_index : profile_index;
	    const int v = path_direction == 0 ? profile_index : path_index;
	    const ON_3dPoint point = profile[profile_index] +
		path_fractions[(size_t)path_index] * sweep;
	    if (rational) {
		const double path_weight = 1.0 + 0.2 * path_index;
		const double weight = path_weight *
		    profile_weights[profile_index];
		surface.SetCV(u, v, ON_4dPoint(point.x * weight,
		    point.y * weight, point.z * weight, weight));
	    } else {
		surface.SetCV(u, v, point);
	    }
	}
    }
    return surface;
}

static bool
recognizes(const ON_Surface &surface, int expected_direction)
{
    int direction = -1;
    ON_3dVector translation;
    if (!exact_translational_surface(&surface, &direction, &translation))
	return false;
    return direction == expected_direction &&
	(translation - ON_3dVector(4.0, -2.0, 7.0)).Length() <=
	ON_ZERO_TOLERANCE;
}

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    (void)argc;

    const std::vector<double> linear = {0.0, 1.0};
    const std::vector<double> elevated = {
	0.0, 1.0 / 3.0, 2.0 / 3.0, 1.0
    };
    ON_NurbsSurface polynomial = make_surface(0, false, linear);
    if (!recognizes(polynomial, 0))
	return 1;

    ON_NurbsSurface rational = make_surface(0, true, linear);
    if (!recognizes(rational, 0))
	return 2;

    ON_NurbsSurface transposed = make_surface(1, false, linear);
    if (!recognizes(transposed, 1))
	return 3;

    ON_NurbsSurface degree_elevated = make_surface(1, true, elevated);
    if (!recognizes(degree_elevated, 1))
	return 4;

    ON_NurbsSurface tapered = make_surface(0, false, linear);
    ON_3dPoint tapered_point;
    tapered.GetCV(1, 2, tapered_point);
    tapered_point.x += 0.01;
    tapered.SetCV(1, 2, tapered_point);
    int direction = -1;
    ON_3dVector translation;
    if (exact_translational_surface(&tapered, &direction, &translation))
	return 5;

    ON_NurbsSurface nonseparable = make_surface(0, true, linear);
    ON_4dPoint weighted_point;
    nonseparable.GetCV(1, 2, weighted_point);
    weighted_point *= 1.1;
    nonseparable.SetCV(1, 2, weighted_point);
    if (exact_translational_surface(&nonseparable, &direction, &translation))
	return 6;

    ON_NurbsSurface reversing = make_surface(0, false,
	std::vector<double>{0.0, 0.8, 0.6, 1.0});
    if (exact_translational_surface(&reversing, &direction, &translation))
	return 7;

    ON_NurbsSurface zero_length = make_surface(0, false,
	std::vector<double>{0.0, 0.0});
    if (exact_translational_surface(&zero_length, &direction, &translation))
	return 8;

    const double loose_limit = 0.01;
    const double tight_limit = 0.001;
    const double tapered_bound = fit_translational_surface(direction, translation, tapered);
    if (direction != 0 || !(tapered_bound > tight_limit && tapered_bound <= loose_limit))
	return 9;

    if (!tapered.Transpose())
	return 10;
    const double transposed_bound = fit_translational_surface(direction, translation, tapered);
    if (direction != 1 || !NEAR_EQUAL(tapered_bound, transposed_bound, ON_ZERO_TOLERANCE))
	return 11;

    if (std::isfinite(fit_translational_surface(direction, translation, nonseparable)))
	return 12;

    return 0;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: stroustrup
// End:
// ex: shiftwidth=4 tabstop=8
