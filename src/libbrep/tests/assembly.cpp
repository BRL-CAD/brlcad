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
#include <initializer_list>
#include <memory>

#include "bu/app.h"
#include "brep.h"
#include "../boolean_assembly.h"
#include "../boolean_topology.h"
#include "../brep_defines.h"


namespace {

constexpr double ASSEMBLY_TOLERANCE = 1.0e-8;
constexpr double PARAMETER_ENDPOINT_SHIFT = 0.125;
constexpr double PRESERVED_TOLERANCE_MARGIN = 1.0;
constexpr double TOLERANCE_COMPARISON_EPSILON = 1.0e-12;
constexpr double OVERSIZED_STITCH_TOLERANCE = 2.0;
constexpr double AMBIGUOUS_STITCH_TOLERANCE = 5.0e-3;
constexpr double FALSE_MATCH_OFFSET = 4.0e-3;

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

    // The vertex at x = 0.14 occurs at a different parameter on
    // each path. Without a known common boundary, keep the clearance
    // for both sides when comparing these paths by length.
    bool reversed = true;
    const double offset = 0.75 * ASSEMBLY_TOLERANCE;
    if (!spike.SetKnot(2, 0.2) || !spike.SetCV(2, ON_3dPoint(parameters[2], offset, 0.0)) ||
	brep_curves_coincident(line, spike, ASSEMBLY_TOLERANCE) ||
	!brep_curves_coincident(line, spike, 2.0 * ASSEMBLY_TOLERANCE, &reversed) || reversed ||
	!spike.Reverse() || !brep_curves_coincident(spike, line, 2.0 * ASSEMBLY_TOLERANCE, &reversed) ||
	!reversed || brep_curves_coincident(line, spike, offset * 0.5))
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


bool
test_curve_ball_certificate()
{
    const ON_3dPoint center(0.0, 0.0, 0.0);
    ON_LineCurve line(ON_3dPoint(-0.5, 0.0, 0.0),
	ON_3dPoint(0.5, 0.0, 0.0));
    if (!brep_curve_locus_within_ball(line, center, 0.5) ||
	brep_curve_locus_within_ball(line, center, 0.49))
    {
	return false;
    }

    /* The original control hull is outside the accepted ball, while the
     * complete quadratic locus is inside it.  This exercises proof by
     * subdivision rather than endpoint sampling. */
    ON_NurbsCurve bowed(3, false, 3, 3);
    if (!bowed.SetCV(0, ON_3dPoint(0.0, 0.0, 0.0)) ||
	!bowed.SetCV(1, ON_3dPoint(0.0, 2.0, 0.0)) ||
	!bowed.SetCV(2, ON_3dPoint(0.0, 0.0, 0.0)) ||
	!bowed.SetKnot(0, 0.0) || !bowed.SetKnot(1, 0.0) ||
	!bowed.SetKnot(2, 1.0) || !bowed.SetKnot(3, 1.0) ||
	!bowed.IsValid() ||
	!brep_curve_locus_within_ball(bowed, center, 1.01) ||
	brep_curve_locus_within_ball(bowed, center, 0.99))
    {
	return false;
    }
    return true;
}


bool
test_stitch_scale_guard()
{
    const ON_3dPoint corners[8] = {
	ON_3dPoint(0.0, 0.0, 0.0), ON_3dPoint(1.0, 0.0, 0.0),
	ON_3dPoint(1.0, 1.0, 0.0), ON_3dPoint(0.0, 1.0, 0.0),
	ON_3dPoint(0.0, 0.0, 1.0), ON_3dPoint(1.0, 0.0, 1.0),
	ON_3dPoint(1.0, 1.0, 1.0), ON_3dPoint(0.0, 1.0, 1.0)
    };
    std::unique_ptr<ON_Brep> sheet(ON_BrepBox(corners));
    if (!sheet)
	return false;
    for (int face = sheet->m_F.Count() - 1; face > 0; --face)
	sheet->DeleteFace(sheet->m_F[face], true);
    sheet->Compact();
    if (!sheet->IsValid() || sheet->m_F.Count() != 1 ||
	sheet->m_E.Count() != 4)
    {
	return false;
    }

    brep_assembly_result result;
    const int merged = brep_stitch_naked_edges(*sheet,
	OVERSIZED_STITCH_TOLERANCE, &result);
    return merged == 0 && result.input_naked_edges == 4 &&
	result.remaining_naked_edges == 4 && result.ambiguous_edges == 0 &&
	sheet->IsValid();
}


bool
append_plane_face(ON_Brep &assembly, const ON_Plane &plane,
    double u_extent = 1.0, double v_extent = 1.0)
{
    ON_PlaneSurface surface(plane);

    if (!(u_extent > 0.0) || !(v_extent > 0.0) ||
	!std::isfinite(u_extent) || !std::isfinite(v_extent) ||
	!surface.SetDomain(0, 0.0, u_extent) ||
	!surface.SetDomain(1, 0.0, v_extent) ||
	!surface.SetExtents(0, surface.Domain(0)) ||
	!surface.SetExtents(1, surface.Domain(1)))
    {
	return false;
    }
    ON_Brep face;
    if (face.NewFace(surface) == NULL || !face.IsValid())
	return false;
    assembly.Append(face);
    return true;
}


bool
test_small_chart_stitch()
{
    // Shrinking a planar patch can make the relative UV limit smaller
    // than OpenNURBS zero tolerance. Check the same gap against two
    // different limits on the allowed physical displacement.
    constexpr double extent = 1.0e-3;
    constexpr double domain = 1.0e-6;
    constexpr double shift = 0.75 * ON_ZERO_TOLERANCE;
    constexpr double distance = extent * shift / domain;
    ON_Brep assembly;
    if (!append_plane_face(assembly, ON_Plane::World_xy, extent, extent) ||
	!append_plane_face(assembly, ON_Plane(ON_3dPoint::Origin,
	    ON_3dVector::XAxis, ON_3dVector::ZAxis), extent, extent))
	return false;
    ON_BrepFace &face = assembly.m_F[0];
    if (!face.SetDomain(0, 0.0, domain) || !face.SetDomain(1, 0.0, domain))
	return false;
    ON_BrepTrim &trim = *face.OuterLoop()->Trim(1);
    ON_3dPoint start = trim.PointAtStart();
    start.y += shift;
    if (!assembly.m_C2[trim.m_c2i]->SetStartPoint(start))
	return false;
    trim.DestroyPspaceInformation();
    assembly.SetTrimBoundingBoxes(false);

    brep_assembly_result report;
    if (brep_stitch_naked_edges(assembly, distance * 0.5, &report) >= 0 ||
	report.error != BREP_ASSEMBLY_TRIM_GAP_FAILED || assembly.m_E.Count() != 8)
	return false;
    return brep_stitch_naked_edges(assembly, distance * 2.0, &report) == 1 &&
	assembly.m_E.Count() == 7 &&
	brep_set_edge_endpoint_tolerances(assembly, distance * 2.0) && assembly.IsValid();
}


bool
test_stitch_relative_limit_roundoff()
{
    constexpr double EDGE_LENGTH = 1.0e-2;
    constexpr double RELATIVE_LIMIT = 1.0e-4;
    const double roundoff_offset = RELATIVE_LIMIT +
	0.25 * ON_ZERO_TOLERANCE;
    ON_Brep assembly;
    const ON_Plane horizontal(ON_3dPoint::Origin,
	ON_3dVector::XAxis, ON_3dVector::YAxis);
    const ON_Plane vertical(ON_3dPoint(0.0, roundoff_offset, 0.0),
	ON_3dVector::XAxis, ON_3dVector::ZAxis);
    if (!append_plane_face(assembly, horizontal, EDGE_LENGTH, 1.0) ||
	!append_plane_face(assembly, vertical, EDGE_LENGTH, 1.0) ||
	!assembly.IsValid() || assembly.m_F.Count() != 2 ||
	assembly.m_E.Count() != 8)
    {
	return false;
    }

    /* The two short south edges are separated by the mathematical relative
     * limit plus only floating-point roundoff.  The scale guard must remain
     * inclusive instead of classifying this exact-boundary seam as a distinct
     * feature. */
    brep_assembly_result result;
    const int merged = brep_stitch_naked_edges(assembly,
	2.0 * RELATIVE_LIMIT, &result);
    const bool valid = brep_set_edge_endpoint_tolerances(assembly,
	ASSEMBLY_TOLERANCE) && assembly.IsValid();
    const bool passed = merged == 1 && result.input_naked_edges == 8 &&
	result.remaining_naked_edges == 6 && result.ambiguous_edges == 0 &&
	result.nonmanifold_edges == 0 && assembly.m_E.Count() == 7 &&
	valid;
    if (!passed) {
	bu_log("relative-limit stitch failed: merged=%d input=%d remaining=%d "
	    "ambiguous=%d nonmanifold=%d edges=%d valid=%d error=%d\n",
	    merged, result.input_naked_edges, result.remaining_naked_edges,
	    result.ambiguous_edges, result.nonmanifold_edges,
	    assembly.m_E.Count(), valid,
	    static_cast<int>(result.error));
    }
    return passed;
}


void
add_planar_loop(ON_Brep &brep, const ON_2dPoint *points, ON_BrepFace &face,
    ON_BrepLoop::TYPE type, std::initializer_list<int> indices)
{
    ON_BrepLoop &loop = brep.NewLoop(type, face);
    int u = *(indices.end() - 1);
    for (int v : indices) {
	const int c3 = brep.AddEdgeCurve(new ON_LineCurve(brep.m_V[u].Point(),
	    brep.m_V[v].Point()));
	ON_BrepEdge &edge = brep.NewEdge(brep.m_V[u], brep.m_V[v], c3, nullptr, 0.0);
	const int c2 = brep.AddTrimCurve(new ON_LineCurve(points[u], points[v]));
	ON_BrepTrim &trim = brep.NewTrim(edge, false, loop, c2);
	trim.m_type = ON_BrepTrim::boundary;
	trim.m_tolerance[0] = trim.m_tolerance[1] = 0.0;
	u = v;
    }
}


template <size_t N>
bool
make_planar_faces(ON_Brep &brep, const ON_2dPoint (&points)[N],
    std::initializer_list<int> first, std::initializer_list<int> second = {})
{
    for (const auto &p : points)
	brep.NewVertex(ON_3dPoint(p), 0.0);
    ON_PlaneSurface plane(ON_xy_plane);
    for (int i : {0, 1})
	if (!plane.SetDomain(i, 0.0, 1.0) || !plane.SetExtents(i, plane.Domain(i)))
	    return false;
    const int si = brep.AddSurface(plane.DuplicateSurface());
    add_planar_loop(brep, points, brep.NewFace(si), ON_BrepLoop::outer, first);
    if (second.size())
	add_planar_loop(brep, points, brep.NewFace(si), ON_BrepLoop::outer, second);
    brep.SetTrimIsoFlags();
    brep.SetTrimBoundingBoxes(false);
    return brep.IsValid();
}


// Before the two neighboring walls are partitioned at the tip, the
// only close match for either long edge is the other side of the cap.
bool
test_narrow_cap()
{
    ON_Brep brep;
    const double width = 0.5 * INTERSECTION_TOL;
    const ON_2dPoint points[] = {
	ON_2dPoint(0, 0), ON_2dPoint(1, 0), ON_2dPoint(0, width)
    };
    if (!make_planar_faces(brep, points, {0, 1, 2}))
	return false;
    brep_assembly_result report;
    return brep_stitch_oriented_edges(brep, INTERSECTION_TOL, &report) == 0 &&
	report.remaining_naked_edges == 3 && brep.IsValid();
}


// A cut following the bottom rim leaves a thin strip between two
// wider ends. The strip's long edges are the only close pair, but
// sewing them together would create a seam on an open plane.
bool
test_narrow_strip()
{
    ON_Brep brep;
    const double width = 0.5 * INTERSECTION_TOL;
    const ON_2dPoint points[] = {
	ON_2dPoint(0, 0), ON_2dPoint(0.25, 0), ON_2dPoint(0.75, 0),
	ON_2dPoint(1, 0), ON_2dPoint(1, 1), ON_2dPoint(0.75, 1),
	ON_2dPoint(0.75, width), ON_2dPoint(0.25, width),
	ON_2dPoint(0.25, 1), ON_2dPoint(0, 1)
    };
    if (!make_planar_faces(brep, points, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9}))
	return false;
    const int edges = brep.m_E.Count();
    brep_assembly_result report;
    return brep_stitch_oriented_edges(brep, INTERSECTION_TOL, &report) == 0 &&
	report.remaining_naked_edges == edges && !report.ambiguous_edges && brep.IsValid();
}


