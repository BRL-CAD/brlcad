/*                 T R I M E S H _ S O L I D . C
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

#include <limits.h>
#include <string.h>

#include "bu/app.h"
#include "bu/malloc.h"
#include "bg/trimesh.h"


static int
check_solid_diagnostics(int *faces, int face_count, int unmatched,
    int misoriented, int excess)
{
    fastf_t vertices[15] = {
	0.0, 0.0, 0.0,
	1.0, 0.0, 0.0,
	0.0, 1.0, 0.0,
	0.0, 0.0, 1.0,
	0.0, -1.0, 0.0
    };
    int *bad_edges = NULL;
    struct bg_trimesh_solid_errors errors = BG_TRIMESH_SOLID_ERRORS_INIT_NULL;
    const int expected = unmatched || misoriented || excess;
    int failed =
	((bg_trimesh_solid2(5, face_count, vertices, faces, &errors) != 0) !=
	 expected);

    failed |= errors.unmatched.count != unmatched;
    failed |= errors.misoriented.count != misoriented;
    failed |= errors.excess.count != excess;
    failed |= ((bg_trimesh_solid2(5, face_count, vertices, faces, NULL) != 0)
	!= expected);
    failed |= bg_trimesh_solid(5, face_count, vertices, faces,
	&bad_edges) != expected;
    failed |= (expected && !bad_edges) || (!expected && bad_edges);

    bg_free_trimesh_solid_errors(&errors);
    if (bad_edges)
	bu_free(bad_edges, "bad edges");

    return failed;
}


static int
test_solid_diagnostics(void)
{
    /* Reverse one tetrahedron face, then attach a fin to an edge.  Boundary,
     * orientation, and overuse defects must be reported independently. */
    int faces[15] = {
	0, 1, 2,
	0, 1, 3,
	1, 2, 3,
	2, 0, 3,
	0, 1, 4
    };

    if (check_solid_diagnostics(faces, 5, 2, 2, 1) ||
	check_solid_diagnostics(faces, 4, 0, 3, 0))
	return 1;

    faces[1] = 2;
    faces[2] = 1;
    return check_solid_diagnostics(faces, 5, 2, 0, 1) ||
	check_solid_diagnostics(faces, 4, 0, 0, 0);
}


/* Relabel every use of vertex 3.  Edge pairing and winding stay valid
 * even though the resulting tetrahedron references missing storage. */
static int
test_invalid_indices(void)
{
    point_t points[] = {{0,0,0}, {1,0,0}, {0,1,0}, {0,0,1}};
    /* C before C23 has no implicit point_t * to const point_t * conversion. */
    const point_t *cpoints = (const point_t *)points;
    fastf_t *v = points[0];
    int good[] = {0,2,1, 0,1,3, 1,2,3, 2,0,3};
    const int expected_edges[] = {0, 1, 0, 2, 1, 2};
    const int invalid[] = {-1, 4, INT_MAX};
    point_t lo, hi;

    if (bg_trimesh_invalid_indices(4, 4, good, NULL, NULL) ||
	bg_trimesh_invalid_indices(4, INT_MAX, good, NULL, NULL) != -1 ||
	bg_trimesh_invalid_indices(4, 1, NULL, NULL, NULL) != -1 ||
	!bg_trimesh_manifold_closed(4, 4, v, good) ||
	!bg_trimesh_oriented(4, 4, v, good) ||
	bg_trimesh_area(good, 4, cpoints, 4) <= 0 ||
	bg_trimesh_volume(good, 4, cpoints, 4) <= 0 ||
	bg_trimesh_aabb(&lo, &hi, good, 4, cpoints, 4) < 0)
	return 1;

    for (size_t i = 0; i < sizeof(invalid)/sizeof(invalid[0]); ++i) {
	int bad[12], rows[4] = {0};
	int count = -1;
	int *edges = NULL;
	struct bg_trimesh_faces found = BG_TRIMESH_FACES_INIT_NULL;
	struct bg_trimesh_solid_errors errors = BG_TRIMESH_SOLID_ERRORS_INIT_NULL;
	found.faces = rows;
	memcpy(bad, good, sizeof(good));
	bad[5] = bad[8] = bad[11] = invalid[i];

	int failed = bg_trimesh_invalid_indices(4, 4, bad, bg_trimesh_face_gather, &found) != 3 ||
	    found.count != 3 || rows[0] != 1 || rows[1] != 2 || rows[2] != 3 ||
	    bg_trimesh_invalid_indices(4, 4, bad, bg_trimesh_face_exit, NULL) != 1 ||
	    !bg_trimesh_solid2(4, 4, v, bad, &errors) ||
	    !bg_trimesh_solid(4, 4, v, bad, NULL) ||
	    !bg_trimesh_solid(4, 4, v, bad, &edges) || !edges ||
	    bg_trimesh_manifold_closed(4, 4, v, bad) ||
	    bg_trimesh_oriented(4, 4, v, bad) ||
	    bg_trimesh_hanging_nodes(4, 2, v, bad, NULL) ||
	    errors.degenerate.count || errors.unmatched.count != 3 ||
	    memcmp(edges, expected_edges, sizeof(expected_edges)) != 0 ||
	    errors.excess.count || errors.misoriented.count ||
	    bg_trimesh_area(bad, 4, cpoints, 4) >= 0 ||
	    bg_trimesh_volume(bad, 4, cpoints, 4) >= 0 ||
	    bg_trimesh_aabb(&lo, &hi, bad, 4, cpoints, 4) || hi[2] >= 1 ||
	    bg_trimesh_aabb(&lo, &hi, bad+3, 3, cpoints, 4) >= 0 ||
	    bg_trimesh_isect(NULL, &count, NULL, NULL, NULL, NULL, NULL, NULL,
		bad, 4, points, 4, good, 4, points, 4) || count ||
	    bg_trimesh_isect(NULL, &count, NULL, NULL, NULL, NULL, NULL, NULL,
		good, 4, points, 4, bad, 4, points, 4) || count;
	bg_free_trimesh_solid_errors(&errors);
	if (edges)
	    bu_free(edges, "bad edges");
	if (failed)
	    return 1;
    }
    return 0;
}


