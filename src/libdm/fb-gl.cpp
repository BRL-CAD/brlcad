/*                         F B - G L . C P P
 * BRL-CAD
 *
 * Copyright (c) 1989-2026 United States Government as represented by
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
/** @addtogroup libstruct fb */
/** @{ */
/** @file fb-gl.cpp
 *
 * Common implementation for display-manager-backed OpenGL framebuffers.
 * Provider wrappers select the native OpenGL or OSMesa entry points.
 */
/** @} */


#include "common.h"

#include <cerrno>
#include <cstring>
#include "bu/app.h"

#if defined(FBGL_QTGL) == defined(FBGL_SWRAST)
#  error "Define exactly one OpenGL framebuffer provider"
#endif

#ifdef FBGL_SWRAST
#  define USE_MGL_NAMESPACE 1
#  include "OSMesa/gl.h"
#  include "OSMesa/osmesa.h"
#endif

extern "C" {
#include "include/private.h"
#include "dm-gl.h"
}

#ifdef FBGL_QTGL
#  define FBGL_BACKEND "qtgl"
#  define FBGL_DESCRIPTION "Qt OpenGL"
#  define FBGL_DEVICE "/dev/qtgl"
#  define FBGL_MAGIC FB_QTGL_MAGIC
#  define swrast_configureWindow qtgl_configureWindow
#  define swrast_close_existing qtgl_close_existing
#  define swrast_refresh qtgl_refresh
#  define swrast_interface_impl qtgl_interface_impl
#  define swrast_interface qtgl_interface
#else
#  define FBGL_BACKEND "swrast"
#  define FBGL_DESCRIPTION "OSMesa swrast OpenGL"
#  define FBGL_DEVICE "/dev/swrast"
#  define FBGL_MAGIC FB_SWFB_MAGIC
#endif

extern "C" {
extern struct fb swrast_interface;
}

#include "include/fb_window.h"

struct swrastinfo {
    struct fb_window *window;
    int cmap_size;		/* hardware colormap size */
    int win_width;              /* actual window width */
    int win_height;             /* actual window height */
    int vp_width;               /* actual viewport width */
    int vp_height;              /* actual viewport height */
    struct fb_clip clip;        /* current view clipping */
    short mi_cmap_flag;		/* enabled when there is a non-linear map in memory */

    int mi_memwidth;            /* width of scanline in if_mem */

};

#define SWRAST(ptr) ((struct swrastinfo *)((ptr)->i->pp))
#define SWRASTL(ptr) ((ptr)->i->pp)     /* left hand side version */
#define if_cmap u3.p		/* color map memory */
#define CMR(x) ((struct fb_cmap *)((x)->i->if_cmap))->cmr
#define CMG(x) ((struct fb_cmap *)((x)->i->if_cmap))->cmg
#define CMB(x) ((struct fb_cmap *)((x)->i->if_cmap))->cmb

static int swrast_free(struct fb *ifp);


static void
swrast_xmit_scanlines(struct fb *ifp, int ybase, int nlines, int xbase, int npix)
{
    int y;
    int n;
    struct fb_clip *clp = &(SWRAST(ifp)->clip);

    int sw_cmap;	/* !0 => needs software color map */
    if (SWRAST(ifp)->mi_cmap_flag) {
	sw_cmap = 1;
    } else {
	sw_cmap = 0;
    }

    if (xbase > clp->xpixmax || ybase > clp->ypixmax)
	return;
    if (xbase < clp->xpixmin)
	xbase = clp->xpixmin;
    if (ybase < clp->ypixmin)
	ybase = clp->ypixmin;

    if ((xbase + npix -1) > clp->xpixmax)
	npix = clp->xpixmax - xbase + 1;
    if ((ybase + nlines - 1) > clp->ypixmax)
	nlines = clp->ypixmax - ybase + 1;

    if (sw_cmap) {
	/* Software colormap each line as it's transmitted */
	int x;
	struct fb_pixel *swrastp;
	struct fb_pixel *scanline;

	y = ybase;

	if (FB_DEBUG)
	    printf("Doing sw colormap xmit\n");

	/* Perform software color mapping into temp scanline */
	scanline = (struct fb_pixel *)calloc(ifp->i->if_width, sizeof(struct fb_pixel));
	if (scanline == NULL) {
	    fb_log("fbgl_getmem: scanline memory malloc failed\n");
	    return;
	}

	for (n=nlines; n>0; n--, y++) {
	    swrastp = (struct fb_pixel *)&ifp->i->if_mem[(y*SWRAST(ifp)->mi_memwidth) * sizeof(struct fb_pixel)];
	    for (x=xbase+npix-1; x>=xbase; x--) {
		scanline[x].red   = CMR(ifp)[swrastp[x].red];
		scanline[x].green = CMG(ifp)[swrastp[x].green];
		scanline[x].blue  = CMB(ifp)[swrastp[x].blue];
	    }

	    glPixelStorei(GL_UNPACK_SKIP_PIXELS, xbase);
	    glRasterPos2i(xbase, y);
	    glDrawPixels(npix, 1, GL_BGRA_EXT, GL_UNSIGNED_BYTE, (const GLvoid *)scanline);
	}

	(void)free((void *)scanline);

    } else {
	/* No need for software colormapping */
	glPixelStorei(GL_UNPACK_ROW_LENGTH, SWRAST(ifp)->mi_memwidth);
	glPixelStorei(GL_UNPACK_SKIP_PIXELS, xbase);
	glPixelStorei(GL_UNPACK_SKIP_ROWS, ybase);

	glRasterPos2i(xbase, ybase);
	glDrawPixels(npix, nlines, GL_BGRA_EXT, GL_UNSIGNED_BYTE, (const GLvoid *) ifp->i->if_mem);
    }
}





