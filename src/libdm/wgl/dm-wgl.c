/*                       D M - W G L . C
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
/** @file libdm/dm-wgl.c
 *
 *  A Windows OpenGL (wgl) Display Manager.
 *
 */

#include "common.h"

#include "tk.h"
/* needed for TkWinGetHWND() */
#include "tkWinInt.h"

#undef VMIN		/* is used in vmath.h, too */

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "vmath.h"
#include "bn.h"
#include "bv/defines.h"
#include "dm.h"
#include "../null/dm-Null.h"
#include "../dm-gl.h"
#include "./dm-wgl.h"
#include "./fb_wgl.h"

#include "../include/private.h"

#define WGL_FONT_GLYPH_COUNT 256

static int wgl_configureWin(struct dm *dmp, int force);
static int wgl_make_current(void *data);

static int
wgl_tcl_command(Tcl_Interp *interp, int argc, const char *const *argv)
{
    Tcl_Obj *command = Tcl_NewListObj(0, NULL);
    Tcl_IncrRefCount(command);
    for (int i = 0; i < argc; ++i)
	Tcl_ListObjAppendElement(interp, command, Tcl_NewStringObj(argv[i], -1));
    int result = Tcl_EvalObjEx(interp, command, 0);
    Tcl_DecrRefCount(command);
    return result;
}

static void
WGLEventProc(ClientData clientData, XEvent *UNUSED(eventPtr))
{
    struct dm *dmp = (struct dm *)clientData;
    struct dm_wglvars *pubvars = (struct dm_wglvars *)dmp->i->dm_vars.pub_vars;
    /* Need to make things visible after a Window minimization, but don't
       want the out-of-date visual - for now, do two swaps.  If there's some
       way to trigger a Window re-draw without doing buffer swaps, that would
       be preferable... */
    SwapBuffers(pubvars->hdc);
    SwapBuffers(pubvars->hdc);
}

int
wgl_share_dlist(struct dm *source, struct dm *destination)
{
    if (!source || (destination &&
	(!BU_STR_EQUAL(source->i->dm_name, destination->i->dm_name) ||
	 bu_vls_strcmp(&source->i->dm_dName, &destination->i->dm_dName))))
	return BRLCAD_ERROR;
    struct dm *target = destination ? destination : source;
    struct wgl_vars *vars = (struct wgl_vars *)dm_gl_data(target);
    struct wgl_vars *shared = (struct wgl_vars *)dm_gl_data(source);
    HGLRC context = wglCreateContext(vars->pub->hdc);
    if (!context)
	return BRLCAD_ERROR;
    if ((destination && !wglShareLists(shared->glxc, context)) ||
	dm_make_current(target) != BRLCAD_OK) {
	wglDeleteContext(context);
	return BRLCAD_ERROR;
    }
    gl_dlist_cache_clear(target, 1);
    gl_texture_cache_clear(target, 1);
    HGLRC previous = vars->glxc;
    const GLuint old_font = vars->fontOffset;
    const int old_displaylist = target->i->dm_displaylist;
    struct gl_vars *glvars = (struct gl_vars *)target->i->m_vars;
    const int old_face = glvars->i.faceFlag;
    vars->glxc = context;
    int result = wgl_make_current(vars);
    if (result == BRLCAD_OK) {
	vars->fontOffset = glGenLists(WGL_FONT_GLYPH_COUNT);
	if (!vars->fontOffset)
	    result = BRLCAD_ERROR;
    }
    if (result == BRLCAD_OK) {
	target->i->dm_displaylist = destination ? source->i->dm_displaylist :
	    (int)(vars->fontOffset + WGL_FONT_GLYPH_COUNT);
	glvars->i.faceFlag = 0;
	result = dm_gl_initialize(target);
    }
    if (result != BRLCAD_OK) {
	vars->glxc = previous;
	vars->fontOffset = old_font;
	target->i->dm_displaylist = old_displaylist;
	glvars->i.faceFlag = old_face;
	(void)wgl_make_current(vars);
	wglDeleteContext(context);
	return result;
    }
    wgl_fb_context(target->i->fbp, context);
    wglDeleteContext(previous);
    return BRLCAD_OK;
}

