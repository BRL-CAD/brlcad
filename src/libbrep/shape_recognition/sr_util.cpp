/*                        U T I L . C P P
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
/** @file util.cpp
 *
 * Brief description
 *
 */

#include "common.h"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <vector>

#include "bu/log.h"
#include "bu/str.h"
#include "bu/malloc.h"
#include "bn/tol.h"
#include "brep/defines.h"
#include "brep/util.h"
#include "shape_recognition.h"

#define COMMA ','

static bool
near_scalar(double first, double second, double scale)
{
    return fabs(first - second) <= ON_ZERO_TOLERANCE * std::max(1.0, scale);
}

static bool
near_vector(const ON_3dVector &first, const ON_3dVector &second, double scale)
{
    return (first - second).Length() <=
	ON_ZERO_TOLERANCE * std::max(1.0, scale);
}

static bool
translational_nurbs_direction(const ON_NurbsSurface &surface, int direction,
	ON_3dVector *translation)
{
    /* A tensor-product NURBS is a translational sweep when every profile row
     * has the same Euclidean offset and its weights differ from the base row
     * by one row-wide factor.  The latter makes the weight net separable, so
     * rational profile weights cannot couple profile position to path
     * position.  Collinear, monotone row offsets permit degree-elevated and
     * nonlinearly parameterized paths without accepting folds or reversals. */
    const int profile_direction = 1 - direction;
    const int path_count = surface.CVCount(direction);
    const int profile_count = surface.CVCount(profile_direction);
    if (path_count < 2 || profile_count < 2)
	return false;

    const auto get_cv = [&surface, direction](int path_index,
	    int profile_index, ON_3dPoint &point, double &weight) {
	const int u = direction == 0 ? path_index : profile_index;
	const int v = direction == 0 ? profile_index : path_index;
	ON_4dPoint homogeneous;
	if (!surface.GetCV(u, v, point) ||
		!surface.GetCV(u, v, homogeneous) ||
		!ON_IsValid(homogeneous.w) ||
		fabs(homogeneous.w) <= ON_ZERO_TOLERANCE)
	    return false;
	weight = homogeneous.w;
	return point.IsValid();
    };

    ON_3dPoint first_start;
    ON_3dPoint first_end;
    double first_start_weight = 0.0;
    double first_end_weight = 0.0;
    if (!get_cv(0, 0, first_start, first_start_weight) ||
	    !get_cv(path_count - 1, 0, first_end, first_end_weight))
	return false;

    const ON_3dVector sweep = first_end - first_start;
    double coordinate_scale = std::max(first_start.MaximumCoordinate(),
	first_end.MaximumCoordinate());
    coordinate_scale = std::max(coordinate_scale, sweep.Length());
    const double sweep_tolerance = ON_ZERO_TOLERANCE *
	std::max(1.0, coordinate_scale);
    const double sweep_length_squared = sweep.LengthSquared();
    if (sweep_length_squared <= sweep_tolerance * sweep_tolerance)
	return false;

    double previous_fraction = 0.0;
    for (int path_index = 0; path_index < path_count; ++path_index) {
	ON_3dPoint row_start;
	double row_start_weight = 0.0;
	if (!get_cv(path_index, 0, row_start, row_start_weight))
	    return false;

	const ON_3dVector row_offset = row_start - first_start;
	const double fraction = (row_offset * sweep) / sweep_length_squared;
	const ON_3dVector expected_offset = fraction * sweep;
	if (!near_vector(row_offset, expected_offset, coordinate_scale) ||
		fraction < -ON_ZERO_TOLERANCE ||
		fraction > 1.0 + ON_ZERO_TOLERANCE ||
		(path_index > 0 &&
		 fraction + ON_ZERO_TOLERANCE < previous_fraction))
	    return false;
	previous_fraction = fraction;

	const double weight_ratio = row_start_weight / first_start_weight;
	for (int profile_index = 0; profile_index < profile_count;
		++profile_index) {
	    ON_3dPoint base_point;
	    ON_3dPoint row_point;
	    double base_weight = 0.0;
	    double row_weight = 0.0;
	    if (!get_cv(0, profile_index, base_point, base_weight) ||
		    !get_cv(path_index, profile_index, row_point,
			row_weight))
		return false;
	    coordinate_scale = std::max(coordinate_scale,
		std::max(base_point.MaximumCoordinate(),
		    row_point.MaximumCoordinate()));
	    const double candidate_ratio = row_weight / base_weight;
	    if (!near_vector(row_point - base_point, row_offset,
		    coordinate_scale) ||
		    !near_scalar(candidate_ratio, weight_ratio,
			std::max(fabs(weight_ratio), fabs(candidate_ratio))))
		return false;
	}
    }

    if (!near_scalar(previous_fraction, 1.0, 1.0))
	return false;
    *translation = sweep;
    return true;
}

