/*                     B R E P _ F I T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
/**
 * @file libged/bot/brep_fit.cpp
 * The patch network follows the idea in Eck and Hoppe, SIGGRAPH 1996
 * (https://hhoppe.com/proj/bspline/). Here the source triangles already
 * supply connectivity. The Metriko extensions in bext construct rectangular
 * charts, and libbrep verifies each pair of directed boundary segments.
 * See the bot manual for the boundary construction and related work.
 *
 * For precedents on triangle meshes, see L. Y. Zhang et al. (2002,
 * doi:10.1016/S0007-8506(07)61483-8) on four-sided regions and
 * K.-Y. Lin et al. (2012, doi:10.1016/j.cie.2011.09.010) on fitting
 * from a network of boundary curves. Here one chart side can span
 * several shared arcs. Keeping their identities through assembly
 * lets adjacent charts use different surface knot vectors.
 */
#include "common.h"

#ifndef NOMINMAX
#  define NOMINMAX
#endif

#include <map>
#include <set>
#include <optional>
#include <metriko/nurbs/regions.h>
#include <metriko/nurbs/fair.h>
#include <metriko/nurbs/reassign.h>

#include "brep/assembly.h"
#include "./brep_fit.h"
#include "bg/trimesh.h"

namespace {
namespace fit = metriko::nurbs;
using fit::region::Face;
using fit::region::Layout;

void
matrices(metriko::MatXd &v, metriko::MatXi &f, const bot_shell &mesh)
{
    for (size_t i = 0; i < mesh.points.size(); ++i) {
	const auto &p = mesh.points[i];
	v.row(i) << p.x, p.y, p.z;
    }
    for (size_t i = 0; i < mesh.faces.size(); ++i) {
	const auto &t = mesh.faces[i];
	f.row(i) << t[0], t[1], t[2];
    }
}

using Side = std::pair<int,int>;

// Each cut is an oriented line or cubic. Metriko may bisect a
// boundary when an unpaired triangle needs three rectangular charts.
struct Cut {
    const ON_BrepEdge *edge;
    double from, to;
};

struct Rim {
    static constexpr int degree = 3;
    std::map<Side,Cut> cuts;
    std::map<int,ON_3dPoint> midpoints;
    std::set<int> split;

    void add(int a, int b, const ON_BrepEdge &edge, double from, double to)
    {
	if (a > b) {
	    std::swap(a,b);
	    std::swap(from,to);
	}
	cuts.emplace(Side{a,b},Cut{&edge,from,to});
    }

    bool partition(const Layout &layout, int vertices)
    {
	std::map<int,std::vector<int>> halves;
	for (const auto &s : layout.segments)
	    if (s.boundary && s.end >= vertices)
		halves[s.end].push_back(s.start);
	for (const auto &item : halves) {
	    const int mid = item.first;
	    const auto &ends = item.second;
	    if (ends.size() != 2)
		return false;
	    const auto id = std::minmax(ends[0],ends[1]);
	    const auto it = cuts.find(id);
	    if (it == cuts.end())
		return false;
	    const auto c = it->second;
	    cuts.erase(it);
	    const double t = 0.5*(c.from+c.to);
	    midpoints[mid] = c.edge->PointAt(t);
	    split.insert(c.edge->m_edge_index);
	    add(id.first,mid,*c.edge,c.from,t);
	    add(mid,id.second,*c.edge,t,c.to);
	}
	return size_t(std::count_if(layout.segments.begin(),layout.segments.end(),
		[](const auto &s) { return s.boundary; })) == cuts.size();
    }

    ON_3dPoint point(const Layout &layout, int v) const
    {
	auto it = midpoints.find(v);
	const auto &p = layout.points[v];
	return it == midpoints.end() ? ON_3dPoint(p[0],p[1],p[2]) : it->second;
    }

