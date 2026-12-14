/*                    D M - E X T G L . C P P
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
/** @file libdm/dm-extgl.cpp
 *
 * Display manager for an OpenGL context owned by an external host.
 */

#include "common.h"

#include <algorithm>
#include <cmath>

extern "C" {
#include "bn.h"
#include "bu.h"
#include "bv/defines.h"
#include "dm.h"
#include "dm/extgl.h"
#include "dm/util.h"
#include "dm-gl.h"
#include "null/dm-Null.h"
}

#include "include/private.h"

struct extgl_vars {
    struct dm_extgl_context host;
    void (*release)(void *data);
    struct fb *owned_fb;
};

static int
extgl_make_current(struct dm *dmp)
{
    struct extgl_vars *vars =
	(struct extgl_vars *)dmp->i->dm_vars.priv_vars;
    if (!vars || !vars->host.make_current ||
	vars->host.make_current(vars->host.data) != 0) {
	bu_log("dm-extgl: could not make the host context current\n");
	return BRLCAD_ERROR;
    }
    return BRLCAD_OK;
}

extern "C" int
dm_gl_configure(struct dm *dmp, int UNUSED(force))
{
    struct extgl_vars *vars =
	(struct extgl_vars *)dmp->i->dm_vars.priv_vars;
    int width = 0;
    int height = 0;

    if (!vars || !vars->host.get_framebuffer_size ||
	vars->host.get_framebuffer_size(vars->host.data, &width, &height) != 0 ||
	width <= 0 || height <= 0) {
	bu_log("dm-extgl: invalid host framebuffer size\n");
	return BRLCAD_ERROR;
    }
    if (extgl_make_current(dmp) != BRLCAD_OK)
	return BRLCAD_ERROR;

    /* Hosts may already have updated dm_width/height; configure the actual
     * viewport and attached framebuffer independently of those fields. */
    int result = gl_reshape(dmp, width, height);

    /* Mouse events and view layout use the toolkit's units, which on a
     * high-DPI display are larger than the framebuffer's pixels. */
    int window_width = 0;
    int window_height = 0;
    if (result == BRLCAD_OK && vars->host.get_window_size &&
	vars->host.get_window_size(vars->host.data, &window_width,
	    &window_height) == 0 && window_width > 0 && window_height > 0) {
	dmp->i->dm_width = window_width;
	dmp->i->dm_height = window_height;
    }
    if (result == BRLCAD_OK && dmp->i->fbp &&
	(fb_getwidth(dmp->i->fbp) != width ||
	 fb_getheight(dmp->i->fbp) != height)) {
	result = fb_configure_window(dmp->i->fbp, width, height) == 0
	    ? BRLCAD_OK : BRLCAD_ERROR;
    }
    return result;
}

static int
extgl_present(struct dm *dmp)
{
    struct extgl_vars *vars =
	(struct extgl_vars *)dmp->i->dm_vars.priv_vars;
    if (!vars || !vars->host.present)
	return BRLCAD_OK;
    return vars->host.present(vars->host.data) == 0 ? BRLCAD_OK : BRLCAD_ERROR;
}

struct extgl_fb_axis {
    int first;
    int count;
    double origin;
    double span;
};

static struct extgl_fb_axis
extgl_clip_axis(int first, int count, int image_size, int viewport_size, int center, int zoom)
{
    const double pixel_offset = 0.25 / zoom;
    const double span = (double)viewport_size / zoom;
    const int64_t visible_first = (int64_t)center - viewport_size / (2LL * zoom);
    const int64_t requested_end = (int64_t)first + count;
    const int64_t clipped_first = std::max<int64_t>({0,
	    std::min<int64_t>(first, requested_end), visible_first});
    const int64_t clipped_end = std::min<int64_t>({image_size,
	    std::max<int64_t>(first, requested_end), visible_first + (int64_t)std::ceil(span)});
    if (clipped_first >= clipped_end)
	return {0, 0, 0, 0};
    return {(int)clipped_first, (int)(clipped_end - clipped_first), visible_first - pixel_offset, span};
}

