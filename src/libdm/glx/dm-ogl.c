/*                        D M - O G L . C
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
/** @file libdm/dm-ogl.c
 *
 * An X11 OpenGL Display Manager.
 *
 */

#include "common.h"

#include <stdlib.h>
#include <stdio.h>
#include <limits.h>
#include <string.h>

#if defined(__clang__)
#  pragma clang diagnostic push /* start new diagnostic pragma */
#  pragma clang diagnostic ignored "-Wdocumentation"
#endif

#ifdef HAVE_X11_XOSDEFS_H
#  include <X11/Xfuncproto.h>
#  include <X11/Xosdefs.h>
#endif

#ifdef HAVE_X11_EXTENSIONS_XINPUT_H
#  include <X11/extensions/XInput.h>
#endif /* HAVE_X11_XINPUT_H */

#include "png.h"

#if defined(__clang__)
#  pragma clang diagnostic pop /* end ignoring warnings */
#endif

#undef VMIN		/* is used in vmath.h, too */

#include "vmath.h"
#include "bn.h"
#include "bu/file.h"
#include "bu/process.h"
#include "bv/defines.h"
#include "dm.h"
#include "../null/dm-Null.h"
#include "./fb_ogl.h"
#include "./dm-ogl.h"

#include "tk.h"

#include "../include/private.h"
#include "../include/x11_font.h"


#define OGL_FONT_GLYPH_COUNT 128

static XVisualInfo *ogl_choose_visual(struct dm *dmp, Tk_Window tkwin);

static int
ogl_runtime_probe(const char *dpy_string)
{
#ifdef __APPLE__
    const char *probe_path = bu_dir(NULL, 0, BU_DIR_BIN, "dm_ogl_probe", BU_DIR_EXT, NULL);
    const char *probe_av[3] = {NULL, NULL, NULL};
    struct bu_process *p = NULL;
    int rc = 0;

    if (!probe_path || !bu_file_executable(probe_path)) {
	return 0;
    }

    probe_av[0] = probe_path;
    if (dpy_string && dpy_string[0] != '\0') {
	probe_av[1] = dpy_string;
    }

    bu_process_create(&p, probe_av, BU_PROCESS_DEFAULT);
    rc = bu_process_wait_n(&p, 3000);

    return (rc == 0) ? 1 : -1;
#else
    (void)dpy_string;
    return 0;
#endif
}

struct dm *ogl_open(void *ctx, void *vinterp, int argc, const char **argv);

static int ogl_draw_string(void *data, const char *text, int size);
static int ogl_configureWin(struct dm *dmp, int force);
static int ogl_make_current(void *data);
static int ogl_present(void *data);

struct ogl_font_choice {
    int window_width;
    int glyph_width;
    const char *name;
};

static const struct ogl_font_choice *
ogl_choose_font(struct dm *dmp)
{
    static const struct ogl_font_choice fonts[] = {
	{582, 5, FONT5}, {679, 6, FONT6}, {776, 7, FONT7}, {873, 8, FONT8},
	{1455, 9, FONT9}, {2037, 10, FONT10}, {INT_MAX, 12, FONT12}
    };
    const size_t count = sizeof(fonts) / sizeof(fonts[0]);
    for (size_t i = 0; i < count; ++i) {
	if (dmp->i->dm_fontsize == fonts[i].glyph_width)
	    return &fonts[i];
    }
    for (size_t i = 0; i < count; ++i) {
	if (dm_get_width(dmp) < fonts[i].window_width)
	    return &fonts[i];
    }
    return &fonts[count - 1];
}

