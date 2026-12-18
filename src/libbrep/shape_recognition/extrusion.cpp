/*       S H A P E _ R E C O G N I T I O N _ E X T R U S I O N . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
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

#include <common.h>

#include <cmath>
#include <map>
#include <queue>
#include <set>
#include <vector>

#include <bu/malloc.h>
#include <shape_recognition/shape_recognition.h>

static double
model_tolerance(double scale)
{
    return ON_ZERO_TOLERANCE * std::max(1.0, scale);
}

static bool
same_sweep(const ON_3dVector &first, const ON_3dVector &second)
{
    const double scale = std::max(first.Length(), second.Length());
    return first.IsParallelTo(second, VUNITIZE_TOL) != 0 &&
	fabs(first.Length() - second.Length()) <= model_tolerance(scale);
}

static bool
edge_level(const ON_BrepEdge &edge, const ON_3dVector &axis,
    double *level)
{
    ON_NurbsCurve curve;
    if (!edge.GetNurbForm(curve) || !curve.IsValid())
	return false;

    /* A NURBS curve lies in the plane when all controls do: its image is
     * contained in their convex hull.  This avoids accepting a boundary
     * from a finite set of curve samples. */
    double minimum = DBL_MAX;
    double maximum = -DBL_MAX;
    double scale = 1.0;
    for (int control_index = 0; control_index < curve.CVCount();
	    ++control_index) {
	ON_3dPoint point;
	if (!curve.GetCV(control_index, point) || !point.IsValid())
	    return false;
	const double projection = point * axis;
	minimum = std::min(minimum, projection);
	maximum = std::max(maximum, projection);
	scale = std::max(scale, point.MaximumCoordinate());
    }
    if (maximum - minimum > BREP_PLANAR_TOL + model_tolerance(scale))
	return false;
    *level = 0.5 * (minimum + maximum);
    return true;
}

static bool
closed_boundary(const ON_Brep &brep, const std::set<int> &edges)
{
    /* Degree two at every incident vertex permits multiple closed networks,
     * which is required for profiles containing holes, but rejects open and
     * branching boundaries. */
    std::map<int, int> vertex_degree;
    for (int edge_index : edges) {
	const ON_BrepEdge &edge = brep.m_E[edge_index];
	if (edge.m_vi[0] < 0 || edge.m_vi[1] < 0)
	    return false;
	vertex_degree[edge.m_vi[0]]++;
	vertex_degree[edge.m_vi[1]]++;
    }
    if (vertex_degree.empty())
	return false;
    for (const auto &entry : vertex_degree) {
	if (entry.second != 2)
	    return false;
    }
    return true;
}

static bool
normalized_knots_match(const ON_NurbsCurve &first,
    const ON_NurbsCurve &second, bool reverse)
{
    if (first.KnotCount() != second.KnotCount())
	return false;
    const double first_begin = first.Knot(0);
    const double first_span = first.Knot(first.KnotCount() - 1) - first_begin;
    const double second_begin = second.Knot(0);
    const double second_span = second.Knot(second.KnotCount() - 1) -
	second_begin;
    if (!(first_span > 0.0) || !(second_span > 0.0))
	return false;
    /* Knot domains may differ without changing curve geometry.  Compare
     * normalized vectors, including the reflected vector for reversal. */
    for (int knot_index = 0; knot_index < first.KnotCount(); ++knot_index) {
	const int second_index = reverse ? second.KnotCount() - 1 - knot_index :
	    knot_index;
	const double first_knot = (first.Knot(knot_index) - first_begin) /
	    first_span;
	double second_knot = (second.Knot(second_index) - second_begin) /
	    second_span;
	if (reverse)
	    second_knot = 1.0 - second_knot;
	if (fabs(first_knot - second_knot) > ON_ZERO_TOLERANCE)
	    return false;
    }
    return true;
}

