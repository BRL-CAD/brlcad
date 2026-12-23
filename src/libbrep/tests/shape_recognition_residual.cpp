/*          S H A P E _ R E C O G N I T I O N _ R E S I D U A L . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License version 2.1
 * as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this file; see the file named COPYING for more information.
 */

#include "common.h"

#include <memory>

#include "bu/app.h"
#include "bu/log.h"
#include "bu/vls.h"
#include "shape_recognition/shape_recognition.h"


static void
set_test_brep_tolerances(ON_Brep &brep)
{
    brep.SetTolerancesBoxesAndFlags(false);
    for (int edge_index = 0; edge_index < brep.m_E.Count(); ++edge_index)
	if (brep.m_E[edge_index].m_tolerance < 0.0)
	    brep.m_E[edge_index].m_tolerance = ON_ZERO_TOLERANCE;
}


static std::unique_ptr<ON_Brep>
warped_cap_brep()
{
    const double width = 4.0;
    const double low_height = 2.0;
    const double middle_height = 3.0;
    const double high_height = 4.0;
    const ON_3dPoint corners[8] = {
	ON_3dPoint(0.0, 0.0, 0.0),
	ON_3dPoint(width, 0.0, 0.0),
	ON_3dPoint(width, width, 0.0),
	ON_3dPoint(0.0, width, 0.0),
	ON_3dPoint(0.0, 0.0, low_height),
	ON_3dPoint(width, 0.0, middle_height),
	ON_3dPoint(width, width, low_height),
	ON_3dPoint(0.0, width, high_height)
    };
    std::unique_ptr<ON_Brep> brep(ON_BrepBox(corners));
    if (!brep)
	return brep;
    set_test_brep_tolerances(*brep);
    return brep;
}


static bool
has_expected_source_faces(const ON_Brep &brep)
{
    int planar_faces = 0;
    int general_faces = 0;
    for (int face_index = 0; face_index < brep.m_F.Count(); ++face_index) {
	if (brep.m_F[face_index].SurfaceOf()->IsPlanar(NULL,
		BREP_PLANAR_TOL))
	    planar_faces++;
	else
	    general_faces++;
    }
    return planar_faces == 5 && general_faces == 1;
}


static std::unique_ptr<ON_Brep>
cylindrical_mating_brep()
{
    const double x_deformation = 0.6;
    const double y_deformation = 0.8;
    ON_RevSurface *cylinder = ON_RevSurface::New();
    cylinder->m_curve = new ON_LineCurve(ON_3dPoint(2.0, 0.0, -1.0),
	ON_3dPoint(2.0, 0.0, 1.0));
    cylinder->m_axis = ON_Line(ON_3dPoint::Origin,
	ON_3dPoint(0.0, 0.0, 1.0));
    cylinder->m_angle = ON_Interval(0.0, 0.5 * ON_PI);
    cylinder->m_t = cylinder->m_angle;
    cylinder->BoundingBox();
    std::unique_ptr<ON_Brep> brep(ON_BrepRevSurface(cylinder, false,
	false, NULL));
    if (!brep)
	return brep;

    ON_NurbsSurface *freeform = new ON_NurbsSurface;
    const ON_BrepFace &cylinder_face = brep->m_F[0];
    const int cylinder_loop_index = cylinder_face.OuterLoop()->m_loop_index;
    if (!cylinder_face.SurfaceOf()->GetNurbForm(*freeform) ||
	!freeform->IncreaseDegree(0, 3) ||
	!freeform->IncreaseDegree(1, 3)) {
	delete freeform;
	return std::unique_ptr<ON_Brep>();
    }
    const int middle_u = freeform->CVCount(0) / 2;
    const int middle_v = freeform->CVCount(1) / 2;
    ON_3dPoint control;
    if (!freeform->GetCV(middle_u, middle_v, control)) {
	delete freeform;
	return std::unique_ptr<ON_Brep>();
    }
    control.x *= x_deformation;
    control.y *= y_deformation;
    if (!freeform->SetCV(middle_u, middle_v, control)) {
	delete freeform;
	return std::unique_ptr<ON_Brep>();
    }

    ON_BrepFace &freeform_face = brep->NewFace(brep->AddSurface(freeform));
    brep->FlipFace(freeform_face);
    ON_BrepLoop &freeform_loop = brep->NewLoop(ON_BrepLoop::outer,
	freeform_face);
    const ON_BrepLoop &cylinder_loop = brep->m_L[cylinder_loop_index];
    for (int trim_offset = cylinder_loop.m_ti.Count() - 1;
	    trim_offset >= 0; --trim_offset) {
	const ON_BrepTrim &source_trim =
	    brep->m_T[cylinder_loop.m_ti[trim_offset]];
	ON_Curve *trim_curve = source_trim.TrimCurveOf()->Duplicate();
	if (!trim_curve || !trim_curve->Reverse()) {
	    delete trim_curve;
	    return std::unique_ptr<ON_Brep>();
	}
	ON_BrepTrim &trim = brep->NewTrim(*source_trim.Edge(),
	    !source_trim.m_bRev3d, freeform_loop,
	    brep->AddTrimCurve(trim_curve));
	trim.m_type = ON_BrepTrim::mated;
	trim.m_iso = freeform->IsIsoparametric(*trim_curve);
	trim.m_tolerance[0] = BREP_PLANAR_TOL;
	trim.m_tolerance[1] = BREP_PLANAR_TOL;
    }
    if (brep->LoopDirection(freeform_loop) < 0)
	brep->FlipLoop(freeform_loop);
    freeform_loop.m_type = ON_BrepLoop::outer;
    set_test_brep_tolerances(*brep);
    return brep;
}


