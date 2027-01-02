/*                   B R E P _ L O F T . C P P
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
#include <cfloat>
#include <climits>
#include <iterator>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <stdexcept>
#include "bu/vls.h"
#include "bg/pca.h"
#include <utility>
#include <Eigen/Cholesky>
#include <Eigen/Eigenvalues>
#include "brep_loft.h"
#include "brep/assembly.h"
#include "brep/opennurbs_fit.h"

namespace {

using namespace bot_loft;
using Region = std::vector<int>;
using Loop = std::vector<int>;
using Points = std::vector<ON_3dPoint>;
using Triangle = std::array<int,3>;
using UV = ON_2dPoint;

static double
twice_area(const bot_shell &m, const Triangle &t)
{
    const auto &p = m.points;
    return ON_CrossProduct(p[t[1]]-p[t[0]],p[t[2]]-p[t[0]]).Length();
}

static double
twice_area(const bot_shell &m)
{
    double area = 0;
    for (const auto &t : m.faces)
	area += twice_area(m,t);
    return area;
}

static double
twice_area(const bot_shell &m, const Region &group)
{
    double area = 0;
    for (int f : group)
	area += twice_area(m,m.faces[f]);
    return area;
}

static ON_3dVector
normal(const Points &p, const Triangle &t)
{
    auto n = ON_CrossProduct(p[t[1]]-p[t[0]],p[t[2]]-p[t[0]]);
    n.Unitize();
    return n;
}

struct Topology : Connectivity {
    double cosine;

    Topology(const bot_shell &m, double angle) :
	Connectivity(m), cosine(std::cos(angle*DEG2RAD))
    {
	for (const auto &t : m.faces) {
	    const int i = int(normals.size());
	    normals.push_back(normal(m.points,t));
	    for (int j = 0; j < 3; ++j) {
		int a = t[j], b = t[(j+1)%3];
		incident[a].push_back(i);
		left[{a,b}] = i;
		auto other = left.find({b,a});
		if (other != left.end() && normals[i]*normals[other->second] <= cosine)
		    sharp.insert(std::minmax(a,b));
	    }
	}
    }

    // Sheet repair can leave a narrow triangle between a free rim
    // and two apparent folds, or a tiny interior fan. Do not let one
    // ill-conditioned normal veto a fit. Narrow triangles on
    // interior ridges and tabs with only one hinge stay protected.
    void filter_needles(double allowance)
    {
	std::set<Edge> omit;
	for (const auto &t : mesh.faces) {
	    const auto &p = mesh.points;
	    double longest = 0;
	    Region opposite;
	    for (int j = 0; j < 3; ++j) {
		int a = t[j], b = t[(j+1)%3];
		longest = std::max(longest,p[a].DistanceTo(p[b]));
		if (sharp.count(std::minmax(a,b)))
		    opposite.push_back(left.at({b,a}));
	    }
	    const bool tiny = opposite.size() == 3 && longest <= allowance;
	    const bool rim = opposite.size() == 2 && normals[opposite[0]]*normals[opposite[1]] > cosine &&
		(!left.count({t[1],t[0]}) || !left.count({t[2],t[1]}) || !left.count({t[0],t[2]}));
	    if (!rim && !tiny)
		continue;
	    const double twice = twice_area(mesh,t);
	    if (twice <= longest*allowance)
		for (int j = 0; j < 3; ++j)
		    omit.insert(std::minmax(t[j],t[(j+1)%3]));
	}
	for (auto e : omit)
	    sharp.erase(e);
    }

    // Never remove a terminating crease, even if its two triangles
    // are also connected by a path around the endpoint.
    std::vector<Region> split() const
    {
	std::vector<Region> groups;
	std::vector<int> label(mesh.faces.size(),-1);
	for (size_t seed = 0; seed < label.size(); ++seed) {
	    if (label[seed] >= 0)
		continue;
	    const int id = int(groups.size());
	    Region group{int(seed)};
	    label[seed] = id;
	    bool slit = false;
	    for (size_t i = 0; i < group.size(); ++i) {
		const auto &t = mesh.faces[group[i]];
		for (int j = 0; j < 3; ++j) {
		    int a = t[j], b = t[(j+1)%3];
		    auto other = left.find({b,a});
		    if (other == left.end())
			continue;
		    int f = other->second;
		    if (sharp.count(std::minmax(a,b))) {
			if (label[f] == id)
			    slit = true;
		    } else if (label[f] < 0) {
			label[f] = id;
			group.push_back(f);
		    }
		}
	    }
	    if (slit) {
		for (int f : group)
		    groups.push_back({f});
	    } else {
		groups.push_back(std::move(group));
	    }
	}
	// Give the largest potential saving first choice of shared vertices.
	std::stable_sort(groups.begin(),groups.end(),[](const Region &a, const Region &b) {
	    return a.size() > b.size();
	});
	return groups;
    }
};

static double
turn(UV a, UV b, UV c)
{
    return (b.x-a.x)*(c.y-a.y)-(b.y-a.y)*(c.x-a.x);
}

// Positive triangle Jacobians and disjoint simple boundary loops with
// one outer loop give a one-to-one projection by winding number.
struct Panel {
    std::vector<Loop> loops;
    std::map<int,UV> uv;
    ON_3dPoint origin;
    ON_3dVector x, y, z;

    bool project(const Topology &top, const Region &group, const Points &points, const std::vector<bool> &fixed,
	    bool disk = false, int tilt = 0)
    {
	std::set<Edge> boundary;
	ON_3dVector sum(0,0,0);
	for (int f : group) {
	    const auto &t = top.mesh.faces[f];
	    sum += disk ? ON_CrossProduct(points[t[1]]-points[t[0]],points[t[2]]-points[t[0]]) : top.normals[f];
	    for (int i = 0; i < 3; ++i) {
		int a = t[i], b = t[(i+1)%3];
		uv[a] = UV(0,0);
		if (!boundary.erase({b,a}))
		    boundary.emplace(a,b);
	    }
	}
	if (boundary.empty() || !sum.Unitize())
	    return false;
	std::map<int,int> next;
	for (auto e : boundary)
	    if (!next.emplace(e).second)
		return false;
	origin = points[uv.begin()->first];
	ON_3dVector mean(0,0,0);
	for (const auto &v : uv)
	    mean += points[v.first]-origin;
	origin += mean/double(uv.size());
	Eigen::Matrix3d scatter = Eigen::Matrix3d::Zero();
	for (const auto &v : uv) {
	    const auto p = points[v.first]-origin;
	    const Eigen::Vector3d d(p.x,p.y,p.z);
	    scatter += d*d.transpose();
	}
	Eigen::SelfAdjointEigenSolver<Eigen::Matrix3d> axes(scatter);
	if (axes.info() != Eigen::Success)
	    return false;
	auto axis = [&](int i) {
	    const auto a = axes.eigenvectors().col(i);
	    return ON_3dVector(a[0],a[1],a[2]);
	};
	z = axis(0);
	if (z*sum < 0)
	    z = -z;
	x = axis(2);
	if (tilt) {
	    // Tilt the viewing direction around a principal tangent.
	    // An edge-on return at the rim can overlap in the least
	    // squares projection while still admitting a simple graph.
	    auto tangent = axis(std::abs(tilt));
	    z += tilt > 0 ? tangent : -tangent;
	    if (!z.Unitize())
		return false;
	    x -= z*(x*z);
	    if (!x.Unitize())
		return false;
	}
	// One fixed corner pins the offset. Two also pin a direction.
	// More constraints are checked against the resulting plane.
	Region pins;
	for (const auto &v : uv)
	    if (!fixed.empty() && fixed[v.first])
		pins.push_back(v.first);
	if (!pins.empty()) {
	    origin = points[pins.front()];
	    if (pins.size() > 1) {
		auto line = points[pins.back()]-origin;
		if (!line.Unitize())
		    return false;
		z -= line*(line*z);
		if (!z.Unitize())
		    return false;
		x -= z*(x*z);
		if (!x.Unitize())
		    return false;
	    }
	}
	y = ON_CrossProduct(z,x);
	ON_2dPoint lo(DBL_MAX,DBL_MAX), hi(-DBL_MAX,-DBL_MAX);
	for (auto &v : uv) {
	    const auto p = points[v.first]-origin;
	    v.second = UV(p*x,p*y);
	    for (int k = 0; k < 2; ++k) {
		lo[k] = std::min(lo[k],v.second[k]);
		hi[k] = std::max(hi[k],v.second[k]);
	    }
	}
	origin += x*lo.x+y*lo.y;
	x *= hi.x-lo.x;
	y *= hi.y-lo.y;
	if (!(x.Length() > 0 && y.Length() > 0))
	    return false;
	for (auto &v : uv)
	    for (int k = 0; k < 2; ++k)
		v.second[k] = (v.second[k]-lo[k])/(hi[k]-lo[k]);
	constexpr double guard = 64*std::numeric_limits<double>::epsilon();
	for (int f : group) {
	    const auto &t = top.mesh.faces[f];
	    if (!disk && !(turn(uv.at(t[0]),uv.at(t[1]),uv.at(t[2])) > guard))
		return false;
	}
	for (auto e : boundary) {
	    auto after = next.find(e.second);
	    if (after == next.end())
		return false;
	    auto a = uv.at(e.first), b = uv.at(e.second), c = uv.at(after->second);
	    if (std::abs(turn(a,b,c)) <= guard && (a-b)*(c-b) >= 0)
		return false;
	}
	bool outer = false;
	while (!next.empty()) {
	    Loop loop;
	    int a = next.begin()->first;
	    double area = 0;
	    do {
		auto it = next.find(a);
		if (it == next.end())
		    return false;
		loop.push_back(a);
		area += turn(UV(0,0),uv.at(a),uv.at(it->second));
		a = it->second;
		next.erase(it);
	    } while (a != loop.front());
	    if (area > guard) {
		if (outer)
		    return false;
		outer = true;
		loops.insert(loops.begin(),std::move(loop));
	    } else if (area < -guard) {
		loops.push_back(std::move(loop));
	    } else {
		return false;
	    }
	}
	for (auto i = boundary.begin(); i != boundary.end(); ++i) {
	    const auto a = uv.at(i->first), b = uv.at(i->second);
	    for (auto j = std::next(i); j != boundary.end(); ++j) {
		if (i->second == j->first || i->first == j->second)
		    continue;
		const auto c = uv.at(j->first), d = uv.at(j->second);
		auto apart = [&](UV p, UV q, UV r, UV s) {
		    double h = turn(p,q,r), k = turn(p,q,s);
		    return std::min(h,k) > guard || std::max(h,k) < -guard;
		};
		bool gap = false;
		for (int k = 0; k < 2; ++k)
		    gap |= std::max(a[k],b[k])+guard < std::min(c[k],d[k]) ||
			std::max(c[k],d[k])+guard < std::min(a[k],b[k]);
		if (!gap && !apart(a,b,c,d) && !apart(c,d,a,b))
		    return false;
	    }
	}
	return outer;
    }

    ON_3dPoint point(UV p, double h) const
    {
	return origin+x*p.x+y*p.y+z*h;
    }
};


static std::set<double>
breaks(UV a, UV b, int spans)
{
    std::set<double> cuts{0,1};
    for (int d = 0; d < 2; ++d)
	for (int i = 1; i < spans; ++i) {
	    double k = double(i)/spans;
	    if (k > std::min(a[d],b[d]) && k < std::max(a[d],b[d]))
		cuts.insert((k-a[d])/(b[d]-a[d]));
	}
    return cuts;
}

// Uniform cubic section curves in both directions. The two in-plane
// coordinates are reproduced exactly by the Greville abscissae. Only
// the scalar elevation needs a solve.
struct Graph {
    int spans;
    int width;
    Column heights;
    double uu = 0, uv = 0, vv = 0;

    explicit Graph(int n) : spans(n), width(n+degree) {}

    template <typename Fn>
    void weights(UV p, Fn fn) const
    {
	Basis a(p.x,spans), b(p.y,spans);
	for (int i = 0; i <= degree; ++i)
	    for (int j = 0; j <= degree; ++j)
		fn((a.first+i)*width+b.first+j,a.w[i]*b.w[j]);
    }

    double height(UV p) const
    {
	double h = 0;
	weights(p,[&](int i, double w) { h += w*heights[i]; });
	return h;
    }

    bool fit(const Panel &panel, const Topology &top, const Region &group, const Points &points)
    {
	const int count = width*width;
	Net system = Net::Zero(count,count);
	Column rhs = Column::Zero(count);
	auto sample = [&](UV p, const ON_3dPoint &q, double weight) {
	    double h = (q-panel.origin)*panel.z;
	    weights(p,[&](int i, double a) {
		rhs[i] += weight*a*h;
		weights(p,[&](int j, double b) { system(i,j) += weight*a*b; });
	    });
	};
	for (const auto &v : panel.uv)
	    sample(v.second,points[v.first],1);
	for (int f : group) {
	    const auto &t = top.mesh.faces[f];
	    const auto &a = panel.uv.at(t[0]), &b = panel.uv.at(t[1]), &c = panel.uv.at(t[2]);
	    sample((a+b+c)/3.0,(points[t[0]]+points[t[1]]+points[t[2]])/3.0,1);
	    for (int j = 0; j < 3; ++j) {
		int l = t[j], r = t[(j+1)%3];
		sample((panel.uv.at(l)+panel.uv.at(r))*0.5,(points[l]+points[r])*0.5,1);
	    }
	}

	// A cubic tensor surface restricted to a straight trim has degree
	// at most six per span. Constrain the whole shared line, including
	// the endpoints. Drop redundant rows at chains of collinear edges.
	std::vector<Column> rows;
	std::vector<double> values;
	for (const auto &loop : panel.loops) {
	    int a = loop.back();
	    for (int b : loop) {
		bool seam = top.left.count({b,a}) != 0;
		auto cuts = breaks(panel.uv.at(a),panel.uv.at(b),seam ? spans : 1);
		for (auto it = cuts.begin(); std::next(it) != cuts.end(); ++it) {
		    ON_Interval interval(*it,*std::next(it));
		    for (int k = 0; k <= arc_degree; ++k) {
			const double t = interval.ParameterAt(double(k)/arc_degree);
			const UV p = panel.uv.at(a)*(1-t)+panel.uv.at(b)*t;
			const ON_3dPoint q = points[a]+(points[b]-points[a])*t;
			if (!seam) {
			    constexpr double rim_weight = 4;
			    sample(p,q,rim_weight);
			    continue;
			}
			Column row = Column::Zero(count);
			weights(p,[&](int i, double w) { row[i] = w; });
			double h = (q-panel.origin)*panel.z;
			for (int pass = 0; pass < 2; ++pass)
			    for (size_t i = 0; i < rows.size(); ++i) {
				double d = row.dot(rows[i]);
				row -= d*rows[i];
				h -= d*values[i];
			    }
			const double length = row.norm();
			// A short piece can yield nearly dependent rows.
			// Verify the actual curve independently below.
			constexpr double rank_tol = 64*std::numeric_limits<double>::epsilon();
			if (length > rank_tol) {
			    rows.push_back(row/length);
			    values.push_back(h/length);
			}
		    }
		}
		a = b;
	    }
	}

	// Penalize second differences outside the trimmed data as well.
	constexpr double fairness = 0.002;
	constexpr double difference[] = {1,-2,1};
	for (int i = 0; i < count; ++i) {
	    for (int stride : {1,width}) {
		if ((i/stride)%width+2 >= width)
		    continue;
		for (int a = 0; a < 3; ++a)
		    for (int b = 0; b < 3; ++b)
			system(i+a*stride,i+b*stride) += fairness*difference[a]*difference[b];
	    }
	}
	if (!rows.empty()) {
	    Net proj = Net::Identity(count,count);
	    Column offset = Column::Zero(count);
	    for (size_t i = 0; i < rows.size(); ++i) {
		proj -= rows[i]*rows[i].transpose();
		offset += values[i]*rows[i];
	    }
	    rhs = proj*(rhs-system*offset)+offset;
	    system = proj*system*proj+(Net::Identity(count,count)-proj);
	}
	Eigen::LDLT<Net> solve(system);
	if (solve.info() != Eigen::Success || !solve.isPositive())
	    return false;
	heights = solve.solve(rhs);
	if (!heights.allFinite())
	    return false;
	for (int i = 0; i < count; ++i) {
	    int a = i/width, b = i%width;
	    auto second = [&](int d) {
		return spans*spans*std::abs(heights[i]-2*heights[i+d]+heights[i+2*d]);
	    };
	    if (a+2 < width)
		uu = std::max(uu,second(width));
	    if (b+2 < width)
		vv = std::max(vv,second(1));
	    if (a+1 < width && b+1 < width)
		uv = std::max(uv,spans*spans*std::abs(heights[i]-heights[i+1]-
			    heights[i+width]+heights[i+width+1]));
	}
	return true;
    }

    struct Site {
	UV p;
	double h;
    };

    // The source interpolates linearly in the same UV triangle. Taylor
    // expansion about a barycentric mean cancels the linear terms. Each
    // coordinate variance is at most its squared range / 4. B-spline
    // control differences bound the Hessian everywhere, across knots.
    bool bound(Site a, Site b, Site c, double limit, double &peak, int depth, int &work) const
    {
	if (--work < 0)
	    return false;
	double error = 0;
	for (const auto &v : {a,b,c})
	    error = std::max(error,std::abs(height(v.p)-v.h));
	if (error > limit)
	    return false;
	auto span = [&](int k) {
	    return std::max({a.p[k],b.p[k],c.p[k]})-std::min({a.p[k],b.p[k],c.p[k]});
	};
	double x = span(0), y = span(1);
	double upper = error+(uu*x*x+2*uv*x*y+vv*y*y)/8;
	if (upper <= limit) {
	    peak = std::max(peak,upper);
	    return true;
	}
	if (!depth)
	    return false;
	auto mid = [](Site l, Site r) { return Site{(l.p+r.p)*0.5,(l.h+r.h)*0.5}; };
	Site ab = mid(a,b), bc = mid(b,c), ca = mid(c,a);
	return bound(a,ab,ca,limit,peak,depth-1,work) &&
	    bound(b,bc,ab,limit,peak,depth-1,work) &&
	    bound(c,ca,bc,limit,peak,depth-1,work) &&
	    bound(ab,bc,ca,limit,peak,depth-1,work);
    }

    std::unique_ptr<ON_NurbsSurface> surface(const Panel &panel) const
    {
	auto s = std::make_unique<ON_NurbsSurface>(3,false,degree+1,degree+1,width,width);
	for (int d = 0; d < 2; ++d)
	    for (int i = 0; i < s->KnotCount(d); ++i)
		s->SetKnot(d,i,double(i-degree+1)/spans);
	for (int i = 0; i < width; ++i)
	    for (int j = 0; j < width; ++j) {
		UV p(double(i-1)/spans,double(j-1)/spans);
		s->SetCV(i,j,panel.point(p,heights[i*width+j]));
	    }
	if (!s->ClampEnd(0,2) || !s->ClampEnd(1,2) || !s->IsValid())
	    return nullptr;
	return s;
    }
};

// Interpolate only local heights to avoid magnifying cancellation at
// large model coordinates. Knot crossings delimit polynomial pieces.
static std::unique_ptr<ON_NurbsCurve>
trace(const Graph &g, const Panel &panel, UV a, UV b)
{
    static const Net inverse = bernstein_inverse();
    const auto cuts = breaks(a,b,g.spans);
    auto curve = std::make_unique<ON_NurbsCurve>(3,false,arc_degree+1,arc_degree*int(cuts.size()-1)+1);
    int index = 0;
    auto at = [&](double t) { return a+(b-a)*t; };
    for (auto i = cuts.begin(); i != cuts.end(); ++i) {
	for (int j = 0; j < arc_degree; ++j)
	    curve->SetKnot(index+j,*i);
	if (std::next(i) == cuts.end())
	    break;
	ON_Interval domain(*i,*std::next(i));
	Column samples(arc_degree+1);
	for (int j = 0; j <= arc_degree; ++j)
	    samples[j] = g.height(at(domain.ParameterAt(double(j)/arc_degree)));
	Column cv = inverse*samples;
	for (int j = 0; j <= arc_degree; ++j)
	    curve->SetCV(index+j,panel.point(at(domain.ParameterAt(double(j)/arc_degree)),cv[j]));
	index += arc_degree;
    }
    return curve;
}

// On a nonrational curve with unit domain the Greville coefficients
// reproduce the chord exactly. The convex hull of the differences
// bounds the displacement everywhere, including across knot spans.
static bool
tracks_chord(const ON_NurbsCurve &arc, ON_3dPoint a, ON_3dPoint b, double limit)
{
    for (int i = 0; i < arc.CVCount(); ++i) {
	ON_3dPoint q;
	const auto p = a+(b-a)*arc.GrevilleAbcissa(i);
	if (!arc.GetCV(i,q) || !(q.DistanceTo(p) <= limit))
	    return false;
    }
    return true;
}

static bool
finish_brep(ON_Brep &b, double tol)
{
    b.SetTrimTypeFlags();
    b.SetTrimIsoFlags();
    b.SetTrimBoundingBoxes(false);
    return brep_set_edge_endpoint_tolerances(b,tol);
}

// Grow stations from a free boundary, independently of triangle order
// and diagonal choice. A complete band has two triangles per sector.
// Only the last station can collapse to a single pole.
struct Tube {
    const Topology &top;
    const Points &points;
    const std::vector<ON_3dVector> &axes;
    std::vector<Loop> rings;
    struct Band {
	int steps;
	double twist, slack;
    };
    std::vector<Band> bands;
    int sectors = 0;
    const bool smooth;
    const double guard, growth;

    Tube(const Topology &t, const std::vector<ON_3dVector> &directions, bool reduce, double tol, double extra) :
	top(t), points(t.mesh.points), axes(directions), smooth(reduce), guard(tol), growth(extra) {}

    int opposite(int a, int b) const
    {
	auto it = top.left.find({a,b});
	if (it != top.left.end())
	    for (int v : top.mesh.faces[it->second])
		if (v != a && v != b)
		    return v;
	return -1;
    }

    bool stations()
    {
	std::map<int,int> rim;
	for (const auto &item : top.left) {
	    int a = item.first.first, b = item.first.second;
	    if (!top.left.count({b,a}) && !rim.emplace(a,b).second)
		return false;
	}
	if (rim.empty())
	    return false;
	Loop queue;
	int start = rim.begin()->first, v = start;
	std::vector<int> depth(points.size(),-1);
	do {
	    auto it = rim.find(v);
	    if (it == rim.end() || depth[v] >= 0)
		return false;
	    queue.push_back(v);
	    depth[v] = 0;
	    v = it->second;
	} while (v != start);
	sectors = int(queue.size());
	if (sectors < 3 || (rim.size() != queue.size() && rim.size() != 2*queue.size()))
	    return false;

	for (size_t k = 0; k < queue.size(); ++k) {
	    const int a = queue[k];
	    for (int f : top.incident[a]) {
		for (int b : top.mesh.faces[f]) {
		    if (depth[b] < 0) {
			depth[b] = depth[a]+1;
			queue.push_back(b);
		    }
		}
	    }
	}
	if (queue.size() != points.size())
	    return false;

	// Orient all rings as seen from the same end. Every triangle
	// must have exactly one edge within a station.
	std::vector<int> next(points.size(),-1);
	for (const auto &t : top.mesh.faces) {
	    if (depth[t[0]] == depth[t[1]] && depth[t[1]] == depth[t[2]])
		return false;
	    for (int j = 0; j < 3; ++j) {
		int a = t[j], b = t[(j+1)%3];
		if (depth[a] != depth[b])
		    continue;
		if (depth[t[(j+2)%3]] < depth[a])
		    std::swap(a,b);
		if (next[a] >= 0 && next[a] != b)
		    return false;
		next[a] = b;
	    }
	}
	for (size_t i = 0; i < queue.size();) {
	    size_t end = i+1;
	    while (end < queue.size() && depth[queue[end]] == depth[queue[i]])
		++end;
	    const bool pole = end == queue.size() && end == i+1;
	    if (!pole && end-i != size_t(sectors))
		return false;
	    Loop ring;
	    v = queue[i];
	    if (pole) {
		ring.assign(sectors,v);
	    } else {
		do {
		    if (v < 0 || int(ring.size()) == sectors)
			return false;
		    ring.push_back(v);
		    v = next[v];
		} while (v != queue[i]);
		if (int(ring.size()) != sectors)
		    return false;
	    }
	    rings.push_back(std::move(ring));
	    i = end;
	}
	const bool pole = rings.back()[0] == rings.back()[1];
	return rings.size() >= (pole ? 3u : 2u) &&
	    rim.size() == size_t(sectors)*(pole ? 1 : 2) &&
	    top.mesh.faces.size() == size_t(sectors)*(2*(rings.size()-1)-int(pole));
    }

    // The triangle on the first edge fixes the offset up to one
    // sector. Of the legal pairings prefer rails along the skeleton.
    // A protected diagonal cannot become the interior of a span.
    bool align(const Loop &lo, Loop &hi, bool &blocked) const
    {
	const int third = opposite(lo[0],lo[1]);
	if (hi[0] == hi[1]) {
	    for (int i = 0; i < sectors; ++i)
		if (opposite(lo[i],lo[(i+1)%sectors]) != hi[0])
		    return false;
	    return true;
	}
	auto it = std::find(hi.begin(),hi.end(),third);
	if (it == hi.end())
	    return false;
	int best = -1;
	double score = std::numeric_limits<double>::infinity();
	for (int offset : {int(it-hi.begin()), (int(it-hi.begin())+sectors-1)%sectors}) {
	    double cost = 0;
	    bool valid = true, crease = false;
	    for (int i = 0; i < sectors; ++i) {
		int a = lo[i], b = lo[(i+1)%sectors];
		int d = hi[(i+offset)%sectors], c = hi[(i+offset+1)%sectors];
		int q = opposite(a,b);
		if ((q != c && q != d) || opposite(c,d) != (q == c ? a : b)) {
		    valid = false;
		    break;
		}
		if (top.sharp.count(std::minmax(q,q == c ? a : b)))
		    crease = true;
		auto rail = points[d]-points[a];
		if (!rail.Unitize())
		    return false;
		for (int k : {a,d})
		    cost += ON_CrossProduct(rail,axes[k]).LengthSquared();
	    }
	    if (valid && (best < 0 || (blocked && !crease) || (blocked == crease && cost < score))) {
		best = offset;
		score = cost;
		blocked = crease;
	    }
	}
	if (best < 0)
	    return false;
	std::rotate(hi.begin(),hi.begin()+best,hi.end());
	return true;
    }

    // Use clearance to the closest polygon edge, not the mean vertex
    // radius, so flattening a section tightens its allowance.
    double radius(const Loop &ring) const
    {
	const auto &origin = points[ring.front()];
	ON_3dVector sum = ON_3dVector::ZeroVector;
	for (int v : ring)
	    sum += points[v]-origin;
	const auto center = origin+sum/sectors;
	double r = std::numeric_limits<double>::infinity();
	int a = ring.back();
	for (int b : ring) {
	    const auto edge = points[b]-points[a];
	    if (!(edge.LengthSquared() > 0))
		return 0;
	    double t = std::clamp(((center-points[a])*edge)/edge.LengthSquared(),0.0,1.0);
	    r = std::min(r,center.DistanceTo(points[a]+t*edge));
	    a = b;
	}
	return r;
    }

    // On either input triangle the difference from its bilinear
    // interpolant is the mixed difference times a product bounded by
    // 1/4. On an n by n subdivision only cells cut by the diagonal
    // contribute, with mixed difference reduced by n. Further dyadic
    // splits in u cannot increase the interpolation error of this
    // piecewise affine hinge. The same UV correspondence works both ways.
    bool plan(double limit, double radius_fraction)
    {
	double r = radius(rings.front());
	bool has_band = false;
	for (size_t j = 1; j < rings.size(); ++j) {
	    auto &hi = rings[j];
	    const auto &lo = rings[j-1];
	    bool blocked = false;
	    if (!align(lo,hi,blocked))
		return false;
	    const bool pole = hi[0] == hi[1];
	    double next = pole ? r : radius(hi);
	    double allowance = std::min(limit,radius_fraction*std::min(r,next));
	    if (!(allowance > guard))
		return false;
	    double error = 0;
	    if (!pole) {
		for (int i = 0; i < sectors; ++i) {
		    int k = (i+1)%sectors;
		    // Subdivision only blends the two original row
		    // and column differences. Check all pairs here so
		    // a local inversion isolates just this band.
		    const std::array<ON_3dPoint,2> lower{points[lo[i]],points[lo[k]]};
		    const std::array<ON_3dPoint,2> upper{points[hi[i]],points[hi[k]]};
		    if (!regular(lower,upper,lo[i],lo[k],hi[k],hi[i])) {
			blocked = true;
			break;
		    }
		    const auto twist = (lower[1]-lower[0])-(upper[1]-upper[0]);
		    error = std::max(error,twist.Length()/4);
		}
	    }
	    // One difficult band must not force arbitrarily many
	    // circumferential knots through all the other stations.
	    // Beyond two bisections keep the exact triangles instead.
	    constexpr int max_subdivisions = 4;
	    int n = 1;
	    while (n < max_subdivisions && error/n+guard > allowance)
		n *= 2;
	    if (blocked || error/n+guard > allowance)
		n = 0;
	    bands.push_back({n,4*error,allowance-guard});
	    has_band = has_band || (n && !pole);
	    r = next;
	}
	// A terminal triangle fan alone is not a loft between rings.
	return has_band;
    }

    // Express the input triangle map as a linear combination of the
    // four corners. A terminal fan is already an exact ruled surface.
    ON_3dPoint sample(int a, int b, int c, int d, double u, double v) const
    {
	// Evaluate shared rows identically from either incident band.
	if (v >= 1)
	    return points[d]+(points[c]-points[d])*u;
	if (v <= 0)
	    return points[a]+(points[b]-points[a])*u;
	const double w = opposite(a,b) == c ? std::min(u,v) : std::max(0.0,u+v-1);
	return points[a]+(points[b]-points[a])*(u-w)+
	    (points[d]-points[a])*(v-w)+(points[c]-points[a])*w;
    }

    // In a unit cell, the two triangles differ from bilinear
    // interpolation by the mixed corner difference times
    // min(u,v)-uv, up to a sign and reflection. Fit this scalar
    // function with u(1-u) times a piecewise linear axial profile.
    // The profile rises from zero to height at h, stays level until
    // 1-h, then falls to zero. All four original edges stay fixed.
    struct Profile {
	double h = 0, height = 0, error = 0;

	int spans() const { return h <= 0 ? 1 : (h < 0.5 ? 3 : 2); }

	// For fixed u the residual is linear between v = 0, h, u,
	// 1-h and 1. Its positive maximum lies on the diagonal, at
	// the crest of v(1-v)(1-kv) or the center of the plateau.
	double under(double a) const
	{
	    const double k = a/h;
	    const double v = std::min(h,1/(1+k+std::sqrt(1+k*k-k)));
	    return std::max(v*(1-v)*(1-k*v),(1-a)/4);
	}

	bool fit(double twist, double allowance)
	{
	    if (twist/4 <= allowance) {
		error = twist/4;
		return true;
	    }
	    // Find the least bending that covers the diagonal. For
	    // fixed v = h the worst overshoot is the maximum of
	    // a*u*(1-u)-h*u. The other shoulder follows by symmetry.
	    for (double span : {0.5,0.25}) {
		h = span;
		double low = 0, high = 1;
		while (high-low > ON_SQRT_EPSILON) {
		    const double mid = (low+high)/2;
		    if (under(mid)*twist <= allowance)
			high = mid;
		    else
			low = mid;
		}
		const double d = std::max(0.0,high-h);
		error = twist*std::max(under(high),d*d/(4*high));
		if (error <= allowance) {
		    height = high;
		    return true;
		}
	    }
	    return false;
	}
    };

    // The derivative in u is a convex combination of consecutive
    // row differences. The derivative in v uses the column differences.
    // Positive projections for every pair certify the whole span.
    template <typename Row>
    bool regular(const Row &lower, const Row &upper, int a, int b, int c, int d) const
    {
	const auto &n = top.normals[top.left.at({a,b})];
	const auto &m = c == d ? n : top.normals[top.left.at({c,d})];
	for (const Row *row : {&lower,&upper}) {
	    if (row == &upper && c == d)
		continue;
	    for (size_t i = 1; i < row->size(); ++i) {
		const auto du = (*row)[i]-(*row)[i-1];
		for (size_t k = 0; k < lower.size(); ++k) {
		    const auto normal = ON_CrossProduct(du,upper[k]-lower[k]);
		    if (!(normal*n > 0 && normal*m > 0))
			return false;
		}
	    }
	}
	return true;
    }

    // Protect a ring as a unit. A rail crease can end at the ring,
    // and a loft can meet individual triangles at either end.
    bool free_ring(size_t j) const
    {
	const auto &ring = rings[j], &next = rings[j+1];
	if (next[0] == next[1])
	    return false; // Keep the terminal fan exact.
	for (int i = 0; i < sectors; ++i)
	    for (int v : {ring[(i+1)%sectors],rings[j-1][i],next[i]})
		if (top.sharp.count(std::minmax(ring[i],v)))
		    return false;
	return true;
    }

    ON_3dVector signed_twist(size_t band, int i, int k) const
    {
	const auto &lo = rings[band], &hi = rings[band+1];
	const int a = lo[i], b = lo[k], c = hi[k], d = hi[i];
	const auto twist = (points[b]-points[a])-(points[c]-points[d]);
	return opposite(a,b) == c ? twist : -twist;
    }

    // Between two original rings with no intermediate rows, the
    // triangle-to-bilinear error at fixed u ranges from zero to
    // u(1-u) times the signed twist. A row displacement interpolates
    // linearly in v. By convexity we can bound the combined vector at
    // both error extremes independently for each row. This allows
    // more rounding when the two displacements are nearly orthogonal.
    double ring_scale(size_t j, const std::vector<ON_3dVector> &delta) const
    {
	double scale = 1;
	for (size_t band : {j-1,j}) {
	    const double limit = bands[band].slack;
	    for (int i = 0; i < sectors; ++i) {
		const int k = (i+1)%sectors;
		const auto twist = signed_twist(band,i,k);

		// Half-span Bernstein controls of the rail correction
		// and of u(1-u), ordered from each end to the center.
		for (int end : {i,k}) {
		    const auto &x = delta[end], &y = delta[end == i ? k : i];
		    const ON_3dVector move[] = {x*3,-x,(x*(-7)-y*5)/4,(x+y)*(-1.5)};
		    constexpr double weight[] = {0,1.0/6,0.25,0.25};
		    for (int u = 0; u < 4; ++u) {
			const double length = move[u].Length();
			if (length > limit)
			    scale = std::min(scale,limit/length);
			const auto base = twist*weight[u];
			const double full = (base+move[u]).Length();
			if (full > limit) {
			    const double start = base.Length();
			    if (start >= limit)
				return 0;
			    scale = std::min(scale,(limit-start)/(full-start));
			}
		    }
		}
	    }
	}
	return scale;
    }

    // Cubics give each end an independent tangent. Let 8D be the
    // vector from a rail to the midpoint of its neighboring controls.
    // Moving the rail by 3D and both neighbors by -5D matches the
    // derivatives, balancing the worst displacement at the rail and
    // at midspan. Scale the entire ring together if space is tight.
    bool round_rings(ON_NurbsSurface &s, size_t first, const std::vector<Profile> &profiles,
	    double &peak) const
    {
	constexpr int cubic_degree = 3;
	const int width = cubic_degree*sectors;
	ON_NurbsSurface trial;
	auto point = [&](int x, int y) { return ON_3dPoint(trial.CV(x,y)); };
	bool matched = false;
	int row = 0;
	std::vector<ON_3dVector> delta(sectors);
	for (size_t i = 1; i < profiles.size(); ++i) {
	    row += profiles[i-1].spans();
	    const size_t j = first+i;
	    // Extra rows on either side already consume the allowance
	    // fitting the triangle diagonal. Keep their rails intact.
	    if (profiles[i-1].spans() > 1 || profiles[i].spans() > 1 || !free_ring(j))
		continue;
	    if (!trial.CVCount()) {
		trial = s;
		if (!trial.IncreaseDegree(0,cubic_degree) || trial.CVCount(0) != width+1)
		    return false;
	    }
	    for (int k = 0; k < sectors; ++k) {
		const int x = cubic_degree*k;
		const auto a = point(x,row);
		delta[k] = ((point(x ? x-1 : width-1,row)-a)+(point(x+1,row)-a))/16;
	    }
	    const double scale = ring_scale(j,delta);
	    if (scale <= 0)
		continue;
	    for (int k = 0; k < sectors; ++k) {
		const int x = cubic_degree*k, left = x ? x-1 : width-1;
		const auto offset = delta[k]*scale;
		const auto rail = point(x,row)+offset*3;
		if (!trial.SetCV(x,row,rail) || (!x && !trial.SetCV(width,row,rail)) ||
			!trial.SetCV(left,row,point(left,row)-offset*5) ||
			!trial.SetCV(x+1,row,point(x+1,row)-offset*5))
		    return false;
	    }
	    matched = matched || scale >= 1;
	    peak = std::max({peak,bands[j-1].slack,bands[j].slack});
	}
	if (!matched || !trial.IsValid() || !trial.IsClosed(0) || trial.IsClosed(1))
	    return false;

	row = 0;
	for (size_t i = 0; i < profiles.size(); ++i) {
	    const auto &lo = rings[first+i], &hi = rings[first+i+1];
	    for (int l = 0; l < profiles[i].spans(); ++l, ++row) {
		for (int k = 0; k < sectors; ++k) {
		    std::array<ON_3dPoint,cubic_degree+1> lower, upper;
		    for (int u = 0; u <= cubic_degree; ++u) {
			lower[u] = point(cubic_degree*k+u,row);
			upper[u] = point(cubic_degree*k+u,row+1);
		    }
		    const int next = (k+1)%sectors;
		    if (!regular(lower,upper,lo[k],lo[next],hi[next],hi[k]))
			return false;
		}
	    }
	}
	s = std::move(trial);
	return true;
    }

    bool fit_rings(ON_NurbsSurface &s, size_t first, size_t last, double &peak) const
    {
	std::vector<Profile> profiles(last-first);
	size_t rows = 1;
	for (size_t j = first; j < last; ++j) {
	    auto &p = profiles[j-first];
	    if (!p.fit(bands[j].twist,bands[j].slack))
		return false;
	    peak = std::max(peak,p.error);
	    rows += p.spans();
	}

	// Interior double knots retain the original rails, including
	// the crease across the seam. No interior knot splits a sector.
	constexpr int order = 3;
	using Row = std::array<ON_3dPoint,order>;
	if (rows > INT_MAX || !s.Create(3,false,order,2,2*sectors+1,int(rows)))
	    return false;
	for (int i = 0; i < s.KnotCount(0); ++i)
	    s.SetKnot(0,i,i/2);
	int row = 0;
	for (size_t j = first; j < last; ++j) {
	    const auto &lo = rings[j], &hi = rings[j+1];
	    const auto &p = profiles[j-first];
	    const int spans = p.spans();
	    double v[] = {0,p.h,1-p.h,1};
	    v[spans] = 1;
	    for (int l = 0; l <= spans; ++l)
		s.SetKnot(1,row+l,double(j-first)+v[l]);
	    for (int i = 0; i < sectors; ++i) {
		const int k = (i+1)%sectors;
		const int a = lo[i], b = lo[k], c = hi[k], d = hi[i];
		const auto twist = (points[c]-points[d])-(points[b]-points[a]);
		// The middle Bernstein basis is 2u(1-u).
		const auto lift = twist*(opposite(a,b) == c ? p.height/2 : -p.height/2);
		Row prev;
		for (int l = 0; l <= spans; ++l) {
		    const auto x = l == spans ? points[d] : points[a]+(points[d]-points[a])*v[l];
		    const auto y = l == spans ? points[c] : points[b]+(points[c]-points[b])*v[l];
		    Row next{x,x+(y-x)*0.5,y};
		    if (l && l < spans)
			next[1] += lift;
		    if (l && !regular(prev,next,a,b,c,d))
			return false;
		    for (int u = 0; u < order; ++u)
			if (!s.SetCV(2*i+u,row+l,next[u]))
			    return false;
		    prev = next;
		}
	    }
	    row += spans;
	}
	if (!s.IsValid() || !s.IsClosed(0) || s.IsClosed(1))
	    return false;
	double rounded = peak;
	if (round_rings(s,first,profiles,rounded))
	    peak = rounded;
	return true;
    }

    // A piecewise linear trajectory has a slope jump J at each
    // station t. Add J*(h-|v-t|)^3/(6*h^2) within distance h of t.
    // This cancels the jump and joins the straight parts with two
    // continuous derivatives. At h=1 the shoulder knots coincide
    // with existing stations, removing two copies of the cubic knot.
    struct Axial {
	const ON_NurbsSurface &net;
	int p;

	explicit Axial(const ON_NurbsSurface &s) : net(s), p(s.Degree(0)) {}

	ON_3dPoint point(int x, int y) const { return ON_3dPoint(net.CV(x,y)); }
	ON_3dVector jump(int x, int y) const
	{
	    const auto c = point(x,y);
	    return (point(x,y-1)-c)+(point(x,y+1)-c);
	}

	// On a span the two end corrections are weighted by at most
	// 1-v and v. The surface therefore lies in the convex hull of
	// the two original and two displaced rows at each fixed u.
	// Test the combined error, including the existing angular fit,
	// at both extremes of the triangle-to-bilinear discrepancy.
	double width(const Tube &tube, size_t j, int row) const
	{
	    double h = 1;
	    for (int i = 0; i < tube.sectors; ++i) {
		const int next = (i+1)%tube.sectors;
		const auto a = tube.points[tube.rings[j][i]], b = tube.points[tube.rings[j][next]];
		std::array<ON_3dVector,4> base, change;
		for (int u = 0; u <= p; ++u) {
		    const int x = p*i+u;
		    base[u] = (point(x,row)-a)-(b-a)*(double(u)/p);
		    change[u] = jump(x,row)/6;
		}
		// Elevate the displacement curves before splitting them.
		for (int d = p; d < degree; ++d) {
		    for (auto *c : {&base,&change}) {
			(*c)[d+1] = (*c)[d];
			for (int k = d; k > 0; --k)
			    (*c)[k] += ((*c)[k-1]-(*c)[k])*(double(k)/(d+1));
		    }
		}
		auto halves = [](const std::array<ON_3dVector,4> &c) {
		    const auto l = (c[0]+c[1])/2, r = (c[2]+c[3])/2, m = (c[1]+c[2])/2;
		    const auto x = (l+m)/2, y = (r+m)/2;
		    return std::array<ON_3dVector,7>{c[0],l,x,(x+y)/2,y,r,c[3]};
		};
		const auto start = halves(base), step = halves(change);
		for (size_t band : {j-1,j}) {
		    const double limit = tube.bands[band].slack;
		    const auto twist = tube.signed_twist(band,i,next);
		    for (size_t u = 0; u < start.size(); ++u) {
			constexpr double weights[] = {0,1.0/6,0.25,0.25,0.25,1.0/6,0};
			for (double w : {0.0,weights[u]}) {
			    const auto before = start[u]+twist*w;
			    const double full = (before+step[u]).Length();
			    if (full <= limit)
				continue;
			    const double initial = before.Length();
			    if (initial >= limit)
				return 0;
			    h = std::min(h,(limit-initial)/(full-initial));
			}
		    }
		}
	    }
	    return h;
	}

	// The axial derivative blends the old slope with the averaged
	// slopes at either end. Their weights sum to at most one since
	// each active hinge contributes at most one half.
	bool regular(const Tube &tube, size_t j, int row, double left, double right) const
	{
	    const auto &lo = tube.rings[j], &hi = tube.rings[j+1];
	    for (int i = 0; i < tube.sectors; ++i) {
		const int next = (i+1)%tube.sectors;
		const auto &n = tube.top.normals[tube.top.left.at({lo[i],lo[next]})];
		const auto &m = tube.top.normals[tube.top.left.at({hi[next],hi[i]})];
		for (int k = 0; k <= p; ++k) {
		    const int x = i*p+k;
		    const auto v = point(x,row+1)-point(x,row);
		    auto positive = [&](const ON_3dVector &u) {
			auto test = [&](const ON_3dVector &slope) {
			    const auto normal = ON_CrossProduct(u,slope);
			    return normal*n > 0 && normal*m > 0;
			};
			return test(v) && (left <= 0 || test(v-jump(x,row)/2)) &&
			    (right <= 0 || test(v+jump(x,row+1)/2));
		    };
		    for (int y : {row,row+1}) {
			const double h = y == row ? left : right;
			for (int u = i*p; u < (i+1)*p; ++u) {
			    const auto diff = point(u+1,y)-point(u,y);
			    if (!positive(diff) ||
				    (h > 0 && !positive(diff+(jump(u+1,y)-jump(u,y))*(h/6))))
				return false;
			}
		    }
		}
	    }
	    return true;
	}

	// Evaluate the blossom of the local polynomial at each knot
	// triple. A truncated cubic power becomes a product of three
	// linear factors. At repeated knots choose the incident span
	// containing the non-repeated argument.
	bool build(ON_NurbsSurface &out, const std::vector<double> &h, double budget) const
	{
	    std::vector<double> knots;
	    for (int y = 0; y < net.CVCount(1); ++y) {
		const double v = net.Knot(1,y);
		if (h[y] <= 0)
		    knots.insert(knots.end(),degree,v);
		else {
		    if (h[y] < 1 && (knots.empty() || knots.back() < v-h[y]))
			knots.push_back(v-h[y]);
		    knots.push_back(v);
		    if (h[y] < 1)
			knots.push_back(v+h[y]);
		}
	    }
	    const size_t rows = knots.size()-degree+1;
	    if (rows > size_t(INT_MAX/net.CVCount(0)) || rows*net.CVCount(0) > budget ||
		    !out.Create(3,false,p+1,degree+1,net.CVCount(0),int(rows)))
		return false;
	    for (int i = 0; i < net.KnotCount(0); ++i)
		out.SetKnot(0,i,net.Knot(0,i));
	    for (int i = 0; i < out.KnotCount(1); ++i)
		out.SetKnot(1,i,knots[i]);
	    int y = 0;
	    for (int k = 0; k < int(rows); ++k) {
		const double a = knots[k], b = knots[k+1], c = knots[k+2];
		while (y+2 < net.CVCount(1) &&
			(net.Knot(1,y+1) < b || net.Knot(1,y+1) <= a))
		    ++y;
		const double v = net.Knot(1,y), w = net.Knot(1,y+1);
		const double t = ((a-v)+(b-v)+(c-v))/(3*(w-v));
		for (int x = 0; x < net.CVCount(0); ++x) {
		    const auto lower = point(x,y), upper = point(x,y+1);
		    auto pt = t >= 0.5 ? upper+(upper-lower)*(t-1) : lower+(upper-lower)*t;
		    for (int r : {y,y+1}) {
			const double radius = h[r];
			if (radius <= 0)
			    continue;
			const double end = r == y ? v+radius : w-radius;
			const double side = r == y ? -1 : 1;
			if (side*(b-end) > 0)
			    pt += jump(x,r)*(side*(a-end)*(b-end)*(c-end)/(6*radius*radius));
		    }
		    if (!out.SetCV(x,k,pt))
			return false;
		}
	    }
	    return out.IsValid() && out.IsClosed(0) && !out.IsClosed(1);
	}
    };

    void smooth_axis(ON_NurbsSurface &s, size_t first, size_t last, double budget, bot_loft_result &result) const
    {
	// Only unit bands have the original two-ring correspondence.
	// Retain every intermediate row used to resolve a diagonal.
	if (budget <= s.CVCount() || s.SpanCount(0) != sectors || last-first < 2)
	    return;
	const Axial fit(s);
	std::vector<double> widths(s.CVCount(1));
	const double resolution = ON_SQRT_EPSILON*s.Domain(1).Length();
	bool changed = false;
	double peak = result.bound;
	for (int y = 1; y+1 < s.CVCount(1); ++y) {
	    const double v = s.Knot(1,y);
	    if (v-s.Knot(1,y-1) < 1 || s.Knot(1,y+1)-v < 1)
		continue;
	    const size_t j = first+size_t(v);
	    if (!free_ring(j))
		continue;
	    const double h = fit.width(*this,j,y);
	    if (h <= resolution)
		continue;
	    // Two short transitions must not cross. Equal half widths
	    // can share their shoulder knot. A full width needs neither
	    // shoulder because the adjacent stations already exist.
	    widths[y] = h >= 1 ? 1 : std::min(0.5,h);
	    if (!fit.regular(*this,j-1,y-1,widths[y-1],widths[y]) ||
		    !fit.regular(*this,j,y,widths[y],0)) {
		widths[y] = 0;
		continue;
	    }
	    peak = std::max({peak,bands[j-1].slack+guard,bands[j].slack+guard});
	    for (int x = 0; !changed && x < s.CVCount(0); ++x)
		changed = fit.jump(x,y).Length()*widths[y]/6 > guard;
	}
	ON_NurbsSurface trial;
	if (!changed || !fit.build(trial,widths,budget))
	    return;
	result.bound = peak;
	result.axial_added += trial.CVCount()-s.CVCount();
	result.axial_removed += degree*s.KnotCount(1)-trial.KnotCount(1);
	s = std::move(trial);
    }

    bool surface(ON_NurbsSurface &s, size_t first, size_t last, bot_loft_result &result) const
    {
	int n = 1;
	size_t height = 1;
	double error = 0;
	for (size_t j = first; j < last; ++j) {
	    const Band &band = bands[j];
	    n = std::max(n,band.steps);
	    height += band.steps;
	    error = std::max(error,band.twist/(4*band.steps));
	}
	const size_t width = size_t(sectors)*n+1;
	constexpr size_t controls_per_face = 4;
	if (width > controls_per_face*top.mesh.faces.size()/height ||
		width > size_t(INT_MAX)/height)
	    return false;

	// Charge both kinds of smoothing against the smaller net.
	// A coarse linear fit can already be cheaper than a single
	// cubic per sector, even though the rails still need rounding.
	const int linear = int(width*height);
	const double budget = linear*(1+growth);
	if (smooth && (n > 2 || (growth > 0 && size_t(sectors)*degree+1 <= size_t(INT_MAX)/height))) {
	    ON_NurbsSurface trial;
	    double peak = 0;
	    if (fit_rings(trial,first,last,peak) &&
		    (trial.CVCount() < linear || (trial.Degree(0) == degree && trial.CVCount() <= budget))) {
		result.bound = std::max(result.bound,peak+guard);
		result.controls_saved += linear-trial.CVCount();
		++result.smoothed;
		smooth_axis(trial,first,last,std::min(budget,trial.CVCount()*(1+growth)),result);
		s = std::move(trial);
		return true;
	    }
	}

	result.bound = std::max(result.bound,error+guard);
	if (!s.Create(3,false,2,2,int(width),int(height)))
	    return false;
	for (int k = 0; k < int(width); ++k)
	    s.SetKnot(0,k,double(k)/n);
	int row = 0;
	for (size_t j = first; j < last; ++j) {
	    const auto &lo = rings[j], &hi = rings[j+1];
	    const int m = bands[j].steps;
	    for (int l = 0; l <= m; ++l) {
		const double v = double(l)/m;
		s.SetKnot(1,row+l,double(j-first)+v);
		for (int k = 0; k < int(width); ++k) {
		    const int i = (k/n)%sectors, next = (i+1)%sectors;
		    auto p = sample(lo[i],lo[next],hi[next],hi[i],double(k%n)/n,v);
		    if (!s.SetCV(k,row+l,p))
			return false;
		}
	    }
	    row += m;
	}
	if (smooth && n == 1)
	    smooth_axis(s,first,last,budget,result);
	return s.IsValid() && s.IsClosed(0) && !s.IsClosed(1);
    }
};

struct Assembly {
    ON_Brep &b;
    double tol;
    std::map<int,int> vertices;
    std::map<Edge,int> edges;

    int vertex(int id, ON_3dPoint p)
    {
	auto v = vertices.emplace(id,b.m_V.Count());
	if (v.second)
	    b.NewVertex(p,tol);
	return v.first->second;
    }

    bool side(ON_BrepLoop &loop, int a, int c, const Points &points, int ti,
	    std::unique_ptr<ON_Curve> arc = nullptr)
    {
	auto e = edges.emplace(std::minmax(a,c),b.m_E.Count());
	if (e.second) {
	    if (!arc)
		arc = std::make_unique<ON_LineCurve>(points[a],points[c]);
	    int first = vertex(a,arc->PointAtStart());
	    int last = vertex(c,arc->PointAtEnd());
	    int ci = b.AddEdgeCurve(arc.release());
	    b.NewEdge(b.m_V[first],b.m_V[last],ci,nullptr,tol);
	} else if (arc) {
	    return false;
	}
	auto &edge = b.m_E[e.first->second];
	auto &trim = b.NewTrim(edge,edge.m_vi[0] != vertices.at(a),loop,ti);
	trim.m_tolerance[0] = trim.m_tolerance[1] = tol;
	return true;
    }

    bool section(Section &band, const Points &points)
    {
	auto *s = band.surface.get();
	auto &face = b.NewFace(b.AddSurface(band.surface.release()));
	auto &loop = b.NewLoop(ON_BrepLoop::outer,face);
	// The two trim uses of the seam have one space curve. It is
	// independent of any mesh edge connecting the same endpoints.
	const int start = vertex(band.rim[0].front().first,points[band.rim[0].front().first]);
	const int end = vertex(band.rim[1].front().first,points[band.rim[1].front().first]);
	const int ci = b.AddEdgeCurve(s->IsoCurve(1,0));
	if (ci < 0)
	    return false;
	int seam = b.NewEdge(b.m_V[start],b.m_V[end],ci,nullptr,tol).m_edge_index;
	for (int j : {0,1}) {
	    const auto &rim = band.rim[j];
	    if (j && rim.size() == 1) {
		int ti = b.AddTrimCurve(new ON_LineCurve(UV(1,1),UV(0,1)));
		auto &t = b.NewSingularTrim(b.m_V[end],loop,ON_Surface::N_iso,ti);
		t.m_tolerance[0] = t.m_tolerance[1] = tol;
	    }
	    for (size_t k = 0; rim.size() > 1 && k < rim.size(); ++k) {
		const size_t i = j ? rim.size()-1-k : k;
		int a = rim[i].first, c = rim[(i+1)%rim.size()].first;
		UV p(rim[i].second,j), q(i+1 < rim.size() ? rim[i+1].second : 1,j);
		if (j) {
		    std::swap(a,c);
		    std::swap(p,q);
		}
		if (!side(loop,a,c,points,b.AddTrimCurve(new ON_LineCurve(p,q))))
		    return false;
	    }
	    int ti = b.AddTrimCurve(new ON_LineCurve(UV(1-j,j),UV(1-j,1-j)));
	    auto &t = b.NewTrim(b.m_E[seam],j != 0,loop,ti);
	    t.m_tolerance[0] = t.m_tolerance[1] = tol;
	}
	return true;
    }

    bool taper(int a, int c, int v, int w, const Points &points, const ON_NurbsCurve &rail, ON_3dVector n)
    {
	// Position and tangent lie in their respective control hulls.
	// Test each Bezier piece independently to exclude inversions.
	for (int i = 0; i+arc_degree < rail.CVCount(); i += arc_degree) {
	    ON_3dPoint cv[arc_degree+1];
	    for (int k = 0; k <= arc_degree; ++k)
		if (!rail.GetCV(i+k,cv[k]))
		    return false;
	    for (int k = 0; k < arc_degree; ++k)
		for (auto p : cv)
		    for (int to : {w,v})
			if (!(ON_CrossProduct(cv[k+1]-cv[k],points[to]-p)*n > 0) ||
				(w != v && !(ON_CrossProduct(points[v]-points[w],points[to]-p)*n > 0)))
			    return false;
	}
	auto s = std::make_unique<ON_NurbsSurface>(3,false,rail.Order(),2,rail.CVCount(),2);
	for (int k = 0; k < rail.KnotCount(); ++k)
	    s->SetKnot(0,k,rail.Knot(k));
	s->SetKnot(1,0,0);
	s->SetKnot(1,1,1);
	for (int k = 0; k < rail.CVCount(); ++k) {
	    ON_3dPoint q;
	    if (!rail.GetCV(k,q))
		return false;
	    s->SetCV(k,0,q);
	    s->SetCV(k,1,points[w]+(points[v]-points[w])*rail.GrevilleAbcissa(k));
	}
	if (!s->IsValid())
	    return false;
	auto &face = b.NewFace(b.AddSurface(s.release()));
	auto &loop = b.NewLoop(ON_BrepLoop::outer,face);
	int tip = vertex(v,points[v]);
	vertex(w,points[w]);
	int ids[] = {a,c,v,w};
	UV corners[] = {UV(0,0),UV(1,0),UV(1,1),UV(0,1)};
	for (int j = 0; j < 4; ++j) {
	    int k = (j+1)%4;
	    int ti = b.AddTrimCurve(new ON_LineCurve(corners[j],corners[k]));
	    if (ids[j] == ids[k]) {
		auto &trim = b.NewSingularTrim(b.m_V[tip],loop,ON_Surface::N_iso,ti);
		trim.m_tolerance[0] = trim.m_tolerance[1] = tol;
	    } else if (!side(loop,ids[j],ids[k],points,ti)) {
		return false;
	    }
	}
	return true;
    }

    bool append(const Panel &p, const Points &points, std::unique_ptr<ON_NurbsSurface> surface,
	    std::map<Edge,std::unique_ptr<ON_NurbsCurve>> curved = {})
    {
	if (!surface || !surface->IsValid())
	    return false;
	auto &face = b.NewFace(b.AddSurface(surface.release()));
	for (const auto &ring : p.loops) {
	    auto &loop = b.NewLoop(&ring == &p.loops.front() ? ON_BrepLoop::outer : ON_BrepLoop::inner,face);
	    int a = ring.back();
	    for (int c : ring) {
		int ti = b.AddTrimCurve(new ON_LineCurve(p.uv.at(a),p.uv.at(c)));
		auto arc = curved.find({a,c});
		if (!side(loop,a,c,points,ti,arc == curved.end() ? nullptr : std::move(arc->second)))
		    return false;
		a = c;
	    }
	}
	return true;
    }
};

static std::unique_ptr<ON_NurbsSurface>
plane(const Panel &p)
{
    auto s = std::make_unique<ON_NurbsSurface>(3,false,2,2,2,2);
    for (int d = 0; d < 2; ++d) {
	s->SetKnot(d,0,0);
	s->SetKnot(d,1,1);
    }
    for (int i = 0; i < 2; ++i)
	for (int j = 0; j < 2; ++j)
	    s->SetCV(i,j,p.point(UV(i,j),0));
    return s;
}

// A simple projected disk boundary has winding number one inside
// and zero outside. Thus every interior point has a source preimage.
// Every covered exterior point must also have a negative preimage.
// Bound the latter triangles against the filled polygon, including
// excursions beyond concave corners. Signed distance is 1-Lipschitz.
static bool
covered(UV a, UV b, UV c, const std::vector<UV> &rim, double allowance,
	double &peak, int &work, int depth)
{
    if (--work < 0)
	return false;
    const UV center = (a+b+c)/3.0;
    const double radius = std::max({center.DistanceTo(a),center.DistanceTo(b),center.DistanceTo(c)});
    bool inside = false;
    double distance = DBL_MAX;
    UV p = rim.back();
    for (UV q : rim) {
	const auto line = q-p;
	if (!(line*line > 0))
	    return false;
	const double t = std::clamp(((center-p)*line)/(line*line),0.0,1.0);
	distance = std::min(distance,center.DistanceTo(p+line*t));
	if ((p.y > center.y) != (q.y > center.y) &&
		(turn(p,q,center) > 0) == (q.y > p.y))
	    inside = !inside;
	p = q;
    }
    const double gap = inside ? -distance : distance;
    if (gap+radius <= allowance) {
	peak = std::max(peak,gap+radius);
	return true;
    }
    if (!depth || gap > allowance)
	return false;
    if (a.DistanceTo(c) > a.DistanceTo(b))
	std::swap(b,c);
    if (b.DistanceTo(c) > a.DistanceTo(b))
	std::swap(a,c);
    UV mid = (a+b)*0.5;
    return covered(a,mid,c,rim,allowance,peak,work,depth-1) &&
	covered(mid,b,c,rim,allowance,peak,work,depth-1);
}

static bool
polygon(Assembly &out, const Topology &top, double limit, double &bound)
{
    const auto &m = top.mesh;
    // Only replace a complete disk triangulated from its perimeter.
    // No interior anchors, holes or shared boundary with another chart.
    if (m.faces.size()+2 != m.points.size())
	return false;
    Region all(m.faces.size());
    std::iota(all.begin(),all.end(),0);
    Panel p;
    if (!p.project(top,all,m.points,{},true) || p.loops.size() != 1 ||
	    p.loops.front().size() != m.points.size())
	return false;
    auto xy = [&](int i) {
	const auto v = p.uv.at(i);
	return UV(v.x*p.x.Length(),v.y*p.y.Length());
    };
    Points points(m.points.size());
    std::vector<UV> rim;
    double height = 0, perimeter = 0;
    for (int i : p.loops.front()) {
	points[i] = p.point(p.uv.at(i),0);
	height = std::max(height,points[i].DistanceTo(m.points[i]));
	auto q = xy(i);
	if (!rim.empty())
	    perimeter += q.DistanceTo(rim.back());
	rim.push_back(q);
    }
    if (!(height < limit))
	return false;
    perimeter += rim.front().DistanceTo(rim.back());
    // A real bend has support on both sides. Only discount turns
    // carried by triangles narrower than the distance allowance.
    const double aligned = std::sqrt((1+top.cosine)*0.5);
    double excess = 0;
    Region reversed;
    for (size_t f = 0; f < m.faces.size(); ++f) {
	const auto &t = m.faces[f];
	const auto &a = m.points[t[0]], &b = m.points[t[1]], &c = m.points[t[2]];
	const auto twice = ON_CrossProduct(b-a,c-a);
	const double area = twice.Length();
	const double projected = twice*p.z;
	if (projected < aligned*area &&
		area > limit*std::max({a.DistanceTo(b),b.DistanceTo(c),c.DistanceTo(a)}))
	    return false;
	excess += (area-projected)*0.5;
	if (projected <= 0)
	    reversed.push_back(int(f));
    }
    // Require actual foldback evidence. Bound the lost area by a
    // strip one allowance wide around the projected perimeter.
    if (reversed.empty() || excess > perimeter*limit)
	return false;
    const double allowance = std::sqrt((limit-height)*(limit+height));
    double gap = 0;
    constexpr int max_depth = 32;
    int work = 250000;
    for (int f : reversed) {
	const auto &t = m.faces[f];
	if (!covered(xy(t[0]),xy(t[1]),xy(t[2]),rim,allowance,gap,work,max_depth))
	    return false;
    }
    bound = std::hypot(gap,height)+out.tol;
    return out.append(p,points,plane(p));
}


struct Trial {
    const Topology &top;
    double limit;
    Assembly out;
    Points points;
    std::vector<bool> fixed;
    double total;
    double fitted = 0;
    double qualifying = 0;
    double peak = 0;

    // Affine interpolation bounds displacement on both sides by the
    // largest vertex motion. Check every incident triangle, including
    // those outside this panel, before committing a shared vertex.
    bool flatten(const Panel &p, std::set<int> &blocked)
    {
	std::map<int,ON_3dPoint> saved;
	double error = 0;
	for (const auto &v : p.uv) {
	    int i = v.first;
	    const auto q = p.point(v.second,0);
	    if (fixed[i] && q.DistanceTo(points[i]) > out.tol)
		blocked.insert(i);
	    error = std::max(error,q.DistanceTo(top.mesh.points[i]));
	    if (!(error <= limit))
		return false;
	}
	if (!blocked.empty())
	    return false;
	for (const auto &v : p.uv) {
	    int i = v.first;
	    if (!fixed[i]) {
		saved[i] = points[i];
		points[i] = p.point(v.second,0);
	    }
	}
	// A triangle attached only by its base has a free apex. Carry
	// its cross section in the moving hinge frame. Scaling just the
	// along-edge coordinate keeps the dihedral and altitude intact.
	for (const auto &ring : p.loops) {
	    int a = ring.back();
	    for (int b : ring) {
		auto other = top.left.find({b,a});
		if (other != top.left.end()) {
		    for (int c : top.mesh.faces[other->second]) {
			if (c == a || c == b || top.incident[c].size() != 1 || fixed[c])
			    continue;
			const auto &source = top.mesh.points;
			auto old_axis = source[b]-source[a];
			auto new_axis = points[b]-points[a];
			double length = old_axis.Length();
			if (!old_axis.Unitize() || !new_axis.Unitize())
			    continue;
			const auto n = top.normals[top.left.at({a,b})];
			auto rel = source[c]-source[a];
			auto q = points[a]+(points[b]-points[a])*((rel*old_axis)/length)+
			    p.z*(rel*n)+ON_CrossProduct(p.z,new_axis)*(rel*ON_CrossProduct(n,old_axis));
			double move = q.DistanceTo(source[c]);
			if (move <= limit) {
			    error = std::max(error,move);
			    saved[c] = points[c];
			    points[c] = q;
			}
		    }
		}
		a = b;
	    }
	}
	for (const auto &v : saved) {
	    for (int f : top.incident[v.first]) {
		const auto &t = top.mesh.faces[f];
		const auto n = normal(points,t);
		bool ok = n*top.normals[f] > 0;
		for (int j = 0; ok && j < 3; ++j) {
		    int a = t[j], b = t[(j+1)%3];
		    if (!top.sharp.count(std::minmax(a,b)))
			continue;
		    int other = top.left.at({b,a});
		    const auto m = normal(points,top.mesh.faces[other]);
		    const auto before = ON_CrossProduct(top.normals[f],top.normals[other]);
		    const auto after = ON_CrossProduct(n,m);
		    ok = n*m <= top.cosine+ON_SQRT_EPSILON && before*after >= 0;
		}
		if (!ok)
		    blocked.insert(t.begin(),t.end());
	    }
	}
	if (!blocked.empty()) {
	    for (const auto &v : saved)
		points[v.first] = v.second;
	    return false;
	}
	peak = std::max(peak,error);
	return true;
    }

    bool loft(const Panel &p, const Region &group)
    {
	int shared = 0;
	for (const auto &ring : p.loops) {
	    int a = ring.back();
	    for (int b : ring) {
		shared += top.left.count({b,a}) != 0;
		a = b;
	    }
	}
	// Increase resolution only when the previous solve failed its
	// bound. Cap the dense solve and subdivision work per trial.
	constexpr int max_depth = 10, max_work = 250000;
	for (int spans : {1,3,6,10,14,18}) {
	    Graph g(spans);
	    // Keep the dense constraint projection local. More than
	    // three shared segments retain the single-span solve.
	    constexpr int max_shared = 3;
	    if ((shared > max_shared && spans > 1) || size_t(g.width*g.width) > 4*group.size())
		break;
	    if (!g.fit(p,top,group,points))
		continue;
	    double error = 0;
	    int work = max_work;
	    auto site = [&](int i) {
		return Graph::Site{p.uv.at(i),(top.mesh.points[i]-p.origin)*p.z};
	    };
	    double shift = 0;
	    for (const auto &v : p.uv)
		shift = std::max(shift,points[v.first].DistanceTo(top.mesh.points[v.first]));
	    bool ok = true;
	    for (int f : group) {
		const auto &t = top.mesh.faces[f];
		if (!g.bound(site(t[0]),site(t[1]),site(t[2]),limit-shift,error,max_depth,work)) {
		    ok = false;
		    break;
		}
	    }
	    if (!ok)
		continue;
	    std::map<Edge,std::unique_ptr<ON_NurbsCurve>> arcs;
	    for (const auto &loop : p.loops) {
		int a = loop.back();
		for (int b : loop) {
		    auto curve = trace(g,p,p.uv.at(a),p.uv.at(b));
		    if (!curve->IsValid())
			return false;
		    if (top.left.count({b,a})) {
			if (!tracks_chord(*curve,points[a],points[b],out.tol))
			    return false;
		    } else {
			arcs[{a,b}] = std::move(curve);
		    }
		    a = b;
		}
	    }
	    auto s = g.surface(p);
	    if (!s || !out.append(p,points,std::move(s),std::move(arcs)))
		return false;
	    peak = std::max(peak,error+shift);
	    return true;
	}
	return false;
    }


    Region residual;

    // Emit residual triangles last. Their unconstrained corners may
    // still move during a neighboring panel's simultaneous projection.
    bool finish()
    {
	for (int f : residual) {
	    const auto &t = top.mesh.faces[f];
	    Panel facet;
	    facet.origin = points[t[0]];
	    facet.x = points[t[1]]-facet.origin;
	    facet.y = points[t[2]]-facet.origin;
	    facet.z = ON_3dVector(0,0,0);
	    facet.uv = {{t[0],UV(0,0)},{t[1],UV(1,0)},{t[2],UV(0,1)}};
	    facet.loops.emplace_back(t.begin(),t.end());
	    if (!out.append(facet,points,plane(facet)))
		return false;
	}
	return true;
    }

    bool process(const Region &group, int retries)
    {
	Panel p;
	std::set<int> blocked;
	bool projected = group.size() > 1 && p.project(top,group,points,fixed);
	if (!projected && group.size() == top.mesh.faces.size()) {
	    for (int tilt : {1,-1,2,-2}) {
		p = Panel{};
		if (p.project(top,group,points,fixed,false,tilt)) {
		    projected = true;
		    break;
		}
	    }
	}
	if (projected) {
	    bool accepted = flatten(p,blocked);
	    if (accepted) {
		if (!out.append(p,points,plane(p)))
		    return false;
	    } else {
		accepted = loft(p,group);
	    }
	    if (accepted) {
		double area = twice_area(top.mesh,group);
		fitted += area;
		if (area >= total*bot_loft_result::minimum_panel)
		    qualifying += area;
		for (const auto &v : p.uv)
		    fixed[v.first] = true;
		return true;
	    }
	}
	// Sheet repair can separate vertex fans without moving the
	// coincident corners. A free triangle at such a pinch cannot
	// join a simple trim. Retain it and constrain its base.
	if (!projected && retries > 0 && group.size() > 1) {
	    std::map<std::array<double,3>,int> corners;
	    for (auto f : group)
		for (int v : top.mesh.faces[f]) {
		    const auto &q = points[v];
		    int u = corners.emplace(std::array<double,3>{q.x,q.y,q.z},v).first->second;
		    if (v == u)
			continue;
		    for (int i : {u,v})
			if (top.incident[i].size() == 1)
			    blocked.insert(i);
		}
	}

	// Localize a failed move. Retain the fan touching any endangered
	// vertex and retry each remaining connected piece.
	std::set<int> retry;
	for (int f : group) {
	    const auto &t = top.mesh.faces[f];
	    if (retries > 0 && !blocked.empty() && !blocked.count(t[0]) &&
		    !blocked.count(t[1]) && !blocked.count(t[2])) {
		retry.insert(f);
		continue;
	    }
	    residual.push_back(f);
	}
	while (!retry.empty()) {
	    Region part{*retry.begin()};
	    retry.erase(retry.begin());
	    for (size_t k = 0; k < part.size(); ++k) {
		const auto &t = top.mesh.faces[part[k]];
		for (int j = 0; j < 3; ++j) {
		    auto neighbor = top.left.find({t[(j+1)%3],t[j]});
		    if (neighbor != top.left.end() && retry.erase(neighbor->second))
			part.push_back(neighbor->second);
		}
	    }
	    if (!process(part,retries-1))
		return false;
	}
	return true;
    }
};

// A free ear retracts onto its base. Conversely, a narrow triangle
// with one free edge retracts onto the other two edges. Split that
// triangle at the closest point on its free edge to the apex. On
// either half the retraction is affine, moving only the split point.
// Bound each independent layer by its worst motion and add layers.
static bool
peel(bot_shell &core, const Topology &top, double &cost, double allowance)
{
    const auto &m = top.mesh;
    std::vector<bool> removed(m.faces.size()), boundary(m.points.size());
    std::set<int> active;
    for (auto edge : top.left) {
	if (top.left.count({edge.first.second,edge.first.first}))
	    continue;
	active.insert(edge.second);
	boundary[edge.first.first] = true;
    }
    auto folded = [&](int f) {
	const auto &t = m.faces[f];
	for (int i = 0; i < 3; ++i)
	    if (top.sharp.count(std::minmax(t[i],t[(i+1)%3])))
		return true;
	return false;
    };
    while (!active.empty()) {
	std::set<int> next, layer;
	double peak = 0;
	for (int f : active) {
	    if (removed[f])
		continue;
	    const auto &t = m.faces[f];
	    Region open, attached, neighbors;
	    for (int i = 0; i < 3; ++i) {
		auto e = top.left.find({t[(i+1)%3],t[i]});
		if (e == top.left.end() || removed[e->second]) {
		    open.push_back(i);
		} else {
		    attached.push_back(i);
		    neighbors.push_back(e->second);
		}
	    }
	    if (attached.empty() || open.empty() ||
		    (!folded(f) && std::none_of(neighbors.begin(),neighbors.end(),folded)))
		continue;
	    bool conflict = false;
	    for (int n : neighbors)
		conflict |= layer.count(n) != 0;
	    if (conflict)
		continue;
	    const int k = open.size() == 1 ? open.front() : attached.front();
	    int a = t[k], b = t[(k+1)%3], v = t[(k+2)%3];
	    // Opening a second fan at a boundary vertex would pinch
	    // the sheet. The two-edge case needs a free ear.
	    if (open.size() == 1 && boundary[v])
		continue;
	    const auto d = m.points[b]-m.points[a], r = m.points[v]-m.points[a];
	    if (!(d*d > 0))
		continue;
	    double delta = (r-d*std::clamp((d*r)/(d*d),0.0,1.0)).Length();
	    if (!(cost+delta <= allowance))
		continue;
	    boundary[v] = true;
	    layer.insert(f);
	    next.insert(neighbors.begin(),neighbors.end());
	    peak = std::max(peak,delta);
	}
	for (int f : layer)
	    removed[f] = true;
	cost += peak;
	active.swap(next);
    }
    if (std::find(removed.begin(),removed.end(),true) == removed.end())
	return false;
    std::vector<int> index(m.points.size(),-1);
    for (size_t f = 0; f < removed.size(); ++f) {
	if (removed[f])
	    continue;
	auto t = m.faces[f];
	for (int &v : t) {
	    if (index[v] < 0) {
		index[v] = int(core.points.size());
		core.points.push_back(m.points[v]);
	    }
	    v = index[v];
	}
	core.faces.push_back(t);
    }
    return true;
}


// The outer sleeve ends on a transverse plane. Clip both halves
// simultaneously so each intersection has one identity. On the
// far side use the exact spline boundary as the base of a ruled
// strip. The correction is zero on the edge or vertex at the far side.
struct Slice {
    bot_shell sleeve;
    Points points;
    std::vector<Region> strip;
    std::vector<Triangle> interior;
    size_t first_cut = 0;
    Region source;

    bool clip(const bot_shell &m, const std::vector<double> &height, double station, double tol)
    {
	points = m.points;
	first_cut = points.size();
	std::map<Edge,int> cuts;
	std::map<int,int> ids;
	for (auto h : height)
	    if (std::abs(h-station) <= tol)
		return false;
	for (const auto &t : m.faces) {
	    Region sides[2];
	    int a = t.back();
	    for (int b : t) {
		if ((height[a] > station) != (height[b] > station)) {
		    auto edge = cuts.emplace(std::minmax(a,b),int(points.size()));
		    if (edge.second) {
			const double fraction = (station-height[a])/(height[b]-height[a]);
			points.push_back(m.points[a]+(m.points[b]-m.points[a])*fraction);
		    }
		    for (auto &side : sides)
			side.push_back(edge.first->second);
		}
		sides[height[b] > station].push_back(b);
		a = b;
	    }
	    for (int &v : sides[0]) {
		auto id = ids.emplace(v,int(source.size()));
		if (id.second) {
		    source.push_back(v);
		    sleeve.points.push_back(points[v]);
		}
		v = id.first->second;
	    }
	    for (size_t i = 2; i < sides[0].size(); ++i)
		sleeve.faces.push_back({sides[0][0],sides[0][i-1],sides[0][i]});
	    if (sides[0].empty())
		interior.push_back(t);
	    else if (!sides[1].empty())
		strip.push_back(std::move(sides[1]));
	}
	return !cuts.empty() && !interior.empty() && !sleeve.faces.empty();
    }

    // The strip meets the uncut end on original straight segments.
    // Only accept a chart layout preserving that entire chain. Match
    // by endpoint and verify the parameterization along each edge.
    bool chart(Assembly &out, const bot_fit_options &opt, double limit, bool flip) const
    {
	bot_shell end;
	std::map<int,int> ids;
	std::set<Edge> rim;
	for (auto t : interior) {
	    for (int j = 0; j < 3; ++j) {
		int a = t[j], c = t[(j+1)%3];
		if (!rim.erase({c,a}))
		    rim.insert({a,c});
	    }
	    for (auto &i : t) {
		auto id = ids.emplace(i,int(end.points.size()));
		if (id.second)
		    end.points.push_back(points[i]);
		i = id.first->second;
	    }
	    end.faces.push_back(t);
	}
	if (rim.empty())
	    return false;
	bot_chart_fit fit, trial;
	bot_skeleton graph;
	bool smooth = false;
	std::unique_ptr<bu_vls,decltype(&bu_vls_vlsfree)> log(bu_vls_vlsinit(),bu_vls_vlsfree);
	try {
	    if (!bot_fit_shell(fit,trial,end,opt,limit,out.tol,bot_pairing::initial,graph,smooth,log.get(),false))
		return false;
	} catch (const std::runtime_error &) {
	    return false;
	}
	auto &b = fit.full;
	if (!b.IsValid() || size_t(b.m_F.Count()) >= interior.size())
	    return false;
	if (flip)
	    b.Flip();
	for (int i = 0; i < b.m_E.Count(); ++i) {
	    const auto &e = b.m_E[i];
	    if (e.m_ti.Count() != 1)
		continue;
	    int a = -1, c = -1;
	    auto it = rim.begin();
	    for (; it != rim.end(); ++it) {
		a = it->first;
		c = it->second;
		if (points[a].DistanceTo(e.PointAtStart()) > out.tol)
		    std::swap(a,c);
		if (points[a].DistanceTo(e.PointAtStart()) <= out.tol &&
			points[c].DistanceTo(e.PointAtEnd()) <= out.tol)
		    break;
	    }
	    if (it == rim.end())
		return false;
	    rim.erase(it);
	    ON_NurbsCurve line;
	    if (e.GetNurbForm(line) != 1 || line.IsRational() || !line.SetDomain(0,1))
		return false;
	    if (!tracks_chord(line,points[a],points[c],out.tol))
		return false;
	    for (int j = 0; j < 2; ++j) {
		const int index = out.b.m_V.Count()+e.m_vi[j];
		if (out.vertices.emplace(j ? c : a,index).first->second != index)
		    return false;
	    }
	    out.edges.emplace(std::minmax(a,c),out.b.m_E.Count()+i);
	}
	if (!rim.empty())
	    return false;
	out.b.Append(b);
	return true;
    }

    bool attach(Assembly &out, const Region &join, double limit, const bot_fit_options &opt)
    {
	ON_Brep &b = out.b;
	if (join.size() != points.size()-first_cut || b.m_E.Count() <= int(join.size()))
	    return false;
	const bool flip = b.m_F[0].m_bRev;
	if (flip)
	    b.Flip();
	Points moved = points;
	// The first outer trim is the seam. The next run follows the
	// upper rim once, with one edge per intersected triangle.
	for (size_t i = 0; i < join.size(); ++i) {
	    int a = source[join[i]], c = source[join[(i+1)%join.size()]];
	    const auto &e = b.m_E[int(i)+1];
	    out.vertices[a] = e.m_vi[0];
	    out.edges[std::minmax(a,c)] = e.m_edge_index;
	    moved[a] = e.PointAtStart();
	}
	if (!chart(out,opt,limit,flip))
	    return false;
	for (auto t : strip) {
	    if (flip)
		std::reverse(t.begin(),t.end());
	    auto start = std::find_if(t.begin(),t.end(),[&](int i) { return size_t(i) >= first_cut; });
	    if (start == t.end())
		return false;
	    if (size_t(t.front()) >= first_cut && size_t(t.back()) >= first_cut)
		start = t.end()-1;
	    std::rotate(t.begin(),start,t.end());
	    int a = t[0], c = t[1], v = t[2], w = t.back();
	    const auto n = normal(points,{a,c,v});
	    auto it = out.edges.find(std::minmax(a,c));
	    if (it == out.edges.end())
		return false;
	    const auto &edge = b.m_E[it->second];
	    const auto *arc = ON_NurbsCurve::Cast(edge.EdgeCurveOf());
	    if (!arc || edge.m_vi[0] != out.vertices[c] || edge.m_vi[1] != out.vertices[a])
		return false;
	    ON_NurbsCurve rail(*arc);
	    if (!rail.Reverse() || !rail.SetDomain(0,1))
		return false;
	    // The correction tapers linearly to zero at the chart.
	    if (!tracks_chord(rail,points[a],points[c],limit-out.tol))
		return false;
	    if (!out.taper(a,c,v,w,moved,rail,n))
		return false;
	}
	// Every edge touched by the bridge must be sewn.
	for (const auto &entry : out.edges)
	    if (b.m_E[entry.second].m_ti.Count() != 2)
		return false;
	if (flip)
	    b.Flip();
	return finish_brep(b,out.tol) && b.IsValid();
    }
};

static bool
partial(ON_Brep &out, const Topology &top, const bot_fit_options &opt, double limit, double tol, bot_loft_result &result)
{
    if (top.sharp.empty())
	return false;
    const auto &m = top.mesh;
    ON_3dVector axis(0,0,0);
    Region rim;
    for (const auto &entry : top.left) {
	int a = entry.first.first, b = entry.first.second;
	if (top.left.count({b,a}))
	    continue;
	rim.push_back(a);
	const auto &origin = m.points[rim.front()];
	axis += ON_CrossProduct(m.points[a]-origin,m.points[b]-origin);
    }
    if (rim.empty() || !axis.Unitize())
	return false;
    std::vector<double> height;
    double farthest = 0;
    for (auto p : m.points) {
	double h = (p-m.points[rim.front()])*axis;
	height.push_back(h);
	if (std::abs(h) > std::abs(farthest))
	    farthest = h;
    }
    if (farthest < 0)
	for (double &h : height)
	    h = -h;
    for (int v : rim)
	if (std::abs(height[v]) > limit)
	    return false;
    // Keep both triangles incident to each crease in the charted end.
    double stop = std::abs(farthest);
    for (auto e : top.sharp) {
	for (auto side : {e,Edge(e.second,e.first)})
	    for (int v : m.faces[top.left.at(side)])
		stop = std::min(stop,height[v]);
    }
    const double total = twice_area(m);
    // Try progressively wider clearances from the protected fan.
    for (int offset : {1,2,4,8,16,32}) {
	double station = stop-offset*limit;
	if (!(station > limit))
	    break;
	Slice slice;
	if (!slice.clip(m,height,station,tol))
	    continue;
	double coverage = twice_area(slice.sleeve)/total;
	if (coverage <= bot_loft_result::majority_threshold)
	    break;
	Topology band(slice.sleeve,opt.crease);
	ON_Brep candidate;
	Region join;
	for (size_t i = 0; i < slice.source.size(); ++i)
	    if (size_t(slice.source[i]) >= slice.first_cut)
		join.push_back(int(i));
	double peak = 0;
	if (!bot_fit_periodic(candidate,band,limit,tol,false,peak,&join))
	    continue;
	Assembly assembly{candidate,tol,{},{}};
	if (!slice.attach(assembly,join,limit,opt))
	    continue;
	result.bound = limit;
	result.coverage = result.qualifying = coverage;
	result.transitions = int(slice.strip.size());
	result.periodic = true;
	out = candidate;
	return true;
    }
    return false;
}


using Cell = std::array<ON_3dPoint,4>;

// The bilinear patch projects to a convex quadrilateral. On the
// overlap with a source triangle, displacement along z is bilinear
// relative to its plane. Bound it by corner values, subdividing only
// when a corner outside the overlap makes the bound inconclusive.
struct ProjectedFacet {
    std::array<ON_3dPoint,3> p;
    ON_3dVector slope, z;

    bool check(const Cell &q, double limit, double &peak, int depth, int &work) const
    {
	if (--work < 0)
	    return false;
	double error = 0;
	for (auto v : q)
	    error = std::max(error,std::abs((v-p[0])*slope));
	if (error <= limit) {
	    peak = std::max(peak,error);
	    return true;
	}
	auto apart = [&](const auto &a, const auto &b) {
	    auto l = a.back();
	    for (auto r : a) {
		auto inward = ON_CrossProduct(z,r-l);
		if (std::all_of(b.begin(),b.end(),[&](auto v) { return (v-l)*inward < 0; }))
		    return true;
		l = r;
	    }
	    return false;
	};
	if (apart(p,q) || apart(q,p))
	    return true;
	if (depth <= 0)
	    return false;
	Cell mid;
	for (int i = 0; i < 4; ++i)
	    mid[i] = (q[i]+q[(i+1)%4])*0.5;
	auto center = (mid[0]+mid[2])*0.5;
	for (int i = 0; i < 4; ++i)
	    if (!check({q[i],mid[i],center,mid[(i+3)%4]},limit,peak,depth-1,work))
		return false;
	return true;
    }
};

struct Rail {
    std::map<double,ON_3dPoint> knots;

    bool set(const Loop &ids, const Points &points, std::set<double> &axis)
    {
	double length = 0;
	std::vector<double> distances{0};
	for (size_t i = 1; i < ids.size(); ++i) {
	    length += points[ids[i]].DistanceTo(points[ids[i-1]]);
	    distances.push_back(length);
	}
	if (!(length > 0) || !std::isfinite(length))
	    return false;
	for (size_t i = 0; i < ids.size(); ++i) {
	    double t = distances[i]/length;
	    if (!knots.emplace(t,points[ids[i]]).second)
		return false;
	    axis.insert(t);
	}
	return true;
    }

    ON_3dPoint at(double t) const
    {
	auto b = knots.lower_bound(t);
	if (b->first <= t)
	    return b->second;
	auto a = std::prev(b);
	return a->second+(b->second-a->second)*((t-a->first)/(b->first-a->first));
    }
};

enum class PanelFit { independent, paired, smooth, knots, reduce };

struct Skin {
    // Bound the recursive cell/triangle tests independently for
    // constructing the pair and for tightening each skin's bounds.
    static constexpr int max_depth = 12;
    static constexpr int max_tests = 2000000;

    Panel panel;
    Rail side[4]; // bottom, right, top, left, all in increasing parameter order
    std::set<double> u;
    std::vector<ProjectedFacet> facets;
    std::unique_ptr<ON_NurbsSurface> surface;

    bool prepare(const Topology &top, const Region &group, const std::set<Edge> &shared,
	    std::set<double> &v)
    {
	const auto &points = top.mesh.points;
	if (!panel.project(top,group,points,{}) || panel.loops.size() != 1)
	    return false;
	const auto &ring = panel.loops.front();
	auto rail = [&](size_t i) {
	    return shared.count(std::minmax(ring[i%ring.size()],ring[(i+1)%ring.size()])) != 0;
	};
	std::vector<size_t> corners;
	for (size_t i = 0; i < ring.size(); ++i)
	    if (rail(i) != rail(i+1))
		corners.push_back(i+1);
	if (corners.size() != 4)
	    return false;
	// Start at the end containing the least numbered corner, so
	// both oppositely oriented disks traverse the rails in lockstep.
	size_t start = 0;
	for (size_t i = 1; i < corners.size(); ++i)
	    if (ring[corners[i]%ring.size()] < ring[corners[start]%ring.size()])
		start = i;
	if (rail(corners[start]))
	    start = (start+3)%4;
	for (size_t i = 0; i <= start; ++i)
	    corners.push_back(corners[i]+ring.size());
	for (int i = 0; i < 4; ++i) {
	    Loop ids;
	    for (size_t j = corners[start+i]; j <= corners[start+i+1]; ++j)
		ids.push_back(ring[j%ring.size()]);
	    if (i >= 2)
		std::reverse(ids.begin(),ids.end());
	    if (!side[i].set(ids,points,(i%2) ? v : u))
		return false;
	    size_t k = 0;
	    for (const auto &entry : side[i].knots) {
		const double t = entry.first;
		panel.uv.at(ids[k++]) = (i%2) ? UV(i == 1,t) : UV(t,i == 2);
	    }
	}
	for (int f : group) {
	    const auto &t = top.mesh.faces[f];
	    auto n = top.normals[f];
	    if (!(n*panel.z > ON_SQRT_EPSILON))
		return false;
	    facets.push_back({{points[t[0]],points[t[1]],points[t[2]]},n/(n*panel.z),panel.z});
	}
	return true;
    }

    // Coons interpolation supplies the in-plane coordinates. Intersect
    // the projection ray with the input disk for the elevation.
    bool node(double s, double t, ON_3dPoint &p) const
    {
	auto l = side[3].at(t), r = side[1].at(t);
	auto a = side[0].at(s), b = side[2].at(s);
	if (s <= 0 || s >= 1) {
	    p = s <= 0 ? l : r;
	    return true;
	}
	if (t <= 0 || t >= 1) {
	    p = t <= 0 ? a : b;
	    return true;
	}
	auto chord = [&](const Rail &path) {
	    return path.at(0)*(1-s)+path.at(1)*s;
	};
	p = l*(1-s)+r*s+(a-chord(side[0]))*(1-t)+(b-chord(side[2]))*t;
	for (const auto &f : facets) {
	    auto prev = f.p.back();
	    bool inside = true;
	    for (auto q : f.p) {
		if (ON_CrossProduct(q-prev,p-prev)*panel.z < 0)
		    inside = false;
		prev = q;
	    }
	    if (inside) {
		p += panel.z*((f.p[0]-p)*f.slope);
		return true;
	    }
	}
	return false;
    }

    // Bisect the direction with greater midpoint sag. In a tie
    // refine both, since mixed curvature can elude edge probes.
    bool refine(const Cell &q, int i, int j, std::set<double> &more_u,
	    std::set<double> &more_v) const
    {
	const double s0 = surface->Knot(0,i-1), s1 = surface->Knot(0,i);
	const double t0 = surface->Knot(1,j-1), t1 = surface->Knot(1,j);
	const double s = (s0+s1)*0.5, t = (t0+t1)*0.5;
	if (!(s0 < s && s < s1 && t0 < t && t < t1))
	    return false;
	ON_3dPoint a,b,c,d;
	if (!node(s,t0,a) || !node(s,t1,b) || !node(s0,t,c) || !node(s1,t,d))
	    return false;
	double du = std::max(a.DistanceTo((q[0]+q[1])*0.5),b.DistanceTo((q[3]+q[2])*0.5));
	double dv = std::max(c.DistanceTo((q[0]+q[3])*0.5),d.DistanceTo((q[1]+q[2])*0.5));
	if (du >= dv)
	    more_u.insert(s);
	if (dv >= du)
	    more_v.insert(t);
	return true;
    }

    static Cell cell(const ON_NurbsSurface &net, int i, int j)
    {
	Cell q;
	net.GetCV(i,j,q[0]);
	net.GetCV(i+1,j,q[1]);
	net.GetCV(i+1,j+1,q[2]);
	net.GetCV(i,j+1,q[3]);
	return q;
    }

    // The bilinear test stops as soon as a cell fits. Tighten that
    // certificate locally before giving the remaining displacement
    // to the tangent solve. A near-limit cell then constrains only
    // controls in its support, not the whole skin.
    std::unique_ptr<ON_NurbsSurface> smooth(const ON_NurbsSurface &net, double limit,
	    double tol, PanelFit mode, int &saved, ON_NurbsSurface *full = nullptr) const
    {
	const int w = net.SpanCount(0), h = net.SpanCount(1);
	const bool compact = mode == PanelFit::knots || mode == PanelFit::reduce;
	int work = max_tests, extra = max_tests;
	std::vector<double> bounds, tighter;
	bounds.reserve(size_t(w)*h);
	for (int j = 0; j < h; ++j) {
	    for (int i = 0; i < w; ++i) {
		const Cell q = cell(net,i,j);
		double peak = 0, refined = 0;
		for (const auto &f : facets) {
		    // Quantize the available slack in quarters. A failed
		    // subdivision contributes nothing to the certificate.
		    constexpr int levels = 4;
		    for (int k = 1; k <= levels; ++k) {
			double error = 0;
			if (f.check(q,limit*(double(k)/levels),error,max_depth,work)) {
			    peak = std::max(peak,error);
			    // Recover slack for compaction without changing
			    // the reference fit. Bisect the last quarter to
			    // resolve 1/32 of the original budget. Keep the
			    // last proven bound if the extra work runs out.
			    double lo = limit*(double(k-1)/levels);
			    constexpr int bisections = 3;
			    for (int n = 0; compact && n < bisections && extra > 0 && error > lo; ++n) {
				double mid = (lo+error)/2, smaller = 0;
				if (f.check(q,mid,smaller,max_depth,extra))
				    error = smaller;
				else
				    lo = mid;
			    }
			    refined = std::max(refined,error);
			    break;
			}
			if (work <= 0 || k == levels)
			    return nullptr;
		    }
		}
		bounds.push_back(peak);
		tighter.push_back(refined);
	    }
	}

	// libbrep works in cell indices. Keep every break fully split
	// so the map back to the nonuniform rail parameters is affine
	// on each cell. Only try removing copies after this mapping.
	ON_NurbsSurface grid(net);
	for (int d : {0,1})
	    for (int i = 0; i < grid.KnotCount(d); ++i)
		if (!grid.SetKnot(d,i,i))
		    return nullptr;
	auto result = std::make_unique<ON_NurbsSurface>();
	const size_t max_controls = size_t(degree*w+1)*(degree*h+1);
	if (!on_fit::smooth_trimmed_grid(grid,bounds,limit,max_controls,*result,false))
	    return nullptr;
	for (int d : {0,1}) {
	    const int p = result->Degree(d);
	    if (result->KnotCount(d) != p*net.KnotCount(d))
		return nullptr;
	    for (int i = 0; i < result->KnotCount(d); ++i)
		if (!result->SetKnot(d,i,net.Knot(d,i/p)))
		    return nullptr;
	}
	// The solver checks its own average normal. Also require the
	// original one-to-one projection, including on warped cells.
	for (int j = 0; j < h; ++j) {
	    for (int i = 0; i < w; ++i) {
		ON_BezierSurface span;
		if (!result->ConvertSpanToBezier(i*result->Degree(0),j*result->Degree(1),span))
		    return nullptr;
		ON_NurbsSurface patch(span);
		if (!patch.IncreaseDegree(0,degree) || !patch.IncreaseDegree(1,degree) ||
			!on_fit::bicubic_regular(patch,panel.z))
		    return nullptr;
	    }
	}
	if (full)
	    *full = *result;
	if (compact) {
	    ON_NurbsSurface small;
	    if (on_fit::compact_loft_grid(net,*result,tighter,limit,tol,panel.z,
			mode == PanelFit::reduce,small)) {
		saved += result->CVCount()-small.CVCount();
		*result = std::move(small);
	    }
	}
	return result;
    }

    size_t capacity() const
    {
	constexpr size_t controls_per_triangle = 8;
	return controls_per_triangle*facets.size();
    }

    bool regular(const Cell &q) const
    {
	// The bilinear Jacobian is affine in the cell. Strictly
	// positive projected corners and the simple, unchanged
	// perimeter give a bijection onto the source projection.
	for (int k = 0; k < 4; ++k) {
	    auto n = ON_CrossProduct(q[(k+1)%4]-q[k],q[(k+3)%4]-q[k]);
	    if (!(n*panel.z > ON_SQRT_EPSILON*n.Length()))
		return false;
	}
	return true;
    }

    bool grid(const std::set<double> &v, double limit, double &peak, int &work,
	    std::set<double> &more_u, std::set<double> &more_v)
    {
	// Limit both the control net and the cell/triangle search
	// before allocating or intersecting rays.
	// Allow the planning grid two strips, each with up to twice
	// its final control budget before local column removal.
	constexpr size_t planning_factor = 4;
	if (work <= 0 || u.size() > std::min(planning_factor*capacity(),
		    size_t(work)/facets.size())/v.size())
	    return false;
	const int nu = int(u.size()), nv = int(v.size());
	surface = std::make_unique<ON_NurbsSurface>(3,false,2,2,nu,nv);
	int i = 0;
	for (double s : u) {
	    surface->SetKnot(0,i,s);
	    int j = 0;
	    for (double t : v) {
		ON_3dPoint p;
		if (!node(s,t,p))
		    return false;
		if (!i)
		    surface->SetKnot(1,j,t);
		surface->SetCV(i,j,p);
		++j;
	    }
	    ++i;
	}
	for (i = 1; i < nu; ++i) {
	    for (int j = 1; j < nv; ++j) {
		const Cell q = cell(*surface,i-1,j-1);
		if (!regular(q))
		    return false;
		for (const auto &f : facets) {
		    if (!f.check(q,limit,peak,max_depth,work)) {
			if (work <= 0 || !refine(q,i,j,more_u,more_v))
			    return false;
			break;
		    }
		}
	    }
	}
	return true;
    }
};

// A transverse cut lets a column terminate on a shared profile.
// Keep one strip's stations and use a subset on the other. The
// finer side must interpolate the same profile at its extra knots.
using Strips = std::array<ON_NurbsSurface,2>;

struct StripLayout {
    const Skin &skin;
    const ON_NurbsSurface &net;
    int cut;
    int end;
    std::set<int> keep;

    ON_3dPoint point(int i, int j) const
    {
	return ON_3dPoint(net.CV(i,j));
    }

    ON_3dPoint chord(int a, int b, int i, int j) const
    {
	const double f = (net.Knot(0,i)-net.Knot(0,a))/(net.Knot(0,b)-net.Knot(0,a));
	return point(a,j)+(point(b,j)-point(a,j))*f;
    }

    bool removable(int a, int b, double limit, double tol, int &work) const
    {
	// A later merge can subsume an earlier one. Recheck every
	// original end station, including its parameterization.
	for (int col = a+1; col < b; ++col)
	    if (point(col,end).DistanceTo(chord(a,b,col,end)) > tol)
		return false;
	auto check = [&](const Cell &q) {
	    if (!skin.regular(q))
		return false;
	    double peak = 0;
	    for (const auto &f : skin.facets)
		if (!f.check(q,limit,peak,Skin::max_depth,work))
		    return false;
	    return true;
	};
	for (int j = std::min(cut,end); j < std::max(cut,end); ++j)
	    if (!check({point(a,j),point(b,j),point(b,j+1),point(a,j+1)}))
		return false;
	// The opposite strip changes only in the row touching the cut.
	const int next = cut+(end ? -1 : 1);
	for (int k = a; k < b; ++k) {
	    Cell q = {chord(a,b,k,cut),chord(a,b,k+1,cut),point(k+1,next),point(k,next)};
	    if (end)
		std::reverse(q.begin(),q.end());
	    if (!check(q))
		return false;
	}
	return true;
    }

    bool build(Strips &parts, double limit, double tol, int &work)
    {
	const int n = net.CVCount(0), last = net.CVCount(1)-1;
	for (int i = 0; i < n; ++i)
	    keep.insert(i);
	for (auto it = std::next(keep.begin()); std::next(it) != keep.end(); ) {
	    if (removable(*std::prev(it),*std::next(it),limit,tol,work))
		it = keep.erase(it);
	    else
		++it;
	    if (work <= 0)
		return false;
	}
	for (int r : {0,1}) {
	    const int lo = r ? cut : 0, hi = r ? last : cut;
	    const bool coarse = r == (end ? 1 : 0);
	    const int width = coarse ? int(keep.size()) : n;
	    auto &s = parts[r];
	    if (!s.Create(3,false,2,2,width,hi-lo+1))
		return false;
	    for (int j = lo; j <= hi; ++j)
		s.SetKnot(1,j-lo,net.Knot(1,j));
	    int col = 0;
	    for (int i = 0; i < n; ++i) {
		auto it = keep.lower_bound(i);
		if (coarse && *it != i)
		    continue;
		s.SetKnot(0,col,net.Knot(0,i));
		for (int j = lo; j <= hi; ++j) {
		    const auto p = j == cut && *it != i ? chord(*std::prev(it),*it,i,j) : point(i,j);
		    s.SetCV(col,j-lo,p);
		}
		++col;
	    }
	    if (!s.IsValid())
		return false;
	}
	return true;
    }
};

// Use the original cells for both measurements. A vanished knot then
// contributes zero jump instead of silently changing the sample set.
struct Jumps {
    double energy = 0, length = 0, peak = 0;

    bool interval(const ON_NurbsSurface &grid, int i, int j, bool along_u,
	    const ON_NurbsSurface &a, const ON_NurbsSurface &b)
    {
	const double u = grid.Knot(0,i), v = grid.Knot(1,j);
	const double start = along_u ? u : v;
	const double end = along_u ? grid.Knot(0,i+1) : grid.Knot(1,j+1);
	const double span = end-start;
	// Use the exact knots at both ends. Rounding an endpoint into
	// the adjacent span would defeat one-sided derivative evaluation.
	constexpr int samples = 4*(degree+1);
	for (int k = -1; k <= samples; ++k) {
	    const bool last = k == samples;
	    const double t = k < 0 ? start : last ? end : start+span*((k+0.5)/samples);
	    const double x = along_u ? t : u, y = along_u ? v : t;
	    // At a knot intersection, approach both sides from within
	    // this interval (OpenNURBS quadrants NE, NW, SW, SE).
	    const int first = last ? 3 : (along_u ? 4 : 2);
	    const int second = last ? (along_u ? 2 : 4) : 1;
	    ON_3dPoint p;
	    ON_3dVector du,dv;
	    if (!a.Ev1Der(x,y,p,du,dv,first))
		return false;
	    const auto n = ON_CrossProduct(du,dv);
	    if (!b.Ev1Der(x,y,p,du,dv,second))
		return false;
	    const auto m = ON_CrossProduct(du,dv);
	    if (!(n*m > 0))
		return false;
	    const double angle = std::atan2(ON_CrossProduct(n,m).Length(),n*m);
	    peak = std::max(peak,angle);
	    if (k < 0 || last)
		continue;
	    const double w = span*(along_u ? du : dv).Length();
	    length += w;
	    energy += w*angle*angle;
	}
	return true;
    }

    bool preserves(const Jumps &before) const
    {
	return peak <= before.peak+ON_SQRT_EPSILON &&
	    energy/length <= (1+ON_SQRT_EPSILON)*before.energy/before.length+ON_EPSILON;
    }
};

struct StripScore {
    Jumps seam, all;

    bool measure(const ON_NurbsSurface &grid, int cut, const ON_NurbsSurface &lower,
	    const ON_NurbsSurface &upper, bool seam_only = false)
    {
	const int w = grid.SpanCount(0), h = grid.SpanCount(1);
	for (int j = seam_only ? cut : 0; j < (seam_only ? cut+1 : h); ++j) {
	    const auto &row = j < cut ? lower : upper;
	    for (int i = 0; i < w; ++i) {
		if (!seam_only && i && !all.interval(grid,i,j,false,row,row))
		    return false;
		if (j == cut) {
		    if (!seam.interval(grid,i,j,true,lower,upper))
			return false;
		} else if (j && !all.interval(grid,i,j,true,row,row)) {
		    return false;
		}
	    }
	}
	all.energy += seam.energy;
	all.length += seam.length;
	all.peak = std::max(all.peak,seam.peak);
	return seam.length > 0;
    }

    bool preserves(const StripScore &before) const
    {
	return seam.preserves(before.seam) && all.preserves(before.all);
    }
};

static bool
split_skin(const Skin &s, int cut, Strips &best, double limit, double tol, int &work, bool smooth)
{
    const auto &net = *s.surface;
    StripScore before;
    if (!before.measure(net,cut,net,net,smooth))
	return false;
    // Charge the pair of strips together. The shorter strip may
    // need most of the controls, but the cut must still save space.
    int cost = net.CVCount();
    for (int end : {0,net.SpanCount(1)}) {
	Strips trial;
	StripLayout layout{s,net,cut,end,{}};
	if (!layout.build(trial,limit,tol,work))
	    continue;
	int controls = trial[0].CVCount()+trial[1].CVCount();
	StripScore after;
	if (size_t(controls) > 2*s.capacity() || controls >= cost ||
		!after.measure(net,cut,trial[0],trial[1],smooth) || !after.preserves(before))
	    continue;
	best = std::move(trial);
	cost = controls;
    }
    return cost < net.CVCount();
}

// A rail can be cut inside a source edge. Use its original endpoints
// as the key on both skins so their trims share the new vertex, and
// retain the source edge for the final dihedral check.
using RailCuts = std::map<Edge,int>;

static bool
append_strips(Trial &fit, const Panel &panel, Strips &parts, RailCuts &cuts)
{
    const double cut = parts[0].Domain(1).Max();
    Panel strip[2];
    for (auto &p : strip)
	p.loops.emplace_back();
    int left = -1, right = -1;
    auto add = [&](int id, UV q) {
	for (int r : {0,1}) {
	    if (r ? q.y < cut : q.y > cut)
		continue;
	    strip[r].loops.front().push_back(id);
	    strip[r].uv.emplace(id,q);
	}
	// Only a vertex added to both loops lies on the cut.
	if (strip[0].uv.count(id) && strip[1].uv.count(id))
	    (q.x > 0 ? right : left) = id;
    };
    const auto &ring = panel.loops.front();
    int a = ring.back();
    for (int b : ring) {
	const auto p = panel.uv.at(a), q = panel.uv.at(b);
	if (std::min(p.y,q.y) < cut && cut < std::max(p.y,q.y)) {
	    const Edge key = std::minmax(a,b);
	    if (!fit.top.sharp.count(key))
		return false;
	    auto v = cuts.emplace(key,int(fit.points.size()));
	    if (v.second)
		fit.points.push_back(fit.points[a]+(fit.points[b]-fit.points[a])*((cut-p.y)/(q.y-p.y)));
	    add(v.first->second,UV(p.x,cut));
	}
	add(b,q);
	a = b;
    }
    if (left < 0 || right < 0 || left == right)
	return false;

    // The two skins have identical cut endpoints but distinct profiles.
    // Share the edge between strips only within this skin.
    const Edge key = std::minmax(left,right);
    std::unique_ptr<ON_Curve> iso(parts[0].IsoCurve(0,cut));
    auto rail = std::make_unique<ON_NurbsCurve>();
    if (fit.out.edges.count(key) || !iso || !iso->GetNurbForm(*rail) || !rail->Reverse())
	return false;
    std::map<Edge,std::unique_ptr<ON_NurbsCurve>> seam;
    seam.emplace(Edge{right,left},std::move(rail));
    if (!fit.out.append(strip[0],fit.points,std::make_unique<ON_NurbsSurface>(std::move(parts[0])),std::move(seam)) ||
	    !fit.out.append(strip[1],fit.points,std::make_unique<ON_NurbsSurface>(std::move(parts[1]))))
	return false;
    auto it = fit.out.edges.find(key);
    if (it == fit.out.edges.end() || fit.out.b.m_E[it->second].m_ti.Count() != 2)
	return false;
    fit.out.edges.erase(it);
    return true;
}


using SplitPair = std::array<Strips,2>;

// Give the rails a height function along a common normal. Bound its
// Lipschitz constant along each monotone chain, and between chains
// using a separating direction in the reference plane.
static bool
separated(const Skin &a, const Skin &b, const SplitPair *parts = nullptr)
{
    const auto &left = a.side[3], &right = a.side[1];
    auto across = right.at(0)-left.at(0);
    auto along = (left.at(1)-left.at(0))+(right.at(1)-right.at(0));
    ON_3dVector z = ON_CrossProduct(across,along);
    if (!z.Unitize())
	return false;
    const auto origin = left.at(0);
    double low = 0, high = 0, gap = 0, slope = 0;
    for (auto rail : {&left,&right}) {
	auto axis = rail->at(1)-rail->at(0);
	if (!axis.Unitize())
	    return false;
	auto prev = rail->knots.begin();
	for (auto it = std::next(prev); it != rail->knots.end(); ++it) {
	    auto d = it->second-prev->second;
	    if (!(axis*d > 0))
		return false;
	    slope = std::max(slope,std::abs(z*d)/(axis*d));
	    prev = it;
	}
	auto x = ON_CrossProduct(axis,z);
	if (!x.Unitize())
	    return false;
	double l = -DBL_MAX, r = DBL_MAX;
	for (auto path : {&left,&right}) {
	    for (const auto &k : path->knots) {
		auto v = k.second-origin;
		low = std::min(low,z*v);
		high = std::max(high,z*v);
		if (path == &left)
		    l = std::max(l,x*v);
		else
		    r = std::min(r,x*v);
	    }
	}
	gap = std::max(gap,r-l);
    }
    if (!(gap > 0))
	return false;
    slope = std::max(slope,(high-low)/gap);
    // Every control in a strip must lie above (or below) the cone
    // from the corresponding point on one rail. Nonnegative spline
    // weights preserve it over each nonempty span. By the triangle
    // inequality two opposite cones cannot meet off the rails.
    auto clear = [&](const ON_NurbsSurface &s, ON_3dVector up) {
	int last = s.CVCount(0)-1;
	const int degree_u = s.Degree(0);
	for (int i = 0; i+degree_u <= last; ++i) {
	    if (!(s.Knot(0,i+degree_u-1) < s.Knot(0,i+degree_u)))
		continue;
	    auto outside = [&](int rail) {
		for (int j = 0; j < s.CVCount(1); ++j) {
		    ON_3dPoint p,q;
		    s.GetCV(rail,j,p);
		    for (int k = i; k <= i+degree_u; ++k) {
			if (k == rail)
			    continue;
			s.GetCV(k,j,q);
			if (!((q-p)*up > slope*q.DistanceTo(p)))
			    return false;
		    }
		}
		return true;
	    };
	    if (!outside(0) && !outside(last))
		return false;
	}
	return true;
    };
    auto opposite = [&](ON_3dVector up) {
	if (!parts)
	    return clear(*a.surface,up) && clear(*b.surface,-up);
	for (int r : {0,1})
	    if (!clear((*parts)[0][r],up) || !clear((*parts)[1][r],-up))
		return false;
	return true;
    };
    return opposite(z) || opposite(-z);
}

// A provisional cut may move a jump to a neighboring knot.
// Compare the finished skin against the entire unsplit grid.
static bool
smooth_strips(const Skin &skin, Strips &parts, int cut, double limit, double tol,
	PanelFit mode, bot_loft_result &result)
{
    const auto &net = *skin.surface;
    StripScore before;
    if (!before.measure(net,cut,net,net))
	return false;
    auto preserves = [&](const Strips &pair) {
	StripScore score;
	return score.measure(net,cut,pair[0],pair[1]) && score.preserves(before);
    };

    Strips next, full;
    int saved = 0;
    for (int r : {0,1}) {
	auto smooth = skin.smooth(parts[r],limit,tol,mode,saved,&full[r]);
	if (!smooth)
	    return preserves(parts);
	next[r] = std::move(*smooth);
    }
    if (preserves(next)) {
	parts = std::move(next);
	result.controls_saved += saved;
    } else if (saved && preserves(full)) {
	// Compaction may change the approach angle at the cut.
	// Retain the grid with the pinned boundary derivatives.
	parts = std::move(full);
    } else {
	return preserves(parts);
    }
    ++result.smoothed;
    return true;
}

// Sample the interior of the station sequence. Optimize the combined
// control count only after both sides have certified the same cut.
static bool
split_pair(Trial &fit, Skin (&skin)[2], PanelFit mode, bot_loft_result &result, RailCuts &cuts)
{
    const int spans = skin[0].surface->SpanCount(1);
    // Start at roughly eighths of the station sequence, leaving
    // room in the bounded search for the gaps between samples.
    constexpr int divisions = 8;
    const int stride = std::max(1,spans/divisions);
    SplitPair best;
    int selected = 0, cost = std::numeric_limits<int>::max();
    int work = Skin::max_tests;
    // If the coarse search misses a narrow feasible interval, spend
    // the remaining cell test budget on the intervening stations.
    std::vector<int> stations;
    for (int cut = stride; cut < spans; cut += stride)
	stations.push_back(cut);
    for (int cut = 1; cut < spans; ++cut)
	if (cut%stride)
	    stations.push_back(cut);
    for (int cut : stations) {
	if (work <= 0 || (selected && cut%stride))
	    break;
	SplitPair pair;
	int count = 0;
	auto build = [&](int k) {
	    return split_skin(skin[k],cut,pair[k],fit.limit,fit.out.tol,work,mode != PanelFit::paired);
	};
	if (!build(0) || !build(1))
	    continue;
	for (const auto &strips : pair)
	    for (const auto &part : strips)
		count += part.CVCount();
	if (count < cost && separated(skin[0],skin[1],&pair)) {
	    selected = cut;
	    cost = count;
	    best = std::move(pair);
	}
    }
    if (!selected)
	return false;

    if (mode != PanelFit::paired) {
	for (int k : {0,1})
	    if (!smooth_strips(skin[k],best[k],selected,fit.limit,fit.out.tol,mode,result))
		return false;
	if (!separated(skin[0],skin[1],&best))
	    return false;
    }
    for (int k : {0,1}) {
	if (!append_strips(fit,skin[k].panel,best[k],cuts))
	    return false;
	for (auto &entry : skin[k].panel.uv)
	    fit.fixed[entry.first] = true;
    }
    result.split = true;
    fit.peak = fit.limit;
    return true;
}


static bool
opposing(Trial &fit, const Region &a, const Region &b, PanelFit mode,
	bot_loft_result &result, RailCuts &cuts)
{
    const auto &top = fit.top;
    std::set<Edge> shared;
    std::set<int> other(b.begin(),b.end());
    for (int f : a) {
	const auto &t = top.mesh.faces[f];
	for (int i = 0; i < 3; ++i) {
	    int l = t[i], r = t[(i+1)%3];
	    auto it = top.left.find({r,l});
	    if (it != top.left.end() && other.count(it->second))
		shared.insert(std::minmax(l,r));
	}
    }
    Skin skin[2];
    std::set<double> v;
    if (shared.size() < 2 || !skin[0].prepare(top,a,shared,v) || !skin[1].prepare(top,b,shared,v) ||
	    skin[0].panel.z*skin[1].panel.z >= 0)
	return false;
    // Both skins must certify at the same longitudinal stations.
    // Bound subdivision and the number of cell/triangle tests over
    // all refinements, including failed trials.
    int work = Skin::max_tests;
    while (true) {
	std::set<double> more_v, more_u[2];
	double peak = 0;
	for (int i : {0,1})
	    if (!skin[i].grid(v,fit.limit,peak,work,more_u[i],more_v))
		return false;
	if (more_v.empty() && more_u[0].empty() && more_u[1].empty()) {
	    fit.peak = peak;
	    break;
	}
	v.insert(more_v.begin(),more_v.end());
	for (int i : {0,1})
	    skin[i].u.insert(more_u[i].begin(),more_u[i].end());
    }
    for (const auto &s : skin)
	if (size_t(s.surface->CVCount()) > s.capacity())
	    return split_pair(fit,skin,mode,result,cuts);
    if (mode != PanelFit::paired) {
	for (auto &s : skin) {
	    auto trial = s.smooth(*s.surface,fit.limit,fit.out.tol,mode,result.controls_saved);
	    if (!trial)
		continue;
	    // The solver certifies the sum of the per-cell prior and
	    // control hull motion against this budget on both sides.
	    fit.peak = fit.limit;
	    s.surface = std::move(trial);
	    ++result.smoothed;
	}
    }
    if (!separated(skin[0],skin[1]))
	return false;
    for (auto &s : skin) {
	if (!fit.out.append(s.panel,fit.points,std::move(s.surface)))
	    return false;
	for (auto &entry : s.panel.uv)
	    fit.fixed[entry.first] = true;
    }
    return true;
}

static bool
panels(ON_Brep &b, const Topology &top, const std::vector<Region> &groups,
	double limit, double tol, bot_loft_result &result, PanelFit mode)
{
    const bool paired = mode != PanelFit::independent;
    const auto &mesh = top.mesh;
    Trial fit{top,limit-tol,{b,tol,{},{}},mesh.points,std::vector<bool>(mesh.points.size()),twice_area(mesh),0,0,0,{}};
    // Rank by area so a finely sampled end cannot displace a skin.
    RailCuts cuts;
    const Region *first = nullptr, *second = nullptr;
    if (paired) {
	double first_area = 0, second_area = 0;
	for (const auto &group : groups) {
	    if (group.size() < 2)
		continue;
	    double area = twice_area(mesh,group);
	    if (area > first_area) {
		second = first;
		second_area = first_area;
		first = &group;
		first_area = area;
	    } else if (area > second_area) {
		second = &group;
		second_area = area;
	    }
	}
	if (!second || second_area < fit.total*bot_loft_result::minimum_panel ||
		first_area+second_area <= fit.total*bot_loft_result::majority_threshold ||
		!opposing(fit,*first,*second,mode,result,cuts))
	    return false;
	fit.fitted = fit.qualifying = first_area+second_area;
    }
    // Bound repeated projections when each cut removes only one fan.
    constexpr int recut_depth = 4;
    for (const auto &group : groups)
	if (&group != first && &group != second && !fit.process(group,recut_depth))
	    return false;
    if (!(fit.fitted > 0) || !fit.finish())
	return false;
    // A shared line can meet a curved surface. Check the normal
    // directions on both sides after fitting, including the ends.
    auto sharp = [&](int first_id, int last_id, int a, int c) {
	auto it = fit.out.edges.find(std::minmax(first_id,last_id));
	if (it == fit.out.edges.end())
	    return false;
	const auto &e = b.m_E[it->second];
	if (e.m_ti.Count() != 2)
	    return false;
	const auto &left = b.m_T[e.m_ti[0]], &right = b.m_T[e.m_ti[1]];
	auto side = [&](const ON_BrepTrim &trim, double t) {
	    const auto uv = trim.PointAt(trim.Domain().ParameterAt(trim.m_bRev3d ? 1-t : t));
	    return trim.Face()->NormalAt(uv.x,uv.y);
	};
	if (fit.out.vertices.at(first_id) != e.m_vi[0])
	    std::swap(a,c);
	const auto n = top.normals[top.left.at({a,c})], m = top.normals[top.left.at({c,a})];
	for (int i = 0; i <= arc_degree; ++i) {
	    const double t = double(i)/arc_degree;
	    const auto l = side(left,t), r = side(right,t);
	    if (!(n*l > 0 && m*r > 0 && l*r <= top.cosine+ON_SQRT_EPSILON &&
			ON_CrossProduct(n,m)*ON_CrossProduct(l,r) >= 0))
		return false;
	}
	return true;
    };
    for (auto edge : top.sharp) {
	auto it = cuts.find(edge);
	int a = edge.first, c = edge.second;
	if (it == cuts.end()) {
	    if (!sharp(a,c,a,c))
		return false;
	} else if (!sharp(a,it->second,a,c) || !sharp(it->second,c,a,c)) {
	    return false;
	}
    }
    result.paired = paired;
    result.coverage = std::min(1.0,fit.fitted/fit.total);
    result.qualifying = std::min(1.0,fit.qualifying/fit.total);
    result.bound = fit.peak+tol;
    return finish_brep(b,tol);
}

/*
 * Amroune, Cuilliere and Francois (2022,
 * doi:10.1016/j.cad.2021.103183) use a curve skeleton to place loft
 * sections along branches and at junctions. Here PCA on each
 * unbranched chain gives a local cutting direction even when the
 * shell's principal axes describe other parts. Leave triangles
 * spanning chains for residual fitting.
 */
