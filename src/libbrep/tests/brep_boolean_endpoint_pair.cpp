/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#include "common.h"

#include <memory>

#include "bu/app.h"
#include "bu/log.h"

#include "brep.h"

#include "../boolean_endpoint_pair.h"


static const double ENDPOINT_TOLERANCE = 1.0e-6;
static const double PARAMETER_TOLERANCE = 1.0e-9;


static void
free_boundary(ON_SimpleArray<ON_Curve *> &boundary)
{
    for (int curve_index = 0; curve_index < boundary.Count();
	 ++curve_index)
    {
	delete boundary[curve_index];
    }
    boundary.Empty();
}


static bool
append_line(
    ON_SimpleArray<ON_Curve *> &boundary,
    const ON_3dPoint &start,
    const ON_3dPoint &end)
{
    ON_LineCurve *curve = new ON_LineCurve(start, end);
    if (curve == NULL) {
	return false;
    }
    boundary.Append(curve);
    return true;
}


static bool
make_square_boundary(ON_SimpleArray<ON_Curve *> &boundary)
{
    const ON_3dPoint lower_left(0.0, 0.0, 0.0);
    const ON_3dPoint lower_right(4.0, 0.0, 0.0);
    const ON_3dPoint upper_right(4.0, 4.0, 0.0);
    const ON_3dPoint upper_left(0.0, 4.0, 0.0);

    return append_line(boundary, lower_left, lower_right) &&
	append_line(boundary, lower_right, upper_right) &&
	append_line(boundary, upper_right, upper_left) &&
	append_line(boundary, upper_left, lower_left);
}


// A shallow quadratic strip fits a plane. Half a UV zero along
// its long direction still gives a resolvable miss in the model.
static int
check_strip_crossing()
{
    ON_NurbsSurface strip(3, false, 3, 2, 3, 2);
    const double width = INTERSECTION_TOL;
    const double length = 1024.0;
    const double bow = 0.25 * ON_ZERO_TOLERANCE;
    if (!strip.MakeClampedUniformKnotVector(0, 4.0) ||
	!strip.MakeClampedUniformKnotVector(1, 4.0))
	return 1;
    for (int j = 0; j < strip.CVCount(1); ++j) {
	const double y = j * length;
	if (!strip.SetCV(0, j, ON_3dPoint(0.0, y, 0.0)) ||
	    !strip.SetCV(1, j, ON_3dPoint(0.5 * width, y, bow)) ||
	    !strip.SetCV(2, j, ON_3dPoint(width, y, 0.0)))
	    return 1;
    }
    ON_NurbsCurve cut(2, false, 3, 3);
    if (!strip.IsPlanar() || !cut.MakeClampedUniformKnotVector(1.0) ||
	!cut.SetCV(0, ON_3dPoint(1.0, 0.0, 0.0)) ||
	!cut.SetCV(1, ON_3dPoint(1.0, 2.0, 0.0)) ||
	!cut.SetCV(2, ON_3dPoint(2.0, 4.0, 0.0)))
	return 1;

    ON_SimpleArray<ON_Curve *> rim;
    BooleanBoundaryEndpointHit hits[2];
    const bool valid = make_square_boundary(rim) &&
	boolean_crosses_rim(cut, rim, strip, ON_ZERO_TOLERANCE) &&
	cut.Reverse() && boolean_crosses_rim(cut, rim, strip, ON_ZERO_TOLERANCE) &&
	cut.SetEndPoint(ON_3dPoint(1.0, 0.5 * ON_ZERO_TOLERANCE, 0.0)) &&
	boolean_find_certified_open_curve_endpoint_pair(&cut, rim, ON_ZERO_TOLERANCE, hits) &&
	!boolean_crosses_rim(cut, rim, strip, ON_ZERO_TOLERANCE);
    free_boundary(rim);
    if (!valid)
	bu_log("Incorrect rim crossing on a narrow quadratic strip\n");
    return valid ? 0 : 1;
}


