/*                      D M - T O G L . C P P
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
/** @file libdm/togl/dm-togl.cpp
 *
 * Togl widget adapter for the common external-context display manager.
 *
 * The Togl widget creates the window and the OpenGL context on every Tk
 * platform (GLX, WGL or Cocoa).  This backend only hands that context to
 * extgl, which does all of the drawing.
 */

#include "common.h"

#include <cstring>

#include "tcl.h"
#include "tk.h"
#include "togl/togl.h"
#if !defined(_WIN32) && !defined(MAC_OSX_TK)
#  include <X11/Xproto.h>
#  include <X11/Xutil.h>
#  define DM_TOGL_X11
#endif

#include "bu/malloc.h"
#include "bu/str.h"
#include "bu/vls.h"
#include "dm.h"

#include "../dm-gl.h"
#include "../include/private.h"

extern "C" {
BRLCAD_DIAGNOSTIC_PUSH
BRLCAD_SUPPRESS_DIAGNOSTICS

#define STT_STATIC
#define FONS_STATIC
#define FONTSTASH_IMPLEMENTATION
#include "../fontstash/fontstash.h"
#define GLFONTSTASH_IMPLEMENTATION
#include "../fontstash/glfontstash.h"

BRLCAD_DIAGNOSTIC_POP
}

#include "../include/gl_text.h"

#define TOGL_WIDGET_CMD "togl3d"

extern "C" struct dm dm_togl;

static const int default_window_dimension = 512;

struct dm_toglvars {
    int devmotionnotify;
    int devbuttonpress;
    int devbuttonrelease;
};

struct togl_vars {
    struct dm *dmp;
    Tcl_Interp *interp;
    struct bu_vls widget;	/* Togl widget command */
    struct bu_vls owned;	/* window destroyed on close */
    struct FONScontext *fs;
    int font;
    struct dm_toglvars events;
};

/* Look the widget up on every use: it is a Tk widget, so it can be
 * destroyed from Tcl while the display manager still exists. */
static Togl *
togl_widget(struct togl_vars *vars)
{
    if (!vars || !vars->interp || Tcl_InterpDeleted(vars->interp))
	return NULL;
    return Togl3d_FromName(vars->interp, bu_vls_cstr(&vars->widget));
}

static int
togl_make_current(void *data)
{
    struct togl_vars *vars = (struct togl_vars *)data;
    Togl *togl = togl_widget(vars);
    if (!togl || Togl3d_MakeCurrent(togl) != 0)
	return BRLCAD_ERROR;
    if (!vars->fs && dm_gl_font_create(&vars->fs, &vars->font) != BRLCAD_OK)
	return BRLCAD_ERROR;
    return BRLCAD_OK;
}

static int
togl_framebuffer_size(void *data, int *width, int *height)
{
    Togl *togl = togl_widget((struct togl_vars *)data);
    if (!togl || Togl3d_FramebufferSize(togl, width, height) != 0)
	return BRLCAD_ERROR;
    return BRLCAD_OK;
}

static int
togl_window_size(void *data, int *width, int *height)
{
    Togl *togl = togl_widget((struct togl_vars *)data);
    if (!togl)
	return BRLCAD_ERROR;
    Tk_Window tkwin = Togl3d_TkWindow(togl);
    *width = Tk_Width(tkwin);
    *height = Tk_Height(tkwin);
    return BRLCAD_OK;
}

static int
togl_present(void *data)
{
    Togl *togl = togl_widget((struct togl_vars *)data);
    if (!togl || Togl3d_SwapBuffers(togl) != 0)
	return BRLCAD_ERROR;
    return BRLCAD_OK;
}

#ifdef DM_TOGL_X11
static int
togl_configure(struct dm *dmp, int force)
{
    const int old_width = dm_get_width(dmp);
    const int old_height = dm_get_height(dmp);
    if (dm_gl_configure(dmp, force) != BRLCAD_OK)
	return BRLCAD_ERROR;
    /* GLX may keep drawing at the old size until a swap after a resize. */
    if (old_width != dm_get_width(dmp) || old_height != dm_get_height(dmp))
	return togl_present(dm_gl_data(dmp));
    return BRLCAD_OK;
}
#endif

