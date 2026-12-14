/*                    I N T E R I O R . C P P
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
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file interior.cpp
 *
 * Tests for analyze_interior() on hollow solids whose cavities are known
 * exactly: sealed, divided by inner walls with a doorway or a small hole,
 * open through a window beside a pocket, and open-topped.
 */

#include "common.h"

#include <cmath>
#include <cstdio>
#include <functional>

#include "bu/app.h"
#include "bu/str.h"
#include "bg/trimesh.h"
#include "analyze/interior.h"
#include "raytrace.h"
#include "wdb.h"

/* Voxel edge length (mm) for every case: fine enough to resolve the
 * doorway, hole, and window, coarse enough to run quickly. */
static constexpr double CELL = 2.0;

/* The mesh may fall short of a cavity by about a cell along its walls,
 * which for these cavities is no more than this fraction of their volume. */
static constexpr double MAX_VOLUME_SHORTFALL = 0.2;

/* Slack (mm) for floating point when testing vertices against walls. */
static constexpr double WALL_TOLERANCE = 1.0e-6;

static constexpr double BOX_HALF = 40.0;	/* cavity half width */
static constexpr double WALL = 6.0;		/* wall thickness */
static constexpr double DIVIDER_HALF = 1.0;	/* half thickness of x = 0 walls */
static constexpr double HOLE_HALF = 5.0;	/* half width of a small hole */
static constexpr double SPHERE_RADIUS = 40.0;

static int failures = 0;


static void
expect(bool condition, const char *message)
{
    if (condition)
	return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    failures++;
}


static bool
make_comb(struct rt_wdb *wdbp, const char *name, bool region,
	const char *base, const char *cut1, const char *cut2 = NULL)
{
    struct wmember members;
    BU_LIST_INIT(&members.l);
    if (!mk_addmember(base, &members.l, NULL, WMOP_UNION))
	return false;
    for (const char *cut : {cut1, cut2}) {
	if (cut && !mk_addmember(cut, &members.l, NULL, WMOP_SUBTRACT))
	    return false;
    }
    return mk_lcomb(wdbp, name, &members, region, NULL, NULL, NULL, 0) == 0;
}


static bool
make_group(struct rt_wdb *wdbp, const char *name, const char *a,
	const char *b)
{
    struct wmember members;
    BU_LIST_INIT(&members.l);
    return mk_addmember(a, &members.l, NULL, WMOP_UNION) &&
	mk_addmember(b, &members.l, NULL, WMOP_UNION) &&
	mk_lcomb(wdbp, name, &members, 0, NULL, NULL, NULL, 0) == 0;
}


static bool
make_box(struct rt_wdb *wdbp, const char *name, double x0, double y0,
	double z0, double x1, double y1, double z1)
{
    point_t min;
    point_t max;
    VSET(min, x0, y0, z0);
    VSET(max, x1, y1, z1);
    return mk_rpp(wdbp, name, min, max) == 0;
}


static enum analyze_interior_status
run(struct db_i *dbip, const char *object, double x, double y, double z,
	double gap, struct analyze_interior_result *result)
{
    struct analyze_interior_params params = ANALYZE_INTERIOR_PARAMS_DEFAULT;
    params.voxel_size = CELL;
    params.gap_size = gap;
    point_t seed;
    VSET(seed, x, y, z);
    return analyze_interior(result, object, dbip, seed, &params);
}


/* Check that a result is a closed, oriented, self-disjoint solid whose
 * vertices all satisfy `inside` and whose volume falls short of `volume`
 * by no more than MAX_VOLUME_SHORTFALL. */
