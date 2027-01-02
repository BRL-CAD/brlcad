/*                   S P H E R I C A L _ F I T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
/** @file spherical_fit.cpp
 *
 * Progressive genus-zero correspondence followed by adaptive
 * tensor-product fitting. Related constructions are described by
 * Praun and Hoppe, "Spherical parametrization and remeshing" (2003)
 * and Eck and Hoppe, "Automatic reconstruction of B-spline surfaces
 * of arbitrary topological type" (1996). Here the chart domain is
 * a Cobb sphere. Local junctions use split B-Rep trims on ordinary
 * clamped NURBS surfaces. They guarantee positional agreement only.
 */
#include "common.h"
#include "brep/refine.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <utility>
#include <vector>

#include "./refine_internal.h"
#include <Eigen/LU>
#include <Eigen/SparseCholesky>

namespace {
using P = ON_3dPoint;
using V = ON_3dVector;
using Tri = std::array<int,3>;
using Faces = std::vector<Tri>;
using Map = std::vector<V>;
using Key = std::pair<int,int>;
constexpr double floor_det = 64*std::numeric_limits<double>::epsilon();

V
cross(const V &a, const V &b)
{
    return ON_CrossProduct(a,b);
}

double
det(const V &a, const V &b, const V &c)
{
    return a*cross(b-a,c-a);
}

// Positive triangles rule out local inversions. The signed area
// also detects multiply covered spheres at branched vertices.
bool
covers_once(const Faces &faces, const Map &q)
{
    double sum = 0;
    for (const auto &t : faces) {
	const V &a = q[t[0]], &b = q[t[1]], &c = q[t[2]];
	const double d = det(a,b,c);
	if (!(d > floor_det))
	    return false;
	sum += 2*std::atan2(d,1+a*b+b*c+c*a);
    }
    return std::abs(sum-4*ON_PI) <= floor_det*faces.size()*4*ON_PI;
}

struct Level {
    Faces faces;
    std::vector<Key> splits;
};

// Independent contractions. The two common neighbors must be
// precisely the opposite vertices of the two incident triangles.
// Separating the contracted edges keeps splits in a level independent.
bool
reduce(const std::vector<P> &p, Level &level, Faces &next)
{
    std::vector<std::set<int>> ring(p.size());
    std::vector<std::pair<double,Key>> edges;
    for (const auto &t : level.faces)
	for (int i = 0; i < 3; ++i) {
	    const int a = t[i], b = t[(i+1)%3];
	    ring[a].insert(b);
	    if (a < b)
		edges.push_back({p[a].DistanceTo(p[b]),{a,b}});
	}
    std::sort(edges.begin(),edges.end());
    std::vector<bool> busy(p.size());
    std::vector<int> to(p.size());
    std::iota(to.begin(),to.end(),0);
    for (const auto &edge : edges) {
	int a = edge.second.first, b = edge.second.second;
	if (busy[a] || busy[b])
	    continue;
	if (ring[a].size() > ring[b].size())
	    std::swap(a,b);
	int common = 0;
	for (int k : ring[a])
	    if (ring[b].count(k))
		++common;
	if (common != 2)
	    continue;
	to[a] = b;
	level.splits.emplace_back(a,b);
	for (int i : {a,b})
	    for (int k : ring[i])
		busy[k] = true;
    }
    if (level.splits.empty())
	return false;
    for (auto t : level.faces) {
	for (int &i : t)
	    i = to[i];
	if (t[0] != t[1] && t[1] != t[2] && t[2] != t[0])
	    next.push_back(t);
    }
    return next.size()+2*level.splits.size() == level.faces.size();
}

struct Corner {
    int b,c;
    double ab, ac, bc, area;

