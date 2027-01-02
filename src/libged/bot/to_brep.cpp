/*                     T O _ B R E P . C P P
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

#include <algorithm>
#include <cmath>
#include <climits>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <utility>

#include "bg/lseg.h"
#include "bg/tri_pt.h"
#include "bg/trimesh.h"
#include "brep/assembly.h"
#include "brep/cdt.h"
#include "./brep_fit.h"
#include "./brep_local.h"
#include "./ged_bot.h"
#ifdef BOT_BREP_SUMMARY
#  include "bu/datetime.h"
#  include "bu/file.h"
#  include "./brep_summary.h"
#endif


namespace {

struct sheet_data {
    bg_trimesh_sheet sheet = BG_TRIMESH_SHEET_INIT;
    ~sheet_data() { bg_trimesh_sheet_free(&sheet); }
};


// Keep the original vertex and face order available for the spherical
// hierarchy. Walking a shell breadth first changes collapse tie breaks
// and the initial chart placement on non-star-shaped components.
struct Component : bot_shell {
    std::vector<int> vertex_ids, face_ids, sheet_ids;
    double diagonal = 0;
    double movement = 0;
    double clearance = 0;
    ON_BoundingBox box;

    bot_shell source_order() const
    {
	auto order = [](const std::vector<int> &ids) {
	    std::vector<int> result(ids.size());
	    std::iota(result.begin(),result.end(),0);
	    std::stable_sort(result.begin(),result.end(),[&ids](int a, int b) {
		return ids[a] < ids[b];
	    });
	    return result;
	};
	bot_shell sorted;
	std::vector<int> remap(points.size());
	for (int i : order(vertex_ids)) {
	    remap[i] = int(sorted.points.size());
	    sorted.points.push_back(points[i]);
	}
	for (int i : order(face_ids)) {
	    const auto &f = faces[i];
	    sorted.faces.push_back({remap[f[0]],remap[f[1]],remap[f[2]]});
	}
	return sorted;
    }
};

/* Split only by connectivity after libbg has separated disconnected
 * vertex fans.  Independent shells need independent error budgets. */
static std::vector<Component>
components(const bg_trimesh_sheet &s, const rt_bot_internal &bot)
{
    std::vector<std::vector<int>> adjacent(s.num_vertices);
    for (int i = 0; i < s.num_faces; ++i)
	for (int j = 0; j < 3; ++j)
	    adjacent[s.faces[3*i+j]].push_back(i);

    std::vector<Component> shells;
    std::vector<int> index(s.num_vertices, -1);
    std::vector<bool> seen(s.num_faces);
    for (int seed = 0; seed < s.num_faces; ++seed) {
	if (seen[seed])
	    continue;
	shells.emplace_back();
	auto &mesh = shells.back();
	std::vector<int> queue{seed};
	seen[seed] = true;
	for (size_t k = 0; k < queue.size(); ++k) {
	    std::array<int, 3> triangle;
	    for (int j = 0; j < 3; ++j) {
		const int v = s.faces[3*queue[k]+j];
		if (index[v] < 0) {
		    index[v] = (int)mesh.points.size();
		    mesh.vertex_ids.push_back(s.vertex_sources[v]);
		    if (bot.mode == RT_BOT_SOLID)
			mesh.sheet_ids.push_back(v);
		    mesh.points.emplace_back(bot.vertices + 3*s.vertex_sources[v]);
		    mesh.box.Set(mesh.points.back(),true);
		    for (int f : adjacent[v]) {
			if (seen[f])
			    continue;
			seen[f] = true;
			queue.push_back(f);
		    }
		}
		triangle[j] = index[v];
	    }
	    mesh.face_ids.push_back(s.face_sources[queue[k]]);
	    mesh.faces.push_back(triangle);
	}
    }
    for (auto &shell : shells)
	shell.diagonal = shell.box.Diagonal().Length();
    return shells;
}


// Check all solid faces together, including crossings within one shell
// and between components whose bounding boxes only partially overlap.
// The original box defines the allowance even after vertices move.
static void
validate_solid(std::vector<Component> &shells, const bg_trimesh_sheet &s,
	double relative, bu_vls *log)
{
    auto points = std::make_unique<point_t[]>(s.num_vertices);
    std::vector<fastf_t> limits(s.num_vertices);
    for (const auto &shell : shells) {
	const double budget = relative * shell.diagonal;
	for (size_t i = 0; i < shell.points.size(); ++i) {
	    const int v = shell.sheet_ids[i];
	    VMOVE(points[v], shell.points[i]);
	    limits[v] = budget;
	}
    }
    if (bg_trimesh_solid2(s.num_vertices, s.num_faces, &points[0][0], s.faces, nullptr))
	throw std::runtime_error("Solid BOT requires closed, oriented shells");
    const int status = bg_trimesh_untangle(s.faces, s.num_faces, points.get(), s.num_vertices, limits.data());
    if (status == -2)
	throw std::runtime_error("Solid BOT self-intersects and could not be separated within the vertex allowance");
    if (status < 0)
	throw std::runtime_error("Cannot validate solid BOT intersections");
    if (!status)
	return;

    for (size_t k = 0; k < shells.size(); ++k) {
	auto &shell = shells[k];
	ON_BoundingBox box;
	for (size_t i = 0; i < shell.points.size(); ++i) {
	    const ON_3dPoint p(points[shell.sheet_ids[i]]);
	    shell.movement = std::max(shell.movement, p.DistanceTo(shell.points[i]));
	    shell.points[i] = p;
	    box.Set(p, true);
	}
	if (shell.movement > 0) {
	    bu_vls_printf(log, "Intersection repair: shell %zu, maximum displacement %.9g mm\n",
		    k+1, shell.movement);
	    shell.box = box;
	}
    }
}


static double
triangle_gap(const bot_shell &first, const std::array<int, 3> &t,
	const bot_shell &second, const std::array<int, 3> &u)
{
    const auto &a = first.points;
    const auto &b = second.points;
    // The closest features of two disjoint triangles are
    // vertex/face or edge/edge. The solid preflight has
    // already ruled out penetration and contact.
    double gap = std::numeric_limits<double>::max();
    for (int j = 0; j < 3; ++j) {
	gap = std::min(gap, bg_tri_closest_pt(nullptr, a[t[j]], b[u[0]], b[u[1]], b[u[2]]));
	gap = std::min(gap, bg_tri_closest_pt(nullptr, b[u[j]], a[t[0]], a[t[1]], a[t[2]]));
	for (int k = 0; k < 3; ++k) {
	    const double d2 = bg_distsq_lseg3_lseg3(nullptr, nullptr,
		    a[t[j]], a[t[(j+1)%3]], b[u[k]], b[u[(k+1)%3]]);
	    gap = std::min(gap, std::sqrt(d2));
	}
    }
    return gap;
}


// A face on each component can move toward the other one. Query only
// pairs whose displacement envelopes overlap, including the optional
// second budget for developable surfaces.
static void
limit_clearance(std::vector<Component> &shells)
{
    if (shells.size() < 2)
	return;

    ON_RTree tree;
    struct Entry {
	const std::array<int, 3> *face;
	Component *shell;
    };
    std::vector<Entry> entries;
    for (auto &s : shells) {
	auto envelope = [&](const std::array<int, 3> &t) {
	    ON_BoundingBox box;
	    for (int v : t)
		box.Set(s.points[v], true);
	    const double d = s.clearance;
	    const ON_3dVector r(d, d, d);
	    return ON_BoundingBox(box.m_min-r, box.m_max+r);
	};
	// Insert after querying so even a large shell never visits its
	// own faces. A box inserted before a later reduction stays safe.
	if (!entries.empty()) {
	    ON_SimpleArray<int> hits;
	    for (const auto &t : s.faces) {
		const auto box = envelope(t);
		hits.SetCount(0);
		if (!tree.Search(box.m_min, box.m_max, hits))
		    throw std::runtime_error("Cannot query shell clearance");
		for (int h = 0; h < hits.Count(); ++h) {
		    const auto &entry = entries[hits[h]];
		    auto &other = *entry.shell;
		    const auto &u = *entry.face;
		    const double gap = triangle_gap(s, t, other, u);
		    if (gap <= s.clearance + other.clearance) {
			// Retain a gap even when both fits reach their limits.
			constexpr double per_side = 0.45;
			s.clearance = std::min(s.clearance, per_side*gap);
			other.clearance = std::min(other.clearance, per_side*gap);
		    }
		}
	    }
	}
	for (const auto &t : s.faces) {
	    const auto box = envelope(t);
	    if (!tree.Insert(box.m_min, box.m_max, int(entries.size())))
		throw std::runtime_error("Cannot index solid shell");
	    entries.push_back({&t, &s});
	}
    }
}


