/*              D E V E L O P A B L E . C P P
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
#include <utility>
#include <vector>

#include "brep.h"


namespace {

/* Use a dual basis for the inverse of the affine cap map. An
 * oblique cut may have skewed, unequally scaled UV axes. */
struct cap_frame {
    ON_Plane plane;
    ON_2dPoint origin;
    ON_3dVector udir, vdir, dual_u, dual_v;

    bool init(const ON_NurbsSurface &s, double tol) {
	if (s.IsRational() || s.CVCount(0) != 2 || s.CVCount(1) != 2)
	    return false;
	origin = ON_2dPoint(s.Domain(0).Min(), s.Domain(1).Min());
	ON_3dPoint p, q, r, t;
	if (!s.GetCV(0, 0, p) || !s.GetCV(1, 0, q) ||
		!s.GetCV(0, 1, r) || !s.GetCV(1, 1, t) ||
		!plane.CreateFromFrame(p, q-p, r-p))
	    return false;
	udir = (q-p)/s.Domain(0).Length();
	vdir = (r-p)/s.Domain(1).Length();
	const double area = ON_CrossProduct(udir, vdir)*plane.zaxis;
	if (!(area > ON_SQRT_EPSILON*udir.Length()*vdir.Length()))
	    return false;
	dual_u = ON_CrossProduct(vdir, plane.zaxis)/area;
	dual_v = ON_CrossProduct(plane.zaxis, udir)/area;
	return point(s.Domain(0).Max(), s.Domain(1).Max()).DistanceTo(t) <= tol &&
	    point(origin.x, s.Domain(1).Max()).DistanceTo(r) <= tol;
    }

    ON_3dPoint point(double u, double v) const {
	return plane.origin+(u-origin.x)*udir+(v-origin.y)*vdir;
    }

    /* Topological validity alone does not guarantee that a cap's
     * UV polygon follows the 3D vertices used for clearance. */
    bool linear_trace(const ON_Brep &b, const ON_BrepTrim &t, double tol) const {
	if (!ON_LineCurve::Cast(t.TrimCurveOf()))
	    return false;
	for (int end = 0; end < 2; ++end) {
	    const auto q = t.PointAt(t.Domain()[end]);
	    if (!(point(q.x, q.y).DistanceTo(b.m_V[t.m_vi[end]].Point()) <= tol))
		return false;
	}
	return true;
    }

    ON_2dPoint uv(const ON_3dPoint &p) const {
	const auto v = p-plane.origin;
	return ON_2dPoint(origin.x+v*dual_u, origin.y+v*dual_v);
    }
};


struct rim {
    cap_frame frame;
    ON_3dPoint center;
    std::vector<ON_3dPoint> points;
    double low = 0.0;
    double high = 0.0;

    /* The closest point can be inside a chord.  Testing only the
     * vertices would accept an arbitrarily coarse inscribed polygon. */
    bool measure(double tol) {
	low = ON_DBL_MAX;
	high = 0.0;
	double turn = 0.0;
	auto p = points.back();
	for (const auto &q : points) {
	    const auto a = p-center;
	    const auto c = q-center;
	    const double sine = ON_CrossProduct(a, c)*frame.plane.zaxis;
	    if (!(a*c > 0.0) || !(std::fabs(sine) > tol*(q-p).Length()) || sine*turn < 0.0)
		return false;
	    turn += std::atan2(sine, a*c);
	    low = std::min(low, ON_Line(p, q).MinimumDistanceTo(center));
	    high = std::max(high, c.Length());
	    p = q;
	}
	return low > tol && std::fabs(std::fabs(turn)-ON_2PI) < ON_SQRT_EPSILON;
    }

    bool fit(const ON_Brep &b, int li, double limit, double tol) {
	const auto &loop = b.m_L[li];
	/* Require more than a minimal three-point interpolation. */
	constexpr int MIN_RIM_SEGMENTS = 8;
	if (loop.m_ti.Count() < MIN_RIM_SEGMENTS)
	    return false;
	const auto *s = ON_NurbsSurface::Cast(b.m_F[loop.m_fi].SurfaceOf());
	if (!s || !frame.init(*s, tol))
	    return false;

	ON_3dVector mean = ON_3dVector::ZeroVector;
	for (int j = 0; j < loop.m_ti.Count(); ++j) {
	    const auto &t = b.m_T[loop.m_ti[j]];
	    if (t.m_ei < 0 || !frame.linear_trace(b, t, tol))
		return false;
	    const auto p = b.m_V[t.m_vi[0]].Point();
	    ON_LineCurve chord(p, b.m_V[t.m_vi[1]].Point());
	    if (std::fabs(frame.plane.DistanceTo(p)) > tol ||
		    !brep_curves_coincident(chord, b.m_E[t.m_ei], tol))
		return false;
	    mean += p-frame.plane.origin;
	    points.push_back(p);
	}
	mean /= double(points.size());

	/* Centering eliminates the constant from the algebraic circle
	 * fit.  This is only a proposal; certify the entire band below. */
	double xx = 0, xy = 0, yy = 0, xr = 0, yr = 0;
	for (const auto &p : points) {
	    const auto delta = (p-frame.plane.origin)-mean;
	    const double x = delta*frame.plane.xaxis;
	    const double y = delta*frame.plane.yaxis;
	    xx += x*x;
	    xy += x*y;
	    yy += y*y;
	    xr += x*(x*x+y*y);
	    yr += y*(x*x+y*y);
	}
	const double det = xx*yy - xy*xy;
	if (!(det > ON_SQRT_EPSILON*xx*yy))
	    return false;
	center = frame.plane.PointAt(mean*frame.plane.xaxis + (yy*xr-xy*yr)/(2*det),
		mean*frame.plane.yaxis + (xx*yr-xy*xr)/(2*det));
	return measure(tol) && high-low <= 2*limit;
    }
};


/* Other loops must miss the entire swept annulus, including the
 * possible motion of a second rim on the same support. */
bool
clear_rim(const ON_Brep &b, int li, const rim &r, double radius, double margin, double tol)
{
    const auto &f = b.m_F[b.m_L[li].m_fi];
    for (int j = 0; j < f.m_li.Count(); ++j) {
	if (f.m_li[j] == li)
	    continue;
	const auto &other = b.m_L[f.m_li[j]];
	for (int k = 0; k < other.m_ti.Count(); ++k) {
	    const auto &t = b.m_T[other.m_ti[k]];
	    if (!r.frame.linear_trace(b, t, tol))
		return false;
	    const ON_Line line(b.m_V[t.m_vi[0]].Point(), b.m_V[t.m_vi[1]].Point());
	    if (line.MinimumDistanceTo(r.center) <= std::max(radius, r.high)+margin &&
		    line.MaximumDistanceTo(r.center) >= std::min(radius, r.low)-margin)
		return false;
	}
    }
    return true;
}


struct profile {
    ON_3dPoint base;
    ON_3dVector axis;
    double height, lower, upper;
    bool inward;
    ON_3dVector start = ON_3dVector::ZeroVector;
    double sweep = ON_2PI;

    bool fit(const ON_Brep &b, int first, int last, rim a, rim c, double limit, double tol) {
	axis = a.frame.plane.zaxis;
	const auto delta = c.center-a.center;
	if (axis*delta < 0.0)
	    axis = -axis;
	height = axis*delta;
	if (!(height > tol) || ON_CrossProduct(axis, c.frame.plane.zaxis).Length()*
		std::max(a.high, c.high) > tol)
	    return false;
	base = a.center + 0.5*(delta-height*axis);
	a.center = base;
	c.center = base + height*axis;
	if (!a.measure(tol) || !c.measure(tol))
	    return false;
	/* Prefer a constant radius when the two radial ranges overlap.
	 * Distinguish taper from the sagitta of a polygonal section. */
	const double low = std::min(a.low, c.low);
	const double high = std::max(a.high, c.high);
	if (std::max(a.low, c.low) <= std::min(a.high, c.high) && high-low <= 2*limit) {
	    lower = upper = (low+high)/2;
	} else {
	    lower = (a.low+a.high)/2;
	    upper = (c.low+c.high)/2;
	}
	if (std::min(lower, upper) <= tol ||
		std::max({lower-a.low, a.high-lower, upper-c.low, c.high-upper}) > limit)
	    return false;
	auto positive = [&](int li, const rim &r) {
	    const auto &loop = b.m_L[li];
	    const bool aligned = (axis*r.frame.plane.zaxis > 0) != b.m_F[loop.m_fi].m_bRev;
	    return aligned == (loop.m_type == ON_BrepLoop::outer);
	};
	inward = positive(first, a);
	return inward != positive(last, c) && clear_rim(b, first, a, lower, limit, tol) &&
	    clear_rim(b, last, c, upper, limit, tol);
    }
};

