/*                   R E V O L V E _ B R E P . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License version 2.1
 * as published by the Free Software Foundation.
 */
/** @file revolve_brep.cpp
 *
 * Compare native REVOLVE ray intersections with its exact BRep form.  The
 * generated BRep is a differential check rather than a standalone oracle;
 * focused native tests independently verify analytic intersection results.
 */

#include "common.h"

#include <algorithm>
#include <vector>

#include "bu/app.h"
#include "bu/datetime.h"
#include "bu/log.h"
#include "raytrace.h"
#include "rt/geom.h"
#include "brep.h"


struct shot_interval {
    fastf_t entry;
    fastf_t exit;
};


static const size_t REVOLVE_GRID_SIDE = 3;
static const fastf_t REVOLVE_GRID_MARGIN = 0.073;
static const size_t REVOLVE_NATIVE_BENCH_REPETITIONS = 1000;
static const size_t REVOLVE_BREP_BENCH_REPETITIONS = 1;


struct prepared_solid {
    struct rt_i *rtip = NULL;
    struct directory directory = {};
    struct soltab solid = {};
    struct resource resource = {};
    struct rt_db_internal internal;
    bool owns_internal = false;
};


struct revolve_pair {
    struct rt_revolve_internal revolve = {};
    struct rt_db_internal revolve_internal;
    struct rt_brep_internal *unprepared_brep = NULL;
    struct prepared_solid native_solid;
    struct prepared_solid brep_solid;
    point_t brep_minimum = VINIT_ZERO;
    point_t brep_maximum = VINIT_ZERO;
    int64_t native_prep_time = 0;
    int64_t brep_generation_time = 0;
    int64_t brep_prep_time = 0;
    bool initialized = false;
};


static void
init_internal(struct rt_db_internal *internal, int type, void *data)
{
    RT_DB_INTERNAL_INIT(internal);
    internal->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    internal->idb_minor_type = type;
    internal->idb_type = type;
    internal->idb_meth = &OBJ[type];
    internal->idb_ptr = data;
}


static int
prepare_solid(struct prepared_solid *prepared, const char *name, int type,
    void *data, bool owns_internal)
{
    prepared->rtip = rt_dirbuild_inmem(NULL, 0, NULL, 0);
    if (!prepared->rtip)
	return 1;

    init_internal(&prepared->internal, type, data);
    prepared->owns_internal = owns_internal;
    prepared->directory.d_magic = RT_DIR_MAGIC;
    prepared->directory.d_namep = const_cast<char *>(name);
    prepared->solid.l.magic = RT_SOLTAB_MAGIC;
    prepared->solid.l2.magic = RT_SOLTAB2_MAGIC;
    prepared->solid.st_id = type;
    prepared->solid.st_rtip = prepared->rtip;
    prepared->solid.st_dp = &prepared->directory;
    prepared->solid.st_meth = &OBJ[type];
    if (OBJ[type].ft_prep(&prepared->solid, &prepared->internal,
	    prepared->rtip))
	return 1;
    rt_init_resource(&prepared->resource, 0, prepared->rtip);
    return 0;
}


static void
free_solid(struct prepared_solid *prepared)
{
    if (prepared->solid.st_specific)
	prepared->solid.st_meth->ft_free(&prepared->solid);
    if (prepared->rtip) {
	rt_clean_resource(prepared->rtip, &prepared->resource);
	rt_i_destroy(prepared->rtip);
    }
    if (prepared->owns_internal && prepared->internal.idb_ptr)
	prepared->internal.idb_meth->ft_ifree(&prepared->internal);
}