static bool
translated_curves_match(const ON_BrepEdge &lower_edge,
    const ON_BrepEdge &upper_edge, const ON_3dVector &translation,
    bool reverse)
{
    ON_NurbsCurve lower;
    ON_NurbsCurve upper;
    if (!lower_edge.GetNurbForm(lower) || !upper_edge.GetNurbForm(upper) ||
	!lower.IsValid() || !upper.IsValid() ||
	lower.Order() != upper.Order() ||
	lower.CVCount() != upper.CVCount() ||
	lower.IsRational() != upper.IsRational() ||
	!normalized_knots_match(lower, upper, reverse))
	return false;

    /* Homogeneous controls may all be scaled by one nonzero constant without
     * changing a rational curve.  Per-control scaling would change it. */
    double weight_ratio = 1.0;
    bool have_weight_ratio = false;
    for (int control_index = 0; control_index < lower.CVCount();
	    ++control_index) {
	const int upper_index = reverse ? upper.CVCount() - 1 - control_index :
	    control_index;
	ON_3dPoint lower_point;
	ON_3dPoint upper_point;
	ON_4dPoint lower_homogeneous;
	ON_4dPoint upper_homogeneous;
	if (!lower.GetCV(control_index, lower_point) ||
		!upper.GetCV(upper_index, upper_point) ||
		!lower.GetCV(control_index, lower_homogeneous) ||
		!upper.GetCV(upper_index, upper_homogeneous))
	    return false;
	const double scale = std::max({1.0, lower_point.MaximumCoordinate(),
	    upper_point.MaximumCoordinate(), translation.Length()});
	if ((upper_point - lower_point - translation).Length() >
		model_tolerance(scale))
	    return false;
	if (!lower.IsRational())
	    continue;
	if (fabs(lower_homogeneous.w) <= ON_ZERO_TOLERANCE ||
		fabs(upper_homogeneous.w) <= ON_ZERO_TOLERANCE)
	    return false;
	const double candidate_ratio = upper_homogeneous.w /
	    lower_homogeneous.w;
	if (!have_weight_ratio) {
	    weight_ratio = candidate_ratio;
	    have_weight_ratio = true;
	} else if (fabs(candidate_ratio - weight_ratio) >
		model_tolerance(std::max(fabs(candidate_ratio),
		    fabs(weight_ratio)))) {
	    return false;
	}
    }
    return true;
}

static bool
translated_edges_match(const ON_BrepEdge &lower_edge,
    const ON_BrepEdge &upper_edge, const ON_3dVector &translation)
{
    return translated_curves_match(lower_edge, upper_edge, translation,
	false) || translated_curves_match(lower_edge, upper_edge, translation,
	true);
}

static bool
paired_boundaries(const ON_Brep &brep,
    const std::set<int> (&boundary_edges)[2],
    const ON_3dVector &translation)
{
    if (boundary_edges[0].size() != boundary_edges[1].size())
	return false;

    std::set<int> unmatched_upper = boundary_edges[1];
    for (int lower_index : boundary_edges[0]) {
	bool matched = false;
	for (auto upper_it = unmatched_upper.begin();
		upper_it != unmatched_upper.end(); ++upper_it) {
	    if (!translated_edges_match(brep.m_E[lower_index],
		    brep.m_E[*upper_it], translation))
		continue;
	    unmatched_upper.erase(upper_it);
	    matched = true;
	    break;
	}
	if (!matched)
	    return false;
    }
    return unmatched_upper.empty();
}

static bool
validate_group(const ON_Brep &brep, const std::set<int> &active_loops,
    struct extrusion_loop_group *group,
    enum extrusion_group_rejection *rejection)
{
    *rejection = EXTRUSION_GROUP_INVALID_TOPOLOGY;
    /* Interior edges occur twice.  Every edge used once must belong to one
     * of two closed cap networks on planes normal to the sweep. */
    std::map<int, int> edge_uses;
    for (int loop_index : group->loops) {
	const ON_BrepLoop &loop = brep.m_L[loop_index];
	for (int trim_offset = 0; trim_offset < loop.TrimCount();
		++trim_offset) {
	    const ON_BrepTrim *trim = loop.Trim(trim_offset);
	    if (!trim || trim->m_ei < 0)
		return false;
	    edge_uses[trim->m_ei]++;
	}
    }

