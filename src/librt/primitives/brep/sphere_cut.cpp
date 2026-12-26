/*                    S P H E R E _ C U T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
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
/** @file sphere_cut.cpp
 *
 * Subtract a closed polygon boundary from a ball. Keep the plane
 * sections and their stereographic images as rational quadratics.
 */

#include "common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <utility>
#include <vector>

#include "raytrace.h"
#include "brep.h"
#include "./primitive_brep.h"


namespace sphere_cut {

using Point = ON_3dPoint;
using Vector = ON_3dVector;
using Edge = std::pair<int, int>;

struct Side {
    int from, to;
    int arc = -1;
};

using Ring = std::vector<Side>;
using Links = std::map<int, Side>;

static bool
walk(Ring &ring, Links &links)
{
    const int start = links.begin()->first;
    int id = start;
    do {
	auto it = links.find(id);
	if (it == links.end())
	    return false;
	ring.push_back(it->second);
	id = it->second.to;
	links.erase(it);
    } while (id != start);
    return ring.size() >= 2;
}


// Stereographic coordinates avoid singular pole trims. The two charts
// have opposite y axes so increasing (u,v) always faces outward.
// For unit parameters the inverse map is
// (2u, 2v, 1-u^2-v^2) / (1+u^2+v^2).
// A knot at zero keeps the Bernstein weights positive on all four spans.
static ON_NurbsSurface *
hemisphere(const Point &origin, double radius, int sign)
{
    constexpr int order = 3;
    constexpr int count = order + 1;
    auto *s = new ON_NurbsSurface(3, true, order, order, count, count);
    constexpr double knots[] = {-1.0, -1.0, 0.0, 1.0, 1.0};
    for (int axis : {0, 1})
	for (int i = 0; i < s->KnotCount(axis); ++i)
	    s->SetKnot(axis, i, radius * knots[i]);
    for (int i = 0; i < count; ++i) {
	for (int j = 0; j < count; ++j) {
	    const double d = knots[i] * knots[i + 1] + knots[j] * knots[j + 1];
	    const double w = 1.0 + d;
	    s->SetCV(i, j, ON_4dPoint(origin.x * w + radius * (knots[i] + knots[i + 1]),
		origin.y * w + sign * radius * (knots[j] + knots[j + 1]),
		origin.z * w + sign * radius * (1.0 - d), w));
	}
    }
    return s;
}


using Controls = std::array<ON_4dPoint, 3>;

static ON_NurbsCurve *
quadratic(const Controls &cv, int dimension, bool reversed)
{
    auto *c = new ON_NurbsCurve(dimension, true, 3, 3);
    for (int i = 0; i < 3; ++i)
	c->SetCV(i, cv[reversed ? 2 - i : i]);
    for (int i = 0; i < c->KnotCount(); ++i)
	c->SetKnot(i, i < 2 ? 0.0 : 1.0);
    return c;
}


struct Arc {
    int start;
    int edge;
    Controls cv;

