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
/** @file libdm/dm-swrast.c
 *
 * A Software Rasterizer based OpenGL Display Manager.
 *
 */

#include "common.h"

#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#include <string.h>

#include "OSMesa/gl.h"
#include "OSMesa/osmesa.h"

#undef VMIN		/* is used in vmath.h, too */

extern "C" {
#include "vmath.h"
#include "bu.h"
#include "bn.h"
#include "bv/defines.h"
#include "dm.h"
#include "dm/util.h"
#include "../null/dm-Null.h"
#include "../dm-gl.h"
}
#include "./dm-swrast.h"

#include "../include/private.h"
#include "../include/gl_text.h"

#define ENABLE_POINT_SMOOTH 1
#define SWRAST_MAX_FRAMEBUFFER_DIMENSION 4096
#define SWRAST_PIXEL_BYTES 4

#define VIEWFACTOR      (1.0/(*dmp->i->dm_vp))
#define VIEWSIZE        (2.0*(*dmp->i->dm_vp))

/* these are from /usr/include/gl.h could be device dependent */
#define XMAXSCREEN	1279
#define YMAXSCREEN	1023
#define YSTEREO		491	/* subfield height, in scanlines */
#define YOFFSET_LEFT	532	/* YSTEREO + YBLANK ? */

/* Display Manager package interface */
#define IRBOUND 4095.9	/* Max magnification in Rot matrix */
#define PLOTBOUND 1000.0	/* Max magnification in Rot matrix */

static struct dm *swrast_open(void *ctx, void *interp, int argc, const char **argv);
static int swrast_close(struct dm *dmp);
static int swrast_drawString2D(struct dm *dmp, const char *str, fastf_t x, fastf_t y, int size, int use_aspect);
static int swrast_String2DBBox(struct dm *dmp, vect2d_t *bmin, vect2d_t *bmax, const char *str, fastf_t x, fastf_t y, int size, int use_aspect);
static int swrast_configureWin(struct dm *dmp, int force);
static int swrast_makeCurrent(struct dm *dmp);


static int
swrast_makeCurrent(struct dm *dmp)
{
    struct swrast_vars *pv = (struct swrast_vars *)dmp->i->dm_vars.priv_vars;

    if (!pv || !pv->ctx || !pv->v) {
	bu_log("swrast_configureWin: Couldn't make context current\n");
	return BRLCAD_ERROR;
    }

    if (dmp->i->dm_debugLevel)
	bu_log("swrast_makeCurrent()\n");

    if (!OSMesaMakeCurrent(pv->ctx, pv->os_b, GL_UNSIGNED_BYTE,
	    pv->buffer_width, pv->buffer_height)) {
	bu_log("OSMesaMakeCurrent failed!\n");
	return BRLCAD_ERROR;
    }

    return BRLCAD_OK;
}

static int
swrast_doevent(struct dm *UNUSED(dmp), void *UNUSED(vclientData), void *UNUSED(veventPtr))
{
    /* allow further processing of this event */
    return BRLCAD_OK;
}

static int
swrast_resize_buffer(struct swrast_vars *pv, int width, int height)
{
    if (width <= 0 || height <= 0 || width > SWRAST_MAX_FRAMEBUFFER_DIMENSION ||
	height > SWRAST_MAX_FRAMEBUFFER_DIMENSION) {
	bu_log("swrast: invalid OSMesa dimensions %d x %d\n", width, height);
	return BRLCAD_ERROR;
    }

    void *buffer = pv->os_b;
    if (width != pv->buffer_width || height != pv->buffer_height) {
	size_t bytes = (size_t)width * height * SWRAST_PIXEL_BYTES * sizeof(GLubyte);
	buffer = bu_malloc(bytes, "OSMesa rendering buffer");
    }
    if (!OSMesaMakeCurrent(pv->ctx, buffer, GL_UNSIGNED_BYTE, width, height)) {
	if (buffer != pv->os_b)
	    bu_free(buffer, "OSMesa rendering buffer");
	bu_log("OSMesaMakeCurrent failed!\n");
	return BRLCAD_ERROR;
    }
    if (buffer != pv->os_b) {
	if (pv->os_b)
	    bu_free(pv->os_b, "OSMesa rendering buffer");
	pv->os_b = buffer;
    }
    pv->buffer_width = width;
    pv->buffer_height = height;
    return BRLCAD_OK;
}