static int
generate_brep(struct rt_brep_internal **brep_internal, point_t minimum,
    point_t maximum, struct rt_db_internal *revolve_internal)
{
    struct bn_tol tolerance = BN_TOL_INIT_TOL;
    ON_Brep *brep = ON_Brep::New();
    revolve_internal->idb_meth->ft_brep(&brep, revolve_internal,
	&tolerance);
    if (!brep || !brep->IsValid() || !brep->IsSolid()) {
	delete brep;
	return 1;
    }
    const ON_BoundingBox bounds = brep->BoundingBox();
    VSET(minimum, bounds.m_min.x, bounds.m_min.y, bounds.m_min.z);
    VSET(maximum, bounds.m_max.x, bounds.m_max.y, bounds.m_max.z);

    BU_ALLOC(*brep_internal, struct rt_brep_internal);
    (*brep_internal)->magic = RT_BREP_INTERNAL_MAGIC;
    (*brep_internal)->brep = brep;
    return 0;
}


static void
free_revolve_pair(struct revolve_pair *pair)
{
    free_solid(&pair->brep_solid);
    free_solid(&pair->native_solid);
    if (pair->unprepared_brep) {
	delete pair->unprepared_brep->brep;
	bu_free(pair->unprepared_brep, "unprepared BRep internal");
    }
    if (pair->initialized)
	bu_vls_free(&pair->revolve.sketch_name);
}


static int
prepare_revolve_pair(struct revolve_pair *pair, const char *name,
    struct rt_sketch_internal *sketch, fastf_t angle, const point_t vertex,
    const vect_t axis, const vect_t radial)
{
    pair->revolve.magic = RT_REVOLVE_INTERNAL_MAGIC;
    VMOVE(pair->revolve.v3d, vertex);
    VMOVE(pair->revolve.axis3d, axis);
    VMOVE(pair->revolve.r, radial);
    pair->revolve.ang = angle;
    BU_VLS_INIT(&pair->revolve.sketch_name);
    pair->initialized = true;
    pair->revolve.skt = sketch;
    init_internal(&pair->revolve_internal, ID_REVOLVE, &pair->revolve);

    int64_t start_time = bu_gettime();
    if (generate_brep(&pair->unprepared_brep, pair->brep_minimum,
	    pair->brep_maximum, &pair->revolve_internal)) {
	bu_log("ERROR: %s did not generate a valid solid BRep\n", name);
	return 1;
    }
    pair->brep_generation_time = bu_gettime() - start_time;

    start_time = bu_gettime();
    if (prepare_solid(&pair->native_solid, name, ID_REVOLVE,
	    &pair->revolve, false)) {
	bu_log("ERROR: %s native REVOLVE preparation failed\n", name);
	return 1;
    }
    pair->native_prep_time = bu_gettime() - start_time;

    start_time = bu_gettime();
    if (prepare_solid(&pair->brep_solid, name, ID_BREP,
	    pair->unprepared_brep, true)) {
	bu_log("ERROR: %s generated BRep preparation failed\n", name);
	return 1;
    }
    pair->brep_prep_time = bu_gettime() - start_time;
    pair->unprepared_brep = NULL;
    return 0;
}


static int
shoot(struct prepared_solid *prepared, const point_t origin,
    const vect_t direction, std::vector<shot_interval> *intervals)
{
    struct application application;
    struct xray ray = {};
    struct seg head;
    struct seg *segment;

    intervals->clear();
    RT_APPLICATION_INIT(&application);
    application.a_rt_i = prepared->rtip;
    application.a_resource = &prepared->resource;
    ray.magic = RT_RAY_MAGIC;
    VMOVE(ray.r_pt, origin);
    VMOVE(ray.r_dir, direction);
    BU_LIST_INIT(&head.l);
    const int hit_count = prepared->solid.st_meth->ft_shot(
	&prepared->solid, &ray, &application, &head);
    if (hit_count < 0)
	return 1;

    while (BU_LIST_WHILE(segment, seg, &head.l)) {
	BU_LIST_DEQUEUE(&segment->l);
	shot_interval interval = {
	    segment->seg_in.hit_dist, segment->seg_out.hit_dist
	};
	intervals->push_back(interval);
	RT_FREE_SEG(segment, application.a_resource);
    }
    std::sort(intervals->begin(), intervals->end(),
	[](const shot_interval &first, const shot_interval &second) {
	    return first.entry < second.entry;
	});
    return 0;
}


