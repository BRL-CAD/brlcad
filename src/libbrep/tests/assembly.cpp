/*                    A S S E M B L Y . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "common.h"

#include <algorithm>
#include <cmath>
#include <memory>

#include "bu/app.h"
#include "brep.h"


namespace {

constexpr double ASSEMBLY_TOLERANCE = 1.0e-8;
constexpr double PARAMETER_ENDPOINT_SHIFT = 0.125;
constexpr double PRESERVED_TOLERANCE_MARGIN = 1.0;
constexpr double TOLERANCE_COMPARISON_EPSILON = 1.0e-12;

/* Identical straight perimeters do not imply that two patches
 * enclose the same material.  Reject both a raised interior and
 * a planar net with a reversed Jacobian. */
bool
test_patch_interior()
{
    constexpr int order = 4;
    constexpr int degree = order - 1;
    ON_NurbsSurface s(3, false, order, order, order, order);
    for (int d = 0; d < 2; ++d)
	for (int k = 0; k < s.KnotCount(d); ++k)
	    if (!s.SetKnot(d, k, k < degree ? 0.0 : 1.0))
		return false;
    for (int i = 0; i < order; ++i)
	for (int j = 0; j < order; ++j)
	    if (!s.SetCV(i, j, ON_3dPoint(double(i)/degree, double(j)/degree, 0.0)))
		return false;

    brep_patch patch;
    patch.surface = &s;
    ON_Brep b;
    auto verify = [&](int expected) {
	return brep_assemble_patches(b, {patch}, ASSEMBLY_TOLERANCE) &&
	    brep_simplify_planar_patches(b, ASSEMBLY_TOLERANCE) == expected &&
	    b.IsValid() && b.m_F.Count() == 1 &&
	    b.m_F[0].Degree(0) == (expected ? 1 : degree);
    };
    if (!verify(1) || !s.SetCV(1, 1, ON_3dPoint(1.0/degree, 1.0/degree, 1.0)) ||
	    !verify(0))
	return false;
    for (int j = 1; j < degree; ++j)
	if (!s.SetCV(1, j, ON_3dPoint(2.0, double(j)/degree, 0.0)) ||
		!s.SetCV(2, j, ON_3dPoint(-1.0, double(j)/degree, 0.0)))
	    return false;
    return verify(0);
}


/* Tile a rectangle with one omitted cell.  The omitted cell is
 * either a notch in a corner or a completely enclosed hole. */
bool
tile_sheet(ON_Brep &sheet, int missing, bool folded)
{
    constexpr int width = 3;
    constexpr int cells = width*width;
    constexpr int linear_order = 2;
    ON_NurbsSurface nets[cells];
    std::vector<brep_patch> patches;
    for (int k = 0; k < cells; ++k) {
	if (k == missing)
	    continue;
	const int x = k % width;
	const int y = k / width;
	auto &s = nets[k];
	if (!s.Create(3, false, linear_order, linear_order, linear_order, linear_order))
	    return false;
	for (int i = 0; i < linear_order; ++i) {
	    if (!s.SetKnot(0, i, i) || !s.SetKnot(1, i, i))
		return false;
	    for (int j = 0; j < linear_order; ++j) {
		const double z = folded && x+i == width ? 1.0 : 0.0;
		if (!s.SetCV(i, j, ON_3dPoint(x+i, y+j, z)))
		    return false;
	    }
	}
	patches.emplace_back();
	auto &p = patches.back();
	p.surface = &s;
	/* Number horizontal edges by the cell below and vertical
	 * edges by the cell on the left. */
	if (y > 0 && k-width != missing)
	    p.sides[0].push_back({k-width, 1.0, false});
	if (x+1 < width && k+1 != missing)
	    p.sides[1].push_back({cells+k, 1.0, false});
	if (y+1 < width && k+width != missing)
	    p.sides[2].push_back({k, 1.0, true});
	if (x > 0 && k-1 != missing)
	    p.sides[3].push_back({cells+k-1, 1.0, true});
    }
    return brep_assemble_patches(sheet, patches, ASSEMBLY_TOLERANCE);
}


