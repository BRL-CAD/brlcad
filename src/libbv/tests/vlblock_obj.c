/*                     V L B L O C K _ O B J . C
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

#include "bu/log.h"
#include "bu/str.h"
#include "bv.h"

int
vlblock_obj_main(int UNUSED(argc), char *UNUSED(argv[]))
{
    struct bview view = {0};
    struct bu_list vlfree;
    struct bv_scene_obj *original = NULL;
    const char *name = "analysis-plot";
    const size_t color_counts[] = {1, 3, 2, 0, 1};
    int failures = 0;

    bv_init(&view, NULL);
    BU_LIST_INIT(&vlfree);

    /* Growing, shrinking, and clearing the plot must replace its geometry
     * without accumulating objects or losing the owning view. */
    for (size_t pass = 0; pass < sizeof(color_counts)/sizeof(color_counts[0]); pass++) {
	struct bv_vlblock *block = bv_vlblock_init(&vlfree, 3);
	struct bv_scene_obj *object;
	for (size_t color = 0; color < color_counts[pass]; color++) {
	    struct bu_list *lines = bv_vlblock_find(block, (int)color, 0, 0);
	    point_t start = {0.0, 0.0, 0.0};
	    point_t end = {1.0, 0.0, 0.0};
	    BV_ADD_VLIST(&vlfree, lines, start, BV_VLIST_LINE_MOVE);
	    BV_ADD_VLIST(&vlfree, lines, end, BV_VLIST_LINE_DRAW);
	}
	object = bv_vlblock_obj(block, &view, name);
	bv_vlblock_free(block);
	if (!original) original = object;
	if (!object || object != original || object != bv_find_obj(&view, name) ||
	    object->s_v != &view || !BU_STR_EQUAL(bu_vls_cstr(&object->s_name), name) ||
	    BU_PTBL_LEN(view.gv_objs.view_objs) != 1 ||
	    BU_PTBL_LEN(&object->children) != color_counts[pass]) {
	    bu_log("Plot replacement %zu lost its identity, view, or child count\n", pass);
	    failures++;
	    break;
	}
	for (size_t child = 0; child < BU_PTBL_LEN(&object->children); child++) {
	    struct bv_scene_obj *line = (struct bv_scene_obj *)BU_PTBL_GET(&object->children, child);
	    if (line->s_v != &view || bv_vlist_cmd_cnt((struct bv_vlist *)&line->s_vlist) != 2) {
		bu_log("Plot replacement %zu has stale child geometry or view\n", pass);
		failures++;
	    }
	}
    }

    if (original) bv_obj_put(original);
    bv_vlist_cleanup(&vlfree);
    bv_vlist_cleanup(&view.gv_objs.gv_vlfree);
    bv_free(&view);
    return failures ? 1 : 0;
}

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