static void
check_mesh(const struct analyze_interior_result &result, const char *name,
	double volume, const std::function<bool(const point_t)> &inside)
{
    point_t low = VINIT_ZERO;
    point_t high = VINIT_ZERO;
    if (result.num_faces)
	bg_trimesh_aabb(&low, &high, result.faces, result.num_faces,
		result.vertices, result.num_vertices);
    std::fprintf(stderr, "%s: %zu triangles, volume %g of %g, opening %g, "
	    "bounds (%g %g %g) (%g %g %g)\n", name, result.num_faces,
	    result.volume, volume, result.opening, V3ARGS(low), V3ARGS(high));

    struct bg_trimesh_solid_errors errors = BG_TRIMESH_SOLID_ERRORS_INIT_NULL;
    expect(result.num_faces > 0 && !bg_trimesh_solid2(
		int(result.num_vertices), int(result.num_faces),
		reinterpret_cast<fastf_t *>(result.vertices), result.faces,
		&errors), name);
    bg_free_trimesh_solid_errors(&errors);
    expect(bg_trimesh_self_isect(result.faces, result.num_faces,
		result.vertices, result.num_vertices) == 0, name);

    bool contained = true;
    for (size_t i = 0; i < result.num_vertices; i++)
	contained = contained && inside(result.vertices[i]);
    expect(contained, name);

    expect(result.volume <= volume &&
	    result.volume >= (1.0 - MAX_VOLUME_SHORTFALL) * volume, name);
}


static bool
in_cavity(const point_t p)
{
    return std::fabs(p[X]) <= BOX_HALF + WALL_TOLERANCE &&
	std::fabs(p[Y]) <= BOX_HALF + WALL_TOLERANCE &&
	std::fabs(p[Z]) <= BOX_HALF + WALL_TOLERANCE;
}


/* Within the cavity and on either side of the x = 0 divider, or within the
 * divider's opening, whose half widths in y and z are given. */
static bool
beside_divider(const point_t p, double opening_y, double opening_z_low,
	double opening_z_high)
{
    return in_cavity(p) && (std::fabs(p[X]) >= DIVIDER_HALF - WALL_TOLERANCE ||
	    (std::fabs(p[Y]) <= opening_y + WALL_TOLERANCE &&
	     p[Z] >= opening_z_low - WALL_TOLERANCE &&
	     p[Z] <= opening_z_high + WALL_TOLERANCE));
}