static void
section_cuts(std::vector<Region> &groups, const Topology &top, const bot_skeleton &graph)
{
    const auto &mesh = top.mesh;
    if (graph.owner.size() != mesh.points.size())
	return;
    std::vector<int> owner(graph.nodes.size(),-1);
    std::vector<Region> chains;
    std::vector<bg_pca_frame> frames;
    for (size_t i = 0; i < owner.size(); ++i) {
	if (owner[i] >= 0 || graph.neighbors[i].size() != 2)
	    continue;
	std::vector<size_t> chain{i};
	owner[i] = int(chains.size());
	for (size_t k = 0; k < chain.size(); ++k)
	    for (auto j : graph.neighbors[chain[k]])
		if (owner[j] < 0 && graph.neighbors[j].size() == 2) {
		    owner[j] = owner[i];
		    chain.push_back(j);
		}
	// A single skeleton sample has no branch direction. Reserve
	// its label so it cannot be assigned to the following chain.
	chains.emplace_back();
	auto &frame = frames.emplace_back();
	if (chain.size() < 2)
	    continue;
	bg_pca_accumulator moments = BG_PCA_ACCUMULATOR_INIT;
	for (auto j : chain)
	    if (bg_pca_accumulator_add(&moments,graph.nodes[j].data()) != BRLCAD_OK)
		return;
	if (bg_pca_accumulator_frame(&frame,&moments) != BRLCAD_OK)
	    frame = {};
    }
    for (size_t i = 0; i < mesh.faces.size(); ++i) {
	const auto &t = mesh.faces[i];
	int id = owner[graph.owner[t[0]]];
	if (id >= 0 && id == owner[graph.owner[t[1]]] && id == owner[graph.owner[t[2]]])
	    chains[id].push_back(int(i));
    }
    for (size_t i = 0; i < chains.size(); ++i) {
	const auto &c = chains[i];
	if (c.empty())
	    continue;
	const auto &frame = frames[i];
	const ON_3dVector axis(frame.xaxis);
	if (axis.IsZero())
	    continue;
	const ON_3dPoint center(frame.center);
	auto height = [&](int v) { return (mesh.points[v]-center)*axis; };
	// Cut a branch at projected feature intervals, keeping both
	// triangles along any ridge in the charted part. The resulting
	// loops follow existing edges, so no neighboring vertex moves.
	std::set<double> cuts;
	for (int f : c) {
	    const auto &t = mesh.faces[f];
	    int a = t.back();
	    for (int b : t) {
		if (top.sharp.count(std::minmax(a,b)))
		    for (int v : t)
			cuts.insert(height(v));
		a = b;
	    }
	}
	std::map<double,Region> runs;
	for (int f : c) {
	    const auto &t = mesh.faces[f];
	    double low = height(t.front()), high = low;
	    for (int v : t) {
		low = std::min(low,height(v));
		high = std::max(high,height(v));
	    }
	    auto it = cuts.upper_bound(low);
	    if (it == cuts.end() || high <= *it)
		runs[it == cuts.end() ? DBL_MAX : *it].push_back(f);
	}
	for (auto &entry : runs) {
	    trim_section_ends(entry.second,top);
	    if (!entry.second.empty())
		groups.push_back(std::move(entry.second));
	}
    }
}

} // namespace

