/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#include "common.h"

#include <initializer_list>
#include <memory>
#include <set>
#include <vector>

#include "bu/app.h"
#include "bu/log.h"

#include "brep.h"
#include "brep/boolean.h"
#include "../boolean_section.h"
#include "../boolean_shell.h"
#include "../boolean_topology.h"
#include "../boolean_provenance.h"
#include "../boolean_endpoint_pair.h"


static const double FIRST_MINIMUM = 1.4;
static const double FIRST_MAXIMUM = 2.6;
static const double PARTIAL_SECOND_MINIMUM = 2.2;
static const double SECOND_MAXIMUM = 3.8;


static ON_Brep *
make_box(
    double minimum_x,
    double minimum_y,
    double minimum_z,
    double maximum_x,
    double maximum_y,
    double maximum_z)
{
    const ON_3dPoint corners[8] = {
	ON_3dPoint(minimum_x, minimum_y, minimum_z),
	ON_3dPoint(maximum_x, minimum_y, minimum_z),
	ON_3dPoint(maximum_x, maximum_y, minimum_z),
	ON_3dPoint(minimum_x, maximum_y, minimum_z),
	ON_3dPoint(minimum_x, minimum_y, maximum_z),
	ON_3dPoint(maximum_x, minimum_y, maximum_z),
	ON_3dPoint(maximum_x, maximum_y, maximum_z),
	ON_3dPoint(minimum_x, maximum_y, maximum_z)
    };
    return ON_BrepBox(corners);
}


static int
check_trimmed_shells()
{
    std::unique_ptr<ON_Brep> outer(make_box(-2, -2, -2, 2, 2, 2));
    std::unique_ptr<ON_Brep> inner(make_box(-1, -1, -1, 1, 1, 1));
    std::unique_ptr<ON_Brep> crossing(make_box(-3, -0.5, -0.5, 3, 0.5, 0.5));
    std::unique_ptr<ON_Brep> touching(make_box(-1, -1, -1, 1, 1, 2));
    if (!outer || !inner || !crossing || !touching)
	return 1;

    // Extend the support across both walls without moving its trims.
    auto *surface = inner->m_S[inner->m_F[0].m_si];
    const ON_Interval u = surface->Domain(0);
    if (!surface->Extend(0, ON_Interval(u.Min() - u.Length(), u.Max() + u.Length())))
	return 1;
    inner->DestroyRuntimeCache();
    if (!inner->SetTrimIsoFlags() || !inner->IsValid() || !inner->IsSolid() ||
	outer->BoundingBox().Includes(surface->BoundingBox(), true) ||
	!brep_boolean_boundaries_separated(*inner, *outer) ||
	!brep_boolean_boundaries_separated(*outer, *inner) ||
	brep_boolean_boundaries_separated(*outer, *crossing) ||
	brep_boolean_boundaries_separated(*outer, *touching)) {
	bu_log("Incorrect separation of trimmed, crossing or touching shells\n");
	return 1;
    }
    return 0;
}


// Both directions shrink. The untouched end of the extrusion
// provides the profile after the circumferential cut.
static bool
check_shrunk_rulings(bool transpose, double drift)
{
    const double radius = 10.0, length = 1000.0;
    const ON_Circle circle(ON_3dPoint(3500.0, 0.0, 0.0), radius);
    ON_NurbsSurface wall;
    if (!ON_Cylinder(circle, length).GetNurbForm(wall) ||
	!wall.SetDomain(0, 0.0, 1.0) || !wall.SetDomain(1, 0.0, 1.0))
	return false;
    for (int i = 0; i < wall.CVCount(0); ++i) {
	ON_4dPoint p;
	if (!wall.GetCV(i, 1, p))
	    return false;
	p.y += drift * p.w;
	if (!wall.SetCV(i, 1, p))
	    return false;
    }
    if (transpose && !wall.Transpose())
	return false;
    const int u = transpose ? 1 : 0, v = 1 - u;
    const ON_Interval arc(0.24, 0.62), height(0.72, 1.0);
    ON_NurbsSurface patch(wall);
    if (!patch.Trim(u, arc) || !patch.Trim(v, height))
	return false;
    ON_Brep brep;
    ON_BrepFace *face = brep.NewFace(patch);
    auto *support = face ? ON_NurbsSurface::Cast(brep.m_S[face->m_si]) : nullptr;
    if (!support)
	return false;
    // Put the trimmed boundary back on the complete support.
    *support = wall;
    brep.DestroyRuntimeCache();
    boolean_shrink_surface(brep, *face);
    const auto *part = ON_NurbsSurface::Cast(face->SurfaceOf());
    if (!part || part->Domain(u) != arc || part->Domain(v) != height || !brep.IsValid())
	return false;
    for (int i = 0; i < part->CVCount(u); ++i) {
	ON_4dPoint p, q;
	if (!part->GetCV(u ? 0 : i, u ? i : 0, p) || !part->GetCV(u ? 1 : i, u ? i : 1, q) ||
	    !EQUAL(p.x, q.x) || !EQUAL(p.w, q.w) || (ZERO(drift) && !EQUAL(p.y, q.y)) ||
	    !NEAR_EQUAL((q.y - p.y) / p.w, drift * height.Length(), ON_ZERO_TOLERANCE))
	    return false;
    }
    return true;
}


// Put a section and its clipped descendant in one model. Neither a
// shared interval alone nor a shared vertex alone justifies a gap.
static bool
check_partition_end_gap(const ON_Brep &parent, const ON_Brep &child, int piece_index)
{
    ON_Brep model(parent);
    brep_boolean_append(model, child);
    const auto &piece = model.m_T[parent.m_T.Count() + piece_index];
    const auto origin = brep_boolean_trim_origin(piece);
    for (int i = 0; i < parent.m_T.Count(); ++i) {
	const auto &whole = model.m_T[i];
	if (brep_boolean_trim_origin(whole).source != origin.source)
	    continue;
	for (int a : {0, 1}) {
	    for (int b : {0, 1}) {
		auto &v = model.m_V[whole.m_vi[a]];
		auto &w = model.m_V[piece.m_vi[b]];
		if (v.Point().DistanceTo(w.Point()) > ON_ZERO_TOLERANCE)
		    continue;
		auto &curve = *model.m_C3[piece.Edge()->m_c3i];
		const ON_3dVector shift = ON_3dVector::ZAxis * (0.25 * INTERSECTION_TOL);
		if (!curve.Translate(shift) || !ZERO(boolean_partition_end_gap(whole, piece)) ||
		    !model.CombineCoincidentVertices(v, w))
		    return false;
		const double gap = boolean_partition_end_gap(whole, piece);
		if (gap < shift.Length() || gap > shift.Length() + 3.0 * ON_ZERO_TOLERANCE)
		    return false;
		return curve.Translate(4.0 * shift) && ZERO(boolean_partition_end_gap(whole, piece));
	    }
	}
    }
    return false;
}


// Extend an actual intersection in both directions. Only the common
// vertices should identify the section, even for sub-tolerance ends.
static bool
check_partition_section(ON_Brep model)
{
    for (int i = 0; i < model.m_E.Count(); ++i) {
	auto &edge = model.m_E[i];
	if (edge.TrimCount() != 2 || !brep_boolean_trim_origin(*edge.Trim(1)).section)
	    continue;
	const int a = edge.m_vi[0], b = edge.m_vi[1];
	const auto start = edge.PointAtStart(), end = edge.PointAtEnd();
	const double extension = BN_TOL_DIST / 2.0;
	const double fraction = extension / (start.DistanceTo(end) + 2.0 * extension);
	ON_3dVector direction = end - start;
	if (!direction.Unitize())
	    return false;
	const int x = model.NewVertex(start - extension * direction).m_vertex_index;
	const int y = model.NewVertex(end + extension * direction).m_vertex_index;
	const auto add = [&](int from, int to) {
	    return model.NewEdge(model.m_V[from], model.m_V[to]).m_edge_index;
	};
	const BooleanSourceEdgeUse whole{add(x, y), -1, 0.0, 1.0};
	BooleanSourceEdgeUse left{add(a, x), -1, fraction, 0.0};
	BooleanSourceEdgeUse right{add(b, y), -1, 1.0 - fraction, 1.0};
	const BooleanSourceEdgeUse from_a{add(y, a), -1, 1.0, fraction};
	const BooleanSourceEdgeUse to_b{add(x, b), -1, 0.0, 1.0 - fraction};
	BooleanSourceEdgeUse middle;
	const auto found = [&]() {
	    return boolean_partition_section(model, whole, left, right, middle);
	};
	const auto remainder = [&](const BooleanSourceEdgeUse &full, const BooleanSourceEdgeUse &part) {
	    return boolean_partition_remainder(model, full, part, ON_ZERO_TOLERANCE, middle);
	};
	if (found() || remainder(from_a, right) || remainder(to_b, left))
	    return false;
	model.DeleteTrim(*model.m_E[i].Trim(0), false);
	const auto expected = [&]() {
	    return middle.m_edge_index == i && EQUAL(middle.m_source_start, fraction) &&
		EQUAL(middle.m_source_end, 1.0 - fraction);
	};
	if (!found() || !expected() || !remainder(from_a, right) || !expected() ||
	    !remainder(to_b, left) || !expected() || remainder(whole, left) ||
	    remainder(whole, right) || remainder(left, to_b))
	    return false;
	std::swap(left.m_edge_index, right.m_edge_index);
	if (!found() || middle.m_edge_index != i ||
	    !EQUAL(middle.m_source_end, fraction) || !EQUAL(middle.m_source_start, 1.0 - fraction))
	    return false;
	left.m_source_end = fraction / 2.0;
	if (found())
	    return false;
	left.m_source_end = 0.0;
	std::swap(right.m_source_start, right.m_source_end);
	return !found();
    }
    return false;
}


// The second plane clips two of the four sections introduced by the
// first. Both incident trims must keep the original parameterization.
static int
check_trim_history()
{
    auto scope = std::make_shared<BooleanTopologyKeys>();
    std::unique_ptr<ON_Brep> body(make_box(0, 0, 0, 4, 4, 4));
    std::unique_ptr<ON_Brep> first(make_box(2, -1, -1, 6, 5, 5));
    std::unique_ptr<ON_Brep> second(make_box(-1, 1, -1, 6, 6, 6));
    std::set<int> supports;
    for (ON_Brep *input : {body.get(), first.get(), second.get()}) {
	if (!input)
	    return 1;
	brep_boolean_track(*input, scope);
	for (int i = 0; i < input->m_F.Count(); ++i)
	    if (!supports.insert(input->m_F[i].m_face_user.j[1]).second)
		return 1;
    }

    ON_Brep half, result;
    if (ON_Boolean(&half, body.get(), first.get(), BOOLEAN_INTERSECT) != BREP_BOOLEAN_SUCCESS)
	return 1;
    if (!check_partition_section(half)) {
	bu_log("Incorrect replacement interval for a new intersection\n");
	return 1;
    }
    brep_boolean_track(half, scope);
    std::set<int> sections, section_edges;
    for (int i = 0; i < half.m_T.Count(); ++i) {
	const auto use = brep_boolean_trim_origin(half.m_T[i]);
	if (use.section) {
	    sections.insert(use.source);
	    section_edges.insert(half.m_T[i].Edge()->m_edge_user.j[1]);
	}
    }
    if (sections.size() != 4 ||
	ON_Boolean(&result, &half, second.get(), BOOLEAN_INTERSECT) != BREP_BOOLEAN_SUCCESS)
	return 1;
    brep_boolean_track(result, scope);
    int clipped = 0;
    for (int i = 0; i < result.m_F.Count(); ++i)
	if (!supports.count(result.m_F[i].m_face_user.j[1]))
	    return 1;
    for (int i = 0; i < result.m_E.Count(); ++i) {
	const auto &edge = result.m_E[i];
	if (edge.TrimCount() != 2)
	    return 1;
	const auto a = brep_boolean_trim_origin(*edge.Trim(0));
	const auto b = brep_boolean_trim_origin(*edge.Trim(1));
	if (!a.source || a.source != b.source ||
	    !EQUAL(a.span[0], b.span[1]) || !EQUAL(a.span[1], b.span[0]))
	    return 1;
	if (sections.count(a.source) && NEAR_EQUAL(fabs(a.span.Length()), 0.75, ON_ZERO_TOLERANCE)) {
	    if (!section_edges.count(a.input_edge) || a.input_edge != b.input_edge ||
		!EQUAL(a.input_span[0], b.input_span[1]) || !EQUAL(a.input_span[1], b.input_span[0]) ||
		!EQUAL(fabs(a.input_span.Length()), 0.75))
		return 1;
	    if (!check_partition_end_gap(half, result, edge.m_ti[0])) {
		bu_log("Incorrect displacement at a retained section endpoint\n");
		return 1;
	    }
	    ++clipped;
	}
    }
    if (clipped != 2)
	return 1;

    ON_Brep copy(result);
    auto &loop = copy.m_L[0];
    const int index = loop.Trim(0)->m_trim_index;
    const auto original = brep_boolean_trim_origin(result.m_T[index]);
    brep_boolean_flip_loop(copy, loop);
    const auto reversed = brep_boolean_trim_origin(copy.m_T[index]);
    if (original.source != reversed.source || !EQUAL(original.span[0], reversed.span[1]) ||
	!EQUAL(original.span[1], reversed.span[0]) || original.input_edge != reversed.input_edge ||
	!EQUAL(original.input_span[0], reversed.input_span[1]) ||
	!EQUAL(original.input_span[1], reversed.input_span[0]))
	return 1;
    brep_boolean_forget(copy);
    return brep_boolean_trim_origin(copy.m_T[index]).source ||
	copy.m_T[index].m_trim_user.j[1] || copy.m_F[0].m_face_user.j[1] ||
	copy.m_E[0].m_edge_user.j[1] || copy.m_V[0].m_vertex_user.j[1] ||
	!EQUAL(brep_boolean_trim_origin(result.m_T[index]).span[0], original.span[0]);
}


static ON_Brep *
make_upper_skewed_prism()
{
    const ON_3dPoint corners[8] = {
	ON_3dPoint(0.0, 0.0, 4.0),
	ON_3dPoint(5.0, 0.0, 0.0),
	ON_3dPoint(5.0, 6.0, 0.0),
	ON_3dPoint(0.0, 6.0, 4.0),
	ON_3dPoint(0.1, 0.0, 4.2),
	ON_3dPoint(5.1, 0.0, 0.2),
	ON_3dPoint(5.1, 6.0, 0.2),
	ON_3dPoint(0.1, 6.0, 4.2)
    };
    return ON_BrepBox(corners);
}


static ON_Brep *
make_lower_skewed_prism()
{
    const ON_3dPoint corners[8] = {
	ON_3dPoint(3.0, 0.0, -3.0),
	ON_3dPoint(5.0, 0.0, 0.0),
	ON_3dPoint(5.0, 6.0, 0.0),
	ON_3dPoint(3.0, 6.0, -3.0),
	ON_3dPoint(2.8, 0.0, -2.9),
	ON_3dPoint(4.8, 0.0, 0.1),
	ON_3dPoint(4.8, 6.0, 0.1),
	ON_3dPoint(2.8, 6.0, -2.9)
    };
    return ON_BrepBox(corners);
}


static int
check_shared_edge_contact(const char *case_name, double second_minimum_x)
{
    const ON_3dPoint retained_point(2.0, 2.0, 2.0);
    const ON_3dPoint outside_point(2.4, 2.7, 2.7);
    ON_Brep *first = make_box(FIRST_MINIMUM, FIRST_MINIMUM, FIRST_MINIMUM,
	FIRST_MAXIMUM, FIRST_MAXIMUM, FIRST_MAXIMUM);
    ON_Brep *second = make_box(second_minimum_x, FIRST_MAXIMUM,
	FIRST_MAXIMUM, SECOND_MAXIMUM, SECOND_MAXIMUM, SECOND_MAXIMUM);
    if (first == NULL || second == NULL || !first->IsValid() ||
	!first->IsSolid() || !second->IsValid() || !second->IsSolid())
    {
	bu_log("%s Boolean inputs are invalid\n", case_name);
	delete first;
	delete second;
	return 1;
    }

    ON_Brep difference;
    const int difference_status = ON_Boolean(&difference, first, second,
	BOOLEAN_DIFF);
    ON_Brep intersection;
    const int intersection_status = ON_Boolean(&intersection, first, second,
	BOOLEAN_INTERSECT);
    delete first;
    delete second;

    if (difference_status != BREP_BOOLEAN_SUCCESS || !difference.IsValid() ||
	!difference.IsSolid() || !difference.IsValidTolerancesAndFlags())
    {
	bu_log("%s subtraction result is invalid\n", case_name);
	return 1;
    }
    if (!ON_BrepPointInside(retained_point, &difference) ||
	ON_BrepPointInside(outside_point, &difference))
    {
	bu_log("%s subtraction result has incorrect containment\n", case_name);
	return 1;
    }
    if (intersection_status != BREP_BOOLEAN_EMPTY ||
	intersection.m_F.Count() != 0)
    {
	bu_log("%s intersection result is not empty\n", case_name);
	return 1;
    }

    return 0;
}


static int
check_unchanged_short_edges()
{
    // A notch on one side of a thin sheet leaves the other side's
    // trims unchanged. The two lifts of each short edge agree within
    // its input tolerance but differ by more than 1% of its length.
    const double thickness = 0.001;
    const double offset = 0.00006;
    const double edge_tolerance = 0.00007;
    std::unique_ptr<ON_Brep> sheet(make_box(0.0, 0.0, 0.0, 20.0, 20.0, thickness));
    std::unique_ptr<ON_Brep> cutter(make_box(15.0, 8.0, -1.0, 21.0, 15.0, 1.0));
    if (!sheet || !cutter)
	return 1;
    ON_BrepFace &side = sheet->m_F[3]; // x = 0
    if (!sheet->m_S[side.m_si]->Translate(ON_3dVector(0.0, 0.0, offset)))
	return 1;
    sheet->DestroyRuntimeCache();
    ON_BrepLoop *loop = side.OuterLoop();
    for (int i = 0; i < loop->TrimCount(); ++i)
	loop->Trim(i)->Edge()->m_tolerance = edge_tolerance;
    if (!sheet->IsValid() || !sheet->IsSolid())
	return 1;

    ON_Brep result;
    if (ON_Boolean(&result, sheet.get(), cutter.get(), BOOLEAN_DIFF) != BREP_BOOLEAN_SUCCESS ||
	!result.IsValid() || !result.IsSolid() || !result.IsValidTolerancesAndFlags() ||
	result.m_F.Count() != 10)
    {
	bu_log("Lost an unchanged short edge while cutting a notch.\n");
	return 1;
    }
    return 0;
}


static bool
has_mated_edge(const ON_Brep &brep, const ON_3dPoint &a, const ON_3dPoint &b,
    double tolerance = ON_ZERO_TOLERANCE)
{
    for (int i = 0; i < brep.m_E.Count(); ++i) {
	const ON_BrepEdge &edge = brep.m_E[i];
	const ON_3dPoint p = edge.PointAtStart(), q = edge.PointAtEnd();
	if (edge.TrimCount() == 2 &&
	    ((a.DistanceTo(p) <= tolerance && b.DistanceTo(q) <= tolerance) ||
	     (a.DistanceTo(q) <= tolerance && b.DistanceTo(p) <= tolerance)))
	    return true;
    }
    return false;
}


// The two lifts of a shared edge straddle the collapse tolerance.
// A triangle would cease to be a polygon if one edge disappeared.
// A rectangle can lose a side and still look like a valid loop.
static int
check_short_prism_end(bool triangular)
{
    const double width = 20.0, height = 10.0;
    const double side = 0.0002, trim_length = 0.00008;
    const ON_3dPoint corners[6] = {
	ON_3dPoint(0, 0, 0), ON_3dPoint(width, 0, 0), ON_3dPoint(0, side, 0),
	ON_3dPoint(0, 0, height), ON_3dPoint(width, 0, height), ON_3dPoint(0, side, height)
    };
    std::unique_ptr<ON_Brep> prism(triangular ? ON_BrepWedge(corners) :
	make_box(0, 0, 0, width, side, height));
    std::unique_ptr<ON_Brep> cutter(make_box(-1, -2, 3, 4, 2, 6));
    if (!prism || !cutter)
	return 1;
    ON_BrepFace &top = *prism->m_F.Last();
    ON_Xform shorten = ON_Xform::IdentityTransformation;
    shorten[1][1] = trim_length / side;
    if (!prism->m_S[top.m_si]->Transform(shorten))
	return 1;
    prism->DestroyRuntimeCache();
    ON_BrepLoop &rim = *top.OuterLoop();
    for (int i = 0; i < rim.TrimCount(); ++i)
	rim.Trim(i)->Edge()->m_tolerance = side;
    if (!prism->IsValid() || !prism->IsSolid())
	return 1;

    for (op_type operation : {BOOLEAN_DIFF, BOOLEAN_UNION}) {
	ON_Brep result;
	if (ON_Boolean(&result, prism.get(), cutter.get(), operation) != BREP_BOOLEAN_SUCCESS ||
	    !result.IsValid() || !result.IsSolid() || !result.IsValidTolerancesAndFlags() ||
	    boolean_maximum_trim_gap(result) > side)
	    return 1;
	if (!has_mated_edge(result, corners[3], corners[5]) ||
	    (!triangular && !has_mated_edge(result, corners[4], ON_3dPoint(width, side, height)))) {
	    bu_log("Lost a shared edge on the %s end.\n", triangular ? "triangular" : "rectangular");
	    return 1;
	}
    }
    return 0;
}