    double stretch(const V &u, const V &v, const V &w) const
    {
	return ab*(u*u)+ac*(v*v)+bc*(w*w);
    }
};
using Stars = std::vector<std::vector<Corner>>;

// Cotangent weights express the squared norm of the differential.
// Coarse contractions can create collinear source triangles. Use
// an equilateral reference for these temporary cells.
Stars
reference(const std::vector<P> &p, const Faces &faces, bool coarse)
{
    Stars stars(p.size());
    double total = 0;
    for (const auto &t : faces) {
	const V u = p[t[1]]-p[t[0]], v = p[t[2]]-p[t[0]];
	double area = cross(u,v).Length();
	std::array<double,3> cot;
	if (coarse && area < std::max(u*u,v*v)*0.1) {
	    area = std::max(u*u,v*v)*0.1;
	    cot.fill(1/std::sqrt(3.0));
	} else {
	    for (int j = 0; j < 3; ++j)
		cot[j] = ((p[t[(j+1)%3]]-p[t[j]])*(p[t[(j+2)%3]]-p[t[j]]))/area;
	}
	total += area;
	for (int j = 0; j < 3; ++j) {
	    const int b = (j+1)%3, c = (j+2)%3;
	    stars[t[j]].push_back({t[b],t[c],cot[c],cot[b],cot[j],area});
	}
    }
    for (auto &star : stars)
	for (auto &h : star)
	    h.area *= 8*ON_PI/total;
    return stars;
}

bool
split(const Stars &stars, const Key &pair, Map &q)
{
    const auto &star = stars[pair.first];
    const V &a = q[pair.second];
    V direction = V::ZeroVector;
    double step = 1;
    for (const auto &h : star) {
	if (h.b != pair.second && h.c != pair.second)
	    continue;
	V inward = cross(q[h.b],q[h.c]);
	if (!inward.Unitize())
	    return false;
	direction += inward;
	step = std::min(step,(q[h.b]-q[h.c]).Length());
    }
    if (!direction.Unitize())
	return false;
    // A straight line in the tangent plane has a monotone
    // half-space test against every side of the spherical link.
    for (const auto &h : star) {
	if (h.b == pair.second || h.c == pair.second)
	    continue;
	const double slope = direction*cross(q[h.b],q[h.c]);
	if (slope < 0)
	    step = std::min(step,det(a,q[h.b],q[h.c])/(-slope));
    }
    V x = a+0.5*step*direction;
    if (!x.Unitize())
	return false;
    q[pair.first] = x;
    return true;
}

// Symmetric stretch plus a penalty for expanding or contracting
// area. The singular term keeps a vertex inside its spherical link.
double
energy(const std::vector<Corner> &star, const V &x, const Map &q, V *grad, bool local = false)
{
    double value = 0;
    constexpr double balance = 1; // equal weights for shape and area
    for (const auto &h : star) {
	const V &b = q[h.b], &c = q[h.c];
	const V u = x-b, v = x-c, w = b-c;
	const double d = det(x,b,c);
	if (!(d > floor_det))
	    return std::numeric_limits<double>::infinity();
	const double t = h.stretch(u,v,w);
	const double r = h.area/d;
	// t/d approximates the singular value ratio plus its
	// reciprocal. Penalize excess over the isotropic minimum
	// quadratically only after establishing a valid embedding.
	const double excess = local ? std::max(0.0,t/d-2) : 0;
	const double scale = 1+0.5*excess;
	value += t*r+0.25*excess*excess*h.area+balance*(d+h.area*r);
	if (grad)
	    *grad += scale*2*r*(h.ab*u+h.ac*v)+(balance*(1-r*r)-scale*t*r/d)*cross(b,c);
    }
    return value;
}

// Signed dominant axes label the six Cobb charts independently
// of face order. Only membership matters for the local solve.
unsigned
sector(const V &x)
{
    const int axis = x.MaximumCoordinateIndex();
    return 1u << (2*axis+int(x[axis]>0));
}

void
relax(const Stars &stars, Map &q, int passes, const std::vector<unsigned> &regions = {})
{
    const bool local = !regions.empty();
    for (int pass = 0; pass < passes; ++pass) {
	bool moved = false;
	for (size_t i = 0; i < q.size(); ++i) {
	    const size_t id = (pass%2) ? q.size()-1-i : i;
	    const auto &star = stars[id];
	    if (star.empty() || (local && !regions[id]))
		continue;
	    V &x = q[id];
	    V grad = V::ZeroVector;
	    const double old = energy(star,x,q,&grad,local);
	    grad -= (grad*x)*x;
	    if (!grad.Unitize())
		continue;
	    double step = (q[star.front().b]-x).Length();
	    for (const auto &h : star) {
		const double slope = grad*cross(q[h.b],q[h.c]);
		if (slope > 0)
		    step = std::min(step,det(x,q[h.b],q[h.c])/slope);
	    }
	    for (int back = 0; back < 16; ++back) {
		step *= 0.5;
		V trial = x-step*grad;
		if (trial.Unitize() && (!local || (sector(trial) & regions[id])) &&
			energy(star,trial,q,nullptr,local) < old) {
		    moved = true;
		    x = trial;
		    break;
		}
	    }
	}
	if (!moved)
	    break;
    }
}

// Precondition the descent by the mesh Laplacian so a compressed
// appendage can move as a whole. The local barrier still controls
// each individual step, including the faces around the attachment.
void
balance_map(const Stars &stars, Map &q, int passes)
{
    using Matrix = Eigen::MatrixXd;
    using Sparse = Eigen::SparseMatrix<double>;
    std::vector<int> active, index(q.size());
    for (size_t i = 0; i < q.size(); ++i)
	if (!stars[i].empty()) {
	    index[i] = int(active.size());
	    active.push_back(int(i));
	}
    const int count = int(active.size());
    std::vector<Eigen::Triplet<double>> terms;
    for (int i = 0; i < count; ++i) {
	const int a = active[i];
	// Remove the constant nullspace while keeping long-range motion.
	double diagonal = 1.0/count;
	for (const auto &h : stars[a]) {
	    diagonal += 1;
	    terms.emplace_back(i,index[h.b],-1);
	}
	terms.emplace_back(i,i,diagonal);
    }
    Sparse lap(count,count);
    lap.setFromTriplets(terms.begin(),terms.end());
    Eigen::SimplicialLDLT<Sparse> solver(lap);
    // Local smoothing is still possible if preconditioning fails.
    if (solver.info() != Eigen::Success)
	return;
    auto evaluate = [&](const Map &pos, Matrix *g) {
	double sum = 0;
	for (int i = 0; i < count; ++i) {
	    int a = active[i];
	    V v = V::ZeroVector;
	    const double e = energy(stars[a],pos[a],pos,g?&v:nullptr);
	    if (!std::isfinite(e))
		return e;
	    sum += e;
	    if (g) {
		v -= (v*pos[a])*pos[a];
		g->row(i) << v.x,v.y,v.z;
	    }
	}
	return sum/3;
    };
    struct Step {
	Matrix s,y;
	double rho;
    };
    // Short L-BFGS history, with Armijo backtracking. A failed
    // line search leaves the last orientation-preserving iterate.
    constexpr size_t memory = 8;
    constexpr double armijo = 0.001;
    constexpr double min_step = 1.e-14;
    std::vector<Step> history;
    Matrix g(count,3), x(count,3);
    for (int i = 0; i < count; ++i) {
	const V &v = q[active[i]];
	x.row(i) << v.x,v.y,v.z;
    }
    double val = evaluate(q,&g);
    if (!std::isfinite(val))
	return;
    Map trial = q;
    auto dot = [](const Matrix &a, const Matrix &b) { return (a.array()*b.array()).sum(); };
    for (int pass=0; pass<passes; ++pass) {
	Matrix d = g;
	std::array<double,memory> alpha{};
	for (size_t i = history.size(); i-- > 0;) {
	    auto &h = history[i];
	    alpha[i] = h.rho*dot(h.s,d);
	    d -= alpha[i]*h.y;
	}
	d = solver.solve(d).eval();
	for (size_t i = 0; i < history.size(); ++i) {
	    auto &h = history[i];
	    d += (alpha[i]-h.rho*dot(h.y,d))*h.s;
	}
	double slope = dot(d,g);
	if (!(slope > 0))
	    return;
	double step = 1;
	Matrix y(count,3);
	for (;;) {
	    y = x-step*d;
	    y.rowwise().normalize();
	    for (int i = 0; i < count; ++i)
		trial[active[i]] = V(y(i,0),y(i,1),y(i,2));
	    const double e = evaluate(trial,nullptr);
	    if (e < val-armijo*step*slope)
		break;
	    step *= 0.5;
	    if (step < min_step)
		return;
	}
	q.swap(trial);
	Matrix prev = g;
	val = evaluate(q,&g);
	Step h{y-x,g-prev,0};
	x.swap(y);
	double curv = dot(h.s,h.y);
	if (curv > 0) {
	    h.rho = 1/curv;
	    if (history.size() == memory)
		history.erase(history.begin());
	    history.push_back(std::move(h));
	}
    }
}

bool
embed(const std::vector<P> &p, const Faces &faces, Map &q)
{
    std::vector<Level> levels;
    Faces current = faces;
    while (current.size() > 4) {
	levels.emplace_back();
	auto &level = levels.back();
	level.faces.swap(current);
	if (!reduce(p,level,current))
	    return false;
    }
    if (current.size() != 4)
	return false;
    const auto &tri = current[0];
    q.assign(p.size(),V::ZeroVector);
    const double r = 1/std::sqrt(3.0);
    for (const auto &t : current)
	for (int i : t)
	    q[i] = V(-r,-r,r);
    q[tri[0]] = V(r,r,r);
    q[tri[1]] = V(-r,r,-r);
    q[tri[2]] = V(r,-r,-r);
    if (det(q[tri[0]],q[tri[1]],q[tri[2]]) < 0)
	std::swap(q[tri[1]],q[tri[2]]);
    while (!levels.empty()) {
	const auto &level = levels.back();
	auto stars = reference(p,level.faces,levels.size()>1);
	for (const auto &pair : level.splits)
	    if (!split(stars,pair,q))
		return false;
	if (!covers_once(level.faces,q))
	    return false;
	// Smooth locally on either side of a limited-memory BFGS
	// pass. Spend most iterations on the final reference metric.
	constexpr int sweeps = 6, coarse_steps = 18, fine_steps = 120;
	relax(stars,q,sweeps);
	balance_map(stars,q,levels.size()>1 ? coarse_steps : fine_steps);
	relax(stars,q,sweeps);
	levels.pop_back();
    }
    return covers_once(faces,q);
}
using UV = ON_2dPoint;
constexpr int axes = 3;
constexpr int charts = 2*axes;

// A slightly elongated triangle should not disturb a good chart.
// The stretch measure estimates the ratio plus its reciprocal.
bool
stretched(const Corner &h, const V &a, const Map &q)
{
    constexpr double ratio = 2;
    const V &b = q[h.b], &c = q[h.c];
    return h.stretch(a-b,a-c,b-c) > (ratio+1/ratio)*det(a,b,c);
}

// First solve the interiors, keeping complete seam triangles fixed.
// Then open only stretched two-chart interfaces. The outer rings
// absorb displacement but cannot change chart. Three-chart junctions
// stay pinned, and a vertex can never jump to an unrelated chart.
void
improve_map(const std::vector<P> &p, const Faces &faces, const Map &base,
	Map &interior, Map &seams)
{
    const auto stars = reference(p,faces,false);
    std::vector<unsigned> incident(base.size()), allowed(base.size());
    unsigned active = 0;
    for (size_t i = 0; i < base.size(); ++i) {
	const auto home = sector(base[i]);
	incident[i] = home;
	for (const auto &h : stars[i]) {
	    const auto neighbors = sector(base[h.b]) | sector(base[h.c]);
	    incident[i] |= neighbors;
	    if (neighbors == home && stretched(h,base[i],base))
		active |= home;
	}
    }
    for (size_t i = 0; i < base.size(); ++i)
	if (incident[i] == sector(base[i]))
	    allowed[i] = incident[i] & active;
    constexpr int interior_sweeps = 256;
    if (std::any_of(allowed.begin(),allowed.end(),[](unsigned mask){return mask != 0;})) {
	interior = base;
	relax(stars,interior,interior_sweeps,allowed);
	if (!covers_once(faces,interior))
	    interior.clear();
    }

    const Map &q = interior.empty() ? base : interior;
    std::fill(allowed.begin(),allowed.end(),0);
    std::vector<size_t> band;
    for (size_t i = 0; i < q.size(); ++i) {
	const auto home = sector(q[i]);
	const auto other = incident[i] & ~home;
	// Require a single other sector sharing an edge of the cube.
	if (!other || (other & (other-1)) || other == sector(-q[i]))
	    continue;
	for (const auto &h : stars[i]) {
	    if (sector(q[h.b]) == home && sector(q[h.c]) == home)
		continue;
	    if (stretched(h,q[i],q)) {
		allowed[i] = incident[i];
		band.push_back(i);
		break;
	    }
	}
    }
    if (band.empty())
	return;
    constexpr int rings = 2, seam_sweeps = 64;
    size_t start = 0;
    for (int ring = 0; ring < rings; ++ring) {
	const size_t end = band.size();
	for (; start < end; ++start) {
	    for (const auto &h : stars[band[start]]) {
		const int j = h.b;
		if (!allowed[j] && incident[j] == sector(q[j])) {
		    allowed[j] = incident[j];
		    band.push_back(j);
		}
	    }
	}
    }
    seams = q;
    relax(stars,seams,seam_sweeps,allowed);
    if (!covers_once(faces,seams))
	seams.clear();
}

// Uniform spans leave a central smooth region and allow
// exact restriction to either half of a side. A line can stop
// locally at a B-Rep vertex without splitting the coarser face.
constexpr int tile_degree = 3;
// Larger nets amortize the trims and T-junctions while retaining
// independent refinement over small portions of each cube face.
constexpr int spans = 16;
constexpr int subgrid = 2;
constexpr int probes = spans*spans*(1+subgrid*subgrid);
constexpr int width = spans+tile_degree;
constexpr int small_width = spans/2+tile_degree;
constexpr int last_cv = width-1;
constexpr int lattice = spans*tile_degree;
constexpr int max_depth = 20; // keep dyadic grid keys within signed int range
constexpr int grid = 1<<max_depth;
using Grid = Eigen::Matrix<double,width,width>;
using EdgeKey = std::pair<Tri,Tri>;
using Boundary = std::map<Tri,P>;

// A direction selects exactly one source triangle up to shared
// boundaries. The normalized positive cone over the three corners
// defines the inverse map by homogeneous barycentric coordinates.
struct Inverse {
    const std::vector<P> &points;
    const Faces &faces;
    const Map &q;
    ON_RTree tree;

    Inverse(const std::vector<P> &p, const Faces &f, const Map &m)
	: points(p), faces(f), q(m), tree(int(f.size())) {}