static void
wgl_release(void *data)
{
    struct wgl_vars *vars = (struct wgl_vars *)data;
    struct dm_wglvars *pub = vars->pub;
    if (vars->glxc) {
	if (wglGetCurrentContext() == vars->glxc)
	    wglMakeCurrent(NULL, NULL);
	wglDeleteContext(vars->glxc);
    }
    if (pub->fontstruct)
	DeleteObject(pub->fontstruct);
    if (pub->hdc)
	ReleaseDC(vars->hwnd, pub->hdc);
    if (pub->xtkwin) {
	Tk_DeleteEventHandler(pub->xtkwin, VisibilityChangeMask, WGLEventProc, (ClientData)vars->dmp);
	Tk_DestroyWindow(pub->xtkwin);
    }
    if (pub->dpy && pub->cmap)
	XFreeColormap(pub->dpy, pub->cmap);
    bu_free(pub, "WGL window variables");
    bu_free(vars, "WGL context variables");
}

int
wgl_viable(const char *UNUSED(dpy_string))
{
    return 1;
}


/*
 * Output a string.
 * The starting position of the beam is as specified.
 */
static int
wgl_draw_string(void *data, const char *text, int UNUSED(size))
{
    struct wgl_vars *vars = (struct wgl_vars *)data;
    glListBase(vars->fontOffset);
    glCallLists((GLsizei)strlen(text), GL_UNSIGNED_BYTE, text);
    return BRLCAD_OK;
}

/* currently, get a double buffered rgba visual that works with Tk and
 * OpenGL
 */
static int
wgl_choose_visual(struct dm *dmp)
{
    struct gl_vars *mvars = (struct gl_vars *)dmp->i->m_vars;
    struct dm_wglvars *pubvars = (struct dm_wglvars *)dmp->i->dm_vars.pub_vars;
    int iPixelFormat;
    PIXELFORMATDESCRIPTOR pfd;

    /* Try to satisfy the above desires with a color visual of the
     * greatest depth */

    memset(&pfd, 0, sizeof(PIXELFORMATDESCRIPTOR));

    iPixelFormat = GetPixelFormat(pubvars->hdc);

    if (iPixelFormat) {
	bu_log("wgl_choose_visual: the window already has pixel format %d\n", iPixelFormat);
	return 0;
    }

    pfd.nSize = sizeof(PIXELFORMATDESCRIPTOR);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 24;
    pfd.cDepthBits = 32;
    pfd.iLayerType = PFD_MAIN_PLANE;

    mvars->zbuf = 1;
    iPixelFormat = ChoosePixelFormat(pubvars->hdc, &pfd);
    if (!iPixelFormat || !SetPixelFormat(pubvars->hdc, iPixelFormat, &pfd))
	return 0;
    struct wgl_vars *vars = (struct wgl_vars *)dm_gl_data(dmp);
    if (!DescribePixelFormat(pubvars->hdc, iPixelFormat, sizeof(vars->format), &vars->format))
	return 0;
    pubvars->vip = &vars->format;
    mvars->depth = vars->format.cDepthBits;
    return 1;
}


/*
 *  Either initially, or on resize/reshape of the window,
 *  sense the actual size of the window, and perform any
 *  other initializations of the window configuration.
 *
 * also change font size if necessary
 */
static int
wgl_font_height(struct dm *dmp)
{
    static const struct { int width_limit; int height; } sizes[] = {
	{582, 14}, {679, 15}, {776, 16}, {873, 17}, {970, 18},
	{1067, 19}, {1164, 20}, {1261, 21}, {1358, 22}, {1455, 23},
	{1552, 24}, {1649, 25}, {1746, 26}, {1843, 27}, {1940, 28}
    };
    if (DM_VALID_FONT_SIZE(dmp->i->dm_fontsize))
	return dmp->i->dm_fontsize;
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
	if (dmp->i->dm_width < sizes[i].width_limit)
	    return sizes[i].height;
    }
    return sizes[sizeof(sizes) / sizeof(sizes[0]) - 1].height + 1;
}

