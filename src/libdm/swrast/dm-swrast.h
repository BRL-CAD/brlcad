/*                    D M - S W R A S T . H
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
/** @file dm-swrast.h
 *
 */

#ifndef DM_SWRAST_H
#define DM_SWRAST_H

#include "common.h"

extern "C" {
#include "OSMesa/gl.h"
#include "OSMesa/osmesa.h"

#include "bv.h"

/* For portable text in OpenGL, use fontstash */
BRLCAD_DIAGNOSTIC_PUSH
BRLCAD_SUPPRESS_DIAGNOSTICS

#define STT_STATIC
#define FONS_STATIC
#define FONTSTASH_IMPLEMENTATION
#include "../fontstash/fontstash.h"
#define glfonsCreate swrast_glfonsCreate
#define glfonsDelete swrast_glfonsDelete
#define glfonsRGBA swrast_glfonsRGBA
#define GLFONTSTASH_IMPLEMENTATION
#include "../fontstash/glfontstash.h"

BRLCAD_DIAGNOSTIC_POP

extern struct dm dm_swrast;
}

struct dm_swvars {
    int devmotionnotify;
    int devbuttonpress;
    int devbuttonrelease;
};

struct swrast_vars {
    struct bview *v;
    struct dm *dmp;
    OSMesaContext ctx;
    void *os_b;
    struct FONScontext *fs;
    int fontNormal;
    int buffer_width;
    int buffer_height;
    struct dm_swvars events;
};

#endif /* DM_SWRAST_H */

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
