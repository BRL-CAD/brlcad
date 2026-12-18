/*                    R E V O L V E _ B B O X . C
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License version 2.1
 * as published by the Free Software Foundation.
 */

#include "common.h"

#include "bu/app.h"
#include "bu/log.h"
#include "raytrace.h"
#include "rt/geom.h"


#define PROFILE_SEGMENTS 4


static void
init_revolve(struct rt_db_internal *intern,
    struct rt_revolve_internal *revolve, struct rt_sketch_internal *sketch,
    point2d_t vertices[PROFILE_SEGMENTS],
    struct line_seg segments[PROFILE_SEGMENTS],
    void *segment_pointers[PROFILE_SEGMENTS], int reverse[PROFILE_SEGMENTS],
    fastf_t radius, fastf_t thickness, fastf_t half_height, fastf_t angle)
{
    V2SET(vertices[0], radius, -half_height);
    V2SET(vertices[1], radius + thickness, -half_height);
    V2SET(vertices[2], radius + thickness, half_height);
    V2SET(vertices[3], radius, half_height);
    for (int index = 0; index < PROFILE_SEGMENTS; ++index) {
	segments[index].magic = CURVE_LSEG_MAGIC;
	segments[index].start = index;
	segments[index].end = (index + 1) % PROFILE_SEGMENTS;
	segment_pointers[index] = &segments[index];
	reverse[index] = 0;
    }

    sketch->magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch->vert_count = PROFILE_SEGMENTS;
    sketch->verts = vertices;
    sketch->curve.count = PROFILE_SEGMENTS;
    sketch->curve.reverse = reverse;
    sketch->curve.segment = segment_pointers;

    revolve->magic = RT_REVOLVE_INTERNAL_MAGIC;
    VSET(revolve->v3d, 100.0, 200.0, 300.0);
    VSET(revolve->axis3d, 0.0, 0.0, 4.0);
    VSET(revolve->r, 3.0, 0.0, 1.0);
    revolve->ang = angle;
    BU_VLS_INIT(&revolve->sketch_name);
    revolve->skt = sketch;

    RT_DB_INTERNAL_INIT(intern);
    intern->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern->idb_type = ID_REVOLVE;
    intern->idb_meth = &OBJ[ID_REVOLVE];
    intern->idb_ptr = revolve;
}


static int
get_bounds(point_t *minimum, point_t *maximum, struct soltab *solid,
    fastf_t radius, fastf_t thickness, fastf_t half_height, fastf_t angle)
{
    point2d_t vertices[PROFILE_SEGMENTS] = {{0.0, 0.0}};
    struct line_seg segments[PROFILE_SEGMENTS] = {{0}};
    void *segment_pointers[PROFILE_SEGMENTS] = {NULL};
    int reverse[PROFILE_SEGMENTS] = {0};
    struct rt_sketch_internal sketch = {0};
    struct rt_revolve_internal revolve = {0};
    struct rt_db_internal intern;
    const struct bn_tol tolerance = BN_TOL_INIT_TOL;

    init_revolve(&intern, &revolve, &sketch, vertices, segments,
	segment_pointers, reverse, radius, thickness, half_height, angle);
    const int result = OBJ[ID_REVOLVE].ft_bbox(&intern, minimum, maximum,
	&tolerance);
    if (!result && solid)
	OBJ[ID_REVOLVE].ft_prep(solid, &intern, NULL);
    bu_vls_free(&revolve.sketch_name);
    return result;
}


static int
check_partial_bounds(fastf_t angle)
{
    const fastf_t radius = 1.0e9;
    const fastf_t thickness = 1.0;
    const fastf_t half_height = 2.0;
    const fastf_t tolerance = 1.0e-4;
    point_t minimum, maximum;
    struct soltab solid = {0};

    if (get_bounds(&minimum, &maximum, &solid, radius, thickness,
	    half_height, angle) || !solid.st_specific)
	return 1;

    const fastf_t transverse_minimum = angle > 0.0 ? 0.0 :
	(radius + thickness) * sin(angle);
    const fastf_t transverse_maximum = angle > 0.0 ?
	(radius + thickness) * sin(angle) : 0.0;
    if (!NEAR_EQUAL(minimum[X], 100.0 + radius * cos(angle), tolerance) ||
	!NEAR_EQUAL(maximum[X], 100.0 + radius + thickness, tolerance) ||
	!NEAR_EQUAL(minimum[Y], 200.0 + transverse_minimum, tolerance) ||
	!NEAR_EQUAL(maximum[Y], 200.0 + transverse_maximum, tolerance) ||
	!NEAR_EQUAL(minimum[Z], 300.0 - half_height, tolerance) ||
	!NEAR_EQUAL(maximum[Z], 300.0 + half_height, tolerance)) {
	bu_log("partial REVOLVE bounds: (%g %g %g) .. (%g %g %g)\n",
	    V3ARGS(minimum), V3ARGS(maximum));
	OBJ[ID_REVOLVE].ft_free(&solid);
	return 1;
    }
    if (!VNEAR_EQUAL(minimum, solid.st_min, tolerance) ||
	!VNEAR_EQUAL(maximum, solid.st_max, tolerance)) {
	bu_log("REVOLVE prep and bbox bounds differ\n");
	OBJ[ID_REVOLVE].ft_free(&solid);
	return 1;
    }
    OBJ[ID_REVOLVE].ft_free(&solid);
    return 0;
}


