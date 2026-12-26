/*                     B O T _ C H E C K . C P P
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
/** @file bot_check.cpp
 *
 * Checks that each bot check edge test reports its own kind of defect
 * and no other.
 */

#include "common.h"

#include "bu/app.h"
#include "bu/file.h"
#include "bu/log.h"
#include "bu/str.h"
#include "ged.h"
#include "raytrace.h"
#include "wdb.h"

#include <vector>

struct mesh_case {
    const char *name;
    std::vector<int> faces;
    const char *flipped_edges;
    const char *open_edges;
    const char *extra_edges;
};

static const std::vector<mesh_case> mesh_cases = {
    {"closed.bot", {0, 2, 1,  0, 1, 3,  1, 2, 3,  0, 3, 2}, "0", "0", "0"},
    /* first face reversed */
    {"flipped.bot", {0, 1, 2,  0, 1, 3,  1, 2, 3,  0, 3, 2}, "1", "0", "0"},
    /* last face missing */
    {"open.bot", {0, 2, 1,  0, 1, 3,  1, 2, 3}, "0", "1", "0"},
    /* additional face attached to edge 0-1; its other two edges are open */
    {"fin.bot", {0, 2, 1,  0, 1, 3,  1, 2, 3,  0, 3, 2,  0, 1, 4}, "0", "1", "1"}
};

static bool
write_fixture(const char *path)
{
    struct rt_wdb *writer = wdb_fopen(path);
    if (!writer)
	return false;

    std::vector<fastf_t> vertices = {
	0, 0, 0,  1, 0, 0,  0, 1, 0,  0, 0, 1,  0, -1, -1
    };
    bool written = true;
    for (const mesh_case &mesh : mesh_cases) {
	std::vector<int> faces = mesh.faces;
	if (mk_bot(writer, mesh.name, RT_BOT_SURFACE, RT_BOT_UNORIENTED, 0,
		vertices.size() / ELEMENTS_PER_POINT, faces.size() / 3,
		vertices.data(), faces.data(), NULL, NULL) != 0)
	    written = false;
    }
    db_close(writer->dbip);
    return written;
}

static int
check_edges(struct ged *gedp, const char *test, const char *name, const char *expected)
{
    const char *command[] = {"bot", "check", test, name};
    const int ret = ged_exec_bot(gedp, 4, command);
    const char *result = bu_vls_cstr(gedp->ged_result_str);
    if (ret == BRLCAD_OK && BU_STR_EQUAL(result, expected))
	return 0;

    bu_log("FAIL: bot check %s %s returned %d with \"%s\", expected \"%s\"\n",
	test, name, ret, result, expected);
    return 1;
}

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 2 || !write_fixture(argv[1]))
	return 1;

    struct ged *gedp = ged_open("db", argv[1], 1);
    if (!gedp)
	return 1;

    int failures = 0;
    for (const mesh_case &mesh : mesh_cases) {
	failures += check_edges(gedp, "flipped_edges", mesh.name, mesh.flipped_edges);
	failures += check_edges(gedp, "open_edges", mesh.name, mesh.open_edges);
	failures += check_edges(gedp, "extra_edges", mesh.name, mesh.extra_edges);
    }

    ged_close(gedp);
    bu_file_delete(argv[1]);
    return failures ? 1 : 0;
}

// Local Variables:
// mode: C++
// tab-width: 8
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8 cino=N-s
