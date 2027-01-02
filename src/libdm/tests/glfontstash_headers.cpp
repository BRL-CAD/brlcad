/*                       G L F O N T S T A S H _ H E A D E R S . C P P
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

#include "common.h"

#include "bu/app.h"

#ifdef HAVE_WINDOWS_H
#  include <windows.h>
#endif

#define GL_SILENCE_DEPRECATION 1
#if defined(HAVE_GL_GL_H)
#  include <GL/gl.h>
#elif defined(HAVE_OPENGL_GL_H)
#  include <OpenGL/gl.h>
#endif

/* Model the OpenGL 1.1 headers even when the SDK supplies newer tokens.
 * Compilation must not depend on the SDK declaring GL_CLAMP_TO_EDGE. */
#undef GL_CLAMP_TO_EDGE

BRLCAD_DIAGNOSTIC_PUSH
BRLCAD_SUPPRESS_DIAGNOSTICS

#define STT_STATIC
#define FONS_STATIC
#define FONTSTASH_IMPLEMENTATION
#include "fontstash.h"
#define GLFONTSTASH_IMPLEMENTATION
#include "glfontstash.h"

BRLCAD_DIAGNOSTIC_POP


int
main(int argc, char **argv)
{
    (void)argc;
    bu_setprogname(argv[0]);
    return 0;
}

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