// A short chord cuts off a corner next to a longer crossing. The two
// ends on the bottom edge are closer than the linking tolerance.
static int
check_rim_chords()
{
    const ON_PlaneSurface plane(ON_Plane::World_xy);
    ON_SimpleArray<ON_Curve *> rim;
    const double gap = 0.5 * INTERSECTION_TOL;
    const ON_3dPoint corner(4.0 - gap, 0.0, 0.0);
    const ON_3dPoint next(4.0 - 2.0 * gap, 0.0, 0.0);
    const ON_3dPoint top(2.0, 4.0, 0.0);
    const ON_3dPoint side(4.0, 2.0 * gap, 0.0);
    ON_LineCurve short_cut(side, corner);
    ON_LineCurve long_cut(next, top);
    const auto separate = [&](const ON_Curve &a, const ON_Curve &b) {
	return boolean_separate_rim_chords(a, b, rim, plane,
	    ON_ZERO_TOLERANCE, ENDPOINT_TOLERANCE);
    };
    const bool valid = make_square_boundary(rim) &&
	separate(short_cut, long_cut) && short_cut.Reverse() &&
	separate(long_cut, short_cut) && long_cut.Reverse() &&
	separate(short_cut, long_cut) &&
	!separate(short_cut, ON_LineCurve(corner, top)) &&
	!separate(ON_LineCurve(next, side), ON_LineCurve(corner, top)) &&
	!separate(short_cut, ON_LineCurve(next, ON_3dPoint(2.0, 2.0, 0.0)));
    free_boundary(rim);
    if (!valid)
	bu_log("Incorrect pairing of adjacent planar rim crossings\n");
    return valid ? 0 : 1;
}


static int
check_endpoint_pair(
    const char *description,
    const ON_3dPoint &start,
    const ON_3dPoint &end,
    bool expected)
{
    ON_SimpleArray<ON_Curve *> boundary;
    if (!make_square_boundary(boundary)) {
	free_boundary(boundary);
	return 1;
    }

    ON_LineCurve curve(start, end);
    BooleanBoundaryEndpointHit hits[2];
    const bool actual = boolean_find_certified_open_curve_endpoint_pair(
	&curve, boundary, ENDPOINT_TOLERANCE, hits);
    free_boundary(boundary);

    if (actual == expected) {
	return 0;
    }

    bu_log("%s returned %d instead of %d\n", description, actual, expected);
    return 1;
}


// One end of the cut is a known crossing. The same UV miss at the
// other end can be roundoff on one surface and a real gap on another.
static int
check_endpoint_lifts()
{
    const ON_Interval domain(0.0, 4.0);
    ON_PlaneSurface plane(ON_Plane::World_xy);
    ON_SimpleArray<ON_Curve *> rim;
    const double gap = 1.5 * ON_ZERO_TOLERANCE;
    ON_LineCurve cut(ON_3dPoint(1.0, gap, 0.0), ON_3dPoint(1.0, domain.Max(), 0.0));
    const auto paired = [&](const ON_Surface *support) {
	BooleanBoundaryEndpointHit hits[2];
	return boolean_find_certified_open_curve_endpoint_pair(&cut, rim,
	    ENDPOINT_TOLERANCE, hits, true, false, support);
    };
    const bool valid = make_square_boundary(rim) &&
	plane.SetExtents(0, domain, true) && plane.SetExtents(1, domain, true) &&
	!paired(nullptr) && paired(&plane) && cut.Reverse() && paired(&plane) &&
	plane.SetExtents(1, ON_Interval(0.0, 4.0 * domain.Length()), false) && !paired(&plane);
    free_boundary(rim);
    if (!valid)
	bu_log("Incorrect boundary endpoint incidence after scaling the support\n");
    return valid ? 0 : 1;
}


static int
check_valid_transverse_pair()
{
    ON_SimpleArray<ON_Curve *> boundary;
    if (!make_square_boundary(boundary)) {
	free_boundary(boundary);
	return 1;
    }

    ON_LineCurve curve(ON_3dPoint(1.0, 0.0, 0.0),
	ON_3dPoint(1.0, 4.0, 0.0));
    BooleanBoundaryEndpointHit hits[2];
    const bool found = boolean_find_certified_open_curve_endpoint_pair(
	&curve, boundary, ENDPOINT_TOLERANCE, hits);
    const ON_Interval domain = curve.Domain();
    free_boundary(boundary);

    if (!found || hits[0].m_boundary_curve_index != 0 ||
	hits[1].m_boundary_curve_index != 2 ||
	std::fabs(hits[0].m_curve_parameter - domain.Min()) >
	PARAMETER_TOLERANCE ||
	std::fabs(hits[1].m_curve_parameter - domain.Max()) >
	PARAMETER_TOLERANCE)
    {
	bu_log("valid transverse endpoint pair was not certified\n");
	return 1;
    }

    return 0;
}