static int
swrast_configureWin(struct dm *dmp, int UNUSED(force))
{
    struct swrast_vars *pv = (struct swrast_vars *)dmp->i->dm_vars.priv_vars;

    if (!pv || !pv->ctx || !pv->v) {
	bu_log("swrast_configureWin: Couldn't make context current\n");
	return BRLCAD_ERROR;
    }

    int width = pv->v->gv_width;
    int height = pv->v->gv_height;

    if (swrast_resize_buffer(pv, width, height) != BRLCAD_OK)
	return BRLCAD_ERROR;

    gl_reshape(dmp, width, height);

    if (dmp->i->fbp &&
	(fb_getwidth(dmp->i->fbp) != width ||
	 fb_getheight(dmp->i->fbp) != height) &&
	fb_configure_window(dmp->i->fbp, width, height) != 0) {
	bu_log("swrast_configureWin: framebuffer resize failed\n");
	return BRLCAD_ERROR;
    }

    /* this is where font information is set up, if not already done */
    if (!pv->fs) {
	pv->fs = glfonsCreate(512, 512, FONS_ZERO_TOPLEFT);
	if (pv->fs == NULL) {
	    bu_log("dm-swrast: Failed to create font stash");
	    return BRLCAD_ERROR;
	}
	pv->fontNormal = FONS_INVALID;
	pv->fontNormal = fonsAddFont(pv->fs, "sans", bu_dir(NULL, 0, BU_DIR_DATA, "fonts", "ProFont.ttf", NULL));
    }

    return BRLCAD_OK;
}

/*
 * Gracefully release the display.
 */
int
swrast_close(struct dm *dmp)
{
    struct swrast_vars *pv = (struct swrast_vars *)dmp->i->dm_vars.priv_vars;
    if (dmp->i->fbp) {
	if (pv->owns_framebuffer) {
	    (void)swrast_makeCurrent(dmp);
	    if (dm_close_fb(dmp) != BRLCAD_OK)
		return BRLCAD_ERROR;
	} else {
	    dmp->i->fbp->i->dmp = NULL;
	}
    }
    if (pv->fs) {
	(void)swrast_makeCurrent(dmp);
	glfonsDelete(pv->fs);
	pv->fs = NULL;
    }
    if (pv->os_b)
	bu_free(pv->os_b, "OSMesa rendering buffer");
    bu_vls_free(&dmp->i->dm_dName);
    bu_vls_free(&dmp->i->dm_tkName);
    bu_vls_free(&dmp->i->dm_pathName);
    if (pv->ctx)
	OSMesaDestroyContext(pv->ctx);
    (void)gl_put_internal(dmp);
    bu_free(dmp->i->dm_vars.priv_vars, "swrast_close: swrast_vars");
    bu_free(dmp->i->dm_vars.pub_vars, "swrast_close: dm_swvars");
    bu_vls_free(&(dmp->i->dm_log));
    BU_PUT(dmp->i, struct dm_impl);
    BU_PUT(dmp, struct dm);

    return BRLCAD_OK;
}

int
swrast_viable(const char *UNUSED(dpy_string))
{
    return 1;
}

/*
 * Fire up the display manager, and the display processor.
 *
 */
