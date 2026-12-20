/*                  D E B U G _ P L O T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2014-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file debug_plot.cpp
 *
 * Record intermediate B-Rep geometry for the dplot command.
 */

#include "common.h"

#include <atomic>
#include <cstdlib>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <string>

#include "bu/datetime.h"
#include "bu/log.h"
#include "bu/process.h"
#include "bu/str.h"
#include "bn.h"
#include "raytrace.h"
#include "vmath.h"
#include "debug_plot.h"
#include "brep_except.h"
#include "boolean_gap.h"

static unsigned char surface1_color[] = {0, 0, 62};
static unsigned char surface2_color[] = {62, 0, 0};
static unsigned char surface1_highlight_color[] = {56, 56, 255};
static unsigned char surface2_highlight_color[] = {255, 56, 56};

static unsigned char tangent_color[] = {255, 255, 255};
static unsigned char transverse_color[] = {255, 255, 0};
static unsigned char overlap_color[] = {0, 255, 0};

static unsigned char accepted_outerloop_color[] = {0, 255, 0};
static unsigned char accepted_innerloop_color[] = {255, 0, 0};
static unsigned char unknown_outerloop_color[] = {158, 158, 0};
static unsigned char unknown_innerloop_color[] = {158, 158, 0};
static unsigned char rejected_outerloop_color[] = {0, 62, 0};
static unsigned char rejected_innerloop_color[] = {62, 0, 0};

thread_local DebugPlot *DebugPlot::current = nullptr;


// Two faces can agree on the magnitude of an endpoint gap and still
// give opposite cuts. Keep the three positions, including the exact
// neighbors needed to tell which side of a shared vertex moved.
static void
plot_input_corners(std::ostream &out, const char *side, const ON_Brep &brep, int face_offset)
{
    for (int i = 0; i < brep.m_T.Count(); ++i) {
	const ON_BrepTrim &trim = brep.m_T[i];
	const ON_BrepEdge *edge = trim.Edge();
	if (trim.m_trim_index < 0 || !edge || !trim.SurfaceOf())
	    continue;
	for (int end : {0, 1}) {
	    const ON_BrepVertex *vertex = trim.Vertex(end);
	    if (!vertex)
		continue;
	    const ON_3dPoint point = vertex->Point();
	    const ON_3dPoint model = boolean_trim_edge_endpoint(trim, *edge, end);
	    const ON_3dPoint lift = boolean_lifted_trim_endpoint(trim, end);
	    out << side << ',' << face_offset + trim.FaceIndexOf() << ',' << trim.m_li
		<< ',' << i << ',' << end << ',' << trim.m_ei << ',' << trim.m_bRev3d
		<< ',' << vertex->m_vertex_index << ',' << vertex->m_tolerance
		<< ',' << point.x << ',' << point.y << ',' << point.z
		<< ',' << model.x << ',' << model.y << ',' << model.z
		<< ',' << lift.x << ',' << lift.y << ',' << lift.z << '\n';
	}
    }
}


