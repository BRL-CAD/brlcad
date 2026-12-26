/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#include "common.h"

#include "bu/app.h"
#include "bu/log.h"

#include "brep.h"
#include "brep/boolean.h"
#include "brep/intersect.h"


static const double CYLINDER_RADIUS = 6.0;
static const double CYLINDER_HEIGHT = 12.0;
static const double CYLINDER_OVERLAP_OFFSET = 3.0;


static int
check_periodic_overlap_failure()
{
    const ON_Cylinder first_cylinder(
	ON_Circle(ON_3dPoint(0.0, 0.0, -CYLINDER_HEIGHT * 0.5),
		  CYLINDER_RADIUS),
	CYLINDER_HEIGHT);
    const ON_Cylinder second_cylinder(
	ON_Circle(ON_3dPoint(0.0, 0.0,
		CYLINDER_OVERLAP_OFFSET - CYLINDER_HEIGHT * 0.5),
		  CYLINDER_RADIUS),
	CYLINDER_HEIGHT);
    ON_Brep *first = ON_BrepCylinder(first_cylinder, true, true);
    ON_Brep *second = ON_BrepCylinder(second_cylinder, true, true);
    if (first == NULL || second == NULL || !first->IsValid() ||
	!second->IsValid() || !first->IsSolid() || !second->IsSolid()) {
	delete first;
	delete second;
	return 1;
    }

    /* Exercise Boolean-level propagation with a deliberately tiny scoped
     * budget.  The default SSI budget is an implementation safeguard, not a
     * promise that this geometry must remain expensive forever: analytic
     * overlap handling can legitimately make it complete. */
    const brlcad::IntersectionWorkBudgetHandle budget =
	brlcad::CreateIntersectionWorkBudget(1);
    if (!budget) {
	delete first;
	delete second;
	return 1;
    }
    brlcad::SetIntersectionWorkBudget(budget);

    ON_Brep result;
    struct brep_boolean_failure_info failure =
	BREP_BOOLEAN_FAILURE_INFO_INIT;
    const int status = ON_Boolean(&result, first, second, BOOLEAN_INTERSECT,
	&failure);
    const bool exhausted = brlcad::IntersectionWorkBudgetExceeded();
    brlcad::ClearIntersectionWorkBudget();
    delete first;
    delete second;

    if (status == BREP_BOOLEAN_BUDGET_EXCEEDED &&
	result.m_F.Count() == 0 && exhausted &&
	!brlcad::CurrentIntersectionWorkBudget() &&
	failure.stage == BREP_BOOLEAN_FAILURE_STAGE_SURFACE_INTERSECTION &&
	failure.reason == BREP_BOOLEAN_FAILURE_REASON_WORK_BUDGET &&
	failure.face_index >= 0 && failure.peer_face_index >= 0 &&
	failure.intersection_candidates > 0)
    {
	return 0;
    }

    bu_log("scoped-budget Boolean did not fail safely: status=%d faces=%d "
	"exhausted=%d cleared=%d stage=%s reason=%s faces=%d/%d "
	"candidates=%zu\n", status, result.m_F.Count(), exhausted,
	brlcad::CurrentIntersectionWorkBudget() ? 0 : 1,
	ON_BooleanFailureStageDescription(failure.stage),
	ON_BooleanFailureReasonDescription(failure.reason), failure.face_index,
	failure.peer_face_index, failure.intersection_candidates);
    return 1;
}


static int
check_gap_before_intersection(const ON_Brep &first, const ON_Brep &second)
{
    const auto budget = brlcad::CreateIntersectionWorkBudget(1);
    if (!budget)
	return 1;
    brlcad::SetIntersectionWorkBudget(budget);
    ON_Brep result;
    const int status = ON_Boolean(&result, &first, &second, BOOLEAN_INTERSECT);
    const bool exhausted = brlcad::IntersectionWorkBudgetExceeded();
    brlcad::ClearIntersectionWorkBudget();
    if (status != BREP_BOOLEAN_EMPTY || result.m_F.Count() || exhausted) {
	bu_log("Gap was not resolved before surface intersection, status %d\n", status);
	return 1;
    }
    return 0;
}