static int
check_coplanar_wedge()
{
    // A wedge runs along part of the long side of a thin plate.
    // Offset the cap chart and skew its short end so that it has a
    // component along the common side as well as across it.
    const double width = 20.0, depth = 8.0, thickness = 0.001;
    const double length = width * 4.0 / 3.0;
    const double skew = 1.3;
    const double short_edge = 0.95 * INTERSECTION_TOL;
    const double tip = short_edge / std::sqrt(1.0 + skew * skew);
    const auto point = [&](double x, double y, double z) {
	const double u = x + skew * y;
	return ON_3dPoint(500.0 + 0.6 * u - 0.8 * y, 150.0 + 0.8 * u + 0.6 * y, z);
    };
    const ON_3dPoint ends[6] = {
	point(0, 0, 0), point(width, 0, 0), point(0, tip, 0),
	point(0, 0, depth), point(width, 0, depth), point(0, tip, depth)
    };
    const ON_3dPoint corners[8] = {
	point(0, -thickness, 0), point(length, -thickness, 0), point(length, 0, 0), point(0, 0, 0),
	point(0, -thickness, depth), point(length, -thickness, depth),
	point(length, 0, depth), point(0, 0, depth)
    };
    std::unique_ptr<ON_Brep> wedge(ON_BrepWedge(ends)), plate(ON_BrepBox(corners));
    // A second component crossing the overhang exercises the general
    // evaluator. Convex planar contact alone bypasses the loop union.
    const ON_3dPoint center = point((width + length) / 2.0, 0.0, depth / 2.0);
    std::unique_ptr<ON_Brep> ball(ON_BrepSphere(ON_Sphere(center, 0.5)));
    if (!wedge || !plate || !ball)
	return 1;
    wedge->Append(*ball);
    ON_Brep result;
    if (!wedge->IsValid() || !plate->IsValid() ||
	ON_Boolean(&result, wedge.get(), plate.get(), BOOLEAN_UNION) != BREP_BOOLEAN_SUCCESS ||
	!result.IsValid() || !result.IsSolid() ||
	!has_mated_edge(result, ends[0], ends[2]) || !has_mated_edge(result, ends[3], ends[5]))
    {
	bu_log("Merging coplanar caps lost the short end of a wedge.\n");
	return 1;
    }
    return 0;
}


static int
check_tapered_notch(double tip)
{
    // The two end edges at x = 0 are shorter than the intersection
    // tolerance. A notch at the thick end must leave both in place.
    const double width = 20.0;
    const double height = 10.0;
    const ON_3dPoint corners[8] = {
	ON_3dPoint(0, 0, 0), ON_3dPoint(width, 0, 0),
	ON_3dPoint(width, width, 0), ON_3dPoint(0, width, 0),
	ON_3dPoint(0, 0, tip), ON_3dPoint(width, 0, height),
	ON_3dPoint(width, width, height), ON_3dPoint(0, width, tip)
    };
    std::unique_ptr<ON_Brep> wedge(ON_BrepBox(corners));
    std::unique_ptr<ON_Brep> cutter(make_box(15.0, 8.0, -1.0, width + 1.0, 15.0, height + 1.0));
    ON_Brep result;
    if (!wedge || !cutter ||
	ON_Boolean(&result, wedge.get(), cutter.get(), BOOLEAN_DIFF) != BREP_BOOLEAN_SUCCESS ||
	!result.IsSolid() || !result.IsValid())
    {
	bu_log("Cutting a notch in a sheet tapering to %g mm failed.\n", tip);
	return 1;
    }
    for (int i : {0, 3}) {
	if (!has_mated_edge(result, corners[i], corners[i + 4])) {
	    bu_log("Lost a %g mm edge at the thin end of a tapered sheet.\n", tip);
	    return 1;
	}
    }
    return 0;
}


static int
check_skewed_shared_edge_contact()
{
    const ON_3dPoint first_inside(1.0, 3.0, 3.3);
    const ON_3dPoint second_inside(3.7, 3.0, -1.75);
    const ON_3dPoint outside(2.0, 3.0, 0.0);
    ON_Brep *first = make_upper_skewed_prism();
    ON_Brep *second = make_lower_skewed_prism();
    if (first == NULL || second == NULL || !first->IsValid() ||
	!first->IsSolid() || !second->IsValid() || !second->IsSolid())
    {
	bu_log("skewed shared-edge Boolean inputs are invalid\n");
	delete first;
	delete second;
	return 1;
    }

    ON_Brep union_result;
    const int union_status = ON_Boolean(&union_result, first, second,
	BOOLEAN_UNION);
    ON_Brep difference;
    const int difference_status = ON_Boolean(&difference, first, second,
	BOOLEAN_DIFF);
    ON_Brep intersection;
    const int intersection_status = ON_Boolean(&intersection, first, second,
	BOOLEAN_INTERSECT);
    delete first;
    delete second;

    if (union_status != BREP_BOOLEAN_SUCCESS || !union_result.IsValid() ||
	!union_result.IsSolid() || !union_result.IsValidTolerancesAndFlags())
    {
	bu_log("skewed shared-edge union result is invalid\n");
	return 1;
    }
    if (!ON_BrepPointInside(first_inside, &union_result) ||
	!ON_BrepPointInside(second_inside, &union_result) ||
	ON_BrepPointInside(outside, &union_result))
    {
	bu_log("skewed shared-edge union has incorrect containment\n");
	return 1;
    }
    if (difference_status != BREP_BOOLEAN_SUCCESS || !difference.IsValid() ||
	!difference.IsSolid() || !difference.IsValidTolerancesAndFlags())
    {
	bu_log("skewed shared-edge subtraction result is invalid\n");
	return 1;
    }
    if (!ON_BrepPointInside(first_inside, &difference) ||
	ON_BrepPointInside(second_inside, &difference) ||
	ON_BrepPointInside(outside, &difference))
    {
	bu_log("skewed shared-edge subtraction has incorrect containment\n");
	return 1;
    }
    if (intersection_status != BREP_BOOLEAN_EMPTY ||
	intersection.m_F.Count() != 0)
    {
	bu_log("skewed shared-edge intersection is not empty\n");
	return 1;
    }

    return 0;
}


// These distances are below the default section tolerance. A solid
// flag alone misses a collapsed wall or a closed-over slot.
static int
check_cap_contacts()
{
    constexpr double width = 0.000025;
    constexpr double roundoff = 1.0e-10;
    for (bool reverse : {false, true}) {
	for (bool slot : {false, true}) {
	    const double depth = slot ? 1.0 : width;
	    std::unique_ptr<ON_Brep> base(make_box(0.0, 0.0, -depth, 10.0, 5.0, 0.0));
	    std::unique_ptr<ON_Brep> rib(make_box(1.0, 0.0, 0.0, 2.0, 5.0, 1.0));
	    if (!base || !rib)
		return 1;
	    if (slot) {
		std::unique_ptr<ON_Brep> next(make_box(2.0 + width, 0.0, 0.0, 7.0, 5.0, 1.0));
		if (!next)
		    return 1;
		rib->Append(*next);
	    }
	    ON_Brep result;
	    const int status = ON_Boolean(&result, reverse ? rib.get() : base.get(),
		reverse ? base.get() : rib.get(), BOOLEAN_UNION);
	    if (status != BREP_BOOLEAN_SUCCESS || !result.IsValid() || !result.IsSolid() ||
		!result.IsValidTolerancesAndFlags() || boolean_maximum_trim_gap(result) > roundoff) {
		bu_log("Cap contact lost a thin boundary (slot %d, reverse %d)\n", slot, reverse);
		return 1;
	    }
	    // The top of the base must still have the short edge
	    // spanning the slot. On the thin sheet the end is vertical.
	    const ON_3dPoint a = slot ? ON_3dPoint(2.0, 0.0, 0.0) : ON_3dPoint(0.0, 0.0, -depth);
	    const ON_3dPoint b = slot ? ON_3dPoint(2.0 + width, 0.0, 0.0) : ON_3dPoint(0.0, 0.0, 0.0);
	    if (!has_mated_edge(result, a, b, roundoff)) {
		bu_log("Missing short edge (slot %d, reverse %d)\n", slot, reverse);
		return 1;
	    }
	}
    }
    return 0;
}


// The small rectangle shares the end and parts of both long sides
// of a larger face. Its remaining side cuts across the face. Repeat
// with the other winding and with a curve leaving the shared rim.
static int
check_shared_rim_cut()
{
    const auto polygon = [](std::initializer_list<ON_3dPoint> points) {
	BooleanRim sides;
	ON_3dPoint p = *(points.end() - 1);
	for (const auto &q : points) {
	    sides.emplace_back(new ON_NurbsCurve());
	    if (ON_LineCurve(p, q).GetNurbForm(*sides.back()) != 1)
		return BooleanRim();
	    p = q;
	}
	return sides;
    };

    const ON_3dPoint a(0, 0, 0), b(4, 0, 0), c(4, 2, 0), d(0, 2, 0);
    const ON_3dPoint lower(1, 0, 0), upper(1, 2, 0);
    BooleanRim rim = polygon({a, b, c, d});
    if (rim.empty())
	return 1;
    const auto matches = [&](const BooleanRim &patch) {
	BooleanRimCut cut;
	return cut.find(rim, patch, ON_3dVector::ZAxis, INTERSECTION_TOL, 2.0 * INTERSECTION_TOL) &&
	    cut.first == 3 && cut.last == 1 &&
	    rim[cut.first]->PointAt(cut.start).DistanceTo(upper) <= ON_ZERO_TOLERANCE &&
	    rim[cut.last]->PointAt(cut.end).DistanceTo(lower) <= ON_ZERO_TOLERANCE;
    };
    BooleanRim patch = polygon({lower, upper, d, a});
    if (!matches(patch) || !matches(polygon({upper, lower, a, d}))) {
	bu_log("Missed a continuous run along the rim of a planar face\n");
	return 1;
    }

    // An entire shared patch can start on any side. Reversing
    // the parameterization also reverses its traversal.
    const auto same = [&](const BooleanRim &other, bool reverse) {
	return boolean_same_rim(patch, other, reverse, INTERSECTION_TOL);
    };
    const auto shifted = polygon({d, a, lower, upper});
    const auto reversed = polygon({upper, lower, a, d});
    if (!same(shifted, false) || !same(reversed, true) || same(reversed, false) ||
	same(rim, false) || same(polygon({lower, a, lower, a}), false)) {
	bu_log("Incorrect correspondence between shared Boolean patch boundaries\n");
	return 1;
    }

    // Identical endpoints cannot establish a common boundary.
    ON_NurbsCurve &bow = *patch[3];
    if (!bow.IncreaseDegree(2) || !bow.SetCV(1, ON_3dPoint(0.25, 1, 0)))
	return 1;
    if (same(shifted, false) || matches(patch) || matches(polygon({lower, c, d, a}))) {
	bu_log("Accepted a bowed side or ambiguous vertex as part of a shared rim\n");
	return 1;
    }

    // A notch on the exposed side crosses the proposed cut. Even
    // though the shared run matches, one chord cannot separate it.
    rim = polygon({a, b, ON_3dPoint(0.5, 1, 0), c, d});
    BooleanRimCut cut;
    if (rim.empty() || cut.find(rim, polygon({lower, upper, d, a}), ON_3dVector::ZAxis,
	    INTERSECTION_TOL, 2.0 * INTERSECTION_TOL)) {
	bu_log("A cut across a concave outline was treated as a single contact\n");
	return 1;
    }
    return 0;
}


static int
check_mapped_short_side()
{
    constexpr double thickness = 0.5 * INTERSECTION_TOL;
    constexpr double roundoff = ON_ZERO_TOLERANCE;
    std::unique_ptr<ON_Brep> sheet(make_box(0, 0, 0, 2, 3, thickness));
    if (!sheet)
	return 1;
    const ON_BrepFace &face = sheet->m_F[0];
    const ON_BrepLoop *loop = face.OuterLoop();
    std::unique_ptr<ON_Surface> plane(face.SurfaceOf()->DuplicateSurface());
    if (!loop || !plane || !plane->Transpose())
	return 1;
    for (int i = 0; i < loop->TrimCount(); ++i) {
	const ON_BrepTrim &side = *loop->Trim(i);
	const ON_3dPoint a = side.PointAtStart(), b = side.PointAtEnd();
	if (boolean_lifted_trim_endpoint(side, false).DistanceTo(
		boolean_lifted_trim_endpoint(side, true)) > INTERSECTION_TOL)
	    continue;
	const ON_2dPoint start(a.y, a.x), end(b.y, b.x);
	ON_LineCurve whole(start, end), clipped(start, start + 0.5 * (end - start));
	if (!boolean_mapped_planar_side(*plane, whole, side, roundoff) ||
	    boolean_mapped_planar_side(*plane, clipped, side, roundoff) ||
	    !whole.Reverse() || boolean_mapped_planar_side(*plane, whole, side, roundoff)) {
	    bu_log("Incorrect match for a short side on a different plane chart\n");
	    return 1;
	}
	return 0;
    }
    return 1;
}


// One rib rests on the sheet. The other crosses both skins. A
// stitch across the sheet can close the shell yet leave a whole
// edge on the wrong skin, displaced by the sheet thickness.
static int
check_thin_sheet_crossing()
{
    constexpr double thickness = 0.25 * INTERSECTION_TOL;
    constexpr double roundoff = 1.0e-10;
    std::unique_ptr<ON_Brep> sheet(make_box(0, 0, -thickness, 10, 3, 0));
    std::unique_ptr<ON_Brep> ribs(make_box(0.5, 0, 0, 2, 3, 2));
    std::unique_ptr<ON_Brep> crossing(make_box(6, 0, -0.5, 7, 3, 2));
    if (!sheet || !ribs || !crossing)
	return 1;
    ribs->Append(*crossing);
    for (bool reverse : {false, true}) {
	ON_Brep result;
	if (ON_Boolean(&result, reverse ? sheet.get() : ribs.get(),
		reverse ? ribs.get() : sheet.get(), BOOLEAN_UNION) != BREP_BOOLEAN_SUCCESS ||
	    !result.IsValid() || !result.IsSolid() || !result.IsValidTolerancesAndFlags() ||
	    boolean_maximum_trim_gap(result) > roundoff ||
	    !has_mated_edge(result, ON_3dPoint(2, 0, 0), ON_3dPoint(2, 3, 0), roundoff) ||
	    !has_mated_edge(result, ON_3dPoint(6, 0, -thickness), ON_3dPoint(6, 3, -thickness), roundoff)) {
	    bu_log("Thin sheet lost a rib boundary (reverse %d)\n", reverse);
	    return 1;
	}
    }
    return 0;
}


static int
check_cap_overhang()
{
    // Both bottom faces have the same support plane. Only one
    // footprint fits, so dropping both would expose the overhang.
    std::unique_ptr<ON_Brep> base(make_box(0.0, 0.0, -1.0, 10.0, 5.0, 0.0));
    std::unique_ptr<ON_Brep> ribs(make_box(1.0, 0.0, 0.0, 2.0, 5.0, 1.0));
    std::unique_ptr<ON_Brep> overhang(make_box(6.0, -1.0, 0.0, 7.0, 5.0, 1.0));
    if (!base || !ribs || !overhang)
	return 1;
    ribs->Append(*overhang);
    ON_Brep result;
    if (ON_Boolean(&result, ribs.get(), base.get(), BOOLEAN_UNION) != BREP_BOOLEAN_SUCCESS ||
	!result.IsValid() || !result.IsSolid() ||
	!ON_BrepPointInside(ON_3dPoint(6.5, -0.5, 0.5), &result) ||
	ON_BrepPointInside(ON_3dPoint(6.5, -0.5, -0.5), &result)) {
	bu_log("Cap contact lost the underside of an overhanging rib\n");
	return 1;
    }
    return 0;
}


static int
check_partitioned_coplanar_contact()
{
    const ON_3dPoint first_corners[8] = {
	ON_3dPoint(438.0, 530.0, 0.0),
	ON_3dPoint(450.0, 530.0, 1.907348632813e-6),
	ON_3dPoint(450.0, 836.0, 1.907348632813e-6),
	ON_3dPoint(438.0, 836.0, 0.0),
	ON_3dPoint(438.0, 530.0, 84.0),
	ON_3dPoint(450.0, 530.0, 84.0),
	ON_3dPoint(450.0, 836.0, 84.0),
	ON_3dPoint(438.0, 836.0, 84.0)
    };
    const ON_3dPoint second_corners[8] = {
	ON_3dPoint(450.0, 812.0, 0.0),
	ON_3dPoint(588.0, 812.0, 0.0),
	ON_3dPoint(588.0, 836.0, -1.109730237658e-5),
	ON_3dPoint(450.0, 836.0, -1.109730237658e-5),
	ON_3dPoint(450.0, 812.0, 84.0),
	ON_3dPoint(588.0, 812.0, 84.0),
	ON_3dPoint(588.0, 836.0, 84.0),
	ON_3dPoint(450.0, 836.0, 84.0)
    };
    ON_Brep *first = ON_BrepBox(first_corners);
    ON_Brep *second = ON_BrepBox(second_corners);
    if (first == NULL || second == NULL || !first->IsValid() ||
	!first->IsSolid() || !second->IsValid() || !second->IsSolid())
    {
	bu_log("partitioned coplanar contact inputs are invalid\n");
	delete first;
	delete second;
	return 1;
    }

    ON_Brep union_result;
    const int union_status = ON_Boolean(&union_result, first, second,
	BOOLEAN_UNION);
    delete first;
    delete second;
    if (union_status != BREP_BOOLEAN_SUCCESS || !union_result.IsValid() ||
	!union_result.IsSolid() || !union_result.IsValidTolerancesAndFlags())
    {
	bu_log("partitioned coplanar contact union result is invalid\n");
	return 1;
    }

    const ON_3dPoint first_inside(444.0, 700.0, 42.0);
    const ON_3dPoint second_inside(500.0, 820.0, 42.0);
    const ON_3dPoint outside(500.0, 800.0, 42.0);
    if (!ON_BrepPointInside(first_inside, &union_result) ||
	!ON_BrepPointInside(second_inside, &union_result) ||
	ON_BrepPointInside(outside, &union_result))
    {
	bu_log("partitioned coplanar contact union has incorrect containment\n");
	return 1;
    }

    return 0;
}


static int
check_section_crossings()
{
    ON_PlaneSurface plane(ON_xy_plane);
    for (int i = 0; i < 2; ++i) {
	if (!plane.SetExtents(i, ON_Interval(-1.0, 1.0), true))
	    return 1;
    }

    // Quadratic with roots at 1/4 and 3/4, separated in model space
    // by half an intersection tolerance. Two estimates on the left
    // must agree without consuming the crossing on the right.
    const double width = 1.0e-4;
    ON_NurbsCurve edge(3, false, 3, 3);
    if (!edge.MakeClampedUniformKnotVector(1.0) ||
	!edge.SetCV(0, ON_3dPoint(0.0, 0.0, 0.75 * width)) ||
	!edge.SetCV(1, ON_3dPoint(0.5 * width, 0.0, -1.25 * width)) ||
	!edge.SetCV(2, ON_3dPoint(width, 0.0, 0.75 * width)))
	return 1;

    for (double seed : {0.2, 0.3, 0.8}) {
	double t = seed;
	ON_3dPoint uv(width * seed, 0.0, 0.0);
	const double root = seed < 0.5 ? 0.25 : 0.75;
	if (!boolean_edge_crossing(edge, plane, t, uv, ON_ZERO_TOLERANCE) ||
	    edge.PointAt(root).DistanceTo(plane.PointAt(uv.x, uv.y)) > ON_ZERO_TOLERANCE)
	{
	    bu_log("Lost a nearby edge crossing from parameter %g\n", seed);
	    return 1;
	}
    }

    // At the minimum of the quadratic the tangent is parallel to
    // the plane. It provides no evidence for choosing either root.
    double t = 0.5;
    ON_3dPoint uv(t * width, 0.0, 0.0);
    if (boolean_edge_crossing(edge, plane, t, uv, ON_ZERO_TOLERANCE)) {
	bu_log("Accepted an ambiguous edge crossing\n");
	return 1;
    }
    return 0;
}


