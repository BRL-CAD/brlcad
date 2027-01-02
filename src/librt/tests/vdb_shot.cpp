/*                    V D B _ S H O T . C P P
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
/** @file tests/vdb_shot.cpp
 *
 * Compares VDB objects that hold a ball with a real one: as solids, alone and
 * in boolean trees, as wireframes, and as fields of values.
 */

#include "common.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include <openvdb/openvdb.h>
#include <openvdb/tools/LevelSetSphere.h>

#include "bu/app.h"
#include "bu/exit.h"
#include "bu/file.h"
#include "bu/path.h"
#include "bu/str.h"
#include "bu/vls.h"
#include "vmath.h"
#include "bn/mat.h"
#include "bv/vlist.h"
#include "raytrace.h"
#include "rt/field.h"
#include "rt/primitives/vdb.h"
#include "wdb.h"


#define GRID_FILE "vdb_shot.vdb"

static constexpr double RADIUS = 10.0;
static constexpr double VOXEL = 0.5;

/* Distances are only stored this far from the surface */
static const double STORED_DEPTH = openvdb::LEVEL_SET_HALF_WIDTH * VOXEL;

/* Density goes from all to nothing across this depth, and is half at RADIUS */
static constexpr double EDGE_DEPTH = 3.0;

/* Parts of a radius.  Linear interpolation flattens the ball by up to 0.0006
 * between voxels, which is 0.001 along the most slanted ray shot here. */
static constexpr double SURFACE_TOL = 0.0015;

/* The slope within a cell is off by up to half a voxel of the ball's curve */
static constexpr double NORMAL_TOL = 0.05;

static constexpr double EXACT_TOL = 1.0e-6;

/* Parts of an object's size.  Lines may be off by the usual tolerance of a
 * hundredth, and by a thousandth since they are kept no finer than that. */
static constexpr double LINE_TOL = 0.011;

/* Lines are far enough apart to miss the outermost parts of a ball by this
 * part of its radius */
static constexpr double REACH_TOL = 0.05;


static void
check(bool condition, const std::string &message)
{
    if (!condition)
	bu_exit(EXIT_FAILURE, "%s\n", message.c_str());
}


/* Write a ball around the origin as distances from its surface, and as density */
static void
write_grids(const std::string &path)
{
    openvdb::initialize();
    const openvdb::FloatGrid::Ptr distance =
	openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(
		static_cast<float>(RADIUS), openvdb::Vec3f(0.0f), static_cast<float>(VOXEL));
    distance->setName("distance");

    const openvdb::FloatGrid::Ptr density = openvdb::FloatGrid::create(0.0f);
    density->setName("density");
    density->setGridClass(openvdb::GRID_FOG_VOLUME);
    density->setTransform(distance->transform().copy());
    openvdb::FloatGrid::Accessor voxels = density->getAccessor();
    const int reach = static_cast<int>((RADIUS + EDGE_DEPTH) / VOXEL);
    for (const openvdb::Coord &voxel :
	    openvdb::CoordBBox(openvdb::Coord(-reach), openvdb::Coord(reach))) {
	const double depth = RADIUS - density->indexToWorld(voxel).length();
	const double value = std::min(0.5 + depth / EDGE_DEPTH, 1.0);
	if (value > 0.0)
	    voxels.setValue(voxel, static_cast<float>(value));
    }

    openvdb::io::File file(path);
    file.write({distance, density});
    file.close();
}


static void
make_vdb(struct rt_db_internal *intern, std::vector<const char *> settings)
{
    const point_t origin = VINIT_ZERO;
    struct bu_vls messages = BU_VLS_INIT_ZERO;

    settings.insert(settings.end(), {"source", GRID_FILE});
    RT_DB_INTERNAL_INIT(intern);
    OBJ[ID_VDB].ft_make(&OBJ[ID_VDB], intern, "vdb", origin, 1.0);
    check(OBJ[ID_VDB].ft_adjust(&messages, intern, static_cast<int>(settings.size()),
		settings.data()) == BRLCAD_OK, bu_vls_cstr(&messages));
    bu_vls_free(&messages);
}


