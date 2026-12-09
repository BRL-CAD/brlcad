/*                        D M - G L - C O M M O N . C
 * BRL-CAD
 *
 * Copyright (c) 1988-2026 United States Government as represented by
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
/** @file libdm/dm-gl-common.c
 *
 * Display-manager orchestration shared by OpenGL platform adapters.
 */

#include "common.h"

#include "bu.h"
#include "bv/defines.h"
#include "dm.h"
#include "dm/util.h"
#include "dm-gl.h"
#include "include/private.h"

#include "icv.h"

void glvars_init(struct dm *dmp)
{
    struct gl_vars *mvars = (struct gl_vars *)dmp->i->m_vars;
    mvars->i.default_viewscale = 1000.0;
    mvars->i.xlim_view = 1.0;
    mvars->i.ylim_view = 1.0;
    mvars->i.amb_three[0] = 0.3;
    mvars->i.amb_three[1] = 0.3;
    mvars->i.amb_three[2] = 0.3;
    mvars->i.amb_three[3] = 1.0;
    mvars->i.light0_position[0] = 0.0;
    mvars->i.light0_position[1] = 0.0;
    mvars->i.light0_position[2] = 1.0;
    mvars->i.light0_position[3] = 0.0;
    /* Initialize to white */
    mvars->i.light0_diffuse[0] = 1.0;
    mvars->i.light0_diffuse[1] = 1.0;
    mvars->i.light0_diffuse[2] = 1.0;
    mvars->i.light0_diffuse[3] = 1.0;

    /* Unless the app tells us different, assume OpenGL based
     * displays are capable of transparency */
    mvars->transparency_on = 1;
    mvars->fast_wireframe = 0;
    mvars->fast_wireframe_active = 0;
    mvars->adaptive_zclip = 0;
    mvars->adaptive_zclip_factor = 2.0;
    mvars->adaptive_zclip_min = 100.0;
    mvars->adaptive_zclip_max = 5000.0;
}

static void
gl_adaptive_zclip_update(struct dm *dmp)
{
    struct gl_vars *mvars = (struct gl_vars *)dmp->i->m_vars;
    if (!mvars || !mvars->adaptive_zclip || mvars->zclipping_on)
        return;
    if (!dmp->i->dm_vp)
        return;

    fastf_t scale = *(dmp->i->dm_vp);
    if (scale < 0.0)
        scale = -scale;
    if (scale < SMALL_FASTF)
        scale = 1.0;

    fastf_t z = scale * mvars->adaptive_zclip_factor;
    if (z < mvars->adaptive_zclip_min)
        z = mvars->adaptive_zclip_min;
    if (z > mvars->adaptive_zclip_max)
        z = mvars->adaptive_zclip_max;

    if (NEAR_EQUAL(dmp->i->dm_clipmin[2], -z, SMALL_FASTF) &&
        NEAR_EQUAL(dmp->i->dm_clipmax[2], z, SMALL_FASTF))
        return;

    fastf_t bounds[6] = {
        dmp->i->dm_clipmin[0], dmp->i->dm_clipmax[0],
        dmp->i->dm_clipmin[1], dmp->i->dm_clipmax[1],
        -z, z
    };
    (void)dm_set_win_bounds(dmp, bounds);
}

