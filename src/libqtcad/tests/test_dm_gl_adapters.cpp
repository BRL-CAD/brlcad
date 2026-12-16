/*                       T E S T _ D M _ G L _ A D A P T E R S . C P P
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
/** @file test_dm_gl_adapters.cpp
 * Exercise public host contexts and registered Qt standalone windows.
 */
#include "common.h"
#include <cstring>
#include <string>
#include <QApplication>
#include <QCoreApplication>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLWidget>
#include <QSurfaceFormat>
#include <QTimer>
#include "bv.h"
#include "bv/lod.h"

#include "bu/app.h"
#include "bu/env.h"
#include "bu/exit.h"
#include "bu/malloc.h"
#include "bu/str.h"
#include "dm.h"
#include "dm/extgl.h"
#ifndef DM_TEST_HOST_ONLY
#include "dm/fb_window.h"
#include "qtcad/fb_window.h"
#endif

static const int display_unavailable = 77;
static const int image_size = 64;

static void
check(bool success, const char *message)
{
    if (!success)
	bu_exit(1, "%s\n", message);
}

struct host_context {
    QOpenGLWidget *widget;
    int presentations = 0;
    bool fail_present = false;
    bool clipped_text = false;
};

static int
make_current(void *data)
{
    auto *host = static_cast<host_context *>(data);
    host->widget->makeCurrent();
    host->widget->context()->functions()->glBindFramebuffer(GL_FRAMEBUFFER,
	host->widget->defaultFramebufferObject());
    return BRLCAD_OK;
}

static int
physical_size(void *data, int *width, int *height)
{
    auto *host = static_cast<host_context *>(data);
    *width = qRound(host->widget->width() * host->widget->devicePixelRatioF());
    *height = qRound(host->widget->height() * host->widget->devicePixelRatioF());
    return BRLCAD_OK;
}

static int
present(void *data)
{
    auto *host = static_cast<host_context *>(data);
    ++host->presentations;
    return host->fail_present ? BRLCAD_ERROR : BRLCAD_OK;
}

static int
draw_string(void *data, const char *UNUSED(text), int UNUSED(size))
{
    auto *host = static_cast<host_context *>(data);
    GLboolean valid;
    GLfloat raster[4];
    glGetBooleanv(GL_CURRENT_RASTER_POSITION_VALID, &valid);
    glGetFloatv(GL_CURRENT_RASTER_POSITION, raster);
    host->clipped_text = valid && raster[0] < 0;
    return BRLCAD_OK;
}

