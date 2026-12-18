/*                    R E V O L V E _ S H O T . C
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


#define REVOLVE_BENCH_RAYS 1000000
#define REVOLVE_BENCH_GRID_SIDE 1000


static int
benchmark_circle_profile(void)
{
    point2d_t vertices[2] = {{7.0, 0.0}, {5.0, 0.0}};
    struct carc_seg circle = {CURVE_CARC_MAGIC, 0, 1, -1.0, 0, 0, -1};
    void *segments[1] = {&circle};
    int reverse[1] = {0};
    struct rt_sketch_internal sketch = {0};
    struct rt_revolve_internal revolve = {0};
    struct rt_db_internal intern;
    struct directory entry = {0};
    struct soltab solid = {0};
    struct rt_i *rtip = rt_dirbuild_inmem(NULL, 0, NULL, 0);
    struct application application;
    size_t segment_count = 0;

    if (!rtip)
	return 1;
    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 2;
    sketch.verts = vertices;
    sketch.curve.count = 1;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    revolve.magic = RT_REVOLVE_INTERNAL_MAGIC;
    VSET(revolve.axis3d, 0.0, 0.0, 1.0);
    VSET(revolve.r, 1.0, 0.0, 0.0);
    revolve.ang = M_2PI;
    BU_VLS_INIT(&revolve.sketch_name);
    revolve.skt = &sketch;
    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_type = ID_REVOLVE;
    intern.idb_meth = &OBJ[ID_REVOLVE];
    intern.idb_ptr = &revolve;
    entry.d_magic = RT_DIR_MAGIC;
    entry.d_namep = (char *)__func__;
    solid.l.magic = RT_SOLTAB_MAGIC;
    solid.l2.magic = RT_SOLTAB2_MAGIC;
    solid.st_rtip = rtip;
    solid.st_dp = &entry;
    solid.st_meth = &OBJ[ID_REVOLVE];
    if (OBJ[ID_REVOLVE].ft_prep(&solid, &intern, rtip))
	return 1;
    rt_init_resource(&rt_uniresource, 0, rtip);
    RT_APPLICATION_INIT(&application);
    application.a_rt_i = rtip;
    application.a_resource = &rt_uniresource;

    /* Exercise hits and broad misses over the complete toroidal bounds. */
    for (size_t ray_index = 0; ray_index < REVOLVE_BENCH_RAYS;
	    ++ray_index) {
	struct xray ray = {0};
	struct seg head;
	struct seg *segment;
	const size_t y_index = ray_index % REVOLVE_BENCH_GRID_SIDE;
	const size_t z_index = (ray_index / REVOLVE_BENCH_GRID_SIDE) %
	    REVOLVE_BENCH_GRID_SIDE;

	ray.magic = RT_RAY_MAGIC;
	VSET(ray.r_pt, -10.0,
	    16.0 * ((y_index + 0.5) / REVOLVE_BENCH_GRID_SIDE - 0.5),
	    6.0 * ((z_index + 0.5) / REVOLVE_BENCH_GRID_SIDE - 0.5));
	VSET(ray.r_dir, 1.0, 0.0, 0.0);
	BU_LIST_INIT(&head.l);
	(void)OBJ[ID_REVOLVE].ft_shot(&solid, &ray, &application, &head);
	while (BU_LIST_WHILE(segment, seg, &head.l)) {
	    BU_LIST_DEQUEUE(&segment->l);
	    segment_count++;
	    RT_FREE_SEG(segment, application.a_resource);
	}
    }
    OBJ[ID_REVOLVE].ft_free(&solid);
    bu_vls_free(&revolve.sketch_name);
    rt_i_destroy(rtip);
    return segment_count == 0;
}


static int
validate_hit(struct application *application, struct soltab *solid,
    struct xray *ray, struct hit *hit, int entering)
{
    struct uvcoord uv = {0};

