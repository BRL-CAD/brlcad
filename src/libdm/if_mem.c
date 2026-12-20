/*                        I F _ M E M . C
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
/** @file if_mem.c
 *
 * A Memory (virtual) Frame Buffer Interface.
 *
 */
/** @} */

#include "common.h"

#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <string.h>

#include "bu/color.h"
#include "bu/log.h"
#include "bu/str.h"
#include "bu/log.h"
#include "./include/private.h"
#include "dm.h"


/* Per connection private info */
struct mem_info {
    struct fb *fbp;		/* attached frame buffer (if any) */
    unsigned char *mem;	/* memory frame buffer */
    ColorMap cmap;		/* color map buffer */
    int mem_dirty;	/* !0 implies unflushed written data */
    int cmap_dirty;	/* !0 implies unflushed written cmap */
    int write_thru;	/* !0 implies pass-thru write mode */
    struct fb_mem_platform_data presentation;
};
#define MI(ptr) ((struct mem_info *)((ptr)->i->u1.p))
#define MIL(ptr) ((ptr)->i->u1.p)		/* left hand side version */

#define MODE_1MASK	(1<<1)
#define MODE_1BUFFERED	(0<<1)		/* output flushed only at close */
#define MODE_1IMMEDIATE	(1<<1)		/* pass-through writes */

#define MODE_2MASK	(1<<2)
#define MODE_2CLEAR	(0<<2)		/* assume fb opens clear */
#define MODE_2PREREAD	(1<<2)		/* pre-read data from struct fb */

static struct modeflags {
    char c;
    long mask;
    long value;
    const char *help;
} modeflags[] = {
    { 'w',	MODE_1MASK, MODE_1IMMEDIATE,
      "Write thru mode - pass writes directly to attached frame buffer" },
    { 'r',  MODE_2MASK, MODE_2PREREAD,
      "Pre-Read attached frame buffer data - else assumes clear" },
    { '\0', 0, 0, "" }
};

static int mem_close(struct fb *ifp);

static unsigned char *
mem_alloc_pixels(int width, int height)
{
    /* The legacy read, write and clear routines use signed byte offsets. */
    if (width <= 0 || height <= 0 || width > INT_MAX / 3 / height)
	return NULL;
    return (unsigned char *)calloc((size_t)width * height, 3);
}


static int
mem_open(struct fb *ifp, const char *file, int width, int height)
{
    int mode;
    const char *cp;
    struct fb *fbp;
    char modebuf[80];
    char *mp;
    int alpha;
    struct modeflags *mfp;

    FB_CK_FB(ifp->i);

    /* This function doesn't look like it will work if file
     * is NULL - stop before we start, if that's the case.*/
    if (file == NULL) return -1;

    /*
     * First, attempt to determine operating mode for this open,
     * based upon the "unit number" or flags.
     * file = "/dev/mem###"
     * The default mode is zero.
     */
    mode = 0;

	if (bu_strncmp(file, "/dev/mem", 8)) {
	    /* How did this happen?? */
	    mode = 0;
	} else {
	    /* Parse the options */
	    alpha = 0;
	    mp = &modebuf[0];
	    cp = &file[8];
	    while (*cp != '\0' && !isspace((int)*cp)) {
		*mp++ = *cp;	/* copy it to buffer */
		if (isdigit((int)*cp)) {
		    cp++;
		    continue;
		}
		alpha++;
		for (mfp = modeflags; mfp->c != '\0'; mfp++) {
		    if (mfp->c == *cp) {
			mode = (mode&~mfp->mask)|mfp->value;
			break;
		    }
		}
		if (mfp->c == '\0' && *cp != '-') {
		    fb_log("if_mem: unknown option '%c' ignored\n", *cp);
		}
		cp++;
	    }
	    *mp = '\0';
	    if (!alpha)
		mode = atoi(modebuf);
	}

    /* build a local static info struct */
    size_t msize = sizeof(struct mem_info);
    if ((MIL(ifp) = (char *)calloc(1, msize)) == NULL) {
	fb_log("mem_open:  mem_info malloc failed\n");
	return -1;
    }
    cp = &file[strlen("/dev/mem")];
    while (*cp != '\0' && *cp != ' ' && *cp != '\t')
	cp++;	/* skip suffix */
    while (*cp != '\0' && (*cp == ' ' || *cp == '\t' || *cp == ';'))
	cp++;	/* skip blanks and separators */

    if (*cp) {
	/* frame buffer device specified */
	if ((fbp = fb_open(cp, width, height)) == FB_NULL) {
	    free(MIL(ifp));
	    return -1;
	}
	MI(ifp)->fbp = fbp;
	ifp->i->if_width = fbp->i->if_width;
	ifp->i->if_height = fbp->i->if_height;
	ifp->i->if_selfd = fbp->i->if_selfd;
	if ((mode & MODE_1MASK) == MODE_1IMMEDIATE)
	    MI(ifp)->write_thru = 1;
    } else {
	/* no frame buffer specified */
	if (width > 0)
	    ifp->i->if_width = width;
	if (height > 0)
	    ifp->i->if_height = height;
    }
    if ((MI(ifp)->mem = mem_alloc_pixels(ifp->i->if_width, ifp->i->if_height)) == NULL) {
	fb_log("mem_open:  memory buffer malloc failed\n");
	if (MI(ifp)->fbp)
	    fb_close(MI(ifp)->fbp);
	(void)free(MIL(ifp));
	return -1;
    }
    if ((MI(ifp)->fbp != FB_NULL)
	&& (mode & MODE_2MASK) == MODE_2PREREAD) {
	/* Pre read all of the image data and cmap */
	int got;
	got = fb_readrect(MI(ifp)->fbp, 0, 0,
			  ifp->i->if_width, ifp->i->if_height,
			  (unsigned char *)MI(ifp)->mem);
	if (got != ifp->i->if_width * ifp->i->if_height) {
	    fb_log("if_mem:  WARNING: pre-read of %d only got %d, your image is truncated.\n",
		   ifp->i->if_width * ifp->i->if_height, got);
	}
	if (fb_rmap(MI(ifp)->fbp, &(MI(ifp)->cmap)) < 0)
	    fb_make_linear_cmap(&(MI(ifp)->cmap));
    } else {
	/* Image data begins black, colormap linear */
	fb_make_linear_cmap(&(MI(ifp)->cmap));
    }

    return 0;
}

