/*              P L A N A R _ P A T C H E S . C P P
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
#include <map>
#include <memory>
#include <set>
#include <vector>

#include "brep.h"
#include "./refine_internal.h"


namespace {

/* A planar control hull alone permits a folded chart.  On each
 * polynomial span the partials are convex combinations of their
 * derivative controls.  A common positive direction for all pairs
 * excludes a vanishing or reversed projected Jacobian. */
bool
positive_spans(const ON_NurbsSurface &s, const ON_3dVector &normal)
{
    for (int i = 0; i <= s.CVCount(0) - s.Order(0); ++i) {
	const int u = i + s.Degree(0);
	if (!(s.Knot(0, u) > s.Knot(0, u-1)))
	    continue;
	for (int j = 0; j <= s.CVCount(1) - s.Order(1); ++j) {
	    const int v = j + s.Degree(1);
	    if (!(s.Knot(1, v) > s.Knot(1, v-1)))
		continue;
	    ON_BezierSurface span;
	    if (!s.ConvertSpanToBezier(i, j, span))
		return false;
	    std::vector<ON_3dVector> du, dv;
	    for (int a = 0; a < s.Order(0); ++a) {
		for (int b = 0; b < s.Order(1); ++b) {
		    ON_3dPoint p, q;
		    if (!span.GetCV(a, b, p))
			return false;
		    if (a > 0) {
			if (!span.GetCV(a-1, b, q))
			    return false;
			du.push_back(p-q);
		    }
		    if (b > 0) {
			if (!span.GetCV(a, b-1, q))
			    return false;
			dv.push_back(p-q);
		    }
		}
	    }
	    for (const auto &x : du)
		for (const auto &y : dv)
		    if (!(ON_CrossProduct(x, y) * normal >
			    ON_SQRT_EPSILON * x.Length() * y.Length()))
			return false;
	}
    }
    return true;
}


bool
on_plane(const ON_BrepFace &face, const ON_Plane &plane, double tol)
{
    const auto *s = ON_NurbsSurface::Cast(face.SurfaceOf());
    if (!s || s->IsRational() || face.m_li.Count() != 1)
	return false;
    for (int i = 0; i < s->CVCount(0); ++i) {
	for (int j = 0; j < s->CVCount(1); ++j) {
	    ON_3dPoint p;
	    if (!s->GetCV(i, j, p) || !(std::fabs(plane.DistanceTo(p)) <= tol))
		return false;
	}
    }
    return positive_spans(*s, face.m_bRev ? -plane.zaxis : plane.zaxis);
}


/* Check both representations of every segment, including seams that
 * would disappear inside the region.  A straight edge with a bowed
 * surface trace cannot justify replacing the underlying chart. */
bool
linear_boundary(const ON_Brep &b, int fi, double tol)
{
    const auto &f = b.m_F[fi];
    const auto &loop = b.m_L[f.m_li[0]];
    if (loop.m_type != ON_BrepLoop::outer)
	return false;
    for (int ti = 0; ti < loop.m_ti.Count(); ++ti) {
	const auto &t = b.m_T[loop.m_ti[ti]];
	if (t.m_ei < 0 || !ON_LineCurve::Cast(t.TrimCurveOf()))
	    return false;
	const auto &e = b.m_E[t.m_ei];
	ON_LineCurve chord(b.m_V[t.m_vi[0]].Point(), b.m_V[t.m_vi[1]].Point());
	if (!chord.IsValid() || !brep_curves_coincident(chord, e, tol))
	    return false;
	const auto a = t.PointAtStart();
	const auto c = t.PointAtEnd();
	if (t.m_iso < ON_Surface::W_iso || t.m_iso > ON_Surface::N_iso) {
	    // A straight UV trim on a nonrational bilinear patch traces a
	    // quadratic.  Bound all three Bezier controls against the chord.
	    const auto *s = ON_NurbsSurface::Cast(f.SurfaceOf());
	    if (!s || s->IsRational() || s->CVCount(0) != 2 || s->CVCount(1) != 2)
		return false;
	    const auto m = t.PointAt(t.Domain().Mid());
	    if (f.PointAt(a.x, a.y).DistanceTo(chord.PointAtStart()) > tol ||
		    f.PointAt(c.x, c.y).DistanceTo(chord.PointAtEnd()) > tol ||
		    2 * f.PointAt(m.x, m.y).DistanceTo(chord.PointAt(chord.Domain().Mid())) > tol)
		return false;
	    continue;
	}
	const int d = (t.m_iso == ON_Surface::S_iso || t.m_iso == ON_Surface::N_iso) ? 0 : 1;
	ON_Interval interval(std::min(a[d], c[d]), std::max(a[d], c[d]));
	std::unique_ptr<ON_Curve> trace(f.IsoCurve(d, a[1-d]));
	if (!interval.IsIncreasing() || !trace || !trace->Trim(interval) ||
		!brep_curves_coincident(chord, *trace, tol))
	    return false;
    }
    return true;
}


