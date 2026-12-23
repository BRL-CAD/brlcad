/*                         C S G . C P P
 * BRL-CAD
 *
 * Copyright (c) 2020-2026 United States Government as represented by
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
/** @file libged/brep/csg.cpp
 *
 * Represent brep objects using CSG implicit solids and boolean
 * trees.
 *
 */

#include "common.h"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <list>
#include <limits>
#include <map>
#include <queue>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "vmath.h"
#include "bu/avs.h"
#include "bu/path.h"
#include "brep.h"
#include "wdb.h"
#include "rt/primitives/sketch.h"
#include "analyze.h"
#include "ged.h"

/* TODO - this indicates something should be public API from libbrep... */
#include "../libbrep/shape_recognition/shape_recognition.h"

#define ptout(p)  p.x << " " << p.y << " " << p.z

#define INFORMATION_ATTRS_ON 0

static const char *
extrusion_rejection_name(enum extrusion_group_rejection rejection)
{
    switch (rejection) {
	case EXTRUSION_GROUP_ACCEPTED:
	    return "accepted";
	case EXTRUSION_GROUP_INVALID_TOPOLOGY:
	    return "invalid topology";
	case EXTRUSION_GROUP_ZERO_SWEEP:
	    return "zero sweep";
	case EXTRUSION_GROUP_UNMATED_BOUNDARY:
	    return "unmated boundary";
	case EXTRUSION_GROUP_NONPLANAR_BOUNDARY:
	    return "boundary not perpendicular to sweep";
	case EXTRUSION_GROUP_DEGENERATE_BOUNDARY_SPAN:
	    return "degenerate boundary span";
	case EXTRUSION_GROUP_MULTIPLE_BOUNDARY_LEVELS:
	    return "more than two boundary levels";
	case EXTRUSION_GROUP_OPEN_BOUNDARY:
	    return "open boundary network";
	case EXTRUSION_GROUP_BOUNDARY_CURVE_MISMATCH:
	    return "boundary curves are not translated copies";
    }
    return "unknown";
}

static void
report_extrusion_diagnostics(struct bu_vls *log, const ON_Brep *brep)
{
    if (!log || !brep || brep->m_L.Count() == 0)
	return;

    std::vector<int> loops;
    loops.reserve((size_t)brep->m_L.Count());
    for (int loop_index = 0; loop_index < brep->m_L.Count(); ++loop_index)
	loops.push_back(loop_index);

    std::vector<struct extrusion_loop_group> groups;
    struct extrusion_group_diagnostics diagnostics = {};
    exact_extrusion_loop_groups(&groups, brep, loops.data(),
	(int)loops.size(), &diagnostics);
    if (diagnostics.candidate_count == 0)
	return;

    size_t general_groups = 0;
    std::set<int> general_group_loops;
    for (const struct extrusion_loop_group &group : groups) {
	bool has_general_surface = false;
	for (int loop_index : group.loops) {
	    const ON_Surface *surface = brep->m_L[loop_index].Face()->SurfaceOf();
	    if (GetSurfaceType(surface) == SURFACE_GENERAL) {
		has_general_surface = true;
		general_group_loops.insert(loop_index);
	    }
	}
	if (has_general_surface)
	    general_groups++;
    }

    bu_vls_printf(log,
	"Extrusion recognition: %zu candidate loops, %zu adjacent pairs, "
	"%zu sweep-compatible pairs, %zu joinable pairs, %zu accepted "
	"groups (%zu general-surface groups covering %zu general loops)\n",
	diagnostics.candidate_count, diagnostics.adjacent_candidate_pairs,
	diagnostics.compatible_candidate_pairs,
	diagnostics.joinable_candidate_pairs, groups.size(), general_groups,
	general_group_loops.size());

    std::map<enum extrusion_group_rejection, size_t> rejection_counts;
    for (const struct extrusion_group_attempt &attempt :
	    diagnostics.attempts)
	rejection_counts[attempt.rejection]++;
    for (const auto &entry : rejection_counts) {
	bu_vls_printf(log, "  %s: %zu\n",
	    extrusion_rejection_name(entry.first), entry.second);
    }
}

static void
set_attr_key(struct rt_wdb *wdbp, const char *obj_name, const char *key, int array_cnt, int *array)
{
    struct bu_vls val = BU_VLS_INIT_ZERO;
    struct bu_attribute_value_set avs;
    struct directory *dp;

    if (!wdbp || !obj_name || !key || !array) return;

    dp = db_lookup(wdbp->dbip, obj_name, LOOKUP_QUIET);

    if (dp == RT_DIR_NULL) return;

    set_key(&val, array_cnt, array);

    bu_avs_init_empty(&avs);

    if (db5_get_attributes(wdbp->dbip, &avs, dp)) return;

    (void)bu_avs_add(&avs, key, bu_vls_addr(&val));

#ifdef INFORMATION_ATTRS_ON
    (void)db5_replace_attributes(dp, &avs, wdbp->dbip);
#endif

    bu_avs_free(&avs);
    bu_vls_free(&val);
}

static void
subbrep_obj_name(int type, int id, const char *root, struct bu_vls *name)
{
    if (!root || !name) return;
    switch (type) {
	case ARB6:
	    bu_vls_printf(name, "%s-arb6_%d.s", root, id);
	    return;
	case ARB8:
	    bu_vls_printf(name, "%s-arb8_%d.s", root, id);
	    return;
	case ARBN:
	    bu_vls_printf(name, "%s-arbn_%d.s", root, id);
	    return;
	case PLANAR_VOLUME:
	    bu_vls_printf(name, "%s-bot_%d.s", root, id);
	    return;
	case CYLINDER:
	    bu_vls_printf(name, "%s-rcc_%d.s", root, id);
	    return;
	case ELLIPTICAL_CYLINDER:
	    bu_vls_printf(name, "%s-rec_%d.s", root, id);
	    return;
	case CONE:
	    bu_vls_printf(name, "%s-trc_%d.s", root, id);
	    return;
	case SPHERE:
	    bu_vls_printf(name, "%s-sph_%d.s", root, id);
	    return;
	case ELLIPSOID:
	    bu_vls_printf(name, "%s-ell_%d.s", root, id);
	    return;
	case TORUS:
	    bu_vls_printf(name, "%s-tor_%d.s", root, id);
	    return;
	case EXTRUSION:
	    bu_vls_printf(name, "%s-extrude_%d.s", root, id);
	    return;
	case REVOLUTION:
	    bu_vls_printf(name, "%s-revolve_%d.s", root, id);
	    return;
	case COMB:
	    bu_vls_printf(name, "%s-comb_%d.c", root, id);
	    return;
	case BREP:
	    bu_vls_printf(name, "%s-brep_%d.s", root, id);
	    break;
	default:
	    bu_vls_printf(name, "%s-%d.c", root, id);
	    break;
    }
}


static int
subbrep_to_csg_arbn(struct bu_vls *msgs, struct csg_object_params *data, struct rt_wdb *wdbp, const char *pname)
{
    if (!msgs || !data || !wdbp || !pname) return 0;
    if (data->csg_type == ARBN) {
	/* Make the arbn, using the data key for a unique name */
	struct bu_vls prim_name = BU_VLS_INIT_ZERO;
	subbrep_obj_name(data->csg_type, data->csg_id, pname, &prim_name);
	if (mk_arbn(wdbp, bu_vls_addr(&prim_name), data->plane_cnt, data->planes)) {
	    if (msgs) bu_vls_printf(msgs, "mk_arbn failed for %s\n", bu_vls_addr(&prim_name));
	} else {
	    set_attr_key(wdbp, bu_vls_addr(&prim_name), "loops", data->s->shoal_loops_cnt, data->s->shoal_loops);
	}
	bu_vls_free(&prim_name);
	return 1;
    } else {
	return 0;
    }
}