// Parity determines the material side for an unoriented solid. A
// vertex is a reliable witness for the whole connected component
// only after excluding contact or intersection between shells.
static std::vector<bool>
cavities(const std::vector<Component> &shells, const rt_bot_internal &bot)
{
    std::vector<bool> inside(shells.size(),false);
    if (shells.size() < 2 || bot.mode != RT_BOT_SOLID || bot.orientation != RT_BOT_UNORIENTED)
	return inside;

    for (size_t i = 0; i < shells.size(); ++i) {
	const auto &inner = shells[i];
	for (const auto &outer : shells) {
	    if (&inner == &outer || !outer.box.Includes(inner.box))
		continue;
	    // Sum oriented solid angles. Take the absolute winding
	    // number since the containing shell may itself be reversed.
	    const auto &p = inner.points.front();
	    double angle = 0;
	    for (const auto &t : outer.faces) {
		ON_3dVector a = outer.points[t[0]]-p;
		ON_3dVector b = outer.points[t[1]]-p;
		ON_3dVector c = outer.points[t[2]]-p;
		if (!a.Unitize() || !b.Unitize() || !c.Unitize())
		    throw std::runtime_error("Indeterminate solid nesting");
		angle += 2*std::atan2(a*ON_CrossProduct(b,c),1+a*b+b*c+c*a);
	    }
	    const double winding = std::abs(angle)/(4*ON_PI);
	    if (!(std::min(winding,std::abs(winding-1)) <= ON_SQRT_EPSILON))
		throw std::runtime_error("Ambiguous winding for solid nesting");
	    if (winding > 0.5)
		inside[i] = !inside[i];
	}
    }
    return inside;
}


/* Use one shared indexed edge even when two incident triangles have
 * unrelated UV frames.  The affine support extends past the diagonal
 * trim, avoiding a collapsed fourth side and a singular surface. */
static bool
faceted(ON_Brep &b, const bot_shell &mesh, double tol)
{
    for (const auto &p : mesh.points)
	b.NewVertex(p, tol);
    std::map<std::pair<int, int>, int> edges;
    for (const auto &t : mesh.faces) {
	const auto &a = mesh.points[t[0]];
	const auto &b0 = mesh.points[t[1]];
	const auto &c = mesh.points[t[2]];
	const double u = a.DistanceTo(b0), v = a.DistanceTo(c);
	const ON_2dPoint uv[] = {ON_2dPoint(0, 0), ON_2dPoint(u, 0), ON_2dPoint(0, v)};
	std::unique_ptr<ON_NurbsSurface> surface(new ON_NurbsSurface(3, false, 2, 2, 2, 2));
	surface->SetKnot(0, 0, 0);
	surface->SetKnot(0, 1, u);
	surface->SetKnot(1, 0, 0);
	surface->SetKnot(1, 1, v);
	surface->SetCV(0, 0, a);
	surface->SetCV(1, 0, b0);
	surface->SetCV(0, 1, c);
	surface->SetCV(1, 1, b0 + (c-a));
	if (!surface->IsValid())
	    return false;
	auto &face = b.NewFace(b.AddSurface(surface.release()));
	auto &loop = b.NewLoop(ON_BrepLoop::outer, face);
	for (int j = 0; j < 3; ++j) {
	    const int k = (j+1)%3;
	    const int lo = std::min(t[j], t[k]), hi = std::max(t[j], t[k]);
	    auto e = edges.emplace(std::make_pair(lo, hi), b.m_E.Count());
	    if (e.second) {
		int ci = b.AddEdgeCurve(new ON_LineCurve(mesh.points[lo], mesh.points[hi]));
		b.NewEdge(b.m_V[lo], b.m_V[hi], ci, NULL, tol);
	    }
	    int ti = b.AddTrimCurve(new ON_LineCurve(uv[j], uv[k]));
	    auto &trim = b.NewTrim(b.m_E[e.first->second], t[j] != lo, loop, ti);
	    trim.m_tolerance[0] = trim.m_tolerance[1] = tol;
	}
    }
    b.SetTrimTypeFlags();
    b.SetTrimIsoFlags();
    b.SetTrimBoundingBoxes(false);
    return brep_set_edge_endpoint_tolerances(b, tol);
}


static bool
valid(const ON_Brep &b, bool solid)
{
    bool oriented = false, open = false;
    return b.m_F.Count() && b.IsValid() && b.IsValidTopology() &&
	b.IsValidGeometry() && b.IsValidTolerancesAndFlags() &&
	b.IsManifold(&oriented, &open) && oriented && (!solid || (!open && b.IsSolid()));
}


using Crossings = std::set<std::pair<int,int>>;

// Independent tessellations can disagree along a common trim. Screen
// strict piercings between faces with no shared topological vertex.
// This is a rejection test, not a proof over the continuous surfaces.
static bool
screen_solid(ON_Brep &shell, bu_vls *log, Crossings *crossings = nullptr)
{
    struct Samples {
	int *faces = nullptr;
	point_t *points = nullptr;
	vect_t *normals = nullptr;
	std::vector<int> owner;
	std::vector<std::vector<int>> corners;
	Crossings *pairs = nullptr;

	~Samples()
	{
	    bu_free(faces, "screen faces");
	    bu_free(points, "screen points");
	    bu_free(normals, "screen normals");
	}
    } samples;
    samples.pairs = crossings;
    samples.corners.resize(shell.m_F.Count());
    for (int i = 0; i < shell.m_T.Count(); ++i) {
	const auto &trim = shell.m_T[i];
	auto &vertices = samples.corners[trim.FaceIndexOf()];
	vertices.push_back(trim.m_vi[0]);
    }
    for (auto &v : samples.corners)
	std::sort(v.begin(), v.end());

    brep_cdt_fast_options options;
    brep_cdt_fast_options_default(&options);
    options.allow_partial = 0;
    options.face_output_data = &samples;
    options.face_output = [](int index, size_t first, size_t count, size_t, size_t, void *data) {
	auto &owner = static_cast<Samples *>(data)->owner;
	if (owner.size() < first+count)
	    owner.resize(first+count, -1);
	std::fill(owner.begin()+first, owner.begin()+first+count, index);
    };
    int n = 0, m = 0;
    bg_tess_tol tess = BG_TESS_TOL_INIT_TOL;
    bn_tol tol = BN_TOL_INIT_TOL;
    // Use finer chords than a display overview, within the standard
    // fast tessellator limits. Never pass a partial screen as complete.
    tess.rel = 0.00005;
    tol.dist = ON_ZERO_TOLERANCE;
    tol.dist_sq = tol.dist*tol.dist;
    if (brep_cdt_fast_ex(&samples.faces, &n, &samples.normals, &samples.points, &m,
		&shell, -1, &tess, &tol, &options, nullptr) != BREP_CDT_FAST_OK ||
	    n <= 0 || samples.owner.size() != size_t(n) ||
	    std::find(samples.owner.begin(), samples.owner.end(), -1) != samples.owner.end()) {
	if (log)
	    bu_vls_printf(log, "Incomplete solid intersection screen\n");
	return false;
    }
    auto unrelated = [](size_t i, size_t j, void *data) -> int {
	auto &s = *static_cast<Samples *>(data);
	const int a = s.owner[i], b = s.owner[j];
	if (a == b)
	    return 0;
	const auto &other = s.corners[b];
	for (int v : s.corners[a])
	    if (std::binary_search(other.begin(), other.end(), v))
		return 0;
	return !s.pairs || !s.pairs->count(std::minmax(a,b));
    };
    auto record = [](size_t i, size_t j, void *data) -> int {
	auto &s = *static_cast<Samples *>(data);
	if (!s.pairs)
	    return 1;
	s.pairs->insert(std::minmax(s.owner[i], s.owner[j]));
	// Bound storage for pathological overlaps. Fall back to the
	// whole shell when the conflict graph becomes too dense.
	if (s.pairs->size() > s.corners.size()) {
	    s.pairs->clear();
	    return 1;
	}
	return 0;
    };
    const int status = bg_trimesh_crossings(samples.faces, n, samples.points, m, unrelated, record, &samples);
    if (status < 0 && crossings)
	crossings->clear();
    if (status && log)
	bu_vls_strcat(log, status < 0 ? "Invalid solid intersection samples\n" : "Sampled solid crossing\n");
    return !status;
}


