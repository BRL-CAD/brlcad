/*                   D P L O T _ L O O P S . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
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
/** @file libged/brep/dplot_loops.cpp
 *
 * Inspect the same directed fragments in parameter and model space.
 */

#include "common.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <locale>
#include <sstream>
#include <vector>

#include "../ged_private.h"
#include "./ged_brep.h"
#include "./dplot_reader.h"

namespace {

struct Sample {
    ON_3dPoint uv, model;
};

struct Edge {
    int source, curve, from, to;
    bool selected;
    std::string group, pair, reason;
    std::vector<Sample> points;
};

struct Arrangement {
    bool model = false;
    std::vector<Edge> edges;
};

const char *
operation_name(int op)
{
    switch (op) {
	case BOOLEAN_UNION: return "union";
	case BOOLEAN_INTERSECT: return "intersection";
	case BOOLEAN_DIFF: return "difference";
	case BOOLEAN_XOR: return "xor";
	default: return nullptr;
    }
}

// Keep only the requested arrangement in memory. Large traces may contain
// many attempts at the same face before the first unsuccessful split.
bool
read_trace(std::istream &in, struct bu_vls *out, int wanted, Arrangement &loop)
{
    std::string tag, line;
    int version, op;
    if (!(in >> tag >> version >> op) || tag != "dplot_loops" || version != 1 || !operation_name(op))
	return false;
    bu_vls_printf(out, "Boolean %s\n", operation_name(op));
    int id = 0;
    while (in >> tag) {
	int index, face, peer, count;
	std::string state;
	if (tag != "loop" || !(in >> index >> op >> state >> face >> peer >> loop.model >> count)
	    || index != id++ || !operation_name(op) || count < 0)
	    return false;
	if (wanted < 0 || wanted == index) {
	    bu_vls_printf(out, "loop %d %s %s, %d edges", index, operation_name(op), state.c_str(), count);
	    if (face >= 0)
		bu_vls_printf(out, ", face %d", face);
	    if (peer >= 0)
		bu_vls_printf(out, ", peer %d", peer);
	    bu_vls_printf(out, "%s\n", loop.model ? "" : ", UV only");
	}
	if (wanted != index) {
	    while (std::getline(in, line) && line != "end" && line != "end\r") {}
	    if (!in)
		return false;
	    continue;
	}
	if (!(in >> tag))
	    return false;
	for (int i = 0; i < count; ++i) {
	    Edge edge;
	    int number;
	    if (tag != "edge" || !(in >> number >> edge.source >> edge.curve >> edge.from >> edge.to
		    >> edge.selected >> edge.group >> edge.pair) || number != i ||
		!std::getline(in, edge.reason) || !(in >> tag))
		return false;
	    while (tag == "point") {
		Sample point;
		point.uv.z = 0.0;
		if (!(in >> point.uv.x >> point.uv.y >> point.model.x >> point.model.y >> point.model.z >> tag)
		    || !point.uv.IsValid() || !point.model.IsValid())
		    return false;
		edge.points.push_back(point);
	    }
	    loop.edges.push_back(std::move(edge));
	}
	return tag == "end";
    }
    if (wanted >= 0)
	bu_vls_printf(out, "No loop %d\n", wanted);
    else if (!id)
	bu_vls_printf(out, "No loop arrangements recorded\n");
    return wanted < 0 && in.eof();
}

void
draw_edge(struct bu_list *lines, const Edge &edge, bool uv)
{
    const auto &points = edge.points;
    const auto at = [&](size_t i) { return uv ? points[i].uv : points[i].model; };
    double length = 0.0;
    for (size_t i = 0; i < points.size(); ++i) {
	const ON_3dPoint p = at(i);
	BV_ADD_VLIST(&rt_vlfree, lines, p, i ? BV_VLIST_LINE_DRAW : BV_VLIST_LINE_MOVE);
	if (i)
	    length += p.DistanceTo(at(i-1));
    }
    if (points.size() < 2)
	return;

    // Place a direction marker near the middle, clear of the nodes.
    const size_t mid = points.size()/2;
    const ON_3dPoint tip = at(mid);
    ON_3dVector direction = tip - at(mid-1);
    if (!direction.Unitize())
	return;
    ON_3dVector side(-direction.y, direction.x, 0.0);
    if (!side.Unitize())
	side = ON_3dVector::XAxis;
    const double arrow = length / 20.0;
    const ON_3dPoint base = tip - arrow * direction;
    const ON_3dPoint left = base + (0.5 * arrow) * side;
    const ON_3dPoint right = base - (0.5 * arrow) * side;
    BV_ADD_VLIST(&rt_vlfree, lines, left, BV_VLIST_LINE_MOVE);
    BV_ADD_VLIST(&rt_vlfree, lines, tip, BV_VLIST_LINE_DRAW);
    BV_ADD_VLIST(&rt_vlfree, lines, right, BV_VLIST_LINE_DRAW);
}

bool
draw_gap(struct bv_vlblock *block, struct bu_vls *out, const Edge &a, const Edge &b, double gain)
{
    if (a.points.size() < 2 || b.points.size() < 2)
	return false;
    // Compare to finite segments, since paired edges need not have the
    // same orientation, extent or parameterization.
    std::vector<ON_3dPoint> profile;
    double station = 0.0, peak = 0.0;
    for (size_t i = 0; i < a.points.size(); ++i) {
	const ON_3dPoint &p = a.points[i].model;
	if (i)
	    station += p.DistanceTo(a.points[i-1].model);
	double gap = p.DistanceTo(b.points.front().model);
	for (size_t j = 1; j < b.points.size(); ++j) {
	    const ON_Line segment(b.points[j-1].model, b.points[j].model);
	    gap = std::min(gap, segment.MinimumDistanceTo(p));
	}
	peak = std::max(peak, gap);
	profile.emplace_back(station, gap, 0.0);
    }
    if (!(station > 0.0))
	return false;
    // Fit the tallest excursion into a quarter of the profile width.
    if (!(gain > 0.0))
	gain = peak > 0.0 ? station / (4.0 * peak) : 1.0;
    if (!std::isfinite(gain) || !std::isfinite(gain * peak) || !std::isfinite(station))
	return false;
    bu_vls_printf(out, "Sampled maximum gap %.12g mm, length %.12g mm, vertical gain %.9g\n",
	peak, station, gain);
    struct bu_list *axis = bv_vlblock_find(block, 150, 150, 150);
    const ON_3dPoint end(station, 0.0, 0.0);
    BV_ADD_VLIST(&rt_vlfree, axis, ON_3dPoint::Origin, BV_VLIST_LINE_MOVE);
    BV_ADD_VLIST(&rt_vlfree, axis, end, BV_VLIST_LINE_DRAW);
    struct bu_list *lines = bv_vlblock_find(block, 253, 106, 53);
    for (size_t i = 0; i < profile.size(); ++i) {
	profile[i].y *= gain;
	BV_ADD_VLIST(&rt_vlfree, lines, profile[i], i ? BV_VLIST_LINE_DRAW : BV_VLIST_LINE_MOVE);
    }
    return true;
}

template <typename T>
bool
parse_number(const char *str, T &number)
{
    std::istringstream stream(str);
    stream.imbue(std::locale::classic());
    return (stream >> number) && stream.eof() && number >= 0;
}

} // namespace