static bool
intervals_match(const std::vector<shot_interval> &native_intervals,
    const std::vector<shot_interval> &brep_intervals, fastf_t tolerance)
{
    if (native_intervals.size() != brep_intervals.size())
	return false;
    for (size_t i = 0; i < native_intervals.size(); ++i) {
	if (!NEAR_EQUAL(native_intervals[i].entry, brep_intervals[i].entry,
		tolerance) ||
	    !NEAR_EQUAL(native_intervals[i].exit, brep_intervals[i].exit,
		tolerance))
	    return false;
    }
    return true;
}


static void
build_ray_grid(std::vector<struct xray> *rays, const point_t minimum,
    const point_t maximum)
{
    const fastf_t grid_span = 1.0 - 2.0 * REVOLVE_GRID_MARGIN;

    rays->clear();
    rays->reserve(3 * REVOLVE_GRID_SIDE * REVOLVE_GRID_SIDE);
    for (size_t ray_axis = 0; ray_axis < 3; ++ray_axis) {
	const size_t first_axis = (ray_axis + 1) % 3;
	const size_t second_axis = (ray_axis + 2) % 3;
	const fastf_t ray_span = maximum[ray_axis] - minimum[ray_axis];
	for (size_t first = 0; first < REVOLVE_GRID_SIDE; ++first) {
	    for (size_t second = 0; second < REVOLVE_GRID_SIDE; ++second) {
		struct xray ray = {};
		ray.magic = RT_RAY_MAGIC;
		VMOVE(ray.r_pt, minimum);
		ray.r_pt[ray_axis] -= fmax(ray_span, 1.0);
		ray.r_pt[first_axis] = minimum[first_axis] +
		    (maximum[first_axis] - minimum[first_axis]) *
		    (REVOLVE_GRID_MARGIN + grid_span * (first + 0.37) /
		    REVOLVE_GRID_SIDE);
		ray.r_pt[second_axis] = minimum[second_axis] +
		    (maximum[second_axis] - minimum[second_axis]) *
		    (REVOLVE_GRID_MARGIN + grid_span * (second + 0.61) /
		    REVOLVE_GRID_SIDE);
		ray.r_dir[ray_axis] = 1.0;
		rays->push_back(ray);
	    }
	}
    }
}


static int
compare_bounds(const char *name, const struct soltab *native_solid,
    const point_t brep_minimum, const point_t brep_maximum)
{
    fastf_t scale = 1.0;
    for (size_t axis = 0; axis < 3; ++axis) {
	scale = fmax(scale, fabs(native_solid->st_min[axis]));
	scale = fmax(scale, fabs(native_solid->st_max[axis]));
    }
    const fastf_t tolerance = fmax(4.0 * RT_LEN_TOL,
	64.0 * DBL_EPSILON * scale);
    /* OpenNURBS bounds rational surfaces by their control hull and may be
     * conservative.  Native exact bounds must nevertheless remain inside
     * that guaranteed enclosure. */
    for (size_t axis = 0; axis < 3; ++axis) {
	if (native_solid->st_min[axis] < brep_minimum[axis] - tolerance ||
	    native_solid->st_max[axis] > brep_maximum[axis] + tolerance) {
	    bu_log("ERROR: %s native bounds escape BRep bounds on axis %zu: "
		"[%g, %g] versus [%g, %g]\n", name, axis,
		native_solid->st_min[axis], native_solid->st_max[axis],
		brep_minimum[axis], brep_maximum[axis]);
	    return 1;
	}
    }
    return 0;
}