int gl_setBGColor(struct dm *dmp,
	unsigned char r1, unsigned char g1, unsigned char b1,
	unsigned char r2, unsigned char g2, unsigned char b2
	)
{
    gl_debug_print(dmp, "gl_setBGColor", dmp->i->dm_debugLevel);

    struct gl_vars *mvars = (struct gl_vars *)dmp->i->m_vars;

    dmp->i->dm_bg1[0] = r1;
    dmp->i->dm_bg1[1] = g1;
    dmp->i->dm_bg1[2] = b1;
    dmp->i->dm_bg2[0] = r2;
    dmp->i->dm_bg2[1] = g2;
    dmp->i->dm_bg2[2] = b2;

    mvars->i.r1 = r1 / 255.0;
    mvars->i.g1 = g1 / 255.0;
    mvars->i.b1 = b1 / 255.0;
    mvars->i.r2 = r2 / 255.0;
    mvars->i.g2 = g2 / 255.0;
    mvars->i.b2 = b2 / 255.0;

    if (mvars->doublebuffer) {
	if (dmp->i->dm_SwapBuffers && dmp->i->dm_SwapBuffers(dmp) != BRLCAD_OK)
	    return BRLCAD_ERROR;
	if (r1 == r2 && g1 == g2 && b1 == b2) {
	    glClearColor(mvars->i.r1, mvars->i.g1, mvars->i.b1, 0.0);
	    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	} else {
	    // Have two colors - do gradient
	    gl_gradient_bg(mvars);
	}
    }

    return BRLCAD_OK;
}

int gl_drawBegin(struct dm *dmp)
{
    gl_debug_print(dmp, "gl_drawBegin", dmp->i->dm_debugLevel);

    struct gl_vars *mvars = (struct gl_vars *)dmp->i->m_vars;

    if (dm_make_current(dmp) != BRLCAD_OK) {
	return BRLCAD_ERROR;
    }

    gl_adaptive_zclip_update(dmp);

    /* clear back buffer */
    if (!dmp->i->dm_clearBufferAfter && mvars->doublebuffer) {
	if (dmp->i->dm_bg1[0] == dmp->i->dm_bg2[0] && dmp->i->dm_bg1[1] == dmp->i->dm_bg2[1] && dmp->i->dm_bg1[2] == dmp->i->dm_bg2[2]) {
	    glClearColor(mvars->i.r1, mvars->i.g1, mvars->i.b1, 0.0);
	    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	} else {
	    // Have two colors - do gradient
	    gl_gradient_bg(mvars);
	}
    }

    /* Preserve compatibility with external callers that leave the HUD matrix
     * active. Qt cannot render solid wireframes correctly in that state. */
    dm_hud_end(dmp);

    if (dmp->i->dm_debugLevel > 3)
	gl_debug_print(dmp, "gl_drawBegin after:", dmp->i->dm_debugLevel);

    return BRLCAD_OK;
}

int gl_drawEnd(struct dm *dmp)
{
    gl_debug_print(dmp, "gl_drawEnd", dmp->i->dm_debugLevel);

    struct gl_vars *mvars = (struct gl_vars *)dmp->i->m_vars;
    gl_texture_cache_end_frame(dmp);

    if (mvars->lighting_on) {
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glLightfv(GL_LIGHT0, GL_POSITION, mvars->i.light0_position);
    }

    if (mvars->doublebuffer) {
	if (dmp->i->dm_SwapBuffers && dmp->i->dm_SwapBuffers(dmp) != BRLCAD_OK)
	    return BRLCAD_ERROR;

	if (dmp->i->dm_clearBufferAfter) {
	    /* give Graphics pipe time to work */
	    if (dmp->i->dm_bg1[0] == dmp->i->dm_bg2[0] && dmp->i->dm_bg1[1] == dmp->i->dm_bg2[1] && dmp->i->dm_bg1[2] == dmp->i->dm_bg2[2]) {
		glClearColor(mvars->i.r1, mvars->i.g1, mvars->i.b1, 0.0);
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	    } else {
		// Have two colors - do gradient
		gl_gradient_bg(mvars);
	    }
	}
    }

    if (dmp->i->dm_debugLevel > 3)
	gl_debug_print(dmp, "gl_drawEnd after:", dmp->i->dm_debugLevel);

    return BRLCAD_OK;
}

int gl_draw_data_axes(struct dm *dmp,
                  fastf_t sf,
                  struct bv_data_axes_state *bndasp)
{
    struct gl_vars *mvars = (struct gl_vars *)dmp->i->m_vars;
    int npoints = bndasp->num_points * 6;
    if (npoints < 1)
        return 0;