static int
ogl_configureWin(struct dm *dmp, int force)
{
    struct dm_glxvars *pub = (struct dm_glxvars *)dmp->i->dm_vars.pub_vars;
    struct pogl_vars *vars = (struct pogl_vars *)dm_gl_data(dmp);
    const int old_width = dm_get_width(dmp);
    const int old_height = dm_get_height(dmp);
    if (dm_gl_configure(dmp, force) != BRLCAD_OK)
	return BRLCAD_ERROR;
    const int resized = old_width != dm_get_width(dmp) || old_height != dm_get_height(dmp);
    if (!force && !resized)
	return BRLCAD_OK;

    const struct ogl_font_choice *choice = ogl_choose_font(dmp);
    if (dm_x11_font_width(pub->fontstruct) != choice->glyph_width) {
	XFontStruct *font = XLoadQueryFont(pub->dpy, choice->name);
	if (!font && !pub->fontstruct)
	    font = XLoadQueryFont(pub->dpy, FONT9);
	if (!font && !pub->fontstruct)
	    font = XLoadQueryFont(pub->dpy, FONTBACK);
	if (font) {
	    if (pub->fontstruct)
		XFreeFont(pub->dpy, pub->fontstruct);
	    pub->fontstruct = font;
	}
    }
    if (!pub->fontstruct) {
	bu_log("ogl_configureWin: no suitable X font available\n");
	return BRLCAD_ERROR;
    }
    glXUseXFont(pub->fontstruct->fid, 0, OGL_FONT_GLYPH_COUNT, vars->fontOffset);
    if (resized) {
	/* GLX may defer drawable buffer allocation until a swap after resize. */
	glXSwapBuffers(pub->dpy, pub->win);
    }
    return BRLCAD_OK;
}

static int
ogl_make_current(void *data)
{
    struct pogl_vars *vars = (struct pogl_vars *)data;
    struct dm_glxvars *pub = vars->pub;
    if (!pub->dpy || !pub->win || !vars->glxc ||
	!glXMakeCurrent(pub->dpy, pub->win, vars->glxc))
	return BRLCAD_ERROR;
    return BRLCAD_OK;
}

static int
ogl_present(void *data)
{
    struct pogl_vars *vars = (struct pogl_vars *)data;
    glXSwapBuffers(vars->pub->dpy, vars->pub->win);
    return BRLCAD_OK;
}

static unsigned int
ogl_channel_shift(unsigned long mask)
{
    unsigned int shift = 0;
    while (!(mask & 1)) {
	mask >>= 1;
	++shift;
    }
    return shift;
}

static int
ogl_capture(void *data, unsigned char **image, int flip, int alpha)
{
    struct pogl_vars *vars = (struct pogl_vars *)data;
    *image = NULL;
    if (ogl_make_current(vars) != BRLCAD_OK)
	return BRLCAD_ERROR;
    /* Some GLX providers expose the presented image only through the X
     * drawable, while GL_FRONT reads an empty backing buffer. */
    glXWaitGL();
    const int width = dm_get_width(vars->dmp);
    const int height = dm_get_height(vars->dmp);
    XImage *captured = XGetImage(vars->pub->dpy, vars->pub->win,
	0, 0, width, height, AllPlanes, ZPixmap);
    if (!captured)
	return BRLCAD_ERROR;
    if (!captured->red_mask || !captured->green_mask || !captured->blue_mask) {
	XDestroyImage(captured);
	return BRLCAD_ERROR;
    }
    const unsigned long masks[3] = {captured->red_mask, captured->green_mask, captured->blue_mask};
    unsigned int shifts[3];
    for (size_t channel = 0; channel < 3; ++channel)
	shifts[channel] = ogl_channel_shift(masks[channel]);
    const size_t channels = alpha ? 4 : 3;
    *image = (unsigned char *)bu_malloc((size_t)width * height * channels, "X drawable image");
    for (int row = 0; row < height; ++row) {
	const int source_row = flip ? row : height - row - 1;
	for (int column = 0; column < width; ++column) {
	    const unsigned long pixel = XGetPixel(captured, column, source_row);
	    unsigned char *output = *image + ((size_t)row * width + column) * channels;
	    for (size_t channel = 0; channel < 3; ++channel) {
		const unsigned long value = (pixel & masks[channel]) >> shifts[channel];
		output[channel] = (unsigned char)((uint64_t)value * 255 / (masks[channel] >> shifts[channel]));
	    }
	    if (alpha)
		output[3] = 255;
	}
    }
    XDestroyImage(captured);
    return BRLCAD_OK;
}

static int
ogl_framebuffer_size(void *data, int *width, int *height)
{
    struct pogl_vars *vars = (struct pogl_vars *)data;
    XWindowAttributes attributes;
    if (!XGetWindowAttributes(vars->pub->dpy, vars->pub->win, &attributes))
	return BRLCAD_ERROR;
    *width = attributes.width;
    *height = attributes.height;
    return BRLCAD_OK;
}