static int
compare_ray_grid(const char *name, struct prepared_solid *native_solid,
    struct prepared_solid *brep_solid, const point_t brep_minimum,
    const point_t brep_maximum)
{
    const fastf_t distance_tolerance = 2.0 * BREP_SAME_POINT_TOLERANCE;
    std::vector<shot_interval> native_intervals;
    std::vector<shot_interval> brep_intervals;
    std::vector<struct xray> rays;
    size_t compared_hits = 0;
    size_t mismatch_count = 0;
    point_t grid_minimum;
    point_t grid_maximum;

    for (size_t axis = 0; axis < 3; ++axis) {
	grid_minimum[axis] = FMIN(native_solid->solid.st_min[axis],
	    brep_minimum[axis]);
	grid_maximum[axis] = FMAX(native_solid->solid.st_max[axis],
	    brep_maximum[axis]);
    }

    build_ray_grid(&rays, grid_minimum, grid_maximum);
    for (size_t ray_index = 0; ray_index < rays.size(); ++ray_index) {
	if (shoot(native_solid, rays[ray_index].r_pt,
		rays[ray_index].r_dir, &native_intervals) ||
	    shoot(brep_solid, rays[ray_index].r_pt,
		rays[ray_index].r_dir, &brep_intervals)) {
	    bu_log("ERROR: %s ray shooting failed\n", name);
	    return 1;
	}
	if (!native_intervals.empty())
	    ++compared_hits;
	if (!intervals_match(native_intervals, brep_intervals,
		distance_tolerance)) {
	    if (mismatch_count < 8) {
		bu_log("ERROR: %s ray %zu has %zu native intervals and %zu "
		    "BRep intervals\n", name, ray_index,
		    native_intervals.size(), brep_intervals.size());
		const size_t shared_count = std::min(native_intervals.size(),
		    brep_intervals.size());
		for (size_t i = 0; i < shared_count; ++i)
		    bu_log("  interval %zu: [%0.17g, %0.17g] versus "
			"[%0.17g, %0.17g]\n", i,
			native_intervals[i].entry, native_intervals[i].exit,
			brep_intervals[i].entry, brep_intervals[i].exit);
	    }
	    ++mismatch_count;
	}
    }
    if (!compared_hits) {
	bu_log("ERROR: %s comparison grid did not intersect the solid\n", name);
	return 1;
    }
    if (mismatch_count) {
	bu_log("ERROR: %s has %zu native/BRep ray mismatches\n", name,
	    mismatch_count);
	return 1;
    }
    return 0;
}


static int
compare_revolve(const char *name, struct rt_sketch_internal *sketch,
    fastf_t angle, const point_t vertex, const vect_t axis,
    const vect_t radial)
{
    struct revolve_pair pair;
    int result = 0;

    if (prepare_revolve_pair(&pair, name, sketch, angle, vertex, axis,
	    radial)) {
	free_revolve_pair(&pair);
	return 1;
    }
    result |= compare_bounds(name, &pair.native_solid.solid,
	pair.brep_minimum, pair.brep_maximum);
    // Default model tolerance lets the BRep solver stop before the
    // endpoint precision required by this comparison. Tighten both
    // shots after prep so the geometry and benchmark stay unchanged.
    for (auto *solid : {&pair.native_solid, &pair.brep_solid}) {
	solid->rtip->rti_tol.dist = RT_LEN_TOL;
	solid->rtip->rti_tol.dist_sq = RT_LEN_TOL * RT_LEN_TOL;
    }
    result |= compare_ray_grid(name, &pair.native_solid, &pair.brep_solid,
	pair.brep_minimum, pair.brep_maximum);
    free_revolve_pair(&pair);
    return result;
}


static int64_t
time_ray_grid(struct prepared_solid *solid, const std::vector<struct xray> &rays,
    size_t repetitions, size_t *interval_count)
{
    std::vector<shot_interval> intervals;
    *interval_count = 0;
    const int64_t start_time = bu_gettime();
    for (size_t repetition = 0; repetition < repetitions; ++repetition) {
	for (const struct xray &ray : rays) {
	    if (shoot(solid, ray.r_pt, ray.r_dir, &intervals))
		return -1;
	    *interval_count += intervals.size();
	}
    }
    return bu_gettime() - start_time;
}


