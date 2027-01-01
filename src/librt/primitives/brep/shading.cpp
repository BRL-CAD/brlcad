/*                         S H A D I N G . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
/** @file shading.cpp
 *
 * Model-space filtering of tangent discontinuities for direct lighting.
 */

#include "common.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "brep.h"
#include "raytrace.h"
#include "rt/geom.h"
#include "rt/primitives/brep.h"
#include "./brep_local.h"

namespace {

/* Integrate a compact radial filter with antipodal samples.  Bound work
 * on densely knotted or folded surfaces.  A walk running out of steps
 * clips the filter just like any other unresolved boundary. */
constexpr int spokes = 16;
constexpr int max_steps = 16;

struct Frame {
    const ON_BrepFace *face;
    ON_2dPoint uv;
    ON_3dPoint point;
    ON_3dVector du, dv, normal;

    bool evaluate(int side)
    {
	if (!face->Ev1Der(uv.x, uv.y, point, du, dv, side))
	    return false;
	normal = ON_CrossProduct(du, dv);
	if (face->m_bRev)
	    normal.Reverse();
	return normal.Unitize();
    }

    /* Invert the first derivative on the tangent plane.  UV displacement
     * per mm can differ by orders of magnitude along the two axes. */
    bool velocity(const ON_3dVector &dir, ON_2dVector &v) const
    {
	v.x = ON_CrossProduct(dir, dv) * normal;
	v.y = ON_CrossProduct(du, dir) * normal;
	double scale = (v.x * du + v.y * dv).Length();
	if (!(scale > 0.0))
	    return false;
	v *= (face->m_bRev ? -1.0 : 1.0) / scale;
	return v.IsValid();
    }
};


int
quadrant(const ON_2dVector &v)
{
    return v.y >= 0.0 ? (v.x >= 0.0 ? 1 : 2) : (v.x >= 0.0 ? 4 : 3);
}


double
cross(const ON_2dVector &a, const ON_2dVector &b)
{
    return a.x*b.y - a.y*b.x;
}


bool
linear_trim(const ON_BrepTrim *trim)
{
    return trim && (trim->m_iso != ON_Surface::not_iso || trim->IsLinear());
}


struct Boundary {
    const ON_BrepTrim *trim;
    ON_2dPoint start;
    ON_2dVector delta;
};


/* Keep UV boundaries local to this hit.  Refuse a curved parameter-space
 * trim rather than walking through a hole along its endpoint chord. */
struct Patch {
    const ON_BrepFace *face;
    const ON_NurbsSurface *surface;
    std::vector<Boundary> bounds;

    explicit Patch(const ON_BrepFace *f) : face(f), surface(ON_NurbsSurface::Cast(f->SurfaceOf()))
    {
	if (!surface)
	    return;
	for (int l = 0; l < f->LoopCount(); ++l) {
	    const auto *loop = f->Loop(l);
	    for (int i = 0; i < loop->TrimCount(); ++i) {
		const auto *t = loop->Trim(i);
		if (!linear_trim(t)) {
		    surface = nullptr;
		    return;
		}
		ON_2dPoint a(t->PointAtStart()), b(t->PointAtEnd());
		bounds.push_back({t, a, b-a});
	    }
	}
    }
};


struct Crossing {
    double distance;
    const ON_BrepTrim *trim = nullptr;
    double fraction = 0.0;
    int axis = -1;
    double knot = 0.0;

