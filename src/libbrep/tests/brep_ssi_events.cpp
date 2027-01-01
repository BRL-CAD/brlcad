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
#include <iterator>
#include <limits>
#include <map>
#include <utility>
#include <vector>

#include "bu/app.h"
#include "bu/log.h"

#include "brep.h"
#include "brep/assembly.h"
#include "brep/intersect.h"
#include "../affine_surface.h"
#include "../brep_defines.h"
#include "../intersect_matrix.h"
#include "../nurbs_overlap.h"
#include "../rim_separator.h"
#include "../ssi_fit.h"
#include "../ssi_point_pair.h"


static const double SSI_INTERSECTION_TOLERANCE = INTERSECTION_TOL;
static const double SSI_OVERLAP_TOLERANCE = 2.0 * SSI_INTERSECTION_TOLERANCE;
static const double SSI_FITTING_TOLERANCE = SSI_INTERSECTION_TOLERANCE;
static const int SSI_COHERENCE_SAMPLE_COUNT = 25;
static const double SSI_CYLINDER_RADIUS = 6.0;
static const double SSI_CYLINDER_HEIGHT = 12.0;
static const double SSI_CYLINDER_OVERLAP_OFFSET = 3.0;
static const double SSI_CYLINDER_PATCH_START = 0.125;
static const double SSI_CYLINDER_PATCH_END = 0.375;
static const int SSI_PATCH_COUNT = 4;
static const int SSI_CENTER_CONTROL_INDEX = SSI_PATCH_COUNT / 2;
static const double SSI_PATCH_DOMAIN_LENGTH = (double)SSI_PATCH_COUNT;
static const double SSI_GAP_HEIGHT = 1.0;
static const int SSI_GAP_SUPPORT_SPAN_COUNT = 2;
static const int SSI_OFFSET_GAP_PATCH_COUNT = 8;
static const int SSI_OFFSET_GAP_CONTROL_U_INDEX = 2;
static const int SSI_OFFSET_GAP_CONTROL_V_INDEX = 2;
static const double SSI_OFFSET_GAP_PATCH_DOMAIN_LENGTH =
    (double)SSI_OFFSET_GAP_PATCH_COUNT;
static const double SSI_OFFSET_GAP_NORMALIZED_WIDTH =
    (double)SSI_GAP_SUPPORT_SPAN_COUNT / SSI_OFFSET_GAP_PATCH_COUNT;
static const double SSI_OFFSET_GAP_NORMALIZED_AREA = 1.0 -
    SSI_OFFSET_GAP_NORMALIZED_WIDTH * SSI_OFFSET_GAP_NORMALIZED_WIDTH;
static const double SSI_OFFSET_GAP_AREA_TOLERANCE = 1.0e-2;
static const int SSI_LOOP_SAMPLE_COUNT = 32;
static const double SSI_AFFINE_PLANAR_HALF_EXTENT = 128.0;
static const int SSI_AFFINE_PLANAR_EVENT_COUNT = 1;
static const int SSI_AFFINE_PLANAR_EMPTY_EVENT_COUNT = 0;
static const double SSI_AFFINE_PLANAR_DISJOINT_OFFSET =
    3.0 * SSI_AFFINE_PLANAR_HALF_EXTENT;


static int
check_sample_order()
{
    // Three candidates from M35 r1099. Neighboring lengths are
    // within tolerance, but the first and third are farther apart.
    // Pairwise parameter tie breaks used to form a comparison cycle.
    const SSIPointPair samples[] = {
	{0, 1, 0.0112596273553, 0.00117623123989},
	{1, 2, 0.0113438871087, 0.00112672905184},
	{2, 3, 0.0114197659642, 0.000965149227384}
    };
    int order[] = {0, 1, 2};
    do {
	std::vector<SSIPointPair> pairs;
	for (int i : order)
	    pairs.push_back(samples[i]);
	order_ssi_point_pairs(pairs, SSI_INTERSECTION_TOLERANCE);
	if (pairs[0].indexA != 1 || pairs[1].indexA != 0 || pairs[2].indexA != 2) {
	    bu_log("Inconsistent ordering of neighboring SSI samples\n");
	    return 1;
	}
    } while (std::next_permutation(std::begin(order), std::end(order)));
    return 0;
}


static bool
valid_ssi_curve(const char *curve_name, const ON_Curve *curve)
{
    if (curve == NULL) {
	bu_log("SSI returned a missing %s curve\n", curve_name);
	return false;
    }

    ON_wString messages;
    ON_TextLog log(messages);
    if (curve->IsValid(&log)) {
	return true;
    }

    ON_String message(messages);
    bu_log("SSI returned an invalid %s curve: %s\n",
	   curve_name, message.Array());
    return false;
}


static bool
ssi_sample_agrees(const ON_SSX_EVENT &event, const ON_Surface *surfaceA,
    const ON_Surface *surfaceB, double parameter, double tolerance)
{
    const ON_3dPoint model = event.m_curve3d->PointAt(parameter);
    const ON_3dPoint uv = event.m_curveA->PointAt(parameter);
    const ON_3dPoint st = event.m_curveB->PointAt(parameter);
    const double a = surfaceA->PointAt(uv.x, uv.y).DistanceTo(model);
    const double b = surfaceB->PointAt(st.x, st.y).DistanceTo(model);
    if (a <= tolerance && b <= tolerance)
	return true;
    bu_log("SSI sample residuals exceed tolerance: A=%g B=%g\n", a, b);
    return false;
}


static bool
coherent_ssi_event(const ON_SSX_EVENT &event,
		   const ON_Surface *surfaceA,
		   const ON_Surface *surfaceB,
		   double tolerance = SSI_FITTING_TOLERANCE)
{
    const ON_Interval domain = event.m_curve3d->Domain();
    if (event.m_curveA->Domain() != domain ||
	event.m_curveB->Domain() != domain) {
	bu_log("SSI returned inconsistent curve domains\n");
	return false;
    }

    for (int sample_index = 0;
	 sample_index <= SSI_COHERENCE_SAMPLE_COUNT;
	 ++sample_index) {
	const double parameter = domain.ParameterAt(
	    (double)sample_index / SSI_COHERENCE_SAMPLE_COUNT);
	if (!ssi_sample_agrees(event, surfaceA, surfaceB, parameter, tolerance))
	    return false;
    }
    return true;
}


static bool
oriented_ssi_event(const ON_SSX_EVENT &event, const ON_Surface *a,
    const ON_Surface *b, double t)
{
    const ON_3dPoint uv = event.m_curveA->PointAt(t);
    const ON_3dPoint st = event.m_curveB->PointAt(t);
    const ON_3dVector direction = ON_CrossProduct(
	b->NormalAt(st.x, st.y), a->NormalAt(uv.x, uv.y));
    return event.m_curve3d->TangentAt(t) * direction > 0.0;
}


static bool
make_affine_planar_surface(
    ON_NurbsSurface &surface,
    const ON_3dPoint &southwest,
    const ON_3dVector &u_direction,
    const ON_3dVector &v_direction)
{
    ON_NurbsSurface candidate(3, 0, 2, 2, 2, 2);
    if (!candidate.SetCV(0, 0, southwest) ||
	!candidate.SetCV(1, 0, southwest + u_direction) ||
	!candidate.SetCV(1, 1, southwest + u_direction + v_direction) ||
	!candidate.SetCV(0, 1, southwest + v_direction) ||
	!candidate.SetKnot(0, 0, 0.0) || !candidate.SetKnot(0, 1, 1.0) ||
	!candidate.SetKnot(1, 0, 0.0) || !candidate.SetKnot(1, 1, 1.0))
    {
	return false;
    }
    surface = candidate;
    return surface.IsValid();
}


// Each span crosses the plane once. The transverse tilt makes both
// roots move across the strip, so neither section is an isocurve.
static int
check_bicubic_plane_sections()
{
    const double heights[] = {6, 4, 2, -3, -2, 2, 5};
    constexpr int order = 4;
    ON_NurbsSurface strip(3, false, order, order, 7, order), plane;
    if (!make_affine_planar_surface(plane, ON_3dPoint(-1, -1, 0),
	    ON_3dVector(8, 0, 0), ON_3dVector(0, 5, 0)))
	return 1;
    for (int dir : {0, 1})
	for (int i = 0; i < strip.KnotCount(dir); ++i)
	    strip.SetKnot(dir, i, i / (order - 1));
    for (int i = 0; i < strip.CVCount(0); ++i)
	for (int j = 0; j < strip.CVCount(1); ++j)
	    strip.SetCV(i, j, ON_3dPoint(i, j, heights[i] + j / 3.0));

    ON_Brep wall, cap;
    if (!wall.NewFace(strip) || !cap.NewFace(plane))
	return 1;
    for (bool reverse : {false, true}) {
	const auto &a = reverse ? cap.m_F[0] : wall.m_F[0];
	const auto &b = reverse ? wall.m_F[0] : cap.m_F[0];
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!brep_boolean_supporting_sections(a, b, events, SSI_INTERSECTION_TOLERANCE) ||
	    events.Count() != 2)
	    return 1;
	for (int i = 0; i < events.Count(); ++i) {
	    const auto &event = events[i];
	    if (event.m_type != ON_SSX_EVENT::ssx_transverse ||
		!coherent_ssi_event(event, &a, &b) || !oriented_ssi_event(event, &a, &b, 0.5) ||
		!NEAR_EQUAL(std::fabs(event.m_curve3d->PointAtStart().y -
			event.m_curve3d->PointAtEnd().y), 3.0, ON_ZERO_TOLERANCE))
		return 1;
	}
    }
    return 0;
}


// The plane z=0 cuts the extrusion y=x^2 in a parabola. The two
// surfaces have different parameterizations of the same section.
static int
check_sampled_section()
{
    ON_NurbsSurface plane;
    ON_NurbsSurface extrusion(3, false, 3, 2, 3, 2);
    if (!make_affine_planar_surface(plane, ON_3dPoint::Origin,
	    ON_3dVector::XAxis, ON_3dVector::YAxis))
	return 1;
    for (int i = 0; i < 2; ++i) {
	extrusion.SetKnot(0, i, 0.0);
	extrusion.SetKnot(0, i + 2, 1.0);
	extrusion.SetKnot(1, i, double(i));
	const double z = i ? 1.0 : -1.0;
	extrusion.SetCV(0, i, ON_3dPoint(0, 0, z));
	extrusion.SetCV(1, i, ON_3dPoint(0.5, 0, z));
	extrusion.SetCV(2, i, ON_3dPoint(1, 1, z));
    }
    if (!extrusion.IsValid())
	return 1;

    constexpr int spans = 2048;
    constexpr double tolerance = 1.0e-6;
    ON_3dPointArray points, parameters;
    for (int i = 0; i <= spans; ++i) {
	const double x = double(i) / spans;
	points.Append(ON_3dPoint(x, x * x, 0));
	parameters.Append(ON_3dPoint(x, 0.5, 0));
    }
    const auto sampled = [](ON_SSX_EVENT &section, const ON_3dPointArray &model,
	    const ON_3dPointArray &wall) {
	section.m_type = ON_SSX_EVENT::ssx_transverse;
	section.m_curve3d = new ON_PolylineCurve(model);
	section.m_curveA = new ON_PolylineCurve(model);
	section.m_curveB = new ON_PolylineCurve(wall);
	return section.m_curveA->ChangeDimension(2) && section.m_curveB->ChangeDimension(2);
    };
    ON_SSX_EVENT event;
    if (!sampled(event, points, parameters))
	return 1;

    // A misplaced surface must leave all three original curves intact.
    ON_NurbsSurface offset(extrusion);
    const auto *model = event.m_curve3d;
    const auto *first = event.m_curveA;
    const auto *second = event.m_curveB;
    const auto fit = [&](const ON_Surface &wall, double chord_tolerance) {
	return ssi_fit::fit(event.m_curve3d, event.m_curveA, event.m_curveB,
	    plane, wall, chord_tolerance, tolerance);
    };
    if (!offset.Translate(ON_3dVector::YAxis) ||
	fit(offset, tolerance) || fit(extrusion, SSI_INTERSECTION_TOLERANCE) ||
	model != event.m_curve3d || first != event.m_curveA || second != event.m_curveB)
	return 1;
    if (!fit(extrusion, tolerance) ||
	!coherent_ssi_event(event, &plane, &extrusion, tolerance) ||
	event.m_curve3d->PointAtStart().DistanceTo(points[0]) > ON_ZERO_TOLERANCE ||
	event.m_curve3d->PointAtEnd().DistanceTo(*points.Last()) > ON_ZERO_TOLERANCE)
	return 1;
    for (const auto *curve : {event.m_curve3d, event.m_curveA, event.m_curveB}) {
	if (curve->Degree() != 3 || curve->SpanCount() >= spans / 4 ||
		curve->SpanCount() != event.m_curve3d->SpanCount())
	    return 1;
    }

    // Clip halfway along the first and last chords. The parabola is
    // 1/(4 n^2) below each clipped end, within intersection tolerance
    // but outside fit tolerance. Both end chords must survive exactly.
    constexpr int n = 256;
    ON_3dPointArray clipped, uv;
    for (int i = 0; i <= n; ++i) {
	const int j = i * (spans / n);
	clipped.Append(points[j]);
	uv.Append(parameters[j]);
    }
    for (auto *samples : {&clipped, &uv}) {
	for (int i : {0, n})
	    (*samples)[i] = 0.5 * ((*samples)[i] + (*samples)[i ? n - 1 : 1]);
    }
    ON_SSX_EVENT section;
    if (!sampled(section, clipped, uv) ||
	!ssi_fit::fit(section.m_curve3d, section.m_curveA, section.m_curveB,
	    plane, extrusion, SSI_INTERSECTION_TOLERANCE, tolerance))
	return 1;
    const int count = section.m_curve3d->SpanCount();
    std::vector<double> knots(count + 1);
    if (count < 3 || count >= n / 4 || !section.m_curve3d->GetSpanVector(knots.data()))
	return 1;
    for (const auto *curve : {section.m_curve3d, section.m_curveA, section.m_curveB}) {
	const auto &samples = curve == section.m_curveB ? uv : clipped;
	if (curve->Degree() != 3 || curve->SpanCount() != count)
	    return 1;
	for (int i : {0, n}) {
	    const int j = i ? count : 0;
	    const ON_Interval chord(knots[j], knots[i ? j - 1 : 1]);
	    const ON_Line line(samples[i], samples[i ? n - 1 : 1]);
	    for (double t : {0.0, 0.25, 0.75, 1.0}) {
		if (curve->PointAt(chord.ParameterAt(t)).DistanceTo(line.PointAt(t)) > ON_ZERO_TOLERANCE)
		    return 1;
	    }
	}
    }
    for (int j = 1; j < count - 1; ++j) {
	const double mid = ON_Interval(knots[j], knots[j + 1]).Mid();
	if (!ssi_sample_agrees(section, &plane, &extrusion, mid, tolerance))
	    return 1;
    }
    return 0;
}


// The middle control is within IsLinear's default tolerance but
// the crossing at the midpoint is two query tolerances off the chord.
// Uneven spacing on the straight cut must not mask that discrepancy.
static int
check_section_chord_parameters()
{
    ON_NurbsCurve rim(2, false, 3, 3), cut(2, false, 3, 3);
    const double tolerance = ON_ZERO_TOLERANCE / 8.0;
    const ON_3dPoint crossing(0.5, 2.0 * tolerance, 0.0);
    if (!rim.MakeClampedUniformKnotVector() ||
	!rim.SetCV(0, ON_3dPoint(0, 0, 0)) ||
	!rim.SetCV(1, ON_3dPoint(crossing.x, 2.0 * crossing.y, 0)) ||
	!rim.SetCV(2, ON_3dPoint(1, 0, 0)) ||
	!cut.MakeClampedUniformKnotVector() ||
	!cut.SetCV(0, ON_3dPoint(crossing.x, -1, 0)) ||
	!cut.SetCV(1, ON_3dPoint(crossing.x, -0.5, 0)) ||
	!cut.SetCV(2, ON_3dPoint(crossing.x, 1, 0)))
	return 1;
    for (bool swap : {false, true}) {
	const ON_Curve *a = &rim, *b = &cut;
	if (swap)
	    std::swap(a, b);
	ON_SimpleArray<ON_X_EVENT> hits;
	if (ON_Intersect(a, b, hits, tolerance) != 1 || hits.Count() != 1 ||
	    hits[0].m_type != ON_X_EVENT::ccx_point ||
	    a->PointAt(hits[0].m_a[0]).DistanceTo(crossing) > tolerance ||
	    b->PointAt(hits[0].m_b[0]).DistanceTo(crossing) > tolerance) {
	    bu_log("Section crossing lost its native trim parameters.\n");
	    return 1;
	}
    }
    return 0;
}


// Both extrusions start at the same parabola. Rational weights
// concentrate the curvature in a small part of its parameter domain.
// The surface samples agree even when the chords miss the rim.
static int
check_curved_common_rim()
{
    constexpr double width = 32.0;
    constexpr double weight = 1.0 / 32.0;
    constexpr double slope = 0.012;
    constexpr double tolerance = 1.0e-6;
    ON_NurbsSurface a(3, true, 3, 2, 3, 2), b(3, true, 3, 2, 3, 2);
    for (auto *wall : {&a, &b}) {
	for (int i : {0, 1}) {
	    const double height = i * width;
	    const double offset = wall == &a ? 0.0 : slope * height;
	    if (!wall->SetKnot(0, i, 0.0) || !wall->SetKnot(0, i + 2, 1.0) ||
		!wall->SetKnot(1, i, i))
		return 1;
	    for (int j : {0, 1, 2}) {
		const double w = j == 0 ? weight * weight : (j == 1 ? weight : 1.0);
		const double x = 0.5 * j * width;
		const double y = offset + (j == 1 ? 2.0 * width : 0.0);
		if (!wall->SetCV(j, i, ON_4dPoint(w * x, w * y, w * height, w)))
		    return 1;
	    }
	}
	if (!wall->IsValid())
	    return 1;
    }

    ON_ClassArray<ON_SSX_EVENT> events;
    if (ON_Intersect(&a, &b, events, tolerance) != 1 || events.Count() != 1)
	return 1;
    const ON_SSX_EVENT &event = events[0];
    if (!valid_ssi_curve("rim", event.m_curve3d) ||
	!valid_ssi_curve("rim A", event.m_curveA) || !valid_ssi_curve("rim B", event.m_curveB) ||
	!coherent_ssi_event(event, &a, &b, tolerance))
	return 1;
    const int spans = event.m_curve3d->SpanCount();
    std::vector<double> knots(spans + 1);
    if (!event.m_curve3d->GetSpanVector(knots.data()))
	return 1;
    for (int i = 0; i < spans; ++i) {
	const double mid = 0.5 * (knots[i] + knots[i + 1]);
	if (!ssi_sample_agrees(event, &a, &b, mid, tolerance))
	    return 1;
    }
    return 0;
}


// Two planes intersect in a line. The wall covers three eighths of
// its width in the first half of its parameter domain. Smoothing the
// change of speed across the knot moves the pullback off the line's
// corresponding model point, even with a knot at the crossing.
static int
check_section_knot(bool between_samples)
{
    ON_NurbsSurface plane, wall(3, false, 2, 2, 3, 2);
    if (!make_affine_planar_surface(plane, ON_3dPoint::Origin,
	    ON_3dVector::XAxis, ON_3dVector::YAxis))
	return 1;
    constexpr double tolerance = 1.0e-6;
    constexpr double sample = 3.0 / 8.0;
    // Shift the change in chart speed by a quarter tolerance. No
    // sample then lands on the knot to tell the fitter where to split.
    const double join = between_samples ? sample + tolerance / 4.0 : sample;
    const double widths[] = {0.0, join, 1.0};
    for (int i = 0; i < 3; ++i) {
	wall.SetKnot(0, i, 0.5 * i);
	wall.SetCV(i, 0, ON_3dPoint(widths[i], 0.5, -1.0));
	wall.SetCV(i, 1, ON_3dPoint(widths[i], 0.5, 1.0));
    }
    wall.SetKnot(1, 0, 0.0);
    wall.SetKnot(1, 1, 1.0);
    if (!wall.IsValid())
	return 1;

    constexpr int spans = 2048;
    ON_3dPointArray points, parameters;
    for (int i = 0; i <= spans; ++i) {
	const double x = double(i) / spans;
	const double u = x <= join ? x / join : 1.0 + (x - join) / (1.0 - join);
	points.Append(ON_3dPoint(x, 0.5, 0));
	// The wall is two units high. A penultimate sample an eighth
	// tolerance off the plane must not tilt the tangent at the end.
	const double noise = between_samples && i == spans - 1 ? tolerance / 16.0 : 0.0;
	parameters.Append(ON_3dPoint(0.5 * u, 0.5 + noise, 0));
    }
    ON_SSX_EVENT event;
    event.m_type = ON_SSX_EVENT::ssx_transverse;
    event.m_curve3d = new ON_PolylineCurve(points);
    event.m_curveA = new ON_PolylineCurve(parameters);
    event.m_curveB = new ON_PolylineCurve(points);
    const double chord_tolerance = between_samples ? tolerance : SSI_INTERSECTION_TOLERANCE;
    if (!event.m_curveA->ChangeDimension(2) || !event.m_curveB->ChangeDimension(2) ||
	    !ssi_fit::fit(event.m_curve3d, event.m_curveA, event.m_curveB,
		wall, plane, chord_tolerance, tolerance) ||
	    !coherent_ssi_event(event, &wall, &plane, tolerance))
	return 1;
    if (between_samples) {
	// Whole-section checks skip this short transition. Inspect both
	// adjacent chords as well as the crossing itself.
	const ON_Interval domain = event.m_curve3d->Domain();
	ON_3dPoint point;
	ON_3dVector tangent;
	if (!event.m_curveA->Ev1Der(domain.Max(), point, tangent, -1) ||
		!ON_NearZero(tangent.y) ||
		!ssi_sample_agrees(event, &wall, &plane, domain.ParameterAt(join), tolerance))
	    return 1;
	for (int i = -SSI_COHERENCE_SAMPLE_COUNT; i <= SSI_COHERENCE_SAMPLE_COUNT; ++i) {
	    const double x = sample + double(i) / (SSI_COHERENCE_SAMPLE_COUNT * spans);
	    if (!ssi_sample_agrees(event, &wall, &plane, domain.ParameterAt(x), tolerance))
		return 1;
	}
	return 0;
    }
    const double knot = event.m_curveA->Domain().ParameterAt(join);
    ON_3dPoint p;
    ON_3dVector left, right;
    if (!event.m_curveA->Ev1Der(knot, p, left, -1) ||
	    !event.m_curveA->Ev1Der(knot, p, right, 1) ||
	    !ON_NearZero(p.x - 0.5) || !ON_NearZero(join * left.x - (1.0 - join) * right.x))
	return 1;
    return 0;
}


static int
check_short_open_section()
{
    // Two bilinear patches have the same xy term.  Their intersection
    // follows x + y = offset between two edges of the unit square.
    const double offset = 5.0 * SSI_INTERSECTION_TOLERANCE;
    const double twist = 0.1;
    ON_NurbsSurface first, second;
    if (!make_affine_planar_surface(first, ON_3dPoint::Origin,
	    ON_3dVector::XAxis, ON_3dVector::YAxis) ||
	!make_affine_planar_surface(second, ON_3dPoint(0, 0, offset),
	    ON_3dVector(1, 0, -1), ON_3dVector(0, 1, -1)) ||
	!first.SetCV(1, 1, ON_3dPoint(1, 1, twist)) ||
	!second.SetCV(1, 1, ON_3dPoint(1, 1, offset - 2.0 + twist)))
	return 1;

    ON_ClassArray<ON_SSX_EVENT> events;
    if (ON_Intersect(&first, &second, events, SSI_INTERSECTION_TOLERANCE,
	    SSI_OVERLAP_TOLERANCE, SSI_FITTING_TOLERANCE) != 1 ||
	events.Count() != 1)
	return 1;

    const ON_SSX_EVENT &event = events[0];
    if (event.m_type != ON_SSX_EVENT::ssx_transverse ||
	!valid_ssi_curve("short section", event.m_curve3d) ||
	!valid_ssi_curve("short section A", event.m_curveA) ||
	!valid_ssi_curve("short section B", event.m_curveB) ||
	!coherent_ssi_event(event, &first, &second))
	return 1;

    const ON_3dPoint start = event.m_curve3d->PointAtStart();
    const ON_3dPoint end = event.m_curve3d->PointAtEnd();
    const ON_3dPoint x_edge(offset, 0, 0), y_edge(0, offset, 0);
    if ((start.DistanceTo(x_edge) <= SSI_INTERSECTION_TOLERANCE &&
	    end.DistanceTo(y_edge) <= SSI_INTERSECTION_TOLERANCE) ||
	(start.DistanceTo(y_edge) <= SSI_INTERSECTION_TOLERANCE &&
	    end.DistanceTo(x_edge) <= SSI_INTERSECTION_TOLERANCE))
	return 0;

    bu_log("Short SSI section did not connect the two patch edges.\n");
    return 1;
}


// A vertical patch ending at y = 0 clips half the horizontal
// diamond's chord. Both endpoints fit inside the contact band, but
// the line has a distinct, representable interval in each chart.
static int
check_short_plane_section()
{
    const double width = 0.75 * SSI_INTERSECTION_TOLERANCE;
    ON_NurbsSurface vertical, diamond;
    if (!make_affine_planar_surface(vertical, ON_3dPoint(-width, 0, 0),
	    -ON_3dVector::YAxis, ON_3dVector::ZAxis) ||
	!make_affine_planar_surface(diamond, ON_3dPoint::Origin,
	    ON_3dVector(-1, -1, 0), ON_3dVector(-1, 1, 0)))
	return 1;

    for (bool swap : {false, true}) {
	const ON_Surface *a = swap ? &vertical : &diamond;
	const ON_Surface *b = swap ? &diamond : &vertical;
	ON_ClassArray<ON_SSX_EVENT> events;
	if (ON_Intersect(a, b, events, SSI_INTERSECTION_TOLERANCE) != 1 || events.Count() != 1)
	    return 1;
	const auto &event = events[0];
	const auto *line = event.m_curve3d;
	if (event.m_type != ON_SSX_EVENT::ssx_transverse || !line ||
	    !event.m_curveA || !event.m_curveB ||
	    !coherent_ssi_event(event, a, b, ON_ZERO_TOLERANCE) ||
	    !NEAR_EQUAL(line->PointAtStart().DistanceTo(line->PointAtEnd()), width, ON_ZERO_TOLERANCE) ||
	    line->PointAt(line->Domain().Mid()).DistanceTo(
		ON_3dPoint(-width, -0.5 * width, 0)) > ON_ZERO_TOLERANCE) {
	    bu_log("Lost the short common interval at a planar corner (swap %d)\n", swap);
	    return 1;
	}
    }
    return 0;
}


static int
check_shallow_plane_section()
{
    // The patches share their long midline. A direction recovered
    // from the rounded endpoints of a short line can drift off both
    // planes long before it reaches either end of the cut.
    const ON_3dPoint center(16000, 3100, 3000);
    const ON_3dVector span(4100, 3072, 0);
    const ON_3dVector width(4, 0, 80);
    const ON_3dVector tilted = width + ON_3dVector(0.0003, -0.0004, 0);
    const ON_3dPoint start = center - 0.5 * span;
    const ON_3dPoint end = center + 0.5 * span;
    ON_NurbsSurface a, b;
    if (!make_affine_planar_surface(a, start - 0.5 * width, span, width) ||
	!make_affine_planar_surface(b, start - 0.5 * tilted, span, tilted))
	return 1;

    const ON_LineCurve midline(start, end);
    const auto check = [&](const ON_Surface *first, const ON_Surface *second, double tolerance) {
	ON_ClassArray<ON_SSX_EVENT> events;
	if (ON_Intersect(first, second, events, tolerance) != 1 || events.Count() != 1)
	    return false;
	const ON_SSX_EVENT &event = events[0];
	return event.m_type == ON_SSX_EVENT::ssx_transverse &&
	    valid_ssi_curve("shallow section", event.m_curve3d) &&
	    valid_ssi_curve("shallow section A", event.m_curveA) &&
	    valid_ssi_curve("shallow section B", event.m_curveB) &&
	    coherent_ssi_event(event, first, second, tolerance) &&
	    brep_curves_coincident(*event.m_curve3d, midline, tolerance);
    };
    const double refined = 1.0e-6;
    for (double tolerance : {SSI_INTERSECTION_TOLERANCE, refined}) {
	if (!check(&a, &b, tolerance) || !check(&b, &a, tolerance)) {
	    bu_log("Shallow planar section missed the common midline at %g.\n", tolerance);
	    return 1;
	}
    }
    return 0;
}


static int
check_affine_planar_events()
{
    const double patch_width = 2.0 * SSI_AFFINE_PLANAR_HALF_EXTENT;
    ON_NurbsSurface first_surface;
    ON_NurbsSurface second_surface;
    ON_NurbsSurface disjoint_surface;
    if (!make_affine_planar_surface(first_surface,
	ON_3dPoint(-SSI_AFFINE_PLANAR_HALF_EXTENT,
	    -SSI_AFFINE_PLANAR_HALF_EXTENT, 0.0),
	ON_3dVector(patch_width, 0.0, 0.0),
	ON_3dVector(0.0, patch_width, 0.0)) ||
	!make_affine_planar_surface(second_surface,
	ON_3dPoint(-SSI_AFFINE_PLANAR_HALF_EXTENT, 0.0,
	    -SSI_AFFINE_PLANAR_HALF_EXTENT),
	ON_3dVector(patch_width, 0.0, 0.0),
	ON_3dVector(0.0, 0.0, patch_width)) ||
	!make_affine_planar_surface(disjoint_surface,
	ON_3dPoint(-SSI_AFFINE_PLANAR_HALF_EXTENT,
	    SSI_AFFINE_PLANAR_DISJOINT_OFFSET,
	    -SSI_AFFINE_PLANAR_HALF_EXTENT),
	ON_3dVector(patch_width, 0.0, 0.0),
	ON_3dVector(0.0, 0.0, patch_width)))
    {
	return 1;
    }

    ON_ClassArray<ON_SSX_EVENT> events;
    const int result = ON_Intersect(&first_surface, &second_surface, events,
	SSI_INTERSECTION_TOLERANCE, SSI_OVERLAP_TOLERANCE,
	SSI_FITTING_TOLERANCE);
    if (result != SSI_AFFINE_PLANAR_EVENT_COUNT ||
	events.Count() != SSI_AFFINE_PLANAR_EVENT_COUNT)
    {
	bu_log("affine planar SSI returned %d events instead of %d\n", result,
	    SSI_AFFINE_PLANAR_EVENT_COUNT);
	return 1;
    }

    ON_ClassArray<ON_SSX_EVENT> disjoint_events;
    const int disjoint_result = ON_Intersect(&first_surface,
	&disjoint_surface, disjoint_events, SSI_INTERSECTION_TOLERANCE,
	SSI_OVERLAP_TOLERANCE, SSI_FITTING_TOLERANCE);
    if (disjoint_result != SSI_AFFINE_PLANAR_EMPTY_EVENT_COUNT ||
	disjoint_events.Count() != SSI_AFFINE_PLANAR_EMPTY_EVENT_COUNT)
    {
	bu_log("disjoint affine planar SSI returned %d events instead of %d\n",
	    disjoint_result, SSI_AFFINE_PLANAR_EMPTY_EVENT_COUNT);
	return 1;
    }

    const ON_SSX_EVENT &event = events[0];
    if (event.m_type != ON_SSX_EVENT::ssx_transverse ||
	!valid_ssi_curve("affine planar 3D", event.m_curve3d) ||
	!valid_ssi_curve("affine planar surface A", event.m_curveA) ||
	!valid_ssi_curve("affine planar surface B", event.m_curveB) ||
	!coherent_ssi_event(event, &first_surface, &second_surface))
    {
	return 1;
    }

    const ON_BoundingBox curve_box = event.m_curve3d->BoundingBox();
    // These axis-aligned patches have exactly representable endpoints.
    // A tolerance-expanded intersection would extend beyond both patches.
    if (fabs(curve_box.m_min.x + SSI_AFFINE_PLANAR_HALF_EXTENT) > ON_ZERO_TOLERANCE ||
	fabs(curve_box.m_max.x - SSI_AFFINE_PLANAR_HALF_EXTENT) > ON_ZERO_TOLERANCE ||
	fabs(curve_box.m_min.y) > SSI_OVERLAP_TOLERANCE ||
	fabs(curve_box.m_max.y) > SSI_OVERLAP_TOLERANCE ||
	fabs(curve_box.m_min.z) > SSI_OVERLAP_TOLERANCE ||
	fabs(curve_box.m_max.z) > SSI_OVERLAP_TOLERANCE)
    {
	bu_log("affine planar SSI returned incorrect bounds: "
	    "(%g, %g, %g)-(%g, %g, %g)\n", curve_box.m_min.x,
	    curve_box.m_min.y, curve_box.m_min.z, curve_box.m_max.x,
	    curve_box.m_max.y, curve_box.m_max.z);
	return 1;
    }

    return 0;
}


static bool
make_closed_ruled_surface(ON_NurbsSurface &surface,
	ON_Plane &base_plane, ON_3dVector &height)
{
    const ON_3dPoint base_origin(3341.115722656, 317.75390625,
	1165.860107422);
    const ON_3dVector first_axis(-1.73813533783, 0.0,
	4.773392677307);
    const ON_3dVector second_axis(4.773393630981, 0.0,
	1.73813533783);
    height = ON_3dVector(0.0, 22.86000061035, 0.0);
    base_plane = ON_Plane(base_origin, first_axis, second_axis);
    const ON_Plane top_plane(base_origin + height, first_axis, second_axis);
    if (!base_plane.IsValid() || !top_plane.IsValid())
	return false;

    ON_Ellipse base_ellipse(base_plane, first_axis.Length(),
	second_axis.Length());
    ON_Ellipse top_ellipse(top_plane, first_axis.Length(),
	second_axis.Length());
    ON_NurbsCurve base_curve, top_curve;
    if (base_ellipse.GetNurbForm(base_curve) == 0 ||
	top_ellipse.GetNurbForm(top_curve) == 0 ||
	!base_curve.SetDomain(0.0, 1.0) ||
	!top_curve.SetDomain(0.0, 1.0) ||
	!surface.CreateRuledSurface(base_curve, top_curve))
    {
	return false;
    }
    return surface.IsValid() && surface.IsClosed(0) &&
	surface.Degree(1) == 1 && surface.CVCount(1) == 2;
}