static void
put_vdb(struct rt_wdb *wdbp, const char *name, const std::vector<const char *> &settings)
{
    struct rt_db_internal intern;
    make_vdb(&intern, settings);
    check(wdb_put_internal(wdbp, name, &intern, 1.0) == 0,
	std::string("Could not write ") + name);
}


/* Write a region that is one object, less another if there is one */
static void
put_region(struct rt_wdb *wdbp, const char *name, const char *object, const char *less, mat_t mat)
{
    struct wmember members;
    BU_LIST_INIT(&members.l);
    mk_addmember(object, &members.l, mat, WMOP_UNION);
    if (less)
	mk_addmember(less, &members.l, NULL, WMOP_SUBTRACT);
    check(mk_lcomb(wdbp, name, &members, 1, NULL, NULL, NULL, 0) == 0,
	std::string("Could not write ") + name);
}


/* Where a ray enters or leaves something */
struct End {
    double dist;
    point_t point;
    vect_t normal;
};

struct Piece {
    End in;
    End out;
};


static int
record_hits(struct application *ap, struct partition *head, struct seg *UNUSED(segs))
{
    std::vector<Piece> &pieces = *static_cast<std::vector<Piece> *>(ap->a_uptr);
    for (struct partition *pp = head->pt_forw; pp != head; pp = pp->pt_forw) {
	Piece piece;
	RT_HIT_NORMAL(piece.in.normal, pp->pt_inhit, pp->pt_inseg->seg_stp,
	    &ap->a_ray, pp->pt_inflip);
	piece.in.dist = pp->pt_inhit->hit_dist;
	VMOVE(piece.in.point, pp->pt_inhit->hit_point);
	RT_HIT_NORMAL(piece.out.normal, pp->pt_outhit, pp->pt_outseg->seg_stp,
	    &ap->a_ray, pp->pt_outflip);
	piece.out.dist = pp->pt_outhit->hit_dist;
	VMOVE(piece.out.point, pp->pt_outhit->hit_point);
	pieces.push_back(piece);
    }
    return 1;
}


static int
record_miss(struct application *UNUSED(ap))
{
    return 0;
}


/* An object that is ready for rays */
class Target
{
public:
    Target(struct db_i *dbip, const std::string &object) :
	name(object), rtip(rt_i_create(dbip))
    {
	check(rt_gettree(rtip, name.c_str()) == 0, "Could not prepare " + name);
	rt_prep(rtip);
	rt_init_resource(&rt_uniresource, 0, rtip);
    }

    ~Target()
    {
	rt_i_destroy(rtip);
    }

    Target(const Target &) = delete;
    Target &operator=(const Target &) = delete;

    std::vector<Piece> shoot(const point_t start, const vect_t direction) const
    {
	std::vector<Piece> pieces;
	struct application ap;
	RT_APPLICATION_INIT(&ap);
	ap.a_rt_i = rtip;
	ap.a_resource = &rt_uniresource;
	ap.a_hit = record_hits;
	ap.a_miss = record_miss;
	ap.a_uptr = &pieces;
	VMOVE(ap.a_ray.r_pt, start);
	VMOVE(ap.a_ray.r_dir, direction);
	(void)rt_shootray(&ap);
	return pieces;
    }

    const std::string name;

private:
    struct rt_i *rtip;
};


/* Check that a ray crosses a sphere in the right place.  The surface faces
 * away from the center if facing is 1, and towards it if -1. */
static void
check_end(const End &end, const vect_t direction, const point_t center,
	double radius, bool near_side, int facing, const std::string &name)
{
    vect_t outward;
    vect_t expected_normal;
    VSUB2(outward, end.point, center);
    check(NEAR_EQUAL(MAGNITUDE(outward), radius, SURFACE_TOL * radius),
	"A ray hits " + name + " in the wrong place");
    check((VDOT(outward, direction) < 0.0) == near_side,
	"A ray hits the wrong side of " + name);
    VSCALE(expected_normal, outward, facing / MAGNITUDE(outward));
    check(VNEAR_EQUAL(end.normal, expected_normal, NORMAL_TOL) &&
	NEAR_EQUAL(MAGNITUDE(end.normal), 1.0, EXACT_TOL),
	"The surface of " + name + " faces the wrong way");
}


/* Check rays from many sides through a ball, which is hollow if it has an
 * inner radius */
