/*                B O U N D E D _ F I T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/** @file libbrep/bounded_fit.cpp
 * Fitting with fixed curves and a projected control hull error test.
 */

#include "common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "brep/opennurbs_fit.h"
#include "./refine_internal.h"

#include <Eigen/QR>
#include <Eigen/SparseQR>
#include <Eigen/SparseCholesky>

namespace on_fit {
namespace {

// Cap the number of Jacobian bisections per parameter direction.
constexpr int jacobian_depth = 8;
constexpr int degree = 3;
constexpr int order = degree + 1;
using Curve = std::array<ON_3dPoint, order>;
using Net = std::array<Curve, order>;
using Surfaces = std::vector<ON_NurbsSurface>;

struct Frame {
    ON_3dVector x, y, z;
    ON_3dPoint origin;
    double guard;
};

ON_3dPoint
blend(const ON_3dPoint &a, const ON_3dPoint &b, double t)
{
    return a + (b-a)*t;
}

void
split(Curve c, double t, Curve &left, Curve &right)
{
    for (int i = 0; i < order; ++i) {
	left[i] = c[0];
	right[degree-i] = c[degree-i];
	for (int j = 0; j < degree-i; ++j)
	    c[j] = blend(c[j], c[j+1], t);
    }
}

bool
read_net(const ON_NurbsSurface &s, Net &net)
{
    if (s.Dimension() != 3 || s.IsRational() || !s.IsValid())
	return false;
    for (int d = 0; d < 2; ++d) {
	if (s.Order(d) != order || s.CVCount(d) != order)
	    return false;
	for (int k = 0; k < degree; ++k)
	    if (!ZERO(s.Knot(d,k)) || !EQUAL(s.Knot(d,k+degree), 1.0))
		return false;
    }
    for (int i = 0; i < order; ++i)
	for (int j = 0; j < order; ++j)
	    if (!s.GetCV(i,j,net[i][j]) || !net[i][j].IsValid())
		return false;
    return true;
}

using Vertex = std::array<double,3>;
Vertex
key(const ON_3dPoint &p)
{
    return {p.x,p.y,p.z};
}

using Border = std::map<Vertex, Curve>;

// Rotate a cell so its chosen side becomes the bottom edge.
const ON_3dPoint &
oriented(const Net &p, int side, int u, int v)
{
    switch (side) {
	case 0: return p[u][v];
	case 1: return p[degree-v][u];
	case 2: return p[degree-u][degree-v];
	default: return p[v][degree-u];
    }
}

Curve
cell_edge(const Net &p, int side)
{
    Curve c;
    for (int i = 0; i < order; ++i)
	c[i] = oriented(p,side,i,0);
    return c;
}

/* Interior arcs cancel in opposite directions. Reject ambiguous or
 * disconnected borders rather than projecting between unrelated sheets. */
bool
border(const std::vector<Net> &tiles, double guard, Border &rim)
{
    std::map<std::pair<Vertex,Vertex>, Curve> edges;
    for (const auto &p : tiles) {
	for (int side = 0; side < 4; ++side) {
	    const Curve c = cell_edge(p,side);
	    auto a = key(c.front()), b = key(c.back());
	    if (a == b || !edges.emplace(std::make_pair(a,b),c).second)
		return false;
	}
    }
    for (const auto &entry : edges) {
	auto rev = edges.find({entry.first.second,entry.first.first});
	if (rev == edges.end()) {
	    if (!rim.emplace(entry.first.first,entry.second).second)
		return false;
	} else {
	    for (int i = 0; i < order; ++i)
		if (entry.second[i].DistanceTo(rev->second[degree-i]) > guard)
		    return false;
	}
    }
    return !rim.empty();
}

/* Recover the length of each leading restriction from its endpoint
 * derivative, then check every control. Matching endpoints alone would
 * allow a different arc between them. */
bool
same_boundary(const std::vector<Net> &old_tiles, const std::vector<Net> &new_tiles,
	double guard)
{
    Border before, after;
    if (!border(old_tiles,guard,before) || !border(new_tiles,guard,after))
	return false;
    Vertex start = after.begin()->first;
    Vertex v = start;
    do {
	auto it = after.find(v);
	if (it == after.end())
	    return false;
	Curve tail = it->second;
	after.erase(it);
	Vertex end = key(tail.back());
	do {
	    auto part = before.find(v);
	    if (part == before.end())
		return false;
	    const Curve &c = part->second;
	    v = key(c.back());
	    Curve head = tail;
	    if (v != end) {
		const ON_3dVector d = tail[1]-tail[0];
		const double squared = d*d;
		if (!(squared > 0.0))
		    return false;
		const double t = ((c[1]-c[0])*d)/squared;
		if (!(t > 0 && t < 1))
		    return false;
		split(tail,t,head,tail);
	    }
	    for (int i = 0; i < order; ++i)
		if (head[i].DistanceTo(c[i]) > guard)
		    return false;
	    before.erase(part);
	} while (v != end);
    } while (v != start);
    return before.empty() && after.empty();
}

void
bisect(const Net &p, bool along_u, Net &a, Net &b)
{
    for (int i = 0; i < order; ++i) {
	if (!along_u) {
	    split(p[i],0.5,a[i],b[i]);
	    continue;
	}
	Curve c, l, r;
	for (int j = 0; j < order; ++j)
	    c[j] = p[j][i];
	split(c,0.5,l,r);
	for (int j = 0; j < order; ++j) {
	    a[j][i] = l[j];
	    b[j][i] = r[j];
	}
    }
}

double
extent(const Net &p, bool &along_u)
{
    double u = 0, v = 0;
    for (int i = 0; i < degree; ++i) {
	for (int j = 0; j < order; ++j) {
	    u = std::max(u,(p[i+1][j]-p[i][j]).LengthSquared());
	    v = std::max(v,(p[j][i+1]-p[j][i]).LengthSquared());
	}
    }
    along_u = u >= v;
    return std::max(u,v);
}

// Allow for errors in the control differences and the weighted sums
// of up to twelve derivative products per coefficient.
constexpr double control_roundoff = 32*ON_EPSILON;

/* Near a smooth boundary sample the two incident tangents can be
 * antiparallel. Never accept a spurious positive sign from subtracting
 * rounded world coordinates at such a corner. */
bool
resolved_corners(const Net &p, const ON_3dVector &axis, double uncertainty)
{
    for (int i : {0,degree}) {
	for (int j : {0,degree}) {
	    const ON_3dVector u = i ? p[i][j]-p[i-1][j] : p[1][j]-p[0][j];
	    const ON_3dVector v = j ? p[i][j]-p[i][j-1] : p[i][1]-p[i][0];
	    if (!(ON_CrossProduct(u,v)*axis > uncertainty*(u.Length()+v.Length())))
		return false;
	}
    }
    return true;
}

/* For thin patches, crossing every pair of derivative controls can be
 * too conservative. Multiply the (2,3) and (3,2) Bernstein bases to
 * get the actual signed Jacobian polynomial of bidegree (5,5). */
constexpr int jac_order = 2*degree;
using Jacobian = std::array<std::array<double,jac_order>,jac_order>;

bool
positive(const Jacobian &coeff, int depth)
{
    bool certified = true;
    for (const auto &row : coeff)
	for (double value : row)
	    if (!(value > 0.0))
		certified = false;
    if (certified)
	return true;
    if (!depth || !(coeff.front().front() > 0.0 && coeff.front().back() > 0.0 &&
		    coeff.back().front() > 0.0 && coeff.back().back() > 0.0))
	return false;

    // Transpose each split so successive bisections alternate directions
    // regardless of the physical aspect ratio of the parameter square.
    Jacobian left, right;
    for (int i = 0; i < jac_order; ++i) {
	auto row = coeff[i];
	for (int k = 0; k < jac_order; ++k) {
	    const int last = jac_order-1-k;
	    left[k][i] = row[0];
	    right[last][i] = row[last];
	    for (int j = 0; j < last; ++j)
		row[j] = 0.5*(row[j]+row[j+1]);
	}
    }
    return positive(left,depth-1) && positive(right,depth-1);
}

bool
positive_jacobian(const Net &p, const ON_3dVector &axis)
{
    double scale = 0.0;
    for (const auto &row : p)
	for (const auto &cv : row)
	    scale = std::max(scale,cv.MaximumCoordinate());
    if (!resolved_corners(p,axis,control_roundoff*scale))
	return false;
    constexpr double quadratic[] = {1,2,1};
    constexpr double cubic[] = {1,3,3,1};
    constexpr double quintic[] = {1,5,10,10,5,1};
    // Every u derivative pairs with every v derivative. Reuse their
    // lengths without changing the roundoff guard or summation order.
    ON_3dVector dv[order][degree];
    double length[order][degree];
    for (int k = 0; k < order; ++k) {
	for (int l = 0; l < degree; ++l) {
	    dv[k][l] = p[k][l+1]-p[k][l];
	    length[k][l] = dv[k][l].Length();
	}
    }
    Jacobian coeff{};
    for (int i = 0; i < degree; ++i) {
	for (int j = 0; j < order; ++j) {
	    const ON_3dVector du = p[i+1][j]-p[i][j];
	    const ON_3dVector n = ON_CrossProduct(axis,du);
	    const double guard = control_roundoff*du.Length();
	    for (int k = 0; k < order; ++k) {
		const double u = quadratic[i]*cubic[k]/quintic[i+k];
		for (int l = 0; l < degree; ++l) {
		    const double v = cubic[j]*quadratic[l]/quintic[j+l];
		    coeff[i+k][j+l] += u*v*(n*dv[k][l]-guard*length[k][l]);
		}
	    }
	}
    }
    return positive(coeff,2*jacobian_depth);
}

// Limit work, never accept an unresolved cell at the depth cap.
constexpr int overlap_depth = 20;
constexpr int comparisons_per_tile = 8192;

struct Range {
    double lo = std::numeric_limits<double>::max();
    double hi = -std::numeric_limits<double>::max();
};

Range
range(const Net &p, const Frame &frame, const ON_3dVector &direction)
{
    Range r;
    for (const auto &row : p) {
	for (const auto &cv : row) {
	    double h = (cv-frame.origin)*direction;
	    r.lo = std::min(r.lo,h);
	    r.hi = std::max(r.hi,h);
	}
    }
    return r;
}

bool
separate(const Net &a, const Net &b, const Frame &frame, const ON_3dVector &direction)
{
    const Range x = range(a,frame,direction), y = range(b,frame,direction);
    return x.hi+frame.guard < y.lo || y.hi+frame.guard < x.lo;
}

double
gap(const Net &a, const Net &b, const Frame &frame, const ON_3dVector &direction)
{
    const Range x = range(a,frame,direction), y = range(b,frame,direction);
    return std::max(x.hi-y.lo,y.hi-x.lo);
}

/* Equal oriented borders plus positive projected Jacobians give equal
 * coverage by winding number. At points with equal projection, subtracting
 * the same affine height function leaves the vertical difference unchanged.
 * Use the control hulls of these residuals to bound the entire overlap. */
bool
compare(const Net &a, const Net &b, const Frame &frame, double limit,
	int depth, int &work, double &bound)
{
    if (--work < 0)
	return false;
    if (separate(a,b,frame,frame.x) || separate(a,b,frame,frame.y))
	return true;
    double error = gap(a,b,frame,frame.z);
    if (error > limit) {
	const ON_3dVector n = ON_CrossProduct(a[degree][degree]-a[0][0],
		a[0][degree]-a[degree][0]);
	double dot = n*frame.z;
	if (dot > 0.0) {
	    ON_3dVector slope = n/dot;
	    error = std::min(error,gap(a,b,frame,slope)+frame.guard*slope.Length());
	}
    }
    if (error <= limit) {
	bound = std::max(bound,error);
	return true;
    }
    if (!depth)
	return false;
    Net l,r;
    bool u,v;
    if (extent(a,u) >= extent(b,v)) {
	bisect(a,u,l,r);
	return compare(l,b,frame,limit,depth-1,work,bound) &&
	    compare(r,b,frame,limit,depth-1,work,bound);
    }
    bisect(b,v,l,r);
    return compare(a,l,frame,limit,depth-1,work,bound) &&
	compare(a,r,frame,limit,depth-1,work,bound);
}

/* Newton is used only to obtain fitting targets. A missed projection
 * can cost a candidate but cannot certify one. */
bool
project(const ON_NurbsSurface &s, const ON_3dPoint &p, const Frame &frame, ON_3dPoint &hit)
{
    constexpr int max_steps = 12;
    double u = 0.5, v = 0.5;
    for (int step = 0; step < max_steps; ++step) {
	ON_3dVector a,b;
	if (!s.Ev1Der(u,v,hit,a,b))
	    return false;
	const ON_3dVector delta = p-hit;
	if (std::fabs(delta*frame.x) <= frame.guard && std::fabs(delta*frame.y) <= frame.guard)
	    return true;
	const double det = ON_CrossProduct(a,b)*frame.z;
	if (!(det > 0.0))
	    return false;
	double x = u + ON_CrossProduct(delta,b)*frame.z/det;
	double y = v + ON_CrossProduct(a,delta)*frame.z/det;
	if (!ON_IsValid(x) || !ON_IsValid(y))
	    return false;
	x = std::max(0.0,std::min(1.0,x));
	y = std::max(0.0,std::min(1.0,y));
	if (EQUAL(x,u) && EQUAL(y,v))
	    return false;
	u = x;
	v = y;
    }
    return false;
}

bool
solve_interior(const ON_NurbsSurface &seed, const std::vector<Sample> &samples,
	const std::vector<ON_3dPoint> &targets, ON_NurbsSurface &result)
{
    Patch patch;
    patch.surface = seed;
    const int nu = seed.CVCount(0), nv = seed.CVCount(1);
    patch.controls.resize(nu*nv);
    int variable = 0;
    for (int i = 1; i+1 < nu; ++i)
	for (int j = 1; j+1 < nv; ++j)
	    patch.controls[i*nv+j].push_back({variable++,1.0});
    NurbsSolve solver;
    Surfaces fitted;
    if (!solver.assemble({patch},samples) || !solver.solve(targets,fitted))
	return false;
    result = fitted.front();
    return true;
}

bool
fit_interior(const Surfaces &source, const ON_NurbsSurface &seed,
	const Frame &frame, ON_NurbsSurface &result)
{
    std::vector<Sample> samples;
    std::vector<ON_3dPoint> targets;
    // An oversampled interior grid leaves room for failed ray hits.
    for (int i = 1; i <= order; ++i) {
	for (int j = 1; j <= order; ++j) {
	    ON_2dPoint uv(double(i)/(order+1), double(j)/(order+1));
	    ON_3dPoint point = seed.PointAt(uv.x,uv.y), hit;
	    for (const auto &s : source) {
		if (!project(s,point,frame,hit))
		    continue;
		samples.push_back({0,uv,1.0});
		targets.push_back(hit);
		break;
	    }
	}
    }
    return solve_interior(seed,samples,targets,result);
}

} // namespace

bool
bicubic_regular(const ON_NurbsSurface &surface, ON_3dVector axis)
{
    Net net;
    return axis.IsValid() && axis.Unitize() && read_net(surface,net) &&
	positive_jacobian(net,axis);
}

namespace {

constexpr int rim_count = 6;
constexpr int center_id = rim_count;
constexpr int ring_start = center_id + 1;
using TrianglePoints = std::array<ON_3dPoint,ring_start+rim_count>;

ON_3dPoint
centroid(const TrianglePoints &p)
{
    return p[0] + ((p[2]-p[0])+(p[4]-p[0]))/3.0;
}

bool
valid_arc(const Curve &c, const Curve &next, double &scale)
{
    for (const auto &p : c) {
	if (!p.IsValid())
	    return false;
	scale = std::max(scale,p.MaximumCoordinate());
    }
    return key(c.back()) == key(next.front());
}

double
control_gap(const Net &a, const Net &b)
{
    double error = 0.0;
    for (int i = 0; i < order; ++i)
	for (int j = 0; j < order; ++j)
	    error = std::max(error,a[i][j].DistanceTo(b[i][j]));
    return error;
}

template <typename Rows>
bool
valid_rim(const Rows &boundary, double &scale)
{
    for (size_t i = 0; i < boundary.size(); ++i)
	if (!valid_arc(boundary[i],boundary[(i+1)%boundary.size()],scale))
	    return false;
    return true;
}

ON_NurbsSurface
cell_surface(const ON_3dPoint &a, const ON_3dPoint &b, const ON_3dPoint &c,
	const ON_3dPoint &d, const Curve *bottom = nullptr, const Curve *left = nullptr,
	const Curve *top = nullptr, const Curve *right = nullptr)
{
    auto s = FittingSurface::initNurbs4Corners(order,a,b,c,d);
    // Pin corners explicitly. A lerp at t=1 can differ by an ulp,
    // preventing cancellation of oppositely oriented edge keys.
    if (!s.SetCV(0,0,a) || !s.SetCV(degree,0,b) ||
	    !s.SetCV(degree,degree,c) || !s.SetCV(0,degree,d))
	return {};
    for (int j = 1; j < degree; ++j) {
	if (bottom && !s.SetCV(j,0,(*bottom)[j]))
	    return {};
	if (top && !s.SetCV(j,degree,(*top)[degree-j]))
	    return {};
	if (right && !s.SetCV(degree,j,(*right)[j]))
	    return {};
	if (left && !s.SetCV(0,j,(*left)[degree-j]))
	    return {};
    }
    return s;
}

} // namespace

bool
seed_triangle(const std::array<ON_3dPoint,3> &triangle,
	const std::array<Curve,rim_count> &boundary,
	double tolerance, std::vector<TrianglePatch> &result)
{
    if (!ON_IsValid(tolerance) || !(tolerance > 0.0))
	return false;
    TrianglePoints planar, curved;
    double scale = 0.0;
    for (int i = 0; i < 3; ++i) {
	if (!triangle[i].IsValid())
	    return false;
	planar[2*i] = triangle[i];
	planar[2*i+1] = blend(triangle[i],triangle[(i+1)%3],0.5);
	scale = std::max(scale,triangle[i].MaximumCoordinate());
    }
    ON_3dVector axis = ON_CrossProduct(planar[2]-planar[0],planar[4]-planar[0]);
    if (!axis.Unitize())
	return false;
    if (!valid_rim(boundary,scale))
	return false;
    for (int i = 0; i < rim_count; ++i)
	curved[i] = boundary[i].front();
    // Allow for cancellation in endpoint differences and degree elevation.
    const double guard = control_roundoff*scale;
    planar[center_id] = centroid(planar);
    curved[center_id] = centroid(curved);
    std::vector<TrianglePatch> candidate;
    auto append = [&](const std::array<int,4> &q, int bottom, int left) {
	auto surface = cell_surface(curved[q[0]],curved[q[1]],curved[q[2]],curved[q[3]],
		bottom < 0 ? nullptr : &boundary[bottom],left < 0 ? nullptr : &boundary[left]);
	Net net, reference;
	if (!read_net(surface,net) || !positive_jacobian(net,axis) ||
		!read_net(cell_surface(planar[q[0]],planar[q[1]],planar[q[2]],planar[q[3]]),reference))
	    return false;
	const double error = control_gap(net,reference);
	if (!(error+guard <= tolerance))
	    return false;
	candidate.push_back({q,surface,error+guard});
	return true;
    };
    auto fan = [&](int offset) {
	for (int i = 0; i < rim_count; i += 2) {
	    const int prev = (i+rim_count-1)%rim_count;
	    if (!append({offset+i,offset+i+1,center_id,offset+prev},
			offset ? -1 : i,offset ? -1 : prev))
		return false;
	}
	return true;
    };
    if (!fan(0)) {
	// Split a straight-through turn between two different patches.
	// The same homothety on the reference triangle gives a gap-free
	// planar partition and preserves the control-difference bound.
	candidate.clear();
	for (int i = 0; i < rim_count; ++i) {
	    planar[ring_start+i] = blend(planar[i],planar[center_id],0.5);
	    curved[ring_start+i] = blend(curved[i],curved[center_id],0.5);
	}
	for (int i = 0; i < rim_count; ++i) {
	    const int next = (i+1)%rim_count;
	    if (!append({i,next,ring_start+next,ring_start+i},i,-1))
		return false;
	}
	if (!fan(ring_start))
	    return false;
    }
    result.swap(candidate);
    return true;
}

namespace {

/* Check the oriented chain explicitly. Positive projected faces with
 * this single convex border cover its interior once by winding number.
 * Reject even a tiny inverted face, a slit or an unaccounted boundary. */
bool
disk_projection(const std::vector<ON_3dPoint> &p,
	const std::vector<std::array<int,3>> &faces, size_t n,
	double guard, ON_3dVector &axis)
{
    if (n > p.size() || faces.size() != 2*p.size()-n-2)
	return false;
    using Edge = std::pair<int,int>;
    std::set<Edge> edges;
    std::vector<bool> used(p.size());
    axis = ON_3dVector::ZeroVector;
    for (const auto &t : faces) {
	for (int v : t) {
	    if (v < 0 || size_t(v) >= p.size())
		return false;
	    used[v] = true;
	}
	for (int j = 0; j < 3; ++j)
	    if (!edges.emplace(t[j],t[(j+1)%3]).second)
		return false;
	axis += ON_CrossProduct(p[t[1]]-p[t[0]],p[t[2]]-p[t[0]]);
    }
    if (!axis.Unitize() || std::find(used.begin(),used.end(),false) != used.end())
	return false;
    auto forward = [&](size_t i, size_t j, size_t k) {
	const auto u = p[j]-p[i], v = p[k]-p[i];
	return ON_CrossProduct(u,v)*axis > guard*(u.Length()+v.Length());
    };
    for (const auto &t : faces)
	if (!forward(t[0],t[1],t[2]))
	    return false;
    for (size_t i = 0; i < n; ++i) {
	const size_t next = (i+1)%n;
	if (!edges.erase(Edge(int(i),int(next))) || !forward(i,next,(i+2)%n))
	    return false;
    }
    for (const auto &e : edges)
	if (!edges.count(Edge(e.second,e.first)))
	    return false;

    // Local turns alone would admit winding stars. All rays from the
    // first vertex must lie in one half-plane in strictly angular order.
    for (size_t i = 2; i < n; ++i)
	if (!forward(0,1,i) || !forward(0,i-1,i))
	    return false;
    return true;
}

} // namespace

bool
seed_disk(const std::vector<ON_3dPoint> &vertices,
	const std::vector<std::array<int,3>> &triangles,
	const std::vector<Curve> &boundary, double tolerance,
	Surfaces &result, double &bound)
{
    const size_t n = boundary.size()/2;
    if (n < 3 || 2*n != boundary.size() || !(tolerance > 0.0) ||
	    !ON_IsValid(tolerance) || vertices.size() > size_t(std::numeric_limits<int>::max()))
	return false;
    double scale = 0.0;
    for (const auto &p : vertices) {
	if (!p.IsValid())
	    return false;
	scale = std::max(scale,p.MaximumCoordinate());
    }
    if (!valid_rim(boundary,scale))
	return false;
    const double guard = control_roundoff*scale;
    ON_3dVector axis;
    if (!disk_projection(vertices,triangles,n,guard,axis))
	return false;

    const auto &origin = vertices.front();
    Range heights;
    for (const auto &p : vertices) {
	double h = (p-origin)*axis;
	heights.lo = std::min(heights.lo,h);
	heights.hi = std::max(heights.hi,h);
    }
    // Use the same convex weights for the two centers. Incremental
    // averaging avoids summing large world coordinates.
    ON_3dPoint center = origin, moved = boundary.front().front();
    for (size_t i = 1; i < n; ++i) {
	center = blend(center,vertices[i],1.0/(i+1));
	moved = blend(moved,boundary[2*i].front(),1.0/(i+1));
    }
    Surfaces candidate;
    candidate.reserve(n);
    double worst = 0.0;
    for (size_t i = 0; i < n; ++i) {
	const size_t prev = (i+n-1)%n;
	const auto &bottom = boundary[2*i], &left = boundary[2*prev+1];
	const auto &v = vertices[i];
	auto flat = cell_surface(v,blend(v,vertices[(i+1)%n],0.5),
		center,blend(v,vertices[prev],0.5));
	auto curved = cell_surface(bottom.front(),bottom.back(),moved,left.front(),&bottom,&left);
	Net ref, net;
	if (!read_net(flat,ref) || !positive_jacobian(ref,axis) ||
		!read_net(curved,net) || !positive_jacobian(net,axis))
	    return false;

	// Each bilinear reference point projects onto a source triangle,
	// and vice versa. Its source height lies between the two slab
	// extremes. For either extreme the displacement is bicubic, so
	// its norm is bounded by the largest control displacement.
	for (int u = 0; u < order; ++u) {
	    for (int w = 0; w < order; ++w) {
		const auto &a = ref[u][w];
		const double h = (a-origin)*axis;
		for (double end : {heights.lo,heights.hi}) {
		    const double d = (net[u][w]-a + axis*(h-end)).Length();
		    if (!(d+guard <= tolerance))
			return false;
		    worst = std::max(worst,d+guard);
		}
	    }
	}
	candidate.push_back(std::move(curved));
    }
    result.swap(candidate);
    bound = worst;
    return true;
}

bool
chart_subdivisions(const std::vector<std::array<int,4>> &cells,
	std::vector<bool> &split)
{
    // Opposite sides must have equal row counts. Each side has one
    // opposite per incident cell, so these components are paths or cycles.
    std::vector<std::array<int,2>> opposite(split.size(), {-1,-1});
    std::vector<int> pending;
    for (const auto &cell : cells) {
	for (int i = 0; i < 4; ++i) {
	    const int e = cell[i];
	    if (e < 0 || size_t(e) >= split.size() ||
		    e == cell[(i+1)%4] || e == cell[(i+2)%4])
		return false;
	    auto &links = opposite[e];
	    if (links[1] >= 0)
		return false;
	    if (links[0] < 0 && split[e])
		pending.push_back(e);
	    links[links[0] < 0 ? 0 : 1] = cell[(i+2)%4];
	}
    }
    for (size_t i = 0; i < pending.size(); ++i) {
	for (int e : opposite[pending[i]]) {
	    if (e < 0 || split[e])
		continue;
	    split[e] = true;
	    pending.push_back(e);
	}
    }
    return true;
}

namespace {

/* The projected reference fan covers the same polygon as the source
 * triangles. Each point is a convex combination of the four original
 * vertices. Its lift to the source is the smaller absolute lift to the
 * two planes. The pair of absolute lifts is bounded componentwise by
 * a convex combination of the four corner pairs on this tile.
 *
 * The minimum of the two coordinates is linear on either side of
 * x=y. Check hull vertices and all segment crossings with that line. */
double
fan_lift(const Net &flat, const ON_3dPoint &origin,
	const ON_3dVector &first, const ON_3dVector &second)
{
    std::array<std::array<double,2>,4> heights;
    size_t count = 0;
    double bound = 0.0;
    for (int i : {0,degree}) {
	for (int j : {0,degree}) {
	    const auto d = flat[i][j]-origin;
	    const double a = std::fabs(d*first), b = std::fabs(d*second);
	    bound = std::max(bound,std::min(a,b));
	    for (size_t k = 0; k < count; ++k) {
		const auto &p = heights[k];
		const double x = a-b, y = p[0]-p[1];
		if ((x > 0 && y < 0) || (x < 0 && y > 0)) {
		    const double t = x/(x-y);
		    bound = std::max(bound,(1-t)*a+t*p[0]);
		}
	    }
	    heights[count++] = {a,b};
	}
    }
    return bound;
}

using CellEdges = std::array<int,4>;

int
split_count(const CellEdges &cell, const std::vector<bool> &split)
{
    return int(split[cell[0]])+int(split[cell[1]])+int(split[cell[2]])+int(split[cell[3]]);
}

int
tile_count(const CellEdges &cell, const std::vector<bool> &split)
{
    const int count = split_count(cell,split);
    if (!count)
	return 1;
    if (count == 2)
	return split[cell[0]] == split[cell[2]] ? 2 : 3;
    return 4;
}

} // namespace

bool
chart_transitions(const std::vector<CellEdges> &cells, std::vector<bool> &split)
{
    std::vector<bool> straight = split;
    if (!chart_subdivisions(cells,straight))
	return false;
    const size_t outside = cells.size();
    std::vector<std::array<size_t,2>> uses(split.size(), {outside,outside});
    for (size_t f = 0; f < cells.size(); ++f) {
	for (int e : cells[f]) {
	    auto &pair = uses[e];
	    pair[pair[0] == outside ? 0 : 1] = f;
	}
    }
    auto neighbor = [&](size_t f, int e) {
	const auto &pair = uses[e];
	return pair[0] == f ? pair[1] : pair[0];
    };

    // A quad tiling has even boundary length. An added midpoint
    // changes the parity on both incident cells. Find a shortest path
    // of free sides to another odd cell or to the exterior. The path
    // toggles just its endpoints. All-split is always feasible, so a
    // closed remaining component cannot have just one odd cell.
    std::vector<bool> routed = split;
    std::vector<size_t> visited(outside,outside);
    std::vector<int> incoming(outside,-1);
    std::vector<size_t> queue;
    for (size_t start = 0; start < cells.size(); ++start) {
	if (!(split_count(cells[start],routed)%2))
	    continue;
	queue.clear();
	queue.push_back(start);
	visited[start] = start;
	incoming[start] = -1;
	bool found = false;
	for (size_t i = 0; i < queue.size() && !found; ++i) {
	    size_t f = queue[i];
	    const auto &cell = cells[f];
	    // Prefer continuing straight among equal-length choices.
	    int first = 0;
	    for (int k = 0; k < 4; ++k)
		if (cell[k] == incoming[f] || (f == start && routed[cell[k]]))
		    first = (k+2)%4;
	    for (int k = 0; k < 4; ++k) {
		const int e = cell[(k+first)%4];
		if (routed[e])
		    continue;
		const size_t next = neighbor(f,e);
		if (next != outside && visited[next] == start)
		    continue;
		if (next == outside || split_count(cells[next],routed)%2) {
		    routed[e] = true;
		    while (f != start) {
			const int prev = incoming[f];
			routed[prev] = true;
			f = neighbor(f,prev);
		    }
		    found = true;
		    break;
		}
		visited[next] = start;
		incoming[next] = e;
		queue.push_back(next);
	    }
	}
	if (!found)
	    return false;
    }

    // A routing choice affects both owners of every changed side.
    // Compare independently on components joined by those sides.
    std::fill(visited.begin(),visited.end(),outside);
    for (size_t start = 0; start < cells.size(); ++start) {
	if (visited[start] != outside)
	    continue;
	queue.clear();
	queue.push_back(start);
	visited[start] = start;
	size_t before = 0, after = 0;
	for (size_t i = 0; i < queue.size(); ++i) {
	    const size_t f = queue[i];
	    before += tile_count(cells[f],straight);
	    after += tile_count(cells[f],routed);
	    for (int e : cells[f]) {
		if (straight[e] == routed[e])
		    continue;
		const size_t next = neighbor(f,e);
		if (next == outside || visited[next] != outside)
		    continue;
		visited[next] = start;
		queue.push_back(next);
	    }
	}
	if (after < before)
	    for (size_t f : queue)
		for (int e : cells[f])
		    straight[e] = routed[e];
    }
    split.swap(straight);
    return true;
}

bool
seed_quad(const std::array<ON_3dPoint,4> &vertices,
	const std::array<std::vector<Curve>,4> &sides,
	double tolerance, std::vector<ChartPatch> &result)
{
    if (!(tolerance > 0.0) || !ON_IsValid(tolerance))
	return false;
    const size_t nu = sides[0].size(), nv = sides[1].size();
    size_t splits = 0;
    for (const auto &side : sides) {
	if (side.size() != 1 && side.size() != 2)
	    return false;
	splits += side.size()-1;
    }
    if (splits%2)
	return false;
    const bool turn = nu != sides[2].size();
    double scale = 0.0;
    std::array<ON_3dPoint,4> corners;
    for (size_t k = 0; k < sides.size(); ++k) {
	if (!vertices[k].IsValid())
	    return false;
	scale = std::max(scale,vertices[k].MaximumCoordinate());
	const auto &side = sides[k];
	corners[k] = side.front().front();
	for (size_t i = 0; i < side.size(); ++i) {
	    const auto &c = side[i];
	    const auto &next = (i+1 < side.size()) ? side[i+1] : sides[(k+1)%4].front();
	    if (!valid_arc(c,next,scale))
		return false;
	}
    }
    const double guard = control_roundoff*scale;
    ON_3dVector axis = ON_CrossProduct(vertices[2]-vertices[0],vertices[3]-vertices[1]);
    if (!axis.Unitize())
	return false;
    for (int i = 0; i < 4; ++i) {
	const auto a = vertices[(i+1)%4]-vertices[i], b = vertices[(i+3)%4]-vertices[i];
	if (!(ON_CrossProduct(a,b)*axis > guard*(a.Length()+b.Length())))
	    return false;
    }

    // Lift the bilinear reference along the area normal to the two
    // triangle planes. The diagonal separates their projected domains.
    // The lift to the actual triangle is the smaller absolute lift:
    // min(h1*u*(1-v), h3*v*(1-u)). Its geometric mean bounds it
    // everywhere since u*(1-u) and v*(1-v) are at most 1/4.
    auto plane = [&](int i) {
	return ON_CrossProduct(vertices[i]-vertices[0],vertices[2]-vertices[0]);
    };
    const auto p1 = plane(3), p3 = plane(1);
    const double h1 = std::fabs(((vertices[1]-vertices[0])*p1)/(p1*axis));
    const double h3 = std::fabs(((vertices[3]-vertices[0])*p3)/(p3*axis));
    const double warp = 0.25*std::sqrt(h1)*std::sqrt(h3);
    if (!(warp+guard <= tolerance))
	return false;

    std::vector<ChartPatch> candidate;
    if (turn) {
	const auto slope1 = p1/(p1*axis), slope3 = p3/(p3*axis);
	if (!slope1.IsValid() || !slope3.IsValid())
	    return false;
	const double margin = guard*std::max(slope1.Length(),slope3.Length());
	// Two incident splits form a hexagon. The three spokes must
	// end at both midpoints and the opposite corner. Their centroid
	// gives three convex reference quads without another edge split.
	int first = 0;
	while (sides[first].size() != 2 || sides[(first+1)%4].size() != 2)
	    ++first;
	const int second = (first+1)%4, last = (first+3)%4;
	auto hub = [](const ON_3dPoint &a, const ON_3dPoint &b, const ON_3dPoint &c) {
	    return a+((b-a)+(c-a))/3.0;
	};
	const auto &a = sides[first][1].front(), &b = sides[second][1].front();
	const auto center = hub(a,b,corners[last]);
	const auto mid_a = blend(vertices[first],vertices[second],0.5);
	const auto mid_b = blend(vertices[second],vertices[(second+1)%4],0.5);
	const auto ref_center = hub(mid_a,mid_b,vertices[last]);
	for (int k = 0; k < 3; ++k) {
	    const int v = (first+k)%4, prev = (v+3)%4;
	    const auto &bottom = sides[v].front(), &left = sides[prev].back();
	    const auto &next_ref = k == 0 ? mid_a : (k == 1 ? mid_b : vertices[last]);
	    const auto &prev_ref = k == 0 ? vertices[last] : (k == 1 ? mid_a : mid_b);
	    const auto ref = cell_surface(vertices[v],next_ref,ref_center,prev_ref);
	    const auto s = cell_surface(corners[v],bottom.back(),center,left.front(),&bottom,&left);
	    Net flat,net;
	    if (!read_net(ref,flat) || !positive_jacobian(flat,axis) ||
		    !read_net(s,net) || !positive_jacobian(net,axis))
		return false;

	    const double lift = fan_lift(flat,vertices[0],slope1,slope3);
	    const double error = lift+control_gap(flat,net)+margin;
	    if (!(error <= tolerance))
		return false;
	    const int next_id = k == 2 ? last : 4+v;
	    const int prev_id = k == 0 ? last : 4+prev;
	    candidate.push_back({s,error,{v,next_id,8,prev_id}});
	}
	result.swap(candidate);
	return true;
    }

    auto grid = [](const std::array<ON_3dPoint,4> &p, double u, double v) {
	return blend(blend(p[0],p[1],u),blend(p[3],p[2],u),v);
    };
    auto point = [&](size_t x, size_t y) {
	if (!y)
	    return x < nu ? sides[0][x].front() : corners[1];
	if (y == nv)
	    return x ? sides[2][nu-x].front() : corners[3];
	if (!x)
	    return sides[3][nv-y].front();
	if (x == nu)
	    return sides[1][y].front();
	return grid(corners,double(x)/nu,double(y)/nv);
    };
    // Corners, side midpoints and center use the same IDs in both layouts.
    constexpr int ids[3][3] = {{0,4,1},{7,8,5},{3,6,2}};
    auto id = [&](size_t i, size_t j) { return ids[2*j/nv][2*i/nu]; };
    candidate.reserve(nu*nv);
    for (size_t j = 0; j < nv; ++j) {
	for (size_t i = 0; i < nu; ++i) {
	    const double u0 = double(i)/nu, u1 = double(i+1)/nu;
	    const double v0 = double(j)/nv, v1 = double(j+1)/nv;
	    const Curve *bottom = j ? nullptr : &sides[0][i];
	    const Curve *right = i+1 < nu ? nullptr : &sides[1][j];
	    const Curve *top = j+1 < nv ? nullptr : &sides[2][nu-1-i];
	    const Curve *left = i ? nullptr : &sides[3][nv-1-j];
	    auto s = cell_surface(point(i,j),point(i+1,j),point(i+1,j+1),point(i,j+1),
		    bottom,left,top,right);
	    Net net;
	    if (!read_net(s,net) || !positive_jacobian(net,axis))
		return false;
	    double delta = 0.0;
	    for (int u = 0; u < order; ++u) {
		for (int v = 0; v < order; ++v) {
		    const auto p = grid(vertices,(i+double(u)/degree)/nu,(j+double(v)/degree)/nv);
		    delta = std::max(delta,p.DistanceTo(net[u][v]));
		}
	    }
	    const double local = std::min({warp,h1*u1*(1-v0),h3*v1*(1-u0)});
	    const double error = delta+local+guard;
	    if (!(error <= tolerance))
		return false;
	    candidate.push_back({s,error,{id(i,j),id(i+1,j),id(i+1,j+1),id(i,j+1)}});
	}
    }
    result.swap(candidate);
    return true;
}

bool
fit_bicubic_disk(const Surfaces &source, const Surfaces &layout, ON_3dVector axis,
	double tolerance, Surfaces &result, double &bound)
{
    if (source.empty() || layout.empty() || !ON_IsValid(tolerance) ||
	    !(tolerance > 0.0) || !axis.IsValid() || !axis.Unitize())
	return false;
    Frame frame;
    frame.z = axis;
    if (!frame.x.PerpendicularTo(axis) || !frame.x.Unitize())
	return false;
    frame.y = ON_CrossProduct(axis,frame.x);
    std::vector<Net> old(source.size()), seeds(layout.size());
    double scale = 0.0;
    auto load = [&](const Surfaces &surfaces, std::vector<Net> &nets) {
	for (size_t i = 0; i < surfaces.size(); ++i) {
	    if (!read_net(surfaces[i],nets[i]))
		return false;
	    for (const auto &row : nets[i])
		for (const auto &p : row)
		    scale = std::max(scale,p.MaximumCoordinate());
	}
	return true;
    };
    if (!load(source,old) || !load(layout,seeds))
	return false;
    frame.origin = old.front()[0][0];
    // Allow for de Casteljau evaluation and independent restriction of
    // neighboring curves in world coordinates.
    frame.guard = projection_roundoff*scale;
    const double limit = tolerance-frame.guard;
    if (!(limit > 0) || !same_boundary(old,seeds,frame.guard))
	return false;

    for (const auto &net : old)
	if (!positive_jacobian(net,axis))
	    return false;
    Surfaces candidate;
    double worst = 0.0;
    for (size_t i = 0; i < layout.size(); ++i) {
	auto accept = [&](const Net &net) {
	    if (!positive_jacobian(net,axis))
		return false;
	    int work = comparisons_per_tile;
	    double error = 0;
	    for (const auto &p : old)
		if (!compare(p,net,frame,limit,overlap_depth,work,error))
		    return false;
	    worst = std::max(worst,error);
	    return true;
	};
	ON_NurbsSurface fitted;
	Net patch;
	if (fit_interior(source,layout[i],frame,fitted) && read_net(fitted,patch) && accept(patch))
	    candidate.push_back(fitted);
	else if (accept(seeds[i]))
	    candidate.push_back(layout[i]);
	else
	    return false;
    }
    result.swap(candidate);
    bound = worst+frame.guard;
    return true;
}

namespace {

using Triangle = std::array<ON_3dPoint,3>;

// Rotate a local grid so the moving vertex is always (0,0).
std::pair<int,int>
rotated(int corner, int u, int v)
{
    switch (corner) {
	case 0: return {u,v};
	case 1: return {degree-v,u};
	case 2: return {degree-u,degree-v};
	default: return {v,degree-u};
    }
}

struct Sector {
    int corner;
    Net net;
    double chord;
    double tangent;
};

/* Each limiting corner suggests a half-plane of ascent directions.
 * Bisect their intersection if it has positive width. This only
 * proposes a direction; the reprojected step is tested separately. */
struct Ascent {
    ON_3dVector first = ON_3dVector::ZeroVector;
    ON_3dVector low = first, high = first;
    double lower = 0.0, upper = 0.0;