    hit->hit_rayp = ray;
    OBJ[ID_REVOLVE].ft_norm(hit, solid, ray);
    OBJ[ID_REVOLVE].ft_uv(application, solid, hit, &uv);
    if (!isfinite(hit->hit_point[X]) || !isfinite(hit->hit_point[Y]) ||
	!isfinite(hit->hit_point[Z]) || !isfinite(hit->hit_normal[X]) ||
	!isfinite(hit->hit_normal[Y]) || !isfinite(hit->hit_normal[Z]) ||
	!NEAR_EQUAL(MAGNITUDE(hit->hit_normal), 1.0, RT_LEN_TOL) ||
	!isfinite(uv.uv_u) || !isfinite(uv.uv_v) ||
	uv.uv_u < -RT_LEN_TOL || uv.uv_u > 1.0 + RT_LEN_TOL ||
	uv.uv_v < -RT_LEN_TOL || uv.uv_v > 1.0 + RT_LEN_TOL)
	goto fail;
    if (entering && VDOT(hit->hit_normal, ray->r_dir) >= 0.0)
	goto fail;
    if (!entering && VDOT(hit->hit_normal, ray->r_dir) <= 0.0)
	goto fail;
    return 0;

fail:
    bu_log("invalid %s hit at %.17g, surface %d: "
	"normal=(%.17g %.17g %.17g), uv=(%.17g %.17g)\n",
	entering ? "entry" : "exit", hit->hit_dist, hit->hit_surfno,
	V3ARGS(hit->hit_normal), uv.uv_u, uv.uv_v);
    return 1;
}


static int
shoot_profile(struct rt_sketch_internal *sketch, fastf_t angle,
    const point_t ray_origin, const vect_t ray_direction,
    const fastf_t expected[][2], size_t expected_count)
{
    struct rt_revolve_internal revolve = {0};
    struct rt_db_internal intern;
    struct directory entry = {0};
    struct soltab solid = {0};
    struct rt_i *rtip = rt_dirbuild_inmem(NULL, 0, NULL, 0);
    struct application application;
    struct xray ray = {0};
    struct seg head;
    struct seg *segment;
    fastf_t intervals[4][2] = {{0.0}};
    size_t interval_count = 0;
    int failed = 0;

    if (!rtip)
	return 1;
    revolve.magic = RT_REVOLVE_INTERNAL_MAGIC;
    VSET(revolve.axis3d, 0.0, 0.0, 1.0);
    VSET(revolve.r, 1.0, 0.0, 0.0);
    revolve.ang = angle;
    BU_VLS_INIT(&revolve.sketch_name);
    revolve.skt = sketch;
    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_type = ID_REVOLVE;
    intern.idb_meth = &OBJ[ID_REVOLVE];
    intern.idb_ptr = &revolve;
    entry.d_magic = RT_DIR_MAGIC;
    entry.d_namep = "circle-profile-revolve";
    solid.l.magic = RT_SOLTAB_MAGIC;
    solid.l2.magic = RT_SOLTAB2_MAGIC;
    solid.st_rtip = rtip;
    solid.st_dp = &entry;
    solid.st_meth = &OBJ[ID_REVOLVE];
    if (OBJ[ID_REVOLVE].ft_prep(&solid, &intern, rtip)) {
	bu_vls_free(&revolve.sketch_name);
	rt_i_destroy(rtip);
	return 1;
    }

    rt_init_resource(&rt_uniresource, 0, rtip);
    RT_APPLICATION_INIT(&application);
    application.a_rt_i = rtip;
    application.a_resource = &rt_uniresource;
    ray.magic = RT_RAY_MAGIC;
    VMOVE(ray.r_pt, ray_origin);
    VMOVE(ray.r_dir, ray_direction);
    BU_LIST_INIT(&head.l);
    if (OBJ[ID_REVOLVE].ft_shot(&solid, &ray, &application, &head) !=
	    (int)(2 * expected_count))
	failed = 1;
    while (BU_LIST_WHILE(segment, seg, &head.l)) {
	BU_LIST_DEQUEUE(&segment->l);
	if (validate_hit(&application, &solid, &ray, &segment->seg_in, 1) ||
	    validate_hit(&application, &solid, &ray, &segment->seg_out, 0))
	    failed = 1;
	if (interval_count < 4) {
	    intervals[interval_count][0] = segment->seg_in.hit_dist;
	    intervals[interval_count][1] = segment->seg_out.hit_dist;
	    interval_count++;
	}
	RT_FREE_SEG(segment, application.a_resource);
    }
    for (size_t first = 0; first < interval_count; ++first) {
	for (size_t second = first + 1; second < interval_count; ++second) {
	    if (intervals[first][0] > intervals[second][0]) {
		fastf_t pair[2] = {intervals[first][0], intervals[first][1]};
		intervals[first][0] = intervals[second][0];
		intervals[first][1] = intervals[second][1];
		intervals[second][0] = pair[0];
		intervals[second][1] = pair[1];
	    }
        }
    }
    if (interval_count != expected_count)
	failed = 1;
    for (size_t index = 0; index < expected_count && !failed; ++index)
	if (!NEAR_EQUAL(intervals[index][0], expected[index][0], RT_LEN_TOL) ||
	    !NEAR_EQUAL(intervals[index][1], expected[index][1], RT_LEN_TOL))
	    failed = 1;

    OBJ[ID_REVOLVE].ft_free(&solid);
    bu_vls_free(&revolve.sketch_name);
    rt_i_destroy(rtip);
    return failed;
}