static const struct subbrep_shoal_data *
residual_shoal(const struct subbrep_island_data *island)
{
    if (!island)
	return NULL;
    if (island->nucleus && island->nucleus->shoal_type == BREP &&
	    island->nucleus->local_brep)
	return island->nucleus;
    for (size_t child_index = 0;
	    child_index < BU_PTBL_LEN(island->island_children);
	    ++child_index) {
	const struct subbrep_shoal_data *child =
	    (const struct subbrep_shoal_data *)BU_PTBL_GET(
		island->island_children, child_index);
	if (child && child->shoal_type == BREP && child->local_brep)
	    return child;
    }
    return NULL;
}


static bool
split_straight_edge(ON_Brep &brep, int edge_index)
{
    const ON_BrepEdge &edge = brep.m_E[edge_index];
    if (edge.TrimCount() != 2 || !edge.IsLinear(ON_ZERO_TOLERANCE))
	return false;
    const ON_3dPoint start = edge.PointAtStart();
    const ON_3dPoint end = edge.PointAtEnd();
    const ON_3dPoint middle = edge.PointAt(edge.Domain().Mid());
    const int first_vertex = edge.m_vi[0];
    const int last_vertex = edge.m_vi[1];
    const int trim_indices[] = {edge.m_ti[0], edge.m_ti[1]};
    const int middle_vertex = brep.NewVertex(middle, ON_ZERO_TOLERANCE).m_vertex_index;
    const int first_edge = brep.NewEdge(brep.m_V[first_vertex], brep.m_V[middle_vertex],
	brep.AddEdgeCurve(new ON_LineCurve(start, middle)), nullptr, ON_ZERO_TOLERANCE).m_edge_index;
    const int second_edge = brep.NewEdge(brep.m_V[middle_vertex], brep.m_V[last_vertex],
	brep.AddEdgeCurve(new ON_LineCurve(middle, end)), nullptr, ON_ZERO_TOLERANCE).m_edge_index;
    for (int trim_index : trim_indices) {
	const ON_BrepTrim &trim = brep.m_T[trim_index];
	if (!trim.IsLinear(ON_ZERO_TOLERANCE))
	    return false;
	ON_BrepLoop &loop = brep.m_L[trim.m_li];
	const bool reverse = trim.m_bRev3d;
	const ON_2dPoint start_uv(trim.PointAtStart());
	const ON_2dPoint middle_uv(trim.PointAt(trim.Domain().Mid()));
	const ON_2dPoint end_uv(trim.PointAtEnd());
	const int offset = loop.m_ti.Search(trim_index);
	if (offset < 0)
	    return false;
	const int first_trim = brep.NewTrim(brep.m_E[reverse ? second_edge : first_edge],
	    reverse, loop, brep.AddTrimCurve(new ON_LineCurve(start_uv, middle_uv))).m_trim_index;
	const int second_trim = brep.NewTrim(brep.m_E[reverse ? first_edge : second_edge],
	    reverse, loop, brep.AddTrimCurve(new ON_LineCurve(middle_uv, end_uv))).m_trim_index;
	loop.m_ti.SetCount(loop.m_ti.Count() - 2);
	loop.m_ti.Insert(offset + 1, first_trim);
	loop.m_ti.Insert(offset + 2, second_trim);
	brep.DeleteTrim(brep.m_T[trim_index], false);
    }
    brep.DeleteEdge(brep.m_E[edge_index], false);
    brep.Compact();
    set_test_brep_tolerances(brep);
    ON_TextLog validation_log;
    return brep.IsValid(&validation_log) && brep.IsSolid();
}


