/*          S H A P E _ R E C O G N I T I O N _ P L A N A R . C P P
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

#include "common.h"

#include "bu/app.h"
#include "bu/log.h"
#include "shape_recognition/shape_recognition.h"


static int
expect_closed(const char *description, const int *faces, size_t face_count,
    bool expected)
{
    const bool actual = brep_csg_closed_triangle_mesh(faces, face_count);
    if (actual == expected)
	return 0;
    bu_log("%s: expected %s mesh, reported %s\n", description,
	expected ? "closed" : "open", actual ? "closed" : "open");
    return 1;
}


int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 1)
	return 1;

    const int tetrahedron[] = {
	0, 2, 1,
	0, 1, 3,
	1, 2, 3,
	2, 0, 3
    };
    const int open_tetrahedron[] = {
	0, 2, 1,
	0, 1, 3,
	1, 2, 3
    };
    const int degenerate[] = {
	0, 2, 1,
	0, 1, 3,
	1, 2, 3,
	2, 2, 3
    };
    const int nonmanifold[] = {
	0, 2, 1,
	0, 1, 3,
	1, 2, 3,
	2, 0, 3,
	0, 2, 1
    };
    const int disconnected[] = {
	0, 2, 1,
	0, 1, 3,
	1, 2, 3,
	2, 0, 3,
	4, 6, 5,
	4, 5, 7,
	5, 6, 7,
	6, 4, 7
    };

    int failures = 0;
    failures += expect_closed("tetrahedron", tetrahedron, 4, true);
    failures += expect_closed("open tetrahedron", open_tetrahedron, 3,
	false);
    failures += expect_closed("degenerate triangle", degenerate, 4, false);
    failures += expect_closed("non-manifold edge", nonmanifold, 5, false);
    failures += expect_closed("disconnected closed shells", disconnected, 8,
	true);
    failures += expect_closed("empty mesh", NULL, 0, false);
    return failures ? 1 : 0;
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