bool
test_planar_patches()
{
    if (!test_patch_interior())
	return false;
    ON_Brep sheet;
    constexpr int center = 4;
    constexpr int corner = 0;
    if (!tile_sheet(sheet, center, false))
	return false;
    if (brep_simplify_planar_patches(sheet, ASSEMBLY_TOLERANCE, {-1}) != -1 ||
	    sheet.m_F.Count() != 8 || !sheet.IsValid())
	return false;
    int shared = 0;
    while (shared < sheet.m_E.Count() && sheet.m_E[shared].m_ti.Count() != 2)
	++shared;
    /* The rest of the annulus connects the two sides of a
     * protected edge.  Removing the edge through that bypass
     * would violate the constraint. */
    if (brep_simplify_planar_patches(sheet, ASSEMBLY_TOLERANCE, {shared}) != 0 ||
	    sheet.m_F.Count() != 8)
	return false;
    if (brep_simplify_planar_patches(sheet, ASSEMBLY_TOLERANCE) != 1 ||
	    !sheet.IsValid() || sheet.m_F.Count() != 1 || sheet.m_L.Count() != 2 ||
	    sheet.m_L[0].m_type != ON_BrepLoop::outer || sheet.m_L[1].m_type != ON_BrepLoop::inner ||
	    sheet.m_L[0].m_ti.Count() != 12 || sheet.m_L[1].m_ti.Count() != 4)
	return false;
    if (!tile_sheet(sheet, corner, false) ||
	    brep_simplify_planar_patches(sheet, ASSEMBLY_TOLERANCE) != 1 ||
	    !sheet.IsValid() || sheet.m_F.Count() != 1 || sheet.m_L.Count() != 1 ||
	    sheet.m_T.Count() != 12)
	return false;
    return tile_sheet(sheet, corner, true) &&
	brep_simplify_planar_patches(sheet, ASSEMBLY_TOLERANCE) == 2 &&
	sheet.IsValid() && sheet.m_F.Count() == 2;
}


enum class rim_layout { ring, sector, inclined, folded, inclined_ring, transition };


/* Build separate wall, cap and spoke arcs so the test exercises
 * actual adjacency and the planar simplifier's trim convention. */