    // Project homogeneous controls directly. The 2D and 3D curves
    // then describe the same point at every parameter, even for arcs
    // whose image is a straight line.
    Controls project(const Point &center, double radius, int sign) const
    {
	Controls uv;
	for (int i = 0; i < 3; ++i) {
	    const auto &p = cv[i];
	    uv[i] = ON_4dPoint(p.x - center.x * p.w, sign * (p.y - center.y * p.w),
		0.0, p.w + sign * (p.z - center.z * p.w) / radius);
	}
	return uv;
    }
};


static ON_4dPoint
half(const ON_4dPoint &a, const ON_4dPoint &b)
{
    return ON_4dPoint((a.x + b.x) * 0.5, (a.y + b.y) * 0.5, 0.0, (a.w + b.w) * 0.5);
}


static ON_2dPoint
position(const ON_4dPoint &p)
{
    return ON_2dPoint(p.x / p.w, p.y / p.w);
}


// Bisect in homogeneous coordinates so each child is still an
// exact rational quadratic. Bound memory by subdivision depth.
static std::pair<Controls, Controls>
bisect(const Controls &cv)
{
    const auto ab = half(cv[0], cv[1]), bc = half(cv[1], cv[2]), mid = half(ab, bc);
    return {{cv[0], ab, mid}, {mid, bc, cv[2]}};
}


static void
area_bounds(double &area, double &bound, const Controls &cv, const ON_2dPoint &origin, int depth)
{
    if (depth > 0) {
	const auto spans = bisect(cv);
	area_bounds(area, bound, spans.first, origin, depth - 1);
	area_bounds(area, bound, spans.second, origin, depth - 1);
	return;
    }
    const auto a = position(cv[0]), b = position(cv[1]), c = position(cv[2]);
    area += (a.x - origin.x) * (c.y - origin.y) - (a.y - origin.y) * (c.x - origin.x);
    bound += std::abs((a.x - b.x) * (c.y - b.y) - (a.y - b.y) * (c.x - b.x));
}


// Chord winding is exact for a query outside a positive-weight
// quadratic's control triangle. Split only the spans where the point
// may be in that hull. Refuse an unresolved boundary contact.
static bool
crossings(bool &inside, const ON_2dPoint &p, const Controls &cv, int depth = 0)
{
    const auto a = position(cv[0]), b = position(cv[1]), c = position(cv[2]);
    if (p.y < std::min({a.y, b.y, c.y}) || p.y >= std::max({a.y, b.y, c.y}) ||
	p.x > std::max({a.x, b.x, c.x}))
	return true;
    if (p.x < std::min({a.x, b.x, c.x})) {
	if ((a.y > p.y) != (c.y > p.y))
	    inside = !inside;
	return true;
    }
    if (depth >= std::numeric_limits<double>::digits)
	return false;
    const auto spans = bisect(cv);
    return crossings(inside, p, spans.first, depth + 1) &&
	crossings(inside, p, spans.second, depth + 1);
}


struct Contour {
    Ring ring;
    std::vector<Controls> curves;
    std::vector<size_t> holes;
    bool outer = false;

    bool contains(bool &inside, const ON_2dPoint &p) const
    {
	inside = false;
	for (const auto &cv : curves)
	    if (!crossings(inside, p, cv))
		return false;
	return true;
    }

    bool orient()
    {
	// The difference between chord area and true area is bounded
	// by the sum of the control triangle areas. A chord polygon
	// alone can have zero area even on a genuine two-arc loop.
	const auto origin = position(curves.front()[0]);
	// Bound the work to 256 subarcs per original span. Ambiguous
	// windings must not be used to attach a hole to a spherical face.
	constexpr int max_refinement = 8;
	for (int level = 0; level <= max_refinement; ++level) {
	    double area = 0.0, bound = 0.0;
	    for (const auto &cv : curves)
		area_bounds(area, bound, cv, origin, level);
	    if (std::abs(area) > bound) {
		outer = area > 0.0;
		return true;
	    }
	}
	return false;
    }
};


struct Section {
    ON_Brep &out;
    const Point center;
    const double radius;
    std::vector<Point> &points;
    const double tolerance;
    size_t remaining;
    std::vector<int> vertices;
    std::vector<Arc> arcs;
    std::map<Edge, int> lines;
    std::map<Edge, Edge> cuts;
    Links charts[2];
    std::map<double, int> equator;

    Section(ON_Brep &brep, const ON_Sphere &sphere, std::vector<Point> &corners,
	    double limit, size_t budget) :
	out(brep), center(sphere.Center()), radius(sphere.Radius()), points(corners),
	tolerance(limit), remaining(budget), vertices(corners.size(), -1) {}

    int insert(const Point &p)
    {
	points.push_back(p);
	vertices.push_back(-1);
	return points.size() - 1;
    }

    int vertex(int i)
    {
	if (vertices[i] < 0)
	    vertices[i] = out.NewVertex(points[i], 0.0).m_vertex_index;
	return vertices[i];
    }