static int
check_closed_ruled_rim()
{
    ON_NurbsSurface wall;
    ON_Plane plane;
    ON_3dVector height;
    if (!make_closed_ruled_surface(wall, plane, height))
	return 1;

    const double tolerance = SSI_INTERSECTION_TOLERANCE;
    const double offset = 0.5 * tolerance / height.Length();
    ON_LineCurve trim(ON_2dPoint(0.0, offset), ON_2dPoint(1.0, 0.0));
    std::unique_ptr<ON_Curve> rim(wall.IsoCurve(0, 0.0));
    if (!rim || !closed_ruled_rim(wall, trim, *rim, tolerance) ||
	closed_ruled_rim(wall, trim, *rim, 0.25 * tolerance) ||
	!trim.Reverse() || closed_ruled_rim(wall, trim, *rim, tolerance) ||
	!rim->Reverse() || !closed_ruled_rim(wall, trim, *rim, tolerance)) {
	bu_log("Incorrect orientation or clearance for a closed ruled rim\n");
	return 1;
    }

    // Both seam points still agree after the wall bows away from its rim.
    ON_3dPoint point;
    if (!wall.GetCV(1, 0, point) || !wall.SetCV(1, 0, point + height) ||
	closed_ruled_rim(wall, trim, *rim, tolerance)) {
	bu_log("Accepted a displaced rim between matching seam points\n");
	return 1;
    }
    return 0;
}


// A planar quadrilateral need not be a parallelogram. Cutting an
// open extrusion at its rim should still preserve its rational arc.
static int
check_bilinear_rim()
{
    ON_NurbsSurface wall, patch;
    ON_Plane plane;
    ON_3dVector height;
    if (!make_closed_ruled_surface(wall, plane, height) ||
	!wall.Trim(0, ON_Interval(0.0, 0.25)))
	return 1;

    ON_PlaneSurface support(plane);
    const ON_Interval extent(-SSI_AFFINE_PLANAR_HALF_EXTENT, SSI_AFFINE_PLANAR_HALF_EXTENT);
    if (!support.SetExtents(0, extent) || !support.SetExtents(1, extent) ||
	support.GetNurbForm(patch) != 1)
	return 1;
    const double tolerance = SSI_INTERSECTION_TOLERANCE;
    const double offset = tolerance / 4.0;
    ON_3dPoint corner;
    if (!patch.GetCV(1, 1, corner) || !patch.SetCV(1, 1, corner + plane.xaxis * offset))
	return 1;

    // At the far end of this extrapolated line the omitted
    // bilinear term alone exceeds the model tolerance.
    AffinePlanarSurface map;
    double error;
    if (!affine_planar_surface_mapping(&patch, map, tolerance, &error))
	return 1;
    // The entire diagonal bends, but a short piece follows its chord
    // to roundoff. An isoparametric line is straight at either scale.
    const ON_2dPoint start(map.m_u_domain.Min(), map.m_v_domain.Min());
    const ON_2dPoint end(map.m_u_domain.Max(), map.m_v_domain.Max());
    const ON_2dPoint local = start + (end - start) * sqrt(ON_ZERO_TOLERANCE / offset);
    if (straight_bilinear_lift(patch, ON_LineCurve(start, end)) ||
	!straight_bilinear_lift(patch, ON_LineCurve(start, local)) ||
	!straight_bilinear_lift(patch, ON_LineCurve(start, ON_2dPoint(start.x, end.y)))) {
	bu_log("Incorrect chord bound on a planar bilinear patch\n");
	return 1;
    }
    const double beyond = 2.0 * tolerance / offset;
    const ON_LineCurve extension(ON_2dPoint(map.m_u_domain.Min(), map.m_v_domain.Max()),
	ON_2dPoint(map.m_u_domain.ParameterAt(beyond), map.m_v_domain.Max()));
    if (bounded_bilinear_section(map, error, extension, tolerance)) {
	bu_log("Accepted an unbounded bilinear extension\n");
	return 1;
    }

    const ON_Surface *surfaces[] = {&wall, &patch};
    for (int order = 0; order < 2; ++order) {
	const ON_Surface *a = surfaces[order];
	const ON_Surface *b = surfaces[1 - order];
	ON_ClassArray<ON_SSX_EVENT> events;
	if (ON_Intersect(a, b, events, tolerance) != 1 || events.Count() != 1 ||
	    !valid_ssi_curve("bilinear rim", events[0].m_curve3d) ||
	    events[0].m_curve3d->Degree() != wall.Degree(0) ||
	    events[0].m_curve3d->SpanCount() != wall.SpanCount(0) ||
	    !coherent_ssi_event(events[0], a, b, tolerance)) {
	    bu_log("Lost the open rim on a planar bilinear patch in order %d\n", order);
	    return 1;
	}
    }
    return 0;
}


static int
check_planar_ruled_events()
{
    ON_NurbsSurface ruled_surface;
    ON_Plane base_plane;
    ON_3dVector height;
    if (!make_closed_ruled_surface(ruled_surface, base_plane, height))
	return 1;

    int failures = 0;
    const double fractions[2] = {0.0, 0.5};
    for (int fraction_index = 0; fraction_index < 2; ++fraction_index) {
	const double fraction = fractions[fraction_index];
	ON_Plane section_plane(base_plane);
	section_plane.origin += fraction * height;
	section_plane.UpdateEquation();
	ON_PlaneSurface plane_surface(section_plane);
	if (!plane_surface.SetExtents(0, ON_Interval(-10.0, 10.0)) ||
	    !plane_surface.SetExtents(1, ON_Interval(-10.0, 10.0)))
	{
	    failures++;
	    continue;
	}

	for (int reverse_order = 0; reverse_order < 2; ++reverse_order) {
	    const ON_Surface *surfaceA = reverse_order ?
		static_cast<const ON_Surface *>(&ruled_surface) :
		static_cast<const ON_Surface *>(&plane_surface);
	    const ON_Surface *surfaceB = reverse_order ?
		static_cast<const ON_Surface *>(&plane_surface) :
		static_cast<const ON_Surface *>(&ruled_surface);
	    ON_ClassArray<ON_SSX_EVENT> events;
	    const int result = ON_Intersect(surfaceA, surfaceB, events,
		SSI_INTERSECTION_TOLERANCE, SSI_OVERLAP_TOLERANCE,
		SSI_FITTING_TOLERANCE);
	    if (result != 1 || events.Count() != 1) {
		bu_log("planar-ruled SSI returned %d events instead of one "
		    "at fraction %g in order %d\n", result, fraction,
		    reverse_order);
		failures++;
		continue;
	    }

	    const ON_SSX_EVENT &event = events[0];
	    const ON_Curve *plane_curve = reverse_order ? event.m_curveB :
		event.m_curveA;
	    const ON_Curve *ruled_curve = reverse_order ? event.m_curveA :
		event.m_curveB;
	    if (!valid_ssi_curve("planar-ruled 3D", event.m_curve3d) ||
		!valid_ssi_curve("planar-ruled plane", plane_curve) ||
		!valid_ssi_curve("planar-ruled ruled surface", ruled_curve) ||
		!event.m_curve3d->IsClosed() || !plane_curve->IsClosed() ||
		!coherent_ssi_event(event, surfaceA, surfaceB))
	    {
		failures++;
		continue;
	    }

	    const ON_3dPoint ruled_start = ruled_curve->PointAtStart();
	    const ON_3dPoint ruled_end = ruled_curve->PointAtEnd();
	    const ON_3dPoint lifted_start = ruled_surface.PointAt(
		ruled_start.x, ruled_start.y);
	    const ON_3dPoint lifted_end = ruled_surface.PointAt(
		ruled_end.x, ruled_end.y);
	    if (std::fabs(ruled_start.y - fraction) >
		    SSI_INTERSECTION_TOLERANCE ||
		std::fabs(ruled_end.y - fraction) >
		    SSI_INTERSECTION_TOLERANCE ||
		lifted_start.DistanceTo(lifted_end) >
		    SSI_INTERSECTION_TOLERANCE)
	    {
		bu_log("planar-ruled SSI did not preserve the ruled isocurve "
		    "at fraction %g in order %d\n", fraction, reverse_order);
		failures++;
	    }
	}
    }
    return failures;
}


static int
check_planar_parallel_ruled_events()
{
    ON_NurbsSurface ruled_surface;
    ON_Plane base_plane;
    ON_3dVector height;
    if (!make_closed_ruled_surface(ruled_surface, base_plane, height))
	return 1;

    /* This plane contains the ruling direction and bisects the closed
     * section.  Its intersection with the ruled surface is therefore two
     * complete ruling lines, not a short closed retrace near either root. */
    const ON_Plane ruling_plane(base_plane.origin, base_plane.xaxis, height);
    if (!ruling_plane.IsValid())
	return 1;
    ON_PlaneSurface plane_surface(ruling_plane);
    if (!plane_surface.SetExtents(0, ON_Interval(-64.0, 64.0)) ||
	!plane_surface.SetExtents(1, ON_Interval(-64.0, 64.0)))
    {
	return 1;
    }

    int failures = 0;
    ON_Interval ruling_domain = ruled_surface.Domain(1);
    ruling_domain.MakeIncreasing();
    for (int reverse_order = 0; reverse_order < 2; ++reverse_order) {
	const ON_Surface *surfaceA = reverse_order ?
	    static_cast<const ON_Surface *>(&ruled_surface) :
	    static_cast<const ON_Surface *>(&plane_surface);
	const ON_Surface *surfaceB = reverse_order ?
	    static_cast<const ON_Surface *>(&plane_surface) :
	    static_cast<const ON_Surface *>(&ruled_surface);
	ON_ClassArray<ON_SSX_EVENT> events;
	const int result = ON_Intersect(surfaceA, surfaceB, events,
	    SSI_INTERSECTION_TOLERANCE, SSI_OVERLAP_TOLERANCE,
	    SSI_FITTING_TOLERANCE);
	if (result != 2 || events.Count() != 2) {
	    bu_log("parallel planar-ruled SSI returned %d events instead of "
		"two in order %d\n", result, reverse_order);
	    failures++;
	    continue;
	}

	for (int event_index = 0; event_index < events.Count(); ++event_index) {
	    const ON_SSX_EVENT &event = events[event_index];
	    const ON_Curve *plane_curve = reverse_order ? event.m_curveB :
		event.m_curveA;
	    const ON_Curve *ruled_curve = reverse_order ? event.m_curveA :
		event.m_curveB;
	    if (event.m_type != ON_SSX_EVENT::ssx_transverse ||
		!valid_ssi_curve("parallel planar-ruled 3D", event.m_curve3d) ||
		!valid_ssi_curve("parallel planar-ruled plane", plane_curve) ||
		!valid_ssi_curve("parallel planar-ruled ruled surface",
		    ruled_curve) ||
		event.m_curve3d->IsClosed() || plane_curve->IsClosed() ||
		ruled_curve->IsClosed() ||
		!coherent_ssi_event(event, surfaceA, surfaceB))
	    {
		failures++;
		continue;
	    }

	    const ON_3dPoint ruled_start = ruled_curve->PointAtStart();
	    const ON_3dPoint ruled_end = ruled_curve->PointAtEnd();
	    const double endpoint_min = std::min(ruled_start.y, ruled_end.y);
	    const double endpoint_max = std::max(ruled_start.y, ruled_end.y);
	    if (std::fabs(endpoint_min - ruling_domain.Min()) >
		    SSI_INTERSECTION_TOLERANCE ||
		std::fabs(endpoint_max - ruling_domain.Max()) >
		    SSI_INTERSECTION_TOLERANCE)
	    {
		bu_log("parallel planar-ruled SSI event %d did not span the "
		    "complete ruling domain in order %d\n", event_index,
		    reverse_order);
		failures++;
	    }
	}
    }
    return failures;
}


static bool
loft_ellipses(ON_NurbsSurface &ruled_surface, const ON_Ellipse &base_ellipse,
    const ON_Ellipse &top_ellipse, double seam_fraction)
{
    ON_NurbsCurve base_curve, top_curve;
    if (base_ellipse.GetNurbForm(base_curve) == 0 ||
	top_ellipse.GetNurbForm(top_curve) == 0 ||
	!base_curve.SetDomain(0.0, 1.0) ||
	!top_curve.SetDomain(0.0, 1.0) ||
	!base_curve.ChangeClosedCurveSeam(seam_fraction) ||
	!top_curve.ChangeClosedCurveSeam(seam_fraction) ||
	!ruled_surface.CreateRuledSurface(base_curve, top_curve) ||
	!ruled_surface.IsValid() || !ruled_surface.IsClosed(0) ||
	ruled_surface.Degree(1) != 1 || ruled_surface.CVCount(1) != 2)
    {
	return false;
    }
    return true;
}


static bool
make_tapered_surface(ON_NurbsSurface &ruled_surface, double seam_fraction, double base_y = -2.0)
{
    const ON_Plane base_plane(ON_3dPoint(3.0, base_y, 0.0),
	ON_3dVector::XAxis, ON_3dVector::YAxis);
    const ON_Plane top_plane(ON_3dPoint(4.5, -1.5, 12.0),
	ON_3dVector::XAxis, ON_3dVector::YAxis);
    ON_Ellipse base_ellipse(base_plane, 6.0, 4.0);
    ON_Ellipse top_ellipse(top_plane, 3.5, 2.5);
    return loft_ellipses(ruled_surface, base_ellipse, top_ellipse, seam_fraction);
}


// On a narrow patch at large model coordinates, extrapolating
// bilinear weights can lose more than the intersection tolerance.
static int
check_thin_plane_extension()
{
    const double tolerance = SSI_INTERSECTION_TOLERANCE / 100.0;
    const double width = 4.0 * tolerance;
    const double slope = 0.25;
    const ON_3dPoint origin = ON_3dPoint(10003.0, -8.0, 2006.0);
    const ON_3dVector across(width, 0.0, width * slope), along(0.0, 16.0, 0.0);
    ON_NurbsSurface patch(3, false, 2, 2, 2, 2);
    if (!patch.MakeClampedUniformKnotVector(0, width) ||
	!patch.MakeClampedUniformKnotVector(1, along.Length()) ||
	!patch.SetCV(0, 0, origin) || !patch.SetCV(1, 0, origin + across) ||
	!patch.SetCV(0, 1, origin + along) || !patch.SetCV(1, 1, origin + across + along))
	return 1;
    AffinePlanarSurface mapping;
    if (!affine_planar_surface_mapping(&patch, mapping))
	return 1;
    const ON_Plane plane = mapping.SupportingPlane();
    if (!plane.IsValid())
	return 1;
    // Extend a million patch widths in each direction. Check the
    // independent plane equation and the inverse map as well.
    const double reach = 1000000.0 * width;
    for (double x : {-reach, width, reach}) {
	const ON_2dPoint uv(x, along.Length() / 3.0);
	const ON_3dPoint p = mapping.PointAt(uv);
	const ON_3dPoint expected = origin + ON_3dVector(x, uv.y, slope * x);
	ON_2dPoint recovered;
	if (!p.IsValid() || p.DistanceTo(expected) > tolerance ||
	    fabs(plane.DistanceTo(expected)) > tolerance ||
	    !mapping.ParametersAt(p, recovered) || recovered.DistanceTo(uv) > tolerance) {
	    bu_log("Inconsistent affine extension of a narrow plane\n");
	    return 1;
	}
    }
    return 0;
}


static int
check_open_rail_extension()
{
    ON_NurbsSurface wall;
    if (!make_tapered_surface(wall, 0.0) || !wall.Trim(0, ON_Interval(0.125, 0.375)))
	return 1;

    // A small patch straddles the midpoint of the open rail. A
    // tiny displacement at the opposite corner is negligible
    // on the patch, but bilinear extrapolation moves both distant ends.
    const double tolerance = SSI_INTERSECTION_TOLERANCE / 100.0;
    const double side = 0.002;
    const ON_3dPoint center = wall.PointAt(wall.Domain(0).Mid(), wall.Domain(1).Min());
    const ON_3dVector x(side, 0.0, 0.0), y(0.0, side, 0.0);
    const ON_3dPoint origin = center - 0.5 * (x + y);
    ON_NurbsSurface patch;
    if (!make_affine_planar_surface(patch, origin, x, y) ||
	!patch.SetCV(1, 1, origin + x + y + (0.25 * ON_ZERO_TOLERANCE) * ON_3dVector::XAxis))
	return 1;

    ON_Brep flat, strip;
    const auto *a = flat.NewFace(patch);
    const auto *b = strip.NewFace(wall);
    if (!a || !b || !flat.IsValid() || !strip.IsValid())
	return 1;
    for (bool reverse : {false, true}) {
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!brep_boolean_supporting_sections(reverse ? *b : *a, reverse ? *a : *b,
		events, tolerance) || events.Count() != 1) {
	    bu_log("Lost the open rail across a small planar patch (reverse %d)\n", reverse);
	    return 1;
	}
	const auto &event = events[0];
	const auto *plane = reverse ? event.m_curveB : event.m_curveA;
	const auto *rail = reverse ? event.m_curveA : event.m_curveB;
	if (!plane || !rail || !event.m_curve3d ||
	    event.m_curve3d->SpanCount() != wall.SpanCount(0)) {
	    bu_log("Incomplete open rail section (reverse %d)\n", reverse);
	    return 1;
	}
	const auto uv = plane->PointAt(plane->Domain().Mid());
	const auto st = rail->PointAt(rail->Domain().Mid());
	if (!patch.Domain(0).Includes(uv.x) || !patch.Domain(1).Includes(uv.y) ||
	    patch.PointAt(uv.x, uv.y).DistanceTo(center) > tolerance ||
	    wall.PointAt(st.x, st.y).DistanceTo(center) > tolerance ||
	    event.m_curve3d->PointAt(event.m_curve3d->Domain().Mid()).DistanceTo(center) > tolerance) {
	    bu_log("Inconsistent open rail section on the patch (reverse %d)\n", reverse);
	    return 1;
	}
    }
    return 0;
}



// Adjacent portions of a tapered ellipse meet along one generator.
// With two half ellipses the far ends meet too, so recognizing the
// first common end must not stop the search for a second section.
static int
check_shared_ruling()
{
    ON_NurbsSurface wall;
    if (!make_tapered_surface(wall, 0.0))
	return 1;
    const double seam = 0.5;
    enum Contact { Tangent, Transverse, Partial, BothEnds };
    for (Contact contact : {Tangent, Transverse, Partial, BothEnds}) {
	const bool two_edges = contact == BothEnds;
	ON_NurbsSurface first(wall), second(wall);
	if (!first.Trim(0, ON_Interval(0.0, seam)) ||
	    !second.Trim(0, ON_Interval(seam, two_edges ? 1.0 : 0.75)))
	    return 1;
	// The shared interval starts inside the second ruling and ends
	// inside the first. Reversal below changes its parameter direction.
	const ON_Interval span = contact == Partial ?
	    ON_Interval(0.25, 0.75) : wall.Domain(1);
	if (contact == Partial &&
	    (!first.Trim(1, ON_Interval(span.Min(), wall.Domain(1).Max())) ||
	     !second.Trim(1, ON_Interval(wall.Domain(1).Min(), span.Max()))))
	    return 1;
	if (contact == Transverse) {
	    // Change the tangent at one end while keeping the ruling.
	    ON_3dPoint cv;
	    if (!second.GetCV(1, 1, cv) || !second.SetCV(1, 1, cv + ON_3dVector::XAxis))
		return 1;
	}
	if (!second.Reverse(1) || !second.Transpose())
	    return 1;
	const ON_Surface *surfaces[] = {&first, &second};
	for (int order = 0; order < 2; ++order) {
	    const ON_Surface *a = surfaces[order];
	    const ON_Surface *b = surfaces[1 - order];
	    ON_ClassArray<ON_SSX_EVENT> events;
	    const int count = ON_Intersect(a, b, events, SSI_INTERSECTION_TOLERANCE,
		SSI_OVERLAP_TOLERANCE, SSI_FITTING_TOLERANCE);
	    if (count != events.Count() || (!two_edges && count != 1)) {
		bu_log("Unexpected shared ruling count %d in order %d\n", count, order);
		return 1;
	    }
	    bool common = false, opposite_edge = false;
	    for (int k = 0; k < count; ++k) {
		const ON_SSX_EVENT &event = events[k];
		const auto expected = contact == Transverse ?
		    ON_SSX_EVENT::ssx_transverse : ON_SSX_EVENT::ssx_tangent;
		if (!event.m_curve3d || event.m_type != expected ||
		    !event.m_curve3d->IsLinear())
		    continue;
		if (!two_edges && (!valid_ssi_curve("shared ruling", event.m_curve3d) ||
			!valid_ssi_curve("first ruling", event.m_curveA) ||
			!valid_ssi_curve("second ruling", event.m_curveB) ||
			!coherent_ssi_event(event, a, b) ||
			(contact == Transverse && !oriented_ssi_event(event, a, b,
			    event.m_curve3d->Domain().Mid()))))
		    return 1;
		const auto spans = [&](double t) {
		    const ON_3dPoint p = wall.PointAt(t, span.Min()), q = wall.PointAt(t, span.Max());
		    const ON_3dPoint start = event.m_curve3d->PointAtStart();
		    const ON_3dPoint end = event.m_curve3d->PointAtEnd();
		    return (start.DistanceTo(p) <= ON_ZERO_TOLERANCE &&
			end.DistanceTo(q) <= ON_ZERO_TOLERANCE) ||
			(start.DistanceTo(q) <= ON_ZERO_TOLERANCE &&
			end.DistanceTo(p) <= ON_ZERO_TOLERANCE);
		};
		common |= spans(seam);
		opposite_edge |= spans(0.0);
	    }
	    if (!common || opposite_edge != two_edges) {
		bu_log("Missing or extra shared ruling in order %d\n", order);
		return 1;
	    }
	}
    }
    return 0;
}


static int
check_straight_rail_overlap()
{
    // The first rail is a line. Only the opposite rail determines
    // the oblique normal common to the two section planes.
    ON_NurbsSurface wall(3, false, 3, 2, 3, 2);
    if (!wall.MakeClampedUniformKnotVector(0, 1.0) ||
	!wall.MakeClampedUniformKnotVector(1, 1.0))
	return 1;
    for (int i = 0; i < wall.CVCount(0); ++i)
	for (int j = 0; j < wall.CVCount(1); ++j)
	    if (!wall.SetCV(i, j, ON_3dPoint(j, j, i)))
		return 1;

    const auto matches = [&](bool expected) {
	ON_NurbsSurface part(wall);
	return part.Trim(0, ON_Interval(0.25, 0.75)) &&
	    part.Trim(1, ON_Interval(0.0, 0.5)) &&
	    coincident_ruled_patches(wall, part, ON_ZERO_TOLERANCE) == expected &&
	    coincident_ruled_patches(part, wall, ON_ZERO_TOLERANCE) == expected;
    };
    if (!matches(true) || !wall.SetCV(1, 1, ON_3dPoint(1.25, 0.75, 1.0)) ||
	!matches(true)) {
	bu_log("Missed a ruled overlap with a straight first rail\n");
	return 1;
    }
    // Neither plane normal is now perpendicular to both rows.
    // Both projections still order this patch and its restriction.
    if (!wall.SetCV(1, 0, ON_3dPoint(0.25, 0.0, 1.0)) || !matches(true)) {
	bu_log("Missed ordered nonparallel rails on a restricted wall\n");
	return 1;
    }
    // The shared rectangle still matches and the rails still rise
    // along Z, but the last ruling runs in the opposite direction.
    if (!wall.SetCV(2, 1, ON_3dPoint(-1.0, -1.0, 2.0)) || !matches(false)) {
	bu_log("Accepted a reversing ruling beyond the shared rectangle\n");
	return 1;
    }
    return 0;
}


static int
check_closed_rail_overlap()
{
    const ON_Plane base(ON_3dPoint::Origin, ON_3dVector::XAxis, ON_3dVector::YAxis);
    const auto matches = [&](double height, bool expected) {
	// The rails tilt about X. At the lower height some rulings
	// double back across the shared band.
	const ON_Plane upper(ON_3dPoint(0.0, 0.0, height),
	    ON_3dVector::XAxis, ON_3dVector(0.0, 1.0, 0.25));
	ON_NurbsSurface wall;
	if (!loft_ellipses(wall, ON_Ellipse(base, 6.0, 4.0), ON_Ellipse(upper, 3.5, 2.5), 0.0))
	    return false;
	ON_NurbsSurface a(wall), b(wall);
	const ON_Interval range = wall.Domain(1);
	return a.Trim(1, ON_Interval(range.Min(), range.ParameterAt(0.51))) &&
	    b.Trim(1, ON_Interval(range.ParameterAt(0.49), range.Max())) &&
	    coincident_ruled_patches(a, b, ON_ZERO_TOLERANCE) == expected &&
	    coincident_ruled_patches(b, a, ON_ZERO_TOLERANCE) == expected;
    };
    if (!matches(12.0, true) || !matches(0.1, false)) {
	bu_log("Incorrect overlap of complete ruled rings with tilted rails\n");
	return 1;
    }
    return 0;
}


static int
check_ruled_patch_overlap()
{
    ON_NurbsSurface wall;
    if (!make_tapered_surface(wall, 0.0))
	return 1;

    // On a half turn, opposite endpoint tangents prevent strict
    // ordering along a single chord. The first quadrant is outside
    // the bounding box of the smaller patch in the second quadrant.
    ON_NurbsSurface half(wall), piece(wall);
    if (!half.Trim(0, ON_Interval(0.25, 0.75)) ||
	!piece.Trim(0, ON_Interval(0.625, 0.6875)) ||
	!piece.Trim(1, ON_Interval(0.25, 1.0)) ||
	!coincident_ruled_patches(half, piece, ON_ZERO_TOLERANCE) ||
	!coincident_ruled_patches(piece, half, ON_ZERO_TOLERANCE)) {
	bu_log("Missed an overlap on a restricted half turn\n");
	return 1;
    }
    // Return the remote end to the middle of the shorter patch.
    const ON_3dPoint contact = piece.PointAt(piece.Domain(0).Mid(), piece.Domain(1).Mid());
    if (!half.SetCV(0, 0, contact) ||
	coincident_ruled_patches(half, piece, ON_ZERO_TOLERANCE) ||
	coincident_ruled_patches(piece, half, ON_ZERO_TOLERANCE)) {
	bu_log("Skipped a returning end outside the shared spans\n");
	return 1;
    }

    // The second patch extends across the first quadrant knot. Its
    // last span has no influence on the common rectangle.
    ON_NurbsSurface a(wall), b(wall);
    if (!a.Trim(0, ON_Interval(0.0625, 0.25)) || !a.Trim(1, ON_Interval(0.25, 1.0)) ||
	!b.Trim(0, ON_Interval(0.125, 0.375)) || !b.Trim(1, ON_Interval(0.0, 0.75)) ||
	!coincident_ruled_patches(a, b, ON_ZERO_TOLERANCE) ||
	!coincident_ruled_patches(b, a, ON_ZERO_TOLERANCE)) {
	bu_log("Missed the shared wall of two clipped tapered patches\n");
	return 1;
    }

    // The corners still match after moving an interior control.
    ON_NurbsSurface displaced(b);
    ON_3dPoint cv;
    if (!displaced.GetCV(1, 0, cv) ||
	!displaced.SetCV(1, 0, cv + SSI_INTERSECTION_TOLERANCE * ON_3dVector::XAxis) ||
	coincident_ruled_patches(a, displaced, ON_ZERO_TOLERANCE)) {
	bu_log("Different tapered profiles were treated as one wall\n");
	return 1;
    }

    // Double the free end back to the opposite edge of the first
    // patch. The shared area alone cannot rule out another crossing.
    for (int end : {0, 1}) {
	const ON_3dPoint p = wall.PointAt(a.Domain(0).Min(), b.Domain(1)[end]);
	if (!b.SetCV(b.CVCount(0) - 1, end, p))
	    return 1;
    }
    if (coincident_ruled_patches(a, b, ON_ZERO_TOLERANCE)) {
	bu_log("Missed a returning branch outside the shared rectangle\n");
	return 1;
    }
    return 0;
}


// Both coordinate ranges cover the patch. The diagonal chord
// separates the first control hull but misses a later crossing.
static int
check_section_clearance()
{
    const double tol = SSI_INTERSECTION_TOLERANCE;
    const ON_BoundingBox patch(ON_3dPoint(-tol, -tol, 0.0), ON_3dPoint(tol, tol, 0.0));
    const double offset = 8.0 * tol;
    ON_NurbsCurve arc(3, true, 3, 3);
    if (!arc.MakeClampedUniformKnotVector() ||
	!arc.SetCV(0, ON_3dPoint(-offset, 3.0 * offset, 0.0)) ||
	!arc.SetCV(1, ON_4dPoint(offset, offset, 0.0, 0.5)) ||
	!arc.SetCV(2, ON_3dPoint(3.0 * offset, -offset, 0.0)) ||
	!planar_section_misses_patch(arc, patch, tol) ||
	!arc.Reverse() || !planar_section_misses_patch(arc, patch, tol)) {
	bu_log("Failed to separate an oblique section from a finite patch\n");
	return 1;
    }
    // The middle homogeneous control now cancels both endpoints
    // at the midpoint. The endpoints and chord haven't moved.
    if (!arc.SetCV(1, ON_4dPoint(-offset, -offset, 0.0, 0.5)) ||
	arc.PointAt(arc.Domain().Mid()).DistanceTo(patch.Center()) > ON_ZERO_TOLERANCE ||
	planar_section_misses_patch(arc, patch, tol)) {
	bu_log("Discarded a section passing through the patch center\n");
	return 1;
    }
    return 0;
}


// A trimmed strip from a previous subtraction can be scarcely wider
// than the intersection tolerance.  In this size range, subdivision
// used to exhaust the candidate budget even for an exact isocurve.
static int
check_open_ruled_sections()
{
    const double tol = SSI_INTERSECTION_TOLERANCE;
    const double length = 12.0 * tol;
    const double width = 1.3 * tol;
    const double gap = tol / 1000.0;
    ON_NurbsSurface strip(3, 0, 3, 2, 3, 2);
    for (int i = 0; i < strip.CVCount(0); ++i) {
	for (int j = 0; j < strip.CVCount(1); ++j) {
	    const ON_3dPoint point(i * length / 2.0, i == 1 ? tol : 0.0, j * width);
	    if (!strip.SetCV(i, j, point))
		return 1;
	}
    }
    if (!strip.SetKnot(0, 0, 0.0) || !strip.SetKnot(0, 1, 0.0) ||
	!strip.SetKnot(0, 2, 1.0) || !strip.SetKnot(0, 3, 1.0) ||
	!strip.SetKnot(1, 0, 0.0) || !strip.SetKnot(1, 1, 1.0) ||
	!strip.IsValid())
	return 1;

    // The oblique plane contains a ruling.  Its signed distances
    // decrease and then increase along the profile, crossing zero once.
    const ON_3dVector oblique(tol, -length, 0.0);
    const struct {
	int direction;
	double fraction;
	ON_3dVector normal;
    } sections[] = {
	{1, 0.0, ON_3dVector::ZAxis},
	{1, 0.5, ON_3dVector::ZAxis},
	{0, 0.25, ON_3dVector::XAxis},
	{0, 0.25, oblique},
	{1, -gap / width, ON_3dVector::ZAxis}
    };
    const ON_Interval extent(-SSI_AFFINE_PLANAR_HALF_EXTENT,
	SSI_AFFINE_PLANAR_HALF_EXTENT);
    for (const auto &section : sections) {
	const bool across = section.direction == 1;
	const ON_3dPoint intercept = across ?
	    ON_3dPoint(0.0, 0.0, section.fraction * width) :
	    ON_3dPoint(section.fraction * length, 0.0, 0.0);
	ON_PlaneSurface plane(ON_Plane(intercept, section.normal));
	if (!plane.SetExtents(0, extent) || !plane.SetExtents(1, extent))
	    return 1;
	const ON_Surface *surfaces[] = {&strip, &plane};
	for (int order = 0; order < 2; ++order) {
	    const ON_Surface *a = surfaces[order];
	    const ON_Surface *b = surfaces[1 - order];
	    ON_ClassArray<ON_SSX_EVENT> events;
	    const int expected = section.fraction < 0.0 ? 0 : 1;
	    const int count = ON_Intersect(a, b, events, tol,
		SSI_OVERLAP_TOLERANCE, SSI_FITTING_TOLERANCE);
	    if (count != expected || events.Count() != expected) {
		bu_log("open ruled section %d at %g, order %d: expected %d, got %d\n",
		    section.direction, section.fraction, order, expected, count);
		return 1;
	    }
	    if (!expected)
		continue;
	    const ON_SSX_EVENT &event = events[0];
	    if (!valid_ssi_curve("open section", event.m_curve3d) ||
		!valid_ssi_curve("first trim", event.m_curveA) ||
		!valid_ssi_curve("second trim", event.m_curveB) ||
		!coherent_ssi_event(event, a, b, ON_ZERO_TOLERANCE))
		return 1;
	    const ON_Curve *uv = order ? event.m_curveB : event.m_curveA;
	    const int varying = 1 - section.direction;
	    if (!ON_NearZero(uv->PointAtStart()[varying], ON_ZERO_TOLERANCE) ||
		!ON_NearZero(uv->PointAtEnd()[varying] - 1.0, ON_ZERO_TOLERANCE))
		return 1;
	}
    }
    return 0;
}


