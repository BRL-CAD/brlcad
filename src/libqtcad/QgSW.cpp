/*                          Q G S W . C P P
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
/** @file QgSW.cpp
 *
 * Qt widget for visualizing libosmesa OpenGL software rasterizer output.
 */

#define USE_MGL_NAMESPACE 1

#include "common.h"

#include <QImage>
#include <QPainter>
#include <QtGlobal>

extern "C" {
#include "bu/malloc.h"
}
#include "bindings.h"
#include "canvas.h"
#include "qtcad/QgSW.h"

static void
qgsw_image_cleanup(void *data)
{
    bu_free(data, "software display image");
}

// Using the full BV_MIN/BV_MAX was causing drawing artifacts with moss I
// in shaded mode (I think I was seeing the "Z-fighting" problem:
// https://www.sjbaker.org/steve/omniv/love_your_z_buffer.html )
//
// Setting to (-1,1) clips geometry too quickly as we start to zoom in.
// -100,100 seems to work, but may need a better long term solution to
// this... maybe basing it on the currently visible object bounds?
#define QTSW_ZMIN -100
#define QTSW_ZMAX 100
/* Background grey level used when capturing the viewport as an image.
 * Dark but not black, so the yellow wireframe is clearly visible. */
#define QTSW_SCREENSHOT_BG_GREY 40

QgSW::QgSW(QWidget *parent, struct fb *fbp)
    : QWidget(parent), ifp(fbp)
{
    setProperty("qgTestCanvas", true);

    // Provide a view specific to this widget - set gedp->ged_gvp to v
    // if this is the current view
    BU_GET(local_v, struct bview);
    bv_init(local_v, NULL);
    bu_vls_sprintf(&local_v->gv_name, "swrast");
    v = local_v;

    // Don't dm_open until we have the view.
    dmp = NULL;

    // If we weren't supplied with a framebuffer, allocate one.
    // We don't open it until we have the dmp.
    if (!ifp) {
	ifp = fb_raw("swrast");
	fb_set_standalone(ifp, 0);
    }

    // This is an important Qt setting for interactivity - it allowing key
    // bindings to propagate to this widget and trigger actions such as
    // resolution scaling, rotation, etc.
    setFocusPolicy(Qt::WheelFocus);
}

QgSW::~QgSW()
{
    qtcad_set_canvas_view(this, nullptr);
    if (ifp && !fb_get_standalone(ifp)) {
	if (m_fb_opened)
	    fb_close_existing(ifp);
	else
	    fb_put(ifp);
    }
    if (dmp)
	dm_close(dmp);
    /* Shared view settings belong to the model, not this canvas. */
    local_v->gv_s = &local_v->gv_ls;
    bv_free(local_v);
    BU_PUT(local_v, struct bview);
}

void QgSW::need_update()
{
    QTCAD_SLOT("QgSW::need_update", 1);
    dm_set_dirty(dmp, 1);
    update();
}

