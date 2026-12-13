/*                           Q G S W . H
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
/** @file qtcad/QgSW.h
 *
 * This defines a Qt widget for displaying the visualization results of the
 * bundled libosmesa OpenGL software rasterizer, using the swrast libdm
 * backend.
 *
 * Unlike the standard QgGL widget, this can display OpenGL rendered graphics
 * even if the OpenGL stack on the host operating system is non-functional (it
 * will be a great deal slower, but since it does not rely on any system
 * capabilities to produce its images it should work in any environment where a
 * basic Qt gui can load.)
 */

#ifndef QGSW_H
#define QGSW_H

#include "common.h"

#include <QMouseEvent>
#include <QPaintEvent>
#include <QResizeEvent>
#include <QResizeEvent>
#include <QWheelEvent>
#include <QWidget>

extern "C" {
#include "bu/ptbl.h"
#include "bv.h"
#define DM_WITH_RT
#include "dm.h"
}

#include "qtcad/defines.h"

class QTCAD_EXPORT QgSW : public QWidget
{
    Q_OBJECT

    public:
	explicit QgSW(QWidget *parent = nullptr, struct fb *fbp = NULL);
	~QgSW();

	void stash_hashes(); // Store current dmp and v hash values
	bool diff_hashes();  // Set dmp dirty flag if current hashes != stashed hashes.  (Does not update   stored hash values - use stash_hashes for that operation.)

	void save_image();
	void render_to_file(const QString &filename);
	/* Render the current view and return the raw DM pixel data.
	 * Returns a null QImage (check with isNull()) on failure. */
	void get_viewport_image(QImage &img);

	void aet(double a, double e, double t);

	int current = 1;
	struct bview *v = NULL;
	struct dm *dmp = NULL;
	struct fb *ifp = NULL;
	struct bu_ptbl *dm_set = NULL;

	void (*draw_custom)(struct bview *, void *) = NULL;
	void *draw_udata = NULL;

	void enableDefaultKeyBindings();
	void disableDefaultKeyBindings();

	void enableDefaultMouseBindings();
	void disableDefaultMouseBindings();
	void cancelInteraction();

    signals:
	void changed();
	void init_done();

    public slots:
	void need_update();
        void set_lmouse_move_default(int);

    protected:
	bool event(QEvent *event) override;
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;

	void keyPressEvent(QKeyEvent *k) override;
	void keyReleaseEvent(QKeyEvent *k) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;

    private:
	unsigned long long prev_dhash = 0;
	unsigned long long prev_vhash = 0;

	bool use_default_keybindings = true;
	bool use_default_mousebindings = true;
	bool m_fb_opened = false;
	int lmouse_mode = BV_SCALE;

	bool m_init = false;
	int x_prev = -INT_MAX;
	int y_prev = -INT_MAX;
	double x_press_pos = -INT_MAX;
	double y_press_pos = -INT_MAX;
	bool mouse_dragged = false;

	struct bview *local_v = NULL;
};

#endif /* QGSW_H */

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8