// The first wall has x = 2u - u^2, y = 4u + 4v - 2 and z = 6v.
// The reflected wall runs over different parameter intervals.
static int
check_reflected_strips()
{
    ON_NurbsSurface first(3, false, 3, 2, 3, 2);
    if (!first.MakeClampedUniformKnotVector(0) || !first.MakeClampedUniformKnotVector(1))
	return 1;
    for (int j = 0; j < 2; ++j) {
	for (int i = 0; i < 3; ++i) {
	    if (!first.SetCV(i, j, ON_3dPoint(i ? 1 : 0, 2 * i + 4 * j - 2, 6 * j)))
		return 1;
	}
    }
    ON_Xform mirror;
    mirror.Mirror(ON_3dPoint::Origin, ON_3dVector::YAxis);
    ON_NurbsSurface second(first);
    if (!second.Transform(mirror) || !second.SetDomain(0, -3.0, 5.0) ||
	!second.SetDomain(1, 2.0, 7.0))
	return 1;

    ON_Plane plane;
    if (!reflected_strip_plane(first, second, ON_ZERO_TOLERANCE, plane))
	return 1;
    for (bool swap : {false, true}) {
	const ON_Surface *a = swap ? &second : &first;
	const ON_Surface *b = swap ? &first : &second;
	ON_ClassArray<ON_SSX_EVENT> events;
	if (ON_Intersect(a, b, events, SSI_INTERSECTION_TOLERANCE,
		SSI_OVERLAP_TOLERANCE, SSI_FITTING_TOLERANCE) != 1 ||
	    events.Count() != 1 || events[0].m_type != ON_SSX_EVENT::ssx_transverse ||
	    !valid_ssi_curve("reflected section", events[0].m_curve3d) ||
	    !valid_ssi_curve("first strip", events[0].m_curveA) ||
	    !valid_ssi_curve("second strip", events[0].m_curveB) ||
	    !coherent_ssi_event(events[0], a, b, ON_ZERO_TOLERANCE))
	    return 1;
	const ON_Curve &curve = *events[0].m_curve3d;
	ON_3dPoint start = curve.PointAtStart(), end = curve.PointAtEnd();
	if (start.x > end.x)
	    std::swap(start, end);
	if (start.DistanceTo(ON_3dPoint(0, 0, 3)) > ON_ZERO_TOLERANCE ||
	    end.DistanceTo(ON_3dPoint(0.75, 0, 0)) > ON_ZERO_TOLERANCE ||
	    !oriented_ssi_event(events[0], a, b, curve.Domain().Mid()))
	    return 1;
    }

    // A stationary end can turn back after dehomogenization.
    // Here the return stays above y = 0 on both rails.
    ON_NurbsSurface rounded(first);
    const double past_end = std::nextafter(1.0, 2.0);
    if (!rounded.SetCV(1, 1, ON_3dPoint(past_end, 4, 6)))
	return 1;
    second = rounded;
    if (!second.Transform(mirror) ||
	!reflected_strip_plane(rounded, second, ON_ZERO_TOLERANCE, plane))
	return 1;

    // Move the turn to u = 0.9, with y = 4u + 4v - 4. At v = 0.1
    // the points u = 0.85 and 0.95 are mirror images off the plane.
    ON_NurbsSurface fold(first);
    const double x[] = {0, 1.125, 1};
    for (int j = 0; j < 2; ++j) {
	for (int i = 0; i < 3; ++i) {
	    if (!fold.SetCV(i, j, ON_3dPoint(x[i], 2 * i + 4 * j - 4, 6 * j)))
		return 1;
	}
    }
    second = fold;
    if (!second.Transform(mirror) ||
	reflected_strip_plane(fold, second, ON_ZERO_TOLERANCE, plane))
	return 1;

    // Fold the projection back on itself. The whole lower rail now
    // coincides in reverse order, including points outside the plane.
    for (int j = 0; j < 2; ++j) {
	if (!first.SetCV(2, j, ON_3dPoint(0, 4 * j + 2, 6 * j)))
	    return 1;
    }
    second = first;
    if (!second.Transform(mirror) ||
	reflected_strip_plane(first, second, ON_ZERO_TOLERANCE, plane))
	return 1;
    return 0;
}


// The two contacts of the section with the common rim are tangent.
// Each arc must include both contacts and have a consistent orientation.
static int
check_mirrored_ruled_sections()
{
    const double y = -1.5; // center of the common rim
    const double offset = 6.0;
    ON_NurbsSurface first, second;
    if (!make_tapered_surface(first, 0.0, y + offset) ||
	!make_tapered_surface(second, 0.0, y - offset))
	return 1;
    for (auto *wall : {&first, &second}) {
	if (!wall->SetDomain(0, -3.0, 5.0) || !wall->SetDomain(1, 2.0, 7.0))
	    return 1;
    }

    // The lowest point of the section solves 6(1-t) = 4(1-t) + 2.5t
    // on a ruling of height 12. The other midpoints bisect the rim.
    const double height = 12.0;
    const double base_radius = 4.0;
    const double rim_radius = 2.5;
    const double fraction = (offset - base_radius) / (offset - base_radius + rim_radius);
    const ON_3dPoint midpoints[] = {
	ON_3dPoint(4.5, y - rim_radius, height),
	ON_3dPoint(4.5, y + rim_radius, height),
	ON_3dPoint(3.0 + 1.5 * fraction, y, height * fraction)
    };
    constexpr int arcs = sizeof(midpoints) / sizeof(midpoints[0]);
    const ON_3dPoint left(1.0, y, height), right(8.0, y, height);
    for (bool reverse : {false, true}) {
	if (reverse && !(first.Reverse(1) && second.Reverse(1)))
	    return 1;
	for (bool swap : {false, true}) {
	    const ON_Surface *a = swap ? &second : &first;
	    const ON_Surface *b = swap ? &first : &second;
	    ON_ClassArray<ON_SSX_EVENT> events;
	    if (ON_Intersect(a, b, events, SSI_INTERSECTION_TOLERANCE,
		    SSI_OVERLAP_TOLERANCE, SSI_FITTING_TOLERANCE) != arcs ||
		events.Count() != arcs)
		return 1;

	    bool found[arcs] = {};
	    for (int i = 0; i < arcs; ++i) {
		const ON_SSX_EVENT &event = events[i];
		const ON_Curve *curve = event.m_curve3d;
		if (event.m_type != ON_SSX_EVENT::ssx_transverse ||
		    !valid_ssi_curve("model", curve) ||
		    !valid_ssi_curve("first wall", event.m_curveA) ||
		    !valid_ssi_curve("second wall", event.m_curveB) ||
		    !coherent_ssi_event(event, a, b, ON_ZERO_TOLERANCE))
		    return 1;

		ON_3dPoint start = curve->PointAtStart();
		ON_3dPoint finish = curve->PointAtEnd();
		if (start.x > finish.x)
		    std::swap(start, finish);
		const double t = curve->Domain().Mid();
		if (start.DistanceTo(left) > ON_ZERO_TOLERANCE ||
		    finish.DistanceTo(right) > ON_ZERO_TOLERANCE ||
		    !oriented_ssi_event(event, a, b, t))
		    return 1;
		const ON_3dPoint mid = curve->PointAt(t);
		for (int j = 0; j < arcs; ++j)
		    if (mid.DistanceTo(midpoints[j]) <= ON_ZERO_TOLERANCE)
			found[j] = true;
	    }
	    if (std::find(std::begin(found), std::end(found), false) != std::end(found))
		return 1;
	}
    }
    return 0;
}


// Equal base widths do not imply tangency at the crossing. Moving
// the upright along the horizontal bar changes which profile turns
// first. At the middle station both pairs of arcs share their tips.
static int
check_crossed_tapers()
{
    const double radius = 70.0;
    const double length = 40.0 * radius;
    const double taper = 0.1 * SSI_INTERSECTION_TOLERANCE;
    const auto bar = [&](ON_Brep &brep, const ON_3dPoint &base, const ON_3dVector &axis) {
	ON_NurbsSurface wall;
	const ON_Plane frame(base, axis, ON_3dVector::YAxis);
	ON_Plane top(frame);
	top.Translate(length * frame.zaxis);
	return loft_ellipses(wall, ON_Ellipse(frame, radius, radius),
	    ON_Ellipse(top, radius, radius + taper), 0.0) && brep.NewFace(wall);
    };
    ON_Brep horizontal;
    if (!bar(horizontal, ON_3dPoint(0, 0, length / 2), -ON_3dVector::ZAxis))
	return 1;
    for (double station : {0.25, 0.5, 0.75}) {
	ON_Brep vertical;
	if (!bar(vertical, ON_3dPoint(station * length, 0, 0), ON_3dVector::XAxis))
	    return 1;
	const bool contact = EQUAL(station, 0.5);
	for (bool swap : {false, true}) {
	    const auto &a = (swap ? vertical : horizontal).m_F[0];
	    const auto &b = (swap ? horizontal : vertical).m_F[0];
	    ON_ClassArray<ON_SSX_EVENT> events;
	    if (!brep_boolean_supporting_sections(a, b, events, SSI_INTERSECTION_TOLERANCE) ||
		events.Count() != (contact ? 8 : 4)) {
		bu_log("Incomplete tapered crossing at station %g (swap %d)\n", station, swap);
		return 1;
	    }
	    int ends[2][2] = {};
	    for (int i = 0; i < events.Count(); ++i) {
		const auto &event = events[i];
		const auto *curve = event.m_curve3d;
		if (event.m_type != ON_SSX_EVENT::ssx_transverse || !curve ||
		    !event.m_curveA || !event.m_curveB || !coherent_ssi_event(event, &a, &b) ||
		    !oriented_ssi_event(event, &a, &b, curve->Domain().Mid()))
		    return 1;
		for (const auto &p : {curve->PointAtStart(), curve->PointAtEnd()}) {
		    if (contact && std::fabs(p.y) > radius / 2)
			continue;
		    const double x = p.x - station * length, z = p.z - length / 2;
		    if (std::fabs(p.y) > SSI_FITTING_TOLERANCE ||
			std::fabs(std::fabs(x) - radius) > SSI_FITTING_TOLERANCE ||
			std::fabs(std::fabs(z) - radius) > SSI_FITTING_TOLERANCE)
			return 1;
		    ++ends[x > 0][z > 0];
		}
	    }
	    for (const auto &row : ends)
		for (int count : row)
		    if (count != 2)
			return 1;
	}
    }
    return 0;
}


// In a slice at height fraction t, divide both profiles by 1+t.
// The outer circle has radius 5, the inner ellipse has radii 1,4
// and its center is displaced by h = 6t/(1+t). The quadratic
// 15c^2 - 2hc + 9 - h^2 vanishes at c = 0 and 2/5 on the rim.
// Its roots meet when h = 3 sqrt(15)/4.
static int
check_taper_turn()
{
    const double height = 10.0;
    const auto wall = [height](ON_NurbsSurface &surface, double a, double b, double shift) {
	ON_Plane base(ON_3dPoint::Origin, ON_3dVector::ZAxis);
	ON_Plane top(ON_3dPoint(shift, 0, height), ON_3dVector::ZAxis);
	return loft_ellipses(surface, ON_Ellipse(base, a, b), ON_Ellipse(top, 2*a, 2*b), 0.0);
    };
    ON_NurbsSurface outer, inner;
    if (!wall(outer, 5, 5, 0) || !wall(inner, 1, 4, 6) ||
	!inner.SetDomain(0, -2, 3) || !outer.SetDomain(1, 3, 7))
	return 1;

    const double h = 3.0 * std::sqrt(15.0) / 4.0;
    const double turn = height * h / (6.0 - h);
    const double rim_cosine = 2.0 / 5.0;
    const double rim_sine = std::sqrt(1.0 - rim_cosine*rim_cosine);
    for (bool reverse : {false, true}) {
	if (reverse && !(outer.Reverse(1) && inner.Reverse(1)))
	    return 1;
	for (bool swap : {false, true}) {
	    const ON_Surface *a = swap ? &inner : &outer;
	    const ON_Surface *b = swap ? &outer : &inner;
	    ON_ClassArray<ON_SSX_EVENT> events;
	    if (ON_Intersect(a, b, events, SSI_INTERSECTION_TOLERANCE,
		    SSI_OVERLAP_TOLERANCE, SSI_FITTING_TOLERANCE) != 2 || events.Count() != 2)
		return 1;

	    bool found[2] = {};
	    for (int i = 0; i < events.Count(); ++i) {
		const auto &event = events[i];
		const ON_Curve *curve = event.m_curve3d;
		if (event.m_type != ON_SSX_EVENT::ssx_transverse ||
		    !valid_ssi_curve("model", curve) || !valid_ssi_curve("first wall", event.m_curveA) ||
		    !valid_ssi_curve("second wall", event.m_curveB) || !coherent_ssi_event(event, a, b))
		    return 1;
		ON_3dPoint p = curve->PointAtStart(), q = curve->PointAtEnd();
		if (p.x > q.x)
		    std::swap(p, q);
		const double mid = curve->Domain().Mid();
		const int side = p.y > 0.0 ? 1 : -1;
		if (p.DistanceTo(ON_3dPoint(6, side*8, height)) > SSI_FITTING_TOLERANCE ||
		    q.DistanceTo(ON_3dPoint(6 + 2*rim_cosine, side*8*rim_sine, height)) > SSI_FITTING_TOLERANCE ||
		    std::fabs(curve->PointAt(mid).z - turn) > SSI_FITTING_TOLERANCE ||
		    !oriented_ssi_event(event, a, b, mid))
		    return 1;
		found[side > 0] = true;
	    }
	    if (!found[0] || !found[1])
		return 1;
	}
    }
    return 0;
}


static int
check_transverse_ruled_section()
{
    const ON_Plane section(ON_3dPoint(3.0, -2.0, 6.0),
	ON_3dVector(0.25, 0.125, 1.0));
    ON_PlaneSurface plane(section);
    const ON_Interval extent(-32.0, 32.0);
    if (!plane.SetExtents(0, extent) || !plane.SetExtents(1, extent))
	return 1;

    /* The section must traverse the entire profile even when the seam
     * lies inside a Bezier span.  Neither UV domain is normalized. */
    const ON_Interval profile(-3.0, 5.0);
    const ON_Interval ruling(2.0, 7.0);
    for (double seam : {0.0, 0.125}) {
	ON_NurbsSurface strip;
	if (!make_tapered_surface(strip, seam) ||
	    !strip.SetDomain(0, profile.Min(), profile.Max()) ||
	    !strip.SetDomain(1, ruling.Min(), ruling.Max()))
	    return 1;
	for (int axis = 0; axis < 2; ++axis) {
	    if (axis && !strip.Transpose())
		return 1;
	    const ON_Surface *surfaces[] = {&strip, &plane};
	    for (int order = 0; order < 2; ++order) {
		const ON_Surface *a = surfaces[order];
		const ON_Surface *b = surfaces[1 - order];
		ON_ClassArray<ON_SSX_EVENT> events;
		if (ON_Intersect(a, b, events, SSI_INTERSECTION_TOLERANCE,
			SSI_OVERLAP_TOLERANCE, SSI_FITTING_TOLERANCE) != 1 ||
		    events.Count() != 1)
		    return 1;
		const ON_SSX_EVENT &event = events[0];
		const ON_Curve *uv = order ? event.m_curveB : event.m_curveA;
		if (event.m_type != ON_SSX_EVENT::ssx_transverse ||
		    !valid_ssi_curve("section", event.m_curve3d) ||
		    !valid_ssi_curve("plane", order ? event.m_curveA : event.m_curveB) ||
		    !valid_ssi_curve("strip", uv) || !event.m_curve3d->IsClosed() ||
		    !coherent_ssi_event(event, a, b, ON_ZERO_TOLERANCE))
		    return 1;
		ON_Interval covered(uv->PointAtStart()[axis], uv->PointAtEnd()[axis]);
		covered.MakeIncreasing();
		if (!ON_NearZero(covered.Min() - profile.Min(), ON_ZERO_TOLERANCE) ||
		    !ON_NearZero(covered.Max() - profile.Max(), ON_ZERO_TOLERANCE))
		    return 1;
	    }
	}
    }
    return 0;
}


static int
check_planar_oblique_tapered_ruled_events()
{
    ON_NurbsSurface ruled_surface;
    if (!make_tapered_surface(ruled_surface, 0.0))
	return 1;

    /* y = -0.5 + z/12 cuts every elliptical transverse section twice, but
     * neither branch is a constant transverse parameter or a complete
     * ruling. */
    const ON_Plane section_plane(ON_3dPoint(0.0, -0.5, 0.0),
	ON_3dVector::XAxis, ON_3dVector(0.0, 1.0, 12.0));
    if (!section_plane.IsValid())
	return 1;
    ON_PlaneSurface plane_surface(section_plane);
    if (!plane_surface.SetExtents(0, ON_Interval(-32.0, 32.0)) ||
	!plane_surface.SetExtents(1, ON_Interval(-32.0, 32.0)))
    {
	return 1;
    }

    ON_Interval ruling_domain = ruled_surface.Domain(1);
    ruling_domain.MakeIncreasing();
    int failures = 0;
    for (int reverse_order = 0; reverse_order < 2; ++reverse_order) {
	const ON_Surface *surfaceA = reverse_order ?
	    static_cast<const ON_Surface *>(&ruled_surface) :
	    static_cast<const ON_Surface *>(&plane_surface);
	const ON_Surface *surfaceB = reverse_order ?
	    static_cast<const ON_Surface *>(&plane_surface) :
	    static_cast<const ON_Surface *>(&ruled_surface);
	ON_ClassArray<ON_SSX_EVENT> events;
	const int result = ON_Intersect(surfaceA, surfaceB, events,
	    SSI_INTERSECTION_TOLERANCE, SSI_OVERLAP_TOLERANCE,
	    SSI_FITTING_TOLERANCE);
	if (result != 2 || events.Count() != 2) {
	    bu_log("oblique tapered planar-ruled SSI returned %d events "
		"instead of two in order %d\n", result, reverse_order);
	    failures++;
	    continue;
	}

	for (int event_index = 0; event_index < events.Count(); ++event_index) {
	    const ON_SSX_EVENT &event = events[event_index];
	    const ON_Curve *plane_curve = reverse_order ? event.m_curveB :
		event.m_curveA;
	    const ON_Curve *ruled_curve = reverse_order ? event.m_curveA :
		event.m_curveB;
	    if (event.m_type != ON_SSX_EVENT::ssx_transverse ||
		!valid_ssi_curve("oblique tapered planar-ruled 3D",
		    event.m_curve3d) ||
		!valid_ssi_curve("oblique tapered planar-ruled plane",
		    plane_curve) ||
		!valid_ssi_curve("oblique tapered planar-ruled surface",
		    ruled_curve) ||
		event.m_curve3d->IsClosed() || plane_curve->IsClosed() ||
		ruled_curve->IsClosed() ||
		!coherent_ssi_event(event, surfaceA, surfaceB))
	    {
		failures++;
		continue;
	    }

	    const ON_3dPoint ruled_start = ruled_curve->PointAtStart();
	    const ON_3dPoint ruled_end = ruled_curve->PointAtEnd();
	    const double endpoint_min = std::min(ruled_start.y,
		ruled_end.y);
	    const double endpoint_max = std::max(ruled_start.y,
		ruled_end.y);
	    if (std::fabs(endpoint_min - ruling_domain.Min()) >
		    SSI_INTERSECTION_TOLERANCE ||
		std::fabs(endpoint_max - ruling_domain.Max()) >
		    SSI_INTERSECTION_TOLERANCE)
	    {
		bu_log("oblique tapered planar-ruled SSI event %d did not "
		    "span the ruling domain in order %d\n", event_index,
		    reverse_order);
		failures++;
	    }
	}
    }
    return failures;
}


// Cutting a cylinder off axis used to lose part of one generator or
// leave a gap between fragments of an oblique section. Each branch
// must reach both rims in 3D and in the original revolution chart.
static int
check_cylinder_sections()
{
    const double half_height = 10.0;
    const double radius = 10.0;
    const double offset = 1.0;
    const double tilt = ON_PI / 9.0;
    const ON_3dPoint base(0.0, 0.0, -half_height);
    const ON_Cylinder cylinder(ON_Circle(base, radius), 2.0 * half_height);
    std::unique_ptr<ON_RevSurface> wall(cylinder.RevSurfaceForm());
    if (!wall || !wall->SetDomain(0, 0.0, 2.0 * ON_PI * radius))
	return 1;
    const ON_Interval broad(-2.0 * radius, 2.0 * radius);
    const ON_Interval narrow(-offset, offset);
    for (double angle : {tilt, 0.0}) {
	// Also exercise the opposite order of profile and rotation domains.
	if (ZERO(angle) && !wall->Transpose())
	    return 1;
	ON_PlaneSurface plane(ON_Plane(ON_3dPoint(offset, 0.0, 0.0), ON_3dVector::XAxis));
	if (!plane.Rotate(angle, ON_3dVector::YAxis, ON_3dPoint::Origin) ||
	    !plane.SetExtents(0, broad) || !plane.SetExtents(1, broad))
	    return 1;

	for (bool swap : {false, true}) {
	    const ON_Surface *a = wall.get(), *b = &plane;
	    if (swap)
		std::swap(a, b);
	    ON_ClassArray<ON_SSX_EVENT> events;
	    if (ON_Intersect(a, b, events, SSI_INTERSECTION_TOLERANCE,
		    SSI_OVERLAP_TOLERANCE, SSI_FITTING_TOLERANCE) != 2 ||
		events.Count() != 2) {
		bu_log("Expected two cylinder sections at angle %g, got %d\n", angle, events.Count());
		return 1;
	    }
	    bool positive = false, negative = false;
	    for (int i = 0; i < events.Count(); ++i) {
		const ON_SSX_EVENT &event = events[i];
		const ON_Curve *curve = event.m_curve3d;
		if (event.m_type != ON_SSX_EVENT::ssx_transverse ||
		    !valid_ssi_curve("model", curve) ||
		    !valid_ssi_curve("first", event.m_curveA) ||
		    !valid_ssi_curve("second", event.m_curveB) ||
		    !coherent_ssi_event(event, a, b))
		    return 1;
		const double span = fabs(curve->PointAtEnd().z - curve->PointAtStart().z);
		if (fabs(span - 2.0 * half_height) > ON_ZERO_TOLERANCE)
		    return 1;
		const double t = curve->Domain().Mid();
		if (!oriented_ssi_event(event, a, b, t)) {
		    bu_log("Reversed cylinder section at angle %g\n", angle);
		    return 1;
		}
		const double y = curve->PointAt(t).y;
		positive = positive || y > 0.0;
		negative = negative || y < 0.0;
	    }
	    if (!positive || !negative)
		return 1;
	}
	// A bounded patch near the axis cannot reach the cylinder wall.
	ON_ClassArray<ON_SSX_EVENT> miss;
	if (!plane.SetExtents(0, narrow) || !plane.SetExtents(1, narrow) ||
	    ON_Intersect(&plane, wall.get(), miss, SSI_INTERSECTION_TOLERANCE) != 0 ||
	    miss.Count())
	    return 1;
    }
    return 0;
}


// A planet-scale meridian can lose a near-equator root when intersected
// against a synthetic plane surface spanning the entire sphere.
static int
check_large_latitude()
{
    const double km = 1.0e6;
    const double radius = 1210.0 * km;
    std::unique_ptr<ON_RevSurface> sphere(ON_Sphere(ON_3dPoint::Origin, radius).RevSurfaceForm(false));
    std::unique_ptr<ON_NurbsCurve> meridian(ON_NurbsCurve::New());
    if (!sphere || !sphere->m_curve || !sphere->m_curve->GetNurbForm(*meridian))
	return 1;
    delete sphere->m_curve;
    sphere->m_curve = meridian.release();

    // A trimmed bilinear patch can retain a few units of roundoff
    // at the fourth corner even when all four points lie on z = km.
    ON_NurbsSurface plane;
    const double shift = 4.0 * ON_EPSILON * radius;
    if (!make_affine_planar_surface(plane, ON_3dPoint(-radius, -radius, km),
	    ON_3dVector(2.0 * radius, 0.0, 0.0), ON_3dVector(0.0, 2.0 * radius, 0.0)) ||
	!plane.SetCV(1, 1, ON_3dPoint(radius + shift, radius, km)))
	return 1;
    ON_ClassArray<ON_SSX_EVENT> events;
    if (ON_Intersect(&plane, sphere.get(), events, SSI_INTERSECTION_TOLERANCE,
	    SSI_OVERLAP_TOLERANCE, SSI_FITTING_TOLERANCE) != 1 || events.Count() != 1 ||
	!ON_ArcCurve::Cast(events[0].m_curve3d) || !events[0].m_curve3d->IsClosed() ||
	!ON_LineCurve::Cast(events[0].m_curveB) ||
	!coherent_ssi_event(events[0], &plane, sphere.get(), SSI_INTERSECTION_TOLERANCE)) {
	bu_log("Lost the circular section of a large rational meridian\n");
	return 1;
    }
    return 0;
}


static int
check_planar_revolution_events()
{
    static const double radius = 5.0;
    static const double half_length = 20.0;
    const ON_3dPoint base(0.0, -half_length, 0.0);
    const ON_Plane cylinder_plane(base, ON_3dVector::YAxis);
    const ON_Cylinder cylinder(ON_Circle(cylinder_plane, radius),
	2.0 * half_length);
    std::unique_ptr<ON_RevSurface> revolution(cylinder.RevSurfaceForm());
    if (!revolution || !revolution->SetDomain(0, 0.0,
	    2.0 * ON_PI * radius) || !revolution->IsValid())
    {
	return 1;
    }

    const ON_Plane section_plane(ON_3dPoint(0.0, -10.0, 0.0),
	ON_3dVector::YAxis);
    ON_PlaneSurface plane_surface(section_plane);
    if (!plane_surface.SetExtents(0, ON_Interval(-10.0, 10.0)) ||
	!plane_surface.SetExtents(1, ON_Interval(-10.0, 10.0)))
    {
	return 1;
    }

    int failures = 0;
    for (int reverse_order = 0; reverse_order < 2; ++reverse_order) {
	const ON_Surface *surfaceA = reverse_order ?
	    static_cast<const ON_Surface *>(revolution.get()) :
	    static_cast<const ON_Surface *>(&plane_surface);
	const ON_Surface *surfaceB = reverse_order ?
	    static_cast<const ON_Surface *>(&plane_surface) :
	    static_cast<const ON_Surface *>(revolution.get());
	ON_ClassArray<ON_SSX_EVENT> events;
	const int result = ON_Intersect(surfaceA, surfaceB, events,
	    SSI_INTERSECTION_TOLERANCE, SSI_OVERLAP_TOLERANCE,
	    SSI_FITTING_TOLERANCE);
	if (result != 1 || events.Count() != 1) {
	    bu_log("planar-revolution SSI returned %d events instead of one "
		"in order %d\n", result, reverse_order);
	    failures++;
	    continue;
	}

	const ON_SSX_EVENT &event = events[0];
	const ON_Curve *plane_curve = reverse_order ? event.m_curveB :
	    event.m_curveA;
	const ON_Curve *revolution_curve = reverse_order ? event.m_curveA :
	    event.m_curveB;
	if (!valid_ssi_curve("planar-revolution 3D", event.m_curve3d) ||
	    !valid_ssi_curve("planar-revolution plane", plane_curve) ||
	    !valid_ssi_curve("planar-revolution surface", revolution_curve) ||
	    !event.m_curve3d->IsClosed() || !plane_curve->IsClosed() ||
	    !coherent_ssi_event(event, surfaceA, surfaceB))
	{
	    failures++;
	    continue;
	}

	const ON_3dPoint start = revolution_curve->PointAtStart();
	const ON_3dPoint end = revolution_curve->PointAtEnd();
	const ON_3dPoint lifted_start = revolution->PointAt(start.x, start.y);
	const ON_3dPoint lifted_end = revolution->PointAt(end.x, end.y);
	if (lifted_start.DistanceTo(lifted_end) >
	    SSI_INTERSECTION_TOLERANCE)
	{
	    bu_log("planar-revolution SSI did not preserve the closed "
		"rotation isocurve in order %d\n", reverse_order);
	    failures++;
	}
    }
    return failures;
}


static bool
make_elliptical_revolution(ON_RevSurface &surface)
{
    const ON_Plane profile_plane(ON_3dPoint(8.0, 0.0, 0.0),
	ON_3dVector::XAxis, ON_3dVector::ZAxis);
    const ON_Ellipse profile_ellipse(profile_plane, 3.0, 2.0);
    ON_NurbsCurve *profile = ON_NurbsCurve::New();
    if (!profile_plane.IsValid() ||
	profile_ellipse.GetNurbForm(*profile) == 0 || !profile->IsValid())
    {
	delete profile;
	return false;
    }

    surface.m_curve = profile;
    surface.m_axis = ON_Line(ON_3dPoint::Origin,
	ON_3dPoint(0.0, 0.0, 1.0));
    surface.m_angle = ON_Interval(0.0, 2.0 * ON_PI);
    surface.m_t = surface.m_angle;
    surface.m_bTransposed = false;
    surface.BoundingBox();
    return surface.IsValid() && surface.IsClosed(0) && surface.IsClosed(1);
}


static int
check_revolution_patch_overlap()
{
    // The tangent at each pole has zero rise. Both poles are
    // beyond the heights swept by the middle band.
    ON_RevSurface full;
    if (!make_elliptical_revolution(full) ||
	!full.Trim(1, ON_Interval(0.5 * ON_PI, 1.5 * ON_PI)))
	return 1;

    // Both meridians can retain the stationary ends. No height
    // adjustment is needed if the complete profiles agree.
    ON_RevSurface copy(full);
    if (!coincident_revolution_patches(&full, &copy, ON_ZERO_TOLERANCE)) {
	bu_log("Stationary ends hid identical monotone meridians\n");
	return 1;
    }
    // Flattening the first span still gives nondecreasing heights
    // but sweeps more than one circle at the same height.
    auto *flat = ON_NurbsCurve::Cast(copy.m_curve);
    ON_3dPoint level_point;
    if (!flat || !flat->GetCV(2, level_point))
	return 1;
    level_point.z = flat->PointAtStart().z;
    if (!flat->SetCV(2, level_point) ||
	coincident_revolution_patches(&copy, &copy, ON_ZERO_TOLERANCE)) {
	bu_log("Accepted a complete span at a single height\n");
	return 1;
    }

    ON_RevSurface band(full);
    if (!band.Trim(1, ON_Interval(0.75 * ON_PI, 1.25 * ON_PI)) ||
	!coincident_revolution_patches(&full, &band, ON_ZERO_TOLERANCE) ||
	!coincident_revolution_patches(&band, &full, ON_ZERO_TOLERANCE)) {
	bu_log("A distant pole hid a common revolution band\n");
	return 1;
    }

    // Keep the band identical but return to its height beyond
    // a new knot. A second crossing there must remain possible.
    ON_NurbsCurve *path_to_pole = ON_NurbsCurve::Cast(full.m_curve);
    ON_3dPoint tip;
    if (!path_to_pole ||
	!path_to_pole->InsertKnot(band.m_curve->Domain().Max(), path_to_pole->Degree()) ||
	!path_to_pole->GetCV(path_to_pole->CVCount() - 1, tip))
	return 1;
    tip.z = band.m_curve->PointAtStart().z;
    if (!path_to_pole->SetCV(path_to_pole->CVCount() - 1, tip) ||
	coincident_revolution_patches(&full, &band, ON_ZERO_TOLERANCE)) {
	bu_log("Discarded a folded continuation at a shared height\n");
	return 1;
    }

    ON_RevSurface first, second;
    if (!make_elliptical_revolution(first) || !make_elliptical_revolution(second))
	return 1;

    // Crop the angle as well as the meridian. A restriction to one
    // Bezier span has no interior knots left to identify its source.
    const ON_Interval quadrant(0.0, ON_PI / 2.0);
    const double early = quadrant.ParameterAt(0.25);
    const double late = quadrant.ParameterAt(0.75);
    if (!first.Trim(0, ON_Interval(0.0, ON_PI)) ||
	!second.Trim(0, ON_Interval(ON_PI / 2.0, 2.0 * ON_PI)) ||
	!first.Trim(1, ON_Interval(early, late)) ||
	!second.Trim(1, ON_Interval(quadrant.Mid(), quadrant.ParameterAt(0.875))) ||
	!coincident_revolution_patches(&first, &second, ON_ZERO_TOLERANCE) ||
	!coincident_revolution_patches(&second, &first, ON_ZERO_TOLERANCE))
    {
	bu_log("Failed to recognize two cropped portions of one revolution\n");
	return 1;
    }

    ON_RevSurface changed(second);
    changed.m_axis.to.x += SSI_INTERSECTION_TOLERANCE;
    if (coincident_revolution_patches(&first, &changed, ON_ZERO_TOLERANCE))
	return 1;

    // The common interval starts just before a knot on one profile.
    // The other profile has no corresponding knot. Preserve the short
    // span when comparing the curves in either order.
    ON_RevSurface divided(first);
    auto *path = ON_NurbsCurve::Cast(divided.m_curve);
    const double cut = quadrant.Mid() + ON_ZERO_TOLERANCE * 0.5;
    if (!path || !path->InsertKnot(cut, path->Degree()) ||
	!coincident_revolution_patches(&divided, &second, ON_ZERO_TOLERANCE) ||
	!coincident_revolution_patches(&second, &divided, ON_ZERO_TOLERANCE))
    {
	bu_log("Lost an overlap at a meridian knot\n");
	return 1;
    }
    // Even a fold outside the common knot interval can bring a
    // different circle back into the shared range of heights.
    ON_3dPoint start = path->PointAtStart();
    start.z = path->PointAtEnd().z;
    if (!path->SetCV(0, start) ||
	coincident_revolution_patches(&divided, &second, ON_ZERO_TOLERANCE))
	return 1;

    changed = second;
    auto *arc = ON_NurbsCurve::Cast(changed.m_curve);
    ON_3dPoint control;
    if (!arc || !arc->GetCV(1, control))
	return 1;
    // A weight change can preserve every Euclidean pole while
    // changing the profile between two common endpoints.
    const double weight = arc->Weight(1) * 2.0;
    if (!arc->SetCV(1, ON_4dPoint(control.x * weight, control.y * weight,
		control.z * weight, weight)) ||
	coincident_revolution_patches(&first, &changed, ON_ZERO_TOLERANCE))
    {
	bu_log("Accepted different rational profiles on one axis\n");
	return 1;
    }
    // A folded meridian can revisit the same height. Even identical
    // profiles then need the general intersection checks.
    control.z = 2.0 * arc->PointAtStart().z - arc->PointAtEnd().z;
    if (!arc->SetCV(1, control) ||
	coincident_revolution_patches(&changed, &changed, ON_ZERO_TOLERANCE))
    {
	bu_log("Accepted a revolution with a folded profile\n");
	return 1;
    }
    return 0;
}