static struct fb_platform_specific *
mem_get_fbps(uint32_t magic)
{
    struct fb_platform_specific *fbps;
    BU_GET(fbps, struct fb_platform_specific);
    fbps->magic = magic;
    fbps->data = NULL;
    return fbps;
}


static void
mem_put_fbps(struct fb_platform_specific *fbps)
{
    if (fbps)
	BU_PUT(fbps, struct fb_platform_specific);
}

static int
mem_open_existing(struct fb *ifp, int width, int height, struct fb_platform_specific *fb_p)
{
    if (!fb_p || fb_p->magic != FB_MEMORY_MAGIC ||
	mem_open(ifp, "/dev/mem", width, height) != 0)
	return -1;

    if (fb_p->data) {
	MI(ifp)->presentation =
	    *(struct fb_mem_platform_data *)fb_p->data;
    }
    ifp->i->if_xzoom = 1;
    ifp->i->if_yzoom = 1;
    ifp->i->if_xcenter = ifp->i->if_width / 2;
    ifp->i->if_ycenter = ifp->i->if_height / 2;
    return 0;
}

static int
mem_close_existing(struct fb *ifp)
{
    return mem_close(ifp);
}

static int
mem_configure_window(struct fb *ifp, int width, int height)
{
    if (!MI(ifp) || !MI(ifp)->presentation.refresh || width <= 0 || height <= 0 ||
	(width == ifp->i->if_width && height == ifp->i->if_height))
	return 0;

    unsigned char *pixels = mem_alloc_pixels(width, height);
    if (!pixels)
	return -1;
    free(MI(ifp)->mem);
    MI(ifp)->mem = pixels;
    MI(ifp)->mem_dirty = 1;
    fb_make_linear_cmap(&(MI(ifp)->cmap));
    ifp->i->if_width = width;
    ifp->i->if_height = height;
    ifp->i->if_xzoom = 1;
    ifp->i->if_yzoom = 1;
    ifp->i->if_xcenter = width / 2;
    ifp->i->if_ycenter = height / 2;
    return 0;
}

static int
mem_refresh(struct fb *ifp, int x, int y, int w, int h)
{
    if (!MI(ifp)->presentation.refresh)
	return 0;
    return MI(ifp)->presentation.refresh(MI(ifp)->presentation.data,
	MI(ifp)->mem, ifp->i->if_width, ifp->i->if_height,
	ifp->i->if_xcenter, ifp->i->if_ycenter,
	ifp->i->if_xzoom, ifp->i->if_yzoom, x, y, w, h);
}

