/*           R E C O G N I T I O N _ P R I V A T E . H
 * BRL-CAD
 *
 * Copyright (c) 2019-2026 United States Government as represented by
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

#ifndef BREP_RECOGNITION_PRIVATE_H
#define BREP_RECOGNITION_PRIVATE_H

#include "shape_recognition.h"

namespace brep_csg {

constexpr double floor_recipe_tol = brep_support_tol / 10.0;
constexpr int trim_pullback_sample_count = 17;

inline bool
band_parallel(const ON_3dVector &first, const ON_3dVector &second)
{
    return ON_CrossProduct(first, second).Length() <= ON_SQRT_EPSILON;
}

inline ON_3dPoint
drafted_trim_position(const ON_BrepTrim &trim, double parameter)
{
    const auto uv = trim.PointAt(parameter);
    return trim.Face()->PointAt(uv.x, uv.y);
}

std::unique_ptr<ON_Brep> make_partition_solid(const ON_Brep &source,
    const std::set<int> &whole, const std::set<int> &clipped,
    const std::vector<ON_Plane> &cuts, struct bu_vls *diagnostics, const char *piece);
bool projected_edge_bounds(ON_BoundingBox &bounds, const ON_BrepEdge &edge, const ON_Xform &to_frame);
int sample_trim_pullback(double &peak, const ON_BrepTrim &trim, const ON_NurbsCurve &curve);

}

#endif