    void add(ON_3dVector g, const ON_3dVector &axis)
    {
	g -= axis*(g*axis);
	if (!g.Unitize())
	    return;
	if (first.IsZero()) {
	    first = low = high = g;
	    return;
	}
	const double angle = std::atan2(ON_CrossProduct(first,g)*axis,first*g);
	if (angle < lower) {
	    lower = angle;
	    low = g;
	}
	if (angle > upper) {
	    upper = angle;
	    high = g;
	}
    }
};

/* Scaled area penalizes both skew and unequal lengths. Check both the
 * linear control mesh and the actual Bezier tangents at its corners. */
double
corner_quality(const Net &p, int step, const ON_3dVector &axis, Ascent *ascent = nullptr)
{
    std::array<ON_3dVector,4> gradients;
    size_t count = 0;
    double worst = 1.0;
    for (int i : {0,degree}) {
	for (int j : {0,degree}) {
	    const auto u = i ? p[i][j]-p[i-step][j] : p[step][j]-p[i][j];
	    const auto v = j ? p[i][j]-p[i][j-step] : p[i][step]-p[i][0];
	    const auto n = ON_CrossProduct(u,v);
	    if (!(n*axis > 0.0))
		return 0.0;
	    const double q = 2*n.Length()/(u.LengthSquared()+v.LengthSquared());
	    if (q > worst)
		continue;
	    if (q < worst)
		count = 0;
	    worst = q;
	    if (ascent && (!i || !j)) {
		// Only edges incident to (0,0) change. Positive scalar
		// factors in the derivative do not affect the half-plane.
		const auto normal = n/n.Length();
		auto g = ON_3dVector::ZeroVector;
		if (!j)
		    g += u*q-ON_CrossProduct(v,normal);
		if (!i)
		    g += v*q-ON_CrossProduct(normal,u);
		gradients[count++] = g;
	    }
	}
    }
    for (size_t i = 0; i < count; ++i)
	ascent->add(gradients[i],axis);
    return worst;
}

/* Search only this vertex's source triangles. Accept duplicate hits on
 * a common edge but never choose between different sheets by distance. */
bool
local_hit(const std::vector<Triangle> &support, const ON_3dPoint &target,
	const Frame &frame, ON_3dPoint &point)
{
    bool found = false;
    for (const auto &t : support) {
	const auto u = t[1]-t[0], v = t[2]-t[0], w = target-t[0];
	const double det = ON_CrossProduct(u,v)*frame.z;
	if (!(det > frame.guard*(u.Length()+v.Length())))
	    return false;
	const double a = (ON_CrossProduct(w,v)*frame.z)/det;
	const double b = (ON_CrossProduct(u,w)*frame.z)/det;
	if (!(a >= 0.0 && b >= 0.0 && a+b <= 1.0))
	    continue;
	const auto hit = t[0]+u*a+v*b;
	if (!hit.IsValid() || (found && point.DistanceTo(hit) > frame.guard))
	    return false;
	found = true;
	point = hit;
    }
    return found;
}

// The bilinear displacement vanishes on the two outer sides and
// restricts to the same linear displacement on both copies of a spoke.
Net
shift_corner(const Net &p, const ON_3dPoint &point)
{
    Net moved = p;
    const auto delta = point-p[0][0];
    for (int i = 0; i < degree; ++i)
	for (int j = 0; j < degree; ++j)
	    moved[i][j] += delta*(double((degree-i)*(degree-j))/(degree*degree));
    moved[0][0] = point;
    return moved;
}

} // namespace

bool
smooth_chart_vertex(int vertex, const std::vector<Triangle> &support,
	double tolerance, std::vector<ChartPatch> &ring)
{
    if (vertex < 0 || ring.size() < 3 || support.empty() ||
	    !ON_IsValid(tolerance) || !(tolerance > 0.0))
	return false;
    double spent = 0.0, scale = 0.0;
    for (const auto &t : support) {
	for (const auto &p : t) {
	    if (!p.IsValid())
		return false;
	    scale = std::max(scale,p.MaximumCoordinate());
	}
    }
    Frame frame;
    frame.z = ON_3dVector::ZeroVector;
    std::vector<Sector> sectors(ring.size());
    std::map<int,size_t> outgoing;
    std::set<int> diagonals;
    ON_3dVector mean = ON_3dVector::ZeroVector;
    for (size_t k = 0; k < ring.size(); ++k) {
	const auto &tile = ring[k];
	const auto &q = tile.corners;
	const auto at = std::find(q.begin(),q.end(),vertex);
	Net net;
	if (at == q.end() || !read_net(tile.surface,net) ||
		!(tile.bound >= 0.0 && tile.bound < tolerance))
	    return false;
	spent = std::max(spent,tile.bound);
	auto &sector = sectors[k];
	const int c = sector.corner = int(at-q.begin());
	if (!outgoing.emplace(q[(c+1)%4],k).second ||
		!diagonals.insert(q[(c+2)%4]).second)
	    return false;
	auto &p = sector.net;
	for (int i = 0; i < order; ++i) {
	    for (int j = 0; j < order; ++j) {
		auto ij = rotated(c,i,j);
		p[i][j] = net[ij.first][ij.second];
		scale = std::max(scale,p[i][j].MaximumCoordinate());
	    }
	}
	if (!k)
	    frame.origin = p[0][0];
	if (key(frame.origin) != key(p[0][0]))
	    return false;
	const auto u = p[degree][0]-frame.origin;
	mean += u;
	frame.z += ON_CrossProduct(u,p[0][degree]-frame.origin);
    }
    for (int id : diagonals)
	if (id < 0 || id == vertex || outgoing.count(id))
	    return false;
    if (!frame.z.Unitize() || !frame.x.PerpendicularTo(frame.z) || !frame.x.Unitize())
	return false;
    frame.y = ON_CrossProduct(frame.z,frame.x);
    frame.guard = projection_roundoff*scale;
    const double limit = tolerance-spent-frame.guard;
    if (!(limit > 0))
	return false;

    // Consume exactly one closed link. Refuse open boundaries, pinches
    // and curved spokes even when a caller accidentally selects one.
    size_t current = 0, weakest = 0;
    double minimum = 1.0, initial = 0.0;
    double shortest = std::numeric_limits<double>::max();
    Ascent ascent;
    for (size_t k = 0; k < ring.size(); ++k) {
	auto &s = sectors[current];
	const int id = ring[current].corners[(s.corner+3)%4];
	const auto it = outgoing.find(id);
	if (id < 0 || id == vertex || it == outgoing.end())
	    return false;
	const auto &next = sectors[it->second].net;
	if (key(s.net[0][degree]) != key(next[degree][0]))
	    return false;
	shortest = std::min(shortest,frame.origin.DistanceTo(s.net[0][degree]));
	for (int i = 0; i < order; ++i) {
	    const auto &p = s.net[0][i];
	    if (p.DistanceTo(next[i][0]) > frame.guard ||
		    p.DistanceTo(blend(frame.origin,s.net[0][degree],double(i)/degree)) > frame.guard)
		return false;
	}
	s.chord = corner_quality(s.net,degree,frame.z,&ascent);
	s.tangent = corner_quality(s.net,1,frame.z,&ascent);
	const double quality = std::min(s.chord,s.tangent);
	if (!(quality > 0.0) || !positive_jacobian(s.net,frame.z))
	    return false;
	initial += quality;
	if (quality < minimum) {
	    weakest = current;
	    minimum = quality;
	}
	current = it->second;
	outgoing.erase(it);
    }
    if (current != 0)
	return false;

    // A centroid can already be stationary at a poor corner. Also
    // try the location completing a square on the weakest sector.
    const auto &p = sectors[weakest].net;
    const auto a = p[degree][0]-frame.origin, b = p[0][degree]-frame.origin;
    std::vector<ON_3dVector> directions = {mean/double(ring.size()),
	(a+b+ON_CrossProduct(frame.z,b-a))*0.5};
    auto bisector = ascent.low+ascent.high;
    if (ascent.upper-ascent.lower < ON_PI && bisector.Unitize())
	directions.push_back(bisector*shortest);
    constexpr int halvings = 8;
    constexpr double min_mean_gain = 1.0e-6;
    const double improvement = min_mean_gain*double(ring.size());
    double best = initial;
    double charge = 0.0;
    std::vector<Net> chosen, trial(ring.size());
    for (const auto &direction : directions) {
	double step = 1.0;
	for (int pass = 0; pass <= halvings; ++pass, step *= 0.5) {
	    ON_3dPoint point;
	    if (!local_hit(support,frame.origin+direction*step,frame,point))
		continue;
	    const double move = point.DistanceTo(frame.origin);
	    if (!(move > frame.guard))
		continue;
	    double quality = 0.0;
	    for (size_t k = 0; k < sectors.size(); ++k) {
		const auto &s = sectors[k];
		auto &net = trial[k];
		net = shift_corner(s.net,point);
		const double chord = corner_quality(net,degree,frame.z);
		const double tangent = corner_quality(net,1,frame.z);
		quality += std::min(chord,tangent);
		if (chord < s.chord || tangent < s.tangent) {
		    quality = 0.0;
		    break;
		}
	    }
	    if (!(quality > best+improvement) ||
		    !std::all_of(trial.begin(),trial.end(),[&](const Net &n) {
			return positive_jacobian(n,frame.z);
		    }))
		continue;

	    // Control displacement suffices for small steps. A larger
	    // tangential move can still leave the sheet unchanged, so
	    // compare the whole disk at equal projected coordinates.
	    double cost = move;
	    if (move > limit) {
		cost = 0;
		bool certified = true;
		for (const auto &net : trial) {
		    int work = comparisons_per_tile;
		    for (const auto &s : sectors) {
			if (!compare(s.net,net,frame,limit,overlap_depth,work,cost)) {
			    certified = false;
			    break;
			}
		    }
		    if (!certified)
			break;
		}
		if (!certified)
		    continue;
	    }
	    if (!(spent+cost+frame.guard <= tolerance))
		continue;
	    chosen = trial;
	    charge = spent+cost+frame.guard;
	    best = quality;
	    break;
	}
    }
    if (chosen.empty())
	return false;
    auto result = ring;
    for (size_t k = 0; k < result.size(); ++k) {
	for (int i = 0; i < degree; ++i) {
	    for (int j = 0; j < degree; ++j) {
		auto ij = rotated(sectors[k].corner,i,j);
		if (!result[k].surface.SetCV(ij.first,ij.second,chosen[k][i][j]))
		    return false;
	    }
	}
	result[k].bound = charge;
    }
    ring.swap(result);
    return true;
}

namespace {

using Breaks = std::vector<double>;

/* A surface chart is a tensor product. With fixed endpoints in each
 * direction we can fit all columns using one factorization, then fit
 * the rows. Express the reduced basis in the input Bernstein basis by
 * matching value and derivative at both ends of every old span. */
bool
fit_direction(const ON_NurbsSurface &s, int dir, const Breaks &breaks,
	const std::vector<int> &multiplicity, ON_NurbsSurface &out)
{
    const int p = multiplicity.front();
    Breaks knots;
    for (size_t i = 0; i < breaks.size(); ++i)
	knots.insert(knots.end(),multiplicity[i],breaks[i]);
    const int n = int(knots.size())-p+1;
    const int width = s.CVCount(1-dir);
    const int height = s.CVCount(dir);
    int count[] = {s.CVCount(0),s.CVCount(1)};
    int orders[] = {s.Order(0),s.Order(1)};
    count[dir] = n;
    orders[dir] = p+1;
    if (!out.Create(3,false,orders[0],orders[1],count[0],count[1]))
	return false;
    for (int i = 0; i < out.KnotCount(dir); ++i)
	if (!out.SetKnot(dir,i,knots[i]))
	    return false;
    for (int i = 0; i < out.KnotCount(1-dir); ++i)
	if (!out.SetKnot(1-dir,i,s.Knot(1-dir,i)))
	    return false;

    auto get = [&](int i, int j) {
	return s.CV(dir ? j : i,dir ? i : j);
    };
    auto set = [&](int i, int j, const ON_3dPoint &point) {
	return out.SetCV(dir ? j : i,dir ? i : j,point);
    };
    for (int j = 0; j < width; ++j)
	if (!set(0,j,ON_3dPoint(get(0,j))) || !set(n-1,j,ON_3dPoint(get(height-1,j))))
	    return false;
    if (n == 2)
	return out.IsValid();

    using Sparse = Eigen::SparseMatrix<double>;
    std::vector<Eigen::Triplet<double>> entries;
    // Center each line independently to avoid fitting large translations.
    Eigen::MatrixXd rhs(height-2,3*width);
    Eigen::RowVectorXd last(3*width);
    for (int i = 1; i < height; ++i) {
	for (int j = 0; j < width; ++j) {
	    const auto delta = ON_3dPoint(get(i,j))-ON_3dPoint(get(0,j));
	    for (int k = 0; k < 3; ++k) {
		if (i == height-1)
		    last(3*j+k) = delta[k];
		else
		    rhs(i-1,3*j+k) = delta[k];
	    }
	}
    }
    auto coefficient = [&](int i, int index, double value) {
	if (index == n-1)
	    rhs.row(i-1) -= value*last;
	else if (index > 0)
	    entries.emplace_back(i-1,index-1,value);
    };
    const int ord = p+1;
    for (size_t b = 1; b < breaks.size(); ++b) {
	const double a = breaks[b-1], h = breaks[b]-a;
	const int start = ON_NurbsSpanIndex(ord,n,knots.data(),a,1,0);
	if (start < 0 || start > n-ord)
	    return false;
	for (int side : {0,1}) {
	    const int i = degree*(int(b)-1+side);
	    const int sign = side ? -1 : 1;
	    double basis[order*order] = {};
	    if (!ON_EvaluateNurbsBasis(ord,knots.data()+start,breaks[b-1+side],basis) ||
		    !ON_EvaluateNurbsBasisDerivatives(ord,knots.data()+start,1,basis))
		return false;
	    for (int j = 0; j < ord; ++j) {
		if (!side && i > 0)
		    coefficient(i,start+j,basis[j]);
		coefficient(i+sign,start+j,basis[j]+sign*(h/degree)*basis[ord+j]);
	    }
	}
    }
    Sparse matrix(height-2,n-2);
    matrix.setFromTriplets(entries.begin(),entries.end());
    Eigen::SparseQR<Sparse,Eigen::COLAMDOrdering<int>> qr;
    qr.compute(matrix);
    if (qr.info() != Eigen::Success || qr.rank() != n-2)
	return false;
    const Eigen::MatrixXd solution = qr.solve(rhs);
    if (qr.info() != Eigen::Success || !solution.allFinite())
	return false;
    for (int j = 0; j < width; ++j) {
	const ON_3dPoint origin(get(0,j));
	for (int i = 1; i < n-1; ++i) {
	    const ON_3dVector offset(solution(i-1,3*j),solution(i-1,3*j+1),solution(i-1,3*j+2));
	    if (!set(i,j,origin+offset))
		return false;
	}
    }
    return out.IsValid();
}

/* Bound the difference surface at identical parameters. The convex
 * hull covers both distance directions, including the trim endpoints.
 * Subdivide only if the first hull is inconclusive. */
bool
bound_difference(const Net &delta, double limit, int depth, double &bound)
{
    double worst = 0.0;
    for (const auto &row : delta)
	for (const auto &p : row)
	    worst = std::max(worst,p.DistanceTo(ON_3dPoint::Origin));
    if (worst <= limit) {
	bound = std::max(bound,worst);
	return true;
    }
    if (!depth)
	return false;
    for (int i : {0,degree})
	for (int j : {0,degree})
	    if (delta[i][j].DistanceTo(ON_3dPoint::Origin) > limit)
		return false;
    bool along_u;
    extent(delta,along_u);
    Net a,b;
    bisect(delta,along_u,a,b);
    return bound_difference(a,limit,depth-1,bound) &&
	bound_difference(b,limit,depth-1,bound);
}

struct BicubicPartition {
    std::array<Breaks,2> breaks;
    double guard = 0.0;