// Opposite seam parameters lift to identical endpoints. Check the
// interiors too, since moving one control point may leave both ends
// correct while the last span takes a detour around the surface.
static int
check_cap_chart()
{
    ON_Brep solid;
    ON_NurbsSurface shell;
    const ON_Sphere sphere(ON_3dPoint::Origin, 10.0);
    if (!sphere.GetNurbForm(shell) || !shell.SetDomain(0, -4.0, 4.0) ||
	!shell.SetDomain(1, -1.0, 1.0) || !solid.NewFace(shell))
	return 1;

    const ON_BrepFace &face = solid.m_F[0];
    const ON_Interval u = shell.Domain(0);
    const double west = u.ParameterAt(0.875), east = u.ParameterAt(0.125);
    const double low = -0.5, high = 0.5;
    std::vector<std::unique_ptr<ON_Curve>> boundary;
    const auto line = [&](double x0, double y0, double x1, double y1) {
	boundary.emplace_back(new ON_LineCurve(ON_2dPoint(x0, y0), ON_2dPoint(x1, y1)));
    };
    line(west, low, u.Max(), low);
    line(u.Min(), low, east, low);
    line(east, low, east, high);
    line(east, high, u.Min(), high);
    line(u.Max(), high, west, high);
    line(west, high, west, low);
    std::vector<std::unique_ptr<ON_Curve>> original;
    for (const auto &curve : boundary)
	original.emplace_back(curve->DuplicateCurve());
    std::unique_ptr<ON_Brep> chart;
    if (!boolean_cap_chart(face, boundary, chart) || !chart || !chart->IsSolid() ||
	face.SurfaceOf()->Domain(0) != u)
	return 1;

    const ON_Surface *shifted = chart->m_F[0].SurfaceOf();
    for (size_t i = 0; i < boundary.size(); ++i) {
	const ON_Curve &curve = *boundary[i];
	const auto &next = boundary[(i + 1) % boundary.size()];
	if (curve.PointAtEnd().DistanceTo(next->PointAtStart()) > ON_ZERO_TOLERANCE)
	    return 1;
	for (double fraction : {0.0, 0.5, 1.0}) {
	    const double t = curve.Domain().ParameterAt(fraction);
	    const ON_3dPoint p = original[i]->PointAt(t), q = curve.PointAt(t);
	    if (!shifted->Domain(0).Includes(q.x) ||
		    shell.PointAt(p.x, p.y).DistanceTo(shifted->PointAt(q.x, q.y)) > ON_ZERO_TOLERANCE)
		return 1;
	}
    }

    // A full turn has no unused interval in which to place a seam.
    chart.reset();
    boundary.clear();
    line(u.Min(), low, u.Max(), low);
    return boolean_cap_chart(face, boundary, chart) ? 1 : 0;
}


static int
check_trim_projection()
{
    // Force more than one tree node, then jump between the two parallel
    // sides. A tie must resolve to the first side even after a query on
    // the return leg.
    const int length = ON_RTree_MAX_NODE_COUNT + 1;
    ON_Polyline points;
    for (int x = 0; x <= length; ++x)
	points.Append(ON_3dPoint(x, 0.0, 0.0));
    for (int x = length; x >= 0; --x)
	points.Append(ON_3dPoint(x, 2.0, 0.0));
    const ON_PolylineCurve trim(points);
    BooleanCurveProjection search(trim);
    for (double x : {0.5, double(length), -1.0, length + 1.0}) {
	for (double y : {0.25, 1.75, 1.0, 2.0, 0.0}) {
	    const ON_3dPoint target(x, y, 0.0);
	    ON_3dPoint hit;
	    if (!search.ClosestPoint(target, hit) ||
		!NEAR_EQUAL(target.DistanceTo(hit),
		    target.DistanceTo(points.ClosestPointTo(target)), ON_ZERO_TOLERANCE) ||
		(EQUAL(y, 1.0) && x < length - 1 && !ZERO(hit.y)))
	    {
		bu_log("Incorrect trim projection at (%g, %g)\n", x, y);
		return 1;
	    }
	}
    }
    return 0;
}


static int
check_model_projection()
{
    // A short parameter interval can cover an entire 3-D excursion.
    // A uniform scan of the NURBS form misses both legs and selects
    // a bracket on the base of the curve instead.
    ON_3dPointArray points;
    ON_SimpleArray<double> knots;
    const auto append = [&](double t, double x, double z) {
	points.Append(ON_3dPoint(x, 0.0, z));
	knots.Append(t);
    };
    append(0.0, -2.0, 0.0);
    append(0.1, 0.0, 0.0);
    append(0.51, 1.0, 0.0);
    append(0.51001, 0.0, 2.0);
    append(0.51002, 2.0, 0.0);
    append(1.0, 3.0, 0.0);
    const ON_PolylineCurve model(points, knots);
    ON_NurbsCurve nurbs;
    if (!model.GetNurbForm(nurbs))
	return 1;
    ON_CurveProxy part(&nurbs, ON_Interval(knots[1], knots[4]));
    if (!part.Reverse())
	return 1;
    const ON_Curve *curves[] = {&model, &nurbs, &part};
    for (const ON_Curve *curve : curves) {
	BooleanCurveProjection projection(*curve);
	for (const ON_3dPoint &p : {points[3], points[1], points[2], points[3]}) {
	    ON_3dPoint hit;
	    if (!projection.ClosestPoint(p, hit) || hit.DistanceTo(p) > ON_ZERO_TOLERANCE) {
		bu_log("Missed a short span of the model polyline in %s\n",
		    curve->ClassId()->ClassName());
		return 1;
	    }
	}
    }
    // A B-Rep edge can reference only part of a longer model curve.
    BooleanCurveProjection projection(part);
    ON_3dPoint hit;
    if (!projection.ClosestPoint(points[0], hit) || hit.DistanceTo(points[1]) > ON_ZERO_TOLERANCE) {
	bu_log("Projected beyond the end of a trimmed model polyline\n");
	return 1;
    }
    return 0;
}


static int
check_bracket_projection()
{
    // Jump across the seam and revisit a tie after using different
    // hints. Refine on the rational curve even for on-curve targets
    // that lie between two chord samples.
    const double radius = 4.0;
    ON_NurbsCurve circle;
    if (!ON_Circle(ON_3dPoint::Origin, radius).GetNurbForm(circle) ||
	!circle.SetDomain(-2.0, 6.0))
	return 1;
    const ON_Interval quadrant(-2.0, 0.0);
    ON_CurveProxy arc(&circle, quadrant);
    if (!arc.Reverse())
	return 1;
    const ON_Curve *curves[] = {&circle, &arc};
    for (const ON_Curve *curve : curves) {
	ON_NurbsCurve reference;
	if (!curve->GetNurbForm(reference))
	    return 1;
	BooleanCurveProjection projection(*curve);
	for (double fraction : {0.99, 0.01, 0.5, 0.0, 0.25, 0.75}) {
	    const ON_3dPoint p = circle.PointAt(circle.Domain().ParameterAt(fraction));
	    for (const auto &target : {p, p + ON_3dVector::ZAxis, ON_3dPoint::Origin}) {
		ON_3dPoint result;
		double t;
		if (!ON_NurbsCurve_GetClosestPoint(&t, &reference, target) ||
		    !projection.ClosestPoint(target, result) || result != reference.PointAt(t))
		{
		    bu_log("Indexed and exhaustive curve projections differ\n");
		    return 1;
		}
	    }
	}
    }

    // A bounded search must return the closest parameter even when
    // the distance limit excludes that point.
    const ON_3dPoint opposite(-radius, 0.0, 0.0);
    double t = ON_UNSET_VALUE;
    if (ON_NurbsCurve_GetClosestPoint(&t, &circle, opposite, radius, &quadrant) ||
	!EQUAL(t, quadrant.Max()))
	return 1;
    return 0;
}


static int
check_trim_overlap()
{
    // An internal run of sub-tolerance segments is longer than the
    // tolerance as a whole. Its knots are not Boolean vertices.
    const double tolerance = 1.0e-4;
    const double step = 0.75 * tolerance;
    ON_3dPointArray points;
    ON_SimpleArray<double> knots;
    for (double x : {0.0, 1.0, 1.0 + step, 1.0 + 2.0 * step, 2.0}) {
	points.Append(ON_3dPoint(x, 0.0, 0.0));
	knots.Append(x);
    }
    const ON_PolylineCurve whole(points, knots);
    ON_PolylineCurve part(whole);
    const ON_Interval retained(0.5, 1.5);
    if (!part.Trim(retained) || !part.Reverse() || !part.SetDomain(2.0, 3.0))
	return 1;

    const ON_Interval forward(0.0, 1.0);
    const ON_Interval backward(0.75, 0.25);
    ON_X_EVENT event;
    if (!boolean_trim_follows_source(part, whole, backward, ON_ZERO_TOLERANCE) ||
	!boolean_polyline_trim_overlap(whole, forward, part, backward,
	    ON_ZERO_TOLERANCE, event) || event.m_type != ON_X_EVENT::ccx_overlap ||
	!EQUAL(event.m_a[0], retained.Min()) || !EQUAL(event.m_a[1], retained.Max()) ||
	!EQUAL(event.m_b[0], part.Domain().Max()) || !EQUAL(event.m_b[1], part.Domain().Min()))
    {
	bu_log("Lost the directed overlap of a split polyline trim\n");
	return 1;
    }
    part.m_pline[2].y += tolerance;
    if (boolean_trim_follows_source(part, whole, backward, ON_ZERO_TOLERANCE) ||
	boolean_polyline_trim_overlap(whole, forward, part, backward,
	    ON_ZERO_TOLERANCE, event))
    {
	bu_log("Accepted a displaced trim with matching ends\n");
	return 1;
    }
    return 0;
}


static int
check_nurbs_trim_overlap()
{
    // The pieces have a common knot coordinate even across reversal.
    // Changing an interior weight keeps the endpoints fixed but moves
    // the arc away from the original trim.
    ON_NurbsCurve whole(2, true, 3, 3);
    if (!whole.MakeClampedUniformKnotVector(1.0) ||
	!whole.SetCV(0, ON_3dPoint(0.0, 0.0, 0.0)) ||
	!whole.SetCV(1, ON_4dPoint(1.0, 1.0, 0.0, 2.0)) ||
	!whole.SetCV(2, ON_3dPoint(1.0, 0.0, 0.0)))
	return 1;

    const ON_Interval span(0.25, 0.75);
    ON_NurbsCurve part(whole);
    if (!part.Trim(span))
	return 1;
    // Reparameterization changes the weights without moving the
    // boundary. A change to the middle weight alone moves the arc.
    ON_NurbsCurve cut(part);
    ON_PlaneSurface plane(ON_xy_plane);
    ON_NurbsSurface curved;
    const ON_Sphere sphere(ON_3dPoint::Origin, 1.0);
    // A cluster of point hits may cover only part of the original
    // section. Compare that part with the reversed trim in its own domain.
    const auto covers_span = [&](const ON_Surface &surface) {
	return boolean_planar_boundary_span(surface, whole, span, cut,
	    cut.Domain(), INTERSECTION_TOL);
    };
    if (!sphere.GetNurbForm(curved) || !cut.Reparameterize(2.0) ||
	!cut.Reverse() || !boolean_planar_boundary_span(plane, cut, part, INTERSECTION_TOL) ||
	!covers_span(plane) || covers_span(curved) ||
	!cut.SetWeight(1, cut.Weight(1) * 2.0) ||
	covers_span(plane) || boolean_planar_boundary_span(plane, cut, part, INTERSECTION_TOL))
    {
	bu_log("Incorrect overlap of a reparameterized boundary span\n");
	return 1;
    }
    const ON_Interval forward = whole.Domain();
    ON_Interval source = span;
    ON_X_EVENT event;
    for (int direction : {1, -1}) {
	if (direction < 0) {
	    if (!part.Reverse())
		return 1;
	    source.Swap();
	}
	if (!boolean_trim_follows_source(part, whole, source, ON_ZERO_TOLERANCE) ||
	    boolean_trim_follows_source(whole, part, forward, ON_ZERO_TOLERANCE))
	    return 1;
	for (bool swap : {false, true}) {
	    const auto &a = swap ? part : whole;
	    const auto &b = swap ? whole : part;
	    if (!boolean_nurbs_trim_overlap(a, swap ? source : forward, b,
		    swap ? forward : source, ON_ZERO_TOLERANCE, event) ||
		event.m_type != ON_X_EVENT::ccx_overlap)
		return 1;
	    for (int end = 0; end < 2; ++end) {
		const int original = swap && direction < 0 ? 1 - end : end;
		const double t = span[original];
		if (!EQUAL(event.m_a[end], swap ? direction * t : t) ||
		    !EQUAL(event.m_b[end], swap ? t : direction * t) ||
		    whole.PointAt(t).DistanceTo(event.m_A[end]) > ON_ZERO_TOLERANCE ||
		    event.m_A[end].DistanceTo(event.m_B[end]) > ON_ZERO_TOLERANCE)
		    return 1;
	    }
	}
    }

    ON_NurbsCurve partial(whole);
    const ON_Interval left(0.0, span.Mid());
    if (!partial.Trim(left) || boolean_nurbs_trim_overlap(partial, left, part,
	    source, ON_ZERO_TOLERANCE, event))
	return 1;

    // The shared prefix must end at the turn in either traversal
    // order, leaving the rest of the longer trim available.
    const auto check_return = [&](ON_NurbsCurve arrival, ON_NurbsCurve departure, bool expected) {
	if (!arrival.Reverse() || boolean_trim_return(arrival, departure,
		ON_ZERO_TOLERANCE, ON_ZERO_TOLERANCE) != expected)
	    return false;
	return !expected || (arrival.Domain() == left && departure.Domain() == left);
    };
    if (!check_return(whole, partial, true) || !check_return(partial, whole, true) ||
	!check_return(whole, whole, false) || !partial.SetWeight(1, partial.Weight(1) * 2.0) ||
	!check_return(whole, partial, false))
    {
	bu_log("Incorrect partial retrace of a rational trim\n");
	return 1;
    }
    if (!part.SetWeight(1, part.Weight(1) * 2.0) ||
	boolean_trim_follows_source(part, whole, source, ON_ZERO_TOLERANCE) ||
	boolean_nurbs_trim_overlap(whole, forward, part, source,
	    ON_ZERO_TOLERANCE, event))
    {
	bu_log("Accepted a modified spline as an unchanged source trim.\n");
	return 1;
    }
    return 0;
}


// A 0.0001-wide UV cut leaves an unused piece of length 5e-11,
// too short for ON_LineCurve::Split to construct.
static int
check_short_line_remainder()
{
    const double width = 1.0e-4;
    const double tail = 5.0e-7;
    const ON_Interval domain(0.0, 1.0);
    ON_LineCurve line(ON_2dPoint(0.0, 0.0), ON_2dPoint(width, 0.0));
    if (!line.SetDomain(domain.Min(), domain.Max()))
	return 1;
    // Snapping this short line to the knot moves it by less than
    // the point tolerance. The same parameter on a longer line
    // is a distinct hit at the same resolution.
    const double near_start = ON_SQRT_EPSILON / 2.0;
    const ON_Interval spans[] = {
	ON_Interval(tail, domain.Max()), ON_Interval(domain.Min(), 1.0 - tail),
	ON_Interval(near_start, domain.Max())
    };
    for (const auto &span : spans) {
	try {
	    std::unique_ptr<ON_Curve> part(boolean_section_interval(&line, span.Min(), span.Max(),
		ON_ZERO_TOLERANCE));
	    const ON_Interval expected = EQUAL(span.Min(), near_start) ? domain : span;
	    if (part && part->IsValid() && part->Dimension() == line.Dimension() &&
		part->Domain() == expected &&
		part->PointAtStart().DistanceTo(line.PointAt(expected.Min())) <= ON_ZERO_TOLERANCE &&
		part->PointAtEnd().DistanceTo(line.PointAt(expected.Max())) <= ON_ZERO_TOLERANCE)
		continue;
	} catch (const InvalidInterval &error) {
	    bu_log("%s", error.what());
	}
	bu_log("Unable to retain the specified line interval.\n");
	return 1;
    }
    const ON_LineCurve edge(ON_2dPoint(0, 0), ON_2dPoint(1, 0));
    const ON_Interval interior(near_start, 1.0 - near_start);
    std::unique_ptr<ON_Curve> part(boolean_section_interval(&edge, interior.Min(),
	interior.Max(), ON_ZERO_TOLERANCE));
    if (!part || part->Domain() != interior ||
	part->PointAtStart().DistanceTo(edge.PointAt(interior.Min())) > ON_ZERO_TOLERANCE ||
	part->PointAtEnd().DistanceTo(edge.PointAt(interior.Max())) > ON_ZERO_TOLERANCE)
    {
	bu_log("A line section snapped past distinct boundary hits.\n");
	return 1;
    }
    return 0;
}


static int
check_taper_crossing()
{
    // Two sides meet far from the cut. One is a fitted section on
    // the plane. Its endpoints alone cannot distinguish a straight
    // trim from a bow or a fold along the same chord.
    const double width = INTERSECTION_TOL;
    const double tolerance = width / 8.0;
    const ON_2dPoint tip(0, 0), base(1, 0), top(1, width);
    const ON_Line cut(ON_3dPoint(0.5, 0, 0), ON_3dPoint(0.5, width / 2.0, 0));
    const auto check = [&](double x, double offset, bool expected) {
	ON_NurbsCurve side(2, false, 3, 3);
	if (!side.MakeClampedUniformKnotVector(1.0) || !side.SetCV(0, ON_3dPoint(top)) ||
	    !side.SetCV(1, ON_3dPoint(x, x * width + offset, 0)) ||
	    !side.SetCV(2, ON_3dPoint(tip)))
	    return false;
	ON_Brep brep;
	auto &face = brep.NewFace(brep.AddSurface(new ON_PlaneSurface(ON_xy_plane)));
	auto &loop = brep.NewLoop(ON_BrepLoop::outer, face);
	brep.NewTrim(false, loop, brep.AddTrimCurve(new ON_LineCurve(tip, base)));
	brep.NewTrim(false, loop, brep.AddTrimCurve(new ON_LineCurve(base, top)));
	brep.NewTrim(false, loop, brep.AddTrimCurve(side.DuplicateCurve()));
	return boolean_crosses_strip(face, cut, tolerance) == expected;
    };
    return !check(0.5, tolerance / 2.0, true) ||
	!check(0.5, width, false) || !check(1.5, 0.0, false);
}


static int
check_strip_crossing()
{
    const double width = INTERSECTION_TOL / 2.0;
    const double tolerance = width / 4.0;
    std::unique_ptr<ON_Brep> strip(make_box(0, 0, 0, 1, 1, width));
    if (!strip || strip->m_F.Count() == 0)
	return 1;
    const ON_BrepFace &face = strip->m_F[0];
    const ON_BrepLoop *rim = face.OuterLoop();
    if (!rim || rim->TrimCount() != 4)
	return 1;
    const auto midpoint = [&](int i) {
	const ON_BrepTrim &side = *rim->Trim(i);
	return 0.5 * (boolean_lifted_trim_endpoint(side, false) +
	    boolean_lifted_trim_endpoint(side, true));
    };
    const ON_3dPoint a = midpoint(0), b = midpoint(2);
    const ON_3dPoint vertex = boolean_lifted_trim_endpoint(*rim->Trim(0), false);
    // The line just inside a corner touches adjacent sides, even
    // if their indices wrap around the end of the loop.
    return !NEAR_EQUAL(a.DistanceTo(b), width, ON_ZERO_TOLERANCE) ||
	!boolean_crosses_strip(face, ON_Line(a, b), tolerance) ||
	!boolean_crosses_strip(face, ON_Line(b, a), tolerance) ||
	boolean_crosses_strip(face, ON_Line(a, midpoint(3)), tolerance) ||
	boolean_crosses_strip(face, ON_Line(vertex, b), tolerance) ||
	boolean_crosses_strip(face, ON_Line(a, 0.5 * (a + b)), tolerance);
}


static int
check_extended_support()
{
    // The top plane extends slightly past the box on both sides.
    // Only the trims determine where the transverse cut must end.
    const double width = 1000.0;
    std::unique_ptr<ON_Brep> box(make_box(0, 0, 0, width, width, width));
    std::unique_ptr<ON_Brep> tool(make_box(-width, -width, -width,
	    2.0 * width, width / 2.0, 2.0 * width));
    if (!box || !tool)
	return 1;
    ON_Surface *top = box->m_S[box->m_F.Last()->m_si];
    const ON_Interval u = top->Domain(0);
    const double extension = u.Length() * ON_SQRT_EPSILON / 2.0;
    if (!top->Extend(0, ON_Interval(u.Min() - extension, u.Max() + extension)) ||
	!box->IsValid())
	return 1;

    ON_Brep result;
    if (ON_Boolean(&result, box.get(), tool.get(), BOOLEAN_DIFF) != BREP_BOOLEAN_SUCCESS ||
	!result.IsValid() || !result.IsSolid() ||
	boolean_maximum_trim_gap(result) > boolean_coordinate_roundoff_tolerance(result.BoundingBox()))
    {
	bu_log("A planar section extended beyond its trim boundary.\n");
	return 1;
    }
    return 0;
}


