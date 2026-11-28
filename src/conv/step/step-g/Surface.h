/*                 Surface.h
 * BRL-CAD
 *
 * Copyright (c) 1994-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file step/Surface.h
 *
 * Class definition used to interface to STEP "Surface".
 *
 */

#ifndef CONV_STEP_STEP_G_SURFACE_H
#define CONV_STEP_STEP_G_SURFACE_H

#include "GeometricRepresentationItem.h"

// forward declaration of class
class STEPWrapper;
class ON_BoundingBox;

class Surface: public GeometricRepresentationItem
{
private:
    static string entityname;
    static EntityInstanceFunc GetInstance;

protected:
    ON_BoundingBox *trim_curve_3d_bbox;

public:
    Surface();
    virtual ~Surface();
    Surface(STEPWrapper *sw, int step_id);
    bool Load(STEPWrapper *sw, SDAI_Application_instance *sse) override;
    void Print(int level) override;
    /** Estimate the number of tensor-product surface spans a global
     * pullback search may need to index.  Analytic surfaces have one span. */
    virtual size_t PullbackSpanEstimate() const { return 1; }
    /** True when LoadONBrep() caches a finite evaluation domain derived from
     * the current face's trim box and cannot extend that cached surface for a
     * later face.  Exact bounded/shared parameterizations return false. */
    virtual bool RequiresFaceLocalONSurface() const { return false; }
    void SetCurveBounds(const ON_BoundingBox *tcbb) {
	delete trim_curve_3d_bbox;
	trim_curve_3d_bbox = tcbb ? new ON_BoundingBox(*tcbb) : NULL;
    };

    //static methods
    static STEPEntity *Create(STEPWrapper *sw, SDAI_Application_instance *sse);
};

#endif /* CONV_STEP_STEP_G_SURFACE_H */

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
