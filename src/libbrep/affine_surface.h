/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_AFFINE_SURFACE_H
#define LIBBREP_AFFINE_SURFACE_H

#include "common.h"

#include <cmath>

#include "brep.h"


// Finite patches of one torus can have different generating arcs.
bool brep_boolean_same_torus(const ON_Surface *a, const ON_Surface *b);

// Clip the returned sections to both face trims. At a tangent rim
// the cap supplies the section, so the wall can return an empty set.
BREP_EXPORT bool brep_boolean_supporting_sections(const ON_BrepFace &face_a,
    const ON_BrepFace &face_b, ON_ClassArray<ON_SSX_EVENT> &events,
    double tolerance);


// In the plane normal to the rulings a sphere projects to a disk.
// The singular values of the two projected axes are the semiaxes
// of the silhouette ellipse. An inscribed circle large enough to
// cover the disk rules out transverse cuts, even on a sheared wall.
// Exclude coincident circles, which can supply a shared rim.
inline bool
extrusion_encloses_sphere(const ON_3dVector &axis_a, const ON_3dVector &axis_b,
    ON_3dVector ruling, const ON_3dVector &offset, double radius, double roundoff)
{
    if (!ruling.Unitize())
	return false;
    const auto project = [&](const ON_3dVector &v) { return v - (v * ruling) * ruling; };
    const ON_3dVector a = project(axis_a), b = project(axis_b);
    const double half_trace = 0.5 * (a*a + b*b);
    const double spread = std::hypot(0.5 * (a*a - b*b), a*b);
    const double major = std::sqrt(half_trace + spread);
    if (!(major > radius + roundoff))
	return false;
    const double minor = ON_CrossProduct(a, b).Length() / major;
    return minor >= radius + project(offset).Length() - roundoff;
}


// The section lies on the supporting plane, possibly far beyond the
// patch. The chord only suggests a separating direction. Verify it
// against every control of the positive-weight rational curve.
inline bool
planar_section_misses_patch(const ON_NurbsCurve &section,
    const ON_BoundingBox &patch, double clearance)
{
    if (!patch.IsValid())
	return false;
    const ON_3dPoint center = patch.Center();
    const double limit = 0.5 * patch.Diagonal().Length() + clearance;
    const ON_Line chord(section.PointAtStart(), section.PointAtEnd());
    ON_3dVector normal = chord.ClosestPointTo(center) - center;
    bool separated = normal.Unitize();
    ON_BoundingBox hull;
    for (int i = 0; i < section.CVCount(); ++i) {
	ON_3dPoint p;
	if (!(section.Weight(i) > 0.0) || !section.GetCV(i, p) || !p.IsValid())
	    return false;
	hull.Set(p, i > 0);
	separated = separated && (p - center) * normal > limit;
    }
    return hull.IsValid() && (separated || hull.MinimumDistanceTo(patch) > clearance);
}


struct AffinePlanarSurface {
    ON_Interval m_u_domain;
    ON_Interval m_v_domain;
    ON_3dPoint m_southwest;
    ON_3dVector m_u_direction;
    ON_3dVector m_v_direction;

    ON_Plane
    SupportingPlane() const
    {
	return ON_Plane(m_southwest, ON_CrossProduct(m_u_direction, m_v_direction));
    }

    ON_3dPoint
    PointAt(const ON_2dPoint &uv) const
    {
	return m_southwest + m_u_domain.NormalizedParameterAt(uv.x) * m_u_direction +
	    m_v_domain.NormalizedParameterAt(uv.y) * m_v_direction;
    }

    bool
    ParametersAt(const ON_3dPoint &point, ON_2dPoint &parameters) const
    {
	const double u_length = m_u_direction.Length();
	const double v_length = m_v_direction.Length();
	const ON_3dVector normal = ON_CrossProduct(m_u_direction,
	    m_v_direction);
	const double normal_length = normal.Length();
	if (!std::isfinite(u_length) || !std::isfinite(v_length) ||
	    !std::isfinite(normal_length) || u_length <= ON_ZERO_TOLERANCE ||
	    v_length <= ON_ZERO_TOLERANCE ||
	    normal_length <= ON_ZERO_TOLERANCE * u_length * v_length)
	{
	    return false;
	}

	const double u_dot_u = ON_DotProduct(m_u_direction, m_u_direction);
	const double u_dot_v = ON_DotProduct(m_u_direction, m_v_direction);
	const double v_dot_v = ON_DotProduct(m_v_direction, m_v_direction);
	const double determinant = u_dot_u * v_dot_v - u_dot_v * u_dot_v;
	const double determinant_scale = u_dot_u * v_dot_v;
	if (!std::isfinite(determinant) ||
	    !std::isfinite(determinant_scale) ||
	    determinant <= ON_EPSILON * determinant_scale)
	{
	    return false;
	}

	const ON_3dVector offset = point - m_southwest;
	const double u_fraction =
	    (ON_DotProduct(offset, m_u_direction) * v_dot_v -
	     ON_DotProduct(offset, m_v_direction) * u_dot_v) / determinant;
	const double v_fraction =
	    (ON_DotProduct(offset, m_v_direction) * u_dot_u -
	     ON_DotProduct(offset, m_u_direction) * u_dot_v) / determinant;
	if (!std::isfinite(u_fraction) || !std::isfinite(v_fraction)) {
	    return false;
	}

	parameters.x = m_u_domain.ParameterAt(u_fraction);
	parameters.y = m_v_domain.ParameterAt(v_fraction);
	return std::isfinite(parameters.x) && std::isfinite(parameters.y);
    }
};


