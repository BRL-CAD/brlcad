/*                       F B _ U T I L . C
 * BRL-CAD
 *
 * Copyright (c) 1990-2026 United States Government as represented by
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
/** @file fb_util.c
 *
 * Subroutines to simulate device specific functions for simple
 * device interfaces to use, and backward compatibility routines.
 *
 */
/** @} */

#include "common.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "./include/private.h"
#include "dm.h"


enum { FB_STORE_CMAP_SIZE = 256 };


static void
fb_store_make_linear_cmap(struct fb_cmap *cmap)
{
    for (int index = 0; index < FB_STORE_CMAP_SIZE; ++index) {
	cmap->cmr[index] = index;
	cmap->cmg[index] = index;
	cmap->cmb[index] = index;
    }
}


int
fb_store_size(size_t *pixel_size, size_t *storage_size, int scanline_width, int height)
{
    if (!pixel_size || !storage_size || scanline_width <= 0 || height <= 0)
	return -1;

    *pixel_size = 0;
    *storage_size = 0;

    const size_t row_pixels = (size_t)scanline_width;
    const size_t rows = (size_t)height;
    const size_t cmap_size = sizeof(struct fb_cmap);
    /* Storage is traversed with pointer arithmetic, so keep its size
     * representable as ptrdiff_t as well as size_t. */
    const size_t max_storage_size = (size_t)PTRDIFF_MAX;
    if (row_pixels > (max_storage_size - cmap_size) / rows / sizeof(struct fb_pixel))
	return -1;

    *pixel_size = row_pixels * rows * sizeof(struct fb_pixel);
    *storage_size = *pixel_size + cmap_size;
    return 0;
}


int
fb_store_create(char **storage, size_t *pixel_size, int scanline_width, int height)
{
    size_t storage_size = 0;
    if (!storage || !pixel_size)
	return -1;

    *storage = NULL;
    *pixel_size = 0;
    if (fb_store_size(pixel_size, &storage_size, scanline_width, height) < 0)
	return -1;

    *storage = (char *)calloc(1, storage_size);
    if (!*storage) {
	*pixel_size = 0;
	return -1;
    }

    fb_store_make_linear_cmap((struct fb_cmap *)(*storage + *pixel_size));
    return 0;
}


int
fb_store_allocate(struct fb *ifp, int scanline_width, int height)
{
    size_t pixel_size = 0;
    char *storage = NULL;
    if (fb_store_create(&storage, &pixel_size, scanline_width, height) < 0)
	return -1;

    free(ifp->i->if_mem);
    ifp->i->if_mem = storage;
    ifp->i->u3.p = storage + pixel_size;
    return 0;
}


void
fb_store_clear(struct fb *ifp, int scanline_width, const unsigned char *pixel)
{
    struct fb_pixel background = {0, 0, 0, 0};
    if (pixel) {
	background.red = pixel[RED];
	background.green = pixel[GRN];
	background.blue = pixel[BLU];
    }

    for (int y = 0; y < ifp->i->if_height; ++y) {
	struct fb_pixel *destination = (struct fb_pixel *)&ifp->i->if_mem[
	    y * scanline_width * sizeof(struct fb_pixel)];
	for (int x = 0; x < ifp->i->if_width; ++x)
	    *destination++ = background;
    }
}


ssize_t
fb_store_read(struct fb *ifp, int scanline_width, int x, int y, unsigned char *pixels, size_t count)
{
    if (x < 0 || x >= ifp->i->if_width || y < 0 || y >= ifp->i->if_height)
	return -1;

    ssize_t read_count = 0;
    while (count && y < ifp->i->if_height) {
	const size_t scan_count = count < (size_t)(ifp->i->if_width - x) ?
	    count : (size_t)(ifp->i->if_width - x);
	const struct fb_pixel *source = (const struct fb_pixel *)&ifp->i->if_mem[
	    (y * scanline_width + x) * sizeof(struct fb_pixel)];
	for (size_t pixel = 0; pixel < scan_count; ++pixel) {
	    pixels[RED] = source->red;
	    pixels[GRN] = source->green;
	    pixels[BLU] = source->blue;
	    ++source;
	    pixels += sizeof(RGBpixel);
	}
	read_count += scan_count;
	count -= scan_count;
	x = 0;
	++y;
    }
    return read_count;
}


ssize_t
fb_store_write(struct fb *ifp, int scanline_width, int x, int y, const unsigned char *pixels, size_t count)
{
    if (!count)
	return 0;
    if (x < 0 || x >= ifp->i->if_width || y < 0 || y >= ifp->i->if_height)
	return -1;

    ssize_t write_count = 0;
    while (count && y < ifp->i->if_height) {
	const size_t scan_count = count < (size_t)(ifp->i->if_width - x) ?
	    count : (size_t)(ifp->i->if_width - x);
	struct fb_pixel *destination = (struct fb_pixel *)&ifp->i->if_mem[
	    (y * scanline_width + x) * sizeof(struct fb_pixel)];
	for (size_t pixel = 0; pixel < scan_count; ++pixel) {
	    destination->red = pixels[RED];
	    destination->green = pixels[GRN];
	    destination->blue = pixels[BLU];
	    ++destination;
	    pixels += sizeof(RGBpixel);
	}
	write_count += scan_count;
	count -= scan_count;
	x = 0;
	++y;
    }
    return write_count;
}