/* For any convex combination of controls, radial distance is at
 * most the combination of their radii and at least the projection
 * onto a common radial direction.  Target radius varies linearly
 * with height, so both inequalities extend across the whole span. */
bool
within_band(const ON_BezierSurface &span, const profile &p, bool reverse,
	double limit, double tol, int depth = 0)
{
    const auto middle = span.PointAt(0.5, 0.5)-p.base;
    auto direction = middle - (middle*p.axis)*p.axis;
    if (!direction.Unitize())
	return false;

    /* Bounding the distance to the finite wall also requires bounding
     * the change of radius beyond either end of a steep cone. */
    const double axial_tol = tol / (1.0 + std::fabs(p.upper-p.lower)/p.height);
    std::vector<ON_3dVector> du, dv;
    double cosine = 1.0;
    bool in_sector = true;
    const auto tangent = ON_CrossProduct(p.axis, p.start);
    const double mid_angle = p.sweep < ON_2PI ?
	std::remainder(std::atan2(tangent*direction, p.start*direction)-p.sweep/2, ON_2PI) : 0.0;
    double zmin = ON_DBL_MAX, zmax = -ON_DBL_MAX;
    double low = ON_DBL_MAX, high = -ON_DBL_MAX;
    for (int i = 0; i < span.Order(0); ++i) {
	for (int j = 0; j < span.Order(1); ++j) {
	    ON_3dPoint x;
	    if (!span.GetCV(i, j, x))
		return false;
	    ON_3dPoint q;
	    if (i > 0) {
		if (!span.GetCV(i-1, j, q))
		    return false;
		du.push_back(x-q);
	    }
	    if (j > 0) {
		if (!span.GetCV(i, j-1, q))
		    return false;
		dv.push_back(x-q);
	    }
	    const auto v = x-p.base;
	    const double z = v*p.axis;
	    const auto radial = v-z*p.axis;
	    const double length = radial.Length();
	    cosine = length > 0 ? std::min(cosine, direction*radial/length) : 0.0;
	    if (p.sweep < ON_2PI) {
		/* With positive cosine, the entire projected hull is
		 * in one angular chart about the span midpoint. */
		const double offset = std::atan2(ON_CrossProduct(direction, radial)*p.axis, direction*radial);
		if (std::fabs(mid_angle+offset) > p.sweep/2 + tol/std::max(length, tol))
		    in_sector = false;
	    }
	    const double radius = p.lower + (p.upper-p.lower)*(z/p.height);
	    zmin = std::min(zmin, z);
	    zmax = std::max(zmax, z);
	    low = std::min(low, direction*radial-radius);
	    high = std::max(high, length-radius);
	    if ((i == 0 || i+1 == span.Order(0)) && (j == 0 || j+1 == span.Order(1)) &&
		    (z < -axial_tol || z > p.height+axial_tol || std::fabs(length-radius) > limit))
		return false;
	}
    }
    if (in_sector && zmin >= -axial_tol && zmax <= p.height+axial_tol && low >= -limit && high <= limit && cosine > 0) {
	/* A radial distance bound alone permits a folded chart.
	 * The radial vectors lie in a convex cone around direction.
	 * Keep every derivative cross product in its positive dual. */
	const double sine = std::sqrt(std::max(0.0, 1.0-cosine*cosine));
	const auto outward = reverse ? -direction : direction;
	bool positive = true;
	for (const auto &u : du) {
	    for (const auto &v : dv) {
		const auto n = ON_CrossProduct(u, v);
		if (!(n*outward > sine*n.Length() + ON_SQRT_EPSILON*u.Length()*v.Length())) {
		    positive = false;
		    break;
		}
	    }
	    if (!positive)
		break;
	}
	if (positive)
	    return true;
    }

    constexpr int MAX_DEPTH = 12; /* six bisections per axis */
    if (depth >= MAX_DEPTH)
	return false;
    ON_BezierSurface a, c;
    return span.Split(depth%2, 0.5, a, c) &&
	within_band(a, p, reverse, limit, tol, depth+1) && within_band(c, p, reverse, limit, tol, depth+1);
}


bool
wall_fits(const ON_BrepFace &face, const profile &p, double limit, double tol,
	const ON_NurbsSurface *interior = nullptr)
{
    const auto *s = interior ? interior : ON_NurbsSurface::Cast(face.SurfaceOf());
    if (!s || s->IsRational() || face.m_li.Count() != 1)
	return false;
    for (int i = 0; i <= s->CVCount(0)-s->Order(0); ++i) {
	const int u = i+s->Degree(0);
	if (!(s->Knot(0, u) > s->Knot(0, u-1)))
	    continue;
	for (int j = 0; j <= s->CVCount(1)-s->Order(1); ++j) {
	    const int v = j+s->Degree(1);
	    if (!(s->Knot(1, v) > s->Knot(1, v-1)))
		continue;
	    ON_BezierSurface span;
	    if (!s->ConvertSpanToBezier(i, j, span) ||
		    !within_band(span, p, face.m_bRev != p.inward, limit, tol))
		return false;
	}
    }
    return true;
}


bool
section_arc(ON_Arc &arc, const profile &p)
{
    ON_Plane frame(p.base, p.axis);
    if (!p.start.IsZero() && !frame.CreateFromFrame(p.base, p.start, ON_CrossProduct(p.axis, p.start)))
	return false;
    arc = ON_Arc(frame, p.lower, p.sweep);
    return arc.IsValid();
}


/* Use the same rational quadratic basis at both ends.  The linear
 * axial blend then traces straight generators even for a taper. */
bool
make_wall(ON_NurbsSurface &wall, const profile &p)
{
    ON_Arc arc;
    ON_NurbsCurve circle;
    constexpr int LINEAR_ORDER = 2;
    if (!section_arc(arc, p) || !arc.GetNurbForm(circle) ||
	    !wall.Create(3, true, circle.Order(), LINEAR_ORDER, circle.CVCount(), LINEAR_ORDER))
	return false;
    for (int i = 0; i < circle.KnotCount(); ++i)
	if (!wall.SetKnot(0, i, circle.Knot(i)))
	    return false;
    if (!wall.SetKnot(1, 0, 0.0) || !wall.SetKnot(1, 1, p.height))
	return false;
    for (int i = 0; i < circle.CVCount(); ++i) {
	ON_3dPoint a;
	if (!circle.GetCV(i, a))
	    return false;
	const auto c = p.base + p.height*p.axis + (p.upper/p.lower)*(a-p.base);
	const double w = circle.Weight(i);
	if (!wall.SetCV(i, 0, ON_4dPoint(w*a.x, w*a.y, w*a.z, w)) ||
		!wall.SetCV(i, 1, ON_4dPoint(w*c.x, w*c.y, w*c.z, w)))
	    return false;
    }
    return wall.IsValid() && wall.IsClosed(0) == (p.sweep >= ON_2PI);
}


/* Pull the actual shared edge back through the affine cap map.  The
 * weights and knot vector are unchanged; no polyline approximation. */
bool
install_rim(ON_Brep &b, int li, const cap_frame &frame, int wall_trim,
	double tol, const std::vector<int> &removed = {})
{
    const int fi = b.m_L[li].m_fi;
    auto &face = b.m_F[fi];
    auto *s = ON_NurbsSurface::Cast(b.m_S[face.m_si]);
    const auto &t = b.m_T[wall_trim];
    const int ei = t.m_ei;
    const bool reverse = (t.m_bRev3d == b.m_F[t.FaceIndexOf()].m_bRev) != face.m_bRev;
    ON_NurbsCurve edge;
    if (b.m_E[ei].GetNurbForm(edge) != 1 || (reverse && !edge.Reverse()))
	return false;
    std::unique_ptr<ON_NurbsCurve> trace(new ON_NurbsCurve(2, true, edge.Order(), edge.CVCount()));
    for (int i = 0; i < edge.KnotCount(); ++i)
	if (!trace->SetKnot(i, edge.Knot(i)))
	    return false;
    for (int i = 0; i < edge.CVCount(); ++i) {
	ON_3dPoint x;
	if (!edge.GetCV(i, x))
	    return false;
	const auto q = frame.uv(x);
	const double w = edge.Weight(i);
	if (x.DistanceTo(frame.point(q.x, q.y)) > tol ||
		!trace->SetCV(i, ON_4dPoint(w*q.x, w*q.y, 0.0, w)))
	    return false;
    }
    /* Extend to the UV arc itself. A shallow sector can have a
     * supporting circle much larger than the entire part. */
    ON_BoundingBox box;
    if (!trace->IsValid() || !trace->GetTightBoundingBox(box))
	return false;
    for (int d = 0; d < 2; ++d) {
	const auto domain = s->Domain(d);
	const ON_Interval extended(std::min(domain.Min(), box.m_min[d]),
		std::max(domain.Max(), box.m_max[d]));
	if (extended.Length() > domain.Length() && !s->Extend(d, extended))
	    return false;
    }
    const int ci = b.AddTrimCurve(trace.release());
    if (ci < 0)
	return false;
    /* Keep the existing loop index and outer/inner classification. */
    auto &loop = b.m_L[li];
    if (removed.empty() || removed.size() == size_t(loop.m_ti.Count())) {
	for (int i = loop.m_ti.Count()-1; i >= 0; --i)
	    b.DeleteTrim(b.m_T[loop.m_ti[i]], true);
    } else {
	for (int ti : removed)
	    b.DeleteTrim(b.m_T[ti], true);
	/* Rotate the surviving chain so appending closes the loop,
	 * including when the removed run straddled index zero. */
	int i = 0;
	while (i < loop.m_ti.Count() && b.m_T[loop.m_ti[i]].m_vi[0] != b.m_E[ei].m_vi[reverse ? 0 : 1])
	    ++i;
	if (i == loop.m_ti.Count())
	    return false;
	std::rotate(loop.m_ti.Array(), loop.m_ti.Array()+i, loop.m_ti.Array()+loop.m_ti.Count());
    }
    auto &trim = b.NewTrim(b.m_E[ei], reverse, loop, ci);
    trim.m_tolerance[0] = frame.dual_u.Length()*tol;
    trim.m_tolerance[1] = frame.dual_v.Length()*tol;
    return true;
}