    gl_debug_print(dmp, "gl_draw_data_axes", dmp->i->dm_debugLevel);

    /* set color */
    dm_set_fg(dmp, bndasp->color[0], bndasp->color[1], bndasp->color[2], 1, 1.0);

    if (bndasp->draw > 1) {
        if (mvars->lighting_on)
            glDisable(GL_LIGHTING);

        glPointSize(bndasp->size);
        dm_draw_points_3d(dmp, bndasp->num_points, bndasp->points);
        glPointSize(1);

        if (mvars->lighting_on)
            glEnable(GL_LIGHTING);

	return 0;
    }

    int i, j;
    fastf_t halfAxesSize;               /* half the length of an axis */
    point_t ptA, ptB;
    point_t *points;
    /* Save the line attributes */
    int saveLineWidth = dmp->i->dm_lineWidth;
    int saveLineStyle = dmp->i->dm_lineStyle;

    points = (point_t *)bu_calloc(npoints, sizeof(point_t), "data axes points");
    halfAxesSize = bndasp->size * 0.5 * sf;

    /* set linewidth */
    dm_set_line_attr(dmp, bndasp->line_width, 0);  /* solid lines */

    for (i = 0, j = -1; i < bndasp->num_points; ++i) {
	/* draw X axis with x/y offsets */
	VSET(ptA, bndasp->points[i][X] - halfAxesSize, bndasp->points[i][Y], bndasp->points[i][Z]);
	VSET(ptB, bndasp->points[i][X] + halfAxesSize, bndasp->points[i][Y], bndasp->points[i][Z]);
	++j;
	VMOVE(points[j], ptA);
	++j;
	VMOVE(points[j], ptB);

	/* draw Y axis with x/y offsets */
	VSET(ptA, bndasp->points[i][X], bndasp->points[i][Y] - halfAxesSize, bndasp->points[i][Z]);
	VSET(ptB, bndasp->points[i][X], bndasp->points[i][Y] + halfAxesSize, bndasp->points[i][Z]);
	++j;
	VMOVE(points[j], ptA);
	++j;
	VMOVE(points[j], ptB);

	/* draw Z axis with x/y offsets */
	VSET(ptA, bndasp->points[i][X], bndasp->points[i][Y], bndasp->points[i][Z] - halfAxesSize);
	VSET(ptB, bndasp->points[i][X], bndasp->points[i][Y], bndasp->points[i][Z] + halfAxesSize);
	++j;
	VMOVE(points[j], ptA);
	++j;
	VMOVE(points[j], ptB);
    }

    dm_draw_lines_3d(dmp, npoints, points, 0);
    bu_free((void *)points, "data axes points");

    /* Restore the line attributes */
    dm_set_line_attr(dmp, saveLineWidth, saveLineStyle);


    return 0;
}

int gl_draw(struct dm *dmp, struct bv_vlist *(*callback_function)(void *), void **data)
{
    struct bv_vlist *vp;
    if (!callback_function) {
	if (data) {
	    vp = (struct bv_vlist *)data;
	    gl_drawVList(dmp, vp);
	}
    } else {
	if (!data) {
	    return BRLCAD_ERROR;
	} else {
	    (void)callback_function(data);
	}
    }
    return BRLCAD_OK;
}

int gl_debug(struct dm *dmp, int lvl)
{
    dmp->i->dm_debugLevel = lvl;

    return BRLCAD_OK;
}

int gl_logfile(struct dm *dmp, const char *filename)
{
    bu_vls_sprintf(&dmp->i->dm_log, "%s", filename);

    return BRLCAD_OK;
}