static int
check_synchronized_lines()
{
    // On the shorter UV trace a boundary displacement is below point
    // tolerance. The other trace still needs the exact trim contact.
    ON_LineCurve model(ON_3dPoint(0, 0, 0), ON_3dPoint(40, 0, 0));
    ON_LineCurve first(ON_2dPoint(0, 0), ON_2dPoint(40, 0));
    ON_LineCurve second(ON_2dPoint(0, 0), ON_2dPoint(0.125, 0));
    const double gap = ON_ZERO_TOLERANCE / 8.0;
    const ON_Interval span(gap, 1.0 - gap);
    const double refined_tol = INTERSECTION_TOL / 10.0;
    const bool refined = boolean_refined_line_section(&model, &first, &second, refined_tol);
    if (!refined || boolean_refined_line_section(&model, &first, &second, INTERSECTION_TOL))
	return 1;
    ON_NurbsCurve space, trace;
    if (!model.SetDomain(0.0, 1.0) || !first.SetDomain(0.0, 1.0) || !second.SetDomain(0.0, 1.0) ||
	model.GetNurbForm(space) != 1 || second.GetNurbForm(trace) != 1 ||
	!boolean_refined_line_section(&space, &first, &trace, refined_tol))
	return 1;
    const ON_Curve *lines[] = {&model, &first, &second, &space, &trace};
    for (const auto *line : lines) {
	std::unique_ptr<ON_Curve> cut(boolean_resolved_interval(line, span, refined));
	if (!cut || cut->Domain() != span || cut->Dimension() != line->Dimension() ||
	    cut->PointAtStart().DistanceTo(line->PointAt(span.Min())) > ON_ZERO_TOLERANCE ||
	    cut->PointAtEnd().DistanceTo(line->PointAt(span.Max())) > ON_ZERO_TOLERANCE)
	{
	    bu_log("A straight surface intersection lost a trim contact.\n");
	    return 1;
	}
    }
    // A polyline can turn at its interior knot.
    if (!trace.InsertKnot(0.5, 1) || boolean_refined_line_section(&space, &first, &trace, refined_tol))
	return 1;
    return 0;
}


static int
check_section_speed()
{
    // x(t) = 1 - (1-t)^4 - 4t(1-t)^3. The largest speed at the
    // endpoints and middle is 1.5, but at t = 1/3 it is 16/9.
    const int order = 5;
    ON_NurbsCurve curve(2, false, order, order);
    if (!curve.MakeClampedUniformKnotVector(1.0))
	return 1;
    for (int i = 0; i < order; ++i) {
	if (!curve.SetCV(i, ON_3dPoint(i < 2 ? 0.0 : 1.0, 0.5, 0.0)))
	    return 1;
    }
    ON_PlaneSurface plane(ON_xy_plane);
    const double width = 1000.0;
    if (!plane.SetExtents(0, ON_Interval(0.0, width)) ||
	!plane.SetExtents(1, ON_Interval(0.0, 1.0)) ||
	!plane.SetDomain(0, 0.0, 1.0) || !plane.SetDomain(1, 0.0, 1.0))
	return 1;

    const double estimate = INTERSECTION_TOL / (1.5 * width);
    const auto close = [&](double t, double dt) {
	return boolean_section_parameters_close(curve, &plane, t, t + dt,
	    estimate, INTERSECTION_TOL);
    };
    const double step = 0.9 * estimate;
    if (close(1.0 / 3.0, step) || !close(0.5, step) || !close(0.5, 0.0))
	return 1;
    return 0;
}


static int
check_input_coverage()
{
    // The seam is split on only one bank. Its interior gaps must
    // survive subdivision regardless of the order of the pieces.
    const BooleanInputSpan full{{1.0, 0.0}, false, false};
    const BooleanInputSpan start{{0.0, 0.25}, false, true};
    const BooleanInputSpan end{{0.75, 1.0}, true, false};
    const BooleanInputSpan middle{{0.25, 0.75}, false, false};
    if (!boolean_partial_input_coverage({end, full, start}) ||
	!boolean_partial_input_coverage({full, start}) ||
	boolean_partial_input_coverage({start, middle, end, full}) ||
	boolean_partial_input_coverage({start, end}) ||
	boolean_partial_input_coverage({full, start, start}) ||
	boolean_partial_input_coverage({start, {{0.0, 1.0}, false, false}}) ||
	boolean_partial_input_coverage({full, {{0.0, 0.25}, true, false}}) ||
	boolean_partial_input_coverage({full, {{BOOLEAN_SPAN_ROUNDOFF, 1.0}, true, false}})) {
	bu_log("Unexpected source-edge interval ownership\n");
	return 1;
    }
    return 0;
}


static int
check_subresolution_line_intervals()
{
    // A failed short-line extraction must not leave two graph nodes
    // disconnected.  The spline form retains the same line and parameter.
    const double length = ON_ZERO_TOLERANCE / 8.0;
    const double origin = 639.0;
    const double roundoff = 4.0 * ON_EPSILON * (origin + 1.0);
    // The same short UV span can resolve above the model tolerance.
    ON_PlaneSurface plane(ON_xy_plane);
    const double scale = 16.0 * INTERSECTION_TOL / length;
    if (!plane.SetExtents(0, ON_Interval(0.0, scale), true) ||
	!plane.SetDomain(0, origin, origin + 1.0))
	return 1;
    const ON_Interval domains[] = {
	ON_Interval(0.0, 1.0), ON_Interval(-0.02, 0.0), ON_Interval(-7.5, 2.5)
    };
    for (int dimension : {2, 3}) {
	for (const auto &domain : domains) {
	    ON_LineCurve line(ON_3dPoint(origin, 0.0, 0.0), ON_3dPoint(origin + 1.0, 0.0, 0.0));
	    if (!line.ChangeDimension(dimension) || !line.SetDomain(domain.Min(), domain.Max()))
		return 1;
	    for (double start : {0.0, 0.5, 1.0 - length}) {
		const ON_Interval span(domain.ParameterAt(start), domain.ParameterAt(start + length));
		const auto check = [&](const ON_Surface *surface) {
		    std::unique_ptr<ON_Curve> part(boolean_arrangement_interval(&line, span, surface,
			INTERSECTION_TOL));
		    if (!part || !part->IsValid() || part->Domain() != span || part->Dimension() != dimension ||
			part->PointAtStart().DistanceTo(part->PointAtEnd()) <= roundoff)
			return false;
		    for (double t : {span.Min(), span.Mid(), span.Max()}) {
			if (part->PointAt(t).DistanceTo(line.PointAt(t)) > roundoff)
			    return false;
		    }
		    return true;
		};
		try {
		    if (!check(nullptr) || (dimension == 2 && !check(&plane)))
			return 1;
		} catch (const InvalidInterval &error) {
		    bu_log("Unable to retain a short graph interval: %s", error.what());
		    return 1;
		}
	    }
	}
    }
    return 0;
}


static int
check_short_section_intervals()
{
    // The model curve and its pullbacks can all have a resolved end
    // interval shorter than the knot snapping threshold used by Split.
    const double tail = ON_SQRT_EPSILON / 2.0;
    // Two interior arrangement nodes can be this close as well.
    // Splitting at the first creates an end knot beside the second.
    const ON_Interval spans[] = {
	ON_Interval(0.0, tail), ON_Interval(1.0 - tail, 1.0),
	ON_Interval(0.5, 0.5 + tail), ON_Interval(tail, 1.0 - tail),
	ON_Interval(tail, 1.0), ON_Interval(0.0, 1.0 - tail)
    };
    const int order = 5;
    // The trim advances linearly in U. Scale its plane so each
    // end interval spans twice the model tolerance along that axis.
    ON_PlaneSurface plane(ON_xy_plane);
    const double extent = order - 1;
    const double width = 2.0 * INTERSECTION_TOL / tail;
    if (!plane.SetExtents(0, ON_Interval(0.0, width)) ||
	!plane.SetDomain(0, 0.0, extent) ||
	!plane.SetExtents(1, ON_Interval(0.0, extent * extent), true))
	return 1;

    const auto check = [&](const ON_Curve &curve) {
	for (const ON_Interval &span : spans) {
	    try {
		// Both pieces must agree on the split. Even when the
		// short piece is correct the longer one can snap back.
		std::unique_ptr<ON_Curve> part;
		if (curve.Dimension() == 2)
		    part.reset(boolean_arrangement_interval(&curve, span, &plane, INTERSECTION_TOL));
		else if (span.Length() > tail)
		    part.reset(boolean_section_interval(&curve, span.Min(), span.Max(), ON_ZERO_TOLERANCE));
		else if (span.Includes(curve.Domain().Mid()))
		    part.reset(boolean_arrangement_interval(&curve, span, nullptr, INTERSECTION_TOL));
		else
		    part.reset(boolean_resolved_interval(&curve, span, false));
		if (!part || !part->IsValid() || part->Dimension() != curve.Dimension() ||
		    part->Domain() != span)
		    return 1;
		for (double t : {span.Min(), span.Mid(), span.Max()}) {
		    if (part->PointAt(t).DistanceTo(curve.PointAt(t)) > ON_ZERO_TOLERANCE)
			return 1;
		}
	    } catch (const InvalidInterval &error) {
		bu_log("Unable to retain a resolved section: %s", error.what());
		return 1;
	    }
	}
	return 0;
    };

    // Straight trims carry the same nodes as curved trims. Include
    // their complementary long pieces in the domain and locus checks.
    ON_LineCurve line(ON_2dPoint(0.0, 0.0), ON_2dPoint(extent, extent * extent));
    if (!line.SetDomain(0.0, 1.0) || check(line))
	return 1;
    for (int dimension : {2, 3}) {
	ON_NurbsCurve curve(dimension, false, order, order);
	if (!curve.MakeClampedUniformKnotVector(1.0))
	    return 1;
	for (int i = 0; i < order; ++i) {
	    if (!curve.SetCV(i, ON_3dPoint(i, i * i, i)))
		return 1;
	}
	if (check(curve))
	    return 1;
    }
    return 0;
}


static int
check_section_overlap_end()
{
    // The same partition can be traversed in either direction. An
    // overlap beyond one joint is evidence only for that joint.
    const ON_Interval part(1.0, 2.0);
    const double tolerance = ON_SQRT_EPSILON;
    const ON_Interval before(0.0, part.Min() - tolerance / 2.0);
    const ON_Interval after(part.Max() + tolerance / 2.0, 3.0);
    const ON_Interval crossing(part.Mid(), after.Max());
    if (boolean_section_overlap_end(part, part.Min(), {after}, tolerance) != 1 ||
	boolean_section_overlap_end(part, part.Max(), {before}, tolerance) != 0 ||
	boolean_section_overlap_end(part, part.Min(), {before}, tolerance) >= 0 ||
	boolean_section_overlap_end(part, part.Mid(), {after}, tolerance) >= 0 ||
	boolean_section_overlap_end(part, part.Min(), {after, crossing}, tolerance) >= 0)
    {
	bu_log("Incorrect boundary incidence at a section joint.\n");
	return 1;
    }
    return 0;
}


static int
check_rim_hit()
{
    // A long parameter interval can cover very little of a trim.
    const double tolerance = ON_SQRT_EPSILON;
    const ON_3dPoint hit(0.0, 0.0, 0.0);
    ON_LineCurve line(hit, ON_3dPoint(1.0, 0.0, 0.0));
    const double step = 2.0 * tolerance;
    if (!line.SetDomain(0.0, 4.0) ||
	!boolean_same_rim_hit(line, 0.0, step, hit, tolerance) ||
	!boolean_same_rim_hit(line, step, 0.0, hit, tolerance) ||
	boolean_same_rim_hit(line, 0.0, line.Domain().Mid(), hit, tolerance))
	return 1;

    // A split through the middle of a straight span can report two
    // adjacent doubles. The interval need not form a valid curve.
    ON_3dPointArray points;
    points.Append(hit);
    points.Append(line.PointAtEnd());
    points.Append(hit);
    const ON_PolylineCurve path(points);
    const ON_Curve *rims[] = {&line, &path};
    for (const ON_Curve *rim : rims) {
	const double t = rim->Domain().ParameterAt(0.25);
	const double next = std::nextafter(t, rim->Domain().Max());
	if (!boolean_same_rim_hit(*rim, t, next, rim->PointAt(t), tolerance))
	    return 1;
    }
    if (boolean_same_rim_hit(path, path.Domain().Min(), path.Domain().Max(), hit, tolerance))
	return 1;

    // Conversely, equal endpoints and a short parameter interval
    // cannot establish identity if the rim leaves the hit and returns.
    ON_NurbsCurve bend(2, false, 3, 3);
    if (!bend.MakeClampedUniformKnotVector(tolerance / 2.0) ||
	!bend.SetCV(0, hit) || !bend.SetCV(1, ON_3dPoint(1.0, 0.0, 0.0)) ||
	!bend.SetCV(2, hit) || !bend.IsValid() ||
	boolean_same_rim_hit(bend, bend.Domain().Min(), bend.Domain().Max(), hit, tolerance))
	return 1;
    return 0;
}


static int
check_section_joint()
{
    // Both ends lie at the joint. Only the short end intervals are
    // confined there. The positive weight at the middle control also
    // exercises subdivision in homogeneous coordinates.
    const ON_3dPoint joint(0.0, 0.0, 0.0);
    ON_NurbsCurve bend(2, true, 3, 3);
    if (!bend.MakeClampedUniformKnotVector(1.0) ||
	!bend.SetCV(0, joint) ||
	!bend.SetCV(1, ON_4dPoint(1.0, 0.0, 0.0, 2.0)) ||
	!bend.SetCV(2, joint))
	return 1;

    const double end = ON_ZERO_TOLERANCE / 4.0;
    if (!boolean_section_at_joint(bend, ON_Interval(0.0, end), joint) ||
	!boolean_section_at_joint(bend, ON_Interval(1.0 - end, 1.0), joint) ||
	boolean_section_at_joint(bend, bend.Domain(), joint))
    {
	bu_log("Incorrect bound on the end of a curved section.\n");
	return 1;
    }
    // A hit on the joint itself identifies the end of the retained
    // piece. A distinct boundary point in the same UV ball cannot.
    const double tolerance = ON_SQRT_EPSILON;
    const ON_Interval tail(0.0, tolerance / 4.0);
    const ON_3dPoint nearby = bend.PointAt(tail.Max());
    if (boolean_section_at_joint(bend, tail, joint) ||
	boolean_section_at_joint(bend, tail, joint, &nearby, tolerance) ||
	!boolean_section_at_joint(bend, tail, joint, &joint, tolerance) ||
	boolean_section_at_joint(bend, bend.Domain(), joint, &joint, tolerance))
    {
	bu_log("Incorrect boundary hit classification at a curved joint.\n");
	return 1;
    }
    return 0;
}


static int
check_section_return()
{
    const ON_3dPoint tip(10.0, 0.0, 0.0);
    const ON_3dPoint joint(9.96, 0.0, 0.0);
    ON_LineCurve section(ON_3dPoint::Origin, tip);
    const ON_LineCurve mate(ON_3dPoint::Origin, joint);
    const ON_LineCurve back(tip, joint);
    // The source parameter is neither a length nor a unit fraction.
    if (!section.SetDomain(11.0, 16.0))
	return 1;
    const double cut = section.Domain().ParameterAt(joint.x / tip.x);
    const ON_Interval kept(section.Domain().Min(), cut);
    const ON_Interval tail(section.Domain().Max(), cut);
    if (!boolean_matches_section_span(section, kept, mate, INTERSECTION_TOL) ||
	!boolean_matches_section_span(section, tail, back, INTERSECTION_TOL) ||
	boolean_matches_section_span(section, section.Domain(), mate, INTERSECTION_TOL) ||
	boolean_matches_section_span(section, ON_Interval(cut, tail[0]), back, INTERSECTION_TOL)) {
	bu_log("Incorrect interval or direction for a returning section.\n");
	return 1;
    }

    // A control point four tolerances away places the midpoint of
    // this quadratic two tolerances off the otherwise identical return.
    ON_NurbsCurve lens(3, false, 3, 3);
    if (!lens.MakeClampedUniformKnotVector() || !lens.SetCV(0, tip) ||
	!lens.SetCV(1, ON_3dPoint((tip.x + joint.x) / 2.0, 4.0 * INTERSECTION_TOL, 0.0)) ||
	!lens.SetCV(2, joint) || !lens.IsValid() ||
	boolean_matches_section_span(section, tail, lens, INTERSECTION_TOL)) {
	bu_log("A bowed return must preserve the material between its endpoints.\n");
	return 1;
    }
    return 0;
}


static int
check_section_partition()
{
    // The two faces traverse a line in opposite directions.  One has a
    // second, very close cut.  Even a sub-tolerance strip needs two edges.
    const ON_LineCurve model(ON_3dPoint::Origin, ON_3dPoint(10.0, 0.0, 0.0));
    const double tolerance = 1.0e-4;
    const double fraction = 0.1;
    const double half_gap = tolerance / (2.0 * model.m_line.Length());
    const double first = 0.3;
    const double second = first + half_gap;
    const ON_Interval forward(0.0, 1.0);
    const ON_Interval backward(1.0, 0.0);
    BooleanSectionPartition section;
    section.Add(0, ON_Interval(0.0, first));
    section.Add(0, ON_Interval(first, second));
    section.Add(0, ON_Interval(second, 1.0));
    section.Add(1, backward);
    section.Resolve(model, tolerance, fraction);
    const std::vector<double> expected = {1.0, second, first, 0.0};
    if (section.Contested() || section.Parameters(backward) != expected) {
	bu_log("Reversing a section lost a close pair of cuts\n");
	return 1;
    }

    // One more piece on the first face traverses just the short strip
    // in reverse. The two sides now account for three incident trims.
    section.Add(0, ON_Interval(second, first));
    section.Resolve(model, tolerance, fraction);
    if (!section.Contested()) {
	bu_log("Shared section lost a third use between close cuts\n");
	return 1;
    }

    // Independent evaluations of one isolated vertex differ slightly.
    // Its two trims must use exactly the same model parameter.
    BooleanSectionPartition isolated;
    isolated.Add(0, ON_Interval(half_gap, first));
    isolated.Add(1, ON_Interval(1.0, second));
    isolated.Resolve(model, tolerance, fraction);
    const auto left = isolated.Parameters(ON_Interval(half_gap, first));
    const auto right = isolated.Parameters(ON_Interval(1.0, second));
    if (left.size() != 2 || right.size() != 2 || !ZERO(left.front()) ||
	!EQUAL(left.back(), right.back()) || left.back() < first || left.back() > second)
    {
	bu_log("Opposite faces disagree on a shared section vertex\n");
	return 1;
    }
    BooleanSectionPartition rim;
    rim.Add(1, backward);
    rim.Resolve(model, tolerance, fraction);
    if (rim.MissingSide() != 0) {
	bu_log("No mate requested for a complete unpaired section\n");
	return 1;
    }
    rim.Add(0, forward);
    rim.Resolve(model, tolerance, fraction);
    if (rim.MissingSide() >= 0) {
	bu_log("A paired section cannot replace a rim\n");
	return 1;
    }

    BooleanSectionPartition partial;
    partial.Add(0, forward);
    partial.Add(1, ON_Interval(first, second));
    partial.Resolve(model, tolerance, fraction);
    if (partial.MissingSide() >= 0 || partial.Parameters(forward).size() != 2) {
	bu_log("Partial coverage produced unmatched section edges\n");
	return 1;
    }

    // One face stops just short of the end of a shared cut. The
    // other continues to a different neighbor. Only the refined
    // intersection can distinguish the two terminal vertices.
    BooleanSectionPartition terminal;
    const double stop = 1.0 - half_gap;
    const ON_Interval shorter(0.0, stop);
    terminal.Add(0, backward);
    terminal.Add(1, shorter);
    terminal.Resolve(model, tolerance, fraction);
    if (terminal.Parameters(shorter) != std::vector<double>{0.0, 1.0})
	return 1;
    terminal.Resolve(model, tolerance * fraction, fraction);
    if (terminal.Parameters(backward, true) != std::vector<double>{1.0, stop, 0.0} ||
	terminal.Parameters(shorter, true) != std::vector<double>{0.0, stop}) {
	bu_log("A refined section lost a change of neighbor near its endpoint\n");
	return 1;
    }
    return 0;
}