static int
host_test()
{
    QOpenGLWidget widget;
    widget.resize(image_size, image_size);
    widget.show();
    QCoreApplication::processEvents();
    if (!widget.isValid())
	return display_unavailable;
    host_context context = {&widget};
    struct dm_extgl_context host = {
	DM_EXTGL_API, &context, make_current, physical_size, present, NULL, draw_string, NULL,
	NULL
    };
    auto invalid = host;
    invalid.api_version = 0;
    check(!dm_open(&invalid, NULL, "extgl", 0, NULL), "Invalid host API accepted");
    struct dm *dmp = dm_open(&host, NULL, "extgl", 0, NULL);
    check(dmp != NULL, "External host could not open its display manager");
    check(widget.defaultFramebufferObject() != 0, "Test has no toolkit framebuffer object");
    check(dm_set_bg(dmp, 24, 48, 72, 24, 48, 72) == BRLCAD_OK, "Background failed");
    check(dm_draw_begin(dmp) == BRLCAD_OK, "Frame begin failed");
    check(dm_set_light(dmp, 0) == BRLCAD_OK, "Flat rendering state failed");
    check(dm_set_fg(dmp, 0, 255, 0, 0, 1.0) == BRLCAD_OK, "Foreground failed");
    check(dm_draw_line_2d(dmp, -0.5, 0, 0.5, 0) == BRLCAD_OK, "Line drawing failed");
    check(dm_draw_end(dmp) == BRLCAD_OK && context.presentations > 0, "Presentation callback was not used");
    unsigned char *pixels = NULL;
    check(dm_get_display_image(dmp, &pixels, 0, 0) == BRLCAD_OK && pixels,
	"Framebuffer capture failed");
    bool green = false;
    bool background = false;
    const size_t pixel_count = (size_t)dm_get_pixel_width(dmp) * dm_get_pixel_height(dmp);
    for (size_t i = 0; i < pixel_count; ++i) {
	green = green || (pixels[i * 3] == 0 && pixels[i * 3 + 1] == 255 && pixels[i * 3 + 2] == 0);
	background = background || (pixels[i * 3] == 24 && pixels[i * 3 + 1] == 48 && pixels[i * 3 + 2] == 72);
    }
    bu_free(pixels, "host image");
    if (!green || !background)
	bu_log("Captured host pixels: green=%d background=%d\n", green, background);
    check(green && background, "Captured host drawing has incorrect pixels");
    check(dm_hud_begin(dmp) == BRLCAD_OK, "Text projection failed");
    check(dm_draw_string_2d(dmp, "partially visible", -1.05, 0, 12, 0) == BRLCAD_OK &&
	context.clipped_text, "Offscreen text origin was clipped before reaching the host");
    check(dm_hud_end(dmp) == BRLCAD_OK, "Text projection restoration failed");
    context.fail_present = true;
    check(dm_draw_end(dmp) == BRLCAD_ERROR, "Host presentation failure was ignored");
    context.fail_present = false;
    check(dm_get_fb(dmp) != NULL, "Embedded memory framebuffer failed");
    widget.resize(image_size * 2, image_size);
    QCoreApplication::processEvents();
    check(dm_configure_win(dmp, 0) == BRLCAD_OK, "Context resize failed");
    check(fb_getwidth(dm_get_fb(dmp)) == dm_get_pixel_width(dmp), "Framebuffer did not follow context resize");
    auto *platform = fb_get_platform_specific(FB_QTGL_MAGIC);
    check(platform != NULL, "Toolkit framebuffer descriptor unavailable");
    platform->data = dmp;
    struct fb *borrowed = fb_open_existing("qtgl", dm_get_pixel_width(dmp), dm_get_pixel_height(dmp), platform);
    fb_put_platform_specific(platform);
    check(borrowed && dm_get_fb(dmp) == borrowed, "Host framebuffer could not replace the owned framebuffer");
    check(dm_close(dmp) == BRLCAD_OK, "External display close failed");
    check(!fb_get_dm(borrowed), "Host framebuffer retained its closed display manager");
    check(fb_close_existing(borrowed) == BRLCAD_OK, "Host framebuffer could not close independently");
    check(widget.isValid(), "Display close destroyed its borrowed host context");
    return 0;
}

static int
providers_test()
{
    QOpenGLWidget widget;
    widget.resize(image_size, image_size);
    widget.show();
    QCoreApplication::processEvents();
    if (!widget.isValid())
	return display_unavailable;
    host_context native = {&widget};
    struct dm_extgl_context host = {
	DM_EXTGL_API, &native, make_current, physical_size, present, NULL, NULL, NULL,
	NULL
    };
    struct bview view;
    bv_init(&view, NULL);
    const char *options[] = {"attach", "-s", "64"};
    struct dm *displays[] = {
	dm_open(&host, NULL, "extgl", 0, NULL),
	dm_open(&view, NULL, "swrast", 3, options)
    };
    check(displays[0] && displays[1], "Native and OSMesa contexts could not coexist");
    const unsigned char colors[][3] = {{255, 0, 0}, {0, 0, 255}};
    const int frames = 3;
    for (int frame = 0; frame < frames; ++frame) {
	for (size_t i = 0; i < sizeof(displays) / sizeof(displays[0]); ++i) {
	    struct dm *dmp = displays[i];
	    const unsigned char *color = colors[i];
	    check(dm_make_current(dmp) == BRLCAD_OK, "Provider activation failed");
	    check(dm_set_bg(dmp, color[0], color[1], color[2], color[0], color[1], color[2]) == BRLCAD_OK,
		"Provider background failed");
	    check(dm_draw_begin(dmp) == BRLCAD_OK && dm_draw_end(dmp) == BRLCAD_OK,
		"Provider frame failed");
	    unsigned char *pixels = NULL;
	    check(dm_get_display_image(dmp, &pixels, 0, 1) == BRLCAD_OK && pixels,
		"Provider capture failed");
	    check(!memcmp(pixels, color, 3), "Native and OSMesa symbols interfered");
	    bu_free(pixels, "provider image");
	}
    }
    for (auto *dmp : displays)
	check(dm_close(dmp) == BRLCAD_OK, "Provider teardown failed");
    bv_free(&view);
    return 0;
}

