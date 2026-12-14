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
/** @file libdm/rect.c
 *
 * Rubber band rectangle.
 *
 */

#include "common.h"

#include <math.h>

#include "vmath.h"
#include "dm.h"
#include "./include/private.h"

void
dm_draw_rect(struct dm *dmp, struct bv_interactive_rect_state *grsp)
{
    if (ZERO(grsp->width) &&
	ZERO(grsp->height))
	return;

    /* draw rectangle */
    dm_set_fg(dmp,
		   (unsigned char)grsp->color[0],
		   (unsigned char)grsp->color[1],
		   (unsigned char)grsp->color[2], 1, 1.0);
    dm_set_line_attr(dmp, grsp->line_width, grsp->line_style);

    dm_draw_line_2d(dmp,
		    grsp->x,
		    grsp->y * dmp->i->dm_aspect,
		    grsp->x,
		    (grsp->y + grsp->height) * dmp->i->dm_aspect);
    dm_draw_line_2d(dmp,
		    grsp->x,
		    (grsp->y + grsp->height) * dmp->i->dm_aspect,
		    grsp->x + grsp->width,
		    (grsp->y + grsp->height) * dmp->i->dm_aspect);
    dm_draw_line_2d(dmp,
		    grsp->x + grsp->width,
		    (grsp->y + grsp->height) * dmp->i->dm_aspect,
		    grsp->x + grsp->width,
		    grsp->y * dmp->i->dm_aspect);
    dm_draw_line_2d(dmp,
		    grsp->x + grsp->width,
		    grsp->y * dmp->i->dm_aspect,
		    grsp->x,
		    grsp->y * dmp->i->dm_aspect);
}


int
dm_refresh_rect(struct dm *dmp, const struct bv_interactive_rect_state *rect)
{
    if (!dmp || !rect || !dm_get_fb(dmp))
	return BRLCAD_ERROR;

    int x = rect->pos[X];
    int y = rect->pos[Y];
    int width = rect->dim[X];
    int height = rect->dim[Y];
    if (!width || !height)
	return BRLCAD_ERROR;
    if (width < 0) {
	x += width;
	width = -width;
    }
    if (height < 0) {
	y += height;
	height = -height;
    }

    /* The rectangle is in window units; the framebuffer is in pixels. */
    const int window_width = dm_get_width(dmp);
    const int window_height = dm_get_height(dmp);
    if (window_width <= 0 || window_height <= 0)
	return BRLCAD_ERROR;
    const int pixel_width = dm_get_pixel_width(dmp);
    const int pixel_height = dm_get_pixel_height(dmp);
    const fastf_t xscale = (fastf_t)pixel_width / window_width;
    const fastf_t yscale = (fastf_t)pixel_height / window_height;
    return fb_refresh(dm_get_fb(dmp), (int)(x * xscale), (int)(y * yscale),
	(int)(width * xscale), (int)(height * yscale));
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
