/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#include "common.h"

#include <cmath>
#include <list>

#include "bu/app.h"
#include "bu/log.h"
#include "brep/curvetree.h"


// Two oppositely oriented lines enclose a narrow strip. A change of
// parameter domain on one line must not reverse the order of the hits.
static bool
check_nearby_trims()
{
    const double gap = 1.0e-8;
    const double u = 0.3;
    const ON_2dPoint sample(u, u + 0.5 * gap);
    ON_LineCurve lower(ON_2dPoint(0, 0), ON_2dPoint(1, 1));
    ON_LineCurve upper(ON_2dPoint(1, 1 + gap), ON_2dPoint(0, gap));
    if (!lower.SetDomain(0.0, gap))
	return false;
    const brlcad::BRNode a(&lower, 0, -1, lower.BoundingBox(), nullptr,
	lower.Domain(), false, true, false);
    const brlcad::BRNode b(&upper, 1, -1, upper.BoundingBox(), nullptr,
	upper.Domain(), false, true, false);
    double below, above;
    if (a.isTrimmed(sample, below) || b.isTrimmed(sample, above) ||
	!(below < 0.0 && above > 0.0) ||
	!NEAR_EQUAL(above - below, gap, ON_ZERO_TOLERANCE)) {
	bu_log("Trim estimates did not bracket the interior of a narrow strip\n");
	return false;
    }
    return true;
}


static bool
check_extrema(bool rotate)
{
    // The cubic has x(t) = -1 - 6t + 24t^2 - 16t^3 and y(t) = -9t(1-t).
    // Both ends point left.  The two vertical tangents at x = +/-sqrt(2)
    // bracket a horizontal tangent at t = 1/2.
    ON_NurbsCurve curve(3, false, 4, 4);
    curve.SetCV(0, ON_3dPoint(-1, 0, 0));
    curve.SetCV(1, ON_3dPoint(-3, -3, 0));
    curve.SetCV(2, ON_3dPoint(3, -3, 0));
    curve.SetCV(3, ON_3dPoint(1, 0, 0));
    if (!curve.MakeClampedUniformKnotVector())
	return false;
    if (rotate && !curve.Rotate(ON_PI / 2.0, ON_3dVector::ZAxis, ON_3dPoint::Origin))
	return false;

    ON_LineCurve chord(curve.PointAtEnd(), curve.PointAtStart());
    ON_SimpleArray<ON_Curve *> boundary;
    boundary.Append(&curve);
    boundary.Append(&chord);
    ON_Brep brep;
    if (!ON_BrepTrimmedPlane(ON_xy_plane, boundary, true, &brep))
	return false;

    brlcad::CurveTree tree(&brep.m_F[0]);
    std::list<const brlcad::BRNode *> leaves;
    tree.getLeaves(leaves);
    ON_BoundingBox bounds = ON_BoundingBox::EmptyBoundingBox;
    for (const auto *leaf : leaves)
	bounds.Union(leaf->m_node);
    const int axis = rotate ? Y : X;
    const double extent = std::sqrt(2.0);
    if (!bounds.IsValid() ||
	!NEAR_EQUAL(bounds.Min()[axis], -extent, BREP_UV_DIST_FUZZ) ||
	!NEAR_EQUAL(bounds.Max()[axis], extent, BREP_UV_DIST_FUZZ))
    {
	bu_log("Trim tree axis %d spans [%.14g, %.14g], expected [%.14g, %.14g]\n",
	    axis, bounds.Min()[axis], bounds.Max()[axis], -extent, extent);
	return false;
    }
    return true;
}


int
main(int, const char **argv)
{
    bu_setprogname(argv[0]);
    return check_extrema(false) && check_extrema(true) && check_nearby_trims() ? 0 : 1;
}

/*
 * Local Variables:
 * tab-width: 8
 * mode: C++
 * c-basic-offset: 4
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