// A valid, tolerance-bearing vertex can be sewn onto a neighboring
// curve while an incident model edge and trim retain their old end.
// It cannot authorize a precise subdivision merely by sharing a name.
static int
check_resolved_partition_vertex()
{
    const double precision = INTERSECTION_TOL;
    const ON_3dVector displacement(BN_TOL_DIST, BN_TOL_DIST, BN_TOL_DIST);
    for (int side : { 0, 1 }) {
	for (bool last : { false, true }) {
	    std::unique_ptr<ON_Brep> box(make_box(0, 0, 0, 1, 1, 1));
	    if (!box || !box->IsValid())
		return 1;
	    ON_BrepEdge &edge = box->m_E[0];
	    const ON_BrepTrim &trim = *edge.Trim(side);
	    ON_BrepVertex &vertex = *trim.Vertex(last);
	    const ON_3dPoint point = vertex.Point();
	    if (!boolean_resolved_trim_vertex(trim, last, precision)
	        || !boolean_resolved_trim_vertex(trim, !last, precision))
		return 1;

	    vertex.SetPoint(point + displacement);
	    vertex.m_tolerance = 2.0 * displacement.Length();
	    if (!box->IsValid()) {
		bu_log("A displaced partition vertex is outside its assigned tolerance\n");
		return 1;
	    }
	    if (boolean_resolved_trim_vertex(trim, last, precision)
	        || !boolean_resolved_trim_vertex(trim, !last, precision)) {
		bu_log("A sewn vertex was accepted as an exact partition witness\n");
		return 1;
	    }
	    const auto cut = boolean_common_trim_endpoint(trim, last, precision);
	    if (!cut.IsValid() || cut.DistanceTo(point) > ON_ZERO_TOLERANCE) {
		bu_log("The two incident edges lost their common endpoint\n");
		return 1;
	    }
	    vertex.SetPoint(point);
	    vertex.m_tolerance = 0.0;

	    const int next = last ? box->NextTrim(trim.m_trim_index) : box->PrevTrim(trim.m_trim_index);
	    if (next < 0)
		return 1;
	    const ON_BrepTrim *incident[] = {&trim, &box->m_T[next]};
	    for (const ON_BrepTrim *side_trim : incident) {
		const auto *side_edge = side_trim->Edge();
		const bool model_end = side_edge->m_vi[1] == vertex.m_vertex_index;
		ON_Curve *model = box->m_C3[side_edge->m_c3i];
		const auto move_end = [&](const ON_3dPoint &target) {
		    return model_end ? model->SetEndPoint(target) : model->SetStartPoint(target);
		};
		if (!move_end(point + displacement) ||
		    boolean_common_trim_endpoint(trim, last, precision).IsValid() ||
		    (side_trim == &trim && boolean_resolved_trim_vertex(trim, last, precision))) {
		    bu_log("A displaced model endpoint authorized a partition\n");
		    return 1;
		}
		if (!move_end(point) || !boolean_resolved_trim_vertex(trim, last, precision))
		    return 1;
	    }

	    ON_Surface *surface = box->m_S[trim.Face()->m_si];
	    if (!surface->Translate(displacement) ||
		boolean_common_trim_endpoint(trim, last, precision).IsValid() ||
		boolean_resolved_trim_vertex(trim, last, precision)) {
		bu_log("A displaced trim lift authorized a partition\n");
		return 1;
	    }
	}
    }
    return 0;
}


static int
check_pending_trim_split()
{
    for (bool pending : {false, true}) {
	ON_Brep brep;
	ON_PlaneSurface upper(ON_Plane::World_xy), lower(ON_Plane::World_xy);
	if (!upper.SetExtents(0, ON_Interval(0.0, 1.0), true) ||
	    !upper.SetExtents(1, ON_Interval(0.0, 1.0), true) ||
	    !lower.SetExtents(0, ON_Interval(0.5, 1.0), true) ||
	    !lower.SetExtents(1, ON_Interval(-1.0, 0.0), true) ||
	    !brep.NewFace(upper) || !brep.NewFace(lower) || !brep.IsValid())
	    return 1;
	const int trim_index = brep.m_F[0].OuterLoop()->Trim(0)->m_trim_index;
	const ON_3dPoint target(0.5, 0.0, 0.0);
	int joint = -1;
	for (int i = 0; i < brep.m_V.Count(); ++i)
	    if (brep.m_V[i].Point().DistanceTo(target) <= ON_ZERO_TOLERANCE)
		joint = i;
	if (joint < 0)
	    return 1;
	const int edge_count = brep.m_E.Count();
	const int trim_count = brep.m_T.Count();
	if (pending)
	    brep.m_E[brep.m_F[1].OuterLoop()->Trim(0)->m_ei].m_tolerance = ON_UNSET_VALUE;
	if (!brep_boolean_split_linear_trim(brep, trim_index, joint) ||
	    brep.m_E.Count() != edge_count + 1 || brep.m_T.Count() != trim_count + 1 ||
	    brep.m_V[joint].EdgeCount() != 4) {
	    bu_log("A pending tolerance prevented a geometric trim split\n");
	    return 1;
	}
	int unset = 0, halves = 0;
	for (int i = 0; i < brep.m_E.Count(); ++i) {
	    const auto &edge = brep.m_E[i];
	    if (edge.m_tolerance < 0.0)
		++unset;
	    const auto *trim = edge.Trim(0);
	    if (trim && trim->FaceIndexOf() == 0 &&
		(edge.PointAtStart().DistanceTo(target) <= ON_ZERO_TOLERANCE ||
		 edge.PointAtEnd().DistanceTo(target) <= ON_ZERO_TOLERANCE))
		++halves;
	}
	if (unset != (pending ? 1 : 0) || halves != 2)
	    return 1;
	// Every edge is an exact line on its supporting plane.
	for (int i = 0; i < brep.m_E.Count(); ++i)
	    if (brep.m_E[i].m_tolerance < 0.0)
		brep.m_E[i].m_tolerance = 0.0;
	if (!brep.IsValid()) {
	    bu_log("A split trim failed final validation after setting tolerances\n");
	    return 1;
	}
    }
    return 0;
}


static int
check_retained_model_curve()
{
    ON_PlaneSurface plane(ON_Plane::World_xy);
    const ON_Interval extent(0.0, 1.0);
    ON_Brep brep;
    if (!plane.SetExtents(0, extent, true) || !plane.SetExtents(1, extent, true) ||
	!brep.NewFace(plane))
	return 1;
    ON_BrepTrim &source = brep.m_T[0];
    ON_BrepEdge &edge = *source.Edge();
    ON_NurbsCurve uv;
    if (source.GetNurbForm(uv) != 1 || !uv.IncreaseDegree(3) ||
	!source.ChangeTrimCurve(brep.AddTrimCurve(uv.DuplicateCurve())))
	return 1;

    // A fitted input edge bows off the plane within its recorded fit.
    // The retained model must keep that bow and its parameter, while
    // a fresh pushup would construct the straight surface image.
    const double fit = 0.00005;
    ON_NurbsCurve model(3, false, 4, 4);
    if (!model.MakeClampedUniformKnotVector(1.0) || !model.SetDomain(-4.0, 6.0))
	return 1;
    for (int i = 0; i < model.CVCount(); ++i) {
	const double t = static_cast<double>(i) / model.Degree();
	if (!model.SetCV(i, ON_3dPoint(t, 0.0, i == 1 || i == 2 ? fit : 0.0)))
	    return 1;
    }
    if (!edge.ChangeEdgeCurve(brep.AddEdgeCurve(model.DuplicateCurve())))
	return 1;
    edge.m_tolerance = fit;
    if (!brep.IsValid())
	return 1;
    for (bool reverse : {false, true}) {
	if ((reverse && !edge.Reverse()) || source.m_bRev3d != reverse || !brep.IsValid())
	    return 1;
	for (const auto &span : {extent, ON_Interval(0.2, 0.8), ON_Interval(0.8, 0.2)}) {
	    ON_Interval range = source.Domain().ParameterAt(span);
	    range.MakeIncreasing();
	    std::unique_ptr<ON_Curve> part(boolean_trim_exact_domain(source, range));
	    if (!part || (span.IsDecreasing() && !part->Reverse()))
		return 1;
	    std::unique_ptr<ON_Curve> kept(brep_boolean_retained_curve(plane, *part, source, span));
	    if (!kept || !kept->IsValid() || kept->Domain() != part->Domain()) {
		bu_log("Unable to retain a source model interval\n");
		return 1;
	    }
	    const int steps = 2 * model.Degree() + 1;
	    for (int i = 0; i <= steps; ++i) {
		const double fraction = static_cast<double>(i) / steps;
		const double t = span.ParameterAt(fraction);
		const ON_3dPoint expected(t, 0.0, 3.0 * fit * t * (1.0 - t));
		if (kept->PointAt(part->Domain().ParameterAt(fraction)).DistanceTo(expected) >
			ON_ZERO_TOLERANCE)
		    return 1;
	    }
	    ON_NurbsCurve changed;
	    ON_3dPoint control;
	    if (part->GetNurbForm(changed) != 1 || !changed.GetCV(1, control))
		return 1;
	    control.y += 0.001;
	    if (!changed.SetCV(1, control))
		return 1;
	    std::unique_ptr<ON_Curve> moved(brep_boolean_retained_curve(plane, changed, source, span));
	    if (moved)
		return 1;
	}
    }
    if (!edge.Reverse() || source.m_bRev3d || !brep.IsValid())
	return 1;

    // A loose edge fit does not authorize retaining a model that
    // no longer reaches the input's topological corner.
    ON_NurbsCurve detached(model);
    if (!detached.SetCV(detached.CVCount() - 1, ON_3dPoint(1.0, 0.0, fit)) ||
	!edge.ChangeEdgeCurve(brep.AddEdgeCurve(detached.DuplicateCurve())))
	return 1;
    edge.m_tolerance = fit;
    std::unique_ptr<ON_Curve> disconnected(brep_boolean_retained_curve(plane, uv, source, extent));

    // When neither representation reaches the vertex, its position
    // alone cannot establish that lifting gives the better boundary.
    ON_BrepVertex &corner = brep.m_V[edge.m_vi[1]];
    const ON_3dPoint original_corner = corner.Point();
    const double original_tolerance = corner.m_tolerance;
    if (disconnected || !corner.SetPoint(ON_3dPoint(1.0, 0.0, fit / 2.0)))
	return 1;
    corner.m_tolerance = fit;
    std::unique_ptr<ON_Curve> uncertain(brep_boolean_retained_curve(plane, uv, source, extent));
    if (!uncertain || !corner.SetPoint(original_corner) ||
	!edge.ChangeEdgeCurve(brep.AddEdgeCurve(model.DuplicateCurve())))
	return 1;
    corner.m_tolerance = original_tolerance;

    const ON_Interval span(0.2, 0.8);
    std::unique_ptr<ON_Curve> part(boolean_trim_exact_domain(source,
	source.Domain().ParameterAt(span)));
    if (!part)
	return 1;
    edge.m_tolerance = 0.0;
    std::unique_ptr<ON_Curve> too_far(brep_boolean_retained_curve(plane, *part, source, span));
    if (too_far)
	return 1;
    edge.m_tolerance = fit;
    // The whole curve still follows the boundary, but its cubic speed
    // makes normalized trim intervals unsuitable for a partial reuse.
    if (!model.SetCV(1, ON_3dPoint(0.0, 0.0, fit)) ||
	!model.SetCV(2, ON_3dPoint(0.0, 0.0, fit)) ||
	!edge.ChangeEdgeCurve(brep.AddEdgeCurve(model.DuplicateCurve())))
	return 1;
    edge.m_tolerance = fit;
    std::unique_ptr<ON_Curve> wrong_interval(brep_boolean_retained_curve(plane, *part, source, span));
    if (wrong_interval)
	return 1;
    // The model is now an exact straight boundary with a slightly
    // different speed. Its coarse stored tolerance must not allow
    // a shifted partial interval when its actual fit is exact.
    const double speed_change = INTERSECTION_TOL;
    for (int i = 0; i < model.CVCount(); ++i) {
	const double t = static_cast<double>(i) / model.Degree();
	const double offset = i == 1 || i == 2 ? speed_change / 3.0 : 0.0;
	if (!model.SetCV(i, ON_3dPoint(t + offset, 0.0, 0.0)))
	    return 1;
    }
    if (!edge.ChangeEdgeCurve(brep.AddEdgeCurve(model.DuplicateCurve())))
	return 1;
    edge.m_tolerance = INTERSECTION_TOL;
    std::unique_ptr<ON_Curve> shifted(brep_boolean_retained_curve(plane, *part, source, span));
    if (shifted)
	return 1;

    // Preserve a whole, unchanged input fit even when it exceeds
    // modeling precision. That fit must not authorize a partial
    // interval or a change in the supporting surface's image.
    const double inherited_fit = 8.0 * BN_TOL_DIST;
    for (int i = 0; i < model.CVCount(); ++i) {
	const double t = static_cast<double>(i) / model.Degree();
	if (!model.SetCV(i, ON_3dPoint(t, 0.0, i == 1 || i == 2 ? inherited_fit : 0.0)))
	    return 1;
    }
    if (!edge.ChangeEdgeCurve(brep.AddEdgeCurve(model.DuplicateCurve())))
	return 1;
    edge.m_tolerance = inherited_fit;
    ON_PlaneSurface moved_plane(plane);
    if (!brep.IsValid() || !moved_plane.Translate(ON_3dVector(0.0, 0.0, BN_TOL_DIST / 2.0)))
	return 1;
    for (bool reverse : {false, true}) {
	if ((reverse && !edge.Reverse()) || !brep.IsValid())
	    return 1;
	std::unique_ptr<ON_Curve> kept(brep_boolean_retained_curve(plane, uv, source, extent));
	std::unique_ptr<ON_Curve> clipped(brep_boolean_retained_curve(plane, *part, source, span));
	std::unique_ptr<ON_Curve> moved(brep_boolean_retained_curve(moved_plane, uv, source, extent));
	if (!kept || kept->Domain() != uv.Domain() ||
	    !brep_curves_coincident(*kept, model, ON_ZERO_TOLERANCE) || clipped || moved) {
	    bu_log("An inherited whole-edge fit was lost or applied to a new fit\n");
	    return 1;
	}
    }

    // A small UV displacement on a compressed chart can change the
    // physical boundary substantially. The unchanged support alone
    // must not authorize reusing a moved trim under the inherited fit.
    if (!source.Face()->SetDomain(1, 0.0, ON_ZERO_TOLERANCE) ||
	!plane.SetDomain(1, 0.0, ON_ZERO_TOLERANCE) || !brep.IsValid())
	return 1;
    ON_NurbsCurve moved_trim(uv);
    ON_3dPoint control;
    if (!moved_trim.GetCV(1, control))
	return 1;
    control.y += ON_ZERO_TOLERANCE / 2.0;
    if (!moved_trim.SetCV(1, control))
	return 1;
    std::unique_ptr<ON_Curve> unchanged(brep_boolean_retained_curve(plane, uv, source, extent));
    std::unique_ptr<ON_Curve> displaced(brep_boolean_retained_curve(plane, moved_trim, source, extent));
    if (!unchanged || displaced) {
	bu_log("A compressed chart changed the inherited-fit preservation decision\n");
	return 1;
    }
    return 0;
}


// An accepted polygonal fit can span a curved patch even when its
// complete pushup fails. Retaining that unchanged input model must
// not depend on reconstructing a replacement curve first.
static int
check_retained_unlifted_curve()
{
    ON_NurbsSurface surface(3, false, 3, 2, 3, 2);
    const double height = 20.0 * BN_TOL_DIST;
    const double fit = 8.0 * BN_TOL_DIST;
    for (int u = 0; u < surface.CVCount(0); ++u) {
	for (int v = 0; v < surface.CVCount(1); ++v) {
	    if (!surface.SetCV(u, v, ON_3dPoint(0.5 * u, v, u == 1 ? height : 0.0)))
		return 1;
	}
    }
    for (int k = 0; k < surface.KnotCount(0); ++k)
	if (!surface.SetKnot(0, k, k < 2 ? 0.0 : 1.0))
	    return 1;
    if (!surface.SetKnot(1, 0, 0.0) || !surface.SetKnot(1, 1, 1.0))
	return 1;

    ON_Brep brep;
    ON_BrepFace *face = brep.NewFace(surface);
    if (!face)
	return 1;
    const ON_3dPoint corners[] = {
	ON_3dPoint(0.25, 0.25, 0.0), ON_3dPoint(0.25, 0.75, 0.0),
	ON_3dPoint(0.75, 0.75, 0.0), ON_3dPoint(0.75, 0.25, 0.0),
	ON_3dPoint(0.25, 0.25, 0.0)
    };
    ON_3dPointArray points, parameters;
    for (const auto &uv : corners) {
	points.Append(surface.PointAt(uv.x, uv.y));
	parameters.Append(uv);
    }
    std::unique_ptr<ON_Curve> boundary(new ON_PolylineCurve(parameters));
    if (!boundary->ChangeDimension(2))
	return 1;
    const int model_index = brep.AddEdgeCurve(new ON_PolylineCurve(points));
    const int parameter_index = brep.AddTrimCurve(boundary.release());
    if (model_index < 0 || parameter_index < 0)
	return 1;
    ON_BrepVertex &vertex = brep.NewVertex(points[0], 0.0);
    ON_BrepEdge &edge = brep.NewEdge(vertex, vertex, model_index, nullptr, fit);
    ON_BrepLoop &loop = brep.NewLoop(ON_BrepLoop::inner, *face);
    ON_BrepTrim &trim = brep.NewTrim(edge, false, loop, parameter_index);
    trim.m_type = ON_BrepTrim::boundary;
    trim.m_iso = ON_Surface::not_iso;
    trim.m_tolerance[0] = trim.m_tolerance[1] = fit;
    if (!brep.IsValid())
	return 1;

    // Check the same geometry in original and enlarged working units.
    const double working_scale = 16.0;
    for (double scale : {1.0, working_scale}) {
	ON_Brep enlarged(brep);
	const auto transform = ON_Xform::ScaleTransformation(ON_3dPoint::Origin, scale);
	if (!enlarged.Transform(transform) || !enlarged.IsValid())
	    return 1;
	ON_BrepTrim &source = enlarged.m_T[trim.m_trim_index];
	const ON_Surface &support = *source.SurfaceOf();
	std::unique_ptr<ON_Surface> copied(support.Duplicate());
	std::unique_ptr<ON_Surface> moved(support.Duplicate());
	std::unique_ptr<ON_Curve> uv(source.DuplicateCurve());
	const ON_Interval extent(0.0, 1.0), span(0.2, 0.8);
	std::unique_ptr<ON_Curve> part(boolean_trim_exact_domain(source, source.Domain().ParameterAt(span)));
	if (!copied || !moved || !uv || !part ||
	    !moved->Translate(ON_3dVector(0.0, 0.0, BN_TOL_DIST / 2.0)))
	    return 1;
	for (bool reverse : {false, true}) {
	    if ((reverse && !source.Edge()->Reverse()) || !enlarged.IsValid())
		return 1;
	    std::unique_ptr<ON_Curve> kept(brep_boolean_retained_curve(*copied, *uv, source, extent));
	    std::unique_ptr<ON_Curve> clipped(brep_boolean_retained_curve(*copied, *part, source, span));
	    std::unique_ptr<ON_Curve> displaced(brep_boolean_retained_curve(*moved, *uv, source, extent));
	    if (!kept || kept->Domain() != uv->Domain() || clipped || displaced) {
		bu_log("An unchanged whole model was lost or its fit applied to a changed interval\n");
		return 1;
	    }
	    const int steps = 2 * points.Count();
	    for (int i = 0; i <= steps; ++i) {
		const double fraction = static_cast<double>(i) / steps;
		const ON_3dPoint expected = source.Edge()->PointAt(source.Edge()->Domain().ParameterAt(
		    source.m_bRev3d ? 1.0 - fraction : fraction));
		if (kept->PointAt(kept->Domain().ParameterAt(fraction)).DistanceTo(expected) > ON_ZERO_TOLERANCE)
		    return 1;
	    }
	}
    }
    return 0;
}