static int
check_full_bounds(void)
{
    const fastf_t radius = 20.0;
    const fastf_t thickness = 2.0;
    const point_t expected_minimum = {78.0, 178.0, 297.0};
    const point_t expected_maximum = {122.0, 222.0, 303.0};
    point_t minimum, maximum;

    if (get_bounds(&minimum, &maximum, NULL, radius, thickness, 3.0,
	    M_2PI))
	return 1;
    if (!VNEAR_EQUAL(minimum, expected_minimum, SMALL_FASTF) ||
	!VNEAR_EQUAL(maximum, expected_maximum, SMALL_FASTF)) {
	bu_log("full REVOLVE bounds: (%g %g %g) .. (%g %g %g)\n",
	    V3ARGS(minimum), V3ARGS(maximum));
	return 1;
    }
    return 0;
}


static int
check_rejected(struct rt_db_internal *intern)
{
    struct soltab solid = {0};
    point_t minimum, maximum;
    const int bbox_result = OBJ[ID_REVOLVE].ft_bbox(intern, &minimum,
	&maximum, NULL);
    const int prep_result = OBJ[ID_REVOLVE].ft_prep(&solid, intern, NULL);

    if (!prep_result && solid.st_specific)
	OBJ[ID_REVOLVE].ft_free(&solid);
    return !bbox_result || !prep_result;
}


static int
check_degenerate_frames(void)
{
    point2d_t vertices[PROFILE_SEGMENTS] = {{0.0, 0.0}};
    struct line_seg segments[PROFILE_SEGMENTS] = {{0}};
    void *segment_pointers[PROFILE_SEGMENTS] = {NULL};
    int reverse[PROFILE_SEGMENTS] = {0};
    struct rt_sketch_internal sketch = {0};
    struct rt_revolve_internal revolve = {0};
    struct rt_db_internal intern;

    init_revolve(&intern, &revolve, &sketch, vertices, segments,
	segment_pointers, reverse, 5.0, 1.0, 2.0, M_PI_2);
    VSETALL(revolve.axis3d, 0.0);
    if (check_rejected(&intern)) {
	bu_vls_free(&revolve.sketch_name);
	return 1;
    }
    VSET(revolve.axis3d, 0.0, 0.0, 1.0);
    VSET(revolve.r, 0.0, 0.0, 2.0);
    if (check_rejected(&intern)) {
	bu_vls_free(&revolve.sketch_name);
	return 1;
    }
    VSET(revolve.r, 1.0, 0.0, 0.0);
    revolve.ang = 0.0;
    if (check_rejected(&intern)) {
	bu_vls_free(&revolve.sketch_name);
	return 1;
    }
    revolve.ang = NAN;
    if (check_rejected(&intern)) {
	bu_vls_free(&revolve.sketch_name);
	return 1;
    }
    revolve.ang = M_PI_2;
    segments[0].start = -1;
    if (check_rejected(&intern)) {
	bu_vls_free(&revolve.sketch_name);
	return 1;
    }
    segments[0].start = 0;
    vertices[0][X] = INFINITY;
    if (check_rejected(&intern)) {
	bu_vls_free(&revolve.sketch_name);
	return 1;
    }
    vertices[0][X] = 5.0;
    segment_pointers[0] = NULL;
    if (check_rejected(&intern)) {
	bu_vls_free(&revolve.sketch_name);
	return 1;
    }
    bu_vls_free(&revolve.sketch_name);
    return 0;
}


int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 1)
	return 1;
    return check_partial_bounds(1.0e-6) ||
	check_partial_bounds(-1.0e-6) || check_full_bounds() ||
	check_degenerate_frames();
}
