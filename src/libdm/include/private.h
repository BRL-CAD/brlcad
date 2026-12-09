/*                    D M _ P R I V A T E . H
 * BRL-CAD
 *
 * Copyright (c) 2014-2026 United States Government as represented by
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
/** @file private.h
 *
 * Internal header for the display manager library.
 *
 */

#include "common.h"

#ifndef DM_PRIVATE_H
#define DM_PRIVATE_H

/* Authentication override for the current thread's remote fb_open call. */
__BEGIN_DECLS
extern const char *fb_auth_token_override(void);
extern const char *fb_tls_pin_override(void);
__END_DECLS

#include <limits.h> /* For INT_MAX */
#include <stdlib.h>

#include "vmath.h"
#include "dm.h"

#include "./calltable.h"

#define DM_MIN (-2048)
#define DM_MAX (2047)

#define DM_O(_m) offsetof(struct dm_impl, _m)

/*
 * Display coordinate conversion:
 * GED is using -2048..+2048,
 * X is 0..width, 0..height
 */
#define DIVBY4096(x) (((double)(x))*INV_4096)
#define GED_TO_Xx(_dmp, x) ((int)((DIVBY4096(x)+0.5)*_dmp->i->dm_width))
#define GED_TO_Xy(_dmp, x) ((int)((0.5-DIVBY4096(x))*_dmp->i->dm_height))
#define Xx_TO_GED(_dmp, x) ((int)(((x)/(double)_dmp->i->dm_width - 0.5) * BV_RANGE))
#define Xy_TO_GED(_dmp, x) ((int)((0.5 - (x)/(double)_dmp->i->dm_height) * BV_RANGE))

/* +-2048 to +-1 */
#define GED_TO_PM1(x) (((fastf_t)(x))*INV_BV)


/* Line Styles */
#define DM_SOLID_LINE 0
#define DM_DASHED_LINE 1

/* Colors */
#define DM_COLOR_HI	((short)230)
#define DM_COLOR_LOW	((short)0)
#define DM_BLACK_R	DM_COLOR_LOW
#define DM_BLACK_G	DM_COLOR_LOW
#define DM_BLACK_B	DM_COLOR_LOW
#define DM_RED_R	DM_COLOR_HI
#define DM_RED_G	DM_COLOR_LOW
#define DM_RED_B	DM_COLOR_LOW
#define DM_BLUE_R	DM_COLOR_LOW
#define DM_BLUE_G	DM_COLOR_LOW
#define DM_BLUE_B	DM_COLOR_HI
#define DM_YELLOW_R	DM_COLOR_HI
#define DM_YELLOW_G	DM_COLOR_HI
#define DM_YELLOW_B	DM_COLOR_LOW
#define DM_WHITE_R	DM_COLOR_HI
#define DM_WHITE_G	DM_COLOR_HI
#define DM_WHITE_B	DM_COLOR_HI
#define DM_BLACK	DM_BLACK_R, DM_BLACK_G, DM_BLACK_B
#define DM_RED		DM_RED_R, DM_RED_G, DM_RED_B
#define DM_BLUE		DM_BLUE_R, DM_BLUE_G, DM_BLUE_B
#define DM_YELLOW	DM_YELLOW_R, DM_YELLOW_G, DM_YELLOW_B
#define DM_WHITE	DM_WHITE_R, DM_WHITE_G, DM_WHITE_B

#define DM_COPY_COLOR(_dr, _dg, _db, _sr, _sg, _sb) {\
	(_dr) = (_sr);\
	(_dg) = (_sg);\
	(_db) = (_sb); }
#define DM_SAME_COLOR(_dr, _dg, _db, _sr, _sg, _sb)(\
	(_dr) == (_sr) &&\
	(_dg) == (_sg) &&\
	(_db) == (_sb))

__BEGIN_DECLS

DM_EXPORT extern struct fb remote_interface; /* not in list[] */

/* Always included */
extern struct fb debug_interface, disk_interface, stk_interface;
extern struct fb memory_interface, fb_null_interface;

/* Shared memory (shmget et. al.) key common to multiple framebuffers */
#define SHMEM_KEY 42

/* Maximum memory buffer allocation.
 *
 * Care must be taken as this can result in a large default memory
 * allocation that can have an impact on performance or minimum system
 * requirements.  For example, 20*1024 results in a 20480x20480 buffer
 * and a 1.6GB allocation.  Using 32*1024 results in a 4GB allocation.
 * Also, note that mged and rt do not share contexts, so normal
 * operation can default allocate 2 framebuffers plus 1 for each
 * render to a window.
 *
 * FIXME: this should be dynamic.
 */
#define FB_XMAXSCREEN 8*1024 /* 268MB */
#define FB_YMAXSCREEN 8*1024 /* 268MB */

/* setting to 1 turns on general intrface debugging for all fb types */
#define FB_DEBUG 0

/*
 * Structure of color map in shared memory region.  Has exactly the
 * same format as the SGI hardware "gammaramp" map Note that only the
 * lower 8 bits are significant.
 */
struct fb_cmap {
    short cmr[256];
    short cmg[256];
    short cmb[256];
};


/*
 * This defines the format of the in-memory framebuffer copy.  The
 * alpha component and reverse order are maintained for compatibility
 * with /dev/sgi
 */
struct fb_pixel {
    unsigned char blue;
    unsigned char green;
    unsigned char red;
    unsigned char alpha;
};


/* Clipping structure for zoom/pan operations */
struct fb_clip {
    int xpixmin;	/* view clipping planes clipped to pixel memory space*/
    int xpixmax;
    int ypixmin;
    int ypixmax;
    int xscrmin;	/* view clipping planes */
    int xscrmax;
    int yscrmin;
    int yscrmax;
    double oleft;	/* glOrtho parameters */
    double oright;
    double otop;
    double obottom;
};