BooleanPlotScope::BooleanPlotScope(const ON_Brep *a, const ON_Brep *b, int operation)
    : previous(DebugPlot::current)
{
    DebugPlot::current = nullptr;
    const char *directory = getenv("LIBBREP_DPLOT");
    if (!directory || !*directory)
	return;

    // The directory can be shared by several isolated conversion
    // workers. Only count evaluations when tracing is enabled.
    static std::atomic<unsigned long> evaluations{0};
    const unsigned long call = ++evaluations;
    const char *filter = getenv("LIBBREP_DPLOT_CALL");
    if (filter && *filter && std::to_string(call) != filter)
	return;

    std::ostringstream path;
    path.imbue(std::locale::classic());
    path << directory << BU_DIR_SEPARATOR << "bool_" << bu_pid()
	 << "_" << call << "_" << bu_gettime();
    const std::string prefix = path.str();
    plot.reset(new DebugPlot(prefix.c_str()));
    plot->loops.open(prefix + ".dplot.loops");
    if (!plot->loops) {
	bu_log("Cannot write Boolean trace in %s\n", directory);
	plot.reset();
	return;
    }
    plot->pairs.open(prefix + ".dplot.pairs");
    if (!plot->pairs)
	bu_log("Cannot write Boolean face pairs in %s\n", directory);
    plot->pairs.imbue(std::locale::classic());
    plot->pairs << "dplot_pairs 1\nleft right peer ruled method cci csi ssi events\n";
    plot->loops.imbue(std::locale::classic());
    plot->loops << std::setprecision(std::numeric_limits<double>::max_digits10)
	<< "dplot_loops 1 " << operation << "\n";
    const auto csv = [&](std::ofstream &file, const char *name, const char *columns) {
	file.open(prefix + ".dplot." + name + ".csv");
	if (!file) {
	    bu_log("Cannot write Boolean %s trace in %s\n", name, directory);
	    return;
	}
	file.imbue(std::locale::classic());
	file << std::setprecision(std::numeric_limits<double>::max_digits10) << columns << '\n';
    };
    csv(plot->trims, "trims",
	"loop,event,kind,accepted,side,curve,source_trim,section,t0,t1,u0,v0,u1,v1,"
	"point_tolerance,parameter_tolerance,arc_tolerance");
    csv(plot->coincidence, "coincidence",
	"loop,face,peer,edge_a,edge_b,source_a,curve_a,t0_a,end_curve_a,t1_a,node0_a,node1_a,"
	"source_b,curve_b,t0_b,end_curve_b,t1_b,node0_b,node1_b,orientation,method,tolerance");
    csv(plot->sections, "sections",
	"stage,face,peer,section,source_trim,group,loop,curve,x0,y0,z0,x1,y1,z1");
    csv(plot->splits, "splits",
	"face,group,piece,stage,attached,overlap,certified,t0,t1,uv_tolerance,"
	"rim,source_trim,section,rim_t,chain_t,u,v,direction");
    csv(plot->probes, "probes",
	"sample,face,piece,action,peer,trim,edge,x,y,z,distance,tolerance");
    csv(plot->inclusion, "inclusion",
	"face,peer,event,stage,side,index,t0,t1,x0,y0,z0,x1,y1,z1,chord,limit");
    csv(plot->clips, "clips",
	"face,peer,action,t0,t1,chord,tolerance,sync_a,a0,a1,vertex_a,radius_a,"
	"sync_b,b0,b1,vertex_b,radius_b");
    csv(plot->crossings, "crossings",
	"face,section_a,end_a,peer_a,section_b,end_b,peer_b,gap,limit,neighbors_a,neighbors_b,"
	"edge,root_a,root_b,root_gap,"
	"model_a,model_degree_a,model_spans_a,trace_a,trace_degree_a,trace_spans_a,"
	"model_b,model_degree_b,model_spans_b,trace_b,trace_degree_b,trace_spans_b,"
	"decision,failed_section");
    csv(plot->lifts, "lifts",
	"edge,section,reversed,edge_degree,trim_degree,trim_spans,x0,y0,z0,x1,y1,z1,"
	"polyline,initial_gap,composed_gap,tolerance,accepted");
    csv(plot->edges, "edges", DebugPlot::EdgeColumns());
    csv(plot->connectors, "connectors",
	"kind,face,peer_a,peer_b,section_a,section_b,edge,input_edge,"
	"u0,v0,u1,v1,x0,y0,z0,x1,y1,z1,input_span0,input_span1,identified");
    std::ofstream corners;
    csv(corners, "corners",
	"side,face,loop,trim,end,edge,reverse_trim,vertex,tolerance,"
	"vx,vy,vz,ex,ey,ez,tx,ty,tz");
    if (corners && a && b) {
	plot_input_corners(corners, "left", *a, 0);
	plot_input_corners(corners, "right", *b, a->m_F.Count());
	corners.close();
	if (!corners)
	    bu_log("Error writing Boolean input corners\n");
    }
    plot->Surfaces(a, b);
    DebugPlot::current = plot.get();
    bu_log("Boolean evaluation %lu trace %s.dplot\n", call, prefix.c_str());
}


BooleanPlotScope::~BooleanPlotScope()
{
    DebugPlot::current = previous;
    if (plot) {
	const auto finish = [](std::ofstream &file, const char *name) {
	    if (!file.is_open())
		return;
	    file.close();
	    if (!file)
		bu_log("Error writing Boolean %s\n", name);
	};
	finish(plot->edges, "edge trace");
	finish(plot->connectors, "connector trace");
	finish(plot->inclusion, "interval inclusion trace");
	finish(plot->clips, "clipping trace");
	finish(plot->crossings, "crossing trace");
	finish(plot->lifts, "trim lift trace");
	finish(plot->probes, "classification trace");
	finish(plot->sections, "section trace");
	finish(plot->splits, "split trace");
	finish(plot->trims, "trim trace");
	finish(plot->coincidence, "coincidence trace");
	finish(plot->pairs, "face pairs");
	finish(plot->loops, "loop trace");
	plot->WriteLog();
    }
}