// A chart can cut across a narrow gap even when its distance bound
// holds. Pin the vertices and reduce the allowed bulge geometrically.
// Cover two orders of magnitude with a bounded number of fit attempts.
template <typename Accept>
static bool
retry_anchored(const bot_shell &mesh, const bot_fit_options &opt, double limit, double tol,
	bu_vls *log, Accept accept)
{
    if (opt.layout != bot_layout::automatic || !opt.smooth || opt.crease > 90)
	return false;
    constexpr int max_trials = 5;
    constexpr double reduction = 0.25;
    const auto knots = opt.keep_knots ? brep_anchor_knots::keep : brep_anchor_knots::adaptive;
    for (int trial = 0; trial < max_trials && limit > tol; ++trial, limit *= reduction) {
	ON_Brep shell;
	brep_anchor_result report;
	if (brep_fit_anchored(shell, mesh.points, mesh.faces, limit, opt.crease, tol,
		    report, opt.tensor, knots) && accept(shell)) {
	    bu_vls_printf(log, "Accepted anchored retry %d, bound %.9g mm\n", trial+1, report.bound);
	    return true;
	}
    }
    return false;
}


// Prefer a face involved in many crossings. A single bad fit can
// pierce a whole row of otherwise sound charts. Try the opposite
// choice and finally both sides before giving up on a local repair.
static bool
repair_charts(ON_Brep &shell, const bot_shell &mesh, const Crossings &pairs,
	const bot_fit_options &opt, double limit, double tol, bu_vls *log)
{
    if (pairs.empty())
	return false;
    std::vector<size_t> degree(shell.m_F.Count());
    for (auto [a,b] : pairs) {
	++degree[a];
	++degree[b];
    }
    std::set<int> primary, alternate, both;
    for (auto [a,b] : pairs) {
	if (degree[a] < degree[b])
	    std::swap(a,b);
	primary.insert(a);
	alternate.insert(b);
	both.insert(a);
	both.insert(b);
    }
    bot_chart_trace trace;
    if (!trace.build(mesh))
	return false;
    for (const auto *remove : {&primary,&alternate,&both}) {
	bot_shell part;
	if (!trace.extract(part, shell, *remove, tol))
	    continue;
	std::vector<int> keep;
	for (int i = 0; i < shell.m_F.Count(); ++i)
	    if (!remove->count(i))
		keep.push_back(i);
	if (keep.empty())
	    continue;
	std::unique_ptr<ON_Brep> outside(shell.SubBrep(int(keep.size()), keep.data()));
	if (!outside)
	    continue;
	// Every trial starts at the cleaned triangles, never the last
	// approximation. Only the cut edges are open for sewing.
	auto sew = [&](const ON_Brep &fill) {
	    ON_Brep trial(*outside);
	    trial.Append(fill);
	    brep_assembly_result report;
	    if (!brep_assemble(trial, tol, &report) || !report.solid || report.ambiguous_edges ||
		    !valid(trial, true) || !screen_solid(trial, nullptr))
		return false;
	    bu_vls_printf(log, "Local intersection repair: crossing pairs %zu, faces %zu -> %d, "
		    "%zu retained\n", pairs.size(), remove->size(), fill.m_F.Count(), keep.size());
	    shell = trial;
	    return true;
	};
	if (retry_anchored(part, opt, limit, tol, log, sew))
	    return true;
	ON_Brep planes;
	if (faceted(planes, part, tol)) {
	    brep_simplify_planar_patches(planes, tol);
	    if (sew(planes))
		return true;
	}
    }
    return false;
}


// A sphere contributes six biquartic nets before subdivision. Limit
// adaptive growth to the cost of one bicubic patch per source triangle.
static bool
spherical(ON_Brep &out, const Component &component, double limit, bu_vls *log)
{
    const auto mesh = component.source_order();
    constexpr size_t seed = 6*5*5, bicubic = 4*4;
    const size_t budget = std::max(seed,bicubic*mesh.faces.size());
    brep_spherical_result report;
    if (!brep_fit_spherical(out,mesh.points,mesh.faces,limit,budget,report) || !valid(out,true))
	return false;
    const auto &level = report.levels.back();
    bu_vls_printf(log,"Spherical fit: %zu faces, %zu controls, sampled peak %.9g mm\n",
	    level.faces,level.controls,level.peak);
    return true;
}

static bool
prefer_sphere(const ON_Brep &charts, const ON_Brep &sphere, double tol, bu_vls *log)
{
    if (sphere.m_F.Count() > charts.m_F.Count()) {
	bu_vls_printf(log,"Keeping charts: fewer faces (%d)\n",charts.m_F.Count());
	return false;
    }
    bot_chart_cost a, b;
    if (!a.measure(charts,tol) || !b.measure(sphere,tol)) {
	bu_vls_printf(log,"Keeping charts: could not match edge samples\n");
	return false;
    }
    bu_vls_printf(log,"Chart and spherical layouts: %d/%d faces, %zu/%zu controls, "
	    "normal RMS %.6g/%.6g deg, obtuse joins %.6g/%.6g mm\n",
	    charts.m_F.Count(),sphere.m_F.Count(),a.controls,b.controls,
	    std::sqrt(a.mean_square)*RAD2DEG,std::sqrt(b.mean_square)*RAD2DEG,
	    a.obtuse_length,b.obtuse_length);
    // Reject any increase in edge length with opposing normals.
    // A larger net must earn its cost in mean square angle.
    return b.obtuse_length <= a.obtuse_length && b.mean_square < a.mean_square &&
	b.mean_square*b.controls < a.mean_square*a.controls;
}

// Fewer joins can raise the mean jump simply by removing smooth
// edges. Compare the integral over all joins, including any new
// seams, and separately limit the length with opposing normals.
static bool
prefer_charts(bot_chart_net &original, bot_chart_net &trial,
	double growth, size_t &baseline, bu_vls *log, bool guided = false, bool balance = false)
{
    if (!guided && trial.shell.m_F.Count() > original.shell.m_F.Count())
	return false;
    if (!original.measure(balance) || !trial.measure(balance)) {
	bu_vls_printf(log,"Could not match chart edge samples\n");
	return false;
    }
    const auto &a = original.cost, &b = trial.cost;
    const double tol = original.tol;
    bu_vls_printf(log,"Current/trial charts: %d/%d faces, %zu/%zu controls, "
	    "integrated squared jump %.6g/%.6g rad^2 mm, obtuse joins %.6g/%.6g mm\n",
	    a.faces,b.faces,a.controls,b.controls,
	    a.integral,b.integral,a.obtuse_length,b.obtuse_length);
    if (balance) {
	bu_vls_printf(log,"Current/balanced: %zu/%zu seam ends, perimeter norm %.6g/%.6g mm, seams %.6g/%.6g mm\n",
		a.ends,b.ends,a.perimeter_norm,b.perimeter_norm,a.length,b.length);
	if (!b.improves_shape(a,tol))
	    return false;
    } else if (b.faces > a.faces)
	bu_vls_printf(log,"Internal seam length: %.6g/%.6g mm\n",a.length,b.length);
    // Anchor the allowance to the first fit so it cannot compound
    // across successive improvements. Keep the default monotone.
    if (!baseline)
	baseline = a.controls;
    return b.improves(a,tol,growth > 0 ? baseline * (1 + growth) : 0,guided);
}


