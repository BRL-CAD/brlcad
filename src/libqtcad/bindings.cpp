/*                      B I N D I N G S . C P P
 * BRL-CAD
 *
 * Copyright (c) 2021-2026 United States Government as represented by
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
/** @file bindings.cpp
 * Translate Qt input and execute view actions on the receiving view.
 */
#include "common.h"

#include <QtGlobal>
#include <cmath>

#include "bn/str.h"
#include "bu/binding.h"
#include "bv/util.h"
#include "dm.h"
#include "qtcad/defines.h"
#include "bindings.h"

namespace {

constexpr int click_distance_pixels = 10;
constexpr int click_zoom_factor = 2;
constexpr double drag_scale_sensitivity = 2.0;
constexpr int wheel_step_units = 120;
/* Pixel-only touchpads report scroll distance rather than wheel detents. */
constexpr double wheel_pixels_per_step = 40.0;

struct qtcad_binding_target {
    struct bview *view;
    int mode;
    bool is_click;
};

static struct bview *
binding_view(void *target)
{
    return static_cast<qtcad_binding_target *>(target)->view;
}

static int
toggle_adc(const struct bu_binding_event *, const void *, void *target)
{
    struct bview *view = binding_view(target);
    view->gv_s->gv_adc.draw = !view->gv_s->gv_adc.draw;
    return 1;
}

static int
toggle_model_axes(const struct bu_binding_event *, const void *, void *target)
{
    struct bview *view = binding_view(target);
    view->gv_s->gv_model_axes.draw = !view->gv_s->gv_model_axes.draw;
    return 1;
}

static int
toggle_view_axes(const struct bu_binding_event *, const void *, void *target)
{
    struct bview *view = binding_view(target);
    view->gv_s->gv_view_axes.draw = !view->gv_s->gv_view_axes.draw;
    return 1;
}

static int
set_view(const struct bu_binding_event *, const void *preset, void *target)
{
    struct bview *view = binding_view(target);
    bn_decode_vect(view->gv_aet, static_cast<const char *>(preset));
    bv_mat_aet(view);
    bv_update(view);
    return 1;
}

static int
center_at(const struct bu_binding_event *event, const void *, void *target)
{
    if (!static_cast<qtcad_binding_target *>(target)->is_click)
	return 0;
    point_t keypoint = VINIT_ZERO;
    return bv_adjust(binding_view(target), event->x, event->y, keypoint, 0, BV_CENTER);
}

static int
activate_view(const struct bu_binding_event *event, const void *, void *target)
{
    if (!static_cast<qtcad_binding_target *>(target)->is_click)
	return 0;
    if (static_cast<qtcad_binding_target *>(target)->mode == BV_CENTER)
	return center_at(event, nullptr, target);
    return bv_view_zoom(binding_view(target), 1.0 / click_zoom_factor);
}

static int
zoom_in(const struct bu_binding_event *, const void *, void *target)
{
    if (!static_cast<qtcad_binding_target *>(target)->is_click ||
	static_cast<qtcad_binding_target *>(target)->mode == BV_CENTER)
	return 0;
    return bv_view_zoom(binding_view(target), click_zoom_factor);
}

static int
begin_drag(const struct bu_binding_event *, const void *, void *)
{
    return 1;
}

static int
adjust_view(const struct bu_binding_event *event, const void *registered_mode, void *target)
{
    struct bview *view = binding_view(target);
    int mode = *static_cast<const int *>(registered_mode);
    if (mode == BV_IDLE) {
	mode = static_cast<qtcad_binding_target *>(target)->mode;
	if (mode == BV_CENTER)
	    mode = BV_SCALE;
    }
    if (!event->dx && !event->dy)
	return 0;
    /* Suppress bounds work only while changing the camera.  Keeping this
     * guard on the stack avoids saved view pointers and leaves callbacks
     * enabled even when a drag is canceled or its widget is destroyed. */
    struct bounds_guard {
	struct bview *view;
	void (*callback)(struct bview *);
	explicit bounds_guard(struct bview *v) : view(v), callback(v->gv_bounds_update)
	{
	    view->gv_bounds_update = nullptr;
	}
	~bounds_guard() { view->gv_bounds_update = callback; }
    } guard(view);
    if (mode == BV_SCALE) {
	if (view->gv_height <= 0)
	    return 0;
	double dx = event->dx;
	double dy = event->dy;
	double delta = std::fabs(dx) > std::fabs(dy) ? dx : -dy;
	double factor = 1.0 + drag_scale_sensitivity * std::fabs(delta) / view->gv_height;
	return bv_view_zoom(view, delta > 0 ? factor : 1.0 / factor);
    }
    point_t center;
    MAT_DELTAS_GET_NEG(center, view->gv_center);
    return bv_adjust(view, event->dx, event->dy, center, 0, mode);
}

static int
zoom_view(const struct bu_binding_event *event, const void *, void *target)
{
    return bv_view_zoom_steps(binding_view(target), event->wheel);
}

static const struct bu_binding_action *
view_actions()
{
    static const int rotate_mode = BV_ROT;
    static const int translate_mode = BV_TRANS;
    static const int scale_mode = BV_SCALE;
    static const int current_mode = BV_IDLE;
    static const struct bu_binding_action actions[] = {
	{"view_toggle_adc", toggle_adc, nullptr},
	{"view_toggle_model_axes", toggle_model_axes, nullptr},
	{"view_toggle_view_axes", toggle_view_axes, nullptr},
	{"view_2", set_view, "35 -25 0"},
	{"view_3", set_view, "35 25 0"},
	{"view_4", set_view, "45 45 0"},
	{"view_5", set_view, "145 25 0"},
	{"view_6", set_view, "215 25 0"},
	{"view_7", set_view, "325 25 0"},
	{"view_front", set_view, "0 0 0"},
	{"view_top", set_view, "270 90 0"},
	{"view_bottom", set_view, "270 -90 0"},
	{"view_left", set_view, "90 0 0"},
	{"view_rear", set_view, "180 0 0"},
	{"view_right", set_view, "270 0 0"},
	{"view_begin_drag", begin_drag, nullptr},
	{"view_activate", activate_view, nullptr},
	{"view_zoom_in", zoom_in, nullptr},
	{"view_center_at", center_at, nullptr},
	{"view_rotate", adjust_view, &rotate_mode},
	{"view_translate", adjust_view, &translate_mode},
	{"view_scale", adjust_view, &scale_mode},
	{"view_adjust", adjust_view, &current_mode},
	{"view_zoom", zoom_view, nullptr},
	{nullptr, nullptr, nullptr}
    };
    return actions;
}

static unsigned int
qt_modifiers(Qt::KeyboardModifiers modifiers)
{
    return (modifiers.testFlag(Qt::ShiftModifier) ? BU_BINDING_MOD_SHIFT : 0) |
	(modifiers.testFlag(Qt::ControlModifier) ? BU_BINDING_MOD_CONTROL : 0) |
	(modifiers.testFlag(Qt::AltModifier) ? BU_BINDING_MOD_ALT : 0) |
	(modifiers.testFlag(Qt::MetaModifier) ? BU_BINDING_MOD_META : 0);
}

static int
qt_button(Qt::MouseButton button)
{
    switch (button) {
	case Qt::LeftButton: return BU_BINDING_BUTTON_LEFT;
	case Qt::MiddleButton: return BU_BINDING_BUTTON_MIDDLE;
	case Qt::RightButton: return BU_BINDING_BUTTON_RIGHT;
	case Qt::BackButton: return BU_BINDING_BUTTON_BACK;
	case Qt::ForwardButton: return BU_BINDING_BUTTON_FORWARD;
	default: return BU_BINDING_NO_BUTTON;
    }
}

static QPointF
qt_position(const QMouseEvent *event)
{
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    return event->localPos();
#else
    return event->position();
#endif
}

static QString
qt_key(const QKeyEvent *event)
{
    switch (event->key()) {
	case Qt::Key_Escape: return "Escape";
	case Qt::Key_Return: case Qt::Key_Enter: return "Enter";
	case Qt::Key_Left: return "ArrowLeft";
	case Qt::Key_Right: return "ArrowRight";
	case Qt::Key_Up: return "ArrowUp";
	case Qt::Key_Down: return "ArrowDown";
	case Qt::Key_Backspace: return "Backspace";
	case Qt::Key_Delete: return "Delete";
	case Qt::Key_Tab: return "Tab";
	case Qt::Key_Home: return "Home";
	case Qt::Key_End: return "End";
	case Qt::Key_PageUp: return "PageUp";
	case Qt::Key_PageDown: return "PageDown";
	default: break;
    }
    if (event->key() >= Qt::Key_F1 && event->key() <= Qt::Key_F35)
	return QString("F%1").arg(event->key() - Qt::Key_F1 + 1);
    if (event->key() >= Qt::Key_Space && event->key() <= Qt::Key_AsciiTilde)
	return QString(QChar(event->key()));
    return event->text();
}

static int
dispatch_view(struct bview *view, int mode, struct bu_binding_event &event, const QInputEvent *native, bool is_click = true)
{
    event.modifiers = qt_modifiers(native->modifiers());
    qtcad_binding_target target = {view, mode, is_click};
    int handled = bu_binding_process_event(dm_binding_set(), "dm", &event, view_actions(), &target);
    if (handled < 0)
	bu_log("Qt view binding dispatch failed\n");
    return handled > 0 ? 1 : 0;
}

} // namespace