bool
replace_wall(ON_Brep &b, const std::vector<int> &faces, const profile &p,
	int first, int last, const std::map<int, rim> &rims, double tol)
{
    ON_NurbsSurface wall;
    if (!make_wall(wall, p))
	return false;
    auto *f = b.NewFace(wall);
    if (!f)
	return false;
    f->m_bRev = p.inward;
    const auto *loop = f->OuterLoop();
    if (!loop || loop->m_ti.Count() != 4)
	return false;
    const int south = loop->m_ti[0], north = loop->m_ti[2];
    if (!install_rim(b, first, rims.at(first).frame, south, tol) ||
	    !install_rim(b, last, rims.at(last).frame, north, tol))
	return false;
    for (int fi : faces)
	b.DeleteFace(b.m_F[fi], true);
    return true;
}


/* Each strip is oriented as the original face boundary after applying
 * m_bRev.  Both rims run left to right and both generators bottom to
 * top, independent of the two cap parametrizations. */
struct chain {
    std::vector<int> vertices;
    std::vector<int> trims;

    void reverse() {
	std::reverse(vertices.begin(), vertices.end());
	std::reverse(trims.begin(), trims.end());
    }

    void append(const chain &other) {
	vertices.insert(vertices.end(), other.vertices.begin()+1, other.vertices.end());
	trims.insert(trims.end(), other.trims.begin(), other.trims.end());
    }
};


struct strip {
    chain bottom, right, top, left;
    std::vector<int> faces;
    /* In a closed row the side chains become the same seam.
     * Retain a second generator for determining the axis. */
    int reference_bottom = -1;
    int reference_top = -1;

    bool closed() const { return reference_bottom >= 0; }
};


using cap_map = std::map<int, cap_frame>;


/* Cut the cyclic boundary into four nonempty runs.  Store the cap
 * uses of the rim edges for replacement, and the wall uses of the
 * generator edges for reuse. */
bool
read_strip(const ON_Brep &b, int fi, const std::vector<int> &opposite, int cap,
	const cap_map &planes, strip &s, double tol)
{
    const auto &f = b.m_F[fi];
    const auto &loop = *f.OuterLoop();
    const int n = loop.m_ti.Count();
    auto neighbor = [&](int k) { return b.m_T[opposite[k%n]].FaceIndexOf(); };
    int start = 0;
    while (start < n && !(neighbor(start) == cap && neighbor(start+n-1) != cap))
	++start;
    if (start == n)
	return false;
    auto read = [&](chain &c, int k, bool wall) {
	const int i = k%n;
	const int ti = loop.m_ti[f.m_bRev ? n-1-i : i];
	const auto &t = b.m_T[ti];
	if (c.vertices.empty())
	    c.vertices.push_back(t.m_vi[f.m_bRev ? 1 : 0]);
	c.vertices.push_back(t.m_vi[f.m_bRev ? 0 : 1]);
	c.trims.push_back(wall ? ti : opposite[i]);
    };
    int first = start, last = start+n;
    while (first < last && neighbor(first) == cap)
	read(s.bottom, first++, false);
    if (last-first < 3)
	return false;

    /* Grow a straight generator at either end of the common rim.
     * A generator may have multiple neighboring faces. Everything
     * between the two generators must belong to planar cut faces. */
    auto vertex = [&](int k) {
	const int i = k%n;
	const auto &t = b.m_T[loop.m_ti[f.m_bRev ? n-1-i : i]];
	return b.m_V[t.m_vi[f.m_bRev ? 1 : 0]].Point();
    };
    auto extent = [&](int k, int step) {
	const auto x = vertex(k);
	auto d = vertex(k+step)-x;
	if (!d.Unitize())
	    return k;
	int end = k+step;
	while (end > first && end < last) {
	    const auto v = vertex(end+step)-x;
	    if (ON_CrossProduct(d, v).Length() > tol || v*d <= (vertex(end)-x)*d)
		break;
	    end += step;
	}
	return end;
    };
    const int right = extent(first, 1), left = extent(last, -1);
    if (right <= first || left >= last || right >= left)
	return false;
    for (int i = first; i < right; ++i)
	read(s.right, i, true);
    for (int i = right; i < left; ++i) {
	if (neighbor(i) == cap || !planes.count(neighbor(i)))
	    return false;
	read(s.top, i, false);
    }
    for (int i = left; i < last; ++i)
	read(s.left, i, true);
    s.top.reverse();
    s.left.reverse();
    s.faces.push_back(fi);
    return true;
}


using strip_groups = std::map<int, std::vector<strip>>;

strip_groups
collect_strips(const ON_Brep &b, const cap_map &planes, const std::set<int> &keep, double tol)
{
    strip_groups groups;
    for (int fi = 0; fi < b.m_F.Count(); ++fi) {
	const auto &f = b.m_F[fi];
	const auto *surface = ON_NurbsSurface::Cast(f.SurfaceOf());
	if (!surface || surface->IsRational() || f.m_li.Count() != 1 || !f.OuterLoop())
	    continue;
	const auto &loop = *f.OuterLoop();
	std::vector<int> opposite;
	std::set<int> adjacent;
	for (int i = 0; i < loop.m_ti.Count(); ++i) {
	    const int ti = loop.m_ti[i];
	    const int ei = b.m_T[ti].m_ei;
	    if (ei < 0 || keep.count(ei) || b.m_E[ei].m_ti.Count() != 2)
		break;
	    const auto &pair = b.m_E[ei].m_ti;
	    opposite.push_back(pair[pair[0] == ti ? 1 : 0]);
	    const int neighbor = b.m_T[opposite.back()].FaceIndexOf();
	    if (planes.count(neighbor))
		adjacent.insert(neighbor);
	}
	if (opposite.size() != size_t(loop.m_ti.Count()))
	    continue;
	if (f.m_bRev)
	    std::reverse(opposite.begin(), opposite.end());
	for (int cap : adjacent) {
	    strip s;
	    if (read_strip(b, fi, opposite, cap, planes, s, tol))
		groups[cap].push_back(std::move(s));
	}
    }
    return groups;
}


/* Join across a complete common generator only. A turn of at least a
 * right angle terminates a run (for example, a sector's radial ends).
 * A cycle needs one seam and a second axis reference. */