static bool
fit_layout(ON_Brep &out, const Component &mesh, bot_skeleton &graph, bool solid, const bot_fit_options &opt,
	double limit, double tol, bu_vls *log, bool &charted)
{
    bool uncreased = false, fitted = false;
    // Pairing and disk assignment optimize local objectives. Compare
    // their finished shells against the best result retained so far.
    size_t baseline = 0;
    ON_Brep reduced;
    bot_chart_net best{out,tol}, compact{reduced,tol};
    auto prefer_reduced = [&](bot_chart_net &full, bot_chart_net &smaller) {
	size_t reference = 0;
	return smaller.shell.m_F.Count() == full.shell.m_F.Count() && valid(smaller.shell,solid) &&
	    prefer_charts(full,smaller,0,reference,log);
    };
    std::unique_ptr<bot_chart_source> source;
    bot_pairing winner = bot_pairing::initial;
    const std::pair<bot_pairing,const char *> trials[] = {
	{bot_pairing::initial,"initial"}, {bot_pairing::weighted,"weighted"},
	{bot_pairing::regional,"region-guided"}, {bot_pairing::coherent,"coherent"},
	{bot_pairing::branches,"branch-guided"}, {bot_pairing::collars,"junction-ring"}
    };
    for (const auto &[pairing,name] : trials) {
	if (pairing != bot_pairing::initial && (!opt.tensor || (fitted && out.m_F.Count() == 1)))
	    break;
	const bool guided = pairing == bot_pairing::branches || pairing == bot_pairing::collars;
	if ((guided && !opt.skeleton) ||
		(pairing == bot_pairing::weighted && opt.no_exchanges) ||
		(pairing == bot_pairing::regional && opt.no_regrowth) ||
		(pairing == bot_pairing::coherent && (opt.no_regrowth || opt.no_coherence)))
	    continue;
	try {
	    bot_chart_fit initial, reassigned;
	    if (!bot_fit_shell(initial,reassigned,mesh,opt,limit,tol,pairing,graph,uncreased,log,false))
		continue;
	    bool selected = false;
	    for (auto *candidate : {&initial,&reassigned}) {
		if (!candidate->full.m_F.Count() || !valid(candidate->full,solid))
		    continue;
		bot_chart_net full{candidate->full,tol}, smaller{candidate->reduced,tol};
		if (fitted && !prefer_charts(best,full,opt.control_growth,baseline,log,guided))
		    continue;
		// A smaller full net can lose its advantage after degree
		// reduction. A branch trial must also beat the chart fit
		// the command would otherwise return.
		if (guided && fitted && (reduced.m_F.Count() || candidate->reduced.m_F.Count())) {
		    const bool reduce_current = prefer_reduced(best,compact);
		    const bool reduce_trial = prefer_reduced(full,smaller);
		    if ((reduce_current || reduce_trial) &&
			    !prefer_charts(reduce_current ? compact : best, reduce_trial ? smaller : full,
				opt.control_growth,baseline,log,guided))
			continue;
		}
		best.replace(full);
		compact.replace(smaller);
		source = std::move(candidate->source);
		winner = pairing;
		selected = fitted = true;
		if (candidate == &reassigned)
		    bu_vls_printf(log,"Selected reassigned charts\n");
	    }
	    if (pairing != bot_pairing::initial)
		bu_vls_printf(log,"%s %s pairing\n",selected ? "Selected" : "Rejected",name);
	} catch (const std::runtime_error &e) {
	    bu_vls_printf(log,"Chart fit: %s\n",e.what());
	}
    }
    // A closed triangular sphere must have F = 2V - 4. The fitter
    // checks orientation, links and coverage before accepting a map.
    if (opt.layout == bot_layout::automatic && solid && mesh.points.size() >= 4 &&
	    mesh.faces.size() == 2*mesh.points.size()-4) {
	if (!uncreased) {
	    bu_vls_printf(log,"Skipping spherical layout: need a crease-free chart layout\n");
	} else {
	    ON_Brep candidate;
	    if (!spherical(candidate,mesh,limit,log)) {
		bu_vls_printf(log,"Spherical fit failed checks or control budget\n");
	    } else if (!fitted || prefer_sphere(out,candidate,tol,log)) {
		out = candidate;
		bu_vls_printf(log,"Selected spherical layout\n");
		return true;
	    }
	}
    }
    if (fitted && prefer_reduced(best,compact)) {
	best.replace(compact);
	bu_vls_printf(log,"Selected reduced control net\n");
    }
    // Repack only the winning chart pairing, and compare the finished
    // nets. Leave spherical selection and the original chart fallback intact.
    if (fitted && opt.tensor && !opt.no_balance && out.m_F.Count() > 1) {
	try {
	    bot_chart_fit initial, reassigned;
	    if (bot_fit_shell(initial,reassigned,mesh,opt,limit,tol,winner,graph,uncreased,log,true)) {
		const bool guided = winner == bot_pairing::branches || winner == bot_pairing::collars;
		bool selected = false;
		for (auto *candidate : {&initial,&reassigned}) {
		    if (!candidate->full.m_F.Count() || !valid(candidate->full,solid))
			continue;
		    bot_chart_net full{candidate->full,tol}, smaller{candidate->reduced,tol};
		    auto &net = prefer_reduced(full,smaller) ? smaller : full;
		    if (prefer_charts(best,net,opt.control_growth,baseline,log,guided,true)) {
			source = std::move(candidate->source);
			best.replace(net);
			selected = true;
		    }
		}
		bu_vls_printf(log,"%s balanced charts\n",selected ? "Selected" : "Rejected");
	    }
	} catch (const std::runtime_error &e) {
	    bu_vls_printf(log,"Balanced chart fit: %s\n",e.what());
	}
    }
    if (source && out.m_F.Count() > 1) {
	ON_Brep smaller;
	auto &trial = source->shell;
	if (brep_route_shell(trial,source->patches,source->sharp,source->bounds,opt,limit,tol,log,
		    !opt.no_degree_reduction && !opt.keep_knots ? &smaller : nullptr) && valid(trial,solid)) {
	    bot_chart_net full{trial,tol}, reduced_trial{smaller,tol};
	    auto &net = prefer_reduced(full,reduced_trial) ? reduced_trial : full;
	    if (best.measure(true) && net.measure(true)) {
		const auto &before = best.cost, &after = net.cost;
		const bool select = after.straighter(before,tol);
		bu_vls_printf(log,"%s seam routing: %zu/%zu ends, %zu/%zu bends, %.6g/%.6g mm, "
			"perimeter norm %.6g/%.6g mm, controls %zu/%zu, squared jump %.6g/%.6g rad^2 mm, "
			"obtuse joins %.6g/%.6g mm\n",select ? "Selected" : "Rejected",
			before.ends,after.ends,before.bends,after.bends,before.length,after.length,
			before.perimeter_norm,after.perimeter_norm,before.controls,after.controls,
			before.integral,after.integral,before.obtuse_length,after.obtuse_length);
		if (select)
		    best.replace(net);
	    } else {
		bu_vls_printf(log,"Keeping charts: could not match routed edge samples\n");
	    }
	}
    }
    charted = fitted;
    if (fitted)
	bu_vls_printf(log,"Selected chart layout\n");
    return fitted;
}

// Compare on the same sewn shell, including the joins to residual
// charts. Keep the linear option if smoothing loses to another layout.
static void
select_sections(ON_Brep &candidate, bot_chart_cost &trial, const bot_chart_cost *current,
	const bot_section_nets &sections, const std::vector<brep_crease> &features, double tol, bu_vls *log)
{
    const auto count = std::count_if(sections.begin(),sections.end(),
	    [](const auto &net) { return bool(net.smooth); });
    if (!count)
	return;

    auto assemble = [&](ON_Brep &shell, bot_chart_cost &cost, bool compact) {
	return bot_smooth_sections(shell,candidate,sections,compact,tol) && valid(shell,true) &&
	    cost.measure(shell,tol,false,false,&features);
    };
    ON_Brep curved;
    bot_chart_cost after;
    if (!assemble(curved,after,false) || !trial.measure(candidate,tol,false,false,&features)) {
	trial = {};
	bu_vls_printf(log,"Keeping linear sections: curved assembly or normal comparison failed\n");
	return;
    }
    auto acceptable = [&](const bot_chart_cost &cost) {
	return cost.integral+tol < trial.integral && cost.obtuse_length <= trial.obtuse_length+tol &&
	    (!current || cost.improves(*current,tol,0,false));
    };
    // A cheaper band can still worsen its neighbors. Check the
    // compact assembly independently so a failure leaves the full fit.
    if (std::any_of(sections.begin(),sections.end(),[](const auto &net) { return bool(net.compact); })) {
	ON_Brep small;
	bot_chart_cost cost;
	if (assemble(small,cost,true)) {
	    const bool keep = cost.faces == after.faces && cost.improves(after,tol,0,false) && acceptable(cost);
	    bu_vls_printf(log,"%s section reduction: %zu/%zu controls, squared bend error %.9g/%.9g rad^2 mm, "
		    "obtuse joins %.9g/%.9g mm\n",keep ? "Selected" : "Rejected",after.controls,cost.controls,
		    after.integral,cost.integral,after.obtuse_length,cost.obtuse_length);
	    if (keep) {
		curved = small;
		after = cost;
	    }
	} else {
	    bu_vls_printf(log,"Keeping full sections: compact assembly or normal comparison failed\n");
	}
    }
    const bool use = acceptable(after);
    bu_vls_printf(log,"%s higher-order sections: %zu of %zu, %zu/%zu controls, "
	    "squared bend error %.6g/%.6g rad^2 mm, obtuse joins %.6g/%.6g mm\n",
	    use ? "Selected" : "Rejected",size_t(count),sections.size(),trial.controls,
	    after.controls,trial.integral,after.integral,trial.obtuse_length,after.obtuse_length);
    if (use) {
	candidate = curved;
	trial = after;
    }
}