    bool build()
    {
	for (size_t i = 0; i < faces.size(); ++i) {
	    const auto &t = faces[i];
	    const V &a = q[t[0]], &b = q[t[1]], &c = q[t[2]];
	    V n = cross(b-a,c-a);
	    if (!n.Unitize() || !(a*n > 0))
		return false;
	    // Radial normalization moves every chord point at most
	    // one minus the distance to the triangle plane.
	    const double d = std::max(0.0,1-a*n)+floor_det;
	    const V pad(d,d,d);
	    ON_BoundingBox box;
	    for (int j : t)
		box.Set(P(q[j]),true);
	    if (!tree.Insert(box.m_min-pad,box.m_max+pad,int(i)))
		return false;
	}
	return true;
    }

    bool sample(const V &x, P &p, V *normal = nullptr) const
    {
	ON_SimpleArray<int> ids;
	const P query(x);
	tree.Search(query,query,ids);
	for (int i = 0; i < ids.Count(); ++i) {
	    const auto &t = faces[ids[i]];
	    const V &a = q[t[0]], &b = q[t[1]], &c = q[t[2]];
	    const double u = det(x,b,c), v = det(x,c,a), w = det(x,a,b);
	    if (std::min({u,v,w}) < -floor_det)
		continue;
	    const P &o = points[t[0]];
	    if (normal) {
		*normal = cross(points[t[1]]-o,points[t[2]]-o);
		if (!normal->Unitize())
		    return false;
	    }
	    p = o+(v*(points[t[1]]-o)+w*(points[t[2]]-o))/(u+v+w);
	    return p.IsValid();
	}
	return false;
    }
};

struct Sample {
    int face;
    UV uv;
    P target;
    V normal;
    bool vertex;
    UV approach;
};

struct Chart {
    const ON_Surface *seed;
    V center;
    Tri origin,du,dv;
    V direction(const UV &st) const { return V(seed->PointAt(st.x,st.y)); }

    bool locate(const V &dir, UV &st) const
    {
	st = UV(0.5,0.5);
	constexpr double tol = floor_det;
	for (int k = 0; k < 12; ++k) {
	    P p;
	    V u,v;
	    if (!seed->Ev1Der(st.x,st.y,p,u,v))
		return false;
	    const V d = dir-V(p);
	    if (d.Length() < tol)
		return true;
	    const V n = cross(u,v);
	    if (!(n*n > floor_det))
		return false;
	    st.x = std::clamp(st.x+cross(d,v)*n/(n*n),0.0,1.0);
	    st.y = std::clamp(st.y+cross(u,d)*n/(n*n),0.0,1.0);
	}
	return false;
    }
};

constexpr double sample_reserve = 0.2;
constexpr int max_edge_steps = 128;

// If adjacent normals span at least a right angle, a smooth fit
// has little room to turn without opposing one side. Use a denser
// stencil throughout both triangles, including their other edges.
std::vector<bool>
sharp_turns(const std::vector<P> &p, const Faces &f)
{
    std::map<Key,size_t> pending;
    Map normals(f.size());
    std::vector<bool> sharp(f.size());
    for (size_t i = 0; i < f.size(); ++i) {
	const auto &t = f[i];
	normals[i] = cross(p[t[1]]-p[t[0]],p[t[2]]-p[t[0]]);
	for (int j = 0; j < 3; ++j) {
	    auto edge = pending.emplace(std::minmax(t[j],t[(j+1)%3]),i);
	    if (edge.second)
		continue;
	    const size_t other = edge.first->second;
	    if (normals[i]*normals[other] <= 0)
		sharp[i] = sharp[other] = true;
	    pending.erase(edge.first);
	}
    }
    return sharp;
}

// Keep the original stencil and bisect long edges until the
// nearest site is within the sampling reserve in source space.
// Bound the extra work on extreme mesh-to-tolerance ratios.
int
edge_steps(double length, double limit)
{
    constexpr int base = 32;
    int steps = base;
    while (steps < max_edge_steps && length > steps*(2*sample_reserve)*limit)
	steps *= 2;
    return steps;
}

struct Atlas {
    std::array<Chart,charts> chart;
    std::vector<Sample> samples;
    bool init(const ON_Brep &seed)
    {
	if (seed.m_F.Count() != charts || !seed.IsValid() || !seed.IsSolid())
	    return false;
	for (int i = 0; i < charts; ++i) {
	    auto &c = chart[i];
	    c.seed = &seed.m_F[i];
	    P p;
	    V du,dv;
	    if (!c.seed->Ev1Der(0.5,0.5,p,du,dv))
		return false;
	    c.center = V(p);
	    const V corner = c.direction(UV(0,0));
	    const V u = c.direction(UV(1,0)), v = c.direction(UV(0,1));
	    for (int j = 0; j < 3; ++j) {
		const int sign = corner[j] > 0 ? 1 : -1;
		c.origin[j] = sign*grid*lattice;
		c.du[j] = ((u[j] > 0 ? 1 : -1)-sign)*lattice;
		c.dv[j] = ((v[j] > 0 ? 1 : -1)-sign)*lattice;
	    }
	}
	return true;
    }

    bool add(const V &dir, const P &target, const V &normal, bool vertex, const V &inside)
    {
	int face = 0;
	// On a seam choose the incident chart approached from the
	// interior of this triangle. Only break ties within roundoff.
	for (int i = 1; i < charts; ++i) {
	    const V delta = chart[i].center-chart[face].center;
	    const double score = dir*delta;
	    if (score > floor_det || (std::abs(score) <= floor_det && inside*delta > 0))
		face = i;
	}
	UV uv;
	if (!chart[face].locate(dir,uv))
	    return false;
	// Project the inward tangent into UV. At a tile corner
	// this selects the correct one-sided normal without moving
	// the position sample away from the vertex.
	P point;
	V u,v;
	if (!chart[face].seed->Ev1Der(uv.x,uv.y,point,u,v))
	    return false;
	const V n = cross(u,v), d = inside-(inside*dir)*dir;
	samples.push_back({face,uv,target,normal,vertex,UV(cross(d,v)*n,cross(u,d)*n)});
	return true;
    }

    // Subdivision preserves sample order. Check dense samples only
    // after the primary samples and the surface grid pass.
    size_t primary = 0;

    bool collect(const std::vector<P> &p,const Faces &f,const Map &q, double limit)
    {
	struct Stencil {
	    int divisions;
	    std::array<int,3> steps;
	};
	const bool dense = limit > 0;
	std::vector<Stencil> stencils;
	if (dense) {
	    primary = samples.size();
	    const auto sharp = sharp_turns(p,f);
	    stencils.resize(f.size());
	    size_t count = primary;
	    constexpr int regular_grid = 4, sharp_grid = 16;
	    for (size_t i = 0; i < f.size(); ++i) {
		const auto &t = f[i];
		auto &s = stencils[i];
		s.divisions = sharp[i] ? sharp_grid : regular_grid;
		// The primary pass already includes corners and midpoints.
		size_t extra = (s.divisions+1)*(s.divisions+2)/2-6;
		for (int j = 0; j < 3; ++j) {
		    const double length = p[t[j]].DistanceTo(p[t[(j+1)%3]]);
		    s.steps[j] = sharp[i] ? max_edge_steps : edge_steps(length,limit);
		    extra += s.steps[j]-s.divisions;
		}
		if (extra > samples.max_size()-count)
		    return false;
		count += extra;
	    }
	    samples.reserve(count);
	}
	for (size_t face = 0; face < f.size(); ++face) {
	    const auto &t = f[face];
	    const P &a = p[t[0]], &b = p[t[1]], &c = p[t[2]];
	    V n = cross(b-a,c-a);
	    if (!n.Unitize())
		return false;
	    V center = q[t[0]]+q[t[1]]+q[t[2]];
	    if (!center.Unitize())
		return false;
	    if (dense) {
		const int divisions = stencils[face].divisions;
		for (int i = 0; i <= divisions; ++i) {
		    for (int j = 0; i+j <= divisions; ++j) {
			if (!(i%(divisions/2)) && !(j%(divisions/2)))
			    continue; // corners and midpoints already present
			const double x = double(i)/divisions, y = double(j)/divisions;
			V dir = q[t[0]]+x*(q[t[1]]-q[t[0]])+y*(q[t[2]]-q[t[0]]);
			if (!dir.Unitize() || !add(dir,a+x*(b-a)+y*(c-a),n,false,center))
			    return false;
		    }
		}
		// Keep both incident normals. Even with the same target
		// position they impose different tangent constraints.
		for (int side = 0; side < 3; ++side) {
		    const int i = t[side], j = t[(side+1)%3];
		    const int steps = stencils[face].steps[side];
		    for (int k = 1; k < steps; ++k) {
			if (!(k%(steps/divisions)))
			    continue;
			const double s = double(k)/steps;
			V dir = q[i]+s*(q[j]-q[i]);
			if (!dir.Unitize() || !add(dir,p[i]+s*(p[j]-p[i]),n,false,center))
			    return false;
		    }
		}
		continue;
	    }
	    for (int k = 0; k < 3; ++k) {
		int x = t[k], y = t[(k+1)%3];
		if (!add(q[x],p[x],n,true,center))
		    return false;
		V mid = q[x]+q[y];
		if (!mid.Unitize() || !add(mid,p[x]+0.5*(p[y]-p[x]),n,false,center))
		    return false;
	    }
	    if (!add(center,a+((b-a)+(c-a))/3,n,false,center))
		return false;
	}
	return true;
    }
};

// Collocate each basis function at the Greville sites of the
// requested grid. The two uniform grids have nested knot vectors.
Eigen::MatrixXd
collocation(int sites, int controls)
{
    ON_NurbsCurve grid_curve(3,false,tile_degree+1,sites);
    ON_NurbsCurve curve(3,false,tile_degree+1,controls);
    for (auto *c : {&grid_curve,&curve}) {
	c->MakeClampedUniformKnotVector();
	c->SetDomain(0,1);
    }
    Eigen::MatrixXd m(sites,controls);
    for (int j = 0; j < controls; ++j) {
	for (int k = 0; k < controls; ++k)
	    curve.SetCV(k,P(k==j?1:0,0,0));
	for (int i = 0; i < sites; ++i)
	    m(i,j) = curve.PointAt(grid_curve.GrevilleAbcissa(i)).x;
    }
    return m;
}

struct Basis {
    ON_NurbsSurface shape;
    Grid inverse;
    Eigen::MatrixXd reduce, expand;
    std::array<int,width> index;
    Basis() : shape(3,false,tile_degree+1,tile_degree+1,width,width)
    {
	for (int d : {0,1}) {
	    shape.MakeClampedUniformKnotVector(d);
	    shape.SetDomain(d,0,1);
	}
	// Collocation at the Greville sites is separable. Compute
	// its small inverse once for every tile in the hierarchy.
	inverse = collocation(width,width).inverse();
	reduce = collocation(small_width,small_width).inverse()*collocation(small_width,width);
	expand = inverse*collocation(width,small_width);
	for (int i = 0; i < width; ++i)
	    index[i] = int(std::lround(lattice*shape.GrevilleAbcissa(0,i)));
    }
};

// Use integer cube coordinates for identity across chart rotations.
// Even the fine Greville sites have exact keys on a coarse half-edge.
Tri
blend(const Tri &a, const Tri &b, int i, int count)
{
    Tri out;
    for (int j = 0; j < 3; ++j)
	out[j] = a[j]+((b[j]-a[j])/count)*i;
    return out;
}

enum Directions : unsigned {
    no_axis = 0,
    axis_u = 1,
    axis_v = 2,
    both_axes = axis_u | axis_v
};

// Limit aspect ratio in parameter space without propagating
// a split in the transverse direction to every neighboring tile.
unsigned
balanced(unsigned mask, int u, int v)
{
    if (u != v)
	mask |= u > v ? axis_v : axis_u;
    return mask;
}

constexpr double cosine_margin = 0.15;

struct StepGuard {
    const ON_NurbsSurface &base;
    std::vector<const Sample *> failed;
};

struct Check {
    brep_spherical_level errors;
    double along_u = 0, along_v = 0;
    size_t count = 0;

