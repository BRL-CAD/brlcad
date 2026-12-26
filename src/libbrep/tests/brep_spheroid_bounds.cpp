/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#include "common.h"

#include <cmath>
#include <vector>

#include "bu/app.h"
#include "bu/log.h"
#include "../brep_defines.h"
#include "../spheroid_bounds.h"


static bool
meridian(ON_NurbsCurve &curve, const BrepSpheroid &shape)
{
    if (!curve.Create(3, true, 3, 5))
	return false;
    const double knots[] = {0.0, 0.0, 1.0, 1.0, 2.0, 2.0};
    for (int i = 0; i < curve.KnotCount(); ++i)
	if (!curve.SetKnot(i, knots[i]))
	    return false;
    const ON_3dVector radial = ON_Plane(shape.center, shape.axis_direction).xaxis * shape.radial_radius;
    const ON_3dVector axial = shape.axis_direction * shape.axial_radius;
    const ON_3dPoint points[] = {shape.center - axial, shape.center + radial - axial,
	shape.center + radial, shape.center + radial + axial, shape.center + axial};
    for (int i = 0; i < curve.CVCount(); ++i) {
	const double weight = i % 2 ? std::sqrt(0.5) : 1.0;
	if (!curve.SetCV(i, ON_4dPoint(weight * points[i].x, weight * points[i].y,
		weight * points[i].z, weight)))
	    return false;
    }
    return curve.IsValid();
}


static int
check_external_poles()
{
    const BrepSpheroid lower = {ON_3dPoint::Origin, ON_3dVector::ZAxis, 6.0, 10.0, 0.0};
    BrepSpheroid upper = {ON_3dPoint(0.0, 0.0, 15.0), -ON_3dVector::ZAxis, 3.0, 5.0, 0.0};
    ON_NurbsCurve first, second;
    if (!meridian(first, lower) || !meridian(second, upper) ||
	!boolean_spheroid_pole_contact(lower, first, upper, second) ||
	!boolean_spheroid_pole_contact(upper, second, lower, first))
	return 1;

    // A control just beyond the tangent plane can introduce a second
    // intersection even when the two pole positions agree.
    const double shift = INTERSECTION_TOL / 100.0;
    ON_4dPoint control;
    if (!second.GetCV(3, control))
	return 1;
    control.z -= shift * control.w;
    if (!second.SetCV(3, control) ||
	boolean_spheroid_pole_contact(lower, first, upper, second))
	return 1;
    for (double height : {15.0 - shift, 15.0 + shift, 5.0}) {
	upper.center.z = height;
	if (!meridian(second, upper) || boolean_spheroid_pole_contact(lower, first, upper, second)) {
	    bu_log("Incorrect spheroid pole contact at height %g\n", height);
	    return 1;
	}
    }
    return 0;
}


static int
check_bands(double offset)
{
    // The gap is smaller than the ordinary intersection tolerance.
    const double gap = INTERSECTION_TOL / 10.0;
    const BrepSpheroid outer = {ON_3dPoint(offset, 2.0 * offset, -offset),
	ON_3dVector::ZAxis, 6.0, 10.0, 0.0};
    BrepSpheroid inner = outer;
    inner.radial_radius -= gap;
    inner.axial_radius -= gap;
    ON_NurbsCurve profile;
    BooleanSpheroidBand boundary(outer);
    if (!meridian(profile, outer) || !boundary.Bound(profile))
	return 1;

    struct Case {
	const char *description;
	BrepSpheroid shape;
	bool contained;
    };
    std::vector<Case> cases;
    cases.push_back({"concentric", inner, true});
    BrepSpheroid changed = inner;
    changed.center.x += 0.25 * gap;
    cases.push_back({"small center offset", changed, true});
    changed = inner;
    changed.center.x += 2.0 * gap;
    cases.push_back({"crossing center offset", changed, false});
    changed = inner;
    changed.center.z += gap;
    cases.push_back({"pole contact", changed, false});
    changed = inner;
    changed.axis_direction.Reverse();
    cases.push_back({"reversed axis", changed, true});
    changed = inner;
    changed.axis_direction = ON_3dVector(1.0e-7, 0.0, 1.0);
    changed.axis_direction.Unitize();
    cases.push_back({"small axis tilt", changed, true});
    changed = inner;
    changed.axial_radius = changed.radial_radius;
    changed.axis_direction = ON_3dVector::XAxis;
    cases.push_back({"rotated spherical interior", changed, true});
    changed = inner;
    changed.axis_direction = ON_3dVector(0.01, 0.0, 1.0);
    changed.axis_direction.Unitize();
    cases.push_back({"crossing axis tilt", changed, false});
    changed = inner;
    changed.axial_radius = outer.axial_radius;
    cases.push_back({"shared pole", changed, false});
    changed.axial_radius += gap;
    cases.push_back({"crossing profiles", changed, false});
    for (const auto &test : cases) {
	BooleanSpheroidBand candidate(test.shape);
	if (!meridian(profile, test.shape) || !candidate.Bound(profile) ||
	    boundary.Contains(candidate) != test.contained || candidate.Contains(boundary))
	{
	    bu_log("Incorrect spheroid band containment for %s at offset %g\n", test.description, offset);
	    return 1;
	}
    }

    // Preserve all poles and equator endpoints while bowing one arc
    // outside the outer spheroid. Endpoint agreement cannot certify it.
    if (!meridian(profile, inner))
	return 1;
    ON_3dPoint control;
    if (!profile.GetCV(1, control) || !profile.SetCV(1,
	    ON_4dPoint(control.x, control.y, control.z, 1.0)))
	return 1;
    const ON_3dVector witness = profile.PointAt(0.5) - outer.center;
    const double squared_radius = (witness.x * witness.x + witness.y * witness.y) /
	(outer.radial_radius * outer.radial_radius) +
	witness.z * witness.z / (outer.axial_radius * outer.axial_radius);
    BooleanSpheroidBand bowed(inner);
    if (!(squared_radius > 1.0) || !bowed.Bound(profile) || boundary.Contains(bowed)) {
	bu_log("Spheroid band missed an outward meridian bow\n");
	return 1;
    }
    if (!profile.SetCV(1, ON_4dPoint(control.x, control.y, control.z, -1.0)) ||
	bowed.Bound(profile) || boundary.Contains(bowed))
    {
	bu_log("Spheroid band accepted a nonpositive weight\n");
	return 1;
    }
    return 0;
}


int
main(int, char *argv[])
{
    bu_setprogname(argv[0]);
    return check_external_poles() + check_bands(0.0) + check_bands(10000.0);
}
