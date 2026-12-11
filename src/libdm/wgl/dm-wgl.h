/*                          D M - W G L . H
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
/** @file dm-wgl.h
 *
 */

#ifndef DM_WGL_H
#define DM_WGL_H

#include "common.h"

#include "../dm-gl.h"

#include "tk.h"
#define HAVE_X11_TYPES 1
#include "tkWinInt.h"

#include "bu/vls.h"

__BEGIN_DECLS

extern struct dm dm_wgl;

struct dm_wglvars {
    Display *dpy;
    Window win;
    Tk_Window top;
    Tk_Window xtkwin;
    int depth;
    Colormap cmap;
    PIXELFORMATDESCRIPTOR *vip;
    HFONT fontstruct;
    HDC  hdc;      /* device context of device that OpenGL calls are to be drawn on */
    int devmotionnotify;
    int devbuttonpress;
    int devbuttonrelease;
};

struct wgl_vars {
    struct dm *dmp;
    struct dm_wglvars *pub;
    HWND hwnd;
    PIXELFORMATDESCRIPTOR format;
    HGLRC glxc;
    GLuint fontOffset;
};

__END_DECLS

#endif /* DM_WGL_H */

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