static int
check_planar_elliptical_revolution_events()
{
    ON_RevSurface revolution;
    if (!make_elliptical_revolution(revolution))
	return 1;

    ON_PlaneSurface plane_surface(ON_Plane(ON_3dPoint::Origin,
	ON_3dVector::ZAxis));
    if (!plane_surface.SetExtents(0, ON_Interval(-16.0, 16.0)) ||
	!plane_surface.SetExtents(1, ON_Interval(-16.0, 16.0)))
    {
	return 1;
    }

    int failures = 0;
    for (int reverse_order = 0; reverse_order < 2; ++reverse_order) {
	const ON_Surface *surfaceA = reverse_order ?
	    static_cast<const ON_Surface *>(&revolution) :
	    static_cast<const ON_Surface *>(&plane_surface);
	const ON_Surface *surfaceB = reverse_order ?
	    static_cast<const ON_Surface *>(&plane_surface) :
	    static_cast<const ON_Surface *>(&revolution);
	ON_ClassArray<ON_SSX_EVENT> events;
	const int result = ON_Intersect(surfaceA, surfaceB, events,
	    SSI_INTERSECTION_TOLERANCE, SSI_OVERLAP_TOLERANCE,
	    SSI_FITTING_TOLERANCE);
	if (result != 2 || events.Count() != 2) {
	    bu_log("planar-elliptical-revolution SSI returned %d events "
		"instead of two in order %d\n", result, reverse_order);
	    failures++;
	    continue;
	}

	bool inner_circle = false;
	bool outer_circle = false;
	for (int event_index = 0; event_index < events.Count(); ++event_index) {
	    const ON_SSX_EVENT &event = events[event_index];
	    const ON_Curve *plane_curve = reverse_order ? event.m_curveB :
		event.m_curveA;
	    if (event.m_type != ON_SSX_EVENT::ssx_transverse ||
		!valid_ssi_curve("planar-elliptical-revolution 3D",
		    event.m_curve3d) ||
		!valid_ssi_curve("planar-elliptical-revolution plane",
		    plane_curve) ||
		!event.m_curve3d->IsClosed() || !plane_curve->IsClosed() ||
		!coherent_ssi_event(event, surfaceA, surfaceB))
	    {
		failures++;
		continue;
	    }

	    const ON_3dPoint point = event.m_curve3d->PointAt(
		event.m_curve3d->Domain().Mid());
	    const double radius = std::sqrt(point.x * point.x +
		point.y * point.y);
	    if (std::fabs(point.z) > SSI_FITTING_TOLERANCE) {
		failures++;
	    } else if (std::fabs(radius - 5.0) <=
		SSI_FITTING_TOLERANCE) {
		inner_circle = true;
	    } else if (std::fabs(radius - 11.0) <=
		SSI_FITTING_TOLERANCE) {
		outer_circle = true;
	    } else {
		bu_log("planar-elliptical-revolution SSI returned radius %g\n",
		    radius);
		failures++;
	    }
	}
	if (!inner_circle || !outer_circle) {
	    bu_log("planar-elliptical-revolution SSI omitted a circle in "
		"order %d\n", reverse_order);
	    failures++;
	}
    }
    return failures;
}


static int
check_narrow_planar_section(double offset, const ON_Interval &heights, int expected)
{
    const double major_radius = 315.5;
    const double minor_radius = 115.0;
    const double half_width = 3.0;
    ON_Torus torus(ON_Plane(ON_3dPoint::Origin, ON_3dVector::ZAxis),
	major_radius, minor_radius);
    std::unique_ptr<ON_RevSurface> revolution(torus.RevSurfaceForm());
    const ON_Plane frame(ON_3dPoint(0.0, offset, 0.0),
	ON_3dVector::XAxis, ON_3dVector::ZAxis);
    ON_PlaneSurface strip(frame);
    if (!revolution || !revolution->IsValid() ||
	!strip.SetExtents(0, ON_Interval(-half_width, half_width)) ||
	!strip.SetExtents(1, heights))
	return 1;

    const ON_Surface *surfaces[] = {&strip, revolution.get()};
    for (int order = 0; order < 2; ++order) {
	const ON_Surface *a = surfaces[order];
	const ON_Surface *b = surfaces[1 - order];
	ON_ClassArray<ON_SSX_EVENT> events;
	const int count = ON_Intersect(a, b, events, SSI_INTERSECTION_TOLERANCE,
	    SSI_OVERLAP_TOLERANCE, SSI_FITTING_TOLERANCE);
	if (count != expected || events.Count() != expected) {
	    bu_log("expected %d transverse strip sections, got %d in order %d\n",
		expected, count, order);
	    return 1;
	}
	int upper = 0;
	for (int i = 0; i < count; ++i) {
	    const ON_SSX_EVENT &event = events[i];
	    const ON_Curve *curve = event.m_curve3d;
	    if (event.m_type != ON_SSX_EVENT::ssx_transverse ||
		!curve || !event.m_curveA || !event.m_curveB ||
		!coherent_ssi_event(event, a, b))
		return 1;
	    const ON_3dPoint start = curve->PointAtStart();
	    const ON_3dPoint end = curve->PointAtEnd();
	    if (!NEAR_EQUAL(std::fabs(end.x - start.x), 2.0 * half_width,
		    SSI_INTERSECTION_TOLERANCE) || start.z * end.z <= 0.0) {
		bu_log("strip section missed a rim or switched branches in order %d\n", order);
		return 1;
	    }
	    if (start.z > 0.0)
		++upper;
	}
	if (upper != 1)
	    return 1;
    }
    return 0;
}


static int
check_planar_torus_events(const ON_RevSurface &torus, ON_3dVector plane_normal,
    double plane_offset, int expected_event_count)
{
    if (!plane_normal.Unitize())
	return 1;

    const ON_3dPoint plane_origin = ON_3dPoint::Origin +
	plane_offset * plane_normal;
    const ON_Plane section_plane(plane_origin, plane_normal);
    ON_PlaneSurface plane_surface(section_plane);
    if (!section_plane.IsValid() ||
	!plane_surface.SetExtents(0, ON_Interval(-1.0, 1.0)) ||
	!plane_surface.SetExtents(1, ON_Interval(-1.0, 1.0)))
    {
	return 1;
    }

    const ON_Surface *surfaces[] = {&plane_surface, &torus};
    int failures = 0;
    for (int reverse_order = 0; reverse_order < 2; ++reverse_order) {
	const ON_Surface *surfaceA = surfaces[reverse_order];
	const ON_Surface *surfaceB = surfaces[1 - reverse_order];
	ON_ClassArray<ON_SSX_EVENT> events;
	const int result = ON_Intersect(surfaceA, surfaceB, events,
	    SSI_INTERSECTION_TOLERANCE, SSI_OVERLAP_TOLERANCE,
	    SSI_FITTING_TOLERANCE);
	if (result != expected_event_count ||
	    events.Count() != expected_event_count)
	{
	    bu_log("plane-torus SSI returned %d events instead of "
		"%d in order %d\n", result, expected_event_count,
		reverse_order);
	    failures++;
	    continue;
	}

	for (int event_index = 0; event_index < events.Count(); ++event_index) {
	    const ON_SSX_EVENT &event = events[event_index];
	    if (event.m_type != ON_SSX_EVENT::ssx_transverse ||
		!valid_ssi_curve("plane-torus 3D", event.m_curve3d) ||
		!valid_ssi_curve("plane-torus surface A",
		    event.m_curveA) ||
		!valid_ssi_curve("plane-torus surface B",
		    event.m_curveB) ||
		!coherent_ssi_event(event, surfaceA, surfaceB))
	    {
		bu_log("Invalid plane-torus section %d (type %d) in order %d\n",
		    event_index, static_cast<int>(event.m_type), reverse_order);
		failures++;
		continue;
	    }

	    if (!oriented_ssi_event(event, surfaceA, surfaceB, event.m_curve3d->Domain().Min())) {
		bu_log("Reversed plane-torus section %d in order %d\n", event_index, reverse_order);
		failures++;
	    }

	    const ON_3dPoint endpoints[2] = {
		event.m_curve3d->PointAtStart(),
		event.m_curve3d->PointAtEnd()
	    };
	    for (int endpoint_index = 0; endpoint_index < 2;
		 ++endpoint_index)
	    {
		int match_count = 0;
		for (int peer_index = 0; peer_index < events.Count();
		     ++peer_index)
		{
		    const ON_SSX_EVENT &peer = events[peer_index];
		    const ON_3dPoint peer_endpoints[2] = {
			peer.m_curve3d->PointAtStart(),
			peer.m_curve3d->PointAtEnd()
		    };
		    for (int peer_endpoint = 0; peer_endpoint < 2;
			 ++peer_endpoint)
		    {
			if (peer_index == event_index &&
			    peer_endpoint == endpoint_index)
			{
			    continue;
			}
			if (endpoints[endpoint_index].DistanceTo(
				peer_endpoints[peer_endpoint]) <=
			    SSI_INTERSECTION_TOLERANCE)
			{
			    match_count++;
			}
		    }
		}
		if (match_count != 1) {
		    bu_log("plane-torus SSI endpoint has %d peers "
			"instead of one in order %d\n", match_count,
			reverse_order);
		    failures++;
		}
	    }
	}
    }
    return failures;
}


// A bounded displacement of the center circles leaves positive
// clearance even with opposite axis orientations. Moving one center
// beyond that clearance must still let the general solver run.
static int
check_nested_tori()
{
    const double major = 10.0;
    const double outer_radius = 9.0, inner_radius = 8.0;
    const double clearance = outer_radius - inner_radius;
    const ON_Plane frame(ON_3dPoint::Origin, ON_3dVector::ZAxis);
    const ON_Torus outer(frame, major, outer_radius);
    std::unique_ptr<ON_RevSurface> a(outer.RevSurfaceForm());
    if (!a || !a->IsValid())
	return 1;
    for (bool nested : {true, false}) {
	const double offset = nested ? 0.5 * clearance : 2.0 * clearance;
	const ON_Plane shifted(ON_3dPoint(offset, 0.0, 0.0), -ON_3dVector::ZAxis);
	const ON_Torus inner(shifted, major, inner_radius);
	std::unique_ptr<ON_RevSurface> b(inner.RevSurfaceForm());
	if (!b || !b->IsValid() || !b->Transpose())
	    return 1;
	for (bool reverse : {true, false}) {
	    // One candidate suffices to test exclusion. Intersecting
	    // tubes can legitimately need subdivision beyond this limit.
	    brlcad::SetIntersectionWorkBudget(brlcad::CreateIntersectionWorkBudget(1));
	    ON_ClassArray<ON_SSX_EVENT> events;
	    const int count = ON_Intersect(reverse ? a.get() : b.get(),
		reverse ? b.get() : a.get(), events, SSI_INTERSECTION_TOLERANCE);
	    brlcad::ClearIntersectionWorkBudget();
	    const bool separated = count == 0 && events.Count() == 0;
	    if (nested != separated || (count < 0 && count != BREP_SSI_BUDGET_EXCEEDED)) {
		bu_log("Unexpected torus intersection result %d (nested %d)\n",
		    count, nested);
		return 1;
	    }
	}
    }
    return 0;
}


static int
check_torus_sections()
{
    const ON_Plane frame(ON_3dPoint::Origin, ON_3dVector::ZAxis);
    const ON_Torus ring(frame, 0.5, 0.01);
    std::unique_ptr<ON_RevSurface> torus(ring.RevSurfaceForm());
    if (!torus || !torus->IsValid())
	return 1;
    int failures = check_planar_torus_events(*torus, ON_3dVector(1.0, -1.0, 0.0),
	0.0072, 2 * torus->m_curve->SpanCount());

    // A shallow oval crosses the profile seam once on each half.
    // Moving it off the meridian adds two rotation seam parameters.
    const double major = 210.0;
    const double minor = 16.0;
    const double offset = major + minor - 0.00064;
    const ON_Torus outer(frame, major, minor);
    torus.reset(outer.RevSurfaceForm());
    if (!torus || !torus->IsValid())
	return failures + 1;
    failures += check_planar_torus_events(*torus, ON_3dVector::XAxis, offset, 4);
    if (!torus->Transpose())
	return failures + 1;
    failures += check_planar_torus_events(*torus,
	ON_3dVector(-1.0, -0.001, -0.00001), -offset, 6);
    return failures;
}


static bool
curves_form_closed_pair(const ON_Curve &first, const ON_Curve &second)
{
    const ON_3dPoint first_start = first.PointAtStart();
    const ON_3dPoint first_end = first.PointAtEnd();
    const ON_3dPoint second_start = second.PointAtStart();
    const ON_3dPoint second_end = second.PointAtEnd();
    return (first_start.DistanceTo(second_start) <=
		SSI_FITTING_TOLERANCE &&
	    first_end.DistanceTo(second_end) <= SSI_FITTING_TOLERANCE) ||
	(first_start.DistanceTo(second_end) <= SSI_FITTING_TOLERANCE &&
	    first_end.DistanceTo(second_start) <= SSI_FITTING_TOLERANCE);
}


enum class CylinderPatch { Quarter, AcrossSeam, Narrow };


// A previous cut leaves part of a cylinder. Its rim is tangent to
// the spheroid at a meridian knot. A slightly smaller cylinder has
// two distinct sections despite the small radial separation.
static int
check_coaxial_patch(CylinderPatch patch, bool tangent)
{
    const bool split = patch == CylinderPatch::AcrossSeam;
    const bool narrow = patch == CylinderPatch::Narrow;
    // A short arc on a large cylinder makes the fitted center
    // inaccurate enough to change the number of profile roots.
    const double radius = narrow ? 600.0 : SSI_CYLINDER_RADIUS;
    const double end = narrow ? SSI_CYLINDER_PATCH_START + 1.0 / 2048.0 : SSI_CYLINDER_PATCH_END;
    const double tolerance = narrow ? SSI_INTERSECTION_TOLERANCE / 100.0 : SSI_INTERSECTION_TOLERANCE;
    const double polar = 2.0 * radius;
    const double wall_radius = tangent ? radius : radius - SSI_INTERSECTION_TOLERANCE / 2.0;
    const double height = polar * std::sqrt((radius - wall_radius) * (radius + wall_radius)) / radius;
    const ON_Plane meridian(ON_3dPoint::Origin, -ON_3dVector::ZAxis, ON_3dVector::XAxis);
    ON_RevSurface shell;
    ON_NurbsCurve *profile = ON_NurbsCurve::New();
    shell.m_curve = profile;
    shell.m_axis = ON_Line(ON_3dPoint::Origin, ON_3dPoint(0.0, 0.0, 1.0));
    shell.m_angle = ON_Interval(0.0, 2.0 * ON_PI);
    shell.m_t = shell.m_angle;
    if (!ON_Ellipse(meridian, polar, radius).GetNurbForm(*profile) ||
	!profile->Trim(ON_Interval(0.0, ON_PI)) || !shell.IsValid())
	return 1;

    const ON_3dPoint base(0.0, 0.0, tangent ? 0.0 : -radius);
    const ON_Plane frame(base, split ? -ON_3dVector::YAxis : ON_3dVector::XAxis,
	split ? ON_3dVector::XAxis : ON_3dVector::YAxis);
    ON_NurbsSurface wall;
    const ON_Cylinder cylinder(ON_Circle(frame, wall_radius), 2.0 * radius);
    if (!cylinder.GetNurbForm(wall))
	return 1;
    const ON_Interval u = wall.Domain(0);
    if (!wall.Trim(0, ON_Interval(u.ParameterAt(SSI_CYLINDER_PATCH_START),
	    u.ParameterAt(end))) ||
	(split && (!wall.Reverse(0) || !wall.Transpose() || !shell.Transpose())))
	return 1;

    double angle = ON_PI / 2.0;
    if (narrow) {
	// A fraction of the NURBS parameter is not a fraction of a turn.
	const ON_3dPoint first = wall.PointAt(wall.Domain(0).Min(), wall.Domain(1).Min());
	const ON_3dPoint last = wall.PointAt(wall.Domain(0).Max(), wall.Domain(1).Min());
	angle = 2.0 * std::asin(first.DistanceTo(last) / (2.0 * wall_radius));
    }
    const int parts = split ? 2 : 1;
    const int expected = tangent ? parts : 2 * parts;
    for (int order : {0, 1}) {
	const ON_Surface *a = order ? static_cast<const ON_Surface *>(&wall) : &shell;
	const ON_Surface *b = order ? static_cast<const ON_Surface *>(&shell) : &wall;
	ON_ClassArray<ON_SSX_EVENT> events;
	// The analytic solution requires no candidate subdivision.
	brlcad::SetIntersectionWorkBudget(brlcad::CreateIntersectionWorkBudget(1));
	const int count = ON_Intersect(a, b, events, tolerance);
	brlcad::ClearIntersectionWorkBudget();
	if (count != expected || events.Count() != expected) {
	    bu_log("Cylinder patch returned %d of %d arcs (radius %g, split %d, tangent %d, order %d)\n",
		count, expected, radius, split, tangent, order);
	    return 1;
	}
	int above = 0;
	int positive = 0;
	for (int i = 0; i < count; ++i) {
	    const ON_SSX_EVENT &event = events[i];
	    ON_Arc arc;
	    if (event.m_type != (tangent ? ON_SSX_EVENT::ssx_tangent : ON_SSX_EVENT::ssx_transverse) ||
		!valid_ssi_curve("model", event.m_curve3d) ||
		!valid_ssi_curve("first", event.m_curveA) ||
		!valid_ssi_curve("second", event.m_curveB) ||
		!coherent_ssi_event(event, a, b) ||
		!event.m_curve3d->IsArc(nullptr, &arc, ON_ZERO_TOLERANCE) ||
		std::fabs(arc.AngleRadians() - angle / parts) > ON_ZERO_TOLERANCE ||
		std::fabs(std::fabs(arc.Center().z) - height) > SSI_INTERSECTION_TOLERANCE) {
		bu_log("Incorrect cylinder section %d (radius %g, split %d, tangent %d, order %d)\n",
		    i, radius, split, tangent, order);
		return 1;
	    }
	    above += arc.Center().z > 0.0;
	    positive += arc.MidPoint().y > 0.0;
	}
	if ((!tangent && above != parts) || (split && positive != expected / 2))
	    return 1;
    }
    return 0;
}


// Concentric circular and elliptical meridians meet four times.
// Offset seams split each parallel in two. Reversing the axis of
// the second surface also reverses the angular parameter direction.
static int
check_coaxial_conics()
{
    ON_RevSurface ellipse;
    if (!make_elliptical_revolution(ellipse) || !ellipse.Transpose())
	return 1;
    const ON_Plane frame(ON_3dPoint::Origin, ON_3dVector::YAxis, ON_3dVector::XAxis);
    const double major = 8.0;
    const double minor = 2.5;
    std::unique_ptr<ON_RevSurface> circle(ON_Torus(frame, major, minor).RevSurfaceForm());
    if (!circle)
	return 1;

    const ON_Surface *surfaces[] = {circle.get(), &ellipse};
    for (int order : {0, 1}) {
	const auto *a = surfaces[order];
	const auto *b = surfaces[1 - order];
	ON_ClassArray<ON_SSX_EVENT> events;
	if (ON_Intersect(a, b, events, SSI_INTERSECTION_TOLERANCE, SSI_OVERLAP_TOLERANCE,
		SSI_FITTING_TOLERANCE) != 8 || events.Count() != 8) {
	    bu_log("Expected four split latitude circles, got %d arcs\n", events.Count());
	    return 1;
	}
	const ON_Curve *halves[2][2]{};
	bool complete[2][2]{};
	for (int i = 0; i < events.Count(); ++i) {
	    const auto &event = events[i];
	    if (event.m_type != ON_SSX_EVENT::ssx_transverse ||
		!ON_ArcCurve::Cast(event.m_curve3d) || !ON_LineCurve::Cast(event.m_curveA) ||
		!ON_LineCurve::Cast(event.m_curveB) ||
		!coherent_ssi_event(event, a, b, ON_ZERO_TOLERANCE) ||
		!oriented_ssi_event(event, a, b, event.m_curve3d->Domain().Mid()))
		return 1;
	    const ON_3dPoint p = event.m_curve3d->PointAtStart();
	    const int top = p.z > 0.0;
	    const int outer = std::hypot(p.x, p.y) > major;
	    auto &peer = halves[top][outer];
	    if (!peer) {
		peer = event.m_curve3d;
	    } else if (complete[top][outer] || !curves_form_closed_pair(*peer, *event.m_curve3d)) {
		return 1;
	    } else {
		complete[top][outer] = true;
	    }
	}
	for (const auto &row : complete)
	    if (!row[0] || !row[1])
		return 1;
    }
    return 0;
}


static int
check_coaxial_elliptical_revolution_events(bool offset_seam)
{
    static const double cylinder_radius = 9.5;
    static const double cylinder_height = 8.0;
    const ON_3dPoint cylinder_base(0.0, 0.0, -0.5 * cylinder_height);
    const ON_3dVector cylinder_x = offset_seam ?
	ON_3dVector::YAxis : ON_3dVector::XAxis;
    const ON_3dVector cylinder_y = offset_seam ?
	ON_3dVector(-1.0, 0.0, 0.0) : ON_3dVector::YAxis;
    const ON_Plane cylinder_plane(cylinder_base, cylinder_x, cylinder_y);
    const ON_Cylinder cylinder(ON_Circle(cylinder_plane, cylinder_radius),
	cylinder_height);
    ON_NurbsSurface cylinder_surface;
    ON_RevSurface revolution;
    if (!cylinder_plane.IsValid() ||
	cylinder.GetNurbForm(cylinder_surface) == 0 ||
	!cylinder_surface.IsValid() ||
	!make_elliptical_revolution(revolution))
    {
	return 1;
    }

    const int expected_event_count = offset_seam ? 4 : 2;
    const double expected_height = std::sqrt(3.0);
    int failures = 0;
    for (int reverse_order = 0; reverse_order < 2; ++reverse_order) {
	const ON_Surface *surfaceA = reverse_order ?
	    static_cast<const ON_Surface *>(&revolution) :
	    static_cast<const ON_Surface *>(&cylinder_surface);
	const ON_Surface *surfaceB = reverse_order ?
	    static_cast<const ON_Surface *>(&cylinder_surface) :
	    static_cast<const ON_Surface *>(&revolution);
	ON_ClassArray<ON_SSX_EVENT> events;
	const int result = ON_Intersect(surfaceA, surfaceB, events,
	    SSI_INTERSECTION_TOLERANCE, SSI_OVERLAP_TOLERANCE,
	    SSI_FITTING_TOLERANCE);
	if (result != expected_event_count ||
	    events.Count() != expected_event_count)
	{
	    bu_log("coaxial elliptical-revolution SSI returned %d events "
		"instead of %d with offset-seam=%d in order %d\n", result,
		expected_event_count, offset_seam, reverse_order);
	    failures++;
	    continue;
	}

	std::vector<const ON_Curve *> lower_curves;
	std::vector<const ON_Curve *> upper_curves;
	for (int event_index = 0; event_index < events.Count(); ++event_index) {
	    const ON_SSX_EVENT &event = events[event_index];
	    if (event.m_type != ON_SSX_EVENT::ssx_transverse ||
		!valid_ssi_curve("coaxial elliptical-revolution 3D",
		    event.m_curve3d) ||
		!valid_ssi_curve("coaxial elliptical-revolution surface A",
		    event.m_curveA) ||
		!valid_ssi_curve("coaxial elliptical-revolution surface B",
		    event.m_curveB) ||
		!coherent_ssi_event(event, surfaceA, surfaceB))
	    {
		failures++;
		continue;
	    }

	    const bool closed = event.m_curve3d->IsClosed();
	    if (closed == offset_seam) {
		bu_log("coaxial elliptical-revolution SSI returned an "
		    "unexpectedly %s curve with offset-seam=%d\n",
		    closed ? "closed" : "open", offset_seam);
		failures++;
	    }
	    const ON_3dPoint point = event.m_curve3d->PointAt(
		event.m_curve3d->Domain().Mid());
	    const double radius = std::sqrt(point.x * point.x +
		point.y * point.y);
	    if (std::fabs(radius - cylinder_radius) >
		    SSI_FITTING_TOLERANCE ||
		std::fabs(std::fabs(point.z) - expected_height) >
		    SSI_FITTING_TOLERANCE)
	    {
		bu_log("coaxial elliptical-revolution SSI returned point "
		    "(%g, %g, %g) off the expected circles\n", point.x,
		    point.y, point.z);
		failures++;
	    }
	    if (point.z < 0.0)
		lower_curves.push_back(event.m_curve3d);
	    else
		upper_curves.push_back(event.m_curve3d);
	}

	const size_t expected_curves_per_circle = offset_seam ? 2 : 1;
	if (lower_curves.size() != expected_curves_per_circle ||
	    upper_curves.size() != expected_curves_per_circle)
	{
	    bu_log("coaxial elliptical-revolution SSI returned incorrect "
		"circle multiplicities with offset-seam=%d\n", offset_seam);
	    failures++;
	} else if (offset_seam &&
	    (!curves_form_closed_pair(*lower_curves[0], *lower_curves[1]) ||
	     !curves_form_closed_pair(*upper_curves[0], *upper_curves[1])))
	{
	    bu_log("coaxial elliptical-revolution SSI offset-seam arcs do "
		"not form closed circle pairs\n");
	    failures++;
	}
    }
    return failures;
}


// Fitting the same circular wall at different inclinations can round
// its radius either up or down. A smaller wall cuts two real latitudes
// even when its radial clearance is below the section tolerance.
static int
check_sphere_rim_sections()
{
    const double radius = 10.0;
    const ON_3dPoint center(1000.0, 0.0, -100.0);
    for (double slope : {1.0, 2.0}) {
	const ON_Plane frame(center, ON_3dVector(slope, -1.0, 0.0), -ON_3dVector::ZAxis);
	ON_Sphere ball(center, radius);
	ball.plane = frame;
	std::unique_ptr<ON_RevSurface> sphere(ball.RevSurfaceForm(false));
	if (!sphere || !sphere->IsValid())
	    return 1;
	for (bool tangent : {true, false}) {
	    const double r = tangent ? radius : radius - SSI_INTERSECTION_TOLERANCE / 2.0;
	    const double height = std::sqrt((radius - r) * (radius + r));
	    ON_Plane base(frame);
	    base.SetOrigin(center - radius * frame.zaxis);
	    ON_NurbsSurface wall;
	    if (!ON_Cylinder(ON_Circle(base, r), 2.0 * radius).GetNurbForm(wall))
		return 1;
	    const int expected = tangent ? 1 : 2;
	    for (int order : {0, 1}) {
		const ON_Surface *a = sphere.get(), *b = &wall;
		if (order)
		    std::swap(a, b);
		ON_ClassArray<ON_SSX_EVENT> events;
		brlcad::SetIntersectionWorkBudget(brlcad::CreateIntersectionWorkBudget(1));
		const int count = ON_Intersect(a, b, events, SSI_INTERSECTION_TOLERANCE);
		brlcad::ClearIntersectionWorkBudget();
		if (count != expected || events.Count() != expected) {
		    bu_log("Sphere rim returned %d of %d circles (slope %g, order %d)\n",
			count, expected, slope, order);
		    return 1;
		}
		int above = 0;
		for (int i = 0; i < count; ++i) {
		    const auto &event = events[i];
		    const auto type = tangent ? ON_SSX_EVENT::ssx_tangent : ON_SSX_EVENT::ssx_transverse;
		    if (event.m_type != type || !valid_ssi_curve("model", event.m_curve3d) ||
			!valid_ssi_curve("first", event.m_curveA) || !valid_ssi_curve("second", event.m_curveB) ||
			!event.m_curve3d->IsClosed() || !coherent_ssi_event(event, a, b))
			return 1;
		    const double level = frame.DistanceTo(event.m_curve3d->PointAtStart());
		    if (std::fabs(std::fabs(level) - height) > SSI_INTERSECTION_TOLERANCE)
			return 1;
		    above += level > 0.0;
		}
		if (!tangent && above != 1)
		    return 1;
	    }
	}
    }
    return 0;
}


static int
check_sphere_cylinder_events()
{
    static const double SPHERE_RADIUS = 10.0;
    static const double CYLINDER_RADIUS = 6.0;
    static const double CYLINDER_HEIGHT = 30.0;
    const ON_3dPoint cylinder_base(0.0, 0.0, -CYLINDER_HEIGHT * 0.5);
    const ON_Sphere sphere(ON_3dPoint::Origin, SPHERE_RADIUS);
    const ON_Cylinder cylinder(ON_Circle(cylinder_base, CYLINDER_RADIUS),
	CYLINDER_HEIGHT);

    ON_Brep *sphere_brep = ON_BrepSphere(sphere);
    ON_Brep *cylinder_brep = ON_BrepCylinder(cylinder, true, true);
    if (sphere_brep == NULL || cylinder_brep == NULL ||
	!sphere_brep->IsValid() || !cylinder_brep->IsValid()) {
	delete sphere_brep;
	delete cylinder_brep;
	return 1;
    }

    int failures = 0;
    int closed_curve_count = 0;
    for (int sphere_face_index = 0;
	 sphere_face_index < sphere_brep->m_F.Count(); ++sphere_face_index) {
	const ON_Surface *sphere_surface =
	    sphere_brep->m_F[sphere_face_index].SurfaceOf();
	if (sphere_surface == NULL) {
	    failures++;
	    continue;
	}

	for (int cylinder_face_index = 0;
	     cylinder_face_index < cylinder_brep->m_F.Count(); ++cylinder_face_index) {
	    const ON_Surface *cylinder_surface =
		cylinder_brep->m_F[cylinder_face_index].SurfaceOf();
	    if (cylinder_surface == NULL) {
		failures++;
		continue;
	    }

	    ON_ClassArray<ON_SSX_EVENT> events;
	    if (ON_Intersect(sphere_surface, cylinder_surface, events,
		SSI_INTERSECTION_TOLERANCE, SSI_OVERLAP_TOLERANCE,
		SSI_FITTING_TOLERANCE) <= 0) {
		continue;
	    }

	    for (int event_index = 0; event_index < events.Count(); ++event_index) {
		const ON_SSX_EVENT &event = events[event_index];
		if (event.m_type != ON_SSX_EVENT::ssx_transverse &&
		    event.m_type != ON_SSX_EVENT::ssx_tangent &&
		    event.m_type != ON_SSX_EVENT::ssx_overlap) {
		    continue;
		}
		const bool valid_curve3d = valid_ssi_curve("3D", event.m_curve3d);
		const bool valid_curveA = valid_ssi_curve("surface A", event.m_curveA);
		const bool valid_curveB = valid_ssi_curve("surface B", event.m_curveB);
		if (!valid_curve3d || !valid_curveA || !valid_curveB) {
		    failures++;
		    continue;
		}
		if (!coherent_ssi_event(event, sphere_surface, cylinder_surface)) {
		    failures++;
		    continue;
		}
		if (event.m_curve3d->IsClosed()) {
		    closed_curve_count++;
		}
	    }
	}
    }

    if (closed_curve_count == 0) {
	bu_log("sphere-cylinder SSI did not return a closed curve\n");
	failures++;
    }

    delete sphere_brep;
    delete cylinder_brep;
    return failures;
}


static bool
normalized_cylinders(const ON_Cylinder &vertical, const ON_Cylinder &horizontal,
    ON_NurbsSurface &upright, ON_NurbsSurface &cross)
{
    if (!vertical.GetNurbForm(upright) || !horizontal.GetNurbForm(cross))
	return false;
    for (int dir = 0; dir < 2; ++dir) {
	if (!upright.SetDomain(dir, 0, 1) || !cross.SetDomain(dir, 0, 1))
	    return false;
    }
    return true;
}


static bool
transverse_section_counts(const ON_Surface *first, const ON_Surface *second,
    int open, int closed, ON_ClassArray<ON_SSX_EVENT> &events, size_t budget)
{
    const int expected = open + closed;
    if (budget)
	brlcad::SetIntersectionWorkBudget(brlcad::CreateIntersectionWorkBudget(budget));
    const int count = ON_Intersect(first, second, events, SSI_INTERSECTION_TOLERANCE,
	SSI_OVERLAP_TOLERANCE, SSI_FITTING_TOLERANCE);
    if (budget)
	brlcad::ClearIntersectionWorkBudget();
    if (count != expected || events.Count() != expected) {
	bu_log("Expected %d transverse sections, got %d (%d events)\n",
	    expected, count, events.Count());
	return false;
    }
    int loops = 0;
    for (int i = 0; i < events.Count(); ++i) {
	const ON_SSX_EVENT &event = events[i];
	if (event.m_type != ON_SSX_EVENT::ssx_transverse ||
	    !valid_ssi_curve("model", event.m_curve3d) ||
	    !valid_ssi_curve("first", event.m_curveA) ||
	    !valid_ssi_curve("second", event.m_curveB) ||
	    !coherent_ssi_event(event, first, second))
	    return false;
	if (event.m_curve3d->IsClosed())
	    ++loops;
    }
    return loops == closed;
}


static bool
transverse_sections(const ON_Surface *first, const ON_Surface *second,
    int expected, bool closed, ON_ClassArray<ON_SSX_EVENT> &events, size_t budget = 0)
{
    return transverse_section_counts(first, second, closed ? 0 : expected,
	closed ? expected : 0, events, budget);
}


// The cutting plane meets both halves of a closed quadratic meridian.
// Each root must sweep once, even when an earlier cut leaves only a
// narrow sector. A duplicate arc creates an extra pair of loop cuts.
static int
check_short_elliptical_revolution(const ON_Interval &sector, bool rescale_plane)
{
    ON_RevSurface ring;
    if (!make_elliptical_revolution(ring) || !ring.Trim(0, sector))
	return 1;

    // Midpoints of the first two quadrants have equal height and
    // distinct radii. Neither root is at a knot or the profile seam.
    const auto profile = ring.m_curve->Domain();
    const auto outside = ring.m_curve->PointAt(profile.ParameterAt(0.125));
    const auto inside = ring.m_curve->PointAt(profile.ParameterAt(0.375));
    const double extent = 2.0 * outside.x;
    ON_PlaneSurface plane(ON_Plane(ON_3dPoint(0.0, 0.0, outside.z), ON_3dVector::ZAxis));
    if (!plane.SetExtents(0, ON_Interval(-extent, extent)) ||
	!plane.SetExtents(1, ON_Interval(-extent, extent)))
	return 1;

    // With unequal scales the plane sees an ellipse. Its parameter
    // must still agree with the sweep angle between the endpoints.
    if (rescale_plane && (!plane.SetDomain(0, 0.0, 1.0) ||
	    !plane.SetDomain(1, -extent, extent)))
	return 1;

    for (int transpose : {0, 1}) {
	if (transpose && !ring.Transpose())
	    return 1;
	for (int order : {0, 1}) {
	    const ON_Surface *a = &plane, *b = &ring;
	    if (order)
		std::swap(a, b);
	    ON_ClassArray<ON_SSX_EVENT> events;
	    if (!transverse_sections(a, b, 2, false, events, 1))
		return 1;
	    bool inner = false, outer = false;
	    for (int i = 0; i < events.Count(); ++i) {
		const auto *curve = ON_ArcCurve::Cast(events[i].m_curve3d);
		if (!curve || !NEAR_EQUAL(curve->m_arc.AngleRadians(), sector.Length(), ON_ZERO_TOLERANCE))
		    return 1;
		const auto point = curve->PointAtStart();
		if (!NEAR_EQUAL(point.z, outside.z, ON_ZERO_TOLERANCE))
		    return 1;
		const double radius = std::hypot(point.x, point.y);
		inner |= NEAR_EQUAL(radius, inside.x, ON_ZERO_TOLERANCE);
		outer |= NEAR_EQUAL(radius, outside.x, ON_ZERO_TOLERANCE);
	    }
	    if (!inner || !outer)
		return 1;
	}
    }
    return 0;
}


