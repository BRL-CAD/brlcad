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

#include <memory>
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

bool brep_boolean_ellipsoid_contains(const ON_Brep &solid,
    const ON_BoundingBox &box, double tolerance);

bool brep_boolean_complete_ring_torus(const ON_Brep &solid, ON_Torus &ring);

enum class SpheroidRelation { Unresolved, Separated, PoleContact };

SpheroidRelation brep_boolean_spheroid_relation(const ON_Surface *first,
    const ON_Surface *second, double tolerance);

bool brep_boolean_spheroid_side(const ON_Brep &solid, const ON_3dPoint &point,
    double tol, bool &inside);

std::unique_ptr<ON_Brep> brep_boolean_align_cylinder_end(const ON_Brep &full,
    const ON_Brep &peer, double tol);

bool brep_boolean_reorient_sphere(ON_Brep &out, const ON_Brep &body,
    const ON_BrepFace &peer, double roundoff, bool align_rim);

bool brep_boolean_convex_planes(const ON_Brep &solid,
    std::vector<ON_Plane> &planes, double tol);

bool brep_boolean_clip_spheroid(ON_Brep &out, const ON_Brep &body,
    const ON_Brep &cutter, bool keep_inside, double tol);

// Two straight segments cannot enclose a face. Count the sides that
// would survive collapse on the original polygon. This distinguishes
// a thin strip or triangle from a redundant connector on a larger loop.
inline bool
boolean_needs_short_sides(const ON_BrepLoop &loop, double edge_tolerance,
    const ON_BrepEdge *collapsing = nullptr)
{
    if (loop.m_type != ON_BrepLoop::outer)
	return false;
    int remaining = 0;
    for (int i = 0; i < loop.TrimCount(); ++i) {
	const ON_BrepEdge *edge = loop.Trim(i)->Edge();
	if (!edge || edge->Degree() != 1 || edge->SpanCount() != 1)
	    return false;
	// A trim can lift to a shorter segment than the shared model
	// edge. Exclude the side actually selected for removal, even
	// when the model edge itself would pass the length test.
	if (edge == collapsing ||
	    edge->PointAtStart().DistanceTo(edge->PointAtEnd()) < edge_tolerance)
	    continue;
	if (++remaining >= 3)
	    return false;
    }
    return true;
}


inline bool
boolean_needs_short_sides(const ON_Brep &solid, double edge_tolerance)
{
    for (int i = 0; i < solid.m_L.Count(); ++i)
	if (boolean_needs_short_sides(solid.m_L[i], edge_tolerance))
	    return true;
    return false;
}


struct BooleanCircularCap {
    const ON_BrepFace *face;
    ON_Plane plane;
    ON_Arc circles[2];
    int edges[2];
};

bool boolean_circular_cap(const ON_BrepFace &face, BooleanCircularCap &cap, double tol);

// The two ends of this section also split both circles in the cap
// plane. Keep all three curves in increasing wall parameter order.
struct SpheroidRimSection {
    std::unique_ptr<ON_Curve> model, wall, dome;
};

bool boolean_spheroid_rim_section(SpheroidRimSection &section,
    const ON_Surface &wall, const ON_Surface &dome, const BrepSpheroid &shape,
    const ON_Plane &rim, double tol, double fit_limit);

bool brep_boolean_cut_rim(ON_Brep &out, const ON_Brep &body,
    const ON_Brep &cutter, double tol, double fit_limit);

bool brep_boolean_divide_rim(ON_Brep &out, int index, int joint, int arcs[2], double tol);
bool brep_boolean_join_offset_rims(ON_Brep &out);

bool brep_boolean_edge_sphere(ON_Brep &out, const ON_Brep &body, const ON_Brep &sphere,
    double tol, double limit, double &displacement);

BREP_EXPORT bool brep_boolean_inscribe_edge_sphere(ON_Brep &out, const ON_Brep &a,
    const ON_Brep &b, double limit, double &displacement);

bool brep_boolean_join_caps(ON_Brep &out, const ON_Brep &a,
    const ON_Brep &b, double tol, double radial_tol, double &gap_limit);

bool boolean_surface_in_halfspace(const ON_Surface *surface,
    const ON_3dPoint &origin, const ON_3dVector &normal, double limit);

bool combine_boolean_vertices(ON_Brep &brep, int keep_vertex,
    int remove_vertex, double tolerance);

#endif
