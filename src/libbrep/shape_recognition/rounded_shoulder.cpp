/*           R O U N D E D _ S H O U L D E R . C P P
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
using brep_csg::offset_face_footprint;
using brep_csg::outward_support_plane;
using brep_csg::partition_edge_arc;
using brep_csg::replace_nested_nucleus;

namespace {

struct capsule_end {
    ON_Torus torus;
    ON_Arc base_rim, shoulder_rim, top_rim;
    int wall = -1;
};

floor_node
rounded_capsule_recipe(const ON_Brep &part, struct bu_vls *msgs)
{
    const auto reject = [&](const char *reason) -> floor_node {
	if (msgs)
	    bu_vls_printf(msgs, "Rounded capsule shoulder rejected: %s\n", reason);
	return nullptr;
    };
    floor_topology topology(part);
    std::vector<int> tori, planes;
    for (int index = 0; index < part.m_F.Count(); ++index) {
	switch (topology.types[index]) {
	    case SURFACE_TORUS: tori.push_back(index); break;
	    case SURFACE_PLANE: planes.push_back(index); break;
	    case SURFACE_CYLINDER: break;
	    default: return nullptr;
	}
    }
    constexpr size_t capsule_sides = 2;
    using capsule_pair = std::array<ON_3dPoint, capsule_sides>;
    std::array<capsule_end, capsule_sides> ends;
    if (tori.size() != ends.size() || planes.size() != 2 * ends.size())
	return nullptr;
    const auto low_planes = topology.mates(tori.front(), SURFACE_PLANE);
    const auto high_planes = topology.mates(tori.back(), SURFACE_PLANE);
    if (low_planes.size() != 1 || low_planes != high_planes)
	return reject("no common base plane");
    const int base = low_planes.front();
    auto rails = topology.mates(base, SURFACE_CYLINDER);
    ON_Plane bottom;
    if (rails.size() != ends.size() || topology.links[base].size() != rails.size() + tori.size() ||
	!part.m_F[base].IsPlanar(&bottom, floor_recipe_tol))
	return reject("base ring");
    for (size_t side = 0; side < ends.size(); ++side) {
	const int torus_index = tori[side];
	auto &end = ends[side];
	const auto cylinders = topology.mates(torus_index, SURFACE_CYLINDER);
	if (cylinders.size() != 1 + rails.size() || topology.links[torus_index].size() != 1 + cylinders.size() ||
	    !part.m_F[torus_index].IsTorus(&end.torus, floor_recipe_tol) || !topology.rim(end.base_rim, torus_index, base))
	    return reject("end shoulder adjacency");
	for (int cylinder : cylinders) {
	    if (std::find(rails.begin(), rails.end(), cylinder) == rails.end())
		end.wall = cylinder;
	}
	if (end.wall < 0 || !topology.rim(end.shoulder_rim, torus_index, end.wall))
	    return reject("shoulder rim");
    }
    const auto &first = ends.front().torus;
    const auto &last = ends.back().torus;
    const auto center = first.Center() + 0.5 * (last.Center() - first.Center());
    auto along = last.Center() - first.Center();
    const double radius = first.MajorRadius();
    const double roll = first.MinorRadius();
    const double upper_radius = radius - roll;
    auto up = bottom.Normal();
    if (bottom.DistanceTo(center) < 0.0)
	up = -up;
    if (upper_radius <= floor_recipe_tol || along.Length() <= floor_recipe_tol || !along.Unitize() ||
	!along.IsPerpendicularTo(up, ON_SQRT_EPSILON))
	return reject("end axis or shoulder radius");
    const auto across = ON_CrossProduct(up, along);
    const auto &front = ends.front();
    const auto &back = ends.back();
    int top = -1;
    for (int plane : topology.mates(front.wall, SURFACE_PLANE)) {
	ON_Plane support;
	if (topology.links[back.wall].count(plane) && part.m_F[plane].IsPlanar(&support, floor_recipe_tol) &&
	    band_parallel(support.Normal(), up)) {
	    if (top >= 0)
		return nullptr;
	    top = plane;
	}
    }
    if (top < 0 || topology.links[top].size() != 2 * ends.size())
	return reject("no common top plane");
    ON_Plane ceiling;
    if (!part.m_F[top].IsPlanar(&ceiling, floor_recipe_tol))
	return nullptr;
    const double height = (ceiling.origin - center) * up;
    if (height <= floor_recipe_tol || !NEAR_EQUAL((center - bottom.origin) * up, roll, floor_recipe_tol))
	return reject("station offsets");

    capsule_pair centers{first.Center(), last.Center()};
    std::set<int> side_planes;
    for (size_t side = 0; side < ends.size(); ++side) {
	auto &end = ends[side];
	const auto &site = centers[side];
	const auto outward = side == 0 ? -along : along;
	ON_Cylinder cylinder;
	if (!band_parallel(end.torus.Axis(), up) || !NEAR_EQUAL(end.torus.MajorRadius(), radius, floor_recipe_tol) ||
	    !NEAR_EQUAL(end.torus.MinorRadius(), roll, floor_recipe_tol) ||
	    end.base_rim.Center().DistanceTo(site - roll * up) > floor_recipe_tol ||
	    end.shoulder_rim.Center().DistanceTo(site) > floor_recipe_tol ||
	    !topology.rim(end.top_rim, end.wall, top) || end.top_rim.Center().DistanceTo(site + height * up) > floor_recipe_tol ||
	    !part.m_F[end.wall].IsCylinder(&cylinder, floor_recipe_tol) || !band_parallel(cylinder.Axis(), up) ||
	    !NEAR_EQUAL(cylinder.circle.Radius(), upper_radius, floor_recipe_tol) ||
	    ON_CrossProduct(cylinder.Center() - site, up).Length() > floor_recipe_tol)
	    return reject("end supports");
	for (const auto *rim : {&end.base_rim, &end.shoulder_rim, &end.top_rim}) {
	    const double expected = rim == &end.base_rim ? radius : upper_radius;
	    if (!NEAR_EQUAL(rim->AngleRadians(), ON_PI, ON_SQRT_EPSILON) ||
		!band_parallel(rim->plane.Normal(), up) || !NEAR_EQUAL(rim->Radius(), expected, floor_recipe_tol) ||
		rim->MidPoint().DistanceTo(rim->Center() + expected * outward) > floor_recipe_tol)
		return reject("end rim sweep");
	}
    }
    const double diagonal = sqrt(0.5);
    std::set<bool> rail_sides;
    for (int round : rails) {
	ON_Cylinder cylinder;
	const auto neighbors = topology.mates(round, SURFACE_PLANE);
	if (neighbors.size() != ends.size() || topology.links[round].size() != neighbors.size() + tori.size() ||
	    !part.m_F[round].IsCylinder(&cylinder, floor_recipe_tol) || !band_parallel(cylinder.Axis(), along) ||
	    !NEAR_EQUAL(cylinder.circle.Radius(), roll, floor_recipe_tol))
	    return reject("rail supports");
	const int wall = neighbors.front() == base ? neighbors.back() : neighbors.front();
	ON_Plane support;
	if (!side_planes.insert(wall).second || !topology.links[top].count(wall) ||
	    !topology.links[front.wall].count(wall) || !topology.links[back.wall].count(wall) ||
	    !part.m_F[wall].IsPlanar(&support, floor_recipe_tol) || !band_parallel(support.Normal(), across))
	    return reject("side wall adjacency");
	const auto outward = (cylinder.Center() - center) * across > 0.0 ? across : -across;
	if (!NEAR_ZERO(support.DistanceTo(center + upper_radius * outward), floor_recipe_tol) ||
	    !rail_sides.insert(outward * across > 0.0).second)
	    return reject("side wall tangency");
	for (size_t side = 0; side < ends.size(); ++side) {
	    ON_Arc rim;
	    const auto axis_point = centers[side] + radius * outward;
	    if (!topology.rim(rim, round, tori[side]) || !band_parallel(rim.plane.Normal(), along) ||
		!NEAR_EQUAL(rim.AngleRadians(), ON_PI / 2.0, ON_SQRT_EPSILON) ||
		!NEAR_EQUAL(rim.Radius(), roll, floor_recipe_tol) || rim.Center().DistanceTo(axis_point) > floor_recipe_tol ||
		ON_CrossProduct(cylinder.Center() - axis_point, along).Length() > floor_recipe_tol ||
		rim.MidPoint().DistanceTo(axis_point - (roll * diagonal) * (up + outward)) > floor_recipe_tol)
		return reject("rail rim");
	}
    }

    const auto guards = bounded_recipe_guards(part, ON_Plane(center, along, across));
    const auto capsule = [&](double lower, double upper, double width) -> floor_node {
	std::vector<ON_Plane> bounds{
	    ON_Plane(centers.front(), -along), ON_Plane(centers.back(), along),
	    ON_Plane(center + width * across, across), ON_Plane(center - width * across, -across),
	    ON_Plane(center + lower * up, -up), ON_Plane(center + upper * up, up)
	};
	auto chunk = std::make_unique<csg_recipe_node>();
	if (!floor_add(*chunk, guards.bounded(std::move(bounds))))
	    return nullptr;
	for (const auto &site : centers)
	    floor_add(*chunk, floor_primitive(CYLINDER, site + lower * up, (upper - lower) * up, width));
	return chunk;
    };
    auto shoulder = std::make_unique<csg_recipe_node>();
    if (!floor_add(*shoulder, capsule(-roll, 0.0, radius)))
	return nullptr;
    for (size_t side = 0; side < ends.size(); ++side) {
	const auto &site = centers[side];
	auto cut = std::make_unique<csg_recipe_node>();
	if (!floor_add(*cut, floor_primitive(TORUS, site, up, radius, roll)) ||
	    !floor_add(*cut, guards.bounded({ON_Plane(site, side == 0 ? along : -along)}), CSG_BOOL_INTERSECT) ||
	    !floor_add(*shoulder, std::move(cut), CSG_BOOL_SUBTRACT))
	    return nullptr;
    }
    for (auto outward : {across, -across}) {
	if (!floor_add(*shoulder, floor_primitive(CYLINDER, centers.front() + radius * outward,
		    centers.back() - centers.front(), roll), CSG_BOOL_SUBTRACT))
	    return nullptr;
    }
    auto root = std::make_unique<csg_recipe_node>();
    if (!floor_add(*root, std::move(shoulder)) || !floor_add(*root, capsule(0.0, height, upper_radius)))
	return nullptr;
    return root;
}

floor_node
rounded_rectangle_recipe(const ON_Brep &part, bool cutter)
{
    constexpr size_t corner_count = 4;
    const double quarter_turn = ON_PI / 2.0;
    const double diagonal_scale = 1.0 / std::sqrt(2.0);
    const floor_topology topology(part);
    std::vector<int> corners;
    std::map<int, ON_Plane> planes;
    std::set<int> unmatched_cylinders;
    for (int face = 0; face < part.m_F.Count(); ++face) {
	if (part.m_F[face].LoopCount() != 1 || !part.m_F[face].OuterLoop())
	    return nullptr;
	switch (topology.types[face]) {
	    case SURFACE_TORUS: corners.push_back(face); break;
	    case SURFACE_PLANE:
		if (!part.m_F[face].IsPlanar(&planes[face], floor_recipe_tol))
		    return nullptr;
		break;
	    case SURFACE_CYLINDER: unmatched_cylinders.insert(face); break;
	    default: return nullptr;
	}
    }
    if (corners.size() != corner_count || unmatched_cylinders.size() < 2 * corner_count)
	return nullptr;
    const auto bottoms = topology.mates(corners.front(), SURFACE_PLANE);
    ON_Torus first;
    if (bottoms.size() != 1 || !part.m_F[corners.front()].IsTorus(&first, floor_recipe_tol))
	return nullptr;
    const int bottom = bottoms.front();
    const double radius = first.MajorRadius();
    const double roll = first.MinorRadius();
    ON_3dVector up = first.Axis();
    if ((first.Center() - planes.at(bottom).Origin()) * up < 0.0)
	up = -up;
    if (radius <= roll + floor_recipe_tol || !band_parallel(planes.at(bottom).Normal(), up) ||
	!NEAR_EQUAL((first.Center() - planes.at(bottom).Origin()) * up, roll, floor_recipe_tol))
	return nullptr;

    std::map<int, ON_3dPoint> sites;
    std::map<int, std::vector<int>> rails;
    std::map<int, int> uprights;
    ON_3dPoint center = first.Center();
    for (int corner : corners) {
	ON_Torus torus;
	const auto cylinders = topology.mates(corner, SURFACE_CYLINDER);
	if (cylinders.size() + 1 != corner_count || topology.links[corner].size() != corner_count ||
	    !topology.links[corner].count(bottom) || !part.m_F[corner].IsTorus(&torus, floor_recipe_tol) ||
	    !band_parallel(torus.Axis(), up) || !NEAR_EQUAL(torus.MajorRadius(), radius, floor_recipe_tol) ||
	    !NEAR_EQUAL(torus.MinorRadius(), roll, floor_recipe_tol) ||
	    !NEAR_ZERO((torus.Center() - first.Center()) * up, floor_recipe_tol))
	    return nullptr;
	sites.emplace(corner, torus.Center());
	center += (torus.Center() - first.Center()) / static_cast<double>(corner_count);
	for (int face : cylinders) {
	    if (topology.links[face].count(bottom))
		rails[face].push_back(corner);
	    else if (!uprights.emplace(corner, face).second)
		return nullptr;
	}
    }
    if (rails.size() != corner_count || uprights.size() != corner_count)
	return nullptr;
    ON_Cylinder first_wall;
    if (!part.m_F[uprights.begin()->second].IsCylinder(&first_wall, floor_recipe_tol))
	return nullptr;
    const bool convex = NEAR_EQUAL(first_wall.circle.Radius(), radius + roll, floor_recipe_tol);
    if (cutter && !convex)
	return nullptr;
    const double radial_sign = convex ? 1.0 : -1.0;
    const double wall_radius = radius + radial_sign * roll;

    const auto matches_rim = [&](int first_face, int second_face, const ON_3dPoint &site,
	const ON_3dVector &axis, double width, const ON_3dVector &diagonal) {
	ON_Arc rim;
	return topology.rim(rim, first_face, second_face) && band_parallel(rim.plane.Normal(), axis) &&
	    NEAR_EQUAL(rim.AngleRadians(), quarter_turn, ON_SQRT_EPSILON) &&
	    NEAR_EQUAL(rim.Radius(), width, floor_recipe_tol) && rim.Center().DistanceTo(site) <= floor_recipe_tol &&
	    rim.MidPoint().DistanceTo(site + width * diagonal) <= floor_recipe_tol;
    };
    std::map<int, std::vector<ON_3dVector>> sides;
    std::map<int, ON_Plane> rectangle;
    std::vector<std::pair<ON_3dPoint, ON_3dVector>> rail_cuts;
    for (const auto &rail : rails) {
	if (rail.second.size() != 2 || topology.links[rail.first].size() != corner_count)
	    return nullptr;
	const auto &start = sites.at(rail.second.front());
	const auto &end = sites.at(rail.second.back());
	ON_3dVector along = end - start;
	if (along.Length() <= floor_recipe_tol || !along.Unitize())
	    return nullptr;
	const auto boundary = floor_halfspace(start, ON_CrossProduct(along, up), center);
	const auto outward = boundary.Normal();
	const auto axis_point = start + radius * outward;
	ON_Cylinder cylinder;
	if (!part.m_F[rail.first].IsCylinder(&cylinder, floor_recipe_tol) ||
	    !band_parallel(cylinder.Axis(), along) || !NEAR_EQUAL(cylinder.circle.Radius(), roll, floor_recipe_tol) ||
	    ON_CrossProduct(cylinder.Center() - axis_point, along).Length() > floor_recipe_tol)
	    return nullptr;
	for (int corner : rail.second) {
	    if (!matches_rim(rail.first, corner, sites.at(corner) + radius * outward, along, roll,
		    diagonal_scale * (radial_sign * outward - up)))
		return nullptr;
	    sides[corner].push_back(outward);
	}
	rectangle.emplace(rail.first, boundary);
	unmatched_cylinders.erase(rail.first);
	rail_cuts.emplace_back(axis_point, end - start);
    }

    double height = 0.0;
    std::set<int> ceilings;
    for (const auto &site : sites) {
	const int corner = site.first;
	const auto &outward = sides[corner];
	if (outward.size() != 2 || !outward.front().IsPerpendicularTo(outward.back(), ON_SQRT_EPSILON))
	    return nullptr;
	const auto diagonal = diagonal_scale * (outward.front() + outward.back());
	const int wall = uprights.at(corner);
	ON_Cylinder cylinder;
	if (topology.links[wall].size() != corner_count ||
	    !part.m_F[wall].IsCylinder(&cylinder, floor_recipe_tol) || !band_parallel(cylinder.Axis(), up) ||
	    !NEAR_EQUAL(cylinder.circle.Radius(), wall_radius, floor_recipe_tol) ||
	    ON_CrossProduct(cylinder.Center() - site.second, up).Length() > floor_recipe_tol)
	    return nullptr;
	int ceiling = -1;
	for (int plane : topology.mates(wall, SURFACE_PLANE)) {
	    if (!band_parallel(planes.at(plane).Normal(), up))
		continue;
	    if (ceiling >= 0)
		return nullptr;
	    ceiling = plane;
	}
	if (ceiling < 0)
	    return nullptr;
	const double rise = (planes.at(ceiling).Origin() - center) * up;
	if (rise <= floor_recipe_tol || (!ceilings.empty() && !NEAR_EQUAL(rise, height, floor_recipe_tol)) ||
	    !matches_rim(bottom, corner, site.second - roll * up, up, radius, diagonal) ||
	    !matches_rim(corner, wall, site.second, up, wall_radius, diagonal) ||
	    !matches_rim(wall, ceiling, site.second + rise * up, up, wall_radius, diagonal))
	    return nullptr;
	height = rise;
	ceilings.insert(ceiling);
	if (!unmatched_cylinders.erase(wall))
	    return nullptr;
    }

    const auto &first_normal = rectangle.begin()->second.Normal();
    const auto guards = bounded_recipe_guards(part, ON_Plane(center, first_normal, ON_CrossProduct(up, first_normal)));
    const auto plate = [&](double lower, double upper, double width) -> floor_node {
	auto node = std::make_unique<csg_recipe_node>();
	for (const auto &direction : sides.begin()->second) {
	    std::vector<ON_Plane> bounds{ON_Plane(center + lower * up, -up), ON_Plane(center + upper * up, up)};
	    for (const auto &[rail, side] : rectangle)
		bounds.emplace_back(side.Origin() + (band_parallel(direction, side.Normal()) ? width : 0.0) * side.Normal(), side.Normal());
	    if (!floor_add(*node, guards.bounded(std::move(bounds))))
		return nullptr;
	}
	for (const auto &site : sites)
	    floor_add(*node, floor_primitive(CYLINDER, site.second + lower * up, (upper - lower) * up, width));
	return node;
    };

    auto shoulder = std::make_unique<csg_recipe_node>();
    auto upper = std::make_unique<csg_recipe_node>();
    if (!floor_add(*shoulder, plate(-roll, 0.0, radius)) || !floor_add(*upper, plate(0.0, height, wall_radius)))
	return nullptr;
    auto rolls = convex ? std::make_unique<csg_recipe_node>() : nullptr;
    auto &roll_parent = convex ? *rolls : *shoulder;
    const auto roll_op = convex ? CSG_BOOL_UNION : CSG_BOOL_SUBTRACT;
    for (const auto &site : sites) {
	auto sector = std::make_unique<csg_recipe_node>();
	const auto &outward = sides.at(site.first);
	std::vector<ON_Plane> quadrant;
	for (const auto &normal : outward)
	    quadrant.emplace_back(site.second, -normal);
	if (!floor_add(*sector, floor_primitive(TORUS, site.second, up, radius, roll)) ||
	    !floor_add(*sector, guards.bounded(std::move(quadrant)), CSG_BOOL_INTERSECT) ||
	    !floor_add(roll_parent, std::move(sector), roll_op))
	    return nullptr;
    }
    for (const auto &rail : rail_cuts)
	floor_add(roll_parent, floor_primitive(CYLINDER, rail.first, rail.second, roll), roll_op);
    if (convex && (!floor_add(*rolls, guards.bounded({ON_Plane(center, up)}), CSG_BOOL_INTERSECT) ||
	!floor_add(*shoulder, std::move(rolls))))
	return nullptr;

    if (convex && (!unmatched_cylinders.empty() || ceilings.size() != 1 ||
	planes.size() != corner_count + 2))
	return nullptr;

    const auto matches_line = [&](int first_face, int second_face, const ON_3dPoint &start, const ON_3dPoint &end) {
	const auto seam = topology.edges.find(std::minmax(first_face, second_face));
	if (seam == topology.edges.end() || seam->second.size() != 1)
	    return false;
	const auto &edge = part.m_E[seam->second.front()];
	if (!edge.IsLinear(floor_recipe_tol))
	    return false;
	const auto first_end = edge.PointAtStart();
	const auto last_end = edge.PointAtEnd();
	return (first_end.DistanceTo(start) <= floor_recipe_tol && last_end.DistanceTo(end) <= floor_recipe_tol) ||
	    (first_end.DistanceTo(end) <= floor_recipe_tol && last_end.DistanceTo(start) <= floor_recipe_tol);
    };

    std::set<int> outer_walls;
    for (const auto &[rail, side] : rectangle) {
	int wall = -1;
	for (const auto &plane : planes) {
	    if (!topology.links[rail].count(plane.first) || !band_parallel(plane.second.Normal(), side.Normal()) ||
		!NEAR_EQUAL(side.DistanceTo(plane.second.Origin()), wall_radius, floor_recipe_tol))
		continue;
	    if (wall >= 0)
		return nullptr;
	    wall = plane.first;
	}
	if (wall < 0 || !outer_walls.insert(wall).second)
	    return nullptr;
	if (convex) {
	    const auto &corners_at_rail = rails.at(rail);
	    const auto &start = sites.at(corners_at_rail.front());
	    const auto &end = sites.at(corners_at_rail.back());
	    const auto cap_offset = radius * side.Normal() - roll * up;
	    const auto wall_offset = wall_radius * side.Normal();
	    const auto up_offset = height * up;
	    if (topology.links[wall].size() != corner_count ||
		!matches_line(bottom, rail, start + cap_offset, end + cap_offset) ||
		!matches_line(wall, rail, start + wall_offset, end + wall_offset) ||
		!matches_line(wall, *ceilings.begin(), start + wall_offset + up_offset, end + wall_offset + up_offset))
		return nullptr;
	    for (int corner : corners_at_rail) {
		const auto base = sites.at(corner) + wall_offset;
		if (!matches_line(wall, uprights.at(corner), base, base + up_offset))
		    return nullptr;
	    }
	}
    }
    std::set<int> matched = outer_walls;
    matched.insert(bottom);
    std::vector<int> slot_floors(unmatched_cylinders.begin(), unmatched_cylinders.end());
    for (const auto &plane : planes) {
	if (matched.count(plane.first) || !band_parallel(plane.second.Normal(), up))
	    continue;
	if (NEAR_EQUAL((plane.second.Origin() - center) * up, height, floor_recipe_tol))
	    ceilings.insert(plane.first);
	else
	    slot_floors.push_back(plane.first);
    }
    matched.insert(ceilings.begin(), ceilings.end());
    for (int floor : slot_floors) {
	const bool arched = unmatched_cylinders.count(floor);
	ON_Cylinder arch;
	if (arched && !part.m_F[floor].IsCylinder(&arch, floor_recipe_tol))
	    return nullptr;
	const ON_3dPoint level_point = arched ? arch.Center() : planes.at(floor).Origin();
	const double level = (level_point - center) * up;
	const double depth = arched ? arch.circle.Radius() : 0.0;
	if (level - depth <= floor_recipe_tol || level >= height - floor_recipe_tol || topology.links[floor].size() != corner_count)
	    return nullptr;
	std::vector<int> walls;
	std::vector<int> ends;
	for (int neighbor : topology.links[floor]) {
	    if (!planes.count(neighbor))
		return nullptr;
	    const bool end_wall = outer_walls.count(neighbor);
	    const auto &seam = topology.edges.at(std::minmax(floor, neighbor));
	    if (seam.size() != 1 || ((!arched || !end_wall) && !part.m_E[seam.front()].IsLinear(floor_recipe_tol)))
		return nullptr;
	    (end_wall ? ends : walls).push_back(neighbor);
	}
	if (walls.size() != 2 || ends.size() != 2)
	    return nullptr;
	const auto &low = planes.at(walls.front());
	const auto &high = planes.at(walls.back());
	ON_3dVector across = low.Normal();
	if ((high.Origin() - low.Origin()) * across < 0.0)
	    across = -across;
	if (!band_parallel(across, high.Normal()) || !across.IsPerpendicularTo(up, ON_SQRT_EPSILON) ||
	    (high.Origin() - low.Origin()) * across <= floor_recipe_tol ||
	    !band_parallel(planes.at(ends.front()).Normal(), planes.at(ends.back()).Normal()) ||
	    !planes.at(ends.front()).Normal().IsPerpendicularTo(across, ON_SQRT_EPSILON))
	    return nullptr;
	for (int wall : walls) {
	    const auto &neighbors = topology.links[wall];
	    if (neighbors.size() != corner_count || !neighbors.count(ends.front()) || !neighbors.count(ends.back()) ||
		std::none_of(ceilings.begin(), ceilings.end(), [&](int ceiling) { return neighbors.count(ceiling); }))
		return nullptr;
	}
	for (const auto &[rail, side] : rectangle) {
	    if (!band_parallel(side.Normal(), across))
		continue;
	    if (side.DistanceTo(low.Origin()) >= -floor_recipe_tol || side.DistanceTo(high.Origin()) >= -floor_recipe_tol)
		return nullptr;
	}
	if (!matched.insert(walls.front()).second || !matched.insert(walls.back()).second)
	    return nullptr;
	auto slot = std::make_unique<csg_recipe_node>();
	if (!floor_add(*slot, guards.bounded({ON_Plane(low.Origin(), -across), ON_Plane(high.Origin(), across),
		ON_Plane(level_point, -up)})))
	    return nullptr;
	if (arched) {
	    const auto &direction = planes.at(ends.front()).Normal();
	    if (!band_parallel(arch.Axis(), direction) ||
		!NEAR_EQUAL((level_point - low.Origin()) * across, depth, floor_recipe_tol) ||
		!NEAR_EQUAL((high.Origin() - level_point) * across, depth, floor_recipe_tol))
		return nullptr;
	    for (int end : ends) {
		ON_Arc rim;
		const auto &cap = planes.at(end);
		const auto rim_center = level_point - cap.DistanceTo(level_point) * cap.Normal();
		if (!topology.rim(rim, floor, end) || !band_parallel(rim.plane.Normal(), direction) ||
		    !NEAR_EQUAL(rim.AngleRadians(), ON_PI, ON_SQRT_EPSILON) ||
		    !NEAR_EQUAL(rim.Radius(), depth, floor_recipe_tol) || rim.Center().DistanceTo(rim_center) > floor_recipe_tol ||
		    rim.MidPoint().DistanceTo(rim_center - depth * up) > floor_recipe_tol)
		    return nullptr;
	    }
	    if (!floor_add(*slot, guards.cylinder(level_point, direction, depth, center)))
		return nullptr;
	} else {
	    matched.insert(floor);
	}
	if (!floor_add(*upper, std::move(slot), CSG_BOOL_SUBTRACT))
	    return nullptr;
    }
    if (matched.size() != planes.size())
	return nullptr;

    auto root = std::make_unique<csg_recipe_node>();
    floor_add(*root, std::move(shoulder));
    floor_add(*root, std::move(upper));
    return root;
}


floor_node
ramped_pocket_recipe(const ON_Brep &part)
{
    const floor_topology topology(part);
    const auto &links = topology.links;
    int end = -1;
    for (int face = 0; face < part.m_F.Count(); ++face) {
	if (part.m_F[face].LoopCount() != 1 || !part.m_F[face].OuterLoop())
	    return nullptr;
	if (topology.types[face] == SURFACE_TORUS) {
	    if (end >= 0)
		return nullptr;
	    end = face;
	}
    }
    if (end < 0)
	return nullptr;
    const auto caps = topology.mates(end, SURFACE_PLANE);
    const auto end_cylinders = topology.mates(end, SURFACE_CYLINDER);
    if (caps.size() != 1 || end_cylinders.size() != 3 || links[end].size() != 4)
	return nullptr;
    const int cap = caps.front();
    int upright = -1;
    std::vector<int> rails;
    for (int cylinder : end_cylinders) {
	if (links[cylinder].count(cap))
	    rails.push_back(cylinder);
	else
	    upright = cylinder;
    }
    const auto cap_rolls = topology.mates(cap, SURFACE_CYLINDER);
    if (upright < 0 || rails.size() != 2 || cap_rolls.size() != 3 || links[cap].size() != 4)
	return nullptr;
    const auto front_match = std::find_if(cap_rolls.begin(), cap_rolls.end(), [&](int face) {
	return !links[end].count(face);
    });
    if (front_match == cap_rolls.end())
	return nullptr;
    const int front = *front_match;
    const auto ramps = topology.mates(front, SURFACE_PLANE);
    if (ramps.size() != 2 || links[front].size() != 4 || !links[front].count(rails[0]) || !links[front].count(rails[1]))
	return nullptr;
    const int ramp_face = ramps.front() == cap ? ramps.back() : ramps.front();
    ON_Plane cap_plane, ramp;
    ON_Torus torus;
    ON_Cylinder front_roll, wall;
    if (!part.m_F[cap].IsPlanar(&cap_plane, floor_recipe_tol) ||
	!part.m_F[ramp_face].IsPlanar(&ramp, floor_recipe_tol) ||
	!part.m_F[end].IsTorus(&torus, floor_recipe_tol) ||
	!part.m_F[front].IsCylinder(&front_roll, floor_recipe_tol) ||
	!part.m_F[upright].IsCylinder(&wall, floor_recipe_tol))
	return nullptr;

    const auto site = torus.Center();
    const double radius = torus.MajorRadius();
    const double roll = torus.MinorRadius();
    const double slim = radius - roll;
    const auto up = cap_plane.DistanceTo(site) > 0.0 ? -cap_plane.Normal() : cap_plane.Normal();
    ON_Arc cap_rim, wall_rim;
    if (slim <= floor_recipe_tol || !band_parallel(up, torus.Axis()) || !band_parallel(up, wall.Axis()) ||
	!NEAR_ZERO(cap_plane.DistanceTo(site + roll * up), floor_recipe_tol) ||
	!NEAR_EQUAL(wall.circle.Radius(), slim, floor_recipe_tol) ||
	ON_CrossProduct(wall.Center() - site, up).Length() > floor_recipe_tol ||
	!topology.rim(cap_rim, cap, end) || !topology.rim(wall_rim, end, upright) ||
	!NEAR_EQUAL(cap_rim.AngleRadians(), ON_PI, ON_SQRT_EPSILON) ||
	!NEAR_EQUAL(wall_rim.AngleRadians(), ON_PI, ON_SQRT_EPSILON) ||
	cap_rim.Center().DistanceTo(site + roll * up) > floor_recipe_tol ||
	wall_rim.Center().DistanceTo(site) > floor_recipe_tol)
	return nullptr;
    ON_3dVector along = cap_rim.Center() - cap_rim.MidPoint();
    along -= (along * up) * up;
    if (!along.Unitize())
	return nullptr;
    const auto across = ON_CrossProduct(up, along);
    const double length = (front_roll.Center() - site) * along;
    const auto front_site = site + length * along;
    if (ramp.Normal() * up > 0.0)
	ramp = ON_Plane(ramp.Origin(), -ramp.Normal());
    const auto &slope = ramp.Normal();
    const auto tangent = front_site - roll * slope;
    if (length <= radius || !band_parallel(front_roll.Axis(), across) ||
	!NEAR_EQUAL(front_roll.circle.Radius(), roll, floor_recipe_tol) ||
	!NEAR_ZERO((front_roll.Center() - site) * up, floor_recipe_tol) ||
	!NEAR_ZERO(slope * across, ON_SQRT_EPSILON) || slope * along <= ON_SQRT_EPSILON ||
	-slope * up <= ON_SQRT_EPSILON || !NEAR_ZERO(ramp.DistanceTo(tangent), floor_recipe_tol) ||
	cap_rim.MidPoint().DistanceTo(site + roll * up - radius * along) > floor_recipe_tol ||
	wall_rim.MidPoint().DistanceTo(site - slim * along) > floor_recipe_tol)
	return nullptr;

    const auto matches_front_edge = [&](int plane, const ON_3dPoint &point) {
	const auto found = topology.edges.find(std::minmax(front, plane));
	if (found == topology.edges.end() || found->second.size() != 1)
	    return false;
	const auto &edge = part.m_E[found->second.front()];
	return edge.IsLinear(floor_recipe_tol) &&
	    ON_CrossProduct(edge.PointAtStart() - point, across).Length() <= floor_recipe_tol &&
	    ON_CrossProduct(edge.PointAtEnd() - point, across).Length() <= floor_recipe_tol;
    };
    if (!matches_front_edge(cap, front_site + roll * up) || !matches_front_edge(ramp_face, tangent))
	return nullptr;

    std::vector<ON_3dPoint> rail_sites;
    std::set<int> walls;
    for (int rail : rails) {
	const auto planes = topology.mates(rail, SURFACE_PLANE);
	if (planes.size() != 3 || links[rail].size() != 5 || !links[rail].count(ramp_face))
	    return nullptr;
	const auto side = std::find_if(planes.begin(), planes.end(), [&](int face) {
	    return face != cap && face != ramp_face;
	});
	ON_Cylinder cylinder;
	ON_Plane plane;
	ON_Arc rim;
	if (side == planes.end() || !walls.insert(*side).second ||
	    links[*side] != std::set<int>{rail, upright, ramp_face} ||
	    !part.m_F[*side].IsPlanar(&plane, floor_recipe_tol) || !band_parallel(plane.Normal(), across) ||
	    !part.m_F[rail].IsCylinder(&cylinder, floor_recipe_tol) || !band_parallel(cylinder.Axis(), along) ||
	    !NEAR_EQUAL(cylinder.circle.Radius(), roll, floor_recipe_tol) || !topology.rim(rim, rail, end))
	    return nullptr;
	const auto outward = (plane.Origin() - site) * across > 0.0 ? across : -across;
	const auto rail_site = site + radius * outward;
	if (!NEAR_ZERO(plane.DistanceTo(site + slim * outward), floor_recipe_tol) ||
	    ON_CrossProduct(cylinder.Center() - rail_site, along).Length() > floor_recipe_tol ||
	    rim.Center().DistanceTo(rail_site) > floor_recipe_tol ||
	    !NEAR_EQUAL(rim.AngleRadians(), ON_PI / 2.0, ON_SQRT_EPSILON) ||
	    rim.MidPoint().DistanceTo(rail_site + (roll / std::sqrt(2.0)) * (up - outward)) > floor_recipe_tol)
	    return nullptr;
	rail_sites.push_back(rail_site);
    }
    if (rail_sites.front().DistanceTo(rail_sites.back()) <= floor_recipe_tol ||
	links[upright].size() != 4 || links[ramp_face].size() != 6 || !links[ramp_face].count(upright))
	return nullptr;

    const auto guards = bounded_recipe_guards(part, ON_Plane(site, along, across));
    const auto plate = [&](double lower, double upper, double width) -> floor_node {
	auto node = std::make_unique<csg_recipe_node>();
	if (!floor_add(*node, guards.bounded({ON_Plane(site, -along), ON_Plane(front_site, along),
		ON_Plane(site - width * across, -across), ON_Plane(site + width * across, across),
		ON_Plane(site + lower * up, -up), ON_Plane(site + upper * up, up)})) ||
	    !floor_add(*node, floor_primitive(CYLINDER, site + lower * up, (upper - lower) * up, width)))
	    return nullptr;
	return node;
    };
    auto shoulder = std::make_unique<csg_recipe_node>();
    auto end_cut = std::make_unique<csg_recipe_node>();
    if (!floor_add(*shoulder, plate(0.0, roll, radius)) ||
	!floor_add(*end_cut, floor_primitive(TORUS, site, up, radius, roll)) ||
	!floor_add(*end_cut, guards.bounded({ON_Plane(site, along)}), CSG_BOOL_INTERSECT) ||
	!floor_add(*shoulder, std::move(end_cut), CSG_BOOL_SUBTRACT))
	return nullptr;
    for (const auto &rail_site : rail_sites)
	floor_add(*shoulder, floor_primitive(CYLINDER, rail_site, length * along, roll), CSG_BOOL_SUBTRACT);

    auto front_band = std::make_unique<csg_recipe_node>();
    auto ramp_band = std::make_unique<csg_recipe_node>();
    auto keep = std::make_unique<csg_recipe_node>();
    auto deep = std::make_unique<csg_recipe_node>();
    auto root = std::make_unique<csg_recipe_node>();
    const double lower = -ramp.DistanceTo(site - slim * along) / (slope * up) - roll;
    if (lower >= -floor_recipe_tol ||
	!floor_add(*front_band, guards.bounded({ON_Plane(tangent, -up)})) ||
	!floor_add(*front_band, guards.cylinder(front_site, across, roll, site), CSG_BOOL_SUBTRACT) ||
	!floor_add(*ramp_band, guards.bounded({ON_Plane(tangent, up), ramp})) ||
	!floor_add(*keep, std::move(front_band)) || !floor_add(*keep, std::move(ramp_band)) ||
	!floor_add(*shoulder, std::move(keep), CSG_BOOL_INTERSECT) ||
	!floor_add(*deep, plate(lower, 0.0, slim)) ||
	!floor_add(*deep, guards.bounded({ramp}), CSG_BOOL_INTERSECT) ||
	!floor_add(*root, std::move(shoulder)) || !floor_add(*root, std::move(deep)))
	return nullptr;
    return root;
}

floor_node
rounded_trihedral(const floor_guards &guards, const ON_3dPoint &site, double radius,
    const std::array<ON_3dVector, 3> &normals, const std::array<ON_3dVector, 3> &edges)
{
    auto cut = std::make_unique<csg_recipe_node>();
    std::vector<ON_Plane> corner;
    for (const auto &normal : normals)
	corner.emplace_back(site, normal);
    if (!floor_add(*cut, guards.bounded(std::move(corner))))
	return nullptr;

    for (size_t face = 0; face < normals.size(); ++face) {
	const auto &normal = normals[face];
	std::vector<ON_Plane> prism{ON_Plane(site, -normal), ON_Plane(site + radius * normal, normal)};
	for (size_t adjacent = 0; adjacent < normals.size(); ++adjacent) {
	    if (adjacent == face)
		continue;
	    auto projected = normals[adjacent] - (normals[adjacent] * normal) * normal;
	    if (!projected.Unitize())
		return nullptr;
	    prism.emplace_back(site, projected);
	}
	if (!floor_add(*cut, guards.bounded(std::move(prism))))
	    return nullptr;
    }
    for (const auto &edge : edges)
	floor_add(*cut, floor_primitive(CYLINDER, site, guards.span * edge, radius));
    floor_add(*cut, floor_primitive(SPHERE, site, ON_3dVector::ZeroVector, radius));
    return cut;
}

struct drafted_flange_corner {
    int nose_roll;
    int sphere;
    int draft_roll;
    int ledge_roll;
    int inner_wall;
    int ledge;
    int outer_wall;
    int side_roll;
    int rear_roll;
};

bool
match_drafted_flange_corner(const floor_topology &topology, drafted_flange_corner &corner,
    int nose_roll, int nose, int floor, int roof, int upright)
{
    const auto &links = topology.links;
    const auto spheres = topology.mates(nose_roll, SURFACE_SPHERE);
    const auto nose_planes = topology.mates(nose_roll, SURFACE_PLANE);
    if (spheres.size() != 1 || nose_planes.size() != 2 || links[nose_roll].size() != 4 ||
	!links[nose_roll].count(floor))
	return false;
    corner.nose_roll = nose_roll;
    corner.sphere = spheres.front();
    corner.inner_wall = nose_planes.front() == floor ? nose_planes.back() : nose_planes.front();
    const auto rolls = topology.mates(corner.sphere, SURFACE_CYLINDER);
    if (rolls.size() != 3 || links[corner.sphere].size() != rolls.size())
	return false;
    corner.ledge_roll = corner.draft_roll = -1;
    for (int roll : rolls) {
	if (roll == nose_roll)
	    continue;
	if (links[roll].count(roof))
	    corner.draft_roll = roll;
	else
	    corner.ledge_roll = roll;
    }
    if (corner.ledge_roll < 0 || corner.draft_roll < 0)
	return false;
    const auto ledge_planes = topology.mates(corner.ledge_roll, SURFACE_PLANE);
    corner.outer_wall = corner.ledge = -1;
    for (int plane : ledge_planes) {
	if (plane == floor)
	    continue;
	if (links[corner.draft_roll].count(plane))
	    corner.ledge = plane;
	else
	    corner.outer_wall = plane;
    }
    if (ledge_planes.size() != 3 || corner.ledge < 0 || corner.outer_wall < 0 ||
	!links[corner.ledge_roll].count(floor) || !links[corner.outer_wall].count(roof))
	return false;
    const auto outer_rolls = topology.mates(corner.outer_wall, SURFACE_CYLINDER);
    if (outer_rolls.size() != 2)
	return false;
    corner.side_roll = outer_rolls.front() == corner.ledge_roll ? outer_rolls.back() : outer_rolls.front();
    const auto side_mates = topology.mates(corner.side_roll, SURFACE_CYLINDER);
    if (side_mates.size() != 2 || !links[corner.side_roll].count(corner.ledge_roll))
	return false;
    corner.rear_roll = side_mates.front() == corner.ledge_roll ? side_mates.back() : side_mates.front();
    return links[corner.inner_wall] == std::set<int>{roof, upright, nose_roll, corner.draft_roll} &&
	links[corner.draft_roll] == std::set<int>{roof, corner.sphere, corner.inner_wall, corner.ledge} &&
	links[corner.ledge] == std::set<int>{roof, corner.outer_wall, corner.draft_roll, corner.ledge_roll} &&
	links[corner.ledge_roll] == std::set<int>{floor, corner.sphere, corner.side_roll, corner.ledge, corner.outer_wall} &&
	links[nose_roll] == std::set<int>{floor, nose, corner.sphere, corner.inner_wall};
}

bool
flange_plane(const ON_Brep &part, int face, const ON_3dVector &outward, ON_Plane &plane)
{
    if (!part.m_F[face].IsPlanar(&plane, floor_recipe_tol))
	return false;
    if (plane.Normal() * outward < 0.0)
	plane = ON_Plane(plane.Origin(), -plane.Normal());
    return true;
}

struct flange_side {
    ON_3dPoint site;
    ON_Plane inner_wall;
    ON_Plane wall;
    ON_Cylinder roll;
    ON_Plane ledge;
    floor_node notch;
};

bool
flange_side_supports(const floor_topology &topology, const drafted_flange_corner &corner,
    const ON_Plane &frame, double radius, const floor_guards &guards, flange_side &side)
{
    const auto &part = topology.part;
    const auto &across = frame.xaxis;
    const auto &forward = frame.yaxis;
    const auto &up = frame.zaxis;
    ON_Sphere sphere;
    if (!part.m_F[corner.sphere].IsSphere(&sphere, floor_recipe_tol) ||
	!NEAR_EQUAL(sphere.Radius(), radius, floor_recipe_tol) ||
	!NEAR_ZERO((sphere.Center() - frame.origin) * up, floor_recipe_tol))
	return false;
    side.site = sphere.Center();
    const auto &site = side.site;
    const auto outward = (site - frame.origin) * across > 0.0 ? across : -across;
    if (!flange_plane(part, corner.inner_wall, -outward, side.inner_wall) || !band_parallel(side.inner_wall.Normal(), across) ||
	!flange_plane(part, corner.ledge, -forward, side.ledge) ||
	!flange_plane(part, corner.outer_wall, outward, side.wall) || !band_parallel(side.wall.Normal(), across) ||
	!NEAR_EQUAL(side.inner_wall.DistanceTo(site), -radius, floor_recipe_tol) ||
	!NEAR_EQUAL(side.ledge.DistanceTo(site), -radius, floor_recipe_tol) ||
	side.wall.DistanceTo(site) >= -floor_recipe_tol)
	return false;
    const auto &draft = side.ledge.Normal();
    auto draft_axis = ON_CrossProduct(across, draft);
    if (draft_axis * up < 0.0)
	draft_axis = -draft_axis;
    if (!NEAR_ZERO(draft * across, ON_SQRT_EPSILON) || draft * up <= ON_SQRT_EPSILON ||
	draft * forward >= -ON_SQRT_EPSILON || !draft_axis.Unitize())
	return false;

    const std::array<int, 3> rolls{corner.ledge_roll, corner.nose_roll, corner.draft_roll};
    const std::array<ON_3dVector, 3> axes{outward, forward, draft_axis};
    for (size_t index = 0; index < rolls.size(); ++index) {
	ON_Cylinder cylinder;
	ON_Arc rim;
	if (!part.m_F[rolls[index]].IsCylinder(&cylinder, floor_recipe_tol) ||
	    !band_parallel(cylinder.Axis(), axes[index]) || !floor_sphere_tangent(sphere, cylinder) ||
	    !topology.rim(rim, corner.sphere, rolls[index]) || !band_parallel(rim.plane.Normal(), axes[index]) ||
	    rim.Center().DistanceTo(site) > floor_recipe_tol || !NEAR_EQUAL(rim.Radius(), radius, floor_recipe_tol))
	    return false;
	for (const auto &point : {rim.StartPoint(), rim.MidPoint(), rim.EndPoint()}) {
	    if (std::any_of(axes.begin(), axes.end(), [&](const ON_3dVector &axis) {
		    return (point - site) * axis > floor_recipe_tol;
		}))
		return false;
	}
    }
    if (!part.m_F[corner.side_roll].IsCylinder(&side.roll, floor_recipe_tol) ||
	!band_parallel(side.roll.Axis(), forward) || !NEAR_EQUAL(side.roll.circle.Radius(), radius, floor_recipe_tol) ||
	!NEAR_ZERO((side.roll.Center() - frame.origin) * up, floor_recipe_tol) ||
	!NEAR_EQUAL(side.wall.DistanceTo(side.roll.Center()), radius, floor_recipe_tol))
	return false;
    side.notch = rounded_trihedral(guards, site, radius, {-outward, draft, -up}, axes);
    return static_cast<bool>(side.notch);
}

bool
flange_roll_cuts(csg_recipe_node &root, const floor_guards &guards, const ON_Plane &frame,
    const ON_Cylinder &roll, const ON_Plane &wall)
{
    const auto touch = wall.ClosestPointTo(roll.Center());
    const auto &up = frame.zaxis;
    auto lower = std::make_unique<csg_recipe_node>();
    return floor_add(*lower, guards.bounded({ON_Plane(touch, up)})) &&
	floor_add(*lower, guards.cylinder(roll.Center(), roll.Axis(), roll.circle.Radius(), frame.origin), CSG_BOOL_INTERSECT) &&
	floor_add(root, std::move(lower), CSG_BOOL_SUBTRACT) &&
	floor_add(root, guards.bounded({ON_Plane(touch, -up), ON_Plane(wall.Origin(), -wall.Normal())}), CSG_BOOL_SUBTRACT);
}

floor_node
drafted_flange_recipe(const ON_Brep &part)
{
    const floor_topology topology(part);
    const auto &links = topology.links;
    int nose = -1;
    for (int face = 0; face < part.m_F.Count(); ++face) {
	if (part.m_F[face].LoopCount() != 1 || !part.m_F[face].OuterLoop())
	    return nullptr;
	if (topology.types[face] == SURFACE_TORUS) {
	    if (nose >= 0)
		return nullptr;
	    nose = face;
	}
    }
    if (nose < 0 || links[nose].size() != 4)
	return nullptr;
    const auto floors = topology.mates(nose, SURFACE_PLANE);
    const auto nose_cylinders = topology.mates(nose, SURFACE_CYLINDER);
    if (floors.size() != 1 || nose_cylinders.size() != 3)
	return nullptr;
    const int floor = floors.front();
    int upright = -1;
    std::vector<int> nose_rolls;
    for (int cylinder : nose_cylinders) {
	if (links[cylinder].count(floor))
	    nose_rolls.push_back(cylinder);
	else
	    upright = cylinder;
    }
    if (upright < 0 || nose_rolls.size() != 2)
	return nullptr;
    const auto roofs = topology.mates(upright, SURFACE_PLANE);
    const auto roof_match = std::find_if(roofs.begin(), roofs.end(), [&](int plane) {
	return links[plane].size() == 10;
    });
    if (roofs.size() != 3 || roof_match == roofs.end())
	return nullptr;
    const int roof = *roof_match;

    std::array<drafted_flange_corner, 2> corners;
    for (size_t index = 0; index < corners.size(); ++index) {
	if (!match_drafted_flange_corner(topology, corners[index], nose_rolls[index], nose, floor, roof, upright))
	    return nullptr;
    }
    const auto &first = corners.front();
    const auto &last = corners.back();
    if (first.rear_roll != last.rear_roll || first.side_roll == last.side_roll || first.sphere == last.sphere ||
	first.outer_wall == last.outer_wall || first.inner_wall == last.inner_wall)
	return nullptr;
    const int rear_roll = first.rear_roll;
    const auto rear_planes = topology.mates(rear_roll, SURFACE_PLANE);
    if (rear_planes.size() != 2 || !links[rear_roll].count(floor))
	return nullptr;
    const int rear = rear_planes.front() == floor ? rear_planes.back() : rear_planes.front();
    if (links[rear_roll] != std::set<int>{floor, rear, first.side_roll, last.side_roll} ||
	links[rear] != std::set<int>{roof, rear_roll, first.side_roll, last.side_roll, first.outer_wall, last.outer_wall} ||
	links[floor] != std::set<int>{nose, rear_roll, first.side_roll, last.side_roll, first.ledge_roll,
	    last.ledge_roll, first.nose_roll, last.nose_roll} ||
	links[roof] != std::set<int>{upright, rear, first.outer_wall, last.outer_wall, first.inner_wall, last.inner_wall,
	    first.ledge, last.ledge, first.draft_roll, last.draft_roll})
	return nullptr;
    for (const auto &corner : corners) {
	if (links[corner.side_roll] != std::set<int>{floor, rear, rear_roll, corner.ledge_roll, corner.outer_wall} ||
	    links[corner.outer_wall] != std::set<int>{roof, rear, corner.side_roll, corner.ledge, corner.ledge_roll})
	    return nullptr;
    }

    ON_Torus torus;
    ON_Cylinder wall, rear_cylinder;
    ON_Plane roof_plane, floor_plane, rear_plane;
    ON_Arc rim, base_rim;
    if (!part.m_F[nose].IsTorus(&torus, floor_recipe_tol) || !part.m_F[upright].IsCylinder(&wall, floor_recipe_tol) ||
	!part.m_F[roof].IsPlanar(&roof_plane, floor_recipe_tol) || !part.m_F[floor].IsPlanar(&floor_plane, floor_recipe_tol) ||
	!part.m_F[rear_roll].IsCylinder(&rear_cylinder, floor_recipe_tol) ||
	!topology.rim(rim, nose, upright) || !topology.rim(base_rim, nose, floor))
	return nullptr;
    const auto &site = torus.Center();
    const double radius = torus.MajorRadius();
    const double roll = torus.MinorRadius();
    const double inner = radius - roll;
    const auto up = (roof_plane.Origin() - site) * torus.Axis() > 0.0 ? torus.Axis() : -torus.Axis();
    const double height = (roof_plane.Origin() - site) * up;
    const auto base = site - roll * up;
    auto forward = rim.MidPoint() - rim.Center();
    forward -= (forward * up) * up;
    if (!forward.Unitize() || height <= floor_recipe_tol || inner <= floor_recipe_tol ||
	!band_parallel(roof_plane.Normal(), up) || !band_parallel(floor_plane.Normal(), up) ||
	!band_parallel(wall.Axis(), up) || !band_parallel(rim.plane.Normal(), up) || !band_parallel(base_rim.plane.Normal(), up) ||
	!NEAR_ZERO(floor_plane.DistanceTo(base), floor_recipe_tol) ||
	ON_CrossProduct(wall.Center() - site, up).Length() > floor_recipe_tol ||
	!NEAR_EQUAL(wall.circle.Radius(), inner, floor_recipe_tol) || !NEAR_EQUAL(rim.Radius(), inner, floor_recipe_tol) ||
	rim.Center().DistanceTo(site) > floor_recipe_tol || base_rim.Center().DistanceTo(base) > floor_recipe_tol ||
	!NEAR_EQUAL(base_rim.Radius(), radius, floor_recipe_tol) ||
	base_rim.MidPoint().DistanceTo(base + radius * forward) > floor_recipe_tol)
	return nullptr;
    const auto across = ON_CrossProduct(forward, up);
    const ON_Plane frame(site, across, forward);
    const auto guards = bounded_recipe_guards(part, frame);
    if (!flange_plane(part, rear, -forward, rear_plane) || !band_parallel(rear_cylinder.Axis(), across) ||
	!NEAR_ZERO((rear_cylinder.Center() - site) * up, floor_recipe_tol) ||
	!NEAR_EQUAL(rear_cylinder.circle.Radius(), roll, floor_recipe_tol) ||
	!NEAR_EQUAL(rear_plane.DistanceTo(rear_cylinder.Center()), roll, floor_recipe_tol) ||
	!NEAR_ZERO(rear_plane.Normal() * across, ON_SQRT_EPSILON) ||
	rear_plane.Normal() * forward >= -ON_SQRT_EPSILON || rear_plane.Normal() * up <= ON_SQRT_EPSILON)
	return nullptr;

    std::array<flange_side, 2> sides;
    for (size_t index = 0; index < sides.size(); ++index) {
	if (!flange_side_supports(topology, corners[index], frame, roll, guards, sides[index]))
	    return nullptr;
    }
    if (sides.front().wall.Normal() * sides.back().wall.Normal() >= 0.0 ||
	sides.front().inner_wall.DistanceTo(sides.back().inner_wall.Origin()) <= floor_recipe_tol)
	return nullptr;
    const auto matches_end = [&](const ON_Arc &arc, const ON_Plane &first_side, const ON_Plane &last_side) {
	const auto matches = [&](const ON_3dPoint &first_end, const ON_3dPoint &last_end) {
	    return NEAR_ZERO(first_side.DistanceTo(first_end), floor_recipe_tol) &&
		NEAR_ZERO(last_side.DistanceTo(last_end), floor_recipe_tol);
	};
	return matches(arc.StartPoint(), arc.EndPoint()) || matches(arc.EndPoint(), arc.StartPoint());
    };
    if (!matches_end(rim, sides.front().inner_wall, sides.back().inner_wall) ||
	!matches_end(base_rim, ON_Plane(sides.front().site, across), ON_Plane(sides.back().site, across)))
	return nullptr;

    const double rear_station = (rear_cylinder.Center() - site) * forward;
    std::vector<ON_Plane> stock{ON_Plane(base, -up), ON_Plane(roof_plane.Origin(), up),
	ON_Plane(site + rear_station * forward, -forward), ON_Plane(site + radius * forward, forward)};
    for (const auto &side : sides) {
	const auto &normal = side.wall.Normal();
	const auto flank = ((side.roll.Center() - site) * normal) * normal;
	const auto rear_corner = flank + rear_station * forward;
	if (rear_corner.Length() >= inner - floor_recipe_tol)
	    return nullptr;
	stock.emplace_back(site + flank, normal);
    }
    auto root = std::make_unique<csg_recipe_node>();
    auto nose_lower = std::make_unique<csg_recipe_node>();
    auto nose_upper = std::make_unique<csg_recipe_node>();
    if (!floor_add(*root, guards.bounded(std::move(stock))) ||
	!floor_add(*root, floor_primitive(CYLINDER, base, (height + roll) * up, radius), CSG_BOOL_INTERSECT) ||
	!floor_add(*nose_lower, guards.bounded({ON_Plane(site, up)})) ||
	!floor_add(*nose_lower, floor_primitive(TORUS, site, up, radius, roll), CSG_BOOL_INTERSECT) ||
	!floor_add(*nose_upper, guards.bounded({ON_Plane(site, -up)})) ||
	!floor_add(*nose_upper, floor_primitive(CYLINDER, base, (height + roll) * up, inner), CSG_BOOL_SUBTRACT) ||
	!floor_add(*root, std::move(nose_lower), CSG_BOOL_SUBTRACT) ||
	!floor_add(*root, std::move(nose_upper), CSG_BOOL_SUBTRACT) ||
	!flange_roll_cuts(*root, guards, frame, rear_cylinder, rear_plane))
	return nullptr;
    for (auto &side : sides) {
	if (!flange_roll_cuts(*root, guards, frame, side.roll, side.wall) ||
	    !floor_add(*root, std::move(side.notch), CSG_BOOL_SUBTRACT))
	    return nullptr;
    }
    return root;
}

}

namespace {

bool
mount_plane_intersection(ON_3dPoint &point, const ON_Plane &first, const ON_Plane &second, const ON_Plane &third)
{
    const auto cross = ON_CrossProduct(first.Normal(), second.Normal());
    const double determinant = third.Normal() * cross;
    if (NEAR_ZERO(determinant, ON_SQRT_EPSILON))
	return false;
    const auto &site = first.Origin();
    point = site - (second.DistanceTo(site) * ON_CrossProduct(third.Normal(), first.Normal()) +
	third.DistanceTo(site) * cross) / determinant;
    return point.IsValid();
}

ON_Plane
mount_offset(const ON_Plane &plane, double distance)
{
    return ON_Plane(plane.Origin() + distance * plane.Normal(), plane.Normal());
}

bool
mount_convex_vertex(const ON_3dPoint &point, const std::vector<ON_Plane> &planes)
{
    return std::all_of(planes.begin(), planes.end(), [&](const ON_Plane &plane) {
	return plane.DistanceTo(point) <= floor_recipe_tol;
    });
}

floor_node
mount_rounded_stock(const floor_guards &guards, const std::vector<ON_Plane> &rounded, double radius)
{
    std::vector<ON_Plane> inset;
    for (const auto &plane : rounded)
	inset.push_back(mount_offset(plane, -radius));
    inset.insert(inset.end(), guards.box.begin(), guards.box.end());
    auto stock = std::make_unique<csg_recipe_node>();
    if (!floor_add(*stock, guards.bounded(inset)))
	return nullptr;
    for (size_t first = 0; first < rounded.size(); ++first) {
	const auto &plane = inset[first];
	std::vector<ON_Plane> panel{rounded[first]};
	if (!offset_face_footprint(panel, inset, first) || !floor_add(*stock, guards.bounded(std::move(panel))))
	    return nullptr;
	for (size_t second = first + 1; second < rounded.size(); ++second) {
	    std::vector<ON_3dPoint> ends;
	    for (size_t third = 0; third < inset.size(); ++third) {
		ON_3dPoint point;
		if (third == first || third == second || !mount_plane_intersection(point, plane, inset[second], inset[third]) ||
		    !mount_convex_vertex(point, inset))
		    continue;
		if (std::any_of(ends.begin(), ends.end(), [&](const ON_3dPoint &end) {
			return end.DistanceTo(point) <= floor_recipe_tol;
		    }))
		    continue;
		ends.push_back(point);
		if (third > second && third < rounded.size())
		    floor_add(*stock, floor_primitive(SPHERE, point, ON_3dVector::ZeroVector, radius));
	    }
	    if (ends.empty())
		continue;
	    if (ends.size() != 2)
		return nullptr;
	    floor_add(*stock, floor_primitive(CYLINDER, ends.front(), ends.back() - ends.front(), radius));
	}
    }
    return stock;
}

floor_node
mount_cylinder_fillet(const floor_guards &guards, const ON_Cylinder &support, const ON_Plane &first,
    const ON_Plane &second, std::vector<ON_Plane> bounds, bool reflex)
{
    auto first_tangent = first, second_tangent = second;
    if (reflex) {
	first_tangent.Flip();
	second_tangent.Flip();
	bounds.push_back(first_tangent);
	bounds.push_back(second_tangent);
    }
    if (!floor_cylinder_tangent(support, first_tangent) || !floor_cylinder_tangent(support, second_tangent))
	return nullptr;
    const auto &first_normal = first_tangent.Normal();
    const auto &second_normal = second_tangent.Normal();
    const double alignment = first_normal * second_normal;
    const auto &site = support.Center();
    bounds.emplace_back(site, alignment * first_normal - second_normal);
    bounds.emplace_back(site, alignment * second_normal - first_normal);
    return band_difference(guards.bounded(std::move(bounds)),
	guards.cylinder(site, support.Axis(), support.circle.Radius(), site));
}

floor_node
mount_ellipse_fillet(const floor_guards &guards, const ON_Plane &host, const ON_Cylinder &rail,
    const ON_Arc &leading, const ON_Arc *trailing, const ON_3dVector &end_radial,
    const std::vector<ON_Plane> &limits)
{
    const double tube = leading.Radius();
    const auto ball_plane = mount_offset(host, tube);
    const auto &normal = host.Normal();
    const auto axis = rail.Axis();
    const double alignment = normal * axis;
    if (NEAR_ZERO(alignment, ON_SQRT_EPSILON) || (trailing && !NEAR_EQUAL(tube, trailing->Radius(), floor_recipe_tol)))
	return nullptr;
    const auto site = rail.Center() - (ball_plane.DistanceTo(rail.Center()) / alignment) * axis;
    const auto radial = [&](const ON_3dPoint &point) {
	const auto diff = point - site;
	return (diff - (diff * axis) * axis).UnitVector();
    };
    const auto first_radial = radial(leading.Center());
    const auto last_radial = trailing ? radial(trailing->Center()) : (end_radial - (end_radial * axis) * axis).UnitVector();
    if (!first_radial.IsUnitVector() || !last_radial.IsUnitVector())
	return nullptr;
    const auto lateral = ON_CrossProduct(axis, first_radial);
    const double sweep = atan2(lateral * last_radial, first_radial * last_radial);
    if (NEAR_ZERO(sweep, ON_SQRT_EPSILON))
	return nullptr;
    const auto ball = [&](double angle, ON_3dVector *arm = nullptr) {
	const auto ray = cos(angle) * first_radial + sin(angle) * lateral;
	if (arm)
	    *arm = ray;
	const auto offset = (rail.circle.Radius() + tube) * ray;
	return site + offset - ((normal * offset) / alignment) * axis;
    };
    constexpr int sectors = 8;
    const double step = sweep / sectors;
    auto stock = std::make_unique<csg_recipe_node>();
    auto first = leading.Center();
    for (int sector = 0; sector < sectors; ++sector) {
	ON_3dVector arm;
	const auto midpoint = ball((sector + 0.5) * step, &arm);
	const auto last = sector + 1 == sectors && trailing ? trailing->Center() : ball((sector + 1) * step);
	const auto chord = last - first;
	const auto half = midpoint - first;
	ON_3dPoint center;
	if (!mount_plane_intersection(center, ball_plane, ON_Plane(first + 0.5 * chord, chord),
		ON_Plane(first + 0.5 * half, half)))
	    return nullptr;
	const double ring = center.DistanceTo(first);
	const double height = host.DistanceTo(midpoint - tube * arm);
	if (ring <= tube || height <= floor_recipe_tol)
	    return nullptr;
	auto window = limits;
	window.push_back(floor_halfspace(first, sector == 0 ? leading.plane.Normal() : ON_CrossProduct(first - site, normal), midpoint));
	window.push_back(floor_halfspace(last, sector + 1 == sectors && trailing ? trailing->plane.Normal() :
		ON_CrossProduct(last - site, normal), midpoint));
	auto slice = std::make_unique<csg_recipe_node>();
	if (!floor_add(*slice, floor_primitive(CYLINDER, center - tube * normal, height * normal, ring)) ||
	    !floor_add(*slice, guards.bounded(std::move(window)), CSG_BOOL_INTERSECT) ||
	    !floor_add(*slice, floor_primitive(TORUS, center, normal, ring, tube), CSG_BOOL_SUBTRACT) ||
	    !floor_add(*stock, std::move(slice)))
	    return nullptr;
	first = last;
    }
    return stock;
}

struct drafted_mount {
    const floor_topology &topology;
    const std::set<int> &faces;
    int host, underside;
    std::map<int, ON_Plane> planes;
    std::map<int, ON_Cylinder> rolls;
    std::vector<int> wings;
    int web = -1, floor = -1, roof = -1, web_roll = -1, roof_roll = -1;
    double radius = 0.0;
    ON_Plane frame;
    floor_guards guards;

    bool separates(int index, int first, int second, bool reflex) const
    {
	const auto &links = topology.links[index];
	if (!links.count(first) || !links.count(second))
	    return false;
	const auto &roll = rolls.at(index);
	for (int face : {first, second}) {
	    auto plane = planes.at(face);
	    if (reflex)
		plane.Flip();
	    if (!floor_cylinder_tangent(roll, plane))
		return false;
	}
	return true;
    }

    int rail(int first, int second, bool reflex) const
    {
	int match = -1;
	for (const auto &[index, cylinder] : rolls) {
	    if (!separates(index, first, second, reflex))
		continue;
	    if (match >= 0)
		return -1;
	    match = index;
	}
	return match;
    }

    bool read(const ON_Plane &host_plane, const ON_Plane &bottom)
    {
	const auto &part = topology.part;
	const auto up = -bottom.Normal();
	const auto forward = (host_plane.Normal() - (host_plane.Normal() * up) * up).UnitVector();
	if (!forward.IsUnitVector())
	    return false;
	const auto across = ON_CrossProduct(forward, up);
	frame = ON_Plane(bottom.Origin(), across, forward);
	planes.emplace(host, host_plane);
	planes.emplace(underside, bottom);
	for (int index : faces) {
	    if (topology.types[index] == SURFACE_PLANE) {
		ON_Plane plane;
		if (!outward_support_plane(plane, part.m_F[index]))
		    return false;
		planes.emplace(index, plane);
	    } else if (topology.types[index] == SURFACE_CYLINDER) {
		ON_Cylinder cylinder;
		if (!part.m_F[index].IsCylinder(&cylinder, floor_recipe_tol))
		    return false;
		rolls.emplace(index, cylinder);
	    }
	}
	for (const auto &[index, plane] : planes) {
	    if (!faces.count(index))
		continue;
	    if (plane.Normal().IsParallelTo(forward, ON_SQRT_EPSILON) == -1) {
		const int roll = rail(index, underside, true);
		if (roll >= 0) {
		    if (web >= 0)
			return false;
		    web = index;
		    web_roll = roll;
		}
	    }
	    if (plane.Normal() * up > fabs(plane.Normal() * forward)) {
		const int roll = rail(index, host, true);
		if (roll >= 0) {
		    if (roof >= 0)
			return false;
		    roof = index;
		    roof_roll = roll;
		}
	    }
	}
	if (web < 0 || roof < 0)
	    return false;
	for (int index : topology.mates(web, SURFACE_PLANE)) {
	    if (!faces.count(index))
		return false;
	    if (planes.at(index).Normal().IsParallelTo(up, ON_SQRT_EPSILON) == -1) {
		if (floor >= 0 || bottom.DistanceTo(planes.at(index).Origin()) <= floor_recipe_tol)
		    return false;
		floor = index;
	    } else if (topology.links[index].count(underside) && rail(index, host, true) >= 0) {
		wings.push_back(index);
	    } else {
		return false;
	    }
	}
	if (floor < 0 || wings.size() != 2)
	    return false;
	radius = rolls.at(roof_roll).circle.Radius();
	if (radius <= floor_recipe_tol)
	    return false;
	ON_Xform to_frame;
	if (!to_frame.ChangeBasis(ON_xy_plane, frame))
	    return false;
	ON_BoundingBox bounds;
	for (const auto &[mates, edges] : topology.edges) {
	    if (!faces.count(mates.first) && !faces.count(mates.second))
		continue;
	    for (int index : edges) {
		ON_BoundingBox edge;
		if (!brep_csg::projected_edge_bounds(edge, part.m_E[index], to_frame))
		    return false;
		bounds.Union(edge);
	    }
	}
	if (!bounds.IsValid())
	    return false;
	const double margin = 2.0 * radius;
	guards.span = bounds.Diagonal().Length() + 2.0 * margin;
	const ON_3dVector axes[] = {frame.xaxis, frame.yaxis, frame.zaxis};
	for (int coordinate = 0; coordinate < 3; ++coordinate) {
	    const auto &axis = axes[coordinate];
	    guards.box.emplace_back(frame.Origin() + (bounds.Max()[coordinate] + margin) * axis, axis);
	    guards.box.emplace_back(frame.Origin() + (bounds.Min()[coordinate] - margin) * axis, -axis);
	}
	return true;
    }

    floor_node root_blends(struct bu_vls *msgs) const
    {
	auto fills = std::make_unique<csg_recipe_node>();
	const auto &bottom = planes.at(underside);
	const auto &wall = planes.at(host);
	const auto &cap = planes.at(roof);
	const auto &base = planes.at(floor);
	if (!floor_add(*fills, mount_cylinder_fillet(guards, rolls.at(web_roll), bottom, planes.at(web),
		{planes.at(wings.front()), planes.at(wings.back()), base}, true)))
	    return nullptr;
	std::vector<ON_Arc> cap_seams;
	for (int wing : wings) {
	    const int wing_roll = rail(wing, host, true);
	    const int convex = rail(wing, roof, false);
	    if (wing_roll < 0 || convex < 0)
		return nullptr;
	    int junction = -1;
	    for (int index : topology.links[wing_roll]) {
		if (topology.types[index] != SURFACE_GENERAL || topology.links[index] != std::set<int>{host, convex, wing_roll, roof_roll})
		    continue;
		if (junction >= 0)
		    return nullptr;
		junction = index;
	    }
	    ON_Arc lead, end;
	    if (junction < 0 || !topology.rim(lead, wing_roll, junction) || !topology.rim(end, roof_roll, junction)) {
		if (msgs)
		    bu_vls_printf(msgs, "Drafted mount is missing a circular root seam at face %d\n", wing_roll);
		return nullptr;
	    }
	    const auto normal = lead.plane.Normal();
	    const auto end_limit = ON_Plane(lead.Center(), normal * bottom.Normal() <= 0.0 ? normal : -normal);
	    if (!floor_add(*fills, mount_cylinder_fillet(guards, rolls.at(wing_roll), wall, planes.at(wing),
		    {bottom, end_limit, base}, true)) ||
		!floor_add(*fills, mount_ellipse_fillet(guards, wall, rolls.at(convex), lead, &end, ON_3dVector::ZeroVector, {base})))
		return nullptr;
	    cap_seams.push_back(end);
	}
	const auto midpoint = cap_seams.front().Center() + 0.5 * (cap_seams.back().Center() - cap_seams.front().Center());
	return floor_add(*fills, mount_cylinder_fillet(guards, rolls.at(roof_roll), wall, cap,
	    {floor_halfspace(cap_seams.front().Center(), cap_seams.front().plane.Normal(), midpoint),
	     floor_halfspace(cap_seams.back().Center(), cap_seams.back().plane.Normal(), midpoint), base}, true)) ?
	    std::move(fills) : nullptr;
    }

    floor_node notch(int recessed, int side, double deviation) const
    {
	const int upright = rail(recessed, side, true);
	const int across = rail(recessed, roof, false);
	if (upright < 0 || across < 0 || !topology.links[upright].count(floor))
	    return nullptr;
	int blend = -1;
	for (int index : topology.links[upright]) {
	    if (topology.types[index] != SURFACE_GENERAL || !topology.links[index].count(across) ||
		!topology.links[index].count(roof))
		continue;
	    if (blend >= 0)
		return nullptr;
	    blend = index;
	}
	if (blend < 0)
	    return nullptr;
	const auto &cap = planes.at(roof);
	const auto &base = planes.at(floor);
	const auto &up = frame.Normal();
	const auto &corner = rolls.at(upright);
	ON_Arc leading;
	floor_node top;
	ON_Plane split;
	if (topology.rim(leading, blend, upright) && topology.links[blend].count(side)) {
	    auto normal = leading.plane.Normal();
	    if (normal * up < 0.0)
		normal = -normal;
	    split = ON_Plane(leading.Center(), normal);
	    top = mount_ellipse_fillet(guards, planes.at(side), rolls.at(across), leading, nullptr, cap.Normal(), {base, cap});
	} else {
	    const int side_roll = rail(side, roof, false);
	    ON_Arc trailing;
	    if (side_roll < 0 || !topology.rim(leading, blend, across) || !topology.rim(trailing, blend, side_roll))
		return nullptr;
	    torus_face_fit fit = {};
	    torus_seam_fit seamed = {};
	    const auto &face = topology.part.m_F[blend];
	    if (!fit_torus_face(&fit, seamed, face) || fit.peak > deviation || fit.ring_radius <= fit.tube_radius)
		return nullptr;
	    const auto joint = topology.edges.find(std::minmax(upright, blend));
	    if (joint == topology.edges.end() || joint->second.size() != 1)
		return nullptr;
	    const auto &edge = topology.part.m_E[joint->second.front()];
	    if (!split.CreateFromPoints(edge.PointAtStart(), edge.PointAt(edge.Domain().Mid()), edge.PointAtEnd()))
		return nullptr;
	    if (split.Normal() * up < 0.0)
		split.Flip();
	    const auto &normal = cap.Normal();
	constexpr double seam_overlap_fraction = 0.1;
	const double overlap = fit.tube_radius * seam_overlap_fraction;
	    const auto middle = leading.Center() + 0.5 * (trailing.Center() - leading.Center()) +
	    (fabs(cap.DistanceTo(leading.Center()) - cap.DistanceTo(trailing.Center())) + 2.0 * overlap) * normal;
	    std::vector<ON_Plane> limits{base, cap,
	    ON_Plane(fit.center - overlap * normal, -normal),
		floor_halfspace(leading.Center(), leading.plane.Normal(), middle),
		floor_halfspace(trailing.Center(), trailing.plane.Normal(), middle)};
	    const double width = fit.ring_radius + fit.tube_radius;
	    for (const auto &axis : {frame.xaxis, frame.yaxis}) {
		limits.emplace_back(fit.center + width * axis, axis);
		limits.emplace_back(fit.center - width * axis, -axis);
	    }
	    auto ring = std::make_unique<csg_recipe_node>();
	    auto fill = band_difference(guards.bounded(limits), guards.cylinder(fit.center, fit.axis, fit.ring_radius, fit.center));
	    if (!floor_add(*ring, floor_primitive(TORUS, fit.center, fit.axis, fit.ring_radius, fit.tube_radius)) ||
		!floor_add(*ring, guards.bounded(limits), CSG_BOOL_INTERSECT) || !fill || !floor_add(*fill, std::move(ring)))
		return nullptr;
	    top = std::move(fill);
	}
	auto result = std::make_unique<csg_recipe_node>();
	if (!floor_add(*result, mount_cylinder_fillet(guards, corner, planes.at(recessed), planes.at(side), {base, split}, true)) ||
	    !floor_add(*result, std::move(top)))
	    return nullptr;
	return result;
    }

    floor_node exterior(double deviation) const
    {
	const auto &cap = planes.at(roof);
	const auto &base = planes.at(floor);
	const auto &up = frame.Normal();
	const auto &forward = frame.yaxis;
	std::set<int> ends;
	for (const auto &[index, plane] : planes) {
	    const auto normal = plane.Normal() - (plane.Normal() * up) * up;
	    if (faces.count(index) && index != roof && normal.IsParallelTo(forward, ON_SQRT_EPSILON) == 1)
		ends.insert(index);
	}
	if (ends.empty())
	    return nullptr;
	const auto make_cell = [&](const std::vector<int> &indices) -> floor_node {
	    std::vector<ON_Plane> rounded{cap};
	    std::vector<int> sharp;
	    for (int index : indices) {
		if (rail(index, roof, false) >= 0)
		    rounded.push_back(planes.at(index));
		else if (topology.links[index].count(roof))
		    sharp.push_back(index);
		else
		    return nullptr;
	    }
	    auto cell = std::make_unique<csg_recipe_node>();
	    if (!floor_add(*cell, mount_rounded_stock(guards, rounded, radius)))
		return nullptr;
	    for (int index : sharp) {
		if (!floor_add(*cell, guards.bounded({planes.at(index)}), CSG_BOOL_INTERSECT))
		    return nullptr;
		for (int side : indices) {
		    if (side == index || std::find(sharp.begin(), sharp.end(), side) != sharp.end())
			continue;
		    const int fillet = rail(index, side, false);
		    if (fillet >= 0 && !floor_add(*cell, mount_cylinder_fillet(guards, rolls.at(fillet), planes.at(index),
			    planes.at(side), {base}, false), CSG_BOOL_SUBTRACT))
			return nullptr;
		}
	    }
	    return cell;
	};
	if (ends.size() == 1)
	    return make_cell({wings.front(), wings.back(), *ends.begin()});
	if (ends.size() != wings.size() + 1)
	    return nullptr;
	std::vector<std::pair<int, int>> fingers;
	for (int wing : wings) {
	    int end = -1;
	    for (int index : ends) {
		if (rail(index, wing, false) < 0)
		    continue;
		if (end >= 0)
		    return nullptr;
		end = index;
	    }
	    if (end < 0)
		return nullptr;
	    ends.erase(end);
	    fingers.emplace_back(wing, end);
	}
	const int recessed = *ends.begin();
	auto stock = std::make_unique<csg_recipe_node>();
	if (!floor_add(*stock, make_cell({wings.front(), wings.back(), recessed})))
	    return nullptr;
	for (const auto &[wing, end] : fingers) {
	    int side = -1;
	    for (const auto &[index, plane] : planes) {
		if (!faces.count(index) || index == floor || index == wing || index == roof ||
		    rail(index, end, false) < 0 || (!topology.links[index].count(recessed) && rail(index, recessed, true) < 0))
		    continue;
		if (side >= 0)
		    return nullptr;
		side = index;
	    }
	    if (side < 0 || !floor_add(*stock, make_cell({wing, side, end})))
		return nullptr;
	    if (rail(recessed, side, true) >= 0 && !floor_add(*stock, notch(recessed, side, deviation)))
		return nullptr;
	}
	return stock;
    }

    bool recesses(csg_recipe_node &stock) const
    {
	const auto up = frame.Normal();
	for (const auto &[index, plane] : planes) {
	    if (!faces.count(index) || plane.Normal().IsParallelTo(up, ON_SQRT_EPSILON) != 1)
		continue;
	    int bore = -1;
	    for (int neighbor : topology.links[index]) {
		if (!rolls.count(neighbor) || !topology.links[neighbor].count(roof) || !band_parallel(rolls.at(neighbor).Axis(), up))
		    continue;
		if (bore >= 0)
		    return false;
		bore = neighbor;
	    }
	    if (bore < 0)
		return false;
	    const auto &cylinder = rolls.at(bore);
	    const auto start = cylinder.Center() - plane.DistanceTo(cylinder.Center()) * up;
	    floor_add(stock, floor_primitive(CYLINDER, start, guards.span * up, cylinder.circle.Radius()), CSG_BOOL_SUBTRACT);
	}
	return true;
    }

    floor_node recipe(double deviation, struct bu_vls *msgs) const
    {
	const auto reject = [&](const char *feature) -> floor_node {
	    if (msgs)
		bu_vls_printf(msgs, "Drafted mount on face %d rejected at %s\n", host, feature);
	    return nullptr;
	};
	auto blank = exterior(deviation);
	if (!blank)
	    return reject("exterior stock");
	auto core = std::make_unique<csg_recipe_node>();
	const auto &bottom = planes.at(underside);
	const auto &base = planes.at(floor);
	if (!floor_add(*core, guards.bounded({base, ON_Plane(bottom.Origin(), -bottom.Normal()), planes.at(web)})) ||
	    !floor_add(*core, guards.bounded({base, bottom})))
	    return reject("web stock");
	auto stock = std::make_unique<csg_recipe_node>();
	if (!floor_add(*stock, std::move(blank)) || !floor_add(*stock, std::move(core), CSG_BOOL_INTERSECT) || !recesses(*stock))
	    return reject("recesses");
	auto root = std::make_unique<csg_recipe_node>();
	if (!floor_add(*root, std::move(stock)) || !floor_add(*root, root_blends(msgs)))
	    return reject("root blends");
	return root;
    }
};

}

floor_node
brep_csg::drafted_mounts(ON_Plane &bottom, int &lower, const floor_topology &topology,
    const std::set<int> &shell_faces, const std::map<int, ON_Plane> &walls, const ON_Plane &top,
    double deviation, struct bu_vls *msgs)
{
    lower = -1;
    for (int face : topology.mates(walls.begin()->first, SURFACE_PLANE)) {
	ON_Plane plane;
	if (shell_faces.count(face) || !outward_support_plane(plane, topology.part.m_F[face]) ||
	    plane.Normal().IsParallelTo(top.Normal(), ON_SQRT_EPSILON) != -1 || top.DistanceTo(plane.Origin()) >= 0.0 ||
	    !std::all_of(walls.begin(), walls.end(), [&](const auto &wall) { return topology.links[wall.first].count(face); }))
	    continue;
	if (lower >= 0)
	    return nullptr;
	lower = face;
	bottom = plane;
    }
    if (lower < 0)
	return nullptr;

    auto assigned = shell_faces;
    assigned.insert(lower);
    auto result = std::make_unique<csg_recipe_node>();
    std::set<int> attached;
    for (int face = 0; face < topology.part.m_F.Count(); ++face) {
	if (!assigned.insert(face).second)
	    continue;
	std::vector<int> frontier{face};
	std::set<int> group{face};
	int host = -1;
	bool meets_floor = false;
	while (!frontier.empty()) {
	    const int current = frontier.back();
	    frontier.pop_back();
	    for (int neighbor : topology.links[current]) {
		if (neighbor == lower) {
		    meets_floor = true;
		} else if (shell_faces.count(neighbor)) {
		    if (!walls.count(neighbor) || (host >= 0 && host != neighbor))
			return nullptr;
		    host = neighbor;
		} else if (assigned.insert(neighbor).second) {
		    group.insert(neighbor);
		    frontier.push_back(neighbor);
		}
	    }
	}
	if (!meets_floor || host < 0 || !attached.insert(host).second)
	    return nullptr;
	drafted_mount mount{topology, group, host, lower};
	if (!mount.read(walls.at(host), bottom)) {
	    if (msgs)
		bu_vls_printf(msgs, "Drafted mount on face %d rejected at support layout\n", host);
	    return nullptr;
	}
	if (!floor_add(*result, mount.recipe(deviation, msgs)))
	    return nullptr;
    }
    return result->children.empty() ? nullptr : std::move(result);
}

bool
brep_csg::try_rounded_shoulder(struct bu_vls *msgs, struct subbrep_island_data &island, int bool_flag)
{
    constexpr int rounded_capsule_face_count = 10;
    constexpr int ramped_pocket_face_count = 9;
    constexpr int drafted_flange_face_count = 22;
    constexpr int rounded_rectangle_min_faces = 18;
    const bool cutter = bool_flag == -1;
    const bool capsule = island.island_faces_cnt == rounded_capsule_face_count &&
	island.island_loops_cnt == island.island_faces_cnt;
    const bool ramped = island.island_faces_cnt == ramped_pocket_face_count &&
	island.island_loops_cnt == island.island_faces_cnt;
    const bool flange = island.island_faces_cnt == drafted_flange_face_count &&
	island.island_loops_cnt == island.island_faces_cnt;
    if ((!capsule && !ramped && island.island_faces_cnt < rounded_rectangle_min_faces) ||
	(cutter && island.island_faces_cnt != rounded_rectangle_min_faces))
	return false;
    std::unique_ptr<ON_Brep> part(subbrep_make_brep_from_loops(island.brep,
	island.island_loops, island.island_loops_cnt, island.fil, island.fil_cnt));
    if (!part || part->m_F.Count() != island.island_faces_cnt || !part->IsValid() || !part->IsSolid())
	return false;
    auto root = flange ? drafted_flange_recipe(*part) : nullptr;
    const bool matched_flange = static_cast<bool>(root);
    if (!root)
	root = ramped ? ramped_pocket_recipe(*part) :
	(capsule ? rounded_capsule_recipe(*part, msgs) : rounded_rectangle_recipe(*part, cutter));
    if (!root)
	return false;
    replace_nested_nucleus(island, std::move(root), cutter ? CSG_BOOL_SUBTRACT : CSG_BOOL_UNION);
    if (msgs) {
	const char *name = matched_flange ? "drafted flange" : (ramped ? "ramped pocket" :
	    (capsule ? "rounded capsule shoulder" : "rounded rectangle shoulder"));
	bu_vls_printf(msgs, "Recognized %s%s\n", name, cutter ? " cutter" : "");
    }
    return true;
}
