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
 * Checks that each bot check defect test reports its own kind of defect
 * and no other, and that visualizing the result draws the defects.
 */

#include "common.h"

#include <cstring>
#include <string>
#include <vector>

#include "bu/app.h"
#include "bu/file.h"
#include "bu/log.h"
#include "bu/str.h"
#include "bv/vlist.h"
#include "ged.h"
#include "raytrace.h"
#include "wdb.h"

static const size_t VERTICES_PER_FACE = 3;

/* Color of the defects in a visualization when -C is not given. */
static const unsigned char default_color[3] = {255, 255, 0};

/* A mesh and the number of edges each test should find defective.  For
 * degen_faces, that is the number of distinct edges on the degenerate faces. */
struct mesh_case {
    const char *name;
    std::vector<int> faces;
    size_t flipped_edges;
    size_t open_edges;
    size_t extra_edges;
    size_t degen_faces;
};

static const std::vector<mesh_case> mesh_cases = {
    {"closed.bot", {0, 2, 1,  0, 1, 3,  1, 2, 3,  0, 3, 2}, 0, 0, 0, 0},
    /* first face reversed */
    {"flipped.bot", {0, 1, 2,  0, 1, 3,  1, 2, 3,  0, 3, 2}, 3, 0, 0, 0},
    /* last face missing */
    {"open.bot", {0, 2, 1,  0, 1, 3,  1, 2, 3}, 0, 3, 0, 0},
    /* additional face attached to edge 0-1; its other two edges are open */
    {"fin.bot", {0, 2, 1,  0, 1, 3,  1, 2, 3,  0, 3, 2,  0, 1, 4}, 0, 2, 1, 0},
    /* additional face collapsed onto edge 0-1; its edge 0-0 is open */
    {"degen.bot", {0, 2, 1,  0, 1, 3,  1, 2, 3,  0, 3, 2,  0, 0, 1}, 0, 1, 1, 2}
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
		vertices.size() / ELEMENTS_PER_POINT, faces.size() / VERTICES_PER_FACE,
		vertices.data(), faces.data(), NULL, NULL) != 0)
	    written = false;
    }
    /* A missing vertex must not prevent drawing the remaining edges. */
    int mixed[] = {0, 2, 1, 0, 1, 3, 1, 2, 3, 0, 1, 5};
    if (mk_bot(writer, "mixed.bot", RT_BOT_SURFACE, RT_BOT_UNORIENTED, 0,
	    vertices.size() / ELEMENTS_PER_POINT, sizeof(mixed) / sizeof(mixed[0]) / VERTICES_PER_FACE,
	    vertices.data(), mixed, NULL, NULL) != 0)
	written = false;
    db_close(writer->dbip);
    return written;
}

/* Count the edges a visualized test drew in the default defect color. */
static size_t
drawn_defects(struct ged *gedp, const std::string &drawing)
{
    size_t count = 0;
    struct bu_list *head = (struct bu_list *)ged_dl(gedp);
    struct display_list *display;
    for (BU_LIST_FOR(display, display_list, head)) {
	if (std::string(bu_vls_cstr(&display->dl_path)).compare(0, drawing.size(), drawing) != 0)
	    continue;
	struct bv_scene_obj *object;
	for (BU_LIST_FOR(object, bv_scene_obj, &display->dl_head_scene_obj)) {
	    if (std::memcmp(object->s_color, default_color, sizeof(default_color)) != 0)
		continue;
	    struct bv_vlist *vlist;
	    for (BU_LIST_FOR(vlist, bv_vlist, &object->s_vlist)) {
		for (size_t i = 0; i < vlist->nused; i++) {
		    if (vlist->cmd[i] == BV_VLIST_LINE_DRAW)
			++count;
		}
	    }
	}
    }
    return count;
}

static int
check_result(struct ged *gedp, std::vector<const char *> command, size_t defects)
{
    const char *expected = defects ? "1" : "0";
    const int ret = ged_exec_bot(gedp, (int)command.size(), command.data());
    const char *result = bu_vls_cstr(gedp->ged_result_str);
    if (ret == BRLCAD_OK && BU_STR_EQUAL(result, expected))
	return 0;

    for (const char *word : command)
	bu_log("%s ", word);
    bu_log("FAIL: returned %d with \"%s\", expected \"%s\"\n", ret, result, expected);
    return 1;
}

static int
check_mesh(struct ged *gedp, const char *test, const char *name, size_t defects)
{
    int failures = check_result(gedp, {"bot", "check", test, name}, defects);
    failures += check_result(gedp, {"bot", "-V", "check", test, name}, defects);

    const size_t drawn = drawn_defects(gedp, std::string(name) + "_" + test);
    if (drawn != defects) {
	bu_log("FAIL: bot -V check %s %s drew %zu defects, expected %zu\n",
	    test, name, drawn, defects);
	++failures;
    }
    return failures;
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
    gedp->new_cmd_forms = 0;

    int failures = 0;
    for (const mesh_case &mesh : mesh_cases) {
	failures += check_mesh(gedp, "flipped_edges", mesh.name, mesh.flipped_edges);
	failures += check_mesh(gedp, "open_edges", mesh.name, mesh.open_edges);
	failures += check_mesh(gedp, "extra_edges", mesh.name, mesh.extra_edges);
	failures += check_mesh(gedp, "degen_faces", mesh.name, mesh.degen_faces);
    }

    failures += check_result(gedp, {"bot", "-V", "check", "solid", "mixed.bot"}, 0);
    if (drawn_defects(gedp, "mixed.bot_non_solid_ue") != 3) {
	bu_log("FAIL: expected three drawable boundary edges on mixed.bot\n");
	++failures;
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