    // A large handle offset need not imply a large displacement.
    // Bound the difference surface by the convex hull of the rows
    // after one exact de Casteljau split. Both directions give valid
    // bounds, including spans adjacent to two constrained sides.
    static double movement(const ON_NurbsSurface &s, const ON_NurbsSurface &base, int d)
    {
	double peak = 0;
	for (int i = 0; i < s.CVCount(1-d); ++i) {
	    for (int j = 0; j+degree < s.CVCount(d); j += degree) {
		ON_3dVector row[degree+1];
		for (int k = 0; k <= degree; ++k) {
		    const int u = d ? i : j+k, v = d ? j+k : i;
		    ON_3dPoint a,b;
		    if (!s.GetCV(u,v,a) || !base.GetCV(u,v,b))
			throw std::runtime_error("Cannot compare boundary controls");
		    row[k] = a-b;
		}
		for (int n = degree; n >= 0; --n) {
		    peak = std::max({peak,row[0].Length(),row[n].Length()});
		    for (int k = 0; k < n; ++k)
			row[k] = 0.5*(row[k]+row[k+1]);
		}
	    }
	}
	return peak;
    }

    static bool break_at(ON_NurbsSurface &s, ON_NurbsSurface &base, int d, double t)
    {
	const auto domain = s.Domain(d);
	if (!domain.Includes(t,true))
	    return true;
	// Reversing a normalized interval can round an existing
	// break to its neighbor in floating point.
	constexpr double roundoff = 8*ON_EPSILON;
	for (int i = 0; i < s.KnotCount(d); i += degree)
	    if (NEAR_ZERO(t-s.Knot(d,i),roundoff*domain.Length()))
		return true;
	return s.InsertKnot(d,t,degree) && base.InsertKnot(d,t,degree);
    }

    // Restrict one oriented cubic to all spans of this trim by
    // matching the value and derivative at each span endpoint.
    static bool trace(ON_NurbsSurface &s, int side, double from, double to,
	    const ON_Curve &curve, double start, double end)
    {
	const int d = side%2;
	const int other = side == 1 || side == 2 ? s.CVCount(1-d)-1 : 0;
	const double scale = (end-start)/(to-from);
	bool found = false;
	for (int i = 0; i+degree < s.CVCount(d); i += degree) {
	    const double x = s.Knot(d,i+degree-1), y = s.Knot(d,i+degree);
	    const double mid = 0.5*(x+y);
	    if (mid < std::min(from,to) || mid > std::max(from,to))
		continue;
	    found = true;
	    ON_3dPoint cp[degree+1];
	    for (int j : {0,1}) {
		ON_3dVector tangent;
		auto &p = cp[j*degree];
		if (!curve.Ev1Der(start+scale*((j ? y : x)-from),p,tangent))
		    return false;
		cp[1+j] = p+(j ? x-y : y-x)*scale/degree*tangent;
	    }
	    for (int j = 0; j <= degree; ++j)
		if (!s.SetCV(d ? other : i+j,d ? i+j : other,cp[j]))
		    return false;
	}
	return found;
    }

