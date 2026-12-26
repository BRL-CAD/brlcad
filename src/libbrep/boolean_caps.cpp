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
#include <map>
#include <memory>
#include <set>
#include <utility>
#include <vector>

#include "affine_surface.h"
#include "boolean_caps.h"
#include "boolean_loop.h"
#include "boolean_section.h"
#include "boolean_source.h"
#include "boolean_topology.h"


bool
brep_boolean_complete_ring_torus(const ON_Brep &solid, ON_Torus &ring)
{
    if (solid.m_F.Count() != 1 || !solid.IsSurface() || !solid.IsSolid())
	return false;
    const ON_RevSurface *surface = ON_RevSurface::Cast(solid.m_F[0].SurfaceOf());
    return surface && ON_ArcCurve::Cast(surface->m_curve) && surface->IsTorus(&ring) &&
	ring.IsValid() && ring.MajorRadius() > ring.MinorRadius();
}


// Use the exact rim on both sides. Mapping Euclidean control points
// alone drops the rational weights and enlarges the hole between knots.
static bool
attach_planar_rim(ON_Brep &out, ON_BrepFace &cap, ON_BrepEdge &rim,
    ON_BrepLoop::TYPE type, const ON_Plane &plane, const AffinePlanarSurface &map, double tol)
{
    if (rim.TrimCount() != 1 || !rim.IsClosed())
	return false;
    std::unique_ptr<ON_Curve> trim(affine_planar_parameter_curve(rim, plane, map, tol));
    const ON_BrepTrim &side = *rim.Trim(0);
    const bool reverse = (side.m_bRev3d != side.Face()->m_bRev) == cap.m_bRev;
    if (!trim || (reverse && !trim->Reverse()))
	return false;
    ON_BrepLoop &loop = out.NewLoop(type, cap);
    out.NewTrim(rim, reverse, loop, out.AddTrimCurve(trim.release()));
    return true;
}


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

    bool spherical(double tol) const
    {
	ON_Arc profile;
	return fabs(radial_radius - axial_radius) <= tol &&
	    surface->m_curve->IsArc(nullptr, &profile, tol) &&
	    profile.Center().DistanceTo(center) <= tol;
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
// same cylinder. The local X direction points to each rim seam.
static bool
capped_cylinder(const ON_Brep &cutter, ON_Cylinder &cylinder,
    std::vector<ON_Plane> &planes, double tol)
{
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
    if (!wall || planes.size() != 2 || !cutter.IsSolid() || !cylinder.IsValid())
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
	planes[0].zaxis * planes[1].zaxis < 0.0;
}


enum class BoundaryType { Capped, Outer, Inner, Recess };

static bool
clip_boundary(ON_Brep &out, const Boundary &shape, const ON_Plane &plane,
    BoundaryType type, double tol)
{
    const bool cap = type == BoundaryType::Capped;
    std::unique_ptr<ON_RevSurface> surface;
    // For a spherical recess the rim crossings determine the seam.
    // Construct its circular meridian in that frame directly, avoiding
    // a tiny rational span between the equator and the clipping plane.
    const bool recess = type == BoundaryType::Recess;
    if (shape.axial(plane.zaxis, tol) && !(recess && shape.spherical(tol))) {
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
    const bool outward = (sense > 0.0) != part.m_F[0].m_bRev;
    if (outward == (type == BoundaryType::Inner || recess))
	part.Flip();
    out.Append(part);
    return true;
}


static bool
close_annulus(ON_Brep &out, double tol)
{
    ON_BrepFace &cap = out.m_F[1];
    ON_Plane plane;
    AffinePlanarSurface map;
    if (!cap.IsPlanar(&plane, tol) ||
	!affine_planar_surface_mapping(cap.SurfaceOf(), map, tol))
	return false;
    for (int i = 0; i < out.m_E.Count(); ++i) {
	ON_BrepEdge &rim = out.m_E[i];
	if (rim.TrimCount() != 1 || !rim.IsClosed())
	    continue;
	return attach_planar_rim(out, cap, rim, ON_BrepLoop::inner, plane, map, tol);
    }
    return false;
}

} // namespace spheroid_clip


// A cylinder ending on the axis of an equal perpendicular cylinder
// meets the wall at both ends of a diameter of its cap. The two
// bisector sections turn there. Put the periodic seam at a turn
// so the rim and wall split at the same vertex on both charts.
std::unique_ptr<ON_Brep>
brep_boolean_align_cylinder_end(const ON_Brep &full, const ON_Brep &peer, double tol)
{
    ON_Cylinder cylinder;
    std::vector<ON_Plane> ends;
    if (!spheroid_clip::capped_cylinder(full, cylinder, ends, tol))
	return nullptr;
    const double radius = cylinder.circle.radius;
    for (int i = 0; i < peer.m_F.Count(); ++i) {
	const ON_Surface *side = peer.m_F[i].SurfaceOf();
	ON_Cylinder wall;
	if (!side || !side->IsClosed(0) || !side->IsCylinder(&wall, tol) ||
	    !wall.IsValid() || fabs(wall.circle.radius - radius) > tol ||
	    radius * fabs(cylinder.Axis() * wall.Axis()) > tol)
	    continue;

	// Both branches must reach the rim. Two cylinders that
	// end together have only one branch on each side.
	const double u = side->Domain(0).Min();
	const ON_Interval height = side->Domain(1);
	const ON_3dPoint start = side->PointAt(u, height.Min());
	const ON_3dPoint finish = side->PointAt(u, height.Max());
	for (const auto &end : ends) {
	    const double a = (end.origin - start) * wall.Axis();
	    const double b = (end.origin - finish) * wall.Axis();
	    if (std::min(a, b) >= -tol || std::max(a, b) <= tol ||
		ON_CrossProduct(end.origin - wall.Center(), wall.Axis()).Length() > tol)
		continue;
	    ON_3dVector radial = ON_CrossProduct(end.zaxis, wall.Axis());
	    if (!radial.Unitize())
		continue;
	    // Choose the nearer end of the diameter. For a quarter turn
	    // use the cap orientation so roundoff cannot switch ends.
	    if (radius * fabs(radial * end.xaxis) <= tol)
		radial = end.yaxis;
	    else if (radial * end.xaxis < 0.0)
		radial = -radial;
	    if (radius * (radial - end.xaxis).Length() <= tol)
		return nullptr;
	    std::unique_ptr<ON_Brep> aligned(new ON_Brep);
	    brep_boolean_append(*aligned, full);
	    if (!aligned->Rotate(radial * end.yaxis, radial * end.xaxis,
		    end.zaxis, end.origin) || !aligned->IsValid() || !aligned->IsSolid())
		return nullptr;
	    return aligned;
	}
    }
    return nullptr;
}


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


// The unmatched section may be on the cap or a neighboring face.
// Look for a natural cylinder end tangent to the sphere all the way
// around the equator. The axial seam supplies a common vertex even
// if earlier cuts have divided the rim into several arcs.
static bool
sphere_rim_frame(ON_Plane &frame, const BrepSpheroid &shape, const ON_Brep &peer, double tol)
{
    for (int i = 0; i < peer.m_F.Count(); ++i) {
	const ON_Surface *side = peer.m_F[i].SurfaceOf();
	ON_Cylinder wall;
	if (!side || !side->IsCylinder(&wall, tol) || !wall.IsValid() ||
	    fabs(wall.circle.radius - shape.radial_radius) > tol)
	    continue;
	const ON_3dVector axis = wall.Axis();
	if (ON_CrossProduct(shape.center - wall.Center(), axis).Length() > tol)
	    continue;
	const bool closed_u = side->IsClosed(0);
	if (!closed_u && !side->IsClosed(1))
	    continue;
	const int height = closed_u ? 1 : 0;
	ON_2dPoint uv(side->Domain(0).Min(), side->Domain(1).Min());
	const ON_3dPoint first = side->PointAt(uv.x, uv.y);
	uv[height] = side->Domain(height).Max();
	const ON_3dPoint last = side->PointAt(uv.x, uv.y);
	const double a = (first - shape.center) * axis;
	const double b = (last - shape.center) * axis;
	const bool at_start = fabs(a) <= tol;
	if (at_start == (fabs(b) <= tol))
	    continue;
	const ON_3dVector radial = (at_start ? first : last) - shape.center;
	if (fabs(radial.Length() - shape.radial_radius) > tol)
	    continue;
	const ON_3dVector inward = (at_start ? b : a) > 0.0 ? axis : -axis;
	frame = ON_Plane(shape.center, radial, ON_CrossProduct(inward, radial));
	return frame.IsValid();
    }
    return false;
}


bool
brep_boolean_reorient_sphere(ON_Brep &out, const ON_Brep &body,
    const ON_BrepFace &peer, double roundoff, bool align_rim)
{
    // A complete outward sphere has no trim-dependent choice of seam.
    // Require a circular meridian at coordinate precision before changing
    // the frame. An ellipsoid cannot be reoriented this way.
    spheroid_clip::Boundary shape, inner;
    if (body.m_F.Count() != 1 || !spheroid_clip::boundaries(body, shape, inner, roundoff) ||
	!shape.spherical(roundoff))
	return false;

    ON_Sphere sphere(shape.center, shape.radial_radius);
    if (align_rim) {
	if (!sphere_rim_frame(sphere.plane, shape, *peer.Brep(), roundoff))
	    return false;
    } else {
	// The original seam can graze the section where the sphere meets
	// the cylinder along a generator. Face the seam radially outward
	// and keep the poles away from the generator.
	ON_Cylinder cylinder;
	if (!peer.IsCylinder(&cylinder, roundoff) || !cylinder.IsValid())
	    return false;
	const ON_3dVector axis = cylinder.Axis();
	ON_3dVector radial = shape.center - cylinder.circle.Center();
	radial -= axis * (axis * radial);
	if (!radial.Unitize())
	    return false;
	sphere.plane = ON_Plane(shape.center, radial, axis);
    }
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
	// The infinite cylinder must contain the entire spheroid.
	ON_Cylinder cylinder;
	if (!capped_cylinder(cutter, cylinder, planes, tol) ||
	    ON_CrossProduct(outer.center - cylinder.Center(), cylinder.Axis()).Length() +
		std::max(outer.axial_radius, outer.radial_radius) > cylinder.circle.radius + tol)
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
    if (!clip_boundary(out, outer, *section, BoundaryType::Capped, tol))
	return false;
    return !inner.surface ||
	(clip_boundary(out, inner, *section, BoundaryType::Inner, tol) &&
	    close_annulus(out, tol));
}


// Whole circular caps are an interface only if the solids stay on
// opposite sides of their plane.  Coincident trims alone do not imply
// this, e.g. when a second lobe overlaps behind the cap.
bool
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
boolean_supporting_cap(const BooleanCircularCap &cap, double tol, double other_limit)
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
		cap.plane.zaxis, wall ? tol : other_limit))
	    return false;
    }
    return true;
}


