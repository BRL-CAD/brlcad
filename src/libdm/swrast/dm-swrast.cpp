/*                    D M - S W R A S T . C P P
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
/** @file libdm/dm-swrast.cpp
 * OSMesa context adapter for the common OpenGL display manager.
 */
#include "common.h"

#include <cstring>
#include "dm-swrast.h"
#include "dm/util.h"
#include "../dm-gl.h"
#include "../include/private.h"
#include "../include/gl_text.h"

static const int max_framebuffer_dimension = 4096;
static const int default_framebuffer_dimension = 512;
static const int rgba_channels = 4;
static const int depth_buffer_bits = 32;
static const int font_atlas_size = 512;

static int
swrast_resize_buffer(struct swrast_vars *vars, int width, int height)
{
    if (width <= 0 || height <= 0 || width > max_framebuffer_dimension ||
	height > max_framebuffer_dimension) {
	bu_log("swrast: invalid OSMesa dimensions %d x %d\n", width, height);
	return BRLCAD_ERROR;
    }
    void *buffer = vars->os_b;
    if (width != vars->buffer_width || height != vars->buffer_height)
	buffer = bu_malloc((size_t)width * height * rgba_channels, "OSMesa rendering buffer");
    if (!OSMesaMakeCurrent(vars->ctx, buffer, GL_UNSIGNED_BYTE, width, height)) {
	if (buffer != vars->os_b)
	    bu_free(buffer, "OSMesa rendering buffer");
	return BRLCAD_ERROR;
    }
    if (buffer != vars->os_b) {
	bu_free(vars->os_b, "OSMesa rendering buffer");
	vars->os_b = buffer;
    }
    vars->buffer_width = width;
    vars->buffer_height = height;
    return BRLCAD_OK;
}

static int
swrast_make_current(void *data)
{
    auto *vars = static_cast<struct swrast_vars *>(data);
    if (!vars->ctx || !vars->os_b ||
	!OSMesaMakeCurrent(vars->ctx, vars->os_b, GL_UNSIGNED_BYTE,
	    vars->buffer_width, vars->buffer_height))
	return BRLCAD_ERROR;
    if (!vars->fs) {
	vars->fs = glfonsCreate(font_atlas_size, font_atlas_size, FONS_ZERO_TOPLEFT);
	if (!vars->fs)
	    return BRLCAD_ERROR;
	vars->fontNormal = fonsAddFont(vars->fs, "sans",
	    bu_dir(NULL, 0, BU_DIR_DATA, "fonts", "ProFont.ttf", NULL));
	if (vars->fontNormal == FONS_INVALID)
	    return BRLCAD_ERROR;
    }
    return BRLCAD_OK;
}

static int
swrast_framebuffer_size(void *data, int *width, int *height)
{
    auto *vars = static_cast<struct swrast_vars *>(data);
    *width = vars->v->gv_width;
    *height = vars->v->gv_height;
    return swrast_resize_buffer(vars, *width, *height);
}

static void
swrast_release(void *data)
{
    auto *vars = static_cast<struct swrast_vars *>(data);
    if (vars->fs)
	glfonsDelete(vars->fs);
    if (vars->ctx)
	OSMesaDestroyContext(vars->ctx);
    bu_free(vars->os_b, "OSMesa rendering buffer");
    BU_PUT(vars, struct swrast_vars);
}

static int
swrast_capture(void *data, unsigned char **image, int flip, int alpha)
{
    auto *vars = static_cast<struct swrast_vars *>(data);
    *image = NULL;
    OSMesaContext saved_context = OSMesaGetCurrentContext();
    GLint saved_width = 0, saved_height = 0, saved_format = 0;
    void *saved_buffer = NULL;
    const bool restore = saved_context && saved_context != vars->ctx;
    if (restore && !OSMesaGetColorBuffer(saved_context, &saved_width,
	&saved_height, &saved_format, &saved_buffer))
	return BRLCAD_ERROR;
    int result = swrast_make_current(vars);
    if (result == BRLCAD_OK) {
	glFinish();
	const size_t pixels = (size_t)vars->buffer_width * vars->buffer_height;
	const size_t channels = alpha ? rgba_channels : 3;
	*image = static_cast<unsigned char *>(bu_malloc(pixels * channels, "swrast image"));
	const auto *source = static_cast<const unsigned char *>(vars->os_b);
	if (alpha) {
	    memcpy(*image, source, pixels * rgba_channels);
	} else {
	    for (size_t i = 0; i < pixels; ++i)
		memcpy(*image + i * channels, source + i * rgba_channels, channels);
	}
	if (flip)
	    flip_display_image_vertically(*image, vars->buffer_width, vars->buffer_height, alpha);
    }
    if (restore && !OSMesaMakeCurrent(saved_context, saved_buffer,
	GL_UNSIGNED_BYTE, saved_width, saved_height)) {
	bu_free(*image, "swrast image");
	*image = NULL;
	return BRLCAD_ERROR;
    }
    return result;
}

static int
swrast_draw_string(void *data, const char *text, int size)
{
    auto *vars = static_cast<struct swrast_vars *>(data);
    GLfloat raster[4];
    glGetFloatv(GL_CURRENT_RASTER_POSITION, raster);
    const GLfloat origin[2] = {raster[0], dm_get_pixel_height(vars->dmp) - raster[1]};
    return dm_gl_draw_text_at(vars->dmp, vars->fs, vars->fontNormal, size, text, origin);
}

