/*                   V I E W _ S E T S . C P P
 * BRL-CAD
 *
 * Copyright (c) 2020-2026 United States Government as represented by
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
/** @file view_sets.cpp
 *
 * Utility functions for operating on BRL-CAD view sets
 *
 */

#include "common.h"
#include <string.h>
#include "vmath.h"
#include "bu/log.h"
#include "bu/malloc.h"
#include "bu/str.h"
#include "bn/mat.h"
#include "bv/defines.h"
#include "bv/util.h"
#include "bv/view_sets.h"
#include "./bv_private.h"

static void
bv_set_detach_all_views(struct bview_set *s)
{
    if (!s || !s->i)
	return;

    for (size_t i = 0; i < BU_PTBL_LEN(&s->i->views); i++) {
	struct bview *v = (struct bview *)BU_PTBL_GET(&s->i->views, i);
	if (!v || v->vset != s)
	    continue;

	v->vset = NULL;
	v->independent = 1;
    }

    bu_ptbl_reset(&s->i->views);
}

void
bv_set_init(struct bview_set *s)
{
    BU_GET(s->i, struct bview_set_internal);
    BU_PTBL_INIT(&s->i->views);
    bu_ptbl_init(&s->i->shared_db_objs, 8, "db_objs init");
    bu_ptbl_init(&s->i->shared_view_objs, 8, "view_objs init");
    BU_LIST_INIT(&s->i->vlfree);
    /* init the solid list */
    BU_GET(s->i->free_scene_obj, struct bv_scene_obj);
    BU_LIST_INIT(&s->i->free_scene_obj->l);
}

void
bv_set_free(struct bview_set *s)
{
    if (!s || !s->i)
	return;

    bv_set_detach_all_views(s);
    bu_ptbl_free(&s->i->views);
    bu_ptbl_free(&s->i->shared_db_objs);
    bu_ptbl_free(&s->i->shared_view_objs);

    // TODO - replace free_scene_obj with bu_ptbl
    struct bv_scene_obj *sp, *nsp;
    sp = BU_LIST_NEXT(bv_scene_obj, &s->i->free_scene_obj->l);
    while (BU_LIST_NOT_HEAD(sp, &s->i->free_scene_obj->l)) {
	nsp = BU_LIST_PNEXT(bv_scene_obj, sp);
	BU_LIST_DEQUEUE(&((sp)->l));
	if (sp->s_free_callback)
	    (*sp->s_free_callback)(sp);
	if (sp->s_dlist_free_callback)
	    (*sp->s_dlist_free_callback)(sp);
	bu_ptbl_free(&sp->children);
	BU_PUT(sp, struct bv_scene_obj);
	sp = nsp;
    }
    BU_PUT(s->i->free_scene_obj, struct bv_scene_obj);
    BU_PUT(s->i, struct bview_set_internal);

    // TODO - clean up vlfree
}

void
bv_set_add_view(struct bview_set *s, struct bview *v){
    if (!s || !s->i || !v)
	return;

    if (v->vset && v->vset != s)
	bv_set_rm_view(v->vset, v);

    bu_ptbl_ins_unique(&s->i->views, (long *)v);

    v->vset = s;

    // By default, when we add a view to a set it is no longer considered
    // independent
    v->independent = 0;
}

static void
clear_view_draw_data(struct bv_scene_obj *s, struct bview *v)
{
    bv_clear_view_obj(s, v);
    for (size_t i = 0; i < BU_PTBL_LEN(&s->children); i++)
	clear_view_draw_data((struct bv_scene_obj *)BU_PTBL_GET(&s->children, i), v);
}

void
bv_set_rm_view(struct bview_set *s, struct bview *v)
{
    if (!s || !s->i)
	return;

    if (!v) {
	while (BU_PTBL_LEN(&s->i->views)) {
	    auto *view = (struct bview *)BU_PTBL_GET(&s->i->views, 0);
	    bv_set_rm_view(s, view);
	}
	return;
    }

    // View-local draw objects may still use this view's vlist pool.
    struct bu_ptbl *objects[] = {&s->i->shared_db_objs, &s->i->shared_view_objs,
	v->gv_objs.db_objs, v->gv_objs.view_objs};
    for (auto *table : objects) {
	if (!table)
	    continue;
	for (size_t i = 0; i < BU_PTBL_LEN(table); i++)
	    clear_view_draw_data((struct bv_scene_obj *)BU_PTBL_GET(table, i), v);
    }

    bu_ptbl_rm(&s->i->views, (long int *)v);

    if (v->vset != s)
	return;

    v->vset = NULL;

    // By default, when we remove a view from a set it is considered
    // independent
    v->independent = 1;
}


struct bu_ptbl *
bv_set_views(struct bview_set *s){
    if (!s || !s->i)
	return NULL;

    return &s->i->views;
}

struct bview *
bv_set_find_view(struct bview_set *s, const char *vname)
{
    struct bview *v = NULL;
    if (!s || !s->i || !vname)
	return NULL;

    for (size_t i = 0; i < BU_PTBL_LEN(&s->i->views); i++) {
	struct bview *tv = (struct bview *)BU_PTBL_GET(&s->i->views, i);
	if (BU_STR_EQUAL(bu_vls_cstr(&tv->gv_name), vname)) {
	    v = tv;
	    break;
	}
    }

    return v;
}

struct bv_scene_obj *
bv_set_fsos(struct bview_set *s)
{
    if (!s || !s->i)
	return NULL;

    return s->i->free_scene_obj;
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