// No planar face supplies the diagonal separating direction. The
// distance between the centers exceeds two radii even though the
// coordinate ranges overlap in all three directions.
static int
check_curved_gap()
{
    const double radius = 10.0;
    const double offset = 1.6 * radius;
    // Stretch the poles to bypass the analytic sphere pair shortcut.
    ON_Xform stretch = ON_Xform::IdentityTransformation;
    stretch[2][2] = 2.0;
    ON_Brep first;
    ON_NurbsSurface *surface = new ON_NurbsSurface;
    if (!ON_Sphere(ON_3dPoint::Origin, radius).GetNurbForm(*surface) ||
	!surface->Transform(stretch) || !first.Create(surface)) {
	delete surface;
	return 1;
    }
    // Place the seams along the diagonal facing one another.
    if (!first.Rotate(ON_PI / 4.0, ON_3dVector::ZAxis, ON_3dPoint::Origin))
	return 1;
    ON_Brep second(first);
    if (!first.IsSolid() || !second.Rotate(ON_PI, ON_3dVector::ZAxis, ON_3dPoint::Origin) ||
	!second.Translate(ON_3dVector(offset, offset, 0.0)) ||
	first.BoundingBox().IsDisjoint(second.BoundingBox()))
	return 1;
    return check_gap_before_intersection(first, second);
}


// Both sphere vertices are on the far side of the cutting plane. A
// vertex-only separation test would lose the entire spherical cap.
// After clipping, the opposite caps have overlapping supporting surfaces
// and bounding boxes, but their trims leave a genuine gap.
static int
check_trimmed_gap()
{
    const double radius = 10.0;
    const double cut = 1.0;
    const double extent = 2.0 * radius;
    const ON_3dPoint corners[8] = {
	ON_3dPoint(cut, -extent, -extent), ON_3dPoint(extent, -extent, -extent),
	ON_3dPoint(extent, extent, -extent), ON_3dPoint(cut, extent, -extent),
	ON_3dPoint(cut, -extent, extent), ON_3dPoint(extent, -extent, extent),
	ON_3dPoint(extent, extent, extent), ON_3dPoint(cut, extent, extent)
    };
    ON_Brep sphere, box, cap;
    if (!ON_BrepSphere(ON_Sphere(ON_3dPoint::Origin, radius), &sphere) ||
	!ON_BrepBox(corners, &box) ||
	ON_Boolean(&cap, &sphere, &box, BOOLEAN_INTERSECT) != BREP_BOOLEAN_SUCCESS ||
	!cap.IsValid() || !cap.IsSolid() ||
	!ON_BrepPointInside(ON_3dPoint(0.5 * radius, 0.0, 0.0), &cap)) {
	bu_log("Lost the curved overlap beyond the sphere vertices\n");
	return 1;
    }

    // Tilt the cut relative to the sphere's parameter lines so neither
    // supporting rectangle ends at the rim.
    const double tilt = ON_PI / 6.0;
    ON_Brep first;
    if (!box.Rotate(tilt, ON_3dVector::YAxis, ON_3dPoint::Origin) ||
	ON_Boolean(&first, &sphere, &box, BOOLEAN_INTERSECT) != BREP_BOOLEAN_SUCCESS ||
	!first.IsValid() || !first.IsSolid()) {
	bu_log("Could not clip a sphere on an oblique plane\n");
	return 1;
    }
    ON_Brep second(first);
    if (!second.Rotate(ON_PI, ON_3dVector::YAxis, ON_3dPoint::Origin) ||
	first.BoundingBox().IsDisjoint(second.BoundingBox())) {
	bu_log("Expected opposite caps with overlapping bounds\n");
	return 1;
    }

    return check_gap_before_intersection(first, second);
}


int
main(int, char *argv[])
{
    bu_setprogname(argv[0]);
    return check_periodic_overlap_failure() || check_trimmed_gap() || check_curved_gap();
}