// A timeout can leave just the active pair. Flush its identifiers
// before entering the surface solver.
void
DebugPlot::BeginPair(int left, int right, int peer, const char *ruled)
{
    cci_candidates = csi_candidates = ssi_candidates = 0;
    pairs << left << " " << right << " " << peer << " " << ruled << std::flush;
}


void
DebugPlot::EndPair(const char *method, int events)
{
    pairs << " " << method << " " << cci_candidates << " " << csi_candidates
	  << " " << ssi_candidates << " " << events << std::endl;
}


void
DebugPlot::Inclusion(int face, int peer, const char *stage, char side, const ON_Interval *parts,
    size_t count, double limit, const ON_Curve &curve, const ON_Surface *surface)
{
    const auto point = [&](double t) {
	const auto p = curve.PointAt(t);
	return surface ? surface->PointAt(p.x, p.y) : p;
    };
    const auto prefix_row = [&]() {
	inclusion << face << ',' << peer << ',' << inclusion_event << ',' << stage << ',' << side << ',';
    };
    if (!count) {
	prefix_row();
	inclusion << "-1,,,,,,,,,," << limit << '\n';
    }
    for (size_t i = 0; i < count; ++i) {
	const ON_Interval &d = parts[i];
	const auto a = point(d[0]);
	const auto b = point(d[1]);
	prefix_row();
	inclusion << i << ',' << d[0] << ',' << d[1] << ','
	    << a.x << ',' << a.y << ',' << a.z << ',' << b.x << ',' << b.y << ',' << b.z
	    << ',' << a.DistanceTo(b) << ',' << limit << '\n';
    }
}


DebugPlot::DebugPlot(const char *basename) :
    prefix(basename),
    brep1_surf_count(0),
    brep2_surf_count(0),
    linked_curve_count(0)
{
    BU_LIST_INIT(&vlist_free_list);
    const char *setting = getenv("LIBBREP_DPLOT_BREP");
    save_breps = setting && bu_str_true(setting);
}


const char *
DebugPlot::EdgeColumns()
{
    return "stage,edge,uses,trim,face,source,loop,v0,v1,reverse_trim,reverse_face,"
	"x0,y0,z0,x1,y1,z1,gap0,gap1,vertex_gap0,vertex_gap1,"
	"support_key,origin_key,section,span0,span1,trace_only,input_edge,input_span0,input_span1,"
	"tx0,ty0,tz0,tx1,ty1,tz1,vx0,vy0,vz0,vx1,vy1,vz1,"
	"edge_tolerance,trim_tolerance_u,trim_tolerance_v,vertex_tolerance0,vertex_tolerance1,"
	"edge_key,vertex_key0,vertex_key1";
}


std::ofstream
DebugPlot::BrepSnapshot(const char *stage, const ON_Brep &brep)
{
    if (!save_breps)
	return {};

    const std::string name = prefix + ".dplot." + std::to_string(++snapshot_count) +
	"_" + stage + ".brep";
    ON_Write3dmBufferArchive archive(0, 0, 0, ON::Version());
    if (!brep.Write(archive)) {
	bu_log("Cannot serialize Boolean %s snapshot\n", stage);
	return {};
    }
    std::ofstream geometry(name, std::ios::binary);
    geometry.write(static_cast<const char *>(archive.Buffer()),
	static_cast<std::streamsize>(archive.SizeOfArchive()));
    geometry.close();
    if (!geometry) {
	bu_log("Cannot write Boolean snapshot %s\n", name.c_str());
	return {};
    }

    // Native archives omit the operation's temporary topology data.
    // Keep an independently readable record beside this exact stage.
    std::ofstream topology(name + ".csv");
    topology.imbue(std::locale::classic());
    topology << std::setprecision(std::numeric_limits<double>::max_digits10)
	<< EdgeColumns() << '\n';
    if (!topology) {
	bu_log("Cannot write Boolean snapshot provenance %s.csv\n", name.c_str());
	return {};
    }
    return topology;
}


void
DebugPlot::LoopSnapshot(const ON_CurveArray &first, const ON_CurveArray &second,
    const ON_Surface *surface)
{
    CurveSnapshot("loop_" + std::to_string(loop_count), first, second, surface);
}


