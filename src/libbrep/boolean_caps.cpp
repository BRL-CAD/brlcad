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
#include "boolean_caps.h"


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


// Normalizing a spheroid to the unit sphere can stretch distances by
// at most the reciprocal of its shortest radius. Convert the radial
// clearance back to a lower bound in model units, allowing for the
// error admitted when recognizing the meridian.
bool
brep_boolean_spheroid_side(const ON_Brep &solid, const ON_3dPoint &point,
    double tol, bool &inside)
{
    spheroid_clip::Boundary shape, inner;
    if (solid.m_F.Count() != 1 ||
	!spheroid_clip::boundaries(solid, shape, inner, tol))
	return false;

    const ON_3dVector offset = point - shape.center;
    const double axial = (offset * shape.axis_direction) / shape.axial_radius;
    const double radial = ON_CrossProduct(offset, shape.axis_direction).Length()
	/ shape.radial_radius;
    const double radius = std::hypot(axial, radial);
    const double clearance = fabs(radius - 1.0) *
	std::min(shape.radial_radius, shape.axial_radius);
    if (!std::isfinite(clearance) || clearance <= tol + shape.profile_tolerance)
	return false;
    inside = radius < 1.0;
    return true;
}


bool
brep_boolean_reorient_sphere(ON_Brep &out, const ON_Brep &body,
    const ON_BrepFace &peer, double roundoff)
{
    // A complete outward sphere has no trim-dependent choice of seam.
    // Require a circular meridian at coordinate precision before changing
    // the frame. An ellipsoid cannot be reoriented this way.
    spheroid_clip::Boundary shape, inner;
    ON_Arc profile;
    ON_Cylinder cylinder;
    if (body.m_F.Count() != 1 || !peer.IsCylinder(&cylinder, roundoff) ||
	!cylinder.IsValid() || !spheroid_clip::boundaries(body, shape, inner, roundoff) ||
	fabs(shape.radial_radius - shape.axial_radius) > roundoff ||
	!shape.surface->m_curve->IsArc(nullptr, &profile, roundoff) ||
	profile.Center().DistanceTo(shape.center) > roundoff)
	return false;

    // The original seam can graze the section where the sphere meets
    // the cylinder along a generator. Face the seam radially outward
    // and keep the poles away from the generator.
    const ON_3dVector axis = cylinder.Axis();
    ON_3dVector radial = shape.center - cylinder.circle.Center();
    radial -= axis * (axis * radial);
    if (!radial.Unitize())
	return false;
    ON_Sphere sphere(shape.center, shape.radial_radius);
    sphere.plane = ON_Plane(shape.center, radial, axis);
    return sphere.IsValid() && ON_BrepSphere(sphere, &out) &&
	out.IsValid() && out.IsSolid();
}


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


// Whole circular caps are an interface only if the solids stay on
// opposite sides of their plane.  Coincident trims alone do not imply
// this, e.g. when a second lobe overlaps behind the cap.
struct BooleanCircularCap {
    const ON_BrepFace *face;
    ON_Plane plane;
    ON_Arc circles[2];
    int edges[2];
};


static bool
boolean_circular_cap(const ON_BrepFace &face, BooleanCircularCap &cap, double tol)
{
    if (face.LoopCount() < 1 || face.LoopCount() > 2)
	return false;
    for (int i = 0; i < face.LoopCount(); ++i) {
	const ON_BrepLoop &loop = *face.Loop(i);
	if (loop.TrimCount() != 1 ||
	    loop.m_type != (i ? ON_BrepLoop::inner : ON_BrepLoop::outer))
	    return false;
	const ON_BrepEdge *edge = loop.Trim(0)->Edge();
	if (!edge || edge->TrimCount() != 2 || !edge->IsClosed())
	    return false;
	if (!i && !face.IsPlanar(&cap.plane, tol))
	    return false;
	if (!edge->IsArc(&cap.plane, &cap.circles[i], tol) ||
	    !cap.circles[i].IsCircle())
	    return false;
	cap.edges[i] = edge->m_edge_index;
    }
    if (face.m_bRev)
	cap.plane.Flip();
    cap.face = &face;
    return true;
}