#ifdef DM_TOGL_X11
/* Some GLX providers expose the presented image only through the X window,
 * while GL_FRONT reads an empty buffer. */
static int
togl_capture_window(struct togl_vars *vars, unsigned char **image, int flip, int alpha)
{
    *image = NULL;
    Tk_Window tkwin = Togl3d_TkWindow(togl_widget(vars));
    const int width = dm_get_pixel_width(vars->dmp);
    const int height = dm_get_pixel_height(vars->dmp);
    if (!tkwin || width <= 0 || height <= 0)
	return BRLCAD_ERROR;

    /* X refuses to read a window that is hidden or partly off the screen,
     * and Tk exits on X errors nobody handles. */
    Tk_ErrorHandler handler = Tk_CreateErrorHandler(Tk_Display(tkwin),
	BadMatch, X_GetImage, -1, NULL, NULL);
    XImage *captured = XGetImage(Tk_Display(tkwin), Tk_WindowId(tkwin),
	0, 0, width, height, AllPlanes, ZPixmap);
    Tk_DeleteErrorHandler(handler);
    if (!captured)
	return BRLCAD_ERROR;
    const unsigned long masks[3] = {captured->red_mask, captured->green_mask, captured->blue_mask};
    if (!masks[0] || !masks[1] || !masks[2]) {
	XDestroyImage(captured);
	return BRLCAD_ERROR;
    }

    const size_t channels = alpha ? 4 : 3;
    *image = (unsigned char *)bu_malloc((size_t)width * height * channels, "X window image");
    unsigned char *output = *image;
    for (int row = 0; row < height; ++row) {
	const int source_row = flip ? row : height - row - 1;
	for (int column = 0; column < width; ++column, output += channels) {
	    const unsigned long pixel = XGetPixel(captured, column, source_row);
	    for (size_t i = 0; i < 3; ++i) {
		/* Dividing by a mask's lowest bit shifts its channel down. */
		const unsigned long unit = masks[i] & (~masks[i] + 1);
		output[i] = (unsigned char)((pixel & masks[i]) / unit * 255 / (masks[i] / unit));
	    }
	    if (alpha)
		output[3] = 255;
	}
    }
    XDestroyImage(captured);
    return BRLCAD_OK;
}
#endif

/* Read the presented frame: after a swap the back buffer no longer holds
 * the image the user sees. */
static int
togl_capture(void *data, unsigned char **image, int flip, int alpha)
{
    struct togl_vars *vars = (struct togl_vars *)data;
    if (togl_make_current(vars) != BRLCAD_OK)
	return BRLCAD_ERROR;
    glFinish();
#ifdef DM_TOGL_X11
    return togl_capture_window(vars, image, flip, alpha);
#else
    return gl_capture_buffer(vars->dmp, image, flip, alpha, GL_FRONT);
#endif
}

static int
togl_font_size(struct togl_vars *vars, int size)
{
    return size * Togl3d_PixelScale(togl_widget(vars));
}

static int
togl_draw_string(void *data, const char *text, int size)
{
    struct togl_vars *vars = (struct togl_vars *)data;
    return dm_gl_draw_raster_text(vars->dmp, vars->fs, vars->font,
	togl_font_size(vars, size), text);
}

static int
togl_string_bounds(void *data, const char *text, int size, double *width, double *height)
{
    struct togl_vars *vars = (struct togl_vars *)data;
    if (!vars) {
	if (width) *width = 0.0;
	if (height) *height = 0.0;
	return BRLCAD_ERROR;
    }
    return dm_gl_text_size(vars->fs, vars->font, togl_font_size(vars, size),
	text, width, height);
}

/* Give the destination a context sharing display lists with the source's,
 * or give the source a private context when there is no destination. */