static int
check_circle_profile(void)
{
    point2d_t vertices[2] = {{7.0, 0.0}, {5.0, 0.0}};
    struct carc_seg circle = {CURVE_CARC_MAGIC, 0, 1, -1.0, 0, 0, -1};
    void *segments[1] = {&circle};
    int reverse[1] = {0};
    struct rt_sketch_internal sketch = {0};
    point_t ray_origin = {-10.0, 0.0, 0.0};
    vect_t ray_direction = {1.0, 0.0, 0.0};
    const fastf_t expected[2][2] = {{3.0, 7.0}, {13.0, 17.0}};

    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 2;
    sketch.verts = vertices;
    sketch.curve.count = 1;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    if (shoot_profile(&sketch, M_2PI, ray_origin, ray_direction,
	    expected, 2)) {
	bu_log("circular-profile REVOLVE intersections are incorrect\n");
	return 1;
    }
    return 0;
}


static int
check_line_profile(void)
{
    point2d_t vertices[4] = {
	{3.0, -2.0}, {7.0, -2.0}, {7.0, 2.0}, {3.0, 2.0}
    };
    struct line_seg lines[4] = {
	{CURVE_LSEG_MAGIC, 0, 1},
	{CURVE_LSEG_MAGIC, 1, 2},
	{CURVE_LSEG_MAGIC, 2, 3},
	{CURVE_LSEG_MAGIC, 3, 0}
    };
    void *segments[4] = {&lines[0], &lines[1], &lines[2], &lines[3]};
    int reverse[4] = {0};
    struct rt_sketch_internal sketch = {0};
    point_t ray_origin = {-10.0, 0.0, 0.0};
    vect_t ray_direction = {1.0, 0.0, 0.0};
    const fastf_t expected[2][2] = {{3.0, 7.0}, {13.0, 17.0}};

    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 4;
    sketch.verts = vertices;
    sketch.curve.count = 4;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    if (shoot_profile(&sketch, M_2PI, ray_origin, ray_direction,
	    expected, 2)) {
	bu_log("line-profile REVOLVE intersections are incorrect\n");
	return 1;
    }
    return 0;
}