bool
exact_translational_surface(const ON_Surface *surface, int *path_direction,
	ON_3dVector *translation)
{
    if (!surface || !path_direction || !translation)
	return false;

    ON_NurbsSurface nurbs;
    if (surface->GetNurbForm(nurbs) <= 0 || !nurbs.IsValid())
	return false;

    for (int direction = 0; direction < 2; ++direction) {
	ON_3dVector candidate;
	if (translational_nurbs_direction(nurbs, direction, &candidate)) {
	    *path_direction = direction;
	    *translation = candidate;
	    return true;
	}
    }
    return false;
}

static double
fit_translation_direction(ON_3dVector &translation, ON_NurbsSurface surface, int direction)
{
    const double no_fit = std::numeric_limits<double>::infinity();
    if (direction && !surface.Transpose())
	return no_fit;
    const int path_count = surface.CVCount(0);
    const int profile_count = surface.CVCount(1);
    if (!surface.IsClamped(0))
	return no_fit;

    std::vector<ON_3dPoint> base(profile_count);
    std::vector<ON_3dVector> row_offsets(path_count, ON_3dVector::ZeroVector);
    for (int section = 0; section < profile_count; ++section) {
	const double weight = surface.Weight(0, section);
	if (!(weight > DBL_MIN) || !ON_IsValid(weight) ||
	    !surface.GetCV(0, section, base[section]) || !base[section].IsValid())
	    return no_fit;
	for (int row = 1; row < path_count; ++row) {
	    const double row_weight = surface.Weight(row, section);
	    ON_3dPoint point;
	    if (row_weight < weight || row_weight > weight || !ON_IsValid(row_weight) ||
		!surface.GetCV(row, section, point) || !point.IsValid())
		return no_fit;
	    row_offsets[row] += (point - base[section]) / profile_count;
	}
    }

    ON_3dVector axis = row_offsets.back();
    if (!axis.Unitize())
	return no_fit;
    std::vector<ON_3dVector> stations;
    stations.reserve(path_count);
    double previous = 0.0;
    for (const auto &offset : row_offsets) {
	const double distance = offset * axis;
	if (!ON_IsValid(distance) || distance < previous)
	    return no_fit;
	stations.emplace_back(distance * axis);
	previous = distance;
    }

    double bound = 0.0;
    for (int section = 0; section < profile_count; ++section) {
	ON_3dVector correction = ON_3dVector::ZeroVector;
	for (int row = 0; row < path_count; ++row) {
	    ON_3dPoint point;
	    if (!surface.GetCV(row, section, point))
		return no_fit;
	    correction += (point - base[section] - stations[row]) / path_count;
	}
	const ON_3dPoint profile = base[section] + correction;
	for (int row = 0; row < path_count; ++row) {
	    ON_3dPoint source;
	    const ON_3dPoint target = profile + stations[row];
	    const double weight = surface.Weight(row, section);
	    if (!target.IsValid() || !surface.GetCV(row, section, source) ||
		!surface.SetCV(row, section, ON_4dPoint(target.x * weight, target.y * weight, target.z * weight, weight)))
		return no_fit;
	    ON_3dPoint stored;
	    if (!surface.GetCV(row, section, stored) || !stored.IsValid())
		return no_fit;
	    const double scale = std::max({1.0, source.MaximumCoordinate(), stored.MaximumCoordinate()});
	    bound = std::max(bound, source.DistanceTo(stored) + ON_ZERO_TOLERANCE * scale);
	}
    }

    if (!translational_nurbs_direction(surface, 0, &translation))
	return no_fit;
    return bound;
}

double
fit_translational_surface(int &path_direction, ON_3dVector &translation, const ON_NurbsSurface &surface)
{
    double best = std::numeric_limits<double>::infinity();
    if (!surface.IsValid())
	return best;
    for (int direction = 0; direction < 2; ++direction) {
	ON_3dVector candidate;
	const double bound = fit_translation_direction(candidate, surface, direction);
	if (bound < best) {
	    best = bound;
	    path_direction = direction;
	    translation = candidate;
	}
    }
    return best;
}