extern "C" QTCAD_EXPORT int
qtcad_load_bindings(const char *path)
{
    return bu_binding_load(dm_binding_set(), path, BU_BINDING_USER);
}

static int
key_event(struct bview *view, QKeyEvent *native, enum bu_binding_event_type type)
{
    if (!view)
	return 0;
    QByteArray key = qt_key(native).toUtf8();
    if (key.isEmpty())
	return 0;
    struct bu_binding_event event = BU_BINDING_EVENT_INIT;
    event.type = type;
    event.key = key.constData();
    return dispatch_view(view, BV_IDLE, event, native);
}

int
CADkeyPressEvent(struct bview *view, int UNUSED(x_prev), int UNUSED(y_prev), QKeyEvent *native)
{
    QTCAD_EVENT("keyPress", 1);
    return key_event(view, native, BU_BINDING_KEY_PRESS);
}

int
CADkeyReleaseEvent(struct bview *view, QKeyEvent *native)
{
    QTCAD_EVENT("keyRelease", 1);
    return key_event(view, native, BU_BINDING_KEY_RELEASE);
}

int
CADmousePressEvent(struct bview *view, int UNUSED(x_prev), int UNUSED(y_prev), QMouseEvent *native)
{
    QTCAD_EVENT("mousePress", 1);
    if (!view)
	return 0;
    struct bu_binding_event event = BU_BINDING_EVENT_INIT;
    event.type = BU_BINDING_MOUSE_PRESS;
    event.button = qt_button(native->button());
    event.x = static_cast<int>(qt_position(native).x());
    event.y = static_cast<int>(qt_position(native).y());
    return dispatch_view(view, BV_IDLE, event, native);
}

