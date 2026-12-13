/*                      Q G G L . C P P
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
/** @file QgGL.cpp
 *
 * Use a QOpenGLWidget to display libdm drawing content.
 *
 */

#include "common.h"

#include <QOpenGLWidget>
#include <QtGlobal>

extern "C" {
#include "bu/malloc.h"
}
#include "bindings.h"
#include "canvas.h"
#include "qtcad/QgGL.h"

// FROM MGED
#define XMIN            (-2048)
#define XMAX            (2047)
#define YMIN            (-2048)
#define YMAX            (2047)

// from BV_MIN and BV_MAX
#define QTGL_ZMIN -2048
#define QTGL_ZMAX 2047

QgGL::QgGL(QWidget *parent, struct fb *fbp)
    : QOpenGLWidget(parent), ifp(fbp)
{
    setProperty("qgTestCanvas", true);

    // Provide a view specific to this widget - set gedp->ged_gvp to v
    // if this is the current view
    BU_GET(local_v, struct bview);
    bv_init(local_v, NULL);
    bu_vls_sprintf(&local_v->gv_name, "qtgl");
    v = local_v;

    // We can't initialize dmp successfully until more of the OpenGL
    // initialization is complete
    dmp = NULL;

    // If we weren't supplied with a framebuffer, allocate one.
    // We don't open it until we have the dmp.
    if (!ifp) {
	ifp = fb_raw("qtgl");
	fb_set_standalone(ifp, 0);
    }

    // This is an important Qt setting for interactivity - it allowing key
    // bindings to propagate to this widget and trigger actions such as
    // resolution scaling, rotation, etc.
    setFocusPolicy(Qt::WheelFocus);
}

QgGL::~QgGL()
{
    qtcad_set_canvas_view(this, nullptr);
    if (ifp && !fb_get_standalone(ifp)) {
	fb_close_existing(ifp);
    }
    if (dmp)
	dm_close(dmp);
    /* Shared view settings belong to the model, not this canvas. */
    local_v->gv_s = &local_v->gv_ls;
    bv_free(local_v);
    BU_PUT(local_v, struct bview);
}


void QgGL::paintGL()
{
    int w = width();
    int h = height();
    // Zero size == nothing to do
    if (!w || !h)
	return;

    if (!m_init) {

	if (!dmp) {

	    // This is needed so we can work with Qt's OpenGL widget
	    // using standard OpenGL functions.
	    initializeOpenGLFunctions();

	    // Do the standard libdm attach to get our rendering backend.
	    const char *acmd = "attach";
	    dmp = dm_open((void *)this, NULL, "qtgl", 1, &acmd);
	    if (!dmp)
		return;

	    // If we have a framebuffer, now we can open it
	    if (ifp) {
		struct fb_platform_specific *fbps = fb_get_platform_specific(FB_QTGL_MAGIC);
		fbps->data = (void *)dmp;
		fb_setup_existing(ifp, dm_get_width(dmp), dm_get_height(dmp), fbps);
		fb_put_platform_specific(fbps);
	    }

	    dm_set_pathname(dmp, "QTDM");
	}

	// QTGL_ZMIN and QTGL_ZMAX are historical - need better
	// documentation on why those specific values are used.
	//fastf_t windowbounds[6] = { XMIN, XMAX, YMIN, YMAX, QTGL_ZMIN, QTGL_ZMAX };
	fastf_t windowbounds[6] = { -1, 1, -1, 1, QTGL_ZMIN, QTGL_ZMAX };
	dm_set_win_bounds(dmp, windowbounds);

	if (v) {
	    // Let the view know it now has an associated display manager
	    v->dmp = dmp;

	    // View interaction coordinates use Qt's device-independent pixels.
	    v->gv_width = width();
	    v->gv_height = height();
	}

	// If we have a ptbl defining the current dm set and/or an unset
	// pointer to indicate the current dm, go ahead and set them.
	if (dm_set)
	    bu_ptbl_ins_unique(dm_set, (long int *)dmp);

	// Ready to go
	m_init = true;
	emit init_done();
    }

    if (!m_init || !dmp || !v)
	return;

    // Re-draw the background to clear any previous drawing
    unsigned char *dm_bg1;
    unsigned char *dm_bg2;
    dm_get_bg(&dm_bg1, &dm_bg2, dmp);
    dm_set_bg(dmp, dm_bg1[0], dm_bg1[1], dm_bg1[2], dm_bg2[0], dm_bg2[1], dm_bg2[2]);

    // Go ahead and set the flag, but (unlike the rendering thread
    // implementation) we need to do the draw routine every time in paintGL, or
    // we end up with unrendered frames.
    dm_set_dirty(dmp, 0);
    dm_draw_objs(v, draw_custom, draw_udata);
    dm_draw_end(dmp);
}

