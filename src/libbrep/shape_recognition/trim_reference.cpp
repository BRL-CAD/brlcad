/*           T R I M _ R E F E R E N C E . C P P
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

#include "common.h"

#include "brep/pullback.h"

#include "recognition_private.h"

using brep_csg::band_parallel;
using brep_csg::drafted_trim_position;
using brep_csg::floor_recipe_tol;
using brep_csg::sample_trim_pullback;
using brep_csg::trim_pullback_sample_count;

int
brep_csg::sample_trim_pullback(double &peak, const ON_BrepTrim &trim, const ON_NurbsCurve &curve)
{
    const auto domain = trim.Domain();
    peak = 0.0;
    int checked = 0;
    for (; checked < trim_pullback_sample_count; ++checked) {
	const auto point = drafted_trim_position(trim,
	    domain.ParameterAt(static_cast<double>(checked) / (trim_pullback_sample_count - 1)));
	double parameter;
	if (!point.IsValid() || !ON_NurbsCurve_GetClosestPoint(&parameter, &curve, point, 0.0))
	    break;
	peak = std::max(peak, point.DistanceTo(curve.PointAt(parameter)));
    }
    return checked;
}

std::unique_ptr<ON_Brep>
csg_cylindrical_trim_reference(const ON_Brep &source, double deviation, size_t &repair_count)
{
    repair_count = 0;
    if (!(deviation > 0.0) || !source.IsValid() || !source.IsSolid())
	return nullptr;

    const double tol = std::min(floor_recipe_tol, deviation);
    std::unique_ptr<ON_Brep> reference;
    std::vector<int> repaired_trims;
    for (int index = 0; index < source.m_E.Count(); ++index) {
	const auto &edge = source.m_E[index];
	ON_Arc arc;
	if (edge.TrimCount() != 2 || !edge.IsArc(nullptr, &arc, tol))
	    continue;
	ON_NurbsCurve curve;
	if (!edge.GetNurbForm(curve))
	    continue;
	for (int side = 0; side < edge.TrimCount(); ++side) {
	    const auto &trim = *edge.Trim(side);
	    const auto &mate = *edge.Trim(1 - side);
	    const auto &surface = *trim.Face()->SurfaceOf();
	    ON_Plane plane;
	    ON_Cylinder cylinder;
	    if (!mate.Face()->IsPlanar(&plane, tol) || !surface.IsCylinder(&cylinder, tol) ||
		!band_parallel(arc.plane.Normal(), plane.Normal()) || !band_parallel(cylinder.Axis(), plane.Normal()) ||
		fabs(plane.DistanceTo(arc.Center())) > tol || !NEAR_EQUAL(arc.Radius(), cylinder.circle.Radius(), tol))
		continue;
	    double trim_peak, mate_peak;
	    if (sample_trim_pullback(trim_peak, trim, curve) != trim_pullback_sample_count || trim_peak <= deviation ||
		sample_trim_pullback(mate_peak, mate, curve) != trim_pullback_sample_count || mate_peak > tol)
		continue;
	    const auto start = trim.PointAtStart();
	    const auto end = trim.PointAtEnd();
	    ON_Curve *model_curve = nullptr, *trim_curve = nullptr;
	    if (!csg_isoparametric_plane_section(&model_curve, &trim_curve, surface, plane,
		    ON_2dPoint(start.x, start.y), ON_2dPoint(end.x, end.y)))
		continue;
	    std::unique_ptr<ON_Curve> section(model_curve), replacement(trim_curve);
	    ON_Arc section_arc;
	    if (!section->IsArc(nullptr, &section_arc, tol) ||
		section_arc.Center().DistanceTo(arc.Center()) > tol ||
		!NEAR_EQUAL(section_arc.Radius(), arc.Radius(), tol) ||
		!NEAR_EQUAL(section_arc.Length(), arc.Length(), tol) ||
		section_arc.MidPoint().DistanceTo(arc.MidPoint()) > tol ||
		section->PointAtStart().DistanceTo(trim.m_bRev3d ? edge.PointAtEnd() : edge.PointAtStart()) > tol ||
		section->PointAtEnd().DistanceTo(trim.m_bRev3d ? edge.PointAtStart() : edge.PointAtEnd()) > tol ||
		!replacement->SetDomain(trim.Domain().Min(), trim.Domain().Max()))
		continue;
	    if (!reference)
		reference = std::make_unique<ON_Brep>(source);
	    if (!reference->SetTrimCurve(reference->m_T[trim.m_trim_index], reference->AddTrimCurve(replacement.release())))
		return nullptr;
	    repaired_trims.push_back(trim.m_trim_index);
	}
    }
    if (!reference)
	return nullptr;
    reference->DestroyRuntimeCache();
    for (int index : repaired_trims) {
	auto &trim = reference->m_T[index];
	if (!reference->SetTrimTolerance(trim) || !reference->SetTrimIsoFlags(trim) ||
	    !reference->SetTrimBoundingBoxes(*trim.Loop()))
	    return nullptr;
    }
    if (!reference->IsValid() || !reference->IsSolid())
	return nullptr;
    repair_count = repaired_trims.size();
    return reference;
}
