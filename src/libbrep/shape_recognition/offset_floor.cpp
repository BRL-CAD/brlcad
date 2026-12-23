/*           O F F S E T _ F L O O R . C P P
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
using brep_csg::floor_topology;
using brep_csg::partition_edge_arc;
using brep_csg::replace_nested_nucleus;

namespace {
struct offset_floor_rail {
    int wall;
    std::array<ON_3dPoint, 2> ends;
    ON_Plane side;
};

bool
match_offset_floor_rail(const floor_topology &topology, int index, int floor,
    const ON_3dPoint &level, const ON_3dVector &up, double radius, offset_floor_rail &rail)
{
    const auto planes = topology.mates(index, SURFACE_PLANE);
    const auto floor_edge = topology.edges.find(std::minmax(index, floor));
    if (planes.size() != 2 || topology.links[index].size() != 4 ||
	floor_edge == topology.edges.end() || floor_edge->second.size() != 1)
	return false;
    rail.wall = planes.front() == floor ? planes.back() : planes.front();
    ON_Cylinder roll;
    ON_Plane wall;
    const auto &edge = topology.part.m_E[floor_edge->second.front()];
    if (!edge.IsLinear(floor_recipe_tol) || !topology.part.m_F[index].IsCylinder(&roll, floor_recipe_tol) ||
	!topology.part.m_F[rail.wall].IsPlanar(&wall, floor_recipe_tol) ||
	!NEAR_EQUAL(roll.circle.Radius(), radius, floor_recipe_tol) ||
	!NEAR_ZERO(roll.Axis() * up, ON_SQRT_EPSILON) || !NEAR_ZERO(wall.Normal() * up, ON_SQRT_EPSILON) ||
	!NEAR_ZERO((roll.Center() - level) * up, floor_recipe_tol))
	return false;
    wall = floor_halfspace(wall.Origin(), wall.Normal(), roll.Center());
    if (!floor_cylinder_tangent(roll, wall))
	return false;
    rail.ends = {edge.PointAtStart() + radius * up, edge.PointAtEnd() + radius * up};
    for (const auto &end : rail.ends) {
	if (ON_CrossProduct(end - roll.Center(), roll.Axis()).Length() > floor_recipe_tol)
	    return false;
    }
    rail.side = ON_Plane(rail.ends.front(), wall.Normal());
    return rail.ends.front().DistanceTo(rail.ends.back()) > floor_recipe_tol;
}

bool
offset_rim(const floor_topology &topology, int first, int second, const ON_3dPoint &center,
    const ON_3dVector &axis, double radius, const ON_3dVector &start, const ON_3dVector &end,
    ON_Arc *matched = nullptr)
{
    ON_Arc arc;
    if (!topology.rim(arc, first, second) || arc.Center().DistanceTo(center) > floor_recipe_tol ||
	!NEAR_EQUAL(arc.Radius(), radius, floor_recipe_tol) || !band_parallel(arc.plane.Normal(), axis) ||
	arc.AngleRadians() >= ON_PI)
	return false;
    const auto expected_start = center + radius * start;
    const auto expected_end = center + radius * end;
    const auto endpoints = [&](const ON_3dPoint &lhs, const ON_3dPoint &rhs) {
	return lhs.DistanceTo(expected_start) <= floor_recipe_tol && rhs.DistanceTo(expected_end) <= floor_recipe_tol;
    };
    if (!endpoints(arc.StartPoint(), arc.EndPoint()) && !endpoints(arc.EndPoint(), arc.StartPoint()))
	return false;
    if (matched)
	*matched = arc;
    return true;
}

bool
offset_rail_end(const floor_topology &topology, int rail_index, int corner_index,
    const offset_floor_rail &rail, const ON_3dPoint &site, const ON_3dVector &up, double radius)
{
    auto axis = rail.ends.back() - rail.ends.front();
    if (!axis.Unitize())
	return false;
    return std::any_of(rail.ends.begin(), rail.ends.end(), [&](const ON_3dPoint &end) {
	    return end.DistanceTo(site) <= floor_recipe_tol;
	}) && offset_rim(topology, rail_index, corner_index, site, axis, radius, -up, rail.side.Normal());
}

bool
offset_floor_post(const floor_topology &topology, int face, int corner, int roof,
    const offset_floor_rail &first, const offset_floor_rail &last, const ON_3dPoint &site,
    const ON_3dVector &up, double radius, double height, double sign)
{
    ON_Cylinder cylinder;
    return topology.links[face] == std::set<int>{corner, roof, first.wall, last.wall} &&
	topology.part.m_F[face].IsCylinder(&cylinder, floor_recipe_tol) && band_parallel(cylinder.Axis(), up) &&
	NEAR_EQUAL(cylinder.circle.Radius(), radius, floor_recipe_tol) &&
	ON_CrossProduct(cylinder.Center() - site, up).Length() <= floor_recipe_tol &&
	offset_rim(topology, face, corner, site, up, radius, sign * first.side.Normal(), sign * last.side.Normal()) &&
	offset_rim(topology, face, roof, site + height * up, up, radius,
	    sign * first.side.Normal(), sign * last.side.Normal());
}

floor_node
offset_floor_strip(const floor_guards &guards, const offset_floor_rail &rail,
    const ON_Plane &start, const ON_Plane &end, const ON_Plane &outer)
{
    auto axis = rail.ends.back() - rail.ends.front();
    if (!axis.Unitize())
	return nullptr;
    return guards.bounded({start, end, outer, ON_Plane(rail.side.Origin(), -rail.side.Normal()),
	ON_Plane(rail.ends.front(), -axis), ON_Plane(rail.ends.back(), axis)});
}

bool
offset_floor_rail_stock(csg_recipe_node &root, const floor_guards &guards, const offset_floor_rail &rail,
    const ON_Plane &start, const ON_Plane &end, double radius)
{
    const auto &normal = rail.side.Normal();
    return floor_add(root, floor_primitive(CYLINDER, rail.ends.front(), rail.ends.back() - rail.ends.front(), radius)) &&
	floor_add(root, offset_floor_strip(guards, rail, start, end, ON_Plane(rail.side.Origin() + radius * normal, normal)));
}

floor_node
offset_floor_recipe(const ON_Brep &part)
{
    const floor_topology topology(part);
    const auto &links = topology.links;
    int inside_corner = -1;
    for (int face = 0; face < part.m_F.Count(); ++face) {
	if (part.m_F[face].LoopCount() != 1 || !part.m_F[face].OuterLoop())
	    return nullptr;
	if (topology.types[face] == SURFACE_TORUS) {
	    if (inside_corner >= 0)
		return nullptr;
	    inside_corner = face;
	}
    }
    if (inside_corner < 0 || links[inside_corner].size() != 4)
	return nullptr;
    const auto floors = topology.mates(inside_corner, SURFACE_PLANE);
    const auto inside_cylinders = topology.mates(inside_corner, SURFACE_CYLINDER);
    if (floors.size() != 1 || inside_cylinders.size() != 3)
	return nullptr;
    const int floor = floors.front();
    ON_Plane floor_plane;
    ON_Torus torus;
    if (!part.m_F[floor].IsPlanar(&floor_plane, floor_recipe_tol) ||
	!part.m_F[inside_corner].IsTorus(&torus, floor_recipe_tol))
	return nullptr;
    const auto &center = torus.Center();
    const auto up = floor_plane.Normal() * (center - floor_plane.Origin()) > 0.0 ?
	floor_plane.Normal() : -floor_plane.Normal();
    const double major = torus.MajorRadius();
    const double roll = torus.MinorRadius();
    const double inner = major - roll;
    const auto base = center - roll * up;
    if (inner <= floor_recipe_tol || !band_parallel(torus.Axis(), up) ||
	!NEAR_ZERO(floor_plane.DistanceTo(base), floor_recipe_tol))
	return nullptr;

    std::map<int, offset_floor_rail> rails;
    std::map<int, std::vector<int>> corner_rails;
    std::set<int> walls;
    for (int index : topology.mates(floor, SURFACE_CYLINDER)) {
	offset_floor_rail rail;
	if (!match_offset_floor_rail(topology, index, floor, center, up, roll, rail) || !walls.insert(rail.wall).second)
	    return nullptr;
	for (int neighbor : links[index]) {
	    if (neighbor != floor && neighbor != rail.wall)
		corner_rails[neighbor].push_back(index);
	}
	rails.emplace(index, std::move(rail));
    }
    const auto inside = corner_rails.find(inside_corner);
    if (inside == corner_rails.end() || inside->second.size() != 2 ||
	rails.size() + 1 != links[floor].size() || rails.size() != corner_rails.size())
	return nullptr;
    const auto &first = rails.at(inside->second.front());
    const auto &last = rails.at(inside->second.back());
    const auto inside_post = std::find_if(inside_cylinders.begin(), inside_cylinders.end(), [&](int face) {
	return rails.count(face) == 0;
    });
    if (inside_post == inside_cylinders.end())
	return nullptr;
    int roof = -1;
    for (int face : topology.mates(*inside_post, SURFACE_PLANE)) {
	if (face == first.wall || face == last.wall)
	    continue;
	if (roof >= 0)
	    return nullptr;
	roof = face;
    }
    ON_Plane roof_plane;
    if (roof < 0 || !part.m_F[roof].IsPlanar(&roof_plane, floor_recipe_tol) ||
	!band_parallel(roof_plane.Normal(), up))
	return nullptr;
    const double height = (roof_plane.Origin() - center) * up;
    const auto &first_normal = first.side.Normal();
    const auto &last_normal = last.side.Normal();
    ON_Arc sector;
    if (height < roll || !offset_floor_post(topology, *inside_post, inside_corner, roof, first, last,
	    center, up, inner, height, -1.0) || !offset_rim(topology, floor, inside_corner, base, up, major,
	    -first_normal, -last_normal, &sector))
	return nullptr;

    const auto guards = bounded_recipe_guards(part, ON_Plane(center, first_normal, ON_CrossProduct(up, first_normal)));
    const ON_Plane lower(base, -up);
    const ON_Plane upper(center + height * up, up);
    std::vector<ON_Plane> shared{lower, upper};
    auto root = std::make_unique<csg_recipe_node>();
    std::map<int, std::vector<ON_3dPoint>> rail_sites;
    std::set<int> posts{*inside_post};
    for (const auto &[corner, neighbors] : corner_rails) {
	if (neighbors.size() != 2)
	    return nullptr;
	ON_3dPoint site;
	if (corner != inside_corner) {
	    if (topology.types[corner] != SURFACE_SPHERE || links[corner].size() != 3)
		return nullptr;
	    ON_Sphere sphere;
	    if (!part.m_F[corner].IsSphere(&sphere, floor_recipe_tol) || !NEAR_EQUAL(sphere.Radius(), roll, floor_recipe_tol) ||
		!NEAR_ZERO((sphere.Center() - center) * up, floor_recipe_tol))
		return nullptr;
	    site = sphere.Center();
	    const auto &cylinders = links[corner];
	    const auto post = std::find_if(cylinders.begin(), cylinders.end(), [&](int face) { return rails.count(face) == 0; });
	    if (post == cylinders.end() || !posts.insert(*post).second ||
		!offset_floor_post(topology, *post, corner, roof, rails.at(neighbors.front()), rails.at(neighbors.back()),
		    site, up, roll, height, 1.0))
		return nullptr;
	    floor_add(*root, floor_primitive(SPHERE, site, ON_3dVector::ZeroVector, roll));
	    floor_add(*root, floor_primitive(CYLINDER, site, height * up, roll));
	}
	for (int rail_index : neighbors) {
	    const auto &rail = rails.at(rail_index);
	    const auto endpoint = corner == inside_corner ? center - major * rail.side.Normal() : site;
	    if (!offset_rail_end(topology, rail_index, corner, rail, endpoint, up, roll))
		return nullptr;
	    rail_sites[rail_index].push_back(endpoint);
	}
    }
    if (part.m_F.Count() != static_cast<int>(2 + rails.size() + walls.size() + posts.size() + corner_rails.size()))
	return nullptr;
    auto roof_mates = walls;
    roof_mates.insert(posts.begin(), posts.end());
    if (roof_mates != links[roof])
	return nullptr;

    const ON_Plane seam(center, -up);
    for (const auto &[index, rail] : rails) {
	const auto &sites = rail_sites.at(index);
	if (sites.size() != 2 || sites.front().DistanceTo(sites.back()) <= floor_recipe_tol)
	    return nullptr;
	if (!offset_floor_rail_stock(*root, guards, rail, seam, upper, roll))
	    return nullptr;
	if (index != inside->second.front() && index != inside->second.back())
	    shared.push_back(rail.side);
    }
    for (const auto &[index, rail] : rails) {
	for (const auto &site : rail_sites.at(index)) {
	    if (std::any_of(shared.begin(), shared.end(), [&](const ON_Plane &limit) {
		    return limit.DistanceTo(site) > floor_recipe_tol;
		}) || std::min(first.side.DistanceTo(site), last.side.DistanceTo(site)) > floor_recipe_tol)
		return nullptr;
	}
    }
    for (const auto *side : {&first.side, &last.side}) {
	auto cell = shared;
	cell.push_back(*side);
	if (!floor_add(*root, guards.bounded(std::move(cell))))
	    return nullptr;
    }

    for (const auto &normal : {first_normal, last_normal})
	shared.push_back(floor_halfspace(center, ON_CrossProduct(up, normal), sector.MidPoint()));
    const auto radial = [&](double radius) {
	return floor_primitive(CYLINDER, base, (height + roll) * up, radius);
    };
    auto lower_sector = shared;
    lower_sector.emplace_back(center, up);
    shared.emplace_back(center, -up);
    auto blend = std::make_unique<csg_recipe_node>();
    if (!floor_add(*blend, guards.bounded(lower_sector)) ||
	!floor_add(*blend, radial(major), CSG_BOOL_INTERSECT) ||
	!floor_add(*blend, floor_primitive(TORUS, center, up, major, roll), CSG_BOOL_INTERSECT) ||
	!floor_add(*root, band_difference(guards.bounded(std::move(lower_sector)), radial(major))) ||
	!floor_add(*root, std::move(blend)) ||
	!floor_add(*root, band_difference(guards.bounded(std::move(shared)), radial(inner))))
	return nullptr;
    return root;
}

floor_node
drafted_floor_cutter_recipe(const ON_Brep &part)
{
    const floor_topology topology(part);
    const size_t corner_count = std::count(topology.types.begin(), topology.types.end(), SURFACE_CONE);
    if (corner_count < 3 || part.m_F.Count() != static_cast<int>(2 + 6 * corner_count))
	return nullptr;
    int floor = -1;
    int roof = -1;
    int corner_match = -1;
    for (int face = 0; face < part.m_F.Count(); ++face) {
	if (part.m_F[face].LoopCount() != 1 || !part.m_F[face].OuterLoop())
	    return nullptr;
	if (topology.types[face] == SURFACE_SPHERE && corner_match < 0)
	    corner_match = face;
	if (topology.types[face] != SURFACE_PLANE)
	    continue;
	if (topology.links[face].size() == corner_count && topology.mates(face, SURFACE_CYLINDER).size() == corner_count) {
	    if (floor >= 0)
		return nullptr;
	    floor = face;
	}
	if (topology.links[face].size() == 2 * corner_count && topology.mates(face, SURFACE_CONE).size() == corner_count) {
	    if (roof >= 0)
		return nullptr;
	    roof = face;
	}
    }
    ON_Sphere seed;
    ON_Plane floor_plane, roof_plane;
    if (corner_match < 0 || floor < 0 || roof < 0 || !part.m_F[corner_match].IsSphere(&seed, floor_recipe_tol) ||
	!part.m_F[floor].IsPlanar(&floor_plane, floor_recipe_tol) || !part.m_F[roof].IsPlanar(&roof_plane, floor_recipe_tol))
	return nullptr;
    const auto &center = seed.Center();
    const double roll = seed.Radius();
    const auto up = floor_plane.DistanceTo(center) > 0.0 ? floor_plane.Normal() : -floor_plane.Normal();
    const auto base = center - roll * up;
    const double height = (roof_plane.Origin() - center) * up;
    ON_Cone cone;
    if (!band_parallel(roof_plane.Normal(), up) || !NEAR_ZERO(floor_plane.DistanceTo(base), floor_recipe_tol) ||
	!part.m_F[topology.mates(roof, SURFACE_CONE).front()].IsCone(&cone, floor_recipe_tol) || !band_parallel(cone.Axis(), up))
	return nullptr;
    const double slope = std::tan(cone.AngleInRadians());
    if (!std::isfinite(slope) || slope <= ON_SQRT_EPSILON)
	return nullptr;
    const double seam = (cone.ApexPoint() - center) * up + roll / slope;
    const double rise = height - seam;
    const double roof_radius = roll + slope * rise;
    if (seam < roll || rise <= floor_recipe_tol)
	return nullptr;

    std::map<int, offset_floor_rail> rails;
    std::map<int, std::vector<int>> corner_rails;
    std::map<int, int> draft_faces;
    std::set<int> roof_mates;
    std::set<int> walls;
    for (int index : topology.links[floor]) {
	offset_floor_rail rail;
	const auto ends = topology.mates(index, SURFACE_SPHERE);
	if (ends.size() != 2 || !match_offset_floor_rail(topology, index, floor, center, up, roll, rail) ||
	    !walls.insert(rail.wall).second)
	    return nullptr;
	const auto drafts = topology.mates(rail.wall, SURFACE_PLANE);
	if (drafts.size() != 1 || !roof_mates.insert(drafts.front()).second)
	    return nullptr;
	draft_faces.emplace(index, drafts.front());
	for (int corner : ends)
	    corner_rails[corner].push_back(index);
	rails.emplace(index, std::move(rail));
    }
    if (corner_rails.size() != corner_count)
	return nullptr;
    const auto &normal = rails.begin()->second.side.Normal();
    const auto guards = bounded_recipe_guards(part, ON_Plane(center, normal, ON_CrossProduct(up, normal)));
    const ON_Plane upper(center + height * up, up);
    const ON_Plane seam_below(center + seam * up, up);
    const ON_Plane seam_above(center + seam * up, -up);
    std::vector<ON_Plane> core{ON_Plane(base, -up), upper};
    auto root = std::make_unique<csg_recipe_node>();
    std::map<int, std::vector<ON_3dPoint>> rail_sites;
    std::set<int> posts;

    for (const auto &[corner, neighbors] : corner_rails) {
	if (neighbors.size() != 2 || topology.links[corner].size() != 3)
	    return nullptr;
	ON_Sphere sphere;
	if (!part.m_F[corner].IsSphere(&sphere, floor_recipe_tol) || !NEAR_EQUAL(sphere.Radius(), roll, floor_recipe_tol) ||
	    !NEAR_ZERO((sphere.Center() - center) * up, floor_recipe_tol))
	    return nullptr;
	const auto &site = sphere.Center();
	const auto &links = topology.links[corner];
	const auto post = std::find_if(links.begin(), links.end(), [&](int face) { return rails.count(face) == 0; });
	if (post == links.end() || !posts.insert(*post).second)
	    return nullptr;
	const auto flares = topology.mates(*post, SURFACE_CONE);
	if (flares.size() != 1 || !roof_mates.insert(flares.front()).second)
	    return nullptr;
	const int flare = flares.front();
	const auto &first = rails.at(neighbors.front());
	const auto &last = rails.at(neighbors.back());
	ON_Cone taper;
	if (topology.links[flare] != std::set<int>{roof, *post, draft_faces.at(neighbors.front()), draft_faces.at(neighbors.back())} ||
	    !offset_floor_post(topology, *post, corner, flare, first, last, site, up, roll, seam, 1.0) ||
	    !part.m_F[flare].IsCone(&taper, floor_recipe_tol) || taper.Axis() * up <= 0.0 || !band_parallel(taper.Axis(), up) ||
	    !NEAR_EQUAL(std::tan(taper.AngleInRadians()), slope, ON_SQRT_EPSILON) ||
	    taper.ApexPoint().DistanceTo(site + (seam - roll / slope) * up) > floor_recipe_tol ||
	    !offset_rim(topology, flare, roof, site + height * up, up, roof_radius, first.side.Normal(), last.side.Normal()))
	    return nullptr;
	for (int rail_index : neighbors) {
	    if (!offset_rail_end(topology, rail_index, corner, rails.at(rail_index), site, up, roll))
		return nullptr;
	    rail_sites[rail_index].push_back(site);
	}
	floor_add(*root, floor_primitive(SPHERE, site, ON_3dVector::ZeroVector, roll));
	floor_add(*root, floor_primitive(CYLINDER, site, seam * up, roll));
	auto frustum = floor_primitive(CONE, site + seam * up, up, roll, roof_radius);
	frustum->params.height = rise;
	floor_add(*root, std::move(frustum));
    }
    if (roof_mates != topology.links[roof])
	return nullptr;
    const ON_Plane belt_start(center, -up);
    for (const auto &[index, rail] : rails) {
	const auto &sites = rail_sites.at(index);
	if (sites.size() != 2 || sites.front().DistanceTo(sites.back()) <= floor_recipe_tol)
	    return nullptr;
	const int draft = draft_faces.at(index);
	const auto &outward = rail.side.Normal();
	const auto touch = rail.side.Origin() + seam * up + roll * outward;
	const ON_Plane flare(touch, outward - slope * up);
	ON_Plane source;
	if (topology.links[draft].size() != 4 || !topology.links[draft].count(roof) ||
	    !part.m_F[draft].IsPlanar(&source, floor_recipe_tol) || !band_parallel(source.Normal(), flare.Normal()) ||
	    !NEAR_ZERO(source.DistanceTo(touch), floor_recipe_tol))
	    return nullptr;
	if (!offset_floor_rail_stock(*root, guards, rail, belt_start, seam_below, roll) ||
	    !floor_add(*root, offset_floor_strip(guards, rail, seam_above, upper, flare)))
	    return nullptr;
	core.push_back(rail.side);
    }
    for (const auto &[index, sites] : rail_sites) {
	for (const auto &site : sites) {
	    if (std::any_of(core.begin(), core.end(), [&](const ON_Plane &limit) {
		    return limit.DistanceTo(site) > floor_recipe_tol;
		}))
		return nullptr;
	}
    }
    if (!floor_add(*root, guards.bounded(std::move(core))))
	return nullptr;
    return root;
}
}

bool
brep_csg::try_offset_floor_cutter(struct bu_vls *msgs, struct subbrep_island_data &island)
{
    constexpr int rounded_cutter_face_count = 26;
    constexpr int drafted_cutter_face_count = 38;
    const bool drafted = island.island_faces_cnt == drafted_cutter_face_count;
    if ((!drafted && island.island_faces_cnt != rounded_cutter_face_count) || island.island_loops_cnt != island.island_faces_cnt)
	return false;
    std::unique_ptr<ON_Brep> part(subbrep_make_brep_from_loops(island.brep,
	island.island_loops, island.island_loops_cnt, island.fil, island.fil_cnt));
    if (!part || part->m_F.Count() != island.island_faces_cnt || !part->IsValid() || !part->IsSolid())
	return false;
    auto root = drafted ? drafted_floor_cutter_recipe(*part) : offset_floor_recipe(*part);
    if (!root)
	return false;
    replace_nested_nucleus(island, std::move(root), CSG_BOOL_SUBTRACT);
    if (msgs)
	bu_vls_printf(msgs, "Recognized %s floor cutter\n", drafted ? "drafted" : "offset");
    return true;
}