    bool add_arc(int a, int b, const Point &origin, double sweep, int sign, Links *wall)
    {
	const double weight = std::cos(0.5 * sweep);
	if (weight <= 0.0 || a == b)
	    return false;
	const auto &p = points[a], &q = points[b];
	const auto mid = origin + ((p - origin) + (q - origin)) / (2.0 * weight * weight);
	Controls cv{ON_4dPoint(p), ON_4dPoint(mid.x * weight, mid.y * weight,
	    mid.z * weight, weight), ON_4dPoint(q)};
	const int id = arcs.size();
	const int i = vertex(a), j = vertex(b);
	const int curve = out.AddEdgeCurve(quadratic(cv, 3, false));
	const int edge = out.NewEdge(out.m_V[i], out.m_V[j], curve, nullptr, 0.0).m_edge_index;
	arcs.push_back({a, edge, cv});
	if (wall && !wall->emplace(a, Side{a, b, id}).second)
	    return false;
	if (sign >= 0 && !charts[0].emplace(a, Side{a, b, id}).second)
	    return false;
	if (sign < 0 && !charts[1].emplace(a, Side{a, b, id}).second)
	    return false;
	if (!sign && !charts[1].emplace(b, Side{b, a, id}).second)
	    return false;
	return true;
    }

    // Split a retained plane section at the chart boundary. The two
    // ends can be on the same hemisphere even with two intersections.
    bool section_arcs(Links &wall, int start, int end, const Point &origin,
	    const Vector &normal, double sweep)
    {
	Vector x = points[start] - origin;
	const double r = x.Length();
	if (!x.Unitize())
	    return false;
	const Vector y = ON_CrossProduct(normal, x);
	const double height = center.z - origin.z;
	const double amplitude = r * std::hypot(x.z, y.z);
	if (std::abs(points[start].z - center.z) <= tolerance ||
	    std::abs(points[end].z - center.z) <= tolerance)
	    return false;
	std::vector<double> angles;
	if (std::abs(height) < amplitude) {
	    const double phase = std::atan2(y.z, x.z);
	    const double root = std::acos(height / amplitude);
	    for (double t : {phase - root, phase + root}) {
		if (t < 0.0)
		    t += ON_2PI;
		if (t > 0.0 && t < sweep)
		    angles.push_back(t);
	    }
	}
	// Keep every conic span at most a quadrant. The projected
	// control weights then stay positive on either hemisphere.
	std::sort(angles.begin(), angles.end());
	angles.push_back(sweep);
	double previous = 0.0;
	int sign = points[start].z > center.z ? 1 : -1;
	for (double angle : angles) {
	    const int count = static_cast<int>(std::ceil((angle - previous) / ON_HALFPI));
	    if (count < 1)
		return false;
	    const double span = (angle - previous) / count;
	    for (int k = 1; k <= count; ++k) {
		const double t = previous + k * span;
		int next = end;
		if (k < count || angle < sweep) {
		    const auto p = origin + r * (std::cos(t) * x + std::sin(t) * y);
		    next = insert(p);
		    if (k == count &&
			!equator.emplace(std::atan2(p.y - center.y, p.x - center.x), next).second)
			return false;
		}
		if (!add_arc(start, next, origin, span, sign, &wall))
		    return false;
		start = next;
	    }
	    sign = -sign;
	    previous = angle;
	}
	return (points[end].z > center.z) == (sign < 0);
    }

    // Compute each segment/disk interval once and reuse it in reverse
    // on the adjacent face. Outside endpoints can enclose a full chord.
    bool interval(Edge &result, int a, int b)
    {
	const Point p = points[a], q = points[b];
	const bool first = p.DistanceTo(center) < radius, second = q.DistanceTo(center) < radius;
	if (first && second) {
	    result = {a, b};
	    return true;
	}
	const auto it = cuts.find({b, a});
	if (it != cuts.end()) {
	    result = {it->second.second, it->second.first};
	    cuts.erase(it);
	    return true;
	}
	Vector dir = q - p;
	const double length = dir.Length();
	if (!dir.Unitize())
	    return false;
	const double t = (center - p) * dir;
	result = {-1, -1};
	if (!first && !second && (t <= 0.0 || t >= length))
	    return true;
	const Point foot = p + t * dir;
	const double d = foot.DistanceTo(center);
	if (d >= radius)
	    return !first && !second && d - radius > tolerance;
	const double half_length = std::sqrt((radius - d) * (radius + d));
	if (half_length <= tolerance)
	    return false;
	result.first = first ? a : insert(foot - half_length * dir);
	result.second = second ? b : insert(foot + half_length * dir);
	return cuts.emplace(Edge{a, b}, result).second;
    }