struct dm *
swrast_open(void *ctx, void *UNUSED(interp), int argc, const char **argv)
{
    static int count = 0;
    GLfloat backgnd[4];
    struct bu_vls str = BU_VLS_INIT_ZERO;
    struct bu_vls init_proc_vls = BU_VLS_INIT_ZERO;
    struct dm *dmp = NULL;
    struct dm_impl *dmpi = NULL;
    struct gl_vars *mvars = NULL;
    struct dm_swvars *pubvars = NULL;
    struct swrast_vars *privars = NULL;

    BU_GET(dmp, struct dm);
    dmp->magic = DM_MAGIC;
    dmp->start_time = 0;

    BU_GET(dmpi, struct dm_impl);
    *dmpi = *dm_swrast.i; /* struct copy */
    dmp->i = dmpi;

    dmp->i->dm_lineWidth = 1;
    dmp->i->dm_bytes_per_pixel = sizeof(GLuint);
    dmp->i->dm_bits_per_channel = 8;
    bu_vls_init(&(dmp->i->dm_log));
    bu_vls_init(&dmp->i->dm_pathName);
    bu_vls_init(&dmp->i->dm_tkName);
    bu_vls_init(&dmp->i->dm_dName);

    BU_ALLOC(dmp->i->dm_vars.pub_vars, struct dm_swvars);
    pubvars = (struct dm_swvars *)dmp->i->dm_vars.pub_vars;

    BU_ALLOC(dmp->i->dm_vars.priv_vars, struct swrast_vars);
    privars = (struct swrast_vars *)dmp->i->dm_vars.priv_vars;
    privars->v = (struct bview *)ctx;
    // Note - for Qt, dealing with GL_RGB data display was something of a pain.  This backend
    // was switched to RGBA to make it easier to display the output
    privars->ctx = OSMesaCreateContextExt(OSMESA_RGBA, 32, 0, 0, NULL);
    int width = (!privars->v->gv_width) ? 512 : privars->v->gv_width;
    int height = (!privars->v->gv_height) ? 512 : privars->v->gv_height;
    privars->v->gv_width = width;
    privars->v->gv_height = height;
    if (!privars->ctx || swrast_resize_buffer(privars, width, height) != BRLCAD_OK) {
	(void)swrast_close(dmp);
	return DM_NULL;
    }

    dmp->i->dm_get_internal(dmp);
    mvars = (struct gl_vars *)dmp->i->m_vars;
    glvars_init(dmp);

    dmp->i->dm_vp = &mvars->i.default_viewscale;

    dm_processOptions(dmp, &init_proc_vls, --argc, ++argv);

    if (dmp->i->dm_width > 0)
	privars->v->gv_width = dmp->i->dm_width;
    else
	dmp->i->dm_width = privars->v->gv_width;
    if (dmp->i->dm_height > 0)
	privars->v->gv_height = dmp->i->dm_height;
    else
	dmp->i->dm_height = privars->v->gv_height;

    if (bu_vls_strlen(&dmp->i->dm_pathName) == 0)
	bu_vls_printf(&dmp->i->dm_pathName, ".dm_swrast%d", count);
    ++count;
    /* OSMesa is offscreen and has no display to discover.  Leave dm_dName
     * empty unless the caller supplied -d; a window-system wrapper can then
     * select its own initialized display without inheriting X11 state. */

    /* initialize dm specific variables */
    pubvars->devmotionnotify = 0;
    pubvars->devbuttonpress = 0;
    pubvars->devbuttonrelease = 0;
    dmp->i->dm_aspect = 1.0;
    dmp->i->dm_fontsize = 20;

    /* initialize modifiable variables */
    mvars->depth = 24;
    mvars->zbuf = 1;
    mvars->rgb = 1;
    mvars->doublebuffer = 1;
    mvars->fastfog = 1;
    mvars->fogdensity = 1.0;
    mvars->lighting_on = 1;
    mvars->fast_wireframe = 1;
    mvars->fast_wireframe_active = 1;
    mvars->zbuffer_on = 1;
    mvars->zclipping_on = 0;
    mvars->bound = 1.0;
    mvars->boundFlag = 1;

    /* this is important so that swrast_configureWin knows to set the font */
    privars->fs = NULL;


    bu_vls_free(&init_proc_vls);
    bu_vls_free(&str);


    dm_make_current(dmp);
    gl_setBGColor(dmp, 0, 0, 0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    if (mvars->doublebuffer)
	glDrawBuffer(GL_BACK);
    else
	glDrawBuffer(GL_FRONT);

    /* do viewport, ortho commands and initialize font */
    if (swrast_configureWin(dmp, 1) != BRLCAD_OK) {
	(void)swrast_close(dmp);
	return DM_NULL;
    }

    /* Lines will be solid when stippling disabled, dashed when enabled*/
    glLineStipple(1, DMGL_DASHED_LINE_STIPPLE);
    glDisable(GL_LINE_STIPPLE);

    backgnd[0] = backgnd[1] = backgnd[2] = backgnd[3] = 0.0;
    glFogi(GL_FOG_MODE, GL_LINEAR);
    glFogf(GL_FOG_START, 0.0);
    glFogf(GL_FOG_END, 2.0);
    glFogfv(GL_FOG_COLOR, backgnd);

    /*XXX Need to do something about VIEWFACTOR */
    glFogf(GL_FOG_DENSITY, VIEWFACTOR);

    /* Initialize matrices */
    /* Leave it in model_view mode normally */
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(-mvars->i.xlim_view, mvars->i.xlim_view, -mvars->i.ylim_view, mvars->i.ylim_view, 0.0, 2.0);
    glGetDoublev(GL_PROJECTION_MATRIX, mvars->i.faceplate_mat);
    glPushMatrix();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glPushMatrix();
    glLoadIdentity();
    mvars->i.faceFlag = 1;	/* faceplate matrix is on top of stack */

    gl_setZBuffer(dmp, mvars->zbuffer_on);
    gl_setLight(dmp, mvars->lighting_on);

    return dmp;
}

static int
swrast_drawString2D(struct dm *dmp, const char *str, fastf_t x, fastf_t y, int UNUSED(size), int use_aspect)
{
    struct swrast_vars *privars = (struct swrast_vars *)dmp->i->dm_vars.priv_vars;
    gl_debug_print(dmp, "swrast_drawString2D", dmp->i->dm_debugLevel);
    return dm_gl_draw_text(dmp, privars->fs, privars->fontNormal, dm_get_fontsize(dmp), str, x, y, use_aspect);
}


static int
swrast_String2DBBox(struct dm *dmp, vect2d_t *bmin, vect2d_t *bmax, const char *str, fastf_t x, fastf_t y, int UNUSED(size), int use_aspect)
{
    struct swrast_vars *privars = (struct swrast_vars *)dmp->i->dm_vars.priv_vars;
    gl_debug_print(dmp, "swrast_String2DBBox", dmp->i->dm_debugLevel);
    return dm_gl_text_bounds(dmp, privars->fs, privars->fontNormal, dm_get_fontsize(dmp), bmin, bmax, str, x, y, use_aspect);
}


void
swrast_detach_fb(struct dm *dmp, struct fb *ifp)
{
    if (dmp && dmp->i->fbp == ifp) {
	struct swrast_vars *pv = (struct swrast_vars *)dmp->i->dm_vars.priv_vars;
	pv->owns_framebuffer = false;
	dmp->i->fbp = FB_NULL;
    }
}

int
swrast_openFb(struct dm *dmp)
{
    struct fb_platform_specific *fb_ps;
    //struct swrast_fb_info *ofb_ps;
    struct swrast_vars *pv = (struct swrast_vars *)dmp->i->dm_vars.priv_vars;

    fb_ps = fb_get_platform_specific(FB_SWFB_MAGIC);
    if (!fb_ps)
	return BRLCAD_ERROR;
    fb_ps->data = dmp;
    dmp->i->fbp = fb_open_existing("swrast", dm_get_width(dmp), dm_get_height(dmp), fb_ps);
    fb_put_platform_specific(fb_ps);
    pv->owns_framebuffer = dmp->i->fbp != FB_NULL;
    return pv->owns_framebuffer ? BRLCAD_OK : BRLCAD_ERROR;
}

int
swrast_geometry_request(struct dm *dmp, int UNUSED(width), int UNUSED(height))
{
    if (!dmp) return -1;
    //Tk_GeometryRequest(((struct dm_swvars *)dmp->i->dm_vars.pub_vars)->xtkwin, width, height);
    return 0;
}

#define SWVARS_MV_O(_m) offsetof(struct dm_swvars, _m)

struct bu_structparse dm_swvars_vparse[] = {
    {"%d",      1,      "devmotionnotify",      SWVARS_MV_O(devmotionnotify),    BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%d",      1,      "devbuttonpress",       SWVARS_MV_O(devbuttonpress),     BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%d",      1,      "devbuttonrelease",     SWVARS_MV_O(devbuttonrelease),   BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"",        0,      (char *)0,              0,                      BU_STRUCTPARSE_FUNC_NULL, NULL, NULL }
};

int
swrast_internal_var(struct bu_vls *result, struct dm *dmp, const char *key)
{
    if (!dmp || !result) return -1;
    if (!key) {
        // Print all current vars
        bu_vls_struct_print2(result, "dm internal GLX variables", dm_swvars_vparse, (const char *)dmp->i->dm_vars.pub_vars);
        return 0;
    }
    // Print specific var
    bu_vls_struct_item_named(result, dm_swvars_vparse, key, (const char *)dmp->i->dm_vars.pub_vars, ',');
    return 0;
}


// TODO - this and getDisplayImage need to be consolidated...
int
swrast_write_image(struct bu_vls *UNUSED(msgs), FILE *UNUSED(fp), struct dm *UNUSED(dmp))
{
    return -1;
}

/* Override gl_getDisplayImage for OSMesa: gl_getDisplayImage reads GL_FRONT
 * which is always black when doublebuffer=1 (swrast draws to GL_BACK but
 * null_SwapBuffers never swaps).  Use OSMesaGetColorBuffer to read the render
 * buffer (os_b) directly, bypassing the front/back confusion entirely. */
int
swrast_getDisplayImage(struct dm *dmp, unsigned char **image, int flip, int alpha)
{
    struct swrast_vars *pv = (struct swrast_vars *)dmp->i->dm_vars.priv_vars;
    if (!pv || !pv->ctx) {
	bu_log("swrast_getDisplayImage: no context\n");
	*image = NULL;
	return BRLCAD_ERROR;
    }

    /* Save the currently active OSMesa context so we can restore it when done.
     * This prevents swrast_getDisplayImage from leaving a different context
     * current as a side-effect visible to the caller (e.g. multi-view setups
     * where each DM has its own context). */
    OSMesaContext saved_ctx = OSMesaGetCurrentContext();
    GLint saved_width = 0, saved_height = 0, saved_format = 0;
    void *saved_buf = NULL;
    bool need_restore = false;
    if (saved_ctx && saved_ctx != pv->ctx) {
	if (OSMesaGetColorBuffer(saved_ctx, &saved_width, &saved_height, &saved_format, &saved_buf) && saved_buf)
	    need_restore = true;
	else
	    bu_log("swrast_getDisplayImage: could not save current context buffer; context will not be restored\n");
    }

    /* Ensure this OSMesa context is current before reading its buffer */
    if (dm_make_current(dmp) != BRLCAD_OK) {
	bu_log("swrast_getDisplayImage: dm_make_current failed\n");
	*image = NULL;
	return BRLCAD_ERROR;
    }

    int width = dmp->i->dm_width;
    int height = dmp->i->dm_height;

    /* Get the raw RGBA render buffer directly from OSMesa.  This is the os_b
     * buffer that OSMesaMakeCurrent was called with, which receives all drawing
     * commands regardless of the GL_FRONT / GL_BACK distinction. */
    GLint cbwidth, cbheight, bitsperchannel;
    void *cbuf = NULL;
    if (!OSMesaGetColorBuffer(pv->ctx, &cbwidth, &cbheight, &bitsperchannel, &cbuf) || !cbuf) {
	bu_log("swrast_getDisplayImage: OSMesaGetColorBuffer failed\n");
	*image = NULL;
	if (need_restore)
	    if (!OSMesaMakeCurrent(saved_ctx, saved_buf, GL_UNSIGNED_BYTE, saved_width, saved_height))
		bu_log("swrast_getDisplayImage: context restore failed after read error\n");
	return BRLCAD_ERROR;
    }

    /* cbuf is RGBA unsigned byte, row-major. */
    unsigned char *src = (unsigned char *)cbuf;
    if (alpha && !flip) {
	*image = src;
    } else {
	int bytes_per_pixel = alpha ? 4 : 3;
	unsigned char *idata = (unsigned char *)bu_calloc(height * width * bytes_per_pixel,
						       sizeof(unsigned char), "swrast image");
	if (alpha) {
	    memcpy(idata, src, (size_t)width * height * 4);
	} else {
	    for (int i = 0; i < width * height; i++) {
		idata[i * 3 + 0] = src[i * 4 + 0];
		idata[i * 3 + 1] = src[i * 4 + 1];
		idata[i * 3 + 2] = src[i * 4 + 2];
	    }
	}

	*image = idata;

	if (flip)
	    flip_display_image_vertically(*image, width, height, alpha);
    }

    /* Restore the previously active OSMesa context */
    if (need_restore)
	if (!OSMesaMakeCurrent(saved_ctx, saved_buf, GL_UNSIGNED_BYTE, saved_width, saved_height))
	    bu_log("swrast_getDisplayImage: context restore failed\n");

    return BRLCAD_OK;
}

int
swrast_event_cmp(struct dm *dmp, dm_event_t type, int event)
{
    struct dm_swvars *pubvars = (struct dm_swvars *)dmp->i->dm_vars.pub_vars;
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

struct dm_impl dm_swrast_impl = {
    swrast_open,
    swrast_close,
    swrast_viable,
    gl_drawBegin,
    gl_drawEnd,
    gl_hud_begin,
    gl_hud_end,
    gl_loadMatrix,
    gl_loadPMatrix,
    gl_popPMatrix,
    swrast_drawString2D,
    swrast_String2DBBox,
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
    swrast_configureWin,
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
    swrast_getDisplayImage, /* display to image function */
    gl_reshape,
    swrast_makeCurrent,
    null_SwapBuffers,
    swrast_doevent,
    swrast_openFb,
    gl_get_internal,
    gl_put_internal,
    swrast_geometry_request,
    swrast_internal_var,
    swrast_write_image,
    NULL,
    NULL,
    swrast_event_cmp,
    gl_fogHint,
    NULL, //swrast_share_dlist,
    0,
    1,				/* is graphical (sort of...) */
    "osmesa",                   /* uses OSMesa software rasterizer */
    1,				/* has displaylist */
    0,                          /* no stereo by default */
    "swrast",
    "OSMesa swrast graphics",
    1, /* top */
    0, /* width */
    0, /* height */
    0, /* dirty */
    0, /* bytes per pixel */
    0, /* bits per channel */
    0,
    0,
    1.0, /* aspect ratio */
    0,
    {0, 0},
    NULL,
    NULL,
    BU_VLS_INIT_ZERO,		/* bu_vls path name*/
    BU_VLS_INIT_ZERO,		/* bu_vls full name drawing window */
    BU_VLS_INIT_ZERO,		/* bu_vls short name drawing window */
    BU_VLS_INIT_ZERO,		/* bu_vls logfile */
    {0, 0, 0},			/* bg1 color */
    {0, 0, 0},			/* bg2 color */
    {0, 0, 0},			/* fg color */
    {BV_MIN, BV_MIN, BV_MIN},	/* clipmin */
    {BV_MAX, BV_MAX, BV_MAX},	/* clipmax */
    0,				/* no debugging */
    0,				/* no perspective */
    1,				/* depth buffer is writable */
    0,                          /* clear back buffer after drawing and swap */
    0,                          /* not overriding the auto font size */
    gl_vparse,
    FB_NULL,
    0,				/* Tcl interpreter */
    NULL,                       /* Drawing context */
    NULL,                       /* App data */
    NULL,                       /* dlist sensors */
    NULL                        /* faceplate GUI */
};

struct dm dm_swrast = { DM_MAGIC, &dm_swrast_impl, 0 };

#ifdef DM_PLUGIN
static const struct dm_plugin pinfo = { DM_API, &dm_swrast };
extern "C" {
COMPILER_DLLEXPORT const struct dm_plugin *dm_plugin_info(void)
{
    return &pinfo;
}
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
