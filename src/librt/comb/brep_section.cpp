/*                 B R E P _ S E C T I O N . C P P
 * BRL-CAD
 *
 * Copyright (c) 2013-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file brep_section.cpp
 *
 * Intersect parallel extrusions with a convex clip in a common
 * transverse plane. When every generator meets the same two clip
 * faces, union commutes with lifting the section between those faces.
 * Keeping one arrangement for both caps also gives a direct incidence
 * map for the ruled walls of the result.
 */

#include "common.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <memory>
#include <vector>

#include "raytrace.h"
#include "rt/geom.h"
#include "brep.h"
#include "brep/assembly.h"
#include "../librt_private.h"


namespace {
namespace brep_section {

using Vec = ON_2dVector;

static double
cross(const Vec &a, const Vec &b)
{
    return a.x*b.y - a.y*b.x;
}


// The affine image of the unit circle, or a finite straight segment.
// Keep all parameters in the original section until both caps are built.
struct Boundary {
    Vec origin, a, b;
    bool arc;
    std::vector<double> splits;

    Vec point(double t) const
    {
	return arc ? origin + cos(t)*a + sin(t)*b : origin + t*a;
    }

    Vec local(const Vec &v) const
    {
	return Vec(cross(v, b), cross(a, v)) / cross(a, b);
    }
};


struct Profile {
    std::vector<Boundary> edges;
    double low, high;

    // Greatest dot product over the entire profile in direction n.
    double support(const Vec &n) const
    {
	const Boundary &first = edges.front();
	if (first.arc)
	    return first.origin*n + std::hypot(first.a*n, first.b*n);
	double result = first.origin*n;
	for (const auto &e : edges)
	    result = std::max(result, e.origin*n);
	return result;
    }

    bool contains(const Vec &p) const
    {
	for (const auto &e : edges) {
	    if (e.arc)
		return e.local(p - e.origin).Length() < 1.0;
	    if (cross(e.a, p - e.origin) <= 0.0)
		return false;
	}
	return true;
    }
};


static bool
intersect(Boundary &u, Boundary &v, double eps)
{
    if (u.arc && v.arc) {
	// Separating axis through the centers. An unresolved pair of
	// conics needs the general intersection algorithm.
	const Vec n = v.origin - u.origin;
	return n*n > std::hypot(u.a*n, u.b*n) + std::hypot(v.a*n, v.b*n) + eps*n.Length();
    }
    if (u.arc)
	return intersect(v, u, eps);
    if (!v.arc) {
	const Vec offset = v.origin - u.origin;
	const double det = cross(u.a, v.a);
	if (fabs(det) <= eps*(u.a.Length() + v.a.Length()))
	    return fabs(cross(offset, u.a)) > fabs(det) + eps*u.a.Length();
	const double s = cross(offset, v.a) / det;
	const double t = cross(offset, u.a) / det;
	if (s >= 0.0 && s <= 1.0 && t >= 0.0 && t <= 1.0) {
	    u.splits.push_back(s);
	    v.splits.push_back(t);
	}
	return true;
    }

    // Solve on the unit disk about the perpendicular foot. Near a
    // tangency the usual quadratic formula loses the short interval.
    const Vec p = v.local(u.origin - v.origin);
    const Vec d = v.local(u.a);
    const double speed_sq = d*d;
    if (!(speed_sq > 0.0) || !std::isfinite(speed_sq))
	return false;
    const double foot = -(p*d)/speed_sq;
    const Vec closest = p + foot*d;
    const double height = 1.0 - closest*closest;
    if (!std::isfinite(height))
	return false;
    if (height >= 0.0) {
	const double delta = sqrt(height/speed_sq);
	for (const double t : {foot - delta, foot + delta}) {
	    if (t < 0.0 || t > 1.0)
		continue;
	    const Vec hit = p + t*d;
	    u.splits.push_back(t);
	    v.splits.push_back(atan2(hit.y, hit.x));
	}
    }
    return true;
}


struct Span {
    const Boundary *edge;
    double from, to;

    Vec start() const { return edge->point(from); }
    Vec end() const { return edge->point(to); }

