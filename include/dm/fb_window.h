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
/** @file dm/fb_window.h
 * Host-owned standalone framebuffer windows.
 */
#ifndef DM_FB_WINDOW_H
#define DM_FB_WINDOW_H

#include "common.h"
#include <stdint.h>
#include "dm/defines.h"

__BEGIN_DECLS

#define FB_WINDOW_API_VERSION 1

/**
 * Toolkit-independent factory for a backend's standalone windows.
 * Register before opening windows, on the toolkit's GUI thread. The descriptor
 * is copied, but callback code and data must remain valid until unregistration.
 * An existing registration can only be removed when all its windows are closed.
 */
struct fb_window_provider {
    uint32_t api_version;
    void *data;

    /**
     * Create a window and its initialized display manager. Return zero on
     * success, setting both outputs. The framebuffer is borrowed; the backend
     * attaches it after this call. On failure, destroy is called if window is
     * non-NULL, so partially constructed windows must support destruction.
     */
    int (*create)(void *data, struct fb *fbp, int width, int height,
	void **window, struct dm **display);
    /** Schedule repainting; may be NULL. */
    void (*update)(void *window);
    /** Return zero while open, one when closed, or negative on failure. */
    int (*poll)(void *window);
    /** Optional utility-style linger. Return zero on success; nonzero on failure. */
    int (*wait)(void *window);
    /** Destroy the window and its display manager without closing the borrowed framebuffer. */
    void (*destroy)(void *window);
};

/** Register a provider. Re-registering an identical descriptor is harmless. */
DM_EXPORT int fb_register_window_provider(const char *backend,
    const struct fb_window_provider *provider);

/** Return BRLCAD_ERROR if the provider is absent or has live windows. */
DM_EXPORT int fb_unregister_window_provider(const char *backend);

__END_DECLS
#endif /* DM_FB_WINDOW_H */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