static bool
analytic_collar_test(bool split_boundary)
{
    std::unique_ptr<ON_Brep> source = warped_cap_brep();
    if (!source)
	return false;
    int general_face = -1;
    for (int face_index = 0; face_index < source->m_F.Count(); ++face_index) {
	if (!source->m_F[face_index].SurfaceOf()->IsPlanar(NULL,
		BREP_PLANAR_TOL)) {
	    if (general_face >= 0)
		return false;
	    general_face = face_index;
	}
    }
    if (general_face < 0)
	return false;
    if (split_boundary && !split_straight_edge(*source,
	    source->m_F[general_face].OuterLoop()->Trim(0)->m_ei)) {
	bu_log("analytic collar: could not construct split-edge source\n");
	return false;
	}

    ON_Plane backing;
    if (!brep_csg_analytic_backing_plane(backing, source.get(),
	    general_face)) {
	bu_log("analytic collar: could not select backing plane (split=%d)\n", split_boundary);
	return false;
	}
    int cap_face = -1;
    std::unique_ptr<ON_Brep> residual(brep_csg_analytic_face_solid(
	source.get(), general_face, backing, &cap_face));
    if (!residual) {
	bu_log("analytic collar: could not close residual (split=%d)\n", split_boundary);
	return false;
	}

    int general_faces = 0;
    for (int face_index = 0; face_index < residual->m_F.Count();
	    ++face_index)
	general_faces += !residual->m_F[face_index].SurfaceOf()->IsPlanar(NULL,
	    BREP_PLANAR_TOL);
    const bool reconstructed = residual->IsValid() && residual->IsSolid() &&
	cap_face >= 0 && cap_face < residual->m_F.Count() &&
	residual->m_F.Count() == 6 && general_faces == 1;
    if (!reconstructed)
	bu_log("analytic collar: valid=%d solid=%d faces=%d general=%d cap=%d\n",
	    residual->IsValid(), residual->IsSolid(), residual->m_F.Count(),
	    general_faces, cap_face);
    return reconstructed;
}