static int
extgl_refresh_fb(void *data, const unsigned char *pixels,
	int image_width, int image_height, int xcenter, int ycenter,
	int xzoom, int yzoom, int x, int y, int width, int height)
{
    struct dm *dmp = (struct dm *)data;
    if (!dmp || !pixels || image_width <= 0 || image_height <= 0 ||
	xzoom <= 0 || yzoom <= 0 || extgl_make_current(dmp) != BRLCAD_OK)
	return BRLCAD_ERROR;

    const int viewport_width = dm_get_pixel_width(dmp);
    const int viewport_height = dm_get_pixel_height(dmp);
    const struct extgl_fb_axis columns = extgl_clip_axis(x, width, image_width,
	    viewport_width, xcenter, xzoom);
    const struct extgl_fb_axis rows = extgl_clip_axis(y, height, image_height,
	    viewport_height, ycenter, yzoom);
    /* A raster position outside the visible image discards the whole blit. */
    if (!columns.count || !rows.count)
	return BRLCAD_OK;

    GLdouble projection[16], modelview[16];
    glGetDoublev(GL_PROJECTION_MATRIX, projection);
    glGetDoublev(GL_MODELVIEW_MATRIX, modelview);
    glPushAttrib(GL_TRANSFORM_BIT | GL_VIEWPORT_BIT | GL_PIXEL_MODE_BIT | GL_CURRENT_BIT);
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(columns.origin, columns.origin + columns.span,
	rows.origin, rows.origin + rows.span, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();

    glViewport(0, 0, viewport_width, viewport_height);
    glPixelZoom((GLfloat)xzoom, (GLfloat)yzoom);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, image_width);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, columns.first);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, rows.first);
    glRasterPos2i(columns.first, rows.first);
    glDrawPixels(columns.count, rows.count, GL_RGB, GL_UNSIGNED_BYTE, pixels);
    glLoadMatrixd(modelview);
    glMatrixMode(GL_PROJECTION);
    glLoadMatrixd(projection);
    glPopClientAttrib();
    glPopAttrib();
    dm_set_dirty(dmp, 1);
    return BRLCAD_OK;
}

static int
extgl_open_fb(struct dm *dmp)
{
    struct fb_platform_specific *fbps =
	fb_get_platform_specific(FB_MEMORY_MAGIC);
    if (!fbps)
	return BRLCAD_ERROR;

    struct fb_mem_platform_data presentation = {dmp, extgl_refresh_fb};
    fbps->data = &presentation;
    dmp->i->fbp = fb_open_existing("mem", dm_get_pixel_width(dmp),
	dm_get_pixel_height(dmp), fbps);
    fb_put_platform_specific(fbps);
    if (!dmp->i->fbp)
	return BRLCAD_ERROR;
    dmp->i->fbp->i->dmp = dmp;
    ((struct extgl_vars *)dmp->i->dm_vars.priv_vars)->owned_fb = dmp->i->fbp;
    return BRLCAD_OK;
}

static int
extgl_get_display_image(struct dm *dmp, unsigned char **image, int flip,
	int alpha)
{
    struct extgl_vars *vars =
	(struct extgl_vars *)dmp->i->dm_vars.priv_vars;
    if (!image)
	return BRLCAD_ERROR;
    *image = NULL;
    if (vars && vars->host.get_display_image)
	return vars->host.get_display_image(vars->host.data, image, flip, alpha) == 0
	    ? BRLCAD_OK : BRLCAD_ERROR;
    if (extgl_make_current(dmp) != BRLCAD_OK)
	return BRLCAD_ERROR;
    GLint draw_buffer;
    glGetIntegerv(GL_DRAW_BUFFER, &draw_buffer);
    return gl_capture_buffer(dmp, image, flip, alpha, draw_buffer);
}

static int
extgl_draw_string_2d(struct dm *dmp, const char *text, fastf_t x, fastf_t y,
	int UNUSED(size), int use_aspect)
{
    struct extgl_vars *vars =
	(struct extgl_vars *)dmp->i->dm_vars.priv_vars;
    if (!vars || !vars->host.draw_string || !text)
	return BRLCAD_ERROR;

    glPushAttrib(GL_CURRENT_BIT);
    if (!gl_text_raster_pos(dmp, x, y, use_aspect)) {
	glPopAttrib();
	return BRLCAD_OK;
    }
    /* Legacy callers pass font selectors such as 1.  GL backends use
     * the display manager's configured font size. */
    const int font_size = dm_get_fontsize(dmp);
    int result = vars->host.draw_string(vars->host.data, text, font_size) == 0
	? BRLCAD_OK : BRLCAD_ERROR;
    glPopAttrib();
    return result;
}

