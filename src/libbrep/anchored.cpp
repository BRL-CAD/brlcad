/*                  A N C H O R E D . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
/** @file anchored.cpp
 * Vertex-interpolating polynomial patches over an oriented mesh.
 */
#include "common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <utility>
#include <vector>

#include "brep/refine.h"
#include "./refine_internal.h"

namespace {

using Point = ON_3dPoint;
using Vec = ON_3dVector;
using Tri = std::array<int,3>;
using Key = std::pair<int,int>;
using Curve = std::array<Point,4>;
using Net = std::array<Point,16>;
using Knobs = std::array<double,4>;

constexpr int degree = 3;
constexpr int order = degree+1;
// Counterclockwise corners in row-major indexing of a 2 by 2 block.
constexpr int corners_ccw[] = {0,1,3,2};

Key
key(int a, int b)
{
    return std::minmax(a,b);
}


struct Edge {
    // Directed uses index triangle corners, not spatially welded points.
    int first = -1, second = -1;
    bool smooth = false;
    int joint = -1;
    // A positive ratio locks a C1 join. Width of the second
    // panel divided by that of the first in joint order.
    double ratio = 0;
    double original_bend = -1;
    Vec offset[2] = {Vec::ZeroVector,Vec::ZeroVector};

    double bend() const
    {
	return original_bend < 0 ? degree*(offset[0].Length()+offset[1].Length()) : original_bend;
    }

    bool curved() const { return offset[0].Length() > 0 || offset[1].Length() > 0; }
};


struct Panel {
    std::array<int,4> id;
    int count;
    Vec axis;
    Net net;
    double bound = 0;
    int column = -1;
    double lift = 0;
    bool fixed_rail = false;

    int vars() const { return count == 3 ? 1 : 4; }
    int next(int i) const { return (i+1)%count; }

    // Number the sides and corners counterclockwise from the lower
    // left. A diagonal trim skips the upper right corner.
    int support_side(int side) const
    {
	constexpr int triangle[] = {0,-1,3};
	return count == 3 ? triangle[side] : side;
    }

    int support_vertex(int corner) const
    {
	constexpr int triangle[] = {0,1,-1,2};
	const int i = count == 3 ? triangle[corner] : corner;
	return i < 0 ? -1 : id[i];
    }
};


struct Side {
    int panel = -1;
    int side = -1;
};


struct Joint {
    Side a,b;
};

struct Shell {
    const std::vector<Point> &points;
    const std::vector<Tri> &faces;
    const double limit;
    const double guard;
    bool lofts = false;
    const std::vector<Vec> *directions = nullptr;
    double peak = 0;
    std::vector<Vec> normals;
    std::map<Key,Edge> edges;
    std::vector<Panel> panels;
    std::vector<Joint> joints;
    std::vector<std::array<Side,4>> across;

    Shell(const std::vector<Point> &p, const std::vector<Tri> &f, double cap, double error)
	: points(p), faces(f), limit(cap), guard(error) {}

    int vertex(int corner, int step = 0) const
    {
	return faces[corner/3][(corner+step)%3];
    }

    Curve curve(int a, int b) const
    {
	const Edge &edge = edges.at(key(a,b));
	const Point &x = points[a], &y = points[b];
	return {x,x+(y-x)/degree+edge.offset[a>b],y+(x-y)/degree+edge.offset[a<b],y};
    }