// An end triangle with two boundary edges would have all three
// corners at the same station. Leave it to the neighboring chart,
// repeating until each remaining triangle has two neighbors.
void
bot_loft::trim_section_ends(Region &run, const Connectivity &top)
{
    std::set<int> active(run.begin(),run.end());
    Region queue = run;
    for (size_t i = 0; i < queue.size(); ++i) {
	const int f = queue[i];
	if (!active.count(f))
	    continue;
	const auto &t = top.mesh.faces[f];
	int a = t.back(), neighbor = -1, count = 0;
	for (int b : t) {
	    auto it = top.left.find({b,a});
	    if (it != top.left.end() && active.count(it->second)) {
		neighbor = it->second;
		++count;
	    }
	    a = b;
	}
	if (count >= 2)
	    continue;
	active.erase(f);
	if (neighbor >= 0)
	    queue.push_back(neighbor);
    }
    run.assign(active.begin(),active.end());
}

std::vector<brep_crease>
bot_crease_reference(const bot_shell &mesh, double crease)
{
    Topology top(mesh,crease);
    std::vector<brep_crease> out;
    for (auto edge : top.sharp) {
	const auto &a = top.normals[top.left.at(edge)];
	const auto &b = top.normals[top.left.at({edge.second,edge.first})];
	ON_Line line(mesh.points[edge.first],mesh.points[edge.second]);
	out.push_back({line,std::atan2(ON_CrossProduct(a,b)*line.Tangent(),a*b)});
    }
    return out;
}

