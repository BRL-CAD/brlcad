/*                  B R E P _ S E C T I O N . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
/** @file brep_section.cpp
 * Section a triangulated annulus independently of its diagonals.
 */
#include "common.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <map>
#include <set>

#include <Eigen/Cholesky>
#include "bg/pca.h"
#include "brep_loft.h"

namespace {

using namespace bot_loft;
using Point = ON_3dPoint;
using Vec = ON_3dVector;
using UV = ON_2dPoint;
using Ring = std::vector<int>;
using Axis = std::vector<double>;

struct Site {
    UV uv;
    Point point;
};

using Polygon = std::vector<Site>;

struct Facet {
    std::array<Site,3> corners;
    Vec normal;
};

double
area(UV a, UV b, UV c)
{
    return (b.x-a.x)*(c.y-a.y)-(b.y-a.y)*(c.x-a.x);
}

// Weight the rim by length so an asymmetrically subdivided segment
// has no influence on the section axis.
Point
center(const bot_shell &mesh, const Ring &rim)
{
    const Point &o = mesh.points[rim.front()];
    Vec sum(0,0,0);
    double length = 0;
    int a = rim.back();
    for (int b : rim) {
	const Point &p = mesh.points[a], &q = mesh.points[b];
	const double d = p.DistanceTo(q);
	sum += d*((p-o)+(q-o));
	length += d;
	a = b;
    }
    return o+sum/(2*length);
}

struct Sweep {
    std::map<int,UV> uv;
    Ring rims[2];
    std::vector<Facet> facets;
    Axis u;

    bool outline(const Connectivity &top, const Ring &group)
    {
	const auto &m = top.mesh;
	std::map<int,int> next;
	const std::set<int> members(group.begin(),group.end());
	for (int f : group) {
	    const auto &t = m.faces[f];
	    int a = t.back();
	    for (int b : t) {
		uv.emplace(a,UV(0,0));
		auto it = top.left.find({b,a});
		if (it == top.left.end() || !members.count(it->second)) {
		    if (!next.emplace(a,b).second)
			return false;
		} else if (top.sharp.count(std::minmax(a,b))) {
		    return false;
		}
		a = b;
	    }
	}
	// Euler characteristic zero, two disjoint boundary cycles.
	if (2*uv.size() != group.size()+next.size())
	    return false;
	for (auto &rim : rims) {
	    if (next.empty())
		return false;
	    int a = next.begin()->first;
	    do {
		auto it = next.find(a);
		if (it == next.end())
		    return false;
		rim.push_back(a);
		a = it->second;
		next.erase(it);
	    } while (a != rim.front());
	    if (rim.size() < 3)
		return false;
	}
	std::reverse(rims[1].begin(),rims[1].end());
	return next.empty();
    }

    // Fix each rim by chord length and relax the interior on the
    // unrolled cylinder. Inverse edge lengths weight short edges more
    // heavily. Unwrap each neighbor relative to the current vertex
    // so a seam crossing does not pull it toward the opposite side.
    bool relax(const bot_shell &mesh, const Ring &group)
    {
	const auto &points = mesh.points;
	std::set<int> fixed;
	for (const auto &rim : rims) {
	    int last = rim.front();
	    double length = 0;
	    for (int id : rim) {
		fixed.insert(id);
		length += points[last].DistanceTo(points[id]);
		uv.at(id).x = length;
		last = id;
	    }
	    length += points[last].DistanceTo(points[rim.front()]);
	    if (!(length > 0))
		return false;
	    for (int id : rim)
		uv.at(id).x /= length;
	}
	// Each oriented half-edge occurs just once around an interior vertex.
	struct Neighbor {
	    const UV *point;
	    double weight;
	};
	std::map<int,std::vector<Neighbor>> neighbors;
	for (int f : group) {
	    const auto &tri = mesh.faces[f];
	    int a = tri.back();
	    for (int b : tri) {
		if (!fixed.count(a)) {
		    const double d = points[a].DistanceTo(points[b]);
		    if (!(d > 0))
			return false;
		    neighbors[a].push_back({&uv.at(b),1/d});
		}
		a = b;
	    }
	}
	// This is a proposal only. A bounded iteration still needs
	// positive lifts, a distance certificate and regular spans.
	constexpr int max_sweeps = 250;
	for (int step = 0; step < max_sweeps; ++step) {
	    double movement = 0;
	    for (const auto &entry : neighbors) {
		auto &p = uv.at(entry.first);
		UV sum(0,0);
		double total = 0;
		for (const auto &n : entry.second) {
		    const auto &q = *n.point;
		    sum.x += (q.x-std::round(q.x-p.x))*n.weight;
		    sum.y += q.y*n.weight;
		    total += n.weight;
		}
		UV next(sum.x/total,sum.y/total);
		if (!next.IsValid())
		    return false;
		movement = std::max(movement,p.DistanceTo(next));
		p = next;
		p.x -= std::floor(p.x);
	    }
	    if (movement <= ON_SQRT_EPSILON)
		break;
	}
	return true;
    }

