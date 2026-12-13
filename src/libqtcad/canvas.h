/*                       C A N V A S . H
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

#ifndef QTCAD_CANVAS_H
#define QTCAD_CANVAS_H

#include "bv/defines.h"

template <typename Canvas>
static void
qtcad_set_canvas_view(Canvas *canvas, struct bview *view)
{
    canvas->cancelInteraction();
    /* Another canvas may have taken over the view's display association. */
    if (canvas->v && canvas->v->dmp == canvas->dmp)
	canvas->v->dmp = nullptr;
    canvas->v = view;
    if (view && canvas->dmp)
	view->dmp = canvas->dmp;
}

#endif /* QTCAD_CANVAS_H */

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