static int
subbrep_to_csg_planar(struct bu_vls *msgs, struct csg_object_params *data, struct rt_wdb *wdbp, const char *pname)
{
    if (!msgs || !data || !wdbp || !pname) return 0;
    if (data->csg_type == PLANAR_VOLUME) {
	/* Make the bot, using the data key for a unique name */
	struct bu_vls prim_name = BU_VLS_INIT_ZERO;
	subbrep_obj_name(data->csg_type, data->csg_id, pname, &prim_name);
	if (mk_bot(wdbp, bu_vls_addr(&prim_name), RT_BOT_SOLID, RT_BOT_UNORIENTED, 0, data->csg_vert_cnt, data->csg_face_cnt, (fastf_t *)data->csg_verts, data->csg_faces, (fastf_t *)NULL, (struct bu_bitv *)NULL)) {
	    if (msgs) bu_vls_printf(msgs, "mk_bot failed for %s\n", bu_vls_addr(&prim_name));
	} else {
	    set_attr_key(wdbp, bu_vls_addr(&prim_name), "loops", data->s->shoal_loops_cnt, data->s->shoal_loops);
	}
	bu_vls_free(&prim_name);
	return 1;
    } else {
	return 0;
    }
}

static int
subbrep_to_csg_cylinder(struct bu_vls *msgs, struct csg_object_params *data, struct rt_wdb *wdbp, const char *pname)
{
    if (!msgs || !data || !wdbp || !pname) return 0;
    if (data->csg_type == CYLINDER) {
	struct bu_vls prim_name = BU_VLS_INIT_ZERO;
	subbrep_obj_name(data->csg_type, data->csg_id, pname, &prim_name);
	if (mk_rcc(wdbp, bu_vls_addr(&prim_name), data->origin, data->hv, data->radius)) {
	    if (msgs) bu_vls_printf(msgs, "mk_rcc failed for %s\n", bu_vls_addr(&prim_name));
	} else {
	    set_attr_key(wdbp, bu_vls_addr(&prim_name), "loops", data->s->shoal_loops_cnt, data->s->shoal_loops);
	}
	bu_vls_free(&prim_name);
	return 1;
    }
    return 0;
}

static int
subbrep_to_csg_brep(struct bu_vls *UNUSED(msgs), struct csg_object_params *data,
    struct rt_wdb *wdbp, const char *pname)
{
    if (data == NULL || data->s == NULL || data->s->local_brep == NULL ||
	wdbp == NULL || pname == NULL)
	return 0;
    struct bu_vls primitive_name = BU_VLS_INIT_ZERO;
    subbrep_obj_name(BREP, data->csg_id, pname, &primitive_name);
    const int result = mk_brep(wdbp, bu_vls_addr(&primitive_name),
	(void *)data->s->local_brep);
    if (result == 0)
	set_attr_key(wdbp, bu_vls_addr(&primitive_name), "loops",
	    data->s->shoal_loops_cnt, data->s->shoal_loops);
    bu_vls_free(&primitive_name);
    return result == 0;
}

static int
subbrep_to_csg_cone(struct bu_vls *msgs, struct csg_object_params *data, struct rt_wdb *wdbp, const char *pname)
{
    if (!msgs || !data || !wdbp || !pname) return 0;
    if (data->csg_type == CONE) {
	struct bu_vls prim_name = BU_VLS_INIT_ZERO;
	subbrep_obj_name(data->csg_type, data->csg_id, pname, &prim_name);
	if (mk_cone(wdbp, bu_vls_addr(&prim_name), data->origin, data->hv, data->height, data->radius, data->r2)) {
	    if (msgs) bu_vls_printf(msgs, "mk_trc failed for %s\n", bu_vls_addr(&prim_name));
	} else {
	    set_attr_key(wdbp, bu_vls_addr(&prim_name), "loops", data->s->shoal_loops_cnt, data->s->shoal_loops);
	}
	bu_vls_free(&prim_name);
	return 1;
    }
    return 0;
}

static int
subbrep_to_csg_sph(struct bu_vls *msgs, struct csg_object_params *data, struct rt_wdb *wdbp, const char *pname)
{
    if (!msgs || !data || !wdbp || !pname) return 0;
    if (data->csg_type == SPHERE) {
	struct bu_vls prim_name = BU_VLS_INIT_ZERO;
	subbrep_obj_name(data->csg_type, data->csg_id, pname, &prim_name);
	if (mk_sph(wdbp, bu_vls_addr(&prim_name), data->origin, data->radius)) {
	    if (msgs) bu_vls_printf(msgs, "mk_sph failed for %s\n", bu_vls_addr(&prim_name));
	} else {
	    set_attr_key(wdbp, bu_vls_addr(&prim_name), "loops", data->s->shoal_loops_cnt, data->s->shoal_loops);
	}
	bu_vls_free(&prim_name);
	return 1;
    }
    return 0;
}

static int
subbrep_to_csg_tor(struct bu_vls *msgs, struct csg_object_params *data, struct rt_wdb *wdbp, const char *pname)
{
    if (!msgs || !data || !wdbp || !pname) return 0;
    if (data->csg_type == TORUS) {
	struct bu_vls prim_name = BU_VLS_INIT_ZERO;
	subbrep_obj_name(data->csg_type, data->csg_id, pname, &prim_name);
	if (mk_tor(wdbp, bu_vls_addr(&prim_name), data->origin, data->hv, data->radius, data->r2)) {
	    if (msgs) bu_vls_printf(msgs, "mk_tor failed for %s\n", bu_vls_addr(&prim_name));
	} else {
	    set_attr_key(wdbp, bu_vls_addr(&prim_name), "loops", data->s->shoal_loops_cnt, data->s->shoal_loops);
	}
	bu_vls_free(&prim_name);
	return 1;
    }
    return 0;
}

static int
profile_sketch(struct bu_vls *msgs, struct rt_sketch_internal *sketch,
    const struct csg_object_params *data, const vect_t horizontal,
    const vect_t vertical, const char *description)
{
    sketch->magic = RT_SKETCH_INTERNAL_MAGIC;
    VMOVE(sketch->V, data->origin);
    VMOVE(sketch->u_vec, horizontal);
    VMOVE(sketch->v_vec, vertical);
    if (circular_revolution(*data)) {
	sketch->vert_count = 2;
	sketch->verts = (point2d_t *)bu_calloc(sketch->vert_count, sizeof(point2d_t), "circular profile vertices");
	V2SET(sketch->verts[0], data->radius + data->r2, 0.0);
	V2SET(sketch->verts[1], data->radius, 0.0);
	struct carc_seg *segment;
	BU_ALLOC(segment, struct carc_seg);
	segment->magic = CURVE_CARC_MAGIC;
	segment->start = 0;
	segment->end = 1;
	segment->radius = -1.0;
	sketch->curve.count = 1;
	sketch->curve.segment = (void **)bu_calloc(sketch->curve.count, sizeof(void *), "circular profile segments");
	sketch->curve.reverse = (int *)bu_calloc(sketch->curve.count, sizeof(int), "circular profile orientations");
	sketch->curve.segment[0] = segment;
	return 1;
    }
    for (size_t curve_index = 0; curve_index < data->profile_curve_cnt;
	    ++curve_index)
	sketch->vert_count += data->profile_curves[curve_index]->CVCount();
    if (sketch->vert_count > (size_t)std::numeric_limits<int>::max()) {
	bu_vls_printf(msgs, "%s profile has too many control points\n",
	    description);
	return 0;
    }
    sketch->verts = (point2d_t *)bu_calloc(sketch->vert_count,
	sizeof(point2d_t), "brep csg profile sketch vertices");
    sketch->curve.segment = (void **)bu_calloc(data->profile_curve_cnt,
	sizeof(void *), "brep csg profile sketch segments");
    sketch->curve.reverse = (int *)bu_calloc(data->profile_curve_cnt,
	sizeof(int), "brep csg profile sketch orientations");

    size_t vertex = 0;
    std::vector<int> profile_endpoints;
    std::vector<int> control_vertices;
    for (size_t curve_index = 0; curve_index < data->profile_curve_cnt;
	    ++curve_index) {
	const ON_NurbsCurve &curve = *data->profile_curves[curve_index];
	const bool rational = curve.IsRational();
	control_vertices.clear();
	for (int control_index = 0; control_index < curve.CVCount();
		++control_index) {
	    ON_3dVector offset;
	    if (rational) {
		ON_4dPoint control;
		if (!curve.GetCV(control_index, control))
		    return 0;
		offset.Set(control.x - control.w * data->origin[0],
		    control.y - control.w * data->origin[1],
		    control.z - control.w * data->origin[2]);
	    } else {
		ON_3dPoint control;
		if (!curve.GetCV(control_index, control))
		    return 0;
		offset = control - ON_3dPoint(data->origin);
	    }
	    const point2d_t point = {offset * ON_3dVector(horizontal),
		offset * ON_3dVector(vertical)};
	    const bool share_endpoint = data->csg_type == REVOLUTION &&
		(control_index == 0 || control_index + 1 == curve.CVCount()) &&
		(!rational || NEAR_EQUAL(curve.Weight(control_index), 1.0,
		    ON_ZERO_TOLERANCE));
	    if (share_endpoint) {
		const auto match = std::find_if(profile_endpoints.begin(),
		    profile_endpoints.end(), [&point, sketch](int endpoint) {
			return V2NEAR_EQUAL(point, sketch->verts[endpoint], RT_LEN_TOL);
		    });
		if (match != profile_endpoints.end()) {
		    control_vertices.push_back(*match);
		    continue;
		}
		profile_endpoints.push_back((int)vertex);
	    }
	    V2MOVE(sketch->verts[vertex], point);
	    control_vertices.push_back((int)vertex++);
	}
	if (curve.Order() == 2 && curve.CVCount() == 2) {
	    struct line_seg *segment;
	    BU_ALLOC(segment, struct line_seg);
	    segment->magic = CURVE_LSEG_MAGIC;
	    segment->start = control_vertices.front();
	    segment->end = control_vertices.back();
	    sketch->curve.segment[sketch->curve.count++] = segment;
	    continue;
	}
	struct nurb_seg *segment;
	BU_ALLOC(segment, struct nurb_seg);
	segment->magic = CURVE_NURB_MAGIC;
	segment->order = curve.Order();
	segment->c_size = curve.CVCount();
	segment->pt_type = RT_NURB_MAKE_PT_TYPE((rational ? 3 : 2),
	    RT_NURB_PT_XY, static_cast<int>(rational));
	segment->ctl_points = (int *)bu_calloc(segment->c_size, sizeof(int),
	    "brep csg profile control points");
	if (rational)
	    segment->weights = (fastf_t *)bu_calloc(segment->c_size,
		sizeof(fastf_t), "brep csg profile weights");
	for (int control_index = 0; control_index < segment->c_size;
		++control_index) {
	    segment->ctl_points[control_index] = control_vertices[control_index];
	    if (segment->weights)
		segment->weights[control_index] = curve.Weight(control_index);
	}
	segment->k.k_size = curve.KnotCount() + 2;
	segment->k.knots = (fastf_t *)bu_calloc(segment->k.k_size,
	    sizeof(fastf_t), "brep csg profile knots");
	segment->k.knots[0] = curve.Knot(0);
	for (int knot_index = 0; knot_index < curve.KnotCount(); ++knot_index)
	    segment->k.knots[knot_index + 1] = curve.Knot(knot_index);
	segment->k.knots[segment->k.k_size - 1] =
	    curve.Knot(curve.KnotCount() - 1);
	sketch->curve.segment[sketch->curve.count++] = segment;
    }
    sketch->vert_count = vertex;
    if (!rt_check_curve(&sketch->curve, sketch, 0))
	return 1;
    bu_vls_printf(msgs, "invalid %s profile\n", description);
    return 0;
}