extern "C" void
ged_dplot_display(struct ged *gedp, struct bv_vlblock *block, const char *name)
{
    if (gedp->new_cmd_forms) {
	struct bv_scene_obj *obj = bv_vlblock_obj(block, gedp->ged_gvp, name);
	if (obj)
	    bu_vls_strcpy(&obj->s_name, name);
	return;
    }

    // Legacy display lists use a separate temporary solid per color.
    // Retire absent colors too, preserving any real database geometry.
    std::vector<std::string> previous;
    struct display_list *display;
    const size_t prefix_length = strlen(name);
    for (BU_LIST_FOR(display, display_list, (struct bu_list *)ged_dl(gedp))) {
	const char *path = bu_vls_cstr(&display->dl_path);
	if (bu_strncmp(path, name, prefix_length) != 0)
	    continue;
	const char *suffix = path + prefix_length;
	constexpr size_t rgb_digits = 6;
	if (!*suffix || strlen(suffix) > rgb_digits ||
	    strspn(suffix, "0123456789abcdef") != strlen(suffix))
	    continue;
	const struct directory *dp = db_lookup(gedp->dbip, path, LOOKUP_QUIET);
	if (dp && dp->d_addr == RT_DIR_PHONY_ADDR)
	    previous.emplace_back(path);
    }
    for (const auto &path : previous)
	dl_erasePathFromDisplay(gedp, path.c_str(), 0);
    _ged_cvt_vlblock_to_solids(gedp, block, name, 0);
}