// Anchor the open remainder after removing the section triangles.
// Free edges in the anchored fit interpolate straight chords. After
// sewing, check that both sides still identify the same source IDs.
static bool
pair_remainder(ON_Brep &b, brep_anchor_result &report, const bot_shell &mesh,
	const Region &residual, const bot_fit_options &opt, double limit, double tol,
	const std::vector<ON_3dVector> &directions)
{
    std::vector<Triangle> faces;
    for (int f : residual)
	faces.push_back(mesh.faces[f]);
    ON_Brep rest;
    brep_anchor_result paired;
    const auto knots = opt.keep_knots ? brep_anchor_knots::keep : brep_anchor_knots::adaptive;
    if (!brep_fit_anchored(rest,mesh.points,faces,limit,opt.crease,tol,paired,true,knots,true,directions))
	return false;
    b.Append(rest);
    auto &ids = report.vertex_source;
    ids.insert(ids.end(),paired.vertex_source.begin(),paired.vertex_source.end());
    if (ids.size() != size_t(b.m_V.Count()))
	return false;
    // Sewing culls vertices but preserves trim indices. Transfer
    // the labels through both uses of each shared vertex.
    Region starts;
    for (int i = 0; i < b.m_T.Count(); ++i) {
	const int vertex = b.m_T[i].m_vi[0];
	if (vertex < 0 || vertex >= b.m_V.Count())
	    return false;
	starts.push_back(ids[vertex]);
    }
    brep_assembly_result result;
    if (!brep_assemble(b,tol,&result) || !result.solid || result.ambiguous_edges ||
	    size_t(b.m_T.Count()) != starts.size())
	return false;
    ids.assign(b.m_V.Count(),-1);
    for (int i = 0; i < b.m_T.Count(); ++i) {
	int &id = ids[b.m_T[i].m_vi[0]];
	if (id >= 0 && id != starts[i])
	    return false;
	id = starts[i];
    }
    if (std::find(ids.begin(),ids.end(),-1) != ids.end())
	return false;
    report.face_sources.insert(report.face_sources.end(),paired.face_sources.begin(),paired.face_sources.end());
    report.lofts += paired.lofts;
    report.loft_cells += paired.loft_cells;
    report.bound = std::max(report.bound,paired.bound);
    return true;
}