    bool prepare(double crease);
    Net seed(const Panel &p) const;
    bool certify(Panel &p) const;
    bool compatible(const Panel &a, int i, const Panel &b, int j) const;
    void pair_panels(std::vector<Panel> &original, brep_anchor_result &report);
    bool layout(brep_anchor_result &report);
    bool assemble(ON_Brep &b, double tol, bool consolidate, brep_anchor_knots knots, brep_anchor_result &report);
};


// Split the normal neighborhoods at hard edges before averaging.
// Corner-angle weighting limits bias from triangulation density.
bool
Shell::prepare(double crease)
{
    normals.resize(faces.size());
    for (size_t i = 0; i < faces.size(); ++i) {
	const auto &f = faces[i];
	for (int v : f)
	    if (v < 0 || size_t(v) >= points.size())
		return false;
	normals[i] = ON_CrossProduct(points[f[1]]-points[f[0]],points[f[2]]-points[f[0]]);
	if (!normals[i].Unitize())
	    return false;
	for (int j = 0; j < 3; ++j) {
	    int corner = int(i)*3+j;
	    auto &e = edges[key(vertex(corner),vertex(corner,1))];
	    if (e.first < 0)
		e.first = corner;
	    else if (e.second < 0 && vertex(e.first) == vertex(corner,1))
		e.second = corner;
	    else
		return false;
	}
    }
    std::vector<int> parent(3*faces.size());
    for (size_t i = 0; i < parent.size(); ++i)
	parent[i] = int(i);
    auto root = [&](int a) {
	while (a != parent[a]) {
	    parent[a] = parent[parent[a]];
	    a = parent[a];
	}
	return a;
    };
    // At the upper limit, roundoff in the two triangle normals
    // can make a perpendicular crease look slightly acute. Keep
    // these edges out of the strictly acute continuity solve.
    const double threshold = std::max(ON_SQRT_EPSILON,std::cos(crease*DEG2RAD)+ON_EPSILON);
    peak = 2*std::sin(0.5*crease*DEG2RAD);
    auto next = [](int c) { return c/3*3+(c+1)%3; };
    for (auto &item : edges) {
	auto &e = item.second;
	if (e.second < 0 || !(crease > 0) || normals[e.first/3]*normals[e.second/3] <= threshold)
	    continue;
	e.smooth = true;
	parent[root(e.first)] = root(next(e.second));
	parent[root(e.second)] = root(next(e.first));
    }

    std::vector<Vec> fan(parent.size(),Vec::ZeroVector);
    for (int c = 0; c < int(parent.size()); ++c) {
	const auto &o = points[vertex(c)];
	Vec a = points[vertex(c,1)]-o, b = points[vertex(c,2)]-o;
	fan[root(c)] += std::atan2(ON_CrossProduct(a,b).Length(),a*b)*normals[c/3];
    }
    for (auto &n : fan)
	n.Unitize();

    // As in Curved PN Triangles (Vlachos et al.), project each
    // endpoint derivative into its fan's tangent plane.
    // The normal component of the chord is about kappa*length^2/2.
    // Reserve room for the triangular center (sum of six offsets / 4).
    const double cap = limit*(2.0/3.0);
    for (auto &item : edges) {
	auto &e = item.second;
	if (!e.smooth)
	    continue;
	for (int c : {e.first,e.second}) {
	    const int a = vertex(c), b = vertex(c,1);
	    const Vec &n = fan[root(c)];
	    double height = (points[a]-points[b])*n/degree;
	    if (std::abs(height) > guard)
		e.offset[a>b] = std::clamp(height,-cap,cap)*n;
	}
    }
    return true;
}


// Convert equally spaced cubic samples to Bernstein coefficients.
// Operate on displacements so translations do not affect the solve.
void
interpolate(Vec *row, int step)
{
    const Vec x = row[step], y = row[2*step];
    row[step] = (18*x-9*y-5*row[0]+2*row[3*step])/6;
    row[2*step] = (18*y-9*x-5*row[3*step]+2*row[0])/6;
}


Net
Shell::seed(const Panel &p) const
{
    const auto &id = p.id;
    const Point &a = points[id[0]], &b = points[id[1]], &c = points[id[2]];
    Net net;
    if (p.count == 4) {
	const Point &d = points[id[3]];
	const Curve south = curve(id[0],id[1]), north = curve(id[3],id[2]);
	const Curve west = curve(id[0],id[3]), east = curve(id[1],id[2]);
	// Coons blend of the four common cubic traces.
	for (int j = 1; j < degree; ++j) {
	    for (int i = 1; i < degree; ++i) {
		const double u = double(i)/degree, v = double(j)/degree;
		Vec left = west[j]-(a+v*(d-a)), right = east[j]-(b+v*(c-b));
		net[i+order*j] = south[i]+v*(north[i]-south[i])+(1-u)*left+u*right;
	    }
	}
	// Copy the common traces directly to avoid cancellation at large
	// model coordinates.
	for (int k = 0; k < order; ++k) {
	    net[k] = south[k];
	    net[order*degree+k] = north[k];
	    net[order*k] = west[k];
	    net[order*k+degree] = east[k];
	}
	return net;
    }

    // Triangular cubic in barycentric coordinates (1-u-v,u,v).
    // Extend across the diagonal trim instead of collapsing a side.
    // The only interior Bernstein coefficient is the mean of the
    // three elevated quadratic edge corrections.
    Vec delta[3][2];
    for (int k = 0; k < 3; ++k) {
	const int x = id[k], y = id[p.next(k)];
	const Edge &e = edges.at(key(x,y));
	delta[k][0] = e.offset[x>y];
	delta[k][1] = e.offset[x<y];
    }
    Vec sample[order*order];
    for (int j = 0; j < order; ++j) {
	for (int i = 0; i < order; ++i) {
	    double u = double(i)/degree, v = double(j)/degree;
	    const double w[] = {1-u-v,u,v};
	    Vec corr = Vec::ZeroVector;
	    for (int k = 0; k < 3; ++k) {
		double x = w[k], y = w[p.next(k)], z = w[(k+2)%3];
		corr += (3*x*y)*((x+0.5*z)*delta[k][0]+(y+0.5*z)*delta[k][1]);
	    }
	    sample[i+order*j] = corr;
	}
	interpolate(sample+order*j,1);
    }
    for (int i = 0; i < order; ++i) {
	interpolate(sample+i,order);
	for (int j = 0; j < order; ++j)
	    net[i+order*j] = a+(b-a)*(double(i)/degree)+(c-a)*(double(j)/degree)+sample[i+order*j];
    }
    // Match tensor boundaries bit for bit so neighboring spans can
    // refer to one row of controls without perturbing either net.
    const Curve south = curve(id[0],id[1]), west = curve(id[0],id[2]);
    for (int k = 0; k < order; ++k) {
	net[k] = south[k];
	net[order*k] = west[k];
    }
    return net;
}


ON_NurbsSurface
surface(const Net &net)
{
    ON_NurbsSurface s(3,false,order,order,order,order);
    s.MakeClampedUniformKnotVector(0,1);
    s.MakeClampedUniformKnotVector(1,1);
    for (int i = 0; i < order; ++i)
	for (int j = 0; j < order; ++j)
	    s.SetCV(i,j,net[i+order*j]);
    return s;
}

// Accumulate Bernstein sums in coordinate order without constructing
// two temporary OpenNURBS vectors per coefficient.
inline void
add_difference(Vec &sum, double weight, const Point &a, const Point &b)
{
    sum.x += weight*(a.x-b.x);
    sum.y += weight*(a.y-b.y);
    sum.z += weight*(a.z-b.z);
}


bool
Shell::certify(Panel &p) const
{
    // The two halves of a proposed quad refer to their original
    // triangles independently. Reuse the three unit-square maps.
    static const ON_2dPoint a0(0,0), a1(1,0), a2(0,1), a3(1,1);
    static const on_fit::TriangleRestriction single({a0,a1,a2}), lower({a0,a1,a3}), upper({a0,a3,a2});
    p.bound = 0;
    if (!on_fit::bicubic_regular(surface(p.net),p.axis))
	return false;
    for (int half = 0; half < p.count-2; ++half) {
	const auto &r = p.count == 3 ? single : (half ? upper : lower);
	const Tri t = {p.id[0],p.id[half+1],p.id[half+2]};
	const auto &a = points[t[0]];
	const Vec ab = points[t[1]]-a, ac = points[t[2]]-a;
	if (!(ON_CrossProduct(ab,ac)*p.axis > 0))
	    return false;
	// The sum of endpoint normal departures permits curvature
	// between samples. The Bernstein envelope vanishes at vertices.
	double bend = 0;
	if (!lofts) {
	    for (int k = 0; k < 3; ++k) {
		const auto &e = edges.at(key(t[k],t[(k+1)%3]));
		bend = std::max(bend,e.bend());
	    }
	}
	constexpr int n = 2*degree;
	for (const auto &row : r.rows) {
	    const int j = row.copies[1], k = row.copies[2];
	    Vec delta = -(j*ab+k*ac)/n;
	    for (size_t q = 0; q < row.weight.size(); ++q)
		add_difference(delta,row.weight[q],p.net[q],a);
	    const double d = delta.Length();
	    // The relative loft fit uses the component distance budget.
	    // Only the curvature-adaptive mode adds a local envelope.
	    if (!(d+guard <= limit) || (!lofts && d > row.envelope(bend)+guard))
		return false;
	    p.bound = std::max(p.bound,d+guard);
	}
    }
    return true;
}


bool
Shell::layout(brep_anchor_result &report)
{
    // Resolve skinny faces before pairing. A failing triangle can only
    // shorten shared offsets, never substitute a private boundary curve.
    std::vector<Panel> original;
    original.reserve(faces.size());
    for (size_t i = 0; i < faces.size(); ++i) {
	const auto &f = faces[i];
	original.push_back({{f[0],f[1],f[2],-1},3,normals[i],{}});
    }
    std::vector<bool> dirty(faces.size(),true);
    constexpr int halvings = 8;
    for (int pass = 0; ; ++pass) {
	std::vector<bool> reject(faces.size());
	for (size_t i = 0; i < faces.size(); ++i) {
	    if (!dirty[i])
		continue;
	    Panel &p = original[i];
	    p.net = seed(p);
	    reject[i] = !certify(p);
	}
	// Changes to one trace also change the normals along adjacent
	// traces. Recheck the one-ring before accepting a new seed.
	for (const auto &item : edges) {
	    const Edge &e = item.second;
	    if (!e.smooth)
		continue;
	    const int a = e.first/3, b = e.second/3;
	    if ((dirty[a] || dirty[b]) && !reject[a] && !reject[b] &&
		    !compatible(original[a],e.first%3,original[b],e.second%3))
		reject[a] = reject[b] = true;
	}
	std::fill(dirty.begin(),dirty.end(),false);
	bool changed = false;
	for (size_t i = 0; i < faces.size(); ++i) {
	    if (!reject[i])
		continue;
	    // Even a flat panel may have skipped another join when its
	    // neighbor was rejected. Revisit every incident join.
	    dirty[i] = true;
	    const auto &p = original[i];
	    for (int k = 0; k < 3; ++k) {
		Edge &e = edges.at(key(p.id[k],p.id[p.next(k)]));
		if (e.curved()) {
		    for (auto &v : e.offset)
			v *= pass < halvings ? 0.5 : 0.0;
		    dirty[e.first/3] = dirty[e.second/3] = true;
		    changed = true;
		}
	    }
	}
	if (!changed) {
	    if (std::find(reject.begin(),reject.end(),true) != reject.end())
		return false;
	    pair_panels(original,report);
	    return true;
	}
    }
}


// Prefer quads whose opposite sides track a local branch and
// whose other two sides follow a cross-section. Squared projections
// ignore the arbitrary orientation of a skeleton chain. Averaging
// over corners lets the vote fade at bends and junctions.
static double
alignment_cost(const Vec &u, const Vec &v, const Vec &direction)
{
    const double a = u*direction, b = v*direction;
    return std::max(0.0,direction.LengthSquared()-std::abs(a*a-b*b));
}


void
Shell::pair_panels(std::vector<Panel> &original, brep_anchor_result &report)
{
    // A pair replaces both entries in the adjacency lookup so later
    // candidates see already accepted neighbors.
    auto fits_neighbors = [&](const Panel &p, int first, int second) {
	for (int k = 0; k < p.count; ++k) {
	    const auto &e = edges.at(key(p.id[k],p.id[p.next(k)]));
	    if (!e.smooth)
		continue;
	    const int n = e.first/3;
	    const auto &other = original[n == first || n == second ? e.second/3 : n];
	    int j = 0;
	    while (j < other.count && other.id[j] != p.id[p.next(k)])
		++j;
	    if (j == other.count || other.id[other.next(j)] != p.id[k] ||
		    !compatible(p,k,other,j))
		return false;
	}
	return true;
    };

    // Prefer pairs closest to a parallelogram. Only remove a smooth,
    // two-sided edge. The full polynomial test decides acceptance.
    // In a regular lattice many alternative pairings are equally
    // close to parallelograms. Prefer equal diagonals in that case
    // so that grid lines continue through neighboring rectangles.
    using Score = std::pair<double,double>;
    std::multimap<Score,const Edge *> candidates;
    for (const auto &item : edges) {
	const auto &e = item.second;
	if (!e.smooth)
	    continue;
	const auto &a = points[vertex(e.first)], &c = points[vertex(e.second)];
	const auto &b = points[vertex(e.first,2)], &d = points[vertex(e.second,2)];
	const double mismatch = ((a-b)+(c-d)).Length();
	const double ac = a.DistanceTo(c), bd = b.DistanceTo(d);
	const double skew = mismatch <= guard ? std::abs(ac-bd)/(ac+bd) : 0;
	if (lofts) {
	    // Keep neighboring ring stations aligned. A short diagonal
	    // alone can cut across a whole row of rectangular cells.
	    const double perimeter = a.DistanceTo(b)+b.DistanceTo(c)+c.DistanceTo(d)+d.DistanceTo(a);
	    double cost = (mismatch+std::abs(ac-bd))/perimeter;
	    if (directions) {
		Vec u = (b-a)+(c-d), v = (d-a)+(c-b);
		if (u.Unitize() && v.Unitize()) {
		    const int ids[] = {vertex(e.first),vertex(e.first,2),vertex(e.second),vertex(e.second,2)};
		    for (int id : ids)
			cost += alignment_cost(u,v,(*directions)[id])/4;
		}
	    }
	    candidates.emplace(Score{cost,skew},&e);
	} else
	    candidates.emplace(Score{mismatch <= guard ? 0 : mismatch/ac,skew},&e);
    }
    std::vector<bool> used(faces.size());
    for (const auto &candidate : candidates) {
	const auto &e = *candidate.second;
	const int i = e.first/3, j = e.second/3;
	if (used[i] || used[j])
	    continue;
	Panel p{{vertex(e.second),vertex(e.first,2),vertex(e.first),vertex(e.second,2)},
	    4,normals[i]+normals[j],{}};
	if (p.id[1] == p.id[3] || !p.axis.Unitize())
	    continue;
	p.net = seed(p);
	if (!certify(p) || !fits_neighbors(p,i,j))
	    continue;
	original[i] = original[j] = p;
	panels.push_back(p);
	used[i] = used[j] = true;
	++report.paired;
    }
    for (size_t i = 0; i < faces.size(); ++i)
	if (!used[i])
	    panels.push_back(original[i]);
}

using Basis = std::array<double,order>;

Basis
basis(double t)
{
    double a = 1-t;
    return {a*a*a,3*t*a*a,3*t*t*a,t*t*t};
}


struct Jet {
    Vec normal;
    Vec inward;
    Knobs gradient{};
};


void
partials(const Panel &p, int side, double t, Vec &tangent, Vec &inward)
{
    const int a = p.count == 3 ? side : corners_ccw[side];
    const int b = p.count == 3 ? p.next(side) : corners_ccw[p.next(side)];
    const int c = p.count == 3 ? (side+2)%3 : corners_ccw[(side+3)%4];
    int tx = (b&1)-(a&1), ty = (b>>1)-(a>>1);
    int ix = (c&1)-(a&1), iy = (c>>1)-(a>>1);
    const double u = (a&1)+t*tx, v = (a>>1)+t*ty;
    const Basis x = basis(u), y = basis(v);
    auto quadratic = [](double s) {
	return std::array<double,3>{(1-s)*(1-s),2*s*(1-s),s*s};
    };
    const auto dx = quadratic(u), dy = quadratic(v);
    Vec du = Vec::ZeroVector, dv = Vec::ZeroVector;
    for (int k = 0; k < order; ++k) {
	for (int l = 0; l < degree; ++l) {
	    const int i = k*order+l, h = l*order+k;
	    add_difference(du,degree*dx[l]*y[k],p.net[i+1],p.net[i]);
	    add_difference(dv,degree*dy[l]*x[k],p.net[h+order],p.net[h]);
	}
    }
    tangent = tx*du+ty*dv;
    inward = ix*du+iy*dv;
}


// The transverse derivative is quadratic on a triangular cubic
// and cubic on a tensor side. Recover its exact Bernstein form.
bool
Shell::compatible(const Panel &a, int i, const Panel &b, int j) const
{
    std::array<Vec,order> x,y;
    for (int k = 0; k < order; ++k) {
	Vec tangent;
	partials(a,i,double(k)/degree,tangent,x[k]);
	partials(b,j,double(degree-k)/degree,tangent,y[k]);
    }
    interpolate(x.data(),1);
    interpolate(y.data(),1);
    return on_fit::bounded_join(curve(a.id[i],a.id[a.next(i)]),x,y,peak);
}


// The edge tangent is shared. Linearize the rotation about it in
// terms of the free interior controls on both incident panels.
bool
jet(const Panel &p, int side, double t, Jet &j)
{
    Vec tangent;
    partials(p,side,t,tangent,j.inward);
    if (!tangent.Unitize())
	return false;
    j.inward -= (j.inward*tangent)*tangent;
    const double height = j.inward.Length();
    if (!(height > 0))
	return false;
    j.inward /= height;
    j.normal = ON_CrossProduct(tangent,j.inward);
    if (p.count == 3) {
	j.gradient[0] = 6*t*(1-t)/height;
    } else {
	const auto along = basis(t);
	for (int k = 1; k < degree; ++k)
	    j.gradient[corners_ccw[(side+k-1)%4]] = degree*along[k]/height;
    }
    return true;
}


struct Equation {
    std::array<int,4> col{};
    Knobs value{};
    int count = 0;
    double residual = 0;
};


struct Motion {
    int column = -1;
    Vec axis = Vec::ZeroVector;
};


template <typename Variable>
void
equations(const std::vector<Panel> &panels, const Joint &joint,
	std::vector<Equation> &rows, Variable variable)
{
    const Panel &a = panels[joint.a.panel], &b = panels[joint.b.panel];
    // Three interior collocation points resolve the two free
    // transverse basis functions on either cubic side.
    constexpr int samples = 3;
    for (int k = 1; k <= samples; ++k) {
	const double t = double(k)/(samples+1);
	Jet x,y;
	if (!jet(a,joint.a.side,t,x) || !jet(b,joint.b.side,1-t,y))
	    continue;
	Vec n = x.normal+y.normal;
	if (x.normal*y.normal <= 0 || !n.Unitize())
	    continue;
	Equation row;
	row.residual = n*(x.inward+y.inward);
	auto append = [&](int panel, const Jet &j) {
	    const auto &p = panels[panel];
	    for (int i = 0; i < p.vars(); ++i) {
		if (ZERO(j.gradient[i]))
		    continue;
		const auto motion = variable(panel,i);
		if (motion.column < 0)
		    continue;
		row.col[row.count] = motion.column;
		row.value[row.count++] = (n*motion.axis)*j.gradient[i];
	    }
	};
	append(joint.a.panel,x);
	append(joint.b.panel,y);
	rows.push_back(row);
    }
}


// Coordinate descent on the coupled normal equations. The diagonal
// penalty discourages ripple when a column is weakly constrained.
std::vector<double>
solve(std::vector<Equation> &rows, int columns)
{
    using Entry = std::pair<size_t,double>;
    std::vector<std::vector<Entry>> transpose(columns);
    for (size_t k = 0; k < rows.size(); ++k)
	for (int i = 0; i < rows[k].count; ++i)
	    transpose[rows[k].col[i]].emplace_back(k,rows[k].value[i]);

    std::vector<double> delta(columns);
    constexpr int max_sweeps = 24;
    constexpr double penalty = 0.1;
    for (int sweep = 0; sweep < max_sweeps; ++sweep) {
	double change = 0, magnitude = 0;
	for (int i = 0; i < columns; ++i) {
	    double g = 0, h = 0;
	    for (const auto &e : transpose[i]) {
		g += e.second*rows[e.first].residual;
		h += e.second*e.second;
	    }
	    if (!(h > 0))
		continue;
	    double step = -(g/h+penalty*delta[i])/(1+penalty);
	    delta[i] += step;
	    for (const auto &e : transpose[i])
		rows[e.first].residual += e.second*step;
	    change = std::max(change,std::abs(step));
	    magnitude = std::max(magnitude,std::abs(delta[i]));
	}
	if (change <= ON_SQRT_EPSILON*magnitude)
	    break;
    }
    return delta;
}


void
move(Panel &p, const double *delta, double scale)
{
    if (p.count == 4) {
	for (int j = 0; j < 2; ++j)
	    for (int i = 0; i < 2; ++i)
		p.net[order*(j+1)+i+1] += scale*delta[2*j+i]*p.axis;
    } else {
	const double step = scale*delta[0];
	p.lift += step;
	// Tensor Bernstein coefficients of 6uv(1-u-v), zero on
	// all three trim lines (including the oblique diagonal).
	for (int i = 1; i < order; ++i)
	    for (int j = 1; j < order; ++j)
		p.net[i+order*j] += (i*j*(4-i-j)/3.0)*step*p.axis;
    }
}


double
energy(const std::vector<Panel> &panels, const Joint &joint, double *maximum = nullptr)
{
    constexpr int checks = 8;
    double sum = 0;
    for (int k = 0; k < checks; ++k) {
	const double t = (k+0.5)/checks;
	Jet x,y;
	if (!jet(panels[joint.a.panel],joint.a.side,t,x) ||
		!jet(panels[joint.b.panel],joint.b.side,1-t,y))
	    return std::numeric_limits<double>::infinity();
	const double angle = std::atan2(ON_CrossProduct(x.normal,y.normal).Length(),x.normal*y.normal);
	if (maximum)
	    *maximum = std::max(*maximum,angle);
	sum += angle*angle;
    }
    return sum/checks;
}


void
map_joints(Shell &shell, brep_anchor_result &report)
{
    auto &panels = shell.panels;
    shell.across.resize(panels.size());
    std::map<Key,Side> first;
    auto &joints = shell.joints;
    for (int i = 0; i < int(panels.size()); ++i) {
	const Panel &p = panels[i];
	for (int j = 0; j < p.count; ++j) {
	    const auto id = key(p.id[j],p.id[p.next(j)]);
	    auto &edge = shell.edges.at(id);
	    if (!edge.smooth)
		continue;
	    auto side = first.emplace(id,Side{i,j});
	    if (side.second) {
		if (edge.curved())
		    ++report.curved_edges;
	    } else {
		const auto a = side.first->second;
		edge.joint = int(joints.size());
		joints.push_back({a,{i,j}});
		// Oblique trims can participate in the tangent fit but
		// cannot become tensor knot lines.
		const int x = panels[a.panel].support_side(a.side);
		const int y = p.support_side(j);
		if (x >= 0 && y >= 0) {
		    shell.across[a.panel][x] = {i,y};
		    shell.across[i][y] = {a.panel,x};
		}
	    }
	}
    }
    report.joints = joints.size();
}


bool
fit_joints(Shell &shell, brep_anchor_result &report)
{
    const auto &joints = shell.joints;
    if (joints.empty())
	return true;
    auto &panels = shell.panels;
    int columns = 0;
    for (auto &p : panels) {
	if (p.fixed_rail)
	    continue;
	p.column = columns;
	columns += p.vars();
    }
    std::vector<Equation> rows;
    double before = 0;
    for (const auto &j : joints) {
	equations(panels,j,rows,[&](int i, int k) {
	    return panels[i].fixed_rail ? Motion{} : Motion{panels[i].column+k,panels[i].axis};
	});
	before += energy(panels,j);
    }
    if (!std::isfinite(before))
	return false;
    const auto delta = solve(rows,columns);
    auto trial = panels;
    constexpr int attempts = 8;
    for (size_t i = 0; i < panels.size(); ++i) {
	const auto &p = panels[i];
	if (p.fixed_rail)
	    continue;
	double step = 1;
	for (int k = 0; k < attempts; ++k, step *= 0.5) {
	    Panel candidate = p;
	    move(candidate,delta.data()+p.column,step);
	    if (shell.certify(candidate)) {
		trial[i] = candidate;
		break;
	    }
	}
    }
    // Reject both sides of an incompatible change. An undo can
    // expose a new violation at an adjacent join, but each panel
    // can revert only once.
    std::vector<bool> reverted(trial.size());
    bool changed;
    do {
	changed = false;
	for (const auto &j : joints) {
	    const int i = j.a.panel, k = j.b.panel;
	    if ((reverted[i] && reverted[k]) ||
		    shell.compatible(trial[i],j.a.side,trial[k],j.b.side))
		continue;
	    trial[i] = panels[i];
	    trial[k] = panels[k];
	    reverted[i] = reverted[k] = changed = true;
	}
    } while (changed);
    double after = 0;
    for (const auto &j : joints)
	after += energy(trial,j);
    report.rms_before = RAD2DEG*std::sqrt(before/joints.size());
    report.rms_after = report.rms_before;
    if (after < before) {
	panels.swap(trial);
	report.rms_after = RAD2DEG*std::sqrt(after/joints.size());
    }
    return true;
}

// Each accepted cell occupies exactly one unit span. The rotation
// names the local side that runs along the bottom of the grid cell.
// A triangular trim omits the upper right corner in local coordinates.
struct Cell {
    int panel;
    int rotation;