static int
wgl_configureWin(struct dm *dmp, int force)
{
    struct wgl_vars *vars = (struct wgl_vars *)dm_gl_data(dmp);
    struct dm_wglvars *pub = vars->pub;
    const int old_width = dm_get_width(dmp);
    const int old_height = dm_get_height(dmp);
    if (dm_gl_configure(dmp, force) != BRLCAD_OK)
	return BRLCAD_ERROR;
    if (!force && old_width == dm_get_width(dmp) && old_height == dm_get_height(dmp))
	return BRLCAD_OK;
    LOGFONT description = {0};
    description.lfHeight = wgl_font_height(dmp);
    const LONG legacy_font_orientation = 10;
    description.lfOrientation = legacy_font_orientation;
    description.lfWeight = FW_NORMAL;
    description.lfCharSet = ANSI_CHARSET;
    description.lfOutPrecision = OUT_DEFAULT_PRECIS;
    description.lfClipPrecision = CLIP_DEFAULT_PRECIS;
    description.lfQuality = DEFAULT_QUALITY;
    description.lfPitchAndFamily = DEFAULT_PITCH | FF_DONTCARE;
    HFONT font = CreateFontIndirect(&description);
    if (!font)
	return BRLCAD_ERROR;
    HGDIOBJ previous = SelectObject(pub->hdc, font);
    if (!previous || previous == HGDI_ERROR) {
	DeleteObject(font);
	return BRLCAD_ERROR;
    }
    BOOL loaded = wglUseFontBitmaps(pub->hdc, 0, WGL_FONT_GLYPH_COUNT, vars->fontOffset);
    SelectObject(pub->hdc, previous);
    if (!loaded) {
	DeleteObject(font);
	return BRLCAD_ERROR;
    }
    if (pub->fontstruct)
	DeleteObject(pub->fontstruct);
    pub->fontstruct = font;
    return BRLCAD_OK;
}

static int
wgl_make_current(void *data)
{
    struct wgl_vars *vars = (struct wgl_vars *)data;
    return vars->glxc && vars->pub->hdc && wglMakeCurrent(vars->pub->hdc, vars->glxc)
	? BRLCAD_OK : BRLCAD_ERROR;
}

static int
wgl_present(void *data)
{
    struct wgl_vars *vars = (struct wgl_vars *)data;
    return SwapBuffers(vars->pub->hdc) ? BRLCAD_OK : BRLCAD_ERROR;
}

static int
wgl_framebuffer_size(void *data, int *width, int *height)
{
    struct wgl_vars *vars = (struct wgl_vars *)data;
    RECT client;
    if (!GetClientRect(vars->hwnd, &client))
	return BRLCAD_ERROR;
    *width = client.right - client.left;
    *height = client.bottom - client.top;
    return BRLCAD_OK;
}

static int
wgl_capture(void *data, unsigned char **image, int flip, int alpha)
{
    struct wgl_vars *vars = (struct wgl_vars *)data;
    return gl_getDisplayImage(vars->dmp, image, flip, alpha);
}

static int
wgl_doevent(struct dm *dmp, void *UNUSED(vclientData), void *veventPtr)
{
    XEvent *eventPtr= (XEvent *)veventPtr;
    if (!eventPtr || dm_make_current(dmp) != BRLCAD_OK)
	return BRLCAD_ERROR;

    if (eventPtr->type == Expose && eventPtr->xexpose.count == 0) {
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        dm_set_dirty(dmp, 1);
        /* no further processing for this event */
        return TCL_RETURN;
    }
    /* allow further processing of this event */
    return TCL_OK;
}


int
wgl_openFb(struct dm *dmp)
{
    struct fb_platform_specific *fb_ps;
    struct wgl_fb_info *wfb_ps;
    struct gl_vars *mvars = (struct gl_vars *)dmp->i->m_vars;
    struct dm_wglvars *pubvars = (struct dm_wglvars *)dmp->i->dm_vars.pub_vars;
    struct wgl_vars *privars = (struct wgl_vars *)dm_gl_data(dmp);

    fb_ps = fb_get_platform_specific(FB_WGL_MAGIC);
    if (!fb_ps)
	return BRLCAD_ERROR;
    wfb_ps = (struct wgl_fb_info *)fb_ps->data;
    wfb_ps->dpy = pubvars->dpy;
    wfb_ps->win = pubvars->win;
    wfb_ps->cmap = pubvars->cmap;
    wfb_ps->vip = pubvars->vip;
    wfb_ps->hdc = pubvars->hdc;
    wfb_ps->glxc = privars->glxc;
    wfb_ps->double_buffer = mvars->doublebuffer;
    wfb_ps->soft_cmap = 0;
    dmp->i->fbp = fb_open_existing("wgl", dm_get_width(dmp), dm_get_height(dmp), fb_ps);
    fb_put_platform_specific(fb_ps);
    dm_gl_own_fb(dmp);
    return dmp->i->fbp ? BRLCAD_OK : BRLCAD_ERROR;
}

