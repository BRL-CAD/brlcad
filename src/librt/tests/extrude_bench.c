/*                  E X T R U D E _ B E N C H . C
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

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bu/app.h"
#include "bu/datetime.h"
#include "raytrace.h"
#include "rt/geom.h"
#include "wdb.h"

#define BENCH_RAYS 1000000
#define MARCH_WORK 50000
#define MIN_MARCH_RAYS 100
#define BEZIER_REGION "bezier.r"
#define EXTRUDE_REGION "extrude.r"
#define INTERSECT_REGION "intersect.r"
#define SUBTRACT_REGION "subtract.r"

struct bench_result {
    double prep_seconds;
    double local_seconds;
    double broad_seconds;
    size_t local_hits;
    size_t broad_hits;
    point_t minimum;
    point_t maximum;
};


static int
bench_hit(struct application *ap, struct partition *UNUSED(partitions),
	struct seg *UNUSED(segments))
{
    size_t *hits = (size_t *)ap->a_uptr;

    (*hits)++;
    return 1;
}


static int
bench_miss(struct application *UNUSED(ap))
{
    return 0;
}


static int
make_sketch_extrude(struct rt_wdb *wdbp, fastf_t radius,
	fastf_t half_chord, fastf_t height)
{
    point2d_t vertices[2] = {{0.0, 0.0}, {0.0, 0.0}};
    struct carc_seg arc = {0};
    struct line_seg chord = {0};
    void *segments[2] = {NULL, NULL};
    int reverse[2] = {0, 0};
    struct rt_sketch_internal sketch = {0};
    struct wmember members;
    point_t base = VINIT_ZERO;
    vect_t h, u, v;

    V2SET(vertices[0], -half_chord, 0.0);
    V2SET(vertices[1], half_chord, 0.0);
    arc.magic = CURVE_CARC_MAGIC;
    arc.start = 0;
    arc.end = 1;
    arc.radius = radius;
    arc.center_is_left = 1;
    chord.magic = CURVE_LSEG_MAGIC;
    chord.start = 1;
    chord.end = 0;
    segments[0] = &arc;
    segments[1] = &chord;

    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 2;
    sketch.verts = vertices;
    sketch.curve.count = 2;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    VSET(h, 0.0, 0.0, height);
    VSET(u, 1.0, 0.0, 0.0);
    VSET(v, 0.0, 1.0, 0.0);

    if (mk_sketch(wdbp, "cap.sketch", &sketch) ||
	mk_extrusion(wdbp, "extrude.s", "cap.sketch", base, h, u, v, 0))
	return -1;
    BU_LIST_INIT(&members.l);
    if (!mk_addmember("extrude.s", &members.l, NULL, WMOP_UNION))
	return -1;
    return mk_lcomb(wdbp, EXTRUDE_REGION, &members, 1, NULL, NULL,
	NULL, 0);
}


static int
make_bezier_extrude(struct rt_wdb *wdbp, fastf_t radius,
	fastf_t half_chord, fastf_t height, fastf_t center_distance)
{
    point2d_t vertices[4] = {{0.0}};
    int control_points[4] = {0, 1, 2, 3};
    struct bezier_seg bezier = {0};
    struct line_seg chord = {0};
    void *segments[2] = {&bezier, &chord};
    int reverse[2] = {0, 0};
    struct rt_sketch_internal sketch = {0};
    struct wmember members;
    point_t base = VINIT_ZERO;
    vect_t h, u, v;
    fastf_t half_angle = asin(half_chord / radius);
    fastf_t tangent_length = 4.0 * radius * tan(0.5 * half_angle) / 3.0;
    fastf_t tangent_x = center_distance / radius;
    fastf_t tangent_y = half_chord / radius;

    V2SET(vertices[0], -half_chord, 0.0);
    V2SET(vertices[1], -half_chord + tangent_length * tangent_x,
	-tangent_length * tangent_y);
    V2SET(vertices[2], half_chord - tangent_length * tangent_x,
	-tangent_length * tangent_y);
    V2SET(vertices[3], half_chord, 0.0);
    bezier.magic = CURVE_BEZIER_MAGIC;
    bezier.degree = 3;
    bezier.ctl_points = control_points;
    chord.magic = CURVE_LSEG_MAGIC;
    chord.start = 3;
    chord.end = 0;
    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 4;
    sketch.verts = vertices;
    sketch.curve.count = 2;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    VSET(h, 0.0, 0.0, height);
    VSET(u, 1.0, 0.0, 0.0);
    VSET(v, 0.0, 1.0, 0.0);

    if (mk_sketch(wdbp, "bezier_cap.sketch", &sketch) ||
	mk_extrusion(wdbp, "bezier_cap.s", "bezier_cap.sketch", base,
	    h, u, v, 0))
	return -1;
    BU_LIST_INIT(&members.l);
    if (!mk_addmember("bezier_cap.s", &members.l, NULL, WMOP_UNION))
	return -1;
    return mk_lcomb(wdbp, BEZIER_REGION, &members, 1, NULL, NULL,
	NULL, 0);
}


static int
make_tgc_recipes(struct rt_wdb *wdbp, fastf_t radius,
	fastf_t half_chord, fastf_t height, fastf_t center_distance,
	fastf_t sagitta)
{
    struct wmember members;
    point_t base, minimum, maximum;
    vect_t h, a, b;

    VSET(base, 0.0, center_distance, 0.0);
    VSET(h, 0.0, 0.0, height);
    VSET(a, radius, 0.0, 0.0);
    VSET(b, 0.0, radius, 0.0);
    if (mk_tgc(wdbp, "cylinder.s", base, h, a, b, a, b))
	return -1;

    VSET(minimum, -half_chord, -sagitta, 0.0);
    VSET(maximum, half_chord, 0.0, height);
    if (mk_rpp(wdbp, "intersect_box.s", minimum, maximum))
	return -1;
    BU_LIST_INIT(&members.l);
    if (!mk_addmember("cylinder.s", &members.l, NULL, WMOP_UNION) ||
	!mk_addmember("intersect_box.s", &members.l, NULL, WMOP_INTERSECT))
	return -1;
    if (mk_lcomb(wdbp, INTERSECT_REGION, &members, 1, NULL, NULL,
	NULL, 0))
	return -1;

    VSET(minimum, -radius, 0.0, -height);
    VSET(maximum, radius, center_distance + radius, 2.0 * height);
    if (mk_rpp(wdbp, "subtract_box.s", minimum, maximum))
	return -1;
    BU_LIST_INIT(&members.l);
    if (!mk_addmember("cylinder.s", &members.l, NULL, WMOP_UNION) ||
	!mk_addmember("subtract_box.s", &members.l, NULL, WMOP_SUBTRACT))
	return -1;
    if (mk_lcomb(wdbp, "subtract.c", &members, 0, NULL, NULL,
	NULL, 0))
	return -1;
    BU_LIST_INIT(&members.l);
    if (!mk_addmember("subtract.c", &members.l, NULL, WMOP_UNION))
	return -1;
    return mk_lcomb(wdbp, SUBTRACT_REGION, &members, 1, NULL, NULL,
	NULL, 0);
}


/* Rotate many slivers around a ring so the oversized subtractive recipe
 * overlaps every peer while the finite EXTRUDE bounds remain disjoint. */
