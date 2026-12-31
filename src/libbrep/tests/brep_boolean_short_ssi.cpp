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
#include <initializer_list>
#include <memory>

#include "bu/app.h"
#include "bu/log.h"

#include "brep.h"
#include "../boolean_section.h"


static bool
check_segment_endpoints()
{
    // Second segment of the stepped bore. Reassociating the affine
    // interpolation at 1 moves the upper bound past the native end.
    const ON_Interval parent(0.125, 0.72500000000000009);
    const ON_Interval native(-0.83333333333333337, -0.23333333333333334);
    const double cut = parent.Mid();
    const double mapped = parent.TransformParameterTo(native, cut);
    if (boolean_segment_interval(parent, native, parent) != native ||
	boolean_segment_interval(parent, native, ON_Interval(parent.Min(), cut)) !=
	    ON_Interval(native.Min(), mapped) ||
	boolean_segment_interval(parent, native, ON_Interval(cut, parent.Max())) !=
	    ON_Interval(mapped, native.Max()))
	return false;

    // A reversed trim retains its direction. Nearby interior parameters
    // and extrapolated spans must still use the ordinary affine map.
    const ON_Interval reverse(native.Max(), native.Min());
    const ON_Interval near_end(std::nextafter(1.0, 0.0), std::nextafter(1.0, 2.0));
    return boolean_subdomain(native, ON_Interval(1.0, 0.0)) == reverse &&
	boolean_subdomain(reverse, ON_Interval(1.0, 0.0)) == native &&
	boolean_subdomain(native, near_end) == native.ParameterAt(near_end);
}


static ON_NurbsSurface
make_plane(double domain_max)
{
    const double width = 10000.0;
    ON_NurbsSurface plane(3, false, 2, 2, 2, 2);
    for (int u : {0, 1}) {
	for (int v : {0, 1})
	    plane.SetCV(u, v, ON_3dPoint(u * width, v * width, 0.0));
	plane.SetKnot(u, 0, 0.0);
	plane.SetKnot(u, 1, domain_max);
    }
    return plane;
}


static bool
check_triplet(const ON_Interval &domain, bool reverse, bool at_end)
{
    const double chart_scale = 100.0;
    const auto first_plane = make_plane(1.0), second_plane = make_plane(chart_scale);
    const ON_2dPoint start(0.0, 0.25), end(0.001, 0.26);
    ON_LineCurve first(start, end);
    ON_LineCurve second(start * chart_scale, end * chart_scale);
    ON_LineCurve model(first_plane.PointAt(start.x, start.y), first_plane.PointAt(end.x, end.y));
    if (!first.SetDomain(domain.Min(), domain.Max()) ||
	!second.SetDomain(domain.Min(), domain.Max()) ||
	!model.SetDomain(domain.Min(), domain.Max()) ||
	!first.SetUserString(L"boundary", L"retained source trim"))
	return false;
    if (reverse && (!first.Reverse() || !second.Reverse() || !model.Reverse()))
	return false;

    // This observed SSI interval is too short for LineCurve in the first
    // chart; the other chart and the physical model still resolve it.
    const ON_Interval normalized(2.6453115306252001e-11, 1.6404385856976584e-8);
    const ON_Interval native_domain = first.Domain();
    if (native_domain != second.Domain() || native_domain != model.Domain())
	return false;
    const ON_Interval part = at_end ?
	native_domain.ParameterAt(ON_Interval(1.0 - normalized.Max(), 1.0 - normalized.Min())) :
	native_domain.ParameterAt(normalized);
    std::unique_ptr<ON_Curve> first_uv(boolean_resolved_interval(&first, part, true));
    std::unique_ptr<ON_Curve> second_uv(boolean_resolved_interval(&second, part, true));
    std::unique_ptr<ON_Curve> model_part(boolean_resolved_interval(&model, part, true));
    if (!first_uv || !second_uv || !model_part ||
	!first_uv->IsValid() || !second_uv->IsValid() || !model_part->IsValid() ||
	first_uv->Domain() != part || second_uv->Domain() != part || model_part->Domain() != part ||
	model_part->PointAtStart().DistanceTo(model_part->PointAtEnd()) <= ON_ZERO_TOLERANCE)
	return false;
    ON_wString tag;
    if (!first_uv->GetUserString(L"boundary", tag) || tag != L"retained source trim")
	return false;

    // Allow accumulated affine evaluation roundoff while resolving a
    // displacement far below LineCurve's UV length floor.
    const double roundoff_factor = 64.0;
    const double roundoff = roundoff_factor * ON_EPSILON * first_plane.BoundingBox().Diagonal().Length();
    const int samples = 16;
    for (int i = 0; i <= samples; ++i) {
	const double parameter = part.ParameterAt(double(i) / samples);
	const auto uv1 = first_uv->PointAt(parameter), uv2 = second_uv->PointAt(parameter);
	const auto expected = model.PointAt(parameter);
	if (model_part->PointAt(parameter).DistanceTo(expected) > roundoff ||
	    first_plane.PointAt(uv1.x, uv1.y).DistanceTo(expected) > roundoff ||
	    second_plane.PointAt(uv2.x, uv2.y).DistanceTo(expected) > roundoff)
	    return false;
    }
    return true;
}


