/*                       F B _ S T O R E . C P P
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
/** @file fb_store.cpp
 * Exercise private framebuffer storage helpers without a display backend.
 */
#include "common.h"

#include <climits>
#include <cstdlib>
#include <cstring>

#include "bu/app.h"
#include "bu/exit.h"
#include "../include/private.h"

static void
check(bool success, const char *message)
{
    if (!success)
	bu_exit(1, "%s\n", message);
}

int
main(int UNUSED(argc), char **argv)
{
    bu_setprogname(argv[0]);

    const int width = 3;
    const int height = 2;
    const int stride = 5;
    struct fb_impl impl = {};
    struct fb framebuffer = {&impl};
    struct fb_pixel storage[stride * height];
    memset(storage, 0xa5, sizeof(storage));
    impl.if_width = width;
    impl.if_height = height;
    impl.if_xzoom = 1;
    impl.if_yzoom = 1;
    impl.if_mem = (char *)storage;

    const unsigned char background[] = {3, 5, 7};
    fb_store_clear(&framebuffer, stride, background);
    for (int y = 0; y < height; ++y) {
	for (int x = 0; x < width; ++x) {
	    const struct fb_pixel *pixel = &storage[y * stride + x];
	    check(pixel->red == background[RED] && pixel->green == background[GRN] &&
		pixel->blue == background[BLU] && pixel->alpha == 0,
		"Clear did not initialize visible storage");
	}
	for (int x = width; x < stride; ++x)
	    check(storage[y * stride + x].red == 0xa5,
		"Clear overwrote scanline padding");
    }

    const unsigned char pixels[] = {
	10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, 120, 130, 140, 150
    };
    check(fb_store_write(&framebuffer, stride, 2, 0, pixels, 5) == 4,
	"Write did not truncate at the framebuffer boundary");
    unsigned char readback[sizeof(pixels)] = {};
    check(fb_store_read(&framebuffer, stride, 2, 0, readback, 5) == 4 &&
	!memcmp(readback, pixels, 4 * sizeof(RGBpixel)),
	"Padded scanline round trip failed");
    check(fb_store_read(&framebuffer, stride, -1, 0, readback, 1) == -1 &&
	fb_store_write(&framebuffer, stride, width, 0, pixels, 1) == -1 &&
	fb_store_writerect(&framebuffer, stride, width - 1, 0, 2, 1, pixels, 0) == -1,
	"Invalid storage coordinates were accepted");
    check(fb_store_scanline_count(&framebuffer, 2, 0) == 0 &&
	fb_store_scanline_count(&framebuffer, 2, 1) == 1 &&
	fb_store_scanline_count(&framebuffer, 2, 4) == 2 &&
	fb_store_scanline_count(&framebuffer, width, 1) == -1,
	"Write scanline count was incorrect");

    struct fb_impl allocated_impl = {};
    struct fb allocated_framebuffer = {&allocated_impl};
    allocated_impl.if_width = width;
    allocated_impl.if_height = height;
    check(fb_store_allocate(&allocated_framebuffer, stride, height) == 0 &&
	allocated_impl.if_mem && allocated_impl.u3.p &&
	fb_store_colormap_is_linear(&allocated_framebuffer),
	"Framebuffer storage allocation failed");
    allocated_impl.if_mem[0] = 1;
    check(fb_store_allocate(&allocated_framebuffer, width, height) == 0 &&
	allocated_impl.if_mem[0] == 0 && fb_store_colormap_is_linear(&allocated_framebuffer),
	"Framebuffer storage replacement failed");
    char *preserved_storage = allocated_impl.if_mem;
    void *preserved_colormap = allocated_impl.u3.p;
    allocated_impl.if_mem[0] = 1;
    check(fb_store_allocate(&allocated_framebuffer, INT_MAX, INT_MAX) == -1 &&
	allocated_impl.if_mem == preserved_storage && allocated_impl.u3.p == preserved_colormap &&
	allocated_impl.if_mem[0] == 1 && fb_store_colormap_is_linear(&allocated_framebuffer),
	"Framebuffer allocation failure did not preserve storage");
    check(fb_store_allocate(&allocated_framebuffer, 0, height) == -1 &&
	allocated_impl.if_mem == preserved_storage && allocated_impl.u3.p == preserved_colormap,
	"Invalid framebuffer dimensions changed storage");
    free(allocated_impl.if_mem);

    const unsigned char rectangle[] = {
	1, 2, 3, 4, 5, 6,
	7, 8, 9, 10, 11, 12
    };
    check(fb_store_writerect(&framebuffer, stride, 0, 0, 2, 2, rectangle, 0) == 4 &&
	storage[0].red == 1 && storage[1].blue == 6 &&
	storage[stride].green == 8 && storage[stride + 1].blue == 12,
	"RGB rectangle write failed");
    const unsigned char grayscale[] = {13, 17};
    check(fb_store_writerect(&framebuffer, stride, 2, 0, 1, 2, grayscale, 1) == 2 &&
	storage[2].red == 13 && storage[2].green == 13 && storage[2].blue == 13 &&
	storage[stride + 2].red == 17 && storage[stride + 2].green == 17 &&
	storage[stride + 2].blue == 17,
	"Monochrome rectangle write failed");

    check(fb_store_view(&framebuffer, 1, 1, 1, 1) == 1 &&
	fb_store_view(&framebuffer, 1, 1, 1, 1) == 0 &&
	fb_store_view(&framebuffer, width, 1, 1, 1) == -1,
	"View state validation failed");
    impl.if_xcenter = 0;
    impl.if_ycenter = 0;
    struct fb_clip clip = {};
    fb_store_clipper(&framebuffer, width, height, width, height, &clip);
    check(clip.xpixmin == 0 && clip.ypixmin == 0 &&
	clip.xpixmax == 2 && clip.ypixmax == 1,
	"Clip bounds were not constrained to storage");

    struct fb_cmap stored_cmap = {};
    impl.u3.p = (char *)&stored_cmap;
    fb_store_colormap_init(&framebuffer);
    check(fb_store_colormap_is_linear(&framebuffer),
	"Linear colormap initialization failed");
    ColorMap cmap = {};
    fb_make_linear_cmap(&cmap);
    cmap.cm_red[7] = 0x1234;
    short nonlinear = 0;
    check(fb_store_colormap_write(&framebuffer, &cmap, &nonlinear) == 1 && nonlinear == 1,
	"Nonlinear colormap was not detected");
    ColorMap cmap_readback = {};
    check(fb_store_colormap_read(&framebuffer, &cmap_readback) == 0 &&
	cmap_readback.cm_red[7] == 0x1200,
	"Colormap round trip failed");
    check(fb_store_colormap_write(&framebuffer, NULL, &nonlinear) == 1 && nonlinear == 0 &&
	fb_store_colormap_write(&framebuffer, NULL, &nonlinear) == 0,
	"Linear colormap reset repaint state was incorrect");

    int x = 10;
    int y = 20;
    int rect_width = -4;
    int rect_height = -6;
    check(fb_store_refresh_rect(&x, &y, &rect_width, &rect_height) == 0 &&
	x == 6 && y == 14 && rect_width == 4 && rect_height == 6,
	"Negative refresh extents were not normalized");
    rect_width = INT_MIN;
    check(fb_store_refresh_rect(&x, &y, &rect_width, &rect_height) == -1,
	"Unrepresentable refresh extent was accepted");

    return 0;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8 cino=N-s