    bool passes(double limit) const { return !errors.reversed && errors.peak <= limit; }

    void accumulate(brep_spherical_level &stats, size_t &sites) const
    {
	stats.rms += errors.rms;
	stats.vertex_error = std::max(stats.vertex_error,errors.vertex_error);
	stats.peak = std::max(stats.peak,errors.peak);
	stats.reversed += errors.reversed;
	sites += count;
    }

    bool evaluate(const ON_NurbsSurface &surface, const std::vector<Sample> &local, double limit,
	    StepGuard *guard = nullptr)
    {
	*this = {};
	count = local.size();
	for (const auto &s : local) {
	    P p;
	    V du,dv;
	    if (!surface.Ev1Der(s.uv.x,s.uv.y,p,du,dv))
		return false;
	    const double error = p.DistanceTo(s.target);
	    const V n = cross(du,dv);
	    const bool flip = !(n*s.normal > 0);
	    // Preserve the current margin where the source normal is
	    // already nearly perpendicular to the fitted normal.
	    if (guard) {
		if (flip || error > limit) {
		    guard->failed.push_back(&s);
		} else if (n*s.normal < cosine_margin*n.Length()) {
		    const V old = guard->base.NormalAt(s.uv.x,s.uv.y);
		    if (old*s.normal*n.Length() > n*s.normal)
			guard->failed.push_back(&s);
		}
	    }
	    errors.reversed += flip;
	    if (s.vertex)
		errors.vertex_error = std::max(errors.vertex_error,error);
	    errors.peak = std::max(errors.peak,error);
	    errors.rms += error*error;
	    if (flip || error > limit) {
		const double weight = std::max(limit,error);
		along_u += weight*du.Length();
		along_v += weight*dv.Length();
	    }
	}
	return true;
    }
};

struct Tile {
    int face, du, dv, x, y;
    std::vector<size_t> samples;
    std::array<Tri,4> corners;
    std::unique_ptr<ON_NurbsSurface> patch;

    unsigned inherited = 0, divided = 0;
    Check check;

    Tile(int f,int a,int b,int u,int v) : face(f), du(a), dv(b), x(u), y(v) {}

    UV parameter(double u, double v) const
    {
	return UV((x+u)/(1<<du),(y+v)/(1<<dv));
    }

    UV edge_uv(int side, double t) const
    {
	switch (side) {
	    case 0: return UV(t,0);
	    case 1: return UV(1,t);
	    case 2: return UV(1-t,1);
	    default: return UV(0,1-t);
	}
    }

    Tri mid(int side) const
    {
	return blend(corners[side],corners[(side+1)%4],1,2);
    }

    void place(const Chart &chart)
    {
	for (int j = 0; j < 4; ++j) {
	    const auto uv = edge_uv(j,0);
	    const auto st = parameter(uv.x,uv.y);
	    for (int k = 0; k < 3; ++k)
		corners[j][k] = chart.origin[k]+int(grid*st.x)*chart.du[k]+int(grid*st.y)*chart.dv[k];
	}
    }