static bool
boolean_supporting_cap(const BooleanCircularCap &cap, double tol)
{
    const ON_BrepFace &face = *cap.face;
    const ON_Brep &solid = *face.Brep();
    for (int i = 0; i < solid.m_F.Count(); ++i) {
	if (i == face.m_face_index)
	    continue;
	const ON_Surface *surface = solid.m_F[i].SurfaceOf();
	ON_NurbsSurface nurbs;
	if (ON_RevSurface::Cast(surface)) {
	    if (!surface->GetNurbForm(nurbs))
		return false;
	    surface = &nurbs;
	}
	// Only the walls incident on this cap may reach the plane.
	bool wall = false;
	for (int j = 0; j < face.LoopCount(); ++j) {
	    const ON_BrepEdge &rim = solid.m_E[cap.edges[j]];
	    if (rim.Trim(0)->FaceIndexOf() == i || rim.Trim(1)->FaceIndexOf() == i)
		wall = true;
	}
	if ((wall && surface->IsPlanar(nullptr, tol)) ||
	    !boolean_surface_in_halfspace(surface, cap.plane.origin,
		cap.plane.zaxis, wall ? tol : -tol))
	    return false;
    }
    return true;
}


// A closed edge has the same vertex at either end.  Use its tangent
// to carry the other trim's sense across the join.
static bool
boolean_join_rims(ON_Brep &out, ON_BrepEdge &x, ON_BrepEdge &y, double tol)
{
    if (x.TrimCount() != 1 || y.TrimCount() != 1 ||
	!x.IsClosed() || !y.IsClosed() ||
	!combine_boolean_vertices(out, x.m_vi[0], y.m_vi[0], tol))
	return false;
    ON_BrepTrim &peer = *y.Trim(0);
    const bool reversed = x.TangentAt(x.Domain().Min()) *
	y.TangentAt(y.Domain().Min()) < 0.0;
    const bool reverse_trim = peer.m_bRev3d != reversed;
    // CombineCoincidentEdges can choose either curve as the survivor.
    // Attach the peer explicitly to keep the chosen parameterization.
    if (!peer.RemoveFromEdge(true, true) ||
	!peer.AttachToEdge(x.m_edge_index, reverse_trim))
	return false;
    peer.m_type = ON_BrepTrim::mated;
    x.Trim(0)->m_type = ON_BrepTrim::mated;
    out.DeleteEdge(y, false);
    return true;
}