static bool
analytic_mating_face_test()
{
    std::unique_ptr<ON_Brep> source = cylindrical_mating_brep();
    ON_wString validation_messages;
    ON_TextLog validation_log(validation_messages);
    if (!source || !source->IsValid(&validation_log) ||
	!source->IsSolid()) {
	ON_String messages(validation_messages);
	bu_log("analytic mating source: present=%d valid=%d solid=%d\n%s",
	    source.get() != NULL, source && source->IsValid(),
	    source && source->IsSolid(), messages.Array());
	return false;
    }

    struct bu_vls messages = BU_VLS_INIT_ZERO;
    struct bu_ptbl *islands = brep_to_csg(&messages, source.get());
    const struct subbrep_island_data *island = islands &&
	BU_PTBL_LEN(islands) == 1 ?
	(const struct subbrep_island_data *)BU_PTBL_GET(islands, 0) : NULL;
    const struct subbrep_shoal_data *residual = residual_shoal(island);
    int cylinder_faces = 0;
    int general_faces = 0;
    if (residual && residual->local_brep) {
	for (int face_index = 0;
		face_index < residual->local_brep->m_F.Count(); ++face_index) {
	    const surface_t type = GetSurfaceType(
		residual->local_brep->m_F[face_index].SurfaceOf());
	    cylinder_faces += type == SURFACE_CYLINDER ||
		type == SURFACE_CYLINDRICAL_SECTION;
	    general_faces += type == SURFACE_GENERAL;
	}
    }
    const bool reconstructed = residual && residual->local_brep &&
	residual->local_brep_has_exact_mates &&
	residual->shoal_loops_cnt == 1 &&
	residual->local_brep->IsValid() && residual->local_brep->IsSolid() &&
	residual->local_brep->m_F.Count() == 2 && cylinder_faces == 1 &&
	general_faces == 1;
    if (!reconstructed)
	bu_log("analytic mating result: islands=%zu residual=%d exact=%d "
	    "faces=%d island_type=%d nucleus_type=%d children=%zu\n%s",
	    islands ? BU_PTBL_LEN(islands) : 0,
	    residual != NULL,
	    residual ? residual->local_brep_has_exact_mates : 0,
	    residual && residual->local_brep ?
		residual->local_brep->m_F.Count() : 0,
	    island ? island->island_type : -1,
	    island && island->nucleus ? island->nucleus->shoal_type : -1,
	    island ? BU_PTBL_LEN(island->island_children) : 0,
	    bu_vls_cstr(&messages));
    if (!reconstructed && island) {
	bu_log("source surface types: %d %d\n",
	    GetSurfaceType(source->m_F[0].SurfaceOf()),
	    GetSurfaceType(source->m_F[1].SurfaceOf()));
	for (size_t child_index = 0;
		child_index < BU_PTBL_LEN(island->island_children);
		++child_index) {
	    const struct subbrep_shoal_data *child =
		(const struct subbrep_shoal_data *)BU_PTBL_GET(
		    island->island_children, child_index);
	    bu_log("child %zu type=%d csg=%d local=%d\n", child_index,
		child->shoal_type, child->params->csg_type,
		child->local_brep != NULL);
	}
    }
    brep_to_csg_free(islands);
    bu_vls_free(&messages);
    return reconstructed;
}