// Recover each paired loft's exact triangle footprint. Vertex numbers
// alone do not distinguish two bands incident on the same ring.
static bool
paired_regions(std::vector<Region> &regions, std::vector<bool> &occupied,
	const Topology &top, const brep_anchor_result &paired)
{
    if (paired.lofts > paired.face_sources.size())
	return false;
    regions.resize(paired.lofts);
    for (size_t i = 0; i < paired.lofts; ++i) {
	for (const auto &t : paired.face_sources[i]) {
	    const auto edge = top.left.find({t[0],t[1]});
	    if (edge == top.left.end())
		return false;
	    const int f = edge->second;
	    const auto &tri = top.mesh.faces[f];
	    if (occupied[f] || std::find(tri.begin(),tri.end(),t[2]) == tri.end())
		return false;
	    occupied[f] = true;
	    regions[i].push_back(f);
	}
    }
    return true;
}

bool
bot_fit_sections(ON_Brep &b, brep_anchor_result &report, bot_section_nets &nets,
	const bot_shell &mesh, const bot_skeleton &graph, const bot_fit_options &opt, double limit, double tol,
	bot_mixed_sections *mixed)
{
    if (!(limit > tol) || !(opt.crease > 0))
	return false;
    Topology top(mesh,opt.crease);
    if (top.left.size() != 3*mesh.faces.size())
	return false;
    const bool retry = mixed && !mixed->isolated.empty();
    std::vector<Region> groups;
    if (retry)
	groups.push_back(mixed->isolated);
    else {
	groups = top.split();
	section_cuts(groups,top,graph);
    }
    Trial fit{top,limit-tol,{b,tol,{},{}},mesh.points,{},twice_area(mesh),0,0,0,{}};
    std::vector<bool> used(mesh.faces.size());
    std::vector<bool> occupied(mesh.faces.size());
    std::vector<Region> rings;
    if (mixed && !retry && !paired_regions(rings,occupied,top,mixed->paired))
	return false;
    auto append = [&](Section &band, const Region &group) {
	report.loft_cells += size_t(band.surface->SpanCount(0))*band.surface->SpanCount(1);
	if (!fit.out.section(band,mesh.points))
	    return false;
	auto &source = report.face_sources.emplace_back();
	for (int f : group) {
	    source.push_back(mesh.faces[f]);
	    used[f] = true;
	}
	nets.push_back(std::move(band.nets));
	report.bound = std::max(report.bound,band.bound);
	++report.lofts;
	return true;
    };
    constexpr size_t min_annulus = 6; // Two triangular rims.
    for (auto &group : groups) {
	if (group.size() < min_annulus)
	    continue;
	if (mixed && !retry) {
	    group.erase(std::remove_if(group.begin(),group.end(),[&](int f) { return occupied[f]; }),group.end());
	    trim_section_ends(group,top);
	}
	if (group.size() < min_annulus || std::any_of(group.begin(),group.end(),[&](int f) { return used[f]; }))
	    continue;
	Section band;
	if (band.fit(top,group,limit,tol,!opt.keep_knots) && !append(band,group))
	    return false;
    }
    // A paired band can end solely because sampling changes. Try
    // crossing that transition without shrinking the band or taking
    // any triangle already claimed by another loft.
    double best = 0;
    for (const auto &ring : rings) {
	Section band;
	Region grown;
	if (!band.extend(top,ring,occupied,used,grown,limit,tol,!opt.keep_knots))
	    continue;
	const double gain = band.extension_gain(top,grown,occupied,tol);
	if (gain > best+tol) {
	    mixed->isolated = grown;
	    best = gain;
	}
	if (!append(band,grown))
	    return false;
    }
    if (mixed && report.lofts <= 1)
	mixed->isolated.clear();
    if (!report.lofts)
	return false;
    for (size_t i = 0; i < mesh.faces.size(); ++i) {
	if (used[i])
	    continue;
	fit.residual.push_back(int(i));
	if (!mixed)
	    report.face_sources.push_back({mesh.faces[i]});
    }
    if ((!mixed && !fit.finish()) || !finish_brep(b,tol))
	return false;
    report.vertex_source.resize(b.m_V.Count());
    for (const auto &v : fit.out.vertices)
	report.vertex_source[v.second] = v.first;
    return !mixed || pair_remainder(b,report,mesh,fit.residual,opt,limit,tol,mixed->directions);
}

