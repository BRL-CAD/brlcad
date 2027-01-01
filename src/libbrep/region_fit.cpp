/*                  R E G I O N _ F I T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
/** @file region_fit.cpp
 * Bounded bicubic graphs on feature-delimited triangle disks.
 */
#include "common.h"
#include "./refine_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <tuple>
#include <utility>
#include <vector>

#include <Eigen/QR>

namespace on_fit {
namespace {

using Point = ON_3dPoint;
using Vec = ON_3dVector;
using UV = ON_2dPoint;
using Tri = std::array<int,3>;
using Key = std::pair<int,int>;
constexpr int degree = 3;
constexpr int order = degree+1;
constexpr int controls = order*order;
constexpr int total = TriangleRestriction::total_degree;
using Basis = std::array<double,order>;
using Net = std::array<Point,controls>;

// The blossom of a cubic Bernstein basis at three (possibly
// different) arguments. Equal arguments give the usual basis.
Basis
basis(const std::array<UV,3> &uv, int d, const Tri &copies)
{
    Basis b{1,0,0,0};
    int n = 0;
    for (int k = 0; k < 3; ++k) {
	const double t = uv[k][d];
	for (int i = 0; i < copies[k]; ++i) {
	    for (int j = ++n; j > 0; --j)
		b[j] += t*(b[j-1]-b[j]);
	    b[0] *= 1-t;
	}
    }
    return b;
}

} // namespace


// Symmetrize the tensor blossom by assigning three of the six
// triangle arguments to u, and the remaining three to v.
TriangleRestriction::TriangleRestriction(const std::array<UV,3> &uv)
{
    constexpr int choose[][order] = {
	{1},{1,1},{1,2,1},{1,3,3,1},{1,4,6,4},{1,5,10,10},{1,6,15,20}
    };
    struct Term {
	Tri copies;
	Basis u,v;
    };
    constexpr int count = (degree+1)*(degree+2)/2;
    std::array<Term,count> terms;
    int pos = 0;
    for (int i = 0; i <= degree; ++i)
	for (int j = 0; j <= degree-i; ++j) {
	    Tri c{i,j,degree-i-j};
	    terms[pos++] = {c,basis(uv,0,c),basis(uv,1,c)};
	}
    for (const auto &x : terms)
	for (const auto &y : terms) {
	    Tri c;
	    double w = 1.0/choose[total][degree];
	    for (int k = 0; k < 3; ++k) {
		c[k] = x.copies[k]+y.copies[k];
		w *= choose[c[k]][x.copies[k]];
	    }
	    auto &row = rows[index(c[1],c[2])];
	    row.copies = c;
	    for (int j = 0; j < order; ++j)
		for (int i = 0; i < order; ++i)
		    row.weight[j*order+i] += w*x.u[i]*y.v[j];
	}
}


namespace {

struct Input {
    const std::vector<Point> &points;
    const std::vector<RegionTriangle> &mesh;
    const std::vector<bool> &pinned;
    double limit, vertex_limit, cosine, guard;
};

struct Disk {
    brep_surface_region &patch;
    std::vector<Tri> local;
    std::vector<bool> fixed;
    Point origin;
    Vec x,y,axis;
    double width = 0, height = 0;