bool
faceted_frustum(ON_Brep &b, double top_radius, rim_layout layout = rim_layout::ring)
{
    const bool folded = layout == rim_layout::folded;
    const bool sector = layout != rim_layout::ring && layout != rim_layout::inclined_ring;
    const bool transition = layout == rim_layout::transition;
    const bool cut = !transition && layout != rim_layout::ring && layout != rim_layout::sector;
    constexpr int max_stations = 24;
    const int full = folded ? max_stations : 16;
    const int partial = folded ? 8 : 6;
    const int sides = sector ? partial : full;
    const int stations = sector ? sides+1 : sides;
    constexpr double height = 3.0;
    constexpr double bottom_radius = 1.0;
    constexpr int linear_order = 2;
    ON_NurbsSurface nets[2*max_stations];
    std::vector<brep_patch> patches;
    auto point = [&](int i, int end) {
	const double angle = ON_2PI*(i%stations)/full;
	const double x = std::cos(angle), y = std::sin(angle);
	constexpr double tilt = 0.2;
	const double crease = ON_2PI*(sides/2)/full;
	const double cross = y*std::cos(crease)-x*std::sin(crease);
	const double slope = folded && end ? tilt*std::fabs(cross) :
	    (cut ? tilt*(end ? x : y) : 0.0);
	const double taper = (top_radius-bottom_radius)/height;
	/* Both end spans depart from the circular profile. */
	constexpr double end_offset = -0.1;
	const double extra = transition && (i == 0 || i == sides) ? end_offset : 0.0;
	const double radius = (end ? top_radius : bottom_radius)/(1-slope*taper)+extra;
	return ON_3dPoint(radius*x, radius*y, end*height+radius*slope);
    };
    auto add = [&](const ON_3dPoint &a, const ON_3dPoint &c, const ON_3dPoint &d,
	    const ON_3dPoint &e, int south, int east, int north, int west) {
	auto &s = nets[patches.size()];
	if (!s.Create(3, false, linear_order, linear_order, linear_order, linear_order))
	    return false;
	for (int k = 0; k < 2; ++k)
	    if (!s.SetKnot(k, 0, 0.0) || !s.SetKnot(k, 1, 1.0))
		return false;
	if (!s.SetCV(0, 0, a) || !s.SetCV(1, 0, c) ||
		!s.SetCV(1, 1, d) || !s.SetCV(0, 1, e))
	    return false;
	patches.emplace_back();
	auto &p = patches.back();
	p.surface = &s;
	/* Signed one-based edge IDs encode traversal. */
	int j = 0;
	for (int edge : {south, east, north, west})
	    p.sides[j++].push_back({std::abs(edge)-1, 1.0, edge < 0});
	return true;
    };
    auto axial = [&](int i) { return 1+2*sides+i%stations; };
    if (transition) {
	/* A single dense chart with several shared rim edges. Degree
	 * elevation preserves the original faceted shape exactly. */
	auto &s = nets[0];
	if (!s.Create(3, false, linear_order, linear_order, stations, linear_order) ||
		!s.SetKnot(1, 0, 0.0) || !s.SetKnot(1, 1, 1.0))
	    return false;
	for (int i = 0; i < stations; ++i)
	    if (!s.SetKnot(0, i, double(i)) || !s.SetCV(i, 0, point(i, 0)) || !s.SetCV(i, 1, point(i, 1)))
		return false;
	constexpr int cubic = 3;
	if (!s.IncreaseDegree(0, cubic) || !s.IncreaseDegree(1, cubic))
	    return false;
	patches.emplace_back();
	auto &patch = patches.back();
	patch.surface = &s;
	for (int i = 0; i < sides; ++i) {
	    const double end = double(i+1)/sides;
	    patch.sides[0].push_back({i, end, false});
	    patch.sides[2].push_back({2*sides-1-i, end, true});
	}
	patch.sides[1].push_back({axial(sides)-1, 1.0, false});
	patch.sides[3].push_back({axial(0)-1, 1.0, true});
    } else {
	for (int i = 0; i < sides; ++i)
	    if (!add(point(i, 0), point(i+1, 0), point(i+1, 1), point(i, 1),
		    1+i, axial(i+1), -(1+sides+i), -axial(i)))
		return false;
    }
    auto spoke_id = [&](int i, int end) { return 1+2*sides+(1+end)*stations+i%stations; };
    if (sector) {
	const ON_3dPoint bottom(0, 0, 0), top(0, 0, height);
	const int axis = 1+2*sides+3*stations;
	if (!add(bottom, point(0, 0), point(0, 1), top,
		    spoke_id(0, 0), axial(0), -spoke_id(0, 1), -axis) ||
		!add(point(sides, 0), bottom, top, point(sides, 1),
		    -spoke_id(sides, 0), axis, spoke_id(sides, 1), -axial(sides)))
	    return false;
    }
    for (int end = 0; end < 2; ++end) {
	const ON_3dPoint center(0, 0, end*height);
	const int start = 1+end*sides;
	auto spoke = [&](int i) { return spoke_id(i, end); };
	for (int i = 0; i < sides; i += 2)
	    if (!add(center, point(i, end), point(i+1, end), point(i+2, end),
		    spoke(i), start+i, start+i+1, -spoke(i+2)))
		return false;
    }
    return brep_assemble_patches(b, patches, ASSEMBLY_TOLERANCE) &&
	brep_simplify_planar_patches(b, ASSEMBLY_TOLERANCE) == (folded ? 3 : 2);
}