// A real crossing just inside an end knot can leave a piece too
// small for Split. Check both directions and the original bend.
static bool
check_recovered_split(const ON_Curve &rim, double t)
{
    const auto domain = rim.Domain();
    const ON_3dPoint hit = rim.PointAt(t);
    ON_Curve *first = nullptr;
    ON_Curve *last = rim.DuplicateCurve();
    const double tolerance = ON_ZERO_TOLERANCE;
    if (!last)
	return false;
    // A nearby knot cannot replace a different intersection. Leave
    // the original piece in place if the cut cannot be verified.
    if (boolean_recover_trim_split(rim, domain, t, rim.PointAt(domain.Mid()), tolerance, first, last) ||
	first || !last || last->Domain() != domain) {
	delete first;
	delete last;
	return false;
    }
    const bool accepted = boolean_recover_trim_split(rim, domain, t, hit, tolerance, first, last);
    std::unique_ptr<ON_Curve> a(first), b(last);
    if (!accepted || !a || !b || a->Domain() != ON_Interval(domain.Min(), t) ||
	b->Domain() != ON_Interval(t, domain.Max()))
	return false;
    for (const auto *part : {first, last}) {
	if (!part->IsValid() || part->Dimension() != rim.Dimension())
	    return false;
	const auto range = part->Domain();
	for (double sample : {range.Min(), range.Mid(), range.Max()}) {
	    if (part->PointAt(sample).DistanceTo(rim.PointAt(sample)) > tolerance)
		return false;
	}
    }
    return true;
}


static bool
check_spline_return(bool reverse)
{
    // Nonuniform rational weights make linear interpolation incorrect.
    ON_NurbsCurve rim(2, true, 3, 3);
    for (int i = 0; i < 2; ++i) {
	rim.SetKnot(i, 0.0);
	rim.SetKnot(i + 2, 1.0);
    }
    rim.SetCV(0, ON_4dPoint(0.0, 0.0, 0.0, 1.0));
    rim.SetCV(1, ON_4dPoint(0.5, 0.5, 0.0, 0.5));
    rim.SetCV(2, ON_4dPoint(1.0, 0.0, 0.0, 1.0));
    if ((reverse && !rim.Reverse()) || !rim.IsValid())
	return false;
    const double tail = ON_SQRT_EPSILON / 2.0;
    return check_recovered_split(rim, reverse ? -tail : tail);
}