static int
check_short_bilinear_lift()
{
    // The two UV coordinates vary by less than the general pushup
    // tolerance. Fixing either one displaces the endpoints of this
    // short edge, even though the patch admits an algebraic lift.
    const double extent = 3000.0;
    const double corner_offset = 0.0001;
    const ON_2dPoint start(1000.0, 2000.0);
    const ON_2dPoint end = start + ON_2dVector(0.00022, 0.000041);
    for (double translation : {0.0, 15000.0}) {
	for (bool rational : {false, true}) {
	    for (double bend : {0.0, 0.25}) {
		ON_NurbsSurface original(3, rational, 2, 2, 2, 2);
		if (!original.MakeClampedUniformKnotVector(0, extent) ||
		    !original.MakeClampedUniformKnotVector(1, extent))
		    return 1;
		for (int u : {0, 1}) {
		    for (int v : {0, 1}) {
			const double w = rational && u && v ? 1.25 : 1.0;
			const ON_3dPoint p(translation + u * extent + u*v * corner_offset,
			    v * extent, 30.0 + u*v * bend);
			if (!original.SetCV(u, v, ON_4dPoint(w*p.x, w*p.y, w*p.z, w)))
			    return 1;
		    }
		}
		for (bool transpose : {false, true}) {
		    ON_NurbsSurface patch(original);
		    ON_LineCurve line(start, end);
		    if (!line.SetDomain(-7.0, -3.0) ||
			(transpose && (!patch.Transpose() || !line.SwapCoordinates(0, 1))))
			return 1;
		    for (bool reverse : {false, true}) {
			ON_LineCurve trim(line);
			if (reverse && !trim.Reverse())
			    return 1;
			std::unique_ptr<ON_Curve> curve(brep_boolean_lift_curve(&patch, trim));
			if (!curve || !curve->IsValid() || curve->Domain() != trim.Domain())
			    return 1;
			const int steps = 2 * curve->Degree() + 1;
			for (int i = 0; i <= steps; ++i) {
			    const double t = trim.Domain().ParameterAt(static_cast<double>(i) / steps);
			    const ON_3dPoint uv = trim.PointAt(t);
			    const double gap = patch.PointAt(uv.x, uv.y).DistanceTo(curve->PointAt(t));
			    if (gap > ON_ZERO_TOLERANCE) {
				bu_log("Short bilinear lift moved by %g at %g "
				    "(rational %d, bend %g, transpose %d, reverse %d)\n",
				    gap, t, rational, bend, transpose, reverse);
				return 1;
			    }
			}
		    }
		}
	    }
	}
    }
    return 0;
}


// A shortened arc has a small first span followed by a full quadrant.
// Both spans need the same parameterization after lifting through this
// planar, non-affine chart, including the short interval at the seam.
static int
check_bilinear_arc_lift()
{
    const ON_3dPoint corners[2][2] = {
	{ON_3dPoint(14162.01953125, 519.99997305871932, 1063.2429115935377),
	 ON_3dPoint(14162.01953125, 520.0000001715141, 29.999991639629684)},
	{ON_3dPoint(14162.01953125, 840.00024414062511, 1063.2429200955926),
	 ON_3dPoint(14162.01953125, 840.00027112163843, 30.000000000006366)}
    };
    const ON_Interval domains[2] = {
	ON_Interval(-318.99904985606219, 1.0012211910700883),
	ON_Interval(0.00071213998296481337, 1033.2436322355693)
    };
    const ON_3dPoint controls[] = {
	ON_3dPoint(-318.99904982994906, 1032.2436237419056, 0.99999996457779483),
	ON_3dPoint(-318.99903619007563, 1032.243623741907, 0.99999998228889631),
	ON_3dPoint(-318.99902255020226, 1032.2436237419074, 1.0),
	ON_3dPoint(-0.00024332757519635728, 1032.2436322089941, 0.70710678118654746),
	ON_3dPoint(-0.00023499754649947135, 713.24363220899431, 1.0)
    };
    const double knots[] = {-0.50000001511737258, -0.5, -0.2499999999999834};
    for (const auto &shift : {ON_3dVector::ZeroVector, ON_3dVector(-14000.0, -500.0, -30.0)}) {
	ON_NurbsSurface patch(3, false, 2, 2, 2, 2);
	for (int dir : {0, 1})
	    if (!patch.MakeClampedUniformKnotVector(dir, 1.0) ||
		!patch.SetDomain(dir, domains[dir].Min(), domains[dir].Max()))
		return 1;
	for (int u : {0, 1})
	    for (int v : {0, 1})
		if (!patch.SetCV(u, v, corners[u][v] + shift))
		    return 1;
	ON_NurbsCurve arc(2, true, 3, 5);
	for (int i = 0; i < arc.KnotCount(); ++i)
	    if (!arc.SetKnot(i, knots[i / 2]))
		return 1;
	for (int i = 0; i < arc.CVCount(); ++i) {
	    const auto &p = controls[i];
	    if (!arc.SetCV(i, ON_4dPoint(p.x * p.z, p.y * p.z, 0.0, p.z)))
		return 1;
	}
	for (bool transpose : {false, true}) {
	    ON_NurbsSurface surface(patch);
	    ON_NurbsCurve trim(arc);
	    if (transpose && (!surface.Transpose() || !trim.SwapCoordinates(0, 1)))
		return 1;
	    for (bool reverse : {false, true}) {
		ON_NurbsCurve parameter(trim);
		if (reverse && !parameter.Reverse())
		    return 1;
		std::unique_ptr<ON_Curve> lift(brep_boolean_lift_curve(&surface, parameter));
		if (!lift || !lift->IsValid() || lift->Domain() != parameter.Domain()) {
		    bu_log("A multi-span arc could not be lifted on a bilinear patch\n");
		    return 1;
		}
		std::vector<double> spans(parameter.SpanCount() + 1);
		if (!parameter.GetSpanVector(spans.data()))
		    return 1;
		for (size_t i = 1; i < spans.size(); ++i) {
		    const ON_Interval span(spans[i - 1], spans[i]);
		    for (double fraction : {0.0, 0.25, 0.5, 0.75, 1.0}) {
			const double t = span.ParameterAt(fraction);
			const auto uv = parameter.PointAt(t);
			if (surface.PointAt(uv.x, uv.y).DistanceTo(lift->PointAt(t)) > ON_ZERO_TOLERANCE) {
			    bu_log("A multi-span lift lost the arc parameter at %.17g\n", t);
			    return 1;
			}
		    }
		}
	    }
	}
    }
    return 0;
}


// A rational quartic on a quadratic ruled wall exercises both
// homogeneous denominators and the highest supported composition.
static int
check_bezier_lift()
{
    ON_NurbsSurface wall(3, true, 3, 2, 3, 2);
    if (!wall.MakeClampedUniformKnotVector(0, 1.0) ||
	!wall.MakeClampedUniformKnotVector(1, 1.0) ||
	!wall.SetDomain(0, -1.0, 1.0) || !wall.SetDomain(1, 2.0, 3.0))
	return 1;
    for (int j = 0; j < wall.CVCount(1); ++j) {
	const double z = 100.0 * j;
	if (!wall.SetCV(0, j, ON_3dPoint(0, 0, z)) ||
	    !wall.SetCV(1, j, ON_4dPoint(50, 50, 0.5 * z, 0.5)) ||
	    !wall.SetCV(2, j, ON_3dPoint(200, 0, z)))
	    return 1;
    }
    ON_NurbsCurve trim(2, true, 5, 5);
    if (!trim.MakeClampedUniformKnotVector(1.0) || !trim.SetDomain(4.0, 9.0))
	return 1;
    for (int i = 0; i < trim.CVCount(); ++i) {
	const double f = static_cast<double>(i) / trim.Degree();
	const double w = 1.0 + f;
	if (!trim.SetCV(i, ON_4dPoint(w * (2.0 * f - 1.0), w * (2.0 + f*f), 0, w)))
	    return 1;
    }
    const auto matches = [&](const ON_Curve &parameter, int spans, const std::unique_ptr<ON_NurbsCurve> &model) {
	if (!model || model->Domain() != parameter.Domain() || model->SpanCount() != spans)
	    return false;
	// Compare more than twice the degree, including both knots.
	const int steps = 2 * model->Degree() * model->SpanCount();
	for (int i = 0; i <= steps; ++i) {
	    const double t = parameter.Domain().ParameterAt(static_cast<double>(i) / steps);
	    const ON_3dPoint uv = parameter.PointAt(t);
	    if (wall.PointAt(uv.x, uv.y).DistanceTo(model->PointAt(t)) > ON_ZERO_TOLERANCE) {
		bu_log("Bezier lift lost the trim parameter at %g\n", t);
		return false;
	    }
	}
	return true;
    };
    for (int direction = 0; direction < 2; ++direction) {
	if (direction && (!trim.Reverse() || !wall.Transpose() || !trim.SwapCoordinates(0, 1)))
	    return 1;
	if (!matches(trim, trim.SpanCount(), boolean_bezier_lift(wall, trim)))
	    return 1;
    }
    // The reversed trim crosses a patch boundary. Only a matching
    // trim knot allows both arcs to be lifted without extrapolation.
    const double split = trim.Domain().Mid();
    const int controls = 1 + 2 * trim.Degree() * (wall.Degree(0) + wall.Degree(1));
    if (!wall.InsertKnot(1, trim.PointAt(split).y, 1) ||
	boolean_piecewise_trim_lift(wall, trim, controls) ||
	!trim.InsertKnot(split, trim.Degree()) || boolean_bezier_lift(wall, trim) ||
	boolean_piecewise_trim_lift(wall, trim, controls - 1) ||
	!matches(trim, trim.SpanCount(), boolean_piecewise_trim_lift(wall, trim, controls)))
    {
	bu_log("Piecewise trim lift did not respect the patch boundary or control budget.\n");
	return 1;
    }

    // A diagonal line crosses knots in both directions. Include a
    // short first span, as on a clipped rim next to a quadrant.
    if (!wall.InsertKnot(0, 2.5, 1))
	return 1;
    const double start = trim.PointAt(split).y - ON_ZERO_TOLERANCE;
    ON_LineCurve line(ON_2dPoint(3.0, start), ON_2dPoint(2.0, 1.0));
    const int spans = 3;
    const int budget = 1 + spans * (wall.Degree(0) + wall.Degree(1));
    if (!line.SetDomain(4.0, 9.0) || boolean_piecewise_trim_lift(wall, line, budget - 1) ||
	!matches(line, spans, boolean_piecewise_trim_lift(wall, line, budget)) ||
	!line.Reverse() || !matches(line, spans, boolean_piecewise_trim_lift(wall, line, budget)))
    {
	bu_log("Linear trim lift lost a patch crossing or exceeded its control budget.\n");
	return 1;
    }
    return 0;
}


static int
check_revolution_bounds()
{
    // A sloping strip on a cylinder reaches the upper rim only at
    // the far end of the sweep. Keep the interior as well as the two
    // sides, including the span crossing the midpoint.
    const double height = 10.0;
    const ON_Cylinder cylinder(ON_Circle(ON_3dPoint::Origin, height), height);
    for (bool transpose : {false, true}) {
	ON_Brep brep;
	ON_RevSurface *wall = cylinder.RevSurfaceForm();
	if (!wall)
	    return 1;
	ON_BrepFace &face = brep.NewFace(brep.AddSurface(wall));
	if (transpose && !wall->Transpose())
	    return 1;
	ON_BrepLoop &loop = brep.NewLoop(ON_BrepLoop::outer, face);
	const auto uv = [&](double u, double v) {
	    return transpose ? ON_3dPoint(v, u, 0.0) : ON_3dPoint(u, v, 0.0);
	};
	ON_Polyline points;
	for (double u : {0.0, 0.4, 0.6, 1.0})
	    points.Append(uv(u * ON_PI, u * height * 0.8));
	for (double u : {1.0, 0.6, 0.4, 0.0})
	    points.Append(uv(u * ON_PI, (0.2 + u * 0.8) * height));
	points.Append(uv(0.0, 0.0));
	auto *curve = new ON_PolylineCurve(points);
	curve->ChangeDimension(2);
	brep.NewTrim(false, loop, brep.AddTrimCurve(curve));
	if (!brep.SetTrimBoundingBoxes(loop))
	    return 1;
	const BooleanRevolutionBounds bounds(*wall, loop);
	const auto outside = [&](double u, double v) {
	    const ON_3dPoint p = uv(u * ON_PI, v * height);
	    const ON_3dPoint point = wall->PointAt(p.x, p.y);
	    return bounds.separated(ON_BoundingBox(point, point));
	};
	if (!outside(0.0, 1.0) || !outside(1.0, 0.0) ||
	    outside(0.5, 0.5) || outside(0.0, 0.0) || outside(1.0, 1.0)) {
	    bu_log("Incorrect separation of a sloping revolution strip\n");
	    return 1;
	}
    }
    return 0;
}


static int
check_rim_remainder()
{
    // Unequal parameter speeds and an extra knot on the returning
    // section must not move the split on the original rim.
    ON_LineCurve line(ON_3dPoint::Origin, ON_3dPoint(4.0, 0.0, 0.0));
    ON_NurbsCurve rim;
    if (line.GetNurbForm(rim) != 1 || !rim.SetDomain(10.0, 18.0))
	return 1;
    ON_Polyline points;
    points.Append(ON_3dPoint(1.0, 0.0, 0.0));
    points.Append(ON_3dPoint(0.75, 0.0, 0.0));
    points.Append(ON_3dPoint::Origin);
    for (bool first : {true, false}) {
	ON_PolylineCurve cut(points);
	ON_NurbsCurve boundary(rim);
	if (!first && (!boundary.Reverse() || !cut.Reverse()))
	    return 1;
	ON_Interval kept;
	const ON_Interval expected = first ? ON_Interval(12.0, 18.0) : ON_Interval(-18.0, -12.0);
	if (!boolean_rim_remainder(cut, boundary, first, kept) || kept != expected) {
	    bu_log("A partial return changed the remaining rim interval\n");
	    return 1;
	}
    }

    // Same endpoints and direction of travel as a return, but
    // the interior bounds a resolvable strip.
    points[1].y = 2.0 * INTERSECTION_TOL;
    ON_Interval kept;
    if (boolean_rim_remainder(ON_PolylineCurve(points), rim, true, kept)) {
	bu_log("A narrow strip was mistaken for a returning edge\n");
	return 1;
    }
    return 0;
}


static int
check_fragmented_rim()
{
    // The same arc can arrive as a subset of a longer section,
    // with a different parameter direction on the input edge.
    ON_Polyline points;
    for (int i = 0; i <= 4; ++i)
	points.Append(ON_3dPoint(i, i == 2 ? 1.0 : 0.0, 0.0));
    ON_PolylineCurve model(points);
    if (!model.SetDomain(0.0, 4.0))
	return 1;
    ON_PolylineCurve edge(model);
    if (!edge.Trim(ON_Interval(1.0, 3.0)) || !edge.Reverse())
	return 1;
    ON_NurbsCurve cubic;
    if (!edge.GetNurbForm(cubic) || !cubic.IncreaseDegree(3))
	return 1;
    const ON_Curve *rims[] = {&edge, &cubic};
    for (const auto *rim : rims) {
	ON_NurbsCurve piece;
	std::vector<ON_Interval> cuts = {ON_Interval(1.1, 1.4), ON_Interval(2.5, 2.9)};
	if (!boolean_rim_candidate(model, *rim, cuts, piece) ||
	    !brep_curves_coincident(piece, *rim, INTERSECTION_TOL)) {
	    bu_log("Fragmented section did not recover the entire reversed rim\n");
	    return 1;
	}
	cuts.emplace_back(3.0, 3.5);
	if (boolean_rim_candidate(model, *rim, cuts, piece) &&
	    brep_curves_coincident(piece, *rim, INTERSECTION_TOL)) {
	    bu_log("An extension past the shared rim disappeared\n");
	    return 1;
	}
    }
    return 0;
}


static int
check_fragmented_arc()
{
    // Two rims share part of a quadrant. Reversed directions and a
    // new knot domain on the shorter arc must not affect the match.
    ON_NurbsCurve model;
    const double radius = 4.0;
    if (!ON_Circle(ON_3dPoint::Origin, radius).GetNurbForm(model) ||
	!model.SetDomain(0.0, 4.0) || !model.Trim(ON_Interval(0.0, 1.0)))
	return 1;
    ON_NurbsCurve rim(model);
    if (!rim.Trim(ON_Interval(0.25, 0.75)) || !rim.Reverse() || !rim.SetDomain(2.0, 3.0))
	return 1;
    ON_NurbsCurve arc;
    const double limit = boolean_coordinate_roundoff_tolerance(model.BoundingBox());
    std::vector<ON_Interval> cuts = {ON_Interval(0.3, 0.4), ON_Interval(0.6, 0.7)};
    if (!boolean_rim_candidate(model, rim, cuts, arc) ||
	!boolean_rim_contains_arc(model, arc, limit) || !boolean_rim_contains_arc(rim, arc, limit))
	return 1;

    // An interior displacement within the fitting tolerance can bound
    // a real strip, even when both endpoints are identical.
    ON_4dPoint p;
    if (!arc.GetCV(1, p))
	return 1;
    p.z += p.w * INTERSECTION_TOL / 2.0;
    if (!arc.SetCV(1, p) || boolean_rim_contains_arc(rim, arc, limit))
	return 1;

    cuts.emplace_back(0.75, 0.875);
    if (!boolean_rim_candidate(model, rim, cuts, arc) ||
	boolean_rim_contains_arc(rim, arc, limit))
	return 1;
    return 0;
}


static int
check_polygonal_rim()
{
    const double limit = INTERSECTION_TOL;
    const double width = 1.5 * limit;
    std::unique_ptr<ON_Brep> box(make_box(0, 0, 0, 1, width, 1));
    if (!box)
	return 1;
    // Give both long sides of the top face independent polygonal fits.
    const ON_BrepLoop *top = nullptr;
    for (int i = 0; i < box->m_F.Count(); ++i) {
	if (box->m_F[i].BoundingBox().m_min.z > 0.5)
	    top = box->m_F[i].OuterLoop();
    }
    if (!top)
	return 1;
    const ON_BrepTrim *near_side = nullptr;
    for (int i = 0; i < top->TrimCount(); ++i) {
	const ON_BrepTrim *trim = top->Trim(i);
	ON_BrepEdge *edge = trim->Edge();
	if (!edge)
	    return 1;
	const ON_3dPoint p = edge->PointAtStart(), q = edge->PointAtEnd();
	if (p.DistanceTo(q) < width * 2.0)
	    continue;
	if (p.y < width / 2.0)
	    near_side = trim;
	ON_Polyline points;
	points.Append(p);
	points.Append(ON_Line(p, q).PointAt(0.5));
	points.Append(q);
	if (!edge->ChangeEdgeCurve(box->AddEdgeCurve(new ON_PolylineCurve(points))))
	    return 1;
    }
    const auto find = [&](double offset, double bow) {
	ON_Polyline points;
	points.Append(ON_3dPoint(1, offset, 1));
	points.Append(ON_3dPoint(0.5, offset, 1 + bow));
	points.Append(ON_3dPoint(0, offset, 1));
	const ON_PolylineCurve cut(points);
	return boolean_polygonal_rim(*top, cut, limit, [&](const ON_BrepEdge &edge) {
	    return brep_curves_coincident(cut, edge, limit);
	});
    };
    if (!near_side || find(0.0, 0.0) != near_side ||
	find(width / 2.0, 0.0) || find(0.0, width)) {
	bu_log("Did not distinguish a polygonal rim from two nearby sides or a bowed cut\n");
	return 1;
    }
    return 0;
}


static int
check_divided_rim()
{
    std::unique_ptr<ON_Brep> box(make_box(0, 0, 0, 1, 1, 1));
    if (!box)
	return 1;
    const auto shared = [](int) { return true; };
    for (int i = 0; i < box->m_F.Count(); ++i) {
	const ON_BrepLoop *loop = box->m_F[i].OuterLoop();
	if (!loop || loop->TrimCount() != 4)
	    return 1;
	// Include the loop seam and exercise both orientations of the
	// edge proxies. A diagonal reaches the same corners off the rim.
	const int last = loop->TrimCount() - 1;
	ON_Polyline points;
	for (int corner : {last, 0, 1})
	    points.Append(loop->Trim(corner)->Vertex(0)->Point());
	ON_PolylineCurve rim(points);
	const ON_LineCurve diagonal(points[0], points[2]);
	const auto one_wall = [last](int index) { return index == last; };
	const auto follows = [&](int index, const ON_Curve &curve) {
	    return boolean_divided_rim(*loop, index, curve, INTERSECTION_TOL, ON_ZERO_TOLERANCE, shared);
	};
	for (int anchor : {0, last}) {
	    if (!follows(anchor, rim) ||
		boolean_divided_rim(*loop, anchor, rim, INTERSECTION_TOL, ON_ZERO_TOLERANCE, one_wall) ||
		follows(anchor, diagonal) || follows(1, rim) || !rim.Reverse()) {
		bu_log("Incorrect shared rim through a loop seam\n");
		return 1;
	    }
	}
    }
    return 0;
}


static std::unique_ptr<ON_Brep>
open_top_box(double width)
{
    std::unique_ptr<ON_Brep> box(make_box(0, 0, 0, 1, width, 1));
    if (!box)
	return nullptr;
    for (int i = 0; i < box->m_F.Count(); ++i) {
	if (box->m_F[i].BoundingBox().m_min.z > 0.5) {
	    box->DeleteFace(box->m_F[i], false);
	    if (box->Compact())
		return box;
	    break;
	}
    }
    return nullptr;
}