// The two tapered profiles cross at their middle parameters, with
// only part of the height in common. Neither is a reflected copy.
static int
check_crossing_conic_strips()
{
    ON_NurbsSurface first(3, true, 3, 2, 3, 2);
    ON_NurbsSurface second(first);
    const ON_2dPoint profile[][3] = {
	{ON_2dPoint(-3, -2), ON_2dPoint(-1, 1), ON_2dPoint(4, 1)},
	{ON_2dPoint(4, -3), ON_2dPoint(-1, 1), ON_2dPoint(-3, 2)}
    };
    for (int k : {0, 1}) {
	ON_NurbsSurface &s = k ? second : first;
	if (!s.MakeClampedUniformKnotVector(0) || !s.MakeClampedUniformKnotVector(1))
	    return 1;
	for (int j : {0, 1}) {
	    const double scale = k ? 2 - j : 1 + j;
	    for (int i = 0; i < 3; ++i) {
		const auto &p = profile[k][i];
		const double w = i == 1 ? 0.5 : 1.0;
		if (!s.SetCV(i, j, ON_4dPoint(w*scale*p.x, w*scale*p.y, w*(2*j+k), w)))
		    return 1;
	    }
	}
    }
    if (!second.Transpose() || !second.SetDomain(1, -2.0, 5.0))
	return 1;
    for (bool swap : {false, true}) {
	const ON_Surface *a = swap ? &second : &first;
	const ON_Surface *b = swap ? &first : &second;
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!transverse_sections(a, b, 1, false, events, 1) ||
	    !coherent_ssi_event(events[0], a, b, ON_ZERO_TOLERANCE))
	    return 1;
	const ON_Curve &curve = *events[0].m_curve3d;
	ON_3dPoint start = curve.PointAtStart(), end = curve.PointAtEnd();
	if (start.z > end.z)
	    std::swap(start, end);
	if (start.DistanceTo(ON_3dPoint(0, 0, 1)) > ON_ZERO_TOLERANCE ||
	    end.DistanceTo(ON_3dPoint(0, 0, 2)) > ON_ZERO_TOLERANCE ||
	    !oriented_ssi_event(events[0], a, b, curve.Domain().Mid()))
	    return 1;
    }

    // Displace just one rail. The two endpoints still intersect,
    // but the section between them now bows away from its chord.
    ON_4dPoint middle;
    if (!first.GetCV(1, 1, middle))
	return 1;
    middle.y += 1.0;
    ON_ClassArray<ON_SSX_EVENT> bowed;
    if (!first.SetCV(1, 1, middle) ||
	!transverse_sections(&first, &second, 1, false, bowed) ||
	bowed[0].m_curve3d->IsLinear(SSI_INTERSECTION_TOLERANCE))
	return 1;
    return 0;
}


// Trimming an elliptical extrusion inside a quadrant changes all
// three weights. Both sides of the shell still cross every ruling,
// even when the width of the strip is only a few tolerances.
static int
check_trimmed_ellipsoid_sections()
{
    const ON_3dPoint center(8192.0, -4096.0, 2048.0);
    const double x = 600.0, y = 500.0, z = 400.0;
    const ON_Sphere unit(center, 1.0);
    ON_NurbsSurface shell, wall;
    ON_NurbsCurve rim, opposite_rim;
    const ON_Plane frame(center + y * ON_3dVector::YAxis,
	ON_3dVector::XAxis, ON_3dVector::ZAxis);
    const double radius = 350.0;
    if (!unit.GetNurbForm(shell) ||
	!shell.Transform(ON_Xform::ScaleTransformation(unit.plane, x, y, z)) ||
	!ON_Ellipse(frame, radius, radius).GetNurbForm(rim))
	return 1;
    opposite_rim = rim;
    if (!opposite_rim.Translate(-2.0 * y * ON_3dVector::YAxis) || !wall.CreateRuledSurface(rim, opposite_rim))
	return 1;

    const double width = 4.0 * SSI_INTERSECTION_TOLERANCE;
    const double start = wall.Domain(0).ParameterAt(0.2);
    if (!wall.Trim(0, ON_Interval(start, start + width / radius)))
	return 1;
    const ON_Surface *surfaces[] = {&wall, &shell};
    for (int order : {0, 1}) {
	const ON_Surface *a = surfaces[order], *b = surfaces[1 - order];
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!transverse_sections(a, b, 2, false, events, 1))
	    return 1;
	int positive = 0;
	for (int i = 0; i < events.Count(); ++i) {
	    const auto &event = events[i];
	    const auto &curve = *event.m_curve3d;
	    const double mid = curve.Domain().Mid();
	    if (!oriented_ssi_event(event, a, b, mid))
		return 1;
	    const bool plus = curve.PointAt(mid).y > center.y;
	    positive += plus;
	    for (int end : {0, 1}) {
		ON_3dPoint p = wall.PointAt(wall.Domain(0)[end], wall.Domain(1).Min());
		const double u = (p.x - center.x) / x, v = (p.z - center.z) / z;
		p.y = center.y + (plus ? y : -y) * std::sqrt(1.0 - u*u - v*v);
		if (std::min(p.DistanceTo(curve.PointAtStart()), p.DistanceTo(curve.PointAtEnd())) >
			SSI_INTERSECTION_TOLERANCE)
		    return 1;
	    }
	}
	if (positive != 1)
	    return 1;
    }
    return 0;
}


// An axial extrusion crosses the forward half of the seam plane
// on both branches. Each crossing needs both seam parameters.
static int
check_ellipsoid_seam_sections()
{
    const ON_3dPoint center(10.0, -20.0, 30.0);
    const double x = 7.0, y = 6.0, z = 5.0;
    const ON_Sphere unit(center, 1.0);
    ON_NurbsSurface shell, wall;
    const double radius = 3.0, offset = 1.0;
    const ON_Plane base(center - z * ON_3dVector::ZAxis - offset * ON_3dVector::YAxis,
	ON_3dVector::XAxis, ON_3dVector::YAxis);
    const ON_Cylinder cylinder(ON_Circle(base, radius), 2.0 * z);
    if (!unit.GetNurbForm(shell) ||
	!shell.Transform(ON_Xform::ScaleTransformation(unit.plane, x, y, z)) ||
	!cylinder.GetNurbForm(wall))
	return 1;

    const ON_Surface *surfaces[] = {&wall, &shell};
    for (int order : {0, 1}) {
	const ON_Surface *a = surfaces[order], *b = surfaces[1 - order];
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!transverse_sections(a, b, 4, false, events, 1))
	    return 1;
	int seams[2][2] = {};
	for (int i = 0; i < events.Count(); ++i) {
	    const auto &event = events[i];
	    const auto &curve = *event.m_curve3d;
	    if (!oriented_ssi_event(event, a, b, curve.Domain().Mid()))
		return 1;
	    const ON_Curve *uv = order ? event.m_curveA : event.m_curveB;
	    for (auto p : {uv->PointAtStart(), uv->PointAtEnd()}) {
		for (int end : {0, 1}) {
		    if (EQUAL(p.x, shell.Domain(0)[end]))
			++seams[end][p.y > shell.Domain(1).Mid()];
		}
	    }
	}
	for (const auto &side : seams)
	    if (side[0] != 1 || side[1] != 1)
		return 1;
    }
    return 0;
}


// The entire side of the parameter rectangle maps to a pole. Each
// meridian must end at the pole, without an extra curve along that side.
static int
check_polar_sections()
{
    const ON_3dPoint center(32768.0, -8192.0, 256.0);
    const double x = 7.0, y = 5.0, z = 3.0;
    ON_NurbsSurface shell;
    const ON_Sphere unit(center, 1.0);
    if (!unit.GetNurbForm(shell) ||
	!shell.Transform(ON_Xform::ScaleTransformation(unit.plane, x, y, z)))
	return 1;

    const ON_3dVector pole = z * ON_3dVector::ZAxis;
    // Exercise both a cut inside a quadrant and one just off the
    // periodic seam, with the shell transposed on alternate passes.
    const double near_seam = 1.0e-6;
    const ON_3dVector axes[] = {
	x * ON_3dVector::XAxis, y * ON_3dVector::YAxis,
	ON_3dVector(0.8 * x, 0.6 * y, 0.0),
	ON_3dVector(x * std::cos(near_seam), y * std::sin(near_seam), 0.0)
    };
    for (const auto &axis : axes) {
	ON_NurbsSurface plane;
	if (!make_affine_planar_surface(plane, center - axis - pole, 2.0 * axis, 2.0 * pole))
	    return 1;
	for (int order = 0; order < 2; ++order) {
	    const ON_Surface *a = order ? &plane : &shell;
	    const ON_Surface *b = order ? &shell : &plane;
	    ON_ClassArray<ON_SSX_EVENT> events;
	    if (!transverse_sections(a, b, 2, false, events, 1))
		return 1;
	    int positive = 0;
	    for (int i = 0; i < events.Count(); ++i) {
		const ON_Curve &curve = *events[i].m_curve3d;
		ON_3dPoint start = curve.PointAtStart(), end = curve.PointAtEnd();
		if (start.z > end.z)
		    std::swap(start, end);
		const ON_3dPoint mid = curve.PointAt(curve.Domain().Mid());
		const bool plus = (mid - center) * axis > 0.0;
		if (start.DistanceTo(center - pole) > ON_ZERO_TOLERANCE ||
		    end.DistanceTo(center + pole) > ON_ZERO_TOLERANCE ||
		    mid.DistanceTo(plus ? center + axis : center - axis) > ON_ZERO_TOLERANCE ||
		    !coherent_ssi_event(events[i], a, b, ON_ZERO_TOLERANCE))
		    return 1;
		if (plus)
		    ++positive;
	    }
	    if (positive != 1)
		return 1;
	}
	if (!shell.Transpose())
	    return 1;
    }

    // A previous operation may leave only half the shell. The first
    // plane then meets both open ends, the second a single meridian.
    const ON_Interval u = shell.Domain(0);
    if (!shell.Trim(0, ON_Interval(u.Min(), u.Mid())))
	return 1;
    for (int i : {0, 1}) {
	ON_NurbsSurface plane;
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!make_affine_planar_surface(plane, center - axes[i] - pole,
		2.0 * axes[i], 2.0 * pole) ||
	    !transverse_sections(&shell, &plane, i ? 1 : 2, false, events, 1))
	    return 1;
    }
    return 0;
}


// Rotate the rim so one meridian lies on the seam, and shorten
// the wall to one quadrant as a previous cut would do.
static int
check_tangent_meridians()
{
    const ON_3dPoint center(-12.0, 17.0, 4.0);
    const double x = 2.0, y = 3.0, z = 5.0;
    const ON_Sphere unit(center, 1.0);
    ON_NurbsSurface shell, wall;
    ON_NurbsCurve rim, opposite_rim;
    const ON_Plane frame(center, ON_3dVector::XAxis, ON_3dVector::ZAxis);
    if (!unit.GetNurbForm(shell) ||
	!shell.Transform(ON_Xform::ScaleTransformation(unit.plane, x, y, z)) ||
	!ON_Ellipse(frame, x, z).GetNurbForm(rim))
	return 1;
    opposite_rim = rim;
    if (!opposite_rim.Translate(y * ON_3dVector::YAxis) || !wall.CreateRuledSurface(rim, opposite_rim))
	return 1;

    const ON_Interval u = wall.Domain(0);
    if (!wall.Trim(0, ON_Interval(u.Min(), u.ParameterAt(0.25))))
	return 1;
    for (int order = 0; order < 2; ++order) {
	const ON_Surface *a = order ? &wall : &shell;
	const ON_Surface *b = order ? &shell : &wall;
	ON_ClassArray<ON_SSX_EVENT> events;
	brlcad::SetIntersectionWorkBudget(brlcad::CreateIntersectionWorkBudget(1));
	const int count = ON_Intersect(a, b, events, SSI_INTERSECTION_TOLERANCE);
	brlcad::ClearIntersectionWorkBudget();
	if (count != 1 || events.Count() != 1 || events[0].m_type != ON_SSX_EVENT::ssx_tangent ||
	    !valid_ssi_curve("model", events[0].m_curve3d) ||
	    !valid_ssi_curve("first", events[0].m_curveA) ||
	    !valid_ssi_curve("second", events[0].m_curveB) ||
	    !coherent_ssi_event(events[0], a, b, ON_ZERO_TOLERANCE))
	    return 1;
    }

    // A displaced wall no longer contains the contact, even if its
    // displacement is smaller than the general intersection tolerance.
    if (!wall.Translate(0.5 * SSI_INTERSECTION_TOLERANCE * ON_3dVector::YAxis))
	return 1;
    ON_ClassArray<ON_SSX_EVENT> events;
    brlcad::SetIntersectionWorkBudget(brlcad::CreateIntersectionWorkBudget(1));
    const int count = ON_Intersect(&wall, &shell, events, SSI_INTERSECTION_TOLERANCE);
    brlcad::ClearIntersectionWorkBudget();
    return count == 0 || count == BREP_SSI_BUDGET_EXCEEDED ? 0 : 1;
}


// Both arcs meet at the seam and reach opposite sides of the rim.
static int
check_cylinder_arc_ends(const ON_ClassArray<ON_SSX_EVENT> &events,
    const ON_3dPoint &seam, const ON_3dPoint &rim)
{
    int positive = 0;
    for (int i = 0; i < events.Count(); ++i) {
	const ON_SSX_EVENT &event = events[i];
	ON_3dPoint a = event.m_curve3d->PointAtStart();
	ON_3dPoint b = event.m_curve3d->PointAtEnd();
	if (b.DistanceTo(seam) < a.DistanceTo(seam))
	    std::swap(a, b);
	const ON_3dPoint end(rim.x, b.y > 0.0 ? rim.y : -rim.y, rim.z);
	if (a.DistanceTo(seam) > SSI_INTERSECTION_TOLERANCE ||
	    b.DistanceTo(end) > SSI_INTERSECTION_TOLERANCE)
	{
	    bu_log("Cylinder section missed its seam or end boundary\n");
	    return 1;
	}
	if (b.y > 0.0)
	    ++positive;
    }
    if (positive != 1) {
	bu_log("Both arcs reached the same side of the cylinder end\n");
	return 1;
    }
    return 0;
}


static int
check_cylinder_rim(const ON_Cylinder &vertical, const ON_Cylinder &horizontal,
    const ON_3dPoint &seam, const ON_3dPoint &rim)
{
    ON_NurbsSurface upright, cross;
    if (!normalized_cylinders(vertical, horizontal, upright, cross))
	return 1;

    for (int order = 0; order < 2; ++order) {
	const ON_Surface *first = order ? &cross : &upright;
	const ON_Surface *second = order ? &upright : &cross;
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!transverse_sections(first, second, 2, false, events)) {
	    bu_log("Cylinder seam-to-end section failed in order %d\n", order);
	    return 1;
	}
	if (check_cylinder_arc_ends(events, seam, rim))
	    return 1;
    }
    return 0;
}


// The horizontal cylinder stops short of the vertical axis.  Its end
// circle approaches the other wall within tolerance but never meets it.
// Both branches must reach the base of the vertical cylinder.  A long
// horizontal span puts the two possible endpoints close in UV space.
static int
check_grazing_cylinder_rim()
{
    const double radius = 2.0;
    const double outer = radius + 3.0e-7;
    const double height = 256.0;
    const double length = 2048.0;
    const double setback = 2.5 * SSI_INTERSECTION_TOLERANCE;
    const ON_Plane bottom(ON_3dPoint::Origin,
	-ON_3dVector::XAxis, -ON_3dVector::YAxis);
    const ON_Plane base(ON_3dPoint(-length, 0, 0),
	-ON_3dVector::ZAxis, ON_3dVector::YAxis);
    const ON_Cylinder vertical(ON_Circle(bottom, outer), height);
    const ON_Cylinder horizontal(ON_Circle(base, radius), length - setback);
    const ON_3dPoint seam(-outer, 0, radius);
    const ON_3dPoint rim(-std::sqrt(outer * outer - radius * radius), radius, 0);
    return check_cylinder_rim(vertical, horizontal, seam, rim);
}


// The cylinders start at the origin and extend in +X and +Z. Of the
// two bisectors x = +/-z only the positive half of x = z is present.
// Shortening the X cylinder clips the middle of this half ellipse.
static int
check_cylinder_joint()
{
    const double radius = 2.0;
    const ON_Plane bottom(ON_3dPoint::Origin, ON_3dVector::YAxis, -ON_3dVector::XAxis);
    const ON_Plane base(ON_3dPoint::Origin, ON_3dVector::YAxis, ON_3dVector::ZAxis);
    const ON_Cylinder vertical(ON_Circle(bottom, radius), 2.0 * radius);
    // The perpendicular end disk touches the wall only at y = +/-r.
    // A larger disk contains two real line sections instead.
    ON_NurbsSurface surface;
    ON_Brep wall;
    if (!vertical.GetNurbForm(surface) || !wall.NewFace(surface))
	return 1;
    for (double size : {radius, 2.0 * radius}) {
	const ON_Cylinder cylinder(ON_Circle(base, size), 2.0 * radius);
	std::unique_ptr<ON_Brep> capped(ON_BrepCylinder(cylinder, true, false));
	if (!capped)
	    return 1;
	const ON_BrepFace *cap = nullptr;
	for (int i = 0; i < capped->m_F.Count(); ++i)
	    if (capped->m_F[i].IsPlanar())
		cap = &capped->m_F[i];
	if (!cap)
	    return 1;
	ON_ClassArray<ON_SSX_EVENT> events;
	const bool separated = brep_boolean_supporting_sections(*cap, wall.m_F[0],
	    events, SSI_INTERSECTION_TOLERANCE) && !events.Count();
	if (separated != (size <= radius)) {
	    bu_log("Incorrect cylinder contact with disk of radius %g\n", size);
	    return 1;
	}
    }

    // A seam rotated by coordinate roundoff at a common pole
    // must not give an extra arc on either side of that pole.
    const ON_Plane shifted(bottom.origin, bottom.xaxis + ON_EPSILON * base.zaxis, bottom.yaxis);
    const ON_Cylinder rotated(ON_Circle(shifted, radius), 2.0 * radius);
    for (const auto *tube : {&vertical, &rotated}) for (double length : {2.0 * radius, 0.5 * radius}) {
	const ON_Cylinder horizontal(ON_Circle(base, radius), length);
	ON_NurbsSurface upright, cross;
	ON_Brep a, b;
	if (!normalized_cylinders(*tube, horizontal, upright, cross) ||
	    !a.NewFace(upright) || !b.NewFace(cross))
	    return 1;
	for (bool swap : {false, true}) {
	    const auto &first = swap ? a.m_F[0] : b.m_F[0];
	    const auto &second = swap ? b.m_F[0] : a.m_F[0];
	    ON_ClassArray<ON_SSX_EVENT> events;
	    const int expected = length < radius ? 2 : 1;
	    if (!brep_boolean_supporting_sections(first, second, events, SSI_INTERSECTION_TOLERANCE) ||
		events.Count() != expected) {
		bu_log("Incorrect finite cylinder section count (length %g, swap %d)\n", length, swap);
		return 1;
	    }
	    for (int i = 0; i < events.Count(); ++i) {
		const auto &event = events[i];
		const auto *arc = event.m_curve3d;
		if (!arc || !event.m_curveA || !event.m_curveB ||
		    !coherent_ssi_event(event, &first, &second) ||
		    !oriented_ssi_event(event, &first, &second, arc->Domain().Mid()))
		    return 1;
		const ON_3dPoint mid = arc->PointAt(arc->Domain().Mid());
		if (!(mid.x > 0.0 && mid.x < length) ||
		    std::fabs(mid.x - mid.z) > SSI_INTERSECTION_TOLERANCE ||
		    std::fabs(arc->PointAtStart().x + arc->PointAtEnd().x -
			(length < radius ? length : 0.0)) > SSI_INTERSECTION_TOLERANCE) {
		    bu_log("Cylinder section left its bisector or missed a rim\n");
		    return 1;
		}
	    }
	}
    }
    return 0;
}


static int
check_cylinder_seam_branches()
{
    // Equal perpendicular cylinders meet on x = +/-z.  Start the
    // upright cylinder above z = 0 so those branches are disjoint.
    // The horizontal seam at z = radius / sqrt(65) crosses each
    // branch once above the low rim and misses both at the higher rim.
    const double radius = 16.0;
    const double half_length = 4.0 * radius;
    const ON_Plane base(ON_3dPoint(-half_length, 0, 0),
	ON_3dVector(0, 8, 1), ON_3dVector(0, -1, 8));
    const ON_Cylinder horizontal(ON_Circle(base, radius), 2.0 * half_length);
    for (double rim : {1.0, 2.0}) {
	const ON_Plane bottom(ON_3dPoint(0, 0, rim),
	    -ON_3dVector::YAxis, ON_3dVector::XAxis);
	const ON_Cylinder vertical(ON_Circle(bottom, radius), radius);
	ON_NurbsSurface upright, cross;
	if (!normalized_cylinders(vertical, horizontal, upright, cross))
	    return 1;

	const int per_branch = rim < horizontal.circle.PointAt(0.0).z ? 2 : 1;
	for (int order = 0; order < 2; ++order) {
	    const ON_Surface *first = order ? &cross : &upright;
	    const ON_Surface *second = order ? &upright : &cross;
	    ON_ClassArray<ON_SSX_EVENT> events;
	    if (!transverse_sections(first, second, 2 * per_branch, false, events))
		return 1;
	    int positive = 0;
	    for (int i = 0; i < events.Count(); ++i) {
		const ON_Curve &arc = *events[i].m_curve3d;
		const double x = arc.PointAtStart().x;
		if (x * arc.PointAtEnd().x <= 0.0) {
		    bu_log("Cylinder section crossed between disjoint branches\n");
		    return 1;
		}
		if (x > 0.0)
		    ++positive;
	    }
	    if (positive != per_branch) {
		bu_log("Cylinder seam split the two branches inconsistently\n");
		return 1;
	    }
	}
    }
    return 0;
}


static int
check_cylinder_seam_to_end()
{
    // Only the positive X branch is inside the horizontal cylinder's
    // extent.  Its seam splits the section just before the upper rim
    // of the vertical cylinder, leaving a short, curved open arc.
    const double radius = 2.0;
    const double outer = 2.0 * radius;
    const double top = 0.125;
    const ON_Plane bottom(ON_3dPoint(0, 0, -outer),
	-ON_3dVector::XAxis, -ON_3dVector::YAxis);
    const ON_Plane base(ON_3dPoint(radius, 0, 0),
	ON_3dVector::YAxis, ON_3dVector::ZAxis);
    const ON_Cylinder vertical(ON_Circle(bottom, outer), outer + top);
    const ON_Cylinder horizontal(ON_Circle(base, radius), outer);
    const ON_3dPoint seam(std::sqrt(outer * outer - radius * radius), radius, 0);
    const double y = std::sqrt(radius * radius - top * top);
    const double x = std::sqrt(outer * outer - y * y);
    return check_cylinder_rim(vertical, horizontal, seam, ON_3dPoint(x, y, top));
}


static int
check_truncated_cylinder_section(double offset)
{
    // The small cylinder reaches only the lower side of the large one.
    // Both ends of the large cylinder just touch the section at zero
    // offset.  Moving either end inward opens the section across that end.
    const double radius = 15.0;
    const double outer = 2.0 * radius;
    const double top = -20.0;
    const double height = 2.0 * outer;
    const ON_Plane base(ON_3dPoint(-radius + offset, 0, 0),
	ON_3dVector::YAxis, ON_3dVector::ZAxis);
    const ON_Plane bottom(ON_3dPoint(0, 0, top - height),
	ON_3dVector::YAxis, -ON_3dVector::XAxis);
    const ON_Cylinder horizontal(ON_Circle(base, outer), 2.0 * radius);
    const ON_Cylinder vertical(ON_Circle(bottom, radius), height);
    ON_NurbsSurface small, large;
    if (!normalized_cylinders(vertical, horizontal, small, large))
	return 1;

    const bool closed = ZERO(offset);
    const int expected = closed ? 1 : 2;
    const double x = offset > 0.0 ? offset - radius : offset + radius;
    const double y = std::sqrt(radius * radius - x * x);
    const double z = -std::sqrt(outer * outer - y * y);
    const ON_3dPoint seam(0, radius, -std::sqrt(outer * outer - radius * radius));
    for (int order = 0; order < 2; ++order) {
	const ON_Surface *first = order ? &large : &small;
	const ON_Surface *second = order ? &small : &large;
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!transverse_sections(first, second, expected, closed, events)) {
	    bu_log("Cylinder end offset %g failed in order %d\n", offset, order);
	    return 1;
	}
	if (closed)
	    continue;

	if (check_cylinder_arc_ends(events, seam, ON_3dPoint(x, y, z)))
	    return 1;
    }
    return 0;
}


static bool
make_elliptical_wall(ON_NurbsSurface &wall, const ON_3dPoint &base,
    const ON_2dVector &bottom_radii, const ON_3dPoint &end, const ON_2dVector &top_radii,
    const ON_3dVector &x = ON_3dVector::XAxis, const ON_3dVector &y = ON_3dVector::YAxis)
{
    const ON_Plane bottom(base, x, y);
    const ON_Plane top(end, x, y);
    ON_NurbsCurve a, b;
    return ON_Ellipse(bottom, bottom_radii.x, bottom_radii.y).GetNurbForm(a) &&
	ON_Ellipse(top, top_radii.x, top_radii.y).GetNurbForm(b) &&
	a.SetDomain(0.0, 1.0) && b.SetDomain(0.0, 1.0) &&
	wall.CreateRuledSurface(a, b) && wall.IsValid();
}


static int
check_tangent_rail_ends()
{
    // The near rim just touches the plane. A small drift along the
    // ruling gives two distinct crossings on the far rim.
    const double radius = 2200.0;
    const double height = 3600.0;
    const double drift = 0.0003;
    const double reach = sqrt(drift * (2.0 * radius - drift));
    const ON_2dVector radii(radius, radius);
    ON_NurbsSurface cylinder, plane;
    if (!make_elliptical_wall(cylinder, ON_3dPoint::Origin, radii,
	    ON_3dPoint(drift, 0, height), radii) ||
	!make_affine_planar_surface(plane, ON_3dPoint(radius, -radius, 0),
	    ON_3dVector(0, 2.0 * radius, 0), ON_3dVector(0, 0, height)))
	return 1;

    ON_Brep flat;
    const auto *face = flat.NewFace(plane);
    if (!face || !flat.IsValid())
	return 1;
    // Exercise the seam and each of its sides as an open end.
    for (int side : {0, -1, 1}) {
	ON_NurbsSurface strip(cylinder);
	if (side && !strip.Trim(0, side < 0 ? ON_Interval(0.5, 1) : ON_Interval(0, 0.5)))
	    return 1;
	ON_Brep wall;
	const auto *round = wall.NewFace(strip);
	if (!round || !wall.IsValid())
	    return 1;
	for (bool reverse : {false, true}) {
	    const auto *a = reverse ? face : round;
	    const auto *b = reverse ? round : face;
	    ON_ClassArray<ON_SSX_EVENT> events;
	    if (!brep_boolean_supporting_sections(*a, *b, events, SSI_INTERSECTION_TOLERANCE) ||
		events.Count() != (side ? 1 : 2)) {
		bu_log("Missing rail section at tangent end (side %d, reverse %d)\n", side, reverse);
		return 1;
	    }
	    int balance = 0;
	    for (int i = 0; i < events.Count(); ++i) {
		const auto &event = events[i];
		if (!event.m_curve3d || !event.m_curveA || !event.m_curveB ||
		    !coherent_ssi_event(event, a, b))
		    return 1;
		auto start = event.m_curve3d->PointAtStart();
		auto end = event.m_curve3d->PointAtEnd();
		if (start.z > end.z)
		    std::swap(start, end);
		const int sign = end.y > 0.0 ? 1 : -1;
		balance += sign;
		if (start.DistanceTo(ON_3dPoint(radius, 0, 0)) > SSI_INTERSECTION_TOLERANCE ||
		    end.DistanceTo(ON_3dPoint(radius, sign * reach, height)) > SSI_INTERSECTION_TOLERANCE)
		    return 1;
	    }
	    if (balance != side)
		return 1;
	}
    }
    return 0;
}


static int
check_strip_plane_sections(const ON_NurbsSurface &strip, const ON_Surface &flat,
    bool empty_expected)
{
    ON_Brep flat_brep;
    const ON_BrepFace *flat_face = flat_brep.NewFace(flat);
    if (!flat_face || !flat_brep.IsValid())
	return 1;
    for (bool transpose : {false, true}) {
	ON_NurbsSurface wall(strip);
	if (transpose && !wall.Transpose())
	    return 1;
	ON_Brep wall_brep;
	const ON_BrepFace *wall_face = wall_brep.NewFace(wall);
	if (!wall_face || !wall_brep.IsValid())
	    return 1;
	for (bool reverse : {false, true}) {
	    ON_ClassArray<ON_SSX_EVENT> events;
	    const bool handled = brep_boolean_supporting_sections(
		reverse ? *flat_face : *wall_face,
		reverse ? *wall_face : *flat_face, events, SSI_INTERSECTION_TOLERANCE);
	    const bool empty = handled && !events.Count();
	    if (empty != empty_expected) {
		bu_log("Strip/plane contact returned handled %d/events %d "
		    "(transpose %d, reverse %d, expected empty %d)\n",
		    handled, events.Count(), transpose, reverse, empty_expected);
		return 1;
	    }
	}
    }
    return 0;
}


static int
check_open_strip_plane_contacts()
{
    // A quarter circle continues a short distance past its tangent.
    // Its last span rises only slightly above arithmetic roundoff.
    // Coordinates parallel to the plane must not mask that rise.
    const double radius = 320.0;
    const double floor_z = 30.0;
    const double short_span = 2.0e-8;
    const double crossing_height = 2.0e-12;
    enum class Contact { Tangent, Separated, Crossing, CoincidentPatch };
    for (double x : {0.0, 15000.0}) {
	ON_NurbsSurface original;
	const ON_3dPoint base(x, -450, floor_z + radius);
	const ON_3dPoint end = base + ON_3dVector(-400, -50, 0);
	const ON_2dVector radii(radius, radius);
	if (!make_elliptical_wall(original, base, radii, end, radii,
		ON_3dVector::YAxis, ON_3dVector::ZAxis))
	    return 1;
	for (Contact kind : {Contact::Tangent, Contact::Separated,
		Contact::Crossing, Contact::CoincidentPatch}) {
	    ON_NurbsSurface strip(original);
	    const bool separated = kind == Contact::Separated;
	    const ON_Interval arc = separated ?
		ON_Interval(0.75 + 1.0e-7, 0.75 + 2.0e-7) :
		ON_Interval(0.5, 0.75 + short_span);
	    if (!strip.Trim(0, arc))
		return 1;
	    const bool coincident_patch = kind == Contact::CoincidentPatch;
	    if (coincident_patch) {
		// Three planar rows make the entire last quadratic span
		// coincident. This is an area overlap, not a contact line.
		for (int i = strip.CVCount(0) - strip.Order(0); i < strip.CVCount(0); ++i) {
		    for (int j = 0; j < strip.CVCount(1); ++j) {
			ON_4dPoint p;
			if (!strip.GetCV(i, j, p))
			    return 1;
			p.z = floor_z * p.w;
			if (!strip.SetCV(i, j, p))
			    return 1;
		    }
		}
	    }
	    const bool crossing = kind == Contact::Crossing;
	    const double plane_z = floor_z + (crossing ? crossing_height : 0.0);
	    if (crossing && !(strip.PointAt(0.75, 0.5).z < plane_z &&
		strip.PointAt(arc.Min(), 0.5).z > plane_z &&
		strip.PointAt(arc.Max(), 0.5).z > plane_z)) {
		bu_log("Open strip control does not cross the plane twice\n");
		return 1;
	    }
	    for (double orientation : {-1.0, 1.0}) {
		ON_PlaneSurface flat(ON_Plane(ON_3dPoint(x, 0, plane_z),
		    orientation * ON_3dVector::ZAxis));
		const ON_Interval extent(-4.0 * radius, 4.0 * radius);
		if (!flat.SetExtents(0, extent, true) || !flat.SetExtents(1, extent, true))
		    return 1;
		if (check_strip_plane_sections(strip, flat, !crossing && !coincident_patch)) {
		    bu_log("Open strip contact case %d at %g/normal %g failed\n",
			static_cast<int>(kind), x, orientation);
		    return 1;
		}
	    }
	}
    }
    return 0;
}


static int
check_warped_plane_contacts()
{
    // Fit a plane to a bilinear patch whose warp is below IsPlanar's
    // default tolerance. Place the circle's tangent between that plane
    // and the actual patch, with its ruling parallel to the fitted plane.
    // The strip is one-sided relative to the plane but crosses the patch.
    const double floor_z = 30.0;
    const double warp_height = 1.0e-10;
    const double half_extent = 1000.0;
    for (double x : {0.0, 15000.0}) {
	ON_PlaneSurface flat(ON_Plane(ON_3dPoint(x, 0, floor_z), ON_3dVector::ZAxis));
	const ON_Interval extent(-half_extent, half_extent);
	ON_NurbsSurface patch;
	ON_3dPoint corner;
	if (!flat.SetExtents(0, extent, true) || !flat.SetExtents(1, extent, true) ||
	    flat.GetNurbForm(patch) != 1 || !patch.GetCV(1, 1, corner))
	    return 1;
	corner.z += warp_height;
	ON_Plane plane;
	if (!patch.SetCV(1, 1, corner) || !patch.IsPlanar(&plane))
	    return 1;
	double worst = 0.0;
	ON_3dPoint sample;
	for (double u : {0.1, 0.5, 0.9}) {
	    for (double v : {0.1, 0.5, 0.9}) {
		const ON_3dPoint p = patch.PointAt(patch.Domain(0).ParameterAt(u),
		    patch.Domain(1).ParameterAt(v));
		const double distance = plane.DistanceTo(p);
		if (std::fabs(distance) > std::fabs(worst)) {
		    worst = distance;
		    sample = p;
		}
	    }
	}
	if (!(std::fabs(worst) > warp_height / 8.0))
	    return 1;
	const ON_3dVector normal = worst > 0.0 ? plane.zaxis : -plane.zaxis;
	const ON_3dPoint center = sample - 0.5 * worst * plane.zaxis + normal;
	ON_NurbsSurface strip;
	const ON_2dVector radii(1, 1);
	if (!make_elliptical_wall(strip, center, radii, center + plane.xaxis, radii,
		plane.yaxis, normal) || !strip.Trim(0, ON_Interval(0.5, 0.75)) ||
	    check_strip_plane_sections(strip, patch, false))
	    return 1;
    }
    return 0;
}


