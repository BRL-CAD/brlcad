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

#include <cfloat>
#include <cmath>
#include <memory>

#include "raytrace.h"
#include "rt/geom.h"
#include "brep.h"
#include "../../librt_private.h"
#include "../../../libbrep/boolean_gap.h"


extern "C" void
rt_tgc_brep(ON_Brep **b, const struct rt_db_internal *ip, const struct bn_tol *tol)
{
    _rt_tgc_brep(b, ip, tol ? tol->dist : RT_LEN_TOL, 0.0);
}


void
_rt_tgc_brep(ON_Brep **b, const struct rt_db_internal *ip,
    fastf_t cylinder_tolerance, fastf_t rim_tolerance)
{
    RT_CK_DB_INTERNAL(ip);
    const auto *eip = static_cast<const rt_tgc_internal *>(ip->idb_ptr);
    RT_TGC_CK_MAGIC(eip);

    const double a_len = MAGNITUDE(eip->a);
    const double b_len = MAGNITUDE(eip->b);
    const bool rec = _rt_tgc_is_rec(eip, cylinder_tolerance);
    const double c_len = rec ? a_len : MAGNITUDE(eip->c);
    const double d_len = rec ? b_len : MAGNITUDE(eip->d);
    const ON_3dPoint base(eip->v);
    const ON_3dVector height(eip->h);

    // The ray equations project onto the stored axes. For nearly
    // perpendicular inputs the inverse of that projection is not its
    // transpose. In particular, orthogonalizing B in ON_Plane moves the
    // silhouette of a long thin ellipse. Use the reciprocal frame for
    // the curves and reserve the orthonormal frame for cap coordinates.
    vect_t u, v, n;
    _rt_tgc_frame(u, v, n, eip->a, eip->b, eip->h);
    const ON_3dVector x(u), y(v);
    ON_3dVector normal = rec ? height : ON_3dVector(n);
    if (!normal.Unitize())
	return;
    const ON_3dVector axis = ON_CrossProduct(x, y);
    const double det = axis * normal;
    if (!std::isfinite(det) || NEAR_ZERO(det, ON_ZERO_TOLERANCE))
	return;
    const ON_3dVector first = ON_CrossProduct(y, normal) / det;
    const ON_3dVector second = ON_CrossProduct(normal, x) / det;
    // TGC shear maps the stored H to the local Z axis. REC instead
    // projects directly along H, so invert that projection as well.
    const ON_3dVector rise = rec ? axis * (height.Length() / det) : height;
    const ON_Plane stored_base(base, ON_3dVector(eip->a), ON_3dVector(eip->b));
    const ON_3dPoint top = base + rise;
    const double roundoff = 64.0 * DBL_EPSILON;
    const bool orthonormal = (first - stored_base.xaxis).Length() <= roundoff &&
	(second - stored_base.yaxis).Length() <= roundoff;
    // A cap can share a seam with another operand. Bound displacement
    // over a whole ellipse by the sum of the axis errors. Interpolation
    // along the rulings then bounds the entire wall by the worse end.
    const ON_Plane stored_top(orthonormal ? top : base + height, ON_3dVector(eip->c), ON_3dVector(eip->d));
    const auto rim_error = [&](const ON_Plane &plane, double rx, double ry) {
	return (first - plane.xaxis).Length() * rx + (second - plane.yaxis).Length() * ry;
    };
    // A REC has the same section at both ends. Never undo its height
    // correction. A taper can have independently rounded top axes.
    // Require its defining base frame to agree to trim precision before
    // preserving the authored top within the intersection tolerance.
    const double base_limit = rec ? BOOLEAN_REFINED_SSI_TOL : BOOLEAN_REFINED_TRIM_TOL;
    const double top_limit = rec ? BOOLEAN_REFINED_SSI_TOL : INTERSECTION_TOL;
    const double shift = (rise - height).Length();
    // A near circle has no numerically distinguished major axis.
    // Keep the shot frame there, even for a very small displacement.
    const bool elliptical = std::fabs(a_len - b_len) > INTERSECTION_TOL &&
	std::fabs(c_len - d_len) > INTERSECTION_TOL;
    const bool keep_rims = rim_tolerance > 0.0 && elliptical && !orthonormal &&
	(!rec || shift <= roundoff * height.Length()) &&
	rim_error(stored_base, a_len, b_len) <= std::min(base_limit, rim_tolerance) &&
	shift + rim_error(stored_top, c_len, d_len) <= std::min(top_limit, rim_tolerance);
    const bool use_planes = orthonormal || keep_rims;
    const ON_Plane ell1_plane = use_planes ? stored_base : ON_Plane(base, first, second);
    ON_Plane ell2_plane = keep_rims ? stored_top : ON_Plane(top, ell1_plane.xaxis, ell1_plane.yaxis);

    // Keep circular seams shared with neighboring solids when their
    // twist changes the ruled radius by less than coordinate precision.
    if (orthonormal && EQUAL(a_len, b_len) && EQUAL(c_len, d_len)) {
	const double twist = (ell1_plane.xaxis - stored_top.xaxis).LengthSquared();
	if (c_len * (ell1_plane.zaxis - stored_top.zaxis).Length() <= ON_ZERO_TOLERANCE &&
		0.5 * c_len * twist <= ON_ZERO_TOLERANCE)
	    ell2_plane = stored_top;
    }

    const auto section = [&](const ON_Plane &plane, double radius_x, double radius_y,
	    ON_NurbsCurve &curve) -> bool {
	const ON_Ellipse ellipse(use_planes ? plane : ON_Plane::World_xy, radius_x, radius_y);
	if (!ellipse.GetNurbForm(curve))
	    return false;
	return use_planes || curve.Transform(ON_Xform(plane.origin, first, second, plane.zaxis));
    };
    std::unique_ptr<ON_NurbsCurve> bottom(ON_NurbsCurve::New());
    std::unique_ptr<ON_NurbsCurve> upper(ON_NurbsCurve::New());
    if (!section(ell1_plane, a_len, b_len, *bottom) ||
	    !section(ell2_plane, c_len, d_len, *upper))
	return;
    ON_NurbsCurve *ellcurve1 = bottom.release();
    ON_NurbsCurve *ellcurve2 = upper.release();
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
