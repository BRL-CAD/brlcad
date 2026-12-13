/*                 B I N D I N G S . C P P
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

#include <QApplication>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QSurfaceFormat>
#include <QtTest/QTest>
#include <memory>
#include <stdexcept>

#include "bu/app.h"
#include "bu/env.h"
#include "bu/log.h"
#include "bv/util.h"
#include "dm.h"
#include "qtcad/QgSW.h"
#include "qtcad/QgView.h"
#ifdef BRLCAD_OPENGL
#include "qtcad/QgGL.h"
#endif

namespace {

constexpr int window_width = 640;
constexpr int window_height = 480;
constexpr int expose_timeout_ms = 5000;
constexpr double camera_tolerance = 1e-9;

static int bounds_updates;
static void update_bounds(struct bview *) { ++bounds_updates; }
static void check(bool value, const char *message) { if (!value) throw std::runtime_error(message); }

struct owned_view {
    struct bview view = {};
    owned_view() { bv_init(&view, nullptr); }
    ~owned_view() { bv_free(&view); }
};

class input_parent : public QWidget {
public:
    int unhandled_keys = 0;
protected:
    void keyPressEvent(QKeyEvent *event) override
    {
	++unhandled_keys;
	QWidget::keyPressEvent(event);
    }
};

static void
mouse(QWidget *widget, QEvent::Type type, const QPointF &position, Qt::MouseButton button, Qt::MouseButtons buttons)
{
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    QMouseEvent event(type, position, button, buttons, Qt::NoModifier);
#else
    QMouseEvent event(type, position, position, button, buttons, Qt::NoModifier);
#endif
    QApplication::sendEvent(widget, &event);
}

static void
expose(QWidget *widget)
{
    widget->show();
    check(QTest::qWaitForWindowExposed(widget, expose_timeout_ms), "test window was not exposed");
    QApplication::processEvents();
}

template <typename Canvas>
static void
exercise_canvas()
{
    owned_view external;
    input_parent parent;
    parent.resize(window_width, window_height);
    auto canvas = std::make_unique<Canvas>(&parent);
    canvas->setGeometry(0, 0, window_width, window_height);
    canvas->v = &external.view;
    expose(&parent);
    check(canvas->dmp != nullptr, "canvas backend did not initialize");

    const char *document = R"({"contexts":{"dm":{"bindings":[
	{"match":{"type":"mouse-release","button":0},"action":"view_zoom_in"},
	{"match":{"type":"mouse-move","button":2},"action":"view_rotate"},
	{"match":{"type":"mouse-release","button":2},"action":"view_toggle_adc"},
	{"match":{"type":"key-release","key":"ArrowLeft"},"action":"view_toggle_view_axes"}
    ]}}})";
    check(bu_binding_load_str(dm_binding_set(), document, BU_BINDING_USER) == 0, "widget override load failed");
    QKeyEvent rear(QEvent::KeyPress, Qt::Key_R, Qt::ShiftModifier, "R");
    QApplication::sendEvent(canvas.get(), &rear);
    check(rear.isAccepted() && parent.unhandled_keys == 0 &&
	NEAR_EQUAL(external.view.gv_aet[0], 180.0, camera_tolerance), "handled key propagated to the parent");

    external.view.gv_bounds_update = update_bounds;
    bounds_updates = 0;
    mouse(canvas.get(), QEvent::MouseButtonPress, QPointF(20, 30), Qt::RightButton, Qt::RightButton);
    mouse(canvas.get(), QEvent::MouseMove, QPointF(100, 80), Qt::NoButton, Qt::RightButton);
    check(external.view.gv_bounds_update == update_bounds && bounds_updates == 0,
	"drag retained a disabled bounds callback beyond dispatch");
    check(!NEAR_EQUAL(external.view.gv_aet[0], 180.0, camera_tolerance), "first right-button movement was discarded");
    int adc_before = external.view.gv_s->gv_adc.draw;
    mouse(canvas.get(), QEvent::MouseButtonRelease, QPointF(100, 80), Qt::RightButton, Qt::NoButton);
    check(external.view.gv_s->gv_adc.draw != adc_before && bounds_updates > 0,
	"drag release was not delivered or did not refresh bounds");

    const QPointF origin(20, 30);
    mouse(canvas.get(), QEvent::MouseButtonPress, origin, Qt::LeftButton, Qt::LeftButton);
    mouse(canvas.get(), QEvent::MouseMove, QPointF(100, 80), Qt::NoButton, Qt::LeftButton);
    mouse(canvas.get(), QEvent::MouseMove, origin, Qt::NoButton, Qt::LeftButton);
    double scale_before = external.view.gv_scale;
    mouse(canvas.get(), QEvent::MouseButtonRelease, origin, Qt::LeftButton, Qt::NoButton);
    check(NEAR_EQUAL(external.view.gv_scale, scale_before, camera_tolerance),
	"drag returning to its origin was treated as a click");
    mouse(canvas.get(), QEvent::MouseButtonPress, origin, Qt::LeftButton, Qt::LeftButton);
    mouse(canvas.get(), QEvent::MouseButtonRelease, origin, Qt::LeftButton, Qt::NoButton);
    check(NEAR_EQUAL(external.view.gv_scale, scale_before / 2.0, camera_tolerance),
	"new click retained the previous gesture's drag state");

    mouse(canvas.get(), QEvent::MouseButtonPress, QPointF(20, 30), Qt::RightButton, Qt::RightButton);
    mouse(canvas.get(), QEvent::MouseMove, QPointF(100, 80), Qt::NoButton, Qt::RightButton);
    QFocusEvent focus_out(QEvent::FocusOut);
    QApplication::sendEvent(canvas.get(), &focus_out);
    mat_t rotation;
    MAT_COPY(rotation, external.view.gv_rotation);
    mouse(canvas.get(), QEvent::MouseMove, QPointF(150, 120), Qt::NoButton, Qt::RightButton);
    for (int i = 0; i < 16; ++i)
	check(NEAR_EQUAL(rotation[i], external.view.gv_rotation[i], camera_tolerance), "canceled drag resumed without a press");
    check(external.view.gv_bounds_update == update_bounds, "focus loss left the bounds callback disabled");

    mouse(canvas.get(), QEvent::MouseButtonPress, QPointF(20, 30), Qt::RightButton, Qt::RightButton);
    mouse(canvas.get(), QEvent::MouseMove, QPointF(100, 80), Qt::NoButton, Qt::RightButton);
    canvas.reset();
    check(external.view.dmp == nullptr, "destroyed canvas left a dangling display manager");
    check(external.view.gv_bounds_update == update_bounds, "destroyed canvas retained a drag callback");
    bounds_updates = 0;
    bv_update(&external.view);
    check(bounds_updates == 1, "external view did not survive canvas destruction");
}

static void
exercise_view_switch(QgViewType type)
{
    owned_view first;
    owned_view second;
    auto widget = std::make_unique<QgView>(nullptr, type);
    widget->resize(window_width, window_height);
    widget->set_view(&first.view);
    expose(widget.get());
    struct dm *backend = widget->dmp();
    check(backend && first.view.dmp == backend, "initial view did not acquire its display manager");
    widget->set_view(&first.view);
    check(first.view.dmp == backend, "reselecting a view lost its display manager");
    widget->set_view(&second.view);
    check(first.view.dmp == nullptr && second.view.dmp == backend,
	"switching views retained the old display manager association");
    check(dm_get_ctx(backend) != &first.view, "backend retained the detached view as its context");
    widget->resize(window_height, window_width);
    QApplication::processEvents();
    if (type == QgViewType::SW)
	check(dm_get_width(backend) == second.view.gv_width && dm_get_height(backend) == second.view.gv_height,
	    "backend dimensions did not follow the replacement view");
    widget->set_view(nullptr);
    check(second.view.dmp == nullptr, "detaching a view retained its display manager association");
    widget->resize(window_width, window_height);
    QApplication::processEvents();
    widget->set_view(&first.view);
    if (type == QgViewType::SW)
	check(first.view.gv_width == second.view.gv_height && first.view.gv_height == second.view.gv_width,
	    "reattached view retained dimensions from before the resize");

    auto other_widget = std::make_unique<QgView>(nullptr, type);
    other_widget->resize(window_width, window_height);
    other_widget->set_view(&second.view);
    expose(other_widget.get());
    struct dm *other_backend = other_widget->dmp();
    check(other_backend && other_backend != backend, "second display manager did not initialize");
    other_widget->set_view(&first.view);
    widget->set_view(&second.view);
    check(first.view.dmp == other_backend, "switching views cleared another display manager's association");
    other_widget->set_view(&second.view);
    widget.reset();
    check(second.view.dmp == other_backend, "destroyed canvas cleared another display manager's association");
    other_widget.reset();
    check(second.view.dmp == nullptr, "destroyed view widget left a dangling display manager");
}

} // namespace

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
#ifdef HAVE_X11_XLIB_H
    if (!getenv("DISPLAY") && !getenv("WAYLAND_DISPLAY") && !getenv("QT_QPA_PLATFORM"))
	bu_setenv("QT_QPA_PLATFORM", "offscreen", 1);
#endif
    QSurfaceFormat format;
    format.setVersion(2, 1);
    format.setProfile(QSurfaceFormat::CompatibilityProfile);
    format.setDepthBufferSize(24);
    QSurfaceFormat::setDefaultFormat(format);
    QApplication app(argc, argv);
    if (QGuiApplication::platformName() == "offscreen" || QGuiApplication::platformName() == "minimal")
	return 77;
    try {
	exercise_canvas<QgSW>();
	exercise_view_switch(QgViewType::SW);
#ifdef BRLCAD_OPENGL
	exercise_canvas<QgGL>();
	exercise_view_switch(QgViewType::GL);
#endif
	return 0;
    } catch (const std::exception &error) {
	bu_log("Qt binding widget regression: %s\n", error.what());
	return 1;
    }
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