    bool fit(const Chart &chart, const Basis &basis, const Inverse &inv,
	    const Boundary &fixed)
    {
	patch = std::make_unique<ON_NurbsSurface>(basis.shape);
	auto &surface = *patch;
	std::array<Grid,3> data;
	for (int i = 0; i < width; ++i) {
	    for (int j = 0; j < width; ++j) {
		const UV uv = parameter(double(basis.index[i])/lattice,double(basis.index[j])/lattice);
		P p;
		if (!i || !j || i == last_cv || j == last_cv) {
		    const auto a = blend(corners[0],corners[1],basis.index[i],lattice);
		    const auto b = blend(corners[3],corners[2],basis.index[i],lattice);
		    const auto key = blend(a,b,basis.index[j],lattice);
		    const auto entry = fixed.find(key);
		    if (entry == fixed.end())
			return false;
		    p = entry->second;
		} else if (!inv.sample(chart.direction(uv),p)) {
		    return false;
		}
		for (int k = 0; k < 3; ++k)
		    data[k](i,j) = p[k];
	    }
	}
	// Dampen oscillations caused by interpolating across mesh
	// creases. Keep edge interpolation exact for neighboring tiles.
	constexpr double correction = 0.25;
	for (auto &m : data) {
	    Grid net = basis.inverse*m*basis.inverse.transpose();
	    for (int i = 1; i < last_cv; ++i)
		for (int j = 1; j < last_cv; ++j)
		    net(i,j) = m(i,j)+correction*(net(i,j)-m(i,j));
	    m = net;
	}
	for (int i = 0; i < width; ++i)
	    for (int j = 0; j < width; ++j)
		if (!surface.SetCV(i,j,P(data[0](i,j),data[1](i,j),data[2](i,j))))
		    return false;
	return surface.IsValid();
    }
};

using Tiles = std::vector<Tile>;

// The convex hull of each Bezier span bounds displacement from
// the interpolation curve everywhere along the proposed edge.
bool
within(const ON_NurbsCurve &delta, double budget)
{
    ON_BezierCurve span;
    for (int i = 0; i < spans; ++i) {
	if (!delta.ConvertSpanToBezier(i,span))
	    return false;
	for (int j = 0; j <= tile_degree; ++j)
	    if (V(span.CV(j)).Length() > budget)
		return false;
    }
    return true;
}

// Choose the common spline once. At a T-junction keep the exact
// midpoint sample as an endpoint of the adjacent perpendicular edge.
bool
edge_curve(ON_NurbsCurve &curve, const Tile &t, int side, const Chart &chart,
	const Basis &basis, const Inverse &inv, bool divided, double limit)
{
    Eigen::Matrix<double,width,3> data;
    for (int i = 0; i < width; ++i) {
	const auto uv = t.edge_uv(side,double(basis.index[i])/lattice);
	const UV st = t.parameter(uv.x,uv.y);
	P p;
	if (!inv.sample(chart.direction(st),p))
	    return false;
	data.row(i) << p.x,p.y,p.z;
    }
    curve.MakeClampedUniformKnotVector();
    curve.SetDomain(0,1);
    auto net = (basis.inverse*data).eval();
    if (!divided) {
	constexpr double fraction = 0.5;
	const auto projected = (basis.expand*(basis.reduce*net)).eval();
	const auto delta = (projected-net).eval();
	for (int i = 0; i < width; ++i)
	    if (!curve.SetCV(i,P(delta(i,0),delta(i,1),delta(i,2))))
		return false;
	if (within(curve,fraction*limit))
	    net = projected;
    }
    for (int i = 0; i < width; ++i) {
	if (!curve.SetCV(i,P(net(i,0),net(i,1),net(i,2))))
	    return false;
    }
    return true;
}

using Halves = std::map<EdgeKey,std::pair<size_t,unsigned>>;
// A rectangle can be coarser than its neighbor along one edge
// and finer along another. Establish all T-junction constraints
// before fitting any surfaces. The midpoint of an even uniform
// cubic grid is itself an interpolation site.
bool
restrict_edges(const Tiles &tiles, const Atlas &atlas, const Basis &basis,
	const Inverse &inv, const std::set<Tri> &vertices, Boundary &fixed, Halves &halves, double limit)
{
    std::set<EdgeKey> done;
    for (bool divided : {true,false}) {
	for (size_t id = 0; id < tiles.size(); ++id) {
	    const auto &t = tiles[id];
	    for (int side = 0; side < 4; ++side) {
		const auto mid = t.mid(side);
		if (bool(vertices.count(mid)) != divided)
		    continue;
		const auto &a = t.corners[side], &b = t.corners[(side+1)%4];
		if (!done.insert(std::minmax(a,b)).second)
		    continue;
		if (divided) {
		    const auto parent = std::make_pair(id,side%2 ? axis_v : axis_u);
		    halves.emplace(std::minmax(a,mid),parent);
		    halves.emplace(std::minmax(mid,b),parent);
		    done.insert(std::minmax(a,mid));
		    done.insert(std::minmax(mid,b));
		}
		ON_NurbsCurve curve(3,false,tile_degree+1,width);
		if (!edge_curve(curve,t,side,atlas.chart[t.face],basis,inv,divided,limit))
		    return false;
		// The coarse and fine Greville sites differ. Store both
		// sets using the same parameterization of the parent.
		auto bind = [&](int n, int count) {
		    fixed.emplace(blend(a,b,n,count),curve.PointAt(double(n)/count));
		};
		for (int k : basis.index) {
		    bind(k,lattice);
		    if (divided) {
			bind(k,2*lattice);
			bind(lattice+k,2*lattice);
		    }
		}
	    }
	}
    }
    return true;
}

// Enforce a 2:1 level constraint. A side with a quarter-point
// cannot meet all its neighbors through a single midpoint.
bool
subdivide(Tiles &tiles, const Atlas &atlas, const std::vector<unsigned> &mark, size_t budget)
{
    Tiles next;
    for (size_t i = 0; i < tiles.size(); ++i) {
	auto &parent = tiles[i];
	if (!mark[i]) {
	    next.push_back(std::move(parent));
	    continue;
	}
	const unsigned mask = balanced(mark[i],parent.du,parent.dv);
	const int u = (mask&axis_u)?1:0, v = (mask&axis_v)?1:0;
	const int nu = 1+u, nv = 1+v;
	if (std::max(parent.du+u,parent.dv+v) > max_depth || next.size()+nu*nv > budget)
	    return false;
	const auto offset = next.size();
	for (int b = 0; b < nv; ++b)
	    for (int a = 0; a < nu; ++a)
		next.emplace_back(parent.face,parent.du+u,parent.dv+v,nu*parent.x+a,nv*parent.y+b);
	const auto center = parent.parameter(0.5,0.5);
	for (auto id : parent.samples) {
	    const auto &s = atlas.samples[id];
	    auto upper = [&](int d) {
		const double delta = s.uv[d]-center[d];
		return std::abs(delta) <= floor_det ? s.approach[d] >= 0 : delta > 0;
	    };
	    const int child = int(u && upper(0))+nu*int(v && upper(1));
	    next[offset+child].samples.push_back(id);
	}
    }
    tiles.swap(next);
    return tiles.size() <= budget;
}

int
support_start(const ON_NurbsSurface &s, int d, const UV &uv)
{
    return ON_NurbsSpanIndex(s.Order(d),s.CVCount(d),s.Knot(d),uv[d],0,0);
}

// Project onto a linearized orientation or distance constraint.
// Boundary controls are excluded, so no update can open a seam.
// The full nonlinear test after projection decides acceptance.
bool
adjust_sample(ON_NurbsSurface &s, const Sample &sample, double limit, bool position)
{
    const auto &uv = sample.uv;
    const auto &normal = sample.normal;
    P point;
    V u,v;
    if (!s.Ev1Der(uv.x,uv.y,point,u,v))
	return false;
    const V n = cross(u,v);
    const double d = n*normal;
    // Scale the margin by the derivative lengths. Using the cross
    // product magnitude alone lets an inverted jet shrink to zero.
    constexpr double min_sine = 0.02;
    const double target = std::max(cosine_margin*n.Length(),min_sine*u.Length()*v.Length());
    const bool orient = d <= 0.5*target && target > d;
    double deficit = target-d;
    V toward = V::ZeroVector;
    if (!orient) {
	if (!position)
	    return false;
	toward = sample.target-point;
	const double error = toward.Length();
	// A large miss calls for subdivision. For small misses leave
	// slack for the following projections on overlapping supports.
	constexpr double max_ratio = 2;
	if (!(error > limit && error <= max_ratio*limit) || !toward.Unitize())
	    return false;
	constexpr double reserve = 0.05;
	deficit = error-(1-reserve)*limit;
    }
    constexpr int order = tile_degree+1;
    double b[2][order*order];
    int start[2];
    const int last[] = {s.CVCount(0)-1,s.CVCount(1)-1};
    for (int j = 0; j < 2; ++j) {
	start[j] = support_start(s,j,uv);
	const auto *knots = s.Knot(j)+start[j];
	if (!ON_EvaluateNurbsBasis(order,knots,uv[j],b[j]) ||
		!ON_EvaluateNurbsBasisDerivatives(order,knots,1,b[j]))
	    return false;
    }
    V grad[order][order];
    double norm = 0;
    for (int i = 0; i < order; ++i)
	for (int j = 0; j < order; ++j) {
	    const int a = start[0]+i, c = start[1]+j;
	    if (!a || !c || a == last[0] || c == last[1])
		continue;
	    auto &g = grad[i][j];
	    g = orient ? (b[0][order+i]*b[1][j])*cross(v,normal)+(b[0][i]*b[1][order+j])*cross(normal,u) :
		(b[0][i]*b[1][j])*toward;
	    norm += g*g;
	}
    // Near a locked edge a tiny gradient can produce a huge move.
    // Leave such a constraint for subdivision instead.
    if (!(norm > 0) || deficit > limit*std::sqrt(norm))
	return false;
    for (int i = 0; i < order; ++i)
	for (int j = 0; j < order; ++j) {
	    const int a = start[0]+i, c = start[1]+j;
	    if (a && c && a != last[0] && c != last[1])
		s.SetCV(a,c,P(s.CV(a,c))+(deficit/norm)*grad[i][j]);
	}
    return true;
}

bool
probe_at(const Tile &t, const Chart &chart, const Inverse &inv, const UV &uv,
	std::vector<Sample> &local)
{
    const UV st = t.parameter(uv.x,uv.y);
    P target;
    V normal;
    if (!inv.sample(chart.direction(st),target,&normal))
	return false;
    local.push_back({t.face,uv,target,normal,false,UV(0,0)});
    return true;
}

bool
probe_grid(const Tile &t, const Chart &chart, const Inverse &inv, int nu, int nv,
	std::vector<Sample> &local)
{
    for (int a = 0; a < nu; ++a)
	for (int b = 0; b < nv; ++b)
	    if (!probe_at(t,chart,inv,UV((a+0.5)/nu,(b+0.5)/nv),local))
		return false;
    return true;
}

// The quarter-span probes miss narrow changes of orientation
// near a fixed spline. Approach from inside this tile so the
// normal comes from the correct side of an edge.
bool
probe_rim(const Tile &t, const Chart &chart, const Inverse &inv, std::vector<Sample> &local)
{
    // Approach the edge closely enough to see the limiting tangent
    // but stay on this side of ties in the inverse triangle lookup.
    constexpr int edge_density = 16, corner_density = 8;
    constexpr int sites = edge_density*spans, corner_sites = corner_density*spans;
    constexpr double near_edge = ON_SQRT_EPSILON, inner = 1.0/corner_sites;
    for (int side = 0; side < 4; ++side) {
	for (double inset : {near_edge,inner}) {
	    for (int j = 0; j < sites; ++j) {
		UV uv = t.edge_uv(side,(j+0.5)/sites);
		uv[1-side%2] = (side == 0 || side == 3) ? inset : 1-inset;
		if (!probe_at(t,chart,inv,uv,local))
		    return false;
	    }
	}
    }
    // At a corner two locked control rows restrict the tangent
    // plane. Also check the interior of the adjacent span.
    for (int i = 0; i < corner_density; ++i) {
	for (int j = 0; j < corner_density; ++j) {
	    const double x = (i+0.5)/corner_sites, y = (j+0.5)/corner_sites;
	    for (double u : {x,1-x})
		for (double v : {y,1-y})
		    if (!probe_at(t,chart,inv,UV(u,v),local))
			return false;
	}
    }
    return true;
}

Sample
local_sample(const Tile &t, Sample s)
{
    s.uv = UV(std::clamp(s.uv.x*(1<<t.du)-t.x,0.0,1.0),
	std::clamp(s.uv.y*(1<<t.dv)-t.y,0.0,1.0));
    return s;
}

bool
full_probes(const Tile &t, const Chart &chart, const Inverse &inv, std::vector<Sample> &local)
{
    return probe_grid(t,chart,inv,spans,spans,local) &&
	probe_grid(t,chart,inv,subgrid*spans,subgrid*spans,local);
}

bool
reduced_probes(const Tile &t, const Chart &chart, const Inverse &inv,
	int u, int v, std::vector<Sample> &local)
{
    return probe_grid(t,chart,inv,u,v,local) &&
	((u < spans && v < spans) || probe_grid(t,chart,inv,subgrid*u,subgrid*v,local));
}

// A tensor direction may lose alternate knots only when BOTH
// opposite boundary splines round-trip through the smaller space.
// Recheck the original samples, plus the new span centers and
// quarter sites. Prefer fewer controls, then lower peak error.
void
simplify(Tile &t, const Basis &basis, const Chart &chart, const Inverse &inv,
	std::vector<Sample> &local, double limit, double tol)
{
    std::array<Grid,3> net;
    for (int i = 0; i < width; ++i)
	for (int j = 0; j < width; ++j)
	    for (int k = 0; k < 3; ++k)
		net[k](i,j) = t.patch->CV(i,j)[k];
    // Allow for three coordinates, both incident surfaces and
    // rounding during the second tensor pass.
    const double guard = tol/8;
    bool u = true, v = true;
    for (int side : {0,last_cv})
	for (const auto &m : net) {
	    const auto &r = basis.reduce;
	    const auto &e = basis.expand;
	    if ((e*(r*m.col(side))-m.col(side)).cwiseAbs().maxCoeff() > guard)
		u = false;
	    if ((e*(r*m.row(side).transpose())-m.row(side).transpose()).cwiseAbs().maxCoeff() > guard)
		v = false;
	}
    const auto full = local.size();
    double best = std::numeric_limits<double>::infinity();
    for (unsigned mask : {both_axes,axis_u,axis_v}) {
	if ((!u && (mask&axis_u)) || (!v && (mask&axis_v)))
	    continue;
	const int a = mask&axis_u ? small_width : width;
	const int b = mask&axis_v ? small_width : width;
	auto candidate = std::make_unique<ON_NurbsSurface>(3,false,tile_degree+1,tile_degree+1,a,b);
	for (int d : {0,1}) {
	    candidate->MakeClampedUniformKnotVector(d);
	    candidate->SetDomain(d,0,1);
	}
	for (int k = 0; k < 3; ++k) {
	    Eigen::MatrixXd data = net[k];
	    if (mask&axis_u)
		data = (basis.reduce*data).eval();
	    if (mask&axis_v)
		data = (data*basis.reduce.transpose()).eval();
	    for (int i = 0; i < a; ++i)
		for (int j = 0; j < b; ++j)
		    candidate->CV(i,j)[k] = data(i,j);
	}
	if (!candidate->IsValid())
	    continue;
	local.resize(full);
	if (!reduced_probes(t,chart,inv,a-tile_degree,b-tile_degree,local))
	    continue;
	Check check;
	if (!check.evaluate(*candidate,local,limit) || !check.passes(limit) ||
		check.errors.peak >= best)
	    continue;
	t.patch = std::move(candidate);
	t.check = check;
	if (mask == both_axes)
	    return;
	best = check.errors.peak;
    }
}

bool
fit_tile(Tile &t, const Atlas &atlas, const Basis &basis, const Inverse &inv,
	const Boundary &fixed, double limit, double tol)
{
    if (!t.fit(atlas.chart[t.face],basis,inv,fixed))
	return false;
    // Check both directions. A small tile in a large input
    // triangle may contain no source vertices at all.
    std::vector<Sample> local;
    local.reserve(t.samples.size()+probes);
    auto append = [&](size_t id) {
	local.push_back(local_sample(t,atlas.samples[id]));
    };
    auto next = t.samples.begin();
    while (next != t.samples.end() && *next < atlas.primary)
	append(*next++);
    if (!full_probes(t,atlas.chart[t.face],inv,local))
	return false;
    constexpr int position_passes = 3, projection_passes = 20;
    auto project = [&](size_t start, bool position) {
	bool changed = false;
	for (size_t i = start; i < local.size(); ++i)
	    if (adjust_sample(*t.patch,local[i],limit,position))
		changed = true;
	return changed;
    };
    auto correct = [&]() {
	for (int pass = 0; pass < projection_passes; ++pass)
	    if (!project(0,pass < position_passes))
		break;
    };
    correct();
    if (!t.check.evaluate(*t.patch,local,limit))
	return false;
    if (!t.check.passes(limit))
	return true;

    const auto first = local.size();
    if (!probe_rim(t,atlas.chart[t.face],inv,local))
	return false;
    for (; next != t.samples.end(); ++next)
	append(*next);
    if (project(first,true))
	correct();
    if (!t.check.evaluate(*t.patch,local,limit))
	return false;
    if (t.check.passes(limit))
	simplify(t,basis,atlas.chart[t.face],inv,local,limit,tol);
    return true;
}

// Rebuild the exact stencils of the retained net. Keep only one tile's
// dense probes alive at a time, even on a large adaptive atlas.
bool
tile_samples(const Tile &t, const Atlas &atlas, const Inverse &inv, std::vector<Sample> &local)
{
    const auto &s = *t.patch;
    const auto &chart = atlas.chart[t.face];
    local.reserve(t.check.count);
    for (size_t id : t.samples)
	local.push_back(local_sample(t,atlas.samples[id]));
    if (!full_probes(t,chart,inv,local) || !probe_rim(t,chart,inv,local))
	return false;
    const int u = s.CVCount(0)-tile_degree, v = s.CVCount(1)-tile_degree;
    return (u == spans && v == spans) || reduced_probes(t,chart,inv,u,v,local);
}

bool
match_rows(Tile &t, const on_fit::TangentArcs &arcs, const on_fit::TangentMoves &moves,
	const Atlas &atlas, const Inverse &inv, double limit)
{
    if (moves.empty())
	return true;
    const auto &s = *t.patch;
    std::vector<Sample> local;
    if (!tile_samples(t,atlas,inv,local))
	return false;
    ON_NurbsSurface trial(s);
    constexpr int halvings = 3;
    std::vector<double> step(moves.size(),1);
    StepGuard guard{s,{}};
    for (int pass = 0; ; ++pass) {
	guard.failed.clear();
	for (size_t k = 0; k < moves.size(); ++k) {
	    const auto &m = moves[k];
	    if (!trial.SetCV(m.i,m.j,P(s.CV(m.i,m.j))+step[k]*m.shift))
		return false;
	}
	Check check;
	if (!check.evaluate(trial,local,limit,&guard))
	    return false;
	if (guard.failed.empty()) {
	    if (on_fit::tangents_improve(s,trial,arcs,true)) {
		*t.patch = trial;
		t.check = check;
	    }
	    break;
	}
	// Halve only the basis supports touching a failed site. If a
	// small step still fails, restore those controls completely.
	if (pass > halvings)
	    break;
	const double next = pass == halvings ? 0 : std::ldexp(1.0,-pass-1);
	for (const auto *failed : guard.failed) {
	    const auto &uv = failed->uv;
	    const int a = support_start(s,0,uv);
	    const int b = support_start(s,1,uv);
	    for (size_t k = 0; k < moves.size(); ++k) {
		const auto &m = moves[k];
		if (m.i >= a && m.i <= a+tile_degree && m.j >= b && m.j <= b+tile_degree)
		    step[k] = next;
	    }
	}
    }
    return true;
}

// Invert one simple cubic knot insertion. The five affected controls
// come from four, of which the two outer ones also control unchanged
// spans. Hold those fixed and least-squares fit the two inner ones.
// The residual on each boundary row bounds the change of that spline.
bool
remove_line(const ON_NurbsSurface &s, int d, int k, double guard,
	ON_NurbsSurface &trial, double &cost)
{
    static_assert(tile_degree == 3, "The two-control solve requires simple cubic knots");
    // OpenNURBS omits the first and last clamped knots. Skip
    // the inserted knot when indexing the shorter vector.
    const int first = k-tile_degree;
    const double knot = s.Knot(d,k);
    double alpha[tile_degree];
    for (int r = 0; r < tile_degree; ++r) {
	const int j = first+r;
	alpha[r] = (knot-s.Knot(d,j))/(s.Knot(d,j+tile_degree+1)-s.Knot(d,j));
    }
    Eigen::Matrix<double,3,2> blend_matrix;
    blend_matrix << alpha[0],0, 1-alpha[1],alpha[1], 0,1-alpha[2];
    const Eigen::Matrix<double,2,3> solve =
	(blend_matrix.transpose()*blend_matrix).inverse()*blend_matrix.transpose();

    const int rows = s.CVCount(1-d);
    cost = 0;
    for (int j = 0; j < rows; ++j) {
	auto cv = [&](int i) { return P(d ? s.CV(j,i) : s.CV(i,j)); };
	const P a = cv(first), b = cv(first+tile_degree+1);
	Eigen::Matrix3d rhs;
	for (int r = 0; r < tile_degree; ++r) {
	    const V v = cv(first+r+1)-a;
	    for (int c = 0; c < 3; ++c)
		rhs(r,c) = v[c];
	}
	for (int c = 0; c < 3; ++c)
	    rhs(2,c) -= alpha[2]*(b[c]-a[c]);
	const Eigen::Matrix<double,2,3> inner = solve*rhs;
	const double error = (blend_matrix*inner-rhs).rowwise().norm().maxCoeff();
	if ((j == 0 || j == rows-1) && !(error <= guard))
	    return false;
	cost = std::max(cost,error);
	// Most lines fail on the first boundary. Defer allocation.
	if (j == 0) {
	    if (!trial.Create(3,false,s.Order(0),s.Order(1),s.CVCount(0)-(d == 0),s.CVCount(1)-(d == 1)))
		return false;
	    for (int axis : {0,1})
		for (int i = 0; i < trial.KnotCount(axis); ++i)
		    if (!trial.SetKnot(axis,i,s.Knot(axis,i+(axis == d && i >= k))))
			return false;
	}
	for (int i = 0; i < trial.CVCount(d); ++i) {
	    P p;
	    if (i <= first) {
		p = cv(i);
	    } else if (i >= first+tile_degree) {
		p = cv(i+1);
	    } else {
		for (int c = 0; c < 3; ++c)
		    p[c] = a[c]+inner(i-first-1,c);
	    }
	    if (!trial.SetCV(d ? j : i,d ? i : j,p))
		return false;
	}
    }
    return trial.IsValid();
}

// Check the new span centers and quarter sites even when a merged
// span is not centered on any site of the old uniform grid.
bool
span_probes(const Tile &t, const Chart &chart, const Inverse &inv,
	const ON_NurbsSurface &s, std::vector<Sample> &local)
{
    auto site = [&s](int d, int i, int n) {
	const int k = tile_degree-1+i/n;
	return ON_Interval(s.Knot(d,k),s.Knot(d,k+1)).ParameterAt((i%n+0.5)/n);
    };
    for (int n : {1,subgrid})
	for (int i = 0; i < n*(s.CVCount(0)-tile_degree); ++i)
	    for (int j = 0; j < n*(s.CVCount(1)-tile_degree); ++j)
		if (!probe_at(t,chart,inv,UV(site(0,i,n),site(1,j,n)),local))
		    return false;
    return true;
}

constexpr int tangent_sites = (tile_degree+1)*spans;

bool
thin_knots(Tile &t, const on_fit::TangentArcs &arcs, const Atlas &atlas,
	const Inverse &inv, double limit, double tol)
{
    struct Line {
	int axis;
	double value, cost;
    };
    // Bound cumulative roundoff across both directions. Rank the
    // eligible lines by their control-hull displacement, then refit
    // each in the space left by all previously accepted removals.
    const double guard = tol/(2*spans);
    auto &s = *t.patch;
    std::vector<Line> lines;
    ON_NurbsSurface trial;
    for (int d : {0,1}) {
	// Preserve the same minimum net size used for the level budget.
	if (s.CVCount(d) <= small_width)
	    continue;
	for (int k = tile_degree; k < s.KnotCount(d)-tile_degree; ++k) {
	    double cost;
	    if (remove_line(s,d,k,guard,trial,cost))
		lines.push_back({d,s.Knot(d,k),cost});
	}
    }
    if (lines.empty())
	return true;
    std::stable_sort(lines.begin(),lines.end(),[](const Line &a, const Line &b) {
	return a.cost < b.cost;
    });
    std::vector<Sample> local;
    if (!tile_samples(t,atlas,inv,local))
	return false;
    const size_t original = local.size();
    for (const auto &line : lines) {
	const int d = line.axis;
	if (s.CVCount(d) <= small_width)
	    continue;
	// Unremoved knots retain their original values.
	const auto *knots = s.Knot(d);
	const auto *found = std::lower_bound(knots,knots+s.KnotCount(d),line.value);
	const int k = int(found-knots);
	double cost;
	if (!remove_line(s,d,k,guard,trial,cost))
	    continue;
	local.resize(original);
	if (!span_probes(t,atlas.chart[t.face],inv,trial,local))
	    continue;

	auto accept = [&]() {
	    StepGuard step{s,{}};
	    Check check;
	    if (!check.evaluate(trial,local,limit,&step))
		return false;
	    if (!step.failed.empty()) {
		// Projection may spend the last bit of slack at a few
		// anchors. Correct only their supports and retest all sites.
		bool changed = false;
		for (const auto *sample : step.failed)
		    if (adjust_sample(trial,*sample,limit,true))
			changed = true;
		step.failed.clear();
		if (!changed || !check.evaluate(trial,local,limit,&step) || !step.failed.empty())
		    return false;
	    }
	    // The tangent scorer uses the reference basis for both nets.
	    // Reinsert exactly, leaving the candidate itself compact.
	    ON_NurbsSurface expanded(trial);
	    if (!expanded.InsertKnot(d,line.value,1))
		return false;
	    // Check the stored controls as well as the theoretical residual.
	    // Adding a large model origin back can introduce roundoff.
	    for (int j : {0,s.CVCount(1-d)-1})
		for (int i = 0; i < s.CVCount(d); ++i) {
		    const int u = d ? j : i, v = d ? i : j;
		    if (!(P(s.CV(u,v)).DistanceTo(P(expanded.CV(u,v))) <= guard))
			return false;
		}
	    if (!on_fit::tangents_improve(s,expanded,arcs,true))
		return false;
	    s = trial;
	    t.check = check;
	    return true;
	};
	if (accept())
	    continue;
	// Projection changes the first interior rows. Give the smaller
	// space a chance to recover their common tangent planes.
	on_fit::TangentMoves moves;
	if (on_fit::tangent_rows(trial,arcs,tangent_sites,moves)) {
	    for (const auto &m : moves)
		if (!trial.SetCV(m.i,m.j,P(trial.CV(m.i,m.j))+m.shift))
		    return false;
	    accept();
	}
    }
    return true;
}

bool
assemble_tiles(ON_Brep &out, Tiles &tiles, const std::set<Tri> &vertices, double tol,
	const Atlas &atlas, const Inverse &inv, double limit, size_t max_controls, brep_spherical_level &stats)
{
    struct Rim {
	int id;
	size_t tile;
	on_fit::TangentSide interval;
    };
    std::map<EdgeKey,Rim> pending;
    std::vector<brep_patch> patches(tiles.size());
    std::vector<on_fit::TangentArcs> arcs(tiles.size());
    int edges = 0;
    for (size_t i = 0; i < tiles.size(); ++i) {
	const auto &tile = tiles[i];
	auto &patch = patches[i];
	patch.surface = tile.patch.get();
	for (int j = 0; j < 4; ++j) {
	    auto a = tile.corners[j];
	    const auto mid = tile.mid(j);
	    const bool split = vertices.count(mid) != 0;
	    double start = 0;
	    for (int k = split?0:1; k < 2; ++k) {
		const auto b = k ? tile.corners[(j+1)%4] : mid;
		const on_fit::TangentSide side{j,start,k?1.0:0.5};
		auto entry = pending.emplace(std::minmax(a,b),Rim{edges,i,side});
		const auto &other = entry.first->second;
		patch.sides[j].push_back({other.id,side.end,a>b});
		if (entry.second) {
		    ++edges;
		} else {
		    arcs[i].push_back({side,other.interval,patches[other.tile].surface});
		    arcs[other.tile].push_back({other.interval,side,patch.surface});
		    pending.erase(entry.first);
		}
		start = side.end;
		a = b;
	    }
	}
    }
    if (!pending.empty())
	return false;

    // All proposals see the same original bisectors. Check each actual
    // update against the current neighbors, even across split sides.
    std::vector<on_fit::TangentMoves> moves(tiles.size());
    for (size_t i = 0; i < tiles.size(); ++i)
	if (!on_fit::tangent_rows(*tiles[i].patch,arcs[i],tangent_sites,moves[i]))
	    moves[i].clear();
    for (size_t i = 0; i < tiles.size(); ++i)
	if (!match_rows(tiles[i],arcs[i],moves[i],atlas,inv,limit))
	    return false;

    // Assemble first so even the knot vectors of the shared 3D curves
    // stay intact. Only the supporting surfaces can change below.
    ON_Brep b;
    brep_assembly_result report;
    if (!brep_assemble_patches(b,patches,tol,&report) || !report.solid || !report.oriented)
	return false;

    size_t count = 0;
    stats.controls = 0;
    stats.rms = stats.peak = stats.vertex_error = 0;
    for (size_t i = 0; i < tiles.size(); ++i) {
	auto &t = tiles[i];
	if (!thin_knots(t,arcs[i],atlas,inv,limit,tol))
	    return false;
	stats.controls += t.patch->CVCount(0)*t.patch->CVCount(1);
	if (stats.controls > max_controls)
	    return false;
	auto *support = ON_NurbsSurface::Cast(b.m_S[b.m_F[int(i)].m_si]);
	if (!support)
	    return false;
	if (support->CVCount(0) != t.patch->CVCount(0) || support->CVCount(1) != t.patch->CVCount(1))
	    *support = *t.patch;
	t.check.accumulate(stats,count);
    }
    stats.rms = std::sqrt(stats.rms/count);
    b.DestroyRuntimeCache();
    if (!b.IsValid() || !b.IsSolid())
	return false;
    out = b;
    return true;
}

// A rectangular tile gets its longer parametric axis split next.
// On squares use physical stretch at failing samples, resorting to
// both axes for folds, large errors or no dominant direction.
unsigned
split_axes(const Tile &t, double limit)
{
    if (t.du != t.dv)
	return t.du > t.dv ? axis_v : axis_u;
    constexpr double large_error = 3, dominance = 1.8;
    const auto &c = t.check;
    if (c.errors.reversed || c.errors.peak > large_error*limit)
	return both_axes;
    if (c.along_u > dominance*c.along_v)
	return axis_u;
    if (c.along_v > dominance*c.along_u)
	return axis_v;
    return both_axes;
}

/*
 * For adaptive Bezier fitting see H. Lin, Chen and Bao (2007,
 * doi:10.1016/j.cad.2007.10.002, sections 4-5) and its B-spline
 * extension (S. Zhang et al., 2011, doi:10.1109/CAD/Graphics.2011.65).
 * Here a tile can split along just one axis. At a T-junction the
 * fine tiles must sample the same coarse edge curve, so we call
 * restrict_edges before refitting. Tangent fitting is separate.
 */
bool
adaptive(const Atlas &atlas,const Inverse &inv,double limit,size_t max_controls,
	size_t max_faces,double tol,ON_Brep &out,brep_spherical_result &report)
{
    // Reserve part of the user tolerance for variation between sites.
    limit *= 1-sample_reserve;
    const size_t budget = std::min(max_faces,max_controls/(small_width*small_width));
    Tiles tiles;
    for (int i = 0; i < charts; ++i)
	tiles.emplace_back(i,0,0,0,0);
    for (size_t i = 0; i < atlas.samples.size(); ++i)
	tiles[atlas.samples[i].face].samples.push_back(i);
    const Basis basis;
    while (tiles.size() <= budget) {
	std::set<Tri> vertices;
	for (auto &t : tiles) {
	    t.place(atlas.chart[t.face]);
	    vertices.insert(t.corners.begin(),t.corners.end());
	}
	std::vector<unsigned> mark(tiles.size(),no_axis);
	bool balance = false;
	for (size_t i = 0; i < tiles.size(); ++i) {
	    const auto &t = tiles[i];
	    for (int j = 0; j < 4; ++j) {
		const auto &a = t.corners[j], &b = t.corners[(j+1)%4];
		if (vertices.count(blend(a,b,1,4)) || vertices.count(blend(a,b,3,4))) {
		    mark[i] |= j%2 ? axis_v : axis_u;
		    balance = true;
		}
	    }
	}
	if (balance) {
	    if (!subdivide(tiles,atlas,mark,budget))
		return false;
	    continue;
	}
	Boundary fixed;
	Halves halves;
	if (!restrict_edges(tiles,atlas,basis,inv,vertices,fixed,halves,limit))
	    return false;
	brep_spherical_level stats;
	stats.faces = tiles.size();
	size_t count = 0;
	for (size_t i = 0; i < tiles.size(); ++i) {
	    auto &t = tiles[i];
	    unsigned inherited = 0, divided = 0;
	    for (int j = 0; j < 4; ++j) {
		if (vertices.count(t.mid(j)))
		    divided |= 1u<<j;
		if (halves.count(std::minmax(t.corners[j],t.corners[(j+1)%4])))
		    inherited |= 1u<<j;
	    }
	    // A retained tile has the same input samples. Only a change
	    // in its edge constraints can require a fresh solve.
	    if (!t.patch || inherited != t.inherited || divided != t.divided) {
		t.inherited = inherited;
		t.divided = divided;
		if (!fit_tile(t,atlas,basis,inv,fixed,limit,tol))
		    return false;
	    }
	    const auto &errors = t.check.errors;
	    t.check.accumulate(stats,count);
	    stats.controls += t.patch->CVCount(0)*t.patch->CVCount(1);
	    if (t.check.passes(limit))
		continue;
	    if (errors.reversed && inherited) {
		// Subdivision on the fine side can propagate a fold
		// indefinitely. Match the coarse neighbor first.
		for (int j = 0; j < 4; ++j) {
		    auto it = halves.find(std::minmax(t.corners[j],t.corners[(j+1)%4]));
		    if (it != halves.end())
			mark[it->second.first] |= it->second.second;
		}
	    } else {
		mark[i] |= split_axes(t,limit);
	    }
	}
	stats.rms = std::sqrt(stats.rms/count);
	if (!stats.reversed && stats.peak <= limit) {
	    if (!assemble_tiles(out,tiles,vertices,tol,atlas,inv,limit,max_controls,stats))
		return false;
	    report.levels.push_back(stats);
	    return true;
	}
	if (stats.controls > max_controls)
	    return false;
	report.levels.push_back(stats);
	if (!subdivide(tiles,atlas,mark,budget))
	    return false;
    }
    return false;
}

// Verify a single oriented sphere, including one link cycle per
// vertex. Euler characteristic alone misses pinched vertices.
bool
closed_mesh(const std::vector<P> &p, const Faces &f, P &center)
{
    if (p.size()<4 || p.size()>size_t(std::numeric_limits<int>::max()/2) ||
	    f.size()!=2*(p.size()-2))
	return false;
    ON_BoundingBox box;
    for (const auto &v : p)
	if (!v.IsValid() || !box.Set(v,true))
	    return false;
    center = box.Center();
    std::vector<std::map<int,int>> links(p.size());
    double volume = 0;
    for (const auto &t : f) {
	for (int j=0; j<3; ++j) {
	    if (t[j]<0 || size_t(t[j])>=p.size() ||
		    !links[t[j]].emplace(t[(j+1)%3],t[(j+2)%3]).second)
		return false;
	}
	const V n = cross(p[t[1]]-p[t[0]],p[t[2]]-p[t[0]]);
	if (!(n.Length() > 0))
	    return false;
	volume += (p[t[0]]-center)*n;
    }
    if (!(volume > 0))
	return false;
    std::vector<bool> seen(p.size());
    std::vector<int> stack{0};
    seen[0] = true;
    for (size_t i=0; i<stack.size(); ++i) {
	auto &link = links[stack[i]];
	if (link.size()<3)
	    return false;
	const int start = link.begin()->first;
	int v = start;
	do {
	    auto next = link.find(v);
	    if (next==link.end())
		return false;
	    if (!seen[v]) {
		seen[v] = true;
		stack.push_back(v);
	    }
	    v = next->second;
	    link.erase(next);
	} while (v!=start);
	if (!link.empty())
	    return false;
    }
    return p.size()==stack.size();
}

} // namespace