static void
append_trim_interior_samples(ON_3dPointArray *samples, const ON_BrepTrim *trim)
{
    const double offset_fractions[] = {1.0e-4, 1.0e-3, 1.0e-2};

    if (!samples || !trim || !trim->Face() || !trim->Face()->SurfaceOf())
	return;

    const ON_BrepFace *face = trim->Face();
    const ON_Interval u_domain = face->Domain(0);
    const ON_Interval v_domain = face->Domain(1);
    const double domain_scale = std::min(u_domain.Length(), v_domain.Length());
    if (!(domain_scale > 0.0))
	return;

    ON_3dPoint boundary_uv;
    ON_3dVector tangent;
    if (!trim->Ev1Der(trim->Domain().Mid(), boundary_uv, tangent))
	return;

    ON_2dVector inward(-tangent.y, tangent.x);
    if (!inward.Unitize())
	return;

    for (double offset_fraction : offset_fractions) {
	const ON_2dPoint sample_uv(boundary_uv.x + domain_scale * offset_fraction * inward.x,
		boundary_uv.y + domain_scale * offset_fraction * inward.y);
	if (sample_uv.x <= u_domain.Min() || sample_uv.x >= u_domain.Max() ||
		sample_uv.y <= v_domain.Min() || sample_uv.y >= v_domain.Max())
	    continue;
	const ON_3dPoint sample = face->PointAt(sample_uv.x, sample_uv.y);
	if (sample.IsValid())
	    samples->Append(sample);
    }
}

void
append_loop_interior_samples(ON_3dPointArray *samples, const ON_BrepLoop *loop)
{
    if (!samples || !loop)
	return;
    for (int trim_index = 0; trim_index < loop->TrimCount(); ++trim_index)
	append_trim_interior_samples(samples, loop->Trim(trim_index));
}

static void
classify_mating_loop(const ON_BrepLoop *loop, const std::set<int> &island_loops, int *pos_cnt, int *neg_cnt)
{
    if (!loop || !pos_cnt || !neg_cnt)
	return;

    const ON_BrepFace *mating_face = loop->Face();
    for (int trim_index = 0; trim_index < loop->TrimCount(); ++trim_index) {
	const ON_BrepTrim *mating_trim = loop->Trim(trim_index);
	const ON_BrepEdge *edge = mating_trim ? mating_trim->Edge() : NULL;
	if (!mating_trim || !edge)
	    continue;

	const ON_3dPoint mating_uv = mating_trim->PointAt(mating_trim->Domain().Mid());
	ON_3dPoint boundary_point;
	ON_3dVector normal;
	if (!mating_face->SurfaceOf()->EvNormal(mating_uv.x, mating_uv.y, boundary_point, normal))
	    continue;
	if (mating_face->m_bRev)
	    normal.Reverse();

	for (int edge_trim_index = 0; edge_trim_index < edge->TrimCount(); ++edge_trim_index) {
	    const ON_BrepTrim *adjacent_trim = edge->Trim(edge_trim_index);
	    if (!adjacent_trim || adjacent_trim == mating_trim || !adjacent_trim->Loop() ||
		island_loops.find(adjacent_trim->Loop()->m_loop_index) == island_loops.end())
		continue;

	    ON_3dPointArray interior_samples;
	    append_trim_interior_samples(&interior_samples, adjacent_trim);
	    for (int sample_index = 0; sample_index < interior_samples.Count(); ++sample_index) {
		const double distance = (interior_samples[sample_index] - boundary_point) * normal;
		if (distance > BREP_PLANAR_TOL) (*pos_cnt)++;
		if (distance < -BREP_PLANAR_TOL) (*neg_cnt)++;
	    }
	}
    }
}


void
set_key(struct bu_vls *key, int k_cnt, int *k_array)
{
    for (int i = 0; i < k_cnt; i++) {
	bu_vls_printf(key, "%d", k_array[i]);
	if (i != k_cnt - 1) bu_vls_printf(key, "%c", COMMA);
    }
}


void
set_to_array(int **array, int *array_cnt, std::set<int> *set)
{
    std::set<int>::iterator s_it;
    int i = 0;
    if (*array) bu_free((*array), "free old array");
    (*array_cnt) = set->size();
    if ((*array_cnt) > 0) {
	(*array) = (int *)bu_calloc((*array_cnt), sizeof(int), "array");
	for (s_it = set->begin(); s_it != set->end(); s_it++) {
	    (*array)[i] = *s_it;
	    i++;
	}
    }
}


void
array_to_set(std::set<int> *set, int *array, int array_cnt)
{
    for (int i = 0; i < array_cnt; i++) {
	set->insert(array[i]);
    }
}


void
csg_object_params_init(struct csg_object_params *csg, struct subbrep_shoal_data *d)
{
    csg->s = d;
    csg->csg_type = 0;
    csg->negative = 0;
    csg->csg_id = -1;
    csg->bool_op = '\0';
    csg->angle = 0.0;
    csg->planes = NULL;
    csg->csg_faces = NULL;
    csg->csg_verts = NULL;
    csg->profile_curve_cnt = 0;
    csg->profile_curves = NULL;
}


