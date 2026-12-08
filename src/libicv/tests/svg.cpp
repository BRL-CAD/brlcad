/*                     I C V _ S V G _ T E S T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */

#include "common.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "bu/app.h"
#include "bu/file.h"
#include "bu/log.h"
#include "bu/malloc.h"
#include "icv.h"

static int tests_run = 0;
static int tests_passed = 0;

#define CHECK(_condition, _message) do { \
    ++tests_run; \
    if (_condition) { \
        ++tests_passed; \
    } else { \
        bu_log("FAIL [%s:%d]: %s\n", __FILE__, __LINE__, _message); \
    } \
} while (0)

#define SVG_TEXT_IMPL(...) #__VA_ARGS__
#define SVG_TEXT(...) SVG_TEXT_IMPL(__VA_ARGS__)
#define SVG_VALUE_IMPL(...) #__VA_ARGS__
#define SVG_VALUE(...) SVG_VALUE_IMPL(__VA_ARGS__)

static const char svg_fixture[] =
    "<?xml version=\"1.0\"?>"
    "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"120\" height=\"50\" "
    "viewBox=\"-10 -5 120 50\">"
    "<rect x=\"-10\" y=\"-5\" width=\"120\" height=\"50\" fill=\"white\"/>"
    "<g transform=\"translate(5 0)\">"
    "<text x=\"50\" y=\"20\" font-size=\"18\" text-anchor=\"middle\" "
    "dominant-baseline=\"central\" fill=\"#000000\">A&amp;B</text>"
    "</g></svg>";

static void
test_svg_memory_read()
{
    icv_image_t *image = icv_read_mem(
        reinterpret_cast<const unsigned char *>(svg_fixture),
        std::strlen(svg_fixture), BU_MIME_IMAGE_SVG_PLUS_XML, 0, 0);
    unsigned char *pixels = nullptr;
    size_t dark_pixels = 0;

    CHECK(image != nullptr, "SVG memory reader returns an image");
    if (!image)
        return;
    CHECK(image->width == 120 && image->height == 50,
        "SVG reader preserves explicit dimensions");
    CHECK(image->channels == 4 && image->alpha_channel == 1,
        "SVG reader returns RGBA data");
    pixels = icv_data2uchar(image);
    CHECK(pixels != nullptr, "SVG image converts to byte pixels");
    if (pixels) {
        for (size_t i = 0; i < image->width * image->height; ++i) {
            const unsigned char *pixel = pixels + i * 4;
            if (pixel[0] < 64 && pixel[1] < 64 && pixel[2] < 64 && pixel[3] > 192)
                ++dark_pixels;
        }
        CHECK(dark_pixels > 20, "Struetype renders SVG text with ProFont");
        bu_free(pixels, "SVG test pixels");
    }
    icv_destroy(image);
}

static void
test_svg_text_style()
{
    const auto read_text = [](const std::string &attributes) {
        std::string svg = "<svg width=\"40\" height=\"30\"><text x=\"2\" y=\"22\" " +
            attributes + ">A</text></svg>";
        return icv_read_mem(reinterpret_cast<const unsigned char *>(svg.data()),
            svg.size(), BU_MIME_IMAGE_SVG_PLUS_XML, 0, 0);
    };
    icv_image_t *reference = read_text("fill=\"#ff0000\" font-size=\"18\"");
    CHECK(reference != nullptr, "SVG text style reference renders");
    if (!reference)
        return;

    const char *styles[] = {
        "fill:#ff0000;font-size:18",
        "fill:#ff0000;font-size:18;",
        " ; fill : #ff0000 ;; ignored ; font-size : 18 ; ",
        "fill:#000000;fill:#ff0000;font-size:18"
    };
    for (const char *style : styles) {
        icv_image_t *image = read_text(std::string("style=\"") + style + "\"");
        CHECK(image != nullptr, "SVG inline text style renders");
        if (!image)
            continue;
        bool same_dimensions = image->width == reference->width &&
            image->height == reference->height && image->channels == reference->channels;
        CHECK(same_dimensions && std::memcmp(image->data, reference->data,
                reference->width * reference->height * reference->channels *
                sizeof(*reference->data)) == 0,
            "SVG inline styles match presentation attributes");
        icv_destroy(image);
    }
    icv_destroy(reference);
}

static void
test_svg_auto_read()
{
    const char *path = "icv_svg_test.svg";
    FILE *file = std::fopen(path, "wb");
    icv_image_t *image = nullptr;

    CHECK(file != nullptr, "created SVG fixture file");
    if (!file)
        return;
    CHECK(std::fwrite(svg_fixture, 1, std::strlen(svg_fixture), file) ==
            std::strlen(svg_fixture), "wrote SVG fixture file");
    std::fclose(file);
    image = icv_read(path, BU_MIME_IMAGE_AUTO, 0, 0);
    CHECK(image != nullptr && image->width == 120 && image->height == 50,
        "AUTO input recognizes the SVG extension");
    if (image)
        icv_destroy(image);
    bu_file_delete(path);
}

