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
#include <vector>

#include "bu/app.h"
#include "bu/log.h"

#include "vmath.h"
#include "bn/tol.h"
#include "brep.h"
#include "brep/boolean.h"
#include "brep/intersect.h"
#include "affine_surface.h"
#include "boolean_caps.h"


// A planar union can need parameters far beyond a narrow input patch.
// The analytic frame must determine those parameters independently of
// the rounded positions of the patch's nearly coincident corners.
static int
check_plane_frame_mapping()
{
    const double width = 0.00002;
    const double height = 713.24363223557566;
    const double extension = 320.0;
    for (const auto &shift : {ON_3dVector::ZeroVector, ON_3dVector(-14000.0, -800.0, -300.0)}) {
	const ON_Plane frame(ON_3dPoint(14162.01953125, 838.99904157442666, 349.99999997385527) + shift,
	    ON_3dVector::YAxis, ON_3dVector::ZAxis);
	for (bool reparameterize : {false, true}) {
	    for (bool transpose : {false, true}) {
		for (bool reverse : {false, true}) {
		    ON_PlaneSurface surface(frame);
		    if (!surface.SetExtents(0, ON_Interval(0.0, width), true) ||
			!surface.SetExtents(1, ON_Interval(0.0, height), true) ||
			(reparameterize && (!surface.SetDomain(0, -7.0, 3.0) ||
			    !surface.SetDomain(1, 100.0, 1100.0))) ||
			(transpose && !surface.Transpose()) || (reverse && !surface.Reverse(0)))
			return 1;
		    AffinePlanarSurface mapping;
		    if (!affine_planar_surface_mapping(&surface, mapping))
			return 1;
		    for (double u : {0.5 * width, -extension, extension}) {
			const ON_3dPoint expected = frame.PointAt(u, 0.5 * height);
			ON_2dPoint parameter;
			// Projection of an explicit frame should retain coordinate
			// accuracy even when its finite rectangle is very narrow.
			const double roundoff = 256.0 * ON_EPSILON * std::max(1.0, expected.MaximumCoordinate());
			if (!mapping.ParametersAt(expected, parameter) ||
			    mapping.PointAt(parameter).DistanceTo(expected) > roundoff ||
			    surface.PointAt(parameter.x, parameter.y).DistanceTo(expected) > roundoff) {
			    bu_log("A narrow plane chart lost its frame during parameter projection\n");
			    return 1;
			}
		    }
		}
	    }
	}
    }
    return 0;
}