static int
extgl_string_2d_bbox(struct dm *dmp, vect2d_t *bmin, vect2d_t *bmax,
	const char *text, fastf_t x, fastf_t y, int UNUSED(size), int use_aspect)
{
    struct extgl_vars *vars =
	(struct extgl_vars *)dmp->i->dm_vars.priv_vars;
    double width = 0.0;
    double height = 0.0;
    if (!vars || !vars->host.string_bbox || !text || dm_get_width(dmp) <= 0)
	return BRLCAD_ERROR;

    const int font_size = dm_get_fontsize(dmp);
    if (vars->host.string_bbox(vars->host.data, text, font_size, &width,
	    &height) != 0)
	return BRLCAD_ERROR;

    /* The host measures in framebuffer pixels; callers lay text out in
     * window units. */
    const fastf_t pixels_per_unit =
	(fastf_t)dm_get_pixel_width(dmp) / (fastf_t)dm_get_width(dmp);
    width /= pixels_per_unit;
    height /= pixels_per_unit;
    fastf_t adjusted_y = use_aspect ? y * dmp->i->dm_aspect : y;
    fastf_t screen_x = (x + 1.0) * 0.5 * dm_get_width(dmp);
    fastf_t screen_y = (1.0 - adjusted_y) * 0.5 * dm_get_height(dmp);
    if (bmin)
	V2SET(*bmin, screen_x, screen_y - height);
    if (bmax)
	V2SET(*bmax, screen_x + width, screen_y);
    return BRLCAD_OK;
}

static int
extgl_close(struct dm *dmp)
{
    if (!dmp)
	return BRLCAD_OK;
    dm_gl_context_clear(dmp, extgl_make_current(dmp) == BRLCAD_OK);
    struct extgl_vars *vars = (struct extgl_vars *)dmp->i->dm_vars.priv_vars;
    if (dmp->i->fbp == vars->owned_fb) {
	if (dm_close_fb(dmp) != BRLCAD_OK)
	    return BRLCAD_ERROR;
    } else if (dmp->i->fbp) {
	/* A framebuffer attached by the host retains its independent lifetime. */
	dmp->i->fbp->i->dmp = NULL;
	dmp->i->fbp = NULL;
    }
    (void)gl_put_internal(dmp);
    bu_vls_free(&dmp->i->dm_pathName);
    bu_vls_free(&dmp->i->dm_tkName);
    bu_vls_free(&dmp->i->dm_dName);
    bu_vls_free(&dmp->i->dm_log);
    if (vars->release)
	vars->release(vars->host.data);
    bu_free(vars, "extgl_close: extgl_vars");
    BU_PUT(dmp->i, struct dm_impl);
    BU_PUT(dmp, struct dm);
    return BRLCAD_OK;
}

extern "C" int
dm_gl_viable(const char *UNUSED(display))
{
    return 1;
}

static int
extgl_doevent(struct dm *UNUSED(dmp), void *UNUSED(client_data),
	void *UNUSED(event))
{
    return BRLCAD_OK;
}

static int
extgl_geometry_request(struct dm *dmp, int UNUSED(width), int UNUSED(height))
{
    return dmp ? BRLCAD_OK : BRLCAD_ERROR;
}

static int
extgl_internal_var(struct bu_vls *UNUSED(result), struct dm *UNUSED(dmp),
	const char *UNUSED(key))
{
    return BRLCAD_ERROR;
}

static int
extgl_write_image(struct bu_vls *messages, FILE *file, struct dm *dmp)
{
    return gl_write_image(messages, file, dmp);
}

static int
extgl_event_cmp(struct dm *UNUSED(dmp), dm_event_t UNUSED(type),
	int UNUSED(event))
{
    return 0;
}