    double twice_area() const
    {
	if (!edge->arc)
	    return cross(start(), end());
	return cross(edge->origin, end() - start()) + cross(edge->a, edge->b)*(to - from);
    }
};

using Loop = std::vector<Span>;


static bool
outline(std::vector<Loop> &loops, std::vector<Profile> &profiles, double eps)
{
    for (size_t i = 0; i < profiles.size(); ++i) {
	for (size_t j = 0; j < i; ++j) {
	    for (Boundary &a : profiles[i].edges)
		for (Boundary &b : profiles[j].edges)
		    if (!intersect(a, b, eps))
			return false;
	}
    }
    Loop visible;
    for (Profile &profile : profiles) {
	for (Boundary &edge : profile.edges) {
	    auto &cuts = edge.splits;
	    if (cuts.empty())
		return false;
	    std::sort(cuts.begin(), cuts.end());
	    if (edge.arc)
		cuts.push_back(cuts.front() + ON_2PI);
	    const double speed_bound = std::max(edge.a.Length(), edge.b.Length());
	    // All profiles are convex. After splitting at every crossing,
	    // a span is covered throughout or exposed throughout.
	    for (size_t i = 1; i < cuts.size(); ++i) {
		Span span{&edge, cuts[i-1], cuts[i]};
		if ((span.to - span.from)*speed_bound <= eps)
		    continue;
		const Vec mid = edge.point(0.5*(span.from + span.to));
		if (std::none_of(profiles.begin(), profiles.end(),
			[&](const Profile &p) { return &p != &profile && p.contains(mid); }))
		    visible.push_back(span);
	    }
	}
    }

    // Each retained interval must have precisely one successor. Do
    // not join merely close contours using the modelling tolerance.
    bool outer = false;
    while (!visible.empty()) {
	Loop loop;
	auto next = visible.begin();
	double area = 0;
	for (;;) {
	    loop.push_back(*next);
	    area += next->twice_area();
	    visible.erase(next);
	    const Vec end = loop.back().end();
	    const bool closed = (loop.front().start() - end).Length() <= eps;
	    next = visible.end();
	    for (auto it = visible.begin(); it != visible.end(); ++it) {
		if ((it->start() - end).Length() > eps)
		    continue;
		if (closed || next != visible.end())
		    return false;
		next = it;
	    }
	    if (closed)
		break;
	    if (next == visible.end())
		return false;
	}
	// One connected exterior with any number of holes.
	if (!std::isfinite(area) || fabs(area) <= eps*eps || (area > 0.0 && outer))
	    return false;
	loops.push_back(std::move(loop));
	if (area > 0.0) {
	    outer = true;
	    std::swap(loops.front(), loops.back());
	}
    }
    return outer;
}


// A line through a section point parallel to the common extrusion
// axis hits a plane at an affine height h(p) = offset + slope.p.
struct Cap {
    double offset;
    Vec slope;
    ON_3dPoint origin;
    ON_3dVector x, y;

    bool set(const ON_Plane &frame, const plane_t eqn)
    {
	const ON_3dVector n(eqn);
	const double denom = n * frame.zaxis;
	if (NEAR_ZERO(denom, ON_ZERO_TOLERANCE))
	    return false;
	offset = (eqn[W] - n*frame.origin)/denom;
	slope = Vec(n*frame.xaxis, n*frame.yaxis)/(-denom);
	origin = frame.origin + offset*frame.zaxis;
	x = frame.xaxis + slope.x*frame.zaxis;
	y = frame.yaxis + slope.y*frame.zaxis;
	return origin.IsValid() && x.IsValid() && y.IsValid();
    }

    ON_3dPoint lift(const Vec &p) const { return origin + p.x*x + p.y*y; }