    int local(int side) const { return (rotation+side)%4; }

    int vertex(const Panel &p, int corner) const
    {
	return p.support_vertex(local(corner));
    }

    Cell neighbor(const Shell &shell, int side) const
    {
	const auto &other = shell.across[panel][local(side)];
	// The mate runs in reverse, so its local side must correspond
	// to the opposite side of the new grid cell.
	return {other.panel,(other.side+6-side)%4};
    }

    int index(int u, int v) const
    {
	switch (rotation) {
	    case 0: return u+order*v;
	    case 1: return degree-v+order*u;
	    case 2: return degree-u+order*(degree-v);
	    default: return v+order*(degree-u);
	}
    }
};


// Use complete rows so no extrapolated spans, inactive knots or
// additional fitting allowance are needed. A triangular cell may
// clip a corner of the rectangular support with its diagonal trim.
struct Region {
    const Shell &shell;
    const Vec axis;
    bool closed = false;
    int width = 1, height = 1;
    std::vector<Cell> cells;
    std::set<int> anchors;
    std::map<Key,double> cuts;
    std::vector<bool> protected_u;
    std::array<std::vector<double>,2> parameters;

    // Anchor coordinates are shared by every row or column. Normalize
    // the domain so a change of spacing cannot rescale the whole face.
    bool parameterize()
    {
	for (int d : {0,1}) {
	    auto &t = parameters[d];
	    t.assign(length(d)+1,0);
	    double interval = 1;
	    for (int k = 0; k < length(d); ++k) {
		auto it = cuts.find({d,k});
		if (it != cuts.end())
		    interval *= it->second;
		t[k+1] = t[k]+interval;
	    }
	    if (!std::isfinite(t.back()))
		return false;
	    const double scale = length(d)/t.back();
	    for (double &u : t)
		u *= scale;
	    t.back() = length(d);
	    for (int k = 0; k < length(d); ++k)
		if (!(t[k+1]-t[k] > ON_SQRT_EPSILON*t.back()))
		    return false;
	}
	return true;
    }