struct segment {
    int edge;
    int end;
    bool reversed;
    ON_2dPoint uv;
};
using polygon = std::vector<segment>;
using rings = std::vector<polygon>;


bool
contains_point(const polygon &loop, const ON_2dPoint &p)
{
    bool inside = false;
    auto a = loop.back().uv;
    for (const auto &side : loop) {
	const auto &c = side.uv;
	if ((a.y > p.y) != (c.y > p.y) &&
		p.x < a.x + (c.x-a.x) * ((p.y-a.y)/(c.y-a.y)))
	    inside = !inside;
	a = c;
    }
    return inside;
}


/* Require disjoint Jordan curves, one positive outer loop and
 * non-nested negative holes.  Adjacent collinear segments are legal
 * at T vertices provided they never double back. */
bool
simple_rings(rings &loops, double tol)
{
    std::vector<ON_Line> lines;
    int outer = -1;
    for (size_t i = 0; i < loops.size(); ++i) {
	const auto &loop = loops[i];
	const size_t n = loop.size();
	if (n < 3)
	    return false;
	const size_t offset = lines.size();
	double area = 0;
	for (size_t j = 0; j < n; ++j) {
	    const auto &a = loop[j].uv;
	    const auto &c = loop[(j+1)%n].uv;
	    const auto &p = loop[(j+n-1)%n].uv;
	    const ON_Line line{ON_3dPoint(a), ON_3dPoint(c)};
	    if (!(line.Length() > tol) || line.MinimumDistanceTo(ON_3dPoint(p)) <= tol ||
		    ON_Line(ON_3dPoint(p), ON_3dPoint(a)).MinimumDistanceTo(ON_3dPoint(c)) <= tol)
		return false;
	    for (size_t k = 0; k < lines.size(); ++k) {
		if (k+1 == offset+j && j > 0)
		    continue;
		if (j+1 == n && k == offset)
		    continue;
		if (!(line.MinimumDistanceTo(lines[k]) > tol))
		    return false;
	    }
	    lines.push_back(line);
	    area += a.x*c.y - c.x*a.y;
	}
	if (!(std::fabs(area) > tol*tol))
	    return false;
	if (area > 0) {
	    if (outer >= 0)
		return false;
	    outer = static_cast<int>(i);
	}
    }
    if (outer < 0)
	return false;
    std::swap(loops.front(), loops[outer]);
    for (size_t i = 1; i < loops.size(); ++i) {
	const auto &p = loops[i].front().uv;
	if (!contains_point(loops.front(), p))
	    return false;
	for (size_t j = 1; j < loops.size(); ++j)
	    if (i != j && contains_point(loops[j], p))
		return false;
    }
    return true;
}


int
neighbor(const ON_Brep &b, int ti)
{
    const auto &edge = b.m_E[b.m_T[ti].m_ei];
    if (edge.m_ti.Count() != 2)
	return -1;
    return b.m_T[edge.m_ti[0] == ti ? edge.m_ti[1] : edge.m_ti[0]].FaceIndexOf();
}


