/*                 Face.h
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
/** @file step/Face.h
 *
 * Class definition used to convert STEP "Face" to BRL-CAD BREP
 * structures.
 *
 */

#ifndef CONV_STEP_STEP_G_FACE_H
#define CONV_STEP_STEP_G_FACE_H

#include "common.h"

#include <list>
#include <vector>

#include "TopologicalRepresentationItem.h"

// forward declaration of class
class ON_BoundingBox;
class ON_3dPoint;
class ON_3dVector;
class FaceBound;
typedef list<FaceBound *> LIST_OF_FACE_BOUNDS;

class Face: public TopologicalRepresentationItem
{
private:
    static string entityname;
    static EntityInstanceFunc GetInstance;

protected:
    bool reverse;
    LIST_OF_FACE_BOUNDS bounds;

public:
    struct PreparedBound {
	FaceBound *bound = NULL;
	int loop_index = -1;
	std::vector<int> edge_indices;
    };

    Face();
    virtual ~Face();
    Face(STEPWrapper *sw, int step_id);
    ON_BoundingBox *GetEdgeBounds(ON_Brep *brep);
    bool GrowTopologyVertexBounds(ON_BoundingBox *bounds);
    bool GetEdgeAxisProjectionBounds(ON_Brep *brep,
	const ON_3dPoint &origin, const ON_3dVector &axis,
	double *minimum, double *maximum);
    bool Load(STEPWrapper *sw, SDAI_Application_instance *sse) override;
    bool LoadONBrep(ON_Brep *brep) override;
    bool PrepareONBrepLoops(ON_Brep *brep,
	std::vector<PreparedBound> *prepared_bounds);
    bool FinishONBrepLoops(ON_Brep *brep,
	const std::vector<PreparedBound> &prepared_bounds,
	double item_scale_override = 0.0);
    void Print(int level) override;
    virtual void ReverseFace();
    const LIST_OF_FACE_BOUNDS &Bounds() const { return bounds; }

    //static methods
    static STEPEntity *Create(STEPWrapper *sw, SDAI_Application_instance *sse);
};

#endif /* CONV_STEP_STEP_G_FACE_H */

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