// Open the seam of an uncapped cylinder. The two uses lie on opposite
// sides of the parameter domain and must still stitch to one edge.
bool
test_periodic_seam()
{
    const ON_Cylinder cylinder(ON_Circle(ON_xy_plane, 1.0), 1.0);
    std::unique_ptr<ON_Brep> brep(ON_BrepCylinder(cylinder, false, false));
    if (!brep || !brep->IsValid())
	return false;
    for (int i = 0; i < brep->m_E.Count(); ++i) {
	const auto &edge = brep->m_E[i];
	if (edge.TrimCount() != 2 || edge.Trim(0)->m_type != ON_BrepTrim::seam)
	    continue;
	const int ti = edge.m_ti[1];
	const int c3 = brep->AddEdgeCurve(edge.DuplicateCurve());
	if (c3 < 0)
	    return false;
	auto &copy = brep->NewEdge(*edge.Vertex(0), *edge.Vertex(1), c3, nullptr, edge.m_tolerance);
	brep->m_E[i].m_ti.Remove(1);
	copy.m_ti.Append(ti);
	brep->m_T[ti].m_ei = copy.m_edge_index;
	// A cut seam has valid incidence but fails full validation
	// until the two boundary trims share one edge again.
	if (!brep->SetTrimTypeFlags(false) || !brep->IsValidTopology())
	    return false;
	brep_assembly_result report;
	if (brep_stitch_oriented_edges(*brep, INTERSECTION_TOL, &report) != 1 ||
	    report.remaining_naked_edges != 2 || !brep->SetTrimTypeFlags(false))
	    return false;
	// Stitching invalidates the edge fit. Both copies here are exact.
	auto &seam = brep->m_T[ti];
	if (seam.m_type != ON_BrepTrim::seam || !seam.Edge())
	    return false;
	seam.Edge()->m_tolerance = 0.0;
	return brep->IsValid();
    }
    return false;
}


