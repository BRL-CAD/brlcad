/*                         A N I M . C P P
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

#include <vector>
#include <string>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <fstream>
#include <memory>
#include <limits>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <climits>
#include <utility>

#include "bu/log.h"
#include "bu/malloc.h"
#include "bu/file.h"
#include "bu/path.h"
#include "bu/str.h"
#include "bu/process.h"
#include "bu/app.h"
#include "bu/vls.h"

#include "icv_private.h"
#include "icv/anim.h"
#define APNGMINI_IMPLEMENTATION
#include "apngmini.hpp"
#include "gif_load.h"
#define MSF_GIF_IMPL
#include "msf_gif.h"

#define ICV_GIF_QUALITY 16
#define ICV_GIF_HEADER_SIZE 32
#define ICV_GIF_APP_EXTENSION_OFFSET 13

struct icv_anim_frame {
    icv_image_t *img;
    uint32_t delay_usec;
};

struct icv_anim {
    icv_anim_format_t format;
    uint32_t width;
    uint32_t height;
    int fps;
    uint32_t plays;
    std::vector<icv_anim_frame> frames;
};

struct icv_anim_writer {
    std::ofstream output;
    std::unique_ptr<apngmini::Writer> writer;
    uint32_t canvas_width = 0;
    uint32_t canvas_height = 0;
    uint32_t expected_frames = 0;
    uint32_t written_frames = 0;
    uint32_t default_delay_usec = 100000;
    bool failed = false;
};

struct icv_gif_frame {
    std::vector<unsigned char> rgba;
    uint32_t delay_usec = 0;
};

struct icv_gif_data {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t plays = 1;
    bool failed = false;
    std::vector<unsigned char> canvas;
    std::vector<unsigned char> previous;
    unsigned char background[4] = {0, 0, 0, 0};
    std::vector<icv_gif_frame> frames;
};


extern "C" {

    icv_anim_t *
    icv_anim_create(icv_anim_format_t format, uint32_t width, uint32_t height, int fps)
    {
	icv_anim_t *anim = new icv_anim;
	anim->format = format;
	anim->width = width;
	anim->height = height;
	anim->fps = (fps > 0) ? fps : 10;
	anim->plays = 0;
	return anim;
    }

    int
    icv_anim_destroy(icv_anim_t *anim)
    {
	if (!anim) return 0;
	for (size_t i = 0; i < anim->frames.size(); ++i) {
	    if (anim->frames[i].img) {
		icv_destroy(anim->frames[i].img);
	    }
	}
	delete anim;
	return 0;
    }

    size_t
    icv_anim_num_frames(const icv_anim_t *anim)
    {
	if (!anim) return 0;
	return anim->frames.size();
    }

    int
    icv_anim_set_fps(icv_anim_t *anim, int fps)
    {
	if (!anim || fps <= 0) return -1;
	anim->fps = (fps > 0) ? fps : 10;
	uint32_t delay_usec = 1000000u / (uint32_t)anim->fps;
	if (delay_usec == 0) delay_usec = 1;
	for (size_t i = 0; i < anim->frames.size(); ++i) {
	    anim->frames[i].delay_usec = delay_usec;
	}
	return 0;
    }

    int
    icv_anim_set_format(icv_anim_t *anim, icv_anim_format_t format)
    {
	if (!anim || (format != ICV_ANIM_APNG && format != ICV_ANIM_MJPG &&
		format != ICV_ANIM_GIF))
	    return -1;
	anim->format = format;
	return 0;
    }

    int
    icv_anim_set_plays(icv_anim_t *anim, uint32_t plays)
    {
	if (!anim) return -1;
	anim->plays = plays;
	return 0;
    }

    int
    icv_anim_set_frame_delay(icv_anim_t *anim, size_t index, uint32_t delay_usec)
    {
	if (!anim || index >= anim->frames.size()) return -1;
	anim->frames[index].delay_usec = delay_usec;
	return 0;
    }

}

    static unsigned char
    icv_byte(double value)
    {
	if (value <= 0.0) return 0;
	if (value >= 1.0) return 255;
	return static_cast<unsigned char>(value * 255.0 + 0.5);
    }

    static std::vector<unsigned char>
    icv_to_rgba(const icv_image_t *img, uint32_t width, uint32_t height)
    {
	std::vector<unsigned char> rgba(static_cast<size_t>(width) * height * 4, 0);
	const size_t copy_width = std::min<size_t>(width, img->width);
	const size_t copy_height = std::min<size_t>(height, img->height);
	for (size_t y = 0; y < copy_height; ++y) {
	    const size_t source_y = img->height - 1 - y;
	    for (size_t x = 0; x < copy_width; ++x) {
		const size_t source = (source_y * img->width + x) * img->channels;
		const size_t target = (y * width + x) * 4;
		if (img->color_space == ICV_COLOR_SPACE_GRAY) {
		    rgba[target] = rgba[target + 1] = rgba[target + 2] =
			icv_byte(img->data[source]);
		    rgba[target + 3] = img->channels > 1 ?
			icv_byte(img->data[source + 1]) : 255;
		} else {
		    rgba[target] = icv_byte(img->data[source]);
		    rgba[target + 1] = icv_byte(img->data[source + 1]);
		    rgba[target + 2] = icv_byte(img->data[source + 2]);
		    rgba[target + 3] = img->channels > 3 ?
			icv_byte(img->data[source + 3]) : 255;
		}
	    }
	}
	return rgba;
    }

    static icv_image_t *
    rgba_to_icv(const unsigned char *rgba, uint32_t width, uint32_t height)
    {
	icv_image_t *img = icv_create_with_channels(width, height,
	    ICV_COLOR_SPACE_RGB, 4);
	if (!img) return NULL;
	for (size_t y = 0; y < height; ++y) {
	    const size_t target_y = height - 1 - y;
	    for (size_t x = 0; x < width; ++x) {
		const size_t source = (y * width + x) * 4;
		const size_t target = (target_y * width + x) * 4;
		img->data[target] = rgba[source] / 255.0;
		img->data[target + 1] = rgba[source + 1] / 255.0;
		img->data[target + 2] = rgba[source + 2] / 255.0;
		img->data[target + 3] = rgba[source + 3] / 255.0;
	    }
	}
	return img;
    }

    static icv_image_t *
    icv_canvas_image(const icv_image_t *img, uint32_t width, uint32_t height)
    {
	std::vector<unsigned char> rgba = icv_to_rgba(img, width, height);
	return rgba_to_icv(rgba.data(), width, height);
    }

    static void
    gif_frame(void *context, struct GIF_WHDR *header)
    {
	icv_gif_data *gif = static_cast<icv_gif_data *>(context);
	if (!gif || !header || !header->bptr || !header->cpal ||
		header->xdim <= 0 || header->ydim <= 0 ||
		header->frxd <= 0 || header->fryd <= 0 ||
		header->frxo < 0 || header->fryo < 0 ||
		static_cast<uint64_t>(header->frxo) + header->frxd >
		    static_cast<uint64_t>(header->xdim) ||
		static_cast<uint64_t>(header->fryo) + header->fryd >
		    static_cast<uint64_t>(header->ydim)) {
	    if (gif) gif->failed = true;
	    return;
	}

	if (gif->canvas.empty()) {
	    gif->width = static_cast<uint32_t>(header->xdim);
	    gif->height = static_cast<uint32_t>(header->ydim);
	    if (static_cast<uint64_t>(gif->width) * gif->height > SIZE_MAX / 4) {
		gif->failed = true;
		return;
	    }
	    gif->canvas.resize(static_cast<size_t>(gif->width) * gif->height * 4, 0);
	}
	if (header->mode == GIF_PREV)
	    gif->previous = gif->canvas;
	if (gif->frames.empty() && header->tran < 0) {
	    for (size_t i = 0; i < static_cast<size_t>(gif->width) * gif->height; ++i)
		std::copy(gif->background, gif->background + 4,
		    gif->canvas.begin() + i * 4);
	}

	size_t source = 0;
	const unsigned passes = header->intr ? 4 : 1;
	static const uint32_t starts[4] = {0, 4, 2, 1};
	static const uint32_t steps[4] = {8, 8, 4, 2};
	for (unsigned pass = 0; pass < passes; ++pass) {
	    const uint32_t start = header->intr ? starts[pass] : 0;
	    const uint32_t step = header->intr ? steps[pass] : 1;
	    for (uint32_t y = start; y < static_cast<uint32_t>(header->fryd); y += step) {
		for (uint32_t x = 0; x < static_cast<uint32_t>(header->frxd); ++x, ++source) {
		    const unsigned index = header->bptr[source];
		    if (header->tran >= 0 && index == static_cast<unsigned>(header->tran))
			continue;
		    if (index >= static_cast<unsigned>(header->clrs)) {
			gif->failed = true;
			return;
		    }
		    const size_t target = ((static_cast<size_t>(header->fryo) + y) *
			gif->width + header->frxo + x) * 4;
		    gif->canvas[target] = header->cpal[index].R;
		    gif->canvas[target + 1] = header->cpal[index].G;
		    gif->canvas[target + 2] = header->cpal[index].B;
		    gif->canvas[target + 3] = 255;
		}
	    }
	}

	icv_gif_frame frame;
	frame.rgba = gif->canvas;
	frame.delay_usec = static_cast<uint32_t>(header->time) * 10000u;
	gif->frames.push_back(std::move(frame));

	if (header->mode == GIF_BKGD) {
	    for (uint32_t y = 0; y < static_cast<uint32_t>(header->fryd); ++y) {
		const size_t offset = ((static_cast<size_t>(header->fryo) + y) *
		    gif->width + header->frxo) * 4;
		for (size_t x = 0; x < static_cast<size_t>(header->frxd); ++x) {
		    const size_t target = offset + x * 4;
		    if (header->tran < 0)
			std::copy(gif->background, gif->background + 4,
			    gif->canvas.begin() + target);
		    else
			std::fill(gif->canvas.begin() + target,
			    gif->canvas.begin() + target + 4, 0);
		}
	    }
	} else if (header->mode == GIF_PREV) {
	    gif->canvas.swap(gif->previous);
	}
    }

    static uint32_t
    gif_plays(const unsigned char *data, size_t size)
    {
	static const unsigned char marker[] = {
	    0x21, 0xff, 0x0b, 'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E',
	    '2', '.', '0', 0x03, 0x01
	};
	for (size_t i = 0; i + sizeof(marker) + 2 <= size; ++i) {
	    if (std::memcmp(data + i, marker, sizeof(marker)) == 0) {
		const uint32_t repeats = data[i + sizeof(marker)] |
		    (static_cast<uint32_t>(data[i + sizeof(marker) + 1]) << 8);
		return repeats ? repeats + 1 : 0;
	    }
	}
	return 1;
    }

    static bool
    decode_gif(const unsigned char *data, size_t size, icv_gif_data &gif)
    {
	if (!data || size < 13 || size > static_cast<size_t>(LONG_MAX) ||
		(std::memcmp(data, "GIF87a", 6) != 0 &&
		 std::memcmp(data, "GIF89a", 6) != 0))
	    return false;
	gif.width = static_cast<uint32_t>(data[6]) |
	    (static_cast<uint32_t>(data[7]) << 8);
	gif.height = static_cast<uint32_t>(data[8]) |
	    (static_cast<uint32_t>(data[9]) << 8);
	if (!gif.width || !gif.height ||
		static_cast<uint64_t>(gif.width) * gif.height > SIZE_MAX / 4)
	    return false;
	if (data[10] & 0x80) {
	    const size_t color_count = static_cast<size_t>(2u << (data[10] & 7));
	    const size_t palette_size = color_count * 3;
	    if (size < 13 + palette_size || data[11] >= color_count) return false;
	    const size_t background = 13 + static_cast<size_t>(data[11]) * 3;
	    gif.background[0] = data[background];
	    gif.background[1] = data[background + 1];
	    gif.background[2] = data[background + 2];
	    gif.background[3] = 255;
	}
	gif.canvas.resize(static_cast<size_t>(gif.width) * gif.height * 4, 0);
	gif.plays = gif_plays(data, size);
	const long frame_count = GIF_Load(const_cast<unsigned char *>(data),
	    static_cast<long>(size), gif_frame, NULL, &gif, 0);
	return frame_count > 0 && !gif.failed &&
	    gif.frames.size() == static_cast<size_t>(frame_count);
    }

    static std::vector<unsigned char>
    read_stream(FILE *fp)
    {
	std::vector<unsigned char> data;
	unsigned char chunk[16384];
	while (fp) {
	    const size_t count = std::fread(chunk, 1, sizeof(chunk), fp);
	    data.insert(data.end(), chunk, chunk + count);
	    if (count < sizeof(chunk)) break;
	}
	return data;
    }

    static bool
    encode_gif(const std::vector<icv_anim_frame> &frames, uint32_t width,
	uint32_t height, uint32_t plays, std::vector<unsigned char> &output)
    {
	if (frames.empty() || !width || !height || width > INT_MAX ||
		height > INT_MAX || width > static_cast<uint32_t>(INT_MAX / 4))
	    return false;
	MsfGifState state = {};
	if (!msf_gif_begin(&state, static_cast<int>(width), static_cast<int>(height)))
	    return false;
	bool success = true;
	for (size_t i = 0; i < frames.size(); ++i) {
	    std::vector<unsigned char> rgba = icv_to_rgba(frames[i].img, width, height);
	    const uint32_t centiseconds = std::max<uint32_t>(1,
		std::min<uint32_t>(UINT16_MAX,
		    (frames[i].delay_usec + 5000u) / 10000u));
	    if (!msf_gif_frame(&state, rgba.data(),
		    static_cast<int>(centiseconds), ICV_GIF_QUALITY,
		    static_cast<int>(width * 4))) {
		success = false;
		break;
	    }
	}
	MsfGifResult result = msf_gif_end(&state);
	if (!success || !result.data || result.dataSize < ICV_GIF_HEADER_SIZE) {
	    msf_gif_free(result);
	    return false;
	}
	const unsigned char *result_data =
	    static_cast<const unsigned char *>(result.data);
	static const unsigned char app_marker[] = {
	    0x21, 0xff, 0x0b, 'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E', '2', '.', '0'
	};
	if (std::memcmp(result_data + ICV_GIF_APP_EXTENSION_OFFSET,
		app_marker, sizeof(app_marker)) != 0) {
	    msf_gif_free(result);
	    return false;
	}
	output.assign(result_data, result_data + result.dataSize);
	msf_gif_free(result);
	if (plays == 1) {
	    output.erase(output.begin() + ICV_GIF_APP_EXTENSION_OFFSET,
		output.begin() + ICV_GIF_HEADER_SIZE);
	} else {
	    const uint32_t repeats = plays > 0 ? plays - 1 : 0;
	    const uint32_t gif_repeats = std::min<uint32_t>(repeats, UINT16_MAX);
	    output[29] = static_cast<unsigned char>(gif_repeats);
	    output[30] = static_cast<unsigned char>(gif_repeats >> 8);
	}
	return true;
    }

extern "C" {

    icv_image_t *
    gif_read_mem(const unsigned char *buffer, size_t size)
    {
	icv_gif_data gif;
	if (!decode_gif(buffer, size, gif) || gif.frames.empty()) return NULL;
	return rgba_to_icv(gif.frames[0].rgba.data(), gif.width, gif.height);
    }

    icv_image_t *
    gif_read(FILE *fp)
    {
	if (!fp) return NULL;
	std::vector<unsigned char> data = read_stream(fp);
	return gif_read_mem(data.data(), data.size());
    }

    int
    gif_write_mem(icv_image_t *img, unsigned char **buffer, size_t *size)
    {
	if (!img || !buffer || !size || !img->width || !img->height ||
		img->width > UINT32_MAX || img->height > UINT32_MAX)
	    return BRLCAD_ERROR;
	*buffer = NULL;
	*size = 0;
	icv_anim_frame frame = {img, 100000};
	std::vector<icv_anim_frame> frames(1, frame);
	std::vector<unsigned char> data;
	if (!encode_gif(frames, static_cast<uint32_t>(img->width),
		static_cast<uint32_t>(img->height), 1, data))
	    return BRLCAD_ERROR;
	*buffer = static_cast<unsigned char *>(bu_malloc(data.size(), "GIF buffer"));
	std::memcpy(*buffer, data.data(), data.size());
	*size = data.size();
	return BRLCAD_OK;
    }

    int
    gif_write(icv_image_t *img, FILE *fp)
    {
	if (!fp) return BRLCAD_ERROR;
	unsigned char *buffer = NULL;
	size_t size = 0;
	if (gif_write_mem(img, &buffer, &size) != BRLCAD_OK) return BRLCAD_ERROR;
	const int status = std::fwrite(buffer, 1, size, fp) == size ?
	    BRLCAD_OK : BRLCAD_ERROR;
	bu_free(buffer, "GIF buffer");
	return status;
    }

}

    static apngmini::Frame
    icv_to_apng(const icv_image_t *img, uint32_t delay_usec, int fps = 0)
    {
	apngmini::Frame f;
	f.width = img->width;
	f.height = img->height;
	f.x_offset = 0;
	f.y_offset = 0;
	f.dispose_op = apngmini::DisposeOp::None;
	f.blend_op = apngmini::BlendOp::Source;

	if (fps > 0 && fps <= UINT16_MAX && delay_usec == 1000000u / static_cast<uint32_t>(fps)) {
	    f.delay.numerator = 1;
	    f.delay.denominator = static_cast<uint16_t>(fps);
	} else {
	    f.delay.numerator = delay_usec / 1000; // ms
	    f.delay.denominator = 1000;
	    if (f.delay.numerator == 0) {
		f.delay.numerator = 1;
		f.delay.denominator = 10;
	    }
	}

	size_t num_pixels = img->width * img->height;
	f.pixels.resize(num_pixels * 4, 255); // Alpha = 255

	for (size_t y = 0; y < (size_t)img->height; ++y) {
	    size_t flip_y = img->height - 1 - y;
	    for (size_t x = 0; x < (size_t)img->width; ++x) {
		size_t p_src = (flip_y * img->width + x) * img->channels; // img is bottom-up
		size_t p_dst = y * img->width + x;      // apng is top-down
		if (img->color_space == ICV_COLOR_SPACE_GRAY) {
		    uint8_t val = (uint8_t)(img->data[p_src] * 255.0 + 0.5);
		    f.pixels[p_dst*4 + 0] = val;
		    f.pixels[p_dst*4 + 1] = val;
		    f.pixels[p_dst*4 + 2] = val;
		    if (img->channels >= 2) f.pixels[p_dst*4 + 3] = (uint8_t)(img->data[p_src + 1] * 255.0 + 0.5);
		} else {
		    f.pixels[p_dst*4 + 0] = (uint8_t)(img->data[p_src + 0] * 255.0 + 0.5);
		    f.pixels[p_dst*4 + 1] = (uint8_t)(img->data[p_src + 1] * 255.0 + 0.5);
		    f.pixels[p_dst*4 + 2] = (uint8_t)(img->data[p_src + 2] * 255.0 + 0.5);
		    if (img->channels >= 4) f.pixels[p_dst*4 + 3] = (uint8_t)(img->data[p_src + 3] * 255.0 + 0.5);
		}
	    }
	}
	return f;
    }

extern "C" {

    icv_anim_writer_t *
    icv_anim_writer_create(const char *filename, uint32_t width,
	uint32_t height, size_t frame_count, int fps)
    {
	if (!filename || !filename[0] || !width || !height || !frame_count ||
		frame_count > UINT32_MAX || fps <= 0)
	    return NULL;

	std::unique_ptr<icv_anim_writer_t> stream(new icv_anim_writer_t);
	stream->output.open(filename, std::ios::binary | std::ios::trunc);
	if (!stream->output.is_open())
	    return NULL;
	stream->canvas_width = width;
	stream->canvas_height = height;
	stream->expected_frames = static_cast<uint32_t>(frame_count);
	stream->default_delay_usec = std::max<uint32_t>(1,
	    1000000u / static_cast<uint32_t>(fps));
	try {
	    icv_anim_writer_t *target = stream.get();
	    stream->writer.reset(new apngmini::Writer(width, height,
		stream->expected_frames, 0,
		[target](const uint8_t *data, size_t size) {
		    if (!target || target->failed)
			return;
		    if (size > static_cast<size_t>(
			    std::numeric_limits<std::streamsize>::max())) {
			target->failed = true;
			return;
		    }
		    target->output.write(reinterpret_cast<const char *>(data),
			static_cast<std::streamsize>(size));
		    if (!target->output)
			target->failed = true;
		}, 9));
	} catch (...) {
	    return NULL;
	}
	return stream.release();
    }

    int
    icv_anim_writer_add_rgba8(icv_anim_writer_t *stream,
	const unsigned char *rgba, uint32_t width, uint32_t height,
	uint32_t delay_usec, uint32_t x_offset, uint32_t y_offset)
    {
	if (!stream || !stream->writer || stream->failed || !rgba ||
		!width || !height ||
		static_cast<uint64_t>(x_offset) + width >
		    stream->canvas_width ||
		static_cast<uint64_t>(y_offset) + height >
		    stream->canvas_height ||
		stream->written_frames >= stream->expected_frames)
	    return -1;
	try {
	    const uint32_t usec = delay_usec ? delay_usec :
		stream->default_delay_usec;
	    apngmini::Delay delay;
	    delay.numerator = static_cast<uint16_t>(std::max<uint32_t>(1,
		std::min<uint32_t>(UINT16_MAX, usec / 1000)));
	    delay.denominator = 1000;
	    stream->writer->add_frame(rgba, width, height, delay,
		x_offset, y_offset, apngmini::DisposeOp::None,
		apngmini::BlendOp::Source);
	    if (stream->writer->error() || stream->failed)
		return -1;
	    ++stream->written_frames;
	} catch (...) {
	    stream->failed = true;
	    return -1;
	}
	return 0;
    }

    int
    icv_anim_writer_add_frame(icv_anim_writer_t *stream,
	const icv_image_t *img, uint32_t delay_usec,
	uint32_t x_offset, uint32_t y_offset)
    {
	if (!img || !img->data || !img->width || !img->height ||
		img->width > UINT32_MAX || img->height > UINT32_MAX)
	    return -1;
	try {
	    apngmini::Frame frame = icv_to_apng(img,
		delay_usec ? delay_usec :
		    (stream ? stream->default_delay_usec : 1));
	    return icv_anim_writer_add_rgba8(stream, frame.pixels.data(),
		frame.width, frame.height, delay_usec, x_offset, y_offset);
	} catch (...) {
	    if (stream)
		stream->failed = true;
	    return -1;
	}
    }

    int
    icv_anim_writer_close(icv_anim_writer_t *stream)
    {
	if (!stream)
	    return -1;
	int status = stream->failed || !stream->writer ||
	    stream->written_frames != stream->expected_frames ? -1 : 0;
	try {
	    if (stream->writer) {
		(void)stream->writer->finish();
		if (stream->writer->error())
		    status = -1;
	    }
	} catch (...) {
	    status = -1;
	}
	stream->output.flush();
	if (!stream->output)
	    status = -1;
	stream->output.close();
	delete stream;
	return status;
    }

}

extern "C" {
    icv_anim_format_t
    icv_anim_format_from_path(const char *path)
    {
	struct bu_vls extension = BU_VLS_INIT_ZERO;
	icv_anim_format_t format = ICV_ANIM_UNKNOWN;

	if (path && bu_path_component(&extension, path, BU_PATH_EXT)) {
	    const char *ext = bu_vls_cstr(&extension);
	    if (BU_STR_EQUIV(ext, "png") || BU_STR_EQUIV(ext, "apng"))
		format = ICV_ANIM_APNG;
	    else if (BU_STR_EQUIV(ext, "avi") || BU_STR_EQUIV(ext, "mjpg"))
		format = ICV_ANIM_MJPG;
	    else if (BU_STR_EQUIV(ext, "gif"))
		format = ICV_ANIM_GIF;
	}

	bu_vls_free(&extension);
	return format;
    }


    static icv_anim_format_t
    detect_anim_format(const char *filename)
    {
	FILE *fp = fopen(filename, "rb");
	if (!fp) return ICV_ANIM_UNKNOWN;
	unsigned char header[12];
	size_t read_bytes = fread(header, 1, 12, fp);
	fclose(fp);

	if (read_bytes >= 8) {
	    if (header[0] == 'G' && header[1] == 'I' && header[2] == 'F' &&
		    header[3] == '8' && (header[4] == '7' || header[4] == '9') &&
		    header[5] == 'a') {
		return ICV_ANIM_GIF;
	    }
	    if (header[0] == 0x89 && header[1] == 'P' && header[2] == 'N' && header[3] == 'G' &&
		header[4] == '\r' && header[5] == '\n' && header[6] == 0x1A && header[7] == '\n') {
		return ICV_ANIM_APNG;
	    }
	}
	if (read_bytes >= 12) {
	    if (header[0] == 'R' && header[1] == 'I' && header[2] == 'F' && header[3] == 'F' &&
		header[8] == 'A' && header[9] == 'V' && header[10] == 'I') {
		return ICV_ANIM_MJPG;
	    }
	}

	return icv_anim_format_from_path(filename);
    }

    static uint32_t avi_read_u32(FILE *fp)
    {
	unsigned char buf[4];
	if (fread(buf, 1, 4, fp) != 4) return 0;
	return (uint32_t)buf[0] | ((uint32_t)buf[1] << 8) | ((uint32_t)buf[2] << 16) | ((uint32_t)buf[3] << 24);
    }

    static icv_anim_t *
    read_mjpeg_avi(const char *filename)
    {
	FILE *fp = fopen(filename, "rb");
	if (!fp) return NULL;

	unsigned char magic[12];
	if (fread(magic, 1, 12, fp) != 12) {
	    fclose(fp);
	    return NULL;
	}
	if (magic[0] != 'R' || magic[1] != 'I' || magic[2] != 'F' || magic[3] != 'F' ||
	    magic[8] != 'A' || magic[9] != 'V' || magic[10] != 'I') {
	    fclose(fp);
	    return NULL;
	}

	icv_anim_t *anim = icv_anim_create(ICV_ANIM_MJPG, 0, 0, 10);
	uint32_t usec_per_frame = 100000;

	while (!feof(fp)) {
	    unsigned char chunk_id[4];
	    if (fread(chunk_id, 1, 4, fp) != 4) break;
	    uint32_t chunk_size = avi_read_u32(fp);

	    if (chunk_id[0] == 'L' && chunk_id[1] == 'I' && chunk_id[2] == 'S' && chunk_id[3] == 'T') {
		unsigned char list_type[4];
		if (fread(list_type, 1, 4, fp) != 4) break;
		if (list_type[0] == 'm' && list_type[1] == 'o' && list_type[2] == 'v' && list_type[3] == 'i') {
		    long movi_end = ftell(fp) + chunk_size - 4;
		    while (ftell(fp) < movi_end && !feof(fp)) {
			unsigned char sub_id[4];
			if (fread(sub_id, 1, 4, fp) != 4) break;
			uint32_t sub_size = avi_read_u32(fp);
			if (sub_id[0] == '0' && sub_id[1] == '0' && sub_id[2] == 'd' && sub_id[3] == 'c') {
			    if (sub_size > 256 * 1024 * 1024) break; /* Sanity limit 256MB */
			    unsigned char *buf = (unsigned char *)bu_malloc(sub_size, "avi jpeg frame");
			    if (fread(buf, 1, sub_size, fp) == sub_size) {
				icv_image_t *img = icv_read_mem(buf, sub_size, BU_MIME_IMAGE_JPEG, 0, 0);
				if (img) {
				    icv_anim_frame f;
				    f.img = img;
				    f.delay_usec = usec_per_frame;
				    anim->frames.push_back(f);
				    if (img->width > anim->width) anim->width = img->width;
				    if (img->height > anim->height) anim->height = img->height;
				}
			    }
			    bu_free(buf, "avi jpeg frame");
			} else {
			    fseek(fp, sub_size, SEEK_CUR);
			}
			if (sub_size & 1) fseek(fp, 1, SEEK_CUR);
		    }
		} else if (list_type[0] == 'h' && list_type[1] == 'd' && list_type[2] == 'r' && list_type[3] == 'l') {
		    long hdrl_end = ftell(fp) + chunk_size - 4;
		    while (ftell(fp) < hdrl_end && !feof(fp)) {
			unsigned char sub_id[4];
			if (fread(sub_id, 1, 4, fp) != 4) break;
			uint32_t sub_size = avi_read_u32(fp);
			if (sub_id[0] == 'a' && sub_id[1] == 'v' && sub_id[2] == 'i' && sub_id[3] == 'h') {
			    usec_per_frame = avi_read_u32(fp);
			    if (sub_size >= 4) {
				fseek(fp, sub_size - 4, SEEK_CUR);
			    }
			} else {
			    fseek(fp, sub_size, SEEK_CUR);
			}
			if (sub_size & 1) fseek(fp, 1, SEEK_CUR);
		    }
		} else {
		    fseek(fp, chunk_size - 4, SEEK_CUR);
		}
	    } else {
		fseek(fp, chunk_size, SEEK_CUR);
	    }
	    if (chunk_size & 1) fseek(fp, 1, SEEK_CUR);
	}
	fclose(fp);

	if (usec_per_frame > 0) anim->fps = 1000000 / usec_per_frame;

	if (anim->frames.empty()) {
	    icv_anim_destroy(anim);
	    return NULL;
	}
	return anim;
    }

    icv_anim_t *
    icv_anim_read(const char *filename)
    {
	if (!filename) return NULL;

	icv_anim_format_t fmt = detect_anim_format(filename);

	if (fmt == ICV_ANIM_APNG) {
	    try {
		apngmini::Animation aapng = apngmini::read_file(filename);
		if (aapng.frames.empty()) return NULL;

		icv_anim_t *anim = icv_anim_create(ICV_ANIM_APNG, aapng.canvas_width, aapng.canvas_height, 10);
		if (!anim) return NULL;
		anim->plays = aapng.num_plays;

		bool use_composed_frames = false;
		for (size_t i = 0; i < aapng.frames.size(); ++i) {
		    if (aapng.frames[i].x_offset != 0 || aapng.frames[i].y_offset != 0 ||
			aapng.frames[i].dispose_op != apngmini::DisposeOp::None ||
			aapng.frames[i].blend_op != apngmini::BlendOp::Source) {
			use_composed_frames = true;
			break;
		    }
		}

		apngmini::vector<apngmini::vector<uint8_t>> composed_frames;
		if (use_composed_frames) {
		    composed_frames = aapng.compose();
		    if (composed_frames.size() != aapng.frames.size()) {
			icv_anim_destroy(anim);
			return NULL;
		    }
		}

		for (size_t i = 0; i < aapng.frames.size(); ++i) {
		    uint32_t frame_width = use_composed_frames ? aapng.canvas_width : aapng.frames[i].width;
		    uint32_t frame_height = use_composed_frames ? aapng.canvas_height : aapng.frames[i].height;
		    const apngmini::vector<uint8_t>& frame_pixels = use_composed_frames ? composed_frames[i] : aapng.frames[i].pixels;
		    icv_image_t *img = icv_create_with_channels(frame_width,
			frame_height, ICV_COLOR_SPACE_RGB, 4);
		    if (!img) {
			bu_log("Failed to create img!\n");
			icv_anim_destroy(anim);
			return NULL;
		    }

		    // Raw control APNGs keep original frame dimensions.  Delta APNGs
		    // need composition before exposing frames through the icv API.
		    for (size_t y = 0; y < (size_t)frame_height; ++y) {
			size_t flip_y = frame_height - 1 - y;
			for (size_t x = 0; x < (size_t)frame_width; ++x) {
			    size_t p_src = y * frame_width + x;
			    size_t p_dst = flip_y * frame_width + x;
			    img->data[p_dst*4 + 0] = frame_pixels[p_src*4 + 0] / 255.0;
			    img->data[p_dst*4 + 1] = frame_pixels[p_src*4 + 1] / 255.0;
			    img->data[p_dst*4 + 2] = frame_pixels[p_src*4 + 2] / 255.0;
			    img->data[p_dst*4 + 3] = frame_pixels[p_src*4 + 3] / 255.0;
			}
		    }

		    icv_anim_frame f;
		    f.img = img;
		    f.delay_usec = (uint32_t)(aapng.frames[i].delay.seconds() * 1000000.0);
		    anim->frames.push_back(f);
		}
		if (!anim->frames.empty() && anim->frames[0].delay_usec) {
		    anim->fps = std::max(1, static_cast<int>(1000000u /
			anim->frames[0].delay_usec));
		}
		return anim;
	    } catch (const std::exception &e) {
		bu_log("icv_anim_read (APNG): Exception parsing file '%s': %s\n", filename, e.what());
		return NULL;
	    }
	} else if (fmt == ICV_ANIM_MJPG) {
	    return read_mjpeg_avi(filename);
	} else if (fmt == ICV_ANIM_GIF) {
	    FILE *fp = std::fopen(filename, "rb");
	    if (!fp) return NULL;
	    std::vector<unsigned char> data = read_stream(fp);
	    std::fclose(fp);
	    icv_gif_data gif;
	    if (!decode_gif(data.data(), data.size(), gif)) return NULL;
	    icv_anim_t *anim = icv_anim_create(ICV_ANIM_GIF, gif.width, gif.height, 10);
	    if (!anim) return NULL;
	    anim->plays = gif.plays;
	    for (size_t i = 0; i < gif.frames.size(); ++i) {
		icv_image_t *img = rgba_to_icv(gif.frames[i].rgba.data(), gif.width, gif.height);
		if (!img) {
		    icv_anim_destroy(anim);
		    return NULL;
		}
		icv_anim_frame frame = {img, gif.frames[i].delay_usec};
		anim->frames.push_back(frame);
	    }
	    if (!anim->frames.empty() && anim->frames[0].delay_usec)
		anim->fps = std::max(1, static_cast<int>(1000000u /
		    anim->frames[0].delay_usec));
	    return anim;
	}

	bu_log("icv_anim_read: Unsupported format or missing support for '%s'\n", filename);
	return NULL;
    }


    // RIFF/AVI MJPEG Writers
    static void avi_write_u32(FILE *fp, uint32_t v)
    {
	unsigned char buf[4];
	buf[0] = (unsigned char)(v & 0xFF);
	buf[1] = (unsigned char)((v >>  8) & 0xFF);
	buf[2] = (unsigned char)((v >> 16) & 0xFF);
	buf[3] = (unsigned char)((v >> 24) & 0xFF);
	fwrite(buf, 1, 4, fp);
    }
    static void avi_write_u16(FILE *fp, uint16_t v)
    {
	unsigned char buf[2];
	buf[0] = (unsigned char)(v & 0xFF);
	buf[1] = (unsigned char)((v >> 8) & 0xFF);
	fwrite(buf, 1, 2, fp);
    }
    static void avi_write_cc(FILE *fp, const char *cc)
    {
	fwrite(cc, 1, 4, fp);
    }
    static void avi_patch_size(FILE *fp, long size_pos, uint32_t size)
    {
	long save = ftell(fp);
	fseek(fp, size_pos, SEEK_SET);
	avi_write_u32(fp, size);
	fseek(fp, save, SEEK_SET);
    }

    static int write_mjpeg_avi(const std::vector<std::vector<unsigned char> > &frames, int width, int height, int fps, const char *out_path)
    {
	FILE *fp = fopen(out_path, "wb");
	if (!fp) return -1;
	uint32_t num_frames = (uint32_t)frames.size();
	uint32_t usec_per_frame = (fps > 0) ? (1000000u / (uint32_t)fps) : 41667u;
	uint32_t max_frame_bytes = 0;
	for (size_t i = 0; i < frames.size(); ++i) {
	    if ((uint32_t)frames[i].size() > max_frame_bytes) max_frame_bytes = (uint32_t)frames[i].size();
	}
	avi_write_cc(fp, "RIFF");
	long riff_size_pos = ftell(fp);
	avi_write_u32(fp, 0);
	avi_write_cc(fp, "AVI ");
	avi_write_cc(fp, "LIST");
	long hdrl_size_pos = ftell(fp);
	avi_write_u32(fp, 0);
	long hdrl_start = ftell(fp);
	avi_write_cc(fp, "hdrl");
	avi_write_cc(fp, "avih");
	avi_write_u32(fp, 56);
	avi_write_u32(fp, usec_per_frame);
	avi_write_u32(fp, max_frame_bytes * (uint32_t)fps);
	avi_write_u32(fp, 0);
	avi_write_u32(fp, 0x10);
	avi_write_u32(fp, num_frames);
	avi_write_u32(fp, 0);
	avi_write_u32(fp, 1);
	avi_write_u32(fp, max_frame_bytes);
	avi_write_u32(fp, (uint32_t)width);
	avi_write_u32(fp, (uint32_t)height);
	avi_write_u32(fp, 0);
	avi_write_u32(fp, 0);
	avi_write_u32(fp, 0);
	avi_write_u32(fp, 0);
	avi_write_cc(fp, "LIST");
	long strl_size_pos = ftell(fp);
	avi_write_u32(fp, 0);
	long strl_start = ftell(fp);
	avi_write_cc(fp, "strl");
	avi_write_cc(fp, "strh");
	avi_write_u32(fp, 56);
	avi_write_cc(fp, "vids");
	avi_write_cc(fp, "MJPG");
	avi_write_u32(fp, 0);
	avi_write_u16(fp, 0);
	avi_write_u16(fp, 0);
	avi_write_u32(fp, 0);
	avi_write_u32(fp, 1);
	avi_write_u32(fp, (uint32_t)fps);
	avi_write_u32(fp, 0);
	avi_write_u32(fp, num_frames);
	avi_write_u32(fp, max_frame_bytes);
	avi_write_u32(fp, (uint32_t)-1);
	avi_write_u32(fp, 0);
	avi_write_u16(fp, 0);
	avi_write_u16(fp, 0);
	avi_write_u16(fp, (uint16_t)width);
	avi_write_u16(fp, (uint16_t)height);
	avi_write_cc(fp, "strf");
	avi_write_u32(fp, 40);
	avi_write_u32(fp, 40);
	avi_write_u32(fp, (uint32_t)width);
	avi_write_u32(fp, (uint32_t)height);
	avi_write_u16(fp, 1);
	avi_write_u16(fp, 24);
	avi_write_cc(fp, "MJPG");
	avi_write_u32(fp, (uint32_t)(width * height * 3));
	avi_write_u32(fp, 0);
	avi_write_u32(fp, 0);
	avi_write_u32(fp, 0);
	avi_write_u32(fp, 0);
	long strl_end = ftell(fp);
	avi_patch_size(fp, strl_size_pos, (uint32_t)(strl_end - strl_start));
	long hdrl_end = ftell(fp);
	avi_patch_size(fp, hdrl_size_pos, (uint32_t)(hdrl_end - hdrl_start));
	avi_write_cc(fp, "LIST");
	long movi_size_pos = ftell(fp);
	avi_write_u32(fp, 0);
	long movi_start = ftell(fp);
	avi_write_cc(fp, "movi");
	std::vector<uint32_t> frame_offsets;
	std::vector<uint32_t> frame_sizes;
	for (size_t i = 0; i < frames.size(); ++i) {
	    const std::vector<unsigned char> &jpeg = frames[i];
	    uint32_t data_size = (uint32_t)jpeg.size();
	    uint32_t padded = (data_size + 1) & ~1u;
	    frame_offsets.push_back((uint32_t)(ftell(fp) - movi_start - 4));
	    avi_write_cc(fp, "00dc");
	    avi_write_u32(fp, data_size);
	    fwrite(jpeg.data(), 1, data_size, fp);
	    if (padded != data_size) fputc(0, fp);
	    frame_sizes.push_back(data_size);
	}
	long movi_end = ftell(fp);
	avi_patch_size(fp, movi_size_pos, (uint32_t)(movi_end - movi_start));
	avi_write_cc(fp, "idx1");
	avi_write_u32(fp, num_frames * 16u);
	for (uint32_t i = 0; i < num_frames; ++i) {
	    avi_write_cc(fp, "00dc");
	    avi_write_u32(fp, 0x10);
	    avi_write_u32(fp, frame_offsets[i]);
	    avi_write_u32(fp, frame_sizes[i]);
	}
	long file_end = ftell(fp);
	avi_patch_size(fp, riff_size_pos, (uint32_t)(file_end - 8));
	fclose(fp);
	return 0;
    }

    int
    icv_anim_write(const icv_anim_t *anim, const char *filename)
    {
	if (!anim || !filename || anim->frames.empty()) return -1;

	// Recalculate max width/height if not explicitly set
	uint32_t w = anim->width;
	uint32_t h = anim->height;
	if (w == 0 || h == 0) {
	    for (size_t i = 0; i < anim->frames.size(); ++i) {
		w = std::max(w, (uint32_t)anim->frames[i].img->width);
		h = std::max(h, (uint32_t)anim->frames[i].img->height);
	    }
	}

	if (anim->format == ICV_ANIM_APNG) {
	    apngmini::Animation aapng;
	    aapng.canvas_width = w;
	    aapng.canvas_height = h;
	    aapng.num_plays = anim->plays;

	    for (size_t i = 0; i < anim->frames.size(); ++i) {
		aapng.frames.push_back(icv_to_apng(anim->frames[i].img, anim->frames[i].delay_usec, anim->fps));
	    }

	    if (!apngmini::write_file(filename, aapng, 9)) {
		return -1;
	    }
	    return 0;
	} else if (anim->format == ICV_ANIM_MJPG) {
	    std::vector<std::vector<unsigned char> > jpegs;

	    for (size_t i = 0; i < anim->frames.size(); ++i) {
		unsigned char *jpg_data = NULL;
		size_t jpg_size = 0;
		icv_image_t *frame = anim->frames[i].img;
		icv_image_t *canvas = NULL;
		if (frame->width != w || frame->height != h) {
		    canvas = icv_canvas_image(frame, w, h);
		    if (!canvas) return -1;
		    frame = canvas;
		}

		// Write image straight to memory buffer
		if (icv_write_mem(frame, &jpg_data, &jpg_size, BU_MIME_IMAGE_JPEG) != 0) {
		    // Free any successfully compressed frames before returning on failure
		    if (canvas) icv_destroy(canvas);
		    return -1;
		}
		if (canvas) icv_destroy(canvas);

		// Push it onto the output vectors
		std::vector<unsigned char> data(jpg_data, jpg_data + jpg_size);

		// Clean up the dynamically allocated frame buffer
		bu_free(jpg_data, "icv_write_mem buffer");

		jpegs.push_back(data);
	    }

	    // Assemble the AVI container using the in-memory JPEGs
	    return write_mjpeg_avi(jpegs, w, h, anim->fps, filename);
	} else if (anim->format == ICV_ANIM_GIF) {
	    std::vector<unsigned char> data;
	    if (!encode_gif(anim->frames, w, h, anim->plays, data)) return -1;
	    FILE *fp = std::fopen(filename, "wb");
	    if (!fp) return -1;
	    const bool written = std::fwrite(data.data(), 1, data.size(), fp) == data.size();
	    const bool closed = std::fclose(fp) == 0;
	    return written && closed ? 0 : -1;
	}
	return -1;
    }

    int
    icv_anim_add_frame(icv_anim_t *anim, const icv_image_t *img)
    {
	if (!anim || !img) return -1;
	icv_anim_frame f;
	f.img = icv_clone(img);
	if (!f.img) return -1;
	f.delay_usec = 1000000u / (anim->fps > 0 ? anim->fps : 10);
	anim->frames.push_back(f);
	return 0;
    }

    int
    icv_anim_insert_frame(icv_anim_t *anim, size_t index, const icv_image_t *img)
    {
	if (!anim || !img || index > anim->frames.size()) return -1;
	icv_anim_frame f;
	f.img = icv_clone(img);
	if (!f.img) return -1;
	f.delay_usec = 1000000u / (anim->fps > 0 ? anim->fps : 10);
	anim->frames.insert(anim->frames.begin() + index, f);
	return 0;
    }

    int
    icv_anim_replace_frame(icv_anim_t *anim, size_t index, const icv_image_t *img)
    {
	if (!anim || !img || index >= anim->frames.size()) return -1;
	icv_image_t *clone = icv_clone(img);
	if (!clone) return -1;
	if (anim->frames[index].img) {
	    icv_destroy(anim->frames[index].img);
	}
	icv_anim_frame f;
	f.img = clone;
	// keep old delay
	f.delay_usec = anim->frames[index].delay_usec;
	anim->frames[index] = f;
	return 0;
    }

    int
    icv_anim_remove_frame(icv_anim_t *anim, size_t index)
    {
	if (!anim || index >= anim->frames.size()) return -1;
	if (anim->frames[index].img) {
	    icv_destroy(anim->frames[index].img);
	}
	anim->frames.erase(anim->frames.begin() + index);
	return 0;
    }

    icv_image_t *
    icv_anim_get_frame(const icv_anim_t *anim, size_t index)
    {
	if (!anim || index >= anim->frames.size()) return NULL;
	icv_image_t *src = anim->frames[index].img;
	return icv_clone(src);
    }

} /* extern "C" */

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8 cino=N-s
