/*                  R E G I O N _ J O I N . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
/** @file region_join.cpp
 * Conforming polynomial boundary and transition fits.
 */
#include "common.h"
#include "./refine_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <utility>
#include <vector>

#include <Mathematics/DistTriangle3Triangle3.h>

namespace on_fit {
namespace {

using Point = ON_3dPoint;
using Vec = ON_3dVector;
using UV = ON_2dPoint;
using Tri = std::array<int,3>;
using Key = std::pair<int,int>;
using Map = TriangleRestriction;
constexpr int degree = Map::total_degree;
constexpr int order = degree+1;
using Trace = std::array<Vec,order>;

int
side_index(int side, int k)
{
    switch (side) {
	case 0: return Map::index(k,0);
	case 1: return Map::index(degree-k,k);
	default: return Map::index(0,degree-k);
    }
}


// Store corrections relative to the original affine triangle. Thus
// the feasible set includes zero for every degree of freedom.
struct Node {
    Vec delta = Vec::ZeroVector;
    int index = -1;
    bool assigned = false;
    bool fixed = false;
    std::vector<int> incident;
};

struct Side {
    int face = -1;
    int slot = 0;
    bool reverse = false;

    int index(int k) const { return side_index(slot,reverse ? degree-k : k); }
};

struct Edge {
    std::array<Side,2> uses;
    const Side &use(int f) const { return uses[0].face == f ? uses[0] : uses[1]; }
    Trace delta;
    bool assigned = false;
    int index = -1;
};

struct Cell {
    int region = -1;
    Tri local;
    TriangleNet source, fit;
    std::array<Edge *,3> edges;
    bool changed = false;
    double scale = 1;
    double bound = 0;
};

struct Network {
    const std::vector<Point> &points;
    const std::vector<RegionTriangle> &mesh;
    std::vector<brep_surface_region> regions;
    const double limit, vertex_limit, cosine, guard;
    std::vector<Node> nodes;
    std::vector<Cell> cells;
    std::map<Key,Edge> edges;
    brep_region_joints result;

    Network(const std::vector<Point> &p, const std::vector<RegionTriangle> &m,
	    const std::vector<brep_surface_region> &r, double cap, double motion,
	    double angle, double error)
	: points(p), mesh(m), regions(r), limit(cap), vertex_limit(motion),
	  cosine(angle), guard(error), nodes(p.size()), cells(m.size()) {}