void
DebugPlot::UnpairedSplitSnapshot(int face, int group, int piece,
    const ON_SimpleArray<ON_Curve *> &rim, const ON_Curve &chain,
    const ON_Surface *surface)
{
    if (!save_breps)
	return;
    // No arrangement is constructed after this rejection. Preserve
    // the complete chain, including its parameterization, rather
    // than relying on endpoints in the split-event table.
    ON_CurveArray cut;
    cut.Append(chain.DuplicateCurve());
    const std::string name = "unpaired_" + std::to_string(face) + "_" +
	std::to_string(group) + "_" + std::to_string(piece) + "_" +
	std::to_string(split_snapshot_count++);
    CurveSnapshot(name, rim, cut, surface);
}


void
DebugPlot::CurveSnapshot(const std::string &label,
    const ON_SimpleArray<ON_Curve *> &first,
    const ON_SimpleArray<ON_Curve *> &second, const ON_Surface *surface)
{
    if (!save_breps)
	return;

    // Samples can hide a narrow lens between different splines. Keep
    // the native curves in their UV coordinates, with their surface.
    ONX_Model model;
    const auto append = [&](const ON_Geometry *geometry, const std::string &name) {
	if (!geometry)
	    return false;
	ON_3dmObjectAttributes attributes;
	attributes.SetName(ON_wString(name.c_str()), true);
	if (!attributes.SetUserString(L"geometry_crc",
		ON_wString(std::to_string(geometry->DataCRC(0)).c_str())))
	    return false;
	return !model.AddModelGeometryComponent(geometry, &attributes, true).IsEmpty();
    };
    bool complete = !surface || append(surface, "surface");
    for (const auto *loop : {&first, &second}) {
	for (int i = 0; i < loop->Count(); ++i) {
	    const std::string name = std::string(loop == &first ? "first_" : "second_") +
		std::to_string(i);
	    complete = append((*loop)[i], name) && complete;
	}
    }
    const std::string name = prefix + ".dplot." + label + ".3dm";
    if (!complete || !model.Write(name.c_str()))
	bu_log("Cannot write Boolean curve snapshot %s\n", name.c_str());
}

DebugPlot::~DebugPlot()
{
    struct bv_vlist *vp;
    while (BU_LIST_WHILE(vp, bv_vlist, &vlist_free_list)) {
	BU_LIST_DEQUEUE(&(vp->l));
	bu_free((char *)vp, "bv_vlist");
    }
}

static void
write_plot_to_file(
    const char *filename,
    const struct bu_list *vhead,
    const unsigned char *color)
{
    FILE *fp = fopen(filename, "wb");
    if (!fp) {
	bu_log("Cannot create Boolean plot %s\n", filename);
	return;
    }
    const unsigned char *lcolor = color;
    unsigned char clr[] = {255, 0, 0};

    if (!lcolor) {
	lcolor = clr;
    }

    pl_linmod(fp, "solid");
    pl_color(fp, lcolor[0], lcolor[1], lcolor[2]);
    bv_vlist_to_uplot(fp, vhead);

    if (fclose(fp))
	bu_log("Error writing Boolean plot %s\n", filename);
}

void
DebugPlot::WriteLog()
{
    const std::string filename = prefix + ".dplot";
    FILE *fp = fopen(filename.c_str(), "w");
    if (!fp) {
	bu_log("Cannot create Boolean plot log %s\n", filename.c_str());
	return;
    }

    // write out surface-surface intersections
    fprintf(fp, "surfaces %d %d\n", brep1_surf_count, brep2_surf_count);
    for (size_t i = 0; i < intersecting_surfaces.size(); ++i) {
	std::pair<int, int> intersecting = intersecting_surfaces[i];

	const auto clipped = i < ssx_clipped_curves.size() ?
	    ssx_clipped_curves[i] : std::make_pair(0, 0);
	const int first = i < ssx_isocsx_brep1_curves.size() ? ssx_isocsx_brep1_curves[i] : 0;
	const size_t total = i < ssx_isocsx_events.size() ? ssx_isocsx_events[i].size() : 0;
	fprintf(fp, "ssx %d %d %d %d %d %d %zu", intersecting.first,
	    intersecting.second, ssx_events[i], clipped.first, clipped.second, first, total);
	if (ssx_isocsx_events.size() > i) {
	    for (size_t j = 0; j < ssx_isocsx_events[i].size(); ++j) {
		fprintf(fp, " %d", ssx_isocsx_events[i][j]);
	    }
	}
	fprintf(fp, "\n");
    }

    // write out linked curve count
    if (linked_curve_count > 0) {
	fprintf(fp, "linkedcurves %d\n", linked_curve_count);
    }

    // write out split faces
    size_t split_faces = split_face_outerloop_curves.size();
    if (split_faces > 0) {
	fprintf(fp, "splitfaces %d\n", (int)split_faces);
    }
    for (size_t i = 0; i < split_faces; ++i) {
	fprintf(fp, "splitface %d %d %d\n", (int)i,
		split_face_outerloop_curves[i],
		split_face_innerloop_curves[i]);
    }
    if (fclose(fp))
	bu_log("Error writing Boolean plot log %s\n", filename.c_str());
}