int gl_draw_display_list(struct dm *dmp, struct display_list *obj)
{
    gl_debug_print(dmp, "gl_draw_obj", dmp->i->dm_debugLevel);

    struct bv_scene_obj *sp;
    for (BU_LIST_FOR(sp, bv_scene_obj, &obj->dl_head_scene_obj)) {
	if (sp->s_dlist == 0)
	    sp->s_dlist = gl_genDLists(dmp, 1);

	(void)dm_make_current(dmp);
	(void)gl_beginDList(dmp, sp->s_dlist);
	if (sp->s_iflag == UP)
	    (void)dm_set_fg(dmp, 255, 255, 255, 0, sp->s_os->transparency);
	else if (sp->s_os->color_override)
	    (void)dm_set_fg(dmp,
		    sp->s_os->color[0],
		    sp->s_os->color[1],
		    sp->s_os->color[2], 0, sp->s_os->transparency);
	else
	    (void)dm_set_fg(dmp,
		    sp->s_color[0],
		    sp->s_color[1],
		    sp->s_color[2], 0, sp->s_os->transparency);
	(void)dm_draw_vlist(dmp, (struct bv_vlist *)&sp->s_vlist);
	(void)gl_endDList(dmp);
    }
    return 0;
}

int
gl_capture_buffer(struct dm *dmp, unsigned char **image, int flip, int alpha, GLenum buffer)
{
    const int width = dmp->i->dm_width;
    const int height = dmp->i->dm_height;
    const size_t channels = alpha ? 4 : 3;
    *image = NULL;
    if (buffer == GL_NONE || width <= 0 || height <= 0 ||
	(size_t)width > SIZE_MAX / (size_t)height / channels)
	return BRLCAD_ERROR;
    *image = (unsigned char *)bu_malloc((size_t)width * height * channels, "OpenGL image");
    GLint read_buffer;
    glGetIntegerv(GL_READ_BUFFER, &read_buffer);
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    glReadBuffer(buffer);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_PACK_SKIP_ROWS, 0);
    glReadPixels(0, 0, width, height, alpha ? GL_RGBA : GL_RGB, GL_UNSIGNED_BYTE, *image);
    glReadBuffer(read_buffer);
    glPopClientAttrib();
    if (flip)
	flip_display_image_vertically(*image, width, height, alpha);
    return BRLCAD_OK;
}

int
gl_getDisplayImage(struct dm *dmp, unsigned char **image, int flip, int alpha)
{
    if (!image)
	return BRLCAD_ERROR;
    *image = NULL;
    if (dm_make_current(dmp) != BRLCAD_OK)
	return BRLCAD_ERROR;
    return gl_capture_buffer(dmp, image, flip, alpha, GL_FRONT);
}

int
gl_write_image(struct bu_vls *messages, FILE *file, struct dm *dmp)
{
    const size_t channel_count = 3;
    unsigned char *pixels = NULL;
    icv_image_t *output = NULL;
    int result = BRLCAD_ERROR;

    if (!file || !dmp || dm_get_width(dmp) <= 0 || dm_get_height(dmp) <= 0)
	goto cleanup;
    if (dm_get_display_image(dmp, &pixels, 1, 0) != BRLCAD_OK || !pixels)
	goto cleanup;

    output = icv_create((size_t)dm_get_width(dmp),
	    (size_t)dm_get_height(dmp), ICV_COLOR_SPACE_RGB);
    if (!output)
	goto cleanup;

    for (size_t row = 0; row < output->height; ++row) {
	unsigned char *source = pixels +
	    (output->height - row - 1) * output->width * channel_count;
	if (icv_writeline(output, row, source, ICV_DATA_UCHAR) != BRLCAD_OK)
	    goto cleanup;
    }
    result = icv_write_stream(output, file, BU_MIME_IMAGE_PNG);

cleanup:
    if (output)
	icv_destroy(output);
    if (pixels)
	bu_free(pixels, "OpenGL display image");
    if (result != BRLCAD_OK && messages)
	bu_vls_strcat(messages, "Unable to write OpenGL screenshot\n");
    return result;
}

