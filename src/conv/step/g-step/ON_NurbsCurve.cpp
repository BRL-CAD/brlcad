/*               O N _ N U R B S C U R V E . C P P
 * BRL-CAD
 *
 * Copyright (c) 2013-2026 United States Government as represented by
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
/** @file ON_NurbsCurve.cpp
 *
 * File for writing out an ON_NurbsCurve into the STEPcode containers
 *
 */

#include "common.h"

#include <memory>

#include "AP_Common.h"
#include "ON_Brep.h"
#include "STEPGeneratedAPI.h"
#include "curve_spans.h"


// OpenNURBS omits one copy of each end knot in each parameter
// direction. Preserve interior multiplicities, including at C0 joins.
bool
STEP_spline_knots(STEPentity *spline, const char *mult_attr, const char *knot_attr,
		  int order, int cv_count, const double *values, bool unit_span)
{
    auto *multiplicities = dynamic_cast<IntAggregate *>(brlcad::step::Aggregate(spline, mult_attr));
    auto *knots = dynamic_cast<RealAggregate *>(brlcad::step::Aggregate(spline, knot_attr));
    if (!multiplicities || !knots || !values)
	return false;

    const int count = ON_KnotCount(order, cv_count);
    for (int i = 0; i < count;) {
	const int repeats = ON_KnotMultiplicity(order, cv_count, values, i);
	if (repeats <= 0)
	    return false;
	knots->AddNode(new RealNode(unit_span ? (i ? 1.0 : 0.0) : values[i]));
	IntNode *multiplicity = new IntNode();
	multiplicity->value = repeats + ((i == 0 || i + repeats == count) ? 1 : 0);
	multiplicities->AddNode(multiplicity);
	i += repeats;
    }
    return true;
}


// Both model edges and pcurves use the same knot and weight conventions.
// A pcurve's CARTESIAN_POINT must have exactly two coordinates.
STEPentity *
ON_NurbsCurve_to_STEP(const ON_NurbsCurve &source, ON_Brep_Info_AP203 *info)
{
    if (!source.IsValid() || (source.Dimension() != 2 && source.Dimension() != 3))
	return nullptr;

    ON_NurbsCurve refined;
    const ON_NurbsCurve &curve = brlcad::step::export_curve_spans(source, refined);
    STEPentity *item, *spline, *knots;
    STEPentity *rational = nullptr;
    std::unique_ptr<STEPentity> result;
    if (curve.IsRational()) {
	const char *types[] = {"bounded_curve", "b_spline_curve", "b_spline_curve_with_knots",
	    "curve", "geometric_representation_item", "rational_b_spline_curve", "representation_item", "*"};
	auto *complex = new STEPcomplex(info->registry, types, info->registry->GetEntityCnt() + 1);
	result.reset(complex);
	item = complex->EntityPart("representation_item");
	spline = complex->EntityPart("b_spline_curve");
	knots = complex->EntityPart("b_spline_curve_with_knots");
	rational = complex->EntityPart("rational_b_spline_curve");
	if (!rational)
	    return nullptr;
    } else {
	result.reset(info->registry->ObjCreate("B_SPLINE_CURVE_WITH_KNOTS"));
	item = spline = knots = result.get();
    }

    using namespace brlcad::step;
    if (!SetString(item, "name", "") ||
	!SetInteger(spline, "degree", curve.Degree()) ||
	!SetEnum(spline, "curve_form", "UNSPECIFIED") ||
	!SetLogical(spline, "closed_curve", curve.IsClosed() ? LTrue : LFalse) ||
	!SetLogical(spline, "self_intersect", LFalse) ||
	!SetEnum(knots, "knot_spec", "UNSPECIFIED"))
	return nullptr;

    for (int i = 0; i < curve.CVCount(); ++i) {
	ON_3dPoint cv;
	if (!curve.GetCV(i, cv) || !cv.IsValid())
	    return nullptr;
	STEPentity *point = info->registry->ObjCreate("CARTESIAN_POINT");
	info->cartesian_pnts.push_back(point);
	if (!SetString(point, "name", "") || !AddEntity(spline, "control_points_list", point))
	    return nullptr;
	for (int axis = 0; axis < curve.Dimension(); ++axis)
	    if (!AddReal(point, "coordinates", cv[axis]))
		return nullptr;
	if (rational && !AddReal(rational, "weights_data", curve.Weight(i)))
	    return nullptr;
    }

    if (!STEP_spline_knots(knots, "knot_multiplicities", "knots",
	    curve.Order(), curve.CVCount(), curve.Knot(), false))
	return nullptr;
    return result.release();
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
