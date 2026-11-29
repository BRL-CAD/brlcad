/*        P O L Y G O N _ T R I A N G U L A T E _ V A L U E . C
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by the
 * U.S. Army Research Laboratory.
 *
 * Distributed under the terms of the GNU Lesser General Public License
 * (LGPL), version 2.1.
 */

#include "common.h"

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "bu.h"
#include "bg.h"

static int
expect_failure(struct bg_polygon *polygon, triangulation_t type)
{
    /* Nonempty sentinels expose stale outputs on any failure path. */
    int *faces = (int *)(uintptr_t)1;
    point_t *points = (point_t *)(uintptr_t)1;
    int face_count = 1;
    int point_count = 1;
    if (!bg_polygon_triangulate(&faces, &face_count, &points, &point_count,
	    polygon, type) || faces || points || face_count || point_count) {
	bu_log("invalid polygon left unexpected triangulation outputs\n");
	return 1;
    }
    return 0;
}

static int
expect_area(struct bg_polygon *polygon, triangulation_t type, fastf_t expected)
{
    const fastf_t area_tolerance = 1.0e-7;
    int *faces = NULL;
    point_t *points = NULL;
    int face_count = 0;
    int point_count = 0;
    int failed = bg_polygon_triangulate(&faces, &face_count, &points,
	&point_count, polygon, type);
    fastf_t area = 0.0;
    if (!faces || !points || face_count < 1 || point_count < 3)
	failed = 1;
    for (int i = 0; !failed && i < face_count; i++) {
	for (int corner = 0; corner < 3; corner++) {
	    int index = faces[3*i + corner];
	    if (index < 0 || index >= point_count)
		failed = 1;
	}
	if (failed)
	    break;
	vect_t first, second, cross;
	VSUB2(first, points[faces[3*i + 1]], points[faces[3*i]]);
	VSUB2(second, points[faces[3*i + 2]], points[faces[3*i]]);
	VCROSS(cross, first, second);
	area += 0.5 * MAGNITUDE(cross);
    }
    if (!isfinite(area) || !NEAR_EQUAL(area, expected, area_tolerance))
	failed = 1;
    if (failed)
	bu_log("polygon triangulation type %d: area %g, expected %g; %d faces, %d points\n",
	    (int)type, area, expected, face_count, point_count);
    bu_free(faces, "polygon test faces");
    bu_free(points, "polygon test points");
    return failed;
}

int
main(void)
{
    bu_setprogname("bg_polygon_triangulate_value");
    int failures = 0;
    struct bg_polygon polygon;
    memset(&polygon, 0, sizeof(polygon));
    failures += expect_failure(NULL, TRI_ANY);
    failures += expect_failure(&polygon, TRI_ANY);
    polygon.num_contours = 1;
    failures += expect_failure(&polygon, TRI_ANY);

    point_t square[] = {{0, 0, 5}, {2, 0, 5}, {2, 2, 5}, {0, 2, 5}, {0, 0, 5}};
    struct bg_poly_contour contours[4];
    memset(contours, 0, sizeof(contours));
    polygon.contour = contours;
    contours[0].num_points = 4;
    failures += expect_failure(&polygon, TRI_ANY);
    contours[0].point = square;
    contours[0].open = 1;
    failures += expect_failure(&polygon, TRI_ANY);
    contours[0].open = 0;
    contours[0].num_points = 2;
    failures += expect_failure(&polygon, TRI_ANY);
    contours[0].num_points = (size_t)INT_MAX + 1;
    failures += expect_failure(&polygon, TRI_ANY);
    contours[0].num_points = 4;
    square[0][X] = INFINITY;
    failures += expect_failure(&polygon, TRI_ANY);
    square[0][X] = 0;
    failures += expect_failure(&polygon, TRI_MONOTONE);

    failures += expect_area(&polygon, TRI_ANY, 4);
    failures += expect_area(&polygon, TRI_EAR_CLIPPING, 4);
    failures += expect_area(&polygon, TRI_DELAUNAY, 4);
    contours[0].num_points = 5;
    /* The constrained backend rejects duplicate constraint coordinates;
     * ear clipping accepts and strips the repeated closing point. */
    failures += expect_failure(&polygon, TRI_ANY);
    failures += expect_area(&polygon, TRI_EAR_CLIPPING, 4);
    contours[0].num_points = 4;

    /* Separate outlines must not be passed to the backend as holes. */
    point_t separate[] = {{4, 0, 5}, {6, 0, 5}, {6, 2, 5}, {4, 2, 5}};
    int hole_flags[4] = {0, 0, 0, 0};
    polygon.hole = hole_flags;
    polygon.num_contours = 2;
    contours[1].point = separate;
    contours[1].num_points = 4;
    failures += expect_area(&polygon, TRI_ANY, 8);
    failures += expect_area(&polygon, TRI_EAR_CLIPPING, 8);

    /* Start with a hole to exercise plane selection, then nest a filled
     * island and its own hole inside the outer hole. */
    point_t outer[] = {{0, 0, 5}, {10, 0, 5}, {10, 10, 5}, {0, 10, 5}};
    point_t hole[] = {{2, 2, 5}, {8, 2, 5}, {8, 8, 5}, {2, 8, 5}};
    point_t island[] = {{4, 4, 5}, {6, 4, 5}, {6, 6, 5}, {4, 6, 5}};
    point_t inner_hole[] = {{4.5, 4.5, 5}, {5.5, 4.5, 5}, {5.5, 5.5, 5}, {4.5, 5.5, 5}};
    contours[0].point = hole;
    contours[1].point = outer;
    contours[2].point = island;
    contours[2].num_points = 4;
    contours[3].point = inner_hole;
    contours[3].num_points = 4;
    hole_flags[0] = 1;
    hole_flags[3] = 1;
    polygon.num_contours = 4;
    failures += expect_area(&polygon, TRI_ANY, 67);
    failures += expect_area(&polygon, TRI_EAR_CLIPPING, 67);

    /* Without flags, retain the legacy first-outline/rest-holes convention. */
    polygon.hole = NULL;
    polygon.num_contours = 2;
    contours[0].point = outer;
    contours[1].point = hole;
    failures += expect_area(&polygon, TRI_ANY, 64);
    failures += expect_area(&polygon, TRI_EAR_CLIPPING, 64);
    polygon.hole = hole_flags;
    hole_flags[1] = 1;
    failures += expect_failure(&polygon, TRI_ANY);
    hole_flags[0] = 0;
    contours[1].point = separate;
    contours[0].point = square;
    failures += expect_failure(&polygon, TRI_ANY);

    return failures ? 1 : 0;
}

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