int gl_get_internal(struct dm *dmp)
{
    struct gl_vars *mvars = NULL;
    if (!dmp->i->m_vars) {
	BU_GET(dmp->i->m_vars, struct gl_vars);
	mvars = (struct gl_vars *)dmp->i->m_vars;
	mvars->this_dm = dmp;
	bu_vls_init(&(mvars->log));
    }
    return 0;
}

int gl_put_internal(struct dm *dmp)
{
    struct gl_vars *mvars = NULL;
    if (dmp->i->m_vars) {
	gl_texture_cache_clear(dmp, 0);
	mvars = (struct gl_vars *)dmp->i->m_vars;
	bu_vls_free(&(mvars->log));
	BU_PUT(dmp->i->m_vars, struct gl_vars);
    }
    return 0;
}

void gl_colorchange(const struct bu_structparse *sdp,
	const char *name,
	void *base,
	const char *value,
	void *data)
{
    struct gl_vars *mvars = (struct gl_vars *)base;
    if (mvars->cueing_on) {
	glEnable(GL_FOG);
    } else {
	glDisable(GL_FOG);
    }

    dm_generic_hook(sdp, name, base, value, data);
}

void gl_zclip_hook(const struct bu_structparse *sdp,
	const char *name,
	void *base,
	const char *value,
	void *data)
{
    struct gl_vars *mvars = (struct gl_vars *)base;
    struct dm *dmp = mvars->this_dm;
    fastf_t bounds[6] = { BV_MIN, BV_MAX, BV_MIN, BV_MAX, BV_MIN, BV_MAX };

    if (mvars->zclipping_on) {
	bounds[4] = -1.0;
	bounds[5] = 1.0;
    }

    (void)dm_make_current(dmp);
    (void)dm_set_win_bounds(dmp, bounds);

    dm_generic_hook(sdp, name, base, value, data);
}

void gl_debug_hook(const struct bu_structparse *sdp,
	const char *name,
	void *base,
	const char *value,
	void *data)
{
    dm_generic_hook(sdp, name, base, value, data);
}

void gl_logfile_hook(const struct bu_structparse *sdp,
	const char *name,
	void *base,
	const char *value,
	void *data)
{
    struct gl_vars *mvars = (struct gl_vars *)base;
    struct dm *dmp = mvars->this_dm;

    dm_logfile(dmp, bu_vls_addr(&mvars->log));

    dm_generic_hook(sdp, name, base, value, data);
}

void gl_bound_hook(const struct bu_structparse *sdp,
	const char *name,
	void *base,
	const char *value,
	void *data)
{
    dm_generic_hook(sdp, name, base, value, data);
}

void gl_bound_flag_hook(const struct bu_structparse *sdp,
	const char *name,
	void *base,
	const char *value,
	void *data)
{
    dm_generic_hook(sdp, name, base, value, data);
}

void gl_zbuffer_hook(const struct bu_structparse *sdp,
	const char *name,
	void *base,
	const char *value,
	void *data)
{
    struct gl_vars *mvars = (struct gl_vars *)base;
    struct dm *dmp = mvars->this_dm;

    (void)dm_make_current(dmp);
    (void)dm_set_zbuffer(dmp, mvars->zbuffer_on);

    dm_generic_hook(sdp, name, base, value, data);
}

void gl_lighting_hook(const struct bu_structparse *sdp,
	const char *name,
	void *base,
	const char *value,
	void *data)
{
    struct gl_vars *mvars = (struct gl_vars *)base;
    struct dm *dmp = mvars->this_dm;

    (void)dm_make_current(dmp);
    (void)dm_set_light(dmp, mvars->lighting_on);

    dm_generic_hook(sdp, name, base, value, data);
}