// Keep the sampling cost independent of model units. A distance-limited
// step in the parameter domain used to skip straight to the end of long
// curves, drawing closed intersections as a single point.
static constexpr int plot_intervals = 64;

void
DebugPlot::Plot3DCurve(
    const ON_Curve *crv,
    const char *filename,
    unsigned char *color,
    struct bu_list *vlist /* = NULL */)
{
    if (!crv)
	return;
    struct bu_list vhead_tmp;
    BU_LIST_INIT(&vhead_tmp);

    struct bu_list *vhead = &vhead_tmp;
    if (vlist) {
	vhead = vlist;
    }

    ON_Interval crv_dom = crv->Domain();

    // Insert first point.
    point_t pt1;
    ON_3dPoint p;
    p = crv->PointAt(crv_dom.ParameterAt(0.0));
    VMOVE(pt1, p);
    BV_ADD_VLIST(&vlist_free_list, vhead, pt1, BV_VLIST_LINE_MOVE);

    for (int i = 1; i <= plot_intervals; ++i) {
	const double t = static_cast<double>(i) / plot_intervals;
	p = crv->PointAt(crv_dom.ParameterAt(t));
	VMOVE(pt1, p);

	BV_ADD_VLIST(&vlist_free_list, vhead, pt1, BV_VLIST_LINE_DRAW);
    }

    if (!vlist) {
	write_plot_to_file(filename, vhead, color);
	BV_FREE_VLIST(&vlist_free_list, vhead);
    }
}

void
DebugPlot::Plot3DCurveFrom2D(
    const ON_Surface *surf,
    const ON_Curve *crv,
    const char *filename,
    unsigned char *color,
    bool decorate /* = false */)
{
    if (!surf || !crv)
	return;
    struct bu_list vhead;
    BU_LIST_INIT(&vhead);

    ON_Interval crv_dom = crv->Domain();

    ON_3dPoint p, uv;

    // Insert first point.
    point_t pt1, first_pt, last_pt, prev_pt;
    ON_3dVector normal;
    uv = crv->PointAt(crv_dom.ParameterAt(0.0));
    p = surf->PointAt(uv.x, uv.y);
    VMOVE(first_pt, p);

    uv = crv->PointAt(crv_dom.ParameterAt(1.0));
    p = surf->PointAt(uv.x, uv.y);
    VMOVE(last_pt, p);

    bool closed = false;
    if (VNEAR_EQUAL(first_pt, last_pt, BN_TOL_DIST)) {
	closed = true;
    }

    VMOVE(pt1, first_pt);
    BV_ADD_VLIST(&vlist_free_list, &vhead, pt1, BV_VLIST_LINE_MOVE);

    bool first = true;
    double min_mag = BN_TOL_DIST * 10.0;
    double mag_tan = min_mag;
    vect_t tangent = {0.0, 0.0, min_mag};
    vect_t perp, barb;
    for (int i = 1; i <= plot_intervals; ++i) {
	const double t = static_cast<double>(i) / plot_intervals;
	uv = crv->PointAt(crv_dom.ParameterAt(t));
	p = surf->PointAt(uv.x, uv.y);
	if (decorate && (first || i == plot_intervals))
	    normal = surf->NormalAt(uv.x, uv.y);
	VMOVE(prev_pt, pt1);
	VMOVE(pt1, p);

	if (first || !VNEAR_EQUAL(pt1, prev_pt, BN_TOL_DIST)) {
	    VSUB2(tangent, pt1, prev_pt);
	}

	if (decorate && first) {
	    first = false;

	    mag_tan = DIST_PNT_PNT(prev_pt, pt1);
	    mag_tan = FMAX(mag_tan, min_mag);

	    VUNITIZE(tangent);
	    VCROSS(perp, tangent, normal);

	    if (!closed) {
		VSCALE(tangent, tangent, mag_tan);
		VUNITIZE(perp);
		VSCALE(perp, perp, mag_tan);

		VADD3(barb, prev_pt, tangent, perp);
		BV_ADD_VLIST(&vlist_free_list, &vhead, barb, BV_VLIST_LINE_DRAW);
		BV_ADD_VLIST(&vlist_free_list, &vhead, prev_pt, BV_VLIST_LINE_MOVE);

		VSCALE(perp, perp, -1.0);
		VADD3(barb, prev_pt, tangent, perp);
		BV_ADD_VLIST(&vlist_free_list, &vhead, barb, BV_VLIST_LINE_DRAW);
		BV_ADD_VLIST(&vlist_free_list, &vhead, prev_pt, BV_VLIST_LINE_MOVE);
	    }
	}
	BV_ADD_VLIST(&vlist_free_list, &vhead, pt1, BV_VLIST_LINE_DRAW);
    }
    if (decorate) {
	VUNITIZE(tangent);
	VSCALE(tangent, tangent, -mag_tan);

	VCROSS(perp, tangent, normal);
	VUNITIZE(perp);
	VSCALE(perp, perp, mag_tan);

	VADD2(barb, pt1, perp);
	if (!closed) {
	    VADD2(barb, barb, tangent);
	}
	BV_ADD_VLIST(&vlist_free_list, &vhead, barb, BV_VLIST_LINE_DRAW);
	BV_ADD_VLIST(&vlist_free_list, &vhead, pt1, BV_VLIST_LINE_MOVE);

	VSCALE(perp, perp, -1.0);
	VADD2(barb, pt1, perp);
	if (!closed) {
	    VADD2(barb, barb, tangent);
	}
	BV_ADD_VLIST(&vlist_free_list, &vhead, barb, BV_VLIST_LINE_DRAW);
    }

    write_plot_to_file(filename, &vhead, color);
    BV_FREE_VLIST(&vlist_free_list, &vhead);
}