// Collapse only zero-length mesh edges. A collapsed rim can contain
// several indices for the same pole. Other shells may touch it without
// sharing any edge, so a coordinate-based weld would join unrelated fans.
static std::vector<int>
collapse_sheet_edges(const rt_bot_internal &bot)
{
    std::vector<int> parent;
    auto root = [&](int i) {
	while (parent[i] != i) {
	    parent[i] = parent[parent[i]];
	    i = parent[i];
	}
	return i;
    };
    for (size_t f = 0; f < bot.num_faces; ++f) {
	const auto *t = &bot.faces[3*f];
	for (int j = 0; j < 3; ++j) {
	    int a = t[j], b = t[(j+1)%3];
	    if (a < 0 || b < 0 || size_t(a) >= bot.num_vertices || size_t(b) >= bot.num_vertices)
		throw std::runtime_error("Invalid BOT face index");
	    if (a == b || !std::equal(bot.vertices+3*a,bot.vertices+3*a+3,bot.vertices+3*b))
		continue;
	    if (parent.empty()) {
		parent.resize(bot.num_vertices);
		std::iota(parent.begin(),parent.end(),0);
	    }
	    a = root(a);
	    b = root(b);
	    parent[std::max(a,b)] = std::min(a,b);
	}
    }
    std::vector<int> faces;
    if (!parent.empty()) {
	faces.resize(3*bot.num_faces);
	std::transform(bot.faces,bot.faces+faces.size(),faces.begin(),root);
    }
    return faces;
}


