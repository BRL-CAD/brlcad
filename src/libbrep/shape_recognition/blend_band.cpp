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