    int line(const Side &s, bool &reversed)
    {
	auto it = lines.find({s.to, s.from});
	if (it != lines.end()) {
	    const int edge = it->second;
	    lines.erase(it);
	    reversed = true;
	    return edge;
	}
	const int i = vertex(s.from), j = vertex(s.to);
	const int curve = out.AddEdgeCurve(new ON_LineCurve(points[s.from], points[s.to]));
	const int edge = out.NewEdge(out.m_V[i], out.m_V[j], curve, nullptr, 0.0).m_edge_index;
	return lines.emplace(Edge{s.from, s.to}, edge).second ? edge : -1;
    }

    bool trim(ON_BrepLoop &loop, const Side &side, int edge, bool reversed, ON_Curve *curve)
    {
	if (!remaining || edge < 0 || !curve) {
	    delete curve;
	    return false;
	}
	--remaining;
	const int ci = out.AddTrimCurve(curve);
	auto &t = out.NewTrim(out.m_E[edge], reversed, loop, ci);
	t.m_type = ON_BrepTrim::mated;
	t.m_tolerance[0] = t.m_tolerance[1] = 0.0;
	if (side.arc < 0)
	    return true;
	// Both uses of the conic must have the same parameterization
	// as the edge up to reversal. Include the interior of the arc.
	const auto &e = out.m_E[edge];
	constexpr int samples = 8;
	for (int i = 0; i <= samples; ++i) {
	    const double u = static_cast<double>(i) / samples;
	    const Point uv = t.PointAt(t.Domain().ParameterAt(u));
	    const Point p = e.PointAt(e.Domain().ParameterAt(reversed ? 1.0 - u : u));
	    if (p.DistanceTo(t.Face()->PointAt(uv.x, uv.y)) > tolerance)
		return false;
	}
	return true;
    }

    bool planar(const ON_Plane &frame, const Ring &ring)
    {
	ON_Interval u(0, 0), v(0, 0);
	const auto project = [&](const Point &p) {
	    ON_2dPoint uv;
	    frame.ClosestPointTo(p, &uv.x, &uv.y);
	    return uv;
	};
	const auto include = [&](const Point &p) {
	    const auto uv = project(p);
	    u.Union(uv.x);
	    v.Union(uv.y);
	};
	for (const auto &s : ring) {
	    include(points[s.from]);
	    if (s.arc >= 0)
		include(Point(arcs[s.arc].cv[1]));
	}
	auto *surface = new ON_PlaneSurface(frame);
	if (!surface->SetExtents(0, u, true) || !surface->SetExtents(1, v, true)) {
	    delete surface;
	    return false;
	}
	auto &face = out.NewFace(out.AddSurface(surface));
	auto &loop = out.NewLoop(ON_BrepLoop::outer, face);
	// The clipped polygon is a cavity wall. Reverse its orientation
	// while keeping the sphere trim in its original direction.
	for (auto it = ring.rbegin(); it != ring.rend(); ++it) {
	    if (it->arc < 0) {
		bool reversed = false;
		const int edge = line({it->to, it->from}, reversed);
		if (!trim(loop, *it, edge, reversed,
			new ON_LineCurve(project(points[it->to]), project(points[it->from]))))
		    return false;
	    } else {
		const auto &arc = arcs[it->arc];
		auto cv = arc.cv;
		for (auto &p : cv) {
		    const auto uv = project(Point(p));
		    p = ON_4dPoint(uv.x * p.w, uv.y * p.w, 0.0, p.w);
		}
		if (!trim(loop, *it, arc.edge, true, quadratic(cv, 2, true)))
		    return false;
	    }
	}
	return true;
    }