static int
make_march_region(struct rt_wdb *wdbp, const char *name,
	const char *member, size_t count, fastf_t spacing)
{
    struct wmember members;
    fastf_t ring_radius = spacing * count / (2.0 * M_PI);
    size_t i;

    BU_LIST_INIT(&members.l);
    for (i = 0; i < count; ++i) {
	fastf_t angle = 2.0 * M_PI * i / count;
	fastf_t rotation = angle + 0.5 * M_PI;
	mat_t matrix;

	MAT_IDN(matrix);
	matrix[0] = cos(rotation);
	matrix[1] = -sin(rotation);
	matrix[4] = sin(rotation);
	matrix[5] = cos(rotation);
	matrix[MDX] = ring_radius * cos(angle);
	matrix[MDY] = ring_radius * sin(angle);
	if (!mk_addmember(member, &members.l, matrix, WMOP_UNION))
	    return -1;
    }
    return mk_lcomb(wdbp, name, &members, 1, NULL, NULL, NULL, 0);
}


static void
set_local_ray(struct application *ap, size_t index, fastf_t half_chord,
	fastf_t height)
{
    const size_t samples = 1000;
    fastf_t fraction = ((fastf_t)(index % samples) + 0.5) / samples;

    VSET(ap->a_ray.r_pt, 1.8 * half_chord * (fraction - 0.5),
	-1.0, 0.5 * height);
    VSET(ap->a_ray.r_dir, 0.0, 1.0, 0.0);
}