    bool restore(ON_NurbsSurface &s) const
    {
	// Independently recover every original polynomial piece, even
	// when the fit removed an entire line of breaks.
	for (int d : {0,1}) {
	    if (s.Degree(d) < degree && !s.IncreaseDegree(d,degree))
		return false;
	    const auto &t = breaks[d];
	    for (size_t i = 1; i+1 < t.size(); ++i) {
		const int at = int(i)*degree;
		if (s.Knot(d,at+degree-1) > t[i] && !s.InsertKnot(d,t[i],degree))
		    return false;
	    }
	    if (s.KnotCount(d) != degree*int(t.size()))
		return false;
	    for (int i = 0; i < s.KnotCount(d); ++i)
		if (std::abs(s.Knot(d,i)-t[i/degree]) > 0.0)
		    return false;
	}
	return true;
    }
};

struct BicubicRegion : BicubicPartition {
    std::vector<Net> source;
    std::vector<ON_3dVector> axes;

    bool load(const ON_NurbsSurface &s, const std::vector<double> &bounds, double tolerance)
    {
	if (s.Dimension() != 3 || s.IsRational() || !s.IsValid())
	    return false;
	for (int d : {0,1}) {
	    if (s.Degree(d) != degree || s.KnotCount(d)%degree)
		return false;
	    for (int i = 0; i < s.KnotCount(d); i += degree) {
		const double t = s.Knot(d,i);
		if (s.Knot(d,i+degree-1) > t ||
			(i && !(t > breaks[d].back())))
		    return false;
		breaks[d].push_back(t);
	    }
	}
	const size_t nu = breaks[0].size()-1, nv = breaks[1].size()-1;
	if (nu*nv != bounds.size())
	    return false;
	double scale = 0;
	source.resize(bounds.size());
	axes.resize(bounds.size());
	for (size_t k = 0; k < bounds.size(); ++k) {
	    if (!(bounds[k] >= 0 && bounds[k] <= tolerance))
		return false;
	    auto &net = source[k];
	    for (int i = 0; i < order; ++i) {
		for (int j = 0; j < order; ++j) {
		    auto &p = net[i][j];
		    if (!s.GetCV(degree*int(k%nu)+i,degree*int(k/nu)+j,p) || !p.IsValid())
			return false;
		    scale = std::max(scale,p.MaximumCoordinate());
		}
	    }
	    auto &axis = axes[k];
	    axis = ON_CrossProduct(net[degree][degree]-net[0][0],net[0][degree]-net[degree][0]);
	    if (!axis.Unitize() || !positive_jacobian(net,axis))
		return false;
	}
	guard = projection_roundoff*scale;
	return true;
    }

    bool certify(ON_NurbsSurface s, const std::vector<double> &bounds, double tolerance,
	    double &upper, size_t *failed = nullptr) const
    {
	if (!restore(s))
	    return false;
	const int nu = int(breaks[0].size())-1;
	upper = 0.0;
	for (size_t k = 0; k < source.size(); ++k) {
	    if (failed)
		*failed = k;
	    const int u = degree*(int(k)%nu), v = degree*(int(k)/nu);
	    Net net,delta;
	    for (int i = 0; i < order; ++i) {
		for (int j = 0; j < order; ++j) {
		    auto &p = net[i][j];
		    if (!s.GetCV(u+i,v+j,p) || !p.IsValid())
			return false;
		    const auto diff = p-source[k][i][j];
		    const bool outer = (!u && !i) || (!v && !j) ||
			u+i == s.CVCount(0)-1 || v+j == s.CVCount(1)-1;
		    if (outer && diff.Length() > guard)
			return false;
		    delta[i][j] = ON_3dPoint(diff);
		}
	    }
	    constexpr int difference_depth = 10;
	    double cost = 0.0;
	    if (!bound_difference(delta,tolerance-bounds[k]-guard,difference_depth,cost) ||
		    !positive_jacobian(net,axes[k]))
		return false;
	    upper = std::max(upper,bounds[k]+cost+guard);
	}
	return upper <= tolerance;
    }
};

// Both boundary splines must permit the same change of speed.
// Cubic endpoint derivatives share a factor of three that cancels.
struct RailJoin {
    ON_3dVector left[2], right[2];

    RailJoin(const ON_NurbsSurface &s, int dir, size_t k)
    {
	for (int side : {0,1}) {
	    const int j = side*(s.CVCount(1-dir)-1);
	    auto at = [&](int offset) {
		const int i = degree*int(k)+offset;
		return ON_3dPoint(s.CV(dir ? j : i,dir ? i : j));
	    };
	    left[side] = at(0)-at(-1);
	    right[side] = at(1)-at(0);
	}
    }

    bool matches(double a, double b, double guard) const
    {
	for (int side : {0,1})
	    if (!((left[side]*b-right[side]*a).Length() <= guard*(a+b)))
		return false;
	return true;
    }

    double ratio(double guard) const
    {
	const int side = left[0].Length() > left[1].Length() ? 0 : 1;
	const double length = left[side].Length();
	if (!(length > guard))
	    return 0.0;
	const double r = right[side].Length()/length;
	return ON_IsValid(r) && r > 0 && matches(1.0,r,guard) ? r : 0.0;
    }
};

bool
reduce_region(const BicubicRegion &data, const ON_NurbsSurface &region,
	const std::vector<double> &bounds, double tolerance, ON_NurbsSurface &result, double &bound)
{
    double best_bound = 0.0;
    ON_NurbsSurface best = region;
    for (int dir : {0,1}) {
	const auto &t = data.breaks[dir];
	const auto input = best;
	// A corner on either outer edge requires a full break. Test
	// derivatives in the original, possibly nonuniform parameter.
	std::vector<size_t> smooth;
	for (size_t k = 1; k+1 < t.size(); ++k) {
	    if (RailJoin(region,dir,k).matches(t[k]-t[k-1],t[k+1]-t[k],data.guard))
		smooth.push_back(k);
	}

	auto attempt = [&](const std::vector<int> &copies) {
	    ON_NurbsSurface fit;
	    double upper;
	    if (!fit_direction(input,dir,t,copies,fit) || !data.certify(fit,bounds,tolerance,upper))
		return false;
	    if (fit.CVCount(dir) < best.CVCount(dir) || (fit.CVCount(dir) == best.CVCount(dir) &&
		    fit.SpanCount(dir) < best.SpanCount(dir))) {
		best = fit;
		best_bound = upper;
	    }
	    return true;
	};

	for (int p = 1; p <= degree; ++p) {
	    const int minimum = p*(int(t.size())-1-int(smooth.size()))+1;
	    if (minimum > best.CVCount(dir) || (p == degree && smooth.empty()))
		continue;
	    std::vector<int> copies(t.size(),p);
	    for (size_t k : smooth)
		copies[k] = 0;
	    if (attempt(copies))
		continue;
	    // If a single difficult join blocked the entire fit, keep
	    // the other reductions. Always refit from the original rows.
	    if (smooth.empty())
		continue;
	    copies.assign(t.size(),p);
	    if (p < degree && !attempt(copies))
		continue;
	    for (size_t k : smooth) {
		for (int m = (smooth.size() == 1 ? 1 : 0); m < p; ++m) {
		    copies[k] = m;
		    if (attempt(copies))
			break;
		    copies[k] = p;
		}
	    }
	}
    }
    if (best.CVCount(0) == region.CVCount(0) && best.CVCount(1) == region.CVCount(1))
	return false;
    result = best;
    bound = best_bound;
    return true;
}

} // namespace

bool
reduce_bicubic_region(const ON_NurbsSurface &region, const std::vector<double> &bounds,
	double tolerance, ON_NurbsSurface &result, double &bound)
{
    BicubicRegion data;
    if (!ON_IsValid(tolerance) || !(tolerance > 0.0) || !data.load(region,bounds,tolerance))
	return false;
    return reduce_region(data,region,bounds,tolerance,result,bound);
}

namespace {

// Cubic coordinates substituted into a quadratic give degree six.
// The Bernstein product weights are nonnegative and sum to one.
constexpr int composition_order = 2*degree+1;

double
product_weight(int i, int j)
{
    constexpr double cubic[] = {1,3,3,1};
    constexpr double sextic[] = {1,6,15,20,15,6,1};
    return cubic[i]*cubic[j]/sextic[i+j];
}

using HeightRow = Eigen::Matrix<double,1,6>;

HeightRow
height_terms(const ON_3dPoint &a, const ON_3dPoint &b)
{
    HeightRow row;
    row << 1.0, (a.x+b.x)*0.5, (a.y+b.y)*0.5, a.x*b.x,
	(a.x*b.y+a.y*b.x)*0.5, a.y*b.y;
    return row;
}

/* The degree-six residual includes the entire old boundary, not just
 * the positions at the ends. Solve in normalized local coordinates. */
bool
height_fit(const std::vector<Curve> &rim, Eigen::VectorXd &coeff)
{
    const size_t n = composition_order*rim.size();
    Eigen::MatrixXd lhs = Eigen::MatrixXd::Zero(n,HeightRow::ColsAtCompileTime);
    Eigen::VectorXd rhs = Eigen::VectorXd::Zero(n);
    for (size_t k = 0; k < rim.size(); ++k) {
	const auto &c = rim[k];
	for (int i = 0; i < order; ++i) {
	    for (int j = 0; j < order; ++j) {
		const size_t r = k*composition_order+i+j;
		const double w = product_weight(i,j);
		lhs.row(r) += w*height_terms(c[i],c[j]);
		rhs(r) += w*c[i].z;
	    }
	}
    }
    Eigen::ColPivHouseholderQR<Eigen::MatrixXd> qr(lhs);
    if (qr.rank() != lhs.cols())
	return false;
    coeff = qr.solve(rhs);
    return coeff.allFinite();
}

/* A sufficient simplicity test for the projected trim loop. Every
 * arc progresses along its own chord. Adjacent control hulls must
 * separate through their common endpoint, other hulls strictly. */
bool
simple_rim(const std::vector<Curve> &rim, double guard)
{
    auto xy = [](const ON_3dPoint &p) {return ON_2dPoint(p.x,p.y);};
    for (size_t i = 0; i < rim.size(); ++i) {
	const auto &a = rim[i];
	const auto &next = rim[(i+1)%rim.size()];
	auto chord = xy(a.back())-xy(a.front());
	if (!chord.Unitize())
	    return false;
	for (int k = 0; k < degree; ++k)
	    if (!((xy(a[k+1])-xy(a[k]))*chord > guard))
		return false;
	auto u = xy(a.back())-xy(a[degree-1]);
	auto v = xy(next[1])-xy(next[0]);
	if (!u.Unitize() || !v.Unitize())
	    return false;
	auto normal = u+v;
	if (!normal.Unitize())
	    return false;
	for (int k = 0; k < degree; ++k)
	    if (!((xy(a.back())-xy(a[k]))*normal > guard &&
			(xy(next[k+1])-xy(next.front()))*normal > guard))
		return false;
	for (size_t j = i+2; j < rim.size(); ++j) {
	    if (!i && j+1 == rim.size())
		continue;
	    const auto &b = rim[j];
	    auto separates = [&](const ON_2dVector &n) {
		double lo = 1.0, hi = -1.0;
		for (const auto &p : a)
		    for (const auto &q : b) {
			const double s = (xy(p)-xy(q))*n;
			lo = std::min(lo,s);
			hi = std::max(hi,s);
		    }
		return lo > guard || hi < -guard;
	    };
	    auto apart = [&](const Curve &c) {
		for (int k = 0; k < degree; ++k)
		    for (int l = k+1; l < order; ++l) {
			auto d = xy(c[l])-xy(c[k]);
			if (d.Unitize() && separates(ON_2dVector(-d.y,d.x)))
			    return true;
		    }
		return false;
	    };
	    // Parallel collinear arcs can separate along the chord.
	    if (!separates(chord) && !apart(a) && !apart(b))
		return false;
	}
    }
    return true;
}

struct GraphKnot {
    int dir;
    double value;

    double positive(const ON_3dPoint &p) const
    {
	return std::max(0.0,p[dir]-value);
    }
};

// A simple knot admits one new truncated square. The two knot
// arguments are the local blossom arguments for a quadratic CV.
struct HeightGraph {
    std::vector<GraphKnot> knots;
    Eigen::VectorXd coeff;

    double blossom(const ON_3dPoint &a, const ON_3dPoint &b) const
    {
	// The mixed term uses the product of Greville coordinates.
	const double u = (a.x+b.x)*0.5, v = (a.y+b.y)*0.5;
	double h = coeff[0]+u*coeff[1]+v*coeff[2]+a.x*b.x*coeff[3]
	    +u*v*coeff[4]+a.y*b.y*coeff[5];
	for (size_t k = 0; k < knots.size(); ++k)
	    h += coeff[HeightRow::ColsAtCompileTime+k]*knots[k].positive(a)*knots[k].positive(b);
	return h;
    }

    bool create(ON_NurbsSurface &s) const
    {
	constexpr int graph_order = 3;
	Breaks t[2] = {{0,0,1,1},{0,0,1,1}};
	for (const auto &k : knots)
	    t[k.dir].push_back(k.value);
	if (!s.Create(3,false,graph_order,graph_order,int(t[0].size())-1,int(t[1].size())-1))
	    return false;
	for (int d : {0,1}) {
	    std::sort(t[d].begin(),t[d].end());
	    for (int i = 0; i < s.KnotCount(d); ++i)
		if (!s.SetKnot(d,i,t[d][i]))
		    return false;
	}
	return true;
    }
};

/* The samples only rank knots and solve for heights. Project each
 * proposed column away from the active basis to measure the residual
 * decrease of a full refit without factoring a matrix per knot. */
bool
adaptive_height(const std::vector<Curve> &rim, int max_spans, double guard,
	double edge_tolerance, HeightGraph &graph)
{
    std::vector<ON_3dPoint> samples;
    std::set<double> candidates[2];
    for (const auto &c : rim) {
	for (int i = 0; i < composition_order; ++i) {
	    Curve left,right;
	    split(c,double(i)/(composition_order-1),left,right);
	    const auto &p = left.back();
	    samples.push_back(p);
	    if (i == 0 || i == (composition_order-1)/2)
		for (int d : {0,1})
		    if (p[d] > guard && p[d] < 1.0-guard)
			candidates[d].insert(p[d]);
	}
    }

    const auto n = static_cast<Eigen::Index>(samples.size());
    Eigen::MatrixXd lhs(n,HeightRow::ColsAtCompileTime);
    Eigen::VectorXd rhs(n);
    for (Eigen::Index i = 0; i < n; ++i) {
	const auto &p = samples[i];
	lhs.row(i) = height_terms(p,p);
	rhs(i) = p.z;
    }
    int spans[] = {1,1};
    for (;;) {
	Eigen::ColPivHouseholderQR<Eigen::MatrixXd> qr(lhs);
	if (qr.rank() != lhs.cols())
	    return false;
	graph.coeff = qr.solve(rhs);
	if (!graph.coeff.allFinite())
	    return false;
	const Eigen::VectorXd residual = rhs-lhs*graph.coeff;
	if (residual.cwiseAbs().maxCoeff() <= edge_tolerance)
	    return true;
	if (lhs.cols() >= n || spans[0]*spans[1] >= max_spans)
	    return false;

	GraphKnot best = {};
	double gain = 0.0;
	Eigen::VectorXd column(n), winner;
	for (int d : {0,1}) {
	    if (spans[d]+1 > max_spans/spans[1-d])
		continue;
	    for (double t : candidates[d]) {
		const GraphKnot knot{d,t};
		for (Eigen::Index i = 0; i < n; ++i) {
		    const double a = knot.positive(samples[i]);
		    column(i) = a*a;
		}
		const Eigen::VectorXd extra = column-lhs*qr.solve(column);
		const double length = extra.norm();
		if (!(length > projection_roundoff*column.norm()))
		    continue;
		const double score = std::abs(extra.dot(residual))/length;
		if (score > gain) {
		    gain = score;
		    winner = column;
		    best = knot;
		}
	    }
	}
	if (!(gain > 0.0))
	    return false;
	graph.knots.push_back(best);
	++spans[best.dir];
	auto &pool = candidates[best.dir];
	pool.erase(pool.lower_bound(best.value-guard),pool.upper_bound(best.value+guard));
	lhs.conservativeResize(n,lhs.cols()+1);
	lhs.col(lhs.cols()-1) = winner;
    }
}

struct Exterior {
    bool low[2], high[2];

    bool &edge(int side)
    {
	const int d = 1-side%2;
	return (side == 1 || side == 2) ? high[d] : low[d];
    }

    bool includes(int i, int j, int last) const
    {
	return (low[0] && !i) || (high[0] && i == last) ||
	    (low[1] && !j) || (high[1] && j == last);
    }
};

/* On a tile crossing a knot write the shifted coordinate as P-N,
 * separating positive and negative Bernstein controls. The fit uses
 * max(P-N,0)^2. Its difference from P^2 lies in [0,2PN], including
 * where the preimage of the knot is curved. Bound both polynomials
 * coefficient by coefficient and bisect only inconclusive tiles. */
bool
bound_graph(const Net &net, const HeightGraph &graph, const Exterior &rim,
	double limit, double seam, int depth, double &upper)
{
    double error[composition_order][composition_order] = {};
    double radius[composition_order][composition_order] = {};
    for (int i = 0; i < order; ++i)
	for (int j = 0; j < order; ++j)
	    for (int a = 0; a < order; ++a)
		for (int b = 0; b < order; ++b) {
		    const auto &p = net[i][j];
		    const auto &q = net[a][b];
		    const auto base = graph.coeff.head<HeightRow::ColsAtCompileTime>();
		    double delta = height_terms(p,q).dot(base)-p.z;
		    double uncertainty = 0.0;
		    for (size_t k = 0; k < graph.knots.size(); ++k) {
			const auto &cut = graph.knots[k];
			const double h = graph.coeff[HeightRow::ColsAtCompileTime+k]*cut.positive(p);
			delta += h*cut.positive(q);
			uncertainty += 2*std::abs(h)*std::max(0.0,cut.value-q[cut.dir]);
		    }
		    const double w = product_weight(i,a)*product_weight(j,b);
		    error[i+a][j+b] += w*delta;
		    radius[i+a][j+b] += w*uncertainty;
		}

    double worst = 0.0;
    bool valid = true;
    constexpr int last = composition_order-1;
    for (int i = 0; i <= last; ++i) {
	for (int j = 0; j <= last; ++j) {
	    const bool edge = rim.includes(i,j,last);
	    const double cost = std::abs(error[i][j])+radius[i][j];
	    if (!(cost <= limit && (!edge || cost <= seam))) {
		if (!depth || ((!i || i == last) && (!j || j == last)))
		    return false;
		valid = false;
	    }
	    worst = std::max(worst,cost);
	}
    }
    if (valid) {
	upper = std::max(upper,worst);
	return true;
    }
    bool along_u;
    extent(net,along_u);
    Net a,b;
    bisect(net,along_u,a,b);
    Exterior left = rim, right = rim;
    left.high[along_u ? 0 : 1] = right.low[along_u ? 0 : 1] = false;
    return bound_graph(a,graph,left,limit,seam,depth-1,upper) &&
	bound_graph(b,graph,right,limit,seam,depth-1,upper);
}

// Normalize the common projection over the entire control hull.
// The graph fitter also retains height in the local frame.
bool
project_nets(std::vector<Net> &source, const Frame &frame, Range &xr, Range &yr)
{
    for (auto &net : source) {
	for (auto &row : net) {
	    for (auto &p : row) {
		const auto d = p-frame.origin;
		p = ON_3dPoint(d*frame.x,d*frame.y,d*frame.z);
		xr.lo = std::min(xr.lo,p.x);
		xr.hi = std::max(xr.hi,p.x);
		yr.lo = std::min(yr.lo,p.y);
		yr.hi = std::max(yr.hi,p.y);
	    }
	}
    }
    const double width = xr.hi-xr.lo, height = yr.hi-yr.lo;
    if (!(width > frame.guard && height > frame.guard))
	return false;
    for (auto &net : source)
	for (auto &row : net)
	    for (auto &p : row) {
		p.x = (p.x-xr.lo)/width;
		p.y = (p.y-yr.lo)/height;
	    }
    return true;
}

bool
make_trims(const std::vector<Curve> &rim, TrimmedRegion &fit)
{
    for (const auto &c : rim) {
	ON_NurbsCurve trim(2,false,order,order);
	if (!trim.MakeClampedUniformKnotVector(1))
	    return false;
	for (int i = 0; i < order; ++i)
	    if (!trim.SetCV(i,ON_3dPoint(c[i].x,c[i].y,0)))
		return false;
	if (!trim.IsValid())
	    return false;
	fit.trims.push_back(trim);
    }
    return true;
}

bool
projected_fit(std::vector<Net> source, const std::vector<double> &bounds, double roundoff,
	const std::vector<ChartSide> &sides, ON_3dVector axis, ON_3dVector across,
	int max_spans, double tolerance, double edge_tolerance, bool allow_plane, TrimmedRegion &result)
{
    if (!across.Unitize())
	return false;
    auto y = ON_CrossProduct(axis,across);
    if (!(y.Length() > projection_roundoff) || !y.Unitize())
	return false;
    const auto x = ON_CrossProduct(y,axis);
    const auto start = sides.front();
    const auto origin = oriented(source[start.cell],start.side,0,0);
    for (const auto &net : source)
	if (!positive_jacobian(net,axis))
	    return false;
    Range xr,yr;
    if (!project_nets(source,{x,y,axis,origin,roundoff},xr,yr))
	return false;
    const double width = xr.hi-xr.lo, height = yr.hi-yr.lo;

    std::vector<Curve> rim;
    std::vector<Exterior> exterior(source.size(),Exterior{});
    bool plane = allow_plane;
    for (const auto &side : sides) {
	const auto c = cell_edge(source[side.cell],side.side);
	for (const auto &p : c)
	    if (std::abs(p.z)+roundoff > edge_tolerance)
		plane = false;
	rim.push_back(c);
	exterior[side.cell].edge(side.side) = true;
    }

    HeightGraph graph;
    const double uv_guard = roundoff/std::min(width,height);
    if (!simple_rim(rim,uv_guard) || !(roundoff < edge_tolerance))
	return false;
    if (plane) {
	graph.coeff = Eigen::VectorXd::Zero(HeightRow::ColsAtCompileTime);
    } else if (max_spans == 1) {
	if (!height_fit(rim,graph.coeff))
	    return false;
    } else if (!adaptive_height(rim,max_spans,uv_guard,edge_tolerance-roundoff,graph)) {
	return false;
    }

    TrimmedRegion fit;
    auto &s = fit.surface;
    if (plane) {
	if (!s.Create(3,false,2,2,2,2) || !s.MakeClampedUniformKnotVector(0,1) ||
		!s.MakeClampedUniformKnotVector(1,1))
	    return false;
    } else if (!graph.create(s)) {
	return false;
    }
    double scale = graph.coeff.cwiseAbs().sum();
    for (int i = 0; i < s.CVCount(0); ++i) {
	for (int j = 0; j < s.CVCount(1); ++j) {
	    const ON_3dPoint a(s.Knot(0,i),s.Knot(1,j),0);
	    const ON_3dPoint b = plane ? a : ON_3dPoint(s.Knot(0,i+1),s.Knot(1,j+1),0);
	    const double u = (a.x+b.x)*0.5, v = (a.y+b.y)*0.5;
	    const double h = graph.blossom(a,b);
	    const auto p = origin+x*(xr.lo+width*u)+y*(yr.lo+height*v)+axis*h;
	    if (!p.IsValid() || !s.SetCV(i,j,p))
		return false;
	    scale = std::max(scale,p.MaximumCoordinate());
	}
    }
    const double guard = std::max(roundoff,projection_roundoff*scale);
    if (!(guard < edge_tolerance) || !s.IsValid())
	return false;
    for (size_t k = 0; k < source.size(); ++k) {
	const auto &edges = exterior[k];
	constexpr int graph_depth = 2*jacobian_depth;
	double cost = 0.0;
	if (!bound_graph(source[k],graph,edges,tolerance-bounds[k]-guard,
		    edge_tolerance-guard,graph_depth,cost))
	    return false;
	fit.bound = std::max(fit.bound,bounds[k]+cost+guard);
    }
    if (!(fit.bound <= tolerance))
	return false;
    if (!make_trims(rim,fit))
	return false;
    result = std::move(fit);
    return true;
}

using HalfEdge = std::pair<int,int>;

struct ChartDisk {
    const std::vector<ChartCell> &cells;
    std::map<HalfEdge,ChartSide> sides;
    std::vector<ChartSide> rim;
    std::vector<double> bounds;
    double guard = 0;

    explicit ChartDisk(const std::vector<ChartCell> &input) : cells(input) {}

    HalfEdge edge(ChartSide a) const
    {
	const auto &v = cells[a.cell].vertices;
	return {v[a.side],v[(a.side+1)%4]};
    }