    bool map(const Connectivity &top, const Ring &group, double tol, bool harmonic)
    {
	const auto &m = top.mesh;
	const auto &points = m.points;
	const auto origin = center(m,rims[0]);
	const Vec path = center(m,rims[1])-origin;
	Vec direction(0,0,0);
	bg_pca_accumulator moments = BG_PCA_ACCUMULATOR_INIT;
	int a = rims[0].back();
	for (int b : rims[0]) {
	    if (bg_pca_accumulator_add(&moments,points[b]) != BRLCAD_OK)
		return false;
	    direction += ON_CrossProduct(points[a]-origin,points[b]-origin);
	    a = b;
	}
	bg_pca_frame frame;
	if (bg_pca_accumulator_frame(&frame,&moments) != BRLCAD_OK)
	    return false;
	Vec axis(frame.zaxis);
	if (axis*direction < 0)
	    axis = -axis;
	if (!(std::abs(axis*path) > tol))
	    return false;
	Vec x = points[rims[0].front()]-origin;
	x -= (x*axis)*axis;
	if (!x.Unitize())
	    return false;
	const Vec y = ON_CrossProduct(axis,x);
	for (auto &entry : uv)
	    entry.second.y = ((points[entry.first]-origin)*axis)/(path*axis);
	for (int j : {0,1})
	    for (int id : rims[j])
		uv.at(id).y = j;
	for (auto &entry : uv) {
	    auto &p = entry.second;
	    if (harmonic)
		p.y = std::clamp(p.y,0.0,1.0);
	    if (!(p.y >= 0 && p.y <= 1))
		return false;
	    const Vec r = (points[entry.first]-origin)-p.y*path;
	    if (!(std::hypot(r*x,r*y) > tol))
		return false;
	    p.x = std::atan2(r*y,r*x)/M_2PI;
	}

	// Both ends of the seam must be existing vertices. Shear the
	// angular coordinate continuously to meet the closest exit.
	auto &end = rims[1];
	auto first = std::min_element(end.begin(),end.end(),[&](int i, int j) {
	    return std::abs(uv.at(i).x) < std::abs(uv.at(j).x);
	});
	std::rotate(end.begin(),first,end.end());
	const double shift = uv.at(end.front()).x;
	for (auto &entry : uv) {
	    auto &p = entry.second;
	    p.x -= shift*p.y;
	    p.x -= std::floor(p.x);
	}
	if (harmonic && !relax(m,group))
	    return false;
	std::set<double> knots{0,1};
	for (auto &rim : rims) {
	    uv.at(rim.front()).x = 0;
	    double last = -1;
	    for (int id : rim) {
		auto &s = uv.at(id).x;
		auto it = knots.lower_bound(s);
		if (*it-s < ON_SQRT_EPSILON)
		    s = *it;
		else if (it != knots.begin() && s-*std::prev(it) < ON_SQRT_EPSILON)
		    s = *std::prev(it);
		if (!(s > last && s < 1))
		    return false;
		knots.insert(s);
		last = s;
	    }
	}
	u.assign(knots.begin(),knots.end());

	return lift(top,group);
    }

    // Pair mutual nearest breaks. Neither rim may skip over a
    // neighbor, and a break already common to both stays fixed.
    // The two end polygons remain unchanged in model space.
    bool align(const Connectivity &top, const Ring &group, bot_section_maps &maps)
    {
	for (int side : {0,1}) {
	    auto &m = maps[side];
	    for (int id : rims[side])
		m.original.push_back(uv.at(id).x);
	    m.original.push_back(1);
	    m.fitted = m.original;
	}
	auto nearest = [](const Axis &a, double t) -> size_t {
	    auto it = std::lower_bound(a.begin()+1,a.end(),t);
	    if (t-*(it-1) <= *it-t)
		--it;
	    return it-a.begin();
	};
	const auto &a = maps[0].original, &b = maps[1].original;
	bool moved = false;
	for (size_t i = 1; i+1 < a.size(); ++i) {
	    size_t j = nearest(b,a[i]);
	    if (!j || j+1 == b.size() || nearest(a,b[j]) != i || EQUAL(a[i],b[j]))
		continue;
	    const double mid = (a[i]+b[j])/2;
	    maps[0].fitted[i] = maps[1].fitted[j] = mid;
	    moved = true;
	}
	if (!moved)
	    return false;
	std::set<double> knots{0,1};
	for (int side : {0,1}) {
	    const auto &fit = maps[side].fitted;
	    for (size_t i = 0; i < rims[side].size(); ++i) {
		if (!(fit[i+1]-fit[i] >= ON_SQRT_EPSILON))
		    return false;
		uv.at(rims[side][i]).x = fit[i];
		knots.insert(fit[i]);
	    }
	}
	if (knots.size() >= u.size())
	    return false;
	u.assign(knots.begin(),knots.end());
	facets.clear();
	return lift(top,group);
    }