void
csg_object_params_free(struct csg_object_params *csg)
{
    if (!csg) return;
    if (csg->planes) bu_free(csg->planes, "free planes");
    if (csg->csg_faces) bu_free(csg->csg_faces, "free faces");
    if (csg->csg_verts) bu_free(csg->csg_verts, "free verts");
    for (size_t curve_index = 0; curve_index < csg->profile_curve_cnt;
	    ++curve_index)
	delete csg->profile_curves[curve_index];
    if (csg->profile_curves)
	bu_free(csg->profile_curves, "free sweep profile curves");
}


void
subbrep_shoal_init(struct subbrep_shoal_data *data, struct subbrep_island_data *i)
{
    data->i = i;
    data->recipe = nullptr;
    data->local_brep = NULL;
    data->local_brep_has_exact_mates = 0;
    BU_GET(data->params, struct csg_object_params);
    csg_object_params_init(data->params, data);
    BU_GET(data->shoal_children, struct bu_ptbl);
    bu_ptbl_init(data->shoal_children, 8, "sub_params table");
    data->shoal_loops = NULL;
    data->shoal_loops_cnt = 0;
}


void
subbrep_shoal_free(struct subbrep_shoal_data *data)
{
    if (!data) return;
    delete data->recipe;
    delete data->local_brep;
    data->local_brep = NULL;
    csg_object_params_free(data->params);
    BU_PUT(data->params, struct csg_object_params);
    data->params = NULL;
    for (unsigned int i = 0; i < BU_PTBL_LEN(data->shoal_children); i++) {
	struct csg_object_params *c = (struct csg_object_params *)BU_PTBL_GET(data->shoal_children, i);
	csg_object_params_free(c);
	BU_PUT(c, struct csg_object_params);
    }
    bu_ptbl_free(data->shoal_children);
    BU_PUT(data->shoal_children, struct bu_ptbl);
    if (data->shoal_loops) bu_free(data->shoal_loops, "free loop array");
}


void
subbrep_island_init(struct subbrep_island_data *obj, const ON_Brep *brep)
{
    if (!obj) return;

    /* We're a B-Rep until proven otherwise */
    obj->island_type = BREP;

    obj->brep = brep;
    obj->local_brep = NULL;
    obj->local_brep_bool_op = '\0';
    obj->partition_cores = NULL;

    obj->bbox = new ON_BoundingBox();
    ON_MinMaxInit(&(obj->bbox->m_min), &(obj->bbox->m_max));

    BU_GET(obj->nucleus, struct subbrep_shoal_data);
    subbrep_shoal_init(obj->nucleus, obj);

    BU_GET(obj->island_children, struct bu_ptbl);
    bu_ptbl_init(obj->island_children, 8, "children table");

    BU_GET(obj->subtractions, struct bu_ptbl);
    bu_ptbl_init(obj->subtractions, 8, "children table");

    BU_GET(obj->key, struct bu_vls);
    bu_vls_init(obj->key);

    obj->obj_cnt = NULL;
    obj->island_faces = NULL;
    obj->island_loops = NULL;
    obj->fol = NULL;
    obj->fil = NULL;
    obj->null_verts = NULL;
    obj->null_edges = NULL;
}


void
subbrep_island_free(struct subbrep_island_data *obj)
{
    if (!obj)
	return;

    obj->brep = NULL;
    if (obj->partition_cores) {
	for (size_t index = 0; index < BU_PTBL_LEN(obj->partition_cores); ++index) {
	    auto *core = (struct subbrep_island_data *)BU_PTBL_GET(obj->partition_cores, index);
	    subbrep_island_free(core);
	    BU_PUT(core, struct subbrep_island_data);
	}
	bu_ptbl_free(obj->partition_cores);
	BU_PUT(obj->partition_cores, struct bu_ptbl);
	obj->partition_cores = NULL;
    }
    if (obj->local_brep) {
	delete obj->local_brep;
	obj->local_brep = NULL;
    }

    delete obj->bbox;

    if (obj->nucleus) {
	subbrep_shoal_free(obj->nucleus);
	    BU_PUT(obj->nucleus, struct subbrep_shoal_data);
	obj->nucleus = NULL;
    }

    if (obj->key) {
	bu_vls_free(obj->key);
	BU_PUT(obj->key, struct bu_vls);
	obj->key = NULL;
    }

    for (unsigned int i = 0; i < BU_PTBL_LEN(obj->island_children); i++) {
	struct subbrep_shoal_data *cobj = (struct subbrep_shoal_data *)BU_PTBL_GET(obj->island_children, i);
	if (cobj) {
	    subbrep_shoal_free(cobj);
	    BU_PUT(cobj, struct subbrep_shoal_data);
	}
    }
    if (obj->island_children) {
	bu_ptbl_free(obj->island_children);
	BU_PUT(obj->island_children, struct bu_ptbl);
	obj->island_children = NULL;
    }

    /* Anything in here will be freed elsewhere */
    if (obj->subtractions) {
	bu_ptbl_free(obj->subtractions);
	BU_PUT(obj->subtractions, struct bu_ptbl);
	obj->subtractions = NULL;
    }

    if (obj->island_faces) {
	bu_free(obj->island_faces, "obj faces");
	obj->island_faces = NULL;
    }
    if (obj->island_loops) {
	bu_free(obj->island_loops, "obj loops");
	obj->island_loops = NULL;
    }
    if (obj->fol) {
	bu_free(obj->fol, "obj fol");
	obj->fol = NULL;
    }
    if (obj->fil) {
	bu_free(obj->fil, "obj fil");
	obj->fil = NULL;
    }
    if (obj->null_verts) {
	bu_free(obj->null_verts, "ignore verts");
	obj->null_verts = NULL;
    }
    if (obj->null_edges) {
	bu_free(obj->null_edges, "ignore edges");
	obj->null_edges = NULL;
    }
}

