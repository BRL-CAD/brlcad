/*                      D M - Q T G L . C P P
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
/** @file libdm/dm-qtgl.cpp
 *
 * QOpenGLWidget adapter for the common external-context display manager.
 */

#include "common.h"

/* First, so GL_SILENCE_DEPRECATION is defined before any Qt header
 * includes the macOS OpenGL headers. */
#include "dm-qtgl.h"

#include <cstring>
#include <QEvent>
#include <QImage>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QtMath>

#include "dm/util.h"
#include "../include/private.h"
#include "../include/gl_text.h"

static const int font_atlas_size = 512;

static void
qtgl_context_clear(struct qtgl_vars *vars, bool have_context)
{
    if (vars->dmp)
	dm_gl_context_clear(vars->dmp, have_context);
    if (vars->fs) {
	/* Fontstash owns CPU data as well as the atlas texture. */
	if (!have_context)
	    static_cast<GLFONScontext *>(vars->fs->params.userPtr)->tex = 0;
	glfonsDelete(vars->fs);
	vars->fs = NULL;
    }
    QObject::disconnect(vars->context_destroyed);
    vars->context = NULL;
}

static int
qtgl_make_current(void *data)
{
    auto *vars = static_cast<struct qtgl_vars *>(data);
    QOpenGLContext *context = vars->qw->context();
    if (!context || !context->isValid())
	return BRLCAD_ERROR;
    vars->qw->makeCurrent();
    if (QOpenGLContext::currentContext() != context)
	return BRLCAD_ERROR;
    context->functions()->glBindFramebuffer(GL_FRAMEBUFFER,
	vars->qw->defaultFramebufferObject());
    const bool replacement = vars->context != context;
    if (replacement) {
	if (vars->context)
	    qtgl_context_clear(vars, false);
	vars->context = context;
	vars->context_destroyed = QObject::connect(context,
	    &QOpenGLContext::aboutToBeDestroyed, vars->qw, [vars, context]() {
		vars->qw->makeCurrent();
		qtgl_context_clear(vars, QOpenGLContext::currentContext() == context);
	    }, Qt::DirectConnection);
    }
    if (!vars->fs) {
	vars->fs = glfonsCreate(font_atlas_size, font_atlas_size, FONS_ZERO_TOPLEFT);
	if (!vars->fs)
	    return BRLCAD_ERROR;
	vars->fontNormal = fonsAddFont(vars->fs, "sans",
	    bu_dir(NULL, 0, BU_DIR_DATA, "fonts", "ProFont.ttf", NULL));
	if (vars->fontNormal == FONS_INVALID) {
	    glfonsDelete(vars->fs);
	    vars->fs = NULL;
	    return BRLCAD_ERROR;
	}
    }
    if (replacement && vars->dmp && !vars->initializing) {
	vars->initializing = true;
	const int result = dm_gl_initialize(vars->dmp);
	vars->initializing = false;
	if (result != BRLCAD_OK) {
	    qtgl_context_clear(vars, true);
	    return result;
	}
    }
    return BRLCAD_OK;
}

static int
qtgl_framebuffer_size(void *data, int *width, int *height)
{
    auto *vars = static_cast<struct qtgl_vars *>(data);
    const qreal ratio = vars->qw->devicePixelRatioF();
    *width = qRound(vars->qw->width() * ratio);
    *height = qRound(vars->qw->height() * ratio);
    return BRLCAD_OK;
}

static int
qtgl_window_size(void *data, int *width, int *height)
{
    auto *vars = static_cast<struct qtgl_vars *>(data);
    *width = vars->qw->width();
    *height = vars->qw->height();
    return BRLCAD_OK;
}

static void
qtgl_release(void *data)
{
    auto *vars = static_cast<struct qtgl_vars *>(data);
    vars->dmp = NULL;
    qtgl_context_clear(vars, QOpenGLContext::currentContext() == vars->context);
    delete vars;
}

static int
qtgl_capture(void *data, unsigned char **image, int flip, int alpha)
{
    auto *vars = static_cast<struct qtgl_vars *>(data);
    const QImage captured = vars->qw->grabFramebuffer().convertToFormat(
	alpha ? QImage::Format_RGBA8888 : QImage::Format_RGB888);
    if (captured.isNull())
	return BRLCAD_ERROR;
    const size_t row_bytes = (size_t)captured.width() * (alpha ? 4 : 3);
    *image = static_cast<unsigned char *>(bu_malloc(row_bytes * captured.height(), "qtgl image"));
    for (int row = 0; row < captured.height(); ++row)
	memcpy(*image + row * row_bytes, captured.constScanLine(row), row_bytes);
    if (!flip)
	flip_display_image_vertically(*image, captured.width(), captured.height(), alpha);
    return BRLCAD_OK;
}