static void
set_broad_ray(struct application *ap, size_t index, fastf_t radius,
	fastf_t center_distance)
{
    const size_t side = 1000;
    size_t x_index = index % side;
    size_t y_index = (index / side) % side;
    fastf_t x_fraction = ((fastf_t)x_index + 0.5) / side;
    fastf_t y_fraction = ((fastf_t)y_index + 0.5) / side;

    VSET(ap->a_ray.r_pt, radius * (2.0 * x_fraction - 1.0),
	center_distance + radius * (2.0 * y_fraction - 1.0), -1.0);
    VSET(ap->a_ray.r_dir, 0.0, 0.0, 1.0);
}


static double
run_rays(struct application *ap, fastf_t radius, fastf_t half_chord,
	fastf_t height, fastf_t center_distance, int broad, size_t *hits)
{
    int64_t start;
    size_t i;

    *hits = 0;
    ap->a_uptr = hits;
    for (i = 0; i < 1000; ++i) {
	if (broad)
	    set_broad_ray(ap, i, radius, center_distance);
	else
	    set_local_ray(ap, i, half_chord, height);
	(void)rt_shootray(ap);
    }

    *hits = 0;
    start = bu_gettime();
    for (i = 0; i < BENCH_RAYS; ++i) {
	if (broad)
	    set_broad_ray(ap, i, radius, center_distance);
	else
	    set_local_ray(ap, i, half_chord, height);
	(void)rt_shootray(ap);
    }
    return (double)(bu_gettime() - start) / 1.0e6;
}


static void
set_march_ray(struct application *ap, size_t index, size_t count,
	fastf_t spacing, fastf_t height)
{
    fastf_t angle = 2.0 * M_PI * (index % count) / count;
    fastf_t ring_radius = spacing * count / (2.0 * M_PI);

    VSET(ap->a_ray.r_pt,
	(ring_radius + 1.0) * cos(angle),
	(ring_radius + 1.0) * sin(angle), 0.5 * height);
    VSET(ap->a_ray.r_dir, -cos(angle), -sin(angle), 0.0);
}


static double
run_march_rays(struct application *ap, size_t count, fastf_t spacing,
	fastf_t height, size_t ray_count, size_t *hits)
{
    int64_t start;
    size_t i;

    *hits = 0;
    ap->a_uptr = hits;
    for (i = 0; i < ray_count && i < 100; ++i) {
	set_march_ray(ap, i, count, spacing, height);
	(void)rt_shootray(ap);
    }

    *hits = 0;
    start = bu_gettime();
    for (i = 0; i < ray_count; ++i) {
	set_march_ray(ap, i, count, spacing, height);
	(void)rt_shootray(ap);
    }
    return (double)(bu_gettime() - start) / 1.0e6;
}