    bool bind(Face &face, const Layout &layout, const brep_patch &patch, double budget) const
    {
	auto &s = face.surface;
	if (s.IsRational() || s.Degree(0) != degree || s.Degree(1) != degree)
	    return false;
	std::optional<ON_NurbsSurface> base;
	for (int side = 0; side < 4; ++side) {
	    const int d = side%2;
	    const auto domain = s.Domain(d);
	    double to = domain[side >= 2];
	    for (size_t k = 0; k < face.sides[side].size(); ++k) {
		const auto &arc = face.sides[side][k];
		const auto &seg = layout.segments[arc.edge];
		const double from = to, end = patch.sides[side][k].end;
		to = domain.ParameterAt(side < 2 ? end : 1-end);
		if (!seg.boundary && !midpoints.count(seg.start) && !midpoints.count(seg.end))
		    continue;
		if (!base)
		    base.emplace(s);
		const auto it = cuts.find({seg.start,seg.end});
		if (seg.boundary != (it != cuts.end()))
		    return false;
		if (!break_at(s,*base,d,from) || !break_at(s,*base,d,to))
		    return false;
		const double first = arc.reversed ? to : from;
		const double last = arc.reversed ? from : to;
		if (seg.boundary) {
		    const auto &c = it->second;
		    if (!trace(s,side,first,last,*c.edge,c.from,c.to))
			return false;
		} else {
		    // Internal arcs ending at a new midpoint stay
		    // straight on both of their incident faces.
		    ON_LineCurve line(point(layout,seg.start),point(layout,seg.end));
		    if (!line.IsValid() || !trace(s,side,first,last,line,line.Domain().Min(),line.Domain().Max()))
			return false;
		}
	    }
	}
	if (!base)
	    return true;
	face.bound += std::min(movement(s,*base,0),movement(s,*base,1));
	return face.bound <= budget && fit::uncertified(s).empty();
    }
};


bool
assemble(bot_chart_fit &fit_shell, const Layout &layout, std::vector<Face> &regions,
	const bot_fit_options &opt, double budget, double tolerance, bu_vls *log, const Rim *rim = nullptr)
{
    if (!(fit::region::check(layout, regions) <= tolerance))
	return false;

    std::vector<brep_patch> patches(regions.size());
    for (size_t i = 0; i < regions.size(); ++i) {
	const auto &r = regions[i];
	if (!(r.bound <= budget))
	    return false;
	patches[i].surface = &r.surface;
	for (int side = 0; side < 4; ++side) {
	    const auto &arcs = r.sides[side];
	    const auto &ends = r.ends[side];
	    int total = 0, offset = 0;
	    for (const auto &a : arcs)
		total += a.length;
	    for (size_t j = 0; j < arcs.size(); ++j) {
		const auto &a = arcs[j];
		offset += a.length;
		const double end = ends.empty() ? double(offset) / total : ends.at(j);
		const int id = layout.segments.at(a.edge).boundary ? -1 : a.edge;
		patches[i].sides[side].push_back({id, end, a.reversed});
	    }
	}
	if (rim && !rim->bind(regions[i],layout,patches[i],budget))
	    return false;
    }
    auto &out = fit_shell.full;
    if (!brep_assemble_patches(out, patches, tolerance))
	return false;
    if (opt.tensor || opt.smooth) {
	std::vector<double> bounds;
	std::vector<bool> sharp;
	for (const auto &r : regions)
	    bounds.push_back(r.bound);
	for (const auto &s : layout.segments) {
	    // A junction ring blocks chart growth only. Permit tangent
	    // fitting and a certified union across this artificial seam.
	    sharp.push_back(s.sharp && !s.collar);
	}
	// Moving a tile between two groups of at least two charts
	// requires five source charts, including the transferred tile.
	if (opt.tensor && !opt.no_route && patches.size() >= 5) {
	    fit_shell.source = std::make_unique<bot_chart_source>();
	    fit_shell.source->shell = out;
	}
	brep_refine_shell(out, patches, sharp, bounds, opt, budget, tolerance, log,
		opt.tensor && !opt.no_degree_reduction && !opt.keep_knots ? &fit_shell.reduced : nullptr);
	if (auto *src = fit_shell.source.get()) {
	    src->sharp = std::move(sharp);
	    src->bounds = std::move(bounds);
	    src->patches = std::move(patches);
	    for (size_t i = 0; i < src->patches.size(); ++i)
		src->patches[i].surface = ON_NurbsSurface::Cast(src->shell.m_F[int(i)].SurfaceOf());
	}
    }
    return true;
}

// Keep the correspondence in component order for both chart trials.
bot_skeleton
extract_skeleton(const bot_shell &mesh, bu_vls *log)
{
    auto points = std::make_unique<point_t[]>(mesh.points.size());
    for (size_t i = 0; i < mesh.points.size(); ++i)
	VMOVE(points[i], mesh.points[i]);
    std::vector<int> faces;
    faces.reserve(3 * mesh.faces.size());
    for (const auto &f : mesh.faces)
	faces.insert(faces.end(), f.begin(), f.end());

    bg_skeleton sk = BG_SKELETON_INIT;
    if (bg_trimesh_skeletonize(&sk, faces.data(), int(mesh.faces.size()), points.get(), int(mesh.points.size()))) {
	bu_vls_printf(log, "Skeleton: no complete vertex assignment\n");
	return {};
    }
    std::unique_ptr<bg_skeleton, decltype(&bg_skeleton_free)> cleanup(&sk, bg_skeleton_free);
    bot_skeleton graph;
    graph.owner.assign(sk.owner, sk.owner + mesh.points.size());
    graph.neighbors.resize(sk.node_count);
    for (size_t i = 0; i < sk.node_count; ++i) {
	const auto &p = sk.nodes[i];
	graph.nodes.push_back({p[0], p[1], p[2]});
	if (sk.offsets[i] < sk.offsets[i+1])
	    graph.neighbors[i].assign(sk.neighbors + sk.offsets[i], sk.neighbors + sk.offsets[i+1]);
    }
    bu_vls_printf(log,"Skeleton: %zu nodes for %zu vertices\n",graph.nodes.size(),mesh.points.size());
    return graph;
}

} // namespace