static int
togl_share_dlist(struct dm *source, struct dm *destination)
{
    if (!source || (destination &&
	!BU_STR_EQUAL(source->i->dm_name, destination->i->dm_name)))
	return BRLCAD_ERROR;
    struct dm *target = destination ? destination : source;
    struct togl_vars *vars = (struct togl_vars *)dm_gl_data(target);
    Togl *togl = togl_widget(vars);
    Togl *share = destination ? togl_widget((struct togl_vars *)dm_gl_data(source)) : NULL;
    if (!togl || (destination && !share))
	return BRLCAD_ERROR;

    /* The caches and the font atlas live in the context being replaced.
     * If Togl cannot replace it, they refill on their next use. */
    if (togl_make_current(vars) != BRLCAD_OK)
	return BRLCAD_ERROR;
    gl_dlist_cache_clear(target, 1);
    gl_texture_cache_clear(target, 1);
    dm_gl_font_destroy(&vars->fs, true);
    vars->font = FONS_INVALID;
    if (Togl3d_ShareLists(togl, share) != 0)
	return BRLCAD_ERROR;

    struct gl_vars *glvars = (struct gl_vars *)target->i->m_vars;
    glvars->i.faceFlag = 0;
    if (dm_gl_initialize(target) != BRLCAD_OK)
	return BRLCAD_ERROR;

    /* A new context starts with default state, so put back what the
     * display had set. */
    fastf_t bounds[6];
    for (int i = 0; i < 3; ++i) {
	bounds[2 * i] = target->i->dm_clipmin[i];
	bounds[2 * i + 1] = target->i->dm_clipmax[i];
    }
    if (glvars->cueing_on)
	glEnable(GL_FOG);
    if (gl_setTransparency(target, glvars->transparency_on) != BRLCAD_OK)
	return BRLCAD_ERROR;
    return gl_setWinBounds(target, bounds);
}

static int
togl_eval(Tcl_Interp *interp, size_t objc, const char *argv[])
{
    Tcl_Obj *command = Tcl_NewListObj(0, NULL);
    Tcl_IncrRefCount(command);
    for (size_t i = 0; i < objc; i++)
	Tcl_ListObjAppendElement(interp, command, Tcl_NewStringObj(argv[i], -1));
    int result = Tcl_EvalObjEx(interp, command, TCL_EVAL_DIRECT);
    Tcl_DecrRefCount(command);
    return result;
}

static void
togl_release(void *data)
{
    struct togl_vars *vars = (struct togl_vars *)data;
    vars->dmp = NULL;
    if (vars->fs)
	dm_gl_font_destroy(&vars->fs, togl_make_current(vars) == BRLCAD_OK);
    if (vars->interp && !Tcl_InterpDeleted(vars->interp) &&
	bu_vls_strlen(&vars->owned) && Tk_MainWindow(vars->interp) &&
	Tk_NameToWindow(vars->interp, bu_vls_cstr(&vars->owned),
	    Tk_MainWindow(vars->interp))) {
	const char *cmd[] = {"destroy", bu_vls_cstr(&vars->owned)};
	(void)togl_eval(vars->interp, sizeof(cmd) / sizeof(cmd[0]), cmd);
    }
    Tcl_ResetResult(vars->interp);
    bu_vls_free(&vars->widget);
    bu_vls_free(&vars->owned);
    BU_PUT(vars, struct togl_vars);
}

static int
togl_viable(const char *UNUSED(dpy_string))
{
    return 1;
}