extern "C" struct dm *
dm_gl_create(const struct dm *backend, const struct dm_extgl_context *host,
    void (*release)(void *), int argc, const char **argv, struct bu_vls *init_proc)
{
    static int count = 0;
    struct bu_vls local_init = BU_VLS_INIT_ZERO;
    struct bu_vls *parsed_init = init_proc ? init_proc : &local_init;
    struct dm *dmp = NULL;
    struct dm_impl *impl = NULL;
    struct gl_vars *glvars = NULL;
    struct extgl_vars *vars = NULL;

    if (!backend || !backend->i || !host || host->api_version != DM_EXTGL_API ||
	!host->make_current || !host->get_framebuffer_size) {
	if (release && host)
	    release(host->data);
	return DM_NULL;
    }

    BU_GET(dmp, struct dm);
    dmp->magic = DM_MAGIC;
    dmp->start_time = 0;

    BU_GET(impl, struct dm_impl);
    *impl = *dm_extgl.i;
    const struct dm_impl *platform = backend->i;
    impl->dm_open = platform->dm_open;
    impl->dm_name = platform->dm_name;
    impl->dm_lname = platform->dm_lname;
    impl->graphics_system = platform->graphics_system;
    impl->dm_graphical = platform->dm_graphical;
    impl->dm_top = platform->dm_top;
    impl->dm_stereo = platform->dm_stereo;
#define DM_GL_PLATFORM_HOOK(member) if (platform->member) impl->member = platform->member
    DM_GL_PLATFORM_HOOK(dm_viable);
    DM_GL_PLATFORM_HOOK(dm_configureWin);
    DM_GL_PLATFORM_HOOK(dm_doevent);
    DM_GL_PLATFORM_HOOK(dm_openFb);
    DM_GL_PLATFORM_HOOK(dm_geometry_request);
    DM_GL_PLATFORM_HOOK(dm_internal_var);
    DM_GL_PLATFORM_HOOK(dm_write_image);
    DM_GL_PLATFORM_HOOK(dm_event_cmp);
    DM_GL_PLATFORM_HOOK(dm_share_dlist);
#undef DM_GL_PLATFORM_HOOK
    dmp->i = impl;

    dmp->i->dm_lineWidth = 1;
    dmp->i->dm_bytes_per_pixel = sizeof(GLuint);
    dmp->i->dm_bits_per_channel = 8;
    bu_vls_init(&dmp->i->dm_log);

    BU_ALLOC(vars, struct extgl_vars);
    vars->host = *host;
    vars->release = release;
    dmp->i->dm_vars.priv_vars = vars;
    dmp->i->dm_ctx = host->data;

    dmp->i->dm_get_internal(dmp);
    glvars = (struct gl_vars *)dmp->i->m_vars;
    glvars_init(dmp);

    bu_vls_init(&dmp->i->dm_pathName);
    bu_vls_init(&dmp->i->dm_tkName);
    bu_vls_init(&dmp->i->dm_dName);

    if (argc > 1 && argv)
	dm_processOptions(dmp, parsed_init, argc - 1, argv + 1);
    bu_vls_free(&local_init);
    if (bu_vls_strlen(&dmp->i->dm_pathName) == 0)
	bu_vls_printf(&dmp->i->dm_pathName, ".dm_%s%d", dm_get_name(backend), count++);

    dmp->i->dm_aspect = 1.0;
    dmp->i->dm_fontsize = 20;
    glvars->depth = 24;
    glvars->zbuf = 1;
    glvars->rgb = 1;
    glvars->doublebuffer = 1;
    glvars->fastfog = 1;
    glvars->fogdensity = 1.0;
    glvars->lighting_on = 1;
    glvars->zbuffer_on = 1;
    glvars->zclipping_on = 0;
    glvars->bound = 1.0;
    glvars->boundFlag = 1;

    return dmp;
}

extern "C" void *
dm_gl_data(struct dm *dmp)
{
    auto *vars = static_cast<struct extgl_vars *>(dmp->i->dm_vars.priv_vars);
    return vars->host.data;
}

extern "C" void
dm_gl_own_fb(struct dm *dmp)
{
    auto *vars = static_cast<struct extgl_vars *>(dmp->i->dm_vars.priv_vars);
    vars->owned_fb = dmp->i->fbp;
}

extern "C" int
dm_gl_borrow_fb(struct dm *dmp, struct fb *fbp)
{
    auto *vars = static_cast<struct extgl_vars *>(dmp->i->dm_vars.priv_vars);
    struct fb *previous = dmp->i->fbp;
    if (previous != fbp) {
	if (previous && previous == vars->owned_fb) {
	    if (dm_close_fb(dmp) != BRLCAD_OK)
		return BRLCAD_ERROR;
	} else if (previous) {
	    previous->i->dmp = NULL;
	}
	vars->owned_fb = NULL;
    }
    dmp->i->fbp = fbp;
    if (fbp)
	fbp->i->dmp = dmp;
    return BRLCAD_OK;
}

extern "C" void
dm_gl_context_clear(struct dm *dmp, int have_context)
{
    gl_dlist_cache_clear(dmp, have_context);
    gl_texture_cache_clear(dmp, have_context);
    auto *glvars = static_cast<struct gl_vars *>(dmp->i->m_vars);
    if (have_context) {
	GLint mode;
	glGetIntegerv(GL_MATRIX_MODE, &mode);
	gl_hud_end(dmp);
	glMatrixMode(mode);
    }
    glvars->i.faceFlag = 0;
    dm_set_dirty(dmp, 1);
}