static int
ogl_doevent(struct dm *dmp, void *UNUSED(vclientData), void *veventPtr)
{
    XEvent *eventPtr= (XEvent *)veventPtr;
    if (!eventPtr)
	return BRLCAD_ERROR;
    if (eventPtr->type == Expose && eventPtr->xexpose.count == 0) {
	if (dm_make_current(dmp) != BRLCAD_OK)
	    return BRLCAD_ERROR;
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	dm_set_dirty(dmp, 1);
	return TCL_OK;
    }
    /* allow further processing of this event */
    return TCL_OK;
}

/**
 * currently, get a double buffered rgba visual that works with Tk and
 * OpenGL
 */
static XVisualInfo *
ogl_choose_visual(struct dm *dmp, Tk_Window tkwin)
{
    gl_debug_print(dmp, "ogl_choose_visual", dmp->i->dm_debugLevel);
    struct dm_glxvars *pubvars = (struct dm_glxvars *)dmp->i->dm_vars.pub_vars;
    struct gl_vars *mvars = (struct gl_vars *)dmp->i->m_vars;
    XVisualInfo *vip, vitemp, *vibase, *maxvip;
    int tries, baddepth;
    int num, i, j;
    int fail;
    int *good = NULL;

    /* requirements */
    int screen;
    int use;
    int rgba;
    int dbfr;

    /* desires */
    int m_zbuffer = 1; /* m_zbuffer - try to get zbuffer */
    int zbuffer;

    int m_stereo; /* m_stereo - try to get stereo */
    int stereo;

    if (dmp->i->dm_stereo) {
	m_stereo = 1;
    } else {
	m_stereo = 0;
    }

    memset((void *)&vitemp, 0, sizeof(XVisualInfo));
    /* Try to satisfy the above desires with a color visual of the
     * greatest depth */

    vibase = XGetVisualInfo(pubvars->dpy, 0, &vitemp, &num);
    ((struct pogl_vars *)dm_gl_data(dmp))->visuals = vibase;
    if (!vibase || num <= 0)
	return NULL;
    screen = DefaultScreen(pubvars->dpy);

    good = (int *)bu_malloc(sizeof(int)*num, "alloc good visuals");

    while (1) {
	for (i=0, j=0, vip=vibase; i<num; i++, vip++) {
	    /* requirements */
	    if (vip->screen != screen)
		continue;

	    fail = glXGetConfig(pubvars->dpy,
				vip, GLX_USE_GL, &use);
	    if (fail || !use)
		continue;

	    fail = glXGetConfig(pubvars->dpy,
				vip, GLX_RGBA, &rgba);
	    if (fail || !rgba)
		continue;

	    fail = glXGetConfig(pubvars->dpy,
				vip, GLX_DOUBLEBUFFER, &dbfr);
	    if (fail || !dbfr)
		continue;

#ifdef HAVE_XRENDER
	    // https://stackoverflow.com/a/23836430
	    XRenderPictFormat *pict_format = XRenderFindVisualFormat(pubvars->dpy, vip->visual);
	    if(pict_format->direct.alphaMask > 0) {
		//printf("skipping visual with alphaMask\n");
		continue;
	    }
#endif

	    /* desires */
	    if (m_zbuffer) {
		fail = glXGetConfig(pubvars->dpy,
				    vip, GLX_DEPTH_SIZE, &zbuffer);
		if (fail || !zbuffer)
		    continue;
	    }

	    if (m_stereo) {
		fail = glXGetConfig(pubvars->dpy,
				    vip, GLX_STEREO, &stereo);
		if (fail || !stereo) {
		    bu_log("ogl_choose_visual: failed visual - GLX_STEREO\n");
		    continue;
		}
	    }

	    /* this visual meets criteria */
	    good[j++] = i;
	}

	/* j = number of acceptable visuals under consideration */
	if (j >= 1) {
	    baddepth = 1000;
	    for (tries = 0; tries < j; ++tries) {
		maxvip = vibase + good[0];
		for (i=1; i<j; i++) {
		    vip = vibase + good[i];
		    if ((vip->depth > maxvip->depth)&&(vip->depth < baddepth)) {
			maxvip = vip;
		    }
		}

		pubvars->cmap =
		    XCreateColormap(pubvars->dpy,
				    RootWindow(pubvars->dpy,
					       maxvip->screen), maxvip->visual, AllocNone);

		if (Tk_SetWindowVisual(tkwin,
				       maxvip->visual, maxvip->depth,
				       pubvars->cmap)) {

		    glXGetConfig(pubvars->dpy,
				 maxvip, GLX_DEPTH_SIZE,
				 &mvars->depth);
		    if (mvars->depth > 0)
			mvars->zbuf = 1;

		    bu_free(good, "dealloc good visuals");
		    return maxvip; /* success */
		} else {
		    /* retry with lesser depth */
		    baddepth = maxvip->depth;
		    XFreeColormap(pubvars->dpy, pubvars->cmap);
		    pubvars->cmap = None;
		}
	    }
	}

	/* if no success at this point, relax a desire and try again */

	if (m_stereo) {
	    m_stereo = 0;
	    bu_log("Stereo not available.\n");
	    continue;
	}

	if (m_zbuffer) {
	    m_zbuffer = 0;
	    continue;
	}

	/* ran out of visuals, give up */
	break;
    }

    bu_free(good, "dealloc good visuals");
    return (XVisualInfo *)NULL; /* failure */
}

