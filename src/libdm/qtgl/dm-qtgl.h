/*                          D M - Q T G L . H
 * BRL-CAD
 *
 * Copyright (c) 1993-2026 United States Government as represented by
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
/** @addtogroup libstruct dm */
/** @{ */
/** @file dm-qtgl.h
 *
 */

#ifndef DM_QTGL_H
#define DM_QTGL_H

#include "common.h"

#include "bio.h" /* for windows.h */

// OSX has deprecated OpenGL since version 10.14
#define GL_SILENCE_DEPRECATION 1

#include "../dm-gl.h"

#ifdef __cplusplus
#  include <QtGlobal>
#  include <QMetaObject>
#  if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
#    include <QtWidgets/QOpenGLWidget>
#  else
#    include <QOpenGLWidget>
#  endif
#endif

extern "C" {
/* For portable text in OpenGL, use fontstash */
#if defined(__GNUC__) && !defined(__clang__)
#  pragma GCC diagnostic push
#endif
#if defined(__clang__)
#  pragma clang diagnostic push
#endif
#if defined(__GNUC__) && !defined(__clang__)
#  pragma GCC diagnostic ignored "-Wfloat-equal"
#  pragma GCC diagnostic ignored "-Wunused-function"
#endif
#if defined(__clang__)
#  pragma clang diagnostic ignored "-Wfloat-equal"
#  pragma clang diagnostic ignored "-Wunused-function"
#endif

/* Font implementation symbols stay private when linked with librt. */
#define STT_STATIC
#define FONS_STATIC
#define FONTSTASH_IMPLEMENTATION
#include "../fontstash/fontstash.h"
#define GLFONTSTASH_IMPLEMENTATION
#include "../fontstash/glfontstash.h"

#if defined(__GNUC__) && !defined(__clang__)
#  pragma GCC diagnostic pop
#endif
#if defined(__clang__)
#  pragma clang diagnostic pop
#endif

extern struct dm dm_qtgl;
}

struct dm_qtvars {
    int devmotionnotify;
    int devbuttonpress;
    int devbuttonrelease;
};

struct qtgl_vars {
    QOpenGLWidget *qw;
    QOpenGLContext *context;
    QMetaObject::Connection context_destroyed;
    bool initializing;
    struct FONScontext *fs;
    int fontNormal;
    struct dm *dmp;
    struct dm_qtvars events;
};

#endif /* DM_QTGL_H */

/** @} */
/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
