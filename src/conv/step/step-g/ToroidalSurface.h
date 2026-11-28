/*                 ToroidalSurface.h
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
/** @file step/ToroidalSurface.h
 *
 * Class definition used to interface to STEP "ToroidalSurface".
 *
 */

#ifndef CONV_STEP_STEP_G_TOROIDALSURFACE_H
#define CONV_STEP_STEP_G_TOROIDALSURFACE_H

#include "ElementarySurface.h"

class ToroidalSurface: public ElementarySurface
{
private:
    static string entityname;
    static string degenerate_entityname;
    static EntityInstanceFunc GetInstance;

protected:
    double major_radius;
    double minor_radius;
    bool is_degenerate;
    bool select_outer;


public:
    ToroidalSurface();
    virtual ~ToroidalSurface();
    ToroidalSurface(STEPWrapper *sw, int step_id);
    const double *GetOrigin();
    const double *GetNormal();
    const double *GetXAxis();
    const double *GetYAxis();
    bool Load(STEPWrapper *sw, SDAI_Application_instance *sse) override;
    bool LoadONBrep(ON_Brep *brep) override;
    void Print(int level) override;

    //static methods
    static STEPEntity *Create(STEPWrapper *sw, SDAI_Application_instance *sse);
};

#endif /* CONV_STEP_STEP_G_TOROIDALSURFACE_H */

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