static int
check_shallow_section_chords()
{
    // Two tapered walls meet along almost coincident elliptical rims.
    // A tighter intersection search can lose the midpoint solve on
    // the long arc. Its chords must still fit both surfaces.
    const ON_2dVector rim(100, 30);
    const ON_3dPoint start(0.0002, 0, -0.00015);
    ON_NurbsSurface strip, wall;
    if (!make_elliptical_wall(strip, ON_3dPoint(0, 0, -1320), ON_2dVector(100, 15),
	    ON_3dPoint::Origin, rim) || !strip.Trim(0, ON_Interval(0.75, 1)) ||
	!make_elliptical_wall(wall, start, rim, start + ON_3dVector(100, 0, 280),
	    ON_2dVector(40, 40)))
	return 1;

    const double section_tolerance = 0.1 * SSI_INTERSECTION_TOLERANCE;
    // An angular step h on this quarter ellipse gives a chord error
    // bounded by rim.x * h^2 / 8. Allow four times the span count
    // needed for half the section tolerance to cover local refinement.
    const int max_spans = static_cast<int>(std::ceil(ON_PI * std::sqrt(rim.x / section_tolerance)));
    for (int order = 0; order < 2; ++order) {
	const ON_Surface *a = order ? &wall : &strip;
	const ON_Surface *b = order ? &strip : &wall;
	ON_ClassArray<ON_SSX_EVENT> events;
	if (ON_Intersect(a, b, events, section_tolerance) <= 0)
	    return 1;
	bool found_arc = false;
	for (int i = 0; i < events.Count(); ++i) {
	    const auto &event = events[i];
	    if (!valid_ssi_curve("model", event.m_curve3d) ||
		!valid_ssi_curve("first", event.m_curveA) ||
		!valid_ssi_curve("second", event.m_curveB) ||
		!coherent_ssi_event(event, a, b, section_tolerance))
		return 1;
	    if (event.m_curve3d->SpanCount() > max_spans) {
		bu_log("Excessive subdivision between the tapered rims in order %d, %d spans\n",
		    order, event.m_curve3d->SpanCount());
		return 1;
	    }
	    if (!event.m_curve3d->IsLinear(SSI_FITTING_TOLERANCE))
		found_arc = true;
	}
	if (!found_arc) {
	    bu_log("Missing curved section between the tapered rims in order %d\n", order);
	    return 1;
	}
    }
    return 0;
}


static int
check_short_section_parameters()
{
    // The section crosses a strip about 0.00046 mm wide. Refining
    // the samples places consecutive UVs within the polyline's
    // coincidence tolerance even though the lifts remain distinct.
    ON_NurbsSurface strip, cylinder;
    const ON_2dVector axes(1029, 447), circle(520, 520);
    const ON_Interval width(0.25017631, 0.25017639);
    const double tolerance = 1.0e-6;
    if (!make_elliptical_wall(strip, ON_3dPoint(0, 1259, 0), axes,
	    ON_3dPoint(0, -1259, 0), axes, ON_3dVector::XAxis, ON_3dVector::ZAxis) ||
	!strip.Trim(0, width) ||
	!make_elliptical_wall(cylinder, ON_3dPoint(960, 1000, 0), circle,
	    ON_3dPoint(-80, 1000, 0), circle, ON_3dVector::ZAxis, ON_3dVector::YAxis))
	return 1;

    for (int order = 0; order < 2; ++order) {
	const ON_Surface *first = order ? &cylinder : &strip;
	const ON_Surface *second = order ? &strip : &cylinder;
	ON_ClassArray<ON_SSX_EVENT> events;
	if (ON_Intersect(first, second, events, tolerance) != 1 ||
	    events[0].m_type != ON_SSX_EVENT::ssx_transverse ||
	    !valid_ssi_curve("model", events[0].m_curve3d) ||
	    !valid_ssi_curve("first", events[0].m_curveA) ||
	    !valid_ssi_curve("second", events[0].m_curveB) ||
	    !coherent_ssi_event(events[0], first, second, tolerance)) {
	    bu_log("Invalid short section across the strip in order %d\n", order);
	    return 1;
	}
    }
    return 0;
}


static int
check_narrow_strip_sections()
{
    // The last strip of the taper starts just outside the cylinder,
    // crosses it twice and ends outside again. Both arcs span the
    // entire strip, regardless of how its short axis is parameterized.
    const double radius = 640.0;
    const double clearance = 0.016;
    const ON_2dVector radii(radius, radius);
    const ON_3dPoint start(0, -radius - clearance, 0);
    const ON_Interval last_strip(1.0 - 1.0e-5, 1.0);
    ON_NurbsSurface cylinder, strip;
    if (!make_elliptical_wall(cylinder, ON_3dPoint::Origin, radii,
	    ON_3dPoint(0, 0, 2 * radius), radii) ||
	!make_elliptical_wall(strip, start, ON_2dVector(370, 250),
	    start + ON_3dVector(-710, 84, -7), ON_2dVector(452, 332),
	    ON_3dVector::ZAxis, ON_3dVector::YAxis) ||
	!strip.Trim(0, last_strip))
	return 1;

    for (const ON_Interval &domain : {last_strip, ON_Interval(0, 1)}) {
	if (!strip.SetDomain(0, domain.Min(), domain.Max()))
	    return 1;
	for (int order = 0; order < 2; ++order) {
	    ON_ClassArray<ON_SSX_EVENT> events;
	    if (!transverse_sections(order ? &cylinder : &strip,
		    order ? &strip : &cylinder, 2, false, events))
		return 1;
	    for (int i = 0; i < events.Count(); ++i) {
		const ON_Curve &uv = *(order ? events[i].m_curveB : events[i].m_curveA);
		const double a = domain.NormalizedParameterAt(uv.PointAtStart().x);
		const double b = domain.NormalizedParameterAt(uv.PointAtEnd().x);
		if (!ON_NearZero(std::min(a, b)) || !ON_NearZero(1.0 - std::max(a, b))) {
		    bu_log("Incomplete section across the narrow strip in order %d\n", order);
		    return 1;
		}
	    }
	}
    }
    return 0;
}


static int
check_opposing_sections()
{
    // The narrow end of the second wall cuts the first wall in two
    // arcs on each side. Linking the nearest points across the gap
    // gives three curves and a point instead of four open curves.
    const ON_3dVector major(-740, 0, -477);
    const ON_2dVector radii(major.Length(), 240);
    const ON_3dPoint base(0, 0, 0.5);
    ON_NurbsSurface a, b;
    if (!make_elliptical_wall(a, ON_3dPoint::Origin, radii,
	    ON_3dPoint(-1640, 0, 2480), 0.5 * radii, major, -ON_3dVector::YAxis) ||
	!make_elliptical_wall(b, base, ON_2dVector(radii.y, 1),
	    base + 6140 * ON_3dVector::XAxis, ON_2dVector(520, 520),
	    -ON_3dVector::YAxis, -ON_3dVector::ZAxis))
	return 1;

    for (int order = 0; order < 2; ++order) {
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!transverse_sections(order ? &b : &a, order ? &a : &b, 4, false, events))
	    return 1;
    }
    return 0;
}


static int
check_tapered_rim_crossings(const ON_3dVector &shift)
{
    // Two expanding elliptical walls have nearly coincident upper rims.
    // Both arcs run from the periodic seam to the lower of the two rims.
    // A link from there to the other arc adds a false cut.
    const double height = 240.0;
    const double offset = 140.0;
    const ON_2dVector bottom(84.0, 20.0), top(84.0, 160.0);
    const ON_3dPoint end(0, 0, height);
    ON_NurbsSurface a, b;
    if (!make_elliptical_wall(a, ON_3dPoint(0, -offset, 0), bottom, end, top) ||
	!make_elliptical_wall(b, ON_3dPoint(0, offset, 0) + shift, bottom, end + shift, top))
	return 1;

    for (int order = 0; order < 2; ++order) {
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!transverse_sections(order ? &b : &a, order ? &a : &b, 2, false, events))
	    return 1;
	for (int i = 0; i < events.Count(); ++i) {
	    const ON_Curve &arc = *events[i].m_curve3d;
	    const double z = std::max(arc.PointAtStart().z, arc.PointAtEnd().z);
	    if (std::fabs(z - height) > SSI_INTERSECTION_TOLERANCE) {
		bu_log("Tapered section %d missed the upper rim in order %d\n", i, order);
		return 1;
	    }
	}
    }
    return 0;
}


static int
check_shallow_rim_exits(double scale, const ON_3dPoint &offset)
{
    // One wall expands in Y and the other contracts in X. They cross
    // over a narrow band in Z. At the shallower exit, points on the
    // tangent extension can satisfy both surface residuals well past
    // the rim and cause the tracer to double back along the same arc.
    const ON_2dVector rim = scale * ON_2dVector(84, 160);
    const ON_3dPoint start = scale * offset;
    ON_NurbsSurface a, b;
    if (!make_elliptical_wall(a, scale * ON_3dPoint(0, 140, -240),
	    scale * ON_2dVector(84, 20), ON_3dPoint::Origin, rim) ||
	!make_elliptical_wall(b, start, rim, start + (400 * scale) * ON_3dVector::ZAxis,
	    scale * ON_2dVector(40, 160)))
	return 1;

    for (int order = 0; order < 2; ++order) {
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!transverse_sections(order ? &b : &a, order ? &a : &b, 2, false, events)) {
	    bu_log("Expected two open arcs across the shallow rims in order %d\n", order);
	    return 1;
	}
	for (int i = 0; i < events.Count(); ++i) {
	    const ON_Curve &arc = *events[i].m_curve3d;
	    const double z0 = arc.PointAtStart().z;
	    const double z1 = arc.PointAtEnd().z;
	    if (std::fabs(std::min(z0, z1) - start.z) > SSI_INTERSECTION_TOLERANCE ||
		std::fabs(std::max(z0, z1)) > SSI_INTERSECTION_TOLERANCE) {
		bu_log("Shallow section %d did not join both rims in order %d\n", i, order);
		return 1;
	    }
	}
    }
    return 0;
}


static int
check_disjoint_cylinder_sections(double height, double clearance, bool closed)
{
    // Offset the axes so the two sections come close but never meet.
    // The long cylinder crosses the seam once on each closed section.
    // The short one clips off the seam, leaving two open arcs with
    // their nearest points in the interiors, about one unit apart.
    const double small_radius = 5.0;
    const double large_radius = 25.0;
    const double offset = large_radius - small_radius - clearance;
    const ON_Plane base(ON_3dPoint(-0.5 * height, 0, 0),
	ON_3dVector(0, -1, 0), ON_3dVector(0, 0, -1));
    const ON_Cylinder horizontal(ON_Circle(base, large_radius), height);
    const ON_Cylinder vertical(ON_Circle(ON_3dPoint(0, offset, -0.5 * height),
	small_radius), height);
    ON_NurbsSurface small, large;
    if (!normalized_cylinders(vertical, horizontal, small, large))
	return 1;

    for (int order = 0; order < 2; ++order) {
	const ON_Surface *first = order ? &large : &small;
	const ON_Surface *second = order ? &small : &large;
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!transverse_sections(first, second, 2, closed, events)) {
	    bu_log("Disjoint %s cylinder sections failed in order %d\n",
		closed ? "closed" : "open", order);
	    return 1;
	}
	if (events[0].m_curve3d->PointAtStart().z *
		events[1].m_curve3d->PointAtStart().z >= 0.0)
	{
	    bu_log("Expected one section on either side of the horizontal axis\n");
	    return 1;
	}
    }
    return 0;
}


// The cylinder starts at the torus midplane. Its extension meets
// the lower half as well, but only the upper circle is on the patch.
static int
check_finite_cylinder_torus()
{
    const double major = 10.0, minor = 2.0;
    const ON_Plane frame(ON_3dPoint::Origin, ON_3dVector::ZAxis);
    const ON_Torus tube(frame, major, minor);
    std::unique_ptr<ON_RevSurface> torus(tube.RevSurfaceForm());
    const ON_Cylinder wall(ON_Circle(frame, major), 2.0 * minor);
    ON_NurbsSurface cylinder;
    if (!torus || !wall.GetNurbForm(cylinder))
	return 1;
    // Allow the two profile intersections, but not a full subdivision.
    constexpr size_t profile_budget = 1024;
    const ON_Surface *surfaces[] = {torus.get(), &cylinder};
    for (int i = 0; i < 2; ++i) {
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!transverse_sections(surfaces[i], surfaces[1 - i], 1, true, events, profile_budget))
	    return 1;
	const ON_3dPoint start = events[0].m_curve3d->PointAtStart();
	if (std::fabs(start.z - minor) > SSI_FITTING_TOLERANCE)
	    return 1;
    }

    // The retained half turn straddles the seam of the cylinder.
    // Check the two open arcs in both operand orders.
    const ON_Interval turn = torus->Domain(0);
    if (!torus->Trim(0, turn.ParameterAt(ON_Interval(0.25, 0.75))) ||
	!cylinder.Rotate(ON_PI, frame.zaxis, frame.origin))
	return 1;
    for (int i = 0; i < 2; ++i) {
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!transverse_sections(surfaces[i], surfaces[1 - i], 2, false, events, profile_budget))
	    return 1;
	for (int j = 0; j < events.Count(); ++j) {
	    const ON_Curve *trim = i ? events[j].m_curveA : events[j].m_curveB;
	    const ON_BoundingBox box = trim->BoundingBox();
	    if (box.m_max.y - box.m_min.y > ON_ZERO_TOLERANCE)
		return 1;
	}
    }
    return 0;
}


// A radial plane just inside the outer equator cuts two circles.
// Their axial separation is much larger than the radial clearance.
static int
check_shallow_cylinder_torus()
{
    const double major = 10.0, minor = 2.0;
    const double depth = 0.25 * SSI_INTERSECTION_TOLERANCE;
    const double height = std::sqrt(depth * (2.0 * minor - depth));
    const ON_Plane frame(ON_3dPoint::Origin, ON_3dVector::ZAxis);
    std::unique_ptr<ON_RevSurface> torus(ON_Torus(frame, major, minor).RevSurfaceForm());
    ON_Cylinder wall(ON_Circle(frame, major + minor - depth), 2.0 * minor);
    wall.height[0] = -minor;
    wall.height[1] = minor;
    ON_NurbsSurface cylinder;
    if (!torus || !wall.GetNurbForm(cylinder))
	return 1;

    const ON_Surface *surfaces[] = {torus.get(), &cylinder};
    for (int i = 0; i < 2; ++i) {
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!transverse_sections(surfaces[i], surfaces[1 - i], 2, true, events))
	    return 1;
	const double a = events[0].m_curve3d->PointAtStart().z;
	const double b = events[1].m_curve3d->PointAtStart().z;
	if (std::fabs(std::min(a, b) + height) > SSI_FITTING_TOLERANCE ||
	    std::fabs(std::max(a, b) - height) > SSI_FITTING_TOLERANCE)
	    return 1;
    }
    return 0;
}


// A plane close to the outside of the ring cuts the cylinder
// twice in one quadratic span. The upper part of the oval has
// to meet both lines, even with a shortened generating arc.
static int
check_clipped_torus_sections()
{
    const double major = 10.0, minor = 2.0;
    const double radius = major + minor;
    const double depth = 0.5 * SSI_INTERSECTION_TOLERANCE;
    const ON_3dVector radial(0.6, 0.8, 0.0);
    const ON_3dVector lateral = ON_CrossProduct(ON_3dVector::ZAxis, radial);
    const ON_3dPoint center = ON_3dPoint::Origin + (radius - depth) * radial;
    ON_PlaneSurface plane(ON_Plane(center, radial));
    for (int dir = 0; dir < 2; ++dir)
	if (!plane.SetExtents(dir, ON_Interval(-radius, radius), true))
	    return 1;

    const ON_Plane frame(ON_3dPoint::Origin, ON_3dVector::ZAxis);
    ON_NurbsSurface cylinder;
    std::unique_ptr<ON_RevSurface> torus(ON_Torus(frame, major, minor).RevSurfaceForm());
    if (!torus || !ON_Cylinder(ON_Circle(frame, radius), -minor).GetNurbForm(cylinder))
	return 1;
    const ON_Interval profile = torus->Domain(1);
    if (!torus->Trim(1, ON_Interval(profile.Min(), profile.ParameterAt(0.25))))
	return 1;

    const double width = std::sqrt(depth * (2.0 * radius - depth));
    const ON_Surface *surfaces[] = {&cylinder, torus.get()};
    for (const ON_Surface *surface : surfaces) {
	for (bool reverse : {false, true}) {
	    ON_ClassArray<ON_SSX_EVENT> events;
	    if (!transverse_sections(reverse ? surface : &plane,
		    reverse ? &plane : surface, 2, false, events))
		return 1;
	    for (double offset : {-width, width}) {
		const ON_3dPoint end = center + offset * lateral;
		int hits = 0;
		for (int i = 0; i < events.Count(); ++i) {
		    const ON_Curve &cut = *events[i].m_curve3d;
		    if (end.DistanceTo(cut.PointAtStart()) < SSI_FITTING_TOLERANCE ||
			end.DistanceTo(cut.PointAtEnd()) < SSI_FITTING_TOLERANCE)
			++hits;
		}
		if (hits != 1)
		    return 1;
	    }
	}
    }
    // The remaining eighth of the profile is clear of the plane.
    if (!torus->Trim(1, ON_Interval(profile.ParameterAt(0.125), profile.ParameterAt(0.25))))
	return 1;
    ON_ClassArray<ON_SSX_EVENT> events;
    return transverse_sections(&plane, torus.get(), 0, false, events) ? 0 : 1;
}


// A plane through the top of the tube touches a single circle.
// Moving it inward by less than the modeling tolerance produces two
// distinct circles, even on a patch left by an earlier Boolean.
static int
check_torus_latitudes(bool clipped)
{
    const double major = 134.0, minor = 8.0;
    const ON_Plane frame(ON_3dPoint::Origin, ON_3dVector::ZAxis);
    std::unique_ptr<ON_RevSurface> torus(ON_Torus(frame, major, minor).RevSurfaceForm());
    if (!torus)
	return 1;
    const ON_Interval rotation = torus->Domain(0);
    if (clipped && (!torus->Trim(0, ON_Interval(rotation.Min(), rotation.Mid())) ||
	    !torus->Transpose()))
	return 1;

    const double extent = major + minor;
    for (bool tangent : {true, false}) {
	const double height = tangent ? minor : minor - 0.1 * SSI_INTERSECTION_TOLERANCE;
	const double span = std::sqrt((minor - height) * (minor + height));
	const ON_Plane plane(ON_3dPoint(0.0, 0.0, height), frame.zaxis);
	ON_PlaneSurface cap(plane);
	for (int dir = 0; dir < 2; ++dir)
	    if (!cap.SetExtents(dir, ON_Interval(-extent, extent), true))
		return 1;

	const ON_Surface *surfaces[] = {&cap, torus.get()};
	const int expected = tangent ? 1 : 2;
	const auto type = tangent ? ON_SSX_EVENT::ssx_tangent : ON_SSX_EVENT::ssx_transverse;
	for (int order = 0; order < 2; ++order) {
	    const ON_Surface *a = surfaces[order], *b = surfaces[1 - order];
	    ON_ClassArray<ON_SSX_EVENT> events;
	    brlcad::SetIntersectionWorkBudget(brlcad::CreateIntersectionWorkBudget(1));
	    const int count = ON_Intersect(a, b, events, SSI_INTERSECTION_TOLERANCE,
		SSI_OVERLAP_TOLERANCE, SSI_FITTING_TOLERANCE);
	    brlcad::ClearIntersectionWorkBudget();
	    if (count != expected || events.Count() != expected)
		return 1;
	    double sum = 0.0;
	    for (int i = 0; i < count; ++i) {
		const ON_SSX_EVENT &event = events[i];
		const ON_ArcCurve *arc = ON_ArcCurve::Cast(event.m_curve3d);
		if (event.m_type != type || !arc || arc->IsClosed() == clipped ||
		    !ON_ArcCurve::Cast(order ? event.m_curveB : event.m_curveA) ||
		    !ON_LineCurve::Cast(order ? event.m_curveA : event.m_curveB) ||
		    !coherent_ssi_event(event, a, b, ON_ZERO_TOLERANCE))
		    return 1;
		const double offset = arc->m_arc.Radius() - major;
		if (std::fabs(std::fabs(offset) - span) > ON_ZERO_TOLERANCE)
		    return 1;
		sum += offset;
	    }
	    if (std::fabs(sum) > ON_ZERO_TOLERANCE)
		return 1;
	}
    }
    return 0;
}


// Branches must meet at identical points. A seam introduces two
// uses of an endpoint while a full crossing has four.
static bool
check_section_junctions(const ON_Surface *left, const ON_Surface *right,
    int sections, int junctions)
{
    ON_ClassArray<ON_SSX_EVENT> events;
    if (!transverse_sections(left, right, sections, false, events, 1))
	return false;
    std::map<ON_3dPoint, int> ends;
    for (int i = 0; i < events.Count(); ++i) {
	const auto &event = events[i];
	const ON_Curve &curve = *event.m_curve3d;
	if (!oriented_ssi_event(event, left, right, curve.Domain().Mid()))
	    return false;
	++ends[curve.PointAtStart()];
	++ends[curve.PointAtEnd()];
    }
    int crossings = 0;
    for (const auto &end : ends) {
	if (end.second == 4)
	    ++crossings;
	else if (end.second != 2)
	    return false;
    }
    return crossings == junctions;
}


// Each end of a chord contributes four branches, two split at
// the profile seam. Shortening the rotation retains just one end.
static int
check_torus_chord(double offset)
{
    const double major = 10.0, radius = 1.0;
    const ON_Plane frame(ON_3dPoint::Origin, ON_3dVector::XAxis, ON_3dVector::YAxis);
    std::unique_ptr<ON_RevSurface> ring(ON_Torus(frame, major, radius).RevSurfaceForm());
    const ON_Plane base(ON_3dPoint(-2.0 * major, offset, 0), -frame.zaxis, frame.yaxis);
    const ON_Cylinder cylinder(ON_Circle(base, radius), 4.0 * major);
    ON_NurbsSurface wall;
    if (!ring || !cylinder.GetNurbForm(wall))
	return 1;
    for (int ends : {2, 1}) {
	if (ends == 1) {
	    const auto turn = ring->Domain(0);
	    if (!ring->Trim(0, ON_Interval(turn.ParameterAt(0.25), turn.ParameterAt(0.75))) ||
		!ring->Transpose())
		return 1;
	}
	if (!check_section_junctions(ring.get(), &wall, 6 * ends, 2 * ends) ||
	    !check_section_junctions(&wall, ring.get(), 6 * ends, 2 * ends))
	    return 1;
    }
    return 0;
}


// At y = 5 +/- h the two inner branches have x^2 = 75 - 30h
// and 75 - 10h. Only the first reaches the cap at x = 8. Moving
// the start meridian into that branch cuts off both ends again.
static int
check_clipped_chord()
{
    const double major = 10.0, radius = 1.0, offset = 5.0, cap = 8.0;
    const ON_Plane frame(ON_3dPoint::Origin, ON_3dVector::XAxis, ON_3dVector::YAxis);
    std::unique_ptr<ON_RevSurface> ring(ON_Torus(frame, major, radius).RevSurfaceForm());
    const ON_Plane base(ON_3dPoint(0, offset, 0), -frame.zaxis, frame.yaxis);
    ON_NurbsSurface wall;
    if (!ring || !ON_Cylinder(ON_Circle(base, radius), cap).GetNurbForm(wall))
	return 1;
    for (bool trimmed : {false, true}) {
	const auto turn = ring->Domain(0);
	if (trimmed && !ring->Trim(0, ON_Interval(turn.ParameterAt(0.1), turn.ParameterAt(0.25))))
	    return 1;
	for (bool reverse : {false, true}) {
	    ON_ClassArray<ON_SSX_EVENT> events;
	    const ON_Surface *first = ring.get(), *second = &wall;
	    if (reverse)
		std::swap(first, second);
	    if (!transverse_sections(first, second, 1, false, events, 1))
		return 1;
	    const auto &cut = *events[0].m_curve3d;
	    for (const auto &p : {cut.PointAtStart(), cut.PointAtEnd()}) {
		const double error = trimmed ? std::atan2(p.y, p.x) - ring->m_angle.Min() : p.x - cap;
		if (std::fabs(error) > ON_ZERO_TOLERANCE)
		    return 1;
	    }
	}
    }
    return 0;
}


// Two perpendicular ring tori have four sign branches at each
// crossing. Moving either parameter seam splits four of those arcs.
static int
check_crossed_tori()
{
    const double major = 10.0, minor = 0.5;
    const ON_Plane first(ON_3dPoint::Origin, ON_3dVector::XAxis, ON_3dVector::YAxis);
    const ON_Plane second(ON_3dPoint::Origin, ON_3dVector::XAxis, -ON_3dVector::ZAxis);
    for (bool equal : {true, false}) {
	const double offset = equal ? 0.0 : 0.01;
	std::unique_ptr<ON_RevSurface> a(ON_Torus(first, major, minor).RevSurfaceForm());
	std::unique_ptr<ON_RevSurface> b(ON_Torus(second, major - offset, minor).RevSurfaceForm());
	if (!a || !b || !b->Transpose())
	    return 1;
	for (int seam : {0, 1, 2}) {
	    if (seam == 1 && !a->Rotate(0.5 * minor / major, first.zaxis, first.origin))
		return 1;
	    if (seam == 2 && !b->m_curve->Rotate(M_PI_2, second.yaxis,
		    second.origin + (major - offset) * second.xaxis))
		return 1;
	    for (bool reverse : {false, true}) {
		const auto *left = reverse ? b.get() : a.get();
		const auto *right = reverse ? a.get() : b.get();
		if (!check_section_junctions(left, right, 8 + 4 * seam, equal ? 4 : 0))
		    return 1;
	    }
	}
    }
    return 0;
}


// Equal meridian circles separated axially by twice half_gap meet at
// z = 0 and at radii major +/- sqrt(minor^2 - half_gap^2).
static int
check_coaxial_tori(bool split)
{
    const double major = 10.0, minor = 5.0, half_gap = 3.0;
    const double span = std::sqrt(minor * minor - half_gap * half_gap);
    const ON_Plane first(ON_3dPoint(0.0, 0.0, -half_gap), ON_3dVector::ZAxis);
    const ON_Plane second(ON_3dPoint(0.0, 0.0, half_gap),
	split ? first.yaxis : first.xaxis, split ? first.xaxis : first.yaxis);
    std::unique_ptr<ON_RevSurface> a(ON_Torus(first, major, minor).RevSurfaceForm());
    std::unique_ptr<ON_RevSurface> b(ON_Torus(second, major, minor).RevSurfaceForm());
    if (!a || !b || !b->Transpose())
	return 1;

    const int per_circle = split ? 2 : 1;
    ON_Interval profiles;
    for (bool reverse : {true, false}) {
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!transverse_sections(reverse ? a.get() : b.get(),
		reverse ? b.get() : a.get(), 2 * per_circle, !split, events, 1))
	    return 1;
	double sweep[2] = {0.0, 0.0};
	for (int i = 0; i < events.Count(); ++i) {
	    const ON_SSX_EVENT &event = events[i];
	    const ON_ArcCurve *circle = ON_ArcCurve::Cast(event.m_curve3d);
	    if (!circle || !ON_LineCurve::Cast(event.m_curveA) ||
		!ON_LineCurve::Cast(event.m_curveB))
		return 1;
	    const int outer = circle->m_arc.Radius() > major;
	    const double radius = outer ? major + span : major - span;
	    if (std::fabs(circle->m_arc.Radius() - radius) > ON_ZERO_TOLERANCE ||
		circle->m_arc.Center().DistanceTo(ON_3dPoint::Origin) > ON_ZERO_TOLERANCE)
		return 1;
	    sweep[outer] += circle->m_arc.AngleRadians();
	    const ON_Curve *trim = reverse ? event.m_curveA : event.m_curveB;
	    profiles[outer] = trim->PointAtStart().y;
	}
	for (double angle : sweep) {
	    if (std::fabs(angle - 2.0 * ON_PI) > ON_ZERO_TOLERANCE)
		return 1;
	}
    }
    // Retain just one of the two crossings, as after a previous cut.
    if (!a->Trim(1, ON_Interval(a->Domain(1).Min(), profiles.Mid())))
	return 1;
    ON_ClassArray<ON_SSX_EVENT> clipped;
    return transverse_sections(a.get(), b.get(), per_circle, !split, clipped, 1) ? 0 : 1;
}


// The offset cylinder encloses the axis. The top ring changes
// height and crosses each surface seam at a different point.
static int
check_offset_torus()
{
    const double major = 10.0, minor = 3.0;
    const double offset = 0.5, radius = major - offset;
    const ON_Plane frame(ON_3dPoint::Origin, ON_3dVector::XAxis, ON_3dVector::YAxis);
    std::unique_ptr<ON_RevSurface> torus(ON_Torus(frame, major, minor).RevSurfaceForm());
    const ON_Plane base(ON_3dPoint(offset, 0.0, 0.0), frame.yaxis, -frame.xaxis);
    const ON_Cylinder wall(ON_Circle(base, radius), 2.0 * minor);
    ON_NurbsSurface cylinder;
    if (!torus || !torus->Transpose() || !wall.GetNurbForm(cylinder))
	return 1;
    const double dr = std::hypot(offset, radius) - major;
    const ON_3dPoint seam(major, 0.0, minor);
    const ON_3dPoint rim(offset, radius, std::sqrt(minor * minor - dr * dr));
    const ON_Surface *surfaces[] = {torus.get(), &cylinder};
    for (int i = 0; i < 2; ++i) {
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!transverse_sections(surfaces[i], surfaces[1 - i], 2, false, events, 1))
	    return 1;
	for (int j = 0; j < events.Count(); ++j) {
	    const ON_Curve &curve = *events[j].m_curve3d;
	    ON_3dPoint p = curve.PointAtStart(), q = curve.PointAtEnd();
	    if (p.DistanceTo(seam) > q.DistanceTo(seam))
		std::swap(p, q);
	    if (p.DistanceTo(seam) > SSI_FITTING_TOLERANCE ||
		q.DistanceTo(rim) > SSI_FITTING_TOLERANCE)
		return 1;
	}
    }
    // Extending the cylinder through the lower half gives two distinct
    // closed curves when both surfaces start on the same meridian.
    const ON_Plane aligned(ON_3dPoint(offset, 0.0, -2.0 * minor), frame.xaxis, frame.yaxis);
    const ON_Cylinder full(ON_Circle(aligned, radius), 4.0 * minor);
    ON_ClassArray<ON_SSX_EVENT> both;
    if (!full.GetNurbForm(cylinder) ||
	!transverse_sections(&cylinder, torus.get(), 2, true, both, 1))
	return 1;
    const double z0 = both[0].m_curve3d->PointAtStart().z;
    const double z1 = both[1].m_curve3d->PointAtStart().z;
    if (std::fabs(std::fabs(z1 - z0) - 2.0 * minor) > SSI_FITTING_TOLERANCE)
	return 1;

    // Trim only the generating arc. Each half retains one entire
    // section. The other belongs to the omitted half of the tube.
    for (int side : {-1, 1}) {
	ON_RevSurface patch(*torus);
	const ON_Interval half = side > 0 ? ON_Interval(0.0, 0.5) : ON_Interval(0.5, 1.0);
	if (!patch.Trim(0, torus->Domain(0).ParameterAt(half)))
	    return 1;
	const ON_Surface *pair[] = {&patch, &cylinder};
	for (int i : {0, 1}) {
	    ON_ClassArray<ON_SSX_EVENT> retained;
	    if (!transverse_sections(pair[i], pair[1 - i], 1, true, retained, 1) ||
		std::fabs(retained[0].m_curve3d->PointAtStart().z - side * minor) > SSI_FITTING_TOLERANCE)
		return 1;
	}
    }

    // Give the wall an elliptical base and tilt its rulings in
    // the seam plane. There x = major + slope*z, so the torus
    // equation reduces to (1 + slope^2) z^2 = minor^2.
    const double slope = offset / (4.0 * minor);
    ON_Xform shear(ON_Xform::IdentityTransformation);
    shear.m_xform[0][2] = slope;
    shear.m_xform[1][1] = major / radius;
    if (!cylinder.Transform(shear))
	return 1;
    const double height = minor / std::hypot(1.0, slope);
    for (int i : {0, 1}) {
	ON_ClassArray<ON_SSX_EVENT> tilted;
	if (!transverse_sections(surfaces[i], surfaces[1 - i], 2, true, tilted, 1))
	    return 1;
	const double first = tilted[0].m_curve3d->PointAtStart().z;
	const double second = tilted[1].m_curve3d->PointAtStart().z;
	if (std::fabs(std::min(first, second) + height) > SSI_FITTING_TOLERANCE ||
	    std::fabs(std::max(first, second) - height) > SSI_FITTING_TOLERANCE)
	    return 1;
    }
    return 0;
}


