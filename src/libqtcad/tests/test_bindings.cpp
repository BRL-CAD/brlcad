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

#include <QCoreApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QWheelEvent>
#include <stdexcept>

#include "bu/app.h"
#include "bu/log.h"
#include "bv/util.h"
#include "dm.h"
#include "../bindings.h"

namespace {

constexpr double scale_tolerance = 1e-9;

static void
check(bool condition, const char *message)
{
    if (!condition)
	throw std::runtime_error(message);
}

struct owned_view {
    struct bview view = {};
    owned_view()
    {
	bv_init(&view, nullptr);
	view.gv_width = 640;
	view.gv_height = 480;
    }
    ~owned_view() { bv_free(&view); }
};

static void
run()
{
    owned_view first;
    owned_view second;
    QKeyEvent rear(QEvent::KeyPress, Qt::Key_R, Qt::ShiftModifier, "R");
    check(CADkeyPressEvent(&first.view, 0, 0, &rear) == 1 &&
	NEAR_EQUAL(first.view.gv_aet[0], 180.0, SMALL_FASTF), "Qt Shift+R did not select rear view");
    QKeyEvent right(QEvent::KeyPress, Qt::Key_R, Qt::NoModifier, "r");
    check(CADkeyPressEvent(&second.view, 0, 0, &right) == 1 &&
	NEAR_EQUAL(second.view.gv_aet[0], 270.0, SMALL_FASTF) &&
	NEAR_EQUAL(first.view.gv_aet[0], 180.0, SMALL_FASTF), "Qt handler changed a different view");
    const char *custom = R"({"contexts":{"dm":{"bindings":[
        {"match":{"type":"key-press","key":"\""},"action":"view_toggle_adc"},
	{"match":{"type":"key-press","key":"ArrowLeft"},"action":"view_toggle_view_axes"},
	{"match":{"type":"mouse-release","button":0},"action":"view_zoom_in"}
    ]}}})";
    check(bu_binding_load_str(dm_binding_set(), custom, BU_BINDING_USER) == 0, "Qt override load failed");
    int adc_before = first.view.gv_s->gv_adc.draw;
    QKeyEvent quote(QEvent::KeyPress, Qt::Key_QuoteDbl, Qt::NoModifier, "\"");
    check(CADkeyPressEvent(&first.view, 0, 0, &quote) == 1 && first.view.gv_s->gv_adc.draw != adc_before,
	"quoted key failed in adapter");
    int axes_before = first.view.gv_s->gv_view_axes.draw;
    QKeyEvent left(QEvent::KeyPress, Qt::Key_Left, Qt::NoModifier);
    check(CADkeyPressEvent(&first.view, 0, 0, &left) == 1 && first.view.gv_s->gv_view_axes.draw != axes_before,
	"Qt key name was not normalized");
    double scale_before = first.view.gv_scale;
    const QPointF pointer(20, 30);
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    QMouseEvent release(QEvent::MouseButtonRelease, pointer, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
#else
    QMouseEvent release(QEvent::MouseButtonRelease, pointer, pointer, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
#endif
    check(CADmouseIsClick(pointer.x(), pointer.y(), &release), "stationary pointer failed click detection");
    check(!CADmouseIsClick(0, 0, &release), "distant pointer passed click detection");
    check(CADmouseReleaseEvent(&first.view, true, &release, BV_IDLE) == 1 &&
	NEAR_EQUAL(first.view.gv_scale, scale_before / 2.0, scale_tolerance),
	"rebound left release used its original button operation");
    scale_before = first.view.gv_scale;
    check(CADmouseReleaseEvent(&first.view, false, &release, BV_IDLE) == 0 &&
	NEAR_EQUAL(first.view.gv_scale, scale_before, scale_tolerance), "drag release was treated as a click");
    const char *drag_bindings = R"({"contexts":{"dm":{"bindings":[
	{"match":{"type":"mouse-move","button":2},"action":"view_rotate"},
	{"match":{"type":"mouse-release","button":2},"action":"view_toggle_adc"},
	{"match":{"type":"key-release","key":"ArrowLeft"},"action":"view_toggle_view_axes"},
	{"match":{"type":"key-press","key":"\ud83d\ude00"},"action":"view_toggle_adc"}
    ]}}})";
    check(bu_binding_load_str(dm_binding_set(), drag_bindings, BU_BINDING_USER) == 0, "drag override load failed");
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    QMouseEvent drag(QEvent::MouseMove, pointer, Qt::NoButton, Qt::RightButton, Qt::NoModifier);
    QMouseEvent end_drag(QEvent::MouseButtonRelease, pointer, Qt::RightButton, Qt::NoButton, Qt::NoModifier);