    bool clip(const std::vector<int> &ring)
    {
	ON_Plane frame;
	if (!rt_brep_polygon_plane(frame, points, ring))
	    return false;
	const auto normal = frame.zaxis;
	// Flip exchanges the plane axes. Use the original winding when
	// ordering the circle events, then reverse each emitted wall.
	frame.Flip();
	const double distance = normal * (frame.origin - center);
	if (std::abs(distance) > radius + tolerance)
	    return true;
	Ring sides;
	std::vector<std::pair<int, bool>> events;
	int previous = ring.back();
	for (int i : ring) {
	    Edge span;
	    if (!interval(span, previous, i))
		return false;
	    if (span.first >= 0) {
		sides.push_back({span.first, span.second});
		if (span.first != previous)
		    events.emplace_back(span.first, true);
		if (span.second != i)
		    events.emplace_back(span.second, false);
	    }
	    previous = i;
	}
	const auto origin = center + distance * normal;
	if (events.empty()) {
	    if (!sides.empty())
		return sides.size() == ring.size() && planar(frame, sides);
	    if (std::abs(distance) > radius)
		return true;
	    // An entire section circle inside the polygon needs its
	    // own closed edge. Never silently omit it.
	    bool contains = false;
	    for (int i : ring) {
		const Vector p = points[previous] - origin, q = points[i] - origin;
		const double a = p * frame.yaxis, b = q * frame.yaxis;
		if ((a > 0.0) != (b > 0.0) &&
		    p * frame.xaxis + (q - p) * frame.xaxis * (a / (a - b)) > 0.0)
		    contains = !contains;
		previous = i;
	    }
	    return !contains;
	}
	if (std::abs(distance) >= radius || events.size() % 2)
	    return false;

	// In positive circular order every exit from the disk on the
	// oriented polygon precedes an entry. This pairs all crossings,
	// including faces with two or more disjoint circular arcs.
	Links links;
	for (const auto &s : sides)
	    if (!links.emplace(s.from, s).second)
		return false;
	const auto angle = [&](int id) {
	    const auto d = points[id] - origin;
	    return std::atan2(d * frame.xaxis, d * frame.yaxis);
	};
	std::sort(events.begin(), events.end(), [&](const auto &a, const auto &b) {
	    return angle(a.first) < angle(b.first);
	});
	for (size_t i = 0; i < events.size(); ++i) {
	    const auto a = events[i], b = events[(i + 1) % events.size()];
	    if (a.second == b.second)
		return false;
	    if (a.second)
		continue;
	    double sweep = angle(b.first) - angle(a.first);
	    if (sweep < 0.0)
		sweep += ON_2PI;
	    if (!section_arcs(links, a.first, b.first, origin, normal, sweep))
		return false;
	}
	while (!links.empty()) {
	    Ring loop;
	    if (!walk(loop, links) || !planar(frame, loop))
		return false;
	}
	return true;
    }

    bool close_equator()
    {
	// A northern arc arriving at the equator must continue CCW
	// to the next departure. The southern face uses the same edge
	// in reverse. Without a transverse cut the equator's occupancy
	// cannot be inferred from this boundary graph.
	if (equator.empty() || equator.size() % 2)
	    return false;
	for (auto it = equator.begin(); it != equator.end(); ++it) {
	    int start = it->second;
	    if (charts[0].count(start))
		continue;
	    auto next = std::next(it);
	    if (next == equator.end())
		next = equator.begin();
	    if (!charts[0].count(next->second))
		return false;
	    double sweep = next->first - it->first;
	    if (sweep < 0.0)
		sweep += ON_2PI;
	    const int count = static_cast<int>(std::ceil(sweep / ON_HALFPI));
	    for (int k = 1; k <= count; ++k) {
		const double t = it->first + sweep * k / count;
		const int end = k == count ? next->second :
		    insert(center + radius * Vector(std::cos(t), std::sin(t), 0.0));
		if (!add_arc(start, end, center, sweep / count, 0, nullptr))
		    return false;
		start = end;
	    }
	}
	return true;
    }