int
fb_store_writerect(struct fb *ifp, int scanline_width, int xmin, int ymin, int width, int height, const unsigned char *pixels, int monochrome)
{
    if (width <= 0 || height <= 0)
	return 0;
    if (xmin < 0 || xmin + width > ifp->i->if_width ||
	ymin < 0 || ymin + height > ifp->i->if_height)
	return -1;

    for (int y = ymin; y < ymin + height; ++y) {
	struct fb_pixel *destination = (struct fb_pixel *)&ifp->i->if_mem[
	    (y * scanline_width + xmin) * sizeof(struct fb_pixel)];
	for (int x = 0; x < width; ++x) {
	    if (monochrome) {
		destination->red = destination->green = destination->blue = *pixels++;
	    } else {
		destination->red = pixels[RED];
		destination->green = pixels[GRN];
		destination->blue = pixels[BLU];
		pixels += sizeof(RGBpixel);
	    }
	    ++destination;
	}
    }
    return width * height;
}


int
fb_store_view(struct fb *ifp, int xcenter, int ycenter, int xzoom, int yzoom)
{
    if (xzoom < 1) xzoom = 1;
    if (yzoom < 1) yzoom = 1;
    if (ifp->i->if_xcenter == xcenter && ifp->i->if_ycenter == ycenter &&
	ifp->i->if_xzoom == xzoom && ifp->i->if_yzoom == yzoom)
	return 0;
    if (xcenter < 0 || xcenter >= ifp->i->if_width ||
	ycenter < 0 || ycenter >= ifp->i->if_height ||
	xzoom >= ifp->i->if_width || yzoom >= ifp->i->if_height)
	return -1;

    ifp->i->if_xcenter = xcenter;
    ifp->i->if_ycenter = ycenter;
    ifp->i->if_xzoom = xzoom;
    ifp->i->if_yzoom = yzoom;
    return 1;
}


void
fb_store_clipper(struct fb *ifp, int viewport_width, int viewport_height, int pixel_width, int pixel_height, struct fb_clip *clip)
{
    int span = viewport_width / (2 * ifp->i->if_xzoom);
    clip->xscrmin = ifp->i->if_xcenter - span;
    span = viewport_width / ifp->i->if_xzoom;
    clip->xscrmax = clip->xscrmin + span;
    clip->oleft = (double)clip->xscrmin - 0.25 * span / viewport_width;
    clip->oright = clip->oleft + span;

    span = viewport_height / (2 * ifp->i->if_yzoom);
    clip->yscrmin = ifp->i->if_ycenter - span;
    span = viewport_height / ifp->i->if_yzoom;
    clip->yscrmax = clip->yscrmin + span;
    clip->obottom = (double)clip->yscrmin - 0.25 * span / viewport_height;
    clip->otop = clip->obottom + span;

    clip->xpixmin = clip->xscrmin < 0 ? 0 : clip->xscrmin;
    clip->ypixmin = clip->yscrmin < 0 ? 0 : clip->yscrmin;
    clip->xpixmax = clip->xscrmax >= pixel_width ? pixel_width - 1 : clip->xscrmax;
    clip->ypixmax = clip->yscrmax >= pixel_height ? pixel_height - 1 : clip->yscrmax;
}


void
fb_store_colormap_init(struct fb *ifp)
{
    fb_store_make_linear_cmap((struct fb_cmap *)ifp->i->u3.p);
}


int
fb_store_colormap_read(struct fb *ifp, ColorMap *cmap)
{
    const struct fb_cmap *stored = (const struct fb_cmap *)ifp->i->u3.p;
    for (int index = 0; index < FB_STORE_CMAP_SIZE; ++index) {
	cmap->cm_red[index] = (unsigned short)(stored->cmr[index] << 8);
	cmap->cm_green[index] = (unsigned short)(stored->cmg[index] << 8);
	cmap->cm_blue[index] = (unsigned short)(stored->cmb[index] << 8);
    }
    return 0;
}


int
fb_store_colormap_is_linear(const struct fb *ifp)
{
    const struct fb_cmap *cmap = (const struct fb_cmap *)ifp->i->u3.p;
    for (int index = 0; index < FB_STORE_CMAP_SIZE; ++index) {
	if (cmap->cmr[index] != index || cmap->cmg[index] != index ||
	    cmap->cmb[index] != index)
	    return 0;
    }
    return 1;
}


int
fb_store_colormap_write(struct fb *ifp, const ColorMap *cmap, short *nonlinear)
{
    const int previous = *nonlinear;
    if (!cmap) {
	fb_store_colormap_init(ifp);
    } else {
	struct fb_cmap *stored = (struct fb_cmap *)ifp->i->u3.p;
	for (int index = 0; index < FB_STORE_CMAP_SIZE; ++index) {
	    stored->cmr[index] = cmap->cm_red[index] >> 8;
	    stored->cmg[index] = cmap->cm_green[index] >> 8;
	    stored->cmb[index] = cmap->cm_blue[index] >> 8;
	}
    }
    *nonlinear = !fb_store_colormap_is_linear(ifp);
    return previous || *nonlinear;
}