// A sub-nanometer corner residual must not send two planar patches
// through marching that loses most of their continuous line section.
static int
check_planar_section_coverage()
{
    const ON_3dPoint controls[2][2][2] = {
	{{ON_3dPoint(15130.203045140222, 738.15747025848964, 350.0),
	  ON_3dPoint(14176.532282824606, 917.27159392861427, 349.99999999999977)},
	 {ON_3dPoint(15115.690250937176, 660.88591161568002, 350.0),
	  ON_3dPoint(14162.019488622525, 840.00003528584602, 349.99999999999955)}},
	{{ON_3dPoint(15128.33984375, 738.50781250000011, 29.999999999999943),
	  ON_3dPoint(15128.33984375, 415.29550047256623, 29.999999999999943)},
	 {ON_3dPoint(15128.33984375, 738.50781250000011, 350.01995305164405),
	  ON_3dPoint(15128.33984375, 415.29550047256623, 350.01995305164405)}}
    };
    const ON_Interval domains[2][2] = {
	{ON_Interval(-6.1507962085861206e-05, 78.622549556981213),
	 ON_Interval(233.99768693013476, 1204.3428792167595)},
	{ON_Interval(-320.00000000000006, 0.019953051644080233),
	 ON_Interval(-320.00000000000011, 3.212312027433788)}
    };
    const double tolerance = 1.0e-6;
    for (const auto &shift : {ON_3dVector::ZeroVector, ON_3dVector(-14000.0, -700.0, -300.0)}) {
	for (bool reversed : {false, true}) {
	    ON_NurbsSurface surfaces[2];
	    for (int s : {0, 1}) {
		if (!surfaces[s].Create(3, false, 2, 2, 2, 2))
		    return 1;
		for (int dir : {0, 1})
		    if (!surfaces[s].MakeClampedUniformKnotVector(dir, 1.0) ||
			!surfaces[s].SetDomain(dir, domains[s][dir].Min(), domains[s][dir].Max()))
			return 1;
		for (int u : {0, 1})
		    for (int v : {0, 1})
			if (!surfaces[s].SetCV(u, v, controls[s][u][v] + shift))
			    return 1;
	    }
	    if (reversed && (!surfaces[0].Transpose() || !surfaces[1].Reverse(0)))
		return 1;
	    for (bool swapped : {false, true}) {
		const ON_Surface *a = &surfaces[swapped], *b = &surfaces[!swapped];
		ON_ClassArray<ON_SSX_EVENT> events;
		if (ON_Intersect(a, b, events, tolerance, tolerance, tolerance) != 1 ||
		    events.Count() != 1 || !events[0].m_curve3d ||
		    !events[0].m_curveA || !events[0].m_curveB) {
		    bu_log("A continuous planar section was lost or fragmented\n");
		    return 1;
		}
		const auto &event = events[0];
		const ON_Curve &model = *event.m_curve3d;
		const ON_3dPoint inside = ON_3dPoint(15128.33984375, 733.0, 350.0) + shift;
		if (!model.IsLinear(tolerance) ||
		    ON_Line(model.PointAtStart(), model.PointAtEnd()).MinimumDistanceTo(inside) > tolerance)
		    return 1;
		for (double fraction : {0.0, 0.25, 0.5, 0.75, 1.0}) {
		    const auto point = model.PointAt(model.Domain().ParameterAt(fraction));
		    const auto uv_a = event.m_curveA->PointAt(event.m_curveA->Domain().ParameterAt(fraction));
		    const auto uv_b = event.m_curveB->PointAt(event.m_curveB->Domain().ParameterAt(fraction));
		    if (point.DistanceTo(a->PointAt(uv_a.x, uv_a.y)) > tolerance ||
			point.DistanceTo(b->PointAt(uv_b.x, uv_b.y)) > tolerance)
			return 1;
		}
		for (int side : {0, 1}) {
		    const ON_Curve &uv = *(side ? event.m_curveB : event.m_curveA);
		    const ON_3dPoint from = uv.PointAt(uv.Domain().ParameterAt(0.25));
		    const ON_3dPoint to = uv.PointAt(uv.Domain().ParameterAt(0.75));
		    const int axis = fabs(to.x - from.x) > fabs(to.y - from.y) ? 0 : 1;
		    ON_Interval restriction(from[axis], to[axis]);
		    restriction.MakeIncreasing();
		    const ON_Interval *limits[2][2] = {{nullptr, nullptr}, {nullptr, nullptr}};
		    limits[side][axis] = &restriction;
		    ON_ClassArray<ON_SSX_EVENT> clipped;
		    if (ON_Intersect(a, b, clipped, tolerance, tolerance, tolerance,
			limits[0][0], limits[0][1], limits[1][0], limits[1][1]) != 1 ||
			clipped.Count() != 1 || !clipped[0].m_curve3d) {
			bu_log("A restricted planar section was lost\n");
			return 1;
		    }
		    const ON_3dPoint start = model.PointAt(model.Domain().ParameterAt(0.25));
		    const ON_3dPoint end = model.PointAt(model.Domain().ParameterAt(0.75));
		    const ON_3dPoint clipped_start = clipped[0].m_curve3d->PointAtStart();
		    const ON_3dPoint clipped_end = clipped[0].m_curve3d->PointAtEnd();
		    const double direct = std::max(start.DistanceTo(clipped_start), end.DistanceTo(clipped_end));
		    const double reverse = std::max(start.DistanceTo(clipped_end), end.DistanceTo(clipped_start));
		    if (std::min(direct, reverse) > tolerance) {
			bu_log("A planar section exceeded its requested surface domain\n");
			return 1;
		    }
		}
	    }
	}
    }
    return 0;
}