std::vector<ON_3dVector>
bot_loft_directions(bot_skeleton &graph, const bot_shell &mesh, bu_vls *log)
{
    if (graph.owner.empty())
	graph = extract_skeleton(mesh,log);
    std::vector<ON_3dVector> directions;
    if (!graph.owner.empty()) {
	const fit::feature::BranchGuide guide(graph);
	if (guide.chains) {
	    directions.reserve(guide.axis.size());
	    for (const auto &v : guide.axis)
		directions.emplace_back(v[0],v[1],v[2]);
	}
    }
    return directions;
}

bool
bot_fit_shell(bot_chart_fit &out, bot_chart_fit &trial, const bot_shell &mesh, const bot_fit_options &opt,
	double budget, double tolerance, bot_pairing pairing, bot_skeleton &graph,
	bool &uncreased, bu_vls *log, bool balance)
{
    const double crease = opt.crease;
    metriko::MatXd v(mesh.points.size(), 3);
    metriko::MatXi f(mesh.faces.size(), 3);
    matrices(v,f,mesh);

    fit::feature::CellPartition cells;
    const bool optimize = opt.tensor && !opt.no_reassign;
    fit::feature::Exchanges exchanges;
    auto *swaps = pairing != bot_pairing::initial && !opt.no_exchanges ? &exchanges : nullptr;
    auto *partition = optimize ? &cells : nullptr;
    fit::feature::Regrowth growth;
    const bool coherent = pairing == bot_pairing::coherent;
    const bool regional = pairing == bot_pairing::regional || coherent;
    const bool cut = pairing == bot_pairing::collars;
    std::optional<fit::feature::BranchGuide> field;
    if (pairing == bot_pairing::branches || cut) {
	if (!cut && !balance && graph.owner.empty())
	    graph = extract_skeleton(mesh,log);
	if (graph.owner.empty())
	    return false;
	field.emplace(graph);
	if (!field->chains)
	    return false;
    }
    auto *guidance = regional || field ? &growth : nullptr;
    const auto *guide = field ? &*field : nullptr;
    auto layout = fit::feature::build(v,f,crease,budget,true,partition,swaps,guidance,coherent,guide,cut,balance);
    if (balance && !layout.repacked)
	return false;
    if (field) {
	if (cut && layout.eligible)
	    bu_vls_printf(log,"Transverse junction rings: %zu of %zu eligible\n",layout.collars,layout.eligible);
	if ((cut && !layout.collars) || (!cut && !growth.regions))
	    return false;
	bu_vls_printf(log,"Branch trial: %zu chains, %zu junction rings\n",field->chains,layout.collars);
    }
    if (coherent) {
	if (!growth.links)
	    return false;
	bu_vls_printf(log,"Coherent grid trial: %zu adjacent region pairs\n",growth.links);
    }
    if (pairing == bot_pairing::regional) {
	if (!growth.regions)
	    return false;
	bu_vls_printf(log,"Region regrowth: %zu proxies, %zu rounds, %zu triangles reassigned\n",
		growth.regions,growth.rounds,growth.moved);
    }
    if (pairing == bot_pairing::weighted) {
	if (!exchanges.longest)
	    return false;
	bu_vls_printf(log,"Weighted pairing: %zu extra pairs, %zu weight improvements, longest exchange %zu pairs\n",
		exchanges.augmentations,exchanges.improvements,exchanges.longest);
    }
    uncreased = !layout.creases;
    auto regions = fit::region::grow(layout, budget);
    const metriko::detail::SurfaceTree tree(v, f);
    auto accept = [&](const auto &surface) {
	fit::Quality quality;
	fit::fair::measure(quality, surface, surface, tree);
	return !quality.nearest_warnings && fit::fair::jumps(surface, surface).peak <= crease;
    };
    fit::region::simplify(layout,regions,budget,accept);
    if (!assemble(out,layout,regions,opt,budget,tolerance,log))
	return false;
    if (!optimize || regions.size() < 2 || out.full.m_F.Count() < 2)
	return true;

    // The subsequent tensor and tangent solves can undo a local
    // advantage. Keep the complete original shell for comparison.
    try {
	const size_t before = regions.size();
	const size_t moves = fit::region::reassign(layout,regions,std::move(cells),budget,accept);
	if (moves) {
	    bu_vls_printf(log,"Reassignment trial: %zu cell moves, %zu to %zu disks\n",
		    moves,before,regions.size());
	    if (!assemble(trial,layout,regions,opt,budget,tolerance,log)) {
		trial.full.Destroy();
		bu_vls_printf(log,"Keeping original charts: trial assembly failed\n");
	    }
	}
    } catch (const std::runtime_error &e) {
	trial.full.Destroy();
	bu_vls_printf(log,"Keeping original charts: %s\n",e.what());
    }
    return true;
}

