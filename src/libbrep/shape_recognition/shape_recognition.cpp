/*           S H A P E _ R E C O G N I T I O N . C P P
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
/** @file shape_recognition.cpp
 *
 * Brief description
 *
 */

#include "common.h"

#include <cfloat>
#include <array>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <queue>
#include <set>
#include <string>

#include "bu/log.h"
#include "bu/str.h"
#include "bu/malloc.h"
#include "bg/polygon.h"
#include "brep/defines.h"
#include "brep/intersect.h"
#include "brep/pullback.h"
#include "brep/util.h"

#include "recipe_support.h"
#include "../../libbu/json.hpp"

using brep_csg::band_difference;
using brep_csg::band_parallel;
using brep_csg::bounded_recipe_guards;
using brep_csg::drafted_trim_position;
using brep_csg::floor_add;
using brep_csg::floor_cylinder_tangent;
using brep_csg::floor_guards;
using brep_csg::floor_halfspace;
using brep_csg::floor_node;
using brep_csg::floor_primitive;
using brep_csg::floor_recipe_tol;
using brep_csg::floor_sphere_tangent;
using brep_csg::floor_topology;
using brep_csg::make_nested_partition_recipe;
using brep_csg::make_partition_solid;
using brep_csg::offset_face_footprint;
using brep_csg::outward_support_plane;
using brep_csg::partition_edge_arc;
using brep_csg::projected_edge_bounds;
using brep_csg::recognize_blend_band;
using brep_csg::replace_nested_nucleus;
using brep_csg::sample_trim_pullback;
using brep_csg::trim_pullback_sample_count;
using brep_csg::try_offset_floor_cutter;
using brep_csg::try_rounded_shoulder;

#define L1_OFFSET 2
#define L2_OFFSET 4

#define WRITE_ISLAND_BREPS 0

// TODO - the topological test by itself is not guaranteed to isolate volumes that
// are uniquely positive or uniquely negative contributions to the overall volume.
// It may be that a candidate subbrep has both positive and
// negative contributions to make to the overall volume.  Hopefully (not sure yet)
// this approach will reduce such situations to planar and general surface volumes,
// but we will need to handle them at those levels.  For example,
//
//                                       *
//                                      * *
//         ---------------------       *   *       ---------------------
//         |                    *     *     *     *                    |
//         |                     * * *       * * *                     |
//         |                                                           |
//         |                                                           |
//         -------------------------------------------------------------
//
// The two faces in the middle contribute both positively and negatively to the
// final surface area, and if this area were extruded would also define both
// positive and negative volume.  Probably convex/concave testing is what
// will be needed to resolve this.

static void
island_faces_characterize(struct subbrep_island_data *sb)
{
    const ON_Brep *brep = sb->brep;
    std::set<int> faces;
    std::set<int> fol;
    std::set<int> fil;
    std::set<int> loops;
    std::set<int>::iterator l_it;

    // unpack loop info
    array_to_set(&loops, sb->island_loops, sb->island_loops_cnt);

    for (l_it = loops.begin(); l_it != loops.end(); l_it++) {
	const ON_BrepLoop *loop = &(brep->m_L[*l_it]);
	const ON_BrepFace *face = loop->Face();
	bool is_outer = (face->OuterLoop()->m_loop_index == loop->m_loop_index) ? true : false;
	faces.insert(face->m_face_index);
	if (is_outer) {
	    fol.insert(face->m_face_index);
	} else {
	    fil.insert(face->m_face_index);
	}
    }

    // Pack up results
    set_to_array(&(sb->island_faces), &(sb->island_faces_cnt), &faces);
    set_to_array(&(sb->fol), &(sb->fol_cnt), &fol);
    set_to_array(&(sb->fil), &(sb->fil_cnt), &fil);

}


static bool
island_is_union(const struct subbrep_island_data *island)
{
    return island->local_brep_bool_op == CSG_BOOL_UNION ||
	(island->nucleus && island->nucleus->params->bool_op == CSG_BOOL_UNION);
}


/*
 * This is the point at which we characterize the relationships between
 * islands.  Assuming our determination of positive and negative shapes is
 * trustworthy, all positive islands are unioned into the toplevel comb.  The
 * only question is what needs to be subtracted.  Part of this information is
 * available via the shared loop information from the initial island
 * partitioning, but that by itself is not enough.  It is possible to have
 * protruding subtractions that also remove volume from other shapes.
 *
 * If we have overlapping bboxes, we have a possible subtraction operation
 * between islands.  It's not guaranteed that there is an interaction, but to
 * make sure will require ray testing so for speed we accept that there may be
 * extra subtractions in the tree.
 */
void
find_hierarchy(struct bu_vls *UNUSED(msgs), struct bu_ptbl *islands)
{
    if (!islands) return;

    // Map outer loop face inclusions to islands for easy lookup
    std::map<int, long*> fol_to_i;
    for (unsigned int i = 0; i < BU_PTBL_LEN(islands); i++) {
	struct subbrep_island_data *id = (struct subbrep_island_data *)BU_PTBL_GET(islands, i);
	for (int j = 0; j < id->fol_cnt; j++) {
	    fol_to_i.insert(std::make_pair(id->fol[j], (long *)id));
	}
    }

    // We need a quick and easy way to look up parents and children
    typedef std::multimap<struct subbrep_island_data *, struct subbrep_island_data *> IslandMultiMap;
    IslandMultiMap p2c, c2p;
    for (unsigned int i = 0; i < BU_PTBL_LEN(islands); i++) {
	struct subbrep_island_data *id = (struct subbrep_island_data *)BU_PTBL_GET(islands, i);
	for (int j = 0; j < id->fil_cnt; j++) {
	    struct subbrep_island_data *sid = (struct subbrep_island_data *)fol_to_i.find(id->fil[j])->second;
	    p2c.insert(std::make_pair(sid, id));
	    c2p.insert(std::make_pair(id, sid));
	}
    }

    // Build the set of all subtraction islands.  Each will need to be evaluated
    std::queue<struct subbrep_island_data *> subtractions;
    for (unsigned int i = 0; i < BU_PTBL_LEN(islands); i++) {
	struct subbrep_island_data *id = (struct subbrep_island_data *)BU_PTBL_GET(islands, i);
	if (id->local_brep_bool_op == '-' || (id->nucleus && id->nucleus->params->bool_op == '-')) {
	    subtractions.push(id);
	}
    }

    // Process all subtractions
    while (!subtractions.empty()) {
	struct subbrep_island_data *sub = subtractions.front();
	subtractions.pop();

	/* A shared child can give the overlap search a path back into a cut's
	 * own descendants.  Their add-back volumes are not overlap targets. */
	std::set<struct subbrep_island_data *> descendants = {sub};
	std::queue<struct subbrep_island_data *> pending;
	pending.push(sub);
	while (!pending.empty()) {
	    const auto children = p2c.equal_range(pending.front());
	    pending.pop();
	    for (auto child = children.first; child != children.second; ++child) {
		if (descendants.insert(child->second).second)
		    pending.push(child->second);
	    }
	}

	std::set<struct subbrep_island_data *> visited = {sub};
	const auto parents = c2p.equal_range(sub);
	for (auto parent = parents.first; parent != parents.second; ++parent) {
	    if (!visited.insert(parent->second).second)
		continue;
	    if (island_is_union(parent->second))
		bu_ptbl_ins_unique(parent->second->subtractions, (long *)sub);
	    pending.push(parent->second);
	}

	while (!pending.empty()) {
	    struct subbrep_island_data *current = pending.front();
	    pending.pop();
	    const auto neighbors = {p2c.equal_range(current), c2p.equal_range(current)};
	    for (const auto &range : neighbors) {
		for (auto neighbor = range.first; neighbor != range.second; ++neighbor) {
		    struct subbrep_island_data *candidate = neighbor->second;
		    if (!visited.insert(candidate).second)
			continue;
		    if (island_is_union(candidate)) {
			ON_BoundingBox overlap;
			if (!overlap.Intersection(*sub->bbox, *candidate->bbox))
			    continue;
			if (!descendants.count(candidate))
			    bu_ptbl_ins_unique(candidate->subtractions, (long *)sub);
		    }
		    pending.push(candidate);
		}
	    }
	}
    }
}


int
shoal_filter_loop(int control_loop, int candidate_loop, struct subbrep_island_data *data)
{
    const ON_Brep *brep = data->brep;
    surface_t *face_surface_types = (surface_t *)data->face_surface_types;
    const ON_BrepFace *forig = brep->m_L[control_loop].Face();
    const ON_BrepFace *fcand = brep->m_L[candidate_loop].Face();
    surface_t otype  = face_surface_types[forig->m_face_index];
    surface_t ctype  = face_surface_types[fcand->m_face_index];

    switch (otype) {
	case SURFACE_CYLINDRICAL_SECTION:
	case SURFACE_CYLINDER:
	    if (ctype != SURFACE_CYLINDRICAL_SECTION && ctype != SURFACE_CYLINDER) return 0;
	    if (!cyl_validate_face(forig, fcand)) return 0;
	    break;
	case SURFACE_CONE:
	    if (!cone_validate_face(forig, fcand)) return 0;
	    break;
	case SURFACE_SPHERICAL_SECTION:
	case SURFACE_SPHERE:
	    if (ctype != SURFACE_SPHERICAL_SECTION && ctype != SURFACE_SPHERE) return 0;
	    if (!sph_validate_face(forig, fcand)) return 0;
	    break;
	default:
	    if (otype != ctype) return 0;
	    break;
    }

    return 1;
}


int
shoal_build(int **s_loops, int loop_index, struct subbrep_island_data *data)
{
    int s_loops_cnt = 0;
    const ON_Brep *brep = data->brep;
    std::set<int> processed_loops;
    std::set<int> shoal_loops;
    std::queue<int> todo;

    shoal_loops.insert(loop_index);
    todo.push(loop_index);

    while(!todo.empty()) {
	int lc = todo.front();
	const ON_BrepLoop *loop = &(brep->m_L[lc]);
	processed_loops.insert(lc);
	todo.pop();
	for (int ti = 0; ti < loop->m_ti.Count(); ti++) {
	    const ON_BrepTrim *trim = &(brep->m_T[loop->m_ti[ti]]);
	    if (trim->m_ei == -1)
		continue;
	    const ON_BrepEdge *edge = &(brep->m_E[trim->m_ei]);
	    if (!edge)
		continue;
	    for (int j = 0; j < edge->m_ti.Count(); j++) {
		const ON_BrepTrim *t = &(brep->m_T[edge->m_ti[j]]);
		int li = t->Loop()->m_loop_index;
		if (processed_loops.find(li) == processed_loops.end()) {
		    if (shoal_filter_loop(lc, li, data)) {
			shoal_loops.insert(li);
			todo.push(li);
		    } else {
			processed_loops.insert(li);
		    }
		}
	    }
	}
    }

    set_to_array(s_loops, &(s_loops_cnt), &shoal_loops);
    return s_loops_cnt;
}


static void
shoal_set_output_type(struct subbrep_shoal_data *shoal)
{
    if (BU_PTBL_LEN(shoal->shoal_children) > 0) {
	shoal->shoal_type = COMB;
    } else {
	shoal->shoal_type = shoal->params->csg_type;
	shoal->shoal_id = shoal->params->csg_id;
    }
}


static bool
planar_nucleus_has_unbounded_brep(
    const struct subbrep_island_data *island)
{
    if (!island || !island->nucleus ||
	    island->nucleus->params->csg_type != PLANAR_VOLUME)
	return false;
    for (unsigned int child_index = 0;
	    child_index < BU_PTBL_LEN(island->island_children);
	    ++child_index) {
	const struct subbrep_shoal_data *child =
	    (const struct subbrep_shoal_data *)BU_PTBL_GET(
		island->island_children, child_index);
	if (child->shoal_type == BREP &&
		!child->params->have_implicit_plane &&
		!child->local_brep_has_exact_mates)
	    return true;
    }
    return false;
}


static void
report_planar_nucleus_interfaces(struct bu_vls *msgs,
    const struct subbrep_island_data *island)
{
    if (!msgs || !island)
	return;
    for (unsigned int child_index = 0;
	    child_index < BU_PTBL_LEN(island->island_children);
	    ++child_index) {
	const struct subbrep_shoal_data *child =
	    (const struct subbrep_shoal_data *)BU_PTBL_GET(
		island->island_children, child_index);
	if (!child || child->shoal_type != BREP ||
		child->params->have_implicit_plane ||
		child->local_brep_has_exact_mates)
	    continue;
	bu_vls_printf(msgs, "  residual interface loops");
	for (int loop_index = 0; loop_index < child->shoal_loops_cnt;
		++loop_index)
	    bu_vls_printf(msgs, " %d", child->shoal_loops[loop_index]);
	bu_vls_printf(msgs, "\n");
    }
}


static bool
shoal_has_negative_torus_recipe(const struct subbrep_shoal_data *shoal)
{
    if (!shoal || shoal->params->csg_type != CYLINDER ||
	    shoal->params->negative != -1)
	return false;
    for (unsigned int child_index = 0;
	    child_index < BU_PTBL_LEN(shoal->shoal_children);
	    ++child_index) {
	const struct csg_object_params *child =
	    (const struct csg_object_params *)BU_PTBL_GET(
		shoal->shoal_children, child_index);
	if (child->csg_type == TORUS)
	    return true;
    }
    return false;
}


static bool
planar_nucleus_has_negative_torus(
    const struct subbrep_island_data *island)
{
    if (!island || !island->nucleus ||
	    island->nucleus->params->csg_type != PLANAR_VOLUME)
	return false;
    for (unsigned int child_index = 0;
	    child_index < BU_PTBL_LEN(island->island_children);
	    ++child_index) {
	const struct subbrep_shoal_data *child =
	    (const struct subbrep_shoal_data *)BU_PTBL_GET(
		island->island_children, child_index);
	if (shoal_has_negative_torus_recipe(child))
	    return true;
    }
    return false;
}


static void
discard_island_recipe(struct subbrep_island_data *island)
{
    for (unsigned int child_index = 0;
	    child_index < BU_PTBL_LEN(island->island_children);
	    ++child_index) {
	struct subbrep_shoal_data *child =
	    (struct subbrep_shoal_data *)BU_PTBL_GET(
		island->island_children, child_index);
	subbrep_shoal_free(child);
	BU_PUT(child, struct subbrep_shoal_data);
    }
    bu_ptbl_trunc(island->island_children, 0);
    if (island->nucleus) {
	subbrep_shoal_free(island->nucleus);
	BU_PUT(island->nucleus, struct subbrep_shoal_data);
	island->nucleus = NULL;
    }
}


static bool
same_cylinder(const struct csg_object_params *first,
    const struct csg_object_params *second)
{
    if (!first || !second || first->csg_type != CYLINDER ||
	    second->csg_type != CYLINDER || first->negative != second->negative ||
	    first->bool_op != second->bool_op ||
	    !NEAR_EQUAL(first->radius, second->radius, BREP_CYLINDRICAL_TOL))
	return false;

    if (VNEAR_EQUAL(first->origin, second->origin, BREP_CYLINDRICAL_TOL) &&
	    VNEAR_EQUAL(first->hv, second->hv, BREP_CYLINDRICAL_TOL))
	return true;

    point_t second_end;
    vect_t reversed_height;
    VADD2(second_end, second->origin, second->hv);
    VREVERSE(reversed_height, second->hv);
    return VNEAR_EQUAL(first->origin, second_end,
	BREP_CYLINDRICAL_TOL) && VNEAR_EQUAL(first->hv, reversed_height,
	BREP_CYLINDRICAL_TOL);
}


static void
share_identical_cylinders(struct subbrep_island_data *island)
{
    for (unsigned int candidate_index = 0;
	    candidate_index < BU_PTBL_LEN(island->island_children);
	    ++candidate_index) {
	struct subbrep_shoal_data *candidate =
	    (struct subbrep_shoal_data *)BU_PTBL_GET(island->island_children,
		candidate_index);
	if (!candidate || candidate->params->negative == -1)
	    continue;
	for (unsigned int prior_index = 0; prior_index < candidate_index;
		++prior_index) {
	    struct subbrep_shoal_data *prior =
		(struct subbrep_shoal_data *)BU_PTBL_GET(
		    island->island_children, prior_index);
	    if (!prior || !same_cylinder(prior->params, candidate->params))
		continue;

	    /* Factoring identical parents changes
	     * (P intersect A) union (P intersect B) into two cells which
	     * reference one P.  The Boolean volume is unchanged, while avoiding
	     * duplicate primitives and making the distributed recipe explicit. */
	    candidate->params->csg_id = prior->params->csg_id;
	    break;
	}
    }
}




/* In order to represent complex shapes, it is necessary to identify
 * subsets of subbreps that can be represented as primitives.  This
 * function will identify such subsets, if possible.  If a subbrep
 * can be successfully decomposed into primitive candidates, the
 * type of the subbrep is set to COMB and the children bu_ptbl is
 * populated with subbrep_island_data sets. */
enum class island_split_result {
    success,
    shoal_failed,
    nucleus_failed,
    unsupported_interface
};

using csg_audit_json = nlohmann::json;

static island_split_result
subbrep_split(struct bu_vls *msgs, struct subbrep_island_data *data, csg_audit_json *failure)
{
    int csg_fail = 0;
    std::set<int> loops;
    std::set<int> active;
    std::set<int>::iterator l_it;

    array_to_set(&loops, data->island_loops, data->island_loops_cnt);
    array_to_set(&active, data->island_loops, data->island_loops_cnt);

    /* Handle exact non-analytic extrusion features before the generic shoal
     * walk would reject their general surfaces.  Only the side-wall loops
     * are consumed; their planar mating loops remain available to construct
     * the surrounding nucleus. */
    island_extrusion_shoals(data, &active);
    island_general_shoals(msgs, data, &active);

    for (l_it = loops.begin(); l_it != loops.end(); l_it++) {
	const ON_BrepLoop *loop = &(data->brep->m_L[*l_it]);
	const ON_BrepFace *face = loop->Face();
	surface_t surface_type = ((surface_t *)data->face_surface_types)[face->m_face_index];
	if (surface_type != SURFACE_PLANE) {
	    // non-planar face - check to see whether it's already part of a shoal.  If not,
	    // create a new one - otherwise, skip.
	    if (active.find(loop->m_loop_index) != active.end()) {
		std::set<int> shoal_loops;
		struct subbrep_shoal_data *sh;
		BU_GET(sh, struct subbrep_shoal_data);
		subbrep_shoal_init(sh, data);
		sh->params->csg_id = (*(data->obj_cnt))++;
		sh->shoal_id = (*(data->obj_cnt))++;
		sh->i = data;
		sh->shoal_loops_cnt = shoal_build(&(sh->shoal_loops), loop->m_loop_index, data);
		for (int i = 0; i < sh->shoal_loops_cnt; i++) {
		    active.erase(sh->shoal_loops[i]);
		}
		const size_t diagnostics_start = failure ? bu_vls_strlen(msgs) : 0;
		if (shoal_csg(msgs, surface_type, sh)) {
		    shoal_set_output_type(sh);
		    bu_ptbl_ins(data->island_children, (long *)sh);
		} else {
		    if (failure && failure->is_null())
			*failure = {{"source_face", face->m_face_index}, {"source_loop", loop->m_loop_index},
			    {"diagnostics", bu_vls_addr(msgs) + diagnostics_start}};
		    if (msgs)
			bu_vls_printf(msgs, "Shoal conversion failed for surface type %d at loop %d\n",
			    (int)surface_type, loop->m_loop_index);
		    subbrep_shoal_free(sh);
		    BU_PUT(sh, struct subbrep_shoal_data);
		    csg_fail++;
		}
	    }
	}
    }

    if (csg_fail > 0) {
	/* We found something we can't handle, so there will be no CSG
	 * conversion of this subbrep. */
	//bu_log("non-planar splitting subroutines failed: %s\n", bu_vls_addr(data->key));
	for (unsigned int i = 0; i < BU_PTBL_LEN(data->island_children); i++) {
	    struct subbrep_shoal_data *d = (struct subbrep_shoal_data *)BU_PTBL_GET(data->island_children, i);
	    subbrep_shoal_free(d);
	}
	bu_ptbl_trunc(data->island_children, 0);
	return island_split_result::shoal_failed;
    }
    // We had a successful conversion - now generate a nucleus.  Need to
    // characterize the nucleus as positive or negative volume.  Can also
    // be degenerate if all planar faces are coplanar or if there are no
    // planar faces at all (perfect cylinder, for example) so will need
    // rules for those situations...
    if (!island_nucleus(msgs, data) || !data->nucleus) {
	if (msgs)
	    bu_vls_printf(msgs, "Failed to find island nucleus: %s\n", bu_vls_addr(data->key));
	for (unsigned int i = 0; i < BU_PTBL_LEN(data->island_children); i++) {
	    struct subbrep_shoal_data *d = (struct subbrep_shoal_data *)BU_PTBL_GET(data->island_children, i);
	    subbrep_shoal_free(d);
	}
	bu_ptbl_trunc(data->island_children, 0);

	return island_split_result::nucleus_failed;
    }

    share_identical_cylinders(data);

    // If we've got a single nucleus shape and no children, set the island
    // type to be that of the nucleus type.  Otherwise, it's a comb.
    if (BU_PTBL_LEN(data->island_children) == 0) {
	data->island_type = data->nucleus->shoal_type;
    } else {
	data->island_type = COMB;
    }

    // Note is is possible to have degenerate *edges*, not just vertices -
    // if a shoal shares part of an outer loop (possible when connected
    // only by a vertex - see example) then the edges in the parent loop
    // that are part of that shoal are degenerate for the purposes of the
    // "parent" shape.  May have to limit our inputs to
    // non-self-intersecting loops for now...
    return island_split_result::success;
}


template <typename XYZ>
static csg_audit_json
audit_xyz(const XYZ &value)
{
    return {value.x, value.y, value.z};
}

template <typename Support>
static double
audit_support_distance(const ON_3dPoint &point, const Support &support)
{
    return point.DistanceTo(support.ClosestPointTo(point));
}

static double
audit_support_distance(const ON_3dPoint &point, const ON_Cone &cone)
{
    const ON_3dVector offset = point - cone.ApexPoint();
    const double height = offset * cone.Axis();
    const double radius = ON_CrossProduct(offset, cone.Axis()).Length();
    const double angle = cone.AngleInRadians();
    return fabs(radius * cos(angle) - height * sin(angle));
}

template <typename Support>
static double
audit_fit_error(const ON_Surface &surface, const Support &support)
{
    constexpr int sample_intervals = 4;
    const ON_Interval u = surface.Domain(0);
    const ON_Interval v = surface.Domain(1);
    double error = 0.0;
    for (int row = 0; row <= sample_intervals; ++row) {
	for (int column = 0; column <= sample_intervals; ++column) {
	    const ON_3dPoint point = surface.PointAt(u.ParameterAt(double(row) / sample_intervals),
		v.ParameterAt(double(column) / sample_intervals));
	    if (!point.IsValid())
		return std::numeric_limits<double>::quiet_NaN();
	    const double distance = audit_support_distance(point, support);
	    if (!std::isfinite(distance))
		return std::numeric_limits<double>::quiet_NaN();
	    error = std::max(error, distance);
	}
    }
    return error;
}

static csg_audit_json
audit_support(const ON_Surface &surface, surface_t type, double tolerance_limit)
{
    csg_audit_json fit;
    switch (type) {
	case SURFACE_PLANE: {
	    ON_Plane plane;
	    if (surface.IsPlanar(&plane, std::min(BREP_PLANAR_TOL, tolerance_limit)))
		fit = {{"kind", "plane"}, {"origin", audit_xyz(plane.Origin())},
		    {"normal", audit_xyz(plane.Normal())}, {"sampled_error_mm", audit_fit_error(surface, plane)}};
	    break;
	}
	case SURFACE_CYLINDER: {
	    ON_Cylinder cylinder;
	    if (surface.IsCylinder(&cylinder, std::min(BREP_CYLINDRICAL_TOL, tolerance_limit))) {
		cylinder.height[0] = cylinder.height[1] = 0.0;
		fit = {{"kind", "cylinder"}, {"origin", audit_xyz(cylinder.Center())},
		    {"axis", audit_xyz(cylinder.Axis())}, {"radius_mm", cylinder.circle.Radius()},
		    {"sampled_error_mm", audit_fit_error(surface, cylinder)}};
	    }
	    break;
	}
	case SURFACE_CONE: {
	    ON_Cone cone;
	    if (surface.IsCone(&cone, std::min(BREP_CONIC_TOL, tolerance_limit)))
		fit = {{"kind", "cone"}, {"apex", audit_xyz(cone.ApexPoint())},
		    {"axis", audit_xyz(cone.Axis())}, {"angle_rad", cone.AngleInRadians()},
		    {"sampled_error_mm", audit_fit_error(surface, cone)}};
	    break;
	}
	case SURFACE_SPHERE: {
	    ON_Sphere sphere;
	    if (surface.IsSphere(&sphere, std::min(BREP_SPHERICAL_TOL, tolerance_limit)))
		fit = {{"kind", "sphere"}, {"center", audit_xyz(sphere.Center())},
		    {"radius_mm", sphere.Radius()}, {"sampled_error_mm", audit_fit_error(surface, sphere)}};
	    break;
	}
	case SURFACE_TORUS: {
	    ON_Torus torus;
	    if (surface.IsTorus(&torus, std::min(BREP_TOROIDAL_TOL, tolerance_limit)))
		fit = {{"kind", "torus"}, {"center", audit_xyz(torus.Center())},
		    {"axis", audit_xyz(torus.Axis())}, {"major_radius_mm", torus.MajorRadius()},
		    {"minor_radius_mm", torus.MinorRadius()}, {"sampled_error_mm", audit_fit_error(surface, torus)}};
	    break;
	}
	default:
	    break;
    }
    return fit;
}

static csg_audit_json
audit_indices(const int *indices, int count)
{
    auto result = csg_audit_json::array();
    for (int index = 0; index < count; ++index)
	result.push_back(indices[index]);
    return result;
}

static bool
audit_attempt(csg_audit_json *attempts, const char *recipe, bool matched, const char *reason = nullptr)
{
    if (attempts) {
	csg_audit_json attempt = {{"recipe", recipe}, {"result", matched ? "matched" : "no_match"}};
	if (reason)
	    attempt["reason"] = reason;
	attempts->push_back(std::move(attempt));
    }
    return matched;
}

static bool
island_has_brep_shoal(const struct subbrep_island_data &island)
{
    if (island.partition_cores || (island.nucleus && island.nucleus->params->csg_type == BREP))
	return true;
    for (size_t index = 0; index < BU_PTBL_LEN(island.island_children); ++index) {
	const auto *shoal = (const struct subbrep_shoal_data *)BU_PTBL_GET(island.island_children, index);
	if (shoal->params->csg_type == BREP)
	    return true;
    }
    return false;
}

using partition_links = std::map<int, std::set<int>>;
constexpr int partition_samples = 64;

static std::array<ON_3dPoint, partition_samples + 1>
partition_edge_samples(const ON_BrepEdge &edge)
{
    std::array<ON_3dPoint, partition_samples + 1> points;
    for (int index = 0; index <= partition_samples; ++index)
	points[index] = edge.PointAt(edge.Domain().ParameterAt(double(index) / partition_samples));
    return points;
}

static bool
find_partition_plane(struct csg_face_partition &result, double &best,
    const ON_Brep &source, const std::set<int> &group, const std::set<int> &active)
{
    std::set<int> boundary;
    partition_links mates;
    for (int face : group) {
	const auto &loop = *source.m_F[face].OuterLoop();
	for (int index = 0; index < loop.TrimCount(); ++index) {
	    const auto *edge = loop.Trim(index)->Edge();
	    if (!edge || edge->TrimCount() != 2)
		return false;
	    for (int offset = 0; offset < edge->TrimCount(); ++offset) {
		const auto &trim = *edge->Trim(offset);
		if (group.count(trim.Loop()->m_fi))
		    continue;
		if (!active.count(trim.Loop()->m_fi) || trim.Loop() != trim.Face()->OuterLoop())
		    return false;
		boundary.insert(edge->m_edge_index);
		mates[trim.m_li].insert(trim.m_trim_index);
	    }
	}
    }
    std::map<int, int> continuation;
    for (const auto &mate : mates) {
	const auto &loop = source.m_L[mate.first];
	const int count = loop.TrimCount();
	int transitions = 0;
	for (int index = 0; index < count; ++index) {
	    const auto &trim = *loop.Trim(index);
	    if (mate.second.count(trim.m_trim_index))
		continue;
	    if (!mate.second.count(loop.m_ti[(index + count - 1) % count]) &&
		!mate.second.count(loop.m_ti[(index + 1) % count]))
		continue;
	    if (trim.m_ei < 0)
		return false;
	    ++continuation[trim.m_ei];
	    ++transitions;
	}
	if (transitions != 2)
	    return false;
    }
    if (boundary.empty() || continuation.empty())
	return false;

    partition_links bridges;
    for (const auto &item : continuation) {
	if (item.second == 2)
	    continue;
	const auto &edge = source.m_E[item.first];
	if (item.second != 1 || edge.TrimCount() != 2)
	    return false;
	for (int index = 0; index < edge.TrimCount(); ++index) {
	    const auto &trim = *edge.Trim(index);
	    if (mates.count(trim.m_li))
		continue;
	    if (!active.count(trim.Loop()->m_fi) || trim.Loop() != trim.Face()->OuterLoop())
		return false;
	    bridges[trim.m_li].insert(trim.m_trim_index);
	}
    }
    for (const auto &bridge : bridges) {
	const auto &loop = source.m_L[bridge.first];
	if (bridge.second.size() != 2 || !loop.Face()->SurfaceOf()->IsPlanar(nullptr, brep_support_tol))
	    return false;
	bool adjacent = false;
	for (int index = 0; index < loop.TrimCount(); ++index) {
	    if (bridge.second.count(loop.m_ti[index]) &&
		bridge.second.count(loop.m_ti[(index + 1) % loop.TrimCount()]))
		adjacent = true;
	}
	if (!adjacent)
	    return false;
    }

    std::vector<ON_3dPoint> outline;
    for (int edge : boundary) {
	const auto points = partition_edge_samples(source.m_E[edge]);
	outline.insert(outline.end(), points.begin(), points.end());
    }
    std::vector<std::array<ON_3dPoint, partition_samples + 1>> continuing;
    for (const auto &item : continuation)
	continuing.push_back(partition_edge_samples(source.m_E[item.first]));

    constexpr int directions = 16384;
    constexpr double cut_depth_fraction = 0.1;
    const double golden_angle = ON_PI * (3.0 - std::sqrt(5.0));
    double gap = best;
    ON_Plane plane;
    for (int index = 0; index < directions; ++index) {
	const double height = 1.0 - 2.0 * (index + 0.5) / directions;
	const double radius = std::sqrt(1.0 - height * height);
	const ON_3dVector direction(radius * std::cos(golden_angle * index), height,
	    radius * std::sin(golden_angle * index));
	double upper = DBL_MAX;
	for (const auto &point : outline)
	    upper = std::min(upper, point * direction);
	double lower = -DBL_MAX;
	for (const auto &curve : continuing) {
	    double minimum = DBL_MAX;
	    for (const auto &point : curve)
		minimum = std::min(minimum, point * direction);
	    lower = std::max(lower, minimum);
	}
	if (upper - lower > gap) {
	    gap = upper - lower;
	    plane = ON_Plane((upper - cut_depth_fraction * gap) * direction, -direction);
	}
    }
    if (gap <= best)
	return false;

    std::set<int> touched;
    for (const auto *ring : {&mates, &bridges}) {
	for (const auto &item : *ring) {
	    const auto &loop = source.m_L[item.first];
	    int crossings = 0;
	    for (int index = 0; index < loop.TrimCount(); ++index) {
		const auto *edge = loop.Trim(index)->Edge();
		if (!edge)
		    continue;
		const auto points = partition_edge_samples(*edge);
		for (int sample = 1; sample <= partition_samples; ++sample) {
		    if (plane.DistanceTo(points[sample - 1]) * plane.DistanceTo(points[sample]) < 0.0)
			++crossings;
		}
	    }
	    if (crossings != 2)
		return false;
	    touched.insert(loop.m_fi);
	}
    }
    best = gap;
    result = {plane, group, std::move(touched)};
    return true;
}


static bool
partition_plans(std::vector<struct csg_face_partition> &plans,
    const struct subbrep_island_data &island, const std::set<int> &active)
{
    const ON_Brep &source = *island.brep;
    const auto *types = static_cast<const surface_t *>(island.face_surface_types);
    std::set<int> seeds;
    partition_links connected;
    constexpr double relative_roundoff = 1.0e-9;
    for (int index : active) {
	const auto &face = source.m_F[index];
	const auto &surface = *face.SurfaceOf();
	if (types[index] != SURFACE_PLANE && !ON_RevSurface::Cast(&surface) &&
	    (types[index] == SURFACE_GENERAL ||
	     GetSurfaceType(&surface, relative_roundoff * std::max(1.0, face.BoundingBox().Diagonal().Length())) != types[index])) {
	    ON_Line axis;
	    double sweep;
	    ON_NurbsCurve *profile = nullptr;
	    ON_3dVector translation;
	    int direction;
	    if (!exact_revolution_surface(&axis, &sweep, &profile, &surface) &&
		!exact_translational_surface(&surface, &direction, &translation))
		seeds.insert(index);
	    delete profile;
	}
	const auto *loop = face.OuterLoop();
	for (int trim = 0; trim < loop->TrimCount(); ++trim) {
	    const auto *edge = loop->Trim(trim)->Edge();
	    if (!edge)
		continue;
	    for (int offset = 0; offset < edge->TrimCount(); ++offset) {
		const int mate = edge->Trim(offset)->Loop()->m_fi;
		if (mate != index && active.count(mate))
		    connected[index].insert(mate);
	    }
	}
    }
    auto pending = seeds;
    while (!pending.empty()) {
	std::set<int> cluster;
	std::vector<int> queue{*pending.begin()};
	while (!queue.empty()) {
	    const int face = queue.back();
	    queue.pop_back();
	    if (!pending.erase(face))
		continue;
	    cluster.insert(face);
	    for (int neighbor : connected[face]) {
		if (pending.count(neighbor))
		    queue.push_back(neighbor);
	    }
	}
	struct csg_face_partition plan;
	double best = brep_support_tol;
	if (!find_partition_plane(plan, best, source, cluster, active)) {
	    std::set<int> extensions;
	    for (int face : cluster) {
		for (int mate : connected[face]) {
		    if (!cluster.count(mate))
			extensions.insert(mate);
		}
	    }
	    for (int extra : extensions) {
		const auto &neighbors = connected[extra];
		if (std::any_of(neighbors.begin(), neighbors.end(), [&](int mate) {
			return seeds.count(mate) && !cluster.count(mate);
		    }))
		    continue;
		auto expanded = cluster;
		expanded.insert(extra);
		find_partition_plane(plan, best, source, expanded, active);
	    }
	}
	if (plan.outside_faces.empty())
	    return false;
	plans.push_back(std::move(plan));
    }
    return !plans.empty();
}


static struct subbrep_island_data *
recognize_partition_core(const ON_Brep &core, int &next_id, struct bu_vls *msgs = nullptr)
{
    struct subbrep_island_data *recipe;
    BU_GET(recipe, struct subbrep_island_data);
    subbrep_island_init(recipe, &core);
    recipe->obj_cnt = &next_id;
    std::set<int> loops;
    for (int index = 0; index < core.m_L.Count(); ++index)
	loops.insert(index);
    set_to_array(&recipe->island_loops, &recipe->island_loops_cnt, &loops);
    set_key(recipe->key, recipe->island_loops_cnt, recipe->island_loops);
    island_faces_characterize(recipe);
    std::vector<surface_t> types;
    for (int index = 0; index < core.m_F.Count(); ++index)
	types.push_back(GetSurfaceType(core.m_F[index].SurfaceOf()));
    recipe->face_surface_types = types.data();
    struct bu_vls diagnostics = BU_VLS_INIT_ZERO;

    const bool converted = subbrep_split(&diagnostics, recipe, nullptr) == island_split_result::success &&
	!island_has_brep_shoal(*recipe) && !planar_nucleus_has_negative_torus(recipe);
    if (!converted && msgs) {
	bu_vls_printf(msgs, "Partition end (%d faces) retained as exact BRep\n", core.m_F.Count());
	bu_vls_vlscat(msgs, &diagnostics);
    }
    bu_vls_free(&diagnostics);
    if (!converted) {
	subbrep_island_free(recipe);
	BU_PUT(recipe, struct subbrep_island_data);
	return nullptr;
    }

    recipe->island_id = next_id++;
    recipe->obj_cnt = nullptr;
    recipe->face_surface_types = nullptr;
    recipe->nucleus->params->negative = 1;
    recipe->nucleus->params->bool_op = CSG_BOOL_UNION;
    return recipe;
}


static struct subbrep_island_data *recognize_tangent_floor(const ON_Brep &part, int &next_id);
static struct subbrep_island_data *recognize_tangent_envelopes(const ON_Brep &part, int &next_id, double deviation,
    struct bu_vls *msgs);


static bool
install_partition_recipe(struct subbrep_island_data &island,
    std::vector<std::unique_ptr<ON_Brep>> &cores, std::unique_ptr<ON_Brep> &residual, char operation,
    std::unique_ptr<ON_Brep> *optional_core = nullptr, struct bu_vls *msgs = nullptr, double deviation = 0.0)
{
    if (!residual->IsValid() || !residual->IsSolid())
	return false;
    int next_id = *island.obj_cnt;
    const auto free_recipe = [](struct subbrep_island_data *recipe) {
	subbrep_island_free(recipe);
	BU_PUT(recipe, struct subbrep_island_data);
    };
    using pending_recipe = std::unique_ptr<struct subbrep_island_data, decltype(free_recipe)>;
    std::vector<pending_recipe> recipes;
    for (const auto &core : cores) {
	pending_recipe recipe(recognize_partition_core(*core, next_id), free_recipe);
	if (!recipe)
	    return false;
	recipes.push_back(std::move(recipe));
    }

    if (optional_core) {
	int candidate_id = next_id;
	pending_recipe recipe(recognize_tangent_floor(**optional_core, candidate_id), free_recipe);
	if (recipe && msgs)
	    bu_vls_printf(msgs, "Recognized tangent floor using bounded cone and torus sectors\n");
	if (!recipe)
	    recipe.reset(recognize_partition_core(**optional_core, candidate_id, msgs));
	if (recipe) {
	    next_id = candidate_id;
	    cores.push_back(std::move(*optional_core));
	    recipes.push_back(std::move(recipe));
	} else {
	    residual->Append(**optional_core);
	    if (!residual->IsValid() || !residual->IsSolid())
		return false;
	}
    }

    pending_recipe residual_recipe(optional_core ? recognize_blend_band(*residual, next_id, msgs, deviation) : nullptr, free_recipe);
    if (!residual_recipe && deviation > 0.0)
	residual_recipe.reset(recognize_tangent_envelopes(*residual, next_id, deviation, msgs));
    discard_island_recipe(&island);
    BU_GET(island.partition_cores, struct bu_ptbl);
    bu_ptbl_init(island.partition_cores, recipes.size() + (residual_recipe ? 1 : 0), "partition cores");
    for (size_t index = 0; index < recipes.size(); ++index) {
	recipes[index]->local_brep = cores[index].release();
	bu_ptbl_ins(island.partition_cores, (long *)recipes[index].release());
    }
    if (residual_recipe) {
	residual_recipe->local_brep = residual.release();
	bu_ptbl_ins(island.partition_cores, (long *)residual_recipe.release());
    }
    *island.obj_cnt = next_id;
    island.local_brep = residual.release();
    island.local_brep_bool_op = operation;
    island.island_type = COMB;
    return true;
}


static bool
try_partition_recipe(struct bu_vls *msgs, struct subbrep_island_data &island, double deviation)
{
    if (island.fil_cnt || island.island_faces_cnt != island.island_loops_cnt)
	return false;
    const std::set<int> faces(island.island_faces, island.island_faces + island.island_faces_cnt);
    std::vector<struct csg_face_partition> plans;
    if (!partition_plans(plans, island, faces))
	return false;
    std::unique_ptr<ON_Brep> core;
    std::vector<std::unique_ptr<ON_Brep>> residuals;
    if (!csg_partition_outer_faces(core, residuals, *island.brep, faces, plans, msgs))
	return false;

    auto corners = std::move(residuals.front());
    for (size_t index = 1; index < residuals.size(); ++index)
	corners->Append(*residuals[index]);
    std::vector<std::unique_ptr<ON_Brep>> cores;
    cores.push_back(std::move(core));
    if (!install_partition_recipe(island, cores, corners, CSG_BOOL_UNION, nullptr, deviation > 0.0 ? msgs : nullptr, deviation))
	return false;
    if (msgs)
	bu_vls_printf(msgs, "Partitioned island %s into an analytic core and %zu %s shells\n",
	    bu_vls_addr(island.key), plans.size(), island.local_brep ? "BRep" : "CSG");
    return true;
}


enum partition_side { PARTITION_UNKNOWN, PARTITION_INSIDE, PARTITION_OUTSIDE, PARTITION_CROSSES };


static partition_side
partition_edge_side(const ON_BrepEdge *edge, const ON_Plane &plane)
{
    ON_NurbsCurve curve;
    if (!edge || !edge->GetNurbForm(curve))
	return PARTITION_UNKNOWN;
    const bool starts_inside = plane.DistanceTo(curve.PointAtStart()) > 0.0;
    bool inside = starts_inside;
    int changes = 0;
    for (int cv = 0; cv < curve.CVCount(); ++cv) {
	ON_3dPoint point;
	if (!(curve.Weight(cv) > 0.0) || !curve.GetCV(cv, point))
	    return PARTITION_UNKNOWN;
	const double distance = plane.DistanceTo(point);
	if (fabs(distance) <= brep_support_tol)
	    return PARTITION_UNKNOWN;
	const bool next = distance > 0.0;
	changes += inside != next;
	inside = next;
    }
    if (changes > 1 || inside != (plane.DistanceTo(curve.PointAtEnd()) > 0.0))
	return PARTITION_UNKNOWN;
    if (changes)
	return PARTITION_CROSSES;
    return starts_inside ? PARTITION_INSIDE : PARTITION_OUTSIDE;
}


static partition_side
partition_face_boundary(const ON_BrepFace &face, const ON_Plane &plane)
{
    const auto &loop = *face.OuterLoop();
    int crossing_edges = 0;
    int sides = 0;
    for (int index = 0; index < loop.TrimCount(); ++index) {
	const auto side = partition_edge_side(loop.Trim(index)->Edge(), plane);
	if (side == PARTITION_UNKNOWN)
	    return PARTITION_UNKNOWN;
	crossing_edges += side == PARTITION_CROSSES;
	sides |= side;
    }
    if (sides == PARTITION_CROSSES && crossing_edges != 2)
	return PARTITION_UNKNOWN;
    return static_cast<partition_side>(sides);
}


static bool
cap_ring_plan(struct csg_face_partition &plan, const ON_Brep &source,
    const std::set<int> &faces, int cap_index)
{
    const ON_BrepFace &cap = source.m_F[cap_index];
    const ON_BrepLoop &loop = *cap.OuterLoop();
    ON_Plane plane;
    if (loop.TrimCount() < 3 || !cap.IsPlanar(&plane, brep_support_tol))
	return false;
    const ON_3dVector normal = cap.NormalAt(cap.Domain(0).Mid(), cap.Domain(1).Mid());
    if (!normal.IsValid() || normal.IsZero())
	return false;
    if ((plane.Normal() * normal < 0.0) != cap.m_bRev)
	plane.Flip();

    bool planar_side = false;
    bool cylindrical_side = false;
    std::set<int> ring;
    for (int index = 0; index < loop.TrimCount(); ++index) {
	const ON_BrepTrim &trim = *loop.Trim(index);
	const ON_BrepEdge *edge = trim.Edge();
	if (!edge || edge->TrimCount() != 2)
	    return false;
	const ON_BrepTrim *mate = edge->Trim(edge->Trim(0) == &trim ? 1 : 0);
	const int neighbor = mate->Face()->m_face_index;
	if (neighbor == cap_index || !ring.insert(neighbor).second)
	    return false;
	const ON_Surface &side = *mate->Face()->SurfaceOf();
	if (side.IsPlanar(nullptr, brep_support_tol)) {
	    planar_side = true;
	} else if (side.IsCylinder(nullptr, brep_support_tol)) {
	    cylindrical_side = true;
	} else {
	    return false;
	}
    }
    if (!planar_side || !cylindrical_side || ring.size() + 1 == faces.size())
	return false;

    ON_Xform to_plane;
    if (!to_plane.ChangeBasis(ON_xy_plane, plane))
	return false;
    constexpr double minimum_clearance = 2.0 * brep_support_tol;
    double back = -DBL_MAX;
    for (int index : faces) {
	if (index == cap_index || ring.count(index))
	    continue;
	ON_NurbsSurface surface;
	if (!source.m_F[index].SurfaceOf()->GetNurbForm(surface) || !surface.Transform(to_plane))
	    return false;
	for (int row = 0; row < surface.CVCount(0); ++row) {
	    for (int column = 0; column < surface.CVCount(1); ++column) {
		if (!(surface.Weight(row, column) > 0.0))
		    return false;
	    }
	}
	const ON_BoundingBox bounds = surface.BoundingBox();
	if (!bounds.IsValid() || bounds.Max().z >= -2.0 * minimum_clearance)
	    return false;
	back = std::max(back, bounds.Max().z);
    }
    const double offset = std::min(BREP_PLANAR_TOL, -0.5 * back);
    if (!plane.Translate((back + offset) * plane.Normal()))
	return false;
    for (int index : ring) {
	if (partition_face_boundary(source.m_F[index], plane) != PARTITION_CROSSES)
	    return false;
    }
    plane.Flip();
    plan = {plane, {cap_index}, std::move(ring)};
    return true;
}


static bool
partition_support_hull(ON_BoundingBox &hull, const ON_Surface &support, const ON_BoundingBox &uv,
    const ON_Xform &to_local)
{

    std::unique_ptr<ON_Surface> surface(support.Duplicate());
    if (!surface || !uv.IsValid())
	return false;
    for (int axis = 0; axis < 2; ++axis) {
	const ON_Interval domain = surface->Domain(axis);
	const double padding = ON_ZERO_TOLERANCE * std::max(1.0, domain.Length());
	const ON_Interval interval(std::max(domain.Min(), uv.Min()[axis] - padding),
	    std::min(domain.Max(), uv.Max()[axis] + padding));
	if (!interval.IsIncreasing() || !surface->Trim(axis, interval))
	    return false;
    }
    ON_NurbsSurface nurbs;
    if (!surface->GetNurbForm(nurbs))
	return false;
    hull.Destroy();
    for (int row = 0; row < nurbs.CVCount(0); ++row) {
	for (int column = 0; column < nurbs.CVCount(1); ++column) {
	    ON_3dPoint point;
	    if (!(nurbs.Weight(row, column) > 0.0) || !nurbs.GetCV(row, column, point))
		return false;
	    if (!hull.Set(to_local * point, hull.IsValid()))
		return false;
	}
    }
    return hull.IsValid();
}

static bool
partition_trim_uv_hull(ON_BoundingBox &hull, const ON_BrepTrim &source)
{
    ON_NurbsCurve trim;
    if (!source.GetNurbForm(trim))
	return false;
    hull.Destroy();
    for (int index = 0; index < trim.CVCount(); ++index) {
	ON_3dPoint point;
	if (!(trim.Weight(index) > 0.0) || !trim.GetCV(index, point) || !hull.Set(point, hull.IsValid()))
	    return false;
    }
    return hull.IsValid();
}

static bool
partition_face_range(ON_Interval &range, const ON_BrepFace &face, const ON_Plane &plane)
{
    ON_Xform to_local;
    ON_BoundingBox hull;
    if (!to_local.ChangeBasis(ON_xy_plane, plane) ||
	!partition_support_hull(hull, *face.SurfaceOf(), face.OuterLoop()->m_pbox, to_local))
	return false;
    range = ON_Interval(hull.Min().z, hull.Max().z);
    return true;
}

static partition_side
partition_face_hull(const ON_BrepFace &face, const ON_Plane &plane)
{
    ON_Interval range;
    if (!partition_face_range(range, face, plane))
	return PARTITION_UNKNOWN;
    if (range.Min() > brep_support_tol)
	return PARTITION_INSIDE;
    if (range.Max() < -brep_support_tol)
	return PARTITION_OUTSIDE;
    return PARTITION_UNKNOWN;
}


namespace {

struct floor_corner {
    int torus;
    int cone;
    int seam;
    std::array<int, 2> pocket;
    std::array<int, 2> rolls;
    std::array<int, 2> spheres;
    std::array<int, 2> drafts;
    std::array<int, 2> skirts;
    std::array<int, 2> walls;
};

bool
match_floor_corner(floor_corner &corner, const floor_topology &topology, int floor, int torus)
{
    const auto &links = topology.links;
    const auto cones = topology.mates(torus, SURFACE_CONE);
    const auto rolls = topology.mates(torus, SURFACE_CYLINDER);
    if (cones.size() != 1 || rolls.size() != corner.rolls.size() ||
	links[torus].size() != 1 + cones.size() + rolls.size())
	return false;
    corner.torus = torus;
    corner.cone = cones.front();
    const auto cone_planes = topology.mates(corner.cone, SURFACE_PLANE);
    if (cone_planes.size() != 1 + corner.pocket.size() ||
	links[corner.cone].size() != 1 + cone_planes.size())
	return false;
    for (size_t side = 0; side < rolls.size(); ++side) {
	const int roll = rolls[side];
	const auto spheres = topology.mates(roll, SURFACE_SPHERE);
	const auto roll_planes = topology.mates(roll, SURFACE_PLANE);
	if (spheres.size() != 1 || roll_planes.size() != 2 || links[roll].size() != 4 ||
	    !links[roll].count(floor))
	    return false;
	const int pocket = roll_planes.front() == floor ? roll_planes.back() : roll_planes.front();
	if (!links[corner.cone].count(pocket))
	    return false;
	const auto cylinders = topology.mates(spheres.front(), SURFACE_CYLINDER);
	if (cylinders.size() != 3 || cylinders.size() != links[spheres.front()].size())
	    return false;
	int skirt = -1;
	int draft = -1;
	for (int cylinder : cylinders) {
	    if (cylinder == roll)
		continue;
	    if (links[cylinder].count(floor))
		skirt = cylinder;
	    else if (links[cylinder].count(pocket))
		draft = cylinder;
	}
	if (skirt < 0 || draft < 0)
	    return false;
	const auto skirt_planes = topology.mates(skirt, SURFACE_PLANE);
	if (skirt_planes.size() != 2 || links[skirt].size() != 4 || links[draft].size() != 4)
	    return false;
	const int wall = skirt_planes.front() == floor ? skirt_planes.back() : skirt_planes.front();
	if (!links[draft].count(wall))
	    return false;
	corner.rolls[side] = roll;
	corner.pocket[side] = pocket;
	corner.spheres[side] = spheres.front();
	corner.drafts[side] = draft;
	corner.skirts[side] = skirt;
	corner.walls[side] = wall;
    }
    if (corner.pocket.front() == corner.pocket.back() || corner.walls.front() == corner.walls.back())
	return false;
    for (int plane : cone_planes) {
	if (plane != corner.pocket.front() && plane != corner.pocket.back()) {
	    corner.seam = plane;
	    return links[corner.drafts.front()].count(plane) && links[corner.drafts.back()].count(plane);
	}
    }
    return false;
}

floor_node
floor_corner_recipe(const floor_topology &topology, const floor_corner &corner,
    int floor_index, const ON_Plane &floor, const ON_Plane &seam, const ON_3dPoint &inside,
    const std::map<int, ON_Plane> &walls, const floor_guards &guards,
    std::vector<ON_Plane> boundaries)
{
    const auto &part = topology.part;
    const auto &up = seam.Normal();
    ON_Cone cone;
    ON_Torus torus;
    ON_Arc tangent, floor_rim, seam_rim;
    if (!part.m_F[corner.cone].IsCone(&cone, floor_recipe_tol) ||
	!part.m_F[corner.torus].IsTorus(&torus, floor_recipe_tol) ||
	cone.Axis().IsParallelTo(up, ON_SQRT_EPSILON) != -1 ||
	!torus.Axis().IsParallelTo(up, ON_SQRT_EPSILON) ||
	!topology.rim(tangent, corner.cone, corner.torus) ||
	!topology.rim(floor_rim, floor_index, corner.torus) ||
	!topology.rim(seam_rim, corner.cone, corner.seam))
	return nullptr;

    const double sine = sin(cone.AngleInRadians());
    const double cosine = cos(cone.AngleInRadians());
    const double slope = tan(cone.AngleInRadians());
    const double minor = torus.MinorRadius();
    const double major = torus.MajorRadius();
    const ON_3dPoint tangent_center = torus.Center() + (minor * sine) * cone.Axis();
    if (!tangent.plane.Normal().IsParallelTo(up, ON_SQRT_EPSILON) ||
	!floor_rim.plane.Normal().IsParallelTo(up, ON_SQRT_EPSILON) ||
	!seam_rim.plane.Normal().IsParallelTo(up, ON_SQRT_EPSILON) ||
	ON_CrossProduct(torus.Center() - cone.ApexPoint(), up).Length() > floor_recipe_tol ||
	tangent.Center().DistanceTo(tangent_center) > floor_recipe_tol ||
	!NEAR_EQUAL(tangent.Radius(), major - minor * cosine, floor_recipe_tol) ||
	floor_rim.Center().DistanceTo(torus.Center() - minor * up) > floor_recipe_tol ||
	!NEAR_EQUAL(floor_rim.Radius(), major, floor_recipe_tol) ||
	!NEAR_ZERO(floor.DistanceTo(floor_rim.Center()), floor_recipe_tol) ||
	!NEAR_ZERO(seam.DistanceTo(seam_rim.Center()), floor_recipe_tol) ||
	ON_CrossProduct(seam_rim.Center() - cone.ApexPoint(), up).Length() > floor_recipe_tol ||
	!NEAR_EQUAL((tangent.Center() - cone.ApexPoint()) * cone.Axis() * slope, tangent.Radius(), floor_recipe_tol) ||
	!NEAR_EQUAL((seam_rim.Center() - cone.ApexPoint()) * cone.Axis() * slope, seam_rim.Radius(), floor_recipe_tol) ||
	!NEAR_EQUAL(tangent.AngleRadians(), ON_PI / 2.0, ON_SQRT_EPSILON) ||
	!NEAR_EQUAL(tangent.AngleRadians(), floor_rim.AngleRadians(), ON_SQRT_EPSILON) ||
	!NEAR_EQUAL(tangent.AngleRadians(), seam_rim.AngleRadians(), ON_SQRT_EPSILON) ||
	seam.DistanceTo(tangent_center) >= -floor_recipe_tol || floor.DistanceTo(tangent_center) >= -floor_recipe_tol)
	return nullptr;

    auto cell = std::make_unique<csg_recipe_node>();
    if (!floor_add(*cell, guards.bounded(std::move(boundaries))))
	return nullptr;
    auto sharp = std::make_unique<csg_recipe_node>();
    std::vector<ON_Plane> sector_planes;
    const auto radial = [&](const ON_Plane &plane) {
	return (plane.Normal() - (plane.Normal() * up) * up).UnitVector();
    };
    for (size_t side = 0; side < corner.pocket.size(); ++side) {
	ON_Plane pocket;
	ON_Cylinder roll, skirt, draft;
	ON_Sphere sphere;
	if (!part.m_F[corner.pocket[side]].IsPlanar(&pocket, floor_recipe_tol) ||
	    !part.m_F[corner.rolls[side]].IsCylinder(&roll, floor_recipe_tol) ||
	    !part.m_F[corner.skirts[side]].IsCylinder(&skirt, floor_recipe_tol) ||
	    !part.m_F[corner.drafts[side]].IsCylinder(&draft, floor_recipe_tol) ||
	    !part.m_F[corner.spheres[side]].IsSphere(&sphere, floor_recipe_tol))
	    return nullptr;
	pocket = floor_halfspace(pocket.Origin(), pocket.Normal(), inside);
	const auto &wall = walls.at(corner.walls[side]);
	if (!NEAR_ZERO(pocket.DistanceTo(cone.ApexPoint()), floor_recipe_tol) ||
	    !NEAR_EQUAL(pocket.Normal() * cone.Axis(), sine, ON_SQRT_EPSILON) ||
	    !floor_cylinder_tangent(roll, floor) || !floor_cylinder_tangent(roll, pocket) ||
	    !floor_cylinder_tangent(skirt, floor) || !floor_cylinder_tangent(skirt, wall) ||
	    !floor_cylinder_tangent(draft, pocket) || !floor_cylinder_tangent(draft, wall) ||
	    !floor_sphere_tangent(sphere, roll) || !floor_sphere_tangent(sphere, skirt) ||
	    !floor_sphere_tangent(sphere, draft) || !NEAR_EQUAL(roll.circle.Radius(), minor, floor_recipe_tol))
	    return nullptr;
	const ON_Plane sector = floor_halfspace(tangent_center, radial(pocket), inside);
	if (sector.DistanceTo(tangent.MidPoint()) >= -floor_recipe_tol ||
	    (!NEAR_ZERO(sector.DistanceTo(tangent.StartPoint()), floor_recipe_tol) &&
	     !NEAR_ZERO(sector.DistanceTo(tangent.EndPoint()), floor_recipe_tol)))
	    return nullptr;
	sector_planes.push_back(sector);
	const auto rolled_cut = [&](const ON_Cylinder &cylinder, const ON_Plane &side_plane) -> floor_node {
	    const auto &point = cylinder.Center();
	    const double radius = cylinder.circle.Radius();
	    const auto touch = point + radius * (side_plane.Normal() * up) * up;
	    auto cut = std::make_unique<csg_recipe_node>();
	    if (!floor_add(*cut, guards.bounded({ON_Plane(point, -radial(side_plane)), ON_Plane(touch, up)})) ||
		!floor_add(*cut, guards.cylinder(point, cylinder.Axis(), radius, inside), CSG_BOOL_SUBTRACT))
		return nullptr;
	    return cut;
	};
	auto side_cut = std::make_unique<csg_recipe_node>();
	if (!floor_add(*side_cut, guards.bounded({ON_Plane(pocket.Origin(), -pocket.Normal())})) ||
	    !floor_add(*side_cut, rolled_cut(roll, pocket)) ||
	    !floor_add(*sharp, std::move(side_cut), side ? CSG_BOOL_INTERSECT : CSG_BOOL_UNION) ||
	    !floor_add(*cell, rolled_cut(skirt, wall), CSG_BOOL_SUBTRACT))
	    return nullptr;
	const auto &draft_center = draft.Center();
	const auto &axis = draft.Axis();
	const std::vector<ON_Plane> wedge{
	    floor_halfspace(draft_center, ON_CrossProduct(axis, pocket.Normal()), draft_center + wall.Normal()),
	    floor_halfspace(draft_center, ON_CrossProduct(axis, wall.Normal()), draft_center + pocket.Normal())
	};
	auto draft_cut = std::make_unique<csg_recipe_node>();
	auto sphere_cut = std::make_unique<csg_recipe_node>();
	auto sphere_guard = wedge;
	sphere_guard.emplace_back(sphere.Center(), axis * up > 0.0 ? axis : -axis);
	if (!floor_add(*draft_cut, guards.bounded(wedge)) ||
	    !floor_add(*draft_cut, guards.cylinder(draft_center, axis, draft.circle.Radius(), inside), CSG_BOOL_SUBTRACT) ||
	    !floor_add(*sphere_cut, guards.bounded(std::move(sphere_guard))) ||
	    !floor_add(*sphere_cut, floor_primitive(SPHERE, sphere.Center(), ON_3dVector::ZeroVector, sphere.Radius()), CSG_BOOL_SUBTRACT) ||
	    !floor_add(*cell, std::move(draft_cut), CSG_BOOL_SUBTRACT) ||
	    !floor_add(*cell, std::move(sphere_cut), CSG_BOOL_SUBTRACT))
	    return nullptr;
    }
    if (!sector_planes.front().Normal().IsPerpendicularTo(sector_planes.back().Normal(), ON_SQRT_EPSILON))
	return nullptr;

    const ON_Plane lower(tangent_center, up);
    auto below = sector_planes;
    below.push_back(lower);
    sector_planes.emplace_back(tangent_center, -up);
    const auto &apex = cone.ApexPoint();
    const double near_height = seam.DistanceTo(apex);
    const double far_height = (apex - floor.Origin()) * up;
    if (near_height <= floor_recipe_tol || far_height <= near_height)
	return nullptr;
    const double start = near_height - std::min(near_height / 2.0, far_height - near_height);
    const double end = far_height + (far_height - near_height);
    auto frustum = floor_primitive(CONE, apex + start * cone.Axis(), cone.Axis(), start * slope, end * slope);
    frustum->params.height = end - start;
    auto cone_keep = std::make_unique<csg_recipe_node>();
    auto radial_cut = std::make_unique<csg_recipe_node>();
    auto torus_keep = std::make_unique<csg_recipe_node>();
    auto keep = std::make_unique<csg_recipe_node>();
    if (!floor_add(*cone_keep, guards.bounded(std::move(sector_planes))) ||
	!floor_add(*cone_keep, std::move(frustum), CSG_BOOL_SUBTRACT) ||
	!floor_add(*radial_cut, guards.cylinder(torus.Center(), torus.Axis(), major, inside)) ||
	!floor_add(*radial_cut, floor_primitive(TORUS, torus.Center(), torus.Axis(), major, minor), CSG_BOOL_SUBTRACT) ||
	!floor_add(*torus_keep, guards.bounded(std::move(below))) ||
	!floor_add(*torus_keep, std::move(radial_cut), CSG_BOOL_SUBTRACT) ||
	!floor_add(*keep, std::move(cone_keep)) ||
	!floor_add(*keep, std::move(torus_keep)) || !floor_add(*sharp, std::move(keep), CSG_BOOL_SUBTRACT) ||
	!floor_add(*cell, std::move(sharp), CSG_BOOL_SUBTRACT))
	return nullptr;
    return cell;
}

void
assign_floor_recipe_ids(csg_recipe_node &node, struct subbrep_shoal_data *shoal, int &next_id)
{
    node.params.s = shoal;
    node.params.csg_id = next_id++;
    for (const auto &child : node.children)
	assign_floor_recipe_ids(*child, shoal, next_id);
}

void
install_nested_nucleus(struct subbrep_island_data &island, floor_node root, int &next_id,
    char operation = CSG_BOOL_UNION)
{
    auto *nucleus = island.nucleus;
    std::set<int> loops(island.island_loops, island.island_loops + island.island_loops_cnt);
    set_to_array(&nucleus->shoal_loops, &nucleus->shoal_loops_cnt, &loops);
    assign_floor_recipe_ids(*root, nucleus, next_id);
    island.island_type = COMB;
    nucleus->shoal_type = COMB;
    nucleus->shoal_id = root->params.csg_id;
    nucleus->params->csg_id = root->params.csg_id;
    nucleus->params->negative = operation == CSG_BOOL_SUBTRACT ? -1 : 1;
    nucleus->params->bool_op = operation;
    nucleus->recipe = root.release();
}

}

void
brep_csg::replace_nested_nucleus(struct subbrep_island_data &island, floor_node root, char operation)
{
    discard_island_recipe(&island);
    BU_GET(island.nucleus, struct subbrep_shoal_data);
    subbrep_shoal_init(island.nucleus, &island);
    install_nested_nucleus(island, std::move(root), *island.obj_cnt, operation);
}

struct subbrep_island_data *
brep_csg::make_nested_partition_recipe(const ON_Brep &part, floor_node root, int &next_id)
{
    struct subbrep_island_data *recipe;
    BU_GET(recipe, struct subbrep_island_data);
    subbrep_island_init(recipe, &part);
    recipe->island_id = next_id++;
    std::set<int> loops;
    for (int index = 0; index < part.m_L.Count(); ++index)
	loops.insert(index);
    set_to_array(&recipe->island_loops, &recipe->island_loops_cnt, &loops);
    set_key(recipe->key, recipe->island_loops_cnt, recipe->island_loops);
    island_faces_characterize(recipe);
    install_nested_nucleus(*recipe, std::move(root), next_id);
    return recipe;
}


static struct subbrep_island_data *
recognize_tangent_floor(const ON_Brep &part, int &next_id)
{
    floor_topology topology(part);
    constexpr size_t sides = 4;
    std::vector<floor_corner> corners;
    std::set<int> covered, outer;
    int floor_index = -1;
    for (int index = 0; index < part.m_F.Count(); ++index) {
	if (topology.types[index] != SURFACE_PLANE)
	    continue;
	const auto tori = topology.mates(index, SURFACE_TORUS);
	if (tori.size() != sides)
	    continue;
	if (floor_index >= 0)
	    return nullptr;
	floor_index = index;
	covered.insert(index);
	for (int torus : tori) {
	    floor_corner corner;
	    if (!match_floor_corner(corner, topology, floor_index, torus) ||
		(!corners.empty() && corners.front().seam != corner.seam))
		return nullptr;
	    covered.insert({corner.cone, corner.torus, corner.seam});
	    for (const auto *pair : {&corner.pocket, &corner.rolls, &corner.spheres,
		 &corner.drafts, &corner.skirts, &corner.walls})
		covered.insert(pair->begin(), pair->end());
	    outer.insert(corner.walls.begin(), corner.walls.end());
	    corners.push_back(corner);
	}
    }
    if (floor_index < 0 || covered.size() != topology.types.size() || outer.size() != sides)
	return nullptr;

    ON_Plane floor, seam;
    if (!part.m_F[floor_index].IsPlanar(&floor, floor_recipe_tol) ||
	!part.m_F[corners.front().seam].IsPlanar(&seam, floor_recipe_tol) ||
	!seam.Normal().IsParallelTo(floor.Normal(), ON_SQRT_EPSILON))
	return nullptr;

    const auto up = ((seam.Origin() - floor.Origin()) * floor.Normal() > 0.0) ? floor.Normal() : -floor.Normal();
    const double thickness = (seam.Origin() - floor.Origin()) * up;
    if (thickness <= floor_recipe_tol)
	return nullptr;
    floor = ON_Plane(floor.Origin(), -up);
    seam = ON_Plane(seam.Origin(), up);
    ON_3dVector offsets = ON_3dVector::ZeroVector;
    std::vector<ON_3dPoint> sites;
    for (const auto &corner : corners) {
	ON_Cone cone;
	if (!part.m_F[corner.cone].IsCone(&cone, floor_recipe_tol))
	    return nullptr;
	sites.push_back(floor.ClosestPointTo(cone.ApexPoint()));
	offsets += sites.back() - floor.Origin();
    }
    const auto center = floor.Origin() + offsets / static_cast<double>(sites.size());
    const auto inside = center + (thickness / 2.0) * up;
    std::map<int, ON_Plane> walls;
    for (int index : outer) {
	ON_Plane plane;
	if (!part.m_F[index].IsPlanar(&plane, floor_recipe_tol) ||
	    NEAR_ZERO(plane.DistanceTo(inside), floor_recipe_tol))
	    return nullptr;
	walls.emplace(index, floor_halfspace(plane.Origin(), plane.Normal(), inside));
    }
    const auto &normal = walls.begin()->second.Normal();
    const auto first_axis = (normal - (normal * up) * up).UnitVector();
    const auto second_axis = ON_CrossProduct(up, first_axis).UnitVector();
    if (!first_axis.IsUnitVector() || !second_axis.IsUnitVector())
	return nullptr;
    const std::array<ON_3dVector, 3> axes{first_axis, second_axis, up};
    std::map<int, ON_3dVector> wall_directions;
    std::set<int> wall_slots;
    for (const auto &entry : walls) {
	const auto &direction = entry.second.Normal();
	const auto radial = (direction - (direction * up) * up).UnitVector();
	for (size_t index = 0; index < 2; ++index) {
	    const int sign = radial.IsParallelTo(axes[index], ON_SQRT_EPSILON);
	    if (!sign)
		continue;
	    const int slot = 2 * static_cast<int>(index) + (sign > 0);
	    if (!wall_slots.insert(slot).second)
		return nullptr;
	    wall_directions.emplace(entry.first, sign * axes[index]);
	}
    }
    if (wall_directions.size() != sides)
	return nullptr;

    const auto bounds = part.BoundingBox();
    ON_3dPoint bound_corners[8];
    if (!bounds.GetCorners(bound_corners))
	return nullptr;
    floor_guards guards;
    guards.span = bounds.Diagonal().Length() + 2.0 * thickness;
    for (const auto &axis : axes) {
	double low = DBL_MAX;
	double high = -DBL_MAX;
	for (const auto &point : bound_corners) {
	    const double station = (point - inside) * axis;
	    low = std::min(low, station);
	    high = std::max(high, station);
	}
	guards.box.emplace_back(inside + (low - thickness) * axis, -axis);
	guards.box.emplace_back(inside + (high + thickness) * axis, axis);
    }
    auto root = std::make_unique<csg_recipe_node>();
    std::set<std::pair<bool, bool>> quadrants;
    for (size_t index = 0; index < corners.size(); ++index) {
	const auto offset = sites[index] - center;
	const double first = offset * first_axis;
	const double second = offset * second_axis;
	if (NEAR_ZERO(first, floor_recipe_tol) || NEAR_ZERO(second, floor_recipe_tol) ||
	    !quadrants.emplace(first > 0.0, second > 0.0).second)
	    return nullptr;
	const auto &corner = corners[index];
	const auto &first_wall = wall_directions.at(corner.walls.front());
	const auto &second_wall = wall_directions.at(corner.walls.back());
	if (!first_wall.IsPerpendicularTo(second_wall, ON_SQRT_EPSILON) ||
	    offset * first_wall <= floor_recipe_tol || offset * second_wall <= floor_recipe_tol)
	    return nullptr;
	std::vector<ON_Plane> constraints{floor, seam, ON_Plane(center, -first_wall), ON_Plane(center, -second_wall)};
	for (const auto &entry : walls)
	    constraints.push_back(entry.second);
	if (!floor_add(*root, floor_corner_recipe(topology, corner, floor_index, floor, seam, inside,
		walls, guards, std::move(constraints))))
	    return nullptr;
    }
    return make_nested_partition_recipe(part, std::move(root), next_id);
}


static bool
shared_cone_stations(ON_Interval &span, const ON_Brep &source, const ON_Plane &frame)
{
    int cones = 0;
    for (int index = 0; index < source.m_F.Count(); ++index) {
	const auto &face = source.m_F[index];
	ON_Cone cone;
	if (!face.IsCone(&cone, brep_support_tol))
	    continue;
	if (!cone.Axis().IsParallelTo(frame.Normal(), ON_SQRT_EPSILON))
	    return false;
	std::vector<double> rims;
	const auto &loop = *face.OuterLoop();
	for (int trim = 0; trim < loop.TrimCount(); ++trim) {
	    const auto *edge = loop.Trim(trim)->Edge();
	    ON_Arc arc;
	    if (edge && partition_edge_arc(arc, *edge) &&
		arc.plane.Normal().IsParallelTo(frame.Normal(), ON_SQRT_EPSILON))
		rims.push_back(frame.DistanceTo(arc.Center()));
	}
	if (rims.size() != 2)
	    return false;
	const ON_Interval candidate(std::min(rims[0], rims[1]), std::max(rims[0], rims[1]));
	if (!candidate.IsIncreasing())
	    return false;
	if (!cones) {
	    span = candidate;
	} else if (!NEAR_EQUAL(candidate.Min(), span.Min(), brep_support_tol) ||
		   !NEAR_EQUAL(candidate.Max(), span.Max(), brep_support_tol)) {
	    return false;
	}
	++cones;
    }
    return cones > 1;
}


static bool
partition_middle_slab(std::unique_ptr<ON_Brep> &slab, std::vector<std::unique_ptr<ON_Brep>> &remainder,
    const ON_Brep &source, const ON_Plane &frame, struct bu_vls *msgs)
{
    ON_Interval span;
    if (!shared_cone_stations(span, source, frame))
	return false;
    const double clearance = std::min(BREP_PLANAR_TOL, span.Length() / 4.0);
    const ON_3dVector axis = frame.Normal();
    std::vector<csg_face_partition> cuts{
	{ON_Plane(frame.Origin() + (span.Min() + clearance) * axis, axis), {}, {}},
	{ON_Plane(frame.Origin() + (span.Max() - clearance) * axis, -axis), {}, {}}
    };
    std::set<int> faces;
    for (int index = 0; index < source.m_F.Count(); ++index) {
	const auto &face = source.m_F[index];
	faces.insert(index);
	ON_Cone cone;
	const bool sections = face.IsPlanar(nullptr, brep_support_tol) ||
	    face.IsCylinder(nullptr, brep_support_tol) ||
	    (face.IsCone(&cone, brep_support_tol) && cone.Axis().IsParallelTo(axis, ON_SQRT_EPSILON));
	for (auto &cut : cuts) {
	    const auto side = sections ? partition_face_boundary(face, cut.plane) :
		partition_face_hull(face, cut.plane);
	    switch (side) {
		case PARTITION_OUTSIDE: cut.outside_faces.insert(index); break;
		case PARTITION_CROSSES: cut.cut_faces.insert(index); break;
		case PARTITION_INSIDE: break;
		case PARTITION_UNKNOWN:
		    if (msgs)
			bu_vls_printf(msgs, "Middle slab rejected: could not classify face %d against the cut\n", index);
		    return false;
	    }
	}
    }
    return csg_partition_outer_faces(slab, remainder, source, faces, cuts, msgs);
}


static bool
partition_has_analytic_supports(const ON_Brep &part)
{
    for (int index = 0; index < part.m_F.Count(); ++index) {
	if (GetSurfaceType(part.m_F[index].SurfaceOf(), brep_support_tol) == SURFACE_GENERAL)
	    return false;
    }
    return true;
}


namespace {

constexpr double sweep_window_overlap = BREP_PLANAR_TOL / 5.0;

bool
sweep_trim_domain(std::array<ON_Interval, 2> &interior, std::vector<ON_BoundingBox> &trim_hulls,
    const ON_BrepFace &face)
{
    const auto *outer = face.OuterLoop();
    if (face.LoopCount() != 1 || !outer || outer->TrimCount() != 4)
	return false;
    const auto &loop = *outer;
    const ON_2dPoint center(face.Domain(0).Mid(), face.Domain(1).Mid());
    std::vector<int> sides;
    for (int index = 0; index < loop.TrimCount(); ++index) {
	ON_BoundingBox uv;
	if (!partition_trim_uv_hull(uv, *loop.Trim(index)))
	    return false;
	trim_hulls.push_back(uv);
	int side = -1;
	for (int axis = 0; axis < 2; ++axis) {
	    if (uv.Max()[axis] < center[axis])
		side = axis;
	    if (uv.Min()[axis] > center[axis])
		side = axis + 2;
	}
	if (side < 0 || std::find(sides.begin(), sides.end(), side) != sides.end() ||
	    (!sides.empty() && side % 2 == sides.back() % 2))
	    return false;
	sides.push_back(side);
	if (side < 2)
	    interior[side][0] = std::max(face.Domain(side).Min(), uv.Max()[side]);
	else
	    interior[side - 2][1] = std::min(face.Domain(side - 2).Max(), uv.Min()[side - 2]);
    }
    return interior[0].IsIncreasing() && interior[1].IsIncreasing();
}

bool
sweep_outward_shell(const ON_Brep &part)
{
    if (!part.IsSolid())
	return false;
    const auto &box = part.BoundingBox();
    const double roundoff = ON_ZERO_TOLERANCE * std::max({1.0,
	box.Min().MaximumCoordinate(), box.Max().MaximumCoordinate()});
    for (int index = 0; index < part.m_F.Count(); ++index) {
	const auto &face = part.m_F[index];
	const auto *surface = ON_PlaneSurface::Cast(face.SurfaceOf());
	if (!surface)
	    continue;
	ON_Plane plane = surface->m_plane;
	if (face.m_bRev)
	    plane.Flip();
	bool supported = true;
	bool has_depth = false;
	for (int other = 0; other < part.m_F.Count(); ++other) {
	    if (index == other)
		continue;
	    ON_Interval range;
	    if (!partition_face_range(range, part.m_F[other], plane) || range.Max() > roundoff) {
		supported = false;
		break;
	    }
	    has_depth |= range.Min() < -roundoff;
	}
	if (supported && has_depth)
	    return true;
    }
    return false;
}

bool
sweep_is_graph(const ON_NurbsCurve &profile, int across)
{
    const double station = profile.PointAtStart().z;
    const double sign = profile.PointAtEnd()[across] > profile.PointAtStart()[across] ? 1.0 : -1.0;
    double previous = -DBL_MAX;
    for (int cv = 0; cv < profile.CVCount(); ++cv) {
	ON_3dPoint point;
	if (!(profile.Weight(cv) > 0.0) || !profile.GetCV(cv, point) ||
	    !NEAR_EQUAL(point.z, station, ON_ZERO_TOLERANCE * std::max(1.0, point.MaximumCoordinate())) ||
	    sign * point[across] <= previous)
	    return false;
	previous = sign * point[across];
    }
    return true;
}

floor_guards
sweep_window_guards(const ON_BoundingBox &box, const ON_Plane &frame)
{
    floor_guards limits{};
    limits.span = box.Diagonal().Length();
    const std::array<ON_3dVector, 3> axes{frame.xaxis, frame.yaxis, frame.zaxis};
    for (int index = 0; index < 3; ++index) {
	limits.box.emplace_back(frame.Origin() + box.Min()[index] * axes[index], -axes[index]);
	limits.box.emplace_back(frame.Origin() + box.Max()[index] * axes[index], axes[index]);
    }
    return limits;
}

floor_node
sweep_window_box(const ON_BoundingBox &box, const ON_Plane &frame)
{
    return sweep_window_guards(box, frame).bounded({});
}

floor_node
sweep_window_extrude(ON_NurbsCurve profile, const ON_BoundingBox &window, const ON_Plane &frame,
    const ON_Xform &to_world, int depth, bool positive)
{
    const double base = window.Min().z - sweep_window_overlap;
    const double end = window.Max().z + sweep_window_overlap;
    if (!profile.Translate((base - profile.PointAtStart().z) * ON_3dVector::ZAxis))
	return nullptr;
    std::array<ON_3dPoint, 4> closing{profile.PointAtEnd(), profile.PointAtEnd(),
	profile.PointAtStart(), profile.PointAtStart()};
    closing[1][depth] = closing[2][depth] = positive ? window.Min()[depth] - sweep_window_overlap :
	window.Max()[depth] + sweep_window_overlap;
    auto node = floor_primitive(EXTRUSION, frame.Origin() + base * frame.zaxis, (end - base) * frame.zaxis, 0.0);
    node->profile = std::make_unique<ON_NurbsCurve[]>(closing.size());
    node->profile_refs = std::make_unique<ON_NurbsCurve *[]>(closing.size());
    node->profile[0] = std::move(profile);
    if (!node->profile[0].Transform(to_world))
	return nullptr;
    for (size_t index = 1; index < closing.size(); ++index) {
	const ON_LineCurve line(to_world * closing[index - 1], to_world * closing[index]);
	if (!line.GetNurbForm(node->profile[index]))
	    return nullptr;
    }
    for (size_t index = 0; index < closing.size(); ++index)
	node->profile_refs[index] = &node->profile[index];
    BN_VMOVE(node->params.u_vec, frame.xaxis);
    BN_VMOVE(node->params.v_vec, frame.yaxis);
    node->params.profile_curve_cnt = closing.size();
    node->params.profile_curves = node->profile_refs.get();
    return node;
}

bool
sweep_other_face_hulls(std::vector<ON_BoundingBox> &hulls, const ON_Brep &part,
    int selected, const ON_Xform &to_local)
{
    for (int index = 0; index < part.m_F.Count(); ++index) {
	if (index == selected)
	    continue;
	const auto &face = part.m_F[index];
	ON_BoundingBox hull;
	if (!partition_support_hull(hull, *face.SurfaceOf(), face.OuterLoop()->m_pbox, to_local))
	    return false;
	hulls.push_back(hull);
    }
    return true;
}

floor_node
sweep_span_window(floor_node &mask, const ON_NurbsCurve &profile, const ON_Interval &span,
    const ON_Interval &stations, const ON_Plane &frame, const ON_Xform &to_world,
    int across, bool positive, const std::vector<ON_BoundingBox> &other_faces)
{
    constexpr std::array<double, 5> insets{0.04, 0.08, 0.15, 0.24, 0.32};
    constexpr double depth_padding = 2.0 * BREP_PLANAR_TOL;
    const int depth = 1 - across;
    for (double inset : insets) {
	ON_NurbsCurve strip(profile);
	const ON_Interval range(span.ParameterAt(inset), span.ParameterAt(1.0 - inset));
	ON_BoundingBox hull;
	if (!strip.Trim(range) || !strip.GetBoundingBox(hull))
	    continue;
	const double start = strip.PointAtStart()[across];
	const double end = strip.PointAtEnd()[across];
	hull.m_min[across] = std::min(start, end) + sweep_window_overlap;
	hull.m_max[across] = std::max(start, end) - sweep_window_overlap;
	hull.m_min[depth] -= depth_padding;
	hull.m_max[depth] += depth_padding;
	hull.m_min.z = stations.Min();
	hull.m_max.z = stations.Max();
	const ON_3dVector margin(sweep_window_overlap, sweep_window_overlap, sweep_window_overlap);
	const ON_BoundingBox inner(hull.Min() + margin, hull.Max() - margin);
	const ON_BoundingBox padded(hull.Min() - margin, hull.Max() + margin);
	if (!inner.IsValid() || !(inner.Volume() > 0.0) || std::any_of(other_faces.begin(), other_faces.end(),
		[&](const ON_BoundingBox &other) { return !padded.IsDisjoint(other); }))
	    continue;
	auto exact = std::make_unique<csg_recipe_node>();
	auto removal = sweep_window_box(inner, frame);
	if (removal && floor_add(*exact, sweep_window_extrude(std::move(strip), hull, frame, to_world, depth, positive)) &&
	    floor_add(*exact, sweep_window_box(hull, frame), CSG_BOOL_INTERSECT)) {
	    mask = std::move(removal);
	    return exact;
	}
    }
    return nullptr;
}

size_t
sweep_face_windows(csg_recipe_node &remainder, csg_recipe_node &recipe, const ON_Brep &part,
    const ON_BrepFace &face)
{
    if (!ON_NurbsSurface::Cast(face.SurfaceOf()) || face.IsPlanar(nullptr, floor_recipe_tol))
	return 0;
    ON_3dVector axis;
    int path = -1;
    std::array<ON_Interval, 2> interior;
    std::vector<ON_BoundingBox> trim_hulls;
    if (!exact_translational_surface(face.SurfaceOf(), &path, &axis) || !axis.Unitize() ||
	!sweep_trim_domain(interior, trim_hulls, face))
	return 0;

    const int section = 1 - path;
    const std::unique_ptr<ON_Curve> iso(face.SurfaceOf()->IsoCurve(section, interior[path].Mid()));
    ON_NurbsCurve profile;
    if (!iso || !iso->GetNurbForm(profile))
	return 0;
    ON_3dVector horizontal = ON_Plane(ON_3dPoint::Origin, axis).xaxis;
    for (int index = 0; index < part.m_F.Count(); ++index) {
	ON_Plane plane;
	if (part.m_F[index].IsPlanar(&plane, floor_recipe_tol) &&
	    plane.Normal().IsPerpendicularTo(axis, ON_SQRT_EPSILON)) {
	    horizontal = ON_CrossProduct(ON_CrossProduct(axis, plane.Normal()), axis).UnitVector();
	    break;
	}
    }
    const ON_Plane frame(profile.PointAtStart(), horizontal, ON_CrossProduct(axis, horizontal));
    ON_Xform to_local, to_world;
    if (!frame.IsValid() || !to_local.ChangeBasis(ON_xy_plane, frame) ||
	!to_world.ChangeBasis(frame, ON_xy_plane) || !profile.Transform(to_local))
	return 0;

    ON_BoundingBox endpoints;
    for (int side = 0; side < 2; ++side) {
	ON_2dPoint uv;
	uv[path] = interior[path][side];
	uv[section] = interior[section].Mid();
	if (!endpoints.Set(to_local * face.PointAt(uv.x, uv.y), endpoints.IsValid()))
	    return 0;
    }
    constexpr double sweep_end_inset = 1.0 / 32.0;
    const ON_Interval height(endpoints.Min().z, endpoints.Max().z);
    const ON_Interval stations(height.ParameterAt(sweep_end_inset), height.ParameterAt(1.0 - sweep_end_inset));
    if (stations.Length() <= 2.0 * sweep_window_overlap)
	return 0;

    std::vector<ON_BoundingBox> exclusions;
    if (!sweep_other_face_hulls(exclusions, part, face.m_face_index, to_local))
	return 0;
    for (const auto &uv : trim_hulls) {
	ON_BoundingBox hull;
	if (!partition_support_hull(hull, *face.SurfaceOf(), uv, to_local))
	    return 0;
	exclusions.push_back(hull);
    }
    const int span_count = profile.SpanCount();
    std::vector<double> knots(span_count + 1);
    if (!profile.GetSpanVector(knots.data()))
	return 0;
    const auto chord = profile.PointAtEnd() - profile.PointAtStart();
    const int preferred = fabs(chord.x) >= fabs(chord.y) ? 0 : 1;
    size_t windows = 0;
    for (int index = 0; index < span_count; ++index) {
	const ON_Interval span(std::max(knots[index], interior[section].Min()),
	    std::min(knots[index + 1], interior[section].Max()));
	if (!span.IsIncreasing())
	    continue;
	ON_2dPoint uv;
	uv[path] = interior[path].Mid();
	uv[section] = span.Mid();
	auto normal = face.NormalAt(uv.x, uv.y);
	if (!normal.IsValid())
	    continue;
	if (face.m_bRev)
	    normal.Reverse();
	for (int across : {preferred, 1 - preferred}) {
	    const double orientation = normal * (across == 0 ? frame.yaxis : frame.xaxis);
	    if (NEAR_ZERO(orientation, ON_SQRT_EPSILON) || !sweep_is_graph(profile, across))
		continue;
	    floor_node mask;
	    auto patch = sweep_span_window(mask, profile, span, stations, frame, to_world, across,
		orientation > 0.0, exclusions);
	    if (!patch)
		continue;
	    floor_add(remainder, std::move(mask), CSG_BOOL_SUBTRACT);
	    floor_add(recipe, std::move(patch));
	    ++windows;
	    break;
	}
    }
    return windows;
}

} // namespace

static size_t append_torus_corner_windows(struct bu_vls *msgs, csg_recipe_node &remainder,
    csg_recipe_node &root, const ON_Brep &part, double max_deviation_mm);
static floor_node drafted_shell_recipe(const ON_Brep &part, double deviation, double &peak);
static floor_node drafted_cap_recipe(const ON_Brep &part, double deviation, double &peak, struct bu_vls *msgs,
    ON_Plane *partition = nullptr);

static bool
try_rebuilt_cylindrical_island(struct bu_vls *msgs, struct subbrep_island_data &island,
    std::unique_ptr<ON_Brep> &part, double max_deviation_mm)
{
    if (max_deviation_mm < brep_support_tol)
	return false;
    bool have_cylinder = false;
    for (int index = 0; index < part->m_F.Count(); ++index) {
	const auto &face = part->m_F[index];
	if (face.IsPlanar(nullptr, brep_support_tol))
	    continue;
	if (!face.IsCylinder(nullptr, brep_support_tol))
	    return false;
	have_cylinder = true;
    }
    if (!have_cylinder)
	return false;

    int next_id = *island.obj_cnt;
    auto *recipe = recognize_partition_core(*part, next_id);
    if (!recipe)
	return false;

    recipe->local_brep = part.release();
    discard_island_recipe(&island);
    BU_GET(island.partition_cores, struct bu_ptbl);
    bu_ptbl_init(island.partition_cores, 1, "rebuilt island recipe");
    bu_ptbl_ins(island.partition_cores, (long *)recipe);
    *island.obj_cnt = next_id;
    island.local_brep_bool_op = CSG_BOOL_UNION;
    island.island_type = COMB;
    if (msgs)
	bu_vls_printf(msgs, "Recognized a rebuilt planar and cylindrical island\n");
    return true;
}

static bool
try_sweep_window_partition(struct bu_vls *msgs, struct subbrep_island_data &island, double max_deviation_mm)
{
    if (island.island_loops_cnt != island.island_faces_cnt)
	return false;
    std::unique_ptr<ON_Brep> part(subbrep_make_brep_from_loops(island.brep,
	island.island_loops, island.island_loops_cnt, island.fil, island.fil_cnt));
    if (!part || part->m_F.Count() != island.island_faces_cnt || !part->IsValid() || !sweep_outward_shell(*part))
	return false;
    if (try_rebuilt_cylindrical_island(msgs, island, part, max_deviation_mm))
	return true;
    floor_node cap;
    floor_node lower_slab;
    double cap_peak = 0.0;
    if (max_deviation_mm > 0.0) {
	double peak = 0.0;
	auto shell = drafted_shell_recipe(*part, max_deviation_mm, peak);
	if (shell) {
	    replace_nested_nucleus(island, std::move(shell), CSG_BOOL_UNION);
	    if (msgs)
		bu_vls_printf(msgs, "Approximated a closed drafted roll shell (sampled maximum %.9g mm)\n", peak);
	    return true;
	}
	ON_Plane partition;
	cap = drafted_cap_recipe(*part, max_deviation_mm, cap_peak, msgs, &partition);
	if (cap) {
	    const ON_Plane frame(part->BoundingBox().Center(), partition.Normal());
	    lower_slab = bounded_recipe_guards(*part, frame).bounded({partition});
	    if (!lower_slab)
		cap.reset();
	}
    }
    auto retained = std::make_unique<csg_recipe_node>();
    auto original = std::make_unique<csg_recipe_node>();
    original->params.csg_type = BREP;
    floor_add(*retained, std::move(original));
    auto root = std::make_unique<csg_recipe_node>();
    auto &remainder = *retained;
    floor_add(*root, std::move(retained));
    size_t windows = 0;
    for (int index = 0; index < part->m_F.Count(); ++index)
	windows += sweep_face_windows(remainder, *root, *part, part->m_F[index]);
    const size_t approximate = max_deviation_mm > 0.0 ?
	append_torus_corner_windows(msgs, remainder, *root, *part, max_deviation_mm) : 0;
    if (!windows && !approximate && !cap)
	return false;
    remainder.children.front()->brep = std::move(part);
    if (cap) {
	floor_add(*root, std::move(lower_slab), CSG_BOOL_INTERSECT);
	auto combined = std::make_unique<csg_recipe_node>();
	floor_add(*combined, std::move(root));
	floor_add(*combined, std::move(cap));
	root = std::move(combined);
	if (msgs)
	    bu_vls_printf(msgs, "Approximated a partitioned drafted cap with reflex rolls (sampled maximum %.9g mm)\n", cap_peak);
    }
    replace_nested_nucleus(island, std::move(root), CSG_BOOL_UNION);
    if (msgs)
	bu_vls_printf(msgs, "Partitioned island %s into %zu exact extrusion windows and a BRep remainder\n",
	    bu_vls_addr(island.key), windows);
    return true;
}

namespace {
constexpr double axial_slab_overlap = 4.0 * brep_support_tol;
enum class end_partition_recipe { slab_pair, rounded_polyhedron };

struct rail_meridian {
    ON_3dPoint origin;
    ON_3dVector axis;
    ON_Interval extent;
    std::vector<double> heights;
    std::vector<std::array<double, 4>> radii;

    ON_2dPoint project(const ON_3dPoint &point) const
    {
	const auto offset = point - origin;
	const double height = offset * axis;
	return ON_2dPoint((offset - height * axis).Length(), height);
    }

    double radius(double height) const
    {
	if (height <= heights.front())
	    return radii.front().front();
	if (height >= heights.back())
	    return radii.back().back();
	const size_t span = std::upper_bound(heights.begin(), heights.end(), height) - heights.begin() - 1;
	const double fraction = (height - heights[span]) / (heights[span + 1] - heights[span]);
	auto values = radii[span];
	for (size_t order = values.size() - 1; order; --order) {
	    for (size_t index = 0; index < order; ++index)
		values[index] += fraction * (values[index + 1] - values[index]);
	}
	return values.front();
    }
};

const ON_BrepEdge *
rounded_end_join(const floor_topology &topology, int first, int second)
{
    const auto edge = topology.edges.find(std::minmax(first, second));
    return edge == topology.edges.end() || edge->second.size() != 1 ? nullptr : &topology.part.m_E[edge->second.front()];
}

bool
fit_rail_meridian(rail_meridian &fit, const ON_BrepEdge &neck, const std::array<const ON_BrepEdge *, 2> &rails,
    const ON_Cylinder &cylinder, const ON_3dVector &up, double deviation)
{
    fit.origin = cylinder.Center();
    fit.axis = cylinder.Axis();
    if (fit.axis * up < 0.0)
	fit.axis = -fit.axis;
    const auto neck_points = partition_edge_samples(neck);
    double station = 0.0;
    for (const auto &point : neck_points)
	station += fit.project(point).y / neck_points.size();
    fit.origin += station * fit.axis;
    const double neck_radius = cylinder.circle.Radius();
    for (const auto &point : neck_points) {
	const auto projected = fit.project(point);
	if (std::hypot(projected.x - neck_radius, projected.y) > deviation)
	    return false;
    }

    std::array<std::vector<ON_2dPoint>, 2> paths;
    for (size_t index = 0; index < rails.size(); ++index) {
	auto points = partition_edge_samples(*rails[index]);
	if (fit.project(points.front()).y > fit.project(points.back()).y)
	    std::reverse(points.begin(), points.end());
	for (const auto &point : points) {
	    const auto projected = fit.project(point);
	    if (!paths[index].empty() && projected.y <= paths[index].back().y)
		return false;
	    paths[index].push_back(projected);
	}
	if (fabs(paths[index].back().y) > deviation ||
	    fabs(paths[index].back().x - neck_radius) > deviation)
	    return false;
    }

    const double base = std::max(paths[0].front().y, paths[1].front().y);
    if (base >= -floor_recipe_tol || fabs(paths[0].front().y - paths[1].front().y) > deviation)
	return false;
    const auto interpolate = [](const auto &path, double height) {
	const auto upper = std::upper_bound(path.begin(), path.end(), height,
	    [](double target, const ON_2dPoint &point) { return target < point.y; });
	if (upper == path.begin())
	    return path.front().x;
	if (upper == path.end())
	    return path.back().x;
	const auto &lower = *std::prev(upper);
	return lower.x + (upper->x - lower.x) * (height - lower.y) / (upper->y - lower.y);
    };

    constexpr size_t span_count = 11;
    std::array<double, span_count + 1> radii{}, slopes{};
    std::array<double, span_count> secants{}, intervals{};
    for (size_t index = 0; index <= span_count; ++index) {
	const double fraction = static_cast<double>(index) / span_count;
	const double height = base * (1.0 - fraction * fraction);
	fit.heights.push_back(height);
	radii[index] = index == span_count ? neck_radius :
	    (interpolate(paths[0], height) + interpolate(paths[1], height)) / 2.0;
	if (radii[index] <= floor_recipe_tol || (index && radii[index] > radii[index - 1] + floor_recipe_tol))
	    return false;
	if (index) {
	    intervals[index - 1] = height - fit.heights[index - 1];
	    secants[index - 1] = (radii[index] - radii[index - 1]) / intervals[index - 1];
	}
    }

    slopes.front() = secants.front();
    for (size_t index = 1; index < span_count; ++index) {
	if (secants[index - 1] * secants[index] <= 0.0)
	    continue;
	const double left = 2.0 * intervals[index] + intervals[index - 1];
	const double right = intervals[index] + 2.0 * intervals[index - 1];
	slopes[index] = (left + right) / (left / secants[index - 1] + right / secants[index]);
    }
    for (size_t index = 0; index < span_count; ++index) {
	const double third = intervals[index] / 3.0;
	fit.radii.push_back({radii[index], radii[index] + third * slopes[index],
	    radii[index + 1] - third * slopes[index + 1], radii[index + 1]});
    }
    for (const auto &path : paths) {
	for (const auto &point : path) {
	    if (fabs(point.x - fit.radius(point.y)) > deviation)
		return false;
	}
    }
    return true;
}

floor_node
rail_revolve(const rail_meridian &fit, const ON_3dVector &radial)
{
    const double base = fit.extent.Min();
    const double top = fit.extent.Max();
    auto node = floor_primitive(REVOLUTION, fit.origin, fit.axis, 0.0);
    BN_VMOVE(node->params.u_vec, radial);
    node->params.angle = 2.0 * ON_PI;
    const auto point = [&](double radius, double height) { return fit.origin + radius * radial + height * fit.axis; };
    const auto low = point(fit.radii.front().front(), base);
    const auto high = point(fit.radii.back().back(), top);
    const std::array<ON_3dPoint, 6> closure{point(fit.radii.back().back(), fit.heights.back()), high,
	point(0.0, top), point(0.0, base), low, point(fit.radii.front().front(), fit.heights.front())};
    const size_t count = fit.radii.size() + closure.size() - 1;
    node->profile = std::make_unique<ON_NurbsCurve[]>(count);
    node->profile_refs = std::make_unique<ON_NurbsCurve *[]>(count);
    size_t index = 0;
    for (const auto &radii : fit.radii) {
	const ON_Interval range(fit.heights[index], fit.heights[index + 1]);
	ON_BezierCurve curve(3, false, static_cast<int>(radii.size()));
	for (size_t control = 0; control < radii.size(); ++control) {
	    if (!curve.SetCV(static_cast<int>(control), point(radii[control], range.ParameterAt(static_cast<double>(control) / (radii.size() - 1)))))
		return nullptr;
	}
	if (!curve.GetNurbForm(node->profile[index++]))
	    return nullptr;
    }
    for (size_t line = 1; line < closure.size(); ++line) {
	if (!ON_LineCurve(closure[line - 1], closure[line]).GetNurbForm(node->profile[index++]))
	    return nullptr;
    }
    for (size_t curve = 0; curve < count; ++curve)
	node->profile_refs[curve] = &node->profile[curve];
    node->params.profile_curve_cnt = count;
    node->params.profile_curves = node->profile_refs.get();
    return node;
}

using rail_profiles = std::map<const csg_recipe_node *, rail_meridian>;

bool
rounded_end_contains(const csg_recipe_node &node, const rail_profiles &profiles, const ON_3dPoint &point)
{
    const auto &params = node.params;
    switch (params.csg_type) {
	case ARBN:
	    for (size_t index = 0; index < params.plane_cnt; ++index) {
		const auto &plane = params.planes[index];
		if (VDOT(plane, point) > plane[3])
		    return false;
	    }
	    return true;
	case CONE:
	case CYLINDER: {
	    const auto offset = point - ON_3dPoint(params.origin);
	    ON_3dVector height(params.hv);
	    if (params.csg_type == CONE)
		height *= params.height;
	    const double axial = (offset * height) / height.LengthSquared();
	    const double radius = params.csg_type == CONE ? params.radius + axial * (params.r2 - params.radius) : params.radius;
	    return axial >= 0.0 && axial <= 1.0 && (offset - axial * height).Length() <= radius;
	}
	case ELLIPTICAL_CYLINDER: {
	    const auto offset = point - ON_3dPoint(params.origin);
	    const ON_3dVector height(params.hv), major(params.u_vec), minor(params.v_vec);
	    const double axial = (offset * height) / height.LengthSquared();
	    return axial >= 0.0 && axial <= 1.0 &&
		std::hypot((offset * major) / major.LengthSquared(), (offset * minor) / minor.LengthSquared()) <= 1.0;
	}
	case PLANAR_VOLUME: {
	    double angle = 0.0;
	    for (int index = 0; index < params.csg_face_cnt; ++index) {
		const auto first = ON_3dPoint(params.csg_verts[params.csg_faces[3 * index]]) - point;
		const auto second = ON_3dPoint(params.csg_verts[params.csg_faces[3 * index + 1]]) - point;
		const auto third = ON_3dPoint(params.csg_verts[params.csg_faces[3 * index + 2]]) - point;
		angle += std::atan2(first * ON_CrossProduct(second, third), first.Length() * second.Length() * third.Length() +
		    (first * second) * third.Length() + (first * third) * second.Length() + (second * third) * first.Length());
	    }
	    return fabs(angle) > ON_PI;
	}
	case SPHERE: return point.DistanceTo(ON_3dPoint(params.origin)) <= params.radius;
	case REVOLUTION:
	    if (!circular_revolution(params)) {
		const auto &fit = profiles.at(&node);
		const auto local = fit.project(point);
		return fit.extent.Includes(local.y) && local.x <= fit.radius(local.y);
	    }
	    [[fallthrough]];
	case TORUS: {
	    const auto offset = point - ON_3dPoint(params.origin);
	    const ON_3dVector axis(params.hv);
	    const double height = offset * axis;
	    const auto radial = offset - height * axis;
	    if (std::hypot(radial.Length() - params.radius, height) > params.r2)
		return false;
	    if (params.csg_type == TORUS)
		return true;
	    const ON_3dVector start(params.u_vec);
	    const double angle = std::atan2(radial * ON_CrossProduct(axis, start), radial * start);
	    return (angle < 0.0 ? angle + 2.0 * ON_PI : angle) <= params.angle;
	}
	case COMB: {
	    bool inside = false;
	    for (const auto &child : node.children) {
		switch (child->params.bool_op) {
		    case CSG_BOOL_UNION: inside = inside || rounded_end_contains(*child, profiles, point); break;
		    case CSG_BOOL_INTERSECT: inside = inside && rounded_end_contains(*child, profiles, point); break;
		    case CSG_BOOL_SUBTRACT: inside = inside && !rounded_end_contains(*child, profiles, point); break;
		}
	    }
	    return inside;
	}
	default: return false;
    }
}

template <typename Contains>
double
sampled_boundary_offset(const Contains &contains, const ON_3dPoint &point, const ON_3dVector &direction, double low, double high)
{
    constexpr int refine_steps = 12;
    const bool low_inside = contains(point + low * direction);
    for (int step = 0; step < refine_steps; ++step) {
	const double offset = 0.5 * (low + high);
	if (contains(point + offset * direction) == low_inside)
	    low = offset;
	else
	    high = offset;
    }
    return std::max(fabs(low), fabs(high));
}

bool
check_rounded_end_fit(const ON_Brep &part, const std::set<int> &faces, const csg_recipe_node &upper,
    const csg_recipe_node &lower, const rail_profiles &profiles, double radius, double deviation, struct bu_vls *msgs)
{
    constexpr int check_grid = 37;
    double peak = 0.0;
    size_t sample_count = 0;
    const auto contains = [&](const ON_3dPoint &point) {
	return rounded_end_contains(lower, profiles, point) || rounded_end_contains(upper, profiles, point);
    };
    for (int face : faces) {
	std::vector<trimmed_face_sample> samples;
	if (!sample_trimmed_face(samples, part.m_F[face], check_grid))
	    return false;
	for (const auto &sample : samples) {
	    const auto &point = sample.position;
	    auto direction = sample.normal;
	    double low = 0.0, high = 0.0;
	    const bool center_inside = contains(point);
	    const auto bracket = [&](const auto &axis) {
		constexpr int offsets = 8;
		for (int step = 1; step <= offsets; ++step) {
		    const double offset = deviation * step / offsets;
		    if (contains(point - offset * axis) != center_inside) {
			low = -offset;
			high = 0.0;
			return true;
		    }
		    if (contains(point + offset * axis) != center_inside) {
			low = 0.0;
			high = offset;
			return true;
		    }
		}
		return false;
	    };
	    bool bracketed = bracket(direction);
	    if (!bracketed) {
		const ON_Plane tangent(point, sample.normal);
		constexpr int azimuths = 8;
		const double grazing = std::min(0.25, deviation / (8.0 * radius));
		for (double slope : {1.0, grazing}) {
		    for (int azimuth = 0; azimuth < azimuths && !bracketed; ++azimuth) {
			const double angle = 2.0 * ON_PI * azimuth / azimuths;
			direction = (slope * sample.normal + std::cos(angle) * tangent.xaxis + std::sin(angle) * tangent.yaxis).UnitVector();
			bracketed = bracket(direction);
		    }
		}
	    }
	    if (!bracketed) {
		if (msgs)
		    bu_vls_printf(msgs, "Rail-constrained blend failed sampled solid check at local face %d, point (%.9g %.9g %.9g)\n",
			face, point.x, point.y, point.z);
		return false;
	    }
	    peak = std::max(peak, sampled_boundary_offset(contains, point, direction, low, high));
	    ++sample_count;
	}
    }
    if (msgs)
	bu_vls_printf(msgs, "Approximated %zu rail-constrained blends (%zu assembled solid samples, maximum %.9g mm)\n",
	    profiles.size(), sample_count, peak);
    return true;
}

floor_node
rounded_end_rail_cut(const floor_guards &guards, const std::vector<ON_Plane> &limits, const ON_Plane &wall,
    const ON_Cylinder &rail, const ON_3dPoint &inside, const ON_3dVector &up)
{
    const auto &point = rail.Center();
    const auto &normal = wall.Normal();
    auto horizontal = normal - (normal * up) * up;
    auto cut_normal = up - (up * normal) * normal;
    if (!horizontal.Unitize() || !cut_normal.Unitize())
	return nullptr;
    const auto bounded = [&](const ON_Plane &side, const ON_Plane *outer = nullptr) {
	auto bounds = limits;
	bounds.push_back(side);
	if (outer)
	    bounds.push_back(*outer);
	return guards.bounded(std::move(bounds));
    };
    const ON_Plane above(point, -cut_normal), below(point, cut_normal);
    const ON_Plane beyond_wall(wall.Origin(), -normal), beyond_rail(point, -horizontal);
    auto tube = std::make_unique<csg_recipe_node>();
    if (!floor_add(*tube, bounded(below)) ||
	!floor_add(*tube, guards.cylinder(point, rail.Axis(), rail.circle.Radius(), inside), CSG_BOOL_INTERSECT))
	return nullptr;
    auto cut = std::make_unique<csg_recipe_node>();
    if (!floor_add(*cut, bounded(above, &beyond_wall)) || !floor_add(*cut, bounded(below, &beyond_rail)) ||
	!floor_add(*cut, std::move(tube)))
	return nullptr;
    return cut;
}

floor_node
rounded_end_blends(const floor_topology &topology, const std::set<int> &whole, const std::map<int, ON_Plane> &walls,
    const std::set<int> &uprights, const floor_guards &guards, const ON_Plane &join, const csg_recipe_node &upper,
    double radius, double deviation, struct bu_vls *msgs)
{
    const auto reject = [&](const char *reason, int face = -1) -> floor_node {
	if (msgs)
	    bu_vls_printf(msgs, "Rounded end approximation rejected: %s (face %d)\n", reason, face);
	return nullptr;
    };
    const auto &part = topology.part;
    const ON_3dVector up = -join.Normal();
    ON_Plane bottom;
    int cap = -1;
    std::set<int> rails, blends;
    for (int face : whole) {
	switch (topology.types[face]) {
	    case SURFACE_GENERAL: blends.insert(face); break;
	    case SURFACE_CYLINDER: rails.insert(face); break;
	    case SURFACE_PLANE:
		if (cap >= 0 || !part.m_F[face].IsPlanar(&bottom, floor_recipe_tol) || !band_parallel(bottom.Normal(), up))
		    return reject("bottom cap", face);
		cap = face;
		break;
	    default: return reject("unsupported lower face", face);
	}
    }
    if (cap < 0 || rails.size() != walls.size() || blends.size() != uprights.size() || topology.links[cap] != rails)
	return reject("rail and blend topology");
    const ON_Plane floor(bottom.Origin(), -up);
    if (floor.DistanceTo(join.Origin()) >= -floor_recipe_tol)
	return reject("lower slab thickness");
    const auto inside = part.BoundingBox().Center();
    const std::vector<ON_Plane> limits{ON_Plane(join.Origin() + axial_slab_overlap * up, up), floor};
    std::vector<ON_Plane> inset;
    for (const auto &[face, wall] : walls)
	inset.emplace_back(wall.Origin() - radius * wall.Normal(), wall.Normal());
    auto core_bounds = inset;
    core_bounds.insert(core_bounds.end(), limits.begin(), limits.end());
    auto lower = std::make_unique<csg_recipe_node>();
    auto additions = std::make_unique<csg_recipe_node>();
    auto cuts = std::make_unique<csg_recipe_node>();
    if (!floor_add(*additions, guards.bounded(std::move(core_bounds))))
	return reject("lower inset core");
    std::map<int, int> rail_walls;
    size_t side = 0;
    for (const auto &[face, wall] : walls) {
	int rail_face = -1;
	for (int neighbor : topology.links[face]) {
	    if (!rails.count(neighbor))
		continue;
	    if (rail_face >= 0)
		return reject("more than one rail per wall", face);
	    rail_face = neighbor;
	}
	ON_Cylinder rail;
	if (rail_face < 0 || !rail_walls.emplace(rail_face, face).second ||
	    !part.m_F[rail_face].IsCylinder(&rail, floor_recipe_tol) || !band_parallel(ON_CrossProduct(rail.Axis(), up),
		wall.Normal() - (wall.Normal() * up) * up) ||
	    !NEAR_EQUAL(wall.DistanceTo(rail.Center()), rail.circle.Radius(), floor_recipe_tol) ||
	    !floor_cylinder_tangent(rail, floor))
	    return reject("rail tangency", face);
	auto bounds = limits;
	if (!offset_face_footprint(bounds, inset, side++) || !floor_add(*additions, guards.bounded(std::move(bounds))) ||
	    !floor_add(*cuts, rounded_end_rail_cut(guards, limits, wall, rail, inside, up)))
	    return reject("bounded rail", rail_face);
    }

    std::set<int> matched_uprights;
    rail_profiles profiles;
    for (int blend : blends) {
	int neck_face = -1;
	std::vector<int> pair;
	for (int mate : topology.links[blend]) {
	    if (rails.count(mate))
		pair.push_back(mate);
	    else if (uprights.count(mate) && neck_face < 0)
		neck_face = mate;
	    else
		return reject("unexpected blend neighbor", blend);
	}
	ON_Cylinder neck;
	if (neck_face < 0 || pair.size() != 2 || !matched_uprights.insert(neck_face).second ||
	    !part.m_F[neck_face].IsCylinder(&neck, floor_recipe_tol))
	    return reject("blend neck", blend);
	std::array<const ON_BrepEdge *, 2> seams;
	std::array<ON_3dVector, 2> normals;
	for (size_t index = 0; index < pair.size(); ++index) {
	    const int wall = rail_walls.at(pair[index]);
	    if (!topology.links[neck_face].count(wall) || !(seams[index] = rounded_end_join(topology, blend, pair[index])))
		return reject("blend rail seam", blend);
	    normals[index] = walls.at(wall).Normal();
	}
	const auto *rim = rounded_end_join(topology, blend, neck_face);
	rail_meridian fit;
	if (!rim || !fit_rail_meridian(fit, *rim, seams, neck, up, deviation))
	    return reject("shared meridian fit", blend);
	const double lift = fit.axis * up;
	if (lift <= ON_SQRT_EPSILON)
	    return reject("blend axis", blend);
	fit.extent = ON_Interval((floor.DistanceTo(fit.origin) - fit.radii.front().front()) / lift,
	    (join.DistanceTo(fit.origin) + radius) / lift);
	if (fit.extent.Min() >= fit.heights.front() || fit.extent.Max() <= fit.heights.back())
	    return reject("blend cap clearance", blend);
	auto radial = normals.front() + normals.back();
	radial -= (radial * fit.axis) * fit.axis;
	if (!radial.Unitize())
	    return reject("blend radial direction", blend);
	auto bounds = limits;
	for (const auto &normal : normals) {
	    const auto boundary = ON_CrossProduct(fit.axis, normal);
	    if (fabs(boundary * radial) <= ON_SQRT_EPSILON)
		return reject("blend sector", blend);
	    bounds.push_back(floor_halfspace(fit.origin, boundary, fit.origin + radial));
	}
	auto revolve = rail_revolve(fit, radial);
	if (!revolve)
	    return reject("closed revolve profile", blend);
	profiles.emplace(revolve.get(), std::move(fit));
	auto sector = std::make_unique<csg_recipe_node>();
	if (!floor_add(*sector, std::move(revolve)) || !floor_add(*sector, guards.bounded(std::move(bounds)), CSG_BOOL_INTERSECT) ||
	    !floor_add(*additions, std::move(sector)))
	    return reject("clipped revolve", blend);
    }
    if (!floor_add(*lower, std::move(additions)) || !floor_add(*lower, std::move(cuts), CSG_BOOL_SUBTRACT) ||
	!check_rounded_end_fit(part, whole, upper, *lower, profiles, radius, deviation, msgs))
	return nullptr;
    return lower;
}

floor_node
rounded_polyhedral_end(const floor_topology &topology, int cap, double deviation, struct bu_vls *msgs)
{
    const auto &part = topology.part;
    const auto rolls = topology.mates(cap, SURFACE_CYLINDER);
    if (rolls.size() < 3 || rolls.size() != topology.links[cap].size())
	return nullptr;
    ON_Plane top;
    ON_Cylinder first;
    if (!part.m_F[cap].IsPlanar(&top, floor_recipe_tol) ||
	!part.m_F[rolls.front()].IsCylinder(&first, floor_recipe_tol))
	return nullptr;
    const auto inside = part.BoundingBox().Center();
    top = floor_halfspace(top.Origin(), top.Normal(), inside);
    const auto &up = top.Normal();
    const double radius = first.circle.Radius();
    std::map<int, int> roll_walls;
    std::map<int, ON_Plane> walls;
    std::map<int, ON_3dPoint> vertices;
    std::vector<std::pair<ON_3dPoint, ON_3dPoint>> edges;
    for (int roll : rolls) {
	const auto planes = topology.mates(roll, SURFACE_PLANE);
	const auto corners = topology.mates(roll, SURFACE_SPHERE);
	ON_Cylinder cylinder;
	if (planes.size() != 2 || corners.size() != 2 || topology.links[roll].size() != planes.size() + corners.size() ||
	    !part.m_F[roll].IsCylinder(&cylinder, floor_recipe_tol) ||
	    !NEAR_EQUAL(cylinder.circle.Radius(), radius, floor_recipe_tol) || !floor_cylinder_tangent(cylinder, top))
	    return nullptr;
	const int wall = planes.front() == cap ? planes.back() : planes.front();
	ON_Plane side;
	if (!part.m_F[wall].IsPlanar(&side, floor_recipe_tol))
	    return nullptr;
	side = floor_halfspace(side.Origin(), side.Normal(), inside);
	if (!floor_cylinder_tangent(cylinder, side) || !walls.emplace(wall, side).second)
	    return nullptr;
	roll_walls.emplace(roll, wall);
	for (int corner : corners) {
	    ON_Sphere sphere;
	    if (!part.m_F[corner].IsSphere(&sphere, floor_recipe_tol) || !floor_sphere_tangent(sphere, cylinder))
		return nullptr;
	    vertices.emplace(corner, sphere.Center());
	}
	edges.emplace_back(vertices.at(corners.front()), vertices.at(corners.back()));
    }
    if (vertices.size() != rolls.size())
	return nullptr;

    std::map<int, std::pair<ON_3dPoint, ON_3dVector>> uprights;
    for (const auto &[corner, site] : vertices) {
	std::set<int> sides;
	int upright = -1;
	for (int edge : topology.links[corner]) {
	    const auto wall = roll_walls.find(edge);
	    if (wall != roll_walls.end())
		sides.insert(wall->second);
	    else if (upright >= 0)
		return nullptr;
	    else
		upright = edge;
	}
	ON_Cylinder cylinder;
	if (sides.size() != 2 || upright < 0 || !part.m_F[upright].IsCylinder(&cylinder, floor_recipe_tol) ||
	    !NEAR_EQUAL(cylinder.circle.Radius(), radius, floor_recipe_tol) ||
	    ON_CrossProduct(cylinder.Center() - site, cylinder.Axis()).Length() > floor_recipe_tol ||
	    fabs(cylinder.Axis() * up) <= ON_SQRT_EPSILON)
	    return nullptr;
	const auto planes = topology.mates(upright, SURFACE_PLANE);
	if (std::set<int>(planes.begin(), planes.end()) != sides ||
	    !uprights.emplace(upright, std::make_pair(site, cylinder.Axis())).second)
	    return nullptr;
	for (int side : sides) {
	    if (!floor_cylinder_tangent(cylinder, walls.at(side)))
		return nullptr;
	}
	for (const auto &[wall, plane] : walls) {
	    if (plane.DistanceTo(site) > -radius + floor_recipe_tol)
		return nullptr;
	}
    }

    std::set<int> whole, clipped;
    double lower_limit = -DBL_MAX;
    bool has_blends = false;
    for (int face = 0; face < part.m_F.Count(); ++face) {
	if (walls.count(face) || uprights.count(face)) {
	    clipped.insert(face);
	    continue;
	}
	if (face == cap || roll_walls.count(face) || vertices.count(face))
	    continue;
	ON_Interval range;
	if (!partition_face_range(range, part.m_F[face], top))
	    return nullptr;
	lower_limit = std::max(lower_limit, range.Max());
	has_blends |= topology.types[face] == SURFACE_GENERAL;
	whole.insert(face);
    }
    const double station = lower_limit + axial_slab_overlap;
    if (!has_blends || station >= -2.0 * radius)
	return nullptr;
    const auto split = top.Origin() + station * up;
    const ON_Plane remainder_plane(split + axial_slab_overlap * up, -up);
    for (int face : clipped) {
	if (partition_face_boundary(part.m_F[face], remainder_plane) != PARTITION_CROSSES)
	    return nullptr;
    }

    const auto guards = bounded_recipe_guards(part, top);
    const auto base = split - 2.0 * radius * up;
    std::vector<ON_Plane> inset{ON_Plane(top.Origin() - radius * up, up)};
    for (const auto &[wall, plane] : walls)
	inset.emplace_back(plane.Origin() - radius * plane.Normal(), plane.Normal());
    inset.emplace_back(base, -up);
    auto envelope = std::make_unique<csg_recipe_node>();
    if (!floor_add(*envelope, guards.bounded(inset)))
	return nullptr;
    for (size_t face = 0; face + 1 < inset.size(); ++face) {
	const auto &plane = inset[face];
	std::vector<ON_Plane> bounds{ON_Plane(plane.Origin() + radius * plane.Normal(), plane.Normal())};
	if (!offset_face_footprint(bounds, inset, face) || !floor_add(*envelope, guards.bounded(std::move(bounds))))
	    return nullptr;
    }
    for (const auto &[face, endpoint] : uprights) {
	const auto &[site, axis] = endpoint;
	edges.emplace_back(site, site + (((base - site) * up) / (axis * up)) * axis);
    }
    for (const auto &[first_end, last_end] : edges) {
	if (first_end.DistanceTo(last_end) <= floor_recipe_tol)
	    return nullptr;
	floor_add(*envelope, floor_primitive(CYLINDER, first_end, last_end - first_end, radius));
    }
    for (const auto &[face, point] : vertices)
	floor_add(*envelope, floor_primitive(SPHERE, point, ON_3dVector::ZeroVector, radius));
    auto slab = std::make_unique<csg_recipe_node>();
    if (!floor_add(*slab, std::move(envelope)) ||
	!floor_add(*slab, guards.bounded({ON_Plane(split, -up)}), CSG_BOOL_INTERSECT))
	return nullptr;
    if (deviation > 0.0) {
	std::set<int> necks;
	for (const auto &[face, endpoint] : uprights)
	    necks.insert(face);
	if (auto approximation = rounded_end_blends(topology, whole, walls, necks, guards, ON_Plane(split, -up), *slab, radius, deviation, msgs)) {
	    auto root = std::make_unique<csg_recipe_node>();
	    floor_add(*root, std::move(slab));
	    floor_add(*root, std::move(approximation));
	    return root;
	}
    }
    auto remainder = make_partition_solid(part, whole, clipped, {remainder_plane}, msgs, "rounded polyhedral end");
    if (!remainder)
	return nullptr;
    auto exact = std::make_unique<csg_recipe_node>();
    exact->params.csg_type = BREP;
    exact->brep = std::move(remainder);
    auto root = std::make_unique<csg_recipe_node>();
    floor_add(*root, std::move(slab));
    floor_add(*root, std::move(exact));
    return root;
}

struct axial_end_plan {
    csg_face_partition inner;
    ON_Plane outer;
    std::unique_ptr<ON_Brep> shortened_cap;
    floor_node analytic_end;
};

bool
axial_slab_plan(axial_end_plan &end, const ON_Brep &part, const ON_Plane &inward, double start)
{
    auto &plan = end.inner;
    if (plan.cut_faces.size() + plan.outside_faces.size() >= static_cast<size_t>(part.m_F.Count()))
	return false;
    double limit = DBL_MAX;
    for (int index = 0; index < part.m_F.Count(); ++index) {
	if (plan.cut_faces.count(index) || plan.outside_faces.count(index))
	    continue;
	ON_Interval range;
	if (!partition_face_range(range, part.m_F[index], inward))
	    return false;
	limit = std::min(limit, range.Min());
    }

    if (limit - start <= 4.0 * axial_slab_overlap)
	return false;
    const double distance = limit - std::min(BREP_PLANAR_TOL, (limit - start) / 2.0);
    plan.plane = ON_Plane(inward.Origin() + distance * inward.Normal(), inward.Normal());
    end.outer = ON_Plane(inward.Origin() + 0.5 * (start + distance) * inward.Normal(), inward.Normal());
    for (int face : plan.cut_faces) {
	if (partition_face_boundary(part.m_F[face], plan.plane) != PARTITION_CROSSES ||
	    partition_face_boundary(part.m_F[face], end.outer) != PARTITION_CROSSES)
	    return false;
    }
    return true;
}

void
axial_shorten_cap(axial_end_plan &end, const ON_Brep &part, const ON_Plane &inward, double station)
{
    double limit = station;
    for (int index : end.inner.outside_faces) {
	ON_Interval range;
	if (!partition_face_range(range, part.m_F[index], inward))
	    return;
	limit = std::max(limit, range.Max());
    }

    ON_Xform to_local;
    if (!to_local.ChangeBasis(ON_xy_plane, inward))
	return;
    for (int face : end.inner.cut_faces) {
	const auto &wall = part.m_F[face];
	const auto &loop = *wall.OuterLoop();
	for (int index = 0; index < loop.TrimCount(); ++index) {
	    const auto &trim = *loop.Trim(index);
	    const auto *edge = trim.Edge();
	    if (!edge || edge->TrimCount() != 2)
		return;
	    const auto *mate = edge->Trim(edge->Trim(0) == &trim ? 1 : 0);
	    if (!end.inner.outside_faces.count(mate->Face()->m_face_index))
		continue;
	    ON_BoundingBox uv, hull;
	    if (!partition_trim_uv_hull(uv, trim) || !partition_support_hull(hull, *wall.SurfaceOf(), uv, to_local))
		return;
	    limit = std::max(limit, hull.Max().z);
	}
    }

    double nearest = limit + 2.0 * axial_slab_overlap;
    double farthest = inward.DistanceTo(end.outer.Origin());
    if (nearest >= farthest)
	return;
    double distance = nearest;
    while (true) {
	const ON_Plane outer(inward.Origin() + distance * inward.Normal(), inward.Normal());
	auto cap = make_partition_solid(part, end.inner.outside_faces, end.inner.cut_faces,
	    {ON_Plane(outer.Origin(), -outer.Normal())}, nullptr, "axial cap");
	if (cap) {
	    end.outer = outer;
	    end.shortened_cap = std::move(cap);
	    farthest = distance;
	} else {
	    nearest = distance;
	}
	if (farthest - nearest <= BREP_PLANAR_TOL)
	    return;
	distance = ON_Interval(nearest, farthest).Mid();
	if (distance <= nearest || distance >= farthest)
	    return;
    }
}

floor_node
axial_slab_stock(const axial_end_plan &end, const ON_3dPoint &center, double radius)
{
    const auto &axis = end.outer.Normal();
    const auto base = end.outer.ClosestPointTo(center) - axial_slab_overlap * axis;
    const double height = end.outer.DistanceTo(end.inner.plane.Origin()) + 2.0 * axial_slab_overlap;
    return floor_primitive(CYLINDER, base, height * axis, radius);
}

bool
axial_cylinder(const ON_Cylinder &cylinder, const ON_3dPoint &center, const ON_3dVector &axis, double radius)
{
    return band_parallel(cylinder.Axis(), axis) && NEAR_EQUAL(cylinder.circle.Radius(), radius, floor_recipe_tol) &&
	ON_CrossProduct(cylinder.Center() - center, axis).Length() <= floor_recipe_tol;
}

floor_node
axial_clipped_disk(const floor_topology &topology, int cap, const ON_Plane &inward, axial_end_plan &end)
{
    const auto cylinders = topology.mates(cap, SURFACE_CYLINDER);
    const auto sides = topology.mates(cap, SURFACE_PLANE);
    if (cylinders.size() != 2 || sides.size() != 2 || topology.links[cap].size() != 4)
	return nullptr;
    const auto &part = topology.part;
    const auto &axis = inward.Normal();
    ON_Cylinder first;
    if (!part.m_F[cylinders.front()].IsCylinder(&first, floor_recipe_tol))
	return nullptr;
    const auto center = inward.ClosestPointTo(first.Center());
    const double radius = first.circle.Radius();
    std::array<ON_Plane, 2> walls;
    for (size_t index = 0; index < walls.size(); ++index) {
	const int face = sides[index];
	if (!part.m_F[face].IsPlanar(&walls[index], floor_recipe_tol) ||
	    !NEAR_ZERO(walls[index].Normal() * axis, ON_SQRT_EPSILON) ||
	    !topology.links[face].count(cylinders.front()) || !topology.links[face].count(cylinders.back()))
	    return nullptr;
	walls[index] = floor_halfspace(walls[index].Origin(), walls[index].Normal(), center);
	const double distance = -walls[index].DistanceTo(center);
	if (distance <= floor_recipe_tol || distance >= radius - floor_recipe_tol)
	    return nullptr;
    }
    if (!band_parallel(walls.front().Normal(), walls.back().Normal()) || walls.front().Normal() * walls.back().Normal() >= 0.0)
	return nullptr;
    const auto sideways = ON_CrossProduct(axis, walls.front().Normal());
    std::array<double, 2> direction;
    for (size_t index = 0; index < cylinders.size(); ++index) {
	const int face = cylinders[index];
	ON_Cylinder cylinder;
	ON_Arc arc;
	if (!part.m_F[face].IsCylinder(&cylinder, floor_recipe_tol) || !axial_cylinder(cylinder, center, axis, radius) ||
	    !topology.rim(arc, cap, face) || !band_parallel(arc.plane.Normal(), axis) ||
	    !NEAR_EQUAL(arc.Radius(), radius, floor_recipe_tol) || arc.Center().DistanceTo(center) > floor_recipe_tol ||
	    arc.AngleRadians() >= ON_PI)
	    return nullptr;
	for (const auto &wall : walls) {
	    if (wall.DistanceTo(arc.MidPoint()) >= -floor_recipe_tol ||
		std::min(fabs(wall.DistanceTo(arc.StartPoint())), fabs(wall.DistanceTo(arc.EndPoint()))) > floor_recipe_tol)
		return nullptr;
	}
	direction[index] = (arc.MidPoint() - center) * sideways;
    }
    if (direction.front() * direction.back() >= 0.0)
	return nullptr;
    end.inner.outside_faces = {cap};
    end.inner.cut_faces.insert(cylinders.begin(), cylinders.end());
    end.inner.cut_faces.insert(sides.begin(), sides.end());
    if (!axial_slab_plan(end, part, inward, 0.0))
	return nullptr;
    const auto guards = bounded_recipe_guards(part, ON_Plane(center, walls.front().Normal(), sideways));
    auto stock = std::make_unique<csg_recipe_node>();
    if (!floor_add(*stock, axial_slab_stock(end, center, radius)) ||
	!floor_add(*stock, guards.bounded({walls.front(), walls.back()}), CSG_BOOL_INTERSECT))
	return nullptr;
    auto complete = std::make_unique<csg_recipe_node>();
    const double height = inward.DistanceTo(end.inner.plane.Origin()) + axial_slab_overlap;
    if (floor_add(*complete, floor_primitive(CYLINDER, center, height * axis, radius)) &&
	floor_add(*complete, guards.bounded({walls.front(), walls.back()}), CSG_BOOL_INTERSECT))
	end.analytic_end = std::move(complete);
    return stock;
}

bool
axial_half_rim(const floor_topology &topology, int first, int last, const ON_3dPoint &center,
    const ON_3dVector &axis, double radius, ON_Arc &arc)
{
    return topology.rim(arc, first, last) && band_parallel(arc.plane.Normal(), axis) &&
	arc.Center().DistanceTo(center) <= floor_recipe_tol && NEAR_EQUAL(arc.Radius(), radius, floor_recipe_tol) &&
	NEAR_EQUAL(arc.AngleRadians(), ON_PI, ON_SQRT_EPSILON);
}

floor_node
axial_tapered_disk(const floor_topology &topology, int cap, const ON_Plane &inward, axial_end_plan &end)
{
    const auto cones = topology.mates(cap, SURFACE_CONE);
    if (cones.size() != 2 || topology.links[cap].size() != 2)
	return nullptr;
    const auto &part = topology.part;
    const auto &axis = inward.Normal();
    ON_Cone first;
    if (!part.m_F[cones.front()].IsCone(&first, floor_recipe_tol) || !band_parallel(first.Axis(), axis) ||
	first.Axis() * axis <= 0.0)
	return nullptr;
    const auto &apex = first.ApexPoint();
    const auto center = inward.ClosestPointTo(apex);
    const double slope = std::tan(first.AngleInRadians());
    const double nose_radius = -inward.DistanceTo(apex) * slope;
    if (!std::isfinite(slope) || slope <= ON_SQRT_EPSILON || nose_radius <= floor_recipe_tol)
	return nullptr;

    std::array<ON_Arc, 2> cap_rims, seam_rims;
    double full_radius = 0.0;
    double station = 0.0;
    for (size_t index = 0; index < cones.size(); ++index) {
	const int face = cones[index];
	const auto cylinders = topology.mates(face, SURFACE_CYLINDER);
	ON_Cone cone;
	ON_Cylinder cylinder;
	if (cylinders.size() != 1 || !part.m_F[face].IsCone(&cone, floor_recipe_tol) ||
	    !part.m_F[cylinders.front()].IsCylinder(&cylinder, floor_recipe_tol) || cone.Axis() * axis <= 0.0 ||
	    !band_parallel(cone.Axis(), axis) || cone.ApexPoint().DistanceTo(apex) > floor_recipe_tol ||
	    !NEAR_EQUAL(std::tan(cone.AngleInRadians()), slope, ON_SQRT_EPSILON))
	    return nullptr;
	if (!index) {
	    full_radius = cylinder.circle.Radius();
	    station = (full_radius - nose_radius) / slope;
	    if (station <= floor_recipe_tol)
		return nullptr;
	}
	if (!axial_cylinder(cylinder, center, axis, full_radius) ||
	    !axial_half_rim(topology, cap, face, center, axis, nose_radius, cap_rims[index]) ||
	    !axial_half_rim(topology, face, cylinders.front(), center + station * axis, axis, full_radius, seam_rims[index]) ||
	    topology.links[face] != std::set<int>{cap, cones[1 - index], cylinders.front()})
	    return nullptr;
	end.inner.cut_faces.insert(cylinders.front());
    }
    const auto full_circle = [&](const std::array<ON_Arc, 2> &rims) {
	return ((rims.front().MidPoint() - rims.front().Center()) +
	    (rims.back().MidPoint() - rims.back().Center())).Length() <= floor_recipe_tol;
    };
    if (end.inner.cut_faces.size() != cones.size() || !full_circle(cap_rims) || !full_circle(seam_rims))
	return nullptr;
    end.inner.outside_faces = {cap, cones.front(), cones.back()};
    if (!axial_slab_plan(end, part, inward, station))
	return nullptr;
    const double end_station = inward.DistanceTo(end.inner.plane.Origin()) + axial_slab_overlap;
    auto complete = std::make_unique<csg_recipe_node>();
    auto taper = floor_primitive(CONE, center, axis, nose_radius, full_radius);
    taper->params.height = station;
    floor_add(*complete, std::move(taper));
    floor_add(*complete, floor_primitive(CYLINDER, center + station * axis, (end_station - station) * axis, full_radius));
    end.analytic_end = std::move(complete);
    axial_shorten_cap(end, part, inward, station);
    return axial_slab_stock(end, center, full_radius);
}

bool
append_axial_cap(ON_Brep &remainder, const ON_Brep &part, const axial_end_plan &plan, struct bu_vls *msgs)
{
    if (plan.shortened_cap) {
	remainder.Append(*plan.shortened_cap);
	return true;
    }
    ON_Plane outer = plan.outer;
    outer.Flip();
    auto cap = make_partition_solid(part, plan.inner.outside_faces, plan.inner.cut_faces, {outer}, msgs, "axial cap");
    if (!cap)
	return false;
    remainder.Append(*cap);
    return true;
}
}

bool
brep_csg::band_recipe_contains(const csg_recipe_node &node, const ON_3dPoint &point)
{
    return rounded_end_contains(node, {}, point);
}

static floor_node crossed_rail_middle(const ON_Brep &part, const ON_Plane &low, const ON_Plane &high,
    double deviation, struct bu_vls *msgs);

static bool
try_end_partition(struct bu_vls *msgs, struct subbrep_island_data &island, end_partition_recipe recipe, double deviation = 0.0)
{
    if (island.island_loops_cnt != island.island_faces_cnt)
	return false;
    std::unique_ptr<ON_Brep> part(subbrep_make_brep_from_loops(island.brep,
	island.island_loops, island.island_loops_cnt, island.fil, island.fil_cnt));
    if (!part || part->m_F.Count() != island.island_faces_cnt || !part->IsValid() || !part->IsSolid())
	return false;
    const floor_topology topology(*part);
    if (std::find(topology.types.begin(), topology.types.end(), SURFACE_GENERAL) == topology.types.end())
	return false;
    const auto inside = part->BoundingBox().Center();
    std::array<axial_end_plan, 2> plans;
    std::array<floor_node, 2> ends;
    std::set<int> faces;
    for (int face = 0; face < part->m_F.Count(); ++face) {
	faces.insert(face);
	ON_Plane plane;
	if (topology.types[face] != SURFACE_PLANE || !part->m_F[face].IsPlanar(&plane, floor_recipe_tol))
	    continue;
	if (recipe == end_partition_recipe::rounded_polyhedron) {
	    auto rounded = rounded_polyhedral_end(topology, face, deviation, msgs);
	    if (rounded) {
		const bool has_remainder = static_cast<bool>(rounded->children.back()->brep);
		replace_nested_nucleus(island, std::move(rounded), CSG_BOOL_UNION);
		if (msgs)
		    bu_vls_printf(msgs, "Partitioned island %s into an exact rounded polyhedral end and %s\n",
			bu_vls_addr(island.key), has_remainder ? "BRep remainder" : "approximate lower slab");
		return true;
	    }
	    continue;
	}
	const auto inward = floor_halfspace(plane.Origin(), plane.Normal(), inside);
	const ON_Plane frame(inward.Origin(), -inward.Normal());
	for (size_t type = 0; type < ends.size(); ++type) {
	    axial_end_plan plan;
	    auto stock = type == 0 ? axial_clipped_disk(topology, face, frame, plan) : axial_tapered_disk(topology, face, frame, plan);
	    if (!stock)
		continue;
	    if (ends[type])
		return false;
	    ends[type] = std::move(stock);
	    plans[type] = std::move(plan);
	}
    }
    if (!ends.front() || !ends.back())
	return false;
    const auto &low = plans.front().inner.plane;
    const auto &high = plans.back().inner.plane;
    if (low.Normal().IsParallelTo(high.Normal(), ON_SQRT_EPSILON) != -1 ||
	low.DistanceTo(high.Origin()) <= 2.0 * axial_slab_overlap)
	return false;
    std::unique_ptr<ON_Brep> remainder;
    std::vector<std::unique_ptr<ON_Brep>> caps;
    if (!csg_partition_outer_faces(remainder, caps, *part, faces, {plans.front().inner, plans.back().inner}, msgs))
	return false;
    if (deviation > 0.0 && plans.front().analytic_end && plans.back().analytic_end) {
	if (auto middle = crossed_rail_middle(*remainder, low, high, deviation, msgs)) {
	    auto root = std::make_unique<csg_recipe_node>();
	    for (auto &plan : plans)
		floor_add(*root, std::move(plan.analytic_end));
	    floor_add(*root, std::move(middle));
	    replace_nested_nucleus(island, std::move(root), CSG_BOOL_UNION);
	    return true;
	}
    }
    for (const auto &plan : plans) {
	if (!append_axial_cap(*remainder, *part, plan, msgs))
	    return false;
    }
    if (!remainder->IsValid() || !remainder->IsSolid())
	return false;
    auto root = std::make_unique<csg_recipe_node>();
    for (auto &end : ends)
	floor_add(*root, std::move(end));
    auto exact = std::make_unique<csg_recipe_node>();
    exact->params.csg_type = BREP;
    exact->brep = std::move(remainder);
    floor_add(*root, std::move(exact));
    replace_nested_nucleus(island, std::move(root), CSG_BOOL_UNION);
    if (msgs)
	bu_vls_printf(msgs, "Partitioned island %s into two analytic axial slabs with exact BRep caps and middle%s\n",
	    bu_vls_addr(island.key), plans.back().shortened_cap ? " (shortened tapered cap)" : "");
    return true;
}

static bool
bore_rim(ON_3dPoint &center, const floor_topology &topology, int cylinder, int neighbor, const ON_Cylinder &support)
{
    const auto join = topology.edges.find(std::minmax(cylinder, neighbor));
    if (join == topology.edges.end())
	return false;
    double sweep = 0.0;
    for (int index : join->second) {
	ON_Arc arc;
	if (!partition_edge_arc(arc, topology.part.m_E[index]) || !band_parallel(arc.plane.Normal(), support.Axis()) ||
	    !NEAR_EQUAL(arc.Radius(), support.circle.Radius(), floor_recipe_tol) ||
	    ON_CrossProduct(arc.Center() - support.Center(), support.Axis()).Length() > floor_recipe_tol)
	    return false;
	if (index == join->second.front())
	    center = arc.Center();
	else if (center.DistanceTo(arc.Center()) > floor_recipe_tol)
	    return false;
	sweep += arc.AngleRadians();
    }
    return NEAR_EQUAL(sweep * support.circle.Radius(), 2.0 * ON_PI * support.circle.Radius(), floor_recipe_tol);
}

static bool
check_bore_boundary(const csg_recipe_node &root, const ON_Brep &part, int shaft = -1)
{
    const rail_profiles profiles;
    constexpr int witness_grid = 20;
    for (int index = 0; index < part.m_F.Count(); ++index) {
	if (shaft >= 0 && index != shaft)
	    continue;
	const auto &face = part.m_F[index];
	std::vector<trimmed_face_sample> samples;
	if (!sample_trimmed_face(samples, face, witness_grid))
	    return false;
	bool checked = false;
	for (const auto &sample : samples) {
	    if (sample.on_trim)
		continue;
	    const auto offset = floor_recipe_tol * (face.m_bRev ? -sample.normal : sample.normal);
	    if (!rounded_end_contains(root, profiles, sample.position - offset) ||
		rounded_end_contains(root, profiles, sample.position + offset))
		return false;
	    checked = true;
	}
	if (!checked)
	    return false;
    }
    return true;
}

static floor_node
joined_bore_recipe(const floor_topology &topology, int tip, int trunk)
{
    const auto &part = topology.part;
    const auto mouths = topology.mates(trunk, SURFACE_PLANE);
    const auto branches = topology.mates(trunk, SURFACE_CYLINDER);
    if (mouths.size() != 1 || branches.empty() || topology.links[tip].size() != 1 ||
	topology.links[trunk].size() != branches.size() + 2 || topology.links[mouths.front()].size() != 1)
	return nullptr;

    ON_Cone cone;
    ON_Cylinder bore;
    ON_3dPoint base, mouth;
    if (!part.m_F[tip].IsCone(&cone, floor_recipe_tol) || !part.m_F[trunk].IsCylinder(&bore, floor_recipe_tol) ||
	!bore_rim(base, topology, trunk, tip, bore) || !bore_rim(mouth, topology, trunk, mouths.front(), bore))
	return nullptr;
    const auto span = mouth - base;
    const auto axis = span.UnitVector();
    const auto tip_span = base - cone.ApexPoint();
    const double radius = bore.circle.Radius();
    const double slope = fabs(std::tan(cone.AngleInRadians()));
    if (span.Length() <= floor_recipe_tol || tip_span * axis <= floor_recipe_tol ||
	!band_parallel(cone.Axis(), axis) || ON_CrossProduct(tip_span, axis).Length() > floor_recipe_tol ||
	!NEAR_EQUAL(tip_span.Length() * slope, radius, floor_recipe_tol))
	return nullptr;

    auto root = std::make_unique<csg_recipe_node>();
    floor_add(*root, floor_primitive(CYLINDER, base, span, radius));
    auto drill_tip = floor_primitive(CONE, base, -axis, radius);
    drill_tip->params.height = tip_span.Length();
    floor_add(*root, std::move(drill_tip));
    std::set<int> faces{tip, trunk, mouths.front()};
    std::vector<ON_Interval> stations;
    for (int branch : branches) {
	const auto caps = topology.mates(branch, SURFACE_PLANE);
	ON_Cylinder side;
	ON_3dPoint end;
	if (topology.links[branch].size() != 2 || caps.size() != 1 || topology.links[caps.front()].size() != 1 ||
	    !part.m_F[branch].IsCylinder(&side, floor_recipe_tol) || !bore_rim(end, topology, branch, caps.front(), side) ||
	    !NEAR_ZERO(side.Axis() * axis, ON_SQRT_EPSILON) || !faces.insert(caps.front()).second)
	    return nullptr;
	faces.insert(branch);
	const double station = (end - base) * axis;
	const auto start = base + station * axis;
	const auto height = end - start;
	const double width = side.circle.Radius();
	const ON_Interval occupied(station - width, station + width);
	if (width >= radius - floor_recipe_tol || occupied.Min() <= floor_recipe_tol || occupied.Max() >= span.Length() - floor_recipe_tol ||
	    height.Length() <= radius || ON_CrossProduct(height, side.Axis()).Length() > floor_recipe_tol ||
	    std::any_of(stations.begin(), stations.end(), [&](const ON_Interval &prior) {
		return prior.Min() <= occupied.Max() && occupied.Min() <= prior.Max();
	    }))
	    return nullptr;
	stations.push_back(occupied);
	floor_add(*root, floor_primitive(CYLINDER, start, height, width));
    }
    if (faces.size() != static_cast<size_t>(part.m_F.Count()))
	return nullptr;

    return check_bore_boundary(*root, part) ? std::move(root) : nullptr;
}

static bool
try_joined_bore_cutter(struct bu_vls *msgs, struct subbrep_island_data &island)
{
    constexpr int minimum_loops = 5;
    if (island.island_loops_cnt < minimum_loops)
	return false;
    std::unique_ptr<ON_Brep> cutter(subbrep_make_brep_from_loops(island.brep,
	island.island_loops, island.island_loops_cnt, island.fil, island.fil_cnt));
    if (!cutter || cutter->m_F.Count() != island.island_loops_cnt || !cutter->IsValid() || !cutter->IsSolid())
	return false;
    cutter->Flip();
    const floor_topology topology(*cutter);
    const auto tip = std::find(topology.types.begin(), topology.types.end(), SURFACE_CONE);
    if (tip == topology.types.end() || std::find(std::next(tip), topology.types.end(), SURFACE_CONE) != topology.types.end())
	return false;
    const int tip_index = static_cast<int>(std::distance(topology.types.begin(), tip));
    const auto trunks = topology.mates(tip_index, SURFACE_CYLINDER);
    if (trunks.size() != 1)
	return false;
    auto root = joined_bore_recipe(topology, tip_index, trunks.front());
    if (!root)
	return false;
    replace_nested_nucleus(island, std::move(root), CSG_BOOL_SUBTRACT);
    if (msgs)
	bu_vls_printf(msgs, "Recognized intersecting bore cutter\n");
    return true;
}

static bool
try_saddle_bore_cutter(struct bu_vls *msgs, struct subbrep_island_data &island)
{
    constexpr int saddle_faces = 3;
    if (island.island_loops_cnt != saddle_faces || island.fil_cnt != 2)
	return false;
    std::unique_ptr<ON_Brep> cutter(subbrep_make_brep_from_loops(island.brep,
	island.island_loops, island.island_loops_cnt, island.fil, island.fil_cnt));
    if (!cutter || cutter->m_F.Count() != saddle_faces || !cutter->IsValid() || !cutter->IsSolid())
	return false;
    cutter->Flip();
    const floor_topology topology(*cutter);
    const auto plane = std::find(topology.types.begin(), topology.types.end(), SURFACE_PLANE);
    if (plane == topology.types.end())
	return false;
    const int rim = static_cast<int>(std::distance(topology.types.begin(), plane));
    const auto bores = topology.mates(rim, SURFACE_CYLINDER);
    if (bores.size() != 1 || topology.links[rim].size() != 1)
	return false;
    const int bore = bores.front();
    const auto caps = topology.mates(bore, SURFACE_CYLINDER);
    if (caps.size() != 1 || topology.links[bore].size() != 2 || topology.links[caps.front()].size() != 1)
	return false;
    const auto &cap = cutter->m_F[caps.front()];
    ON_Cylinder shaft, saddle;
    ON_3dPoint start;
    if (cap.LoopCount() != 1 || !cap.IsCylinder(&saddle, floor_recipe_tol) ||
	!cutter->m_F[bore].IsCylinder(&shaft, floor_recipe_tol) || !bore_rim(start, topology, bore, rim, shaft) ||
	!NEAR_ZERO(shaft.Axis() * saddle.Axis(), ON_SQRT_EPSILON))
	return false;
    const auto height = ((saddle.Center() - start) * shaft.Axis()) * shaft.Axis();
    const auto center = start + height;
    const double radius = shaft.circle.Radius(), saddle_radius = saddle.circle.Radius();
    if (height.Length() <= saddle_radius + floor_recipe_tol || radius >= saddle_radius - floor_recipe_tol ||
	ON_CrossProduct(saddle.Center() - center, saddle.Axis()).Length() > floor_recipe_tol)
	return false;
    const auto axis = height.UnitVector();
    ON_Interval cut_range;
    if (!partition_face_range(cut_range, cap, ON_Plane(start, axis)) ||
	cut_range.Min() <= floor_recipe_tol || cut_range.Max() >= height.Length() - floor_recipe_tol)
	return false;

    const auto *loop = cap.OuterLoop();
    constexpr int seam_grid = 32;
    for (int index = 0; index < loop->TrimCount(); ++index) {
	const auto *edge = loop->Trim(index)->Edge();
	if (!edge || edge->TrimCount() != 2)
	    return false;
	for (int sample = 0; sample <= seam_grid; ++sample) {
	    const auto point = edge->PointAt(edge->Domain().ParameterAt(static_cast<double>(sample) / seam_grid));
	    if (!NEAR_EQUAL(ON_CrossProduct(point - start, axis).Length(), radius, floor_recipe_tol) ||
		!NEAR_EQUAL(ON_CrossProduct(point - center, saddle.Axis()).Length(), saddle_radius, floor_recipe_tol))
		return false;
	}
    }
    auto root = std::make_unique<csg_recipe_node>();
    const double reach = radius + floor_recipe_tol;
    floor_add(*root, floor_primitive(CYLINDER, start, height, radius));
    floor_add(*root, floor_primitive(CYLINDER, center - reach * saddle.Axis(), (2.0 * reach) * saddle.Axis(), saddle_radius),
	CSG_BOOL_SUBTRACT);
    if (!check_bore_boundary(*root, *cutter, bore))
	return false;
    replace_nested_nucleus(island, std::move(root), CSG_BOOL_SUBTRACT);
    if (msgs)
	bu_vls_printf(msgs, "Recognized saddle-ended bore cutter\n");
    return true;
}

static bool
try_cutter_cap_recipe(struct bu_vls *msgs, struct subbrep_island_data &island, double deviation)
{
    std::unique_ptr<ON_Brep> cutter(subbrep_make_brep_from_loops(island.brep,
	island.island_loops, island.island_loops_cnt, island.fil, island.fil_cnt));
    if (!cutter || !cutter->IsValid() || !cutter->IsSolid())
	return false;
    cutter->Flip();
    std::set<int> faces;
    for (int index = 0; index < cutter->m_F.Count(); ++index) {
	if (cutter->m_F[index].LoopCount() != 1 || !cutter->m_F[index].OuterLoop())
	    return false;
	faces.insert(index);
    }
    for (int index : faces) {
	struct csg_face_partition plan;
	if (!cap_ring_plan(plan, *cutter, faces, index))
	    continue;
	std::unique_ptr<ON_Brep> remainder;
	std::vector<std::unique_ptr<ON_Brep>> caps;
	if (!csg_partition_outer_faces(remainder, caps, *cutter, faces, {plan}, msgs))
	    continue;
	std::unique_ptr<ON_Brep> middle;
	std::vector<std::unique_ptr<ON_Brep>> ends;
	bool installed = false;
	if (partition_middle_slab(middle, ends, *remainder, plan.plane, msgs)) {
	    caps.push_back(std::move(middle));
	    const bool first_analytic = partition_has_analytic_supports(*ends.front());
	    const bool last_analytic = partition_has_analytic_supports(*ends.back());
	    if (first_analytic != last_analytic) {
		auto &candidate = first_analytic ? ends.front() : ends.back();
		auto &residual = first_analytic ? ends.back() : ends.front();
		installed = install_partition_recipe(island, caps, residual, CSG_BOOL_SUBTRACT, &candidate, msgs, deviation);
	    } else {
		ends.front()->Append(*ends.back());
		installed = install_partition_recipe(island, caps, ends.front(), CSG_BOOL_SUBTRACT);
	    }
	    if (!installed)
		caps.pop_back();
	}
	if (!installed && !install_partition_recipe(island, caps, remainder, CSG_BOOL_SUBTRACT))
	    continue;
	if (msgs)
	    bu_vls_printf(msgs, "Partitioned cutter %s into %zu analytic slabs with %s\n",
		bu_vls_addr(island.key), caps.size(), island.local_brep ? "an exact BRep remainder" : "a localized blend band");
	return true;
    }
    return false;
}


static bool
recipe_has_brep(const csg_recipe_node &node)
{
    return node.params.csg_type == BREP || std::any_of(node.children.begin(), node.children.end(),
	[](const auto &child) { return recipe_has_brep(*child); });
}

static void
audit_island(csg_audit_json &report, const struct subbrep_island_data &island,
    csg_audit_json &&attempts, const char *diagnostics, bool rejected = false)
{
	const bool fallback = island.island_type == BREP;
	const auto *recipe = island.nucleus ? island.nucleus->recipe : nullptr;
	const bool hybrid = !fallback && (island_has_brep_shoal(island) || (recipe && recipe_has_brep(*recipe)));
	report["islands"].push_back({{"source_faces", audit_indices(island.island_faces, island.island_faces_cnt)},
	{"source_loops", audit_indices(island.island_loops, island.island_loops_cnt)},
	{"result", rejected ? "rejected" : (fallback ? "brep" : (hybrid ? "hybrid" : "csg"))},
	{"boolean_role", rejected ? nullptr : csg_audit_json(island_is_union(&island) ? "union" : "subtraction")},
	{"attempts", std::move(attempts)}, {"diagnostics", diagnostics}});
}

static csg_audit_json
audit_torus_fit(const torus_face_fit &fit, double max_deviation_mm)
{
    return {{"center_mm", audit_xyz(fit.center)}, {"axis", audit_xyz(fit.axis)},
	{"ring_radius_mm", fit.ring_radius}, {"tube_radius_mm", fit.tube_radius},
	{"spindle", fit.tube_radius > fit.ring_radius}, {"sample_count", fit.sample_count},
	{"sampled_rms_mm", fit.rms}, {"sampled_max_mm", fit.peak},
	{"sampled_within_limit", fit.peak <= max_deviation_mm}};
}

struct torus_corner_window {
    ON_Plane frame;
    ON_BoundingBox bounds;
    std::set<int> mates;
};

static bool
torus_corner_roll_window(torus_corner_window &window, const ON_Brep &brep, int wall_index, int roll_index,
    const torus_seam_fit &seam, const ON_3dPoint &cap_point)
{
    const auto &roll = brep.m_F[roll_index];
    const auto *loop = roll.OuterLoop();
    if (roll.LoopCount() != 1 || !loop || loop->TrimCount() != 4)
	return false;
    int cap_index = -1;
    int cylinder_count = 0;
    for (int index = 0; index < loop->TrimCount(); ++index) {
	const auto *trim = loop->Trim(index);
	const auto *edge = trim->Edge();
	if (!edge || edge->TrimCount() != 2)
	    return false;
	const auto *mate = edge->Trim(edge->Trim(0) == trim ? 1 : 0)->Face();
	if (!mate || mate == &roll)
	    return false;
	if (mate->m_face_index == wall_index)
	    continue;
	if (edge->m_edge_index == seam.edges[0] || edge->m_edge_index == seam.edges[1]) {
	    ON_Arc arc;
	    if (!partition_edge_arc(arc, *edge))
		return false;
	    const auto radial = (arc.Center() - seam.fit.center).UnitVector();
	    const bool first = radial * window.frame.xaxis > 1.0 - ON_SQRT_EPSILON &&
		fabs(arc.plane.Normal() * window.frame.xaxis) <= ON_SQRT_EPSILON;
	    const bool second = radial * window.frame.yaxis > 1.0 - ON_SQRT_EPSILON &&
		fabs(arc.plane.Normal() * window.frame.yaxis) <= ON_SQRT_EPSILON;
	    if (!first && !second)
		return false;
	    ++cylinder_count;
	} else {
	    ON_Plane cap;
	    if (cap_index >= 0 || !mate->IsPlanar(&cap, floor_recipe_tol) ||
		!band_parallel(cap.Normal(), window.frame.zaxis) ||
		fabs(cap.DistanceTo(cap_point)) > floor_recipe_tol)
		return false;
	    cap_index = mate->m_face_index;
	}
	window.mates.insert(mate->m_face_index);
    }
    return cylinder_count == 2 && cap_index >= 0;
}

static bool
make_torus_corner_window(torus_corner_window &window, const ON_Brep &brep, int wall_index,
    const std::vector<int> &rolls, const std::set<int> &planes, const std::vector<torus_seam_fit> &seamed,
    const torus_corner_fit &corner)
{
    const auto axis = corner.cone_height.UnitVector();
    const auto top_center = corner.cone_base + corner.cone_height;
    std::array<ON_3dVector, 2> radial;
    size_t side = 0;
    for (int index : planes) {
	ON_Plane plane;
	if (!brep.m_F[index].IsPlanar(&plane, floor_recipe_tol))
	    return false;
	const auto normal = plane.Normal();
	const auto projection = normal - (normal * axis) * axis;
	if (projection.Length() <= ON_SQRT_EPSILON)
	    return false;
	const auto direction = projection.UnitVector();
	bool tangent = false;
	for (double sign : {1.0, -1.0}) {
	    const auto outward = sign * direction;
	    if (fabs(plane.DistanceTo(corner.cone_base + corner.base_radius * outward)) <= floor_recipe_tol &&
		fabs(plane.DistanceTo(top_center + corner.top_radius * outward)) <= floor_recipe_tol) {
		radial[side++] = outward;
		tangent = true;
		break;
	    }
	}
	if (!tangent)
	    return false;
    }
    if (fabs(radial[0] * radial[1]) > ON_SQRT_EPSILON)
	return false;
    if (ON_CrossProduct(radial[0], radial[1]) * axis < 0.0)
	std::swap(radial[0], radial[1]);

    const auto &lower = seamed[rolls[0]];
    const auto &upper = seamed[rolls[1]];
    const auto bottom = lower.fit.center - lower.fit.tube_radius * axis;
    const auto top = upper.fit.center + upper.fit.tube_radius * axis;
    window.frame = ON_Plane(bottom, radial[0], radial[1]);
    window.mates = planes;
    window.mates.insert({wall_index, rolls[0], rolls[1]});
    if (!window.frame.IsValid() ||
	!torus_corner_roll_window(window, brep, wall_index, rolls[0], lower, bottom) ||
	!torus_corner_roll_window(window, brep, wall_index, rolls[1], upper, top))
	return false;
    const double extent = std::max(lower.fit.ring_radius + lower.fit.tube_radius, upper.fit.ring_radius);
    const double padding = std::max({lower.fit.peak, upper.fit.peak, corner.wall_peak, corner.seam_peak, brep_support_tol});
    const double width = extent + padding;
    window.bounds = ON_BoundingBox(ON_3dPoint::Origin, ON_3dPoint(width, width, (top - bottom) * axis));
    return window.bounds.IsValid();
}

static bool
torus_corner_unresolved(std::vector<int> &unresolved, const torus_corner_window &window, const ON_Brep &brep)
{
    ON_Xform to_local;
    if (!to_local.ChangeBasis(ON_xy_plane, window.frame))
	return false;
    const ON_3dVector margin(brep_support_tol, brep_support_tol, brep_support_tol);
    const ON_BoundingBox interior(window.bounds.Min() + margin, window.bounds.Max() - margin);
    if (!interior.IsValid() || interior.Volume() <= 0.0)
	return false;
    for (int index = 0; index < brep.m_F.Count(); ++index) {
	if (window.mates.count(index))
	    continue;
	const auto &face = brep.m_F[index];
	const auto *loop = face.OuterLoop();
	ON_BoundingBox hull;
	if (!loop || !partition_support_hull(hull, *face.SurfaceOf(), loop->m_pbox, to_local) || !hull.IsDisjoint(interior))
	    unresolved.push_back(index);
    }
    return true;
}

template <typename Visitor>
static void
visit_torus_corners(const ON_Brep &brep, const std::vector<surface_t> &types,
    const std::vector<torus_seam_fit> &seamed, Visitor visit)
{
    for (int index = 0; index < brep.m_F.Count(); ++index) {
	const auto &wall = brep.m_F[index];
	const auto *loop = wall.OuterLoop();
	constexpr int corner_trims = 4;
	if (types[index] != SURFACE_GENERAL || wall.LoopCount() != 1 || !loop || loop->TrimCount() != corner_trims)
	    continue;
	std::vector<const ON_BrepEdge *> joins;
	std::vector<int> rolls;
	std::set<int> planes;
	for (int trim_index = 0; trim_index < loop->TrimCount(); ++trim_index) {
	    const auto *trim = loop->Trim(trim_index);
	    const auto *edge = trim->Edge();
	    if (!edge || edge->TrimCount() != 2)
		break;
	    const auto *adjacent = edge->Trim(edge->Trim(0) == trim ? 1 : 0)->Face();
	    if (!adjacent || adjacent == &wall)
		break;
	    const int mate = adjacent->m_face_index;
	    if (types[mate] == SURFACE_PLANE) {
		planes.insert(mate);
	    } else if (seamed[mate].fit.sample_count) {
		joins.push_back(edge);
		rolls.push_back(mate);
	    }
	}
	if (rolls.size() != 2 || rolls[0] == rolls[1] || planes.size() != 2)
	    continue;
	if (seamed[rolls[0]].fit.ring_radius > seamed[rolls[1]].fit.ring_radius) {
	    std::swap(rolls[0], rolls[1]);
	    std::swap(joins[0], joins[1]);
	}
	const auto &bottom = seamed[rolls[0]].fit;
	const auto &top = seamed[rolls[1]].fit;
	torus_corner_fit fit;
	if (!fit_torus_corner(fit, wall, *joins[0], bottom, *joins[1], top))
	    continue;
	const double peak = std::max({fit.wall_peak, fit.seam_peak, bottom.peak, top.peak});
	visit(index, rolls, joins, planes, fit, peak);
    }
}

static void
audit_torus_corners(csg_audit_json &faces, const ON_Brep &brep, const std::vector<surface_t> &types,
    const std::vector<torus_seam_fit> &seamed, double max_deviation_mm)
{
    visit_torus_corners(brep, types, seamed, [&](int index, const auto &rolls, const auto &joins,
	    const auto &planes, const auto &fit, double peak) {
	faces[index]["torus_corner_fit"] = {{"roll_faces", rolls},
	    {"join_edges", {joins[0]->m_edge_index, joins[1]->m_edge_index}}, {"plane_faces", planes},
	    {"cone_base_mm", audit_xyz(fit.cone_base)}, {"cone_height_mm", audit_xyz(fit.cone_height)},
	    {"base_radius_mm", fit.base_radius}, {"top_radius_mm", fit.top_radius},
	    {"wall_sample_count", fit.sample_count}, {"wall_sampled_max_mm", fit.wall_peak},
	    {"join_sampled_max_mm", fit.seam_peak}, {"sampled_max_mm", peak},
	    {"sampled_within_limit", peak <= max_deviation_mm}};
	torus_corner_window window;
	std::vector<int> unresolved;
	if (make_torus_corner_window(window, brep, index, rolls, planes, seamed, fit) &&
	    torus_corner_unresolved(unresolved, window, brep))
	    faces[index]["torus_corner_fit"]["window"] = {{"origin_mm", audit_xyz(window.frame.Origin())},
		{"x_axis", audit_xyz(window.frame.xaxis)}, {"y_axis", audit_xyz(window.frame.yaxis)},
		{"size_mm", audit_xyz(window.bounds.Max())}, {"corner_and_mating_faces", window.mates},
		{"unresolved_face_hulls", unresolved}};
    });
}

struct drafted_roll_station {
    int upper_roll = -1;
    int lower_roll = -1;
    int upper_rail = -1;
    int lower_rail = -1;
    int wall = -1;
    int corner = -1;
    int turn = 0;
};

static bool
drafted_roll_cycle(std::vector<drafted_roll_station> &cycle, int &lower_cap, const floor_topology &topology,
    int upper_cap, const ON_3dVector &up, const std::vector<torus_seam_fit> &fits)
{
    const auto fitted = [&](int index) { return fits[index].fit.sample_count != 0; };
    const auto &rim = topology.links[upper_cap];
    const auto start = std::find_if(rim.begin(), rim.end(), fitted);
    if (start == rim.end())
	return false;
    int current = *start;
    int previous = -1;
    std::set<int> visited;
    do {
	if (!visited.insert(current).second || fitted(current) != (visited.size() % 2 != 0))
	    return false;
	if (fitted(current))
	    cycle.push_back({current});
	else if (topology.types[current] == SURFACE_CYLINDER)
	    cycle.back().upper_rail = current;
	else
	    return false;
	std::vector<int> adjacent;
	const auto &links = topology.links[current];
	std::set_intersection(links.begin(), links.end(), rim.begin(), rim.end(), std::back_inserter(adjacent));
	if (adjacent.size() != 2)
	    return false;
	const int next = adjacent.front() == previous ? adjacent.back() : adjacent.front();
	previous = current;
	current = next;
    } while (current != *start);
    if (visited != rim || cycle.size() < 3 || visited.size() != 2 * cycle.size())
	return false;

    std::set<int> lower_rolls, corners, walls;
    for (auto &station : cycle) {
	for (int index : topology.links[station.upper_roll]) {
	    if (index == upper_cap || rim.count(index))
		continue;
	    if (station.corner >= 0 || (topology.types[index] != SURFACE_GENERAL && topology.types[index] != SURFACE_CONE))
		return false;
	    station.corner = index;
	}
	for (int index : topology.links[station.upper_rail]) {
	    if (index == upper_cap || rim.count(index))
		continue;
	    if (station.wall >= 0 || topology.types[index] != SURFACE_PLANE)
		return false;
	    station.wall = index;
	}
	if (station.corner < 0 || station.wall < 0 || !corners.insert(station.corner).second || !walls.insert(station.wall).second)
	    return false;
	for (int index : topology.links[station.corner]) {
	    if (!fitted(index) || index == station.upper_roll)
		continue;
	    if (station.lower_roll >= 0 || !lower_rolls.insert(index).second)
		return false;
	    station.lower_roll = index;
	}
	if (station.lower_roll < 0)
	    return false;
	const auto &upper = fits[station.upper_roll].fit;
	const auto &lower = fits[station.lower_roll].fit;
	const auto height = upper.center - lower.center;
	if (!band_parallel(upper.axis, up) || !band_parallel(lower.axis, up) ||
	    ON_CrossProduct(height, up).Length() > floor_recipe_tol || height * up <= floor_recipe_tol ||
	    !NEAR_EQUAL(upper.tube_radius, lower.tube_radius, floor_recipe_tol) ||
	    NEAR_EQUAL(upper.ring_radius, lower.ring_radius, floor_recipe_tol))
	    return false;
	station.turn = upper.ring_radius > lower.ring_radius ? 1 : -1;
    }

    for (int candidate : topology.mates(cycle.front().lower_roll, SURFACE_PLANE)) {
	ON_Plane plane;
	const auto &fit = fits[cycle.front().lower_roll].fit;
	if (!topology.part.m_F[candidate].IsPlanar(&plane, floor_recipe_tol) || !band_parallel(plane.Normal(), up) ||
	    fabs(plane.DistanceTo(fit.center - fit.tube_radius * up)) > floor_recipe_tol ||
	    !std::includes(topology.links[candidate].begin(), topology.links[candidate].end(), lower_rolls.begin(), lower_rolls.end()))
	    continue;
	if (lower_cap >= 0)
	    return false;
	lower_cap = candidate;
    }
    if (lower_cap < 0)
	return false;

    for (size_t index = 0; index < cycle.size(); ++index) {
	auto &station = cycle[index];
	const auto &neighbor = cycle[(index + 1) % cycle.size()];
	if (!topology.links[station.corner].count(station.wall) || !topology.links[neighbor.corner].count(station.wall))
	    return false;
	for (int rail : topology.mates(station.wall, SURFACE_CYLINDER)) {
	    if (!topology.links[lower_cap].count(rail) || !topology.links[station.lower_roll].count(rail))
		continue;
	    if (station.lower_rail >= 0)
		return false;
	    station.lower_rail = rail;
	}
	if (station.lower_rail < 0)
	    return false;
    }
    return true;
}

static void
audit_drafted_roll_bands(csg_audit_json &audit, const ON_Brep &brep, const std::vector<torus_seam_fit> &fits)
{
    if (std::none_of(fits.begin(), fits.end(), [](const auto &fit) { return fit.fit.sample_count != 0; }))
	return;
    const floor_topology topology(brep);
    for (int cap = 0; cap < brep.m_F.Count(); ++cap) {
	if (topology.types[cap] != SURFACE_PLANE || brep.m_F[cap].LoopCount() != 1)
	    continue;
	ON_Plane plane;
	if (!brep.m_F[cap].IsPlanar(&plane, floor_recipe_tol))
	    continue;
	const auto up = brep.m_F[cap].m_bRev ? -plane.Normal() : plane.Normal();
	std::vector<drafted_roll_station> cycle;
	int lower = -1;
	if (!drafted_roll_cycle(cycle, lower, topology, cap, up, fits))
	    continue;
	double peak = 0.0;
	auto stations = csg_audit_json::array();
	for (const auto &station : cycle) {
	    peak = std::max({peak, fits[station.upper_roll].fit.peak, fits[station.lower_roll].fit.peak});
	    stations.push_back({{"upper_roll", station.upper_roll}, {"lower_roll", station.lower_roll},
		{"upper_rail", station.upper_rail}, {"lower_rail", station.lower_rail}, {"draft_wall", station.wall},
		{"draft_corner", station.corner}, {"turn", station.turn}});
	}
	audit["drafted_roll_bands"].push_back({{"upper_cap", cap}, {"lower_cap", lower}, {"axis", audit_xyz(up)},
	    {"sampled_roll_support_max_mm", peak}, {"stations", std::move(stations)}});
    }
}

static floor_node
drafted_planar_core(const std::vector<ON_3dPoint> &rim, const ON_Plane &frame, double low, double high)
{
    const int count = static_cast<int>(rim.size());
    auto points = std::make_unique<point2d_t[]>(count);
    double area = 0.0;
    for (int index = 0; index < count; ++index)
	area += ON_CrossProduct(rim[index] - frame.Origin(), rim[(index + 1) % count] - frame.Origin()) * frame.zaxis;
    if (fabs(area) <= floor_recipe_tol * floor_recipe_tol)
	return nullptr;
    auto core = std::make_unique<csg_recipe_node>();
    core->vertices = std::make_unique<point_t[]>(2 * count);
    for (int index = 0; index < count; ++index) {
	const auto offset = rim[area > 0.0 ? index : count - index - 1] - frame.Origin();
	points[index][0] = offset * frame.xaxis;
	points[index][1] = offset * frame.yaxis;
	const auto base = frame.Origin() + points[index][0] * frame.xaxis + points[index][1] * frame.yaxis;
	const auto bottom = base + low * frame.zaxis;
	const auto top = base + high * frame.zaxis;
	BN_VMOVE(core->vertices[index], bottom);
	BN_VMOVE(core->vertices[index + count], top);
    }
    int *faces = nullptr;
    int face_count = 0;
    const int status = bg_poly_triangulate(&faces, &face_count, nullptr, nullptr, nullptr, 0,
	points.get(), count, TRI_EAR_CLIPPING);
    const auto free_faces = [](int *values) { if (values) bu_free(values, "drafted planar core faces"); };
    const std::unique_ptr<int, decltype(free_faces)> scoped_faces(faces, free_faces);
    if (status || face_count != count - 2)
	return nullptr;
    core->params.csg_type = PLANAR_VOLUME;
    core->params.csg_vert_cnt = 2 * count;
    core->params.csg_face_cnt = 2 * (count + face_count);
    core->triangles = std::make_unique<int[]>(3 * core->params.csg_face_cnt);
    core->params.csg_faces = core->triangles.get();
    core->params.csg_verts = core->vertices.get();
    auto output = core->triangles.get();
    const auto triangle = [&](int first, int second, int third) {
	*output++ = first;
	*output++ = second;
	*output++ = third;
    };
    for (int index = 0; index < face_count; ++index) {
	const int first = faces[3 * index];
	int second = faces[3 * index + 1], third = faces[3 * index + 2];
	if ((points[second][0] - points[first][0]) * (points[third][1] - points[first][1]) <
	    (points[second][1] - points[first][1]) * (points[third][0] - points[first][0]))
	    std::swap(second, third);
	triangle(third, second, first);
	triangle(first + count, second + count, third + count);
    }
    for (int index = 0; index < count; ++index) {
	const int next = (index + 1) % count;
	triangle(index, next, next + count);
	triangle(index, next + count, index + count);
    }
    return core;
}

struct drafted_wall_support {
    ON_Plane plane;
    ON_3dVector outward;
    std::array<ON_Cylinder, 2> rails;
};

struct drafted_shell_layout {
    ON_Plane frame;
    floor_guards guards;
    std::array<double, 4> levels{};
    std::vector<drafted_wall_support> walls;
    double roll = 0.0;

    ON_Plane axial(double level, bool upper) const {
	return ON_Plane(frame.Origin() + level * frame.zaxis, upper ? frame.zaxis : -frame.zaxis);
    }

    floor_node slab(double low, double high, std::vector<ON_Plane> bounds = {}) const {
	bounds.push_back(axial(low, false));
	bounds.push_back(axial(high, true));
	return guards.bounded(std::move(bounds));
    }
};

static bool
drafted_corner_stock(csg_recipe_node &stock, std::vector<ON_3dPoint> &rim, const drafted_shell_layout &layout,
    const drafted_roll_station &station, const drafted_wall_support &prior, const drafted_wall_support &wall,
    const torus_face_fit &bottom, const torus_face_fit &top, double inset, double overlap)
{
    const auto &up = layout.frame.zaxis;
    const auto &levels = layout.levels;
    const auto site = bottom.center;
    const auto at = [&](double level) { return site + (level - (site - layout.frame.Origin()) * up) * up; };
    const auto radius = [&](double level) {
	return -station.turn * wall.plane.DistanceTo(at(level)) / (wall.plane.Normal() * wall.outward);
    };
    const double lower_radius = radius(levels[1]), upper_radius = radius(levels[2]);
    const double inner = bottom.ring_radius - station.turn * inset;
    if (std::min({lower_radius, upper_radius, inner}) <= floor_recipe_tol)
	return false;
    const auto radial = station.turn * (prior.outward + wall.outward).UnitVector();
    if (radial.IsTiny() || band_parallel(prior.outward, wall.outward))
	return false;
    std::vector<ON_Plane> sector;
    for (const auto &normal : {prior.outward, wall.outward}) {
	rim.push_back(site + (station.turn * inner + overlap) * normal);
	sector.push_back(floor_halfspace(site, ON_CrossProduct(up, normal).UnitVector(), site + radial));
    }
    for (size_t band = 0; band + 1 < levels.size(); ++band) {
	auto cell = std::make_unique<csg_recipe_node>();
	if (!floor_add(*cell, layout.slab(levels[band], levels[band + 1], sector)))
	    return false;
	auto support = std::make_unique<csg_recipe_node>();
	const auto base = at(levels[band]);
	const double depth = levels[band + 1] - levels[band];
	if (band == 1) {
	    auto cone = floor_primitive(CONE, base, up, lower_radius, upper_radius);
	    cone->params.height = depth;
	    floor_add(*support, std::move(cone));
	} else {
	    const auto &fit = band == 0 ? bottom : top;
	    floor_add(*support, floor_primitive(CYLINDER, base, depth * up, fit.ring_radius));
	    floor_add(*support, floor_primitive(TORUS, fit.center, up, fit.ring_radius, layout.roll),
		(band == 0) == (station.turn > 0) ? CSG_BOOL_UNION : CSG_BOOL_SUBTRACT);
	}
	if (station.turn < 0)
	    floor_add(*cell, floor_primitive(CYLINDER, base, depth * up, inner), CSG_BOOL_INTERSECT);
	floor_add(*cell, std::move(support), station.turn > 0 ? CSG_BOOL_INTERSECT : CSG_BOOL_SUBTRACT);
	floor_add(stock, std::move(cell));
    }
    return true;
}

static bool
drafted_rail_stock(csg_recipe_node &stock, const drafted_shell_layout &layout, const drafted_wall_support &wall,
    const ON_3dPoint &site, const ON_3dPoint &next, double inset)
{
    const auto &levels = layout.levels;
    auto along = ON_CrossProduct(layout.frame.zaxis, wall.outward).UnitVector();
    if ((next - site) * along < 0.0)
	along = -along;
    const double length = (next - site) * along;
    if (length <= floor_recipe_tol)
	return false;
    const std::vector<ON_Plane> ends{ON_Plane(site, -along), ON_Plane(next, along),
	ON_Plane(wall.rails[0].Center() - inset * wall.outward, -wall.outward)};
    for (size_t band = 0; band + 1 < levels.size(); ++band) {
	auto limits = ends;
	if (band == 1) {
	    limits.push_back(wall.plane);
	    if (!floor_add(stock, layout.slab(levels[band], levels[band + 1], std::move(limits))))
		return false;
	    continue;
	}
	const auto &datum = wall.rails[band == 0 ? 0 : 1].Center();
	limits.emplace_back(datum, wall.outward);
	auto section = std::make_unique<csg_recipe_node>();
	if (!floor_add(*section, layout.slab(levels[band], levels[band + 1], std::move(limits))))
	    return false;
	auto cylinder = floor_primitive(CYLINDER, datum + ((site - datum) * along) * along, length * along, layout.roll);
	if (band == 0) {
	    auto outer = std::make_unique<csg_recipe_node>();
	    if (!floor_add(*outer, layout.slab(levels[band], levels[band + 1], ends)))
		return false;
	    floor_add(*outer, std::move(cylinder), CSG_BOOL_INTERSECT);
	    floor_add(stock, std::move(outer));
	} else {
	    floor_add(*section, std::move(cylinder), CSG_BOOL_SUBTRACT);
	}
	floor_add(stock, std::move(section));
    }
    return true;
}

static bool
drafted_rail_matches(const ON_Cylinder &rail, const torus_face_fit &fit, const ON_3dVector &up,
    const ON_3dVector &outward, int turn)
{
    const auto offset = rail.Center() - (fit.center + turn * fit.ring_radius * outward);
    return band_parallel(rail.Axis(), ON_CrossProduct(up, outward)) &&
	NEAR_EQUAL(rail.circle.Radius(), fit.tube_radius, floor_recipe_tol) &&
	NEAR_ZERO(offset * up, floor_recipe_tol) && NEAR_ZERO(offset * outward, floor_recipe_tol);
}

static bool
drafted_wall_layout(drafted_shell_layout &layout, std::set<int> &used, int &split_wall,
    const floor_topology &topology, const std::vector<drafted_roll_station> &cycle,
    const std::vector<torus_seam_fit> &fits, int lower_cap)
{
    const auto &up = layout.frame.zaxis;
    const auto height = [&](const ON_3dPoint &point) { return (point - layout.frame.Origin()) * up; };
    const double bottom = height(fits[cycle.front().lower_roll].fit.center);
    const double top = height(fits[cycle.front().upper_roll].fit.center);
    double sine = 0.0;
    for (size_t index = 0; index < cycle.size(); ++index) {
	const auto &station = cycle[index];
	const auto &next = cycle[(index + 1) % cycle.size()];
	drafted_wall_support wall;
	const auto &face = topology.part.m_F[station.wall];
	if (!face.IsPlanar(&wall.plane, floor_recipe_tol))
	    return false;
	if (face.m_bRev)
	    wall.plane.Flip();
	const double tilt = -(wall.plane.Normal() * up);
	wall.outward = (wall.plane.Normal() + tilt * up).UnitVector();
	if (index == 0)
	    sine = tilt;
	if (sine <= 0.0 || wall.outward.IsTiny() || !NEAR_EQUAL(tilt, sine, ON_SQRT_EPSILON))
	    return false;
	const std::array<int, 2> rolls{station.lower_roll, station.upper_roll};
	const std::array<int, 2> mates{next.lower_roll, next.upper_roll};
	const std::array<int, 2> rails{station.lower_rail, station.upper_rail};
	for (size_t band = 0; band < rails.size(); ++band) {
	    const auto &fit = fits[rolls[band]].fit;
	    if (!NEAR_EQUAL(fit.tube_radius, layout.roll, floor_recipe_tol) ||
		!NEAR_EQUAL(height(fit.center), band == 0 ? bottom : top, floor_recipe_tol) ||
		!topology.part.m_F[rails[band]].IsCylinder(&wall.rails[band], floor_recipe_tol) ||
		!drafted_rail_matches(wall.rails[band], fit, up, wall.outward, station.turn) ||
		!drafted_rail_matches(wall.rails[band], fits[mates[band]].fit, up, wall.outward, next.turn) ||
		!NEAR_EQUAL(wall.plane.DistanceTo(wall.rails[band].Center()), band == 0 ? -layout.roll : layout.roll, floor_recipe_tol))
		return false;
	}
	used.insert({station.wall, station.corner, station.lower_roll, station.upper_roll, station.lower_rail, station.upper_rail});
	layout.walls.push_back(wall);
	if (!topology.links[station.upper_rail].count(next.upper_roll))
	    return false;
	if (topology.links[station.lower_rail].count(next.lower_roll))
	    continue;
	if (split_wall >= 0)
	    return false;
	int other = -1;
	for (int rail : topology.mates(next.lower_roll, SURFACE_CYLINDER)) {
	    if (!topology.links[rail].count(station.wall) || !topology.links[rail].count(lower_cap))
		continue;
	    ON_Cylinder cylinder;
	    if (other >= 0 || !topology.part.m_F[rail].IsCylinder(&cylinder, floor_recipe_tol) ||
		!drafted_rail_matches(cylinder, fits[next.lower_roll].fit, up, wall.outward, next.turn))
		return false;
	    other = rail;
	}
	if (other < 0 || !used.insert(other).second)
	    return false;
	split_wall = static_cast<int>(index);
    }
    layout.levels = {bottom - layout.roll, bottom - layout.roll * sine, top + layout.roll * sine, top + layout.roll};
    return std::adjacent_find(layout.levels.begin(), layout.levels.end(), [](double low, double high) {
	return high - low <= floor_recipe_tol;
    }) == layout.levels.end();
}

static floor_node
drafted_notch_cutter(const drafted_shell_layout &layout, const floor_topology &topology, std::set<int> &used,
    int lower_cap, int wall, const ON_3dVector &forward)
{
    const auto &part = topology.part;
    const auto &up = layout.frame.zaxis;
    const auto across = ON_CrossProduct(up, forward);
    int head = -1;
    for (int candidate : topology.mates(lower_cap, SURFACE_CYLINDER)) {
	if (used.count(candidate))
	    continue;
	if (head >= 0)
	    return nullptr;
	head = candidate;
    }
    if (head < 0)
	return nullptr;
    const auto rings = topology.mates(head, SURFACE_TORUS);
    ON_Torus ring;
    ON_Cylinder cylinder;
    ON_Arc rim;
    if (rings.size() != 1 || !part.m_F[rings.front()].IsTorus(&ring, floor_recipe_tol) ||
	!part.m_F[head].IsCylinder(&cylinder, floor_recipe_tol) || !topology.rim(rim, head, rings.front()))
	return nullptr;
    const auto site = ring.Center();
    const double level = (site - layout.frame.Origin()) * up;
    const double major = ring.MajorRadius(), minor = ring.MinorRadius(), radius = major + minor;
    if (!band_parallel(ring.Axis(), up) || !band_parallel(cylinder.Axis(), up) || major <= minor ||
	!NEAR_EQUAL(cylinder.circle.Radius(), radius, floor_recipe_tol) ||
	ON_CrossProduct(cylinder.Center() - site, up).Length() > floor_recipe_tol ||
	rim.Center().DistanceTo(site) > floor_recipe_tol || rim.MidPoint().DistanceTo(site + radius * forward) > floor_recipe_tol ||
	level <= layout.levels.front() || level + minor >= layout.levels.back())
	return nullptr;
    const int torus = rings.front();
    std::set<int> notch{torus, head};
    auto tail = std::make_unique<csg_recipe_node>();
    std::vector<ON_Plane> channel{ON_Plane(site, forward)}, straight = channel;
    for (const double sign : {-1.0, 1.0}) {
	const auto outward = sign * across;
	const auto datum = site + major * outward;
	int side = -1, rail = -1;
	for (int candidate : topology.mates(head, SURFACE_PLANE)) {
	    if (used.count(candidate) || !topology.links[candidate].count(wall))
		continue;
	    ON_Plane plane;
	    if (!part.m_F[candidate].IsPlanar(&plane, floor_recipe_tol) || !band_parallel(plane.Normal(), across) ||
		fabs(plane.DistanceTo(site + radius * outward)) > floor_recipe_tol)
		continue;
	    if (side >= 0)
		return nullptr;
	    side = candidate;
	}
	if (side < 0 || !notch.insert(side).second)
	    return nullptr;
	for (int candidate : topology.mates(torus, SURFACE_CYLINDER)) {
	    if (candidate == head || !topology.links[candidate].count(side))
		continue;
	    ON_Cylinder roll;
	    if (rail >= 0 || !part.m_F[candidate].IsCylinder(&roll, floor_recipe_tol) ||
		!band_parallel(roll.Axis(), forward) || !NEAR_EQUAL(roll.circle.Radius(), minor, floor_recipe_tol) ||
		ON_CrossProduct(roll.Center() - datum, forward).Length() > floor_recipe_tol)
		return nullptr;
	    rail = candidate;
	}
	if (rail < 0 || !notch.insert(rail).second)
	    return nullptr;
	channel.emplace_back(site + radius * outward, outward);
	straight.emplace_back(datum, outward);
	floor_add(*tail, floor_primitive(CYLINDER, datum - layout.guards.span * forward, layout.guards.span * forward, minor));
    }
    for (int candidate : topology.mates(torus, SURFACE_PLANE)) {
	ON_Plane plane;
	if (used.count(candidate) || !topology.links[candidate].count(wall) ||
	    !part.m_F[candidate].IsPlanar(&plane, floor_recipe_tol) || !band_parallel(plane.Normal(), up) ||
	    fabs(plane.DistanceTo(site + minor * up)) > floor_recipe_tol || !notch.insert(candidate).second)
	    return nullptr;
    }
    constexpr size_t notch_faces = 7;
    if (notch.size() != notch_faces)
	return nullptr;
    used.insert(notch.begin(), notch.end());

    const double low = layout.levels.front(), roof = level + minor;
    auto cutter = std::make_unique<csg_recipe_node>();
    floor_add(*cutter, floor_primitive(CYLINDER, site + (low - level) * up, (level - low) * up, radius));
    if (!floor_add(*cutter, layout.slab(low, level, std::move(channel))))
	return nullptr;
    auto round = std::make_unique<csg_recipe_node>();
    floor_add(*round, floor_primitive(CYLINDER, site, minor * up, major));
    floor_add(*round, floor_primitive(TORUS, site, up, major, minor));
    if (!floor_add(*round, layout.slab(level, roof, {ON_Plane(site, -forward)}), CSG_BOOL_INTERSECT) ||
	!floor_add(*tail, layout.slab(level, roof, std::move(straight))) ||
	!floor_add(*tail, layout.slab(level, roof), CSG_BOOL_INTERSECT))
	return nullptr;
    floor_add(*cutter, std::move(round));
    floor_add(*cutter, std::move(tail));
    return cutter;
}

static bool
drafted_seam_sample(ON_3dPoint &position, ON_3dVector &normal, const ON_BrepTrim &trim,
    const ON_3dPoint &point, double deviation)
{
    auto interval = trim.Domain();
    constexpr int iterations = 42;
    for (int step = 0; step < iterations; ++step) {
	const double left = interval.ParameterAt(1.0 / 3.0), right = interval.ParameterAt(2.0 / 3.0);
	if (drafted_trim_position(trim, left).DistanceTo(point) < drafted_trim_position(trim, right).DistanceTo(point))
	    interval.Set(interval.Min(), right);
	else
	    interval.Set(left, interval.Max());
    }
    const auto uv = trim.PointAt(interval.Mid());
    const auto &face = *trim.Face();
    if (!face.EvNormal(uv.x, uv.y, position, normal) || position.DistanceTo(point) > deviation)
	return false;
    if (face.m_bRev)
	normal = -normal;
    return true;
}

template <typename Contains>
static bool
drafted_probe(double &peak, const Contains &contains, const ON_3dPoint &point, const ON_3dVector &outward, double deviation)
{
    if (!contains(point - deviation * outward) || contains(point + deviation * outward))
	return false;
    peak = std::max(peak, sampled_boundary_offset(contains, point, outward, -deviation, deviation));
    return true;
}

template <typename Contains>
static bool
drafted_skin_probe(double &peak, const Contains &contains, const ON_3dPoint &point, ON_3dVector outward,
    double deviation, const drafted_shell_layout &layout)
{
    const auto &up = layout.frame.zaxis;
    const double level = (point - layout.frame.Origin()) * up;
    const double inward_level = level - deviation * (outward * up);
    ON_3dPoint origin = point;
    double shift = 0.0;
    if (inward_level < layout.levels.front() || inward_level > layout.levels.back()) {
	outward -= (outward * up) * up;
	const double nudge = ON_ZERO_TOLERANCE * layout.guards.span;
	const double interior = std::clamp(level, layout.levels.front() + nudge, layout.levels.back() - nudge);
	shift = fabs(interior - level);
	if (deviation <= shift)
	    return false;
	origin += (interior - level) * up;
	deviation -= shift;
    }
    if (!outward.Unitize())
	return false;
    const double resolvable_step = ON_ZERO_TOLERANCE * std::max({1.0, layout.guards.span, origin.MaximumCoordinate()});
    for (; deviation > resolvable_step; deviation *= 0.5) {
	double bracket = 0.0;
	if (drafted_probe(bracket, contains, origin, outward, deviation)) {
	    peak = std::max(peak, bracket + shift);
	    return true;
	}
    }
    return false;
}

static bool
drafted_recess_seam(ON_Plane &base, ON_Cylinder &bore, const ON_BrepEdge &edge, int cylinder_side)
{
    if (edge.TrimCount() != 2)
	return false;
    const auto &face = *edge.Trim(cylinder_side)->Face();
    const auto &floor_trim = *edge.Trim(1 - cylinder_side);
    if (floor_trim.Loop()->m_type != ON_BrepLoop::outer)
	return false;
    const auto &floor = *floor_trim.Face();
    ON_Arc arc;
    if (!partition_edge_arc(arc, edge) || !face.IsCylinder(&bore, floor_recipe_tol) ||
	!outward_support_plane(base, floor) || !band_parallel(base.Normal(), bore.Axis()) ||
	!band_parallel(arc.plane.Normal(), bore.Axis()) || !NEAR_EQUAL(arc.Radius(), bore.circle.Radius(), floor_recipe_tol) ||
	fabs(base.DistanceTo(arc.Center())) > floor_recipe_tol ||
	ON_CrossProduct(arc.Center() - bore.Center(), bore.Axis()).Length() > floor_recipe_tol)
	return false;
    ON_3dPoint point;
    ON_3dVector normal;
    if (!face.EvNormal(face.Domain(0).Mid(), face.Domain(1).Mid(), point, normal))
	return false;
    const auto radial = point - bore.Center();
    return (face.m_bRev ? -normal : normal) * radial < 0.0;
}

template <typename Contains>
static bool
check_drafted_seams(double &peak, const ON_Brep &part, const Contains &contains, double deviation,
    const drafted_shell_layout &layout, int cap, int lower, int &edge_index, const ON_Plane *partition, bool mounted)
{
    constexpr int seam_samples = 24;
    const double nudge = ON_ZERO_TOLERANCE * layout.guards.span;
    for (edge_index = 0; edge_index < part.m_E.Count(); ++edge_index) {
	const auto &edge = part.m_E[edge_index];
	if (edge.TrimCount() != 2)
	    return false;
	ON_Plane recess_floor;
	ON_Cylinder recess_bore;
	const bool recess_seam = mounted && (drafted_recess_seam(recess_floor, recess_bore, edge, 0) ||
	    drafted_recess_seam(recess_floor, recess_bore, edge, 1));
	for (int sample = 0; sample < seam_samples; ++sample) {
	    const double parameter = edge.Domain().ParameterAt((sample + 0.5) / seam_samples);
	    const auto point = edge.PointAt(parameter);
	    if (partition && partition->DistanceTo(point) <= deviation)
		continue;
	    if (recess_seam) {
		const auto offset = point - recess_bore.Center();
		const auto radial = (offset - (offset * recess_bore.Axis()) * recess_bore.Axis()).UnitVector();
		if (!drafted_probe(peak, contains, point, (recess_floor.Normal() - radial).UnitVector(), deviation))
		    return false;
		continue;
	    }
	    ON_3dVector first, second;
	    ON_3dPoint first_position, second_position;
	    if (!drafted_seam_sample(first_position, first, *edge.Trim(0), point, deviation) ||
		!drafted_seam_sample(second_position, second, *edge.Trim(1), point, deviation))
		return false;
	    auto outward = first + second;
	    if (outward.Length() <= ON_SQRT_EPSILON) {
		bool checked = false;
		for (int side = 0; side < edge.TrimCount(); ++side) {
		    const auto &trim = *edge.Trim(side);
		    const auto &face = *trim.Face();
		    if (face.m_face_index != cap && face.m_face_index != lower)
			continue;
		    const auto normal = side == 0 ? first : second;
		    const auto tangent = trim.m_bRev3d ? -edge.TangentAt(parameter) : edge.TangentAt(parameter);
		    outward = ON_CrossProduct(tangent, face.m_bRev ? -normal : normal).UnitVector();
		    double rim_peak = 0.0;
		    checked = deviation > nudge && drafted_probe(rim_peak, contains, point - nudge * normal, outward, deviation - nudge);
		    peak = std::max(peak, rim_peak + nudge);
		    break;
		}
		if (!checked)
		    return false;
		continue;
	    }
	    if (!outward.Unitize())
		return false;
	    const auto across = ON_CrossProduct(edge.TangentAt(parameter), outward).UnitVector();
	    for (const auto &position : {point, first_position, second_position}) {
		if (drafted_skin_probe(peak, contains, position, outward, deviation, layout))
		    continue;
		double offset_peak = 0.0;
		if (across.IsTiny() || deviation <= nudge ||
		    !drafted_skin_probe(offset_peak, contains, position - nudge * across, outward, deviation - nudge, layout) ||
		    !drafted_skin_probe(offset_peak, contains, position + nudge * across, outward, deviation - nudge, layout))
		    return false;
		peak = std::max(peak, offset_peak + nudge);
	    }
	}
    }
    return true;
}

static bool
drafted_sample_on_linear_seam(const ON_BrepFace &face, const ON_3dPoint &point, double span)
{
    const double roundoff = ON_SQRT_EPSILON * std::max(1.0, span);
    for (int index = 0; index < face.LoopCount(); ++index) {
	const auto &loop = *face.Loop(index);
	for (int trim = 0; trim < loop.TrimCount(); ++trim) {
	    const auto *edge = loop.Trim(trim)->Edge();
	    if (!edge || edge->TrimCount() != 2 || !edge->IsLinear(roundoff))
		continue;
	    const ON_Line segment(edge->PointAtStart(), edge->PointAtEnd());
	    if (segment.Length() > roundoff && segment.DistanceTo(point, true) <= roundoff)
		return true;
	}
    }
    return false;
}

static bool
check_drafted_shell(double &peak, const csg_recipe_node &root, const ON_Brep &part, double deviation,
    const drafted_shell_layout &layout, int cap, int lower, struct bu_vls *msgs = nullptr,
    const struct csg_face_partition *partition = nullptr, bool mounted = false)
{
    const rail_profiles profiles;
    const auto contains = [&](const ON_3dPoint &point) { return rounded_end_contains(root, profiles, point); };
    constexpr int validation_grid = 32;
    for (int index = 0; index < part.m_F.Count(); ++index) {
	if (partition && !partition->cut_faces.count(index) && !partition->outside_faces.count(index))
	    continue;
	const auto &face = part.m_F[index];
	std::vector<trimmed_face_sample> samples;
	if (!sample_trimmed_face(samples, face, validation_grid))
	    return false;
	std::vector<ON_Plane> recess_floors;
	const auto *loop = face.OuterLoop();
	if (mounted && loop) {
	    for (int trim = 0; trim < loop->TrimCount(); ++trim) {
		const auto *boundary = loop->Trim(trim);
		const auto *edge = boundary->Edge();
		ON_Plane base;
		ON_Cylinder bore;
		if (edge && drafted_recess_seam(base, bore, *edge, edge->Trim(0) == boundary ? 0 : 1))
		    recess_floors.push_back(base);
	    }
	}
	bool checked = false;
	for (const auto &sample : samples) {
	    if (sample.on_trim || (partition && partition->plane.DistanceTo(sample.position) <= deviation) ||
		std::any_of(recess_floors.begin(), recess_floors.end(), [&](const ON_Plane &base) {
		    return base.DistanceTo(sample.position) < -floor_recipe_tol;
	}))
		continue;
	    const auto normal = face.m_bRev ? -sample.normal : sample.normal;
	    if (!drafted_skin_probe(peak, contains, sample.position, normal, deviation, layout)) {
		if (drafted_sample_on_linear_seam(face, sample.position, layout.guards.span))
		    continue;
		if (msgs)
		    bu_vls_printf(msgs, "Assembled stock does not mate at face %d (%.9g, %.9g, %.9g)\n",
			index, sample.position.x, sample.position.y, sample.position.z);
		return false;
	    }
	    checked = true;
	}
	if (!checked)
	    return false;
    }
    int edge_index = -1;
    const bool valid = check_drafted_seams(peak, part, contains, deviation, layout, cap, lower, edge_index,
	partition ? &partition->plane : nullptr, mounted);
    if (!valid && msgs)
	bu_vls_printf(msgs, "Assembled stock does not mate at edge %d\n", edge_index);
    return valid;
}

static floor_node
drafted_shell_recipe(const ON_Brep &part, double deviation, double &peak)
{
    const floor_topology topology(part);
    std::vector<torus_seam_fit> fits(part.m_F.Count());
    for (int index = 0; index < part.m_F.Count(); ++index) {
	const auto &face = part.m_F[index];
	if (topology.types[index] == SURFACE_GENERAL && face.OuterLoop() && face.OuterLoop()->TrimCount() == 4)
	    fit_torus_face(nullptr, fits[index], face);
    }
    for (int cap = 0; cap < part.m_F.Count(); ++cap) {
	ON_Plane plane;
	if (topology.types[cap] != SURFACE_PLANE || part.m_F[cap].LoopCount() != 1 || !part.m_F[cap].IsPlanar(&plane, floor_recipe_tol))
	    continue;
	const auto up = part.m_F[cap].m_bRev ? -plane.Normal() : plane.Normal();
	std::vector<drafted_roll_station> cycle;
	int lower = -1;
	if (!drafted_roll_cycle(cycle, lower, topology, cap, up, fits))
	    continue;
	const auto &first = fits[cycle.front().lower_roll].fit;
	drafted_shell_layout layout;
	layout.frame = ON_Plane(first.center, up);
	layout.guards = bounded_recipe_guards(part, layout.frame);
	layout.roll = first.tube_radius;
	std::set<int> used{cap, lower};
	int split = -1;
	ON_Plane bottom;
	if (layout.roll <= floor_recipe_tol || !drafted_wall_layout(layout, used, split, topology, cycle, fits, lower) ||
	    !part.m_F[lower].IsPlanar(&bottom, floor_recipe_tol) ||
	    fabs(bottom.DistanceTo(layout.axial(layout.levels.front(), false).Origin())) > floor_recipe_tol ||
	    fabs(plane.DistanceTo(layout.axial(layout.levels.back(), true).Origin())) > floor_recipe_tol)
	    continue;
	peak = 0.0;
	for (const auto &station : cycle)
	    peak = std::max({peak, fits[station.lower_roll].fit.peak, fits[station.upper_roll].fit.peak});
	if (peak > deviation)
	    continue;
	auto root = std::make_unique<csg_recipe_node>();
	std::vector<ON_3dPoint> rim;
	constexpr double core_inset_fraction = 0.6;
	constexpr double core_overlap_fraction = 0.1;
	const double core_inset = layout.roll * core_inset_fraction;
	const double core_overlap = layout.roll * core_overlap_fraction;
	bool assembled = true;
	for (size_t index = 0; index < cycle.size() && assembled; ++index) {
	    const auto &station = cycle[index];
	    const auto &next = cycle[(index + 1) % cycle.size()];
	    const auto &prior = layout.walls[(index + cycle.size() - 1) % cycle.size()];
	    const auto &wall = layout.walls[index];
	    const auto &base = fits[station.lower_roll].fit;
	    const auto &top = fits[station.upper_roll].fit;
	    assembled = drafted_corner_stock(*root, rim, layout, station, prior, wall, base, top, core_inset, core_overlap) &&
		drafted_rail_stock(*root, layout, wall, base.center, fits[next.lower_roll].fit.center, core_inset);
	}
	if (!assembled || !floor_add(*root, drafted_planar_core(rim, layout.frame, layout.levels.front(), layout.levels.back())))
	    continue;
	if (split >= 0 && !floor_add(*root, drafted_notch_cutter(layout, topology, used, lower,
		cycle[split].wall, -layout.walls[split].outward), CSG_BOOL_SUBTRACT))
	    continue;
	if (used.size() != static_cast<size_t>(part.m_F.Count()))
	    continue;
	if (check_drafted_shell(peak, *root, part, deviation, layout, cap, lower))
	    return root;
    }
    return nullptr;
}

namespace {
struct drafted_cap_wall {
    ON_Plane side;
    ON_Plane inset;
    ON_Cylinder rail;
    int roll;
};

struct drafted_cap_corner {
    int first, second;
    ON_Cylinder upright;
    ON_3dPoint center;
    torus_face_fit reflex = {};
};

bool
drafted_cap_layout(std::map<int, drafted_cap_wall> &walls, std::vector<drafted_cap_corner> &corners,
    ON_Plane &bottom, double &radius, double &draft, int &lower, const floor_topology &topology, int cap,
    const ON_Plane &top, double deviation, struct csg_face_partition *partition)
{
    const auto &part = topology.part;
    const auto &up = top.Normal();
    std::set<int> used{cap};
    std::set<int> uprights;
    for (int roll : topology.links[cap]) {
	if (topology.types[roll] == SURFACE_GENERAL)
	    continue;
	drafted_cap_wall wall;
	const auto planes = topology.mates(roll, SURFACE_PLANE);
	if (planes.size() != 2 || !part.m_F[roll].IsCylinder(&wall.rail, floor_recipe_tol) ||
	    !floor_cylinder_tangent(wall.rail, top))
	    return false;
	const int index = planes.front() == cap ? planes.back() : planes.front();
	if (!outward_support_plane(wall.side, part.m_F[index]) || !floor_cylinder_tangent(wall.rail, wall.side))
	    return false;
	const double incline = wall.side.Normal() * up;
	if (walls.empty()) {
	    radius = wall.rail.circle.Radius();
	    draft = incline;
	}
	if (incline <= 0.0 || incline >= 1.0 || !NEAR_EQUAL(draft, incline, ON_SQRT_EPSILON) ||
	    !NEAR_EQUAL(radius, wall.rail.circle.Radius(), floor_recipe_tol))
	    return false;
	const auto planar = (wall.side.Normal() - incline * up).UnitVector();
	if (!planar.IsUnitVector())
	    return false;
	wall.inset = ON_Plane(wall.rail.Center(), planar);
	wall.roll = roll;
	if (!partition) {
	    const auto bases = topology.mates(index, SURFACE_PLANE);
	    if (bases.size() != 1 || (lower >= 0 && lower != bases.front()))
		return false;
	    lower = bases.front();
	}
	if (!walls.emplace(index, std::move(wall)).second)
	    return false;
	used.insert({roll, index});
	for (int face : topology.mates(index, SURFACE_CYLINDER)) {
	    if (face != roll)
		uprights.insert(face);
	}
    }
    if (walls.size() < 3)
	return false;
    if (!partition) {
	if (uprights.size() != walls.size() || lower < 0 || !outward_support_plane(bottom, part.m_F[lower]) ||
	    !band_parallel(bottom.Normal(), up) || bottom.Normal() * up >= 0.0 || top.DistanceTo(bottom.Origin()) >= -radius)
	    return false;
	used.insert(lower);
    } else {
	for (const auto &[index, wall] : walls)
	    partition->cut_faces.insert(index);
    }

    std::map<int, int> incidence;
    std::set<int> reflex_walls;
    for (int index : uprights) {
	drafted_cap_corner corner;
	const auto &neighbors = topology.links[index];
	const auto planes = topology.mates(index, SURFACE_PLANE);
	std::vector<int> sides;
	for (int wall : planes) {
	    if (walls.count(wall))
		sides.push_back(wall);
	}
	if (partition && sides.size() < 2)
	    continue;
	if (sides.size() != 2 || (!partition && (neighbors.size() != 4 || planes.size() != 3 || !neighbors.count(lower))) ||
	    !part.m_F[index].IsCylinder(&corner.upright, floor_recipe_tol) ||
	    !NEAR_EQUAL(radius, corner.upright.circle.Radius(), floor_recipe_tol))
	    return false;
	corner.first = sides.front();
	corner.second = sides.back();
	const auto &first = walls.at(corner.first);
	const auto &second = walls.at(corner.second);
	int blend = -1;
	for (int face : neighbors) {
	    if (topology.links[first.roll].count(face) && topology.links[second.roll].count(face)) {
		if (blend >= 0)
		    return false;
		blend = face;
	    }
	}
	const std::set<int> supports{index, first.roll, second.roll};
	if (blend < 0 || !used.insert(blend).second)
	    return false;
	ON_Sphere sphere;
	if (topology.types[blend] == SURFACE_SPHERE) {
	    if (topology.links[blend] != supports || !part.m_F[blend].IsSphere(&sphere, floor_recipe_tol) ||
		!floor_sphere_tangent(sphere, first.rail) || !floor_sphere_tangent(sphere, second.rail) ||
		!floor_sphere_tangent(sphere, corner.upright) || !floor_cylinder_tangent(corner.upright, first.side) ||
		!floor_cylinder_tangent(corner.upright, second.side))
		return false;
	    corner.center = sphere.Center();
	} else {
	    auto expected = supports;
	    expected.insert(cap);
	    ON_Plane first_cut = first.side, second_cut = second.side;
	    first_cut.Flip();
	    second_cut.Flip();
	    if (topology.types[blend] != SURFACE_GENERAL || topology.links[blend] != expected ||
		!floor_cylinder_tangent(corner.upright, first_cut) || !floor_cylinder_tangent(corner.upright, second_cut) ||
		!reflex_walls.insert(corner.first).second || !reflex_walls.insert(corner.second).second)
		return false;
	    torus_seam_fit fit = {};
	    fit_torus_face(nullptr, fit, part.m_F[blend]);
	    if (!fit.fit.sample_count || fit.fit.peak > deviation || fit.fit.ring_radius <= fit.fit.tube_radius ||
		!NEAR_EQUAL(radius, fit.fit.tube_radius, floor_recipe_tol) || !band_parallel(fit.fit.axis, up) ||
		!NEAR_EQUAL(top.DistanceTo(fit.fit.center), -radius, floor_recipe_tol))
		return false;
	    corner.reflex = fit.fit;
	    corner.center = fit.fit.center;
	}
	++incidence[corner.first];
	++incidence[corner.second];
	used.insert(index);
	if (partition)
	    partition->cut_faces.insert(index);
	corners.push_back(std::move(corner));
    }
    if (reflex_walls.empty() || !std::all_of(walls.begin(), walls.end(),
	    [&](const auto &wall) { return incidence[wall.first] == 2; }))
	return false;
    if (!partition)
	return used.size() == static_cast<size_t>(part.m_F.Count());

    double below = -DBL_MAX, above = DBL_MAX;
    for (int index = 0; index < part.m_F.Count(); ++index) {
	if (partition->cut_faces.count(index))
	    continue;
	ON_Interval range;
	if (!partition_face_range(range, part.m_F[index], top))
	    return false;
	if (used.count(index)) {
	    partition->outside_faces.insert(index);
	    above = std::min(above, range.Min());
	} else {
	    below = std::max(below, range.Max());
	}
    }
    if (below <= -DBL_MAX || above - below <= 2.0 * brep_support_tol)
	return false;
    bottom = ON_Plane(top.Origin() + (0.5 * (above + below)) * up, -up);
    partition->plane = bottom;
    partition->plane.Flip();
    return std::all_of(partition->cut_faces.begin(), partition->cut_faces.end(), [&](int index) {
	return partition_face_boundary(part.m_F[index], bottom) == PARTITION_CROSSES;
    });
}

floor_node
tangent_wedge(const floor_guards &guards, const ON_3dPoint &origin, const ON_3dVector &first,
    const ON_3dVector &second, bool reflex)
{
    const double angle = first * second;
    auto from_first = second - angle * first;
    auto from_second = first - angle * second;
    if (!from_first.Unitize() || !from_second.Unitize())
	return nullptr;
    return guards.bounded({ON_Plane(origin, reflex ? from_first : -from_first),
	ON_Plane(origin, reflex ? from_second : -from_second)});
}

floor_node
drafted_cap_slab(const std::map<int, drafted_cap_wall> &walls, const std::vector<drafted_cap_corner> &corners,
    floor_guards guards, const ON_Plane &base, const ON_Plane &limit, bool cap)
{
    guards.box.push_back(base);
    guards.box.push_back(limit);
    const auto cylinder = [&](const ON_3dPoint &site, const ON_3dVector &axis, double radius) -> floor_node {
	const auto middle = site + ((base.Origin() - site) * axis) * axis;
	double start = -guards.span, end = guards.span;
	for (const auto &plane : guards.box) {
	    const double speed = plane.Normal() * axis;
	    if (NEAR_ZERO(speed, ON_SQRT_EPSILON))
		continue;
	    const double offset = radius * ON_CrossProduct(plane.Normal(), axis).Length();
	    const double station = (offset + brep_support_tol - plane.DistanceTo(middle)) / speed;
	    if (speed > 0.0)
		end = std::min(end, station);
	    else
		start = std::max(start, station);
	}
	if (end - start <= floor_recipe_tol)
	    return nullptr;
	return floor_primitive(CYLINDER, middle + start * axis, (end - start) * axis, radius);
    };
    const auto make_wall = [&](int index) -> floor_node {
	const auto &wall = walls.at(index);
	if (!cap)
	    return guards.bounded({wall.side});
	auto root = std::make_unique<csg_recipe_node>();
	if (!floor_add(*root, guards.bounded({wall.inset})) ||
	    !floor_add(*root, cylinder(wall.rail.Center(), wall.rail.Axis(), wall.rail.circle.Radius())))
	    return nullptr;
	return root;
    };
    auto stock = std::make_unique<csg_recipe_node>();
    std::set<int> joined;
    for (const auto &corner : corners) {
	if (corner.reflex.sample_count)
	    joined.insert({corner.first, corner.second});
    }
    std::vector<ON_Plane> base_planes;
    if (!cap) {
	for (const auto &[index, wall] : walls) {
	    if (!joined.count(index))
		base_planes.push_back(wall.side);
	}
    }
    if (!floor_add(*stock, guards.bounded(std::move(base_planes))))
	return nullptr;
    for (const auto &corner : corners) {
	if (!corner.reflex.sample_count)
	    continue;
	auto walls_union = std::make_unique<csg_recipe_node>();
	if (!floor_add(*walls_union, make_wall(corner.first)) || !floor_add(*walls_union, make_wall(corner.second)) ||
	    !floor_add(*stock, std::move(walls_union), CSG_BOOL_INTERSECT))
	    return nullptr;
    }
    if (cap) {
	for (const auto &wall : walls) {
	    if (!joined.count(wall.first) && !floor_add(*stock, make_wall(wall.first), CSG_BOOL_INTERSECT))
		return nullptr;
	}
    }
    for (const auto &corner : corners) {
	const bool reflex = corner.reflex.sample_count > 0;
	const auto &first = walls.at(corner.first);
	const auto &second = walls.at(corner.second);
	const auto site = cap ? corner.center : corner.upright.Center();
	const auto sector = [&]() {
	    return tangent_wedge(guards, site, (cap ? first.inset : first.side).Normal(),
		(cap ? second.inset : second.side).Normal(), reflex);
	};
	const double radius = corner.upright.circle.Radius();
	if (!reflex) {
	    auto roll = cap ? floor_primitive(SPHERE, site, ON_3dVector::ZeroVector, radius) :
		cylinder(site, corner.upright.Axis(), radius);
	    if (!floor_add(*stock, band_difference(sector(), std::move(roll)), CSG_BOOL_SUBTRACT))
		return nullptr;
	    continue;
	}
	auto fill = std::make_unique<csg_recipe_node>();
	const auto &fit = corner.reflex;
	if (!floor_add(*fill, band_difference(sector(), cap ? cylinder(site, fit.axis, fit.ring_radius) :
		cylinder(site, corner.upright.Axis(), radius))))
	    return nullptr;
	if (cap) {
	    auto torus = std::make_unique<csg_recipe_node>();
	    if (!floor_add(*torus, sector()) || !floor_add(*torus,
		    floor_primitive(TORUS, site, fit.axis, fit.ring_radius, fit.tube_radius), CSG_BOOL_INTERSECT) ||
		!floor_add(*fill, std::move(torus)))
		return nullptr;
	}
	auto patch = std::make_unique<csg_recipe_node>();
	if (!floor_add(*patch, std::move(fill)) || !floor_add(*patch, make_wall(corner.first), CSG_BOOL_SUBTRACT) ||
	    !floor_add(*patch, make_wall(corner.second), CSG_BOOL_SUBTRACT) || !floor_add(*stock, std::move(patch)))
	    return nullptr;
    }
    return stock;
}
}

static floor_node
drafted_cap_recipe(const ON_Brep &part, double deviation, double &peak, struct bu_vls *msgs, ON_Plane *partition)
{
    const floor_topology topology(part);
    for (int cap = 0; cap < part.m_F.Count(); ++cap) {
	ON_Plane top, bottom;
	if (topology.types[cap] != SURFACE_PLANE || part.m_F[cap].LoopCount() != 1 ||
	    !outward_support_plane(top, part.m_F[cap]))
	    continue;
	std::map<int, drafted_cap_wall> walls;
	std::vector<drafted_cap_corner> corners;
	double radius = 0.0, draft = 0.0;
	int lower = -1;
	csg_face_partition plan;
	const auto closed = !partition && drafted_cap_layout(walls, corners, bottom, radius, draft, lower,
	    topology, cap, top, deviation, nullptr);
	floor_node mounts;
	if (!closed) {
	    walls.clear();
	    corners.clear();
	    if (!drafted_cap_layout(walls, corners, bottom, radius, draft, lower, topology, cap, top, deviation, &plan))
		continue;
	    if (!partition) {
		std::map<int, ON_Plane> sides;
		for (const auto &[index, wall] : walls)
		    sides.emplace(index, wall.side);
		std::set<int> shell_faces = plan.cut_faces;
		shell_faces.insert(plan.outside_faces.begin(), plan.outside_faces.end());
		mounts = brep_csg::drafted_mounts(bottom, lower, topology, shell_faces, sides, top, deviation, msgs);
		if (!mounts)
		    continue;
	    }
	}
	const auto &up = top.Normal();
	const bool mounted = static_cast<bool>(mounts);
	const auto split = top.Origin() - (1.0 - draft) * radius * up;
	drafted_shell_layout witness;
	witness.frame = top;
	witness.levels = {top.DistanceTo(bottom.Origin()), 0.0};
	witness.guards = bounded_recipe_guards(part, top);
	ON_3dPoint corners_box[8];
	if (!part.BoundingBox().GetCorners(corners_box))
	    continue;
	for (auto &plane : witness.guards.box) {
	    const auto normal = plane.Normal();
	    double extent = -std::numeric_limits<double>::infinity();
	    for (const auto &corner : corners_box)
		extent = std::max(extent, (corner - top.Origin()) * normal);
	    plane = ON_Plane(top.Origin() + (extent + deviation + brep_support_tol) * normal, normal);
	}
	if (mounts) {
	    for (const auto &corner : corners_box)
		witness.levels.front() = std::min(witness.levels.front(), top.DistanceTo(corner));
	}
	auto shell = std::make_unique<csg_recipe_node>();
	if (!floor_add(*shell, drafted_cap_slab(walls, corners, witness.guards, bottom, ON_Plane(split, up), false)) ||
	    !floor_add(*shell, drafted_cap_slab(walls, corners, witness.guards, top, ON_Plane(split, -up), true)))
	    continue;
	if (mounts && !floor_add(*shell, std::move(mounts)))
	    continue;
	peak = 0.0;
	for (const auto &corner : corners)
	    peak = std::max(peak, corner.reflex.peak);
	if (check_drafted_shell(peak, *shell, part, deviation, witness, cap, lower, msgs, partition ? &plan : nullptr, mounted)) {
	    shell->localize_cutters = mounted;
	    if (partition)
		*partition = plan.plane;
	    else if (msgs)
		bu_vls_printf(msgs, "Approximated %s (sampled maximum %.9g mm)\n", mounted ?
		    "a drafted housing with rounded mounts" : "a closed drafted cap with reflex rolls", peak);
	    return shell;
	}
    }
    return nullptr;
}

static bool
try_drafted_cap(struct bu_vls *msgs, struct subbrep_island_data &island, int role, double deviation)
{
    if (deviation <= 0.0 || island.island_loops_cnt != island.island_faces_cnt)
	return false;
    std::unique_ptr<ON_Brep> part(subbrep_make_brep_from_loops(island.brep,
	island.island_loops, island.island_loops_cnt, island.fil, island.fil_cnt));
    if (!part || part->m_F.Count() != island.island_faces_cnt || !part->IsValid() || !part->IsSolid())
	return false;
    if (role == -1)
	part->Flip();
    double peak = 0.0;
    auto root = drafted_cap_recipe(*part, deviation, peak, msgs);
    if (!root)
	return false;
    replace_nested_nucleus(island, std::move(root), role == -1 ? CSG_BOOL_SUBTRACT : CSG_BOOL_UNION);
    return true;
}

namespace {
struct tangent_envelope_rail {
    int face;
    ON_Cylinder cylinder;
    std::vector<int> walls;
};

struct tangent_envelope_layout {
    std::map<int, ON_Plane> planes;
    std::vector<int> caps;
    std::vector<tangent_envelope_rail> reflex, convex;
};

bool
match_tangent_envelope(tangent_envelope_layout &layout, const floor_topology &topology)
{
    constexpr size_t rails_per_side = 2;
    constexpr size_t wall_count = 2 * rails_per_side;
    constexpr size_t cap_count = 2;
    constexpr size_t transition_rails = 2;
    for (int index = 0; index < topology.part.m_F.Count(); ++index) {
	if (topology.types[index] != SURFACE_PLANE)
	    continue;
	ON_Plane plane;
	if (!outward_support_plane(plane, topology.part.m_F[index]))
	    return false;
	layout.planes.emplace(index, plane);
    }
    if (layout.planes.size() != wall_count + cap_count)
	return false;

    std::vector<int> transition;
    int blend = -1;
    for (int index = 0; index < topology.part.m_F.Count(); ++index) {
	if (topology.types[index] == SURFACE_PLANE)
	    continue;
	tangent_envelope_rail rail{index, ON_Cylinder(), {}};
	if (!topology.part.m_F[index].IsCylinder(&rail.cylinder, brep_support_tol)) {
	    if (blend >= 0 || (topology.types[index] != SURFACE_TORUS && topology.types[index] != SURFACE_GENERAL))
		return false;
	    blend = index;
	    continue;
	}
	std::vector<int> inside, outside;
	for (int wall : topology.mates(index, SURFACE_PLANE)) {
	    auto plane = layout.planes.at(wall);
	    if (floor_cylinder_tangent(rail.cylinder, plane))
		inside.push_back(wall);
	    plane.Flip();
	    if (floor_cylinder_tangent(rail.cylinder, plane))
		outside.push_back(wall);
	}
	if (inside.size() == 2 && outside.empty()) {
	    rail.walls = std::move(inside);
	    layout.convex.push_back(std::move(rail));
	} else if (outside.size() == 2 && inside.empty()) {
	    rail.walls = std::move(outside);
	    layout.reflex.push_back(std::move(rail));
	} else {
	    transition.push_back(index);
	}
    }
    if (layout.reflex.size() != rails_per_side || layout.convex.size() != rails_per_side ||
	transition.size() != transition_rails || blend < 0)
	return false;

    const double radius = layout.reflex.front().cylinder.circle.Radius();
    std::set<int> reflex_walls, convex_walls;
    for (const auto &rail : layout.reflex) {
	if (!NEAR_EQUAL(rail.cylinder.circle.Radius(), radius, floor_recipe_tol))
	    return false;
	reflex_walls.insert(rail.walls.begin(), rail.walls.end());
    }
    for (const auto &rail : layout.convex) {
	if (!NEAR_EQUAL(rail.cylinder.circle.Radius(), radius, floor_recipe_tol) ||
	    std::count_if(rail.walls.begin(), rail.walls.end(), [&](int wall) {
		const auto &first = layout.reflex.front().walls;
		return std::find(first.begin(), first.end(), wall) != first.end();
	    }) != 1)
	    return false;
	convex_walls.insert(rail.walls.begin(), rail.walls.end());
    }
    if (reflex_walls.size() != wall_count || convex_walls != reflex_walls)
	return false;
    for (const auto &entry : layout.planes) {
	if (!reflex_walls.count(entry.first))
	    layout.caps.push_back(entry.first);
    }
    std::set<int> blend_mates(transition.begin(), transition.end());
    for (const auto &rail : layout.convex)
	blend_mates.insert(rail.face);
    if (topology.links[blend] != blend_mates)
	return false;
    std::set<int> joined_reflex, joined_convex;
    for (int index : transition) {
	const auto &links = topology.links[index];
	const auto planes = topology.mates(index, SURFACE_PLANE);
	if (links.size() != 4 || planes.size() != 1 || !links.count(blend))
	    return false;
	for (const auto &rail : layout.reflex) {
	    if (links.count(rail.face) && std::find(rail.walls.begin(), rail.walls.end(), planes.front()) != rail.walls.end())
		joined_reflex.insert(rail.face);
	}
	for (const auto &rail : layout.convex) {
	    if (links.count(rail.face))
		joined_convex.insert(rail.face);
	}
    }
    return joined_reflex.size() == rails_per_side && joined_convex.size() == 1;
}

floor_node
tangent_envelope_corner(const ON_Brep &part, double deviation, double &peak, struct bu_vls *msgs)
{
    const floor_topology topology(part);
    tangent_envelope_layout layout;
    if (!match_tangent_envelope(layout, topology))
	return nullptr;
    const ON_Plane frame(part.BoundingBox().Center(), layout.reflex.front().cylinder.Axis());
    const auto guards = bounded_recipe_guards(part, frame);
    const auto cut = [&](const tangent_envelope_rail &rail, bool reflex) {
	const auto &cylinder = rail.cylinder;
	const auto &first = layout.planes.at(rail.walls.front());
	const auto &second = layout.planes.at(rail.walls.back());
	return band_difference(tangent_wedge(guards, cylinder.Center(), first.Normal(), second.Normal(), reflex),
	    guards.cylinder(cylinder.Center(), cylinder.Axis(), cylinder.circle.Radius(), frame.Origin()));
    };
    auto stock = std::make_unique<csg_recipe_node>();
    if (!floor_add(*stock, guards.bounded({layout.planes.at(layout.caps.front()), layout.planes.at(layout.caps.back())})))
	return nullptr;
    for (const auto &rail : layout.reflex) {
	auto wall = std::make_unique<csg_recipe_node>();
	if (!floor_add(*wall, guards.bounded({layout.planes.at(rail.walls.front())})) ||
	    !floor_add(*wall, guards.bounded({layout.planes.at(rail.walls.back())})) ||
	    !floor_add(*wall, cut(rail, true)) || !floor_add(*stock, std::move(wall), CSG_BOOL_INTERSECT))
	    return nullptr;
    }
    auto overlap = std::make_unique<csg_recipe_node>();
    if (!floor_add(*overlap, cut(layout.convex.front(), false)) ||
	!floor_add(*overlap, cut(layout.convex.back(), false), CSG_BOOL_INTERSECT) ||
	!floor_add(*stock, std::move(overlap), CSG_BOOL_SUBTRACT))
	return nullptr;

    drafted_shell_layout witness;
    witness.frame = frame;
    witness.guards.span = guards.span;
    witness.levels.front() = -guards.span;
    witness.levels.back() = guards.span;
    return check_drafted_shell(peak, *stock, part, deviation, witness, layout.caps.front(), layout.caps.back(), msgs) ?
	std::move(stock) : nullptr;
}
}

static struct subbrep_island_data *
recognize_tangent_envelopes(const ON_Brep &part, int &next_id, double deviation, struct bu_vls *msgs)
{
    constexpr int corner_faces = 13;
    if (part.m_F.Count() < corner_faces || part.m_F.Count() % corner_faces)
	return nullptr;
    ON_SimpleArray<ON_Brep *> separated;
    part.GetConnectedComponents(separated, false);
    std::vector<std::unique_ptr<ON_Brep>> pieces;
    for (int index = 0; index < separated.Count(); ++index)
	pieces.emplace_back(separated[index]);
    if (!pieces.empty() && separated.Count() != part.m_F.Count() / corner_faces)
	return nullptr;
    auto root = std::make_unique<csg_recipe_node>();
    double peak = 0.0;
    const auto add_corner = [&](const ON_Brep &piece) {
	return piece.m_F.Count() == corner_faces && piece.IsValid() && piece.IsSolid() &&
	    floor_add(*root, tangent_envelope_corner(piece, deviation, peak, msgs));
    };
    if (pieces.empty() ? !add_corner(part) :
	std::any_of(pieces.begin(), pieces.end(), [&](const auto &piece) { return !piece || !add_corner(*piece); }))
	return nullptr;
    if (msgs)
	bu_vls_printf(msgs, "Approximated %zu tangent-envelope corners (sampled maximum %.9g mm)\n",
	    root->children.size(), peak);
    return make_nested_partition_recipe(part, std::move(root), next_id);
}

static floor_node
torus_corner_patch(const torus_corner_window &window, const torus_corner_fit &fit,
    const torus_face_fit &lower, const torus_face_fit &upper)
{
    const auto axis = window.frame.zaxis;
    const auto base = window.frame.Origin();
    const auto cone_top = fit.cone_base + fit.cone_height;
    const double lower_span = (fit.cone_base - base) * axis;
    const double upper_span = window.bounds.Max().z - (cone_top - base) * axis;
    if (lower_span <= brep_support_tol || upper_span <= brep_support_tol)
	return nullptr;
    auto mask = sweep_window_box(window.bounds, window.frame);
    if (!mask)
	return nullptr;

    auto clipped_roll = std::make_unique<csg_recipe_node>();
    floor_add(*clipped_roll, floor_primitive(TORUS, lower.center, axis, lower.ring_radius, lower.tube_radius));
    floor_add(*clipped_roll, floor_primitive(CYLINDER, base, lower_span * axis, window.bounds.Max().x), CSG_BOOL_INTERSECT);
    auto upper_roll = std::make_unique<csg_recipe_node>();
    floor_add(*upper_roll, floor_primitive(CYLINDER, cone_top, upper_span * axis, upper.ring_radius));
    floor_add(*upper_roll, floor_primitive(TORUS, upper.center, axis, upper.ring_radius, upper.tube_radius), CSG_BOOL_SUBTRACT);
    auto cone = floor_primitive(CONE, fit.cone_base, axis, fit.base_radius, fit.top_radius);
    cone->params.height = fit.cone_height.Length();
    auto stack = std::make_unique<csg_recipe_node>();
    floor_add(*stack, floor_primitive(CYLINDER, base, lower_span * axis, lower.ring_radius));
    floor_add(*stack, std::move(clipped_roll));
    floor_add(*stack, std::move(cone));
    floor_add(*stack, std::move(upper_roll));
    auto patch = std::make_unique<csg_recipe_node>();
    floor_add(*patch, std::move(stack));
    floor_add(*patch, std::move(mask), CSG_BOOL_INTERSECT);
    return patch;
}

static size_t
append_torus_corner_windows(struct bu_vls *msgs, csg_recipe_node &remainder, csg_recipe_node &root,
    const ON_Brep &part, double max_deviation_mm)
{
    std::vector<surface_t> types;
    std::vector<torus_seam_fit> seamed(part.m_F.Count());
    types.reserve(part.m_F.Count());
    for (int index = 0; index < part.m_F.Count(); ++index) {
	const auto &face = part.m_F[index];
	types.push_back(GetSurfaceType(face.SurfaceOf()));
	if (types.back() == SURFACE_GENERAL && face.OuterLoop() && face.OuterLoop()->TrimCount() == 4)
	    fit_torus_face(nullptr, seamed[index], face);
    }
    std::vector<ON_BoundingBox> accepted;
    visit_torus_corners(part, types, seamed, [&](int index, const auto &rolls, const auto &,
	const auto &planes, const auto &fit, double peak) {
	if (peak > max_deviation_mm)
	    return;
	torus_corner_window window;
	std::vector<int> unresolved;
	if (!make_torus_corner_window(window, part, index, rolls, planes, seamed, fit) ||
	    !torus_corner_unresolved(unresolved, window, part) || !unresolved.empty())
	    return;
	ON_Xform to_world;
	if (!to_world.ChangeBasis(window.frame, ON_xy_plane))
	    return;
	auto bounds = window.bounds;
	if (!bounds.Transform(to_world) || std::any_of(accepted.begin(), accepted.end(),
		[&](const auto &other) { return !bounds.IsDisjoint(other); }))
	    return;
	auto patch = torus_corner_patch(window, fit, seamed[rolls[0]].fit, seamed[rolls[1]].fit);
	auto removal = sweep_window_box(window.bounds, window.frame);
	if (!patch || !removal)
	    return;
	floor_add(remainder, std::move(removal), CSG_BOOL_SUBTRACT);
	floor_add(root, std::move(patch));
	accepted.push_back(bounds);
	if (msgs)
	    bu_vls_printf(msgs, "Approximated torus-cone corner at local face %d (sampled maximum %.9g mm)\n", index, peak);
    });
    return accepted.size();
}

struct corrugation_rail {
    ON_Cylinder cylinder;
    bool convex = false;
    std::map<int, const ON_BrepEdge *> joins;
};

static bool
read_corrugation_rail(corrugation_rail &rail, const ON_BrepFace &face)
{
    if (face.LoopCount() != 1 || !face.IsCylinder(&rail.cylinder, floor_recipe_tol))
	return false;
    ON_3dPoint point;
    ON_3dVector normal;
    if (!face.EvNormal(face.Domain(0).Mid(), face.Domain(1).Mid(), point, normal))
	return false;
    const auto offset = point - rail.cylinder.Center();
    const auto axis = rail.cylinder.Axis();
    const auto radial = (offset - (offset * axis) * axis).UnitVector();
    if (radial.IsTiny() || !band_parallel(radial, normal))
	return false;
    rail.convex = (radial * normal > 0.0) != face.m_bRev;
    return true;
}

static bool
corrugation_tangent_edge(const corrugation_rail &first, const corrugation_rail &second, const ON_BrepEdge &edge)
{
    const auto axis = first.cylinder.Axis();
    if (first.convex == second.convex || !band_parallel(axis, second.cylinder.Axis()) || !edge.IsLinear(floor_recipe_tol))
	return false;
    const auto centers = second.cylinder.Center() - first.cylinder.Center();
    const auto radial = centers - (centers * axis) * axis;
    const double radius = first.cylinder.circle.Radius();
    if (!NEAR_EQUAL(radial.Length(), radius + second.cylinder.circle.Radius(), floor_recipe_tol))
	return false;
    const auto tangent = first.cylinder.Center() + radius * radial.UnitVector();
    return ON_CrossProduct(edge.PointAtStart() - tangent, axis).Length() <= floor_recipe_tol &&
	ON_CrossProduct(edge.PointAtEnd() - tangent, axis).Length() <= floor_recipe_tol;
}

static bool
corrugation_chain(std::vector<int> &chain, ON_Plane &frame, const std::map<int, corrugation_rail> &rails,
    int groove, int first, int last)
{
    const auto &seed = rails.at(first).cylinder;
    const auto axis = seed.Axis();
    const auto delta = rails.at(last).cylinder.Center() - seed.Center();
    const auto across = (delta - (delta * axis) * axis).UnitVector();
    const auto offset = rails.at(groove).cylinder.Center() - seed.Center();
    const auto up = (offset - (offset * axis) * axis - (offset * across) * across).UnitVector();
    frame = ON_Plane(seed.Center(), across, up);
    if (!frame.IsValid())
	return false;
    const auto site = [&](int index) { return rails.at(index).cylinder.Center() - frame.Origin(); };
    const double groove_height = site(groove) * up;
    if (groove_height <= floor_recipe_tol || !NEAR_ZERO(site(last) * up, floor_recipe_tol))
	return false;
    const double groove_station = site(groove) * across;
    if (groove_station <= floor_recipe_tol || groove_station >= site(last) * across - floor_recipe_tol)
	return false;

    std::set<int> selected{first, groove, last};
    chain = {first, groove, last};
    for (size_t position = 0; position < chain.size(); ++position) {
	for (const auto &join : rails.at(chain[position]).joins) {
	    const auto &neighbor = rails.at(join.first);
	    const double height = neighbor.convex ? 0.0 : groove_height;
	    if (NEAR_EQUAL(site(join.first) * up, height, floor_recipe_tol) && selected.insert(join.first).second)
		chain.push_back(join.first);
	}
    }
    std::sort(chain.begin(), chain.end(), [&](int left, int right) { return site(left) * across < site(right) * across; });
    if (!rails.at(chain.front()).convex || !rails.at(chain.back()).convex)
	return false;
    for (size_t position = 1; position < chain.size(); ++position)
	if (!rails.at(chain[position - 1]).joins.count(chain[position]))
	    return false;
    return true;
}

struct corrugation_roll {
    int face = -1;
    ON_Torus torus;
};

struct corrugation_end {
    std::vector<corrugation_roll> rolls;
    double radius = 0.0;
};

static bool
corrugation_roll_rim(const ON_BrepEdge &edge, const ON_3dPoint &site, const ON_3dVector &axis, double radius)
{
    ON_Arc arc;
    return partition_edge_arc(arc, edge) && arc.Center().DistanceTo(site) <= floor_recipe_tol &&
	band_parallel(arc.plane.Normal(), axis) && NEAR_EQUAL(arc.Radius(), radius, floor_recipe_tol);
}

static bool
corrugation_end_rolls(corrugation_end &end, std::set<int> &seams, const ON_Brep &part,
    const std::map<int, corrugation_rail> &rails, const std::vector<int> &chain,
    const ON_Plane &frame, double station, const ON_3dVector &outward)
{
    const auto &axis = frame.zaxis;
    for (int index : chain) {
	const auto &rail = rails.at(index);
	const auto &face = part.m_F[index];
	const auto *loop = face.OuterLoop();
	const auto base = rail.cylinder.Center();
	const auto site = base + (station - (base - frame.Origin()) * axis) * axis;
	corrugation_roll roll;
	for (int trim_index = 0; trim_index < loop->TrimCount(); ++trim_index) {
	    const auto *trim = loop->Trim(trim_index);
	    const auto *edge = trim->Edge();
	    if (!edge || edge->TrimCount() != 2 ||
		!corrugation_roll_rim(*edge, site, axis, rail.cylinder.circle.Radius()))
		continue;
	    const auto *neighbor = edge->Trim(edge->Trim(0) == trim ? 1 : 0)->Face();
	    if (!neighbor || neighbor == &face || neighbor->LoopCount() != 1 || roll.face >= 0 ||
		!neighbor->IsTorus(&roll.torus, floor_recipe_tol) || !band_parallel(roll.torus.Axis(), axis) ||
		roll.torus.Center().DistanceTo(site) > floor_recipe_tol)
		return false;
	    const double tube = roll.torus.MinorRadius();
	    const double ring = roll.torus.MajorRadius();
	    if (tube <= brep_support_tol || ring <= tube ||
		!NEAR_EQUAL(ring + (rail.convex ? tube : -tube), rail.cylinder.circle.Radius(), floor_recipe_tol))
		return false;
	    if (end.rolls.empty())
		end.radius = tube;
	    else if (!NEAR_EQUAL(tube, end.radius, floor_recipe_tol))
		return false;
	    const auto cap = site + tube * outward;
	    const auto *roll_loop = neighbor->OuterLoop();
	    bool meets_cap = false;
	    for (int rim_index = 0; rim_index < roll_loop->TrimCount(); ++rim_index) {
		const auto *rim = roll_loop->Trim(rim_index);
		const auto *lip = rim->Edge();
		if (!lip || lip->TrimCount() != 2 || !corrugation_roll_rim(*lip, cap, axis, ring))
		    continue;
		const auto *terminal = lip->Trim(lip->Trim(0) == rim ? 1 : 0)->Face();
		ON_Plane plane;
		if (terminal && terminal != neighbor && terminal->IsPlanar(&plane, floor_recipe_tol) &&
		    band_parallel(plane.Normal(), axis) && fabs(plane.DistanceTo(cap)) <= floor_recipe_tol)
		    meets_cap = true;
	    }
	    if (!meets_cap)
		return false;
	    roll.face = neighbor->m_face_index;
	    seams.insert(edge->m_edge_index);
	}
	if (roll.face < 0)
	    return false;
	if (!end.rolls.empty()) {
	    const auto &last = end.rolls.back();
	    const auto normal = ON_CrossProduct(axis, site - last.torus.Center()).UnitVector();
	    const auto tangent = ON_Plane(site, normal);
	    bool mated = false;
	    const auto *roll_loop = part.m_F[roll.face].OuterLoop();
	    for (int rim_index = 0; rim_index < roll_loop->TrimCount(); ++rim_index) {
		const auto *rim = roll_loop->Trim(rim_index);
		const auto *edge = rim->Edge();
		if (!edge || edge->TrimCount() != 2 || edge->Trim(edge->Trim(0) == rim ? 1 : 0)->Face()->m_face_index != last.face)
		    continue;
		if (mated || !edge->IsInPlane(tangent, floor_recipe_tol))
		    return false;
		seams.insert(edge->m_edge_index);
		mated = true;
	    }
	    if (!mated)
		return false;
	}
	end.rolls.push_back(std::move(roll));
    }
    return true;
}

static floor_node
corrugation_support(const corrugation_rail &rail, size_t position, const ON_Plane &frame,
    const floor_guards &guards, const ON_Interval &stations, const std::array<corrugation_end, 2> &ends)
{
    const auto axis = frame.zaxis;
    const auto site = rail.cylinder.Center();
    const auto base = site + (stations.Min() - (site - frame.Origin()) * axis) * axis;
    auto support = std::make_unique<csg_recipe_node>();
    floor_add(*support, floor_primitive(CYLINDER, base, stations.Length() * axis, rail.cylinder.circle.Radius()));
    for (size_t side = 0; side < ends.size(); ++side) {
	const auto &end = ends[side];
	if (end.rolls.empty())
	    continue;
	const auto &roll = end.rolls[position].torus;
	const auto start = roll.Center();
	const auto outward = side == 0 ? -axis : axis;
	auto disc = std::make_unique<csg_recipe_node>();
	floor_add(*disc, floor_primitive(CYLINDER, start, roll.MinorRadius() * outward, roll.MajorRadius()));
	floor_add(*disc, floor_primitive(TORUS, start, axis, roll.MajorRadius(), roll.MinorRadius()),
	    rail.convex ? CSG_BOOL_UNION : CSG_BOOL_SUBTRACT);
	auto half = std::make_unique<csg_recipe_node>();
	if (!floor_add(*half, guards.bounded({ON_Plane(start, -outward)})) ||
	    !floor_add(*half, std::move(disc), CSG_BOOL_INTERSECT))
	    return nullptr;
	floor_add(*support, std::move(half));
    }
    return support;
}

static floor_node
corrugation_sectors(const std::map<int, corrugation_rail> &rails, const std::vector<int> &chain,
    const ON_Plane &frame, const floor_guards &guards, const ON_Interval &stations,
    const std::array<corrugation_end, 2> &ends)
{
    auto root = std::make_unique<csg_recipe_node>();
    const auto at = [&](size_t offset) { return rails.at(chain[offset]).cylinder.Center(); };
    for (size_t position = 0; position < chain.size(); ++position) {
	const auto &rail = rails.at(chain[position]);
	const auto site = at(position);
	std::vector<ON_Plane> limits;
	if (position > 0)
	    limits.push_back(floor_halfspace(site, ON_CrossProduct(frame.zaxis, site - at(position - 1)).UnitVector(), site + frame.xaxis));
	if (position + 1 < chain.size())
	    limits.push_back(floor_halfspace(site, ON_CrossProduct(frame.zaxis, at(position + 1) - site).UnitVector(), site - frame.xaxis));
	auto sector = std::make_unique<csg_recipe_node>();
	if (!floor_add(*sector, guards.bounded(std::move(limits))) ||
	    !floor_add(*sector, corrugation_support(rail, position, frame, guards, stations, ends),
		rail.convex ? CSG_BOOL_INTERSECT : CSG_BOOL_SUBTRACT))
	    return nullptr;
	floor_add(*root, std::move(sector));
    }
    return root;
}

static floor_node
corrugation_window(const ON_Brep &part, const std::map<int, corrugation_rail> &rails, const std::vector<int> &chain,
    const ON_Plane &frame, floor_node &mask, double &peak, double deviation, bool rolled)
{
    ON_Xform to_local;
    if (!to_local.ChangeBasis(ON_xy_plane, frame))
	return nullptr;
    const auto center = [&](size_t position) { return to_local * rails.at(chain[position]).cylinder.Center(); };
    const auto radius = [&](size_t position) { return rails.at(chain[position]).cylinder.circle.Radius(); };
    double deepest = DBL_MAX;
    double highest = -DBL_MAX;
    double groove_center = DBL_MAX;
    ON_Interval stations(-DBL_MAX, DBL_MAX);
    std::set<int> seams;
    for (size_t position = 0; position < chain.size(); ++position) {
	if (rails.at(chain[position]).convex)
	    highest = std::max(highest, center(position).y + radius(position));
	else {
	    deepest = std::min(deepest, center(position).y - radius(position));
	    groove_center = std::min(groove_center, center(position).y);
	}
	if (position == 0)
	    continue;
	const auto &edge = *rails.at(chain[position - 1]).joins.at(chain[position]);
	seams.insert(edge.m_edge_index);
	double start = (to_local * edge.PointAtStart()).z;
	double end = (to_local * edge.PointAtEnd()).z;
	if (!stations.Intersection(ON_Interval(std::min(start, end), std::max(start, end))))
	    return nullptr;
    }
    const double margin = sweep_window_overlap;
    if (deepest <= 2.0 * margin || highest + margin >= groove_center ||
	stations.Length() <= 2.0 * margin || center(chain.size() - 1).x - center(0).x <= 2.0 * margin)
	return nullptr;
    std::array<corrugation_end, 2> ends;
    std::set<int> selected(chain.begin(), chain.end());
    if (rolled) {
	if (!corrugation_end_rolls(ends[0], seams, part, rails, chain, frame, stations.Min(), -frame.zaxis) ||
	    !corrugation_end_rolls(ends[1], seams, part, rails, chain, frame, stations.Max(), frame.zaxis))
	    return nullptr;
	for (const auto &end : ends) {
	    if (end.radius <= 2.0 * margin)
		return nullptr;
	    for (const auto &roll : end.rolls)
		if (!selected.insert(roll.face).second)
		    return nullptr;
	}
    }
    const ON_BoundingBox box(ON_3dPoint(center(0).x + margin, deepest / 2.0, stations.Min() - ends[0].radius + margin),
	ON_3dPoint(center(chain.size() - 1).x - margin, highest + margin, stations.Max() + ends[1].radius - margin));
    for (int index = 0; index < part.m_F.Count(); ++index) {
	const auto &face = part.m_F[index];
	if (!selected.count(index)) {
	    ON_BoundingBox hull;
	    if (!partition_support_hull(hull, *face.SurfaceOf(), face.OuterLoop()->m_pbox, to_local) || !box.IsDisjoint(hull))
		return nullptr;
	    continue;
	}
	const auto *loop = face.OuterLoop();
	for (int trim = 0; trim < loop->TrimCount(); ++trim) {
	    const auto *edge = loop->Trim(trim)->Edge();
	    ON_BoundingBox hull;
	    if (!edge || (!seams.count(edge->m_edge_index) &&
		    (!projected_edge_bounds(hull, *edge, to_local) || !box.IsDisjoint(hull))))
		return nullptr;
	}
    }

    const auto guards = sweep_window_guards(box, frame);
    mask = guards.bounded({});
    if (!mask)
	return nullptr;
    auto root = corrugation_sectors(rails, chain, frame, guards, stations, ends);
    if (!root)
	return nullptr;

    constexpr int sample_grid = 25;
    const rail_profiles profiles;
    const auto contains = [&](const ON_3dPoint &point) { return rounded_end_contains(*root, profiles, point); };
    peak = 0.0;
    for (int index : selected) {
	const auto &face = part.m_F[index];
	std::vector<trimmed_face_sample> samples;
	if (!sample_trimmed_face(samples, face, sample_grid))
	    return nullptr;
	bool checked = false;
	for (const auto &sample : samples) {
	    const auto normal = face.m_bRev ? -sample.normal : sample.normal;
	    const auto inside = sample.position - deviation * normal;
	    const auto outside = sample.position + deviation * normal;
	    if (!box.IsPointIn(to_local * inside, true) || !box.IsPointIn(to_local * outside, true))
		continue;
	    if (!contains(inside) || contains(outside))
		return nullptr;
	    peak = std::max(peak, sampled_boundary_offset(contains, sample.position, normal, -deviation, deviation));
	    checked = true;
	}
	if (!checked)
	    return nullptr;
    }
    return root;
}

constexpr double CORRUGATION_CUT_CLEARANCE = 4.0 * brep_support_tol;

static bool
partition_ranges(std::vector<ON_Interval> &ranges, const ON_Brep &part, const ON_Plane &axis)
{
    ranges.resize(part.m_F.Count());
    for (int index = 0; index < part.m_F.Count(); ++index)
	if (!partition_face_range(ranges[index], part.m_F[index], axis))
	    return false;
    return true;
}

static bool
partition_wall_cut(csg_face_partition &cut, const ON_Brep &part, const ON_Plane &axis,
    const std::vector<ON_Interval> &ranges, double station, bool keep_higher)
{
    const auto &direction = axis.Normal();
    cut = {ON_Plane(axis.Origin() + station * direction, keep_higher ? direction : -direction), {}, {}};
    for (int index = 0; index < part.m_F.Count(); ++index) {
	const auto &range = ranges[index];
	const bool above = range.Min() > station + brep_support_tol;
	const bool below = range.Max() < station - brep_support_tol;
	if (above || below) {
	    if (keep_higher ? below : above)
		cut.outside_faces.insert(index);
	    continue;
	}
	const auto &face = part.m_F[index];
	ON_Plane plane;
	ON_Cylinder cylinder;
	const bool wall = (face.IsPlanar(&plane, floor_recipe_tol) && plane.Normal().IsPerpendicularTo(direction, ON_SQRT_EPSILON)) ||
	    (face.IsCylinder(&cylinder, floor_recipe_tol) && band_parallel(cylinder.Axis(), direction));
	if (!wall || partition_face_boundary(face, cut.plane) != PARTITION_CROSSES)
	    return false;
	cut.cut_faces.insert(index);
    }
    return !cut.cut_faces.empty() && !cut.outside_faces.empty();
}

static bool
split_corrugation_base(std::unique_ptr<ON_Brep> &base, std::unique_ptr<ON_Brep> &remainder,
    const ON_Brep &part, const ON_Plane &frame)
{
    const ON_Plane upward(frame.Origin(), frame.yaxis);
    std::vector<ON_Interval> elevations;
    if (!partition_ranges(elevations, part, upward))
	return false;
    double bottom = DBL_MAX;
    for (const auto &range : elevations)
	bottom = std::min(bottom, range.Min());
    double ceiling = -CORRUGATION_CUT_CLEARANCE;
    bool has_bottom = false;
    for (const auto &range : elevations) {
	if (range.Min() > bottom + brep_support_tol)
	    ceiling = std::min(ceiling, range.Min());
	if (range.Max() > bottom + brep_support_tol)
	    ceiling = std::min(ceiling, range.Max());
	else
	    has_bottom = true;
    }
    if (!has_bottom || ceiling - bottom <= 2.0 * CORRUGATION_CUT_CLEARANCE)
	return false;

    csg_face_partition cut;
    if (!partition_wall_cut(cut, part, upward, elevations, ceiling - CORRUGATION_CUT_CLEARANCE, false))
	return false;
    std::set<int> faces;
    for (int index = 0; index < part.m_F.Count(); ++index)
	faces.insert(index);
    std::vector<std::unique_ptr<ON_Brep>> upper;
    if (!csg_partition_outer_faces(base, upper, part, faces, {cut}, nullptr))
	return false;
    remainder = std::move(upper.front());
    return true;
}

static bool
split_corrugation_shoulder_center(std::unique_ptr<ON_Brep> &center, std::vector<std::unique_ptr<ON_Brep>> &ends,
    const ON_Brep &shoulder, const ON_Plane &frame)
{
    const ON_Plane across(frame.Origin(), frame.xaxis);
    std::vector<ON_Interval> ranges;
    if (!partition_ranges(ranges, shoulder, across))
	return false;
    ON_Interval width;
    for (const auto &range : ranges)
	width.Union(range);
    if (!width.IsIncreasing())
	return false;

    std::set<int> faces;
    double first_end = width.Min();
    double last_end = width.Max();
    bool first_roll = false, last_roll = false;
    for (int index = 0; index < shoulder.m_F.Count(); ++index) {
	faces.insert(index);
	const auto &face = shoulder.m_F[index];
	if (face.IsPlanar(nullptr, floor_recipe_tol))
	    continue;
	const bool torus = face.IsTorus(nullptr, floor_recipe_tol);
	if (!torus && !face.IsCylinder(nullptr, floor_recipe_tol))
	    return false;
	const auto &range = ranges[index];
	if (range.Max() < width.Mid()) {
	    first_end = std::max(first_end, range.Max());
	    first_roll |= torus;
	} else if (range.Min() > width.Mid()) {
	    last_end = std::min(last_end, range.Min());
	    last_roll |= torus;
	} else {
	    return false;
	}
    }
    if (!first_roll || !last_roll || last_end - first_end <= 2.0 * CORRUGATION_CUT_CLEARANCE)
	return false;

    csg_face_partition first, last;
    if (!partition_wall_cut(first, shoulder, across, ranges, first_end + CORRUGATION_CUT_CLEARANCE, true) ||
	!partition_wall_cut(last, shoulder, across, ranges, last_end - CORRUGATION_CUT_CLEARANCE, false))
	return false;
    return csg_partition_outer_faces(center, ends, shoulder, faces, {first, last}, nullptr);
}

struct shoulder_end_layout {
    ON_Plane frame;
    ON_Interval height;
    std::array<double, 2> convex, concave, lip;
    double radius, convex_ring, concave_ring, shelf, limit;

    ON_3dPoint point(double across, double up, double along) const
    {
	return frame.Origin() + across * frame.xaxis + up * frame.yaxis + along * frame.zaxis;
    }

    floor_node box(double first, double last, double bottom, double top, double start, double stop) const
    {
	return sweep_window_box(ON_BoundingBox(ON_3dPoint(first, bottom, start), ON_3dPoint(last, top, stop)), frame);
    }
};

static bool
match_shoulder_end(shoulder_end_layout &layout, const ON_Brep &part, const ON_Plane &guide, bool first)
{
    const auto &up = guide.yaxis;
    const auto inward = first ? guide.xaxis : -guide.xaxis;
    const auto along = ON_CrossProduct(inward, up);
    std::vector<ON_Torus> exterior, interior;
    std::vector<ON_Plane> planes;
    for (int index = 0; index < part.m_F.Count(); ++index) {
	const auto &face = part.m_F[index];
	ON_Plane plane;
	ON_Torus torus;
	if (face.IsPlanar(&plane, floor_recipe_tol)) {
	    planes.push_back(plane);
	} else if (face.IsTorus(&torus, floor_recipe_tol)) {
	    if (band_parallel(torus.Axis(), up))
		exterior.push_back(torus);
	    else if (band_parallel(torus.Axis(), along))
		interior.push_back(torus);
	    else
		return false;
	} else if (!face.IsCylinder(nullptr, floor_recipe_tol)) {
	    return false;
	}
    }
    if (exterior.size() != 4 || interior.size() != 2)
	return false;
    std::sort(exterior.begin(), exterior.end(), [](const ON_Torus &left, const ON_Torus &right) {
	return left.MajorRadius() > right.MajorRadius();
    });
    const auto order = [&](const ON_Torus &left, const ON_Torus &right) { return (right.Center() - left.Center()) * along > 0.0; };
    std::sort(exterior.begin(), exterior.begin() + 2, order);
    std::sort(exterior.begin() + 2, exterior.end(), order);
    std::sort(interior.begin(), interior.end(), order);
    const auto &origin = exterior.front().Center();
    layout.frame = ON_Plane(origin, inward, up);
    layout.radius = exterior.front().MinorRadius();
    layout.convex_ring = exterior.front().MajorRadius();
    layout.concave_ring = exterior.back().MajorRadius();
    layout.shelf = (interior.front().Center() - origin) * inward;
    const double radius = layout.radius;
    if (radius <= brep_support_tol || layout.concave_ring <= radius ||
	layout.convex_ring <= layout.concave_ring + floor_recipe_tol || layout.shelf <= radius)
	return false;

    layout.limit = -DBL_MAX;
    for (const auto &plane : planes) {
	const auto offset = plane.Origin() - origin;
	if (band_parallel(plane.Normal(), up))
	    layout.height.Union(offset * up);
	if (band_parallel(plane.Normal(), inward))
	    layout.limit = std::max(layout.limit, offset * inward);
    }
    const double top = 2.0 * radius;
    if (!layout.height.IsIncreasing() || layout.height.Min() >= -floor_recipe_tol || layout.height.Max() <= top + floor_recipe_tol ||
	layout.limit <= layout.shelf + top + floor_recipe_tol)
	return false;

    for (size_t end = 0; end < 2; ++end) {
	const auto &big = exterior[end];
	const auto &small = exterior[end + 2];
	const auto &inner = interior[end];
	const double sign = end == 0 ? -1.0 : 1.0;
	layout.convex[end] = (big.Center() - origin) * along;
	layout.concave[end] = (small.Center() - origin) * along;
	layout.lip[end] = layout.convex[end] + sign * layout.convex_ring;
	if (!NEAR_EQUAL(big.MinorRadius(), radius, floor_recipe_tol) || !NEAR_EQUAL(small.MinorRadius(), radius, floor_recipe_tol) ||
	    !NEAR_EQUAL(inner.MinorRadius(), radius, floor_recipe_tol) || !NEAR_EQUAL(big.MajorRadius(), layout.convex_ring, floor_recipe_tol) ||
	    !NEAR_EQUAL(small.MajorRadius(), layout.concave_ring, floor_recipe_tol) || !NEAR_EQUAL(inner.MajorRadius(), top, floor_recipe_tol) ||
	    big.Center().DistanceTo(layout.point(0, 0, layout.convex[end])) > floor_recipe_tol ||
	    small.Center().DistanceTo(layout.point(-radius, 0, layout.concave[end])) > floor_recipe_tol ||
	    inner.Center().DistanceTo(layout.point(layout.shelf, top, layout.lip[end])) > floor_recipe_tol ||
	    !NEAR_EQUAL(big.Center().DistanceTo(small.Center()), layout.convex_ring + layout.concave_ring, floor_recipe_tol) ||
	    sign * (layout.convex[end] - layout.concave[end]) <= 0.0)
	    return false;
    }
    return layout.concave[0] < layout.concave[1];
}

static floor_node
shoulder_exterior(const shoulder_end_layout &layout, bool rolled)
{
    const double radius = layout.radius, shelf = layout.shelf;
    const auto &frame = layout.frame;
    const double bottom = rolled ? 0.0 : layout.height.Min();
    const double top = rolled ? radius : 0.0;
    const double start = layout.lip[0] - radius, stop = layout.lip[1] + radius;
    auto root = std::make_unique<csg_recipe_node>();
    auto straight = std::make_unique<csg_recipe_node>();
    const double straight_edge = rolled ? radius : 0.0;
    if (!floor_add(*straight, layout.box(straight_edge, shelf, bottom, top, start, stop)) ||
	(rolled && !floor_add(*straight, floor_primitive(CYLINDER, layout.point(radius, 0, start), (stop - start) * frame.zaxis, radius))))
	return nullptr;
    auto middle = std::make_unique<csg_recipe_node>();
    if (!floor_add(*middle, layout.box(-radius, shelf, bottom, top, layout.concave[0], layout.concave[1])) ||
	!floor_add(*middle, std::move(straight), CSG_BOOL_INTERSECT))
	return nullptr;
    floor_add(*root, std::move(middle));

    for (size_t end = 0; end < 2; ++end) {
	const double sign = end == 0 ? -1.0 : 1.0;
	const double edge = layout.lip[end] + sign * radius;
	const auto span = std::minmax(edge, layout.concave[end]);
	const double middle_station = 0.5 * (layout.concave[0] + layout.concave[1]);
	const auto lip_span = std::minmax(middle_station, rolled ? layout.lip[end] : edge);
	const auto big = layout.point(0, 0, layout.convex[end]);
	const auto small = layout.point(-radius, 0, layout.concave[end]);
	const auto normal = (-fabs(layout.convex[end] - layout.concave[end]) * frame.xaxis + sign * radius * frame.zaxis).UnitVector();
	const auto stock = [&](double first_edge, double min_station, double max_station, const ON_3dVector &side) {
	    const ON_BoundingBox bounds(ON_3dPoint(first_edge, bottom, min_station), ON_3dPoint(shelf, top, max_station));
	    return sweep_window_guards(bounds, frame).bounded({ON_Plane(big, side)});
	};
	const auto lip = [&]() -> floor_node {
	    auto guard = std::make_unique<csg_recipe_node>();
	    if (!floor_add(*guard, layout.box(0, shelf, bottom, top, lip_span.first, lip_span.second)) ||
		(rolled && !floor_add(*guard, floor_primitive(CYLINDER, layout.point(0, 0, layout.lip[end]), shelf * frame.xaxis, radius))))
		return nullptr;
	    return guard;
	};
	auto convex = lip();
	auto concave = lip();
	if (!convex || !concave || !floor_add(*convex, floor_primitive(CYLINDER, big + bottom * frame.yaxis,
	    (top - bottom) * frame.yaxis, layout.convex_ring + (rolled ? 0.0 : radius))) ||
	    !floor_add(*concave, layout.box(-radius, 0, bottom, top, span.first, span.second)))
	    return nullptr;
	auto cutter = std::make_unique<csg_recipe_node>();
	floor_add(*cutter, floor_primitive(CYLINDER, small + bottom * frame.yaxis, (top - bottom) * frame.yaxis,
	    layout.concave_ring - (rolled ? 0.0 : radius)));
	if (rolled) {
	    floor_add(*convex, floor_primitive(TORUS, big, frame.yaxis, layout.convex_ring, radius));
	    floor_add(*cutter, floor_primitive(TORUS, small, frame.yaxis, layout.concave_ring, radius), CSG_BOOL_SUBTRACT);
	}
	auto outer = std::make_unique<csg_recipe_node>();
	auto inner = std::make_unique<csg_recipe_node>();
	if (!floor_add(*outer, stock(-layout.convex_ring - radius, start, stop, -normal)) ||
	    !floor_add(*inner, stock(-radius, span.first, span.second, normal)))
	    return nullptr;
	floor_add(*outer, std::move(convex), CSG_BOOL_INTERSECT);
	floor_add(*inner, std::move(concave), CSG_BOOL_INTERSECT);
	floor_add(*inner, std::move(cutter), CSG_BOOL_SUBTRACT);
	floor_add(*root, std::move(outer));
	floor_add(*root, std::move(inner));
    }
    return root;
}

static floor_node
shoulder_interior(const shoulder_end_layout &layout)
{
    const auto &frame = layout.frame;
    const double radius = layout.radius, shelf = layout.shelf, top = 2.0 * radius, cap = layout.height.Max();
    const double start = layout.lip[0] - radius, stop = layout.lip[1] + radius;
    auto root = std::make_unique<csg_recipe_node>();
    auto roll = std::make_unique<csg_recipe_node>();
    auto extension = std::make_unique<csg_recipe_node>();
    if (!floor_add(*roll, layout.box(shelf, layout.limit, layout.height.Min(), top, start, stop)) ||
	!floor_add(*extension, layout.box(shelf + top, layout.limit, top, cap, start, stop)) ||
	!floor_add(*extension, layout.box(shelf + radius, shelf + top, top, cap, layout.lip[0], layout.lip[1])))
	return nullptr;
    floor_add(*roll, floor_primitive(CYLINDER, layout.point(shelf, top, layout.lip[0]),
	(layout.lip[1] - layout.lip[0]) * frame.zaxis, radius), CSG_BOOL_SUBTRACT);
    for (size_t end = 0; end < 2; ++end) {
	const double sign = end == 0 ? -1.0 : 1.0;
	const auto center = layout.point(shelf, top, layout.lip[end]);
	auto cutter = band_difference(floor_primitive(CYLINDER, center, (sign * radius) * frame.zaxis, top),
	    floor_primitive(TORUS, center, frame.zaxis, top, radius));
	floor_add(*roll, std::move(cutter), CSG_BOOL_SUBTRACT);
	floor_add(*extension, floor_primitive(CYLINDER, layout.point(shelf + top, top, layout.lip[end]), (cap - top) * frame.yaxis, radius));
    }
    auto upper = std::make_unique<csg_recipe_node>();
    if (!floor_add(*upper, layout.box(shelf + radius, layout.limit, top, cap, start, stop)))
	return nullptr;
    floor_add(*upper, std::move(extension), CSG_BOOL_INTERSECT);
    floor_add(*root, std::move(roll));
    floor_add(*root, std::move(upper));
    return root;
}

static floor_node
recognize_shoulder_end(const ON_Brep &part, const ON_Plane &frame, bool first, double deviation)
{
    shoulder_end_layout layout;
    if (!match_shoulder_end(layout, part, frame, first))
	return nullptr;
    auto root = std::make_unique<csg_recipe_node>();
    if (!floor_add(*root, shoulder_exterior(layout, false)) || !floor_add(*root, shoulder_exterior(layout, true)) ||
	!floor_add(*root, shoulder_interior(layout)))
	return nullptr;
    constexpr int CHECK_GRID = 29;
    const rail_profiles profiles;
    for (int index = 0; index < part.m_F.Count(); ++index) {
	const auto &face = part.m_F[index];
	std::vector<trimmed_face_sample> samples;
	if (!sample_trimmed_face(samples, face, CHECK_GRID))
	    return nullptr;
	size_t checked = 0;
	for (const auto &sample : samples) {
	    if (sample.on_trim)
		continue;
	    const auto &point = sample.position;
	    const auto outward = face.m_bRev ? -sample.normal : sample.normal;
	    const auto offset = point - layout.frame.Origin();
	    const double across = offset * layout.frame.xaxis;
	    const double up = offset * layout.frame.yaxis;
	    const auto &axis = layout.frame.yaxis;
	    if ((layout.limit - across <= deviation && !band_parallel(outward, layout.frame.xaxis)) ||
		((up - layout.height.Min() <= deviation || layout.height.Max() - up <= deviation) && !band_parallel(outward, axis)))
		continue;
	    if (!rounded_end_contains(*root, profiles, point - deviation * outward) ||
		rounded_end_contains(*root, profiles, point + deviation * outward))
		return nullptr;
	    ++checked;
	}
	if (!checked)
	    return nullptr;
    }
    return root;
}

static struct subbrep_island_data *
recognize_corrugation_plate(std::unique_ptr<ON_Brep> &part, struct subbrep_island_data *&shoulder_recipe,
    floor_node &shoulder_rolls, const ON_Plane &frame, int &next_id, double deviation)
{
    const ON_Plane upward(frame.Origin(), frame.yaxis);
    std::vector<ON_Interval> elevations;
    if (!partition_ranges(elevations, *part, upward))
	return nullptr;
    std::set<int> faces;
    std::set<double> events;
    for (int index = 0; index < part->m_F.Count(); ++index) {
	faces.insert(index);
	const auto &range = elevations[index];
	for (double station : {range.Min(), range.Max()})
	    if (station < -CORRUGATION_CUT_CLEARANCE)
		events.insert(station);
    }
    if (events.size() < 2)
	return nullptr;
    std::vector<ON_Interval> gaps;
    for (auto first = events.begin(), last = std::next(first); last != events.end(); ++first, ++last)
	if (*last - *first > 2.0 * CORRUGATION_CUT_CLEARANCE)
	    gaps.emplace_back(*first, *last);
    std::sort(gaps.begin(), gaps.end(), [](const ON_Interval &first, const ON_Interval &last) {
	return first.Length() > last.Length();
    });
    for (const auto &gap : gaps) {
	csg_face_partition lower, upper;
	if (!partition_wall_cut(lower, *part, upward, elevations, gap.Min() + CORRUGATION_CUT_CLEARANCE, true) ||
	    !partition_wall_cut(upper, *part, upward, elevations, gap.Max() - CORRUGATION_CUT_CLEARANCE, false))
	    continue;
	std::unique_ptr<ON_Brep> plate;
	std::vector<std::unique_ptr<ON_Brep>> ends;
	if (!csg_partition_outer_faces(plate, ends, *part, faces, {lower, upper}, nullptr))
	    continue;
	auto remainder = std::make_unique<ON_Brep>(*ends.back());
	remainder->Append(*ends.front());
	if (!remainder->IsValid() || !remainder->IsSolid())
	    continue;
	auto *recipe = recognize_partition_core(*plate, next_id);
	if (!recipe)
	    continue;
	recipe->local_brep = plate.release();
	std::unique_ptr<ON_Brep> center;
	std::vector<std::unique_ptr<ON_Brep>> corners;
	if (split_corrugation_shoulder_center(center, corners, *ends.front(), frame)) {
	    auto rolls = std::make_unique<csg_recipe_node>();
	    for (size_t index = 0; index < corners.size() && rolls; ++index)
		if (!floor_add(*rolls, recognize_shoulder_end(*corners[index], frame, index == 0, deviation)))
		    rolls.reset();
	    if (!rolls)
		for (const auto &corner : corners)
		    ends.back()->Append(*corner);
	    if (ends.back()->IsValid() && ends.back()->IsSolid()) {
		shoulder_recipe = recognize_partition_core(*center, next_id);
		if (shoulder_recipe) {
		    shoulder_recipe->local_brep = center.release();
		    remainder = std::move(ends.back());
		    shoulder_rolls = std::move(rolls);
		}
	    }
	}
	part = std::move(remainder);
	return recipe;
    }
    return nullptr;
}

static floor_node rolling_ball_window(floor_node &mask, double &peak, const ON_Brep &part,
    const csg_recipe_node &corrugation_mask, double deviation);

struct corrugation_plate_layout {
    ON_Plane frame;
    ON_Xform to_local;
    ON_BoundingBox corners;
    int cap = -1;
    double radius = 0.0;
    double bottom = 0.0;

    ON_3dPoint point(double across, double height, double along) const
    {
	return frame.Origin() + across * frame.xaxis + height * frame.yaxis + along * frame.zaxis;
    }

    floor_node box(double left, double right, double low, double high, double front, double back) const
    {
	return sweep_window_box(ON_BoundingBox(ON_3dPoint(left, low, front), ON_3dPoint(right, high, back)), frame);
    }
};

static bool
read_corrugation_plate(corrugation_plate_layout &layout, const floor_topology &topology, const ON_Plane &frame)
{
    layout.frame = frame;
    if (!layout.to_local.ChangeBasis(ON_xy_plane, frame))
	return false;
    const auto &part = topology.part;
    for (int index = 0; index < part.m_F.Count(); ++index) {
	const auto &face = part.m_F[index];
	ON_Plane plane;
	if (topology.types[index] != SURFACE_PLANE || !face.IsPlanar(&plane, floor_recipe_tol) ||
	    !band_parallel(plane.Normal(), frame.yaxis) || (face.m_bRev ? -plane.Normal() : plane.Normal()) * frame.yaxis >= 0.0)
	    continue;
	if (layout.cap >= 0 || face.LoopCount() != 1)
	    return false;
	layout.cap = index;
	layout.bottom = (layout.to_local * plane.Origin()).y;
    }
    if (layout.cap < 0)
	return false;
    std::vector<ON_3dPoint> centers;
    std::set<int> spheres;
    for (int wall : topology.mates(layout.cap, SURFACE_CYLINDER)) {
	ON_Cylinder cylinder;
	const auto caps = topology.mates(wall, SURFACE_SPHERE);
	ON_Sphere sphere;
	if (caps.size() != 1 || !spheres.insert(caps.front()).second ||
	    !part.m_F[wall].IsCylinder(&cylinder, floor_recipe_tol) || !band_parallel(cylinder.Axis(), frame.yaxis) ||
	    !part.m_F[caps.front()].IsSphere(&sphere, floor_recipe_tol) ||
	    !NEAR_EQUAL(cylinder.circle.Radius(), sphere.Radius(), floor_recipe_tol) ||
	    ON_CrossProduct(sphere.Center() - cylinder.Center(), frame.yaxis).Length() > floor_recipe_tol)
	    return false;
	if (centers.empty())
	    layout.radius = sphere.Radius();
	else if (!NEAR_EQUAL(layout.radius, sphere.Radius(), floor_recipe_tol))
	    return false;
	const auto center = layout.to_local * sphere.Center();
	centers.push_back(center);
	layout.corners.Union(ON_BoundingBox(center, center));
    }
    const auto &low = layout.corners.Min();
    const auto &high = layout.corners.Max();
    if (centers.size() != 4 || layout.radius <= floor_recipe_tol || high.x - low.x <= 2.0 * layout.radius ||
	high.z - low.z <= 2.0 * layout.radius || layout.bottom >= low.y - floor_recipe_tol ||
	!NEAR_ZERO(high.y - low.y, floor_recipe_tol) || !NEAR_ZERO(high.y + layout.radius, floor_recipe_tol))
	return false;
    for (double across : {low.x, high.x})
	for (double along : {low.z, high.z})
	    if (std::none_of(centers.begin(), centers.end(), [&](const auto &site) {
		    return NEAR_EQUAL(site.x, across, floor_recipe_tol) && NEAR_EQUAL(site.z, along, floor_recipe_tol);
		}))
		return false;
    return true;
}

struct corrugation_cap_edge {
    ON_3dPoint start, end;
};

static floor_node
corrugation_cap_prism(const corrugation_plate_layout &layout,
    const ON_BrepFace &cap, double roof)
{
    const auto &low = layout.corners.Min();
    const auto &high = layout.corners.Max();
    const auto *loop = cap.OuterLoop();
    std::vector<corrugation_cap_edge> edges;
    std::vector<double> stations;
    const auto add_edge = [&](const ON_3dPoint &start, const ON_3dPoint &end) {
	const auto direction = (end - start).UnitVector();
	if (!NEAR_EQUAL(fabs(direction.x), 1.0, ON_SQRT_EPSILON) && !NEAR_EQUAL(fabs(direction.z), 1.0, ON_SQRT_EPSILON))
	    return false;
	stations.push_back(start.x);
	stations.push_back(end.x);
	if (fabs(direction.x) > fabs(direction.z))
	    edges.push_back({start, end});
	return true;
    };
    for (int index = 0; index < loop->TrimCount(); ++index) {
	const auto *edge = loop->Trim(index)->Edge();
	if (!edge || edge->TrimCount() != 2)
	    return nullptr;
	const auto start = layout.to_local * edge->PointAtStart();
	const auto end = layout.to_local * edge->PointAtEnd();
	if (edge->IsLinear(floor_recipe_tol)) {
	    if (!add_edge(start, end))
		return nullptr;
	    continue;
	}
	ON_Arc arc;
	if (!partition_edge_arc(arc, *edge) || !band_parallel(arc.plane.Normal(), layout.frame.yaxis) ||
	    !NEAR_EQUAL(arc.Radius(), layout.radius, floor_recipe_tol) ||
	    !NEAR_EQUAL(arc.AngleRadians(), ON_PI / 2.0, ON_SQRT_EPSILON))
	    return nullptr;
	const auto center = layout.to_local * arc.Center();
	const auto outside = [&](double site, double first, double last) {
	    return NEAR_EQUAL(site, first, floor_recipe_tol) ? first - layout.radius : last + layout.radius;
	};
	if ((!NEAR_EQUAL(center.x, low.x, floor_recipe_tol) && !NEAR_EQUAL(center.x, high.x, floor_recipe_tol)) ||
	    (!NEAR_EQUAL(center.z, low.z, floor_recipe_tol) && !NEAR_EQUAL(center.z, high.z, floor_recipe_tol)))
	    return nullptr;
	const ON_3dPoint corner(outside(center.x, low.x, high.x), layout.bottom, outside(center.z, low.z, high.z));
	if (!add_edge(start, corner) || !add_edge(corner, end))
	    return nullptr;
    }
    std::sort(stations.begin(), stations.end());
    stations.erase(std::unique(stations.begin(), stations.end(), [](double first, double second) {
	return NEAR_EQUAL(first, second, floor_recipe_tol);
    }), stations.end());
    auto stock = std::make_unique<csg_recipe_node>();
    for (size_t index = 1; index < stations.size(); ++index) {
	const double left = stations[index - 1], right = stations[index];
	const double center = 0.5 * (left + right);
	std::vector<double> cuts;
	for (const auto &edge : edges)
	    if (center > std::min(edge.start.x, edge.end.x) && center < std::max(edge.start.x, edge.end.x))
		cuts.push_back(edge.start.z);
	if (cuts.empty() || cuts.size() % 2)
	    return nullptr;
	std::sort(cuts.begin(), cuts.end());
	for (size_t cut = 0; cut < cuts.size(); cut += 2)
	    if (!floor_add(*stock, layout.box(left, right, layout.bottom, roof, cuts[cut], cuts[cut + 1])))
		return nullptr;
    }
    return stock->children.empty() ? nullptr : std::move(stock);
}

static bool
corrugation_plate_roll(corrugation_roll &roll, const floor_topology &topology, const corrugation_rail &rail,
    const ON_Plane &frame, double station, double radius, int side)
{
    const auto &axis = frame.zaxis;
    for (int mate = 0; mate < topology.part.m_F.Count(); ++mate) {
	ON_Torus torus;
	if (topology.types[mate] != SURFACE_TORUS || !topology.part.m_F[mate].IsTorus(&torus, floor_recipe_tol) || !band_parallel(torus.Axis(), axis) ||
	    !NEAR_EQUAL((torus.Center() - frame.Origin()) * axis, station, floor_recipe_tol) ||
	    ON_CrossProduct(torus.Center() - rail.cylinder.Center(), axis).Length() > floor_recipe_tol)
	    continue;
	const auto rim = torus.Center() + (side == 0 ? -radius : radius) * axis;
	bool capped = false;
	for (int face : topology.mates(mate, SURFACE_PLANE)) {
	    ON_Plane plane;
	    if (topology.part.m_F[face].IsPlanar(&plane, floor_recipe_tol) && band_parallel(plane.Normal(), axis) &&
		fabs(plane.DistanceTo(rim)) <= floor_recipe_tol)
		capped = true;
	}
	if (!capped || roll.face >= 0 || !NEAR_EQUAL(torus.MinorRadius(), radius, floor_recipe_tol) ||
	    torus.MajorRadius() <= radius || !NEAR_EQUAL(torus.MajorRadius() + (rail.convex ? radius : -radius),
		rail.cylinder.circle.Radius(), floor_recipe_tol))
	    return false;
	roll = {mate, torus};
    }
    return true;
}

static floor_node
corrugation_plate_rails(struct bu_vls *msgs, const floor_topology &topology, const ON_Plane &frame, const ON_Interval &span,
    double radius, double roof, bool crossing)
{
    const auto &part = topology.part;
    const auto lateral = [&](const ON_3dPoint &site) { return (site - frame.Origin()) * frame.xaxis; };
    std::map<int, corrugation_rail> rails;
    std::vector<int> chain;
    std::map<int, std::vector<int>> duplicates;
    const auto reject = [&](const char *reason, int face) -> floor_node {
	if (msgs)
	    bu_vls_printf(msgs, "Corrugation rail fit rejected at face %d: %s\n", face, reason);
	return nullptr;
    };
    for (int index = 0; index < part.m_F.Count(); ++index) {
	corrugation_rail rail;
	if (!read_corrugation_rail(rail, part.m_F[index]) ||
	    !band_parallel(rail.cylinder.Axis(), frame.zaxis) || (rail.cylinder.Center() - frame.Origin()) * frame.yaxis < -floor_recipe_tol)
	    continue;
	const auto prior = std::find_if(chain.begin(), chain.end(), [&](int id) {
	    return NEAR_EQUAL(lateral(rails.at(id).cylinder.Center()), lateral(rail.cylinder.Center()), floor_recipe_tol);
	});
	if (prior == chain.end()) {
	    chain.push_back(index);
	    rails.emplace(index, std::move(rail));
	    duplicates[index].push_back(index);
	    continue;
	}
	const auto &original = rails.at(*prior);
	if (original.convex != rail.convex || !NEAR_EQUAL(original.cylinder.circle.Radius(), rail.cylinder.circle.Radius(), floor_recipe_tol) ||
	    ON_CrossProduct(original.cylinder.Center() - rail.cylinder.Center(), frame.zaxis).Length() > floor_recipe_tol)
	    return reject("conflicting coaxial supports", index);
	duplicates[*prior].push_back(index);
    }
    constexpr size_t minimum_rails = 3;
    if (chain.size() < minimum_rails)
	return nullptr;
    std::sort(chain.begin(), chain.end(), [&](int left, int right) {
	return lateral(rails.at(left).cylinder.Center()) < lateral(rails.at(right).cylinder.Center());
    });
    for (size_t position = 1; position < chain.size(); ++position) {
	const int prior = chain[position - 1], next = chain[position];
	bool tangent = false;
	for (int first : duplicates.at(prior))
	    for (int second : duplicates.at(next)) {
		const auto join = topology.edges.find(std::minmax(first, second));
		if (join == topology.edges.end())
		    continue;
		for (int edge : join->second)
		    tangent |= corrugation_tangent_edge(rails.at(prior), rails.at(next), part.m_E[edge]);
	    }
	if (!tangent)
	    return reject("missing tangent seam", next);
    }

    ON_Interval stations = span;
    std::array<corrugation_end, 2> ends;
    int rolled_ends = 0;
    for (int side = 0; side < 2; ++side) {
	auto &end = ends[side];
	int missing_roll = -1;
	for (int index : chain) {
	    corrugation_roll roll;
	    if (!corrugation_plate_roll(roll, topology, rails.at(index), frame, span[side], radius, side))
		return reject("conflicting toroidal end supports", index);
	    if (roll.face >= 0)
		end.rolls.push_back(std::move(roll));
	    else
		missing_roll = index;
	}
	if (!end.rolls.empty()) {
	    if (missing_roll >= 0)
		return reject("incomplete toroidal end", missing_roll);
	    end.radius = radius;
	    ++rolled_ends;
	    continue;
	}
	if (!crossing)
	    return nullptr;
	ON_Interval spring(DBL_MAX, -DBL_MAX);
	for (int index : chain) {
	    bool checked = false;
	    for (int face : duplicates.at(index))
		for (int mate : topology.mates(face, SURFACE_SPHERE)) {
		    ON_Sphere sphere;
		    if (!part.m_F[mate].IsSphere(&sphere, floor_recipe_tol) || !NEAR_EQUAL(sphere.Radius(), radius, floor_recipe_tol))
			return nullptr;
		    const double axial = (sphere.Center() - frame.Origin()) * frame.zaxis;
		    spring.Set(std::min(spring[0], axial), std::max(spring[1], axial));
		    checked = true;
		}
	    if (!checked && (!rails.at(index).convex || topology.mates(index, SURFACE_GENERAL).size() != 1))
		return reject("unmated crossing rail", index);
	}
	if (!NEAR_ZERO(spring.Length(), floor_recipe_tol) || !span.Includes(spring.Mid(), true))
	    return nullptr;
	stations[side] = spring.Mid();
    }
    if (rolled_ends != (crossing ? 1 : 2))
	return nullptr;
    const ON_BoundingBox window(ON_3dPoint(lateral(rails.at(chain.front()).cylinder.Center()), -radius,
	stations.Min() - ends[0].radius), ON_3dPoint(lateral(rails.at(chain.back()).cylinder.Center()), roof,
	stations.Max() + ends[1].radius));
    return corrugation_sectors(rails, chain, frame, sweep_window_guards(window, frame), stations, ends);
}

static floor_node
corrugation_plate_envelope(const corrugation_plate_layout &layout)
{
    const auto &low = layout.corners.Min();
    const auto &high = layout.corners.Max();
    const auto radius = layout.radius;
    const auto make_box = [&](double bottom, double top, double inset) {
	return layout.box(low.x + inset, high.x - inset, bottom, top, low.z + inset, high.z - inset);
    };
    auto shell = std::make_unique<csg_recipe_node>();
    if (!floor_add(*shell, make_box(layout.bottom, low.y, -radius)) || !floor_add(*shell, make_box(low.y, 0.0, 0.0)))
	return nullptr;
    for (double across : {low.x, high.x}) {
	floor_add(*shell, floor_primitive(CYLINDER, layout.point(across, low.y, low.z), (high.z - low.z) * layout.frame.zaxis, radius));
	for (double along : {low.z, high.z})
	    floor_add(*shell, floor_primitive(SPHERE, layout.point(across, low.y, along), ON_3dVector::ZeroVector, radius));
    }
    for (double along : {low.z, high.z})
	floor_add(*shell, floor_primitive(CYLINDER, layout.point(low.x, low.y, along), (high.x - low.x) * layout.frame.xaxis, radius));
    auto slab = std::make_unique<csg_recipe_node>();
    if (!floor_add(*slab, std::move(shell)) ||
	!floor_add(*slab, make_box(layout.bottom, 0.0, -radius), CSG_BOOL_INTERSECT))
	return nullptr;
    return slab;
}

static floor_node
corrugation_plate_footprint(const corrugation_plate_layout &layout, const ON_BrepFace &cap, double roof)
{
    const auto &low = layout.corners.Min();
    const auto &high = layout.corners.Max();
    const auto radius = layout.radius;
    auto skin = std::make_unique<csg_recipe_node>();
    if (!floor_add(*skin, layout.box(low.x, high.x, layout.bottom, roof, low.z - radius, high.z + radius)) ||
	!floor_add(*skin, layout.box(low.x - radius, high.x + radius, layout.bottom, roof, low.z, high.z)))
	return nullptr;
    for (double across : {low.x, high.x})
	for (double along : {low.z, high.z})
	    floor_add(*skin, floor_primitive(CYLINDER, layout.point(across, layout.bottom, along),
		(roof - layout.bottom) * layout.frame.yaxis, radius));
    auto stock = std::make_unique<csg_recipe_node>();
    floor_add(*stock, std::move(skin));
    return floor_add(*stock, corrugation_cap_prism(layout, cap, roof), CSG_BOOL_INTERSECT) ? std::move(stock) : nullptr;
}

static floor_node
complete_corrugation_plate(struct bu_vls *msgs, const ON_Brep &part, const ON_Plane &frame,
    const csg_recipe_node &corrugation_mask, double deviation)
{
    const floor_topology topology(part);
    corrugation_plate_layout layout;
    if (!read_corrugation_plate(layout, topology, frame))
	return nullptr;
    const auto reject = [&](const char *reason) -> floor_node {
	if (msgs)
	    bu_vls_printf(msgs, "Complete corrugation plate rejected: %s\n", reason);
	return nullptr;
    };
    std::vector<ON_Interval> elevations;
    if (!partition_ranges(elevations, part, ON_Plane(frame.Origin(), frame.yaxis)))
	return reject("unbounded face elevation");
    double roof = 0.0;
    for (const auto &elevation : elevations)
	roof = std::max(roof, elevation.Max());
    roof += layout.radius;
    auto footprint = corrugation_plate_footprint(layout, part.m_F[layout.cap], roof);
    if (!footprint)
	return reject("partition cap is not a notched rounded rectangle");
    const auto &low = layout.corners.Min();
    const auto &high = layout.corners.Max();
    auto main_rails = corrugation_plate_rails(msgs, topology, frame, ON_Interval(low.z, high.z), layout.radius, roof, false);
    if (!main_rails)
	return reject("unmatched longitudinal rails");
    const ON_Plane crossing(frame.Origin(), -frame.zaxis, frame.yaxis);
    auto cross_rails = corrugation_plate_rails(msgs, topology, crossing, ON_Interval(low.x, high.x), layout.radius, roof, true);
    if (!cross_rails)
	return reject("unmatched cross rails");
    floor_node blend_mask;
    double peak = 0.0;
    auto blend = rolling_ball_window(blend_mask, peak, part, corrugation_mask, deviation);
    if (!blend || !blend_mask)
	return reject("could not validate the rail junction blend");
    auto rails = std::make_unique<csg_recipe_node>();
    floor_add(*rails, std::move(main_rails));
    floor_add(*rails, std::move(blend_mask), CSG_BOOL_SUBTRACT);
    auto upper = std::make_unique<csg_recipe_node>();
    if (!floor_add(*upper, corrugation_plate_envelope(layout)))
	return reject("invalid perimeter roll envelope");
    floor_add(*upper, std::move(rails));
    floor_add(*upper, std::move(cross_rails));
    floor_add(*upper, std::move(blend));
    auto root = std::make_unique<csg_recipe_node>();
    floor_add(*root, std::move(upper));
    floor_add(*root, std::move(footprint), CSG_BOOL_INTERSECT);

    drafted_shell_layout witness;
    witness.frame = ON_Plane(frame.Origin(), frame.xaxis, -frame.zaxis);
    witness.guards.span = part.BoundingBox().Diagonal().Length();
    witness.levels.front() = layout.bottom;
    witness.levels.back() = roof;
    const double limit = std::min(deviation, layout.radius);
    if (!check_drafted_shell(peak, *root, part, limit, witness, layout.cap, -1, msgs))
	return reject("assembled face or seam failed the deviation check");
    if (msgs)
	bu_vls_printf(msgs, "Recognized a complete corrugation plate (sampled maximum %.9g mm)\n", peak);
    return root;
}

static bool
try_corrugation_window(struct bu_vls *msgs, struct subbrep_island_data &island, double max_deviation_mm)
{
    if (island.island_loops_cnt != island.island_faces_cnt)
	return false;
    std::unique_ptr<ON_Brep> part(subbrep_make_brep_from_loops(island.brep,
	island.island_loops, island.island_loops_cnt, island.fil, island.fil_cnt));
    if (!part || part->m_F.Count() != island.island_faces_cnt || !part->IsValid() || !sweep_outward_shell(*part))
	return false;
    std::map<int, corrugation_rail> rails;
    for (int index = 0; index < part->m_F.Count(); ++index) {
	corrugation_rail rail;
	if (read_corrugation_rail(rail, part->m_F[index]))
	    rails.emplace(index, std::move(rail));
    }
    for (int index = 0; index < part->m_E.Count(); ++index) {
	const auto &edge = part->m_E[index];
	if (edge.TrimCount() != 2)
	    continue;
	const auto first = rails.find(edge.Trim(0)->Face()->m_face_index);
	const auto second = rails.find(edge.Trim(1)->Face()->m_face_index);
	if (first == rails.end() || second == rails.end() || !corrugation_tangent_edge(first->second, second->second, edge))
	    continue;
	first->second.joins.emplace(second->first, &edge);
	second->second.joins.emplace(first->first, &edge);
    }
    for (const auto &entry : rails) {
	const auto &groove = entry.second;
	if (groove.convex || groove.joins.size() != 2)
	    continue;
	std::vector<int> chain;
	ON_Plane frame;
	if (!corrugation_chain(chain, frame, rails, entry.first, groove.joins.begin()->first, groove.joins.rbegin()->first))
	    continue;
	floor_node mask;
	double peak = 0.0;
	const double deviation = std::min(max_deviation_mm, brep_support_tol);
	auto patch = corrugation_window(*part, rails, chain, frame, mask, peak, deviation, true);
	const bool rolled = static_cast<bool>(patch);
	if (!patch)
	    patch = corrugation_window(*part, rails, chain, frame, mask, peak, deviation, false);
	if (!patch)
	    continue;
	std::unique_ptr<ON_Brep> base, upper;
	int next_id = *island.obj_cnt;
	auto *base_recipe = split_corrugation_base(base, upper, *part, frame) ?
	    recognize_partition_core(*base, next_id) : nullptr;
	if (base_recipe) {
	    base_recipe->local_brep = base.release();
	    part = std::move(upper);
	}
	struct subbrep_island_data *shoulder_recipe = nullptr;
	floor_node shoulder_rolls;
	auto *plate_recipe = base_recipe ? recognize_corrugation_plate(part, shoulder_recipe, shoulder_rolls, frame, next_id, deviation) : nullptr;
	auto root = plate_recipe && shoulder_rolls ? complete_corrugation_plate(msgs, *part, frame, *mask, max_deviation_mm) : nullptr;
	const auto *corrugated_part = part.get();
	const bool complete = static_cast<bool>(root);
	if (!root) {
	    floor_node blend_mask;
	    double blend_peak = 0.0;
	    auto blend = plate_recipe ? rolling_ball_window(blend_mask, blend_peak, *part, *mask, max_deviation_mm) : nullptr;
	    auto original = floor_primitive(BREP, ON_3dPoint::Origin, ON_3dVector::ZeroVector, 0.0);
	    original->brep = std::move(part);
	    auto remainder = std::make_unique<csg_recipe_node>();
	    floor_add(*remainder, std::move(original));
	    floor_add(*remainder, std::move(mask), CSG_BOOL_SUBTRACT);
	    if (blend)
		floor_add(*remainder, std::move(blend_mask), CSG_BOOL_SUBTRACT);
	    root = std::make_unique<csg_recipe_node>();
	    floor_add(*root, std::move(remainder));
	    floor_add(*root, std::move(patch));
	    if (floor_add(*root, std::move(blend)) && msgs)
		bu_vls_printf(msgs, "Approximated a guarded rolling-ball blend (sampled maximum %.9g mm)\n", blend_peak);
	}
	const bool analytic_shoulder = floor_add(*root, std::move(shoulder_rolls));
	if (base_recipe) {
	    auto *corrugation = make_nested_partition_recipe(*corrugated_part, std::move(root), next_id);
	    if (complete)
		corrugation->local_brep = part.release();
	    discard_island_recipe(&island);
	    BU_GET(island.partition_cores, struct bu_ptbl);
	    bu_ptbl_init(island.partition_cores, 2 + (plate_recipe != nullptr) + (shoulder_recipe != nullptr), "corrugation partitions");
	    bu_ptbl_ins(island.partition_cores, (long *)base_recipe);
	    if (plate_recipe)
		bu_ptbl_ins(island.partition_cores, (long *)plate_recipe);
	    if (shoulder_recipe)
		bu_ptbl_ins(island.partition_cores, (long *)shoulder_recipe);
	    bu_ptbl_ins(island.partition_cores, (long *)corrugation);
	    *island.obj_cnt = next_id;
	    island.local_brep_bool_op = CSG_BOOL_UNION;
	    island.island_type = COMB;
	    if (msgs) {
		bu_vls_printf(msgs, "Partitioned a planar and cylindrical base below the corrugation\n");
		if (plate_recipe)
		    bu_vls_printf(msgs, "Partitioned a planar and cylindrical middle plate below the corrugation\n");
		if (shoulder_recipe)
		    bu_vls_printf(msgs, "Partitioned the planar shoulder center between rounded ends\n");
		if (analytic_shoulder)
		    bu_vls_printf(msgs, "Recognized two guarded rounded shoulder ends\n");
	    }
	} else {
	    replace_nested_nucleus(island, std::move(root), CSG_BOOL_UNION);
	}
	if (msgs)
	    bu_vls_printf(msgs, "Recognized %zu alternating cylinder rails in an exact corrugation window%s (sampled maximum %.9g mm)\n",
		chain.size(), rolled ? " with toroidal end rolls" : "", peak);
	return true;
    }
    return false;
}

struct rolling_ball_mates {
    std::vector<std::pair<int, ON_Cylinder>> rails;
    std::vector<std::pair<const ON_BrepTrim *, ON_Sphere>> caps;
    double radius = 0.0;
};

static const ON_BrepFace *
rolling_ball_trim_mate(const ON_BrepTrim &trim)
{
    const auto *edge = trim.Edge();
    if (!edge || edge->TrimCount() != 2)
	return nullptr;
    const auto *other = edge->Trim(edge->Trim(0) == &trim ? 1 : 0);
    const auto *mate = other ? other->Face() : nullptr;
    return mate == trim.Face() ? nullptr : mate;
}

static bool
match_rolling_ball(rolling_ball_mates &mates, const ON_BrepFace &face)
{
    const auto *loop = face.OuterLoop();
    constexpr int MATES_PER_KIND = 2;
    if (!loop || face.LoopCount() != 1 || loop->TrimCount() != 2 * MATES_PER_KIND)
	return false;

    std::set<int> neighbors;
    for (int index = 0; index < loop->TrimCount(); ++index) {
	const auto *trim = loop->Trim(index);
	const auto *mate = rolling_ball_trim_mate(*trim);
	if (!mate || !neighbors.insert(mate->m_face_index).second)
	    return false;
	ON_Cylinder rail;
	ON_Sphere cap;
	if (mate->IsCylinder(&rail, floor_recipe_tol))
	    mates.rails.emplace_back(mate->m_face_index, rail);
	else if (mate->IsSphere(&cap, floor_recipe_tol))
	    mates.caps.emplace_back(trim, cap);
	else
	    return false;
    }
    if (mates.rails.size() != MATES_PER_KIND || mates.caps.size() != MATES_PER_KIND)
	return false;

    mates.radius = mates.caps.front().second.Radius();
    if (mates.radius <= brep_support_tol || !NEAR_EQUAL(mates.radius, mates.caps.back().second.Radius(), floor_recipe_tol))
	return false;
    for (const auto &cap : mates.caps) {
	for (const auto &rail : mates.rails) {
	    const auto center = cap.second.Center() - rail.second.Center();
	    if (!NEAR_EQUAL(ON_CrossProduct(center, rail.second.Axis()).Length(), rail.second.circle.Radius() + mates.radius, floor_recipe_tol))
		return false;
	}
    }
    return true;
}

struct rolling_ball_layout {
    ON_Plane frame;
    ON_BoundingBox window;
    std::set<int> faces;
    double radius = 0.0;
    double across_radius = 0.0;
    double upright_radius = 0.0;
    double angle = 0.0;
};

static bool
rolling_ball_layout_from_mates(rolling_ball_layout &layout, const floor_topology &topology, int blend,
    const rolling_ball_mates &mates)
{
    const auto &part = topology.part;
    const auto separation = mates.caps.back().second.Center() - mates.caps.front().second.Center();
    const auto first_axis = mates.rails.front().second.Axis();
    const auto last_axis = mates.rails.back().second.Axis();
    if (!first_axis.IsPerpendicularTo(last_axis, ON_SQRT_EPSILON) || separation.IsTiny(floor_recipe_tol))
	return false;
    const bool first_across = first_axis.IsPerpendicularTo(separation, ON_SQRT_EPSILON);
    const auto &across = mates.rails[first_across ? 0 : 1];
    const auto &upright = mates.rails[first_across ? 1 : 0];
    if (!band_parallel(upright.second.Axis(), separation))
	return false;
    auto lateral = across.second.Axis();
    const auto origin = across.second.Center() + ((upright.second.Center() - across.second.Center()) * lateral) * lateral;
    if (ON_CrossProduct(origin - upright.second.Center(), upright.second.Axis()).Length() > floor_recipe_tol)
	return false;
    const auto offset = mates.caps.front().second.Center() - origin;
    if (offset * lateral < 0.0)
	lateral = -lateral;
    const auto up = (offset - (offset * lateral) * lateral - (offset * upright.second.Axis()) * upright.second.Axis()).UnitVector();
    layout.frame = ON_Plane(origin, lateral, up);
    if (!layout.frame.IsValid())
	return false;
    const auto &along = layout.frame.zaxis;
    const double radius = mates.radius;
    layout.radius = radius;
    layout.across_radius = across.second.circle.Radius();
    layout.upright_radius = upright.second.circle.Radius();
    const double across_offset = layout.across_radius + radius;
    const double upright_offset = layout.upright_radius + radius;
    if (upright_offset <= across_offset + floor_recipe_tol)
	return false;
    layout.angle = std::acos(radius / across_offset);
    const double end_x = std::sqrt(upright_offset * upright_offset - radius * radius);
    const double end_z = across_offset * std::sin(layout.angle);

    layout.faces.insert({blend, across.first, upright.first});
    std::set<int> cap_signs;
    for (const auto &cap : mates.caps) {
	const auto center = cap.second.Center() - origin;
	const int end_sign = (center * along < 0.0) ? -1 : 1;
	if (!cap_signs.insert(end_sign).second || !NEAR_EQUAL(center * lateral, end_x, floor_recipe_tol) ||
	    !NEAR_EQUAL(center * up, radius, floor_recipe_tol) || !NEAR_EQUAL(center * along, end_sign * end_z, floor_recipe_tol))
	    return false;
	const auto *edge = cap.first->Edge();
	const int cap_face = edge->Trim(edge->Trim(0) == cap.first ? 1 : 0)->Face()->m_face_index;
	const auto arms = topology.mates(cap_face, SURFACE_CYLINDER);
	if (arms.size() != 2 || topology.links[cap_face].size() != 3)
	    return false;
	layout.faces.insert(cap_face);
	bool across_arm = false, upright_arm = false;
	for (int arm : arms) {
	    ON_Cylinder cylinder;
	    if (!part.m_F[arm].IsCylinder(&cylinder, floor_recipe_tol) ||
		!NEAR_EQUAL(cylinder.circle.Radius(), radius, floor_recipe_tol) ||
		ON_CrossProduct(cap.second.Center() - cylinder.Center(), cylinder.Axis()).Length() > floor_recipe_tol)
		return false;
	    across_arm |= band_parallel(cylinder.Axis(), lateral) && topology.links[arm].count(across.first);
	    upright_arm |= band_parallel(cylinder.Axis(), along) && topology.links[arm].count(upright.first);
	    layout.faces.insert(arm);
	}
	if (!across_arm || !upright_arm)
	    return false;
	int floor = -1;
	for (int candidate : topology.mates(arms.front(), SURFACE_PLANE)) {
	    ON_Plane plane;
	    if (topology.links[arms.back()].count(candidate) && part.m_F[candidate].IsPlanar(&plane, floor_recipe_tol) &&
		band_parallel(plane.Normal(), up) && NEAR_ZERO((plane.Origin() - origin) * up, floor_recipe_tol)) {
		if (floor >= 0)
		    return false;
		floor = candidate;
	    }
	}
	if (floor < 0)
	    return false;
	layout.faces.insert(floor);
    }

    const double first_tangent = (layout.upright_radius / upright_offset) *
	std::sqrt(upright_offset * upright_offset - across_offset * across_offset);
    constexpr double LOWER_RAIL_MARGIN = 2.5;
    constexpr double UPPER_RAIL_MARGIN = 1.25;
    constexpr double FLOOR_MARGIN = 0.5;
    constexpr double CAP_MARGIN = 1.5;
    const double low = first_tangent - LOWER_RAIL_MARGIN * radius;
    if (low <= floor_recipe_tol)
	return false;
    const double axial_extent = end_z + CAP_MARGIN * radius;
    layout.window = ON_BoundingBox(ON_3dPoint(low, -FLOOR_MARGIN * radius, -axial_extent),
	ON_3dPoint(end_x + UPPER_RAIL_MARGIN * radius, upright_offset, axial_extent));
    ON_Xform to_local;
    if (!to_local.ChangeBasis(ON_xy_plane, layout.frame))
	return false;
    for (int index = 0; index < part.m_F.Count(); ++index) {
	if (layout.faces.count(index))
	    continue;
	const auto &face = part.m_F[index];
	ON_BoundingBox hull;
	if (!partition_support_hull(hull, *face.SurfaceOf(), face.OuterLoop()->m_pbox, to_local) || !layout.window.IsDisjoint(hull))
	    return false;
    }
    return true;
}

static floor_node
rolling_ball_stock(const rolling_ball_layout &layout, int segments)
{
    const auto &frame = layout.frame;
    const double radius = layout.radius;
    const double across_offset = layout.across_radius + radius, upright_offset = layout.upright_radius + radius;
    const auto world = [&](const ON_3dPoint &point) {
	return frame.Origin() + point.x * frame.xaxis + point.y * frame.yaxis + point.z * frame.zaxis;
    };
    const auto guards = sweep_window_guards(layout.window, frame);
    auto cutters = std::make_unique<csg_recipe_node>();
    std::vector<ON_2dPoint> lower, upper;
    ON_3dPoint previous;
    std::set<double> stations;
    for (int index = 0; index <= segments; ++index) {
	const double angle = layout.angle * (2.0 * index / segments - 1.0);
	const double rise = across_offset * std::cos(angle);
	const ON_3dPoint local(std::sqrt(upright_offset * upright_offset - rise * rise), rise, across_offset * std::sin(angle));
	const auto center = world(local);
	const double upright_ratio = layout.upright_radius / upright_offset;
	const double across_ratio = layout.across_radius / across_offset;
	lower.emplace_back(local.z, local.x * upright_ratio);
	upper.emplace_back(local.z * across_ratio, local.x);
	stations.insert(lower.back().x);
	stations.insert(upper.back().x);
	floor_add(*cutters, floor_primitive(SPHERE, center, ON_3dVector::ZeroVector, radius));
	if (index)
	    floor_add(*cutters, floor_primitive(CYLINDER, previous, center - previous, radius));
	if (index == 0 || index == segments) {
	    const double outward = index == 0 ? -1.0 : 1.0;
	    floor_add(*cutters, floor_primitive(CYLINDER, center, guards.span * frame.xaxis, radius));
	    floor_add(*cutters, floor_primitive(CYLINDER, center, (outward * guards.span) * frame.zaxis, radius));
	}
	previous = center;
    }

    const auto interpolate = [](const std::vector<ON_2dPoint> &profile, double station) {
	const auto last = std::lower_bound(profile.begin(), profile.end(), station,
	    [](const ON_2dPoint &point, double value) { return point.x < value; });
	if (last == profile.begin())
	    return profile.front().y;
	if (last == profile.end())
	    return profile.back().y;
	const auto first = std::prev(last);
	return first->y + ((station - first->x) / (last->x - first->x)) * (last->y - first->y);
    };
    auto valley = std::make_unique<csg_recipe_node>();
    for (auto first = stations.begin(), last = std::next(first); last != stations.end(); ++first, ++last) {
	const double length = *last - *first;
	if (length <= ON_ZERO_TOLERANCE)
	    continue;
	const double low = interpolate(lower, *first), high = interpolate(upper, *first);
	const double low_slope = (interpolate(lower, *last) - low) / length;
	const double high_slope = (interpolate(upper, *last) - high) / length;
	auto strip = guards.bounded({ON_Plane(world(ON_3dPoint(low, 0, *first)), (-frame.xaxis + low_slope * frame.zaxis).UnitVector()),
	    ON_Plane(world(ON_3dPoint(high, 0, *first)), (frame.xaxis - high_slope * frame.zaxis).UnitVector()),
	    ON_Plane(world(ON_3dPoint(0, 0, *first)), -frame.zaxis), ON_Plane(world(ON_3dPoint(0, 0, *last)), frame.zaxis)});
	if (!floor_add(*valley, std::move(strip)))
	    return nullptr;
    }
    if (valley->children.empty())
	return nullptr;
    const auto cylinder = [&](const ON_3dVector &axis, double size) {
	return guards.cylinder(frame.Origin(), axis, size, world(layout.window.Center()));
    };
    floor_add(*valley, cylinder(frame.xaxis, across_offset), CSG_BOOL_INTERSECT);
    floor_add(*valley, cylinder(frame.zaxis, upright_offset), CSG_BOOL_INTERSECT);
    auto roof = std::make_unique<csg_recipe_node>();
    for (bool across : {true, false}) {
	auto extension = std::make_unique<csg_recipe_node>();
	if (!floor_add(*extension, guards.bounded({ON_Plane(frame.Origin() + radius * frame.yaxis, frame.yaxis)})))
	    return nullptr;
	floor_add(*extension, cylinder(across ? frame.xaxis : frame.zaxis, across ? across_offset : upright_offset), CSG_BOOL_INTERSECT);
	floor_add(*roof, std::move(extension));
    }
    floor_add(*roof, std::move(valley));
    floor_add(*roof, std::move(cutters), CSG_BOOL_SUBTRACT);
    auto stock = std::make_unique<csg_recipe_node>();
    if (!floor_add(*stock, guards.bounded({ON_Plane(frame.Origin(), frame.yaxis)})))
	return nullptr;
    floor_add(*stock, cylinder(frame.xaxis, layout.across_radius));
    floor_add(*stock, cylinder(frame.zaxis, layout.upright_radius));
    floor_add(*stock, std::move(roof));
    auto result = std::make_unique<csg_recipe_node>();
    if (!floor_add(*result, guards.bounded({})))
	return nullptr;
    floor_add(*result, std::move(stock), CSG_BOOL_INTERSECT);
    return result;
}

static bool
check_rolling_ball_stock(double &peak, const csg_recipe_node &stock, const rolling_ball_layout &layout,
    const ON_Brep &part, int blend, double deviation)
{
    ON_Xform to_local;
    if (!to_local.ChangeBasis(ON_xy_plane, layout.frame))
	return false;
    constexpr int CHECK_GRID = 37;
    const rail_profiles profiles;
    const auto contains = [&](const ON_3dPoint &point) { return rounded_end_contains(stock, profiles, point); };
    bool checked_blend = false;
    peak = 0.0;
    for (int index : layout.faces) {
	const auto &face = part.m_F[index];
	std::vector<trimmed_face_sample> samples;
	if (!sample_trimmed_face(samples, face, CHECK_GRID))
	    return false;
	for (const auto &sample : samples) {
	    const auto normal = face.m_bRev ? -sample.normal : sample.normal;
	    const auto inside = sample.position - deviation * normal;
	    const auto outside = sample.position + deviation * normal;
	    if (!layout.window.IsPointIn(to_local * inside, true) || !layout.window.IsPointIn(to_local * outside, true)) {
		if (index == blend)
		    return false;
		continue;
	    }
	    if (!contains(inside) || contains(outside))
		return false;
	    checked_blend |= index == blend;
	    peak = std::max(peak, sampled_boundary_offset(contains, sample.position, normal, -deviation, deviation));
	}
    }
    return checked_blend;
}

static floor_node
rolling_ball_window(floor_node &mask, double &peak, const ON_Brep &part, const csg_recipe_node &corrugation_mask, double deviation)
{
    const floor_topology topology(part);
    for (int index = 0; index < part.m_F.Count(); ++index) {
	rolling_ball_mates mates;
	if (topology.types[index] != SURFACE_GENERAL || !match_rolling_ball(mates, part.m_F[index]))
	    continue;
	rolling_ball_layout layout;
	if (!rolling_ball_layout_from_mates(layout, topology, index, mates))
	    continue;
	const auto &frame = layout.frame;
	bool separate = false;
	for (size_t boundary = 0; boundary < corrugation_mask.params.plane_cnt; ++boundary) {
	    const auto &plane = corrugation_mask.params.planes[boundary];
	    bool outside = true;
	    for (const double across : {layout.window.Min().x, layout.window.Max().x})
		for (const double up : {layout.window.Min().y, layout.window.Max().y})
		    for (const double along : {layout.window.Min().z, layout.window.Max().z}) {
			const auto vertex = frame.Origin() + across * frame.xaxis + up * frame.yaxis + along * frame.zaxis;
			outside &= VDOT(plane, vertex) > plane[3] + floor_recipe_tol;
		    }
	    separate |= outside;
	}
	if (!separate)
	    continue;
	constexpr double MAX_RADIUS_FRACTION = 0.25;
	constexpr std::array<int, 2> SPINE_RESOLUTIONS{32, 64};
	const double limit = std::min(deviation, MAX_RADIUS_FRACTION * layout.radius);
	for (int segments : SPINE_RESOLUTIONS) {
	    auto stock = rolling_ball_stock(layout, segments);
	    if (stock && check_rolling_ball_stock(peak, *stock, layout, part, index, limit)) {
		mask = sweep_window_box(layout.window, frame);
		if (mask)
		    return stock;
	    }
	}
    }
    return nullptr;
}

static csg_audit_json
audit_rolling_ball(const ON_BrepFace &face, double deviation)
{
    rolling_ball_mates mates;
    if (!match_rolling_ball(mates, face))
	return nullptr;
    const auto &rails = mates.rails;
    const auto &caps = mates.caps;
    const double radius = mates.radius;
    const auto offset_error = [&](const ON_3dPoint &center, const ON_Cylinder &rail) {
	return fabs(ON_CrossProduct(center - rail.Center(), rail.Axis()).Length() - rail.circle.Radius() - radius);
    };
    constexpr int sample_grid = 61;
    std::vector<trimmed_face_sample> samples;
    if (!sample_trimmed_face(samples, face, sample_grid))
	return nullptr;

    for (double sign : {1.0, -1.0}) {
	double seam_peak = 0.0;
	for (const auto &cap : caps) {
	    for (int sample = 0; sample <= sample_grid; ++sample) {
		const auto uv = cap.first->PointAt(cap.first->Domain().ParameterAt(static_cast<double>(sample) / sample_grid));
		ON_3dPoint point;
		ON_3dVector normal;
		if (!face.EvNormal(uv.x, uv.y, point, normal))
		    return nullptr;
		seam_peak = std::max(seam_peak, (point + sign * radius * normal).DistanceTo(cap.second.Center()));
	    }
	}
	if (seam_peak >= radius)
	    continue;
	double rail_peak = 0.0;
	for (const auto &sample : samples) {
	    const auto center = sample.position + sign * radius * sample.normal;
	    for (const auto &rail : rails)
		rail_peak = std::max(rail_peak, offset_error(center, rail.second));
	}
	if (rail_peak >= radius)
	    continue;
	return {{"radius_mm", radius}, {"rail_faces", {rails.front().first, rails.back().first}},
	    {"end_centers_mm", {audit_xyz(caps.front().second.Center()), audit_xyz(caps.back().second.Center())}},
	    {"sample_count", samples.size()}, {"sampled_rail_offset_residual_mm", rail_peak},
	    {"sampled_cap_center_residual_mm", seam_peak},
	    {"sampled_residuals_within_limit", std::max(rail_peak, seam_peak) <= deviation}};
    }
    return nullptr;
}

struct offset_cylinder_blend {
    ON_3dPoint origin;
    ON_3dVector lateral, side, rise;
    double radius = 0.0;
    double across_radius = 0.0;
    double upright_radius = 0.0;
    double torus_station = 0.0;
    double end_side = 0.0;
    std::vector<ON_Line> spine;
    std::set<int> mates;

    ON_3dPoint local_point(const ON_3dPoint &point) const
    {
	const auto offset = point - origin;
	return ON_3dPoint(offset * lateral, offset * side, offset * rise);
    }

    bool in_tube(const ON_3dPoint &point) const
    {
	return std::any_of(spine.begin(), spine.end(), [&](const ON_Line &span) {
	    return span.DistanceTo(point, true) <= radius;
	});
    }

    bool in_guarded_stock(const ON_3dPoint &point) const
    {
	const auto local = local_point(point);
	const double axial = local.z;
	const double transverse = local.y;
	const double along = local.x;
	const double radial = std::hypot(along, transverse);
	const double wall = end_side - radius;
	if (radial <= upright_radius || (transverse <= wall && axial <= torus_station - radius &&
	    std::hypot(transverse, axial) <= across_radius))
	    return true;

	const auto end = local_point(spine.back().to);
	const double across_offset = across_radius + radius;
	const double upright_offset = upright_radius + radius;
	if (along < 0.0 || transverse < 0.0 || transverse > end_side || axial > torus_station ||
	    transverse * end.x > along * end_side || (transverse > wall && along > end.x))
	    return false;
	if (std::hypot(along, transverse * across_offset / across_radius) > upright_offset ||
	    std::hypot(axial, transverse * upright_offset / upright_radius) > across_offset)
	    return false;
	if (std::hypot(radial - upright_offset, axial - torus_station) <= radius ||
	    std::hypot(std::hypot(along - end.x, transverse - end_side), std::max(0.0, axial - end.z)) <= radius)
	    return false;
	return !in_tube(point);
    }
};

static bool
offset_cylinder_blend_spine(offset_cylinder_blend &blend, const ON_BrepFace &face)
{
    const auto *loop = face.OuterLoop();
    if (!loop || face.LoopCount() != 1)
	return false;

    std::set<int> neighbors;
    std::vector<ON_Cylinder> cylinders;
    std::vector<ON_Torus> tori;
    std::vector<ON_Plane> planes;
    for (int index = 0; index < loop->TrimCount(); ++index) {
	const auto *mate = rolling_ball_trim_mate(*loop->Trim(index));
	if (!mate)
	    return false;
	if (!neighbors.insert(mate->m_face_index).second)
	    continue;
	ON_Cylinder cylinder;
	ON_Torus torus;
	ON_Plane plane;
	if (mate->IsCylinder(&cylinder, floor_recipe_tol))
	    cylinders.push_back(cylinder);
	else if (mate->IsTorus(&torus, floor_recipe_tol))
	    tori.push_back(torus);
	else if (mate->IsPlanar(&plane, floor_recipe_tol))
	    planes.push_back(plane);
	else
	    return false;
    }
    if (cylinders.size() != 3 || tori.size() != 1 || planes.size() != 1)
	return false;
    const auto &torus = tori.front();
    const auto &wall = planes.front();
    const auto up = torus.Axis();
    const double radius = torus.MinorRadius();
    if (radius <= brep_support_tol)
	return false;

    const ON_Cylinder *upright = nullptr, *across = nullptr, *end = nullptr;
    for (const auto &cylinder : cylinders) {
	const double size = cylinder.circle.Radius();
	if (!end && band_parallel(cylinder.Axis(), up) && NEAR_EQUAL(size, radius, floor_recipe_tol))
	    end = &cylinder;
	else if (!upright && band_parallel(cylinder.Axis(), up) &&
	    ON_CrossProduct(cylinder.Center() - torus.Center(), up).Length() <= floor_recipe_tol &&
	    NEAR_EQUAL(size + radius, torus.MajorRadius(), floor_recipe_tol))
	    upright = &cylinder;
	else if (!across && cylinder.Axis().IsPerpendicularTo(up, ON_SQRT_EPSILON) && size > radius)
	    across = &cylinder;
	else
	    return false;
    }
    if (!upright || !across || !end)
	return false;

    auto lateral = across->Axis();
    const auto origin = across->Center() + ((torus.Center() - across->Center()) * lateral) * lateral;
    if (ON_CrossProduct(torus.Center() - origin, up).Length() > floor_recipe_tol)
	return false;
    const auto end_offset = end->Center() - origin;
    if (end_offset * lateral < 0.0)
	lateral.Reverse();
    auto side = ON_CrossProduct(up, lateral).UnitVector();
    if (end_offset * side < 0.0)
	side.Reverse();
    const auto rise = ((torus.Center() - origin) * up < 0.0) ? -up : up;
    const double torus_station = (torus.Center() - origin) * rise;
    const double across_offset = across->circle.Radius() + radius;
    const double upright_offset = upright->circle.Radius() + radius;
    const double end_side = end_offset * side;
    if (torus_station >= across_offset || end_side <= radius || end_side >= std::min(across_offset, upright_offset) ||
	!band_parallel(wall.Normal(), side) || !NEAR_EQUAL((end->Center() - wall.Origin()) * side, radius, floor_recipe_tol) ||
	!NEAR_EQUAL(std::hypot(end_offset * lateral, end_side), upright_offset, floor_recipe_tol))
	return false;
    const double start_side = std::sqrt(across_offset * across_offset - torus_station * torus_station);
    if (end_side - start_side <= floor_recipe_tol)
	return false;

    const auto center = [&](double station) {
	return origin + station * side + std::sqrt(upright_offset * upright_offset - station * station) * lateral +
	    std::sqrt(across_offset * across_offset - station * station) * rise;
    };
    constexpr int SPANS = 32;
    const ON_Interval stations(start_side, end_side);
    blend.origin = origin;
    blend.lateral = lateral;
    blend.side = side;
    blend.rise = rise;
    blend.radius = radius;
    blend.across_radius = across->circle.Radius();
    blend.upright_radius = upright->circle.Radius();
    blend.torus_station = torus_station;
    blend.end_side = end_side;
    blend.mates = std::move(neighbors);
    auto previous = center(start_side);
    for (int index = 1; index <= SPANS; ++index) {
	const auto next = center(stations.ParameterAt(static_cast<double>(index) / SPANS));
	blend.spine.emplace_back(previous, next);
	previous = next;
    }
    return true;
}

namespace {
struct crossed_rail_slot {
    ON_3dPoint center;
    double radius;
    double floor;
};

struct crossed_rail_layout {
    std::array<offset_cylinder_blend, 4> corners;
    floor_guards guards;
    ON_Interval height;
    ON_Interval width;
    std::set<int> base_cylinders;
    std::vector<crossed_rail_slot> slots;
    double heel = 0.0;
    double base_radius = 0.0;
    int rolled_side = 0;

    const offset_cylinder_blend &frame() const { return corners.front(); }
    ON_3dPoint point(double along, double side, double station) const
    {
	const auto &axes = frame();
	return axes.origin + along * axes.lateral + side * axes.side + station * axes.rise;
    }
};

bool
crossed_rail_read_layout(crossed_rail_layout &layout, const floor_topology &topology, const ON_Plane &low, const ON_Plane &high)
{
    const auto &part = topology.part;
    std::set<int> blend_faces;
    for (int index = 0; index < part.m_F.Count(); ++index) {
	if (topology.types[index] != SURFACE_GENERAL)
	    continue;
	if (blend_faces.size() == layout.corners.size() ||
	    !offset_cylinder_blend_spine(layout.corners[blend_faces.size()], part.m_F[index]))
	    return false;
	blend_faces.insert(index);
    }
    if (blend_faces.size() != layout.corners.size())
	return false;
    const auto &frame = layout.frame();
    if (frame.rise.IsParallelTo(low.Normal(), ON_SQRT_EPSILON) != 1 ||
	frame.rise.IsParallelTo(high.Normal(), ON_SQRT_EPSILON) != -1)
	return false;
    const auto local = [&](const ON_3dPoint &p) { return frame.local_point(p); };
    layout.height.Set(local(low.Origin()).z, local(high.Origin()).z);

    std::set<std::pair<int, int>> quadrants;
    for (const auto &blend : layout.corners) {
	if (blend.origin.DistanceTo(frame.origin) > floor_recipe_tol || !band_parallel(blend.lateral, frame.lateral) ||
	    !band_parallel(blend.side, frame.side) || blend.rise.IsParallelTo(frame.rise, ON_SQRT_EPSILON) != 1 ||
	    !NEAR_EQUAL(blend.radius, frame.radius, floor_recipe_tol) ||
	    !NEAR_EQUAL(blend.across_radius, frame.across_radius, floor_recipe_tol) ||
	    !NEAR_EQUAL(blend.upright_radius, frame.upright_radius, floor_recipe_tol) ||
	    !NEAR_EQUAL(blend.torus_station, frame.torus_station, floor_recipe_tol) ||
	    !NEAR_EQUAL(blend.end_side, frame.end_side, floor_recipe_tol) ||
	    !quadrants.emplace(blend.lateral * frame.lateral > 0.0 ? 1 : -1,
		blend.side * frame.side > 0.0 ? 1 : -1).second)
	    return false;
    }

    constexpr size_t SIDES_PER_AXIS = 2;
    std::vector<double> wall_stations, heel_stations;
    std::vector<ON_Sphere> heel_caps;
    for (int index = 0; index < part.m_F.Count(); ++index) {
	const auto &face = part.m_F[index];
	ON_Plane plane;
	ON_Torus torus;
	ON_Sphere sphere;
	if (face.IsPlanar(&plane, floor_recipe_tol) && band_parallel(plane.Normal(), frame.lateral)) {
	    wall_stations.push_back(local(plane.Origin()).x);
	} else if (face.IsTorus(&torus, floor_recipe_tol)) {
	    const auto center = local(torus.Center());
	    if (!band_parallel(torus.Axis(), frame.rise) || std::hypot(center.x, center.y) > floor_recipe_tol ||
		!NEAR_EQUAL(torus.MinorRadius(), frame.radius, floor_recipe_tol) ||
		!NEAR_EQUAL(torus.MajorRadius(), frame.upright_radius + frame.radius, floor_recipe_tol))
		return false;
	    if (!NEAR_EQUAL(center.z, frame.torus_station, floor_recipe_tol))
		heel_stations.push_back(center.z);
	} else if (face.IsSphere(&sphere, floor_recipe_tol)) {
	    heel_caps.push_back(sphere);
	}
    }
    if (wall_stations.size() != SIDES_PER_AXIS || heel_stations.size() != SIDES_PER_AXIS || heel_caps.size() != SIDES_PER_AXIS ||
	!NEAR_EQUAL(heel_stations.front(), heel_stations.back(), floor_recipe_tol))
	return false;
    layout.width.Set(std::min(wall_stations.front(), wall_stations.back()), std::max(wall_stations.front(), wall_stations.back()));
    layout.heel = heel_stations.front();
    const double floor = layout.heel - frame.radius;
    const double shoulder = frame.torus_station - frame.radius;
    if (!layout.width.Includes(0.0, true) || layout.height.Min() >= floor || layout.heel >= shoulder ||
	frame.torus_station >= layout.height.Max())
	return false;
    std::set<int> cap_ends;
    for (const auto &cap : heel_caps) {
	const auto center = local(cap.Center());
	const int side = center.y > 0.0 ? 1 : -1;
	if ((layout.rolled_side && layout.rolled_side != side) ||
	    !NEAR_EQUAL(std::hypot(center.x, center.y), frame.upright_radius + frame.radius, floor_recipe_tol) ||
	    !NEAR_EQUAL(fabs(center.y), frame.end_side, floor_recipe_tol) ||
	    !NEAR_EQUAL(center.z, layout.heel, floor_recipe_tol) || !NEAR_EQUAL(cap.Radius(), frame.radius, floor_recipe_tol) ||
	    !cap_ends.insert(center.x > 0.0 ? 1 : -1).second)
	    return false;
	layout.rolled_side = side;
    }

    std::set<int> slot_ends;
    for (int index = 0; index < part.m_F.Count(); ++index) {
	ON_Cylinder cylinder;
	if (!part.m_F[index].IsCylinder(&cylinder, floor_recipe_tol) || !band_parallel(cylinder.Axis(), frame.rise))
	    continue;
	const auto center = local(cylinder.Center());
	const double radius = cylinder.circle.Radius();
	if (std::hypot(center.x, center.y) <= floor_recipe_tol) {
	    if (NEAR_EQUAL(radius, frame.upright_radius, floor_recipe_tol))
		continue;
	    if (radius <= frame.upright_radius + frame.radius ||
		(!layout.base_cylinders.empty() && !NEAR_EQUAL(radius, layout.base_radius, floor_recipe_tol)))
		return false;
	    layout.base_radius = radius;
	    layout.base_cylinders.insert(index);
	    continue;
	}
	if (NEAR_EQUAL(radius, frame.radius, floor_recipe_tol))
	    continue;
	if (!NEAR_ZERO(center.y, floor_recipe_tol) || fabs(center.x) - radius <= frame.upright_radius + frame.radius ||
	    !layout.width.Includes(center.x, true) || !slot_ends.insert(center.x > 0.0 ? 1 : -1).second)
	    return false;
	std::set<int> sides;
	bool roof = false;
	double slot_floor = floor;
	for (int neighbor : topology.links[index]) {
	    ON_Plane plane;
	    if (!part.m_F[neighbor].IsPlanar(&plane, floor_recipe_tol))
		return false;
	    const auto station = local(plane.Origin());
	    if (band_parallel(plane.Normal(), frame.side) && NEAR_EQUAL(fabs(station.y), radius, floor_recipe_tol)) {
		if (!sides.insert(station.y > 0.0 ? 1 : -1).second)
		    return false;
	    } else if (band_parallel(plane.Normal(), frame.rise)) {
		if (NEAR_EQUAL(station.z, shoulder, floor_recipe_tol))
		    roof = true;
		else if (station.z > floor && station.z < shoulder && NEAR_EQUAL(slot_floor, floor, floor_recipe_tol))
		    slot_floor = station.z;
		else
		    return false;
	    } else {
		return false;
	    }
	}
	if (!roof || slot_floor <= floor || sides.size() != SIDES_PER_AXIS)
	    return false;
	layout.slots.push_back({cylinder.Center(), radius, slot_floor});
    }
    if (layout.base_cylinders.size() != SIDES_PER_AXIS || layout.slots.size() != SIDES_PER_AXIS ||
	!layout.width.Includes(-frame.upright_radius - frame.radius, true) ||
	!layout.width.Includes(frame.upright_radius + frame.radius, true))
	return false;
    layout.guards = bounded_recipe_guards(part, ON_Plane(frame.origin, frame.lateral, frame.side));
    return true;
}

floor_node
crossed_rail_ellipse(const floor_guards &guards, const ON_3dPoint &origin, const ON_3dVector &axis,
    const ON_3dVector &first, const ON_3dVector &second)
{
    auto result = floor_primitive(ELLIPTICAL_CYLINDER, origin - guards.span * axis, (2.0 * guards.span) * axis, 0.0);
    BN_VMOVE(result->params.u_vec, first);
    BN_VMOVE(result->params.v_vec, second);
    return result;
}

bool
crossed_rail_corners(csg_recipe_node &shell, const crossed_rail_layout &layout)
{
    const auto &frame = layout.frame();
    const double radius = frame.radius;
    const double floor = layout.heel - radius;
    const double wide_upright = frame.upright_radius + radius;
    const double wide_across = frame.across_radius + radius;
    const double wall = frame.end_side - radius;
    for (const auto &blend : layout.corners) {
	const auto endpoint = blend.local_point(blend.spine.back().to);
	const auto &along = blend.lateral;
	const auto &side = blend.side;
	const auto &up = blend.rise;
	const auto world = [&](double x, double y, double z) { return blend.origin + x * along + y * side + z * up; };
	const bool rolled = (side * frame.side) * layout.rolled_side > 0.0;
	const ON_Plane sector(blend.origin, (-blend.end_side * along + endpoint.x * side).UnitVector());
	const auto envelope = [&](double lower, double upper) {
	    return std::vector<ON_Plane>{sector, ON_Plane(blend.origin, -along), ON_Plane(blend.origin, -side),
		ON_Plane(world(0, blend.end_side, 0), side), ON_Plane(world(0, 0, lower), -up), ON_Plane(world(0, 0, upper), up)};
	};
	const auto leg = [&](double start) {
	    return floor_primitive(CYLINDER, world(endpoint.x, blend.end_side, start), (endpoint.z - start) * up, radius);
	};
	const auto upright = [&]() { return layout.guards.cylinder(blend.origin, up, wide_upright, world(0, 0, layout.heel)); };
	auto lower_planes = envelope(floor, layout.heel);
	lower_planes.emplace_back(world(endpoint.x, 0, 0), along);
	auto lower = std::make_unique<csg_recipe_node>();
	if (!floor_add(*lower, layout.guards.bounded(std::move(lower_planes))))
	    return false;
	floor_add(*lower, upright(), CSG_BOOL_INTERSECT);
	floor_add(*lower, rolled ? floor_primitive(SPHERE, world(endpoint.x, blend.end_side, layout.heel), ON_3dVector::ZeroVector, radius) : leg(floor), CSG_BOOL_SUBTRACT);
	floor_add(shell, std::move(lower));

	auto domain = std::make_unique<csg_recipe_node>();
	if (!floor_add(*domain, layout.guards.bounded({ON_Plane(world(0, wall, 0), side)})) ||
	    !floor_add(*domain, layout.guards.bounded({ON_Plane(world(endpoint.x, 0, 0), along)})))
	    return false;
	auto upper = std::make_unique<csg_recipe_node>();
	if (!floor_add(*upper, layout.guards.bounded(envelope(layout.heel, blend.torus_station))))
	    return false;
	floor_add(*upper, std::move(domain), CSG_BOOL_INTERSECT);
	floor_add(*upper, crossed_rail_ellipse(layout.guards, world(0, 0, layout.heel), up,
	    wide_upright * along, (wide_upright * frame.across_radius / wide_across) * side), CSG_BOOL_INTERSECT);
	floor_add(*upper, crossed_rail_ellipse(layout.guards, blend.origin, along,
	    wide_across * up, (wide_across * frame.upright_radius / wide_upright) * side), CSG_BOOL_INTERSECT);
	auto cutter = std::make_unique<csg_recipe_node>();
	floor_add(*cutter, floor_primitive(TORUS, world(0, 0, blend.torus_station), up, wide_upright, radius));
	floor_add(*cutter, leg(layout.heel));
	floor_add(*cutter, floor_primitive(SPHERE, blend.spine.front().from, ON_3dVector::ZeroVector, radius));
	for (const auto &span : blend.spine) {
	    floor_add(*cutter, floor_primitive(CYLINDER, span.from, span.Direction(), radius));
	    floor_add(*cutter, floor_primitive(SPHERE, span.to, ON_3dVector::ZeroVector, radius));
	}
	floor_add(*upper, std::move(cutter), CSG_BOOL_SUBTRACT);
	floor_add(shell, std::move(upper));
    }
    return true;
}

floor_node
crossed_rail_stock(const crossed_rail_layout &layout)
{
    const auto &frame = layout.frame();
    const auto &up = frame.rise;
    const auto &side = frame.side;
    const auto &along = frame.lateral;
    const double radius = frame.radius;
    const double wall = frame.end_side - radius;
    const double floor = layout.heel - radius;
    const auto axial = [&](double low, double high, double size) {
	return floor_primitive(CYLINDER, layout.point(0, 0, low), (high - low) * up, size);
    };
    const auto strip = [&](double low, double high, double left, double right) {
	return layout.guards.bounded({ON_Plane(layout.point(0, left, 0), -side), ON_Plane(layout.point(0, right, 0), side),
	    ON_Plane(layout.point(0, 0, low), -up), ON_Plane(layout.point(0, 0, high), up)});
    };
    auto shell = std::make_unique<csg_recipe_node>();
    floor_add(*shell, axial(layout.heel, layout.height.Max(), frame.upright_radius));
    auto saddle = std::make_unique<csg_recipe_node>();
    if (!floor_add(*saddle, strip(layout.heel, frame.torus_station - radius, -wall, wall)))
	return nullptr;
    floor_add(*saddle, layout.guards.cylinder(frame.origin, along, frame.across_radius, frame.origin), CSG_BOOL_INTERSECT);
    floor_add(*shell, std::move(saddle));
    auto heel = std::make_unique<csg_recipe_node>();
    floor_add(*heel, axial(floor, layout.heel, frame.upright_radius + radius));
    floor_add(*heel, floor_primitive(TORUS, layout.point(0, 0, layout.heel), up, frame.upright_radius + radius, radius), CSG_BOOL_SUBTRACT);
    floor_add(*shell, std::move(heel));
    auto lip = std::make_unique<csg_recipe_node>();
    if (!floor_add(*lip, strip(floor, layout.heel, layout.rolled_side > 0 ? -wall : -frame.end_side,
	    layout.rolled_side > 0 ? frame.end_side : wall)))
	return nullptr;
    const auto lip_center = layout.point(0, layout.rolled_side * frame.end_side, layout.heel);
    floor_add(*lip, layout.guards.cylinder(lip_center, along, radius, lip_center), CSG_BOOL_SUBTRACT);
    floor_add(*shell, std::move(lip));
    if (!crossed_rail_corners(*shell, layout))
	return nullptr;
    floor_add(*shell, axial(layout.height.Min(), floor, layout.base_radius));
    if (!floor_add(*shell, layout.guards.bounded({ON_Plane(layout.point(layout.width.Min(), 0, 0), -along),
	    ON_Plane(layout.point(layout.width.Max(), 0, 0), along)}), CSG_BOOL_INTERSECT))
	return nullptr;
    for (const auto &slot : layout.slots) {
	const auto center = frame.local_point(slot.center);
	const auto outward = center.x > 0.0 ? along : -along;
	const double top = layout.height.Max() + radius;
	auto cutter = std::make_unique<csg_recipe_node>();
	floor_add(*cutter, floor_primitive(CYLINDER, layout.point(center.x, 0, slot.floor), (top - slot.floor) * up, slot.radius));
	if (!floor_add(*cutter, layout.guards.bounded({ON_Plane(layout.point(center.x, 0, 0), -outward),
	    ON_Plane(layout.point(0, slot.radius, 0), side), ON_Plane(layout.point(0, -slot.radius, 0), -side),
	    ON_Plane(layout.point(0, 0, slot.floor), -up), ON_Plane(layout.point(0, 0, top), up)})))
	    return nullptr;
	floor_add(*shell, std::move(cutter), CSG_BOOL_SUBTRACT);
    }
    return shell;
}

bool
crossed_rail_base_trimmed(const ON_BrepFace &face, const crossed_rail_layout &layout)
{
    const double lower = layout.height.Min() - brep_support_tol;
    const double upper = layout.heel - layout.frame().radius + brep_support_tol;
    for (int loop_index = 0; loop_index < face.LoopCount(); ++loop_index) {
	const auto *loop = face.Loop(loop_index);
	for (int trim_index = 0; trim_index < loop->TrimCount(); ++trim_index) {
	    const auto *edge = loop->Trim(trim_index)->Edge();
	    ON_NurbsCurve curve;
	    if (!edge || !edge->GetNurbForm(curve))
		return false;
	    for (int index = 0; index < curve.CVCount(); ++index) {
		ON_3dPoint point;
		if (!curve.GetCV(index, point) || !(curve.Weight(index) > 0.0))
		    return false;
		const double height = layout.frame().local_point(point).z;
		if (height < lower || height > upper)
		    return false;
	    }
	}
    }
    return true;
}

bool
crossed_rail_base_samples(std::vector<trimmed_face_sample> &samples, const floor_topology &topology,
    int index, const crossed_rail_layout &layout, int grid)
{
    if (!crossed_rail_base_trimmed(topology.part.m_F[index], layout))
	return false;
    const auto &frame = layout.frame();
    const double lower = layout.height.Min(), upper = layout.heel - frame.radius;
    ON_Arc lower_arc, upper_arc;
    bool have_lower = false, have_upper = false;
    for (int mate : topology.mates(index, SURFACE_PLANE)) {
	ON_Plane plane;
	if (!topology.part.m_F[mate].IsPlanar(&plane, floor_recipe_tol) || !band_parallel(plane.Normal(), frame.rise))
	    continue;
	const double station = frame.local_point(plane.Origin()).z;
	if (NEAR_EQUAL(station, lower, floor_recipe_tol)) {
	    if (have_lower || !topology.rim(lower_arc, index, mate))
		return false;
	    have_lower = true;
	} else if (NEAR_EQUAL(station, upper, floor_recipe_tol)) {
	    if (have_upper || !topology.rim(upper_arc, index, mate))
		return false;
	    have_upper = true;
	}
    }
    if (!have_lower || !have_upper || !NEAR_EQUAL(lower_arc.Radius(), layout.base_radius, floor_recipe_tol) ||
	!NEAR_EQUAL(upper_arc.Radius(), layout.base_radius, floor_recipe_tol))
	return false;
    const auto offset = (upper - lower) * frame.rise;
    const auto start = lower_arc.StartPoint() + offset;
    const auto end = lower_arc.EndPoint() + offset;
    const bool reversed = start.DistanceTo(upper_arc.EndPoint()) < start.DistanceTo(upper_arc.StartPoint());
    if (start.DistanceTo(reversed ? upper_arc.EndPoint() : upper_arc.StartPoint()) > floor_recipe_tol ||
	end.DistanceTo(reversed ? upper_arc.StartPoint() : upper_arc.EndPoint()) > floor_recipe_tol ||
	(lower_arc.MidPoint() + offset).DistanceTo(upper_arc.MidPoint()) > floor_recipe_tol)
	return false;
    for (int step = 0; step < grid; ++step) {
	const auto point = lower_arc.PointAt(lower_arc.Domain().ParameterAt((step + 0.5) / grid));
	samples.push_back({point + 0.5 * offset, (point - lower_arc.Center()).UnitVector(), false});
    }
    return true;
}
}

static floor_node
crossed_rail_middle(const ON_Brep &part, const ON_Plane &low, const ON_Plane &high, double deviation, struct bu_vls *msgs)
{
    const floor_topology topology(part);
    crossed_rail_layout layout;
    if (!crossed_rail_read_layout(layout, topology, low, high))
	return nullptr;
    auto stock = crossed_rail_stock(layout);
    if (!stock)
	return nullptr;

    const rail_profiles profiles;
    const auto contains = [&](const ON_3dPoint &point) { return rounded_end_contains(*stock, profiles, point); };
    constexpr int FACE_GRID = 37;
    double peak = 0.0;
    for (int index = 0; index < part.m_F.Count(); ++index) {
	const auto &face = part.m_F[index];
	const bool base = layout.base_cylinders.count(index);
	std::vector<trimmed_face_sample> samples;
	if (!(base ? crossed_rail_base_samples(samples, topology, index, layout, FACE_GRID) : sample_trimmed_face(samples, face, FACE_GRID)))
	    return nullptr;
	bool checked = false;
	for (const auto &sample : samples) {
	    if (sample.on_trim)
		continue;
	    const auto normal = !base && face.m_bRev ? -sample.normal : sample.normal;
	    if (!drafted_probe(peak, contains, sample.position, normal, deviation)) {
		if (msgs)
		    bu_vls_printf(msgs, "Crossed-rail stock rejected at face %d (%.9g, %.9g, %.9g)\n", index,
			sample.position.x, sample.position.y, sample.position.z);
		return nullptr;
	    }
	    checked = true;
	}
	if (!checked)
	    return nullptr;
    }
    constexpr int SEAM_GRID = 31;
    const auto seam_normal = [&](ON_3dPoint &position, ON_3dVector &normal, const ON_BrepTrim &trim, const ON_3dPoint &point) {
	if (!layout.base_cylinders.count(trim.Face()->m_face_index))
	    return drafted_seam_sample(position, normal, trim, point, deviation);
	const auto local = layout.frame().local_point(point);
	const auto radial = local.x * layout.frame().lateral + local.y * layout.frame().side;
	position = point;
	normal = radial.UnitVector();
	return fabs(radial.Length() - layout.base_radius) <= brep_support_tol;
    };
    for (int index = 0; index < part.m_E.Count(); ++index) {
	const auto &edge = part.m_E[index];
	if (edge.TrimCount() != 2)
	    return nullptr;
	for (int step = 0; step < SEAM_GRID; ++step) {
	    const auto point = edge.PointAt(edge.Domain().ParameterAt((step + 0.5) / SEAM_GRID));
	    ON_3dPoint first, second;
	    ON_3dVector first_normal, second_normal;
	    const bool first_match = seam_normal(first, first_normal, *edge.Trim(0), point);
	    const bool second_match = seam_normal(second, second_normal, *edge.Trim(1), point);
	    if (!first_match || !second_match) {
		if (msgs)
		    bu_vls_printf(msgs, "Crossed-rail trims disagree at edge %d of faces %d and %d (%.9g, %.9g mm)\n", index,
			edge.Trim(0)->Face()->m_face_index, edge.Trim(1)->Face()->m_face_index, first.DistanceTo(point), second.DistanceTo(point));
		return nullptr;
	    }
	    auto outward = first_normal + second_normal;
	    if (!outward.Unitize() || !drafted_probe(peak, contains, point, outward, deviation)) {
		if (msgs)
		    bu_vls_printf(msgs, "Crossed-rail stock rejected at edge %d (%.9g, %.9g, %.9g)\n", index,
			point.x, point.y, point.z);
		return nullptr;
	    }
	}
    }
    if (msgs)
	bu_vls_printf(msgs, "Approximated a closed crossed-rail shell (sampled maximum %.9g mm)\n", peak);
    return stock;
}

static csg_audit_json
audit_offset_cylinder_blend(const ON_BrepFace &face, double deviation)
{
    offset_cylinder_blend blend;
    if (!offset_cylinder_blend_spine(blend, face))
	return nullptr;

    std::vector<trimmed_face_sample> samples;
    constexpr int SAMPLE_GRID = 61;
    if (!sample_trimmed_face(samples, face, SAMPLE_GRID))
	return nullptr;
    const auto contains = [&](const ON_3dPoint &point) { return blend.in_tube(point); };
    const auto stock = [&](const ON_3dPoint &point) { return blend.in_guarded_stock(point); };
    constexpr double MAX_RADIUS_FRACTION = 0.25;
    const double window = MAX_RADIUS_FRACTION * blend.radius;
    const double requested = std::min(window, deviation);
    double interior_peak = 0.0;
    double seam_peak = 0.0;
    double stock_peak = 0.0;
    size_t seam_count = 0;
    size_t stock_misses = 0;
    const auto check_stock = [&](const trimmed_face_sample &sample, const ON_BrepFace &source) {
	const auto outward = source.m_bRev ? -sample.normal : sample.normal;
	if (!stock(sample.position - requested * outward) || stock(sample.position + requested * outward))
	    ++stock_misses;
	else
	    stock_peak = std::max(stock_peak, sampled_boundary_offset(stock, sample.position, outward, -requested, requested));
    };
    ON_BoundingBox blend_bounds;
    for (const auto &sample : samples) {
	const auto crosses = [&](double span) {
	    return contains(sample.position - span * sample.normal) != contains(sample.position + span * sample.normal);
	};
	const double span = crosses(requested) ? requested : window;
	if (!crosses(span))
	    return nullptr;
	const double offset = sampled_boundary_offset(contains, sample.position, sample.normal, -span, span);
	if (sample.on_trim) {
	    seam_peak = std::max(seam_peak, offset);
	    ++seam_count;
	} else {
	    interior_peak = std::max(interior_peak, offset);
	}
	check_stock(sample, face);
	blend_bounds.Set(blend.local_point(sample.position), blend_bounds.IsValid());
    }
    if (!seam_count || seam_count == samples.size())
	return nullptr;

    const ON_3dVector padding(blend.radius, blend.radius, blend.radius);
    const ON_BoundingBox mate_window(blend_bounds.Min() - padding, blend_bounds.Max() + padding);
    size_t sampled_mates = 0;
    size_t mate_samples = 0;
    const auto *brep = face.Brep();
    for (int index : blend.mates) {
	const auto &mate = brep->m_F[index];
	std::vector<trimmed_face_sample> local_samples;
	if (!sample_trimmed_face(local_samples, mate, SAMPLE_GRID))
	    continue;
	const size_t before = mate_samples;
	for (const auto &sample : local_samples) {
	    if (sample.on_trim || !mate_window.IsPointIn(blend.local_point(sample.position), true))
		continue;
	    check_stock(sample, mate);
	    ++mate_samples;
	}
	sampled_mates += mate_samples > before;
    }
    return {{"radius_mm", blend.radius}, {"spine_segments", blend.spine.size()},
	{"interior_sample_count", samples.size() - seam_count}, {"seam_sample_count", seam_count},
	{"sampled_interior_normal_offset_mm", interior_peak}, {"sampled_seam_normal_offset_mm", seam_peak},
	{"sampled_within_limit", std::max(interior_peak, seam_peak) <= deviation},
	{"guarded_stock", {{"sample_limit_mm", requested}, {"samples_outside_limit", stock_misses}, {"mating_sample_count", mate_samples},
	    {"mating_faces_sampled", sampled_mates}, {"mating_face_count", blend.mates.size()},
	    {"sampled_max_bracketed_mm", stock_peak}, {"sampled_within_limit", stock_misses == 0 && sampled_mates == blend.mates.size()}}}};
}

static csg_audit_json
audit_trim_pullbacks(const ON_BrepEdge &edge)
{
    auto results = csg_audit_json::array();
    ON_NurbsCurve curve;
    const bool have_curve = edge.GetNurbForm(curve) != 0;
    for (int index = 0; index < edge.TrimCount(); ++index) {
	const auto &trim = *edge.Trim(index);
	double peak = 0.0;
	const int checked = have_curve ? sample_trim_pullback(peak, trim, curve) : 0;
	results.push_back({{"trim", trim.m_trim_index}, {"face", trim.Face()->m_face_index},
	    {"sample_count", checked}, {"sampled_max_mm", checked == trim_pullback_sample_count ? csg_audit_json(peak) : csg_audit_json(nullptr)}});
    }
    return results;
}

static void
audit_topology(csg_audit_json &audit, const ON_Brep &brep, const std::vector<surface_t> &types,
    double max_deviation_mm)
{
    auto &faces = audit["faces"];
    std::vector<torus_seam_fit> seam_fits(max_deviation_mm > 0.0 ? brep.m_F.Count() : 0);
    for (int index = 0; index < brep.m_F.Count(); ++index) {
	const ON_BrepFace &face = brep.m_F[index];
	const ON_Surface &surface = *face.SurfaceOf();
	csg_audit_json entry = {{"face", index}, {"surface", face.m_si},
	    {"outer_loop", face.OuterLoop() ? face.OuterLoop()->m_loop_index : -1},
	    {"loops", audit_indices(face.m_li.Array(), face.m_li.Count())},
	    {"support", audit_support(surface, types[index], brep_support_tol)}};
	const double legacy_limit = std::numeric_limits<double>::infinity();
	const surface_t legacy_type = GetSurfaceType(&surface, legacy_limit);
	if (legacy_type != types[index])
	    entry["legacy_support"] = audit_support(surface, legacy_type, legacy_limit);
	if (const ON_RevSurface *revolution = ON_RevSurface::Cast(&surface)) {
	    entry["revolution"] = {{"origin", audit_xyz(revolution->m_axis.from)},
		{"axis", audit_xyz(revolution->m_axis.Direction().UnitVector())},
		{"sweep_rad", revolution->m_angle.Length()}};
	}
	const bool inspect_support = entry["support"].is_null() || legacy_type != types[index];
	if (inspect_support) {
	    if (!entry.contains("revolution")) {
		entry["revolution"] = nullptr;
		ON_Line axis;
		double sweep = 0.0;
		ON_NurbsCurve *profile = nullptr;
		if (exact_revolution_surface(&axis, &sweep, &profile, &surface)) {
		    entry["revolution"] = {{"origin", audit_xyz(axis.from)},
			{"axis", audit_xyz(axis.Direction().UnitVector())},
			{"sweep_rad", sweep}, {"inferred", true}};
		}
		delete profile;
	    }
	}
	if (inspect_support || (max_deviation_mm > 0.0 && types[index] != SURFACE_PLANE)) {
	    entry["translation"] = nullptr;
	    int direction = -1;
	    ON_3dVector translation;
	    if (exact_translational_surface(&surface, &direction, &translation)) {
		entry["translation"] = {{"parameter_direction", direction},
		    {"vector_mm", audit_xyz(translation)}};
	    } else if (max_deviation_mm > 0.0) {
		ON_NurbsSurface nurbs;
		const bool same_parameters = surface.GetNurbForm(nurbs) == 1;
		const double bound = same_parameters ?
		    fit_translational_surface(direction, translation, nurbs) :
		    std::numeric_limits<double>::infinity();
		entry["near_translation"] = nullptr;
		if (std::isfinite(bound))
		    entry["near_translation"] = {{"parameter_direction", direction},
			{"vector_mm", audit_xyz(translation)}, {"support_deviation_bound_mm", bound},
			{"within_limit", bound <= max_deviation_mm}};
		if (same_parameters && types[index] == SURFACE_GENERAL && nurbs.Degree(0) > 1 && nurbs.Degree(1) > 1) {
		    auto rolling_ball = audit_rolling_ball(face, max_deviation_mm);
		    if (!rolling_ball.is_null())
			entry["rolling_ball_fit"] = std::move(rolling_ball);
		    auto tube = audit_offset_cylinder_blend(face, max_deviation_mm);
		    if (!tube.is_null())
			entry["offset_cylinder_blend_fit"] = std::move(tube);
		    entry["torus_fit"] = nullptr;
		    torus_face_fit fit;
		    auto &seamed = seam_fits[index];
		    if (fit_torus_face(&fit, seamed, face))
			entry["torus_fit"] = audit_torus_fit(fit, max_deviation_mm);
		    if (seamed.fit.sample_count) {
			entry["torus_cylinder_seam_fit"] = audit_torus_fit(seamed.fit, max_deviation_mm);
			entry["torus_cylinder_seam_fit"]["edges"] = {seamed.edges[0], seamed.edges[1]};
		    }
		}
	    }
	}
	faces.push_back(std::move(entry));
    }
    if (!seam_fits.empty()) {
	audit_torus_corners(faces, brep, types, seam_fits, max_deviation_mm);
	audit_drafted_roll_bands(audit, brep, seam_fits);
    }

    auto &edges = audit["edges"];
    for (int index = 0; index < brep.m_E.Count(); ++index) {
	const ON_BrepEdge &edge = brep.m_E[index];
	auto incident_loops = csg_audit_json::array();
	auto incident_faces = csg_audit_json::array();
	for (int trim = 0; trim < edge.TrimCount(); ++trim) {
	    const auto &mate = *edge.Trim(trim);
	    incident_loops.push_back(mate.m_li);
	    incident_faces.push_back(mate.Face()->m_face_index);
	}
	csg_audit_json entry = {{"edge", index}, {"loops", std::move(incident_loops)},
	    {"faces", std::move(incident_faces)}, {"vertices", {edge.m_vi[0], edge.m_vi[1]}},
	    {"circle", nullptr}};
	ON_Arc arc;
	if (partition_edge_arc(arc, edge)) {
	    entry["circle"] = {{"center", audit_xyz(arc.Center())},
		{"axis", audit_xyz(arc.plane.Normal())},
		{"radius_mm", arc.Radius()}, {"sweep_rad", arc.AngleRadians()}};
	}
	if (max_deviation_mm > 0.0)
	    entry["trim_pullbacks"] = audit_trim_pullbacks(edge);
	edges.push_back(std::move(entry));
    }
}

static void
audit_hierarchy(csg_audit_json &audit, const struct bu_ptbl *islands)
{
    for (size_t index = 0; index < BU_PTBL_LEN(islands); ++index) {
	const auto *island = (const struct subbrep_island_data *)BU_PTBL_GET(islands, index);
	auto subtractions = csg_audit_json::array();
	for (size_t child = 0; child < BU_PTBL_LEN(island->subtractions); ++child) {
	    const auto *cut = (const struct subbrep_island_data *)BU_PTBL_GET(island->subtractions, child);
	    subtractions.push_back(audit_indices(cut->island_loops, cut->island_loops_cnt));
	}
	std::sort(subtractions.begin(), subtractions.end());
	audit["islands"][index]["subtractions"] = std::move(subtractions);
	audit["islands"][index]["generated_island_id"] = island->island_id;
    }
}

static struct bu_ptbl *
brep_to_csg_impl(struct bu_vls *msgs, const ON_Brep *brep, csg_audit_json *audit, double max_deviation_mm = 0.0)
{

    /* Number of successful conversion operations */
    int successes = 0;
    /* Overall object counter */
    int obj_cnt = 0;
    const int object_limit = max_deviation_mm > 0.0 && !audit ? csg_approximate_object_limit : csg_exact_object_limit;
    /* Container to hold island data structures */
    struct bu_ptbl *subbreps;

    // Before we get started, check the B-Rep trims.  If we have boundary
    // trims in the B-Rep, that means something isn't closed and we probably
    // have a non-closed volume. Not representable - bail.
    for (int i = 0; i < brep->m_T.Count(); i++) {
	if (brep->m_T[i].m_type == ON_BrepTrim::boundary) {
	    if (msgs) bu_vls_printf(msgs, "Found unmated trim curve - B-Rep is probably not a solid, skip.\n");
	    if (audit) {
		(*audit)["status"] = "open_boundary";
		(*audit)["boundary_trim"] = i;
	    }
	    return NULL;
	}
    }

    BU_GET(subbreps, struct bu_ptbl);
    bu_ptbl_init(subbreps, 8, "subbrep table");

    // Characterize all face surface types once
    int torus_face = -1;
    std::vector<surface_t> face_surface_types(brep->m_F.Count());
    for (int i = 0; i < brep->m_F.Count(); i++) {
	face_surface_types[i] = GetSurfaceType(brep->m_F[i].SurfaceOf());
	if (torus_face < 0 && face_surface_types[i] == SURFACE_TORUS)
	    torus_face = i;
    }
    if (audit)
	audit_topology(*audit, *brep, face_surface_types, max_deviation_mm);

    if (torus_face >= 0) {
	struct subbrep_island_data *solid;
	BU_GET(solid, struct subbrep_island_data);
	subbrep_island_init(solid, brep);
	solid->obj_cnt = &obj_cnt;
	const bool matched = closed_brep_revolution(solid, face_surface_types.data(), torus_face);
	if (audit)
	    (*audit)["whole_brep_revolution"] = matched ? "matched" : "no_match";
	if (matched) {
	    set_key(solid->key, solid->island_loops_cnt, solid->island_loops);
	    solid->island_id = obj_cnt++;
	    *solid->bbox = brep->BoundingBox();
	    solid->obj_cnt = NULL;
	    bu_ptbl_ins(subbreps, (long *)solid);
	    if (audit) {
		island_faces_characterize(solid);
		auto attempts = csg_audit_json::array();
		audit_attempt(&attempts, "whole_brep_revolution", true);
		audit_island(*audit, *solid, std::move(attempts), "");
		audit_hierarchy(*audit, subbreps);
	    }
	    return subbreps;
	}
	subbrep_island_free(solid);
	BU_PUT(solid, struct subbrep_island_data);
    }

    // Use the loops to identify subbreps
    std::set<int> brep_loops;
    /* Build a set of loops.  All loops will be assigned to a subbrep */
    for (int i = 0; i < brep->m_L.Count(); i++) {
	brep_loops.insert(i);
    }

    while (!brep_loops.empty()) {
	std::set<int> loops;
	std::queue<int> todo;

	/* For each iteration, we have a new island */
	struct subbrep_island_data *sb = NULL;
	BU_GET(sb, struct subbrep_island_data);
	subbrep_island_init(sb, brep);

	// Seed the queue with the first loop in the set
	std::set<int>::iterator top = brep_loops.begin();
	todo.push(*top);

	// Process the queue
	while(!todo.empty()) {
	    const ON_BrepLoop *loop = &(brep->m_L[todo.front()]);
	    loops.insert(todo.front());
	    brep_loops.erase(todo.front());
	    todo.pop();
	    for (int ti = 0; ti < loop->m_ti.Count(); ti++) {
		const ON_BrepTrim *trim = &(brep->m_T[loop->m_ti[ti]]);
		if (trim->m_ei == -1)
		    continue;
		const ON_BrepEdge *edge = &(brep->m_E[trim->m_ei]);
		if (edge && edge->TrimCount() > 0) {
		    for (int j = 0; j < edge->TrimCount(); j++) {
			int li = edge->Trim(j)->Loop()->m_loop_index;
			if (loops.find(li) == loops.end()) {
			    todo.push(li);
			    loops.insert(li);
			    brep_loops.erase(li);
			}
		    }
		}
	    }
	}


	// Pass the counter pointer through in case sub-objects need
	// to generate IDs as well.
	sb->obj_cnt = &obj_cnt;

	// Pass along shared data
	sb->brep = brep;
	sb->face_surface_types = face_surface_types.data();

	// Assign loop set to island
	set_to_array(&(sb->island_loops), &(sb->island_loops_cnt), &loops);

	// Assemble the set of faces, characterize face-from-outer-loop (fol)
	// and face-from-inner-loop (fil) faces in the island.
	island_faces_characterize(sb);

	// Get key based on loop indices
	set_key(sb->key, sb->island_loops_cnt, sb->island_loops);
	auto attempts = audit ? csg_audit_json::array() : csg_audit_json();
	auto *trace = audit ? &attempts : nullptr;
	const size_t diagnostics_start = audit ? bu_vls_strlen(msgs) : 0;
	const auto record = [&](bool rejected = false) {
	    if (audit)
		audit_island(*audit, *sb, std::move(attempts), bu_vls_addr(msgs) + diagnostics_start, rejected);
	};

	// The boolean test of the subbrep serves several functions:
	//
	// 1.  Determines what to do boolean wise with B-Rep islands
	// 2.  Identifies self intersecting subbrep shapes, which trigger a conversion hault.
	// 3.  Serve as a sanity check for the CSG routines, which do their own boolean resolution
	//     tests as well.
	int bool_flag = subbrep_brep_boolean(sb);

	// Self intersection is fatal;
	if (bool_flag == -2) {
	    if (msgs) bu_vls_printf(msgs, "Self intersecting island %s, haulting conversion\n", bu_vls_addr(sb->key));
	    if (audit)
		(*audit)["status"] = "self_intersection";
	    record(true);
	    bu_ptbl_ins(subbreps, (long *)sb);
	    goto bail;
	}

	/* Closed exact sweeps are already complete recipes.  Recognize them
	 * before the general-surface fallback prevents further decomposition. */
	if (audit_attempt(trace, "revolution", island_revolution(sb, bool_flag)) ||
	    audit_attempt(trace, "rounded_draft", island_rounded_draft(sb, bool_flag)) ||
	    audit_attempt(trace, "extrusion", island_extrusion(sb, bool_flag)) ||
	    (bool_flag == 1 && !audit && brep_csg::try_oblique_roll(msgs, *sb, max_deviation_mm)) ||
	    (bool_flag == -1 && audit_attempt(trace, "joined_bore_cutter", try_joined_bore_cutter(msgs, *sb))) ||
	    (bool_flag <= 0 && audit_attempt(trace, "saddle_bore_cutter", try_saddle_bore_cutter(msgs, *sb)))) {
	    successes++;
#if WRITE_ISLAND_BREPS
	    (void)subbrep_make_brep(msgs, sb);
#endif
	    record();
	    bu_ptbl_ins(subbreps, (long *)sb);
	    continue;
	}

	csg_audit_json first_failure;
	island_split_result split = subbrep_split(msgs, sb, audit ? &first_failure : nullptr);
	if (split == island_split_result::success && (planar_nucleus_has_unbounded_brep(sb) ||
	    planar_nucleus_has_negative_torus(sb))) {
	    if (msgs)
		bu_vls_printf(msgs, "Planar nucleus for %s has an interface "
		    "without an exact local recipe; retaining exact island BRep\n",
		    bu_vls_addr(sb->key));
	    report_planar_nucleus_interfaces(msgs, sb);
	    discard_island_recipe(sb);
	    split = island_split_result::unsupported_interface;
	}
	const char *reason = nullptr;
	switch (split) {
	    case island_split_result::success: break;
	    case island_split_result::shoal_failed: reason = "shoal_failed"; break;
	    case island_split_result::nucleus_failed: reason = "nucleus_failed"; break;
	    case island_split_result::unsupported_interface: reason = "unsupported_interface"; break;
	}
	audit_attempt(trace, "shoal_decomposition", split == island_split_result::success, reason);
	if (!first_failure.is_null())
	    trace->back()["first_failed_shoal"] = std::move(first_failure);
	const bool recovered = split != island_split_result::success &&
	    (((bool_flag == 1 || bool_flag == -1) && audit_attempt(trace, "rounded_shoulder", try_rounded_shoulder(msgs, *sb, bool_flag))) ||
	     ((bool_flag == 1 || bool_flag == -1) && !audit && try_drafted_cap(msgs, *sb, bool_flag, max_deviation_mm)) ||
	     (bool_flag == 1 && (audit_attempt(trace, "axial_end_partition", try_end_partition(msgs, *sb, end_partition_recipe::slab_pair,
		    audit ? 0.0 : max_deviation_mm)) ||
		audit_attempt(trace, "planar_partition", try_partition_recipe(msgs, *sb, audit ? 0.0 : max_deviation_mm)) ||
		audit_attempt(trace, "sweep_window_partition", try_sweep_window_partition(msgs, *sb, audit ? 0.0 : max_deviation_mm)) ||
		audit_attempt(trace, "rounded_polyhedral_end", try_end_partition(msgs, *sb, end_partition_recipe::rounded_polyhedron,
		    audit ? 0.0 : max_deviation_mm)) ||
		(max_deviation_mm > 0.0 && !audit && try_corrugation_window(msgs, *sb, max_deviation_mm)))) ||
	     (bool_flag == -1 && (audit_attempt(trace, "offset_floor_cutter", try_offset_floor_cutter(msgs, *sb)) ||
		audit_attempt(trace, "cutter_cap_partition", try_cutter_cap_recipe(msgs, *sb, audit ? 0.0 : max_deviation_mm)))));

	// If our object count is growing beyond reason, bail
	if (obj_cnt > object_limit) {
	    if (msgs)
		bu_vls_printf(msgs, "Error - BRep exceeded the limit of %d CSG objects\n", object_limit);
	    if (audit)
		(*audit)["status"] = "object_limit";
	    record(true);
	    bu_ptbl_ins(subbreps, (long *)sb);
	    goto bail;
	}

	if (recovered) {
	    successes++;
	} else if (split != island_split_result::success) {
	    if (msgs) bu_vls_printf(msgs, "Note - split of %s unsuccessful, making brep\n", bu_vls_addr(sb->key));
	    sb->island_type = BREP;
	    (void)subbrep_make_brep(msgs, sb);
	    sb->local_brep_bool_op = (bool_flag == -1) ? '-' : 'u';
	    if (bool_flag == -1) sb->local_brep->Flip();
	} else {
	    successes++;
	    /* An island reached only through outer loops contributes positive
	     * top-level volume.  Polygon winding may still report a negative
	     * nucleus when the source face also owns disconnected inner loops;
	     * do not let that local triangulation detail invert the CSG tree. */
	    if (sb->fil_cnt == 0 && sb->nucleus) {
		sb->nucleus->params->negative = 1;
		sb->nucleus->params->bool_op = 'u';
	    }
	    // Make sure the CSG routines and the B-Rep boolean check reached the same conclusion.
	    if (msgs && ((bool_flag == -1 && sb->nucleus->params->bool_op == 'u') ||
		(bool_flag == 1 && sb->nucleus->params->bool_op == '-')))
		bu_vls_printf(msgs, "Warning - csg and brep boolean determinations do not match: %s\n", bu_vls_addr(sb->key));
#if WRITE_ISLAND_BREPS
	    (void)subbrep_make_brep(msgs, sb);
#endif
	}

	record();
	bu_ptbl_ins(subbreps, (long *)sb);
    }

    /* If we didn't do anything to simplify the shape, we're stuck with the original */
    if (!successes) {
	if (msgs) bu_vls_printf(msgs, "%*sNote - no successful simplifications\n", L1_OFFSET, " ");
	goto bail;
    }

    /* Build the bounding boxes for all islands once */
    for (unsigned int i = 0; i < BU_PTBL_LEN(subbreps); i++) {
	struct subbrep_island_data *island = (struct subbrep_island_data *)BU_PTBL_GET(subbreps, i);
	subbrep_bbox(island);
    }

    // Assign island IDs, populate set
    for (unsigned int i = 0; i < BU_PTBL_LEN(subbreps); i++) {
	struct subbrep_island_data *island = (struct subbrep_island_data *)BU_PTBL_GET(subbreps, i);
	island->island_id = obj_cnt++;
	island->face_surface_types = nullptr;
	island->obj_cnt = nullptr;
    }

    //bu_log("Characterize subtractions...\n");
    find_hierarchy(msgs, subbreps);
    if (audit)
	audit_hierarchy(*audit, subbreps);

    return subbreps;

bail:
    brep_to_csg_free(subbreps);
    return NULL;
}

struct bu_ptbl *
brep_to_csg(struct bu_vls *msgs, const ON_Brep *brep)
{
    return brep_to_csg_impl(msgs, brep, nullptr);
}

struct bu_ptbl *
brep_to_csg_approximate(struct bu_vls *msgs, const ON_Brep *brep, double max_deviation_mm)
{
    if (!std::isfinite(max_deviation_mm) || max_deviation_mm <= 0.0)
	return nullptr;
    return brep_to_csg_impl(msgs, brep, nullptr, max_deviation_mm);
}

void
brep_csg_audit(struct bu_vls *report, const ON_Brep *brep, const char *source_name)
{
    brep_csg_audit(report, brep, source_name, 0.0);
}

void
brep_csg_audit(struct bu_vls *report, const ON_Brep *brep, const char *source_name, double max_deviation_mm)
{
    csg_audit_json audit = {{"schema_version", 1}, {"source", source_name}, {"status", "no_simplification"},
	{"faces", csg_audit_json::array()}, {"edges", csg_audit_json::array()}, {"islands", csg_audit_json::array()}};
    struct bu_vls diagnostics = BU_VLS_INIT_ZERO;
    if (std::isfinite(max_deviation_mm) && max_deviation_mm > 0.0)
	audit["max_deviation_mm"] = max_deviation_mm;
    else
	max_deviation_mm = 0.0;
    struct bu_ptbl *islands = brep_to_csg_impl(&diagnostics, brep, &audit, max_deviation_mm);
    if (islands)
	audit["status"] = "recognized";
    else if (audit["islands"].empty())
	audit["diagnostics"] = bu_vls_addr(&diagnostics);
    brep_to_csg_free(islands);
    bu_vls_free(&diagnostics);
    const std::string output = audit.dump(2, ' ', false, csg_audit_json::error_handler_t::replace);
    bu_vls_strcat(report, output.c_str());
}

void
brep_to_csg_free(struct bu_ptbl *subbreps)
{
    if (!subbreps)
	return;
    for (unsigned int island_index = 0;
	    island_index < BU_PTBL_LEN(subbreps); ++island_index) {
	struct subbrep_island_data *island =
	    (struct subbrep_island_data *)BU_PTBL_GET(subbreps,
		island_index);
	subbrep_island_free(island);
	BU_PUT(island, struct subbrep_island_data);
    }
    bu_ptbl_free(subbreps);
    BU_PUT(subbreps, struct bu_ptbl);
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