// Even an opening narrower than the intersection tolerance has
// distinct sides. A dangling branch is not a second opening.
static int
check_boundary_chain()
{
    auto box = open_top_box(INTERSECTION_TOL / 2.0);
    if (!box)
	return 1;

    for (int i = 0; i < box->m_E.Count(); ++i) {
	const ON_BrepEdge &edge = box->m_E[i];
	if (edge.TrimCount() != 1 || edge.PointAtStart().DistanceTo(edge.PointAtEnd()) < 0.5)
	    continue;
	std::set<int> chain;
	if (!boolean_boundary_chain(*box, edge, [&](int index) { return chain.insert(index).second; }) ||
	    chain.size() != 3 || chain.count(i))
	    return 1;

	const ON_BrepVertex *end = edge.Vertex(1);
	for (int j = 0; j < end->EdgeCount(); ++j) {
	    ON_BrepEdge &branch = box->m_E[end->m_ei[j]];
	    if (branch.TrimCount() != 2)
		continue;
	    box->DeleteTrim(*branch.Trim(0), false);
	    return boolean_boundary_chain(*box, edge, [](int) { return true; }) ? 1 : 0;
	}
    }
    return 1;
}


// Two open rims meet at one vertex. An edge incident to it can
// be traced from its other end. An edge opposite it cannot.
static int
check_touching_boundaries()
{
    auto box = open_top_box(1.0);
    if (!box)
	return 1;
    ON_Brep peer(*box);
    if (!peer.Translate(ON_3dVector(1, 1, 0)))
	return 1;
    box->Append(peer);

    ON_BrepVertex *joint = nullptr;
    const ON_3dPoint corner(1, 1, 1);
    for (int i = 0; i < box->m_V.Count(); ++i) {
	ON_BrepVertex &v = box->m_V[i];
	if (v.Point().DistanceTo(corner) > ON_ZERO_TOLERANCE)
	    continue;
	if (!joint)
	    joint = &v;
	else if (!box->CombineCoincidentVertices(*joint, v))
	    return 1;
    }
    int traced = 0;
    for (int i = 0; i < box->m_E.Count(); ++i) {
	const ON_BrepEdge &edge = box->m_E[i];
	if (edge.TrimCount() != 1)
	    continue;
	const bool incident = edge.Vertex(0) == joint || edge.Vertex(1) == joint;
	std::set<int> chain;
	const bool success = boolean_boundary_chain(*box, edge,
	    [&](int index) { return chain.insert(index).second; });
	if (success != incident || (success && (chain.size() != 3 || chain.count(i))))
	    return 1;
	if (success)
	    ++traced;
    }
    return traced == 4 ? 0 : 1;
}


static int
check_displaced_trim_ends(double tolerance)
{
    std::unique_ptr<ON_Brep> box(make_box(0, 0, 0, 1, 1, 1));
    if (!box)
	return 1;

    // The first face sets the maximum in every trial. Fixing either
    // smaller displacement must still count as an improvement.
    const ON_3dVector shift = ON_3dVector::ZAxis * (2.0 * tolerance);
    const auto move = [](ON_Brep &body, int face, const ON_3dVector &offset) {
	return body.m_S[body.m_F[face].m_si]->Translate(offset);
    };
    if (!move(*box, 0, 2.0 * shift))
	return 1;
    ON_Brep better(*box), relocated(*box);
    if (!move(*box, 1, shift) || !move(*box, 2, shift) ||
	!move(better, 1, shift) || !move(relocated, 1, -shift))
	return 1;

    const double roundoff = ON_ZERO_TOLERANCE;
    if (!NEAR_EQUAL(boolean_maximum_trim_gap(*box), boolean_maximum_trim_gap(better), roundoff) ||
	!boolean_reduces_trim_gaps(*box, better, roundoff, tolerance) ||
	boolean_reduces_trim_gaps(better, *box, roundoff, tolerance) ||
	boolean_reduces_trim_gaps(*box, *box, roundoff, tolerance) ||
	boolean_reduces_trim_gaps(*box, relocated, roundoff, tolerance))
	return 1;

    // An ownership retry may retain an input gap only if the
    // original result also retained it at the same location.
    if (!boolean_inherited_trim_gaps(relocated, better, *box, better, roundoff, tolerance) ||
	boolean_inherited_trim_gaps(*box, relocated, better, relocated, roundoff, tolerance) ||
	boolean_inherited_trim_gaps(better, *box, relocated, relocated, roundoff, tolerance))
	return 1;

    // Two operands can contribute identical displacements. Consume
    // both copies, then check that a third occurrence is reported.
    const auto one = boolean_trim_gaps(better, nullptr, tolerance);
    auto both = boolean_trim_gaps(better, &better, tolerance);
    if (one.empty() || both.size() != 2 * one.size())
	return 1;
    for (const auto &gap : one) {
	if (!boolean_take_trim_gap(both, gap, roundoff) ||
	    !boolean_take_trim_gap(both, gap, roundoff))
	    return 1;
    }
    if (!both.empty() || boolean_take_trim_gap(both, one.front(), roundoff))
	return 1;
    return 0;
}


static int
check_partition_corner()
{
    std::unique_ptr<ON_Brep> box(make_box(0, 0, 0, 1, 1, 1));
    if (!box)
	return 1;
    ON_BrepEdge &edge = box->m_E[0];
    const ON_BrepTrim &a = *edge.Trim(0), &b = *edge.Trim(1);
    ON_Surface *surface = box->m_S[b.Face()->m_si];
    const ON_3dVector shift = ON_3dVector::ZAxis * (BN_TOL_DIST / 2.0);
    if (!surface->Translate(shift))
	return 1;

    // Both edge directions must identify the same physical corner.
    // A new displacement of the same size has no input support.
    const double roundoff = ON_ZERO_TOLERANCE;
    for (bool last : {false, true}) {
	const bool other_end = (last != a.m_bRev3d) != b.m_bRev3d;
	const ON_3dPoint p = boolean_lifted_trim_endpoint(a, last);
	const ON_3dPoint q = p + shift;
	if (!boolean_partition_corner(a, last, p, q, roundoff) ||
	    !boolean_partition_corner(b, other_end, q, p, roundoff) ||
	    boolean_partition_corner(a, last, p, p - shift, roundoff) ||
	    boolean_partition_corner(a, !last, p, q, roundoff)) {
	    bu_log("Incorrect identification of an inherited partition corner\n");
	    return 1;
	}
    }
    const ON_BrepTrim &next = box->m_T[box->NextTrim(b.m_trim_index)];
    ON_BrepVertex &vertex = box->m_V[b.m_vi[1]];
    vertex.m_tolerance = 0.0;
    if (boolean_supported_trim_corner(b, next, roundoff))
	return 1;
    vertex.m_tolerance = shift.Length();
    if (!boolean_supported_trim_corner(b, next, roundoff) ||
	boolean_supported_trim_corner(b, a, roundoff))
	return 1;

    // Even a matching pair of lifts must respect the model tolerance.
    vertex.m_tolerance = 3.0 * shift.Length();
    const ON_3dPoint p = boolean_lifted_trim_endpoint(a, false);
    if (!surface->Translate(2.0 * shift) ||
	boolean_supported_trim_corner(b, next, roundoff) ||
	boolean_partition_corner(a, false, p, p + 3.0 * shift, roundoff))
	return 1;
    return 0;
}


static int
check_retraced_trim()
{
    ON_PlaneSurface plane(ON_xy_plane);
    for (int i = 0; i < 2; ++i) {
	if (!plane.SetExtents(i, ON_Interval(0.0, 1.0), true))
	    return 1;
    }
    const ON_2dPoint a(0.25, 0.5), b(0.75, 0.5);
    const ON_LineCurve forward(a, b), back(b, a);
    const ON_LineCurve rounded(ON_2dPoint(a.x, std::nextafter(a.y, 1.0)), b);
    const ON_LineCurve shifted(ON_2dPoint(a.x, a.y + INTERSECTION_TOL / 2.0), b);
    if (!boolean_retraced_trim(plane, rounded, back) ||
	!boolean_retraced_trim(plane, back, rounded) ||
	boolean_retraced_trim(plane, forward, forward) ||
	boolean_retraced_trim(plane, shifted, back))
	return 1;

    // Equal endpoints alone cannot distinguish a lens from a retrace.
    ON_NurbsCurve arc(2, false, 3, 3);
    if (!arc.MakeClampedUniformKnotVector(1.0) ||
	!arc.SetCV(0, ON_3dPoint(b)) ||
	!arc.SetCV(1, ON_3dPoint(0.5, 0.5 + INTERSECTION_TOL, 0.0)) ||
	!arc.SetCV(2, ON_3dPoint(a)) ||
	boolean_retraced_trim(plane, forward, arc))
	return 1;

    // The same quadratic with its middle control on the chord
    // to roundoff should cancel a straight connector in either order.
    if (!arc.SetCV(1, ON_3dPoint(0.5, std::nextafter(a.y, 1.0), 0.0)) ||
	!boolean_retraced_trim(plane, forward, arc) ||
	!boolean_retraced_trim(plane, arc, forward))
	return 1;

    // A true seam has identical lifts on opposite sides of the
    // parameter domain. Only the return on the same side cancels.
    ON_NurbsSurface shell;
    const ON_Sphere sphere(ON_3dPoint::Origin, 10.0);
    if (!sphere.GetNurbForm(shell) || !shell.SetDomain(0, 0.0, 1.0) ||
	!shell.SetDomain(1, 0.0, 1.0))
	return 1;
    const ON_LineCurve west(ON_2dPoint(0, 0.25), ON_2dPoint(0, 0.75));
    const ON_LineCurve east(ON_2dPoint(1, 0.75), ON_2dPoint(1, 0.25));
    ON_LineCurve same_side(west);
    if (!same_side.Reverse() || !boolean_retraced_trim(shell, west, same_side) ||
	boolean_retraced_trim(shell, west, east))
	return 1;

    // Amplify the one-ulp shift into a resolvable model displacement.
    if (!plane.SetExtents(1, ON_Interval(0.0, INTERSECTION_TOL / ON_EPSILON), false))
	return 1;
    return boolean_retraced_trim(plane, rounded, back) ||
	boolean_retraced_trim(plane, forward, arc) ? 1 : 0;
}


static int
check_isolated_planar_slit(double chart_scale, double separation, bool lens)
{
    const double offset = 10000.0, width = 10.0;
    std::unique_ptr<ON_Brep> box(make_box(offset, 0.0, 0.0, offset + width, width, width));
    if (!box || !box->IsValid() || !box->IsSolid())
	return 1;
    const int edges = box->m_E.Count(), vertices = box->m_V.Count(), trims = box->m_T.Count();
    auto &face = box->m_F[0];
    auto &loop = *face.OuterLoop();
    ON_Surface *surface = box->m_S[face.m_si];
    ON_Xform scale(ON_Xform::IdentityTransformation);
    scale[0][0] = chart_scale;
    scale[1][1] = chart_scale;
    for (int axis : {0, 1}) {
	const ON_Interval domain = surface->Domain(axis);
	if (!surface->SetDomain(axis, chart_scale * domain.Min(), chart_scale * domain.Max()))
	    return 1;
    }
    for (int i = 0; i < loop.TrimCount(); ++i)
	if (!box->m_C2[loop.Trim(i)->m_c2i]->Transform(scale))
	    return 1;

    const int base = loop.Trim(0)->m_vi[0];
    const ON_2dPoint start(loop.Trim(0)->PointAtStart());
    const ON_2dPoint tip(surface->Domain(0).Mid(), surface->Domain(1).Mid());
    const ON_3dPoint model_tip = surface->PointAt(tip.x, tip.y);
    auto &vertex = box->NewVertex(model_tip, 0.0);
    const int model = box->AddEdgeCurve(new ON_LineCurve(box->m_V[base].Point(), model_tip));
    auto &edge = box->NewEdge(box->m_V[base], vertex, model, nullptr, 0.0);
    const int index = edge.m_edge_index;
    const double roundoff = boolean_coordinate_roundoff_tolerance(edge.BoundingBox());
    AffinePlanarSurface plane;
    if (!affine_planar_surface_mapping(surface, plane, roundoff))
	return 1;
    const double direction = surface->Domain(0).NormalizedParameterAt(start.x) < 0.5 ? 1.0 : -1.0;
    const double delta = direction * separation * roundoff *
	plane.m_u_domain.Length() / plane.m_u_direction.Length();
    const ON_2dPoint returned(start.x + delta, start.y);
    const int out = box->AddTrimCurve(new ON_LineCurve(start, tip));
    box->NewTrim(edge, false, loop, out);
    std::unique_ptr<ON_Curve> back;
    if (lens) {
	std::unique_ptr<ON_NurbsCurve> arc(new ON_NurbsCurve(2, false, 3, 3));
	const ON_2dPoint middle = 0.5 * (start + tip);
	if (!arc->MakeClampedUniformKnotVector(1.0) || !arc->SetCV(0, ON_3dPoint(tip)) ||
	    !arc->SetCV(1, ON_3dPoint(middle.x + surface->Domain(0).Length() / 8.0, middle.y, 0.0)) ||
	    !arc->SetCV(2, ON_3dPoint(returned)))
	    return 1;
	back = std::move(arc);
    } else {
	back.reset(new ON_LineCurve(tip, returned));
    }
    const int return_curve = box->AddTrimCurve(back.release());
    box->NewTrim(edge, true, loop, return_curve);

    const auto original = box->DataCRC(0);
    const bool expected = separation < 1.0 && !lens;
    const bool removed = boolean_remove_isolated_planar_slit(*box, index);
    if (removed != expected || (!removed && box->DataCRC(0) != original)) {
	bu_log("Incorrect planar slit decision: chart %.17g, separation %.17g, lens %d\n",
	    chart_scale, separation, lens);
	return 1;
    }
    if (!removed)
	return 0;
    box->SetTrimBoundingBoxes(false);
    return !box->SetTrimIsoFlags() || !box->SetTrimTypeFlags(false) ||
	!box->IsValid() || !box->IsSolid() || box->m_E.Count() != edges ||
	box->m_V.Count() != vertices || box->m_T.Count() != trims ||
	boolean_maximum_trim_gap(*box) > roundoff;
}


static int
check_periodic_slit_control()
{
    ON_NurbsSurface wall;
    const ON_Cylinder cylinder(ON_Circle(ON_xy_plane, 10.0), 20.0);
    ON_Brep brep;
    if (!cylinder.GetNurbForm(wall) || !brep.NewFace(wall) || !brep.IsValid())
	return 1;
    const auto original = brep.DataCRC(0);
    for (int i = 0; i < brep.m_E.Count(); ++i)
	if (boolean_remove_isolated_planar_slit(brep, i))
	    return 1;
    return brep.DataCRC(0) != original;
}


static int
check_adjusted_trim_end()
{
    ON_PlaneSurface plane(ON_xy_plane);
    ON_NurbsCurve source(2, false, 4, 4);
    const double length = 4.0 * INTERSECTION_TOL;
    if (!source.MakeClampedUniformKnotVector(1.0) ||
	!source.SetCV(0, ON_3dPoint::Origin) ||
	!source.SetCV(1, ON_3dPoint(length / 3.0, length, 0.0)) ||
	!source.SetCV(2, ON_3dPoint(2.0 * length / 3.0, length, 0.0)) ||
	!source.SetCV(3, ON_3dPoint(length, 0.0, 0.0)))
	return 1;
    for (int end : {0, 1}) {
	ON_NurbsCurve trim(source);
	const double displacement = INTERSECTION_TOL / 2.0;
	const ON_3dPoint moved(end * length, displacement, 0.0);
	if (!trim.SetCV(end ? 3 : 0, moved) ||
	    !boolean_adjusted_trim_end(plane, source, trim, INTERSECTION_TOL) ||
	    boolean_adjusted_trim_end(plane, source, trim, displacement / 2.0) ||
	    !trim.SetCV(1, ON_3dPoint(length / 3.0, length + displacement, 0.0)) ||
	    boolean_adjusted_trim_end(plane, source, trim, INTERSECTION_TOL))
	{
	    bu_log("Incorrect recognition of a trim with one adjusted corner\n");
	    return 1;
	}
    }
    return 0;
}


static int
check_lifted_trim_samples()
{
    const double step = ON_ZERO_TOLERANCE / 4.0;
    const ON_3dVector axial(step, 0.0, 0.0);
    // The diagonal is longer than the distance tolerance, while
    // each component remains inside the polyline's coincidence band.
    const ON_3dVector diagonal(3.0 * step, 3.0 * step, 3.0 * step);
    const ON_3dPoint middle(1.0, 0.0, 0.0), end(2.0, 0.0, 0.0);
    for (const auto &offset : {axial, diagonal}) {
	ON_3dPointArray points;
	ON_SimpleArray<double> parameters;
	for (const auto &point : {ON_3dPoint::Origin, ON_3dPoint::Origin + offset,
		middle, middle + offset, end - offset, end}) {
	    points.Append(point);
	    parameters.Append(static_cast<double>(parameters.Count()));
	}
	const ON_Interval domain(parameters[0], *parameters.Last());
	std::unique_ptr<ON_PolylineCurve> curve(boolean_lifted_trim_polyline(points, parameters));
	if (!curve || curve->SpanCount() != 2 || curve->Domain() != domain ||
	    curve->PointAtStart() != ON_3dPoint::Origin ||
	    curve->PointAtEnd() != end || curve->PointAt(2.0) != middle) {
	    bu_log("Lost a lifted trim endpoint or changed its parameter\n");
	    return 1;
	}

	// A collapsed trim still has no usable model curve.
	points[1] = points[2] = points[0];
	curve.reset(boolean_lifted_trim_polyline(points, parameters));
	if (curve)
	    return 1;
    }
    return 0;
}


// Two notches meet along only part of a shared edge. The sloping
// wall crosses the cap along its rim, while the adjacent side's
// independent parameterization falls slightly short on both ends.
static int
check_displaced_rim()
{
    const auto prism = [](std::initializer_list<ON_2dPoint> corners, double height) {
	ON_3dPointArray points;
	for (const auto &corner : corners)
	    points.Append(ON_3dPoint(corner));
	points.Append(points[0]);
	const ON_PolylineCurve profile(points);
	std::unique_ptr<ON_Extrusion> extrusion(
	    ON_Extrusion::CreateFrom3dCurve(profile, nullptr, height, true));
	return std::unique_ptr<ON_Brep>(extrusion ? extrusion->BrepForm(nullptr, true) : nullptr);
    };
    const double rim_y = 2.0;
    auto first = prism({ON_2dPoint(0, 0), ON_2dPoint(2, 0), ON_2dPoint(2, rim_y),
	ON_2dPoint(10, rim_y), ON_2dPoint(10, 4), ON_2dPoint(0, 4)}, 2.0);
    auto second = prism({ON_2dPoint(-1, -2), ON_2dPoint(9, -2), ON_2dPoint(9, 1),
	ON_2dPoint(3, 1), ON_2dPoint(3, -1), ON_2dPoint(-1, -1)}, 4.0);
    // Map the second profile to y = rim_y + z/2 and extrude toward -Y.
    ON_Xform slope(1.0);
    slope[1][1] = 0.5;
    slope[1][2] = -1.0;
    slope[1][3] = rim_y;
    slope[2][1] = 1.0;
    slope[2][2] = 0.0;
    if (!first || !second || !second->Transform(slope))
	return 1;

    // Keep the edge on the cap. Only the other trim lift is displaced.
    const double gap = 0.4 * INTERSECTION_TOL;
    int moved = 0;
    for (int i = 0; i < first->m_F.Count(); ++i) {
	const auto &face = first->m_F[i];
	const auto bounds = face.BoundingBox();
	if (NEAR_EQUAL(bounds.m_min.y, rim_y, ON_ZERO_TOLERANCE) &&
	    NEAR_EQUAL(bounds.m_max.y, rim_y, ON_ZERO_TOLERANCE)) {
	    if (!first->m_S[face.m_si]->Translate(ON_3dVector(0, -gap, 0)))
		return 1;
	    ++moved;
	}
    }
    first->DestroyRuntimeCache();
    if (moved != 1 || !first->IsValid() || !first->IsSolid() ||
	!second->IsValid() || !second->IsSolid())
	return 1;
    const ON_LineCurve span(ON_3dPoint(3, rim_y, 0), ON_3dPoint(9, rim_y, 0));
    for (int order = 0; order < 2; ++order) {
	ON_Brep result;
	if (ON_Boolean(&result, first.get(), second.get(), BOOLEAN_UNION) != BREP_BOOLEAN_SUCCESS ||
	    !result.IsValid() || !result.IsSolid() || !result.IsValidTolerancesAndFlags()) {
	    bu_log("Open union along a displaced rim in operand order %d\n", order);
	    return 1;
	}
	int matches = 0;
	for (int i = 0; i < result.m_E.Count(); ++i) {
	    const auto &edge = result.m_E[i];
	    if (edge.TrimCount() == 2 && brep_curves_coincident(span, edge, ON_ZERO_TOLERANCE))
		++matches;
	}
	if (matches != 1) {
	    bu_log("Expected one shared edge on the cap, found %d\n", matches);
	    return 1;
	}
	first.swap(second);
    }
    return 0;
}


