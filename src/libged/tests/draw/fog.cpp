/*                         F O G . C P P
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
/** @file fog.cpp
 *
 * Exercise OpenGL depth cueing through libged and the headless software
 * display manager.
 */

#include "common.h"

#include <cstdio>

#include "bu.h"
#include "bv.h"
#define DM_WITH_RT
#include "dm.h"
#include "ged.h"
#include "raytrace.h"
#include "wdb.h"

static unsigned char
render_line(struct dm *dmp, struct bv_scene_obj *line, fastf_t view_scale)
{
    mat_t model2view;
    MAT_IDN(model2view);
    model2view[15] = view_scale;
    dm_set_view_scale(dmp, view_scale);

    if (dm_draw_begin(dmp) != BRLCAD_OK ||
	dm_loadmatrix(dmp, model2view, 0) != BRLCAD_OK ||
	dm_loadpmatrix(dmp, NULL) != BRLCAD_OK ||
	dm_set_fg(dmp, 255, 255, 255, 0, 1.0) != BRLCAD_OK ||
	dm_draw_obj(dmp, line) != BRLCAD_OK ||
	dm_draw_end(dmp) != BRLCAD_OK)
	bu_exit(EXIT_FAILURE, "Unable to render depth-cued line\n");

    unsigned char *pixels = NULL;
    if (dm_get_display_image(dmp, &pixels, 0, 0) != BRLCAD_OK || !pixels)
	bu_exit(EXIT_FAILURE, "Unable to capture depth-cued line\n");

    unsigned char brightest = 0;
    const size_t pixel_count = (size_t)dm_get_width(dmp) * dm_get_height(dmp);
    for (size_t pixel = 0; pixel < pixel_count; ++pixel) {
	for (size_t channel = 0; channel < 3; ++channel) {
	    const unsigned char value = pixels[pixel * 3 + channel];
	    if (value > brightest)
		brightest = value;
	}
    }
    bu_free(pixels, "depth cue capture");
    return brightest;
}

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 1)
	return 1;

    char database_path[MAXPATHLEN] = {};
    FILE *database = bu_temp_file(database_path, MAXPATHLEN);
    if (!database)
	bu_exit(EXIT_FAILURE, "Unable to create depth cue test database path\n");
    fclose(database);

    struct rt_wdb *writer = wdb_fopen(database_path);
    if (!writer)
	bu_exit(EXIT_FAILURE, "Unable to create depth cue test database\n");
    db_close(writer->dbip);

    bu_setenv("DM_SWRAST", "1", 1);
    struct ged *gedp = ged_open("db", database_path, 1);
    if (!gedp)
	bu_exit(EXIT_FAILURE, "Unable to open depth cue test database\n");

    const char *attach[] = {"dm", "attach", "swrast", "SW"};
    if (ged_exec_dm(gedp, 4, attach) != BRLCAD_OK)
	bu_exit(EXIT_FAILURE, "Unable to attach swrast display manager\n");

    struct bview *view = gedp->ged_gvp;
    struct dm *dmp = (struct dm *)view->dmp;
    const int image_size = 128;
    const fastf_t clip_depth = 100.0;
    dm_set_width(dmp, image_size);
    dm_set_height(dmp, image_size);
    dm_configure_win(dmp, 0);
    dm_set_zbuffer(dmp, 0);
    dm_set_light(dmp, 0);
    dm_set_perspective(dmp, 0);
    dm_set_bg(dmp, 0, 0, 0, 0, 0, 0);
    fastf_t bounds[6] = {-1, 1, -1, 1, -clip_depth, clip_depth};
    dm_set_win_bounds(dmp, bounds);

    const char *depthcue[] = {"dm", "set", "depthcue", "1"};
    if (ged_exec_dm(gedp, 4, depthcue) != BRLCAD_OK)
	bu_exit(EXIT_FAILURE, "Unable to enable depth cueing\n");

    struct bv_scene_obj *line = bv_obj_get(view, BV_LOCAL_OBJS);
    const fastf_t line_half_width = 5.0;
    const fastf_t line_depth = 18.0;
    const point_t start = {-line_half_width, 0, line_depth};
    const point_t end = {line_half_width, 0, line_depth};
    BV_ADD_VLIST(line->vlfree, &line->s_vlist, start, BV_VLIST_LINE_MOVE);
    BV_ADD_VLIST(line->vlfree, &line->s_vlist, end, BV_VLIST_LINE_DRAW);

    const fastf_t smaller_view_scale = 10.0;
    const fastf_t larger_view_scale = 20.0;
    const unsigned char smaller_scale_intensity = render_line(dmp, line, smaller_view_scale);
    const unsigned char larger_scale_intensity = render_line(dmp, line, larger_view_scale);
    const int minimum_change = 50;
    const bool depth_cued = smaller_scale_intensity > 0 &&
	larger_scale_intensity > smaller_scale_intensity + minimum_change &&
	larger_scale_intensity < 255;
    if (!depth_cued)
	bu_log("Unexpected depth cue intensities: %u at scale %g, %u at scale %g\n",
	    smaller_scale_intensity, smaller_view_scale,
	    larger_scale_intensity, larger_view_scale);

    bv_obj_put(line);
    view->dmp = NULL;
    dm_close(dmp);
    ged_close(gedp);
    bu_file_delete(database_path);
    return depth_cued ? 0 : 1;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8 cino=N-s
