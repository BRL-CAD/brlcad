/*                    T G C _ B R E P . C P P
 * BRL-CAD
 *
 * Copyright (c) 2008-2026 United States Government as represented by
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
/** @file tgc_brep.cpp
 *
 * Convert a Truncated General Cone to b-rep form
 *
 */

#include "common.h"

#include "raytrace.h"
#include "rt/geom.h"
#include "brep.h"

extern "C" void
rt_tgc_brep(ON_Brep **b, const struct rt_db_internal *ip, const struct bn_tol *UNUSED(tol))
{
    RT_CK_DB_INTERNAL(ip);
    const auto *eip = static_cast<const rt_tgc_internal *>(ip->idb_ptr);
    RT_TGC_CK_MAGIC(eip);

    const double a_len = MAGNITUDE(eip->a);
    const double b_len = MAGNITUDE(eip->b);
    const double c_len = MAGNITUDE(eip->c);
    const double d_len = MAGNITUDE(eip->d);
    const ON_3dPoint base(eip->v);
    const ON_3dPoint top = base + ON_3dVector(eip->h);

    // rt_tgc_prep uses the A/B directions for both ends and the C/D
    // lengths for the top radii. Independent frames can turn roundoff
    // in the stored directions into a wedge across a thin cap. For
    // skew A/B inputs, ON_Plane orthogonalizes B while rt_tgc_rotate
    // projects onto both input axes. Preserve the existing conversion
    // in that case and for degenerate or nonparallel axis pairs.
    const double ab = a_len * b_len;
    const double ac = a_len * c_len;
    const double bd = b_len * d_len;
    const ON_Plane ell1_plane(base, ON_3dVector(eip->a), ON_3dVector(eip->b));
    ON_Plane ell2_plane(top, ON_3dVector(eip->c), ON_3dVector(eip->d));
    const bool shared_frame = ab > SQRT_SMALL_FASTF &&
	ac > SQRT_SMALL_FASTF && bd > SQRT_SMALL_FASTF &&
	NEAR_ZERO(VDOT(eip->a, eip->b) / ab, ON_ZERO_TOLERANCE) &&
	NEAR_EQUAL(VDOT(eip->a, eip->c) / ac, 1.0, RT_DOT_TOL) &&
	NEAR_EQUAL(VDOT(eip->b, eip->d) / bd, 1.0, RT_DOT_TOL);
    if (shared_frame) {
	// Circular sections can share a seam with the next solid. Keep
	// both stored seams when the planes are parallel and the twist
	// changes intermediate radii by less than coordinate precision.
	// Projecting a ruling onto the base radius bounds that loss by
	// c_len * (1 - cos(angle)), evaluated without cancellation.
	const double twist = (ell1_plane.xaxis - ell2_plane.xaxis).LengthSquared();
	const bool same_circles = EQUAL(a_len, b_len) && EQUAL(c_len, d_len) &&
	    c_len * (ell1_plane.zaxis - ell2_plane.zaxis).Length() <= ON_ZERO_TOLERANCE &&
	    0.5 * c_len * twist <= ON_ZERO_TOLERANCE;
	if (!same_circles)
	    ell2_plane = ON_Plane(top, ON_3dVector(eip->a), ON_3dVector(eip->b));
    }
    ON_Ellipse ellipse1(ell1_plane, a_len, b_len);
    ON_Ellipse ellipse2(ell2_plane, c_len, d_len);

    // Generate an ON_Curves from the ellipses
    ON_NurbsCurve* ellcurve1 = ON_NurbsCurve::New();
    ellipse1.GetNurbForm((*ellcurve1));
    ON_NurbsCurve* ellcurve2 = ON_NurbsCurve::New();
    ellipse2.GetNurbForm((*ellcurve2));
    ellcurve1->SetDomain(0.0, 1.0);
    ellcurve2->SetDomain(0.0, 1.0);

    // Create the side surface with ON_NurbsSurface::CreateRuledSurface and the
    // top and bottom planes by using the ellipses as outer trimming curves -
    // define UV surfaces for the top and bottom such that they contain the
    // ellipses.
    ON_SimpleArray<ON_Curve*> bottomboundary;
    bottomboundary.Append(ON_Curve::Cast(ellcurve1));
    ON_PlaneSurface* bp = new ON_PlaneSurface();
    bp->m_plane = ell1_plane;
    bp->SetDomain(0, -100.0, 100.0);
    bp->SetDomain(1, -100.0, 100.0);
    bp->SetExtents(0, bp->Domain(0));
    bp->SetExtents(1, bp->Domain(1));
    const int bsi = (*b)->AddSurface(bp);
    ON_BrepFace& bface = (*b)->NewFace(bsi);
    (*b)->NewPlanarFaceLoop(bface.m_face_index, ON_BrepLoop::outer, bottomboundary, true);
    const ON_BrepLoop* bloop = (*b)->m_L.Last();
    bp->SetDomain(0, bloop->m_pbox.m_min.x, bloop->m_pbox.m_max.x);
    bp->SetDomain(1, bloop->m_pbox.m_min.y, bloop->m_pbox.m_max.y);
    bp->SetExtents(0, bp->Domain(0));
    bp->SetExtents(1, bp->Domain(1));
    (*b)->SetTrimIsoFlags(bface);
    (*b)->FlipFace(bface);
    int ell1eind = (*b)->m_E.Count() - 1;

    ON_SimpleArray<ON_Curve*> topboundary;
    topboundary.Append(ON_Curve::Cast(ellcurve2));
    ON_PlaneSurface* tp = new ON_PlaneSurface();
    tp->m_plane = ell2_plane;
    tp->SetDomain(0, -100.0, 100.0);
    tp->SetDomain(1, -100.0, 100.0);
    tp->SetExtents(0, tp->Domain(0));
    tp->SetExtents(1, tp->Domain(1));
    const int tsi = (*b)->AddSurface(tp);
    ON_BrepFace& tface = (*b)->NewFace(tsi);
    (*b)->NewPlanarFaceLoop(tface.m_face_index, ON_BrepLoop::outer, topboundary, true);
    const ON_BrepLoop* tloop = (*b)->m_L.Last();
    tp->SetDomain(0, tloop->m_pbox.m_min.x, tloop->m_pbox.m_max.x);
    tp->SetDomain(1, tloop->m_pbox.m_min.y, tloop->m_pbox.m_max.y);
    tp->SetExtents(0, tp->Domain(0));
    tp->SetExtents(1, tp->Domain(1));
    (*b)->SetTrimIsoFlags(tface);
    int ell2eind = (*b)->m_E.Count() - 1;


    // For the side of the tgc, use NewRuledEdge and reuse the 3D edges from
    // the ellipses of the end cap surfaces.
    (*b)->NewRuledFace((*b)->m_E[ell1eind], false, (*b)->m_E[ell2eind], false);

    (*b)->Compact();

    /* NewPlanarFaceLoop and NewRuledFace inherit their orientation from the
     * A/B ellipse frame.  The TGC definition permits H to point to either
     * side of that frame.  The construction above is outward when A x B and
     * H agree, and consistently inward when they oppose.  IsSolid() accepts
     * either orientation, but an inward component mixed with an outward
     * component produces consecutive equal-direction ray hits and incorrect
     * partitions. */
    vect_t base_normal;
    VCROSS(base_normal, eip->a, eip->b);
    if (VDOT(base_normal, eip->h) < 0.0)
	(*b)->Flip();
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
