/*                 F R A M E B U F F E R _ C O N T R A C T . H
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
#ifndef LIBDM_TESTS_FRAMEBUFFER_CONTRACT_H
#define LIBDM_TESTS_FRAMEBUFFER_CONTRACT_H

#include <climits>
#include <cstdio>
#include <cstring>
#include <vector>

#include "bu/exit.h"
#include "dm.h"
#include "icv.h"

enum {
    FRAMEBUFFER_MARKER_RED = 19,
    FRAMEBUFFER_MARKER_GREEN = 23,
    FRAMEBUFFER_MARKER_BLUE = 29,
    FRAMEBUFFER_RESIZE_DELTA = 8
};

static void
framebuffer_contract_check(bool success, const char *message)
{
    if (!success)
	bu_exit(1, "%s\n", message);
}

static void
exercise_framebuffer_contract(struct fb *fbp, int width, int height)
{
    framebuffer_contract_check(fbp != NULL, "Framebuffer unavailable");
    framebuffer_contract_check(fb_getwidth(fbp) == width && fb_getheight(fbp) == height,
	"Framebuffer dimensions do not match the display");

    unsigned char background[3] = {3, 5, 7};
    framebuffer_contract_check(fb_clear(fbp, background) == BRLCAD_OK,
	"Framebuffer clear failed");
    unsigned char pixel[3] = {0, 0, 0};
    framebuffer_contract_check(fb_read(fbp, 0, 0, pixel, 1) == 1 &&
	!memcmp(pixel, background, sizeof(pixel)),
	"Framebuffer clear did not update storage");

    ColorMap colormap = {};
    fb_make_linear_cmap(&colormap);
    colormap.cm_red[background[RED]] = 0x7f00;
    framebuffer_contract_check(fb_wmap(fbp, &colormap) == BRLCAD_OK,
	"Framebuffer colormap write failed");
    ColorMap colormap_readback = {};
    framebuffer_contract_check(fb_rmap(fbp, &colormap_readback) == BRLCAD_OK &&
	colormap_readback.cm_red[background[RED]] == 0x7f00,
	"Framebuffer colormap round trip failed");
    framebuffer_contract_check(fb_wmap(fbp, COLORMAP_NULL) == BRLCAD_OK,
	"Framebuffer colormap reset failed");

    const unsigned char row[] = {
	10, 20, 30, 40, 50, 60, 70, 80, 90,
	100, 110, 120, 130, 140, 150
    };
    const int row_x = width - 4;
    const int row_y = height - 1;
    framebuffer_contract_check(fb_write(fbp, row_x, row_y, row, 5) == 4,
	"Framebuffer scanline clipping failed");
    unsigned char row_readback[12] = {};
    framebuffer_contract_check(fb_read(fbp, row_x, row_y, row_readback, 4) == 4 &&
	!memcmp(row, row_readback, sizeof(row_readback)),
	"Framebuffer scanline readback failed");

    const unsigned char rectangle[] = {
	255, 0, 0, 0, 255, 0,
	0, 0, 255, 255, 255, 0
    };
    const int rectangle_x = width / 2 - 2;
    const int rectangle_y = height / 2 - 2;
    unsigned char rectangle_readback[sizeof(rectangle)] = {};
    framebuffer_contract_check(fb_writerect(fbp, rectangle_x, rectangle_y, 2, 2, rectangle) == 4 &&
	fb_readrect(fbp, rectangle_x, rectangle_y, 2, 2, rectangle_readback) == 4 &&
	!memcmp(rectangle, rectangle_readback, sizeof(rectangle)),
	"Framebuffer RGB rectangle round trip failed");

    const unsigned char gray[] = {17, 61, 129, 241};
    unsigned char gray_readback[sizeof(gray)] = {};
    framebuffer_contract_check(fb_bwwriterect(fbp, rectangle_x + 4, rectangle_y, 2, 2, gray) == 4 &&
	fb_bwreadrect(fbp, rectangle_x + 4, rectangle_y, 2, 2, gray_readback) == 4 &&
	!memcmp(gray, gray_readback, sizeof(gray)),
	"Framebuffer monochrome rectangle round trip failed");

    const int view_x = width / 2 - 1;
    const int view_y = height / 2 + 1;
    framebuffer_contract_check(fb_view(fbp, view_x, view_y, 2, 3) == BRLCAD_OK,
	"Framebuffer view update failed");
    int xcenter = 0;
    int ycenter = 0;
    int xzoom = 0;
    int yzoom = 0;
    framebuffer_contract_check(fb_getview(fbp, &xcenter, &ycenter, &xzoom, &yzoom) == BRLCAD_OK &&
	xcenter == view_x && ycenter == view_y && xzoom == 2 && yzoom == 3,
	"Framebuffer view state was not retained");
    framebuffer_contract_check(fb_view(fbp, width / 2, height / 2, 1, 1) == BRLCAD_OK,
	"Framebuffer view reset failed");
    framebuffer_contract_check(fb_refresh(fbp, width, height, -width, -height) == BRLCAD_OK,
	"Framebuffer refresh normalization failed");
}

static void
framebuffer_contract_prepare_resize(struct fb *fbp)
{
    unsigned char marker[3] = {
	FRAMEBUFFER_MARKER_RED,
	FRAMEBUFFER_MARKER_GREEN,
	FRAMEBUFFER_MARKER_BLUE
    };
    framebuffer_contract_check(fb_clear(fbp, marker) == BRLCAD_OK,
	"Framebuffer resize setup clear failed");
    ColorMap colormap = {};
    fb_make_linear_cmap(&colormap);
    colormap.cm_blue[marker[BLU]] = 0x7f00;
    framebuffer_contract_check(fb_wmap(fbp, &colormap) == BRLCAD_OK,
	"Framebuffer resize setup colormap failed");
}

static void
framebuffer_contract_check_failed_resize(struct fb *fbp, int width, int height)
{
    framebuffer_contract_prepare_resize(fbp);
    const int view_x = width / 2 - 1;
    const int view_y = height / 2 + 1;
    framebuffer_contract_check(fb_view(fbp, view_x, view_y, 2, 3) == BRLCAD_OK,
	"Framebuffer failed-resize view setup failed");
    framebuffer_contract_check(fb_configure_window(fbp, INT_MAX, INT_MAX) < 0,
	"Oversized framebuffer resize was accepted");
    framebuffer_contract_check(fb_getwidth(fbp) == width && fb_getheight(fbp) == height,
	"Failed framebuffer resize changed dimensions");

    const unsigned char marker[3] = {
	FRAMEBUFFER_MARKER_RED,
	FRAMEBUFFER_MARKER_GREEN,
	FRAMEBUFFER_MARKER_BLUE
    };
    unsigned char pixel[3] = {0, 0, 0};
    framebuffer_contract_check(fb_read(fbp, 0, 0, pixel, 1) == 1 &&
	!memcmp(pixel, marker, sizeof(pixel)),
	"Failed framebuffer resize changed storage");

    ColorMap colormap = {};
    framebuffer_contract_check(fb_rmap(fbp, &colormap) == BRLCAD_OK &&
	colormap.cm_blue[FRAMEBUFFER_MARKER_BLUE] == 0x7f00,
	"Failed framebuffer resize changed the colormap");
    int xcenter = 0;
    int ycenter = 0;
    int xzoom = 0;
    int yzoom = 0;
    framebuffer_contract_check(fb_getview(fbp, &xcenter, &ycenter, &xzoom, &yzoom) == BRLCAD_OK &&
	xcenter == view_x && ycenter == view_y && xzoom == 2 && yzoom == 3,
	"Failed framebuffer resize changed the view");

    framebuffer_contract_check(fb_wmap(fbp, COLORMAP_NULL) == BRLCAD_OK &&
	fb_view(fbp, width / 2, height / 2, 1, 1) == BRLCAD_OK,
	"Framebuffer failed-resize state reset failed");
}

static void
framebuffer_contract_check_resize(struct fb *fbp, int width, int height)
{
    framebuffer_contract_check(fb_configure_window(fbp, width, height) == BRLCAD_OK,
	"Framebuffer lifecycle resize failed");
    framebuffer_contract_check(fb_getwidth(fbp) == width && fb_getheight(fbp) == height,
	"Framebuffer lifecycle dimensions were not updated");

    const unsigned char black[3] = {0, 0, 0};
    unsigned char pixel[3] = {1, 1, 1};
    framebuffer_contract_check(fb_read(fbp, 0, 0, pixel, 1) == 1 &&
	!memcmp(pixel, black, sizeof(pixel)),
	"Framebuffer storage was not reset after resize");

    ColorMap colormap = {};
    framebuffer_contract_check(fb_rmap(fbp, &colormap) == BRLCAD_OK &&
	fb_is_linear_cmap(&colormap),
	"Framebuffer colormap was not reset after resize");

    int xcenter = 0;
    int ycenter = 0;
    int xzoom = 0;
    int yzoom = 0;
    framebuffer_contract_check(fb_getview(fbp, &xcenter, &ycenter, &xzoom, &yzoom) == BRLCAD_OK &&
	xcenter == width / 2 && ycenter == height / 2 && xzoom == 1 && yzoom == 1,
	"Framebuffer view was not reset after resize");
}

static void
exercise_framebuffer_resize_contract(struct fb *fbp, int width, int height)
{
    framebuffer_contract_check(width > 16 && height > 16,
	"Framebuffer lifecycle dimensions are too small");
    framebuffer_contract_check_failed_resize(fbp, width, height);
    const int widths[] = {
	width - FRAMEBUFFER_RESIZE_DELTA,
	width + FRAMEBUFFER_RESIZE_DELTA,
	width
    };
    const int heights[] = {
	height - FRAMEBUFFER_RESIZE_DELTA,
	height + FRAMEBUFFER_RESIZE_DELTA,
	height
    };
    for (size_t i = 0; i < sizeof(widths) / sizeof(widths[0]); ++i) {
	framebuffer_contract_prepare_resize(fbp);
	framebuffer_contract_check_resize(fbp, widths[i], heights[i]);
    }
}

static void
exercise_screenshot_contract(struct dm *dmp)
{
    FILE *output = tmpfile();
    framebuffer_contract_check(output != NULL,
	"Screenshot stream creation failed");
    framebuffer_contract_check(dm_write_image(NULL, output, dmp) == BRLCAD_OK,
	"Screenshot encoding failed");
    framebuffer_contract_check(fseek(output, 0, SEEK_END) == 0,
	"Screenshot sizing failed");
    const long encoded_size = ftell(output);
    framebuffer_contract_check(encoded_size > 0 && fseek(output, 0, SEEK_SET) == 0,
	"Screenshot output was empty");
    std::vector<unsigned char> encoded((size_t)encoded_size);
    framebuffer_contract_check(fread(encoded.data(), 1, encoded.size(), output) == encoded.size(),
	"Screenshot output was truncated");
    fclose(output);

    icv_image_t *decoded = icv_read_mem(encoded.data(), encoded.size(),
	BU_MIME_IMAGE_PNG, 0, 0);
    framebuffer_contract_check(decoded != NULL, "Screenshot PNG decode failed");
    framebuffer_contract_check(decoded->width == (size_t)dm_get_pixel_width(dmp) &&
	decoded->height == (size_t)dm_get_pixel_height(dmp) && decoded->channels == 3,
	"Screenshot dimensions or channels were incorrect");
    bool found_black = false;
    bool found_green = false;
    const size_t pixel_count = decoded->width * decoded->height;
    for (size_t i = 0; i < pixel_count; ++i) {
	const double *pixel = &decoded->data[i * decoded->channels];
	found_black = found_black || (ZERO(pixel[RED]) && ZERO(pixel[GRN]) && ZERO(pixel[BLU]));
	found_green = found_green || (ZERO(pixel[RED]) && EQUAL(pixel[GRN], 1.0) && ZERO(pixel[BLU]));
    }
    icv_destroy(decoded);
    framebuffer_contract_check(found_black && found_green,
	"Screenshot did not preserve representative pixels");
}

#endif

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
