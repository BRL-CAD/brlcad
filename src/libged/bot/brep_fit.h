/*                     B R E P _ F I T . H
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
#ifndef LIBGED_BOT_BREP_FIT_H
#define LIBGED_BOT_BREP_FIT_H

#include "common.h"
#include <algorithm>
#include <array>
#include <memory>
#include <cmath>
#include <vector>
#include "brep/refine.h"

struct bot_skeleton {
    std::vector<std::array<double, 3>> nodes;
    std::vector<std::vector<size_t>> neighbors;
    std::vector<size_t> owner;
};

enum class bot_pairing { initial, weighted, regional, coherent, branches, collars };
enum class bot_layout { automatic, charts, sphere, loft };

struct bot_fit_options : brep_refine_options {
    bot_layout layout = bot_layout::automatic;
    fastf_t relative = 0;
    fastf_t tube_radius = 0.1;
    fastf_t adaptive = 0;
    int no_loft = 0;
    bool explicit_angle = false;
    int no_consolidate = 0;
    fastf_t control_growth = 0;
    int no_degree_reduction = 0;
    int skeleton = 0;
    int no_balance = 0;
    int no_route = 0;
    int no_coherence = 0;
    int no_regrowth = 0;
    int no_exchanges = 0;
    int no_reassign = 0;
    int no_reparameterize = 0;
    fastf_t developable = 0;
};


struct bot_shell {
    std::vector<ON_3dPoint> points;
    std::vector<std::array<int, 3>> faces;
};

struct bot_loft_result {
    double bound = 0;
    // Fraction of repaired source area represented by fitted panels,
    // excluding peeled ears and individual fallback facets.
    double coverage = 1;
    double qualifying = 1;
    int transitions = 0;
    int smoothed = 0;
    int controls_saved = 0;
    int axial_added = 0;
    int axial_removed = 0;

    static constexpr double minimum_panel = 0.10;
    static constexpr double majority_threshold = 0.5;
    bool majority() const { return qualifying > majority_threshold; }

    // At most N-1 faces can fall below the panel threshold when
    // (N-1)*minimum_panel <= 1/2. The remaining faces must already
    // cover a majority, regardless of how the chart areas are split.
    bool prefer_panels(int current, int trial) const
    {
	return majority() && (trial <= current ||
		(current-1)*minimum_panel > 1-majority_threshold);
    }

    bool paired = false;
    bool split = false;
    bool polygon = false;
    bool periodic = false;
};

std::vector<brep_crease> bot_crease_reference(const bot_shell &mesh, double crease);

// Piecewise affine on each polygon edge, including split trims.
struct bot_section_map {
    std::vector<double> original;
    std::vector<double> fitted;

    double transfer(double t, bool inverse) const
    {
	const auto &from = inverse ? fitted : original;
	const auto &to = inverse ? original : fitted;
	if (from.empty() || !(t > 0 && t < 1))
	    return t;
	const size_t k = std::lower_bound(from.begin()+1,from.end(),t)-from.begin();
	const double fraction = (t-from[k-1])/(from[k]-from[k-1]);
	return to[k-1]+fraction*(to[k]-to[k-1]);
    }
};

using bot_section_maps = std::array<bot_section_map,2>;

struct bot_section_net {
    std::unique_ptr<ON_NurbsSurface> smooth;
    std::unique_ptr<ON_NurbsSurface> compact;
    bot_section_maps maps;
};

// In assembly order. Missing alternatives retain the previous fit.
using bot_section_nets = std::vector<bot_section_net>;

// The first mixed pass records one promising extension. Reuse its
// exact footprint for a single retry if the combined shell loses.
struct bot_mixed_sections {
    const brep_anchor_result &paired;
    const std::vector<ON_3dVector> &directions;
    std::vector<int> isolated;
};

bool bot_fit_sections(ON_Brep &out, brep_anchor_result &report, bot_section_nets &nets,
	const bot_shell &mesh, const bot_skeleton &graph, const bot_fit_options &opt, double limit, double tolerance,
	bot_mixed_sections *mixed = nullptr);

bool bot_smooth_sections(ON_Brep &out, const ON_Brep &linear, const bot_section_nets &nets, bool compact, double tolerance);

bool bot_fit_tube(ON_Brep &out, const bot_shell &mesh, const std::vector<ON_3dVector> &axes,
	const bot_fit_options &opt, double limit, double tol, bot_loft_result &result);

bool bot_fit_loft(ON_Brep &out, const bot_shell &mesh, const bot_fit_options &opt, double limit,
	double tolerance, bot_loft_result &result);


struct bot_chart_cost : brep_seam_score {
    bool straighter(const bot_chart_cost &current, double tol) const
    {
	return faces == current.faces && controls <= current.controls &&
	    integral <= current.integral + tol && obtuse_length <= current.obtuse_length + tol &&
	    length <= current.length + tol && perimeter_norm <= current.perimeter_norm + tol &&
	    bends <= current.bends && ends <= current.ends &&
	    (bends < current.bends || ends < current.ends);
    }

    bool improves_shape(const bot_chart_cost &current, double tol) const
    {
	return length <= current.length + tol && ends <= current.ends &&
	    perimeter_norm <= current.perimeter_norm + tol &&
	    (ends < current.ends || perimeter_norm + tol < current.perimeter_norm);
    }

    bool improves(const bot_chart_cost &current, double tol, double allowance, bool guided) const
    {
	if (integral > current.integral + tol || obtuse_length > current.obtuse_length + tol)
	    return false;
	if (faces > current.faces) {
	    // Measure the seam network in typical patch widths, sqrt(area / faces).
	    // Both fits cover the same source, so the area factor cancels.
	    return guided && controls < current.controls &&
		length * std::sqrt(double(faces) / current.faces) + tol < current.length;
	}
	return controls < current.controls || (faces < current.faces &&
		(controls <= current.controls || controls <= allowance));
    }
};

// A chart shell is immutable between selections. Keep its score local to
// this fit, including the measurement mode. Balanced layouts also need
// free edges, perimeters and junctions. A failed measurement may have
// filled some fields, so publish only complete scores.
struct bot_chart_net {
    ON_Brep &shell;
    double tol;
    bot_chart_cost cost{};
    bool shape = false;

    bool measure(bool balance)
    {
	if (cost.faces && shape == balance)
	    return true;
	bot_chart_cost measured;
	if (!measured.measure(shell,tol,true,balance))
	    return false;
	cost = measured;
	shape = balance;
	return true;
    }

    void replace(const bot_chart_net &other)
    {
	shell = other.shell;
	tol = other.tol;
	cost = other.cost;
	shape = other.shape;
    }
};

// Retain the assembly only until the winning layout is known. The
// original B-Rep owns the surfaces, independent of Metriko's lifetime.
struct bot_chart_source {
    ON_Brep shell;
    std::vector<brep_patch> patches;
    std::vector<bool> sharp;
    std::vector<double> bounds;
};

struct bot_chart_fit {
    std::unique_ptr<bot_chart_source> source;
    ON_Brep full;
    ON_Brep reduced;
};

std::vector<ON_3dVector> bot_loft_directions(bot_skeleton &graph, const bot_shell &mesh, bu_vls *log);

// A chart trial can absorb complete bands. Keep counts for its
// result separate from the source shell's face correspondence.
struct bot_loft_totals {
    size_t lofts;
    size_t cells;
};

bool bot_chart_residuals(ON_Brep &out, const ON_Brep &b, const brep_anchor_result &report, bot_loft_totals &totals,
	const bot_shell &mesh, const bot_skeleton &graph, const std::vector<brep_crease> &features,
	bot_fit_options opt, double budget, double tol, bu_vls *log);

bool bot_fit_shell(bot_chart_fit &out, bot_chart_fit &trial, const bot_shell &mesh, const bot_fit_options &opt,
	double budget, double tolerance, bot_pairing pairing, bot_skeleton &graph,
	bool &uncreased, bu_vls *log, bool balance);

#endif

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