static bool
attach_peer(ON_Brep &out, ON_BrepEdge &x, ON_BrepEdge &y, bool reversed)
{
    if (x.TrimCount() != 1 || y.TrimCount() != 1)
	return false;
    ON_BrepTrim &peer = *y.Trim(0);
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


// A closed edge has the same vertex at either end.  Use its tangent
// to carry the other trim's sense across the join.
static bool
boolean_join_rims(ON_Brep &out, ON_BrepEdge &x, ON_BrepEdge &y, double tol)
{
    if (x.TrimCount() != 1 || y.TrimCount() != 1 ||
	!x.IsClosed() || !y.IsClosed() ||
	!combine_boolean_vertices(out, x.m_vi[0], y.m_vi[0], tol))
	return false;
    const bool reversed = x.TangentAt(x.Domain().Min()) *
	y.TangentAt(y.Domain().Min()) < 0.0;
    return attach_peer(out, x, y, reversed);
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


// A natural cylinder must have a full circle at the other end,
// concentric with the section. A seam cannot supply that circle.
static const ON_BrepEdge *
opposite_rim(const ON_BrepFace &side, int front, const ON_Plane &section,
    double radius, double tol, double &depth)
{
    ON_Cylinder cylinder;
    if (!side.IsCylinder(&cylinder, tol) ||
	fabs(cylinder.circle.radius - radius) > tol ||
	ON_CrossProduct(cylinder.Axis(), section.zaxis).Length() * radius > tol)
	return nullptr;
    const ON_BrepLoop &boundary = *side.OuterLoop();
    for (int i = 0; i < boundary.TrimCount(); ++i) {
	const ON_BrepEdge *edge = boundary.Trim(i)->Edge();
	if (!edge || edge->m_edge_index == front || !edge->IsClosed() ||
	    edge->TrimCount() != 2)
	    continue;
	ON_Arc circle;
	if (!edge->IsArc(nullptr, &circle, tol) || !circle.IsCircle() ||
	    fabs(circle.Radius() - radius) > tol ||
	    ON_CrossProduct(circle.plane.Normal(), section.zaxis).Length() * radius > tol)
	    return nullptr;
	depth = -section.DistanceTo(circle.Center());
	if (depth > tol &&
	    (section.origin - depth * section.zaxis).DistanceTo(circle.Center()) <= tol)
	    return edge;
    }
    return nullptr;
}


// A bore running through the back needs different topology.
static bool
tube_depth(const ON_BrepFace &side, int front, const ON_Plane &section,
    double radius, double tol, double &depth)
{
    const ON_BrepEdge *edge = opposite_rim(side, front, section, radius, tol, depth);
    if (!edge)
	return false;
    const ON_BrepFace *end = edge->Trim(0)->Face();
    if (end == &side)
	end = edge->Trim(1)->Face();
    BooleanCircularCap disk;
    return end && end->LoopCount() == 1 && boolean_circular_cap(*end, disk, tol);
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
	    !tube_depth(*cylinder, first.edges[i], section, radius, tol, depth) ||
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


// If a ring lies strictly between the walls of a tube at its end
// plane, the tube contains the inward half of the torus. The two
// remaining planar strips may each be thinner than the intersection
// tolerance. Keep their four distinct circles as natural edges.
static bool
join_ring(ON_Brep &out, const ON_Brep &body, const ON_Brep &torus,
    const ON_Torus &ring, double tol)
{
    const double major = ring.MajorRadius(), minor = ring.MinorRadius();
    const ON_3dPoint center = ring.Center();
    if (!body.IsSolid() || !torus.m_F[0].IsClosed(0) || !torus.m_F[0].IsClosed(1))
	return false;

    for (int i = 0; i < body.m_F.Count(); ++i) {
	const ON_BrepFace &face = body.m_F[i];
	BooleanCircularCap cap;
	if (face.LoopCount() != 2 || !boolean_circular_cap(face, cap, tol))
	    continue;
	const ON_3dVector axis = cap.plane.zaxis;
	if (cap.circles[0].Center().DistanceTo(center) > tol ||
	    cap.circles[1].Center().DistanceTo(center) > tol ||
	    ON_CrossProduct(axis, ring.Axis()).Length() * (major + minor) > tol ||
	    cap.circles[0].Radius() <= major + minor + tol ||
	    cap.circles[1].Radius() >= major - minor - tol ||
	    !boolean_supporting_cap(cap, tol, -minor - tol))
	    continue;

	// No other face reaches the band. Both incident walls must
	// stay cylindrical throughout it, including the bore.
	for (int k : {0, 1}) {
	    const ON_BrepFace *side = wall(face, k);
	    ON_Cylinder cylinder;
	    if (!side || !side->IsCylinder(&cylinder, tol) || !cylinder.IsValid() ||
		ON_CrossProduct(axis, cylinder.Axis()).Length() * (major + minor) > tol)
		return false;
	}

	const ON_3dVector radial = cap.plane.xaxis;
	const ON_Plane section(center + major * radial, radial, axis);
	ON_RevSurface *surface = new ON_RevSurface;
	surface->m_angle.Set(0.0, 2.0 * ON_PI);
	surface->m_t = surface->m_angle;
	surface->m_axis = ON_Line(center, center + axis);
	surface->m_curve = new ON_ArcCurve(ON_Arc(section, minor, ON_PI));
	ON_Brep top;
	const bool built = ON_BrepRevSurface(surface, false, false, &top) != nullptr;
	delete surface;
	if (!built || top.m_F.Count() != 1)
	    return false;
	copy_boolean_face_source(top.m_F[0], torus.m_F[0]);

	int rims[2] = {-1, -1};
	for (int k = 0; k < top.m_E.Count(); ++k) {
	    const ON_BrepEdge &edge = top.m_E[k];
	    if (edge.TrimCount() == 1 && edge.IsClosed()) {
		const int inner = edge.PointAtStart().DistanceTo(center) < major ? 1 : 0;
		rims[inner] = body.m_E.Count() + k;
	    }
	}
	AffinePlanarSurface map;
	ON_Plane plane;
	if (rims[0] < 0 || rims[1] < 0 || !face.IsPlanar(&plane, tol) ||
	    !affine_planar_surface_mapping(face.SurfaceOf(), map, tol))
	    return false;
	out.Append(body);
	out.Append(top);
	out.DeleteFace(out.m_F[i], false);
	for (int k : {0, 1}) {
	    ON_BrepFace &strip = out.NewFace(face.m_si);
	    strip.m_bRev = face.m_bRev;
	    copy_boolean_face_source(strip, face);
	    const int outer = k ? rims[k] : cap.edges[k];
	    const int inner = k ? cap.edges[k] : rims[k];
	    if (!attach_planar_rim(out, strip, out.m_E[outer], ON_BrepLoop::outer, plane, map, tol) ||
		!attach_planar_rim(out, strip, out.m_E[inner], ON_BrepLoop::inner, plane, map, tol))
		return false;
	}
	return out.Compact();
    }
    return false;
}


// A disk covered by a coaxial spheroid leaves just one exposed ring,
// on the side toward the base. Near tangency, a tiny radial difference
// moves the ring much farther along the axis. Solve for its station
// before trimming either surface.
static bool
join_spheroid(ON_Brep &out, const ON_Brep &body, const ON_Brep &dome, double tol)
{
    using namespace spheroid_clip;
    Boundary shape, inner;
    if (body.m_F.Count() < 3 || !boundaries(dome, shape, inner, tol) || !body.IsSolid())
	return false;

    for (int i = 0; i < body.m_F.Count(); ++i) {
	const ON_BrepFace &cap = body.m_F[i];
	BooleanCircularCap disk;
	if (cap.LoopCount() != 1 || !boolean_circular_cap(cap, disk, tol))
	    continue;
	const double radius = disk.circles[0].Radius();
	const ON_3dVector axis = disk.plane.zaxis;
	const double offset = disk.plane.DistanceTo(shape.center);
	const double delta = shape.radial_radius - radius;
	if (delta < -tol ||
	    (shape.center - offset * axis).DistanceTo(disk.circles[0].Center()) > tol ||
	    (!shape.axial(axis, tol) && !shape.spherical(tol)))
	    continue;
	const double cut = shape.axial_radius * std::sqrt(std::max(0.0, delta) *
	    (shape.radial_radius + radius)) / shape.radial_radius;
	if (fabs(offset) > cut + tol)
	    continue;

	// The far pole may touch the base from inside the cylinder.
	// No other surface may extend past that pole into the dome.
	const ON_BrepFace *side = wall(cap, 0);
	ON_Plane section(disk.plane);
	section.SetOrigin(shape.center);
	double depth;
	const ON_BrepEdge *base = side ? opposite_rim(*side, disk.edges[0],
		section, radius, tol, depth) : nullptr;
	const double pole = offset - shape.axial_radius;
	if (!base || depth < shape.axial_radius - tol || depth <= cut + tol ||
	    !boolean_supporting_cap(disk, tol, std::min(-tol, pole + tol)))
	    continue;

	section.SetOrigin(shape.center - cut * axis);
	ON_Brep end;
	if (!clip_boundary(end, shape, section, BoundaryType::Outer, tol))
	    return false;
	const int rim = open_rim(end);
	if (rim < 0)
	    return false;

	// The existing base vertex fixes the longitude of both new
	// seams. Only the two surfaces of revolution may be rotated.
	const ON_3dPoint center = shape.center - depth * axis;
	ON_3dVector seam = base->PointAtStart() - center;
	ON_3dVector radial = end.m_E[rim].PointAtStart() - section.origin;
	if (!seam.Unitize() || !radial.Unitize() ||
	    !end.Rotate(ON_CrossProduct(radial, seam) * axis, radial * seam,
		axis, section.origin))
	    return false;
	const ON_Plane plane(center, seam, ON_CrossProduct(axis, seam));
	ON_Brep barrel;
	if (!ON_BrepCylinder(ON_Cylinder(ON_Circle(plane, radius), depth - cut),
		false, false, &barrel))
	    return false;

	out.Append(body);
	// Retire the old seam and cap ring with their last trim. The
	// base ring is still incident on the rest of the body.
	out.DeleteFace(out.m_F[i], true);
	out.DeleteFace(out.m_F[side->m_face_index], true);
	const int first = out.m_E.Count();
	out.Append(barrel);
	const int last = out.m_E.Count();
	out.Append(end);
	for (int j = first; j < last; ++j) {
	    ON_BrepEdge &edge = out.m_E[j];
	    if (edge.TrimCount() != 1)
		continue;
	    const int peer = section.DistanceTo(edge.PointAtStart()) < -tol ?
		base->m_edge_index : last + rim;
	    if (!boolean_join_rims(out, out.m_E[peer], edge, tol))
		return false;
	}
	return out.Compact();
    }
    return false;
}

} // namespace tangent_caps


// When two supporting polygons meet, the union retains the parts of
// each cap outside the other. With two transverse crossings these are
// two simple loops. Split the existing edges at the shared vertices
// and exchange the interior chains, keeping every adjacent wall.
namespace polygon_contact {

struct Crossing {
    int side[2];
    bool entering[2];
    ON_3dPoint point;
    int vertex;
};


// A supporting surface can extend through the other solid. Bound the
// whole trimmed face by the control hull over its outer UV rectangle.
// An edge or vertex test alone would miss a curved face bulging past it.
static bool
behind(const ON_BrepFace &face, const ON_Plane &plane, double limit)
{
    const ON_Surface *surface = face.SurfaceOf();
    if (boolean_surface_in_halfspace(surface, plane.origin, plane.zaxis, limit))
	return true;

    const ON_BrepLoop *loop = face.OuterLoop();
    if (!loop)
	return false;
    ON_BoundingBox bounds;
    for (int i = 0; i < loop->TrimCount(); ++i) {
	if (!loop->Trim(i)->GetBoundingBox(bounds, true))
	    return false;
    }
    // A surface of revolution can change its parameterization on
    // conversion. Restrict the native surface before taking the hull.
    ON_NurbsSurface patch;
    std::unique_ptr<ON_Surface> native;
    if (ON_RevSurface::Cast(surface)) {
	native.reset(surface->DuplicateSurface());
	if (!native)
	    return false;
    } else if (surface->GetNurbForm(patch) != 1) {
	return false;
    }
    ON_Surface &bounded = native ? *native : patch;
    for (int axis = 0; axis < 2; ++axis) {
	const ON_Interval span(bounds.m_min[axis], bounds.m_max[axis]);
	if (!span.IsIncreasing() || !bounded.Trim(axis, span))
	    return false;
    }
    if (native && native->GetNurbForm(patch) <= 0)
	return false;
    return boolean_surface_in_halfspace(&patch, plane.origin, plane.zaxis, limit);
}


static bool
supporting(const ON_BrepFace &cap, const ON_Plane &plane, double tol)
{
    const ON_Brep &solid = *cap.Brep();
    std::set<int> incident;
    for (int j = 0; j < cap.LoopCount(); ++j) {
	const auto &rim = *cap.Loop(j);
	for (int i = 0; i < rim.TrimCount(); ++i) {
	    const auto &trim = *rim.Trim(i);
	    const auto *edge = trim.Edge();
	    if (!edge || edge->TrimCount() != 2)
		return false;
	    const auto *mate = edge->Trim(edge->Trim(0) == &trim ? 1 : 0);
	    if (!mate || mate->Face() == &cap)
		return false;
	    incident.insert(mate->FaceIndexOf());
	}
    }
    ON_Plane opposite(plane);
    opposite.Flip();
    for (int i = 0; i < solid.m_F.Count(); ++i) {
	if (i == cap.m_face_index)
	    continue;
	const ON_BrepFace &face = solid.m_F[i];
	const bool wall = incident.count(i);
	if (!behind(face, plane, wall ? tol : -tol) ||
	    (wall && behind(face, opposite, tol)))
	    return false;
    }
    return true;
}


// Bound the error of replacing a fitted ruling by its chord during
// crossing detection. Monotone projections of positive-weight controls
// exclude a return along the chord. The original curves are retained.
static bool
ruling(const ON_Curve &curve, const AffinePlanarSurface *map, double &error)
{
    if (curve.Degree() == 1 && curve.SpanCount() == 1)
	return true;
    ON_NurbsCurve n;
    if (curve.GetNurbForm(n) != 1)
	return false;
    const auto lift = [map](const ON_3dPoint &p) {
	return map ? map->PointAt(ON_2dPoint(p)) : p;
    };
    const ON_Line chord(lift(n.PointAtStart()), lift(n.PointAtEnd()));
    double previous = 0.0;
    const double limit = ON_SQRT_EPSILON * chord.Length();
    for (int i = 1; i < n.CVCount(); ++i) {
	ON_3dPoint p;
	double fraction;
	if (!(n.Weight(i) > 0.0) || !n.GetCV(i, p) || !p.IsValid() ||
	    !chord.ClosestPointTo(lift(p), &fraction) || fraction < previous)
	    return false;
	previous = fraction;
	const double deviation = chord.PointAt(fraction).DistanceTo(lift(p));
	if (!(deviation <= limit))
	    return false;
	error = std::max(error, deviation);
    }
    return n.Weight(0) > 0.0;
}


struct Polygon {
    int face;
    AffinePlanarSurface map;
    ON_Plane plane;
    std::vector<ON_3dPoint> points;
    double error = 0.0;

    bool load(const ON_BrepFace &cap, double tol, bool fitted = false)
    {
	const ON_BrepLoop *rim = cap.OuterLoop();
	if (!rim || cap.LoopCount() != 1 || rim->TrimCount() < 3 ||
	    cap.Degree(0) != 1 || cap.Degree(1) != 1 ||
	    !affine_planar_surface_mapping(cap.SurfaceOf(), map, tol))
	    return false;
	face = cap.m_face_index;
	plane = ON_Plane(map.m_southwest, map.m_u_direction, map.m_v_direction);
	if (!plane.IsValid())
	    return false;
	if (cap.m_bRev)
	    plane.Flip();
	double corner_error = 0.0;
	for (int i = 0; i < rim->TrimCount(); ++i) {
	    const ON_BrepTrim &trim = *rim->Trim(i);
	    const ON_BrepEdge *edge = trim.Edge();
	    if (!edge || edge->TrimCount() != 2)
		return false;
	    if (fitted) {
		if (!ruling(*edge, nullptr, error) || !ruling(trim, &map, error))
		    return false;
		// A 3D vertex may have inherited a small gap from the
		// adjacent wall. The cap trim defines the planar contour.
		const ON_3dPoint point = boolean_lifted_trim_endpoint(trim, false);
		const auto *prev = rim->Trim(i ? i - 1 : rim->TrimCount() - 1);
		const ON_3dPoint last = boolean_lifted_trim_endpoint(*prev, true);
		if (!prev->Edge() || !point.IsValid() || !last.IsValid())
		    return false;
		const double corner = std::max({point.DistanceTo(last),
		    point.DistanceTo(boolean_trim_edge_endpoint(trim, *edge, false)),
		    point.DistanceTo(boolean_trim_edge_endpoint(*prev, *prev->Edge(), true))});
		corner_error = std::max(corner_error, corner);
		points.push_back(point);
	    } else {
		if (edge->Degree() != 1 || edge->SpanCount() != 1 ||
		    trim.Degree() != 1 || trim.SpanCount() != 1)
		    return false;
		points.push_back(trim.Vertex(0)->Point());
	    }
	}
	error += corner_error;
	return true;
    }

    // Both contours have to describe the same plane at coordinate
    // precision. In particular a very shallow wedge is not a contact.
    bool on_plane(const ON_Plane &support, double tol) const
    {
	for (const auto &p : points) {
	    if (fabs(plane.DistanceTo(p)) > tol || fabs(support.DistanceTo(p)) > tol)
		return false;
	}
	return true;
    }
};


static bool
crossings(const Polygon &a, const Polygon &b, Crossing (&hits)[2], double tol)
{
    int count = 0;
    bool narrow = false;
    // An uncertain corner must not turn a shared run or a near
    // miss into two proper crossings. Check the contact points
    // themselves on the original curves at coordinate precision.
    const double clearance = tol + a.error + b.error;
    for (size_t i = 0; i < a.points.size(); ++i) {
	const ON_Line left(a.points[i], a.points[(i + 1) % a.points.size()]);
	const ON_3dVector u = left.Direction();
	const ON_BoundingBox bounds = left.BoundingBox();
	for (size_t j = 0; j < b.points.size(); ++j) {
	    const ON_Line right(b.points[j], b.points[(j + 1) % b.points.size()]);
	    if (bounds.MinimumDistanceTo(right.BoundingBox()) > clearance)
		continue;
	    // The two crossing chains are ambiguous at a vertex or a
	    // shared run. Leave those to the general arrangement.
	    const double end_gap = std::min({left.MinimumDistanceTo(right.from),
		left.MinimumDistanceTo(right.to), right.MinimumDistanceTo(left.from),
		right.MinimumDistanceTo(left.to)});
	    if (end_gap <= clearance)
		return false;
	    const ON_3dVector v = right.Direction();
	    const ON_3dVector n = ON_CrossProduct(u, v);
	    const double det = n * a.plane.zaxis;
	    if (fabs(det) <= tol * std::max(u.Length(), v.Length()))
		continue;
	    const ON_3dVector d = right.from - left.from;
	    const double s = ON_CrossProduct(d, v) * a.plane.zaxis / det;
	    const double t = ON_CrossProduct(d, u) * a.plane.zaxis / det;
	    if (s <= 0.0 || s >= 1.0 || t <= 0.0 || t >= 1.0)
		continue;
	    if (count >= 2 || left.PointAt(s).DistanceTo(right.PointAt(t)) > tol)
		return false;
	    narrow |= end_gap < BN_TOL_DIST;
	    Crossing &hit = hits[count++];
	    hit.side[0] = static_cast<int>(i);
	    hit.side[1] = static_cast<int>(j);
	    hit.point = left.PointAt(s);
	    hit.entering[0] = n * ON_CrossProduct(b.map.m_u_direction, b.map.m_v_direction) < 0.0;
	    hit.entering[1] = n * ON_CrossProduct(a.map.m_u_direction, a.map.m_v_direction) > 0.0;
	}
    }
    if (!narrow || count != 2)
	return false;
    for (int side = 0; side < 2; ++side) {
	if (hits[0].side[side] == hits[1].side[side] ||
	    hits[0].entering[side] == hits[1].entering[side])
	    return false;
    }
    return true;
}


// The cap loop has been removed. Subdivide the remaining wall trim
// at the same fraction, in its own direction, and retain its place
// in the loop. NewTrim can invalidate all references into m_T.
static bool
split_wall(ON_Brep &out, int edge_index, int start, double fraction, int vertex,
    int &before, int &after)
{
    const ON_BrepEdge &edge = out.m_E[edge_index];
    if (edge.TrimCount() != 1)
	return false;
    ON_BrepTrim &mate = *edge.Trim(0);
    ON_BrepLoop &loop = *mate.Loop();
    const int pos = loop.m_ti.Search(mate.m_trim_index);
    ON_NurbsCurve wall;
    if (pos < 0 || mate.GetNurbForm(wall) != 1 || wall.Degree() != 1 ||
	wall.SpanCount() != 1 || wall.IsRational())
	return false;
    const bool reverse = mate.m_vi[0] != start;
    const int v[] = {mate.m_vi[0], vertex, mate.m_vi[1]};
    const double t = mate.Domain().ParameterAt(reverse ? 1.0 - fraction : fraction);
    const ON_2dPoint uv[] = {mate.PointAtStart(), mate.PointAt(t), mate.PointAtEnd()};
    out.DeleteTrim(mate, false);
    out.DeleteEdge(out.m_E[edge_index], false);
    int pieces[2];
    for (int i = 0; i < 2; ++i) {
	ON_BrepVertex &a = out.m_V[v[i]];
	ON_BrepVertex &b = out.m_V[v[i+1]];
	const int c3 = out.AddEdgeCurve(new ON_LineCurve(a.Point(), b.Point()));
	ON_BrepEdge &piece = out.NewEdge(a, b, c3);
	const int c2 = out.AddTrimCurve(new ON_LineCurve(uv[i], uv[i+1]));
	ON_BrepTrim &trim = out.NewTrim(piece, false, loop, c2);
	trim.m_type = ON_BrepTrim::mated;
	loop.m_ti.Remove();
	loop.m_ti.Insert(pos + i, trim.m_trim_index);
	pieces[i] = piece.m_edge_index;
    }
    before = pieces[reverse ? 1 : 0];
    after = pieces[reverse ? 0 : 1];
    return true;
}


using Chain = std::map<int, int>;

static bool
exchange(ON_Brep &out, const Polygon &cap, int side, const Crossing (&hits)[2],
    bool reverse, Chain (&loops)[2], double tol)
{
    ON_BrepLoop &rim = *out.m_F[cap.face].OuterLoop();
    std::vector<std::pair<int, int>> boundary;
    for (int i = 0; i < rim.TrimCount(); ++i)
	boundary.emplace_back(rim.Trim(i)->m_vi[0], rim.Trim(i)->m_ei);
    out.DeleteLoop(rim, false);

    // Follow the cap's own parameter-space traversal. The chain inside
    // the other polygon bounds its exposed patch, with reversed sense
    // if the two surface parameterizations have the same orientation.
    bool inside = !hits[0].entering[side];
    const auto add = [&](int from, int to, int edge) {
	const int start = inside && reverse ? to : from;
	return loops[inside ? 1 - side : side].emplace(start, edge).second;
    };
    const int count = static_cast<int>(boundary.size());
    for (int k = 0; k < count; ++k) {
	const int i = (hits[0].side[side] + k) % count;
	int from = boundary[i].first;
	int edge = boundary[i].second;
	for (const auto &hit : hits) {
	    if (hit.side[side] != i)
		continue;
	    int parts[2];
	    const int first = out.m_E[edge].m_vi[0] == from ? 0 : 1;
	    if (!brep_boolean_divide_rim(out, edge, hit.vertex, parts, tol) ||
		!add(from, hit.vertex, parts[first]))
		return false;
	    inside = !inside;
	    from = hit.vertex;
	    edge = parts[1 - first];
	}
	if (!add(from, boundary[(i + 1) % count].first, edge))
	    return false;
    }
    return true;
}


static bool
install_loop(ON_Brep &out, const Polygon &cap, Chain &chain, int start)
{
    ON_BrepLoop &loop = out.NewLoop(ON_BrepLoop::outer, out.m_F[cap.face]);
    int current = start;
    do {
	auto it = chain.find(current);
	if (it == chain.end())
	    return false;
	ON_BrepEdge &edge = out.m_E[it->second];
	const bool reverse = edge.m_vi[0] != current;
	const int next = edge.m_vi[reverse ? 0 : 1];
	ON_2dPoint p, q;
	if (edge.TrimCount() != 1 || (reverse && edge.m_vi[1] != current) ||
	    !cap.map.ParametersAt(out.m_V[current].Point(), p) ||
	    !cap.map.ParametersAt(out.m_V[next].Point(), q))
	    return false;
	std::unique_ptr<ON_Curve> trim;
	if (edge.Degree() == 1 && edge.SpanCount() == 1) {
	    trim.reset(new ON_LineCurve(p, q));
	} else {
	    trim.reset(affine_planar_parameter_curve(edge, cap.plane, cap.map, BN_TOL_DIST, false));
	    if (!trim || (reverse && !trim->Reverse()) ||
		!trim->SetStartPoint(p) || !trim->SetEndPoint(q))
		return false;
	}
	const int c2 = out.AddTrimCurve(trim.release());
	out.NewTrim(edge, reverse, loop, c2).m_type = ON_BrepTrim::mated;
	current = next;
	chain.erase(it);
    } while (current != start);
    return true;
}


static bool
install(ON_Brep &out, const Polygon &cap, Chain &chain)
{
    return !chain.empty() && install_loop(out, cap, chain, chain.begin()->first) && chain.empty();
}


// A cap can be covered by several patches with a common supporting
// plane. Their rims already describe the cuts on both solids. Keep
// those edges, including fitted sections of curved walls, and split
// only the straight edges of the receiving polygon.
struct RimEdge {
    int from, to, edge;
};

using Corners = std::map<int, double>;

// The only latitude at a rim vertex is the disagreement already
// present between that point and its incident surface trims.
static bool
rim_corners(const ON_BrepFace &face, Corners &corners)
{
    const auto *loop = face.OuterLoop();
    if (!loop || face.LoopCount() != 1)
	return false;
    for (int i = 0; i < loop->TrimCount(); ++i) {
	const auto *edge = loop->Trim(i)->Edge();
	if (!edge || edge->TrimCount() != 2 || edge->m_vi[0] == edge->m_vi[1])
	    return false;
	for (int j = 0; j < 2; ++j) {
	    const auto &trim = *edge->Trim(j);
	    for (int end = 0; end < 2; ++end) {
		const auto uv = trim.PointAt(trim.Domain()[end]);
		const auto p = trim.Face()->PointAt(uv.x, uv.y);
		const double gap = p.DistanceTo(trim.Vertex(end)->Point());
		if (!p.IsValid() || !(gap <= BN_TOL_DIST))
		    return false;
		double &error = corners[trim.m_vi[end]];
		error = std::max(error, gap);
	    }
	}
    }
    return true;
}


// Distance along a ruling has its extrema on the trimmed boundary.
// Check every model edge by its control hull. A rim may inherit
// the existing trim error of its corners. A general patch can bulge
// past all of its edges and needs the surface bound instead.
static bool
supported(const ON_BrepFace &face, const ON_Plane &plane,
    const Corners &corners, double tol)
{
    if (behind(face, plane, -tol))
	return true;
    const auto *surface = ON_NurbsSurface::Cast(face.SurfaceOf());
    if (!ON_PlaneSurface::Cast(face.SurfaceOf())) {
	if (!surface || (surface->CVCount(0) != 2 && surface->CVCount(1) != 2))
	    return false;
	if (surface->IsRational()) {
	    for (int i = 0; i < surface->CVCount(0); ++i)
		for (int j = 0; j < surface->CVCount(1); ++j)
		    if (!(surface->Weight(i, j) > 0.0))
			return false;
	}
    }
    for (int k = 0; k < face.LoopCount(); ++k) {
	const ON_BrepLoop &loop = *face.Loop(k);
	for (int i = 0; i < loop.TrimCount(); ++i) {
	    const auto *edge = loop.Trim(i)->Edge();
	    ON_NurbsCurve curve;
	    if (!edge || edge->GetNurbForm(curve) <= 0)
		return false;
	    const auto a = corners.find(edge->m_vi[0]);
	    const auto b = corners.find(edge->m_vi[1]);
	    const double error = a != corners.end() && b != corners.end() ?
		std::max(a->second, b->second) : 0.0;
	    for (int j = 0; j < curve.CVCount(); ++j) {
		ON_3dPoint p;
		if (!(curve.Weight(j) > 0.0) || !curve.GetCV(j, p) || !p.IsValid())
		    return false;
		const double distance = plane.DistanceTo(p);
		if (!j || j == curve.CVCount() - 1) {
		    const auto corner = j ? b : a;
		    if (corner == corners.end() ? distance >= -tol : distance > tol + corner->second)
			return false;
		} else if (distance > tol + error) {
		    return false;
		}
	    }
	}
    }
    return true;
}


// Use the trimmed boundary of ruled walls when their untrimmed
// control hulls extend beyond the common plane.
static bool
supports_rim(const ON_BrepFace &cap, const ON_Plane &plane, double tol)
{
    Corners corners;
    if (!rim_corners(cap, corners))
	return false;
    const auto &faces = cap.Brep()->m_F;
    for (int i = 0; i < faces.Count(); ++i)
	if (i != cap.m_face_index && !supported(faces[i], plane, corners, tol))
	    return false;
    return true;
}


static bool
join(ON_Brep &out, const ON_Brep &a, const ON_Brep &b, double tol, double &gap_limit)
{
    for (int i = 0; i < a.m_F.Count(); ++i) {
	const ON_BrepFace &left = a.m_F[i];
	Polygon first;
	if (!first.load(left, tol, true))
	    continue;
	const ON_BoundingBox bounds = left.BoundingBox();
	for (int j = 0; j < b.m_F.Count(); ++j) {
	    const ON_BrepFace &right = b.m_F[j];
	    Polygon second;
	    Crossing hits[2];
	    if (bounds.MinimumDistanceTo(right.BoundingBox()) > tol ||
		!second.load(right, tol, true) || first.plane.zaxis * second.plane.zaxis >= 0.0 ||
		!first.on_plane(second.plane, tol) || !second.on_plane(first.plane, tol) ||
		!crossings(first, second, hits, tol) || !a.IsSolid() || !b.IsSolid() ||
		(!supporting(left, first.plane, tol) && !supports_rim(left, first.plane, tol)) ||
		(!supporting(right, second.plane, tol) && !supports_rim(right, second.plane, tol)))
		continue;

	    // The join may inherit a gap from an earlier cut, but must
	    // not introduce one larger than the original error bound.
	    gap_limit = std::max(boolean_maximum_trim_gap(a), boolean_maximum_trim_gap(b)) + tol;
	    if (gap_limit > BN_TOL_DIST)
		return false;
	    out.Append(a);
	    second.face += out.m_F.Count();
	    out.Append(b);
	    for (auto &hit : hits)
		hit.vertex = out.NewVertex(hit.point, 0.0).m_vertex_index;
	    Chain loops[2];
	    const bool reverse = left.m_bRev != right.m_bRev;
	    return exchange(out, first, 0, hits, reverse, loops, tol) &&
		exchange(out, second, 1, hits, reverse, loops, tol) &&
		install(out, first, loops[0]) && install(out, second, loops[1]) &&
		out.Compact();
	}
    }
    return false;
}


// All four corners of the actual patch must be on the plane. Testing
// one point and a normal can mistake a shallow wedge for contact.
static bool
opposing(const ON_BrepFace &face, const ON_Plane &plane, double tol)
{
    AffinePlanarSurface map;
    if (face.Degree(0) != 1 || face.Degree(1) != 1 ||
	!affine_planar_surface_mapping(face.SurfaceOf(), map, tol))
	return false;
    ON_3dVector normal = ON_CrossProduct(map.m_u_direction, map.m_v_direction);
    if (face.m_bRev)
	normal.Reverse();
    if (!normal.Unitize() || normal * plane.zaxis >= 0.0)
	return false;
    for (int i = 0; i < 2; ++i)
	for (int j = 0; j < 2; ++j)
	    if (fabs(plane.DistanceTo(face.PointAt(map.m_u_domain[i], map.m_v_domain[j]))) > tol)
		return false;
    return true;
}


// A residual edge must stay inside a possibly concave polygon. For
// each side, separate its segment from the positive-weight control
// hull, allowing a common endpoint. If no side can be crossed, one
// interior point determines membership for the entire open edge.
static bool
inside(const ON_BrepEdge &edge, const Polygon &cap, double tol)
{
    ON_NurbsCurve curve;
    if (edge.GetNurbForm(curve) <= 0 || curve.CVCount() < 2)
	return false;
    const auto a = edge.Vertex(0)->Point(), b = edge.Vertex(1)->Point();
    std::vector<ON_3dPoint> points{a, b};
    for (int i = 1; i + 1 < curve.CVCount(); ++i) {
	ON_3dPoint p;
	if (!(curve.Weight(i) > 0.0) || !curve.GetCV(i, p) || !p.IsValid())
	    return false;
	points.push_back(p);
    }
    if (!curve.SetStartPoint(a) || !curve.SetEndPoint(b))
	return false;
    const ON_3dPoint mid = curve.PointAt(curve.Domain().Mid());
    bool odd = false;
    ON_3dPoint from = cap.points.back();
    for (const auto &to : cap.points) {
	const auto side = to - from;
	const auto x = (from - mid) * cap.plane.xaxis;
	const auto y = (from - mid) * cap.plane.yaxis;
	const auto h = (to - mid) * cap.plane.yaxis;
	if ((y > 0.0) != (h > 0.0) && x - y * (side * cap.plane.xaxis) / (h - y) > 0.0)
	    odd = !odd;
	const auto separated = [&](ON_3dVector axis, bool allow_touch) {
	    if (!axis.Unitize())
		return false;
	    const double limit = std::max(0.0, axis * side);
	    bool strict = false;
	    for (size_t i = 0; i < points.size(); ++i) {
		const double distance = (points[i] - from) * axis - limit;
		if (distance > tol)
		    strict = true;
		else if (!allow_touch || distance < -tol || i >= 2)
		    return false;
	    }
	    return strict;
	};
	const ON_3dVector n = ON_CrossProduct(side, cap.plane.zaxis);
	const ON_3dVector m = ON_CrossProduct(b - a, cap.plane.zaxis);
	if (!separated(n, true) && !separated(-n, true) && !separated(side, false) &&
	    !separated(-side, false) && !separated(m, false) && !separated(-m, false))
	    return false;
	from = to;
    }
    return odd;
}


// Move a corner onto the receiving rim only within its measured error.
// A moved corner also needs the independent plane check in join_patch.
// Splitting in increasing order leaves each unprocessed interval intact.
static bool
subdivide(ON_Brep &out, const std::vector<RimEdge> &rim, std::vector<RimEdge> &cuts,
    const Corners &corners, Chain &chain, std::set<int> &moved, double tol)
{
    std::map<int, int> aliases;
    for (const auto &cut : cuts) {
	for (const auto &side : rim) {
	    if (out.m_V[cut.from].Point().DistanceTo(out.m_V[side.from].Point()) <= tol &&
		!aliases.emplace(cut.from, side.from).second)
		return false;
	}
    }
    for (const auto &entry : aliases)
	if (!combine_boolean_vertices(out, entry.second, entry.first, tol))
	    return false;
    for (auto &cut : cuts) {
	for (int *v : {&cut.from, &cut.to}) {
	    auto alias = aliases.find(*v);
	    if (alias != aliases.end())
		*v = alias->second;
	}
    }

    std::set<int> used;
    for (auto side : rim) {
	const ON_Line line(out.m_V[side.from].Point(), out.m_V[side.to].Point());
	std::map<double, int> positions;
	for (const auto &cut : cuts) {
	    const auto corner = corners.find(cut.from);
	    if (corner == corners.end())
		continue; // Already a vertex of the receiving polygon.
	    auto &vertex = out.m_V[cut.from];
	    double t;
	    if (!line.ClosestPointTo(vertex.Point(), &t) || t <= 0.0 || t >= 1.0)
		continue;
	    const ON_3dPoint target = line.PointAt(t);
	    const double gap = vertex.Point().DistanceTo(target);
	    if (gap > tol + corner->second)
		continue;
	    if (!used.insert(cut.from).second || !positions.emplace(t, cut.from).second)
		return false;
	    if (gap > tol) {
		if (!vertex.SetPoint(target))
		    return false;
		moved.insert(cut.from);
	    }
	}
	double start = 0.0;
	for (const auto &split : positions) {
	    int before, after;
	    const double fraction = (split.first - start) / (1.0 - start);
	    if (!split_wall(out, side.edge, side.from, fraction, split.second, before, after) ||
		!chain.emplace(side.from, before).second)
		return false;
	    start = split.first;
	    side.from = split.second;
	    side.edge = after;
	}
	if (!chain.emplace(side.from, side.edge).second)
	    return false;
    }
    return true;
}


// Cancel only opposite traversals of the same straight edge. A fitted
// corner must be backed by a wall whose plane contains the host edge.
// Carry all remaining cuts into the exposed parts of the polygon.
static bool
join_patch(ON_Brep &out, Polygon cap, const std::set<int> &remove,
    const Corners &corners, double tol)
{
    ON_BrepFace &host = out.m_F[cap.face];
    ON_BrepLoop &loop = *host.OuterLoop();
    std::vector<RimEdge> rim, cuts;
    for (int i = 0; i < loop.TrimCount(); ++i) {
	const auto &t = *loop.Trim(i);
	rim.push_back({t.m_vi[0], t.m_vi[1], t.m_ei});
    }
    for (int index : remove) {
	const auto &face = out.m_F[index];
	const auto &boundary = *face.OuterLoop();
	const bool reverse = face.m_bRev != host.m_bRev;
	for (int i = 0; i < boundary.TrimCount(); ++i) {
	    const auto *t = boundary.Trim(i);
	    const auto *e = t->Edge();
	    if (!remove.count(e->Trim(e->Trim(0) == t ? 1 : 0)->FaceIndexOf()))
		cuts.push_back({t->m_vi[reverse], t->m_vi[!reverse], t->m_ei});
	}
    }
    out.DeleteLoop(loop, false);
    for (int i : remove)
	out.DeleteFace(out.m_F[i], true);

    Chain chain, transfer;
    std::set<int> moved;
    if (!subdivide(out, rim, cuts, corners, chain, moved, tol))
	return false;
    for (const auto &cut : cuts) {
	auto &edge = out.m_E[cut.edge];
	if (edge.TrimCount() != 1)
	    return false;
	auto side = chain.find(cut.to);
	if (side == chain.end() || (out.m_E[side->second].m_vi[0] != cut.from &&
	    out.m_E[side->second].m_vi[1] != cut.from)) {
	    if (!inside(edge, cap, tol) || !transfer.emplace(cut.from, cut.edge).second)
		return false;
	    continue;
	}
	auto &keep = out.m_E[side->second];
	if (edge.Degree() != 1 || edge.SpanCount() != 1)
	    return false;
	if (moved.count(cut.from) || moved.count(cut.to)) {
	    ON_Plane plane;
	    if (!edge.Trim(0)->Face()->IsPlanar(&plane, tol) ||
		fabs(plane.DistanceTo(keep.PointAtStart())) > tol ||
		fabs(plane.DistanceTo(keep.PointAtEnd())) > tol)
		return false;
	}
	if (!attach_peer(out, keep, edge, keep.m_vi[0] != edge.m_vi[0]))
	    return false;
	chain.erase(side);
    }

    // Every result cycle must use the original perimeter. A cycle
    // formed entirely by transferred edges could instead be a hole.
    if (chain.empty())
	return false;
    for (const auto &entry : transfer)
	if (!chain.insert(entry).second)
	    return false;
    const int original = cap.face;
    while (!chain.empty()) {
	const auto start = std::find_if(chain.begin(), chain.end(),
	    [&](const auto &entry) { return !transfer.count(entry.first); });
	if (start == chain.end() || !install_loop(out, cap, chain, start->first))
	    return false;
	if (!chain.empty()) {
	    auto *copy = out.m_F[original].SurfaceOf()->DuplicateSurface();
	    if (!copy)
		return false;
	    cap.face = out.NewFace(out.AddSurface(copy)).m_face_index;
	    out.m_F[cap.face].m_bRev = out.m_F[original].m_bRev;
	}
    }
    return true;
}


// Each connected shell of the guest must lie entirely beyond one
// supporting face of the host. A second contact plane on the same
// shell would require a spatial intersection.
static bool
patches(ON_Brep &out, const ON_Brep &guest, const ON_Brep &host, double tol, double &limit)
{
    std::map<int, std::set<int>> contacts;
    bool multiple = false;
    for (int i = 0; i < host.m_F.Count(); ++i) {
	Polygon cap;
	if (!cap.load(host.m_F[i], tol) || !cap.on_plane(cap.plane, tol))
	    continue;
	for (int j = 0; j < guest.m_F.Count(); ++j) {
	    if (opposing(guest.m_F[j], cap.plane, tol)) {
		contacts[i].insert(j);
		multiple |= contacts[i].size() > 1;
	    }
	}
    }
    if (contacts.empty() || !guest.IsSolid() || !host.IsSolid())
	return false;

    // Keep the usual face simplification for an ordinary single
    // contact. A short wall can lose both endpoints in that path.
    if (!multiple && !boolean_needs_short_sides(host, INTERSECTION_TOL) &&
	!boolean_needs_short_sides(guest, INTERSECTION_TOL))
	return false;
    limit = std::max(boolean_maximum_trim_gap(guest), boolean_maximum_trim_gap(host)) + tol;
    if (limit > BN_TOL_DIST)
	return false;

    out.Append(host);
    out.Append(guest);
    const int offset = host.m_F.Count();
    std::set<int> assigned;
    for (const auto &contact : contacts) {
	Polygon cap;
	const auto &face = host.m_F[contact.first];
	if (!cap.load(face, tol) || !supports_rim(face, cap.plane, tol))
	    return false;

	ON_Plane other(cap.plane);
	other.Flip();
	Corners corners;
	std::set<int> remove;
	std::vector<int> shell;
	for (int i : contact.second) {
	    if (!assigned.insert(i).second || !rim_corners(out.m_F[offset + i], corners))
		return false;
	    remove.insert(offset + i);
	    shell.push_back(i);
	}
	for (size_t k = 0; k < shell.size(); ++k) {
	    const auto &f = guest.m_F[shell[k]];
	    if (!contact.second.count(shell[k]) &&
		!supported(out.m_F[offset + shell[k]], other, corners, tol))
		return false;
	    for (int i = 0; i < f.LoopCount(); ++i) {
		const auto &loop = *f.Loop(i);
		for (int j = 0; j < loop.TrimCount(); ++j) {
		    const auto *trim = loop.Trim(j);
		    const auto *edge = trim->Edge();
		    if (!edge || edge->TrimCount() != 2)
			return false;
		    const int peer = edge->Trim(edge->Trim(0) == trim ? 1 : 0)->FaceIndexOf();
		    if (assigned.insert(peer).second)
			shell.push_back(peer);
		}
	    }
	}
	if (!join_patch(out, cap, remove, corners, tol))
	    return false;
    }
    return assigned.size() == static_cast<size_t>(guest.m_F.Count()) && out.Compact();
}

} // namespace polygon_contact


namespace rim_cut {

// A previous Boolean may have removed the far end of the wall.
// Require the entire band up to the cutter's pole to remain intact.
static bool
clear_band(const ON_BrepTrim &rim, const ON_Plane &plane, double depth)
{
    const ON_BrepFace &face = *rim.Face();
    const auto *wall = ON_NurbsSurface::Cast(face.SurfaceOf());
    if (!wall || wall->Degree(1) != 1 || face.LoopCount() != 1 ||
	(rim.m_iso != ON_Surface::S_iso && rim.m_iso != ON_Surface::N_iso))
	return false;
    const ON_BrepLoop &loop = *rim.Loop();
    const auto height = [&](double v) {
	return plane.DistanceTo(wall->PointAt(wall->Domain(0).Min(), v));
    };
    const bool top = rim.m_iso == ON_Surface::N_iso;
    for (int i = 0; i < loop.TrimCount(); ++i) {
	const ON_BrepTrim &trim = *loop.Trim(i);
	if (&rim == &trim || trim.m_type == ON_BrepTrim::seam)
	    continue;
	const ON_BoundingBox box = trim.BoundingBox();
	if (!box.IsValid() || height(top ? box.m_max.y : box.m_min.y) <= depth)
	    return false;
    }
    return height(wall->Domain(1)[!top]) > depth;
}


// Replace the middle of a closed rim by the common section. Keep
// the two end arcs at their native seam and give the planar cap the
// opposite use of each arc. The second pass uses the same vertices
// and section edge even when the two charts run in opposite senses.
static bool
split(ON_Brep &out, int edge_index, int joint, std::unique_ptr<ON_Curve> trace,
    bool cap_reversed, polygon_contact::Chain &chain, double tol)
{
    ON_BrepEdge &ring = out.m_E[edge_index];
    if (!ring.IsClosed() || ring.TrimCount() != 1)
	return false;
    ON_BrepTrim &trim = *ring.Trim(0);
    ON_BrepLoop &loop = *trim.Loop();
    const int pos = loop.m_ti.Search(trim.m_trim_index);
    const ON_Surface &surface = *trim.SurfaceOf();
    const ON_Interval u = surface.Domain(0);
    const double v = trim.PointAtStart().y;
    const bool backwards = trim.PointAtStart().x > trim.PointAtEnd().x;
    const bool reverse = trace->PointAtStart().x > trace->PointAtEnd().x;
    const int seam = ring.m_vi[0];
    const int a = out.m_E[joint].m_vi[reverse], b = out.m_E[joint].m_vi[!reverse];
    if (pos < 0 || !trim.IsLinear(tol) ||
	(reverse && !trace->Reverse()) ||
	!trace->SetStartPoint(ON_3dPoint(trace->PointAtStart().x, v, 0.0)) ||
	!trace->SetEndPoint(ON_3dPoint(trace->PointAtEnd().x, v, 0.0)))
	return false;
    const double x[] = {u.Min(), trace->PointAtStart().x, trace->PointAtEnd().x, u.Max()};
    const bool cap_backwards = (backwards != trim.Face()->m_bRev) == cap_reversed;
    out.DeleteTrim(trim, false);
    out.DeleteEdge(ring, false);
    const int vertices[] = {seam, a, b, seam};
    for (int i = 0; i < 3; ++i) {
	const ON_Interval span(x[i], x[i+1]);
	if (!span.IsIncreasing())
	    return false;
	int index = joint;
	std::unique_ptr<ON_Curve> uv;
	if (i == 1) {
	    uv = std::move(trace);
	} else {
	    std::unique_ptr<ON_Curve> arc(surface.IsoCurve(0, v));
	    const int start = vertices[i], end = vertices[i+1];
	    if (!arc || !arc->Trim(span) ||
		arc->PointAtStart().DistanceTo(out.m_V[start].Point()) > tol ||
		arc->PointAtEnd().DistanceTo(out.m_V[end].Point()) > tol)
		return false;
	    index = out.NewEdge(out.m_V[start], out.m_V[end],
		out.AddEdgeCurve(arc.release())).m_edge_index;
	    if (!chain.emplace(cap_backwards ? end : start, index).second)
		return false;
	    uv.reset(new ON_LineCurve(ON_2dPoint(span.Min(), v), ON_2dPoint(span.Max(), v)));
	}
	if (backwards && !uv->Reverse())
	    return false;
	auto &piece = out.NewTrim(out.m_E[index], backwards != (i == 1 && reverse),
	    loop, out.AddTrimCurve(uv.release()));
	piece.m_type = ON_BrepTrim::mated;
	loop.m_ti.Remove();
	loop.m_ti.Insert(backwards ? pos : pos + i, piece.m_trim_index);
    }
    return true;
}

} // namespace rim_cut


bool
brep_boolean_cut_rim(ON_Brep &out, const ON_Brep &body,
    const ON_Brep &cutter, double tol, double fit_limit)
{
    using namespace spheroid_clip;
    Boundary shape, inner;
    if (cutter.m_F.Count() != 1 || !boundaries(cutter, shape, inner, tol))
	return false;
    for (int i = 0; i < body.m_F.Count(); ++i) {
	const ON_BrepFace &cap = body.m_F[i];
	BooleanCircularCap disk;
	if (cap.LoopCount() != 1 || !boolean_circular_cap(cap, disk, tol))
	    continue;
	const ON_3dPoint center = disk.circles[0].Center();
	const ON_3dVector axis = -disk.plane.zaxis;
	const double height = (shape.center - center) * axis;
	if (std::fabs(height) >= shape.axial_radius - tol ||
	    (!shape.axial(axis, tol) && !shape.spherical(tol)))
	    continue;
	const ON_3dVector offset = center - shape.center + height * axis;
	const double d = offset.Length();
	const double radius = disk.circles[0].Radius();
	const double z = height / shape.axial_radius;
	const double section_radius = shape.radial_radius * std::sqrt(1.0 - z*z);
	if (d <= std::fabs(radius - section_radius) + tol || d >= std::min(radius, section_radius))
	    continue;

	const ON_Plane plane(center, offset, ON_CrossProduct(axis, offset));
	const ON_BrepEdge &edge = body.m_E[disk.edges[0]];
	const ON_BrepTrim &rim = *edge.Trim(edge.Trim(0)->Face() == &cap ? 1 : 0);
	const double depth = height + shape.axial_radius + tol;
	if (!plane.IsValid() || !rim_cut::clear_band(rim, plane, depth))
	    continue;
	bool isolated = true;
	for (int j = 0; j < body.m_F.Count(); ++j) {
	    if (j != i && j != rim.FaceIndexOf() &&
		!polygon_contact::behind(body.m_F[j], disk.plane, -depth)) {
		isolated = false;
		break;
	    }
	}
	if (!isolated)
	    continue;

	// Put the new seam in the middle of the arc inside the disk.
	// Rotating around the spheroid's own axis leaves the cut fixed.
	ON_Brep dome;
	if (!clip_boundary(dome, shape, plane, BoundaryType::Recess, tol))
	    continue;
	const int ring = tangent_caps::open_rim(dome);
	if (ring < 0)
	    continue;
	ON_3dVector radial = dome.m_E[ring].PointAtStart() - (center - offset);
	if (!radial.Unitize() || !dome.Rotate(ON_CrossProduct(radial, plane.xaxis) * axis,
		radial * plane.xaxis, axis, shape.center))
	    continue;

	SpheroidRimSection section;
	if (!boolean_spheroid_rim_section(section, *rim.SurfaceOf(),
		*dome.m_F[0].SurfaceOf(), shape, plane, tol, fit_limit))
	    continue;
	polygon_contact::Polygon patch;
	patch.face = i;
	patch.plane = disk.plane;
	if (!affine_planar_surface_mapping(cap.SurfaceOf(), patch.map, tol))
	    continue;
	brep_boolean_append(out, body);
	const int second = out.m_E.Count() + ring;
	copy_boolean_face_source(dome.m_F[0], cutter.m_F[0]);
	out.Append(dome);
	out.DeleteLoop(*out.m_F[i].OuterLoop(), false);
	const int a = out.NewVertex(section.model->PointAtStart(), 0.0).m_vertex_index;
	const int b = out.NewVertex(section.model->PointAtEnd(), 0.0).m_vertex_index;
	const int joint = out.NewEdge(out.m_V[a], out.m_V[b],
	    out.AddEdgeCurve(section.model.release())).m_edge_index;
	polygon_contact::Chain chain;
	return rim_cut::split(out, edge.m_edge_index, joint, std::move(section.wall),
		cap.m_bRev, chain, tol) &&
	    rim_cut::split(out, second, joint, std::move(section.dome),
		cap.m_bRev, chain, tol) &&
	    polygon_contact::install(out, patch, chain) && out.Compact();
    }
    return false;
}


// Two opposing annuli can share their outer circle and only touch
// on the inside. Keep both pieces of the step between their holes.
namespace annular_contact {

// Verify two rational quadrants of a semiellipse by their controls.
// Its major axis spans a diameter and every interior point is
// strictly inside the circle. Return the signed minor radius.
static double
half_width(const ON_BrepEdge &edge, const ON_Circle &circle,
    const ON_3dVector &side, double tol)
{
    ON_NurbsCurve arc;
    // Each quadratic quadrant contributes three controls. They
    // share the middle control, with a double knot at that join.
    if (edge.GetNurbForm(arc) != 1 || arc.Degree() != 2 || arc.CVCount() != 5 ||
	arc.SpanCount() != 2 || !arc.IsClamped())
	return 0.0;
    const auto center = circle.Center();
    const auto pole = edge.PointAtStart() - center;
    ON_3dPoint mid;
    if (!arc.GetCV(2, mid))
	return 0.0;
    const double width = (mid - center) * side;
    if (fabs(width) <= tol || fabs(width) + tol >= circle.Radius())
	return 0.0;
    const auto offset = side * width;
    const ON_3dVector expected[] = {pole, pole + offset, offset, offset - pole, -pole};
    const double weight = arc.Weight(0);
    if (!(weight > 0.0))
	return 0.0;
    for (int i = 0; i < arc.CVCount(); ++i) {
	ON_3dPoint pt;
	const double ratio = i % 2 ? std::sqrt(0.5) : 1.0;
	if (!arc.GetCV(i, pt) || pt.DistanceTo(center + expected[i]) > tol ||
	    fabs(arc.Weight(i) / weight - ratio) * circle.Radius() > tol)
	    return 0.0;
    }
    return width;
}

static bool
join(ON_Brep &out, const ON_BrepFace &cap, const BooleanCircularCap &tube,
    double tol)
{
    if (cap.Loop(0) != cap.OuterLoop() || cap.Loop(1)->m_type != ON_BrepLoop::inner)
	return false;
    const auto *rim = cap.OuterLoop()->Trim(0)->Edge();
    ON_Plane plane;
    ON_Arc outer;
    if (!rim || !cap.IsPlanar(&plane, tol) || !rim->IsArc(&plane, &outer, tol) ||
	!outer.IsCircle() || outer.Center().DistanceTo(tube.circles[0].Center()) > tol ||
	fabs(outer.Radius() - tube.circles[0].Radius()) > tol)
	return false;
    if (cap.m_bRev)
	plane.Flip();
    if ((plane.zaxis + tube.plane.zaxis).Length() * outer.Radius() > tol)
	return false;

    const ON_Brep &a = *tube.face->Brep(), &b = *cap.Brep();
    const auto &circle = tube.circles[1];
    const auto &ring = a.m_E[tube.edges[1]];
    const auto &hole = *cap.Loop(1);
    const int seam = ring.m_vi[0];
    // A seam at either pole needs just one cut at the other pole.
    const int first = hole.Trim(0)->Vertex(0)->Point().DistanceTo(ring.PointAtStart()) <= tol ? 0 : 1;
    const auto start = hole.Trim(first)->Vertex(0)->Point();
    const auto end = hole.Trim(first)->Vertex(1)->Point();
    ON_3dVector side = ON_CrossProduct(plane.zaxis, start - circle.Center());
    if (start.DistanceTo(ring.PointAtStart()) > tol ||
	end.DistanceTo(circle.Center() + (circle.Center() - start)) > tol ||
	!side.Unitize())
	return false;
    double widths[2];
    for (int i : {0, 1}) {
	const auto *edge = hole.Trim(i)->Edge();
	if (!edge || edge->TrimCount() != 2)
	    return false;
	widths[i] = half_width(*edge, circle, side, tol);
    }
    if (widths[0] * widths[1] >= 0.0 || !a.IsSolid() || !b.IsSolid() ||
	!polygon_contact::supporting(cap, plane, tol) ||
	!polygon_contact::supporting(*tube.face, tube.plane, tol))
	return false;

    out.Append(a);
    out.Append(b);
    const int host = a.m_F.Count() + cap.m_face_index;
    const int joint = a.m_V.Count() + hole.Trim(first)->m_vi[1];
    const int common = a.m_V.Count() + hole.Trim(first)->m_vi[0];
    const int far_rim = a.m_E.Count() + rim->m_edge_index;
    polygon_contact::Polygon patch;
    patch.face = host;
    patch.plane = plane;
    if (!affine_planar_surface_mapping(cap.SurfaceOf(), patch.map, tol))
	return false;
    out.DeleteFace(out.m_F[tube.face->m_face_index], false);
    out.DeleteLoop(*out.m_F[host].Loop(1), false);
    out.DeleteLoop(*out.m_F[host].Loop(0), false);
    if (!combine_boolean_vertices(out, seam, common, tol))
	return false;

    int arcs[2];
    if (!brep_boolean_divide_rim(out, tube.edges[1], joint, arcs, tol))
	return false;
    // Follow the existing hole trim on each side and return on
    // the circular arc in the same half-plane. Each new loop
    // belongs to the cap with the smaller opening.
    for (int i : {0, 1}) {
	if (i) {
	    auto &other = out.NewFace(out.m_F[host].m_si);
	    other.m_bRev = cap.m_bRev;
	    copy_boolean_face_source(other, cap);
	    patch.face = other.m_face_index;
	}
	const auto &edge = out.m_E[arcs[i]];
	const auto point = edge.PointAt(edge.Domain().Mid());
	const int index = ((point - circle.Center()) * side) * widths[0] > 0.0 ? 0 : 1;
	const auto &boundary = *hole.Trim(index);
	const int v = index == first ? seam : joint;
	const int w = index == first ? joint : seam;
	polygon_contact::Chain loop = {{v, a.m_E.Count() + boundary.m_ei}, {w, arcs[i]}};
	if (!polygon_contact::install(out, patch, loop))
	    return false;
    }

    auto &x = out.m_E[tube.edges[0]];
    auto &y = out.m_E[far_rim];
    if (x.PointAtStart().DistanceTo(y.PointAtStart()) <= tol)
	return boolean_join_rims(out, x, y, tol) && out.Compact();
    return brep_boolean_join_offset_rims(out);
}

} // namespace annular_contact


// A ball centered on a reentrant straight edge adds a spherical lune
// if the two incident planes are its only contacts. Its poles divide
// the edge and its two meridians replace the same span on both faces.
namespace edge_sphere {

// Prove separation from the rest of the solid, including the other
// trims of the two planes. The midpoint only suggests a separating
// direction. All positive-weight controls must lie beyond the ball.
struct Clearance {
    ON_3dPoint center;
    double radius;
    size_t remaining = BOOLEAN_LOOP_MAXIMUM_SUBDIVISIONS;

    bool outside(const ON_BezierSurface &patch, unsigned int depth = 0)
    {
	if (!remaining || depth >= BOOLEAN_LOOP_MAXIMUM_DEPTH)
	    return false;
	--remaining;
	ON_3dVector n = patch.PointAt(0.5, 0.5) - center;
	if (!(n.Length() > radius) || !n.Unitize())
	    return false;
	bool clear = true;
	for (int i = 0; i < patch.Order(0); ++i) {
	    for (int j = 0; j < patch.Order(1); ++j) {
		ON_3dPoint p;
		if (!(patch.Weight(i, j) > 0.0) || !patch.GetCV(i, j, p))
		    return false;
		clear = clear && (p - center) * n > radius;
	    }
	}
	if (clear)
	    return true;
	const double u = patch.PointAt(0.0, 0.5).DistanceTo(patch.PointAt(1.0, 0.5));
	const double v = patch.PointAt(0.5, 0.0).DistanceTo(patch.PointAt(0.5, 1.0));
	ON_BezierSurface left, right;
	return patch.Split(u > v ? 0 : 1, 0.5, left, right) &&
	    outside(left, depth + 1) && outside(right, depth + 1);
    }

    bool outside(const ON_Surface &surface)
    {
	const auto box = surface.BoundingBox();
	if (box.IsValid() && box.MinimumDistanceTo(center) > radius)
	    return true;
	const auto *rev = ON_RevSurface::Cast(&surface);
	if (!ON_NurbsSurface::Cast(&surface) && !ON_PlaneSurface::Cast(&surface) &&
	    !(rev && ON_ArcCurve::Cast(rev->m_curve)))
	    return false;
	ON_NurbsSurface net;
	if (surface.GetNurbForm(net) <= 0 || !net.IsValid())
	    return false;
	for (int i = net.Degree(0); i < net.CVCount(0); ++i) {
	    if (!(net.Knot(0, i) > net.Knot(0, i - 1)))
		continue;
	    for (int j = net.Degree(1); j < net.CVCount(1); ++j) {
		if (!(net.Knot(1, j) > net.Knot(1, j - 1)))
		    continue;
		ON_BezierSurface patch;
		if (!net.ConvertSpanToBezier(i - net.Degree(0), j - net.Degree(1), patch) ||
		    !outside(patch))
		    return false;
	    }
	}
	return true;
    }

    bool outside(const ON_BezierCurve &span, const AffinePlanarSurface &map,
	unsigned int depth = 0)
    {
	if (!remaining || depth >= BOOLEAN_LOOP_MAXIMUM_DEPTH)
	    return false;
	--remaining;
	ON_3dVector n = map.PointAt(ON_2dPoint(span.PointAt(0.5))) - center;
	if (!(n.Length() > radius) || !n.Unitize())
	    return false;
	for (int i = 0; i < span.CVCount(); ++i) {
	    ON_3dPoint p;
	    if (!(span.Weight(i) > 0.0) || !span.GetCV(i, p))
		return false;
	    if (!((map.PointAt(ON_2dPoint(p)) - center) * n > radius)) {
		ON_BezierCurve left, right;
		return span.Split(0.5, left, right) &&
		    outside(left, map, depth + 1) && outside(right, map, depth + 1);
	    }
	}
	return true;
    }

    bool outside(const ON_BrepTrim &trim, const AffinePlanarSurface &map)
    {
	ON_NurbsCurve curve;
	if (trim.GetNurbForm(curve) <= 0 || !curve.IsValid())
	    return false;
	for (int i = curve.Degree(); i < curve.CVCount(); ++i) {
	    if (!(curve.Knot(i) > curve.Knot(i - 1)))
		continue;
	    ON_BezierCurve span;
	    if (!curve.ConvertSpanToBezier(i - curve.Degree(), span) || !outside(span, map))
		return false;
	}
	return true;
    }
};


struct Side {
    int face, trim;
    AffinePlanarSurface map;
    ON_Plane plane;
    ON_3dVector radial;

    bool read(const ON_BrepTrim &boundary, double tol)
    {
	face = boundary.Face()->m_face_index;
	trim = boundary.m_trim_index;
	if (boundary.Loop()->m_type != ON_BrepLoop::outer || boundary.Face()->LoopCount() != 1 ||
	    !boundary.IsLinear(tol) || !affine_planar_surface_mapping(boundary.SurfaceOf(), map, tol))
	    return false;
	plane = map.SupportingPlane();
	const auto along = boolean_lifted_trim_endpoint(boundary, true) -
	    boolean_lifted_trim_endpoint(boundary, false);
	// The inside of the parameter loop stays on the left even
	// when the surface normal must be reversed to point outward.
	radial = ON_CrossProduct(plane.zaxis, along);
	if (boundary.Face()->m_bRev)
	    plane.Flip();
	return radial.Unitize();
    }

    bool clear(const ON_Brep &body, Clearance &ball) const
    {
	const auto &loop = *body.m_F[face].OuterLoop();
	for (int j = 0; j < loop.TrimCount(); ++j) {
	    const auto &rim = *loop.Trim(j);
	    if (rim.m_trim_index != trim && !ball.outside(rim, map))
		return false;
	}
	return true;
    }

    bool attach(ON_Brep &out, int arc, const int legs[2], double tol) const
    {
	auto &old = out.m_T[trim];
	auto &loop = *old.Loop();
	int pos = loop.m_ti.Search(trim);
	if (pos < 0)
	    return false;
	int vertex = old.m_vi[0];
	const int end = old.m_vi[1];
	ON_2dPoint p = old.PointAtStart(), last = old.PointAtEnd();
	out.DeleteTrim(old, false);
	const int first = out.m_E[legs[0]].m_vi[0] == vertex ? 0 : 1;
	for (int index : {legs[first], arc, legs[1 - first]}) {
	    auto &edge = out.m_E[index];
	    const bool reverse = edge.m_vi[0] != vertex;
	    if (reverse && edge.m_vi[1] != vertex)
		return false;
	    vertex = edge.m_vi[reverse ? 0 : 1];
	    ON_2dPoint q = last;
	    if (vertex != end && !map.ParametersAt(out.m_V[vertex].Point(), q))
		return false;
	    std::unique_ptr<ON_Curve> curve;
	    if (index == arc) {
		curve.reset(affine_planar_parameter_curve(edge, plane, map, tol, false));
		if (!curve || (reverse && !curve->Reverse()) ||
		    !curve->SetStartPoint(p) || !curve->SetEndPoint(q))
		    return false;
	    } else {
		curve.reset(new ON_LineCurve(p, q));
	    }
	    auto &piece = out.NewTrim(edge, reverse, loop, out.AddTrimCurve(curve.release()));
	    piece.m_type = ON_BrepTrim::mated;
	    loop.m_ti.Remove();
	    loop.m_ti.Insert(pos++, piece.m_trim_index);
	    p = q;
	}
	return vertex == end;
    }
};


static bool
insert(ON_Brep &out, const ON_BrepEdge &edge, const ON_BrepFace &source,
    const Side sides[2], const ON_Sphere &ball, double angle, double tol)
{
    std::unique_ptr<ON_RevSurface> patch(ball.RevSurfaceForm(false));
    if (!patch || !patch->Trim(0, ON_Interval(0.0, patch->Domain(0).ParameterAt(angle / (2.0 * ON_PI)))))
	return false;
    ON_RevSurface *raw = patch.release();
    ON_Brep part;
    const bool built = ON_BrepRevSurface(raw, false, false, &part) != nullptr;
    delete raw;
    if (!built || part.m_F.Count() != 1 || part.m_E.Count() != 2 || part.m_V.Count() != 2)
	return false;

    const auto &body = *edge.Brep();
    copy_boolean_face_source(part.m_F[0], source);
    brep_boolean_append(out, body);
    out.Append(part);
    int poles[2] = {-1, -1}, arcs[2] = {-1, -1};
    for (int k : {0, 1}) {
	auto &arc = out.m_E[body.m_E.Count() + k];
	const ON_3dPoint mid = arc.PointAt(arc.Domain().Mid());
	const int side = fabs(sides[0].plane.DistanceTo(mid)) <= tol ? 0 : 1;
	if (arcs[side] >= 0 || fabs(sides[side].plane.DistanceTo(mid)) > tol)
	    return false;
	arcs[side] = arc.m_edge_index;
	arc.Trim(0)->m_type = ON_BrepTrim::mated;
	const int p = body.m_V.Count() + k;
	const int end = (out.m_V[p].Point() - ball.Center()) * ball.plane.zaxis > 0.0 ? 1 : 0;
	if (poles[end] >= 0)
	    return false;
	poles[end] = p;
    }

    // At a sewn corner the vertex can differ from the model curve.
    // Each short remainder must retain the old curve's endpoint so
    // the two old lifts keep their measured gaps.
    int legs[2];
    const int first = (edge.Vertex(0)->Point() - ball.Center()) * ball.plane.zaxis > 0.0 ? 1 : 0;
    for (int k : {0, 1}) {
	auto &a = out.m_V[k ? poles[1 - first] : edge.m_vi[0]];
	auto &b = out.m_V[k ? edge.m_vi[1] : poles[first]];
	const auto start = k ? a.Point() : edge.PointAtStart();
	const auto end = k ? edge.PointAtEnd() : b.Point();
	const int curve = out.AddEdgeCurve(new ON_LineCurve(start, end));
	legs[k] = out.NewEdge(a, b, curve).m_edge_index;
    }
    if (!sides[0].attach(out, arcs[0], legs, tol) || !sides[1].attach(out, arcs[1], legs, tol))
	return false;
    out.DeleteEdge(out.m_E[edge.m_edge_index], false);
    return out.Compact();
}

} // namespace edge_sphere


bool
brep_boolean_edge_sphere(ON_Brep &out, const ON_Brep &body, const ON_Brep &end,
    double tol, double limit, double &displacement)
{
    using namespace edge_sphere;
    spheroid_clip::Boundary sphere, inner;
    if (end.m_F.Count() != 1 || !spheroid_clip::boundaries(end, sphere, inner, tol) ||
	!sphere.spherical(tol) || !body.IsSolid())
	return false;
    const double radius = sphere.radial_radius;
    for (int i = 0; i < body.m_E.Count(); ++i) {
	const auto &edge = body.m_E[i];
	if (edge.TrimCount() != 2 || edge.IsClosed() ||
	    edge.BoundingBox().MinimumDistanceTo(sphere.center) > limit + tol ||
	    !edge.IsLinear(tol))
	    continue;
	Side sides[2];
	if (!sides[0].read(*edge.Trim(0), tol) || !sides[1].read(*edge.Trim(1), tol))
	    continue;
	const auto &a = sides[0].plane;
	const auto &b = sides[1].plane;
	// Both faces must project into the other face's exterior.
	if (!(sides[0].radial * b.zaxis * radius > tol && sides[1].radial * a.zaxis * radius > tol))
	    continue;
	// Use the plane intersection for the poles. A direction inferred
	// from separately fitted trims can drift off one of the planes.
	ON_3dVector axis = ON_CrossProduct(b.zaxis, a.zaxis);
	const double sine = axis.Length();
	ON_3dPoint center;
	if (!axis.Unitize() || !ON_Intersect(a, b, ON_Plane(sphere.center, axis), center))
	    continue;
	const double shift = center.DistanceTo(sphere.center);
	if (!(shift <= limit + tol))
	    continue;
	// Only the CSG conversion fallback may move a sphere. Inscribe
	// the replacement and reserve the inherited endpoint uncertainty
	// on each side of the clearance check.
	const double margin = boolean_maximum_trim_gap(body) + tol;
	const double inset = limit > 0.0 ? std::max(shift, margin) + margin : 0.0;
	if ((limit > 0.0 && inset + shift > limit) || !(radius > inset + margin))
	    return false;
	const double reach = radius - inset + margin;
	const double h0 = (edge.Vertex(0)->Point() - center) * axis;
	const double h1 = (edge.Vertex(1)->Point() - center) * axis;
	if (!(std::min(h0, h1) < -reach && std::max(h0, h1) > reach))
	    continue;

	Clearance clear{center, reach};
	if (!sides[0].clear(body, clear) || !sides[1].clear(body, clear))
	    return false;
	for (int j = 0; j < body.m_F.Count(); ++j) {
	    if (j != sides[0].face && j != sides[1].face && !clear.outside(*body.m_F[j].SurfaceOf()))
		return false;
	}
	ON_Sphere ball(center, radius - inset);
	ball.plane = ON_Plane(center, ON_CrossProduct(a.zaxis, axis), a.zaxis);
	const double angle = std::atan2(sine, -(a.zaxis * b.zaxis));
	displacement = shift + inset;
	return insert(out, edge, end.m_F[0], sides, ball, angle, tol);
    }
    return false;
}


bool
brep_boolean_join_caps(ON_Brep &out, const ON_Brep &a, const ON_Brep &b,
    double tol, double radial_tol, double &gap_limit)
{
    gap_limit = tol;
    if (a.m_F.Count() == 1 || b.m_F.Count() == 1) {
	const ON_Brep &body = a.m_F.Count() == 1 ? b : a;
	const ON_Brep &end = a.m_F.Count() == 1 ? a : b;
	ON_Torus ring;
	if (brep_boolean_complete_ring_torus(end, ring)) {
	    if (!tangent_caps::join_ring(out, body, end, ring, tol))
		return false;
	} else {
	    double displacement;
	    if (!brep_boolean_edge_sphere(out, body, end, tol, 0.0, displacement))
		return !out.m_F.Count() && tangent_caps::join_spheroid(out, body, end, tol);
	}
	// The opposite end of the tube can retain trims from prior cuts.
	gap_limit = boolean_maximum_trim_gap(body) + tol;
	return true;
    }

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
		!boolean_supporting_cap(first, tol, -tol) ||
		!boolean_supporting_cap(second, tol, -tol))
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

    for (const ON_Brep *guest : {&a, &b}) {
	const ON_Brep &host = guest == &a ? b : a;
	for (int i = 0; i < guest->m_F.Count(); ++i) {
	    const auto &cap = guest->m_F[i];
	    if (cap.LoopCount() != 2 || cap.Loop(0)->TrimCount() != 1 ||
		cap.Loop(1)->TrimCount() != 2)
		continue;
	    for (int j = 0; j < host.m_F.Count(); ++j) {
		BooleanCircularCap tube;
		if (host.m_F[j].LoopCount() != 2 ||
		    !boolean_circular_cap(host.m_F[j], tube, tol))
		    continue;
		if (annular_contact::join(out, cap, tube, tol))
		    return true;
		out.Destroy();
	    }
	}
	if (polygon_contact::patches(out, *guest, host, tol, gap_limit))
	    return true;
	out.Destroy();
    }
    return polygon_contact::join(out, a, b, tol, gap_limit);
}