    Region(const Shell &s, int seed) : shell(s), axis(s.panels[seed].axis), cells{{seed,0}}
    {
	const auto &p = s.panels[seed];
	anchors.insert(p.id.begin(),p.id.begin()+p.count);
    }

    // Traverse each outside row in positive boundary order.
    int index(int side, int k) const
    {
	switch (side) {
	    case 0: return k;
	    case 1: return (k+1)*width-1;
	    case 2: return width*height-1-k;
	    default: return (height-1-k)*width;
	}
    }

    int length(int side) const { return side%2 ? height : width; }

    Vec projection(const Cell &c) const
    {
	// No single projection can be regular all the way around a tube.
	return closed ? shell.panels[c.panel].axis : axis;
    }

    bool grow(int side, std::vector<bool> &used)
    {
	// Bound the cost of extending a surface and downstream span
	// searches independently of the size of the connected mesh.
	constexpr size_t max_cells = 64;
	if (cells.size()+length(side) > max_cells)
	    return false;
	std::vector<Cell> row;
	std::set<int> added;
	for (int k = 0; k < length(side); ++k) {
	    const auto c = cells[index(side,k)].neighbor(shell,side);
	    if (c.panel < 0 || used[c.panel] || std::any_of(row.begin(),row.end(),
			[&](Cell a) { return a.panel == c.panel; }))
		return false;
	    if (k) {
		// Test every transverse contact too. A crease, incompatible
		// orientation or inconsistent cycle stops the entire row.
		const auto next = row.back().neighbor(shell,(side+1)%4);
		if (next.panel != c.panel || next.rotation != c.rotation)
		    return false;
	    }
	    const auto &p = shell.panels[c.panel];
	    if (!on_fit::bicubic_regular(surface(p.net),axis))
		return false;
	    // A repeated vertex at another grid position would pinch
	    // the rim or identify distinct parameter values.
	    for (int j = k ? 1 : 0; j <= 1; ++j) {
		int v = c.vertex(p,side+j);
		if (v >= 0 && (anchors.count(v) || !added.insert(v).second))
		    return false;
	    }
	    row.push_back(c);
	}

	const int stride = width;
	width += side%2;
	height += 1-side%2;
	std::vector<Cell> expanded(width*height);
	for (size_t k = 0; k < cells.size(); ++k)
	    expanded[(k/stride+(side == 0))*width+k%stride+(side == 3)] = cells[k];
	for (int k = 0; k < length(side); ++k) {
	    expanded[index(side,k)] = row[k];
	    used[row[k].panel] = true;
	}
	cells.swap(expanded);
	anchors.insert(added.begin(),added.end());
	return true;
    }

