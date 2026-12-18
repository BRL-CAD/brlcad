/*          S H A P E _ R E C O G N I T I O N _ A X I S . C P P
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

#include <bu/app.h>
#include <shape_recognition/shape_recognition.h>

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    (void)argc;
    const ON_Line axis(ON_3dPoint::Origin, ON_3dPoint(1.0, 0.0, 0.0));
    ON_3dPointArray points;
    double minimum = 0.0;
    double maximum = 0.0;

    if (axis_parameter_range(axis, points, minimum, maximum))
	return 1;

    points.Append(ON_3dPoint(-5.0, 0.0, 0.0));
    if (axis_parameter_range(axis, points, minimum, maximum))
	return 2;

    points.Append(ON_3dPoint(-2.0, 0.0, 0.0));
    if (!axis_parameter_range(axis, points, minimum, maximum))
	return 3;
    if (!NEAR_EQUAL(minimum, -5.0, VUNITIZE_TOL))
	return 4;
    if (!NEAR_EQUAL(maximum, -2.0, VUNITIZE_TOL))
	return 5;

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