static int
benchmark_march_region(struct db_i *dbip, const char *region,
	size_t count, fastf_t spacing, fastf_t height,
	size_t ray_count, double *prep_seconds, double *run_seconds,
	size_t *hits)
{
    struct rt_i *rtip = rt_i_create(dbip);
    struct resource resource = RT_RESOURCE_INIT_ZERO;
    struct application application;
    int64_t start;

    if (!rtip || rt_gettree(rtip, region)) {
	if (rtip)
	    rt_i_destroy(rtip);
	return -1;
    }
    start = bu_gettime();
    rt_prep_parallel(rtip, 1);
    *prep_seconds = (double)(bu_gettime() - start) / 1.0e6;
    rt_init_resource(&resource, 0, rtip);
    RT_APPLICATION_INIT(&application);
    application.a_rt_i = rtip;
    application.a_resource = &resource;
    application.a_hit = bench_hit;
    application.a_miss = bench_miss;
    *run_seconds = run_march_rays(&application, count, spacing, height,
	ray_count, hits);
    rt_i_destroy(rtip);
    return 0;
}


static int
benchmark_region(struct db_i *dbip, const char *region, fastf_t radius,
	fastf_t half_chord, fastf_t height, fastf_t center_distance,
	struct bench_result *result)
{
    struct rt_i *rtip = rt_i_create(dbip);
    struct resource resource = RT_RESOURCE_INIT_ZERO;
    struct application application;
    int64_t start;

    if (!rtip || rt_gettree(rtip, region)) {
	if (rtip)
	    rt_i_destroy(rtip);
	return -1;
    }
    start = bu_gettime();
    rt_prep_parallel(rtip, 1);
    result->prep_seconds = (double)(bu_gettime() - start) / 1.0e6;
    VMOVE(result->minimum, rtip->mdl_min);
    VMOVE(result->maximum, rtip->mdl_max);

    rt_init_resource(&resource, 0, rtip);
    RT_APPLICATION_INIT(&application);
    application.a_rt_i = rtip;
    application.a_resource = &resource;
    application.a_hit = bench_hit;
    application.a_miss = bench_miss;
    result->local_seconds = run_rays(&application, radius, half_chord,
	height, center_distance, 0, &result->local_hits);
    result->broad_seconds = run_rays(&application, radius, half_chord,
	height, center_distance, 1, &result->broad_hits);
    rt_i_destroy(rtip);
    return 0;
}


static void
print_result(const char *label, const struct bench_result *result)
{
    printf("%-14s prep %8.5fs  bbox (%g %g %g)..(%g %g %g)\n",
	label, result->prep_seconds, V3ARGS(result->minimum),
	V3ARGS(result->maximum));
    printf("               local %10.0f rays/s (%zu hits)"
	"  broad %10.0f rays/s (%zu hits)\n",
	BENCH_RAYS / result->local_seconds, result->local_hits,
	BENCH_RAYS / result->broad_seconds, result->broad_hits);
}


