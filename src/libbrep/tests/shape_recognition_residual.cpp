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
    brep->SetTolerancesBoxesAndFlags(false);
    for (int edge_index = 0; edge_index < brep->m_E.Count(); ++edge_index)
	if (brep->m_E[edge_index].m_tolerance < 0.0)
	    brep->m_E[edge_index].m_tolerance = ON_ZERO_TOLERANCE;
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
    brep->SetTolerancesBoxesAndFlags(false);
    for (int edge_index = 0; edge_index < brep->m_E.Count(); ++edge_index)
	if (brep->m_E[edge_index].m_tolerance < 0.0)
	    brep->m_E[edge_index].m_tolerance = ON_ZERO_TOLERANCE;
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
analytic_collar_test()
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

    ON_Plane backing;
    if (!brep_csg_analytic_backing_plane(backing, source.get(),
	    general_face))
	return false;
    int cap_face = -1;
    std::unique_ptr<ON_Brep> residual(brep_csg_analytic_face_solid(
	source.get(), general_face, backing, &cap_face));
    if (!residual)
	return false;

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


int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 1)
	return 1;
    if (!analytic_collar_test())
	return 2;
    if (!analytic_mating_face_test())
	return 3;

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