static void
test_svg_limits()
{
    const char huge[] =
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"20000\" height=\"10\">"
        "<rect width=\"20000\" height=\"10\"/></svg>";
    const char invalid[] = "<not-svg/>";
    icv_image_t *image = icv_read_mem(
        reinterpret_cast<const unsigned char *>(huge), std::strlen(huge),
        BU_MIME_IMAGE_SVG_PLUS_XML, 0, 0);
    CHECK(image == nullptr, "SVG reader rejects excessive dimensions");
    if (image)
        icv_destroy(image);
    image = icv_read_mem(reinterpret_cast<const unsigned char *>(invalid),
        std::strlen(invalid), BU_MIME_IMAGE_SVG_PLUS_XML, 0, 0);
    CHECK(image == nullptr, "SVG reader rejects documents without image dimensions");
    if (image)
        icv_destroy(image);
}

static void
test_svg_defensive_inputs()
{
    const char *fixtures[] = {
	SVG_TEXT(<svg width=SVG_VALUE(16) height=SVG_VALUE(16)><style>.a{fill:red; }</style><path class=SVG_VALUE(a) d=SVG_VALUE(M0 0h1)/></svg>),
	"<svg width=\"16\" height=\"16\"><style>.a{ fill:#f00</style><path class=\"a\" d=\"M0 0 L16 0 L16 16 Z\"/></svg>",
	SVG_TEXT(<svg width=SVG_VALUE(16) height=SVG_VALUE(16)><style>.a{class:a}</style><path class=SVG_VALUE(a) d=SVG_VALUE(M0 0h1)/></svg>),
	"<svg width=\"16\" height=\"16\"><rect width=\"16\" height=\"16\" fill=\"rgb(1e38%, -50%, 999%)\"/></svg>",
	"<svg width=\"16\" height=\"16\"><path transform=\"scale() translate() rotate(45,10) matrix(1,2) scale(0,0)\" d=\"M0 0h1\"/></svg>",
	SVG_TEXT(<svg width=SVG_VALUE(16) height=SVG_VALUE(16)><path d=SVG_VALUE(M0 0 A 8 1e999 0 1 1 0 .2)/></svg>),
	SVG_TEXT(<svg width=SVG_VALUE(16) height=SVG_VALUE(16)><path d=SVG_VALUE(M0 0 a 195631 195631 0 0 0 39.013 -52.899)/></svg>),
	"<svg width=\"16\" height=\"16\"><path d=\"284 123.59 -89.648 124.55 C-90 125 -139 113 -149 131 z\"/></svg>",
	"<svg width=\"16\" height=\"16\"><defs><linearGradient id=\"g\" xlink:href=\"\"/></defs><rect width=\"16\" height=\"16\" fill=\"url(#g)\"/></svg>",
	SVG_TEXT(<svg width=SVG_VALUE(16) height=SVG_VALUE(16)><path d=SVG_VALUE(M0 0L1 1) stroke=SVG_VALUE(black) stroke-width=SVG_VALUE(1e999)/></svg>),
	SVG_TEXT(<svg width=SVG_VALUE(16) height=SVG_VALUE(16)><path d=SVG_VALUE(M0 0L1e30 1) stroke=SVG_VALUE(black) stroke-dasharray=SVG_VALUE(1 1)/></svg>),
	SVG_TEXT(<svg width=SVG_VALUE(16) height=SVG_VALUE(16)><path d=SVG_VALUE(M0 0L1e30 1) fill=SVG_VALUE(black)/></svg>)
    };

    for (size_t i = 0; i < sizeof(fixtures) / sizeof(fixtures[0]); ++i) {
	icv_image_t *image = icv_read_mem(
	    reinterpret_cast<const unsigned char *>(fixtures[i]), std::strlen(fixtures[i]),
	    BU_MIME_IMAGE_SVG_PLUS_XML, 0, 0);
	CHECK(image != nullptr, SVG_TEXT(SVG-hardening));
	if (image)
	    icv_destroy(image);
    }

    {
	const char mask_svg[] =
	    "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"20\" height=\"20\">"
	    "<rect x=\"0\" y=\"0\" width=\"20\" height=\"20\" fill=\"#0000ff\"/>"
	    "<mask id=\"m\"><rect x=\"0\" y=\"0\" width=\"20\" height=\"20\" fill=\"#ff0000\"/></mask>"
	    "</svg>";
	icv_image_t *image = icv_read_mem(
	    reinterpret_cast<const unsigned char *>(mask_svg), std::strlen(mask_svg),
	    BU_MIME_IMAGE_SVG_PLUS_XML, 0, 0);
	CHECK(image != nullptr, "SVG mask regression image renders");
	if (image) {
	    unsigned char *pixels = icv_data2uchar(image);
	    CHECK(pixels != nullptr, "SVG mask image converts to byte pixels");
	    if (pixels) {
		const unsigned char *mid = pixels + (10 * 20 + 10) * 4;
		CHECK(mid[2] > 200 && mid[0] < 30,
		    "SVG mask contents are not painted as visible geometry");
		bu_free(pixels, "SVG mask pixels");
	    }
	    icv_destroy(image);
	}
    }
}

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    (void)argc;

    test_svg_memory_read();
    test_svg_text_style();
    test_svg_auto_read();
    test_svg_limits();
    test_svg_defensive_inputs();

    bu_log("libicv SVG tests: %d/%d passed\n", tests_passed, tests_run);
    return tests_passed == tests_run ? 0 : 1;
}

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
