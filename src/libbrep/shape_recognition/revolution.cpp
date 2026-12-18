/*       S H A P E _ R E C O G N I T I O N _ R E V O L U T I O N . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License version 2.1
 * as published by the Free Software Foundation.
 */

#include <common.h>

#include <cmath>
#include <memory>
#include <set>
#include <vector>

#include <bu/malloc.h>
#include <shape_recognition/shape_recognition.h>


static bool
same_axis(const ON_Line &first, const ON_Line &second)
{
    ON_3dVector first_direction = first.Direction();
    ON_3dVector second_direction = second.Direction();
    if (!first_direction.Unitize() || !second_direction.Unitize() ||
	first_direction.IsParallelTo(second_direction, VUNITIZE_TOL) != 1)
	return false;
    const ON_3dVector offset = second.from - first.from;
    return ON_CrossProduct(offset, first_direction).Length() <=
	BREP_PLANAR_TOL;
}


static bool
curve_radial_direction(ON_3dVector *radial, const ON_NurbsCurve &curve,
    const ON_Line &axis)
{
    ON_3dVector axis_direction = axis.Direction();
    if (!radial || !axis_direction.Unitize())
	return false;
    for (int control_index = 0; control_index < curve.CVCount();
	    ++control_index) {
	ON_3dPoint control;
	if (!curve.GetCV(control_index, control) || !control.IsValid())
	    return false;
	ON_3dVector offset = control - axis.from;
	offset -= (offset * axis_direction) * axis_direction;
	if (offset.Length() <= BREP_PLANAR_TOL)
	    continue;
	*radial = offset;
	return radial->Unitize();
    }
    return false;
}


static bool
cap_plane_matches(const ON_Plane &plane, const ON_Line &axis,
    const ON_3dVector &radial)
{
    ON_3dVector axis_direction = axis.Direction();
    if (!axis_direction.Unitize() ||
	fabs(plane.DistanceTo(axis.from)) > BREP_PLANAR_TOL ||
	fabs(plane.DistanceTo(axis.to)) > BREP_PLANAR_TOL)
	return false;
    ON_3dVector expected_normal = ON_CrossProduct(axis_direction, radial);
    return expected_normal.Unitize() &&
	plane.Normal().IsParallelTo(expected_normal, VUNITIZE_TOL) != 0;
}


static bool
curve_in_profile_plane(const ON_NurbsCurve &curve, const ON_Line &axis,
    const ON_3dVector &radial)
{
    ON_3dVector axis_direction = axis.Direction();
    if (!axis_direction.Unitize())
	return false;
    ON_3dVector plane_normal = ON_CrossProduct(axis_direction, radial);
    if (!plane_normal.Unitize())
	return false;
    for (int control_index = 0; control_index < curve.CVCount();
	    ++control_index) {
	ON_3dPoint control;
	if (!curve.GetCV(control_index, control) || !control.IsValid() ||
	    fabs((control - axis.from) * plane_normal) > BREP_PLANAR_TOL)
	    return false;
    }
    return true;
}


static bool
order_closed_profiles(std::vector<ON_NurbsCurve *> *profiles)
{
    if (!profiles || profiles->empty())
	return false;
    std::vector<bool> used(profiles->size(), false);
    std::vector<ON_NurbsCurve *> ordered;
    ordered.reserve(profiles->size());
    while (ordered.size() < profiles->size()) {
	size_t first = 0;
	while (first < profiles->size() && used[first])
	    ++first;
	if (first == profiles->size())
	    break;
	used[first] = true;
	ordered.push_back((*profiles)[first]);
	const ON_3dPoint component_start = (*profiles)[first]->PointAtStart();
	ON_3dPoint component_end = (*profiles)[first]->PointAtEnd();
	while (component_end.DistanceTo(component_start) > BREP_PLANAR_TOL) {
	    bool found = false;
	    for (size_t candidate = 0; candidate < profiles->size();
		    ++candidate) {
		if (used[candidate])
		    continue;
		ON_NurbsCurve *curve = (*profiles)[candidate];
		if (component_end.DistanceTo(curve->PointAtStart()) <=
			BREP_PLANAR_TOL) {
		    used[candidate] = true;
		    ordered.push_back(curve);
		    component_end = curve->PointAtEnd();
		    found = true;
		    break;
		}
		if (component_end.DistanceTo(curve->PointAtEnd()) <=
			BREP_PLANAR_TOL && curve->Reverse()) {
		    used[candidate] = true;
		    ordered.push_back(curve);
		    component_end = curve->PointAtEnd();
		    found = true;
		    break;
		}
	    }
	    if (!found)
		return false;
	}
    }
    profiles->swap(ordered);
    return true;
}