    std::map<int, double> levels;
    ON_3dVector axis = group->translation;
    if (!axis.Unitize()) {
	*rejection = EXTRUSION_GROUP_ZERO_SWEEP;
	return false;
    }
    double minimum_level = DBL_MAX;
    double maximum_level = -DBL_MAX;
    for (const auto &edge_use : edge_uses) {
	if (edge_use.second == 2)
	    continue;
	if (edge_use.second != 1)
	    return false;
	bool has_active_neighbor = false;
	const ON_BrepEdge &edge = brep.m_E[edge_use.first];
	for (int trim_offset = 0; trim_offset < edge.TrimCount();
		++trim_offset) {
	    const ON_BrepTrim *trim = edge.Trim(trim_offset);
	    const ON_BrepLoop *loop = trim ? trim->Loop() : NULL;
	    if (loop && active_loops.find(loop->m_loop_index) !=
		    active_loops.end() && group->loops.find(
		    loop->m_loop_index) == group->loops.end()) {
		has_active_neighbor = true;
		break;
	    }
	}
	if (!has_active_neighbor) {
	    *rejection = EXTRUSION_GROUP_UNMATED_BOUNDARY;
	    return false;
	}
	double level = 0.0;
	if (!edge_level(edge, axis, &level)) {
	    *rejection = EXTRUSION_GROUP_NONPLANAR_BOUNDARY;
	    return false;
	}
	levels[edge_use.first] = level;
	minimum_level = std::min(minimum_level, level);
	maximum_level = std::max(maximum_level, level);
    }

    const double actual_length = maximum_level - minimum_level;
    /* Trims may select only part of a larger translational support surface.
     * The two boundary planes define the finite primitive height; translated
     * curve matching below proves that this span is geometrically valid. */
    if (levels.empty() || !(actual_length > ON_ZERO_TOLERANCE)) {
	*rejection = EXTRUSION_GROUP_DEGENERATE_BOUNDARY_SPAN;
	return false;
    }

    group->boundary_edges[0].clear();
    group->boundary_edges[1].clear();
    for (const auto &entry : levels) {
	if (fabs(entry.second - minimum_level) <= BREP_PLANAR_TOL) {
	    group->boundary_edges[0].insert(entry.first);
	} else if (fabs(entry.second - maximum_level) <= BREP_PLANAR_TOL) {
	    group->boundary_edges[1].insert(entry.first);
	} else {
	    *rejection = EXTRUSION_GROUP_MULTIPLE_BOUNDARY_LEVELS;
	    return false;
	}
    }

    group->translation = actual_length * axis;
    if (!closed_boundary(brep, group->boundary_edges[0]) ||
	!closed_boundary(brep, group->boundary_edges[1])) {
	*rejection = EXTRUSION_GROUP_OPEN_BOUNDARY;
	return false;
    }
    if (!paired_boundaries(brep, group->boundary_edges,
	    group->translation)) {
	*rejection = EXTRUSION_GROUP_BOUNDARY_CURVE_MISMATCH;
	return false;
    }
    *rejection = EXTRUSION_GROUP_ACCEPTED;
    return true;
}

static bool
append_boundary_component(std::vector<ON_NurbsCurve *> *curves,
    const ON_Brep &brep, std::set<int> *remaining, int first_edge)
{
    const ON_BrepEdge &first = brep.m_E[first_edge];
    if (first.m_vi[0] < 0 || first.m_vi[1] < 0)
	return false;

    const int first_vertex = first.m_vi[0];
    int current_vertex = first_vertex;
    int current_edge = first_edge;
    do {
	const ON_BrepEdge &edge = brep.m_E[current_edge];
	const bool reverse = edge.m_vi[1] == current_vertex;
	if ((!reverse && edge.m_vi[0] != current_vertex) ||
		remaining->erase(current_edge) != 1)
	    return false;

	ON_NurbsCurve *curve = new ON_NurbsCurve();
	if (!edge.GetNurbForm(*curve) || !curve->IsValid() ||
		(reverse && !curve->Reverse())) {
	    delete curve;
	    return false;
	}
	curves->push_back(curve);
	current_vertex = reverse ? edge.m_vi[0] : edge.m_vi[1];
	if (current_vertex == first_vertex)
	    return true;

	current_edge = -1;
	for (int candidate : *remaining) {
	    const ON_BrepEdge &candidate_edge = brep.m_E[candidate];
	    if (candidate_edge.m_vi[0] == current_vertex ||
		    candidate_edge.m_vi[1] == current_vertex) {
		current_edge = candidate;
		break;
	    }
	}
    } while (current_edge >= 0);

    return false;
}

