/*                       F B _ W I N D O W . H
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
/** @file qtcad/fb_window.h
 * Qt providers for standalone framebuffer windows.
 */
#ifndef QTCAD_FB_WINDOW_H
#define QTCAD_FB_WINDOW_H
#include "common.h"
#include "qtcad/defines.h"
__BEGIN_DECLS
/**
 * Register factories using the general QgGL and QgSW widgets. Call on the GUI
 * thread before opening standalone windows. Existing QApplication ownership
 * is preserved. May be called with plugin discovery disabled.
 */
QTCAD_EXPORT int qtcad_register_fb_window_providers(void);
__END_DECLS
#endif /* QTCAD_FB_WINDOW_H */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