std::vector<strip>
join_strips(const ON_Brep &b, const std::vector<strip> &pieces)
{
    std::map<int, size_t> starts;
    for (size_t i = 0; i < pieces.size(); ++i)
	starts.emplace(b.m_T[pieces[i].left.trims.front()].m_ei, i);
    auto continues = [&](const chain &a, const chain &c) {
	const auto p = b.m_V[a.vertices.back()].Point();
	return (p-b.m_V[a.vertices[a.vertices.size()-2]].Point()) *
	    (b.m_V[c.vertices[1]].Point()-p) > 0.0;
    };
    std::vector<size_t> next(pieces.size(), pieces.size());
    std::vector<bool> incoming(pieces.size(), false);
    for (size_t i = 0; i < pieces.size(); ++i) {
	const auto &a = pieces[i];
	auto it = starts.find(b.m_T[a.right.trims.front()].m_ei);
	if (it == starts.end())
	    continue;
	const auto &c = pieces[it->second];
	if (a.right.vertices != c.left.vertices || !continues(a.bottom, c.bottom) || !continues(a.top, c.top))
	    continue;
	bool shared = true;
	for (size_t j = 0; j < a.right.trims.size(); ++j)
	    if (b.m_T[a.right.trims[j]].m_ei != b.m_T[c.left.trims[j]].m_ei)
		shared = false;
	if (shared) {
	    next[i] = it->second;
	    incoming[it->second] = true;
	}
    }
    std::vector<strip> rows;
    std::vector<size_t> fallback;
    std::vector<bool> visited(pieces.size(), false);
    auto follow = [&](size_t i, bool closed) {
	strip s = pieces[i];
	if (closed) {
	    s.reference_bottom = s.right.vertices.front();
	    s.reference_top = s.right.vertices.back();
	}
	visited[i] = true;
	if (!closed && next[i] < pieces.size())
	    fallback.push_back(i);
	for (size_t j = next[i]; j < pieces.size() && !visited[j]; j = next[j]) {
	    visited[j] = true;
	    const auto &c = pieces[j];
	    if (!closed)
		fallback.push_back(j);
	    s.faces.push_back(c.faces.front());
	    s.bottom.append(c.bottom);
	    s.top.append(c.top);
	    s.right = c.right;
	}
	rows.push_back(std::move(s));
    };
    for (size_t i = 0; i < pieces.size(); ++i)
	if (!incoming[i])
	    follow(i, false);
    for (size_t i = 0; i < pieces.size(); ++i)
	if (!visited[i])
	    follow(i, true);
    /* Give maximal runs priority. A change of curvature can make
     * a joint fit fail even when a member is a good sector. */
    for (size_t i : fallback)
	rows.push_back(pieces[i]);
    return rows;
}


/* At a fixed azimuth both a cylinder and a cone have the form
 * base + radius*q + z*(axis + slope*q).  The side lines determine
 * either a common direction or a common apex.  In the latter case
 * their unit directions and those of the rim samples lie on a small
 * circle of the unit sphere, whose plane normal is the cone axis. */
bool
sector_profile(const ON_Brep &b, const strip &s, profile &p, double tol)
{
    const auto x = b.m_V[s.bottom.vertices.front()].Point();
    const auto y = b.m_V[s.closed() ? s.reference_bottom : s.bottom.vertices.back()].Point();
    auto a = b.m_V[s.top.vertices.front()].Point()-x;
    auto c = b.m_V[s.closed() ? s.reference_top : s.top.vertices.back()].Point()-y;
    if (!a.Unitize() || !c.Unitize() || a*c <= 0.0)
	return false;
    const auto normal = ON_CrossProduct(a, c);
    const auto chord = y-x;
    double slope = 0.0;
    if (normal.Length() <= ON_SQRT_EPSILON) {
	p.axis = a;
	const auto mid = x + 0.5*chord;
	const auto across = chord-(chord*a)*a;
	auto perpendicular = ON_CrossProduct(a, across);
	if (!perpendicular.Unitize() || across.Length() <= tol)
	    return false;
	double sum = 0.0, weight = 0.0;
	for (const auto *rim_chain : {&s.bottom, &s.top}) {
	    for (int vi : rim_chain->vertices) {
		const auto delta = b.m_V[vi].Point()-mid;
		const auto q = delta - (delta*a)*a;
		const double d = q*perpendicular;
		sum += d*(q*q - across*across/4);
		weight += d*d;
	    }
	}
	if (!(weight > tol*tol))
	    return false;
	p.base = mid + (sum/(2*weight))*perpendicular;
	p.lower = x.DistanceTo(p.base+((x-p.base)*a)*a);
    } else {
	const auto apex = x + (ON_CrossProduct(chord, c)*normal/(normal*normal))*a;
	if (ON_CrossProduct(y-apex, c).Length() > tol)
	    return false;
	/* Solve the two-dimensional constrained plane fit in the
	 * bisector frame.  The normal must be orthogonal to c-a. */
	auto bisector = a+c;
	auto transverse = normal;
	if (!bisector.Unitize() || !transverse.Unitize())
	    return false;
	double sum = 0.0, weight = 0.0;
	for (const auto *rim_chain : {&s.bottom, &s.top}) {
	    for (int vi : rim_chain->vertices) {
		auto v = b.m_V[vi].Point()-apex;
		if ((x-apex)*a < 0.0)
		    v = -v;
		if (!v.Unitize())
		    return false;
		const double u = (v-a)*transverse;
		sum += u*((v-a)*bisector);
		weight += u*u;
	    }
	}
	if (!(weight > ON_EPSILON))
	    return false;
	p.axis = bisector-(sum/weight)*transverse;
	if (!p.axis.Unitize() || !(a*p.axis > ON_SQRT_EPSILON))
	    return false;
	const double z = (x-apex)*p.axis;
	if (std::fabs(z) <= tol)
	    return false;
	p.base = apex+z*p.axis;
	p.lower = x.DistanceTo(p.base);
	slope = p.lower/z;
    }

    double low = ON_DBL_MAX, high = -ON_DBL_MAX;
    for (const auto *rim_chain : {&s.bottom, &s.top}) {
	for (int vi : rim_chain->vertices) {
	    const double z = (b.m_V[vi].Point()-p.base)*p.axis;
	    low = std::min(low, z);
	    high = std::max(high, z);
	}
    }
    p.height = high-low;
    p.base += low*p.axis;
    p.upper = p.lower+slope*high;
    p.lower += slope*low;
    return p.height > tol && std::min(p.lower, p.upper) > tol;
}


ON_3dVector
radial_vector(const profile &p, const ON_3dPoint &x)
{
    const auto delta = x-p.base;
    return delta-(delta*p.axis)*p.axis;
}


double
taper(const profile &p)
{
    return (p.upper-p.lower)/p.height;
}


/* Projection along a ruling onto a transverse plane is projective.
 * In homogeneous coordinates the denominator multiplies the original
 * circular control weight. This also holds for tangent controls off
 * the unit circle. */
bool
project_ruling(const profile &p, const ON_Plane &plane, const ON_3dVector &q,
	ON_3dPoint &point, double &z, double &weight)
{
    const auto origin = p.base+p.lower*q;
    const auto line = p.axis+taper(p)*q;
    const double d = plane.zaxis*line;
    if (d*(plane.zaxis*p.axis) <= 0.0)
	return false;
    z = -plane.DistanceTo(origin)/d;
    point = origin+z*line;
    weight = std::fabs(d);
    return true;
}


using hull = std::vector<ON_3dPoint>;

/* Separate the swept convex hull from each remaining cap trim.
 * An isolated contact at a shared endpoint is intentional. */
bool
separated(const hull &a, const hull &c, const ON_3dVector &normal,
	const ON_3dPoint *shared, double tol)
{
    /* Strict separation is possible iff the nonzero pairwise
     * differences fit inside an open semicircle. Ignore only the
     * expected common endpoint, never two distinct contacts. */
    ON_3dVector x, y;
    double low = 0.0, high = 0.0;
    bool first = true;
    for (const auto &p : a) {
	for (const auto &q : c) {
	    const auto v = q-p;
	    if (v.Length() <= tol) {
		if (!shared || p.DistanceTo(*shared) > tol || q.DistanceTo(*shared) > tol)
		    return false;
		continue;
	    }
	    if (first) {
		x = v;
		y = ON_CrossProduct(normal, x);
		first = false;
	    }
	    const double angle = std::atan2(v*y, v*x);
	    low = std::min(low, angle);
	    high = std::max(high, angle);
	    if (high-low >= ON_PI-ON_SQRT_EPSILON)
		return false;
	}
    }
    return !first;
}


bool
clear_sector(const ON_Brep &b, const cap_frame &frame, const chain &rim_chain,
	const std::vector<hull> &swept, double tol)
{
    const std::set<int> replaced(rim_chain.trims.begin(), rim_chain.trims.end());
    const auto &f = *b.m_T[rim_chain.trims.front()].Face();
    for (int i = 0; i < f.m_li.Count(); ++i) {
	const auto &loop = b.m_L[f.m_li[i]];
	for (int j = 0; j < loop.m_ti.Count(); ++j) {
	    const auto &t = b.m_T[loop.m_ti[j]];
	    if (replaced.count(t.m_trim_index))
		continue;
	    const ON_3dPoint *shared = nullptr;
	    for (int vi : {rim_chain.vertices.front(), rim_chain.vertices.back()})
		if (t.m_vi[0] == vi || t.m_vi[1] == vi)
		    shared = &b.m_V[vi].point;
	    ON_NurbsCurve curve;
	    if (!t.GetNurbForm(curve))
		return false;
	    for (int k = 0; k <= curve.CVCount()-curve.Order(); ++k) {
		const int knot = k+curve.Degree();
		if (curve.Knot(knot) <= curve.Knot(knot-1))
		    continue;
		ON_BezierCurve span;
		if (!curve.ConvertSpanToBezier(k, span))
		    return false;
		hull points;
		for (int h = 0; h < span.CVCount(); ++h) {
		    ON_3dPoint q;
		    if (!(span.Weight(h) > 0.0) || !span.GetCV(h, q))
			return false;
		    points.push_back(frame.point(q.x, q.y));
		}
		for (const auto &cell : swept)
		    if (!separated(cell, points, frame.plane.zaxis, shared, tol))
			return false;
	    }
	}
    }
    return true;
}