enum class CapShape { STRAIGHT, BOWED, OFFSET_VERTEX };


// The neighboring faces can bring the two ends of the cap's base to
// one vertex. A wider search must not also enlarge the cap we erase.
bool
test_collapsed_cap(double width, double tolerance, bool expect_collapse,
    CapShape shape = CapShape::STRAIGHT)
{
    ON_Brep brep;
    const ON_2dPoint points[] = {
	ON_2dPoint(0.5, 0.5), ON_2dPoint(1, 0.5), ON_2dPoint(0.5, 0.5 + width),
	ON_2dPoint(0, 0.5), ON_2dPoint(0, 1), ON_2dPoint(0, 0)
    };
    if (!make_planar_faces(brep, points, {0, 1, 2}, {3, 0, 4}))
	return false;
    add_planar_loop(brep, points, brep.NewFace(0), ON_BrepLoop::outer, {2, 3, 5});
    if (shape == CapShape::OFFSET_VERTEX) {
	// The vertex has moved on the third face, but its long model
	// edge already agrees exactly with its mate on the second face.
	ON_BrepEdge &side = *brep.m_F[2].OuterLoop()->Trim(1)->Edge();
	const int model = brep.AddEdgeCurve(new ON_LineCurve(brep.m_V[0].Point(), brep.m_V[3].Point()));
	if (!side.ChangeEdgeCurve(model))
	    return false;
	side.m_tolerance = width;
	brep.SetVertexTolerances(true);
    }
    if (shape == CapShape::BOWED) {
	const double bow = 2.0 * BN_TOL_DIST;
	// The midpoint of a quadratic moves half as far as its middle pole.
	ON_NurbsCurve base(3, false, 3, 3);
	const ON_3dPoint pole(points[0].x + 2.0 * bow, points[0].y + 0.5 * width, 0);
	if (!base.MakeClampedUniformKnotVector() ||
	    !base.SetCV(0, ON_3dPoint(points[2])) || !base.SetCV(1, pole) ||
	    !base.SetCV(2, ON_3dPoint(points[0])) ||
	    !brep.SetEdgeCurve(brep.m_E[0], brep.AddEdgeCurve(base.DuplicateCurve())) ||
	    !base.ChangeDimension(2) ||
	    !brep.SetTrimCurve(brep.m_T[0], brep.AddTrimCurve(base.DuplicateCurve())))
	    return false;
    }
    brep.SetTrimIsoFlags();
    brep.SetTrimBoundingBoxes(false);
    if (!brep.IsValid())
	return false;
    brep_assembly_result report;
    const int merged = brep_stitch_oriented_edges(brep, tolerance, &report);
    if (!expect_collapse)
	return merged == 0 && report.remaining_naked_edges == 9 &&
	    brep.m_F.Count() == 3 && brep.IsValid();
    brep.SetTrimIsoFlags();
    brep.SetVertexTolerances(true);
    return merged == 1 && report.remaining_naked_edges == 4 && brep.m_F.Count() == 2 &&
	brep_set_edge_endpoint_tolerances(brep, tolerance) && brep.IsValid();
}