static void
free_profile_curves(std::vector<ON_NurbsCurve *> *curves)
{
    for (ON_NurbsCurve *curve : *curves)
	delete curve;
    curves->clear();
}

static bool
supported_profile_curve(const ON_NurbsCurve &curve)
{
    if (!curve.IsRational())
	return true;
    for (int control_index = 0; control_index < curve.CVCount();
	    ++control_index) {
	const double weight = curve.Weight(control_index);
	if (!std::isfinite(weight) || weight <= DBL_MIN)
	    return false;
    }
    return true;
}

static bool
set_extrusion_params(struct subbrep_shoal_data *shoal,
    const struct extrusion_loop_group &group, char bool_op)
{
    if (!shoal || !shoal->i || !shoal->i->brep || !shoal->i->obj_cnt)
	return false;

    const ON_Brep &brep = *shoal->i->brep;
    std::vector<ON_NurbsCurve *> profile_curves;
    std::set<int> remaining = group.boundary_edges[0];
    while (!remaining.empty()) {
	const int first_edge = *remaining.begin();
	if (!append_boundary_component(&profile_curves, brep, &remaining,
		first_edge)) {
	    free_profile_curves(&profile_curves);
	    return false;
	}
    }
    if (profile_curves.empty())
	return false;
    for (const ON_NurbsCurve *curve : profile_curves) {
	if (!supported_profile_curve(*curve)) {
	    free_profile_curves(&profile_curves);
	    return false;
	}
    }

    ON_3dVector axis = group.translation;
    if (!axis.Unitize()) {
	free_profile_curves(&profile_curves);
	return false;
    }
    const ON_3dPoint origin = profile_curves[0]->PointAtStart();
    const ON_Plane plane(origin, axis);
    if (!plane.IsValid()) {
	free_profile_curves(&profile_curves);
	return false;
    }

    struct csg_object_params *params = shoal->params;
    params->csg_id = (*(shoal->i->obj_cnt))++;
    params->csg_type = EXTRUSION;
    params->bool_op = bool_op;
    params->negative = bool_op == '-' ? -1 : 1;
    BN_VMOVE(params->origin, origin);
    BN_VMOVE(params->hv, group.translation);
    BN_VMOVE(params->u_vec, plane.xaxis);
    BN_VMOVE(params->v_vec, plane.yaxis);
    params->profile_curve_cnt = profile_curves.size();
    params->profile_curves = (ON_NurbsCurve **)bu_calloc(
	params->profile_curve_cnt, sizeof(ON_NurbsCurve *),
	"extrusion profile curves");
    for (size_t curve_index = 0; curve_index < profile_curves.size();
	    ++curve_index)
	params->profile_curves[curve_index] = profile_curves[curve_index];

    shoal->shoal_type = EXTRUSION;
    shoal->shoal_id = params->csg_id;
    std::set<int> source_loops = group.loops;
    set_to_array(&shoal->shoal_loops, &shoal->shoal_loops_cnt,
	&source_loops);
    return true;
}