    bool lift(const Connectivity &top, const Ring &group)
    {
	const auto &m = top.mesh;
	const auto &points = m.points;
	// Lift each triangle to the covering strip. The two boundary
	// cycles wind once. Consistent edge lifts and positive Jacobians
	// make this a degree-one map, including across the cut.
	for (int f : group) {
	    Facet t;
	    t.normal = top.normals[f];
	    auto &p = t.corners;
	    for (int j = 0; j < 3; ++j) {
		const int id = m.faces[f][j];
		p[j] = {uv.at(id),points[id]};
		p[j].uv.x -= std::round(p[j].uv.x-p[0].uv.x);
	    }
	    for (int j = 0; j < 3; ++j)
		if (!(std::abs(p[j].uv.x-p[(j+1)%3].uv.x) < 0.5))
		    return false;
	    if (!(area(p[0].uv,p[1].uv,p[2].uv) > ON_EPSILON))
		return false;
	    facets.push_back(t);
	    const double lo = std::min({p[0].uv.x,p[1].uv.x,p[2].uv.x});
	    const double hi = std::max({p[0].uv.x,p[1].uv.x,p[2].uv.x});
	    if (lo < 0 || hi > 1) {
		for (auto &q : p)
		    q.uv.x += lo < 0 ? 1 : -1;
		facets.push_back(t);
	    }
	}
	return true;
    }
};

// Split in parameter space, carrying the exact affine source point.
// Intermediate station contours cut through triangles and can have
// a different number of segments at every station.
Polygon
clip(const Polygon &in, int d, double cut, bool above)
{
    Polygon out;
    if (in.empty())
	return out;
    auto a = in.back();
    for (auto b : in) {
	const double x = a.uv[d]-cut, y = b.uv[d]-cut;
	if ((x < 0 && y > 0) || (x > 0 && y < 0)) {
	    const double t = x/(x-y);
	    auto p = a.uv+t*(b.uv-a.uv);
	    p[d] = cut;
	    out.push_back({p,a.point+t*(b.point-a.point)});
	}
	if (above ? y >= 0 : y <= 0)
	    out.push_back(b);
	a = b;
    }
    return out;
}

// A span can meet several triangles. Work in its own unit square
// and carry the source point with each vertex through every cut.
bool
linear_cell(const Polygon &part, Point p, Vec x, Vec y, Vec twist, Vec n, double limit, double &peak)
{
    // The normal is affine. Its projection need only be positive
    // on the clipped triangle, whose vertices determine its minimum.
    for (const auto &site : part) {
	const auto &q = site.uv;
	if (!(ON_CrossProduct(x+q.y*twist,y+q.x*twist)*n > 0))
	    return false;
    }
    auto delta = [&](const Site &q) { return (p-q.point)+x*q.uv.x+y*q.uv.y+twist*(q.uv.x*q.uv.y); };
    auto prev = part.back().uv;
    auto last = delta(part.back());
    // Bilinear minus affine is harmonic, so its norm is bounded
    // on the polygon boundary. There the difference is quadratic.
    // Bound each edge by its three Bernstein controls.
    for (const auto &site : part) {
	auto q = site.uv;
	auto d = delta(site);
	auto mid = 0.5*(last+d-twist*((q.x-prev.x)*(q.y-prev.y)));
	peak = std::max({peak,d.Length(),mid.Length()});
	if (!(peak <= limit))
	    return false;
	prev = q;
	last = d;
    }
    return true;
}

constexpr int angular = 2;
constexpr int axial = degree;

// Projecting every pair of derivative controls onto the triangle
// normal certifies positive orientation throughout the Bezier span.
// Add the control hull distance to its ruled corner interpolant to
// that interpolant's bound over just the clipped polygon.
bool
curved_cell(const Polygon &part, const ON_BezierSurface &span, Vec n, double limit,
	double &peak, int depth, size_t &work)
{
    if (!work)
	return false;
    --work;
    Point cp[angular+1][axial+1];
    for (int i = 0; i <= angular; ++i)
	for (int j = 0; j <= axial; ++j)
	    if (!span.GetCV(i,j,cp[i][j]))
		return false;
    const auto &p = cp[0][0];
    Vec x = cp[angular][0]-p, y = cp[0][axial]-p, twist = (cp[angular][axial]-cp[0][axial])-x;
    double motion = 0;
    for (int i = 0; i <= angular; ++i) {
	for (int j = 0; j <= axial; ++j) {
	    double u = double(i)/angular, v = double(j)/axial;
	    motion = std::max(motion,((cp[i][j]-p)-x*u-y*v-twist*(u*v)).Length());
	}
    }
    auto regular = [&]() {
	for (int i = 0; i < angular; ++i) {
	    for (int j = 0; j <= axial; ++j) {
		const Vec du = cp[i+1][j]-cp[i][j];
		for (int k = 0; k <= angular; ++k)
		    for (int l = 0; l < axial; ++l)
			if (!(ON_CrossProduct(du,cp[k][l+1]-cp[k][l])*n > 0))
			    return false;
	    }
	}
	return true;
    };
    double error = 0;
    if (linear_cell(part,p,x,y,twist,n,limit-motion,error) && regular()) {
	peak = std::max(peak,error+motion);
	return true;
    }
    if (!depth)
	return false;
    const int d = depth%2;
    ON_BezierSurface half[2];
    if (!span.Split(d,0.5,half[0],half[1]))
	return false;
    for (int k : {0,1}) {
	auto child = clip(part,d,0.5,k != 0);
	if (child.size() < 3)
	    continue;
	for (auto &site : child)
	    site.uv[d] = 2*site.uv[d]-k;
	if (!curved_cell(child,half[k],n,limit,peak,depth-1,work))
	    return false;
    }
    return true;
}

struct Grid {
    const Axis &u;
    Axis v;
    std::vector<Point> points;