static bool
cylinder_section_test(bool transpose, bool reverse)
{
    const ON_3dPoint origin(3.0, -2.0, 0.5);
    const double radius = 2.0;
    const double height = 4.0;
    const ON_3dVector axis = ON_3dVector::ZAxis;
    const ON_3dPoint base = origin + radius * ON_3dVector::XAxis;
    ON_RevSurface surface;
    surface.m_axis = ON_Line(origin, origin + axis);
    surface.m_curve = new ON_LineCurve(base, base + height * axis);
    surface.m_angle.Set(0.25, 1.75);
    surface.m_t.Set(2.0, 5.0);
    surface.m_bTransposed = transpose;
    if (!surface.IsValid())
	return false;

    const ON_Plane plane(origin + 2.0 * axis, ON_3dVector(0.3, -0.15, 1.0));
    const int angular = transpose ? 1 : 0;
    const int axial = 1 - angular;
    const ON_Interval domain = surface.Domain(axial);
    const auto endpoint = [&](double parameter) {
	ON_2dPoint uv;
	uv[angular] = parameter;
	uv[axial] = domain.Min();
	const double lower = plane.DistanceTo(surface.PointAt(uv.x, uv.y));
	uv[axial] = domain.Max();
	const double upper = plane.DistanceTo(surface.PointAt(uv.x, uv.y));
	uv[axial] = domain.ParameterAt(lower / (lower - upper));
	return uv;
    };
    ON_2dPoint start = endpoint(reverse ? 4.75 : 2.25);
    ON_2dPoint end = endpoint(reverse ? 2.25 : 4.75);
    constexpr double endpoint_roundoff = 8.0 * ON_ZERO_TOLERANCE;
    start[axial] += endpoint_roundoff;
    end[axial] -= endpoint_roundoff;
    ON_Curve *model = nullptr;
    ON_Curve *parametric = nullptr;
    if (!csg_cylinder_plane_section(&model, &parametric, surface, plane, start, end))
	return false;
    const std::unique_ptr<ON_Curve> edge(model), trim(parametric);
    constexpr int sample_intervals = 128;
    constexpr double model_tol = 1.0e-10;
    if (edge->PointAtStart().DistanceTo(surface.PointAt(start.x, start.y)) > endpoint_roundoff + model_tol ||
	edge->PointAtEnd().DistanceTo(surface.PointAt(end.x, end.y)) > endpoint_roundoff + model_tol ||
	trim->PointAtStart().DistanceTo(ON_3dPoint(start.x, start.y, 0.0)) > model_tol ||
	trim->PointAtEnd().DistanceTo(ON_3dPoint(end.x, end.y, 0.0)) > model_tol)
	return false;
    for (int sample = 0; sample <= sample_intervals; ++sample) {
	const double fraction = double(sample) / sample_intervals;
	const ON_3dPoint point = edge->PointAt(edge->Domain().ParameterAt(fraction));
	const ON_3dPoint uv = trim->PointAt(trim->Domain().ParameterAt(fraction));
	if (fabs(plane.DistanceTo(point)) > model_tol ||
	    fabs(surface.m_axis.DistanceTo(point) - radius) > model_tol ||
	    fabs(plane.DistanceTo(surface.PointAt(uv.x, uv.y))) > brep_support_tol / 10.0)
	    return false;
    }
    const ON_Plane parallel(origin, ON_3dVector::XAxis);
    model = parametric = nullptr;
    const bool rejected = !csg_cylinder_plane_section(&model, &parametric,
	surface, parallel, start, end);
    delete model;
    delete parametric;
    return rejected;
}


static bool
conical_isoparametric_section_test(bool transpose, bool reverse)
{
    const ON_3dPoint origin(3.0, -2.0, 0.5);
    const ON_3dVector axis = ON_3dVector::ZAxis;
    const ON_3dVector radial = ON_3dVector::XAxis;
    const double radius = 2.0;
    const double height = 4.0;
    ON_RevSurface surface;
    surface.m_axis = ON_Line(origin, origin + axis);
    surface.m_curve = new ON_LineCurve(origin + radius * radial,
	origin + height * axis + (radius / 2.0) * radial);
    surface.m_angle.Set(0.25, 1.75);
    surface.m_t.Set(2.0, 5.0);
    surface.m_bTransposed = transpose;
    if (!surface.IsValid())
	return false;

    const int angular = transpose ? 1 : 0;
    const int axial = 1 - angular;
    ON_2dPoint start, end;
    start[angular] = surface.Domain(angular).ParameterAt(0.25);
    end[angular] = surface.Domain(angular).ParameterAt(0.75);
    start[axial] = end[axial] = surface.Domain(axial).Mid();
    if (reverse)
	std::swap(start, end);
    const ON_3dPoint first = surface.PointAt(start.x, start.y);
    const ON_3dPoint last = surface.PointAt(end.x, end.y);
    const ON_Plane plane(first, axis);
    ON_Curve *section = nullptr;
    ON_Curve *trim = nullptr;
    if (!csg_isoparametric_plane_section(&section, &trim, surface, plane, start, end))
	return false;
    const std::unique_ptr<ON_Curve> model(section);
    const std::unique_ptr<ON_Curve> parametric(trim);
    if (!model->IsArc(&plane, nullptr, brep_support_tol / 10.0))
	return false;
    for (double fraction : {0.0, 0.25, 0.5, 0.75, 1.0}) {
	const ON_3dPoint point = model->PointAt(model->Domain().ParameterAt(fraction));
	const ON_3dPoint uv = parametric->PointAt(parametric->Domain().ParameterAt(fraction));
	if (point.DistanceTo(surface.PointAt(uv.x, uv.y)) > brep_support_tol / 10.0)
	    return false;
    }
    const ON_Plane chord_plane(first, last, first + axis);
    const bool rejected = !csg_isoparametric_plane_section(&section, &trim, surface,
	chord_plane, start, end);
    delete section;
    delete trim;
    return rejected;
}