bool
boundary_rings(const ON_Brep &b, const ON_Plane &plane, const std::set<int> &faces,
	const std::set<int> &keep, double tol, rings &loops)
{
    std::map<int, segment> outgoing;
    std::set<int> vertices, edges;
    for (int fi : faces) {
	const auto &f = b.m_F[fi];
	const auto &loop = b.m_L[f.m_li[0]];
	for (int j = 0; j < loop.m_ti.Count(); ++j) {
	    const int ti = loop.m_ti[j];
	    const auto &t = b.m_T[ti];
	    const int a = t.m_vi[f.m_bRev ? 1 : 0];
	    const int c = t.m_vi[f.m_bRev ? 0 : 1];
	    vertices.insert(a);
	    edges.insert(t.m_ei);
	    const auto p = b.m_V[a].Point();
	    if (!(std::fabs(plane.DistanceTo(p)) <= tol))
		return false;
	    if (faces.count(neighbor(b, ti))) {
		/* A protected edge could have been reached from
		 * both sides by following other adjacencies. */
		if (keep.count(t.m_ei))
		    return false;
		continue;
	    }
	    ON_2dPoint uv;
	    if (!plane.ClosestPointTo(p, &uv.x, &uv.y) ||
		    !outgoing.emplace(a, segment{t.m_ei, c, t.m_bRev3d != f.m_bRev, uv}).second)
		return false;
	}
    }

    while (!outgoing.empty()) {
	const int first = outgoing.begin()->first;
	int next = first;
	loops.emplace_back();
	do {
	    auto it = outgoing.find(next);
	    if (it == outgoing.end())
		return false;
	    loops.back().push_back(it->second);
	    next = it->second.end;
	    outgoing.erase(it);
	} while (next != first);
    }
    /* Euler characteristic of a connected disk with h holes is 1-h. */
    return vertices.size() + faces.size() + loops.size() == edges.size() + 2 &&
	simple_rings(loops, tol);
}


bool
replace_faces(ON_Brep &b, const ON_Plane &plane, const std::set<int> &faces, const rings &loops, double tol)
{
    ON_BoundingBox box;
    for (const auto &loop : loops)
	for (const auto &side : loop)
	    box.Set(ON_3dPoint(side.uv), true);

    /* The affine map uses distances in the plane's frame.  Only the
     * outer loop and its holes delimit the retained part of the net. */
    constexpr int LINEAR_ORDER = 2;
    std::unique_ptr<ON_NurbsSurface> s(new ON_NurbsSurface(3, false,
	LINEAR_ORDER, LINEAR_ORDER, LINEAR_ORDER, LINEAR_ORDER));
    for (int d = 0; d < 2; ++d) {
	if (!s->SetKnot(d, 0, box.m_min[d]) || !s->SetKnot(d, 1, box.m_max[d]))
	    return false;
    }
    for (int i = 0; i < LINEAR_ORDER; ++i)
	for (int j = 0; j < LINEAR_ORDER; ++j)
	    if (!s->SetCV(i, j, plane.PointAt(s->Knot(0, i), s->Knot(1, j))))
		return false;
    if (!s->IsValid())
	return false;
    const int si = b.AddSurface(s.release());
    if (si < 0)
	return false;
    ON_BrepFace &face = b.NewFace(si);
    for (size_t i = 0; i < loops.size(); ++i) {
	const auto &ring = loops[i];
	auto &loop = b.NewLoop(i ? ON_BrepLoop::inner : ON_BrepLoop::outer, face);
	for (size_t j = 0; j < ring.size(); ++j) {
	    const auto &side = ring[j];
	    const auto &end = ring[(j+1)%ring.size()].uv;
	    const int ci = b.AddTrimCurve(new ON_LineCurve(side.uv, end));
	    if (ci < 0)
		return false;
	    auto &trim = b.NewTrim(b.m_E[side.edge], side.reversed, loop, ci);
	    trim.m_tolerance[0] = trim.m_tolerance[1] = tol;
	}
    }
    /* Install the new uses first.  Only internal edges lose their
     * last use when the old faces are removed.  Defer compaction. */
    for (int fi : faces)
	b.DeleteFace(b.m_F[fi], true);
    return true;
}

} // namespace


