/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_BOOLEAN_PLANAR_H
#define LIBBREP_BOOLEAN_PLANAR_H

#include "common.h"

#include <map>
#include <utility>
#include <vector>

#include "affine_surface.h"
#include "brep/boolean.h"


// Faces share model-space vertex indices. Only the trim curves are local
// to a supporting surface. Each face starts with its outer loop.
class PlanarBooleanBuilder {
public:
    using Loop = std::vector<int>;

    PlanarBooleanBuilder(ON_Brep &out, const std::vector<ON_3dPoint> &points)
	: m_out(out), m_points(points), m_vertices(points.size(), -1) {}

    bool AddFace(const ON_BrepFace &support, AffinePlanarSurface map,
	bool reversed, const std::vector<Loop> &loops);

private:
    ON_Brep &m_out;
    const std::vector<ON_3dPoint> &m_points;
    std::vector<int> m_vertices;
    std::map<std::pair<int, int>, int> m_edges;
};


// Both constructors can leave a partial candidate on failure. Convex
// clipping handles positive-volume intersections and thin overlaps in
// unions. The planar subdivision also handles nonconvex operands.
bool brep_boolean_convex(ON_Brep &out, const ON_Brep &a, const ON_Brep &b,
    op_type operation, double tol);

bool brep_boolean_planar(ON_Brep &out, const ON_Brep &a, const ON_Brep &b,
    op_type operation, const ON_3dPoint &origin, double tol, bool allow_convex);

#endif


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// End:
// ex: shiftwidth=4 tabstop=8