    void extract();
    TriangleNet restrict_net(int id, const ON_NurbsSurface &s, const Map &map) const;
    void project(brep_surface_region &r);
    void reconcile();
    bool certify(int id, TriangleNet &fit, double &bound, bool adjust) const;
    bool refit(int id);
    bool separate(std::set<int> &failed) const;
    bool solve();
    bool emit(const std::vector<int> &rim, const std::vector<UV> &uv, const ON_NurbsSurface &s);
    bool assemble();
};


void
Network::extract()
{
    // Restrict the actual solved tensor controls. No edge sampling
    // or nearest-point correspondence enters the boundary equations.
    for (size_t id = 0; id < regions.size(); ++id) {
	const auto &r = regions[id];
	std::map<int,int> local;
	for (size_t k = 0; k < r.vertices.size(); ++k)
	    local.emplace(r.vertices[k],int(k));
	for (int f : r.triangles) {
	    const auto &v = mesh[f].vertex;
	    auto &c = cells[f];
	    c.region = int(id);
	    for (int j = 0; j < 3; ++j) {
		const int a = v[j], b = v[(j+1)%3];
		c.local[j] = local.at(a);
		nodes[a].incident.push_back(f);
		auto &e = edges[std::minmax(a,b)];
		c.edges[j] = &e;
		e.uses[e.uses[0].face < 0 ? 0 : 1] = {f,j,a>b};
		if (mesh[f].neighbor[j] < 0)
		    nodes[a].fixed = nodes[b].fixed = true;
	    }
	    const Map map({r.uv[c.local[0]],r.uv[c.local[1]],r.uv[c.local[2]]});
	    c.source = restrict_net(f,r.surface,map);
	}
    }
    for (auto &entry : edges) {
	auto &e = entry.second;
	const auto &u = e.uses[0], &v = e.uses[1];
	if (mesh[u.face].neighbor[u.slot] < 0) {
	    e.assigned = true;
	    e.delta.fill(Vec::ZeroVector);
	}
	if (v.face >= 0)
	    for (int k = 0; k <= degree; ++k) {
		const Vec gap = cells[u.face].source[u.index(k)]-cells[v.face].source[v.index(k)];
		result.initial_gap = std::max(result.initial_gap,gap.Length());
	    }
    }
}


TriangleNet
Network::restrict_net(int id, const ON_NurbsSurface &s, const Map &map) const
{
    const auto &v = mesh[id].vertex;
    const Point &a = points[v[0]];
    const Vec ab = points[v[1]]-a, ac = points[v[2]]-a;
    TriangleNet net;
    const int stride = s.CVCount(0);
    for (size_t k = 0; k < map.rows.size(); ++k) {
	const auto &row = map.rows[k];
	Vec p = Vec::ZeroVector;
	for (int i = 0; i < int(row.weight.size()); ++i)
	    p += row.weight[i]*(Point(s.CV(i%stride,i/stride))-a);
	net[k] = p-(row.copies[1]*ab+row.copies[2]*ac)/degree;
    }
    return net;
}


void
Network::project(brep_surface_region &r)
{
    if (r.triangles.size() < 2)
	return;
    std::vector<RegionLock> locks;
    for (int f : r.triangles) {
	const auto &c = cells[f];
	const auto &v = mesh[f].vertex;
	const auto &l = c.local;
	const Map map({r.uv[l[0]],r.uv[l[1]],r.uv[l[2]]});
	for (int j = 0; j < 3; ++j) {
	    const auto &node = nodes[v[j]];
	    if (node.fixed || node.assigned || !(vertex_limit > 0)) {
		const int k = side_index(j,0);
		locks.push_back({map.rows[k],node.delta-c.source[k]});
	    }
	    const auto &e = *c.edges[j];
	    if (!e.assigned)
		continue;
	    const auto &side = e.use(f);
	    for (int i = 1; i < degree; ++i) {
		const int k = side.index(i);
		locks.push_back({map.rows[k],e.delta[i]-c.source[k]});
	    }
	}
    }
    if (std::none_of(locks.begin(),locks.end(),[&](const RegionLock &x) { return x.delta.Length() > guard; }))
	return;
    ON_NurbsSurface s(r.surface);
    if (!project_region(s,locks,guard))
	return;
    double bound = 0, error = 0;
    for (int f : r.triangles) {
	auto &c = cells[f];
	const auto &l = c.local;
	const Map map({r.uv[l[0]],r.uv[l[1]],r.uv[l[2]]});
	c.fit = restrict_net(f,s,map);
	if (!certify(f,c.fit,bound,false))
	    return;
	for (int j = 0; j < 3; ++j)
	    error = std::max(error,c.fit[side_index(j,0)].Length());
    }
    for (int f : r.triangles)
	cells[f].source = cells[f].fit;
    r.surface = s;
    r.bound = bound;
    r.vertex_error = error;
    ++result.refits;
}


void
Network::reconcile()
{
    // Resolve competing junctions in descending order of support
    // size. Keep as much of the remaining supports as possible,
    // even when some of their vertices have already been claimed.
    std::vector<size_t> priority(regions.size());
    std::iota(priority.begin(),priority.end(),0);
    std::stable_sort(priority.begin(),priority.end(),[&](size_t i, size_t j) {
	const auto &a = regions[i], &b = regions[j];
	if (a.triangles.size() != b.triangles.size())
	    return a.triangles.size() > b.triangles.size();
	return a.rim_size < b.rim_size;
    });
    for (size_t id : priority) {
	auto &r = regions[id];
	project(r);
	for (size_t i = 0; i < r.vertices.size(); ++i) {
	    auto &n = nodes[r.vertices[i]];
	    if (n.fixed || n.assigned)
		continue;
	    n.assigned = true;
	    const auto &uv = r.uv[i];
	    if (vertex_limit > 0)
		n.delta = r.surface.PointAt(uv.x,uv.y)-points[r.vertices[i]];
	}
	for (int f : r.triangles) {
	    const auto &c = cells[f];
	    for (Edge *e : c.edges) {
		if (e->assigned)
		    continue;
		const auto &side = e->use(f);
		const auto &v = mesh[f].vertex;
		const Key key = std::minmax(v[side.slot],v[(side.slot+1)%3]);
		if ((nodes[key.first].delta-c.source[side.index(0)]).Length() > guard ||
			(nodes[key.second].delta-c.source[side.index(degree)]).Length() > guard)
		    continue;
		for (int k = 1; k < degree; ++k)
		    e->delta[k] = c.source[side.index(k)];
		e->delta.front() = nodes[key.first].delta;
		e->delta.back() = nodes[key.second].delta;
		e->assigned = true;
	    }
	}
    }

    for (auto &item : edges) {
	const int a = item.first.first, b = item.first.second;
	auto &e = item.second;
	const auto &u = e.uses[0], &v = e.uses[1];
	if (mesh[u.face].neighbor[u.slot] < 0)
	    continue;
	// For conflicting traces take the least-squares mean after
	// lifting both to the same two junctions.
	auto average = [&](int k) {
	    return 0.5*(cells[u.face].source[u.index(k)]+cells[v.face].source[v.index(k)]);
	};
	e.delta.front() = nodes[a].delta;
	e.delta.back() = nodes[b].delta;
	const Vec left = nodes[a].delta-average(0), right = nodes[b].delta-average(degree);
	const double bend = std::min(mesh[u.face].bend,mesh[v.face].bend);
	for (int k = 1; k < degree; ++k) {
	    auto &p = e.delta[k];
	    if (!e.assigned)
		p = average(k)+((degree-k)*left+k*right)/degree;
	    const Map::Row row{{degree-k,k,0}};
	    const double cap = std::min(limit-guard,vertex_limit+row.envelope(bend));
	    const double length = p.Length();
	    if (length > cap)
		p *= cap/length;
	}
    }
}

// Harmonic extension on the triangular Bernstein lattice minimizes
// changes to neighboring first differences. Damping returns the
// interior to the affine mesh if a boundary change causes a fold.
void
extend(Cell &c)
{
    TriangleNet change;
    for (size_t k = 0; k < change.size(); ++k)
	change[k] = c.fit[k]-c.source[k];
    constexpr int sweeps = 2*degree;
    for (int pass = 0; pass < sweeps; ++pass)
	for (int i = 1; i < degree; ++i)
	    for (int j = 1; i+j < degree; ++j) {
		const int k = Map::index(i,j);
		change[k] = (change[Map::index(i+1,j)]+change[Map::index(i-1,j)]+
		    change[Map::index(i,j+1)]+change[Map::index(i,j-1)]+
		    change[Map::index(i-1,j+1)]+change[Map::index(i+1,j-1)])/6;
		c.fit[k] = c.scale*(c.source[k]+change[k]);
	    }
}


bool
Network::refit(int id)
{
    auto &c = cells[id];
    c.fit = c.source;
    c.changed = c.scale < 1;
    for (int s = 0; s < 3; ++s) {
	const auto &edge = *c.edges[s];
	const Side &side = edge.use(id);
	for (int i = 0; i <= degree; ++i) {
	    const int k = side.index(i);
	    c.fit[k] = edge.delta[i];
	    if ((c.fit[k]-c.source[k]).Length() > guard)
		c.changed = true;
	}
    }
    if (!c.changed) {
	// The emitted support retains its own certified coefficients.
	c.fit = c.source;
	c.bound = regions[c.region].bound;
	return true;
    }
    extend(c);
    c.bound = 0;
    return certify(id,c.fit,c.bound,true);
}


bool
Network::certify(int id, TriangleNet &fit, double &bound, bool adjust) const
{
    const auto &t = mesh[id];
    const auto &v = t.vertex;
    const Vec ab = points[v[1]]-points[v[0]], ac = points[v[2]]-points[v[0]];
    TriangleNet net;
    for (int i = 0; i <= degree; ++i)
	for (int j = 0; i+j <= degree; ++j) {
	    const int k = Map::index(i,j);
	    const Map::Row row{{degree-i-j,i,j}};
	    const double cap = std::min(limit-guard,vertex_limit+row.envelope(t.bend));
	    const double d = fit[k].Length();
	    if (!ON_IsValid(d))
		return false;
	    if (d > cap+guard || d+guard > limit) {
		if (!adjust || !i || !j || i+j == degree)
		    return false;
		fit[k] *= cap/d;
	    }
	    bound = std::max(bound,fit[k].Length()+guard);
	    net[k] = fit[k]+(i*ab+j*ac)/degree;
	}
    return bound <= limit && region_normal_cone(net,t.normal,cosine,guard);
}


// Use the source closest-point direction as a candidate separating
// axis. Only the projection of the two complete Bernstein hulls is
// authoritative. A poor axis can cost some smoothing but cannot
// certify a crossing. Incident triangles intentionally touch.
bool
Network::separate(std::set<int> &failed) const
{
    using Triangle = gte::Triangle3<double>;
    gte::DCPQuery<double,Triangle,Triangle> distance;
    auto triangle = [&](int id) {
	Triangle t;
	for (int k = 0; k < 3; ++k) {
	    const auto &p = points[mesh[id].vertex[k]];
	    t.v[k] = {p.x,p.y,p.z};
	}
	return t;
    };
    auto hull = [&](int id) {
	std::array<Point,Map::row_count> net;
	const auto &v = mesh[id].vertex;
	const Point &a = points[v[0]];
	const Vec ab = points[v[1]]-a, ac = points[v[2]]-a;
	for (int i = 0; i <= degree; ++i)
	    for (int j = 0; i+j <= degree; ++j) {
		const int k = Map::index(i,j);
		net[k] = a+(i*ab+j*ac)/degree+cells[id].fit[k];
	    }
	return net;
    };
    ON_RTree tree(int(mesh.size()));
    for (int i = 0; i < int(mesh.size()); ++i) {
	const auto first = hull(i);
	ON_BoundingBox box;
	for (const auto &p : first)
	    if (!box.Set(p,true))
		return false;
	const Vec pad(guard,guard,guard);
	ON_SimpleArray<int> nearby;
	tree.Search(box.m_min-pad,box.m_max+pad,nearby);
	if (!tree.Insert(box.m_min,box.m_max,i))
	    return false;
	for (int idx = 0; idx < nearby.Count(); ++idx) {
	    const int j = nearby[idx];
	    // The input can itself intersect. Once both triangles
	    // are frozen the original contact is preserved verbatim.
	    if (!(cells[i].scale > 0 || cells[j].scale > 0))
		continue;
	    const auto &u = mesh[i].vertex, &v = mesh[j].vertex;
	    if (std::any_of(u.begin(),u.end(),[&](int k) {
		return std::find(v.begin(),v.end(),k) != v.end();
	    }))
		continue;
	    const auto d = distance(triangle(i),triangle(j));
	    const auto n = d.closest[1]-d.closest[0];
	    Vec axis(n[0],n[1],n[2]);
	    if (d.distance > guard && axis.Unitize()) {
		const auto second = hull(j);
		auto less = [&](const Point &a, const Point &b) { return (a-b)*axis < 0; };
		const auto &a = *std::max_element(first.begin(),first.end(),less);
		const auto &b = *std::min_element(second.begin(),second.end(),less);
		if ((b-a)*axis > 2*guard)
		    continue;
	    }
	    if (cells[i].scale > 0)
		failed.insert(i);
	    if (cells[j].scale > 0)
		failed.insert(j);
	}
    }
    return true;
}


bool
Network::solve()
{
    extract();
    reconcile();
    // Backtrack only at an infeasible triangle. Rebuild both uses
    // of every affected curve in the next pass. At zero displacement
    // the original triangle is a feasible, consistently oriented limit.
    constexpr size_t halvings = 8;
    // After the damping passes, zeroing may expose a new failing
    // neighbor. Each such pass freezes at least one more triangle.
    // A frozen triangle that still fails cannot be repaired this way.
    std::vector<int> work(mesh.size());
    std::iota(work.begin(),work.end(),0);
    for (size_t pass = 0; ; ++pass) {
	const double step = pass < halvings ? 0.5 : 0;
	std::set<int> retry;
	for (int id : work)
	    if (!refit(id))
		retry.insert(id);
	if (retry.empty() && !separate(retry))
	    return false;
	if (retry.empty())
	    return true;
	std::set<int> vertices;
	std::set<Edge *> failed;
	for (int id : retry) {
	    if (!(cells[id].scale > 0))
		return false;
	    cells[id].scale *= step;
	    const auto &v = mesh[id].vertex;
	    vertices.insert(v.begin(),v.end());
	    failed.insert(cells[id].edges.begin(),cells[id].edges.end());
	}
	for (Edge *e : failed)
	    for (int k = 1; k < degree; ++k)
		e->delta[k] *= step;
	work.clear();
	for (int v : vertices) {
	    auto &node = nodes[v];
	    node.delta *= step;
	    work.insert(work.end(),node.incident.begin(),node.incident.end());
	}
	std::sort(work.begin(),work.end());
	work.erase(std::unique(work.begin(),work.end()),work.end());
	for (int id : work) {
	    const auto &v = mesh[id].vertex;
	    for (int j = 0; j < 3; ++j) {
		auto &e = *cells[id].edges[j];
		const auto key = std::minmax(v[j],v[(j+1)%3]);
		e.delta.front() = nodes[key.first].delta;
		e.delta.back() = nodes[key.second].delta;
	    }
	}
    }
}


// Convert a polynomial triangle to a rectangular support trimmed
// along u+v=1. One triangular de Casteljau step is a combination
// of multiplication by u, v and degree elevation in both axes.
ON_NurbsSurface
transition(const Point &a, const Point &b, const Point &c, const TriangleNet &delta)
{
    using Grid = std::array<Vec,order*order>;
    std::array<Grid,Map::row_count> layer;
    for (size_t k = 0; k < layer.size(); ++k)
	layer[k][0] = delta[k];
    for (int n = 1; n <= degree; ++n) {
	for (int sum = 0; sum <= degree-n; ++sum) {
	    for (int i = 0; i <= sum; ++i) {
		const int j = sum-i;
		auto &p = layer[Map::index(i,j)];
		const auto &x = layer[Map::index(i+1,j)], &y = layer[Map::index(i,j+1)];
		for (int v = n; v >= 0; --v)
		    for (int u = n; u >= 0; --u) {
			Vec value = Vec::ZeroVector;
			for (int h : {0,1}) {
			    const double wu = double(h ? u : n-u)/n;
			    if (!(wu > 0))
				continue;
			    for (int l : {0,1}) {
				const double w = wu*double(l ? v : n-v)/n;
				if (!(w > 0))
				    continue;
				const int k = (v-l)*order+u-h;
				value += w*(p[k]+h*(x[k]-p[k])+l*(y[k]-p[k]));
			    }
			}
			p[v*order+u] = value;
		    }
	    }
	}
    }
    ON_NurbsSurface s(3,false,order,order,order,order);
    if (!s.MakeClampedUniformKnotVector(0) || !s.MakeClampedUniformKnotVector(1))
	return {};
    for (int v = 0; v < order; ++v)
	for (int u = 0; u < order; ++u)
	    if (!s.SetCV(u,v,a+((b-a)*u+(c-a)*v)/degree+layer[0][v*order+u]))
		return {};
    return s;
}

bool
Network::emit(const std::vector<int> &rim, const std::vector<UV> &uv, const ON_NurbsSurface &s)
{
    auto &b = result.brep;
    if (!s.IsValid() || rim.size() < 3)
	return false;
    const double tol = std::max(guard,ON_ZERO_TOLERANCE);
    auto &face = b.NewFace(b.AddSurface(new ON_NurbsSurface(s)));
    auto &loop = b.NewLoop(ON_BrepLoop::outer,face);
    for (int v : rim) {
	auto &node = nodes[v];
	if (node.index < 0)
	    node.index = b.NewVertex(points[v]+node.delta,tol).m_vertex_index;
    }
    for (size_t i = 0; i < rim.size(); ++i) {
	const size_t j = (i+1)%rim.size();
	const int x = rim[i], y = rim[j];
	const Key key = std::minmax(x,y);
	auto &e = edges.at(key);
	if (e.index < 0) {
	    auto curve = std::make_unique<ON_NurbsCurve>(3,false,order,order);
	    if (!curve->MakeClampedUniformKnotVector(1))
		return false;
	    const int a = key.first, z = key.second;
	    for (int k = 0; k <= degree; ++k) {
		const Point p = k == degree ? points[z] : points[a]+(points[z]-points[a])*(double(k)/degree);
		if (!curve->SetCV(k,p+e.delta[k]))
		    return false;
	    }
	    const int ci = b.AddEdgeCurve(curve.release());
	    e.index = b.NewEdge(b.m_V[nodes[a].index],b.m_V[nodes[z].index],ci,nullptr,tol).m_edge_index;
	}
	const int ti = b.AddTrimCurve(new ON_LineCurve(uv[i],uv[j]));
	auto &trim = b.NewTrim(b.m_E[e.index],x>y,loop,ti);
	trim.m_tolerance[0] = trim.m_tolerance[1] = tol;
    }
    return true;
}


bool
Network::assemble()
{
    // Retain connected portions of the original support wherever
    // the joint solve left its traces intact. A hole or a pinched
    // rim falls back to the individual certified triangles.
    result.face.resize(mesh.size());
    result.uv.resize(mesh.size());
    std::vector<bool> used(mesh.size());
    for (size_t id = 0; id < mesh.size(); ++id) {
	const auto &c = cells[id];
	result.bound = std::max(result.bound,c.bound);
	if (used[id] || c.changed)
	    continue;
	std::vector<int> group{int(id)};
	used[id] = true;
	std::map<int,Key> next;
	bool simple = true;
	for (size_t at = 0; at < group.size(); ++at) {
	    const int f = group[at];
	    const auto &t = mesh[f];
	    for (int j = 0; j < 3; ++j) {
		const int n = t.neighbor[j];
		if (n < 0 || cells[n].changed || cells[n].region != c.region) {
		    if (!next.emplace(t.vertex[j],Key{t.vertex[(j+1)%3],cells[f].local[j]}).second)
			simple = false;
		} else if (!used[n]) {
		    used[n] = true;
		    group.push_back(n);
		}
	    }
	}
	const auto &r = regions[c.region];
	result.vertex_error = std::max(result.vertex_error,r.vertex_error);
	std::vector<int> rim;
	std::vector<UV> uv;
	if (simple && !next.empty()) {
	    int v = next.begin()->first;
	    while (next.count(v)) {
		const auto pair = next.at(v);
		rim.push_back(v);
		uv.push_back(r.uv[pair.second]);
		next.erase(v);
		v = pair.first;
	    }
	    simple = next.empty() && v == rim.front();
	}
	if (simple && !rim.empty()) {
	    if (!emit(rim,uv,r.surface))
		return false;
	    for (int f : group) {
		const auto &l = cells[f].local;
		result.face[f] = result.brep.m_F.Count()-1;
		result.uv[f] = {r.uv[l[0]],r.uv[l[1]],r.uv[l[2]]};
	    }
	    ++result.supports;
	} else {
	    for (int f : group)
		cells[f].changed = true;
	}
    }
    for (size_t i = 0; i < mesh.size(); ++i) {
	if (!cells[i].changed)
	    continue;
	const auto &v = mesh[i].vertex;
	const auto s = transition(points[v[0]],points[v[1]],points[v[2]],cells[i].fit);
	if (!emit({v[0],v[1],v[2]},{UV(0,0),UV(1,0),UV(0,1)},s))
	    return false;
	result.face[i] = result.brep.m_F.Count()-1;
	result.uv[i] = {UV(0,0),UV(1,0),UV(0,1)};
	++result.transitions;
    }
    for (const auto &n : nodes)
	result.vertex_error = std::max(result.vertex_error,n.delta.Length());
    auto &b = result.brep;
    bool boundary = false;
    for (const auto &item : edges) {
	const auto &e = item.second;
	const int uses = e.uses[1].face < 0 ? 1 : 2;
	boundary |= uses == 1;
	if (e.index < 0 ? uses == 1 : b.m_E[e.index].m_ti.Count() != uses)
	    return false;
    }
    b.SetTrimTypeFlags();
    b.SetTrimIsoFlags();
    b.SetTrimBoundingBoxes(false);
    bool oriented = false, open = false;
    return brep_set_edge_endpoint_tolerances(b,std::max(guard,ON_ZERO_TOLERANCE)) &&
	b.IsValid() && b.IsManifold(&oriented,&open) && oriented &&
	open == boundary && (open || b.IsSolid());
}

} // namespace


bool
join_regions(const std::vector<Point> &points, const std::vector<RegionTriangle> &mesh,
	double limit, double vertex_limit, double cosine, double guard,
	const std::vector<brep_surface_region> &regions, brep_region_joints &out)
{
    Network network(points,mesh,regions,limit,vertex_limit,cosine,guard);
    if (!network.solve() || !network.assemble())
	return false;
    out = std::move(network.result);
    return true;
}

} // namespace on_fit

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