#ifndef DM_TEST_HOST_ONLY
class retained_gl_widget : public QOpenGLWidget {
public:
    using QOpenGLWidget::QOpenGLWidget;
protected:
    /* Capture may ask the widget to paint again; retain the test drawing. */
    void paintGL() override {}
};

static int
recreate_test()
{
    QWidget first_parent, second_parent;
    first_parent.resize(image_size, image_size);
    second_parent.resize(image_size, image_size);
    retained_gl_widget widget(&first_parent);
    widget.setUpdateBehavior(QOpenGLWidget::PartialUpdate);
    widget.resize(image_size, image_size);
    first_parent.show();
    QCoreApplication::processEvents();
    if (!widget.isValid())
	return display_unavailable;
    struct dm *dmp = dm_open(&widget, NULL, "qtgl", 0, NULL);
    check(dmp != NULL, "Qt display manager could not open");
    struct bview view;
    bv_init(&view, NULL);
    view.dmp = dmp;
    MAT_IDN(view.gv_model2view);
    auto *line = bv_obj_get(&view, BV_LOCAL_OBJS);
    line->s_v = &view;
    line->s_type_flags |= BV_CSG_LOD;
    line->s_os->s_dmode = 0;
    point_t start = {-0.75, 0.5, 0}, end = {0.75, 0.5, 0};
    BV_ADD_VLIST(line->vlfree, &line->s_vlist, start, BV_VLIST_LINE_MOVE);
    BV_ADD_VLIST(line->vlfree, &line->s_vlist, end, BV_VLIST_LINE_DRAW);
    auto *mesh = bv_obj_get(&view, BV_LOCAL_OBJS);
    mesh->s_v = &view;
    mesh->s_type_flags |= BV_MESH_LOD;
    mesh->s_os->s_dmode = 1;
    mesh->s_os->color_override = 0;
    mesh->s_iflag = DOWN;
    line->s_iflag = DOWN;
    const unsigned char red[] = {255, 0, 0};
    const struct bv_texture texture = {1, 1, red, 1};
    mesh->s_texture = &texture;
    const point_t points[] = {{-0.5, -0.5, 0}, {0.5, -0.5, 0}, {0, 0.25, 0}};
    const point_t uvs[] = {{0, 0, 0}, {1, 0, 0}, {0.5, 1, 0}};
    const int faces[] = {0, 1, 2};
    struct bv_mesh_lod lod = {};
    lod.s = mesh;
    lod.fcnt = 1;
    lod.pcnt = 3;
    lod.points = points;
    lod.points_orig = points;
    lod.porig_cnt = 3;
    lod.faces = faces;
    lod.uvs = uvs;
    lod.face_uvs = faces;
    lod.uv_face_count = 1;
    mesh->draw_data = &lod;
    int destroyed = 0;
    const int generations = 3;
    for (int generation = 0; generation < generations; ++generation) {
	if (generation) {
	    QObject::connect(widget.context(), &QOpenGLContext::aboutToBeDestroyed,
		[&destroyed]() { ++destroyed; });
	    widget.setParent(generation % 2 ? &second_parent : &first_parent);
	    widget.parentWidget()->show();
	    widget.show();
	    QCoreApplication::processEvents();
	    check(destroyed == generation && widget.isValid(), "Qt did not recreate its context");
	    check(!line->s_dlist && !mesh->s_dlist, "Destroyed context retained cached display lists");
	}
	check(dm_draw_begin(dmp) == BRLCAD_OK, "Recreated frame begin failed");
	check(dm_set_light(dmp, 0) == BRLCAD_OK, "Recreated lighting failed");
	check(dm_loadmatrix(dmp, view.gv_model2view, 0) == BRLCAD_OK, "Recreated matrix failed");
	check(dm_loadpmatrix(dmp, view.gv_model2view) == BRLCAD_OK, "Recreated projection failed");
	check(dm_set_fg(dmp, 0, 255, 0, 0, 1) == BRLCAD_OK, "Recreated foreground failed");
	check(dm_draw_obj(dmp, line) == BRLCAD_OK && line->s_dlist, "Recreated line cache failed");
	check(dm_draw_obj(dmp, mesh) == BRLCAD_OK && mesh->s_dlist, "Recreated mesh cache failed");
	check(dm_hud_begin(dmp) == BRLCAD_OK, "Recreated HUD failed");
	check(dm_draw_string_2d(dmp, "Qt", -0.9, -0.8, 12, 0) == BRLCAD_OK, "Recreated font failed");
	check(dm_hud_end(dmp) == BRLCAD_OK, "Recreated HUD restoration failed");
	check(dm_draw_end(dmp) == BRLCAD_OK, "Recreated frame end failed");
	unsigned char *pixels = NULL;
	check(dm_get_display_image(dmp, &pixels, 0, 0) == BRLCAD_OK && pixels, "Recreated capture failed");
	bool red_pixel = false, green_pixel = false;
	const size_t count = (size_t)dm_get_pixel_width(dmp) * dm_get_pixel_height(dmp);
	for (size_t i = 0; i < count; ++i) {
	    red_pixel = red_pixel || (pixels[i * 3] == 255 && !pixels[i * 3 + 1] && !pixels[i * 3 + 2]);
	    green_pixel = green_pixel || (!pixels[i * 3] && pixels[i * 3 + 1] == 255 && !pixels[i * 3 + 2]);
	}
	bu_free(pixels, "recreated image");
	if (!red_pixel || !green_pixel)
	    bu_log("Context generation %d: red=%d green=%d\n", generation, red_pixel, green_pixel);
	check(red_pixel && green_pixel, "Recreated context lost textures or geometry");
    }
    check(dm_close(dmp) == BRLCAD_OK, "Recreated display close failed");
    check(!line->s_dlist && !mesh->s_dlist, "Display close retained cached geometry");
    mesh->draw_data = NULL;
    bv_obj_put(mesh);
    bv_obj_put(line);
    bv_free(&view);
    return 0;
}