static bool
check_polyline_return(bool reverse)
{
    // The native interval is shorter than Split's knot snap distance.
    // Keep a bend in the complement so a chord cannot stand in for it.
    const double tail = ON_SQRT_EPSILON / 4.0;
    const double width = 32.0 * ON_SQRT_EPSILON;
    ON_3dPointArray points;
    points.Append(ON_3dPoint(0.0, 0.0, 0.0));
    points.Append(ON_3dPoint(width, 0.0, 0.0));
    points.Append(ON_3dPoint(width, width, 0.0));
    ON_PolylineCurve path(points);
    if (!path.ChangeDimension(2) || !path.SetDomain(1.0 - 2.0 * width, 1.0) ||
	(reverse && !path.Reverse()) || !path.IsValid())
	return false;
    const ON_Interval domain = path.Domain();
    // A round trip through the linked curve may stop one representable
    // parameter short of the joint. A different hit must stay distinct.
    const int end = reverse ? 0 : 1;
    ON_Interval adjacent = domain;
    adjacent[end] = std::nextafter(domain[end], domain[1 - end]);
    ON_3dPoint hits[] = {path.PointAtStart(), path.PointAtEnd()};
    if (boolean_linked_polyline_span(path, adjacent, hits, ON_ZERO_TOLERANCE) != domain)
	return false;
    hits[end].x += tail;
    if (boolean_linked_polyline_span(path, adjacent, hits, ON_ZERO_TOLERANCE) != adjacent)
	return false;

    // The same parameter spacing on a faster curve is a real cut.
    ON_PolylineCurve fast(path);
    if (!fast.Scale(1.0 / width))
	return false;
    hits[end] = fast.PointAt(domain[end]);
    if (boolean_linked_polyline_span(fast, adjacent, hits, ON_ZERO_TOLERANCE) != adjacent)
	return false;

    const double split = reverse ? domain.Max() - tail : domain.Min() + tail;
    for (const auto &span : {ON_Interval(domain.Min(), split), ON_Interval(split, domain.Max())}) {
	try {
	    std::unique_ptr<ON_Curve> part(boolean_linked_polyline_interval(path, span));
	    if (!part || !part->IsValid() || part->Domain() != span || part->Dimension() != 2)
		return false;
	    for (double t : {span.Min(), span.Mid(), span.Max(), path.m_t[1]}) {
		if (span.Includes(t) && part->PointAt(t).DistanceTo(path.PointAt(t)) > ON_EPSILON)
		    return false;
	    }
	} catch (const InvalidInterval &error) {
	    bu_log("%s", error.what());
	    return false;
	}
    }
    return check_recovered_split(path, split);
}


static bool
check_polyline_endpoint(const ON_Interval &domain, bool start, bool near_sample)
{
    ON_3dPointArray points;
    points.Append(ON_3dPoint(0.25, 0.75, 0.0));
    points.Append(ON_3dPoint(0.5, 0.75, 0.0));
    points.Append(ON_3dPoint(0.6, 0.75, 0.0));
    ON_PolylineCurve polyline(points);
    if (!polyline.ChangeDimension(2) || !polyline.SetDomain(domain.Min(), domain.Max()) ||
	(start && !polyline.Reverse()) || !polyline.IsValid() ||
	!polyline.SetUserString(L"boundary", L"retained endpoint"))
	return false;
    // Resolve a span below PolylineCurve's UV coincidence floor without
    // dropping its native parameter or either endpoint.
    const double offset = near_sample ? 0.25 * ON_ZERO_TOLERANCE : 0.01;
    const ON_3dPoint target(0.5 + offset, 0.75, 0.0);
    ON_PolylineCurve expected(polyline);
    const bool expect_valid = !near_sample;
    if (!(start ? expected.SetStartPoint(target) : expected.SetEndPoint(target)) ||
	expected.IsValid() != expect_valid)
	return false;
    ON_Curve *result = polyline.DuplicateCurve();
    const bool edited = boolean_set_trim_endpoint(result, target, start);
    // Reject an invalid target before changing the retained curve.
    const bool rejected = !boolean_set_trim_endpoint(result, ON_3dPoint::UnsetPoint, start);
    std::unique_ptr<ON_Curve> owned(result);
    ON_wString tag;
    if (!edited || !rejected || !result || !result->IsValid() || result->Dimension() != 2 ||
	result->Domain() != expected.Domain() ||
	!result->GetUserString(L"boundary", tag) || tag != L"retained endpoint")
	return false;
    for (int i = 0; i < expected.m_t.Count(); ++i) {
	const double t = expected.m_t[i];
	if (result->PointAt(t).DistanceTo(expected.m_pline[i]) > ON_EPSILON)
	    return false;
	if (i > 0) {
	    const double midpoint = ON_Interval(expected.m_t[i - 1], t).Mid();
	    if (result->PointAt(midpoint).DistanceTo(expected.PointAt(midpoint)) > ON_EPSILON)
		return false;
	}
    }
    return true;
}


