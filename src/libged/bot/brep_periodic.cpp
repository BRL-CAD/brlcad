/*                   B R E P _ P E R I O D I C . C P P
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

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <map>
#include <set>
#include <limits>
#include <Eigen/Eigenvalues>
#include <Eigen/SparseCholesky>
#include "bg/tri_pt.h"
#include "brep_loft.h"

namespace {
using namespace bot_loft;
using UV = ON_2dPoint;
using Point = ON_3dPoint;
using Vector = ON_3dVector;
using Path = std::vector<UV>;
using Ring = std::vector<int>;

constexpr int divisions = 4;
constexpr int row_capacity = (degree+1)*(degree+2);
constexpr double guard = 64*std::numeric_limits<double>::epsilon();

static double
cross(UV a, UV b, UV c)
{
    return (b.x-a.x)*(c.y-a.y)-(b.y-a.y)*(c.x-a.x);
}

static bool
inside(const Path &loop, UV p)
{
    bool odd = false;
    UV a = loop.back();
    for (auto b : loop) {
	if ((a.y > p.y) != (b.y > p.y) && (cross(a,b,p) > 0) == (b.y > a.y))
	    odd = !odd;
	a = b;
    }
    return odd;
}

struct Frame {
    Vector axis, x, y;
    Point base, end;
    double low, span;
    int tip = -1;
    size_t end_vertices = 0;
    bool flip = false;
    bool open_sector = false;
    std::vector<Path> rims;
    Path outline;

    UV map(Point p) const
    {
	const double s = (p-base)*axis;
	const double t = std::clamp((s-low)/span,0.0,1.0);
	const double u = tip >= 0 ? 1-std::sqrt(1-t) : t;
	const auto d = p-(base+(end-base)*(s/((end-base)*axis)));
	double v = std::atan2(d*y,d*x)/M_2PI;
	return UV(u,v < 0 ? 1+v : v);
    }

    bool retained(UV p) const
    {
	if (!inside(outline,p))
	    return false;
	for (const auto &hole : rims)
	    if (inside(hole,p))
		return false;
	return true;
    }

    // Unroll an open strip around its longest principal axis.
    // Use the transverse box center to avoid bias towards whichever
    // lip of the opening has more samples.
    bool sector(const bot_shell &m, const Ring &ring)
    {
	open_sector = true;
	const auto &p = m.points;
	base = p.front();
	Vector mean(0,0,0);
	for (auto q : p)
	    mean += q-base;
	base += mean/double(p.size());
	Eigen::Matrix3d cov = Eigen::Matrix3d::Zero();
	for (auto q : p) {
	    auto d = q-base;
	    Eigen::Vector3d v(d.x,d.y,d.z);
	    cov += v*v.transpose();
	}
	Eigen::SelfAdjointEigenSolver<Eigen::Matrix3d> eig(cov);
	if (eig.info() != Eigen::Success)
	    return false;
	auto a = eig.eigenvectors().col(2), b = eig.eigenvectors().col(1);
	axis = Vector(a[0],a[1],a[2]);
	x = Vector(b[0],b[1],b[2]);
	y = ON_CrossProduct(axis,x);
	ON_BoundingBox box;
	for (auto q : p) {
	    auto d = q-base;
	    box.Set(Point(d*axis,d*x,d*y),true);
	}
	low = box.m_min.x;
	span = box.m_max.x-low;
	if (!(span > 0))
	    return false;
	base += x*box.Center().y+y*box.Center().z;
	end = base+axis*span;

	// Put the cut in the largest angular gap. Reject any triangle
	// crossing that ray, even if none of its vertices land on it.
	std::vector<double> angles;
	for (auto q : p)
	    angles.push_back(map(q).y);
	std::sort(angles.begin(),angles.end());
	double last = angles.back()-1, gap = 0, cut = 0;
	for (double t : angles) {
	    if (t-last > gap) {
		gap = t-last;
		cut = (t+last)*0.5;
	    }
	    last = t;
	}
	if (gap >= 0.5)
	    return false;
	x = x*std::cos(M_2PI*cut)+y*std::sin(M_2PI*cut);
	y = ON_CrossProduct(axis,x);
	bool first = true;
	for (const auto &t : m.faces) {
	    UV u = map(p[t[0]]), v = map(p[t[1]]), w = map(p[t[2]]);
	    const double area = cross(u,v,w);
	    if (first)
		flip = area < 0;
	    first = false;
	    if (!(std::abs(area) > guard) || flip != (area < 0) ||
		    std::max({u.y,v.y,w.y})-std::min({u.y,v.y,w.y}) >= 0.5)
		return false;
	}
	for (size_t i = 0; i < ring.size(); ++i) {
	    Point q = p[ring[i]], r = p[ring[(i+1)%ring.size()]];
	    for (int j = 0; j < divisions; ++j)
		outline.push_back(map(q+(r-q)*(double(j)/divisions)));
	}
	if (flip)
	    std::reverse(outline.begin(),outline.end());
	return simple();
    }


    // The seam must run from one winding rim to the opposite rim
    // (or pole) without crossing a cutout.
    bool layout(const bot_shell &m, const std::vector<Ring> &rings, double lift = 0, Ring *join = nullptr)
    {
	auto mean = [&](const Ring &r) {
	    Vector sum(0,0,0);
	    for (int i : r)
		sum += m.points[i]-m.points[r.front()];
	    return m.points[r.front()]+sum/double(r.size());
	};
	base = mean(rings.front());
	Eigen::Matrix3d cov = Eigen::Matrix3d::Zero();
	for (int i : rings.front()) {
	    auto d = m.points[i]-base;
	    Eigen::Vector3d v(d.x,d.y,d.z);
	    cov += v*v.transpose();
	}
	Eigen::SelfAdjointEigenSolver<Eigen::Matrix3d> eig(cov);
	if (eig.info() != Eigen::Success)
	    return false;
	const auto a = eig.eigenvectors().col(0);
	axis = Vector(a[0],a[1],a[2]);
	double extreme = 0;
	for (const auto &p : m.points) {
	    double h = (p-base)*axis;
	    if (std::abs(h) > std::abs(extreme))
		extreme = h;
	}
	if (extreme < 0)
	    axis = -axis;
	low = 0;
	double high = 0;
	for (size_t i = 0; i < m.points.size(); ++i) {
	    double h = (m.points[i]-base)*axis;
	    low = std::min(low,h);
	    if (h > high) {
		high = h;
		tip = int(i);
	    }
	}
	span = high-low;
	if (!(high > 0))
	    return false;
	end = m.points[tip];
	size_t other = 0;
	for (size_t i = 0; i < rings.size(); ++i) {
	    if (std::find(rings[i].begin(),rings[i].end(),tip) != rings[i].end()) {
		if (!i)
		    return false;
		other = i;
		end_vertices = rings[i].size();
		end = mean(rings[i]);
		tip = -1;
		break;
	    }
	}
	if (!((end-base)*axis > guard*span))
	    return false;
	if (lift > 0) {
	    if (tip < 0)
		return false;
	    span += lift;
	    end = base+axis*(low+span);
	}
	// Try each source corner as seam, maximizing clearance to
	// openings. A winding loop must turn monotonically exactly once.
	Vector best;
	double clearance = -1;
	if (join && (!other || rings.size() != 2))
	    return false;
	for (int v : rings[join ? other : 0]) {
	    auto d = m.points[v]-base;
	    auto ray = d-(end-base)*((d*axis)/((end-base)*axis));
	    if (!ray.Unitize())
		continue;
	    x = ray;
	    y = ON_CrossProduct(axis,x);
	    double score = 1;
	    for (size_t i = 1; i < rings.size(); ++i) {
		if (i == other)
		    continue;
		double last = map(m.points[rings[i].back()]).y;
		for (int j : rings[i]) {
		    double t = map(m.points[j]).y;
		    if (std::abs(last-t) >= 0.5)
			score = 0;
		    score = std::min({score,t,1-t});
		    last = t;
		}
	    }
	    if (score > clearance) {
		best = ray;
		clearance = score;
	    }
	    if (score >= 1)
		break;
	}
	if (!(clearance > guard))
	    return false;
	x = best;
	y = ON_CrossProduct(axis,x);
	Path lower, upper;
	for (size_t i = 0; i < rings.size(); ++i) {
	    Path path;
	    const auto &r = rings[i];
	    for (size_t k = 0; k < r.size(); ++k) {
		auto p = m.points[r[k]], q = m.points[r[(k+1)%r.size()]];
		const int samples = join && i == other ? 1 : divisions;
		for (int j = 0; j < samples; ++j) {
		    auto t = map(p+(q-p)*(double(j)/samples));
		    if (t.y > 1-guard)
			t.y = 0;
		    path.push_back(t);
		}
	    }
	    if (!i || i == other) {
		auto first = std::min_element(path.begin(),path.end(),[](UV p, UV q){ return p.y < q.y; });
		std::rotate(path.begin(),first,path.end());
		bool positive = path[1].y < path.back().y;
		if (!i)
		    flip = positive;
		else if (flip == positive)
		    return false;
		if (!positive)
		    std::reverse(path.begin()+1,path.end());
		for (size_t j = 1; j < path.size(); ++j)
		    if (!(path[j].y > path[j-1].y+guard))
			return false;
		// The joining rim needs one edge per clipped triangle.
		// Start the seam at one of its vertices, splitting
		// the opposite rim only.
		if (join && i == other) {
		    *join = r;
		    auto first_id = join->begin()+std::distance(path.begin(),first);
		    std::rotate(join->begin(),first_id,join->end());
		    if (!positive)
			std::reverse(join->begin()+1,join->end());
		}
		UV seam = path.front();
		if (seam.y > guard) {
		    if (join ? i == other : !i)
			return false;
		    const auto &p = path.back();
		    seam.x = p.x+(seam.x-p.x)*((1-p.y)/(1+seam.y-p.y));
		    path.insert(path.begin(),UV(seam.x,0));
		}
		path.front().y = 0;
		path.push_back(UV(seam.x,1));
		(i ? upper : lower) = std::move(path);
	    } else {
		double area = 0;
		UV prev = path.back();
		for (auto q : path) {
		    area += cross(UV(0,0),prev,q);
		    prev = q;
		}
		if (std::abs(area) <= guard)
		    return false;
		if (area > 0)
		    std::reverse(path.begin()+1,path.end());
		rims.push_back(std::move(path));
	    }
	}
	if (tip >= 0)
	    upper = {UV(1,0),UV(1,1)};
	outline.push_back(lower.front());
	outline.insert(outline.end(),upper.begin(),upper.end());
	outline.insert(outline.end(),lower.rbegin(),lower.rend()-1);
	if (!(outline[0].x < outline[1].x))
	    return false;
	return simple();
    }

    bool simple() const
    {
	std::vector<std::pair<UV,UV>> edges;
	auto append = [&](const Path &loop) {
	    UV p = loop.back();
	    for (auto q : loop) {
		if (p.DistanceTo(q) <= guard)
		    return false;
		for (const auto &e : edges) {
		    if (e.first.DistanceTo(q) <= guard || e.second.DistanceTo(p) <= guard)
			continue;
		    auto apart = [](UV w, UV v, UV b, UV c) {
			double u = cross(w,v,b), t = cross(w,v,c);
			return std::min(u,t) > guard || std::max(u,t) < -guard;
		    };
		    if (!apart(p,q,e.first,e.second) && !apart(e.first,e.second,p,q)) {
			bool gap = false;
			for (int k = 0; k < 2; ++k)
			    gap |= std::max(p[k],q[k])+guard < std::min(e.first[k],e.second[k]) ||
				std::max(e.first[k],e.second[k])+guard < std::min(p[k],q[k]);
			if (!gap)
			    return false;
		    }
		}
		edges.emplace_back(p,q);
		p = q;
	    }
	    return true;
	};
	if (!append(outline))
	    return false;
	for (const auto &hole : rims) {
	    if (!inside(outline,hole.front()) || !append(hole))
		return false;
	    for (const auto &second : rims)
		if (&hole != &second && inside(second,hole.front()))
		    return false;
	}
	return true;
    }
};

// Solve only the transverse coordinates. Exact monotone station
// coordinates prevent different sections from meeting. At a pole use
// quadratic station spacing and eliminate the last control row.
static std::unique_ptr<ON_NurbsSurface>
solve(const bot_shell &m, const Frame &frame, const std::map<Edge,int> &left, int nu, int nv)
{
    using Sparse = Eigen::SparseMatrix<double>;
    const bool pole = frame.tip >= 0;
    const int rows = nu+degree, count = (rows-int(pole))*nv;
    Sparse matrix(count,count);
    matrix.reserve(Eigen::VectorXi::Constant(count,64));
    Net rhs = Net::Zero(count,2);
    auto basis = [&](int i, int j, double w, auto insert) {
	j %= nv;
	if (pole && i == rows-1) {
	    insert((i-2)*nv+j,-w);
	    insert((i-1)*nv+j,-4*w);
	} else {
	    insert(i*nv+j,w);
	}
    };
    auto equation = [&](auto terms, double weight, Vector target) {
	std::array<std::pair<int,double>,row_capacity> row;
	int n = 0;
	terms([&](int index, double w) { row[n++] = {index,w}; });
	for (int i = 0; i < n; ++i) {
	    const int k = row[i].first;
	    double a = weight*row[i].second;
	    rhs(k,0) += a*(target*frame.x);
	    rhs(k,1) += a*(target*frame.y);
	    for (int j = 0; j < n; ++j)
		matrix.coeffRef(k,row[j].first) += a*row[j].second;
	}
    };
    auto sample = [&](Point p, double w) {
	const auto t = frame.map(p);
	const Basis u(t.x,nu), v(t.y,nv);
	equation([&](auto add) {
	    for (int i = 0; i <= degree; ++i)
		for (int j = 0; j <= degree; ++j)
		    basis(u.first+i,v.first+j,u.w[i]*v.w[j],add);
	},w,p-frame.end);
    };
    for (const auto &p : m.points)
	sample(p,1);
    for (const auto &e : left) {
	int a = e.first.first, b = e.first.second;
	bool rim = !left.count({b,a});
	if (!rim && a > b)
	    continue;
	const auto &p = m.points[a], &q = m.points[b];
	for (int j = 0; j < divisions; ++j) {
	    const double w = (j ? 1 : 0)+(rim ? divisions : 0);
	    if (w > 0)
		sample(p+(q-p)*(double(j)/divisions),w);
	}
    }
    for (const auto &t : m.faces) {
	Point p = (m.points[t[0]]+m.points[t[1]]+m.points[t[2]])/3.0;
	sample(p,1);
	for (int i : t)
	    sample((p+m.points[i])*0.5,1);
    }
    constexpr double fairness = 0.002;
    for (int i = 0; i < rows; ++i)
	for (int j = 0; j < nv; ++j)
	    for (int d = 0; d < 2; ++d) {
		if (!d && i+2 >= rows)
		    continue;
		equation([&](auto add) {
		    for (int k = 0; k <= 2; ++k)
			basis(i+(d ? 0 : k),j+(d ? k : 0),k == 1 ? -2 : 1,add);
		},fairness,Vector(0,0,0));
	    }
    matrix.makeCompressed();
    Eigen::SimplicialLDLT<Sparse> factor(matrix);
    if (factor.info() != Eigen::Success)
	return nullptr;
    const Net result = factor.solve(rhs);
    if (factor.info() != Eigen::Success || !result.allFinite())
	return nullptr;
    auto offset = [&](int i, int j) {
	const int k = i*nv+j;
	return frame.x*result(k,0)+frame.y*result(k,1);
    };
    // Project the limiting tangent fan onto its first Fourier mode
    // for a single tangent plane with an elliptical section.
    Vector cosine(0,0,0), sine(0,0,0);
    if (pole) {
	for (int j = 0; j < nv; ++j) {
	    const Vector t = (offset(nu,j)+offset(nu+1,j)*2)*(2.0/nv);
	    cosine += t*std::cos(M_2PI*j/nv);
	    sine += t*std::sin(M_2PI*j/nv);
	}
	if (!(ON_CrossProduct(cosine,sine)*frame.axis > 0))
	    return nullptr;
    }
    auto s = std::make_unique<ON_NurbsSurface>(3,false,degree+1,degree+1,rows,nv+degree);
    for (int d = 0; d < 2; ++d)
	for (int i = 0; i < s->KnotCount(d); ++i)
	    s->SetKnot(d,i,double(i-degree+1)/(d ? nv : nu));
    for (int i = 0; i < rows; ++i) {
	double u = double(i-1)/nu;
	double axial = frame.low+frame.span*(pole ? u*(2-u)+1.0/(3*nu*nu) : u);
	const auto p = frame.end+frame.axis*(axial-(frame.end-frame.base)*frame.axis);
	for (int j = 0; j < nv+degree; ++j) {
	    int k = j%nv;
	    Vector d;
	    if (pole && i >= nu) {
		const double angle = M_2PI*k/nv;
		d = (cosine*std::cos(angle)+sine*std::sin(angle))*(nu+1-i);
	    } else {
		d = offset(i,k);
	    }
	    s->SetCV(i,j,p+d);
	}
    }
    if (!s->ClampEnd(0,2))
	return nullptr;
    if (pole)
	for (int j = 0; j < nv+degree; ++j)
	    s->SetCV(rows-1,j,frame.end);
    if (!s->IsValid() || !s->IsPeriodic(1))
	return nullptr;
    return s;
}


// Certify both directed distances independently. Nearest-point
// iteration only supplies a witness. Failure to find one can reject a
// candidate, but cannot make an out-of-budget candidate pass.
struct Check {
    const Frame &frame;
    const bot_shell &mesh;
    const ON_NurbsSurface &surface;
    double limit;
    double bound = 0;
    int work = 0;
    static constexpr int max_nodes = 8000000;
    static constexpr int depth = 32;

    double witness(Point q, double goal) const
    {
	auto uv = frame.map(q);
	double best = ON_DBL_MAX;
	constexpr int iterations = 6;
	for (int k = 0; k < iterations; ++k) {
	    Point p;
	    Vector a, b;
	    if (!surface.Ev1Der(uv.x,uv.y,p,a,b))
		break;
	    double d = p.DistanceTo(q);
	    if (d < best && frame.retained(uv)) {
		best = d;
		if (best <= goal)
		    break;
	    }
	    auto r = q-p;
	    double aa = a*a, ab = a*b, bb = b*b, det = aa*bb-ab*ab;
	    if (!(det > guard*aa*bb))
		break;
	    uv.x = std::clamp(uv.x+((r*a)*bb-(r*b)*ab)/det,0.0,1.0);
	    uv.y += ((r*b)*aa-(r*a)*ab)/det;
	    uv.y -= std::floor(uv.y);
	}
	if (best > goal) {
	    // Include the actual trim, never a point behind a window.
	    double nearest = ON_DBL_MAX;
	    UV closest(0,0);
	    auto visit = [&](const Path &path) {
		UV a = path.back();
		for (auto b : path) {
		    auto e = b-a;
		    UV t = a+e*std::clamp(((uv-a)*e)/(e*e),0.0,1.0);
		    double gap = t.DistanceTo(uv);
		    if (gap < nearest) {
			closest = t;
			nearest = gap;
		    }
		    a = b;
		}
	    };
	    visit(frame.outline);
	    for (const auto &hole : frame.rims)
		visit(hole);
	    best = std::min(best,q.DistanceTo(surface.PointAt(closest.x,closest.y)));
	}
	return best;
    }

    bool triangle(Point a, Point b, Point c, int remaining)
    {
	if (++work > max_nodes)
	    return false;
	Point p = (a+b+c)/3.0;
	double radius = std::max({p.DistanceTo(a),p.DistanceTo(b),p.DistanceTo(c)});
	if (radius < limit) {
	    double d = witness(p,limit-radius);
	    if (d+radius <= limit) {
		bound = std::max(bound,d+radius);
		return true;
	    }
	    if (!(d <= limit))
		return false;
	}
	if (!remaining)
	    return false;
	if (a.DistanceTo(c) > a.DistanceTo(b))
	    std::swap(b,c);
	if (b.DistanceTo(c) > a.DistanceTo(b))
	    std::swap(a,c);
	Point mid = (a+b)*0.5;
	return triangle(a,mid,c,remaining-1) && triangle(mid,b,c,remaining-1);
    }

    // If the center is outside, a trim-free rectangle is entirely
    // excluded. Keep ambiguous cells and subdivide at the trim.
    bool excluded(UV lo, UV hi) const
    {
	if (frame.retained((lo+hi)*0.5))
	    return false;
	auto crosses = [&](const Path &path) {
	    UV a = path.back();
	    for (auto b : path) {
		double first = 0, last = 1;
		for (int i = 0; i < 2; ++i) {
		    if (std::max(a[i],b[i]) < lo[i]-guard || std::min(a[i],b[i]) > hi[i]+guard) {
			first = 2;
			break;
		    }
		    double d = b[i]-a[i];
		    if (std::abs(d) <= guard)
			continue;
		    double t = (lo[i]-guard-a[i])/d, u = (hi[i]+guard-a[i])/d;
		    first = std::max(first,std::min(t,u));
		    last = std::min(last,std::max(t,u));
		}
		if (first <= last+guard)
		    return true;
		a = b;
	    }
	    return false;
	};
	if (crosses(frame.outline))
	    return false;
	for (const auto &path : frame.rims)
	    if (crosses(path))
		return false;
	return true;
    }

    bool cell(const ON_BezierSurface &s, UV lo, UV hi, const Ring &nearby, int remaining)
    {
	if (++work > max_nodes)
	    return false;
	if (excluded(lo,hi))
	    return true;
	// Distance to one convex triangle is convex. If the entire
	// control hull is close to one triangle we can stop here.
	Point cv[degree+1][degree+1];
	double length[2] = {};
	for (int i = 0; i <= degree; ++i)
	    for (int j = 0; j <= degree; ++j) {
		if (!s.GetCV(i,j,cv[i][j]))
		    return false;
		if (i)
		    length[0] = std::max(length[0],cv[i][j].DistanceTo(cv[i-1][j]));
		if (j)
		    length[1] = std::max(length[1],cv[i][j].DistanceTo(cv[i][j-1]));
	    }
	for (int f : nearby) {
	    const auto &t = mesh.faces[f];
	    double peak = 0;
	    for (const auto &row : cv) {
		for (const auto &p : row) {
		    double d = bg_tri_closest_pt(nullptr,p,mesh.points[t[0]],mesh.points[t[1]],mesh.points[t[2]]);
		    if (!std::isfinite(d))
			return false;
		    peak = std::max(peak,d);
		    if (peak > limit)
			break;
		}
		if (peak > limit)
		    break;
	    }
	    if (peak <= limit) {
		bound = std::max(bound,peak);
		return true;
	    }
	}
	if (!remaining || nearby.empty())
	    return false;
	int dir = length[0] > length[1] ? 0 : 1;
	ON_BezierSurface first, last;
	if (!s.Split(dir,0.5,first,last))
	    return false;
	auto midhi = hi, midlo = lo;
	midhi[dir] = midlo[dir] = (lo[dir]+hi[dir])*0.5;
	return cell(first,lo,midhi,nearby,remaining-1) && cell(last,midlo,hi,nearby,remaining-1);
    }

    bool check(int nu, int nv)
    {
	std::vector<ON_BoundingBox> boxes;
	for (const auto &t : mesh.faces) {
	    ON_BoundingBox box;
	    for (int i : t)
		box.Set(mesh.points[i],true);
	    boxes.push_back(box);
	}
	double winding = 0;
	for (int i = 0; i < nu; ++i)
	    for (int j = 0; j < nv; ++j) {
		ON_BezierSurface s;
		if (!surface.ConvertSpanToBezier(i,j,s))
		    return false;
		ON_BoundingBox box;
		// The section position (relative to the linear center)
		// and its angular derivative lie in their control hulls.
		// A strictly positive oriented cross product rules out
		// local reversals. The last collapsed row contributes zero.
		Vector ray[degree+1][degree+1];
		int rows = degree+1-int(frame.tip >= 0 && i+1 == nu);
		for (int u = 0; u <= degree; ++u)
		    for (int v = 0; v <= degree; ++v) {
			Point p;
			if (!s.GetCV(u,v,p))
			    return false;
			box.Set(p,true);
			const auto d = p-frame.base;
			auto line = frame.end-frame.base;
			ray[u][v] = d-line*((d*frame.axis)/(line*frame.axis));
		    }
		for (int u = 0; u < rows; ++u)
		    for (int v = 0; v <= degree; ++v)
			for (int a = 0; a < rows; ++a)
			    for (int b = 0; b < degree; ++b)
				if (!(ON_CrossProduct(ray[u][v],ray[a][b+1]-ray[a][b])*frame.axis > 0))
				    return false;
		// Strict angular progress gives the same winding at
		// every regular station. Exclude multiple covers.
		if (!i) {
		    const auto &a = ray[0][0], &b = ray[0][degree];
		    winding += std::atan2(ON_CrossProduct(a,b)*frame.axis,a*b);
		    if (j+1 == nv && !NEAR_EQUAL(winding,M_2PI,ON_SQRT_EPSILON))
			return false;
		}
		Ring nearby;
		for (size_t k = 0; k < boxes.size(); ++k)
		    if (box.MinimumDistanceTo(boxes[k]) <= limit)
			nearby.push_back(int(k));
		if (!cell(s,UV(double(i)/nu,double(j)/nv),UV(double(i+1)/nu,double(j+1)/nv),nearby,depth))
		    return false;
	    }
	for (const auto &t : mesh.faces)
	    if (!triangle(mesh.points[t[0]],mesh.points[t[1]],mesh.points[t[2]],depth))
		return false;
	return true;
    }
};


// Each linear UV segment restricts a bicubic span to degree at most
// six. Use the same breakpoints and parameter intervals on both curves.
static bool
assemble(ON_Brep &b, std::unique_ptr<ON_NurbsSurface> surface, const Frame &f, double tol)
{
    const auto &s = *surface;
    auto &face = b.NewFace(b.AddSurface(surface.release()));
    static const Net inverse = bernstein_inverse();
    auto loop = [&](const Path &path, bool outer) {
	auto &l = b.NewLoop(outer ? ON_BrepLoop::outer : ON_BrepLoop::inner,face);
	int start = -1, previous = -1, seam = -1;
	for (size_t k = 0; k < path.size(); ++k) {
	    const UV a = path[k], z = path[(k+1)%path.size()];
	    const bool outgoing = outer && !f.open_sector && !k;
	    const bool coming = outer && !f.open_sector && a.y > 1-guard && z.y > 1-guard;
	    const bool singular = outer && f.tip >= 0 && k == 1;
	    auto trim = std::make_unique<ON_LineCurve>(a,z);
	    trim->SetDomain(0,1);
	    int c2 = b.AddTrimCurve(trim.release());
	    if (singular) {
		b.NewSingularTrim(b.m_V[previous],l,ON_Surface::E_iso,c2);
		continue;
	    }
	    if (coming) {
		if (seam < 0)
		    return false;
		b.NewTrim(b.m_E[seam],true,l,c2);
		previous = start;
		continue;
	    }
	    std::set<double> cuts{0,1};
	    for (int d = 0; d < 2; ++d)
		for (int j = 0; j < s.KnotCount(d); ++j) {
		    const double knot = s.Knot(d,j);
		    // Avoid numerically empty end spans at coincident
		    // trim vertices and support knots.
		    if (knot > std::min(a[d],z[d])+guard && knot < std::max(a[d],z[d])-guard)
			cuts.insert((knot-a[d])/(z[d]-a[d]));
		}
	    int count = int(cuts.size()-1)*arc_degree+1;
	    auto curve = std::make_unique<ON_NurbsCurve>(3,false,arc_degree+1,count);
	    int index = 0;
	    for (auto it = cuts.begin(); it != cuts.end(); ++it) {
		for (int j = 0; j < arc_degree; ++j)
		    curve->SetKnot(index+j,*it);
		if (std::next(it) == cuts.end())
		    break;
		ON_Interval range(*it,*std::next(it));
		Net samples(arc_degree+1,3);
		Point origin = s.PointAt(a.x,a.y);
		for (int j = 0; j <= arc_degree; ++j) {
		    UV uv = a+(z-a)*range.ParameterAt(double(j)/arc_degree);
		    auto d = s.PointAt(uv.x,uv.y)-origin;
		    samples.row(j) << d.x,d.y,d.z;
		}
		Net cv = inverse*samples;
		for (int j = 0; j <= arc_degree; ++j)
		    curve->SetCV(index+j,origin+Vector(cv(j,0),cv(j,1),cv(j,2)));
		index += arc_degree;
	    }
	    if (!curve->IsValid())
		return false;
	    if (!k)
		start = previous = b.NewVertex(curve->PointAtStart(),tol).m_vertex_index;
	    const bool close = k+1 == path.size();
	    const bool end_ring = outer && !f.open_sector && f.tip < 0 && z.y > 1-guard;
	    int last = close ? start : (end_ring ? b.m_E[seam].m_vi[1] :
		    b.NewVertex(curve->PointAtEnd(),tol).m_vertex_index);
	    int c3 = b.AddEdgeCurve(curve.release());
	    int id = b.NewEdge(b.m_V[previous],b.m_V[last],c3,nullptr,tol).m_edge_index;
	    if (outgoing)
		seam = id;
	    b.NewTrim(b.m_E[id],false,l,c2);
	    previous = last;
	}
	return true;
    };
    if (!loop(f.outline,true))
	return false;
    for (const auto &hole : f.rims)
	if (!loop(hole,false))
	    return false;
    for (int i = 0; i < b.m_T.Count(); ++i)
	b.m_T[i].m_tolerance[0] = b.m_T[i].m_tolerance[1] = tol;
    b.SetTolerancesBoxesAndFlags(false,false,false,false);
    if (f.flip)
	b.Flip();
    return brep_set_edge_endpoint_tolerances(b,tol) && b.IsValid();
}

} // namespace

bool
bot_fit_periodic(ON_Brep &out, const Connectivity &top,
	double limit, double tol, bool allow_pole_turns, double &bound, std::vector<int> *join)
{
    const auto &mesh = top.mesh;
    const auto &left = top.left;
    const auto &creases = top.sharp;
    if (!allow_pole_turns && !creases.empty())
	return false;
    std::map<int,int> next;
    for (const auto &e : left) {
	int a = e.first.first, b = e.first.second;
	if (!left.count({b,a}) && !next.emplace(a,b).second)
	    return false;
    }
    if (next.empty())
	return false;
    std::vector<Ring> rings;
    const size_t edges = (left.size()+next.size())/2;
    double longest = 0;
    while (!next.empty()) {
	Ring r;
	int a = next.begin()->first;
	double length = 0;
	do {
	    auto it = next.find(a);
	    if (it == next.end())
		return false;
	    r.push_back(a);
	    length += mesh.points[a].DistanceTo(mesh.points[it->second]);
	    a = it->second;
	    next.erase(it);
	} while (a != r.front());
	rings.push_back(std::move(r));
	if (length > longest) {
	    std::swap(rings.front(),rings.back());
	    longest = length;
	}
    }
    if (mesh.points.size()+mesh.faces.size()+rings.size() != edges+2)
	return false;
    if (join) {
	// Nearly cylindrical bands can have equal rim lengths.
	// Always parameterize from the original rim towards the cut.
	if (join->empty() || rings.size() != 2)
	    return false;
	if (std::find(rings[0].begin(),rings[0].end(),join->front()) != rings[0].end())
	    std::swap(rings[0],rings[1]);
	if (std::set<int>(rings[1].begin(),rings[1].end()) != std::set<int>(join->begin(),join->end()))
	    return false;
    }
    Frame frame;
    const bool original = frame.layout(mesh,rings,0,join);
    if (!original && (!creases.empty() || rings.size() != 1))
	return false;
    // Only turns on spokes at the singularity or their immediate
    // continuation can be a consequence of coarse polar sampling.
    std::set<int> spokes;
    for (auto e : creases) {
	if (e.first == frame.tip)
	    spokes.insert(e.second);
	if (e.second == frame.tip)
	    spokes.insert(e.first);
    }
    for (auto e : creases)
	if (!spokes.count(e.first) && !spokes.count(e.second))
	    return false;

    auto attempt = [&](int nu, int nv) {
	constexpr size_t bicubic_controls = (degree+1)*(degree+1);
	if (size_t((nu+degree)*(nv+degree)) > bicubic_controls*mesh.faces.size())
	    return false;
	auto surface = solve(mesh,frame,left,nu,nv);
	if (!surface)
	    return false;
	Check check{frame,mesh,*surface,limit-tol};
	for (const auto &p : mesh.points)
	    if (check.witness(p,check.limit) > check.limit)
		return false;
	auto mapped = [&](int i) {
	    auto uv = frame.map(mesh.points[i]);
	    return surface->PointAt(uv.x,uv.y);
	};
	for (auto e : creases) {
	    for (auto side : {e,Edge(e.second,e.first)}) {
		int f = left.at(side);
		auto t = mesh.faces[f];
		auto a = mapped(t[0]), b = mapped(t[1]), c = mapped(t[2]);
		auto n = ON_CrossProduct(b-a,c-a);
		if (!n.Unitize() || n*top.normals[f] <= 0 ||
			(n-top.normals[f]).Length()*mesh.points[e.first].DistanceTo(mesh.points[e.second]) > 2*limit)
		    return false;
	    }
	}
	if (!check.check(nu,nv))
	    return false;
	bound = check.bound+tol;
	ON_Brep candidate;
	if (!assemble(candidate,std::move(surface),frame,tol))
	    return false;
	out = candidate;
	return true;
    };
    constexpr int max_spans = 48, angular_margin = 8;
    if (original) {
	if (frame.tip < 0) {
	    // Sample angular resolution from both rims on sleeves.
	    int around = int((rings[0].size()+frame.end_vertices+1)/2);
	    around = std::clamp(((around+divisions-1)/divisions)*divisions,angular_margin,2*max_spans);
	    for (int n : {3,6,12})
		if (attempt(n,around))
		    return true;
	}
	for (int n : {2,4,8,16,24,32,40,max_spans})
	    if (attempt(n,n+angular_margin))
		return true;
    }
    if (!creases.empty() || rings.size() != 1)
	return false;

    // On a broad, sparsely sampled crown, the highest vertex can
    // be well off axis. Try a centered pole just above the last
    // station so that several distinct maxima need not coincide.
    // Leave a quarter of the allowance for angular approximation.
    // The original two distance checks still apply to the whole cap.
    frame = Frame{};
    constexpr double lift = 0.75;
    if (frame.layout(mesh,rings,lift*(limit-tol))) {
	const int around = std::clamp(int(rings.front().size()/divisions)*divisions,angular_margin,2*max_spans);
	for (int n : {4,8,12})
	    if (attempt(n,around))
		return true;
    }

    frame = Frame{};
    if (frame.sector(mesh,rings.front())) {
	// Allocate more detail around the profile than along the sweep.
	for (int n : {16,24,32,max_spans})
	    for (int k : {3,6,10})
		if (attempt(k,n))
		    return true;
    }
    return false;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