bool
test_developable()
{
    constexpr double cylinder_radius = 1.0;
    constexpr double cone_radius = 0.5;
    /* The half-sagitta at unit radius is about 0.00961. */
    constexpr double tight = 0.005;
    constexpr double allowed = 0.012;
    for (double radius : {cylinder_radius, cone_radius}) {
	ON_Brep b;
	if (!faceted_frustum(b, radius))
	    return false;
	/* The rims and all four edges still match.  A rim-only fit
	 * would silently erase this out-of-budget interior bulge. */
	ON_Brep bulged(b);
	auto *side = ON_NurbsSurface::Cast(bulged.m_S[bulged.m_F[0].m_si]);
	constexpr double offset = 0.25;
	ON_3dPoint x;
	if (!side || !side->IncreaseDegree(0, 2) || !side->IncreaseDegree(1, 2) ||
		!side->GetCV(1, 1, x))
	    return false;
	x.x += offset;
	if (!side->SetCV(1, 1, x) || !bulged.IsValid() ||
		brep_recover_developable_patches(bulged, allowed, ASSEMBLY_TOLERANCE) != 0)
	    return false;
	const int faces = b.m_F.Count();
	if (brep_recover_developable_patches(b, tight, ASSEMBLY_TOLERANCE) != 0 ||
		brep_recover_developable_patches(b, allowed, ASSEMBLY_TOLERANCE, {0}) != 0 ||
		b.m_F.Count() != faces || !b.IsValid())
	    return false;
	if (brep_recover_developable_patches(b, allowed, ASSEMBLY_TOLERANCE) != 1 ||
		!b.IsValid() || !b.IsSolid() || b.m_F.Count() != 3)
	    return false;
	int walls = 0;
	for (int i = 0; i < b.m_F.Count(); ++i) {
	    const auto *s = ON_NurbsSurface::Cast(b.m_F[i].SurfaceOf());
	    if (!s)
		return false;
	    if (!s->IsRational())
		continue;
	    ++walls;
	    if (!s->IsClosed(0) || !(EQUAL(radius, cylinder_radius) ?
			s->IsCylinder(nullptr, ASSEMBLY_TOLERANCE) :
			s->IsCone(nullptr, ASSEMBLY_TOLERANCE)))
		return false;
	}
	if (walls != 1)
	    return false;
    }
    return true;
}


/* OpenNURBS validity does not guarantee agreement between a space
 * curve and its two traces. Check their common parameterization
 * through the interiors of the rational spans as well. */
bool
matching_traces(const ON_Brep &b)
{
    constexpr int intervals = 32;
    for (int i = 0; i < b.m_T.Count(); ++i) {
	const auto &t = b.m_T[i];
	const auto *edge = t.Edge();
	if (!edge || edge->m_ti.Count() != 2)
	    return false;
	for (int j = 0; j <= intervals; ++j) {
	    const double f = double(j)/intervals;
	    const auto uv = t.PointAt(t.Domain().ParameterAt(f));
	    const auto point = edge->PointAt(edge->Domain().ParameterAt(t.m_bRev3d ? 1-f : f));
	    if (!(t.Face()->PointAt(uv.x, uv.y).DistanceTo(point) <= ASSEMBLY_TOLERANCE))
		return false;
	}
    }
    return true;
}


bool
test_sector(rim_layout layout, double radius)
{
    constexpr double cylinder_radius = 1.0;
    /* The largest chord sagitta is about 0.0192 before tilt. */
    constexpr double tight = 0.005, allowed = 0.027;
    ON_Brep b;
    if (!faceted_frustum(b, radius, layout))
	return false;
    if (!EQUAL(radius, cylinder_radius))
	b.Flip();
    if (!b.Rotate(ON_PI/4, ON_3dVector(1, 0, 0), ON_3dPoint::Origin))
	return false;
    const int before = b.m_F.Count();
    if (layout == rim_layout::sector) {
	/* Lock the middle generator. The two remaining strips have
	 * insufficient angular evidence for independent fits. */
	const auto &middle = *b.m_F[2].OuterLoop();
	const int locked = b.m_T[middle.m_ti[1]].m_ei;
	if (brep_recover_developable_sectors(b, allowed, ASSEMBLY_TOLERANCE, {locked}) != 0)
	    return false;
    }
    if (brep_recover_developable_sectors(b, tight, ASSEMBLY_TOLERANCE) != 0 ||
	    b.m_F.Count() != before || !b.IsValid())
	return false;
    const bool ring = layout == rim_layout::inclined_ring;
    const int expected = ring ? 3 : (layout == rim_layout::folded ? 6 : 5);
    if (brep_recover_developable_sectors(b, allowed, ASSEMBLY_TOLERANCE) != 1 ||
	    !b.IsValid() || !b.IsSolid() || b.m_F.Count() != expected || !matching_traces(b) ||
	    brep_recover_developable_sectors(b, allowed, ASSEMBLY_TOLERANCE) != 0)
	return false;
    const auto &face = b.m_F[b.m_F.Count()-1];
    const auto *s = ON_NurbsSurface::Cast(face.SurfaceOf());
    if (!s || s->IsClosed(0) != ring || !s->IsRational() ||
	    face.OuterLoop()->m_ti.Count() != (layout == rim_layout::folded ? 5 : 4))
	return false;
    return EQUAL(radius, cylinder_radius) ? s->IsCylinder(nullptr, ASSEMBLY_TOLERANCE) :
	s->IsCone(nullptr, ASSEMBLY_TOLERANCE);
}