// One end of a short connector lies above the base of the triangle,
// the other below. Keeping the upper end reverses the narrow face.
bool
test_connector_orientation()
{
    ON_Brep brep;
    const double offset = 0.25 * BN_TOL_DIST;
    const ON_2dPoint points[] = {
	ON_2dPoint(0.25, 0.5), ON_2dPoint(0, 0.5 + offset),
	ON_2dPoint(0, 0.5 - offset), ON_2dPoint(1, 0.5)
    };
    if (!make_planar_faces(brep, points, {0, 2, 3}, {0, 1, 2, 3}))
	return false;
    brep_assembly_result report;
    if (brep_stitch_naked_edges(brep, BN_TOL_DIST, &report) != 3 ||
	report.remaining_naked_edges || brep.m_L.Count() != 2)
	return false;
    for (int i = 0; i < brep.m_L.Count(); ++i) {
	const auto &loop = brep.m_L[i];
	if (loop.TrimCount() != 3)
	    return false;
	const auto a = loop.Trim(0)->PointAtStart();
	const auto b = loop.Trim(1)->PointAtStart();
	const auto c = loop.Trim(2)->PointAtStart();
	if (ON_CrossProduct(b - a, c - a).z <= 0.0)
	    return false;
    }
    return true;
}


// Stitch a square to a copy with one clipped corner. Matching
// the four long edges identifies the ends of the diagonal. The
// stitch tolerance alone would accept both sizes of cutback.
bool
test_clipped_corner(double setback, bool expect_closed)
{
    ON_Brep brep;
    const ON_2dPoint points[] = {
	ON_2dPoint(0, 0), ON_2dPoint(1, 0), ON_2dPoint(1, 1),
	ON_2dPoint(0, 1), ON_2dPoint(0, setback), ON_2dPoint(setback, 0)
    };
    if (!make_planar_faces(brep, points, {0, 1, 2, 3}, {4, 5, 1, 2, 3}))
	return false;
    const int before = brep.m_E.Count();
    brep_assembly_result report;
    const int status = brep_stitch_naked_edges(brep, AMBIGUOUS_STITCH_TOLERANCE, &report);
    if (!expect_closed)
	return status < 0 && report.error == BREP_ASSEMBLY_TRIM_GAP_FAILED &&
	    brep.m_E.Count() == before && brep.IsValid();
    brep.SetTrimIsoFlags();
    brep.SetVertexTolerances(true);
    return status == 4 && brep.m_E.Count() == 4 && report.remaining_naked_edges == 0 &&
	brep_set_edge_endpoint_tolerances(brep, ASSEMBLY_TOLERANCE) && brep.IsValid();
}