    /* Only outward intersections count.  The active part of a trimmed
     * face is on the left in UV, including along inner loops. */
    void find(const Patch &patch, ON_2dPoint uv, ON_2dVector v)
    {
	for (const auto &b : patch.bounds) {
	    double det = cross(v, b.delta);
	    if (!(det > 0.0))
		continue;
	    double d = cross(b.start-uv, b.delta) / det;
	    if (d < 0.0 || d > distance)
		continue;
	    double t = cross(b.start-uv, v) / det;
	    if (t >= 0.0 && t <= 1.0) {
		distance = d;
		trim = b.trim;
		fraction = t;
	    }
	}

	/* Domain endpoints belong to the trims.  Skip repeated knots,
	 * including the knot just crossed. */
	const auto &s = *patch.surface;
	for (int i = 0; i < 2; ++i) {
	    if (ZERO(v[i]))
		continue;
	    const double *first = s.m_knot[i] + s.Order(i) - 1;
	    const double *end = s.m_knot[i] + s.CVCount(i) - 1;
	    const double *k;
	    if (v[i] > 0.0) {
		k = std::upper_bound(first, end, uv[i]);
		if (k == end)
		    continue;
	    } else {
		k = std::lower_bound(first, end, uv[i]);
		if (k == first)
		    continue;
		--k;
	    }
	    double d = (*k-uv[i]) / v[i];
	    if (d < distance) {
		distance = d;
		trim = nullptr;
		axis = i;
		knot = *k;
	    }
	}
    }

    bool across(const Frame &from, const ON_3dVector &dir, Frame &to) const
    {
	const auto *edge = trim->Edge();
	if (!edge || edge->m_ti.Count() != 2)
	    return false;
	const auto *mate = edge->Trim(edge->m_ti[0] == trim->m_trim_index ? 1 : 0);
	if (!linear_trim(mate))
	    return false;
	ON_2dPoint a(mate->PointAtStart()), b(mate->PointAtEnd());
	double t = trim->m_bRev3d == mate->m_bRev3d ? fraction : 1.0-fraction;
	to.face = mate->Face();
	to.uv = a + t*(b-a);
	ON_2dVector v;
	if (!to.face || !to.evaluate(0) || !to.velocity(dir, v) ||
		cross(b-a, v) <= 0.0 || !to.evaluate(quadrant(v)))
	    return false;
	/* The two trims need not have matching parameterizations. */
	double tolerance = ON_ZERO_TOLERANCE + ON_SQRT_EPSILON *
	    edge->PointAtStart().DistanceTo(edge->PointAtEnd());
	return to.point.DistanceTo(from.point) <= tolerance;
    }
};


struct Jump {
    double distance;
    ON_3dVector delta;
};


/* Integrated weight of a jump beyond a given fraction of the radius
 * for the radial kernel (1-r^2)^2.  The same falloff keeps distant detail
 * from cancelling smoothing throughout an otherwise smooth neighborhood. */
double
weight(double r)
{
    if (r >= 1.0)
	return 0.0;
    double w = 1.0 - r*r;
    return w*w*w;
}


struct Filter {
    const double radius;
    const double crease_cos;
    double clearance;
    double spread = 0.0;
    std::vector<Patch> patches;
    std::vector<Jump> jumps;

    Filter(double r, double angle) : radius(r), crease_cos(cos(angle * DEG2RAD)), clearance(r) {}

    const Patch &patch(const ON_BrepFace *f)
    {
	for (const auto &p : patches)
	    if (p.face == f)
		return p;
	patches.emplace_back(f);
	return patches.back();
    }