static int
test_mixed_faces(void)
{
    fastf_t v[12] = {0};
    int faces[] = {-1,1,2, 0,2,1, 0,1,3, 1,2,3, 2,0,3};
    struct bg_trimesh_solid_errors errors = BG_TRIMESH_SOLID_ERRORS_INIT_NULL;

    /* A valid closed subset must never certify the entire input. */
    int failed = !bg_trimesh_solid2(4, 5, v, faces, &errors) ||
	errors.unmatched.count || errors.degenerate.count;
    bg_free_trimesh_solid_errors(&errors);

    /* A bad first row must not renumber subsequent diagnostics. */
    faces[6] = faces[7];
    failed |= !bg_trimesh_solid2(4, 5, v, faces, &errors) ||
	errors.degenerate.count != 1 || errors.degenerate.faces[0] != 2;
    bg_free_trimesh_solid_errors(&errors);
    return failed;
}


static int
test_free_helpers(void)
{
    struct bg_trimesh_edges edges = BG_TRIMESH_EDGES_INIT_NULL;
    struct bg_trimesh_faces faces = BG_TRIMESH_FACES_INIT_NULL;

    edges.count = 1;
    edges.edges = (int *)bu_malloc(2 * sizeof(int), "test edges");
    faces.count = 1;
    faces.faces = (int *)bu_malloc(sizeof(int), "test faces");
    bg_free_trimesh_edges(&edges);
    bg_free_trimesh_faces(&faces);

    return edges.count != 0 || edges.edges || faces.count != 0 || faces.faces;
}


static int
test_hanging_nodes(void)
{
    fastf_t vertices[] = {
	0.0, 0.0, 0.0,
	10.0, 0.0, 0.0,
	5.0, 0.0, 0.0,
	0.0, 10.0, 0.0,
	0.0, -10.0, 0.0
    };
    int faces[] = {0, 1, 3, 0, 4, 2, 2, 4, 1, 0, 1, 5};
    const int triangle_edges[] = {0, 1, 0, 3, 1, 3};
    const int split_edges[] = {0, 2, 0, 3, 0, 4, 1, 2, 1, 3, 1, 4};
    struct bg_trimesh_solid_errors errors = BG_TRIMESH_SOLID_ERRORS_INIT_NULL;

    int failed = bg_trimesh_hanging_nodes(5, 1, vertices, faces, &errors) != 0 ||
	errors.unmatched.count != 3 || !errors.unmatched.edges ||
	memcmp(errors.unmatched.edges, triangle_edges, sizeof(triangle_edges)) != 0;
    bg_free_trimesh_solid_errors(&errors);

    failed |= bg_trimesh_hanging_nodes(5, 4, vertices, faces, &errors) != 1 ||
	errors.unmatched.count != 6 || !errors.unmatched.edges ||
	memcmp(errors.unmatched.edges, split_edges, sizeof(split_edges)) != 0;
    bg_free_trimesh_solid_errors(&errors);
    return failed;
}


int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 1)
	return 1;

    return test_solid_diagnostics() || test_invalid_indices() ||
	test_mixed_faces() || test_free_helpers() || test_hanging_nodes();
}
