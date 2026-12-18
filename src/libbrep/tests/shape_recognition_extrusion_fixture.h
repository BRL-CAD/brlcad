/*       S H A P E _ R E C O G N I T I O N _ E X T R U S I O N _ F I X T U R E . H
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License version 2.1
 * as published by the Free Software Foundation.
 */

#ifndef SHAPE_RECOGNITION_EXTRUSION_FIXTURE_H
#define SHAPE_RECOGNITION_EXTRUSION_FIXTURE_H

#include <memory>

static std::unique_ptr<ON_Brep>
bezier_extrusion_brep(bool rational = false, bool surrounding_box = false)
{
    std::unique_ptr<ON_Brep> brep(ON_Brep::New());
    ON_PlaneSurface *surface = new ON_PlaneSurface(ON_xy_plane);
    surface->SetDomain(0, surrounding_box ? -4.0 : -1.0,
	surrounding_box ? 8.0 : 5.0);
    surface->SetDomain(1, surrounding_box ? -5.0 : -3.0,
	surrounding_box ? 8.0 : 5.0);
    surface->SetExtents(0, surface->Domain(0));
    surface->SetExtents(1, surface->Domain(1));
    ON_BrepFace &face = brep->NewFace(brep->AddSurface(surface));

    ON_3dPointArray controls;
    controls.Append(ON_3dPoint(0.0, 0.0, 0.0));
    controls.Append(ON_3dPoint(2.0, -2.0, 0.0));
    controls.Append(ON_3dPoint(5.0, 2.0, 0.0));
    controls.Append(ON_3dPoint(2.0, 5.0, 0.0));
    controls.Append(ON_3dPoint(0.0, 0.0, 0.0));
    ON_BezierCurve bezier(controls);
    ON_NurbsCurve boundary;
    if (!bezier.GetNurbForm(boundary))
	return std::unique_ptr<ON_Brep>();
    if (rational && (!boundary.MakeRational() ||
	    !boundary.SetWeight(1, 0.75) ||
	    !boundary.SetWeight(2, 1.25) ||
	    !boundary.SetWeight(3, 0.75)))
	return std::unique_ptr<ON_Brep>();
    if (surrounding_box) {
	ON_LineCurve bottom(ON_3dPoint(-3.0, -4.0, 0.0),
	    ON_3dPoint(7.0, -4.0, 0.0));
	ON_LineCurve right(ON_3dPoint(7.0, -4.0, 0.0),
	    ON_3dPoint(7.0, 7.0, 0.0));
	ON_LineCurve top(ON_3dPoint(7.0, 7.0, 0.0),
	    ON_3dPoint(-3.0, 7.0, 0.0));
	ON_LineCurve left(ON_3dPoint(-3.0, 7.0, 0.0),
	    ON_3dPoint(-3.0, -4.0, 0.0));
	ON_SimpleArray<ON_Curve *> outer;
	outer.Append(&bottom);
	outer.Append(&right);
	outer.Append(&top);
	outer.Append(&left);
	if (!brep->NewPlanarFaceLoop(face.m_face_index,
		ON_BrepLoop::outer, outer, true))
	    return std::unique_ptr<ON_Brep>();
    }
    ON_SimpleArray<ON_Curve *> curves;
    curves.Append(&boundary);
    if (!brep->NewPlanarFaceLoop(face.m_face_index, surrounding_box ?
	    ON_BrepLoop::inner : ON_BrepLoop::outer,
	    curves, true))
	return std::unique_ptr<ON_Brep>();

    const ON_LineCurve path(ON_3dPoint::Origin,
	ON_3dPoint(0.0, 0.0, 5.0));
    if (ON_BrepExtrudeFace(*brep, face.m_face_index, path, true) != 2)
	return std::unique_ptr<ON_Brep>();
    brep->SetTolerancesBoxesAndFlags(false);
    for (int edge_index = 0; edge_index < brep->m_E.Count(); ++edge_index)
	if (brep->m_E[edge_index].m_tolerance < 0.0)
	    brep->m_E[edge_index].m_tolerance = ON_ZERO_TOLERANCE;
    return brep;
}

#endif /* SHAPE_RECOGNITION_EXTRUSION_FIXTURE_H */