static int
mem_close(struct fb *ifp)
{
    if (ifp->i->dmp && ifp->i->dmp->i->fbp == ifp)
	ifp->i->dmp->i->fbp = FB_NULL;
    /*
     * Flush memory/cmap to attached frame buffer if any
     */
    if (MI(ifp)->fbp != FB_NULL) {
	if (MI(ifp)->cmap_dirty) {
	    fb_wmap(MI(ifp)->fbp, &(MI(ifp)->cmap));
	}
	if (MI(ifp)->mem_dirty) {
	    fb_writerect(MI(ifp)->fbp, 0, 0,
			 ifp->i->if_width, ifp->i->if_height, (unsigned char *)MI(ifp)->mem);
	}
	fb_close(MI(ifp)->fbp);
	MI(ifp)->fbp = FB_NULL;
    }
    (void)free((char *)MI(ifp)->mem);
    (void)free((char *)MIL(ifp));

    return 0;
}


static int
mem_clear(struct fb *ifp, unsigned char *pp)
{
    RGBpixel v;
    register int n;
    register unsigned char *cp;

    if (pp == RGBPIXEL_NULL) {
	v[RED] = v[GRN] = v[BLU] = 0;
    } else {
	v[RED] = (pp)[RED];
	v[GRN] = (pp)[GRN];
	v[BLU] = (pp)[BLU];
    }

    cp = MI(ifp)->mem;
    if (v[RED] == v[GRN] && v[RED] == v[BLU]) {
	int bytes = ifp->i->if_width*ifp->i->if_height*3;
	if (v[RED] == 0)
	    memset((char *)cp, 0, bytes);	/* all black */
	else
	    memset(cp, v[RED], bytes);	/* all grey */
    } else {
	for (n = ifp->i->if_width*ifp->i->if_height; n; n--) {
	    *cp++ = v[RED];
	    *cp++ = v[GRN];
	    *cp++ = v[BLU];
	}
    }
    if (MI(ifp)->write_thru) {
	return fb_clear(MI(ifp)->fbp, pp);
    } else {
	MI(ifp)->mem_dirty = 1;
    }
    return 0;
}


static ssize_t
mem_read(struct fb *ifp, int x, int y, unsigned char *pixelp, size_t count)
{
    size_t pixels_to_end;

    if (x < 0 || x >= ifp->i->if_width || y < 0 || y >= ifp->i->if_height)
	return -1;

    /* make sure we don't run off the end of the buffer */
    pixels_to_end = ifp->i->if_width*ifp->i->if_height - (y*ifp->i->if_width + x);
    if (pixels_to_end < count)
	count = pixels_to_end;

    memcpy((char *)pixelp, &(MI(ifp)->mem[(y*ifp->i->if_width + x)*3]), count*3);

    return count;
}


static ssize_t
mem_write(struct fb *ifp, int x, int y, const unsigned char *pixelp, size_t count)
{
    size_t pixels_to_end;

    if (x < 0 || x >= ifp->i->if_width || y < 0 || y >= ifp->i->if_height)
	return -1;

    /* make sure we don't run off the end of the buffer */
    pixels_to_end = ifp->i->if_width*ifp->i->if_height - (y*ifp->i->if_width + x);
    if (pixels_to_end < count)
	count = pixels_to_end;

    memcpy(&(MI(ifp)->mem[(y*ifp->i->if_width + x)*3]), (char *)pixelp, count*3);

    if (MI(ifp)->write_thru) {
	return fb_write(MI(ifp)->fbp, x, y, pixelp, count);
    } else {
	MI(ifp)->mem_dirty = 1;
    }
    return count;
}


static int
mem_rmap(struct fb *ifp, ColorMap *cmp)
{
    *cmp = MI(ifp)->cmap;		/* struct copy */
    return 0;
}


static int
mem_wmap(struct fb *ifp, const ColorMap *cmp)
{
    if (cmp == COLORMAP_NULL) {
	fb_make_linear_cmap(&(MI(ifp)->cmap));
    } else {
	MI(ifp)->cmap = *cmp;		/* struct copy */
    }

    if (MI(ifp)->write_thru) {
	return fb_wmap(MI(ifp)->fbp, cmp);
    } else {
	MI(ifp)->cmap_dirty = 1;
    }
    return 0;
}


static int
mem_view(struct fb *ifp, int xcenter, int ycenter, int xzoom, int yzoom)
{
    fb_sim_view(ifp, xcenter, ycenter, xzoom, yzoom);
    if (MI(ifp)->write_thru) {
	return fb_view(MI(ifp)->fbp, xcenter, ycenter,
		       xzoom, yzoom);
    }
    return 0;
}


