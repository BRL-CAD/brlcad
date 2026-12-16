/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_BOOLEAN_CAPS_H
#define LIBBREP_BOOLEAN_CAPS_H

#include "common.h"

#include <vector>

#include "brep.h"


struct BrepSpheroid {
    ON_3dPoint center;
    ON_3dVector axis_direction;
    double radial_radius;
    double axial_radius;
    double profile_tolerance;
};

// A pole-to-pole profile is needed by the analytic intersection routines.
bool brep_boolean_complete_spheroid(const ON_Surface *surface,
    BrepSpheroid *dimensions = nullptr);

bool brep_boolean_complete_ellipsoid(const ON_Surface *surface);

bool brep_boolean_spheroid_side(const ON_Brep &solid, const ON_3dPoint &point,
    double tol, bool &inside);

bool brep_boolean_reorient_sphere(ON_Brep &out, const ON_Brep &body,
    const ON_BrepFace &peer, double roundoff);

bool brep_boolean_convex_planes(const ON_Brep &solid,
    std::vector<ON_Plane> &planes, double tol);

bool brep_boolean_clip_spheroid(ON_Brep &out, const ON_Brep &body,
    const ON_Brep &cutter, bool keep_inside, double tol);

struct BooleanCircularCap {
    const ON_BrepFace *face;
    ON_Plane plane;
    ON_Arc circles[2];
    int edges[2];
};

bool boolean_circular_cap(const ON_BrepFace &face, BooleanCircularCap &cap, double tol);

bool brep_boolean_join_caps(ON_Brep &out, const ON_Brep &a,
    const ON_Brep &b, double tol, double radial_tol, double &gap_limit);

bool boolean_surface_in_halfspace(const ON_Surface *surface,
    const ON_3dPoint &origin, const ON_3dVector &normal, double limit);

bool combine_boolean_vertices(ON_Brep &brep, int keep_vertex,
    int remove_vertex, double tolerance);

#endif