static std::unique_ptr<ON_Brep>
convert(const rt_bot_internal &bot, bool solid, const bot_fit_options &opt, bu_vls *log)
{
    if (!bot.vertices || !bot.faces || !bot.num_faces || !bot.num_vertices ||
	    bot.num_faces > INT_MAX/3 || bot.num_vertices > INT_MAX/3)
	throw std::runtime_error("Empty or oversized BOT");
    double scale = 0;
    for (size_t i = 0; i < 3*bot.num_vertices; ++i) {
	if (!std::isfinite(bot.vertices[i]))
	    throw std::runtime_error("Nonfinite BOT vertex");
	scale = std::max(scale, std::abs(bot.vertices[i]));
    }
    sheet_data data;
    auto &s = data.sheet;
    const double roundoff = std::numeric_limits<double>::epsilon() * scale;
    const auto collapsed = solid ? std::vector<int>{} : collapse_sheet_edges(bot);
    if (bg_trimesh_repair_sheet(&s, collapsed.empty() ? bot.faces : collapsed.data(), (int)bot.num_faces,
		reinterpret_cast<const point_t *>(bot.vertices), (int)bot.num_vertices,
		2*roundoff, 1) || !s.num_faces)
	throw std::runtime_error("Cannot recover orientable sheets from BOT");
    if (s.degenerate_faces || s.duplicate_faces || s.edge_splits || s.vertex_splits)
	bu_vls_printf(log, "Sheet repair: degenerate=%d duplicates=%d edge_splits=%d vertex_splits=%d\n",
		s.degenerate_faces, s.duplicate_faces, s.edge_splits, s.vertex_splits);

    auto shells = components(s, bot);
    if (solid)
	validate_solid(shells, s, opt.relative, log);
    for (auto &shell : shells) {
	shell.clearance = opt.relative*shell.diagonal - shell.movement +
		opt.adaptive + opt.developable*shell.diagonal;
	if (!std::isfinite(shell.clearance) || shell.clearance < 0 || !(shell.diagonal > 0))
	    throw std::runtime_error("Invalid component scale or fitting budget");
    }
    if (solid)
	limit_clearance(shells);
    const auto inward = cavities(shells,bot);
    std::unique_ptr<ON_Brep> model(new ON_Brep);
    size_t fitted = 0;
    int recovered = 0;
    for (size_t i = 0; i < shells.size(); ++i) {
	auto &mesh = shells[i];
	const double diagonal = mesh.diagonal;
	// On an affine triangle the largest vertex displacement bounds
	// every barycentric point in both directions. Spend only the
	// remaining component allowance on all subsequent fitting trials.
	const double remaining = opt.relative*diagonal - mesh.movement;
	const double fit_budget = std::min(remaining, mesh.clearance);
	const double anchor_limit = std::min(opt.adaptive, mesh.clearance);
	const double extra = std::min(opt.developable*diagonal, mesh.clearance-fit_budget);
	if (mesh.clearance < remaining + opt.adaptive + opt.developable*diagonal)
	    bu_vls_printf(log, "Shell %zu: clearance limits fitting to %.9g mm\n", i+1, mesh.clearance);
	// Sewing must account for roundoff at the input coordinates
	// and across the component. A looser fit to the mesh gives
	// no reason to accept a larger gap along a shared edge.
	const double ulp_guard = 64;
	const double tol = std::max(ON_ZERO_TOLERANCE, ulp_guard*std::max(roundoff,
		    diagonal * std::numeric_limits<double>::epsilon()));
	bool reverse = bot.orientation == RT_BOT_CW;
	if (solid && bot.orientation == RT_BOT_UNORIENTED) {
	    double volume6 = 0;
	    const auto &origin = mesh.points.front();
	    for (const auto &t : mesh.faces)
		volume6 += (mesh.points[t[0]]-origin) * ON_CrossProduct(
			mesh.points[t[1]]-origin, mesh.points[t[2]]-origin);
	    if (!std::isfinite(volume6) || ZERO(volume6))
		throw std::runtime_error("Unoriented solid has no measurable volume");
	    reverse = volume6 < 0;
	}
	if (reverse)
	    for (auto &t : mesh.faces)
		std::swap(t[1], t[2]);

	if (shells.size() > 1)
	    bu_vls_printf(log, "Shell %zu of %zu\n", i+1, shells.size());
	ON_Brep shell;
	bot_skeleton graph;
	bool success = false, charted = false;
	const bool require_loft = opt.layout == bot_layout::loft;
	if (!solid && opt.skeleton && !opt.no_loft && opt.relative > 0 &&
		(require_loft || opt.layout == bot_layout::automatic)) {
	    const auto axes = bot_loft_directions(graph,mesh,log);
	    ON_Brep tube;
	    bot_loft_result result;
	    if (std::none_of(graph.neighbors.begin(),graph.neighbors.end(),
			[](const auto &neighbors) { return neighbors.size() > 2; }) &&
		    bot_fit_tube(tube,mesh,axes,opt,fit_budget,tol,result) &&
		    valid(tube,false)) {
		bu_vls_printf(log,"Selected skeleton-guided tube loft: faces %d, displacement bound %.9g mm\n",
			tube.m_F.Count(),result.bound);
		if (result.smoothed)
		    bu_vls_printf(log,"Higher-order tube fitting: %d surfaces, angular control change %+d\n",
			    result.smoothed,-result.controls_saved);
		if (result.axial_added)
		    bu_vls_printf(log,"Axial cubic fitting: %d knots removed after elevation, %d additional controls\n",
			    result.axial_removed,result.axial_added);
		model->Append(tube);
		++fitted;
		continue;
	    }
	}
	if (require_loft && !solid)
	    throw std::runtime_error("Sheet loft layout requires a compatible open tube on every component within the fitting budget");

	if (opt.adaptive > 0) {
	    brep_anchor_result report;
	    const auto knots = opt.keep_knots ? brep_anchor_knots::keep :
		(opt.no_reparameterize ? brep_anchor_knots::uniform : brep_anchor_knots::adaptive);
	    if (!brep_fit_anchored(shell,mesh.points,mesh.faces,anchor_limit,opt.crease,tol,report,
		    !opt.no_consolidate,knots) ||
		    !valid(shell,solid))
		throw std::runtime_error("Anchored fit failed geometry or topology checks");
	    bu_vls_printf(log, "Anchored: %zu paired, %zu curved edges, %zu joints, "
		    "normal RMS %.6g -> %.6g deg, displacement bound %.9g mm\n",
		    report.paired, report.curved_edges, report.joints, report.rms_before,
		    report.rms_after, report.bound);
	    success = true;
	    if (!opt.no_consolidate)
		bu_vls_printf(log, "Consolidation: %zu groups, %zu faces removed, largest %zu panels, "
			"%zu interior anchors\n", report.groups, report.removed, report.largest, report.interior);
	    if (!opt.no_consolidate && !opt.keep_knots)
		bu_vls_printf(log, "Knot removal: %zu copies, %zu controls removed, normal RMS %.6g -> %.6g deg, "
			"%zu reparameterized groups, %zu lines reduced jointly\n",
			report.knots_removed, report.controls_removed, report.rms_after, report.rms_reduced,
			report.reparameterized, report.simultaneous);
	} else if (opt.layout == bot_layout::sphere) {
	    if (!solid || !spherical(shell,mesh,fit_budget,log))
		throw std::runtime_error("Spherical layout requires an outward genus-zero solid within the fitting budget");
	    success = true;
	} else if (fit_budget > 0 && opt.layout != bot_layout::loft) {
	    success = fit_layout(shell,mesh,graph,solid,opt,fit_budget,tol,log,charted);
	    if (!success)
		bu_vls_printf(log, "Using planar fallback for shell %zu\n", i+1);
	}
	// Test the complete solid, including the cost of the anchored
	// remainder. A long loft can still fragment neighboring faces.
	if (require_loft || (solid && opt.layout == bot_layout::automatic && !opt.no_loft &&
		fit_budget > 0 && opt.smooth && opt.crease <= 90 && (!success || shell.m_F.Count() > 1))) {
	    const auto knots = opt.keep_knots ? brep_anchor_knots::keep : brep_anchor_knots::adaptive;
	    const double limit = fit_budget;
	    bool selected = false;
	    const auto features = bot_crease_reference(mesh,opt.crease);
	    bot_section_nets sections;
	    brep_anchor_result paired;
	    bool guided = false;
	    // All trials in this shell use the same crease reference. This
	    // score includes internal knot jumps, unlike chart selection.
	    bot_chart_cost current;
	    auto compare = [&](ON_Brep &candidate, brep_anchor_result &report, const char *kind) {
		if (!valid(candidate,true))
		    return false;
		bot_loft_totals totals{report.lofts,report.loft_cells};
		ON_Brep hybrid;
		bot_loft_totals reduced{};
		if (bot_chart_residuals(hybrid,candidate,report,reduced,mesh,graph,features,opt,limit,tol,log) &&
			valid(hybrid,true)) {
		    totals = reduced;
		    candidate = hybrid;
		    report.bound = limit;
		}
		bu_vls_printf(log,"%sloft trial: %zu lofts, %zu cells, %d faces, bound %.9g mm\n",
			kind,
			totals.lofts,totals.cells,candidate.m_F.Count(),report.bound);
		if (success && candidate.m_F.Count() >= shell.m_F.Count())
		    return false;
		if (success && !current.faces) {
		    bot_chart_cost measured;
		    if (!measured.measure(shell,tol,false,false,&features))
			return false;
		    current = measured;
		}
		bot_chart_cost trial;
		select_sections(candidate,trial,success ? &current : nullptr,sections,features,tol,log);
		if (success) {
		    if (!trial.faces && !trial.measure(candidate,tol,false,false,&features))
			return false;
		    bu_vls_printf(log,"Current/trial solid: %zu/%zu controls, squared bend error %.6g/%.6g rad^2 mm, "
			    "obtuse joins %.6g/%.6g mm\n",current.controls,trial.controls,
			    current.integral,trial.integral,current.obtuse_length,trial.obtuse_length);
		    if (!trial.improves(current,tol,0,false))
			return false;
		}
		shell = candidate;
		current = trial;
		selected = success = true;
		bu_vls_printf(log,"Selected %sloft candidate\n",kind);
		return true;
	    };
	    std::vector<ON_3dVector> directions;
	    if (opt.skeleton)
		directions = bot_loft_directions(graph,mesh,log);
	    auto attempt = [&](const std::vector<ON_3dVector> &axes) {
		ON_Brep candidate;
		brep_anchor_result report;
		if (brep_fit_anchored(candidate,mesh.points,mesh.faces,limit,
			    opt.crease,tol,report,true,knots,true,axes)) {
		    compare(candidate,report,axes.empty() ? "Solid " : "Branch-guided solid ");
		    // Seed one mixed trial with the pairing covering the most triangles.
		    if (!paired.lofts || report.loft_cells > paired.loft_cells) {
			paired = std::move(report);
			guided = !axes.empty();
		    }
		}
	    };
	    attempt({});
	    if (!directions.empty())
		attempt(directions);
	    ON_Brep cut;
	    brep_anchor_result section_report;
	    if (bot_fit_sections(cut,section_report,sections,mesh,graph,opt,limit,tol))
		compare(cut,section_report,"Section ");
	    if (paired.lofts && paired.loft_cells*2 < mesh.faces.size()) {
		if (!guided)
		    directions.clear();
		bot_mixed_sections plan{paired,directions,{}};
		auto mixed_trial = [&](const char *kind) {
		    ON_Brep mixed;
		    brep_anchor_result report;
		    sections.clear();
		    if (!bot_fit_sections(mixed,report,sections,mesh,graph,opt,limit,tol,&plan))
			return false;
		    bu_vls_printf(log,"%slayout: cut sections %zu, paired lofts %zu\n",kind,sections.size(),report.lofts-sections.size());
		    return compare(mixed,report,kind);
		};
		if (!mixed_trial("Mixed ") && !plan.isolated.empty())
		    mixed_trial("Single-extension ");
	    }
	    if (selected) {
		charted = false;
		bu_vls_printf(log,"Selected solid lofts\n");
	    } else if (require_loft)
		throw std::runtime_error("Loft layout requires a closed solid with compatible rings or cut sections within the fitting budget");
	}
	auto planar = [&]() {
	    shell.Destroy();
	    if (!faceted(shell, mesh, tol) || !valid(shell, solid))
		throw std::runtime_error(solid ? "Solid BOT requires closed, oriented shells" :
			"Invalid trimmed sheet");
	};
	if (!success)
	    planar();
	if (!(opt.adaptive > 0) && opt.layout != bot_layout::sphere && opt.layout != bot_layout::loft &&
		(!success || !(opt.tensor || opt.smooth)) && brep_simplify_planar_patches(shell, tol) < 0)
	    bu_vls_printf(log, "Kept original planar patches\n");
	if (!solid && opt.layout == bot_layout::automatic && !opt.no_loft &&
		opt.relative > 0 && shell.m_F.Count() > 1) {
	    ON_Brep candidate;
	    bot_loft_result loft;
	    if (bot_fit_loft(candidate,mesh.source_order(),opt,fit_budget,tol,loft) &&
		    valid(candidate,false)) {
		bu_vls_printf(log,"Loft trial: %.2f%% of repaired area fitted, %.2f%% in panels >= %.0f%%, "
			"faces %d (current %d), %d transitions\n",
			100*loft.coverage,100*loft.qualifying,100*bot_loft_result::minimum_panel,
			candidate.m_F.Count(),shell.m_F.Count(),loft.transitions);
		brep_seam_score a, b;
		const bool prefer = loft.prefer_panels(shell.m_F.Count(),candidate.m_F.Count());
		if ((prefer || candidate.m_F.Count() < shell.m_F.Count()) &&
			a.measure(shell,tol,true) && b.measure(candidate,tol,true) &&
			(prefer || b.controls+4*b.faces < a.controls+4*a.faces)) {
		    bu_vls_printf(log,"Selected %s: %d -> %d faces, "
			    "%zu -> %zu controls, displacement bound %.9g mm\n",
			    loft.polygon ? "polygonal sheet" : loft.split ? "split paired loft" :
			    loft.paired ? "paired loft" :
			    (loft.periodic ? "periodic loft" : "crease-bounded loft"),
			    a.faces,b.faces,a.controls,b.controls,loft.bound);
		    if (loft.paired)
			bu_vls_printf(log,"Paired loft: %d of 2 skins smoothed, %d controls removed\n",
				loft.smoothed,loft.controls_saved);
		    shell = candidate;
		    success = true;
		}
	    }
	}
	int shell_recovered = 0;
	if (extra > 0) {
	    // Each pass bounds displacement relative to its own input.
	    const auto passes = {brep_recover_developable_patches,
		brep_recover_developable_sectors, brep_recover_developable_interiors};
	    const double limit = extra/passes.size();
	    for (auto pass : passes) {
		const int count = pass(shell, limit, tol, {});
		if (count < 0)
		    throw std::runtime_error("Developable surface recovery failed");
		shell_recovered += count;
	    }
	}
	Crossings crossings;
	// Only feature charts have the indexed triangle/kite correspondence.
	const bool local = charted && !shell_recovered;
	if (solid && (success || shell_recovered) && !screen_solid(shell, log, local ? &crossings : nullptr) &&
		!repair_charts(shell, mesh, crossings, opt, fit_budget, tol, log)) {
	    if (require_loft || opt.layout == bot_layout::sphere)
		throw std::runtime_error("Requested layout failed the solid intersection screen");
	    shell_recovered = 0;
	    success = retry_anchored(mesh, opt, fit_budget, tol, log, [&](ON_Brep &trial) {
		if (!valid(trial, true) || !screen_solid(trial, log))
		    return false;
		shell = trial;
		return true;
	    });
	    if (!success) {
		planar();
		if (brep_simplify_planar_patches(shell, tol) > 0 &&
			(!valid(shell, true) || !screen_solid(shell, log)))
		    planar();
	    }
	    bu_vls_printf(log, "Intersection fallback: %s shell %zu\n", success ? "anchored" : "planar", i+1);
	}
	if (success)
	    ++fitted;
	recovered += shell_recovered;
	// Fit outward, including on the spherical path. Reverse only
	// the finished cavity, leaving its shared curves unchanged.
	if (inward[i]) {
	    shell.Flip();
	    bu_vls_printf(log,"Oriented shell %zu as a cavity\n",i+1);
	}
	model->Append(shell);
    }
    if (!valid(*model, solid))
	throw std::runtime_error("Combined B-Rep failed OpenNURBS validation");
    bu_vls_printf(log, "%s: %zu triangles, %zu shells, %zu fitted, %d recovered, %d B-Rep faces",
	    solid ? "solid" : bot.mode == RT_BOT_SURFACE ? "surface" : "plate",
	    bot.num_faces, shells.size(), fitted, recovered, model->m_F.Count());
    return model;
}


