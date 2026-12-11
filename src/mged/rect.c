/*                          R E C T . C
 * BRL-CAD
 *
 * Copyright (c) 1998-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file mged/rect.c
 *
 * Routines to implement MGED's rubber band rectangle capability.
 *
 */

#include "common.h"

#include <math.h>

#include "vmath.h"
#include "ged.h"
#include "dm.h"
#include "./mged.h"
#include "./mged_dm.h"

static void adjust_rect_for_zoom(struct mged_state *);

struct _rubber_band default_rubber_band = {
    /* rb_rc */		1,
    /* rb_active */	0,
    /* rb_draw */	0,
    /* rb_linewidth */	0,
    /* rb_linestyle */	's',
    /* rb_pos */	{ 0, 0 },
    /* rb_dim */	{ 0, 0 },
    /* rb_x */		0.0,
    /* rb_y */		0.0,
    /* rb_width */	0.0,
    /* rb_height */	0.0
};


#define RB_O(_m) bu_offsetof(struct _rubber_band, _m)
struct bu_structparse rubber_band_vparse[] = {
    {"%d",	1, "draw",	RB_O(rb_draw),		rb_set_dirty_flag, NULL, NULL },
    {"%d",	1, "linewidth",	RB_O(rb_linewidth),	rb_set_dirty_flag, NULL, NULL },
    {"%c",	1, "linestyle",	RB_O(rb_linestyle),	rb_set_dirty_flag, NULL, NULL },
    {"%d",	2, "pos",	RB_O(rb_pos),		set_rect, NULL, NULL },
    {"%d",	2, "dim",	RB_O(rb_dim),		set_rect, NULL, NULL },
    {"",	0, (char *)0,	0,			BU_STRUCTPARSE_FUNC_NULL, NULL, NULL }
};


static struct bv_interactive_rect_state *
mged_rect_sync(struct mged_dm *m_dmp)
{
    struct _rubber_band *rb = m_dmp->dm_rubber_band;
    struct bview *view = m_dmp->dm_view_state->vs_gvp;
    struct bv_interactive_rect_state *rect = &view->gv_s->gv_rect;

    rect->active = rb->rb_active;
    rect->draw = rb->rb_draw;
    dm_set_fb_refresh_rect(m_dmp->dm_dmp, !m_dmp->dm_mged_variables->mv_fb_all);
    rect->line_width = rb->rb_linewidth;
    rect->line_style = (rb->rb_linestyle == 'd') ? 1 : 0;
    V2MOVE(rect->pos, rb->rb_pos);
    V2MOVE(rect->dim, rb->rb_dim);
    rect->x = rb->rb_x;
    rect->y = rb->rb_y;
    rect->width = rb->rb_width;
    rect->height = rb->rb_height;
    VMOVE(rect->bg, m_dmp->dm_color_scheme->cs_bg);
    VMOVE(rect->color, m_dmp->dm_color_scheme->cs_rubber_band);
    rect->cdim[X] = dm_get_width(m_dmp->dm_dmp);
    rect->cdim[Y] = dm_get_height(m_dmp->dm_dmp);
    rect->aspect = dm_get_aspect(m_dmp->dm_dmp);
    return rect;
}


void
rb_set_dirty_flag(const struct bu_structparse *UNUSED(sdp),
		  const char *UNUSED(name),
		  void *UNUSED(base),
		  const char *UNUSED(value),
		  void *data)
{
    struct mged_state *s = (struct mged_state *)data;
    MGED_CK_STATE(s);
    for (size_t di = 0; di < BU_PTBL_LEN(&active_dm_set); di++) {
	struct mged_dm *m_dmp = (struct mged_dm *)BU_PTBL_GET(&active_dm_set, di);
	if (m_dmp->dm_rubber_band == rubber_band) {
	    (void)mged_rect_sync(m_dmp);
	    m_dmp->dm_dirty = 1;
	    dm_set_dirty(m_dmp->dm_dmp, 1);
	}
    }
}


/*
 * Given position and dimensions in normalized view coordinates, calculate
 * position and dimensions in image coordinates.
 */
void
rect_view2image(struct mged_state *s)
{
    int width;
    width = dm_get_width(DMP);
    rubber_band->rb_pos[X] = dm_Normal2Xx(DMP, rubber_band->rb_x);
    rubber_band->rb_pos[Y] = dm_get_height(DMP) - dm_Normal2Xy(DMP, rubber_band->rb_y, 1);
    rubber_band->rb_dim[X] = rubber_band->rb_width * (fastf_t)width * 0.5;
    rubber_band->rb_dim[Y] = rubber_band->rb_height * (fastf_t)width * 0.5;
}


