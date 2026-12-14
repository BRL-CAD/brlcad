/*                    I C V _ A N I M _ T E S T . C P P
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

#include "common.h"

#include <cstdio>

#include "bu/app.h"
#include "bu/file.h"
#include "icv.h"

static const double LOSSY_SSIM_THRESHOLD = 0.95;

static icv_image_t *
solid(double red, double green, double blue)
{
    icv_image_t *img = icv_create(4, 3, ICV_COLOR_SPACE_RGB);
    if (!img) return NULL;
    for (size_t i = 0; i < img->width * img->height; ++i) {
	img->data[i * 3] = red;
	img->data[i * 3 + 1] = green;
	img->data[i * 3 + 2] = blue;
    }
    return img;
}

static bool
check_animation(const char *path, size_t frames)
{
    icv_anim_t *anim = icv_anim_read(path);
    if (!anim) {
	std::fprintf(stderr, "failed to read %s\n", path);
	return false;
    }
    const bool valid = icv_anim_num_frames(anim) == frames;
    icv_anim_destroy(anim);
    return valid;
}

static bool
compare_animations(const icv_anim_t *first, const icv_anim_t *second,
    double minimum_ssim, bool rgb_only)
{
    if (!first || !second ||
	    icv_anim_num_frames(first) != icv_anim_num_frames(second))
	return false;
    for (size_t frame_index = 0; frame_index < icv_anim_num_frames(first);
	    ++frame_index) {
	icv_image_t *first_frame = icv_anim_get_frame(first, frame_index);
	icv_image_t *second_frame = icv_anim_get_frame(second, frame_index);
	if (!first_frame || !second_frame ||
		first_frame->width != second_frame->width ||
		first_frame->height != second_frame->height) {
	    icv_destroy(first_frame);
	    icv_destroy(second_frame);
	    return false;
	}
	if (rgb_only || first_frame->channels != second_frame->channels) {
	    icv_image_t *first_rgb = icv_create(first_frame->width,
		first_frame->height, ICV_COLOR_SPACE_RGB);
	    icv_image_t *second_rgb = icv_create(second_frame->width,
		second_frame->height, ICV_COLOR_SPACE_RGB);
	    if (!first_rgb || !second_rgb || first_frame->channels < 3 ||
		    second_frame->channels < 3) {
		icv_destroy(first_rgb);
		icv_destroy(second_rgb);
		icv_destroy(first_frame);
		icv_destroy(second_frame);
		return false;
	    }
	    const size_t pixels = first_frame->width * first_frame->height;
	    for (size_t pixel = 0; pixel < pixels; ++pixel) {
		for (size_t channel = 0; channel < 3; ++channel) {
		    first_rgb->data[pixel * 3 + channel] =
			first_frame->data[pixel * first_frame->channels + channel];
		    second_rgb->data[pixel * 3 + channel] =
			second_frame->data[pixel * second_frame->channels + channel];
		}
	    }
	    icv_destroy(first_frame);
	    icv_destroy(second_frame);
	    first_frame = first_rgb;
	    second_frame = second_rgb;
	}
	int matching = 0;
	int off_by_1 = 0;
	int off_by_many = 0;
	const int different = icv_diff(&matching, &off_by_1, &off_by_many,
	    first_frame, second_frame);
	if (different && minimum_ssim >= 1.0) {
	    std::fprintf(stderr, "animation frame %zu differs: %d matching, "
		"%d off by 1, %d off by many\n", frame_index, matching,
		off_by_1, off_by_many);
	    icv_destroy(first_frame);
	    icv_destroy(second_frame);
	    return false;
	}
	if (different && off_by_many) {
	    const double score = icv_adiff(first_frame, second_frame,
		ICV_DIFF_SSIM);
	    if (score < minimum_ssim) {
		std::fprintf(stderr, "animation frame %zu SSIM %.9f is below %.9f\n",
		    frame_index, score, minimum_ssim);
		icv_destroy(first_frame);
		icv_destroy(second_frame);
		return false;
	    }
	}
	icv_destroy(first_frame);
	icv_destroy(second_frame);
    }
    return true;
}

static bool
test_gears_round_trip(const char *source)
{
    const char *apng_path = "icv_gears.apng";
    const char *gif_path = "icv_gears_roundtrip.gif";
    const char *mjpg_path = "icv_gears.avi";
    icv_anim_t *original = icv_anim_read(source);
    if (!original || icv_anim_num_frames(original) != 23) {
	std::fprintf(stderr, "gears GIF did not decode as 23 frames\n");
	icv_anim_destroy(original);
	return false;
    }
    icv_image_t *first_frame = icv_anim_get_frame(original, 0);
    bool valid = first_frame && first_frame->width == 172 &&
	first_frame->height == 120;
    icv_destroy(first_frame);

    valid = valid && icv_anim_set_format(original, ICV_ANIM_APNG) == 0 &&
	icv_anim_write(original, apng_path) == 0;
    icv_anim_t *apng = valid ? icv_anim_read(apng_path) : NULL;
    valid = valid && compare_animations(original, apng, 1.0, false);
    valid = valid && icv_anim_set_format(apng, ICV_ANIM_GIF) == 0 &&
	icv_anim_write(apng, gif_path) == 0;
    icv_anim_t *gif = valid ? icv_anim_read(gif_path) : NULL;
    valid = valid && compare_animations(original, gif,
	LOSSY_SSIM_THRESHOLD, false);
    valid = valid && icv_anim_set_format(apng, ICV_ANIM_MJPG) == 0 &&
	icv_anim_write(apng, mjpg_path) == 0;
    icv_anim_t *mjpg = valid ? icv_anim_read(mjpg_path) : NULL;
    valid = valid && compare_animations(original, mjpg,
	LOSSY_SSIM_THRESHOLD, true);

    icv_anim_destroy(mjpg);
    icv_anim_destroy(gif);
    icv_anim_destroy(apng);
    icv_anim_destroy(original);
    bu_file_delete(apng_path);
    bu_file_delete(gif_path);
    bu_file_delete(mjpg_path);
    return valid;
}

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    bool valid = icv_anim_format_from_path("result.png") == ICV_ANIM_APNG &&
	icv_anim_format_from_path("result.APNG") == ICV_ANIM_APNG &&
	icv_anim_format_from_path("result.avi") == ICV_ANIM_MJPG &&
	icv_anim_format_from_path("result.MJPG") == ICV_ANIM_MJPG &&
	icv_anim_format_from_path("result.GIF") == ICV_ANIM_GIF &&
	icv_anim_format_from_path("result.png.tmp") == ICV_ANIM_UNKNOWN &&
	icv_anim_format_from_path("result") == ICV_ANIM_UNKNOWN &&
	icv_anim_format_from_path(NULL) == ICV_ANIM_UNKNOWN;
    const char *apng = "icv_anim.apng";
    const char *gif = "icv_anim.gif";
    const char *mjpg = "icv_anim.avi";
    const char *back = "icv_anim_back.apng";
    icv_image_t *red = solid(1.0, 0.0, 0.0);
    icv_image_t *blue = solid(0.0, 0.0, 1.0);
    if (!red || !blue) return 1;

    icv_anim_t *anim = icv_anim_create(ICV_ANIM_APNG, 4, 3, 10);
    valid = valid && anim && icv_anim_add_frame(anim, red) == 0 &&
	icv_anim_add_frame(anim, blue) == 0 &&
	icv_anim_set_frame_delay(anim, 0, 50000) == 0 &&
	icv_anim_set_frame_delay(anim, 1, 120000) == 0 &&
	icv_anim_write(anim, apng) == 0;
    icv_anim_destroy(anim);
    icv_destroy(red);
    icv_destroy(blue);

    anim = icv_anim_read(apng);
    valid = valid && anim && icv_anim_set_format(anim, ICV_ANIM_GIF) == 0 &&
	icv_anim_write(anim, gif) == 0;
    icv_anim_destroy(anim);
    anim = icv_anim_read(gif);
    valid = valid && anim && icv_anim_num_frames(anim) == 2 &&
	icv_anim_set_format(anim, ICV_ANIM_MJPG) == 0 &&
	icv_anim_write(anim, mjpg) == 0;
    icv_anim_destroy(anim);
    anim = icv_anim_read(mjpg);
    valid = valid && anim && icv_anim_num_frames(anim) == 2 &&
	icv_anim_set_format(anim, ICV_ANIM_APNG) == 0 &&
	icv_anim_write(anim, back) == 0;
    icv_anim_destroy(anim);

    valid = valid && check_animation(apng, 2) && check_animation(gif, 2) &&
	check_animation(mjpg, 2) && check_animation(back, 2);
    if (argc > 1)
	valid = valid && test_gears_round_trip(argv[1]);
    bu_file_delete(apng);
    bu_file_delete(gif);
    bu_file_delete(mjpg);
    bu_file_delete(back);
    return valid ? 0 : 1;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
