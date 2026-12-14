/*               S I M U L A T E _ T E S T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2017-2026 United States Government as represented by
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
/** @file simulate_test.cpp
 *
 * Intended to exercise the libged simulate command
 *
 */

#include "common.h"

#include <cmath>

#include "../utility.hpp"

#include "bu/app.h"
#include "analyze.h"
#include "ged/commands.h"
#include "wdb.h"

namespace
{


    static void
	path_matrix(const db_i &db, const std::string &path, mat_t matrix)
	{
	    RT_CK_DBI(&db);

	    db_full_path full_path;
	    db_full_path_init(&full_path);
	    const simulate::AutoPtr<db_full_path, db_free_full_path> autofree_full_path(&full_path);

	    if (db_string_to_path(&full_path, &db, path.c_str()))
		bu_bomb("db_string_to_path() failed");

	    if (full_path.fp_len < 2)
		bu_bomb("invalid path");

	    if (1 != db_path_to_mat(const_cast<db_i *>(&db), &full_path, matrix, full_path.fp_len))
		bu_bomb("db_path_to_mat() failed");
	}


    static bool
	matrix_finite(const fastf_t *matrix)
	{
	    for (size_t i = 0; i < ELEMENTS_PER_MAT; ++i) {
		if (!std::isfinite(matrix[i]))
		    return false;
	    }
	    return true;
	}


    static bool
	test_nested_transform()
	{
	    ged ged_instance;
	    const simulate::AutoPtr<ged, ged_free> autofree_ged_instance(&ged_instance);
	    ged_init(&ged_instance);
	    ged_instance.dbip = db_create_inmem();
	    struct rt_wdb *wdbp = wdb_dbopen(ged_instance.dbip, RT_WDB_TYPE_DB_INMEM);
	    mat_t falling_matrix = {
		1.879681598222e-01, 6.371933019316e-01, 7.474307104116e-01, -7.474307104116e+03,
		1.777804646915e-01, 7.263520916684e-01, -6.639327867359e-01, 6.639327867359e+03,
		-9.659513845256e-01, 2.576768031901e-01, 2.325054473825e-02, 9.767494552618e+03,
		0.0, 0.0, 0.0, 1.0
	    };

	    const point_t falling_center = {0.0, 0.0, 10.0e3};
	    if (mk_sph(wdbp, "falling.s", falling_center, 1.0e3))
		bu_bomb("mk_sph() failed");

	    const point_t ground_center = {0.0, 0.0, 0.0};
	    if (mk_sph(wdbp, "ground.s", ground_center, 5.0e3))
		bu_bomb("mk_sph() failed");
	    if (db5_update_attribute("ground.s", "simulate::mass", "0.0", ged_instance.dbip))
		bu_bomb("db5_update_attribute() failed");

	    wmember members;
	    BU_LIST_INIT(&members.l);
	    mk_addmember("falling.s", &members.l, NULL, WMOP_UNION);
	    if (mk_comb(wdbp, "falling_solid.c", &members.l, false, NULL,
		    NULL, NULL, 0, 0, 0, 0, false, false, false))
		bu_bomb("mk_comb() failed");
	    if (db5_update_attribute("falling_solid.c", "simulate::type", "region",
		    ged_instance.dbip))
		bu_bomb("db5_update_attribute() failed");

	    BU_LIST_INIT(&members.l);
	    mk_addmember("falling_solid.c", &members.l, NULL, WMOP_UNION);
	    if (mk_comb(wdbp, "falling.c", &members.l, false, NULL, NULL,
		    NULL, 0, 0, 0, 0, false, false, false))
		bu_bomb("mk_comb() failed");

	    BU_LIST_INIT(&members.l);
	    mk_addmember("falling.c", &members.l, falling_matrix, WMOP_UNION);
	    mk_addmember("ground.s", &members.l, NULL, WMOP_UNION);
	    if (mk_comb(wdbp, "scene.c", &members.l, false, NULL, NULL,
		    NULL, 0, 0, 0, 0, false, false, false))
		bu_bomb("mk_comb() failed");

	    const char *arguments[] = {"simulate", "scene.c", "3.0"};
	    if (BRLCAD_OK != ged_exec(&ged_instance,
		    sizeof(arguments) / sizeof(arguments[0]), arguments))
		bu_bomb("ged_simulate() failed");

	    mat_t falling_result = MAT_INIT_IDN;
	    path_matrix(*ged_instance.dbip,
		    "/scene.c/falling.c/falling_solid.c", falling_result);
	    return matrix_finite(falling_result) && falling_result[MDZ] < falling_matrix[MDZ];
	}