    Grid(const Axis &angle, size_t rows) : u(angle), v(rows+1)
    {
	for (size_t j = 0; j <= rows; ++j)
	    v[j] = double(j)/rows;
    }

    // At each axial station cut the triangles into line segments.
    // A plane cut gives a polygon loop, ordered by the lifted angular
    // coordinate. With uneven rims the station field tapers to the
    // source boundary in its incident triangles. Use a half-open
    // interval so a contour through a vertex uses just one fan.
    bool sample(const Sweep &s)
    {
	points.assign(u.size()*v.size(),ON_3dPoint::UnsetPoint);
	for (size_t j = 0; j < v.size(); ++j) {
	    const double h = v[j];
	    auto below = [&](double y) { return j ? y < h : y <= h; };
	    for (const auto &f : s.facets) {
		Site cut[2];
		int count = 0;
		const auto &p = f.corners;
		for (int k = 0; k < 3; ++k) {
		    const auto &a = p[k], &b = p[(k+1)%3];
		    if (below(a.uv.y) == below(b.uv.y))
			continue;
		    const double t = (h-a.uv.y)/(b.uv.y-a.uv.y);
		    cut[count++] = {a.uv+t*(b.uv-a.uv),a.point+t*(b.point-a.point)};
		}
		if (count != 2)
		    continue;
		if (cut[0].uv.x > cut[1].uv.x)
		    std::swap(cut[0],cut[1]);
		const double a = cut[0].uv.x, b = cut[1].uv.x;
		if (!(b > a))
		    continue;
		auto it = std::lower_bound(u.begin(),u.end(),a-ON_EPSILON);
		for (; it != u.end() && *it <= b+ON_EPSILON; ++it) {
		    const double t = std::clamp((*it-a)/(b-a),0.0,1.0);
		    points[j*u.size()+(it-u.begin())] = cut[0].point+t*(cut[1].point-cut[0].point);
		}
	    }
	    points[(j+1)*u.size()-1] = points[j*u.size()];
	}
	return std::all_of(points.begin(),points.end(),[](const Point &p) { return p.IsValid(); });
    }

    bool cell(Polygon &part, size_t i, size_t j, Vec n, double limit, double &peak,
	    const ON_NurbsSurface *smooth, size_t &work) const
    {
	const ON_Interval a(u[i],u[i+1]), b(v[j],v[j+1]);
	for (auto &site : part)
	    site.uv = UV(a.NormalizedParameterAt(site.uv.x),b.NormalizedParameterAt(site.uv.y));
	if (smooth) {
	    ON_BezierSurface span;
	    // Double angular knots and simple axial knots.
	    constexpr int max_depth = 8; // At most four bisections per axis.
	    return smooth->ConvertSpanToBezier(int(i)*angular,int(j),span) &&
		curved_cell(part,span,n,limit,peak,max_depth,work);
	}
	const size_t k = j*u.size()+i;
	const auto &p = points[k];
	const auto x = points[k+1]-p, y = points[k+u.size()]-p;
	const auto twist = (points[k+u.size()+1]-points[k+u.size()])-x;
	return linear_cell(part,p,x,y,twist,n,limit,peak);
    }

