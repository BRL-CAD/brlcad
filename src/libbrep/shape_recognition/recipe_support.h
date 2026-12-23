/*           R E C I P E _ S U P P O R T . H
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

#ifndef BREP_RECIPE_SUPPORT_H
#define BREP_RECIPE_SUPPORT_H

#include "recognition_private.h"

namespace brep_csg {

inline bool
partition_edge_arc(ON_Arc &arc, const ON_BrepEdge &edge)
{
    return edge.IsArc(nullptr, &arc, brep_support_tol / 10.0);
}

struct floor_topology {
    explicit floor_topology(const ON_Brep &source) : part(source), types(source.m_F.Count()), links(source.m_F.Count())
    {
	for (int index = 0; index < part.m_F.Count(); ++index)
	    types[index] = GetSurfaceType(part.m_F[index].SurfaceOf(), floor_recipe_tol);
	for (int index = 0; index < part.m_E.Count(); ++index) {
	    const auto &edge = part.m_E[index];
	    if (edge.TrimCount() != 2)
		continue;
	    const int first = edge.Trim(0)->Face()->m_face_index;
	    const int second = edge.Trim(1)->Face()->m_face_index;
	    if (first == second)
		continue;
	    links[first].insert(second);
	    links[second].insert(first);
	    edges[std::minmax(first, second)].push_back(index);
	}
    }

    std::vector<int> mates(int face, surface_t type) const
    {
	std::vector<int> result;
	for (int neighbor : links[face]) {
	    if (types[neighbor] == type)
		result.push_back(neighbor);
	}
	return result;
    }

    bool rim(ON_Arc &arc, int first, int second) const
    {
	const auto found = edges.find(std::minmax(first, second));
	return found != edges.end() && found->second.size() == 1 &&
	    partition_edge_arc(arc, part.m_E[found->second.front()]);
    }

    const ON_Brep &part;
    std::vector<surface_t> types;
    std::vector<std::set<int>> links;
    std::map<std::pair<int, int>, std::vector<int>> edges;
};

using floor_node = std::unique_ptr<csg_recipe_node>;

inline floor_node
floor_primitive(volume_t type, const ON_3dPoint &origin, const ON_3dVector &axis, double radius, double radius2 = 0.0)
{
    auto node = std::make_unique<csg_recipe_node>();
    node->params.csg_type = type;
    BN_VMOVE(node->params.origin, origin);
    BN_VMOVE(node->params.hv, axis);
    node->params.radius = radius;
    node->params.r2 = radius2;
    return node;
}

inline bool
floor_add(csg_recipe_node &parent, floor_node child, char operation = CSG_BOOL_UNION)
{
    if (!child)
	return false;
    child->params.bool_op = operation;
    parent.children.push_back(std::move(child));
    return true;
}

inline ON_Plane
floor_halfspace(const ON_3dPoint &origin, ON_3dVector normal, const ON_3dPoint &inside)
{
    if ((inside - origin) * normal > 0.0)
	normal = -normal;
    return ON_Plane(origin, normal);
}

inline bool
offset_face_footprint(std::vector<ON_Plane> &bounds, const std::vector<ON_Plane> &inset, size_t face)
{
    const auto &base = inset[face];
    const auto &normal = base.Normal();
    const auto &origin = base.Origin();
    bounds.emplace_back(origin, -normal);
    for (size_t index = 0; index < inset.size(); ++index) {
	if (index == face)
	    continue;
	const auto &other = inset[index];
	auto direction = other.Normal() - (other.Normal() * normal) * normal;
	const double length = direction.Length();
	if (length <= ON_SQRT_EPSILON) {
	    if (other.DistanceTo(origin) >= -floor_recipe_tol)
		return false;
	    continue;
	}
	direction /= length;
	bounds.emplace_back(origin - (other.DistanceTo(origin) / length) * direction, direction);
    }
    return true;
}

struct floor_guards {
    std::vector<ON_Plane> box;
    double span;

    floor_node cylinder(const ON_3dPoint &axis_point, const ON_3dVector &axis,
	double radius, const ON_3dPoint &center) const
    {
	const auto midpoint = axis_point + ((center - axis_point) * axis) * axis;
	return floor_primitive(CYLINDER, midpoint - span * axis, (2.0 * span) * axis, radius);
    }

    floor_node bounded(std::vector<ON_Plane> constraints) const
    {
	for (const auto &plane : box) {
	    if (std::none_of(constraints.begin(), constraints.end(), [&](const ON_Plane &limit) {
		    return plane.Normal().IsParallelTo(limit.Normal(), ON_SQRT_EPSILON) == 1 &&
			plane.DistanceTo(limit.Origin()) <= 0.0;
		}))
		constraints.push_back(plane);
	}
	const size_t count = constraints.size();
	const double roundoff = ON_ZERO_TOLERANCE * std::max(1.0, span);
	std::vector<std::vector<ON_3dPoint>> vertices(count);
	for (size_t first = 0; first < count; ++first) {
	    for (size_t second = first + 1; second < count; ++second) {
		const auto &normal = constraints[first].Normal();
		const auto &other = constraints[second].Normal();
		const auto cross = ON_CrossProduct(normal, other);
		for (size_t third = second + 1; third < count; ++third) {
		    const auto &last = constraints[third].Normal();
		    const double determinant = last * cross;
		    if (NEAR_ZERO(determinant, ON_SQRT_EPSILON))
			continue;
		    const ON_3dPoint &reference = constraints[first].Origin();
		    const ON_3dPoint point = reference + ((other * (constraints[second].Origin() - reference)) *
			ON_CrossProduct(last, normal) + (last * (constraints[third].Origin() - reference)) * cross) / determinant;
		    if (std::any_of(constraints.begin(), constraints.end(), [&](const ON_Plane &plane) {
			    return plane.DistanceTo(point) > roundoff;
			}))
			continue;
		    for (size_t index : {first, second, third}) {
			auto &points = vertices[index];
			if (std::none_of(points.begin(), points.end(), [&](const ON_3dPoint &prior) {
				return point.DistanceTo(prior) <= roundoff;
			    }))
			    points.push_back(point);
		    }
		}
	}
	}
	std::vector<ON_Plane> active;
	for (size_t index = 0; index < count; ++index) {
	    const auto &points = vertices[index];
	    if (points.size() > 2 && std::any_of(points.begin() + 2, points.end(), [&](const ON_3dPoint &point) {
		    return ON_CrossProduct(points[1] - points[0], point - points[0]).Length() > roundoff * span;
		}))
		active.push_back(constraints[index]);
	}
	if (active.size() < 4)
	    return nullptr;
	auto node = std::make_unique<csg_recipe_node>();
	node->params.csg_type = ARBN;
	node->planes = std::make_unique<plane_t[]>(active.size());
	node->params.planes = node->planes.get();
	node->params.plane_cnt = active.size();
	for (size_t index = 0; index < active.size(); ++index) {
	    const ON_Plane &plane = active[index];
	    BN_VMOVE(node->planes[index], plane.Normal());
	    node->planes[index][3] = -plane.DistanceTo(ON_3dPoint::Origin);
	}
	return node;
    }
};

inline bool
floor_cylinder_tangent(const ON_Cylinder &cylinder, const ON_Plane &plane)
{
    return cylinder.Axis().IsPerpendicularTo(plane.Normal(), ON_SQRT_EPSILON) &&
	NEAR_EQUAL(plane.DistanceTo(cylinder.Center()), -cylinder.circle.Radius(), floor_recipe_tol);
}

inline bool
outward_support_plane(ON_Plane &plane, const ON_BrepFace &face)
{
    if (!face.IsPlanar(&plane, floor_recipe_tol))
	return false;
    const auto normal = face.NormalAt(face.Domain(0).Mid(), face.Domain(1).Mid());
    if ((plane.Normal() * normal < 0.0) != face.m_bRev)
	plane.Flip();
    return true;
}

inline bool
floor_sphere_tangent(const ON_Sphere &sphere, const ON_Cylinder &cylinder)
{
    return NEAR_EQUAL(sphere.Radius(), cylinder.circle.Radius(), floor_recipe_tol) &&
	ON_CrossProduct(sphere.Center() - cylinder.Center(), cylinder.Axis()).Length() <= floor_recipe_tol;
}

inline floor_guards
bounded_recipe_guards(const ON_Brep &part, const ON_Plane &frame)
{
    floor_guards guards;
    guards.span = 2.0 * part.BoundingBox().Diagonal().Length();
    for (auto axis : {frame.xaxis, frame.yaxis, frame.zaxis}) {
	guards.box.emplace_back(frame.origin + guards.span * axis, axis);
	guards.box.emplace_back(frame.origin - guards.span * axis, -axis);
    }
    return guards;
}

inline floor_node
band_difference(floor_node stock, floor_node tool)
{
    auto result = std::make_unique<csg_recipe_node>();
    if (!floor_add(*result, std::move(stock)) || !floor_add(*result, std::move(tool), CSG_BOOL_SUBTRACT))
	return nullptr;
    return result;
}

void replace_nested_nucleus(struct subbrep_island_data &island, floor_node root, char operation);
bool band_recipe_contains(const csg_recipe_node &node, const ON_3dPoint &point);
floor_node drafted_mounts(ON_Plane &bottom, int &lower, const floor_topology &topology,
    const std::set<int> &shell_faces, const std::map<int, ON_Plane> &walls, const ON_Plane &top,
    double deviation, struct bu_vls *msgs);
struct subbrep_island_data *make_nested_partition_recipe(const ON_Brep &part, floor_node root, int &next_id);
struct subbrep_island_data *recognize_blend_band(const ON_Brep &part, int &next_id, struct bu_vls *msgs, double deviation);
bool try_oblique_roll(struct bu_vls *msgs, struct subbrep_island_data &island, double deviation);
bool try_rounded_shoulder(struct bu_vls *msgs, struct subbrep_island_data &island, int bool_flag);
bool try_offset_floor_cutter(struct bu_vls *msgs, struct subbrep_island_data &island);

}

#endif
