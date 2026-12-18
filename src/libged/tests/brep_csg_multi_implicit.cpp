/*             B R E P _ C S G _ M U L T I _ I M P L I C I T . C P P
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

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "bu/app.h"
#include "bu/file.h"
#include "brep.h"
#include "ged.h"
#include "raytrace.h"
#include "rt/comb.h"
#include "wdb.h"

#define MAX_PARTITIONS 8
#define RAY_TOLERANCE 1.0e-7
#define CLIP_CELL_COUNT 5

struct ray_partition {
    fastf_t in_distance;
    fastf_t out_distance;
};

struct ray_result {
    struct ray_partition partitions[MAX_PARTITIONS];
    size_t count;
};

struct prepared_object {
    struct rt_i *rtip;
    struct resource resource;
    struct application application;
};

static int
capture_hit(struct application *application, struct partition *head,
    struct seg *UNUSED(segments))
{
    struct ray_result *result = (struct ray_result *)application->a_uptr;
    for (struct partition *part = head->pt_forw; part != head;
	    part = part->pt_forw) {
	if (result->count >= MAX_PARTITIONS)
	    return 0;
	result->partitions[result->count].in_distance =
	    part->pt_inhit->hit_dist;
	result->partitions[result->count].out_distance =
	    part->pt_outhit->hit_dist;
	result->count++;
    }
    return 1;
}

static int
capture_miss(struct application *UNUSED(application))
{
    return 0;
}

static bool
prepare_object(struct prepared_object *prepared, struct db_i *database,
    const char *name)
{
    std::memset(prepared, 0, sizeof(*prepared));
    prepared->rtip = rt_i_create(database);
    if (!prepared->rtip || rt_gettree(prepared->rtip, name))
	return false;
    rt_prep_parallel(prepared->rtip, 1);
    rt_init_resource(&prepared->resource, 0, prepared->rtip);
    RT_APPLICATION_INIT(&prepared->application);
    prepared->application.a_rt_i = prepared->rtip;
    prepared->application.a_resource = &prepared->resource;
    prepared->application.a_hit = capture_hit;
    prepared->application.a_miss = capture_miss;
    prepared->application.a_logoverlap = rt_silent_logoverlap;
    return true;
}

static void
free_object(struct prepared_object *prepared)
{
    if (prepared->rtip)
	rt_i_destroy(prepared->rtip);
    prepared->rtip = NULL;
}

static void
shoot(struct prepared_object *prepared, const point_t origin,
    const vect_t direction, struct ray_result *result)
{
    std::memset(result, 0, sizeof(*result));
    VMOVE(prepared->application.a_ray.r_pt, origin);
    VMOVE(prepared->application.a_ray.r_dir, direction);
    prepared->application.a_uptr = result;
    (void)rt_shootray(&prepared->application);
}

static bool
same_result(const struct ray_result &left, const struct ray_result &right)
{
    std::vector<struct ray_partition> left_intervals;
    std::vector<struct ray_partition> right_intervals;
    const struct ray_result *results[] = {&left, &right};
    std::vector<struct ray_partition> *intervals[] = {
	&left_intervals, &right_intervals
    };
    for (size_t result_index = 0; result_index < 2; ++result_index) {
	for (size_t part_index = 0;
		part_index < results[result_index]->count; ++part_index) {
	    const struct ray_partition &part =
		results[result_index]->partitions[part_index];
	    if (!intervals[result_index]->empty() &&
		    NEAR_EQUAL(intervals[result_index]->back().out_distance,
			part.in_distance, RAY_TOLERANCE)) {
		intervals[result_index]->back().out_distance = part.out_distance;
	    } else {
		intervals[result_index]->push_back(part);
	    }
	}
    }

    if (left_intervals.size() != right_intervals.size())
	return false;
    for (size_t index = 0; index < left_intervals.size(); ++index) {
	if (!NEAR_EQUAL(left_intervals[index].in_distance,
		right_intervals[index].in_distance, RAY_TOLERANCE) ||
		!NEAR_EQUAL(left_intervals[index].out_distance,
		right_intervals[index].out_distance, RAY_TOLERANCE))
	    return false;
    }
    return true;
}

static bool
compare_rays(struct db_i *database, const char *source, const char *converted)
{
    struct prepared_object source_object = {};
    struct prepared_object converted_object = {};
    if (!prepare_object(&source_object, database, source) ||
	    !prepare_object(&converted_object, database, converted)) {
	free_object(&source_object);
	free_object(&converted_object);
	return false;
    }

    bool matches = true;
    const double coordinates[] = {-5.5, -4.0, -1.5, -0.5, 0.0,
	0.5, 1.5, 4.0, 5.5};
    for (double first : coordinates) {
	for (double second : coordinates) {
	    point_t origins[3] = {
		{-8.0, first, 0.25 * second},
		{first, -8.0, 0.25 * second},
		{first, second, -5.0}
	    };
	    vect_t directions[3] = {
		{1.0, 0.0, 0.0},
		{0.0, 1.0, 0.0},
		{0.0, 0.0, 1.0}
	    };
	    for (size_t direction = 0; direction < 3; ++direction) {
		struct ray_result source_result;
		struct ray_result converted_result;
		shoot(&source_object, origins[direction], directions[direction],
		    &source_result);
		shoot(&converted_object, origins[direction], directions[direction],
		    &converted_result);
		if (!same_result(source_result, converted_result)) {
		    bu_log("ray mismatch origin=(%g %g %g) direction=(%g %g %g) "
			"source=%zu converted=%zu\n", V3ARGS(origins[direction]),
			V3ARGS(directions[direction]), source_result.count,
			converted_result.count);
		    for (size_t index = 0; index < source_result.count; ++index)
			bu_log("  source[%zu]=(%g %g)\n", index,
			    source_result.partitions[index].in_distance,
			    source_result.partitions[index].out_distance);
		    for (size_t index = 0; index < converted_result.count; ++index)
			bu_log("  converted[%zu]=(%g %g)\n", index,
			    converted_result.partitions[index].in_distance,
			    converted_result.partitions[index].out_distance);
		    matches = false;
		}
	    }
	}
    }
    free_object(&source_object);
    free_object(&converted_object);
    return matches;
}

static bool
write_fixture(const char *path)
{
    struct rt_wdb *writer = wdb_fopen(path);
    if (!writer || mk_id(writer, "BRep multi-implicit CSG test") < 0)
	return false;

    point_t base = {0.0, 0.0, -2.0};
    vect_t height = {0.0, 0.0, 4.0};
    const char *cell_names[CLIP_CELL_COUNT] = {
	"center.s", "right.s", "top.s", "left.s", "bottom.s"
    };
    const char *combination_names[CLIP_CELL_COUNT] = {
	"cell_0.c", "cell_1.c", "cell_2.c", "cell_3.c", "cell_4.c"
    };
    point_t cell_minimum[CLIP_CELL_COUNT] = {
	{-1.0, -1.0, -3.0}, {1.0, -1.0, -3.0},
	{-1.0, 1.0, -3.0}, {-6.0, -1.0, -3.0},
	{-1.0, -6.0, -3.0}
    };
    point_t cell_maximum[CLIP_CELL_COUNT] = {
	{1.0, 1.0, 3.0}, {6.0, 1.0, 3.0},
	{1.0, 6.0, 3.0}, {-1.0, 1.0, 3.0},
	{1.0, -1.0, 3.0}
    };
    struct wmember members;
    bool success = mk_rcc(writer, "cylinder.s", base, height, 5.0) == 0;
    for (size_t index = 0; success && index < CLIP_CELL_COUNT; ++index) {
	success = mk_rpp(writer, cell_names[index], cell_minimum[index],
	    cell_maximum[index]) == 0;
	BU_LIST_INIT(&members.l);
	success = success && mk_addmember("cylinder.s", &members.l, NULL,
	    WMOP_UNION) && mk_addmember(cell_names[index], &members.l, NULL,
	    WMOP_INTERSECT) && mk_lcomb(writer, combination_names[index],
	    &members, 0,
	    NULL, NULL, NULL, 0) == 0;
    }
    BU_LIST_INIT(&members.l);
    for (size_t index = 0; success && index < CLIP_CELL_COUNT; ++index) {
	success = mk_addmember(combination_names[index], &members.l, NULL,
	    WMOP_UNION) != NULL;
    }
    success = success && mk_lcomb(writer, "source.c", &members, 0, NULL,
	NULL, NULL, 0) == 0;
    wdb_close(writer);
    return success;
}

static std::unique_ptr<ON_Brep>
fixture_brep()
{
    const double radius = 5.0;
    const double half_width = 1.0;
    const double extent = sqrt(radius * radius - half_width * half_width);
    const double angle = asin(half_width / radius);
    ON_Plane base_plane(ON_3dPoint(0.0, 0.0, -2.0),
	ON_3dVector::ZAxis);
    ON_Circle circle(base_plane, radius);
    ON_PolyCurve profile;
    profile.Append(new ON_LineCurve(
	ON_3dPoint(half_width, -half_width, -2.0),
	ON_3dPoint(extent, -half_width, -2.0)));
    profile.Append(new ON_ArcCurve(ON_Arc(circle,
	ON_Interval(2.0 * ON_PI - angle, 2.0 * ON_PI + angle))));
    profile.Append(new ON_LineCurve(
	ON_3dPoint(extent, half_width, -2.0),
	ON_3dPoint(half_width, half_width, -2.0)));
    profile.Append(new ON_LineCurve(
	ON_3dPoint(half_width, half_width, -2.0),
	ON_3dPoint(half_width, extent, -2.0)));
    profile.Append(new ON_ArcCurve(ON_Arc(circle,
	ON_Interval(0.5 * ON_PI - angle, 0.5 * ON_PI + angle))));
    profile.Append(new ON_LineCurve(
	ON_3dPoint(-half_width, extent, -2.0),
	ON_3dPoint(-half_width, half_width, -2.0)));
    profile.Append(new ON_LineCurve(
	ON_3dPoint(-half_width, half_width, -2.0),
	ON_3dPoint(-extent, half_width, -2.0)));
    profile.Append(new ON_ArcCurve(ON_Arc(circle,
	ON_Interval(ON_PI - angle, ON_PI + angle))));
    profile.Append(new ON_LineCurve(
	ON_3dPoint(-extent, -half_width, -2.0),
	ON_3dPoint(-half_width, -half_width, -2.0)));
    profile.Append(new ON_LineCurve(
	ON_3dPoint(-half_width, -half_width, -2.0),
	ON_3dPoint(-half_width, -extent, -2.0)));
    profile.Append(new ON_ArcCurve(ON_Arc(circle,
	ON_Interval(1.5 * ON_PI - angle, 1.5 * ON_PI + angle))));
    profile.Append(new ON_LineCurve(
	ON_3dPoint(half_width, -extent, -2.0),
	ON_3dPoint(half_width, -half_width, -2.0)));
    if (!profile.IsClosed())
	return std::unique_ptr<ON_Brep>();
    std::unique_ptr<ON_Extrusion> extrusion(
	ON_Extrusion::CreateFrom3dCurve(profile, &base_plane, 4.0, true));
    std::unique_ptr<ON_Brep> brep(
	extrusion ? extrusion->BrepForm(NULL, true) : NULL);
    if (!brep)
	return brep;
    brep->SetTolerancesBoxesAndFlags(false);
    for (int edge_index = 0; edge_index < brep->m_E.Count(); ++edge_index)
	if (brep->m_E[edge_index].m_tolerance < 0.0)
	    brep->m_E[edge_index].m_tolerance = ON_ZERO_TOLERANCE;
    return brep;
}

static bool
has_multi_cell_recipe(struct db_i *database)
{
    size_t rcc_count = 0;
    size_t arbn_count = 0;
    size_t cell_count = 0;
    struct directory *directory;
    FOR_ALL_DIRECTORY_START(directory, database) {
	if (!std::strstr(directory->d_namep, "fixture-csg-"))
	    continue;
	struct rt_db_internal internal;
	RT_DB_INTERNAL_INIT(&internal);
	if (rt_db_get_internal(&internal, directory, database, NULL) < 0)
	    continue;
	rcc_count += internal.idb_minor_type == ID_TGC;
	arbn_count += internal.idb_minor_type == ID_ARBN;
	cell_count += internal.idb_minor_type == ID_COMBINATION &&
	    std::strstr(directory->d_namep, "-csg-comb_");
	rt_db_free_internal(&internal);
    } FOR_ALL_DIRECTORY_END;
    return rcc_count == 1 && arbn_count == 4 && cell_count >= 4;
}

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 1)
	return 1;

    char database_path[MAXPATHLEN] = {};
    FILE *temporary = bu_temp_file(database_path, MAXPATHLEN);
    if (!temporary)
	return 2;
    fclose(temporary);
    if (!write_fixture(database_path)) {
	bu_file_delete(database_path);
	return 3;
    }

    struct ged *gedp = ged_open("db", database_path, 1);
    if (!gedp) {
	bu_file_delete(database_path);
	return 4;
    }
    std::unique_ptr<ON_Brep> brep = fixture_brep();
    struct rt_wdb *writer = wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DEFAULT);
    ON_wString validation_messages;
    ON_TextLog validation_log(validation_messages);
    const bool valid = brep && brep->IsValid(&validation_log);
    const bool solid = brep && brep->IsSolid();
    if (!valid || !solid || !writer ||
	    mk_brep(writer, "fixture.s", brep.get()) < 0) {
	ON_String messages(validation_messages);
	bu_log("fixture BRep failed: present=%d valid=%d solid=%d writer=%d\n%s",
	    brep.get() != NULL, valid, solid, writer != NULL, messages.Array());
	ged_close(gedp);
	bu_file_delete(database_path);
	return 5;
    }

    const char *command[] = {"brep", "-v", "fixture.s", "csg", NULL};
    const bool converted = ged_exec(gedp, 4, command) == BRLCAD_OK;
    const bool structured = converted && has_multi_cell_recipe(gedp->dbip);
    const bool rays_match = structured && compare_rays(gedp->dbip,
	"source.c", "csg_fixture.c");
    if (!converted || !structured || !rays_match)
	bu_log("conversion failed: converted=%d structure=%d rays=%d\n%s",
	    converted, structured, rays_match,
	    bu_vls_cstr(gedp->ged_result_str));
    ged_close(gedp);
    bu_file_delete(database_path);
    return converted && structured && rays_match ? 0 : 6;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