namespace {

// Subdivide the trims of a loft when a neighboring kite needs
// a midpoint. Preserve the periodic seam by its original edge ID.
bool
cut_lofts(ON_Brep &out, const ON_Brep &b, const std::vector<bool> &active, const std::set<int> &split, double tol,
	const bot_section_nets *nets = nullptr, bool compact = false)
{
    const int count = int(active.size());
    std::vector<brep_patch> bands;
    auto kept = [&](int i) { return i < count && active[i]; };
    for (int i = 0; i < count; ++i) {
	if (!active[i])
	    continue;
	const auto &f = b.m_F[i];
	auto &p = bands.emplace_back();
	const auto *net = nets ? &(*nets)[i] : nullptr;
	const bool reduced = compact && net && net->compact;
	p.surface = ON_NurbsSurface::Cast(f.SurfaceOf());
	if (net && net->smooth)
	    p.surface = reduced ? net->compact.get() : net->smooth.get();
	const auto *loop = f.OuterLoop();
	if (!loop || !p.surface)
	    return false;
	for (int j = 0; j < loop->TrimCount(); ++j) {
	    const auto *t = loop->Trim(j);
	    const auto *e = t->Edge();
	    if (!e || t->m_iso < ON_Surface::W_iso || t->m_iso > ON_Surface::N_iso)
		return false;
	    const int side = t->m_iso == ON_Surface::W_iso ? 3 : int(t->m_iso)-int(ON_Surface::S_iso);
	    const int axis = side%2;
	    auto param = [&](const ON_3dPoint &uv) {
		double u = f.SurfaceOf()->Domain(axis).NormalizedParameterAt(uv[axis]);
		if (reduced && axis == 0)
		    u = net->maps[side/2].transfer(u,false);
		return side < 2 ? u : 1-u;
	    };
	    const int edge = e->m_edge_index;
	    const bool pair = kept(e->Trim(0)->Face()->m_face_index) && kept(e->Trim(1)->Face()->m_face_index);
	    if (split.count(edge))
		p.sides[side].push_back({-1,param(t->PointAt(t->Domain().Mid()))});
	    p.sides[side].push_back({pair ? edge : -1,param(t->PointAtEnd()),t->m_bRev3d});
	}
    }
    return brep_assemble_patches(out,bands,tol);
}

bool
chart_component(ON_Brep &out, Rim &rim, const bot_shell &mesh, const bot_skeleton &graph, bool regional, bot_fit_options opt,
	double budget, double tol)
{
    metriko::MatXd v(mesh.points.size(),3);
    metriko::MatXi f(mesh.faces.size(),3);
    matrices(v,f,mesh);
    // Reserve half the allowance for replacing the straight chord
    // traces. The final test uses the actual movement of each net.
    const double growth_limit = budget/2;
    std::optional<fit::feature::BranchGuide> guide;
    fit::feature::Regrowth growth;
    if (!graph.owner.empty())
	guide.emplace(graph);
    const auto layout = fit::feature::build(v,f,opt.crease,growth_limit,true,nullptr,nullptr,
	    regional ? &growth : nullptr,false,guide ? &*guide : nullptr,bool(guide));
    if (regional && !growth.regions && !layout.collars)
	return false;
    if (!rim.partition(layout,int(mesh.points.size())))
	return false;
    auto regions = fit::region::grow(layout,growth_limit);
    fit::region::simplify(layout,regions,growth_limit,[](const ON_NurbsSurface &) { return true; });
    bot_chart_fit candidate;
    opt.no_route = 1;
    opt.no_degree_reduction = 1;
    // Keep per-trial diagnostics out of the command's summary.
    std::unique_ptr<bu_vls,decltype(&bu_vls_vlsfree)> messages(bu_vls_vlsinit(),bu_vls_vlsfree);
    if (!assemble(candidate,layout,regions,opt,budget,tol,messages.get(),&rim))
	return false;
    out = candidate.full;
    return true;
}

struct ResidualFit {
    ON_Brep fit;
    std::set<int> split;
    bool guided = false;
};

struct Hybrid {
    ON_Brep shell;
    int replaced = 0;
    int guided = 0;
    size_t splits = 0;
    std::set<int> retry;
};

using Faces = std::vector<int>;

struct LoftTrial {
    const ON_Brep &b;
    const brep_anchor_result &report;
    const bot_shell &mesh;
    const bot_skeleton &graph;
    const bot_fit_options &opt;
    double budget;
    double tol;
    bu_vls *log;
    // A connected set of source faces uniquely determines its
    // boundary. Keep successful and rejected fits for unchanged
    // components across trials.
    std::map<Faces,ResidualFit> cache;
    size_t remaining;
    size_t attempts = 0;