bool
bot_fit_tube(ON_Brep &out, const bot_shell &mesh, const std::vector<ON_3dVector> &axes,
	const bot_fit_options &opt, double limit, double tol, bot_loft_result &result)
{
    if (axes.size() != mesh.points.size())
	return false;
    Topology top(mesh,opt.crease);
    const bool reduce = !opt.keep_knots && (opt.smooth || opt.layout == bot_layout::loft);
    Tube tube(top,axes,reduce,tol,opt.control_growth);
    if (top.left.size() != 3*mesh.faces.size() || !tube.stations() || !tube.plan(limit,opt.tube_radius))
	return false;
    if (std::none_of(tube.bands.begin(),tube.bands.end(),[](const Tube::Band &b) { return !b.steps; })) {
	ON_NurbsSurface s;
	if (!tube.surface(s,0,tube.bands.size(),result) || !out.NewFace(s))
	    return false;
	out.SetTolerancesBoxesAndFlags();
	return brep_set_edge_endpoint_tolerances(out,tol);
    }

    // The band on each side of a fold retains the original polygon.
    // Give its individual segments and the residual triangles the
    // same indexed edges, including the closing sector of the seam.
    Trial fit{top,limit-tol,{out,tol,{},{}},mesh.points,{},twice_area(mesh),0,0,0,{}};
    for (size_t j = 0; j < tube.bands.size();) {
	if (!tube.bands[j].steps) {
	    const auto &a = tube.rings[j], &b = tube.rings[j+1];
	    for (int i = 0; i < tube.sectors; ++i) {
		const int k = (i+1)%tube.sectors;
		fit.residual.push_back(top.left.at({a[i],a[k]}));
		fit.residual.push_back(top.left.at({b[k],b[i]}));
	    }
	    ++j;
	    continue;
	}
	const size_t first = j;
	while (j < tube.bands.size() && tube.bands[j].steps)
	    ++j;
	Section band;
	band.surface = std::make_unique<ON_NurbsSurface>();
	auto &s = *band.surface;
	if (!tube.surface(s,first,j,result) || !s.SetDomain(0,0,1) || !s.SetDomain(1,0,1))
	    return false;
	for (int d : {0,1}) {
	    const auto &ring = tube.rings[d ? j : first];
	    const int count = ring[0] == ring[1] ? 1 : tube.sectors;
	    for (int i = 0; i < count; ++i)
		band.rim[d].emplace_back(ring[i],double(i)/count);
	}
	if (!fit.out.section(band,mesh.points))
	    return false;
    }
    return out.m_F.Count() && fit.finish() && finish_brep(out,tol);
}