static char
extrusion_group_boolean(const struct subbrep_island_data *island,
    const struct extrusion_loop_group &group)
{
    const ON_Brep &brep = *island->brep;
    std::set<int> island_loops;
    array_to_set(&island_loops, island->island_loops,
	island->island_loops_cnt);
    int classification = 0;
    for (int boundary = 0; boundary < 2; ++boundary) {
	for (int edge_index : group.boundary_edges[boundary]) {
	    const ON_BrepEdge &edge = brep.m_E[edge_index];
	    const ON_BrepTrim *side_trim = NULL;
	    const ON_BrepTrim *cap_trim = NULL;
	    for (int trim_index = 0; trim_index < edge.TrimCount();
		    ++trim_index) {
		const ON_BrepTrim *trim = edge.Trim(trim_index);
		const ON_BrepLoop *loop = trim ? trim->Loop() : NULL;
		if (!loop || island_loops.find(loop->m_loop_index) ==
			island_loops.end())
		    continue;
		if (group.loops.find(loop->m_loop_index) != group.loops.end())
		    side_trim = trim;
		else
		    cap_trim = trim;
	    }
	    if (!side_trim || !cap_trim)
		return '\0';

	    const ON_BrepLoop *cap_loop = cap_trim->Loop();
	    const ON_BrepFace *cap_face = cap_loop ? cap_loop->Face() : NULL;
	    if (!cap_face || (cap_loop->m_type != ON_BrepLoop::outer &&
		    cap_loop->m_type != ON_BrepLoop::inner) ||
		    !cap_face->SurfaceOf()->IsPlanar(NULL, BREP_PLANAR_TOL))
		return '\0';
	    const ON_3dPoint cap_uv = cap_trim->PointAt(
		cap_trim->Domain().Mid());
	    ON_3dPoint boundary_point;
	    ON_3dVector normal;
	    if (!cap_face->SurfaceOf()->EvNormal(cap_uv.x, cap_uv.y,
		    boundary_point, normal))
		return '\0';
	    if (cap_face->m_bRev)
		normal.Reverse();

	    ON_3dPointArray side_samples;
	    append_loop_interior_samples(&side_samples, side_trim->Loop());
	    double signed_distance = 0.0;
	    for (int sample_index = 0; sample_index < side_samples.Count();
		    ++sample_index) {
		const double distance = (side_samples[sample_index] -
		    boundary_point) * normal;
		if (fabs(distance) > fabs(signed_distance))
		    signed_distance = distance;
	    }
	    if (fabs(signed_distance) <= BREP_PLANAR_TOL)
		return '\0';
	    const int loop_sign = cap_loop->m_type == ON_BrepLoop::inner ?
		-1 : 1;
	    const int edge_classification = signed_distance * loop_sign > 0.0 ?
		1 : -1;
	    if (classification && classification != edge_classification)
		return '\0';
	    classification = edge_classification;
	}
    }
    return classification > 0 ? 'u' : classification < 0 ? '-' : '\0';
}

int
island_extrusion_shoals(struct subbrep_island_data *island,
    std::set<int> *active_loops)
{
    if (!island || !active_loops || !island->brep ||
	    !island->face_surface_types || !island->obj_cnt)
	return 0;

    std::vector<struct extrusion_loop_group> groups;
    exact_extrusion_loop_groups(&groups, island->brep,
	island->island_loops, island->island_loops_cnt);
    int converted = 0;
    for (const struct extrusion_loop_group &group : groups) {
	bool has_general_surface = false;
	for (int loop_index : group.loops) {
	    const ON_BrepFace *face = island->brep->m_L[loop_index].Face();
	    has_general_surface |= ((surface_t *)island->face_surface_types)
		[face->m_face_index] == SURFACE_GENERAL;
	}
	if (!has_general_surface)
	    continue;
	const char bool_op = extrusion_group_boolean(island, group);
	if (!bool_op)
	    continue;
	struct subbrep_shoal_data *shoal;
	BU_GET(shoal, struct subbrep_shoal_data);
	subbrep_shoal_init(shoal, island);
	if (!set_extrusion_params(shoal, group, bool_op)) {
	    subbrep_shoal_free(shoal);
	    BU_PUT(shoal, struct subbrep_shoal_data);
	    continue;
	}
	bu_ptbl_ins(island->island_children, (long *)shoal);
	for (int loop_index : group.loops)
	    active_loops->erase(loop_index);
	converted++;
    }
    return converted;
}