    bool load(double tolerance)
    {
	std::set<int> vertices;
	double scale = 0;
	for (size_t i = 0; i < cells.size(); ++i) {
	    const auto &cell = cells[i];
	    if (!(cell.bound >= 0 && cell.bound <= tolerance))
		return false;
	    bounds.push_back(cell.bound);
	    for (const auto &row : cell.controls)
		for (const auto &p : row) {
		    if (!p.IsValid())
			return false;
		    scale = std::max(scale,p.MaximumCoordinate());
		}
	    const auto &v = cell.vertices;
	    if (std::set<int>(v.begin(),v.end()).size() != v.size())
		return false;
	    for (int d = 0; d < 4; ++d) {
		vertices.insert(v[d]);
		const ChartSide a{i,d};
		if (v[d] < 0 || !sides.emplace(edge(a),a).second)
		    return false;
	    }
	}
	guard = projection_roundoff*scale;
	std::vector<std::vector<size_t>> adjacent(cells.size());
	std::map<int,ChartSide> next;
	for (const auto &item : sides) {
	    const auto &e = item.first;
	    const auto a = item.second;
	    const auto it = sides.find({e.second,e.first});
	    if (it == sides.end()) {
		if (!next.emplace(e.first,a).second)
		    return false;
		continue;
	    }
	    const auto b = it->second;
	    if (!cells[a.cell].removable[a.side])
		return false;
	    adjacent[a.cell].push_back(b.cell);
	    // A mismatch cannot be silently healed by picking one row.
	    for (int k = 0; k < order; ++k) {
		const auto &p = oriented(cells[a.cell].controls,a.side,k,0);
		const auto &q = oriented(cells[b.cell].controls,b.side,degree-k,0);
		if (key(p) != key(q))
		    return false;
	    }
	}

	// Edge connectivity, Euler characteristic and one simple cycle
	// exclude detached pieces, holes, handles and pinched vertices.
	const size_t edges = (sides.size()+next.size())/2;
	if (next.empty() || vertices.size()+cells.size() != edges+1)
	    return false;
	std::vector<bool> seen(cells.size(),false);
	std::vector<size_t> queue{0};
	seen[0] = true;
	for (size_t i = 0; i < queue.size(); ++i)
	    for (size_t j : adjacent[queue[i]])
		if (!seen[j]) {
		    seen[j] = true;
		    queue.push_back(j);
		}
	if (queue.size() != cells.size())
	    return false;
	const int start = next.begin()->first;
	int v = start;
	do {
	    auto it = next.find(v);
	    if (it == next.end())
		return false;
	    rim.push_back(it->second);
	    v = edge(it->second).second;
	    next.erase(it);
	} while (v != start);
	return next.empty();
    }

    ON_3dVector normal() const
    {
	const auto &a = rim.front();
	const auto &origin = oriented(cells[a.cell].controls,a.side,0,0);
	auto axis = ON_3dVector::ZeroVector;
	for (const auto &b : rim) {
	    const auto c = cell_edge(cells[b.cell].controls,b.side);
	    axis += ON_CrossProduct(c.front()-origin,c.back()-origin);
	}
	return axis;
    }
};

// Walk from a bottom-left corner across each row. All four sides
// of the resulting rectangle must coincide with the disk perimeter.
bool
tensor_disk(const ChartDisk &disk, int max_spans, int max_controls, double tolerance,
	double edge_tolerance, TrimmedRegion &fit, std::vector<ChartSide> &rim)
{
    const auto &loop = disk.rim;
    size_t start = 0;
    for (; start < loop.size(); ++start) {
	const auto &prev = loop[(start+loop.size()-1)%loop.size()];
	if (loop[start].cell == prev.cell)
	    break;
    }
    if (start == loop.size())
	return false;
    auto neighbor = [&](ChartSide a, int direction, ChartSide &out) {
	const auto e = disk.edge({a.cell,(a.side+direction)%4});
	const auto it = disk.sides.find({e.second,e.first});
	if (it == disk.sides.end())
	    return false;
	out = {it->second.cell,(it->second.side+6-direction)%4};
	return true;
    };
    std::vector<ChartSide> grid;
    std::vector<bool> seen(disk.cells.size(),false);
    size_t width = 0;
    ChartSide left = loop[start];
    do {
	const size_t base = grid.size();
	ChartSide a = left;
	do {
	    if (seen[a.cell])
		return false;
	    if (base) {
		ChartSide below;
		if (!neighbor(a,0,below) || below.cell != grid[grid.size()-width].cell ||
			below.side != grid[grid.size()-width].side)
		    return false;
	    }
	    seen[a.cell] = true;
	    grid.push_back(a);
	} while (neighbor(a,1,a));
	if (!base)
	    width = grid.size();
	if (width != grid.size()-base)
	    return false;
    } while (neighbor(left,2,left));
    const size_t height = grid.size()/width;
    if (grid.size() != disk.cells.size() || 2*(width+height) != loop.size())
	return false;

    ON_NurbsSurface region(3,false,order,order,degree*int(width)+1,degree*int(height)+1);
    for (int d : {0,1})
	for (int i = 0; i < region.KnotCount(d); ++i)
	    if (!region.SetKnot(d,i,i/degree))
		return false;
    std::vector<double> bounds;
    for (size_t i = 0; i < grid.size(); ++i) {
	const auto a = grid[i];
	const auto &cell = disk.cells[a.cell];
	bounds.push_back(cell.bound);
	for (int u = 0; u < order; ++u)
	    for (int v = 0; v < order; ++v)
		if (!region.SetCV(degree*int(i%width)+u,degree*int(i/width)+v,
			    oriented(cell.controls,a.side,u,v)))
		    return false;
    }
    if (!fit_tensor_region(region,bounds,max_spans,max_controls,tolerance,edge_tolerance,fit))
	return false;
    rim = loop;
    std::rotate(rim.begin(),rim.begin()+start,rim.end());
    return true;
}

bool
valid_disk(ChartDisk &disk, int max_spans, int max_controls, double tolerance, double edge_tolerance)
{
    return disk.cells.size() >= 2 &&
	disk.cells.size() <= size_t((std::numeric_limits<int>::max()-1)/degree) &&
	max_spans >= 1 && max_controls >= 4 && ON_IsValid(tolerance) && tolerance > 0 &&
	ON_IsValid(edge_tolerance) && disk.load(tolerance) && edge_tolerance > disk.guard;
}

} // namespace

bool
fit_chart_union(const std::vector<ChartCell> &cells, int max_spans, int max_controls,
	double tolerance, double edge_tolerance, TrimmedRegion &result, std::vector<ChartSide> &boundary)
{
    ChartDisk disk(cells);
    if (!valid_disk(disk,max_spans,max_controls,tolerance,edge_tolerance))
	return false;

    TrimmedRegion fit;
    auto axis = disk.normal();
    if (axis.Unitize()) {
	std::vector<Net> source;
	source.reserve(cells.size());
	for (const auto &cell : cells)
	    source.push_back(cell.controls);
	// A trimmed graph's mean normal can tilt away from its
	// polynomial axis. Also try the three coordinate projections.
	for (auto n : {axis,ON_3dVector::XAxis,ON_3dVector::YAxis,ON_3dVector::ZAxis}) {
	    if (n*axis < 0)
		n = -n;
	    ON_3dVector across;
	    if (across.PerpendicularTo(n) &&
		    projected_fit(source,disk.bounds,disk.guard,disk.rim,n,across,
			max_spans,tolerance,edge_tolerance,true,fit) &&
		    fit.surface.CVCount(0) <= max_controls/fit.surface.CVCount(1)) {
		boundary = std::move(disk.rim);
		result = std::move(fit);
		return true;
	    }
	}
    }
    if (!tensor_disk(disk,max_spans,max_controls,tolerance,edge_tolerance,fit,boundary))
	return false;
    result = std::move(fit);
    return true;
}

bool
fit_trimmed_graph(const ON_NurbsSurface &region, const std::vector<double> &bounds,
	ON_3dVector axis, ON_3dVector across, int max_spans, double tolerance,
	double edge_tolerance, TrimmedRegion &result)
{
    BicubicRegion data;
    if (max_spans < 1 || !across.IsValid() || !ON_IsValid(tolerance) || !ON_IsValid(edge_tolerance) ||
	    !(tolerance > 0 && edge_tolerance > 0) || !axis.IsValid() || !axis.Unitize() ||
	    !data.load(region,bounds,tolerance))
	return false;
    const size_t nu = data.breaks[0].size()-1, nv = data.breaks[1].size()-1;
    std::vector<ChartSide> sides(2*(nu+nv));
    for (size_t i = 0; i < nu; ++i) {
	sides[i] = {i,0};
	sides[2*nu+nv-i-1] = {(nv-1)*nu+i,2};
    }
    for (size_t i = 0; i < nv; ++i) {
	sides[nu+i] = {(i+1)*nu-1,1};
	sides[sides.size()-i-1] = {i*nu,3};
    }
    return projected_fit(std::move(data.source),bounds,data.guard,sides,axis,across,
	    max_spans,tolerance,edge_tolerance,false,result);
}

bool
fit_trimmed_quadratic(const ON_NurbsSurface &region, const std::vector<double> &bounds,
	ON_3dVector axis, double tolerance, double edge_tolerance, TrimmedRegion &result)
{
    ON_3dVector x;
    if (!axis.IsValid() || !x.PerpendicularTo(axis))
	return false;
    return fit_trimmed_graph(region,bounds,axis,x,1,tolerance,edge_tolerance,result);
}
namespace {

struct Ruling {
    ON_3dPoint base;
    ON_3dVector across;
    double pad = 0.0;
    ON_3dPoint point(double v) const { return base+across*v; }
    double parameter(double v) const { return (v+pad)/(1+2*pad); }
};

struct StripArc {
    double u[2], v[2], weight[2];
    int span;
};

using Rails = std::array<std::vector<StripArc>,2>;

// The projected Jacobian of a bilinear patch is affine. Its four
// corner signs therefore suffice on the whole parameter rectangle.
bool
regular_panel(const Ruling &a, const Ruling &b, const ON_3dVector &axis, double guard)
{
    for (int side : {0,1}) {
	const auto d = b.point(side)-a.point(side);
	for (const auto &v : {a.across,b.across})
	    if (!(ON_CrossProduct(d,v)*axis > guard*(d.Length()+v.Length())))
		return false;
    }
    return true;
}

// Polynomial restriction and extrapolation in the transverse direction.
// Blossoming works outside [0,1] and avoids inverting a sample matrix.
Curve
reparameterize(const Curve &points, int p, double from, double to)
{
    Curve result{};
    for (int k = 0; k <= p; ++k) {
	auto work = points;
	for (int step = 0; step < p; ++step)
	    for (int i = 0; i < p-step; ++i)
		work[i] = blend(work[i],work[i+1],step < k ? to : from);
	result[k] = work[0];
    }
    return result;
}

Curve
elevate_curve(Curve c, int p)
{
    for (; p < degree; ++p) {
	c[p+1] = c[p];
	for (int i = p; i > 0; --i)
	    c[i] = blend(c[i],c[i-1],double(i)/(p+1));
    }
    return c;
}

Net
elevated_panel(Net net, int p, int q)
{
    for (int i = 0; i <= p; ++i)
	net[i] = elevate_curve(net[i],q);
    for (int j = 0; j < order; ++j) {
	Curve c{};
	for (int i = 0; i <= p; ++i)
	    c[i] = net[i][j];
	c = elevate_curve(c,p);
	for (int i = 0; i < order; ++i)
	    net[i][j] = c[i];
    }
    return net;
}

bool
straight_row(const Curve &curve, double guard)
{
    for (int i = 1; i < degree; ++i)
	if (curve[i].DistanceTo(blend(curve[0],curve[degree],double(i)/degree)) > guard)
	    return false;
    return true;
}

/* Merge a planar run between two nonparallel rulings. Inverting the
 * bilinear map on a line gives v as a ratio of affine functions of u.
 * A rational quadratic UV curve can thus retain the complete 3D line.
 * Strictly increasing u on both rails and disjoint v ranges certify
 * a simple boundary without choosing between inverse branches. */
bool
panel_run(const std::vector<Ruling> &lines, const std::vector<Net> &source,
	int first, int last, int span, double guard, double limit,
	Rails &rails, double &pad, double &height_error)
{
    const auto &a = lines[first], &b = lines[last];
    auto axis = ON_CrossProduct(b.base-a.base,a.across);
    if (!axis.Unitize() || !regular_panel(a,b,axis,guard))
	return false;
    if (!straight_row(source[first][0],guard) || !straight_row(source[last-1][degree],guard))
	return false;
    height_error = 0.0;
    for (int k = first; k < last; ++k) {
	const auto &cell = source[k];
	if (!positive_jacobian(cell,axis))
	    return false;
	for (int j : {0,degree}) {
	    Curve rail;
	    for (int i = 0; i < order; ++i)
		rail[i] = cell[i][j];
	    if (!straight_row(rail,guard))
		return false;
	}
	for (const auto &row : cell)
	    for (const auto &pt : row)
		height_error = std::max(height_error,std::abs((pt-a.base)*axis));
	if (height_error > limit)
	    return false;
    }
    for (int k = first; k <= last; ++k) {
	for (int side : {0,1})
	    if (std::abs((lines[k].point(side)-a.base)*axis) > guard)
		return false;
	if (k < last && !regular_panel(lines[k],lines[k+1],axis,guard))
	    return false;
    }

    double highest = 0.0, lowest = 1.0;
    pad = 0.0;
    for (int side : {0,1}) {
	double u = 0, v = side;
	for (int k = first; k < last; ++k) {
	    const auto p = lines[k].point(side), q = lines[k+1].point(side);
	    const auto edge = q-p;
	    auto base = [&](double t) { return blend(a.base,b.base,t); };
	    auto direction = [&](double t) { return a.across+(b.across-a.across)*t; };
	    double end = 1, height = side;
	    if (k+1 < last) {
		// Bracket the point strictly between the current and last
		// ruling. Each projected interior point has one inverse.
		auto left = [&](double t) {
		    return ON_CrossProduct(q-base(t),direction(t))*axis;
		};
		if (!(left(u) > 0 && left(1) < 0))
		    return false;
		double lo = u, hi = 1;
		for (int step = 0; step < std::numeric_limits<double>::digits; ++step) {
		    const double mid = (lo+hi)*0.5;
		    if (left(mid) > 0)
			lo = mid;
		    else
			hi = mid;
		}
		end = (lo+hi)*0.5;
		const auto d = direction(end);
		height = ((q-base(end))*d)/d.LengthSquared();
		if (!ON_IsValid(height) || q.DistanceTo(base(end)+d*height) > guard)
		    return false;
		if (side)
		    lowest = std::min(lowest,height);
		else
		    highest = std::max(highest,height);
		pad = std::max({pad,-height,height-1});
	    }
	    const double w0 = ON_CrossProduct(edge,direction(u))*axis;
	    const double w1 = ON_CrossProduct(edge,direction(end))*axis;
	    if (!(end > u && w0 > 0 && w1 > 0))
		return false;
	    rails[side].push_back({{u,end},{v,height},{w0,w1},span});
	    u = end;
	    v = height;
	}
    }
    return highest < lowest;
}

Ruling
extended(const Ruling &line)
{
    return {line.point(-line.pad),line.across*(1+2*line.pad),0.0};
}

/* Homogeneous composition of a quadratic parameter curve with
 * a bilinear support has degree four. Its positive-weight control
 * hull must lie in the edge tube. The endpoint tests and continuity
 * also bound distance in the reverse direction. */
bool
line_lift(const Ruling &a, const Ruling &b, const ON_3dPoint &p,
	const ON_3dPoint &q, const double uvw[3][3], double limit)
{
    ON_3dVector offsets[5];
    double weights[5] = {};
    for (auto &v : offsets)
	v = ON_3dVector::ZeroVector;
    const auto edge = q-p;
    if (!(edge.Length() > limit))
	return false;
    constexpr double binomial[] = {1,2,1};
    for (int i = 0; i < 3; ++i) {
	for (int j = 0; j < 3; ++j) {
	    const double u = uvw[i][0]/uvw[i][2], v = uvw[j][1]/uvw[j][2];
	    const double w = binomial[i]*binomial[j]*uvw[i][2]*uvw[j][2];
	    offsets[i+j] += (blend(a.point(v),b.point(v),u)-p)*w;
	    weights[i+j] += w;
	}
    }
    for (int i = 0; i < 5; ++i) {
	if (!(weights[i] > 0.0))
	    return false;
	const auto d = offsets[i]/weights[i];
	const double t = i == 0 ? 0 : i == 4 ? 1 :
	    std::max(0.0,std::min(1.0,(d*edge)/edge.LengthSquared()));
	if (!((d-edge*t).Length() <= limit))
	    return false;
    }
    return true;
}

bool
trim_line(double u, double v, double t, double h, bool transpose, ON_NurbsCurve &trim)
{
    if (transpose) {
	std::swap(u,v);
	std::swap(t,h);
    }
    return trim.Create(2,false,2,2) && trim.MakeClampedUniformKnotVector(1) &&
	trim.SetCV(0,ON_3dPoint(u,v,0)) && trim.SetCV(1,ON_3dPoint(t,h,0)) && trim.IsValid();
}

bool
rail_curve(const StripArc &arc, const Ruling &start, const Ruling &finish,
	const ON_3dPoint &p, const ON_3dPoint &q, bool transpose,
	double guard, ON_NurbsCurve &trim)
{
    const double denom = std::max(arc.weight[0],arc.weight[1]);
    const double w = arc.weight[0]/denom, z = arc.weight[1]/denom;
    const double u = arc.u[0], t = arc.u[1];
    const double v = start.parameter(arc.v[0]), h = finish.parameter(arc.v[1]);
    // Prefer a line whenever its full lift already passes the test.
    const double linear[3][3] = {{u,v,1},{(u+t)*0.5,(v+h)*0.5,1},{t,h,1}};
    if (line_lift(extended(start),extended(finish),p,q,linear,guard))
	return trim_line(arc.span+u,v,arc.span+t,h,transpose,trim);
    double cv[3][3] = {{u*w,v*w,w},{(u*z+t*w)*0.5,(v*w+h*z)*0.5,(w+z)*0.5},{t*z,h*z,z}};
    if (!line_lift(extended(start),extended(finish),p,q,cv,guard))
	return false;
    if (!trim.Create(2,true,3,3) || !trim.MakeClampedUniformKnotVector(1))
	return false;
    for (int i = 0; i < 3; ++i) {
	cv[i][0] += arc.span*cv[i][2];
	if (transpose)
	    std::swap(cv[i][0],cv[i][1]);
	if (!trim.SetCV(i,ON::homogeneous_rational,cv[i]))
	    return false;
    }
    return trim.IsValid();
}

} // namespace

bool
fit_trimmed_strip(const ON_NurbsSurface &s, double prior, double tolerance,
	double edge_tolerance, TrimmedRegion &result)
{
    if (s.Dimension() != 3 || s.IsRational() || !s.IsValid() ||
	    s.Degree(0) > degree || s.Degree(1) > degree || !ON_IsValid(prior) ||
	    !ON_IsValid(tolerance) || !ON_IsValid(edge_tolerance) ||
	    !(prior >= 0 && prior < tolerance && edge_tolerance > 0))
	return false;
    const int dir = s.SpanCount(0) == 1 ? 1 : 0;
    const int n = s.SpanCount(dir), p = s.Degree(dir), q = s.Degree(1-dir);
    if (n < 2 || s.CVCount(1-dir) != q+1 || s.CVCount(dir) != n*p+1)
	return false;
    for (int d : {0,1})
	for (int i = 0; i < s.KnotCount(d); i += s.Degree(d))
	    if (s.Knot(d,i+s.Degree(d)-1) > s.Knot(d,i))
		return false;
    std::vector<Net> original(n), cubic(n);
    double scale = 0.0;
    for (int k = 0; k < n; ++k) {
	for (int i = 0; i <= p; ++i) {
	    for (int j = 0; j <= q; ++j) {
		auto &pt = original[k][i][j];
		const int u = k*p+i;
		if (!s.GetCV(dir ? j : u,dir ? u : j,pt) || !pt.IsValid())
		    return false;
		scale = std::max(scale,pt.MaximumCoordinate());
	    }
	}
	cubic[k] = elevated_panel(original[k],p,q);
    }
    std::vector<Ruling> lines(n+1);
    for (int i = 0; i <= n; ++i) {
	const auto &c = i < n ? cubic[i][0] : cubic.back()[degree];
	lines[i].base = c[0];
	lines[i].across = c[degree]-c[0];
    }
    const double guard = projection_roundoff*scale;
    // Include projection onto the common plane, the bilinear support
    // lift and the perturbation of the trim. Reserve arithmetic slack.
    constexpr int roundoff_steps = 4;
    const double allowance = roundoff_steps*guard;
    if (!(guard > 0 && allowance <= edge_tolerance && prior+allowance <= tolerance))
	return false;

    std::vector<int> cuts{0};
    Rails rails;
    double padding = 0.0, deviation = 0.0;
    for (int i = 0; i < n;) {
	int end = i+1;
	const int span = int(cuts.size())-1;
	Rails accepted;
	double extra = 0, cost = 0;
	for (int j = i+2; j <= n; ++j) {
	    Rails trial;
	    double pad, error;
	    if (!panel_run(lines,cubic,i,j,span,guard,tolerance-prior-allowance,trial,pad,error))
		break;
	    end = j;
	    accepted.swap(trial);
	    extra = pad;
	    cost = error;
	}
	for (int side : {0,1}) {
	    if (end == i+1)
		rails[side].push_back({{0,1},{double(side),double(side)},{1,1},span});
	    else
		rails[side].insert(rails[side].end(),accepted[side].begin(),accepted[side].end());
	}
	padding = std::max(padding,extra);
	deviation = std::max(deviation,cost);
	cuts.push_back(end);
	i = end;
    }
    const int panels = int(cuts.size())-1;
    if (panels >= n)
	return false;
    // One transverse affine change must also hold on intervening
    // warped panels. Different offsets would twist their rulings.
    for (auto &line : lines)
	line.pad = padding;
    TrimmedRegion fit;
    auto &surface = fit.surface;
    if (!surface.Create(3,false,dir ? q+1 : p+1,dir ? p+1 : q+1,
		dir ? q+1 : panels*p+1,dir ? panels*p+1 : q+1))
	return false;
    for (int d : {0,1})
	for (int i = 0; i < surface.KnotCount(d); ++i)
	    if (!surface.SetKnot(d,i,i/surface.Degree(d)))
		return false;
    for (int k = 0; k < panels; ++k) {
	const int first = cuts[k], last = cuts[k+1];
	const auto a = extended(lines[first]), b = extended(lines[last]);
	const bool merged = last > first+1;
	Net patch{};
	for (int i = 0; i <= p; ++i) {
	    Curve row{};
	    if (merged) {
		for (int j = 0; j <= q; ++j)
		    row[j] = blend(a.point(double(j)/q),b.point(double(j)/q),double(i)/p);
	    } else {
		row = reparameterize(original[first][i],q,-padding,1+padding);
	    }
	    for (int j = 0; j <= q; ++j) {
		const int u = k*p+i;
		const int x = dir ? j : u, y = dir ? u : j;
		auto &point = patch[i][j];
		if (k && !i) {
		    if (!surface.GetCV(x,y,point) || point.DistanceTo(row[j]) > guard)
			return false;
		} else {
		    point = row[j];
		    if (!point.IsValid() || projection_roundoff*point.MaximumCoordinate() > allowance ||
			!surface.SetCV(x,y,point))
			return false;
		}
	    }
	    if (!merged) {
		// Verify the actual controls after a neighboring run has
		// supplied a shared row, including extrapolation roundoff.
		const auto back = reparameterize(patch[i],q,lines[first].parameter(0),
			lines[first].parameter(1));
		for (int j = 0; j <= q; ++j)
		    if (back[j].DistanceTo(original[first][i][j]) > guard)
			return false;
	    }
	}
	auto axis = ON_CrossProduct(b.point(1)-a.base,a.point(1)-b.base);
	if (!axis.Unitize() || !positive_jacobian(elevated_panel(patch,p,q),axis))
	    return false;
    }

    fit.trims.resize(2*(n+1));
    for (int side : {0,1}) {
	for (int i = 0; i < n; ++i) {
	    const auto &arc = rails[side][i];
	    const auto &a = lines[cuts[arc.span]], &b = lines[cuts[arc.span+1]];
	    const int index = dir ? (side ? i+1 : 2*n+1-i) : (side ? 2*n-i : i);
	    auto &trim = fit.trims[index];
	    if (cuts[arc.span+1] == cuts[arc.span]+1) {
		const double v = a.parameter(side);
		if (!trim_line(arc.span,v,arc.span+1,v,dir,trim))
		    return false;
	    } else if (!rail_curve(arc,a,b,lines[i].point(side),lines[i+1].point(side),dir,guard,trim)) {
		return false;
	    }
	    if (side != dir && !trim.Reverse())
		return false;
	}
    }
    for (int end : {0,1}) {
	const auto &line = lines[end*n];
	const int index = dir ? end*(n+1) : (end ? n : 2*n+1);
	auto &trim = fit.trims[index];
	const double u = end*panels;
	if (!trim_line(u,line.parameter(end == dir),u,line.parameter(end != dir),dir,trim))
	    return false;
    }
    if (!surface.IsValid())
	return false;
    fit.bound = prior+allowance+deviation;
    if (fit.bound > tolerance)
	return false;
    result = std::move(fit);
    return true;
}

namespace {

bool
space_tensor(const ON_NurbsSurface &region, BicubicRegion &data,
	ON_NurbsSurface &s, bool require_change)
{
    bool changed = false;
    for (int d : {0,1}) {
	auto &cuts = data.breaks[d];
	const auto old = cuts;
	for (size_t k = 1; k+1 < cuts.size(); ++k) {
	    const RailJoin join(region,d,k);
	    const double a = old[k]-old[k-1], b = old[k+1]-old[k];
	    double step = b;
	    if (join.matches(a,b,data.guard)) {
		// Propagate a previous change through an already smooth run.
		step = (cuts[k]-cuts[k-1])*(b/a);
	    } else {
		const double ratio = join.ratio(data.guard);
		if (ratio > 0) {
		    step = (cuts[k]-cuts[k-1])*ratio;
		    changed = true;
		}
	    }
	    cuts[k+1] = cuts[k]+step;
	    if (!ON_IsValid(cuts[k+1]) || !(cuts[k+1] > cuts[k]))
		return false;
	}
	for (int i = 0; i < s.KnotCount(d); ++i)
	    if (!s.SetKnot(d,i,cuts[i/degree]))
		return false;
    }

    return (!require_change || changed) && s.IsValid();
}

bool
tensor_trims(const BicubicRegion &data, TrimmedRegion &fit)
{
    for (int side = 0; side < 4; ++side) {
	const int d = side%2;
	const auto &cuts = data.breaks[d];
	const auto &other = data.breaks[1-d];
	const double v = (side == 1 || side == 2) ? other.back() : other.front();
	for (size_t i = 1; i < cuts.size(); ++i) {
	    const size_t j = side < 2 ? i : cuts.size()-i;
	    ON_NurbsCurve trim;
	    if (!trim_line(cuts[j-1],v,cuts[j],v,d,trim) || (side >= 2 && !trim.Reverse()))
		return false;
	    fit.trims.push_back(trim);
	}
    }
    return true;
}

// Four-point Gauss-Legendre on [0,1] integrates the square of a
// cubic exactly. Use a local integral per cell so that large spans
// do not drown out short spans with little error remaining.
struct Quadrature {
    double node[order], weight[order];