static void
check_ball(const Target &target, const point_t center, double outer, double inner)
{
    /* Along the grid, where rays run right through voxels, and across it.
     * Views from the side are not quite along it, as no computed cosine of 90
     * degrees is zero. */
    const double trace = std::cos(M_PI_2);
    const vect_t directions[] = {
	{1.0, 0.0, 0.0}, {-trace, -1.0, -trace}, {trace, trace, 1.0}, {0.48, 0.6, 0.64}
    };
    const double widest = 0.8 * (inner > 0.0 ? inner : outer);
    const int steps = 5;

    for (const vect_t &direction : directions) {
	vect_t side;
	vect_t up;
	bn_vec_ortho(side, direction);
	VCROSS(up, direction, side);
	for (int i = -steps; i <= steps; ++i) {
	    for (int j = -steps; j <= steps; ++j) {
		if (i * i + j * j > steps * steps)
		    continue;
		point_t start;
		VJOIN3(start, center, -3.0 * outer, direction,
		    widest * i / steps, side, widest * j / steps, up);
		const std::vector<Piece> pieces = target.shoot(start, direction);
		check(pieces.size() == (inner > 0.0 ? 2 : 1),
		    "A ray passes through " + target.name + " the wrong number of times");
		check_end(pieces.front().in, direction, center, outer, true, 1, target.name);
		check_end(pieces.back().out, direction, center, outer, false, 1, target.name);
		if (inner > 0.0) {
		    check_end(pieces.front().out, direction, center, inner, true, -1, target.name);
		    check_end(pieces.back().in, direction, center, inner, false, -1, target.name);
		}
	    }
	}

	/* From the inside, only the way out lies ahead */
	const std::vector<Piece> pieces = target.shoot(center, direction);
	check(!pieces.empty() && pieces.back().out.dist > 0.0,
	    "A ray does not leave " + target.name);
	check_end(pieces.back().out, direction, center, outer, false, 1, target.name);

	point_t beside;
	VJOIN2(beside, center, -3.0 * outer, direction, 1.1 * outer, side);
	check(target.shoot(beside, direction).empty(), "A ray that misses hits " + target.name);
    }
}


static void
get_object(struct rt_db_internal *intern, struct db_i *dbip, const char *name,
	const mat_t mat = NULL)
{
    struct directory *dp = db_lookup(dbip, name, LOOKUP_NOISY);
    check(dp != RT_DIR_NULL &&
	rt_db_get_internal(intern, dp, dbip, mat) == ID_VDB,
	std::string("Could not read ") + name);
}


static void
check_bounds(struct db_i *dbip, const char *name, double radius)
{
    struct rt_db_internal intern;
    point_t lowest;
    point_t highest;
    point_t expected_lowest;
    point_t expected_highest;

    get_object(&intern, dbip, name);
    VSETALL(expected_lowest, -radius);
    VSETALL(expected_highest, radius);
    check(intern.idb_meth->ft_bbox(&intern, &lowest, &highest, NULL) == 0 &&
	VNEAR_EQUAL(lowest, expected_lowest, SURFACE_TOL * radius) &&
	VNEAR_EQUAL(highest, expected_highest, SURFACE_TOL * radius),
	std::string("Wrong bounds for ") + name);
    rt_db_free_internal(&intern);
}


/* Draw an object, and find how far its lines reach */
static void
draw_object(struct bu_list *lines, struct rt_db_internal *intern,
	const struct bg_tess_tol *tolerance, point_t *lowest, point_t *highest)
{
    BU_LIST_INIT(lines);
    check(intern->idb_meth->ft_plot(lines, intern, tolerance, NULL, NULL) == 0,
	"Could not draw an object");
    VSETALL(*lowest, INFINITY);
    VSETALL(*highest, -INFINITY);
    bv_vlist_bbox(lines, lowest, highest, NULL, NULL);
}


/* Check that the wireframe of a ball consists of closed lines along its surface,
 * or along both if it is hollow, and surrounds it */