/*
 * Gracefully release the display.
 */
static void
ogl_release(void *data)
{
    struct pogl_vars *vars = (struct pogl_vars *)data;
    struct dm_glxvars *pub = vars->pub;
    if (pub->dpy) {
	if (vars->glxc) {
	    if (glXGetCurrentContext() == vars->glxc)
		glXMakeCurrent(pub->dpy, None, NULL);
	    glXDestroyContext(pub->dpy, vars->glxc);
	}
	if (pub->fontstruct)
	    XFreeFont(pub->dpy, pub->fontstruct);
	if (pub->cmap)
	    XFreeColormap(pub->dpy, pub->cmap);
    }
    if (pub->xtkwin)
	Tk_DestroyWindow(pub->xtkwin);
    if (vars->visuals)
	XFree(vars->visuals);
    bu_free(pub, "OpenGL window variables");
    bu_free(vars, "OpenGL context variables");
}

int
ogl_viable(const char *dpy_string)
{
    Display *dpy;
    int return_val;

    return_val = ogl_runtime_probe(dpy_string);
    if (return_val != 0) {
	return return_val;
    }

    if ((dpy = XOpenDisplay(dpy_string)) != NULL) {
	if (XQueryExtension(dpy, "GLX", &return_val, &return_val, &return_val)) {
	    XCloseDisplay(dpy);
	    return 1;
	}
	XCloseDisplay(dpy);
    }
    return -1;
}

/*
 * Fire up the display manager, and the display processor.
 *
 */
