/*                    E T O _ B R E P . C P P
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
/** @file eto_brep.cpp
 *
 * Convert an elliptical torus to B-Rep form.
 *
 */

#include "common.h"

#include <cmath>

#include "raytrace.h"
#include "rt/geom.h"
#include "brep.h"


// If the ellipse crosses the axis, revolving its negative radii
// creates an interior sheet absent from the solid and the tessellation.
// Sweep just the positive arc, with its ends on the two axis poles.
static bool
eto_profile(const ON_Ellipse &ellipse, const ON_Line &axis, ON_NurbsCurve &curve)
{
    const ON_3dPoint center = ellipse.Center();
    ON_3dVector radial = center - axis.ClosestPointTo(center);
    const double radius = radial.Length();
    if (!radial.Unitize())
	return false;

    // Signed radius at angle t is radius + a*cos(t) + b*sin(t).
    const ON_Plane &plane = ellipse.Plane();
    const ON_3dVector x = ellipse.Radius(0) * plane.xaxis;
    const ON_3dVector y = ellipse.Radius(1) * plane.yaxis;
    const double a = x * radial, b = y * radial;
    const double reach = std::hypot(a, b);
    if (radius >= reach)
	return ellipse.GetNurbForm(curve) > 0;

    const double mid = std::atan2(b, a);
    const double half = std::acos(-radius / reach);
    const ON_Arc arc(ON_Circle(ON_Plane::World_xy, 1.0), ON_Interval(mid - half, mid + half));
    if (!arc.GetNurbForm(curve) || !curve.Transform(ON_Xform(center, x, y, plane.zaxis)))
	return false;
    return curve.SetStartPoint(axis.ClosestPointTo(curve.PointAtStart())) &&
	curve.SetEndPoint(axis.ClosestPointTo(curve.PointAtEnd())) && curve.IsValid();
}


extern "C" void
rt_eto_brep(ON_Brep **b, const struct rt_db_internal *ip, const struct bn_tol *)
{
    struct rt_eto_internal *eip;

    RT_CK_DB_INTERNAL(ip);
    eip = (struct rt_eto_internal *)ip->idb_ptr;
    RT_ETO_CK_MAGIC(eip);

    if (MAGNITUDE(eip->eto_N) < RT_LEN_TOL ||
	MAGNITUDE(eip->eto_C) < RT_LEN_TOL || eip->eto_r < RT_LEN_TOL ||
	eip->eto_rd < RT_LEN_TOL ||
	eip->eto_rd > MAGNITUDE(eip->eto_C))
	return;

    point_t p_origin;
    vect_t v1, v1a, x_dir, y_dir;
    ON_3dPoint plane_origin;
    ON_3dVector plane_x_dir, plane_y_dir;

    double ell_axis_len_1, ell_axis_len_2;

    //  First, find a plane in 3 space with x and y axes
    //  along an axis of the ellipse to be rotated, and its
    //  coordinate origin at the center of the ellipse.
    //
    //  To identify a point on the eto suitable for use (there
    //  are of course infinitely many such points described by
    //  a circle at radius eto_r from the eto vertex) obtain
    //  a vector at a right angle to the eto normal, unitize it
    //  and scale it.

    VCROSS(v1, eip->eto_C, eip->eto_N);
    if (NEAR_ZERO(MAGNITUDE(v1), VUNITIZE_TOL)) {
	vect_t dir_vect;
	VSET(dir_vect, 0, 1, 0);
	VCROSS(v1, dir_vect, eip->eto_N);
	if (NEAR_ZERO(MAGNITUDE(v1), VUNITIZE_TOL)) {
	    VSET(dir_vect, 1, 0, 0);
	    VCROSS(v1, dir_vect, eip->eto_N);
	}
    }
    point_t temp;
    VMOVE(temp, v1);
    VCROSS(v1a, v1, eip->eto_N);
    VSET(v1, -v1a[0], -v1a[1], -v1a[2]);
    VUNITIZE( v1 );
    VSCALE(v1, v1, eip->eto_r);
    VADD2(v1, v1, eip->eto_V);
    VMOVE(x_dir, eip->eto_C);
    VCROSS(y_dir, x_dir, temp);
    VSET(p_origin, v1[0], v1[1], v1[2]);
    plane_origin = ON_3dPoint(p_origin);
    plane_x_dir = ON_3dVector(x_dir);
    plane_y_dir = ON_3dVector(y_dir);

    const ON_Plane ell_plane(plane_origin, plane_x_dir, plane_y_dir);


    //  Once the plane has been created, create the ellipse
    //  within the plane.
    ell_axis_len_1 = MAGNITUDE(eip->eto_C);
    ell_axis_len_2 = eip->eto_rd;
    ON_Ellipse ellipse(ell_plane, ell_axis_len_1, ell_axis_len_2);


    //  Generate an ON_Curve from the ellipse and revolve it
    //  around eto_N

    point_t eto_endvertex;
    VADD2(eto_endvertex, eip->eto_V, eip->eto_N);
    ON_3dPoint eto_vertex_pt = ON_3dPoint(eip->eto_V);
    ON_3dPoint eto_endvertex_pt = ON_3dPoint(eto_endvertex);
    ON_RevSurface eto_surf;
    eto_surf.m_axis = ON_Line(eto_vertex_pt, eto_endvertex_pt);
    ON_NurbsCurve *profile = ON_NurbsCurve::New();
    eto_surf.m_curve = profile;
    if (!eto_profile(ellipse, eto_surf.m_axis, *profile))
	return;
    eto_surf.m_angle = ON_Interval(0.0, 2.0 * ON_PI);
    eto_surf.m_t = eto_surf.m_angle;
    eto_surf.m_bTransposed = false;
    eto_surf.BoundingBox();

    /* Create brep with one face*/
    ON_BrepFace *newface = (*b)->NewFace(eto_surf);
    if (newface)
	(*b)->FlipFace(*newface);
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