bool
brep_fit_spherical(ON_Brep &out, const std::vector<P> &points, const Faces &faces,
	double limit, size_t max_controls, brep_spherical_result &report)
{
    report = {};
    P center;
    constexpr size_t seed_controls = charts*5*5;
    if (!ON_IsValid(limit) || !(limit>0) || max_controls < seed_controls ||
	    !closed_mesh(points,faces,center))
	return false;
    ON_Brep seed;
    Atlas atlas;
    if (!brep_cobb_sphere(seed) || !atlas.init(seed))
	return false;
    Map q(points.size());
    double radius = 0;
    for (size_t i=0; i<points.size(); ++i) {
	q[i] = points[i]-center;
	radius += q[i].Length()/points.size();
	q[i].Unitize();
    }
    if (!covers_once(faces,q) && !embed(points,faces,q))
	return false;
    report.directions = std::move(q);
    if (!atlas.collect(points,faces,report.directions,0))
	return false;
    brep_spherical_level initial;
    initial.controls = seed_controls;
    initial.faces = charts;
    for (const auto &s : atlas.samples) {
	const V n = atlas.chart[s.face].direction(s.uv);
	const double d = (center+radius*n).DistanceTo(s.target);
	initial.rms += d*d;
	initial.peak = std::max(initial.peak,d);
	initial.reversed += !(n*s.normal>0);
	if (s.vertex)
	    initial.vertex_error = std::max(initial.vertex_error,d);
    }
    initial.rms = std::sqrt(initial.rms/atlas.samples.size());
    report.levels.push_back(initial);
    if (!initial.reversed && initial.peak <= limit) {
	if (!seed.Scale(radius) || !seed.Translate(center-P::Origin) ||
		!seed.IsValid() || !seed.IsSolid())
	    return false;
	out = seed;
	return true;
    }
    if (max_controls < charts*small_width*small_width)
	return false;
    const double tol = std::max(double(ON_ZERO_TOLERANCE),floor_det*(radius+center.MaximumCoordinate()));
    Map interior, seams;
    improve_map(points,faces,report.directions,interior,seams);
    auto fit = [&](const Map &map, ON_Brep &model, brep_spherical_result &result, size_t max_faces) {
	// Reuse storage for the dense stencils across candidate maps.
	atlas.samples.clear();
	Inverse inv(points,faces,map);
	return atlas.collect(points,faces,map,0) && atlas.collect(points,faces,map,limit) &&
	    inv.build() && adaptive(atlas,inv,limit,max_controls,max_faces,tol,model,result);
    };

    // Less distortion can still cost more if a split propagates.
    // Stop the fixed-seam comparison once subdivision alone rules
    // out a layout with at most the same number of faces.
    constexpr size_t unlimited = std::numeric_limits<size_t>::max();
    if (!seams.empty() && fit(seams,out,report,unlimited)) {
	ON_Brep other;
	brep_spherical_result fixed;
	fixed.levels.push_back(initial);
	const auto &moved = report.levels.back();
	const Map &baseline = interior.empty() ? report.directions : interior;
	const bool ok = fit(baseline,other,fixed,moved.faces);
	const auto &stationary = fixed.levels.back();
	if (ok && stationary.controls <= moved.controls &&
		(stationary.faces < moved.faces || stationary.controls < moved.controls)) {
	    out = other;
	    report.levels.swap(fixed.levels);
	    if (!interior.empty())
		report.directions.swap(interior);
	} else {
	    report.directions.swap(seams);
	}
	return true;
    }
    if (!interior.empty()) {
	report.levels.resize(1);
	if (fit(interior,out,report,unlimited)) {
	    report.directions.swap(interior);
	    return true;
	}
    }
    report.levels.resize(1);
    return fit(report.directions,out,report,unlimited);
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