// The long edges overlap, but a shorter edge on the second face
// already connects their distinct ends. Its length lies inside the
// stitching tolerance. Preserve that edge in both loop arrangements.
enum class BoundaryCase { FOLD, HOLE, WEDGE };


bool
test_folded_boundary(BoundaryCase shape)
{
    ON_Brep brep;
    // For the wedge, lift the returning side off the common line
    // while keeping both long edges within the stitching tolerance.
    const double lift = shape == BoundaryCase::WEDGE ? 0.25 * FALSE_MATCH_OFFSET : 0.0;
    const ON_2dPoint tip(0, 0), a(4, lift), b(a.x + FALSE_MATCH_OFFSET, 0);
    const ON_2dPoint points[] = {
	tip, a, b, ON_2dPoint(6, 2), ON_2dPoint(-2, 2),
	ON_2dPoint(2, 1), ON_2dPoint(2, -1), ON_2dPoint(6, -1)
    };
    for (const auto &p : points)
	brep.NewVertex(ON_3dPoint(p), 0.0);

    ON_PlaneSurface plane(ON_xy_plane);
    for (int i = 0; i < 2; ++i) {
	const ON_Interval domain(-2, 6);
	if (!plane.SetDomain(i, domain.Min(), domain.Max()) ||
	    !plane.SetExtents(i, domain))
	    return false;
    }
    const int si = brep.AddSurface(plane.DuplicateSurface());
    ON_BrepFace &face = brep.NewFace(si);
    if (shape == BoundaryCase::HOLE) {
	add_planar_loop(brep, points, face, ON_BrepLoop::outer, {0, 2, 3, 4});
	add_planar_loop(brep, points, face, ON_BrepLoop::inner, {1, 0, 5});
    } else {
	add_planar_loop(brep, points, face, ON_BrepLoop::outer, {1, 0, 2, 3, 4});
    }
    add_planar_loop(brep, points, brep.NewFace(si), ON_BrepLoop::outer, {2, 1, 6, 7});
    brep.SetTrimIsoFlags();
    brep.SetTrimBoundingBoxes(false);
    if (!brep.IsValid())
	return false;
    const int before = brep.m_E.Count();
    brep_assembly_result result;
    const int merged = brep_stitch_naked_edges(brep, AMBIGUOUS_STITCH_TOLERANCE, &result);
    if (shape == BoundaryCase::WEDGE)
	return merged == 0 && brep.IsValid() && result.remaining_naked_edges == before;
    if (merged != 1 || !brep.IsValid() || brep.m_E.Count() != before - 2 ||
	brep.m_F.Count() != 2 || brep.m_L.Count() != 2 ||
	result.remaining_naked_edges != before - 3)
	return false;
    for (int i = 0; i < brep.m_E.Count(); ++i) {
	const ON_BrepEdge &edge = brep.m_E[i];
	if (edge.TrimCount() == 2)
	    return edge.Trim(0)->FaceIndexOf() != edge.Trim(1)->FaceIndexOf() &&
		edge.PointAtStart().DistanceTo(ON_3dPoint(b)) < ASSEMBLY_TOLERANCE &&
		edge.PointAtEnd().DistanceTo(ON_3dPoint(a)) < ASSEMBLY_TOLERANCE;
    }
    return false;
}