static void
free_profile_sketch(struct rt_sketch_internal *sketch)
{
    rt_curve_free(&sketch->curve);
    if (sketch->verts)
	bu_free(sketch->verts, "brep csg profile sketch vertices");
}


static int
subbrep_to_csg_extrusion(struct bu_vls *msgs,
    struct csg_object_params *data, struct rt_wdb *wdbp, const char *pname)
{
    if (!msgs || !data || !wdbp || !pname ||
	data->csg_type != EXTRUSION || !data->profile_curves ||
	data->profile_curve_cnt == 0)
	return 0;

    struct rt_sketch_internal sketch = {};
    struct bu_vls primitive_name = BU_VLS_INIT_ZERO;
    struct bu_vls sketch_name = BU_VLS_INIT_ZERO;
    subbrep_obj_name(data->csg_type, data->csg_id, pname,
	&primitive_name);
    bu_vls_printf(&sketch_name, "%s-extrude_%d.sketch", pname,
	data->csg_id);
    int written = 0;
    if (!profile_sketch(msgs, &sketch, data, data->u_vec, data->v_vec,
	    "extrusion")) {
	bu_vls_printf(msgs, "invalid extrusion profile for %s\n",
	    bu_vls_addr(&primitive_name));
    } else if (mk_sketch(wdbp, bu_vls_addr(&sketch_name), &sketch)) {
	bu_vls_printf(msgs, "mk_sketch failed for %s\n",
	    bu_vls_addr(&sketch_name));
    } else if (mk_extrusion(wdbp, bu_vls_addr(&primitive_name),
	    bu_vls_addr(&sketch_name), data->origin, data->hv,
	    data->u_vec, data->v_vec, 0)) {
	bu_vls_printf(msgs, "mk_extrusion failed for %s\n",
	    bu_vls_addr(&primitive_name));
    } else {
	set_attr_key(wdbp, bu_vls_addr(&primitive_name), "loops",
	    data->s->shoal_loops_cnt, data->s->shoal_loops);
	written = 1;
    }
    free_profile_sketch(&sketch);
    bu_vls_free(&sketch_name);
    bu_vls_free(&primitive_name);
    return written;
}


static int
subbrep_to_csg_revolution(struct bu_vls *msgs,
    struct csg_object_params *data, struct rt_wdb *wdbp, const char *pname)
{
    if (!msgs || !data || !wdbp || !pname || data->csg_type != REVOLUTION)
	return 0;
    if (!circular_revolution(*data) && (!data->profile_curves || !data->profile_curve_cnt))
	return 0;

    struct rt_sketch_internal sketch = {};
    struct bu_vls primitive_name = BU_VLS_INIT_ZERO;
    struct bu_vls sketch_name = BU_VLS_INIT_ZERO;
    subbrep_obj_name(data->csg_type, data->csg_id, pname,
	&primitive_name);
    bu_vls_printf(&sketch_name, "%s-revolve_%d.sketch", pname,
	data->csg_id);
    int written = 0;
    if (!profile_sketch(msgs, &sketch, data, data->u_vec, data->hv, "revolution")) {
	bu_vls_printf(msgs, "invalid revolution profile for %s\n",
	    bu_vls_addr(&primitive_name));
    } else if (mk_sketch(wdbp, bu_vls_addr(&sketch_name), &sketch)) {
	bu_vls_printf(msgs, "mk_sketch failed for %s\n",
	    bu_vls_addr(&sketch_name));
    } else {
	struct rt_revolve_internal *revolve;
	BU_ALLOC(revolve, struct rt_revolve_internal);
	revolve->magic = RT_REVOLVE_INTERNAL_MAGIC;
	VMOVE(revolve->v3d, data->origin);
	VMOVE(revolve->axis3d, data->hv);
	VMOVE(revolve->r, data->u_vec);
	revolve->ang = data->angle;
	bu_vls_init(&revolve->sketch_name);
	bu_vls_strcpy(&revolve->sketch_name, bu_vls_addr(&sketch_name));
	revolve->skt = NULL;
	if (wdb_export(wdbp, bu_vls_addr(&primitive_name), revolve,
		ID_REVOLVE, 1.0)) {
	    bu_vls_printf(msgs, "REVOLVE export failed for %s\n",
		bu_vls_addr(&primitive_name));
	} else {
	    set_attr_key(wdbp, bu_vls_addr(&primitive_name), "loops",
		data->s->shoal_loops_cnt, data->s->shoal_loops);
	    written = 1;
	}
    }
    free_profile_sketch(&sketch);
    bu_vls_free(&sketch_name);
    bu_vls_free(&primitive_name);
    return written;
}
static void
csg_obj_process(struct bu_vls *msgs, struct csg_object_params *data, struct rt_wdb *wdbp, const char *pname)
{
#if 0
    struct bu_vls prim_name = BU_VLS_INIT_ZERO;
    subbrep_obj_name(data->csg_type, data->csg_id, pname, &prim_name);
    struct directory *dp = db_lookup(wdbp->dbip, bu_vls_addr(&prim_name), LOOKUP_QUIET);
    // Don't recreate it
    if (dp != RT_DIR_NULL) {
	bu_log("already made %s\n", bu_vls_addr(data->obj_name));
	return;
    }
#endif

    switch (data->csg_type) {
	case ARB6:
	    //subbrep_to_csg_arb6(data, wdbp, pname, wcomb);
	    break;
	case ARB8:
	    //subbrep_to_csg_arb8(data, wdbp, pname, wcomb);
	    break;
	case ARBN:
	    subbrep_to_csg_arbn(msgs, data, wdbp, pname);
	    break;
	case PLANAR_VOLUME:
	    subbrep_to_csg_planar(msgs, data, wdbp, pname);
	    break;
	case CYLINDER:
	    subbrep_to_csg_cylinder(msgs, data, wdbp, pname);
	    break;
	case ELLIPTICAL_CYLINDER: {
	    struct bu_vls name = BU_VLS_INIT_ZERO;
	    subbrep_obj_name(data->csg_type, data->csg_id, pname, &name);
	    if (mk_tgc(wdbp, bu_vls_addr(&name), data->origin, data->hv, data->u_vec, data->v_vec,
		    data->u_vec, data->v_vec) && msgs)
		bu_vls_printf(msgs, "Could not write elliptical cylinder %s\n", bu_vls_addr(&name));
	    bu_vls_free(&name);
	    break;
	}
	case CONE:
	    subbrep_to_csg_cone(msgs, data, wdbp, pname);
	    break;
	case SPHERE:
	    subbrep_to_csg_sph(msgs, data, wdbp, pname);
	    break;
	case ELLIPSOID:
	    break;
	case TORUS:
	    subbrep_to_csg_tor(msgs, data, wdbp, pname);
	    break;
	case EXTRUSION:
	    subbrep_to_csg_extrusion(msgs, data, wdbp, pname);
	    break;
	case REVOLUTION:
	    subbrep_to_csg_revolution(msgs, data, wdbp, pname);
	    break;
	case BREP:
	    subbrep_to_csg_brep(msgs, data, wdbp, pname);
	    break;
	default:
	    break;
    }
}

