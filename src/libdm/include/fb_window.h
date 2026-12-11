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
/** @file include/fb_window.h
 * Backend access to registered standalone window providers.
 */
#ifndef DM_PRIVATE_FB_WINDOW_H
#define DM_PRIVATE_FB_WINDOW_H
#include "common.h"
#include "dm/fb_window.h"

__BEGIN_DECLS
struct fb_window;
DM_EXPORT struct fb_window *fb_window_open(const char *backend, struct fb *fbp, int width, int height);
DM_EXPORT struct dm *fb_window_dm(struct fb_window *window);
DM_EXPORT void fb_window_update(struct fb_window *window);
DM_EXPORT int fb_window_poll(struct fb_window *window);
DM_EXPORT int fb_window_close(struct fb_window *window);
DM_EXPORT void fb_window_free(struct fb_window *window);
__END_DECLS
#endif /* DM_PRIVATE_FB_WINDOW_H */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