int
fb_store_refresh_rect(int *x, int *y, int *width, int *height)
{
    long long first_x = *x;
    long long first_y = *y;
    long long normalized_width = *width;
    long long normalized_height = *height;

    if (normalized_width < 0) {
	normalized_width = -normalized_width;
	first_x -= normalized_width;
    }
    if (normalized_height < 0) {
	normalized_height = -normalized_height;
	first_y -= normalized_height;
    }
    if (first_x < INT_MIN || first_x > INT_MAX ||
	first_y < INT_MIN || first_y > INT_MAX ||
	normalized_width > INT_MAX || normalized_height > INT_MAX)
	return -1;

    *x = (int)first_x;
    *y = (int)first_y;
    *width = (int)normalized_width;
    *height = (int)normalized_height;
    return 0;
}


int
fb_store_scanline_count(const struct fb *ifp, int x, size_t count)
{
    if (!count)
	return 0;
    if (ifp->i->if_width <= 0 || x < 0 || x >= ifp->i->if_width)
	return -1;
    const size_t first_scanline = (size_t)(ifp->i->if_width - x);
    if (count <= first_scanline)
	return 1;
    const size_t remaining = count - first_scanline;
    return 1 + (int)((remaining + (size_t)ifp->i->if_width - 1) /
	(size_t)ifp->i->if_width);
}


/*
 * A routine to simulate the effect of fb_view() by simply
 * storing this information into the fb structure.
 */
int
fb_sim_view(struct fb *ifp, int xcenter, int ycenter, int xzoom, int yzoom)
{
    FB_CK_FB(ifp->i);

    ifp->i->if_xcenter = xcenter;
    ifp->i->if_ycenter = ycenter;
    ifp->i->if_xzoom = xzoom;
    ifp->i->if_yzoom = yzoom;

    return 0;
}


/*
 * A routine to simulate the effect of fb_getview() by simply
 * reading this information from the fb structure.
 */
int
fb_sim_getview(struct fb *ifp, int *xcenter, int *ycenter, int *xzoom, int *yzoom)
{
    FB_CK_FB(ifp->i);

    *xcenter = ifp->i->if_xcenter;
    *ycenter = ifp->i->if_ycenter;
    *xzoom = ifp->i->if_xzoom;
    *yzoom = ifp->i->if_yzoom;

    return 0;
}


/*
 * A routine to simulate the effect of fb_cursor() by simply
 * storing this information into the fb structure.
 */
int
fb_sim_cursor(struct fb *ifp, int mode, int x, int y)
{
    FB_CK_FB(ifp->i);

    ifp->i->if_cursmode = mode;
    ifp->i->if_xcurs = x;
    ifp->i->if_ycurs = y;

    return 0;
}


/*
 * A routine to simulate the effect of fb_getcursor() by simply
 * reading this information from the fb structure.
 */
int
fb_sim_getcursor(struct fb *ifp, int *mode, int *x, int *y)
{
    FB_CK_FB(ifp->i);

    *mode = ifp->i->if_cursmode;
    *x = ifp->i->if_xcurs;
    *y = ifp->i->if_ycurs;

    return 0;
}


/* Backward Compatibility Routines */

int
fb_reset(struct fb *ifp)
{
    if (ifp) {
	FB_CK_FB(ifp->i);
    }

    return 0;
}


int
fb_viewport(struct fb *ifp, int UNUSED(left), int UNUSED(top), int UNUSED(right), int UNUSED(bottom))
{
    if (ifp) {
	FB_CK_FB(ifp->i);
    }

    return 0;
}


int
fb_window(struct fb *ifp, int x, int y)
{
    int xcenter, ycenter;
    int xzoom, yzoom;

    if (ifp) {
      FB_CK_FB(ifp->i);
      fb_getview(ifp, &xcenter, &ycenter, &xzoom, &yzoom);
      xcenter = x;
      ycenter = y;
      return fb_view(ifp, xcenter, ycenter, xzoom, yzoom);
    } else {
      return 0;
    }
}


int
fb_zoom(struct fb *ifp, int x, int y)
{
    int xcenter, ycenter;
    int xzoom, yzoom;

    if (ifp) {
      FB_CK_FB(ifp->i);

      fb_getview(ifp, &xcenter, &ycenter, &xzoom, &yzoom);
      xzoom = x;
      yzoom = y;
      return fb_view(ifp, xcenter, ycenter, xzoom, yzoom);
    } else {
      return 0;
    }
}


int
fb_scursor(struct fb *ifp, int UNUSED(mode), int UNUSED(x), int UNUSED(y))
{
    if (ifp) {
	FB_CK_FB(ifp->i);
    }

    /* We could actually implement this but it
     * is probably of no value.
     */
    return 0;
}


/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