static int
mixed_test()
{
    check(qtcad_register_fb_window_providers() == BRLCAD_OK, "Qt providers could not register");
    struct fb *windows[] = {
	fb_open("/dev/qtgl", image_size, image_size),
	fb_open("/dev/swrast", image_size, image_size)
    };
    check(windows[0] && windows[1], "Native and software windows could not coexist");
    unsigned char colors[][3] = {{255, 0, 0}, {0, 0, 255}};
    const size_t window_count = sizeof(windows) / sizeof(windows[0]);
    for (size_t i = 0; i < window_count; ++i)
	check(fb_clear(windows[i], colors[i]) == 0, "Mixed framebuffer clear failed");
    /* Alternate contexts repeatedly, freeing captures before the next frame. */
    const int frame_count = 3;
    for (int frame = 0; frame < frame_count; ++frame) {
	for (size_t i = 0; i < window_count; ++i) {
	    check(fb_poll(windows[i]) == 0, "Mixed window closed unexpectedly");
	    struct dm *display = fb_get_dm(windows[i]);
	    unsigned char *pixels = NULL;
	    check(dm_get_display_image(display, &pixels, 0, 1) == BRLCAD_OK && pixels,
		"Mixed display capture failed");
	    const size_t pixel_count = (size_t)dm_get_pixel_width(display) * dm_get_pixel_height(display);
	    bool expected_color = false;
	    for (size_t pixel = 0; pixel < pixel_count; ++pixel)
		expected_color = expected_color || !memcmp(pixels + pixel * 4, colors[i], 3);
	    bu_free(pixels, "mixed display image");
	    check(expected_color, "Native and software rendering state interfered");
	}
    }
    for (auto *window : windows)
	check(fb_close(window) == 0, "Mixed window teardown failed");
    return 0;
}