#define BOOL_RESOLVE(_a, _b) (_b == '+') ? isect : ((_a == '-' && _b == '-') || (_a == 'u' && _b == 'u')) ? un : sub

static void
make_recipe_node(struct bu_vls *msgs, struct csg_recipe_node &node,
    struct rt_wdb *wdbp, const char *root)
{
    if (node.brep) {
	struct bu_vls name = BU_VLS_INIT_ZERO;
	subbrep_obj_name(BREP, node.params.csg_id, root, &name);
	if (mk_brep(wdbp, bu_vls_addr(&name), node.brep.get()) && msgs)
	    bu_vls_printf(msgs, "mk_brep failed for %s\n", bu_vls_addr(&name));
	bu_vls_free(&name);
	return;
    }
    if (node.children.empty()) {
	csg_obj_process(msgs, &node.params, wdbp, root);
	return;
    }
    struct wmember members;
    BU_LIST_INIT(&members.l);
    struct bu_vls name = BU_VLS_INIT_ZERO;
    for (const auto &child : node.children) {
	make_recipe_node(msgs, *child, wdbp, root);
	bu_vls_trunc(&name, 0);
	subbrep_obj_name(child->params.csg_type, child->params.csg_id, root, &name);
	const char operation[] = {child->params.bool_op, '\0'};
	(void)mk_addmember(bu_vls_addr(&name), &members.l, NULL, db_str2op(operation));
    }
    bu_vls_trunc(&name, 0);
    subbrep_obj_name(COMB, node.params.csg_id, root, &name);
    if (mk_lcomb(wdbp, bu_vls_addr(&name), &members, 0, NULL, NULL, NULL, 0) && msgs)
	bu_vls_printf(msgs, "mk_lcomb failed for %s\n", bu_vls_addr(&name));
    bu_vls_free(&name);
}

static int
make_shoal(struct bu_vls *msgs, struct subbrep_shoal_data *data, struct rt_wdb *wdbp, const char *rname)
{
    const char *un = "u";
    const char *sub = "-";
    const char *isect = "+";

    struct wmember wcomb;
    struct bu_vls prim_name = BU_VLS_INIT_ZERO;
    struct bu_vls comb_name = BU_VLS_INIT_ZERO;
    if (!data || !data->params) {
	if (msgs) bu_vls_printf(msgs, "Error! invalid shoal.\n");
	return 0;
    }
    if (data->recipe) {
	make_recipe_node(msgs, *data->recipe, wdbp, rname);
	subbrep_obj_name(data->shoal_type, data->shoal_id, rname, &comb_name);
	set_attr_key(wdbp, bu_vls_addr(&comb_name), "loops", data->shoal_loops_cnt, data->shoal_loops);
	bu_vls_free(&comb_name);
	return 1;
    }

    //struct bu_vls key = BU_VLS_INIT_ZERO;
    //set_key(&key, data->shoal_loops_cnt, data->shoal_loops);
    //bu_log("Processing shoal %s from island %s\n", bu_vls_addr(&key), bu_vls_addr(data->i->key));

    if (data->shoal_type == COMB) {
	BU_LIST_INIT(&wcomb.l);
	subbrep_obj_name(data->shoal_type, data->shoal_id, rname, &comb_name);
	//bu_log("Created %s\n", bu_vls_addr(&comb_name));
	csg_obj_process(msgs, data->params, wdbp, rname);
	subbrep_obj_name(data->params->csg_type, data->params->csg_id, rname, &prim_name);
	//bu_log("  %c %s\n", data->params->bool_op, bu_vls_addr(&prim_name));
	unsigned int alternative_count = 0;
	for (unsigned int i = 0; i < BU_PTBL_LEN(data->shoal_children); ++i) {
	    struct csg_object_params *child = (struct csg_object_params *)BU_PTBL_GET(data->shoal_children, i);
	    if (child->bool_op == CSG_BOOL_INTERSECT_CELL)
		alternative_count++;
	}
	if (!alternative_count)
	    (void)mk_addmember(bu_vls_addr(&prim_name), &(wcomb.l), NULL, WMOP_UNION);
	for (unsigned int i = 0; i < BU_PTBL_LEN(data->shoal_children); i++) {
	    struct csg_object_params *c = (struct csg_object_params *)BU_PTBL_GET(data->shoal_children, i);
	    if (c->bool_op == CSG_BOOL_INTERSECT_CELL) {
		struct wmember cell;
		struct bu_vls clip_name = BU_VLS_INIT_ZERO;
		struct bu_vls cell_name = BU_VLS_INIT_ZERO;
		BU_LIST_INIT(&cell.l);
		csg_obj_process(msgs, c, wdbp, rname);
		subbrep_obj_name(c->csg_type, c->csg_id, rname, &clip_name);
		bu_vls_sprintf(&cell_name, "%s-cell_%u", bu_vls_addr(&comb_name), i);
		(void)mk_addmember(bu_vls_addr(&prim_name), &(cell.l), NULL, WMOP_UNION);
		(void)mk_addmember(bu_vls_addr(&clip_name), &(cell.l), NULL, WMOP_INTERSECT);
		mk_lcomb(wdbp, bu_vls_addr(&cell_name), &cell, 0, NULL, NULL, NULL, 0);
		(void)mk_addmember(bu_vls_addr(&cell_name), &(wcomb.l), NULL, WMOP_UNION);
		bu_vls_free(&clip_name);
		bu_vls_free(&cell_name);
		continue;
	    }
	    const char *bool_op = BOOL_RESOLVE(data->params->bool_op, c->bool_op);
	    csg_obj_process(msgs, c, wdbp, rname);
	    bu_vls_trunc(&prim_name, 0);
	    subbrep_obj_name(c->csg_type, c->csg_id, rname, &prim_name);
	    //bu_log("     %c(%c) %s\n", c->bool_op, *bool_op, bu_vls_addr(&prim_name));
	    (void)mk_addmember(bu_vls_addr(&prim_name), &(wcomb.l), NULL, db_str2op(bool_op));
	}
	mk_lcomb(wdbp, bu_vls_addr(&comb_name), &wcomb, 0, NULL, NULL, NULL, 0);
	set_attr_key(wdbp, bu_vls_addr(&comb_name), "loops", data->shoal_loops_cnt, data->shoal_loops);
    } else {
	subbrep_obj_name(data->params->csg_type, data->params->csg_id, rname, &prim_name);
	csg_obj_process(msgs, data->params, wdbp, rname);
	//bu_log("Created %s\n", bu_vls_addr(&prim_name));
    }
    return 1;
}