int
brep_simplify_planar_patches(ON_Brep &brep, double tolerance,
	const std::vector<int> &protected_edges)
{
    if (!brep.IsValid())
	return -1;
    return on_fit::simplify_valid_planar_patches(brep,tolerance,protected_edges);
}


int
on_fit::simplify_valid_planar_patches(ON_Brep &brep, double tolerance,
	const std::vector<int> &protected_edges)
{
    bool oriented = false, open = false;
    if (!(std::isfinite(tolerance) && tolerance > 0) ||
	    !brep.IsManifold(&oriented, &open) || !oriented)
	return -1;
    const std::set<int> keep(protected_edges.begin(), protected_edges.end());
    if (!keep.empty() && (*keep.begin() < 0 || *keep.rbegin() >= brep.m_E.Count()))
	return -1;

    ON_Brep result(brep);
    int replacements = 0;
    std::vector<bool> done(brep.m_F.Count(), false);
    for (int seed = 0; seed < brep.m_F.Count(); ++seed) {
	if (done[seed])
	    continue;
	const auto &f = brep.m_F[seed];
	ON_Plane plane;
	if (!f.FrameAt(f.Domain(0).Mid(), f.Domain(1).Mid(), plane))
	    continue;
	if (f.m_bRev) {
	    plane.yaxis = -plane.yaxis;
	    plane.zaxis = -plane.zaxis;
	    plane.UpdateEquation();
	}
	if (!on_plane(f, plane, tolerance) || !linear_boundary(brep, seed, tolerance))
	    continue;

	/* Always test against the seed plane.  Pairwise comparisons
	 * alone would eventually flatten a gently curving cylinder. */
	std::set<int> faces{seed};
	std::vector<int> queue{seed};
	done[seed] = true;
	for (size_t i = 0; i < queue.size(); ++i) {
	    const auto &loop = brep.m_L[brep.m_F[queue[i]].m_li[0]];
	    for (int j = 0; j < loop.m_ti.Count(); ++j) {
		const int ti = loop.m_ti[j];
		const int next = neighbor(brep, ti);
		if (next < 0 || done[next] || keep.count(brep.m_T[ti].m_ei))
		    continue;
		if (on_plane(brep.m_F[next], plane, tolerance) &&
			linear_boundary(brep, next, tolerance)) {
		    faces.insert(next);
		    queue.push_back(next);
		    done[next] = true;
		}
	    }
	}
	const auto *surface = ON_NurbsSurface::Cast(f.SurfaceOf());
	if (faces.size() == 1 && surface->CVCount(0) == 2 && surface->CVCount(1) == 2)
	    continue;
	rings loops;
	if (!boundary_rings(brep, plane, faces, keep, tolerance, loops))
	    continue;
	if (!replace_faces(result, plane, faces, loops, tolerance))
	    return -1;
	++replacements;
    }
    if (!replacements)
	return 0;
    if (!result.Compact())
	return -1;
    result.DestroyRuntimeCache();
    /* Keep the tolerances on the surviving edge curves. */
    result.SetTrimTypeFlags();
    result.SetTrimIsoFlags();
    result.SetTrimBoundingBoxes(false);
    if (!brep_set_edge_endpoint_tolerances(result, tolerance))
	return -1;
    bool now_open = false;
    if (!result.IsValid() || !result.IsManifold(&oriented, &now_open) ||
	    !oriented || now_open != open || (!open && !result.IsSolid()))
	return -1;
    brep = result;
    return replacements;
}