bool
test_sectors()
{
    constexpr double cylinder_radius = 1.0, cone_radius = 0.5;
    for (auto layout : {rim_layout::sector, rim_layout::inclined, rim_layout::folded, rim_layout::inclined_ring})
	if (!test_sector(layout, cylinder_radius) || !test_sector(layout, cone_radius))
	    return false;
    return true;
}


bool
test_interiors()
{
    constexpr double tight = 0.005, allowed = 0.025;
    constexpr double cylinder_radius = 1.0, cone_radius = 0.5;
    for (double radius : {cylinder_radius, cone_radius}) {
	ON_Brep b;
	if (!faceted_frustum(b, radius, rim_layout::transition))
	    return false;
	if (EQUAL(radius, cone_radius))
	    b.Flip();
	const int before = b.m_F.Count();
	const auto &loop = *b.m_F[0].OuterLoop();
	const int locked = b.m_T[loop.m_ti[2]].m_ei;
	if (brep_recover_developable_interiors(b, tight, ASSEMBLY_TOLERANCE) != 0 ||
		brep_recover_developable_interiors(b, allowed, ASSEMBLY_TOLERANCE, {locked}) != 0 ||
		b.m_F.Count() != before || !b.IsValid())
	    return false;

	/* An edge on the retained end may stay locked. */
	const int outer = b.m_T[loop.m_ti[0]].m_ei;
	if (EQUAL(radius, cylinder_radius) && !b.m_F[0].Transpose())
	    return false;
	const auto *input = ON_NurbsSurface::Cast(b.m_F[0].SurfaceOf());
	if (!input)
	    return false;
	const ON_NurbsSurface original(*input);
	if (brep_recover_developable_interiors(b, allowed, ASSEMBLY_TOLERANCE, {outer}) != 1 ||
		b.m_F.Count() != before+2 || !b.IsValid() || !b.IsSolid() || !matching_traces(b))
	    return false;
	const int last = b.m_F.Count()-1;
	const auto *wall = ON_NurbsSurface::Cast(b.m_F[last].SurfaceOf());
	if (!wall || !(EQUAL(radius, cylinder_radius) ? wall->IsCylinder(nullptr, ASSEMBLY_TOLERANCE) :
		    wall->IsCone(nullptr, ASSEMBLY_TOLERANCE)))
	    return false;
	int controls = wall->CVCount(0)*wall->CVCount(1);
	for (int i = last-2; i < last; ++i) {
	    const auto *piece = ON_NurbsSurface::Cast(b.m_F[i].SurfaceOf());
	    if (!piece)
		return false;
	    controls += piece->CVCount(0)*piece->CVCount(1);
	    const double u = piece->Domain(0).Mid(), v = piece->Domain(1).Mid();
	    if (piece->PointAt(u, v).DistanceTo(original.PointAt(u, v)) > ASSEMBLY_TOLERANCE)
		return false;
	}
	if (controls >= original.CVCount(0)*original.CVCount(1) ||
		brep_recover_developable_interiors(b, allowed, ASSEMBLY_TOLERANCE) != 0)
	    return false;
    }
    return true;
}