    bool pack(ON_NurbsSurface &s) const
    {
	// Tripled interior knots exactly reproduce the solved Bezier
	// spans, including their one-sided derivatives at a join.
	if (!s.Create(3,false,order,order,width*degree+1,height*degree+1))
	    return false;
	for (int d : {0,1})
	    for (int k = 0; k < s.KnotCount(d); ++k)
		if (!s.SetKnot(d,k,parameters[d][k/degree]))
		    return false;
	for (int y = 0; y < height; ++y) {
	    for (int x = 0; x < width; ++x) {
		const auto &c = cells[y*width+x];
		const auto &p = shell.panels[c.panel];
		for (int j = 0; j < order; ++j) {
		    for (int i = 0; i < order; ++i) {
			const int u = degree*x+i, v = degree*y+j;
			const Point &q = p.net[c.index(i,j)];
			if ((!i && x) || (!j && y)) {
			    Point previous;
			    if (!s.GetCV(u,v,previous) || previous.DistanceTo(q) > 0)
				return false;
			} else if (!s.SetCV(u,v,q)) {
			    return false;
			}
		    }
		}
	    }
	}
	return true;
    }
};


// Work in the original Bezier basis until every neighboring surface
// has agreed to its new boundary. The first row on either side of
// a removable cubic knot must agree after scaling by span width.
Point &
row_point(Panel &p, int side, int t, int inward)
{
    side = p.support_side(side);
    const int a = corners_ccw[side], b = corners_ccw[(side+1)%4];
    const int c = corners_ccw[(side+3)%4];
    auto index = [](int corner) { return (corner&1)+order*(corner>>1); };
    return p.net[degree*index(a)+t*(index(b)-index(a))+inward*(index(c)-index(a))];
}


// An isolated crease ends inside a connected normal fan at each
// vertex. Keep the endpoint handles shared with the adjoining rings,
// but match the source tangent plane halfway along the straight rail.
// The cubic Bernstein weights there are proportional to 1,3,3,1.
// Pair each inner handle with its nearest endpoint to cancel their
// combined normal component without changing any boundary curve.
static bool
rail_panel(const Shell &shell, int index, int side, Panel &p)
{
    p = shell.panels[index];
    const int a = p.id[side], b = p.id[p.next(side)];
    const auto &e = shell.edges.at(key(a,b));
    const Vec &n = shell.normals[(shell.vertex(e.first) == a ? e.first : e.second)/3];
    for (int k = 1; k < degree; ++k) {
	auto &handle = row_point(p,side,k,1);
	const auto &end = row_point(p,side,k == 1 ? 0 : degree,1);
	handle -= (((handle-shell.points[a])+(end-shell.points[a])/degree)*n)*n;
    }
    if (!shell.certify(p))
	return false;
    for (int j = 0; j < p.count; ++j) {
	const int id = shell.edges.at(key(p.id[j],p.id[p.next(j)])).joint;
	if (id < 0)
	    continue;
	const auto &joint = shell.joints[id];
	const auto &other = joint.a.panel == index ? joint.b : joint.a;
	if (!shell.compatible(p,j,shell.panels[other.panel],other.side))
	    return false;
    }
    p.fixed_rail = true;
    return true;
}


// Only the circumferential walk may cross a protected rail. Keep
// these contacts out of the tangent fit and ordinary chart growth.
static void
loft_regions(Shell &shell, std::vector<bool> &used, std::vector<Region> &regions,
	brep_anchor_result &report)
{
    using Row = std::vector<Cell>;
    const auto &panels = shell.panels;
    std::vector<std::array<bool,4>> seen(panels.size());
    std::map<Key,Cell> rails;
    for (int i = 0; i < int(panels.size()); ++i) {
	const auto &p = panels[i];
	if (p.count != 4)
	    continue;
	for (int j = 0; j < 4; ++j) {
	    if (shell.across[i][j].panel >= 0)
		continue;
	    const int a = p.id[j], b = p.id[p.next(j)];
	    const auto &e = shell.edges.at(key(a,b));
	    if (e.second >= 0 && !e.smooth && shell.normals[e.first/3]*shell.normals[e.second/3] > ON_SQRT_EPSILON)
		rails.emplace(Key{b,a},Cell{i,(j+1)%4});
	}
    }
    auto around = [&](Cell c) {
	auto q = c.neighbor(shell,1);
	if (q.panel >= 0)
	    return q;
	const auto &p = panels[c.panel];
	auto it = rails.find({c.vertex(p,1),c.vertex(p,2)});
	return it == rails.end() ? q : it->second;
    };

    std::vector<Row> rings;
    std::map<size_t,Cell> interrupted;
    for (int i = 0; i < int(panels.size()); ++i) {
	if (panels[i].count != 4)
	    continue;
	for (int d = 0; d < 4; ++d) {
	    if (seen[i][d])
		continue;
	    Row ring;
	    Cell rail{-1,0}, c{i,d};
	    bool multiple = false;
	    while (c.panel >= 0 && panels[c.panel].count == 4 && !seen[c.panel][c.rotation]) {
		seen[c.panel][c.rotation] = true;
		ring.push_back(c);
		if (c.neighbor(shell,1).panel < 0) {
		    multiple = rail.panel >= 0;
		    rail = c;
		}
		c = around(c);
	    }
	    if (c.panel == i && c.rotation == d && ring.size() >= 3 && !multiple) {
		if (rail.panel >= 0)
		    interrupted.emplace(rings.size(),rail);
		rings.push_back(std::move(ring));
	    }
	}
    }

    // A change of section size, a second use of a vertex, or an
    // inconsistent rotational offset ends the sweep. Require at least
    // two intervals, so an isolated belt cannot fragment a larger chart.
    constexpr size_t min_rows = 2;
    std::map<Key,size_t> owner;
    for (size_t i = 0; i < rings.size(); ++i)
	for (auto c : rings[i])
	    owner.emplace(Key{c.panel,c.rotation},i);
    const size_t none = rings.size();
    auto next = [&](const Row &row, int side) {
	auto start = row.front().neighbor(shell,side);
	auto it = owner.find({start.panel,start.rotation});
	if (it == owner.end() || rings[it->second].size() != row.size())
	    return none;
	auto c = start;
	for (auto p : row) {
	    auto q = p.neighbor(shell,side);
	    if (q.panel != c.panel || q.rotation != c.rotation)
		return none;
	    c = around(c);
	}
	return it->second;
    };
    // Cache the two constrained panels, but do not change the shell
    // until a complete run wins the competition for its cells.
    std::map<Key,Panel> projected;
    auto constrain = [&](Cell c, int side) {
	const Key id{c.panel,c.local(side)};
	auto entry = projected.try_emplace(id);
	auto &p = entry.first->second;
	return entry.second ? rail_panel(shell,id.first,id.second,p) : p.fixed_rail;
    };
    // Require an ordinary, aligned ring immediately before and after
    // the interruption. Never swallow a persistent ridge or an end.
    for (const auto &entry : interrupted) {
	auto &ring = rings[entry.first];
	const auto rail = entry.second;
	const size_t a = next(ring,0), b = next(ring,2);
	if (a != none && b != none && !interrupted.count(a) && !interrupted.count(b) &&
		constrain(rail,1) && constrain(around(rail),3))
	    continue;
	for (auto c : ring)
	    owner.erase({c.panel,c.rotation});
	ring.clear();
    }
    std::multimap<size_t,size_t,std::greater<size_t>> candidates;
    for (size_t i = 0; i < rings.size(); ++i) {
	if (rings[i].empty() || next(rings[i],0) != none)
	    continue;
	size_t count = 0;
	for (size_t j = i; j != none; j = next(rings[j],2))
	    ++count;
	if (count >= min_rows)
	    candidates.emplace(count*rings[i].size(),i);
    }
    for (const auto &candidate : candidates) {
	const Row &first = rings[candidate.second];
	const int width = int(first.size());
	Row cells;
	std::set<int> points, members;
	for (auto c : first)
	    points.insert(c.vertex(panels[c.panel],0));
	if (points.size() != first.size())
	    continue;
	Cell start = first.front();
	bool ok = true;
	for (size_t k = 0; ok && k < candidate.first; k += width) {
	    Cell c = start;
	    for (int j = 0; j < width; ++j) {
		if (used[c.panel] || !members.insert(c.panel).second ||
			!points.insert(c.vertex(panels[c.panel],3)).second) {
		    ok = false;
		    break;
		}
		cells.push_back(c);
		c = around(c);
	    }
	    start = start.neighbor(shell,2);
	}
	if (!ok)
	    continue;
	// Place the seam on an unprotected column so each preserved
	// fold is represented by a full-multiplicity interior knot.
	std::vector<bool> locked(width);
	for (size_t k = 0; k < cells.size(); ++k)
	    if (cells[k].neighbor(shell,3).panel < 0)
		locked[k%width] = true;
	const auto seam = std::find(locked.begin(),locked.end(),false);
	if (seam == locked.end())
	    continue;
	const auto offset = seam-locked.begin();
	if (offset) {
	    std::rotate(locked.begin(),seam,locked.end());
	    for (auto row = cells.begin(); row != cells.end(); row += width)
		std::rotate(row,row+offset,row+width);
	}
	for (auto c : cells) {
	    used[c.panel] = true;
	    for (int side : {1,3})
		if (c.neighbor(shell,side).panel < 0)
		    shell.panels[c.panel] = projected.at({c.panel,c.local(side)});
	}
	regions.emplace_back(shell,cells.front().panel);
	auto &r = regions.back();
	r.closed = true;
	r.protected_u.swap(locked);
	r.width = width;
	r.height = int(cells.size()/width);
	r.cells.swap(cells);
	++report.lofts;
	report.loft_cells += r.cells.size();
    }
}


struct KnotLine {
    struct Segment {
	int joint;
	// A joint is ordered by panel discovery. The knot ratio is
	// ordered by increasing u or v, which can be the reverse.
	bool reverse;
    };
    Key location;
    std::vector<Segment> segments;
    double ratio = 1;
};


// At the end of a span, the transverse controls are handles of
// two other mesh edges. On triangular caps one lies on the trim.
struct Endpoint {
    int vertex, left, right;