/*
 * Given position and dimensions in image coordinates, calculate
 * position and dimensions in normalized view coordinates.
 */
void
rect_image2view(struct mged_state *s)
{
    int width = dm_get_width(DMP);
    rubber_band->rb_x = dm_Xx2Normal(DMP, rubber_band->rb_pos[X]);
    rubber_band->rb_y = dm_Xy2Normal(DMP, dm_get_height(DMP) - rubber_band->rb_pos[Y], 1);
    rubber_band->rb_width = rubber_band->rb_dim[X] * 2.0 / (fastf_t)width;
    rubber_band->rb_height = rubber_band->rb_dim[Y] * 2.0 / (fastf_t)width;
}


void
set_rect(const struct bu_structparse *sdp,
	 const char *name,
	 void *base,
	 const char *value,
	 void *data)
{
    struct mged_state *s = (struct mged_state *)data;
    MGED_CK_STATE(s);
    rect_image2view(s);
    rb_set_dirty_flag(sdp, name, base, value, data);
}


/*
 * Adjust the rubber band to have the same aspect ratio as the window.
 */
static void
adjust_rect_for_zoom(struct mged_state *s)
{
    fastf_t width, height;

    if (rubber_band->rb_width >= 0.0)
	width = rubber_band->rb_width;
    else
	width = -rubber_band->rb_width;

    if (rubber_band->rb_height >= 0.0)
	height = rubber_band->rb_height;
    else
	height = -rubber_band->rb_height;

    if (width >= height) {
	if (rubber_band->rb_height >= 0.0)
	    rubber_band->rb_height = width / dm_get_aspect(DMP);
	else
	    rubber_band->rb_height = -width / dm_get_aspect(DMP);
    } else {
	if (rubber_band->rb_width >= 0.0)
	    rubber_band->rb_width = height * dm_get_aspect(DMP);
	else
	    rubber_band->rb_width = -height * dm_get_aspect(DMP);
    }
}


void
draw_rect(struct mged_state *s)
{
    if (ZERO(rubber_band->rb_width) &&
	ZERO(rubber_band->rb_height))
	return;

    if (rubber_band->rb_active && mged_variables->mv_mouse_behavior == 'z')
	adjust_rect_for_zoom(s);

    dm_draw_rect(DMP, mged_rect_sync(s->mged_curr_dm));
}


void
paint_rect_area(struct mged_state *s)
{
    struct bv_interactive_rect_state *rect = mged_rect_sync(s->mged_curr_dm);
    (void)dm_refresh_rect(DMP, rect);
}


void
rt_rect_area(struct mged_state *s)
{
    if (ZERO(rubber_band->rb_width) &&
	ZERO(rubber_band->rb_height))
	return;

    (void)mged_rect_sync(s->mged_curr_dm);
    s->gedp->ged_gvp = view_state->vs_gvp;
    s->gedp->ged_gvp->dmp = (void *)DMP;
    const char *av[] = {"ert", "--rect", NULL};
    if (ged_exec_ert(s->gedp, 2, av) != BRLCAD_OK)
	Tcl_AppendResult(s->interp, bu_vls_cstr(s->gedp->ged_result_str), NULL);
}

void
zoom_rect_area(struct mged_state *s)
{
    if (ZERO(rubber_band->rb_width) &&
	ZERO(rubber_band->rb_height))
	return;

    (void)mged_rect_sync(s->mged_curr_dm);
    s->gedp->ged_gvp = view_state->vs_gvp;
    s->gedp->ged_gvp->dmp = (void *)DMP;
    const char *av[] = {"view", "rect", "zoom", NULL};
    if (ged_exec_view(s->gedp, 3, av) != BRLCAD_OK) {
	Tcl_AppendResult(s->interp, bu_vls_cstr(s->gedp->ged_result_str), NULL);
	return;
    }
    (void)mged_svbase(s);
    view_state->vs_flag = 1;

    rubber_band->rb_x = -1.0;
    rubber_band->rb_y = -1.0 / dm_get_aspect(DMP);
    rubber_band->rb_width = 2.0;
    rubber_band->rb_height = 2.0 / dm_get_aspect(DMP);

    rect_view2image(s);

    {
	/* need dummy values for func signature--they are unused in the func */
	const struct bu_structparse *sdp = 0;
	const char name[] = "name";
	void *base = 0;
	const char value[] = "value";
	rb_set_dirty_flag(sdp, name, base, value, NULL);
    }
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