    bool certify(const Sweep &s, double limit, double &peak, const ON_NurbsSurface *smooth = nullptr) const
    {
	// Bound adaptive work across all intersected spans. Running
	// out rejects only the optional higher-order fit.
	constexpr size_t nodes_per_cell = 64;
	size_t work = nodes_per_cell*(s.facets.size()+u.size()*v.size());
	for (const auto &f : s.facets) {
	    const auto &p = f.corners;
	    const double low = std::min({p[0].uv.y,p[1].uv.y,p[2].uv.y});
	    const double high = std::max({p[0].uv.y,p[1].uv.y,p[2].uv.y});
	    const Polygon tri(p.begin(),p.end());
	    size_t j = std::upper_bound(v.begin(),v.end(),low)-v.begin()-1;
	    for (; j+1 < v.size() && v[j] < high; ++j) {
		auto strip = clip(clip(tri,1,v[j],true),1,v[j+1],false);
		if (strip.size() < 3)
		    continue;
		double left = 1, right = 0;
		for (auto &q : strip) {
		    left = std::min(left,q.uv.x);
		    right = std::max(right,q.uv.x);
		}
		size_t i = std::upper_bound(u.begin(),u.end(),std::max(0.0,left))-u.begin()-1;
		for (; i+1 < u.size() && u[i] < right; ++i) {
		    auto part = clip(clip(strip,0,u[i],true),0,u[i+1],false);
		    if (part.size() >= 3 && !cell(part,i,j,f.normal,limit,peak,smooth,work))
			return false;
		}
	    }
	}
	return true;
    }
};

// Fit axial splines to actual cuts at the angular breaks and
// midpoints. The ring parameters are common, so one factorization
// suffices for all columns. Subtract the ruled surface first to
// interpolate both end polygons exactly even far from the origin.
bool
fit_columns(ON_NurbsSurface &net, const Grid &samples, const Grid &base, const bot_section_maps &maps)
{
    const int count = net.CVCount(1), width = net.CVCount(0);
    const int last = int(samples.v.size())-1;
    // Match the original axial derivative at each rim break and
    // midpoint. These samples determine the adjacent quadratic.
    // Measure departures from the ruled baseline, so the fixed
    // second and penultimate rows enter the right hand side.
    constexpr int fixed = 2;
    std::vector<Vec> handles[2];
    for (int side : {0,1}) {
	const size_t adj = side ? base.v.size()-2 : 1;
	const auto *row = base.points.data()+adj*base.u.size();
	const double step = side ? 1-net.GrevilleAbcissa(1,count-2) : net.GrevilleAbcissa(1,1);
	for (int i = 0; i < width; ++i) {
	    const auto &map = maps[side];
	    const double u = map.transfer(samples.u[i],true);
	    auto it = std::lower_bound(base.u.begin()+1,base.u.end(),u);
	    const size_t k = it-base.u.begin();
	    const double f = (u-base.u[k-1])/(base.u[k]-base.u[k-1]);
	    const auto &rim = samples.points[side*last*width+i];
	    const auto &opposite = samples.points[(1-side)*last*width+i];
	    Vec secant = (row[k-1]-rim)+f*(row[k]-row[k-1]);
	    handles[side].push_back(step*(double(base.v.size()-1)*secant-(opposite-rim)));
	}
	handles[side].back() = handles[side].front();
    }
    const int free_count = count-2*fixed;
    Net a = Net::Zero(last-1,free_count);
    Net rhs(last-1,3*width);
    for (int k = 1; k < last; ++k) {
	const double t = samples.v[k];
	constexpr int order = axial+1;
	const int start = ON_NurbsSpanIndex(order,count,net.Knot(1),t,0,0);
	double values[order*order];
	if (start < 0 || !ON_EvaluateNurbsBasis(order,net.Knot(1)+start,t,values))
	    return false;
	for (int j = 0; j < order; ++j)
	    if (start+j >= fixed && start+j < count-fixed)
		a(k-1,start+j-fixed) = values[j];
	for (int i = 0; i < width; ++i) {
	    const auto &p = samples.points[i];
	    Vec d = (samples.points[k*width+i]-p)-t*(samples.points[last*width+i]-p);
	    if (start <= 1)
		d -= values[1-start]*handles[0][i];
	    if (start+order > count-2)
		d -= values[count-2-start]*handles[1][i];
	    for (int c = 0; c < 3; ++c)
		rhs(k-1,i*3+c) = d[c];
	}
    }
    Eigen::LDLT<Net> solve(a.transpose()*a);
    if (solve.info() != Eigen::Success || !solve.isPositive())
	return false;
    const Net delta = solve.solve(a.transpose()*rhs);
    if (!delta.allFinite())
	return false;
    for (int j = 0; j < count; ++j) {
	const double v = net.GrevilleAbcissa(1,j);
	for (int i = 0; i < width; ++i) {
	    const auto &p = samples.points[i], &q = samples.points[last*width+i];
	    auto value = j+1 == count ? q : p+v*(q-p);
	    if (j == 1 || j == count-2)
		value += handles[j == 1 ? 0 : 1][i];
	    else if (j >= fixed && j+fixed < count)
		for (int c = 0; c < 3; ++c)
		    value[c] += delta(j-fixed,i*3+c);
	    if (!net.SetCV(i,j,value))
		return false;
	}
    }
    return true;
}

// A piecewise linear rim needs double angular knots even where
// the interior should be smooth. Project each interior join onto
// the chord between adjacent handles at its nonuniform knot ratio.
// At full weight this matches angular derivatives on the free
// rows, including across the seam. The clamped rims can still turn.
// Back off toward the interpolating profile if rounding costs too much.
bool
round_profiles(ON_NurbsSurface &net, const Axis &u, double weight)
{
    const int end = net.CVCount(0)-1;
    for (int j = 1; j+1 < net.CVCount(1); ++j) {
	for (int i = 1; i < end; i += 2) {
	    Point a,m,b;
	    if (!net.GetCV(i-1,j,a) || !net.GetCV(i,j,m) || !net.GetCV(i+1,j,b))
		return false;
	    // Interpolate the midpoint of this quadratic span.
	    if (!net.SetCV(i,j,m+0.5*((m-a)+(m-b))))
		return false;
	}
	if (j == 1 || j == net.CVCount(1)-2)
	    continue;
	for (int i = 0; i < end; i += 2) {
	    Point a,p,b;
	    if (!net.GetCV(i ? i-1 : end-1,j,a) || !net.GetCV(i,j,p) || !net.GetCV(i+1,j,b))
		return false;
	    const size_t k = i/2;
	    const double left = k ? u[k]-u[k-1] : 1-u[u.size()-2];
	    const double right = u[k+1]-u[k];
	    const Vec shift = ((a-p)*right+(b-p)*left)/(left+right);
	    const auto q = p+weight*shift;
	    if (!net.SetCV(i,j,q) || (!i && !net.SetCV(end,j,q)))
		return false;
	}
    }
    return true;
}

// Include the periodic seam as well as interior knots. The
// complete sewn solid is scored separately against its neighbors.
bool
measure_band(const ON_NurbsSurface &net, double tol, brep_seam_score &score)
{
    ON_Brep b;
    const std::vector<brep_crease> no_features;
    return b.NewFace(net) && score.measure(b,tol,true,false,&no_features);
}

struct Reduction {
    const bot_section_maps &maps;
    const brep_seam_score &before;
    double tol;

