/*                  B R E P _ N U R B S _ F I X T U R E . H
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
 *
 */
#ifndef LIBRT_TESTS_BREP_NURBS_FIXTURE_H
#define LIBRT_TESTS_BREP_NURBS_FIXTURE_H

#include "brep.h"
#include "rt/geom.h"

/* The primitive converter preserves spheroids as revolutions.  Tests of
 * the tensor-product solver need an explicit, unit-domain NURBS fixture
 * with the poles and parameter seam aligned to the supplied frame. */
static ON_Brep *
nurbs_ellipsoid_fixture(const struct rt_ell_internal &ell)
{
    const ON_Sphere sphere(ON_3dPoint::Origin, 1.0);
    ON_Xform frame(1.0);
    for (int row = 0; row < 3; ++row) {
	frame[row][0] = ell.a[row];
	frame[row][1] = ell.b[row];
	frame[row][2] = ell.c[row];
	frame[row][3] = ell.v[row];
    }
    ON_NurbsSurface *surface = ON_NurbsSurface::New();
    if (!sphere.GetNurbForm(*surface) || !surface->Transform(frame) ||
	    !surface->SetDomain(0, 0.0, 1.0) || !surface->SetDomain(1, 0.0, 1.0)) {
	delete surface;
	return NULL;
    }
    ON_Brep *brep = ON_Brep::New();
    const int index = brep->AddSurface(surface);
    ON_BrepFace &face = brep->NewFace(index);
    if (!brep->NewOuterLoop(face.m_face_index)) {
	delete brep;
	return NULL;
    }
    if (frame.Determinant() < 0.0)
	brep->Flip();
    return brep;
}

#endif