    // Every cell of a two-row band touches a rim. Leave longer
    // sweeps intact even if replacing one might save a few faces.
    bool short_band(int id) const
    {
	// A section grid has no one-to-one relationship to the source rows.
	if (b.m_F[id].Degree(0) == 1)
	    return false;
	const auto *loop = b.m_F[id].OuterLoop();
	size_t width = 0;
	for (int i = 0; i < loop->TrimCount(); ++i)
	    if (loop->Trim(i)->m_iso == ON_Surface::S_iso)
		++width;
	constexpr size_t rows = 2, triangles_per_cell = 2;
	return report.face_sources[id].size() == width*rows*triangles_per_cell;
    }

    void mark_neighbors(std::set<int> &retry, const std::vector<int> &edges,
	    const std::vector<bool> &active) const
    {
	for (int ei : edges) {
	    const auto &e = b.m_E[ei];
	    for (int j : {0,1}) {
		const int id = e.Trim(j)->Face()->m_face_index;
		if (size_t(id) < active.size() && active[id] && short_band(id))
		    retry.insert(id);
	    }
	}
    }

    void refit(ResidualFit &piece, const Faces &group, const std::vector<int> &edges) const
    {
	// Compact by input index. Keep all triangles in a component
	// together so success or fallback owns each interface exactly once.
	bot_shell part;
	std::map<int,int> ids;
	for (int fi : group)
	    for (auto tri : report.face_sources[fi]) {
		for (int &id : tri) {
		    const auto entry = ids.emplace(id,int(ids.size()));
		    if (entry.second)
			part.points.push_back(mesh.points[id]);
		    id = entry.first->second;
		}
		part.faces.push_back(tri);
	    }
	Rim rim;
	for (int ei : edges) {
	    const auto &e = b.m_E[ei];
	    rim.add(ids.at(report.vertex_source[e.m_vi[0]]),ids.at(report.vertex_source[e.m_vi[1]]),e,e.Domain().Min(),e.Domain().Max());
	}
	auto &local = piece.fit;
	auto attempt = [&](bool regional, const bot_skeleton &field) {
	    Rim trial = rim;
	    ON_Brep fit;
	    try {
		if (chart_component(fit,trial,part,field,regional,opt,budget,tol) &&
			fit.m_F.Count() > 0 && size_t(fit.m_F.Count()) < group.size() &&
			(!local.m_F.Count() || fit.m_F.Count() < local.m_F.Count())) {
		    piece.guided = !field.owner.empty();
		    local = fit;
		    piece.split = std::move(trial.split);
		}
	    } catch (const std::runtime_error &e) {
		bu_vls_printf(log,"Keeping previous component: %s\n",e.what());
	    }
	};
	attempt(false,{});
	if (opt.tensor && !opt.no_regrowth && local.m_F.Count() != 1)
	    attempt(true,{});
	if (!graph.owner.empty() && local.m_F.Count() != 1) {
	    // Cutting first would move or erase the original junctions.
	    bot_skeleton field;
	    field.nodes = graph.nodes;
	    field.neighbors = graph.neighbors;
	    field.owner.resize(ids.size());
	    for (const auto &id : ids)
		field.owner[id.second] = graph.owner[id.first];
	    attempt(true,field);
	}
    }