struct dm *
ogl_open(void *UNUSED(ctx), void *vinterp, int argc, const char **argv)
{
    int make_square = -1;
    Tcl_Interp *interp = (Tcl_Interp *)vinterp;

#ifdef HAVE_X11_EXTENSIONS_XINPUT_H
    int j, k;
    int ndevices;
    int nclass = 0;
    int unused;
    XDeviceInfoPtr olist = NULL, list = NULL;
    XDevice *dev = NULL;
    XEventClass e_class[15];
    XInputClassInfo *cip;
#endif

    struct bu_vls str = BU_VLS_INIT_ZERO;
    struct bu_vls init_proc_vls = BU_VLS_INIT_ZERO;
    Display *tmp_dpy = (Display *)NULL;
    struct dm *dmp = NULL;
    struct gl_vars *mvars = NULL;
    Tk_Window tkwin = (Tk_Window)NULL;
    int screen_number = -1;

    struct dm_glxvars *pubvars = NULL;
    struct pogl_vars *privvars = NULL;

    if (!interp || (tkwin = Tk_MainWindow(interp)) == NULL)
	return DM_NULL;

    BU_ALLOC(privvars, struct pogl_vars);
    BU_ALLOC(pubvars, struct dm_glxvars);
    privvars->pub = pubvars;
    struct dm_extgl_context host = {
	DM_EXTGL_API, privvars, ogl_make_current, ogl_framebuffer_size,
	ogl_present, ogl_capture, ogl_draw_string, NULL
    };
    dmp = dm_gl_create(&dm_ogl, &host, ogl_release, argc, argv, &init_proc_vls);
    if (!dmp)
	return DM_NULL;
    privvars->dmp = dmp;
    dmp->i->dm_vars.pub_vars = pubvars;
    dmp->i->dm_interp = interp;
    dmp->i->dm_fontsize = 0;
    mvars = (struct gl_vars *)dmp->i->m_vars;
    if (bu_vls_strlen(&dmp->i->dm_dName) == 0) {
	char *dp;

	dp = getenv("DISPLAY");
	if (dp)
	    bu_vls_strcpy(&dmp->i->dm_dName, dp);
	else
	    bu_vls_strcpy(&dmp->i->dm_dName, ":0.0");
    }

    /* initialize dm specific variables */
    pubvars->devmotionnotify = LASTEvent;
    pubvars->devbuttonpress = LASTEvent;
    pubvars->devbuttonrelease = LASTEvent;
    dmp->i->dm_aspect = 1.0;

    if ((tmp_dpy = XOpenDisplay(bu_vls_addr(&dmp->i->dm_dName))) == NULL) {
	bu_vls_free(&init_proc_vls);
	(void)dm_close(dmp);
	return DM_NULL;
    }

#ifdef HAVE_XQUERYEXTENSION
    {
	int return_val;

	if (!XQueryExtension(tmp_dpy, "GLX", &return_val, &return_val, &return_val)) {
	    XCloseDisplay(tmp_dpy);
	    bu_vls_free(&init_proc_vls);
	    (void)dm_close(dmp);
	    return DM_NULL;
	}
    }
#endif

    screen_number = XDefaultScreen(tmp_dpy);
    if (screen_number < 0)
	bu_log("WARNING: screen number is [%d]\n", screen_number);

    if (dmp->i->dm_width == 0) {
	dmp->i->dm_width = XDisplayWidth(tmp_dpy, screen_number) - 30;
	++make_square;
    }
    if (dmp->i->dm_height == 0) {
	dmp->i->dm_height = XDisplayHeight(tmp_dpy, screen_number) - 30;
	++make_square;
    }

    if (make_square > 0) {
	/* Make window square */
	if (dmp->i->dm_height <
	    dmp->i->dm_width)
	    dmp->i->dm_width =
		dmp->i->dm_height;
	else
	    dmp->i->dm_height =
		dmp->i->dm_width;
    }

    XCloseDisplay(tmp_dpy);

    if (dmp->i->dm_top) {
	/* Make xtkwin a toplevel window */
	pubvars->xtkwin =
	    Tk_CreateWindowFromPath(interp,
				    tkwin,
				    bu_vls_addr(&dmp->i->dm_pathName),
				    bu_vls_addr(&dmp->i->dm_dName));
	pubvars->top = pubvars->xtkwin;
    } else {
	char *cp;

	cp = strrchr(bu_vls_addr(&dmp->i->dm_pathName), (int)'.');
	if (cp == bu_vls_addr(&dmp->i->dm_pathName)) {
	    pubvars->top = tkwin;
	} else {
	    struct bu_vls top_vls = BU_VLS_INIT_ZERO;

	    bu_vls_strncpy(&top_vls, (const char *)bu_vls_addr(&dmp->i->dm_pathName), cp - bu_vls_addr(&dmp->i->dm_pathName));

	    pubvars->top =
		Tk_NameToWindow(interp, bu_vls_addr(&top_vls), tkwin);
	    bu_vls_free(&top_vls);
	}

	/* Make xtkwin an embedded window */
	pubvars->xtkwin =
	    Tk_CreateWindow(interp, pubvars->top,
			    cp + 1, (char *)NULL);
    }

    if (pubvars->xtkwin == NULL) {
	bu_log("dm-Ogl: Failed to open %s\n", bu_vls_addr(&dmp->i->dm_pathName));
	bu_vls_free(&init_proc_vls);
	(void)dm_close(dmp);
	return DM_NULL;
    }

    bu_vls_printf(&dmp->i->dm_tkName, "%s",
		  (char *)Tk_Name(pubvars->xtkwin));

    Tk_SetWindowBackground(pubvars->xtkwin, BlackPixelOfScreen(Tk_Screen(pubvars->xtkwin)));

    if (bu_vls_strlen(&init_proc_vls) > 0) {
	bu_vls_printf(&str, "%s %s\n", bu_vls_addr(&init_proc_vls), bu_vls_addr(&dmp->i->dm_pathName));

	if (Tcl_Eval(interp, bu_vls_addr(&str)) == BRLCAD_ERROR) {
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
    if (!(pubvars->dpy)) {
	bu_vls_free(&init_proc_vls);
	bu_vls_free(&str);
	(void)dm_close(dmp);
	return DM_NULL;
    }

    Tk_GeometryRequest(pubvars->xtkwin,
		       dmp->i->dm_width,
		       dmp->i->dm_height);

    /* must do this before MakeExist */
    if ((pubvars->vip=ogl_choose_visual(dmp, pubvars->xtkwin)) == NULL) {
	bu_log("ogl_open: Can't get an appropriate visual.\n");
	(void)dm_close(dmp);
	return DM_NULL;
    }

    pubvars->depth = mvars->depth;

    Tk_MakeWindowExist(pubvars->xtkwin);

    pubvars->win = Tk_WindowId(pubvars->xtkwin);
    dmp->i->dm_id = pubvars->win;

    /* open GLX context */
    if ((privvars->glxc =
	 glXCreateContext(pubvars->dpy, pubvars->vip, (GLXContext)NULL, GL_TRUE))==NULL) {
	bu_log("ogl_open: couldn't create glXContext.\n");
	(void)dm_close(dmp);
	return DM_NULL;
    }

#ifdef HAVE_X11_EXTENSIONS_XINPUT_H
    /*
     * Take a look at the available input devices. We're looking
     * for "dial+buttons".
     */
    if (XQueryExtension(pubvars->dpy, "XInputExtension", &unused, &unused, &unused)) {
	olist = list = (XDeviceInfoPtr)XListInputDevices(pubvars->dpy, &ndevices);
    }

    if (list == (XDeviceInfoPtr)NULL ||
	list == (XDeviceInfoPtr)1) goto Done;

    for (j = 0; j < ndevices; ++j, list++) {
	if (list->use == IsXExtensionDevice) {
	    if (BU_STR_EQUAL(list->name, "dial+buttons")) {
		if ((dev = XOpenDevice(pubvars->dpy,
				       list->id)) == (XDevice *)NULL) {
		    bu_log("ogl_open: Couldn't open the dials+buttons\n");
		    goto Done;
		}

		for (cip = dev->classes, k = 0; k < dev->num_classes;
		     ++k, ++cip) {
		    switch (cip->input_class) {
			default:
			    break;
		    }
		}

		XSelectExtensionEvent(pubvars->dpy, pubvars->win, e_class, nclass);
		goto Done;
	    }
	}
    }
Done:
    XFreeDeviceList(olist);

#endif /* HAVE_X11_EXTENSIONS_XINPUT_H */

    Tk_MapWindow(pubvars->xtkwin);

    if (dm_make_current(dmp) != BRLCAD_OK) {
	(void)dm_close(dmp);
	return DM_NULL;
    }

    /* display list (fontOffset + char) will display a given ASCII char */
    if ((privvars->fontOffset = glGenLists(OGL_FONT_GLYPH_COUNT))==0) {
	bu_log("dm-ogl: Can't make display lists for font.\n");
	(void)dm_close(dmp);
	return DM_NULL;
    }

    /* This is the applications display list offset */
    dmp->i->dm_displaylist = privvars->fontOffset + OGL_FONT_GLYPH_COUNT;


    if (dm_gl_initialize(dmp) != BRLCAD_OK) {
	dm_close(dmp);
	return DM_NULL;
    }
    return dmp;
}


int
ogl_share_dlist(struct dm *source, struct dm *destination)
{
    if (!source || (destination &&
	(!BU_STR_EQUAL(source->i->dm_name, destination->i->dm_name) ||
	 bu_vls_strcmp(&source->i->dm_dName, &destination->i->dm_dName))))
	return BRLCAD_ERROR;
    struct dm *target = destination ? destination : source;
    struct pogl_vars *vars = (struct pogl_vars *)dm_gl_data(target);
    struct pogl_vars *shared = (struct pogl_vars *)dm_gl_data(source);
    GLXContext context = glXCreateContext(vars->pub->dpy, vars->pub->vip,
	destination ? shared->glxc : NULL, GL_TRUE);
    if (!context)
	return BRLCAD_ERROR;
    if (dm_make_current(target) != BRLCAD_OK) {
	glXDestroyContext(vars->pub->dpy, context);
	return BRLCAD_ERROR;
    }
    gl_dlist_cache_clear(target, 1);
    gl_texture_cache_clear(target, 1);
    GLXContext previous = vars->glxc;
    const GLuint old_font = vars->fontOffset;
    const int old_displaylist = target->i->dm_displaylist;
    struct gl_vars *glvars = (struct gl_vars *)target->i->m_vars;
    const int old_face = glvars->i.faceFlag;
    vars->glxc = context;
    int result = ogl_make_current(vars);
    if (result == BRLCAD_OK) {
	vars->fontOffset = glGenLists(OGL_FONT_GLYPH_COUNT);
	if (!vars->fontOffset)
	    result = BRLCAD_ERROR;
    }
    if (result == BRLCAD_OK) {
	target->i->dm_displaylist = destination ? source->i->dm_displaylist : (int)(vars->fontOffset + OGL_FONT_GLYPH_COUNT);
	glvars->i.faceFlag = 0;
	result = dm_gl_initialize(target);
    }
    if (result != BRLCAD_OK) {
	vars->glxc = previous;
	vars->fontOffset = old_font;
	target->i->dm_displaylist = old_displaylist;
	glvars->i.faceFlag = old_face;
	(void)ogl_make_current(vars);
	glXDestroyContext(vars->pub->dpy, context);
	return result;
    }
    ogl_fb_context(target->i->fbp, context);
    glXDestroyContext(vars->pub->dpy, previous);
    return BRLCAD_OK;
}

static int
ogl_draw_string(void *data, const char *text, int UNUSED(size))
{
    struct pogl_vars *vars = (struct pogl_vars *)data;
    glListBase(vars->fontOffset);
    glCallLists(strlen(text), GL_UNSIGNED_BYTE, text);
    return BRLCAD_OK;
}

int
ogl_openFb(struct dm *dmp)
{
    struct fb_platform_specific *fb_ps;
    struct ogl_fb_info *ofb_ps;
    struct gl_vars *mvars = (struct gl_vars *)dmp->i->m_vars;
    struct dm_glxvars *pubvars = (struct dm_glxvars *)dmp->i->dm_vars.pub_vars;
    struct pogl_vars *privars = (struct pogl_vars *)dm_gl_data(dmp);
    gl_debug_print(dmp, "ogl_openFb", dmp->i->dm_debugLevel);

    fb_ps = fb_get_platform_specific(FB_OGL_MAGIC);
    if (!fb_ps)
	return BRLCAD_ERROR;
    ofb_ps = (struct ogl_fb_info *)fb_ps->data;
    ofb_ps->dpy = pubvars->dpy;
    ofb_ps->win = pubvars->win;
    ofb_ps->cmap = pubvars->cmap;
    ofb_ps->vip = pubvars->vip;
    ofb_ps->glxc = privars->glxc;
    ofb_ps->double_buffer = mvars->doublebuffer;
    ofb_ps->soft_cmap = 0;
    dmp->i->fbp = fb_open_existing("ogl", dm_get_width(dmp), dm_get_height(dmp), fb_ps);
    fb_put_platform_specific(fb_ps);
    dm_gl_own_fb(dmp);

    if (dmp->i->dm_debugLevel > 1)
	gl_debug_print(dmp, "ogl_openFb after:", dmp->i->dm_debugLevel);

    return dmp->i->fbp ? BRLCAD_OK : BRLCAD_ERROR;
}

int
ogl_geometry_request(struct dm *dmp, int width, int height)
{
    if (!dmp) return -1;
    Tk_GeometryRequest(((struct dm_glxvars *)dmp->i->dm_vars.pub_vars)->xtkwin, width, height);
    return 0;
}

#define GLXVARS_MV_O(_m) offsetof(struct dm_glxvars, _m)

struct bu_structparse dm_glxvars_vparse[] = {
    {"%x",      1,      "dpy",                  GLXVARS_MV_O(dpy),        BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%x",      1,      "win",                  GLXVARS_MV_O(win),        BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%x",      1,      "top",                  GLXVARS_MV_O(top),        BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%x",      1,      "tkwin",                GLXVARS_MV_O(xtkwin),     BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%d",      1,      "depth",                GLXVARS_MV_O(depth),      BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%x",      1,      "cmap",                 GLXVARS_MV_O(cmap),       BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%x",      1,      "vip",                  GLXVARS_MV_O(vip),        BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%x",      1,      "fontstruct",           GLXVARS_MV_O(fontstruct), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%d",      1,      "devmotionnotify",      GLXVARS_MV_O(devmotionnotify),    BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%d",      1,      "devbuttonpress",       GLXVARS_MV_O(devbuttonpress),     BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%d",      1,      "devbuttonrelease",     GLXVARS_MV_O(devbuttonrelease),   BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"",        0,      (char *)0,              0,                      BU_STRUCTPARSE_FUNC_NULL, NULL, NULL }
};

int
ogl_internal_var(struct bu_vls *result, struct dm *dmp, const char *key)
{
    if (!dmp || !result) return -1;
    if (!key) {
        // Print all current vars
        bu_vls_struct_print2(result, "dm internal GLX variables", dm_glxvars_vparse, (const char *)dmp->i->dm_vars.pub_vars);
        return 0;
    }
    // Print specific var
    bu_vls_struct_item_named(result, dm_glxvars_vparse, key, (const char *)dmp->i->dm_vars.pub_vars, ',');
    return 0;
}


// TODO - this and getDisplayImage need to be consolidated...
int
ogl_write_image(struct bu_vls *messages, FILE *file, struct dm *dmp)
{
    unsigned char *image = NULL;
    if (!file || ogl_capture(dm_gl_data(dmp), &image, 1, 1) != BRLCAD_OK)
	return BRLCAD_ERROR;
    png_structp writer = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = writer ? png_create_info_struct(writer) : NULL;
    if (!writer || !info) {
	if (writer)
	    png_destroy_write_struct(&writer, NULL);
	bu_free(image, "X drawable image");
	return BRLCAD_ERROR;
    }
    const int width = dm_get_width(dmp);
    const int height = dm_get_height(dmp);
    unsigned char **rows = (unsigned char **)bu_malloc((size_t)height * sizeof(*rows), "PNG rows");
    for (int row = 0; row < height; ++row)
	rows[row] = image + (size_t)row * width * 4;
    int result = BRLCAD_ERROR;
    if (!setjmp(png_jmpbuf(writer))) {
	png_init_io(writer, file);
	png_set_IHDR(writer, info, width, height, 8, PNG_COLOR_TYPE_RGBA,
	    PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
	/* Preserve the legacy screenshot gamma. */
	const double image_gamma = 0.77;
	png_set_gAMA(writer, info, image_gamma);
	png_write_info(writer, info);
	png_write_image(writer, rows);
	png_write_end(writer, NULL);
	result = BRLCAD_OK;
    }
    png_destroy_write_struct(&writer, &info);
    bu_free(rows, "PNG rows");
    bu_free(image, "X drawable image");
    if (result != BRLCAD_OK && messages)
	bu_vls_strcat(messages, "Unable to write OpenGL screenshot\n");
    return result;
}

int
ogl_event_cmp(struct dm *dmp, dm_event_t type, int event)
{
    struct dm_glxvars *pubvars = (struct dm_glxvars *)dmp->i->dm_vars.pub_vars;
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

static struct dm_impl dm_ogl_impl = {
    .dm_open = ogl_open,
    .dm_displaylist = 1,
    .dm_viable = ogl_viable,
    .dm_configureWin = ogl_configureWin,
    .dm_doevent = ogl_doevent,
    .dm_openFb = ogl_openFb,
    .dm_geometry_request = ogl_geometry_request,
    .dm_internal_var = ogl_internal_var,
    .dm_write_image = ogl_write_image,
    .dm_event_cmp = ogl_event_cmp,
    .dm_share_dlist = ogl_share_dlist,
    .dm_graphical = 1,
    .graphics_system = "Tk",
    .dm_name = "ogl",
    .dm_lname = "X Windows with OpenGL graphics",
    .dm_top = 1
};

struct dm dm_ogl = { DM_MAGIC, &dm_ogl_impl, 0 };

#ifdef DM_PLUGIN
static const struct dm_plugin pinfo = { DM_API, &dm_ogl };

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