static bool
complementary_partition_test()
{
    const double width = 4.0;
    const double cut = 1.5;
    const ON_3dPoint corners[] = {
	ON_3dPoint(0.0, 0.0, 0.0), ON_3dPoint(width, 0.0, 0.0),
	ON_3dPoint(width, width, 0.0), ON_3dPoint(0.0, width, 0.0),
	ON_3dPoint(0.0, 0.0, width), ON_3dPoint(width, 0.0, width),
	ON_3dPoint(width, width, width), ON_3dPoint(0.0, width, width)
    };
    std::unique_ptr<ON_Brep> source(ON_BrepBox(corners));
    if (!source)
	return false;
    set_test_brep_tolerances(*source);
    std::set<int> faces;
    struct csg_face_partition spec;
    spec.plane = ON_Plane(ON_3dPoint(cut, 0.0, 0.0), -ON_3dVector::XAxis);
    for (int index = 0; index < source->m_F.Count(); ++index) {
	faces.insert(index);
	const ON_Surface &surface = *source->m_F[index].SurfaceOf();
	const ON_3dPoint first = surface.PointAt(surface.Domain(0).Min(), surface.Domain(1).Min());
	const ON_3dPoint last = surface.PointAt(surface.Domain(0).Max(), surface.Domain(1).Max());
	if (!EQUAL(first.x, last.x))
	    spec.cut_faces.insert(index);
	else if (EQUAL(first.x, width))
	    spec.outside_faces.insert(index);
    }
    std::unique_ptr<ON_Brep> core;
    std::vector<std::unique_ptr<ON_Brep>> residuals;
    if (!csg_partition_outer_faces(core, residuals, *source, faces, {spec}) ||
	!core || residuals.size() != 1 || !residuals.front())
	return false;
    for (const ON_Brep *part : {core.get(), residuals.front().get()}) {
	if (!part->IsSolid() || part->m_F.Count() != source->m_F.Count())
	    return false;
	const auto *cap = part->m_F.Last()->OuterLoop();
	if (!cap || cap->TrimCount() != 4)
	    return false;
	for (int trim = 0; trim < cap->TrimCount(); ++trim) {
	    if (!cap->Trim(trim)->Edge()->IsInPlane(spec.plane, brep_support_tol))
		return false;
	}
    }
    spec.cut_faces.erase(spec.cut_faces.begin());
    const ON_Brep *previous_core = core.get();
    const ON_Brep *previous_residual = residuals.front().get();
    struct bu_vls diagnostics = BU_VLS_INIT_ZERO;
    const bool rejected = !csg_partition_outer_faces(core, residuals, *source, faces, {spec}, &diagnostics);
    const bool reported = bu_vls_strlen(&diagnostics) > 0;
    bu_vls_free(&diagnostics);
    return rejected && reported &&
	core.get() == previous_core && residuals.size() == 1 &&
	residuals.front().get() == previous_residual;
}