int
island_extrusion(struct subbrep_island_data *island, int boolean_sign)
{
    if (!island || !island->brep || !island->face_surface_types ||
	    !island->obj_cnt || island->island_loops_cnt <= 0)
	return 0;

    const ON_Brep &brep = *island->brep;
    std::vector<struct extrusion_loop_group> groups;
    if (exact_extrusion_loop_groups(&groups, &brep, island->island_loops,
	    island->island_loops_cnt) != 1)
	return 0;

    const struct extrusion_loop_group &group = groups[0];
    std::set<int> cap_edges;
    cap_edges.insert(group.boundary_edges[0].begin(),
	group.boundary_edges[0].end());
    cap_edges.insert(group.boundary_edges[1].begin(),
	group.boundary_edges[1].end());
    std::set<int> observed_cap_edges;
    bool has_general_surface = false;
    for (int loop_offset = 0; loop_offset < island->island_loops_cnt;
	    ++loop_offset) {
	const int loop_index = island->island_loops[loop_offset];
	const ON_BrepLoop &loop = brep.m_L[loop_index];
	const surface_t surface_type = ((surface_t *)
	    island->face_surface_types)[loop.Face()->m_face_index];
	if (group.loops.find(loop_index) != group.loops.end()) {
	    has_general_surface |= surface_type == SURFACE_GENERAL;
	    continue;
	}
	if (surface_type != SURFACE_PLANE)
	    return 0;
	for (int trim_offset = 0; trim_offset < loop.TrimCount();
		++trim_offset) {
	    const ON_BrepTrim *trim = loop.Trim(trim_offset);
	    if (!trim || trim->m_ei < 0 ||
		    cap_edges.find(trim->m_ei) == cap_edges.end())
		return 0;
	    observed_cap_edges.insert(trim->m_ei);
	}
    }
    /* Preserve the simpler analytic recipes when they are already available. */
    if (!has_general_surface || observed_cap_edges != cap_edges)
	return 0;

    char bool_op = extrusion_group_boolean(island, group);
    if (!bool_op)
	bool_op = boolean_sign == -1 ? '-' : 'u';
    if (!set_extrusion_params(island->nucleus, group, bool_op))
	return 0;
    island->island_type = EXTRUSION;
    return 1;
}

int
exact_extrusion_loop_groups(std::vector<struct extrusion_loop_group> *groups,
    const ON_Brep *brep, const int *loop_indices, int loop_count,
    struct extrusion_group_diagnostics *diagnostics)
{
    if (diagnostics) {
	diagnostics->candidate_count = 0;
	diagnostics->adjacent_candidate_pairs = 0;
	diagnostics->compatible_candidate_pairs = 0;
	diagnostics->joinable_candidate_pairs = 0;
	diagnostics->attempts.clear();
    }
    if (!groups || !brep || !loop_indices || loop_count <= 0)
	return 0;
    groups->clear();

    std::set<int> active_loops;
    std::map<int, ON_3dVector> candidates;
    for (int loop_offset = 0; loop_offset < loop_count; ++loop_offset) {
	const int loop_index = loop_indices[loop_offset];
	if (loop_index < 0 || loop_index >= brep->m_L.Count())
	    continue;
	active_loops.insert(loop_index);
	const ON_Surface *surface = brep->m_L[loop_index].Face()->SurfaceOf();
	if (!surface || surface->IsPlanar(NULL, BREP_PLANAR_TOL))
	    continue;
	int path_direction = -1;
	ON_3dVector translation;
	if (exact_translational_surface(surface, &path_direction,
		&translation))
	    candidates[loop_index] = translation;
    }

