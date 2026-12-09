/*                       G L _ P R O V I D E R . C P P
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
/** @file gl_provider.cpp
 * Exercise the software renderer without a window toolkit or plugin scan.
 */
#include "common.h"

#include <cstdio>
#include <cstring>

#include "bu/app.h"
#include "bu/env.h"
#include "bu/exit.h"
#include "bu/malloc.h"
#include "bv.h"
#include "dm.h"
#include "framebuffer_contract.h"

static void
check(bool success, const char *message)
{
    if (!success)
	bu_exit(1, "%s\n", message);
}

static void
exercise_framebuffer(struct dm *dmp)
{
    struct fb *fbp = dm_get_fb(dmp);
    check(fbp != NULL, "Software framebuffer unavailable");
    exercise_framebuffer_resize_contract(fbp, 64, 64);
    exercise_framebuffer_contract(fbp, 64, 64);

    unsigned char *image = NULL;
    check(dm_get_display_image(dmp, &image, 0, 0) == BRLCAD_OK && image,
	"Framebuffer presentation capture failed");
    bool found_red = false;
    const size_t pixel_count = (size_t)dm_get_width(dmp) * dm_get_height(dmp);
    for (size_t i = 0; i < pixel_count; ++i)
	found_red = found_red || (image[i * 3] == 255 && !image[i * 3 + 1] && !image[i * 3 + 2]);
    bu_free(image, "software framebuffer capture");
    check(found_red, "Framebuffer refresh did not present stored pixels");
}

static struct dm *
open_software_renderer(struct bview *view)
{
    bv_init(view, NULL);
    MAT_IDN(view->gv_model2view);
    const char *options[] = {"attach", "-s", "64"};
    struct dm *dmp = dm_open(view, NULL, "swrast", 3, options);
    check(dmp != NULL, "Built-in OSMesa renderer unavailable");
    view->dmp = dmp;
    return dmp;
}

int
main(int UNUSED(argc), char **argv)
{
    bu_setprogname(argv[0]);
    bu_setenv("BRLCAD_NO_PLUGIN_SCAN", "1", 1);
    struct bview view;
    struct dm *dmp = open_software_renderer(&view);
    exercise_framebuffer(dmp);
    dm_set_view_scale(dmp, view.gv_scale);
    auto *line = bv_obj_get(&view, BV_LOCAL_OBJS | BV_DB_OBJS);
    line->s_os->s_dmode = 0;
    line->s_iflag = DOWN;
    const point_t start = {-0.75, 0.5, 0}, end = {0.75, 0.5, 0};
    BV_ADD_VLIST(line->vlfree, &line->s_vlist, start, BV_VLIST_LINE_MOVE);
    BV_ADD_VLIST(line->vlfree, &line->s_vlist, end, BV_VLIST_LINE_DRAW);
    const int frames = 3;
    for (int frame = 0; frame < frames; ++frame) {
	/* Exercise direct software wireframes followed by cached GL geometry. */
	if (frame)
	    line->s_type_flags |= BV_CSG_LOD;
	check(dm_draw_begin(dmp) == BRLCAD_OK, "Software frame begin failed");
	check(dm_set_light(dmp, 0) == BRLCAD_OK, "Software lighting failed");
	check(dm_loadmatrix(dmp, view.gv_model2view, 0) == BRLCAD_OK, "Software matrix failed");
	check(dm_loadpmatrix(dmp, view.gv_model2view) == BRLCAD_OK, "Software projection failed");
	check(dm_set_fg(dmp, 0, 255, 0, 0, 1) == BRLCAD_OK, "Software foreground failed");
	check(dm_draw_obj(dmp, line) == BRLCAD_OK, "Software object drawing failed");
	check(dm_hud_begin(dmp) == BRLCAD_OK, "Software HUD failed");
	vect2d_t default_min, default_max, selector_min, selector_max;
	check(dm_string_bbox_2d(dmp, &default_min, &default_max, "software", -0.9, -0.5, 0, 0) == BRLCAD_OK,
	    "Software default font bounds failed");
	check(dm_string_bbox_2d(dmp, &selector_min, &selector_max, "software", -0.9, -0.5, 1, 0) == BRLCAD_OK,
	    "Software legacy font bounds failed");
	check(V2NEAR_EQUAL(default_min, selector_min, SMALL_FASTF) &&
	    V2NEAR_EQUAL(default_max, selector_max, SMALL_FASTF),
	    "Legacy font selector changed the configured font size");
	check(dm_draw_string_2d(dmp, "software", -0.9, -0.5, 12, 0) == BRLCAD_OK, "Software fonts failed");
	check(dm_hud_end(dmp) == BRLCAD_OK, "Software HUD restoration failed");
	check(dm_draw_end(dmp) == BRLCAD_OK, "Software frame end failed");
	unsigned char *pixels = NULL;
	check(dm_get_display_image(dmp, &pixels, 0, 1) == BRLCAD_OK && pixels, "Software capture failed");
	bool green = false;
	const size_t count = (size_t)dm_get_width(dmp) * dm_get_height(dmp);
	for (size_t i = 0; i < count; ++i)
	    green = green || (!pixels[i * 4] && pixels[i * 4 + 1] == 255 && !pixels[i * 4 + 2]);
	bu_free(pixels, "software captured image");
	check(green, "Software capture lost its foreground");
    }
    check(line->s_dlist != 0, "Software geometry was not cached");
    exercise_screenshot_contract(dmp);
    check(dm_close(dmp) == BRLCAD_OK, "Software close failed");
    view.dmp = NULL;
    check(!line->s_dlist, "Software close retained cached geometry");
    bv_obj_put(line);
    bv_free(&view);

    struct bview reopened_view;
    dmp = open_software_renderer(&reopened_view);
    exercise_framebuffer_contract(dm_get_fb(dmp), 64, 64);
    check(dm_close(dmp) == BRLCAD_OK, "Reopened software renderer close failed");
    reopened_view.dmp = NULL;
    bv_free(&reopened_view);
    return 0;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8 cino=N-s