static void
check_lines(struct db_i *dbip, const std::string &name, const mat_t mat,
	const point_t center, const std::vector<double> &radii, double surface_tol)
{
    const struct bg_tess_tol usual = BG_TESS_TOL_INIT_TOL;
    const double line_tol = surface_tol + LINE_TOL * 2.0 * radii.front();
    struct rt_db_internal intern;
    struct bu_list lines;
    struct bv_vlist *chunk;
    std::vector<bool> drawn(radii.size());
    point_t first = VINIT_ZERO;
    point_t last = VINIT_ZERO;
    point_t lowest;
    point_t highest;
    point_t expected_lowest;
    point_t expected_highest;

    const auto check_closed = [&]() {
	check(VNEAR_EQUAL(first, last, EXACT_TOL), "A line around " + name + " does not close");
    };
    get_object(&intern, dbip, name.c_str(), mat);
    draw_object(&lines, &intern, &usual, &lowest, &highest);
    for (BU_LIST_FOR(chunk, bv_vlist, &lines)) {
	for (size_t i = 0; i < chunk->nused; ++i) {
	    const double distance = DIST_PNT_PNT(chunk->pt[i], center);
	    const auto radius = std::find_if(radii.begin(), radii.end(), [&](double here) {
		return NEAR_EQUAL(distance, here, surface_tol);
	    });
	    check(radius != radii.end(), "A line leaves the surface of " + name);
	    drawn[radius - radii.begin()] = true;
	    if (chunk->cmd[i] == BV_VLIST_LINE_MOVE) {
		check_closed();
		VMOVE(first, chunk->pt[i]);
	    } else {
		point_t middle;
		VADD2SCALE(middle, last, chunk->pt[i], 0.5);
		check(NEAR_EQUAL(DIST_PNT_PNT(middle, center), *radius, line_tol),
		    "A line cuts through " + name);
	    }
	    VMOVE(last, chunk->pt[i]);
	}
    }
    check_closed();
    check(std::find(drawn.begin(), drawn.end(), false) == drawn.end(),
	"A surface of " + name + " is not drawn");

    VSETALL(expected_lowest, -radii.front());
    VSETALL(expected_highest, radii.front());
    VADD2(expected_lowest, expected_lowest, center);
    VADD2(expected_highest, expected_highest, center);
    check(VNEAR_EQUAL(lowest, expected_lowest, REACH_TOL * radii.front()) &&
	VNEAR_EQUAL(highest, expected_highest, REACH_TOL * radii.front()),
	"The lines do not surround " + name);

    BV_FREE_VLIST(&rt_vlfree, &lines);
    rt_db_free_internal(&intern);
}


/* Check that an object still shows where it is when its lines would be too
 * small to draw */
static void
check_box(struct db_i *dbip, const std::string &name, const mat_t mat)
{
    struct bg_tess_tol coarse = BG_TESS_TOL_INIT_ZERO;
    struct rt_db_internal intern;
    struct bu_list lines;
    point_t lowest;
    point_t highest;
    point_t expected_lowest;
    point_t expected_highest;

    coarse.abs = 10.0 * RADIUS;
    get_object(&intern, dbip, name.c_str(), mat);
    draw_object(&lines, &intern, &coarse, &lowest, &highest);
    check(intern.idb_meth->ft_bbox(&intern, &expected_lowest, &expected_highest, NULL) == 0 &&
	VNEAR_EQUAL(lowest, expected_lowest, EXACT_TOL) &&
	VNEAR_EQUAL(highest, expected_highest, EXACT_TOL),
	"The box drawn for " + name + " is not where it is");
    BV_FREE_VLIST(&rt_vlfree, &lines);
    rt_db_free_internal(&intern);
}


/* Check that there is nothing to draw before an object has a source file */
static void
check_unset()
{
    const struct bg_tess_tol usual = BG_TESS_TOL_INIT_TOL;
    const point_t origin = VINIT_ZERO;
    struct rt_db_internal intern;
    struct bu_list lines;

    RT_DB_INTERNAL_INIT(&intern);
    OBJ[ID_VDB].ft_make(&OBJ[ID_VDB], &intern, "vdb", origin, 1.0);
    BU_LIST_INIT(&lines);
    check(intern.idb_meth->ft_plot(&lines, &intern, &usual, NULL, NULL) < 0 &&
	BU_LIST_IS_EMPTY(&lines), "An object without a source file is drawn");
    rt_db_free_internal(&intern);
}