    bool accepts(const ON_NurbsSurface &net) const
    {
	brep_seam_score after;
	return measure_band(net,tol,after) && after.integral <= before.integral+tol &&
	    after.obtuse_length <= before.obtuse_length+tol;
    }
};

std::unique_ptr<ON_NurbsSurface>
smooth_fit(const Sweep &s, size_t budget, double limit, const Grid &base, const Reduction *reduce = nullptr)
{
    Axis breaks;
    for (size_t i = 1; i < s.u.size(); ++i) {
	breaks.push_back(s.u[i-1]);
	breaks.push_back(0.5*(s.u[i-1]+s.u[i]));
    }
    breaks.push_back(1);
    // Two spans leave one free row after clamping the end slopes.
    // Oversample the cubic and cap the dense factorization size.
    constexpr int max_spans = 64, samples_per_span = 4;
    // During compaction probe between the original powers of two.
    // Trading columns for an extra axial span can improve tangency
    // without exceeding the reduced control budget.
    const bot_section_maps identity{};
    for (int h = 2; h <= max_spans && breaks.size() <= budget/(h+axial); h += reduce ? h/2 : h) {
	Grid samples(breaks,h*samples_per_span);
	if (!samples.sample(s))
	    break;
	// The angular middle control of a fixed polygon edge is its
	// chord midpoint. Avoid cancellation on short rim segments.
	for (size_t row : {size_t(0),samples.v.size()-1}) {
	    auto *rim = samples.points.data()+row*breaks.size();
	    for (size_t i = 1; i < breaks.size(); i += 2)
		rim[i] = rim[i-1]+0.5*(rim[i+1]-rim[i-1]);
	}
	ON_NurbsSurface net(3,false,angular+1,axial+1,int(breaks.size()),h+axial);
	for (int i = 0; i < net.KnotCount(0); ++i)
	    net.SetKnot(0,i,s.u[i/angular]);
	for (int j = 0; j < net.KnotCount(1); ++j)
	    net.SetKnot(1,j,double(std::clamp(j-axial+1,0,h))/h);
	if (!fit_columns(net,samples,base,reduce ? reduce->maps : identity))
	    break;
	Grid grid(s.u,h);
	// Keep at least a sixteenth of the derivative correction.
	constexpr double minimum_weight = 1.0/16;
	for (double w = 1; w >= minimum_weight; w *= 0.5) {
	    auto trial = std::make_unique<ON_NurbsSurface>(net);
	    double error = 0;
	    if (round_profiles(*trial,s.u,w) && trial->IsValid() && trial->IsClosed(0) &&
		    grid.certify(s,limit,error,trial.get())) {
		if (!reduce || reduce->accepts(*trial))
		    return trial;
		break;
	    }
	}
    }
    return nullptr;
}

void
compact_fit(bot_section_net &nets, const Sweep &s, const Connectivity &top, const Ring &group,
	const Grid &grid, double limit, double tol)
{
    if (!nets.smooth)
	return;
    brep_seam_score before;
    if (!measure_band(*nets.smooth,tol,before))
	return;
    size_t budget = nets.smooth->CVCount()-1;
    auto attempt = [&](const Sweep &sweep, const bot_section_maps &maps) {
	const Reduction reduce{maps,before,tol};
	if (auto net = smooth_fit(sweep,budget,limit,grid,&reduce)) {
	    budget = net->CVCount()-1;
	    nets.compact = std::move(net);
	    nets.maps = maps;
	}
    };
    if (nets.smooth->SpanCount(1) > 2)
	attempt(s,{});
    Sweep aligned = s;
    bot_section_maps maps;
    if (aligned.align(top,group,maps))
	attempt(aligned,maps);
}

bool
fit_grid(Section &band, const Sweep &s, const Connectivity &top, const Ring &group,
	double limit, double tol, bool reduce)
{
    Axis angles = s.u;
    // Do not spend more controls than one bicubic per input triangle.
    constexpr size_t bicubic = (degree+1)*(degree+1);
    const size_t budget = group.size()*bicubic;
    for (size_t rows = 1; angles.size() <= budget/(rows+1); rows *= 2) {
	if (rows > 1) {
	    // Keep circumferential resolution comparable with the
	    // longitudinal step where the rim knots leave a wide gap.
	    Axis finer{0};
	    for (size_t i = 1; i < angles.size(); ++i) {
		const double a = angles[i-1], b = angles[i];
		constexpr double angular_step_ratio = 0.5;
		if ((b-a)*rows > angular_step_ratio)
		    finer.push_back((a+b)/2);
		finer.push_back(b);
	    }
	    angles.swap(finer);
	    if (angles.size() > budget/(rows+1))
		break;
	}
	Grid grid(angles,rows);
	double peak = 0;
	if (!grid.sample(s))
	    return false;
	if (!grid.certify(s,limit-tol,peak))
	    continue;
	auto net = std::make_unique<ON_NurbsSurface>(3,false,2,2,int(angles.size()),int(grid.v.size()));
	for (int i = 0; i < net->CVCount(0); ++i) {
	    net->SetKnot(0,i,angles[i]);
	    for (int j = 0; j < net->CVCount(1); ++j)
		net->SetCV(i,j,grid.points[j*angles.size()+i]);
	}
	for (int j = 0; j < net->CVCount(1); ++j)
	    net->SetKnot(1,j,grid.v[j]);
	if (!net->IsValid() || !net->IsClosed(0))
	    return false;
	for (int j : {0,1}) {
	    for (int id : s.rims[j])
		band.rim[j].emplace_back(id,s.uv.at(id).x);
	}
	band.nets.smooth = smooth_fit(s,budget,limit-tol,grid);
	if (reduce)
	    compact_fit(band.nets,s,top,group,grid,limit-tol,tol);
	// Report a bound valid for every alternative the shell may select.
	band.bound = band.nets.smooth ? limit : peak+tol;
	band.surface = std::move(net);
	return true;
    }
    return false;
}

bool
try_section(Section &band, const Sweep &outline, const Connectivity &top, const Ring &group,
	double limit, double tol, bool reduce)
{
    for (bool harmonic : {false,true}) {
	Sweep s = outline;
	if (s.map(top,group,tol,harmonic) && fit_grid(band,s,top,group,limit,tol,reduce))
	    return true;
    }
    return false;
}

// Move a cut one layer inwards, removing whole vertex fans.
// Every new rim still follows mesh edges. The discarded triangles
// remain available to the neighboring fit.
Ring
retreat(const Connectivity &top, const Ring &group, const Ring &rim)
{
    const std::set<int> omit(rim.begin(),rim.end());
    Ring inner;
    for (int f : group) {
	const auto &t = top.mesh.faces[f];
	if (std::none_of(t.begin(),t.end(),[&](int v) { return omit.count(v); }))
	    inner.push_back(f);
    }
    trim_section_ends(inner,top);
    return inner;
}

} // namespace

