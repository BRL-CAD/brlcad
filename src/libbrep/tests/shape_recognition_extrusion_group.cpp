/* S H A P E _ R E C O G N I T I O N _ E X T R U S I O N _ G R O U P . C P P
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

#include <common.h>

#include <iostream>
#include <memory>
#include <vector>

#include <bu/app.h>
#include <bu/malloc.h>
#include <shape_recognition/shape_recognition.h>

#include "shape_recognition_extrusion_fixture.h"

static std::vector<int>
all_loops(const ON_Brep &brep)
{
    std::vector<int> loops;
    loops.reserve((size_t)brep.m_L.Count());
    for (int loop_index = 0; loop_index < brep.m_L.Count(); ++loop_index)
	loops.push_back(loop_index);
    return loops;
}

static int
group_count(const ON_Brep &brep,
    std::vector<struct extrusion_loop_group> *groups = NULL)
{
    std::vector<int> loops = all_loops(brep);
    std::vector<struct extrusion_loop_group> local_groups;
    if (!groups)
	groups = &local_groups;
    return exact_extrusion_loop_groups(groups, &brep, loops.data(),
	(int)loops.size());
}

static std::unique_ptr<ON_Brep>
cylinder_brep(bool cap_bottom, bool cap_top)
{
    const ON_Cylinder cylinder(ON_Circle(ON_xy_plane, 2.0), 5.0);
    return std::unique_ptr<ON_Brep>(ON_BrepCylinder(cylinder, cap_bottom,
	cap_top));
}

static int
upper_boundary_edge(const ON_Brep &brep)
{
    int selected = -1;
    double selected_height = -DBL_MAX;
    for (int edge_index = 0; edge_index < brep.m_E.Count(); ++edge_index) {
	const ON_BrepEdge &edge = brep.m_E[edge_index];
	ON_3dPoint start;
	ON_3dPoint end;
	if (!edge.EvPoint(edge.Domain().Min(), start) ||
		!edge.EvPoint(edge.Domain().Max(), end))
	    continue;
	if (fabs(start.z - end.z) > ON_ZERO_TOLERANCE)
	    continue;
	const double height = 0.5 * (start.z + end.z);
	if (height > selected_height) {
	    selected = edge_index;
	    selected_height = height;
	}
    }
    return selected;
}

static bool
accepts_capped_cylinder()
{
    std::unique_ptr<ON_Brep> brep = cylinder_brep(true, true);
    if (!brep || !brep->IsValid() || !brep->IsSolid())
	return false;

    std::vector<struct extrusion_loop_group> groups;

    std::vector<int> loops = all_loops(*brep);
    struct extrusion_group_diagnostics diagnostics = {};
    const int count = exact_extrusion_loop_groups(&groups, brep.get(),
	loops.data(), (int)loops.size(), &diagnostics);
    if (count != 1 || groups.size() != 1) {
	std::cerr << "Bezier extrusion: candidates="
	    << diagnostics.candidate_count << ", attempts="
	    << diagnostics.attempts.size();
	if (!diagnostics.attempts.empty())
	    std::cerr << ", rejection="
		<< diagnostics.attempts[0].rejection;
	std::cerr << std::endl;
	return false;
    }
    return groups[0].loops.size() == 1 &&
	groups[0].boundary_edges[0].size() == 1 &&
	groups[0].boundary_edges[1].size() == 1 &&
	fabs(groups[0].translation.Length() - 5.0) <= ON_ZERO_TOLERANCE;
}

static bool
accepts_capped_bezier_extrusion()
{
    std::unique_ptr<ON_Brep> brep = bezier_extrusion_brep();
    if (!brep) {
	std::cerr << "Bezier extrusion construction failed" << std::endl;
	return false;
    }
    ON_wString validation_messages;
    ON_TextLog validation_log(validation_messages);
    if (!brep->IsValid(&validation_log) || !brep->IsSolid()) {
	ON_String messages(validation_messages);
	std::cerr << "Bezier extrusion is invalid: " << messages.Array()
	    << std::endl;
	return false;
    }

    std::vector<struct extrusion_loop_group> groups;
    if (group_count(*brep, &groups) != 1 || groups.size() != 1)
	return false;
    return groups[0].loops.size() == 1 &&
	groups[0].boundary_edges[0].size() == 1 &&
	groups[0].boundary_edges[1].size() == 1 &&
	fabs(groups[0].translation.Length() - 5.0) <= ON_ZERO_TOLERANCE;
}

static bool
accepts_trimmed_support_extrusion()
{
    std::unique_ptr<ON_Brep> brep = bezier_extrusion_brep();
    if (!brep)
	return false;

    ON_BrepFace *side = NULL;
    int path_direction = -1;
    ON_3dVector original_sweep;
    for (int face_index = 0; face_index < brep->m_F.Count(); ++face_index) {
	ON_BrepFace &face = brep->m_F[face_index];
	if (face.SurfaceOf() &&
		!face.SurfaceOf()->IsPlanar(NULL, BREP_PLANAR_TOL) &&
		exact_translational_surface(face.SurfaceOf(), &path_direction,
		    &original_sweep)) {
	    side = &face;
	    break;
	}
    }
    if (!side)
	return false;

    std::unique_ptr<ON_NurbsSurface> extended(new ON_NurbsSurface());
    if (side->SurfaceOf()->GetNurbForm(*extended) <= 0 ||
	extended->CVCount(path_direction) != 2)
	return false;
    const int profile_direction = 1 - path_direction;
    for (int profile_index = 0;
	    profile_index < extended->CVCount(profile_direction);
	    ++profile_index) {
	for (int path_index = 0; path_index < 2; ++path_index) {
	    const int u = path_direction == 0 ? path_index : profile_index;
	    const int v = path_direction == 0 ? profile_index : path_index;
	    ON_3dPoint point;
	    if (!extended->GetCV(u, v, point))
		return false;
	    point += (path_index == 0 ? -0.5 : 0.5) * original_sweep;
	    if (!extended->SetCV(u, v, point))
		return false;
	}
    }
    const ON_Interval original_domain =
	extended->Domain(path_direction);
    if (!extended->SetDomain(path_direction,
	original_domain.Min() - 0.5 * original_domain.Length(),
	original_domain.Max() + 0.5 * original_domain.Length()))
	return false;
    const int surface_index = brep->AddSurface(extended.get());
    if (surface_index < 0)
	return false;
    side->m_si = surface_index;
    side->SetProxySurface(extended.release());

    std::vector<struct extrusion_loop_group> groups;
    if (group_count(*brep, &groups) != 1 || groups.size() != 1)
	return false;
    return fabs(groups[0].translation.Length() - 5.0) <=
	ON_ZERO_TOLERANCE;
}

static bool
converts_capped_bezier_extrusion()
{
    std::unique_ptr<ON_Brep> brep = bezier_extrusion_brep();
    if (!brep)
	return false;
    struct bu_vls messages = BU_VLS_INIT_ZERO;
    struct bu_ptbl *islands = brep_to_csg(&messages, brep.get());
    const bool converted = islands && BU_PTBL_LEN(islands) == 1 &&
	((struct subbrep_island_data *)BU_PTBL_GET(islands, 0))->island_type ==
	    EXTRUSION &&
	((struct subbrep_island_data *)BU_PTBL_GET(islands, 0))->nucleus->params->
	    profile_curve_cnt == 1;
    brep_to_csg_free(islands);
    bu_vls_free(&messages);
    return converted;
}

static bool
converts_capped_rational_extrusion()
{
    std::unique_ptr<ON_Brep> brep = bezier_extrusion_brep(true);
    if (!brep)
	return false;
    struct bu_vls messages = BU_VLS_INIT_ZERO;
    struct bu_ptbl *islands = brep_to_csg(&messages, brep.get());
    const bool converted = islands && BU_PTBL_LEN(islands) == 1 &&
	((struct subbrep_island_data *)BU_PTBL_GET(islands, 0))->island_type ==
	    EXTRUSION &&
	((struct subbrep_island_data *)BU_PTBL_GET(islands, 0))->nucleus->params->
	    profile_curve_cnt == 1 &&
	((struct subbrep_island_data *)BU_PTBL_GET(islands, 0))->nucleus->params->
	    profile_curves[0]->IsRational();
    brep_to_csg_free(islands);
    bu_vls_free(&messages);
    return converted;
}

static bool
converts_bezier_through_hole()
{
    std::unique_ptr<ON_Brep> brep = bezier_extrusion_brep(false, true);
    if (!brep || !brep->IsValid() || !brep->IsSolid())
	return false;
    struct bu_vls messages = BU_VLS_INIT_ZERO;
    struct bu_ptbl *islands = brep_to_csg(&messages, brep.get());
    bool converted = islands && BU_PTBL_LEN(islands) == 2;
    const struct subbrep_island_data *positive = NULL;
    const struct subbrep_island_data *hole = NULL;
    for (size_t index = 0; converted && index < BU_PTBL_LEN(islands);
	    ++index) {
	const struct subbrep_island_data *island =
	    (struct subbrep_island_data *)BU_PTBL_GET(islands, index);
	if (island->island_type == EXTRUSION)
	    hole = island;
	else
	    positive = island;
    }
    converted = converted && positive && hole && hole->nucleus &&
	hole->nucleus->params->bool_op == '-' &&
	BU_PTBL_LEN(positive->subtractions) == 1 &&
	BU_PTBL_GET(positive->subtractions, 0) == (long *)hole;
    brep_to_csg_free(islands);
    bu_vls_free(&messages);
    return converted;
}

static bool
rejects_unmated_boundaries()
{
    std::unique_ptr<ON_Brep> brep = cylinder_brep(false, false);
    if (!brep)
	return false;
    std::vector<int> loops = all_loops(*brep);
    std::vector<struct extrusion_loop_group> groups;
    struct extrusion_group_diagnostics diagnostics = {};
    return exact_extrusion_loop_groups(&groups, brep.get(), loops.data(),
	(int)loops.size(), &diagnostics) == 0 &&
	diagnostics.candidate_count == 1 &&
	diagnostics.attempts.size() == 1 &&
	diagnostics.attempts[0].rejection ==
	    EXTRUSION_GROUP_UNMATED_BOUNDARY;
}

static bool
rejects_nontranslated_boundary()
{
    std::unique_ptr<ON_Brep> brep = cylinder_brep(true, true);
    if (!brep)
	return false;
    const int edge_index = upper_boundary_edge(*brep);
    if (edge_index < 0)
	return false;
    const int curve_index = brep->m_E[edge_index].m_c3i;
    if (curve_index < 0 || curve_index >= brep->m_C3.Count())
	return false;
    ON_Curve *curve = brep->m_C3[curve_index];
    if (!curve)
	return false;
    const ON_Xform shift = ON_Xform::TranslationTransformation(
	ON_3dVector(0.01, 0.0, 0.0));
    if (!curve->Transform(shift))
	return false;
    std::vector<int> loops = all_loops(*brep);
    std::vector<struct extrusion_loop_group> groups;
    struct extrusion_group_diagnostics diagnostics = {};
    return exact_extrusion_loop_groups(&groups, brep.get(), loops.data(),
	(int)loops.size(), &diagnostics) == 0 &&
	diagnostics.attempts.size() == 1 &&
	diagnostics.attempts[0].rejection ==
	    EXTRUSION_GROUP_BOUNDARY_CURVE_MISMATCH;
}

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    (void)argc;

    if (!accepts_capped_cylinder())
	return 1;
    if (!accepts_capped_bezier_extrusion())
	return 2;
    if (!accepts_trimmed_support_extrusion())
	return 3;
    if (!converts_capped_bezier_extrusion())
	return 4;
    if (!converts_capped_rational_extrusion())
	return 5;
    if (!converts_bezier_through_hole())
	return 6;
    if (!rejects_unmated_boundaries())
	return 7;
    if (!rejects_nontranslated_boundary())
	return 8;
    return 0;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: stroustrup
// End:
// ex: shiftwidth=4 tabstop=8