// A capped tube and a dome can overlap in a narrow band about the
// equator.  At every station in the band the outer cylinder bounds the
// union from outside and the inner meridian bounds it from inside.  The
// two exposed rims therefore lie at different axial positions.
namespace tangent_caps {

static const ON_BrepFace *
wall(const ON_BrepFace &cap, int loop)
{
    const ON_BrepEdge *rim = cap.Loop(loop)->Trim(0)->Edge();
    const ON_BrepFace *side = rim->Trim(0)->Face();
    if (side == &cap)
	side = rim->Trim(1)->Face();
    if (!side || side == &cap || !side->Brep()->FaceIsSurface(side->m_face_index))
	return nullptr;
    return side;
}


// Require a natural right cylinder terminated by a whole disk at
// the far end.  A bore running through the back needs different topology.
static bool
tube_depth(const ON_BrepFace &side, const ON_Plane &section, double radius,
    double tol, double &depth)
{
    ON_Cylinder cylinder;
    if (!side.IsCylinder(&cylinder, tol) ||
	fabs(cylinder.circle.radius - radius) > tol ||
	ON_CrossProduct(cylinder.Axis(), section.zaxis).Length() * radius > tol)
	return false;
    const ON_BrepLoop &boundary = *side.OuterLoop();
    for (int i = 0; i < boundary.TrimCount(); ++i) {
	const ON_BrepEdge *edge = boundary.Trim(i)->Edge();
	if (!edge || !edge->IsClosed() || edge->TrimCount() != 2)
	    continue;
	const ON_BrepFace *end = edge->Trim(0)->Face();
	if (end == &side)
	    end = edge->Trim(1)->Face();
	BooleanCircularCap disk;
	if (!end || end->LoopCount() != 1 || !boolean_circular_cap(*end, disk, tol))
	    continue;
	const ON_Arc &circle = disk.circles[0];
	depth = -section.DistanceTo(circle.Center());
	return depth > tol && fabs(circle.Radius() - radius) <= tol &&
	    (section.origin - depth * section.zaxis).DistanceTo(circle.Center()) <= tol &&
	    ON_CrossProduct(disk.plane.zaxis, section.zaxis).Length() * radius <= tol;
    }
    return false;
}


// On the short span between the lip and the equator, bound the entire
// radial departure using the positive-weight control polygon.  Beyond
// the equator every control point must be clear of the tube interior.
static bool
dome_wall(ON_Brep &out, const ON_BrepFace &face, const ON_Plane &section,
    double radius, double overlap, bool inner, double tol, double radial_tol)
{
    const ON_RevSurface *rev = ON_RevSurface::Cast(face.SurfaceOf());
    if (!rev || !rev->m_curve || !rev->IsClosed(rev->m_bTransposed ? 1 : 0) ||
	rev->m_axis.DistanceTo(section.origin) > tol)
	return false;
    // A short axis stored far from the origin loses angular precision
    // on rotation. Charge its displacement at the rim to the same
    // allowance as the radial departure of the meridian.
    const double tilt = radius *
	ON_CrossProduct(rev->m_axis.Tangent(), section.zaxis).Length();
    if (!(tilt < radial_tol))
	return false;
    const ON_NurbsCurve *profile = ON_NurbsCurve::Cast(rev->m_curve);
    if (!profile || profile->Degree() != 2 || profile->SpanCount() != 2 ||
	profile->CVCount() != 5 || !EQUAL(profile->Knot(2), profile->Knot(3)))
	return false;

    const double equator = profile->Knot(2);
    const ON_3dVector radial = profile->PointAt(equator) - section.origin;
    if (fabs(radial.Length() - radius) > tol ||
	fabs(radial * section.zaxis) > tol)
	return false;
    const bool flip = section.DistanceTo(profile->PointAtStart()) > 0.0;
    double previous = -overlap;
    for (int j = 0; j < profile->CVCount(); ++j) {
	ON_3dPoint p;
	const int index = flip ? profile->CVCount() - 1 - j : j;
	if (!(profile->Weight(index) > 0.0) || !profile->GetCV(index, p))
	    return false;
	const double height = section.DistanceTo(p);
	if ((!j && fabs(height + overlap) > tol) || height < previous - tol)
	    return false;
	previous = height;
	if (j < profile->Degree()) {
	    const ON_3dVector r = p - section.origin - height * section.zaxis;
	    if ((r - radial).Length() + tilt > radial_tol || r.Length() > radius + tol)
		return false;
	}
    }
    if (previous <= tol)
	return false;
    std::unique_ptr<ON_RevSurface> surface(ON_RevSurface::New(*rev));
    if (!inner) {
	ON_Interval keep = profile->Domain();
	keep[flip ? 1 : 0] = equator;
	if (!surface->Trim(surface->m_bTransposed ? 0 : 1, keep))
	    return false;
    }
    ON_RevSurface *raw = surface.release();
    const bool built = ON_BrepRevSurface(raw, false, false, &out) != nullptr;
    delete raw;
    if (!built || out.m_F.Count() != 1)
	return false;
    if (face.m_bRev != out.m_F[0].m_bRev)
	out.Flip();
    return true;
}


static int
open_rim(const ON_Brep &body)
{
    for (int i = 0; i < body.m_E.Count(); ++i)
	if (body.m_E[i].TrimCount() == 1 && body.m_E[i].IsClosed())
	    return i;
    return -1;
}


static bool
join(ON_Brep &out, const BooleanCircularCap &first, const BooleanCircularCap &second,
    double tol, double radial_tol)
{
    ON_Plane section(first.plane);
    section.SetOrigin(first.circles[0].Center());
    const double overlap = -section.DistanceTo(second.circles[0].Center());
    const ON_3dPoint lip = section.origin - overlap * section.zaxis;
    if (!(overlap > tol) || first.circles[1].Center().DistanceTo(section.origin) > tol ||
	first.circles[0].Radius() - first.circles[1].Radius() <= radial_tol)
	return false;

    double outer_depth = 0.0;
    for (int i = 0; i < 2; ++i) {
	const bool inner = i != 0;
	const double radius = first.circles[i].Radius();
	const ON_BrepFace *cylinder = wall(*first.face, i);
	const ON_BrepFace *profile = wall(*second.face, i);
	double depth;
	ON_Brep end;
	if (!cylinder || !profile || second.circles[i].Center().DistanceTo(lip) > tol ||
	    fabs(radius - second.circles[i].Radius()) > radial_tol ||
	    !tube_depth(*cylinder, section, radius, tol, depth) ||
	    depth <= overlap + tol || (inner && depth >= outer_depth - tol) ||
	    !dome_wall(end, *profile, section, radius, overlap, inner, tol, radial_tol))
	    return false;
	if (!inner)
	    outer_depth = depth;

	// Rebuild the natural cylinder with the dome's seam longitude.
	// The bore meets the lip, the outside meets the equator.
	const int end_rim = open_rim(end);
	if (end_rim < 0)
	    return false;
	const ON_3dPoint center = inner ? lip : section.origin;
	ON_3dVector seam = end.m_E[end_rim].PointAtStart() - center;
	seam -= (seam * section.zaxis) * section.zaxis;
	const ON_Plane plane(center, seam, ON_CrossProduct(-section.zaxis, seam));
	const ON_Cylinder portion(ON_Circle(plane, radius),
	    inner ? depth - overlap : depth);
	ON_Brep barrel;
	if (!ON_BrepCylinder(portion, false, true, &barrel))
	    return false;
	const int barrel_rim = open_rim(barrel);
	if (barrel_rim < 0)
	    return false;
	if (inner)
	    barrel.Flip();
	const int first_edge = out.m_E.Count() + barrel_rim;
	out.Append(barrel);
	const int second_edge = out.m_E.Count() + end_rim;
	out.Append(end);
	if (!boolean_join_rims(out, out.m_E[first_edge], out.m_E[second_edge], radial_tol))
	    return false;
    }
    return out.Compact();
}

} // namespace tangent_caps