int
wgl_geometry_request(struct dm *dmp, int width, int height)
{
    if (!dmp) return -1;
    struct dm_wglvars *pubvars = (struct dm_wglvars *)dmp->i->dm_vars.pub_vars;
    Tk_GeometryRequest(pubvars->xtkwin, width, height);
    return 0;
}

#define WGLVARS_MV_O(_m) offsetof(struct dm_wglvars, _m)

struct bu_structparse dm_wglvars_vparse[] = {
    {"%x",      1,      "dpy",                  WGLVARS_MV_O(dpy),        BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%x",      1,      "win",                  WGLVARS_MV_O(win),        BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%x",      1,      "top",                  WGLVARS_MV_O(top),        BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%x",      1,      "tkwin",                WGLVARS_MV_O(xtkwin),     BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%d",      1,      "depth",                WGLVARS_MV_O(depth),      BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%x",      1,      "cmap",                 WGLVARS_MV_O(cmap),       BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%x",      1,      "vip",                  WGLVARS_MV_O(vip),        BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%x",      1,      "fontstruct",           WGLVARS_MV_O(fontstruct), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%x",      1,      "hdc",                  WGLVARS_MV_O(hdc),        BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%d",      1,      "devmotionnotify",      WGLVARS_MV_O(devmotionnotify),    BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%d",      1,      "devbuttonpress",       WGLVARS_MV_O(devbuttonpress),     BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%d",      1,      "devbuttonrelease",     WGLVARS_MV_O(devbuttonrelease),   BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"",        0,      (char *)0,              0,                      BU_STRUCTPARSE_FUNC_NULL, NULL, NULL }
};

int
wgl_internal_var(struct bu_vls *result, struct dm *dmp, const char *key)
{
    if (!dmp || !result) return -1;
    if (!key) {
        // Print all current vars
        bu_vls_struct_print2(result, "dm internal WGL variables", dm_wglvars_vparse, (const char *)dmp->i->dm_vars.pub_vars);
        return 0;
    }
    // Print specific var
    bu_vls_struct_item_named(result, dm_wglvars_vparse, key, (const char *)dmp->i->dm_vars.pub_vars, ',');
    return 0;
}

int
wgl_event_cmp(struct dm *dmp, dm_event_t type, int event)
{
    struct dm_wglvars *pubvars = (struct dm_wglvars *)dmp->i->dm_vars.pub_vars;
    switch (type) {
	case DM_MOTION_NOTIFY:
	    return (event == pubvars->devmotionnotify) ? 1 : 0;
	    break;
	case DM_BUTTON_PRESS:
	    return (event == pubvars->devbuttonpress) ? 1 : 0;
	    break;
	case DM_BUTTON_RELEASE:
	    return (event == pubvars->devbuttonrelease) ? 1 : 0;
	    break;
	default:
	    return -1;
	    break;
    };
}

struct dm *wgl_open(void *ctx, void *vinterp, int argc, const char **argv);

static struct dm_impl dm_wgl_impl = {
    .dm_open = wgl_open,
    .dm_displaylist = 1,
    .dm_viable = wgl_viable,
    .dm_configureWin = wgl_configureWin,
    .dm_doevent = wgl_doevent,
    .dm_openFb = wgl_openFb,
    .dm_geometry_request = wgl_geometry_request,
    .dm_internal_var = wgl_internal_var,
    .dm_event_cmp = wgl_event_cmp,
    .dm_share_dlist = wgl_share_dlist,
    .dm_graphical = 1,
    .graphics_system = "Tk",
    .dm_name = "wgl",
    .dm_lname = "Windows with OpenGL graphics",
    .dm_top = 1
};

struct dm *
wgl_open(void *UNUSED(ctx), void *vinterp, int argc, const char *argv[])
{
    int make_square = -1;
    struct bu_vls str = BU_VLS_INIT_ZERO;
    struct bu_vls init_proc_vls = BU_VLS_INIT_ZERO;
    struct gl_vars *mvars = NULL;
    struct dm *dmp = NULL;
    Tcl_Interp *interp = (Tcl_Interp *)vinterp;
    Tk_Window tkwin;
    HWND hwnd;
    HDC hdc;
    int gotvisual;

    if (!interp || (tkwin = Tk_MainWindow(interp)) == NULL)
	return DM_NULL;
    struct wgl_vars *privars;
    struct dm_wglvars *pubvars;
    BU_ALLOC(privars, struct wgl_vars);
    BU_ALLOC(pubvars, struct dm_wglvars);
    privars->pub = pubvars;
    const struct dm_extgl_context host = {
	DM_EXTGL_API, privars, wgl_make_current, wgl_framebuffer_size,
	wgl_present, wgl_capture, wgl_draw_string, NULL, NULL
    };
    dmp = dm_gl_create(&dm_wgl, &host, wgl_release, argc, argv, &init_proc_vls);
    if (!dmp)
	return DM_NULL;
    privars->dmp = dmp;
    dmp->i->dm_vars.pub_vars = pubvars;
    dmp->i->dm_interp = interp;
    dmp->i->dm_fontsize = 0;
    mvars = (struct gl_vars *)dmp->i->m_vars;

    if (bu_vls_strlen(&dmp->i->dm_dName) == 0) {
	/* DISPLAY names an X server and is not meaningful to WGL.  Unix-like
	 * shells on Windows may nevertheless export it, so use the screen of
	 * the Tk window that supplies the native HWND. */
	bu_vls_printf(&dmp->i->dm_dName, "%s.%d", Tk_DisplayName(tkwin),
		Tk_ScreenNumber(tkwin));
    }

    /* initialize dm specific variables */
    pubvars->devmotionnotify = LASTEvent;
    pubvars->devbuttonpress = LASTEvent;
    pubvars->devbuttonrelease = LASTEvent;
    dmp->i->dm_aspect = 1.0;

    if (dmp->i->dm_width == 0) {
	dmp->i->dm_width = GetSystemMetrics(SM_CXSCREEN) - 30;
	++make_square;
    }
    if (dmp->i->dm_height == 0) {
	dmp->i->dm_height = GetSystemMetrics(SM_CYSCREEN) - 30;
	++make_square;
    }

    if (make_square > 0) {
	/* Make window square */
	if (dmp->i->dm_height < dmp->i->dm_width)
	    dmp->i->dm_width = dmp->i->dm_height;
	else
	    dmp->i->dm_height =	dmp->i->dm_width;
    }

    if (dmp->i->dm_top) {
	/* Make xtkwin a toplevel window.  Do NOT call wm deiconify here
	 * because the native HWND does not exist yet — it is created later
	 * by Tk_MakeWindowExist.  Calling wm deiconify before the HWND
	 * exists is silently ignored on Windows, so the window would never
	 * appear.  The deiconify is deferred until after Tk_MapWindow. */
	const char *command[] = {"toplevel", bu_vls_cstr(&dmp->i->dm_pathName)};
	if (wgl_tcl_command(interp, 2, command) != TCL_OK) {
	    bu_vls_free(&init_proc_vls);
	    dm_close(dmp);
	    return DM_NULL;
	}
	pubvars->xtkwin = Tk_NameToWindow(interp, bu_vls_cstr(&dmp->i->dm_pathName), tkwin);
	pubvars->top = pubvars->xtkwin;
    }
    else {
	char *cp;

	cp = strrchr(bu_vls_addr(&dmp->i->dm_pathName), (int)'.');
	if (cp == bu_vls_addr(&dmp->i->dm_pathName)) {
	    pubvars->top = tkwin;
	}
	else {
	    struct bu_vls top_vls = BU_VLS_INIT_ZERO;

	    bu_vls_strncpy(&top_vls, (const char *)bu_vls_addr(&dmp->i->dm_pathName), cp - bu_vls_addr(&dmp->i->dm_pathName));

	    pubvars->top = Tk_NameToWindow(interp, bu_vls_addr(&top_vls), tkwin);
	    bu_vls_free(&top_vls);
	}

	/* Make xtkwin an embedded window */
	pubvars->xtkwin = Tk_CreateWindow(interp, pubvars->top, cp + 1, (char *)NULL);
    }

    if (pubvars->xtkwin == NULL) {
	bu_log("open_gl: Failed to open %s\n", bu_vls_addr(&dmp->i->dm_pathName));
	bu_vls_free(&init_proc_vls);
	(void)dm_close(dmp);
	return DM_NULL;
    }

    bu_vls_printf(&dmp->i->dm_tkName, "%s",  (char *)Tk_Name(pubvars->xtkwin));

    if (bu_vls_strlen(&init_proc_vls) > 0) {
	bu_vls_printf(&str, "%s %s\n", bu_vls_addr(&init_proc_vls), bu_vls_addr(&dmp->i->dm_pathName));

	if (Tcl_Eval(interp, bu_vls_addr(&str)) == BRLCAD_ERROR) {
	    bu_log("open_wgl: dm init failed\n");
	    bu_vls_free(&init_proc_vls);
	    bu_vls_free(&str);
	    (void)dm_close(dmp);
	    return DM_NULL;
	}
    }

    bu_vls_free(&init_proc_vls);
    bu_vls_free(&str);

    pubvars->dpy =
	Tk_Display(pubvars->top);

    /* make sure there really is a display before proceeding. */
    if (!pubvars->dpy) {
	(void)dm_close(dmp);
	return DM_NULL;
    }

    Tk_GeometryRequest(pubvars->xtkwin, dmp->i->dm_width, dmp->i->dm_height);

    Tk_MakeWindowExist(pubvars->xtkwin);

    pubvars->win = Tk_WindowId(pubvars->xtkwin);
    dmp->i->dm_id = pubvars->win;

    hwnd = TkWinGetHWND(pubvars->win);
    hdc = GetDC(hwnd);
    pubvars->hdc = hdc;
    privars->hwnd = hwnd;

    gotvisual = wgl_choose_visual(dmp);
    if (!gotvisual) {
	bu_log("wgl_open: Can't get an appropriate visual.\n");
	(void)dm_close(dmp);
	return DM_NULL;
    }

    pubvars->depth = mvars->depth;

    /* Create the native context after selecting the window pixel format. */
    if ((privars->glxc = wglCreateContext(pubvars->hdc)) == NULL) {
	bu_log("wgl_open: could not create WGL context.\n");
	(void)dm_close(dmp);
	return DM_NULL;
    }

    if (!wglMakeCurrent(pubvars->hdc, privars->glxc)) {
	bu_log("wgl_open: couldn't make context current\n");
	(void)dm_close(dmp);
	return DM_NULL;
    }

    /* display list (fontOffset + char) will display a given ASCII char */
    if ((privars->fontOffset = glGenLists(WGL_FONT_GLYPH_COUNT)) == 0) {
	bu_log("wgl_open: couldn't make display lists for font.\n");
	(void)dm_close(dmp);
	return DM_NULL;
    }

    /* This is the applications display list offset */
    dmp->i->dm_displaylist = privars->fontOffset + WGL_FONT_GLYPH_COUNT;

    if (dm_gl_initialize(dmp) != BRLCAD_OK) {
	dm_close(dmp);
	return DM_NULL;
    }

    if (!wglMakeCurrent((HDC)NULL, (HGLRC)NULL)) {
	DWORD err = GetLastError();
	char message[512];
	bu_log("wgl_open: Couldn't release the current context (error %lu).\n", (unsigned long)err);
	if (FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
		NULL, err, 0, message, sizeof(message), NULL))
	    bu_log("wgl_open: %s", message);

	dm_close(dmp);
	return DM_NULL;
    }

    Tk_MapWindow(pubvars->xtkwin);

    /* Windows needs the toplevel deiconified after its HWND exists. */
    if (dmp->i->dm_top) {
	const char *command[] = {"wm", "deiconify", bu_vls_cstr(&dmp->i->dm_pathName)};
	if (wgl_tcl_command(interp, 3, command) != TCL_OK)
	    bu_log("wgl_open: could not show window: %s\n", Tcl_GetStringResult(interp));
    }

    Tk_CreateEventHandler(pubvars->xtkwin, VisibilityChangeMask, WGLEventProc, (ClientData)dmp);

    return dmp;
}

struct dm dm_wgl = { DM_MAGIC, &dm_wgl_impl, 0 };

#ifdef DM_PLUGIN
static const struct dm_plugin pinfo = { DM_API, &dm_wgl };

COMPILER_DLLEXPORT const struct dm_plugin *dm_plugin_info(void)
{
    return &pinfo;
}
#endif

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