static int
check_interior_hit_rejected()
{
    ON_LineCurve curve(ON_3dPoint(1.0, 0.0, 0.0),
	ON_3dPoint(1.0, 4.0, 0.0));
    ON_SimpleArray<double> parameters;
    const ON_Interval domain = curve.Domain();
    parameters.Append(domain.Min());
    parameters.Append(domain.Mid());
    parameters.Append(domain.Max());

    if (boolean_curve_hits_are_endpoint_only(parameters, domain,
	PARAMETER_TOLERANCE))
    {
	bu_log("interior curve hit was accepted as an endpoint hit\n");
	return 1;
    }

    return 0;
}


static int
check_tangent_same_boundary_opt_in()
{
    ON_SimpleArray<ON_Curve *> boundary;
    if (!make_square_boundary(boundary)) {
	free_boundary(boundary);
	return 1;
    }

    ON_LineCurve curve(ON_3dPoint(1.0, 0.0, 0.0),
	ON_3dPoint(3.0, 0.0, 0.0));
    BooleanBoundaryEndpointHit hits[2];
    const bool tangent_only = boolean_find_certified_open_curve_endpoint_pair(
	&curve, boundary, ENDPOINT_TOLERANCE, hits, true);
    const bool paired_seam = boolean_find_certified_open_curve_endpoint_pair(
	&curve, boundary, ENDPOINT_TOLERANCE, hits, true, true);
    free_boundary(boundary);

    if (tangent_only || !paired_seam ||
	hits[0].m_boundary_curve_index != 0 ||
	hits[1].m_boundary_curve_index != 0)
    {
	bu_log("same-boundary tangent opt-in returned %d/%d\n",
	    tangent_only, paired_seam);
	return 1;
    }

    return 0;
}


static int
check_boundary_joint(ON_SimpleArray<ON_Curve *> &boundary, double lift,
	bool along_rim, bool expected)
{
    ON_PolyCurve chain;
    const auto append = [&](const ON_3dPoint &a, const ON_3dPoint &b) {
	std::unique_ptr<ON_LineCurve> line(new ON_LineCurve(a, b));
	if (!chain.Append(line.get()))
	    return false;
	line.release();
	return true;
    };
    const ON_3dPoint first(2.0, lift, 0.0);
    const ON_3dPoint last = along_rim ? ON_3dPoint(2.5, lift, 0.0) : first;
    if (!append(ON_3dPoint(1.0, 1.0, 0.0), first) ||
	(along_rim && !append(first, last)) ||
	!append(last, ON_3dPoint(3.0, 1.0, 0.0)))
	return 1;

    // Both reported hits can fall just short of the actual contact.
    const double joint = chain.SegmentDomain(1).Min();
    const ON_Interval overlap = along_rim ? chain.SegmentDomain(1) :
	ON_Interval(joint - ENDPOINT_TOLERANCE, joint - ENDPOINT_TOLERANCE * 0.5);
    BooleanBoundaryEndpointHit hit;
    const bool found = boolean_isolated_boundary_joint(&chain, boundary, overlap,
	chain.Domain(), ENDPOINT_TOLERANCE, hit);
    if (found != expected || (found && (hit.m_boundary_curve_index != 0 ||
	    !EQUAL(hit.m_curve_parameter, joint) || hit.m_point.DistanceTo(first) > ON_ZERO_TOLERANCE))) {
	bu_log("Unexpected boundary joint at offset %g, along rim %d\n", lift, along_rim);
	return 1;
    }
    return 0;
}