surface_t
GetSurfaceType(const ON_Surface *orig_surface)
{
    return GetSurfaceType(orig_surface, brep_support_tol);
}

surface_t
GetSurfaceType(const ON_Surface *orig_surface, double tolerance_limit)
{
    if (orig_surface->IsPlanar(NULL, std::min(BREP_PLANAR_TOL, tolerance_limit))) {
	if (ON_RevSurface::Cast(orig_surface) &&
		orig_surface->IsTorus(nullptr, ON_ZERO_TOLERANCE))
	    return SURFACE_TORUS;
	return SURFACE_PLANE;
    }
    if (orig_surface->IsSphere(NULL, std::min(BREP_SPHERICAL_TOL, tolerance_limit)))
	return SURFACE_SPHERE;
    if (orig_surface->IsCylinder(NULL, std::min(BREP_CYLINDRICAL_TOL, tolerance_limit)))
	return SURFACE_CYLINDER;
    if (orig_surface->IsCone(NULL, std::min(BREP_CONIC_TOL, tolerance_limit)))
	return SURFACE_CONE;
    if (orig_surface->IsTorus(NULL, std::min(BREP_TOROIDAL_TOL, tolerance_limit)))
	return SURFACE_TORUS;
    return SURFACE_GENERAL;
}


surface_t
subbrep_highest_order_face(struct subbrep_island_data *data)
{
    //int planar = 0;
    //int spherical = 0;
    //int cylindrical = 0;
    //int cone = 0;
    //int torus = 0;
    //int general = 0;
    surface_t *fstypes = (surface_t *)data->face_surface_types;
    surface_t hofo = SURFACE_PLANE;
    for (int i = 0; i < data->island_faces_cnt; i++) {
	int ind = data->island_faces[i];
	int surface_type = (int)fstypes[ind];
	switch (surface_type) {
	    case SURFACE_PLANE:
		//planar++;
		if (hofo < SURFACE_PLANE) {
		    hofo = SURFACE_PLANE;
		}
		break;
	    case SURFACE_SPHERE:
		//spherical++;
		if (hofo < SURFACE_SPHERE) {
		    hofo = SURFACE_SPHERE;
		}
		break;
	    case SURFACE_CYLINDER:
		//cylindrical++;
		if (hofo < SURFACE_CYLINDER) {
		    hofo = SURFACE_CYLINDER;
		}
		break;
	    case SURFACE_CONE:
		//cone++;
		if (hofo < SURFACE_CONE) {
		    hofo = SURFACE_CONE;
		}
		break;
	    case SURFACE_TORUS:
		//torus++;
		if (hofo < SURFACE_TORUS) {
		    hofo = SURFACE_TORUS;
		}
		break;
	    default:
		//general++;
		hofo = SURFACE_GENERAL;
		//std::cout << "general surface(" << used_face.m_face_index << "): " << used_face.SurfaceIndexOf() << "\n";
		break;
	}
    }
    return hofo;
}