static bool
concave_planar_partition_test()
{
    const double notch = 1.0;
    const double width = 3.0;
    const double notch_end = width - notch;
    const double cut = (notch + width) / 2.0;
    const ON_3dPoint profile[] = {
	ON_3dPoint::Origin, ON_3dPoint(width, 0.0, 0.0), ON_3dPoint(width, notch, 0.0),
	ON_3dPoint(notch, notch, 0.0), ON_3dPoint(notch, notch_end, 0.0),
	ON_3dPoint(width, notch_end, 0.0), ON_3dPoint(width, width, 0.0), ON_3dPoint(0.0, width, 0.0)
    };
    std::unique_ptr<ON_Brep> source(ON_Brep::New());
    auto *surface = new ON_PlaneSurface(ON_xy_plane);
    for (int axis = 0; axis < 2; ++axis) {
	surface->SetDomain(axis, 0.0, width);
	surface->SetExtents(axis, surface->Domain(axis));
    }
    const int base = source->NewFace(source->AddSurface(surface)).m_face_index;
    constexpr size_t sides = sizeof(profile) / sizeof(profile[0]);
    ON_LineCurve segments[sides];
    ON_SimpleArray<ON_Curve *> curves;
    for (size_t index = 0; index < sides; ++index) {
	segments[index] = ON_LineCurve(profile[index], profile[(index + 1) % sides]);
	curves.Append(&segments[index]);
    }
    const ON_LineCurve path(ON_3dPoint::Origin, ON_3dPoint(0.0, 0.0, notch));
    if (!source->NewPlanarFaceLoop(base, ON_BrepLoop::outer, curves, true) ||
	ON_BrepExtrudeFace(*source, base, path, true) != 2)
	return false;
    set_test_brep_tolerances(*source);
    if (!source->IsValid() || !source->IsSolid())
	return false;

    std::set<int> faces;
    struct csg_face_partition spec;
    spec.plane = ON_Plane(ON_3dPoint(cut, 0.0, 0.0), -ON_3dVector::XAxis);
    for (int face = 0; face < source->m_F.Count(); ++face) {
	faces.insert(face);
	const auto &loop = *source->m_F[face].OuterLoop();
	bool inside = false;
	bool outside = false;
	for (int index = 0; index < loop.TrimCount(); ++index) {
	    const auto &edge = *loop.Trim(index)->Edge();
	    const double start = edge.PointAtStart().x;
	    const double end = edge.PointAtEnd().x;
	    inside |= std::min(start, end) < cut;
	    outside |= std::max(start, end) > cut;
	}
	if (inside && outside)
	    spec.cut_faces.insert(face);
	else if (outside)
	    spec.outside_faces.insert(face);
    }
    std::unique_ptr<ON_Brep> core;
    std::vector<std::unique_ptr<ON_Brep>> residuals;
    if (!csg_partition_outer_faces(core, residuals, *source, faces, {spec}) || residuals.size() != 1)
	return false;
    for (const ON_Brep *part : {core.get(), residuals.front().get()}) {
	if (!part->IsValid() || !part->IsSolid())
	    return false;
	int caps = 0;
	for (int face = 0; face < part->m_F.Count(); ++face) {
	    const auto &loop = *part->m_F[face].OuterLoop();
	    int on_plane = 0;
	    for (int index = 0; index < loop.TrimCount(); ++index)
		on_plane += loop.Trim(index)->Edge()->IsInPlane(spec.plane, brep_support_tol);
	    caps += on_plane == loop.TrimCount();
	}
	if (caps != 2)
	    return false;
    }
    return true;
}


static bool
projected_shell_test(bool transformed)
{
    auto source = warped_cap_brep();
    if (!source)
	return false;
    const double width = source->BoundingBox().Max().x;
    const double margin = width / 4.0;
    const ON_BoundingBox window(ON_3dPoint(margin, margin, -width),
	ON_3dPoint(width - margin, width - margin, width));
    ON_Plane frame(ON_3dPoint::Origin, -ON_3dVector::ZAxis);
    if (!frame.CreateFromFrame(ON_3dPoint(0.0, width, 0.0),
	    ON_3dVector::XAxis, -ON_3dVector::YAxis))
	return false;
    if (transformed) {
	ON_Xform rotation;
	rotation.Rotation(ON_PI / 5.0, ON_3dVector(1.0, 2.0, 3.0), ON_3dPoint::Origin);
	const ON_Xform displacement = ON_Xform::TranslationTransformation(width, -width, width);
	const ON_Xform transform = displacement * rotation;
	if (!source->Transform(transform) || !frame.Transform(transform))
	    return false;
    }

    int seed = -1;
    for (int face = 0; face < source->m_F.Count(); ++face) {
	if (!source->m_F[face].SurfaceOf()->IsPlanar(nullptr, brep_support_tol)) {
	    seed = face;
	    break;
	}
    }
    struct bu_vls diagnostics = BU_VLS_INIT_ZERO;
    auto shell = csg_projected_face_shell(*source, seed, frame, window, &diagnostics);
    if (!shell)
	bu_log("%s", bu_vls_addr(&diagnostics));
    bu_vls_free(&diagnostics);
    if (!shell || !has_expected_source_faces(*shell))
	return false;

    const auto &original = source->m_F[seed];
    const auto &copied = shell->m_F[0];
    for (double u : {original.Domain(0).Min(), original.Domain(0).Mid(), original.Domain(0).Max()}) {
	for (double v : {original.Domain(1).Min(), original.Domain(1).Mid(), original.Domain(1).Max()}) {
	    if (original.PointAt(u, v).DistanceTo(copied.PointAt(u, v)) > ON_ZERO_TOLERANCE)
		return false;
	}
    }
    const ON_BoundingBox full_window(ON_3dPoint(-margin, -margin, -width),
	ON_3dPoint(width + margin, width + margin, width));
    return !csg_projected_face_shell(*source, seed, frame, full_window);
}