    bool curve(ON_NurbsCurve &out, const Span &span) const
    {
	if (!span.edge->arc)
	    return ON_LineCurve(lift(span.start()), lift(span.end())).GetNurbForm(out) > 0;
	const ON_Arc arc(ON_Circle(ON_Plane::World_xy, 1.0), ON_Interval(span.from, span.to));
	if (arc.GetNurbForm(out) <= 0)
	    return false;
	for (int i = 0; i < out.CVCount(); ++i) {
	    ON_3dPoint p;
	    if (!out.GetCV(i, p))
		return false;
	    const Vec q = span.edge->origin + p.x*span.edge->a + p.y*span.edge->b;
	    if (!out.SetCV(i, ON_4dPoint(lift(q))*out.Weight(i)))
		return false;
	}
	return true;
    }
};


static bool
make_cap(ON_Brep &brep, const Cap &cap, const std::vector<Loop> &loops)
{
    const ON_Plane plane(cap.origin, cap.x, cap.y);
    if (!plane.IsValid())
	return false;
    auto *surface = new ON_PlaneSurface(plane);
    const int face = brep.NewFace(brep.AddSurface(surface)).m_face_index;
    bool outer = true;
    for (const auto &loop : loops) {
	std::vector<ON_NurbsCurve> curves(loop.size());
	ON_SimpleArray<ON_Curve *> boundary;
	ON_BoundingBox bounds;
	for (size_t i = 0; i < loop.size(); ++i) {
	    auto &curve = curves[i];
	    if (!cap.curve(curve, loop[i]) || !curve.IsValid())
		return false;
	    boundary.Append(&curve);
	    for (int j = 0; j < curve.CVCount(); ++j) {
		ON_3dPoint p;
		if (!curve.GetCV(j, p))
		    return false;
		const ON_3dVector v = p - cap.origin;
		bounds.Set(ON_3dPoint(v*plane.xaxis, v*plane.yaxis, 0), true);
	    }
	}
	if (outer) {
	    for (int i = 0; i < 2; ++i)
		if (!surface->SetExtents(i, ON_Interval(bounds.m_min[i], bounds.m_max[i]), true))
		    return false;
	}
	const auto type = outer ? ON_BrepLoop::outer : ON_BrepLoop::inner;
	if (!brep.NewPlanarFaceLoop(face, type, boundary, true))
	    return false;
	outer = false;
    }
    brep.SetTrimIsoFlags(brep.m_F[face]);
    return true;
}


// Both caps were generated with the same knots, weights and trim
// order. Reuse each edge and each generator by index. There is no
// post hoc stitching of independently intersected faces.
static bool
assemble(ON_Brep &brep, const Cap caps[2], const std::vector<Loop> &loops)
{
    if (!make_cap(brep, caps[0], loops))
	return false;
    const int count = brep.m_E.Count();
    if (!make_cap(brep, caps[1], loops) || brep.m_E.Count() != 2*count)
	return false;

    std::vector<int> generators(brep.m_V.Count(), -1);
    for (int i = 0; i < count; ++i) {
	const int bottom = brep.m_E[i].m_vi[0], top = brep.m_E[count+i].m_vi[0];
	ON_BrepVertex &a = brep.m_V[bottom], &b = brep.m_V[top];
	const int curve = brep.AddEdgeCurve(new ON_LineCurve(a.Point(), b.Point()));
	generators[bottom] = brep.NewEdge(a, b, curve, nullptr, 0.0).m_edge_index;
    }
    for (int i = 0; i < count; ++i) {
	const ON_BrepEdge &a = brep.m_E[i], &b = brep.m_E[count+i];
	std::unique_ptr<ON_NurbsSurface> wall(new ON_NurbsSurface());
	if (generators[a.m_vi[0]] < 0 || generators[a.m_vi[1]] < 0 ||
	    wall->CreateRuledSurface(a, b) != 1)
	    return false;
	int vi[] = {a.m_vi[0], a.m_vi[1], b.m_vi[1], b.m_vi[0]};
	int ei[] = {i, generators[vi[1]], count+i, generators[vi[0]]};
	bool reverse[] = {false, false, true, true};
	if (!brep.NewFace(wall.get(), vi, ei, reverse))
	    return false;
	wall.release();
    }
    brep.FlipFace(brep.m_F[0]);
    brep.SetTrimTypeFlags(false);
    brep.SetTolerancesBoxesAndFlags(true);
    return brep_set_edge_endpoint_tolerances(brep, ON_ZERO_TOLERANCE) &&
	brep.IsValid() && brep.IsSolid();
}


// Test the complete section against both end planes of each extrusion
// and all remaining halfspaces of the clip. Affinity makes the two
// lifted ends sufficient, including over the interiors of curved arcs.
static bool
clip(Cap caps[2], const ON_Plane &frame, const plane_t planes[6],
    const std::vector<Profile> &profiles, double tol)
{
    for (int i = 0; i < 6; ++i) {
	if (ON_3dVector(planes[i])*frame.zaxis >= 0 || !caps[0].set(frame, planes[i]))
	    continue;
	for (int j = 0; j < 6; ++j) {
	    if (ON_3dVector(planes[j])*frame.zaxis <= 0 || !caps[1].set(frame, planes[j]))
		continue;
	    const auto inside = [&](const Profile &p) {
		if (caps[0].offset - p.support(-caps[0].slope) <= p.low + tol ||
		    caps[1].offset + p.support(caps[1].slope) >= p.high - tol ||
		    caps[1].offset - caps[0].offset <= p.support(caps[0].slope - caps[1].slope) + tol)
		    return false;
		for (int k = 0; k < 6; ++k) {
		    if (k == i || k == j)
			continue;
		    const ON_3dVector n(planes[k]);
		    for (int end = 0; end < 2; ++end) {
			const Cap &cap = caps[end];
			if (n*cap.origin + p.support(Vec(n*cap.x, n*cap.y)) >= planes[k][W] - tol)
			    return false;
		    }
		}
		return true;
	    };
	    if (std::all_of(profiles.begin(), profiles.end(), inside))
		return true;
	}
    }
    return false;
}


static Vec
project(const ON_Plane &frame, const ON_3dVector &v)
{
    return Vec(v*frame.xaxis, v*frame.yaxis);
}


static bool
ellipse(Profile &p, const ON_Plane &frame, const rt_tgc_internal &tgc, double eps)
{
    const ON_3dVector offset = ON_3dPoint(tgc.v) - frame.origin;
    const ON_3dVector a(tgc.a), b(tgc.b), h(tgc.h);
    if (!offset.IsValid() || !a.IsValid() || !b.IsValid() || !h.IsValid() ||
	(a - ON_3dVector(tgc.c)).Length() > eps || (b - ON_3dVector(tgc.d)).Length() > eps ||
	fabs(a*frame.zaxis) > eps || fabs(b*frame.zaxis) > eps || project(frame, h).Length() > eps)
	return false;
    p.low = offset*frame.zaxis;
    p.high = p.low + h*frame.zaxis;
    if (p.high < p.low)
	std::swap(p.low, p.high);
    Vec x = project(frame, a), y = project(frame, b);
    if (cross(x, y) < 0.0)
	y = -y;
    if (!(cross(x, y) > eps*(x.Length() + y.Length())) || fabs(x*y) > eps*std::min(x.Length(), y.Length()))
	return false;
    p.edges.push_back({project(frame, offset), x, y, true, {}});
    return true;
}


static bool
prism(Profile &p, const ON_Plane &frame, const rt_arb_internal &arb, double eps)
{
    std::vector<Vec> base, top;
    p.low = DBL_MAX;
    p.high = -DBL_MAX;
    for (const auto &point : arb.pt) {
	if (!ON_3dPoint(point).IsValid())
	    return false;
	const double z = (ON_3dPoint(point) - frame.origin)*frame.zaxis;
	p.low = std::min(p.low, z);
	p.high = std::max(p.high, z);
    }
    for (const auto &point : arb.pt) {
	const ON_3dVector v = ON_3dPoint(point) - frame.origin;
	if (fabs(v*frame.zaxis - p.low) <= eps)
	    base.push_back(project(frame, v));
	else if (fabs(v*frame.zaxis - p.high) <= eps)
	    top.push_back(project(frame, v));
	else
	    return false;
    }
    if (base.size() != 4 || top.size() != base.size())
	return false;
    Vec center(0, 0);
    for (const auto &q : base) {
	if (std::none_of(top.begin(), top.end(), [&](const Vec &r) { return (q-r).Length() <= eps; }))
	    return false;
	center += q;
    }
    center /= static_cast<double>(base.size());
    std::sort(base.begin(), base.end(), [&](const Vec &a, const Vec &b) {
	return atan2(a.y-center.y, a.x-center.x) < atan2(b.y-center.y, b.x-center.x);
    });
    for (size_t i = 0; i < base.size(); ++i) {
	const Vec d = base[(i+1)%base.size()] - base[i];
	if (cross(d, base[(i+2)%base.size()] - base[i]) <= d.Length()*eps)
	    return false;
	p.edges.push_back({base[i], d, Vec(0, 0), false, {0.0, 1.0}});
    }
    return true;
}


} // namespace brep_section
} // namespace