    if (diagnostics) {
	diagnostics->candidate_count = candidates.size();
	std::set<std::pair<int, int>> candidate_adjacencies;
	std::set<std::pair<int, int>> compatible_adjacencies;
	std::set<std::pair<int, int>> joinable_adjacencies;
	for (const auto &candidate : candidates) {
	    const ON_BrepLoop &loop = brep->m_L[candidate.first];
	    for (int trim_offset = 0; trim_offset < loop.TrimCount();
		    ++trim_offset) {
		const ON_BrepTrim *trim = loop.Trim(trim_offset);
		const ON_BrepEdge *edge = trim ? trim->Edge() : NULL;
		if (!edge)
		    continue;
		for (int edge_trim_offset = 0;
			edge_trim_offset < edge->TrimCount();
			++edge_trim_offset) {
		    const ON_BrepLoop *neighbor =
			edge->Trim(edge_trim_offset)->Loop();
		    if (!neighbor || neighbor->m_loop_index == candidate.first ||
			    candidates.find(neighbor->m_loop_index) ==
			    candidates.end())
			continue;
		    const std::pair<int, int> pair(
			std::min(candidate.first, neighbor->m_loop_index),
			std::max(candidate.first, neighbor->m_loop_index));
		    if (!candidate_adjacencies.insert(pair).second)
			continue;
		    if (!same_sweep(candidate.second,
			    candidates[neighbor->m_loop_index]))
			continue;
		    compatible_adjacencies.insert(pair);
		    ON_3dVector axis = candidate.second;
		    double level = 0.0;
		    if (axis.Unitize() && !edge_level(*edge, axis, &level))
			joinable_adjacencies.insert(pair);
		}
	    }
	}
	diagnostics->adjacent_candidate_pairs = candidate_adjacencies.size();
	diagnostics->compatible_candidate_pairs = compatible_adjacencies.size();
	diagnostics->joinable_candidate_pairs = joinable_adjacencies.size();
    }

    /* Connected components are restricted to one physical sweep.  Merely
     * adjacent translational faces may describe intersecting extrusions. */
    std::set<int> visited;
    for (const auto &candidate : candidates) {
	if (visited.find(candidate.first) != visited.end())
	    continue;
	struct extrusion_loop_group group;
	group.translation = candidate.second;
	std::queue<int> todo;
	todo.push(candidate.first);
	visited.insert(candidate.first);
	while (!todo.empty()) {
	    const int loop_index = todo.front();
	    todo.pop();
	    group.loops.insert(loop_index);
	    const ON_BrepLoop &loop = brep->m_L[loop_index];
	    for (int trim_offset = 0; trim_offset < loop.TrimCount();
		    ++trim_offset) {
		const ON_BrepTrim *trim = loop.Trim(trim_offset);
		const ON_BrepEdge *edge = trim ? trim->Edge() : NULL;
		if (!edge)
		    continue;
		ON_3dVector axis = group.translation;
		double level = 0.0;
		if (!axis.Unitize() || edge_level(*edge, axis, &level))
		    continue;
		for (int edge_trim_offset = 0;
			edge_trim_offset < edge->TrimCount();
			++edge_trim_offset) {
		    const ON_BrepTrim *adjacent_trim =
			edge->Trim(edge_trim_offset);
		    const ON_BrepLoop *adjacent_loop = adjacent_trim ?
			adjacent_trim->Loop() : NULL;
		    if (!adjacent_loop)
			continue;
		    const int adjacent_index = adjacent_loop->m_loop_index;
		    const auto adjacent = candidates.find(adjacent_index);
		    if (adjacent == candidates.end() ||
			    visited.find(adjacent_index) != visited.end() ||
			    !same_sweep(group.translation, adjacent->second))
			continue;
		    visited.insert(adjacent_index);
		    todo.push(adjacent_index);
		}
	    }
	}
	enum extrusion_group_rejection rejection =
	    EXTRUSION_GROUP_INVALID_TOPOLOGY;
	if (validate_group(*brep, active_loops, &group, &rejection))
	    groups->push_back(group);
	if (diagnostics) {
	    struct extrusion_group_attempt attempt;
	    attempt.group = group;
	    attempt.rejection = rejection;
	    diagnostics->attempts.push_back(attempt);
	}
    }
    return (int)groups->size();
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: stroustrup
// End:
// ex: shiftwidth=4 tabstop=8
