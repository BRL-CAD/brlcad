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

#include <map>
#include <queue>
#include <set>
#include <string>

#include "bu/log.h"
#include "bu/str.h"
#include "bu/malloc.h"
#include "brep/assembly.h"
#include "brep/defines.h"
#include "brep/util.h"

#include "shape_recognition.h"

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

#define TOO_MANY_CSG_OBJS(_obj_cnt, _msgs) \
    if (_obj_cnt > CSG_BREP_MAX_OBJS && _msgs) \
	bu_vls_printf(_msgs, "Error - brep converted to more than %d implicits - not currently a good CSG candidate\n", obj_cnt - 1); \
    if (_obj_cnt > CSG_BREP_MAX_OBJS) \
	goto bail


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


int
bbox_isect(struct subbrep_island_data *s, struct subbrep_island_data *c)
{
    if (c->local_brep_bool_op == 'u' || (c->nucleus && c->nucleus->params->bool_op == 'u')) {
	ON_BoundingBox isect;
	bool bbi = isect.Intersection(*s->bbox, *c->bbox);
	if (bbi) {
	    bu_ptbl_ins_unique(c->subtractions, (long *)s);
	    return 1;
	} else {
	    // A union not overlapping breaks the chain.
	    return 0;
	}
    } else {
	// c is a subtraction - we need to keep going.
	return 1;
    }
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
	std::pair <IslandMultiMap::iterator, IslandMultiMap::iterator> p2c_ret;
	IslandMultiMap::iterator p2c_it;
	std::set<struct subbrep_island_data *> visited;
	std::queue<struct subbrep_island_data *> cq;

	struct subbrep_island_data *sub = subtractions.front();
	p2c_ret = c2p.equal_range(sub);
	subtractions.pop();

	// A subtraction is guaranteed to be subtracted from its own parents, if they
	// are not also subtractions
	for (p2c_it = p2c_ret.first; p2c_it != p2c_ret.second; ++p2c_it) {
	    if (p2c_it->second->local_brep_bool_op == 'u' || (p2c_it->second->nucleus && p2c_it->second->nucleus->params->bool_op == 'u')) {
		bu_ptbl_ins_unique(p2c_it->second->subtractions, (long *)sub);
	    }
	    cq.push(p2c_it->second);
	}

	// A subtraction is not subtracted from its own children.
	visited.insert(sub);

	// A subtraction can remove volume down its parent's child chain(s), or up its parent's parent chain(s).
	while (!cq.empty()) {
	    struct subbrep_island_data *c = cq.front();
	    visited.insert(cq.front());
	    cq.pop();
	    p2c_ret = p2c.equal_range(c);
	    for (p2c_it = p2c_ret.first; p2c_it != p2c_ret.second; ++p2c_it) {
		if (visited.find(p2c_it->second) == visited.end()) {
		    if (bbox_isect(sub, p2c_it->second)) cq.push(p2c_it->second);
		}
	    }
	    p2c_ret = c2p.equal_range(c);
	    for (p2c_it = p2c_ret.first; p2c_it != p2c_ret.second; ++p2c_it) {
		if (visited.find(p2c_it->second) == visited.end()) {
		    if (bbox_isect(sub, p2c_it->second)) cq.push(p2c_it->second);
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
int
subbrep_split(struct bu_vls *msgs, struct subbrep_island_data *data)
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
		if (shoal_csg(msgs, surface_type, sh)) {
		    shoal_set_output_type(sh);
		    bu_ptbl_ins(data->island_children, (long *)sh);
		} else {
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
	return 0;
    }
    // We had a successful conversion - now generate a nucleus.  Need to
    // characterize the nucleus as positive or negative volume.  Can also
    // be degenerate if all planar faces are coplanar or if there are no
    // planar faces at all (perfect cylinder, for example) so will need
    // rules for those situations...
    if (!island_nucleus(msgs, data) || !data->nucleus) {
	bu_log("failed to find island nucleus: %s\n", bu_vls_addr(data->key));
	for (unsigned int i = 0; i < BU_PTBL_LEN(data->island_children); i++) {
	    struct subbrep_shoal_data *d = (struct subbrep_shoal_data *)BU_PTBL_GET(data->island_children, i);
	    subbrep_shoal_free(d);
	}
	bu_ptbl_trunc(data->island_children, 0);

	return 0;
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
    return 1;
}


struct bu_ptbl *
brep_to_csg(struct bu_vls *msgs, const ON_Brep *brep)
{

    /* Number of successful conversion operations */
    int successes = 0;
    /* Overall object counter */
    int obj_cnt = 0;
    /* Container to hold island data structures */
    struct bu_ptbl *subbreps;
    std::set<struct subbrep_island_data *> islands;
    std::set<struct subbrep_island_data *>::iterator is_it;

    // Before we get started, check the B-Rep trims.  If we have boundary
    // trims in the B-Rep, that means something isn't closed and we probably
    // have a non-closed volume. Not representable - bail.
    for (int i = 0; i < brep->m_T.Count(); i++) {
	if (brep->m_T[i].m_type == ON_BrepTrim::boundary) {
	    if (msgs) bu_vls_printf(msgs, "Found unmated trim curve - B-Rep is probably not a solid, skip.\n");
	    return NULL;
	}
    }

    BU_GET(subbreps, struct bu_ptbl);
    bu_ptbl_init(subbreps, 8, "subbrep table");

    // Characterize all face surface types once
    std::map<int, surface_t> fstypes;
    surface_t *face_surface_types = (surface_t *)bu_calloc(brep->m_F.Count(), sizeof(surface_t), "surface type array");
    for (int i = 0; i < brep->m_F.Count(); i++) {
	face_surface_types[i] = GetSurfaceType(brep->m_F[i].SurfaceOf());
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
	sb->face_surface_types = (void *)face_surface_types;

	// Assign loop set to island
	set_to_array(&(sb->island_loops), &(sb->island_loops_cnt), &loops);

	// Assemble the set of faces, characterize face-from-outer-loop (fol)
	// and face-from-inner-loop (fil) faces in the island.
	island_faces_characterize(sb);

	// Get key based on loop indices
	set_key(sb->key, sb->island_loops_cnt, sb->island_loops);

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
	    goto bail;
	}

	/* Closed exact sweeps are already complete recipes.  Recognize them
	 * before the general-surface fallback prevents further decomposition. */
	if (island_revolution(sb, bool_flag)) {
	    successes++;
#if WRITE_ISLAND_BREPS
	    (void)subbrep_make_brep(msgs, sb);
#endif
	    bu_ptbl_ins(subbreps, (long *)sb);
	    continue;
	}
	if (island_extrusion(sb, bool_flag)) {
	    successes++;
#if WRITE_ISLAND_BREPS
	    (void)subbrep_make_brep(msgs, sb);
#endif
	    bu_ptbl_ins(subbreps, (long *)sb);
	    continue;
	}

	int split = subbrep_split(msgs, sb);
	if (split && (planar_nucleus_has_unbounded_brep(sb) ||
	    planar_nucleus_has_negative_torus(sb))) {
	    if (msgs)
		bu_vls_printf(msgs, "Planar nucleus for %s has an interface "
		    "without an exact local recipe; retaining exact island BRep\n",
		    bu_vls_addr(sb->key));
	    report_planar_nucleus_interfaces(msgs, sb);
	    discard_island_recipe(sb);
	    split = 0;
	}

	// If our object count is growing beyond reason, bail
	TOO_MANY_CSG_OBJS(obj_cnt, msgs);

	if (!split) {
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
	    if ((bool_flag == -1 && sb->nucleus->params->bool_op == 'u') || (bool_flag == 1 && sb->nucleus->params->bool_op == '-'))
		bu_log("Warning - csg and brep boolean determinations do not match: %s\n", bu_vls_addr(sb->key));
#if WRITE_ISLAND_BREPS
	    (void)subbrep_make_brep(msgs, sb);
#endif
	}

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
	struct subbrep_island_data *si = (struct subbrep_island_data *)BU_PTBL_GET(subbreps, i);
	si->island_id = obj_cnt++;
	islands.insert(si);
    }

    //bu_log("Characterize subtractions...\n");
    find_hierarchy(msgs, subbreps);

    return subbreps;

bail:
    // Free memory
    for (unsigned int i = 0; i < BU_PTBL_LEN(subbreps); i++) {
	struct subbrep_island_data *obj = (struct subbrep_island_data *)BU_PTBL_GET(subbreps, i);
	subbrep_island_free(obj);
	BU_PUT(obj, struct subbrep_island_data);
    }
    bu_ptbl_free(subbreps);
    BU_PUT(subbreps, struct bu_ptbl);
    return NULL;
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
