/*               O P E N N U R B S _ F I T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/** @file libbrep/tests/opennurbs_fit.cpp
 * Fitting on known charts. None of the network fits use seam samples.
 */

#include "common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>

#include "bu/app.h"
#include "bu/log.h"
#include "bu/str.h"
#include "brep/assembly.h"
#include "brep/refine.h"
#include "brep/opennurbs_fit.h"

namespace {

constexpr int order = 4;
constexpr int degree = order - 1;
constexpr int major_tiles = 8;
constexpr int minor_tiles = 4;
constexpr double seam_tol = 1.0e-8;

enum class Layout { ellipsoid, torus, smooth_torus };

ON_3dPoint
chart_point(Layout layout, int face, double u, double v)
{
    if (layout == Layout::ellipsoid) {
	const int axis = face / 2;
	ON_3dVector p;
	p[axis] = face % 2 ? 1.0 : -1.0;
	p[(axis+1)%3] = 2*u - 1;
	p[(axis+2)%3] = p[axis] * (2*v - 1);
	p.Unitize();
	return ON_3dPoint(10*p.x, 8*p.y, 6*p.z);
    }
    const double a = ON_2PI * (face/minor_tiles + u) / major_tiles;
    const double b = ON_2PI * (face%minor_tiles + v) / minor_tiles;
    const double r = 10 + 3 * std::cos(b);
    return ON_3dPoint(r * std::cos(a), r * std::sin(a), 3 * std::sin(b));
}

/* Cube coordinates identify edge controls even if adjacent charts
 * use different axes or opposite parameter directions. */
std::array<int, 3>
cube_key(int face, int i, int j)
{
    const int axis = face/2;
    const int sign = face % 2 ? 1 : -1;
    std::array<int, 3> key;
    key[axis] = sign * degree;
    key[(axis+1)%3] = 2*i - degree;
    key[(axis+2)%3] = sign * (2*j - degree);
    return key;
}

/* On a regular periodic grid, a boundary CV halfway between the
 * two adjacent interior CVs gives equal transverse derivatives.
 * Apply the rule in both directions at a four-patch corner. */
std::vector<int>
periodic_indices(int tile, int tiles, int i, bool smooth)
{
    if (!smooth)
	return {(degree*tile+i) % (degree*tiles)};
    constexpr int inner = order - 2;
    const int first = inner * tile;
    const int period = inner * tiles;
    if (i == 0)
	return {(first + period - 1) % period, first};
    if (i == degree)
	return {first + inner - 1, (first + inner) % period};
    return {first + i - 1};
}

bool
smooth_joins(const std::vector<ON_NurbsSurface> &surfaces)
{
    constexpr int steps = 16;
    for (int i = 0; i < major_tiles; ++i) {
	for (int j = 0; j < minor_tiles; ++j) {
	    const ON_NurbsSurface &s = surfaces[i*minor_tiles+j];
	    const ON_NurbsSurface &east = surfaces[((i+1)%major_tiles)*minor_tiles+j];
	    const ON_NurbsSurface &north = surfaces[i*minor_tiles+(j+1)%minor_tiles];
	    for (int k = 0; k <= steps; ++k) {
		const double t = double(k)/steps;
		ON_3dPoint a, b;
		ON_3dVector au, av, bu, bv;
		if (!s.Ev1Der(1, t, a, au, av) || !east.Ev1Der(0, t, b, bu, bv) ||
			a.DistanceTo(b) > seam_tol || (au-bu).Length() > seam_tol ||
			(av-bv).Length() > seam_tol || ON_CrossProduct(au, av).Length() <= seam_tol)
		    return false;
		if (!s.Ev1Der(t, 1, a, au, av) || !north.Ev1Der(t, 0, b, bu, bv) ||
			a.DistanceTo(b) > seam_tol || (au-bu).Length() > seam_tol ||
			(av-bv).Length() > seam_tol || ON_CrossProduct(au, av).Length() <= seam_tol)
		    return false;
	    }
	}
    }
    return true;
}

bool
fit_network(Layout layout)
{
    const bool cube = layout == Layout::ellipsoid;
    const bool smooth = layout == Layout::smooth_torus;
    const int face_count = cube ? 6 : major_tiles * minor_tiles;
    std::map<std::array<int, 3>, int> ids;
    std::vector<on_fit::Patch> patches(face_count);
    std::vector<on_fit::Sample> samples;
    std::vector<ON_3dPoint> points;
    for (int f = 0; f < face_count; ++f) {
	auto &patch = patches[f];
	patch.surface = on_fit::FittingSurface::initNurbs4Corners(order,
		chart_point(layout, f, 0, 0), chart_point(layout, f, 1, 0),
		chart_point(layout, f, 1, 1), chart_point(layout, f, 0, 1));
	for (int i = 0; i < order; ++i) {
	    for (int j = 0; j < order; ++j) {
		auto &row = patch.controls.emplace_back();
		if (cube) {
		    const auto it = ids.emplace(cube_key(f, i, j), static_cast<int>(ids.size()));
		    row.push_back({it.first->second});
		} else {
		    const auto u = periodic_indices(f/minor_tiles, major_tiles, i, smooth);
		    const auto v = periodic_indices(f%minor_tiles, minor_tiles, j, smooth);
		    const int stride = (smooth ? order-2 : degree) * minor_tiles;
		    for (int a : u)
			for (int b : v)
			    row.push_back({a * stride + b, 1.0 / double(u.size() * v.size())});
		}
	    }
	}

	constexpr int grid = 9;
	for (int i = 0; i < grid; ++i) {
	    for (int j = 0; j < grid; ++j) {
		const double u = (i+0.5)/grid, v = (j+0.5)/grid;
		samples.push_back({size_t(f), ON_2dPoint(u, v)});
		points.push_back(chart_point(layout, f, u, v));
	    }
	}
    }

    on_fit::NurbsSolve solver;
    std::vector<ON_NurbsSurface> surfaces;
    if (!solver.assemble(patches, samples) || !solver.solve(points, surfaces) ||
	    surfaces.size() != patches.size() || (smooth && !smooth_joins(surfaces)))
	return false;

    /* Validate separately from the fitting grid, including seams.
     * These limits are for the coarse bicubic charts above, in mm. */
    constexpr int steps = 64;
    double sum = 0.0, worst = 0.0;
    ON_Brep brep;
    for (int f = 0; f < face_count; ++f) {
	if (!brep.NewFace(surfaces[f]))
	    return false;
	for (int i = 0; i <= steps; ++i) {
	    for (int j = 0; j <= steps; ++j) {
		const double u = double(i)/steps, v = double(j)/steps;
		const double error = chart_point(layout, f, u, v).DistanceTo(surfaces[f].PointAt(u, v));
		if (!ON_IsValid(error))
		    return false;
		sum += error * error;
		worst = std::max(worst, error);
	    }
	}
    }
    const double rms = std::sqrt(sum / (face_count * (steps+1) * (steps+1)));
    brep_assembly_result result;
    const bool valid = brep_assemble(brep, seam_tol, &result);
    bu_log("%d patches, C1=%d, RMS %.9g mm, max %.9g mm, naked edges %d\n",
	    face_count, int(smooth), rms, worst, result.remaining_naked_edges);
    bool oriented = false, boundary = true;
    return rms < (cube ? 0.15 : 0.015) && worst < (cube ? 0.5 : 0.03) &&
	valid && result.solid && !result.remaining_naked_edges && !result.nonmanifold_edges &&
	result.merged_edges == 2 * face_count && brep.IsManifold(&oriented, &boundary) &&
	oriented && !boundary && brep.IsValid() && brep.IsSolid() &&
	brep.m_V.Count() - brep.m_E.Count() + brep.m_F.Count() == (cube ? 2 : 0);
}

// Raise one generator of a capped cylinder over just the central
// interval. Its dihedral is about 54 degrees, tapering below the
// 45 degree threshold on each neighboring ring.
bool
test_loft_rails()
{
    constexpr int sectors = 12, bands = 5, middle = bands/2;
    constexpr double step = 0.7, radius = 1.12, budget = 0.16;
    constexpr int base = (bands+1)*sectors;
    enum class Fold { isolated, opposite, persistent };
    std::vector<std::array<int,3>> triangles;
    for (int i = 0; i < sectors; ++i) {
	const int next = (i+1)%sectors;
	for (int j = 0; j < bands; ++j) {
	    const int a = j*sectors+i, b = j*sectors+next;
	    triangles.push_back({a,b,b+sectors});
	    triangles.push_back({a,b+sectors,a+sectors});
	}
	triangles.push_back({base,next,i});
	triangles.push_back({base+1,bands*sectors+i,bands*sectors+next});
    }
    for (auto fold : {Fold::isolated,Fold::opposite,Fold::persistent}) {
	std::vector<ON_3dPoint> points;
	for (int j = 0; j <= bands; ++j) {
	    const bool raised = j == middle || j == middle+1 || fold == Fold::persistent;
	    for (int i = 0; i < sectors; ++i) {
		const double angle = 2*ON_PI*i/sectors;
		const bool ridge = !i || (fold == Fold::opposite && i == sectors/2);
		const double r = raised && ridge ? radius : 1.0;
		points.emplace_back(r*std::cos(angle),r*std::sin(angle),step*j);
	    }
	}
	points.emplace_back(0,0,0);
	points.emplace_back(0,0,step*bands);
	for (auto knots : {brep_anchor_knots::keep,brep_anchor_knots::adaptive}) {
	    ON_Brep b;
	    brep_anchor_result report;
	    const bool ok = brep_fit_anchored(b,points,triangles,budget,45,seam_tol,report,true,knots,true);
	    if (fold == Fold::persistent) {
		if (ok || b.m_F.Count())
		    return false;
		continue;
	    }
	    if (!ok || !b.IsValid() || !b.IsSolid() || report.bound > budget)
		return false;
	    if (fold == Fold::opposite) {
		if (report.lofts != 2 || report.loft_cells != sectors*(bands-1))
		    return false;
		continue;
	    }
	    if (report.lofts != 1 || report.loft_cells != sectors*bands)
		return false;
	    const auto *s = ON_NurbsSurface::Cast(b.m_F[0].SurfaceOf());
	    if (!s || !s->IsClosed(0) || s->SpanCount(1) != bands)
		return false;
	    double v[bands+1];
	    if (!s->GetSpanVector(1,v))
		return false;
	    // Find the rail independently of seam position and grid direction.
	    const double mid = (v[middle]+v[middle+1])/2;
	    const ON_3dPoint center(radius,0,step*(middle+0.5));
	    const double theta = 2*ON_PI/sectors;
	    const double bend = 2*std::atan2(radius-std::cos(theta),std::sin(theta));
	    // An internal knot still contributes to the smoothness
	    // score. A matching signed feature discounts only the bend
	    // of that span. Reversing the fold must make it worse.
	    const auto &lo = points[middle*sectors];
	    const auto &hi = points[(middle+1)*sectors];
	    std::vector<brep_crease> features;
	    brep_seam_score plain, matched, opposite;
	    if (!plain.measure(b,seam_tol,false,false,&features))
		return false;
	    features.push_back({ON_Line(lo,hi),bend});
	    if (!matched.measure(b,seam_tol,false,false,&features))
		return false;
	    features.front().angle = -bend;
	    if (!opposite.measure(b,seam_tol,false,false,&features) ||
		    !(matched.integral < plain.integral && plain.integral < opposite.integral) ||
		    !EQUAL(plain.obtuse_length,matched.obtuse_length))
		return false;
	    bool found = false;
	    for (int k = degree; k < s->KnotCount(0)-degree; ++k) {
		const double u = s->Knot(0,k);
		if (s->PointAt(u,mid).DistanceTo(center) > seam_tol)
		    continue;
		ON_3dVector a,bn;
		if (s->KnotMultiplicity(0,k) != degree ||
			!s->EvNormal(u,mid,a,1) || !s->EvNormal(u,mid,bn,2) ||
			std::abs(a*bn-std::cos(bend)) > seam_tol)
		    return false;
		for (double t : {0.0,0.25,0.75,1.0}) {
		    const auto q = s->PointAt(u,v[middle]+t*(v[middle+1]-v[middle]));
		    if (std::hypot(q.x-radius,q.y) > seam_tol)
			return false;
		}
		found = true;
		break;
	    }
	    if (!found)
		return false;
	}
    }
    return true;
}


// At the maximum crease setting a shallow fold is still smooth,
// but a right angle and an obtuse fold must remain feature edges.
bool
test_right_angle_limit()
{
    const std::vector<std::array<int,3>> triangles = {{0,1,2},{0,2,3},{1,4,5},{1,5,2}};
    constexpr double budget = 0.001;
    for (double run : {1.0,ON_SQRT_EPSILON/2,0.0,-1.0}) {
	const std::vector<ON_3dPoint> points = {ON_3dPoint(0,0,0),ON_3dPoint(1,0,0),
	    ON_3dPoint(1,1,0),ON_3dPoint(0,1,0),ON_3dPoint(1+run,0,1),ON_3dPoint(1+run,1,1)};
	ON_Brep b;
	brep_anchor_result r;
	if (!brep_fit_anchored(b,points,triangles,budget,90,ON_ZERO_TOLERANCE,r,false) ||
		!b.IsValid() || r.bound > budget || r.paired != 2 || r.joints != (run > ON_SQRT_EPSILON ? 1u : 0u))
	    return false;
    }
    return true;
}

/* Split a cubic boundary with de Casteljau. The two fine patches
 * share an edge and the second runs backwards along the coarse side.
 * An off-center split catches accidental assumptions about equal spans. */
bool
test_junction()
{
    constexpr double split = 3.0/8.0;
    using Row = std::vector<on_fit::ControlTerm>;
    std::array<std::array<Row, order>, 2> edges;
    std::array<std::array<double, order>, order> net{};
    for (int i = 0; i < order; ++i)
	net[i][i] = 1.0;
    for (int level = 0; level < order; ++level) {
	for (int j = 0; j < order; ++j) {
	    const int id = degree*order+j;
	    if (j <= level)
		edges[0][level].push_back({id, net[0][j]});
	    if (j >= degree-level)
		edges[1][level].push_back({id, net[degree-level][j]});
	}
	for (int i = 0; i < degree-level; ++i)
	    for (int j = 0; j < order; ++j)
		net[i][j] += split * (net[i+1][j] - net[i][j]);
    }

    std::vector<on_fit::Patch> patches(3);
    std::vector<on_fit::Sample> samples;
    std::vector<ON_3dPoint> points;
    int next = 0;
    for (size_t f = 0; f < patches.size(); ++f) {
	auto target = [=](double u, double v) {
	    const double x = f == 0 ? u : (f == 1 ? 1+u : 2-u);
	    const double y = f == 0 ? v : (f == 1 ? split*v : 1-(1-split)*v);
	    return ON_3dPoint(x, y, x*y + y*y*y);
	};
	auto &patch = patches[f];
	patch.surface = on_fit::FittingSurface::initNurbs4Corners(order,
		target(0, 0), target(1, 0), target(1, 1), target(0, 1));
	for (int i = 0; i < order; ++i) {
	    for (int j = 0; j < order; ++j) {
		if ((f == 1 && i == 0) || (f == 2 && i == degree))
		    patch.controls.push_back(edges[f-1][j]);
		else if (f == 2 && j == degree)
		    patch.controls.push_back(patches[1].controls[(degree-i)*order+degree]);
		else
		    patch.controls.push_back({{next++}});
	    }
	}
	constexpr int grid = 6;
	for (int i = 0; i < grid; ++i) {
	    for (int j = 0; j < grid; ++j) {
		const double u = (i+0.5)/grid, v = (j+0.5)/grid;
		samples.push_back({f, ON_2dPoint(u, v)});
		points.push_back(target(u, v));
	    }
	}
    }
    on_fit::NurbsSolve solver;
    std::vector<ON_NurbsSurface> surfaces;
    std::vector<double> errors;
    if (!solver.assemble(patches, samples) || !solver.solve(points, surfaces, &errors) ||
	    *std::max_element(errors.begin(), errors.end()) > seam_tol)
	return false;
    constexpr int steps = 64;
    for (int i = 0; i <= steps; ++i) {
	const double t = double(i)/steps;
	if (surfaces[0].PointAt(1, split*t).DistanceTo(surfaces[1].PointAt(0, t)) > seam_tol ||
		surfaces[0].PointAt(1, 1-(1-split)*t).DistanceTo(surfaces[2].PointAt(1, t)) > seam_tol ||
		surfaces[1].PointAt(t, 1).DistanceTo(surfaces[2].PointAt(1-t, 1)) > seam_tol)
	    return false;
    }
    /* In CCW order the two short sides run against the long one.
     * The second short side is the east side of a rotated chart. */
    std::vector<brep_patch> layout(surfaces.size());
    for (size_t i = 0; i < surfaces.size(); ++i)
	layout[i].surface = &surfaces[i];
    layout[0].sides[1] = {{0, split}, {1, 1.0}};
    layout[1].sides[3] = {{0, 1.0, true}};
    layout[2].sides[1] = {{1, 1.0, true}};
    layout[1].sides[2] = {{2, 1.0}};
    layout[2].sides[2] = {{2, 1.0, true}};
    brep_assembly_result report;
    ON_Brep sheet;
    bool oriented = false, boundary = false;
    if (!brep_assemble_patches(sheet, layout, seam_tol, &report) ||
	    !sheet.IsValid() || !sheet.IsManifold(&oriented, &boundary) ||
	    !oriented || !boundary || report.solid || report.merged_edges != 3 ||
	    report.remaining_naked_edges != 7 || sheet.m_V.Count() != 8 ||
	    sheet.m_T.Count() != 13 || sheet.m_F.Count() != 3) {
	bu_log("Junction assembly error %d %s\n", int(report.error), report.validation_log.c_str());
	return false;
    }
    layout[0].sides[1][0].reversed = true;
    if (brep_assemble_patches(sheet, layout, seam_tol, &report) ||
	    report.error != BREP_ASSEMBLY_ARC_MISMATCH || sheet.m_T.Count() != 13)
	return false;
    layout[0].sides[1][0].reversed = false;
    layout[0].sides[1][0].end = 0.5;
    if (brep_assemble_patches(sheet, layout, seam_tol, &report) ||
	    report.error != BREP_ASSEMBLY_ARC_MISMATCH)
	return false;
    layout[0].sides[1].pop_back();
    if (brep_assemble_patches(sheet, layout, seam_tol, &report) ||
	    report.error != BREP_ASSEMBLY_INVALID_LAYOUT)
	return false;
    patches[1].controls.front().front().coefficient = 0.5;
    return !solver.assemble(patches, samples);
}


/* Two patches cover the lid. The long top edges of the front and
 * back faces need matching trim splits, in opposite directions.
 * Adjacent planes share only their boundary, leaving the crease exact. */
bool
test_sharp_box()
{
    enum Edge {
	ab, bc, cd, da, ae, bf, cg, dh, ei, i_to_f, fg, gj, jh, he, ij
    };
    const ON_3dPoint a(0, 0, 0), b(4, 0, 0), c(4, 1, 0), d(0, 1, 0);
    const ON_3dPoint e(0, 0, 1), f(4, 0, 1), g(4, 1, 1), h(0, 1, 1);
    const ON_3dPoint i(1, 0, 1), j(1, 1, 1);
    using Side = std::vector<brep_patch_arc>;
    std::vector<ON_NurbsSurface> surfaces;
    std::vector<brep_patch> layout;
    auto face = [&](ON_3dPoint p, ON_3dPoint q, ON_3dPoint r, ON_3dPoint s,
	    Side south, Side east, Side north, Side west) {
	surfaces.push_back(on_fit::FittingSurface::initNurbs4Corners(order, p, q, r, s));
	layout.push_back({nullptr, {south, east, north, west}});
    };
    auto edge = [](int id, bool reverse = false) { return Side{{id, 1.0, reverse}}; };
    face(a, d, c, b, edge(da, true), edge(cd, true), edge(bc, true), edge(ab, true));
    face(a, b, f, e, edge(ab), edge(bf), {{i_to_f, 0.75, true}, {ei, 1.0, true}}, edge(ae, true));
    face(b, c, g, f, edge(bc), edge(cg), edge(fg, true), edge(bf, true));
    face(c, d, h, g, edge(cd), edge(dh), {{jh, 0.25, true}, {gj, 1.0, true}}, edge(cg, true));
    face(d, a, e, h, edge(da), edge(ae), edge(he, true), edge(dh, true));
    face(e, i, j, h, edge(ei), edge(ij), edge(jh), edge(he));
    face(i, f, g, j, edge(i_to_f), edge(fg), edge(gj), edge(ij, true));
    for (size_t k = 0; k < surfaces.size(); ++k)
	layout[k].surface = &surfaces[k];

    ON_Brep box;
    brep_assembly_result result;
    bool oriented = false, boundary = true;
    if (!brep_assemble_patches(box, layout, seam_tol, &result) || !result.solid ||
	    result.remaining_naked_edges || !box.IsValid() || !box.IsManifold(&oriented, &boundary) ||
	    !oriented || boundary || box.m_F.Count() != 7 || box.m_E.Count() != 15 || box.m_V.Count() != 10)
	return false;
    for (int k = 0; k < box.m_E.Count(); ++k)
	if (!box.m_E[k].IsLinear(seam_tol))
	    return false;
    return true;
}

bool
test_patch()
{
    on_fit::NurbsDataSurface data;
    const ON_3dPoint origin(-12, -25, -5);
    const ON_3dVector u(2, 0, 1), v(0, 1, 0);
    const ON_3dVector normal = ON_CrossProduct(v, u);
    constexpr int steps = 8;
    for (int i = 0; i <= steps; ++i) {
	const ON_3dPoint p = origin + u*(double(i)/steps);
	data.boundary.emplace_back(p);
	for (int j = 0; j <= steps; ++j)
	    data.interior.emplace_back(p + v*(double(j)/steps));
    }

    on_fit::FittingSurface fit(order, &data, normal);
    auto matches = [&](const on_fit::vector_vec3d &points, const std::vector<ON_2dPoint> &params) {
	if (params.size() != points.size())
	    return false;
	for (size_t k = 0; k < points.size(); ++k) {
	    const auto &uv = params[k];
	    if (fit.m_nurbs.PointAt(uv.x, uv.y).DistanceTo(ON_3dPoint(points[k])) > seam_tol)
		return false;
	}
	return true;
    };
    if (!fit.m_nurbs.IsValid() || fit.m_nurbs.NormalAt(0.5, 0.5)*normal <= 0.0)
	return false;
    if (!matches(data.interior, data.interior_param))
	return false;
    if (fit.refine(2) || !fit.refine(0) || !fit.refine(1) ||
	    fit.m_nurbs.CVCount(0) != order+1 || fit.m_nurbs.CVCount(1) != order+1 ||
	    !fit.assemble() || fit.solve(0.0) || !fit.solve(0.5) || fit.solve() ||
	    !fit.assemble() || !fit.solve() || !matches(data.boundary, data.boundary_param))
	return false;
    /* Displace the interior along the normal by a biquadratic
     * bump. Drop the PCA hints to exercise projection from scratch. */
    for (size_t k = 0; k < data.interior.size(); ++k) {
	const auto &uv = data.interior_param[k];
	data.interior[k] += normal*(uv.x*(1-uv.x)*uv.y*(1-uv.y));
    }
    data.interior_param.clear();
    if (!fit.assemble() || !fit.solve())
	return false;
    if (!matches(data.interior, data.interior_param))
	return false;
    data.interior_weight.push_back(1.0);
    if (fit.assemble() || fit.solve())
	return false;
    data.interior = data.boundary;
    return !on_fit::FittingSurface::initNurbsPCABoundingBox(order, &data).IsValid();
}

bool
test_rational()
{
    ON_NurbsSurface source = on_fit::FittingSurface::initNurbs4Corners(order,
	    ON_3dPoint(0, 0, 0), ON_3dPoint(1, 0, 0), ON_3dPoint(1, 1, 0), ON_3dPoint(0, 1, 0));
    if (!source.MakeRational() || !source.SetCV(1, 1, ON_4dPoint(1, 1, 2, 3)) ||
	    !source.InsertKnot(0, 0.4, 1) || !source.SetDomain(1, -2, 3))
	return false;
    std::vector<on_fit::Sample> samples;
    std::vector<ON_3dPoint> points;
    constexpr int steps = 10;
    for (int i = 0; i <= steps; ++i) {
	for (int j = 0; j <= steps; ++j) {
	    const double u = double(i)/steps, v = source.Domain(1).ParameterAt(double(j)/steps);
	    samples.push_back({0, ON_2dPoint(u, v), 1+u});
	    points.push_back(source.PointAt(u, v));
	}
    }
    on_fit::NurbsSolve solver;
    std::vector<ON_NurbsSurface> surfaces;
    std::vector<double> errors;
    const on_fit::Patch patch{source, {}};

    /* Freeze the boundary while recovering displaced rational
     * interior CVs. Boundary samples contribute constant residuals. */
    on_fit::Patch pinned = patch;
    int variable = 0;
    for (int i = 0; i < source.CVCount(0); ++i) {
	for (int j = 0; j < source.CVCount(1); ++j) {
	    auto &row = pinned.controls.emplace_back();
	    if (i && j && i+1 < source.CVCount(0) && j+1 < source.CVCount(1)) {
		row.push_back({variable++});
		if (!pinned.surface.SetCV(i, j, ON_4dPoint(0, 0, 0, source.Weight(i, j))))
		    return false;
	    }
	}
    }
    const double displacement = 2.0;
    points.front().z += displacement;
    if (!solver.assemble({pinned}, samples) || !solver.solve(points, surfaces, &errors) ||
	    !NEAR_EQUAL(errors.front(), displacement, seam_tol) ||
	    *std::max_element(errors.begin()+1, errors.end()) > seam_tol)
	return false;
    points.front().z -= displacement;
    if (!solver.assemble({patch}, samples))
	return false;
    for (int pass = 0; pass < 2; ++pass) {
	if (!solver.solve(points, surfaces, &errors) || surfaces.size() != 1 ||
		errors.size() != points.size() || *std::max_element(errors.begin(), errors.end()) > seam_tol ||
		!EQUAL(surfaces.front().Weight(1, 1), source.Weight(1, 1)))
	    return false;
	for (auto &point : points)
	    point.z += 1.0;
    }
    if (solver.solve({}, surfaces, &errors) || surfaces.size() != 1 || errors.size() != points.size())
	return false;
    samples.front().weight = 0.0;
    if (solver.assemble({patch}, samples) || solver.solve(points, surfaces))
	return false;
    const auto repeated = samples.back();
    std::fill(samples.begin(), samples.end(), repeated);
    return !solver.assemble({patch}, samples);
}

bool
test_triangle_seed()
{
    // A very thin triangle with the apex on a smooth arc.
    // Two sides have opposite tangents there, so a single patch at the
    // apex cannot have a regular Jacobian.
    using Point = ON_3dPoint;
    const double height = 0.002;
    const std::array<Point,3> tri = {Point(0,0,0),Point(2,0,0),Point(1,height,0)};
    std::array<std::array<Point,order>,6> rim;
    for (int side = 0; side < 3; ++side) {
	const Point &a = tri[side], &b = tri[(side+1)%3];
	for (int h = 0; h < 2; ++h) {
	    for (int i = 0; i < order; ++i)
		rim[2*side+h][i] = a+(b-a)*((h+double(i)/degree)/2);
	}
    }
    std::vector<on_fit::TrianglePatch> patches;
    if (!on_fit::seed_triangle(tri,rim,height,patches) || patches.size() != 3)
	return false;

    // The curved boundary is the parabola y = height*x*(2-x).
    for (int h = 2; h < 6; ++h) {
	for (int i = 0; i < order; ++i) {
	    Point &p = rim[h][i];
	    const double t = double(i)/degree;
	    const double width = rim[h][0].x-rim[h][degree].x;
	    p.y = height*(p.x*(2-p.x)+width*width*t*(1-t)/(degree-1));
	}
    }
    if (!on_fit::seed_triangle(tri,rim,height,patches) || patches.size() != 9)
	return false;
    int exterior = 0;
    for (const auto &tile : patches) {
	if (tile.bound > height || !on_fit::bicubic_regular(tile.surface,ON_3dVector::ZAxis))
	    return false;
	if (tile.corners[0] >= 6)
	    continue;
	++exterior;
	for (int j = 0; j < order; ++j) {
	    Point p;
	    if (!tile.surface.GetCV(j,0,p) ||
		    p.DistanceTo(rim[tile.corners[0]][j]) > seam_tol)
		return false;
	}
    }
    if (exterior != 6 || on_fit::seed_triangle(tri,rim,height/8,patches))
	return false;
    // Exercise subtraction of world coordinates in a different plane.
    const Point origin(1024,-4096,256);
    auto relocate = [&](const Point &p) {
	return origin+ON_3dVector(p.z,p.x,p.y);
    };
    auto shifted = tri;
    for (auto &p : shifted)
	p = relocate(p);
    auto boundary = rim;
    for (auto &side : boundary)
	for (auto &p : side)
	    p = relocate(p);
    if (!on_fit::seed_triangle(shifted,boundary,height,patches) || patches.size() != 9)
	return false;

    rim[2][1].y = -height;
    if (on_fit::seed_triangle(tri,rim,2*height,patches))
	return false;
    rim[0][0].x += height;
    return !on_fit::seed_triangle(tri,rim,2*height,patches) && patches.size() == 9;
}

bool
test_disk_seed()
{
    using Point = ON_3dPoint;
    using Face = std::array<int,3>;
    // A planar rim with a displaced interior vertex. Looking at the
    // boundary alone would miss the entire deviation.
    const double rise = 0.01;
    std::vector<Point> p{Point(0,0,0),Point(2,0,0),Point(2,2,0),Point(0,2,0),Point(1,1,rise)};
    std::vector<Face> faces{{0,1,4},{1,2,4},{2,3,4},{3,0,4}};
    const size_t n = faces.size();
    std::vector<std::array<Point,order>> rim(2*n);
    for (size_t i = 0; i < n; ++i) {
	const auto side = p[(i+1)%n]-p[i];
	for (int j = 0; j < order; ++j) {
	    const double t = double(j)/degree;
	    rim[2*i][j] = p[i]+side*(t/2);
	    rim[2*i+1][j] = p[i]+side*((1+t)/2);
	}
    }
    rim.front()[1].z = rise/2;
    std::vector<ON_NurbsSurface> out;
    double bound = 0.0;
    const double limit = 2*rise;
    if (!on_fit::seed_disk(p,faces,rim,limit,out,bound) || out.size() != n ||
	    bound < rise || bound > limit)
	return false;
    for (size_t i = 0; i < n; ++i) {
	for (int j = 0; j < order; ++j) {
	    Point a,b;
	    if (!out[i].GetCV(j,0,a) || !out[(i+1)%n].GetCV(0,degree-j,b) ||
		    a.DistanceTo(rim[2*i][j]) > seam_tol ||
		    b.DistanceTo(rim[2*i+1][j]) > seam_tol)
		return false;
	}
    }
    const double saved = bound;
    if (on_fit::seed_disk(p,faces,rim,rise/2,out,bound))
	return false;
    p.back().x = -1;
    if (on_fit::seed_disk(p,faces,rim,limit,out,bound))
	return false;
    p.back().x = 1;
    std::swap(faces[0][0],faces[0][1]);
    if (on_fit::seed_disk(p,faces,rim,limit,out,bound))
	return false;
    std::swap(faces[0][0],faces[0][1]);
    auto invalid = faces;
    invalid.front()[0] = int(p.size());
    if (on_fit::seed_disk(p,invalid,rim,limit,out,bound))
	return false;
    faces.pop_back();
    return !on_fit::seed_disk(p,faces,rim,limit,out,bound) &&
	out.size() == n && EQUAL(saved,bound);
}

bool
test_chart_subdivisions()
{
    // Three cells share two transverse edges. A split on one end
    // travels to the far end without forcing the longitudinal sides.
    std::vector<std::array<int,4>> cells{{0,1,2,3},{4,5,6,1},{7,8,9,5}};
    std::vector<bool> split(10);
    split[3] = true;
    if (!on_fit::chart_subdivisions(cells,split))
	return false;
    const std::vector<bool> expected{false,true,false,true,false,true,false,false,true,false};
    if (split != expected)
	return false;

    // Close the strip into a cycle. The same propagation must terminate.
    cells.back()[1] = 3;
    split.assign(10,false);
    split[5] = true;
    if (!on_fit::chart_subdivisions(cells,split) || !split[1] || !split[3] ||
	    std::count(split.begin(),split.end(),true) != 3)
	return false;
    const auto saved = split;
    cells.push_back({1,0,2,4});
    return !on_fit::chart_subdivisions(cells,split) && split == saved;
}

void
divide_side(const std::array<ON_3dPoint,4> &p,
	std::array<std::vector<std::array<ON_3dPoint,order>>,4> &sides, size_t k, size_t count)
{
    sides[k].resize(count);
    for (size_t i = 0; i < count; ++i)
	for (int j = 0; j < order; ++j)
	    sides[k][i][j] = p[k]+(p[(k+1)%4]-p[k])*((i+double(j)/degree)/count);
}

bool
test_transition_grid()
{
    // All subsets of the twelve required sides on a 2 by 2 grid.
    // The four internal edges are shared by consecutive cells.
    const std::vector<std::array<int,4>> cells{{0,8,11,7},{1,2,9,8},{9,3,4,10},{11,10,5,6}};
    constexpr int edge_count = 12;
    auto count = [&](const std::vector<bool> &mask) {
	int total = 0;
	for (const auto &cell : cells) {
	    int n = 0;
	    for (int e : cell)
		n += mask[e] ? 1 : 0;
	    if (n%2)
		return -1;
	    if (n == 2 && mask[cell[0]] != mask[cell[2]])
		total += 3;
	    else
		total += (1+int(mask[cell[0]]))*(1+int(mask[cell[1]]));
	}
	return total;
    };
    for (int bits = 0; bits < (1<<edge_count); ++bits) {
	std::vector<bool> required(edge_count);
	for (int e = 0; e < edge_count; ++e)
	    required[e] = (bits & (1<<e)) != 0;
	auto straight = required, routed = required;
	if (!on_fit::chart_subdivisions(cells,straight) ||
		!on_fit::chart_transitions(cells,routed))
	    return false;
	for (int e = 0; e < edge_count; ++e)
	    if (required[e] && !routed[e])
		return false;
	const int n = count(routed);
	if (n < 0 || n > count(straight))
	    return false;
    }
    return true;
}

bool
test_transitions()
{
    // A request at one end of a strip can turn to the open side.
    const std::vector<std::array<int,4>> strip{{0,1,2,3},{4,5,6,1},{7,8,9,5}};
    std::vector<bool> split(10);
    split[3] = true;
    if (!on_fit::chart_transitions(strip,split) || !split[3] || split[1] ||
	    std::count(split.begin(),split.end(),true) != 2)
	return false;
    const auto saved = split;
    if (on_fit::chart_transitions({{0,0,1,2}},split) || split != saved)
	return false;

    using Point = ON_3dPoint;
    const std::array<Point,4> p{Point(0,0,0),Point(2,0,0),Point(2,2,0),Point(0,2,0)};
    const double limit = 0.01;
    for (int start = 0; start < 4; ++start) {
	std::array<std::vector<std::array<Point,order>>,4> sides;
	for (int i = 0; i < 4; ++i)
	    divide_side(p,sides,i,(i == start || i == (start+1)%4) ? 2 : 1);
	// Give one shared half-edge a nonzero departure from its chord.
	sides[start][0][1].z = limit/2;
	std::vector<on_fit::ChartPatch> patches;
	if (!on_fit::seed_quad(p,sides,limit,patches) || patches.size() != 3)
	    return false;
	for (int k = 0; k < 3; ++k) {
	    const auto &tile = patches[k];
	    const auto &next = patches[(k+1)%3];
	    const int v = (start+k)%4;
	    if (tile.corners[0] != v || tile.corners[1] != next.corners[3] ||
		    tile.corners[2] != 8 || tile.bound > limit ||
		    !on_fit::bicubic_regular(tile.surface,ON_3dVector::ZAxis))
		return false;
	    for (int j = 0; j < order; ++j) {
		Point a,b;
		if (!tile.surface.GetCV(j,0,a) || a.DistanceTo(sides[v].front()[j]) > seam_tol ||
			!tile.surface.GetCV(0,j,a) ||
			a.DistanceTo(sides[(v+3)%4].back()[degree-j]) > seam_tol ||
			!tile.surface.GetCV(degree,j,a) || !next.surface.GetCV(j,degree,b) ||
			a.DistanceTo(b) > seam_tol)
		    return false;
	    }
	}
	if (on_fit::seed_quad(p,sides,limit/4,patches) || patches.size() != 3)
	    return false;
    }
    // With the split corner on the diagonal the three local height
    // bounds stay inside a budget below twice the uniform-grid warp.
    const double rise = 0.04;
    auto saddle = p;
    saddle[1].z = saddle[3].z = rise;
    std::array<std::vector<std::array<Point,order>>,4> rim;
    for (int k = 0; k < 4; ++k)
	divide_side(saddle,rim,k,k == 1 || k == 2 ? 2 : 1);
    std::vector<on_fit::ChartPatch> out;
    return on_fit::seed_quad(saddle,rim,0.75*rise,out) && out.size() == 3 &&
	!on_fit::seed_quad(saddle,rim,rise/3,out);
}

bool
test_quad_seed()
{
    using Point = ON_3dPoint;
    // A saddle has a known error at the crossing of the diagonals.
    const double rise = 0.04;
    const std::array<Point,4> p{Point(0,0,0),Point(1,0,rise),Point(1,1,0),Point(0,1,rise)};
    std::array<std::vector<std::array<Point,order>>,4> sides;
    std::vector<on_fit::ChartPatch> out;
    for (size_t k = 0; k < sides.size(); ++k)
	divide_side(p,sides,k,1);
    if (!on_fit::seed_quad(p,sides,rise,out) || out.size() != 1 ||
	    out[0].bound < rise/2 || out[0].bound > rise/2+seam_tol ||
	    on_fit::seed_quad(p,sides,rise/3,out))
	return false;
    divide_side(p,sides,0,2);
    if (on_fit::seed_quad(p,sides,rise,out) || out.size() != 1)
	return false;
    divide_side(p,sides,2,2);
    if (!on_fit::seed_quad(p,sides,rise,out) || out.size() != 2)
	return false;
    divide_side(p,sides,1,2);
    divide_side(p,sides,3,2);
    sides[2][0][1].z += rise/4;
    if (!on_fit::seed_quad(p,sides,rise,out) || out.size() != 4 ||
	    !(out[3].bound > out[0].bound))
	return false;
    for (int k = 0; k < order; ++k) {
	Point a,b;
	if (!out[3].surface.GetCV(degree-k,degree,a) ||
		a.DistanceTo(sides[2][0][k]) > seam_tol ||
		!out[2].surface.GetCV(degree,k,a) || !out[3].surface.GetCV(0,k,b) ||
		a.DistanceTo(b) > seam_tol)
	    return false;
    }
    sides[1][0][0].x += rise;
    return !on_fit::seed_quad(p,sides,rise,out) && out.size() == 4;
}

bool
test_vertex_smoothing()
{
    using Point = ON_3dPoint;
    using Patch = on_fit::ChartPatch;
    using Face = std::array<Point,3>;
    // A planar four-cell fan has a badly displaced, raised center.
    // The local mean projects to the origin without moving the border.
    const Point origin(0,0,0);
    const double rise = 0.01;
    const Point center(0.625,0.125,rise);
    const std::array<Point,4> spoke{Point(1,0,0),Point(0,1,0),Point(-1,0,0),Point(0,-1,0)};
    std::vector<Face> support;
    std::vector<Patch> ring;
    for (int i = 0; i < 4; ++i) {
	const int j = (i+1)%4;
	support.push_back({origin,spoke[i],spoke[j]});
	auto opposite = spoke[i]+(spoke[j]-origin);
	auto surface = on_fit::FittingSurface::initNurbs4Corners(order,center,spoke[i],opposite,spoke[j]);
	ring.push_back({surface,rise,{0,i+1,i+5,j+1}});
    }
    auto saved = ring;
    const double limit = 3*rise;
    if (on_fit::smooth_chart_vertex(0,support,rise,ring) ||
	    on_fit::smooth_chart_vertex(1,support,limit,ring))
	return false;
    auto curved = ring;
    Point cv;
    if (!curved.front().surface.GetCV(0,1,cv))
	return false;
    cv.z += rise;
    if (!curved.front().surface.SetCV(0,1,cv) || !curved[1].surface.SetCV(1,0,cv) ||
	    on_fit::smooth_chart_vertex(0,support,limit,curved))
	return false;
    auto stacked = support;
    for (auto f : support) {
	for (auto &p : f)
	    p.z += rise;
	stacked.push_back(f);
    }
    if (on_fit::smooth_chart_vertex(0,stacked,limit,ring) ||
	    ring.front().surface.PointAt(0,0).DistanceTo(center) > seam_tol)
	return false;
    if (!on_fit::smooth_chart_vertex(0,support,limit,ring))
	return false;
    for (size_t i = 0; i < ring.size(); ++i) {
	const auto &s = ring[i].surface;
	if (ring[i].bound > limit || s.PointAt(0,0).DistanceTo(origin) > seam_tol ||
		!on_fit::bicubic_regular(s,ON_3dVector::ZAxis))
	    return false;
	for (int j = 0; j < order; ++j) {
	    Point a,b;
	    if (!s.GetCV(degree,j,a) || !saved[i].surface.GetCV(degree,j,b) ||
		    a.DistanceTo(b) > seam_tol || !s.GetCV(j,degree,a) ||
		    !saved[i].surface.GetCV(j,degree,b) || a.DistanceTo(b) > seam_tol ||
		    !s.GetCV(0,j,a) || !ring[(i+1)%ring.size()].surface.GetCV(j,0,b) ||
		    a.DistanceTo(b) > seam_tol)
		return false;
	}
    }
    return !on_fit::smooth_chart_vertex(0,support,limit,ring);
}

bool
test_region()
{
    // Split a single curved patch on unequal intervals. Its boundaries
    // require cubic degree, but neither inserted break is necessary.
    ON_NurbsSurface s(3,false,order,order,order,order);
    if (!s.MakeClampedUniformKnotVector(0,1) || !s.MakeClampedUniformKnotVector(1,1))
	return false;
    for (int i = 0; i < order; ++i) {
	for (int j = 0; j < order; ++j) {
	    const double z = (i == 1 ? 0.25 : 0.0)+(j == 2 ? 0.5 : 0.0);
	    if (!s.SetCV(i,j,ON_3dPoint(double(i)/degree,double(j)/degree,z)))
		return false;
	}
    }
    if (!s.InsertKnot(0,0.25,degree) || !s.InsertKnot(1,0.625,degree))
	return false;
    std::vector<double> bounds(4,0.0);
    double bound = 0;
    ON_NurbsSurface out;
    if (!on_fit::reduce_bicubic_region(s,bounds,seam_tol,out,bound) ||
	    out.CVCount(0) != order || out.CVCount(1) != order || bound > seam_tol)
	return false;

    const double tolerance = 0.01;
    ON_3dPoint p;
    if (!s.GetCV(1,1,p) || !s.SetCV(1,1,p+ON_3dVector(0,0,tolerance/2)) ||
	    !on_fit::reduce_bicubic_region(s,bounds,tolerance,out,bound) ||
	    !(bound > 0.0 && bound <= tolerance))
	return false;
    const double saved = bound;
    bounds.front() = tolerance;
    if (on_fit::reduce_bicubic_region(s,bounds,tolerance,out,bound) ||
	    !EQUAL(saved,bound) || on_fit::reduce_bicubic_region(s,{},tolerance,out,bound))
	return false;

    // A straight crease requires a break even when the polynomial degree
    // can be reduced on both sides.
    auto plane = on_fit::FittingSurface::initNurbs4Corners(order,ON_3dPoint(0,0,0),
	    ON_3dPoint(2,0,0),ON_3dPoint(2,1,0),ON_3dPoint(0,1,0));
    if (!plane.InsertKnot(0,0.5,degree))
	return false;
    for (int i = degree+1; i < 2*degree+1; ++i) {
	for (int j = 0; j < order; ++j) {
	    if (!plane.GetCV(i,j,p))
		return false;
	    p.z = p.x-1;
	    if (!plane.SetCV(i,j,p))
		return false;
	}
    }
    if (!on_fit::reduce_bicubic_region(plane,{0,0},seam_tol,out,bound) ||
	    out.Degree(0) != 1 || out.Degree(1) != 1 || out.SpanCount(0) != 2 ||
	    out.PointAt(0.75,0.5).DistanceTo(ON_3dPoint(1.5,0.5,0.5)) > seam_tol)
	return false;

    // Matching first differences but different second differences at
    // the join permit exactly one of the three knot copies to go.
    constexpr double profile[] = {0,0,0,1,2,5,8};
    for (int i = 0; i < plane.CVCount(0); ++i) {
	for (int j = 0; j < plane.CVCount(1); ++j) {
	    if (!plane.GetCV(i,j,p))
		return false;
	    p.z = profile[i];
	    if (!plane.SetCV(i,j,p))
		return false;
	}
    }
    return on_fit::reduce_bicubic_region(plane,{0,0},seam_tol,out,bound) &&
	out.Degree(0) == degree && out.CVCount(0) == 2*degree &&
	out.Degree(1) == 1 && bound <= seam_tol;
}

bool
test_trimmed_quadratic()
{
    // A saddle clipped by parabolic arcs. The source parameterization
    // has y = v + u^2/4 and z = x^2 + xy, so all coordinates are cubic.
    ON_NurbsSurface s(3,false,order,order,order,order);
    if (!s.MakeClampedUniformKnotVector(0,1) || !s.MakeClampedUniformKnotVector(1,1))
	return false;
    for (int i = 0; i < order; ++i) {
	for (int j = 0; j < order; ++j) {
	    const double u = double(i)/degree, v = double(j)/degree;
	    const double square = double(i*(i-1))/(degree*(degree-1));
	    const double z = square+u*v+(i == degree ? 0.25 : 0.0);
	    if (!s.SetCV(i,j,ON_3dPoint(u,v+square/4,z)))
		return false;
	}
    }
    if (!s.InsertKnot(0,0.4,degree) || !s.InsertKnot(1,0.5,degree))
	return false;
    const auto axis = ON_3dVector::ZAxis;
    on_fit::TrimmedRegion fit;
    std::vector<double> prior(4,0.0);
    if (!on_fit::fit_trimmed_quadratic(s,prior,axis,seam_tol,seam_tol,fit) ||
	    fit.trims.size() != 8 || fit.surface.SpanCount(0)*fit.surface.SpanCount(1) != 1)
	return false;
    for (int i = 0; i <= degree; ++i) {
	const double t = double(i)/degree;
	const auto uv = fit.trims.front().PointAt(t);
	if (fit.surface.PointAt(uv.x,uv.y).DistanceTo(s.PointAt(0.4*t,0)) > seam_tol)
	    return false;
    }
    const double limit = 0.01;
    ON_3dPoint p;
    if (!s.GetCV(1,1,p) || !s.SetCV(1,1,p+ON_3dVector(0,0,limit/2)) ||
	    !on_fit::fit_trimmed_quadratic(s,prior,axis,limit,seam_tol,fit) ||
	    !(fit.bound > seam_tol && fit.bound <= limit))
	return false;
    const double saved = fit.bound;
    prior[0] = limit;
    if (on_fit::fit_trimmed_quadratic(s,prior,axis,limit,seam_tol,fit))
	return false;
    prior[0] = 0.0;
    // An incompatible shared boundary must reject even with interior slack.
    return !on_fit::fit_trimmed_quadratic(s,prior,-axis,limit,seam_tol,fit) &&
	s.GetCV(1,0,p) && s.SetCV(1,0,p+ON_3dVector(0,0,limit/2)) &&
	!on_fit::fit_trimmed_quadratic(s,prior,axis,limit,seam_tol,fit) &&
	EQUAL(saved,fit.bound);
}

bool
test_trimmed_strip()
{
    // Two planar quads with a notch lead into a warped bilinear
    // panel. Their first and last rulings are not parallel.
    const ON_3dPoint bottom[] = {ON_3dPoint(0,0,0),ON_3dPoint(1,-0.1,0),ON_3dPoint(2,0,0),ON_3dPoint(3,0,0.25)};
    const ON_3dPoint top[] = {ON_3dPoint(0,1,0),ON_3dPoint(1,0.9,0),ON_3dPoint(2.25,1,0),ON_3dPoint(3,1,0.75)};
    ON_NurbsSurface s(3,false,2,2,4,2);
    if (!s.MakeClampedUniformKnotVector(0,1) || !s.MakeClampedUniformKnotVector(1,1))
	return false;
    for (int i = 0; i < 4; ++i)
	if (!s.SetCV(i,0,bottom[i]) || !s.SetCV(i,1,top[i]))
	    return false;
    on_fit::TrimmedRegion fit;
    for (int d : {0,1}) {
	if (d && !s.Transpose())
	    return false;
	if (!on_fit::fit_trimmed_strip(s,0,seam_tol,seam_tol,fit) ||
		fit.surface.SpanCount(d) != 2 || fit.trims.size() != 8)
	    return false;
	for (size_t i = 0; i < fit.trims.size(); ++i) {
	    const auto &c = fit.trims[i];
	    if (c.PointAtEnd().DistanceTo(fit.trims[(i+1)%fit.trims.size()].PointAtStart()) > seam_tol)
		return false;
	}
	const auto &arc = fit.trims[d ? 7 : 0];
	const auto uv = arc.PointAt(arc.Domain().Mid());
	const auto point = fit.surface.PointAt(uv.x,uv.y);
	const auto e = bottom[1]-bottom[0];
	if (ON_CrossProduct(point-bottom[0],e).Length() > seam_tol)
	    return false;
    }
    // Keep a genuine curved spline on the unmerged panel. A slight
    // interior perturbation in the planar run must use the budget.
    auto curved = s;
    if (!curved.Transpose() || !curved.IncreaseDegree(0,degree) ||
	    !curved.IncreaseDegree(1,degree))
	return false;
    ON_3dPoint pt;
    const double lift = 0.001;
    if (!curved.GetCV(7,degree,pt) || !curved.SetCV(7,degree,pt+ON_3dVector(0,0,0.1)) ||
	    !curved.GetCV(1,1,pt) || !curved.SetCV(1,1,pt+ON_3dVector(0,0,lift)) ||
	    on_fit::fit_trimmed_strip(curved,0,seam_tol,seam_tol,fit) ||
	    !on_fit::fit_trimmed_strip(curved,0,2*lift,seam_tol,fit) ||
	    !(fit.bound >= lift && fit.bound <= 2*lift))
	return false;
    const auto &rail = fit.trims[4];
    const auto middle = rail.PointAt(rail.Domain().Mid());
    if (fit.surface.PointAt(middle.x,middle.y).DistanceTo(curved.PointAt(2.5,1)) > seam_tol)
	return false;
    return !on_fit::fit_trimmed_strip(s,seam_tol,seam_tol,seam_tol,fit) &&
	s.SetCV(0,1,ON_3dPoint(1,-0.1,0.1)) &&
	!on_fit::fit_trimmed_strip(s,0,seam_tol,seam_tol,fit);
}

bool
test_adaptive_graph()
{
    // The input grid contains two real curvature changes and two
    // redundant lines. Its interior knots are deliberately nonuniform.
    ON_NurbsSurface s(3,false,order,order,order,order);
    if (!s.MakeClampedUniformKnotVector(0,1) || !s.MakeClampedUniformKnotVector(1,1))
	return false;
    for (int i = 0; i < order; ++i) {
	for (int j = 0; j < order; ++j) {
	    const double u = double(i)/degree, v = double(j)/degree;
	    if (!s.SetCV(i,j,ON_3dPoint(u,v,u*v)))
		return false;
	}
    }
    const double a = 0.375, b = 0.625;
    if (!s.InsertKnot(0,a,degree) || !s.InsertKnot(1,b,degree))
	return false;
    for (int i = 0; i < s.CVCount(0); ++i) {
	for (int j = 0; j < s.CVCount(1); ++j) {
	    ON_3dPoint p;
	    if (!s.GetCV(i,j,p))
		return false;
	    auto square = [](int k, double cut) {
		const int n = std::max(0,k-degree);
		return (1-cut)*(1-cut)*n*(n-1)/(degree*(degree-1));
	    };
	    p.z += square(i,a)-square(j,b);
	    if (!s.SetCV(i,j,p))
		return false;
	}
    }
    if (!s.InsertKnot(0,0.75,degree) || !s.InsertKnot(1,0.25,degree))
	return false;
    const double limit = 0.01;
    std::vector<double> prior(9,0.0);
    on_fit::TrimmedRegion fit;
    auto recover = [&](int spans) {
	return on_fit::fit_trimmed_graph(s,prior,ON_3dVector::ZAxis,ON_3dVector::XAxis,
		spans,limit,seam_tol,fit);
    };
    if (recover(3) || !recover(4) || fit.trims.size() != 12 ||
	    fit.surface.CVCount(0) != 4 || fit.surface.CVCount(1) != 4 ||
	    !NEAR_EQUAL(fit.surface.Knot(0,2),a,seam_tol) ||
	    !NEAR_EQUAL(fit.surface.Knot(1,2),b,seam_tol))
	return false;
    for (double u : {0.0,a,0.5,1.0})
	for (double v : {0.0,0.5,b,1.0})
	    if (fit.surface.PointAt(u,v).DistanceTo(s.PointAt(u,v)) > seam_tol)
		return false;

    ON_3dPoint p;
    if (!s.GetCV(4,4,p) || !s.SetCV(4,4,p+ON_3dVector(0,0,limit)) ||
	    !recover(4) || !(fit.bound > seam_tol && fit.bound <= limit))
	return false;
    // The image of an internal seam now crosses the supporting
    // knot. A whole-cell test must include both polynomial branches.
    if (!s.GetCV(3,4,p) || !s.SetCV(3,4,p+ON_3dVector(limit/4,0,0)) || !recover(4))
	return false;
    const auto q = s.PointAt(a,0.5);
    if (!(q.x > a) || fit.surface.PointAt(q.x,q.y).DistanceTo(q) > fit.bound)
	return false;
    prior[4] = limit;
    const double saved = fit.bound;
    return !recover(4) && EQUAL(saved,fit.bound);
}

bool
test_tensor_spacing()
{
    // A parabolic cylinder with a spurious change of speed. The
    // exterior curves identify the original one-to-three spacing.
    ON_NurbsSurface s(3,false,order,order,order,order);
    if (!s.MakeClampedUniformKnotVector(0,1) || !s.MakeClampedUniformKnotVector(1,1))
	return false;
    for (int i = 0; i < order; ++i) {
	for (int j = 0; j < order; ++j) {
	    const double z = double(i*(i-1))/(degree*(degree-1));
	    if (!s.SetCV(i,j,ON_3dPoint(double(i)/degree,double(j)/degree,z)))
		return false;
	}
    }
    if (!s.InsertKnot(0,0.25,degree))
	return false;
    for (int i = degree; i < 2*degree; ++i)
	if (!s.SetKnot(0,i,0.5))
	    return false;
    on_fit::TrimmedRegion fit;
    const std::vector<double> prior(2,0.0);
    auto recover = [&]() {
	return on_fit::fit_trimmed_tensor(s,prior,seam_tol,seam_tol,fit);
    };
    if (!recover() || fit.trims.size() != 6 || fit.surface.SpanCount(0) != 1 ||
	    fit.surface.Degree(0) != 2)
	return false;
    for (int side : {0,1})
	for (int i : {0,1}) {
	    const auto &trim = fit.trims[side ? 4-i : i];
	    const auto uv = trim.PointAt(trim.Domain().Mid());
	    if (fit.surface.PointAt(uv.x,uv.y).DistanceTo(s.PointAt((i+0.5)/2,side)) > seam_tol)
		return false;
	}
    ON_3dPoint p;
    return s.GetCV(degree+1,degree,p) &&
	s.SetCV(degree+1,degree,p+ON_3dVector(0,0,0.25)) && !recover() &&
	fit.surface.SpanCount(0) == 1;
}

bool
test_full_tensor()
{
    // A flat rectangular rim gives no indication of these four
    // independent bicubic interior displacements in X, Y and Z.
    ON_NurbsSurface original(3,false,order,order,order,order);
    if (!original.MakeClampedUniformKnotVector(0,1) || !original.MakeClampedUniformKnotVector(1,1))
	return false;
    const ON_3dVector offsets[] = {
	ON_3dVector(0.04,0.02,0.3), ON_3dVector(-0.02,0.03,-0.1),
	ON_3dVector(0.01,-0.05,0.15), ON_3dVector(-0.03,-0.01,0.25)
    };
    int index = 0;
    for (int i = 0; i < order; ++i) {
	for (int j = 0; j < order; ++j) {
	    ON_3dPoint p(double(i)/degree,double(j)/degree,0);
	    if (i && i < degree && j && j < degree)
		p += offsets[index++];
	    if (!original.SetCV(i,j,p))
		return false;
	}
    }
    ON_NurbsSurface s = original;
    if (!s.InsertKnot(0,0.375,degree) || !s.InsertKnot(1,0.6,degree))
	return false;
    const int controls = order*order;
    std::vector<double> prior(4,0.0);
    on_fit::TrimmedRegion fit;
    auto recover = [&](int spans, int cap, double tolerance) {
	return on_fit::fit_tensor_region(s,prior,spans,cap,tolerance,seam_tol,fit);
    };
    if (recover(1,controls-1,seam_tol) || !recover(1,controls,seam_tol) ||
	    fit.trims.size() != 8 || fit.surface.CVCount(0) != order || fit.surface.CVCount(1) != order)
	return false;
    for (int i = 0; i < order; ++i)
	for (int j = 0; j < order; ++j)
	    if (ON_3dPoint(fit.surface.CV(i,j)).DistanceTo(ON_3dPoint(original.CV(i,j))) > seam_tol)
		return false;

    // An isolated loose cell may move. Its neighbors may spend
    // only a small fraction of the same error allowance.
    ON_3dPoint p;
    const double limit = 0.01;
    const double remaining = limit*1.0e-4;
    prior.assign(prior.size(),limit-remaining);
    prior.front() = 0.0;
    if (!s.GetCV(1,1,p) || !s.SetCV(1,1,p+ON_3dVector(0,0,2*limit)) ||
	    !recover(1,controls,limit) || !(fit.bound <= limit) || !s.SetCV(1,1,p))
	return false;
    prior.assign(prior.size(),0.0);

    // The rim stays fixed while an interior ridge requires a knot.
    if (!s.GetCV(degree,1,p) || !s.SetCV(degree,1,p+ON_3dVector(0,0,0.05)))
	return false;
    if (recover(1,controls,seam_tol) || !recover(2,(2*degree+1)*order,limit) ||
	    fit.surface.SpanCount(0) != 2 || !(fit.bound > seam_tol && fit.bound <= limit))
	return false;
    const double saved = fit.bound;
    prior[1] = limit;
    return !recover(2,(2*degree+1)*order,limit) && EQUAL(saved,fit.bound);
}

bool
test_chart_union()
{
    // Three cells around a reentrant corner of a saddle. A rectangular
    // support must leave the fourth quadrant outside its trim.
    std::vector<on_fit::ChartCell> cells;
    for (int y : {0,1})
	for (int x : {0,1}) {
	    if (x && y)
		continue;
	    on_fit::ChartCell c;
	    const int a = x+3*y;
	    c.vertices = {a,a+1,a+4,a+3};
	    c.removable.fill(true);
	    for (int i = 0; i < order; ++i)
		for (int j = 0; j < order; ++j) {
		    const double u = x+double(i)/degree, v = y+double(j)/degree;
		    c.controls[i][j] = ON_3dPoint(u,v,(u-1)*(v-1));
		}
	    cells.push_back(c);
	}
    on_fit::TrimmedRegion fit;
    std::vector<on_fit::ChartSide> rim;
    auto recover = [&]() {
	return on_fit::fit_chart_union(cells,1,order*order,seam_tol,seam_tol,fit,rim);
    };
    // One veto protects the whole interval.
    cells[1].removable[3] = false;
    if (recover())
	return false;
    cells[1].removable[3] = true;
    auto last = cells.back();
    cells.pop_back();
    if (!recover() || fit.trims.size() != 6)
	return false;
    cells.push_back(last);
    if (!recover() || fit.trims.size() != 8 || rim.size() != fit.trims.size())
	return false;
    for (size_t i = 0; i < rim.size(); ++i) {
	const auto &a = rim[i];
	const auto &c = cells[a.cell];
	for (int k : {0,1}) {
	    const int id = c.vertices[(a.side+k)%4];
	    const auto uv = fit.trims[i].PointAt(k);
	    const ON_3dPoint p(id%3,id/3,(id%3-1)*(id/3-1));
	    if (fit.surface.PointAt(uv.x,uv.y).DistanceTo(p) > seam_tol)
		return false;
	}
    }
    cells[0].bound = seam_tol;
    if (recover())
	return false;
    cells[0].bound = 0;
    cells[1].controls[0][1].z += seam_tol;
    if (recover())
	return false;
    cells.erase(cells.begin());
    return !recover() && rim.size() == 8 && fit.trims.size() == 8;
}

bool
test_rotated_union()
{
    // The planar rim hides a biquadratic bulge. The second cell
    // uses a quarter-turn of the first cell's parameter frame.
    std::vector<on_fit::ChartCell> cells(2);
    auto &a = cells.front();
    auto &b = cells.back();
    a.vertices = {0,1,4,3};
    b.vertices = {2,5,4,1};
    a.removable[1] = b.removable[2] = true;
    const double height[] = {0,2.0/3,1,1};
    for (int i = 0; i < order; ++i)
	for (int j = 0; j < order; ++j) {
	    const double u = double(i)/degree, v = double(j)/degree;
	    const double z = (j && j < degree) ? height[i]/3 : 0;
	    a.controls[i][j] = ON_3dPoint(u,v,z);
	    b.controls[j][i] = ON_3dPoint(2-u,v,z);
	}
    on_fit::TrimmedRegion fit;
    std::vector<on_fit::ChartSide> rim;
    const int biquadratic = 3*3;
    auto solve = [&](int cap) {
	return on_fit::fit_chart_union(cells,1,cap,seam_tol,seam_tol,fit,rim);
    };
    if (solve(biquadratic-1) || !solve(biquadratic) || rim.size() != 6 ||
	    fit.trims.size() != rim.size() || fit.surface.Degree(0) != 2 || fit.surface.Degree(1) != 2)
	return false;
    const auto &s = fit.surface;
    const auto peak = s.PointAt(s.Domain(0).Mid(),s.Domain(1).Mid());
    if (peak.DistanceTo(ON_3dPoint(1,0.5,0.25)) > seam_tol)
	return false;
    for (size_t i = 0; i < rim.size(); ++i) {
	const auto &side = rim[i];
	const int id = cells[side.cell].vertices[side.side];
	const auto uv = fit.trims[i].PointAtStart();
	if (s.PointAt(uv.x,uv.y).DistanceTo(ON_3dPoint(id%3,id/3,0)) > seam_tol)
	    return false;
    }
    return true;
}

bool
test_freeform_union()
{
    // An L-shaped disk cut from a bicubic. The product of two odd
    // cubics vanishes on every grid line, including the notch. Only
    // interior equations can recover the hidden displacement.
    ON_NurbsSurface s(3,false,order,order,order,order);
    if (!s.MakeClampedUniformKnotVector(0,1) || !s.MakeClampedUniformKnotVector(1,1))
	return false;
    const double odd[] = {0,1,-1,0};
    for (int i = 0; i < order; ++i)
	for (int j = 0; j < order; ++j) {
	    const double u = double(i)/degree, v = double(j)/degree;
	    const double h = odd[i]*odd[j];
	    if (!s.SetCV(i,j,ON_3dPoint(u+h/32,v-h/16,h)))
		return false;
	}
    if (!s.InsertKnot(0,0.5,degree) || !s.InsertKnot(1,0.5,degree))
	return false;
    std::vector<on_fit::ChartCell> cells(3);
    std::vector<on_fit::ChartUV> maps(cells.size());
    for (int k = 0; k < 3; ++k) {
	const int x = k%2, y = k/2, a = x+3*y;
	auto &c = cells[k];
	c.vertices = {a,a+1,a+4,a+3};
	c.removable.fill(true);
	for (int i = 0; i < order; ++i)
	    for (int j = 0; j < order; ++j) {
		const int u = degree*x+i, v = degree*y+j;
		maps[k][i][j] = ON_2dPoint(double(u)/(2*degree),double(v)/(2*degree));
		if (!s.GetCV(u,v,c.controls[i][j]))
		    return false;
	    }
    }
    on_fit::TrimmedRegion fit;
    std::vector<on_fit::ChartSide> rim;
    auto solve = [&](int cap) {
	return on_fit::fit_freeform_union(cells,maps,1,cap,seam_tol,seam_tol,fit,rim);
    };
    const int controls = order*order;
    if (on_fit::fit_chart_union(cells,1,controls,seam_tol,seam_tol,fit,rim) ||
	    solve(controls-1) || !solve(controls) || rim.size() != 8 || fit.trims.size() != rim.size())
	return false;
    for (double u : {0.25,0.75})
	if (fit.surface.PointAt(u,0.25).DistanceTo(s.PointAt(u,0.25)) > seam_tol)
	    return false;
    maps[1][0][1].x += 0.01;
    if (solve(controls))
	return false;
    maps.clear();
    if (!solve(controls))
	return false;
    cells.front().bound = seam_tol;
    return !solve(controls) && rim.size() == 8;
}

bool
test_freeform_maps()
{
    // A trimmed L spans an interior change of curvature at U = 1/2.
    // The u^2 v^2 term needs independent mixed curvature.
    std::vector<on_fit::ChartCell> cells(3);
    std::vector<on_fit::ChartUV> maps(cells.size());
    auto populate = [&](bool curved) {
	for (int k = 0; k < 3; ++k) {
	    const int x = k%2, y = k/2, a = x+3*y;
	    auto &c = cells[k];
	    c.vertices = {a,a+1,a+4,a+3};
	    c.removable.fill(true);
	    auto square = [](int half, int i) {
		const double t = double(i)/degree;
		return (half*(1+2*t)+double(i*(i-1))/(degree*(degree-1)))/4;
	    };
	    for (int i = 0; i < order; ++i)
		for (int j = 0; j < order; ++j) {
		    const double u = (x+double(i)/degree)/2, v = (y+double(j)/degree)/2;
		    const double u2 = square(x,i);
		    const double h = u2*square(y,j)+x*square(0,i);
		    maps[k][i][j] = ON_2dPoint(u,v);
		    c.controls[i][j] = ON_3dPoint(u,v,h);
		    if (curved) {
			// Y = (v + u^2/4)/1.25 and Z = u^3 + uY.
			const double u3 = (x*(1+3.0*i/degree+12*square(0,i))+
				(i == degree ? 1 : 0))/8;
			const double t = (v+u2/4)/1.25;
			maps[k][i][j].y = t;
			c.controls[i][j] = ON_3dPoint(u,t,u3+(u*v+u3/4)/1.25);
		    }
		}
	}
    };
    on_fit::TrimmedRegion fit;
    std::vector<on_fit::ChartSide> rim;
    auto solve = [&](int spans) {
	return on_fit::fit_freeform_union(cells,maps,spans,order*order,seam_tol,seam_tol,fit,rim);
    };
    populate(false);
    if (solve(1) || !solve(2) || fit.surface.SpanCount(0) != 2 || fit.surface.SpanCount(1) != 1)
	return false;
    populate(true);
    if (!solve(1) || rim.size() != 8 || fit.trims.front().IsLinear(seam_tol))
	return false;
    for (size_t i = 0; i < rim.size(); ++i) {
	const auto uv = fit.trims[i].PointAt(0.5);
	const auto p = fit.surface.PointAt(uv.x,uv.y);
	if (p.DistanceTo(ON_3dPoint(uv.x,uv.y,uv.x*uv.x*uv.x+uv.x*uv.y)) > seam_tol)
	    return false;
    }
    // A change to an intermediate exterior control must be caught,
    // even with a loose interior distance limit.
    cells[0].controls[1][0].z += 0.01;
    return !on_fit::fit_freeform_union(cells,maps,1,order*order,1.0,seam_tol,fit,rim);
}

bool
test_crossing()
{
    // Two cells meet at x = cut + bulge*v*(1-v). On the outer rim
    // z = max(x-cut,0) forces a knot at the unperturbed coordinate.
    // The knot passes through the first cell on a curved UV locus.
    constexpr double cut = 0.375, bulge = 0.12;
    constexpr double tolerance = 0.035;
    constexpr int controls = 3*2; // Two linear spans by one.
    std::vector<on_fit::ChartCell> cells(2);
    std::vector<on_fit::ChartUV> maps(cells.size());
    for (int k = 0; k < 2; ++k) {
	auto &c = cells[k];
	c.vertices = {k,k+1,k+4,k+3};
	c.removable.fill(true);
	for (int i = 0; i < order; ++i)
	    for (int j = 0; j < order; ++j) {
		const double t = double(i)/degree, v = double(j)/degree;
		const double h = (j && j < degree) ? bulge/degree : 0;
		const double x = k ? (1-t)*(cut+h)+t : t*(cut+h);
		maps[k][i][j] = ON_2dPoint(x,v);
		c.controls[i][j] = ON_3dPoint(x,v,k ? (1-cut)*t : 0);
	    }
    }
    on_fit::TrimmedRegion fit;
    std::vector<on_fit::ChartSide> rim;
    auto solve = [&](int spans) {
	return on_fit::fit_freeform_union(cells,maps,spans,controls,tolerance,seam_tol,fit,rim);
    };
    if (solve(1) || !solve(2) || fit.surface.SpanCount(0) != 2 ||
	    !NEAR_EQUAL(fit.surface.Knot(0,1),cut,seam_tol) || rim.size() != 6 ||
	    fit.bound < bulge/4-seam_tol || fit.bound > tolerance)
	return false;
    for (const auto &trim : fit.trims) {
	const auto uv = trim.PointAt(0.5);
	const auto p = fit.surface.PointAt(uv.x,uv.y);
	if (p.DistanceTo(ON_3dPoint(uv.x,uv.y,std::max(0.0,uv.x-cut))) > seam_tol)
	    return false;
    }
    // The true discrepancy at the middle of the shared edge is
    // bulge/4. An existing error there leaves insufficient slack.
    cells[0].bound = tolerance/2;
    if (solve(2) || rim.size() != 6 || fit.surface.SpanCount(0) != 2)
	return false;

    // Replace the crease by a C1 join. The rim now requires a
    // truncated square with the same noncentral knot.
    cells[0].bound = 0;
    for (int i = 0; i < order; ++i) {
	const double t2 = double(i*(i-1))/(degree*(degree-1));
	for (auto &p : cells[1].controls[i])
	    p.z = (1-cut)*(1-cut)*t2;
    }
    constexpr int quadratic_controls = 4*2;
    if (!on_fit::fit_freeform_union(cells,maps,2,quadratic_controls,tolerance,seam_tol,fit,rim))
	return false;
    return fit.surface.Degree(0) == 2 && fit.surface.SpanCount(0) == 2 &&
	NEAR_EQUAL(fit.surface.Knot(0,2),cut,seam_tol) && fit.bound <= tolerance;
}

bool
test_crossed_knots()
{
    // A tensor tent with a short flat crest. The best two linear
    // breaks meet inside the middle cell. Neither follows a grid
    // line, and both cross straight segments of the exterior rim.
    constexpr double crest = 0.48;
    constexpr double grid[] = {0,crest,1-crest,1};
    constexpr int strips = 3;
    constexpr double tolerance = 0.0145;
    std::vector<on_fit::ChartCell> cells(strips*strips);
    std::vector<on_fit::ChartUV> maps(cells.size());
    auto coordinate = [&](int strip, int i) {
	const double t = double(i)/degree;
	return (1-t)*grid[strip]+t*grid[strip+1];
    };
    for (int x = 0; x < strips; ++x)
	for (int y = 0; y < strips; ++y) {
	    const int k = x+y*strips, a = x+y*(strips+1);
	    auto &c = cells[k];
	    c.vertices = {a,a+1,a+strips+2,a+strips+1};
	    c.removable.fill(true);
	    for (int i = 0; i < order; ++i)
		for (int j = 0; j < order; ++j) {
		    const double u = coordinate(x,i), v = coordinate(y,j);
		    const double h = std::min({u,1-u,crest})*std::min({v,1-v,crest});
		    maps[k][i][j] = ON_2dPoint(u,v);
		    c.controls[i][j] = ON_3dPoint(u,v,h);
		}
	}
    on_fit::TrimmedRegion fit;
    std::vector<on_fit::ChartSide> rim;
    auto solve = [&](int spans) {
	constexpr int controls = 3*3;
	return on_fit::fit_freeform_union(cells,maps,spans,controls,tolerance,seam_tol,fit,rim);
    };
    if (solve(2) || !solve(4) || rim.size() != 4*strips || fit.bound > tolerance)
	return false;
    for (int d : {0,1})
	if (fit.surface.SpanCount(d) != 2 || !NEAR_EQUAL(fit.surface.Knot(d,1),0.5,seam_tol))
	    return false;
    const auto p = fit.surface.PointAt(0.5,0.5);
    return p.DistanceTo(ON_3dPoint(0.5,0.5,crest*crest)) <= fit.bound;
}

bool
test_continuity()
{
    // The tent z = min(u,1-u)*v*(1-v) has a slope break inside
    // the disk and a flat rim. A single cubic misses the peak by
    // 0.02734. Two cubic spans can round it within 0.02.
    constexpr double tolerance = 0.02;
    constexpr int linear_controls = 3*3, cubic_controls = 5*3;
    std::vector<on_fit::ChartCell> cells(2);
    std::vector<on_fit::ChartUV> maps(cells.size());
    for (int k = 0; k < 2; ++k) {
	auto &c = cells[k];
	c.vertices = {k,k+1,k+4,k+3};
	c.removable.fill(true);
	for (int i = 0; i < order; ++i)
	    for (int j = 0; j < order; ++j) {
		const double u = (k+double(i)/degree)/2, v = double(j)/degree;
		const double z = j && j < degree ? std::min(u,1-u)/degree : 0;
		c.controls[i][j] = ON_3dPoint(u,v,z);
		maps[k][i][j] = ON_2dPoint(u,v);
	    }
    }
    on_fit::TrimmedRegion fit;
    std::vector<on_fit::ChartSide> rim;
    auto solve = [&](int cap) {
	return on_fit::fit_freeform_union(cells,maps,2,cap,tolerance,seam_tol,fit,rim);
    };
    if (!solve(linear_controls) || fit.surface.Degree(0) != 1 ||
	    !solve(cubic_controls) || fit.surface.Degree(0) != 3 ||
	    fit.surface.SpanCount(0) != 2 || fit.bound > tolerance || rim.size() != 6)
	return false;
    const auto peak = fit.surface.PointAt(0.5,0.5);
    if (peak.DistanceTo(ON_3dPoint(0.5,0.5,0.125)) > fit.bound)
	return false;
    for (const auto &trim : fit.trims) {
	const auto p = trim.PointAt(0.5);
	if (fit.surface.PointAt(p.x,p.y).DistanceTo(ON_3dPoint(p.x,p.y,0)) > seam_tol)
	    return false;
    }
    // Rotate the parameterization, then leave only enough slack
    // for the exact crease on the first cell.
    for (auto &map : maps)
	for (auto &row : map)
	    for (auto &p : row)
		p = ON_2dPoint(1-p.y,p.x);
    if (!solve(cubic_controls) || fit.surface.Degree(1) != 3 ||
	    fit.surface.SpanCount(1) != 2 || fit.bound > tolerance)
	return false;
    cells[0].bound = tolerance-seam_tol;
    if (!solve(cubic_controls) || fit.surface.Degree(1) != 1 || fit.bound > tolerance)
	return false;
    cells[0].bound = 0;

    // Protecting a rim side must prevent the smooth alternative
    // from tilting its formerly exact tangent plane.
    cells[0].removable[0] = false;
    if (!solve(cubic_controls) || fit.surface.Degree(1) != 1)
	return false;
    // Withdrawing one permission on the interior crease disallows
    // the entire merge, leaving the previous fit untouched.
    cells[0].removable[1] = false;
    return !solve(cubic_controls) && fit.surface.Degree(1) == 1 && rim.size() == 6;
}

// Each tile of this saddle has enough spans to require the grid
// merger. Protect one segment of the vertical midline. Greedy growth
// leaves a step in the cut, but transferring tiles can straighten it.
bool
test_route()
{
    constexpr int width = 4, height = 3, spans = 5;
    constexpr int count = width*height, n = spans*degree+1;
    constexpr double twist = 0.04, budget = 0.01;
    ON_NurbsSurface grid[count];
    std::vector<brep_patch> patches(count);
    // Number each tile's north and east sides consecutively.
    auto north = [](int id) { return 2*id; };
    auto east = [&](int id) { return north(id)+1; };
    for (int id = 0; id < count; ++id) {
	const int x = id%width, y = id/width;
	auto &s = grid[id];
	if (!s.Create(3,false,order,order,n,n))
	    return false;
	for (int d : {0,1})
	    for (int k = 0; k < s.KnotCount(d); ++k)
		if (!s.SetKnot(d,k,k/degree))
		    return false;
	for (int i = 0; i < n; ++i) {
	    for (int j = 0; j < n; ++j) {
		const double u = x+double(i)/(n-1), v = y+double(j)/(n-1);
		if (!s.SetCV(i,j,ON_3dPoint(u,v,twist*u*v)))
		    return false;
	    }
	}
	auto &p = patches[id];
	p.surface = &s;
	p.sides[0] = {{y ? north(id-width) : -1,1,true}};
	p.sides[1] = {{x+1 < width ? east(id) : -1,1,false}};
	p.sides[2] = {{y+1 < height ? north(id) : -1,1,false}};
	p.sides[3] = {{x ? east(id-1) : -1,1,true}};
    }
    ON_Brep original;
    if (!brep_assemble_patches(original,patches,seam_tol))
	return false;
    brep_refine_options opt;
    opt.tensor = 1;
    std::vector<bool> sharp(2*count);
    sharp[east(width/2-1)] = true;
    const std::vector<double> prior(count);
    ON_Brep baseline(original), trial(original);
    bu_vls log = BU_VLS_INIT_ZERO;
    brep_refine_shell(baseline,patches,sharp,prior,opt,budget,seam_tol,&log);
    const bool routed = brep_route_shell(trial,patches,sharp,prior,opt,budget,seam_tol,&log,nullptr);
    const bool exhausted = brep_route_shell(original,patches,sharp,std::vector<double>(count,budget),
	    opt,budget,seam_tol,&log,nullptr);
    bu_vls_free(&log);
    brep_seam_score before, after;
    if (!routed || exhausted || original.m_F.Count() != count || !trial.IsValid() ||
	    !before.measure(baseline,seam_tol,true,true) || !after.measure(trial,seam_tol,true,true) ||
	    after.faces != 2 || after.bends || !before.bends || after.controls > before.controls ||
	    !(after.length < before.length && after.perimeter_norm < before.perimeter_norm))
	return false;
    int seams = 0;
    for (int i = 0; i < trial.m_E.Count(); ++i) {
	const auto &edge = trial.m_E[i];
	if (edge.m_ti.Count() != 2)
	    continue;
	++seams;
	for (const auto &p : {edge.PointAtStart(),edge.PointAtEnd()})
	    if (!NEAR_EQUAL(p.x,width/2.0,seam_tol) || !NEAR_EQUAL(p.z,twist*p.x*p.y,seam_tol))
		return false;
    }
    return seams == height;
}

// Four single-span panels meet at the origin. The only control
// affecting both smooth sides of a panel is locked by pairwise fits.
bool
test_joint_rows()
{
    constexpr double bump = 0.04, budget = 0.06;
    ON_NurbsSurface net[4];
    std::vector<brep_patch> patches(4);
    for (int k = 0; k < 4; ++k) {
	auto &s = net[k];
	if (!s.Create(3,false,order,order,order,order) ||
		!s.MakeClampedUniformKnotVector(0) || !s.MakeClampedUniformKnotVector(1))
	    return false;
	const int x = k%2, y = k/2;
	for (int i = 0; i < order; ++i)
	    for (int j = 0; j < order; ++j) {
		const double z = i == degree-1-x && j == degree-1-y ? bump : 0;
		if (!s.SetCV(i,j,ON_3dPoint(x-1+double(i)/degree,y-1+double(j)/degree,z)))
		    return false;
	    }
	auto &p = patches[k];
	p.surface = &s;
	for (auto &side : p.sides)
	    side.push_back({-1,1});
	p.sides[x ? 3 : 1] = {{y,1,bool(x)}};
	p.sides[y ? 0 : 2] = {{2+x,1,bool(y)}};
    }
    auto check = [&](bool sharp, double prior, bool move) {
	ON_Brep out;
	if (!brep_assemble_patches(out,patches,seam_tol))
	    return false;
	brep_refine_options opt;
	opt.smooth = 1;
	bu_vls log = BU_VLS_INIT_ZERO;
	brep_refine_shell(out,patches,{sharp,sharp,false,false},std::vector<double>(4,prior),
		opt,budget,seam_tol,&log);
	bu_vls_free(&log);
	if (!out.IsValid() || out.m_F.Count() != 4)
	    return false;
	for (int k = 0; k < 4; ++k) {
	    const auto *s = ON_NurbsSurface::Cast(out.m_F[k].SurfaceOf());
	    if (!s || s->CVCount(0) != order || s->CVCount(1) != order)
		return false;
	    for (int i = 0; i < order; ++i)
		for (int j = 0; j < order; ++j) {
		    const ON_3dPoint p(net[k].CV(i,j)), q(s->CV(i,j));
		    if (p.DistanceTo(q) > budget-prior)
			return false;
		    if (move && p.z > 0) {
			if (!(std::abs(q.z) < bump))
			    return false;
		    } else if (!ZERO(p.DistanceTo(q))) {
			return false;
		    }
		}
	}
	return true;
    };
    return check(false,budget/2,true) && check(false,budget,false) && check(true,0,false);
}

// The first two strips need cubic traces in both directions. The
// third is ruled across its width. A large translation makes the
// roundoff guard exceed sewing tolerance without changing the shape.
bool
test_strip_reduction()
{
    constexpr int spans = 17; // two strips exceed the small tensor solve
    constexpr double shift = 1.0e6;
    constexpr double ripple = 0.005;
    constexpr double budget = 0.1;
    ON_NurbsSurface strips[3];
    std::vector<brep_patch> patches(3);
    for (int k = 0; k < 3; ++k) {
	auto &s = strips[k];
	if (!s.Create(3,false,order,order,order,order) ||
		!s.MakeClampedUniformKnotVector(0,1) || !s.MakeClampedUniformKnotVector(1,1))
	    return false;
	for (int i = 0; i < order; ++i) {
	    const double x = k-1+double(i)/degree;
	    for (int j = 0; j < order; ++j) {
		const double h = (k < 2 && i == 1 ? 0.01 : 0) + (j == 1 ? 0.1 : 0);
		if (!s.SetCV(i,j,ON_3dPoint(shift+x,double(j)/degree,h+0.1*std::max(0.0,-x))))
		    return false;
	    }
	}
	for (int i = 1; i < spans; ++i)
	    if (!s.InsertKnot(1,double(i)/spans,degree))
		return false;
	// A piecewise linear offset keeps the span boundaries necessary.
	for (int j = 0; j < s.CVCount(1); ++j) {
	    const double t = double(j%degree)/degree;
	    for (int i = 0; i < order; ++i) {
		ON_3dPoint p;
		if (!s.GetCV(i,j,p))
		    return false;
		p.z += ripple*((j/degree)%2 ? 1-t : t);
		if (!s.SetCV(i,j,p))
		    return false;
	    }
	}
	auto &patch = patches[k];
	patch.surface = &s;
	for (auto &side : patch.sides)
	    side.push_back({-1,1});
	if (k > 0)
	    patch.sides[3] = {{k-1,1,true}};
	if (k < 2)
	    patch.sides[1] = {{k,1,false}};
    }
    ON_Brep full, small;
    if (!brep_assemble_patches(full,patches,seam_tol))
	return false;
    brep_refine_options opt;
    opt.smooth = opt.tensor = 1;
    bu_vls log = BU_VLS_INIT_ZERO;
    brep_refine_shell(full,patches,{false,false},{0,0,0},opt,budget,seam_tol,&log,&small);
    bu_vls_free(&log);
    if (full.m_F.Count() != 3 || small.m_F.Count() != 3 || !full.IsValid() ||
	    !small.IsValid() || full.m_E.Count() != small.m_E.Count())
	return false;
    for (int k = 0; k < small.m_F.Count(); ++k) {
	const auto &face = small.m_F[k];
	if (full.m_F[k].Degree(0) != degree || face.Degree(0) != (k < 2 ? degree : 1) ||
		face.Degree(1) != degree)
	    return false;
    }
    for (int i = 0; i < full.m_E.Count(); ++i)
	if (full.m_E[i].EdgeCurveOf()->DataCRC(0) != small.m_E[i].EdgeCurveOf()->DataCRC(0))
	    return false;
    return true;
}

bool
test_joint_tangents()
{
    // Two unequal-width patches share a curved edge. Give each
    // inward row a bump of the same sign, creating opposite tilts.
    ON_NurbsSurface a(3,false,order,order,order,order), b = a;
    for (auto *s : {&a,&b}) {
	if (!s->MakeClampedUniformKnotVector(0,1) || !s->MakeClampedUniformKnotVector(1,1))
	    return false;
	for (int i = 0; i < order; ++i)
	    for (int j = 0; j < order; ++j) {
		const double u = double(i)/degree, v = double(j)/degree;
		const double h = (j && j < degree) ? 0.1 : 0;
		if (!s->SetCV(i,j,ON_3dPoint(s == &a ? u-1 : 2*u,v,h)))
		    return false;
	    }
	if (!s->InsertKnot(1,0.5,1))
	    return false;
	ON_3dPoint p;
	const int row = s == &a ? degree-1 : 1;
	if (!s->GetCV(row,2,p) || !s->SetCV(row,2,p+ON_3dVector(0,0,0.04)))
	    return false;
    }
    auto jump = [&]() {
	return (a.NormalAt(1,0.5)-b.NormalAt(0,0.5)).Length();
    };
    constexpr double limit = 0.1;
    double left = 0, right = 0;
    auto solve = [&]() {
	return on_fit::fit_joint_tangents(a,{1},left,b,{3},right,limit,seam_tol);
    };
    const auto old_a = a, old_b = b;
    const double before = jump();
    if (!solve() || jump() >= before/2 || !(left > 0 && right > 0 && left <= limit && right <= limit))
	return false;
    for (int i = 0; i < order; ++i)
	for (int j = 0; j < a.CVCount(1); ++j) {
	    ON_3dPoint x,y,p,q;
	    if (!a.GetCV(i,j,x) || !b.GetCV(i,j,y) ||
		    !old_a.GetCV(i,j,p) || !old_b.GetCV(i,j,q))
		return false;
	    if (x.DistanceTo(p) > left || y.DistanceTo(q) > right ||
		    ((i != degree-1 || j != 2) && !ZERO(x.DistanceTo(p))) ||
		    ((i != 1 || j != 2) && !ZERO(y.DistanceTo(q))))
		return false;
	}

    // A large common translation must not exhaust a small arc's
    // sewing allowance before the boundary traces are compared.
    a = old_a;
    b = old_b;
    left = right = 0;
    const ON_3dVector offset(100000,0,0);
    if (!a.Translate(offset) || !b.Translate(offset) || !solve() || !(jump() < before))
	return false;

    // A spent face stays fixed. A mismatch of the shared spline
    // must reject the pair even if both endpoints still coincide.
    a = old_a;
    b = old_b;
    left = limit;
    right = 0;
    if (!solve() || !EQUAL(left,limit) || !(right > 0) || !(jump() < before))
	return false;
    b = old_b;
    left = right = 0;
    ON_3dPoint p;
    if (!b.GetCV(0,2,p) || !b.SetCV(0,2,p+ON_3dVector(0,0,0.01)) || solve() ||
	    !ZERO(left) || !ZERO(right))
	return false;

    // The lower half of a long side meets a complete short side.
    // No control whose support reaches the upper half may move.
    a = old_a;
    b = old_b;
    if (!a.InsertKnot(1,0.5,degree) || !a.InsertKnot(1,0.25,1) ||
	    !b.Trim(1,ON_Interval(0,0.5)))
	return false;
    const auto other = a.PointAt(0.75,0.75);
    if (!on_fit::fit_joint_tangents(a,{1,0,0.5},left,b,{3},right,limit,seam_tol))
	return false;
    return left > 0 && ZERO(right) && ZERO(other.DistanceTo(a.PointAt(0.75,0.75)));
}

// At degree two the elevated source controls are exactly the
// bilinear values on the half-grid. Check the hull, including
// both rows needed to preserve position and tangent at a trim.
bool
grid_hull(const ON_NurbsSurface &grid, const ON_NurbsSurface &out, const std::vector<double> &prior,
	double limit, int cut_u, int cut_v)
{
    const int w = grid.CVCount(0)-1, h = grid.CVCount(1)-1;
    for (int j = 0; j < h; ++j) {
	for (int i = 0; i < w; ++i) {
	    const double bound = prior[i+w*j];
	    if (bound < 0)
		continue;
	    for (int u = 2*i; u <= 2*i+2; ++u) {
		for (int v = 2*j; v <= 2*j+2; ++v) {
		    const auto ref = grid.PointAt(0.5*u,0.5*v);
		    const double delta = ref.DistanceTo(ON_3dPoint(out.CV(u,v)));
		    const bool pinned = u < 2 || v < 2 || u > 2*w-2 || v > 2*h-2 ||
			(u >= 2*cut_u-1 && v >= 2*cut_v) || (v >= 2*cut_v-1 && u >= 2*cut_u);
		    if (delta+bound > limit+seam_tol || (pinned && delta > seam_tol))
			return false;
		}
	    }
	}
    }
    return true;
}

bool
test_trimmed_grid()
{
    // A reentrant rim cuts through both knot directions. Give each
    // active span a different amount of the original error budget.
    constexpr int w = 6, h = 5, cut_u = 4, cut_v = 3;
    constexpr double limit = 0.12;
    constexpr size_t cap = (2*w+1)*(2*h+1);
    ON_NurbsSurface grid(3,false,2,2,w+1,h+1), out;
    for (int d : {0,1})
	for (int i = 0; i < grid.KnotCount(d); ++i)
	    grid.SetKnot(d,i,i);
    std::vector<double> prior;
    for (int j = 0; j <= h; ++j) {
	for (int i = 0; i <= w; ++i) {
	    grid.SetCV(i,j,ON_3dPoint(i,j,0.08*i*i+0.05*j*j));
	    if (i < w && j < h)
		prior.push_back(i >= cut_u && j >= cut_v ? -1.0 : limit*(i+w*j)/(w*h));
	}
    }
    if (!on_fit::smooth_trimmed_grid(grid,prior,limit,cap,out) || !out.IsValid() ||
	    out.Degree(0) != 2 || out.Degree(1) != 2 ||
	    out.CVCount(0) != 2*w+1 || out.CVCount(1) != 2*h+1)
	return false;

    double before = 0, after = 0;
    auto jump = [](const ON_NurbsSurface &s, double u, double v) {
	ON_3dVector a,b;
	if (!s.EvNormal(u,v,a,1) || !s.EvNormal(u,v,b,2))
	    return ON_UNSET_VALUE;
	return (a-b).Length();
    };
    for (int j = 0; j < h; ++j) {
	for (int i = 1; i < w; ++i) {
	    if (prior[i+w*j] < 0)
		continue;
	    const double a = jump(grid,i,j+0.5), b = jump(out,i,j+0.5);
	    if (a < 0 || b < 0)
		return false;
	    before += a*a;
	    after += b*b;
	}
    }
    const auto saved = out.PointAt(2,2);
    const std::vector<double> exhausted(w*h,limit);
    ON_NurbsSurface folded(grid);
    // Even an unoccupied corner must be regular on the support.
    folded.SetCV(w,h,grid.PointAt(w-1,h-1));
    return after < before && grid_hull(grid,out,prior,limit,cut_u,cut_v) &&
	!on_fit::smooth_trimmed_grid(folded,prior,limit,cap,out) &&
	!on_fit::smooth_trimmed_grid(grid,prior,limit,cap-1,out) &&
	!on_fit::smooth_trimmed_grid(grid,exhausted,limit,cap,out) &&
	!on_fit::smooth_trimmed_grid(grid,{},limit,cap,out) &&
	out.IsValid() && out.Degree(0) == 2 && saved.DistanceTo(out.PointAt(2,2)) < seam_tol;
}

bool
test_loft_reduction()
{
    // Uneven station spacing must survive the round trip. The roof
    // ridge belongs to both end profiles, the other breaks are redundant.
    constexpr double u[] = {0,0.25,0.5,1}, v[] = {0,0.125,0.375,1};
    constexpr int n = 4;
    ON_NurbsSurface grid(3,false,2,2,n,n);
    for (int i = 0; i < n; ++i) {
	grid.SetKnot(0,i,u[i]);
	grid.SetKnot(1,i,v[i]);
	for (int j = 0; j < n; ++j)
	    grid.SetCV(i,j,ON_3dPoint(u[i],v[j],0.5*std::min(u[i],1-u[i])));
    }
    ON_NurbsSurface smooth(grid), out;
    if (!smooth.IncreaseDegree(0,2) || !smooth.IncreaseDegree(1,2))
	return false;
    constexpr double budget = 0.01, sewing = 1e-9;
    std::vector<double> prior((n-1)*(n-1),budget/2);
    auto compact = [&](bool reduce, ON_3dVector axis) {
	return on_fit::compact_loft_grid(grid,smooth,prior,budget,sewing,axis,reduce,out);
    };
    auto matches = [&]() {
	constexpr int samples = 16;
	for (int i = 0; i <= samples; ++i)
	    for (int j = 0; j <= samples; ++j) {
		const double a = double(i)/samples, b = double(j)/samples;
		if (grid.PointAt(a,b).DistanceTo(out.PointAt(a,b)) > sewing)
		    return false;
	    }
	return out.IsValid() && out.SpanCount(0) == 2 && out.SpanCount(1) == 1;
    };
    const ON_3dVector up(0,0,1);
    if (!compact(false,up) || !matches() || out.Degree(0) != 2 || out.Degree(1) != 2 ||
	    !compact(true,up) || !matches() || out.Degree(0) != 1 || out.Degree(1) != 1 ||
	    compact(true,-up))
	return false;
    // No slack even for the numerical guard in one cell. Rejection
    // must leave the last accepted surface intact.
    prior.front() = budget;
    return !compact(true,up) && matches();
}

bool
test_grid_removal()
{
    // The first two spans have collinear rim controls in both
    // directions. Only the interior needs to move to merge them.
    constexpr int n = 6, cut = 4, count = 2*n+1;
    constexpr double tight = 0.03, loose = 0.15;
    ON_NurbsSurface grid(3,false,2,2,n+1,n+1), out;
    for (int d : {0,1})
	for (int k = 0; k <= n; ++k)
	    grid.SetKnot(d,k,k);
    std::vector<double> prior;
    auto bump = [=](int i) { return std::max(0,i*(n-i)-(n-1)); };
    for (int j = 0; j <= n; ++j) {
	for (int i = 0; i <= n; ++i) {
	    grid.SetCV(i,j,ON_3dPoint(i,j,tight*bump(i)*bump(j)));
	    if (i < n && j < n)
		prior.push_back(i >= cut && j >= cut ? -1.0 : 0.0);
	}
    }
    auto fit = [&](double limit) {
	return on_fit::smooth_trimmed_grid(grid,prior,limit,count*count,out) &&
	    out.IsValid() && out.Degree(0) == 2 && out.Degree(1) == 2;
    };
    if (!on_fit::smooth_trimmed_grid(grid,prior,loose,count*count,out,false) ||
	    out.CVCount(0) != count || out.CVCount(1) != count ||
	    !fit(tight) || out.CVCount(0) != count || out.CVCount(1) != count ||
	    !fit(loose) || out.SpanCount(0) >= n || out.SpanCount(1) >= n)
	return false;
    for (int d : {0,1}) {
	if (!out.InsertKnot(d,1,2) || out.CVCount(d) != count)
	    return false;
    }
    if (!grid_hull(grid,out,prior,loose,cut,cut))
	return false;

    // Tighten one cell beside the first v break. Removing the u
    // break still works, but the crossing removal must recheck
    // this cell even after the first proposal was certified.
    prior[n/2] = loose-tight;
    if (!fit(loose) || out.SpanCount(0) >= n || out.CVCount(1) != count ||
	    !out.InsertKnot(0,1,2) || out.CVCount(0) != count ||
	    !grid_hull(grid,out,prior,loose,cut,cut))
	return false;
    prior[n/2] = 0;

    // A crosswise ridge can permit matching first derivatives
    // without allowing the entire polynomial break to disappear.
    for (int j = 0; j <= n; ++j)
	for (int i = 0; i <= n; ++i)
	    grid.SetCV(i,j,ON_3dPoint(i,j,0.005*bump(i)*bump(j)+0.07*std::abs(n/2-j)));
    return fit(tight) && out.SpanCount(1) == n && out.CVCount(1) < count &&
	out.InsertKnot(1,1,2) && out.CVCount(1) == count && out.CVCount(0) == count &&
	grid_hull(grid,out,prior,tight,cut,cut);
}

bool
test_disk()
{
    // A smooth two-span graph with a curved south side. The unperturbed
    // layout has the right border but its four interior controls are flat.
    auto graph = [](double left, double right, bool raised) {
	ON_NurbsSurface s = on_fit::FittingSurface::initNurbs4Corners(order,
		ON_3dPoint(left,0,0), ON_3dPoint(right,0,0),
		ON_3dPoint(right,1,0), ON_3dPoint(left,1,0));
	for (int i = 0; i < order; ++i) {
	    const double t = double(i)/degree;
	    const double x = left+(right-left)*t;
	    // Degree-three Bernstein coefficients for x*(1-x) on this interval.
	    double height = x*(1-x) + (right-left)*(right-left)*t*(1-t)/(degree-1);
	    for (int j = 0; j < degree; ++j) {
		if (j && !raised)
		    continue;
		if (!s.SetCV(i,j,ON_3dPoint(x,double(j)/degree,height*(j ? 1.0 : 0.25))))
		    return ON_NurbsSurface();
	    }
	}
	return s;
    };
    const auto seed = graph(0,1,false);
    std::vector<ON_NurbsSurface> old{graph(0,0.5,true),graph(0.5,1,true)}, out;
    double bound = 0;
    const double limit = 0.02;
    const auto axis = ON_3dVector::ZAxis;
    if (!on_fit::bicubic_regular(seed,axis) || on_fit::bicubic_regular(seed,-axis) ||
	    !on_fit::fit_bicubic_disk(old,{seed},axis,limit,out,bound) ||
	    out.size() != 1 || bound > limit ||
	    out[0].PointAt(0.5,0.5).DistanceTo(old[0].PointAt(1,0.5)) > bound)
	return false;
    for (int i = 0; i < order; ++i) {
	ON_3dPoint a,b;
	if (!seed.GetCV(i,0,a) || !out[0].GetCV(i,0,b) || a.DistanceTo(b) > seam_tol)
	    return false;
    }
    const auto saved = out[0].PointAt(0.5,0.5);
    const double saved_bound = bound;
    auto changed = seed;
    if (!changed.SetCV(1,0,ON_3dPoint(1.0/degree,0,0)) ||
	    on_fit::fit_bicubic_disk(old,{changed},axis,limit,out,bound) ||
	    on_fit::fit_bicubic_disk(old,{seed},-axis,limit,out,bound))
	return false;

    // An interior spike cannot be represented by a single span within
    // this budget. Inconclusive or rejected fits must be transactional.
    if (!old[0].SetCV(1,1,ON_3dPoint(0.5/degree,1.0/degree,10.0)))
	return false;
    return !on_fit::fit_bicubic_disk(old,{seed},axis,limit,out,bound) &&
	out.size() == 1 && EQUAL(bound,saved_bound) &&
	saved.DistanceTo(out[0].PointAt(0.5,0.5)) < seam_tol;
}


bool
check_trim_edges(const ON_Brep &b, bool solid, int steps)
{
    for (int i = 0; i < b.m_T.Count(); ++i) {
	const auto &t = b.m_T[i];
	const auto *edge = t.Edge();
	if (!edge || (solid && edge->m_ti.Count() != 2))
	    return false;
	for (int k = 0; k <= steps; ++k) {
	    const double u = double(k)/steps;
	    const auto uv = t.PointAt(t.Domain().ParameterAt(u));
	    const auto p = edge->PointAt(edge->Domain().ParameterAt(t.m_bRev3d ? 1-u : u));
	    if (p.DistanceTo(t.Face()->PointAt(uv.x,uv.y)) > seam_tol)
		return false;
	}
    }
    return true;
}


// Exercise the region fit independently of any subsequent edge solve.
bool
check_sewn(const brep_region_joints &fit, const std::vector<ON_3dPoint> &points,
	const std::vector<std::array<int,3>> &faces, double limit, double vertex_limit, bool solid)
{
    const auto &b = fit.brep;
    if (!b.IsValid() || b.IsSolid() != solid || fit.face.size() != faces.size() ||
	    fit.uv.size() != faces.size() || fit.bound > limit || fit.vertex_error > vertex_limit+seam_tol ||
	    fit.supports+fit.transitions != size_t(b.m_F.Count()))
	return false;
    constexpr int steps = 8;
    if (!check_trim_edges(b,solid,steps))
	return false;
    for (size_t i = 0; i < faces.size(); ++i) {
	if (fit.face[i] < 0 || fit.face[i] >= b.m_F.Count())
	    return false;
	const auto &f = b.m_F[fit.face[i]];
	const auto &v = faces[i];
	const auto &uv = fit.uv[i];
	for (int j = 0; j <= steps; ++j)
	    for (int k = 0; j+k <= steps; ++k) {
		const double x = double(j)/steps, y = double(k)/steps;
		const auto st = uv[0]+x*(uv[1]-uv[0])+y*(uv[2]-uv[0]);
		const auto &a = points[v[0]];
		const auto p = a+x*(points[v[1]]-a)+y*(points[v[2]]-a);
		const double d = p.DistanceTo(f.PointAt(st.x,st.y));
		if (d > fit.bound+seam_tol ||
			(((!j && !k) || j == steps || k == steps) && d > fit.vertex_error+seam_tol))
		    return false;
	    }
    }
    return true;
}


bool
test_sewn_shell()
{
    // Two triangle fans share a closed crease. The sides above and
    // below that ring must agree exactly even with movable vertices.
    constexpr int count = 12;
    std::vector<ON_3dPoint> points{ON_3dPoint(0,0,2),ON_3dPoint(0,0,-2)};
    std::vector<std::array<int,3>> faces;
    for (int i = 0; i < count; ++i) {
	const double angle = i*M_2PI/count;
	points.emplace_back(std::cos(angle),std::sin(angle),0);
	const int a = i+2, b = (i+1)%count+2;
	faces.push_back({0,a,b});
	faces.push_back({1,b,a});
    }
    constexpr double limit = 0.2, motion = limit/4, crease = 35;
    std::vector<brep_surface_region> regions;
    brep_region_joints fit;
    if (!brep_fit_regions(points,faces,limit,motion,crease,regions,&fit) ||
	    !check_sewn(fit,points,faces,limit,motion,true))
	return false;
    for (int i = 0; i < count; ++i) {
	const int face = 2*i;
	const auto &uv = fit.uv[face];
	const auto mid = uv[1]+0.5*(uv[2]-uv[1]);
	const auto &a = points[faces[face][1]];
	const auto p = a+0.5*(points[faces[face][2]]-a);
	if (p.DistanceTo(fit.brep.m_F[fit.face[face]].PointAt(mid.x,mid.y)) > seam_tol)
	    return false;
    }
    return true;
}


bool
test_spherical()
{
    ON_Brep seed;
    if (!brep_cobb_sphere(seed) || !seed.IsSolid() || !seed.IsValid() ||
	    seed.m_F.Count() != 6 || seed.m_E.Count() != 12 || seed.m_V.Count() != 8)
	return false;
    for (int i = 0; i < seed.m_E.Count(); ++i)
	if (seed.m_E[i].m_ti.Count() != 2)
	    return false;
    if (!brep_cobb_sphere(seed,true) || seed.IsSolid() || seed.m_E.Count() != 24)
	return false;

    // Subdivide an octahedron on a translated sphere. Every direction
    // already has the correct correspondence, including chart corners.
    using Tri = std::array<int,3>;
    using V = ON_3dVector;
    std::vector<V> v{V::XAxis,V::YAxis,-V::XAxis,-V::YAxis,V::ZAxis,-V::ZAxis};
    std::vector<Tri> faces;
    for (int i = 0; i < 4; ++i) {
	faces.push_back({4,i,(i+1)%4});
	faces.push_back({5,(i+1)%4,i});
    }
    for (int pass = 0; pass < 3; ++pass) {
	std::map<std::pair<int,int>,int> mids;
	std::vector<Tri> next;
	for (const auto &t : faces) {
	    Tri m;
	    for (int j = 0; j < 3; ++j) {
		int a = t[j], b = t[(j+1)%3];
		auto entry = mids.emplace(std::minmax(a,b),int(v.size()));
		if (entry.second) {
		    V d = v[a]+v[b];
		    d.Unitize();
		    v.push_back(d);
		}
		m[j] = entry.first->second;
	    }
	    for (int j = 0; j < 3; ++j)
		next.push_back({t[j],m[j],m[(j+2)%3]});
	    next.push_back(m);
	}
	faces.swap(next);
    }
    const ON_3dPoint center(2,3,-1);
    std::vector<ON_3dPoint> p;
    for (const auto &d : v)
	p.push_back(center+d);
    brep_spherical_result report;
    ON_Brep b;
    constexpr size_t seed_budget = 150;
    if (!brep_fit_spherical(b,p,faces,0.1,seed_budget,report) || !b.IsSolid() ||
	    report.levels.size() != 1 || report.levels.front().vertex_error > seam_tol)
	return false;
    for (int i = 0; i < b.m_V.Count(); ++i)
	if (!NEAR_EQUAL(center.DistanceTo(b.m_V[i].Point()),1.0,seam_tol))
	    return false;

    // The tighter sphere fit needs bicubic tiles. Their independent
    // transverse derivatives used to differ by almost twenty degrees.
    constexpr double sphere_limit = 0.0125, max_jump = 5*DEG2RAD;
    constexpr int edge_samples = 64;
    constexpr size_t fit_budget = 50000;
    if (!brep_fit_spherical(b,p,faces,sphere_limit,fit_budget,report) ||
	    report.levels.size() < 2 || report.levels.back().peak > sphere_limit ||
	    report.levels.back().reversed || b.m_F.Count() != 6 ||
	    !b.IsValid() || !b.IsSolid() || !check_trim_edges(b,true,edge_samples))
	return false;
    for (int i = 0; i < b.m_E.Count(); ++i) {
	const auto &e = b.m_E[i];
	for (int j = 0; j < edge_samples; ++j) {
	    const double f = (j+0.5)/edge_samples;
	    V normal[2];
	    for (int side = 0; side < 2; ++side) {
		const auto &t = b.m_T[e.m_ti[side]];
		const auto uv = t.PointAt(t.Domain().ParameterAt(t.m_bRev3d ? 1-f : f));
		normal[side] = t.Face()->NormalAt(uv.x,uv.y);
	    }
	    if (!(normal[0]*normal[1] >= std::cos(max_jump)))
		return false;
	}
    }

    // A localized bump requires more than the rational sphere.
    // Neither a short budget nor an open mesh may replace b.
    constexpr double bump_limit = 0.06;
    p[4] += 0.3*V::ZAxis;
    if (brep_fit_spherical(b,p,faces,bump_limit,seed_budget,report) || !b.IsSolid() ||
	    b.m_F.Count() != 6 || report.levels.size() != 1)
	return false;
    // The looser tolerance admits a net smaller than even six
    // full bicubic tiles. The budget counts retained rows.
    constexpr size_t compact_budget = 1000;
    if (!brep_fit_spherical(b,p,faces,bump_limit,compact_budget,report) ||
	    report.levels.size() < 2 || report.levels.back().controls > compact_budget ||
	    report.levels.back().peak > bump_limit || !b.IsSolid() || !b.IsValid())
	return false;

    // Check that partial reduction can leave nonuniform spans even
    // when a whole direction cannot be halved. Count the final nets
    // independently and retry with only that many controls.
    constexpr double stretch = 5, limit = 0.025;
    auto stretched = p;
    for (auto &pt : stretched)
	pt.x *= stretch;
    if (!brep_fit_spherical(b,stretched,faces,limit,fit_budget,report) ||
	    report.levels.back().peak > limit || report.levels.back().reversed ||
	    !b.IsValid() || !b.IsSolid() || !check_trim_edges(b,true,edge_samples))
	return false;
    bool nonuniform = false;
    size_t retained = 0;
    for (int i = 0; i < b.m_F.Count(); ++i) {
	const auto *s = ON_NurbsSurface::Cast(b.m_F[i].SurfaceOf());
	if (!s)
	    return false;
	retained += s->CVCount(0)*s->CVCount(1);
	for (int d : {0,1}) {
	    const int first = s->Degree(d);
	    const double width = s->Knot(d,first)-s->Knot(d,first-1);
	    for (int j = first+1; j <= s->KnotCount(d)-first; ++j) {
		const double span = s->Knot(d,j)-s->Knot(d,j-1);
		if (!(span > 0))
		    return false;
		nonuniform |= !NEAR_EQUAL(width,span,seam_tol);
	    }
	}
    }
    if (!nonuniform || retained != report.levels.back().controls ||
	    !brep_fit_spherical(b,stretched,faces,limit,retained,report) ||
	    report.levels.back().controls > retained || !b.IsValid() || !b.IsSolid())
	return false;

    // At this aspect ratio moving a seam is still competitive
    // with the reduced fixed-seam layout.
    constexpr double seam_stretch = 4.5;
    for (auto &pt : p)
	pt.x *= seam_stretch;
    if (!brep_fit_spherical(b,p,faces,limit,fit_budget,report) ||
	    report.levels.size() < 3 || b.m_F.Count() <= 6 || report.levels.back().peak > limit ||
	    report.levels.back().reversed || !b.IsSolid() || !b.IsValid() ||
	    !check_trim_edges(b,true,32))
	return false;
    size_t controls = 0;
    bool rectangular = false, split = false;
    for (int i = 0; i < b.m_F.Count(); ++i) {
	const auto &face = b.m_F[i];
	const auto *surface = ON_NurbsSurface::Cast(face.SurfaceOf());
	if (!surface)
	    return false;
	controls += surface->CVCount(0)*surface->CVCount(1);
	rectangular |= surface->CVCount(0) != surface->CVCount(1);
	split |= face.Loop(0)->TrimCount() > 4;
    }
    if (!rectangular || !split || controls != report.levels.back().controls)
	return false;
    // The initial map is radial. Verify that a seam actually moved,
    // while directions at three-chart junctions stayed pinned.
    ON_BoundingBox box;
    for (const auto &pt : p)
	box.Set(pt,true);
    const auto &map = report.directions;
    if (map.size() != p.size())
	return false;
    std::vector<V> radial(p.size());
    auto sector = [](const V &d) {
	const int axis = d.MaximumCoordinateIndex();
	return 2*axis+int(d[axis]>0);
    };
    std::vector<std::set<int>> incident(p.size());
    for (size_t i = 0; i < p.size(); ++i) {
	radial[i] = p[i]-box.Center();
	if (!radial[i].Unitize() || !NEAR_EQUAL(map[i].Length(),1.0,seam_tol))
	    return false;
    }
    for (const auto &t : faces) {
	if (!(map[t[0]]*ON_CrossProduct(map[t[1]],map[t[2]]) > 0))
	    return false;
	for (int i : t)
	    for (int j : t)
		incident[i].insert(sector(radial[j]));
    }
    bool crossed = false, junction = false;
    for (size_t i = 0; i < p.size(); ++i) {
	if (!incident[i].count(sector(map[i])))
	    return false;
	if (incident[i].size() > 2) {
	    junction = true;
	    if ((map[i]-radial[i]).Length() > seam_tol)
		return false;
	}
	crossed |= sector(map[i]) != sector(radial[i]);
    }
    if (!crossed || !junction)
	return false;
    // This budget excludes the relaxed net. The original map
    // still admits a different valid layout with fewer controls.
    const auto retry_budget = controls-1;
    if (!brep_fit_spherical(b,p,faces,limit,retry_budget,report) ||
	    report.levels.back().controls > retry_budget ||
	    report.levels.back().peak > limit || report.levels.back().reversed ||
	    report.directions.size() != radial.size() || !b.IsValid() ||
	    !b.IsSolid() || !check_trim_edges(b,true,32))
	return false;
    for (size_t i = 0; i < p.size(); ++i)
	if ((report.directions[i]-radial[i]).Length() > seam_tol)
	    return false;
    const int saved = b.m_F.Count();
    if (brep_fit_spherical(b,p,faces,limit,compact_budget,report) ||
	    b.m_F.Count() != saved || !b.IsSolid())
	return false;
    faces.pop_back();
    return !brep_fit_spherical(b,p,faces,bump_limit,fit_budget,report) &&
	report.directions.empty() && b.IsSolid();
}


bool
test_supports()
{
    using Tri = std::array<int,3>;
    using Point = ON_3dPoint;
    std::vector<Point> p;
    std::vector<Tri> faces;
    constexpr int side = 5;
    constexpr int mid = side/2;
    for (int j = 0; j < side; ++j) {
	for (int i = 0; i < side; ++i) {
	    p.emplace_back(i-mid,j-mid,0);
	    if (!i || !j)
		continue;
	    const int v = side*j+i;
	    faces.push_back({v-side-1,v-side,v});
	    faces.push_back({v-side-1,v,v-1});
	}
    }

    std::vector<brep_surface_region> patches;
    constexpr double limit = 0.1;
    constexpr double relaxed = limit/4;
    constexpr double crease = 35;
    brep_region_joints joints;
    auto fit = [&](double budget) {
	if (!brep_fit_regions(p,faces,limit,budget,crease,patches,&joints) ||
		!check_sewn(joints,p,faces,limit,budget,false))
	    return false;
	std::set<int> covered;
	for (const auto &r : patches) {
	    if (r.bound > limit || r.vertex_error > budget+seam_tol ||
		    r.vertices.size() != r.uv.size() || !r.surface.IsValid() ||
		    2*r.vertices.size() != r.triangles.size()+r.rim_size+2)
		return false;
	    std::map<int,ON_2dPoint> uv;
	    for (size_t i = 0; i < r.vertices.size(); ++i)
		uv.emplace(r.vertices[i],r.uv[i]);
	    for (int id : r.triangles) {
		if (id < 0 || size_t(id) >= faces.size() || !covered.insert(id).second)
		    return false;
		const auto &t = faces[id];
		for (int i = 0; i < 3; ++i) {
		    const int a = t[i], b = t[(i+1)%3];
		    if (!uv.count(a) || !uv.count(b))
			return false;
		    const auto x = uv[a], m = x+0.5*(uv[b]-x);
		    const Point ref = p[a]+0.5*(p[b]-p[a]);
		    if (r.surface.PointAt(x.x,x.y).DistanceTo(p[a]) > r.vertex_error+seam_tol ||
			    r.surface.PointAt(m.x,m.y).DistanceTo(ref) > r.bound+seam_tol)
			return false;
		}
	    }
	}
	return covered.size() == faces.size();
    };

    // The omitted corner makes a concave rim, with no rectangular grid
    // covering it without extending beyond the supplied triangles.
    const auto full = faces;
    faces.resize(faces.size()-2);
    if (!fit(0) || patches.size() != 1 || patches[0].rim_size != 4*(side-1)) {
	bu_log("Expected one concave planar support, got %zu regions\n", patches.size());
	return false;
    }
    faces = full;
    for (auto &v : p)
	v.z = std::abs(v.x);
    if (!fit(relaxed) || patches.size() != 2) {
	bu_log("Expected two supports across the ridge, got %zu regions\n", patches.size());
	return false;
    }
    for (const auto &r : patches) {
	int ridge = 0;
	for (size_t i = 0; i < r.rim_size; ++i)
	    if (ZERO(p[r.vertices[i]].x))
		++ridge;
	if (ridge != side)
	    return false;
    }

    // An affine UV graph can span the entire gently warped sheet
    // even with a noisy interior sample and pinned outer edges.
    for (auto &v : p)
	v.z = relaxed*v.x*v.y;
    p[p.size()/2].z += relaxed/2;
    if (!fit(0) || patches.size() < 2) {
	bu_log("Expected exact interpolation to split the noisy sheet\n");
	return false;
    }
    if (!fit(relaxed) || patches.size() != 1 || !(patches[0].vertex_error > seam_tol)) {
	bu_log("Expected one relaxed support, got %zu regions\n", patches.size());
	return false;
    }

    // A failed request must leave the last valid result intact.
    faces.push_back(faces.front());
    return !brep_fit_regions(p,faces,limit,relaxed,crease,patches,&joints) &&
	joints.brep.m_F.Count() == 1 && joints.brep.IsValid() &&
	patches.size() == 1 && patches.front().triangles.size() == full.size() &&
	!brep_fit_regions(p,full,limit,2*limit,crease,patches);
}

} // namespace

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 2)
	return 1;
    if (BU_STR_EQUAL(argv[1], "regions"))
	return test_supports() && test_sewn_shell() && test_spherical() ? 0 : 1;
    if (BU_STR_EQUAL(argv[1], "junction"))
	return test_junction() && test_loft_rails() && test_right_angle_limit() && test_sharp_box() && test_route() && test_joint_rows() && test_joint_tangents() &&
	    test_trimmed_grid() && test_grid_removal() && test_loft_reduction() && test_strip_reduction() ? 0 : 1;
    if (BU_STR_EQUAL(argv[1], "patch"))
	return test_patch() && test_rational() && test_disk() && test_triangle_seed() && test_disk_seed()
	    && test_chart_subdivisions() && test_quad_seed() && test_transitions()
	    && test_transition_grid() && test_vertex_smoothing() && test_region() && test_trimmed_quadratic()
	    && test_trimmed_strip() && test_adaptive_graph() && test_tensor_spacing()
	    && test_full_tensor() && test_chart_union() && test_rotated_union()
	    && test_freeform_union() && test_freeform_maps()
	    && test_crossing() && test_crossed_knots() && test_continuity() ? 0 : 1;
    if (BU_STR_EQUAL(argv[1], "ellipsoid"))
	return fit_network(Layout::ellipsoid) ? 0 : 1;
    if (BU_STR_EQUAL(argv[1], "torus"))
	return fit_network(Layout::torus) && fit_network(Layout::smooth_torus) ? 0 : 1;
    return 1;
}
