/*                 R E G R E S S _ G R A P H . C P P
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

#include <set>
#include <string>

#include "bu/app.h"
#include "bu/file.h"
#include "bu/log.h"
#include "ged.h"
#include "raytrace.h"
#include "wdb.h"
#include "../../src/libbu/json.hpp"

static int
create_database(const char *filename)
{
    struct rt_wdb *wdbp = wdb_fopen(filename);
    if (!wdbp) return BRLCAD_ERROR;

    point_t left = VINIT_ZERO;
    point_t right = VINIT_ZERO;
    right[X] = 20.0;
    if (mk_sph(wdbp, "left.s", left, 10.0) != 0 ||
	    mk_sph(wdbp, "right.s", right, 10.0) != 0) {
	db_close(wdbp->dbip);
	return BRLCAD_ERROR;
    }

    struct bu_list members;
    BU_LIST_INIT(&members);
    mk_addmember("left.s", &members, NULL, WMOP_UNION);
    mk_addmember("right.s", &members, NULL, WMOP_SUBTRACT);
    int result = mk_comb(wdbp, "result.r", &members, 1, NULL, NULL, NULL,
	    0, 0, 0, 0, 0, 0, 0);
    db_close(wdbp->dbip);
    return result == 0 ? BRLCAD_OK : BRLCAD_ERROR;
}

int
main(int argc, char **argv)
{
    (void)argc;
    bu_setprogname(argv[0]);
    const char *filename = "regress_graph.g";
    bu_file_delete(filename);

    if (create_database(filename) != BRLCAD_OK) {
	bu_log("regress_graph: failed to create test database\n");
	return 1;
    }

    struct ged *gedp = ged_open("db", filename, 1);
    if (!gedp) {
	bu_log("regress_graph: failed to open test database\n");
	bu_file_delete(filename);
	return 1;
    }

    const char *command[] = {"graph", "--format", "json", "--skip-routing"};
    int status = ged_exec(gedp, 4, command);
    std::string output = bu_vls_cstr(gedp->ged_result_str);
    ged_close(gedp);
    bu_file_delete(filename);

    if (status != BRLCAD_OK) {
	bu_log("regress_graph: graph command failed: %s\n", output.c_str());
	return 1;
    }

    try {
	nlohmann::json layout = nlohmann::json::parse(output);
	if (layout.at("schema") != "brlcad.graph.layout" ||
		layout.at("version") != 1 || layout.at("nodes").size() != 3 ||
		layout.at("edges").size() != 2) {
	    bu_log("regress_graph: unexpected layout schema or record counts\n");
	    return 1;
	}

	std::set<std::string> names;
	for (const auto &node : layout.at("nodes")) {
	    names.insert(node.at("name").get<std::string>());
	}
	if (names != std::set<std::string>({"left.s", "result.r", "right.s"})) {
	    bu_log("regress_graph: unexpected graph node names\n");
	    return 1;
	}

	std::set<std::string> operations;
	for (const auto &edge : layout.at("edges")) {
	    operations.insert(edge.at("operation").get<std::string>());
	}
	if (!operations.count("union") || !operations.count("subtraction")) {
	    bu_log("regress_graph: boolean edge operations were not preserved\n");
	    return 1;
	}
    } catch (const std::exception &error) {
	bu_log("regress_graph: invalid JSON result: %s\n", error.what());
	return 1;
    }

    bu_log("regress_graph: PASS\n");
    return 0;
}