static bool
write_brep(db_i *dbip, const char *name, std::unique_ptr<ON_Brep> model,
	const rt_bot_internal &bot, bool append)
{
    rt_db_internal out;
    RT_DB_INTERNAL_INIT(&out);
    out.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    out.idb_type = ID_BREP;
    out.idb_meth = &OBJ[ID_BREP];
    rt_brep_internal *bi;
    BU_ALLOC(bi, struct rt_brep_internal);
    bi->magic = RT_BREP_INTERNAL_MAGIC;
    bi->brep = model.release();
    out.idb_ptr = bi;
    if (bot.mode == RT_BOT_SURFACE) {
	// A topologically closed surface still has zero material thickness.
	bu_avs_add(&out.idb_avs, "_brep_surface_mode", "1");
    } else if (bot.mode != RT_BOT_SOLID) {
	struct bu_vls thickness = BU_VLS_INIT_ZERO;
	bu_vls_printf(&thickness, "%.17g", bot.thickness[0]);
	bu_avs_add(&out.idb_avs, "_plate_mode_thickness", bu_vls_addr(&thickness));
	bu_vls_free(&thickness);
	bu_avs_add(&out.idb_avs, "_plate_mode_nocos", bot.mode == RT_BOT_PLATE_NOCOS ? "1" : "0");
	bu_avs_add(&out.idb_avs, "_plate_mode_placement", append ? "append" : "center");
    }
    auto *dp = db_diradd(dbip, name, RT_DIR_PHONY_ADDR, 0, RT_DIR_SOLID, &out.idb_type);
    if (!dp) {
	rt_db_free_internal(&out);
	return false;
    }
    if (rt_db_put_internal(dp, dbip, &out) < 0) {
	db_dirdelete(dbip, dp);
	return false;
    }
    return true;
}

static int
fit_limit(bu_vls *msg, size_t argc, const char **argv, void *data)
{
    fastf_t value;
    int ret = bu_opt_fastf_t(msg,argc,argv,&value);
    if (ret > 0)
	*static_cast<std::optional<fastf_t> *>(data) = value;
    return ret;
}

} // namespace