static int
check_partial_sweeps(void)
{
    point2d_t vertices[2] = {{7.0, 0.0}, {5.0, 0.0}};
    struct carc_seg circle = {CURVE_CARC_MAGIC, 0, 1, -1.0, 0, 0, -1};
    void *segments[1] = {&circle};
    int reverse[1] = {0};
    struct rt_sketch_internal sketch = {0};
    point_t ray_origin = {-10.0, 5.0, 0.0};
    vect_t ray_direction = {1.0, 0.0, 0.0};
    const fastf_t radial_exit = 10.0 + sqrt(24.0);
    const fastf_t expected[1][2] = {{10.0, radial_exit}};

    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 2;
    sketch.verts = vertices;
    sketch.curve.count = 1;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    if (shoot_profile(&sketch, M_PI_2, ray_origin, ray_direction,
	    expected, 1)) {
	bu_log("positive partial-sweep REVOLVE intersections are incorrect\n");
	return 1;
    }
    ray_origin[Y] = -5.0;
    if (shoot_profile(&sketch, -M_PI_2, ray_origin, ray_direction,
	    expected, 1)) {
	bu_log("negative partial-sweep REVOLVE intersections are incorrect\n");
	return 1;
    }
    return 0;
}


static int
check_nested_profiles(void)
{
    point2d_t vertices[3] = {
	{7.0, 0.0}, {5.0, 0.0}, {6.0, 0.0}
    };
    struct carc_seg circles[2] = {
	{CURVE_CARC_MAGIC, 0, 1, -1.0, 0, 0, -1},
	{CURVE_CARC_MAGIC, 2, 1, -1.0, 0, 0, -1}
    };
    void *segments[2] = {&circles[0], &circles[1]};
    int reverse[2] = {0, 1};
    struct rt_sketch_internal sketch = {0};
    point_t ray_origin = {-10.0, 0.0, 0.0};
    vect_t ray_direction = {1.0, 0.0, 0.0};
    const fastf_t full_expected[4][2] = {
	{3.0, 4.0}, {6.0, 7.0}, {13.0, 14.0}, {16.0, 17.0}
    };
    const fastf_t cap_inner = 10.0 + sqrt(16.0 - 3.5 * 3.5);
    const fastf_t cap_outer = 10.0 + sqrt(36.0 - 3.5 * 3.5);
    const fastf_t radial_exit = 10.0 + sqrt(49.0 - 3.5 * 3.5);
    const fastf_t partial_expected[2][2] = {
	{10.0, cap_inner}, {cap_outer, radial_exit}
    };

    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 3;
    sketch.verts = vertices;
    sketch.curve.count = 2;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    if (shoot_profile(&sketch, M_2PI, ray_origin, ray_direction,
	    full_expected, 4)) {
	bu_log("nested REVOLVE profile intersections are incorrect\n");
	return 1;
    }
    ray_origin[Y] = 3.5;
    if (shoot_profile(&sketch, M_PI_2, ray_origin, ray_direction,
	    partial_expected, 2)) {
	bu_log("nested partial-sweep REVOLVE caps are incorrect\n");
	return 1;
    }
    return 0;
}


static int
check_open_profile(void)
{
    point2d_t vertices[4] = {
	{3.0, -2.0}, {7.0, -2.0}, {7.0, 2.0}, {3.0, 2.0}
    };
    struct line_seg lines[3] = {
	{CURVE_LSEG_MAGIC, 0, 1},
	{CURVE_LSEG_MAGIC, 1, 2},
	{CURVE_LSEG_MAGIC, 2, 3}
    };
    void *segments[3] = {&lines[0], &lines[1], &lines[2]};
    int reverse[3] = {0};
    struct rt_sketch_internal sketch = {0};
    const fastf_t diagonal = sqrt(0.5);
    point_t ray_origin = {2.0 * diagonal, -2.0 * diagonal, -5.0};
    vect_t ray_direction = {0.0, 0.0, 1.0};
    const fastf_t expected[1][2] = {{3.0, 7.0}};

    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 4;
    sketch.verts = vertices;
    sketch.curve.count = 3;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    if (shoot_profile(&sketch, -M_PI_2, ray_origin, ray_direction,
	    expected, 1)) {
	bu_log("negative-sweep open REVOLVE profile is incorrect\n");
	return 1;
    }
    ray_origin[Y] = -ray_origin[Y];
    if (shoot_profile(&sketch, M_PI_2, ray_origin, ray_direction,
	    expected, 1)) {
	bu_log("positive-sweep open REVOLVE profile is incorrect\n");
	return 1;
    }
    return 0;
}