    static bool
	test_falling_cube()
	{
	    ged ged_instance;
	    const simulate::AutoPtr<ged, ged_free> autofree_ged_instance(&ged_instance);
	    ged_init(&ged_instance);
	    ged_instance.dbip = db_create_inmem();
	    struct rt_wdb *wdbp = wdb_dbopen(ged_instance.dbip, RT_WDB_TYPE_DB_INMEM);

	    {
		const point_t cube_min = { -1.0e3, -1.0e3, -1.0e3}, cube_max = {1.0e3, 1.0e3, 1.0e3};

		if (mk_rpp(wdbp, "cube.s", cube_min, cube_max))
		    bu_bomb("mk_rpp failed");

		const point_t ground_min = { -15.0e3, -15.0e3, -1.0e3}, ground_max = {15.0e3, 15.0e3, 1.0e3};

		if (mk_rpp(wdbp, "ground.s", ground_min, ground_max))
		    bu_bomb("mk_rpp failed");
	    }

	    {
		mat_t cube_matrix = MAT_INIT_IDN;
		cube_matrix[MDZ] = 50.0e3;

		wmember members;
		BU_LIST_INIT(&members.l);
		mk_addmember("cube.s", &members.l, cube_matrix, WMOP_UNION);

		if (mk_comb(wdbp, "cube.r", &members.l, true, NULL, NULL, NULL,
			    0, 0, 0, 0, false, false, false))
		    bu_bomb("mk_comb() failed");
	    }

	    if (db5_update_attribute("cube.r", "simulate::angular_velocity",
			"<2.0, -1.0, 3.0>", ged_instance.dbip))
		bu_bomb("db5_update_attribute() failed");

	    if (db5_update_attribute("cube.r", "simulate::type", "region",
			ged_instance.dbip))
		bu_bomb("db5_update_attribute() failed");

	    if (mk_comb1(wdbp, "ground.r", "ground.s", true))
		bu_bomb("mk_comb1() failed");

	    if (db5_update_attribute("ground.r", "simulate::type", "region",
			ged_instance.dbip))
		bu_bomb("db5_update_attribute() failed");

	    if (db5_update_attribute("ground.r", "simulate::mass", "0.0",
			ged_instance.dbip))
		bu_bomb("db5_update_attribute() failed");

	    {
		wmember members;
		BU_LIST_INIT(&members.l);
		mk_addmember("cube.r", &members.l, NULL, WMOP_UNION);
		mk_addmember("ground.r", &members.l, NULL, WMOP_UNION);

		if (mk_comb(wdbp, "scene.c", &members.l, false, NULL, NULL,
			    NULL, 0, 0, 0, 0, false, false, false))
		    bu_bomb("mk_comb() failed");
	    }

	    const char *argv[] = {"simulate", "scene.c", "10.0"};

	    if (BRLCAD_OK != ged_exec(&ged_instance, sizeof(argv) / sizeof(argv[0]), argv))
		bu_bomb("ged_simulate() failed");

	    mat_t cube_result = MAT_INIT_IDN;
	    path_matrix(*ged_instance.dbip, "/scene.c/cube.r", cube_result);
	    return matrix_finite(cube_result) && cube_result[MDZ] < 0.0;
	}


    static bool
	simulate_test()
	{
	    if (!test_nested_transform()) {
		bu_log("nested transform simulation test failed\n");
		return false;
	    }
	    if (!test_falling_cube()) {
		bu_log("falling cube simulation test failed\n");
		return false;
	    }
	    return true;
	}


}


int
main(int UNUSED(argc), const char **argv)
{
    bu_setprogname(argv[0]);
    return simulate_test() ? EXIT_SUCCESS : EXIT_FAILURE;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