static bool
prepare_profile(ON_NurbsCurve **profile, const ON_RevSurface &revolution,
    const ON_Line &axis, const ON_3dVector &axis_direction)
{
    *profile = new ON_NurbsCurve();
    if (!revolution.m_curve->GetNurbForm(**profile) ||
	!(*profile)->IsValid()) {
	delete *profile;
	*profile = NULL;
	return false;
    }
    if (fabs(revolution.m_angle[0]) <= ON_ZERO_TOLERANCE)
	return true;
    ON_Xform rotation;
    rotation.Rotation(revolution.m_angle[0], axis_direction, axis.from);
    if ((*profile)->Transform(rotation))
	return true;
    delete *profile;
    *profile = NULL;
    return false;
}


static bool
infer_nurbs_revolution(ON_Line *axis, double *sweep,
    ON_NurbsCurve **profile, const ON_Surface &surface, int angular_direction)
{
    const int profile_direction = 1 - angular_direction;
    const int span_count = surface.SpanCount(profile_direction);
    if (span_count < 1)
	return false;
    std::vector<double> spans((size_t)span_count + 1);
    if (!surface.GetSpanVector(profile_direction, spans.data()))
	return false;

    ON_3dPoint axis_origin;
    ON_3dVector axis_direction;
    ON_3dVector start_radial;
    double expected_sweep = 0.0;
    bool have_arc = false;
    for (int span_index = 0; span_index < span_count; ++span_index) {
	const double parameters[2] = {
	    spans[(size_t)span_index],
	    0.5 * (spans[(size_t)span_index] +
		spans[(size_t)span_index + 1])
	};
	for (double parameter : parameters) {
	    std::unique_ptr<ON_Curve> isocurve(
		surface.IsoCurve(angular_direction, parameter));
	    ON_Arc arc;
	    if (!isocurve || !isocurve->IsArc(NULL, &arc,
		    ON_ZERO_TOLERANCE))
		return false;
	    if (arc.radius <= BREP_PLANAR_TOL)
		continue;
	    ON_3dVector normal = arc.Plane().Normal();
	    ON_3dVector radial = arc.StartPoint() - arc.Center();
	    if (!normal.Unitize() || !radial.Unitize())
		return false;
	    if (!have_arc) {
		axis_origin = arc.Center();
		axis_direction = normal;
		start_radial = radial;
		expected_sweep = arc.AngleRadians();
		have_arc = true;
		continue;
	    }
	    if (normal.IsParallelTo(axis_direction, VUNITIZE_TOL) == 0 ||
		fabs(arc.AngleRadians() - expected_sweep) >
		    64.0 * ON_EPSILON * ON_PI ||
		radial.IsParallelTo(start_radial, VUNITIZE_TOL) == 0 ||
		ON_CrossProduct(arc.Center() - axis_origin,
		    axis_direction).Length() > BREP_PLANAR_TOL)
		return false;
	}
    }
    if (!have_arc || expected_sweep <= ON_ZERO_TOLERANCE ||
	expected_sweep > 2.0 * ON_PI + 64.0 * ON_EPSILON * ON_PI)
	return false;

    std::unique_ptr<ON_Curve> profile_curve(surface.IsoCurve(
	profile_direction, surface.Domain(angular_direction)[0]));
    ON_NurbsCurve *nurbs = new ON_NurbsCurve();
    if (!profile_curve || !profile_curve->GetNurbForm(*nurbs) ||
	!nurbs->IsValid()) {
	delete nurbs;
	return false;
    }
    *axis = ON_Line(axis_origin, axis_origin + axis_direction);
    *sweep = expected_sweep;
    *profile = nurbs;
    return true;
}


bool
exact_revolution_surface(ON_Line *axis, double *sweep,
    ON_NurbsCurve **profile, const ON_Surface *surface)
{
    if (!axis || !sweep || !profile || !surface)
	return false;
    *profile = NULL;
    const ON_RevSurface *revolution = ON_RevSurface::Cast(surface);
    if (revolution && revolution->m_curve) {
	ON_3dVector direction = revolution->m_axis.Direction();
	if (!direction.Unitize() ||
	    !prepare_profile(profile, *revolution, revolution->m_axis,
		direction))
	    return false;
	*axis = revolution->m_axis;
	*sweep = revolution->m_angle.Length();
	return true;
    }
    return infer_nurbs_revolution(axis, sweep, profile, *surface, 0) ||
	infer_nurbs_revolution(axis, sweep, profile, *surface, 1);
}