/* Check that settings that describe nothing are refused with a reason */
static void
check_refusal(struct db_i *dbip, const std::vector<const char *> &settings, const char *reason)
{
    struct rt_db_internal intern;
    struct rt_field *field = NULL;
    struct bu_vls messages = BU_VLS_INIT_ZERO;

    make_vdb(&intern, settings);
    check(rt_field_open(&field, &intern, dbip, &messages) != RT_FIELD_STATUS_OK && !field,
	std::string("Not refused, although ") + reason);
    check(std::string(bu_vls_cstr(&messages)).find(reason) != std::string::npos,
	std::string("Refused with '") + bu_vls_cstr(&messages) + "', not '" + reason + "'");
    bu_vls_free(&messages);
    rt_db_free_internal(&intern);
}


/* Check that an object also gives access to the values of every grid */
static void
check_field(struct db_i *dbip)
{
    struct rt_db_internal intern;
    struct rt_field *field = NULL;
    struct rt_field_cursor *cursor = NULL;
    struct rt_field_channel own;
    struct rt_field_channel other;
    struct rt_field_span span;
    struct xray ray;
    size_t channels = 0;
    fastf_t value = 0.0;
    fastf_t majorant = 0.0;
    vect_t gradient;
    const point_t center = VINIT_ZERO;
    const point_t surface = {RADIUS, 0.0, 0.0};
    const vect_t outward = {1.0, 0.0, 0.0};

    get_object(&intern, dbip, "dense.s");
    check(rt_field_open(&field, &intern, dbip, NULL) == RT_FIELD_STATUS_OK &&
	rt_field_cursor_open(field, &cursor) == RT_FIELD_STATUS_OK,
	"Could not open a VDB object as a field");

    check(rt_field_channel_count(field, &channels) == RT_FIELD_STATUS_OK && channels == 2,
	"A field does not offer both grids");
    check(rt_field_channel_get(field, 0, &own) == RT_FIELD_STATUS_OK &&
	BU_STR_EQUAL(own.name, "density") && own.semantic == RT_FIELD_SEMANTIC_DENSITY,
	"A field does not start with the grid of its object");
    check(rt_field_channel_get(field, 1, &other) == RT_FIELD_STATUS_OK &&
	BU_STR_EQUAL(other.name, "distance") && other.semantic == RT_FIELD_SEMANTIC_SIGNED_DISTANCE,
	"A field does not go on with the other grids");

    check(rt_field_sample_scalar(cursor, 0, center, &value) == RT_FIELD_STATUS_OK &&
	NEAR_EQUAL(value, 1.0, EXACT_TOL), "Wrong density inside the ball");
    check(rt_field_sample_scalar(cursor, 1, surface, &value) == RT_FIELD_STATUS_OK &&
	NEAR_ZERO(value, EXACT_TOL), "Wrong distance at the surface of the ball");
    check(rt_field_gradient_scalar(cursor, 1, surface, gradient) == RT_FIELD_STATUS_OK &&
	VNEAR_EQUAL(gradient, outward, NORMAL_TOL), "Wrong slope at the surface of the ball");
    check(rt_field_scalar_majorant(field, 0, &majorant) == RT_FIELD_STATUS_OK &&
	NEAR_EQUAL(majorant, 1.0, EXACT_TOL), "Wrong largest density");

    /* The object limits where the field is, for all of its grids */
    VMOVE(ray.r_pt, center);
    VMOVE(ray.r_dir, outward);
    ray.magic = RT_RAY_MAGIC;
    ray.r_min = 0.0;
    ray.r_max = INFINITY;
    for (size_t channel = 0; channel < channels; ++channel) {
	check(rt_field_cursor_set_ray(cursor, channel, &ray) == RT_FIELD_STATUS_OK &&
	    rt_field_cursor_next(cursor, &span) == RT_FIELD_STATUS_OK &&
	    NEAR_ZERO(span.t0, EXACT_TOL) &&
	    NEAR_EQUAL(span.t1, RADIUS, SURFACE_TOL * RADIUS) &&
	    rt_field_cursor_next(cursor, &span) == RT_FIELD_STATUS_END,
	    "A field reaches farther or less far than its object");
    }

    rt_field_cursor_close(cursor);
    rt_field_destroy(field);
    rt_db_free_internal(&intern);
}