extern "C" int
dm_gl_initialize(struct dm *dmp)
{
    auto *glvars = static_cast<struct gl_vars *>(dmp->i->m_vars);
    const GLfloat background[4] = {0.0, 0.0, 0.0, 0.0};
    if (dm_make_current(dmp) != BRLCAD_OK ||
	dm_configure_win(dmp, 1) != BRLCAD_OK ||
	gl_setBGColor(dmp, dmp->i->dm_bg1[0], dmp->i->dm_bg1[1],
	    dmp->i->dm_bg1[2], dmp->i->dm_bg2[0], dmp->i->dm_bg2[1],
	    dmp->i->dm_bg2[2]) != BRLCAD_OK)
	return BRLCAD_ERROR;
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLineStipple(1, DMGL_DASHED_LINE_STIPPLE);
    glDisable(GL_LINE_STIPPLE);
    glFogi(GL_FOG_MODE, GL_LINEAR);
    glFogf(GL_FOG_START, 0.0);
    glFogf(GL_FOG_END, 2.0);
    glFogfv(GL_FOG_COLOR, background);
    glFogf(GL_FOG_DENSITY, 1.0 / dm_get_view_scale(dmp));

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(-glvars->i.xlim_view, glvars->i.xlim_view,
	-glvars->i.ylim_view, glvars->i.ylim_view, 0.0, 2.0);
    glGetDoublev(GL_PROJECTION_MATRIX, glvars->i.faceplate_mat);
    glPushMatrix();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glPushMatrix();
    glLoadIdentity();
    glvars->i.faceFlag = 1;
    gl_setZBuffer(dmp, glvars->zbuffer_on);
    gl_setLight(dmp, glvars->lighting_on);

    return BRLCAD_OK;
}

extern "C" struct dm *
dm_gl_open(const struct dm *backend, const struct dm_extgl_context *host,
    void (*release)(void *), int argc, const char **argv)
{
    struct dm *dmp = dm_gl_create(backend, host, release, argc, argv, NULL);
    if (dmp && dm_gl_initialize(dmp) != BRLCAD_OK) {
	dm_close(dmp);
	return DM_NULL;
    }
    return dmp;
}

static struct dm *
extgl_open(void *context, void *UNUSED(interp), int argc, const char **argv)
{
    return dm_gl_open(&dm_extgl, (const struct dm_extgl_context *)context,
	NULL, argc, argv);
}

struct dm_impl dm_extgl_impl = {
    extgl_open,
    extgl_close,
    dm_gl_viable,
    gl_drawBegin,
    gl_drawEnd,
    gl_hud_begin,
    gl_hud_end,
    gl_loadMatrix,
    gl_loadPMatrix,
    gl_popPMatrix,
    extgl_draw_string_2d,
    extgl_string_2d_bbox,
    gl_drawLine2D,
    gl_drawLine3D,
    gl_drawLines3D,
    gl_drawPoint2D,
    gl_drawPoint3D,
    gl_drawPoints3D,
    gl_drawVList,
    gl_drawVListHiddenLine,
    gl_draw_obj,
    gl_draw_data_axes,
    gl_draw,
    gl_setFGColor,
    gl_setBGColor,
    gl_setLineAttr,
    dm_gl_configure,
    gl_setWinBounds,
    gl_setLight,
    gl_getLight,
    gl_setTransparency,
    gl_getTransparency,
    gl_setDepthMask,
    gl_setZBuffer,
    gl_getZBuffer,
    gl_setZClip,
    gl_getZClip,
    gl_setBound,
    gl_getBound,
    gl_setBoundFlag,
    gl_getBoundFlag,
    gl_debug,
    gl_logfile,
    gl_beginDList,
    gl_endDList,
    gl_drawDList,
    gl_freeDLists,
    gl_genDLists,
    gl_draw_display_list,
    extgl_get_display_image,
    gl_reshape,
    extgl_make_current,
    extgl_present,
    extgl_doevent,
    extgl_open_fb,
    gl_get_internal,
    gl_put_internal,
    extgl_geometry_request,
    extgl_internal_var,
    extgl_write_image,
    NULL,
    NULL,
    extgl_event_cmp,
    gl_fogHint,
    NULL,
    0,
    1,
    "OpenGL",
    1,
    0,
    "extgl",
    "External OpenGL context",
    1,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    1.0,
    0,
    {0, 0},
    NULL,
    NULL,
    BU_VLS_INIT_ZERO,
    BU_VLS_INIT_ZERO,
    BU_VLS_INIT_ZERO,
    BU_VLS_INIT_ZERO,
    {0, 0, 0},
    {0, 0, 0},
    {0, 0, 0},
    {BV_MIN, BV_MIN, BV_MIN},
    {BV_MAX, BV_MAX, BV_MAX},
    0,
    0,
    1,
    0,
    0,
    gl_vparse,
    FB_NULL,
    0,
    NULL,
    NULL,
    NULL,
    NULL,
    0
};

struct dm dm_extgl = { DM_MAGIC, &dm_extgl_impl, 0 };

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