int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 1)
	return 1;
    if (!analytic_collar_test(false) || !analytic_collar_test(true))
	return 2;
    if (!analytic_mating_face_test())
	return 3;
    if (!complementary_partition_test()) {
	bu_log("complementary planar partition failed\n");
	return 7;
    }
    if (!concave_planar_partition_test()) {
	bu_log("concave planar partition failed\n");
	return 8;
    }
    if (!projected_shell_test(false) || !projected_shell_test(true)) {
	bu_log("projected shell construction failed\n");
	return 9;
    }
    for (bool transpose : {false, true}) {
	for (bool reverse : {false, true}) {
	    if (!cylinder_section_test(transpose, reverse)) {
		bu_log("cylindrical cap section failed: transpose=%d reverse=%d\n", transpose, reverse);
		return 6;
	    }
	    if (!conical_isoparametric_section_test(transpose, reverse)) {
		bu_log("conical cap section failed: transpose=%d reverse=%d\n", transpose, reverse);
		return 10;
	    }
	}
    }

    std::unique_ptr<ON_Brep> source = warped_cap_brep();
    ON_wString validation_messages;
    ON_TextLog validation_log(validation_messages);
    const bool valid = source && source->IsValid(&validation_log);
    if (!source || !valid || !source->IsSolid() ||
	    !has_expected_source_faces(*source)) {
	ON_String messages(validation_messages);
	bu_log("source: present=%d valid=%d solid=%d faces=%d expected=%d\n%s",
	    source.get() != NULL, valid,
	    source && source->IsSolid(), source ? source->m_F.Count() : 0,
	    source && has_expected_source_faces(*source), messages.Array());
	return 4;
    }

    struct bu_vls messages = BU_VLS_INIT_ZERO;
    struct bu_ptbl *islands = brep_to_csg(&messages, source.get());
    const struct subbrep_island_data *island = islands &&
	BU_PTBL_LEN(islands) == 1 ?
	(const struct subbrep_island_data *)BU_PTBL_GET(islands, 0) : NULL;
    const struct subbrep_shoal_data *residual = residual_shoal(island);
    const bool closed_residual = residual && residual->local_brep->IsValid() &&
	residual->local_brep->IsSolid();
    const bool analytic_mates_retained = closed_residual &&
	residual->local_brep->m_F.Count() == source->m_F.Count() &&
	has_expected_source_faces(*residual->local_brep);
    const bool planar_cap_recorded = analytic_mates_retained &&
	residual->params->have_implicit_plane;

    if (!closed_residual || !analytic_mates_retained ||
	    !planar_cap_recorded)
	bu_log("residual: islands=%zu found=%d closed=%d mates=%d cap=%d\n%s",
	    islands ? BU_PTBL_LEN(islands) : 0, residual != NULL,
	    closed_residual, analytic_mates_retained, planar_cap_recorded,
	    bu_vls_cstr(&messages));
    brep_to_csg_free(islands);
    bu_vls_free(&messages);
    return closed_residual && analytic_mates_retained &&
	planar_cap_recorded ? 0 : 5;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: stroustrup
// End:
// ex: shiftwidth=4 tabstop=8
