/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#include "common.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include "affine_surface.h"


/* When all but one of the cutter's constraints contain the spheroid,
 * an axial cut is just a trim of its generating meridian.  Keep the
 * circles and the polar seam as natural edges.  In particular a cylinder
 * tangent at the equator contributes no additional intersection loop. */
namespace spheroid_clip {

struct Boundary : BrepSpheroid {
    const ON_RevSurface *surface = nullptr;

    double support(const ON_3dVector &direction) const
    {
	return std::hypot(axial_radius * (axis_direction * direction),
	    radial_radius * ON_CrossProduct(axis_direction, direction).Length());
    }

    bool axial(const ON_3dVector &direction, double tol) const
    {
	return std::max(radial_radius, axial_radius) *
	    ON_CrossProduct(axis_direction, direction).Length() <= tol;
    }
};


static bool
boundaries(const ON_Brep &body, Boundary &outer, Boundary &inner, double tol)
{
    for (int i = 0; i < body.m_F.Count(); ++i) {
	const ON_BrepFace &face = body.m_F[i];
	const ON_RevSurface *rev = ON_RevSurface::Cast(face.SurfaceOf());
	if (!rev || !body.FaceIsSurface(i))
	    return false;

	// Restrict the meridian to the two rational quadratic quadrants
	// used for complete ellipsoids.  An arbitrary spline can agree
	// with a conic at the test points while folding between them.
	ON_NurbsCurve profile;
	if (!rev->m_curve || !rev->m_curve->GetNurbForm(profile) ||
	    profile.Degree() != 2 || profile.SpanCount() != 2 ||
	    !EQUAL(profile.Knot(2), profile.Domain().Mid()))
	    return false;
	const double u = rev->Domain(0).Mid();
	const double v = rev->Domain(1).Mid();
	const ON_3dPoint p = rev->PointAt(u, v);
	const ON_3dVector normal = rev->NormalAt(u, v);
	Boundary shape;
	if (!brep_boolean_complete_spheroid(rev, &shape))
	    return false;
	const double sense = (p - shape.center) * normal;
	if (!(fabs(sense) > tol))
	    return false;
	Boundary &side = ((sense < 0.0) != face.m_bRev) ? inner : outer;
	if (side.surface)
	    return false;
	shape.surface = rev;
	side = shape;
    }
    if (!outer.surface || !body.IsSolid())
	return false;
    return !inner.surface || (inner.center.DistanceTo(outer.center) <= tol &&
	outer.axial(inner.axis_direction, tol) &&
	inner.axial_radius + tol < outer.axial_radius &&
	inner.radial_radius + tol < outer.radial_radius);
}


// A complete lateral surface and two circular ends must describe the
// same cylinder.  Its infinite extension must contain the entire body.
static bool
cylinder_planes(const ON_Brep &cutter, const Boundary &body,
    std::vector<ON_Plane> &planes, double tol)
{
    ON_Cylinder cylinder;
    bool wall = false;
    double cap_radius = 0.0;
    for (int i = 0; i < cutter.m_F.Count(); ++i) {
	const ON_BrepFace &face = cutter.m_F[i];
	ON_Plane plane;
	if (!face.IsPlanar(&plane, tol)) {
	    if (wall || !cutter.FaceIsSurface(i) ||
		!face.IsCylinder(&cylinder, tol))
		return false;
	    wall = true;
	    continue;
	}
	const ON_BrepLoop *rim = face.OuterLoop();
	if (face.LoopCount() != 1 || !rim || rim->TrimCount() != 1)
	    return false;
	const ON_BrepEdge *edge = rim->Trim(0)->Edge();
	ON_Arc circle;
	if (!edge || !edge->IsArc(&plane, &circle, tol) || !circle.IsCircle())
	    return false;
	if (!planes.empty() && fabs(cap_radius - circle.Radius()) > tol)
	    return false;
	cap_radius = circle.Radius();
	const ON_3dVector normal = face.m_bRev ? -plane.zaxis : plane.zaxis;
	const ON_3dVector seam = edge->PointAtStart() - circle.Center();
	// Use the cutter seam as the longitude origin for a sphere.  This
	// also aligns the natural edges if an adjacent cylinder is joined.
	planes.emplace_back(circle.Center(), seam, ON_CrossProduct(normal, seam));
    }
    if (!wall || planes.size() != 2 || !cutter.IsSolid())
	return false;
    const ON_3dVector axis = cylinder.Axis();
    const double radius = cylinder.circle.radius;
    if (fabs(cap_radius - radius) > tol)
	return false;
    const ON_Line line(cylinder.circle.Center(), cylinder.circle.Center() + axis);
    for (const auto &plane : planes) {
	if (!plane.IsValid() || line.DistanceTo(plane.origin) > tol ||
	    radius * ON_CrossProduct(plane.zaxis, axis).Length() > tol)
	    return false;
    }
    return (planes[0].origin - planes[1].origin) * planes[0].zaxis > tol &&
	planes[0].zaxis * planes[1].zaxis < 0.0 &&
	line.DistanceTo(body.center) + std::max(body.axial_radius,
	    body.radial_radius) <= radius + tol;
}


static bool
clip_boundary(ON_Brep &out, const Boundary &shape, const ON_Plane &plane,
    bool cap, double tol)
{
    std::unique_ptr<ON_RevSurface> surface;
    if (shape.axial(plane.zaxis, tol)) {
	surface.reset(ON_RevSurface::New(*shape.surface));
    } else {
	// Only a sphere can take an arbitrary axis without changing shape.
	if (fabs(shape.axial_radius - shape.radial_radius) > tol)
	    return false;
	ON_Sphere sphere(shape.center, shape.radial_radius);
	sphere.plane = ON_Plane(shape.center, plane.xaxis, plane.yaxis);
	surface.reset(sphere.RevSurfaceForm(false));
    }
    if (!surface || !surface->m_curve)
	return false;
    const ON_Curve &profile = *surface->m_curve;
    const double start = plane.DistanceTo(profile.PointAtStart());
    const double end = plane.DistanceTo(profile.PointAtEnd());
    if (std::min(start, end) >= -tol || std::max(start, end) <= tol)
	return false;

    // A rational meridian's parameter need not be latitude.  Bracket
    // the unique crossing and stop at adjacent floating point values.
    ON_Interval keep = profile.Domain();
    ON_Interval bracket = keep;
    const bool keep_start = start > 0.0;
    while (bracket.Includes(bracket.Mid(), true)) {
	const double mid = bracket.Mid();
	const double distance = plane.DistanceTo(profile.PointAt(mid));
	bracket[(distance > 0.0) == keep_start ? 0 : 1] = mid;
    }
    const double cut = bracket.Mid();
    keep[keep_start ? 1 : 0] = cut;
    if (fabs(plane.DistanceTo(profile.PointAt(cut))) > tol ||
	!surface->Trim(surface->m_bTransposed ? 0 : 1, keep))
	return false;

    ON_RevSurface *raw = surface.release();
    ON_Brep part;
    const bool built = ON_BrepRevSurface(raw, cap, cap, &part) != nullptr;
    delete raw;
    if (!built || part.m_F.Count() != (cap ? 2 : 1))
	return false;
    const ON_Surface *side = part.m_F[0].SurfaceOf();
    const double u = side->Domain(0).Mid();
    const double v = side->Domain(1).Mid();
    const double sense = (side->PointAt(u, v) - shape.center) * side->NormalAt(u, v);
    if (!(fabs(sense) > tol))
	return false;
    if (((sense > 0.0) != part.m_F[0].m_bRev) != cap)
	part.Flip();
    out.Append(part);
    return true;
}


// The inner meridian already owns the exact circular edge.  Pull its
// rational control points back to the cap instead of fitting a second
// model-space curve and hoping that edge stitching will find the pair.
static bool
close_annulus(ON_Brep &out, double tol)
{
    ON_BrepFace &cap = out.m_F[1];
    AffinePlanarSurface map;
    if (!affine_planar_surface_mapping(cap.SurfaceOf(), map, tol))
	return false;
    for (int i = 0; i < out.m_E.Count(); ++i) {
	ON_BrepEdge &rim = out.m_E[i];
	if (rim.TrimCount() != 1 || !rim.IsClosed())
	    continue;
	std::unique_ptr<ON_NurbsCurve> trim(ON_NurbsCurve::New());
	if (!rim.GetNurbForm(*trim))
	    return false;
	for (int j = 0; j < trim->CVCount(); ++j) {
	    ON_3dPoint point;
	    ON_2dPoint uv;
	    if (!trim->GetCV(j, point) || !map.ParametersAt(point, uv) ||
		!trim->SetCV(j, ON_3dPoint(uv.x, uv.y, 0.0)))
		return false;
	}
	const ON_BrepTrim &side = *rim.Trim(0);
	const bool reverse = (side.m_bRev3d != side.Face()->m_bRev) == cap.m_bRev;
	if (!trim->ChangeDimension(2) || (reverse && !trim->Reverse()))
	    return false;
	ON_BrepLoop &loop = out.NewLoop(ON_BrepLoop::inner, cap);
	out.NewTrim(rim, reverse, loop, out.AddTrimCurve(trim.release()));
	return true;
    }
    return false;
}

} // namespace spheroid_clip


bool
brep_boolean_clip_spheroid(ON_Brep &out, const ON_Brep &body,
    const ON_Brep &cutter, bool keep_inside, double tol)
{
    using namespace spheroid_clip;
    Boundary outer, inner;
    if (body.m_F.Count() > 2 || cutter.m_F.Count() < 3 ||
	!boundaries(body, outer, inner, tol))
	return false;

    std::vector<ON_Plane> planes;
    if (cutter.m_F.Count() == 3) {
	if (!cylinder_planes(cutter, outer, planes, tol))
	    return false;
    } else if (!brep_boolean_convex_planes(cutter, planes, tol)) {
	return false;
    }

    ON_Plane *section = nullptr;
    for (auto &plane : planes) {
	const double distance = plane.DistanceTo(outer.center);
	const double radius = outer.support(plane.zaxis);
	if (distance + radius <= tol)
	    continue;
	if (section || distance >= radius - tol)
	    return false;
	section = &plane;
    }
    if (!section)
	return false;
    // Keep the positive side of the section plane.
    if (keep_inside)
	section->Flip();
    if (!clip_boundary(out, outer, *section, true, tol))
	return false;
    return !inner.surface ||
	(clip_boundary(out, inner, *section, false, tol) && close_annulus(out, tol));
}