// Three faces share exactly the same south edge. Two copies of the
// original interval identify a unique pair. Three copies are ambiguous.
enum class IntervalTie { Unique, Multiple, Displaced };


bool
test_shared_interval(IntervalTie tie)
{
    auto keys = std::make_shared<BooleanTopologyKeys>();
    ON_Brep assembly;
    if (!append_plane_face(assembly, ON_xy_plane))
	return false;
    brep_boolean_track(assembly, keys);
    ON_Brep side(assembly), other(assembly);
    if (tie == IntervalTie::Unique || tie == IntervalTie::Displaced) {
	brep_boolean_forget(other);
	brep_boolean_track(other, keys);
    }
    if (!side.Rotate(ON_PI / 2.0, ON_3dVector::XAxis, ON_3dPoint::Origin) ||
	!other.Rotate(ON_PI, ON_3dVector::XAxis, ON_3dPoint::Origin))
	return false;
    if (tie == IntervalTie::Displaced &&
	!side.Translate(ON_3dVector::ZAxis * (0.5 * ASSEMBLY_TOLERANCE)))
	return false;
    side.Flip();
    other.Flip();
    brep_boolean_append(assembly, side);
    brep_boolean_append(assembly, other);
    brep_assembly_result result;
    const int merged = brep_stitch_oriented_edges(assembly, ASSEMBLY_TOLERANCE, &result);
    if (merged != (tie == IntervalTie::Multiple ? 0 : 1) ||
	!brep_set_edge_endpoint_tolerances(assembly, ASSEMBLY_TOLERANCE) || !assembly.IsValid())
	return false;
    if (tie == IntervalTie::Multiple)
	return result.ambiguous_edges == 3;
    const ON_BrepEdge *joined = assembly.m_F[0].OuterLoop()->Trim(0)->Edge();
    return joined && joined->TrimCount() == 2 &&
	joined == assembly.m_F[tie == IntervalTie::Displaced ? 2 : 1].OuterLoop()->Trim(0)->Edge();
}