static int
check_section_branch()
{
    const ON_3dPoint bottom(2.0, 0.0, 0.0);
    const ON_3dPoint top(2.0, 4.0, 0.0);
    const ON_3dPoint joint(2.0, 2.0, 0.0);
    const ON_3dPoint inside(1.0, 2.0, 0.0);
    const ON_3dVector offset(ENDPOINT_TOLERANCE, 0.0, 0.0);
    ON_PolyCurve path, incoming, miss;
    if (!path.Append(new ON_LineCurve(inside, joint)) ||
	!path.Append(new ON_LineCurve(joint, top)) ||
	!incoming.Append(new ON_LineCurve(bottom, joint)) ||
	!miss.Append(new ON_LineCurve(bottom, joint + offset)))
	return 1;
    BooleanSectionBranch branch = {};
    if (!boolean_unique_section_branch(path, incoming, branch) ||
	branch.chain != 0 || branch.joint != 1 || branch.at_start ||
	!incoming.Reverse() ||
	!boolean_unique_section_branch(incoming, path, branch) ||
	branch.chain != 1 || branch.joint != 1 || !branch.at_start ||
	boolean_unique_section_branch(path, miss, branch))
    {
	bu_log("Incorrect open section branch.\n");
	return 1;
    }

    // An arm connecting two interior joints has no unique continuation.
    if (!path.Append(new ON_LineCurve(top, bottom)) ||
	!path.Append(new ON_LineCurve(bottom, inside + offset)) ||
	boolean_unique_section_branch(path, incoming, branch))
    {
	bu_log("Ambiguous section branch.\n");
	return 1;
    }
    return 0;
}


static int
check_source_edge_connector()
{
    const ON_3dPoint start(0.0, 0.0, 0.0);
    const ON_3dPoint end(2.0, 0.0, 0.0);
    const ON_3dVector offset(0.0, 0.0, 0.25);
    const ON_LineCurve parallel(start + offset, end + offset);
    const ON_LineCurve transverse(ON_3dPoint(1.0, 0.0, 0.0) - offset,
	ON_3dPoint(1.0, 0.0, 0.0) + offset);
    const ON_LineCurve partial(start, ON_3dPoint(1.0, 0.0, 0.0));
    if (!boolean_connector_resolves_gap(parallel, start, end) ||
	boolean_connector_resolves_gap(parallel, end, start) ||
	boolean_connector_resolves_gap(transverse, start, end) ||
	boolean_connector_resolves_gap(partial, start, end))
    {
	bu_log("Incorrect source edge for an open section gap\n");
	return 1;
    }
    return 0;
}


static int
check_boundary_joints()
{
    ON_SimpleArray<ON_Curve *> boundary;
    int errors = 1;
    if (make_square_boundary(boundary)) {
	errors = check_boundary_joint(boundary, 0.0, false, true) +
	    check_boundary_joint(boundary, ENDPOINT_TOLERANCE * 0.5, false, false) +
	    check_boundary_joint(boundary, 0.0, true, false);
    }
    free_boundary(boundary);
    return errors;
}


static int
check_corner_contact()
{
    ON_SimpleArray<ON_Curve *> boundary;
    if (!make_square_boundary(boundary)) {
	free_boundary(boundary);
	return 1;
    }
    const ON_3dPoint corner = boundary[0]->PointAtStart();
    const ON_3dPoint opposite = boundary[2]->PointAtStart();
    const ON_3dPoint point(2.0, opposite.y, 0.0);
    const ON_3dVector gap(0.0, ENDPOINT_TOLERANCE * 0.5, 0.0);
    const auto found = [&](const ON_3dPoint &from, const ON_3dPoint &to, double fraction) {
	const ON_LineCurve curve(from, to);
	BooleanBoundaryEndpointHit hit;
	return boolean_endpoint_opposite_vertex(&curve, boundary, 0,
	    curve.Domain().ParameterAt(fraction), ENDPOINT_TOLERANCE, PARAMETER_TOLERANCE, hit);
    };
    const bool valid = found(corner, point, 0.0) && found(point, corner, 1.0) &&
	!found(corner, point, 0.5) && !found(corner, point - gap, 0.0) &&
	!found(corner + gap, point, 0.0) && !found(corner, opposite, 0.0) &&
	!found(corner, ON_3dPoint(point.x, 0.0, 0.0), 0.0);
    free_boundary(boundary);
    if (!valid)
	bu_log("Incorrect contact opposite a section corner\n");
    return valid ? 0 : 1;
}