static int
swrast_getmem(struct fb *ifp, int width, int height)
{
    errno = 0;
    if (fb_store_allocate(ifp, width, height) < 0) {
	fb_log("fbgl_getmem: frame buffer memory allocation failed\n");
	return -1;
    }
    SWRAST(ifp)->mi_memwidth = width;
    SWRAST(ifp)->mi_cmap_flag = 0;
    return 0;
}


/**
 * Given:- the size of the viewport in pixels (vp_width, vp_height)
 *	 - the size of the framebuffer image (if_width, if_height)
 *	 - the current view center (if_xcenter, if_ycenter)
 * 	 - the current zoom (if_xzoom, if_yzoom)
 * Calculate:
 *	 - the position of the viewport in image space
 *		(xscrmin, xscrmax, yscrmin, yscrmax)
 *	 - the portion of the image which is visible in the viewport
 *		(xpixmin, xpixmax, ypixmin, ypixmax)
 */
static void
fb_clipper(struct fb *ifp)
{

    fb_store_clipper(ifp, SWRAST(ifp)->vp_width, SWRAST(ifp)->vp_height,
	ifp->i->if_width, ifp->i->if_height, &SWRAST(ifp)->clip);
}

int
swrast_configureWindow(struct fb *ifp, int width, int height)
{
    if (SWRAST(ifp)->mi_memwidth && width == SWRAST(ifp)->win_width &&
	height == SWRAST(ifp)->win_height)
	return 1;

    if (swrast_getmem(ifp, width, height) < 0)
	return -1;

    SWRAST(ifp)->vp_width = width;
    SWRAST(ifp)->vp_height = height;
    ifp->i->if_width = ifp->i->if_max_width = width;
    ifp->i->if_height = ifp->i->if_max_height = height;
    ifp->i->if_xzoom = 1;
    ifp->i->if_yzoom = 1;
    ifp->i->if_xcenter = width/2;
    ifp->i->if_ycenter = height/2;
    fb_clipper(ifp);

    SWRAST(ifp)->win_width = width;
    SWRAST(ifp)->win_height = height;

    dm_make_current(ifp->i->dmp);

    return 0;
}


static void
swrast_update_window(struct fb *ifp)
{
    fb_window_update(SWRAST(ifp)->window);
}

static int
swrast_open_existing(struct fb *ifp, int width, int height, struct fb_platform_specific *fb_p)
{
    BU_CKMAG(fb_p, FBGL_MAGIC, "OpenGL framebuffer");

    // If this really is an existing ifp, may not need to create this container
    // - the standalone open path may already have allocated provider state.
    if (!ifp->i->pp) {
	if ((ifp->i->pp = (char *)calloc(1, sizeof(struct swrastinfo))) == NULL) {
	    fb_log("fbgl: framebuffer state allocation failed\n");
	    return -1;
	}
    }

    ifp->i->if_width = ifp->i->if_max_width = width;
    ifp->i->if_height = ifp->i->if_max_height = height;

    SWRAST(ifp)->win_width = SWRAST(ifp)->vp_width = width;
    SWRAST(ifp)->win_height = SWRAST(ifp)->vp_height = height;

    /* Initialize window state before allocating pixel storage. */
    ifp->i->if_xzoom = 1;	/* for zoom fakeout */
    ifp->i->if_yzoom = 1;	/* for zoom fakeout */
    ifp->i->if_xcenter = width/2;
    ifp->i->if_ycenter = height/2;

    /* Allocate memory */
    if (!SWRAST(ifp)->mi_memwidth) {
	if (swrast_getmem(ifp, width, height) < 0) {
	    swrast_free(ifp);
	    return -1;
	}
    }

    fb_clipper(ifp);

    ifp->i->dmp = (struct dm *)fb_p->data;
    if (ifp->i->dmp && dm_gl_borrow_fb(ifp->i->dmp, ifp) != BRLCAD_OK)
	return -1;

    return 0;
}