void QgSW::paintEvent(QPaintEvent *e)
{
    // Go ahead and set the flag, but (unlike the rendering thread
    // implementation) we need to do the draw routine every time in paintGL, or
    // we end up with unrendered frames.
    dm_set_dirty(dmp, 0);

    // Without a view, SWrast can't work
    if (!v)
	return;

    if (!m_init) {

	if (!dmp) {
	    // swrast will need to know the window size
	    v->gv_width = width();
	    v->gv_height = height();
	    local_v->gv_width = v->gv_width;
	    local_v->gv_height = v->gv_height;

	    // Do the standard libdm attach to get our rendering backend.
	    const char *acmd = "attach";
	    /* The backend retains its size source across changes of model view. */
	    dmp = dm_open((void *)local_v, NULL, "swrast", 1, &acmd);
	    if (!dmp)
		return;

	    // Let dmp know what the app level widget is (needed so we can
	    // connect framebuffer drawing events to the widget redraw logic.)
	    dm_set_udata(dmp, this);

	    // If we have a framebuffer, now we can open it
	    if (ifp) {
		struct fb_platform_specific *fbps = fb_get_platform_specific(FB_SWFB_MAGIC);
		if (!fbps)
		    return;
		fbps->data = (void *)dmp;
		fb_setup_existing(ifp, dm_get_width(dmp), dm_get_height(dmp), fbps);
		fb_put_platform_specific(fbps);
		m_fb_opened = true;
	    }
	}

	dm_configure_win(dmp, 0);
	dm_set_pathname(dmp, "SWDM");
	dm_set_zbuffer(dmp, 1);

	fastf_t windowbounds[6] = { -1, 1, -1, 1, QTSW_ZMIN, QTSW_ZMAX };
	dm_set_win_bounds(dmp, windowbounds);

	// Let the view know it has an associated dm.
	v->dmp = dmp;

	// Set the view width and height to match the dm
	v->gv_width = dm_get_width(dmp);
	v->gv_height = dm_get_height(dmp);

	// If we have a ptbl defining the current dm set and/or an unset
	// pointer to indicate the current dm, go ahead and set them.
	if (dm_set)
	    bu_ptbl_ins_unique(dm_set, (long int *)dmp);

	// Ready to go
	m_init = true;

	emit init_done();
    }

    if (!m_init || !dmp)
	return;

    unsigned char *dm_bg1;
    unsigned char *dm_bg2;
    dm_get_bg(&dm_bg1, &dm_bg2, dmp);
    dm_set_bg(dmp, dm_bg1[0], dm_bg1[1], dm_bg1[2], dm_bg2[0], dm_bg2[1], dm_bg2[2]);

    matp_t mat = v->gv_model2view;
    dm_loadmatrix(dmp, mat, 0);
    dm_draw_begin(dmp);
    dm_draw_objs(v, draw_custom, draw_udata);
    dm_draw_end(dmp);

    // Set up a QImage with the rendered output..
    unsigned char *dm_image;
    if (dm_get_display_image(dmp, &dm_image, 0, 1)) {
	return;
    }
    QImage image(dm_image, dm_get_width(dmp), dm_get_height(dmp),
	QImage::Format_RGBX8888, qgsw_image_cleanup, dm_image);
    QPainter painter(this);
    painter.translate(0, height());
    painter.scale(1.0, -1.0);
    painter.drawImage(QRect(0, 0, width(), height()), image);
    QWidget::paintEvent(e);
}

void QgSW::resizeEvent(QResizeEvent *e)
{
    QWidget::resizeEvent(e);
    local_v->gv_width = width();
    local_v->gv_height = height();
    if (dmp && v) {
	v->gv_width = local_v->gv_width;
	v->gv_height = local_v->gv_height;
	dm_configure_win(dmp, 0);
	dm_set_dirty(dmp, 1);
	emit changed();
    }
}

void
QgSW::cancelInteraction()
{
    x_prev = -INT_MAX;
    y_prev = -INT_MAX;
    x_press_pos = -INT_MAX;
    y_press_pos = -INT_MAX;
    mouse_dragged = false;
}

bool
QgSW::event(QEvent *native)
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
    return QWidget::event(native);
}

void
QgSW::keyPressEvent(QKeyEvent *native)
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
    QWidget::keyPressEvent(native);
}

void
QgSW::keyReleaseEvent(QKeyEvent *native)
{
    if (dmp && v && current && use_default_keybindings && CADkeyReleaseEvent(v, native)) {
	dm_set_dirty(dmp, 1);
	update();
	emit changed();
	native->accept();
	return;
    }
    QWidget::keyReleaseEvent(native);
}

void
QgSW::mousePressEvent(QMouseEvent *native)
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
    QWidget::mousePressEvent(native);
}

void
QgSW::mouseReleaseEvent(QMouseEvent *native)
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
    QWidget::mouseReleaseEvent(native);
}