bool
test_curve_matching()
{
    /* A knot-span feature between every old fixed sample must not be
     * mistaken for a coincident boundary. */
    const double parameters[] = {0.0, 0.091, 0.14, 0.217, 0.353,
	0.5, 0.647, 0.783, 0.909, 1.0};
    constexpr int POINT_COUNT = sizeof(parameters) / sizeof(parameters[0]);
    ON_LineCurve line(ON_3dPoint(0, 0, 0), ON_3dPoint(1, 0, 0));
    line.SetDomain(0.0, 1.0);
    ON_NurbsCurve spike(3, false, 2, POINT_COUNT);
    for (int i = 0; i < POINT_COUNT; ++i) {
	spike.SetCV(i, ON_3dPoint(parameters[i], i == 2 ? 1.0 : 0.0, 0.0));
	spike.SetKnot(i, parameters[i]);
    }
    if (!spike.IsValid() || brep_curves_coincident(line, spike, ASSEMBLY_TOLERANCE))
	return false;

    /* A short ripple can consume most of the tolerance and change
     * normalized arc length everywhere else. The perpendicular
     * projection onto the line is monotone and stays in tolerance. */
    constexpr double ripple_tolerance = 0.01;
    constexpr double amplitude = 0.99 * ripple_tolerance;
    const double ripple_x[] = {0.0, 0.05, 0.051, 0.052, 0.053, 1.0};
    const double ripple_y[] = {0.0, amplitude, -amplitude, amplitude, 0.0, 0.0};
    constexpr int ripple_count = sizeof(ripple_x) / sizeof(ripple_x[0]);
    ON_NurbsCurve ripple(3, false, 2, ripple_count);
    for (int i = 0; i < ripple_count; ++i) {
	ripple.SetCV(i, ON_3dPoint(ripple_x[i], ripple_y[i], 0.0));
	ripple.SetKnot(i, double(i));
    }
    bool reversed = false;
    if (!ripple.IsValid() || !brep_curves_coincident(line, ripple, ripple_tolerance, &reversed) ||
	    reversed || !ripple.Reverse() || !brep_curves_coincident(ripple, line, ripple_tolerance, &reversed) ||
	    !reversed || brep_curves_coincident(line, ripple, 0.98 * ripple_tolerance))
	return false;

    ON_NurbsCurve reparameterized(3, false, 3, 3);
    reparameterized.SetCV(0, ON_3dPoint(0, 0, 0));
    reparameterized.SetCV(1, ON_3dPoint(0, 0, 0));
    reparameterized.SetCV(2, ON_3dPoint(1, 0, 0));
    reparameterized.SetKnot(0, 0.0);
    reparameterized.SetKnot(1, 0.0);
    reparameterized.SetKnot(2, 1.0);
    reparameterized.SetKnot(3, 1.0);
    if (!reparameterized.IsValid() ||
	!brep_curves_coincident(line, reparameterized, ASSEMBLY_TOLERANCE, &reversed) || reversed)
	return false;
    if (!reparameterized.Reverse() ||
	!brep_curves_coincident(line, reparameterized, ASSEMBLY_TOLERANCE, &reversed) || !reversed)
	return false;

    /* Equivalent rational curves need not share a knot vector, degree,
     * or parameter domain.  Their curvature must not require flattening
     * a large circle to the tiny stitching tolerance. */
    constexpr double CIRCLE_RADIUS = 1000.0;
    ON_NurbsCurve circle;
    if (!ON_Circle(ON_xy_plane, CIRCLE_RADIUS).GetNurbForm(circle) || !circle.SetDomain(0.0, 1.0))
	return false;
    ON_NurbsCurve refined(circle);
    if (!refined.InsertKnot(0.3125, 1) || !refined.IncreaseDegree(4) ||
	!refined.SetDomain(10.0, 19.0) ||
	!brep_curves_coincident(circle, refined, ASSEMBLY_TOLERANCE, &reversed) || reversed)
	return false;

    ON_NurbsCurve variable_speed(circle);
    if (!variable_speed.ChangeEndWeights(1.0, 4.0) ||
	!brep_curves_coincident(circle, variable_speed, ASSEMBLY_TOLERANCE))
	return false;
    if (!refined.Reverse() ||
	!brep_curves_coincident(circle, refined, ASSEMBLY_TOLERANCE, &reversed) || !reversed)
	return false;

    ON_NurbsCurve bowed(3, false, 3, 3);
    bowed.SetCV(0, ON_3dPoint(0, 0, 0));
    bowed.SetCV(1, ON_3dPoint(0.5, 1, 0));
    bowed.SetCV(2, ON_3dPoint(1, 0, 0));
    bowed.SetKnot(0, 0.0);
    bowed.SetKnot(1, 0.0);
    bowed.SetKnot(2, 1.0);
    bowed.SetKnot(3, 1.0);
    if (!bowed.IsValid() || brep_curves_coincident(line, bowed, ASSEMBLY_TOLERANCE))
	return false;
    /* The middle control point lies outside tolerance, but its quadratic
     * basis weight is at most one half: the entire curve is inside. */
    bowed.SetCV(1, ON_3dPoint(0.5, 1.5 * ASSEMBLY_TOLERANCE, 0));
    if (!brep_curves_coincident(line, bowed, ASSEMBLY_TOLERANCE))
	return false;
    return true;
}

}