bool
bot_loft::Section::fit(const Connectivity &top, std::vector<int> &group, double limit, double tol, bool reduce)
{
    Sweep outline;
    if (!outline.outline(top,group))
	return false;
    if (try_section(*this,outline,top,group,limit,tol,reduce))
	return true;
    // Try the least disruptive cut first, then the opposite end
    // and finally both. Bound the search independently of mesh size.
    auto a = retreat(top,group,outline.rims[0]);
    auto b = retreat(top,group,outline.rims[1]);
    if (a.size() < b.size())
	a.swap(b);
    auto refit = [&](Ring &run) {
	Sweep trial;
	if (!trial.outline(top,run) || !try_section(*this,trial,top,run,limit,tol,reduce))
	    return false;
	group.swap(run);
	return true;
    };
    if (refit(a) || refit(b))
	return true;
    Ring both;
    std::set_intersection(a.begin(),a.end(),b.begin(),b.end(),std::back_inserter(both));
    if (both.size() == b.size())
	return false;
    trim_section_ends(both,top);
    return refit(both);
}

// Rank retries by the unprotected source bend that a smooth fit
// could remove. Give no credit for the already fitted interior.
// This is only a proposal. The sewn shell decides acceptance.
double
bot_loft::Section::extension_gain(const Connectivity &top, const Ring &grown,
	const std::vector<bool> &occupied, double tol) const
{
    brep_seam_score cost;
    if (!nets.smooth || !measure_band(*nets.smooth,tol,cost))
	return 0;
    double gain = -cost.integral;
    const auto &mesh = top.mesh;
    for (int f : grown) {
	if (occupied[f])
	    continue;
	const auto &tri = mesh.faces[f];
	int a = tri.back();
	for (int b : tri) {
	    const auto other = top.left.find({b,a});
	    if (other != top.left.end() && !top.sharp.count(std::minmax(a,b))) {
		const int j = other->second;
		// Count each new interior edge once, including the old rim.
		if ((occupied[j] || f < j) && std::binary_search(grown.begin(),grown.end(),j)) {
		    const double angle = std::acos(std::clamp(top.normals[f]*top.normals[j],-1.0,1.0));
		    gain += mesh.points[a].DistanceTo(mesh.points[b])*angle*angle;
		}
	    }
	    a = b;
	}
    }
    return gain;
}

bool
bot_loft::Section::extend(const Connectivity &top, const Ring &ring, const std::vector<bool> &occupied,
	const std::vector<bool> &used, Ring &grown, double limit, double tol, bool reduce)
{
    Sweep seed;
    if (!seed.outline(top,ring))
	return false;
    for (const auto &boundary : seed.rims) {
	std::set<int> extra;
	for (int v : boundary)
	    for (int f : top.incident[v])
		if (!occupied[f] && !used[f])
		    extra.insert(f);
	if (extra.empty())
	    continue;
	Ring run = ring;
	run.insert(run.end(),extra.begin(),extra.end());
	trim_section_ends(run,top);
	if (run.size() <= std::max(ring.size(),grown.size()))
	    continue;
	// Trimming can peel off a thin end. Only the original ring
	// contributed occupied triangles, so require all of them back.
	const auto retained = std::count_if(run.begin(),run.end(),[&](int f) { return occupied[f]; });
	if (size_t(retained) != ring.size())
	    continue;
	Sweep outline;
	Section trial;
	if (!outline.outline(top,run) || !try_section(trial,outline,top,run,limit,tol,reduce))
	    continue;
	grown.swap(run);
	*this = std::move(trial);
    }
    return !grown.empty();
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