int
main(int UNUSED(argc), const char **argv)
{
    bu_setprogname(argv[0]);

    struct db_i *dbip = db_create_inmem();
    struct rt_wdb *wdbp = dbip ? wdb_dbopen(dbip, RT_WDB_TYPE_DB_INMEM) : NULL;
    if (!wdbp) {
	std::fprintf(stderr, "FAIL: in-memory database\n");
	return 1;
    }

    const double outer = BOX_HALF + WALL;
    point_t origin = VINIT_ZERO;
    expect(make_box(wdbp, "outer.s", -outer, -outer, -outer, outer, outer,
		outer) &&
	    make_box(wdbp, "cavity.s", -BOX_HALF, -BOX_HALF, -BOX_HALF,
		BOX_HALF, BOX_HALF, BOX_HALF) &&
	    mk_sph(wdbp, "outer_ball.s", origin, SPHERE_RADIUS + WALL) == 0 &&
	    mk_sph(wdbp, "ball_cavity.s", origin, SPHERE_RADIUS) == 0 &&
	    make_comb(wdbp, "box.r", true, "outer.s", "cavity.s") &&
	    make_comb(wdbp, "ball.r", true, "outer_ball.s", "ball_cavity.s"),
	    "create sealed box and sphere");

    /* Dividers at x = 0, one with a doorway in its lower half, so filling
     * the far room turns corners through the door, and one with a hole
     * narrower than a 10 mm gap closure. */
    const double door_y = 10.0;
    const double door_top = -10.0;
    expect(make_box(wdbp, "divider.s", -DIVIDER_HALF, -BOX_HALF, -BOX_HALF,
		DIVIDER_HALF, BOX_HALF, BOX_HALF) &&
	    make_box(wdbp, "door.s", -2.0 * DIVIDER_HALF, -door_y, -BOX_HALF,
		2.0 * DIVIDER_HALF, door_y, door_top) &&
	    make_box(wdbp, "hole.s", -2.0 * DIVIDER_HALF, -HOLE_HALF,
		-HOLE_HALF, 2.0 * DIVIDER_HALF, HOLE_HALF, HOLE_HALF) &&
	    make_comb(wdbp, "doorway.r", true, "divider.s", "door.s") &&
	    make_comb(wdbp, "holed.r", true, "divider.s", "hole.s") &&
	    make_group(wdbp, "rooms", "box.r", "doorway.r") &&
	    make_group(wdbp, "chambers", "box.r", "holed.r"),
	    "create divided boxes");

    /* A window filling most of the +x wall, with a shelf outside below it
     * that makes a pocket where fewer than half of the rays escape, as a
     * hood does below a windshield. */
    const double window_half = 0.75 * BOX_HALF;
    expect(make_box(wdbp, "window.s", BOX_HALF - 1.0, -window_half,
		-window_half, outer + 1.0, window_half, window_half) &&
	    make_comb(wdbp, "cab.r", true, "outer.s", "cavity.s",
		"window.s") &&
	    make_box(wdbp, "shelf.s", outer, -outer, -outer, 2.0 * outer,
		outer, -window_half) &&
	    make_group(wdbp, "cab", "cab.r", "shelf.s"),
	    "create windowed box");

    /* A box without its top wall. */
    expect(make_box(wdbp, "lid.s", -BOX_HALF, -BOX_HALF, BOX_HALF - 1.0,
		BOX_HALF, BOX_HALF, outer + 1.0) &&
	    make_comb(wdbp, "open.r", true, "outer.s", "cavity.s", "lid.s"),
	    "create open box");

    const double box_volume = std::pow(2.0 * BOX_HALF, 3.0);
    const double divider_volume = 2.0 * DIVIDER_HALF * 4.0 * BOX_HALF *
	BOX_HALF;
    struct analyze_interior_result result = ANALYZE_INTERIOR_RESULT_INIT;

    expect(run(dbip, "box.r", 0.0, 0.0, 0.0, 0.0, &result) ==
	    ANALYZE_INTERIOR_OK, "sealed box");
    check_mesh(result, "sealed box", box_volume, in_cavity);
    expect(result.opening <= 0.0 && result.escape <= 0.0,
	    "sealed box is enclosed");
    analyze_interior_result_free(&result);

    const double sphere_volume = 4.0 * M_PI * std::pow(SPHERE_RADIUS, 3.0) /
	3.0;
    expect(run(dbip, "ball.r", 5.0, -5.0, 5.0, 0.0, &result) ==
	    ANALYZE_INTERIOR_OK, "hollow sphere");
    check_mesh(result, "hollow sphere", sphere_volume, [](const point_t p) {
	return MAGNITUDE(p) <= SPHERE_RADIUS + WALL_TOLERANCE;
    });
    analyze_interior_result_free(&result);

    const double door_volume = 2.0 * DIVIDER_HALF * 2.0 * door_y *
	(door_top + BOX_HALF);
    expect(run(dbip, "rooms", -20.0, 0.0, 20.0, 0.0, &result) ==
	    ANALYZE_INTERIOR_OK, "rooms joined by a doorway");
    check_mesh(result, "rooms", box_volume - divider_volume + door_volume,
	    [=](const point_t p) {
	return beside_divider(p, door_y, -BOX_HALF, door_top);
    });
    analyze_interior_result_free(&result);

    /* The interior reaches through a hole wider than the gap closure... */
    const double hole_volume = 2.0 * DIVIDER_HALF * 4.0 * HOLE_HALF *
	HOLE_HALF;
    expect(run(dbip, "chambers", -20.0, 0.0, 20.0, 0.0, &result) ==
	    ANALYZE_INTERIOR_OK, "chambers joined by a hole");
    check_mesh(result, "open hole", box_volume - divider_volume + hole_volume,
	    [](const point_t p) {
	return beside_divider(p, HOLE_HALF, -HOLE_HALF, HOLE_HALF);
    });
    analyze_interior_result_free(&result);

    /* ...but not through one the gap closure closes. */
    const double gap = 4.0 * HOLE_HALF;
    expect(run(dbip, "chambers", -20.0, 0.0, 20.0, gap, &result) ==
	    ANALYZE_INTERIOR_OK, "chambers split by a closed hole");
    check_mesh(result, "closed hole", 0.5 * (box_volume - divider_volume +
		hole_volume), [](const point_t p) {
	return beside_divider(p, HOLE_HALF, -HOLE_HALF, HOLE_HALF) &&
	    p[X] <= DIVIDER_HALF + WALL_TOLERANCE;
    });
    analyze_interior_result_free(&result);

    /* A window is capped within a cell of the wall, not out in the pocket
     * beneath it. */
    const double window_volume = WALL * 4.0 * window_half * window_half;
    expect(run(dbip, "cab", 0.0, 0.0, 0.0, 0.0, &result) ==
	    ANALYZE_INTERIOR_OK, "windowed box");
    check_mesh(result, "windowed box", box_volume + window_volume,
	    [=](const point_t p) {
	return in_cavity(p) || (p[X] <= outer + CELL &&
		std::fabs(p[Y]) <= window_half + WALL_TOLERANCE &&
		std::fabs(p[Z]) <= window_half + WALL_TOLERANCE);
    });
    expect(std::fabs(result.opening - 2.0 * window_half) <= 2.0 * WALL,
	    "windowed box reports its window");
    analyze_interior_result_free(&result);

    /* Near the open top of a box, too many rays escape to be enclosed. */
    expect(run(dbip, "open.r", 0.0, 0.0, BOX_HALF - CELL, 0.0, &result) ==
	    ANALYZE_INTERIOR_ESCAPED && !result.faces &&
	    result.escape > ANALYZE_INTERIOR_DEFAULT_MAX_ESCAPE,
	    "open box escapes");
    analyze_interior_result_free(&result);

    expect(run(dbip, "box.r", BOX_HALF + 0.5 * WALL, 0.0, 0.0, 0.0,
		&result) == ANALYZE_INTERIOR_SEED_SOLID &&
	    BU_STR_EQUAL(result.seed_region, "/box.r"),
	    "seed within material names its region");
    analyze_interior_result_free(&result);

    expect(run(dbip, "box.r", 10.0 * BOX_HALF, 0.0, 0.0, 0.0, &result) ==
	    ANALYZE_INTERIOR_SEED_OUTSIDE, "seed outside the object");
    expect(run(dbip, "missing.r", 0.0, 0.0, 0.0, 0.0, &result) ==
	    ANALYZE_INTERIOR_PREP_FAILED, "missing object");

    struct analyze_interior_params params = ANALYZE_INTERIOR_PARAMS_DEFAULT;
    point_t seed = VINIT_ZERO;
    params.samples = 0;
    expect(analyze_interior(&result, "box.r", dbip, seed, &params) ==
	    ANALYZE_INTERIOR_INVALID_INPUT, "reject zero samples");
    params = ANALYZE_INTERIOR_PARAMS_DEFAULT;
    params.max_escape = 1.0;
    expect(analyze_interior(&result, "box.r", dbip, seed, &params) ==
	    ANALYZE_INTERIOR_INVALID_INPUT, "reject an escape limit of one");
    params = ANALYZE_INTERIOR_PARAMS_DEFAULT;
    params.voxel_size = CELL / 100.0;
    expect(analyze_interior(&result, "box.r", dbip, seed, &params) ==
	    ANALYZE_INTERIOR_MEMORY_LIMIT, "reject grids above max_voxels");

    wdb_close(wdbp);

    if (failures) {
	std::fprintf(stderr, "%d interior test(s) failed\n", failures);
	return 1;
    }
    return 0;
}

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * c-basic-offset: 4
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