// A reversed, nearly retraced strip must not veto the independent
// separation of two closed shells that touch only at one point.
static std::unique_ptr<ON_Brep>
make_collapsed_contact(double endpoint_offset)
{
    // A unit chart amplifies a sub-roundoff UV gap beyond model roundoff.
    const double length = 1000.0, fit = INTERSECTION_TOL;
    std::unique_ptr<ON_Brep> brep(make_box(0, 0, 0, length, length, length));
    std::unique_ptr<ON_Brep> peer(make_box(length, -length, length, 2 * length, 0, 2 * length));
    if (!brep || !peer)
	return nullptr;
    const ON_3dPoint start(0, 0, length), joint(length, 0, length);
    int edge_index = -1;
    bool forward = false;
    for (int i = 0; i < brep->m_E.Count(); ++i) {
	const auto &edge = brep->m_E[i];
	for (bool reverse : {false, true}) {
	    if (edge.PointAt(edge.Domain()[reverse]).DistanceTo(start) <= ON_ZERO_TOLERANCE &&
		edge.PointAt(edge.Domain()[!reverse]).DistanceTo(joint) <= ON_ZERO_TOLERANCE) {
		edge_index = i;
		forward = !reverse;
	    }
	}
    }
    if (edge_index < 0)
	return nullptr;
    const auto &edge = brep->m_E[edge_index];
    const int left = edge.m_ti[0], right = edge.m_ti[1];
    const bool right_reverse = brep->m_T[right].m_bRev3d;
    const bool left_sense = brep->m_T[left].m_bRev3d ^ brep->m_T[left].Face()->m_bRev;
    const int from = edge.m_vi[0], to = edge.m_vi[1];
    const int curve = brep->AddEdgeCurve(edge.DuplicateCurve());
    const int other = brep->NewEdge(brep->m_V[from], brep->m_V[to], curve, nullptr, fit).m_edge_index;
    brep->m_E[edge_index].m_tolerance = fit;
    if (!brep->m_T[right].RemoveFromEdge(false, false) ||
	!brep->m_T[right].AttachToEdge(other, right_reverse))
	return nullptr;

    std::unique_ptr<ON_PlaneSurface> plane(new ON_PlaneSurface(
	ON_Plane(start, ON_3dVector::XAxis, ON_3dVector::YAxis)));
    if (!plane->SetExtents(0, ON_Interval(0, length), true) || !plane->SetDomain(0, 0, 1) ||
	!plane->SetExtents(1, ON_Interval(-length, length), true) || !plane->SetDomain(1, -1, 1))
	return nullptr;
    auto &face = brep->NewFace(brep->AddSurface(plane.release()));
    face.m_bRev = (!left_sense) ^ (!forward);
    const int loop = brep->NewLoop(ON_BrepLoop::outer, face).m_loop_index;
    const int out = brep->AddTrimCurve(new ON_LineCurve(ON_2dPoint(0, 0), ON_2dPoint(1, 0)));
    const int back = brep->AddTrimCurve(new ON_LineCurve(
	ON_2dPoint(1, 0), ON_2dPoint(0, endpoint_offset)));
    brep->NewTrim(brep->m_E[edge_index], !forward, brep->m_L[loop], out);
    brep->NewTrim(brep->m_E[other], forward, brep->m_L[loop], back);
    for (int i = brep->m_T.Count() - 2; i < brep->m_T.Count(); ++i) {
	brep->m_T[i].m_type = ON_BrepTrim::mated;
	brep->m_T[i].m_tolerance[0] = brep->m_T[i].m_tolerance[1] = fit / length;
    }

    brep->Append(*peer);
    int first_vertex = -1, second_vertex = -1;
    for (int i = 0; i < brep->m_V.Count(); ++i) {
	if (brep->m_V[i].Point().DistanceTo(joint) > ON_ZERO_TOLERANCE)
	    continue;
	if (first_vertex < 0)
	    first_vertex = i;
	else
	    second_vertex = i;
    }
    if (first_vertex < 0 || second_vertex < 0 || !brep->CombineCoincidentVertices(
	    brep->m_V[first_vertex], brep->m_V[second_vertex]))
	return nullptr;
    brep->SetTrimBoundingBoxes(false);
    if (!brep->SetTrimIsoFlags() || !brep->SetTrimTypeFlags(false) ||
	!brep->SetVertexTolerances(false) || !brep->Compact() ||
	!brep->IsValid() || !brep->IsSolid())
	return nullptr;
    return brep;
}


// A shallow lens and a doubled planar face share the same edge graph.
static int
check_planar_sheet(bool lens)
{
    ON_Brep pair;
    int vertices[4] = {-1, -1, -1, -1};
    int edges[4] = {-1, -1, -1, -1};
    bool reversed[4] = {};
    ON_NurbsSurface patch;
    if (!ON_PlaneSurface(ON_xy_plane).GetNurbForm(patch))
	return 1;
    for (bool top : {false, true}) {
	if (top && lens) {
	    ON_3dPoint center;
	    if (!patch.IncreaseDegree(0, 2) || !patch.IncreaseDegree(1, 2) ||
		!patch.GetCV(1, 1, center))
		return 1;
	    center.z += BREP_SAME_POINT_TOLERANCE;
	    if (!patch.SetCV(1, 1, center))
		return 1;
	}
	std::unique_ptr<ON_Surface> surface(patch.DuplicateSurface());
	auto *face = pair.NewFace(surface.get(), vertices, edges, reversed);
	if (!face)
	    return 1;
	surface.release();
	face->m_bRev = top;
    }
    if (!pair.SetTrimTypeFlags(false) || !pair.IsValid() || !pair.IsSolid())
	return 1;
    std::unique_ptr<ON_Brep> box(make_box(-2, -2, -2, 2, 2, 2));
    if (!box)
	return 1;
    box->Append(pair);
    brep_boolean_normalize_union(*box);
    return !box->IsValid() || !box->IsSolid() || box->m_F.Count() != (lens ? 8 : 6);
}


static int
check_collapsed_contact()
{
    // The positive strip has the same endpoint uncertainty. Its area
    // must not be discarded merely because its width is below tolerance.
    const double uv_gap = ON_ZERO_TOLERANCE / 8.0;
    for (bool inverted : {false, true}) {
	auto brep = make_collapsed_contact(inverted ? -uv_gap : uv_gap);
	if (!brep || brep->m_F.Count() != 13 || brep->m_V.Count() != 15)
	    return 1;
	std::vector<std::unique_ptr<ON_Curve>> curves;
	for (int i = 0; i < brep->m_E.Count(); ++i) {
	    curves.emplace_back(brep->m_E[i].DuplicateCurve());
	    if (!curves.back())
		return 1;
	}
	brep_boolean_normalize_union(*brep);
	if (!brep->IsValid() || !brep->IsSolid() ||
	    brep->m_F.Count() != (inverted ? 12 : 13))
	    return 1;
	if (!inverted)
	    continue;
	if (brep->m_E.Count() != 24 || brep->m_V.Count() != 16)
	    return 1;
	for (int i = 0; i < brep->m_V.Count(); ++i) {
	    const auto &vertex = brep->m_V[i];
	    if (vertex.EdgeCount() != 3)
		return 1;
	    for (int j = 0; j < vertex.EdgeCount(); ++j) {
		const auto &edge = brep->m_E[vertex.m_ei[j]];
		if (vertex.Point().DistanceTo(edge.PointAt(edge.Domain()[edge.m_vi[1] == i])) >
		    ON_ZERO_TOLERANCE)
		    return 1;
	    }
	}
	for (int i = 0; i < brep->m_L.Count(); ++i)
	    if (brep->m_L[i].TrimCount() != 4 ||
		brep->LoopDirection(brep->m_L[i]) <= 0)
		return 1;
	// Every surviving edge keeps an original box edge's exact locus.
	for (int i = 0; i < brep->m_E.Count(); ++i) {
	    bool unchanged = false;
	    for (const auto &curve : curves)
		unchanged = unchanged || brep_curves_coincident(
		    *curve, brep->m_E[i], ON_ZERO_TOLERANCE);
	    if (!unchanged)
		return 1;
	}
    }
    return 0;
}


// A copied solid must retain its source geometry after the operand is
// gone. Raising a measured tolerance must not change that geometry or
// make a newly displaced model edge satisfy its original fit.
static int
check_boundary_source_record()
{
    std::unique_ptr<ON_Brep> input(make_box(0, 0, 0, 4, 4, 4));
    if (!input)
	return 1;
    ON_BrepEdge &edge = input->m_E[0];
    const int ti = edge.Trim(0)->m_trim_index;
    const int mate = edge.Trim(1)->m_trim_index;
    const ON_Interval native_model(11.0, 17.0), native_trace(23.0, 29.0);
    if (!edge.SetDomain(native_model[0], native_model[1]) ||
	!input->m_T[ti].SetDomain(native_trace[0], native_trace[1]))
	return 1;
    auto scope = std::make_shared<BooleanTopologyKeys>();
    brep_boolean_track(*input, scope);
    const auto first = brep_boolean_trim_origin(input->m_T[ti]);
    const auto second = brep_boolean_trim_origin(input->m_T[mate]);
    if (!first.boundary || first.boundary != second.boundary ||
	first.boundary_side == second.boundary_side ||
	first.boundary->model->Domain() != native_model ||
	first.boundary->traces[first.boundary_side]->Domain() != native_trace ||
	first.trace_span != native_trace ||
	!brep_boolean_boundary_contract(*input, "source record control"))
	return 1;
    ON_Brep copy(*input);
    input.reset();
    const auto copied = brep_boolean_trim_origin(copy.m_T[ti]);
    if (copied.boundary != first.boundary ||
	!brep_boolean_boundary_contract(copy, "copied source record control"))
	return 1;
    ON_Brep placed(copy);
    ON_Xform frame(ON_Xform::IdentityTransformation);
    frame[0][0] = frame[1][1] = frame[2][2] = 2.0;
    frame[0][3] = 7.0;
    if (!placed.Transform(frame))
	return 1;
    const auto transformed = brep_boolean_trim_origin(placed.m_T[ti]);
    if (!transformed.boundary || transformed.boundary == copied.boundary ||
	transformed.boundary->model != copied.boundary->model ||
	transformed.boundary->to_world.Compare(frame) != 0 ||
	copied.boundary->to_world.Compare(ON_Xform::IdentityTransformation) != 0 ||
	!EQUAL(boolean_boundary_frame_scale(transformed.boundary->to_world), 2.0) ||
	!brep_boolean_boundary_contract(placed, "transformed source record control"))
	return 1;
    const ON_3dPoint original = copied.boundary->model->PointAt(native_model.Mid());
    const double displacement = 4.0 * copied.boundary->fit[copied.boundary_side];
    if (!copy.m_C3[copy.m_E[0].m_c3i]->Translate(ON_3dVector(0.0, 0.0, displacement)))
	return 1;
    copy.m_E[0].m_tolerance = BN_TOL_DIST;
    if (!ZERO(original.DistanceTo(copied.boundary->model->PointAt(native_model.Mid()))) ||
	brep_boolean_boundary_contract(copy, "displaced source record control"))
	return 1;
    return 0;
}

// A trimmed native interval and a shifted UV chart must identify the same
// construction root after manual copying, trimming and reversal. A nearby
// independent root must never substitute for a missing named boundary.
static int
check_boundary_junction_record()
{
    const ON_Interval native(23.0, 29.0);
    ON_LineCurve reference(ON_2dPoint(0.0, 0.0), ON_2dPoint(4.0, 0.0));
    ON_LineCurve section(ON_2dPoint(1.0, 0.0), ON_2dPoint(1.0, 2.0));
    if (!reference.SetDomain(native[0], native[1]) || !section.SetDomain(11.0, 17.0))
	return 1;
    auto root = std::make_shared<BooleanBoundaryJunction>();
    root->point = ON_3dPoint(1.0, 0.0, 0.0);
    root->precision = ON_ZERO_TOLERANCE;
    auto rim = std::make_shared<BooleanBoundarySource>();
    rim->traces[0].reset(reference.DuplicateCurve());
    rim->surfaces[0].reset(new ON_PlaneSurface(ON_xy_plane));
    const double native_hit = native.ParameterAt(0.25);
    rim->junctions.push_back({root, {{ON_UNSET_VALUE, native_hit, ON_UNSET_VALUE}}});
    auto cut = std::make_shared<BooleanBoundarySource>();
    cut->traces[0].reset(section.DuplicateCurve());
    cut->surfaces = rim->surfaces;
    cut->junctions.push_back({root, {{ON_UNSET_VALUE, section.Domain().Min(), ON_UNSET_VALUE}}});
    BooleanSectionData::Set(reference, -1, ON_Interval(0.0, 1.0), nullptr, rim, 0);
    BooleanSectionData::Set(section, 0, ON_Interval(0.0, 1.0), nullptr, cut, 0);
    ON_Xform chart(ON_Xform::IdentityTransformation);
    chart[0][0] = 2.0;
    chart[1][1] = 3.0;
    chart[0][3] = 5.0;
    chart[1][3] = -7.0;
    if (!reference.Transform(chart) || !section.Transform(chart))
	return 1;
    ON_NurbsCurve replacement;
    if (reference.GetNurbForm(replacement) != 1)
	return 1;
    BooleanSectionData::Clear(replacement);
    BooleanSectionData::Copy(reference, replacement);
    const auto *data = BooleanSectionData::Get(replacement);
    if (!data || data->m_userdata_xform.Compare(chart) != 0)
	return 1;
    ON_SimpleArray<ON_Curve *> boundary;
    boundary.Append(&replacement);
    BooleanBoundaryEndpointHit hit;
    if (brep_boolean_boundary_endpoint(section, section.Domain().Min(), boundary,
	ON_ZERO_TOLERANCE, hit) != BooleanBoundaryEndpointMatch::Matched ||
	!EQUAL(hit.m_boundary_parameter, native_hit))
	return 1;
    const ON_Interval kept(native.ParameterAt(0.125), native.ParameterAt(0.5));
    if (!replacement.Trim(kept))
	return 1;
    BooleanSectionData::Set(replacement, -1, native.NormalizedParameterAt(kept),
	nullptr, rim, 0, chart);
    if (!replacement.Reverse())
	return 1;
    BooleanSectionData::ReverseSpan(replacement);
    data = BooleanSectionData::Get(replacement);
    if (!data || data->Junction(replacement, -native_hit) != root ||
	brep_boolean_boundary_endpoint(section, section.Domain().Min(), boundary,
	    ON_ZERO_TOLERANCE, hit) != BooleanBoundaryEndpointMatch::Matched ||
	!EQUAL(hit.m_boundary_parameter, -native_hit))
	return 1;

    ON_LineCurve tangent(ON_2dPoint(1.0, 0.0), ON_2dPoint(3.0, 0.0));
    if (!tangent.SetDomain(section.Domain().Min(), section.Domain().Max()) ||
	!tangent.Transform(chart))
	return 1;
    BooleanSectionData::Set(tangent, 0, ON_Interval(0.0, 1.0), nullptr, cut, 0, chart);
    if (boolean_find_exact_boundary_endpoint_hit(&tangent, tangent.Domain().Min(),
	boundary, ON_ZERO_TOLERANCE, hit) ||
	!boolean_find_exact_boundary_endpoint_hit(&tangent, tangent.Domain().Min(),
	    boundary, ON_ZERO_TOLERANCE, hit, true))
	return 1;

    auto ambiguous = std::make_shared<BooleanBoundarySource>(*cut);
    auto competing = std::make_shared<BooleanBoundaryJunction>(*root);
    ambiguous->junctions.push_back({competing, ambiguous->junctions.front().parameters});
    BooleanSectionData::Set(section, 0, ON_Interval(0.0, 1.0), nullptr, ambiguous, 0, chart);
    if (brep_boolean_boundary_endpoint(section, section.Domain().Min(), boundary,
	ON_ZERO_TOLERANCE, hit) != BooleanBoundaryEndpointMatch::Missing)
	return 1;
    BooleanSectionData::Set(section, 0, ON_Interval(0.0, 1.0), nullptr, cut, 0, chart);

    auto other = std::make_shared<BooleanBoundarySource>(*rim);
    auto unrelated = std::make_shared<BooleanBoundaryJunction>(*root);
    other->junctions[0].junction = unrelated;
    BooleanSectionData::Set(replacement, -1, data->span, nullptr, other, 0, chart);
    if (brep_boolean_boundary_endpoint(section, section.Domain().Min(), boundary,
	ON_ZERO_TOLERANCE, hit) != BooleanBoundaryEndpointMatch::Missing)
	return 1;
    // The construction name does not authorize moving the geometry.
    BooleanSectionData::Set(replacement, -1, native.NormalizedParameterAt(kept),
	nullptr, rim, 0, chart);
    BooleanSectionData::ReverseSpan(replacement);
    if (!replacement.Translate(ON_3dVector(0.0, 1.0, 0.0)))
	return 1;
    return brep_boolean_boundary_endpoint(section, section.Domain().Min(), boundary,
	ON_ZERO_TOLERANCE, hit) == BooleanBoundaryEndpointMatch::Missing ? 0 : 1;
}


int
main(int, char *argv[])
{
    bu_setprogname(argv[0]);
    int failures = check_shared_edge_contact("partially shared edge",
	PARTIAL_SECOND_MINIMUM);
    failures += check_shared_edge_contact("fully shared edge", FIRST_MINIMUM);
    for (bool transpose : {false, true}) {
	// A small intentional shift must survive even below the section tolerance.
	if (!check_shrunk_rulings(transpose, 0.0) ||
	    !check_shrunk_rulings(transpose, 0.01 * INTERSECTION_TOL)) {
	    bu_log("Shrinking a rational wall changed its ruling direction\n");
	    ++failures;
	}
    }
    failures += check_trimmed_shells();
    failures += check_unchanged_short_edges();
    for (bool triangular : {false, true})
	failures += check_short_prism_end(triangular);
    failures += check_coplanar_wedge();
    // Exercise sides below both the ordinary and refined section tolerances.
    failures += check_tapered_notch(0.00005);
    failures += check_tapered_notch(0.0000005);
    failures += check_skewed_shared_edge_contact();
    failures += check_cap_contacts();
    failures += check_cap_overhang();
    failures += check_thin_sheet_crossing();
    failures += check_mapped_short_side();
    failures += check_shared_rim_cut();
    failures += check_displaced_rim();
    failures += check_partitioned_coplanar_contact();
    failures += check_short_line_remainder();
    failures += check_strip_crossing();
    failures += check_taper_crossing();
    failures += check_synchronized_lines();
    failures += check_extended_support();
    failures += check_section_speed();
    failures += check_input_coverage();
    failures += check_subresolution_line_intervals();
    failures += check_short_section_intervals();
    failures += check_section_overlap_end();
    failures += check_rim_hit();
    failures += check_section_joint();
    failures += check_section_return();
    failures += check_section_partition();
    failures += check_cap_chart();
    failures += check_bezier_lift();
    failures += check_short_bilinear_lift();
    failures += check_bilinear_arc_lift();
    failures += check_resolved_partition_vertex();
    failures += check_pending_trim_split();
    failures += check_retained_model_curve();
    failures += check_retained_unlifted_curve();
    if (check_planar_sheet(false) || check_planar_sheet(true)) {
	bu_log("Failed to distinguish a planar sheet from a shallow lens\n");
	++failures;
    }
    if (check_collapsed_contact()) {
	bu_log("Collapsed face prevented point-contact normalization\n");
	++failures;
    }
    failures += check_revolution_bounds();
    failures += check_rim_remainder();
    failures += check_fragmented_rim();
    failures += check_fragmented_arc();
    failures += check_polygonal_rim();
    failures += check_divided_rim();
    failures += check_boundary_chain();
    failures += check_touching_boundaries();
    failures += check_boundary_source_record();
    failures += check_boundary_junction_record();
    failures += check_trim_history();
    failures += check_displaced_trim_ends(BN_TOL_DIST);
    failures += check_displaced_trim_ends(INTERSECTION_TOL);
    failures += check_partition_corner();
    failures += check_retraced_trim();
    for (double chart_scale : {1.0, 1.0e-6}) {
	for (double separation : {0.25, 4.0}) {
	    for (bool lens : {false, true})
		failures += check_isolated_planar_slit(chart_scale, separation, lens);
	}
    }
    failures += check_periodic_slit_control();
    failures += check_adjusted_trim_end();
    failures += check_lifted_trim_samples();
    failures += check_trim_projection();
    failures += check_model_projection();
    failures += check_bracket_projection();
    failures += check_trim_overlap();
    failures += check_nurbs_trim_overlap();
    failures += check_section_crossings();
    return failures;
}