void
QgSW::mouseMoveEvent(QMouseEvent *native)
{
    if (dmp && v && current && use_default_mousebindings) {
	v->gv_width = width();
	v->gv_height = height();
	if (x_prev == -INT_MAX) {
	    QWidget::mouseMoveEvent(native);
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
    QWidget::mouseMoveEvent(native);
}

void
QgSW::wheelEvent(QWheelEvent *native)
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
    QWidget::wheelEvent(native);
}

void QgSW::stash_hashes()
{
    if (!dmp) {
	prev_dhash = 0;
    } else {
	prev_dhash = dm_hash(dmp);
    }
    prev_vhash = bv_hash(v);
}

bool QgSW::diff_hashes()
{
    bool ret = false;
    unsigned long long c_dhash = 0;
    unsigned long long c_vhash = 0;

    if (dmp) {
	c_dhash = dm_hash(dmp);
    }
    if (v) {
	c_vhash = bv_hash(v);
    }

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

void QgSW::save_image() {
    // Set up a QImage with the rendered output..
    unsigned char *dm_image;
    if (dm_get_display_image(dmp, &dm_image, 0, 1)) {
	return;
    }
    QImage image(dm_image, dm_get_width(dmp), dm_get_height(dmp),
	QImage::Format_RGBX8888, qgsw_image_cleanup, dm_image);
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    image.flipped(Qt::Vertical).save("file.png");
#else
    image.mirrored(false, true).save("file.png");
#endif
}

/* Render the current view to a file without relying on Qt paint events.
 * This is safe to call in headless / off-screen mode. */
void QgSW::render_to_file(const QString &filename)
{
    QImage img;
    get_viewport_image(img);
    if (!img.isNull())
	img.convertToFormat(QImage::Format_RGB32).save(filename);
}

/* Render the current view and return the raw DM image.
 * img will be a null QImage if rendering fails. */
void QgSW::get_viewport_image(QImage &img)
{
    img = QImage();  /* null sentinel */
    if (!v) return;

    /* Ensure DM is initialised (reuse render_to_file init logic) */
    if (!m_init) {
	if (!dmp) {
	    int rw = (width()  > 50) ? width()  : 800;
	    int rh = (height() > 50) ? height() : 600;
	    v->gv_width  = rw;
	    v->gv_height = rh;
	    local_v->gv_width = rw;
	    local_v->gv_height = rh;
	    const char *acmd = "attach";
	    dmp = dm_open((void *)local_v, NULL, "swrast", 1, &acmd);
	    if (!dmp) return;
	    dm_set_udata(dmp, this);
	}
	dm_configure_win(dmp, 0);
	dm_set_pathname(dmp, "SWDM");
	dm_set_zbuffer(dmp, 1);
	fastf_t windowbounds[6] = { -1, 1, -1, 1, QTSW_ZMIN, QTSW_ZMAX };
	dm_set_win_bounds(dmp, windowbounds);
	v->dmp = dmp;
	v->gv_width  = dm_get_width(dmp);
	v->gv_height = dm_get_height(dmp);
	if (dm_set)
	    bu_ptbl_ins_unique(dm_set, (long int *)dmp);
	m_init = true;
    }
    if (!dmp) return;

    /* Render */
    unsigned char *dm_bg1;
    unsigned char *dm_bg2;
    dm_get_bg(&dm_bg1, &dm_bg2, dmp);
    /* Use a dark-grey background for better visibility in screenshots;
     * fall through to the stored background if it is already non-black. */
    unsigned char bg1r = dm_bg1[0], bg1g = dm_bg1[1], bg1b = dm_bg1[2];
    unsigned char bg2r = dm_bg2[0], bg2g = dm_bg2[1], bg2b = dm_bg2[2];
    if (bg1r == 0 && bg1g == 0 && bg1b == 0 &&
	bg2r == 0 && bg2g == 0 && bg2b == 0) {
	/* Default black: override with a neutral dark background */
	bg1r = bg1g = bg1b = QTSW_SCREENSHOT_BG_GREY;
	bg2r = bg2g = bg2b = QTSW_SCREENSHOT_BG_GREY;
    }
    dm_set_bg(dmp, bg1r, bg1g, bg1b, bg2r, bg2g, bg2b);
    dm_loadmatrix(dmp, v->gv_model2view, 0);
    dm_draw_begin(dmp);
    dm_draw_objs(v, draw_custom, draw_udata);
    dm_draw_end(dmp);

    unsigned char *vp_image = NULL;
    if (dm_get_display_image(dmp, &vp_image, 1, 1) || !vp_image) return;
    /* Copy pixel data into a QImage (QImage doesn't own vp_image) */
    img = QImage(vp_image, dm_get_width(dmp), dm_get_height(dmp),
		 QImage::Format_RGBA8888).copy();
    bu_free(vp_image, "copy of backend image");
}

void QgSW::aet(double a, double e, double t)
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
QgSW::enableDefaultKeyBindings()
{
    use_default_keybindings = true;
}

void
QgSW::disableDefaultKeyBindings()
{
    use_default_keybindings = false;
}

void
QgSW::enableDefaultMouseBindings()
{
    use_default_mousebindings = true;
}

void
QgSW::disableDefaultMouseBindings()
{
    cancelInteraction();
    use_default_mousebindings = false;
}

void
QgSW::set_lmouse_move_default(int mm)
{
    QTCAD_SLOT("QgSW::set_lmouse_move_default", 1);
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
