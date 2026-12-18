/*                   S K E T C H _ B E Z I E R . C P P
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

#include <cmath>
#include <cstring>

#include "bu/app.h"
#include "raytrace.h"
#include "rt/geom.h"
#include "rt/primitives/sketch.h"

#define MAX_PLOT_POINTS 1024
#define TEST_TOLERANCE 1.0e-10


static void
initialize_sketch(struct rt_sketch_internal *sketch, point2d_t *vertices,
	size_t vertex_count, void **segments, int *reverse,
	size_t segment_count)
{
    std::memset(sketch, 0, sizeof(*sketch));
    sketch->magic = RT_SKETCH_INTERNAL_MAGIC;
    VSET(sketch->u_vec, 1.0, 0.0, 0.0);
    VSET(sketch->v_vec, 0.0, 1.0, 0.0);
    sketch->verts = vertices;
    sketch->vert_count = vertex_count;
    sketch->curve.count = segment_count;
    sketch->curve.reverse = reverse;
    sketch->curve.segment = segments;
}


static void
initialize_internal(struct rt_db_internal *internal,
	struct rt_sketch_internal *sketch)
{
    RT_DB_INTERNAL_INIT(internal);
    internal->idb_type = ID_SKETCH;
    internal->idb_meth = &OBJ[ID_SKETCH];
    internal->idb_ptr = sketch;
}


static int
check_near(const char *description, fastf_t actual, fastf_t expected,
	fastf_t tolerance)
{
    if (NEAR_EQUAL(actual, expected, tolerance))
	return 0;
    bu_log("ERROR: %s is %.17g, expected %.17g\n", description, actual,
	expected);
    return 1;
}


static int
check_bounds_and_area(void)
{
    point2d_t vertices[3] = {{0.0, 0.0}, {1.0, 2.0}, {2.0, 0.0}};
    int bezier_controls[3] = {0, 1, 2};
    struct bezier_seg bezier = {CURVE_BEZIER_MAGIC, 2, bezier_controls};
    struct line_seg baseline = {CURVE_LSEG_MAGIC, 2, 0};
    void *segments[2] = {&bezier, &baseline};
    int reverse[2] = {0, 0};
    struct rt_sketch_internal sketch;
    struct rt_db_internal internal;
    fastf_t bounds[4];
    fastf_t area = 0.0;
    int failures = 0;

    initialize_sketch(&sketch, vertices, 3, segments, reverse, 2);
    initialize_internal(&internal, &sketch);
    rt_sketch_bounds(&sketch, bounds);
    internal.idb_meth->ft_surf_area(&area, &internal);
    failures += check_near("quadratic minimum x", bounds[0], 0.0,
	TEST_TOLERANCE);
    failures += check_near("quadratic maximum x", bounds[1], 2.0,
	TEST_TOLERANCE);
    failures += check_near("quadratic minimum y", bounds[2], 0.0,
	TEST_TOLERANCE);
    failures += check_near("quadratic maximum y", bounds[3], 1.0,
	TEST_TOLERANCE);
    failures += check_near("quadratic enclosed area", area, 4.0 / 3.0,
	TEST_TOLERANCE);
    bu_avs_free(&internal.idb_avs);
    return failures;
}


static void
elevate_bezier(point2d_t *controls, int *degree)
{
    point2d_t elevated[10];
    const int next_degree = *degree + 1;
    int control_index;

    V2MOVE(elevated[0], controls[0]);
    V2MOVE(elevated[next_degree], controls[*degree]);
    for (control_index = 1; control_index < next_degree;
	    control_index++) {
	const fastf_t fraction = (fastf_t)control_index / next_degree;
	elevated[control_index][X] = fraction *
	    controls[control_index - 1][X] +
	    (1.0 - fraction) * controls[control_index][X];
	elevated[control_index][Y] = fraction *
	    controls[control_index - 1][Y] +
	    (1.0 - fraction) * controls[control_index][Y];
    }
    for (control_index = 0; control_index <= next_degree;
	    control_index++)
	V2MOVE(controls[control_index], elevated[control_index]);
    *degree = next_degree;
}


static int
check_high_degree_area(void)
{
    point2d_t vertices[10] = {{0.0, 0.0}, {1.0, 2.0}, {2.0, 0.0}};
    int controls[10];
    struct bezier_seg bezier = {CURVE_BEZIER_MAGIC, 2, controls};
    struct line_seg baseline = {CURVE_LSEG_MAGIC, 9, 0};
    void *segments[2] = {&bezier, &baseline};
    int reverse[2] = {0, 0};
    struct rt_sketch_internal sketch;
    struct rt_db_internal internal;
    fastf_t area = 0.0;
    int degree = 2;
    int control_index;

    while (degree < 9)
	elevate_bezier(vertices, &degree);
    for (control_index = 0; control_index <= degree; control_index++)
	controls[control_index] = control_index;
    bezier.degree = degree;
    initialize_sketch(&sketch, vertices, 10, segments, reverse, 2);
    initialize_internal(&internal, &sketch);
    internal.idb_meth->ft_surf_area(&area, &internal);
    bu_avs_free(&internal.idb_avs);
    return check_near("degree-nine enclosed area", area, 4.0 / 3.0,
	TEST_TOLERANCE);
}


static int
check_circle_area(void)
{
    point2d_t vertices[2] = {{1.0, 0.0}, {0.0, 0.0}};
    struct carc_seg circle = {CURVE_CARC_MAGIC, 0, 1, -1.0, 0, 0, -1};
    void *segments[1] = {&circle};
    int reverse[1] = {0};
    struct rt_sketch_internal sketch;
    struct rt_db_internal internal;
    fastf_t area = 0.0;
    int failures = 0;

    initialize_sketch(&sketch, vertices, 2, segments, reverse, 1);
    initialize_internal(&internal, &sketch);
    internal.idb_meth->ft_surf_area(&area, &internal);
    failures += check_near("counterclockwise circle area", area, M_PI,
	TEST_TOLERANCE);
    circle.orientation = 1;
    reverse[0] = 1;
    internal.idb_meth->ft_surf_area(&area, &internal);
    failures += check_near("reversed clockwise circle area", area, M_PI,
	TEST_TOLERANCE);
    bu_avs_free(&internal.idb_avs);
    return failures;
}


static void
evaluate_span(const struct rt_sketch_bezier_span *span, fastf_t parameter,
    point2d_t point)
{
    point2d_t controls[8] = {{0.0, 0.0}};
    fastf_t weights[8] = {0.0};
    for (int index = 0; index <= span->degree; ++index) {
	weights[index] = span->weights ? span->weights[index] : 1.0;
	V2SCALE(controls[index], span->ctl_points[index], weights[index]);
    }
    for (int level = 1; level <= span->degree; ++level) {
	for (int index = 0; index <= span->degree - level; ++index) {
	    controls[index][X] = (1.0 - parameter) * controls[index][X] +
		parameter * controls[index + 1][X];
	    controls[index][Y] = (1.0 - parameter) * controls[index][Y] +
		parameter * controls[index + 1][Y];
	    weights[index] = (1.0 - parameter) * weights[index] +
		parameter * weights[index + 1];
	}
    }
    V2SCALE(point, controls[0], 1.0 / weights[0]);
}


static int
check_segment_mapping(void)
{
    const point2d_t center = {5.0, 2.0};
    const fastf_t radius = 2.0;
    point2d_t vertices[2] = {{7.0, 2.0}, {5.0, 2.0}};
    struct carc_seg circle = {CURVE_CARC_MAGIC, 0, 1, -1.0, 0, 0, -1};
    void *segments[1] = {&circle};
    int reverse[1] = {0};
    struct rt_sketch_internal sketch;
    struct rt_sketch_bezier_curve mapped = {0, NULL};
    int failures = 0;

    initialize_sketch(&sketch, vertices, 2, segments, reverse, 1);
    point2d_t recovered_center;
    fastf_t recovered_radius = 0.0;
    fastf_t recovered_start = 0.0;
    fastf_t recovered_sweep = 0.0;
    if (!rt_sketch_arc_parameters(recovered_center, &recovered_radius,
	    &recovered_start, &recovered_sweep, &sketch, &circle)) {
	bu_log("ERROR: full circle parameters were not recovered\n");
	return 1;
    }
    failures += check_near("mapped circle center x", recovered_center[X],
	center[X], TEST_TOLERANCE);
    failures += check_near("mapped circle center y", recovered_center[Y],
	center[Y], TEST_TOLERANCE);
    failures += check_near("mapped circle radius", recovered_radius, radius,
	TEST_TOLERANCE);
    failures += check_near("mapped circle start", recovered_start, 0.0,
	TEST_TOLERANCE);
    failures += check_near("mapped circle sweep", recovered_sweep, M_2PI,
	TEST_TOLERANCE);
    if (rt_sketch_segment_to_beziers(&mapped, &sketch, 0) ||
	mapped.count != 4) {
	bu_log("ERROR: full circle did not map to four Bezier spans\n");
	return 1;
    }
    for (size_t span_index = 0; span_index < mapped.count; ++span_index) {
	const struct rt_sketch_bezier_span *span = &mapped.spans[span_index];
	if (span->degree != 2 || !span->weights) {
	    failures++;
	    continue;
	}
	for (int sample_index = 0; sample_index <= 4; ++sample_index) {
	    point2d_t point;
	    vect2d_t offset;
	    evaluate_span(span, 0.25 * sample_index, point);
	    V2SUB2(offset, point, center);
	    failures += check_near("mapped arc radius", MAGNITUDE2(offset),
		radius, TEST_TOLERANCE);
	}
    }
    rt_sketch_bezier_curve_free(&mapped);
    return failures;
}


static int
check_nurb_circle(void)
{
    const fastf_t root_half = 0.7071067811865475244;
    point2d_t vertices[9] = {
	{1.0, 0.0}, {root_half, root_half}, {0.0, 1.0},
	{-root_half, root_half}, {-1.0, 0.0},
	{-root_half, -root_half}, {0.0, -1.0},
	{root_half, -root_half}, {1.0, 0.0}
    };
    int controls[9] = {0, 1, 2, 3, 4, 5, 6, 7, 8};
    fastf_t knots[12] = {
	0.0, 0.0, 0.0, 0.25, 0.25, 0.5,
	0.5, 0.75, 0.75, 1.0, 1.0, 1.0
    };
    fastf_t weights[9] = {
	1.0, root_half, 1.0, root_half, 1.0,
	root_half, 1.0, root_half, 1.0
    };
    struct nurb_seg nurb = {};
    void *segments[1] = {&nurb};
    int reverse[1] = {0};
    struct rt_sketch_internal sketch;
    struct rt_db_internal internal;
    fastf_t bounds[4];
    fastf_t area = 0.0;
    int failures = 0;

    nurb.magic = CURVE_NURB_MAGIC;
    nurb.order = 3;
    nurb.pt_type = RT_NURB_MAKE_PT_TYPE(3, 2, 1);
    nurb.k.k_size = 12;
    nurb.k.knots = knots;
    nurb.c_size = 9;
    nurb.ctl_points = controls;
    nurb.weights = weights;
    initialize_sketch(&sketch, vertices, 9, segments, reverse, 1);
    initialize_internal(&internal, &sketch);
    if (rt_check_curve(&sketch.curve, &sketch, 0))
	failures++;
    rt_sketch_bounds(&sketch, bounds);
    internal.idb_meth->ft_surf_area(&area, &internal);
    failures += check_near("NURBS circle minimum x", bounds[0], -1.0,
	TEST_TOLERANCE);
    failures += check_near("NURBS circle maximum x", bounds[1], 1.0,
	TEST_TOLERANCE);
    failures += check_near("NURBS circle minimum y", bounds[2], -1.0,
	TEST_TOLERANCE);
    failures += check_near("NURBS circle maximum y", bounds[3], 1.0,
	TEST_TOLERANCE);
    failures += check_near("NURBS circle area", area, M_PI,
	TEST_TOLERANCE);
    weights[1] = 0.0;
    if (!rt_check_curve(&sketch.curve, &sketch, 0))
	failures++;
    bu_avs_free(&internal.idb_avs);
    return failures;
}


static int
check_tessellation(void)
{
    point2d_t vertices[3] = {{0.0, 0.0}, {1.0, 2.0}, {2.0, 0.0}};
    int controls[3] = {0, 1, 2};
    struct bezier_seg bezier = {CURVE_BEZIER_MAGIC, 2, controls};
    void *segments[1] = {&bezier};
    int reverse[1] = {0};
    struct rt_sketch_internal sketch;
    struct rt_db_internal internal;
    struct bg_tess_tol tess_tol = BG_TESS_TOL_INIT_ZERO;
    struct bn_tol tolerance = BN_TOL_INIT_TOL;
    struct bu_list vhead;
    point2d_t plot_points[MAX_PLOT_POINTS];
    size_t point_count = 0;
    struct bv_vlist *vlist;
    int failures = 0;

    initialize_sketch(&sketch, vertices, 3, segments, reverse, 1);
    initialize_internal(&internal, &sketch);
    tess_tol.abs = 0.01;
    BU_LIST_INIT(&vhead);
    if (internal.idb_meth->ft_plot(&vhead, &internal, &tess_tol,
	    &tolerance, NULL))
	failures++;
    for (BU_LIST_FOR(vlist, bv_vlist, &vhead)) {
	for (size_t command_index = 0; command_index < vlist->nused;
		command_index++) {
	    if (vlist->cmd[command_index] != BV_VLIST_LINE_MOVE &&
		    vlist->cmd[command_index] != BV_VLIST_LINE_DRAW)
		continue;
	    if (point_count >= MAX_PLOT_POINTS) {
		failures++;
		continue;
	    }
	    V2MOVE(plot_points[point_count], vlist->pt[command_index]);
	    point_count++;
	}
    }
    if (point_count < 3) {
	bu_log("ERROR: Bezier tessellation produced only %zu points\n",
	    point_count);
	failures++;
    }
    for (size_t point_index = 0; point_index < point_count; point_index++) {
	const fastf_t parameter = 0.5 * plot_points[point_index][X];
	const fastf_t expected_y = 4.0 * parameter * (1.0 - parameter);
	failures += check_near("tessellation point on curve",
	    plot_points[point_index][Y], expected_y, TEST_TOLERANCE);
	if (point_index) {
	    const fastf_t midpoint_x = 0.5 *
		(plot_points[point_index - 1][X] +
		 plot_points[point_index][X]);
	    const fastf_t midpoint_y = 0.5 *
		(plot_points[point_index - 1][Y] +
		 plot_points[point_index][Y]);
	    const fastf_t midpoint_parameter = 0.5 * midpoint_x;
	    const fastf_t curve_y = 4.0 * midpoint_parameter *
		(1.0 - midpoint_parameter);
	    if (fabs(curve_y - midpoint_y) > tess_tol.abs) {
		bu_log("ERROR: tessellation chord exceeds absolute tolerance\n");
		failures++;
	    }
	}
    }
    BV_FREE_VLIST(&rt_vlfree, &vhead);
    bu_avs_free(&internal.idb_avs);
    return failures;
}


static int
check_validity(void)
{
    point2d_t vertices[2] = {{0.0, 0.0}, {1.0, 0.0}};
    int controls[2] = {0, 1};
    struct bezier_seg bezier = {CURVE_BEZIER_MAGIC, 1, controls};
    void *segments[1] = {&bezier};
    int reverse[1] = {0};
    struct rt_sketch_internal sketch;
    int failures = 0;

    initialize_sketch(&sketch, vertices, 2, segments, reverse, 1);
    if (rt_check_curve(&sketch.curve, &sketch, 0))
	failures++;
    bezier.degree = 0;
    if (!rt_check_curve(&sketch.curve, &sketch, 0))
	failures++;
    bezier.degree = -1;
    if (!rt_check_curve(&sketch.curve, &sketch, 0))
	failures++;
    bezier.degree = 1;
    bezier.ctl_points = NULL;
    if (!rt_check_curve(&sketch.curve, &sketch, 0))
	failures++;
    bezier.ctl_points = controls;
    controls[1] = 2;
    if (!rt_check_curve(&sketch.curve, &sketch, 0))
	failures++;
    controls[1] = 1;
    vertices[1][X] = INFINITY;
    if (!rt_check_curve(&sketch.curve, &sketch, 0))
	failures++;
    if (failures)
	bu_log("ERROR: Bezier validity checks failed\n");
    return failures;
}


int
main(int UNUSED(argc), const char **argv)
{
    int failures;

    bu_setprogname(argv[0]);
    failures = check_bounds_and_area();
    failures += check_high_degree_area();
    failures += check_circle_area();
    failures += check_segment_mapping();
    failures += check_nurb_circle();
    failures += check_tessellation();
    failures += check_validity();
    if (failures)
	bu_log("Sketch Bezier tests failed: %d errors\n", failures);
    return failures ? 1 : 0;
}