static int
swrast_string_bounds(void *data, const char *text, int size, double *width, double *height)
{
    auto *vars = static_cast<struct swrast_vars *>(data);
    if (!vars || !vars->fs || vars->fontNormal == FONS_INVALID || !text) {
	if (width) *width = 0.0;
	if (height) *height = 0.0;
	return BRLCAD_ERROR;
    }
    fonsSetFont(vars->fs, vars->fontNormal);
    fonsSetSize(vars->fs, size);
    float bounds[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    fonsTextBounds(vars->fs, 0, 0, text, NULL, bounds);
    if (width) *width = bounds[2] - bounds[0];
    if (height) *height = bounds[3] - bounds[1];
    return BRLCAD_OK;
}

static struct dm *
swrast_open(void *context, void *UNUSED(interp), int argc, const char **argv)
{
    auto *view = static_cast<struct bview *>(context);
    if (!view || view->magic != BV_MAGIC)
	return DM_NULL;
    struct swrast_vars *vars;
    BU_GET(vars, struct swrast_vars);
    vars->v = view;
    const struct dm_extgl_context host = {
	DM_EXTGL_API, vars, swrast_make_current, swrast_framebuffer_size,
	NULL, swrast_capture, swrast_draw_string, swrast_string_bounds, NULL
    };
    struct dm *dmp = dm_gl_create(&dm_swrast, &host, swrast_release, argc, argv, NULL);
    if (!dmp)
	return DM_NULL;
    vars->dmp = dmp;
    dmp->i->dm_ctx = context;
    dmp->i->dm_vars.pub_vars = &vars->events;
    view->gv_width = dmp->i->dm_width > 0 ? dmp->i->dm_width :
	(view->gv_width ? view->gv_width : default_framebuffer_dimension);
    view->gv_height = dmp->i->dm_height > 0 ? dmp->i->dm_height :
	(view->gv_height ? view->gv_height : default_framebuffer_dimension);
    /* RGBA lets toolkit hosts consume the same buffer layout as native GL. */
    vars->ctx = OSMesaCreateContextExt(OSMESA_RGBA, depth_buffer_bits, 0, 0, NULL);
    auto *glvars = static_cast<struct gl_vars *>(dmp->i->m_vars);
    glvars->fast_wireframe = 1;
    glvars->fast_wireframe_active = 1;
    if (!vars->ctx || swrast_resize_buffer(vars, view->gv_width, view->gv_height) != BRLCAD_OK ||
	dm_gl_initialize(dmp) != BRLCAD_OK) {
	dm_close(dmp);
	return DM_NULL;
    }
    return dmp;
}

static int
swrast_open_fb(struct dm *dmp)
{
    struct fb_platform_specific *platform = fb_get_platform_specific(FB_SWFB_MAGIC);
    if (!platform)
	return BRLCAD_ERROR;
    platform->data = dmp;
    dmp->i->fbp = fb_open_existing("swrast", dm_get_width(dmp), dm_get_height(dmp), platform);
    fb_put_platform_specific(platform);
    dm_gl_own_fb(dmp);
    return dmp->i->fbp ? BRLCAD_OK : BRLCAD_ERROR;
}

#define SWVARS_MV_O(_m) offsetof(struct dm_swvars, _m)
static const struct bu_structparse dm_swvars_vparse[] = {
    {"%d", 1, "devmotionnotify", SWVARS_MV_O(devmotionnotify), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL},
    {"%d", 1, "devbuttonpress", SWVARS_MV_O(devbuttonpress), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL},
    {"%d", 1, "devbuttonrelease", SWVARS_MV_O(devbuttonrelease), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL},
    {"", 0, NULL, 0, BU_STRUCTPARSE_FUNC_NULL, NULL, NULL}
};

static int
swrast_internal_var(struct bu_vls *result, struct dm *dmp, const char *key)
{
    if (!dmp || !result)
	return BRLCAD_ERROR;
    if (!key)
	bu_vls_struct_print2(result, "dm internal software variables", dm_swvars_vparse,
	    static_cast<const char *>(dmp->i->dm_vars.pub_vars));
    else
	bu_vls_struct_item_named(result, dm_swvars_vparse, key,
	    static_cast<const char *>(dmp->i->dm_vars.pub_vars), ',');
    return BRLCAD_OK;
}

static int
swrast_event_cmp(struct dm *dmp, dm_event_t type, int event)
{
    const auto *events = static_cast<const struct dm_swvars *>(dmp->i->dm_vars.pub_vars);
    switch (type) {
	case DM_MOTION_NOTIFY: return event == events->devmotionnotify;
	case DM_BUTTON_PRESS: return event == events->devbuttonpress;
	case DM_BUTTON_RELEASE: return event == events->devbuttonrelease;
	default: return -1;
    }
}

static struct dm_impl dm_swrast_impl = []() {
    struct dm_impl impl = {};
    impl.dm_open = swrast_open;
    impl.dm_viable = dm_gl_viable;
    impl.dm_displaylist = 1;
    impl.dm_graphical = 1;
    impl.dm_top = 1;
    impl.dm_openFb = swrast_open_fb;
    impl.dm_internal_var = swrast_internal_var;
    impl.dm_event_cmp = swrast_event_cmp;
    impl.dm_name = "swrast";
    impl.dm_lname = "OSMesa swrast graphics";
    impl.graphics_system = "osmesa";
    return impl;
}();

struct dm dm_swrast = {DM_MAGIC, &dm_swrast_impl, 0};

#ifdef DM_PLUGIN
extern "C" COMPILER_DLLEXPORT const struct dm_plugin *
dm_plugin_info(void)
{
    static const struct dm_plugin info = {DM_API, &dm_swrast};
    return &info;
}
#endif

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