static struct subbrep_shoal_data *
negative_torus_backing(struct subbrep_shoal_data *shoal)
{
    if (!shoal || shoal->shoal_type != COMB || shoal->params->negative != -1 ||
	shoal->params->csg_type != CYLINDER)
	return NULL;

    for (unsigned int i = 0; i < BU_PTBL_LEN(shoal->shoal_children); ++i) {
	struct csg_object_params *child = (struct csg_object_params *)BU_PTBL_GET(shoal->shoal_children, i);
	if (child->csg_type == TORUS)
	    return shoal;
    }

    return NULL;
}

static void
make_negative_torus_backing(struct bu_vls *msgs,
    struct subbrep_shoal_data *shoal, struct rt_wdb *wdbp,
    const char *rname, struct bu_vls *backing_name)
{
    struct wmember backing;
    struct bu_vls parent_name = BU_VLS_INIT_ZERO;
    BU_LIST_INIT(&backing.l);
    bu_vls_sprintf(backing_name, "%s-tor_backing_%d.c", rname,
	shoal->shoal_id);

    csg_obj_process(msgs, shoal->params, wdbp, rname);
    subbrep_obj_name(shoal->params->csg_type,
	shoal->params->csg_id, rname, &parent_name);

    size_t cell_count = 0;
    for (unsigned int child_index = 0;
	    child_index < BU_PTBL_LEN(shoal->shoal_children);
	    ++child_index) {
	struct csg_object_params *child =
	    (struct csg_object_params *)BU_PTBL_GET(shoal->shoal_children,
		child_index);
	if (child->bool_op == CSG_BOOL_INTERSECT_CELL)
	    cell_count++;
    }

    if (cell_count == 0) {
	(void)mk_addmember(bu_vls_addr(&parent_name), &backing.l, NULL,
	    WMOP_UNION);
	for (unsigned int child_index = 0;
		child_index < BU_PTBL_LEN(shoal->shoal_children);
		++child_index) {
	    struct csg_object_params *child =
		(struct csg_object_params *)BU_PTBL_GET(
		    shoal->shoal_children, child_index);
	    if (child->bool_op != CSG_BOOL_INTERSECT)
		continue;
	    struct bu_vls clip_name = BU_VLS_INIT_ZERO;
	    csg_obj_process(msgs, child, wdbp, rname);
	    subbrep_obj_name(child->csg_type, child->csg_id, rname,
		&clip_name);
	    (void)mk_addmember(bu_vls_addr(&clip_name), &backing.l, NULL,
		WMOP_INTERSECT);
	    bu_vls_free(&clip_name);
	}
    } else {
	for (unsigned int child_index = 0;
		child_index < BU_PTBL_LEN(shoal->shoal_children);
		++child_index) {
	    struct csg_object_params *cell_clip =
		(struct csg_object_params *)BU_PTBL_GET(
		    shoal->shoal_children, child_index);
	    if (cell_clip->bool_op != CSG_BOOL_INTERSECT_CELL)
		continue;
	    struct wmember cell;
	    struct bu_vls cell_name = BU_VLS_INIT_ZERO;
	    BU_LIST_INIT(&cell.l);
	    bu_vls_sprintf(&cell_name, "%s-cell_%u",
		bu_vls_addr(backing_name), child_index);
	    (void)mk_addmember(bu_vls_addr(&parent_name), &cell.l, NULL,
		WMOP_UNION);
	    for (unsigned int clip_index = 0;
		    clip_index < BU_PTBL_LEN(shoal->shoal_children);
		    ++clip_index) {
		struct csg_object_params *clip =
		    (struct csg_object_params *)BU_PTBL_GET(
			shoal->shoal_children, clip_index);
		if (clip->bool_op != CSG_BOOL_INTERSECT &&
			clip != cell_clip)
		    continue;
		struct bu_vls clip_name = BU_VLS_INIT_ZERO;
		csg_obj_process(msgs, clip, wdbp, rname);
		subbrep_obj_name(clip->csg_type, clip->csg_id, rname,
		    &clip_name);
		(void)mk_addmember(bu_vls_addr(&clip_name), &cell.l, NULL,
		    WMOP_INTERSECT);
		bu_vls_free(&clip_name);
	    }
	    mk_lcomb(wdbp, bu_vls_addr(&cell_name), &cell, 0, NULL, NULL,
		NULL, 0);
	    (void)mk_addmember(bu_vls_addr(&cell_name), &backing.l, NULL,
		WMOP_UNION);
	    bu_vls_free(&cell_name);
	}
    }
    mk_lcomb(wdbp, bu_vls_addr(backing_name), &backing, 0, NULL, NULL,
	NULL, 0);
    bu_vls_free(&parent_name);
}