static ON_Brep *
make_sphere(const ON_3dPoint &center, double radius)
{
    return ON_BrepSphere(ON_Sphere(center, radius));
}


static bool
has_measured_tolerances(const ON_Brep &brep)
{
    const auto measured = [](double tolerance) {
	return tolerance >= 0.0 && std::isfinite(tolerance) &&
	    !EQUAL(tolerance, MAX_FASTF);
    };
    for (int vertex_index = 0; vertex_index < brep.m_V.Count(); ++vertex_index) {
	if (!measured(brep.m_V[vertex_index].m_tolerance)) {
	    return false;
	}
    }

    for (int edge_index = 0; edge_index < brep.m_E.Count(); ++edge_index) {
	if (!measured(brep.m_E[edge_index].m_tolerance)) {
	    return false;
	}
    }

    for (int trim_index = 0; trim_index < brep.m_T.Count(); ++trim_index) {
	const ON_BrepTrim &trim = brep.m_T[trim_index];
	if (!measured(trim.m_tolerance[0]) || !measured(trim.m_tolerance[1])) {
	    return false;
	}
    }

    return true;
}


static int
check_boolean(
    const ON_Brep *first,
    const ON_Brep *second,
    op_type operation,
    const char *description)
{
    ON_Brep result;
    if (ON_Boolean(&result, first, second, operation) != BREP_BOOLEAN_SUCCESS) {
	bu_log("%s: Boolean evaluation failed\n", description);
	return 1;
    }

    if (!result.IsValid() || !result.IsSolid() ||
	!result.IsValidTolerancesAndFlags() || !has_measured_tolerances(result))
    {
	bu_log("%s: result does not have measured valid tolerances\n", description);
	return 1;
    }

    return 0;
}


// Cutting out the positive quadrant leaves a concave edge on the
// Z axis. Only one quarter of a centered ball is exposed.
static int
check_edge_sphere()
{
    const auto box = [](ON_Brep &out, double low, double high, double height) {
	const ON_3dPoint corners[] = {
	    ON_3dPoint(low, low, -height), ON_3dPoint(high, low, -height),
	    ON_3dPoint(high, high, -height), ON_3dPoint(low, high, -height),
	    ON_3dPoint(low, low, height), ON_3dPoint(high, low, height),
	    ON_3dPoint(high, high, height), ON_3dPoint(low, high, height)
	};
	return ON_BrepBox(corners, &out);
    };
    ON_Brep stock, cut, corner, ball;
    const double radius = 1.0;
    if (!box(stock, -3.0, 3.0, 3.0) || !box(cut, 0.0, 4.0, 4.0) ||
	ON_Boolean(&corner, &stock, &cut, BOOLEAN_DIFF) != BREP_BOOLEAN_SUCCESS ||
	!ON_BrepSphere(ON_Sphere(ON_3dPoint::Origin, radius), &ball))
	return 1;

    for (bool reverse : {false, true}) {
	ON_Brep result;
	if (ON_Boolean(&result, reverse ? &ball : &corner, reverse ? &corner : &ball,
		BOOLEAN_UNION) != BREP_BOOLEAN_SUCCESS ||
	    !result.IsValid() || !result.IsSolid() || !has_measured_tolerances(result) ||
	    result.m_F.Count() != corner.m_F.Count() + 1) {
	    bu_log("Failed to attach a sphere at a concave edge\n");
	    return 1;
	}
    }

    // Moving the center onto the edge and reducing the radius each
    // cost at least the offset. A third surface inside the ball also
    // rules out an isolated two-plane construction.
    const double offset = BN_TOL_DIST / 10.0;
    ON_Brep result, obstacle;
    double moved;
    if (!ball.Translate(ON_3dVector(offset, 0, 0)) ||
	brep_boolean_inscribe_edge_sphere(result, corner, ball, offset, moved) ||
	!brep_boolean_inscribe_edge_sphere(result, ball, corner, BN_TOL_DIST, moved) ||
	!(moved >= 2.0 * offset && moved <= BN_TOL_DIST) ||
	!result.IsValid() || !result.IsSolid() ||
	!ON_BrepSphere(ON_Sphere(ON_3dPoint(0.5, 0.5, 0.0), 0.1), &obstacle))
	return 1;
    corner.Append(obstacle);
    if (brep_boolean_inscribe_edge_sphere(result, corner, ball, BN_TOL_DIST, moved)) {
	bu_log("Corner sphere ignored an interior obstruction\n");
	return 1;
    }
    return 0;
}