    Endpoint(const Panel &a, int x, const Panel &b, int y, int k)
	: vertex(a.id[(x+k)%a.count]),
	  left(a.id[(x+(k ? 2 : a.count-1))%a.count]),
	  right(b.id[(y+(k ? b.count-1 : 2))%b.count]) {}
};


// Least squares projection of two inward handles onto the
// derivative constraint ratio * left + right = 0. Either handle
// can be held fixed at a crease or a triangular end cap.
bool
correction(const Vec &gap, double ratio, double guard, bool left, bool right, Vec &a, Vec &b)
{
    a = b = Vec::ZeroVector;
    if (gap.Length() <= guard*std::max(1.0,ratio))
	return true;
    if (!left && !right)
	return false;
    const double scale = (left ? ratio*ratio : 0)+(right ? 1 : 0);
    if (left)
	a = -gap*(ratio/scale);
    if (right)
	b = -gap/scale;
    return true;
}


struct KnotTrial {
    Shell &shell;
    const double bound;
    const std::vector<Vec> &axes;
    std::map<Edge *,Edge> original;
    std::map<int,Panel> previous;
    std::map<int,Net> seeds;
    std::set<int> affected;
    std::set<int> proposed;
    bool accepted = false;

    KnotTrial(Shell &s, double cap, const std::vector<Vec> &projections)
	: shell(s), bound(cap), axes(projections) {}

    ~KnotTrial()
    {
	if (!accepted) {
	    for (const auto &e : original)
		*e.first = e.second;
	    for (const auto &p : previous)
		shell.panels[p.first] = p.second;
	}
    }

    void touch(int i)
    {
	auto &p = shell.panels[i];
	if (!previous.emplace(i,p).second)
	    return;
	seeds.emplace(i,shell.seed(p));
	for (int j = 0; j < p.count; ++j) {
	    int id = shell.edges.at(key(p.id[j],p.id[p.next(j)])).joint;
	    if (id >= 0)
		affected.insert(id);
	}
    }

    void change(Edge &edge, int end, const Vec &delta)
    {
	const auto &j = shell.joints[edge.joint];
	touch(j.a.panel);
	touch(j.b.panel);
	original.emplace(&edge,edge);
	edge.offset[end] += delta;
    }

    Edge &edge_at(const Joint &j)
    {
	const auto &p = shell.panels[j.a.panel];
	return shell.edges.at(key(p.id[j.a.side],p.id[p.next(j.a.side)]));
    }

    bool handles(int v, int left, int right, const Vec &gap, double ratio)
    {
	Edge &a = shell.edges.at(key(v,left)), &b = shell.edges.at(key(v,right));
	Vec x,y;
	if (!correction(gap,ratio,shell.guard,a.smooth,b.smooth,x,y))
	    return false;
	if (x.Length() > 0)
	    change(a,v>left,x);
	if (y.Length() > 0)
	    change(b,v>right,y);
	return true;
    }

    // Propagate changed handles through all incident patches, including
    // a triangle whose changed edge runs along its oblique trim.
    void propagate()
    {
	for (const auto &entry : seeds) {
	    Panel &p = shell.panels[entry.first];
	    auto net = shell.seed(p);
	    if (p.count == 3) {
		p.net = net;
		const double lift = p.lift;
		p.lift = 0;
		move(p,&lift,1);
	    } else {
		for (int i = 1; i < degree; ++i)
		    for (int j = 1; j < degree; ++j) {
			const int k = order*j+i;
			net[k] += p.net[k]-entry.second[k];
		    }
		p.net = net;
	    }
	}
    }

    bool project(const Joint &j, bool adjust)
    {
	auto &a = shell.panels[j.a.panel], &b = shell.panels[j.b.panel];
	const double ratio = edge_at(j).ratio;
	for (int k = 0; k <= degree; ++k) {
	    auto &l = row_point(a,j.a.side,k,1);
	    auto &r = row_point(b,j.b.side,degree-k,1);
	    const auto &m = row_point(a,j.a.side,k,0);
	    const bool free_row = adjust && k && k < degree;
	    Vec x,y;
	    if (!correction(ratio*(l-m)+(r-m),ratio,shell.guard,
			free_row && a.count == 4,free_row && b.count == 4,x,y))
		return false;
	    if (free_row) {
		l += x;
		r += y;
	    }
	}
	return true;
    }

    bool check(double before, double peak)
    {
	for (const auto &entry : previous) {
	    auto &p = shell.panels[entry.first];
	    if (!shell.certify(p) || p.bound > bound ||
		    !on_fit::bicubic_regular(surface(p.net),axes[entry.first]))
		return false;
	}
	double after = 0, worst = 0;
	for (int id : affected) {
	    const auto &j = shell.joints[id];
	    const auto &a = shell.panels[j.a.panel], &b = shell.panels[j.b.panel];
	    const int k = j.a.side;
	    const auto &e = shell.edges.at(key(a.id[k],a.id[a.next(k)]));
	    if ((e.ratio > 0 && !project(j,false)) || !shell.compatible(a,k,b,j.b.side))
		return false;
	    after += energy(shell.panels,j,&worst);
	    // Neither the peak nor the sum of squared angles can fall
	    // as the remaining joins are checked.
	    if (!(worst <= peak+ON_SQRT_EPSILON && after <= before+ON_EPSILON))
		return false;
	}
	return true;
    }

    // Couple the two inner rows with opposite displacements. This
    // preserves the derivative ratio while refitting tangent planes
    // along all other affected joins. Earlier cuts remain locked.
    bool refit(double before, double peak)
    {
	std::map<int,std::array<Motion,4>> vars;
	int columns = 0;
	for (const auto &entry : previous) {
	    const auto &p = shell.panels[entry.first];
	    auto &v = vars[entry.first];
	    for (int k = 0; k < p.vars(); ++k)
		v[k] = {columns++,p.axis};
	    // Freeze a mixed derivative where two projections
	    // meet. It belongs to both constraints.
	    std::array<bool,4> paired{};
	    for (int s = 0; s < p.count; ++s) {
		const auto &edge = shell.edges.at(key(p.id[s],p.id[p.next(s)]));
		if (!(edge.ratio > 0))
		    continue;
		if (p.count == 3)
		    v[0].column = -1;
		else {
		    for (int k = 0; k < 2; ++k) {
			const int corner = corners_ccw[(s+k)%4];
			if (paired[corner] || !proposed.count(edge.joint))
			    v[corner].column = -1;
			paired[corner] = true;
		    }
		}
	    }
	}
	for (int id : proposed) {
	    const auto &j = shell.joints[id];
	    for (int k = 0; k < 2; ++k) {
		auto &a = vars[j.a.panel][corners_ccw[(j.a.side+k)%4]];
		auto &b = vars[j.b.panel][corners_ccw[(j.b.side+1-k)%4]];
		if (shell.panels[j.a.panel].count == 3 || shell.panels[j.b.panel].count == 3 ||
			a.column < 0 || b.column < 0) {
		    a.column = b.column = -1;
		    continue;
		}
		a.axis = (a.axis+b.axis)*0.5;
		b = {a.column,-edge_at(j).ratio*a.axis};
	    }
	}
	std::vector<Equation> rows;
	for (int id : affected) {
	    if (proposed.count(id))
		continue;
	    equations(shell.panels,shell.joints[id],rows,[&](int i, int k) {
		const auto it = vars.find(i);
		return it == vars.end() ? Motion{} : it->second[k];
	    });
	}
	const auto delta = solve(rows,columns);
	for (const auto &entry : vars) {
	    auto &p = shell.panels[entry.first];
	    const auto &v = entry.second;
	    if (p.count == 3) {
		if (v[0].column < 0)
		    continue;
		move(p,&delta[v[0].column],1);
		continue;
	    }
	    for (int k = 0; k < 4; ++k)
		if (v[k].column >= 0)
		    p.net[order*(1+k/2)+1+k%2] += delta[v[k].column]*v[k].axis;
	}
	return check(before,peak);
    }

    bool prepare(const KnotLine &line)
    {
	std::set<int> visited;
	for (const auto &s : line.segments) {
	    const int id = s.joint;
	    const auto &j = shell.joints[id];
	    auto &e = edge_at(j);
	    original.emplace(&e,e);
	    proposed.insert(id);
	    e.ratio = s.reverse ? 1/line.ratio : line.ratio;
	    auto &a = shell.panels[j.a.panel], &b = shell.panels[j.b.panel];
	    const int x = j.a.side, y = j.b.side;
	    touch(j.a.panel);
	    touch(j.b.panel);
	    for (int k : {0,1}) {
		const Endpoint end(a,x,b,y,k);
		const int v = end.vertex;
		if (!visited.insert(v).second)
		    continue;
		// A diagonal trim contributes a fixed tangent to
		// the derivative of the triangular support.
		const auto gap = e.ratio*(row_point(a,x,k*degree,1)-shell.points[v])+
		    (row_point(b,y,(1-k)*degree,1)-shell.points[v]);
		if (!handles(v,end.left,end.right,gap,e.ratio))
		    return false;
	    }
	}
	return true;
    }

