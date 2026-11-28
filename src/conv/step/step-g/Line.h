/*                 Line.h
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
/** @file step/Line.h
 *
 * Class definition used to convert STEP "Line" to BRL-CAD BREP
 * structures.
 *
 */

#ifndef CONV_STEP_STEP_G_LINE_H
#define CONV_STEP_STEP_G_LINE_H

#include "Curve.h"

class CartesianPoint;
class Vector;

class Line : public Curve
{
private:
    static string entityname;
    static EntityInstanceFunc GetInstance;

protected:
    CartesianPoint *pnt;
    Vector *dir;

public:
    Line();
    virtual ~Line();
    Line(STEPWrapper *sw, int step_id);
    curve_type CurveType() override {
	return LINE;
    };
    const double *GetOrigin() const;
    const double *GetDirection() const;
    void StartPoint(double *p);
    void EndPoint(double *p);
    bool Load(STEPWrapper *sw, SDAI_Application_instance *sse) override;
    bool LoadONBrep(ON_Brep *brep) override;
    void SetParameterTrim(double start, double end) override;
    void Print(int level) override;

    //static methods
    static STEPEntity *Create(STEPWrapper *sw, SDAI_Application_instance *sse);
};

#endif /* CONV_STEP_STEP_G_LINE_H */

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