static struct dm *
togl_open(void *UNUSED(ctx), void *vinterp, int argc, const char **argv)
{
    Tcl_Interp *interp = (Tcl_Interp *)vinterp;
    Tk_Window mainwin = NULL;
    struct bu_vls init_proc = BU_VLS_INIT_ZERO;

    if (!interp || (mainwin = Tk_MainWindow(interp)) == NULL)
	return DM_NULL;

    /* The widget command lives in the Togl library; register it on first use. */
    Tcl_CmdInfo info;
    if (!Tcl_GetCommandInfo(interp, TOGL_WIDGET_CMD, &info) &&
	Togl3d_Init(interp) != TCL_OK) {
	bu_log("dm-togl: cannot initialize Togl: %s\n", Tcl_GetStringResult(interp));
	return DM_NULL;
    }

    struct togl_vars *vars;
    BU_GET(vars, struct togl_vars);
    vars->interp = interp;
    vars->font = FONS_INVALID;
    bu_vls_init(&vars->widget);
    bu_vls_init(&vars->owned);
    vars->events.devmotionnotify = LASTEvent;
    vars->events.devbuttonpress = LASTEvent;
    vars->events.devbuttonrelease = LASTEvent;

    const struct dm_extgl_context host = {
	DM_EXTGL_API, vars, togl_make_current, togl_framebuffer_size,
	togl_present, togl_capture, togl_draw_string, togl_string_bounds,
	togl_window_size
    };
    struct dm *dmp = dm_gl_create(&dm_togl, &host, togl_release, argc, argv, &init_proc);
    if (!dmp) {
	bu_vls_free(&init_proc);
	return DM_NULL;
    }
    vars->dmp = dmp;
    dmp->i->dm_vars.pub_vars = &vars->events;
    dmp->i->dm_interp = interp;
    dmp->i->dm_aspect = 1.0;

    /* Same fallback as swrast: the screen size is not reliably available
     * from the main window before it is mapped (Aqua). */
    if (dmp->i->dm_width == 0)
	dmp->i->dm_width = default_window_dimension;
    if (dmp->i->dm_height == 0)
	dmp->i->dm_height = default_window_dimension;

    const char *path = bu_vls_cstr(&dmp->i->dm_pathName);
    struct bu_vls width = BU_VLS_INIT_ZERO;
    struct bu_vls height = BU_VLS_INIT_ZERO;
    bu_vls_sprintf(&width, "%d", dmp->i->dm_width);
    bu_vls_sprintf(&height, "%d", dmp->i->dm_height);

    /* A toplevel display gets a toplevel at the path holding the widget;
     * an embedded display is the widget itself. */
    int ok = 1;
    if (dmp->i->dm_top) {
	const char *top[] = {"toplevel", path};
	ok = togl_eval(interp, sizeof(top) / sizeof(top[0]), top) == TCL_OK;
	bu_vls_sprintf(&vars->widget, "%s.togl", path);
    } else {
	bu_vls_sprintf(&vars->widget, "%s", path);
    }
    bu_vls_sprintf(&vars->owned, "%s", path);
    if (ok) {
	const char *create[] = {TOGL_WIDGET_CMD, bu_vls_cstr(&vars->widget),
	    "-width", bu_vls_cstr(&width), "-height", bu_vls_cstr(&height),
	    "-rgba", "true", "-double", "true", "-depth", "true"};
	ok = togl_eval(interp, sizeof(create) / sizeof(create[0]), create) == TCL_OK;
    }
    /* The widget dies with its command, and applications name their own
     * commands after the display's path, so keep Togl's under another name. */
    if (ok && !dmp->i->dm_top) {
	bu_vls_strcat(&vars->widget, ".togl");
	const char *rename[] = {"rename", path, bu_vls_cstr(&vars->widget)};
	ok = togl_eval(interp, sizeof(rename) / sizeof(rename[0]), rename) == TCL_OK;
    }
    if (ok && dmp->i->dm_top) {
	const char *pack[] = {"pack", bu_vls_cstr(&vars->widget),
	    "-expand", "1", "-fill", "both"};
	ok = togl_eval(interp, sizeof(pack) / sizeof(pack[0]), pack) == TCL_OK;
    }
    bu_vls_free(&width);
    bu_vls_free(&height);

    Togl *togl = ok ? togl_widget(vars) : NULL;
    Tk_Window tkwin = togl ? Togl3d_TkWindow(togl) : NULL;
    if (!tkwin) {
	bu_log("dm-togl: failed to open %s: %s\n", path, Tcl_GetStringResult(interp));
	bu_vls_free(&init_proc);
	(void)dm_close(dmp);
	return DM_NULL;
    }

    Tk_Window pathwin = Tk_NameToWindow(interp, path, mainwin);
    bu_vls_sprintf(&dmp->i->dm_tkName, "%s", Tk_Name(pathwin ? pathwin : tkwin));

    if (bu_vls_strlen(&init_proc) > 0) {
	struct bu_vls str = BU_VLS_INIT_ZERO;
	bu_vls_sprintf(&str, "%s %s\n", bu_vls_cstr(&init_proc), path);
	int result = Tcl_Eval(interp, bu_vls_cstr(&str));
	bu_vls_free(&str);
	if (result != TCL_OK) {
	    bu_vls_free(&init_proc);
	    (void)dm_close(dmp);
	    return DM_NULL;
	}
    }
    bu_vls_free(&init_proc);

    /* Events MGED routes to this display arrive on the widget's window. */
    Tk_MakeWindowExist(tkwin);
    dmp->i->dm_id = Tk_WindowId(tkwin);

    if (dm_make_current(dmp) != BRLCAD_OK || dm_gl_initialize(dmp) != BRLCAD_OK) {
	(void)dm_close(dmp);
	return DM_NULL;
    }
    return dmp;
}

