/*           B L E N D _ B A N D . C P P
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

#include "common.h"

#include <array>

#include "recipe_support.h"

using brep_csg::band_difference;
using brep_csg::band_parallel;
using brep_csg::bounded_recipe_guards;
using brep_csg::floor_add;
using brep_csg::floor_cylinder_tangent;
using brep_csg::floor_guards;
using brep_csg::floor_halfspace;
using brep_csg::floor_node;
using brep_csg::floor_primitive;
using brep_csg::floor_recipe_tol;
using brep_csg::floor_sphere_tangent;
using brep_csg::floor_topology;
using brep_csg::make_nested_partition_recipe;
using brep_csg::partition_edge_arc;

namespace {
constexpr size_t band_cell_count = 4;
constexpr size_t band_wall_count = 2 * band_cell_count;

struct band_layout {
    explicit band_layout(const ON_Brep &part) : topology(part) {}

    ON_3dVector lateral(const ON_3dVector &vector) const
    {
	return vector - (vector * frame.zaxis) * frame.zaxis;
    }

    size_t cell(const ON_3dPoint &point) const
    {
	const auto offset = point - frame.origin;
	return (offset * frame.xaxis > 0.0 ? 1 : 0) + (offset * frame.yaxis > 0.0 ? 2 : 0);
    }

    bool outer_plane(int index) const { return walls.count(index) != 0; }

    bool match();
    bool pocket(csg_recipe_node &root, int torus_index, std::set<int> &used) const;
    bool wall_round(csg_recipe_node &root, int round, bool upper, std::set<int> &used) const;
    bool lip(csg_recipe_node &root, int lip_index, std::set<int> &used) const;

    floor_topology topology;
    floor_guards guards;
    ON_Plane frame;
    ON_Plane top, bottom, pocket_floor;
    std::map<int, ON_Plane> walls;
    std::set<int> axial_walls;
    std::vector<int> top_rounds, bottom_rounds, tori, blends;
    int top_cap = -1, bottom_cap = -1;
};

bool
band_layout::match()
{
    const auto &part = topology.part;
    std::vector<int> cones;
    for (int index = 0; index < part.m_F.Count(); ++index) {
	switch (topology.types[index]) {
	    case SURFACE_GENERAL: blends.push_back(index); break;
	    case SURFACE_CONE: cones.push_back(index); break;
	    case SURFACE_TORUS: tori.push_back(index); break;
	    case SURFACE_PLANE: {
		const auto planes = topology.mates(index, SURFACE_PLANE);
		const auto rounds = topology.mates(index, SURFACE_CYLINDER);
		if (planes.size() == band_wall_count && rounds.size() == band_wall_count &&
		    topology.links[index].size() == planes.size() + rounds.size()) {
		    if (top_cap >= 0)
			return false;
		    top_cap = index;
		    top_rounds = rounds;
		}
		break;
	    }
	    default: break;
	}
    }
    if (top_cap < 0 || tori.size() != band_cell_count || cones.size() != tori.size() ||
	blends.size() != band_wall_count)
	return false;
    for (int candidate : topology.mates(cones.front(), SURFACE_PLANE)) {
	if (topology.mates(candidate, SURFACE_CONE).size() != cones.size())
	    continue;
	if (bottom_cap >= 0)
	    return false;
	bottom_cap = candidate;
    }
    if (bottom_cap < 0 || !part.m_F[top_cap].IsPlanar(&top, floor_recipe_tol) ||
	!part.m_F[bottom_cap].IsPlanar(&bottom, floor_recipe_tol) ||
	!band_parallel(top.Normal(), bottom.Normal()))
	return false;
    bottom_rounds = topology.mates(bottom_cap, SURFACE_CYLINDER);
    const double thickness = top.DistanceTo(bottom.origin);
    if (bottom_rounds.size() != band_wall_count || NEAR_ZERO(thickness, brep_support_tol))
	return false;
    const auto up = thickness < 0.0 ? top.Normal() : -top.Normal();
    top = ON_Plane(top.origin, up);
    bottom = ON_Plane(bottom.origin, -up);

    ON_3dVector sum = ON_3dVector::ZeroVector;
    std::vector<ON_3dPoint> sites;
    std::set<int> floors;
    for (int index : tori) {
	ON_Torus torus;
	const auto neighbors = topology.mates(index, SURFACE_PLANE);
	ON_Plane floor;
	if (neighbors.size() != 1 || !floors.insert(neighbors.front()).second ||
	    !part.m_F[index].IsTorus(&torus, floor_recipe_tol) ||
	    !part.m_F[neighbors.front()].IsPlanar(&floor, floor_recipe_tol) ||
	    !band_parallel(up, torus.Axis()) || !band_parallel(up, floor.Normal()))
	    return false;
	if (sites.empty())
	    pocket_floor = ON_Plane(floor.origin, up);
	if (!NEAR_ZERO(pocket_floor.DistanceTo(floor.origin), floor_recipe_tol))
	    return false;
	sites.push_back(torus.Center());
	sum += torus.Center() - ON_3dPoint::Origin;
    }
    if (top.DistanceTo(pocket_floor.origin) >= -floor_recipe_tol ||
	bottom.DistanceTo(pocket_floor.origin) >= -floor_recipe_tol)
	return false;
    const auto center = ON_3dPoint::Origin + sum / static_cast<double>(sites.size());
    const auto mid = top.ClosestPointTo(center) - (fabs(thickness) / 2.0) * up;
    frame = ON_Plane(mid, up);

    ON_3dVector first = ON_3dVector::ZeroVector;
    bool orthogonal_wall = false;
    for (int wall : topology.mates(top_cap, SURFACE_PLANE)) {
	ON_Plane plane;
	if (!part.m_F[wall].IsPlanar(&plane, floor_recipe_tol))
	    return false;
	plane = floor_halfspace(plane.origin, plane.Normal(), mid);
	walls.emplace(wall, plane);
	if (!topology.links[bottom_cap].count(wall))
	    continue;
	auto horizontal = lateral(plane.Normal());
	if (!horizontal.Unitize())
	    return false;
	axial_walls.insert(wall);
	if (axial_walls.size() == 1)
	    first = horizontal;
	else if (horizontal.IsPerpendicularTo(first, ON_SQRT_EPSILON))
	    orthogonal_wall = true;
	else if (!band_parallel(horizontal, first))
	    return false;
    }
    if (axial_walls.size() != band_cell_count || !orthogonal_wall)
	return false;
    auto across = ON_CrossProduct(up, first);
    const auto spread = [&](const ON_3dVector &axis) {
	double extent = 0.0;
	for (const auto &site : sites)
	    extent = std::max(extent, fabs((site - mid) * axis));
	return extent;
    };
    if (spread(across) > spread(first) + floor_recipe_tol) {
	first = across;
	across = ON_CrossProduct(up, first);
    }
    frame = ON_Plane(mid, first, across);
    std::set<size_t> cells;
    for (const auto &site : sites) {
	if (NEAR_ZERO((site - mid) * frame.xaxis, floor_recipe_tol) ||
	    NEAR_ZERO((site - mid) * frame.yaxis, floor_recipe_tol) || !cells.insert(cell(site)).second)
	    return false;
    }
    guards = bounded_recipe_guards(part, frame);
    return true;
}

bool
band_layout::pocket(csg_recipe_node &root, int torus_index, std::set<int> &used) const
{
    const auto &part = topology.part;
    const auto cones = topology.mates(torus_index, SURFACE_CONE);
    const auto rolls = topology.mates(torus_index, SURFACE_CYLINDER);
    const int floor = topology.mates(torus_index, SURFACE_PLANE).front();
    const auto &up = frame.zaxis;
    ON_Cone cone;
    ON_Torus torus;
    ON_Arc tangent, rim;
    if (cones.size() != 1 || rolls.size() != 2 || !topology.links[cones.front()].count(bottom_cap) ||
	!part.m_F[cones.front()].IsCone(&cone, floor_recipe_tol) ||
	!part.m_F[torus_index].IsTorus(&torus, floor_recipe_tol) ||
	!band_parallel(cone.Axis(), up) || cone.Axis() * up >= 0.0 ||
	!topology.rim(tangent, torus_index, cones.front()) || !topology.rim(rim, torus_index, floor))
	return false;
    const auto &apex = cone.ApexPoint();
    const double slope = tan(cone.AngleInRadians());
    const double major = torus.MajorRadius();
    const double minor = torus.MinorRadius();
    const auto tangent_center = torus.Center() + minor * sin(cone.AngleInRadians()) * up;
    if (tangent.Center().DistanceTo(tangent_center) > floor_recipe_tol ||
	rim.Center().DistanceTo(torus.Center() + minor * up) > floor_recipe_tol ||
	!band_parallel(tangent.plane.Normal(), up) || !band_parallel(rim.plane.Normal(), up) ||
	!NEAR_EQUAL(rim.Radius(), major, floor_recipe_tol) ||
	!NEAR_EQUAL(tangent.Radius(), major + minor * cos(cone.AngleInRadians()), floor_recipe_tol) ||
	!NEAR_EQUAL(tangent.Radius(), (apex - tangent_center) * up * slope, floor_recipe_tol) ||
	ON_CrossProduct(apex - tangent_center, up).Length() > floor_recipe_tol ||
	!NEAR_EQUAL(tangent.AngleRadians(), ON_PI / 2.0, ON_SQRT_EPSILON) ||
	!NEAR_EQUAL(rim.AngleRadians(), tangent.AngleRadians(), ON_SQRT_EPSILON))
	return false;

    auto sharp = std::make_unique<csg_recipe_node>();
    std::vector<ON_Plane> sector;
    std::set<int> sides;
    for (int roll : rolls) {
	const auto planes = topology.mates(roll, SURFACE_PLANE);
	ON_Plane plane;
	ON_Cylinder cylinder;
	if (planes.size() != 2 || !topology.links[roll].count(floor))
	    return false;
	const int side = planes.front() == floor ? planes.back() : planes.front();
	if (!sides.insert(side).second || !topology.links[cones.front()].count(side) ||
	    !part.m_F[side].IsPlanar(&plane, floor_recipe_tol) || !part.m_F[roll].IsCylinder(&cylinder, floor_recipe_tol))
	    return false;
	plane = floor_halfspace(plane.origin, plane.Normal(), frame.origin);
	const auto radial = lateral(plane.Normal()).UnitVector();
	const auto &point = cylinder.Center();
	const double radius = cylinder.circle.Radius();
	const ON_Plane inward(plane.origin, -plane.Normal());
	if (!NEAR_ZERO(plane.DistanceTo(apex), floor_recipe_tol) || !floor_cylinder_tangent(cylinder, inward) ||
	    !floor_cylinder_tangent(cylinder, pocket_floor) || !NEAR_EQUAL(radius, minor, floor_recipe_tol))
	    return false;
	const auto sector_side = floor_halfspace(apex, radial, frame.origin);
	if (sector_side.DistanceTo(tangent.MidPoint()) >= -floor_recipe_tol ||
	    (!NEAR_ZERO(sector_side.DistanceTo(tangent.StartPoint()), floor_recipe_tol) &&
	     !NEAR_ZERO(sector_side.DistanceTo(tangent.EndPoint()), floor_recipe_tol)))
	    return false;
	sector.push_back(sector_side);
	const auto touch = point - radius * (plane.Normal() * up) * up;
	auto allowed = std::make_unique<csg_recipe_node>();
	auto rounded = std::make_unique<csg_recipe_node>();
	if (!floor_add(*allowed, guards.bounded({ON_Plane(touch, up)})) ||
	    !floor_add(*allowed, guards.bounded({ON_Plane(point, -radial)})) ||
	    !floor_add(*allowed, guards.cylinder(point, cylinder.Axis(), radius, frame.origin)) ||
	    !floor_add(*rounded, guards.bounded({inward, pocket_floor})) ||
	    !floor_add(*rounded, std::move(allowed), CSG_BOOL_INTERSECT) ||
	    !floor_add(*sharp, std::move(rounded), sides.size() == 1 ? CSG_BOOL_UNION : CSG_BOOL_INTERSECT))
	    return false;
	used.insert(roll);
	used.insert(side);
    }

    const double near_height = top.DistanceTo(apex);
    const double far_height = -bottom.DistanceTo(apex);
    if (near_height <= floor_recipe_tol || far_height <= near_height ||
	bottom.DistanceTo(tangent_center) >= -floor_recipe_tol || pocket_floor.DistanceTo(tangent_center) >= -floor_recipe_tol)
	return false;
    const double start = near_height - std::min(near_height / 2.0, far_height - near_height);
    const double end = far_height + (far_height - near_height);
    auto frustum = floor_primitive(CONE, apex + start * cone.Axis(), cone.Axis(), start * slope, end * slope);
    frustum->params.height = end - start;
    auto below = sector;
    below.emplace_back(tangent_center, up);
    sector.emplace_back(tangent_center, -up);
    auto outside = band_difference(guards.bounded(std::move(sector)), guards.cylinder(torus.Center(), up, major, frame.origin));
    auto keep = std::make_unique<csg_recipe_node>();
    if (!outside || !floor_add(*outside, floor_primitive(TORUS, torus.Center(), up, major, minor), CSG_BOOL_SUBTRACT) ||
	!floor_add(*keep, band_difference(guards.bounded(std::move(below)), std::move(frustum))) ||
	!floor_add(*keep, std::move(outside)) ||
	!floor_add(root, band_difference(std::move(sharp), std::move(keep)), CSG_BOOL_SUBTRACT))
	return false;
    used.insert({torus_index, cones.front(), floor});
    return true;
}

bool
band_layout::wall_round(csg_recipe_node &root, int round, bool upper, std::set<int> &used) const
{
    const auto &part = topology.part;
    const auto &up = frame.zaxis;
    const int cap = upper ? top_cap : bottom_cap;
    const auto planes = topology.mates(round, SURFACE_PLANE);
    ON_Cylinder cylinder;
    if (planes.size() != 3 || !topology.links[round].count(cap) ||
	!part.m_F[round].IsCylinder(&cylinder, floor_recipe_tol))
	return false;
    std::vector<ON_Plane> sides;
    size_t exterior = 0;
    for (int face : planes) {
	if (face == cap)
	    continue;
	ON_Plane plane;
	if (!part.m_F[face].IsPlanar(&plane, floor_recipe_tol))
	    return false;
	exterior += outer_plane(face) ? 1 : 0;
	plane = floor_halfspace(plane.origin, plane.Normal(), frame.origin);
	if (!floor_cylinder_tangent(cylinder, plane))
	    return false;
	sides.push_back(plane);
    }
    if (exterior != (upper ? 2 : 1))
	return false;
    const auto &point = cylinder.Center();
    auto axis = cylinder.Axis();
    if (axis * up < 0.0)
	axis = -axis;
    if (NEAR_ZERO(axis * up, ON_SQRT_EPSILON))
	return false;
    std::vector<ON_Plane> wedge{
	floor_halfspace(point, ON_CrossProduct(axis, sides[0].Normal()), point + sides[1].Normal()),
	floor_halfspace(point, ON_CrossProduct(axis, sides[1].Normal()), point + sides[0].Normal())
    };
    if (!upper) {
	const auto blends_at_round = topology.mates(round, SURFACE_GENERAL);
	ON_Arc end;
	if (blends_at_round.size() != 1 || !topology.rim(end, round, blends_at_round.front()) ||
	    !band_parallel(end.plane.Normal(), axis) ||
	    !NEAR_EQUAL(end.Radius(), cylinder.circle.Radius(), floor_recipe_tol) ||
	    ON_CrossProduct(end.Center() - point, axis).Length() > floor_recipe_tol)
	    return false;
	wedge.emplace_back(end.Center(), axis);
    }
    if (!floor_add(root, band_difference(guards.bounded(wedge),
		guards.cylinder(point, axis, cylinder.circle.Radius(), frame.origin)), CSG_BOOL_SUBTRACT))
	return false;
    if (upper) {
	const auto spheres = topology.mates(round, SURFACE_SPHERE);
	if (!spheres.empty()) {
	    ON_Sphere sphere;
	    if (spheres.size() != 1 || !part.m_F[spheres.front()].IsSphere(&sphere, floor_recipe_tol) ||
		!floor_sphere_tangent(sphere, cylinder) || !used.insert(spheres.front()).second)
		return false;
	    wedge.emplace_back(sphere.Center(), axis);
	    wedge.emplace_back(pocket_floor.origin, -up);
	    if (!floor_add(root, band_difference(guards.bounded(std::move(wedge)),
			floor_primitive(SPHERE, sphere.Center(), ON_3dVector::ZeroVector, sphere.Radius())), CSG_BOOL_SUBTRACT))
		return false;
	}
    }
    return used.insert(round).second;
}

bool
band_layout::lip(csg_recipe_node &root, int lip_index, std::set<int> &used) const
{
    const auto &part = topology.part;
    const auto &up = frame.zaxis;
    ON_Cylinder cylinder;
    if (!part.m_F[lip_index].IsCylinder(&cylinder, floor_recipe_tol))
	return false;
    const auto &point = cylinder.Center();
    const auto &axis = cylinder.Axis();
    const double radius = cylinder.circle.Radius();
    if (!axis.IsPerpendicularTo(up, ON_SQRT_EPSILON) ||
	!NEAR_EQUAL(pocket_floor.DistanceTo(point), radius, floor_recipe_tol))
	return false;

    const ON_Plane *wall = nullptr;
    bool axial = false;
    bool diagonal_end = false;
    for (int neighbor : topology.mates(lip_index, SURFACE_PLANE)) {
	if (!outer_plane(neighbor))
	    continue;
	diagonal_end |= !axial_walls.count(neighbor);
	const auto &candidate = walls.at(neighbor);
	if (!floor_cylinder_tangent(cylinder, candidate))
	    continue;
	if (wall)
	    return false;
	wall = &candidate;
	axial = axial_walls.count(neighbor) != 0;
    }
    if (!wall)
	return false;
    const auto touch = point + radius * (wall->Normal() * up) * up;
    std::vector<ON_Plane> guard{ON_Plane(point, -lateral(wall->Normal())), ON_Plane(touch, up),
	ON_Plane(pocket_floor.origin, -up)};
    if (axial) {
	std::vector<double> ends;
	for (int neighbor : topology.links[lip_index]) {
	    ON_Arc end;
	    if (topology.rim(end, lip_index, neighbor) && band_parallel(end.plane.Normal(), axis) &&
		NEAR_EQUAL(end.Radius(), radius, floor_recipe_tol) &&
		ON_CrossProduct(end.Center() - point, axis).Length() <= floor_recipe_tol)
		ends.push_back((end.Center() - point) * axis);
	}
	if (ends.size() == 1 && diagonal_end) {
	    ON_Xform basis;
	    ON_BoundingBox bounds;
	    if (!basis.ChangeBasis(ON_xy_plane, ON_Plane(point, axis)))
		return false;
	    const auto &loop = *part.m_F[lip_index].OuterLoop();
	    for (int index = 0; index < loop.TrimCount(); ++index) {
		const auto *edge = loop.Trim(index)->Edge();
		if (!edge || !edge->GetTightBoundingBox(bounds, bounds.IsValid(), &basis))
		    return false;
	    }
	    const double station = ends.front();
	    ends.push_back(fabs(bounds.Min().z - station) > fabs(bounds.Max().z - station) ? bounds.Min().z : bounds.Max().z);
	}
	if (ends.size() != 2 || NEAR_EQUAL(ends[0], ends[1], floor_recipe_tol))
	    return false;
	const auto ordered = std::minmax(ends[0], ends[1]);
	guard.emplace_back(point + ordered.first * axis, -axis);
	guard.emplace_back(point + ordered.second * axis, axis);
    }
    return floor_add(root, band_difference(guards.bounded(std::move(guard)),
		guards.cylinder(point, axis, radius, frame.origin)), CSG_BOOL_SUBTRACT) && used.insert(lip_index).second;
}

bool
band_blend_window(ON_BoundingBox &bounds, const ON_BrepFace &face, const ON_Xform &to_frame)
{
    ON_NurbsSurface surface;
    if (!face.GetNurbForm(surface) || !surface.Transform(to_frame))
	return false;
    for (int row = 0; row < surface.CVCount(0); ++row) {
	for (int column = 0; column < surface.CVCount(1); ++column) {
	    if (!(surface.Weight(row, column) > 0.0))
		return false;
	}
    }
    return surface.GetBoundingBox(bounds) && bounds.IsValid();
}

bool
check_band_cut(const csg_recipe_node &stock, const csg_recipe_node &cut, const ON_Brep &shell,
    const ON_BoundingBox &box, const ON_Xform &to_local, double deviation, int blend, struct bu_vls *msgs)
{
    const auto contains = [&](const ON_3dPoint &point) {
	return brep_csg::band_recipe_contains(stock, point) && !brep_csg::band_recipe_contains(cut, point);
    };
    const auto in_window = [&](const ON_3dPoint &point) {
	return box.IsPointIn(to_local * point, true);
    };
    const ON_3dVector margin(deviation, deviation, deviation);
    const ON_BoundingBox probe_box(box.Min() - margin, box.Max() + margin);
    constexpr int validation_grid = 37;
    size_t interior = 0;
    size_t seams = 0;
    for (int index = 0; index < shell.m_F.Count(); ++index) {
	const auto &face = shell.m_F[index];
	ON_BoundingBox bounds;
	if (band_blend_window(bounds, face, to_local) && bounds.IsDisjoint(probe_box))
	    continue;
	std::vector<trimmed_face_sample> samples;
	if (!sample_trimmed_face(samples, face, validation_grid)) {
	    if (msgs)
		bu_vls_printf(msgs, "Blend-band patch %d could not sample shell face %d\n", blend, index);
	    return false;
	}
	for (const auto &sample : samples) {
	    const auto normal = face.m_bRev ? -sample.normal : sample.normal;
	    const auto inside = sample.position - deviation * normal;
	    const auto outside = sample.position + deviation * normal;
	    if (!in_window(sample.position) && !in_window(inside) && !in_window(outside))
		continue;
	    if (!contains(inside) || contains(outside)) {
		if (msgs)
		    bu_vls_printf(msgs, "Blend-band patch %d failed boundary check on shell face %d\n", blend, index);
		return false;
	    }
	    if (sample.on_trim)
		++seams;
	    else
		++interior;
	}
    }
    return interior && seams;
}

bool
band_blend_patch(csg_recipe_node &analytic, csg_recipe_node &patches, const band_layout &band,
    int blend, struct bu_vls *msgs, double deviation, double &support_peak)
{
    const auto &part = band.topology.part;
    const auto &face = part.m_F[blend];
    ON_Xform to_local, to_world;
    if (!to_local.ChangeBasis(ON_xy_plane, band.frame) || !to_world.ChangeBasis(band.frame, ON_xy_plane))
	return false;
    ON_BoundingBox box;
    if (!band_blend_window(box, face, to_local))
	return false;
    constexpr double padding = BREP_PLANAR_TOL / 5.0;
    const std::array<ON_3dVector, 3> axes{band.frame.xaxis, band.frame.yaxis, band.frame.zaxis};
    ON_3dVector lower_margin(padding, padding, padding), upper_margin(lower_margin);
    const auto center = to_world * box.Center();
    for (int mate : band.topology.mates(blend, SURFACE_CYLINDER)) {
	ON_Arc seam;
	if (!band.topology.rim(seam, blend, mate))
	    continue;
	const auto outward = seam.plane.DistanceTo(center) > 0.0 ? -seam.plane.Normal() : seam.plane.Normal();
	const double reach = seam.Radius() * sin(0.5 * std::min(ON_PI, seam.AngleRadians()));
	const ON_3dVector extension(reach * (outward * axes[0]), reach * (outward * axes[1]), 0.0);
	lower_margin.x = std::max(lower_margin.x, -extension.x);
	lower_margin.y = std::max(lower_margin.y, -extension.y);
	upper_margin.x = std::max(upper_margin.x, extension.x);
	upper_margin.y = std::max(upper_margin.y, extension.y);
    }
    box = ON_BoundingBox(box.Min() - lower_margin, box.Max() + upper_margin);
    const auto normal = face.NormalAt(face.Domain(0).Mid(), face.Domain(1).Mid());
    const ON_Plane local_axes(band.frame.origin, band.frame.xaxis, band.frame.zaxis);
    ON_Xform axes_to_local, axes_to_world;
    if (!axes_to_local.ChangeBasis(ON_xy_plane, local_axes) || !axes_to_world.ChangeBasis(local_axes, ON_xy_plane))
	return false;
    const auto inward = face.m_bRev ? normal : -normal;
    ON_Plane projection(axes_to_local * (to_world * box.Center()), axes_to_local * inward);
    if (!projection.Transform(axes_to_world))
	return false;
    ON_Xform to_projection;
    if (!to_projection.ChangeBasis(band.frame, projection))
	return false;
    auto window = box;
    if (!window.Transform(to_projection))
	return false;
    auto shell = csg_projected_face_shell(part, blend, projection, window, msgs);
    if (!shell)
	return false;
    std::vector<ON_Plane> planes;
    for (int coordinate = 0; coordinate < static_cast<int>(axes.size()); ++coordinate) {
	const auto &axis = axes[coordinate];
	planes.emplace_back(band.frame.origin + box.Min()[coordinate] * axis, -axis);
	planes.emplace_back(band.frame.origin + box.Max()[coordinate] * axis, axis);
    }
    torus_seam_fit seamed{};
    if (deviation > 0.0 && fit_torus_face(nullptr, seamed, face) && seamed.fit.peak <= deviation) {
	const auto &fit = seamed.fit;
	auto cut = std::make_unique<csg_recipe_node>();
	if (floor_add(*cut, band.guards.bounded(planes)) &&
	    floor_add(*cut, band.guards.cylinder(fit.center, fit.axis, fit.ring_radius, band.frame.origin), CSG_BOOL_INTERSECT) &&
	    floor_add(*cut, floor_primitive(TORUS, fit.center, fit.axis, fit.ring_radius, fit.tube_radius), CSG_BOOL_SUBTRACT) &&
	    check_band_cut(analytic, *cut, *shell, box, to_local, deviation, blend, msgs)) {
	    support_peak = std::max(support_peak, fit.peak);
	    return floor_add(analytic, std::move(cut), CSG_BOOL_SUBTRACT);
	}
    }
    auto patch = std::make_unique<csg_recipe_node>();
    auto exact = std::make_unique<csg_recipe_node>();
    exact->params.csg_type = BREP;
    exact->brep = std::move(shell);
    return floor_add(analytic, band.guards.bounded(planes), CSG_BOOL_SUBTRACT) &&
	floor_add(*patch, band.guards.bounded(std::move(planes))) &&
	floor_add(*patch, std::move(exact), CSG_BOOL_INTERSECT) && floor_add(patches, std::move(patch));
}

using roll_face_samples = std::vector<std::vector<trimmed_face_sample>>;

bool
sample_roll_faces(roll_face_samples &samples, const ON_Brep &part)
{
    constexpr int validation_grid = 37;
    samples.resize(part.m_F.Count());
    for (int index = 0; index < part.m_F.Count(); ++index) {
	if (!sample_trimmed_face(samples[index], part.m_F[index], validation_grid))
	    return false;
    }
    return true;
}

struct oblique_cone_roll {
    ON_Cone cone;
    ON_Plane cap;
    ON_Plane back;
    ON_Plane frame;
    double radius = 0.0;

    static double cone_distance(const ON_Cone &support, const ON_3dPoint &point)
    {
	const auto offset = point - support.ApexPoint();
	const double height = offset * support.Axis();
	return (offset - height * support.Axis()).Length() * cos(support.AngleInRadians()) -
	    height * sin(support.AngleInRadians());
    }

    ON_3dPoint center(const ON_Cone &support, const ON_3dVector &radial) const
    {
	const auto offset_apex = support.ApexPoint() - (radius / sin(support.AngleInRadians())) * support.Axis();
	const auto ray = support.Axis() + tan(support.AngleInRadians()) * radial;
	return offset_apex - ((cap.DistanceTo(offset_apex) + radius) / (ray * cap.Normal())) * ray;
    }

    double rim_radius(const ON_Cone &support, const ON_3dPoint &point, double depth) const;
    floor_node cone_stock(const ON_Cone &support, const csg_recipe_node *window = nullptr) const;
    ON_3dPoint tangency(const ON_Cone &support, const ON_3dVector &radial) const;
    floor_node sector_roll(const ON_Circle &ring, const ON_3dPoint &tangent,
	const floor_guards &guards, std::vector<ON_Plane> window, floor_node cutter = nullptr) const;
    bool match(const floor_topology &topology);
    floor_node recipe(const ON_Brep &part, int sectors) const;

    bool verify(const floor_topology &topology, const roll_face_samples &samples, const csg_recipe_node &root,
	double deviation, struct bu_vls *msgs,
	std::vector<ON_3dPoint> *misses = nullptr) const;
};

double
oblique_cone_roll::rim_radius(const ON_Cone &support, const ON_3dPoint &point, double depth) const
{
    double low = 0.0, high = depth;
    if (cone_distance(support, point) <= 0.0 || cone_distance(support, point - high * cap.Normal()) >= high)
	return 0.0;
    constexpr int radius_iterations = 32;
    for (int iteration = 0; iteration < radius_iterations; ++iteration) {
	const double trial = ON_Interval(low, high).Mid();
	if (cone_distance(support, point - trial * cap.Normal()) > trial)
	    low = trial;
	else
	    high = trial;
    }
    return ON_Interval(low, high).Mid();
}

bool
oblique_cone_roll::match(const floor_topology &topology)
{
    const auto &part = topology.part;
    std::vector<int> rolls, cones, planes;
    for (int index = 0; index < part.m_F.Count(); ++index) {
	if (part.m_F[index].LoopCount() != 1)
	    return false;
	switch (topology.types[index]) {
	    case SURFACE_GENERAL: rolls.push_back(index); break;
	    case SURFACE_CONE: cones.push_back(index); break;
	    case SURFACE_PLANE: planes.push_back(index); break;
	    default: return false;
	}
    }
    if (rolls.empty() || cones.empty() || planes.size() != 2 ||
	!part.m_F[cones.front()].IsCone(&cone, floor_recipe_tol))
	return false;
    for (int index : cones) {
	ON_Cone support;
	if (!part.m_F[index].IsCone(&support, floor_recipe_tol) ||
	    support.ApexPoint().DistanceTo(cone.ApexPoint()) > floor_recipe_tol ||
	    support.Axis().IsParallelTo(cone.Axis(), ON_SQRT_EPSILON) != 1 ||
	    !NEAR_EQUAL(support.AngleInRadians(), cone.AngleInRadians(), ON_SQRT_EPSILON))
	    return false;
    }
    if (topology.mates(planes.front(), SURFACE_GENERAL).empty())
	std::swap(planes.front(), planes.back());
    if (topology.mates(planes.front(), SURFACE_GENERAL).size() != rolls.size() ||
	topology.links[planes.front()].size() != rolls.size() ||
	topology.mates(planes.back(), SURFACE_CONE).size() != cones.size() ||
	topology.links[planes.back()].size() != cones.size() ||
	!part.m_F[planes.front()].IsPlanar(&cap, floor_recipe_tol) ||
	!part.m_F[planes.back()].IsPlanar(&back, floor_recipe_tol))
	return false;
    const auto inside = part.BoundingBox().Center();
    cap = floor_halfspace(cap.Origin(), cap.Normal(), inside);
    back = floor_halfspace(back.Origin(), back.Normal(), inside);
    frame = ON_Plane(back.ClosestPointTo(cone.ApexPoint()), cone.Axis());
    const double angle = cone.AngleInRadians();
    if (!(angle > ON_SQRT_EPSILON && cap.Normal() * cone.Axis() > cos(angle)) ||
	cap.Normal().IsParallelTo(cone.Axis(), ON_SQRT_EPSILON) ||
	back.Normal().IsParallelTo(cone.Axis(), ON_SQRT_EPSILON) != -1)
	return false;

    const double depth = -cap.DistanceTo(back.ClosestPointTo(cone.ApexPoint()));
    if (depth <= floor_recipe_tol)
	return false;
    constexpr int rim_samples = 8;
    const auto sample_rim = [&](int face, const auto &check) {
	const auto &rim = *part.m_F[face].OuterLoop();
	for (int index = 0; index < rim.TrimCount(); ++index) {
	    const auto *edge = rim.Trim(index)->Edge();
	    if (!edge)
		return false;
	    for (int step = 0; step < rim_samples; ++step) {
		const auto point = edge->PointAt(edge->Domain().ParameterAt(static_cast<double>(step) / rim_samples));
		if (!check(point))
		    return false;
	    }
	}
	return true;
    };
    if (!sample_rim(planes.back(), [&](const ON_3dPoint &point) {
	    return fabs(back.DistanceTo(point)) <= floor_recipe_tol && fabs(cone_distance(cone, point)) <= floor_recipe_tol;
	}))
	return false;

    std::vector<double> radii;
    const bool fitted = sample_rim(planes.front(), [&](const ON_3dPoint &point) {
	const double fit = rim_radius(cone, point, depth);
	if (fit <= floor_recipe_tol)
	    return false;
	radii.push_back(fit);
	return true;
    });
    if (!fitted || radii.empty())
	return false;
    const auto middle = radii.begin() + radii.size() / 2;
    std::nth_element(radii.begin(), middle, radii.end());
    radius = *middle;
    return radius > floor_recipe_tol;
}

floor_node
oblique_cone_roll::cone_stock(const ON_Cone &support, const csg_recipe_node *window) const
{
    const auto &axis = support.Axis();
    const auto apex = support.ApexPoint();
    const double slope = tan(support.AngleInRadians());
    double start = (back.Origin() - apex) * axis - radius;

    const auto minimum_distance_rate = [&](const ON_3dVector &normal) {
	return normal * axis - slope * ON_CrossProduct(normal, axis).Length();
    };
    const double rate = minimum_distance_rate(cap.Normal());
    if (start <= floor_recipe_tol || rate <= ON_SQRT_EPSILON)
	return nullptr;
    const double end = (brep_support_tol - cap.DistanceTo(apex)) / rate;
    if (end - start <= floor_recipe_tol)
	return nullptr;
    if (window) {
	constexpr double stock_padding = 8.0 * brep_support_tol;
	double clipped_start = start;
	for (size_t index = 0; index < window->params.plane_cnt; ++index) {
	    const auto &plane = window->planes[index];
	    const ON_3dVector outward(plane[0], plane[1], plane[2]);
	    const double minimum_rate = minimum_distance_rate(outward);
	    if (minimum_rate >= -ON_SQRT_EPSILON)
		continue;
	    const double apex_distance = outward * (apex - ON_3dPoint::Origin) - plane[3];
	    clipped_start = std::max(clipped_start, (stock_padding - apex_distance) / minimum_rate);
	}
	if (end - clipped_start > floor_recipe_tol)
	    start = clipped_start;
    }
    auto stock = floor_primitive(CONE, apex + start * axis, axis, start * slope, end * slope);
    stock->params.height = end - start;
    return stock;
}

ON_3dPoint
oblique_cone_roll::tangency(const ON_Cone &support, const ON_3dVector &radial) const
{
    const double angle = support.AngleInRadians();
    return center(support, radial) - radius * (cos(angle) * radial - sin(angle) * support.Axis());
}

floor_node
oblique_cone_roll::sector_roll(const ON_Circle &ring, const ON_3dPoint &tangent,
    const floor_guards &guards, std::vector<ON_Plane> window, floor_node cutter) const
{
    const double height = -cap.DistanceTo(tangent);
    if (ring.Radius() <= radius || height <= floor_recipe_tol)
	return nullptr;
    const auto &normal = cap.Normal();
    const auto base = ring.Center() - ((ring.Center() - tangent) * normal) * normal;
    auto sector = std::make_unique<csg_recipe_node>();
    if (!floor_add(*sector, floor_primitive(CYLINDER, base, height * normal, ring.Radius())))
	return nullptr;
    if (!window.empty()) {
	window.emplace_back(tangent, -normal);
	window.push_back(cap);
	if (!floor_add(*sector, guards.bounded(std::move(window)), CSG_BOOL_INTERSECT))
	    return nullptr;
    }
    if (!cutter)
	cutter = floor_primitive(TORUS, ring.Center(), normal, ring.Radius(), radius);
    if (!floor_add(*sector, std::move(cutter), CSG_BOOL_SUBTRACT))
	return nullptr;
    return sector;
}

floor_node
oblique_cone_roll::recipe(const ON_Brep &part, int sectors) const
{
    const auto &axis = cone.Axis();
    const auto radial = [&](double angle) {
	return cos(angle) * frame.xaxis + sin(angle) * frame.yaxis;
    };
    const auto guards = bounded_recipe_guards(part, ON_Plane(part.BoundingBox().Center(), axis));
    auto solid = std::make_unique<csg_recipe_node>();
    if (!floor_add(*solid, cone_stock(cone)))
	return nullptr;
    const double span = (2.0 * ON_PI) / sectors;
    for (int index = 0; index < sectors; ++index) {
	const auto first = radial(span * index);
	const auto last = radial(span * (index + 1));
	const auto mid = radial(span * (index + 0.5));
	ON_Circle ring;
	if (!ring.Create(center(cone, first), center(cone, mid), center(cone, last)) ||
	    !floor_add(*solid, sector_roll(ring, tangency(cone, mid), guards,
		{ON_Plane(frame.origin, ON_CrossProduct(first, axis)), ON_Plane(frame.origin, ON_CrossProduct(axis, last))})))
	    return nullptr;
    }
    if (!floor_add(*solid, guards.bounded({cap, back}), CSG_BOOL_INTERSECT))
	return nullptr;
    return solid;
}

bool
oblique_cone_roll::verify(const floor_topology &topology, const roll_face_samples &samples, const csg_recipe_node &root,
    double deviation, struct bu_vls *msgs,
    std::vector<ON_3dPoint> *misses) const
{
    const auto &part = topology.part;
    const auto contains = [&](const ON_3dPoint &point) { return brep_csg::band_recipe_contains(root, point); };
    const double nudge = ON_ZERO_TOLERANCE * part.BoundingBox().Diagonal().Length();
    const auto rim_radial = [&](const ON_Plane &plane, const ON_3dPoint &point) {
	const auto axial = frame.origin - (plane.DistanceTo(frame.origin) / (plane.Normal() * frame.zaxis)) * frame.zaxis;
	return (point - axial).UnitVector();
    };
    const auto check_rim = [&](const ON_Plane &plane, const ON_3dPoint &sample) {
	const auto projected = plane.ClosestPointTo(sample);
	const auto radial = rim_radial(plane, projected);
	const auto point = projected - nudge * plane.Normal();
	return contains(point - deviation * radial) && !contains(point + deviation * radial);
    };
    const auto near_cap = [&](const ON_Plane &plane, const ON_3dPoint &point) {
	const double depth = fabs(plane.DistanceTo(point) + nudge);
	if (depth >= deviation)
	    return false;
	const auto projected = plane.ClosestPointTo(point);
	const auto inward = projected - nudge * plane.Normal();
	const double radial_budget = sqrt((deviation - depth) * (deviation + depth));
	return contains(inward) || contains(inward - radial_budget * rim_radial(plane, projected));
    };
    for (int index = 0; index < part.m_F.Count(); ++index) {
	const auto &face = part.m_F[index];
	const auto report_miss = [&](const ON_3dPoint &point, const char *kind) {
	    if (misses) {
		misses->push_back(point);
		return;
	    }
	    if (msgs)
		bu_vls_printf(msgs, "Oblique cone roll %s check failed at face %d (%.9g, %.9g, %.9g)\n",
		    kind, index, point.x, point.y, point.z);
	};
	bool checked = false;
	for (const auto &sample : samples[index]) {
	    if (topology.types[index] == SURFACE_CONE && back.DistanceTo(sample.position) > floor_recipe_tol)
		continue;
	    if (sample.on_trim && topology.types[index] == SURFACE_PLANE) {
		const auto &plane = fabs(cap.DistanceTo(sample.position)) < fabs(back.DistanceTo(sample.position)) ? cap : back;
		if (!check_rim(plane, sample.position)) {
		    report_miss(sample.position, "rim");
		    if (!misses)
			return false;
		}
		continue;
	    }
	    const auto normal = face.m_bRev ? -sample.normal : sample.normal;
	    if (topology.types[index] == SURFACE_PLANE) {
		const auto &plane = fabs(cap.DistanceTo(sample.position)) < fabs(back.DistanceTo(sample.position)) ? cap : back;
		if (!near_cap(plane, sample.position) || contains(sample.position + deviation * normal)) {
		    report_miss(sample.position, "cap");
		    if (!misses)
			return false;
		}
		checked = true;
		continue;
	    }
	    const auto inside = sample.position - deviation * normal;
	    if ((!contains(inside) && !near_cap(cap, sample.position) && !near_cap(back, sample.position)) ||
		contains(sample.position + deviation * normal)) {
		report_miss(sample.position, sample.on_trim ? "trim" : "interior");
		if (!misses)
		    return false;
	    }
	    checked |= !sample.on_trim;
	}
	if (!checked)
	    return false;
    }
    return !misses || misses->empty();
}

struct rim_span {
    const ON_BrepEdge *edge;
    ON_Interval domain;
    ON_3dPoint start;
    ON_3dPoint end;
};

std::vector<rim_span>
sample_rim_spans(const ON_BrepLoop &rim, ON_BoundingBox *bounds = nullptr)
{
    std::vector<rim_span> spans;
    constexpr int spans_per_edge = 16;
    for (int index = 0; index < rim.TrimCount(); ++index) {
	const auto *edge = rim.Trim(index)->Edge();
	if (!edge)
	    return {};
	const auto domain = edge->Domain();
	auto start = edge->PointAtStart();
	for (int step = 0; step < spans_per_edge; ++step) {
	    const auto range = ON_Interval(domain.ParameterAt(static_cast<double>(step) / spans_per_edge),
		domain.ParameterAt(static_cast<double>(step + 1) / spans_per_edge));
	    const auto end = edge->PointAt(range.Max());
	    spans.push_back({edge, range, start, end});
	    if (bounds)
		bounds->Set(start, bounds->IsValid());
	    start = end;
	}
    }
    return spans;
}

bool
rim_station(ON_3dPoint &hit, const std::vector<rim_span> &spans, const ON_Plane &frame, const ON_3dVector &radial)
{
    const auto cross = ON_CrossProduct(frame.zaxis, radial);
    const auto distance = [&](const ON_3dPoint &point) { return (point - frame.origin) * cross; };
    const double roundoff = ON_ZERO_TOLERANCE * std::max(1.0, frame.origin.MaximumCoordinate());
    bool found = false;
    for (const auto &span : spans) {
	const double first = distance(span.start), last = distance(span.end);
	ON_3dPoint point;
	if (NEAR_ZERO(first, roundoff)) {
	    point = span.start;
	} else if (NEAR_ZERO(last, roundoff)) {
	    point = span.end;
	} else {
	    if ((first < 0.0) == (last < 0.0))
		continue;
	    ON_Interval domain = span.domain;
	    constexpr int crossing_iterations = 32;
	    for (int step = 0; step < crossing_iterations; ++step) {
		const auto mid = span.edge->PointAt(domain.Mid());
		if ((distance(mid) < 0.0) == (first < 0.0))
		    domain.Set(domain.Mid(), domain.Max());
		else
		    domain.Set(domain.Min(), domain.Mid());
	    }
	    point = span.edge->PointAt(domain.Mid());
	}
	if ((point - frame.origin) * radial <= 0.0)
	    continue;
	if (found && hit.DistanceTo(point) > floor_recipe_tol)
	    return false;
	hit = point;
	found = true;
    }
    return found;
}

floor_node
bounded_roll_cutter(const ON_Circle &ring, const ON_3dVector &axis, double tube, const std::vector<ON_Plane> &window)
{
    const double inner = ring.Radius() - tube;
    const double outer = ring.Radius() + tube;
    if (inner <= floor_recipe_tol)
	return nullptr;
    constexpr double turn = 2.0 * ON_PI;
    const ON_Plane frame(ring.Center(), axis);
    struct angular_constraint {
	ON_2dVector normal;
	double limit;
    };
    std::vector<angular_constraint> constraints;
    std::vector<double> events{0.0, turn};
    for (const auto &plane : window) {
	const auto &normal = plane.Normal();
	const ON_2dVector radial(normal * frame.xaxis, normal * frame.yaxis);
	const double amplitude = radial.Length();
	const double offset = brep_support_tol - plane.DistanceTo(ring.Center()) + tube * std::abs(normal * axis);
	const double limit = offset / (offset < 0.0 ? outer : inner);
	if (limit >= amplitude)
	    continue;
	if (limit <= -amplitude)
	    return nullptr;
	constraints.push_back({radial, limit});
	const double azimuth = std::atan2(radial.y, radial.x);
	const double half = std::acos(limit / amplitude);
	for (double angle : {azimuth - half, azimuth + half})
	    events.push_back(angle < 0.0 ? angle + turn : angle);
    }
    std::sort(events.begin(), events.end());
    const auto inside = [&](double angle) {
	const ON_2dVector direction(std::cos(angle), std::sin(angle));
	return std::all_of(constraints.begin(), constraints.end(), [&](const angular_constraint &constraint) {
	    return constraint.normal * direction <= constraint.limit + ON_ZERO_TOLERANCE;
	});
    };
    std::vector<ON_Interval> spans;
    for (size_t index = 0; index < events.size(); ++index) {
	const double first = events[index];
	if (index + 1 < events.size() && inside(0.5 * (first + events[index + 1])))
	    spans.emplace_back(first, events[index + 1]);
	else if (inside(first))
	    spans.emplace_back(first, first);
    }
    if (spans.empty())
	return nullptr;
    double gap = spans.front().Min() + turn - spans.back().Max();
    double start = spans.front().Min();
    for (size_t index = 1; index < spans.size(); ++index) {
	const double width = spans[index].Min() - spans[index - 1].Max();
	if (width > gap) {
	    gap = width;
	    start = spans[index].Min();
	}
    }
    const double padding = std::atan2(brep_support_tol, inner);
    const double sweep = turn - gap + 2.0 * padding;
    if (sweep >= ON_PI)
	return nullptr;
    start -= padding;
    auto cutter = floor_primitive(REVOLUTION, ring.Center(), axis, ring.Radius(), tube);
    cutter->params.angle = sweep;
    const auto radial = std::cos(start) * frame.xaxis + std::sin(start) * frame.yaxis;
    BN_VMOVE(cutter->params.u_vec, radial);
    return cutter;
}

struct drafted_roll_sector {
    ON_Cone support;
    ON_Circle rim;
    ON_3dVector middle_radial;
    std::vector<ON_Plane> window;
    double radius = 0.0;
};

bool
fit_drafted_roll_sector(drafted_roll_sector &patch, const oblique_cone_roll &layout,
    const std::vector<rim_span> &profile, const std::vector<rim_span> &cap, double draft,
    const ON_Interval &sector)
{
    const auto &frame = layout.frame;
    const auto &axis = frame.zaxis;
    std::array<ON_3dVector, 3> radials;
    std::array<ON_3dPoint, 3> points, rim;
    for (size_t sample = 0; sample < radials.size(); ++sample) {
	const double angle = sector.ParameterAt(static_cast<double>(sample) / (radials.size() - 1));
	radials[sample] = cos(angle) * frame.xaxis + sin(angle) * frame.yaxis;
	if (!rim_station(points[sample], profile, frame, radials[sample]) ||
	    !rim_station(rim[sample], cap, frame, radials[sample]))
	    return false;
	points[sample] = layout.back.ClosestPointTo(points[sample]);
	rim[sample] = layout.cap.ClosestPointTo(rim[sample]);
    }

    ON_Circle circle;
    if (!circle.Create(points.front(), points[1], points.back()) ||
	circle.Center().DistanceTo(frame.origin) >= circle.Radius())
	return false;
    const double height = circle.Radius() / tan(draft);
    patch.support = ON_Cone(ON_Plane(circle.Center() - height * axis, axis), height, circle.Radius());
    patch.radius = layout.rim_radius(patch.support, rim[1], -layout.cap.DistanceTo(frame.origin));
    if (patch.radius <= floor_recipe_tol || !patch.rim.Create(rim.front(), rim[1], rim.back()))
	return false;
    patch.middle_radial = (points[1] - circle.Center()).UnitVector();
    patch.window = {ON_Plane(frame.origin, ON_CrossProduct(radials.front(), axis)),
	ON_Plane(frame.origin, ON_CrossProduct(axis, radials.back())), layout.back, layout.cap};
    return true;
}

floor_node
make_drafted_roll_sector(const oblique_cone_roll &layout, const floor_guards &guards, drafted_roll_sector patch)
{
    patch.rim.Translate(-layout.radius * layout.cap.Normal());
    auto cutter = bounded_roll_cutter(patch.rim, layout.cap.Normal(), layout.radius, patch.window);
    auto stock = layout.sector_roll(patch.rim, layout.tangency(patch.support, patch.middle_radial), guards, {}, std::move(cutter));
    auto sector = std::make_unique<csg_recipe_node>();
    auto window = guards.bounded(std::move(patch.window));
    if (!stock || !window || !floor_add(*stock, layout.cone_stock(patch.support, window.get())) ||
     !floor_add(*sector, std::move(window)) ||
	!floor_add(*sector, std::move(stock), CSG_BOOL_INTERSECT))
	return nullptr;
    return sector;
}

floor_node
drafted_roll_sectors(oblique_cone_roll &layout, const floor_guards &guards, const std::vector<rim_span> &profile,
    const std::vector<rim_span> &cap, double draft, const std::vector<ON_Interval> &sectors)
{
    std::vector<drafted_roll_sector> patches;
    std::vector<double> radii;
    for (const auto &sector : sectors) {
	drafted_roll_sector patch;
	if (!fit_drafted_roll_sector(patch, layout, profile, cap, draft, sector))
	    return nullptr;
	radii.push_back(patch.radius);
	patches.push_back(std::move(patch));
    }
    const auto median = radii.begin() + radii.size() / 2;
    std::nth_element(radii.begin(), median, radii.end());
    layout.radius = *median;
    auto solid = std::make_unique<csg_recipe_node>();
    for (auto &patch : patches) {
	if (!floor_add(*solid, make_drafted_roll_sector(layout, guards, std::move(patch))))
	    return nullptr;
    }
    return solid;
}

bool
refine_roll_sectors(std::vector<ON_Interval> &sectors, const ON_Plane &frame,
    const std::vector<ON_3dPoint> &misses, double deviation, size_t max_sectors)
{
    std::vector<bool> split(sectors.size(), false);
    constexpr double turn = 2.0 * ON_PI;
    for (const auto &point : misses) {
	const auto offset = point - frame.origin;
	const double horizontal = offset * frame.xaxis, vertical = offset * frame.yaxis;
	const double radial = std::hypot(horizontal, vertical);
	if (radial <= deviation)
	    return false;
	double azimuth = atan2(vertical, horizontal);
	if (azimuth < 0.0)
	    azimuth += turn;
	const double margin = asin(deviation / radial);
	for (size_t index = 0; index < sectors.size(); ++index) {
	    const ON_Interval expanded(sectors[index].Min() - margin, sectors[index].Max() + margin);
	    split[index] = split[index] || expanded.Includes(azimuth) ||
		expanded.Includes(azimuth - turn) || expanded.Includes(azimuth + turn);
	}
    }
    const size_t extra = std::count(split.begin(), split.end(), true);
    if (!extra || sectors.size() + extra > max_sectors)
	return false;
    std::vector<ON_Interval> refined;
    refined.reserve(sectors.size() + extra);
    for (size_t index = 0; index < sectors.size(); ++index) {
	const auto &sector = sectors[index];
	if (split[index]) {
	    refined.emplace_back(sector.Min(), sector.Mid());
	    refined.emplace_back(sector.Mid(), sector.Max());
	} else {
	    refined.push_back(sector);
	}
    }
    sectors.swap(refined);
    return true;
}

bool
count_roll_nodes(const csg_recipe_node &node, int &available)
{
    if (available <= 0)
	return false;
    --available;
    return std::all_of(node.children.begin(), node.children.end(), [&](const auto &child) {
	return count_roll_nodes(*child, available);
    });
}

floor_node
drafted_roll_recipe(const floor_topology &topology, struct bu_vls *msgs, double deviation, int object_budget)
{
    const auto &part = topology.part;
    std::vector<int> planes;
    for (int index = 0; index < part.m_F.Count(); ++index) {
	if (part.m_F[index].LoopCount() != 1)
	    return nullptr;
	if (topology.types[index] == SURFACE_PLANE)
	    planes.push_back(index);
	else if (topology.types[index] != SURFACE_GENERAL)
	    return nullptr;
    }
    if (planes.size() != 2)
	return nullptr;
    for (int back_index : planes) {
	const int cap_index = back_index == planes.front() ? planes.back() : planes.front();
	const auto walls = topology.mates(back_index, SURFACE_GENERAL);
	const auto rolls = topology.mates(cap_index, SURFACE_GENERAL);
	if (walls.empty() || rolls.empty() || walls.size() + rolls.size() + planes.size() !=
	    static_cast<size_t>(part.m_F.Count()) || std::any_of(walls.begin(), walls.end(), [&](int face) {
		return topology.links[cap_index].count(face);
	    }))
	    return nullptr;
	oblique_cone_roll layout;
	if (!part.m_F[back_index].IsPlanar(&layout.back, floor_recipe_tol) ||
	    !part.m_F[cap_index].IsPlanar(&layout.cap, floor_recipe_tol))
	    return nullptr;
	const auto inside = part.BoundingBox().Center();
	layout.back = floor_halfspace(layout.back.origin, layout.back.Normal(), inside);
	layout.cap = floor_halfspace(layout.cap.origin, layout.cap.Normal(), inside);
	const auto axis = -layout.back.Normal();
	const double cap_alignment = layout.cap.Normal() * axis;
	if (cap_alignment <= 0.0 || layout.cap.Normal().IsParallelTo(axis, ON_SQRT_EPSILON))
	    return nullptr;
	std::vector<double> tilts;
	constexpr int draft_grid = 5;
	for (int face : walls) {
	    const auto &wall = part.m_F[face];
	    std::vector<trimmed_face_sample> samples;
	    if (!sample_trimmed_face(samples, wall, draft_grid))
		return nullptr;
	    for (const auto &sample : samples) {
		if (!sample.on_trim)
		    tilts.push_back((wall.m_bRev ? sample.normal : -sample.normal) * axis);
	    }
	}
	if (tilts.empty())
	    continue;
	const auto median = tilts.begin() + tilts.size() / 2;
	std::nth_element(tilts.begin(), median, tilts.end());
	if (*median <= ON_SQRT_EPSILON || *median >= 1.0)
	    continue;
	const double draft = asin(*median);
	if (cap_alignment <= cos(draft))
	    continue;
	ON_BoundingBox profile_bounds;
	const auto profile = sample_rim_spans(*part.m_F[back_index].OuterLoop(), &profile_bounds);
	const auto cap = sample_rim_spans(*part.m_F[cap_index].OuterLoop());
	if (profile.empty() || cap.empty() || !profile_bounds.IsValid())
	    return nullptr;
	layout.frame = ON_Plane(layout.back.ClosestPointTo(profile_bounds.Center()), axis);
	if (layout.cap.DistanceTo(layout.frame.origin) >= -floor_recipe_tol)
	    continue;
	roll_face_samples samples;
	if (!sample_roll_faces(samples, part))
	    return nullptr;
	constexpr int initial_sectors = 16;
	constexpr size_t max_sectors = 64;
	constexpr int refinement_rounds = 3;
	const double step = (2.0 * ON_PI) / initial_sectors;
	const auto guards = bounded_recipe_guards(part, ON_Plane(part.BoundingBox().Center(), axis));
	std::vector<ON_Interval> sectors;
	for (int index = 0; index < initial_sectors; ++index)
	    sectors.emplace_back(index * step, (index + 1) * step);
	for (int round = 0; round <= refinement_rounds; ++round) {
	    auto root = drafted_roll_sectors(layout, guards, profile, cap, draft, sectors);
	    int available = object_budget;
	    if (!root || !count_roll_nodes(*root, available))
		break;
	    std::vector<ON_3dPoint> misses;
	    if (!layout.verify(topology, samples, *root, deviation, nullptr, &misses)) {
		if (round == refinement_rounds || !refine_roll_sectors(sectors, layout.frame, misses, deviation, max_sectors))
		    break;
		continue;
	    }
	    const size_t refined_count = sectors.size();
	    for (size_t index = 0; index + 1 < sectors.size();) {
		const ON_Interval merged(sectors[index].Min(), sectors[index + 1].Max());
		drafted_roll_sector patch;
		if (merged.Length() >= ON_PI || !fit_drafted_roll_sector(patch, layout, profile, cap, draft, merged)) {
		    ++index;
		    continue;
		}
		auto replacement = make_drafted_roll_sector(layout, guards, std::move(patch));
		if (!replacement) {
		    ++index;
		    continue;
		}
		auto &children = root->children;
		auto left = std::move(children[index]);
		auto right = std::move(children[index + 1]);
		replacement->params.bool_op = left->params.bool_op;
		children[index] = std::move(replacement);
		children.erase(children.begin() + index + 1);
		if (layout.verify(topology, samples, *root, deviation, nullptr)) {
		    sectors[index] = merged;
		    sectors.erase(sectors.begin() + index + 1);
		    continue;
		}
		children[index] = std::move(left);
		children.insert(children.begin() + index + 1, std::move(right));
		++index;
	    }
	    if (msgs && sectors.size() < refined_count)
		bu_vls_printf(msgs, "Coalesced drafted roll sectors from %zu to %zu\n", refined_count, sectors.size());
	    if (msgs)
		bu_vls_printf(msgs, "Approximated a drafted profile roll with %zu bounded cone and torus sectors (sampled within %.9g mm)\n",
		    sectors.size(), deviation);
	    root->guard_union = true;
	    return root;
	}
    }
    return nullptr;
}

}

bool
brep_csg::try_oblique_roll(struct bu_vls *msgs, struct subbrep_island_data &island, double deviation)
{
    if (deviation <= 0.0 || island.island_loops_cnt != island.island_faces_cnt)
	return false;
    const auto *types = static_cast<const surface_t *>(island.face_surface_types);
    int planes = 0, blends = 0;
    for (int index = 0; index < island.island_faces_cnt; ++index) {
	switch (types[island.island_faces[index]]) {
	    case SURFACE_PLANE: ++planes; break;
	    case SURFACE_GENERAL: ++blends; break;
	    case SURFACE_CONE: break;
	    default: return false;
	}
    }
    if (planes != 2 || !blends)
	return false;
    const int object_budget = csg_approximate_object_limit - *island.obj_cnt;
    if (object_budget <= 0)
	return false;
    std::unique_ptr<ON_Brep> part(subbrep_make_brep_from_loops(island.brep,
	island.island_loops, island.island_loops_cnt, island.fil, island.fil_cnt));
    if (!part || part->m_F.Count() != island.island_faces_cnt || !part->IsValid() || !part->IsSolid())
	return false;
    const floor_topology topology(*part);
    oblique_cone_roll roll;
    if (!roll.match(topology)) {
	if (auto root = drafted_roll_recipe(topology, msgs, deviation, object_budget)) {
	    replace_nested_nucleus(island, std::move(root), CSG_BOOL_UNION);
	    return true;
	}
	return false;
    }
    roll_face_samples samples;
    if (!sample_roll_faces(samples, *part))
	return false;
    constexpr std::array<int, 3> sector_counts{8, 16, 32};
    for (int sectors : sector_counts) {
	auto root = roll.recipe(*part, sectors);
	int available = object_budget;
	if (!root || !count_roll_nodes(*root, available))
	    return false;
	if (!roll.verify(topology, samples, *root, deviation, sectors == sector_counts.back() ? msgs : nullptr))
	    continue;
	if (msgs)
	    bu_vls_printf(msgs, "Approximated an oblique cone roll with %d bounded torus sectors (sampled within %.9g mm)\n",
		sectors, deviation);
	replace_nested_nucleus(island, std::move(root), CSG_BOOL_UNION);
	return true;
    }
    return false;
}

struct subbrep_island_data *
brep_csg::recognize_blend_band(const ON_Brep &part, int &next_id, struct bu_vls *msgs, double deviation)
{
    const auto reject = [&](const char *reason, int face = -1) -> struct subbrep_island_data * {
	if (msgs)
	    bu_vls_printf(msgs, "Blend band recipe rejected: %s (face %d)\n", reason, face);
	return nullptr;
    };
    band_layout band(part);
    if (!band.match())
	return reject("cap and pocket layout");
    for (int blend : band.blends) {
	const auto planes = band.topology.mates(blend, SURFACE_PLANE);
	const auto rounds = band.topology.mates(blend, SURFACE_CYLINDER);
	if (planes.size() != 1 || !band.axial_walls.count(planes.front()) || rounds.size() != 3 ||
	    band.topology.links[blend].size() != planes.size() + rounds.size())
	    return reject("blend trim neighborhood", blend);
    }

    std::vector<ON_Plane> stock{band.top, band.bottom};
    std::set<int> used{band.top_cap, band.bottom_cap};
    for (const auto &wall : band.walls) {
	stock.push_back(wall.second);
	used.insert(wall.first);
    }
    std::array<floor_node, band_cell_count> cells;
    for (size_t index = 0; index < cells.size(); ++index) {
	auto planes = stock;
	planes.emplace_back(band.frame.origin, (index & 1) ? -band.frame.xaxis : band.frame.xaxis);
	planes.emplace_back(band.frame.origin, (index & 2) ? -band.frame.yaxis : band.frame.yaxis);
	cells[index] = std::make_unique<csg_recipe_node>();
	if (!floor_add(*cells[index], band.guards.bounded(std::move(planes))))
	    return reject("quadrant stock");
    }
    const auto face_cell = [&](int index) -> csg_recipe_node & {
	const auto &loop = *part.m_F[index].OuterLoop();
	ON_3dVector sum = ON_3dVector::ZeroVector;
	for (int trim = 0; trim < loop.TrimCount(); ++trim)
	    sum += loop.Trim(trim)->Vertex(0)->Point() - ON_3dPoint::Origin;
	return *cells[band.cell(ON_3dPoint::Origin + sum / loop.TrimCount())];
    };
    for (int index : band.tori) {
	if (!band.pocket(face_cell(index), index, used))
	    return reject("cone and torus pocket", index);
    }
    for (int index : band.top_rounds) {
	if (!band.wall_round(face_cell(index), index, true, used))
	    return reject("upper wall round", index);
    }
    for (int index : band.bottom_rounds) {
	if (!band.wall_round(face_cell(index), index, false, used))
	    return reject("lower wall round", index);
    }
    for (int index = 0; index < part.m_F.Count(); ++index) {
	if (used.count(index) || band.topology.types[index] == SURFACE_GENERAL)
	    continue;
	if (band.topology.types[index] != SURFACE_CYLINDER || !band.lip(face_cell(index), index, used))
	    return reject("unmatched support or lip", index);
    }
    auto analytic = std::make_unique<csg_recipe_node>();
    auto cell_union = std::make_unique<csg_recipe_node>();
    for (auto &cell : cells)
	floor_add(*cell_union, std::move(cell));
    floor_add(*analytic, std::move(cell_union));
    auto patches = std::make_unique<csg_recipe_node>();
    double support_peak = 0.0;
    for (int blend : band.blends) {
	if (!band_blend_patch(*analytic, *patches, band, blend, msgs, deviation, support_peak))
	    return reject("blend patch", blend);
    }
    const size_t exact_patches = patches->children.size();
    const size_t fitted_patches = band.blends.size() - exact_patches;
    auto root = std::make_unique<csg_recipe_node>();
    floor_add(*root, std::move(analytic));

    if (exact_patches) {
	floor_add(*root, std::move(patches));
	if (msgs)
	    bu_vls_printf(msgs, "Localized blend band to %zu windowed exact BRep shells\n", exact_patches);
    }
    if (msgs && fitted_patches)
	bu_vls_printf(msgs, "Approximated %zu blend-band patches with seam-constrained tori (sampled support maximum %.9g mm)\n",
	    fitted_patches, support_peak);
    return make_nested_partition_recipe(part, std::move(root), next_id);
}