static int
fb_swrast_open(struct fb *ifp, const char *UNUSED(file), int width, int height)
{
    FB_CK_FB(ifp->i);
    width = width > 0 ? width : ifp->i->if_width;
    height = height > 0 ? height : ifp->i->if_height;
    ifp->i->pp = (char *)bu_calloc(1, sizeof(struct swrastinfo), "OpenGL framebuffer state");
    ifp->i->stand_alone = 1;
    SWRAST(ifp)->window = fb_window_open(FBGL_BACKEND, ifp, width, height);
    if (!SWRAST(ifp)->window) {
	bu_free(ifp->i->pp, "OpenGL framebuffer state");
	ifp->i->pp = NULL;
	return -1;
    }
    struct fb_platform_specific platform;
    platform.magic = FBGL_MAGIC;
    platform.data = fb_window_dm(SWRAST(ifp)->window);
    if (swrast_open_existing(ifp, width, height, &platform) < 0) {
	swrast_free(ifp);
	return -1;
    }
    return 0;
}

static struct fb_platform_specific *
swrast_get_fbps(uint32_t magic)
{
    struct fb_platform_specific *fb_ps = NULL;
    BU_GET(fb_ps, struct fb_platform_specific);
    fb_ps->magic = magic;
    fb_ps->data = NULL;
    return fb_ps;
}


static void
swrast_put_fbps(struct fb_platform_specific *fbps)
{
    BU_CKMAG(fbps, FBGL_MAGIC, "OpenGL framebuffer");
    BU_PUT(fbps, struct fb_platform_specific);
    return;
}


static int
swrast_flush(struct fb *UNUSED(ifp))
{
    glFlush();
    return 0;
}


static int
fb_swrast_close(struct fb *ifp)
{
    if (fb_window_close(SWRAST(ifp)->window) != BRLCAD_OK)
	return -1;
    SWRAST(ifp)->window = NULL;
    return swrast_free(ifp);
}

int
swrast_close_existing(struct fb *ifp)
{
    if (ifp->i->dmp && ifp->i->dmp->i->fbp == ifp) {
	ifp->i->dmp->i->fbp = FB_NULL;
	dm_gl_own_fb(ifp->i->dmp);
    }
    ifp->i->dmp = NULL;
    return swrast_free(ifp);
}

/*
 * Handle any pending input events
 */
static int
swrast_poll(struct fb *ifp)
{
    fb_window_update(SWRAST(ifp)->window);
    return fb_window_poll(SWRAST(ifp)->window);
}


/*
 * Free memory resources and close.
 */
static int
swrast_free(struct fb *ifp)
{
    if (FB_DEBUG)
	printf("entering fbgl_free\n");

    /* Close the framebuffer */
    if (FB_DEBUG)
	printf("fbgl_free: complete\n");

    if (SWRASTL(ifp)) {
	fb_window_free(SWRAST(ifp)->window);
	SWRAST(ifp)->window = NULL;
    }

    if (ifp->i->if_mem != NULL) {
	/* free up memory associated with image */
	(void)free(ifp->i->if_mem);
    }

    if (SWRASTL(ifp) != NULL) {
	(void)free((char *)SWRASTL(ifp));
	SWRASTL(ifp) = NULL;
    }

    return 0;
}


static int
swrast_clear(struct fb *ifp, unsigned char *pp)
{
    if (FB_DEBUG)
	printf("entering fbgl_clear\n");

    fb_store_clear(ifp, SWRAST(ifp)->mi_memwidth, pp);

    if (ifp->i->dmp)
	dm_make_current(ifp->i->dmp);

    if (pp != RGBPIXEL_NULL) {
	glClearColor(pp[RED]/255.0, pp[GRN]/255.0, pp[BLU]/255.0, 0.0);
    } else {
	glClearColor(0, 0, 0, 0);
    }

    glClear(GL_COLOR_BUFFER_BIT);

    return 0;
}