    Quadrature()
    {
	const double root = std::sqrt(6.0/5.0);
	for (int i = 0; i < order; ++i) {
	    const double sign = (i == 0 || i == degree) ? 1.0 : -1.0;
	    const double x = std::sqrt((3+sign*2*root)/7);
	    node[i] = (1+(i < order/2 ? -x : x))*0.5;
	    weight[i] = std::sqrt((18-sign*std::sqrt(30.0))/72);
	}
    }
};

/*
 * For a precedent on fitting the boundary first and holding its
 * controls fixed during the interior fit, see Pottmann and
 * Leopoldseder (2003), Example 2, Method A,
 * doi:10.1016/S0167-8396(03)00078-5.
 *
 * Solve for displacements from the seed to keep large translations
 * out of the right hand side. The displacement vanishes along the
 * boundary, leaving one free vector per interior control.
 */
bool
fit_interior(const ON_NurbsSurface &source, const BicubicRegion &data,
	const std::vector<double> &weights, ON_NurbsSurface &s)
{
    const Quadrature rule;
    std::vector<Sample> samples;
    std::vector<ON_3dPoint> targets;
    constexpr int per_cell = order*order;
    const int max_entries = std::numeric_limits<int>::max();
    if (weights.size() > size_t(max_entries/(per_cell*s.Order(0)*s.Order(1))))
	return false;
    samples.reserve(weights.size()*per_cell);
    targets.reserve(weights.size()*per_cell);
    const auto &u = data.breaks[0], &v = data.breaks[1];
    const size_t nu = u.size()-1;
    for (size_t k = 0; k < weights.size(); ++k) {
	const size_t a = k%nu, b = k/nu;
	const ON_Interval x(u[a],u[a+1]), y(v[b],v[b+1]);
	for (int i = 0; i < order; ++i) {
	    for (int j = 0; j < order; ++j) {
		const ON_2dPoint uv(x.ParameterAt(rule.node[i]),y.ParameterAt(rule.node[j]));
		ON_3dPoint p,q;
		if (!x.Includes(uv.x,true) || !y.Includes(uv.y,true) ||
			!source.EvPoint(uv.x,uv.y,p) || !s.EvPoint(uv.x,uv.y,q))
		    return false;
		samples.push_back({0,uv,weights[k]*rule.weight[i]*rule.weight[j]});
		targets.emplace_back(p-q);
	    }
	}
    }

    ON_NurbsSurface delta = s;
    for (int i = 0; i < s.CVCount(0); ++i)
	for (int j = 0; j < s.CVCount(1); ++j)
	    if (!delta.SetCV(i,j,ON_3dPoint::Origin))
		return false;
    if (!solve_interior(delta,samples,targets,delta))
	return false;
    for (int i = 1; i+1 < s.CVCount(0); ++i)
	for (int j = 1; j+1 < s.CVCount(1); ++j) {
	    const ON_3dPoint p(s.CV(i,j));
	    if (!s.SetCV(i,j,p+ON_3dVector(delta.CV(i,j))))
		return false;
	}
    s.DestroyRuntimeCache();
    return s.IsValid();
}

// A jump in derivative r requires p+1-r knot copies for degree p.
// Measure differences on the shorter interval so comparisons retain
// length units, even when the two parameter intervals are unequal.
struct TensorAxis {
    int minimum_degree = 1;
    std::vector<int> continuity;
    std::vector<std::array<double,degree>> jump;

    TensorAxis(const ON_NurbsSurface &s, int d, const BicubicPartition &data,
	    const std::vector<double> &weights)
    {
	const auto &t = data.breaks[d];
	const size_t nu = data.breaks[0].size()-1;
	const size_t cross = data.breaks[1-d].size()-1;
	continuity.assign(t.size(),degree);
	jump.resize(t.size());
	for (int j = 0; j < s.CVCount(1-d); ++j) {
	    const bool edge = j == 0 || j+1 == s.CVCount(1-d);
	    // A control shared by two cells has to satisfy both.
	    const size_t first = j ? size_t((j-1)/degree) : 0;
	    const size_t last = std::min(size_t(j/degree),cross-1);
	    auto weight = [&](size_t k) {
		auto at = [&](size_t l) {return weights[d ? k*nu+l : l*nu+k];};
		return std::max(at(first),at(last));
	    };
	    std::array<ON_3dVector,degree> previous{};
	    for (size_t k = 0; k+1 < t.size(); ++k) {
		auto at = [&](int a) {
		    const int i = degree*int(k)+a;
		    return ON_3dPoint(s.CV(d ? j : i,d ? i : j));
		};
		std::array<ON_3dVector,degree> diff;
		for (int i = 0; i < degree; ++i)
		    diff[i] = at(i+1)-at(i);
		const double b = t[k+1]-t[k], a = k ? t[k]-t[k-1] : b;
		const double h = std::min(a,b);
		double left = 1, right = 1;
		for (int r = 1; r <= degree; ++r) {
		    left *= h/a;
		    right *= h/b;
		    if (edge && diff[0].Length() > data.guard)
			minimum_degree = std::max(minimum_degree,r);
		    if (k) {
			const double gap = (previous[r-1]*left-diff[0]*right).Length();
			if (edge && gap > data.guard)
			    continuity[k] = std::min(continuity[k],r-1);
			// A derivative mismatch can be absorbed on the
			// more permissive side of this join.
			if (gap > data.guard) {
			    const double score = gap*std::min(weight(k-1),weight(k));
			    jump[k][r-1] = std::max(jump[k][r-1],score);
			}
		    }
		    previous[r-1] = diff[degree-r];
		    for (int i = 0; i < degree-r; ++i)
			diff[i] = diff[i+1]-diff[i];
		}
	    }
	}
    }
};

struct TensorKnots {
    std::vector<int> copies;
    int spans = 1;
    int controls;

    TensorKnots(const TensorAxis &axis, int p) : copies(axis.continuity.size(),p), controls(p+1)
    {
	for (size_t k = 1; k+1 < copies.size(); ++k) {
	    copies[k] = std::max(0,p-axis.continuity[k]);
	    controls += copies[k];
	    if (copies[k])
		++spans;
	}
    }
};

// Refine near a cell whose bound or regularity test failed. Prefer
// large changes of derivatives in the original interior control rows.
// Repeated knots cost one control line without adding another span.
bool
refine_tensor(const TensorAxis axes[2], TensorKnots knots[2], size_t cell,
	int max_spans, int max_controls)
{
    const size_t nu = knots[0].copies.size()-1;
    int dir = -1;
    size_t cut = 0;
    double best = -1;
    for (int d : {0,1}) {
	const auto &line = knots[d];
	const auto &other = knots[1-d];
	if (line.controls >= max_controls/other.controls)
	    continue;
	const size_t i = d ? cell/nu : cell%nu;
	for (size_t k = 1; k+1 < line.copies.size(); ++k) {
	    if (line.copies[k] >= line.copies.front() ||
		    (!line.copies[k] && line.spans >= max_spans/other.spans))
		continue;
	    const size_t distance = k > i ? k-i : i+1-k;
	    const auto &jump = axes[d].jump[k];
	    const int smooth = line.copies.front()-line.copies[k];
	    const double score = *std::max_element(jump.begin(),jump.begin()+smooth)/double(distance);
	    if (score > best) {
		best = score;
		dir = d;
		cut = k;
	    }
	}
    }
    if (dir < 0)
	return false;
    auto &line = knots[dir];
    if (!line.copies[cut])
	++line.spans;
    ++line.copies[cut];
    ++line.controls;
    return true;
}

} // namespace

bool
fit_trimmed_tensor(const ON_NurbsSurface &region, const std::vector<double> &bounds,
	double tolerance, double edge_tolerance, TrimmedRegion &result)
{
    BicubicRegion data;
    if (!ON_IsValid(tolerance) || !(tolerance > 0) || !ON_IsValid(edge_tolerance) ||
	    !data.load(region,bounds,tolerance) || !(edge_tolerance > data.guard))
	return false;

    ON_NurbsSurface s = region;
    if (!space_tensor(region,data,s,true))
	return false;
    // Each original Bezier cell still traverses exactly the same
    // controls. Its local parameter, Jacobian and budget are unchanged.
    TrimmedRegion fit;
    if (!reduce_region(data,s,bounds,tolerance,fit.surface,fit.bound) || !tensor_trims(data,fit))
	return false;
    result = std::move(fit);
    return true;
}

bool
fit_tensor_region(const ON_NurbsSurface &region, const std::vector<double> &bounds,
	int max_spans, int max_controls, double tolerance, double edge_tolerance,
	TrimmedRegion &result)
{
    BicubicRegion data;
    if (max_spans < 1 || max_controls < 2*2 || !ON_IsValid(tolerance) || !(tolerance > 0) ||
	    !ON_IsValid(edge_tolerance) || !data.load(region,bounds,tolerance) ||
	    !(edge_tolerance > data.guard))
	return false;

    ON_NurbsSurface source = region;
    if (!space_tensor(region,data,source,false))
	return false;
    const double minimum = tolerance-*std::max_element(bounds.begin(),bounds.end());
    if (!(minimum > data.guard))
	return false;
    std::vector<double> weights;
    weights.reserve(bounds.size());
    for (double prior : bounds)
	weights.push_back(minimum/(tolerance-prior));
    const TensorAxis axes[] = {{source,0,data,weights},{source,1,data,weights}};
    TrimmedRegion best;
    int best_controls = 0;
    for (int p = axes[0].minimum_degree; p <= degree; ++p) {
	for (int q = axes[1].minimum_degree; q <= degree; ++q) {
	    TensorKnots knots[] = {{axes[0],p},{axes[1],q}};
	    for (;;) {
		const auto &u = knots[0], &v = knots[1];
		if (u.spans > max_spans/v.spans || u.controls > max_controls/v.controls)
		    break;
		const int count = u.controls*v.controls;
		const int spans = u.spans*v.spans;
		if ((best_controls && spans == max_spans && count >= best_controls) ||
			(u.controls == source.CVCount(0) && v.controls == source.CVCount(1)))
		    break;

		ON_NurbsSurface rows,trial;
		if (!fit_direction(source,0,data.breaks[0],u.copies,rows) ||
			!fit_direction(rows,1,data.breaks[1],v.copies,trial))
		    break;
		size_t failed = bounds.size();
		double upper;
		if (u.controls > 2 && v.controls > 2 &&
			!fit_interior(source,data,weights,trial))
		    break;
		if (data.certify(trial,bounds,tolerance,upper,&failed)) {
		    best.surface = trial;
		    best.bound = upper;
		    best_controls = count;
		    max_spans = spans;
		    break;
		}
		if (failed >= bounds.size() ||
			!refine_tensor(axes,knots,failed,max_spans,max_controls))
		    break;
	    }
	}
    }
    if (!best_controls || !tensor_trims(data,best))
	return false;
    result = std::move(best);
    return true;
}

namespace {

// Substitute each cell's polynomial UV map into the supporting
// Bezier patch. Subtract the old net from every starting control:
// affine interpolation then carries the residual through de Casteljau.
// Each blend raises both Bernstein degrees by three.
using Residual = std::vector<ON_3dVector>;

double
bernstein_product(int n, int i, int m, int j)
{
    auto choose = [](int a, int b) {
	double v = 1;
	for (int k = 1; k <= b; ++k)
	    v *= double(a-k+1)/k;
	return v;
    };
    return choose(n,i)*choose(m,j)/choose(n+m,i+j);
}

Residual
blend_residual(const Residual &a, const Residual &b, int n, const Net &uv, int d)
{
    // Product weights B_i^n B_k^3 / B_(i+k)^(n+3).
    constexpr int max_degree = degree*(1+2*degree);
    double weight[max_degree+1][order];
    for (int i = 0; i <= n; ++i)
	for (int k = 0; k < order; ++k)
	    weight[i][k] = bernstein_product(n,i,degree,k);

    const int width = n+order;
    Residual out(width*width,ON_3dVector::ZeroVector);
    for (int i = 0; i <= n; ++i)
	for (int j = 0; j <= n; ++j) {
	    const int r = i*(n+1)+j;
	    for (int k = 0; k < order; ++k)
		for (int l = 0; l < order; ++l) {
		    const double t = uv[k][l][d];
		    out[(i+k)*width+j+l] += (a[r]*(1-t)+b[r]*t)*(weight[i][k]*weight[j][l]);
		}
	}
    return out;
}

bool
bound_composition(const ON_BezierSurface &patch, const Net &source, const Net &uv,
	const Exterior &rim, double limit, double seam, double &upper)
{
    Residual rows[order][order];
    const int p = patch.Degree(0), q = patch.Degree(1);
    for (int i = 0; i <= p; ++i)
	for (int j = 0; j <= q; ++j) {
	    ON_3dPoint point;
	    if (!patch.GetCV(i,j,point) || !point.IsValid())
		return false;
	    for (const auto &row : source)
		for (const auto &x : row)
		    rows[i][j].push_back(point-x);
	}

    int n = degree;
    for (int r = p; r > 0; --r, n += degree)
	for (int i = 0; i < r; ++i)
	    for (int j = 0; j <= q; ++j)
		rows[i][j] = blend_residual(rows[i][j],rows[i+1][j],n,uv,0);
    for (int r = q; r > 0; --r, n += degree)
	for (int j = 0; j < r; ++j)
	    rows[0][j] = blend_residual(rows[0][j],rows[0][j+1],n,uv,1);

    upper = 0;
    for (int i = 0; i <= n; ++i)
	for (int j = 0; j <= n; ++j) {
	    const double cost = rows[0][0][i*(n+1)+j].Length();
	    if (!(cost <= limit) || (rim.includes(i,j,n) && !(cost <= seam)))
		return false;
	    upper = std::max(upper,cost);
	}
    return true;
}

ON_3dPoint
map_point(const Net &net, double u, double v)
{
    Curve row, left, right;
    for (int i = 0; i < order; ++i) {
	split(net[i],v,left,right);
	row[i] = left.back();
    }
    split(row,u,left,right);
    return left.back();
}

// Rows of the tensor basis at fixed UV coordinates. The outer loop
// can pass through the interior of the control lattice, so fixing
// its first and last rows would constrain the wrong curves.
bool
basis_row(const ON_NurbsSurface &s, const ON_3dPoint &uv, Eigen::MatrixXd &a,
	Eigen::Index row, double weight)
{
    int start[2];
    double values[2][order*order] = {};
    for (int d : {0,1}) {
	const int n = s.CVCount(d), ord = s.Order(d);
	start[d] = ON_NurbsSpanIndex(ord,n,s.Knot(d),uv[d],0,0);
	if (start[d] < 0 || start[d] > n-ord ||
		!ON_EvaluateNurbsBasis(ord,s.Knot(d)+start[d],uv[d],values[d]))
	    return false;
    }
    for (int i = 0; i < s.Order(0); ++i)
	for (int j = 0; j < s.Order(1); ++j)
	    a(row,(start[0]+i)*s.CVCount(1)+start[1]+j) = weight*values[0][i]*values[1][j];
    return true;
}

Range
parameter_range(const Net &net, int dir)
{
    Range r;
    for (const auto &row : net)
	for (const auto &p : row) {
	    r.lo = std::min(r.lo,p[dir]);
	    r.hi = std::max(r.hi,p[dir]);
	}
    return r;
}

struct FreeformDisk {
    const ChartDisk &disk;
    const std::vector<Net> &maps;
    std::vector<Curve> rim;
    std::vector<Exterior> exterior;
    ON_3dVector axis;
    ON_3dPoint origin;

    FreeformDisk(const ChartDisk &d, const std::vector<Net> &uv) :
	disk(d), maps(uv), exterior(uv.size(),Exterior{}), axis(d.normal()),
	origin(d.cells.front().controls[0][0]) {}

    bool valid()
    {
	if (!axis.Unitize() || maps.size() != disk.cells.size())
	    return false;
	for (const auto &m : maps) {
	    for (const auto &row : m)
		for (const auto &p : row)
		    if (!p.IsValid() || !(p.x >= 0 && p.x <= 1 && p.y >= 0 && p.y <= 1))
			return false;
	    if (!positive_jacobian(m,ON_3dVector::ZAxis))
		return false;
	}
	for (const auto &item : disk.sides) {
	    const auto &e = item.first;
	    const auto it = disk.sides.find({e.second,e.first});
	    if (it == disk.sides.end() || e.first > e.second)
		continue;
	    const auto a = item.second, b = it->second;
	    for (int i = 0; i < order; ++i)
		if (key(oriented(maps[a.cell],a.side,i,0)) !=
			key(oriented(maps[b.cell],b.side,degree-i,0)))
		    return false;
	}
	for (const auto &side : disk.rim) {
	    rim.push_back(cell_edge(maps[side.cell],side.side));
	    exterior[side.cell].edge(side.side) = true;
	}
	return simple_rim(rim,projection_roundoff);
    }

    // A simple knot can change curvature without crossing an old
    // polynomial domain. Choose the most central separating cut.
    double cut(int dir) const
    {
	std::vector<std::pair<double,double>> intervals;
	for (const auto &net : maps) {
	    const auto r = parameter_range(net,dir);
	    intervals.emplace_back(r.lo,r.hi);
	}
	std::sort(intervals.begin(),intervals.end());
	double best = 0, end = 0;
	for (const auto &interval : intervals) {
	    if (end > 0 && interval.first >= end && std::abs(end-0.5) < std::abs(best-0.5))
		best = end;
	    end = std::max(end,interval.second);
	}
	return best;
    }

    std::array<double,2> adaptive_cuts(double tolerance, double seam, double u, double v,
	    bool quadratic) const;
    bool solve(ON_NurbsSurface &s, double tolerance, double seam) const;
    bool certify(TrimmedRegion &fit, double tolerance, double seam) const;
};

// Rank locations by the reduction in squared XYZ residual when
// adding a hinge to a polynomial fit. A truncated square can
// capture a change of curvature when there is no slope break.
// Sample corners, edge midpoints and centers using the tighter
// applicable error budget.
std::array<double,2>
FreeformDisk::adaptive_cuts(double tolerance, double seam, double u, double v,
	bool quadratic) const
{
    constexpr int intervals = 2;
    constexpr int count = intervals+1;
    const Eigen::Index n = Eigen::Index(maps.size())*count*count;
    constexpr int bilinear_terms = 4;
    Eigen::MatrixXd basis(n,bilinear_terms+(quadratic ? 2 : 0)), rhs(n,3);
    std::vector<ON_3dPoint> uv(n);
    Eigen::Index row = 0;
    for (size_t k = 0; k < maps.size(); ++k) {
	const double slack = tolerance-disk.bounds[k];
	if (!(slack > disk.guard))
	    return {};
	for (int i = 0; i < count; ++i)
	    for (int j = 0; j < count; ++j) {
		const double x = double(i)/intervals, y = double(j)/intervals;
		const bool boundary = exterior[k].includes(i,j,intervals);
		const double w = 1/(boundary ? std::min(seam,slack) : slack);
		const auto p = map_point(maps[k],x,y);
		uv[row] = p;
		basis.row(row).head(bilinear_terms) << w,w*p.x,w*p.y,w*p.x*p.y;
		if (quadratic)
		    basis.row(row).tail(2) << w*p.x*p.x,w*p.y*p.y;
		const auto offset = map_point(disk.cells[k].controls,x,y)-origin;
		for (int d = 0; d < 3; ++d)
		    rhs(row,d) = w*offset[d];
		++row;
	    }
    }
    Eigen::ColPivHouseholderQR<Eigen::MatrixXd> qr(basis);
    const Eigen::MatrixXd residual = rhs-basis*qr.solve(rhs);
    const double tried[] = {u,v};
    std::array<double,2> best{};
    Eigen::VectorXd column(n);
    for (int d : {0,1}) {
	std::set<double> candidates;
	for (const auto &p : uv)
	    if (p[d] > projection_roundoff && p[d] < 1-projection_roundoff &&
		    std::abs(p[d]-tried[d]) > projection_roundoff)
		candidates.insert(p[d]);
	// Use quantiles on large disks to bound the number of projections.
	constexpr size_t max_sites = 32;
	const size_t stride = (candidates.size()+max_sites-1)/max_sites;
	size_t index = 0;
	double gain = 0;
	for (double t : candidates) {
	    if (index++ % stride)
		continue;
	    const GraphKnot knot{d,t};
	    for (Eigen::Index i = 0; i < n; ++i) {
		const double h = knot.positive(uv[i]);
		column(i) = basis(i,0)*(quadratic ? h*h : h);
	    }
	    const Eigen::VectorXd extra = column-basis*qr.solve(column);
	    const double length = extra.norm();
	    if (!(length > projection_roundoff*column.norm()))
		continue;
	    const double score = (residual.transpose()*extra).norm()/length;
	    if (score > gain) {
		gain = score;
		best[d] = t;
	    }
	}
    }
    return best;
}

/* Solve boundary equations first. Columns of Z span the numerical
 * kernel of the boundary operator. Only these combinations of XYZ
 * controls are available to the weighted interior least squares fit.
 * Sampling drives this solve, never the subsequent bounds. */
bool
FreeformDisk::solve(ON_NurbsSurface &s, double tolerance, double seam) const
{
    const int n = s.CVCount(0)*s.CVCount(1);
    const int intervals = degree*(s.Degree(0)+s.Degree(1));
    const Eigen::Index count = Eigen::Index(rim.size())*intervals;
    Eigen::MatrixXd a = Eigen::MatrixXd::Zero(count,n), b(count,3);
    Eigen::Index row = 0;
    for (size_t k = 0; k < rim.size(); ++k) {
	const auto side = disk.rim[k];
	const auto edge = cell_edge(disk.cells[side.cell].controls,side.side);
	for (int i = 0; i < intervals; ++i, ++row) {
	    // The following edge supplies the last endpoint.
	    const double t = double(i)/intervals;
	    Curve left, right;
	    split(rim[k],t,left,right);
	    if (!basis_row(s,left.back(),a,row,1.0))
		return false;
	    split(edge,t,left,right);
	    const auto offset = left.back()-origin;
	    for (int d = 0; d < 3; ++d)
		b(row,d) = offset[d];
	}
    }
    Eigen::ColPivHouseholderQR<Eigen::MatrixXd> qr(a);
    const Eigen::Index rank = qr.rank(), free_count = n-rank;
    Eigen::MatrixXd controls = qr.solve(b);
    if (!controls.allFinite() || !((a*controls-b).rowwise().norm().maxCoeff() <= seam))
	return false;
    if (free_count) {
	Eigen::MatrixXd z(n,free_count);
	z.bottomRows(free_count).setIdentity();
	z.topRows(rank) = qr.matrixR().topLeftCorner(rank,rank).triangularView<Eigen::Upper>()
	    .solve(-qr.matrixR().topRightCorner(rank,free_count));
	z = (qr.colsPermutation()*z).eval();

	const Quadrature rule;
	const Eigen::Index rows = Eigen::Index(maps.size())*order*order;
	Eigen::MatrixXd m = Eigen::MatrixXd::Zero(rows,n), rhs(rows,3);
	row = 0;
	for (size_t k = 0; k < maps.size(); ++k) {
	    const double slack = tolerance-disk.bounds[k];
	    if (!(slack > disk.guard))
		return false;
	    for (int i = 0; i < order; ++i)
		for (int j = 0; j < order; ++j, ++row) {
		    const double u = rule.node[i], v = rule.node[j];
		    const double w = rule.weight[i]*rule.weight[j]/slack;
		    if (!basis_row(s,map_point(maps[k],u,v),m,row,w))
			return false;
		    const auto p = map_point(disk.cells[k].controls,u,v)-origin;
		    for (int d = 0; d < 3; ++d)
			rhs(row,d) = w*p[d];
		}
	}
	Eigen::ColPivHouseholderQR<Eigen::MatrixXd> interior(m*z);
	if (interior.rank() != free_count)
	    return false;
	const Eigen::MatrixXd correction = interior.solve(rhs-m*controls);
	controls += z*correction;
	if (!controls.allFinite())
	    return false;
    }

    for (int i = 0; i < s.CVCount(0); ++i)
	for (int j = 0; j < s.CVCount(1); ++j) {
	    const int k = i*s.CVCount(1)+j;
	    const ON_3dVector v(controls(k,0),controls(k,1),controls(k,2));
	    if (!s.SetCV(i,j,origin+v))
		return false;
	}
    return s.IsValid();
}

// Each child retains the source-to-UV correspondence. Where a curved
// preimage of a knot still cuts a child, bound every active polynomial
// extension on the entire child. Their maximum covers the trimmed
// pieces without approximating the preimage by a straight line.
struct SpanBounds {
    const ON_NurbsSurface &surface;
    const std::vector<ON_BezierSurface> &spans;
    double guard;
    double limit;
    double seam;
    // A near-tangency must not trigger unbounded subdivision.
    static constexpr int max_depth = 16; // Successive halvings in either parameter.
    static constexpr int max_nodes = 256; // Per original cell, including failed parents.
    int remaining = max_nodes;
    double upper = 0;

    bool check(const Net &source, const Net &map, const Exterior &rim, int depth = max_depth)
    {
	if (remaining <= 0)
	    return false;
	--remaining;
	int first[2], last[2];
	double variation[2] = {};
	for (int d : {0,1}) {
	    auto span = [&](double t, int side) {
		return ON_NurbsSpanIndex(surface.Order(d),surface.CVCount(d),surface.Knot(d),t,side,0);
	    };
	    const auto r = parameter_range(map,d);
	    first[d] = span(r.lo,1);
	    last[d] = span(r.hi,-1);
	    if (first[d] < 0 || last[d] < first[d] || last[d] >= surface.SpanCount(d))
		return false;
	    if (last[d] == first[d])
		continue;
	    // Follow the direction of the UV variation across the cut.
	    const double width = r.hi-r.lo;
	    for (int i = 0; i < degree; ++i)
		for (int j = 0; j < order; ++j) {
		    variation[0] = std::max(variation[0],std::abs(map[i+1][j][d]-map[i][j][d])/width);
		    variation[1] = std::max(variation[1],std::abs(map[j][i+1][d]-map[j][i][d])/width);
		}
	}

	bool valid = true;
	double worst = 0;
	for (int i = first[0]; valid && i <= last[0]; ++i)
	    for (int j = first[1]; j <= last[1]; ++j) {
		double cost;
		if (!piece(source,map,rim,i,j,cost)) {
		    valid = false;
		    break;
		}
		worst = std::max(worst,cost);
	    }
	if (valid) {
	    upper = std::max(upper,worst);
	    return true;
	}
	if (!depth)
	    return false;
	// A true corner violation cannot be resolved by a tighter hull.
	for (int i : {0,degree})
	    for (int j : {0,degree}) {
		const auto &uv = map[i][j];
		ON_3dPoint p;
		if (!surface.EvPoint(uv.x,uv.y,p))
		    return false;
		const double dist = p.DistanceTo(source[i][j])+guard;
		if (dist > limit || (rim.includes(i,j,degree) && dist > seam))
		    return false;
	    }

	bool along_u = variation[0] >= variation[1];
	if (first[0] == last[0] && first[1] == last[1])
	    extent(map,along_u);
	Net a,b,left,right;
	bisect(source,along_u,a,b);
	bisect(map,along_u,left,right);
	Exterior low = rim, high = rim;
	low.high[along_u ? 0 : 1] = high.low[along_u ? 0 : 1] = false;
	return check(a,left,low,depth-1) && check(b,right,high,depth-1);
    }