/*
 * Optional presentation hook used when /dev/mem is attached to an existing
 * display manager.  Keeping the pixels in the memory framebuffer lets fbserv
 * use the normal libfb protocol while the owning display manager decides how
 * those pixels are presented in its native context.
 */
struct fb_mem_platform_data {
    void *data;
    int (*refresh)(void *data, const unsigned char *pixels,
	int image_width, int image_height,
	int xcenter, int ycenter, int xzoom, int yzoom,
	int x, int y, int width, int height);
};

DM_EXPORT extern int fb_sim_writerect(struct fb *ifp, int xmin, int ymin, int _width, int _height, const unsigned char *pp);
DM_EXPORT extern int fb_sim_bwwriterect(struct fb *ifp, int xmin, int ymin, int _width, int _height, const unsigned char *pp);

DM_EXPORT extern void fb_store_clear(struct fb *ifp, int scanline_width, const unsigned char *pixel);
DM_EXPORT extern int fb_store_size(size_t *pixel_size, size_t *storage_size, int scanline_width, int height);
DM_EXPORT extern int fb_store_create(char **storage, size_t *pixel_size, int scanline_width, int height);
DM_EXPORT extern int fb_store_allocate(struct fb *ifp, int scanline_width, int height);
DM_EXPORT extern ssize_t fb_store_read(struct fb *ifp, int scanline_width, int x, int y, unsigned char *pixels, size_t count);
DM_EXPORT extern ssize_t fb_store_write(struct fb *ifp, int scanline_width, int x, int y, const unsigned char *pixels, size_t count);
DM_EXPORT extern int fb_store_writerect(struct fb *ifp, int scanline_width, int xmin, int ymin, int width, int height, const unsigned char *pixels, int monochrome);
DM_EXPORT extern int fb_store_view(struct fb *ifp, int xcenter, int ycenter, int xzoom, int yzoom);
DM_EXPORT extern void fb_store_clipper(struct fb *ifp, int viewport_width, int viewport_height, int pixel_width, int pixel_height, struct fb_clip *clip);
DM_EXPORT extern void fb_store_colormap_init(struct fb *ifp);
DM_EXPORT extern int fb_store_colormap_read(struct fb *ifp, ColorMap *cmap);
DM_EXPORT extern int fb_store_colormap_write(struct fb *ifp, const ColorMap *cmap, short *nonlinear);
DM_EXPORT extern int fb_store_colormap_is_linear(const struct fb *ifp);
DM_EXPORT extern int fb_store_refresh_rect(int *x, int *y, int *width, int *height);
DM_EXPORT extern int fb_store_scanline_count(const struct fb *ifp, int x, size_t count);

__END_DECLS

/************************************************/
/* dm-*.c macros for autogenerating common code */
/************************************************/

#define HIDDEN_DM_FUNCTION_PROTOTYPES(_dmtype) \
    static int _dmtype##_close(struct dm *dmp); \
    static int _dmtype##_drawBegin(struct dm *dmp); \
    static int _dmtype##_drawEnd(struct dm *dmp); \
    static int _dmtype##_normal(struct dm *dmp); \
    static int _dmtype##_loadMatrix(struct dm *dmp, fastf_t *mat, int which_eye); \
    static int _dmtype##_drawString2D(struct dm *dmp, char *str, fastf_t x, fastf_t y, int size, int use_aspect); \
    static int _dmtype##_drawLine2D(struct dm *dmp, fastf_t x_1, fastf_t y_1, fastf_t x_2, fastf_t y_2); \
    static int _dmtype##_drawLine3D(struct dm *dmp, point_t pt1, point_t pt2); \
    static int _dmtype##_drawLines3D(struct dm *dmp, int npoints, point_t *points, int sflag); \
    static int _dmtype##_drawPoint2D(struct dm *dmp, fastf_t x, fastf_t y); \
    static int _dmtype##_drawPoint3D(struct dm *dmp, point_t point); \
    static int _dmtype##_drawPoints3D(struct dm *dmp, int npoints, point_t *points); \
    static int _dmtype##_drawVList(struct dm *dmp, struct bv_vlist *vp); \
    static int _dmtype##_draw(struct dm *dmp, struct bv_vlist *(*callback_function)(void *), void **data); \
    static int _dmtype##_setFGColor(struct dm *dmp, unsigned char r, unsigned char g, unsigned char b, int strict, fastf_t transparency); \
    static int _dmtype##_setBGColor(struct dm *dmp, unsigned char r, unsigned char g, unsigned char b); \
    static int _dmtype##_setLineAttr(struct dm *dmp, int width, int style); \
    static int _dmtype##_configureWin_guts(struct dm *dmp, int force); \
    static int _dmtype##_configureWin(struct dm *dmp, int force);                    \
    static int _dmtype##_setLight(struct dm *dmp, int lighting_on); \
    static int _dmtype##_setTransparency(struct dm *dmp, int transparency_on); \
    static int _dmtype##_setDepthMask(struct dm *dmp, int depthMask_on); \
    static int _dmtype##_setZBuffer(struct dm *dmp, int zbuffer_on); \
    static int _dmtype##_setWinBounds(struct dm *dmp, fastf_t *w); \
    static int _dmtype##_debug(struct dm *dmp, int lvl); \
    static int _dmtype##_beginDList(struct dm *dmp, unsigned int list); \
    static int _dmtype##_endDList(struct dm *dmp); \
    static int _dmtype##_drawDList(struct dm *dmp, unsigned int list); \
    static int _dmtype##_freeDLists(struct dm *dmp, unsigned int list, int range); \
    static int _dmtype##_getDisplayImage(struct dm *dmp, unsigned char **image);

#endif /* DM_PRIVATE_H */

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