static inline bool
affine_planar_surface_mapping(
    const ON_Surface *surface,
    AffinePlanarSurface &mapping,
    double closure_tolerance = ON_ZERO_TOLERANCE, double *closure_error = nullptr)
{
    if (surface == NULL || !std::isfinite(closure_tolerance) ||
	closure_tolerance < ON_ZERO_TOLERANCE)
    {
	return false;
    }

    // The frame carries directions independently of the rectangle.
    // Subtracting rounded corners of a narrow patch loses those
    // directions, and extrapolation magnifies the error at a union.
    if (const auto *plane = ON_PlaneSurface::Cast(surface)) {
	if (!plane->IsValid())
	    return false;
	const ON_Interval u = plane->Extents(0), v = plane->Extents(1);
	mapping.m_u_domain = plane->Domain(0);
	mapping.m_v_domain = plane->Domain(1);
	mapping.m_southwest = plane->m_plane.PointAt(u.Min(), v.Min());
	mapping.m_u_direction = u.Length() * plane->m_plane.xaxis;
	mapping.m_v_direction = v.Length() * plane->m_plane.yaxis;
	if (closure_error)
	    *closure_error = 0.0;
	return true;
    }

    ON_NurbsSurface surface_nurbs;
    if (surface->GetNurbForm(surface_nurbs) != 1 ||
	surface_nurbs.IsRational() || surface_nurbs.Degree(0) != 1 ||
	surface_nurbs.Degree(1) != 1 || surface_nurbs.CVCount(0) != 2 ||
	surface_nurbs.CVCount(1) != 2)
    {
	return false;
    }

    const ON_Interval u_domain = surface->Domain(0);
    const ON_Interval v_domain = surface->Domain(1);
    const ON_3dPoint southwest = surface->PointAt(u_domain.Min(),
	v_domain.Min());
    const ON_3dPoint southeast = surface->PointAt(u_domain.Max(),
	v_domain.Min());
    const ON_3dPoint northwest = surface->PointAt(u_domain.Min(),
	v_domain.Max());
    const ON_3dPoint northeast = surface->PointAt(u_domain.Max(),
	v_domain.Max());
    if (!southwest.IsValid() || !southeast.IsValid() ||
	!northwest.IsValid() || !northeast.IsValid())
	return false;

    const double error = ((northeast - southeast) - (northwest - southwest)).Length();
    if (!(error <= closure_tolerance))
	return false;
    if (closure_error)
	*closure_error = error;

    mapping.m_u_domain = u_domain;
    mapping.m_v_domain = v_domain;
    mapping.m_southwest = southwest;
    mapping.m_u_direction = southeast - southwest;
    mapping.m_v_direction = northwest - southwest;
    return true;
}


// For a straight UV span on a bilinear patch, the departure from
// its chord is D * du * dv * t * (t - 1), where D is the fourth
// corner residual and du,dv are normalized parameter changes.
// The maximum is at the midpoint and decreases on every subspan.
static inline bool
straight_bilinear_lift(const ON_Surface &surface, const ON_Curve &trim)
{
    AffinePlanarSurface map;
    double error;
    if (trim.Degree() != 1 || trim.SpanCount() != 1 ||
	!affine_planar_surface_mapping(&surface, map, ON_DBL_MAX, &error))
	return false;
    const ON_3dVector delta = trim.PointAtEnd() - trim.PointAtStart();
    const double du = delta.x / map.m_u_domain.Length();
    const double dv = delta.y / map.m_v_domain.Length();
    return error * fabs(du * dv) / 4.0 <= ON_ZERO_TOLERANCE &&
	(error <= ON_ZERO_TOLERANCE || surface.IsPlanar(nullptr, ON_ZERO_TOLERANCE));
}


// On a planar bilinear patch the fourth corner can miss the
// parallelogram defined by the other three. In normalized parameters
// the omitted term is exactly u*v times that corner discrepancy.
// Bound it over the entire projected curve, including any part
// beyond the patch used by the Boolean caller.
inline bool
bounded_bilinear_section(const AffinePlanarSurface &map, double error,
    const ON_Curve &curve, double allowance)
{
    // The Jacobian must retain its sign throughout the patch.
    const double area = ON_CrossProduct(map.m_u_direction, map.m_v_direction).Length();
    if (!(area > error * (map.m_u_direction.Length() + map.m_v_direction.Length())))
	return false;

    const ON_BoundingBox bounds = curve.BoundingBox();
    if (!bounds.IsValid())
	return false;
    const auto magnitude = [](const ON_Interval &domain, double a, double b) {
	return std::max(std::fabs(domain.NormalizedParameterAt(a)),
	    std::fabs(domain.NormalizedParameterAt(b)));
    };
    return error * magnitude(map.m_u_domain, bounds.m_min.x, bounds.m_max.x) *
	magnitude(map.m_v_domain, bounds.m_min.y, bounds.m_max.y) <= allowance;
}


// Return an owned 2D curve on the affine plane, preserving rational weights.
ON_Curve *affine_planar_parameter_curve(const ON_Curve &model_curve,
    const ON_Plane &plane, const AffinePlanarSurface &mapping,
    double identity_tolerance, bool require_closed = true);

#endif
