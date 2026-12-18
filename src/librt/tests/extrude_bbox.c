/*                   E X T R U D E _ B B O X . C
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */

#include "common.h"

#include <string.h>

#include "bu/app.h"
#include "bu/log.h"
#include "raytrace.h"
#include "rt/geom.h"

static void
init_extrude(struct rt_db_internal *intern, struct rt_extrude_internal *extrude,
	struct rt_sketch_internal *sketch, point2d_t *vertices,
	struct carc_seg *arc, struct line_seg *chord, void **segments,
	int *reverse, fastf_t half_chord, fastf_t radius, int orientation)
{
    V2SET(vertices[0], -half_chord, 0.0);
    V2SET(vertices[1], half_chord, 0.0);
    arc->magic = CURVE_CARC_MAGIC;
    arc->start = 0;
    arc->end = 1;
    arc->radius = radius;
    arc->center_is_left = 1;
    arc->orientation = orientation;
    chord->magic = CURVE_LSEG_MAGIC;
    chord->start = 1;
    chord->end = 0;
    segments[0] = arc;
    segments[1] = chord;

    sketch->magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch->vert_count = 2;
    sketch->verts = vertices;
    sketch->curve.count = 2;
    sketch->curve.reverse = reverse;
    sketch->curve.segment = segments;

    extrude->magic = RT_EXTRUDE_INTERNAL_MAGIC;
    VSET(extrude->V, 100.0, 200.0, 300.0);
    VSET(extrude->h, 0.0, 0.0, 10.0);
    VSET(extrude->u_vec, 1.0, 0.0, 0.0);
    VSET(extrude->v_vec, 0.0, 1.0, 0.0);
    extrude->skt = sketch;

    RT_DB_INTERNAL_INIT(intern);
    intern->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern->idb_type = ID_EXTRUDE;
    intern->idb_meth = &OBJ[ID_EXTRUDE];
    intern->idb_ptr = extrude;
}


static int
get_bounds(point_t *minimum, point_t *maximum, fastf_t half_chord,
	fastf_t radius, int orientation)
{
    point2d_t vertices[2] = {{0.0, 0.0}, {0.0, 0.0}};
    struct carc_seg arc = {0};
    struct line_seg chord = {0};
    void *segments[2] = {NULL, NULL};
    int reverse[2] = {0, 0};
    struct rt_sketch_internal sketch = {0};
    struct rt_extrude_internal extrude = {0};
    struct rt_db_internal intern;
    const struct bn_tol tolerance = BN_TOL_INIT_TOL;
    init_extrude(&intern, &extrude, &sketch, vertices, &arc, &chord,
	segments, reverse, half_chord, radius, orientation);
    return OBJ[ID_EXTRUDE].ft_bbox(&intern, minimum, maximum, &tolerance);
}


static int
check_large_radius_bounds(int orientation)
{
    point_t minimum, maximum;

    if (get_bounds(&minimum, &maximum, 1.0, 1000000.0, orientation))
	return 1;

    if (!orientation) {
	if (!NEAR_EQUAL(minimum[X], 99.0, SMALL_FASTF) ||
	    !NEAR_EQUAL(maximum[X], 101.0, SMALL_FASTF) ||
	    minimum[Y] < 199.999 || maximum[Y] > 200.001 ||
	    !NEAR_EQUAL(minimum[Z], 300.0, SMALL_FASTF) ||
	    !NEAR_EQUAL(maximum[Z], 310.0, SMALL_FASTF)) {
	    bu_log("minor arc bounds are loose: (%g %g %g) .. (%g %g %g)\n",
		V3ARGS(minimum), V3ARGS(maximum));
	    return 1;
	}
    } else if (maximum[X] - minimum[X] < 1999999.0 ||
	maximum[Y] - minimum[Y] < 1999999.0) {
	bu_log("major arc was incorrectly bounded as the minor sweep\n");
	return 1;
    }
    return 0;
}


static int
check_shot(struct soltab *solid, struct application *application,
	const point_t origin, const vect_t direction, int expect_hit,
	fastf_t expected_in, fastf_t expected_out, fastf_t tolerance)
{
    struct xray ray = {0};
    struct seg head;
    struct seg *segment;
    int hit_count;
    int failed = 0;

    ray.magic = RT_RAY_MAGIC;
    VMOVE(ray.r_pt, origin);
    VMOVE(ray.r_dir, direction);
    BU_LIST_INIT(&head.l);
    hit_count = OBJ[ID_EXTRUDE].ft_shot(solid, &ray, application, &head);
    if (expect_hit) {
	if (hit_count <= 0 || BU_LIST_IS_EMPTY(&head.l)) {
	    bu_log("expected EXTRUDE hit, got %d\n", hit_count);
	    failed = 1;
	} else {
	    segment = BU_LIST_FIRST(seg, &head.l);
	    if (!NEAR_EQUAL(segment->seg_in.hit_dist, expected_in, tolerance) ||
		!NEAR_EQUAL(segment->seg_out.hit_dist, expected_out, tolerance)) {
		bu_log("EXTRUDE interval %.17g..%.17g, expected %.17g..%.17g\n",
		    segment->seg_in.hit_dist, segment->seg_out.hit_dist,
		    expected_in, expected_out);
		failed = 1;
	    }
	}
    } else if (hit_count > 0 || !BU_LIST_IS_EMPTY(&head.l)) {
	bu_log("expected EXTRUDE miss, got %d\n", hit_count);
	failed = 1;
    }
    while (BU_LIST_WHILE(segment, seg, &head.l)) {
	BU_LIST_DEQUEUE(&segment->l);
	RT_FREE_SEG(segment, application->a_resource);
    }
    return failed;
}