int
main(int argc, char **argv)
{
    const fastf_t radius = 1.0e6;
    const fastf_t half_chord = 1.0e3;
    const fastf_t height = 10.0;
    fastf_t ratio = half_chord / radius;
    fastf_t center_distance = radius *
	sqrt((1.0 - ratio) * (1.0 + ratio));
    fastf_t sagitta = half_chord * half_chord /
	(radius + center_distance);
    const char *regions[] = {
	BEZIER_REGION, EXTRUDE_REGION, INTERSECT_REGION, SUBTRACT_REGION
    };
    const char *labels[] = {
	"Bezier EXTRUDE", "Arc EXTRUDE", "TGC intersect", "TGC subtract"
    };
    const size_t march_counts[] = {8, 32, 128, 512};
    const fastf_t march_spacing = 3000.0;
    char extrude_march[4][64];
    char subtract_march[4][64];
    struct bench_result results[4] = {{{0}}};
    struct db_i *dbip;
    struct rt_wdb *wdbp;
    size_t i;

    bu_setprogname(argv[0]);
    dbip = db_create_inmem();
    if (!dbip)
	return 1;
    wdbp = wdb_dbopen(dbip, RT_WDB_TYPE_DB_INMEM);
    if (!wdbp) {
	db_close(dbip);
	return 1;
    }
    if (make_sketch_extrude(wdbp, radius, half_chord, height) ||
	make_bezier_extrude(wdbp, radius, half_chord, height,
	    center_distance) ||
	make_tgc_recipes(wdbp, radius, half_chord, height,
	    center_distance, sagitta)) {
	wdb_close(wdbp);
	return 1;
    }
    for (i = 0; i < 4; ++i) {
	snprintf(extrude_march[i], sizeof(extrude_march[i]),
	    "march_extrude_%zu.r", march_counts[i]);
	snprintf(subtract_march[i], sizeof(subtract_march[i]),
	    "march_subtract_%zu.r", march_counts[i]);
	if (make_march_region(wdbp, extrude_march[i], "extrude.s",
		march_counts[i], march_spacing) ||
	    make_march_region(wdbp, subtract_march[i], "subtract.c",
		march_counts[i], march_spacing)) {
	    wdb_close(wdbp);
	    return 1;
	}
    }

    printf("Circular cap: radius %g, chord %g, sagitta %.17g\n",
	radius, 2.0 * half_chord, sagitta);
    printf("Each workload shoots %d deterministic rays.\n", BENCH_RAYS);
    for (i = 0; i < 4; ++i) {
	if (benchmark_region(dbip, regions[i], radius, half_chord,
		height, center_distance, &results[i])) {
	    wdb_close(wdbp);
	    return 1;
	}
	print_result(labels[i], &results[i]);
    }
    if (results[0].local_hits != results[1].local_hits ||
	results[0].local_hits != results[2].local_hits ||
	results[0].local_hits != results[3].local_hits ||
	results[0].broad_hits != results[1].broad_hits ||
	results[0].broad_hits != results[2].broad_hits ||
	results[0].broad_hits != results[3].broad_hits) {
	bu_log("Equivalent recipes produced different hit counts\n");
	wdb_close(wdbp);
	return 1;
    }
    if (argc > 1 && BU_STR_EQUAL(argv[1], "--caps")) {
	wdb_close(wdbp);
	return 0;
    }

    printf("\nRing scaling: adaptive local-hit workload\n");
    printf("%8s  %8s  %12s  %12s  %12s  %12s  %9s\n", "slivers",
	"rays", "ext prep", "sub prep", "ext rays/s",
	"sub rays/s", "slowdown");
    for (i = 0; i < 4; ++i) {
	double extrude_prep, subtract_prep, extrude_run, subtract_run;
	size_t extrude_hits, subtract_hits;
	size_t ray_count = MARCH_WORK / march_counts[i];
	if (ray_count < MIN_MARCH_RAYS)
	    ray_count = MIN_MARCH_RAYS;

	if (benchmark_march_region(dbip, extrude_march[i], march_counts[i],
		march_spacing, height, ray_count, &extrude_prep, &extrude_run,
		&extrude_hits) ||
	    benchmark_march_region(dbip, subtract_march[i], march_counts[i],
		march_spacing, height, ray_count, &subtract_prep, &subtract_run,
		&subtract_hits)) {
	    wdb_close(wdbp);
	    return 1;
	}
	printf("%8zu  %8zu  %10.5fs  %10.5fs  %12.0f  %12.0f  %8.2fx\n",
	    march_counts[i], ray_count, extrude_prep, subtract_prep,
	    ray_count / extrude_run, ray_count / subtract_run,
	    subtract_run / extrude_run);
	if (extrude_hits != ray_count || subtract_hits != ray_count) {
	    bu_log("Ring recipes produced unexpected hit counts: %zu and %zu\n",
		extrude_hits, subtract_hits);
	    wdb_close(wdbp);
	    return 1;
	}
    }

    wdb_close(wdbp);
    return 0;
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