struct cut_run {
    chain boundary;
    int cap;
    double start, end;
    ON_NurbsCurve edge, trace;
};


using cuts = std::vector<cut_run>;


/* The radial error e at fixed z can grow at a tilted trim. The
 * absolute dot product of its unit plane normal with the generator
 * is bounded below by cos(tilt)-|slope|*sin(tilt). Dividing by this
 * lower bound covers both radial and induced axial displacement. */
constexpr size_t MIN_BENDS = 2;

bool
sector_rim(const ON_Brep &b, const chain &c, const cap_map &planes,
	const profile &p, double limit, double tol, cuts &runs)
{
    if (c.trims.size() <= MIN_BENDS)
	return false;
    double angle = 0.0, residual = 0.0;
    size_t bends = 0;
    std::vector<hull> swept;
    for (size_t i = 0; i < c.trims.size(); ++i) {
	const auto &t = b.m_T[c.trims[i]];
	const auto &frame = planes.at(t.FaceIndexOf());
	const auto x = b.m_V[c.vertices[i]].Point(), y = b.m_V[c.vertices[i+1]].Point();
	ON_LineCurve chord(x, y);
	if (!frame.linear_trace(b, t, tol) || !brep_curves_coincident(chord, b.m_E[t.m_ei], tol))
	    return false;
	if (swept.empty()) {
	    runs.emplace_back();
	    runs.back().cap = t.FaceIndexOf();
	    runs.back().start = angle;
	    runs.back().boundary.vertices.push_back(c.vertices[i]);
	}
	auto &run = runs.back();
	run.boundary.trims.push_back(c.trims[i]);
	run.boundary.vertices.push_back(c.vertices[i+1]);

	auto a = radial_vector(p, x), d = radial_vector(p, y);
	const double ra = p.lower+taper(p)*((x-p.base)*p.axis);
	const double rd = p.lower+taper(p)*((y-p.base)*p.axis);
	if (!(ra > tol && rd > tol) || !a.Unitize() || !d.Unitize() || !(a*d > 0.0))
	    return false;
	const double turn = std::atan2(ON_CrossProduct(a, d)*p.axis, a*d);
	if (std::fabs(turn)*std::min(ra, rd) <= tol || turn*angle < 0.0)
	    return false;
	angle += turn;
	if (i > 0) {
	    const auto previous = x-b.m_V[c.vertices[i-1]].Point();
	    const double bend = ON_CrossProduct(previous, y-x)*p.axis;
	    if (bend*turn > 0.0 && std::fabs(bend) > tol*(previous.Length()+(y-x).Length()))
		++bends;
	}

	/* Convexity gives the upper radial bound. Projecting both
	 * ends onto the angular bisector gives a linear lower bound. */
	const double cosine = std::sqrt((1+a*d)/2);
	for (const auto &corner : {x, y}) {
	    const double length = radial_vector(p, corner).Length();
	    const double target = p.lower+taper(p)*((corner-p.base)*p.axis);
	    residual = std::max({residual, length-target, target-length*cosine});
	}
	if (residual > limit)
	    return false;
	hull cell{x, y};
	for (const auto &q : {a, d, (a+d)/(1+a*d)}) {
	    ON_3dPoint joint;
	    double z, weight;
	    if (!project_ruling(p, frame.plane, q, joint, z, weight))
		return false;
	    cell.push_back(joint);
	}
	const bool last = i+1 == c.trims.size() || b.m_T[c.trims[i+1]].m_li != t.m_li;
	if ((swept.empty() && cell[2].DistanceTo(x) > tol) || (last && cell[3].DistanceTo(y) > tol))
	    return false;
	swept.push_back(std::move(cell));
	if (last) {
	    if (!clear_sector(b, frame, run.boundary, swept, tol))
		return false;
	    run.end = angle;
	    swept.clear();
	}
    }
    const double quarter_sine = std::sin(angle/4);
    if (c.vertices.front() == c.vertices.back())
	return bends >= MIN_BENDS && std::fabs(std::fabs(angle)-ON_2PI) <= ON_SQRT_EPSILON;
    return bends >= MIN_BENDS && std::fabs(angle) < ON_2PI-ON_SQRT_EPSILON &&
	2*std::min(p.lower, p.upper)*quarter_sine*quarter_sine > residual+tol;
}


/* Keep the original rational quadratic in 3D. On the wall, the
 * height is N(u)/D(u) and the horizontal coordinate is u itself.
 * Multiplying D by the linear span parameter raises the homogeneous
 * UV curve to degree three without changing the correspondence. */
bool
cut_curves(cut_run &run, const profile &p, const ON_Plane &plane,
	const ON_Arc &arc, double &low, double &high)
{
    auto parameter = [&](double angle, double &u) {
	const double theta = p.inward ? p.sweep+angle : angle;
	return arc.GetNurbFormParameterFromRadian(std::clamp(theta, 0.0, p.sweep), &u);
    };
    double u0, u1;
    auto &edge = run.edge;
    auto &trace = run.trace;
    if (!parameter(run.start, u0) || !parameter(run.end, u1) || !arc.GetNurbForm(edge) ||
	    !edge.Trim(ON_Interval(std::min(u0, u1), std::max(u0, u1))))
	return false;

    constexpr int QUADRATIC = 2, CUBIC = 3;
    const int spans = edge.SpanCount();
    if (edge.Degree() != QUADRATIC || edge.CVCount() != QUADRATIC*spans+1 ||
	    !trace.Create(2, true, CUBIC+1, CUBIC*spans+1))
	return false;
    std::vector<double> heights(edge.CVCount());
    for (int i = 0; i < edge.CVCount(); ++i) {
	ON_3dPoint point;
	if (!edge.GetCV(i, point))
	    return false;
	const auto q = (point-p.base)/p.lower;
	double scale;
	if (!project_ruling(p, plane, q, point, heights[i], scale))
	    return false;
	low = std::min(low, heights[i]);
	high = std::max(high, heights[i]);
	const double w = scale*edge.Weight(i);
	if (!edge.SetCV(i, ON_4dPoint(w*point.x, w*point.y, w*point.z, w)))
	    return false;
    }
    for (int i = 0; i <= spans; ++i) {
	for (int j = 0; j < CUBIC; ++j)
	    if (!trace.SetKnot(CUBIC*i+j, edge.Knot(QUADRATIC*i)))
		return false;
	if (i == spans)
	    break;
	const double a = edge.Knot(QUADRATIC*i), c = edge.Knot(QUADRATIC*(i+1));
	for (int j = 0; j <= CUBIC; ++j) {
	    const int left = QUADRATIC*i+std::max(0, j-1);
	    const int right = QUADRATIC*i+std::min(j, QUADRATIC);
	    const double t = double(j)/CUBIC;
	    const double w0 = t*edge.Weight(left), w1 = (1-t)*edge.Weight(right);
	    if (!trace.SetCV(CUBIC*i+j, ON_4dPoint(c*w0+a*w1,
			    heights[left]*w0+heights[right]*w1, 0.0, w0+w1)))
		return false;
	}
    }
    return edge.IsValid() && trace.IsValid();
}


/* Global height ranges may overlap on a short, obliquely cut
 * tube. Compare the two trims on common angular intervals. The
 * first UV coordinate equals the parameter on each curve. */
bool
ordered_cuts(const ON_NurbsCurve &bottom, const ON_NurbsCurve &top,
	const ON_Interval &interval, double tol, int depth = 0)
{
    if (!interval.IsIncreasing())
	return true;
    ON_NurbsCurve a(bottom), c(top);
    if (!a.Trim(interval) || !c.Trim(interval))
	return false;
    const double middle = interval.Mid();
    if (a.PointAt(middle).y+tol >= c.PointAt(middle).y)
	return false;
    if (a.BoundingBox().m_max.y+tol < c.BoundingBox().m_min.y)
	return true;
    constexpr int MAX_BISECTIONS = 12;
    return depth < MAX_BISECTIONS &&
	ordered_cuts(a, c, ON_Interval(interval.Min(), middle), tol, depth+1) &&
	ordered_cuts(a, c, ON_Interval(middle, interval.Max()), tol, depth+1);
}



bool
generator_fits(const ON_Brep &b, const chain &side, double tol)
{
    const auto x = b.m_V[side.vertices.front()].Point();
    auto direction = b.m_V[side.vertices.back()].Point()-x;
    if (!direction.Unitize())
	return false;
    double previous = 0.0;
    for (size_t i = 0; i < side.trims.size(); ++i) {
	const auto y = b.m_V[side.vertices[i+1]].Point();
	const double z = (y-x)*direction;
	const auto &t = b.m_T[side.trims[i]];
	ON_LineCurve chord(b.m_V[side.vertices[i]].Point(), y);
	if (!(z > previous) || (x+z*direction).DistanceTo(y) > tol ||
		!brep_curves_coincident(chord, b.m_E[t.m_ei], tol))
	    return false;
	previous = z;
    }
    return true;
}