    bool assemble(Hybrid &out, const std::vector<bool> &active, int incumbent)
    {
	const int bands = int(active.size());
	std::vector<bool> seen(b.m_F.Count());
	Faces keep;
	std::set<int> split;
	int faces = int(std::count(active.begin(),active.end(),true));
	std::vector<const ResidualFit *> pieces;
	for (int seed = 0; seed < b.m_F.Count(); ++seed) {
	    if (seen[seed] || (seed < bands && active[seed]))
		continue;
	    Faces group{seed};
	    std::vector<int> edges;
	    seen[seed] = true;
	    for (size_t j = 0; j < group.size(); ++j) {
		const auto *loop = b.m_F[group[j]].OuterLoop();
		for (int k = 0; k < loop->TrimCount(); ++k) {
		    const auto *t = loop->Trim(k);
		    const auto *e = t->Edge();
		    const int other = e->Trim(e->Trim(0) == t ? 1 : 0)->Face()->m_face_index;
		    if (other < bands && active[other])
			edges.push_back(e->m_edge_index);
		    else if (!seen[other]) {
			seen[other] = true;
			group.push_back(other);
		    }
		}
	    }
	    auto [it,fresh] = cache.try_emplace(std::move(group));
	    auto &piece = it->second;
	    const auto &source = it->first;
	    if (fresh && source.size() > 1) {
		// Count only new fits that absorb a band. Bound the
		// total additional input to one pass over the shell.
		if (seed < bands) {
		    size_t triangles = 0;
		    for (int fi : source)
			triangles += report.face_sources[fi].size();
		    if (triangles > remaining) {
			cache.erase(it);
			return false;
		    }
		    remaining -= triangles;
		    ++attempts;
		}
		refit(piece,source,edges);
	    }
	    if (piece.fit.m_F.Count()) {
		pieces.push_back(&piece);
		if (piece.guided)
		    ++out.guided;
		split.insert(piece.split.begin(),piece.split.end());
		out.replaced += int(source.size());
		faces += piece.fit.m_F.Count();
	    } else {
		if (seed < bands)
		    return false;
		// A leftover single triangle signals an irregular
		// transition. Try charting across a neighboring band
		// only when the first fit left such a transition.
		auto triangle = [&](int fi) { return report.face_sources[fi].size() == 1; };
		if (std::any_of(source.begin(),source.end(),triangle))
		    mark_neighbors(out.retry,edges,active);
		keep.insert(keep.end(),source.begin(),source.end());
		faces += int(source.size());
	    }
	}
	if (faces >= incumbent || !cut_lofts(out.shell,b,active,split,tol))
	    return false;
	out.splits = split.size();
	if (!keep.empty()) {
	    std::unique_ptr<ON_Brep> other(b.SubBrep(int(keep.size()),keep.data()));
	    if (!other)
		return false;
	    out.shell.Append(*other);
	}
	for (auto piece : pieces)
	    out.shell.Append(piece->fit);
	brep_assembly_result result;
	return brep_assemble(out.shell,tol,&result) && result.solid && !result.ambiguous_edges;
    }
};

} // namespace