// A timeout can precede the main log and the last pair's result.
// Read the pair trace independently and keep an unfinished final row.
extern "C" int
ged_dplot_pairs(struct ged *gedp, const char *path)
{
    std::ifstream input(std::string(path) + ".pairs");
    std::string line;
    if (!std::getline(input, line) || line != "dplot_pairs 1") {
	bu_vls_printf(gedp->ged_result_str, "Cannot read pair trace from %s.pairs\n", path);
	return BRLCAD_ERROR;
    }
    while (std::getline(input, line))
	bu_vls_printf(gedp->ged_result_str, "%s%s\n", line.c_str(), input.eof() ? " unfinished" : "");
    if (input.bad()) {
	bu_vls_printf(gedp->ged_result_str, "Read error in %s.pairs\n", path);
	return BRLCAD_ERROR;
    }
    return BRLCAD_OK;
}


extern "C" int
ged_dplot_loops(struct ged *gedp, int argc, const char *argv[])
{
    struct bu_vls *out = gedp->ged_result_str;
    const bool list = BU_STR_EQUAL(argv[2], "loops");
    const bool gap = BU_STR_EQUAL(argv[2], "gap");
    const bool uv = !gap && argc >= 5 && BU_STR_EQUAL(argv[4], "uv");
    int wanted = -1, first = -1, reference = -1;
    double gain = 0.0;
    if ((list && argc != 3) || (!list && (argc < 4 || !parse_number(argv[3], wanted))) ||
	(gap && (argc < 6 || argc > 7 || !parse_number(argv[4], first) ||
	    !parse_number(argv[5], reference) ||
	    (argc == 7 && (!parse_number(argv[6], gain) || !(gain > 0.0) || !std::isfinite(gain))))) ||
	(!gap && (argc > 6 || (argc >= 5 && !uv && !BU_STR_EQUAL(argv[4], "model")) ||
	    (argc == 6 && !parse_number(argv[5], first))))) {
	bu_vls_printf(out, "Usage: dplot file.dplot loops | loop N [model|uv] [edge] | gap N edge reference [gain]\n");
	return BRLCAD_ERROR;
    }
    std::ifstream input(std::string(argv[1]) + ".loops");
    input.imbue(std::locale::classic());
    Arrangement loop;
    if (!input || !read_trace(input, out, wanted, loop)) {
	bu_vls_printf(out, "Cannot read requested trace from %s.loops\n", argv[1]);
	return BRLCAD_ERROR;
    }
    if (list)
	return BRLCAD_OK;
    if (!uv && !loop.model) {
	bu_vls_printf(out, "No supporting surface recorded. Use loop %d uv.\n", wanted);
	return BRLCAD_ERROR;
    }
    if (first >= (int)loop.edges.size() || reference >= (int)loop.edges.size()) {
	bu_vls_printf(out, "Edge index out of range\n");
	return BRLCAD_ERROR;
    }
    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_VIEW(gedp, BRLCAD_ERROR);
    constexpr int color_slots = 4;  // Two reserved colors plus the two plot colors.
    struct bv_vlblock *block = bv_vlblock_init(&rt_vlfree, color_slots);
    bool drawn = false;
    for (int i = 0; i < (int)loop.edges.size(); ++i) {
	if (first >= 0 && i != first && i != reference)
	    continue;
	const Edge &edge = loop.edges[i];
	bu_vls_printf(out, "edge %d source %d start curve %d nodes %d -> %d %s group %s pair %s%s\n",
	    i, edge.source, edge.curve, edge.from, edge.to, edge.selected ? "selected" : "rejected",
	    edge.group.c_str(), edge.pair.c_str(), edge.reason.c_str());
	if (gap || edge.points.empty())
	    continue;
	struct bu_list *lines = edge.selected ? bv_vlblock_find(block, 253, 106, 53) :
	    bv_vlblock_find(block, 42, 164, 234);
	draw_edge(lines, edge, uv);
	drawn = true;
    }
    if (gap)
	drawn = draw_gap(block, out, loop.edges[first], loop.edges[reference], gain);
    if (drawn) {
	const char *name = gap ? "dplot_gap" : uv ? "dplot_uv" : "dplot_model";
	ged_dplot_display(gedp, block, name);
    } else {
	bu_vls_printf(out, "No drawable samples for this selection\n");
    }
    bv_vlblock_free(block);
    return drawn ? BRLCAD_OK : BRLCAD_ERROR;
}
// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
