/*                 Parabola.h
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
/** @file step/Parabola.h
 *
 * Class definition used to convert STEP "Parabola" to BRL-CAD BREP
 * structures.
 *
 */

#ifndef CONV_STEP_STEP_G_PARABOLA_H
#define CONV_STEP_STEP_G_PARABOLA_H

#include "Conic.h"

class Parabola : public Conic
{
private:
    static string entityname;
    static EntityInstanceFunc GetInstance;

protected:
    double focal_dist;

    Parabola();
    Parabola(STEPWrapper *sw, int step_id);

public:
    virtual ~Parabola();
    curve_type CurveType() override {
	return CONIC;
    };
    conic_type ConicType() override {
	return PARABOLA;
    };
    bool Load(STEPWrapper *sw, SDAI_Application_instance *sse) override;
    bool LoadONBrep(ON_Brep *brep) override;
    void Print(int level) override;
    void SetParameterTrim(double start, double end) override;

    //static methods
    static STEPEntity *Create(STEPWrapper *sw, SDAI_Application_instance *sse);
};

#endif /* CONV_STEP_STEP_G_PARABOLA_H */

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
