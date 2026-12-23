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

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <set>
#include <vector>

#include <bn/tol.h>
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
order_closed_profiles(std::vector<ON_NurbsCurve *> *profiles, double tolerance)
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
	while (component_end.DistanceTo(component_start) > tolerance) {
	    bool found = false;
	    for (size_t candidate = 0; candidate < profiles->size();
		    ++candidate) {
		if (used[candidate])
		    continue;
		ON_NurbsCurve *curve = (*profiles)[candidate];
		if (component_end.DistanceTo(curve->PointAtStart()) <=
			tolerance) {
		    used[candidate] = true;
		    ordered.push_back(curve);
		    component_end = curve->PointAtEnd();
		    found = true;
		    break;
		}
		if (component_end.DistanceTo(curve->PointAtEnd()) <=
			tolerance && curve->Reverse()) {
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


static void
set_revolution_recipe(struct subbrep_island_data *island,
    const ON_Line &axis, const ON_3dVector &radial, double sweep,
    int boolean_sign, const std::vector<ON_NurbsCurve *> &profiles)
{
    std::set<int> source_loops;
    for (int loop_offset = 0; loop_offset < island->island_loops_cnt;
	    ++loop_offset)
	source_loops.insert(island->island_loops[loop_offset]);
    struct csg_object_params *params = island->nucleus->params;
    params->csg_id = (*(island->obj_cnt))++;
    params->csg_type = REVOLUTION;
    params->bool_op = boolean_sign == -1 ? '-' : 'u';
    params->negative = params->bool_op == '-' ? -1 : 1;
    const ON_3dVector direction = axis.Direction().UnitVector();
    BN_VMOVE(params->origin, axis.from);
    BN_VMOVE(params->hv, direction);
    BN_VMOVE(params->u_vec, radial);
    params->angle = sweep;
    params->profile_curve_cnt = profiles.size();
    params->profile_curves = (ON_NurbsCurve **)bu_calloc(profiles.size(),
	sizeof(ON_NurbsCurve *), "revolution profile curves");
    std::copy(profiles.begin(), profiles.end(), params->profile_curves);
    island->nucleus->shoal_type = REVOLUTION;
    island->nucleus->shoal_id = params->csg_id;
    set_to_array(&island->nucleus->shoal_loops,
	&island->nucleus->shoal_loops_cnt, &source_loops);
    island->island_type = REVOLUTION;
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
    }

    if (!have_revolution || !order_closed_profiles(&profiles, BREP_PLANAR_TOL) ||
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

    set_revolution_recipe(island, axis, radial, sweep, boolean_sign, profiles);
    return 1;

fail:
    for (ON_NurbsCurve *profile : profiles)
	delete profile;
    return 0;
}


namespace {

constexpr double rounded_draft_tol = 1.0e-6;

enum rounded_draft_sample { CAP_POINT, FILLET_MID, WALL_TANGENCY, BACK_POINT, SAMPLE_COUNT };
using rounded_draft_section = std::array<ON_3dPoint, SAMPLE_COUNT>;

struct rounded_draft_span {
    ON_Arc corner;
    bool curved = false;
    ON_3dPoint start;
    ON_3dPoint end;
    ON_3dPoint origin;
    ON_3dVector radial;
    double sweep = 0.0;
};

struct rounded_draft_side {
    const ON_BrepLoop *loop = nullptr;
    const ON_BrepTrim *far_trim = nullptr;
    const ON_BrepEdge *seams[2] = {};
    int far_vertices[2] = {};
};

static const ON_BrepTrim *
rounded_draft_mate(const ON_BrepTrim &trim, const std::set<int> &loops)
{
    const ON_BrepEdge *edge = trim.Edge();
    if (!edge || edge->TrimCount() != 2)
	return nullptr;
    const ON_BrepTrim *mate = edge->Trim(edge->m_ti[0] == trim.m_trim_index ? 1 : 0);
    return mate && mate->m_li != trim.m_li && loops.count(mate->m_li) ? mate : nullptr;
}

static bool
rounded_draft_opposite(rounded_draft_side &side, const ON_BrepTrim &entry,
    const int near_vertices[2])
{
    side.loop = entry.Loop();
    if (!side.loop || side.loop->m_type != ON_BrepLoop::outer ||
	!side.loop->Face() || side.loop->Face()->LoopCount() != 1 ||
	side.loop->TrimCount() != 4)
	return false;
    for (int index = 0; index < side.loop->TrimCount(); ++index) {
	const ON_BrepTrim &trim = *side.loop->Trim(index);
	if (&trim == &entry)
	    continue;
	const ON_BrepEdge *edge = trim.Edge();
	if (!edge || edge->m_vi[0] == edge->m_vi[1])
	    return false;
	bool seam = false;
	for (int endpoint = 0; endpoint < 2; ++endpoint) {
	    for (int vertex = 0; vertex < 2; ++vertex) {
		if (edge->m_vi[vertex] != near_vertices[endpoint])
		    continue;
		if (seam || side.seams[endpoint])
		    return false;
		seam = true;
		side.seams[endpoint] = edge;
		side.far_vertices[endpoint] = edge->m_vi[1 - vertex];
	    }
	}
	if (!seam) {
	    if (side.far_trim)
		return false;
	    side.far_trim = &trim;
	}
    }
    if (!side.far_trim || !side.seams[0] || !side.seams[1])
	return false;
    const ON_BrepEdge &opposite = *side.far_trim->Edge();
    return (opposite.m_vi[0] == side.far_vertices[0] && opposite.m_vi[1] == side.far_vertices[1]) ||
	(opposite.m_vi[1] == side.far_vertices[0] && opposite.m_vi[0] == side.far_vertices[1]);
}

static bool
rounded_draft_ring_edge(const ON_BrepEdge &edge, const rounded_draft_span &span,
    const ON_3dPoint &center, const ON_3dVector &axis, double radius)
{
    if (!span.curved)
	return edge.IsLinear(rounded_draft_tol);
    ON_Arc arc;
    return edge.IsArc(nullptr, &arc, rounded_draft_tol) &&
	arc.plane.Normal().IsParallelTo(axis, rounded_draft_tol) &&
	arc.Center().DistanceTo(center) <= rounded_draft_tol &&
	NEAR_EQUAL(arc.Radius(), radius, rounded_draft_tol) &&
	NEAR_EQUAL(arc.AngleRadians(), span.sweep, rounded_draft_tol);
}

static bool
rounded_draft_profile(rounded_draft_section &profile, double &height,
    const ON_Brep &brep, const ON_BrepLoop &cap, const std::set<int> &loops,
    std::vector<rounded_draft_span> &spans, ON_3dVector &axis)
{
    const ON_Surface *surface = cap.Face()->SurfaceOf();
    ON_Plane cap_plane;
    if (cap.TrimCount() < 6 || cap.TrimCount() % 2 ||
	loops.size() != 2 + 2 * static_cast<size_t>(cap.TrimCount()) ||
	(cap.m_type != ON_BrepLoop::outer && cap.m_type != ON_BrepLoop::inner) ||
	!surface || !surface->IsPlanar(&cap_plane, rounded_draft_tol))
	return false;

    struct span_path {
	rounded_draft_side blend;
	rounded_draft_side wall;
	int cap_vertices[2];
    };
    std::vector<span_path> paths;
    std::set<int> used = {cap.m_loop_index};
    const ON_BrepLoop *opposite_cap = nullptr;
    for (int index = 0; index < cap.TrimCount(); ++index) {
	const ON_BrepTrim &trim = *cap.Trim(index);
	const ON_BrepTrim *blend = rounded_draft_mate(trim, loops);
	if (!blend)
	    return false;
	span_path path;
	const ON_BrepEdge &edge = *trim.Edge();
	path.cap_vertices[0] = edge.m_vi[trim.m_bRev3d ? 1 : 0];
	path.cap_vertices[1] = edge.m_vi[trim.m_bRev3d ? 0 : 1];
	if (!rounded_draft_opposite(path.blend, *blend, path.cap_vertices))
	    return false;
	const ON_BrepTrim *wall = rounded_draft_mate(*path.blend.far_trim, loops);
	if (!wall || !rounded_draft_opposite(path.wall, *wall, path.blend.far_vertices))
	    return false;
	const ON_BrepTrim *back = rounded_draft_mate(*path.wall.far_trim, loops);
	if (!back || (opposite_cap && back->Loop() != opposite_cap) ||
	    !used.insert(blend->m_li).second || !used.insert(wall->m_li).second)
	    return false;
	opposite_cap = back->Loop();
	rounded_draft_span span;
	span.start = brep.m_V[path.cap_vertices[0]].Point();
	span.end = brep.m_V[path.cap_vertices[1]].Point();
	span.curved = edge.IsArc(nullptr, &span.corner, rounded_draft_tol);
	if ((!span.curved && !edge.IsLinear(rounded_draft_tol)) ||
	    span.start.DistanceTo(span.end) <= rounded_draft_tol)
	    return false;
	spans.push_back(span);
	paths.push_back(path);
    }
    ON_Plane back_plane;
    const ON_Surface *back_surface = opposite_cap->Face()->SurfaceOf();
    if (!used.insert(opposite_cap->m_loop_index).second || used != loops ||
	opposite_cap->TrimCount() != cap.TrimCount() || !back_surface ||
	!back_surface->IsPlanar(&back_plane, rounded_draft_tol) ||
	!back_plane.Normal().IsParallelTo(cap_plane.Normal(), rounded_draft_tol))
	return false;

    axis = cap_plane.Normal();
    height = (back_plane.Origin() - cap_plane.Origin()) * axis;
    if (height < 0.0) {
	height = -height;
	axis = -axis;
    }
    if (height <= rounded_draft_tol)
	return false;

    const size_t first_corner = spans.front().curved ? 0 : 1;
    if (!spans[first_corner].curved)
	return false;
    const rounded_draft_span &corner = spans[first_corner];
    const double winding = ON_CrossProduct(corner.start - corner.corner.Center(),
	corner.end - corner.corner.Center()) * axis > 0.0 ? 1.0 : -1.0;

    double full_turn = 0.0;
    for (size_t index = 0; index < spans.size(); ++index) {
	rounded_draft_span &span = spans[index];
	const size_t prior_index = (index + spans.size() - 1) % spans.size();
	const size_t next_index = (index + 1) % spans.size();
	const rounded_draft_span &prior = spans[prior_index];
	const rounded_draft_span &next = spans[next_index];
	const span_path &path = paths[index];
	if (span.curved == next.curved ||
	    span.end.DistanceTo(next.start) > rounded_draft_tol ||
	    path.blend.seams[1] != paths[next_index].blend.seams[0] ||
	    path.wall.seams[1] != paths[next_index].wall.seams[0])
	    return false;
	ON_3dPoint origins[2];
	ON_3dVector radials[2];
	if (span.curved) {
	    span.sweep = span.corner.AngleRadians();
	    span.origin = span.corner.Center();
	    origins[0] = origins[1] = span.origin;
	    radials[0] = (span.start - span.origin).UnitVector();
	    radials[1] = (span.end - span.origin).UnitVector();
	    span.radial = radials[winding > 0.0 ? 0 : 1];
	    if (!span.corner.plane.Normal().IsParallelTo(axis, rounded_draft_tol) ||
		span.sweep <= rounded_draft_tol || span.sweep >= ON_PI - rounded_draft_tol ||
		winding * (ON_CrossProduct(radials[0], radials[1]) * axis) <= rounded_draft_tol)
		return false;
	    full_turn += span.sweep;
	} else {
	    span.radial = winding * ON_CrossProduct((span.end - span.start).UnitVector(), axis);
	    origins[0] = prior.corner.Center();
	    origins[1] = next.corner.Center();
	    span.origin = origins[0];
	    radials[0] = radials[1] = span.radial;
	    if ((origins[1] - origins[0] - (span.end - span.start)).Length() > rounded_draft_tol)
		return false;
	    for (const rounded_draft_span &other : spans) {
		if (other.curved && (other.corner.Center() - span.origin) * span.radial > rounded_draft_tol)
		    return false;
	    }
	}

	const ON_Surface *blend = path.blend.loop->Face()->SurfaceOf();
	const ON_Surface *wall = path.wall.loop->Face()->SurfaceOf();
	ON_Torus torus;
	ON_Cylinder cylinder;
	ON_Cone cone;
	if (!blend || !wall || (span.curved ?
	    (!blend->IsTorus(&torus, rounded_draft_tol) || !wall->IsCone(&cone, rounded_draft_tol)) :
	    (!blend->IsCylinder(&cylinder, rounded_draft_tol) || !wall->IsPlanar(nullptr, rounded_draft_tol))))
	    return false;

	for (int endpoint = 0; endpoint < 2; ++endpoint) {
	    const ON_3dPoint &origin = origins[endpoint];
	    const ON_3dVector &radial = radials[endpoint];
	    const ON_3dVector tangent = ON_CrossProduct(radial, axis);
	    ON_Arc seam;
	    if (!path.blend.seams[endpoint]->IsArc(nullptr, &seam, rounded_draft_tol) ||
		!seam.plane.Normal().IsParallelTo(tangent, rounded_draft_tol) ||
		!path.wall.seams[endpoint]->IsLinear(rounded_draft_tol) ||
		seam.AngleRadians() >= ON_PI)
		return false;
	    const rounded_draft_section samples = {brep.m_V[path.cap_vertices[endpoint]].Point(),
		seam.PointAt(seam.AngleRadians() / 2.0),
		brep.m_V[path.blend.far_vertices[endpoint]].Point(),
		brep.m_V[path.wall.far_vertices[endpoint]].Point()};
	    rounded_draft_section section;
	    for (size_t point = 0; point < samples.size(); ++point) {
		const ON_3dVector offset = samples[point] - origin;
		if (fabs(offset * tangent) > rounded_draft_tol || offset * radial <= rounded_draft_tol)
		    return false;
		section[point] = ON_3dPoint(offset * radial, offset * axis, 0.0);
	    }
	    if (!NEAR_ZERO(section.front().y, rounded_draft_tol) ||
		!NEAR_EQUAL(section.back().y, height, rounded_draft_tol))
		return false;
	    if (index == 0 && endpoint == 0)
		profile = section;
	    else {
		for (size_t point = 0; point < section.size(); ++point) {
		    if (section[point].DistanceTo(profile[point]) > rounded_draft_tol)
			return false;
		}
	    }
	    const ON_3dPoint center = seam.Center();
	    if (span.curved) {
		const ON_3dPoint axis_point = origin + ((center - origin) * axis) * axis;
		if (!torus.plane.Normal().IsParallelTo(axis, rounded_draft_tol) ||
		    !cone.Axis().IsParallelTo(axis, rounded_draft_tol) ||
		    torus.Center().DistanceTo(axis_point) > rounded_draft_tol ||
		    ON_CrossProduct(cone.ApexPoint() - origin, axis).Length() > rounded_draft_tol ||
		    !NEAR_EQUAL(torus.major_radius, (center - origin) * radial, rounded_draft_tol) ||
		    !NEAR_EQUAL(torus.minor_radius, seam.Radius(), rounded_draft_tol))
		    return false;
	    } else if (!cylinder.circle.plane.Normal().IsParallelTo(tangent, rounded_draft_tol) ||
		ON_CrossProduct(cylinder.circle.Center() - center, tangent).Length() > rounded_draft_tol ||
		!NEAR_EQUAL(cylinder.circle.Radius(), seam.Radius(), rounded_draft_tol)) {
		return false;
	    }
	}
	if (!rounded_draft_ring_edge(*path.blend.far_trim->Edge(), span,
		span.origin + profile[WALL_TANGENCY].y * axis, axis, profile[WALL_TANGENCY].x) ||
	    !rounded_draft_ring_edge(*path.wall.far_trim->Edge(), span,
		span.origin + height * axis, axis, profile.back().x))
	    return false;
    }
    return NEAR_EQUAL(full_turn, M_2PI, rounded_draft_tol) &&
	profile[FILLET_MID].y > rounded_draft_tol &&
	profile[WALL_TANGENCY].y > profile[FILLET_MID].y &&
	profile[WALL_TANGENCY].y < height - rounded_draft_tol;
}

static void
rounded_draft_piece(struct subbrep_shoal_data &shoal, const ON_3dPoint &origin,
    const ON_3dVector &horizontal, const ON_3dVector &vertical,
    const ON_3dVector &sweep_axis, double angle, int type, char operation,
    const std::vector<ON_3dPoint> &vertices, const std::set<int> &loops,
    const ON_3dPoint *arc_midpoint = nullptr)
{
    struct csg_object_params &params = *shoal.params;
    params.csg_id = (*shoal.i->obj_cnt)++;
    params.csg_type = type;
    params.bool_op = operation;
    params.negative = operation == '-' ? -1 : 1;
    params.angle = angle;
    BN_VMOVE(params.origin, origin);
    BN_VMOVE(params.u_vec, horizontal);
    BN_VMOVE(params.v_vec, vertical);
    BN_VMOVE(params.hv, sweep_axis);
    params.profile_curve_cnt = vertices.size();
    params.profile_curves = (ON_NurbsCurve **)bu_calloc(vertices.size(),
	sizeof(ON_NurbsCurve *), "rounded draft profile curves");
    auto world = [&](const ON_3dPoint &point) {
	return origin + point.x * horizontal + point.y * vertical;
    };
    for (size_t index = 0; index < vertices.size(); ++index) {
	const ON_3dPoint start = world(vertices[index]);
	const ON_3dPoint end = world(vertices[(index + 1) % vertices.size()]);
	params.profile_curves[index] = new ON_NurbsCurve;
	if (arc_midpoint && index == 1)
	    ON_Arc(start, world(*arc_midpoint), end).GetNurbForm(*params.profile_curves[index]);
	else
	    ON_LineCurve(start, end).GetNurbForm(*params.profile_curves[index]);
    }
    shoal.shoal_type = type;
    shoal.shoal_id = params.csg_id;
    std::set<int> source_loops = loops;
    set_to_array(&shoal.shoal_loops, &shoal.shoal_loops_cnt, &source_loops);
}

}


int
island_rounded_draft(struct subbrep_island_data *island, int boolean_sign)
{
    if (island->island_loops_cnt < 14)
	return 0;
    std::set<int> loops;
    array_to_set(&loops, island->island_loops, island->island_loops_cnt);
    const ON_Brep &brep = *island->brep;
    for (int index : loops) {
	const ON_BrepLoop &cap = brep.m_L[index];
	if (!cap.Face())
	    continue;
	std::vector<rounded_draft_span> spans;
	rounded_draft_section profile;
	ON_3dVector axis;
	double height = 0.0;
	if (!rounded_draft_profile(profile, height, brep, cap, loops, spans, axis))
	    continue;
	const ON_Arc fillet(profile[CAP_POINT], profile[FILLET_MID], profile[WALL_TANGENCY]);
	if (!fillet.IsValid() ||
	    fabs(fillet.TangentAt(0.0).UnitVector().y) > rounded_draft_tol ||
	    fillet.TangentAt(fillet.AngleRadians()).IsParallelTo(profile[BACK_POINT] - profile[WALL_TANGENCY], rounded_draft_tol) != 1)
	    continue;
	double core_offset = std::min(profile.front().x, profile.back().x) / 2.0;
	const auto widest = std::max_element(spans.begin(), spans.end(),
	    [](const rounded_draft_span &first, const rounded_draft_span &second) {
		return first.sweep < second.sweep;
	    });
	core_offset *= cos(widest->sweep / 2.0);
	const double section_start = core_offset / 2.0;
	if (section_start <= BN_TOL_DIST)
	    continue;
	const double radius = std::max(profile.front().x, profile.back().x);
	const double overlap = atan2(BN_TOL_DIST, radius);
	if (std::any_of(spans.begin(), spans.end(), [](const rounded_draft_span &span) {
		return !span.curved && span.start.DistanceTo(span.end) <= BN_TOL_DIST;
	    }))
	    continue;
	const std::vector<ON_3dPoint> section = {ON_3dPoint(section_start, 0.0, 0.0),
	    profile[CAP_POINT], profile[WALL_TANGENCY], profile[BACK_POINT],
	    ON_3dPoint(section_start, height, 0.0)};
	const ON_3dPoint origin = spans.front().origin;
	const ON_3dVector core_x = spans.front().radial;
	const ON_3dVector core_y = ON_CrossProduct(axis, core_x);
	std::vector<ON_3dPoint> core;
	for (const rounded_draft_span &span : spans) {
	    if (!span.curved)
		continue;
	    const ON_3dVector begin = (span.start - span.origin).UnitVector();
	    const ON_3dVector end = (span.end - span.origin).UnitVector();
	    const ON_3dVector offset = span.origin - origin +
		(core_offset / (1.0 + begin * end)) * (begin + end);
	    core.emplace_back(offset * core_x, offset * core_y, 0.0);
	}

	const char operation = boolean_sign == -1 ? '-' : 'u';
	rounded_draft_piece(*island->nucleus, origin, core_x, core_y, height * axis,
	    0.0, EXTRUSION, operation, core, loops);
	for (const rounded_draft_span &span : spans) {
	    struct subbrep_shoal_data *shoal;
	    BU_GET(shoal, struct subbrep_shoal_data);
	    subbrep_shoal_init(shoal, island);
	    const ON_3dVector travel = span.curved ? axis : span.end - span.start;
	    ON_3dVector radial = span.radial;
	    double sweep = span.sweep;
	    /* Put the artificial sector caps inside the tangent strips.  The
	     * extra sweep lies inside the strips or the core at every height. */
	    if (span.curved) {
		radial.Rotate(-overlap, axis);
		sweep += 2.0 * overlap;
	    }
	    rounded_draft_piece(*shoal, span.origin, radial, axis, travel,
		sweep, span.curved ? REVOLUTION : EXTRUSION, operation,
		section, loops, &profile[FILLET_MID]);
	    bu_ptbl_ins(island->island_children, (long *)shoal);
	}
	island->island_type = COMB;
	return 1;
    }
    return 0;
}


struct revolution_band {
    surface_t type = SURFACE_GENERAL;
    double height = 0.0;
    double radius = 0.0;
    double tube_radius = 0.0;
    std::set<size_t> rings;
    std::vector<ON_Arc> meridians;
};


struct revolution_ring {
    ON_2dPoint position;
    std::set<size_t> bands;
    std::vector<ON_Interval> sectors;

    void add_sector(const ON_Arc &arc, const ON_3dVector &direction,
	    const ON_3dVector &radial)
    {
	const ON_3dPoint start = arc.plane.Normal() * direction > 0.0 ?
	    arc.StartPoint() : arc.EndPoint();
	const ON_3dVector offset = start - arc.Center();
	double angle = atan2(offset * ON_CrossProduct(direction, radial), offset * radial);
	if (angle < 0.0)
	    angle += M_2PI;
	const double end = angle + arc.AngleRadians();
	sectors.emplace_back(angle, std::min(end, M_2PI));
	if (end > M_2PI)
	    sectors.emplace_back(0.0, end - M_2PI);
    }

    bool complete()
    {
	if (bands.size() != 2 || position.x <= BN_TOL_DIST)
	    return false;
	const double angular_tolerance = BN_TOL_DIST / position.x;
	std::sort(sectors.begin(), sectors.end(),
	    [](const ON_Interval &first, const ON_Interval &second) {
		return first.Min() < second.Min();
	    });
	double covered = 0.0;
	for (const ON_Interval &sector : sectors) {
	    if (!NEAR_EQUAL(sector.Min(), covered, angular_tolerance))
		return false;
	    covered = std::max(covered, sector.Max());
	}
	return NEAR_EQUAL(covered, M_2PI, angular_tolerance);
    }
};


static bool
same_band(const revolution_band &first, const revolution_band &second)
{
    return first.type == second.type &&
	NEAR_EQUAL(first.height, second.height, BN_TOL_DIST) &&
	NEAR_EQUAL(first.radius, second.radius, BN_TOL_DIST) &&
	NEAR_EQUAL(first.tube_radius, second.tube_radius, BN_TOL_DIST);
}


static bool
axisymmetric_band(revolution_band &band, const ON_Surface &surface,
    const ON_Line &axis, surface_t type)
{
    const ON_3dVector direction = axis.Direction().UnitVector();
    ON_Plane plane;
    if (type == SURFACE_PLANE && surface.IsPlanar(&plane, BN_TOL_DIST)) {
	band.type = SURFACE_PLANE;
	band.height = (plane.Origin() - axis.from) * direction;
	return plane.Normal().IsParallelTo(direction, VUNITIZE_TOL) != 0;
    }

    ON_Cylinder cylinder;
    ON_Torus torus;
    if (type == SURFACE_TORUS && surface.IsTorus(&torus, BN_TOL_DIST)) {
	band.type = SURFACE_TORUS;
	band.height = (torus.Center() - axis.from) * direction;
	band.radius = torus.major_radius;
	band.tube_radius = torus.minor_radius;
	plane = torus.plane;
	if (band.radius - band.tube_radius <= BN_TOL_DIST)
	    return false;
    } else if ((type == SURFACE_CYLINDER || type == SURFACE_CYLINDRICAL_SECTION) &&
	surface.IsCylinder(&cylinder, BN_TOL_DIST)) {
	band.type = SURFACE_CYLINDER;
	band.radius = cylinder.circle.radius;
	plane = cylinder.circle.plane;
    } else {
	return false;
    }

    return plane.Normal().IsParallelTo(direction, VUNITIZE_TOL) != 0 &&
	axis.DistanceTo(plane.Origin()) <= BN_TOL_DIST;
}


static ON_2dPoint
meridian_position(const ON_3dPoint &point, const ON_Line &axis)
{
    return ON_2dPoint(axis.DistanceTo(point),
	(point - axis.from) * axis.Direction().UnitVector());
}


/* The boundary rings fix the ends of each segment, but not which of
 * the two toroidal arcs joins them. Use a mated meridian edge instead
 * of guessing the branch or fitting a curve to surface samples. */
static bool
band_profile(ON_NurbsCurve &profile, const revolution_band &band,
    const std::vector<revolution_ring> &rings, const ON_Line &axis,
    const ON_3dVector &radial)
{
    if (band.rings.size() != 2)
	return false;
    const ON_3dVector direction = axis.Direction().UnitVector();
    const ON_2dPoint &first = rings[*band.rings.begin()].position;
    const ON_2dPoint &second = rings[*band.rings.rbegin()].position;
    if (band.type != SURFACE_TORUS) {
	const bool matches_support = band.type == SURFACE_PLANE ?
	    NEAR_EQUAL(first.y, band.height, BN_TOL_DIST) &&
	    NEAR_EQUAL(second.y, band.height, BN_TOL_DIST) :
	    NEAR_EQUAL(first.x, band.radius, BN_TOL_DIST) &&
	    NEAR_EQUAL(second.x, band.radius, BN_TOL_DIST);
	const ON_LineCurve line(
	    axis.from + first.x * radial + first.y * direction,
	    axis.from + second.x * radial + second.y * direction);
	return matches_support && line.GetNurbForm(profile) != 0;
    }

    const ON_2dPoint center(band.radius, band.height);
    for (ON_Arc arc : band.meridians) {
	if (!NEAR_EQUAL(arc.Radius(), band.tube_radius, BN_TOL_DIST) ||
	    meridian_position(arc.Center(), axis).DistanceTo(center) > BN_TOL_DIST)
	    continue;
	const ON_3dVector seam_radial =
	    (arc.Center() - axis.ClosestPointTo(arc.Center())).UnitVector();
	if (arc.plane.Normal().IsParallelTo(ON_CrossProduct(direction, seam_radial),
		VUNITIZE_TOL) == 0)
	    continue;
	const ON_2dPoint start = meridian_position(arc.StartPoint(), axis);
	const ON_2dPoint end = meridian_position(arc.EndPoint(), axis);
	if (!((start.DistanceTo(first) <= BN_TOL_DIST && end.DistanceTo(second) <= BN_TOL_DIST) ||
	      (start.DistanceTo(second) <= BN_TOL_DIST && end.DistanceTo(first) <= BN_TOL_DIST)))
	    continue;
	ON_Xform rotation;
	rotation.Rotation(ON_CrossProduct(seam_radial, radial) * direction,
	    seam_radial * radial, direction, axis.from);
	return arc.Transform(rotation) && arc.GetNurbForm(profile) != 0;
    }

    return false;
}


/* A complete profile may cross both loops of an annular face. Look
 * for a single closed meridian before those loops are split into islands. */
int
closed_brep_revolution(struct subbrep_island_data *island,
    const surface_t *face_types, int torus_face)
{
    const ON_Brep &brep = *island->brep;
    ON_Torus torus;
    if (!brep.m_F[torus_face].SurfaceOf()->IsTorus(&torus, BN_TOL_DIST))
	return 0;
    const ON_3dVector direction = torus.plane.Normal();
    const ON_Line axis(torus.Center(), torus.Center() + direction);
    const ON_3dVector radial = torus.plane.Xaxis();

    std::vector<revolution_band> bands;
    std::vector<size_t> face_bands;
    for (int face_index = 0; face_index < brep.m_F.Count(); ++face_index) {
	revolution_band band;
	if (!axisymmetric_band(band, *brep.m_F[face_index].SurfaceOf(),
		axis, face_types[face_index]))
	    return 0;
	const auto match = std::find_if(bands.begin(), bands.end(),
	    [&band](const revolution_band &other) { return same_band(band, other); });
	face_bands.push_back(match - bands.begin());
	if (match == bands.end())
	    bands.push_back(std::move(band));
    }
    if (!brep.IsValid() || !brep.IsSolid())
	return 0;

    std::vector<revolution_ring> rings;
    for (int edge_index = 0; edge_index < brep.m_E.Count(); ++edge_index) {
	const ON_BrepEdge &edge = brep.m_E[edge_index];
	if (edge.TrimCount() != 2)
	    return 0;
	const size_t first = face_bands[edge.Trim(0)->Face()->m_face_index];
	const size_t second = face_bands[edge.Trim(1)->Face()->m_face_index];
	ON_Arc arc;
	if (first == second) {
	    if (bands[first].type == SURFACE_TORUS && edge.IsArc(NULL, &arc, BN_TOL_DIST))
		bands[first].meridians.push_back(arc);
	    continue;
	}
	if (!edge.IsArc(NULL, &arc, BN_TOL_DIST) ||
	    arc.plane.Normal().IsParallelTo(direction, VUNITIZE_TOL) == 0 ||
	    axis.DistanceTo(arc.Center()) > BN_TOL_DIST)
	    return 0;
	const ON_2dPoint ring(arc.Radius(), (arc.Center() - axis.from) * direction);
	const auto match = std::find_if(rings.begin(), rings.end(),
	    [&ring](const revolution_ring &other) {
		return ring.DistanceTo(other.position) <= BN_TOL_DIST;
	    });
	const size_t index = match - rings.begin();
	if (match == rings.end()) {
	    rings.emplace_back();
	    rings.back().position = ring;
	}
	bands[first].rings.insert(index);
	bands[second].rings.insert(index);
	rings[index].bands.insert(first);
	rings[index].bands.insert(second);
	rings[index].add_sector(arc, direction, radial);
    }
    for (revolution_ring &ring : rings)
	if (!ring.complete())
	    return 0;

    std::vector<std::unique_ptr<ON_NurbsCurve>> curves;
    std::vector<ON_NurbsCurve *> profiles;
    for (const revolution_band &band : bands) {
	curves.emplace_back(new ON_NurbsCurve());
	if (!band_profile(*curves.back(), band, rings, axis, radial))
	    return 0;
	profiles.push_back(curves.back().get());
    }
    if (!order_closed_profiles(&profiles, ON_ZERO_TOLERANCE))
	return 0;
    const ON_3dPoint first = profiles.front()->PointAtStart();
    for (size_t index = 0; index + 1 < profiles.size(); ++index)
	if (profiles[index]->PointAtEnd().DistanceTo(first) <= ON_ZERO_TOLERANCE)
	    return 0;

    island->island_loops_cnt = brep.m_L.Count();
    island->island_loops = (int *)bu_calloc(island->island_loops_cnt,
	sizeof(int), "revolved BRep loops");
    for (int index = 0; index < island->island_loops_cnt; ++index)
	island->island_loops[index] = index;
    set_revolution_recipe(island, axis, radial, M_2PI, 1, profiles);
    for (auto &curve : curves)
	(void)curve.release();
    return 1;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: stroustrup
// End:
// ex: shiftwidth=4 tabstop=8