static int
benchmark_revolve(const char *name, struct rt_sketch_internal *sketch,
    fastf_t angle, const point_t vertex, const vect_t axis,
    const vect_t radial)
{
    struct revolve_pair pair;
    std::vector<struct xray> rays;
    point_t minimum;
    point_t maximum;
    size_t native_interval_count;
    size_t brep_interval_count;

    if (prepare_revolve_pair(&pair, name, sketch, angle, vertex, axis,
	    radial)) {
	free_revolve_pair(&pair);
	return 1;
    }
    if (compare_ray_grid(name, &pair.native_solid, &pair.brep_solid,
	    pair.brep_minimum, pair.brep_maximum)) {
	free_revolve_pair(&pair);
	return 1;
    }
    for (size_t coordinate = 0; coordinate < 3; ++coordinate) {
	minimum[coordinate] = FMIN(pair.native_solid.solid.st_min[coordinate],
	    pair.brep_minimum[coordinate]);
	maximum[coordinate] = FMAX(pair.native_solid.solid.st_max[coordinate],
	    pair.brep_maximum[coordinate]);
    }
    build_ray_grid(&rays, minimum, maximum);
    const int64_t native_time = time_ray_grid(&pair.native_solid, rays,
	REVOLVE_NATIVE_BENCH_REPETITIONS, &native_interval_count);
    const int64_t brep_time = time_ray_grid(&pair.brep_solid, rays,
	REVOLVE_BREP_BENCH_REPETITIONS, &brep_interval_count);
    if (native_time <= 0 || brep_time <= 0) {
	bu_log("ERROR: %s benchmark ray shooting failed\n", name);
	free_revolve_pair(&pair);
	return 1;
    }

    const double native_ray_count = (double)rays.size() *
	REVOLVE_NATIVE_BENCH_REPETITIONS;
    const double brep_ray_count = (double)rays.size() *
	REVOLVE_BREP_BENCH_REPETITIONS;
    const double native_rate = native_ray_count * 1.0e6 / native_time;
    const double brep_rate = brep_ray_count * 1.0e6 / brep_time;
    bu_log("%s\n", name);
    bu_log("  native prep: %.3f ms\n", pair.native_prep_time / 1000.0);
    bu_log("  BRep generation: %.3f ms\n",
	pair.brep_generation_time / 1000.0);
    bu_log("  BRep prep: %.3f ms\n", pair.brep_prep_time / 1000.0);
    bu_log("  native shot: %.0f rays/s (%zu intervals)\n", native_rate,
	native_interval_count);
    bu_log("  BRep shot: %.0f rays/s (%zu intervals)\n", brep_rate,
	brep_interval_count);
    bu_log("  native/BRep shot throughput: %.2fx\n",
	native_rate / brep_rate);
    free_revolve_pair(&pair);
    return 0;
}


static int
check_circle_revolve(void)
{
    point2d_t vertices[2] = {{7.0, 0.0}, {5.0, 0.0}};
    struct carc_seg circle = {
	CURVE_CARC_MAGIC, 0, 1, -1.0, 0, 0, -1
    };
    void *segments[1] = {&circle};
    int reverse[1] = {0};
    struct rt_sketch_internal sketch = {};
    point_t vertex = {0.0, 0.0, 0.0};
    vect_t axis = {0.0, 0.0, 1.0};
    vect_t radial = {1.0, 0.0, 0.0};

    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 2;
    sketch.verts = vertices;
    sketch.curve.count = 1;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    return compare_revolve("full-circle REVOLVE", &sketch, M_2PI,
	vertex, axis, radial);
}