bool
install_sector(ON_Brep &b, const strip &s, const profile &p, const cap_map &planes,
	cuts &bottom, cuts &top, double tol)
{
    std::unique_ptr<ON_NurbsSurface> wall(new ON_NurbsSurface);
    if (!make_wall(*wall, p))
	return false;
    const auto domain = wall->Domain(0);
    const int si = b.AddSurface(wall.release());
    if (si < 0)
	return false;
    auto &face = b.NewFace(si);
    face.m_bRev = p.inward;
    auto &loop = b.NewLoop(ON_BrepLoop::outer, face);
    auto use = [&](int ei, bool reverse, ON_Curve *curve) {
	const int ci = b.AddTrimCurve(curve);
	if (ci < 0)
	    return false;
	auto &trim = b.NewTrim(b.m_E[ei], reverse, loop, ci);
	trim.m_tolerance[0] = trim.m_tolerance[1] = tol;
	return true;
    };
    auto rim_uses = [&](cuts &runs, bool upper) {
	if (upper != p.inward)
	    std::reverse(runs.begin(), runs.end());
	for (auto &run : runs) {
	    const auto &c = run.boundary;
	    if (upper && !run.trace.Reverse())
		return false;
	    const int ci = b.AddEdgeCurve(new ON_NurbsCurve(run.edge));
	    if (ci < 0)
		return false;
	    auto &a = b.m_V[c.vertices.front()];
	    auto &d = b.m_V[c.vertices.back()];
	    auto &edge = b.NewEdge(p.inward ? d : a, p.inward ? a : d, ci, nullptr, tol);
	    /* Perpendicular cuts retain a single straight UV trim. */
	    const auto &normal = planes.at(run.cap).plane.zaxis;
	    ON_Curve *trace;
	    if (ON_CrossProduct(normal, p.axis).Length() <= ON_EPSILON)
		trace = new ON_LineCurve(ON_2dPoint(run.trace.PointAtStart()), ON_2dPoint(run.trace.PointAtEnd()));
	    else
		trace = new ON_NurbsCurve(run.trace);
	    if (!use(edge.m_edge_index, upper, trace))
		return false;
	    const int ti = loop.m_ti[loop.m_ti.Count()-1];
	    if (!install_rim(b, b.m_T[c.trims.front()].m_li, planes.at(run.cap), ti, tol, c.trims))
		return false;
	}
	return true;
    };
    auto side = [&](const chain &c, bool up) {
	const double u = domain[up];
	const size_t n = c.trims.size();
	auto uv = [&](size_t i) {
	    return ON_2dPoint(u, (b.m_V[c.vertices[i]].Point()-p.base)*p.axis);
	};
	for (size_t j = 0; j < n; ++j) {
	    const size_t i = up ? j : n-1-j;
	    const int ei = b.m_T[c.trims[i]].m_ei;
	    const bool reverse = c.vertices[up ? i : i+1] != b.m_E[ei].m_vi[0];
	    if (!use(ei, reverse, new ON_LineCurve(uv(up ? i : i+1), uv(up ? i+1 : i))))
		return false;
	}
	return true;
    };
    if (!rim_uses(bottom, false) || !side(p.inward ? s.left : s.right, true) ||
	    !rim_uses(top, true) || !side(p.inward ? s.right : s.left, false))
	return false;
    for (int fi : s.faces)
	b.DeleteFace(b.m_F[fi], true);
    return true;
}


bool
fit_strip(const ON_Brep &b, const strip &s, const cap_map &planes, double limit,
	double tol, profile &p, cuts &bottom, cuts &top, const ON_NurbsSurface *interior = nullptr)
{
    if (!generator_fits(b, s.left, tol) || !generator_fits(b, s.right, tol) ||
	    !sector_profile(b, s, p, tol))
	return false;
    double factor = 1.0;
    for (const auto *rim_chain : {&s.bottom, &s.top}) {
	for (int ti : rim_chain->trims) {
	    const auto n = planes.at(b.m_T[ti].FaceIndexOf()).plane.zaxis;
	    factor = std::min(factor, std::fabs(n*p.axis) -
		    std::fabs(taper(p))*ON_CrossProduct(n, p.axis).Length());
	}
    }
    /* Complete perpendicular rings use the free-radius fit in
     * brep_recover_developable_patches. */
    if (s.closed() && factor >= 1.0-ON_EPSILON)
	return false;
    limit *= factor;
    if (limit <= tol || !sector_rim(b, s.bottom, planes, p, limit, tol, bottom) ||
	    !sector_rim(b, s.top, planes, p, limit, tol, top))
	return false;
    const double sweep = bottom.back().end;
    if (std::fabs(sweep-top.back().end)*std::min(p.lower, p.upper) > tol)
	return false;
    p.inward = sweep < 0.0;
    p.sweep = s.closed() ? ON_2PI : std::fabs(sweep);
    bottom.back().end = top.back().end = p.inward ? -p.sweep : p.sweep;
    p.start = radial_vector(p, b.m_V[p.inward ? s.bottom.vertices.back() : s.bottom.vertices.front()].Point());
    if (!p.start.Unitize())
	return false;
    ON_Arc arc;
    if (!section_arc(arc, p))
	return false;
    double low = 0.0, high = p.height;
    double lower_max = -ON_DBL_MAX, upper_min = ON_DBL_MAX;
    for (auto &run : bottom)
	if (!cut_curves(run, p, planes.at(run.cap).plane, arc, low, lower_max))
	    return false;
    for (auto &run : top)
	if (!cut_curves(run, p, planes.at(run.cap).plane, arc, upper_min, high))
	    return false;
    if (lower_max+tol >= upper_min) {
	for (const auto &a : bottom) {
	    for (const auto &c : top) {
		ON_Interval common;
		if (common.Intersection(a.trace.Domain(), c.trace.Domain()) &&
			!ordered_cuts(a.trace, c.trace, common, tol))
		    return false;
	    }
	}
    }
    for (auto *runs : {&bottom, &top})
	for (auto &run : *runs)
	    if (!run.trace.Translate(ON_3dVector(0, -low, 0)))
		return false;
    const double slope = taper(p);
    p.base += low*p.axis;
    p.lower += slope*low;
    p.upper += slope*(high-p.height);
    p.height = high-low;
    return std::min(p.lower, p.upper) > tol && std::all_of(s.faces.begin(), s.faces.end(),
	    [&](int fi) { return wall_fits(b.m_F[fi], p, limit, tol, interior); });
}


/* Work in an untrimmed rectangular chart. Stations are existing
 * vertices on opposite sides, so no neighboring edge needs a split.
 * Keep each chain in increasing surface parameter order. */
bool
chart_side(const ON_Brep &b, const ON_BrepLoop &loop, int dir, bool high, chain &c)
{
    const auto iso = dir ? (high ? ON_Surface::E_iso : ON_Surface::W_iso) :
	(high ? ON_Surface::N_iso : ON_Surface::S_iso);
    const int n = loop.m_ti.Count();
    int first = 0;
    while (first < n && (b.m_T[loop.m_ti[first]].m_iso != iso ||
		b.m_T[loop.m_ti[(first+n-1)%n]].m_iso == iso))
	++first;
    if (first == n)
	return false;
    const bool decreasing = high != (dir == 1);
    for (int i = 0; i < n; ++i) {
	const auto &t = b.m_T[loop.m_ti[(first+i)%n]];
	if (t.m_iso != iso)
	    break;
	if (!ON_LineCurve::Cast(t.TrimCurveOf()) || t.m_ei < 0 || b.m_E[t.m_ei].m_ti.Count() != 2 ||
		(t.PointAtEnd()[dir] < t.PointAtStart()[dir]) != decreasing)
	    return false;
	if (c.vertices.empty())
	    c.vertices.push_back(t.m_vi[0]);
	c.vertices.push_back(t.m_vi[1]);
	c.trims.push_back(t.m_trim_index);
    }
    if (decreasing)
	c.reverse();
    return true;
}


struct station {
    double parameter;
    size_t bottom, top;
};


/* The retained flank and the new analytic face must have exactly
 * the same straight generator, including its parameterization.
 * Compare control points to the line in the same spline basis. */
bool
straight_section(const ON_NurbsSurface &surface, int dir, double parameter,
	const ON_3dPoint &a, const ON_3dPoint &c, double tol)
{
    std::unique_ptr<ON_Curve> iso(surface.IsoCurve(1-dir, parameter));
    ON_NurbsCurve curve;
    if (!iso || !iso->GetNurbForm(curve) || curve.IsRational())
	return false;
    const ON_Line line(a, c);
    const auto domain = curve.Domain();
    for (int i = 0; i < curve.CVCount(); ++i) {
	ON_3dPoint point;
	const double t = domain.NormalizedParameterAt(curve.GrevilleAbcissa(i));
	if (!curve.GetCV(i, point) || line.PointAt(t).DistanceTo(point) > tol)
	    return false;
    }
    return true;
}