int
island_revolution(struct subbrep_island_data *island, int boolean_sign)
{
    if (!island || !island->brep || !island->face_surface_types ||
	!island->obj_cnt || island->island_faces_cnt <= 0)
	return 0;

    const ON_Brep &brep = *island->brep;
    std::vector<ON_NurbsCurve *> profiles;
    std::vector<ON_Plane> cap_planes;
    std::set<int> source_loops;
    ON_Line axis;
    ON_3dVector axis_direction;
    ON_3dVector radial;
    double revolution_sweep = 0.0;
    bool have_revolution = false;

    for (int face_offset = 0; face_offset < island->island_faces_cnt;
	    ++face_offset) {
	const int face_index = island->island_faces[face_offset];
	const ON_BrepFace &face = brep.m_F[face_index];
	const ON_Surface *surface = face.SurfaceOf();
	ON_Plane plane;
	if (surface && surface->IsPlanar(&plane, BREP_PLANAR_TOL)) {
	    cap_planes.push_back(plane);
	    continue;
	}
	ON_Line face_axis;
	double face_sweep = 0.0;
	ON_NurbsCurve *profile = NULL;
	if (((surface_t *)island->face_surface_types)[face_index] !=
		SURFACE_GENERAL ||
	    !exact_revolution_surface(&face_axis, &face_sweep, &profile,
		surface)) {
	    delete profile;
	    goto fail;
	}
	if (!have_revolution) {
	    axis = face_axis;
	    revolution_sweep = face_sweep;
	    axis_direction = axis.Direction();
	    if (!axis.IsValid() || !axis_direction.Unitize()) {
		delete profile;
		goto fail;
	    }
	    have_revolution = true;
	} else if (!same_axis(axis, face_axis) ||
	    fabs(revolution_sweep - face_sweep) >
		64.0 * ON_EPSILON * ON_PI) {
	    delete profile;
	    goto fail;
	}
	profiles.push_back(profile);
	for (int loop_offset = 0; loop_offset < face.LoopCount();
		++loop_offset)
	    source_loops.insert(face.Loop(loop_offset)->m_loop_index);
    }

    if (!have_revolution || !order_closed_profiles(&profiles) ||
	!curve_radial_direction(&radial, *profiles[0], axis))
	goto fail;
    for (const ON_NurbsCurve *profile : profiles)
	if (!curve_in_profile_plane(*profile, axis, radial))
	    goto fail;

    const double sweep = revolution_sweep;
    const bool full_sweep = fabs(sweep - 2.0 * ON_PI) <=
	64.0 * ON_EPSILON * ON_PI;
    if (full_sweep) {
	if (!cap_planes.empty())
	    goto fail;
    } else {
	const bool have_start = cap_planes.size() == 2 &&
	    (cap_plane_matches(cap_planes[0], axis, radial) ||
	     cap_plane_matches(cap_planes[1], axis, radial));
	if (!have_start)
	    goto fail;
	ON_Xform rotation;
	rotation.Rotation(sweep, axis_direction, axis.from);
	ON_3dVector end_radial = radial;
	end_radial.Transform(rotation);
	if (!cap_plane_matches(cap_planes[0], axis, end_radial) &&
	    !cap_plane_matches(cap_planes[1], axis, end_radial))
	    goto fail;
    }

    for (int loop_offset = 0; loop_offset < island->island_loops_cnt;
	    ++loop_offset)
	source_loops.insert(island->island_loops[loop_offset]);
    struct csg_object_params *params = island->nucleus->params;
    params->csg_id = (*(island->obj_cnt))++;
    params->csg_type = REVOLUTION;
    params->bool_op = boolean_sign == -1 ? '-' : 'u';
    params->negative = params->bool_op == '-' ? -1 : 1;
    BN_VMOVE(params->origin, axis.from);
    BN_VMOVE(params->hv, axis_direction);
    BN_VMOVE(params->u_vec, radial);
    params->angle = sweep;
    params->profile_curve_cnt = profiles.size();
    params->profile_curves = (ON_NurbsCurve **)bu_calloc(profiles.size(),
	sizeof(ON_NurbsCurve *), "revolution profile curves");
    for (size_t profile_index = 0; profile_index < profiles.size();
	    ++profile_index)
	params->profile_curves[profile_index] = profiles[profile_index];
    island->nucleus->shoal_type = REVOLUTION;
    island->nucleus->shoal_id = params->csg_id;
    set_to_array(&island->nucleus->shoal_loops,
	&island->nucleus->shoal_loops_cnt, &source_loops);
    island->island_type = REVOLUTION;
    return 1;

fail:
    for (ON_NurbsCurve *profile : profiles)
	delete profile;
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
