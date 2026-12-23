/*      S H A P E _ R E C O G N I T I O N _ R E V O L U T I O N . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License version 2.1
 * as published by the Free Software Foundation.
 */

#include "common.h"

#include <memory>

#include "bu/app.h"
#include "bu/log.h"
#include "bu/vls.h"
#include "shape_recognition/shape_recognition.h"


static std::unique_ptr<ON_Brep>
revolution_brep()
{
    ON_3dPointArray points;
    points.Append(ON_3dPoint(3.0, 0.0, -2.0));
    points.Append(ON_3dPoint(7.0, 0.0, -2.0));
    points.Append(ON_3dPoint(8.0, 0.0, 0.0));
    points.Append(ON_3dPoint(7.0, 0.0, 2.0));
    points.Append(ON_3dPoint(3.0, 0.0, 2.0));
    points.Append(ON_3dPoint(2.0, 0.0, 0.0));
    points.Append(points[0]);

    ON_RevSurface *surface = ON_RevSurface::New();
    surface->m_curve = new ON_PolylineCurve(points);
    surface->m_axis = ON_Line(ON_3dPoint::Origin, ON_3dPoint(0.0, 0.0, 1.0));
    surface->m_angle = ON_Interval(0.0, 2.0 * ON_PI);
    surface->m_t = surface->m_angle;
    surface->m_bTransposed = false;
    surface->BoundingBox();
    ON_Brep *brep = ON_BrepRevSurface(surface, false, false, NULL);
    if (!brep)
	delete surface;
    return std::unique_ptr<ON_Brep>(brep);
}


static bool
recognizes_nurbs_form()
{
    ON_3dPointArray points;
    points.Append(ON_3dPoint(3.0, 0.0, -2.0));
    points.Append(ON_3dPoint(7.0, 0.0, -2.0));
    points.Append(ON_3dPoint(8.0, 0.0, 0.0));
    points.Append(ON_3dPoint(7.0, 0.0, 2.0));
    points.Append(ON_3dPoint(3.0, 0.0, 2.0));
    points.Append(ON_3dPoint(2.0, 0.0, 0.0));
    points.Append(points[0]);
    ON_RevSurface surface;
    surface.m_curve = new ON_PolylineCurve(points);
    surface.m_axis = ON_Line(ON_3dPoint::Origin,
	ON_3dPoint(0.0, 0.0, 1.0));
    surface.m_angle = ON_Interval(0.0, 2.0 * ON_PI);
    surface.m_t = surface.m_angle;
    ON_NurbsSurface nurbs;
    if (!surface.GetNurbForm(nurbs))
	return false;
    ON_Line axis;
    double sweep = 0.0;
    ON_NurbsCurve *profile = NULL;
    const bool recognized = exact_revolution_surface(&axis, &sweep,
	&profile, &nurbs) && profile && profile->IsClosed() &&
	NEAR_EQUAL(sweep, M_2PI, ON_ZERO_TOLERANCE);
    delete profile;
    return recognized;
}


int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 1)
	return 1;
    if (!recognizes_nurbs_form())
	return 2;

    const double fillet_radius = BREP_PLANAR_TOL / 4.0;
    const ON_Torus torus(ON_Plane::World_xy, 1.0, fillet_radius);
    const std::unique_ptr<ON_RevSurface> fillet(torus.RevSurfaceForm());
    if (!fillet || !fillet->IsPlanar(nullptr, BREP_PLANAR_TOL) ||
	    GetSurfaceType(fillet.get()) != SURFACE_TORUS) {
	bu_log("thin toroidal revolution must not be classified as planar\n");
	return 5;
    }

    std::unique_ptr<ON_Brep> source = revolution_brep();
    ON_wString validation_messages;
    ON_TextLog validation_log(validation_messages);
    if (!source || !source->IsValid(&validation_log) ||
	!source->IsSolid()) {
	ON_String messages(validation_messages);
	bu_log("invalid revolution fixture: %s\n", messages.Array());
	return 3;
    }

    struct bu_vls messages = BU_VLS_INIT_ZERO;
    struct bu_ptbl *islands = brep_to_csg(&messages, source.get());
    const struct subbrep_island_data *island = islands &&
	BU_PTBL_LEN(islands) == 1 ?
	(const struct subbrep_island_data *)BU_PTBL_GET(islands, 0) : NULL;
    const struct csg_object_params *params = island && island->nucleus ?
	island->nucleus->params : NULL;
    const vect_t expected_axis = {0.0, 0.0, 1.0};
    const bool recognized = island && params &&
	island->island_type == REVOLUTION &&
	island->nucleus->shoal_type == REVOLUTION &&
	params->csg_type == REVOLUTION &&
	params->profile_curve_cnt == 1 &&
	NEAR_EQUAL(params->angle, M_2PI, ON_ZERO_TOLERANCE) &&
	VNEAR_EQUAL(params->hv, expected_axis, ON_ZERO_TOLERANCE);
    if (!recognized)
	bu_log("revolution recognition failed: islands=%zu type=%d\n%s",
	    islands ? BU_PTBL_LEN(islands) : 0,
	    island ? island->island_type : -1, bu_vls_cstr(&messages));
    brep_to_csg_free(islands);
    bu_vls_free(&messages);
    return recognized ? 0 : 4;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: stroustrup
// End:
// ex: shiftwidth=4 tabstop=8
