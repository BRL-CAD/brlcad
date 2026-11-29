/*                         D B _ A N I M . C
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

#include "common.h"

#include "bu/app.h"
#include "bu/log.h"
#include "bu/str.h"
#include "vmath.h"
#include "raytrace.h"
#include "wdb.h"


static int
check_animation(const char *object, const char *target, int expect_override)
{
    const fastf_t tolerance = 1.0e-6;
    const fastf_t expected_color = expect_override ? 0.5 : 1.0;
    const fastf_t expected_temperature = expect_override ? 300.0 : -1.0;
    const char *expected_shader = expect_override ? "plastic di=0.25 sp=0.75" : "plastic di=0.9";
    const unsigned char stored_color[3] = {255, 255, 255};
    const char *color[] = {"anim", target, "color", "127", "127", "127"};
    const char *temperature[] = {"anim", target, "temperature", "300"};
    const char *replace[] = {"anim", target, "material", "replace", "plastic", "di=0.25"};
    const char *append[] = {"anim", target, "material", "append", "sp=0.75"};
    struct db_i *dbip = db_create_inmem();
    struct rt_wdb *wdbp;
    struct rt_i *rtip = RTI_NULL;
    struct region *region;
    point_t center = VINIT_ZERO;
    int failed = 1;

    if (!dbip) {
	bu_log("Unable to create animation test database\n");
	return 1;
    }
    wdbp = wdb_dbopen(dbip, RT_WDB_TYPE_DB_INMEM);
    if (!wdbp || mk_sph(wdbp, "sphere.s", center, 1.0) ||
	mk_comb1(wdbp, "group", "sphere.s", 0) ||
	mk_region1(wdbp, "sphere.r", "sphere.s", "plastic", "di=0.9", stored_color)) {
	bu_log("Unable to create animation test geometry\n");
	goto cleanup;
    }
    if (db_parse_anim(dbip, sizeof(color) / sizeof(color[0]), color) ||
	db_parse_anim(dbip, sizeof(temperature) / sizeof(temperature[0]), temperature) ||
	db_parse_anim(dbip, sizeof(replace) / sizeof(replace[0]), replace) ||
	db_parse_anim(dbip, sizeof(append) / sizeof(append[0]), append)) {
	bu_log("Unable to parse animations for %s\n", target);
	goto cleanup;
    }
    rtip = rt_i_create(dbip);
    if (rt_gettree(rtip, object) || BU_LIST_IS_EMPTY(&rtip->HeadRegion)) {
	bu_log("Unable to load animated object %s\n", object);
	goto cleanup;
    }
    region = BU_LIST_FIRST(region, &rtip->HeadRegion);
    if (region->l.forw != &rtip->HeadRegion) {
	bu_log("Expected one region for %s\n", object);
	goto cleanup;
    }
    if (!region->reg_mater.ma_color_valid ||
	!NEAR_EQUAL(region->reg_mater.ma_color[0], expected_color, tolerance) ||
	!NEAR_EQUAL(region->reg_mater.ma_color[1], expected_color, tolerance) ||
	!NEAR_EQUAL(region->reg_mater.ma_color[2], expected_color, tolerance) ||
	!NEAR_EQUAL(region->reg_mater.ma_temperature, expected_temperature, tolerance) ||
	!region->reg_mater.ma_shader ||
	!BU_STR_EQUAL(region->reg_mater.ma_shader, expected_shader)) {
	bu_log("Incorrect animated material for %s (target %s)\n", object, target);
	goto cleanup;
    }
    failed = 0;

cleanup:
    if (rtip) rt_i_destroy(rtip);
    db_close(dbip);
    return failed;
}


int
main(int UNUSED(argc), char **argv)
{
    const struct {
	const char *object;
	const char *target;
	int expect_override;
    } cases[] = {
	{"sphere.s", "/sphere.s", 1},
	{"sphere.s", "sphere.s", 1},
	{"group", "group/sphere.s", 1},
	{"group", "/group/sphere.s", 1},
	{"group", "/group", 1},
	{"sphere.r", "/sphere.r", 1},
	{"sphere.r", "sphere.r/sphere.s", 0}
    };
    int failed = 0;

    bu_setprogname(argv[0]);
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
	failed |= check_animation(cases[i].object, cases[i].target, cases[i].expect_override);
    return failed;
}

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