void
DebugPlot::PlotBoundaryIsocurves(
    struct bu_list *vlist,
    const ON_Surface &surf,
    int knot_dir)
{
    int surf_dir = 1 - knot_dir;
    const int knot_count = surf.SpanCount(surf_dir) + 1;
    std::vector<double> surf_knots(knot_count);
    if (knot_count < 2 || !surf.GetSpanVector(surf_dir, surf_knots.data()))
	return;

    // knots that can be boundaries of Bezier patches
    ON_SimpleArray<double> surf_bknots;
    surf_bknots.Append(surf_knots[0]);
    for (int i = 1; i < knot_count; i++) {
	if (surf_knots[i] > *(surf_bknots.Last())) {
	    surf_bknots.Append(surf_knots[i]);
	}
    }

    if (surf.IsClosed(surf_dir)) {
	surf_bknots.Remove();
    }

    for (int i = 0; i < surf_bknots.Count(); i++) {
	ON_Curve *surf_boundary_iso = surf.IsoCurve(knot_dir, surf_bknots[i]);
	Plot3DCurve(surf_boundary_iso, NULL, NULL, vlist);
	delete surf_boundary_iso;
    }
}

void
DebugPlot::PlotSurface(
    const ON_Surface &surf,
    const char *filename,
    unsigned char *color)
{
    struct bu_list vhead;
    BU_LIST_INIT(&vhead);

    PlotBoundaryIsocurves(&vhead, surf, 0);
    PlotBoundaryIsocurves(&vhead, surf, 1);

    write_plot_to_file(filename, &vhead, color);

    BV_FREE_VLIST(&vlist_free_list, &vhead);
}


void
DebugPlot::Surfaces(const ON_Brep *brep1, const ON_Brep *brep2)
{
    if (!brep1 || !brep2)
	return;

    brep1_surf_count = brep1->m_S.Count();
    for (int i = 0; i < brep1->m_S.Count(); i++) {
	ON_Surface *surf = brep1->m_S[i];
	if (!surf)
	    continue;
	std::ostringstream filename;
	filename << prefix << "_brep1_surface" << i << ".plot3";
	PlotSurface(*surf, filename.str().c_str(), surface1_color);
    }

    brep2_surf_count = brep2->m_S.Count();
    for (int i = 0; i < brep2->m_S.Count(); i++) {
	ON_Surface *surf = brep2->m_S[i];
	if (!surf)
	    continue;
	std::ostringstream filename;
	filename << prefix << "_brep2_surface" << i << ".plot3";
	PlotSurface(*surf, filename.str().c_str(), surface2_color);
    }
}