static int
check_crossing_contact()
{
    ON_SimpleArray<ON_Curve *> boundary;
    if (!make_square_boundary(boundary)) {
	free_boundary(boundary);
	return 1;
    }
    BooleanBoundaryEndpointHit hit;
    const auto found = [&](const ON_3dPoint &a, const ON_3dPoint &b, int side, double t) {
	ON_LineCurve cut(a, b);
	return boolean_endpoint_opposite_crossing(&cut, boundary, side, t,
	    ENDPOINT_TOLERANCE, PARAMETER_TOLERANCE, hit);
    };

    // One end lies on the bottom trim. The measured crossing is
    // slightly inside the section domain, even on the reversed cut.
    const ON_3dPoint bottom(2.0, 0.0, 0.0), top(2.0, 4.0, 0.0);
    const ON_3dVector gap = 0.5 * ENDPOINT_TOLERANCE * ON_3dVector::YAxis;
    const ON_3dPoint beyond = top + gap;
    const double height = bottom.DistanceTo(top);
    const bool valid = found(bottom, beyond, 2, height) &&
	hit.m_boundary_curve_index == 0 && ZERO(hit.m_curve_parameter) &&
	found(beyond, bottom, 2, gap.Length()) && hit.m_boundary_curve_index == 0 &&
	EQUAL(hit.m_curve_parameter, bottom.DistanceTo(beyond)) &&
	!found(bottom + gap, beyond, 2, height - gap.Length()) &&
	!found(bottom, top, 2, height) && !found(bottom, beyond, 0, height) &&
	!found(bottom, beyond, 2, 0.0) && !found(bottom, top, 2, height * 0.5) &&
	!found(bottom, ON_3dPoint(5.0, 0.0, 0.0), 1, 2.0);
    free_boundary(boundary);
    if (!valid)
	bu_log("Incorrect section endpoint opposite a trim crossing\n");
    return valid ? 0 : 1;
}


// The two semicircles share a transverse hit at each join. A
// tangent, an offset endpoint and a nonunique vertex are distinct.
static int
check_rim_vertex()
{
    const double radius = 2.0;
    const ON_Circle circle(ON_Plane::World_xy, radius);
    ON_ArcCurve upper(ON_Arc(circle, ON_Interval(0.0, ON_PI)));
    ON_ArcCurve lower(ON_Arc(circle, ON_Interval(ON_PI, 2.0 * ON_PI)));
    ON_SimpleArray<ON_Curve *> rim;
    rim.Append(&upper);
    rim.Append(&lower);
    const ON_PlaneSurface plane(ON_Plane::World_xy);
    const auto accepts = [&](const ON_3dPoint &a, const ON_3dPoint &b, int index) {
	ON_LineCurve cut(a, b);
	BooleanBoundaryEndpointHit hit;
	return boolean_find_rim_vertex_hit(cut, cut.Domain().Min(), rim, plane,
		ENDPOINT_TOLERANCE, hit) && hit.m_boundary_curve_index == index &&
	    EQUAL(hit.m_boundary_parameter, rim[index]->Domain().Min());
    };

    const ON_3dPoint start(radius, 0.0, 0.0), opposite(-radius, 0.0, 0.0);
    const ON_3dPoint origin = ON_3dPoint::Origin;
    const ON_3dVector gap = 0.5 * ENDPOINT_TOLERANCE * ON_3dVector::XAxis;
    if (!accepts(start, origin, 0) || !accepts(opposite, origin, 1) ||
	    accepts(start, start + ON_3dVector::YAxis, 0) || accepts(start + gap, origin, 0))
	return 1;
    rim.Append(&upper);
    return accepts(start, origin, 0) ? 1 : 0;
}


int
main(int, char *argv[])
{
    bu_setprogname(argv[0]);

    return check_rim_chords() + check_strip_crossing() +
	check_section_branch() + check_source_edge_connector() +
	check_boundary_joints() + check_corner_contact() + check_rim_vertex() +
	check_crossing_contact() + check_valid_transverse_pair() + check_endpoint_lifts() +
	check_endpoint_pair("near endpoint pair",
	    ON_3dPoint(1.0, ENDPOINT_TOLERANCE * 0.5, 0.0),
	    ON_3dPoint(1.0, 4.0 - ENDPOINT_TOLERANCE * 0.5, 0.0), false) +
	check_endpoint_pair("tangent endpoint pair",
	    ON_3dPoint(1.0, 0.0, 0.0), ON_3dPoint(3.0, 0.0, 0.0), false) +
	check_endpoint_pair("vertex endpoint pair",
	    ON_3dPoint(0.0, 0.0, 0.0), ON_3dPoint(2.0, 4.0, 0.0), false) +
	check_endpoint_pair("unpaired endpoint",
	    ON_3dPoint(1.0, 0.0, 0.0), ON_3dPoint(1.0, 2.0, 0.0), false) +
	check_interior_hit_rejected() +
	check_tangent_same_boundary_opt_in();
}