int
main(int UNUSED(argc), char **argv)
{
    bu_setprogname(argv[0]);
    if (!test_planar_patches())
	return 16;
    if (!test_developable())
	return 17;
    if (!test_sectors())
	return 18;
    if (!test_interiors())
	return 19;
    if (!test_curve_matching())
	return 15;
    const ON_3dPoint corners[8] = {
	ON_3dPoint(0.0, 0.0, 0.0), ON_3dPoint(1.0, 0.0, 0.0),
	ON_3dPoint(1.0, 1.0, 0.0), ON_3dPoint(0.0, 1.0, 0.0),
	ON_3dPoint(0.0, 0.0, 1.0), ON_3dPoint(1.0, 0.0, 1.0),
	ON_3dPoint(1.0, 1.0, 1.0), ON_3dPoint(0.0, 1.0, 1.0)
    };
    std::unique_ptr<ON_Brep> brep(ON_BrepBox(corners));
    if (!brep || !brep->IsSolid() || brep->m_E.Count() != 12)
	return 1;

    const int original_edge_count = brep->m_E.Count();
    for (int edge = 0; edge < original_edge_count; ++edge)
	if (!brep->DisconnectEdgeFaces(edge))
	    return 2;
    brep->CullUnusedEdges();
    brep->CullUnused3dCurves();
    if (brep->m_E.Count() != 24)
	return 3;

    brep_assembly_result result;
    if (!brep_assemble(*brep, ASSEMBLY_TOLERANCE, &result))
	return 4;
    if (result.input_naked_edges != 24 || result.merged_edges != 12 ||
	result.remaining_naked_edges != 0 || result.ambiguous_edges != 0 ||
	!result.oriented || !result.valid || !result.solid)
	return 5;
    if (brep->m_E.Count() != 12 || brep->m_V.Count() != 8 ||
	brep->m_F.Count() != 6 || brep->m_T.Count() != 24)
	return 6;
    ON_BrepEdge &edge = brep->m_E[0];
    if (edge.m_ti.Count() < 1)
	return 7;
    const int trim_index = edge.m_ti[0];
    ON_BrepTrim &trim = brep->m_T[trim_index];
    if (trim.m_c2i < 0 || trim.m_c2i >= brep->m_C2.Count())
	return 8;
    ON_Curve *parameter_curve = brep->m_C2[trim.m_c2i];
    if (!parameter_curve)
	return 9;
    const ON_3dPoint parameter_start = parameter_curve->PointAtStart();
    if (!parameter_curve->SetStartPoint(parameter_start +
	    ON_3dVector(PARAMETER_ENDPOINT_SHIFT, 0.0, 0.0)))
	return 10;
    trim.DestroyPspaceInformation();

    ON_3dPoint trim_start;
    ON_3dPoint trim_end;
    if (!brep->GetTrim3dStart(trim_index, trim_start) ||
	    !brep->GetTrim3dEnd(trim_index, trim_end))
	return 11;
    const ON_3dPoint expected_start = trim.m_bRev3d ?
	edge.PointAtEnd() : edge.PointAtStart();
    const ON_3dPoint expected_end = trim.m_bRev3d ?
	edge.PointAtStart() : edge.PointAtEnd();
    const double required_tolerance = std::max(
	trim_start.DistanceTo(expected_start),
	trim_end.DistanceTo(expected_end));
    if (!std::isfinite(required_tolerance) ||
	    required_tolerance <= ASSEMBLY_TOLERANCE)
	return 12;

    edge.m_tolerance = ASSEMBLY_TOLERANCE;
    if (!brep_set_edge_endpoint_tolerances(*brep, ASSEMBLY_TOLERANCE) ||
	    edge.m_tolerance < required_tolerance)
	return 13;

    const double preserved_tolerance = required_tolerance +
	PRESERVED_TOLERANCE_MARGIN;
    edge.m_tolerance = preserved_tolerance;
    if (!brep_set_edge_endpoint_tolerances(*brep, ASSEMBLY_TOLERANCE) ||
	    std::fabs(edge.m_tolerance - preserved_tolerance) >
	    TOLERANCE_COMPARISON_EPSILON)
	return 14;
    return 0;
}
