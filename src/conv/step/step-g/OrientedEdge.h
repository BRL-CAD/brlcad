/*                 OrientedEdge.h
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
/** @file step/OrientedEdge.h
 *
 * Class definition used to convert STEP "OrientedEdge" to BRL-CAD BREP
 * structures.
 *
 */

#ifndef CONV_STEP_STEP_G_ORIENTEDEDGE_H
#define CONV_STEP_STEP_G_ORIENTEDEDGE_H

#include "Edge.h"

class OrientedEdge : public Edge
{
private:
    static string entityname;
    static EntityInstanceFunc GetInstance;

protected:
    Boolean orientation;
    Edge *edge_element;

public:
    OrientedEdge();
    virtual ~OrientedEdge();
    OrientedEdge(STEPWrapper *sw, int step_id);
    bool Load(STEPWrapper *sw, SDAI_Application_instance *sse) override;
    bool LoadONBrep(ON_Brep *brep) override;
    const Edge *EdgeElement() const { return edge_element; }
    bool OrientWithEdge();
    void Print(int level) override;

    //static methods
    static STEPEntity *Create(STEPWrapper *sw, SDAI_Application_instance *sse);
};

#endif /* CONV_STEP_STEP_G_ORIENTEDEDGE_H */

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
