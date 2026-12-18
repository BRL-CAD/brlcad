/*                       T O R U S . C P P
 * BRL-CAD
 *
 * Copyright (c) 2020-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify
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

#include <limits>

#include "shape_recognition.h"

static int
torus_cylinder_orientation(const struct subbrep_shoal_data *data, const ON_BrepFace *face, const ON_Torus &torus)
{
    const double inner_radius = torus.major_radius - torus.minor_radius;
    const double outer_radius = torus.major_radius + torus.minor_radius;

    for (int loop_index = 0; loop_index < data->shoal_loops_cnt; ++loop_index) {
	const ON_BrepLoop *loop = &(data->i->brep->m_L[data->shoal_loops[loop_index]]);
	for (int trim_index = 0; trim_index < loop->TrimCount(); ++trim_index) {
	    const ON_BrepEdge *edge = loop->Trim(trim_index)->Edge();
	    if (!edge)
		continue;
	    for (int edge_trim_index = 0; edge_trim_index < edge->TrimCount(); ++edge_trim_index) {
		const ON_BrepTrim *adjacent_trim = edge->Trim(edge_trim_index);
		const ON_BrepFace *adjacent_face = adjacent_trim ? adjacent_trim->Face() : NULL;
		if (!adjacent_face || adjacent_face == face)
		    continue;
		ON_Cylinder cylinder;
		if (!adjacent_face->SurfaceOf()->IsCylinder(&cylinder, BREP_CYLINDRICAL_TOL))
		    continue;
		if (fabs(cylinder.circle.radius - inner_radius) <= BREP_CYLINDRICAL_TOL)
		    return -1;
		if (fabs(cylinder.circle.radius - outer_radius) <= BREP_CYLINDRICAL_TOL)
		    return 1;
	    }
	}
    }

    return 0;
}

static int
torus_planar_join(const struct subbrep_shoal_data *data, const ON_BrepFace *face, const ON_Torus &torus, double *height, double *radius)
{
    for (int loop_index = 0; loop_index < data->shoal_loops_cnt; ++loop_index) {
	const ON_BrepLoop *loop = &(data->i->brep->m_L[data->shoal_loops[loop_index]]);
	for (int trim_index = 0; trim_index < loop->TrimCount(); ++trim_index) {
	    const ON_BrepEdge *edge = loop->Trim(trim_index)->Edge();
	    if (!edge)
		continue;
	    for (int edge_trim_index = 0; edge_trim_index < edge->TrimCount(); ++edge_trim_index) {
		const ON_BrepTrim *adjacent_trim = edge->Trim(edge_trim_index);
		const ON_BrepFace *adjacent_face = adjacent_trim ? adjacent_trim->Face() : NULL;
		if (!adjacent_face || adjacent_face == face || !adjacent_face->SurfaceOf()->IsPlanar(NULL, BREP_PLANAR_TOL))
		    continue;
		const ON_3dPoint point = edge->PointAt(edge->Domain().Mid());
		ON_3dVector radial = point - torus.Center();
		*height = radial * torus.plane.Normal();
		radial -= *height * torus.plane.Normal();
		*radius = radial.Length();
		return 1;
	    }
	}
    }

    return 0;
}

static int
torus_normal_orientation(const ON_BrepFace *face, const ON_Torus &torus)
{
    const ON_Surface *surface = face->SurfaceOf();
    const double u = surface->Domain(0).Mid();
    const double v = surface->Domain(1).Mid();
    ON_3dPoint point;
    ON_3dVector normal;
    if (!surface->EvNormal(u, v, point, normal))
	return 0;

    ON_3dVector radial = point - torus.Center();
    radial -= (radial * torus.plane.Normal()) * torus.plane.Normal();
    if (!radial.Unitize())
	return 0;
    const ON_3dPoint tube_center = torus.Center() + torus.major_radius * radial;
    const double orientation = (point - tube_center) * normal;
    if (NEAR_ZERO(orientation, VUNITIZE_TOL))
	return 0;

    int sign = (orientation < 0.0) ? -1 : 1;
    if (face->m_bRev)
	sign = -sign;
    return sign;
}

int
tor_implicit_params(struct subbrep_shoal_data *data, int face_index)
{
    const ON_BrepFace *face = &(data->i->brep->m_F[face_index]);
    ON_Torus torus;
    if (!face->SurfaceOf()->IsTorus(&torus, BREP_TOROIDAL_TOL))
	return -1;

    int orientation = torus_cylinder_orientation(data, face, torus);
    if (!orientation)
	orientation = torus_normal_orientation(face, torus);
    if (!orientation)
	return -1;

    data->params->csg_type = TORUS;
    data->params->negative = orientation;
    data->params->bool_op = (orientation == -1) ? '-' : 'u';
    BN_VMOVE(data->params->origin, torus.Center());
    BN_VMOVE(data->params->hv, torus.plane.Normal());
    data->params->radius = torus.major_radius;
    data->params->r2 = torus.minor_radius;

    const int sample_intervals = 16;
    double minimum_height = std::numeric_limits<double>::max();
    double maximum_height = std::numeric_limits<double>::lowest();
    for (int loop_index = 0; loop_index < data->shoal_loops_cnt; ++loop_index) {
	const ON_BrepLoop *loop = &(data->i->brep->m_L[data->shoal_loops[loop_index]]);
	const ON_BrepFace *sample_face = loop->Face();
	double minimum_u = std::numeric_limits<double>::max();
	double maximum_u = std::numeric_limits<double>::lowest();
	double minimum_v = std::numeric_limits<double>::max();
	double maximum_v = std::numeric_limits<double>::lowest();
	for (int trim_index = 0; trim_index < loop->TrimCount(); ++trim_index) {
	    const ON_BrepTrim *trim = loop->Trim(trim_index);
	    const ON_3dPoint trim_points[] = {
		trim->PointAtStart(),
		trim->PointAt(trim->Domain().Mid()),
		trim->PointAtEnd()
	    };
	    for (const ON_3dPoint &trim_point : trim_points) {
		minimum_u = std::min(minimum_u, trim_point.x);
		maximum_u = std::max(maximum_u, trim_point.x);
		minimum_v = std::min(minimum_v, trim_point.y);
		maximum_v = std::max(maximum_v, trim_point.y);
	    }
	}
	for (int u_index = 0; u_index <= sample_intervals; ++u_index) {
	    const double u = minimum_u + (maximum_u - minimum_u) * u_index / sample_intervals;
	    for (int v_index = 0; v_index <= sample_intervals; ++v_index) {
		const double v = minimum_v + (maximum_v - minimum_v) * v_index / sample_intervals;
		const double height = (sample_face->PointAt(u, v) - torus.Center()) * torus.plane.Normal();
		minimum_height = std::min(minimum_height, height);
		maximum_height = std::max(maximum_height, height);
	    }
        }
    }

    if (maximum_height - minimum_height > BREP_TOROIDAL_TOL &&
	(minimum_height > -torus.minor_radius + BREP_TOROIDAL_TOL ||
	 maximum_height < torus.minor_radius - BREP_TOROIDAL_TOL)) {
	const ON_3dPoint clip_origin = torus.Center() + minimum_height * torus.plane.Normal();
	const ON_3dVector clip_height = (maximum_height - minimum_height) * torus.plane.Normal();
	double join_height = 0.0;
	double join_radius = 0.0;
	const int has_planar_join = torus_planar_join(data, face, torus, &join_height, &join_radius);
	if (orientation == -1) {
	    const double backing_minimum = (has_planar_join &&
		join_height > minimum_height + BREP_PLANAR_TOL &&
		join_height < maximum_height - BREP_PLANAR_TOL) ? join_height : minimum_height;
	    struct csg_object_params *torus_child;
	    BU_GET(torus_child, struct csg_object_params);
	    csg_object_params_init(torus_child, data);
	    torus_child->csg_id = (*(data->i->obj_cnt))++;
	    torus_child->csg_type = TORUS;
	    torus_child->bool_op = 'u';
	    BN_VMOVE(torus_child->origin, torus.Center());
	    BN_VMOVE(torus_child->hv, torus.plane.Normal());
	    torus_child->radius = torus.major_radius;
	    torus_child->r2 = torus.minor_radius;
	    bu_ptbl_ins(data->shoal_children, (long *)torus_child);

	    data->params->csg_type = CYLINDER;
	    VJOIN1(data->params->origin, torus.Center(), backing_minimum, torus.plane.Normal());
	    VSCALE(data->params->hv, torus.plane.Normal(), maximum_height - backing_minimum);
	    data->params->radius = torus.major_radius + torus.minor_radius;
	    data->params->r2 = 0.0;
	} else {
	    struct csg_object_params *clip;
	    BU_GET(clip, struct csg_object_params);
	    csg_object_params_init(clip, data);
	    clip->csg_id = (*(data->i->obj_cnt))++;
	    clip->csg_type = CYLINDER;
	    clip->bool_op = '+';
	    BN_VMOVE(clip->origin, clip_origin);
	    BN_VMOVE(clip->hv, clip_height);
	    clip->radius = torus.major_radius + torus.minor_radius;
	    bu_ptbl_ins(data->shoal_children, (long *)clip);

	    if (has_planar_join &&
		join_height > minimum_height + BREP_PLANAR_TOL &&
		join_height < maximum_height - BREP_PLANAR_TOL) {
		struct csg_object_params *middle;
		BU_GET(middle, struct csg_object_params);
		csg_object_params_init(middle, data);
		middle->csg_id = (*(data->i->obj_cnt))++;
		middle->csg_type = CYLINDER;
		middle->bool_op = 'u';
		BN_VMOVE(middle->origin, clip_origin);
		VSCALE(middle->hv, torus.plane.Normal(), join_height - minimum_height);
		middle->radius = join_radius;
		bu_ptbl_ins(data->shoal_children, (long *)middle);
	    }
	}
    }

    return 0;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
