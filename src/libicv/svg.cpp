/*                           S V G . C P P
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

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bu/app.h"
#include "bu/file.h"
#include "bu/log.h"
#include "bu/mapped_file.h"
#include "bu/str.h"
#include "icv_private.h"

#if defined(__GNUC__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wfloat-equal"
#  pragma GCC diagnostic ignored "-Wconversion"
#  pragma GCC diagnostic ignored "-Wsign-conversion"
#  pragma GCC diagnostic ignored "-Wunused-function"
#endif
#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Wfloat-equal"
#  pragma clang diagnostic ignored "-Wimplicit-float-conversion"
#  pragma clang diagnostic ignored "-Wunused-function"
#endif
#if defined(_MSC_VER)
#  pragma warning(push)
#  pragma warning(disable: 4244 4267 4457 4458 4706)
#endif
#define NANOSVG_ALL_COLOR_KEYWORDS
#define NANOSVG_IMPLEMENTATION
#include "nanosvg.h"
#define NANOSVGRAST_IMPLEMENTATION
#include "nanosvgrast.h"
#define STT_STATIC
#define STRUETYPE_IMPLEMENTATION
#include "struetype.h"
#undef STRUETYPE_IMPLEMENTATION
#undef STT_STATIC
#undef NANOSVGRAST_IMPLEMENTATION
#undef NANOSVG_IMPLEMENTATION
#undef NANOSVG_ALL_COLOR_KEYWORDS
#if defined(_MSC_VER)
#  pragma warning(pop)
#endif
#if defined(__clang__)
#  pragma clang diagnostic pop
#endif
#if defined(__GNUC__)
#  pragma GCC diagnostic pop
#endif

namespace {

constexpr size_t ICV_SVG_MAX_INPUT_BYTES = 64U * 1024U * 1024U;
constexpr size_t ICV_SVG_MAX_PIXELS = 64U * 1024U * 1024U;
constexpr size_t ICV_SVG_MAX_DIMENSION = 16384U;
constexpr size_t ICV_SVG_MAX_GLYPHS = 100000U;
constexpr float ICV_SVG_DPI = 96.0f;
constexpr const char *ICV_SVG_FONT = "ProFont.ttf";
constexpr const char *ICV_SVG_FONT_APPL = "libicv SVG font";

enum class TextAnchor {
    start,
    middle,
    end
};

enum class TextBaseline {
    alphabetic,
    central,
    hanging
};

struct TextStyle {
    unsigned int fill = NSVG_RGB(0, 0, 0);
    float opacity = 1.0f;
    float fill_opacity = 1.0f;
    float font_size = 16.0f;
    float xform[6];
    TextAnchor anchor = TextAnchor::start;
    TextBaseline baseline = TextBaseline::alphabetic;
    bool visible = true;
    bool has_fill = true;

    TextStyle()
    {
        nsvg__xformIdentity(xform);
    }
};

struct SvgText {
    TextStyle style;
    std::string content;
    float x = 0.0f;
    float y = 0.0f;
};

struct ElementStyle {
    std::string name;
    TextStyle style;
};

struct TextDocument {
    std::vector<ElementStyle> stack;
    std::vector<SvgText> text;
    SvgText current;
    bool in_text = false;
    bool has_view_box = false;
    float view_min_x = 0.0f;
    float view_min_y = 0.0f;
    float view_width = 0.0f;
    float view_height = 0.0f;
    int align_x = NSVG_ALIGN_MID;
    int align_y = NSVG_ALIGN_MID;
    int align_type = NSVG_ALIGN_MEET;
};

struct FontResource {
    struct bu_mapped_file *mapped = nullptr;
    stt_fontinfo info = {};

    ~FontResource()
    {
        if (mapped)
            bu_close_mapped_file(mapped);
    }

    bool open()
    {
        char path[MAXPATHLEN] = {};
        int offset;

        if (!bu_dir(path, sizeof(path), BU_DIR_DATA, "fonts", ICV_SVG_FONT,
                static_cast<const char *>(nullptr)))
            return false;
        mapped = bu_open_mapped_file(path, ICV_SVG_FONT_APPL);
        if (!mapped || !mapped->buf || mapped->buflen == 0 ||
                mapped->buflen > static_cast<size_t>(std::numeric_limits<int>::max())) {
            if (mapped) {
                bu_close_mapped_file(mapped);
                mapped = nullptr;
            }
            return false;
        }
        offset = stt_GetFontOffsetForIndex(
            static_cast<const unsigned char *>(mapped->buf),
            static_cast<int>(mapped->buflen), 0);
        if (offset < 0 || !stt_InitFont(&info,
                static_cast<const unsigned char *>(mapped->buf),
                static_cast<int>(mapped->buflen), offset)) {
            bu_close_mapped_file(mapped);
            mapped = nullptr;
            return false;
        }
        return true;
    }
};

static std::string_view
trim(std::string_view value)
{
    while (!value.empty() && nsvg__isspace(value.front()))
        value.remove_prefix(1);
    while (!value.empty() && nsvg__isspace(value.back()))
        value.remove_suffix(1);
    return value;
}

static bool
parse_float(const char *value, float &result)
{
    char number[64] = {};
    const char *end;

    if (!value)
        return false;
    while (*value && nsvg__isspace(*value))
        ++value;
    end = nsvg__parseNumber(value, number, sizeof(number));
    if (end == value || number[0] == '\0')
        return false;
    result = static_cast<float>(nsvg__atof(number));
    return std::isfinite(result);
}

static bool
parse_view_box(const char *value, TextDocument &document)
{
    float values[4] = {};
    char number[64] = {};
    const char *cursor = value;

    if (!cursor)
        return false;
    for (size_t i = 0; i < 4; ++i) {
        while (*cursor && (nsvg__isspace(*cursor) || *cursor == ','))
            ++cursor;
        const char *end = nsvg__parseNumber(cursor, number, sizeof(number));
        if (end == cursor || number[0] == '\0')
            return false;
        values[i] = static_cast<float>(nsvg__atof(number));
        if (!std::isfinite(values[i]))
            return false;
        cursor = end;
    }
    if (!(values[2] > 0.0f) || !(values[3] > 0.0f))
        return false;
    document.view_min_x = values[0];
    document.view_min_y = values[1];
    document.view_width = values[2];
    document.view_height = values[3];
    document.has_view_box = true;
    return true;
}

static void
parse_preserve_aspect_ratio(const char *value, TextDocument &document)
{
    if (!value)
        return;
    std::string setting(trim(value));
    if (setting == "none") {
        document.align_type = NSVG_ALIGN_NONE;
        return;
    }
    if (setting.find("xMin") != std::string::npos)
        document.align_x = NSVG_ALIGN_MIN;
    else if (setting.find("xMax") != std::string::npos)
        document.align_x = NSVG_ALIGN_MAX;
    if (setting.find("YMin") != std::string::npos)
        document.align_y = NSVG_ALIGN_MIN;
    else if (setting.find("YMax") != std::string::npos)
        document.align_y = NSVG_ALIGN_MAX;
    document.align_type = setting.find("slice") != std::string::npos ?
        NSVG_ALIGN_SLICE : NSVG_ALIGN_MEET;
}

static void apply_property(TextStyle &style, std::string_view name,
    std::string_view value);

static void
apply_style(TextStyle &style, const char *value)
{
    std::string_view declarations(value ? value : "");
    while (!declarations.empty()) {
        size_t separator = declarations.find(';');
        if (separator == std::string_view::npos)
            separator = declarations.size();
        std::string_view declaration = declarations.substr(0, separator);
        size_t colon = declaration.find(':');
        if (colon != std::string_view::npos)
            apply_property(style, trim(declaration.substr(0, colon)),
                trim(declaration.substr(colon + 1)));
        if (separator == declarations.size())
            break;
        declarations.remove_prefix(separator + 1);
    }
}

static void
apply_property(TextStyle &style, std::string_view name, std::string_view value)
{
    std::string property(name);
    std::string setting(value);
    float parsed;

    if (property == "fill") {
        style.has_fill = setting != "none";
        if (style.has_fill)
            style.fill = nsvg__parseColor(setting.c_str());
    } else if (property == "opacity" && parse_float(setting.c_str(), parsed)) {
        style.opacity *= std::clamp(parsed, 0.0f, 1.0f);
    } else if (property == "fill-opacity" && parse_float(setting.c_str(), parsed)) {
        style.fill_opacity = std::clamp(parsed, 0.0f, 1.0f);
    } else if (property == "font-size" && parse_float(setting.c_str(), parsed) && parsed > 0.0f) {
        style.font_size = parsed;
    } else if (property == "text-anchor") {
        if (setting == "middle")
            style.anchor = TextAnchor::middle;
        else if (setting == "end")
            style.anchor = TextAnchor::end;
        else
            style.anchor = TextAnchor::start;
    } else if (property == "dominant-baseline") {
        if (setting == "central" || setting == "middle")
            style.baseline = TextBaseline::central;
        else if (setting == "hanging" || setting == "text-before-edge")
            style.baseline = TextBaseline::hanging;
        else
            style.baseline = TextBaseline::alphabetic;
    } else if (property == "display" && setting == "none") {
        style.visible = false;
    } else if (property == "visibility" && setting == "hidden") {
        style.visible = false;
    } else if (property == "transform") {
        float local[6];
        nsvg__xformIdentity(local);
        nsvg__parseTransform(local, setting.c_str());
        nsvg__xformPremultiply(style.xform, local);
    }
}

static void
apply_attributes(TextStyle &style, const char **attributes)
{
    if (!attributes)
        return;
    for (size_t i = 0; attributes[i] && attributes[i + 1]; i += 2) {
        if (BU_STR_EQUAL(attributes[i], "style"))
            apply_style(style, attributes[i + 1]);
        else
            apply_property(style, attributes[i], attributes[i + 1]);
    }
}

static const char *
attribute(const char **attributes, const char *name)
{
    if (!attributes)
        return nullptr;
    for (size_t i = 0; attributes[i] && attributes[i + 1]; i += 2) {
        if (BU_STR_EQUAL(attributes[i], name))
            return attributes[i + 1];
    }
    return nullptr;
}

static void
text_start(void *context, const char *element, const char **attributes)
{
    auto &document = *static_cast<TextDocument *>(context);
    TextStyle style = document.stack.empty() ? TextStyle() : document.stack.back().style;

    if (BU_STR_EQUAL(element, "svg")) {
        parse_view_box(attribute(attributes, "viewBox"), document);
        parse_preserve_aspect_ratio(attribute(attributes, "preserveAspectRatio"), document);
    }
    apply_attributes(style, attributes);
    if (BU_STR_EQUAL(element, "svg") || BU_STR_EQUAL(element, "g")) {
        document.stack.push_back({element, style});
        return;
    }
    if (!BU_STR_EQUAL(element, "text") || document.in_text)
        return;

    document.current = SvgText();
    document.current.style = style;
    const char *x_value = attribute(attributes, "x");
    const char *y_value = attribute(attributes, "y");
    parse_float(x_value, document.current.x);
    parse_float(y_value, document.current.y);
    document.in_text = true;
}

static void
text_end(void *context, const char *element)
{
    auto &document = *static_cast<TextDocument *>(context);

    if (BU_STR_EQUAL(element, "text") && document.in_text) {
        if (!document.current.content.empty())
            document.text.push_back(std::move(document.current));
        document.current = SvgText();
        document.in_text = false;
    }
    if ((BU_STR_EQUAL(element, "svg") || BU_STR_EQUAL(element, "g")) &&
            !document.stack.empty() && document.stack.back().name == element)
        document.stack.pop_back();
}

static void
append_utf8(std::string &output, uint32_t codepoint)
{
    if (codepoint <= 0x7f) {
        output.push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7ff) {
        output.push_back(static_cast<char>(0xc0 | (codepoint >> 6)));
        output.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
    } else if (codepoint <= 0xffff) {
        output.push_back(static_cast<char>(0xe0 | (codepoint >> 12)));
        output.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
        output.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
    } else if (codepoint <= 0x10ffff) {
        output.push_back(static_cast<char>(0xf0 | (codepoint >> 18)));
        output.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3f)));
        output.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
        output.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
    }
}

static std::string
xml_text(const char *content)
{
    std::string decoded;
    const char *cursor = content ? content : "";

    while (*cursor) {
        if (*cursor != '&') {
            decoded.push_back(*cursor++);
            continue;
        }
        const char *semicolon = std::strchr(cursor, ';');
        if (!semicolon || static_cast<size_t>(semicolon - cursor) > 12U) {
            decoded.push_back(*cursor++);
            continue;
        }
        std::string entity(cursor + 1, semicolon);
        if (entity == "amp") decoded.push_back('&');
        else if (entity == "lt") decoded.push_back('<');
        else if (entity == "gt") decoded.push_back('>');
        else if (entity == "quot") decoded.push_back('"');
        else if (entity == "apos") decoded.push_back('\'');
        else if (entity.size() > 1 && entity[0] == '#') {
            char *end = nullptr;
            int base = 10;
            const char *number = entity.c_str() + 1;
            if (*number == 'x' || *number == 'X') {
                base = 16;
                ++number;
            }
            unsigned long value = std::strtoul(number, &end, base);
            if (end && *end == '\0' && value <= 0x10ffffUL)
                append_utf8(decoded, static_cast<uint32_t>(value));
            else
                decoded.append(cursor, semicolon + 1);
        } else {
            decoded.append(cursor, semicolon + 1);
        }
        cursor = semicolon + 1;
    }
    return decoded;
}

static void
text_content(void *context, const char *content)
{
    auto &document = *static_cast<TextDocument *>(context);
    if (document.in_text)
        document.current.content += xml_text(content);
}

static uint32_t
utf8_next(const unsigned char *&cursor, const unsigned char *end)
{
    const unsigned char *start = cursor;
    size_t remaining = static_cast<size_t>(end - start);
    uint32_t codepoint;

    if (remaining == 0)
        return 0;
    if (start[0] < 0x80) {
        cursor = start + 1;
        return start[0];
    }
    if (start[0] >= 0xc2 && start[0] <= 0xdf && remaining >= 2 &&
            (start[1] & 0xc0) == 0x80) {
        cursor = start + 2;
        return (static_cast<uint32_t>(start[0] & 0x1f) << 6) |
            static_cast<uint32_t>(start[1] & 0x3f);
    }
    if (start[0] >= 0xe0 && start[0] <= 0xef && remaining >= 3 &&
            (start[1] & 0xc0) == 0x80 && (start[2] & 0xc0) == 0x80 &&
            !(start[0] == 0xe0 && start[1] < 0xa0) &&
            !(start[0] == 0xed && start[1] >= 0xa0)) {
        codepoint = (static_cast<uint32_t>(start[0] & 0x0f) << 12) |
            (static_cast<uint32_t>(start[1] & 0x3f) << 6) |
            static_cast<uint32_t>(start[2] & 0x3f);
        cursor = start + 3;
        return codepoint;
    }
    if (start[0] >= 0xf0 && start[0] <= 0xf4 && remaining >= 4 &&
            (start[1] & 0xc0) == 0x80 && (start[2] & 0xc0) == 0x80 &&
            (start[3] & 0xc0) == 0x80 &&
            !(start[0] == 0xf0 && start[1] < 0x90) &&
            !(start[0] == 0xf4 && start[1] >= 0x90)) {
        codepoint = (static_cast<uint32_t>(start[0] & 0x07) << 18) |
            (static_cast<uint32_t>(start[1] & 0x3f) << 12) |
            (static_cast<uint32_t>(start[2] & 0x3f) << 6) |
            static_cast<uint32_t>(start[3] & 0x3f);
        cursor = start + 4;
        return codepoint;
    }
    cursor = start + 1;
    return 0xfffd;
}

static float
text_width(const SvgText &text, const stt_fontinfo &font, float scale,
    size_t &glyph_count)
{
    const auto *cursor = reinterpret_cast<const unsigned char *>(text.content.data());
    const auto *end = cursor + text.content.size();
    float width = 0.0f;
    int previous = -1;

    while (cursor < end && glyph_count < ICV_SVG_MAX_GLYPHS) {
        uint32_t codepoint = utf8_next(cursor, end);
        int glyph = stt_FindGlyphIndex(&font, static_cast<int>(codepoint));
        int advance = 0;
        int bearing = 0;
        if (previous >= 0)
            width += static_cast<float>(stt_GetGlyphKernAdvance(&font, previous, glyph)) * scale;
        stt_GetGlyphHMetrics(&font, glyph, &advance, &bearing);
        width += static_cast<float>(advance) * scale;
        previous = glyph;
        ++glyph_count;
    }
    return width;
}

static void
finish_contour(NSVGparser *parser, bool &active)
{
    if (!active)
        return;
    nsvg__addPath(parser, 1);
    nsvg__resetPath(parser);
    active = false;
}

static void
append_text(NSVGparser *parser, const SvgText &text, const stt_fontinfo &font,
    const float root_xform[6], size_t &glyph_count)
{
    NSVGattrib *attributes = nsvg__getAttr(parser);
    float scale = stt_ScaleForPixelHeight(&font, text.style.font_size);
    int ascent = 0;
    int descent = 0;
    int line_gap = 0;
    float pen_x;
    float baseline = text.y;
    int previous = -1;
    const auto *cursor = reinterpret_cast<const unsigned char *>(text.content.data());
    const auto *end = cursor + text.content.size();

    if (!(scale > 0.0f) || !std::isfinite(scale) || !text.style.visible ||
            !text.style.has_fill || text.style.opacity <= 0.0f ||
            text.style.fill_opacity <= 0.0f)
        return;

    size_t measured_glyphs = glyph_count;
    float width = text_width(text, font, scale, measured_glyphs);
    if (text.style.anchor == TextAnchor::middle)
        pen_x = text.x - width * 0.5f;
    else if (text.style.anchor == TextAnchor::end)
        pen_x = text.x - width;
    else
        pen_x = text.x;

    stt_GetFontVMetrics(&font, &ascent, &descent, &line_gap);
    if (text.style.baseline == TextBaseline::central)
        baseline += static_cast<float>(ascent + descent) * scale * 0.5f;
    else if (text.style.baseline == TextBaseline::hanging)
        baseline += static_cast<float>(ascent) * scale;

    *attributes = NSVGattrib();
    nsvg__xformIdentity(attributes->xform);
    std::memcpy(attributes->xform, text.style.xform, sizeof(attributes->xform));
    nsvg__xformMultiply(attributes->xform, const_cast<float *>(root_xform));
    attributes->fillColor = text.style.fill;
    attributes->fillOpacity = text.style.fill_opacity;
    attributes->opacity = text.style.opacity;
    attributes->hasFill = 1;
    attributes->hasStroke = 0;
    attributes->fillRule = NSVG_FILLRULE_NONZERO;
    attributes->visible = 1;

    while (cursor < end && glyph_count < ICV_SVG_MAX_GLYPHS) {
        uint32_t codepoint = utf8_next(cursor, end);
        int glyph = stt_FindGlyphIndex(&font, static_cast<int>(codepoint));
        int advance = 0;
        int bearing = 0;
        stt_vertex *vertices = nullptr;
        int vertex_count;
        bool contour = false;
        float current_x = 0.0f;
        float current_y = 0.0f;

        if (previous >= 0)
            pen_x += static_cast<float>(stt_GetGlyphKernAdvance(&font, previous, glyph)) * scale;
        vertex_count = stt_GetGlyphShape(&font, glyph, &vertices);
        for (int i = 0; i < vertex_count && vertices; ++i) {
            float target_x = pen_x + static_cast<float>(vertices[i].x) * scale;
            float target_y = baseline - static_cast<float>(vertices[i].y) * scale;
            switch (vertices[i].type) {
                case STT_vmove:
                    finish_contour(parser, contour);
                    nsvg__moveTo(parser, target_x, target_y);
                    current_x = target_x;
                    current_y = target_y;
                    contour = true;
                    break;
                case STT_vline:
                    nsvg__lineTo(parser, target_x, target_y);
                    current_x = target_x;
                    current_y = target_y;
                    break;
                case STT_vcurve: {
                    float control_x = pen_x + static_cast<float>(vertices[i].cx) * scale;
                    float control_y = baseline - static_cast<float>(vertices[i].cy) * scale;
                    float control1_x = current_x + (control_x - current_x) * (2.0f / 3.0f);
                    float control1_y = current_y + (control_y - current_y) * (2.0f / 3.0f);
                    float control2_x = target_x + (control_x - target_x) * (2.0f / 3.0f);
                    float control2_y = target_y + (control_y - target_y) * (2.0f / 3.0f);
                    nsvg__cubicBezTo(parser, control1_x, control1_y,
                        control2_x, control2_y, target_x, target_y);
                    current_x = target_x;
                    current_y = target_y;
                    break;
                }
                case STT_vcubic:
                    nsvg__cubicBezTo(parser,
                        pen_x + static_cast<float>(vertices[i].cx) * scale,
                        baseline - static_cast<float>(vertices[i].cy) * scale,
                        pen_x + static_cast<float>(vertices[i].cx1) * scale,
                        baseline - static_cast<float>(vertices[i].cy1) * scale,
                        target_x, target_y);
                    current_x = target_x;
                    current_y = target_y;
                    break;
            }
        }
        finish_contour(parser, contour);
        if (vertices)
            stt_FreeShape(&font, vertices);
        stt_GetGlyphHMetrics(&font, glyph, &advance, &bearing);
        pen_x += static_cast<float>(advance) * scale;
        previous = glyph;
        ++glyph_count;
    }
    nsvg__addShape(parser);
}

static void
root_transform(const TextDocument &document, const NSVGimage &image, float transform[6])
{
    float view_width = document.has_view_box ? document.view_width : image.width;
    float view_height = document.has_view_box ? document.view_height : image.height;
    float view_x = document.has_view_box ? document.view_min_x : 0.0f;
    float view_y = document.has_view_box ? document.view_min_y : 0.0f;
    float scale_x = image.width / view_width;
    float scale_y = image.height / view_height;
    float translate_x = -view_x;
    float translate_y = -view_y;

    if (document.align_type == NSVG_ALIGN_MEET || document.align_type == NSVG_ALIGN_SLICE) {
        float uniform = document.align_type == NSVG_ALIGN_MEET ?
            std::min(scale_x, scale_y) : std::max(scale_x, scale_y);
        scale_x = scale_y = uniform;
        translate_x += nsvg__viewAlign(view_width * uniform, image.width,
            document.align_x) / uniform;
        translate_y += nsvg__viewAlign(view_height * uniform, image.height,
            document.align_y) / uniform;
    }
    transform[0] = scale_x;
    transform[1] = 0.0f;
    transform[2] = 0.0f;
    transform[3] = scale_y;
    transform[4] = translate_x * scale_x;
    transform[5] = translate_y * scale_y;
}

static bool
append_document_text(NSVGimage *image, std::vector<char> &xml)
{
    TextDocument document;
    FontResource font;
    NSVGparser *parser;
    NSVGshape *tail;
    float transform[6];
    size_t glyph_count = 0;

    nsvg__parseXML(xml.data(), text_start, text_end, text_content, &document);
    if (document.text.empty())
        return true;
    if (!font.open()) {
        bu_log("WARNING: libicv SVG reader could not load %s; text was omitted\n",
            ICV_SVG_FONT);
        return true;
    }
    parser = nsvg__createParser();
    if (!parser)
        return false;
    nsvgDelete(parser->image);
    parser->image = image;
    tail = image->shapes;
    while (tail && tail->next)
        tail = tail->next;
    parser->shapesTail = tail;
    root_transform(document, *image, transform);
    for (const auto &text : document.text) {
        append_text(parser, text, font.info, transform, glyph_count);
        if (glyph_count >= ICV_SVG_MAX_GLYPHS) {
            bu_log("WARNING: libicv SVG reader stopped after %zu text glyphs\n",
                ICV_SVG_MAX_GLYPHS);
            break;
        }
    }
    parser->image = nullptr;
    nsvg__deleteParser(parser);
    return true;
}

static icv_image_t *
svg_read_buffer(const unsigned char *buffer, size_t size)
{
    std::vector<char> graphics;
    std::vector<char> text_xml;
    std::vector<unsigned char> pixels;
    NSVGimage *svg = nullptr;
    NSVGrasterizer *rasterizer = nullptr;
    icv_image_t *image = nullptr;

    if (!buffer || size == 0 || size > ICV_SVG_MAX_INPUT_BYTES || size == SIZE_MAX)
        return nullptr;
    try {
        graphics.assign(reinterpret_cast<const char *>(buffer),
            reinterpret_cast<const char *>(buffer) + size);
        graphics.push_back('\0');
        text_xml = graphics;
        svg = nsvgParse(graphics.data(), "px", ICV_SVG_DPI);
        if (!svg || !std::isfinite(svg->width) || !std::isfinite(svg->height) ||
                !(svg->width > 0.0f) || !(svg->height > 0.0f))
            throw std::runtime_error("invalid SVG dimensions");
        size_t width = static_cast<size_t>(std::ceil(svg->width));
        size_t height = static_cast<size_t>(std::ceil(svg->height));
        if (width == 0 || height == 0 || width > ICV_SVG_MAX_DIMENSION ||
                height > ICV_SVG_MAX_DIMENSION || width > ICV_SVG_MAX_PIXELS / height)
            throw std::runtime_error("SVG dimensions exceed libicv limits");
        if (!append_document_text(svg, text_xml))
            throw std::runtime_error("could not prepare SVG text");
        pixels.resize(width * height * 4U);
        rasterizer = nsvgCreateRasterizer();
        if (!rasterizer)
            throw std::runtime_error("could not create SVG rasterizer");
        nsvgRasterize(rasterizer, svg, 0.0f, 0.0f, 1.0f, pixels.data(),
            static_cast<int>(width), static_cast<int>(height),
            static_cast<int>(width * 4U));
        image = icv_create_with_channels(width, height, ICV_COLOR_SPACE_RGB, 4);
        if (!image)
            throw std::runtime_error("could not allocate SVG image");
        for (size_t y = 0; y < height; ++y) {
            size_t target_y = height - 1U - y;
            for (size_t x = 0; x < width; ++x) {
                size_t source = (y * width + x) * 4U;
                size_t target = (target_y * width + x) * 4U;
                for (size_t channel = 0; channel < 4U; ++channel)
                    image->data[target + channel] = pixels[source + channel] / 255.0;
            }
        }
    } catch (const std::exception &error) {
        bu_log("ERROR: SVG read failed: %s\n", error.what());
        if (image) {
            icv_destroy(image);
            image = nullptr;
        }
    } catch (...) {
        bu_log("ERROR: SVG read failed\n");
        if (image) {
            icv_destroy(image);
            image = nullptr;
        }
    }
    if (rasterizer)
        nsvgDeleteRasterizer(rasterizer);
    if (svg)
        nsvgDelete(svg);
    return image;
}

} // namespace

extern "C" icv_image_t *
svg_read(FILE *fp)
{
    std::vector<unsigned char> data;
    unsigned char block[16384];

    if (!fp)
        return nullptr;
    try {
        while (!std::feof(fp)) {
            size_t count = std::fread(block, 1, sizeof(block), fp);
            if (count > ICV_SVG_MAX_INPUT_BYTES - data.size()) {
                bu_log("ERROR: SVG input exceeds the %zu byte limit\n",
                    ICV_SVG_MAX_INPUT_BYTES);
                return nullptr;
            }
            data.insert(data.end(), block, block + count);
            if (count == 0 && std::ferror(fp))
                return nullptr;
        }
    } catch (...) {
        return nullptr;
    }
    return svg_read_buffer(data.data(), data.size());
}

extern "C" icv_image_t *
svg_read_mem(const unsigned char *buffer, size_t size)
{
    return svg_read_buffer(buffer, size);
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