void
subbrep_bbox(struct subbrep_island_data *obj)
{
    for (int i = 0; i < obj->fol_cnt; i++) {
	ON_3dPoint min, max;
	ON_MinMaxInit(&min, &max);
	const ON_BrepFace *face = &(obj->brep->m_F[obj->fol[i]]);
	// Bounding intervals of outer loop
	for (int ti = 0; ti < face->OuterLoop()->TrimCount(); ti++) {
	    ON_BrepTrim *trim = face->OuterLoop()->Trim(ti);
	    trim->GetBoundingBox(min, max, true);
	}
	ON_Interval u(min.x, max.x);
	ON_Interval v(min.y, max.y);
	surface_GetBoundingBox(face->SurfaceOf(), u, v, *(obj->bbox), true);
    }
    std::set<int> loops;
    array_to_set(&loops, obj->island_loops, obj->island_loops_cnt);
    for (int i = 0; i < obj->fil_cnt; i++) {
	ON_3dPoint min, max;
	ON_MinMaxInit(&min, &max);
	const ON_BrepFace *face = &(obj->brep->m_F[obj->fil[i]]);
	bool have_bounds = false;
	for (int loop_offset = 0; loop_offset < face->LoopCount(); ++loop_offset) {
	    const ON_BrepLoop *loop = face->Loop(loop_offset);
	    if (loop->m_type == ON_BrepLoop::outer || !loops.count(loop->m_loop_index))
		continue;
	    for (int trim_offset = 0; trim_offset < loop->TrimCount(); ++trim_offset) {
		const ON_BrepTrim *trim = loop->Trim(trim_offset);
		have_bounds |= trim->GetBoundingBox(min, max, have_bounds);
	    }
	}
	if (!have_bounds) {
	    bu_log("Error - could not find fil loop!\n");
	    continue;
	}
	ON_Interval u(min.x, max.x);
	ON_Interval v(min.y, max.y);
	surface_GetBoundingBox(face->SurfaceOf(), u, v, *(obj->bbox), true);
    }
}


/* This routine is used when there is uncertainty about whether a particular
 * solid or combination is to be subtracted or unioned into a parent.  Sample
 * immediately inside the adjoining island faces and compare those points to
 * the oriented mating-face normal at their shared boundary. */
int
subbrep_brep_boolean(struct subbrep_island_data *data)
{
    const ON_Brep *brep = data->brep;
    int local_pos_cnt = 0;
    int local_neg_cnt = 0;
    int planar_pos_cnt = 0;
    int planar_neg_cnt = 0;
    bool all_mating_faces_planar = true;

    /* Top level breps are unions */
    if (data->fil_cnt == 0) return 1;

    std::set<int> island_loops;
    array_to_set(&island_loops, data->island_loops, data->island_loops_cnt);

    ON_3dPointArray mid_points;
    for (int i = 0; i < data->island_loops_cnt; i++) {
	const ON_BrepLoop *loop = &(brep->m_L[data->island_loops[i]]);
	for (int trim_index = 0; trim_index < loop->TrimCount(); ++trim_index) {
	    const ON_BrepTrim *trim = loop->Trim(trim_index);
	    const ON_BrepEdge *edge = trim ? trim->Edge() : NULL;
	    if (edge && edge->EdgeCurveOf())
		mid_points.Append(edge->EdgeCurveOf()->PointAt(edge->EdgeCurveOf()->Domain().Mid()));
	}
    }

    for (int i = 0; i < data->fil_cnt; i++) {
	const ON_BrepFace *face = &(brep->m_F[data->fil[i]]);
	const ON_Surface *surface = face->SurfaceOf();
	const surface_t surface_type = ((surface_t *)data->face_surface_types)[face->m_face_index];

	int cap_count = 0;
	for (int loop_offset = 0; loop_offset < face->LoopCount(); ++loop_offset) {
	    const ON_BrepLoop *loop = face->Loop(loop_offset);
	    if (!island_loops.count(loop->m_loop_index))
		continue;
	    ++cap_count;
	    if (loop->m_type != ON_BrepLoop::inner ||
		(cap_count > 1 && surface_type != SURFACE_PLANE))
		return -2;
	    classify_mating_loop(loop, island_loops, &local_pos_cnt, &local_neg_cnt);
	}
	if (!cap_count)
	    return -2;

	if (surface_type != SURFACE_PLANE) {
	    all_mating_faces_planar = false;
	    continue;
	}

	ON_Plane face_plane;
	if (!surface->IsPlanar(&face_plane, BREP_PLANAR_TOL)) {
	    all_mating_faces_planar = false;
	    continue;
	}
	if (face->m_bRev)
	    face_plane.Flip();
	for (int point_index = 0; point_index < mid_points.Count(); ++point_index) {
	    const double distance = face_plane.DistanceTo(mid_points[point_index]);
	    if (distance > BREP_PLANAR_TOL) planar_pos_cnt++;
	    if (distance < -BREP_PLANAR_TOL) planar_neg_cnt++;
	}
    }

    if (all_mating_faces_planar && planar_pos_cnt && !planar_neg_cnt) return 1;
    if (all_mating_faces_planar && planar_neg_cnt && !planar_pos_cnt) return -1;

    // Determine what we have.  If we have both pos and neg counts > 0,
    // the proposed brep needs to be broken down further.  all pos
    // counts is a union, all neg counts is a subtraction
    if (local_pos_cnt && local_neg_cnt) return -2;
    if (local_pos_cnt) return 1;
    if (local_neg_cnt) return -1;

    // If we couldn't deduce anything, return zero - caller will have to decide what to do.
    return 0;
}