std::vector<station>
cross_sections(const ON_Brep &b, const ON_NurbsSurface &surface,
	const chain &bottom, const chain &top, int dir, double tol)
{
    auto position = [&](const chain &side, size_t i) {
	const auto &t = b.m_T[side.trims[std::min(i, side.trims.size()-1)]];
	return t.m_vi[0] == side.vertices[i] ? t.PointAtStart()[dir] : t.PointAtEnd()[dir];
    };
    std::vector<station> result;
    size_t i = 0, j = 0;
    while (i < bottom.vertices.size() && j < top.vertices.size()) {
	const double u = position(bottom, i), v = position(top, j);
	if (EQUAL(u, v)) {
	    if (straight_section(surface, dir, u, b.m_V[bottom.vertices[i]].Point(),
			b.m_V[top.vertices[j]].Point(), tol))
		result.push_back({u, i, j});
	    ++i;
	    ++j;
	} else if (u < v) {
	    ++i;
	} else {
	    ++j;
	}
    }
    return result;
}


bool
cap_run(const ON_Brep &b, const chain &side, size_t first, size_t last,
	const cap_map &planes, const std::set<int> &keep, chain &out)
{
    for (size_t i = first; i < last; ++i) {
	const int ti = side.trims[i];
	const int ei = b.m_T[ti].m_ei;
	const auto &pair = b.m_E[ei].m_ti;
	const int other = pair[pair[0] == ti ? 1 : 0];
	if (keep.count(ei) || !planes.count(b.m_T[other].FaceIndexOf()))
	    return false;
	out.trims.push_back(other);
    }
    out.vertices.assign(side.vertices.begin()+first, side.vertices.begin()+last+1);
    return true;
}


/* Preserve the outer part of the original surface by knot insertion
 * and restriction. Copy its perimeter uses before the old face is
 * removed. Only the cut across the chart needs a new space curve. */
bool
install_flank(ON_Brep &b, int fi, int dir, bool lower, double parameter,
	std::unique_ptr<ON_NurbsSurface> flank, chain &side, double tol)
{
    const int li = b.m_F[fi].OuterLoop()->m_loop_index;
    const bool reversed = b.m_F[fi].m_bRev;
    const int si = b.AddSurface(flank.release());
    if (si < 0)
	return false;
    auto &face = b.NewFace(si);
    face.m_bRev = reversed;
    auto &loop = b.NewLoop(ON_BrepLoop::outer, face);
    const auto &original = b.m_L[li];
    const int n = original.m_ti.Count();
    const bool up = lower != (dir == 1);
    const int start = side.vertices[up ? 1 : 0], end = side.vertices[up ? 0 : 1];
    int k = 0;
    while (k < n && b.m_T[original.m_ti[k]].m_vi[0] != start)
	++k;
    if (k == n)
	return false;
    for (int i = 0; i < n; ++i) {
	const int ti = original.m_ti[(k+i)%n];
	const auto &t = b.m_T[ti];
	if (t.m_vi[0] == end)
	    break;
	auto *curve = t.DuplicateCurve();
	if (!curve)
	    return false;
	const int ci = b.AddTrimCurve(curve);
	if (ci < 0)
	    return false;
	auto &copy = b.NewTrim(b.m_E[t.m_ei], t.m_bRev3d, loop, ci);
	copy.m_tolerance[0] = b.m_T[ti].m_tolerance[0];
	copy.m_tolerance[1] = b.m_T[ti].m_tolerance[1];
    }
    if (!loop.m_ti.Count() || b.m_T[loop.m_ti[loop.m_ti.Count()-1]].m_vi[1] != end)
	return false;
    const auto across = face.Domain(1-dir);
    ON_2dPoint a, c;
    a[dir] = c[dir] = parameter;
    a[1-dir] = across.Min();
    c[1-dir] = across.Max();
    auto &x = b.m_V[side.vertices.front()];
    auto &y = b.m_V[side.vertices.back()];
    const int edge_curve = b.AddEdgeCurve(new ON_LineCurve(x.Point(), y.Point()));
    const int trace = b.AddTrimCurve(new ON_LineCurve(up ? a : c, up ? c : a));
    if (edge_curve < 0 || trace < 0)
	return false;
    auto &edge = b.NewEdge(x, y, edge_curve, nullptr, tol);
    auto &trim = b.NewTrim(edge, !up, loop, trace);
    trim.m_tolerance[0] = trim.m_tolerance[1] = tol;
    side.trims.push_back(trim.m_trim_index);
    return true;
}


/* Try the widest runs first. Charge the exact control nets of both
 * transition faces against the savings from the analytic support. */
int
recover_interior(ON_Brep &b, int fi, int dir, const cap_map &planes,
	const std::set<int> &keep, double limit, double tol)
{
    const auto &face = b.m_F[fi];
    const auto *surface = ON_NurbsSurface::Cast(face.SurfaceOf());
    if (!surface || surface->IsRational() || face.m_li.Count() != 1 ||
	    !face.OuterLoop() || surface->SpanCount(dir) < 2)
	return 0;
    chain bottom, top, left, right;
    const auto &loop = *face.OuterLoop();
    if (!chart_side(b, loop, dir, false, bottom) || !chart_side(b, loop, dir, true, top) ||
	    !chart_side(b, loop, 1-dir, false, left) || !chart_side(b, loop, 1-dir, true, right) ||
	    bottom.trims.size()+top.trims.size()+left.trims.size()+right.trims.size() != size_t(loop.m_ti.Count()))
	return 0;
    if (bottom.trims.size() <= MIN_BENDS || top.trims.size() <= MIN_BENDS)
	return 0;
    const auto stations = cross_sections(b, *surface, bottom, top, dir, tol);
    const auto domain = surface->Domain(dir);
    /* Oriented traversal is clockwise on a reversed face. The
     * low-u side also runs opposite to the low-v convention. */
    const bool reverse = (dir == 1) != face.m_bRev;
    for (size_t width = stations.size(); width > 1; --width) {
	for (size_t i = 0; i+width <= stations.size(); ++i) {
	    const auto &a = stations[i], &c = stations[i+width-1];
	    const bool low = a.bottom > 0, high = c.bottom < bottom.trims.size();
	    if ((!low && !high) || c.bottom-a.bottom <= MIN_BENDS || c.top-a.top <= MIN_BENDS)
		continue;
	    strip s;
	    s.faces.push_back(fi);
	    if (!cap_run(b, bottom, a.bottom, c.bottom, planes, keep, s.bottom) ||
		    !cap_run(b, top, a.top, c.top, planes, keep, s.top))
		continue;
	    if (low)
		s.left.vertices = {bottom.vertices[a.bottom], top.vertices[a.top]};
	    else
		s.left = left;
	    if (high)
		s.right.vertices = {bottom.vertices[c.bottom], top.vertices[c.top]};
	    else
		s.right = right;
	    if (reverse) {
		s.bottom.reverse();
		s.top.reverse();
		std::swap(s.left, s.right);
	    }

	    ON_NurbsSurface core(*surface);
	    if (!core.Trim(dir, ON_Interval(a.parameter, c.parameter)))
		continue;
	    profile p;
	    cuts south, north;
	    if (!fit_strip(b, s, planes, limit, tol, p, south, north, &core))
		continue;

	    ON_Arc arc;
	    ON_NurbsCurve section;
	    if (!section_arc(arc, p) || !arc.GetNurbForm(section))
		continue;
	    int controls = 2*section.CVCount();
	    std::unique_ptr<ON_NurbsSurface> lower, upper;
	    auto restrict_surface = [&](std::unique_ptr<ON_NurbsSurface> &part, double begin, double end) {
		part.reset(new ON_NurbsSurface(*surface));
		if (!part->Trim(dir, ON_Interval(begin, end)))
		    return false;
		controls += part->CVCount(0)*part->CVCount(1);
		return true;
	    };
	    if ((low && !restrict_surface(lower, domain.Min(), a.parameter)) ||
		    (high && !restrict_surface(upper, c.parameter, domain.Max())) ||
		    controls >= surface->CVCount(0)*surface->CVCount(1))
		continue;
	    if ((low && !install_flank(b, fi, dir, true, a.parameter, std::move(lower),
			    reverse ? s.right : s.left, tol)) ||
		    (high && !install_flank(b, fi, dir, false, c.parameter, std::move(upper),
			    reverse ? s.left : s.right, tol)) ||
		    !install_sector(b, s, p, planes, south, north, tol))
		return -1;
	    return 1;
	}
    }
    return 0;
}