// Reuse the chart fit. Transfer split trims along each fixed rim
// segment to its new parameter interval. Rebuild the two uses of
// each periodic seam from the new surface in one assembly.
bool
bot_smooth_sections(ON_Brep &out, const ON_Brep &linear, const bot_section_nets &nets, bool compact, double tol)
{
    if (nets.size() > size_t(linear.m_F.Count()) ||
	    !cut_lofts(out,linear,std::vector<bool>(nets.size(),true),{},tol,&nets,compact))
	return false;
    Faces rest;
    for (int i = int(nets.size()); i < linear.m_F.Count(); ++i)
	rest.push_back(i);
    if (!rest.empty()) {
	std::unique_ptr<ON_Brep> charts(linear.SubBrep(int(rest.size()),rest.data()));
	if (!charts)
	    return false;
	out.Append(*charts);
    }
    brep_assembly_result result;
    return brep_assemble(out,tol,&result) && result.solid && !result.ambiguous_edges;
}

bool
bot_chart_residuals(ON_Brep &out, const ON_Brep &b, const brep_anchor_result &report, bot_loft_totals &totals,
	const bot_shell &mesh, const bot_skeleton &graph, const std::vector<brep_crease> &features,
	bot_fit_options opt, double budget, double tol, bu_vls *log)
{
    if (opt.layout == bot_layout::loft)
	opt.tensor = opt.smooth = 1;
    LoftTrial trial{b,report,mesh,graph,opt,budget,tol,log,{},mesh.faces.size()};
    std::vector<bool> active(report.lofts,true);
    auto best = std::make_unique<Hybrid>();
    if (!trial.assemble(*best,active,b.m_F.Count())) {
	if (best->retry.empty() || report.lofts < 2)
	    return false;
	best->shell = b;
    }

    // The anchored solver emits bands largest first. Prefer testing
    // the smallest cuts and preserve at least one complete sweep.
    size_t count = report.lofts, cells = report.loft_cells;
    bot_chart_cost current;
    for (int i = int(active.size())-1; i >= 0 && count > 1 && trial.remaining; --i) {
	if (!best->retry.count(i))
	    continue;
	active[i] = false;
	auto candidate = std::make_unique<Hybrid>();
	bot_chart_cost cost;
	if (!trial.assemble(*candidate,active,best->shell.m_F.Count())) {
	    active[i] = true;
	    continue;
	}
	if (!current.faces && !current.measure(best->shell,tol,false,false,&features))
	    break;
	if (cost.measure(candidate->shell,tol,false,false,&features) && cost.improves(current,tol,0,false)) {
	    best.swap(candidate);
	    current = cost;
	    --count;
	    cells -= report.face_sources[i].size()/2;
	} else {
	    active[i] = true;
	}
    }
    if (trial.attempts)
	bu_vls_printf(log,"Loft transitions: %zu refits, kept %zu of %zu lofts\n",
		trial.attempts,count,report.lofts);
    if (best->shell.m_F.Count() >= b.m_F.Count())
	return false;
    out = best->shell;
    totals = {count,cells};
    bu_vls_printf(log,"Constrained charts: %d residual faces to %d, %zu split trims\n",
	    best->replaced,best->replaced+out.m_F.Count()-b.m_F.Count(),best->splits);
    if (best->guided)
	bu_vls_printf(log,"Selected branch-guided charts in %d residual components\n",best->guided);
    return true;
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