    bool attempt(const KnotLine *first, const KnotLine *last, bool cross)
    {
	for (auto line = first; line != last; ++line)
	    if (!prepare(*line))
		return false;
	// A transverse edit may propagate into either side of a rail.
	// Keep both solved nets, including their one-sided derivatives.
	for (const auto &entry : previous)
	    if (entry.second.fixed_rail)
		return false;
	double before = 0, peak = 0;
	for (int id : affected)
	    before += energy(shell.panels,shell.joints[id],&peak);
	propagate();
	// Apply each tensor projection to all rows before crossing
	// it with the other direction. Check the whole system again
	// after both sweeps, including previously locked joins.
	for (auto line = first; line != last; ++line)
	    for (const auto &s : line->segments)
		if (!project(shell.joints[s.joint],true))
		    return false;
	// Where a new row crosses a locked column, reproject both
	// sides of that column at the original ratio. Limit this
	// correction to panels already covered by the trial.
	for (int id : affected) {
	    const auto &j = shell.joints[id];
	    if (cross && !proposed.count(id) && edge_at(j).ratio > 0 &&
		    previous.count(j.a.panel) && previous.count(j.b.panel) &&
		    !project(j,true))
		return false;
	}
	accepted = check(before,peak) || refit(before,peak);
	return accepted;
    }
};


// The ratio of RMS transverse handle lengths minimizes the squared
// mismatch summed over the whole line in log-symmetric form:
// sum |sqrt(r)*left + right/sqrt(r)|^2. Use the same r in every
// row so the result remains a tensor product.
double
spacing(Shell &shell, const KnotLine &line)
{
    double left = 0, right = 0;
    for (const auto &s : line.segments) {
	const auto &j = shell.joints[s.joint];
	const Side x = s.reverse ? j.b : j.a, y = s.reverse ? j.a : j.b;
	auto &a = shell.panels[x.panel], &b = shell.panels[y.panel];
	for (int k = 0; k <= degree; ++k) {
	    const auto l = row_point(a,x.side,k,1)-row_point(a,x.side,k,0);
	    const auto r = row_point(b,y.side,degree-k,1)-row_point(b,y.side,degree-k,0);
	    if (k == 0 || k == degree) {
		const Endpoint end(a,x.side,b,y.side,k/degree);
		// Two fixed handles determine the only possible ratio.
		// Any conflicting endpoint will fail the projection.
		if (!shell.edges.at(key(end.vertex,end.left)).smooth &&
			!shell.edges.at(key(end.vertex,end.right)).smooth &&
			l.Length() > shell.guard && r.Length() > shell.guard)
		    return r.Length()/l.Length();
	    }
	    left += l*l;
	    right += r*r;
	}
    }
    return left > 0 && right > 0 ? std::sqrt(right/left) : 1;
}


void
reduce_lines(Shell &shell, std::vector<Region> &regions, double bound, brep_anchor_knots knots, brep_anchor_result &report)
{
    // Keep the original triangle envelopes and shell maximum. A
    // proposal cannot buy extra displacement by changing a tangent.
    if (!shell.lofts)
	for (auto &item : shell.edges)
	    item.second.original_bend = item.second.bend();
    std::vector<Vec> axes(shell.panels.size());
    for (const auto &r : regions)
	for (const auto &c : r.cells)
	    axes[c.panel] = r.projection(c);

    // Keep the uniform solution as a floor. Only revisit unresolved
    // lines after all neighboring regions have locked their joins.
    std::vector<std::vector<KnotLine>> pending(regions.size());
    for (size_t n = 0; n < regions.size(); ++n) {
	auto &r = regions[n];
	for (int d : {0,1}) {
	    const int spans = r.length(d), length = r.length(1-d);
	    for (int k = 1; k < spans; ++k) {
		KnotLine line;
		line.location = {d,k};
		for (int i = 0; i < length; ++i) {
		    const int at = d ? (k-1)*r.width+i : i*r.width+k-1;
		    const auto &c = r.cells[at];
		    const auto &p = shell.panels[c.panel];
		    const auto &q = shell.panels[r.cells[at+(d ? r.width : 1)].panel];
		    if (p.count == 3 && q.count == 3)
			break;
		    const int slot = c.local(1+d);
		    const int side = p.count == 3 && slot == 3 ? 2 : slot;
		    const int id = shell.edges.at(key(p.id[side],p.id[p.next(side)])).joint;
		    // A single protected rail fixes the entire knot line.
		    if (id < 0)
			break;
		    line.segments.push_back({id,shell.joints[id].a.panel != c.panel});
		}
		if (int(line.segments.size()) != length)
		    continue;
		KnotTrial trial(shell,bound,axes);
		if (trial.attempt(&line,&line+1,false))
		    r.cuts.emplace(line.location,1);
		else if (knots == brep_anchor_knots::adaptive)
		    pending[n].push_back(std::move(line));
	    }
	}
    }

    for (size_t n = 0; n < regions.size(); ++n) {
	auto &lines = pending[n];
	if (lines.empty())
	    continue;
	auto &r = regions[n];
	const size_t initial = r.cuts.size();
	// Try all remaining rows and columns together. Bisect failed
	// batches so one blocked endpoint cannot veto a whole region.
	auto batch = [&](auto &&self, size_t begin, size_t end) -> void {
	    for (size_t i = begin; i < end; ++i)
		lines[i].ratio = spacing(shell,lines[i]);
	    // Backtrack in log space toward uniform spacing. A
	    // reversal of the axis then gives the reciprocal step.
	    constexpr int attempts = 4;
	    for (int step = 0; step < attempts; ++step) {
		for (size_t i = begin; i < end; ++i)
		    r.cuts.emplace(lines[i].location,lines[i].ratio);
		KnotTrial trial(shell,bound,axes);
		if (r.parameterize() && trial.attempt(lines.data()+begin,lines.data()+end,true)) {
		    if (end-begin > 1)
			report.simultaneous += end-begin;
		    return;
		}
		for (size_t i = begin; i < end; ++i) {
		    r.cuts.erase(lines[i].location);
		    lines[i].ratio = std::sqrt(lines[i].ratio);
		}
	    }
	    if (end-begin > 1) {
		const size_t mid = begin+(end-begin)/2;
		self(self,begin,mid);
		self(self,mid,end);
	    }
	};
	batch(batch,0,lines.size());
	if (r.cuts.size() > initial && std::any_of(r.cuts.begin(),r.cuts.end(),
		    [](const auto &item) { return !EQUAL(item.second,1.0); }))
	    ++report.reparameterized;
    }
}


bool
Shell::assemble(ON_Brep &b, double tol, bool consolidate, brep_anchor_knots knots, brep_anchor_result &report)
{
    const bool remove_knots = knots != brep_anchor_knots::keep;
    // Interior grid nodes interpolate their source vertices exactly.
    // Only rim nodes need topological vertices in the output B-Rep.
    std::vector<int> vertices(points.size(),-1);
    std::map<Key,int> index;
    std::vector<bool> used(panels.size());
    // Prefer constrained seeds. Starting with the interior of a grid
    // can leave isolated triangles along its boundary.
    std::vector<int> seeds(panels.size());
    std::iota(seeds.begin(),seeds.end(),0);
    if (consolidate) {
	auto neighbors = [&](int i) {
	    return std::count_if(across[i].begin(),across[i].end(),[](Side s) { return s.panel >= 0; });
	};
	std::stable_sort(seeds.begin(),seeds.end(),[&](int i, int j) { return neighbors(i) < neighbors(j); });
    }
    std::vector<Region> regions;
    if (lofts) {
	loft_regions(*this,used,regions,report);
	// Fix the rail tangents before solving the remaining smooth joins.
	if (regions.empty() || !fit_joints(*this,report))
	    return false;
    }
    for (int seed : seeds) {
	if (used[seed])
	    continue;
	used[seed] = true;
	Region region(*this,seed);
	if (consolidate) {
	    bool changed;
	    do {
		changed = false;
		for (int d = 0; d < 4; ++d)
		    if (region.grow(d,used))
			changed = true;
	    } while (changed);
	}
	regions.push_back(std::move(region));
    }
    for (const auto &region : regions) {
	if (region.cells.size() > 1) {
	    ++report.groups;
	    report.removed += region.cells.size()-1;
	    report.largest = std::max(report.largest,region.cells.size());
	    report.interior += (region.width-1)*(region.height-1);
	}
    }
    report.rms_reduced = report.rms_after;
    double bound = 0;
    for (const auto &p : panels)
	bound = std::max(bound,p.bound);
    if (remove_knots)
	reduce_lines(*this,regions,bound,knots,report);

    for (auto &region : regions) {
	if (!region.parameterize())
	    return false;
	struct Corner {
	    int id;
	    ON_2dPoint uv;
	};
	std::vector<Corner> rim;
	if (lofts) {
	    auto &source = report.face_sources.emplace_back();
	    for (const auto &c : region.cells) {
		const auto &p = panels[c.panel];
		source.push_back({p.id[0],p.id[1],p.id[2]});
		if (p.count == 4)
		    source.push_back({p.id[0],p.id[2],p.id[3]});
	    }
	}
	for (int side = 0; side < 4; ++side) {
	    for (int k = 0; k < region.length(side); ++k) {
		const int at = region.index(side,k);
		const auto &c = region.cells[at];
		const int id = c.vertex(panels[c.panel],side);
		if (id < 0)
		    continue;
		const int uv = corners_ccw[side];
		rim.push_back({id,ON_2dPoint(region.parameters[0][at%region.width+(uv&1)],
			    region.parameters[1][at/region.width+(uv>>1)])});
		if (vertices[id] < 0) {
		    vertices[id] = b.NewVertex(points[id],tol).m_vertex_index;
		    if (lofts)
			report.vertex_source.push_back(id);
		}
	    }
	}
	auto s = std::make_unique<ON_NurbsSurface>();
	if (!region.pack(*s))
	    return false;
	if (remove_knots && region.cells.size() > 1) {
	    ON_NurbsSurface small, full;
	    if (on_fit::compact_anchored_grid(*s,std::min(guard,tol),region.protected_u,small,full)) {
		// Recheck the actual representation, including the
		// combined effect of crossing knot removals.
		for (const auto &item : region.cuts) {
		    const auto &cut = item.first;
		    int copies = 0;
		    for (int k = 0; k < small.KnotCount(cut.first); ++k)
			if (EQUAL(small.Knot(cut.first,k),region.parameters[cut.first][cut.second]))
			    ++copies;
		    if (copies >= degree)
			return false;
		}
		for (size_t k = 0; k < region.cells.size(); ++k) {
		    const auto &c = region.cells[k];
		    auto &p = panels[c.panel];
		    const int x = degree*(int(k)%region.width), y = degree*(int(k)/region.width);
		    for (int u = 0; u < order; ++u)
			for (int v = 0; v < order; ++v)
			    if (!full.GetCV(x+u,y+v,p.net[c.index(u,v)]))
				return false;
		    if (!certify(p) || p.bound > bound+guard)
			return false;
		}
		for (int d : {0,1})
		    report.knots_removed += s->KnotCount(d)-small.KnotCount(d);
		report.controls_removed += s->CVCount(0)*s->CVCount(1)-small.CVCount(0)*small.CVCount(1);
		*s = std::move(small);
	    } else if (!region.cuts.empty()) {
		return false;
	    }
	    for (const auto &c : region.cells)
		if (!on_fit::bicubic_regular(surface(panels[c.panel].net),region.projection(c)))
		    return false;
	}
	auto &face = b.NewFace(b.AddSurface(s.release()));
	auto &loop = b.NewLoop(ON_BrepLoop::outer,face);
	for (size_t j = 0; j < rim.size(); ++j) {
	    const auto &a = rim[j], &z = rim[(j+1)%rim.size()];
	    const Key id = key(a.id,z.id);
	    auto it = index.emplace(id,b.m_E.Count());
	    if (it.second) {
		const Curve cp = curve(id.first,id.second);
		auto *c = new ON_NurbsCurve(3,false,order,order);
		c->MakeClampedUniformKnotVector(1);
		for (int h = 0; h < order; ++h)
		    c->SetCV(h,cp[h]);
		int ci = b.AddEdgeCurve(c);
		b.NewEdge(b.m_V[vertices[id.first]],b.m_V[vertices[id.second]],ci,nullptr,tol);
	    }
	    int ti = b.AddTrimCurve(new ON_LineCurve(a.uv,z.uv));
	    auto &trim = b.NewTrim(b.m_E[it.first->second],a.id != id.first,loop,ti);
	    trim.m_tolerance[0] = trim.m_tolerance[1] = tol;
	}
    }
    if (remove_knots && !joints.empty()) {
	double sum = 0;
	for (const auto &j : joints) {
	    if (!compatible(panels[j.a.panel],j.a.side,panels[j.b.panel],j.b.side))
		return false;
	    sum += energy(panels,j);
	}
	report.rms_reduced = RAD2DEG*std::sqrt(sum/joints.size());
	if (!(report.rms_reduced <= report.rms_after+RAD2DEG*ON_SQRT_EPSILON))
	    return false;
    }
    b.SetTrimTypeFlags();
    b.SetTrimIsoFlags();
    b.SetTrimBoundingBoxes(false);
    bool oriented = false, open = false;
    return brep_set_edge_endpoint_tolerances(b,tol) && b.IsValid() &&
	b.IsManifold(&oriented,&open) && oriented;
}


bool
valid_input(const std::vector<Point> &points, const std::vector<Tri> &triangles,
	double limit, double crease, double &guard)
{
    const size_t max_index = std::numeric_limits<int>::max();
    if (points.empty() || points.size() > max_index || triangles.empty() ||
	    triangles.size() > max_index/4 || !ON_IsValid(limit) ||
	    !(crease >= 0 && crease <= 90))
	return false;
    double scale = 0;
    for (const auto &p : points) {
	if (!p.IsValid())
	    return false;
	scale = std::max(scale,p.MaximumCoordinate());
    }
    guard = on_fit::projection_roundoff*scale;
    return limit > guard;
}

} // namespace