    bool piece(const Net &source, Net uv, Exterior rim, int i, int j, double &cost) const
    {
	double roundoff = guard;
	for (int d : {0,1}) {
	    const int p = surface.Degree(d);
	    const int k = (d ? j : i)+p;
	    const double a = surface.Knot(d,k-1), b = surface.Knot(d,k);
	    if (!(a < b))
		return false;
	    double outside = 0;
	    for (auto &row : uv)
		for (auto &point : row) {
		    point[d] = (point[d]-a)/(b-a);
		    outside = std::max(outside,std::max(-point[d],point[d]-1));
		}
	    // Outside the span a de Casteljau blend can amplify error
	    // by |1-t|+|t|. Keep the combined amplification below four
	    // for up to six blends, bisecting before extrapolating farther.
	    constexpr double extension = 0.125;
	    if (!(outside <= extension))
		return false;
	    for (int k0 = 0; k0 < p; ++k0)
		roundoff *= 1+2*outside;
	}
	// Bound a rim arc only on spans it can reach. An isolated
	// contact at a knot is covered by continuity from the other
	// side. Retain arcs that lie entirely on a knot.
	for (int side = 0; side < 4; ++side) {
	    if (!rim.edge(side))
		continue;
	    const auto edge = cell_edge(uv,side);
	    for (int d : {0,1}) {
		Range r;
		for (const auto &p : edge) {
		    r.lo = std::min(r.lo,p[d]);
		    r.hi = std::max(r.hi,p[d]);
		}
		if ((r.hi <= 0 && r.lo < 0) || (r.lo >= 1 && r.hi > 1))
		    rim.edge(side) = false;
	    }
	}
	const auto &patch = spans[i+j*surface.SpanCount(0)];
	double error;
	if (!bound_composition(patch,source,uv,rim,limit-roundoff,seam-roundoff,error))
	    return false;
	cost = error+roundoff;
	return true;
    }
};


bool
FreeformDisk::certify(TrimmedRegion &fit, double tolerance, double seam) const
{
    const auto &s = fit.surface;
    const int nu = s.SpanCount(0), nv = s.SpanCount(1);
    std::vector<ON_BezierSurface> spans(nu*nv);
    std::vector<Curve> border_curves(2*(nu+nv));
    ON_3dVector x;
    if (!x.PerpendicularTo(axis) || !x.Unitize())
	return false;
    const auto y = ON_CrossProduct(axis,x);
    double guard = disk.guard;
    for (int i = 0; i < nu; ++i) {
	for (int j = 0; j < nv; ++j) {
	    auto &patch = spans[i+j*nu];
	    if (!s.ConvertSpanToBezier(i,j,patch))
		return false;
	    Net net{};
	    double speed[2] = {};
	    for (int u = 0; u < s.Order(0); ++u)
		for (int v = 0; v < s.Order(1); ++v) {
		    auto &p = net[u][v];
		    if (!patch.GetCV(u,v,p) || !p.IsValid())
			return false;
		    guard = std::max(guard,projection_roundoff*p.MaximumCoordinate());
		    if (u)
			speed[0] = std::max(speed[0],p.DistanceTo(net[u-1][v]));
		    if (v)
			speed[1] = std::max(speed[1],p.DistanceTo(net[u][v-1]));
		}
	    // Map roundoff can be amplified on narrow spans. Use
	    // the derivative hulls to bound the change in XYZ.
	    double sensitivity = 0;
	    for (int d : {0,1}) {
		const int k = (d ? j : i)+s.Degree(d);
		const double width = s.Knot(d,k)-s.Knot(d,k-1);
		if (!(width > 0))
		    return false;
		sensitivity += speed[d]*s.Degree(d)/width;
	    }
	    guard = std::max(guard,projection_roundoff*sensitivity);
	    net = elevated_panel(net,s.Degree(0),s.Degree(1));
	    if (!positive_jacobian(net,axis))
		return false;
	    if (!j)
		border_curves[i] = cell_edge(net,0);
	    if (i+1 == nu)
		border_curves[nu+j] = cell_edge(net,1);
	    if (j+1 == nv)
		border_curves[2*nu+nv-1-i] = cell_edge(net,2);
	    if (!i)
		border_curves[2*(nu+nv)-1-j] = cell_edge(net,3);
	}
    }

    // A simple outer rectangle in projection and positive Jacobians
    // give a one-to-one support, including the portions outside the trim.
    for (auto &c : border_curves)
	for (auto &p : c) {
	    const auto v = p-origin;
	    p = ON_3dPoint(v*x,v*y,0);
	}
    if (!(guard < seam) || !simple_rim(border_curves,guard))
	return false;

    for (size_t k = 0; k < maps.size(); ++k) {
	SpanBounds test{s,spans,guard,tolerance-disk.bounds[k],seam};
	if (!test.check(disk.cells[k].controls,maps[k],exterior[k]))
	    return false;
	fit.bound = std::max(fit.bound,disk.bounds[k]+test.upper);
    }
    return fit.bound <= tolerance && make_trims(rim,fit);
}

// Chord distance between unit normals is monotone in the angle.
// A failed evaluation carries the worst possible score. Sampling
// ranks already certified surfaces and never relaxes a bound.
constexpr double max_normal_distance = 2.0;

// OpenNURBS one-sided evaluation quadrants in the UV plane.
enum Quadrant { north_east = 1, north_west, south_west, south_east };

bool
surface_normal(const ON_NurbsSurface &s, const ON_3dPoint &uv, Quadrant side, ON_3dVector &normal)
{
    ON_3dPoint p;
    ON_3dVector du,dv;
    if (!s.Ev1Der(uv.x,uv.y,p,du,dv,side,nullptr))
	return false;
    normal = ON_CrossProduct(du,dv);
    return normal.Unitize();
}

// The common coordinate increases along the first arc and backwards
// along the second. Knot spacing, degree and transverse speeds may differ.
struct Ribbon {
    const ON_NurbsSurface &s;
    TangentSide arc;
    int d; // Along the side in the tensor lattice.
    int boundary;
    int inner;
    double start;
    double end;
    double slack;
    double guard = 0;
    std::vector<int> column;

    Ribbon(const ON_NurbsSurface &surface, TangentSide side, bool reverse, double allowance)
	: s(surface), arc(side), d(side.side%2), slack(allowance)
    {
	const bool high = arc.side == 1 || arc.side == 2;
	boundary = high ? s.CVCount(1-d)-1 : 0;
	inner = boundary+(high ? -1 : 1);
	const auto domain = s.Domain(d);
	auto parameter = [&](double t) {
	    return domain.ParameterAt(arc.side < 2 ? t : 1-t);
	};
	start = parameter(reverse ? arc.end : arc.begin);
	end = parameter(reverse ? arc.begin : arc.end);
    }

    bool load(Breaks &cuts, int &columns, bool isolated)
    {
	if (!(arc.begin >= 0 && arc.begin < arc.end && arc.end <= 1) ||
		!ON_IsValid(start) || !ON_IsValid(end) || !(std::abs(end-start) > 0))
	    return false;
	for (int k = 0; k < s.KnotCount(d); ++k) {
	    const double t = (s.Knot(d,k)-start)/(end-start);
	    if (t > 0 && t < 1)
		cuts.push_back(t);
	}
	for (int i = 0; i < s.CVCount(0); ++i)
	    for (int j = 0; j < s.CVCount(1); ++j) {
		ON_3dPoint p;
		if (!s.GetCV(i,j,p) || !p.IsValid())
		    return false;
		guard = std::max(guard,projection_roundoff*p.MaximumCoordinate());
	    }

	column.assign(s.CVCount(d),-1);
	// Leave the opposite first row and the end columns fixed.
	// Do not move even part of a basis function on another arc.
	if (s.CVCount(1-d) < 4 || !(slack > guard))
	    return true;
	for (int i = 2; i < s.CVCount(d)-2; ++i) {
	    if (s.Knot(d,i-1) < std::min(start,end) ||
		    s.Knot(d,i+s.Degree(d)) > std::max(start,end))
		continue;
	    // A split cubic span with a simple midpoint knot has five
	    // controls. Only the middle one leaves both end jets fixed.
	    if (isolated && i%(degree+1) != 2)
		continue;
	    column[i] = columns;
	    columns += 3;
	}
	return true;
    }

    double parameter(double t) const
    {
	return (1-t)*start+t*end;
    }

    bool control(const ON_NurbsSurface &surface, int i, int row, ON_3dPoint &p) const
    {
	return surface.GetCV(d ? row : i,d ? i : row,p);
    }
};

// Evaluate a fixed span even at its endpoints. Opposite one-sided
// limits at a T-junction need not have the same tangent.
struct RibbonSpan {
    const Ribbon &r;
    int span;

    RibbonSpan(const Ribbon &side, double t) : r(side),
	span(ON_NurbsSpanIndex(r.s.Order(r.d),r.s.CVCount(r.d),r.s.Knot(r.d),
		    r.parameter(t),0,0)) {}

    bool basis(double t, double *values) const
    {
	const int n = r.s.Order(r.d);
	return span >= 0 && span+n <= r.s.CVCount(r.d) &&
	    ON_EvaluateNurbsBasis(n,r.s.Knot(r.d)+span,r.parameter(t),values);
    }

    // Recover the cubic Bernstein trace from endpoint values and
    // derivatives, including lower-degree spans by elevation.
    bool trace(const ON_NurbsSurface &s, double lo, double hi, Curve &edge, Curve &row,
	    const ON_3dVector &shift = ON_3dVector::ZeroVector) const
    {
	const int n = s.Order(r.d);
	if (span < 0 || span+n > s.CVCount(r.d))
	    return false;
	const auto *knots = s.Knot(r.d)+span;
	const double scale = (hi-lo)*(r.end-r.start)/degree;
	for (int j : {0,degree}) {
	    double values[order*order] = {};
	    if (!basis(j ? hi : lo,values) ||
		    !ON_EvaluateNurbsBasisDerivatives(n,knots,1,values))
		return false;
	    for (int layer : {r.boundary,r.inner}) {
		auto &c = layer == r.boundary ? edge : row;
		ON_3dPoint origin;
		ON_3dVector point = ON_3dVector::ZeroVector, delta = point;
		for (int i = 0; i < n; ++i) {
		    ON_3dPoint p;
		    if (!r.control(s,span+i,layer,p))
			return false;
		    if (!i)
			origin = p;
		    point += (p-origin)*values[i];
		    delta += (p-origin)*values[n+i];
		}
		c[j] = (origin-shift)+point;
		c[j ? degree-1 : 1] = c[j]+delta*(j ? -scale : scale);
	    }
	}
	return true;
    }
};

bool
matching_arc(const RibbonSpan &a, const RibbonSpan &b, double lo, double hi, double limit)
{
    // Evaluate both traces relative to the same nearby control.
    // Absolute model coordinates can consume the entire sewing budget
    // even when two small arcs are bitwise identical.
    ON_3dPoint origin;
    if (!a.r.control(a.r.s,a.span,a.r.boundary,origin))
	return false;
    const auto shift = origin-ON_3dPoint::Origin;
    double scale = 0;
    for (const auto *piece : {&a,&b}) {
	const auto &r = piece->r;
	for (int i = 0; i < r.s.Order(r.d); ++i) {
	    ON_3dPoint p;
	    if (!r.control(r.s,piece->span+i,r.boundary,p))
		return false;
	    scale = std::max(scale,p.DistanceTo(origin));
	}
    }
    Curve x,y,inner;
    if (!a.trace(a.r.s,lo,hi,x,inner,shift) || !b.trace(b.r.s,lo,hi,y,inner,shift))
	return false;
    const double guard = 2*projection_roundoff*scale;
    for (int i = 0; i < order; ++i)
	if (!(x[i].DistanceTo(y[i])+guard <= limit))
	    return false;
    return true;
}

// Each unnormalized normal is a product of a quadratic edge
// derivative and a cubic transverse derivative. Opposing traces
// run in opposite directions in the common coordinate.
using Normals = std::array<ON_3dVector,jac_order>;

bool
normal_controls(const Curve &edge, const std::array<ON_3dVector,order> &derivative,
	double guard, Normals &normals)
{
    normals.fill(ON_3dVector::ZeroVector);
    for (int i = 0; i < degree; ++i) {
	const auto tangent = edge[i+1]-edge[i];
	if (!(tangent.Length() > guard))
	    return false;
	for (int j = 0; j < order; ++j) {
	    const double w = bernstein_product(degree-1,i,degree,j);
	    normals[i+j] += ON_CrossProduct(tangent,derivative[j])*w;
	}
    }
    return true;
}

bool
normal_controls(const Curve &edge, const Curve &row, double guard, Normals &normals)
{
    std::array<ON_3dVector,order> derivative;
    for (int i = 0; i < order; ++i)
	derivative[i] = row[i]-edge[i];
    return normal_controls(edge,derivative,guard,normals);
}

// The dot and cross products have the same positive scale factor.
// The cone cos(limit)*|cross| < sin(limit)*dot is convex up to
// a right angle, where the condition reduces to a positive dot.
// Check every Bernstein control in this cone, bisecting inconclusive
// intervals. This tests the full seam, including both knot limits.
struct AngleControl {
    ON_3dVector cross = ON_3dVector::ZeroVector;
    double dot = 0;
};

constexpr int angle_degree = 2*(jac_order-1);
using AngleControls = std::array<AngleControl,angle_degree+1>;

bool
inside_cone(AngleControls c, double sine, double cosine, int depth)
{
    bool inside = true;
    for (int i = 0; i <= angle_degree; ++i) {
	if (cosine*c[i].cross.Length() < sine*c[i].dot)
	    continue;
	if (!depth || !i || i == angle_degree)
	    return false;
	inside = false;
    }
    if (inside)
	return true;
    AngleControls left,right;
    for (int i = 0; i <= angle_degree; ++i) {
	const int last = angle_degree-i;
	left[i] = c.front();
	right[last] = c[last];
	for (int j = 0; j < last; ++j) {
	    c[j].cross = (c[j].cross+c[j+1].cross)*0.5;
	    c[j].dot = (c[j].dot+c[j+1].dot)*0.5;
	}
    }
    return inside_cone(left,sine,cosine,depth-1) && inside_cone(right,sine,cosine,depth-1);
}

bool
bounded_angle(const Normals &x, const Normals &y, double peak)
{
    AngleControls c;
    for (int i = 0; i < jac_order; ++i)
	for (int j = 0; j < jac_order; ++j) {
	    const double w = bernstein_product(jac_order-1,i,jac_order-1,j);
	    // Reverse the normal on the second arc.
	    c[i+j].dot -= w*(x[i]*y[j]);
	    c[i+j].cross -= ON_CrossProduct(x[i],y[j])*w;
	}
    // The chord for 90 degrees rounds to sqrt(2), whose square
    // can exceed two. Reject obtuse limits before clamping roundoff.
    if (!(peak > 0 && peak <= std::sqrt(2.0)))
	return false;
    const double cosine = std::max(0.0,1-0.5*peak*peak);
    const double sine = peak*std::sqrt(1-0.25*peak*peak);
    return inside_cone(c,sine,cosine,2*jacobian_depth);
}

bool
bounded_angle(const RibbonSpan &a, const RibbonSpan &b,
	const ON_NurbsSurface &s, const ON_NurbsSurface &t,
	double lo, double hi, double peak)
{
    Curve edge,row;
    Normals x,y;
    return a.trace(s,lo,hi,edge,row) && normal_controls(edge,row,a.r.guard,x) &&
	b.trace(t,lo,hi,edge,row) && normal_controls(edge,row,b.r.guard,y) &&
	bounded_angle(x,y,peak);
}

// Rotation around the boundary tangent depends on normal displacement
// divided by the perpendicular height of the first interior row.
// Tangential motion and differences in transverse speed cancel.
struct RibbonJet {
    ON_3dVector tangent, normal;
    double height;
    double values[order*order] = {};

    bool evaluate(const RibbonSpan &piece, const ON_NurbsSurface &s, double t)
    {
	const auto &r = piece.r;
	const int n = s.Order(r.d);
	if (!piece.basis(t,values) ||
		!ON_EvaluateNurbsBasisDerivatives(n,s.Knot(r.d)+piece.span,1,values))
	    return false;
	ON_3dVector inward = ON_3dVector::ZeroVector;
	tangent = ON_3dVector::ZeroVector;
	ON_3dPoint origin;
	for (int i = 0; i < n; ++i) {
	    ON_3dPoint p,q;
	    if (!r.control(s,piece.span+i,r.boundary,p) ||
		    !r.control(s,piece.span+i,r.inner,q))
		return false;
	    if (!i)
		origin = p;
	    tangent += (p-origin)*values[n+i];
	    inward += (q-p)*values[i];
	}
	if (r.arc.side >= 2)
	    tangent = -tangent;
	if (!tangent.Unitize())
	    return false;
	normal = ON_CrossProduct(tangent,inward);
	height = normal.Length();
	return height > r.guard && normal.Unitize();
    }

    void append(const RibbonSpan &piece, int row, double weight,
	    std::vector<Eigen::Triplet<double>> &entries) const
    {
	const auto &r = piece.r;
	for (int i = 0; i < r.s.Order(r.d); ++i) {
	    const int col = r.column[piece.span+i];
	    if (col < 0)
		continue;
	    const double scale = weight*r.slack*values[i]/height;
	    for (int k = 0; k < 3; ++k)
		entries.emplace_back(row,col+k,scale*normal[k]);
	}
    }
};

// Require a measurable RMS reduction before retaining a denser net.
constexpr double minimum_gain = 0.02;
constexpr double energy_ratio = (1-minimum_gain)*(1-minimum_gain);

struct JointScore {
    double peak = 0;
    double energy = 0;
};

struct TangentJoint {
    Ribbon a,b;
    Breaks cuts{0,1};
    int columns = 0;

    TangentJoint(const ON_NurbsSurface &s, TangentSide first, double left,
	    const ON_NurbsSurface &t, TangentSide second, double right)
	: a(s,first,false,left), b(t,second,true,right) {}

    bool prepare(bool isolated)
    {
	if (!a.load(cuts,columns,isolated) || !b.load(cuts,columns,isolated))
	    return false;
	std::sort(cuts.begin(),cuts.end());
	cuts.erase(std::unique(cuts.begin(),cuts.end()),cuts.end());
	return true;
    }

    bool solve(double sewing, Eigen::VectorXd &step, bool isolated)
    {
	if (!prepare(isolated) || !columns)
	    return false;
	const Quadrature rule;
	const int rows = int(cuts.size()-1)*order;
	std::vector<Eigen::Triplet<double>> entries;
	Eigen::VectorXd rhs = Eigen::VectorXd::Zero(rows+columns);
	int row = 0;
	for (size_t k = 1; k < cuts.size(); ++k) {
	    const double lo = cuts[k-1], hi = cuts[k], mid = (lo+hi)/2;
	    const RibbonSpan left(a,mid), right(b,mid);
	    if (!(lo < mid && mid < hi) ||
		    !matching_arc(left,right,lo,hi,sewing))
		return false;
	    for (int j = 0; j < order; ++j, ++row) {
		const double t = lo+(hi-lo)*rule.node[j];
		RibbonJet x,y;
		if (!x.evaluate(left,a.s,t) || !y.evaluate(right,b.s,t) ||
			x.tangent*y.tangent >= 0 || x.normal*y.normal <= 0)
		    return false;
		const double weight = rule.weight[j]*std::sqrt(hi-lo);
		// The two oriented tangents are opposite. The signed
		// rotations therefore add in the joint equation.
		const auto cross = ON_CrossProduct(x.normal,y.normal);
		rhs[row] = weight*std::atan2(cross*x.tangent,x.normal*y.normal);
		x.append(left,row,weight,entries);
		y.append(right,row,weight,entries);
	    }
	}

	// Penalize consumption of a face's remaining allowance.
	// Moving every control by its allowance costs the initial RMS.
	const double penalty = rhs.norm()/std::sqrt(double(columns/3));
	if (!(penalty > ON_SQRT_EPSILON))
	    return false;
	if (!isolated) {
	    for (int i = 0; i < columns; ++i)
		entries.emplace_back(rows+i,i,penalty);
	} else {
	    // Each movable control is surrounded by fixed controls.
	    // Bound its tendency to introduce a narrow bump in either
	    // direction by penalizing slope change over its support.
	    for (const Ribbon *r : {&a,&b}) {
		for (int i = 0; i < int(r->column.size()); ++i) {
		    const int c = r->column[i];
		    if (c < 0)
			continue;
		    ON_3dPoint l,m,n,e;
		    if (!r->control(r->s,i-1,r->inner,l) || !r->control(r->s,i,r->inner,m) ||
			    !r->control(r->s,i+1,r->inner,n) || !r->control(r->s,i,r->boundary,e))
			return false;
		    double spacing = std::min(m.DistanceTo(e),0.5*l.DistanceTo(n));
		    if (!(spacing > r->guard))
			return false;
		    double width = r->s.Knot(r->d,i+degree)-r->s.Knot(r->d,i-1);
		    double weight = std::sqrt(width/std::abs(r->end-r->start))*r->slack/spacing;
		    for (int d = 0; d < 3; ++d)
			entries.emplace_back(rows+c+d,c+d,std::hypot(penalty,weight));
		}
	    }
	}
	using Sparse = Eigen::SparseMatrix<double>;
	Sparse matrix(rows+columns,columns);
	matrix.setFromTriplets(entries.begin(),entries.end());
	Eigen::SparseQR<Sparse,Eigen::COLAMDOrdering<int>> qr;
	qr.compute(matrix);
	if (qr.info() != Eigen::Success || qr.rank() != columns)
	    return false;
	step = qr.solve(rhs);
	return qr.info() == Eigen::Success && step.allFinite();
    }

    bool measure(const ON_NurbsSurface &s, const ON_NurbsSurface &t, JointScore &score,
	    double peak_limit = 0, bool allow_obtuse = false) const
    {
	// Test both limits at each knot, plus an independent uniform
	// grid twice as dense as the Gauss rule used by the solve.
	constexpr int intervals = 2*order;
	for (size_t k = 1; k < cuts.size(); ++k) {
	    const double lo = cuts[k-1], hi = cuts[k], mid = (lo+hi)/2;
	    const RibbonSpan left(a,mid), right(b,mid);
	    if (peak_limit > 0 && !bounded_angle(left,right,s,t,lo,hi,peak_limit))
		return false;
	    for (int j = 0; j <= intervals; ++j) {
		const double u = lo+(hi-lo)*j/intervals;
		RibbonJet x,y;
		if (!x.evaluate(left,s,u) || !y.evaluate(right,t,u) ||
			(!allow_obtuse && x.normal*y.normal <= 0) || x.tangent*y.tangent >= 0)
		    return false;
		const double distance = (x.normal-y.normal).Length();
		score.peak = std::max(score.peak,distance);
		score.energy += distance*distance*(hi-lo)*(j && j < intervals ? 1.0 : 0.5);
	    }
	}
	return true;
    }
};

// An unchanged boundary does not prevent folds in a nearby span.
// Require a positive projected Jacobian for both nets in a common
// local frame. Skip untouched spans, including empty repeated knots.
bool
regular_update(const Ribbon &r, const ON_NurbsSurface &trial)
{
    const auto &s = r.s;
    for (int i = 0; i <= s.CVCount(r.d)-s.Order(r.d); ++i) {
	bool active = false;
	for (int k = i; k < i+s.Order(r.d); ++k)
	    active |= r.column[k] >= 0;
	if (!active)
	    continue;
	const int p = s.Degree(1-r.d);
	const int last = std::min(r.inner,s.CVCount(1-r.d)-p-1);
	for (int j = std::max(0,r.inner-p); j <= last; ++j) {
	    const int span[] = {r.d ? j : i,r.d ? i : j};
	    ON_3dPoint uv = ON_3dPoint::Origin;
	    bool empty = false;
	    for (int d : {0,1}) {
		const int k = span[d]+s.Degree(d);
		const double lo = s.Knot(d,k-1), hi = s.Knot(d,k);
		empty |= !(lo < hi);
		uv[d] = (lo+hi)/2;
	    }
	    if (empty)
		continue;
	    ON_3dVector normal;
	    if (!surface_normal(s,uv,north_east,normal))
		return false;
	    for (const auto *surface : {&s,&trial}) {
		ON_BezierSurface piece;
		if (!surface->ConvertSpanToBezier(span[0],span[1],piece))
		    return false;
		Net net{};
		for (int u = 0; u < s.Order(0); ++u)
		    for (int v = 0; v < s.Order(1); ++v)
			if (!piece.GetCV(u,v,net[u][v]) || !net[u][v].IsValid())
			    return false;
		if (!positive_jacobian(elevated_panel(net,s.Degree(0),s.Degree(1)),normal))
		    return false;
	    }
	}
    }
    return true;
}

bool
move_ribbon(const Ribbon &r, const Eigen::VectorXd &step, double scale,
	ON_NurbsSurface &trial, double &cost)
{
    trial = r.s;
    cost = 0;
    for (int i = 0; i < r.s.CVCount(r.d); ++i) {
	const int k = r.column[i];
	if (k < 0)
	    continue;
	ON_3dPoint p;
	if (!r.control(r.s,i,r.inner,p))
	    return false;
	const ON_3dVector delta(step[k],step[k+1],step[k+2]);
	const auto q = p+delta*(scale*(r.slack-r.guard));
	if (!q.IsValid() || !trial.SetCV(r.d ? r.inner : i,r.d ? i : r.inner,q))
	    return false;
	cost = std::max(cost,p.DistanceTo(q));
    }
    if (!(cost > 0))
	return true;
    // Unchanged knots and nonnegative basis functions bound the
    // displacement everywhere by the largest actual control move.
    cost += r.guard;
    trial.DestroyRuntimeCache();
    return cost <= r.slack && trial.IsValid() && regular_update(r,trial);
}

} // namespace

bool
fit_joint_tangents(ON_NurbsSurface &a, TangentSide first, double &bound_a,
	ON_NurbsSurface &b, TangentSide second, double &bound_b,
	double tolerance, double edge_tolerance)
{
    return fit_joint_tangents(a,first,bound_a,b,second,bound_b,tolerance,edge_tolerance,0);
}

bool
fit_joint_tangents(ON_NurbsSurface &a, TangentSide first, double &bound_a,
	ON_NurbsSurface &b, TangentSide second, double &bound_b,
	double tolerance, double edge_tolerance, double crease)
{
    auto valid = [tolerance](const ON_NurbsSurface &s, TangentSide arc, double prior) {
	return arc.side >= 0 && arc.side < 4 && prior >= 0 && prior <= tolerance &&
	    s.Dimension() == 3 && !s.IsRational() && s.IsValid() &&
	    s.Degree(0) <= degree && s.Degree(1) <= degree && s.IsClamped(0) && s.IsClamped(1);
    };
    if (&a == &b || &bound_a == &bound_b || !ON_IsValid(tolerance) ||
	    !ON_IsValid(edge_tolerance) || !(tolerance > 0 && edge_tolerance > 0) ||
	    !valid(a,first,bound_a) || !valid(b,second,bound_b))
	return false;

    TangentJoint joint(a,first,tolerance-bound_a,b,second,tolerance-bound_b);
    Eigen::VectorXd step;
    JointScore initial;
    if (!joint.solve(edge_tolerance,step,crease > 0) || !joint.measure(a,b,initial,crease))
	return false;
    double length = 1;
    for (int i = 0; i < step.size(); i += 3)
	length = std::max(length,step.segment<3>(i).norm());
    double scale = 1/length;
    // Backtrack when the linearization overshoots or a span cannot
    // be certified. Never commit just one half of a rejected step.
    constexpr int attempts = 8;
    for (int i = 0; i < attempts; ++i, scale *= 0.5) {
	ON_NurbsSurface left,right;
	double da,db;
	JointScore trial;
	if (!move_ribbon(joint.a,step,scale,left,da) ||
		!move_ribbon(joint.b,step,scale,right,db) ||
		bound_a+da > tolerance || bound_b+db > tolerance ||
		!joint.measure(left,right,trial,crease > 0 ?
			std::min(crease,initial.peak+ON_SQRT_EPSILON) : initial.peak+ON_SQRT_EPSILON) ||
		!(trial.energy < initial.energy*(crease > 0 ? energy_ratio : 1-ON_SQRT_EPSILON)))
	    continue;
	a = std::move(left);
	b = std::move(right);
	bound_a += da;
	bound_b += db;
	return true;
    }
    return false;
}

namespace {

// Test the entire support, including controls influencing two rows.
// Adjacent smooth arcs may cover it together across a T-junction.
bool
covered(const Ribbon &r, int i, const TangentArcs &arcs)
{
    const auto domain = r.s.Domain(r.d);
    double lo = domain.NormalizedParameterAt(r.s.Knot(r.d,i-1));
    double hi = domain.NormalizedParameterAt(r.s.Knot(r.d,i+degree));
    if (r.arc.side >= 2) {
	const double start = 1-hi;
	hi = 1-lo;
	lo = start;
    }
    for (const auto &a : arcs) {
	if (a.side.side == r.arc.side && a.side.begin <= lo)
	    lo = std::max(lo,a.side.end);
    }
    return lo >= hi;
}

// This system has one column per movable control and one vector
// right hand side. An intersection of two rows gets one unknown.
struct RowSystem {
    std::map<std::pair<int,int>,int> column;
    std::vector<Eigen::Triplet<double>> entries;
    Eigen::MatrixXd rhs;