void
DebugPlot::SSX(
    const ON_ClassArray<ON_SSX_EVENT> &events,
    const ON_Brep *brep1, int brep1_surf,
    const ON_Brep *brep2, int brep2_surf)
{
    ON_Surface *surf;
    std::ostringstream filename;

    if (brep1_surf < 0 || brep1_surf >= brep1->m_S.Count() || !brep1->m_S[brep1_surf] ||
	brep2_surf < 0 || brep2_surf >= brep2->m_S.Count() || !brep2->m_S[brep2_surf])
	return;
    size_t ssx_idx = intersecting_surfaces.size();
    if (!events.Count() &&
	(ssx_idx >= ssx_isocsx_events.size() || ssx_isocsx_events[ssx_idx].empty()))
	return;

    // create highlighted plot of brep1 surface if it doesn't exist
    filename << prefix << "_highlight_brep1_surface" << brep1_surf << ".plot3";
    if (!bu_file_exists(filename.str().c_str(), NULL)) {
	surf = brep1->m_S[brep1_surf];
	PlotSurface(*surf, filename.str().c_str(), surface1_highlight_color);
    }

    // create highlighted plot of brep2 surface if it doesn't exist
    filename.str("");
    filename << prefix << "_highlight_brep2_surface" << brep2_surf << ".plot3";
    if (!bu_file_exists(filename.str().c_str(), NULL)) {
	surf = brep2->m_S[brep2_surf];
	PlotSurface(*surf, filename.str().c_str(), surface2_highlight_color);
    }

    // create plot of the intersections between these surfaces
    surf = brep1->m_S[brep1_surf];
    int plot_count = 0;
    for (int i = 0; i < events.Count(); ++i) {
	if (!events[i].m_curveA)
	    continue;
	filename.str("");
	filename << prefix << "_ssx" << ssx_idx << "_event" << plot_count <<
	    ".plot3";

	if (events[i].m_type == ON_SSX_EVENT::ssx_tangent) {
	    Plot3DCurveFrom2D(surf, events[i].m_curveA,
		    filename.str().c_str(), tangent_color, true);
	    ++plot_count;
	} else if (events[i].m_type == ON_SSX_EVENT::ssx_transverse) {
	    Plot3DCurveFrom2D(surf, events[i].m_curveA,
		    filename.str().c_str(), transverse_color, true);
	    ++plot_count;
	} else if (events[i].m_type == ON_SSX_EVENT::ssx_overlap) {
	    Plot3DCurveFrom2D(surf, events[i].m_curveA,
		    filename.str().c_str(), overlap_color, true);
	    ++plot_count;
	}
    }
    // stash surface indices and event count
    std::pair<int, int> ssx_pair(brep1_surf, brep2_surf);
    intersecting_surfaces.push_back(ssx_pair);
    ssx_events.push_back(plot_count);
}

void
DebugPlot::IsoCSX(
    const ON_SimpleArray<ON_X_EVENT> &events,
    const ON_Curve *isocurve,
    bool is_brep1_iso) // is the isocurve from brep1?
{
    size_t ssx_idx = intersecting_surfaces.size();

    // create plot of the intersections between the curve and surface
    while (ssx_isocsx_events.size() < (ssx_idx + 1)) {
	ssx_isocsx_events.push_back(std::vector<int>());
    }
    size_t isocsx_idx = ssx_isocsx_events[ssx_idx].size();
    int plot_count = 0;
    for (int i = 0; i < events.Count(); ++i) {
	if (events[i].m_type == ON_X_EVENT::csx_overlap) {
	    std::ostringstream filename;
	    filename << prefix << "_ssx" << ssx_idx << "_isocsx" << isocsx_idx
		<< "_event" << plot_count << ".plot3";

	    try {
		std::unique_ptr<ON_Curve> event_curve(sub_curve(isocurve,
		    events[i].m_a[0], events[i].m_a[1]));
		if (event_curve) {
		    Plot3DCurve(event_curve.get(), filename.str().c_str(), overlap_color);
		    ++plot_count;
		}
	    } catch (InvalidInterval &) {
		bu_log("Cannot plot degenerate isocurve interval\n");
	    }
	}
    }
    if (plot_count) {
	// create highlighted plot of isocurve if it doesn't already exist
	std::ostringstream filename;
	filename << prefix << "_highlight_ssx" << ssx_idx << "_isocurve" <<
	    isocsx_idx << ".plot3";
	if (!bu_file_exists(filename.str().c_str(), NULL)) {
	    if (is_brep1_iso) {
		Plot3DCurve(isocurve, filename.str().c_str(),
			surface1_highlight_color);
	    } else {
		Plot3DCurve(isocurve, filename.str().c_str(),
			surface2_highlight_color);
	    }
	}

	// remember event count for this isocsx
	ssx_isocsx_events[ssx_idx].push_back(plot_count);

	// remember how many events are for brep1 isocurve and brep2 surface,
	if (is_brep1_iso) {
	    while (ssx_isocsx_brep1_curves.size() < (ssx_idx + 1)) {
		ssx_isocsx_brep1_curves.push_back(0);
	    }
	    ++ssx_isocsx_brep1_curves[ssx_idx];
	}
    }
}