bool
test_stitch_uniquely_superior_match()
{
    ON_Brep assembly;
    const ON_Plane positive_y(ON_3dPoint::Origin,
	ON_3dVector::XAxis, ON_3dVector::YAxis);
    const ON_Plane negative_y(ON_3dPoint::Origin,
	ON_3dVector::XAxis, -ON_3dVector::YAxis);
    const ON_Plane nearby(ON_3dPoint(0.0, FALSE_MATCH_OFFSET, 0.0),
	ON_3dVector::XAxis, ON_3dVector::ZAxis);
    if (!append_plane_face(assembly, positive_y) ||
	!append_plane_face(assembly, negative_y) ||
	!append_plane_face(assembly, nearby) ||
	!assembly.IsValid() || assembly.m_F.Count() != 3 ||
	assembly.m_E.Count() != 12)
    {
	bu_log("uniquely-superior stitch setup failed: valid=%d faces=%d "
	    "edges=%d\n", assembly.IsValid(), assembly.m_F.Count(),
	    assembly.m_E.Count());
	return false;
    }

    /* All three south edges are candidates at the requested tolerance.  The
     * first two are exact duplicates, while the third is a nearby boundary
     * of a distinct face.  Only the exact mutual-best pair may be merged. */
    brep_assembly_result result;
    const int merged = brep_stitch_naked_edges(assembly,
	AMBIGUOUS_STITCH_TOLERANCE, &result);
    const bool valid = brep_set_edge_endpoint_tolerances(assembly,
	ASSEMBLY_TOLERANCE) && assembly.IsValid();
    const bool passed = merged == 1 && result.input_naked_edges == 12 &&
	result.remaining_naked_edges == 10 && result.ambiguous_edges == 1 &&
	result.nonmanifold_edges == 0 && valid;
    if (!passed) {
	ON_wString messages;
	ON_TextLog log(messages);
	assembly.IsValid(&log);
	ON_String validation(messages);
	bu_log("uniquely-superior stitch failed: merged=%d input=%d "
	    "remaining=%d ambiguous=%d nonmanifold=%d valid=%d error=%d:\n%s",
	    merged, result.input_naked_edges, result.remaining_naked_edges,
	    result.ambiguous_edges, result.nonmanifold_edges,
	    valid, static_cast<int>(result.error),
	    validation.Array());
    }
    return passed;
}

}