ON_Brep *
subbrep_make_brep_from_loops(const ON_Brep *brep, const int *loops,
    int loop_count, const int *inner_faces, int inner_face_count,
    std::map<int, int> *copied_edges)
{
    if (!brep || !loops || loop_count <= 0)
	return NULL;

    ON_Brep *nbrep = ON_Brep::New();

    // We only want the subset of data that is part of this particular
    // subobject - to do that, we need to map elements from their indices in
    // the old Brep to their locations in the new.
    std::map<std::pair<int, int>, int> face_map;
    std::map<int, int> edge_map;
    std::map<int, int> vertex_map;
    std::map<int, int> c3_map;

    std::set<int> fil;
    array_to_set(&fil, const_cast<int *>(inner_faces), inner_face_count);
    const std::set<int> active_loops(loops, loops + loop_count);

    // Use the set of loops to collect loops, trims, vertices, edges, faces, 2D
    // and 3D curves
    for (int i = 0; i < loop_count; i++) {
	const ON_BrepLoop *loop = &(brep->m_L[loops[i]]);
	const ON_BrepFace *face = loop->Face();
	const ON_BrepLoop *outer = face->OuterLoop();
	const bool cap = outer && fil.count(face->m_face_index) &&
	    !active_loops.count(outer->m_loop_index);
	const auto face_key = std::make_pair(face->m_face_index, cap ? loop->m_loop_index : -1);
	// Face
	auto mapped_face = face_map.emplace(face_key, -1);
	if (mapped_face.second) {
	    // Get Surface of Face
	    ON_Surface *ns = face->SurfaceOf()->Duplicate();
	    int nsid = nbrep->AddSurface(ns);
	    // Get Face
	    ON_BrepFace &new_face = nbrep->NewFace(nsid);
	    mapped_face.first->second = new_face.m_face_index;
	    if (fil.find(face->m_face_index) != fil.end()) nbrep->FlipFace(new_face);
	    if (face->m_bRev) nbrep->FlipFace(new_face);
	}
	// Loop
	ON_BrepLoop &nl = nbrep->NewLoop(ON_BrepLoop::outer, nbrep->m_F[mapped_face.first->second]);
	if (loop->m_type != ON_BrepLoop::outer && loop->m_type != ON_BrepLoop::inner)
	    nl.m_type = loop->m_type;
	// Trims, etc.
	for (int ti = 0; ti < loop->m_ti.Count(); ti++) {
	    int v0i, v1i;
	    int c2i, c3i;
	    const ON_BrepTrim *trim = &(brep->m_T[loop->m_ti[ti]]);
	    const ON_BrepEdge *edge = &(brep->m_E[trim->m_ei]);
	    const ON_BrepEdge *nedge = NULL;

	    // Get the 2D curve from the trim.
	    ON_Curve *nc = trim->TrimCurveOf()->Duplicate();
	    c2i = nbrep->AddTrimCurve(nc);

	    // Edges, etc.
	    if (trim->m_ei != -1 && edge) {
		// Get the 3D curve from the edge
		if (c3_map.find(edge->EdgeCurveIndexOf()) == c3_map.end()) {
		    ON_Curve *nec = edge->EdgeCurveOf()->Duplicate();
		    c3i = nbrep->AddEdgeCurve(nec);
		    c3_map[edge->EdgeCurveIndexOf()] = c3i;
		} else {
		    c3i = c3_map[edge->EdgeCurveIndexOf()];
		}

		// Get the vertices from the edges
		if (vertex_map.find(edge->Vertex(0)->m_vertex_index) == vertex_map.end()) {
		    ON_BrepVertex& newv0 = nbrep->NewVertex(edge->Vertex(0)->Point(), edge->Vertex(0)->m_tolerance);
		    v0i = newv0.m_vertex_index;
		    vertex_map[edge->Vertex(0)->m_vertex_index] = v0i;
		} else {
		    v0i = vertex_map[edge->Vertex(0)->m_vertex_index];
		}
		if (vertex_map.find(edge->Vertex(1)->m_vertex_index) == vertex_map.end()) {
		    ON_BrepVertex& newv1 = nbrep->NewVertex(edge->Vertex(1)->Point(), edge->Vertex(1)->m_tolerance);
		    v1i = newv1.m_vertex_index;
		    vertex_map[edge->Vertex(1)->m_vertex_index] = v1i;
		} else {
		    v1i = vertex_map[edge->Vertex(1)->m_vertex_index];
		}

		// Edge
		if (edge_map.find(edge->m_edge_index) == edge_map.end()) {
		    ON_BrepEdge& new_edge = nbrep->NewEdge(nbrep->m_V[v0i], nbrep->m_V[v1i], c3i, NULL, 0);
		    edge_map[edge->m_edge_index] = new_edge.m_edge_index;
		    if (copied_edges)
			(*copied_edges)[edge->m_edge_index] =
			    new_edge.m_edge_index;
		}
		nedge = &(nbrep->m_E[edge_map[edge->m_edge_index]]);
	    }

	    // Now set up the Trim
	    if (trim->m_ei != -1 && nedge) {
		ON_BrepEdge &n_edge = nbrep->m_E[nedge->m_edge_index];
		ON_BrepTrim &nt = nbrep->NewTrim(n_edge, trim->m_bRev3d, nl, c2i);
		nt.m_tolerance[0] = trim->m_tolerance[0];
		nt.m_tolerance[1] = trim->m_tolerance[1];
		nt.m_type = trim->m_type;
		nt.m_iso = trim->m_iso;
	    } else {
		if (vertex_map.find(trim->Vertex(0)->m_vertex_index) == vertex_map.end()) {
		    ON_BrepVertex& newvs = nbrep->NewVertex(trim->Vertex(0)->Point(), trim->Vertex(0)->m_tolerance);
		    vertex_map[trim->Vertex(0)->m_vertex_index] = newvs.m_vertex_index;
		    ON_BrepTrim &nt = nbrep->NewSingularTrim(newvs, nl, trim->m_iso, c2i);
		    nt.m_type = trim->m_type;
		    nt.m_tolerance[0] = trim->m_tolerance[0];
		    nt.m_tolerance[1] = trim->m_tolerance[1];
		} else {
		    ON_BrepTrim &nt = nbrep->NewSingularTrim(nbrep->m_V[vertex_map[trim->Vertex(0)->m_vertex_index]], nl, trim->m_iso, c2i);
		    nt.m_type = trim->m_type;
		    nt.m_tolerance[0] = trim->m_tolerance[0];
		    nt.m_tolerance[1] = trim->m_tolerance[1];
		}

	    }
	}
    }

    // Make sure all the loop directions and types are correct
    for (int f = 0; f < nbrep->m_F.Count(); f++) {
	ON_BrepFace *face = &(nbrep->m_F[f]);
	if (face->m_li.Count() == 1) {
	    ON_BrepLoop& loop = nbrep->m_L[face->m_li[0]];
	    if (nbrep->LoopDirection(loop) != 1) {
		nbrep->FlipLoop(loop);
	    }
	    loop.m_type = ON_BrepLoop::outer;
	} else {
	    int i1 = 0;
	    int tmp;
	    ON_BoundingBox o_bbox, c_bbox;
	    int outer_loop_ind = face->m_li[0];
	    nbrep->m_L[outer_loop_ind].GetBoundingBox(o_bbox);
	    for (int l = 1; l < face->m_li.Count(); l++) {
		ON_BrepLoop& loop = nbrep->m_L[face->m_li[l]];
		loop.GetBoundingBox(c_bbox);

		if (c_bbox.Includes(o_bbox)) {
		    if (nbrep->m_L[outer_loop_ind].m_type == ON_BrepLoop::outer) {
			nbrep->m_L[outer_loop_ind].m_type = ON_BrepLoop::inner;
		    }
		    o_bbox = c_bbox;
		    outer_loop_ind = face->m_li[l];
		    i1 = l;
		}
	    }
	    if (nbrep->m_L[outer_loop_ind].m_type != ON_BrepLoop::outer)
		nbrep->m_L[outer_loop_ind].m_type = ON_BrepLoop::outer;
	    tmp = face->m_li[0];
	    face->m_li[0] = face->m_li[i1];
	    face->m_li[i1] = tmp;
	    for (int l = 1; l < face->m_li.Count(); l++) {
		if (nbrep->m_L[face->m_li[l]].m_type != ON_BrepLoop::inner && nbrep->m_L[face->m_li[l]].m_type != ON_BrepLoop::slit) {
		    nbrep->m_L[face->m_li[l]].m_type = ON_BrepLoop::inner;
		}
	    }
	}
    }

    nbrep->ShrinkSurfaces();
    nbrep->CullUnusedSurfaces();

    //std::cout << "new brep done: " << bu_vls_addr(data->key) << "\n";

    return nbrep;
}


int
subbrep_make_brep(struct bu_vls *UNUSED(msgs), struct subbrep_island_data *data)
{
    if (data->local_brep) return 0;
    data->local_brep = subbrep_make_brep_from_loops(data->brep,
	data->island_loops, data->island_loops_cnt, data->fil,
	data->fil_cnt);
    return data->local_brep ? 1 : 0;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8