bool
brep_boolean_join_caps(ON_Brep &out, const ON_Brep &a, const ON_Brep &b,
    double tol, double radial_tol, double &gap_limit)
{
    gap_limit = tol;
    for (int i = 0; i < a.m_F.Count(); ++i) {
	const ON_BrepFace &left = a.m_F[i];
	BooleanCircularCap first;
	if (!boolean_circular_cap(left, first, tol))
	    continue;
	for (int j = 0; j < b.m_F.Count(); ++j) {
	    const ON_BrepFace &right = b.m_F[j];
	    BooleanCircularCap second;
	    if (left.LoopCount() != right.LoopCount() ||
		!boolean_circular_cap(right, second, tol) ||
		(first.plane.zaxis + second.plane.zaxis).Length() *
		    first.circles[0].Radius() > tol)
		continue;

	    // The cup has a lip, two walls and two back disks.  The
	    // dome has a lip and two walls ending at their poles.
	    if (left.LoopCount() == 2 &&
		std::max(a.m_F.Count(), b.m_F.Count()) == 5 &&
		std::min(a.m_F.Count(), b.m_F.Count()) == 3 &&
		a.IsSolid() && b.IsSolid()) {
		const bool cup_first = a.m_F.Count() > b.m_F.Count();
		if (tangent_caps::join(out, cup_first ? first : second,
			cup_first ? second : first, tol, radial_tol)) {
		    gap_limit = radial_tol;
		    return true;
		}
		out.Destroy();
	    }

	    bool match = true;
	    for (int k = 0; k < left.LoopCount(); ++k) {
		const ON_Arc &x = first.circles[k], &y = second.circles[k];
		if (x.Center().DistanceTo(y.Center()) > tol ||
		    fabs(x.Radius() - y.Radius()) > tol ||
		    a.m_E[first.edges[k]].PointAtStart().DistanceTo(
			b.m_E[second.edges[k]].PointAtStart()) > tol)
		    match = false;
	    }
	    if (!match || !a.IsSolid() || !b.IsSolid() ||
		!boolean_supporting_cap(first, tol) ||
		!boolean_supporting_cap(second, tol))
		continue;

	    out.Append(a);
	    out.Append(b);
	    out.DeleteFace(out.m_F[a.m_F.Count() + j], false);
	    out.DeleteFace(out.m_F[i], false);
	    for (int k = 0; k < left.LoopCount(); ++k) {
		ON_BrepEdge &x = out.m_E[first.edges[k]];
		ON_BrepEdge &y = out.m_E[a.m_E.Count() + second.edges[k]];
		if (!boolean_join_rims(out, x, y, tol))
		    return false;
	    }
	    return out.Compact();
	}
    }
    return false;
}