bool
bot_fit_loft(ON_Brep &b, const bot_shell &mesh, const bot_fit_options &opt, double limit,
	double tol, bot_loft_result &result)
{
    const bool automatic_angle = !opt.explicit_angle;
    Topology top(mesh,opt.crease);
    if (top.left.size() != 3*mesh.faces.size())
	return false;
    bool open = false;
    for (auto e : top.left)
	if (!top.left.count({e.first.second,e.first.first})) {
	    open = true;
	    break;
	}
    if (!open || !(limit > tol) || !(opt.crease > 0))
	return false;
    if (automatic_angle) {
	Assembly out{b,tol,{},{}};
	if (polygon(out,top,limit-tol,result.bound)) {
	    result.polygon = true;
	    return finish_brep(b,tol);
	}
    }
    if (automatic_angle && !top.sharp.empty()) {
	// Reserve most of the budget for the actual surface fit.
	constexpr double needle_fraction = 0.125;
	const double allowance = (limit-tol)*needle_fraction;
	bot_shell core;
	double cost = 0;
	if (peel(core,top,cost,allowance)) {
	    ON_Brep piece;
	    bot_loft_result info;
	    auto strict = opt;
	    strict.explicit_angle = true;
	    if (bot_fit_loft(piece,core,strict,limit-cost,tol,info) && piece.m_F.Count() == 1) {
		b = piece;
		result = info;
		result.bound += cost;
		result.coverage *= twice_area(core)/twice_area(mesh);
		result.qualifying = result.coverage >= bot_loft_result::minimum_panel ? result.coverage : 0;
		return true;
	    }
	}
	top.filter_needles(allowance);
    }

    ON_Brep wrapped;
    if (bot_fit_periodic(wrapped,top,limit,tol,automatic_angle,result.bound)) {
	result.periodic = true;
	b = wrapped;
	return true;
    }
    if (partial(b,top,opt,limit,tol,result))
	return true;
    auto groups = top.split();
    if (groups.size() == mesh.faces.size())
	return false;
    if (groups.size() >= 2 && groups[1].size() > 1 && top.sharp.size() >= 2) {
	// If a higher-order update invalidates separation or the
	// finished assembly, retain the independently certified pair.
	auto mode = !opt.smooth ? PanelFit::paired : opt.keep_knots ? PanelFit::smooth :
	    opt.no_degree_reduction ? PanelFit::knots : PanelFit::reduce;
	for (;;) {
	    ON_Brep candidate;
	    bot_loft_result info;
	    if (panels(candidate,top,groups,limit,tol,info,mode) && candidate.IsValid()) {
		b = candidate;
		result = info;
		return true;
	    }
	    if (!info.smoothed)
		break;
	    mode = info.controls_saved ? PanelFit::smooth : PanelFit::paired;
	}
    }
    return panels(b,top,groups,limit,tol,result,PanelFit::independent);
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