// Both endpoints of the quadratic stay above the line when its
// middle control moves through it. The interior can still cross.
static bool
check_section_corner()
{
    const double gap = 0.25 * INTERSECTION_TOL;
    const ON_3dPoint tip(0.0, gap, 0.0);
    ON_LineCurve rim(ON_3dPoint(-2.0, 0.0, 0.0), ON_3dPoint(2.0, 0.0, 0.0));
    ON_LineCurve incoming(ON_3dPoint(-1.0, 1.0, 0.0), tip);
    ON_NurbsCurve outgoing(2, true, 3, 3);
    const auto separated = [&]() {
	return boolean_corner_off_line(rim, incoming, outgoing, INTERSECTION_TOL);
    };
    return outgoing.MakeClampedUniformKnotVector(1.0) &&
	outgoing.SetCV(0, tip) && outgoing.SetCV(1, ON_3dPoint(0.5, gap, 0.0)) &&
	outgoing.SetCV(2, ON_3dPoint(1.0, 1.0, 0.0)) &&
	outgoing.SetWeight(1, 0.5) && separated() && rim.Reverse() && separated() &&
	outgoing.SetCV(1, ON_3dPoint(0.5, -2.0, 0.0)) && !separated() &&
	outgoing.SetCV(1, ON_3dPoint(0.5, gap, 0.0)) &&
	incoming.SetEndPoint(ON_3dPoint::Origin) && !separated();
}


int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 1)
	return 1;
    if (!check_segment_endpoints()) {
	bu_log("Incorrect native interval for a linked section\n");
	return 1;
    }
    if (!check_section_corner()) {
	bu_log("Incorrect separation of a section corner from a straight trim\n");
	return 1;
    }
    for (const auto domain : {ON_Interval(0.0, 1.0), ON_Interval(-3.0, 8.0)}) {
	for (bool reverse : {false, true}) {
	    for (bool at_end : {false, true}) {
		if (!check_triplet(domain, reverse, at_end)) {
		    bu_log("Short synchronized SSI interval lost: domain %.1f, %.1f, reverse %d, end %d\n",
			domain.Min(), domain.Max(), reverse, at_end);
		    return 2;
		}
	    }
	}
    }
    const ON_LineCurve line(ON_2dPoint(0.0, 0.0), ON_2dPoint(1.0, 1.0));
    std::unique_ptr<ON_Curve> singleton(boolean_trim_exact_domain(line, ON_Interval(0.5, 0.5)));
    std::unique_ptr<ON_Curve> outside(boolean_trim_exact_domain(line, ON_Interval(-0.1, 0.5)));
    if (singleton || outside)
	return 3;
    for (const auto domain : {ON_Interval(0.0, 1.0), ON_Interval(-3.0, 8.0)}) {
	for (bool start : {false, true}) {
	    for (bool near_sample : {false, true}) {
		if (!check_polyline_endpoint(domain, start, near_sample)) {
		    bu_log("Trim endpoint or native span lost: domain %.1f, %.1f, start %d, near sample %d\n",
			domain.Min(), domain.Max(), start, near_sample);
		    return 4;
		}
	    }
	}
    }
    for (bool reverse : {false, true}) {
	if (!check_spline_return(reverse)) {
	    bu_log("Lost a rational trim at a boundary hit, reverse %d\n", reverse);
	    return 6;
	}
	if (!check_polyline_return(reverse)) {
	    bu_log("Linked polyline lost a part at a boundary hit, reverse %d\n", reverse);
	    return 5;
	}
    }
    bu_log("Short synchronized SSI interval and endpoint controls passed\n");
    return 0;
}