// An eccentric cylinder at the outer radius leaves a single turn
// above the equator. Both arcs end at the same point on the seam.
// Clip once with the end of the cylinder and once with the torus.
static int
check_outer_torus_turn()
{
    const double major = 10.0, minor = 3.0, radius = major + minor;
    const double offset = 0.1, gap = minor - offset;
    const ON_Plane frame(ON_3dPoint::Origin, ON_3dVector::XAxis, ON_3dVector::YAxis);
    const ON_3dPoint turn(radius - offset, 0.0, std::sqrt((minor - gap) * (minor + gap)));
    // A base at the equator must not create point-sized sections
    // on the neighboring copy of the periodic profile.
    struct Case { double base; bool patch; };
    for (const auto &[base, patch] : {Case{-minor, false}, Case{-ON_EPSILON, false},
	Case{offset, false}, Case{-minor, true}}) {
	// Put the seam opposite the turn and remove it. Both arcs
	// still lie entirely on the transposed patch.
	const bool trimmed = base < -offset;
	const ON_Plane opposite(frame.origin, -frame.xaxis, -frame.yaxis);
	std::unique_ptr<ON_RevSurface> torus(ON_Torus(patch ? opposite : frame, major, minor).RevSurfaceForm());
	if (!torus)
	    return 1;
	const ON_Interval rotation = torus->Domain(0);
	if (patch && !torus->Trim(0, ON_Interval(rotation.ParameterAt(0.125), rotation.ParameterAt(0.875))))
	    return 1;
	const ON_Interval arc = torus->Domain(1);
	if (trimmed && (!torus->Trim(1, ON_Interval(arc.Min(), arc.Mid())) || !torus->Transpose()))
	    return 1;
	const ON_Plane plane(ON_3dPoint(-offset, 0.0, base), frame.xaxis, frame.yaxis);
	ON_NurbsSurface wall;
	if (!ON_Cylinder(ON_Circle(plane, radius), 2.0 * minor).GetNurbForm(wall))
	    return 1;

	// The other ends lie on both circles at the clipping height.
	const double h = trimmed ? 0.0 : base;
	const double r = major + std::sqrt((minor - h) * (minor + h));
	const double x = ((radius - r) * (radius + r) - offset * offset) / (2.0 * offset);
	const double y = std::sqrt((r - x) * (r + x));
	const ON_Surface *surfaces[] = {torus.get(), &wall};
	for (int i : {0, 1}) {
	    ON_ClassArray<ON_SSX_EVENT> events;
	    if (!transverse_sections(surfaces[i], surfaces[1 - i], 2, false, events, 1))
		return 1;
	    int balance = 0;
	    for (int j = 0; j < events.Count(); ++j) {
		const ON_Curve &curve = *events[j].m_curve3d;
		ON_3dPoint p = curve.PointAtStart(), q = curve.PointAtEnd();
		if (p.DistanceTo(turn) > q.DistanceTo(turn))
		    std::swap(p, q);
		const int side = q.y < 0.0 ? -1 : 1;
		balance += side;
		if (p.DistanceTo(turn) > SSI_FITTING_TOLERANCE ||
		    q.DistanceTo(ON_3dPoint(x, side * y, h)) > SSI_FITTING_TOLERANCE)
		    return 1;
	    }
	    if (balance)
		return 1;
	}
    }
    return 0;
}


// The small end is inside the tube and every ruling enters once.
// The wall seam splits the upper half. The lower half is a single
// branch with an end on each equator, even with the rails reversed.
static int
check_entering_taper()
{
    const double major = 50.0, minor = 1.0;
    const ON_Plane frame(ON_3dPoint::Origin, ON_3dVector::XAxis, ON_3dVector::YAxis);
    const ON_3dPoint base(5.0, major, 0.0), tip(0.0, major, 0.0);
    ON_NurbsSurface wall;
    if (!make_elliptical_wall(wall, base, ON_2dVector(2.0, 3.0),
	    tip, ON_2dVector(0.2, 0.3), frame.zaxis, frame.yaxis))
	return 1;
    std::unique_ptr<ON_RevSurface> torus(ON_Torus(frame, major, minor).RevSurfaceForm());
    if (!torus)
	return 1;
    const ON_Interval profile = torus->Domain(1);
    for (bool partial : {false, true}) {
	if (partial && (!torus->Trim(1, ON_Interval(profile.Mid(), profile.Max())) ||
		!torus->Transpose() || !wall.Reverse(1)))
	    return 1;
	const ON_Surface *surfaces[] = {torus.get(), &wall};
	for (int i : {0, 1}) {
	    ON_ClassArray<ON_SSX_EVENT> events;
	    if (!transverse_sections(surfaces[i], surfaces[1 - i], partial ? 1 : 2, false, events, 1))
		return 1;
	    int inner = 0, outer = 0;
	    for (int j = 0; j < events.Count(); ++j) {
		const auto &curve = *events[j].m_curve3d;
		for (const auto &p : {curve.PointAtStart(), curve.PointAtEnd()}) {
		    const double dr = std::hypot(p.x, p.y) - major;
		    if (std::fabs(p.z) > SSI_FITTING_TOLERANCE)
			continue;
		    if (std::fabs(std::fabs(dr) - minor) > SSI_FITTING_TOLERANCE)
			return 1;
		    if (dr > 0.0)
			++outer;
		    else
			++inner;
		}
	    }
	    if (inner != (partial ? 1 : 0) || outer != (partial ? 1 : 2))
		return 1;
	}
    }
    return 0;
}


// The near rim crosses the torus twice. On one side generators
// start in the tube, on the other they enter and then leave it.
// Changing seam placement must preserve both rim crossings.
static int
check_taper_torus(bool shortened)
{
    const double major = 10.0, minor = 5.0;
    const double radius = 14.0, height = 3.0, offset = 0.01;
    const ON_Plane frame(ON_3dPoint::Origin, ON_3dVector::XAxis, ON_3dVector::YAxis);
    std::unique_ptr<ON_RevSurface> torus(ON_Torus(frame, major, minor).RevSurfaceForm());
    if (!torus)
	return 1;
    const ON_3dPoint base(offset, 0.0, height), end(offset, 0.0, 9.0);
    const ON_2dVector near_axes(radius, radius), far_axes(6.0, 6.0);
    // Both branches fit on the first fifth of the meridian.
    // Bounding the cut by the full tube height would miss this.
    const ON_Interval arc = torus->Domain(1);
    if (shortened && !torus->Trim(1, ON_Interval(arc.Min(), arc.ParameterAt(0.2))))
	return 1;
    for (bool opposite : {true, false}) {
	ON_NurbsSurface wall;
	const ON_3dVector x = opposite ? -frame.xaxis : frame.xaxis;
	if (!make_elliptical_wall(wall, base, near_axes, end, far_axes, x) ||
	    (!opposite && !wall.Reverse(1)))
	    return 1;
	const ON_Surface *surfaces[] = {torus.get(), &wall};
	for (int i : {0, 1}) {
	    ON_ClassArray<ON_SSX_EVENT> events;
	    if (!transverse_section_counts(surfaces[i], surfaces[1 - i],
		    opposite ? 4 : 2, opposite ? 0 : 1, events, 1))
		return 1;
	    int ends[2] = {0, 0};
	    for (int j = 0; j < events.Count(); ++j) {
		const ON_Curve &curve = *events[j].m_curve3d;
		for (const auto &p : {curve.PointAtStart(), curve.PointAtEnd()}) {
		    if (std::fabs(p.z - height) > SSI_FITTING_TOLERANCE)
			continue;
		    // Equal radii at this height put both intersections
		    // on the perpendicular bisector of the two centers.
		    if (std::fabs(p.x - 0.5 * offset) > SSI_FITTING_TOLERANCE)
			return 1;
		    ++ends[p.y < 0.0 ? 0 : 1];
		}
	    }
	    if (ends[0] != 1 || ends[1] != 1)
		return 1;
	}
    }
    return 0;
}


// ELL conversion represents the meridian as a rational curve.
static std::unique_ptr<ON_RevSurface>
sphere_with_nurbs_meridian(const ON_Sphere &ball)
{
    std::unique_ptr<ON_RevSurface> sphere(ball.RevSurfaceForm(false));
    std::unique_ptr<ON_NurbsCurve> profile(ON_NurbsCurve::New());
    if (!sphere || !sphere->m_curve || !profile || !sphere->m_curve->GetNurbForm(*profile))
	return nullptr;
    delete sphere->m_curve;
    sphere->m_curve = profile.release();
    return sphere;
}


// Without a full cap, a tangent wall still supplies the entire
// meridian contact. Moving the wall seam from a pole to the equator
// splits one of the two meridians across opposite sides of the chart.
static int
check_wall_meridians()
{
    const double radius = SSI_CYLINDER_RADIUS;
    const ON_3dPoint center = ON_3dPoint::Origin;
    const auto sphere = sphere_with_nurbs_meridian(ON_Sphere(center, radius));
    ON_Brep body;
    const auto *shell = sphere ? body.NewFace(*sphere) : nullptr;
    if (!shell)
	return 1;

    const ON_2dVector radii(radius, radius);
    const ON_3dPoint opposite_center = center + SSI_CYLINDER_HEIGHT * ON_3dVector::XAxis;
    for (bool top : {false, true}) {
	for (bool pole : {false, true}) {
	    const auto &x = pole ? ON_3dVector::ZAxis : ON_3dVector::YAxis;
	    const auto &y = pole ? ON_3dVector::YAxis : ON_3dVector::ZAxis;
	    ON_Brep brep;
	    ON_NurbsSurface wall;
	    if (!make_elliptical_wall(wall, top ? opposite_center : center, radii,
		    top ? center : opposite_center, radii, x, y))
		return 1;
	    const auto *side = brep.NewFace(wall);
	    if (!side)
		return 1;
	    for (bool reverse : {false, true}) {
		const ON_BrepFace &a = reverse ? *shell : *side;
		const ON_BrepFace &b = reverse ? *side : *shell;
		ON_ClassArray<ON_SSX_EVENT> events;
		if (!brep_boolean_supporting_sections(a, b, events, SSI_INTERSECTION_TOLERANCE) ||
		    events.Count() != (pole ? 2 : 3))
		    return 1;
		double u = wall.Domain(0).Min();
		for (int i = 0; i < events.Count(); ++i) {
		    const ON_SSX_EVENT &event = events[i];
		    if (event.m_type != ON_SSX_EVENT::ssx_tangent ||
			!event.m_curve3d || !event.m_curveA || !event.m_curveB ||
			event.m_curve3d->Degree() != 2 ||
			event.m_curveA->Degree() != 1 || event.m_curveB->Degree() != 1 ||
			!coherent_ssi_event(event, &a, &b, ON_ZERO_TOLERANCE))
			return 1;
		    const auto *trace = reverse ? event.m_curveB : event.m_curveA;
		    ON_Interval span(trace->PointAtStart().x, trace->PointAtEnd().x);
		    span.MakeIncreasing();
		    if (!EQUAL(u, span.Min()) || !span.IsIncreasing())
			return 1;
		    u = span.Max();
		}
		if (!EQUAL(u, wall.Domain(0).Max()))
		    return 1;
	    }
	}
    }
    return 0;
}


// The oblique section crosses the rotation seam inside a quadrant.
// Verify the ellipse in model space independently of the fitted UVs.
static int
check_central_section()
{
    const double radius = SSI_CYLINDER_RADIUS;
    const ON_3dPoint origin = ON_3dPoint::Origin;
    const ON_Interval extent(-2.0 * radius, 2.0 * radius);
    ON_PlaneSurface plane(ON_Plane(origin, ON_3dVector(1.0, 2.0, 3.0)));
    if (!plane.SetExtents(0, extent) || !plane.SetExtents(1, extent))
	return 1;
    for (double scale : {1.0, 0.5}) {
	const auto shape = sphere_with_nurbs_meridian(ON_Sphere(origin, radius));
	ON_Xform stretch(1.0);
	stretch[2][2] = scale;
	if (!shape || !shape->m_curve->Transform(stretch))
	    return 1;
	const ON_Surface *surfaces[] = {&plane, shape.get()};
	for (int i = 0; i < 2; ++i) {
	    ON_ClassArray<ON_SSX_EVENT> events;
	    const ON_Surface *a = surfaces[i], *b = surfaces[1 - i];
	    if (!transverse_sections(a, b, SSI_PATCH_COUNT + 1, false, events, 1))
		return 1;
	    for (int j = 0; j < events.Count(); ++j) {
		const ON_Curve &curve = *events[j].m_curve3d;
		if (!oriented_ssi_event(events[j], a, b, curve.Domain().Mid()))
		    return 1;
		for (double t : {curve.Domain().Min(), curve.Domain().Mid(), curve.Domain().Max()}) {
		    ON_3dVector p = curve.PointAt(t) - origin;
		    p.z /= scale;
		    if (std::fabs(p.Length() - radius) > ON_ZERO_TOLERANCE)
			return 1;
		}
	    }
	}
    }
    return 0;
}


// A small change in just one semiaxis separates an isolated touch
// from two crossings or a complete tangent circle.
static int
check_sphere_clearance()
{
    const double r = SSI_CYLINDER_RADIUS;
    const double gap = SSI_INTERSECTION_TOLERANCE / 100.0;
    const ON_3dVector ruling = ON_3dVector::ZAxis;
    const ON_3dVector x = r * ON_3dVector::XAxis;
    const ON_3dVector y = r * ON_3dVector::YAxis;
    const ON_3dVector grow = gap * ON_3dVector::YAxis;
    const ON_3dVector shift = gap * ON_3dVector::XAxis;
    const auto enclosed = [&](const ON_3dVector &a, const ON_3dVector &b, const ON_3dVector &offset) {
	return extrusion_encloses_sphere(a, b, ruling, offset, r, ON_ZERO_TOLERANCE);
    };
    // Rotate the profile parameter frame without changing the ellipse.
    const ON_3dVector a = 0.6 * x + 0.8 * (y + grow);
    const ON_3dVector b = 0.6 * (y + grow) - 0.8 * x;
    if (!enclosed(x, y + grow, ruling) || !enclosed(a, b + ruling, ruling) ||
	enclosed(x, y, ruling) || enclosed(x - shift, y + grow, ruling) ||
	enclosed(a, b, shift) || enclosed(x, y + ruling, ruling)) {
	bu_log("Incorrect sphere clearance on an elliptical extrusion\n");
	return 1;
    }
    return 0;
}


static bool
quadratic_strip(ON_NurbsSurface &strip, const ON_3dPoint (&profile)[3],
    const ON_3dVector &ruling)
{
    if (!strip.Create(3, false, 3, 2, 3, 2))
	return false;
    for (int i : {0, 1}) {
	if (!strip.SetKnot(0, i, 0.0) || !strip.SetKnot(0, i + 2, 1.0) ||
	    !strip.SetKnot(1, i, i))
	    return false;
	for (int j : {0, 1, 2}) {
	    if (!strip.SetCV(j, i, i ? profile[j] + ruling : profile[j]))
		return false;
	}
    }
    return strip.IsValid();
}


// x = a*y^2 - b*y, extruded along z. With an interior knot
// extend the range from [0,1] to [-1,1] and split at y=0.
static bool
parabolic_strip(ON_NurbsSurface &strip, double a, double b, bool interior = false)
{
    const double start = interior ? -1.0 : 0.0;
    const double mid = (1.0 + start) / 2.0;
    const ON_3dPoint profile[] = {ON_3dPoint(start * (a * start - b), start, 0.0),
	ON_3dPoint(a * start - b * mid, mid, 0.0), ON_3dPoint(a - b, 1.0, 0.0)};
    return quadratic_strip(strip, profile, ON_3dVector::ZAxis) &&
	(!interior || strip.InsertKnot(0, 0.5, 2));
}


// With g = separation + slope*y, the parabolic cylinders
// z = (x-g)^2/scale and z = (x+g)^2/scale - drop meet at
// x = drop*scale/(4*g). The section turns sharply near y = 0,
// even though the lifts of a straight chord agree to tolerance.
static int
check_shallow_chords()
{
    const double scale = 100.0;
    const double separation = 0.02;
    const double slope = 0.1;
    const double drop = SSI_INTERSECTION_TOLERANCE;
    const double tolerance = drop / 10.0;
    ON_NurbsSurface strips[2];
    for (int side : {0, 1}) {
	const double sign = side ? -1.0 : 1.0;
	const ON_3dPoint vertex(sign * separation, 0.0, -side * drop);
	// A quadratic Bezier over [-scale/2, scale/2] has its
	// middle control as far below the vertex as the ends are above.
	const double rise = scale / 4.0;
	const ON_3dPoint profile[] = {
	    vertex + ON_3dVector(-scale / 2.0, 0.0, rise),
	    vertex - ON_3dVector(0.0, 0.0, rise),
	    vertex + ON_3dVector(scale / 2.0, 0.0, rise)};
	if (!quadratic_strip(strips[side], profile, ON_3dVector(sign * slope * scale, scale, 0.0)))
	    return 1;
    }
    for (int i : {0, 1}) {
	ON_ClassArray<ON_SSX_EVENT> events;
	if (ON_Intersect(&strips[i], &strips[1 - i], events, tolerance) != 1 ||
	    !events[0].m_curve3d)
	    return 1;
	// Up to the point where g doubles, the normals are within
	// the kernel's angular tolerance for a shallow crossing.
	for (double factor : {0.125, 0.25, 0.5, 1.0}) {
	    const double y = factor * separation / slope;
	    const double g = separation + slope * y;
	    const double x = drop * scale / (4.0 * g);
	    const ON_3dPoint witness(x, y, (x - g) * (x - g) / scale);
	    ON_ClassArray<ON_PX_EVENT> hits;
	    if (!ON_Intersect(witness, *events[0].m_curve3d, hits, tolerance)) {
		bu_log("Shallow section misses the crossing at y=%.17g\n", y);
		return 1;
	    }
	}
    }
    return 0;
}


// A negative second root lies outside both clipped strips. A positive
// one can be closer than the intersection tolerance to the shared rim.
// Check each section and its orientation independently.
static bool
check_ruling_roots(const ON_NurbsSurface &a, const ON_NurbsSurface &b, double gap)
{
    const int expected = gap > 0.0 ? 2 : 1;
    for (int swap : {0, 1}) {
	const auto *first = swap ? &b : &a, *second = swap ? &a : &b;
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!transverse_sections(first, second, expected, false, events, 1))
	    return false;
	int interior = 0;
	for (int i = 0; i < events.Count(); ++i) {
	    const ON_SSX_EVENT &event = events[i];
	    const ON_Curve &line = *event.m_curve3d;
	    const double y = line.PointAtStart().y;
	    const bool rim = ZERO(y);
	    if (line.Degree() != 1 || line.SpanCount() != 1 ||
		(!rim && std::fabs(y - gap) > std::fabs(gap) * ON_SQRT_EPSILON) ||
		!oriented_ssi_event(event, first, second, line.Domain().Mid())) {
		bu_log("Incorrect section beside common ruling at y=%.17g\n", y);
		return false;
	    }
	    if (!rim)
		++interior;
	}
	if (interior != expected - 1)
	    return false;
    }
    return true;
}


// The profiles x=y^2 and x=-y^2+y/2 cross at y=0 and y=1/4.
// The notched wall reaches full height only past y=1/2. Moving
// the other wall down restores both intersections without changing
// either profile or the parameter bounds of the notch.
static int
check_trimmed_rulings()
{
    ON_NurbsSurface strip;
    if (!parabolic_strip(strip, 1.0, 0.0, true))
	return 1;
    ON_Brep wall;
    auto &face = wall.NewFace(wall.AddSurface(strip.DuplicateSurface()));
    auto &loop = wall.NewLoop(ON_BrepLoop::outer, face);
    const double step = 0.25;
    const double corner = strip.Domain(0).ParameterAt(0.75);
    const ON_2dPoint rim[] = {ON_2dPoint(0, 0), ON_2dPoint(1, 0), ON_2dPoint(1, 1),
	ON_2dPoint(corner, 1), ON_2dPoint(corner, step), ON_2dPoint(0, step)};
    ON_2dPoint previous = *std::rbegin(rim);
    for (const auto &point : rim) {
	auto *line = new ON_LineCurve(previous, point);
	wall.NewTrim(false, loop, wall.AddTrimCurve(line));
	previous = point;
    }
    wall.SetTrimBoundingBoxes(false);

    for (bool cut : {false, true}) {
	ON_NurbsSurface other;
	ON_Brep peer;
	const double height = cut ? step / 2.0 : 2.0 * step;
	if (!parabolic_strip(other, -1.0, -0.5, true) ||
	    !other.Translate(height * ON_3dVector::ZAxis) || !other.Transpose() || !peer.NewFace(other))
	    return 1;
	for (bool swap : {false, true}) {
	    const auto &a = swap ? peer.m_F[0] : face;
	    const auto &b = swap ? face : peer.m_F[0];
	    ON_ClassArray<ON_SSX_EVENT> events;
	    const bool handled = brep_boolean_supporting_sections(a, b, events, SSI_INTERSECTION_TOLERANCE);
	    const bool separated = handled && !events.Count();
	    if (separated == cut) {
		bu_log("Incorrect trimmed wall separation (cut %d, swap %d, handled %d, events %d)\n",
		    cut, swap, handled, events.Count());
		return 1;
	    }
	}
    }
    return 0;
}


// Two unit parabolas with different interior knots. Translating the
// second keeps the profiles disjoint. Tilting it through four times
// that offset puts the sole crossing a quarter of the way along.
static int
check_projected_extrusions()
{
    const double offset = ON_SQRT_EPSILON;
    const double crossing = 0.25;
    ON_NurbsSurface a;
    ON_Brep wall;
    if (!parabolic_strip(a, 1.0, 0.0) || !a.InsertKnot(0, 0.75, 2) || !wall.NewFace(a))
	return 1;
    for (bool cut : {false, true}) {
	ON_NurbsSurface b;
	ON_Brep peer;
	if (!parabolic_strip(b, 1.0, cut ? offset / crossing : 0.0) ||
	    !b.Translate(ON_3dVector(offset, 0.0, 0.0)) ||
	    !b.InsertKnot(0, 0.5, 2) || !b.Transpose() || !peer.NewFace(b))
	    return 1;
	for (bool swap : {false, true}) {
	    const auto &first = swap ? peer.m_F[0] : wall.m_F[0];
	    const auto &second = swap ? wall.m_F[0] : peer.m_F[0];
	    ON_ClassArray<ON_SSX_EVENT> events;
	    if (!brep_boolean_supporting_sections(first, second, events, SSI_INTERSECTION_TOLERANCE) ||
		events.Count() != (cut ? 1 : 0)) {
		bu_log("Incorrect projected section count (cut %d, swap %d)\n", cut, swap);
		return 1;
	    }
	    if (!cut)
		continue;
	    const auto &event = events[0];
	    const auto *line = event.m_curve3d;
	    if (event.m_type != ON_SSX_EVENT::ssx_transverse || !line || !event.m_curveA || !event.m_curveB ||
		line->Degree() != 1 || line->SpanCount() != 1 ||
		std::fabs(line->PointAtStart().y - crossing) > ON_ZERO_TOLERANCE ||
		!coherent_ssi_event(event, &first, &second) ||
		!oriented_ssi_event(event, &first, &second, line->Domain().Mid())) {
		bu_log("Incorrect projected generator (swap %d)\n", swap);
		return 1;
	    }
	}
    }
    return 0;
}


static int
check_offset_ruling()
{
    ON_NurbsSurface wall;
    if (!parabolic_strip(wall, 1.0, 0.0))
	return 1;

    // Against x = y^2 for y >= 0, compare a second extrusion with
    // y = t - gap, x = 2*t^2 - tilt*t - offset. Its tip protrudes
    // past x = 0. Only t >= gap is reachable from the first strip.
    const double gap = SSI_INTERSECTION_TOLERANCE;
    const double offset = gap * gap / 16.0;
    const auto check = [&](double tilt, bool expected) {
	ON_NurbsSurface peer;
	if (!parabolic_strip(peer, 2.0, tilt) ||
	    !peer.Translate(ON_3dVector(-offset, -gap, 0.0)))
	    return false;
	for (int order : {0, 1}) {
	    if ((order && !peer.Reverse(0)) ||
		separated_at_rim(wall, 1, peer, 1, ON_ZERO_TOLERANCE) != expected)
		return false;
	}
	return true;
    };
    // In the second case x - y^2 changes sign just inside the rim.
    if (!check(gap / 4.0, true) || !check(2.0 * gap, false)) {
	bu_log("Incorrect separation at an offset ruling\n");
	return 1;
    }
    return 0;
}


static int
check_common_ruling()
{
    ON_NurbsSurface broad, narrow, crossing;
    if (!parabolic_strip(broad, 1, 0) || !parabolic_strip(narrow, 2, 0) ||
	!parabolic_strip(crossing, 2, ON_SQRT_EPSILON))
	return 1;
    const auto separated = [&](const ON_NurbsSurface &a, const ON_NurbsSurface &b) {
	return separated_at_rim(a, 1, b, 1, ON_ZERO_TOLERANCE) ||
	    separated_at_rim(b, 1, a, 1, ON_ZERO_TOLERANCE);
    };

    // Tilting the tangent introduces another common ruling at
    // y = sqrt(epsilon). Even this short arc needs a section.
    if (!separated(broad, narrow) || separated(broad, crossing) || separated(broad, broad))
	return 1;
    if (!check_ruling_roots(broad, crossing, ON_SQRT_EPSILON) ||
	!narrow.Reverse(0) || !crossing.Reverse(0) || !separated(broad, narrow) ||
	separated(broad, crossing) || !check_ruling_roots(broad, crossing, ON_SQRT_EPSILON))
	return 1;

    // Reverse the tilt and clip the shorter strip near the shared
    // ruling. The sole crossing still has a definite orientation.
    ON_NurbsSurface clipped;
    const double outside = -ON_SQRT_EPSILON;
    if (!parabolic_strip(clipped, 2, outside) ||
	!clipped.Trim(0, ON_Interval(0.0, SSI_INTERSECTION_TOLERANCE)) ||
	!check_ruling_roots(broad, clipped, outside) ||
	!clipped.Reverse(0) || !clipped.Transpose() ||
	!check_ruling_roots(broad, clipped, outside))
	return 1;

    // Reparameterize the short parabola with weights 1/4, 1/2, 1.
    // Both crossings stay in the first of two spans on the long one.
    if (!broad.InsertKnot(0, 0.5, 2) || !crossing.Trim(0, ON_Interval(-0.125, 0.0)) ||
	!crossing.MakeRational())
	return 1;
    for (int i : {0, 1}) {
	for (int k : {0, 1}) {
	    ON_4dPoint p;
	    if (!crossing.GetCV(i, k, p))
		return 1;
	    p *= i ? 0.5 : 0.25;
	    if (!crossing.SetCV(i, k, p))
		return 1;
	}
    }
    if (!crossing.Reverse(1) || !crossing.Transpose() ||
	!check_ruling_roots(broad, crossing, ON_SQRT_EPSILON))
	return 1;

    // The same pair of lines crosses at and just beside a double
    // knot. The extra span lies beyond the end of the shorter strip.
    if (!parabolic_strip(broad, 1, 0, true) ||
	!parabolic_strip(crossing, 2, ON_SQRT_EPSILON, true) ||
	!check_ruling_roots(broad, crossing, ON_SQRT_EPSILON) ||
	!broad.InsertKnot(0, 0.25, 2) || !crossing.Trim(0, ON_Interval(0.4375, 1.0)) ||
	!broad.Reverse(0) || !crossing.Transpose() ||
	!check_ruling_roots(broad, crossing, ON_SQRT_EPSILON))
	return 1;

    // Straighten the negative half of the second parabola to
    // x = -gap*y. There is now a third crossing at y = -gap.
    const double gap = 0.25;
    if (!parabolic_strip(broad, 1, 0, true) ||
	!parabolic_strip(crossing, 2, gap, true))
	return 1;
    for (int i : {0, 1})
	if (!crossing.SetCV(0, i, ON_3dPoint(gap, -1.0, i)))
	    return 1;
    ON_ClassArray<ON_SSX_EVENT> events;
    if (!transverse_sections(&broad, &crossing, 3, false, events))
	return 1;
    return 0;
}


// A small eccentricity opens a long section just below the end of
// the strip. Approximating the rim by a circle shifts the deep part
// of the section even though the change in radius is below tolerance.
static int
check_sphere_strip()
{
    const double radius = SSI_CYLINDER_RADIUS;
    const double length = 20.0 * radius;
    const double offset = SSI_INTERSECTION_TOLERANCE;
    const ON_3dVector axis(0.0, -0.6, 0.8);
    const ON_3dVector x = -ON_3dVector::XAxis;
    const ON_3dVector y = ON_CrossProduct(axis, x);
    const ON_3dPoint rim = ON_3dPoint::Origin + offset * (y + 0.4 * axis);
    const ON_Plane base(rim - length * axis, x, y);
    const ON_Cylinder cylinder(ON_Circle(base, radius), length);
    ON_NurbsSurface strip;
    const auto sphere = sphere_with_nurbs_meridian(ON_Sphere(ON_3dPoint::Origin, radius));
    if (!sphere || !cylinder.GetNurbForm(strip) ||
	!strip.SetDomain(0, 0, 1) || !strip.SetDomain(1, 0, 1))
	return 1;
    const ON_3dVector delta = offset * (0.02 * y + 0.002 * axis);
    ON_Xform shear(1.0);
    for (int i = 0; i < 3; ++i) {
	for (int j = 0; j < 3; ++j)
	    shear[i][j] += delta[i] * y[j] / radius;
	shear[i][3] = -delta[i] * offset / radius;
    }
    if (!strip.Transform(shear))
	return 1;

    // Independently intersect a ruling well away from the turns.
    const double u = 0.875;
    const ON_3dPoint end = strip.PointAt(u, 1.0);
    const ON_3dVector p = end - ON_3dPoint::Origin;
    const double h = p * axis;
    const double depth = h + std::sqrt(radius * radius - (p - h * axis).LengthSquared());
    const ON_3dPoint witness = end - depth * axis;
    const ON_Surface *surfaces[] = {&strip, sphere.get()};
    for (int i = 0; i < 2; ++i) {
	ON_ClassArray<ON_SSX_EVENT> events;
	const ON_Surface *a = surfaces[i], *b = surfaces[1 - i];
	// Two returns at the rim and a long arc split at the sphere seam.
	if (!transverse_sections(a, b, 4, false, events, 1))
	    return 1;
	int hits = 0;
	for (int j = 0; j < events.Count(); ++j) {
	    const auto &event = events[j];
	    const ON_Curve *curve = event.m_curve3d;
	    if (!oriented_ssi_event(event, a, b, curve->Domain().Mid()))
		return 1;
	    ON_ClassArray<ON_PX_EVENT> points;
	    if (ON_Intersect(witness, *curve, points, SSI_INTERSECTION_TOLERANCE))
		++hits;
	}
	if (hits != 1)
	    return 1;
    }

    // Rulings parallel to the sphere seam plane cross it on both
    // branches at the same profile parameter. Rotate the strip so
    // this crossing is distinct from its own seam.
    const ON_Plane parallel(ON_3dPoint(0.0, 0.0, -0.5 * length),
	ON_3dVector(0.6, 0.8, 0.0), ON_3dVector(-0.8, 0.6, 0.0));
    const ON_Cylinder upright(ON_Circle(parallel, 0.5 * radius), length);
    ON_ClassArray<ON_SSX_EVENT> sections;
    if (!upright.GetNurbForm(strip) ||
	!transverse_sections(&strip, sphere.get(), 4, false, sections, 1))
	return 1;
    return 0;
}


// A generator through the axis crosses both poles. Each pole has
// two incident arcs, with opposite one-sided longitudes. Connecting
// them across the parameter rectangle produces a zero-length cut.
static int
check_polar_rulings()
{
    const double r = SSI_CYLINDER_RADIUS;
    const double radius = 4.0 * r;
    const ON_Plane base(ON_3dPoint(-radius, 0.0, -radius),
	-ON_3dVector::YAxis, ON_3dVector::XAxis);
    ON_NurbsSurface wall;
    const ON_Cylinder cylinder(ON_Circle(base, radius), 2.0 * radius);
    if (!cylinder.GetNurbForm(wall))
	return 1;

    for (double ratio : {0.25, 1.0, 2.0}) {
	const auto shape = sphere_with_nurbs_meridian(ON_Sphere(ON_3dPoint::Origin, r));
	if (!shape || !shape->Transform(ON_Xform::ScaleTransformation(
		ON_Plane::World_xy, 1.0, 1.0, ratio)))
	    return 1;
	const ON_Surface *surfaces[] = {&wall, shape.get()};
	for (int i : {0, 1}) {
	    const ON_Surface *a = surfaces[i], *b = surfaces[1 - i];
	    ON_ClassArray<ON_SSX_EVENT> events;
	    if (!transverse_sections(a, b, 4, false, events, 1))
		return 1;
	    bool reached[2][2] = {};
	    for (int j = 0; j < events.Count(); ++j) {
		const auto &event = events[j];
		const auto &curve = *event.m_curve3d;
		if (!oriented_ssi_event(event, a, b, curve.Domain().Mid()))
		    return 1;
		const auto *trace = i ? event.m_curveA : event.m_curveB;
		for (int end : {0, 1}) {
		    const auto p = end ? curve.PointAtEnd() : curve.PointAtStart();
		    const ON_3dPoint pole(0.0, 0.0, p.z < 0.0 ? -r*ratio : r*ratio);
		    if (p.DistanceTo(pole) > ON_ZERO_TOLERANCE)
			continue;
		    const auto uv = end ? trace->PointAtEnd() : trace->PointAtStart();
		    if (!NEAR_ZERO(std::cos(uv.x), ON_ZERO_TOLERANCE))
			return 1;
		    reached[p.z > 0.0][uv.x > ON_PI] = true;
		}
	    }
	    for (const auto &pole : reached)
		if (!pole[0] || !pole[1])
		    return 1;
	}
    }
    return 0;
}


// A shared sphere and torus center gives a constant radius on the
// meridian. Keep the complete circle strictly to one side of the
// sphere seam so its trace closes on the same parameter chart.
static int
check_centered_sphere_torus()
{
    const double major = 10.0, minor = 5.0, height = 4.0;
    const double radius = major + std::sqrt(minor * minor - height * height);
    const ON_Sphere ball(ON_3dPoint::Origin, std::hypot(radius, height));
    const ON_Plane frame(ON_3dPoint::Origin, ON_3dVector::XAxis, -ON_3dVector::ZAxis);
    std::unique_ptr<ON_RevSurface> torus(ON_Torus(frame, major, minor).RevSurfaceForm());
    const auto sphere = sphere_with_nurbs_meridian(ball);
    if (!torus || !sphere)
	return 1;
    const ON_Surface *surfaces[] = {torus.get(), sphere.get()};
    for (int i = 0; i < 2; ++i) {
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!transverse_sections(surfaces[i], surfaces[1 - i], 2, true, events, 1))
	    return 1;
	int positive = 0;
	for (int j = 0; j < events.Count(); ++j) {
	    const ON_ArcCurve *curve = ON_ArcCurve::Cast(events[j].m_curve3d);
	    if (!curve || std::fabs(curve->m_arc.Radius() - radius) > ON_ZERO_TOLERANCE)
		return 1;
	    const ON_3dPoint center = curve->m_arc.Center();
	    const bool upper = center.y > 0.0;
	    if (center.DistanceTo(ON_3dPoint(0.0, upper ? height : -height, 0.0)) >
		    ON_ZERO_TOLERANCE)
		return 1;
	    if (upper)
		++positive;
	}
	if (positive != 1)
	    return 1;
    }
    return 0;
}