    RowSystem(const ON_NurbsSurface &s, const TangentArcs &arcs)
    {
	std::set<std::pair<int,int>> locked;
	for (int side = 0; side < 4; ++side) {
	    const Ribbon r(s,{side},false,0);
	    for (int k = 1; k < s.CVCount(r.d)-1; ++k) {
		const auto key = r.d ? std::make_pair(r.inner,k) : std::make_pair(k,r.inner);
		if (!covered(r,k,arcs))
		    locked.insert(key);
		else
		    column.emplace(key,0);
	    }
	}
	for (const auto &key : locked)
	    column.erase(key);
	int n = 0;
	for (auto &entry : column)
	    entry.second = n++;
	rhs = Eigen::MatrixXd::Zero(n,3);
    }

    void add(const RibbonSpan &span, const RibbonJet &jet, const ON_3dVector &offset, double weight)
    {
	const auto &r = span.r;
	int id[order];
	for (int k = 0; k < order; ++k) {
	    const int along = span.span+k;
	    auto it = column.find(r.d ? std::make_pair(r.inner,along) : std::make_pair(along,r.inner));
	    id[k] = it == column.end() ? -1 : it->second;
	}
	for (int k = 0; k < order; ++k) {
	    if (id[k] < 0)
		continue;
	    const double w = weight*jet.values[k];
	    for (int c = 0; c < 3; ++c)
		rhs(id[k],c) += w*offset[c];
	    for (int l = 0; l < order; ++l)
		if (id[l] >= 0)
		    entries.emplace_back(id[k],id[l],w*jet.values[l]);
	}
    }
};

} // namespace


/*
 * Milroy et al. (1995, doi:10.1016/0010-4485(95)00020-R) describe
 * approximate G1 optimization of fitted B-spline patches. Here we
 * keep the shared curve fixed and move the first interior rows
 * toward sampled tangent planes. Agreement at the samples does
 * not establish G1 continuity along the entire join.
 */
bool
tangent_rows(const ON_NurbsSurface &s, const TangentArcs &arcs, int minimum_sites,
	TangentMoves &moves)
{
    auto sorted = arcs;
    std::sort(sorted.begin(),sorted.end(),[](const TangentArc &a, const TangentArc &b) {
	return a.side.begin < b.side.begin;
    });
    RowSystem system(s,sorted);
    if (system.column.empty())
	return false;
    for (const auto &arc : arcs) {
	TangentJoint joint(s,arc.side,0,*arc.neighbor,arc.opposite,0);
	if (!joint.prepare(false))
	    return false;
	for (size_t k = 1; k < joint.cuts.size(); ++k) {
	    const double lo = joint.cuts[k-1], hi = joint.cuts[k], mid = (lo+hi)/2;
	    const RibbonSpan left(joint.a,mid), right(joint.b,mid);
	    const int count = std::max(order,int(std::ceil(minimum_sites*(hi-lo))));
	    const double weight = (arc.side.end-arc.side.begin)*(hi-lo)/count;
	    for (int j = 0; j < count; ++j) {
		const double t = lo+(hi-lo)*(j+0.5)/count;
		RibbonJet a,b;
		if (!a.evaluate(left,s,t) || !b.evaluate(right,*arc.neighbor,t) ||
			a.tangent*b.tangent >= 0)
		    return false;
		// Rotate about the fixed edge to the common bisector.
		// Retain this side's own transverse height and shear.
		ON_3dVector n = a.normal+b.normal;
		if (!n.Unitize())
		    return false;
		const auto offset = a.height*ON_CrossProduct(n-a.normal,a.tangent);
		system.add(left,a,offset,weight);
	    }
	}
    }

    // Damp weakly supported modes relative to their diagonal weight.
    constexpr double damping = 0.02;
    using Sparse = Eigen::SparseMatrix<double>;
    Sparse gram(system.rhs.rows(),system.rhs.rows());
    gram.setFromTriplets(system.entries.begin(),system.entries.end());
    gram.diagonal() *= 1+damping;
    Eigen::SimplicialLDLT<Sparse> solver(gram);
    if (solver.info() != Eigen::Success)
	return false;
    const Eigen::MatrixXd step = solver.solve(system.rhs);
    if (solver.info() != Eigen::Success || !step.allFinite())
	return false;
    moves.clear();
    for (const auto &entry : system.column) {
	const int i = entry.second;
	moves.push_back({entry.first.first,entry.first.second,ON_3dVector(step(i,0),step(i,1),step(i,2))});
    }
    return true;
}


bool
tangents_improve(const ON_NurbsSurface &s, const ON_NurbsSurface &trial,
	const TangentArcs &arcs, bool allow_obtuse)
{
    // Score against the current neighbors. Even when their own updates
    // are shortened or rejected the aggregate energy must decrease.
    double change = 0;
    for (const auto &arc : arcs) {
	TangentJoint joint(s,arc.side,0,*arc.neighbor,arc.opposite,0);
	JointScore old, next;
	if (!joint.prepare(false) ||
		!joint.measure(s,*arc.neighbor,old,0,allow_obtuse) ||
		!joint.measure(trial,*arc.neighbor,next,0,allow_obtuse))
	    return false;
	if (!allow_obtuse && next.peak > old.peak+ON_SQRT_EPSILON)
	    return false;
	change += next.energy-old.energy;
    }
    return change < 0;
}


// Chart conversion has a certified budget rather than an atlas of
// source samples. Keep the hull bound and positive Jacobian tests
// used by the pairwise fitter, now for the combined control move.
bool
fit_chart_tangents(ON_NurbsSurface &s, const TangentArcs &arcs, const TangentMoves &moves,
	double &bound, double budget, double sewing)
{
    if (moves.empty() || !(bound < budget))
	return false;
    for (const auto &arc : arcs) {
	TangentJoint joint(s,arc.side,0,*arc.neighbor,arc.opposite,0);
	if (!joint.prepare(false))
	    return false;
	for (size_t i = 1; i < joint.cuts.size(); ++i) {
	    const double lo = joint.cuts[i-1], hi = joint.cuts[i], mid = (lo+hi)/2;
	    if (!matching_arc(RibbonSpan(joint.a,mid),RibbonSpan(joint.b,mid),lo,hi,sewing))
		return false;
	}
    }
    const auto box = s.BoundingBox();
    const double guard = projection_roundoff*std::max(box.m_min.MaximumCoordinate(),box.m_max.MaximumCoordinate());
    const double slack = budget-bound-guard;
    if (!(slack > 0))
	return false;

    double largest = 0;
    for (const auto &m : moves)
	largest = std::max(largest,m.shift.Length());
    if (!(largest > guard))
	return false;
    double scale = std::min(1.0,slack/largest);
    constexpr int attempts = 8;
    for (int pass = 0; pass < attempts; ++pass, scale *= 0.5) {
	ON_NurbsSurface trial(s);
	double cost = 0;
	for (const auto &m : moves) {
	    const ON_3dPoint p(s.CV(m.i,m.j));
	    const auto q = p+scale*m.shift;
	    if (!q.IsValid() || !trial.SetCV(m.i,m.j,q))
		return false;
	    cost = std::max(cost,p.DistanceTo(q));
	}
	if (!(cost > 0))
	    break;
	cost += guard;
	if (bound+cost > budget || !tangents_improve(s,trial,arcs,false))
	    continue;
	bool regular = true;
	for (int side = 0; side < 4 && regular; ++side) {
	    Ribbon r(s,{side},false,0);
	    r.column.assign(s.CVCount(r.d),-1);
	    for (const auto &m : moves)
		if ((r.d ? m.i : m.j) == r.inner)
		    r.column[r.d ? m.j : m.i] = 0;
	    regular = regular_update(r,trial);
	}
	if (!regular || !trial.IsValid())
	    continue;
	s = std::move(trial);
	bound += cost;
	return true;
    }
    return false;
}

namespace {

// For each side of a knot, the normal turns in proportion to the
// displacement normal to the tangent plane divided by the height of
// its first row. A moving knot trace also changes the rotation axis.
struct GridJoint {
    int mid;
    int along;
    int across;
};

struct GridFit {
    const ON_NurbsSurface &s;
    const std::vector<double> &bounds;
    const double budget;
    const int w, h, stride;
    const int p;
    std::vector<GridJoint> joints;
    std::vector<bool> locked;
    std::vector<double> radius;
    std::vector<int> column;
    double guard = 0;
    int columns = 0;

    GridFit(const ON_NurbsSurface &surface, const std::vector<double> &prior, double limit) :
	s(surface), bounds(prior), budget(limit), w(surface.SpanCount(0)), h(surface.SpanCount(1)),
	stride(surface.CVCount(0)), p(surface.Degree(0)) {}

    bool active(int i, int j) const
    {
	return i >= 0 && j >= 0 && i < w && j < h && bounds[j*w+i] >= 0;
    }

    // Protect both one-sided derivatives over the whole interval
    // if the Bernstein cone test cannot rule out a sharp subarc.
    bool smooth_interval(const ON_NurbsSurface &net, GridJoint joint, double peak) const
    {
	Curve edge,left,right;
	for (int i = 0; i < order; ++i) {
	    int k = joint.mid+i*joint.along;
	    edge[i] = point(net,k);
	    left[i] = point(net,k-joint.across);
	    right[i] = point(net,k+joint.across);
	}
	Normals x,y;
	return normal_controls(edge,left,guard,x) && normal_controls(edge,right,guard,y) &&
	    bounded_angle(x,y,peak);
    }

    bool prepare(double peak)
    {
	const int count = stride*s.CVCount(1);
	radius.assign(count,budget);
	locked.assign(count,false);
	column.assign(count,-1);
	for (int i = 0; i < count; ++i)
	    guard = std::max(guard,projection_roundoff*point(s,i).MaximumCoordinate());

	// Clamp every incident control to the smallest remaining cell
	// allowance. Pin the trace and first inward row along the entire
	// rim, including reentrant corners and internal trim lines.
	for (int j = 0; j < h; ++j) {
	    for (int i = 0; i < w; ++i) {
		const int start = p*(j*stride+i);
		const bool used = active(i,j);
		const double slack = used ? budget-bounds[j*w+i]-guard : 0;
		const bool west = active(i-1,j), south = active(i,j-1);
		const bool east = active(i+1,j), north = active(i,j+1);
		if (used && west)
		    joints.push_back({start,stride,1});
		if (used && south)
		    joints.push_back({start,1,stride});
		for (int u = 0; u <= p; ++u)
		    for (int v = 0; v <= p; ++v) {
			const bool fixed = (!west && u < 2) || (!south && v < 2) ||
			    (!east && u > p-2) || (!north && v > p-2);
			const int k = start+u+stride*v;
			if (used && fixed)
			    locked[k] = true;
			auto &r = radius[k];
			r = fixed ? 0 : std::min(r,slack);
		    }
	    }
	}
	if (peak > 0) {
	    auto protect = [&](GridJoint joint) {
		if (smooth_interval(s,joint,peak))
		    return false;
		for (int i = 0; i < order; ++i) {
		    int k = joint.mid+i*joint.along;
		    radius[k] = radius[k-joint.across] = radius[k+joint.across] = 0;
		}
		return true;
	    };
	    joints.erase(std::remove_if(joints.begin(),joints.end(),protect),joints.end());
	}
	for (int i = 0; i < count; ++i) {
	    if (radius[i] > guard) {
		column[i] = columns;
		columns += 3;
	    }
	}
	return columns && !joints.empty();
    }

    ON_3dPoint point(const ON_NurbsSurface &surface, int k) const
    {
	return ON_3dPoint(surface.CV(k%stride,k/stride));
    }

    // Every sample along a fully split interval uses the same three
    // rows. Form the differences once, always relative to this net.
    struct Stencil {
	const GridJoint &joint;
	ON_3dVector trace[order], left[order], right[order];

	Stencil(const GridFit &fit, const ON_NurbsSurface &surface, const GridJoint &j) : joint(j)
	{
	    const auto origin = fit.point(surface,j.mid);
	    for (int i = 0; i <= fit.p; ++i) {
		const int k = j.mid+i*j.along;
		const auto m = fit.point(surface,k);
		trace[i] = m-origin;
		left[i] = m-fit.point(surface,k-j.across);
		right[i] = fit.point(surface,k+j.across)-m;
	    }
	}
    };

    bool sample(const Stencil &span, double t,
	    double &angle, int row = -1, double weight = 0,
	    std::vector<Eigen::Triplet<double>> *entries = nullptr, double *length = nullptr) const
    {
	const double a = 1-t;
	double basis[] = {a*a,2*a*t,t*t,0};
	double deriv[] = {-2*a,2*(a-t),2*t,0};
	if (p == degree) {
	    for (int i = degree; i > 0; --i) {
		deriv[i] = degree*(basis[i-1]-basis[i]);
		basis[i] = a*basis[i]+t*basis[i-1];
	    }
	    deriv[0] = -degree*basis[0];
	    basis[0] *= a;
	}

	ON_3dVector tangent = ON_3dVector::ZeroVector;
	ON_3dVector left = tangent, right = tangent;
	auto add = [](ON_3dVector &sum, const ON_3dVector &v, double scale) {
	    sum.x += v.x*scale;
	    sum.y += v.y*scale;
	    sum.z += v.z*scale;
	};
	for (int i = 0; i <= p; ++i) {
	    add(tangent,span.trace[i],deriv[i]);
	    add(left,span.left[i],basis[i]);
	    add(right,span.right[i],basis[i]);
	}
	const double speed = tangent.Length();
	if (!(speed > guard) || !tangent.Unitize())
	    return false;
	auto x = ON_CrossProduct(tangent,left), y = ON_CrossProduct(tangent,right);
	const double hx = x.Length(), hy = y.Length();
	if (!(hx > guard && hy > guard) || !x.Unitize() || !y.Unitize() || x*y <= 0)
	    return false;
	angle = std::atan2(ON_CrossProduct(x,y)*tangent,x*y);
	if (length)
	    *length = speed;
	if (!entries)
	    return true;

	x /= hx;
	y /= hy;
	const auto skew = (x*(left*tangent)-y*(right*tangent))/speed;
	auto append = [&](int k, const ON_3dVector &gradient) {
	    if (column[k] < 0)
		return;
	    for (int d = 0; d < 3; ++d)
		entries->emplace_back(row,column[k]+d,weight*radius[k]*gradient[d]);
	};
	const auto &joint = span.joint;
	for (int i = 0; i <= p; ++i) {
	    const int k = joint.mid+i*joint.along;
	    append(k-joint.across,x*basis[i]);
	    append(k+joint.across,y*basis[i]);
	    append(k,skew*deriv[i]-(x+y)*basis[i]);
	}
	return true;
    }

    // A smaller jump can conceal a ripple just inside a span. Penalize
    // second differences of the displacement within each Bezier row.
    // Normalize by local spacing for a dimensionless slope change, and
    // average over parallel rows. Never bridge a protected crease.
    bool bending(std::vector<Eigen::Triplet<double>> &entries, int &row) const
    {
	for (int j = 0; j < h; ++j) {
	    for (int i = 0; i < w; ++i) {
		if (!active(i,j))
		    continue;
		const int base = p*(i+stride*j);
		for (int along : {1,stride}) {
		    const int across = along == 1 ? stride : 1;
		    for (int u = 1; u < p; ++u) {
			for (int v = 0; v <= p; ++v) {
			    const int k = base + u*along + v*across;
			    const int a = k-along, b = k+along;
			    if (column[a] < 0 && column[k] < 0 && column[b] < 0)
				continue;
			    const double span = point(s,a).DistanceTo(point(s,b));
			    if (!(span > guard))
				return false;
			    const double weight = 2/(span*std::sqrt(double(p+1)));
			    for (int q : {a,k,b}) {
				if (column[q] < 0)
				    continue;
				double scale = (q == k ? -2 : 1)*weight*radius[q];
				for (int d = 0; d < 3; ++d)
				    entries.emplace_back(row+d,column[q]+d,scale);
			    }
			    row += 3;
			}
		    }
		}
	    }
	}
	return true;
    }

    bool solve(Eigen::VectorXd &step, bool fair) const
    {
	const int rows = int(joints.size())*order;
	std::vector<Eigen::Triplet<double>> entries;
	Eigen::VectorXd rhs(rows);
	const Quadrature rule;
	int row = 0;
	for (const auto &joint : joints) {
	    const Stencil span(*this,s,joint);
	    for (int i = 0; i < order; ++i, ++row) {
		double angle;
		if (!sample(span,rule.node[i],angle,row,rule.weight[i],&entries))
		    return false;
		rhs[row] = -rule.weight[i]*angle;
	    }
	}
	// Penalize consuming an entire allowance as in the two-face fit.
	// Extra bending equations have zero target displacement.
	const double penalty = rhs.squaredNorm()/(columns/3);
	if (!(penalty > ON_SQRT_EPSILON*ON_SQRT_EPSILON))
	    return false;
	using Matrix = Eigen::SparseMatrix<double>;
	if (fair && !bending(entries,row))
	    return false;
	Matrix a(row,columns);
	a.setFromTriplets(entries.begin(),entries.end());
	Eigen::SimplicialLDLT<Matrix> solver;
	solver.setShift(penalty);
	if (fair) {
	    solver.compute(a.transpose()*a);
	    if (solver.info() != Eigen::Success)
		return false;
	    step = solver.solve(a.topRows(rows).transpose()*rhs);
	} else {
	    // The dual system is smaller for the conversion-only fit.
	    solver.compute(a*a.transpose());
	    if (solver.info() != Eigen::Success)
		return false;
	    step = a.transpose()*solver.solve(rhs);
	}
	return solver.info() == Eigen::Success && step.allFinite();
    }

    struct Score {
	double energy = 0;
	double peak = 0;
	double corners = 0;
    };

    // Check between the quadrature nodes as well. Pinned corners can
    // dominate the peak and conceal an increase inside the spans.
    bool measure(const ON_NurbsSurface &surface, Score &score, bool physical = false,
	    const Score *limit = nullptr) const
    {
	constexpr int intervals = 4*order;
	double length = 0;
	for (const auto &joint : joints) {
	    const Stencil span(*this,surface,joint);
	    double angle;
	    for (int end : {0,1}) {
		if (!sample(span,end,angle))
		    return false;
		score.corners = std::max(score.corners,std::abs(angle));
	    }
	    for (int i = 0; i < intervals; ++i) {
		double weight = 1;
		if (!sample(span,(i+0.5)/intervals,angle,-1,0,nullptr,physical ? &weight : nullptr))
		    return false;
		score.peak = std::max(score.peak,std::abs(angle));
		score.energy += weight*angle*angle;
		length += weight;
	    }
	    // Peaks and unnormalized sums of squares can only increase.
	    if (limit && (score.peak > limit->peak || score.corners > limit->corners ||
			(!physical && score.energy > limit->energy)))
		return false;
	}
	// A short knot interval must not count as much as a long
	// seam when comparing nonuniform lofts. Normalize so that
	// shortening the seams alone cannot improve the score.
	if (physical && length > 0)
	    score.energy /= length;
	return true;
    }

    // With one fewer copy of a unit break, inserting it again
    // replaces the middle control M by (L+R)/2. A whole quadratic
    // break can also disappear if the two spans are halves of the
    // same Bezier polynomial. Both cases require L-2M+R = 0.
    struct Change {
	int index;
	ON_3dPoint value;
    };

    bool project_line(const ON_NurbsSurface &net, int d, int line, bool whole,
	    std::vector<Change> &changes) const
    {
	const int across = d ? stride : 1;
	const int along = d ? 1 : stride;
	for (int j = 0; j < net.CVCount(1-d); ++j) {
	    const int k = p*line*across+j*along;
	    const int l = k-across, r = k+across;
	    const auto left = point(net,l), right = point(net,r), mid = point(net,k);
	    const auto gap = (left-mid)+(right-mid);
	    const bool mismatch = gap.Length() > guard;
	    if (mismatch && locked[l] && locked[k] && locked[r])
		return false;
	    if (whole) {
		// Invert midpoint subdivision of [A,T,B]. Each of L,M,R
		// predicts T with the same weight. Work relative to L
		// and honor fixed predictions first. Reinsertion checks
		// agreement if several predictions are fixed.
		const auto a = left-point(net,l-across);
		const auto b = (right-left)+(right-point(net,r+across));
		const auto m = (a+b)*0.5-gap;
		auto shift = (a+b+m)/3.0;
		if (locked[l])
		    shift = a;
		else if (locked[r])
		    shift = b;
		else if (locked[k])
		    shift = m;
		changes.push_back({l,left+shift});
	    } else if (mismatch) {
		// Least displacement subject to the derivative constraint.
		// Only L and R survive in the smaller control net.
		const int weight = (locked[l] ? 0 : 1) + (locked[k] ? 0 : 4) + (locked[r] ? 0 : 1);
		if (!locked[l])
		    changes.push_back({l,left-gap/weight});
		if (!locked[r])
		    changes.push_back({r,right-gap/weight});
	    }
	}
	return true;
    }

    using Cuts = std::array<std::vector<int>,2>;

    // Keep the full grid indexing during the search. The trace
    // control and first knot copy both start at index p*line.
    bool pack(const ON_NurbsSurface &net, const Cuts &cuts, ON_NurbsSurface &small) const
    {
	std::vector<int> keep[2];
	for (int d : {0,1})
	    for (int k = 0; k < net.KnotCount(d); ++k)
		if (k%p >= cuts[d][k/p])
		    keep[d].push_back(k);
	const int extra = p-1; // knot count minus control count
	if (!small.Create(3,false,p+1,p+1,int(keep[0].size())-extra,int(keep[1].size())-extra))
	    return false;
	for (int d : {0,1})
	    for (int k = 0; k < small.KnotCount(d); ++k)
		if (!small.SetKnot(d,k,net.Knot(d,keep[d][k])))
		    return false;
	for (int i = 0; i < small.CVCount(0); ++i)
	    for (int j = 0; j < small.CVCount(1); ++j)
		if (!small.SetCV(i,j,ON_3dPoint(net.CV(keep[0][i],keep[1][j]))))
		    return false;
	return small.IsValid();
    }

    bool restore(const ON_NurbsSurface &small, const Cuts &cuts, ON_NurbsSurface &full) const
    {
	full = small;
	for (int d : {0,1}) {
	    for (int line = 1; line < int(cuts[d].size())-1; ++line)
		if (cuts[d][line] && !full.InsertKnot(d,line,p))
		    return false;
	    if (full.CVCount(d) != s.CVCount(d))
		return false;
	}
	// Intersecting cuts can affect previously projected controls.
	// Always compare the restored rim to the original grid.
	for (int k = 0; k < int(locked.size()); ++k)
	    if (locked[k] && !(point(full,k).DistanceTo(point(s,k)) <= guard))
		return false;
	return true;
    }

    // Each accepted net retains the source indexing, with unused
    // rows skipped by pack(). Proposals are local, but certification
    // covers the combined effect of all accepted removals.
    void simplify(const ON_NurbsSurface &grid, const Score &original, ON_NurbsSurface &net,
	    ON_NurbsSurface &result) const
    {
	Score best = original;
	ON_NurbsSurface restored;
	const ON_NurbsSurface *certified = &net;
	Cuts cuts = {std::vector<int>(w+1),std::vector<int>(h+1)};
	std::vector<Change> changes;
	for (int d : {0,1}) {
	    for (int line = 1; line < int(cuts[d].size())-1; ++line) {
		// Inverse midpoint subdivision requires two intact spans.
		const int previous = cuts[d][line-1];
		if (previous == p)
		    continue;
		const bool pair = p == 2 && !previous;
		for (int count = pair ? p : 1; count > 0; --count) {
		    changes.clear();
		    if (!project_line(net,d,line,count == p,changes))
			break;
		    ON_NurbsSurface adjusted(net), small, full;
		    for (const auto &c : changes)
			if (!adjusted.SetCV(c.index%stride,c.index/stride,c.value))
			    return;
		    cuts[d][line] = count;
		    Score score;
		    const Score limit{best.energy, std::min(best.peak,original.peak)+ON_SQRT_EPSILON,
			std::min(best.corners,original.corners)+ON_SQRT_EPSILON};
		    if (!pack(adjusted,cuts,small) || !restore(small,cuts,full) ||
			    !certify(grid,full,certified) || !measure(full,score,false,&limit)) {
			cuts[d][line] = 0;
			continue;
		    }
		    best = score;
		    restored = std::move(full);
		    certified = &restored;
		    net = std::move(adjusted);
		    result = std::move(small);
		    break;
		}
	    }
	}
    }

    // A freeform face need not have a single projection direction.
    // Test each changed Bezier panel in its own input tangent frame.
    bool certify_update(const ON_NurbsSurface &trial, double peak, double &cost) const
    {
	cost = 0;
	for (const auto &joint : joints)
	    if (!smooth_interval(trial,joint,peak))
		return false;
	for (int j = 0; j < h; ++j) {
	    for (int i = 0; i < w; ++i) {
		Net before{}, after{};
		double distance = 0;
		for (int u = 0; u < order; ++u) {
		    for (int v = 0; v < order; ++v) {
			const int k = (degree*j+v)*stride+degree*i+u;
			before[u][v] = point(s,k);
			after[u][v] = point(trial,k);
			distance = std::max(distance,before[u][v].DistanceTo(after[u][v]));
		    }
		}
		if (ZERO(distance))
		    continue;
		ON_3dVector axis;
		ON_3dPoint uv = ON_3dPoint::Origin;
		for (int d : {0,1}) {
		    const int k = degree*(d ? j : i);
		    uv[d] = (s.Knot(d,k)+s.Knot(d,k+degree))*0.5;
		}
		if (!active(i,j) || !surface_normal(s,uv,north_east,axis) ||
			!positive_jacobian(before,axis) || !positive_jacobian(after,axis))
		    return false;
		cost = std::max(cost,distance+guard);
	    }
	}
	return cost > 0 && cost <= budget;
    }

