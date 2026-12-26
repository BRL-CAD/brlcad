/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#include "common.h"

#include <array>
#include <cmath>
#include <memory>

#include "bu/app.h"
#include "bu/log.h"
#include "brep.h"
#include "brep/intersect.h"


static int
check_failed_split(int direction)
{
    auto plane = std::make_unique<ON_PlaneSurface>(ON_Plane::World_xy);
    const double first = 1.0;
    const double last = std::nextafter(first, ON_DBL_MAX);
    // The surface is valid, but no representable parameter lies
    // strictly between these domain ends to split it in half.
    if (!plane->SetDomain(direction, first, last) || !plane->IsValid())
	return 1;
    Subsurface patch(plane.release());
    for (int attempt = 0; attempt < 2; ++attempt) {
	if (patch.Split() >= 0) {
	    bu_log("Failed direction %d split reported success on attempt %d\n", direction, attempt);
	    return 1;
	}
	for (const auto *child : patch.m_children) {
	    if (child) {
		bu_log("Failed direction %d split published a child\n", direction);
		return 1;
	    }
	}
	if (!patch.m_surf->IsValid() || patch.m_surf->Domain(direction) != ON_Interval(first, last))
	    return 1;
    }
    return 0;
}


static int
check_successful_split()
{
    auto plane = std::make_unique<ON_PlaneSurface>(ON_Plane::World_xy);
    const ON_Interval extent(-1.0, 1.0);
    if (!plane->SetExtents(0, extent, true) || !plane->SetExtents(1, extent, true))
	return 1;
    Subsurface patch(plane.release());
    if (patch.Split() != 0)
	return 1;
    std::array<Subsurface *, 4> children;
    double area = 0.0;
    for (size_t i = 0; i < children.size(); ++i) {
	const auto *child = patch.m_children[i];
	if (!child || !child->m_surf || !child->m_surf->IsValid() ||
	    child->m_surf->Domain(0) != child->m_u || child->m_surf->Domain(1) != child->m_v ||
	    !patch.m_u.Includes(child->m_u) || !patch.m_v.Includes(child->m_v))
	    return 1;
	const double u = child->m_u.Mid(), v = child->m_v.Mid();
	if (patch.m_surf->PointAt(u, v).DistanceTo(child->m_surf->PointAt(u, v)) > ON_ZERO_TOLERANCE)
	    return 1;
	area += child->m_u.Length() * child->m_v.Length();
	children[i] = patch.m_children[i];
    }
    if (!EQUAL(area, patch.m_u.Length() * patch.m_v.Length()) || patch.Split() != 0)
	return 1;
    for (size_t i = 0; i < children.size(); ++i)
	if (patch.m_children[i] != children[i])
	    return 1;
    return 0;
}


// Cache the parent box before splitting. Both the parabolic section
// and the straight extrusion must be restricted to the child's span.
static int
check_extrusion_bounds()
{
    ON_BezierCurve profile(3, false, 3);
    ON_NurbsCurve rail;
    auto wall = std::make_unique<ON_SumSurface>();
    const double width = 4.0, height = 6.0;
    if (!profile.SetCV(0, ON_3dPoint::Origin) ||
	!profile.SetCV(1, ON_3dPoint(0.5 * width, width, 0.0)) ||
	!profile.SetCV(2, ON_3dPoint(width, 0.0, 0.0)) ||
	profile.GetNurbForm(rail) != 1 || !wall->Create(rail, height * ON_3dVector::ZAxis))
	return 1;
    Subsurface patch(wall.release());
    if (patch.Split() != 0)
	return 1;
    for (auto *child : patch.m_children) {
	ON_3dPoint low, high;
	child->GetBBox(low, high);
	if (!EQUAL(high.x - low.x, 0.5 * width) || !EQUAL(high.z - low.z, 0.5 * height)) {
	    bu_log("Extrusion child retained a parent extent in the subdivision tree\n");
	    return 1;
	}
	for (double u : {child->m_u.Min(), child->m_u.Mid(), child->m_u.Max()})
	    for (double v : {child->m_v.Min(), child->m_v.Max()})
		if (!child->IsPointIn(patch.m_surf->PointAt(u, v), ON_ZERO_TOLERANCE))
		    return 1;
    }
    // Directional refinement wraps each half directly.
    ON_Surface *left = nullptr, *right = nullptr;
    const bool split = patch.m_surf->Split(1, patch.m_v.Mid(), left, right);
    Subsurface first(left), second(right);
    if (!split || !left || !right)
	return 1;
    const ON_3dPoint bottom = patch.m_surf->PointAt(patch.m_u.Mid(), patch.m_v.Min());
    const ON_3dPoint top = patch.m_surf->PointAt(patch.m_u.Mid(), patch.m_v.Max());
    return !first.IsPointIn(bottom) || first.IsPointIn(top) ||
	second.IsPointIn(bottom) || !second.IsPointIn(top);
}


int
main(int, char *argv[])
{
    bu_setprogname(argv[0]);
    return check_failed_split(0) + check_failed_split(1) + check_successful_split() + check_extrusion_bounds();
}