/* Turns the ball, makes it twice as large, and moves it */
static void
set_placement(mat_t placed)
{
    bn_mat_angles(placed, 20.0, 30.0, 40.0);
    MAT_DELTAS(placed, 50.0, -25.0, 12.5);
    placed[15] = 0.5;
}


static void
write_model(const char *path)
{
    const point_t center = VINIT_ZERO;
    struct rt_wdb *wdbp = wdb_fopen(path);
    check(wdbp != NULL, "Could not create the database");

    put_vdb(wdbp, "ball.s", {"grid", "distance", "hi", "0"});
    put_vdb(wdbp, "dense.s", {"grid", "density", "lo", "0.5"});
    put_vdb(wdbp, "shell.s", {"grid", "distance", "lo", "-1", "hi", "1"});
    put_vdb(wdbp, "stored.s", {"grid", "distance"});
    check(mk_sph(wdbp, "core.s", center, RADIUS - 4.0) == 0 &&
	mk_sph(wdbp, "block.s", center, RADIUS + 2.0) == 0, "Could not write spheres");

    put_region(wdbp, "hollow.r", "ball.s", "core.s", NULL);
    put_region(wdbp, "mold.r", "block.s", "dense.s", NULL);
    mat_t placed;
    set_placement(placed);
    put_region(wdbp, "placed.r", "ball.s", NULL, placed);
    db_close(wdbp->dbip);
}


int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    check(argc == 2, "Usage: vdb_shot file.g");

    char *folder = bu_path_dirname(argv[1]);
    const std::string grids = std::string(folder) + BU_DIR_SEPARATOR + GRID_FILE;
    bu_free(folder, "test folder");
    write_grids(grids);
    write_model(argv[1]);

    struct db_i *dbip = db_open(argv[1], DB_OPEN_READONLY);
    check(dbip != DBI_NULL && db_dirbuild(dbip) == 0, "Could not open the database");

    const point_t center = VINIT_ZERO;
    const point_t placed_center = {100.0, -50.0, 25.0};
    check_bounds(dbip, "ball.s", RADIUS);
    check_bounds(dbip, "dense.s", RADIUS);
    check_bounds(dbip, "shell.s", RADIUS + 1.0);
    check_ball(Target(dbip, "ball.s"), center, RADIUS, 0.0);
    check_ball(Target(dbip, "dense.s"), center, RADIUS, 0.0);
    check_ball(Target(dbip, "shell.s"), center, RADIUS + 1.0, RADIUS - 1.0);
    check_ball(Target(dbip, "hollow.r"), center, RADIUS, RADIUS - 4.0);
    check_ball(Target(dbip, "mold.r"), center, RADIUS + 2.0, RADIUS);
    check_ball(Target(dbip, "placed.r"), placed_center, 2.0 * RADIUS, 0.0);

    mat_t placed;
    set_placement(placed);
    check_lines(dbip, "ball.s", NULL, center, {RADIUS}, SURFACE_TOL * RADIUS);
    check_lines(dbip, "ball.s", placed, placed_center, {2.0 * RADIUS}, SURFACE_TOL * 2.0 * RADIUS);
    check_lines(dbip, "dense.s", NULL, center, {RADIUS}, SURFACE_TOL * RADIUS);
    check_lines(dbip, "shell.s", NULL, center, {RADIUS + 1.0, RADIUS - 1.0}, SURFACE_TOL * RADIUS);
    /* Cells at the end of the data reach up to a diagonal beyond it */
    const double half_diagonal = 0.5 * std::sqrt(3.0) * VOXEL;
    check_lines(dbip, "stored.s", NULL, center, {RADIUS + STORED_DEPTH + half_diagonal}, half_diagonal);
    check_box(dbip, "ball.s", NULL);
    check_box(dbip, "ball.s", placed);
    check_unset();

    check_field(dbip);

    check_refusal(dbip, {"grid", "density", "lo", "2"}, "values run from 0 to 1");
    check_refusal(dbip, {"grid", "temperature"}, "'density' 'distance'");
    check_refusal(dbip, {}, "a grid must be named");

    db_close(dbip);
    bu_file_delete(argv[1]);
    bu_file_delete(grids.c_str());
    return EXIT_SUCCESS;
}

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