void QgGL::resizeGL(int, int)
{
    if (!dmp || !v)
	return;
    dm_configure_win(dmp, 0);
    v->gv_width = width();
    v->gv_height = height();
    if (ifp) {
	fb_configure_window(ifp, dm_get_width(dmp), dm_get_height(dmp));
    }
    if (dmp)
	dm_set_dirty(dmp, 1);
    emit changed();
}

void QgGL::need_update()
{
    bv_log(4, "QgGL::need_update");
    QTCAD_SLOT("QgGL::need_update", 1);
    if (!dmp)
	return;
    dm_set_dirty(dmp, 1);
    update();
}

void
QgGL::cancelInteraction()
{
    x_prev = -INT_MAX;
    y_prev = -INT_MAX;
    x_press_pos = -INT_MAX;
    y_press_pos = -INT_MAX;
    mouse_dragged = false;
}

bool
QgGL::event(QEvent *native)
{
    switch (native->type()) {
	case QEvent::FocusOut:
	case QEvent::WindowDeactivate:
	case QEvent::Hide:
	case QEvent::UngrabMouse:
	    cancelInteraction();
	    break;
	default:
	    break;
    }
    return QOpenGLWidget::event(native);
}

void
QgGL::keyPressEvent(QKeyEvent *native)
{
    if (dmp && v && current && use_default_keybindings) {
	v->gv_width = width();
	v->gv_height = height();
	if (CADkeyPressEvent(v, x_prev, y_prev, native)) {
	    dm_set_dirty(dmp, 1);
	    update();
	    emit changed();
	    native->accept();
	    return;
	}
    }
    QOpenGLWidget::keyPressEvent(native);
}

void
QgGL::keyReleaseEvent(QKeyEvent *native)
{
    if (dmp && v && current && use_default_keybindings && CADkeyReleaseEvent(v, native)) {
	dm_set_dirty(dmp, 1);
	update();
	emit changed();
	native->accept();
	return;
    }
    QOpenGLWidget::keyReleaseEvent(native);
}

void
QgGL::mousePressEvent(QMouseEvent *native)
{
    if (dmp && v && current && use_default_mousebindings) {
	v->gv_width = width();
	v->gv_height = height();
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
	QPointF position = native->localPos();
#else
	QPointF position = native->position();
#endif
	x_press_pos = position.x();
	y_press_pos = position.y();
	mouse_dragged = false;
	x_prev = static_cast<int>(position.x());
	y_prev = static_cast<int>(position.y());
	if (CADmousePressEvent(v, x_prev, y_prev, native)) {
	    dm_set_dirty(dmp, 1);
	    update();
	    emit changed();
	    native->accept();
	    return;
	}
    }
    QOpenGLWidget::mousePressEvent(native);
}

void
QgGL::mouseReleaseEvent(QMouseEvent *native)
{
    int handled = 0;
    if (dmp && v && current && use_default_mousebindings) {
	bool is_click = !mouse_dragged && CADmouseIsClick(x_press_pos, y_press_pos, native);
	handled = CADmouseReleaseEvent(v, is_click, native, lmouse_mode);
    }
    if (native->buttons() == Qt::NoButton)
	cancelInteraction();
    if (handled) {
	dm_set_dirty(dmp, 1);
	update();
	emit changed();
	native->accept();
	return;
    }
    QOpenGLWidget::mouseReleaseEvent(native);
}