bool
_rt_brep_clipped_union(ON_Brep &result, const plane_t planes[6],
    const struct rt_tgc_internal *cylinders, size_t cylinder_count,
    const struct rt_arb_internal *prisms, size_t prism_count, double distance_tolerance)
{
    using namespace brep_section;

    if (!cylinder_count || !prism_count)
	return false;
    const ON_Plane frame(ON_3dPoint(cylinders->v), ON_3dVector(cylinders->h));
    if (!frame.IsValid())
	return false;
    // A change of frame takes dot products and a subtraction in
    // model coordinates. Only absorb their rounding error. Real
    // profile edges can be much smaller than the modelling tolerance.
    const double roundoff_factor = 64.0 * ON_EPSILON;
    const double eps = std::max(ON_ZERO_TOLERANCE,
	roundoff_factor * ON_3dVector(frame.origin).Length());
    if (!(eps < distance_tolerance))
	return false;
    std::vector<Profile> profiles(cylinder_count + prism_count);
    for (size_t i = 0; i < cylinder_count; ++i)
	if (!ellipse(profiles[i], frame, cylinders[i], eps))
	    return false;
    for (size_t i = 0; i < prism_count; ++i)
	if (!prism(profiles[cylinder_count+i], frame, prisms[i], eps))
	    return false;

    Cap caps[2];
    std::vector<Loop> loops;
    if (!clip(caps, frame, planes, profiles, distance_tolerance) ||
	!outline(loops, profiles, eps))
	return false;

    ON_Brep candidate;
    if (!assemble(candidate, caps, loops))
	return false;
    result = candidate;
    return true;
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