static int
mem_getview(struct fb *ifp, int *xcenter, int *ycenter, int *xzoom, int *yzoom)
{
    if (MI(ifp)->write_thru) {
	return fb_getview(MI(ifp)->fbp, xcenter, ycenter,
			  xzoom, yzoom);
    }
    fb_sim_getview(ifp, xcenter, ycenter, xzoom, yzoom);
    return 0;
}


static int
mem_setcursor(struct fb *ifp, const unsigned char *bits, int xbits, int ybits, int xorig, int yorig)
{
    if (MI(ifp)->write_thru) {
	return fb_setcursor(MI(ifp)->fbp,
			    bits, xbits, ybits, xorig, yorig);
    }
    return 0;
}


static int
mem_cursor(struct fb *ifp, int mode, int x, int y)
{
    fb_sim_cursor(ifp, mode, x, y);
    if (MI(ifp)->write_thru) {
	return fb_cursor(MI(ifp)->fbp, mode, x, y);
    }
    return 0;
}


static int
mem_getcursor(struct fb *ifp, int *mode, int *x, int *y)
{
    if (MI(ifp)->write_thru) {
	return fb_getcursor(MI(ifp)->fbp, mode, x, y);
    }
    fb_sim_getcursor(ifp, mode, x, y);
    return 0;
}


static int
mem_poll(struct fb *ifp)
{
    if (MI(ifp)->write_thru) {
	return fb_poll(MI(ifp)->fbp);
    }
    return 0;
}


static int
mem_flush(struct fb *ifp)
{
    /*
     * Flush memory/cmap to attached frame buffer if any
     */
    if (MI(ifp)->fbp != FB_NULL) {
	if (MI(ifp)->cmap_dirty) {
	    fb_wmap(MI(ifp)->fbp, &(MI(ifp)->cmap));
	    MI(ifp)->cmap_dirty = 0;
	}
	if (MI(ifp)->mem_dirty) {
	    fb_writerect(MI(ifp)->fbp, 0, 0,
			 ifp->i->if_width, ifp->i->if_height, (unsigned char *)MI(ifp)->mem);
	    MI(ifp)->mem_dirty = 0;
	}
	return fb_flush(MI(ifp)->fbp);
    }

    MI(ifp)->cmap_dirty = 0;
    MI(ifp)->mem_dirty = 0;
    return 0;	/* success */
}


static int
mem_help(struct fb *ifp)
{
    struct modeflags *mfp;

    fb_log("Description: %s\n", memory_interface.i->if_type);
    fb_log("Device: %s\n", ifp->i->if_name);
    fb_log("Max width/height: %d %d\n",
	   memory_interface.i->if_max_width,
	   memory_interface.i->if_max_height);
    fb_log("Default width/height: %d %d\n",
	   memory_interface.i->if_width,
	   memory_interface.i->if_height);
    fb_log("Usage: /dev/mem[options] [attached_framebuffer]\n");
    for (mfp = modeflags; mfp->c != '\0'; mfp++) {
	fb_log("   %c   %s\n", mfp->c, mfp->help);
    }
    return 0;
}


/* This is the ONLY thing that we normally "export" */
struct fb_impl memory_interface_impl =  {
    0,
    FB_MEMORY_MAGIC,
    mem_open,		/* device_open */
    mem_open_existing,	/* existing device_open */
    mem_close_existing,	/* existing device_close */
    mem_get_fbps,
    mem_put_fbps,
    mem_close,		/* device_close */
    mem_clear,		/* device_clear */
    mem_read,		/* buffer_read */
    mem_write,		/* buffer_write */
    mem_rmap,		/* colormap_read */
    mem_wmap,		/* colormap_write */
    mem_view,		/* set view */
    mem_getview,	/* get view */
    mem_setcursor,	/* define cursor */
    mem_cursor,		/* set cursor */
    mem_getcursor,	/* get cursor */
    fb_sim_readrect,	/* rectangle read */
    fb_sim_writerect,	/* rectangle write */
    fb_sim_bwreadrect,
    fb_sim_bwwriterect,
    mem_configure_window,
    mem_refresh,
    mem_poll,		/* poll */
    mem_flush,		/* flush */
    mem_close,		/* free */
    mem_help,		/* help message */
    "Memory Buffer",	/* device description */
    FB_XMAXSCREEN,	/* max width */
    FB_YMAXSCREEN,	/* max height */
    "/dev/mem",		/* short device name */
    512,		/* default/current width */
    512,		/* default/current height */
    -1,			/* select fd */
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
    0,			/* refresh rate */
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

struct fb memory_interface =  { &memory_interface_impl };

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
