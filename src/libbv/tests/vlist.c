/*                              V L I S T . C
 * BRL-CAD
 *
 * Copyright (c) 2019-2026 United States Government as represented by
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

 /* the program will test if the function bv_vlist_cmd_cnt() in vlist.c works fine
  * the function bv_vlist_cmd_cnt() calculates the number of commands in a vlist so
  * we will try all possible cases like empty list and list with different lengths and
  * list which needs more than one chunk of memory so here we will send the lengthe of the
  * the list and construct it inside bv_vlist.c and compare
  * the results with expected result from bv_vlist_cmd_cnt(), the <args> format is as follows : expected_result
  */

#include "common.h"

#include <string.h>
#include "bu.h"
#include "bv.h"

static int
vlist_dispmode_test(void)
{
    int ret = 1;
    point_t pt = VINIT_ZERO;
    struct bview view;
    bv_init(&view, NULL);

    struct bv_scene_obj *sp = bv_obj_get(&view, BV_LOCAL_OBJS);
    if (!sp || sp->s_displayobj != BV_DISP_NONE)
	goto done;

    /* DISPLAY_MAT alone must not set BV_DISP_POINT on fallthrough */
    BV_VLIST_SET_DISP_MAT(sp->vlfree, &sp->s_vlist, pt);
    BV_VLIST_SET_MODEL_MAT(sp->vlfree, &sp->s_vlist);
    if (bv_scene_obj_bound(sp, &view) != 1 ||
	sp->s_displayobj != BV_DISP_MAT)
	goto done;

    BV_ADD_VLIST(sp->vlfree, &sp->s_vlist, pt, BV_VLIST_POINT_DRAW);
    if (bv_scene_obj_bound(sp, &view) != 1 ||
	sp->s_displayobj != (BV_DISP_MAT | BV_DISP_POINT))
	goto done;

    BV_FREE_VLIST(sp->vlfree, &sp->s_vlist);
    if (bv_scene_obj_bound(sp, &view) != 0 ||
	sp->s_displayobj != BV_DISP_NONE)
	goto done;

    BV_ADD_VLIST(sp->vlfree, &sp->s_vlist, pt, BV_VLIST_POINT_DRAW);
    if (bv_scene_obj_bound(sp, &view) != 1 ||
	sp->s_displayobj != BV_DISP_POINT)
	goto done;

    bv_obj_put(sp);
    sp = bv_obj_get(&view, BV_LOCAL_OBJS);
    if (!sp || sp->s_displayobj != BV_DISP_NONE)
	goto done;

    ret = 0;

done:
    if (sp)
	bv_obj_put(sp);
    bv_vlist_cleanup(&view.gv_objs.gv_vlfree);
    bv_free(&view);
    return ret;
}

static int
vlist_replace_test(void)
{
    struct bview view;
    const char *name = "replace";
    point_t pt = VINIT_ZERO;
    int ret = 1;
    bv_init(&view, NULL);
    struct bu_list *pool = &view.gv_objs.gv_vlfree;
    struct bv_vlblock *block = bv_vlblock_init(pool, 2);
    struct bv_scene_obj *group = bv_vlblock_obj(block, &view, name);
    if (!group)
	goto done;

    /* A named overlay is reused on the next draw, even if the first
     * drawing was empty.  Its new children must inherit the view. */
    bu_vls_strcpy(&group->s_name, name);
    BV_ADD_VLIST(pool, &block->head[0], pt, BV_VLIST_POINT_DRAW);
    if (bv_vlblock_obj(block, &view, name) != group || group->s_v != &view ||
	    BU_PTBL_LEN(&group->children) != 1)
	goto done;
    {
	struct bv_scene_obj *child = (struct bv_scene_obj *)BU_PTBL_GET(&group->children, 0);
	if (child && child->s_v == &view)
	    ret = 0;
    }

done:
    if (group)
	bv_obj_put(group);
    bv_vlblock_free(block);
    bv_vlist_cleanup(pool);
    bv_free(&view);
    return ret;
}

int
vlist_main(int argc, char* argv[])
{
    point_t ptzero = VINIT_ZERO;
    struct bu_list head;
    struct bu_list vlfree;
    size_t cmd_cnt_length = 0;
    int expected_length = 0;

    if (argc < 2) {
	bu_exit(1, "ERROR: input format is test_args [%s]\n", argv[0]);
    }
    if (BU_STR_EQUAL(argv[1], "replace"))
	return vlist_replace_test();
    if (BU_STR_EQUAL(argv[1], "dispmode")) {
	return vlist_dispmode_test();
    }

    sscanf(argv[1], "%d", &expected_length);

    BU_LIST_INIT(&head);
    BU_LIST_INIT(&vlfree);
    if (expected_length < 0 || expected_length > INT_MAX - 1) {
	return (int)bv_vlist_cmd_cnt(NULL);
    }

    for (int i = 0; i < expected_length; i++) {
	BV_ADD_VLIST(&vlfree, &head, ptzero, BV_VLIST_LINE_DRAW);
    }

    cmd_cnt_length = bv_vlist_cmd_cnt((struct bv_vlist*) & head);

    return !((size_t)expected_length == cmd_cnt_length);
}


/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
