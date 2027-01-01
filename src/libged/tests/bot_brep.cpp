/*                     B O T _ B R E P . C P P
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

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "bu/app.h"
#include "bu/file.h"
#include "raytrace.h"
#include "rt/primitives/brep.h"
#include "brep.h"
#include "brep/assembly.h"
#include "wdb.h"
#include "ged.h"
#include "../bot/brep_local.h"


constexpr double grid_size = 100;
constexpr int graded_cells = 4;

static double
graded_coordinate(int i, int cells)
{
    const double x = double(i)/cells;
    return x*(1+x)/2;
}

// Trace two disconnected chart interiors on one shell. Each side
// spans two input triangles. The side faces must stay outside the cut.
static bool
check_chart_trace()
{
    constexpr double tol = ON_ZERO_TOLERANCE;
    const ON_3dPoint corners[] = {ON_3dPoint(0,0,0),ON_3dPoint(1,0,0),ON_3dPoint(1,1,0),ON_3dPoint(0,1,0),
	ON_3dPoint(0,0,1),ON_3dPoint(1,0,1),ON_3dPoint(1,1,1),ON_3dPoint(0,1,1)};
    ON_Brep box;
    if (!ON_BrepBox(corners, &box))
	return false;
    bot_shell mesh, part;
    mesh.points.assign(corners, corners+8);
    mesh.faces = {{0,2,1},{0,3,2},{4,5,6},{4,6,7}};
    for (int i = 0; i < 4; ++i) {
	const int j = (i+1)%4;
	mesh.faces.push_back({i,j,j+4});
	mesh.faces.push_back({i,j+4,i+4});
    }
    // ON_BrepBox numbers the bottom and top faces 4 and 5.
    bot_chart_trace trace;
    if (!trace.build(mesh) || !trace.extract(part, box, {4,5}, tol) || part.faces.size() != 4)
	return false;
    for (const auto &t : part.faces)
	for (int v : t)
	    if (!EQUAL(part.points[v].z, part.points[t[0]].z))
		return false;

    // A trim can also isolate just one kite of the upper triangle.
    // Its interior corner is the centroid, not an input vertex.
    const ON_3dPoint kite[] = {ON_3dPoint(0,0,0),ON_3dPoint(3,0,0),ON_3dPoint(2,2,0),ON_3dPoint(0,3,0),
	ON_3dPoint(0,0,1),ON_3dPoint(3,0,1),ON_3dPoint(2,2,1),ON_3dPoint(0,3,1)};
    ON_Brep cut;
    bot_shell tetra, tile;
    tetra.points = {ON_3dPoint(0,0,1),ON_3dPoint(6,0,1),ON_3dPoint(0,6,1),ON_3dPoint(0,0,0)};
    tetra.faces = {{0,1,2},{0,3,1},{1,3,2},{2,3,0}};
    bot_chart_trace split;
    if (!ON_BrepBox(kite, &cut) || !split.build(tetra) ||
	    !split.extract(tile, cut, {5}, tol) || tile.faces.size() != 2)
	return false;
    double twice_area = 0;
    for (const auto &t : tile.faces) {
	const auto &p = tile.points;
	twice_area += ON_CrossProduct(p[t[1]]-p[t[0]], p[t[2]]-p[t[0]]).z;
    }
    // Reject a cut with no source correspondence.
    bot_shell invalid;
    return EQUAL(twice_area, 12.0) && !split.extract(invalid, box, {5}, tol);
}


// Same face and control counts, different perimeters. A winning net's
// score must follow the geometry, including the unmeasured first winner.
static bool
check_chart_scores()
{
    ON_Brep a, b, invalid;
    ON_PlaneSurface plane(ON_Plane::World_xy);
    auto rectangle = [&](ON_Brep &shell, double width) {
	ON_NurbsSurface surface;
	return plane.SetExtents(0,ON_Interval(0,width),true) &&
	    plane.SetExtents(1,ON_Interval(0,1),true) &&
	    plane.GetNurbForm(surface) && shell.NewFace(surface);
    };
    if (!rectangle(a,1) || !rectangle(b,2) || !invalid.NewFace(plane))
	return false;
    bot_chart_net best{a,ON_ZERO_TOLERANCE}, trial{b,ON_ZERO_TOLERANCE};
    if (!best.measure(false) || !ZERO(best.cost.perimeter_norm) ||
	    !best.measure(true) || !NEAR_EQUAL(best.cost.perimeter_norm,4,ON_ZERO_TOLERANCE))
	return false;
    best.replace(trial);
    if (best.cost.faces || !best.measure(true) ||
	    !NEAR_EQUAL(best.cost.perimeter_norm,6,ON_ZERO_TOLERANCE))
	return false;
    if (!trial.measure(false))
	return false;
    best.replace(trial);
    if (!best.cost.faces || !ZERO(best.cost.perimeter_norm) || !best.measure(false) ||
	    !best.measure(true) || !NEAR_EQUAL(best.cost.perimeter_norm,6,ON_ZERO_TOLERANCE))
	return false;

    // A non-NURBS face fails after the scorer has set its face count.
    // A second attempt must not mistake partial output for a cached fit.
    bot_chart_net rejected{invalid,ON_ZERO_TOLERANCE};
    return !rejected.measure(false) && !rejected.measure(false);
}

// Doubling the face count along both grid directions halves a
// typical patch width. A tie must keep the incumbent.
static bool
check_chart_cost()
{
    bot_loft_result sheet;
    sheet.qualifying = bot_loft_result::majority_threshold;
    if (sheet.majority())
	return false;
    sheet.qualifying += bot_loft_result::minimum_panel;
    if (!sheet.majority() || sheet.prefer_panels(6,7) || !sheet.prefer_panels(7,8) ||
	    !sheet.prefer_panels(6,5))
	return false;
    const ON_3dVector x(1,0,0), y(0,1,0);
    auto junction = [](const std::vector<ON_3dVector> &rays) {
	brep_seam_score score;
	score.junction(rays);
	return score;
    };
    if (junction({x,-x,y}).ends != 1 || junction({x,-x,y,-y}).ends ||
	    junction({x,-x,y,y}).ends != 2 || junction({x,-x}).bends || !junction({x,y}).bends)
	return false;
    const bot_chart_cost current{{4, 100, 20, 4, 1, 24, 3, 2}};
    auto routed = current;
    --routed.bends;
    if (!routed.straighter(current,ON_ZERO_TOLERANCE))
	return false;
    ++routed.ends;
    if (routed.straighter(current,ON_ZERO_TOLERANCE))
	return false;
    routed = current;
    --routed.ends;
    ++routed.perimeter_norm;
    if (routed.straighter(current,ON_ZERO_TOLERANCE))
	return false;
    auto compact = current;
    compact.perimeter_norm = 20;
    if (!compact.improves_shape(current,ON_ZERO_TOLERANCE))
	return false;
    ++compact.ends;
    if (compact.improves_shape(current,ON_ZERO_TOLERANCE))
	return false;
    bot_chart_cost trial{{16, 90, 10, 3, 1}};
    auto better = [&]() { return trial.improves(current,ON_ZERO_TOLERANCE,120,true); };
    if (better())
	return false;
    trial.length = 9;
    if (!better() || trial.improves(current,ON_ZERO_TOLERANCE,120,false))
	return false;
    trial.controls = current.controls;
    if (better())
	return false;
    trial.controls = 90;
    trial.obtuse_length = 2;
    if (better())
	return false;
    trial.obtuse_length = 1;
    trial.integral = 5;
    return !better();
}

constexpr int fine_cells = 12;

static double
wave(double u, double v)
{
    return std::sin(4*u)*std::sin(3*v)*0.25;
}

// The same lattice exercises exact tensor reduction, a protected
// ridge between two curved sheets, and smooth nonplanar joints.
static bool
grid(struct rt_wdb *db, const char *name, int cells, double (*height)(double, double), bool graded = false)
{
    std::vector<fastf_t> points;
    std::vector<int> triangles;
    auto parameter = [&](int i) {
	return graded ? graded_coordinate(i,cells) : double(i)/cells;
    };
    for (int i = 0; i <= cells; ++i) {
	for (int j = 0; j <= cells; ++j) {
	    const double u = parameter(i), v = parameter(j);
	    points.insert(points.end(), {grid_size*u, grid_size*v, grid_size*height(u,v)});
	    if (i == cells || j == cells)
		continue;
	    const int a = i*(cells+1)+j, b = a+cells+1;
	    triangles.insert(triangles.end(), {a,b,b+1, a,b+1,a+1});
	}
    }
    return mk_bot(db, name, RT_BOT_SURFACE, RT_BOT_UNORIENTED, 0,
	    points.size()/3, triangles.size()/3, points.data(), triangles.data(), NULL, NULL) == 0;
}


constexpr double radius = 100;

// Subdivide an octahedron and project edge midpoints back to the sphere.
static bool
sphere(struct rt_wdb *wdb, std::vector<ON_3dVector> &p)
{
    using Tri = std::array<int,3>;
    for (int axis : {0,1,2}) {
	for (int sign : {-1,1}) {
	    ON_3dVector v(0,0,0);
	    v[axis] = sign*radius;
	    p.push_back(v);
	}
    }
    std::vector<Tri> faces;
    for (int a : {0,1})
	for (int b : {2,3})
	    for (int c : {4,5})
		faces.push_back(ON_CrossProduct(p[a],p[b])*p[c] > 0 ? Tri{a,b,c} : Tri{b,a,c});
    constexpr int levels = 3;
    for (int level = 0; level < levels; ++level) {
	std::map<std::pair<int,int>,int> split;
	auto mid = [&](int i, int j) {
	    auto it = split.emplace(std::minmax(i,j),int(p.size()));
	    if (it.second) {
		ON_3dVector v = p[i]+p[j];
		v.Unitize();
		p.push_back(radius*v);
	    }
	    return it.first->second;
	};
	std::vector<Tri> next;
	for (const auto &t : faces) {
	    int a = mid(t[0],t[1]), b = mid(t[1],t[2]), c = mid(t[2],t[0]);
	    next.insert(next.end(),{{t[0],a,c},{t[1],b,a},{t[2],c,b},{a,b,c}});
	}
	faces.swap(next);
    }
    std::vector<fastf_t> coords;
    std::vector<int> indices;
    for (const auto &v : p)
	coords.insert(coords.end(),{v.x,v.y,v.z});
    for (const auto &f : faces)
	indices.insert(indices.end(),f.begin(),f.end());
    auto write = [&](const char *name) {
	return mk_bot(wdb,name,RT_BOT_SOLID,RT_BOT_CCW,0,coords.size()/3,indices.size()/3,
		coords.data(),indices.data(),nullptr,nullptr) == 0;
    };
    if (!write("sphere.bot"))
	return false;
    // Add a disjoint tetrahedron to check per-shell layout selection.
    const int start = int(p.size());
    coords.insert(coords.end(), {2*radius,0,0, 3*radius,0,0, 2*radius,radius,0, 2*radius,0,radius});
    for (int i : {0,2,1, 0,1,3, 1,2,3, 0,3,2})
	indices.push_back(start+i);
    return write("mixed.bot");
}

// An open extrusion with unequal profiles, two sharp rails and
// reversed traversal on the back. Each side spans a shallow ridge.
static constexpr int paired_bands = 4, split_bands = 8;
static constexpr double paired_chord = 100, paired_span_length = 200, paired_upper = 10, paired_lower = -15;

static bool
paired_sheet(rt_wdb *db, bool split)
{
    constexpr int sides = 4;
    std::vector<fastf_t> coords;
    std::vector<int> indices;
    // Vary just one cross section near the end. Refinement needed
    // to follow the sloping triangles should stop in the extrusion.
    const int bands = split ? split_bands : paired_bands;
    constexpr double rise = 8;
    for (int i = 0; i <= bands; ++i) {
	const double y = paired_span_length*(split ? double(i)/bands : graded_coordinate(i,bands));
	const double upper = paired_upper+(split && i == bands-1 ? rise : 0);
	const double lower = split ? -upper : paired_lower;
	coords.insert(coords.end(),{0,y,0, paired_chord/2,y,upper, paired_chord,y,0, paired_chord/2,y,lower});
	if (i == bands)
	    break;
	for (int j = 0; j < sides; ++j) {
	    int a = sides*i+j, b = sides*i+(j+1)%sides;
	    indices.insert(indices.end(),{a,b,b+sides,a,b+sides,a+sides});
	}
    }
    return !mk_bot(db,split ? "variable" : "paired",RT_BOT_SURFACE,RT_BOT_CCW,0,coords.size()/3,indices.size()/3,
	    coords.data(),indices.data(),nullptr,nullptr);
}

constexpr int ring_sectors = 24;
constexpr double sleeve_radius = 30, sleeve_spacing = 20;

// On the three-ring fixture the fine vertices line up with
// either a coarse vertex or a coarse edge midpoint. Along each
// such generator the source is two straight segments. Check the
// common parameterization between stations, including both rims.
static bool
check_unequal_section(const ON_BrepFace &face)
{
    if (face.Degree(0) != 2 || face.Degree(1) != 3 || face.SpanCount(1) < 2)
	return false;
    constexpr double relative_limit = 0.002;
    const double diameter = 2*sleeve_radius;
    const double limit = relative_limit*std::hypot(diameter,diameter,2*sleeve_spacing);
    constexpr int steps = 8;
    for (int i = 0; i < ring_sectors; ++i) {
	const double u = double(i)/ring_sectors;
	auto low = face.PointAt(u,0), high = face.PointAt(u,1);
	const bool reversed = low.z > high.z;
	if (reversed)
	    std::swap(low,high);
	const ON_3dPoint middle(high.x,high.y,sleeve_spacing);
	if (!NEAR_ZERO(low.z,ON_ZERO_TOLERANCE) ||
		!NEAR_ZERO(high.z-2*sleeve_spacing,ON_ZERO_TOLERANCE) ||
		!NEAR_ZERO(std::hypot(high.x,high.y)-sleeve_radius,ON_ZERO_TOLERANCE))
	    return false;
	for (int j = 0; j <= 2*steps; ++j) {
	    const double t = double(j)/steps;
	    const auto source = t <= 1 ? low+t*(middle-low) : middle+(t-1)*(high-middle);
	    const auto fitted = face.PointAt(u,reversed ? 1-t/2 : t/2);
	    if (!(fitted.DistanceTo(source) <= limit))
		return false;
	}
    }
    return true;
}

// A change in sampling leaves a strip of triangular transitions
// between a long sleeve and a two-row band. Absorbing the short
// band here would make the result more expensive.
static bool
transition_sleeve(rt_wdb *db, const char *name, int lower, int upper, double offset = 0, int coarse_end = 0)
{
    constexpr int coarse = ring_sectors/2, fine = 2*coarse;
    std::vector<fastf_t> points;
    std::vector<int> triangles;
    int prev = 0, n = 0;
    for (int i = 0; i < lower+upper; ++i) {
	const int start = int(points.size()/3);
	const int m = (i < lower || i >= lower+upper-coarse_end) ? coarse : fine;
	// A slight barrel profile avoids right angles at the caps.
	constexpr double barrel_rise = 1;
	const double ring_radius = sleeve_radius + (offset > 0 && i && i+1 < lower+upper ? barrel_rise : 0);
	for (int j = 0; j < m; ++j) {
	    double t = M_2PI*j/m;
	    if (i+1 == lower+upper)
		t += offset*std::sin(2*t);
	    points.insert(points.end(),{ring_radius*std::cos(t),ring_radius*std::sin(t),i*sleeve_spacing});
	}
	// Advance the smaller of the two next azimuths.
	int x = 0, y = 0;
	while (i && (x < n || y < m)) {
	    const int a = prev+x%n, b = start+y%m;
	    if ((x+1)*m <= (y+1)*n) {
		++x;
		triangles.insert(triangles.end(),{a,prev+x%n,b});
	    } else {
		++y;
		triangles.insert(triangles.end(),{a,start+y%m,b});
	    }
	}
	prev = start;
	n = m;
    }
    if (offset > 0) {
	// Break ring pairing without changing the side geometry.
	const int d = int(points.size()/3);
	const int *last = triangles.data()+triangles.size()-3;
	const int a = last[0], b = last[1], c = last[2];
	for (int j = 0; j < 3; ++j)
	    points.push_back((points[3*a+j]+points[3*b+j]+points[3*c+j])/3);
	triangles.back() = d;
	triangles.insert(triangles.end(),{b,c,d,c,a,d});
    }
    const int cap = int(points.size()/3);
    points.insert(points.end(),{0,0,0,0,0,(lower+upper-1)*sleeve_spacing});
    for (int j = 0; j < coarse; ++j)
	triangles.insert(triangles.end(),{(j+1)%coarse,j,cap});
    for (int j = 0; j < n; ++j)
	triangles.insert(triangles.end(),{prev+j,prev+(j+1)%n,cap+1});
    return !mk_bot(db,name,RT_BOT_SOLID,RT_BOT_CCW,0,points.size()/3,triangles.size()/3,
	    points.data(),triangles.data(),nullptr,nullptr);
}



// A narrow waist makes the azimuth reverse on both rims. The
// two copies of the profile admit a common arclength parameter.
static bool
waisted_prism(rt_wdb *db)
{
    constexpr int samples = 64;
    constexpr double length = 30, neck = 2, widening = 25, height = 20;
    std::vector<fastf_t> points;
    std::vector<int> triangles;
    for (int end : {0,1}) {
	for (int j = 0; j < samples; ++j) {
	    const double t = M_2PI*j/samples, x = std::cos(t);
	    points.insert(points.end(),{length*x,(neck+widening*x*x)*std::sin(t),height*end});
	}
	// Triangulate between opposite samples, avoiding a fan
	// which would cross the reentrant part of the boundary.
	for (int j = 0; j < samples/2; ++j) {
	    const int a = end*samples+j, b = end*samples+(samples-j)%samples;
	    const int c = a+1, d = (end+1)*samples-j-1;
	    if (a != b)
		triangles.insert(triangles.end(),{a,end ? d : b,end ? b : d});
	    if (c != d)
		triangles.insert(triangles.end(),{a,end ? c : d,end ? d : c});
	}
    }
    for (int i = 0; i < samples; ++i) {
	const int j = (i+1)%samples;
	triangles.insert(triangles.end(),{i,j,samples+i,j,samples+j,samples+i});
    }
    return !mk_bot(db,"waist",RT_BOT_SOLID,RT_BOT_CCW,0,points.size()/3,triangles.size()/3,
	    points.data(),triangles.data(),nullptr,nullptr);
}

// Alternating diagonals preclude assuming a particular strip ordering.
// The first band needs refinement to meet the local radius allowance,
// even though the entire taper is well inside the diagonal budget.
constexpr int tube_sides = 8, tube_bands = 20;
constexpr double tube_neck = 2, tube_radius = 4.8, tube_pitch = 10;

static ON_3dPoint
tube_point(int i, int j, bool pole)
{
    const double r = !i ? tube_neck : (pole && i == tube_bands ? 0 : tube_radius);
    const double a = M_2PI*j/tube_sides;
    return ON_3dPoint(r*std::cos(a),r*std::sin(a),tube_pitch*i);
}

static bool
tube_mesh(rt_wdb *db, const char *name, bool pole, bool bend = false)
{
    std::vector<fastf_t> coords;
    std::vector<int> faces;
    for (int i = 0; i <= tube_bands; ++i) {
	for (int j = 0; j < tube_sides; ++j) {
	    auto p = tube_point(i,j,pole);
	    if (bend && i == tube_bands/2)
		p.x += tube_radius*0.1;
	    coords.insert(coords.end(),{p.x,p.y,p.z});
	    if (i == tube_bands)
		continue;
	    const int l = i*tube_sides+j, h = i*tube_sides+(j+1)%tube_sides;
	    const int a = l+tube_sides, b = h+tube_sides;
	    if ((i+j)%2)
		faces.insert(faces.end(),{l,h,b,l,b,a});
	    else
		faces.insert(faces.end(),{l,h,a,h,b,a});
	}
    }
    size_t count = faces.size()/3;
    std::vector<fastf_t> thickness(count,2);
    auto *mode = bu_bitv_new(count);
    bool ok = !mk_bot(db,name,pole ? RT_BOT_SURFACE : RT_BOT_PLATE,RT_BOT_CCW,0,
	    coords.size()/3,count,coords.data(),faces.data(),pole ? nullptr : thickness.data(),pole ? nullptr : mode);
    bu_bitv_free(mode);
    return ok;
}

static bool
check_tube(const ON_Brep &b, bool pole, int degree)
{
    const auto &face = b.m_F[0];
    bool oriented = false, open = false;
    if (!b.IsManifold(&oriented,&open) || !oriented || !open ||
	    !face.IsClosed(0) || face.IsClosed(1) || face.IsSingular(2) != pole)
	return false;
    const double limit = 0.1*tube_neck*std::cos(M_PI/tube_sides);
    if (face.Degree(0) != degree || face.Degree(1) != 1 ||
	    face.SpanCount(0) != (degree > 1 ? tube_sides : 4*tube_sides))
	return false;
    constexpr int samples = 32;
    // In the relaxed fit, an interior ring on the straight section
    // has a common derivative at every rail, including the seam.
    if (degree == 3) {
	const double mid = tube_bands*0.5;
	for (int j = 0; j < tube_sides; ++j) {
	    ON_3dPoint pt;
	    ON_3dVector left, right, dv;
	    if (!face.Ev1Der(j,mid,pt,right,dv,1) ||
		    !face.Ev1Der(j ? j : tube_sides,mid,pt,left,dv,2) ||
		    (left-right).Length() > ON_ZERO_TOLERANCE)
		return false;
	    const auto a = tube_point(tube_bands/2,j,pole);
	    const auto edge = tube_point(tube_bands/2,(j+1)%tube_sides,pole)-a;
	    const double budget = limit*tube_radius/tube_neck;
	    for (int x = 0; x <= samples; ++x) {
		const double u = double(x)/samples;
		if (face.PointAt(j+u,mid).DistanceTo(a+edge*u) > budget)
		    return false;
	    }
	}
    }
    // Check both sides of both diagonal orientations. Protected
    // sector boundaries must interpolate the source exactly.
    for (int j = 0; j < tube_sides; ++j) {
	const int k = (j+1)%tube_sides;
	const auto a = tube_point(0,j,pole), c = tube_point(1,k,pole);
	const auto p = tube_point(0,k,pole), q = tube_point(1,j,pole);
	for (int y = 0; y <= samples; ++y) {
	    const double v = double(y)/samples;
	    for (int x = 0; x <= samples; ++x) {
		const double u = double(x)/samples;
		const double w = j%2 ? std::min(u,v) : std::max(0.0,u+v-1);
		const auto src = a+(p-a)*(u-w)+(q-a)*(v-w)+(c-a)*w;
		const bool edge = !y || (degree < 3 && (!x || x == samples || y == samples));
		if (face.PointAt(j+u,v).DistanceTo(src) > (edge ? ON_ZERO_TOLERANCE : limit))
		    return false;
	    }
	}
	for (int i : {0,tube_bands})
	    if (face.PointAt(j,i).DistanceTo(tube_point(i,j,pole)) > ON_ZERO_TOLERANCE)
		return false;
    }
    return true;
}

// Use the same transverse sampling on an open sleeve and a rounded
// cap. The cap includes a window away from the pole and both inputs
// have a seam crossing the source numbering.
static bool
periodic_mesh(rt_wdb *db, const char *name)
{
    const bool cap = BU_STR_EQUAL(name,"cap");
    const bool sector = BU_STR_EQUAL(name,"sector");
    const bool pointed = BU_STR_EQUAL(name,"pointed");
    const bool solid = pointed || BU_STR_EQUAL(name,"plug");
    const bool flat_end = solid || BU_STR_EQUAL(name,"blunt");
    constexpr int sectors = ring_sectors, bands = 8;
    constexpr double width = 50;
    const double length = sector || flat_end ? 200 : 150;
    const int columns = sector ? 3*sectors/4+1 : sectors;
    std::vector<fastf_t> coords;
    std::vector<int> indices;
    for (int i = 0; i <= bands; ++i) {
	double r = 1-double(i)/bands;
	double rad = sector ? width : width*(cap ? r : (1+r)*0.5);
	for (int j = 0; j < columns; ++j) {
	    double a = M_2PI*j/sectors;
	    coords.insert(coords.end(), {rad*std::cos(a),rad*std::sin(a),length*(cap ? 1-r*r : 1-r)});
	    if (cap && i == bands)
		break;
	    if (i == bands || (cap && i == 2 && j == 0) || (sector && j+1 == columns))
		continue;
	    int l = columns*i+j, h = columns*i+(j+1)%columns;
	    if (cap && i+1 == bands)
		indices.insert(indices.end(),{l,h,bands*sectors});
	    else
		indices.insert(indices.end(),{l,h,h+columns,l,h+columns,l+columns});
	}
    }
    if (flat_end) {
	// The flat cap has a sharp rim. Extending the tip by one
	// radius instead makes the shared rim smooth and curved.
	int tip = int(coords.size()/3);
	coords.insert(coords.end(), {0,0,pointed ? length+width : length});
	for (int j = 0; j < sectors; ++j)
	    indices.insert(indices.end(), {bands*sectors+j,bands*sectors+(j+1)%sectors,tip});
    }
    if (solid) {
	const int bottom = int(coords.size()/3);
	coords.insert(coords.end(), {0,0,0});
	for (int j = 0; j < sectors; ++j)
	    indices.insert(indices.end(), {(j+1)%sectors,j,bottom});
    }
    return !mk_bot(db,name,solid ? RT_BOT_SOLID : RT_BOT_SURFACE,RT_BOT_CCW,0,coords.size()/3,indices.size()/3,
	    coords.data(),indices.data(),nullptr,nullptr);
}

static bool
inputs(const char *path, std::vector<ON_3dVector> &vertices_on_sphere)
{
    struct rt_wdb *db = wdb_fopen(path);
    if (!db)
	return false;

    fastf_t vertices[] = {-10,-10,0, 10,-10,0, 10,10,0, -10,10,0, 0,0,10};
    int faces[] = {0,2,1, 0,3,2, 0,1,4, 1,2,4, 2,3,4, 3,0,4};
    fastf_t thickness[] = {2,2,2,2,2,2};
    auto *mode = bu_bitv_new(6);
    auto add = [&](const char *name, int kind, size_t count) {
	const bool plate = kind == RT_BOT_PLATE || kind == RT_BOT_PLATE_NOCOS;
	return mk_bot(db, name, kind, kind == RT_BOT_SURFACE ? RT_BOT_UNORIENTED : RT_BOT_CCW,
		0, 5, count, vertices, faces, plate ? thickness : NULL, plate ? mode : NULL) == 0;
    };
    bool ok = add("solid", RT_BOT_SOLID, 6) && add("open", RT_BOT_SOLID, 2)
	&& add("sheet", RT_BOT_SURFACE, 2) && add("skin", RT_BOT_SURFACE, 6)
	&& add("center", RT_BOT_PLATE, 2);
    // Two tetrahedra overlap without either box containing the other.
    // The near pair crosses by less than the default allowance, while
    // the deep pair requires changes well outside it.
    auto intersecting = [&](const char *name, double offset, int orientation, int kind) {
	fastf_t p[] = {0,0,0, 10,0,0, 0,10,0, 0,0,10,
	    offset,1,1, offset+10,1,1, offset,11,1, offset,1,11};
	int f[] = {0,2,1, 0,1,3, 1,2,3, 0,3,2, 4,6,5, 4,5,7, 5,6,7, 4,7,6};
	return !mk_bot(db,name,kind,orientation,0,8,8,p,f,nullptr,nullptr);
    };
    ok = ok && intersecting("near.bot",7.99,RT_BOT_UNORIENTED,RT_BOT_SOLID)
	&& intersecting("deep.bot",1,RT_BOT_UNORIENTED,RT_BOT_SOLID)
	&& intersecting("oriented.bot",1,RT_BOT_CCW,RT_BOT_SOLID)
	&& intersecting("surface.bot",1,RT_BOT_CCW,RT_BOT_SURFACE);
    // Three outward pyramids, deliberately marked unoriented.
    // Even depths are material, the middle shell bounds a void.
    std::vector<fastf_t> nested;
    std::vector<int> indices;
    for (double scale : {1.0,0.5,0.25}) {
	const int start = int(nested.size()/3);
	for (int j = 0; j < 5; ++j)
	    nested.insert(nested.end(),{scale*vertices[3*j],scale*vertices[3*j+1],
		    4+scale*(vertices[3*j+2]-4)});
	for (int v : faces)
	    indices.push_back(v+start);
    }
    ok = ok && !mk_bot(db,"nested",RT_BOT_SOLID,RT_BOT_UNORIENTED,0,nested.size()/3,
	    indices.size()/3,nested.data(),indices.data(),nullptr,nullptr);
    BU_BITSET(mode, 0);
    ok = ok && add("mixed", RT_BOT_PLATE, 2);
    for (int i = 1; i < 6; ++i)
	BU_BITSET(mode, i);
    ok = ok && add("append", RT_BOT_PLATE_NOCOS, 2) && add("closed", RT_BOT_PLATE, 6);
    thickness[1] = 1;
    ok = ok && add("vary", RT_BOT_PLATE, 2) && sphere(db, vertices_on_sphere) &&
	grid(db, "graded", graded_cells, [](double, double) { return 0.0; }, true) &&
	grid(db, "fold", 4, [](double u, double) { return std::abs(u-0.5); });
    // One coarse and one fine interval prevent simple ring pairing.
    // Offset the final ring on a longer tube to give the two rims
    // distinct angular breaks, about half a degree apart.
    constexpr double offset = 0.5*DEG2RAD;
    ok = ok && tube_mesh(db,"taper",true) && tube_mesh(db,"open_tube",false) &&
	tube_mesh(db,"bend",true,true);
    ok = ok && transition_sleeve(db,"transition",4,3) && transition_sleeve(db,"unequal",1,2) &&
	transition_sleeve(db,"offset",1,3,offset) && transition_sleeve(db,"rings",3,2) &&
	transition_sleeve(db,"retreat",1,3,M_PI/ring_sectors) && waisted_prism(db) &&
	transition_sleeve(db,"selective",5,5,0,2) &&
	periodic_mesh(db,"sleeve") && periodic_mesh(db,"cap") &&
	periodic_mesh(db,"plug") && periodic_mesh(db,"pointed") &&
	periodic_mesh(db,"sector") && periodic_mesh(db,"blunt") &&
	paired_sheet(db,false) && paired_sheet(db,true);
    ok = ok && grid(db, "ripples", 4, [](double u, double v) {
		return 0.08*std::sin(M_2PI*u)*std::sin(M_2PI*v);
	    }) && grid(db, "saddle", 4, [](double u, double v) { return u*v; }) &&
	grid(db, "ridge", 4, [](double u, double v) { return std::abs(u-0.5)+u*v*0.02; }) &&
	grid(db, "waves", 6, wave) && grid(db, "coarse", 4, wave) &&
	grid(db, "fine", fine_cells, wave);
    // One very narrow triangle runs back over a simple concave
    // outline. The same connectivity also makes a genuine bent tab.
    fastf_t rim[] = {0,0,0, 100,0,0, 100,100,0, 50,99.98,0.03, 0,100,0};
    int fan[] = {0,1,2, 0,2,4, 2,3,4};
    auto tab = [&](const char *name) {
	return !mk_bot(db,name,RT_BOT_SURFACE,RT_BOT_CCW,0,5,3,rim,fan,nullptr,nullptr);
    };
    ok = ok && tab("sliver");
    rim[10] = 105;
    rim[11] = 10;
    ok = ok && tab("flange");
    // Nonuniform sampling on a nearly planar panel with a free tab.
    // The long base of the tab must remain shared after the fit.
    fastf_t panel_points[] = {0,0,0, 30,10,0.05, 80,0,0, 100,0,0, 100,100,0,
	0,100,0, 15,70,-0.06, 0,10,0.01, 40,45,0.08, 50,105,10};
    int panels[] = {0,1,8, 1,2,8, 2,3,8, 3,4,8, 4,5,8, 5,6,8, 6,7,8, 7,0,8, 5,4,9};
    ok = ok && !mk_bot(db,"fan",RT_BOT_SURFACE,RT_BOT_CCW,0,10,9,panel_points,panels,nullptr,nullptr);
    bu_bitv_free(mode);
    wdb_close(db);
    return ok;
}


static bool
summary(struct ged *g, const std::string &path)
{
    if (db5_update_attribute(DB5_GLOBAL_OBJECT_NAME,"author","Example author",g->dbip) < 0 ||
	    db5_update_attribute(DB5_GLOBAL_OBJECT_NAME,"license","Example license",g->dbip) < 0)
	return false;
    // Parsing can reorder argv. Supply fresh arguments for each call.
    auto render = [&](const std::string &file, const char *name) {
	const char *args[] = {"bot","brep","--summary",file.c_str(),"-r","0","solid",name,nullptr};
	bu_vls_trunc(g->ged_result_str,0);
	return ged_exec(g,8,args);
    };
    const int ret = render(path,"illustrated.b");
    if (ret != BRLCAD_OK)
	return std::strstr(bu_vls_addr(g->ged_result_str),"unsupported in this build") &&
	    !db_lookup(g->dbip,"illustrated.b",LOOKUP_QUIET) && !bu_file_exists(path.c_str(),nullptr);

    constexpr unsigned char png[] = {137,80,78,71,13,10,26,10};
    unsigned char signature[sizeof(png)];
    FILE *file = std::fopen(path.c_str(),"rb");
    if (!file)
	return false;
    const bool valid = std::fread(signature,1,sizeof(png),file) == sizeof(png) &&
	!std::memcmp(signature,png,sizeof(png));
    std::fclose(file);
    const bool rejected = render(path,"reject") == BRLCAD_ERROR &&
	std::strstr(bu_vls_addr(g->ged_result_str),"new .png") &&
	!db_lookup(g->dbip,"reject",LOOKUP_QUIET);
    // The parent is a regular file. Rendering cannot create the PNG,
    // but the successfully saved B-Rep must remain in the database.
    const bool retained = render(path+"/child.png","retained.b") == BRLCAD_ERROR &&
	std::strstr(bu_vls_addr(g->ged_result_str),"Created retained.b") &&
	db_lookup(g->dbip,"retained.b",LOOKUP_QUIET);
    bu_file_delete(path.c_str());
    // Exercise direct span sampling and the remaining trimmed caps
    // together, including the mapping back to original face indices.
    const char *mixed[] = {"bot","brep","--summary",path.c_str(),"--layout","loft","plug","mixed.png.b",nullptr};
    const bool drawn = ged_exec(g,8,mixed) == BRLCAD_OK && bu_file_exists(path.c_str(),nullptr);
    bu_file_delete(path.c_str());
    return valid && rejected && retained && drawn;
}

static bool
commands(struct ged *g)
{
    const char *help[] = {"bot", NULL};
    if (ged_exec(g, 1, help) != BRLCAD_OK || !std::strstr(bu_vls_addr(g->ged_result_str), "brep ")) {
	bu_log("Missing brep in bot help: %s\n", bu_vls_addr(g->ged_result_str));
	return false;
    }

    auto run = [&](const char *src, const char *dest, bool success) {
	const char *av[] = {"bot", "brep", src, dest, NULL};
	bu_vls_trunc(g->ged_result_str, 0);
	if ((ged_exec(g, 4, av) == BRLCAD_OK) != success) {
	    bu_log("bot brep %s %s: %s\n", src, dest, bu_vls_addr(g->ged_result_str));
	    return false;
	}
	return true;
    };
    if (!run("near.bot", "near.b", true) ||
	    !std::strstr(bu_vls_addr(g->ged_result_str), "Intersection repair:") ||
	    !std::strstr(bu_vls_addr(g->ged_result_str), "clearance limits fitting") ||
	    !run("deep.bot", "reject", false) || !run("oriented.bot", "reject", false) ||
	    !run("surface.bot", "surface.b", true))
	return false;
    const char *fixed_modes[][2] = {{"-r", "0"}, {"--adaptive", "1"}};
    for (const auto &mode : fixed_modes) {
	const char *args[] = {"bot", "brep", mode[0], mode[1], "near.bot", "reject", NULL};
	bu_vls_trunc(g->ged_result_str, 0);
	if (ged_exec(g, 6, args) != BRLCAD_ERROR || db_lookup(g->dbip, "reject", LOOKUP_QUIET) ||
		!std::strstr(bu_vls_addr(g->ged_result_str), "self-intersects"))
	    return false;
    }
    auto layout = [&](const char *method, const char *src, const char *dest, const char *expected) {
	const char *av[] = {"bot", "brep", "--layout", method, "-r", "0.01", src, dest, NULL};
	bu_vls_trunc(g->ged_result_str, 0);
	const int rc = ged_exec(g, 8, av);
	if (!expected)
	    return rc == BRLCAD_ERROR && !db_lookup(g->dbip, dest, LOOKUP_QUIET);
	return rc == BRLCAD_OK && std::strstr(bu_vls_addr(g->ged_result_str), expected);
    };
    if (!layout("sphere", "sphere.bot", "sphere.explicit", "Spherical fit:") ||
	    !layout("sphere", "skin", "reject", NULL) ||
	    !layout("sphere", "center", "reject", NULL) ||
	    !layout("invalid", "solid", "reject", NULL))
	return false;
    for (const char *option : {"-a", "-r", "--adaptive"}) {
	const char *av[] = {"bot", "brep", "--layout", "sphere", option, "0", "sphere.bot", "reject", NULL};
	if (ged_exec(g, 8, av) != BRLCAD_ERROR || db_lookup(g->dbip, "reject", LOOKUP_QUIET))
	    return false;
    }
    for (const char *option : {"--no-exchanges","--no-regrowth","--no-coherence","--no-degree-reduction","--no-balance","--no-route","--skeleton"}) {
	const char *invalid[] = {"bot","brep","--layout","sphere",option,"sphere.bot","reject",NULL};
	if (ged_exec(g,7,invalid) != BRLCAD_ERROR || db_lookup(g->dbip,"reject",LOOKUP_QUIET))
	    return false;
    }
    const char *smooth_only[] = {"bot","brep","-s","--no-route","ripples","reject",NULL};
    if (ged_exec(g,6,smooth_only) != BRLCAD_ERROR || db_lookup(g->dbip,"reject",LOOKUP_QUIET))
	return false;
    const char *branch_conflict[] = {"bot","brep","--skeleton","--no-regrowth","ripples","reject",NULL};
    if (ged_exec(g,6,branch_conflict) != BRLCAD_ERROR || db_lookup(g->dbip,"reject",LOOKUP_QUIET))
	return false;
    const char *branches[] = {"bot","brep","--skeleton","ripples","branches.b",NULL};
    bu_vls_trunc(g->ged_result_str, 0);
    const int branch_result = ged_exec(g,5,branches);
    if (branch_result != BRLCAD_OK || !std::strstr(bu_vls_addr(g->ged_result_str),"Skeleton:"))
	return false;
    for (const char *option : {"--no-loft","--angle=45"}) {
	const char *dest = BU_STR_EQUAL(option,"--no-loft") ? "sliver.control" : "sliver.sharp";
	const char *av[] = {"bot","brep",option,"sliver",dest,NULL};
	bu_vls_trunc(g->ged_result_str,0);
	if (ged_exec(g,5,av) != BRLCAD_OK ||
		std::strstr(bu_vls_addr(g->ged_result_str),"Selected polygonal sheet"))
	    return false;
    }
    if (!layout("loft","plug","plug.b","Constrained charts:") ||
	    !layout("loft","pointed","pointed.b","Constrained charts:") ||
	    !layout("loft","sleeve","reject",NULL) ||
	    !layout("loft","solid","reject",NULL))
	return false;
    const char *tube[] = {"bot","brep","--layout","loft","--skeleton","taper","taper.b",nullptr};
    const char *open_tube[] = {"bot","brep","--skeleton","open_tube","open_tube.b",nullptr};
    if (ged_exec(g,7,tube) != BRLCAD_OK ||
	    !std::strstr(bu_vls_addr(g->ged_result_str),"Selected skeleton-guided tube loft") ||
	    ged_exec(g,5,open_tube) != BRLCAD_OK ||
	    !std::strstr(bu_vls_addr(g->ged_result_str),"Selected skeleton-guided tube loft"))
	return false;
    const char *linear_tube[] = {"bot","brep","--layout","loft","--skeleton","--no-knot-removal","taper","taper.linear",nullptr};
    const char *round_tube[] = {"bot","brep","--skeleton","-a","90","taper","taper.round",nullptr};
    const char *no_smooth_tube[] = {"bot","brep","--skeleton","--no-smooth","taper","taper.raw",nullptr};
    if (ged_exec(g,8,linear_tube) != BRLCAD_OK || ged_exec(g,7,round_tube) != BRLCAD_OK ||
	    ged_exec(g,6,no_smooth_tube) != BRLCAD_OK)
	return false;
    const char *axial[] = {"bot","brep","--skeleton","-a","180","--control-growth","2","bend","bend.b",nullptr};
    const char *locked[] = {"bot","brep","--skeleton","-a","30","--control-growth","2","bend","bend.locked",nullptr};
    const char *loose[] = {"bot","brep","--layout","loft","--skeleton","--tube-radius","0.35","-r","0.01","taper","taper.loose",nullptr};
    const char *rounded[] = {"bot","brep","--layout","loft","--skeleton","--tube-radius","0.35","-r","0.01",
	"-a","90","--control-growth","2","taper","taper.rounded",nullptr};
    const char *missing_skeleton[] = {"bot","brep","--layout","loft","taper","reject",nullptr};
    const char *adaptive_conflict[] = {"bot","brep","--adaptive","1","--no-loft","solid","reject",nullptr};
    if (ged_exec(g,6,missing_skeleton) != BRLCAD_ERROR ||
	    !std::strstr(bu_vls_addr(g->ged_result_str),"requires --skeleton") ||
	    ged_exec(g,7,adaptive_conflict) != BRLCAD_ERROR ||
	    !std::strstr(bu_vls_addr(g->ged_result_str),"Use --adaptive") ||
	    db_lookup(g->dbip,"reject",LOOKUP_QUIET))
	return false;
    const char *bad_radius[] = {"bot","brep","--skeleton","--tube-radius","0","taper","reject",nullptr};
    if (ged_exec(g,11,loose) != BRLCAD_OK || ged_exec(g,15,rounded) != BRLCAD_OK ||
	    ged_exec(g,7,bad_radius) != BRLCAD_ERROR ||
	    db_lookup(g->dbip,"reject",LOOKUP_QUIET))
	return false;
    if (ged_exec(g,9,axial) != BRLCAD_OK ||
	    !std::strstr(bu_vls_addr(g->ged_result_str),"Axial cubic fitting") ||
	    ged_exec(g,9,locked) != BRLCAD_OK)
	return false;
    // The tighter distance cap should isolate the first band.
    // Protecting every diagonal leaves only a fan and must fail.
    const char *tight_tube[] = {"bot","brep","--layout","loft","--skeleton","-r","0.0001","taper","taper.tight",nullptr};
    const char *folds[] = {"bot","brep","--layout","loft","--skeleton","-a","0","taper","reject",nullptr};
    if (ged_exec(g,9,tight_tube) != BRLCAD_OK || ged_exec(g,9,folds) != BRLCAD_ERROR ||
	    db_lookup(g->dbip,"reject",LOOKUP_QUIET))
	return false;
    const char *guided[] = {"bot","brep","--layout","loft","--skeleton","plug","plug.guided",NULL};
    bu_vls_trunc(g->ged_result_str,0);
    if (ged_exec(g,7,guided) != BRLCAD_OK || !std::strstr(bu_vls_addr(g->ged_result_str),"Skeleton:"))
	return false;
    const char *transition[] = {"bot","brep","--layout","loft","transition","transition.b",NULL};
    bu_vls_trunc(g->ged_result_str,0);
    if (ged_exec(g,6,transition) != BRLCAD_OK ||
	    !std::strstr(bu_vls_addr(g->ged_result_str),"kept 2 of 2 lofts"))
	return false;
    // The narrow waist requires a non-angular parameterization.
    // The second fixture joins a coarse paired band directly to a
    // cut section across a change in sampling density.
    // A half-sector offset at the last rim forces a shorter band.
    // Returning to coarse sampling at the far end lets the fitter
    // extend both bands, but only one extension improves the solid.
    for (auto input : {"waist","rings","retreat","selective"}) {
	const char *selected = BU_STR_EQUAL(input,"rings") ? "Selected Mixed loft" :
	    BU_STR_EQUAL(input,"selective") ? "Selected Single-extension loft" : "Selected Section loft";
	const auto dest = std::string(input)+".b";
	const char *args[] = {"bot","brep","--layout","loft",input,dest.c_str(),nullptr};
	bu_vls_trunc(g->ged_result_str,0);
	if (ged_exec(g,6,args) != BRLCAD_OK ||
		!std::strstr(bu_vls_addr(g->ged_result_str),selected)) {
	    bu_log("Unexpected closed section layout for %s: %s\n",input,bu_vls_addr(g->ged_result_str));
	    return false;
	}
    }
    // The looser layout fixture tolerance can accept the two
    // original intervals. Use the default to force a finer cut.
    const char *unequal[] = {"bot","brep","--layout","loft","unequal","unequal.b",NULL};
    bu_vls_trunc(g->ged_result_str,0);
    if (ged_exec(g,6,unequal) != BRLCAD_OK ||
	    !std::strstr(bu_vls_addr(g->ged_result_str),"Selected higher-order sections")) {
	bu_log("Expected cut sections for unequal rims: %s\n",bu_vls_addr(g->ged_result_str));
	return false;
    }
    const char *compact_rim[] = {"bot","brep","--layout","loft","offset","offset.b",nullptr};
    const char *full_rim[] = {"bot","brep","--layout","loft","--no-knot-removal","offset","offset.full",nullptr};
    for (bool keep : {false,true}) {
	bu_vls_trunc(g->ged_result_str,0);
	const int result = keep ? ged_exec(g,7,full_rim) : ged_exec(g,6,compact_rim);
	if (result != BRLCAD_OK ||
		!std::strstr(bu_vls_addr(g->ged_result_str),"Selected higher-order sections") ||
		bool(std::strstr(bu_vls_addr(g->ged_result_str),"Selected section reduction")) == keep) {
	    bu_log("Unexpected offset section fit: %s\n",bu_vls_addr(g->ged_result_str));
	    return false;
	}
    }
    const char *loft_conflict[] = {"bot","brep","--layout","loft","--no-loft","plug","reject",NULL};
    if (ged_exec(g,7,loft_conflict) != BRLCAD_ERROR || db_lookup(g->dbip,"reject",LOOKUP_QUIET))
	return false;
    for (auto name : {"cap","sleeve"}) {
	const char *dest = BU_STR_EQUAL(name,"cap") ? "cap.auto" : "sleeve.auto";
	if (!layout("auto",name,dest,"Selected periodic loft")) {
	    bu_log("Expected a periodic fit for %s: %s\n",name,bu_vls_addr(g->ged_result_str));
	    return false;
	}
    }
    if (!run("variable","variable.auto",true) ||
	    !std::strstr(bu_vls_addr(g->ged_result_str),"Selected split paired loft")) {
	bu_log("Expected a local strip refinement: %s\n",bu_vls_addr(g->ged_result_str));
	return false;
    }
    const char *keep[] = {"bot","brep","--no-knot-removal","paired","paired.full",NULL};
    const char *knots[] = {"bot","brep","--no-degree-reduction","paired","paired.knots",NULL};
    const char *linear[] = {"bot","brep","--no-smooth","paired","paired.linear",NULL};
    bu_vls_trunc(g->ged_result_str,0);
    if (ged_exec(g,5,linear) != BRLCAD_OK ||
	    !std::strstr(bu_vls_addr(g->ged_result_str),"0 of 2 skins smoothed") ||
	    ged_exec(g,5,keep) != BRLCAD_OK ||
	    !std::strstr(bu_vls_addr(g->ged_result_str),"smoothed, 0 controls removed") ||
	    ged_exec(g,5,knots) != BRLCAD_OK ||
	    !std::strstr(bu_vls_addr(g->ged_result_str),"Selected paired loft") ||
	    !run("paired","paired.auto",true) ||
	    !std::strstr(bu_vls_addr(g->ged_result_str),"Selected paired loft")) {
	bu_log("Expected two shared rails: %s\n",bu_vls_addr(g->ged_result_str));
	return false;
    }
    const char *control[] = {"bot","brep","--no-loft","blunt","blunt.control",NULL};
    if (ged_exec(g,5,control) != BRLCAD_OK || !run("blunt","blunt.auto",true) ||
	    std::strstr(bu_vls_addr(g->ged_result_str),"Selected periodic loft") ||
	    !std::strstr(bu_vls_addr(g->ged_result_str),"48 transitions")) {
	bu_log("Expected the compact chart layout: %s\n",bu_vls_addr(g->ged_result_str));
	return false;
    }
    if (!run("sector","sector.auto",true) ||
	    !std::strstr(bu_vls_addr(g->ged_result_str),"Selected periodic loft") ||
	    !std::strstr(bu_vls_addr(g->ged_result_str),"100.00% in panels")) {
	bu_log("Expected a trimmed sector: %s\n",bu_vls_addr(g->ged_result_str));
	return false;
    }
    if (!run("fan","fan.auto",true) ||
	    !std::strstr(bu_vls_addr(g->ged_result_str),"Selected crease-bounded loft")) {
	bu_log("Expected a multi-panel fit: %s\n",bu_vls_addr(g->ged_result_str));
	return false;
    }
    if (!run("sliver","sliver.auto",true) ||
	    !std::strstr(bu_vls_addr(g->ged_result_str),"Selected polygonal sheet") ||
	    !run("flange","flange.auto",true) ||
	    std::strstr(bu_vls_addr(g->ged_result_str),"Selected polygonal sheet")) {
	bu_log("Unexpected sheet fit: %s\n",bu_vls_addr(g->ged_result_str));
	return false;
    }
    const char *negative[] = {"bot","brep","--control-growth","-0.1","ripples","reject",NULL};
    if (ged_exec(g,6,negative) != BRLCAD_ERROR || db_lookup(g->dbip,"reject",LOOKUP_QUIET))
	return false;
    // Use the same allowance for both runs. Older Metriko packages
    // have the fixed layout only. When a trial runs, these ripples
    // should allow a strictly simpler fit after tensor refinement.
    const char *fixed[] = {"bot","brep","--no-regrowth","--no-exchanges","--no-reassign","ripples","fixed.b",NULL};
    const char *moving[] = {"bot","brep","--no-regrowth","--no-exchanges","ripples","moving.b",NULL};
    bu_vls_trunc(g->ged_result_str, 0);
    if (ged_exec(g,8,fixed) != BRLCAD_OK ||
	    std::strstr(bu_vls_addr(g->ged_result_str),"Reassignment trial") ||
	    ged_exec(g,7,moving) != BRLCAD_OK)
	return false;
    const char *report = bu_vls_addr(g->ged_result_str);
    if (!std::strstr(report,"Selected chart layout") || std::strstr(report,"Weighted pairing") ||
	    std::strstr(report,"Region regrowth") ||
	    (std::strstr(report,"Reassignment trial") && !std::strstr(report,"Selected reassigned charts")))
	return false;
    // Both the pyramid and sphere are closed genus-zero solids.
    // Protected bends disqualify only the pyramid at the default angle.
    if (!layout("auto", "sphere.bot", "sphere.auto", "Selected spherical layout") ||
	    !layout("charts", "sphere.bot", "sphere.charts", "Selected chart layout") ||
	    !layout("auto", "solid", "solid.auto", "Skipping spherical layout") ||
	    !layout("auto", "skin", "skin.auto", "Selected chart layout")) {
	bu_log("Unexpected layout selection: %s\n", bu_vls_addr(g->ged_result_str));
	return false;
    }
    if (!layout("auto", "mixed.bot", "mixed.auto", "Selected spherical layout") ||
	    !std::strstr(bu_vls_addr(g->ged_result_str), "Selected chart layout") ||
	    !layout("sphere", "mixed.bot", "reject", NULL))
	return false;
    // Unmarking all creases permits a spherical attempt on the pyramid.
    // Its small control budget admits only the seed, which cannot fit.
    const char *retry[] = {"bot", "brep", "-a", "180", "solid", "fallback.b", NULL};
    bu_vls_trunc(g->ged_result_str, 0);
    if (ged_exec(g, 6, retry) != BRLCAD_OK ||
	    !std::strstr(bu_vls_addr(g->ged_result_str), "Spherical fit failed") ||
	    !std::strstr(bu_vls_addr(g->ged_result_str), "Selected chart layout"))
	return false;
    const char *protect[] = {"bot", "brep", "-a", "0", "sphere.bot", "sphere.sharp", NULL};
    bu_vls_trunc(g->ged_result_str, 0);
    if (ged_exec(g, 6, protect) != BRLCAD_OK ||
	    !std::strstr(bu_vls_addr(g->ged_result_str), "Skipping spherical layout"))
	return false;
    for (const char *option : {"-f", "-s"}) {
	const char *av[] = {"bot", "brep", "-r", "0", option, "sheet", "reject", NULL};
	if (ged_exec(g, 7, av) != BRLCAD_ERROR)
	    return false;
    }
    const char *conflict[] = {"bot", "brep", "-s", "--no-smooth", "sheet", "reject", NULL};
    if (ged_exec(g, 6, conflict) != BRLCAD_ERROR)
	return false;
    auto adaptive = [&](const char *limit, const char *src, const char *dest) {
	const char *av[] = {"bot", "brep", "--adaptive", limit, "-a", "35", src, dest, NULL};
	bu_vls_trunc(g->ged_result_str, 0);
	return ged_exec(g, 8, av) == BRLCAD_OK;
    };
    auto baseline = [&](const char *limit, const char *option, const char *dest) {
	const char *av[] = {"bot", "brep", "--adaptive", limit, "-a", "35", option, "sphere.bot", dest, NULL};
	return ged_exec(g, 9, av) == BRLCAD_OK;
    };
    for (const auto *flag : {"--no-consolidate", "--no-reparameterize"}) {
	const char *missing[] = {"bot", "brep", flag, "sheet", "reject", NULL};
	if (ged_exec(g, 5, missing) != BRLCAD_ERROR)
	    return false;
    }
    const char *uniform[] = {"bot", "brep", "--adaptive", "1", "--no-reparameterize", "graded", "graded.uniform", NULL};
    const char *mixed[] = {"bot", "brep", "--adaptive", "1", "-r", "0", "sheet", "reject", NULL};
    if (ged_exec(g, 7, uniform) != BRLCAD_OK ||
	    ged_exec(g, 8, mixed) != BRLCAD_ERROR || adaptive("0", "sheet", "reject") ||
	    !baseline("3", "--no-consolidate", "sphere.panels") ||
	    !baseline("0.01", "--no-consolidate", "tight.panels") ||
	    !baseline("3", "--no-knot-removal", "sphere.grid") ||
	    !baseline("0.01", "--no-knot-removal", "tight.grid") ||
	    !adaptive("1", "graded", "graded.fit") ||
	    !std::strstr(bu_vls_addr(g->ged_result_str), "6 lines reduced jointly") ||
	    !adaptive("1", "fold", "fold.fit") ||
	    !adaptive("1", "center", "plate.fit") || !adaptive("1", "sheet", "sheet.fit") ||
	    !adaptive("3", "sphere.bot", "sphere.fit") || !adaptive("0.01", "sphere.bot", "tight.fit")) {
	bu_log("Unexpected adaptive conversion result: %s\n", bu_vls_addr(g->ged_result_str));
	return false;
    }
    const char *fit[] = {"bot", "brep", "-r", "0.002", "center", "fit.b", NULL};
    const int result = ged_exec(g, 6, fit);
    if (result != BRLCAD_OK || !std::strstr(bu_vls_addr(g->ged_result_str), "1 fitted")) {
	bu_log("Plate chart fitting failed: %s\n", bu_vls_addr(g->ged_result_str));
	return false;
    }
    bu_vls_trunc(g->ged_result_str, 0);
    if (!run("waves", "default.b", true) ||
	    !std::strstr(bu_vls_addr(g->ged_result_str), "Refinement:"))
	return false;
    const char *plain[] = {"bot", "brep", "--no-fit", "--no-smooth", "waves", "plain.b", NULL};
    bu_vls_trunc(g->ged_result_str, 0);
    if (ged_exec(g, 6, plain) != BRLCAD_OK ||
	    !std::strstr(bu_vls_addr(g->ged_result_str), "1 fitted") ||
	    std::strstr(bu_vls_addr(g->ged_result_str), "Refinement:"))
	return false;
    const char *merge[] = {"bot", "brep", "--layout", "charts", "-r", "0.01", "--no-smooth", "fine", "merge.b", NULL};
    if (ged_exec(g, 9, merge) != BRLCAD_OK)
	return false;
    auto refine = [&](const char *name, const char *output) {
	const char *av[] = {"bot", "brep", "-r", "0.01", "-f", "-s", name, output, NULL};
	bu_vls_trunc(g->ged_result_str, 0);
	return ged_exec(g, 8, av) == BRLCAD_OK &&
	    std::strstr(bu_vls_addr(g->ged_result_str), "Refinement:");
    };
    if (!refine("saddle", "saddle.b") || !refine("ridge", "ridge.b") ||
	    !refine("waves", "waves.b") || !refine("coarse", "coarse.b"))
	return false;
    const auto *summary = bu_vls_addr(g->ged_result_str);
    if (std::strstr(summary, "Refinement: 0 merged") || std::strstr(summary, ", 0 smoothed")) {
	bu_log("Expected both merges and tangent updates on the wave grid: %s\n", summary);
	return false;
    }
    if (!refine("fine", "fine.b") ||
	    !std::strstr(bu_vls_addr(g->ged_result_str), "Multi-chart groups:")) {
	bu_log("Expected a multi-chart fit: %s\n", bu_vls_addr(g->ged_result_str));
	return false;
    }
    return run("nested", "nested.b", true) && run("sheet", "sheet.b", true) && run("skin", "skin.b", true)
	&& run("solid", "solid.b", true) && run("center", "center.b", true)
	&& run("append", "append.b", true) && run("closed", "closed.b", true)
	&& run("center", "solid.b", false) && run("mixed", "reject", false)
	&& run("vary", "reject", false) && run("open", "reject", false)
	&& !db_lookup(g->dbip, "reject", LOOKUP_QUIET);
}


// The transition charts on the sleeve can traverse the same edge
// at different speeds. These short arcs are monotone along their
// chords. Locate a matching parameter and check all three coordinates.
template <typename Evaluate>
static bool
on_sleeve_arc(const Evaluate &point, const ON_3dPoint &target)
{
    const auto chord = point(1)-point(0);
    double lo = 0, hi = 1;
    while (true) {
	const double mid = (lo+hi)/2;
	if (!(mid > lo && mid < hi))
	    return false;
	const auto delta = point(mid)-target;
	if (delta.Length() < ON_ZERO_TOLERANCE)
	    return true;
	if (delta*chord > 0)
	    hi = mid;
	else
	    lo = mid;
    }
}

static bool
check(struct db_i *db, const char *name, bool solid, bool plate, bool nocos, int faces, bool surface = false)
{
    auto *dp = db_lookup(db, name, LOOKUP_NOISY);
    struct rt_db_internal ip;
    RT_DB_INTERNAL_INIT(&ip);
    if (!dp || rt_db_get_internal(&ip, dp, db, NULL) != ID_BREP)
	return false;
    const auto &b = *static_cast<struct rt_brep_internal *>(ip.idb_ptr)->brep;
    double thickness;
    int nc;
    rt_brep_plate_mode_getvals(&thickness, &nc, &ip);
    bool ok = b.IsValid() && b.IsSolid() == solid && (faces < 0 || b.m_F.Count() == faces) &&
	!!rt_brep_plate_mode(&ip) == plate && (!plate || (EQUAL(thickness, 2) && !!nc == nocos));
    const char *flag = bu_avs_get(&ip.idb_avs, "_brep_surface_mode");
    ok = ok && (surface == !!BU_STR_EQUAL(flag, "1")) &&
	(!surface || (!plate && ZERO(thickness) && !bu_avs_get(&ip.idb_avs, "_plate_mode_placement")));
    if (ok && (BU_STR_EQUAL(name,"taper.b") || BU_STR_EQUAL(name,"open_tube.b")))
	ok = check_tube(b,surface,2);
    if (ok && (BU_STR_EQUAL(name,"taper.linear") || BU_STR_EQUAL(name,"taper.raw")))
	ok = check_tube(b,surface,1);
    if (ok && BU_STR_EQUAL(name,"taper.round"))
	ok = check_tube(b,surface,3);
    if (ok && BU_STR_EQUAL(name,"taper.rounded")) {
	// The budget pays for rounding around this coarse grid,
	// but cannot fund a second independent increase along it.
	const auto *s = ON_NurbsSurface::Cast(b.m_F[0].SurfaceOf());
	ok = s && s->Degree(0) == 3 && s->Degree(1) == 1 &&
	    s->CVCount() <= 3*(tube_sides+1)*(tube_bands+1);
    }
    if (ok && BU_STR_EQUAL(name,"taper.loose"))
	ok = b.m_F[0].Degree(0) == 1 && b.m_F[0].SpanCount(0) == tube_sides;
    if (ok && (BU_STR_EQUAL(name,"bend.b") || BU_STR_EQUAL(name,"bend.locked"))) {
	const bool locked = BU_STR_EQUAL(name,"bend.locked");
	const auto &f = b.m_F[0];
	const int mid = tube_bands/2;
	const double limit = 0.1*tube_radius*std::cos(M_PI/tube_sides);
	ok = f.Degree(1) == (locked ? 1 : 3) && f.IsClosed(0) && f.IsSingular(2);
	// Sample the whole bend, including the second derivative
	// across its central knot. Restricting the crease angle must
	// leave every lengthwise edge in its original position.
	constexpr int samples = 16;
	for (int j = 0; ok && j < tube_sides; ++j) {
	    ON_3dPoint pt;
	    ON_3dVector du, dv, duu, duv, left, right;
	    if (!locked)
		ok = f.Ev2Der(j,mid,pt,du,dv,duu,duv,left,4) &&
		    f.Ev2Der(j,mid,pt,du,dv,duu,duv,right,1) &&
		    (left-right).Length() <= ON_ZERO_TOLERANCE;
	    for (int i = -samples; ok && i <= samples; ++i) {
		const double v = double(i)/samples;
		auto a = tube_point(mid,j,true);
		a.x += tube_radius*0.1*(1-std::abs(v));
		a.z += tube_pitch*v;
		const auto edge = tube_point(mid,j+1,true)-tube_point(mid,j,true);
		for (int k = 0; ok && k < samples; ++k) {
		    const double u = double(k)/samples;
		    ok = f.PointAt(j+u,mid+v).DistanceTo(a+edge*u) <=
			(locked ? ON_ZERO_TOLERANCE : limit);
		}
	    }
	}
    }
    if (ok && BU_STR_EQUAL(name,"taper.tight")) {
	int free_edges = 0;
	for (int i = 0; i < b.m_E.Count(); ++i) {
	    const auto &edge = b.m_E[i];
	    if (edge.TrimCount() == 1) {
		++free_edges;
		ok = ok && ZERO(edge.PointAtStart().z) && ZERO(edge.PointAtEnd().z);
	    } else {
		ok = ok && edge.TrimCount() == 2;
	    }
	}
	ok = ok && free_edges == tube_sides;
    }
    const bool offset_rim = BU_STR_EQUAL(name,"offset.b") || BU_STR_EQUAL(name,"offset.full");
    const bool unequal = BU_STR_EQUAL(name,"unequal.b");
    if (ok && BU_STR_EQUAL(name,"offset.b")) {
	struct rt_db_internal reference;
	RT_DB_INTERNAL_INIT(&reference);
	auto *control = db_lookup(db,"offset.full",LOOKUP_NOISY);
	brep_seam_score full, reduced;
	const std::vector<brep_crease> features;
	ok = control && rt_db_get_internal(&reference,control,db,NULL) == ID_BREP &&
	    full.measure(*static_cast<rt_brep_internal *>(reference.idb_ptr)->brep,ON_ZERO_TOLERANCE,false,false,&features) &&
	    reduced.measure(b,ON_ZERO_TOLERANCE,false,false,&features) &&
	    reduced.faces == full.faces && reduced.controls < full.controls &&
	    reduced.integral <= full.integral+ON_ZERO_TOLERANCE &&
	    reduced.obtuse_length <= full.obtuse_length+ON_ZERO_TOLERANCE;
	rt_db_free_internal(&reference);
    }
    const bool mixed_rings = BU_STR_EQUAL(name,"rings.b") || BU_STR_EQUAL(name,"selective.b");
    const bool waist = BU_STR_EQUAL(name,"waist.b");
    const bool transition = BU_STR_EQUAL(name,"transition.b");
    const bool retreat = BU_STR_EQUAL(name,"retreat.b");
    const bool sleeve = transition || unequal || offset_rim || mixed_rings || waist || retreat;
    const bool pointed = BU_STR_EQUAL(name,"pointed.b");
    const bool plug = pointed || BU_STR_EQUAL(name,"plug.b") || BU_STR_EQUAL(name,"plug.guided");
    if (ok && (plug || sleeve)) {
	int lofts = 0, joins = 0, quadratic = 0;
	for (int i = 0; i < b.m_F.Count(); ++i) {
	    const auto &face = b.m_F[i];
	    if (!face.IsClosed(0))
		continue;
	    if (unequal && !check_unequal_section(face)) {
		bu_log("Unequal sleeve failed section checks with degree %d by %d and %d axial spans\n",
			face.Degree(0),face.Degree(1),face.SpanCount(1));
		ok = false;
	    }
	    if (retreat) {
		const double start = face.PointAt(0,0).z, end = face.PointAt(0,1).z;
		ok = ok && NEAR_ZERO(std::min(start,end),ON_ZERO_TOLERANCE) &&
		    NEAR_EQUAL(std::max(start,end),2*sleeve_spacing,ON_ZERO_TOLERANCE);
	    }
	    if (face.Degree(0) == 2 && face.Degree(1) == 3)
		++quadratic;
	    ++lofts;
	    const auto *loop = face.OuterLoop();
	    for (int j = 0; j < loop->TrimCount(); ++j)
		if (loop->Trim(j)->m_type == ON_BrepTrim::mated)
		    ++joins;
	}
	// The unpaired triangles at the smooth rim require half
	// intervals. Check both halves against both faces below.
	if (mixed_rings || waist || offset_rim || retreat)
	    ok = ok && lofts == (mixed_rings ? 2 : 1) && quadratic == 1;
	if (unequal || offset_rim || retreat)
	    ok = ok && lofts == 1 && joins >= ring_sectors+ring_sectors/2;
	else if (transition || plug)
	    ok = transition ? lofts == 2 : (lofts == 1 && joins == (pointed ? 3 : 2)*ring_sectors);
    }
    if (ok && BU_STR_EQUAL(name,"blunt.auto")) {
	// Chart selection can vary with the available pairing methods.
	// Keep the compact incumbent when the trial adds a transition strip.
	struct rt_db_internal reference;
	RT_DB_INTERNAL_INIT(&reference);
	auto *control = db_lookup(db,"blunt.control",LOOKUP_NOISY);
	ok = control && rt_db_get_internal(&reference,control,db,NULL) == ID_BREP &&
	    static_cast<rt_brep_internal *>(reference.idb_ptr)->brep->m_F.Count() == b.m_F.Count();
	rt_db_free_internal(&reference);
	// Only the original rim may be open.
	int free_edges = 0;
	for (int i = 0; i < b.m_E.Count(); ++i) {
	    const auto &edge = b.m_E[i];
	    if (edge.m_ti.Count() == 1) {
		++free_edges;
		ok = ok && NEAR_ZERO(edge.PointAtStart().z,ON_SQRT_EPSILON);
	    } else {
		ok = ok && edge.m_ti.Count() == 2;
	    }
	}
	bool oriented = false, open = false;
	brep_seam_score score;
	ok = ok && free_edges > 0 && b.IsManifold(&oriented,&open) && oriented && open &&
	    score.measure(b,ON_ZERO_TOLERANCE,true);
    }
    if (ok && (BU_STR_EQUAL(name,"cap.auto") || BU_STR_EQUAL(name,"sleeve.auto") ||
		BU_STR_EQUAL(name,"sector.auto"))) {
	const bool cap = BU_STR_EQUAL(name,"cap.auto");
	const auto &f = b.m_F[0];
	int seams = 0, poles = 0;
	for (int i = 0; i < b.m_T.Count(); ++i) {
	    const auto &trim = b.m_T[i];
	    seams += trim.m_type == ON_BrepTrim::seam;
	    poles += trim.m_type == ON_BrepTrim::singular;
	    auto *edge = trim.Edge();
	    if (!edge)
		continue;
	    for (double t : {0.25,0.5,0.75}) {
		auto uv = trim.PointAt(trim.Domain().ParameterAt(t));
		auto xyz = edge->PointAt(edge->Domain().ParameterAt(trim.m_bRev3d ? 1-t : t));
		ok = ok && f.PointAt(uv.x,uv.y).DistanceTo(xyz) < ON_SQRT_EPSILON;
	    }
	}
	const bool sector = BU_STR_EQUAL(name,"sector.auto");
	ok = ok && seams == (sector ? 0 : 2) && poles == int(cap) && f.IsPeriodic(1) &&
	    f.LoopCount() == 1+int(cap);
    }
    const bool paired = BU_STR_EQUAL(name,"paired.auto") || BU_STR_EQUAL(name,"paired.linear") ||
	BU_STR_EQUAL(name,"paired.full") || BU_STR_EQUAL(name,"paired.knots");
    const bool split = BU_STR_EQUAL(name,"variable.auto");
    if (ok && (paired || split || plug || sleeve || BU_STR_EQUAL(name,"flange.auto") ||
		BU_STR_EQUAL(name,"fan.auto"))) {
	int shared = 0, profiles = 0;
	for (int i = 0; i < b.m_E.Count(); ++i) {
	    const auto &e = b.m_E[i];
	    if (e.m_ti.Count() != 2) {
		ok = ok && !plug && !sleeve;
		continue;
	    }
	    ++shared;
	    if (split && std::abs(e.PointAtStart().x-e.PointAtEnd().x) > paired_chord/2)
		++profiles;
	    for (int j = 0; j < 2; ++j) {
		const auto &trim = b.m_T[e.m_ti[j]];
		auto trace = [&](double t) {
		    const auto uv = trim.PointAt(trim.Domain().ParameterAt(t));
		    return trim.Face()->PointAt(uv.x,uv.y);
		};
		auto edge = [&](double t) {
		    return e.PointAt(e.Domain().ParameterAt(trim.m_bRev3d ? 1-t : t));
		};
		const int samples = 2*std::max(1,e.SpanCount());
		for (int k = 0; k <= samples; ++k) {
		    const double t = double(k)/samples;
		    const auto p = edge(t), q = trace(t);
		    if (p.DistanceTo(q) < ON_ZERO_TOLERANCE)
			continue;
		    if (!retreat || !k || k == samples || !on_sleeve_arc(trace,p) || !on_sleeve_arc(edge,q)) {
			bu_log("%s: edge %d and trim %d disagree at sample %d\n",name,i,trim.m_trim_index,k);
			ok = false;
			break;
		    }
		}
	    }
	}
	if (split) {
	    // Each skin needs its own profile even though both edges
	    // connect the same two rail vertices. Only the ends are open.
	    bool oriented = false, open = false;
	    constexpr int ends = 2, profile_edges = 4;
	    ok = ok && profiles == 2 && b.m_E.Count()-shared == ends*profile_edges &&
		b.IsManifold(&oriented,&open) && oriented && open;
	}
	// The chart path may split a crease at an intermediate vertex.
	ok = ok && shared > 0;
	if (paired) {
	    ok = ok && shared == 2*paired_bands;
	    // A skin with insufficient slack may stay bilinear while
	    // the opposite skin improves within its own allowance.
	    int elevated = 0;
	    // The extruded profiles are piecewise linear in x. Check
	    // both skins between the nonuniform rail stations.
	    const double budget = 0.002*ON_3dVector(paired_chord,paired_span_length,paired_upper-paired_lower).Length();
	    constexpr int samples = 16;
	    for (int f = 0; f < b.m_F.Count(); ++f) {
		const auto &face = b.m_F[f];
		if (!BU_STR_EQUAL(name,"paired.auto"))
		    ok = ok && face.Degree(0) == face.Degree(1);
		if (std::max(face.Degree(0),face.Degree(1)) > 1)
		    ++elevated;
		const double height = face.PointAt(0.5,0.5).z > 0 ? paired_upper : paired_lower;
		for (int i = 0; i <= samples; ++i) {
		    for (int j = 0; j <= samples; ++j) {
			const auto p = face.PointAt(double(i)/samples,double(j)/samples);
			const double expected = height*(1-std::abs(2*p.x/paired_chord-1));
			ok = ok && std::abs(p.z-expected) <= budget;
		    }
		}
	    }
	    ok = ok && (elevated > 0) == !BU_STR_EQUAL(name,"paired.linear");
	}
    }
    if (ok && BU_STR_EQUAL(name,"nested.b")) {
	int bases = 0;
	for (int i = 0; i < b.m_F.Count(); ++i) {
	    const auto &face = b.m_F[i];
	    const double u = face.Domain(0).Mid(), v = face.Domain(1).Mid();
	    const auto n = face.NormalAt(u,v);
	    if (!NEAR_EQUAL(std::abs(n.z),1.0,ON_SQRT_EPSILON))
		continue;
	    const double outward = face.m_bRev ? -n.z : n.z;
	    const bool cavity = NEAR_EQUAL(face.PointAt(u,v).z,2.0,ON_SQRT_EPSILON);
	    ok = ok && ((outward > 0) == cavity);
	    ++bases;
	}
	ok = ok && bases == 3;
    }
    if (ok && BU_STR_EQUAL(name, "graded.uniform"))
	ok = b.m_F[0].SpanCount(0) == graded_cells && b.m_F[0].SpanCount(1) == graded_cells;
    if (ok && BU_STR_EQUAL(name, "graded.fit")) {
	// The planar grid is affine only after redistributing both
	// axes. All original free edge endpoints remain interpolated.
	const auto &f = b.m_F[0];
	ok = f.SpanCount(0) == 1 && f.SpanCount(1) == 1 && b.m_E.Count() == 4*graded_cells;
	const auto u = f.Domain(0), v = f.Domain(1);
	const auto origin = f.PointAt(u.Min(),v.Min());
	const auto x = f.PointAt(u.Max(),v.Min())-origin;
	const auto y = f.PointAt(u.Min(),v.Max())-origin;
	for (int i = 0; ok && i <= graded_cells; ++i) {
	    for (int j = 0; ok && j <= graded_cells; ++j) {
		const ON_3dPoint point(grid_size*graded_coordinate(i,graded_cells),
			grid_size*graded_coordinate(j,graded_cells),0);
		const auto offset = point-origin;
		const auto fit = f.PointAt(u.ParameterAt((offset*x)/(x*x)),v.ParameterAt((offset*y)/(y*y)));
		ok = point.DistanceTo(fit) < ON_ZERO_TOLERANCE;
	    }
	}
	for (int i = 0; ok && i < b.m_T.Count(); ++i) {
	    const auto &trim = b.m_T[i];
	    const auto uv = trim.PointAtStart();
	    ok = f.PointAt(uv.x,uv.y).DistanceTo(b.m_V[trim.m_vi[0]].point) < ON_ZERO_TOLERANCE;
	}
    }
    if (ok && BU_STR_EQUAL(name, "fold.fit")) {
	// Both rectangular halves of the folded sheet are affine.
	// All interior knots should disappear, leaving the ridge.
	for (int i = 0; i < b.m_F.Count(); ++i)
	    for (int d : {0,1})
		ok = ok && b.m_F[i].SpanCount(d) == 1;
	int ridge = 0;
	for (int i = 0; i < b.m_E.Count(); ++i) {
	    const auto &e = b.m_E[i];
	    if (e.m_ti.Count() != 2)
		continue;
	    ++ridge;
	    const auto p = e.PointAt(e.Domain().Mid());
	    ok = ok && NEAR_EQUAL(p.x,grid_size/2,ON_ZERO_TOLERANCE) && NEAR_ZERO(p.z,ON_ZERO_TOLERANCE);
	}
	ok = ok && ridge == 4;
    }
    rt_db_free_internal(&ip);
    if (!ok)
	bu_log("%s: wrong topology or plate settings\n", name);
    return ok;
}


// Compare entire control nets, including spans hidden behind internal
// knot lines. A panel may turn by a quarter turn but may never flip.
// The bit mask identifies corners surviving the diagonal trims.
using ControlNet = std::array<std::array<double,3>,16>;
using Spans = std::multiset<std::pair<ControlNet,unsigned>>;

static bool
collect_spans(const ON_Brep &b, Spans &spans)
{
    constexpr int degree = 3;
    for (int i = 0; i < b.m_F.Count(); ++i) {
	const auto &f = b.m_F[i];
	const auto *s = ON_NurbsSurface::Cast(f.SurfaceOf());
	const auto *loop = f.OuterLoop();
	if (!s || s->IsRational() || !loop || f.LoopCount() != 1)
	    return false;
	for (int d : {0,1}) {
	    if (s->Degree(d) != degree)
		return false;
	    for (int k = 0; k < s->KnotCount(d); ++k)
		if (!EQUAL(s->Knot(d,k), double(k/degree)))
		    return false;
	}
	std::set<std::pair<int,int>> rim;
	for (int k = 0; k < loop->TrimCount(); ++k) {
	    const auto p = loop->Trim(k)->PointAtStart();
	    rim.emplace(int(p.x),int(p.y));
	}
	const int w = s->SpanCount(0), h = s->SpanCount(1);
	for (int x = 0; x < w; ++x) {
	    for (int y = 0; y < h; ++y) {
		std::pair<ControlNet,unsigned> best;
		for (int r = 0; r < 4; ++r) {
		    ControlNet net;
		    unsigned mask = 0;
		    for (int k = 0; k < 16; ++k) {
			int u = k%4, v = k/4;
			for (int j = 0; j < r; ++j) {
			    std::swap(u,v);
			    u = degree-u;
			}
			ON_3dPoint p;
			if (!s->GetCV(degree*x+u,degree*y+v,p))
			    return false;
			net[k] = {p.x,p.y,p.z};
			if (u%degree || v%degree)
			    continue;
			const int a = x+u/degree, c = y+v/degree;
			if ((a > 0 && a < w && c > 0 && c < h) || rim.count({a,c}))
			    mask |= 1u << k;
		    }
		    if (!r || net < best.first)
			best = {net,mask};
		}
		spans.insert(best);
	    }
	}
    }
    return true;
}


// Every original grid node inside the trim must remain anchored,
// including nodes which no longer have an explicit knot.
static bool
check_reduction(struct db_i *db, const ON_Brep &full, bool tight)
{
    auto *dp = db_lookup(db, tight ? "tight.fit" : "sphere.fit", LOOKUP_NOISY);
    struct rt_db_internal ip;
    RT_DB_INTERNAL_INIT(&ip);
    if (!dp || rt_db_get_internal(&ip, dp, db, NULL) != ID_BREP)
	return false;
    const auto &b = *static_cast<struct rt_brep_internal *>(ip.idb_ptr)->brep;
    bool ok = b.IsValid() && b.IsSolid() && b.m_F.Count() == full.m_F.Count() &&
	b.m_E.Count() == full.m_E.Count() && b.m_V.Count() == full.m_V.Count();
    int removed = 0;
    for (int i = 0; ok && i < full.m_F.Count(); ++i) {
	const auto &f = full.m_F[i];
	const auto &g = b.m_F[i];
	const auto *s = ON_NurbsSurface::Cast(f.SurfaceOf());
	const auto *r = ON_NurbsSurface::Cast(g.SurfaceOf());
	if (!s || !r) {
	    ok = false;
	    break;
	}
	const int w = s->SpanCount(0), h = s->SpanCount(1);
	for (int d : {0,1}) {
	    const int diff = s->KnotCount(d)-r->KnotCount(d);
	    ok = ok && diff >= 0;
	    removed += diff;
	}
	// Every row and column of this layout reaches the rim.
	// Recover the anchor coordinates independently of knot count.
	std::vector<double> coord[2] = {std::vector<double>(w+1,-1),std::vector<double>(h+1,-1)};
	const auto *loop = g.OuterLoop();
	ok = ok && loop->TrimCount() == f.OuterLoop()->TrimCount();
	for (int k = 0; ok && k < loop->TrimCount(); ++k) {
	    const auto *t = loop->Trim(k);
	    const auto old = f.OuterLoop()->Trim(k)->PointAtStart();
	    auto uv = t->PointAtStart();
	    for (int d : {0,1})
		coord[d][int(old[d])] = uv[d];
	    ok = f.PointAt(old.x,old.y).DistanceTo(g.PointAt(uv.x,uv.y)) < ON_ZERO_TOLERANCE;
	    uv = t->PointAt(t->Domain().Mid());
	    const auto *e = t->Edge();
	    ok = ok && e && g.PointAt(uv.x,uv.y).DistanceTo(e->PointAt(e->Domain().Mid())) < ON_ZERO_TOLERANCE;
	}
	for (int u = 1; ok && u < w; ++u)
	    for (int v = 1; ok && v < h; ++v)
		ok = coord[0][u] > 0 && coord[1][v] > 0 &&
		    f.PointAt(u,v).DistanceTo(g.PointAt(coord[0][u],coord[1][v])) < ON_ZERO_TOLERANCE;
    }
    rt_db_free_internal(&ip);
    return ok && (tight || removed > 0);
}


static bool
check_group(struct db_i *db, const char *name, const ON_Brep &panels, bool tight)
{
    auto *dp = db_lookup(db, name, LOOKUP_NOISY);
    struct rt_db_internal ip;
    RT_DB_INTERNAL_INIT(&ip);
    if (!dp || rt_db_get_internal(&ip, dp, db, NULL) != ID_BREP)
	return false;
    const auto &b = *static_cast<struct rt_brep_internal *>(ip.idb_ptr)->brep;
    Spans before,after;
    bool ok = b.IsValid() && b.IsSolid() && b.m_F.Count() < panels.m_F.Count() &&
	(tight || b.m_V.Count() < panels.m_V.Count()) &&
	collect_spans(panels,before) && collect_spans(b,after) && before == after &&
	check_reduction(db,b,tight);
    rt_db_free_internal(&ip);
    return ok;
}


static bool
check_sphere(struct db_i *db, const char *name, const std::vector<ON_3dVector> &points, bool tight)
{
    auto *dp = db_lookup(db, name, LOOKUP_NOISY);
    struct rt_db_internal ip;
    RT_DB_INTERNAL_INIT(&ip);
    if (!dp || rt_db_get_internal(&ip, dp, db, NULL) != ID_BREP)
	return false;
    const auto &b = *static_cast<struct rt_brep_internal *>(ip.idb_ptr)->brep;
    // A closed sphere triangulation has 2V-4 faces before pairing.
    bool ok = b.IsValid() && b.IsSolid() && b.m_V.Count() == int(points.size()) &&
	(tight || b.m_F.Count() < 2*b.m_V.Count()-4);
    for (const auto &v : points) {
	bool found = false;
	for (int i = 0; i < b.m_V.Count() && !found; ++i)
	    found = b.m_V[i].point.DistanceTo(ON_3dPoint(v)) < ON_ZERO_TOLERANCE;
	ok = ok && found;
    }

    // The interpolated sphere should have sub-degree tangent
    // jumps without any shading normal override.
    constexpr double max_jump_degrees = 0.3;
    for (int i = 0; ok && !tight && i < b.m_E.Count(); ++i) {
	const auto &edge = b.m_E[i];
	auto normal = [&](int side) {
	    const auto *trim = edge.Trim(side);
	    const auto uv = trim->PointAt(trim->Domain().Mid());
	    return trim->Face()->NormalAt(uv.x, uv.y);
	};
	ok = edge.m_ti.Count() == 2 && normal(0)*normal(1) > std::cos(max_jump_degrees*DEG2RAD);
    }

    // Compare each half of a quad with its source triangle. A loose
    // budget should recover the radius even between the samples.
    constexpr double radial_limit = 0.2, tight_limit = 0.01;
    const ON_3dPoint origin(0,0,0);
    for (int i = 0; ok && i < b.m_F.Count(); ++i) {
	const auto &face = b.m_F[i];
	const auto *loop = face.OuterLoop();
	ok = loop && (loop->TrimCount() == 3 || loop->TrimCount() == 4);
	for (int j = 1; ok && j+1 < loop->TrimCount(); ++j) {
	    ON_3dPoint uv(0,0,0), xyz(0,0,0);
	    for (int k : {0,j,j+1}) {
		const auto *trim = loop->Trim(k);
		uv += (trim->PointAtStart()-origin)/3;
		xyz += (b.m_V[trim->m_vi[0]].point-origin)/3;
	    }
	    const auto p = face.PointAt(uv.x, uv.y);
	    ok = tight ? p.DistanceTo(xyz) <= tight_limit :
		std::abs(p.DistanceTo(origin)-radius) <= radial_limit;
	}
    }
    ok = ok && check_group(db, tight ? "tight.grid" : "sphere.grid", b, tight);
    rt_db_free_internal(&ip);
    if (!ok)
	bu_log("%s: vertex, pairing, continuity or interior approximation check failed\n", name);
    return ok;
}


static bool
check_reassignment(struct db_i *db)
{
    int previous = 0;
    for (const char *name : {"fixed.b","moving.b"}) {
	auto *dp = db_lookup(db,name,LOOKUP_NOISY);
	struct rt_db_internal ip;
	RT_DB_INTERNAL_INIT(&ip);
	if (!dp || rt_db_get_internal(&ip,dp,db,NULL) != ID_BREP)
	    return false;
	const auto &b = *static_cast<rt_brep_internal *>(ip.idb_ptr)->brep;
	bool oriented = false, open = false;
	const bool ok = b.IsValid() && b.IsManifold(&oriented,&open) && oriented && open &&
	    (!previous || b.m_F.Count() <= previous);
	previous = b.m_F.Count();
	rt_db_free_internal(&ip);
	if (!ok)
	    return false;
    }
    return true;
}


// A single face spanning three original charts must retain every
// source boundary segment, even where the supporting grid changed.
static bool
wave_boundary(const ON_Brep &b)
{
    if (b.m_E.Count() != 4*fine_cells)
	return false;
    auto point = [](int i, int j) {
	const double u = double(i)/fine_cells, v = double(j)/fine_cells;
	return ON_3dPoint(grid_size*u, grid_size*v, grid_size*wave(u,v));
    };
    auto retained = [&](const ON_3dPoint &a, const ON_3dPoint &c) {
	const ON_LineCurve line(a,c);
	for (int i = 0; i < b.m_E.Count(); ++i)
	    if (brep_curves_coincident(line,b.m_E[i],ON_ZERO_TOLERANCE))
		return true;
	return false;
    };
    for (int end : {0,fine_cells})
	for (int i = 0; i < fine_cells; ++i)
	    if (!retained(point(i,end),point(i+1,end)) || !retained(point(end,i),point(end,i+1)))
		return false;
    return true;
}


static bool
check_grid(struct db_i *db, const char *name, int faces, bool smooth = false)
{
    auto *dp = db_lookup(db, name, LOOKUP_NOISY);
    struct rt_db_internal ip;
    RT_DB_INTERNAL_INIT(&ip);
    if (!dp || rt_db_get_internal(&ip, dp, db, NULL) != ID_BREP)
	return false;
    const auto &b = *static_cast<rt_brep_internal *>(ip.idb_ptr)->brep;
    bool oriented = false, open = false;
    bool ok = b.IsValid() && b.IsManifold(&oriented, &open) && oriented && open &&
	BU_STR_EQUAL(bu_avs_get(&ip.idb_avs, "_brep_surface_mode"), "1");
    auto expected = [smooth](const ON_Surface *s) {
	return s && !s->IsPlanar() && s->Degree(0) == s->Degree(1) &&
	    (smooth ? (s->Degree(0) == 2 || s->Degree(0) == 3) : s->Degree(0) == 1);
    };
    if (!faces) {
	// A partial join leaves at least one exposed interval along
	// an interior grid line. Require it on a curved support so
	// ordinary planar simplification cannot satisfy the test.
	bool partial = false;
	for (int i = 0; i < b.m_T.Count(); ++i) {
	    const auto &t = b.m_T[i];
	    if (t.m_iso != ON_Surface::x_iso && t.m_iso != ON_Surface::y_iso)
		continue;
	    const auto *s = t.Face()->SurfaceOf();
	    if (expected(s))
		partial = true;
	}
	ok = ok && partial;
    } else {
	ok = ok && b.m_F.Count() == faces;
	for (int i = 0; i < b.m_F.Count(); ++i) {
	    const auto *s = ON_NurbsSurface::Cast(b.m_F[i].SurfaceOf());
	    ok = ok && expected(s);
	}
    }
    if (BU_STR_EQUAL(name, "fine.b"))
	ok = ok && wave_boundary(b);
    rt_db_free_internal(&ip);
    if (!ok)
	bu_log("%s: unexpected refined surface layout\n", name);
    return ok;
}


static int
hit(struct application *ap, struct partition *head, struct seg *)
{
    auto *p = head->pt_forw;
    const auto *expected = static_cast<const double *>(ap->a_uptr);
    const double tol = ap->a_rt_i->rti_tol.dist;
    const bool surface = expected[2] > 0;
    const int count = surface ? 2 : 1;
    for (int i = 0; i < count; ++i, p = p->pt_forw) {
	const double start = expected[surface ? i : 0];
	if (p == head || !NEAR_EQUAL(p->pt_inhit->hit_dist, start, tol) ||
		!NEAR_EQUAL(p->pt_outhit->hit_dist, surface ? start : expected[1], tol))
	    return 0;
    }
    return p == head;
}


static bool
shoot(struct db_i *db, const char *name, double enter, double exit_dist, bool two_surfaces = false)
{
    struct rt_i *rtip = rt_i_create(db);
    if (!rtip)
	return false;
    bool ok = false;
    struct resource resp = RT_RESOURCE_INIT_ZERO;
    if (!rt_gettree(rtip, name)) {
	rt_prep(rtip);
	rt_init_resource(&resp, 0, rtip);
	struct application ap;
	RT_APPLICATION_INIT(&ap);
	double expected[] = {enter, exit_dist, two_surfaces ? 1.0 : 0.0};
	ap.a_rt_i = rtip;
	ap.a_resource = &resp;
	ap.a_uptr = expected;
	ap.a_hit = hit;
	ap.a_miss = [](struct application *) { return 0; };
	// Hit away from the old diagonal at distance 10, with |cos| = 0.8.
	VSET(ap.a_ray.r_pt, -2, -3, 8);
	VSET(ap.a_ray.r_dir, 0.6, 0, -0.8);
	ok = rt_shootray(&ap) == 1;
    }
    rt_i_destroy(rtip);
    if (!ok)
	bu_log("%s: unexpected ray interval\n", name);
    return ok;
}


int
main(int, char **argv)
{
    bu_setprogname(argv[0]);
    char path[MAXPATHLEN];
    FILE *fp = bu_temp_file(path, sizeof(path));
    if (!fp)
	return 1;
    fclose(fp);
    std::vector<ON_3dVector> vertices_on_sphere;
    auto *g = inputs(path, vertices_on_sphere) ? ged_open("db", path, 1) : NULL;
    bool ok = g && commands(g) && summary(g,std::string(path)+".png");
    if (g)
	ged_close(g);
    auto *db = ok ? db_open(path, DB_OPEN_READONLY) : NULL;
    ok = db && db_dirbuild(db) >= 0 &&
	check(db, "sphere.explicit", true, false, false, 6) &&
	check_sphere(db, "sphere.panels", vertices_on_sphere, false) &&
	check_sphere(db, "tight.panels", vertices_on_sphere, true) &&
	check(db, "graded.uniform", false, false, false, 1, true) &&
	check(db, "graded.fit", false, false, false, 1, true) &&
	check(db, "fold.fit", false, false, false, 2, true) &&
	check(db, "plate.fit", false, true, false, 1) &&
	check(db, "sheet.fit", false, false, false, 1, true) &&
	check(db, "near.b", true, false, false, 8) &&
	check(db, "nested.b", true, false, false, 15) &&
	check(db, "solid.b", true, false, false, 5) &&
	check(db, "sheet.b", false, false, false, 1, true) &&
	check(db, "skin.b", true, false, false, 5, true) &&
	shoot(db, "sheet", 10, 10) && shoot(db, "sheet.b", 10, 10) &&
	shoot(db, "skin", 1.25, 10, true) && shoot(db, "skin.b", 1.25, 10, true) &&
	check(db, "closed.b", true, true, false, 5) &&
	check(db, "center.b", false, true, false, 1) &&
	check(db, "append.b", false, true, true, 1) &&
	shoot(db, "center", 8.75, 11.25) && shoot(db, "center.b", 8.75, 11.25) &&
	shoot(db, "append", 10, 12) && shoot(db, "append.b", 10, 12);
    ok = ok && check_chart_trace() && check_chart_scores() && check_chart_cost() && check(db,"sliver.auto",false,false,false,1,true) &&
	check(db,"flange.auto",false,false,false,2,true) &&
	check(db,"fan.auto",false,false,false,2,true) &&
	check(db,"cap.auto",false,false,false,1,true) &&
	check(db,"sleeve.auto",false,false,false,1,true) &&
	check(db,"plug.b",true,false,false,3) &&
	check(db,"taper.b",false,false,false,1,true) &&
	check(db,"taper.linear",false,false,false,1,true) &&
	check(db,"taper.raw",false,false,false,1,true) &&
	check(db,"taper.round",false,false,false,1,true) &&
	check(db,"bend.b",false,false,false,1,true) &&
	check(db,"bend.locked",false,false,false,1,true) &&
	check(db,"taper.loose",false,false,false,1,true) &&
	check(db,"taper.rounded",false,false,false,1,true) &&
	check(db,"taper.tight",false,false,false,2*tube_sides+1,true) &&
	check(db,"open_tube.b",false,true,false,1) &&
	check(db,"plug.guided",true,false,false,3) &&
	check(db,"pointed.b",true,false,false,-1) &&
	check(db,"transition.b",true,false,false,-1) &&
	check(db,"selective.b",true,false,false,-1) &&
	check(db,"retreat.b",true,false,false,-1) &&
	check(db,"waist.b",true,false,false,3) && check(db,"rings.b",true,false,false,4) &&
	check(db,"unequal.b",true,false,false,-1) &&
	check(db,"offset.full",true,false,false,-1) && check(db,"offset.b",true,false,false,-1) &&
	check(db,"sector.auto",false,false,false,1,true) &&
	check(db,"paired.linear",false,false,false,2,true) &&
	check(db,"variable.auto",false,false,false,4,true) &&
	check(db,"paired.full",false,false,false,2,true) &&
	check(db,"paired.knots",false,false,false,2,true) &&
	check(db,"paired.auto",false,false,false,2,true) &&
	check(db,"blunt.auto",false,false,false,-1,true) &&
	check_reassignment(db) && check(db, "sphere.auto", true, false, false, 6) &&
	check(db, "mixed.auto", true, false, false, 10) &&
	check(db, "solid.auto", true, false, false, 5) &&
	check(db, "skin.auto", true, false, false, 5, true) &&
	check_grid(db, "saddle.b", 1) && check_grid(db, "ridge.b", 2) &&
	check_grid(db, "waves.b", 0, true) && check_grid(db, "coarse.b", 0) &&
	check_grid(db, "fine.b", 1, true) && check_grid(db, "merge.b", 1) &&
	check(db, "fit.b", false, true, false, 1) && shoot(db, "fit.b", 8.75, 11.25);
    if (db)
	db_close(db);
    bu_file_delete(path);
    return ok ? 0 : 1;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
