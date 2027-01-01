/*                  B R E P _ R E F I N E . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
#include "common.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <tuple>
#include <utility>

#include "brep/refine.h"
#include "./refine_internal.h"

namespace {

struct Trace {
    const ON_Surface *face;
    const ON_Curve *uv;
    bool reversed;
    bool flipped;

    explicit Trace(const ON_BrepTrim &trim) :
	face(trim.Face()), uv(&trim), reversed(trim.m_bRev3d), flipped(trim.Face()->m_bRev) {}
};

// Trim parameters on neighboring surfaces may travel at different
// speeds. Compare normals only at matched physical points.
bool
trim_normal(const Trace &trace, double fraction, const ON_3dPoint &target,
	double tolerance, ON_3dVector &normal)
{
    const auto &trim = *trace.uv;
    const auto &domain = trim.Domain();
    double t = domain.ParameterAt(trace.reversed ? 1-fraction : fraction);
    const auto *face = trace.face;
    constexpr int iterations = 16;
    // A long trim with knots crowded near an endpoint can stall
    // Newton iteration from the same fractional parameter. Retry
    // from the nearest coarse sample without relaxing the gap test.
    constexpr int scan_intervals = 64;
    // If Newton cycles across a knot, bisect by the sign of the
    // tangential residual. It can have other stationary points on
    // curved edges, so only the physical distance can certify a hit.
    constexpr int bisect = 2*iterations;
    double lo = domain.Min(), hi = domain.Max();
    for (int i = 0; i < bisect + std::numeric_limits<double>::digits; ++i) {
	if (i >= bisect)
	    t = lo + (hi-lo)/2;
	if (i == iterations) {
	    double distance = std::numeric_limits<double>::infinity();
	    for (int k = 0; k <= scan_intervals; ++k) {
		const double x = domain.ParameterAt(double(k)/scan_intervals);
		const auto q = trim.PointAt(x);
		const double d = face->PointAt(q.x,q.y).DistanceTo(target);
		if (d < distance) {
		    t = x;
		    distance = d;
		}
	    }
	}
	const auto uv = trim.PointAt(t);
	ON_3dPoint p;
	ON_3dVector du, dv;
	if (!face->Ev1Der(uv.x,uv.y,p,du,dv))
	    return false;
	if (p.DistanceTo(target) <= tolerance) {
	    normal = ON_CrossProduct(du,dv);
	    if (trace.flipped)
		normal = -normal;
	    return normal.Unitize();
	}
	const auto d = trim.DerivativeAt(t);
	const auto v = d.x*du+d.y*dv;
	if (!(v*v > 0))
	    return false;
	const double residual = (target-p)*v;
	if (i < bisect)
	    t = std::clamp(t+residual/(v*v),lo,hi);
	else if (residual > 0)
	    lo = t;
	else
	    hi = t;
    }
    return false;
}

// Only an unambiguous subsegment of an input crease earns a target
// bend. A nearby parallel seam or a crossing earns no discount.
struct Features {
    const std::vector<brep_crease> &creases;
    ON_RTree index;
    double tol;

    Features(const std::vector<brep_crease> &input, double tolerance)
	: creases(input), tol(tolerance)
    {
	for (size_t i = 0; i < creases.size(); ++i) {
	    const auto &edge = creases[i].segment;
	    ON_BoundingBox box;
	    box.Set(edge.from);
	    box.Set(edge.to,true);
	    const ON_3dVector margin(tol,tol,tol);
	    index.Insert(box.m_min-margin,box.m_max+margin,int(i));
	}
    }

    double angle(ON_3dPoint a, ON_3dPoint b) const
    {
	if (creases.empty() || a.DistanceTo(b) <= tol)
	    return 0;
	ON_SimpleArray<int> hits;
	index.Search(a,a,hits);
	double result = 0;
	for (int i = 0; i < hits.Count(); ++i) {
	    const auto &c = creases[hits[i]];
	    if (c.segment.MinimumDistanceTo(b) > tol || c.segment.MinimumDistanceTo(a) > tol)
		continue;
	    if (!ZERO(result))
		return 0;
	    result = c.angle;
	}
	return result;
    }
};

void
accumulate_jump(brep_seam_score &score, const ON_3dVector &a, const ON_3dVector &b,
	const ON_3dVector &tangent, double target, double length)
{
    const double cosine = a*b;
    double angle = std::acos(std::clamp(cosine,-1.0,1.0));
    if (!ZERO(target) && ON_CrossProduct(a,b)*tangent < 0)
	angle = -angle;
    score.integral += length*(angle-target)*(angle-target);
    score.length += length;
    if (cosine <= 0)
	score.obtuse_length += length;
}

// Count internal jumps on both charts and lofts. Only use full
// parameter rectangles. A trimmed surface can have unused spans
// beyond its boundary, where the normals have no physical meaning.
bool
grid_jumps(const ON_BrepFace &face, const Features &features, brep_seam_score &score)
{
    const auto *s = ON_NurbsSurface::Cast(face.SurfaceOf());
    if (!s || face.LoopCount() != 1)
	return true;
    const auto *loop = face.OuterLoop();
    if (!loop)
	return false;
    for (int i = 0; i < loop->TrimCount(); ++i)
	if (loop->Trim(i)->m_iso < ON_Surface::W_iso)
	    return true;
    for (int d : {0,1}) {
	std::vector<double> spans(s->SpanCount(1-d)+1);
	if (!s->GetSpanVector(1-d,spans.data()))
	    return false;
	for (int i = s->Degree(d); i < s->KnotCount(d)-s->Degree(d); ) {
	    const double knot = s->Knot(d,i);
	    const int copies = s->KnotMultiplicity(d,i);
	    if (copies <= 0)
		return false;
	    i += copies;
	    if (copies < s->Degree(d))
		continue;
	    auto point = [&](double t) { return d ? s->PointAt(t,knot) : s->PointAt(knot,t); };
	    for (size_t j = 1; j < spans.size(); ++j) {
		const ON_Interval span(spans[j-1],spans[j]);
		const auto start = point(span.Min()), end = point(span.Max());
		double target = features.angle(start,end);
		// Equal endpoints alone cannot identify a curved span as
		// the original straight feature.
		if (!ZERO(target) && s->Degree(1-d) > 1) {
		    std::unique_ptr<ON_Curve> iso(s->IsoCurve(1-d,knot));
		    if (!iso || !iso->Trim(span) || !iso->IsLinear(features.tol))
			target = 0;
		}
		constexpr int samples = 8;
		auto prev = start;
		for (int k = 0; k < samples; ++k) {
		    const double t = span.ParameterAt((k+0.5)/samples);
		    const auto q = point(span.ParameterAt(double(k+1)/samples));
		    ON_3dVector a,b;
		    // For increasing v, the left span is west. For
		    // increasing u, the left span is north.
		    if (!s->EvNormal(d ? t : knot,d ? knot : t,a,d ? 1 : 2) ||
			    !s->EvNormal(d ? t : knot,d ? knot : t,b,d ? 4 : 1))
			return false;
		    accumulate_jump(score,a,b,face.m_bRev ? prev-q : q-prev,target,q.DistanceTo(prev));
		    prev = q;
		}
	    }
	}
    }
    return true;
}

bool
sample_edge(const ON_BrepEdge &e, const Trace *left, const Trace *right,
	double tolerance, brep_seam_score &score, double &arc, double target = 0)
{
    // Weight by chord length so splitting an edge does not give
    // it more influence. Use the same sampling in both layouts.
    constexpr int sites = 64;
    arc = 0;
    auto prev = e.PointAtStart();
    for (int j = 0; j < sites; ++j) {
	const double f = (j+0.5)/sites;
	const auto p = e.PointAt(e.Domain().ParameterAt(f));
	const auto next = e.PointAt(e.Domain().ParameterAt((j+1.0)/sites));
	const double w = prev.DistanceTo(next);
	prev = next;
	arc += w;
	if (!left)
	    continue;
	ON_3dVector a, c;
	if (!trim_normal(*left,f,p,tolerance,a) ||
		!trim_normal(*right,f,p,tolerance,c))
	    return false;
	const auto direction = left->reversed == left->flipped ? next-p : p-next;
	accumulate_jump(score,a,c,direction,target,w);
    }
    return std::isfinite(arc) && std::isfinite(score.integral);
}

} // namespace

// Pair the straightest continuations first. At an extraordinary
// junction one incoming seam can continue into at most one exit.
void
brep_seam_score::junction(const std::vector<ON_3dVector> &rays)
{
    constexpr double continuation = 30 * DEG2RAD;
    const double limit = -std::cos(continuation);
    if (rays.size() < 3) {
	if (rays.size() == 2 && rays[0]*rays[1] > limit)
	    ++bends;
	return;
    }
    std::vector<std::tuple<double,size_t,size_t>> pairs;
    for (size_t i = 0; i < rays.size(); ++i)
	for (size_t j = i+1; j < rays.size(); ++j) {
	    const double dot = rays[i] * rays[j];
	    if (dot < limit)
		pairs.emplace_back(dot,i,j);
	}
    std::sort(pairs.begin(),pairs.end());
    std::vector<bool> used(rays.size());
    size_t remaining = rays.size();
    for (const auto &pair : pairs) {
	const size_t i = std::get<1>(pair), j = std::get<2>(pair);
	if (!used[i] && !used[j]) {
	    used[i] = used[j] = true;
	    remaining -= 2;
	}
    }
    ends += remaining;
}

bool
brep_seam_score::measure(const ON_Brep &b, double tolerance, bool allow_boundary, bool shape,
	const std::vector<brep_crease> *reference)
{
    *this = brep_seam_score{};
    const std::vector<brep_crease> empty;
    Features features(reference ? *reference : empty,tolerance);
    faces = b.m_F.Count();
    for (int i = 0; i < faces; ++i) {
	const auto *s = ON_NurbsSurface::Cast(b.m_F[i].SurfaceOf());
	if (!s)
	    return false;
	controls += size_t(s->CVCount(0))*s->CVCount(1);
	if (reference && !grid_jumps(b.m_F[i],features,*this))
	    return false;
    }
    std::vector<double> perimeter(shape ? faces : 0);
    std::vector<std::vector<ON_3dVector>> rays(shape ? b.m_V.Count() : 0);
    std::vector<bool> rim(rays.size());
    for (int i = 0; i < b.m_E.Count(); ++i) {
	const auto &e = b.m_E[i];
	const bool free_edge = allow_boundary && e.m_ti.Count() == 1;
	if (free_edge && !shape)
	    continue;
	if (!free_edge && e.m_ti.Count() != 2)
	    return false;
	double arc;
	if (free_edge) {
	    if (!sample_edge(e,nullptr,nullptr,tolerance,*this,arc))
		return false;
	} else {
	    const Trace left(b.m_T[e.m_ti[0]]), right(b.m_T[e.m_ti[1]]);
	    const double target = reference && e.IsLinear(tolerance) ?
		features.angle(e.PointAtStart(),e.PointAtEnd()) : 0;
	    if (!sample_edge(e,&left,&right,tolerance,*this,arc,target))
		return false;
	}
	if (!shape)
	    continue;
	// A free edge contributes to patch shape, but a seam is
	// allowed to end anywhere on an open sheet's boundary.
	for (int k = 0; k < e.m_ti.Count(); ++k)
	    perimeter[b.m_T[e.m_ti[k]].Face()->m_face_index] += arc;
	if (free_edge) {
	    rim[e.m_vi[0]] = rim[e.m_vi[1]] = true;
	} else {
	    rays[e.m_vi[0]].push_back(e.TangentAt(e.Domain().Min()));
	    rays[e.m_vi[1]].push_back(-e.TangentAt(e.Domain().Max()));
	}
    }
    for (size_t v = 0; v < rays.size(); ++v)
	if (!rim[v])
	    junction(rays[v]);
    // The area-weighted mean of perimeter squared over area
    // reduces to this norm squared divided by common source area.
    for (double p : perimeter)
	perimeter_norm = std::hypot(perimeter_norm,p);
    if (!std::isfinite(perimeter_norm))
	return false;
    if (!(length > 0))
	return allow_boundary;
    mean_square = integral/length;
    return std::isfinite(mean_square);
}

namespace {

using on_fit::ChartCell;
using on_fit::ChartSide;
using on_fit::TangentSide;
using on_fit::TrimmedRegion;

constexpr int degree = 3;
// Limit dense local solves independently of the size of the input shell.
constexpr int max_cells = 32;
constexpr size_t max_charts = 32;
// Allow for subtracting and restoring a local origin in three coordinates.
constexpr double translation_roundoff = 8*std::numeric_limits<double>::epsilon();

struct Arc {
    int face;
    int trim;
    TangentSide interval;
};

struct Chart {
    ON_NurbsSurface *s = nullptr;
    std::vector<Arc> arcs;
    bool planar = false;
    bool replaced = false;
    bool smoothed = false;
    double guard = 0;

    int controls() const { return s->CVCount(0) * s->CVCount(1); }
    int spans(int d) const { return (s->CVCount(d)-1)/degree; }
    int cells() const { return spans(0)*spans(1); }
};

struct Replacement {
    std::vector<int> faces;
    std::vector<int> rim;
    TrimmedRegion fit;
    size_t padding = 0;
    std::vector<double> grid_bounds;
};

using Joins = std::map<int, std::vector<Arc>>;

// Assembly keeps authored face and trim order. Use the actual sewn edge
// for adjacency, and the corresponding input segment for crease policy.
bool
index_charts(ON_Brep &b, const std::vector<brep_patch> &patches,
	const std::vector<bool> &sharp, double tol, std::vector<Chart> &charts, Joins &joins)
{
    if (patches.size() != size_t(b.m_F.Count()))
	return false;
    for (int i = 0; i < b.m_F.Count(); ++i) {
	auto &c = charts[i];
	const auto &f = b.m_F[i];
	c.s = ON_NurbsSurface::Cast(b.m_S[f.m_si]);
	const auto *loop = f.OuterLoop();
	if (!loop || !c.s || f.m_bRev || c.s->IsRational())
	    return false;
	for (int d : {0,1}) {
	    if (c.s->Degree(d) != degree || c.s->KnotCount(d)%degree)
		return false;
	    for (int k = 0; k < c.s->KnotCount(d); k += degree)
		if (!EQUAL(c.s->Knot(d,k), c.s->Knot(d,k+degree-1)))
		    return false;
	}
	c.planar = c.s->IsPlanar(nullptr, tol);
	int pos = 0;
	for (int side = 0; side < 4; ++side) {
	    double start = 0;
	    for (const auto &a : patches[i].sides[side]) {
		if (pos >= loop->m_ti.Count())
		    return false;
		const int ti = loop->m_ti[pos++];
		const Arc arc{i, ti, {side, start, a.end}};
		c.arcs.push_back(arc);
		if (a.edge >= 0 && size_t(a.edge) >= sharp.size())
		    return false;
		if (a.edge >= 0 && !sharp[a.edge])
		    joins[b.m_T[ti].m_ei].push_back(arc);
		start = a.end;
	    }
	}
	if (pos != loop->m_ti.Count())
	    return false;
    }
    return true;
}

// Work near the origin so a translation of the assembly does not
// consume the fitter's seam allowance. Reserve roundoff for both moves.
struct Frame {
    ON_3dVector shift;
    double guard;
    double sewing;

    Frame(const Chart &a, const Chart &b, double tol)
    {
	ON_BoundingBox box = a.s->BoundingBox();
	box.Union(b.s->BoundingBox());
	shift = box.Center() - ON_3dPoint::Origin;
	guard = translation_roundoff *
	    std::max(box.m_min.MaximumCoordinate(), box.m_max.MaximumCoordinate());
	sewing = tol - guard;
    }
};

// A chart union needs one topological side for each exterior cell
// side. Leave T-junctions with incompatible partitions to single-face
// fitting. Interior grid vertices are local, never spatially welded.
struct Disk {
    std::vector<ChartCell> cells;
    std::map<std::pair<size_t,int>, int> trims;
    int next_vertex;

    explicit Disk(const ON_Brep &b) : next_vertex(b.m_V.Count()) {}

    bool append(const ON_Brep &b, const Chart &c, double bound, const Frame &frame,
	    const Joins &joins)
    {
	const int w = c.spans(0), h = c.spans(1);
	if (c.arcs.size() != size_t(2*(w+h)))
	    return false;
	std::vector<int> ids((w+1)*(h+1), -1);
	const int step[] = {1, w+1, -1, -w-1};
	// Offset from a boundary vertex to its incident cell's lower left.
	const int inner[] = {0, -1, -w-2, -w-1};
	int start = 0;
	const size_t base = cells.size();
	cells.resize(base+c.cells());
	for (const auto &a : c.arcs) {
	    const int side = a.interval.side;
	    const int d = side%2;
	    if (start < 0 || size_t(start) >= ids.size())
		return false;
	    const int k = d ? start/(w+1) : start%(w+1);
	    const double t = c.s->Domain(d).NormalizedParameterAt(c.s->Knot(d,degree*k));
	    if (!NEAR_EQUAL(a.interval.begin, side < 2 ? t : 1-t, ON_ZERO_TOLERANCE))
		return false;
	    const int corner = start + inner[side];
	    const size_t cell = base + (corner/(w+1))*w + corner%(w+1);
	    if (cell < base || cell >= cells.size())
		return false;
	    const auto &trim = b.m_T[a.trim];
	    ids[start] = trim.m_vi[0];
	    trims[{cell,side}] = a.trim;
	    start += step[side];
	}
	for (auto &id : ids)
	    if (id < 0)
		id = next_vertex++;
	for (int j = 0; j < h; ++j) {
	    for (int i = 0; i < w; ++i) {
		const size_t k = base + j*w + i;
		auto &cell = cells[k];
		const int p = j*(w+1)+i;
		cell.vertices = {ids[p],ids[p+1],ids[p+w+2],ids[p+w+1]};
		cell.bound = bound + frame.guard;
		for (int side = 0; side < 4; ++side) {
		    const auto it = trims.find({k,side});
		    cell.removable[side] = it == trims.end() || joins.count(b.m_T[it->second].m_ei);
		}
		for (int u = 0; u <= degree; ++u) {
		    for (int v = 0; v <= degree; ++v) {
			auto &q = cell.controls[u][v];
			if (!c.s->GetCV(degree*i+u, degree*j+v, q))
			    return false;
			q -= frame.shift;
		    }
		}
	    }
	}
	return true;
    }
};

// Only remove an interior edge when both of its original trims belong
// to this union. A pair of vertex IDs alone cannot identify an edge.
bool
merge_pair(const ON_Brep &b, const std::vector<Chart> &charts, int i, int j,
	const std::vector<double> &bounds, const Joins &joins, double budget,
	double tol, Replacement &r)
{
    const Chart &a = charts[i], &c = charts[j];
    const int count = a.cells() + c.cells();
    if (count > max_cells)
	return false;
    Frame frame(a, c, tol);
    Disk disk(b);
    if (!(frame.sewing > 0) || !disk.append(b, a, bounds[i], frame, joins) ||
	    !disk.append(b, c, bounds[j], frame, joins))
	return false;

    std::vector<ChartSide> rim;
    if (!on_fit::fit_chart_union(disk.cells, count, a.controls()+c.controls()-1,
		budget, frame.sewing, r.fit, rim) || !r.fit.surface.Translate(frame.shift))
	return false;
    std::map<int,int> removed;
    for (const auto &item : disk.trims)
	++removed[b.m_T[item.second].m_ei];
    for (const auto &side : rim) {
	const auto it = disk.trims.find({side.cell,side.side});
	if (it == disk.trims.end())
	    return false;
	r.rim.push_back(it->second);
	--removed[b.m_T[it->second].m_ei];
    }
    for (const auto &e : removed) {
	if (!e.second)
	    continue;
	const auto it = joins.find(e.first);
	if (e.second != 2 || it == joins.end() || it->second.size() != 2)
	    return false;
    }
    r.faces = {i,j};
    return true;
}

// The solver can redistribute breaks. Map each old arc endpoint
// through its original span to the corresponding new UV interval.
// Additional topological cuts along a span keep their own 3D edges.
bool
reduce_chart(const Chart &c, int index, double prior, double budget, double tol, Replacement &r)
{
    Frame frame(c, c, tol);
    ON_NurbsSurface local(*c.s);
    const std::vector<double> bounds(c.cells(), prior+frame.guard);
    if (!(frame.sewing > 0) || !local.Translate(-frame.shift) ||
	    !on_fit::fit_tensor_region(local, bounds, c.cells(), c.controls()-1,
		budget, frame.sewing, r.fit) || !r.fit.surface.Translate(frame.shift))
	return false;
    std::vector<ON_NurbsCurve> spans;
    spans.swap(r.fit.trims);
    size_t base = 0;
    size_t pos = 0;
    for (int side = 0; side < 4; ++side) {
	const int d = side%2;
	const int n = c.spans(d);
	if (base+n > spans.size())
	    return false;
	auto point = [&](double t) {
	    double lower = 0;
	    for (int k = 0; k < n; ++k) {
		const int end = side < 2 ? k+1 : n-k-1;
		const double x = c.s->Domain(d).NormalizedParameterAt(c.s->Knot(d,degree*end));
		const double upper = side < 2 ? x : 1-x;
		if (t <= upper || k+1 == n) {
		    const auto &trim = spans[base+k];
		    return ON_2dPoint(trim.PointAt(trim.Domain().ParameterAt((t-lower)/(upper-lower))));
		}
		lower = upper;
	    }
	    return ON_2dPoint::UnsetPoint;
	};
	while (pos < c.arcs.size() && c.arcs[pos].interval.side == side) {
	    const Arc &a = c.arcs[pos++];
	    ON_LineCurve line(point(a.interval.begin), point(a.interval.end));
	    ON_NurbsCurve curve;
	    if (!line.GetNurbForm(curve))
		return false;
	    r.fit.trims.push_back(curve);
	    r.rim.push_back(a.trim);
	}
	base += n;
    }
    r.faces = {index};
    return pos == c.arcs.size() && base == spans.size();
}


// Rotate a chart so a complete shared side runs north on the left
// chart and south on the right. Keep the UV orientation positive.
struct Tile {
    ON_NurbsSurface s;
    std::vector<Arc> sides[4];

    int spans(int d) const { return (s.CVCount(d)-1)/degree; }

    bool load(const Chart &chart, int turn)
    {
	s = *chart.s;
	if ((turn%2 && !s.Transpose()) ||
		((turn == 1 || turn == 2) && !s.Reverse(1)) ||
		((turn == 2 || turn == 3) && !s.Reverse(0)) ||
		!s.SetDomain(0,0,1) || !s.SetDomain(1,0,1))
	    return false;
	for (const auto &a : chart.arcs)
	    sides[(a.interval.side+4-turn)%4].push_back(a);
	return true;
    }

    // Reparameterize only at full-multiplicity breaks, where each
    // span can change speed independently without changing its locus.
    double fraction(double t, int d = 1) const
    {
	const int n = s.CVCount(d)-1;
	for (int j = degree; j <= n; j += degree) {
	    const double end = s.Knot(d,j);
	    if (t <= end) {
		const double start = s.Knot(d,j-degree);
		return (j-degree + degree*(t-start)/(end-start))/n;
	    }
	}
	return 1;
    }

    void append(Chart &chart, int side, bool second) const
    {
	for (const auto &a : sides[side]) {
	    auto map = [&](double t) {
		if (side == 1)
		    return fraction(t);
		if (side == 3)
		    return 1-fraction(1-t);
		return (t+(second ? 1 : 0))/2;
	    };
	    chart.arcs.push_back({a.face,a.trim,{side,map(a.interval.begin),map(a.interval.end)}});
	}
    }
};

// Send the interior breaks of one arc to its mate. Keep the two
// arc endpoints as breaks too, since the parameter speed can change
// there independently of the speed on the next arc.
bool
align_arc(const Tile &from, int side, const TangentSide &a, Tile &to,
	const TangentSide &b, bool &changed)
{
    const int d = side%2;
    const ON_Interval source = side < 2 ? ON_Interval(a.begin,a.end) : ON_Interval(1-a.end,1-a.begin);
    const ON_Interval target = side < 2 ? ON_Interval(1-b.end,1-b.begin) : ON_Interval(b.begin,b.end);
    auto insert = [&](double t) {
	for (int k = 0; k < to.s.KnotCount(d); k += degree)
	    if (NEAR_EQUAL(t,to.s.Knot(d,k),ON_ZERO_TOLERANCE))
		return true;
	changed = true;
	return to.s.InsertKnot(d,t,degree);
    };
    if (!insert(target.Min()) || !insert(target.Max()))
	return false;
    for (int k = degree; k < from.s.CVCount(d)-1; k += degree) {
	const double t = from.s.Knot(d,k);
	if (source.Includes(t,true) && !insert(target.ParameterAt(source.NormalizedParameterAt(t))))
	    return false;
    }
    return true;
}

bool
align_strip(const ON_Brep &b, const Joins &joins, Tile &left, Tile &right)
{
    // The only contact must be the complete shared side. An extra
    // vertex elsewhere on the boundary would pinch the new loop.
    std::set<int> vertices;
    for (const auto &side : left.sides)
	for (const auto &arc : side)
	    vertices.insert(b.m_T[arc.trim].m_vi[0]);
    size_t contacts = 0;
    for (const auto &side : right.sides)
	for (const auto &arc : side)
	    contacts += vertices.count(b.m_T[arc.trim].m_vi[0]);

    const auto &a = left.sides[1], &c = right.sides[3];
    if (contacts != a.size()+1)
	return false;
    bool changed = false;
    for (size_t i = 0; i < a.size(); ++i) {
	const auto &x = a[i], &y = c[c.size()-1-i];
	const int edge = b.m_T[x.trim].m_ei;
	if (!joins.count(edge) || edge != b.m_T[y.trim].m_ei ||
		!align_arc(left,1,x.interval,right,y.interval,changed) ||
		!align_arc(right,3,y.interval,left,x.interval,changed))
	    return false;
    }
    return true;
}

bool
merge_strip(const ON_Brep &b, const std::vector<Chart> &charts, const Arc &u,
	const Arc &v, const std::vector<double> &bounds, const Joins &joins,
	double budget, double tol, Replacement &r)
{
    const auto &a = charts[u.face], &c = charts[v.face];
    if (a.cells()+c.cells() > max_cells)
	return false;
    Tile left, right;
    if (!left.load(a,(u.interval.side+3)%4) || !right.load(c,(v.interval.side+1)%4) ||
	    left.sides[1].size() > max_cells || left.sides[1].size() != right.sides[3].size())
	return false;
    if (!align_strip(b,joins,left,right) || left.s.CVCount(1) != right.s.CVCount(1) ||
	    (left.s.CVCount(0)+right.s.CVCount(0)-2)*(left.s.CVCount(1)-1) > max_cells*degree*degree)
	return false;

    const int split = left.s.CVCount(0)-1;
    const int width = split + right.s.CVCount(0), height = left.s.CVCount(1);
    ON_NurbsSurface s(3,false,degree+1,degree+1,width,height);
    for (int k = 0; k < s.KnotCount(0); ++k) {
	const double t = k < split ? left.s.Knot(0,k) : 1+right.s.Knot(0,k-split);
	if (!s.SetKnot(0,k,t))
	    return false;
    }
    for (int k = 0; k < s.KnotCount(1); ++k)
	if (!s.SetKnot(1,k,k/degree))
	    return false;

    double gap = 0;
    for (int j = 0; j < height; ++j) {
	ON_3dPoint p,q;
	if (!left.s.GetCV(split,j,p) || !right.s.GetCV(0,j,q))
	    return false;
	gap = std::max(gap,p.DistanceTo(q));
	for (int i = 0; i < width; ++i) {
	    if (!(i <= split ? left.s.GetCV(i,j,p) : right.s.GetCV(i-split,j,p)) || !s.SetCV(i,j,p))
		return false;
	}
    }
    if (gap >= tol || !s.IsValid())
	return false;

    Chart joined;
    joined.s = &s;
    left.append(joined,0,false);
    right.append(joined,0,true);
    right.append(joined,1,false);
    right.append(joined,2,false);
    left.append(joined,2,true);
    left.append(joined,3,false);
    if (!reduce_chart(joined, u.face, std::max(bounds[u.face],bounds[v.face])+gap, budget, tol-gap, r) ||
	    r.fit.surface.CVCount(0)*r.fit.surface.CVCount(1) >= a.controls()+c.controls())
	return false;
    r.faces.push_back(v.face);
    return true;
}

// The new support uses one knot interval per aligned Bezier span.
// Each tile occupies a rectangle in that grid. The outer loop trims
// away the corners left unused by a partial join.
struct Grid {
    const Tile &tile;
    int x = 0, y = 0;
    int width, height;

    explicit Grid(const Tile &t) : tile(t), width(t.spans(0)), height(t.spans(1)) {}

    ON_2dPoint point(int side, double t) const
    {
	switch (side) {
	    case 0: return ON_2dPoint(x+tile.fraction(t,0)*width,y);
	    case 1: return ON_2dPoint(x+width,y+tile.fraction(t)*height);
	    case 2: return ON_2dPoint(x+tile.fraction(1-t,0)*width,y+height);
	    default: return ON_2dPoint(x,y+tile.fraction(1-t)*height);
	}
    }

    bool copy(ON_NurbsSurface &s) const
    {
	for (int i = 0; i <= width; ++i) {
	    for (int j = 0; j <= height; ++j) {
		ON_3dPoint p;
		if (!tile.s.GetCV(degree*i,degree*j,p) || !s.SetCV(x+i,y+j,p))
		    return false;
	    }
	}
	return true;
    }

    // For a bilinear cell the elevated Bernstein controls are the
    // values at the evenly spaced degree fractions. Bounding every
    // control difference bounds the whole polynomial by convexity,
    // including the seam row overwritten by the second tile.
    bool within(const ON_NurbsSurface &s, double limit) const
    {
	for (int i = 0; i <= degree*width; ++i) {
	    for (int j = 0; j <= degree*height; ++j) {
		ON_3dPoint p;
		if (!tile.s.GetCV(i,j,p) ||
			!(p.DistanceTo(s.PointAt(x+double(i)/degree,y+double(j)/degree)) <= limit))
		    return false;
	    }
	}
	return true;
    }
};

// An inactive corner of the support is filled by completing the
// parallelogram at a concave boundary vertex. Only unset controls
// may move. Propagate across the padding once, then certify the
// entire support, including the portions outside the trim.
bool
extend_grid(ON_NurbsSurface &s, const std::vector<int> &owner)
{
    const int w = s.CVCount(0)-1, h = s.CVCount(1)-1;
    const int stride = w+1;
    std::vector<int> queue;
    std::vector<bool> known(size_t(stride)*(h+1));
    const int offset[] = {0,1,stride+1,stride};
    for (int j = 0; j < h; ++j) {
	for (int i = 0; i < w; ++i) {
	    if (owner[j*w+i] < 0)
		continue;
	    for (int k : offset) {
		const int p = j*stride+i+k;
		if (!known[p]) {
		    known[p] = true;
		    queue.push_back(p);
		}
	    }
	}
    }
    auto cv = [&](int p) { return ON_3dPoint(s.CV(p%stride,p/stride)); };
    for (size_t head = 0; head < queue.size() && queue.size() < known.size(); ++head) {
	const int p = queue[head];
	for (int i : {p%stride-1,p%stride}) {
	    for (int j : {p/stride-1,p/stride}) {
		if (i < 0 || j < 0 || i >= w || j >= h)
		    continue;
		const int base = j*stride+i;
		for (int k = 0; k < 4; ++k) {
		    const int q = base+offset[k];
		    if (known[q])
			continue;
		    const int a = base+offset[(k+1)%4], b = base+offset[(k+2)%4], c = base+offset[(k+3)%4];
		    if (known[a] && known[b] && known[c]) {
			if (!s.SetCV(q%stride,q/stride,cv(a)+(cv(c)-cv(b))))
			    return false;
			known[q] = true;
			queue.push_back(q);
		    }
		    break;
		}
	    }
	}
    }
    return queue.size() == known.size();
}

bool
regular_grid(const ON_NurbsSurface &s, const std::vector<int> &owner, double crease)
{
    auto cv = [&](int i, int j) { return ON_3dPoint(s.CV(i,j)); };
    const int w = s.CVCount(0)-1, h = s.CVCount(1)-1;
    ON_3dVector axis = ON_3dVector::ZeroVector;
    for (int i = 0; i < w; ++i)
	for (int j = 0; j < h; ++j)
	    axis += ON_CrossProduct(cv(i+1,j+1)-cv(i,j),cv(i,j+1)-cv(i+1,j));
    if (!axis.Unitize())
	return false;

    // The unnormalized normal is affine over a bilinear cell.
    // Check all corners for regularity, and both ends of each
    // removed boundary for a crease in either grid direction.
    const double threshold = std::cos(crease*DEG2RAD);
    for (int j = 0; j < h; ++j) {
	for (int i = 0; i < w; ++i) {
	    const int k = j*w+i;
	    for (int x : {i,i+1}) {
		for (int y : {j,j+1}) {
		    const auto du = cv(i+1,y)-cv(i,y), dv = cv(x,j+1)-cv(x,j);
		    auto normal = ON_CrossProduct(du,dv);
		    if (!normal.Unitize() || normal*axis <= ON_SQRT_EPSILON)
			return false;
		    if (owner[k] < 0)
			continue;
		    auto smooth = [&](int other, ON_3dVector n) {
			return owner[other] < 0 || owner[other] == owner[k] ||
			    (n.Unitize() && normal*n >= threshold);
		    };
		    if (i && x == i && !smooth(k-1,ON_CrossProduct(cv(i,y)-cv(i-1,y),dv)))
			return false;
		    if (j && y == j && !smooth(k-w,ON_CrossProduct(du,cv(x,j)-cv(x,j-1))))
			return false;
		}
	    }
	}
    }
    return true;
}

// An exterior trim can now run inside the support, and its speed
// can change at grid lines. Check its complete locus against the
// retained 3D spline independently of the surface error budget.
bool
matches_trim(const ON_Brep &b, const ON_BrepTrim &trim, const ON_NurbsSurface &surface,
	const ON_2dPoint &start, const ON_2dPoint &end, double tol)
{
    const int d = EQUAL(start.x,end.x) ? 1 : 0;
    ON_Interval interval(start[d],end[d]);
    const bool reverse = interval.IsDecreasing();
    if (reverse)
	interval.Swap();
    std::unique_ptr<ON_Curve> iso(surface.IsoCurve(d,start[1-d]));
    bool reversed = false;
    return iso && iso->Trim(interval) &&
	brep_curves_coincident(*iso,b.m_E[trim.m_ei],tol,&reversed) &&
	reversed == (reverse != trim.m_bRev3d);
}

bool
matches_rim(const ON_Brep &b, const Replacement &r, const ON_NurbsSurface &surface, double tol)
{
    for (size_t i = 0; i < r.rim.size(); ++i) {
	const auto &curve = r.fit.trims[i];
	if (!matches_trim(b,b.m_T[r.rim[i]],surface,ON_2dPoint(curve.PointAtStart()),
		    ON_2dPoint(curve.PointAtEnd()),tol))
	    return false;
    }
    return true;
}

bool
grid_rim(const ON_Brep &b, const std::vector<Grid> &grids, const std::set<int> &removed,
	Replacement &r)
{
    struct Segment {
	int trim;
	ON_2dPoint start, end;
    };
    std::map<int,Segment> rim;
    for (const auto &g : grids) {
	for (int side = 0; side < 4; ++side) {
	    for (const auto &arc : g.tile.sides[side]) {
		const auto &trim = b.m_T[arc.trim];
		if (removed.count(trim.m_ei))
		    continue;
		const auto &a = arc.interval;
		Segment edge{arc.trim,g.point(side,a.begin),g.point(side,a.end)};
		if (!rim.emplace(trim.m_vi[0],edge).second)
		    return false;
	    }
	}
    }
    if (rim.empty())
	return false;
    r.rim.reserve(rim.size());
    r.fit.trims.reserve(rim.size());
    const int start = rim.begin()->first;
    const auto origin = rim.begin()->second.start;
    auto uv = origin;
    int vertex = start;
    while (!rim.empty()) {
	auto it = rim.find(vertex);
	if (it == rim.end())
	    return false;
	const auto &e = it->second;
	if (uv.DistanceTo(e.start) > ON_ZERO_TOLERANCE)
	    return false;
	uv = e.end;
	const auto &trim = b.m_T[e.trim];
	r.rim.push_back(e.trim);
	r.fit.trims.emplace_back();
	if (!ON_LineCurve(e.start,e.end).GetNurbForm(r.fit.trims.back()))
	    return false;
	vertex = trim.m_vi[1];
	rim.erase(it);
    }
    return vertex == start && uv.DistanceTo(origin) <= ON_ZERO_TOLERANCE;
}

// Develop a connected group into an integer lattice. Only topological
// mates may identify grid lines. A cycle must agree on orientation,
// knot correspondence and both endpoint positions.
struct Seam {
    size_t a, b;
    TangentSide u, v;
};

bool
orient_tiles(const ON_Brep &b, const std::vector<Chart> &charts, const Joins &joins,
	const std::vector<int> &faces, std::vector<Tile> &tiles,
	std::vector<Seam> &seams, std::set<int> &removed)
{
    std::map<int,std::pair<size_t,TangentSide>> seen;
    for (size_t i = 0; i < faces.size(); ++i) {
	for (const auto &arc : charts[faces[i]].arcs) {
	    const int edge = b.m_T[arc.trim].m_ei;
	    const auto item = seen.emplace(edge,std::make_pair(i,arc.interval));
	    if (item.second)
		continue;
	    const auto &mate = item.first->second;
	    const auto it = joins.find(edge);
	    if (i == mate.first || it == joins.end() || it->second.size() != 2 ||
		    !removed.insert(edge).second)
		return false;
	    seams.push_back({mate.first,i,mate.second,arc.interval});
	}
    }
    // Put a spanning tree first. This lets every later tile inherit
    // the frame of an already placed neighbor.
    std::vector<int> turn(faces.size(),-1);
    if (seams.empty())
	return false;
    turn[0] = (seams.front().u.side+3)%4;
    for (size_t k = 0; k+1 < faces.size(); ++k) {
	auto it = std::find_if(seams.begin()+k,seams.end(),[&](const Seam &e) {
	    return (turn[e.a] < 0) != (turn[e.b] < 0);
	});
	if (it == seams.end())
	    return false;
	std::iter_swap(it,seams.begin()+k);
	auto &e = seams[k];
	if (turn[e.a] < 0) {
	    std::swap(e.a,e.b);
	    std::swap(e.u,e.v);
	}
	const int opposite = (e.u.side+4-turn[e.a]+2)%4;
	turn[e.b] = (e.v.side+4-opposite)%4;
    }
    for (auto &e : seams) {
	e.u.side = (e.u.side+4-turn[e.a])%4;
	e.v.side = (e.v.side+4-turn[e.b])%4;
	if ((e.u.side+2)%4 != e.v.side)
	    return false;
    }
    for (size_t i = 0; i < faces.size(); ++i)
	if (!tiles[i].load(charts[faces[i]],turn[i]))
	    return false;
    return true;
}

bool
align_group(std::vector<Tile> &tiles, const std::vector<Seam> &seams, size_t max_spans)
{
    // A new break traverses the entire tile. Propagate it across
    // the opposite seam too. Refuse cyclic rescaling that would
    // keep introducing breaks beyond a simple path through the group.
    for (size_t pass = 0; ; ++pass) {
	bool changed = false;
	for (const auto &e : seams) {
	    auto &a = tiles[e.a], &c = tiles[e.b];
	    if (!align_arc(a,e.u.side,e.u,c,e.v,changed) ||
		    !align_arc(c,e.v.side,e.v,a,e.u,changed))
		return false;
	}
	if (!changed)
	    break;
	size_t count = 0;
	for (const auto &t : tiles)
	    count += size_t(t.spans(0))*t.spans(1);
	if (count > max_spans || pass >= tiles.size())
	    return false;
    }
    return true;
}

bool
place_tiles(const std::vector<Tile> &tiles, const std::vector<Seam> &seams,
	std::vector<Grid> &grids, size_t &shared)
{
    grids.reserve(tiles.size());
    for (const auto &t : tiles)
	grids.emplace_back(t);
    shared = 0;
    for (size_t k = 0; k < seams.size(); ++k) {
	const auto &e = seams[k];
	const auto &a = grids[e.a];
	auto &c = grids[e.b];
	const auto p = a.point(e.u.side,e.u.begin), q = a.point(e.u.side,e.u.end);
	if (k+1 < tiles.size()) {
	    const auto delta = p-c.point(e.v.side,e.v.end);
	    c.x = int(std::round(delta.x));
	    c.y = int(std::round(delta.y));
	}
	if (p.DistanceTo(c.point(e.v.side,e.v.end)) > ON_ZERO_TOLERANCE ||
		q.DistanceTo(c.point(e.v.side,e.v.begin)) > ON_ZERO_TOLERANCE)
	    return false;
	const double length = p.DistanceTo(q);
	if (!(std::round(length) >= 1) || !NEAR_EQUAL(length,std::round(length),ON_ZERO_TOLERANCE))
	    return false;
	shared += size_t(std::round(length));
    }
    int x = 0, y = 0;
    for (const auto &g : grids) {
	x = std::min(x,g.x);
	y = std::min(y,g.y);
    }
    for (auto &g : grids) {
	g.x -= x;
	g.y -= y;
    }
    return true;
}

bool
check_layout(const std::vector<Grid> &grids, int w, int h, size_t shared, std::vector<int> &owner)
{
    for (size_t k = 0; k < grids.size(); ++k) {
	const auto &g = grids[k];
	for (int j = g.y; j < g.y+g.height; ++j)
	    for (int i = g.x; i < g.x+g.width; ++i) {
		int &cell = owner[j*w+i];
		if (cell >= 0)
		    return false;
		cell = int(k);
	    }
    }
    // Every actual mate was aligned. Extra contacts in UV would
    // bridge a cut, and diagonal point contacts would pinch the rim.
    size_t contacts = 0;
    for (int j = 0; j < h; ++j) {
	for (int i = 0; i < w; ++i) {
	    const int k = j*w+i;
	    if (i && j) {
		const bool a = owner[k] >= 0, c = owner[k-w-1] >= 0;
		const bool x = owner[k-1] >= 0, y = owner[k-w] >= 0;
		if (a == c && x == y && a != x)
		    return false;
	    }
	    if (owner[k] < 0)
		continue;
	    if (i && owner[k-1] >= 0 && owner[k-1] != owner[k])
		++contacts;
	    if (j && owner[k-w] >= 0 && owner[k-w] != owner[k])
		++contacts;
	}
    }
    return contacts == shared;
}

// Ranking uses only span counts. Defer the edge coincidence tests until
// a proposal can win, then require matches_rim before replacing any face.
bool
propose_grid(const ON_Brep &b, const std::vector<Chart> &charts, const std::vector<int> &faces,
	const std::vector<double> &bounds, const Joins &joins,
	double budget, double tol, double crease, Replacement &r)
{
    size_t original = 0, controls = 0;
    for (int i : faces) {
	original += charts[i].cells();
	controls += charts[i].controls();
    }
    // Padding and knot alignment together may use at most as many
    // spans as the original active regions. Never compound this cap.
    const size_t max_spans = 2*original;
    std::vector<Tile> tiles(faces.size());
    std::vector<Grid> grids;
    std::set<int> removed;
    size_t shared;
    std::vector<Seam> seams;
    if (!orient_tiles(b,charts,joins,faces,tiles,seams,removed) ||
	    !align_group(tiles,seams,max_spans) || !place_tiles(tiles,seams,grids,shared))
	return false;
    int w = 0, h = 0;
    for (const auto &g : grids) {
	w = std::max(w,g.x+g.width);
	h = std::max(h,g.y+g.height);
    }
    if (size_t(w)*h > max_spans || size_t(w+1)*(h+1) >= controls)
	return false;

    std::vector<int> owner(size_t(w)*h,-1);
    if (!check_layout(grids,w,h,shared,owner))
	return false;
    auto &s = r.fit.surface;
    if (!s.Create(3,false,2,2,w+1,h+1))
	return false;
    for (int d : {0,1})
	for (int k = 0; k < s.KnotCount(d); ++k)
	    if (!s.SetKnot(d,k,k))
		return false;
    for (const auto &g : grids)
	if (!g.copy(s))
	    return false;
    if (!extend_grid(s,owner) || !s.IsValid())
	return false;

    // Verify against each original net after all shared controls
    // have been written. No intermediate fit resets the allowance.
    for (size_t i = 0; i < grids.size(); ++i) {
	const auto &a = charts[faces[i]];
	const Frame frame(a,a,tol);
	const double limit = std::min(tol,budget-bounds[faces[i]])-frame.guard;
	if (!(limit > 0) || !grids[i].within(s,limit))
	    return false;
    }
    if (!regular_grid(s,owner,crease) || !grid_rim(b,grids,removed,r))
	return false;
    // within() allows a grid point to use up to the sewing
    // tolerance, including roundoff. Reserve that amount before
    // smoothing and exclude all unused corners from the fit.
    r.grid_bounds.reserve(owner.size());
    for (int k : owner)
	r.grid_bounds.push_back(k < 0 ? -1.0 : std::min(budget,bounds[faces[k]]+tol));
    r.padding = std::count(owner.begin(),owner.end(),-1);
    r.faces = faces;
    return true;
}

bool
replace(ON_Brep &b, const Replacement &r)
{
    if (r.rim.size() != r.fit.trims.size())
	return false;
    const int si = b.AddSurface(r.fit.surface.DuplicateSurface());
    if (si < 0)
	return false;
    auto &loop = b.NewLoop(ON_BrepLoop::outer, b.NewFace(si));
    for (size_t i = 0; i < r.rim.size(); ++i) {
	const auto &trim = b.m_T[r.rim[i]];
	const int ci = b.AddTrimCurve(r.fit.trims[i].DuplicateCurve());
	if (ci < 0)
	    return false;
	b.NewTrim(b.m_E[trim.m_ei], trim.m_bRev3d, loop, ci);
    }
    for (int fi : r.faces)
	b.DeleteFace(b.m_F[fi], true);
    return true;
}

// A directional solve can remove degree elevation on a large grid
// without factoring a full tensor system. Keep the original UV map and
// restrict the entire change to the smaller of the two allowances.
bool
compact_grid(Chart &c, double prior, double budget, double tol)
{
    const Frame frame(c, c, tol);
    const double limit = std::min(frame.sewing, budget-prior-frame.guard);
    if (!(limit > 0))
	return false;
    ON_NurbsSurface local(*c.s), result;
    double bound;
    if (!local.Translate(-frame.shift) ||
	    !on_fit::reduce_bicubic_region(local, std::vector<double>(c.cells(), 0.0), limit, result, bound) ||
	    !result.Translate(frame.shift))
	return false;
    *c.s = result;
    return true;
}

size_t
control_count(const ON_Brep &b)
{
    size_t count = 0;
    for (int i = 0; i < b.m_F.Count(); ++i) {
	const auto *s = ON_NurbsSurface::Cast(b.m_F[i].SurfaceOf());
	if (!s)
	    return std::numeric_limits<size_t>::max();
	count += size_t(s->CVCount(0))*s->CVCount(1);
    }
    return count;
}

enum class Merge { None, Tensor, Trimmed, Group, Routed };

double
grid_cost(const Replacement &r, const std::vector<Chart> &charts)
{
    size_t cells = 0;
    for (int f : r.faces)
	cells += charts[f].cells();
    const auto &s = r.fit.surface;
    return double(s.CVCount(0)-1)*(s.CVCount(1)-1)/cells;
}

// Grow disjoint neighbors per round. Rebuild every proposal from
// source charts so joining two trimmed supports never incorporates
// their old padding or charges a new approximation allowance.
void
grow_grids(const ON_Brep &b, std::vector<Chart> &charts, const Joins &joins,
	const std::vector<double> &bounds, double budget, double tol, double crease,
	size_t first, std::vector<Replacement> &replacements)
{
    // Bound knot propagation and rejected work locally, even on
    // arbitrarily large connected meshes.
    std::vector<bool> changed(charts.size(),true);
    for (;;) {
	std::vector<int> group(charts.size(),-1);
	for (size_t i = first; i < replacements.size(); ++i)
	    for (int f : replacements[i].faces)
		group[f] = int(i);

	std::set<std::pair<int,int>> tried;
	std::multimap<double,Replacement> candidates;
	for (const auto &item : joins) {
	    const auto &pair = item.second;
	    if (pair.size() != 2)
		continue;
	    const int i = pair[0].face, j = pair[1].face;
	    if ((!changed[i] && !changed[j]) || group[i] == group[j] || charts[i].planar || charts[j].planar ||
		    (group[i] < 0 && charts[i].replaced) || (group[j] < 0 && charts[j].replaced))
		continue;
	    const int a = group[i] < 0 ? i : replacements[group[i]].faces.front();
	    const int c = group[j] < 0 ? j : replacements[group[j]].faces.front();
	    if (!tried.insert(std::minmax(a,c)).second)
		continue;
	    std::vector<int> faces;
	    for (int f : {i,j}) {
		if (group[f] < 0) {
		    faces.push_back(f);
		} else {
		    const auto &part = replacements[group[f]].faces;
		    faces.insert(faces.end(),part.begin(),part.end());
		}
	    }
	    if (faces.size() > max_charts)
		continue;
	    Replacement r;
	    if (propose_grid(b,charts,faces,bounds,joins,budget,tol,crease,r))
		candidates.emplace(grid_cost(r,charts),std::move(r));
	}
	if (candidates.empty())
	    return;
	std::fill(changed.begin(),changed.end(),false);
	for (auto &entry : candidates) {
	    auto &r = entry.second;
	    if (std::any_of(r.faces.begin(),r.faces.end(),[&](int f) { return changed[f]; }) ||
		    !matches_rim(b,r,r.fit.surface,tol))
		continue;
	    for (int f : r.faces) {
		changed[f] = true;
		charts[f].replaced = true;
		if (group[f] >= 0)
		    replacements[group[f]].faces.clear();
	    }
	    replacements.push_back(std::move(r));
	}
	replacements.erase(std::remove_if(replacements.begin()+first,replacements.end(),
		    [](const Replacement &r) { return r.faces.empty(); }),replacements.end());
    }
}

void
merge_charts(const ON_Brep &b, std::vector<Chart> &charts, const Joins &joins,
	const std::vector<double> &bounds, double budget, double tol, double crease,
	Merge mode, std::vector<Replacement> &replacements)
{
    // Keep existing tensor reductions first. Among remaining partial
    // joins prefer the fewest extra spans per original span so a
    // badly padded rectangle cannot preempt a compact neighbor.
    std::set<std::pair<int,int>> tried;
    std::multimap<double,Replacement> candidates;
    auto accept = [&](Replacement &r) {
	for (int f : r.faces)
	    charts[f].replaced = true;
	replacements.push_back(std::move(r));
    };
    for (const auto &item : joins) {
	const auto &pair = item.second;
	if (pair.size() != 2)
	    continue;
	const int i = pair[0].face, j = pair[1].face;
	const auto &a = charts[i], &c = charts[j];
	if (i == j || a.planar || c.planar || a.replaced || c.replaced || !tried.emplace(i,j).second)
	    continue;
	Replacement r;
	if (merge_strip(b,charts,pair[0],pair[1],bounds,joins,budget,tol,r)) {
	    accept(r);
	    continue;
	}
	r = Replacement{};
	if (merge_pair(b,charts,i,j,bounds,joins,budget,tol,r)) {
	    accept(r);
	    continue;
	}
	if (mode == Merge::Tensor)
	    continue;
	r = Replacement{};
	if (propose_grid(b,charts,{i,j},bounds,joins,budget,tol,crease,r))
	    candidates.emplace(grid_cost(r,charts),std::move(r));
    }
    const size_t first = replacements.size();
    for (auto &entry : candidates) {
	auto &r = entry.second;
	if (!charts[r.faces[0]].replaced && !charts[r.faces[1]].replaced &&
		matches_rim(b,r,r.fit.surface,tol))
	    accept(r);
    }
    if (mode == Merge::Group && first < replacements.size())
	grow_grids(b,charts,joins,bounds,budget,tol,crease,first,replacements);
}

// Fit only the winning layouts. The original edge objects and
// parameter-space trims remain in place, even along internal knots.
bool
smooth_grid(const ON_Brep &b, const std::vector<Chart> &charts, Replacement &r,
	double budget, double tolerance, bool remove_knots)
{
    if (r.grid_bounds.empty())
	return false;
    size_t controls = 0;
    for (int f : r.faces)
	controls += charts[f].controls();
    ON_NurbsSurface trial;
    if (!on_fit::smooth_trimmed_grid(r.fit.surface,r.grid_bounds,budget,controls,trial,remove_knots) ||
	    !matches_rim(b,r,trial,tolerance))
	return false;
    r.fit.surface = std::move(trial);
    return true;
}

// Compare the old and new common cut at matched points on the original
// 3D edges. The caller also checks the completed shell, including the
// outside neighbors whose inward derivatives may change in either fit.
bool
cut_score(const ON_Brep &b, const Replacement &a, const Replacement &c,
	double tol, brep_seam_score &score)
{
    std::map<int,Trace> first;
    for (const auto *r : {&a,&c}) {
	const auto &s = r->fit.surface;
	score.controls += size_t(s.CVCount(0))*s.CVCount(1);
	for (size_t i = 0; i < r->rim.size(); ++i) {
	    const auto &t = b.m_T[r->rim[i]];
	    Trace trace(t);
	    trace.face = &s;
	    trace.uv = &r->fit.trims[i];
	    if (r == &a) {
		first.emplace(t.m_ei, trace);
		continue;
	    }
	    const auto it = first.find(t.m_ei);
	    double arc;
	    if (it != first.end() &&
		    !sample_edge(b.m_E[t.m_ei], &it->second, &trace, tol, score, arc))
		return false;
	}
    }
    return score.length > 0;
}

// Score both ends of a changed cut together, including incident
// boundaries of faces outside the pair. Exempt open sheet rims.
void
route_junctions(const ON_Brep &b, const std::vector<bool> &active,
	const std::set<int> &toggle, brep_seam_score &before, brep_seam_score &after)
{
    std::set<int> vertices;
    for (int e : toggle)
	for (int end : {0,1})
	    vertices.insert(b.m_E[e].m_vi[end]);
    for (int v : vertices) {
	const auto &edges = b.m_V[v].m_ei;
	std::vector<ON_3dVector> old_rays, new_rays;
	bool rim = false;
	for (int k = 0; k < edges.Count(); ++k) {
	    const int e = edges[k];
	    const auto &edge = b.m_E[e];
	    if (edge.m_ti.Count() == 1) {
		rim = true;
		break;
	    }
	    const auto ray = edge.m_vi[0] == v ?
		edge.TangentAt(edge.Domain().Min()) : -edge.TangentAt(edge.Domain().Max());
	    if (active[e])
		old_rays.push_back(ray);
	    if (active[e] != bool(toggle.count(e)))
		new_rays.push_back(ray);
	}
	if (!rim) {
	    before.junction(old_rays);
	    after.junction(new_rays);
	}
    }
}

struct RouteMove {
    int from, to;
    std::vector<int> tiles;
};

// Rank by removed ends and bends, then by saved chord length. The
// finished shell comparison uses the fitted splines.
using RouteMoves = std::multimap<std::pair<size_t,double>,RouteMove,std::greater<>>;

RouteMoves
route_moves(const ON_Brep &b, const std::vector<Chart> &charts, const Joins &joins,
	const std::vector<Replacement> &groups, double tol)
{
    RouteMoves moves;
    // Both groups must remain nontrivial. This keeps the same set
    // of charts in the independent tangent and degree solves.
    if (groups.size() < 2 || std::none_of(groups.begin(),groups.end(),
		[](const Replacement &r) { return r.faces.size() > 2; }))
	return moves;
    std::vector<int> owner(charts.size(),-1);
    for (size_t i = 0; i < groups.size(); ++i)
	for (int f : groups[i].faces)
	    owner[f] = int(i);
    std::vector<bool> active(b.m_E.Count(),true);
    std::vector<double> perimeter(groups.size());
    std::vector<std::map<int,int>> neighbors(charts.size());
    auto chord = [&](int e) {
	const auto &edge = b.m_E[e];
	return edge.PointAtStart().DistanceTo(edge.PointAtEnd());
    };
    for (const auto &item : joins) {
	const auto &arcs = item.second;
	if (arcs.size() != 2)
	    continue;
	const int i = arcs[0].face, j = arcs[1].face;
	if (owner[i] < 0 || owner[j] < 0)
	    continue;
	active[item.first] = owner[i] != owner[j];
	neighbors[i][item.first] = j;
	neighbors[j][item.first] = i;
    }
    for (size_t i = 0; i < groups.size(); ++i)
	for (int t : groups[i].rim)
	    perimeter[i] += chord(b.m_T[t].m_ei);

    auto propose = [&](int from, int to, const std::vector<int> &tiles) {
	if (groups[from].faces.size() < tiles.size()+2 ||
		groups[to].faces.size()+tiles.size() > max_charts)
	    return;
	double left = perimeter[from], right = perimeter[to];
	std::set<int> toggle;
	for (int f : tiles) {
	    for (const auto &arc : charts[f].arcs) {
		const int e = b.m_T[arc.trim].m_ei;
		const auto it = neighbors[f].find(e);
		const int other = it == neighbors[f].end() ? -1 : it->second;
		if (std::find(tiles.begin(),tiles.end(),other) != tiles.end())
		    continue;
		const int group = other < 0 ? -1 : owner[other];
		if (group == from || group == to)
		    toggle.insert(e);
		const double d = chord(e);
		left += group == from ? d : -d;
		right += group == to ? -d : d;
	    }
	}
	const double saved = perimeter[from]+perimeter[to]-left-right;
	if (saved < -tol || std::hypot(left,right) > std::hypot(perimeter[from],perimeter[to])+tol)
	    return;
	brep_seam_score old_cut, new_cut;
	route_junctions(b,active,toggle,old_cut,new_cut);
	if (new_cut.bends > old_cut.bends || new_cut.ends > old_cut.ends)
	    return;
	const size_t gain = old_cut.bends-new_cut.bends + old_cut.ends-new_cut.ends;
	if (gain)
	    moves.emplace(std::make_pair(gain,saved),RouteMove{from,to,tiles});
    };
    for (size_t i = 0; i < groups.size(); ++i) {
	if (groups[i].faces.size() < 3)
	    continue;
	std::set<std::tuple<int,int,int>> tried;
	for (int f : groups[i].faces) {
	    for (const auto &item : neighbors[f]) {
		const int to = owner[item.second];
		if (to == int(i) || !tried.emplace(to,f,-1).second)
		    continue;
		propose(int(i),to,{f});
		for (const auto &adj : neighbors[f]) {
		    const int j = adj.second;
		    if (owner[j] == int(i) && tried.emplace(to,std::min(f,j),std::max(f,j)).second)
			propose(int(i),to,{f,j});
		}
	    }
	}
    }

    return moves;
}

size_t
route_groups(const ON_Brep &b, const std::vector<Chart> &charts, const Joins &joins,
	const std::vector<double> &bounds, double budget, double tol, const brep_refine_options &opt,
	const RouteMoves &moves, std::vector<Replacement> &groups)
{
    std::vector<bool> used(groups.size());
    size_t count = 0;
    for (const auto &entry : moves) {
	const auto &m = entry.second;
	if (used[m.from] || used[m.to])
	    continue;
	auto &a = groups[m.from], &c = groups[m.to];
	std::vector<int> left, right = c.faces;
	for (int f : a.faces) {
	    const bool moved = std::find(m.tiles.begin(),m.tiles.end(),f) != m.tiles.end();
	    (moved ? right : left).push_back(f);
	}
	// Always fit from the original control nets and their individual
	// remaining budgets. Never fit to the already smoothed supports.
	Replacement l, r;
	if (!propose_grid(b,charts,left,bounds,joins,budget,tol,opt.crease,l) ||
		!propose_grid(b,charts,right,bounds,joins,budget,tol,opt.crease,r) ||
		!matches_rim(b,l,l.fit.surface,tol) || !matches_rim(b,r,r.fit.surface,tol))
	    continue;
	if (opt.smooth) {
	    smooth_grid(b,charts,l,budget,tol,!opt.keep_knots);
	    smooth_grid(b,charts,r,budget,tol,!opt.keep_knots);
	}
	brep_seam_score before, after;
	if (!cut_score(b,l,r,tol,after) || !cut_score(b,a,c,tol,before) ||
		after.controls > before.controls || after.length > before.length+tol ||
		after.integral > before.integral+tol || after.obtuse_length > before.obtuse_length+tol)
	    continue;
	a = std::move(l);
	c = std::move(r);
	used[m.from] = used[m.to] = true;
	++count;
    }
    return count;
}

size_t
smooth_joins(const ON_Brep &b, std::vector<Chart> &charts, const Joins &joins,
	std::vector<double> &bounds, double budget, double tolerance, double crease)
{
    size_t smoothed = 0;
    for (const auto &item : joins) {
	const auto &pair = item.second;
	if (pair.size() != 2)
	    continue;
	const int i = pair[0].face, j = pair[1].face;
	auto &a = charts[i], &c = charts[j];
	if (i == j || a.planar || c.planar || a.replaced || c.replaced ||
		b.m_F[i].m_bRev != b.m_F[j].m_bRev)
	    continue;
	double sewing = crease > 0 ? std::max(tolerance,b.m_E[item.first].m_tolerance) : tolerance;
	// Standalone ribbons move disjoint controls. The grid solve
	// pinned these rows, and a midpoint insertion preserves that
	// constraint. The largest control displacement bounds the sum
	// of all edits by convexity. Conversion retains its prior bounds.
	const double start_a = crease > 0 ? a.guard : bounds[i];
	const double start_b = crease > 0 ? c.guard : bounds[j];
	double left = start_a, right = start_b;
	if (on_fit::fit_joint_tangents(*a.s,pair[0].interval,left,
		    *c.s,pair[1].interval,right,budget,sewing,crease)) {
	    ++smoothed;
	    a.smoothed |= left > start_a;
	    c.smoothed |= right > start_b;
	    bounds[i] = std::max(bounds[i],left);
	    bounds[j] = std::max(bounds[j],right);
	}
    }
    return smoothed;
}


// Meet all smooth neighbors of each chart in one solve. Omitting
// a sharp or unsupported interval locks its entire basis support.
size_t
smooth_rows(std::vector<Chart> &charts, const Joins &joins,
	std::vector<double> &bounds, double budget, double tolerance,
	std::vector<on_fit::TangentArcs> &arcs)
{
    arcs.resize(charts.size());
    for (const auto &item : joins) {
	const auto &pair = item.second;
	if (pair.size() != 2 || pair[0].face == pair[1].face)
	    continue;
	const auto &a = charts[pair[0].face], &b = charts[pair[1].face];
	if (a.planar || b.planar || a.replaced || b.replaced)
	    continue;
	for (int k : {0,1}) {
	    const auto &left = pair[k], &right = pair[1-k];
	    arcs[left.face].push_back({left.interval,right.interval,charts[right.face].s});
	}
    }
    std::vector<on_fit::TangentMoves> moves(charts.size());
    for (size_t i = 0; i < charts.size(); ++i)
	if (!arcs[i].empty() && bounds[i] < budget &&
		!on_fit::tangent_rows(*charts[i].s,arcs[i],0,moves[i]))
	    moves[i].clear();
    size_t changed = 0;
    for (size_t i = 0; i < charts.size(); ++i) {
	auto &c = charts[i];
	if (!moves[i].empty() &&
		on_fit::fit_chart_tangents(*c.s,arcs[i],moves[i],bounds[i],budget,tolerance))
	    ++changed;
    }
    return changed;
}

// The candidate owns every modified surface. Failed attempts leave
// both the source chart network and the simplified baseline intact.
bool
refine(ON_Brep &out, const ON_Brep &source, const std::vector<brep_patch> &patches,
	const std::vector<bool> &sharp, std::vector<double> bounds,
	const brep_refine_options &opt, double budget, double tolerance, Merge merge,
	bu_vls *log, ON_Brep *reduced)
{
    ON_Brep b(source);
    std::vector<Chart> charts(patches.size());
    Joins joins;
    if (!index_charts(b, patches, sharp, tolerance, charts, joins))
	return false;

    std::vector<Replacement> replacements;
    if (merge != Merge::None)
	merge_charts(b, charts, joins, bounds, budget, tolerance, opt.crease,
		merge == Merge::Routed ? Merge::Group : merge, replacements);
    RouteMoves moves;
    if (merge == Merge::Routed) {
	moves = route_moves(b,charts,joins,replacements,tolerance);
	if (moves.empty())
	    return false;
    }
    const size_t unions = replacements.size();
    size_t grids = 0, irregular = 0, rows = 0;
    if (opt.smooth)
	for (auto &r : replacements)
	    smooth_grid(b,charts,r,budget,tolerance,!opt.keep_knots);
    if (!moves.empty()) {
	const size_t routed = route_groups(b,charts,joins,bounds,budget,tolerance,opt,moves,replacements);
	if (!routed)
	    return false;
	bu_vls_printf(log,"Rerouted chart boundaries: %zu\n",routed);
    }
    size_t merged = 0, groups = 0, largest = 0, padding = 0;
    for (const auto &r : replacements) {
	merged += r.faces.size()-1;
	if (!r.grid_bounds.empty() && (r.fit.surface.Degree(0) > 1 || r.fit.surface.Degree(1) > 1)) {
	    ++grids;
	    if (r.padding)
		++irregular;
	}
	if (r.faces.size() > 2) {
	    ++groups;
	    padding += r.padding;
	}
	largest = std::max(largest,r.faces.size());
    }
    const size_t smoothed = opt.smooth ? smooth_joins(b,charts,joins,bounds,budget,tolerance,0) : 0;
    size_t compacted = 0;
    if (opt.tensor) {
	for (int i = 0; i < b.m_F.Count(); ++i) {
	    auto &c = charts[i];
	    // Preserve the tangent improvement for the rest of this pass.
	    if (c.planar || c.replaced || c.smoothed)
		continue;
	    if (c.cells() > max_cells) {
		if (compact_grid(c, bounds[i], budget, tolerance)) {
		    c.replaced = true;
		    ++compacted;
		}
		continue;
	    }
	    Replacement r;
	    if (reduce_chart(c, i, bounds[i], budget, tolerance, r)) {
		c.replaced = true;
		replacements.push_back(std::move(r));
	    }
	}
    }

    // Preserve knot reduction opportunities. The old trim intervals
    // and budgets remain authoritative only for unreplaced charts.
    std::vector<on_fit::TangentArcs> arcs;
    if (opt.smooth)
	rows = smooth_rows(charts,joins,bounds,budget,tolerance,arcs);
    auto finish = [&](ON_Brep &candidate) {
	for (const auto &r : replacements)
	    if (!replace(candidate, r))
		return false;
	if (!replacements.empty() && !candidate.Compact())
	    return false;
	candidate.DestroyRuntimeCache();
	candidate.SetTrimTypeFlags();
	candidate.SetTrimIsoFlags();
	candidate.SetTrimTolerances(false);
	candidate.SetTrimBoundingBoxes(false);
	bool oriented = false, open = false;
	if (!brep_set_edge_endpoint_tolerances(candidate, tolerance) ||
		!candidate.IsValid() || !candidate.IsValidTopology() || !candidate.IsValidGeometry() ||
		!candidate.IsValidTolerancesAndFlags() || !candidate.IsManifold(&oriented, &open) ||
		!oriented || open == out.IsSolid() || candidate.IsSolid() != out.IsSolid())
	    return false;
	if (on_fit::simplify_valid_planar_patches(candidate, tolerance) < 0 ||
		candidate.m_F.Count() > out.m_F.Count() || control_count(candidate) > control_count(out))
	    return false;
	return true;
    };

    if (!replacements.empty() || compacted || smoothed || rows) {
	// Work in assembly order while the per-face bounds and the
	// tangent intervals still refer to the original charts.
	std::unique_ptr<ON_Brep> smaller;
	if (reduced && opt.tensor && opt.smooth && !opt.keep_knots) {
	    for (int i = 0; i < b.m_F.Count(); ++i) {
		const auto &c = charts[i];
		if (c.planar || c.replaced || c.cells() < 2)
		    continue;
		ON_NurbsSurface trial;
		if (!on_fit::reduce_tangent_grid(*c.s,arcs[i],bounds[i],budget,tolerance,trial))
		    continue;
		if (!smaller)
		    smaller = std::make_unique<ON_Brep>(b);
		auto *support = ON_NurbsSurface::Cast(smaller->m_S[smaller->m_F[i].m_si]);
		if (support)
		    *support = std::move(trial);
	    }
	}
	if (!finish(b))
	    return false;
	if (smaller && finish(*smaller) && smaller->m_F.Count() == b.m_F.Count() &&
		control_count(*smaller) < control_count(b))
	    *reduced = *smaller;
	out = b;
    }
    bu_vls_printf(log, "Refinement: %zu merged, %zu reduced, %zu smoothed\n",
	    merged, replacements.size()-unions+compacted, smoothed);
    if (rows)
	bu_vls_printf(log, "Joint derivative fitting: %zu charts\n", rows);
    if (grids)
	bu_vls_printf(log, "Higher-order grids: %zu, %zu irregular\n", grids, irregular);
    if (groups)
	bu_vls_printf(log, "Multi-chart groups: %zu, largest %zu, %zu unused spans\n", groups, largest, padding);
    return true;
}

bool
refinement_ready(ON_Brep &out, const std::vector<brep_patch> &patches,
	const std::vector<double> &bounds, double budget, double tolerance, bu_vls *log, ON_Brep *reduced)
{
    if (reduced == &out)
	return false;
    if (reduced)
	reduced->Destroy();
    if (!log || bounds.size() != patches.size() || patches.size() != size_t(out.m_F.Count()) ||
	    !(budget > 0 && tolerance > 0) || !out.IsValid())
	return false;
    for (double bound : bounds)
	if (!(bound >= 0 && bound <= budget))
	    return false;
    return true;
}

} // namespace

bool
brep_route_shell(ON_Brep &out, const std::vector<brep_patch> &patches,
	const std::vector<bool> &sharp, const std::vector<double> &bounds,
	const brep_refine_options &opt, double budget, double tolerance, bu_vls *log, ON_Brep *reduced)
{
    if (!refinement_ready(out,patches,bounds,budget,tolerance,log,reduced) || !opt.tensor)
	return false;
    // refine takes its own working copy before touching the output.
    return refine(out,out,patches,sharp,bounds,opt,budget,tolerance,Merge::Routed,log,reduced);
}

void
brep_refine_shell(ON_Brep &out, const std::vector<brep_patch> &patches,
	const std::vector<bool> &sharp, const std::vector<double> &bounds,
	const brep_refine_options &opt, double budget, double tolerance, bu_vls *log)
{
    brep_refine_shell(out,patches,sharp,bounds,opt,budget,tolerance,log,nullptr);
}

void
brep_refine_shell(ON_Brep &out, const std::vector<brep_patch> &patches,
	const std::vector<bool> &sharp, const std::vector<double> &bounds,
	const brep_refine_options &opt, double budget, double tolerance, bu_vls *log, ON_Brep *reduced)
{
    if (!refinement_ready(out,patches,bounds,budget,tolerance,log,reduced))
	return;
    // Compare like with like. Reordering faces during compaction can
    // change which planar neighborhoods simplify successfully.
    const ON_Brep source(out);
    if (on_fit::simplify_valid_planar_patches(out, tolerance) < 0)
	bu_vls_printf(log, "Kept original planar patches\n");
    auto attempt = [&](Merge mode) {
	return refine(out, source, patches, sharp, bounds, opt, budget, tolerance, mode, log, reduced);
    };
    // Retry from the original shell so rejected groups cannot
    // invalidate smaller unions that passed on their own.
    if (opt.tensor && (attempt(Merge::Group) ||
		attempt(Merge::Trimmed) || attempt(Merge::Tensor)))
	return;
    if (!attempt(Merge::None))
	bu_vls_printf(log, "Kept original charts (refinement rejected)\n");
}


namespace {

// Only lattice-aligned trims can be represented by whole active cells.
// A ray through a cell center never meets a corner, including at a hole
// or a T-junction where a straight side has been split into several arcs.
bool
grid_mask(const ON_BrepFace &face, const ON_NurbsSurface &s,
	std::vector<double> &mask, std::vector<Arc> &rim)
{
    std::vector<double> knots[2];
    for (int d : {0,1}) {
	knots[d].resize(s.SpanCount(d)+1);
	if (!s.GetSpanVector(d,knots[d].data()))
	    return false;
    }
    const int w = s.SpanCount(0), h = s.SpanCount(1);
    mask.assign(size_t(w)*h,0);
    bool natural = face.LoopCount() == 1;
    for (int l = 0; l < face.LoopCount(); ++l) {
	const auto *loop = face.Loop(l);
	for (int j = 0; j < loop->TrimCount(); ++j) {
	    const auto *trim = loop->Trim(j);
	    if (!trim->IsLinear() || !trim->Edge())
		return false;
	    const ON_2dPoint a(trim->PointAtStart()), b(trim->PointAtEnd());
	    const int d = EQUAL(a.x,b.x) ? 1 : 0;
	    const int fixed = 1-d;
	    const auto &lines = knots[fixed];
	    const auto line = std::lower_bound(lines.begin(),lines.end(),a[fixed]);
	    if (!EQUAL(a[fixed],b[fixed]) || line == lines.end() || !EQUAL(*line,a[fixed]))
		return false;
	    const int index = int(line-lines.begin());
	    if (d && index < w) {
		for (int k = 0; k < h; ++k) {
		    double y = (knots[1][k]+knots[1][k+1])*0.5;
		    if ((a.y > y) != (b.y > y)) {
			double &toggle = mask[k*w+index];
			toggle = 1-toggle;
		    }
		}
	    }

	    bool high = line+1 == lines.end();
	    if (index && !high)
		natural = false;
	    if (natural) {
		int side = d ? (high ? 1 : 3) : (high ? 2 : 0);
		auto fraction = [&](double x) {
		    double t = s.Domain(d).NormalizedParameterAt(x);
		    return side < 2 ? t : 1-t;
		};
		rim.push_back({face.m_face_index,trim->m_trim_index,
			{side,fraction(a[d]),fraction(b[d])}});
	    }
	}
    }
    if (!natural)
	rim.clear();
    for (int j = 0; j < h; ++j) {
	bool inside = false;
	for (int i = 0; i < w; ++i) {
	    double &cell = mask[j*w+i];
	    if (cell > 0)
		inside = !inside;
	    cell = inside ? 0 : -1;
	}
    }
    return true;
}


// Restrict the editable net to independent polynomial Bezier spans.
// Splitting an existing smooth knot could introduce a new tangent break.
bool
cubic_panels(ON_NurbsSurface &s)
{
    if (s.IsRational() || s.Dimension() != 3 || s.IsPlanar())
	return false;
    for (int d : {0,1}) {
	if (!s.IsClamped(d) || s.Degree(d) > degree ||
		s.CVCount(d)-1 != s.Degree(d)*s.SpanCount(d))
	    return false;
    }
    // The sparse solver uses signed indices. Count both directions
    // of the tangent and bending equations on the prepared grid.
    constexpr size_t tangent = 2*(degree+1)*3*(degree+1)*3;
    constexpr size_t bending = 2*(degree-1)*(degree+1)*3*3;
    const size_t cells = size_t(std::max(2,s.SpanCount(0)))*std::max(2,s.SpanCount(1));
    if (cells > size_t(std::numeric_limits<int>::max())/(tangent+bending))
	return false;
    for (int d : {0,1})
	if (s.Degree(d) < degree && !s.IncreaseDegree(d,degree))
	    return false;
    return s.IsValid();
}


bool
insert_midpoints(ON_NurbsSurface &s, int multiplicity)
{
    for (int d : {0,1}) {
	int spans = s.SpanCount(d);
	if (multiplicity == degree && spans > 1)
	    continue;
	for (int i = spans-1; i >= 0; --i) {
	    double mid = (s.Knot(d,i*degree)+s.Knot(d,(i+1)*degree))*0.5;
	    if (!s.InsertKnot(d,mid,multiplicity))
		return false;
	}
	if (s.CVCount(d) != (degree+multiplicity)*spans+1)
	    return false;
    }
    return true;
}


} // namespace


bool
brep_smooth(ON_Brep &brep, double limit, double crease, brep_smooth_result &result)
{
    result = {};
    if (!ON_IsValid(limit) || !(limit > 0) || !(crease > 0 && crease <= 90) ||
	    !brep.IsValid() || !brep.m_F.Count())
	return false;
    ON_Brep model(brep);
    const double chord = 2*std::sin(0.5*crease*DEG2RAD);
    std::vector<int> uses(model.m_S.Count());
    for (int i = 0; i < model.m_F.Count(); ++i)
	++uses[model.m_F[i].m_si];

    const size_t count = model.m_F.Count();
    std::vector<Chart> charts(count);
    std::vector<double> bounds(count);
    std::vector<ON_NurbsSurface> candidates(count);
    Joins joins;
    brep_smooth_result report;
    for (int i = 0; i < model.m_F.Count(); ++i) {
	auto &face = model.m_F[i];
	auto *surface = ON_NurbsSurface::Cast(model.m_S[face.m_si]);
	if (!surface || uses[face.m_si] != 1 || face.ProxySurfaceIsTransposed())
	    continue;
	auto &s = candidates[i];
	s = *surface;
	if (!cubic_panels(s))
	    continue;

	// A one-cell-wide strip needs a transverse degree of freedom
	// because the outer two rows on either side stay fixed.
	const bool multi = s.SpanCount(0) > 1 || s.SpanCount(1) > 1;
	auto &c = charts[i];
	std::vector<double> mask;
	if ((multi && !insert_midpoints(s,degree)) || !grid_mask(face,s,mask,c.arcs))
	    continue;

	// Degree elevation and knot insertion preserve the polynomial.
	// Reserve coordinate roundoff separately for each stage.
	const ON_BoundingBox box = s.BoundingBox();
	const double guard = on_fit::projection_roundoff *
	    std::max(box.m_min.MaximumCoordinate(),box.m_max.MaximumCoordinate());
	c.guard = 2*guard;
	if (!(limit > c.guard))
	    continue;
	double cost = 0;
	if (multi && on_fit::smooth_knot_grid(s,mask,limit-c.guard,chord,cost)) {
	    *surface = s;
	    bounds[i] = guard+cost;
	    ++report.interiors;
	    report.bound = std::max(report.bound,bounds[i]);
	} else {
	    // A rejected strip fit must not leave a redundant center knot.
	    if (multi && (surface->SpanCount(0) == 1 || surface->SpanCount(1) == 1)) {
		s = *surface;
		if (!cubic_panels(s))
		    continue;
	    }
	    bounds[i] = guard;
	}

	// The ribbon solver operates on natural sides only. A simple
	// midpoint gives each span one independent interior basis function
	// vanishing to first order on all neighboring knot traces.
	if (c.arcs.empty() || !insert_midpoints(s,1))
	    continue;
	bounds[i] += guard;
	c.s = &s;
	for (const auto &arc : c.arcs) {
	    const auto &trim = model.m_T[arc.trim];
	    if (trim.Edge()->m_ti.Count() == 2)
		joins[trim.m_ei].push_back(arc);
	}
    }

    report.joints = smooth_joins(model,charts,joins,bounds,limit,ON_ZERO_TOLERANCE,chord);
    for (int i = 0; i < model.m_F.Count(); ++i) {
	if (!charts[i].smoothed)
	    continue;
	*ON_NurbsSurface::Cast(model.m_S[model.m_F[i].m_si]) = std::move(candidates[i]);
	report.bound = std::max(report.bound,bounds[i]);
    }
    if (!report.interiors && !report.joints)
	return true;

    model.DestroyRuntimeCache();
    bool oriented = false, open = false, was_oriented = false, was_open = false;
    const bool manifold = brep.IsManifold(&was_oriented,&was_open);
    if (!(report.bound <= limit) || !model.IsValid() || !model.IsValidTopology() ||
	    !model.IsValidGeometry() || !model.IsValidTolerancesAndFlags() ||
	    model.IsManifold(&oriented,&open) != manifold ||
	    (manifold && (oriented != was_oriented || open != was_open)) ||
	    model.IsSolid() != brep.IsSolid())
	return false;
    brep = model;
    result = report;
    return true;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// End:
// ex: shiftwidth=4 tabstop=8
