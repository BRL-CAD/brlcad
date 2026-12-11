/*                       F B _ W I N D O W . C P P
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
/** @file fb_window.cpp
 * Standalone windows reuse the same canvas widgets as embedding applications.
 */
#include "common.h"

#include <memory>
#include <QApplication>
#include <QEventLoop>
#include <QElapsedTimer>
#include <QMainWindow>
#include <QThread>
#include <QWindow>

#include "dm/fb_window.h"
#include "qtcad/fb_window.h"
#include "qtcad/QgSW.h"
#ifdef QT_SYSTEM_OPENGL
#  include <QSurfaceFormat>
#  include "qtcad/QgGL.h"
#endif

namespace {
struct application_owner {
    int argc = 1;
    char name[sizeof("Frame buffer")] = "Frame buffer";
    char *argv[2] = {name, NULL};
    std::unique_ptr<QApplication> application;

    application_owner()
    {
	if (!QCoreApplication::instance())
	    application.reset(new QApplication(argc, argv));
    }
};

std::shared_ptr<application_owner>
window_application()
{
    /* Providers run on the GUI thread. All provider-owned windows share the
     * application so closing one cannot destroy another window's event loop. */
    static std::weak_ptr<application_owner> weak;
    auto owner = weak.lock();
    if (!owner) {
	owner = std::make_shared<application_owner>();
	weak = owner;
    }
    return owner;
}

struct qt_fb_window {
    std::shared_ptr<application_owner> application;
    std::unique_ptr<QMainWindow> window;
};

template <class Canvas>
int create_window(struct fb *fbp, int width, int height, void **handle, struct dm **display)
{
    if (QCoreApplication::instance() &&
	(!qobject_cast<QApplication *>(QCoreApplication::instance()) ||
	 QThread::currentThread() != QCoreApplication::instance()->thread()))
	return BRLCAD_ERROR;
    auto *state = new qt_fb_window;
    *handle = state;
    state->application = window_application();
    state->window.reset(new QMainWindow);
    auto *canvas = new Canvas(state->window.get(), fbp);
#ifdef QT_SYSTEM_OPENGL
    if (auto *gl_widget = qobject_cast<QOpenGLWidget *>(canvas)) {
	/* The common renderer uses compatibility-profile GL and depth testing. */
	QSurfaceFormat format = gl_widget->format();
	format.setVersion(2, 1);
	format.setProfile(QSurfaceFormat::CompatibilityProfile);
	format.setDepthBufferSize(24);
	gl_widget->setFormat(format);
    }
#endif
    state->window->setCentralWidget(canvas);
    canvas->v->gv_s->gv_fb_mode = 1;
    canvas->v->gv_width = width;
    canvas->v->gv_height = height;
    canvas->setFixedSize(width, height);
    state->window->adjustSize();
    state->window->setFixedSize(state->window->size());
    state->window->show();
    const int initialization_timeout_ms = 2000;
    QElapsedTimer timer;
    timer.start();
    do {
	QCoreApplication::processEvents();
    } while (!canvas->dmp && timer.elapsed() < initialization_timeout_ms);
    *display = canvas->dmp;
    return *display ? BRLCAD_OK : BRLCAD_ERROR;
}

int create_swrast(void *UNUSED(data), struct fb *fbp, int width, int height,
    void **handle, struct dm **display)
{
    return create_window<QgSW>(fbp, width, height, handle, display);
}

#ifdef QT_SYSTEM_OPENGL
int create_qtgl(void *UNUSED(data), struct fb *fbp, int width, int height,
    void **handle, struct dm **display)
{
    return create_window<QgGL>(fbp, width, height, handle, display);
}
#endif

void update_window(void *handle)
{
    static_cast<qt_fb_window *>(handle)->window->update();
}

int poll_window(void *handle)
{
    QCoreApplication::processEvents();
    return static_cast<qt_fb_window *>(handle)->window->isVisible() ? 0 : 1;
}

int wait_window(void *handle)
{
    auto *state = static_cast<qt_fb_window *>(handle);
    if (!state->application->application || !state->window->isVisible())
	return BRLCAD_OK;
    QEventLoop loop;
    QObject::connect(state->window->windowHandle(), &QWindow::visibleChanged,
	&loop, [&loop](bool visible) { if (!visible) loop.quit(); });
    loop.exec();
    return BRLCAD_OK;
}

void destroy_window(void *handle)
{
    delete static_cast<qt_fb_window *>(handle);
}
}

extern "C" int
qtcad_register_fb_window_providers(void)
{
    const struct fb_window_provider software = {
	FB_WINDOW_API_VERSION, NULL, create_swrast, update_window,
	poll_window, wait_window, destroy_window
    };
    if (fb_register_window_provider("swrast", &software) != BRLCAD_OK)
	return BRLCAD_ERROR;
#ifdef QT_SYSTEM_OPENGL
    const struct fb_window_provider native = {
	FB_WINDOW_API_VERSION, NULL, create_qtgl, update_window,
	poll_window, wait_window, destroy_window
    };
    if (fb_register_window_provider("qtgl", &native) != BRLCAD_OK)
	return BRLCAD_ERROR;
#endif
    return BRLCAD_OK;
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