static int
make_island(struct bu_vls *msgs, struct subbrep_island_data *data,
    struct rt_wdb *wdbp, const char *rname, struct wmember *pcomb,
    bool diagnostics)
{
    struct wmember icomb;
    struct wmember ucomb;
    struct wmember scomb;

    const char *un = "u";
    const char *sub = "-";
    const char *isect = "+"; // UNUSED here, for BOOL_RESOLVE macro.

    /* A BRep shoal may legitimately become the nucleus of a successfully
     * split island.  local_brep_bool_op is set only for the distinct case
     * where splitting failed and the complete island is retained as a BRep. */
    const bool fallback_brep = data->island_type == BREP &&
	data->local_brep_bool_op != '\0';
    const bool partitioned = data->partition_cores != nullptr;
    char *n_bool_op;
    if (fallback_brep || partitioned) {
	n_bool_op = &(data->local_brep_bool_op);
    } else {
	n_bool_op = &(data->nucleus->params->bool_op);
    }
    if (diagnostics) {
	bu_vls_printf(msgs, "CSG island %d type %d op %c, %zu children, "
	    "%zu subtraction islands\n", data->island_id, data->island_type,
	    *n_bool_op, BU_PTBL_LEN(data->island_children),
	    BU_PTBL_LEN(data->subtractions));
	if (!fallback_brep && !partitioned)
	    bu_vls_printf(msgs, "  nucleus %d type %d op %c\n",
		data->nucleus->shoal_id, data->nucleus->shoal_type,
		data->nucleus->params->bool_op);
	for (unsigned int child_index = 0;
		child_index < BU_PTBL_LEN(data->island_children);
		++child_index) {
	    struct subbrep_shoal_data *child =
		(struct subbrep_shoal_data *)BU_PTBL_GET(
		    data->island_children, child_index);
	    bu_vls_printf(msgs, "  shoal %d type %d parent %d op %c "
		"sign %d, %zu children\n", child->shoal_id,
		child->shoal_type, child->params->csg_type,
		child->params->bool_op, child->params->negative,
		BU_PTBL_LEN(child->shoal_children));
	    for (unsigned int parameter_index = 0;
		    parameter_index < BU_PTBL_LEN(child->shoal_children);
		    ++parameter_index) {
		const struct csg_object_params *parameter =
		    (const struct csg_object_params *)BU_PTBL_GET(
			child->shoal_children, parameter_index);
		bu_vls_printf(msgs, "    child %d type %d op %c sign %d\n",
		    parameter->csg_id, parameter->csg_type,
		    parameter->bool_op, parameter->negative);
	    }
	}
    }
    struct bu_vls island_name = BU_VLS_INIT_ZERO;
    subbrep_obj_name(-1, data->island_id, rname, &island_name);

#if 0
    if (*n_bool_op == 'u') {
	bu_log("Processing island %s\n", bu_vls_addr(&island_name));
    } else {
	bu_log("Making negative island %s\n", bu_vls_addr(&island_name));
    }
#endif

    struct bu_vls shoal_name = BU_VLS_INIT_ZERO;
    struct bu_vls union_name = BU_VLS_INIT_ZERO;
    struct bu_vls sub_name = BU_VLS_INIT_ZERO;

    BU_LIST_INIT(&icomb.l);
    BU_LIST_INIT(&ucomb.l);
    bu_vls_sprintf(&union_name, "%s-unions", bu_vls_addr(&island_name));
    BU_LIST_INIT(&scomb.l);
    bu_vls_sprintf(&sub_name, "%s-subtractions", bu_vls_addr(&island_name));

    int union_shoal_cnt = 0;
    if ((fallback_brep || partitioned) && data->local_brep) {
	subbrep_obj_name(BREP, data->island_id, rname, &shoal_name);
	mk_brep(wdbp, bu_vls_addr(&shoal_name), data->local_brep);
    } else if (!partitioned && !fallback_brep) {
	subbrep_obj_name(data->nucleus->shoal_type, data->nucleus->shoal_id, rname, &shoal_name);
	make_shoal(msgs, data->nucleus, wdbp, rname);
    }

    if (bu_vls_strlen(&shoal_name)) {
	(void)mk_addmember(bu_vls_addr(&shoal_name), &(ucomb.l), NULL, WMOP_UNION);
	union_shoal_cnt++;
    }
    const char *bool_op;
    int subtraction_shoal_cnt = 0;
    if (partitioned) {
	for (size_t index = 0; index < BU_PTBL_LEN(data->partition_cores); ++index) {
	    auto *core = (struct subbrep_island_data *)BU_PTBL_GET(data->partition_cores, index);
	    make_island(msgs, core, wdbp, rname, &ucomb, diagnostics);
	    union_shoal_cnt++;
	}
    }

    // Find and handle union shoals first.
    for (unsigned int i = 0; i < BU_PTBL_LEN(data->island_children); i++) {
	struct subbrep_shoal_data *d = (struct subbrep_shoal_data *)BU_PTBL_GET(data->island_children, i);
	bool_op = BOOL_RESOLVE(*n_bool_op, d->params->bool_op);
	if (*bool_op == 'u') {
	    bu_vls_trunc(&shoal_name, 0);
	    subbrep_obj_name(d->shoal_type, d->shoal_id, rname, &shoal_name);
	    //if (*n_bool_op == 'u') {
	    //  bu_log("  unioning: %s: %s\n", bu_vls_addr(&island_name), bu_vls_addr(&shoal_name));
	    //}
	    make_shoal(msgs, d, wdbp, rname);
	    (void)mk_addmember(bu_vls_addr(&shoal_name), &(ucomb.l), NULL, db_str2op(bool_op));
	    union_shoal_cnt++;
	}
    }

    for (unsigned int i = 0; i < BU_PTBL_LEN(data->subtractions); ++i) {
	struct subbrep_island_data *subtraction = (struct subbrep_island_data *)BU_PTBL_GET(data->subtractions, i);
	struct subbrep_shoal_data *backing = negative_torus_backing(subtraction->nucleus);
	for (unsigned int child_index = 0; !backing && child_index < BU_PTBL_LEN(subtraction->island_children); ++child_index) {
	    struct subbrep_shoal_data *shoal = (struct subbrep_shoal_data *)BU_PTBL_GET(subtraction->island_children, child_index);
	    backing = negative_torus_backing(shoal);
	}
	if (!backing)
	    continue;
	bu_vls_trunc(&shoal_name, 0);
	make_negative_torus_backing(msgs, backing, wdbp, rname,
	    &shoal_name);
	(void)mk_addmember(bu_vls_addr(&shoal_name), &(ucomb.l), NULL, WMOP_UNION);
	union_shoal_cnt++;
    }

    if (!partitioned && union_shoal_cnt == 1) {
	bu_vls_sprintf(&union_name, "%s", bu_vls_addr(&shoal_name));
	//bu_log("single union name: %s\n", bu_vls_addr(&union_name));
    }

    // Have unions, get subtractions.
    for (unsigned int i = 0; i < BU_PTBL_LEN(data->island_children); i++) {
	struct subbrep_shoal_data *d = (struct subbrep_shoal_data *)BU_PTBL_GET(data->island_children, i);
	bool_op = BOOL_RESOLVE(*n_bool_op, d->params->bool_op);
	if (*bool_op == '-') {
	    bu_vls_trunc(&shoal_name, 0);
	    subbrep_obj_name(d->shoal_type, d->shoal_id, rname, &shoal_name);
	    //if (*n_bool_op == 'u') {
	    //bu_log("  subtracting: %s: %s\n", bu_vls_addr(&island_name), bu_vls_addr(&shoal_name));
	    //}
	    make_shoal(msgs, d, wdbp, rname);
	    /* FIXME: should this be WMOP_SUBTRACT */
	    (void)mk_addmember(bu_vls_addr(&shoal_name), &(scomb.l), NULL, WMOP_UNION);
	    subtraction_shoal_cnt++;
	}
    }
    // Handle subtractions
    for (unsigned int i = 0; i < BU_PTBL_LEN(data->subtractions); i++) {
	struct subbrep_island_data *n = (struct subbrep_island_data *)BU_PTBL_GET(data->subtractions, i);
	struct bu_vls subtraction_name = BU_VLS_INIT_ZERO;
	subbrep_obj_name(-1, n->island_id, rname, &subtraction_name);
	//if (*n_bool_op == 'u') {
	//  bu_log("  subtraction found for %s: %s\n", bu_vls_addr(&island_name), bu_vls_addr(&subtraction_name));
	//}
	/* FIXME: should this be WMOP_SUBTRACT */
	(void)mk_addmember(bu_vls_addr(&subtraction_name), &(scomb.l), NULL, WMOP_UNION);
	bu_vls_free(&subtraction_name);
	subtraction_shoal_cnt++;
    }

    if (partitioned || union_shoal_cnt > 1) {
	mk_lcomb(wdbp, bu_vls_addr(&union_name), &ucomb, 0, NULL, NULL, NULL, 0);
    }
    (void)mk_addmember(bu_vls_addr(&union_name), &(icomb.l), NULL, WMOP_UNION);
    if (subtraction_shoal_cnt) {
	mk_lcomb(wdbp, bu_vls_addr(&sub_name), &scomb, 0, NULL, NULL, NULL, 0);
	(void)mk_addmember(bu_vls_addr(&sub_name), &(icomb.l), NULL, WMOP_SUBTRACT);
    }
    mk_lcomb(wdbp, bu_vls_addr(&island_name), &icomb, 0, NULL, NULL, NULL, 0);
    set_attr_key(wdbp, bu_vls_addr(&island_name), "loops", data->island_loops_cnt, data->island_loops);
    set_attr_key(wdbp, bu_vls_addr(&island_name), "faces", data->island_faces_cnt, data->island_faces);

    if (*n_bool_op == 'u')
	(void)mk_addmember(bu_vls_addr(&island_name), &(pcomb->l), NULL, WMOP_UNION);

    // Debugging B-Reps - generates a B-Rep object for each island
#if 0
    if (data->local_brep) {
	unsigned char rgb[3];
	struct wmember bcomb;
	struct bu_vls bcomb_name = BU_VLS_INIT_ZERO;
	struct bu_vls brep_name = BU_VLS_INIT_ZERO;
	bu_vls_sprintf(&bcomb_name, "%s-brep_obj_%d.r", rname, data->island_id);
	BU_LIST_INIT(&bcomb.l);

	if (*n_bool_op == 'u') {
	    rgb[0] = static_cast<unsigned char>(0);
	    rgb[1] = static_cast<unsigned char>(0);
	    rgb[2] = static_cast<unsigned char>(255.0);
	} else {
	    rgb[0] = static_cast<unsigned char>(255.0);
	    rgb[1] = static_cast<unsigned char>(0);
	    rgb[2] = static_cast<unsigned char>(0);
	}
	//for (int i = 0; i < 3; ++i)
	//    rgb[i] = static_cast<unsigned char>(255.0 * drand48() + 0.5);

	bu_vls_sprintf(&brep_name, "%s-brep_obj_%d.s", rname, data->island_id);
	mk_brep(wdbp, bu_vls_addr(&brep_name), (void *)(data->local_brep));

	(void)mk_addmember(bu_vls_addr(&brep_name), &(bcomb.l), NULL, WMOP_UNION);
	mk_lcomb(wdbp, bu_vls_addr(&bcomb_name), &bcomb, 1, "plastic", "di=.8 sp=.2", rgb, 0);

	bu_vls_free(&brep_name);
	bu_vls_free(&bcomb_name);
    }
#endif


    bu_vls_free(&island_name);
    return 0;
}

/* return codes:
 * -1 get internal failure
 *  0 success
 *  1 not a brep
 *  2 not a valid brep
 */
