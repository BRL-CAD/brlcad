/*                     B O T _ P L O T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */

#include "common.h"

#include <cstring>
#include <initializer_list>

#include "bu.h"
#include "ged.h"
#include "rt/geom.h"
#include "wdb.h"

static int failures = 0;

#define CHECK(_condition, _message) do { \
    if (!(_condition)) { \
	bu_log("FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (_message)); \
	++failures; \
    } \
} while (0)

static bool
write_fixture(const char *path)
{
    struct rt_wdb *writer = wdb_fopen(path);
    if (!writer)
	return false;

    fastf_t vertices[] = {0, 0, 0, 10, 0, 0, 0, 10, 0};
    int faces[] = {0, 1, 2};
    fastf_t thickness[] = {2};
    fastf_t normals[] = {0, 0, 1, 0, 0, 1, 0, 0, 1};
    int face_normals[] = {0, 1, 2};
    fastf_t uvs[] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    int face_uvs[] = {0, 1, 2};
    struct bu_bitv *face_mode = bu_bitv_new(1);
    unsigned char flags = RT_BOT_HAS_SURFACE_NORMALS | RT_BOT_USE_NORMALS |
	RT_BOT_HAS_TEXTURE_UVS;
    int ret = mk_bot_w_normals_and_uvs(writer, "triangle.bot", RT_BOT_PLATE,
	RT_BOT_CCW, flags, 3, 1, vertices, faces, thickness, face_mode,
	3, normals, face_normals, 3, uvs, face_uvs);
    bu_bitv_free(face_mode);
    db_close(writer->dbip);
    return ret == 0;
}

static size_t
vlist_command_count(struct ged *gedp)
{
    size_t count = 0;
    struct bu_list *head = (struct bu_list *)ged_dl(gedp);
    struct display_list *display;
    for (BU_LIST_FOR(display, display_list, head)) {
	struct bv_scene_obj *object;
	for (BU_LIST_FOR(object, bv_scene_obj, &display->dl_head_scene_obj)) {
	    struct bv_vlist *vlist;
	    for (BU_LIST_FOR(vlist, bv_vlist, &object->s_vlist))
		count += vlist->nused;
	}
    }
    return count;
}

static void
run_plot(struct ged *gedp, const char *type)
{
    const char *command[] = {"bot", "plot", "triangle.bot", type};
    CHECK(ged_exec_bot(gedp, 4, command) == BRLCAD_OK, type);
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

    const char *face[] = {"bot", "plot", "triangle.bot", "F", "0"};
    CHECK(ged_exec_bot(gedp, 5, face) == BRLCAD_OK, "crosshatched face plot failed");
    CHECK(vlist_command_count(gedp) >= 18, "face plot did not emit crosshatching");

    const char *legacy[] = {"bot", "plot", "triangle.bot", "0"};
    CHECK(ged_exec_bot(gedp, 4, legacy) == BRLCAD_OK, "legacy face plot syntax failed");

    for (const char *type : {"E", "V", "FN", "N", "P", "UV"})
	run_plot(gedp, type);

    const char *invalid[] = {"bot", "plot", "triangle.bot", "F", "1"};
    CHECK(ged_exec_bot(gedp, 5, invalid) == BRLCAD_ERROR,
	"out-of-range face index was accepted");

    const char *edge_info[] = {"bot", "info", "triangle.bot", "E", "0"};
    CHECK(ged_exec_bot(gedp, 5, edge_info) == BRLCAD_OK,
	"edge information failed");
    CHECK(std::strstr(bu_vls_cstr(gedp->ged_result_str), "E[0]:") != NULL,
	"edge information omitted its edge identifier");

    const char *pick_help[] = {"bot", "-h", "pick"};
    CHECK(ged_exec_bot(gedp, 3, pick_help) == BRLCAD_OK,
	"pick help failed");
    CHECK(std::strstr(bu_vls_cstr(gedp->ged_result_str),
	"pick <objname>") != NULL, "pick help still advertises object-first syntax");

    gedp->new_cmd_forms = 1;
    run_plot(gedp, "V");

    ged_close(gedp);
    bu_file_delete(argv[1]);
    return failures ? 1 : 0;
}