static int
check_nurb_profile(void)
{
    const fastf_t root_half = 0.7071067811865475244;
    point2d_t vertices[9] = {
	{7.0, 0.0}, {7.0 * root_half, 2.0 * root_half},
	{5.0, 2.0}, {3.0 * root_half, 2.0 * root_half},
	{3.0, 0.0}, {3.0 * root_half, -2.0 * root_half},
	{5.0, -2.0}, {7.0 * root_half, -2.0 * root_half}, {7.0, 0.0}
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
    struct nurb_seg nurb = {0};
    void *segments[1] = {&nurb};
    int reverse[1] = {0};
    struct rt_sketch_internal sketch = {0};
    point_t ray_origin = {-10.0, 0.0, 0.0};
    vect_t ray_direction = {1.0, 0.0, 0.0};
    const fastf_t expected[2][2] = {{3.0, 7.0}, {13.0, 17.0}};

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
    if (shoot_profile(&sketch, M_2PI, ray_origin, ray_direction,
	    expected, 2)) {
	bu_log("NURBS-profile REVOLVE intersections are incorrect\n");
	return 1;
    }
    reverse[0] = 1;
    if (shoot_profile(&sketch, M_2PI, ray_origin, ray_direction,
	    expected, 2)) {
	bu_log("reversed NURBS-profile REVOLVE intersections are incorrect\n");
	return 1;
    }
    for (size_t index = 0; index < 9; ++index) {
	V2SCALE(vertices[index], vertices[index], 1.0e100);
	weights[index] *= 1.0e100;
    }
    if (shoot_profile(&sketch, M_2PI, ray_origin, ray_direction,
	    expected, 2)) {
	bu_log("scaled rational REVOLVE intersections are incorrect\n");
	return 1;
    }
    return 0;
}


static int
check_bezier_profile(void)
{
    const fastf_t handle = 8.0 * (sqrt(2.0) - 1.0) / 3.0;
    point2d_t vertices[12] = {
	{7.0, 0.0}, {7.0, handle}, {5.0 + handle, 2.0},
	{5.0, 2.0}, {5.0 - handle, 2.0}, {3.0, handle},
	{3.0, 0.0}, {3.0, -handle}, {5.0 - handle, -2.0},
	{5.0, -2.0}, {5.0 + handle, -2.0}, {7.0, -handle}
    };
    int controls[4][4] = {
	{0, 1, 2, 3}, {3, 4, 5, 6},
	{6, 7, 8, 9}, {9, 10, 11, 0}
    };
    struct bezier_seg beziers[4] = {
	{CURVE_BEZIER_MAGIC, 3, controls[0]},
	{CURVE_BEZIER_MAGIC, 3, controls[1]},
	{CURVE_BEZIER_MAGIC, 3, controls[2]},
	{CURVE_BEZIER_MAGIC, 3, controls[3]}
    };
    void *segments[4] = {
	&beziers[0], &beziers[1], &beziers[2], &beziers[3]
    };
    int reverse[4] = {0};
    struct rt_sketch_internal sketch = {0};
    point_t ray_origin = {-10.0, 0.0, 0.0};
    vect_t ray_direction = {1.0, 0.0, 0.0};
    const fastf_t expected[2][2] = {{3.0, 7.0}, {13.0, 17.0}};

    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 12;
    sketch.verts = vertices;
    sketch.curve.count = 4;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    if (shoot_profile(&sketch, M_2PI, ray_origin, ray_direction,
	    expected, 2)) {
	bu_log("Bezier-profile REVOLVE intersections are incorrect\n");
	return 1;
    }
    return 0;
}


static int
check_circle_case(const char *name, fastf_t major_radius,
    fastf_t minor_radius, const point_t ray_origin,
    const vect_t ray_direction, const fastf_t expected[][2],
    size_t expected_count)
{
    point2d_t vertices[2] = {
	{major_radius + minor_radius, 0.0}, {major_radius, 0.0}
    };
    struct carc_seg circle = {CURVE_CARC_MAGIC, 0, 1, -1.0, 0, 0, -1};
    void *segments[1] = {&circle};
    int reverse[1] = {0};
    struct rt_sketch_internal sketch = {0};

    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 2;
    sketch.verts = vertices;
    sketch.curve.count = 1;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    if (shoot_profile(&sketch, M_2PI, ray_origin, ray_direction,
	    expected, expected_count)) {
	bu_log("%s REVOLVE intersections are incorrect\n", name);
	return 1;
    }
    return 0;
}


static int
check_numeric_limits(void)
{
    const fastf_t huge_radius = 1.0e9;
    point_t huge_origin = {-(huge_radius + 2.0), 0.0, 0.0};
    vect_t ray_direction = {1.0, 0.0, 0.0};
    const fastf_t huge_expected[2][2] = {
	{1.0, 3.0}, {2.0 * huge_radius + 1.0, 2.0 * huge_radius + 3.0}
    };
    point_t small_origin = {-0.01, 0.0, 0.0};
    const fastf_t small_expected[2][2] = {
	{0.007, 0.009}, {0.011, 0.013}
    };
    point_t tangent_origin = {-10.0, 7.0, 0.0};
    point_t near_tangent_origin = {-10.0, 7.0 - 1.0e-6, 0.0};
    point_t axial_origin = {5.0, 0.0, -5.0};
    vect_t axial_direction = {0.0, 0.0, 1.0};
    const fastf_t diagonal = sqrt(0.5);
    point_t oblique_origin = {
	5.0 - 5.0 * diagonal, 0.0, -5.0 * diagonal
    };
    vect_t oblique_direction = {diagonal, 0.0, diagonal};
    const fastf_t tangent_offset =
	sqrt(49.0 - near_tangent_origin[Y] * near_tangent_origin[Y]);
    const fastf_t near_tangent_expected[1][2] = {
	{10.0 - tangent_offset, 10.0 + tangent_offset}
    };
    const fastf_t axial_expected[1][2] = {{3.0, 7.0}};

    if (check_circle_case("huge-radius", huge_radius, 1.0,
	    huge_origin, ray_direction, huge_expected, 2) ||
	check_circle_case("near-axis", 0.002, 0.001, small_origin,
	    ray_direction, small_expected, 2) ||
	check_circle_case("tangent", 5.0, 2.0, tangent_origin,
	    ray_direction, NULL, 0) ||
	check_circle_case("near-tangent", 5.0, 2.0,
	    near_tangent_origin, ray_direction, near_tangent_expected, 1) ||
	check_circle_case("axial", 5.0, 2.0, axial_origin,
	    axial_direction, axial_expected, 1) ||
	check_circle_case("oblique", 5.0, 2.0, oblique_origin,
	    oblique_direction, axial_expected, 1))
	return 1;
    return 0;
}


int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc == 2 && argv[1][0] == '-' && argv[1][1] == 'b' &&
	argv[1][2] == '\0')
	return benchmark_circle_profile();
    return argc != 1 || check_circle_profile() || check_line_profile() ||
	check_partial_sweeps() || check_nested_profiles() ||
	check_open_profile() || check_nurb_profile() ||
	check_bezier_profile() || check_numeric_limits();
}