// The outer triangle reaches the axis. At a half turn its two caps
// share a plane and each has an interior loop.
static int
check_half_turn_revolve(void)
{
    point2d_t vertices[] = {
	{0.0, 0.0}, {5.0, 10.0}, {0.0, 10.0},
	{1.0, 4.0}, {1.0, 9.0}, {3.5, 9.0}
    };
    struct line_seg lines[] = {
	{CURVE_LSEG_MAGIC, 0, 1}, {CURVE_LSEG_MAGIC, 1, 2}, {CURVE_LSEG_MAGIC, 2, 0},
	{CURVE_LSEG_MAGIC, 3, 4}, {CURVE_LSEG_MAGIC, 4, 5}, {CURVE_LSEG_MAGIC, 5, 3}
    };
    void *segments[] = {&lines[0], &lines[1], &lines[2], &lines[3], &lines[4], &lines[5]};
    int reverse[6] = {};
    struct rt_sketch_internal sketch = {};
    const point_t vertex = {0.0, 0.0, 0.0};
    const vect_t axis = {0.0, 1.0, 0.0};
    const vect_t radial = {0.0, 0.0, 1.0};
    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = sizeof(vertices) / sizeof(vertices[0]);
    sketch.verts = vertices;
    sketch.curve.count = sizeof(lines) / sizeof(lines[0]);
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    return compare_revolve("half-turn hollow REVOLVE", &sketch, M_PI,
	vertex, axis, radial);
}


static int
check_open_line_revolve(void)
{
    point2d_t vertices[3] = {
	{3.0, -4.0}, {6.0, 0.0}, {4.0, 5.0}
    };
    struct line_seg lines[2] = {
	{CURVE_LSEG_MAGIC, 1, 2},
	{CURVE_LSEG_MAGIC, 1, 0}
    };
    void *segments[2] = {&lines[0], &lines[1]};
    int reverse[2] = {0, 0};
    struct rt_sketch_internal sketch = {};
    point_t vertex = {0.0, 0.0, 0.0};
    vect_t axis = {0.0, 0.0, 1.0};
    vect_t radial = {1.0, 0.0, 0.0};

    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 3;
    sketch.verts = vertices;
    sketch.curve.count = 2;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    int result = compare_revolve("partial open-line REVOLVE", &sketch,
	1.73, vertex, axis, radial);
    VSET(vertex, 2.0, -3.0, 1.0);
    VSET(axis, 0.0, 1.0, 1.0);
    VSET(radial, 1.0, 0.4, -0.2);
    result |= compare_revolve("transformed partial open-line REVOLVE",
	&sketch, 1.73, vertex, axis, radial);
    return result;
}


static int
check_nested_open_revolve(void)
{
    point2d_t vertices[6] = {
	{8.0, 0.0}, {10.0, 5.0}, {8.0, 10.0},
	{2.0, 3.0}, {4.0, 5.0}, {2.0, 7.0}
    };
    struct line_seg lines[4] = {
	{CURVE_LSEG_MAGIC, 0, 1},
	{CURVE_LSEG_MAGIC, 1, 2},
	{CURVE_LSEG_MAGIC, 3, 4},
	{CURVE_LSEG_MAGIC, 4, 5}
    };
    void *segments[4] = {&lines[2], &lines[0], &lines[3], &lines[1]};
    int reverse[4] = {0, 0, 0, 0};
    struct rt_sketch_internal sketch = {};
    point_t vertex = {0.0, 0.0, 0.0};
    vect_t axis = {0.0, 0.0, 1.0};
    vect_t radial = {1.0, 0.0, 0.0};

    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 6;
    sketch.verts = vertices;
    sketch.curve.count = 4;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    return compare_revolve("nested open-chain REVOLVE", &sketch, M_2PI,
	vertex, axis, radial);
}