void gl_transparency_hook(const struct bu_structparse *sdp,
	const char *name,
	void *base,
	const char *value,
	void *data)
{
    struct gl_vars *mvars = (struct gl_vars *)base;
    struct dm *dmp = mvars->this_dm;

    (void)dm_make_current(dmp);
    (void)dm_set_transparency(dmp, mvars->transparency_on);

    dm_generic_hook(sdp, name, base, value, data);
}

void gl_fog_hook(const struct bu_structparse *sdp,
	const char *name,
	void *base,
	const char *value,
	void *data)
{
    struct gl_vars *mvars = (struct gl_vars *)base;
    struct dm *dmp = mvars->this_dm;

    dm_fogHint(dmp, mvars->fastfog);

    dm_generic_hook(sdp, name, base, value, data);
}

static void
gl_fast_wireframe_hook(const struct bu_structparse *sdp,
	const char *name,
	void *base,
	const char *value,
	void *data)
{
    struct gl_vars *mvars = (struct gl_vars *)base;
    struct dm *dmp = mvars->this_dm;

    dm_generic_hook(sdp, name, base, value, data);

    mvars->fast_wireframe_active = 0;
    if (!dmp || !dm_get_dm_name(dmp))
	return;

    if (mvars->fast_wireframe && BU_STR_EQUAL(dm_get_dm_name(dmp), "swrast"))
	mvars->fast_wireframe_active = 1;
}

struct bu_structparse gl_vparse[] = {
    {"%d",  1, "depthcue",         gl_MV_O(cueing_on),       gl_colorchange, NULL, NULL },
    {"%d",  1, "zclip",            gl_MV_O(zclipping_on),    gl_zclip_hook, NULL, NULL },
    {"%d",  1, "zbuffer",          gl_MV_O(zbuffer_on),      gl_zbuffer_hook, NULL, NULL },
    {"%d",  1, "lighting",         gl_MV_O(lighting_on),     gl_lighting_hook, NULL, NULL },
    {"%d",  1, "fast_wireframe",   gl_MV_O(fast_wireframe),  gl_fast_wireframe_hook, NULL, NULL },
    {"%d",  1, "transparency",     gl_MV_O(transparency_on), gl_transparency_hook, NULL, NULL },
    {"%d",  1, "fastfog",          gl_MV_O(fastfog),         gl_fog_hook, NULL, NULL },
    {"%g",  1, "density",          gl_MV_O(fogdensity),      dm_generic_hook, NULL, NULL },
    {"%d",  1, "has_zbuf",         gl_MV_O(zbuf),            dm_generic_hook, NULL, NULL },
    {"%d",  1, "has_rgb",          gl_MV_O(rgb),             dm_generic_hook, NULL, NULL },
    {"%d",  1, "has_doublebuffer", gl_MV_O(doublebuffer),    dm_generic_hook, NULL, NULL },
    {"%d",  1, "depth",            gl_MV_O(depth),           dm_generic_hook, NULL, NULL },
    {"%V",  1, "log",              gl_MV_O(log),             gl_logfile_hook, NULL, NULL },
    {"%g",  1, "bound",            gl_MV_O(bound),           gl_bound_hook, NULL, NULL },
    {"%d",  1, "useBound",         gl_MV_O(boundFlag),       gl_bound_flag_hook, NULL, NULL },
    {"%d",  1, "adaptive_zclip",   gl_MV_O(adaptive_zclip),  dm_generic_hook, NULL, NULL },
    {"%g",  1, "adaptive_zclip_factor", gl_MV_O(adaptive_zclip_factor), dm_generic_hook, NULL, NULL },
    {"%g",  1, "adaptive_zclip_min", gl_MV_O(adaptive_zclip_min), dm_generic_hook, NULL, NULL },
    {"%g",  1, "adaptive_zclip_max", gl_MV_O(adaptive_zclip_max), dm_generic_hook, NULL, NULL },
    {"",    0, (char *)0,          0,                        BU_STRUCTPARSE_FUNC_NULL, NULL, NULL }
};

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