extern "C" int
_bot_cmd_brep(void *bs, int argc, const char **argv)
{
    const char *usage = "bot brep [--layout auto|charts|sphere|loft] [--no-loft] [--adaptive mm [--no-consolidate] [--no-reparameterize] | -r fraction] [-a degrees] [-f] [-s] [--no-fit] [--skeleton] [--no-regrowth] [--no-coherence] [--no-balance] [--no-route] [--no-degree-reduction] [--control-growth fraction] [--no-exchanges] [--no-reassign] [--no-smooth] [--no-knot-removal] [-d fraction] [--tube-radius fraction] [--summary file.png] input.bot output.brep";
    const char *purpose = "Convert a solid, surface or uniform plate BOT to a new trimmed NURBS B-Rep";
    if (_bot_cmd_msgs(bs, argc, argv, usage, purpose))
	return BRLCAD_OK;

    auto *gb = static_cast<struct _ged_bot_info *>(bs);
    auto *gedp = gb->gedp;
    auto *log = gedp->ged_result_str;
    bot_fit_options opt;
    std::optional<fastf_t> relative, adaptive, angle, growth;
    const char *layout = nullptr, *summary = nullptr;
    std::optional<fastf_t> radius;
    constexpr double default_relative = 0.002;
    // Keep the default error allowance local to the user command.
    opt.relative = default_relative;
    const char *relative_help = "Fraction of each component diagonal (default 0.002, 0 for planar)";
    int help = 0, no_fit = 0, no_smooth = 0;
    struct bu_opt_desc d[26];
    BU_OPT(d[0], "h", "help", "", NULL, &help, "Print help");
    BU_OPT(d[1], "r", "relative", "#", &fit_limit, &relative, relative_help);
    BU_OPT(d[2], "a", "angle", "#", &fit_limit, &angle, "Crease threshold in degrees (default 45, explicit angle disables automatic exceptions)");
    BU_OPT(d[3], "d", "developable", "#", &bu_opt_fastf_t, &opt.developable, "Additional relative budget for cylinders and cones (solid only)");
    BU_OPT(d[4], "f", "fit", "", NULL, &opt.tensor, "Search and merge charts (both refinements run by default, -f alone skips -s)");
    BU_OPT(d[5], "s", "smooth", "", NULL, &opt.smooth, "Smooth chart geometry (used alone, skips -f)");
    BU_OPT(d[6], "", "no-fit", "", NULL, &no_fit, "Skip further chart search, merging and tensor reduction after initial chart growth");
    BU_OPT(d[7], "", "no-smooth", "", NULL, &no_smooth, "Skip tangent and higher-order grid smoothing");
    BU_OPT(d[8], "", "no-knot-removal", "", NULL, &opt.keep_knots, "Keep all knots on smoothed or consolidated surfaces");
    BU_OPT(d[9], "", "adaptive", "mm", &fit_limit, &adaptive, "Interpolate vertices with curvature-dependent displacement up to this limit");
    BU_OPT(d[10], "", "no-consolidate", "", NULL, &opt.no_consolidate, "Keep individual adaptive panels, including unpaired triangles");
    BU_OPT(d[11], "", "no-reparameterize", "", NULL, &opt.no_reparameterize, "Limit adaptive knot removal to uniformly spaced anchors");
    BU_OPT(d[12], "", "layout", "name", &bu_opt_str, &layout, "Choose auto, charts, sphere (genus-zero solids, ignores creases) or loft (sheets require --skeleton)");
    BU_OPT(d[13], "", "no-reassign", "", NULL, &opt.no_reassign, "Skip iterative feature chart boundary reassignment");
    BU_OPT(d[14], "", "no-exchanges", "", NULL, &opt.no_exchanges, "Skip weighted triangle pairing exchanges");
    BU_OPT(d[15], "", "no-regrowth", "", NULL, &opt.no_regrowth, "Skip region-guided triangle pairing and grid alignment");
    BU_OPT(d[16], "", "control-growth", "#", &fit_limit, &growth, "Allow fractional control growth for fewer charts or smoother tubes (default 0)");
    BU_OPT(d[17], "", "no-coherence", "", NULL, &opt.no_coherence, "Skip alignment of grid directions between regions");
    BU_OPT(d[18], "", "no-degree-reduction", "", NULL, &opt.no_degree_reduction, "Skip degree reduction after tangent fitting");
    BU_OPT(d[19], "", "skeleton", "", NULL, &opt.skeleton, "Try branch-guided charts, solid lofts and open tubes on sheets");
    BU_OPT(d[20], "", "no-balance", "", NULL, &opt.no_balance, "Skip compact grid growth and seam continuation checks");
    BU_OPT(d[21], "", "no-route", "", NULL, &opt.no_route, "Skip junction relocation and seam straightening");
    BU_OPT(d[22], "", "no-loft", "", NULL, &opt.no_loft, "Skip automatic lofts, including tubes with --skeleton");
    BU_OPT(d[23], "", "tube-radius", "#", &fit_limit, &radius, "Open tube radius fraction with --skeleton (default 0.1, greater than 0 and less than 1)");
    BU_OPT(d[24], "", "summary", "file.png", &bu_opt_str, &summary, "Write a new illustrated PNG conversion summary (requires OpenCV)");
    BU_OPT_NULL(d[25]);
    --argc;
    ++argv;
#ifdef BOT_BREP_SUMMARY
    // bu_opt_parse moves the supplied options behind the object names.
    const int supplied = argc;
#endif
    argc = bu_opt_parse(log, argc, argv, d);
    if (argc < 0)
	return BRLCAD_ERROR;
    if (help || argc != 2) {
	char *desc = bu_opt_describe(d, NULL);
	bu_vls_printf(log, "%s\n%s\n%s", usage, purpose, desc ? desc : "");
	bu_free(desc, "option descriptions");
	return help ? GED_HELP : BRLCAD_ERROR;
    }
    GED_CHECK_READ_ONLY(gedp, BRLCAD_ERROR);
    if (summary) {
#ifdef BOT_BREP_SUMMARY
	const char *ext = std::strrchr(summary,'.');
	if (!ext || !BU_STR_EQUIV(ext,".png") || bu_file_exists(summary,NULL)) {
	    bu_vls_printf(log,"Summary requires a new .png file");
	    return BRLCAD_ERROR;
	}
#else
	bu_vls_printf(log,"--summary is unsupported in this build (requires OpenCV)");
	return BRLCAD_ERROR;
#endif
    }
    if (angle) {
	opt.explicit_angle = true;
	opt.crease = *angle;
    }
    const bool chart_options = opt.tensor || opt.smooth || no_fit || !ZERO(opt.developable);
    if (growth) {
	if (!std::isfinite(*growth) || *growth < 0) {
	    bu_vls_printf(log,"Use a nonnegative finite --control-growth fraction");
	    return BRLCAD_ERROR;
	}
	opt.control_growth = *growth;
    }
    const bool chart_search = opt.no_route || opt.no_balance || opt.no_coherence ||
	opt.no_degree_reduction || opt.no_regrowth || opt.no_reassign || opt.no_exchanges;
    const bool search_options = chart_search || growth || opt.skeleton;
    if (layout) {
	if (BU_STR_EQUAL(layout,"charts")) {
	    opt.layout = bot_layout::charts;
	} else if (BU_STR_EQUAL(layout,"loft")) {
	    if (chart_options || no_smooth || chart_search || opt.no_loft) {
		bu_vls_printf(log,"--layout loft conflicts with chart options and --no-loft. Use -r, -a, --skeleton or --no-knot-removal, plus --control-growth and --tube-radius for tubes");
		return BRLCAD_ERROR;
	    }
	    opt.layout = bot_layout::loft;
	} else if (BU_STR_EQUAL(layout,"sphere")) {
	    if (angle || radius || chart_options || opt.keep_knots || no_smooth || search_options || opt.no_loft) {
		bu_vls_printf(log,"Spherical layout accepts only -r as a fitting option and does not protect creases");
		return BRLCAD_ERROR;
	    }
	    opt.layout = bot_layout::sphere;
	} else if (!BU_STR_EQUAL(layout,"auto")) {
	    bu_vls_printf(log,"Expected --layout auto, charts, sphere or loft");
	    return BRLCAD_ERROR;
	}
	if (adaptive || (relative && !(*relative > 0))) {
	    bu_vls_printf(log,"Use --layout with a positive relative budget and without --adaptive");
	    return BRLCAD_ERROR;
	}
    }
    if (adaptive) {
	if (!std::isfinite(*adaptive) || !(*adaptive > 0) || opt.crease > 90 || relative || radius ||
		chart_options || no_smooth || search_options || opt.no_loft) {
	    bu_vls_printf(log, "Use --adaptive with a positive mm limit and only -a (0 to 90 degrees), --no-consolidate, --no-reparameterize or --no-knot-removal");
	    return BRLCAD_ERROR;
	}
	opt.relative = 0;
	opt.adaptive = *adaptive;
    } else if (opt.no_consolidate || opt.no_reparameterize) {
	bu_vls_printf(log, "%s requires --adaptive", opt.no_consolidate ? "--no-consolidate" : "--no-reparameterize");
	return BRLCAD_ERROR;
    } else if (relative) {
	opt.relative = *relative;
    }
    if (!std::isfinite(opt.relative) || opt.relative < 0 ||
	    !std::isfinite(opt.developable) || opt.developable < 0 ||
	    !std::isfinite(opt.crease) || opt.crease < 0 || opt.crease > 180) {
	bu_vls_printf(log, "Use nonnegative finite budgets and an angle from 0 to 180 degrees");
	return BRLCAD_ERROR;
    }
    if ((opt.tensor && no_fit) || (opt.smooth && no_smooth)) {
	bu_vls_printf(log, "Conflicting chart refinement options");
	return BRLCAD_ERROR;
    }
    // Preserve explicit -f and -s selection for existing scripts.
    // With neither specified, use every applicable refinement.
    if (opt.relative > 0 && opt.layout != bot_layout::sphere && opt.layout != bot_layout::loft && !opt.tensor && !opt.smooth) {
	opt.tensor = !no_fit;
	opt.smooth = !no_smooth;
    }
    if (opt.skeleton && opt.no_regrowth) {
	bu_vls_printf(log,"--skeleton requires region growth");
	return BRLCAD_ERROR;
    }
    if (search_options && !opt.tensor && opt.layout != bot_layout::loft) {
	bu_vls_printf(log,"Chart search options require -f or default fitting");
	return BRLCAD_ERROR;
    }
    if ((opt.tensor || opt.smooth) && !(opt.relative > 0)) {
	bu_vls_printf(log, "Use -r with a positive chart budget for -f or -s");
	return BRLCAD_ERROR;
    }
    if (db_version(gedp->dbip) < 5 || !argv[1][0] || db_lookup(gedp->dbip, argv[1], LOOKUP_QUIET)) {
	bu_vls_printf(log, "A new output name in a version 5 database is required");
	return BRLCAD_ERROR;
    }
    if (_bot_obj_setup(gb, argv[0]) & BRLCAD_ERROR)
	return BRLCAD_ERROR;
    const auto &bot = *static_cast<rt_bot_internal *>(gb->intern->idb_ptr);
    const bool solid = bot.mode == RT_BOT_SOLID;
    if (!solid && opt.layout == bot_layout::loft && !opt.skeleton) {
	bu_vls_printf(log,"Sheet loft layout requires --skeleton and a compatible open tube");
	return BRLCAD_ERROR;
    }
    if (solid && opt.layout == bot_layout::loft && (growth || opt.crease > 90)) {
	bu_vls_printf(log,"Solid lofts require -a at most 90 degrees and do not use --control-growth");
	return BRLCAD_ERROR;
    }
    if (radius) {
	if (!(*radius > 0 && *radius < 1) || solid || !opt.skeleton || opt.no_loft ||
		chart_options || opt.layout == bot_layout::charts || !(opt.relative > 0)) {
	    bu_vls_printf(log,"Use 0 < --tube-radius < 1 with --skeleton and automatic or loft layout on a surface or plate");
	    return BRLCAD_ERROR;
	}
	opt.tube_radius = *radius;
    }
    // Sheet lofts can honor both options. The spherical solver
    // cannot, so solid inputs still use charts for these options.
    if (chart_options || (solid && opt.layout == bot_layout::automatic && (no_smooth || opt.keep_knots)))
	opt.layout = bot_layout::charts;
    const bool plate = bot.mode == RT_BOT_PLATE || bot.mode == RT_BOT_PLATE_NOCOS;
    if (!solid && ((!plate && bot.mode != RT_BOT_SURFACE) || opt.developable > 0)) {
	bu_vls_printf(log, "Expected solid, surface or plate BOT (-d requires solid)");
	return BRLCAD_ERROR;
    }
    bool append = false;
    if (plate) {
	if (!bot.num_faces || !bot.thickness || !std::isfinite(bot.thickness[0]) || bot.thickness[0] <= 0) {
	    bu_vls_printf(log, "Plate BOT requires positive finite thickness");
	    return BRLCAD_ERROR;
	}
	append = bot.face_mode && BU_BITTEST(bot.face_mode, 0);
	for (size_t i = 1; i < bot.num_faces; ++i) {
	    if (!EQUAL(bot.thickness[i], bot.thickness[0]) ||
		    append != (bot.face_mode && BU_BITTEST(bot.face_mode, i))) {
		bu_vls_printf(log, "A single plate B-Rep requires uniform thickness and placement");
		return BRLCAD_ERROR;
	    }
	}
    }
#ifdef BOT_BREP_SUMMARY
    const auto start = summary ? bu_gettime() : 0;
#endif
    try {
	auto model = convert(bot, solid, opt, log);
	if (!write_brep(gedp->dbip, argv[1], std::move(model), bot, append)) {
	    bu_vls_printf(log, "\nFailed to write %s", argv[1]);
	    return BRLCAD_ERROR;
	}
    } catch (const std::exception &e) {
	bu_vls_printf(log, "%s\n", e.what());
	return BRLCAD_ERROR;
    }
    if (plate)
	bu_vls_printf(log, " (%g mm, %s, %s)", bot.thickness[0],
		bot.mode == RT_BOT_PLATE_NOCOS ? "nocos" : "cos", append ? "append" : "center");
    bu_vls_printf(log, " -> %s\n", argv[1]);
#ifdef BOT_BREP_SUMMARY
    if (summary) {
	constexpr double usec_per_second = 1.0e6;
	try {
	    bot_brep_summary(gedp->dbip,gb->dp,argv[1],bot,summary,(bu_gettime()-start)/usec_per_second,
		    supplied-argc,argv+argc);
	    bu_vls_printf(log,"Summary written to %s\n",summary);
	} catch (const std::exception &e) {
	    bu_vls_printf(log,"Created %s, but failed to write %s: %s\n",argv[1],summary,e.what());
	    return BRLCAD_ERROR;
	}
    }
#endif
    return BRLCAD_OK;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
