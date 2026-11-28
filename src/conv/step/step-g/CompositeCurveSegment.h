/*                 CompositeCurveSegment.h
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
/** @file step/CompositeCurveSegment.h
 *
 * Class definition used to convert STEP "CompositeCurveSegment" to BRL-CAD BREP
 * structures.
 *
 */

#ifndef CONV_STEP_STEP_G_COMPOSITECURVESEGMENT_H
#define CONV_STEP_STEP_G_COMPOSITECURVESEGMENT_H

#include "FoundedItem.h"

class Curve;

class CompositeCurveSegment : public FoundedItem
{
private:
    static string entityname;
    static EntityInstanceFunc GetInstance;

protected:
    Curve *parent_curve;
    int transition;
    Boolean same_sense;

public:
    CompositeCurveSegment();
    virtual ~CompositeCurveSegment();
    CompositeCurveSegment(STEPWrapper *sw, int step_id);
    bool Load(STEPWrapper *sw, SDAI_Application_instance *sse) override;
    Curve *ParentCurve() const { return parent_curve; }
    Boolean SameSense() const { return same_sense; }
    void Print(int level) override;

    //static methods
    static STEPEntity *Create(STEPWrapper *sw, SDAI_Application_instance *sse);
};

#endif /* CONV_STEP_STEP_G_COMPOSITECURVESEGMENT_H */

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