int
main(int UNUSED(argc), char **argv)
{
    bu_setprogname(argv[0]);
    if (!test_clipped_corner(0.5 * BN_TOL_DIST, true) ||
	!test_clipped_corner(2.0 * BN_TOL_DIST, false))
	return 23;
    if (!test_connector_orientation())
	return 26;
    if (!test_folded_boundary(BoundaryCase::FOLD))
	return 20;
    if (!test_folded_boundary(BoundaryCase::HOLE))
	return 21;
    if (!test_folded_boundary(BoundaryCase::WEDGE))
	return 22;
    if (!test_collapsed_cap(0.5 * INTERSECTION_TOL, INTERSECTION_TOL, true) ||
	!test_collapsed_cap(0.5 * BN_TOL_DIST, AMBIGUOUS_STITCH_TOLERANCE, true) ||
	!test_collapsed_cap(2.0 * BN_TOL_DIST, AMBIGUOUS_STITCH_TOLERANCE, false) ||
	!test_collapsed_cap(0.5 * BN_TOL_DIST, AMBIGUOUS_STITCH_TOLERANCE, false, CapShape::BOWED) ||
	!test_collapsed_cap(2.0 * BN_TOL_DIST, AMBIGUOUS_STITCH_TOLERANCE, true, CapShape::OFFSET_VERTEX))
	return 28;
    if (!test_narrow_cap())
	return 27;
    if (!test_narrow_strip())
	return 29;
    if (!test_periodic_seam())
	return 30;
    if (!test_curve_matching())
	return 15;
    if (!test_curve_ball_certificate())
	return 17;
    if (!test_stitch_scale_guard())
	return 16;
    if (!test_stitch_relative_limit_roundoff())
	return 19;
    if (!test_small_chart_stitch())
	return 25;
    if (!test_shared_interval(IntervalTie::Unique) || !test_shared_interval(IntervalTie::Multiple) ||
	!test_shared_interval(IntervalTie::Displaced))
	return 24;
    if (!test_stitch_uniquely_superior_match())
	return 18;
    const ON_3dPoint corners[8] = {
	ON_3dPoint(0.0, 0.0, 0.0), ON_3dPoint(1.0, 0.0, 0.0),
	ON_3dPoint(1.0, 1.0, 0.0), ON_3dPoint(0.0, 1.0, 0.0),
	ON_3dPoint(0.0, 0.0, 1.0), ON_3dPoint(1.0, 0.0, 1.0),
	ON_3dPoint(1.0, 1.0, 1.0), ON_3dPoint(0.0, 1.0, 1.0)
    };
    std::unique_ptr<ON_Brep> brep(ON_BrepBox(corners));

    if (!brep || !brep->IsSolid() || brep->m_E.Count() != 12) {
	bu_log("box assembly setup failed: brep=%d solid=%d edges=%d\n",
	    brep ? 1 : 0, brep ? brep->IsSolid() : 0,
	    brep ? brep->m_E.Count() : -1);
	return 1;
    }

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