    bool certify(const ON_NurbsSurface &source, const ON_NurbsSurface &trial,
	    const ON_NurbsSurface *certified = nullptr) const
    {
	auto cv = [&](int i, int j) { return ON_3dPoint(source.CV(i,j)); };
	ON_3dVector axis = ON_3dVector::ZeroVector;
	for (int i = 0; i < w; ++i)
	    for (int j = 0; j < h; ++j)
		axis += ON_CrossProduct(cv(i+1,j+1)-cv(i,j),cv(i,j+1)-cv(i+1,j));
	if (!axis.Unitize())
	    return false;
	for (int j = 0; j < h; ++j) {
	    for (int i = 0; i < w; ++i) {
		// Only a restored, fully split net from this same solve
		// has the same source, axis and allowances. Include shared
		// rows and require bitwise equality of every 3D control.
		bool unchanged = certified != nullptr;
		Net net{}, original{};
		for (int u = 0; u <= p; ++u) {
		    for (int v = 0; v <= p; ++v) {
			const int x = p*i+u, y = p*j+v;
			if (!trial.GetCV(x,y,net[u][v]))
			    return false;
			if (unchanged && std::memcmp(trial.CV(x,y),certified->CV(x,y),3*sizeof(double)))
			    unchanged = false;
		    }
		}
		if (unchanged)
		    continue;
		for (int u : {0,1})
		    for (int v : {0,1})
			if (!source.GetCV(i+u,j+v,original[u][v]))
			    return false;
		net = elevated_panel(net,p,p);
		if (!positive_jacobian(net,axis))
		    return false;
		if (!active(i,j))
		    continue;
		original = elevated_panel(original,1,1);
		double cost = 0;
		for (int u = 0; u < order; ++u)
		    for (int v = 0; v < order; ++v)
			cost = std::max(cost,net[u][v].DistanceTo(original[u][v]));
		if (!(bounds[i+j*w]+cost+guard <= budget))
		    return false;
	    }
	}
	return true;
    }
};

bool
smooth_grid_step(const ON_NurbsSurface &grid, const ON_NurbsSurface &seed,
	const std::vector<double> &bounds, double tolerance, bool remove_knots,
	double peak, double &cost, ON_NurbsSurface &result)
{
    GridFit fit(seed,bounds,tolerance);
    GridFit::Score initial;
    Eigen::VectorXd step;
    if (!fit.prepare(peak) || !fit.measure(seed,initial) || !fit.solve(step,peak > 0))
	return false;
    const GridFit::Score limit{initial.energy*energy_ratio,initial.peak+ON_SQRT_EPSILON,
	initial.corners+ON_SQRT_EPSILON};
    constexpr int attempts = 8;
    double scale = 1;
    for (int attempt = 0; attempt < attempts; ++attempt, scale *= 0.5) {
	ON_NurbsSurface trial(seed);
	for (size_t k = 0; k < fit.column.size(); ++k) {
	    const int c = fit.column[k];
	    if (c < 0)
		continue;
	    ON_3dVector delta(step[c],step[c+1],step[c+2]);
	    delta *= (fit.radius[k]*scale/std::max(1.0,delta.Length()));
	    if (!trial.SetCV(int(k)%fit.stride,int(k)/fit.stride,fit.point(seed,int(k))+delta))
		return false;
	}
	trial.DestroyRuntimeCache();
	GridFit::Score score;
	if (!trial.IsValid() || !fit.measure(trial,score,false,&limit) ||
		!(score.energy < limit.energy) ||
		!(peak > 0 ? fit.certify_update(trial,peak,cost) : fit.certify(grid,trial)))
	    continue;
	ON_NurbsSurface reduced;
	if (remove_knots && !(peak > 0))
	    fit.simplify(grid,score,trial,reduced);
	result = reduced.CVCount(0) ? std::move(reduced) : std::move(trial);
	return true;
    }
    return false;
}

} // namespace

bool
simple_uv_loop(const std::vector<ON_2dPoint> &uv, size_t count)
{
    if (count < 3 || count > uv.size())
	return false;
    std::vector<Curve> rim(count);
    for (size_t i = 0; i < count; ++i) {
	const ON_3dPoint a(uv[i]), b(uv[(i+1)%count]);
	for (int k = 0; k <= degree; ++k)
	    rim[i][k] = blend(a,b,double(k)/degree);
    }
    return simple_rim(rim,projection_roundoff);
}

// Inverting degree elevation gives two estimates of the middle
// quadratic control. For a strip of multiple spans keep the outer
// derivatives and all lattice vertices, sharing the discrepancy
// equally on the remaining spans.
static bool
pin_strip(const ON_NurbsSurface &s, int d, ON_NurbsSurface &q)
{
    const int last = s.SpanCount(d)-1;
    for (int j = 0; j < s.CVCount(1-d); ++j) {
	auto get = [&](int i) { return ON_3dPoint(s.CV(d ? j : i,d ? i : j)); };
	auto set = [&](int i, const ON_3dPoint &p) { return q.SetCV(d ? j : i,d ? i : j,p); };
	if (q.Degree(d) == 1) {
	    for (int k = 0; k <= last+1; ++k)
		if (!set(k,get(degree*k)))
		    return false;
	    continue;
	}
	for (int k = 0; k <= last; ++k) {
	    const int i = degree*k;
	    const auto a = get(i), b = get(i+degree);
	    const double inverse = double(degree)/(degree-1);
	    const auto left = a+inverse*(get(i+1)-a);
	    const auto right = b+inverse*(get(i+degree-1)-b);
	    const auto mid = !k ? left : (k == last ? right : blend(left,right,0.5));
	    if (!set(2*k,a) || !set(2*k+1,mid))
		return false;
	}
    }
    q.DestroyRuntimeCache();
    return q.IsValid();
}

// A tangent solve can leave a large bicubic grid with a linear
// or quadratic trace on both ends of one axis. Keep every break,
// lower the degree, then elevate again for a direct comparison.
bool
reduce_tangent_grid(const ON_NurbsSurface &s, const TangentArcs &arcs,
	double prior, double budget, double sewing, ON_NurbsSurface &out)
{
    if (!(prior >= 0 && budget > prior && sewing > 0))
	return false;
    std::vector<double> bounds(size_t(s.SpanCount(0))*s.SpanCount(1),prior);
    BicubicRegion data;
    if (!data.load(s,bounds,budget))
	return false;
    // A global translation can make the hull roundoff guard larger
    // than the sewing tolerance. Check the actual boundary controls
    // separately and keep the more conservative guard in the budget.
    const double rim_limit = std::min(sewing,data.guard);
    GridFit grid(s,bounds,budget);
    grid.prepare(0);
    GridFit::Score before;
    const bool measured = grid.measure(s,before);
    auto sorted = arcs;
    std::sort(sorted.begin(),sorted.end(),[](const TangentArc &a, const TangentArc &b) {
	return a.side.begin < b.side.begin;
    });

    auto acceptable = [&](ON_NurbsSurface full) {
	double upper;
	if (!data.certify(full,bounds,budget,upper) || !data.restore(full))
	    return false;
	bool changed = false;
	for (int side = 0; side < 4; ++side) {
	    const Ribbon r(s,{side},false,0);
	    for (int i = 0; i < s.CVCount(r.d); ++i) {
		auto drift = [&](int row) {
		    const int u = r.d ? row : i, v = r.d ? i : row;
		    return ON_3dPoint(s.CV(u,v)).DistanceTo(ON_3dPoint(full.CV(u,v)));
		};
		if (!(drift(r.boundary) <= rim_limit))
		    return false;
		if (!i || i+1 == s.CVCount(r.d) || drift(r.inner) <= rim_limit)
		    continue;
		// Unpaired or sharp intervals lock their entire support.
		if (!covered(r,i,sorted))
		    return false;
		changed = true;
	    }
	}
	if (changed && !tangents_improve(s,full,arcs,false))
	    return false;
	GridFit::Score after;
	return measured && grid.measure(full,after) &&
	    after.peak <= before.peak+ON_SQRT_EPSILON &&
	    after.corners <= before.corners+ON_SQRT_EPSILON &&
	    after.energy <= before.energy+ON_SQRT_EPSILON;
    };

    ON_NurbsSurface best(s);
    const std::vector<double> weights(bounds.size(),1.0);
    for (int d : {0,1}) {
	const auto &t = data.breaks[d];
	const TensorAxis axis(s,d,data,weights);
	for (int p = axis.minimum_degree; p < degree; ++p) {
	    ON_NurbsSurface trial;
	    if (!fit_direction(best,d,t,std::vector<int>(t.size(),p),trial))
		continue;
	    if (acceptable(trial) || (p == 2 && t.size() > 2 &&
			pin_strip(best,d,trial) && acceptable(trial))) {
		best = std::move(trial);
		break;
	    }
	}
    }
    if (best.Degree(0) == degree && best.Degree(1) == degree)
	return false;
    out = std::move(best);
    return true;
}


// A least-squares fit along u can disturb the derivatives at the
// rails even if the end profiles admit the new knots. Set the first
// inward controls from the clamped derivative and the new span widths.
static bool
pin_rails(const ON_NurbsSurface &s, ON_NurbsSurface &trial)
{
    auto width = [](const ON_NurbsSurface &net, int step) {
	const int i = step > 0 ? net.Degree(0)-1 : net.CVCount(0)-1;
	return std::abs(net.Knot(0,i+step)-net.Knot(0,i))/net.Degree(0);
    };
    for (int side : {0,1}) {
	const int step = side ? -1 : 1;
	const int from = side*(s.CVCount(0)-1), to = side*(trial.CVCount(0)-1);
	const double scale = width(trial,step)/width(s,step);
	for (int j = 0; j < s.CVCount(1); ++j) {
	    auto a = ON_3dPoint(s.CV(from,j)), b = ON_3dPoint(s.CV(from+step,j));
	    if (!trial.SetCV(to+step,j,blend(a,b,scale)))
		return false;
	}
    }
    return true;
}

bool
compact_loft_grid(const ON_NurbsSurface &grid, const ON_NurbsSurface &smooth,
	const std::vector<double> &bounds, double budget, double sewing,
	ON_3dVector axis, bool lower_degree, ON_NurbsSurface &out)
{
    if (!grid.IsValid() || !smooth.IsValid() || grid.IsRational() || smooth.IsRational() ||
	    grid.Dimension() != 3 || smooth.Dimension() != 3 || !axis.Unitize() ||
	    !(budget > 0 && sewing > 0))
	return false;
    ON_NurbsSurface source(grid), before(smooth);
    for (int d : {0,1}) {
	const int p = smooth.Degree(d);
	if (grid.Degree(d) != 1 || p < 2 || p > degree ||
		smooth.KnotCount(d) != p*grid.KnotCount(d) || !source.IncreaseDegree(d,degree))
	    return false;
	for (int i = 0; i < smooth.KnotCount(d); ++i)
	    if (std::abs(smooth.Knot(d,i)-grid.Knot(d,i/p)) > 0)
		return false;
    }
    BicubicRegion data;
    if (!data.load(source,bounds,budget) || !data.restore(before))
	return false;
    std::fill(data.axes.begin(),data.axes.end(),axis);
    GridFit score(before,bounds,budget);
    score.prepare(0);
    GridFit::Score original;
    if (!score.measure(before,original,true))
	return false;

    // Always test the accumulated changes on the original partition.
    // Missing knots still count in the comparison, and each cell pays
    // only once for its total motion from the certified bilinear grid.
    ON_NurbsSurface best(smooth);
    auto accept = [&](const ON_NurbsSurface &trial) {
	if (trial.CVCount() >= best.CVCount())
	    return false;
	ON_NurbsSurface full(trial);
	double upper;
	if (!data.restore(full) || !data.certify(full,bounds,budget,upper))
	    return false;
	for (int i = 0; i < full.CVCount(0); ++i) {
	    for (int j = 0; j < full.CVCount(1); ++j) {
		if (i > 1 && i < full.CVCount(0)-2 && j && j < full.CVCount(1)-1)
		    continue;
		const auto a = ON_3dPoint(before.CV(i,j)), b = ON_3dPoint(full.CV(i,j));
		if (a.DistanceTo(b) > std::min(sewing,data.guard))
		    return false;
	    }
	}
	GridFit::Score after;
	if (!score.measure(full,after,true) ||
		after.energy > original.energy*(1+ON_SQRT_EPSILON)+ON_EPSILON ||
		after.peak > original.peak+ON_SQRT_EPSILON ||
		after.corners > original.corners+ON_SQRT_EPSILON)
	    return false;
	best = trial;
	return true;
    };

    for (int d : {0,1}) {
	const auto &t = data.breaks[d];
	ON_NurbsSurface input(best),trial;
	if (input.Degree(d) < degree && !input.IncreaseDegree(d,degree))
	    continue;
	auto admissible = [&]() {
	    return (d || pin_rails(input,trial)) && accept(trial);
	};
	if (lower_degree) {
	    for (int p = 1; p < best.Degree(d); ++p) {
		if (!fit_direction(input,d,t,std::vector<int>(t.size(),p),trial))
		    continue;
		// Interpolating the old stations can retain a local
		// bend better than a global least squares fit.
		if (admissible() || (pin_strip(input,d,trial) && admissible()))
		    break;
	    }
	}
	const int p = best.Degree(d);
	std::vector<int> copies(t.size(),p);
	for (size_t k = 1; k+1 < t.size(); ++k) {
	    if (!RailJoin(before,d,k).matches(t[k]-t[k-1],t[k+1]-t[k],sewing))
		continue;
	    // Retain successful cuts in the basis. Try complete removal
	    // first, then progressively lower the continuity requirement.
	    for (int m = 0; m < p; ++m) {
		copies[k] = m;
		if (fit_direction(input,d,t,copies,trial) && admissible())
		    break;
		copies[k] = p;
	    }
	}
    }
    if (best.CVCount() == smooth.CVCount())
	return false;
    out = std::move(best);
    return true;
}


bool
compact_anchored_grid(const ON_NurbsSurface &grid, double guard,
	const std::vector<bool> &protected_u, ON_NurbsSurface &result, ON_NurbsSurface &full)
{
    // TensorAxis measures the derivative jumps on all rows. Unlike
    // a free tensor fit, no row has any approximation budget left.
    BicubicPartition data;
    data.guard = guard;
    for (int d : {0,1})
	for (int i = 0; i <= grid.SpanCount(d); ++i)
	    data.breaks[d].push_back(grid.Knot(d,degree*i));
    const std::vector<double> weights(grid.SpanCount(0)*grid.SpanCount(1),1.0);
    ON_NurbsSurface current(grid);
    for (int d : {0,1}) {
	const auto &breaks = data.breaks[d];
	if (breaks.size() <= 2)
	    continue;
	const TensorAxis axis(grid,d,data,weights);
	std::vector<int> copies(breaks.size(),degree);
	bool changed = false;
	for (size_t k = 1; k+1 < breaks.size(); ++k) {
	    if (!d && !protected_u.empty() && protected_u[k])
		continue;
	    for (double jump : axis.jump[k]) {
		if (jump > guard)
		    break;
		--copies[k];
		changed = true;
	    }
	}
	if (!changed)
	    continue;
	ON_NurbsSurface trial;
	if (!fit_direction(current,d,breaks,copies,trial))
	    return false;
	current = std::move(trial);
    }
    if (current.CVCount(0) == grid.CVCount(0) && current.CVCount(1) == grid.CVCount(1))
	return false;
    full = current;
    if (!data.restore(full))
	return false;
    for (int i = 0; i < grid.CVCount(0); ++i)
	for (int j = 0; j < grid.CVCount(1); ++j)
	    if (!(ON_3dPoint(full.CV(i,j)).DistanceTo(ON_3dPoint(grid.CV(i,j))) <= guard))
		return false;
    result = std::move(current);
    return true;
}


bool
bounded_join(const Curve &edge, const std::array<ON_3dVector,order> &left,
	const std::array<ON_3dVector,order> &right, double peak)
{
    Normals x,y;
    return normal_controls(edge,left,0,x) && normal_controls(edge,right,0,y) &&
	bounded_angle(x,y,peak);
}

bool
smooth_knot_grid(ON_NurbsSurface &s, const std::vector<double> &mask,
	double limit, double crease, double &cost)
{
    ON_NurbsSurface result;
    if (!smooth_grid_step(s,s,mask,limit,false,crease,cost,result))
	return false;
    s = std::move(result);
    return true;
}

bool
smooth_trimmed_grid(const ON_NurbsSurface &grid, const std::vector<double> &bounds,
	double tolerance, size_t max_controls, ON_NurbsSurface &result, bool remove_knots)
{
    if (!grid.IsValid() || grid.Dimension() != 3 || grid.IsRational() ||
	    !(tolerance > 0) || !ON_IsValid(tolerance))
	return false;
    for (int d : {0,1}) {
	if (grid.Degree(d) != 1)
	    return false;
	for (int k = 0; k < grid.KnotCount(d); ++k)
	    if (!EQUAL(grid.Knot(d,k),double(k)))
		return false;
    }
    const size_t w = grid.CVCount(0)-1, h = grid.CVCount(1)-1;
    // Bound the triplet count for Eigen's signed storage indices.
    // Each cell contributes at most two joints. Each quadrature
    // node touches three rows of controls with three coordinates.
    constexpr int entries_per_cell = 2*order*3*order*3;
    if (bounds.size() != w*h || bounds.size() > size_t(std::numeric_limits<int>::max()/entries_per_cell))
	return false;
    for (double prior : bounds)
	if (!ON_IsValid(prior) || prior > tolerance)
	    return false;

    for (int p : {2,degree}) {
	if ((p*w+1)*(p*h+1) > max_controls)
	    break;
	ON_NurbsSurface seed(grid);
	if (!seed.IncreaseDegree(0,p) || !seed.IncreaseDegree(1,p) ||
		size_t(seed.CVCount(0)) != p*w+1 || size_t(seed.CVCount(1)) != p*h+1)
	    continue;
	double cost = 0;
	if (smooth_grid_step(grid,seed,bounds,tolerance,remove_knots,0,cost,result))
	    return true;
    }
    return false;
}

namespace {

// All interior knots in this search are simple. Only degree one
// can introduce a tangent break. Measure both limits on every
// transverse span, since a single midpoint can miss a twisting seam.
double
knot_jump(const ON_NurbsSurface &s, int d, const Quadrature &rule)
{
    const int across = 1-d;
    ON_3dPoint uv = ON_3dPoint::Origin;
    uv[d] = s.Knot(d,s.Degree(d));
    double worst = 0;
    for (int k = 0; k < s.SpanCount(across); ++k) {
	const int i = k+s.Degree(across);
	const double a = s.Knot(across,i-1), b = s.Knot(across,i);
	for (double t : rule.node) {
	    uv[across] = (1-t)*a+t*b;
	    ON_3dVector lo,hi;
	    if (!surface_normal(s,uv,d ? south_east : north_west,lo) ||
		    !surface_normal(s,uv,north_east,hi))
		return max_normal_distance;
	    worst = std::max(worst,(lo-hi).Length());
	}
    }
    return worst;
}

// Compare each retained side with its original tangent plane in XYZ.
// The opposite face need not be available. Sample inside the arc to
// avoid choosing between the incident normals at a feature vertex.
double
rim_drift(const FreeformDisk &data, size_t k, const ON_NurbsSurface &s, const Quadrature &rule)
{
    const auto side = data.disk.rim[k];
    const auto &cell = data.disk.cells[side.cell].controls;
    const auto edge = cell_edge(cell,side.side);
    Curve inner;
    for (int j = 0; j < order; ++j)
	inner[j] = oriented(cell,side.side,j,1);
    double worst = 0;
    for (double t : rule.node) {
	Curve left,right;
	split(edge,t,left,right);
	const auto p = right[0];
	const auto tangent = right[1]-p;
	split(inner,t,left,right);
	auto source = ON_CrossProduct(tangent,right[0]-p);
	split(data.rim[k],t,left,right);
	// When a trim runs on a knot, the disk lies to its left.
	const auto dir = right[1]-right[0];
	const auto quadrant = dir.x >= 0 ?
	    (dir.y > 0 ? north_west : north_east) : (dir.y > 0 ? south_west : south_east);
	ON_3dVector fitted;
	if (!source.Unitize() || !surface_normal(s,right[0],quadrant,fitted))
	    return max_normal_distance;
	worst = std::max(worst,(source-fitted).Length());
    }
    return worst;
}

struct FitQuality {
    int continuity = 0;
    int spans = 0;
    int controls = 0;
    double jump = 0;
    double peak = 0;

    bool better(const FitQuality &other) const
    {
	if (continuity != other.continuity)
	    return continuity > other.continuity;
	if (std::abs(jump-other.jump) > ON_SQRT_EPSILON)
	    return jump < other.jump;
	if (std::abs(peak-other.peak) > ON_SQRT_EPSILON)
	    return peak < other.peak;
	if (spans != other.spans)
	    return spans < other.spans;
	return controls < other.controls;
    }
};

struct FitSelection {
    TrimmedRegion result;
    FitQuality best;
    double peak_limit = 0;
    std::vector<double> rim_limits;

    // Fix the reference to the first feasible fit, even if a later
    // candidate wins. Never accumulate angular slack across replacements.
    void consider(const FreeformDisk &data, TrimmedRegion &fit, int continuity)
    {
	const auto &s = fit.surface;
	const Quadrature rule;
	FitQuality q;
	q.continuity = continuity;
	q.spans = s.SpanCount(0)*s.SpanCount(1);
	q.controls = s.CVCount(0)*s.CVCount(1);
	for (int d : {0,1})
	    if (s.SpanCount(d) > 1 && s.Degree(d) == 1)
		q.jump = std::max(q.jump,knot_jump(s,d,rule));
	const bool first = !best.spans;
	q.peak = q.jump;
	for (size_t k = 0; k < data.rim.size(); ++k) {
	    const auto side = data.disk.rim[k];
	    const double drift = rim_drift(data,k,s,rule);
	    q.peak = std::max(q.peak,drift);
	    if (first)
		rim_limits.push_back(drift);
	    else if (!data.disk.cells[side.cell].removable[side.side] &&
		    drift > rim_limits[k]+ON_SQRT_EPSILON)
		return;
	}
	if (first)
	    peak_limit = q.peak;
	else if (q.peak > peak_limit+ON_SQRT_EPSILON || !q.better(best))
	    return;
	best = q;
	result = std::move(fit);
    }
};

// Try each direction independently. A single extra simple knot per
// direction keeps the search bounded even on disks with many cells.
void
freeform_fit(const ChartDisk &disk, const std::vector<Net> &maps, int max_spans,
	int max_controls, double tolerance, double seam, FitSelection &selection)
{
    FreeformDisk data(disk,maps);
    if (!data.valid())
	return;
    auto attempt = [&](double u, double v) {
	const double cut[] = {u,v};
	const int ku = u > 0, kv = v > 0;
	if ((1+ku)*(1+kv) > max_spans)
	    return;
	for (int sum = 2; sum <= 2*degree; ++sum) {
	    for (int p = 1; p <= degree; ++p) {
		const int q = sum-p;
		if (q < 1 || q > degree || (p+1+ku)*(q+1+kv) > max_controls)
		    continue;
		// A simple knot leaves degree-1 continuous derivatives.
		// Unsplit directions place no restriction through C2.
		const int continuity = std::min(ku ? p : degree,kv ? q : degree)-1;
		if (continuity < selection.best.continuity)
		    continue;
		TrimmedRegion fit;
		auto &s = fit.surface;
		if (!s.Create(3,false,p+1,q+1,p+1+ku,q+1+kv))
		    return;
		for (int d : {0,1}) {
		    const int n = s.Degree(d);
		    for (int k = 0; k < s.KnotCount(d); ++k) {
			const double value = k < n ? 0 : (k >= s.KnotCount(d)-n ? 1 : cut[d]);
			if (!s.SetKnot(d,k,value))
			    return;
		    }
		}
		if (data.solve(s,tolerance,seam) && data.certify(fit,tolerance,seam))
		    selection.consider(data,fit,continuity);
	    }
	}
    };
    attempt(0,0);
    // The smallest split support is two bilinear spans.
    constexpr int min_split_controls = 3*2;
    if (max_spans < 2 || max_controls < min_split_controls)
	return;
    const double u = data.cut(0), v = data.cut(1);
    auto try_cuts = [&](double a, double b) {
	if (a > 0)
	    attempt(a,0);
	if (b > 0)
	    attempt(0,b);
	if (a > 0 && b > 0)
	    attempt(a,b);
    };
    try_cuts(u,v);
    auto additional = [&](const std::array<double,2> &cuts) {
	try_cuts(cuts[0],cuts[1]);
	if (cuts[0] > 0 && v > 0)
	    attempt(cuts[0],v);
	if (u > 0 && cuts[1] > 0)
	    attempt(u,cuts[1]);
    };
    const auto linear = data.adaptive_cuts(tolerance,seam,u,v,false);
    additional(linear);
    constexpr int quadratic_split_controls = 4*2;
    if (max_controls < quadratic_split_controls)
	return;
    auto curved = data.adaptive_cuts(tolerance,seam,u,v,true);
    for (int d : {0,1})
	if (std::abs(curved[d]-linear[d]) <= projection_roundoff)
	    curved[d] = 0;
    additional(curved);
}

// Develop a regular quad network into the integer lattice without
// inventing cells in concavities. Inconsistent holonomy, overlapping
// cells and contacts on the rim must fail the map checks.
bool
lattice_map(const ChartDisk &disk, std::vector<Net> &maps)
{
    using Grid = std::array<int,2>;
    std::map<int,Grid> vertices;
    std::vector<size_t> queue{0};
    std::vector<bool> seen(maps.size(),false);
    const auto &v = disk.cells.front().vertices;
    vertices[v[0]] = {0,0};
    vertices[v[1]] = {1,0};
    seen[0] = true;
    Grid lo{0,0}, hi{1,0};
    for (size_t step = 0; step < queue.size(); ++step) {
	const size_t i = queue[step];
	const auto &corners = disk.cells[i].vertices;
	int side = 0;
	while (side < 4 && (!vertices.count(corners[side]) || !vertices.count(corners[(side+1)%4])))
	    ++side;
	if (side == 4)
	    return false;
	auto p = vertices.at(corners[side]);
	const auto q = vertices.at(corners[(side+1)%4]);
	int dx = q[0]-p[0], dy = q[1]-p[1];
	if (std::abs(dx)+std::abs(dy) != 1)
	    return false;
	for (int j = 0; j < 4; ++j) {
	    const int k = (side+j)%4;
	    const auto e = disk.edge({i,k});
	    if (vertices.emplace(e.first,p).first->second != p)
		return false;
	    for (int d : {0,1}) {
		lo[d] = std::min(lo[d],p[d]);
		hi[d] = std::max(hi[d],p[d]);
	    }
	    auto it = disk.sides.find({e.second,e.first});
	    if (it != disk.sides.end() && !seen[it->second.cell]) {
		seen[it->second.cell] = true;
		queue.push_back(it->second.cell);
	    }
	    p[0] += dx;
	    p[1] += dy;
	    std::swap(dx,dy);
	    dx = -dx;
	}
    }
    for (size_t k = 0; k < maps.size(); ++k) {
	const auto &ids = disk.cells[k].vertices;
	const auto a = vertices.at(ids[0]), b = vertices.at(ids[1]), c = vertices.at(ids[3]);
	for (int i = 0; i < order; ++i)
	    for (int j = 0; j < order; ++j) {
		auto &p = maps[k][i][j];
		p.z = 0;
		for (int d : {0,1}) {
		    const int offset = i*(b[d]-a[d])+j*(c[d]-a[d]);
		    p[d] = double(degree*(a[d]-lo[d])+offset)/(degree*(hi[d]-lo[d]));
		}
	    }
    }
    return true;
}

// Project all cubic controls so a curved shared 3D edge can induce
// a genuinely curved trim. Normalize over the entire control hull.
bool
project_map(const ChartDisk &disk, ON_3dVector axis, std::vector<Net> &maps)
{
    ON_3dVector x;
    if (!axis.Unitize() || !x.PerpendicularTo(axis) || !x.Unitize())
	return false;
    const auto y = ON_CrossProduct(axis,x);
    const auto origin = disk.cells.front().controls[0][0];
    for (size_t k = 0; k < maps.size(); ++k)
	maps[k] = disk.cells[k].controls;
    Range xr,yr;
    return project_nets(maps,{x,y,ON_3dVector::ZeroVector,origin,disk.guard},xr,yr);
}

} // namespace

bool
fit_freeform_union(const std::vector<ChartCell> &cells, const std::vector<ChartUV> &uv,
	int max_spans, int max_controls, double tolerance, double edge_tolerance,
	TrimmedRegion &result, std::vector<ChartSide> &boundary)
{
    ChartDisk disk(cells);
    if (!valid_disk(disk,max_spans,max_controls,tolerance,edge_tolerance) ||
	    (!uv.empty() && uv.size() != cells.size()))
	return false;
    std::vector<Net> maps(cells.size());
    FitSelection selection;
    auto fit = [&]() {
	freeform_fit(disk,maps,max_spans,max_controls,tolerance,edge_tolerance,selection);
    };
    if (!uv.empty()) {
	for (size_t k = 0; k < uv.size(); ++k)
	    for (int i = 0; i < order; ++i)
		for (int j = 0; j < order; ++j)
		    maps[k][i][j] = ON_3dPoint(uv[k][i][j]);
	fit();
    } else {
	if (lattice_map(disk,maps))
	    fit();
	auto axis = disk.normal();
	if (axis.Unitize()) {
	    const int d = axis.MaximumCoordinateIndex();
	    ON_3dVector dominant = ON_3dVector::ZeroVector;
	    dominant[d] = axis[d] > 0 ? 1 : -1;
	    if (project_map(disk,dominant,maps))
		fit();
	    if (project_map(disk,axis,maps))
		fit();
	}
    }
    if (!selection.best.spans)
	return false;
    result = std::move(selection.result);
    boundary = std::move(disk.rim);
    return true;
}

} // namespace on_fit