static int
swrast_view(struct fb *ifp, int xcenter, int ycenter, int xzoom, int yzoom)
{
    if (FB_DEBUG)
	printf("entering fbgl_view\n");

    int changed = fb_store_view(ifp, xcenter, ycenter, xzoom, yzoom);
    if (changed <= 0)
	return changed;

    if (ifp->i->dmp) {
	dm_make_current(ifp->i->dmp);

	gl_debug_print(ifp->i->dmp, "FB: view", ifp->i->dmp->i->dm_debugLevel);
    }

    fb_clipper(ifp);

    if (ifp->i->dmp && ifp->i->dmp->i->dm_debugLevel > 3)
	gl_debug_print(ifp->i->dmp, "FB: view after:", ifp->i->dmp->i->dm_debugLevel);

    dm_set_dirty(ifp->i->dmp, 1);
    return 0;
}


/* read count pixels into pixelp starting at x, y */
static ssize_t
swrast_read(struct fb *ifp, int x, int y, unsigned char *pixelp, size_t count)
{
    if (FB_DEBUG)
	printf("entering fbgl_read\n");
    return fb_store_read(ifp, SWRAST(ifp)->mi_memwidth, x, y, pixelp, count);
}


/* write count pixels from pixelp starting at xstart, ystart */
static ssize_t
swrast_write(struct fb *ifp, int xstart, int ystart, const unsigned char *pixelp, size_t count)
{
    if (FB_DEBUG)
	printf("entering fbgl_write\n");
    return fb_store_write(ifp, SWRAST(ifp)->mi_memwidth, xstart, ystart, pixelp, count);
}


/*
 * The task of this routine is to reformat the pixels into WIN
 * internal form, and then arrange to have them sent to the screen
 * separately.
 */
static int
swrast_writerect(struct fb *ifp, int xmin, int ymin, int width, int height, const unsigned char *pp)
{
    if (FB_DEBUG)
	printf("entering fbgl_writerect\n");
    int written = fb_store_writerect(ifp, SWRAST(ifp)->mi_memwidth,
	xmin, ymin, width, height, pp, 0);
    if (written > 0)
	swrast_update_window(ifp);
    return written;
}


/*
 * The task of this routine is to reformat the pixels into WIN
 * internal form, and then arrange to have them sent to the screen
 * separately.
 */
static int
swrast_bwwriterect(struct fb *ifp, int xmin, int ymin, int width, int height, const unsigned char *pp)
{
    if (FB_DEBUG)
	printf("entering fbgl_bwwriterect\n");
    int written = fb_store_writerect(ifp, SWRAST(ifp)->mi_memwidth,
	xmin, ymin, width, height, pp, 1);
    if (written > 0)
	swrast_update_window(ifp);
    return written;
}


static int
swrast_rmap(struct fb *ifp, ColorMap *cmp)
{
    if (FB_DEBUG)
	printf("entering fbgl_rmap\n");
    return fb_store_colormap_read(ifp, cmp);
}


static int
swrast_wmap(struct fb *ifp, const ColorMap *cmp)
{
    if (FB_DEBUG)
	printf("entering fbgl_wmap\n");

    if (fb_store_colormap_write(ifp, cmp, &SWRAST(ifp)->mi_cmap_flag))
	swrast_update_window(ifp);
    return 0;
}


static int
swrast_help(struct fb *ifp)
{
    fb_log("Description: %s\n", ifp->i->if_type);
    fb_log("Device: %s\n", ifp->i->if_name);
    fb_log("Max width height: %d %d\n",
	   ifp->i->if_max_width,
	   ifp->i->if_max_height);
    fb_log("Default width height: %d %d\n",
	   ifp->i->if_width,
	   ifp->i->if_height);
    fb_log("Usage: %s\n", FBGL_DEVICE);

    return 0;
}


static int
swrast_setcursor(struct fb *ifp, const unsigned char *UNUSED(bits), int UNUSED(xbits), int UNUSED(ybits), int UNUSED(xorig), int UNUSED(yorig))
{
    FB_CK_FB(ifp->i);

    // If it should ever prove desirable to alter the cursor or disable it, here's how it is done:
    // dynamic_cast<osgViewer::GraphicsWindow*>(camera->getGraphicsContext()))->setCursor(osgViewer::GraphicsWindow::NoCursor);

    return 0;
}


static int
swrast_cursor(struct fb *UNUSED(ifp), int UNUSED(mode), int UNUSED(x), int UNUSED(y))
{

    fb_log("fbgl_cursor\n");
    return 0;
}