int
recover_interiors(ON_Brep &b, const cap_map &planes, const std::set<int> &keep,
	double limit, double tol)
{
    const int count = b.m_F.Count();
    int recovered = 0;
    for (int fi = 0; fi < count; ++fi) {
	if (planes.count(fi))
	    continue;
	for (int dir = 0; dir < 2; ++dir) {
	    const int added = recover_interior(b, fi, dir, planes, keep, limit, tol);
	    if (added < 0)
		return -1;
	    if (added) {
		++recovered;
		break;
	    }
	}
    }
    return recovered;
}


cap_map
cap_frames(const ON_Brep &b, const std::vector<int> &uses, double tol)
{
    cap_map planes;
    for (int fi = 0; fi < b.m_F.Count(); ++fi) {
	const auto &face = b.m_F[fi];
	const auto *s = ON_NurbsSurface::Cast(face.SurfaceOf());
	cap_frame frame;
	if (uses[face.m_si] == 1 && s && frame.init(*s, tol))
	    planes.emplace(fi, frame);
    }
    return planes;
}


int
recover_sectors(const ON_Brep &source, ON_Brep &b, const cap_map &planes, const std::set<int> &keep,
	double limit, double tol)
{
    int recovered = 0;
    /* Adjacency is immutable. Test clearance on the working copy
     * so each additional arc also clears earlier replacements. */
    const auto by_cap = collect_strips(source, planes, keep, tol);
    std::vector<strip> candidates;
    for (const auto &entry : by_cap) {
	for (auto &row : join_strips(source, entry.second))
	    candidates.push_back(std::move(row));
    }
    std::stable_sort(candidates.begin(), candidates.end(),
	    [](const strip &a, const strip &c) { return a.faces.size() > c.faces.size(); });
    std::set<int> retained;
    for (const auto &s : candidates) {
	if (std::any_of(s.faces.begin(), s.faces.end(), [&](int fi) {
		    return retained.count(fi) || b.m_F[fi].m_face_index < 0;
		}))
	    continue;
	std::set<int> caps;
	for (const auto *rim_chain : {&s.bottom, &s.top})
	    for (int ti : rim_chain->trims)
		caps.insert(source.m_T[ti].FaceIndexOf());
	if (std::any_of(caps.begin(), caps.end(), [&](int fi) {
		    return b.m_F[fi].m_face_index < 0 ||
			std::find(s.faces.begin(), s.faces.end(), fi) != s.faces.end();
		}))
	    continue;
	profile p;
	cuts bottom, top;
	if (!fit_strip(b, s, planes, limit, tol, p, bottom, top))
	    continue;
	if (!install_sector(b, s, p, planes, bottom, top, tol))
	    return -1;
	retained.insert(caps.begin(), caps.end());
	++recovered;
    }
    return recovered;
}


int
recover_rings(const ON_Brep &brep, ON_Brep &result, const std::vector<int> &uses,
	const std::set<int> &keep, double limit, double tolerance)
{
    std::map<int, rim> rims;
    std::set<int> caps;
    for (int i = 0; i < brep.m_L.Count(); ++i) {
	const int fi = brep.m_L[i].m_fi;
	rim r;
	if (uses[brep.m_F[fi].m_si] == 1 && r.fit(brep, i, limit, tolerance)) {
	    caps.insert(fi);
	    rims.emplace(i, std::move(r));
	}
    }
    if (rims.size() < 2)
	return 0;

    int recovered = 0;
    std::vector<bool> seen(brep.m_F.Count(), false);
    for (int seed = 0; seed < brep.m_F.Count(); ++seed) {
	if (seen[seed] || caps.count(seed))
	    continue;
	std::vector<int> faces{seed};
	seen[seed] = true;
	std::set<int> vertices, edges;
	std::map<int, int> borders;
	bool eligible = true;
	for (size_t i = 0; i < faces.size(); ++i) {
	    const auto &f = brep.m_F[faces[i]];
	    for (int j = 0; j < f.m_li.Count(); ++j) {
		const auto &loop = brep.m_L[f.m_li[j]];
		for (int k = 0; k < loop.m_ti.Count(); ++k) {
		    const auto &t = brep.m_T[loop.m_ti[k]];
		    if (t.m_ei < 0 || keep.count(t.m_ei)) {
			eligible = false;
			continue;
		    }
		    const auto &e = brep.m_E[t.m_ei];
		    if (e.m_ti.Count() != 2) {
			eligible = false;
			continue;
		    }
		    vertices.insert(t.m_vi[0]);
		    edges.insert(t.m_ei);
		    const auto &other = brep.m_T[e.m_ti[e.m_ti[0] == t.m_trim_index ? 1 : 0]];
		    const int neighbor = other.FaceIndexOf();
		    if (caps.count(neighbor))
			++borders[other.m_li];
		    else if (!seen[neighbor]) {
			seen[neighbor] = true;
			faces.push_back(neighbor);
		    }
		}
	    }
	}
	/* A connected annulus with both complete rim loops winding
	 * once covers every angle and height under radial projection.
	 * Thus the span bound applies in both distance directions. */
	if (!eligible || borders.size() != 2 || vertices.size()+faces.size() != edges.size())
	    continue;
	const int first = borders.begin()->first, last = borders.rbegin()->first;
	if (!rims.count(first) || !rims.count(last) ||
		borders[first] != brep.m_L[first].m_ti.Count() ||
		borders[last] != brep.m_L[last].m_ti.Count())
	    continue;
	profile p;
	if (!p.fit(brep, first, last, rims.at(first), rims.at(last), limit, tolerance))
	    continue;
	for (int fi : faces) {
	    if (!wall_fits(brep.m_F[fi], p, limit, tolerance)) {
		eligible = false;
		break;
	    }
	}
	if (!eligible)
	    continue;
	if (!replace_wall(result, faces, p, first, last, rims, tolerance))
	    return -1;
	++recovered;
    }
    return recovered;
}


enum class wall_pass { rings, sectors, interiors };


int
recover_walls(ON_Brep &brep, double max_deviation, double tolerance,
	const std::vector<int> &protected_edges, wall_pass pass)
{
    bool oriented = false, open = true;
    if (!std::isfinite(max_deviation) || !std::isfinite(tolerance) ||
	    !(tolerance > 0 && max_deviation > tolerance) || !brep.IsValid() ||
	    !brep.IsSolid() || !brep.IsManifold(&oriented, &open) || !oriented || open)
	return -1;
    const std::set<int> keep(protected_edges.begin(), protected_edges.end());
    if (!keep.empty() && (*keep.begin() < 0 || *keep.rbegin() >= brep.m_E.Count()))
	return -1;

    /* Reserve geometric roundoff separately from the radial fit. */
    constexpr double ROUNDOFF_ALLOWANCE = 4.0; /* plane, vertex, edge and axial residuals */
    const double limit = max_deviation-ROUNDOFF_ALLOWANCE*tolerance;
    if (!(limit > 0))
	return 0;
    std::vector<int> uses(brep.m_S.Count(), 0);
    for (int fi = 0; fi < brep.m_F.Count(); ++fi)
	++uses[brep.m_F[fi].m_si];
    ON_Brep result(brep);
    int recovered;
    if (pass == wall_pass::rings) {
	recovered = recover_rings(brep, result, uses, keep, limit, tolerance);
    } else {
	const auto planes = cap_frames(brep, uses, tolerance);
	recovered = pass == wall_pass::interiors ?
	    recover_interiors(result, planes, keep, limit, tolerance) :
	    recover_sectors(brep, result, planes, keep, limit, tolerance);
    }
    if (recovered <= 0)
	return recovered;
    if (!result.Compact())
	return -1;
    result.DestroyRuntimeCache();
    result.SetTrimTypeFlags();
    result.SetTrimIsoFlags();
    result.SetTrimBoundingBoxes(false);
    if (!brep_set_edge_endpoint_tolerances(result, tolerance) || !result.IsValid() ||
	    !result.IsSolid() || !result.IsManifold(&oriented, &open) || !oriented || open)
	return -1;
    brep = result;
    return recovered;
}

} // namespace


int
brep_recover_developable_patches(ON_Brep &brep, double max_deviation,
	double tolerance, const std::vector<int> &protected_edges)
{
    return recover_walls(brep, max_deviation, tolerance, protected_edges, wall_pass::rings);
}


int
brep_recover_developable_sectors(ON_Brep &brep, double max_deviation,
	double tolerance, const std::vector<int> &protected_edges)
{
    return recover_walls(brep, max_deviation, tolerance, protected_edges, wall_pass::sectors);
}


int
brep_recover_developable_interiors(ON_Brep &brep, double max_deviation,
	double tolerance, const std::vector<int> &protected_edges)
{
    return recover_walls(brep, max_deviation, tolerance, protected_edges, wall_pass::interiors);
}