    void walk(const Frame &center, const ON_3dVector &dir)
    {
	Frame here = center;
	double travelled = 0.0;
	double variation = 0.0;
	for (int i = 0; i < max_steps; ++i) {
	    const Patch &p = patch(here.face);
	    ON_2dVector v;
	    if (!p.surface || !here.velocity(dir, v))
		break;
	    if (i == 0) {
		/* The hit itself can be exactly on a multiple knot. */
		if (!here.evaluate(quadrant(v)) || here.normal * center.normal <= crease_cos ||
			!here.velocity(dir, v))
		    break;
		record(0.0, center.normal, here.normal);
	    }
	    Crossing next{radius - travelled};
	    next.find(p, here.uv, v);
	    here.uv += next.distance * v;
	    if (next.axis >= 0)
		here.uv[next.axis] = next.knot;
	    ON_3dPoint start = here.point;
	    if (!here.evaluate(quadrant(-v)))
		break;
	    travelled += start.DistanceTo(here.point);
	    double w = weight(travelled / radius);
	    variation = std::max(variation, w * (1.0 - center.normal * here.normal));
	    if (travelled >= radius || (!next.trim && next.axis < 0)) {
		travelled = radius;
		break;
	    }
	    Frame beyond = here;
	    if (next.trim) {
		if (!next.across(here, dir, beyond))
		    break;
	    } else if (!beyond.evaluate(quadrant(v))) {
		break;
	    }
	    if (here.normal * beyond.normal <= crease_cos ||
		    center.normal * beyond.normal <= crease_cos)
		break;
	    record(travelled, here.normal, beyond.normal);
	    variation = std::max(variation, w * (1.0 - center.normal * beyond.normal));
	    here = beyond;
	}
	clearance = std::min(clearance, travelled);
	spread += variation / spokes;
    }

    void record(double distance, const ON_3dVector &before, const ON_3dVector &after)
    {
	const auto delta = after-before;
	if (delta.LengthSquared() > ON_EPSILON)
	    jumps.push_back({distance, delta});
    }

    bool apply(ON_3dVector &normal) const
    {
	/* Back off in high curvature detail.  Mean squared chord length
	 * approximates angular variance without an acos per sample. */
	constexpr double broad = 6.0 * DEG2RAD;
	constexpr double detail = 16.0 * DEG2RAD;
	double factor = (detail - sqrt(2.0 * spread)) / (detail - broad);
	double support = std::min(clearance, radius * factor);
	if (!(support > 0.0))
	    return false;
	/* Correct only jumps, leaving smooth spans alone. */
	ON_3dVector correction(0, 0, 0);
	for (const auto &j : jumps)
	    correction += (weight(j.distance / support) / spokes) * j.delta;
	if (correction.LengthSquared() <= ON_EPSILON)
	    return false;
	ON_3dVector result = normal + correction;
	if (!result.Unitize() || result * normal <= crease_cos)
	    return false;
	normal = result;
	return true;
    }
};

} // namespace


int
rt_brep_shading_normal(vect_t normal, const struct soltab *stp,
	const struct hit *hitp, fastf_t radius, fastf_t angle)
{
    if (!normal || !hitp || !stp || stp->st_id != ID_BREP || !stp->st_specific ||
	    !std::isfinite(radius) || !(radius > 0.0) || !(angle > 0.0 && angle <= 90.0))
	return 0;
    const auto *b = static_cast<const brep_specific *>(stp->st_specific)->brep;
    if (!b || hitp->hit_surfno < 0 || hitp->hit_surfno >= b->m_F.Count())
	return 0;
    Frame center;
    center.face = &b->m_F[hitp->hit_surfno];
    center.uv = ON_2dPoint(hitp->hit_vpriv[0], hitp->hit_vpriv[1]);
    if (!center.uv.IsValid() || !center.face->Domain(0).Includes(center.uv.x) ||
	    !center.face->Domain(1).Includes(center.uv.y) || !center.evaluate(0))
	return 0;
    ON_3dVector x;
    if (!x.PerpendicularTo(center.normal) || !x.Unitize())
	return 0;
    ON_3dVector y = ON_CrossProduct(center.normal, x);
    Filter filter(radius, angle);
    for (int i = 0; i < spokes; ++i) {
	double a = M_2PI * i / spokes;
	filter.walk(center, cos(a)*x + sin(a)*y);
	if (!(filter.clearance > 0.0))
	    return 0;
    }
    ON_3dVector result = center.normal;
    if (!filter.apply(result))
	return 0;
    /* CSG subtraction and the two sides of a plate can reverse a hit. */
    if (VDOT(hitp->hit_normal, center.normal) < 0.0)
	result.Reverse();
    if (!(VDOT(hitp->hit_normal, result) > 0.0))
	return 0;
    VMOVE(normal, result);
    return 1;
}


/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