static void
report_raydiff_diagnostics(struct bu_vls *log,
    const struct analyze_raydiff_results *results)
{
    if (!log || !results)
	return;

    const size_t report_limit = 8;
    const struct bu_ptbl *tables[] = {results->left, results->right};
    const char *labels[] = {"source-only", "generated-only"};
    for (size_t table_index = 0; table_index < 2; ++table_index) {
	const size_t segment_count = BU_PTBL_LEN(tables[table_index]);
	bu_vls_printf(log, "Ray-difference %s segments: %zu\n",
	    labels[table_index], segment_count);
	const size_t print_count = std::min(segment_count, report_limit);
	for (size_t segment_index = 0; segment_index < print_count;
		++segment_index) {
	    const struct diff_seg *segment =
		(const struct diff_seg *)BU_PTBL_GET(tables[table_index],
		    segment_index);
	    bu_vls_printf(log,
		"  %s[%zu] %.17g %.17g %.17g -> %.17g %.17g %.17g\n",
		labels[table_index], segment_index,
		V3ARGS(segment->in_pt), V3ARGS(segment->out_pt));
	}
    }
}

static bool
verify_cylindrical_trim_reference(struct db_i *dbip, struct bu_vls *log, const ON_Brep &source,
    const char *candidate, struct bn_tol &tol, double deviation)
{
    size_t repairs;
    auto reference = csg_cylindrical_trim_reference(source, deviation, repairs);
    if (!reference)
	return false;

    const std::string prefix = std::string(candidate) + ".verification";
    std::string name = prefix;
    for (size_t suffix = 1; db_lookup(dbip, name.c_str(), LOOKUP_QUIET) != RT_DIR_NULL; ++suffix)
	name = prefix + std::to_string(suffix);
    auto *wdbp = wdb_dbopen(dbip, RT_WDB_TYPE_DB_INMEM_APPEND_ONLY);
    if (!wdbp)
	return false;
    const int written = mk_brep(wdbp, name.c_str(), reference.get());
    auto *entry = db_lookup(dbip, name.c_str(), LOOKUP_QUIET);
    if (!entry)
	return false;

    int differs = -1;
    if (!written) {
	struct analyze_raydiff_results *results = nullptr;
	differs = analyze_raydiff(&results, dbip, name.c_str(), candidate, &tol, 1);
	analyze_raydiff_results_free(results);
    }
    if (db_dirdelete(dbip, entry)) {
	bu_vls_printf(log, "Could not remove in-memory verification reference %s\n", name.c_str());
	return false;
    }
    if (differs)
	return false;

    bu_vls_printf(log, "Passed ray-difference check after reconstructing %zu cylindrical cap trims in a verification copy\n", repairs);
    return true;
}

int
_obj_brep_to_csg(struct ged *gedp, struct bu_vls *log, struct bu_attribute_value_set *UNUSED(ito), struct directory *dp,
    int verify, struct bu_vls *retname, double max_deviation_mm = 0.0)
{
    /* Unpack B-Rep */
    struct rt_db_internal intern;
    struct rt_brep_internal *brep_ip = NULL;
    RT_DB_INTERNAL_INIT(&intern)
    if (rt_db_get_internal(&intern, dp, gedp->dbip, NULL) < 0) {
	return -1;
    }
    if (intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_BREP) {
	bu_vls_printf(log, "%s is not a B-Rep - aborting\n", dp->d_namep);
	return 1;
    } else {
	brep_ip = (struct rt_brep_internal *)intern.idb_ptr;
    }
    RT_BREP_CK_MAGIC(brep_ip);
#if 0
    if (!rt_brep_valid(&intern, NULL)) {
	bu_vls_printf(log, "%s is not a valid B-Rep - aborting\n", dp->d_namep);
	return 2;
    }
#endif
    ON_Brep *brep = brep_ip->brep;

    struct wmember pcomb;
    struct bu_vls core_name = BU_VLS_INIT_ZERO;
    struct bu_vls comb_name = BU_VLS_INIT_ZERO;
    struct bu_vls root_name = BU_VLS_INIT_ZERO;
    bu_path_component(&core_name, dp->d_namep, BU_PATH_BASENAME_EXTLESS);
    const bool approximate = max_deviation_mm > 0.0;
    const char *prefix = approximate ? "acsg" : "csg";
    bu_vls_sprintf(&root_name, "%s-%s", bu_vls_addr(&core_name), prefix);
    bu_vls_sprintf(&comb_name, "%s_%s.c", prefix, bu_vls_addr(&core_name));
    if (retname) bu_vls_sprintf(retname, "%s", bu_vls_addr(&comb_name));

    // Only do this if we haven't already done it - tree walking may
    // result in multiple references to a single object
    if (db_lookup(gedp->dbip, bu_vls_addr(&comb_name), LOOKUP_QUIET) == RT_DIR_NULL) {
	bu_vls_printf(log, "Converting %s to %s\n", dp->d_namep, bu_vls_addr(&comb_name));
	if (verify)
	    report_extrusion_diagnostics(log, brep);

	BU_LIST_INIT(&pcomb.l);

	struct bu_ptbl *subbreps = approximate ? brep_to_csg_approximate(log, brep, max_deviation_mm) : brep_to_csg(log, brep);

	if (subbreps) {
	    int have_non_breps = 0;
	    for (unsigned int i = 0; i < BU_PTBL_LEN(subbreps); i++) {
		struct subbrep_island_data *sb = (struct subbrep_island_data *)BU_PTBL_GET(subbreps, i);
		if (sb->island_type != BREP) have_non_breps++;
	    }
	    if (!have_non_breps) {
		brep_to_csg_free(subbreps);
		return 2;
	    }

	    struct rt_wdb *wdbp = wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DEFAULT);
	    for (unsigned int i = 0; i < BU_PTBL_LEN(subbreps); i++) {
		struct subbrep_island_data *sb = (struct subbrep_island_data *)BU_PTBL_GET(subbreps, i);
		make_island(log, sb, wdbp, bu_vls_addr(&root_name), &pcomb,
		    verify != 0);
	    }
	    brep_to_csg_free(subbreps);

	    // Only do a combination if the comb structure has more than one entry in the list.
	    struct bu_list *olist;
	    int comb_objs = 0;
	    for (BU_LIST_FOR(olist, bu_list, &pcomb.l)) comb_objs++;
	    if (comb_objs > 1) {
		// We're not setting the region flag here in case there is a hierarchy above us that
		// takes care of it.  TODO - support knowing whether that's true and doing the right thing.
		mk_lcomb(wdbp, bu_vls_addr(&comb_name), &pcomb, 0, NULL, NULL, NULL, 0);
	    } else {
		// TODO - Fix up name of first item in list to reflect top level naming to
		// avoid an unnecessary level of hierarchy.
		//bu_log("only one level... - %s\n", ((struct wmember *)pcomb.l.forw)->wm_name);
		/*
		  int ac = 3;
		  const char **av = (const char **)bu_calloc(4, sizeof(char *), "killtree argv");
		  av[0] = "mv";
		  av[1] = ((struct wmember *)pcomb.l.forw)->wm_name;
		  av[2] = bu_vls_addr(&comb_name);
		  av[3] = (char *)0;
		  (void)ged_move(gedp, ac, av);
		  bu_free(av, "free av array");
		  bu_vls_sprintf(&comb_name, "%s", ((struct wmember *)pcomb.l.forw)->wm_name);
		*/
		mk_lcomb(wdbp, bu_vls_addr(&comb_name), &pcomb, 0, NULL, NULL, NULL, 0);
	    }

	    // Verify that the resulting csg tree and the original B-Rep pass a difference test.
	    if (verify || approximate) {
		ON_BoundingBox bbox;
		struct bn_tol tol = BN_TOL_INIT_TOL;
		brep->GetBoundingBox(bbox);
		tol.dist = (bbox.Diagonal().Length() / 100.0);
		bu_vls_printf(log, "Analyzing %s csg conversion, tol %f...\n", dp->d_namep, tol.dist);
		struct analyze_raydiff_results *diff_results = NULL;
		const int differs = analyze_raydiff(&diff_results, gedp->dbip,
		    dp->d_namep, bu_vls_addr(&comb_name), &tol, 1);
		if (differs && !(differs == 1 && approximate && verify_cylindrical_trim_reference(gedp->dbip,
			log, *brep, bu_vls_addr(&comb_name), tol, max_deviation_mm))) {
		    report_raydiff_diagnostics(log, diff_results);
		    analyze_raydiff_results_free(diff_results);
		    /* remove generated tree if debugging flag isn't passed - not valid */
		    int ac = 3;
		    const char *av[3] = {"killtree", "-f", NULL};
		    av[2] = bu_vls_cstr(&comb_name);
		    (void)ged_exec_killtree(gedp, ac, av);
		    bu_vls_printf(log, "Error: %s did not pass diff test at tol %f, rejecting\n", bu_vls_addr(&comb_name), tol.dist);
		    return 2;
		}
		analyze_raydiff_results_free(diff_results);
	    }
	} else {
	    return 2;
	}
    } else {
	if (approximate) {
	    bu_vls_printf(log, "Approximate output %s already exists; convert a differently named copy of the source to compare tolerances.\n",
		bu_vls_addr(&comb_name));
	    return 2;
	}
	bu_vls_printf(log, "Conversion object %s for %s already exists, skipping.\n", bu_vls_addr(&comb_name), dp->d_namep);
    }
    return 0;
}