    bool chart_loop(ON_BrepFace &face, const Contour &c)
    {
	auto &loop = out.NewLoop(c.outer ? ON_BrepLoop::outer : ON_BrepLoop::inner, face);
	for (size_t i = 0; i < c.ring.size(); ++i) {
	    const auto &s = c.ring[i];
	    const auto &arc = arcs[s.arc];
	    const bool reversed = s.from != arc.start;
	    if (!trim(loop, s, arc.edge, reversed, quadratic(c.curves[i], 2, false)))
		return false;
	}
	return true;
    }

    bool cap(int sign)
    {
	std::vector<Contour> loops;
	auto &links = charts[sign < 0];
	while (!links.empty()) {
	    Contour c;
	    if (!walk(c.ring, links))
		return false;
	    for (const auto &side : c.ring) {
		const auto &arc = arcs[side.arc];
		auto uv = arc.project(center, radius, sign);
		if (arc.start != side.from)
		    std::reverse(uv.begin(), uv.end());
		for (const auto &p : uv)
		    if (p.w <= 0.0)
			return false;
		c.curves.push_back(uv);
	    }
	    if (!c.orient())
		return false;
	    loops.push_back(std::move(c));
	}
	// Use containment to choose the innermost enclosing outer
	// loop. Bounding boxes or area ordering can confuse islands.
	for (size_t i = 0; i < loops.size(); ++i) {
	    if (loops[i].outer)
		continue;
	    const auto p = position(loops[i].curves.front()[0]);
	    Contour *parent = nullptr;
	    for (auto &candidate : loops) {
		if (!candidate.outer)
		    continue;
		bool inside;
		if (!candidate.contains(inside, p))
		    return false;
		if (!inside)
		    continue;
		if (parent && !parent->contains(inside, position(candidate.curves.front()[0])))
		    return false;
		if (inside)
		    parent = &candidate;
	    }
	    if (!parent)
		return false;
	    parent->holes.push_back(i);
	}
	for (const auto &outer : loops) {
	    if (!outer.outer)
		continue;
	    auto &face = out.NewFace(out.AddSurface(hemisphere(center, radius, sign)));
	    if (!chart_loop(face, outer))
		return false;
	    for (size_t id : outer.holes)
		if (!chart_loop(face, loops[id]))
		    return false;
	}
	return true;
    }
};

} // namespace sphere_cut


bool
_rt_brep_sphere_cut(ON_Brep &out, const ON_Sphere &sphere,
	std::vector<ON_3dPoint> &points, const std::vector<std::vector<int>> &faces,
	double tolerance, size_t max_trims)
{
    // This path is transverse only. A vertex on the sphere needs a
    // separate decision about pairing its incident contour ends.
    for (const auto &p : points)
	if (std::abs(p.DistanceTo(sphere.Center()) - sphere.Radius()) <= tolerance)
	    return false;
    out.Destroy();
    out.m_F.Reserve(faces.size());
    out.m_L.Reserve(faces.size());
    out.m_S.Reserve(faces.size());
    out.m_E.Reserve(2 * faces.size());
    out.m_C3.Reserve(2 * faces.size());
    out.m_V.Reserve(points.size());
    out.m_T.Reserve(3 * faces.size());
    out.m_C2.Reserve(3 * faces.size());
    sphere_cut::Section section(out, sphere, points, tolerance, max_trims);
    for (const auto &ring : faces)
	if (!section.clip(ring))
	    return false;
    if (!section.cuts.empty() || !section.lines.empty() || !section.close_equator() ||
	!section.cap(1) || !section.cap(-1))
	return false;
    out.SetTrimIsoFlags();
    out.SetTrimBoundingBoxes();
    return out.IsSolid() && out.IsValid();
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