bool
CADmouseIsClick(double x_press, double y_press, const QMouseEvent *native)
{
    QPointF position = qt_position(native);
    return std::fabs(position.x() - x_press) <= click_distance_pixels &&
	std::fabs(position.y() - y_press) <= click_distance_pixels;
}

int
CADmouseReleaseEvent(struct bview *view, bool is_click, QMouseEvent *native, int mode)
{
    QTCAD_EVENT("mouseRelease", 1);
    if (!view)
	return 0;
    if (view->gv_bounds_update)
	view->gv_bounds_update(view);
    QPointF position = qt_position(native);
    struct bu_binding_event event = BU_BINDING_EVENT_INIT;
    event.type = BU_BINDING_MOUSE_RELEASE;
    event.button = qt_button(native->button());
    event.x = static_cast<int>(position.x());
    event.y = static_cast<int>(position.y());
    return dispatch_view(view, mode, event, native, is_click);
}

int
CADmouseMoveEvent(struct bview *view, int x_prev, int y_prev, QMouseEvent *native, int mode)
{
    QTCAD_EVENT("mouseMove", 2);
    if (!view || x_prev == -INT_MAX || native->buttons() == Qt::NoButton)
	return 0;
    struct bu_binding_event event = BU_BINDING_EVENT_INIT;
    event.type = BU_BINDING_MOUSE_MOVE;
    event.x = static_cast<int>(qt_position(native).x());
    event.y = static_cast<int>(qt_position(native).y());
    event.dx = event.x - x_prev;
    event.dy = event.y - y_prev;
    static const Qt::MouseButton buttons[] = {
	Qt::LeftButton, Qt::MiddleButton, Qt::RightButton, Qt::BackButton, Qt::ForwardButton
    };
    for (Qt::MouseButton button : buttons) {
	if (!native->buttons().testFlag(button))
	    continue;
	event.button = qt_button(button);
	if (dispatch_view(view, mode, event, native))
	    return 1;
    }
    return 0;
}

int
CADwheelEvent(struct bview *view, QWheelEvent *native)
{
    QTCAD_EVENT("mouseWheel", 1);
    if (!view)
	return 0;
    struct bu_binding_event event = BU_BINDING_EVENT_INIT;
    event.type = BU_BINDING_MOUSE_WHEEL;
    event.wheel = native->angleDelta().y() ? static_cast<double>(native->angleDelta().y()) / wheel_step_units :
	static_cast<double>(native->pixelDelta().y()) / wheel_pixels_per_step;
    return dispatch_view(view, BV_IDLE, event, native);
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
