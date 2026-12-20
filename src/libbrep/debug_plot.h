/*                    D E B U G _ P L O T . H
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
/** @file debug_plot.h
 *
 * Class used to write out unix plot files representing brep geometry
 * and intersection events from various stages of brep boolean
 * evaluation.
 *
 * Also outputs a parsable log file with implicit information about
 * the output plot files.
 */

#ifndef DEBUG_PLOT_H
#define DEBUG_PLOT_H
#include <fstream>
#include <memory>
#include <string>
#include <vector>
#include "bu/list.h"
#include "raytrace.h"

class DebugPlot;

// A retry or nested evaluation has its own files. Restoring the
// caller on every return also covers exceptions during splitting.
class BooleanPlotScope {
    DebugPlot *previous;
    std::unique_ptr<DebugPlot> plot;
public:
    BooleanPlotScope(const ON_Brep *a, const ON_Brep *b, int operation);
    ~BooleanPlotScope();
};

class DebugPlot {
public:
    static thread_local DebugPlot *current;
    bool collecting_isocurves = false;

    std::ofstream pairs;
    size_t cci_candidates = 0;
    size_t csi_candidates = 0;
    size_t ssi_candidates = 0;
    void BeginPair(int left, int right, int peer, const char *ruled);
    void EndPair(const char *method, int events);

    std::ofstream loops;
    size_t loop_count = 0;
    std::ofstream coincidence;
    std::ofstream trims;
    std::ofstream sections;
    std::ofstream splits;
    std::ofstream probes;
    int probe_face = -1;
    int probe_piece = -1;
    int peer_offset = 0;
    size_t probe_number = 0;
    void Inclusion(int face, int peer, const char *stage, char side, const ON_Interval *parts,
	size_t count, double limit, const ON_Curve &curve, const ON_Surface *surface = nullptr);
    std::ofstream inclusion;
    size_t inclusion_event = 0;
    std::ofstream clips;
    std::ofstream crossings;
    std::ofstream lifts;
    std::ofstream edges;
    std::ofstream connectors;

    static const char *EdgeColumns();
    std::ofstream BrepSnapshot(const char *stage, const ON_Brep &brep);
    void LoopSnapshot(const ON_CurveArray &first, const ON_CurveArray &second,
	const ON_Surface *surface);
    void UnpairedSplitSnapshot(int face, int group, int piece,
	const ON_SimpleArray<ON_Curve *> &rim, const ON_Curve &chain,
	const ON_Surface *surface);

    // prefix all dplot output files with 'basename'
    DebugPlot(const char *basename);

    ~DebugPlot();

    // write plot files for all surfaces of two breps
    void Surfaces(const ON_Brep *brep1, const ON_Brep *brep2);

    // record a surface surface intersection
    void SSX(
	const ON_ClassArray<ON_SSX_EVENT> &events,
	const ON_Brep *brep1, int brep1_surf,
	const ON_Brep *brep2, int brep2_surf);

    // record surface surface isocurve intersections
    void IsoCSX(
	const ON_SimpleArray<ON_X_EVENT> &events,
	const ON_Curve *isocurve,
	bool is_brep1_iso);

    // record clipped surface-surface intersection curves
    void ClippedFaceCurves(
	const ON_Surface *surf1,
	const ON_Surface *surf2,
	const ON_SimpleArray<ON_Curve *> &face1_curves,
	const ON_SimpleArray<ON_Curve *> &face2_curves);

    // write out the log file that the dplot command references to
    // navigate the generated plot files
    void WriteLog();

    void SplitFace(const ON_Surface *surface, int membership,
	const ON_SimpleArray<ON_Curve *> &outer,
	const std::vector<ON_SimpleArray<ON_Curve *>> &inner);

    void LinkedCurves(
	const ON_Surface *surf,
	const ON_SimpleArray<const ON_Curve *> &linked_curves);

    void
    Plot3DCurveFrom2D(
	const ON_Surface *surf,
	const ON_Curve *crv,
	const char *filename,
	unsigned char *color,
	bool decorate = false
	);

    void
    Plot3DCurve(
	const ON_Curve *crv,
	const char *filename,
	unsigned char *color,
	struct bu_list *vlist = NULL);

private:
    struct bu_list vlist_free_list;
    std::string prefix;
    int brep1_surf_count;
    int brep2_surf_count;
    int linked_curve_count;
    std::vector< std::pair<int, int> > intersecting_surfaces; // ssx surface index pairs
    std::vector<int> ssx_events; // num final events of each ssx
    std::vector< std::vector<int> > ssx_isocsx_events; // num events for each isocsx of each ssx
    std::vector<int> ssx_isocsx_brep1_curves; // num ssx isocsx events using brep1 isocurves
    std::vector< std::pair<int, int> > ssx_clipped_curves; // num clipped intersection curves
    std::vector<int> split_face_outerloop_curves;
    std::vector<int> split_face_innerloop_curves;
    bool save_breps = false;
    size_t snapshot_count = 0;
    size_t split_snapshot_count = 0;

    void CurveSnapshot(const std::string &name,
	const ON_SimpleArray<ON_Curve *> &first,
	const ON_SimpleArray<ON_Curve *> &second, const ON_Surface *surface);

    void PlotSurface(
	const ON_Surface &surf,
	const char *filename,
	unsigned char *color);

    void
    PlotBoundaryIsocurves(
	struct bu_list *vlist,
	const ON_Surface &surf,
	int knot_dir);
};

#endif

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