    explicit Disk(brep_surface_region &p) : patch(p) {}
    bool project(const Input &in, const std::vector<int> &owner, int first, int second);
    bool fit(const Input &in);
    bool check(const Input &in, const Net &net);
};


// Cancel opposite interior halfedges. A single simple border and
// consistently positive triangles give winding number one inside.
bool
Disk::project(const Input &in, const std::vector<int> &owner, int first, int second)
{
    std::map<int,std::pair<int,bool>> rim;
    std::map<int,int> index;
    axis = Vec::ZeroVector;
    for (int id : patch.triangles) {
	const auto &t = in.mesh[id];
	const auto &p = t.vertex;
	axis += ON_CrossProduct(in.points[p[1]]-in.points[p[0]],in.points[p[2]]-in.points[p[0]]);
	for (int i = 0; i < 3; ++i) {
	    index.emplace(p[i],-1);
	    const int n = t.neighbor[i];
	    if (n >= 0 && (owner[n] == first || owner[n] == second))
		continue;
	    if (!rim.emplace(p[i],std::make_pair(p[(i+1)%3],n < 0)).second)
		return false;
	}
    }
    if (rim.size() < 3 || 2*index.size() != patch.triangles.size()+rim.size()+2 || !axis.Unitize())
	return false;
    auto append = [&](int v) {
	index.at(v) = int(patch.vertices.size());
	patch.vertices.push_back(v);
    };
    int current = rim.begin()->first;
    patch.rim_size = rim.size();
    while (!rim.empty()) {
	auto it = rim.find(current);
	if (it == rim.end())
	    return false;
	append(current);
	fixed.push_back(it->second.second);
	current = it->second.first;
	rim.erase(it);
    }
    if (current != patch.vertices.front())
	return false;
    for (const auto &entry : index)
	if (entry.second < 0)
	    append(entry.first);

    origin = in.points[patch.vertices.front()];
    // Align with a long projected radius. This also avoids relying
    // on a preferred model axis for nearly planar input.
    x = Vec::ZeroVector;
    for (int v : patch.vertices) {
	const auto delta = in.points[v]-origin;
	const Vec radius = delta-(delta*axis)*axis;
	if (radius.LengthSquared() > x.LengthSquared())
	    x = radius;
    }
    y = ON_CrossProduct(axis,x);
    if (!y.Unitize())
	return false;
    x = ON_CrossProduct(y,axis);
    double lo = 0, hi = 0, bottom = 0, top = 0;
    for (int v : patch.vertices) {
	const auto delta = in.points[v]-origin;
	UV uv(delta*x,delta*y);
	lo = std::min(lo,uv.x);
	hi = std::max(hi,uv.x);
	bottom = std::min(bottom,uv.y);
	top = std::max(top,uv.y);
	patch.uv.push_back(uv);
    }
    width = hi-lo;
    height = top-bottom;
    if (!(width > in.guard && height > in.guard))
	return false;
    origin += lo*x+bottom*y;
    for (auto &uv : patch.uv)
	uv = UV((uv.x-lo)/width,(uv.y-bottom)/height);

    for (int id : patch.triangles) {
	const auto &t = in.mesh[id];
	const auto &p = t.vertex;
	Tri corners{index.at(p[0]),index.at(p[1]),index.at(p[2])};
	const auto u = patch.uv[corners[1]]-patch.uv[corners[0]];
	const auto v = patch.uv[corners[2]]-patch.uv[corners[0]];
	if (!(u.x*v.y-u.y*v.x > projection_roundoff))
	    return false;
	local.push_back(corners);
    }
    return simple_uv_loop(patch.uv,patch.rim_size);
}

} // namespace

// The two derivatives of the restricted surface are degree five.
// Their cross product is a convex combination of symmetrized
// pairwise crosses. Test the entire normal cone, even at vertices.
bool
region_normal_cone(const TriangleNet &net, const Vec &axis, double cosine, double guard)
{
    constexpr int count = total*(total+1)/2;
    std::array<Vec,count> u,v;
    for (int i = 0; i < total; ++i) {
	for (int j = 0; j < total-i; ++j) {
	    const int k = TriangleRestriction::index(i,j);
	    u[k] = net[TriangleRestriction::index(i+1,j)]-net[k];
	    v[k] = net[TriangleRestriction::index(i,j+1)]-net[k];
	}
    }
    double scale = 0;
    for (int i = 0; i < count; ++i)
	scale = std::max(scale,u[i].Length()+v[i].Length());
    const double floor_area = scale*guard;
    for (int i = 0; i < count; ++i)
	for (int j = 0; j <= i; ++j) {
	    const auto n = ON_CrossProduct(u[i],v[j])+ON_CrossProduct(u[j],v[i]);
	    if (!(n*axis > floor_area && n*axis >= cosine*n.Length()))
		return false;
	}
    return true;
}


namespace {

bool
Disk::check(const Input &in, const Net &net)
{
    double error = 0, bound = 0;
    for (size_t i = 0; i < patch.vertices.size(); ++i) {
	const int v = patch.vertices[i];
	const auto &uv = patch.uv[i];
	const double d = patch.surface.PointAt(uv.x,uv.y).DistanceTo(in.points[v]);
	if (!(d <= (in.pinned[v] ? 0 : in.vertex_limit)+in.guard))
	    return false;
	error = std::max(error,d);
    }
    for (size_t k = 0; k < local.size(); ++k) {
	const auto &t = in.mesh[patch.triangles[k]];
	const auto &c = local[k];
	const TriangleRestriction map({patch.uv[c[0]],patch.uv[c[1]],patch.uv[c[2]]});
	const auto &a = in.points[t.vertex[0]];
	const Vec ab = in.points[t.vertex[1]]-a, ac = in.points[t.vertex[2]]-a;
	TriangleNet restricted;
	for (size_t r = 0; r < map.rows.size(); ++r) {
	    const auto &row = map.rows[r];
	    Vec p = Vec::ZeroVector;
	    for (int j = 0; j < controls; ++j)
		p += row.weight[j]*(net[j]-a);
	    restricted[r] = p;
	    const auto &n = row.copies;
	    const double d = (p-(n[1]*ab+n[2]*ac)/total).Length();
	    // Lift the interpolating envelope by the vertex allowance.
	    // Neither this nor a refit can raise the absolute cap.
	    const double envelope = row.envelope(t.bend);
	    if (!(d <= in.vertex_limit+envelope+in.guard && d+in.guard <= in.limit))
		return false;
	    for (int j = 0; j < 3; ++j)
		if (t.neighbor[j] < 0 && !n[(j+2)%3] && d > in.guard)
		    return false;
	    bound = std::max(bound,d+in.guard);
	}
	if (!region_normal_cone(restricted,t.normal,in.cosine,in.guard))
	    return false;
    }
    patch.vertex_error = error;
    patch.bound = bound;
    return true;
}


// Penalize second differences and twist. The kernel consists of
// affine planes, so the penalty cannot tilt a planar solution.
Eigen::MatrixXd
bending()
{
    constexpr int rows = 2*order*(order-2)+degree*degree;
    Eigen::MatrixXd m = Eigen::MatrixXd::Zero(rows,controls);
    int r = 0;
    for (int stride : {1,order})
	for (int i = 0; i < order; ++i)
	    for (int j = 0; j < order-2; ++j, ++r) {
		const int at = i*(order/stride)+j*stride;
		m(r,at) = m(r,at+2*stride) = 1;
		m(r,at+stride) = -2;
	    }
    for (int j = 0; j < degree; ++j)
	for (int i = 0; i < degree; ++i, ++r) {
	    const int at = order*j+i;
	    m(r,at) = m(r,at+order+1) = 1;
	    m(r,at+1) = m(r,at+order) = -1;
	}
    return m;
}


void
evaluation(Eigen::MatrixXd &m, Eigen::Index row, const UV &uv)
{
    const auto u = basis({uv,uv,uv},0,{degree,0,0});
    const auto v = basis({uv,uv,uv},1,{degree,0,0});
    for (int j = 0; j < order; ++j)
	for (int i = 0; i < order; ++i)
	    m(row,j*order+i) = u[i]*v[j];
}


// Factor the transpose so the leading columns give the least
// motion satisfying the locks. The rest span all allowed changes.
bool
solve_locks(const Eigen::MatrixXd &a, const Eigen::MatrixXd &b, double guard,
	Eigen::MatrixXd &change, Eigen::MatrixXd *kernel)
{
    Eigen::ColPivHouseholderQR<Eigen::MatrixXd> qr(a.transpose());
    const auto rank = qr.rank();
    const Eigen::MatrixXd rhs = qr.colsPermutation().transpose()*b;
    const Eigen::MatrixXd q = qr.householderQ()*Eigen::MatrixXd::Identity(controls,controls);
    change = q.leftCols(rank)*qr.matrixR().topLeftCorner(rank,rank)
	.transpose().triangularView<Eigen::Lower>().solve(rhs.topRows(rank));
    if (!change.allFinite() || !((a*change-b).rowwise().norm().maxCoeff() <= guard))
	return false;
    if (kernel)
	*kernel = q.rightCols(controls-rank);
    return true;
}


bool
Disk::fit(const Input &in)
{
    auto &s = patch.surface;
    if (!s.Create(3,false,order,order,order,order) ||
	    !s.MakeClampedUniformKnotVector(0) || !s.MakeClampedUniformKnotVector(1))
	return false;
    auto accept = [&](const Eigen::VectorXd &z) {
	if (!z.allFinite())
	    return false;
	Net net;
	for (int k = 0; k < controls; ++k) {
	    const int i = k%order, j = k/order;
	    net[k] = origin+((width*i/degree)*x+(height*j/degree)*y+z(k)*axis);
	    if (!s.SetCV(i,j,net[k]))
		return false;
	}
	return s.IsValid() && check(in,net) && bicubic_regular(s,axis);
    };

    const auto &v = patch.vertices;
    const auto &uv = patch.uv;
    const int count = int(v.size());
    Eigen::VectorXd h(count);
    for (int i = 0; i < count; ++i)
	h(i) = (in.points[v[i]]-origin)*axis;
    if (h.cwiseAbs().maxCoeff() <= in.guard && accept(Eigen::VectorXd::Zero(controls)))
	return true;

    Eigen::MatrixXd samples(count,controls);
    for (int i = 0; i < count; ++i)
	evaluation(samples,i,uv[i]);

    // A bicubic restricted to a straight trim has degree at most
    // six. Pin the endpoints and five interior values on features.
    // The independent hull test checks all seven coefficients.
    const auto locked = [&](int id) { return in.pinned[id] || !(in.vertex_limit > 0); };
    const auto equations = std::count_if(v.begin(),v.end(),locked)+
	(total-1)*std::count(fixed.begin(),fixed.end(),true);
    Eigen::VectorXd base = Eigen::VectorXd::Zero(controls);
    Eigen::MatrixXd kernel = Eigen::MatrixXd::Identity(controls,controls);
    if (equations) {
	Eigen::MatrixXd a(equations,controls);
	Eigen::VectorXd b(equations);
	Eigen::Index row = 0;
	for (int i = 0; i < count; ++i) {
	    if (locked(v[i])) {
		a.row(row) = samples.row(i);
		b(row++) = h(i);
	    }
	}
	for (size_t i = 0; i < fixed.size(); ++i) {
	    if (!fixed[i])
		continue;
	    const size_t j = (i+1)%fixed.size();
	    for (int k = 1; k < total; ++k) {
		const double t = double(k)/total;
		evaluation(a,row,uv[i]+t*(uv[j]-uv[i]));
		b(row++) = h(i)+t*(h(j)-h(i));
	    }
	}
	Eigen::MatrixXd change;
	if (!solve_locks(a,b,in.guard,change,&kernel))
	    return false;
	base = change.col(0);
	if (!kernel.cols())
	    return accept(base);
    }

    // Aim both supports at the same normal-projected cubic on
    // smooth edges. These are soft targets, never sewing constraints.
    // Each triangle contributes once per side, so an internal
    // edge has two votes. Keep the vertex-only solve available
    // if the guides conflict.
    Eigen::Index rows = count;
    for (size_t i = 0; i < patch.triangles.size(); ++i) {
	const int id = patch.triangles[i];
	for (int n : in.mesh[id].neighbor)
	    if (n >= 0)
		rows += degree-1;
    }
    samples.conservativeResize(rows,controls);
    h.conservativeResize(rows);
    Eigen::Index next = count;
    for (size_t i = 0; i < patch.triangles.size(); ++i) {
	const auto &t = in.mesh[patch.triangles[i]];
	for (int j = 0; j < 3; ++j) {
	    if (t.neighbor[j] < 0)
		continue;
	    const int a = local[i][j], b = local[i][(j+1)%3];
	    const auto &o = t.offsets[j];
	    for (int k = 1; k < degree; ++k) {
		const double u = double(k)/degree, v0 = 1-u;
		evaluation(samples,next,uv[a]+u*(uv[b]-uv[a]));
		h(next++) = v0*h(a)+u*h(b)+degree*u*v0*((v0*o[0]+u*o[1])*axis);
	    }
	}
    }

    static const Eigen::MatrixXd penalty = bending();
    for (Eigen::Index n : {rows,Eigen::Index(count)}) {
	Eigen::MatrixXd m(n+penalty.rows(),kernel.cols());
	Eigen::VectorXd rhs(m.rows());
	m.topRows(n) = samples.topRows(n)*kernel;
	rhs.head(n) = h.head(n)-samples.topRows(n)*base;
	// Damp poorly observed controls outside the trim. Back off
	// by decades if the fit needs more freedom.
	for (double weight : {0.01,0.001,0.0}) {
	    const double scale = weight*std::sqrt(double(n)/penalty.rows());
	    m.bottomRows(penalty.rows()) = scale*penalty*kernel;
	    rhs.tail(penalty.rows()) = -scale*penalty*base;
	    const Eigen::VectorXd delta = m.colPivHouseholderQr().solve(rhs);
	    if (accept(base+kernel*delta))
		return true;
	}
	if (rows == count)
	    break;
    }
    return false;
}


} // namespace

// Solve for the smallest change to the tensor net satisfying all
// previously assigned junctions and traces, in all three coordinates.
// Conflicting equations are common on irregular multi-sided rims.
bool
project_region(ON_NurbsSurface &surface, const std::vector<RegionLock> &locks, double guard)
{
    const Eigen::Index count = locks.size();
    Eigen::MatrixXd a(count,controls), b(count,3);
    for (Eigen::Index k = 0; k < count; ++k) {
	for (int j = 0; j < controls; ++j)
	    a(k,j) = locks[k].row.weight[j];
	for (int j = 0; j < 3; ++j)
	    b(k,j) = locks[k].delta[j];
    }
    Eigen::MatrixXd change;
    if (!solve_locks(a,b,guard,change,nullptr))
	return false;
    for (int k = 0; k < controls; ++k) {
	const int i = k%order, j = k/order;
	const Point p(surface.CV(i,j));
	if (!surface.SetCV(i,j,p+Vec(change(k,0),change(k,1),change(k,2))))
	    return false;
    }
    return surface.IsValid();
}

namespace {

struct Group {
    brep_surface_region patch;
    Vec area_normal;
    double area = 0;
    double perimeter = 0;
    size_t updated = 0;
};

struct Candidate {
    Key pair;
    double cost, shape, perimeter;
};

} // namespace


bool
grow_regions(const std::vector<Point> &points, const std::vector<RegionTriangle> &mesh,
	double limit, double vertex_limit, double crease, double guard,
	std::vector<brep_surface_region> &out, brep_region_joints *joints)
{
    std::vector<int> owner(mesh.size());
    std::vector<Group> groups(mesh.size());
    std::vector<bool> pinned(points.size());
    for (size_t i = 0; i < mesh.size(); ++i) {
	const auto &t = mesh[i];
	const auto &v = t.vertex;
	for (int j = 0; j < 3; ++j)
	    if (t.neighbor[j] < 0)
		pinned[v[j]] = pinned[v[(j+1)%3]] = true;
	owner[i] = int(i);
	groups[i].patch.triangles.push_back(int(i));
	auto &g = groups[i];
	g.area_normal = ON_CrossProduct(points[v[1]]-points[v[0]],points[v[2]]-points[v[0]]);
	g.area = g.area_normal.Length()/2;
	for (int j = 0; j < 3; ++j)
	    g.perimeter += points[v[j]].DistanceTo(points[v[(j+1)%3]]);
    }
    const Input in{points,mesh,pinned,limit,vertex_limit,std::cos(crease*DEG2RAD),guard};

    // A complete feature-bounded disk may have a good projection
    // even when every intermediate union has conflicting rim locks.
    // Give each connected component one chance before subdividing.
    std::vector<bool> seen(mesh.size());
    for (size_t seed = 0; seed < mesh.size(); ++seed) {
	if (seen[seed])
	    continue;
	brep_surface_region patch;
	patch.triangles.push_back(int(seed));
	seen[seed] = true;
	for (size_t i = 0; i < patch.triangles.size(); ++i) {
	    for (int n : mesh[patch.triangles[i]].neighbor) {
		if (n < 0 || seen[n])
		    continue;
		seen[n] = true;
		owner[n] = int(seed);
		patch.triangles.push_back(n);
	    }
	}
	Disk disk(patch);
	if (disk.project(in,owner,int(seed),int(seed)) && disk.fit(in)) {
	    for (int id : patch.triangles)
		groups[id].patch.triangles.clear();
	    groups[seed].patch = std::move(patch);
	} else {
	    for (int id : patch.triangles)
		owner[id] = id;
	}
    }

    // Match adjacent disks in rounds. Try the smallest increase in
    // area-weighted normal variation first. Neither this ranking nor
    // a successful child fit is evidence that the union fits.
    for (size_t round = 0; ; ++round) {
	std::map<Key,double> shared;
	for (size_t i = 0; i < mesh.size(); ++i) {
	    const auto &v = mesh[i].vertex;
	    for (int j = 0; j < 3; ++j) {
		const int n = mesh[i].neighbor[j];
		if (n <= int(i))
		    continue;
		const int a = owner[i], b = owner[n];
		if (a != b && (groups[a].updated == round || groups[b].updated == round))
		    shared[std::minmax(a,b)] += points[v[j]].DistanceTo(points[v[(j+1)%3]]);
	    }
	}
	std::vector<Candidate> candidates;
	for (const auto &entry : shared) {
	    const auto &pair = entry.first;
	    const auto &a = groups[pair.first], &b = groups[pair.second];
	    const auto &x = a.area_normal, &y = b.area_normal;
	    const double cost = std::max(0.0,x.Length()+y.Length()-(x+y).Length());
	    // Normalize perimeter by that of an equal-area square.
	    // Penalize elongated or ragged unions without vetoing them.
	    const double perimeter = a.perimeter+b.perimeter-2*entry.second;
	    const double shape = perimeter/(4*std::sqrt(a.area+b.area));
	    const double score = cost*std::max(1.0,shape);
	    if (std::isfinite(score) && std::isfinite(shape))
		candidates.push_back({pair,score,shape,perimeter});
	}
	std::sort(candidates.begin(),candidates.end(),[](const Candidate &a, const Candidate &b) {
	    return std::tie(a.cost,a.shape,a.pair) < std::tie(b.cost,b.shape,b.pair);
	});
	bool changed = false;
	for (const auto &candidate : candidates) {
	    const auto &pair = candidate.pair;
	    auto &a = groups[pair.first], &b = groups[pair.second];
	    if (a.updated > round || b.updated > round)
		continue;
	    brep_surface_region patch;
	    patch.triangles = a.patch.triangles;
	    const auto &more = b.patch.triangles;
	    patch.triangles.insert(patch.triangles.end(),more.begin(),more.end());
	    Disk disk(patch);
	    if (!disk.project(in,owner,pair.first,pair.second) || !disk.fit(in))
		continue;
	    for (int id : more)
		owner[id] = pair.first;
	    a.patch = std::move(patch);
	    a.area_normal += b.area_normal;
	    a.area += b.area;
	    a.perimeter = candidate.perimeter;
	    b.patch = {};
	    a.updated = b.updated = round+1;
	    changed = true;
	}
	if (!changed)
	    break;
    }
    std::vector<brep_surface_region> result;
    for (auto &group : groups) {
	auto &p = group.patch;
	if (p.triangles.empty())
	    continue;
	if (p.vertices.empty()) {
	    Disk disk(p);
	    const int id = p.triangles.front();
	    if (!disk.project(in,owner,id,id) || !disk.fit(in))
		return false;
	}
	result.push_back(std::move(p));
    }
    if (joints && !join_regions(points,mesh,limit,vertex_limit,in.cosine,guard,result,*joints))
	return false;
    out.swap(result);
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