/*************************************************/
/*               Tree walking, etc.              */
/*************************************************/

int comb_to_csg(struct ged *gedp, struct bu_vls *log, struct bu_attribute_value_set *ito, struct directory *dp, int verify);

static int
brep_csg_conversion_tree(struct ged *gedp, struct bu_vls *log, struct bu_attribute_value_set *ito, const union tree *oldtree, union tree *newtree, int verify)
{
    int ret = 0;
    int brep_c;
    struct bu_vls tmpname = BU_VLS_INIT_ZERO;
    struct bu_vls newname = BU_VLS_INIT_ZERO;
    char *oldname = NULL;
    *newtree = *oldtree;
    switch (oldtree->tr_op) {
	case OP_UNION:
	case OP_INTERSECT:
	case OP_SUBTRACT:
	case OP_XOR:
	    /* convert right */
	    //bu_log("convert right\n");
	    newtree->tr_b.tb_right = new tree;
	    RT_TREE_INIT(newtree->tr_b.tb_right);
	    ret |= brep_csg_conversion_tree(gedp, log, ito, oldtree->tr_b.tb_right, newtree->tr_b.tb_right, verify);
	    /* fall through */
	case OP_NOT:
	case OP_GUARD:
	case OP_XNOP:
	    /* convert left */
	    //bu_log("convert left\n");
	    BU_ALLOC(newtree->tr_b.tb_left, union tree);
	    RT_TREE_INIT(newtree->tr_b.tb_left);
	    ret |= brep_csg_conversion_tree(gedp, log, ito, oldtree->tr_b.tb_left, newtree->tr_b.tb_left, verify);
	    break;
	case OP_DB_LEAF:
	    oldname = oldtree->tr_l.tl_name;
	    bu_vls_sprintf(&tmpname, "csg_%s", oldname);
	    if (db_lookup(gedp->dbip, bu_vls_addr(&tmpname), LOOKUP_QUIET) == RT_DIR_NULL) {
		struct directory *dir = db_lookup(gedp->dbip, oldname, LOOKUP_QUIET);

		if (dir != RT_DIR_NULL) {
		    if (dir->d_flags & RT_DIR_COMB) {
			ret = comb_to_csg(gedp, log, ito, dir, verify);
			if (!ret) {
			    newtree->tr_l.tl_name = (char*)bu_malloc(strlen(bu_vls_addr(&tmpname))+1, "char");
			    bu_strlcpy(newtree->tr_l.tl_name, bu_vls_addr(&tmpname), strlen(bu_vls_addr(&tmpname))+1);
			}
			bu_vls_free(&tmpname);
		    } else {
			// It's a primitive. If it's a b-rep object, convert it. Otherwise,
			// just duplicate it. Might need better error codes from _obj_brep_to_csg for this...
			brep_c = _obj_brep_to_csg(gedp, log, ito, dir, verify, &newname);
			switch (brep_c) {
			    case 0:
				bu_vls_printf(log, "processed brep %s.\n", bu_vls_addr(&newname));
				newtree->tr_l.tl_name = (char*)bu_malloc(strlen(bu_vls_addr(&newname))+1, "char");
				bu_strlcpy(newtree->tr_l.tl_name, bu_vls_addr(&newname), strlen(bu_vls_addr(&newname))+1);
				bu_vls_free(&newname);
				break;
			    case 1:
				bu_vls_printf(log, "non brep solid %s.\n", bu_vls_addr(&tmpname));
				newtree->tr_l.tl_name = (char*)bu_malloc(strlen(bu_vls_addr(&tmpname))+1, "char");
				bu_strlcpy(newtree->tr_l.tl_name, oldname, strlen(oldname)+1);
				break;
			    case 2:
				bu_vls_printf(log, "unconverted brep %s.\n", bu_vls_addr(&tmpname));
				newtree->tr_l.tl_name = (char*)bu_malloc(strlen(bu_vls_addr(&tmpname))+1, "char");
				bu_strlcpy(newtree->tr_l.tl_name, oldname, strlen(oldname)+1);
				break;
			    default:
				bu_vls_printf(log, "what?? %s.\n", bu_vls_addr(&tmpname));
				break;
			}
		    }
		} else {
		    bu_vls_printf(log, "Cannot find %s.\n", oldname);
		    newtree = NULL;
		    ret |= BRLCAD_ERROR;
		}
	    } else {
		bu_vls_printf(log, "%s already exists.\n", bu_vls_addr(&tmpname));
		newtree->tr_l.tl_name = (char*)bu_malloc(strlen(bu_vls_addr(&tmpname))+1, "char");
		bu_strlcpy(newtree->tr_l.tl_name, bu_vls_addr(&tmpname), strlen(bu_vls_addr(&tmpname))+1);
	    }
	    bu_vls_free(&tmpname);
	    break;
	default:
	    bu_log("huh??\n");
	    break;
    }

    return ret;
}


int
comb_to_csg(struct ged *gedp, struct bu_vls *log, struct bu_attribute_value_set *ito, struct directory *dp, int verify)
{
    struct rt_db_internal intern;
    struct rt_comb_internal *comb_internal = NULL;
    struct bu_vls comb_name = BU_VLS_INIT_ZERO;
    bu_vls_sprintf(&comb_name, "csg_%s", dp->d_namep);

    RT_DB_INTERNAL_INIT(&intern)

    if (rt_db_get_internal(&intern, dp, gedp->dbip, NULL) < 0) {
	return -1;
    }

    RT_CK_COMB(intern.idb_ptr);
    comb_internal = (struct rt_comb_internal *)intern.idb_ptr;

    struct rt_wdb *wdbp = wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DEFAULT);
    if (comb_internal->tree == NULL) {
	// Empty tree
	(void)wdb_export(wdbp, bu_vls_addr(&comb_name), comb_internal, ID_COMBINATION, 1);
	return 0;
    }

    RT_CK_TREE(comb_internal->tree);
    union tree *oldtree = comb_internal->tree;
    struct rt_comb_internal *new_internal;

    BU_ALLOC(new_internal, struct rt_comb_internal);
    *new_internal = *comb_internal;
    BU_ALLOC(new_internal->tree, union tree);
    RT_TREE_INIT(new_internal->tree);

    union tree *newtree = new_internal->tree;

    if (brep_csg_conversion_tree(gedp, log, ito, oldtree, newtree, verify) & BRLCAD_ERROR)
	bu_log("Error (brep/csg.cpp:%d) brep_csg_conversion_tree\n", __LINE__);

    (void)wdb_export(wdbp, bu_vls_addr(&comb_name), (void *)new_internal, ID_COMBINATION, 1);

    return 0;
}

extern "C"
int _ged_brep_to_csg(struct ged *gedp, const char *dp_name, int verify, double max_deviation_mm)
{
    struct bu_attribute_value_set ito = BU_AVS_INIT_ZERO; /* islands to objects */
    int ret = 0;
    struct bu_vls log = BU_VLS_INIT_ZERO;
    struct directory *dp = db_lookup(gedp->dbip, dp_name, LOOKUP_QUIET);
    if (dp == RT_DIR_NULL) return BRLCAD_ERROR;

    if (dp->d_flags & RT_DIR_COMB) {
	ret = comb_to_csg(gedp, &log, &ito, dp, verify) ? BRLCAD_ERROR : BRLCAD_OK;
    } else {
	ret = _obj_brep_to_csg(gedp, &log, &ito, dp, verify, NULL, max_deviation_mm) ? BRLCAD_ERROR : BRLCAD_OK;
    }

    bu_vls_sprintf(gedp->ged_result_str, "%s", bu_vls_addr(&log));
    bu_vls_free(&log);
    return ret;
}
// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
