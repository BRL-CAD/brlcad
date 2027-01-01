/*                         B R E P _ S H A D I N G . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
/** @file brep_shading.cpp
 *
 * Compare the same shallow fold represented as a knot, a shared edge
 * and two coincident but disconnected edges.
 */

#include "common.h"

#include <cmath>
#include <vector>

#include "bu/app.h"
#include "brep.h"
#include "brep/assembly.h"
#include "raytrace.h"
#include "rt/geom.h"
#include "rt/primitives/brep.h"
#include "../primitives/brep/brep_local.h"


static ON_NurbsSurface
fold(int first, int last, double slope)
{
    int count = last-first+1;
    ON_NurbsSurface s(3, false, 2, 2, count, 2);
    s.MakeClampedUniformKnotVector(0, 1.0);
    s.MakeClampedUniformKnotVector(1, 1.0);
    for (int x = first; x <= last; ++x)
	for (int j = 0; j < 2; ++j)
	    s.SetCV(x-first, j, ON_3dPoint(x, 2*j-1, slope * std::abs(x)));
    return s;
}


static bool
check_fold(ON_Brep &b, bool smooth)
{
    struct brep_specific specific = {};
    specific.brep = &b;
    struct soltab st = {};
    st.st_id = ID_BREP;
    st.st_specific = &specific;
    struct hit h = {};
    VSET(h.hit_vpriv, 0.95, 0.5, 0.0);
    ON_3dVector n = b.m_F[0].NormalAt(h.hit_vpriv[0], h.hit_vpriv[1]);
    VMOVE(h.hit_normal, n);
    vect_t out;
    VMOVE(out, n);
    const double radius = 0.4;
    const double crease = 35.0;
    if (rt_brep_shading_normal(out, &st, &h, 0.0, crease) ||
	    rt_brep_shading_normal(out, &st, &h, radius, 2.0) ||
	    rt_brep_shading_normal(out, &st, &h, 0.01, crease) ||
	    !VEQUAL(out, n))
	return false;
    int changed = rt_brep_shading_normal(out, &st, &h, radius, crease);
    if (!smooth)
	return !changed && VEQUAL(out, n);
    if (!changed || !NEAR_EQUAL(MAGNITUDE(out), 1.0, ON_ZERO_TOLERANCE) ||
	    !(out[Z] > n.z) || !VEQUAL(n, h.hit_normal))
	return false;

    /* Changing the sight line and plate offset cannot affect the field. */
    struct xray ray = {};
    VSET(ray.r_dir, 0.6, 0.0, -0.8);
    h.hit_rayp = &ray;
    VSET(h.hit_point, -0.05, 0.0, 0.1);
    vect_t other;
    if (!rt_brep_shading_normal(other, &st, &h, radius, crease) || !VEQUAL(other, out))
	return false;
    VREVERSE(h.hit_normal, n);
    VREVERSE(out, out);
    return rt_brep_shading_normal(other, &st, &h, radius, crease) && VEQUAL(other, out);
}


int
main(int UNUSED(argc), char **argv)
{
    bu_setprogname(argv[0]);
    const double slope = 0.08;
    ON_Brep knots, sharp, planar;
    if (!knots.NewFace(fold(-1, 1, slope)) || !check_fold(knots, true))
	return 1;
    if (!sharp.NewFace(fold(-1, 1, 1.0)) || !check_fold(sharp, false))
	return 2;
    if (!planar.NewFace(fold(-1, 1, 0.0)) || !check_fold(planar, false))
	return 3;

    auto left = fold(-1, 0, slope);
    auto right = fold(0, 1, slope);
    std::vector<brep_patch> patches(2);
    patches[0].surface = &left;
    patches[1].surface = &right;
    const double tolerance = ON_ZERO_TOLERANCE;
    ON_Brep separate, joined;
    if (!brep_assemble_patches(separate, patches, tolerance) || !check_fold(separate, false))
	return 4;
    patches[0].sides[1].push_back({0, 1.0, false});
    patches[1].sides[3].push_back({0, 1.0, true});
    if (!brep_assemble_patches(joined, patches, tolerance) || !check_fold(joined, true))
	return 5;
    return 0;
}