static int
standalone_test()
{
    check(dm_load_plugins() == BRLCAD_OK, "Backend discovery failed");
    check(qtcad_register_fb_window_providers() == BRLCAD_OK, "Qt providers could not register");
    struct fb *first = fb_open("/dev/swrast", image_size, image_size);
    struct fb *second = fb_open("/dev/swrast", image_size, image_size);
    check(first && second, "Standalone application could not open two windows");
    auto *application = qobject_cast<QApplication *>(QCoreApplication::instance());
    check(application != NULL, "Provider did not create a QApplication");
    QTimer::singleShot(0, application, &QApplication::closeAllWindows);
    check(fb_close(first) == 0, "First standalone window could not close");
    check(QCoreApplication::instance() == application, "First close destroyed the shared application");
    check(fb_close(second) == 0, "Second standalone window could not close");
    check(!QCoreApplication::instance(), "Standalone application was not released");
    check(fb_unregister_window_provider("swrast") == BRLCAD_OK, "Standalone windows retained their provider");
    return 0;
}

static int
window_test(const char *backend, bool explicit_registration)
{
    if (explicit_registration)
	check(qtcad_register_fb_window_providers() == BRLCAD_OK, "Qt providers could not register");
    const std::string device = std::string("/dev/") + backend;
    struct fb *fbp = fb_open(device.c_str(), image_size, image_size);
    check(fbp && fb_get_dm(fbp), "Standalone provider did not create a display manager");
    if (explicit_registration)
	check(fb_unregister_window_provider(backend) == BRLCAD_ERROR, "Live Qt provider was unregistered");
    unsigned char red[3] = {255, 0, 0};
    check(fb_clear(fbp, red) == 0, "Standalone framebuffer clear failed");
    (void)fb_poll(fbp);
    unsigned char *pixels = NULL;
    check(dm_get_display_image(fb_get_dm(fbp), &pixels, 1, 0) == BRLCAD_OK && pixels,
	"Standalone display capture failed");
    bu_free(pixels, "standalone image");
    check(fb_close(fbp) == 0, "Standalone framebuffer close failed");
    if (explicit_registration)
	check(fb_unregister_window_provider(backend) == BRLCAD_OK, "Closed Qt provider retained its window");
    return 0;
}
#endif

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 2)
	return 1;
    const bool automatic = BU_STR_EQUAL(argv[1], "autoload");
    bu_setenv("BRLCAD_NO_PLUGIN_SCAN", automatic ? "0" : "1", 1);
    bu_setenv("GED_NO_PLUGIN_SCAN", "1", 1);
#ifdef HAVE_X11_XLIB_H
    if (!getenv("DISPLAY") && !getenv("QT_QPA_PLATFORM"))
	bu_setenv("QT_QPA_PLATFORM", "offscreen", 1);
#endif
    QSurfaceFormat format;
    format.setVersion(2, 1);
    format.setProfile(QSurfaceFormat::CompatibilityProfile);
    format.setDepthBufferSize(24);
    QSurfaceFormat::setDefaultFormat(format);
#ifndef DM_TEST_HOST_ONLY
    if (BU_STR_EQUAL(argv[1], "standalone"))
	return standalone_test();
#endif
    QApplication application(argc, argv);
    if (!BU_STR_EQUAL(argv[1], "software") &&
	QGuiApplication::platformName() == "offscreen")
	return display_unavailable;
#ifndef DM_TEST_HOST_ONLY
    check(dm_load_plugins() == BRLCAD_OK, "Backend discovery failed");
#endif
    if (BU_STR_EQUAL(argv[1], "providers"))
	return providers_test();
    if (BU_STR_EQUAL(argv[1], "host"))
	return host_test();
#ifndef DM_TEST_HOST_ONLY
    if (BU_STR_EQUAL(argv[1], "software")) {
	return window_test("swrast", true);
    }
    QOpenGLWidget probe;
    probe.show();
    QCoreApplication::processEvents();
    if (!probe.isValid())
	return display_unavailable;
    if (BU_STR_EQUAL(argv[1], "recreate"))
	return recreate_test();
    if (BU_STR_EQUAL(argv[1], "mixed"))
	return mixed_test();
    return window_test("qtgl", !automatic);
#else
    return 1;
#endif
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