void
DebugPlot::ClippedFaceCurves(
    const ON_Surface *surf1,
    const ON_Surface *surf2,
    const ON_SimpleArray<ON_Curve *> &face1_curves,
    const ON_SimpleArray<ON_Curve *> &face2_curves)
{
    if (intersecting_surfaces.empty() || (!face1_curves.Count() && !face2_curves.Count()))
	return;
    // plot clipped tangent/transverse/overlap curves
    size_t ssx_idx = intersecting_surfaces.size() - 1;
    for (int i = 0; i < face1_curves.Count(); ++i) {
	std::ostringstream filename;
	filename << prefix << "_ssx" << ssx_idx << "_brep1face_clipped_curve" << i << ".plot3";
	Plot3DCurveFrom2D(surf1, face1_curves[i], filename.str().c_str(),
		surface1_highlight_color, true);
    }
    for (int i = 0; i < face2_curves.Count(); ++i) {
	std::ostringstream filename;
	filename << prefix << "_ssx" << ssx_idx << "_brep2face_clipped_curve" << i << ".plot3";
	Plot3DCurveFrom2D(surf2, face2_curves[i], filename.str().c_str(),
		surface2_highlight_color, true);
    }

    while (ssx_clipped_curves.size() < (ssx_idx + 1)) {
	ssx_clipped_curves.push_back(std::pair<int, int>(0, 0));
    }
    std::pair<int, int> counts(face1_curves.Count(), face2_curves.Count());
    ssx_clipped_curves[ssx_idx] = counts;
}

void
DebugPlot::SplitFace(const ON_Surface *surface, int membership,
    const ON_SimpleArray<ON_Curve *> &outer,
    const std::vector<ON_SimpleArray<ON_Curve *>> &inner)
{
    if (!surface)
	return;
    const size_t face = split_face_outerloop_curves.size();
    auto draw = [&](const ON_Curve *curve, const char *kind, int &count,
	    unsigned char *color) {
	if (!curve)
	    return;
	std::ostringstream name;
	name << prefix << "_split_face" << face << kind << count++ << ".plot3";
	Plot3DCurveFrom2D(surface, curve, name.str().c_str(), color);
    };
    unsigned char *outside = unknown_outerloop_color;
    unsigned char *inside = unknown_innerloop_color;
    if (membership >= 0) {
	outside = membership ? accepted_outerloop_color : rejected_outerloop_color;
	inside = membership ? accepted_innerloop_color : rejected_innerloop_color;
    }
    int outer_count = 0, inner_count = 0;
    for (int i = 0; i < outer.Count(); ++i)
	draw(outer[i], "_outerloop_curve", outer_count, outside);
    for (const auto &hole : inner)
	for (int i = 0; i < hole.Count(); ++i)
	    draw(hole[i], "_innerloop_curve", inner_count, inside);
    split_face_outerloop_curves.push_back(outer_count);
    split_face_innerloop_curves.push_back(inner_count);
}


void
DebugPlot::LinkedCurves(
    const ON_Surface *surf,
    const ON_SimpleArray<const ON_Curve *> &linked_curves)
{
    for (int i = 0; i < linked_curves.Count(); ++i) {
	const ON_Curve *linked_curve = linked_curves[i];
	if (linked_curve == NULL) {
	    continue;
	}

	std::ostringstream filename;
	filename << prefix << "_linked_curve" << linked_curve_count++ << ".plot3";

	Plot3DCurveFrom2D(surf, linked_curve, filename.str().c_str(), transverse_color);
    }
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