static int
check_ray_case(fastf_t radius, fastf_t half_chord)
{
    point2d_t vertices[2] = {{0.0, 0.0}, {0.0, 0.0}};
    struct carc_seg arc = {0};
    struct line_seg chord = {0};
    void *segments[2] = {NULL, NULL};
    int reverse[2] = {0, 0};
    struct rt_sketch_internal sketch = {0};
    struct rt_extrude_internal extrude = {0};
    struct rt_db_internal intern;
    struct directory entry = {0};
    struct soltab solid = {0};
    struct rt_i *rtip;
    struct application application;
    struct resource *resource = &rt_uniresource;
    int failed = 0;

    init_extrude(&intern, &extrude, &sketch, vertices, &arc, &chord,
	segments, reverse, half_chord, radius, 0);
    rtip = rt_dirbuild_inmem(NULL, 0, NULL, 0);
    if (!rtip)
	return 1;
    entry.d_magic = RT_DIR_MAGIC;
    entry.d_namep = "large-radius-extrude";
    solid.l.magic = RT_SOLTAB_MAGIC;
    solid.l2.magic = RT_SOLTAB2_MAGIC;
    solid.st_rtip = rtip;
    solid.st_dp = &entry;
    solid.st_id = ID_EXTRUDE;
    solid.st_meth = &OBJ[ID_EXTRUDE];
    if (OBJ[ID_EXTRUDE].ft_prep(&solid, &intern, rtip)) {
	rt_i_destroy(rtip);
	return 1;
    }
    rt_init_resource(resource, 0, rtip);
    RT_APPLICATION_INIT(&application);
    application.a_rt_i = rtip;
    application.a_resource = resource;

    {
	point_t origin;
	vect_t direction;
	fastf_t ratio = half_chord / radius;
	fastf_t center_distance = radius *
	    sqrt((1.0 - ratio) * (1.0 + ratio));
	fastf_t sagitta = half_chord * half_chord /
	    (radius + center_distance);
	fastf_t arc_y = 200.0 - sagitta;

	VSET(origin, 100.0, 199.0, 305.0);
	VSET(direction, 0.0, 1.0, 0.0);
	failed += check_shot(&solid, &application, origin, direction, 1,
	    arc_y - 199.0, 1.0, RT_LEN_TOL);

	arc_y = 200.0 -
	    (half_chord * half_chord -
	    0.99 * half_chord * 0.99 * half_chord) /
	    (radius + radius * sqrt(1.0 -
	    0.99 * ratio * 0.99 * ratio));
	VSET(origin, 100.0 + 0.99 * half_chord, 199.0, 305.0);
	failed += check_shot(&solid, &application, origin, direction, 1,
	    arc_y - 199.0, 1.0, RT_LEN_TOL);

	VSET(origin, 100.0 + 1.01 * half_chord, 199.0, 305.0);
	failed += check_shot(&solid, &application, origin, direction, 0,
	    0.0, 0.0, 0.0);

	VSET(origin, 100.0, 199.75, 290.0);
	VSET(direction, 0.0, 0.0, 1.0);
	failed += check_shot(&solid, &application, origin, direction, 1,
	    10.0, 20.0, SMALL_FASTF);
    }

    OBJ[ID_EXTRUDE].ft_free(&solid);
    rt_i_destroy(rtip);
    if (failed)
	bu_log("EXTRUDE ray checks failed for radius %.17g and half chord %.17g\n",
	    radius, half_chord);
    return failed;
}