void
QgGL::mouseMoveEvent(QMouseEvent *native)
{
    if (dmp && v && current && use_default_mousebindings) {
	v->gv_width = width();
	v->gv_height = height();
	if (x_prev == -INT_MAX) {
	    QOpenGLWidget::mouseMoveEvent(native);
	    return;
	}
	mouse_dragged = mouse_dragged || !CADmouseIsClick(x_press_pos, y_press_pos, native);
	int handled = CADmouseMoveEvent(v, x_prev, y_prev, native, lmouse_mode);
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
	QPointF position = native->localPos();
#else
	QPointF position = native->position();
#endif
	x_prev = static_cast<int>(position.x());
	y_prev = static_cast<int>(position.y());
	if (handled) {
	    dm_set_dirty(dmp, 1);
	    update();
	    emit changed();
	    native->accept();
	    return;
	}
    }
    QOpenGLWidget::mouseMoveEvent(native);
}

void
QgGL::wheelEvent(QWheelEvent *native)
{
    if (dmp && v && current && use_default_mousebindings) {
	v->gv_width = width();
	v->gv_height = height();
	if (CADwheelEvent(v, native)) {
	    dm_set_dirty(dmp, 1);
	    update();
	    emit changed();
	    native->accept();
	    return;
	}
    }
    QOpenGLWidget::wheelEvent(native);
}

void QgGL::stash_hashes()
{
    if (!dmp) {
	prev_dhash = 0;
    } else {
	prev_dhash = dm_hash(dmp);
    }
    prev_vhash = bv_hash(v);
}

bool QgGL::diff_hashes()
{
    bool ret = false;
    unsigned long long c_dhash = 0;
    unsigned long long c_vhash = 0;

    if (dmp)
	c_dhash = dm_hash(dmp);
    c_vhash = bv_hash(v);

    if (dmp && dm_get_dirty(dmp))
	ret = true;

    if (prev_dhash != c_dhash) {
	if (dmp)
	    dm_set_dirty(dmp, 1);
	ret = true;
    }
    if (prev_vhash != c_vhash) {
	if (dmp)
	    dm_set_dirty(dmp, 1);
	ret = true;
    }

    if (ret) {
	need_update();
	emit changed();
    }

    return ret;
}

void QgGL::save_image() {
    QImage image = this->grabFramebuffer();
    image.save("file.png");
}

void QgGL::aet(double a, double e, double t)
{
    if (!v)
	return;

    fastf_t aet[3];
    double aetd[3];
    aetd[0] = a;
    aetd[1] = e;
    aetd[2] = t;

    /* convert from double to fastf_t */
    VMOVE(aet, aetd);

    VMOVE(v->gv_aet, aet);

    /* TODO - based on the suspect bv_mat_aet... */
    mat_t tmat;
    fastf_t twist;
    fastf_t c_twist;
    fastf_t s_twist;
    bn_mat_angles(v->gv_rotation, 270.0 + v->gv_aet[1], 0.0, 270.0 - v->gv_aet[0]);
    twist = -v->gv_aet[2] * DEG2RAD;
    c_twist = cos(twist);
    s_twist = sin(twist);
    bn_mat_zrot(tmat, s_twist, c_twist);
    bn_mat_mul2(tmat, v->gv_rotation);

    bv_update(v);
}

void
QgGL::enableDefaultKeyBindings()
{
    use_default_keybindings = true;
}

void
QgGL::disableDefaultKeyBindings()
{
    use_default_keybindings = false;
}

void
QgGL::enableDefaultMouseBindings()
{
    use_default_mousebindings = true;
}

void
QgGL::disableDefaultMouseBindings()
{
    cancelInteraction();
    use_default_mousebindings = false;
}

void
QgGL::set_lmouse_move_default(int mm)
{
    QTCAD_SLOT("QgGL::set_lmouse_move_default", 1);
    lmouse_mode = mm;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