static int
qtgl_draw_string(void *data, const char *text, int size)
{
    auto *vars = static_cast<struct qtgl_vars *>(data);
    GLboolean valid;
    GLfloat raster[4];
    glGetBooleanv(GL_CURRENT_RASTER_POSITION_VALID, &valid);
    if (!valid)
	return BRLCAD_OK;
    glGetFloatv(GL_CURRENT_RASTER_POSITION, raster);
    const GLfloat origin[2] = {raster[0], dm_get_pixel_height(vars->dmp) - raster[1]};
    return dm_gl_draw_text_at(vars->dmp, vars->fs, vars->fontNormal,
	qRound(size * vars->qw->devicePixelRatioF()), text, origin);
}

static int
qtgl_string_bounds(void *data, const char *text, int size, double *width, double *height)
{
    auto *vars = static_cast<struct qtgl_vars *>(data);
    if (!vars || !vars->fs || vars->fontNormal == FONS_INVALID || !text) {
	if (width) *width = 0.0;
	if (height) *height = 0.0;
	return BRLCAD_ERROR;
    }
    fonsSetFont(vars->fs, vars->fontNormal);
    fonsSetSize(vars->fs, qRound(size * vars->qw->devicePixelRatioF()));
    float bounds[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    fonsTextBounds(vars->fs, 0, 0, text, NULL, bounds);
    if (width) *width = bounds[2] - bounds[0];
    if (height) *height = bounds[3] - bounds[1];
    return BRLCAD_OK;
}

static struct dm *
qtgl_open(void *context, void *UNUSED(interp), int argc, const char **argv)
{
    if (!context || static_cast<struct bview *>(context)->magic == BV_MAGIC)
	return DM_NULL;
    auto *vars = new struct qtgl_vars();
    vars->qw = static_cast<QOpenGLWidget *>(context);
    vars->fontNormal = FONS_INVALID;
    const struct dm_extgl_context host = {
	DM_EXTGL_API, vars, qtgl_make_current, qtgl_framebuffer_size,
	NULL, qtgl_capture, qtgl_draw_string, qtgl_string_bounds,
	qtgl_window_size
    };
    struct dm *dmp = dm_gl_open(&dm_qtgl, &host, qtgl_release, argc, argv);
    if (!dmp)
	return DM_NULL;
    vars->dmp = dmp;
    dmp->i->dm_ctx = context;
    dmp->i->dm_vars.pub_vars = &vars->events;
    return dmp;
}

static int
qtgl_event(struct dm *dmp, void *UNUSED(client_data), void *event)
{
    if (static_cast<QEvent *>(event)->type() == QEvent::Expose) {
	if (dm_make_current(dmp) != BRLCAD_OK)
	    return BRLCAD_ERROR;
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	dm_set_dirty(dmp, 1);
    }
    return BRLCAD_OK;
}


#define QTVARS_MV_O(_m) offsetof(struct dm_qtvars, _m)

static const struct bu_structparse dm_qtvars_vparse[] = {
    {"%d",      1,      "devmotionnotify",      QTVARS_MV_O(devmotionnotify),    BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%d",      1,      "devbuttonpress",       QTVARS_MV_O(devbuttonpress),     BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%d",      1,      "devbuttonrelease",     QTVARS_MV_O(devbuttonrelease),   BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"",        0,      (char *)0,              0,                      BU_STRUCTPARSE_FUNC_NULL, NULL, NULL }
};

static int
qtgl_internal_var(struct bu_vls *result, struct dm *dmp, const char *key)
{
    if (!dmp || !result) return -1;
    if (!key) {
        bu_vls_struct_print2(result, "dm internal Qt variables", dm_qtvars_vparse, (const char *)dmp->i->dm_vars.pub_vars);
        return 0;
    }
    bu_vls_struct_item_named(result, dm_qtvars_vparse, key, (const char *)dmp->i->dm_vars.pub_vars, ',');
    return 0;
}


static int
qtgl_event_cmp(struct dm *dmp, dm_event_t type, int event)
{
    const auto *events = static_cast<const struct dm_qtvars *>(dmp->i->dm_vars.pub_vars);
    switch (type) {
	case DM_MOTION_NOTIFY:
	    return event == events->devmotionnotify;
	case DM_BUTTON_PRESS:
	    return event == events->devbuttonpress;
	case DM_BUTTON_RELEASE:
	    return event == events->devbuttonrelease;
	default:
	    return -1;
    }
}

static struct dm_impl dm_qtgl_impl = []() {
    struct dm_impl impl = {};
    impl.dm_open = qtgl_open;
    impl.dm_viable = dm_gl_viable;
    impl.dm_displaylist = 1;
    impl.dm_graphical = 1;
    impl.dm_top = 1;
    impl.dm_doevent = qtgl_event;
    impl.dm_event_cmp = qtgl_event_cmp;
    impl.dm_internal_var = qtgl_internal_var;
    impl.dm_name = "qtgl";
    impl.dm_lname = "Qt Windows with OpenGL graphics";
    impl.graphics_system = "Qt";
    return impl;
}();

struct dm dm_qtgl = {DM_MAGIC, &dm_qtgl_impl, 0};

#ifdef DM_PLUGIN
extern "C" COMPILER_DLLEXPORT const struct dm_plugin *
dm_plugin_info(void)
{
    static const struct dm_plugin info = {DM_API, &dm_qtgl};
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
