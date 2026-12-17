/*                E X T R U D E _ B E Z I E R . C P P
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
#include <cstdio>
#include <cstring>

#include "bu/app.h"
#include "bu/datetime.h"
#include "brep.h"
#include "raytrace.h"
#include "rt/func.h"
#include "rt/geom.h"
#include "rt/primitives/sketch.h"
#include "wdb.h"

#define MAX_TEST_PARTITIONS 8
#define ROOT_TOLERANCE 1.0e-7
#define CIRCLE_CHORD_TOLERANCE 1.0e-3
#define CIRCLE_RADIAL_TOLERANCE 3.0e-4
#define CIRCLE_ROOT_ITERATIONS 64
#define BEZIER_BENCH_RAYS 1000000

struct test_partition {
    fastf_t in_distance;
    fastf_t out_distance;
    vect_t in_normal;
    vect_t out_normal;
};

struct shot_result {
    struct test_partition partitions[MAX_TEST_PARTITIONS];
    size_t count;
};

struct prepared_region {
    struct rt_i *rtip;
    struct resource resource;
    struct application application;
};


static int
capture_hit(struct application *application, struct partition *head,
	struct seg *UNUSED(segments))
{
    struct shot_result *result =
	(struct shot_result *)application->a_uptr;
    struct partition *partition;

    for (partition = head->pt_forw; partition != head;
	    partition = partition->pt_forw) {
	struct test_partition *captured;

	if (result->count >= MAX_TEST_PARTITIONS)
	    return 0;
	captured = &result->partitions[result->count++];
	captured->in_distance = partition->pt_inhit->hit_dist;
	captured->out_distance = partition->pt_outhit->hit_dist;
	RT_HIT_NORMAL(captured->in_normal, partition->pt_inhit,
	    partition->pt_inseg->seg_stp, NULL, partition->pt_inflip);
	RT_HIT_NORMAL(captured->out_normal, partition->pt_outhit,
	    partition->pt_outseg->seg_stp, NULL, partition->pt_outflip);
    }
    return 1;
}


static int
capture_miss(struct application *UNUSED(application))
{
    return 0;
}


static int
prepare_region(struct prepared_region *prepared, struct db_i *dbip,
	const char *name)
{
    std::memset(prepared, 0, sizeof(*prepared));
    prepared->rtip = rt_i_create(dbip);
    if (!prepared->rtip || rt_gettree(prepared->rtip, name))
	return -1;
    rt_prep_parallel(prepared->rtip, 1);
    rt_init_resource(&prepared->resource, 0, prepared->rtip);
    RT_APPLICATION_INIT(&prepared->application);
    prepared->application.a_rt_i = prepared->rtip;
    prepared->application.a_resource = &prepared->resource;
    prepared->application.a_hit = capture_hit;
    prepared->application.a_miss = capture_miss;
    return 0;
}


static void
free_region(struct prepared_region *prepared)
{
    if (prepared->rtip)
	rt_i_destroy(prepared->rtip);
    prepared->rtip = NULL;
}


static void
shoot_region(struct prepared_region *prepared, const point_t origin,
	const vect_t direction, struct shot_result *result)
{
    std::memset(result, 0, sizeof(*result));
    VMOVE(prepared->application.a_ray.r_pt, origin);
    VMOVE(prepared->application.a_ray.r_dir, direction);
    prepared->application.a_uptr = result;
    (void)rt_shootray(&prepared->application);
}


static int
make_region(struct rt_wdb *wdbp, const char *region_name,
	const char *solid_name)
{
    struct wmember members;

    BU_LIST_INIT(&members.l);
    if (!mk_addmember(solid_name, &members.l, NULL, WMOP_UNION))
	return -1;
    return mk_lcomb(wdbp, region_name, &members, 1, NULL, NULL,
	NULL, 0);
}


static int
write_extrude(struct rt_wdb *wdbp, const char *prefix,
	struct rt_sketch_internal *sketch, const point_t base,
	const vect_t height, const vect_t u_axis, const vect_t v_axis)
{
    char sketch_name[64];
    char solid_name[64];
    char region_name[64];

    snprintf(sketch_name, sizeof(sketch_name), "%s.sketch", prefix);
    snprintf(solid_name, sizeof(solid_name), "%s.s", prefix);
    snprintf(region_name, sizeof(region_name), "%s.r", prefix);
    if (mk_sketch(wdbp, sketch_name, sketch) ||
	mk_extrusion(wdbp, solid_name, sketch_name, base, height,
	    u_axis, v_axis, 0))
	return -1;
    return make_region(wdbp, region_name, solid_name);
}


static void
elevate_bezier(point2d_t *controls, int *degree)
{
    point2d_t elevated[10];
    int next_degree = *degree + 1;
    int control_index;

    V2MOVE(elevated[0], controls[0]);
    V2MOVE(elevated[next_degree], controls[*degree]);
    for (control_index = 1; control_index < next_degree;
	    control_index++) {
	fastf_t fraction = (fastf_t)control_index / next_degree;
	elevated[control_index][X] =
	    fraction * controls[control_index - 1][X] +
	    (1.0 - fraction) * controls[control_index][X];
	elevated[control_index][Y] =
	    fraction * controls[control_index - 1][Y] +
	    (1.0 - fraction) * controls[control_index][Y];
    }
    for (control_index = 0; control_index <= next_degree;
	    control_index++)
	V2MOVE(controls[control_index], elevated[control_index]);
    *degree = next_degree;
}


static int
make_parabola(struct rt_wdb *wdbp, const char *prefix,
	int requested_degree, fastf_t scale, const point_t base)
{
    point2d_t vertices[10] = {{0.0}};
    int control_indices[10] = {0};
    struct bezier_seg bezier = {};
    struct line_seg baseline = {};
    void *segments[2] = {&bezier, &baseline};
    int reverse[2] = {0, 0};
    struct rt_sketch_internal sketch = {};
    vect_t height;
    vect_t u_axis;
    vect_t v_axis;
    int degree = 2;
    int control_index;

    V2SET(vertices[0], -2.0, 0.0);
    V2SET(vertices[1], 0.0, 4.0);
    V2SET(vertices[2], 2.0, 0.0);
    while (degree < requested_degree)
	elevate_bezier(vertices, &degree);
    for (control_index = 0; control_index <= degree; control_index++)
	control_indices[control_index] = control_index;

    bezier.magic = CURVE_BEZIER_MAGIC;
    bezier.degree = degree;
    bezier.ctl_points = control_indices;
    baseline.magic = CURVE_LSEG_MAGIC;
    baseline.start = degree;
    baseline.end = 0;
    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = (size_t)degree + 1;
    sketch.verts = vertices;
    sketch.curve.count = 2;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    VSET(height, 0.0, 0.0, scale);
    VSET(u_axis, scale, 0.0, 0.0);
    VSET(v_axis, 0.0, scale, 0.0);
    return write_extrude(wdbp, prefix, &sketch, base, height,
	u_axis, v_axis);
}


static int
make_multi_root(struct rt_wdb *wdbp)
{
    point2d_t vertices[6] = {
	{0.0, -0.8}, {2.0, 1.4}, {4.0, -1.4},
	{6.0, 0.8}, {6.0, -2.0}, {0.0, -2.0}
    };
    int controls[4] = {0, 1, 2, 3};
    struct bezier_seg bezier = {};
    struct line_seg lines[3] = {};
    void *segments[4] = {&bezier, &lines[0], &lines[1], &lines[2]};
    int reverse[4] = {0, 0, 0, 0};
    struct rt_sketch_internal sketch = {};
    point_t base = VINIT_ZERO;
    vect_t height;
    vect_t u_axis;
    vect_t v_axis;
    struct rt_extrude_internal extrude = {};
    struct rt_db_internal internal;
    struct bn_tol tolerance = BN_TOL_INIT_TOL;
    ON_Brep *brep;
    int result;

    bezier.magic = CURVE_BEZIER_MAGIC;
    bezier.degree = 3;
    bezier.ctl_points = controls;
    lines[0].magic = CURVE_LSEG_MAGIC;
    lines[0].start = 3;
    lines[0].end = 4;
    lines[1].magic = CURVE_LSEG_MAGIC;
    lines[1].start = 4;
    lines[1].end = 5;
    lines[2].magic = CURVE_LSEG_MAGIC;
    lines[2].start = 5;
    lines[2].end = 0;
    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 6;
    sketch.verts = vertices;
    sketch.curve.count = 4;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    VSET(height, 0.0, 0.0, 1.0);
    VSET(u_axis, 1.0, 0.0, 0.0);
    VSET(v_axis, 0.0, 1.0, 0.0);
    result = write_extrude(wdbp, "multi", &sketch, base, height,
	u_axis, v_axis);
    if (result)
	return result;

    extrude.magic = RT_EXTRUDE_INTERNAL_MAGIC;
    VMOVE(extrude.V, base);
    VMOVE(extrude.h, height);
    VMOVE(extrude.u_vec, u_axis);
    VMOVE(extrude.v_vec, v_axis);
    extrude.skt = &sketch;
    RT_DB_INTERNAL_INIT(&internal);
    internal.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    internal.idb_minor_type = ID_EXTRUDE;
    internal.idb_ptr = &extrude;
    internal.idb_meth = &OBJ[ID_EXTRUDE];
    brep = ON_Brep::New();
    internal.idb_meth->ft_brep(&brep, &internal, &tolerance);
    if (!brep || !brep->IsValid() ||
	mk_brep(wdbp, "multi_brep.s", brep)) {
	delete brep;
	return -1;
    }
    delete brep;
    return make_region(wdbp, "multi_brep.r", "multi_brep.s");
}


static int
make_bezier_circle(struct rt_wdb *wdbp)
{
    const fastf_t kappa = 0.5522847498307933984;
    point2d_t vertices[12] = {
	{1.0, 0.0}, {1.0, kappa}, {kappa, 1.0},
	{0.0, 1.0}, {-kappa, 1.0}, {-1.0, kappa},
	{-1.0, 0.0}, {-1.0, -kappa}, {-kappa, -1.0},
	{0.0, -1.0}, {kappa, -1.0}, {1.0, -kappa}
    };
    int controls[4][4] = {
	{0, 1, 2, 3}, {3, 4, 5, 6},
	{6, 7, 8, 9}, {9, 10, 11, 0}
    };
    struct bezier_seg beziers[4] = {};
    void *segments[4];
    int reverse[4] = {0, 0, 0, 0};
    struct rt_sketch_internal sketch = {};
    point_t base = VINIT_ZERO;
    vect_t height;
    vect_t u_axis;
    vect_t v_axis;
    int segment_index;

    for (segment_index = 0; segment_index < 4; segment_index++) {
	beziers[segment_index].magic = CURVE_BEZIER_MAGIC;
	beziers[segment_index].degree = 3;
	beziers[segment_index].ctl_points = controls[segment_index];
	segments[segment_index] = &beziers[segment_index];
    }
    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 12;
    sketch.verts = vertices;
    sketch.curve.count = 4;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    VSET(height, 0.0, 0.0, 1.0);
    VSET(u_axis, 1.0, 0.0, 0.0);
    VSET(v_axis, 0.0, 1.0, 0.0);
    return write_extrude(wdbp, "bezier_circle", &sketch, base,
	height, u_axis, v_axis);
}


static int
make_arc_circle(struct rt_wdb *wdbp)
{
    point2d_t vertices[2] = {{1.0, 0.0}, {0.0, 0.0}};
    struct carc_seg circle = {};
    void *segments[1] = {&circle};
    int reverse[1] = {0};
    struct rt_sketch_internal sketch = {};
    point_t base = VINIT_ZERO;
    vect_t height;
    vect_t u_axis;
    vect_t v_axis;

    circle.magic = CURVE_CARC_MAGIC;
    circle.start = 0;
    circle.end = 1;
    circle.radius = -1.0;
    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 2;
    sketch.verts = vertices;
    sketch.curve.count = 1;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    VSET(height, 0.0, 0.0, 1.0);
    VSET(u_axis, 1.0, 0.0, 0.0);
    VSET(v_axis, 0.0, 1.0, 0.0);
    return write_extrude(wdbp, "arc_circle", &sketch, base,
	height, u_axis, v_axis);
}


static int
make_nurb_circle(struct rt_wdb *wdbp)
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
    struct rt_sketch_internal sketch = {};
    struct rt_sketch_bezier_curve mapped = {};
    point_t base = VINIT_ZERO;
    vect_t height;
    vect_t u_axis;
    vect_t v_axis;
    int failed = 0;

    nurb.magic = CURVE_NURB_MAGIC;
    nurb.order = 3;
    nurb.pt_type = RT_NURB_MAKE_PT_TYPE(3, 2, 1);
    nurb.k.k_size = 12;
    nurb.k.knots = knots;
    nurb.c_size = 9;
    nurb.ctl_points = controls;
    nurb.weights = weights;
    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 9;
    sketch.verts = vertices;
    sketch.curve.count = 1;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;

    if (rt_sketch_nurb_to_beziers(&mapped, &sketch, &nurb) ||
	mapped.count != 4) {
	bu_log("ERROR: rational circle did not map to four Bezier spans\n");
	failed = 1;
    }
    for (size_t span_index = 0; span_index < mapped.count; span_index++) {
	const struct rt_sketch_bezier_span *span =
	    &mapped.spans[span_index];
	if (span->degree != 2 || !span->weights ||
	    !NEAR_EQUAL(span->weights[0], 1.0, ROOT_TOLERANCE) ||
	    !NEAR_EQUAL(span->weights[1], root_half, ROOT_TOLERANCE) ||
	    !NEAR_EQUAL(span->weights[2], 1.0, ROOT_TOLERANCE)) {
	    bu_log("ERROR: rational circle span %zu has incorrect weights\n",
		span_index);
	    failed = 1;
	}
    }
    rt_sketch_bezier_curve_free(&mapped);
    knots[4] = 0.1;
    if (!rt_sketch_nurb_to_beziers(&mapped, &sketch, &nurb)) {
	bu_log("ERROR: decreasing NURBS knots were accepted\n");
	failed = 1;
	rt_sketch_bezier_curve_free(&mapped);
    }
    knots[4] = 0.25;
    weights[1] = 0.0;
    if (!rt_sketch_nurb_to_beziers(&mapped, &sketch, &nurb)) {
	bu_log("ERROR: zero NURBS weight was accepted\n");
	failed = 1;
	rt_sketch_bezier_curve_free(&mapped);
    }
    weights[1] = root_half;
    if (failed)
	return -1;

    VSET(height, 0.0, 0.0, 1.0);
    VSET(u_axis, 1.0, 0.0, 0.0);
    VSET(v_axis, 0.0, 1.0, 0.0);
    return write_extrude(wdbp, "nurb_circle", &sketch, base,
	height, u_axis, v_axis);
}


static int
make_tgc_circle(struct rt_wdb *wdbp)
{
    point_t base = VINIT_ZERO;
    vect_t height;
    vect_t a;
    vect_t b;

    VSET(height, 0.0, 0.0, 1.0);
    VSET(a, 1.0, 0.0, 0.0);
    VSET(b, 0.0, 1.0, 0.0);
    if (mk_tgc(wdbp, "tgc_circle.s", base, height, a, b, a, b))
	return -1;
    return make_region(wdbp, "tgc_circle.r", "tgc_circle.s");
}


static int
check_distance(const char *label, fastf_t actual, fastf_t expected,
	fastf_t tolerance)
{
    if (fabs(actual - expected) <= tolerance)
	return 0;
    bu_log("ERROR: %s distance %.17g, expected %.17g (tol %.3g)\n",
	label, actual, expected, tolerance);
    return 1;
}


static int
check_parabola(struct db_i *dbip, const char *region_name,
	fastf_t scale, const point_t translation)
{
    struct prepared_region prepared;
    const fastf_t ordinates[] = {0.25, 1.0, 1.75, 1.999};
    size_t ordinate_index;
    int failures = 0;

    if (prepare_region(&prepared, dbip, region_name))
	return 1;
    for (ordinate_index = 0;
	    ordinate_index < sizeof(ordinates) / sizeof(ordinates[0]);
	    ordinate_index++) {
	fastf_t ordinate = ordinates[ordinate_index];
	fastf_t root = sqrt(4.0 - 2.0 * ordinate);
	fastf_t tolerance = FMAX(ROOT_TOLERANCE * scale, RT_LEN_TOL);
	point_t origin;
	vect_t direction;
	struct shot_result result;

	VSET(origin, translation[X] - 3.0 * scale,
	    translation[Y] + ordinate * scale,
	    translation[Z] + 0.5 * scale);
	VSET(direction, 1.0, 0.0, 0.0);
	shoot_region(&prepared, origin, direction, &result);
	if (result.count != 1) {
	    bu_log("ERROR: %s y=%g produced %zu partitions, expected 1\n",
		region_name, ordinate, result.count);
	    failures++;
	    continue;
	}
	failures += check_distance(region_name,
	    result.partitions[0].in_distance,
	    (3.0 - root) * scale, tolerance);
	failures += check_distance(region_name,
	    result.partitions[0].out_distance,
	    (3.0 + root) * scale, tolerance);
	if (result.partitions[0].in_normal[X] >= 0.0 ||
		result.partitions[0].out_normal[X] <= 0.0) {
	    bu_log("ERROR: %s y=%g returned incorrect wall normals\n",
		region_name, ordinate);
	    failures++;
	}
    }
    {
	point_t origin;
	vect_t direction;
	struct shot_result result;

	VSET(origin, translation[X] - 3.0 * scale,
	    translation[Y] + 2.0 * scale,
	    translation[Z] + 0.5 * scale);
	VSET(direction, 1.0, 0.0, 0.0);
	shoot_region(&prepared, origin, direction, &result);
	if (result.count) {
	    bu_log("ERROR: %s tangent ray produced %zu partitions\n",
		region_name, result.count);
	    failures++;
	}
    }
    free_region(&prepared);
    return failures;
}


static int
check_multi_root(struct db_i *dbip)
{
    const fastf_t expected[2][2] = {{2.2, 4.0}, {5.8, 7.0}};
    struct prepared_region prepared;
    struct shot_result result;
    point_t origin;
    vect_t direction;
    size_t partition_index;
    int failures = 0;

    if (prepare_region(&prepared, dbip, "multi.r"))
	return 1;
    VSET(origin, -1.0, 0.0, 0.5);
    VSET(direction, 1.0, 0.0, 0.0);
    shoot_region(&prepared, origin, direction, &result);
    if (result.count != 2) {
	bu_log("ERROR: multi-root cubic produced %zu partitions, expected 2\n",
	    result.count);
	failures++;
    }
    for (partition_index = 0;
	    partition_index < result.count && partition_index < 2;
	    partition_index++) {
	failures += check_distance("multi-root entry",
	    result.partitions[partition_index].in_distance,
	    expected[partition_index][0], ROOT_TOLERANCE);
	failures += check_distance("multi-root exit",
	    result.partitions[partition_index].out_distance,
	    expected[partition_index][1], ROOT_TOLERANCE);
    }
    free_region(&prepared);
    return failures;
}


static fastf_t
cubic_value(fastf_t first, fastf_t second, fastf_t third,
	fastf_t fourth, fastf_t parameter)
{
    fastf_t complement = 1.0 - parameter;

    return complement * complement * complement * first +
	3.0 * complement * complement * parameter * second +
	3.0 * complement * parameter * parameter * third +
	parameter * parameter * parameter * fourth;
}


static fastf_t
cubic_circle_x(fastf_t ordinate)
{
    const fastf_t kappa = 0.5522847498307933984;
    fastf_t lower = 0.0;
    fastf_t upper = 1.0;
    int iteration;

    for (iteration = 0; iteration < CIRCLE_ROOT_ITERATIONS; iteration++) {
	fastf_t parameter = 0.5 * (lower + upper);
	fastf_t value = cubic_value(0.0, kappa, 1.0, 1.0,
	    parameter);

	if (value < ordinate)
	    lower = parameter;
	else
	    upper = parameter;
    }
    return cubic_value(1.0, 1.0, kappa, 0.0,
	0.5 * (lower + upper));
}


static int
check_circle_agreement(struct db_i *dbip)
{
    const char *names[4] = {
	"bezier_circle.r", "nurb_circle.r", "arc_circle.r",
	"tgc_circle.r"
    };
    const fastf_t ordinates[] = {0.0, 0.25, 0.5, 0.75, 0.99};
    struct prepared_region prepared[4];
    size_t object_index;
    size_t ordinate_index;
    int failures = 0;

    for (object_index = 0; object_index < 4; object_index++) {
	if (prepare_region(&prepared[object_index], dbip,
		names[object_index]))
	    return 1;
    }
    for (ordinate_index = 0;
	    ordinate_index < sizeof(ordinates) / sizeof(ordinates[0]);
	    ordinate_index++) {
	struct shot_result result[4];
	fastf_t bezier_x = cubic_circle_x(ordinates[ordinate_index]);
	fastf_t circle_x = sqrt(1.0 -
	    ordinates[ordinate_index] * ordinates[ordinate_index]);
	point_t origin;
	vect_t direction;

	VSET(origin, -2.0, ordinates[ordinate_index], 0.5);
	VSET(direction, 1.0, 0.0, 0.0);
	for (object_index = 0; object_index < 4; object_index++)
	    shoot_region(&prepared[object_index], origin, direction,
		&result[object_index]);
	for (object_index = 0; object_index < 4; object_index++) {
	    if (result[object_index].count != 1) {
		bu_log("ERROR: %s y=%g produced %zu partitions\n",
		    names[object_index], ordinates[ordinate_index],
		    result[object_index].count);
		failures++;
	    }
	}
	if (result[0].count == 1 && result[1].count == 1 &&
		result[2].count == 1 && result[3].count == 1) {
	    fastf_t measured_x = result[0].partitions[0].out_distance - 2.0;
	    fastf_t measured_radius = sqrt(measured_x * measured_x +
		ordinates[ordinate_index] * ordinates[ordinate_index]);

	    failures += check_distance("Bezier cubic circle entry",
		result[0].partitions[0].in_distance, 2.0 - bezier_x,
		ROOT_TOLERANCE);
	    failures += check_distance("Bezier cubic circle exit",
		result[0].partitions[0].out_distance, 2.0 + bezier_x,
		ROOT_TOLERANCE);
	    failures += check_distance("Bezier cubic radial error",
		measured_radius, 1.0, CIRCLE_RADIAL_TOLERANCE);
	    failures += check_distance("Bezier/arc circle entry",
		result[0].partitions[0].in_distance,
		result[2].partitions[0].in_distance,
		CIRCLE_CHORD_TOLERANCE);
	    failures += check_distance("Bezier/TGC circle exit",
		result[0].partitions[0].out_distance,
		result[3].partitions[0].out_distance,
		CIRCLE_CHORD_TOLERANCE);
	    failures += check_distance("NURBS circle entry",
		result[1].partitions[0].in_distance, 2.0 - circle_x,
		ROOT_TOLERANCE);
	    failures += check_distance("NURBS circle exit",
		result[1].partitions[0].out_distance, 2.0 + circle_x,
		ROOT_TOLERANCE);
	    failures += check_distance("NURBS circle normal x",
		result[1].partitions[0].out_normal[X], circle_x,
		ROOT_TOLERANCE);
	    failures += check_distance("NURBS circle normal y",
		result[1].partitions[0].out_normal[Y],
		ordinates[ordinate_index], ROOT_TOLERANCE);
	    failures += check_distance("NURBS/arc circle entry",
		result[1].partitions[0].in_distance,
		result[2].partitions[0].in_distance, ROOT_TOLERANCE);
	    failures += check_distance("NURBS/TGC circle exit",
		result[1].partitions[0].out_distance,
		result[3].partitions[0].out_distance, ROOT_TOLERANCE);
	}
    }
    for (object_index = 0; object_index < 4; object_index++)
	free_region(&prepared[object_index]);
    return failures;
}


static int
benchmark_hit(struct application *application,
	struct partition *UNUSED(head), struct seg *UNUSED(segments))
{
    size_t *hits = (size_t *)application->a_uptr;

    (*hits)++;
    return 1;
}


static void
set_benchmark_ray(struct application *application, size_t ray_index,
	int circle, int broad)
{
    const size_t pattern_size = 1000;
    fastf_t fraction = ((fastf_t)(ray_index % pattern_size) + 0.5) /
	pattern_size;
    fastf_t ordinate;
    fastf_t origin_x;

    if (circle) {
	origin_x = -2.0;
	ordinate = broad ? 1.5 : 1.8 * (fraction - 0.5);
    } else {
	origin_x = -1.0;
	ordinate = broad ? 2.5 : 1.4 * (fraction - 0.5);
    }
    VSET(application->a_ray.r_pt, origin_x, ordinate, 0.5);
    VSET(application->a_ray.r_dir, 1.0, 0.0, 0.0);
}


static double
run_benchmark_rays(struct application *application, int circle, int broad,
	size_t *hits)
{
    const size_t warmup_rays = 1000;
    int64_t start;
    size_t ray_index;

    *hits = 0;
    application->a_uptr = hits;
    for (ray_index = 0; ray_index < warmup_rays; ray_index++) {
	set_benchmark_ray(application, ray_index, circle, broad);
	(void)rt_shootray(application);
    }
    *hits = 0;
    start = bu_gettime();
    for (ray_index = 0; ray_index < BEZIER_BENCH_RAYS; ray_index++) {
	set_benchmark_ray(application, ray_index, circle, broad);
	(void)rt_shootray(application);
    }
    return (double)(bu_gettime() - start) / 1.0e6;
}


static double
run_crofton_rays(struct rt_i *rtip, int *crossings)
{
    struct rt_crofton_params params = {};
    double volume;
    int64_t start;

    params.n_rays = BEZIER_BENCH_RAYS;
    start = bu_gettime();
    *crossings = rt_crofton_shoot(NULL, &volume, NULL, NULL, NULL, NULL,
	NULL, rtip, &params, NULL, NULL);
    return (double)(bu_gettime() - start) / 1.0e6;
}


static int
benchmark_object(struct db_i *dbip, const char *name, const char *label,
	int circle)
{
    struct rt_i *rtip = rt_i_create(dbip);
    struct resource resource = RT_RESOURCE_INIT_ZERO;
    struct application application;
    int64_t start;
    double prep_seconds;
    double local_seconds;
    double broad_seconds;
    double crofton_seconds;
    size_t local_hits;
    size_t broad_hits;
    int crofton_crossings;

    if (!rtip || rt_gettree(rtip, name)) {
	if (rtip)
	    rt_i_destroy(rtip);
	return -1;
    }
    start = bu_gettime();
    rt_prep_parallel(rtip, 1);
    prep_seconds = (double)(bu_gettime() - start) / 1.0e6;
    rt_init_resource(&resource, 0, rtip);
    RT_APPLICATION_INIT(&application);
    application.a_rt_i = rtip;
    application.a_resource = &resource;
    application.a_hit = benchmark_hit;
    application.a_miss = capture_miss;
    local_seconds = run_benchmark_rays(&application, circle, 0,
	&local_hits);
    broad_seconds = run_benchmark_rays(&application, circle, 1,
	&broad_hits);
    crofton_seconds = run_crofton_rays(rtip, &crofton_crossings);
    if (crofton_crossings < 0) {
	rt_i_destroy(rtip);
	return -1;
    }
    printf("%-18s prep %8.5fs  local %10.0f rays/s (%zu hits)"
	"  broad %10.0f rays/s (%zu hits)"
	"  Crofton %10.0f rays/s (%d crossings)\n",
	label, prep_seconds, BEZIER_BENCH_RAYS / local_seconds,
	local_hits, BEZIER_BENCH_RAYS / broad_seconds, broad_hits,
	BEZIER_BENCH_RAYS / crofton_seconds, crofton_crossings);
    rt_i_destroy(rtip);
    return 0;
}


static void
compare_brep_samples(struct db_i *dbip)
{
    struct prepared_region extrude;
    struct prepared_region brep;
    size_t mismatches = 0;
    size_t sample_index;

    if (prepare_region(&extrude, dbip, "multi.r") ||
	prepare_region(&brep, dbip, "multi_brep.r")) {
	bu_log("Unable to prepare the informational BRep comparison\n");
	return;
    }
    for (sample_index = 0; sample_index <= 100; sample_index++) {
	fastf_t ordinate = -0.7 + 1.4 * sample_index / 100.0;
	point_t origin;
	vect_t direction;
	struct shot_result extrude_result;
	struct shot_result brep_result;
	size_t partition_index;

	VSET(origin, -1.0, ordinate, 0.5);
	VSET(direction, 1.0, 0.0, 0.0);
	shoot_region(&extrude, origin, direction, &extrude_result);
	shoot_region(&brep, origin, direction, &brep_result);
	if (extrude_result.count != brep_result.count) {
	    mismatches++;
	    continue;
	}
	for (partition_index = 0;
		partition_index < extrude_result.count; partition_index++) {
	    if (fabs(extrude_result.partitions[partition_index].in_distance -
		    brep_result.partitions[partition_index].in_distance) >
		    ROOT_TOLERANCE ||
		fabs(extrude_result.partitions[partition_index].out_distance -
		    brep_result.partitions[partition_index].out_distance) >
		    ROOT_TOLERANCE) {
		mismatches++;
		break;
	    }
	}
    }
    printf("BRep comparison: %zu of 101 sampled shotlines differed; "
	"BRep is informational, not the correctness oracle.\n", mismatches);
    free_region(&extrude);
    free_region(&brep);
}


static int
run_benchmarks(struct db_i *dbip)
{
    int failures = 0;

    printf("Each workload shoots %d deterministic rays.\n",
	BEZIER_BENCH_RAYS);
    printf("\nCircle profile:\n");
    failures += benchmark_object(dbip, "bezier_circle.r",
	"Bezier EXTRUDE", 1) != 0;
    failures += benchmark_object(dbip, "nurb_circle.r",
	"NURBS EXTRUDE", 1) != 0;
    failures += benchmark_object(dbip, "arc_circle.r",
	"Circle EXTRUDE", 1) != 0;
    failures += benchmark_object(dbip, "tgc_circle.r", "TGC cylinder",
	1) != 0;
    printf("\nGeneral cubic profile:\n");
    failures += benchmark_object(dbip, "multi.r", "Bezier EXTRUDE",
	0) != 0;
    failures += benchmark_object(dbip, "multi_brep.r", "NURBS BRep",
	0) != 0;
    compare_brep_samples(dbip);
    return failures;
}


int
main(int argc, char **argv)
{
    point_t origin = VINIT_ZERO;
    point_t translated;
    struct db_i *dbip;
    struct rt_wdb *wdbp;
    int failures = 0;

    bu_setprogname(argv[0]);
    dbip = db_create_inmem();
    if (!dbip)
	return 1;
    wdbp = wdb_dbopen(dbip, RT_WDB_TYPE_DB_INMEM);
    if (!wdbp) {
	db_close(dbip);
	return 1;
    }
    VSET(translated, 1.0e12, -1.0e12, 1.0e6);
    if (make_parabola(wdbp, "parabola2", 2, 1.0, origin) ||
	make_parabola(wdbp, "parabola9", 9, 1.0, origin) ||
	make_parabola(wdbp, "parabola_large", 3, 1.0e6, translated) ||
	make_multi_root(wdbp) || make_bezier_circle(wdbp) ||
	make_nurb_circle(wdbp) ||
	make_arc_circle(wdbp) || make_tgc_circle(wdbp)) {
	wdb_close(wdbp);
	return 1;
    }

    failures += check_parabola(dbip, "parabola2.r", 1.0, origin);
    failures += check_parabola(dbip, "parabola9.r", 1.0, origin);
    failures += check_parabola(dbip, "parabola_large.r", 1.0e6,
	translated);
    failures += check_multi_root(dbip);
    failures += check_circle_agreement(dbip);
    if (argc > 1 && BU_STR_EQUAL(argv[1], "--benchmark"))
	failures += run_benchmarks(dbip);
    wdb_close(wdbp);
    if (failures)
	bu_log("EXTRUDE Bezier tests failed: %d errors\n", failures);
    return failures ? 1 : 0;
}

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