static int
check_parallel_cylinder_sections(double radius, double other_radius, double spacing, bool clipped)
{
    // Place both seams away from the two close vertical lines. The
    // shorter cylinder limits both ends of each intersection.
    const double half_height = 6.0;
    const double x = (spacing * spacing + radius * radius - other_radius * other_radius) /
	(2.0 * spacing);
    const double y = std::sqrt(radius * radius - x * x);
    const ON_Plane base(ON_3dPoint(0, 0, -2.0 * half_height),
	ON_3dVector::YAxis, -ON_3dVector::XAxis);
    const ON_Plane offset(ON_3dPoint(spacing, 0, -half_height),
	ON_3dVector::YAxis, -ON_3dVector::XAxis);
    const ON_Cylinder tall(ON_Circle(base, radius), 4.0 * half_height);
    const ON_Cylinder short_cylinder(ON_Circle(offset, other_radius), 2.0 * half_height);
    ON_NurbsSurface a, b;
    if (!normalized_cylinders(tall, short_cylinder, a, b))
	return 1;

    // The crossings are near three quarters of a turn. Keep the
    // half profile around them and reverse the other ruling axis.
    if (clipped && (!a.Trim(0, ON_Interval(0.5, 1.0)) ||
	    !b.Reverse(1) || !b.Transpose()))
	return 1;

    // Whole circles need no surface subdivision. The clipped rail
    // still exercises the general profile intersection.
    const size_t budget = clipped ? 0 : 1;
    for (int order = 0; order < 2; ++order) {
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!transverse_sections(order ? &b : &a, order ? &a : &b, 2, false, events, budget))
	    return 1;
	int positive = 0;
	for (int i = 0; i < events.Count(); ++i) {
	    if (!ON_LineCurve::Cast(events[i].m_curve3d) ||
		!ON_LineCurve::Cast(events[i].m_curveA) ||
		!ON_LineCurve::Cast(events[i].m_curveB))
		return 1;
	    const ON_Curve &line = *events[i].m_curve3d;
	    ON_3dPoint low = line.PointAtStart(), high = line.PointAtEnd();
	    if (low.z > high.z)
		std::swap(low, high);
	    const double side = low.y > 0.0 ? y : -y;
	    if (low.DistanceTo(ON_3dPoint(x, side, -half_height)) > SSI_INTERSECTION_TOLERANCE ||
		high.DistanceTo(ON_3dPoint(x, side, half_height)) > SSI_INTERSECTION_TOLERANCE)
	    {
		bu_log("Incorrect parallel cylinder section in order %d\n", order);
		return 1;
	    }
	    if (side > 0.0)
		++positive;
	}
	if (positive != 1) {
	    bu_log("Duplicate parallel cylinder section\n");
	    return 1;
	}
    }
    return 0;
}


static int
check_local_extrusion_sections()
{
    const double major = 10.0, minor = 8.0, radius = 6.0, spacing = 5.0;
    const double height = SSI_CYLINDER_HEIGHT;
    const double coordinate_offset = 10000.0;
    const ON_Interval profile(0.3, 0.4);

    // Eliminate z from the ellipse and circle equations. The smaller
    // quadratic root is their only crossing on this partial profile.
    const double quadratic = 1.0 - (minor * minor) / (major * major);
    const double constant = spacing * spacing + minor * minor - radius * radius;
    const double y = constant / (spacing + std::sqrt(spacing * spacing - quadratic * constant));
    const double z = -minor * std::sqrt(1.0 - y * y / (major * major));
    for (double offset : {0.0, coordinate_offset}) {
	const ON_Plane frame(ON_3dPoint(offset, 0, 0), ON_3dVector::ZAxis, ON_3dVector::YAxis);
	const ON_Plane other(ON_3dPoint(offset - 0.25 * height, spacing, 0),
	    ON_3dVector::ZAxis, ON_3dVector::YAxis);
	const ON_Cylinder ellipse(ON_Circle(frame, major), height);
	const ON_Cylinder circle(ON_Circle(other, radius), 0.5 * height);
	ON_NurbsSurface a, b;
	if (!normalized_cylinders(ellipse, circle, a, b))
	    return 1;
	ON_Xform stretch(1.0);
	stretch[2][2] = minor / major;
	if (!a.Transform(stretch) || !a.Trim(0, profile) ||
	    !b.Reverse(1) || !b.Transpose())
	    return 1;

	for (int order : {0, 1}) {
	    const ON_Surface *first = order ? &b : &a;
	    const ON_Surface *second = order ? &a : &b;
	    ON_ClassArray<ON_SSX_EVENT> events;
	    if (!transverse_sections(first, second, 1, false, events))
		return 1;
	    const ON_Curve &line = *events[0].m_curve3d;
	    if (!ON_LineCurve::Cast(&line) || !ON_LineCurve::Cast(events[0].m_curveA) ||
		!ON_LineCurve::Cast(events[0].m_curveB) ||
		!oriented_ssi_event(events[0], first, second, line.Domain().Mid()))
	    {
		bu_log("Parallel elliptical extrusions did not return an exact generator\n");
		return 1;
	    }
	    ON_3dPoint low = line.PointAtStart(), high = line.PointAtEnd();
	    if (low.x > high.x)
		std::swap(low, high);
	    if (low.DistanceTo(ON_3dPoint(offset - 0.75 * height, y, z)) > SSI_INTERSECTION_TOLERANCE ||
		high.DistanceTo(ON_3dPoint(offset - 0.25 * height, y, z)) > SSI_INTERSECTION_TOLERANCE)
	    {
		bu_log("Incorrect parallel elliptical extrusion generator at offset %g\n", offset);
		return 1;
	    }
	}
    }
    return 0;
}


static int
check_sheared_cylinder_sections()
{
    // Offset perpendicular to the seam. The profiles cross on either
    // side of the axis, with one crossing very close to the seam.
    const double radius = SSI_CYLINDER_RADIUS;
    const double height = SSI_CYLINDER_HEIGHT;
    const double offset = 0.0015;
    const double slope = 5.0e-8;
    const ON_Cylinder tall(ON_Circle(ON_3dPoint(0, 0, -height), radius), 2.0 * height);
    const ON_Cylinder short_cylinder(
	ON_Circle(ON_3dPoint(0, offset, -0.5 * height), radius), height);
    ON_Xform shear(1.0);
    shear[1][2] = slope;
    ON_NurbsSurface a, b;
    if (!normalized_cylinders(tall, short_cylinder, a, b) || !b.Transform(shear))
	return 1;

    for (int order = 0; order < 2; ++order) {
	ON_ClassArray<ON_SSX_EVENT> events;
	if (!transverse_sections(order ? &b : &a, order ? &a : &b, 2, false, events, 1))
	    return 1;
	int positive = 0;
	for (int i = 0; i < events.Count(); ++i) {
	    const ON_Curve &curve = *events[i].m_curve3d;
	    ON_3dPoint ends[] = {curve.PointAtStart(), curve.PointAtEnd()};
	    if (ends[0].z > ends[1].z)
		std::swap(ends[0], ends[1]);
	    const int side = ends[0].x > 0.0 ? 1 : -1;
	    if (side > 0)
		++positive;
	    for (int end = 0; end < 2; ++end) {
		const double z = (end - 0.5) * height;
		const double y = 0.5 * (offset + slope * z);
		const double x = side * std::sqrt(radius * radius - y * y);
		if (ends[end].DistanceTo(ON_3dPoint(x, y, z)) > SSI_INTERSECTION_TOLERANCE)
		    return 1;
	    }
	}
	if (positive != 1)
	    return 1;
    }
    return 0;
}


static int
check_coincident_cylinder_events()
{
    const ON_Cylinder first_cylinder(
	ON_Circle(ON_3dPoint(0.0, 0.0, -SSI_CYLINDER_HEIGHT * 0.5),
		  SSI_CYLINDER_RADIUS),
	SSI_CYLINDER_HEIGHT);
    const ON_Cylinder second_cylinder(
	ON_Circle(ON_3dPoint(0.0, 0.0,
		SSI_CYLINDER_OVERLAP_OFFSET - SSI_CYLINDER_HEIGHT * 0.5),
		  SSI_CYLINDER_RADIUS),
	SSI_CYLINDER_HEIGHT);
    ON_NurbsSurface first_surface;
    ON_NurbsSurface second_surface;
    if (first_cylinder.GetNurbForm(first_surface) == 0 ||
	second_cylinder.GetNurbForm(second_surface) == 0) {
	return 1;
    }

    const ON_Interval first_u = first_surface.Domain(0);
    const ON_Interval second_u = second_surface.Domain(0);
    const ON_Interval first_patch_u(first_u.ParameterAt(SSI_CYLINDER_PATCH_START),
	first_u.ParameterAt(SSI_CYLINDER_PATCH_END));
    const ON_Interval second_patch_u(second_u.ParameterAt(SSI_CYLINDER_PATCH_START),
	second_u.ParameterAt(SSI_CYLINDER_PATCH_END));
    if (!first_surface.Trim(0, first_patch_u) ||
	!second_surface.Trim(0, second_patch_u)) {
	return 1;
    }

    ON_ClassArray<ON_SSX_EVENT> events;
    ON_Intersect(&first_surface, &second_surface, events,
	SSI_INTERSECTION_TOLERANCE, SSI_OVERLAP_TOLERANCE,
	SSI_FITTING_TOLERANCE);

    int failures = 0;
    int overlap_count = 0;
    for (int event_index = 0; event_index < events.Count(); ++event_index) {
	const ON_SSX_EVENT &event = events[event_index];
	if (event.m_type != ON_SSX_EVENT::ssx_overlap) {
	    continue;
	}
	overlap_count++;
	if (!valid_ssi_curve("coincident-cylinder 3D", event.m_curve3d) ||
	    !valid_ssi_curve("coincident-cylinder surface A", event.m_curveA) ||
	    !valid_ssi_curve("coincident-cylinder surface B", event.m_curveB) ||
	    !coherent_ssi_event(event, &first_surface, &second_surface)) {
	    failures++;
	}
    }

    if (overlap_count == 0) {
	bu_log("coincident-cylinder SSI did not return an overlap event\n");
	failures++;
    }

    return failures;
}


static int
check_grazing_cylinder_hits()
{
    const double radius = 2.0;
    const double half_span = 0.5 * radius;
    const ON_Cylinder cylinder(ON_Circle(ON_3dPoint(0, 0, -half_span), radius),
	2.0 * half_span);
    ON_NurbsSurface wall;
    if (!cylinder.GetNurbForm(wall))
	return 1;

    // At this depth the midpoint is clear of the overlap tolerance,
    // but several subdivision seeds near each root are within it.
    const double depth = SSI_OVERLAP_TOLERANCE + SSI_INTERSECTION_TOLERANCE;
    for (double y : {radius - depth, radius}) {
	const ON_LineCurve line(ON_3dPoint(-half_span, y, 0),
	    ON_3dPoint(half_span, y, 0));
	ON_SimpleArray<ON_X_EVENT> events;
	const double x = std::sqrt(radius * radius - y * y);
	const int expected = ZERO(x) ? 1 : 2;
	if (ON_Intersect(&line, &wall, events, SSI_INTERSECTION_TOLERANCE,
		SSI_OVERLAP_TOLERANCE) != expected || events.Count() != expected)
	{
	    bu_log("Expected %d cylinder contacts at y=%g, got %d\n",
		expected, y, events.Count());
	    return 1;
	}
	// Newton seeds can converge to the roots in either order.
	if (expected == 2 && events[0].m_A[0].x > events[1].m_A[0].x)
	    std::swap(events[0], events[1]);
	for (int i = 0; i < expected; ++i) {
	    const ON_3dPoint root(i ? x : -x, y, 0);
	    const ON_X_EVENT &hit = events[i];
	    if (hit.m_type != ON_X_EVENT::csx_point ||
		root.DistanceTo(line.PointAt(hit.m_a[0])) > SSI_INTERSECTION_TOLERANCE ||
		root.DistanceTo(wall.PointAt(hit.m_b[0], hit.m_b[1])) > SSI_INTERSECTION_TOLERANCE)
	    {
		bu_log("Missing isolated cylinder contact at (%g, %g, 0)\n", root.x, y);
		return 1;
	    }
	}
    }
    return 0;
}


static int
check_offset_circle(const ON_NurbsSurface &wall, double offset_y)
{
    // The circle passes within tolerance of the cylinder at the seam.
    // The two actual intersections lie on the perpendicular bisector
    // of the centers.  A clamped Newton step reported overlapping arcs.
    const double radius = SSI_CYLINDER_RADIUS;
    const ON_3dVector offset(0.5 * SSI_INTERSECTION_TOLERANCE, offset_y, 0);
    const ON_Circle circle(ON_3dPoint::Origin + offset, radius);
    ON_NurbsCurve curve;
    if (!circle.GetNurbForm(curve))
	return 1;
    ON_SimpleArray<ON_X_EVENT> events;
    if (ON_Intersect(&curve, &wall, events, SSI_INTERSECTION_TOLERANCE,
	    SSI_OVERLAP_TOLERANCE) != 2 || events.Count() != 2)
    {
	bu_log("Expected two offset circle crossings, got %d events\n", events.Count());
	return 1;
    }

    const ON_3dPoint midpoint = ON_3dPoint::Origin + 0.5 * offset;
    ON_3dVector chord = ON_CrossProduct(offset, ON_3dVector::ZAxis);
    if (!chord.Unitize())
	return 1;
    chord *= std::sqrt(radius * radius - 0.25 * offset.LengthSquared());
    if (ON_DotProduct(events[0].m_A[0] - midpoint, chord) < 0.0)
	chord = -chord;
    for (int i = 0; i < events.Count(); ++i) {
	const ON_X_EVENT &hit = events[i];
	const ON_3dPoint root = i ? midpoint - chord : midpoint + chord;
	if (hit.m_type != ON_X_EVENT::csx_point ||
	    root.DistanceTo(curve.PointAt(hit.m_a[0])) > SSI_INTERSECTION_TOLERANCE ||
	    root.DistanceTo(wall.PointAt(hit.m_b[0], hit.m_b[1])) > SSI_INTERSECTION_TOLERANCE)
	{
	    bu_log("Incorrect circle crossing near the cylinder seam\n");
	    return 1;
	}
    }
    return 0;
}


static int
check_closed_curve_surface_overlap()
{
    const ON_Cylinder cylinder(
	ON_Circle(ON_3dPoint(0.0, 0.0, -SSI_CYLINDER_HEIGHT * 0.5),
		  SSI_CYLINDER_RADIUS),
	SSI_CYLINDER_HEIGHT);
    const ON_Circle circle(ON_3dPoint::Origin, SSI_CYLINDER_RADIUS);
    ON_NurbsSurface cylinder_surface;
    ON_NurbsCurve circle_curve;
    if (cylinder.GetNurbForm(cylinder_surface) == 0 ||
	circle.GetNurbForm(circle_curve) == 0) {
	return 1;
    }

    // Cross each end of the parameter interval before checking true overlap.
    const double offset = SSI_OVERLAP_TOLERANCE + SSI_INTERSECTION_TOLERANCE;
    if (check_offset_circle(cylinder_surface, offset) ||
	check_offset_circle(cylinder_surface, -offset))
	return 1;

    ON_SimpleArray<ON_X_EVENT> events;
    ON_Intersect(&circle_curve, &cylinder_surface, events,
	SSI_INTERSECTION_TOLERANCE, SSI_OVERLAP_TOLERANCE);

    for (int event_index = 0; event_index < events.Count(); ++event_index) {
	if (events[event_index].m_type == ON_X_EVENT::csx_overlap) {
	    return 0;
	}
    }

    bu_log("closed curve-on-surface SSI did not return an overlap event\n");
    return 1;
}


static int
check_periodic_cylinder_budget()
{
    const ON_Cylinder first_cylinder(
	ON_Circle(ON_3dPoint(0.0, 0.0, -SSI_CYLINDER_HEIGHT * 0.5),
		  SSI_CYLINDER_RADIUS),
	SSI_CYLINDER_HEIGHT);
    const ON_Cylinder second_cylinder(
	ON_Circle(ON_3dPoint(0.0, 0.0,
		SSI_CYLINDER_OVERLAP_OFFSET - SSI_CYLINDER_HEIGHT * 0.5),
		  SSI_CYLINDER_RADIUS),
	SSI_CYLINDER_HEIGHT);
    ON_NurbsSurface first_surface;
    ON_NurbsSurface second_surface;
    if (first_cylinder.GetNurbForm(first_surface) == 0 ||
	second_cylinder.GetNurbForm(second_surface) == 0) {
	return 1;
    }

    ON_ClassArray<ON_SSX_EVENT> events;
    const int result = ON_Intersect(&first_surface, &second_surface, events,
	SSI_INTERSECTION_TOLERANCE, SSI_OVERLAP_TOLERANCE,
	SSI_FITTING_TOLERANCE);
    if (result != BREP_SSI_BUDGET_EXCEEDED) {
	bu_log("periodic-cylinder SSI returned %d instead of a budget result\n",
	       result);
	return 1;
    }
    if (events.Count() != 0) {
	bu_log("periodic-cylinder SSI retained partial events after exhaustion\n");
	return 1;
    }

    return 0;
}


static bool
make_single_gap_surface(ON_NurbsSurface &surface,
			int patch_count,
			int elevated_u_index,
			int elevated_v_index)
{
    ON_NurbsSurface candidate(3, 0, 2, 2,
	patch_count + 1, patch_count + 1);
    for (int knot_index = 0; knot_index <= patch_count; ++knot_index) {
	if (!candidate.SetKnot(0, knot_index, (double)knot_index) ||
	    !candidate.SetKnot(1, knot_index, (double)knot_index)) {
	    return false;
	}
    }

    for (int u_index = 0; u_index <= patch_count; ++u_index) {
	const double u_coordinate = (double)u_index;
	for (int v_index = 0; v_index <= patch_count; ++v_index) {
	    const double v_coordinate = (double)v_index;
	    const double elevation =
		(u_index == elevated_u_index &&
		 v_index == elevated_v_index) ? SSI_GAP_HEIGHT : 0.0;
	    if (!candidate.SetCV(u_index, v_index,
		ON_3dPoint(u_coordinate, v_coordinate, elevation))) {
		return false;
	    }
	}
    }

    if (!candidate.IsValid()) {
	return false;
    }

    surface = candidate;
    return true;
}


static bool
make_center_gap_surface(ON_NurbsSurface &surface)
{
    return make_single_gap_surface(surface, SSI_PATCH_COUNT,
	SSI_CENTER_CONTROL_INDEX, SSI_CENTER_CONTROL_INDEX);
}


static double
signed_parameter_area(const ON_Curve &curve)
{
    const ON_Interval domain = curve.Domain();
    ON_3dPoint previous = curve.PointAt(domain.Min());
    double doubled_area = 0.0;
    for (int sample_index = 1; sample_index <= SSI_LOOP_SAMPLE_COUNT; ++sample_index) {
	const ON_3dPoint current = curve.PointAt(domain.ParameterAt(
	    (double)sample_index / SSI_LOOP_SAMPLE_COUNT));
	doubled_area += previous.x * current.y - current.x * previous.y;
	previous = current;
    }
    return doubled_area * 0.5;
}


static int
check_nested_overlap_events()
{
    ON_PlaneSurface plane_surface(ON_Plane(ON_3dPoint::Origin,
	ON_3dVector::ZAxis));
    if (!plane_surface.SetExtents(0, ON_Interval(0.0, SSI_PATCH_DOMAIN_LENGTH)) ||
	!plane_surface.SetExtents(1, ON_Interval(0.0, SSI_PATCH_DOMAIN_LENGTH))) {
	return 1;
    }

    ON_NurbsSurface center_gap_surface;
    if (!make_center_gap_surface(center_gap_surface)) {
	return 1;
    }

    ON_ClassArray<ON_SSX_EVENT> events;
    ON_Intersect(&plane_surface, &center_gap_surface, events,
	SSI_INTERSECTION_TOLERANCE, SSI_OVERLAP_TOLERANCE,
	SSI_FITTING_TOLERANCE);

    int failures = 0;
    int positive_loop_count = 0;
    int negative_loop_count = 0;
    for (int event_index = 0; event_index < events.Count(); ++event_index) {
	const ON_SSX_EVENT &event = events[event_index];
	if (event.m_type != ON_SSX_EVENT::ssx_overlap) {
	    continue;
	}
	if (!valid_ssi_curve("nested-overlap 3D", event.m_curve3d) ||
	    !valid_ssi_curve("nested-overlap surface A", event.m_curveA) ||
	    !valid_ssi_curve("nested-overlap surface B", event.m_curveB) ||
	    !coherent_ssi_event(event, &plane_surface, &center_gap_surface)) {
	    failures++;
	    continue;
	}

	const double area = signed_parameter_area(*event.m_curveA);
	if (area > 0.0) {
	    positive_loop_count++;
	} else if (area < 0.0) {
	    negative_loop_count++;
	}
    }

    if (positive_loop_count == 0 || negative_loop_count == 0) {
	bu_log("nested surface overlap did not return both loop orientations\n");
	failures++;
    }

    return failures;
}


static int
check_offset_gap_overlap_events()
{
    ON_PlaneSurface plane_surface(ON_Plane(ON_3dPoint::Origin,
	ON_3dVector::ZAxis));
    if (!plane_surface.SetExtents(0,
	ON_Interval(0.0, SSI_OFFSET_GAP_PATCH_DOMAIN_LENGTH)) ||
	!plane_surface.SetExtents(1,
	ON_Interval(0.0, SSI_OFFSET_GAP_PATCH_DOMAIN_LENGTH))) {
	return 1;
    }

    ON_NurbsSurface offset_gap_surface;
    if (!make_single_gap_surface(offset_gap_surface, SSI_OFFSET_GAP_PATCH_COUNT,
	SSI_OFFSET_GAP_CONTROL_U_INDEX, SSI_OFFSET_GAP_CONTROL_V_INDEX)) {
	return 1;
    }

    ON_ClassArray<ON_SSX_EVENT> events;
    ON_Intersect(&plane_surface, &offset_gap_surface, events,
	SSI_INTERSECTION_TOLERANCE, SSI_OVERLAP_TOLERANCE,
	SSI_FITTING_TOLERANCE);

    int failures = 0;
    int positive_loop_count = 0;
    int negative_loop_count = 0;
    double signed_overlap_area = 0.0;
    for (int event_index = 0; event_index < events.Count(); ++event_index) {
	if (events[event_index].m_type == ON_SSX_EVENT::ssx_overlap) {
	    const ON_SSX_EVENT &event = events[event_index];
	    if (!valid_ssi_curve("offset-overlap 3D", event.m_curve3d) ||
		!valid_ssi_curve("offset-overlap surface A", event.m_curveA) ||
		!valid_ssi_curve("offset-overlap surface B", event.m_curveB) ||
		!coherent_ssi_event(event, &plane_surface, &offset_gap_surface)) {
		failures++;
		continue;
	    }
	    const double area =
		signed_parameter_area(*event.m_curveA);
	    signed_overlap_area += area;
	    if (area > 0.0) {
		positive_loop_count++;
	    } else if (area < 0.0) {
		negative_loop_count++;
	    }
	}
    }

    if (positive_loop_count != 1 || negative_loop_count != 1) {
	bu_log("offset surface overlap returned incorrect loop topology\n");
	failures++;
    }
    if (fabs(signed_overlap_area - SSI_OFFSET_GAP_NORMALIZED_AREA) >
	SSI_OFFSET_GAP_AREA_TOLERANCE) {
	bu_log("offset surface overlap area is %g instead of %g\n",
	       signed_overlap_area, SSI_OFFSET_GAP_NORMALIZED_AREA);
	failures++;
    }

    return failures;
}


static int
check_newton_steps()
{
    using brep_newton::Matrix;
    // A one-ulp pivot can be significant in a compressed chart.
    const double gap = std::nextafter(1.0, 2.0) - 1.0;
    using brep_newton::Projection;
    using brep_newton::curve_projection;
    if (curve_projection({1, 2, 0}, {1, 2 + 2 * gap, 2}) != Projection::YZ ||
	curve_projection({1, 2 + 2 * gap, 2}, {1, 2, 0}) != Projection::YZ ||
	curve_projection({1e200, 0, 0}, {0, gap, 1}) != Projection::XZ ||
	curve_projection({1, 0, 0}, {0, 1, 2}) != Projection::XY) {
	bu_log("Incorrect projection for a curve intersection\n");
	return 1;
    }
    Matrix<2, 2> chart = {{{1.0, 1.0}, {1.0, 1.0 + gap}}};
    const Matrix<2, 1> offset = {{{0.0}, {gap}}};
    Matrix<2, 1> uv;
    if (!brep_newton::step(chart, offset, uv) ||
	!ON_NearZero(uv[0][0] + 1.0) || !ON_NearZero(uv[1][0] - 1.0)) {
	bu_log("Lost a resolvable Newton step in a compressed chart\n");
	return 1;
    }
    // The rounded reciprocal of 49 leaves a nonzero second pivot
    // when eliminating these identical rows.
    chart = {{{49, 1}, {49, 1}}};
    if (brep_newton::step(chart, offset, uv)) {
	bu_log("Accepted a singular curve intersection step\n");
	return 1;
    }

    // The first two pivots permute both rows and columns.
    const Matrix<3, 3> jacobian = {{{1, 2, 4}, {1, 0, 9}, {6, 2, 1}}};
    const Matrix<3, 1> residual = {{{12}, {29}, {13}}};
    Matrix<3, 1> tuv;
    if (!brep_newton::step(jacobian, residual, tuv) || !ON_NearZero(tuv[0][0] - 2.0) ||
	!ON_NearZero(tuv[1][0] + 1.0) || !ON_NearZero(tuv[2][0] - 3.0)) {
	bu_log("Incorrect ordering of the curve-surface correction\n");
	return 1;
    }

    // The minimum-length solution must split motion equally between
    // two identical tangent directions.
    Matrix<3, 4> pair = {{{0, 0, 2, 0}, {3, 0, 0, 0}, {0, 1, 0, 1}}};
    const Matrix<3, 1> separation = {{{4}, {9}, {8}}};
    Matrix<4, 1> correction;
    using brep_newton::SurfaceStep;
    if (brep_newton::surface_step(pair, separation, correction, true) != SurfaceStep::Gram ||
	!ON_NearZero(correction[0][0] - 3.0) || !ON_NearZero(correction[1][0] - 4.0) ||
	!ON_NearZero(correction[2][0] - 2.0) || !ON_NearZero(correction[3][0] - 4.0)) {
	bu_log("Incorrect surface-surface correction\n");
	return 1;
    }
    // A repeated row whose squared length (197) has the same issue.
    pair = {{{14, 1, 0, 0}, {0, 0, 1, 0}, {14, 1, 0, 0}}};
    if (brep_newton::surface_step(pair, separation, correction, true) != SurfaceStep::Failed) {
	bu_log("Accepted a rank-deficient surface intersection step\n");
	return 1;
    }
    // These planes differ by a slope whose square rounds away in
    // the Gram matrix. The minimum-norm correction has both v's -1.
    const double slope = std::sqrt(std::numeric_limits<double>::epsilon());
    for (double h : {slope, -slope}) {
	pair = {{{1, 0, -1, 0}, {0, 1, 0, -1}, {0, 1, 0, -1 - h}}};
	const Matrix<3, 1> gap_vector = {{{0}, {0}, {h}}};
	if (brep_newton::surface_step(pair, gap_vector, correction, true) != SurfaceStep::QR ||
	    !ON_NearZero(correction[0][0]) || !ON_NearZero(correction[2][0]) ||
	    !ON_NearZero(correction[1][0] + 1.0, 4.0 * slope) ||
	    !ON_NearZero(correction[3][0] + 1.0, 4.0 * slope)) {
	    bu_log("Lost a shallow plane crossing with slope %.17g\n", h);
	    return 1;
	}
    }
    return 0;
}


int
main(int, char *argv[])
{
    bu_setprogname(argv[0]);
    // The gap is resolvable but smaller than the SSI sample spacing.
    const double end_offset = 0.005;
    const ON_3dPoint rim_offset(0.000148, 0.002028, -0.000643);
    const double refinement_scale = 16.0;
    return check_newton_steps() + check_sample_order() + check_sampled_section() +
	check_bicubic_plane_sections() +
	check_section_knot(false) + check_section_knot(true) +
	check_short_open_section() + check_section_chord_parameters() +
	check_curved_common_rim() +
	check_affine_planar_events() + check_short_plane_section() +
	check_shallow_plane_section() +
	check_closed_ruled_rim() + check_bilinear_rim() +
	check_planar_ruled_events() +
	check_planar_parallel_ruled_events() +
	check_shared_ruling() + check_ruled_patch_overlap() +
	check_closed_rail_overlap() + check_straight_rail_overlap() +
	check_revolution_patch_overlap() + check_section_clearance() +
	check_thin_plane_extension() + check_open_rail_extension() + check_tangent_rail_ends() +
	check_open_ruled_sections() +
	check_transverse_ruled_section() +
	check_reflected_strips() +
	check_crossing_conic_strips() +
	check_mirrored_ruled_sections() +
	check_taper_turn() + check_crossed_tapers() +
	check_planar_oblique_tapered_ruled_events() +
	check_cylinder_sections() +
	check_planar_revolution_events() + check_large_latitude() +
	check_planar_elliptical_revolution_events() +
	check_short_elliptical_revolution(ON_Interval(0.4 * ON_PI, 0.45 * ON_PI), false) +
	check_short_elliptical_revolution(ON_Interval(0.25 * ON_PI, ON_PI), true) +
	check_trimmed_ellipsoid_sections() + check_ellipsoid_seam_sections() +
	check_polar_sections() + check_tangent_meridians() +
	check_nested_tori() + check_torus_sections() + check_finite_cylinder_torus() +
	check_shallow_cylinder_torus() + check_clipped_torus_sections() +
	check_torus_latitudes(false) + check_torus_latitudes(true) +
	check_torus_chord(0.0) + check_torus_chord(5.0) + check_clipped_chord() +
	check_crossed_tori() + check_coaxial_tori(false) + check_coaxial_tori(true) +
	check_offset_torus() + check_outer_torus_turn() +
	check_entering_taper() + check_taper_torus(false) + check_taper_torus(true) +
	check_wall_meridians() + check_central_section() +
	check_common_ruling() + check_offset_ruling() + check_projected_extrusions() +
	check_trimmed_rulings() +
	check_shallow_chords() + check_sphere_clearance() +
	check_sphere_strip() + check_polar_rulings() + check_centered_sphere_torus() +
	// The first strip covers the upper tube.  Moving close to the
	// outer radius puts both branches in the same narrow UV band.
	check_narrow_planar_section(381.0, ON_Interval(40.0, 96.0), 1) +
	check_narrow_planar_section(430.45, ON_Interval(-80.0, 80.0), 2) +
	check_coaxial_patch(CylinderPatch::Quarter, true) +
	check_coaxial_patch(CylinderPatch::Quarter, false) +
	check_coaxial_patch(CylinderPatch::AcrossSeam, true) +
	check_coaxial_patch(CylinderPatch::AcrossSeam, false) +
	check_coaxial_patch(CylinderPatch::Narrow, true) +
	check_coaxial_patch(CylinderPatch::Narrow, false) +
	check_coaxial_conics() +
	check_coaxial_elliptical_revolution_events(false) +
	check_coaxial_elliptical_revolution_events(true) +
	check_sphere_cylinder_events() + check_sphere_rim_sections() +
	check_cylinder_joint() + check_cylinder_seam_branches() +
	check_cylinder_seam_to_end() +
	check_grazing_cylinder_rim() +
	check_open_strip_plane_contacts() + check_warped_plane_contacts() +
	check_shallow_section_chords() +
	check_short_section_parameters() + check_narrow_strip_sections() +
	check_truncated_cylinder_section(end_offset) +
	check_truncated_cylinder_section(-end_offset) +
	check_truncated_cylinder_section(0.0) +
	check_opposing_sections() +
	// The second offset leaves a subdivision sample just past the rim.
	check_tapered_rim_crossings(ON_3dVector(-0.000105, -0.0008, 0.0002)) +
	check_tapered_rim_crossings(ON_3dVector(-0.00012, -0.001, 0.0002)) +
	// A tolerance overlap on the upper rim contains an isolated
	// crossing. The overlap itself would add a third section.
	check_tapered_rim_crossings(ON_3dVector(-0.00016, -0.0005, 0.0005)) +
	// The nearest crossing of the extended walls lies past the rim.
	check_tapered_rim_crossings(ON_3dVector(-0.00012, -0.0005, 0.0005)) +
	// At model scale a root across the seam can suggest a false
	// overlap. At the Boolean refinement scale the arc can retrace.
	check_shallow_rim_exits(1.0, rim_offset) +
	check_shallow_rim_exits(refinement_scale, rim_offset) +
	// Two samples extend past a crossing at opposite ends of the arcs.
	check_shallow_rim_exits(refinement_scale, ON_3dPoint(0.00015, 0.002, -0.00060)) +
	check_shallow_rim_exits(refinement_scale, ON_3dPoint(0.00015, 0.002, -0.00061)) +
	check_disjoint_cylinder_sections(200.0, 0.2, true) +
	check_disjoint_cylinder_sections(24.0, 0.005, false) +
	check_parallel_cylinder_sections(5.0, 5.0, 9.98, false) +
	check_parallel_cylinder_sections(5.0, 5.0, 9.98, true) +
	// Unequal radii, just inside external and internal tangency.
	check_parallel_cylinder_sections(5.0, 10.0, 14.9999, false) +
	check_parallel_cylinder_sections(5.0, 10.0, 5.0001, false) +
	check_local_extrusion_sections() +
	check_sheared_cylinder_sections() +
	check_coincident_cylinder_events() +
	check_grazing_cylinder_hits() +
	check_closed_curve_surface_overlap() + check_periodic_cylinder_budget() +
	check_nested_overlap_events() + check_offset_gap_overlap_events();
}