#else
    QMouseEvent drag(QEvent::MouseMove, pointer, pointer, Qt::NoButton, Qt::RightButton, Qt::NoModifier);
    QMouseEvent end_drag(QEvent::MouseButtonRelease, pointer, pointer, Qt::RightButton, Qt::NoButton, Qt::NoModifier);
#endif
    check(CADmouseMoveEvent(&first.view, 0, 0, &drag, BV_ROT) == 1, "rebound right-button drag was discarded");
    adc_before = first.view.gv_s->gv_adc.draw;
    check(CADmouseReleaseEvent(&first.view, false, &end_drag, BV_IDLE) == 1 &&
	first.view.gv_s->gv_adc.draw != adc_before, "non-click release binding was discarded after a drag");
    QKeyEvent key_release(QEvent::KeyRelease, Qt::Key_Left, Qt::NoModifier);
    axes_before = first.view.gv_s->gv_view_axes.draw;
    check(CADkeyReleaseEvent(&first.view, &key_release) == 1 && first.view.gv_s->gv_view_axes.draw != axes_before,
	"key-release binding was not delivered");
    QKeyEvent unicode(QEvent::KeyPress, Qt::Key_unknown, Qt::NoModifier, QString::fromUtf8("\xf0\x9f\x98\x80"));
    adc_before = first.view.gv_s->gv_adc.draw;
    check(CADkeyPressEvent(&first.view, 0, 0, &unicode) == 1 && first.view.gv_s->gv_adc.draw != adc_before,
	"Unicode key was truncated or renamed");
    QWheelEvent wheel(pointer, pointer, QPoint(), QPoint(0, 840), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    scale_before = first.view.gv_scale;
    check(CADwheelEvent(&first.view, &wheel) == 1 && first.view.gv_scale > BV_MINVIEWSCALE &&
	NEAR_EQUAL(first.view.gv_scale, scale_before * pow(0.85, 7.0), scale_tolerance), "large wheel input collapsed the camera");
    QWheelEvent inverse(pointer, pointer, QPoint(), QPoint(0, -840), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    check(CADwheelEvent(&first.view, &inverse) == 1 && NEAR_EQUAL(first.view.gv_scale, scale_before, scale_tolerance),
	"opposite Qt wheel input did not restore the scale");
    QWheelEvent fraction(pointer, pointer, QPoint(), QPoint(0, 30), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    check(CADwheelEvent(&first.view, &fraction) == 1 &&
	NEAR_EQUAL(first.view.gv_scale, scale_before * pow(0.85, 0.25), scale_tolerance), "fractional wheel input was rounded away");
    scale_before = first.view.gv_scale;
    QWheelEvent pixels(pointer, pointer, QPoint(0, 10), QPoint(), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    check(CADwheelEvent(&first.view, &pixels) == 1 &&
	NEAR_EQUAL(first.view.gv_scale, scale_before * pow(0.85, 0.25), scale_tolerance), "pixel-only touchpad input was discarded");


}

} // namespace

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    QCoreApplication application(argc, argv);
    try {
	run();
	return 0;
    } catch (const std::exception &error) {
	bu_log("Qt binding regression: %s\n", error.what());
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