// Hollowing a clipped torus leaves the outer rim of the cut intact.
// Both endpoints of a chord can lie on the rim while its interior
// misses the surface, so check the middle of each span as well.
static int
check_retained_rim()
{
    const double major = 30.0;
    const ON_Torus outer(ON_xy_plane, major, 10.0);
    const ON_Torus inner(ON_xy_plane, major, 7.5);
    const double cut = 25.0;
    const double extent = 50.0;
    const ON_3dPoint corners[8] = {
	ON_3dPoint(cut, -extent, -extent), ON_3dPoint(extent, -extent, -extent),
	ON_3dPoint(extent, extent, -extent), ON_3dPoint(cut, extent, -extent),
	ON_3dPoint(cut, -extent, extent), ON_3dPoint(extent, -extent, extent),
	ON_3dPoint(extent, extent, extent), ON_3dPoint(cut, extent, extent)
    };
    ON_Brep tube, bore, box, clipped, result;
    if (!ON_BrepBox(corners, &box) ||
	!ON_BrepTorus(outer, &tube) || !ON_BrepTorus(inner, &bore) ||
	ON_Boolean(&clipped, &tube, &box, BOOLEAN_INTERSECT) != BREP_BOOLEAN_SUCCESS ||
	ON_Boolean(&result, &clipped, &bore, BOOLEAN_DIFF) != BREP_BOOLEAN_SUCCESS ||
	!result.IsValid() || !result.IsSolid() || !has_measured_tolerances(result))
    {
	bu_log("Could not construct the hollow torus section\n");
	return 1;
    }

    bool found_outer = false;
    bool found_inner = false;
    for (int i = 0; i < result.m_E.Count(); ++i) {
	const ON_BrepEdge &edge = result.m_E[i];
	std::vector<double> knots(edge.SpanCount() + 1);
	if (knots.size() < 2 || !edge.GetSpanVector(knots.data())) {
	    bu_log("Could not read spans of edge %d\n", i);
	    return 1;
	}
	for (size_t j = 1; j < knots.size(); ++j) {
	    const ON_3dPoint p = edge.PointAt(0.5 * (knots[j - 1] + knots[j]));
	    if (p.DistanceTo(outer.ClosestPointTo(p)) <= BN_TOL_DIST) {
		found_outer = true;
	    } else if (p.DistanceTo(inner.ClosestPointTo(p)) <= BN_TOL_DIST) {
		found_inner = true;
	    } else {
		bu_log("Edge %d span %zu leaves both torus surfaces\n", i, j);
		return 1;
	    }
	}
    }
    if (!found_outer || !found_inner) {
	bu_log("Expected edges on both sides of the hollow torus\n");
	return 1;
    }
    return 0;
}


int
main(int, char *argv[])
{
    bu_setprogname(argv[0]);

    ON_Brep *first = make_sphere(ON_3dPoint::Origin, 10.0);
    ON_Brep *disjoint = make_sphere(ON_3dPoint(30.0, 30.0, 30.0), 10.0);
    if (first == NULL || disjoint == NULL) {
	delete first;
	delete disjoint;
	return 1;
    }

    int failures = check_plane_frame_mapping();
    failures += check_planar_section_coverage();
    failures += check_retained_rim();
    failures += check_edge_sphere();
    failures += check_boolean(first, disjoint, BOOLEAN_UNION,
	"disjoint union");
    failures += check_boolean(first, disjoint, BOOLEAN_DIFF,
	"disjoint difference");
    failures += check_boolean(first, disjoint, BOOLEAN_XOR,
	"disjoint exclusive-or");

    delete first;
    delete disjoint;
    return failures;
}