static int
check_bezier_revolve(bool benchmark)
{
    point2d_t vertices[6] = {
	{8.0, 0.0}, {11.0, 2.0}, {11.0, 6.0},
	{8.0, 8.0}, {2.0, 8.0}, {2.0, 0.0}
    };
    int controls[4] = {0, 1, 2, 3};
    struct bezier_seg bezier = {CURVE_BEZIER_MAGIC, 3, controls};
    struct line_seg lines[3] = {
	{CURVE_LSEG_MAGIC, 3, 4},
	{CURVE_LSEG_MAGIC, 4, 5},
	{CURVE_LSEG_MAGIC, 5, 0}
    };
    void *segments[4] = {&bezier, &lines[0], &lines[1], &lines[2]};
    int reverse[4] = {0, 0, 0, 0};
    struct rt_sketch_internal sketch = {};
    point_t vertex = {-4.0, 2.0, 3.0};
    vect_t axis = {1.0, 2.0, 3.0};
    vect_t radial = {4.0, -1.0, 2.0};

    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 6;
    sketch.verts = vertices;
    sketch.curve.count = 4;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    if (benchmark)
	return benchmark_revolve("transformed Bezier-profile REVOLVE", &sketch,
	    M_2PI, vertex, axis, radial);
    return compare_revolve("transformed Bezier-profile REVOLVE", &sketch,
	M_2PI, vertex, axis, radial);
}


static int
check_rational_nurb_revolve(bool benchmark)
{
    const fastf_t root_half = sqrt(0.5);
    point2d_t vertices[4] = {
	{10.0, 0.0}, {10.0 * root_half, 10.0 * root_half},
	{0.0, 10.0}, {0.0, 0.0}
    };
    int controls[3] = {0, 1, 2};
    fastf_t knots[6] = {0.0, 0.0, 0.0, 1.0, 1.0, 1.0};
    fastf_t weights[3] = {1.0, root_half, 1.0};
    struct nurb_seg nurb = {};
    struct line_seg lines[2] = {
	{CURVE_LSEG_MAGIC, 2, 3},
	{CURVE_LSEG_MAGIC, 3, 0}
    };
    void *segments[3] = {&nurb, &lines[0], &lines[1]};
    int reverse[3] = {0, 0, 0};
    struct rt_sketch_internal sketch = {};
    point_t vertex = {3.0, -2.0, 1.0};
    vect_t axis = {1.0, 2.0, 3.0};
    vect_t radial = {4.0, -1.0, 2.0};

    nurb.magic = CURVE_NURB_MAGIC;
    nurb.order = 3;
    nurb.pt_type = RT_NURB_MAKE_PT_TYPE(3, 2, 1);
    nurb.k.k_size = 6;
    nurb.k.knots = knots;
    nurb.c_size = 3;
    nurb.ctl_points = controls;
    nurb.weights = weights;
    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 4;
    sketch.verts = vertices;
    sketch.curve.count = 3;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    if (benchmark)
	return benchmark_revolve("partial rational-NURBS REVOLVE", &sketch,
	    1.73, vertex, axis, radial);
    return compare_revolve("partial rational-NURBS REVOLVE", &sketch, 1.73,
	vertex, axis, radial);
}


int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc == 3 && BU_STR_EQUAL(argv[1], "-b")) {
	if (BU_STR_EQUAL(argv[2], "bezier"))
	    return check_bezier_revolve(true);
	if (BU_STR_EQUAL(argv[2], "nurb"))
	    return check_rational_nurb_revolve(true);
	bu_log("Usage: %s [-b bezier|nurb]\n", argv[0]);
	return 1;
    }
    if (argc != 1) {
	bu_log("Usage: %s [-b bezier|nurb]\n", argv[0]);
	return 1;
    }
    int result = check_circle_revolve();
    result |= check_half_turn_revolve();
    result |= check_open_line_revolve();
    result |= check_nested_open_revolve();
    result |= check_bezier_revolve(false);
    result |= check_rational_nurb_revolve(false);
    return result;
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