bool
brep_fit_regions(const std::vector<ON_3dPoint> &points, const std::vector<std::array<int,3>> &triangles,
	double limit, double vertex_limit, double crease, std::vector<brep_surface_region> &out,
	brep_region_joints *joints)
{
    double guard;
    if (!valid_input(points,triangles,limit,crease,guard) || !(crease > 0) ||
	    !(vertex_limit >= 0 && vertex_limit <= limit))
	return false;
    // Use the same normal fans, sharp edge classification and
    // curvature estimates as the interpolating construction.
    Shell shell(points,triangles,limit,guard);
    if (!shell.prepare(crease))
	return false;
    std::vector<on_fit::RegionTriangle> mesh(triangles.size());
    for (size_t i = 0; i < mesh.size(); ++i) {
	auto &t = mesh[i];
	t.vertex = triangles[i];
	t.normal = shell.normals[i];
	for (int k = 0; k < 3; ++k) {
	    const auto &e = shell.edges.at(key(t.vertex[k],t.vertex[(k+1)%3]));
	    t.neighbor[k] = !e.smooth ? -1 : (e.first/3 == int(i) ? e.second : e.first)/3;
	    const int reversed = t.vertex[k] > t.vertex[(k+1)%3];
	    t.offsets[k] = {e.offset[reversed],e.offset[1-reversed]};
	    t.bend = std::max(t.bend,e.bend());
	}
    }
    return on_fit::grow_regions(points,mesh,limit,vertex_limit,crease,guard,out,joints);
}


bool
brep_fit_anchored(ON_Brep &out, const std::vector<ON_3dPoint> &points,
	const std::vector<std::array<int,3>> &triangles, double limit,
	double crease, double tolerance, brep_anchor_result &result, bool consolidate, brep_anchor_knots knots, bool lofts,
	const std::vector<Vec> &directions)
{
    result = {};
    double guard;
    if ((lofts && !consolidate) || !ON_IsValid(tolerance) || !(tolerance > 0) ||
	    !valid_input(points,triangles,limit,crease,guard))
	return false;
    Shell shell(points,triangles,limit,guard);
    shell.lofts = lofts;
    if (!directions.empty()) {
	if (!lofts || directions.size() != points.size())
	    return false;
	for (const auto &v : directions)
	    if (!v.IsValid() || !(v.LengthSquared() <= 1+ON_SQRT_EPSILON))
		return false;
	shell.directions = &directions;
    }
    brep_anchor_result report;
    ON_Brep b;
    if (!shell.prepare(crease) || !shell.layout(report))
	return false;
    map_joints(shell,report);
    if (!lofts && !fit_joints(shell,report))
	return false;
    auto finish = [&](const Shell &fit, brep_anchor_result &stats) {
	for (const auto &p : fit.panels)
	    stats.bound = std::max(stats.bound,p.bound);
	out = b;
	result = std::move(stats);
	return true;
    };
    // A failed tensor conversion or shell-wide check must not
    // discard a valid uniform reduction. Retry from the original
    // joint fit, including its unmodified shared curves.
    if (consolidate && knots != brep_anchor_knots::keep) {
	for (auto mode : {brep_anchor_knots::adaptive,brep_anchor_knots::uniform}) {
	    if (mode == brep_anchor_knots::adaptive && mode != knots)
		continue;
	    Shell trial(shell);
	    auto stats = report;
	    if (trial.assemble(b,tolerance,true,mode,stats))
		return finish(trial,stats);
	    b.Destroy();
	}
    }
    return shell.assemble(b,tolerance,consolidate,brep_anchor_knots::keep,report) && finish(shell,report);
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