static int
check_limit_cases(void)
{
    point_t minimum, maximum;

    if (get_bounds(&minimum, &maximum, 1.0, 1.0, 0) ||
	!isfinite(minimum[X]) || !isfinite(minimum[Y]) ||
	!isfinite(maximum[X]) || !isfinite(maximum[Y]) ||
	maximum[X] - minimum[X] > 2.001 ||
	maximum[Y] - minimum[Y] > 1.001)
	return 1;

    if (get_bounds(&minimum, &maximum, 1.0, 1.0e150, 0) ||
	!isfinite(minimum[X]) || !isfinite(minimum[Y]) ||
	!isfinite(maximum[X]) || !isfinite(maximum[Y]) ||
	maximum[X] - minimum[X] > 1000.0 ||
	maximum[Y] - minimum[Y] > 1000.0)
	return 1;

    if (!get_bounds(&minimum, &maximum, 1.0, 0.5, 0))
	return 1;
    if (!get_bounds(&minimum, &maximum, 1.0, INFINITY, 0))
	return 1;
    if (get_bounds(&minimum, &maximum, 1.0e-8, 1.0, 0) ||
	!isfinite(minimum[X]) || !isfinite(minimum[Y]) ||
	!isfinite(maximum[X]) || !isfinite(maximum[Y]) ||
	maximum[X] - minimum[X] > 0.001 ||
	maximum[Y] - minimum[Y] > 0.001)
	return 1;
    return 0;
}


static int
get_full_circle_bounds(point_t *minimum, point_t *maximum,
	point2d_t *vertices, size_t vertex_count, const vect_t height)
{
    struct carc_seg circle = {0};
    void *segments[1] = {&circle};
    int reverse[1] = {0};
    struct rt_sketch_internal sketch = {0};
    struct rt_extrude_internal extrude = {0};
    struct rt_db_internal intern;
    const struct bn_tol tolerance = BN_TOL_INIT_TOL;

    circle.magic = CURVE_CARC_MAGIC;
    circle.start = 0;
    circle.end = 1;
    circle.radius = -1.0;
    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = vertex_count;
    sketch.verts = vertices;
    sketch.curve.count = 1;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    extrude.magic = RT_EXTRUDE_INTERNAL_MAGIC;
    VMOVE(extrude.h, height);
    VSET(extrude.u_vec, 1.0, 0.0, 0.0);
    VSET(extrude.v_vec, 0.0, 1.0, 0.0);
    extrude.skt = &sketch;
    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_type = ID_EXTRUDE;
    intern.idb_meth = &OBJ[ID_EXTRUDE];
    intern.idb_ptr = &extrude;

    return OBJ[ID_EXTRUDE].ft_bbox(&intern, minimum, maximum,
	&tolerance);
}


static int
check_oblique_full_circle(void)
{
    point2d_t vertices[2] = {{1.0, 0.0}, {0.0, 0.0}};
    vect_t height = {10.0, 0.0, 10.0};
    point_t minimum, maximum;

    if (get_full_circle_bounds(&minimum, &maximum, vertices, 2, height) ||
	!NEAR_EQUAL(minimum[X], -1.0, SMALL_FASTF) ||
	!NEAR_EQUAL(maximum[X], 11.0, SMALL_FASTF) ||
	!NEAR_EQUAL(minimum[Y], -1.0, SMALL_FASTF) ||
	!NEAR_EQUAL(maximum[Y], 1.0, SMALL_FASTF) ||
	!NEAR_EQUAL(minimum[Z], 0.0, SMALL_FASTF) ||
	!NEAR_EQUAL(maximum[Z], 10.0, SMALL_FASTF)) {
	bu_log("oblique full circle bounds are incorrect: (%g %g %g) .. (%g %g %g)\n",
	    V3ARGS(minimum), V3ARGS(maximum));
	return 1;
    }
    return 0;
}


static int
check_unused_vertex(void)
{
    point2d_t vertices[3] = {{1.0, 0.0}, {0.0, 0.0}, {1.0e9, 1.0e9}};
    vect_t height = {0.0, 0.0, 10.0};
    point_t minimum, maximum;

    if (get_full_circle_bounds(&minimum, &maximum, vertices, 3, height) ||
	!NEAR_EQUAL(minimum[X], -1.0, SMALL_FASTF) ||
	!NEAR_EQUAL(maximum[X], 1.0, SMALL_FASTF) ||
	!NEAR_EQUAL(minimum[Y], -1.0, SMALL_FASTF) ||
	!NEAR_EQUAL(maximum[Y], 1.0, SMALL_FASTF)) {
	bu_log("unused vertex expanded bounds: (%g %g %g) .. (%g %g %g)\n",
	    V3ARGS(minimum), V3ARGS(maximum));
	return 1;
    }
    return 0;
}


int
main(int argc, char **argv)
{
    (void)argc;
    bu_setprogname(argv[0]);
    return check_large_radius_bounds(0) || check_large_radius_bounds(1) ||
	check_oblique_full_circle() || check_unused_vertex() ||
	check_limit_cases() || check_ray_case(1.0e6, 1.0e3) ||
	check_ray_case(1.0e12, 1.0e6) || check_ray_case(1.0e14, 1.0e7) ||
	check_ray_case(1.0e150, 1.0e75);
}

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