static int
togl_doevent(struct dm *dmp, void *UNUSED(client_data), void *vevent)
{
    XEvent *event = (XEvent *)vevent;
    if (!event)
	return BRLCAD_ERROR;
    /* MGED's generic handler stops Tk from dispatching the structure events
     * it handles, so the widget would never see its own map and resize. */
    if (event->type == ConfigureNotify || event->type == MapNotify ||
	event->type == UnmapNotify) {
	Togl *togl = togl_widget((struct togl_vars *)dm_gl_data(dmp));
	if (togl)
	    (void)Togl3d_HandleEvent(togl, event);
    }
#ifndef MAC_OSX_TK
    /* On Aqua the view keeps its own image, and Tk sends an Expose whenever
     * anything in the toplevel redraws.  Rendering again here would loop with
     * the status labels that every frame updates. */
    if (event->type == Expose && event->xexpose.count == 0) {
	if (dm_make_current(dmp) != BRLCAD_OK)
	    return BRLCAD_ERROR;
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	dm_set_dirty(dmp, 1);
    }
#endif
    return TCL_OK;
}

static int
togl_geometry_request(struct dm *dmp, int width, int height)
{
    if (!dmp)
	return -1;
    struct togl_vars *vars = (struct togl_vars *)dm_gl_data(dmp);
    Togl *togl = togl_widget(vars);
    if (!togl)
	return -1;
    Tk_GeometryRequest(Togl3d_TkWindow(togl), width, height);
    return 0;
}

#define TOGLVARS_MV_O(_m) offsetof(struct dm_toglvars, _m)

static const struct bu_structparse dm_toglvars_vparse[] = {
    {"%d", 1, "devmotionnotify", TOGLVARS_MV_O(devmotionnotify), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%d", 1, "devbuttonpress", TOGLVARS_MV_O(devbuttonpress), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%d", 1, "devbuttonrelease", TOGLVARS_MV_O(devbuttonrelease), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"", 0, (char *)0, 0, BU_STRUCTPARSE_FUNC_NULL, NULL, NULL }
};

static int
togl_internal_var(struct bu_vls *result, struct dm *dmp, const char *key)
{
    if (!dmp || !result)
	return -1;
    if (!key) {
	bu_vls_struct_print2(result, "dm internal Togl variables", dm_toglvars_vparse,
	    (const char *)dmp->i->dm_vars.pub_vars);
	return 0;
    }
    bu_vls_struct_item_named(result, dm_toglvars_vparse, key,
	(const char *)dmp->i->dm_vars.pub_vars, ',');
    return 0;
}

static int
togl_event_cmp(struct dm *dmp, dm_event_t type, int event)
{
    const struct dm_toglvars *events = (const struct dm_toglvars *)dmp->i->dm_vars.pub_vars;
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

static struct dm_impl dm_togl_impl = []() {
    struct dm_impl impl = {};
    impl.dm_open = togl_open;
#ifdef DM_TOGL_X11
    impl.dm_configureWin = togl_configure;
#endif
    impl.dm_viable = togl_viable;
    impl.dm_displaylist = 1;
    impl.dm_graphical = 1;
    impl.dm_top = 1;
    impl.dm_doevent = togl_doevent;
    impl.dm_geometry_request = togl_geometry_request;
    impl.dm_event_cmp = togl_event_cmp;
    impl.dm_internal_var = togl_internal_var;
    impl.dm_share_dlist = togl_share_dlist;
    impl.dm_name = "togl";
    impl.dm_lname = "Tk Togl widget with OpenGL graphics";
    impl.graphics_system = "Tk";
    return impl;
}();

struct dm dm_togl = {DM_MAGIC, &dm_togl_impl, 0};

#ifdef DM_PLUGIN
extern "C" COMPILER_DLLEXPORT const struct dm_plugin *
dm_plugin_info(void)
{
    static const struct dm_plugin info = {DM_API, &dm_togl};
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