int
swrast_refresh(struct fb *ifp, int x, int y, int w, int h)
{
    if (fb_store_refresh_rect(&x, &y, &w, &h) < 0)
	return BRLCAD_ERROR;

    if (ifp->i->dmp)
	gl_debug_print(ifp->i->dmp, "FB: refresh", ifp->i->dmp->i->dm_debugLevel);

    int mm;
    glGetIntegerv(GL_MATRIX_MODE, &mm);

    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();

    struct fb_clip *clp;
    fb_clipper(ifp);
    clp = &(SWRAST(ifp)->clip);
    glOrtho(clp->oleft, clp->oright, clp->obottom, clp->otop, -1.0, 1.0);
    glPixelZoom((float) ifp->i->if_xzoom, (float) ifp->i->if_yzoom);

    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();

    glViewport(0, 0, SWRAST(ifp)->win_width, SWRAST(ifp)->win_height);
#ifdef FBGL_QTGL
    /* Qt composites this target as premultiplied RGBA. */
    glPushAttrib(GL_ENABLE_BIT | GL_PIXEL_MODE_BIT);
    glDisable(GL_BLEND);
    glDisable(GL_ALPHA_TEST);
    glPixelTransferf(GL_ALPHA_SCALE, 0);
    glPixelTransferf(GL_ALPHA_BIAS, 1);
#endif
    swrast_xmit_scanlines(ifp, y, h, x, w);
#ifdef FBGL_QTGL
    glPopAttrib();
#endif
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glMatrixMode(mm);

    if (ifp->i->dmp && ifp->i->dmp->i->dm_debugLevel > 3)
	gl_debug_print(ifp->i->dmp, "FB: refresh after:", ifp->i->dmp->i->dm_debugLevel);

    dm_set_dirty(ifp->i->dmp, 1);
    return 0;
}


/* This is the ONLY thing that we normally "export" */
struct fb_impl swrast_interface_impl =
{
    0,			/* magic number slot */
    FBGL_MAGIC,
    fb_swrast_open,	/* open device */
    swrast_open_existing,    /* existing device_open */
    swrast_close_existing,    /* existing device_close */
    swrast_get_fbps,         /* get platform specific memory */
    swrast_put_fbps,         /* free platform specific memory */
    fb_swrast_close,	/* close device */
    swrast_clear,		/* clear device */
    swrast_read,		/* read pixels */
    swrast_write,		/* write pixels */
    swrast_rmap,		/* read colormap */
    swrast_wmap,		/* write colormap */
    swrast_view,		/* set view */
    fb_sim_getview,	/* get view */
    swrast_setcursor,	/* define cursor */
    swrast_cursor,		/* set cursor */
    fb_sim_getcursor,	/* get cursor */
    fb_sim_readrect,	/* read rectangle */
    swrast_writerect,	/* write rectangle */
    fb_sim_bwreadrect,
    swrast_bwwriterect,	/* write rectangle */
    swrast_configureWindow,
    swrast_refresh,
    swrast_poll,		/* process events */
    swrast_flush,		/* flush output */
    swrast_free,		/* free resources */
    swrast_help,		/* help message */
    FBGL_DESCRIPTION,	/* device description */
    FB_XMAXSCREEN,		/* max width */
    FB_YMAXSCREEN,		/* max height */
    FBGL_DEVICE,		/* short device name */
    512,		/* default/current width */
    512,		/* default/current height */
    -1,			/* select file desc */
    -1,			/* file descriptor */
    1, 1,		/* zoom */
    256, 256,		/* window center */
    0, 0, 0,		/* cursor */
    PIXEL_NULL,		/* page_base */
    PIXEL_NULL,		/* page_curp */
    PIXEL_NULL,		/* page_endp */
    -1,			/* page_no */
    0,			/* page_dirty */
    0L,			/* page_curpos */
    0L,			/* page_pixels */
    0,			/* debug */
    50000,		/* refresh rate */
    NULL,
    NULL,
    0,
    NULL,
    {0}, /* u1 */
    {0}, /* u2 */
    {0}, /* u3 */
    {0}, /* u4 */
    {0}, /* u5 */
    {0}, /* u6 */
    0,   /* if_interactive */
    {{FB_EVENT_NONE, 0, 0, 0, 0, 0}}, /* if_equeue */
    0,   /* if_ehead */
    0    /* if_etail */
};

extern "C" {
struct fb swrast_interface = { &swrast_interface_impl };
}

#ifdef DM_PLUGIN
extern "C" COMPILER_DLLEXPORT const struct fb_plugin *
fb_plugin_info(void)
{
    static const struct fb_plugin info = { &swrast_interface };
    return &info;
}
#endif

/* Because class is actually used to access a struct
 * entry in this file, preserve our redefinition
 * of class for the benefit of avoiding C++ name
 * collisions until the end of this file */
#undef class

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
