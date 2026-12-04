/*                 L A B E L S . C P P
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

#include <cstdio>
#include <cstring>

#include "bu/app.h"
#include "bu/file.h"
#include "bu/log.h"
#include "bu/str.h"
#include "bv/tcl_data.h"
#include "ged.h"
#include "nmg.h"
#include "wdb.h"


static void
request_refresh(void *data)
{
    ++*static_cast<size_t *>(data);
}


static bool
create_fixture(const char *path)
{
    struct rt_wdb *writer = wdb_fopen(path);
    if (!writer)
	return false;
    struct model *model = nmg_mm();
    struct nmgregion *region = nmg_mrsv(model);
    struct shell *shell = BU_LIST_FIRST(shell, &region->s_hd);
    struct vertex *vertices[3] = { NULL, NULL, NULL };
    struct vertex **corners[] = { &vertices[0], &vertices[1], &vertices[2] };
    struct faceuse *face = nmg_cmface(shell, corners, 3);
    nmg_vertex_g(vertices[0], 0, 0, 0);
    nmg_vertex_g(vertices[1], 1, 0, 0);
    nmg_vertex_g(vertices[2], 0, 1, 0);
    if (nmg_fu_planeeqn(face, &writer->wdb_tol) != 0) {
	nmg_km(model);
	db_close(writer->dbip);
	return false;
    }
    nmg_region_a(region, &writer->wdb_tol);
    const int status = mk_nmg(writer, "triangle.nmg", model);
    db_close(writer->dbip);
    return status == 0;
}


static bool
has_labels(struct ged *gedp, const char *prefix)
{
    struct bu_list *head = reinterpret_cast<struct bu_list *>(ged_dl(gedp));
    struct display_list *display;
    for (BU_LIST_FOR(display, display_list, head)) {
	if (bu_strncmp(bu_vls_cstr(&display->dl_path), prefix, std::strlen(prefix)) != 0)
	    continue;
	struct bv_scene_obj *object;
	for (BU_LIST_FOR(object, bv_scene_obj, &display->dl_head_scene_obj)) {
	    if (!BU_LIST_IS_EMPTY(&object->s_vlist))
		return true;
	}
    }
    return false;
}


int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 1)
	return 1;
    char path[MAXPATHLEN] = {0};
    FILE *file = bu_temp_file(path, sizeof(path));
    if (!file)
	return 1;
    std::fclose(file);
    if (!create_fixture(path)) {
	bu_file_delete(path);
	return 1;
    }
    struct ged *gedp = ged_open("db", path, 1);
    if (!gedp) {
	bu_file_delete(path);
	return 1;
    }
    gedp->new_cmd_forms = 0;
    const char *draw[] = { "draw", "triangle.nmg" };
    int result = 0;
    if (ged_exec(gedp, 2, draw) != BRLCAD_OK || gedp->ged_gvp->dmp) {
	bu_log("Could not draw the label fixture without a display manager\n");
	result = 1;
    } else {
	size_t refreshes = 0;
	gedp->ged_refresh_handler = request_refresh;
	gedp->ged_refresh_clientdata = &refreshes;
	const char *labelvert[] = { "labelvert", "triangle.nmg" };
	const char *labelface[] = { "labelface", "triangle.nmg" };
	if (ged_exec(gedp, 2, labelvert) != BRLCAD_OK || refreshes != 1 ||
	    !has_labels(gedp, "_LABELVERT_") ||
	    ged_exec(gedp, 2, labelface) != BRLCAD_OK || refreshes != 2 ||
	    !has_labels(gedp, "_LABELFACE_")) {
	    bu_log("Label geometry or refresh notification failed: %s\n", bu_vls_cstr(gedp->ged_result_str));
	    result = 1;
	}
	gedp->ged_refresh_handler = NULL;
	gedp->ged_refresh_clientdata = NULL;
    }
    ged_close(gedp);
    bu_file_delete(path);
    return result;
}


/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
